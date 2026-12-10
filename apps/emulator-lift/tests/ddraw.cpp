// emulator-lift · P1 / B2 夹具：DirectDraw 2D 核心（pure 档：不走游戏）
//
// 判据（plan §5 B2）：
//   ① 动态导出：`LoadLibraryA("DDRAW.DLL")` → `GetProcAddress("DirectDrawCreate")` → 调到**我们的 thunk**
//      → 得到 guest 可见对象；`QueryInterface(IID_IDirectDraw2)` 成功、`Release` 后 refcount 归零；
//   ② `CreateSurface` → surface 对象存在、`QueryInterface(IID_IDirectDrawSurface3)` 成功；
//   ③ `SetColorKey` + `Blt`：键色像素**不拷贝**（目标保持原值），非键色被覆盖；不带 KEYSRC 时键色也拷；
//   ④ `BltFast` 越界裁剪：源/目标都超出时夹紧、⛔ 不越界写（用**后一块 surface** 当 canary 断言）；
//   ⑤ `Lock` + `Unlock`：lPitch/lpSurface 往返、嵌套锁计数、多余的 Unlock 返回真实 DDERR_*；
//   ⑥ `GetDC` / `ReleaseDC` 配对（引用计数），且 HDC 能折算回**同一块** surface 像素；
//   ⑦ `Flip`：frameCount +1；同一串操作在**两台新机器**上 guest primary 的 `surfaces().hash()`
//      相同（确定性；逐帧整帧 host hash 已删，2026-12-10）；
//      ⑦' `--max-frames`：Flip 的 Present 之后 shim 自己置停（权威在 `ddraw_surface.cpp`）。
//
// ★ ⑧ / ⑨ 已删（P0b 2C-B，解释器退役）：
//   · ⑧ `EnumDisplayModes`：guest 回调（测试自造的合成字节）真的被调到 / CANCEL 提前终止 ——
//     靠 `Machine::run` 执行那段字节；没有 run loop 就没有这条判据，且枚举结果**只**经回调交付
//     （宿主侧没有可观察的"计数 / 返回"面）⇒ case 整体删。⛔ 不为它建执行器。
//   · ⑨ `ddraw/release-owner-not-active`：双 `Machine` + 进程级 `activeMachine` 判据随 `Machine` 一起
//     退役（owner 判据已由 `lift-host-services-owns-cpu` 的 `ownsCpu` 覆盖）。
//
// ★ 这些用例**会红**（变异验证见交付）：键色改成"永远复制" ⇒ ③ 红；裁剪切掉 ⇒ ④ 红。
//
// ★ 所有方法调用都按 guest 的 vtable 语义走：**读 `obj[0]` 的 vtable 槽 → 按桩 EA 直调**
//   （`Fixture::method`；2B-D / 2C-B：解释器退役后不再生成 / 执行 guest 字节）。测的仍是
//   "guest 可见的对象"（vtable 字节 / 对象头 / refcount / shim 返回值），不是宿主直接调 C++ 函数。
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "fake_x86.h"
#include "win32-obj/ddraw_surface.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kDataBase = 0x00420000u;
constexpr std::uint32_t kDataStride = 0x1000u;
constexpr std::uint32_t kStubPage = 0x7FF80000u;
constexpr std::uint32_t kStubSlots = 0x1000u;
constexpr std::uint32_t kProcLoadLibrary = 0x7FF81000u;
constexpr std::uint32_t kProcGetProcAddress = 0x7FF81004u;
constexpr std::uint32_t kProcDirectDrawCreate = 0x7FF81008u;
constexpr std::uint32_t kFixtureHeapBytes = 0x00100000u;

// 32bpp 掩码（与 ddraw_surface 的 8888 一致）
constexpr std::uint32_t kGreen = 0x0000FF00u;
constexpr std::uint32_t kBlue = 0x000000FFu;

// ★ P0b 2C-B：执行面 = `BareFixture` 直调（解释器退役，⛔ 不生成 / 执行 guest 字节）。
//   产品 `Machine::init` 会做的三件事（SurfaceArena / guest 堆 / ComRegistry）由 `boot()` 显式补。
struct Fixture {
    lift_fixture::Bare m;
    std::string err;
    std::uint32_t data_ea = kDataBase;
    std::uint32_t thunk = 0;   // DirectDrawCreate 的 thunk（GetProcAddress 的返回值）
    std::uint32_t device = 0;  // IDirectDraw2 对象
    std::uint32_t vtable = 0;  // device 的 vtable EA

    bool boot() {
        if (!m.ok) {
            err = m.err;
            return false;
        }
        if (!m.initSurfaces() || !m.initHeap(kFixtureHeapBytes)) {
            err = m.err;
            return false;
        }
        m.initCom();  // 图形 shim 全走 COM（桩 EA 由宿主桩表 `byStubEa` 反查）
        m.shims.configureStubPage(kStubPage, kStubSlots);
        lift::registerProcessShims(m.shims);
        lift::registerDdrawShims(m.shims);
        if (!hook("kernel32", "LoadLibraryA", kProcLoadLibrary)) return false;
        if (!hook("kernel32", "GetProcAddress", kProcGetProcAddress)) return false;
        if (!hook("ddraw", "DirectDrawCreate", kProcDirectDrawCreate)) return false;
        return true;
    }

