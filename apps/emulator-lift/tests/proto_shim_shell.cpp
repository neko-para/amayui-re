// C2-S5 B1 lifted fixture：**生成物**的 6 个 B1 import 槽经 `%ShimOut` 薄壳真调用。
//
// 夹具来源：`tools/make-shim-pe.mjs` 的合成 PE（6 个真实 KERNEL32 import + 6 个
// `call dword ptr [IAT 槽] ; ret` root），`lift-gen --proto-dabi 0x401000,...,0x401500`
// 生成 6 个 `@g_*` 与 6 个 `@shim_p0_*` 壳；本测试逐个调用 generation root。
//
// 判据（红 = B1 迁移的形状 / 运行期语义错）：
//   · 每个 root 必须真的经 `%ShimOut` 壳进入对应 shim（生成物形状在构建期由 S5 硬红守住；
//     运行期 6 个 root 各自调一次，EAX / guest 内存 / ESP / EIP 全部按 Win32 语义）。
//   · `InterlockedIncrement`：EAX = 旧值+1、guest 4 B 被改写、ESP 弹掉
//     `4`（call 返回地址）+ `4`（1 个 stdcall 参数）+ `4`（root 自己的 ret 弹返回地址）。
//     这里刻意按**完整调用帧**断言：`g_*` 入口 ESP0 放 arg0，`ESP0+4` 放 resume；
//     壳的 cleanup = 4 + 4 = 8，回到 `ESP0+4`；root 的 `ret` 再弹 resume ⇒ `ESP0+8`。
//   · 其余 5 槽也各跑一个真实实现（GetLocaleInfoA 写 guest 串 / Enter+Leave 写 CS 账本 /
//     SetEvent 改宿主事件对象 / InterlockedDecrement 读改写），补"只测一个代表槽"的缺口。
//
// ★ 缺 clang / node 时链接 `tests/ir/lift_shim_shell_stub.cpp`（`LIFT_SHIM_LIFTED` 未定义），
//   本测试 `LIFT_SKIP(77)`；CMake 侧 `SKIP_RETURN_CODE 77`。
#include <cstdint>
#include <cstring>

#include "aot/guest_state.h"
#include "aot/lift_abi.h"
#include "check.h"
#include "core/image.h"
#include "core/shims.h"
#include "core/x86.h"
#include "fake_x86.h"
#include "win32-shim/register.h"

namespace L = lift;