    // 固定桩 EA（动态导出路径要能按号回查）—— ⛔ 不写块缓存：本夹具按桩 EA 直调。
    bool hook(const char* module, const char* name, std::uint32_t ea) {
        lift::ShimDef* d = m.shims.findMutable(module, name);
        if (!d) return false;
        d->stub_ea = ea;
        return true;
    }

    std::uint32_t placeData(const void* p, std::size_t n) {
        const std::uint32_t ea = data_ea;
        const std::uint32_t aligned = (static_cast<std::uint32_t>(n) + 15u) & ~15u;
        if (!m.placeData(ea, p, n)) {
            err = m.err;
            return 0;
        }
        data_ea += (aligned < kDataStride) ? aligned : kDataStride;
        return ea;
    }
    std::uint32_t placeU32(std::uint32_t v) { return placeData(&v, 4); }
    std::uint32_t placeString(const char* s) { return placeData(s, std::string(s).size() + 1); }
    std::uint32_t placeBytes(const std::vector<std::uint8_t>& v) { return placeData(v.data(), v.size()); }
    std::uint32_t placeRect(int l, int t, int r, int b) {
        const std::uint32_t v[4] = {static_cast<std::uint32_t>(l), static_cast<std::uint32_t>(t),
                                    static_cast<std::uint32_t>(r), static_cast<std::uint32_t>(b)};
        return placeData(v, sizeof(v));
    }
    // 锁住一块 surface 的像素窗口（用于 canary 快照 / 断言）
    bool readPixels(std::uint32_t surf, std::uint32_t* ptr, std::uint32_t* pitch, int* w, int* h) {
        std::uint32_t bpp = 0;
        return lockPixels(surf, ptr, pitch, w, h, &bpp);
    }
    // 把 surface 的整块像素（含行尾 padding）做 FNV-1a（确定性；只读 guest 内存）
    bool hashSurface(std::uint32_t surf, std::uint64_t* out) {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        if (!readPixels(surf, &ptr, &pitch, &w, &h)) return false;
        std::uint64_t hash = 0xCBF29CE484222325ull;
        for (std::uint32_t i = 0; i < pitch * static_cast<std::uint32_t>(h); ++i) {
            hash ^= m.mem.rd8(ptr + i);
            hash *= 0x100000001B3ull;
        }
        *out = hash;
        return unlock(surf, ptr) == 0;
    }

    // 直调前按"一轮 run 的起点"重置（本夹具没有 run loop；判响亮停读 `cpu.running` / `stop_kind`）。
    // ★ 夹具侧失败（桩 EA 没登记 / stdcall argc 不符 / def id 不存在）只会置 `m.ok=false` 并返回 0
    //   ⇒ 若某步**期望正好是 0** 就会静默通过 ⇒ 每次直调后响亮断言 `m.ok`（与 d3d9 / d3dx9 同一道
    //   防假绿；负向用例期望的是 shim 返回值，那些路径 `m.ok` 仍为 true）。
    std::uint32_t callEa(std::uint32_t stub_ea, const std::vector<std::uint32_t>& args) {
        m.cpu.running = true;
        m.cpu.stop_kind = lift::HostStopKind::None;
        const std::uint32_t ret = m.invokeEaV(stub_ea, args);
        LIFT_CHECK(m.ok);
        return ret;
    }

    // ①②③… 调用点：guest 侧的 COM 调用 `mov eax,[vtbl]; push args…; push obj; call [eax+off]`
    // 的直调等价物：**读槽拿桩 EA** → 直调（参数 = `this` + args，源码顺序）。⛔ 不生成机器码。
    std::uint32_t method(std::uint32_t obj, std::uint32_t offset,
                         const std::vector<std::uint32_t>& args) {
        const std::uint32_t vtbl = m.mem.rd32(obj);
        const std::uint32_t slot = m.mem.rd32(vtbl + offset);
        std::vector<std::uint32_t> all;
        all.push_back(obj);
        all.insert(all.end(), args.begin(), args.end());
        return callEa(slot, all);
    }

    // ① LoadLibraryA + GetProcAddress + DirectDrawCreate（动态导出：按号直调 thunk）
    bool createDirectDraw() {
        const std::uint32_t mod = placeString("DDRAW.DLL");
        const std::uint32_t proc = placeString("DirectDrawCreate");
        const std::uint32_t out = placeU32(0);
        const std::uint32_t hmod = callEa(kProcLoadLibrary, {mod});
        LIFT_CHECK_NE_U32(hmod, 0u);
        thunk = callEa(kProcGetProcAddress, {hmod, proc});
        LIFT_CHECK_NE_U32(thunk, 0u);
        // lpGUID = 0（引擎传 0 或 2；这里用 0）/ lplpDD = out / pUnkOuter = 0
        const std::uint32_t hr = callEa(thunk, {0u, out, 0u});
        LIFT_CHECK_EQ_U32(hr, 0u);
        device = m.mem.rd32(out);
        LIFT_CHECK_NE_U32(device, 0u);
        if (device) vtable = m.mem.rd32(device);
        LIFT_CHECK_NE_U32(vtable, 0u);
        return device != 0 && thunk != 0;
    }

    // ② CreateSurface：desc 在 guest 里填（dwSize=108 / dwFlags=7 / 宽高 / caps）
    std::uint32_t createSurface(int w, int h, std::uint32_t caps, std::uint32_t* out_obj = nullptr) {
        std::vector<std::uint8_t> desc(lift::ddraw::kDescBytes, 0);
        auto wr = [&desc](std::uint32_t off, std::uint32_t v) {
            for (int i = 0; i < 4; ++i)
                desc[off + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
        };
        wr(lift::ddraw::kOffSize, lift::ddraw::kDescBytes);
        wr(lift::ddraw::kOffFlags, lift::ddraw::kDdsdCaps | lift::ddraw::kDdsdWidth | lift::ddraw::kDdsdHeight);
        wr(lift::ddraw::kOffWidth, static_cast<std::uint32_t>(w));
        wr(lift::ddraw::kOffHeight, static_cast<std::uint32_t>(h));
        wr(lift::ddraw::kOffCaps, caps);
        const std::uint32_t desc_ea = placeBytes(desc);
        const std::uint32_t out = placeU32(0);
        const std::uint32_t hr = method(device, 24u, {desc_ea, out, 0u});
        const std::uint32_t obj = m.mem.rd32(out);
        if (out_obj) *out_obj = obj;
        if (hr != 0) return hr;
        LIFT_CHECK_NE_U32(obj, 0u);
        return hr;
    }

    // 一块零初始化、dwSize=108 的 DDSURFACEDESC（真机要求调用方先填 dwSize）
    std::uint32_t newDesc() {
        std::vector<std::uint8_t> desc(lift::ddraw::kDescBytes, 0);
        desc[lift::ddraw::kOffSize + 0] = static_cast<std::uint8_t>(lift::ddraw::kDescBytes & 0xFF);
        desc[lift::ddraw::kOffSize + 1] = static_cast<std::uint8_t>((lift::ddraw::kDescBytes >> 8) & 0xFF);
        return placeBytes(desc);
    }

    // Lock 一次拿像素视图（desc 在 guest 里）
    bool lockPixels(std::uint32_t surf, std::uint32_t* ptr, std::uint32_t* pitch, int* w, int* h,
                    std::uint32_t* bpp) {
        const std::uint32_t desc_ea = newDesc();
        const std::uint32_t hr = method(surf, 100u, {0u, desc_ea, lift::ddraw::kLockWait, 0u});
        LIFT_CHECK_EQ_U32(hr, 0u);
        *ptr = m.mem.rd32(desc_ea + lift::ddraw::kOffLpSurface);
        *pitch = m.mem.rd32(desc_ea + lift::ddraw::kOffPitch);
        *w = static_cast<int>(m.mem.rd32(desc_ea + lift::ddraw::kOffWidth));
        *h = static_cast<int>(m.mem.rd32(desc_ea + lift::ddraw::kOffHeight));
        *bpp = m.mem.rd32(desc_ea + lift::ddraw::kOffPixelFormat + lift::ddraw::kPfBitCount);
        return hr == 0;
    }

    std::uint32_t unlock(std::uint32_t surf, std::uint32_t ptr) {
        return method(surf, 128u, {ptr});
    }

    void fillSurface(std::uint32_t surf, std::uint32_t value, int count) {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
        const int total = (count > 0 && count < w * h) ? count : w * h;
        for (int i = 0; i < total; ++i) {
            const int x = i % w;
            const int y = i / w;
            m.mem.wr32(ptr + static_cast<std::uint32_t>(y) * pitch + static_cast<std::uint32_t>(x) * 4u,
                         value);
        }
        LIFT_CHECK_EQ_U32(unlock(surf, ptr), 0u);
    }
};

// ---------------------------------------------------------------------------------------
// ① 动态导出 + DirectDrawCreate + QI + Release（refcount）
// ---------------------------------------------------------------------------------------
void caseCreateAndQueryInterface() {
    lift_test::g_current_case = "ddraw/create+qi+release";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    LIFT_CHECK_EQ_U32(f.m.cpu.com->refCount(f.device), 1u);

    // IID_IDirectDraw2（与 AGE.EXE 在 0x52E268 的 16 字节一致；SDK ddraw.h 交叉核对）
    const std::uint8_t iid[16] = {0xE0, 0xF3, 0xA6, 0xB3, 0x43, 0x2B, 0xCF, 0x11,
                                  0xA2, 0xDE, 0x00, 0xAA, 0x00, 0xB9, 0x33, 0x56};
    const std::uint32_t iid_ea = f.placeBytes(std::vector<std::uint8_t>(iid, iid + 16));
    const std::uint32_t ppv = f.placeU32(0xDEADBEEF);

    // QI(IID_IDirectDraw2) 必须成功（引擎的「IDirectDraw2の作成に失敗しました」）
    LIFT_CHECK_EQ_U32(f.method(f.device, 0u, {iid_ea, ppv}), 0u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(ppv), f.device);
    LIFT_CHECK_EQ_U32(f.m.cpu.com->refCount(f.device), 2u);

    // 引擎随后 Release 原对象 ⇒ 回到 1
    LIFT_CHECK_EQ_U32(f.method(f.device, 8u, {}), 1u);
    LIFT_CHECK_EQ_U32(f.m.cpu.com->refCount(f.device), 1u);
    LIFT_CHECK(f.m.cpu.com->find(f.device));

    // 未知 IID ⇒ E_NOINTERFACE（0x80004002），且不写 ppv
    std::uint8_t bogus[16] = {0};
    bogus[0] = 0x42;
    const std::uint32_t bogus_ea = f.placeBytes(std::vector<std::uint8_t>(bogus, bogus + 16));
    const std::uint32_t ppv2 = f.placeU32(0xDEADBEEF);
    LIFT_CHECK_EQ_U32(f.method(f.device, 0u, {bogus_ea, ppv2}), 0x80004002u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(ppv2), 0u);

    // 再 Release 一次 ⇒ refcount 到 0，对象被释放（guest 堆归还）
    LIFT_CHECK_EQ_U32(f.method(f.device, 8u, {}), 0u);
    LIFT_CHECK(!f.m.cpu.com->find(f.device));
    LIFT_CHECK_EQ_U32(f.m.cpu.com->objectCount(), 0u);
}

// ---------------------------------------------------------------------------------------
// ② CreateSurface + QI(IID_IDirectDrawSurface3)
// ---------------------------------------------------------------------------------------
void caseCreateSurface() {
    lift_test::g_current_case = "ddraw/create-surface+qi";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t surf = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(64, 48, 0x00000040u /* OFFSCREENPLAIN */, &surf), 0u);
    if (surf == 0) return;
    const std::uint8_t iid[16] = {0x00, 0x4E, 0x04, 0xDA, 0xB2, 0x69, 0xD0, 0x11,
                                  0xA1, 0xD5, 0x00, 0xAA, 0x00, 0xB8, 0xDF, 0xBB};
    const std::uint32_t iid_ea = f.placeBytes(std::vector<std::uint8_t>(iid, iid + 16));
    const std::uint32_t ppv = f.placeU32(0);
    LIFT_CHECK_EQ_U32(f.method(surf, 0u, {iid_ea, ppv}), 0u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(ppv), surf);
    LIFT_CHECK_EQ_U32(f.m.cpu.com->refCount(surf), 2u);
    // 引擎随后 Release 原对象 ⇒ 1
    LIFT_CHECK_EQ_U32(f.method(surf, 8u, {}), 1u);
    // GetCaps(+56) 回填的是创建时请求的 caps（引擎 0x43CB10 用它判 0x4000/0x800）
    const std::uint32_t caps_ea = f.placeU32(0);
    LIFT_CHECK_EQ_U32(f.method(surf, 56u, {caps_ea}), 0u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(caps_ea), 0x00000040u);
    // 像素在 guest 内存：Lock 的 lpSurface 指向 arena（非宿主指针），pitch = 64*4
    std::uint32_t ptr = 0;
    std::uint32_t pitch = 0;
    int w = 0;
    int h = 0;
    std::uint32_t bpp = 0;
    LIFT_CHECK(f.lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
    LIFT_CHECK_EQ_U32(pitch, 256u);
    LIFT_CHECK_EQ_I64(w, 64);
    LIFT_CHECK_EQ_I64(h, 48);
    LIFT_CHECK_EQ_U32(bpp, 32u);
    // ★ 判据跟着**模型常量**走（`GuestLayout::arena_base/arena_size`，唯一真源在 `runtime/image.h`）：
    //   ⛔ 这里不抄字面量 —— 容量 / 基址是自定模型，会随工作集调整；要断言的是"像素在 arena 里"这条关系。
    const lift::GuestLayout& layout = f.m.layout;
    LIFT_CHECK(ptr >= layout.arena_base && ptr < layout.arena_base + layout.arena_size);  // SurfaceArena 区间
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);
}