extern "C" L::proto::GuestRet g_401000(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401100(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401200(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401300(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401400(void* host, void* mem, std::uint32_t ret_ea);
extern "C" L::proto::GuestRet g_401500(void* host, void* mem, std::uint32_t ret_ea);

namespace {

using RootFn = L::proto::GuestRet (*)(void*, void*, std::uint32_t);

void put32(L::GuestMemory& mem, std::uint32_t ea, std::uint32_t v) {
    std::memcpy(mem.host(ea), &v, sizeof(v));
}

std::uint32_t get32(L::GuestMemory& mem, std::uint32_t ea) {
    std::uint32_t v = 0;
    std::memcpy(&v, mem.host(ea), sizeof(v));
    return v;
}

}  // namespace

int main() {
    using namespace lift_test;
    g_current_case = "proto-shim-shell";
#ifdef LIFT_SHIM_LIFTED
    lift_fixture::Bare m;
    LIFT_CHECK(m.ok);
    if (!m.ok) return finish("proto-shim-shell");
    L::X86& cpu = m.cpu;
    // 只注册 B1 六槽所在的族（不调 registerAotShims；这里要最小集）。
    L::registerErrorTlsShims(m.shims);  // InterlockedIncrement / Decrement
    L::registerSyncShims(m.shims);      // Enter/LeaveCriticalSection / SetEvent / CreateEventA
    L::registerStringShims(m.shims);    // GetLocaleInfoA
    constexpr std::uint32_t kImageBase = 0x00400000u;
    constexpr std::uint32_t kIatRva = 0x2080u;
    constexpr std::uint32_t kSlotEa = kImageBase + kIatRva;
    constexpr std::uint32_t kStubPage = lift_fixture::kStubBase;
    constexpr std::uint32_t kStubSlots = 0x400u;
    const char* const kNames[6] = {"GetLocaleInfoA",      "EnterCriticalSection", "LeaveCriticalSection",
                                   "SetEvent",            "InterlockedIncrement", "InterlockedDecrement"};
    // 合成 PeImage（与 PE 导入表同序；`bind()` 按这个顺序给槽发号）。
    m.image_.image_base = kImageBase;
    m.image_.imports.resize(6);
    for (int i = 0; i < 6; ++i) {
        m.image_.imports[i].module = "KERNEL32.dll";
        m.image_.imports[i].name = kNames[i];
        m.image_.imports[i].iat_rva = kIatRva + 4u * static_cast<std::uint32_t>(i);
    }
    std::uint8_t zeros[0x100] = {};
    LIFT_CHECK(m.placeData(0x00402000u, zeros, sizeof(zeros)));  // IAT 槽页
    LIFT_CHECK(m.placeData(0x0040FF00u, zeros, sizeof(zeros)));  // 栈窗口
    LIFT_CHECK(m.placeData(0x00420000u, zeros, sizeof(zeros)));  // CS / locale / 原子目标
    LIFT_CHECK(m.shims.bind(m.mem, m.image_, kStubPage, kStubSlots, &m.err));
    if (!m.err.empty()) std::fprintf(stderr, "bind: %s\n", m.err.c_str());
    for (int i = 0; i < 6; ++i) {
        const lift::ShimDef* d = m.shims.byImportIndex(i);
        LIFT_CHECK(d != nullptr && d->name == kNames[i]);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kSlotEa + 4u * static_cast<std::uint32_t>(i)),
                          d != nullptr ? d->stub_ea : 0u);
    }

    L::proto::HostCtx* h = static_cast<L::proto::HostCtx*>(L::lift_proto_host(&cpu));
    constexpr std::uint32_t kEsp0 = 0x0040FF80u;
    constexpr std::uint32_t kResume = 0x00401456u;

    // 每个 root：铺参数（arg0..argN-1 在 ESP0..，resume 在 ESP0+4N）、重置 canonical、
    // 调生成物。返回后检查 status / ESP / EIP（各 case 再查自己的 EAX / 内存）。
    auto callRoot = [&](RootFn fn, std::uint32_t root_ea, std::initializer_list<std::uint32_t> args) {
        const std::uint32_t n = static_cast<std::uint32_t>(args.size());
        std::uint32_t at = kEsp0;
        for (const std::uint32_t a : args) {
            put32(m.mem, at, a);
            at += 4u;
        }
        put32(m.mem, kEsp0 + 4u * n, kResume);
        std::memset(&h->state, 0, sizeof(h->state));
        h->state.r.r[4] = kEsp0;
        h->state.r.eip = root_ea;
        const L::proto::GuestRet r = fn(h, m.mem.host(0), kResume);
        LIFT_CHECK_EQ_U32(r.status, 0u);
        LIFT_CHECK_EQ_U32(h->state.r.eip, kResume);
        // 壳 cleanup = 4 + 4N；root 的 ret 再弹 resume（4） ⇒ ESP0 + 4N + 4。
        LIFT_CHECK_EQ_U32(h->state.r.r[4], kEsp0 + 4u * n + 4u);
        return r;
    };

    // ---- ① InterlockedIncrement（代表槽：无需 handle / CS 表，只需 committed 4 B）----
    g_current_case = "proto-shim-shell/interlocked-increment";
    {
        constexpr std::uint32_t kCell = 0x00420080u;
        put32(m.mem, kCell, 0x00000010u);
        callRoot(&g_401400, 0x00401400u, {kCell});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x00000011u);   // EAX = 新值
        LIFT_CHECK_EQ_U32(get32(m.mem, kCell), 0x00000011u);  // guest 4 B 被改写
    }

    // ---- ② InterlockedDecrement ----
    g_current_case = "proto-shim-shell/interlocked-decrement";
    {
        constexpr std::uint32_t kCell = 0x00420084u;
        put32(m.mem, kCell, 0x00000020u);
        callRoot(&g_401500, 0x00401500u, {kCell});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0x0000001Fu);
        LIFT_CHECK_EQ_U32(get32(m.mem, kCell), 0x0000001Fu);
    }

    // ---- ③ GetLocaleInfoA（写 guest 串；4 参 ⇒ 壳 cleanup = 20）----
    g_current_case = "proto-shim-shell/get-locale-info-a";
    {
        constexpr std::uint32_t kLocaleBuf = 0x00420020u;
        LIFT_CHECK(m.placeData(kLocaleBuf, zeros, 8));  // 清零（placeData 重新提交）
        callRoot(&g_401000, 0x00401000u, {0x00000409u, 0x0000000Eu, kLocaleBuf, 8u});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 2u);  // en-US decimal = "." + NUL
        LIFT_CHECK_EQ_U32(get32(m.mem, kLocaleBuf) & 0xFFFFu, 0x00002Eu);
    }

    // ---- ④ EnterCriticalSection（无 cs_table ⇒ guest 字段账本）----
    g_current_case = "proto-shim-shell/enter-critical-section";
    {
        constexpr std::uint32_t kCs = 0x00420000u;
        LIFT_CHECK(m.placeData(kCs, zeros, 0x18));
        callRoot(&g_401100, 0x00401100u, {kCs});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0u);  // void
        LIFT_CHECK_EQ_U32(m.mem.rd32(kCs + 8u), 1u);  // RecursionCount
        LIFT_CHECK_EQ_U32(m.mem.rd32(kCs + 12u), cpu.shim.thread_id);
    }

    // ---- ⑤ LeaveCriticalSection（配对 Enter，回到 rc=0 / owner=0）----
    g_current_case = "proto-shim-shell/leave-critical-section";
    {
        constexpr std::uint32_t kCs = 0x00420000u;
        callRoot(&g_401200, 0x00401200u, {kCs});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 0u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kCs + 8u), 0u);
        LIFT_CHECK_EQ_U32(m.mem.rd32(kCs + 12u), 0u);
    }

    // ---- ⑥ SetEvent（先 CreateEventA 拿句柄，再经 root 的壳调 SetEvent）----
    g_current_case = "proto-shim-shell/set-event";
    {
        const std::uint32_t ev = m.invoke("kernel32", "CreateEventA", {0u, 0u, 0u, 0u});
        LIFT_CHECK_NE_U32(ev, 0u);
        callRoot(&g_401300, 0x00401300u, {ev});
        LIFT_CHECK_EQ_U32(h->state.r.r[0], 1u);  // SetEvent 成功
    }

#else
    LIFT_SKIP("synthetic PE C2-S5 B1 shim-shell fixture not generated (clang/node missing)");
#endif
    return finish("proto-shim-shell");
}