// ---------------------------------------------------------------------------------------
// ②b GetSurfaceDesc 回填 SetColorKey 存下的色键（DDSD_CKSRCBLT / DDSD_CKDESTBLT + DDCOLORKEY）
//   修前：flags 只含 Caps/Height/Width/Pitch/PixelFormat，四个 DDCOLORKEY 槽不写 ⇒ 调用方
//   看到"没有色键"。
// ---------------------------------------------------------------------------------------
void caseGetSurfaceDescColorKey() {
    lift_test::g_current_case = "ddraw/get-surface-desc-colorkey";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t surf = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(4, 4, 0x00000040u /* OFFSCREENPLAIN */, &surf), 0u);
    if (surf == 0) return;

    // 未设色键：flags 不含两个 CK 位
    const std::uint32_t desc = f.newDesc();
    LIFT_CHECK_EQ_U32(f.method(surf, 88u, {desc}), 0u);  // GetSurfaceDesc
    std::uint32_t flags = f.m.mem.rd32(desc + lift::ddraw::kOffFlags);
    LIFT_CHECK_EQ_U32(flags & lift::ddraw::kDdsdCkSrcBlt, 0u);
    LIFT_CHECK_EQ_U32(flags & lift::ddraw::kDdsdCkDestBlt, 0u);

    // DDCOLORKEY = low/high 两个 DWORD；先只设源色键
    auto putKey = [&f](std::uint32_t low, std::uint32_t high) {
        std::vector<std::uint8_t> k(8, 0);
        for (int i = 0; i < 4; ++i) {
            k[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((low >> (8 * i)) & 0xFFu);
            k[4 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((high >> (8 * i)) & 0xFFu);
        }
        return f.placeBytes(k);
    };
    const std::uint32_t key_ea = putKey(kGreen, kGreen);
    LIFT_CHECK_EQ_U32(f.method(surf, 116u, {lift::ddraw::kCkSrcBlt, key_ea}), 0u);  // SetColorKey
    LIFT_CHECK_EQ_U32(f.method(surf, 88u, {desc}), 0u);
    flags = f.m.mem.rd32(desc + lift::ddraw::kOffFlags);
    LIFT_CHECK_NE_U32(flags & lift::ddraw::kDdsdCkSrcBlt, 0u);   // 源位被置
    LIFT_CHECK_EQ_U32(flags & lift::ddraw::kDdsdCkDestBlt, 0u);  // 目标位不该被置
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkSrcBlt, kGreen);
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkSrcBlt + 4u, kGreen);

    // 再同时设源 / 目标：两个 DDSD 位与两个 DDCOLORKEY 都要逐值回填
    const std::uint32_t both_key = putKey(kBlue, kGreen);
    LIFT_CHECK_EQ_U32(f.method(surf, 116u, {lift::ddraw::kCkSrcBlt | lift::ddraw::kCkDestBlt, both_key}), 0u);
    LIFT_CHECK_EQ_U32(f.method(surf, 88u, {desc}), 0u);
    flags = f.m.mem.rd32(desc + lift::ddraw::kOffFlags);
    LIFT_CHECK_NE_U32(flags & lift::ddraw::kDdsdCkSrcBlt, 0u);
    LIFT_CHECK_NE_U32(flags & lift::ddraw::kDdsdCkDestBlt, 0u);
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkSrcBlt, kBlue);
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkSrcBlt + 4u, kGreen);
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkDestBlt, kBlue);
    LIFT_CHECK_MEM_U32(f.m.mem, desc + lift::ddraw::kOffCkDestBlt + 4u, kGreen);
}

// ---------------------------------------------------------------------------------------
// ③ SetColorKey + Blt：键色不拷贝
// ---------------------------------------------------------------------------------------
void caseBltColorKey() {
    lift_test::g_current_case = "ddraw/blt-colorkey";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t dst = 0;
    std::uint32_t src = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(4, 4, 0x40u, &dst), 0u);
    LIFT_CHECK_EQ_U32(f.createSurface(4, 4, 0x40u, &src), 0u);
    if (!dst || !src) return;
    // 目标先填已知色；源：第 0 个像素是键色，其余是另一色
    f.fillSurface(dst, kBlue, 16);
    {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(f.lockPixels(src, &ptr, &pitch, &w, &h, &bpp));
        for (int i = 0; i < 16; ++i) {
            const std::uint32_t v = (i == 0) ? kGreen : 0x55667788u;
            f.m.mem.wr32(ptr + static_cast<std::uint32_t>(i / 4) * pitch +
                               static_cast<std::uint32_t>(i % 4) * 4u,
                           v);
        }
        LIFT_CHECK_EQ_U32(f.unlock(src, ptr), 0u);
    }
    // SetColorKey(+116) flags=8（DDCKEY_SRCBLT），键色 = 0x0000FF00
    // DDCOLORKEY 是**两个连续的 DWORD**（dwColorSpaceLowValue / HighValue），所以一次放 8 字节
    const std::uint32_t key_ea = f.placeBytes([&] {
        std::vector<std::uint8_t> k(8, 0);
        for (int i = 0; i < 4; ++i) {
            k[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((kGreen >> (8 * i)) & 0xFF);
            k[4 + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((kGreen >> (8 * i)) & 0xFF);
        }
        return k;
    }());
    LIFT_CHECK_EQ_U32(f.method(src, 116u, {8u, key_ea}), 0u);
    // Blt(+20)：dest, src, srcRect=NULL, flags=DDBLT_KEYSRC(0x8000), fx=NULL
    LIFT_CHECK_EQ_U32(f.method(dst, 20u, {0u, src, 0u, 0x00008000u, 0u}), 0u);
    {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(f.lockPixels(dst, &ptr, &pitch, &w, &h, &bpp));
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr), kBlue);          // ★ 键色位置**不变**
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + 4u), 0x55667788u);
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + 3u * pitch + 12u), 0x55667788u);
        LIFT_CHECK_EQ_U32(f.unlock(dst, ptr), 0u);
    }
    // 不带 KEYSRC 再 Blt 一次 ⇒ 键色**也要拷**（证明上面的"不变"来自键，不是"什么都没拷"）
    LIFT_CHECK_EQ_U32(f.method(dst, 20u, {0u, src, 0u, 0u, 0u}), 0u);
    {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(f.lockPixels(dst, &ptr, &pitch, &w, &h, &bpp));
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr), kGreen);
        LIFT_CHECK_EQ_U32(f.unlock(dst, ptr), 0u);
    }
}

// ---------------------------------------------------------------------------------------
// ④ BltFast 越界裁剪 + canary（不越界写）
// ---------------------------------------------------------------------------------------
void caseBltFastClip() {
    lift_test::g_current_case = "ddraw/bltfast-clip";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t dst = 0;
    std::uint32_t src = 0;
    std::uint32_t canary = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(8, 8, 0x40u, &dst), 0u);
    LIFT_CHECK_EQ_U32(f.createSurface(4, 4, 0x40u, &src), 0u);
    LIFT_CHECK_EQ_U32(f.createSurface(8, 8, 0x40u, &canary), 0u);  // 后一块：越界写会踩到它
    if (!dst || !src || !canary) return;
    f.fillSurface(dst, 0xAAAAAAAAu, 64);
    f.fillSurface(canary, 0xCAFEBABEu, 64);
    {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(f.lockPixels(src, &ptr, &pitch, &w, &h, &bpp));
        for (int i = 0; i < 16; ++i)
            f.m.mem.wr32(ptr + static_cast<std::uint32_t>(i / 4) * pitch +
                               static_cast<std::uint32_t>(i % 4) * 4u,
                           0x100u + static_cast<std::uint32_t>(i));
        LIFT_CHECK_EQ_U32(f.unlock(src, ptr), 0u);
    }
    std::uint64_t canary_before = 0;
    LIFT_CHECK(f.hashSurface(canary, &canary_before));

    // 情形 A：源矩形 {2,2,6,6} 超出 4x4 源 ⇒ 夹到 {2,2,4,4}；目标起点 (7,7) 只写 (7,7)
    const std::uint32_t sr = f.placeRect(2, 2, 6, 6);
    LIFT_CHECK_EQ_U32(f.method(dst, 28u, {7u, 7u, src, sr, 0u}), 0u);
    // 情形 B：整块拷贝到 (0,0)，源矩形完全在内 ⇒ dest(0..3,0..3) 全部覆盖
    LIFT_CHECK_EQ_U32(f.method(dst, 28u, {0u, 0u, src, 0u, 0u}), 0u);
    {
        std::uint32_t ptr = 0;
        std::uint32_t pitch = 0;
        int w = 0;
        int h = 0;
        std::uint32_t bpp = 0;
        LIFT_CHECK(f.lockPixels(dst, &ptr, &pitch, &w, &h, &bpp));
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + 7u * pitch + 7u * 4u), 0x100u + 10u);  // src(2,2)
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + static_cast<std::uint32_t>(y) * pitch +
                                                 static_cast<std::uint32_t>(x) * 4u),
                                  0x100u + static_cast<std::uint32_t>(y * 4 + x));
        // (4,0) 没被写（情形 B 只覆盖 0..3）
        LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + 4u * 4u), 0xAAAAAAAAu);
        LIFT_CHECK_EQ_U32(f.unlock(dst, ptr), 0u);
    }
    std::uint64_t canary_after = 0;
    LIFT_CHECK(f.hashSurface(canary, &canary_after));
    LIFT_CHECK(canary_before == canary_after);  // ★ 不越界写（后一块 surface 逐字节未变）
}

// ---------------------------------------------------------------------------------------
// ⑤ Lock / Unlock：desc 往返、嵌套锁、多余 Unlock 的真实 DDERR
// ---------------------------------------------------------------------------------------
void caseLockUnlock() {
    lift_test::g_current_case = "ddraw/lock-unlock";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t surf = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(5, 3, 0x40u, &surf), 0u);
    if (surf == 0) return;
    std::uint32_t ptr = 0;
    std::uint32_t pitch = 0;
    int w = 0;
    int h = 0;
    std::uint32_t bpp = 0;
    LIFT_CHECK(f.lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
    LIFT_CHECK_EQ_U32(pitch, 20u);  // 5 * 4
    LIFT_CHECK_EQ_I64(w, 5);
    LIFT_CHECK_EQ_I64(h, 3);
    LIFT_CHECK_EQ_U32(bpp, 32u);

    // 嵌套锁：第二次 Lock 返回同一个 lpSurface；两次 Unlock 都成功，第三次失败
    const std::uint32_t desc_ea = f.newDesc();
    LIFT_CHECK_EQ_U32(f.method(surf, 100u, {0u, desc_ea, 1u, 0u}), 0u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(desc_ea + lift::ddraw::kOffLpSurface), ptr);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0x88760248u);  // DDERR_NOTLOCKED

    // 像素写入后重新 Lock 能读回（lpSurface 指向 guest 内存）
    LIFT_CHECK(f.lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
    f.m.mem.wr32(ptr, 0x12345678u);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);
    LIFT_CHECK(f.lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr), 0x12345678u);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);

    // 越界矩形 ⇒ 真实 DDERR_INVALIDRECT（0x88760096）
    const std::uint32_t bad = f.placeRect(100, 100, 120, 120);
    const std::uint32_t desc2 = f.newDesc();
    LIFT_CHECK_EQ_U32(f.method(surf, 100u, {bad, desc2, 1u, 0u}), 0x88760096u);
    // 参数非法（desc 为 NULL）⇒ DDERR_INVALIDPARAMS
    LIFT_CHECK_EQ_U32(f.method(surf, 100u, {0u, 0u, 1u, 0u}), 0x80070057u);
}

// ---------------------------------------------------------------------------------------
// ⑥ GetDC / ReleaseDC：配对 + HDC 能折算回同一块像素
// ---------------------------------------------------------------------------------------
void caseGetDc() {
    lift_test::g_current_case = "ddraw/getdc-release";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t surf = 0;
    LIFT_CHECK_EQ_U32(f.createSurface(8, 4, 0x40u, &surf), 0u);
    if (surf == 0) return;
    const std::uint32_t out = f.placeU32(0);
    LIFT_CHECK_EQ_U32(f.method(surf, 68u, {out}), 0u);
    const std::uint32_t hdc = f.m.mem.rd32(out);
    LIFT_CHECK_NE_U32(hdc, 0u);
    // 第二次 GetDC ⇒ 同一个 HDC（引用计数 +1）
    const std::uint32_t out2 = f.placeU32(0);
    LIFT_CHECK_EQ_U32(f.method(surf, 68u, {out2}), 0u);
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(out2), hdc);
    // 有 DC 时 Lock 必须失败（DDERR_SURFACEBUSY = 0x887601AE）
    const std::uint32_t desc = f.newDesc();
    LIFT_CHECK_EQ_U32(f.method(surf, 100u, {0u, desc, 1u, 0u}), 0x887601AEu);
    // P1→P2 接缝：HDC 能折算回**同一块** surface 像素
    lift::ddraw::DcInfo info;
    LIFT_CHECK(lift::ddraw::dcInfo(f.m.cpu, hdc, &info));
    LIFT_CHECK_EQ_U32(info.pitch, 32u);  // 8*4
    LIFT_CHECK_EQ_I64(info.width, 8);
    LIFT_CHECK_EQ_I64(info.height, 4);
    LIFT_CHECK_EQ_U32(info.format.bpp, 32u);
    // 往那块像素写一个值，ReleaseDC 后 Lock 能读到（DC 与 surface 是同一块内存）
    f.m.mem.wr32(info.pixels_ea + 3u * info.pitch + 4u, 0x0BADF00Du);
    LIFT_CHECK_EQ_U32(f.method(surf, 104u, {hdc}), 0u);
    LIFT_CHECK_EQ_U32(f.method(surf, 104u, {hdc}), 0u);
    LIFT_CHECK_EQ_U32(f.method(surf, 104u, {hdc}), 0x88760082u);  // 多于 GetDC ⇒ DDERR_INVALIDOBJECT
    std::uint32_t ptr = 0;
    std::uint32_t pitch = 0;
    int w = 0;
    int h = 0;
    std::uint32_t bpp = 0;
    LIFT_CHECK(f.lockPixels(surf, &ptr, &pitch, &w, &h, &bpp));
    LIFT_CHECK_EQ_U32(f.m.mem.rd32(ptr + 3u * pitch + 4u), 0x0BADF00Du);
    LIFT_CHECK_EQ_U32(f.unlock(surf, ptr), 0u);
}

// ---------------------------------------------------------------------------------------
// ⑦ Flip：frameCount +1 / 两次运行 guest primary 内容相同
// ---------------------------------------------------------------------------------------
struct FlipResult {
    bool ok = false;
    std::uint64_t frames = 0;
    std::uint64_t hash = 0;
};

FlipResult runFlipFixture() {
    FlipResult r;
    Fixture f;
    if (!f.boot()) return r;
    if (!f.createDirectDraw()) return r;
    if (f.device == 0) return r;
    std::uint32_t primary = 0;
    if (f.createSurface(4, 4, 0x00000200u /* PRIMARYSURFACE */, &primary) != 0) return r;
    if (primary == 0) return r;
    // 确定性地填 primary（Lock → 写像素 → Unlock）
    std::uint32_t ptr = 0;
    std::uint32_t pitch = 0;
    int w = 0;
    int h = 0;
    std::uint32_t bpp = 0;
    if (!f.lockPixels(primary, &ptr, &pitch, &w, &h, &bpp)) return r;
    for (int i = 0; i < w * h; ++i)
        f.m.mem.wr32(ptr + static_cast<std::uint32_t>(i / w) * pitch +
                           static_cast<std::uint32_t>(i % w) * 4u,
                       0x300u + static_cast<std::uint32_t>(i));
    if (f.unlock(primary, ptr) != 0) return r;
    // Flip(+44)：back=NULL, flags=DDFLIP_WAIT(1)
    if (f.method(primary, 44u, {0u, 1u}) != 0) return r;
    r.frames = f.m.presenter().frameCount();
    // ★ 确定性判据直接取 guest primary（DDraw 没有 GPU 镜像 ⇒ guest 就是权威），⛔ 不再读宿主 hash。
    //   COM 对象 EA ≠ arena EA ⇒ 先 `surfaceInfo` 取 `arena`，再在 SurfaceArena 里找那块像素。
    lift::ddraw::SurfaceInfo si;
    if (!lift::ddraw::surfaceInfo(f.m.cpu, primary, &si, nullptr)) return r;
    const lift::GuestSurface* gs = f.m.surfaces().find(si.arena);
    if (gs == nullptr) return r;
    r.hash = f.m.surfaces().hash(*gs);
    // 第二次 Flip（内容不变）⇒ 同一个值
    if (f.method(primary, 44u, {0u, 1u}) != 0) return r;
    r.frames = f.m.presenter().frameCount();
    if (f.m.surfaces().hash(*gs) != r.hash) return r;
    r.ok = true;

    // 非 primary 的 Flip ⇒ DDERR_NOTFLIPPABLE
    std::uint32_t off = 0;
    if (f.createSurface(4, 4, 0x40u, &off) == 0 && off != 0) {
        if (f.method(off, 44u, {0u, 1u}) != 0x88760246u) r.ok = false;
    }
    return r;
}

void caseFlip() {
    lift_test::g_current_case = "ddraw/flip";
    const FlipResult a = runFlipFixture();
    LIFT_CHECK(a.ok);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(a.frames), 2u);
    LIFT_CHECK_NE_U32(static_cast<std::uint32_t>(a.hash), 0u);
    const FlipResult b = runFlipFixture();
    LIFT_CHECK(b.ok);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(b.frames), static_cast<std::uint32_t>(a.frames));
    LIFT_CHECK(a.hash == b.hash);  // ★ 确定性：两台新机器同输入 ⇒ guest primary 同值
}

// ---------------------------------------------------------------------------------------
// ⑦' `--max-frames`：**权威在 Present shim 里**（与 D3D9 同形），Flip 之后置停。
//
// ★ 先红后绿：修前 DDraw Flip 只 `present()` + `kDevFlips`，不比对 `max_frames`
//   ⇒ 帧数照加、`cpu.running` 仍真，这一条必红。补上 4 行后绿。
// ★ 判据 = `!running` + `stop_why == "max-frames"` + 帧数**恰好**到上限（⛔ 不多跑一帧）。
// ★ 2C-B：执行面是直调（`Fixture::method`）⇒ 只断言置位点写的 `X86` 字段；旧的
//   `RunResult.reason == Stopped`（解释器循环的收口）随 `Machine` 一起删。
// ---------------------------------------------------------------------------------------
void caseMaxFrames() {
    lift_test::g_current_case = "ddraw/max-frames-stop";
    Fixture f;
    LIFT_CHECK(f.boot());
    LIFT_CHECK(f.createDirectDraw());
    if (f.device == 0) return;
    std::uint32_t primary = 0;
    if (f.createSurface(4, 4, 0x00000200u /* PRIMARYSURFACE */, &primary) != 0) return;
    LIFT_CHECK_NE_U32(primary, 0u);
    if (primary == 0) return;
    // 第一次 Flip：不在上限档（max_frames 缺省 0）⇒ 照常不动 running。
    LIFT_CHECK_EQ_U32(f.method(primary, 44u, {0u, 1u}), 0u);
    const std::uint64_t first_frames = f.m.presenter().frameCount();
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(first_frames), 1u);

    // 上限 = 当前 +1 ⇒ **第二次** Flip 的 present 之后 shim 自己置停（权威 = `ddraw_surface.cpp`
    // 的 Flip 尾部，与 `d3d9.cpp` 的 Present 逐字同形）。
    // ★ 2C-B：直调没有 run loop ⇒ 旧的 `RunResult.reason == Stopped` 那半（解释器循环的收口结果）
    //   已删；停因 / 帧数仍落在置位点写的同一份 `X86` 字段上：`running` / `stop_why`。
    f.m.cpu.shim.max_frames = static_cast<std::uint32_t>(first_frames + 1u);
    LIFT_CHECK_EQ_U32(f.method(primary, 44u, {0u, 1u}), 0u);

    LIFT_CHECK(!f.m.cpu.running);
    LIFT_CHECK(f.m.cpu.stop_why != nullptr);
    LIFT_CHECK(f.m.cpu.stop_why != nullptr && std::string(f.m.cpu.stop_why) == "max-frames");
    // 帧数**恰好**到上限：不许因为"两处都判"而多跑 / 因为没判而少跑。
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(f.m.presenter().frameCount()),
                      static_cast<std::uint32_t>(first_frames + 1u));
}

}  // namespace

int main() {
    using namespace lift_test;
    try {
        caseCreateAndQueryInterface();
        caseCreateSurface();
        caseGetSurfaceDescColorKey();
        caseBltColorKey();
        caseBltFastClip();
        caseLockUnlock();
        caseGetDc();
        caseFlip();
        caseMaxFrames();
        return finish("ddraw");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "DIAG uncaught std::exception: %s\n", e.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "DIAG uncaught non-std exception\n");
        return 1;
    }
}
