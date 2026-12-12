// emulator-lift · D3D9 的导出 + COM 方法 shim（M2 · 第一帧的前置）
//
// ★ 入口是**静态导入**：`d3d9!Direct3DCreate9`（本安装**唯一**的 d3d9 导入；`.lst` 0x498D0F）。
//   它由 `registerD3D9Shims` 登记进来（IAT 桩页），⛔ 不是动态导出表。
//
// ★ 方法表（偏移 = 槽序号*4；槽 0/1/2 = IUnknown）。**每一条都有 `.lst` 站点或明说"未取证"**：
//   IDirect3D9（SDK 顺序：IUnknown 3 + 14 个方法 ⇒ 17 槽，最后一个 CreateDevice 在 +0x40）
//     +0x00 QueryInterface / +0x04 AddRef / +0x08 Release   （0x498D01 用的是 [vtable+8] Release）
//     +0x10 GetAdapterCount                    ← 未取证（引擎不调；为"适配器数 = 1"给真值）
//     +0x18 GetAdapterModeCount   ★ 0x498462（`mov eax,[ecx+18h]`）→ 0x498468 call
//     +0x1C EnumAdapterModes      ★ 0x498486（`mov eax,[ecx+1Ch]`）→ 0x498489 call
//     +0x20 GetAdapterDisplayMode ★ 0x498D41（`mov eax,[ecx+20h]`）→ 0x498D44 call
//     +0x28 CheckDeviceFormat     ★ 0x49918D（文档 EA；本段 boot 还没走到）
//     +0x40 CreateDevice          ★ 0x497F44（`mov edx,[esi+40h]`）→ 0x497F47 call
//   IDirect3DDevice9（IUnknown 3 + 116 个方法 ⇒ 119 槽，最后 CreateQuery 在 +0x1D8）
//     +0x1C GetDeviceCaps         ★ 0x499123（`mov eax,[ecx+1Ch]`）→ 0x499126 call（只读 caps+0x58/0x5C）
//     +0x44 Present               ← 取证文档列的槽号（本段 boot 还没到；第一帧判据）
//     +0x50 SetDialogBoxMode      ★ 0x4990C5（`mov eax,[edx+50h]`）→ 0x4990C8 call（参数 = TRUE）
//     +0xAC Clear                 ★ 0x498B6D（`mov edx,[ecx+0ACh]`）→ 0x498B82 call
//                                  （push 序 = Count=0 / pRects=NULL / Flags=3 / Color=0 / Z=1.0f / Stencil=0）
//
// ★ 没填的槽 = `comUnsupported`（loud trap：打印 iface + 偏移 + 寄存器后停机器）。
//   ⛔ 绝不静默返回 0 —— 那会把"方法没实现"伪装成"方法返回 0 / D3DERR"。
// ★ **本文件不"假装成功"**：不支持的多重采样 / 交换效应 / 后缓冲数都返回**真机的失败码**并打日志；
//   没有深度缓冲时 Clear 的 ZBUFFER/STENCIL 位只记录（不谎称清了，见 runtime/d3d9.cpp）。
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/com.h"
#include "core/d3d_log.h"
#include "core/log.h"
#include "host/present.h"   // ★ `PresentSink::setGuestWindowMode`（Reset 的全屏同步点）
#include "win32-obj/d3d9.h"
#include "win32-obj/d3d9_pipeline.h"
#include "win32-obj/host_window.h"  // ★ Reset 同步点的 style 交叉核对（主窗口的 style 位）
#include "core/exec.h"
#include "core/memory.h"
#include "core/x86.h"
#include "win32-shim/d3d9_buffers.h"   // ★ 本文件**导出**的 VB/IB 对象工厂（定义在文件尾；见那个头）
#include "win32-shim/d3dx9_effect.h"  // P4 启动守卫（caps ⇒ 实现集的硬等式）
#include "win32-shim/d3dx9_surface.h"
#include "win32-shim/register.h"

namespace lift {
namespace {

// ---- IID（16 字节，内存里的字节序）----
// ★ 来源 = SDK d3d9.h（**按头文件推断**）：本段 boot 引擎**不做** QI（0x498D39 直接用返回的指针），
//   所以这两份 GUID 无法用 `.lst` 交叉验证。夹具用同一份常量做 QI（正反两向：本 IID 成功、别的 E_NOINTERFACE）。
// IID_IDirect3D9 = {81BDCBCA-64D4-426D-AE8D-AD0147F4275C}
constexpr std::uint8_t kIidDirect3D9[16] = {0xCA, 0xCB, 0xBD, 0x81, 0xD4, 0x64, 0x6D, 0x42,
                                            0xAE, 0x8D, 0xAD, 0x01, 0x47, 0xF4, 0x27, 0x5C};
// IID_IDirect3DDevice9 = {D0223B96-BF7A-43FD-92BD-A43B0D82B9EB}
constexpr std::uint8_t kIidDirect3DDevice9[16] = {0x96, 0x3B, 0x22, 0xD0, 0x7A, 0xBF, 0xFD, 0x43,
                                                  0x92, 0xBD, 0xA4, 0x3B, 0x0D, 0x82, 0xB9, 0xEB};
// IID_IUnknown = {00000000-0000-0000-C000-000000000046}
constexpr std::uint8_t kIidUnknown[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
// IID_IDirect3DVertexBuffer9 = {B64BB1B5-FD70-4DF6-BF91-19D0A12455E3}（SDK d3d9.h）
constexpr std::uint8_t kIidVertexBuffer9[16] = {0xB5, 0xB1, 0x4B, 0xB6, 0x70, 0xFD, 0xF6, 0x4D,
                                                0xBF, 0x91, 0x19, 0xD0, 0xA1, 0x24, 0x55, 0xE3};
// IID_IDirect3DIndexBuffer9 = {7C9DD65E-D3F7-4529-ACEE-785830ACDE35}（SDK d3d9.h）
constexpr std::uint8_t kIidIndexBuffer9[16] = {0x5E, 0xD6, 0x9D, 0x7C, 0xF7, 0xD3, 0x29, 0x45,
                                               0xAC, 0xEE, 0x78, 0x58, 0x30, 0xAC, 0xDE, 0x35};

// IDirect3DDevice9 的最后一个槽（#118 CreateQuery，+0x1D8 = 118*4）。
// ★ 为什么需要它：`ComRegistry::createObject` 只按**最大偏移**决定 vtable 有多少槽；
//   不显式占到 119 槽的话，引擎一旦调 +0xB0 之后的槽就会读到 vtable **之外**的堆字节
//   （那不是 loud trap，是野指针）。⇒ 用一条 `fn = nullptr` 的哨兵把 vtable 撑到接口的**真实大小**。
constexpr std::uint32_t kLastDeviceSlotOffset = 0x1D8u;

// ★ 逐调用日志 = **编译期开关** `LIFT_D3D9_LOG`（`core/d3d_log.h`），**默认 OFF**：
//   OFF 档调用点整体消失（实参不求值）；ON 档 + `--log-level debug` 才可见（级别仍是 Debug）。
//   ⛔ 门只包逐调用 helper；`d3d9Warn` / `d3d9Trap` 在门**外**（默认档必须看得见）。
#if LIFT_D3D9_LOG_ON
[[maybe_unused]] void d3d9LogImpl(const char* method, const char* fmt, ...) {
    // ★ 先判可见性、再拼前缀（口径同 `runtime/d3d9.cpp`）：`SetRenderState` 这类热路径每次成功
    //   都调这里，逐调用日志在 Debug ⇒ 默认 `warn` 下不可见，旧形状每次都白做一次 `snprintf`。
    if (!logVisible(LogLevel::Debug, LogD3d9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3d9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Debug, LogD3d9, prefix, fmt, ap);
    va_end(ap);
}
#define d3d9Log(...) d3d9LogImpl(__VA_ARGS__)
#else
#define d3d9Log(...) ((void)sizeof(::lift::d3d_log_detail::discard(__VA_ARGS__)))
#endif

// ★ **默认级别可见**的告警（`warn` 是默认日志级别；`d3d9Log` 是 Debug，默认看不见）。
//   用于"资源耗尽 / 状态块没能恢复"这类**本会静默**的事件（与流水线的 `pipeWarn` 同口径）。
void d3d9Warn(const char* method, const char* fmt, ...) {
    // 同上：`logVisible` 是唯一判据（Warn 默认可见 ⇒ 行为不变；分类过滤时省掉前缀拼接）。
    if (!logVisible(LogLevel::Warn, LogD3d9)) return;
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3d9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Warn, LogD3d9, prefix, fmt, ap);
    va_end(ap);
}

// ★ loud trap：状态崩坏 / 参数形态没实现 ⇒ 打印现场并停机器（⛔ 不静默返回 0）。
void d3d9Trap(X86& cpu, const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== unimplemented D3D9 call ===\n  %s\n  reason: ", method);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n  （⛔ 不静默返回 0；槽级缺口由 comUnsupported 报 iface+偏移）\n");
    dumpRegisters(cpu, stderr);
    dumpGuestStack(cpu, stderr, 24);
    cpu.running = false;
    cpu.stop_why = "unimplemented D3D9 call";
    // ★ 停机种类（纯宿主）：loud trap ⇒ 非正常结局（`StopReason::Trap`）。
    cpu.stop_kind = HostStopKind::Trap;
    ++cpu.shim.unimplemented_calls;
}

bool sameGuid(X86& cpu, std::uint32_t ea, const std::uint8_t (&want)[16]) {
    if (ea == 0 || !cpu.mem->committed(ea, 16)) return false;
    std::uint8_t got[16];
    cpu.mem->readBytes(ea, got, sizeof(got));
    for (int i = 0; i < 16; ++i)
        if (got[i] != want[i]) return false;
    return true;
}

// ---------------------------------------------------------------------------------------
// IUnknown
// ---------------------------------------------------------------------------------------
void shimQueryInterface(X86& cpu, ShimCall& call, const std::uint8_t (&face_iid)[16],
                        const char* face_name) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t riid = call.u32(1);
    const std::uint32_t ppv = call.u32(2);
    if (ppv == 0 || !cpu.mem->committed(ppv, 4)) {
        d3d9Log(face_name, "QueryInterface: ppvObj 为 NULL / 未提交 ⇒ E_INVALIDARG");
        call.result = d3d9::kInvalidArg;
        return;
    }
    cpu.mem->wr32(ppv, 0);
    if (riid == 0 || !cpu.mem->committed(riid, 16)) {
        d3d9Log(face_name, "QueryInterface: riid 为 NULL / 未提交 ⇒ E_INVALIDARG");
        call.result = d3d9::kInvalidArg;
        return;
    }
    const bool wanted = sameGuid(cpu, riid, face_iid) || sameGuid(cpu, riid, kIidUnknown);
    if (!wanted) {
        std::uint8_t got[16];
        cpu.mem->readBytes(riid, got, sizeof(got));
        d3d9Log(face_name,
                "QueryInterface: riid={%08X-%04X-%04X-...} 不是 %s 的接口 ⇒ E_NOINTERFACE",
                static_cast<unsigned>(got[0] | (got[1] << 8) | (got[2] << 16) |
                                      (static_cast<unsigned>(got[3]) << 24)),
                static_cast<unsigned>(got[4] | (got[5] << 8)),
                static_cast<unsigned>(got[6] | (got[7] << 8)), face_name);
        call.result = d3d9::kNoInterface;
        return;
    }
    if (!cpu.com || !cpu.com->addRef(cpu, self)) {
        d3d9Log(face_name, "QueryInterface: this=0x%08X 不是 ComRegistry 建出来的对象", self);
        call.result = d3d9::kNoInterface;
        return;
    }
    cpu.mem->wr32(ppv, self);
    call.result = d3d9::kOk;
}

void shimQueryInterface9(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidDirect3D9, "IDirect3D9");
}
void shimQueryInterfaceDevice9(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidDirect3DDevice9, "IDirect3DDevice9");
}
void shimQueryInterfaceVertexBuffer9(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidVertexBuffer9, "IDirect3DVertexBuffer9");
}
void shimQueryInterfaceIndexBuffer9(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidIndexBuffer9, "IDirect3DIndexBuffer9");
}

void shimAddRef(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->addRef(cpu, self)) {
        call.result = 0;
        return;
    }
    call.result = cpu.com->refCount(self);
}

// Release：到 0 时顺手回收设备状态块（后缓冲像素 + 状态块；对象本身由 ComRegistry 释放）
void shimRelease(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Log("Release", "this=0x%08X 不是本 ComRegistry 的对象（重复 Release / 野指针）⇒ 返回 0", self);
        call.result = 0;
        return;
    }
    const std::uint32_t user = cpu.com->userOf(self);
    const bool last = cpu.com->refCount(self) == 1u;
    if (!cpu.com->release(cpu, self)) {
        call.result = 0;
        return;
    }
    if (last && user != 0) d3d9::destroyDeviceState(cpu, user);
    call.result = last ? 0u : cpu.com->refCount(self);
}

// ---------------------------------------------------------------------------------------
// IDirect3D9
// ---------------------------------------------------------------------------------------
const std::vector<ComMethod>& direct3D9Methods();
const std::vector<ComMethod>& device9Methods();

void shimDirect3DCreate9(X86& cpu, ShimCall& call);

void shimGetAdapterCount(X86& cpu, ShimCall& call) {
    (void)cpu;
    call.result = 1u;  // 本模拟器只有一台虚拟显示设备
}

void shimGetAdapterModeCount(X86& cpu, ShimCall& call) {
    (void)cpu;  // 只用参数查表（模式表是宿主常量，不读 guest 内存）
    const std::uint32_t adapter = call.u32(1);
    const std::uint32_t format = call.u32(2);
    if (adapter != 0) {
        d3d9Log("GetAdapterModeCount", "Adapter=%u（本模拟器只有适配器 0）⇒ D3DERR_INVALIDCALL", adapter);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t n = d3d9::adapterModeCount(format);
    d3d9Log("GetAdapterModeCount", "Adapter=0 D3DFORMAT=%u ⇒ %u 个模式", format, n);
    call.result = n;
}

void shimEnumAdapterModes(X86& cpu, ShimCall& call) {
    const std::uint32_t adapter = call.u32(1);
    const std::uint32_t format = call.u32(2);
    const std::uint32_t mode = call.u32(3);
    const std::uint32_t out_ea = call.u32(4);
    if (adapter != 0) {
        d3d9Log("EnumAdapterModes", "Adapter=%u ⇒ D3DERR_INVALIDCALL", adapter);
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9::AdapterMode m;
    if (!d3d9::adapterModeAt(format, mode, &m)) {
        d3d9Log("EnumAdapterModes", "Mode=%u D3DFORMAT=%u 越界 / 该格式没有模式 ⇒ D3DERR_INVALIDCALL", mode,
                format);
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    if (!d3d9::writeDisplayMode(cpu, out_ea, m, &why)) {
        d3d9Trap(cpu, "IDirect3D9::EnumAdapterModes(+0x1C)", "%s", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9Log("EnumAdapterModes", "Mode=%u ⇒ %dx%d（刷新 %u，D3DFORMAT=%u）", mode, m.width, m.height,
            m.refresh, m.format);
    call.result = d3d9::kOk;
}

void shimGetAdapterDisplayMode(X86& cpu, ShimCall& call) {
    const std::uint32_t adapter = call.u32(1);
    const std::uint32_t out_ea = call.u32(2);
    if (adapter != 0) {
        d3d9Log("GetAdapterDisplayMode", "Adapter=%u ⇒ D3DERR_INVALIDCALL", adapter);
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9::AdapterMode m;
    std::string why;
    if (!d3d9::adapterDisplayMode(cpu, &m, &why)) {
        d3d9Trap(cpu, "IDirect3D9::GetAdapterDisplayMode(+0x20)", "%s", why.c_str());
        call.result = d3d9::kFail;
        return;
    }
    if (!d3d9::writeDisplayMode(cpu, out_ea, m, &why)) {
        d3d9Trap(cpu, "IDirect3D9::GetAdapterDisplayMode(+0x20)", "%s", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9Log("GetAdapterDisplayMode", "Adapter=0 ⇒ %dx%d（刷新 %u，D3DFORMAT=%u）→ guest 0x%08X", m.width,
            m.height, m.refresh, m.format, out_ea);
    call.result = d3d9::kOk;
}

void shimCheckDeviceFormat(X86& cpu, ShimCall& call) {
    (void)cpu;  // 判定全在参数上（支持集是宿主常量，不读 guest 内存）
    d3d9::CheckFormatQuery q;
    q.adapter = call.u32(1);
    q.device_type = call.u32(2);
    q.adapter_format = call.u32(3);
    q.usage = call.u32(4);
    q.resource_type = call.u32(5);
    q.check_format = call.u32(6);
    // ★ 诊断环形：**先记录**（答 no 的也要留痕），再按**同一份支持集**答真话
    //   （判定规则见 `runtime/d3d9.cpp` 的 `checkDeviceFormat`；⛔ 不在这里另写一张表）。
    d3d9::recordCheckFormatQuery(q);
    const std::uint32_t hr = d3d9::checkDeviceFormat(q);
    d3d9Log("CheckDeviceFormat",
            "Adapter=%u DeviceType=%u AdapterFormat=%u Usage=0x%08X RType=%u CheckFormat=%u ⇒ 0x%08X%s",
            q.adapter, q.device_type, q.adapter_format, q.usage, q.resource_type, q.check_format, hr,
            hr == d3d9::kOk ? "" : "（不在本线支持集 ⇒ D3DERR_NOTAVAILABLE）");
    call.result = hr;
    // ★ 变异自检的施加点（`tools/mutate-check.mjs`）：把上面那行改成恒 `kOk` = 修前行为，
    //   `tests/d3d9.cpp` 的 `d3d9/checkdeviceformat-truthful` 必须至少有 3 条断言红。
}

void shimCreateDevice(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t adapter = call.u32(1);
    const std::uint32_t device_type = call.u32(2);
    const std::uint32_t hwnd = call.u32(3);
    const std::uint32_t behavior = call.u32(4);
    const std::uint32_t pp_ea = call.u32(5);
    const std::uint32_t out_ea = call.u32(6);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3D9::CreateDevice(+0x40)", "this=0x%08X 不是本模块建的 IDirect3D9 对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3D9::CreateDevice(+0x40)", "ppReturnedDeviceInterface=0x%08X 为 NULL / 未提交",
                 out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);  // 真机在失败时也保证出参为 NULL
    if (adapter != 0) {
        d3d9Log("CreateDevice", "Adapter=%u（本模拟器只有适配器 0）⇒ D3DERR_INVALIDCALL", adapter);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (device_type != d3d9::kDevTypeHal && device_type != d3d9::kDevTypeRef) {
        d3d9Log("CreateDevice", "DeviceType=%u（只认 HAL=1 / REF=2）⇒ D3DERR_INVALIDDEVICE", device_type);
        call.result = d3d9::kInvalidDevice;
        return;
    }
    d3d9::PresentParams pp;
    std::string why;
    if (!d3d9::readPresentParams(cpu, pp_ea, &pp, &why)) {
        d3d9Trap(cpu, "IDirect3D9::CreateDevice(+0x40)", "%s", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (pp.multi_sample_type != 0) {
        // ★ 本线不实现 MSAA：真机对"设备不支持的多重采样类型"正是这个失败码（⛔ 不假装成功）。
        d3d9Log("CreateDevice", "MultiSampleType=%u：本线不实现多重采样 ⇒ D3DERR_NOTAVAILABLE",
                pp.multi_sample_type);
        call.result = d3d9::kNotAvailable;
        return;
    }
    if (pp.swap_effect != 1u && pp.swap_effect != 3u) {
        d3d9Log("CreateDevice", "SwapEffect=%u（只认 DISCARD=1 / COPY=3）⇒ D3DERR_INVALIDCALL", pp.swap_effect);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (pp.back_buffer_count > 1u) {
        d3d9Log("CreateDevice", "BackBufferCount=%u（本线只建 1 个后缓冲）⇒ D3DERR_INVALIDCALL",
                pp.back_buffer_count);
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9::CreateRequest req;
    req.adapter = adapter;
    req.device_type = device_type;
    req.hfocus_window = hwnd;
    req.behavior_flags = behavior;
    req.present = pp;
    const std::uint32_t state = d3d9::createDeviceState(cpu, req, &why);
    if (state == 0) {
        d3d9Trap(cpu, "IDirect3D9::CreateDevice(+0x40)", "%s", why.c_str());
        call.result = d3d9::kFail;
        return;
    }
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DDevice9", device9Methods(), state);
    if (obj == 0) {
        d3d9::destroyDeviceState(cpu, state);
        d3d9Trap(cpu, "IDirect3D9::CreateDevice(+0x40)",
                 "在 guest 内存里建 IDirect3DDevice9 对象失败（见上一行 com 日志）");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, obj);
    // 后缓冲 surface（GetBackBuffer）的 GetDevice 要回答这个对象；状态块 +60 原先是空的。
    cpu.mem->wr32(state + d3d9::kDeviceStateObjectOff, obj);
    d3d9Log("CreateDevice",
            "Adapter=0 DeviceType=%u hFocusWindow=0x%08X BehaviorFlags=0x%X ⇒ S_OK，IDirect3DDevice9 对象 "
            "0x%08X（状态块 0x%08X）",
            device_type, hwnd, behavior, obj, state);
    call.result = d3d9::kOk;
}

// ---------------------------------------------------------------------------------------
// IDirect3DDevice9
// ---------------------------------------------------------------------------------------
// 从 `this` 取设备状态；不是我们的对象 ⇒ loud trap（返回 false，调用方直接 return）
bool requireDevice(X86& cpu, ShimCall& call, const char* method, d3d9::DeviceInfo* out) {
    const std::uint32_t self = call.u32(0);
    std::string why;
    if (!d3d9::deviceInfo(cpu, self, out, &why)) {
        d3d9Trap(cpu, method, "%s", why.c_str());
        return false;
    }
    return true;
}

// ★ shim-fast #3（2026-11-23）：热路径（SetRenderState / SetSamplerState）只要 `state` EA。
//   旧形状每次调用都填一份 `DeviceInfo`（15 次 guest 读 + 72 B 拷贝）并构造 `why`；
//   现在只走 `d3d9::deviceStateOf`（与 `deviceInfo` 同一条判据链，见 runtime/d3d9.cpp）。
//   **失败路径**再走一次 `deviceInfo` 拼诊断串 —— 它必然也失败 ⇒ 停机文本与改动前逐字相同。
bool requireDeviceState(X86& cpu, ShimCall& call, const char* method, std::uint32_t* out) {
    const std::uint32_t self = call.u32(0);
    if (d3d9::deviceStateOf(cpu, self, out)) return true;
    d3d9::DeviceInfo dev;
    std::string why;
    if (!d3d9::deviceInfo(cpu, self, &dev, &why)) {
        d3d9Trap(cpu, method, "%s", why.c_str());
    } else {
        // 理论上到不了（两条判定链逐条相同）；真到了也⛔不静默返回成功。
        d3d9Trap(cpu, method, "D3D9：设备对象 0x%08X 的状态块不可用", self);
    }
    return false;
}

// ---------------------------------------------------------------------------------------
// P0：设备丢失最小语义（`docs/03-emulator/residual-api/3d-gap.md` §3 P0）
//
// ★ 三个槽都有 guest 调用证据（`com.md` §0 / `3d-gap.md` §2 #1–#3）：
//   +0x0C `0x498842` / `0x498A02`（0 参）· +0x40 `0x49881F` / `0x498878` / `0x498A3E`（1 参）
//   · +0x134 `0x479B99` / `0x479D55`（1 参）。改前它们都是 `comUnsupported` ⇒ 丢设备 / 每个 mesh
//   container 的 3D 渲染都会 loud trap。
// ---------------------------------------------------------------------------------------
void shimTestCooperativeLevel(X86& cpu, ShimCall& call) {
    std::uint32_t state = 0;
    if (!requireDeviceState(cpu, call, "IDirect3DDevice9::TestCooperativeLevel(+0x0C)", &state)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    (void)state;
    // ★ 恒 `D3D_OK`：本线 `present` 恒 `S_OK`，没有 `D3DERR_DEVICELOST` 状态机 ⇒ 设备**不会真丢**。
    //   偏差（⛔ 不是"与 D3D9 等价"）：真机独占全屏丢焦点时会答 `D3DERR_DEVICELOST`，本线没有那条路；
    //   guest 的 `DEVICELOST → Sleep(100) → 重试` 循环因此永远不会发生（`3d-gap.md` §6 #8）。
    //   ★ 首调用 Debug（⛔ 不是每帧）：让"重试循环是死路"这件事在日志里可回查；⛔ 不造丢失状态机。
    static bool logged = false;
    if (!logged) {
        logged = true;
        d3d9Log("TestCooperativeLevel",
                "恒 D3D_OK；本线无 DEVICELOST 状态机（Reset 恒 S_OK ⇒ guest 的 50 次重试是死路）");
    }
    call.result = d3d9::kOk;
}

void shimReset(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t pp_ea = call.u32(1);
    std::uint32_t state = 0;
    if (!requireDeviceState(cpu, call, "IDirect3DDevice9::Reset(+0x40)", &state)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    // 契约错（真机也是 `D3DERR_INVALIDCALL`）：⛔ 不静默返回 S_OK 而什么都没重置。
    if (pp_ea == 0) {
        d3d9Warn("Reset", "pPresentationParameters=NULL ⇒ D3DERR_INVALIDCALL（设备保持原状）");
        call.result = d3d9::kInvalidCall;
        return;
    }
    d3d9::PresentParams pp;
    std::string why;
    if (!d3d9::readPresentParams(cpu, pp_ea, &pp, &why)) {
        // 未提交的入参 / interval 不在白名单（后者是本线的**显式拒绝**：没有 vblank 源）。
        d3d9Warn("Reset", "%s ⇒ D3DERR_INVALIDCALL（设备保持原状）", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t hr = d3d9::resetDeviceState(cpu, state, pp, &why);
    if (hr != d3d9::kOk) {
        d3d9Warn("Reset", "%s ⇒ D3DERR_INVALIDCALL（设备保持原状）",
                 why.empty() ? "Reset 失败" : why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    // ★ **全屏（borderless）的运行期同步点**：0x2CF 路径是 `SetWindowLongA(0x90000000)` →
    //   `SetWindowPos` → … → **Reset**（A-window.md：0x4140C6 / 0x4140EA / Reset 0x4144EB），
    //   不重建窗口 ⇒ 运行期切换只能挂在这里。建窗期那一次在 `CreateWindowExA`（按 style）。
    //   ★ `pp.windowed` 是 guest 的呈现参数（权威）；style 判据只在建窗时用过一次 —— 两者若
    //   **不同向**，宿主会"按 Reset 切窗、按 style 的旧结论留在别处"，而那在过去没有一行日志能看出来
    //   ⇒ 这里交叉核对一次并 Warn（只第一次；点名两个值）。
    //   ★ 只对**拥有本 `X86` 的宿主**通知：`resetDeviceState` 的成功路径已由 `requireMachine`
    //   （`ownsCpu`）限死（feeder / winmm 的副本先拿 `D3DERR_INVALIDCALL`），这里再显式带上是为了
    //   让这条不变式**在代码里自明**。⛔ 不要加 `hostThreadGate`：那会把 feeder 上的 Reset 从
    //   现在的 `INVALIDCALL` 变成 LoudStop，改的是既有行为。
    {
        HostServices* host = hostOf(cpu);
        if (host != nullptr) {
            constexpr std::uint32_t kWsCaption = 0x00C00000u;  // WS_CAPTION
            constexpr std::uint32_t kWsChild = 0x40000000u;    // WS_CHILD
            const std::uint32_t main_hwnd = cpu.windows != nullptr ? cpu.windows->primaryWindow() : 0u;
            const HostWindow* main_window = main_hwnd != 0 ? cpu.windows->find(main_hwnd) : nullptr;
            if (main_window != nullptr) {
                const bool style_fullscreen =
                    (main_window->style & kWsCaption) == 0 && (main_window->style & kWsChild) == 0;
                if (style_fullscreen != !pp.windowed) {
                    static bool style_mismatch_warned = false;  // 只喊一次（同 TestCooperativeLevel 的写法）
                    if (!style_mismatch_warned) {
                        style_mismatch_warned = true;
                        d3d9Warn("Reset",
                                 "pp.windowed=%d 与主窗口 style=0x%08X 的形态判据不同向"
                                 "（pp=%s / style=%s）⇒ 按 pp.windowed 切换宿主形态",
                                 pp.windowed ? 1 : 0, main_window->style,
                                 pp.windowed ? "windowed" : "fullscreen",
                                 style_fullscreen ? "fullscreen" : "windowed");
                    }
                }
            }
            if (host->ownsCpu(cpu) && host->presenter().hasSink()) {
                if (!host->presenter().sink()->setGuestWindowMode(!pp.windowed)) {
                    d3d9Warn("Reset", "guest 形态 %s 未能应用到宿主窗口",
                             pp.windowed ? "windowed" : "fullscreen");
                }
            }
        }
    }
    d3d9Log("Reset", "this=0x%08X windowed=%d ⇒ S_OK（后缓冲 / 深度 / 流水线状态已重置）", self,
            pp.windowed ? 1 : 0);
    call.result = d3d9::kOk;
}

void shimSetSoftwareVertexProcessing(X86& cpu, ShimCall& call) {
    std::uint32_t state = 0;
    if (!requireDeviceState(cpu, call, "IDirect3DDevice9::SetSoftwareVertexProcessing(+0x134)", &state)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const bool enabled = call.u32(1) != 0;
    if (!d3d9::setSoftwareVertexProcessing(cpu, state, enabled)) {
        d3d9Trap(cpu, "IDirect3DDevice9::SetSoftwareVertexProcessing(+0x134)",
                 "设备状态块 0x%08X 不可用", state);
        call.result = d3d9::kInvalidCall;
        return;
    }
    // ★ 本线顶点处理**恒为 CPU**（fixed-function 流水线 / effect 的 `vs_1_0`）⇒ 只记录、不切换路径。
    d3d9Log("SetSoftwareVertexProcessing", "bSoftwareVertexProcessing=%d（只记录；本线顶点处理恒为 CPU）",
            enabled ? 1 : 0);
    call.result = d3d9::kOk;
}

void shimGetDeviceCaps(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t caps_ea = call.u32(1);
    std::string why;
    const std::uint32_t hr = d3d9::fillCaps(cpu, caps_ea, &why);
    if (hr != d3d9::kOk) {
        d3d9Trap(cpu, "IDirect3DDevice9::GetDeviceCaps(+0x1C)", "%s（this=0x%08X）", why.c_str(), self);
        call.result = hr;
        return;
    }
    // ★ P4（`REQ-01M7MXHYR1M72JW77J136GT3ZG`）：caps 一旦**真的写进 guest**，就会决定引擎去建
    //   哪些 effect program ⇒ 立刻验硬等式 `required == implemented`。缺一个 ⇒ **启动 Trap**
    //   （`effectCapsGuard` 自己打印读数 / missing 并停机器；⛔ 不是 warn、⛔ 不是运行到那一帧才停）。
    //   ★ 落点为什么在这里：`fillCaps` 刚返回（拿得到**真的**写进 guest 的值），而 `runtime/`
    //     不能反向 include `shims/`（守卫要读 pin 资源的字节 + FX 文本解析）。
    if (!d3dx9::effectCapsGuard(cpu, caps_ea, &why)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    call.result = hr;
}

void shimSetDialogBoxMode(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetDialogBoxMode(+0x50)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t enable = call.u32(1);
    // 当前 presenter 不提供真窗口语义（可选 SDL 窗口只是显示目标）⇒ 对话框模式没有可观察效果
    // ⇒ 接受并记录（不是"假装做了"）
    d3d9Log("SetDialogBoxMode", "bEnableDialogs=%u（presenter 没有真窗口语义 ⇒ 只记录）", enable);
    call.result = d3d9::kOk;
}

void shimClear(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::Clear(+0xAC)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t count = call.u32(1);
    const std::uint32_t rects = call.u32(2);
    const std::uint32_t flags = call.u32(3);
    const std::uint32_t color = call.u32(4);
    const std::uint32_t z_bits = call.u32(5);
    const std::uint32_t stencil = call.u32(6);
    float z = 1.0f;
    std::memcpy(&z, &z_bits, sizeof(z));
    std::string why;
    const std::uint32_t hr = d3d9::clear(cpu, dev, count, rects, flags, color, z, stencil, &why);
    if (hr != d3d9::kOk) {
        d3d9Log("Clear", "失败：%s ⇒ 0x%08X", why.c_str(), hr);
    }
    call.result = hr;
}

void shimGetBackBuffer(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetBackBuffer(+0x48)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t swap_chain = call.u32(1);
    const std::uint32_t back_buffer = call.u32(2);
    const std::uint32_t type = call.u32(3);
    const std::uint32_t out_ea = call.u32(4);
    if (swap_chain != 0 || back_buffer != 0 || type != 0) {
        // 本线只建一个隐式 swap chain / 一个后缓冲；其它索引是真机的 INVALIDCALL。
        d3d9Log("GetBackBuffer",
                "SwapChain=%u BackBuffer=%u Type=%u（本线只有隐式链 / 后缓冲 0 / MONO）⇒ D3DERR_INVALIDCALL",
                swap_chain, back_buffer, type);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Log("GetBackBuffer", "ppBackBuffer=0x%08X 为 NULL / 未提交 ⇒ D3DERR_INVALIDCALL", out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    const std::uint32_t surface = createD3dxSurfaceObject(cpu, dev.state);
    if (surface == 0) {
        d3d9Log("GetBackBuffer", "建 IDirect3DSurface9 失败");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, surface);
    d3d9Log("GetBackBuffer", "SwapChain=0 BackBuffer=0 ⇒ IDirect3DSurface9 对象 0x%08X（状态 = 设备后缓冲 0x%08X）",
            surface, dev.state);
    call.result = d3d9::kOk;
}

// ---- 存档缩略图的离屏表面（REQ：sn0000-save.graph）----
// 真机链（`.lst`）：
//   `sub_4A0430`（GetTextureSurface）= 源 surface（纹理的 level 0）→ `GetDesc`（+0x30）
//   → `CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM=2,
//      &ppSurface, NULL)`（+0x90，调用点 **0x4A0570**）
//   → `GetRenderTargetData(src, dst)`（+0x80，调用点 **0x4A05D2**）→ 调用方 `LockRect` 读像素。
// ★ 池 = SYSTEMMEM（2）：真机同样只能在 SYSTEM/SCRATCH 池的离屏表面上锁读。
void shimCreateOffscreenPlainSurface(X86& cpu, ShimCall& call) {
    const char* method = "IDirect3DDevice9::CreateOffscreenPlainSurface(+0x90)";
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, method, &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t width = call.u32(1);
    const std::uint32_t height = call.u32(2);
    const std::uint32_t format = call.u32(3);
    const std::uint32_t pool = call.u32(4);
    const std::uint32_t out_ea = call.u32(5);
    const std::uint32_t shared = call.u32(6);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, method, "ppSurface=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidArg;
        return;
    }
    if (shared != 0) {
        // 真机：pSharedHandle 是 in/out；本线没有共享表面 ⇒ 如实拒绝（⛔ 不假装共享成功）。
        // ★ 失败**不写** `ppSurface`（与别的创建接口的"先校验后写"一致）。
        d3d9Warn(method, "pSharedHandle=0x%08X：本线不支持共享表面句柄 ⇒ D3DERR_INVALIDCALL", shared);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    std::string why;
    bool out_of_memory = false;
    // 离屏表面 = **没有父纹理的纹理状态块**（'TEX1' + arena 像素块）⇒ 复用同一套 surface 方法表
    // （GetDesc / LockRect / UnlockRect 都按 TextureInfo 工作）。
    const std::uint32_t state = d3d9::createTextureState(cpu, call.u32(0), width, height, 1u, 0u, format, pool,
                                                         &why, &out_of_memory);
    if (state == 0) {
        d3d9Trap(cpu, method, "%s", why.c_str());
        call.result = out_of_memory ? d3d9::kOutOfMemory : d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t surface = createD3dxSurfaceObject(cpu, state, 0, &d3d9::destroyTextureState);
    if (surface == 0) {
        d3d9::destroyTextureState(cpu, state);
        d3d9Trap(cpu, method, "在 guest 内存里建 IDirect3DSurface9 对象失败");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, surface);
    d3d9Log("CreateOffscreenPlainSurface",
            "%ux%u D3DFORMAT=%u Pool=%u ⇒ S_OK，IDirect3DSurface9 0x%08X（状态块 0x%08X）", width, height, format,
            pool, surface, state);
    call.result = d3d9::kOk;
}

// ---- F1 截图用的**独立 render-target 表面**（3D P3 · `REQ-01M8X2N2PJ5W8AD4Y4N1HCNBV1`）----
// 真机链：`sub_4B4B90`（错误串 "CaptureBuffer エラー：レンダリングターゲットサーフェイス作…"）
//   → `0x4B4C5F` 的 `call [device_vtable+0x70]`；WndProc `0x4B93B3` 的 `cmp ebx,70h`（VK_F1）。
// ★ 实参个数按 SDK（8 个 stdcall 参数，不含 this）：Width / Height / Format / MultiSample /
//   MultisampleQuality / Lockable / ppSurface / pSharedHandle；`.lst` 0x4B4C24-0x4B4C5E 的 8 次 push
//   逐条对上（Width=ebx / Height=[ebp+var_C] / Format=0x15|0x16 / MultiSample=[surface+4E8h] /
//   Quality=0 / Lockable=0 / ppSurface=&var_4 / pSharedHandle=0）⇒ ⛔ 不是 7 个。
// ★ 本线只做**最小可用**：32bpp（21/22）· MultiSample=0 · 无共享句柄 · D3DPOOL_DEFAULT。
//   完整语义（MSAA / shared handle / Lockable 真语义 / Reset 时默认池资源失效）不做 —— 见需求单
//   `## 未做`；与 `3d-gap.md` §3 P3 的"独立 managed 表面"偏差一致。
void shimCreateRenderTarget(X86& cpu, ShimCall& call) {
    const char* method = "IDirect3DDevice9::CreateRenderTarget(+0x70)";
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, method, &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t width = call.u32(1);
    const std::uint32_t height = call.u32(2);
    const std::uint32_t format = call.u32(3);
    const std::uint32_t multisample = call.u32(4);
    const std::uint32_t quality = call.u32(5);
    const std::uint32_t lockable = call.u32(6);
    const std::uint32_t out_ea = call.u32(7);
    const std::uint32_t shared = call.u32(8);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, method, "ppSurface=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    // 下面三条都是**契约级**失败（真机同码，可继续）：⛔ 不 trap、⛔ 不写 `ppSurface`
    // （与 CreateOffscreenPlainSurface 的"先校验后写"一致）。
    if (shared != 0) {
        d3d9Warn(method, "pSharedHandle=0x%08X：本线不支持共享表面句柄 ⇒ D3DERR_INVALIDCALL", shared);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (multisample != 0) {
        d3d9Warn(method, "MultiSample=%u：本线不建多重采样 RT ⇒ D3DERR_INVALIDCALL", multisample);
        call.result = d3d9::kInvalidCall;
        return;
    }
    // ★ 格式判据**与 CheckDeviceFormat 的 RT 规则同源**（RType=TEXTURE + Usage=RENDERTARGET ⇒
    //   只允许支持集里的 32bpp 两个：21/22）。⛔ 不在这里再写一份格式表。
    d3d9::CheckFormatQuery q;
    q.usage = d3d9::kUsageRenderTarget;
    q.resource_type = d3d9::kRTypeTexture;
    q.check_format = format;
    if (d3d9::checkDeviceFormat(q) != d3d9::kOk) {
        d3d9Warn(method,
                 "D3DFORMAT=%u 不能当 render target（本线只支持 21/22 的 32bpp；"
                 "CheckDeviceFormat(TEXTURE, RENDERTARGET) 同源判定）⇒ D3DERR_INVALIDCALL",
                 format);
        call.result = d3d9::kInvalidCall;
        return;
    }
    // MultisampleQuality 只在 MSAA != 0 时有意义（上面已拒 MSAA）；Lockable 本线只记录 ——
    // RT 表面的 LockRect 走 `TextureInfo` 那条路，不受这个 flag 限制（见需求单 `## 未做`）。
    if (quality != 0) d3d9Log("CreateRenderTarget", "MultisampleQuality=%u 被忽略（MultiSample=0）", quality);
    if (lockable != 0) d3d9Log("CreateRenderTarget", "Lockable=1：本线只记录（LockRect 不按它拒绝）");

    cpu.mem->wr32(out_ea, 0);
    std::string why;
    bool out_of_memory = false;
    // ★ `standalone=true` 是本条的唯一标记点：`setRenderTarget` 只对"纹理表面 ∧ owner==0"拒绝，
    //   而这个表面**没有父纹理** ⇒ 不标就永远绑不上（`3d-gap.md` §6 #10）。
    const std::uint32_t state =
        d3d9::createTextureState(cpu, call.u32(0), width, height, 1u, d3d9::kUsageRenderTarget, format,
                                 d3d9::kPoolDefault, &why, &out_of_memory, /*standalone=*/true);
    if (state == 0) {
        d3d9Trap(cpu, method, "%s", why.c_str());
        call.result = out_of_memory ? d3d9::kOutOfMemory : d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t surface = createD3dxSurfaceObject(cpu, state, 0, &d3d9::destroyTextureState);
    if (surface == 0) {
        // 失败路径不泄漏状态块 + 像素块（与 CreateOffscreenPlainSurface 同形）。
        d3d9::destroyTextureState(cpu, state);
        d3d9Trap(cpu, method, "在 guest 内存里建 IDirect3DSurface9 对象失败");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, surface);
    d3d9Log("CreateRenderTarget",
            "%ux%u D3DFORMAT=%u MultiSample=%u Lockable=%u Pool=%u ⇒ S_OK，IDirect3DSurface9 0x%08X"
            "（独立 RT 状态块 0x%08X）",
            width, height, format, multisample, lockable, d3d9::kPoolDefault, surface, state);
    call.result = d3d9::kOk;
}

void shimUpdateSurface(X86& cpu, ShimCall& call) {
    const char* method = "IDirect3DDevice9::UpdateSurface(+0x78)";
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, method, &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::updateSurface(cpu, call.u32(1), call.u32(2), call.u32(3), call.u32(4), &why);
    if (hr != d3d9::kOk) {
        // 契约级失败（格式 / 矩形 / 目标放不下）⇒ D3DERR_INVALIDCALL + warn；状态崩坏由 why 说出来。
        d3d9Warn(method, "%s", why.empty() ? "失败（没有原因串）" : why.c_str());
    }
    call.result = hr;
}

void shimGetRenderTargetData(X86& cpu, ShimCall& call) {
    const char* method = "IDirect3DDevice9::GetRenderTargetData(+0x80)";
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, method, &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::getRenderTargetData(cpu, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) {
        // 契约级失败（源/目标不匹配）⇒ D3DERR_INVALIDCALL + warn；本仓状态崩坏由 why 说出来。
        d3d9Warn(method, "%s", why.empty() ? "失败（没有原因串）" : why.c_str());
    }
    call.result = hr;
}

void shimPresent(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::Present(+0x44)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    // pSourceRect / pDestRect / hDestWindowOverride / pDirtyRegion：本线不建模"部分呈现"
    const std::uint32_t src_rect = call.u32(1);
    const std::uint32_t dst_rect = call.u32(2);
    const std::uint32_t window_override = call.u32(3);
    const std::uint32_t dirty = call.u32(4);
    if (src_rect != 0 || dst_rect != 0 || dirty != 0) {
        // 真机会据此只拷一块 / 只刷脏区；本线**整帧呈现** ⇒ 必须出声（否则"看起来一样"掩盖差异）
        d3d9Log("Present", "pSourceRect=0x%08X pDestRect=0x%08X pDirtyRegion=0x%08X 被忽略（本线整帧呈现）",
                src_rect, dst_rect, dirty);
    }
    if (window_override != 0 && window_override != dev.hwnd) {
        d3d9Log("Present", "hDestWindowOverride=0x%08X 被忽略（presenter 只有一台显示目标）", window_override);
    }
    std::string why;
    const std::uint32_t hr = d3d9::present(cpu, dev, &why);
    if (hr != d3d9::kOk) d3d9Log("Present", "失败：%s ⇒ 0x%08X", why.c_str(), hr);
    call.result = hr;
}

// ---------------------------------------------------------------------------------------
// IDirect3DDevice9 · fixed-function 流水线（M2 第一帧；语义在 runtime/d3d9_pipeline.cpp）
// ★ 槽号 / 偏移的取证：见文件头的表；`+0x144 DrawPrimitive` / `+0x164 SetFVF` /
//   `+0x190 SetStreamSource` 的站点 EA 也在那里（⚠ 实测纠正了"SetFVF=+0x124"的旧记法）。
// ---------------------------------------------------------------------------------------
const std::vector<ComMethod>& vertexBufferMethods();
const std::vector<ComMethod>& indexBufferMethods();

void shimBeginScene(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::BeginScene(+0xA4)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::beginScene(cpu, dev.state, &why);
    if (hr != d3d9::kOk) d3d9Log("BeginScene", "失败：%s ⇒ 0x%08X（this=0x%08X）", why.c_str(), hr, self);
    call.result = hr;
}

void shimEndScene(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::EndScene(+0xA8)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::endScene(cpu, dev.state, &why);
    if (hr != d3d9::kOk) d3d9Log("EndScene", "失败：%s ⇒ 0x%08X（this=0x%08X）", why.c_str(), hr, self);
    call.result = hr;
}

const char* d3d9_transformStateName(std::uint32_t state) {
    switch (state) {
        case 2u: return "VIEW";
        case 3u: return "PROJECTION";
        case 16u: return "TEXTURE0";
        case 17u: return "TEXTURE1";
        case 18u: return "TEXTURE2";
        case 19u: return "TEXTURE3";
        case 256u: return "WORLD";
        case 257u: return "WORLD1";
        case 258u: return "WORLD2";
        case 259u: return "WORLD3";
        default: return "?";
    }
}

void shimSetTransform(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetTransform(+0xB0)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t state = call.u32(1);
    const std::uint32_t matrix = call.u32(2);
    std::string why;
    const std::uint32_t hr = d3d9::setTransform(cpu, dev.state, state, matrix, &why);
    if (hr != d3d9::kOk) d3d9Log("SetTransform", "State=%u 失败：%s", state, why.c_str());
    else d3d9Log("SetTransform", "State=%u（%s）⇒ 64 B 已存", state, d3d9_transformStateName(state));
    call.result = hr;
}

void shimGetTransform(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetTransform(+0xB4)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::getTransform(cpu, dev.state, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) d3d9Log("GetTransform", "失败：%s", why.c_str());
    call.result = hr;
}

void shimMultiplyTransform(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::MultiplyTransform(+0xB8)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::multiplyTransform(cpu, dev.state, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) d3d9Log("MultiplyTransform", "失败：%s", why.c_str());
    call.result = hr;
}

void shimSetRenderState(X86& cpu, ShimCall& call) {
    std::uint32_t state_ea = 0;
    if (!requireDeviceState(cpu, call, "IDirect3DDevice9::SetRenderState(+0xE4)", &state_ea)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t state = call.u32(1);
    const std::uint32_t value = call.u32(2);
    std::string why;
    const std::uint32_t hr = d3d9::setRenderState(cpu, state_ea, state, value, &why);
    if (hr != d3d9::kOk) {
        d3d9Log("SetRenderState", "State=%u Value=0x%X 失败：%s", state, value, why.c_str());
    } else {
        d3d9Log("SetRenderState", "State=%u（0x%X）⇒ 0x%X", state, state, value);
    }
    call.result = hr;
}

void shimGetRenderState(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetRenderState(+0xE8)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getRenderState(cpu, dev.state, call.u32(1), call.u32(2), &why);
}

void shimSetSamplerState(X86& cpu, ShimCall& call) {
    std::uint32_t state_ea = 0;
    if (!requireDeviceState(cpu, call, "IDirect3DDevice9::SetSamplerState(+0x114)", &state_ea)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t stage = call.u32(1);
    const std::uint32_t type = call.u32(2);
    const std::uint32_t value = call.u32(3);
    std::string why;
    const std::uint32_t hr = d3d9::setSamplerState(cpu, state_ea, stage, type, value, &why);
    if (hr != d3d9::kOk) d3d9Log("SetSamplerState", "Stage=%u Type=%u 失败：%s", stage, type, why.c_str());
    else d3d9Log("SetSamplerState", "Stage=%u Type=%u ⇒ 0x%X", stage, type, value);
    call.result = hr;
}

void shimGetSamplerState(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetSamplerState(+0x118)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getSamplerState(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), &why);
}

void shimSetTextureStageState(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetTextureStageState(+0x10C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t stage = call.u32(1);
    const std::uint32_t type = call.u32(2);
    const std::uint32_t value = call.u32(3);
    // ★ 诊断（默认关，`LIFT_DRAW_CALLSITE=1` 时开）：带**返回地址**的 stage 状态写。渐变层的
    //   arg2 到底是 DIFFUSE(0) 还是 TFACTOR(3) 决定它是不是 no-op；`ret=` 用来定位写它的引擎 EA。
    static const bool stage_trace = std::getenv("LIFT_DRAW_CALLSITE") != nullptr;
    if (stage_trace && stage < 2u && type >= 1u && type <= 6u) {
        std::fprintf(stderr, "[sts] stage=%u type=%u value=%u ret=%08X\n", stage, type, value, call.ret_ea);
        std::fflush(stderr);
    }
    std::string why;
    const std::uint32_t hr = d3d9::setTextureStageState(cpu, dev.state, stage, type, value, &why);
    if (hr != d3d9::kOk) {
        d3d9Log("SetTextureStageState", "Stage=%u Type=%u 失败：%s", stage, type, why.c_str());
    } else {
        d3d9Log("SetTextureStageState", "Stage=%u Type=%u ⇒ 0x%X", stage, type, value);
    }
    call.result = hr;
}

void shimGetTextureStageState(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetTextureStageState(+0x110)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getTextureStageState(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), &why);
}

// IDirect3DDevice9::SetRenderTarget（vtable +0x94 / 槽 #37）
//
// ★ **签名是 D3D9 的，两个实参、没有 `pNewZStencil`**（MSDN `d3d9.h`）：
//     HRESULT SetRenderTarget(DWORD RenderTargetIndex, IDirect3DSurface9* pRenderTarget);
//   ⛔ 不是 D3D8 的
//     HRESULT SetRenderTarget(IDirect3DSurface8* pRenderTarget, IDirect3DSurface8* pNewZStencil);
//   ——这正是 REQ-01M780VKKRFHJEX6VM74DRCYBM 的成因：按 D3D8 形读会把 `RenderTargetIndex`(0)
//   当成 `pRenderTarget`、把**纹理表面**当成 `pNewZStencil` ⇒ 目标被读成 0（后缓冲），
//   「渲染到纹理」的绑定**静默丢弃**（流水线走"目标是后缓冲"的早退并返回 S_OK，连告警都没有），
//   后果是存档缩略图 `SAVE00.STH` 全黑 —— 而引擎自己的失败分支（`0x4A778D cmp eax,esi`）也没被触发。
//   引擎三站压参约定相同（`0x4A778B` / `0x4A515E` / `0x4A521B`）：
//   `push <surface>` / `push <index=0>` / `push <device>` ⇒ 右→左 ⇒ (this, RenderTargetIndex, pRenderTarget)。
void shimSetRenderTarget(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetRenderTarget(+0x94)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t rt_index = call.u32(1);  // 第 2 实参 = DWORD RenderTargetIndex（⛔ 不是 surface）
    const std::uint32_t target = call.u32(2);    // 第 3 实参 = IDirect3DSurface9* pRenderTarget
    // ★ 本线只有 RT0 一个渲染目标槽位。`rt_index != 0` **出声**拒绝（真机在没建过 RT1 时也是
    //   D3DERR_INVALIDCALL）—— ⛔ 不许静默当成 RT0 绑下去：那会把"N 张 RT 的绑定"悄悄折叠成一张。
    if (rt_index != 0) {
        d3d9Warn("SetRenderTarget",
                 "RenderTargetIndex=%u ≠ 0 ⇒ D3DERR_INVALIDCALL（本线只支持 RT0；"
                 "pRenderTarget=0x%08X，ret=%08X）",
                 rt_index, target, call.ret_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    // `zstencil` 恒 0：D3D9 的这个方法**没有**深度模板参数（D3D8 才有 `pNewZStencil`）。
    // 深度缓冲只有 `IDirect3DDevice9::SetDepthStencilSurface(+0x98)` 一处会换。
    std::string why;
    const std::uint32_t hr = d3d9::setRenderTarget(cpu, dev.state, target, 0, &why);
    if (hr != d3d9::kOk) {
        d3d9Warn("SetRenderTarget", "失败：%s（RT%u ← 0x%08X，ret=%08X）", why.c_str(), rt_index, target,
                 call.ret_ea);
    } else {
        d3d9Log("SetRenderTarget", "RT%u ← 0x%08X（ret=%08X）", rt_index, target, call.ret_ea);
    }
    call.result = hr;
}

void shimSetTexture(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetTexture(+0x104)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setTexture(cpu, dev.state, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) d3d9Log("SetTexture", "失败：%s", why.c_str());
    call.result = hr;
}

void shimGetTexture(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetTexture(+0x108)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getTexture(cpu, dev.state, call.u32(1), call.u32(2), &why);
}

void shimSetFVF(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetFVF(+0x164)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t fvf = call.u32(1);
    std::string why;
    const std::uint32_t hr = d3d9::setFVF(cpu, dev.state, fvf, &why);
    if (hr != d3d9::kOk) d3d9Log("SetFVF", "FVF=0x%08X 失败：%s", fvf, why.c_str());
    else d3d9Log("SetFVF", "FVF=0x%08X", fvf);
    call.result = hr;
}

void shimGetFVF(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetFVF(+0x168)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getFVF(cpu, dev.state, call.u32(1), &why);
}

void shimSetVertexDeclaration(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetVertexDeclaration(+0x15C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setVertexDeclaration(cpu, dev.state, call.u32(1), &why);
    if (hr != d3d9::kOk) d3d9Log("SetVertexDeclaration", "失败：%s", why.c_str());
    call.result = hr;
}

void shimGetVertexDeclaration(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetVertexDeclaration(+0x160)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getVertexDeclaration(cpu, dev.state, call.u32(1), &why);
}

void shimSetViewport(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetViewport(+0xBC)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setViewport(cpu, dev.state, call.u32(1), &why);
    if (hr != d3d9::kOk) d3d9Log("SetViewport", "失败：%s", why.c_str());
    call.result = hr;
}

void shimGetViewport(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetViewport(+0xC0)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getViewport(cpu, dev.state, call.u32(1), &why);
}

void shimSetScissorRect(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetScissorRect(+0x12C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setScissorRect(cpu, dev.state, call.u32(1), &why);
    if (hr != d3d9::kOk) d3d9Log("SetScissorRect", "失败：%s", why.c_str());
    call.result = hr;
}

void shimGetScissorRect(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::GetScissorRect(+0x130)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::getScissorRect(cpu, dev.state, call.u32(1), &why);
}

void shimSetMaterial(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetMaterial(+0xC4)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setMaterial(cpu, dev.state, call.u32(1), &why);
    if (hr != d3d9::kOk) d3d9Log("SetMaterial", "失败：%s", why.c_str());
    call.result = hr;
}

void shimSetLight(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetLight(+0xCC)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setLight(cpu, dev.state, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) d3d9Log("SetLight", "Index=%u 失败：%s", call.u32(1), why.c_str());
    call.result = hr;
}

void shimLightEnable(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::LightEnable(+0xD4)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::lightEnable(cpu, dev.state, call.u32(1), call.u32(2), &why);
    if (hr != d3d9::kOk) d3d9Log("LightEnable", "Index=%u 失败：%s", call.u32(1), why.c_str());
    call.result = hr;
}

void shimValidateDevice(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::ValidateDevice(+0x11C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    call.result = d3d9::validateDevice(cpu, dev.state, call.u32(1), &why);
}

void shimSetStreamSource(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetStreamSource(+0x190)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr =
        d3d9::setStreamSource(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), call.u32(4), &why);
    if (hr != d3d9::kOk) d3d9Log("SetStreamSource", "失败：%s", why.c_str());
    else {
        d3d9Log("SetStreamSource", "Stream=%u VB=0x%08X Offset=%u Stride=%u", call.u32(1), call.u32(2), call.u32(3),
                call.u32(4));
    }
    call.result = hr;
}

void shimSetIndices(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::SetIndices(+0x1A0)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::setIndices(cpu, dev.state, call.u32(1), &why);
    if (hr != d3d9::kOk) d3d9Log("SetIndices", "失败：%s", why.c_str());
    call.result = hr;
}

// ★ 诊断（默认关，`LIFT_DRAW_CALLSITE=1` 时开）：打一条 guest 调用链 —— `[<tag>] chain=<ebp 链上的返回地址…>`。
//   用途 = 回答"这一笔是**谁**发的"：只用 `ret=` 只能看到最近一跳，整条链才能落到引擎函数上。
//   加 `LIFT_DRAW_LOCALS=<hex EA>` 时，链上**返回地址等于该 EA** 的那一帧多打 `locals=[ebp-0x40..ebp-0x08]`
//   （读该调用点的实参与局部；例 `004B4335` = RenderPolygon 那一帧，`[ebp-0x24]`/`[ebp-0x20]` 是纹理 id 数组）。
//   ⛔ 只读、不改执行结果，也不进任何基线。
static bool callSiteTraceOn() {
    static const bool on = std::getenv("LIFT_DRAW_CALLSITE") != nullptr;
    return on;
}

static void printGuestChain(X86& cpu, const char* tag) {
    static const std::uint32_t locals_ea = [] {
        const char* text = std::getenv("LIFT_DRAW_LOCALS");
        return text != nullptr ? static_cast<std::uint32_t>(std::strtoul(text, nullptr, 16)) : 0u;
    }();
    std::fprintf(stderr, "[%s] chain=", tag);
    std::uint32_t fp = cpu.r[kEbp];
    for (int i = 0; i < 6; ++i) {
        if (fp < 0x10000u || (fp & 3u) != 0u) break;
        const std::uint32_t ret = cpu.mem->rd32(fp + 4u);
        const std::uint32_t next = cpu.mem->rd32(fp);
        if (ret < 0x10000u) break;
        std::fprintf(stderr, "%08X ", ret);
        if (locals_ea != 0 && ret == locals_ea) {
            std::fprintf(stderr, "locals=");
            for (int off = 0x40; off >= 0x08; off -= 4) {
                std::fprintf(stderr, "%08X ", cpu.mem->rd32(fp - static_cast<std::uint32_t>(off)));
            }
        }
        if (next <= fp || (next & 3u) != 0u) break;
        fp = next;
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

void shimDrawPrimitive(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::DrawPrimitive(+0x144)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    // ★ 诊断（默认关）：这一批是**哪个 guest EA 调的**。`ret=` 是 shim 的返回地址 ⇒ 调用点 = `ret-5`
    //   （`call rel32`）或 `ret-6`（`call ds:`）；`chain=` 是整条 ebp 链。⛔ 只读、不改执行结果。
    if (callSiteTraceOn()) {
        std::fprintf(stderr, "[draw-call] prim=%u verts=%u ret=%08X ", call.u32(1), call.u32(2), call.ret_ea);
        printGuestChain(cpu, "draw-call-chain");
    }
    std::string why;
    const std::uint32_t hr = d3d9::drawPrimitive(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), &why);
    if (hr != d3d9::kOk) d3d9Log("DrawPrimitive", "失败：%s", why.c_str());
    call.result = hr;
}

void shimDrawIndexedPrimitive(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::DrawIndexedPrimitive(+0x148)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    // ★ `BaseVertexIndex` 是 **INT**（SDK 签名）⇒ 必须按有符号读；按 `u32` 收会把负 base
    //   变成 2^32−x（`REQ-01M79PP9S4BFBPKDPBQBDN5GGR`）。
    const std::uint32_t hr = d3d9::drawIndexedPrimitive(
        cpu, dev.state, call.u32(1), static_cast<std::int32_t>(call.u32(2)), call.u32(3), call.u32(4),
        call.u32(5), call.u32(6), &why);
    if (hr != d3d9::kOk) d3d9Log("DrawIndexedPrimitive", "失败：%s", why.c_str());
    call.result = hr;
}

void shimDrawPrimitiveUP(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::DrawPrimitiveUP(+0x14C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr =
        d3d9::drawPrimitiveUP(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), call.u32(4), &why);
    if (hr != d3d9::kOk) d3d9Log("DrawPrimitiveUP", "失败：%s", why.c_str());
    call.result = hr;
}

void shimDrawIndexedPrimitiveUP(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::DrawIndexedPrimitiveUP(+0x150)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr =
        d3d9::drawIndexedPrimitiveUP(cpu, dev.state, call.u32(1), call.u32(2), call.u32(3), call.u32(4),
                                     call.u32(5), call.u32(6), call.u32(7), call.u32(8), &why);
    if (hr != d3d9::kOk) d3d9Log("DrawIndexedPrimitiveUP", "失败：%s", why.c_str());
    call.result = hr;
}

// ---------------------------------------------------------------------------------------
// IDirect3DStateBlock9（`sub_4783D0` 在 Live2D draw 前用 `CreateStateBlock` 取它）
//
// ★ 实测调用形态（`.lst` 0x47843A–0x47847B）：
//     device->vtbl[+0x0EC](device, D3DSBT_ALL=1, &block);   // CreateStateBlock
//     model->vtbl[+8](); model->vtbl[+0xC]();               // SDK 的 update / draw（thiscall）
//     block->vtbl[+0x14](block);                            // Apply
//     block->vtbl[+8](block);                               // Release
//   ⇒ 这一条不是可选装饰：`var_4` 为 0 时 0x47846A 直接 `[eax]` 取 vtable ⇒ guest AV。
// ★ 快照 / 写回的语义在 `runtime/d3d9_pipeline.cpp`（`REQ-01M7372BPVGBD247KAGHB53YK7`：
//   宿主私有快照 + 按 D3DSBT 掩码选字段 + 绑定引用重建）。本文件只管**对象形状 + 句柄块**：
//   · 状态块对象的 `user` 扩展块 = `'SB09'`（16 B，`kSb*` 常量）：magic / 设备对象 EA /
//     进程内唯一 serial / D3DSBT 类型。快照本体按 serial 存在宿主表里（⛔ 不在 guest 内存里）。
//   · `CreateStateBlock` 在**建块那一刻**就捕获（D3D9 文档："a state block contains state data …
//     when the object is created"）；`Capture` 重捕；`Apply` 写回。
//   · 回收挂在 `createObject` 的 `on_zero`（`d3d9::destroyStateBlockSnapshot`）—— 对象销毁的
//     **唯一收敛点**（`runtime/com.h`）：还回快照持有的绑定引用 + 摘宿主表 + free 句柄块。
//   ⛔ 为什么**不**用"宿主表按 `(ComRegistry*, 代际)` 做键"：`ComRegistry` 的代际每个 registry
//   各自从 1 起，而夹具的 Machine 反复建在同一栈地址 ⇒ 那种键会跨 Machine 串台
//   （`runtime/d3d9_pipeline.h` 文件头第 22 行的禁令）。serial 由下面 `nextStateBlockSerial()`
//   发，进程内只增不复用。
// ★ QueryInterface 只认 IUnknown：本作不 QI 状态块；IID_IDirect3DStateBlock9 未取证，
//   ⛔ 不按记忆编 GUID（真要 QI 时先取证）。
// ---------------------------------------------------------------------------------------
// ★ 与 `d3d9Log` 同一档（逐调用 Debug）：同受编译期开关 `LIFT_D3D9_LOG` 管，默认 OFF。
#if LIFT_D3D9_LOG_ON
[[maybe_unused]] void d3d9LogDebugImpl(const char* method, const char* fmt, ...) {
    if (!logVisible(LogLevel::Debug, LogD3d9)) return;  // 先判可见性再拼前缀（同上）
    char prefix[256];
    std::snprintf(prefix, sizeof(prefix), "[d3d9] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    logV(LogLevel::Debug, LogD3d9, prefix, fmt, ap);
    va_end(ap);
}
#define d3d9LogDebug(...) d3d9LogDebugImpl(__VA_ARGS__)
#else
#define d3d9LogDebug(...) ((void)sizeof(::lift::d3d_log_detail::discard(__VA_ARGS__)))
#endif

// 状态块句柄的 serial：进程内**只增不复用**（0 保留 = 未分配）。宿主快照表的键。
// ⛔ 不用 `ComRegistry::generationOf`：那个每个 registry 各自从 1 起（跨 Machine 会撞）。
std::uint32_t nextStateBlockSerial() {
    static std::uint32_t next = 1;
    return next++;
}

// 状态块对象的 `'SB09'` 句柄块 EA（`user` 扩展位）；不可用 ⇒ 0 + 一行 trap 由调用方决定。
std::uint32_t stateBlockHandleOf(X86& cpu, const char* method, std::uint32_t self) {
    if (!cpu.com) return 0;
    const std::uint32_t handle = cpu.com->userOf(self);
    if (handle == 0 || !cpu.mem || !cpu.mem->committed(handle, d3d9::kSbBytes) ||
        cpu.mem->rd32(handle + d3d9::kSbMagic) != d3d9::kSbMagicValue) {
        d3d9Trap(cpu, method, "状态块 0x%08X 的 'SB09' 句柄块不可用（handle=0x%08X）", self, handle);
        return 0;
    }
    return handle;
}

void shimStateBlockQueryInterface(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidUnknown, "IDirect3DStateBlock9");
}

void shimStateBlockGetDevice(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3DStateBlock9::GetDevice(+0x0C)", "this=0x%08X 不是本模块建的对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t handle = stateBlockHandleOf(cpu, "IDirect3DStateBlock9::GetDevice(+0x0C)", self);
    if (handle == 0) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DStateBlock9::GetDevice(+0x0C)", "ppDevice=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidArg;
        return;
    }
    // ★ 句柄里的设备**对象** EA（对外返回值与修前一致：`GetDevice` 答 IDirect3DDevice9 对象）。
    cpu.mem->wr32(out_ea, cpu.mem->rd32(handle + d3d9::kSbDevice));
    call.result = d3d9::kOk;
}

void shimStateBlockCapture(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3DStateBlock9::Capture(+0x10)", "this=0x%08X 不是本模块建的对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t handle = stateBlockHandleOf(cpu, "IDirect3DStateBlock9::Capture(+0x10)", self);
    if (handle == 0) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    bool out_of_memory = false;
    const std::uint32_t hr = d3d9::captureStateBlock(cpu, handle, &why, &out_of_memory);
    if (hr != d3d9::kOk) {
        d3d9Warn("StateBlock::Capture", "0x%08X 重捕失败（0x%08X）：%s", self, hr, why.c_str());
    } else {
        d3d9LogDebug("StateBlock::Capture", "0x%08X 已重新捕获：Type=%u", self,
                     cpu.mem->rd32(handle + d3d9::kSbType));
    }
    call.result = hr;
}

void shimStateBlockApply(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3DStateBlock9::Apply(+0x14)", "this=0x%08X 不是本模块建的对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t handle = stateBlockHandleOf(cpu, "IDirect3DStateBlock9::Apply(+0x14)", self);
    if (handle == 0) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t hr = d3d9::applyStateBlock(cpu, handle, &why);
    if (hr != d3d9::kOk) {
        d3d9Warn("StateBlock::Apply", "0x%08X 写回失败（0x%08X）：%s", self, hr, why.c_str());
    } else {
        d3d9LogDebug("StateBlock::Apply", "0x%08X 已写回（Type=%u）", self,
                     cpu.mem->rd32(handle + d3d9::kSbType));
    }
    call.result = hr;
}

// ★ 专用 Release：句柄块（`'SB09'`）+ 快照由 `createObject` 的 `on_zero` 回收，这里**只**做引用计数。
//   ⛔ 不走 `shimResourceRelease`：它会把 `user`（= 句柄块 EA）当**资源状态块**读 magic 再分派，
//   而句柄块的 magic 是 'SB09'（不是 VB09/IB09/D9D1）。幂等回收仍由钩子里的 magic 兜住。
void shimStateBlockRelease(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Log("Release", "IDirect3DStateBlock9 this=0x%08X 不是本对象（重复 Release / 野指针）⇒ 0", self);
        call.result = 0;
        return;
    }
    const bool last = cpu.com->refCount(self) == 1u;
    if (!cpu.com->release(cpu, self)) {
        call.result = 0;
        return;
    }
    call.result = last ? 0u : cpu.com->refCount(self);
}

// 前置声明：定义在文件后半（顶点/索引缓冲共用同一个 Release 实现）。
void shimResourceRelease(X86& cpu, ShimCall& call);

const std::vector<ComMethod>& stateBlockMethods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimStateBlockQueryInterface},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimStateBlockRelease},
        {0x0Cu, "GetDevice", Conv::Stdcall, 1, &shimStateBlockGetDevice},
        {0x10u, "Capture", Conv::Stdcall, 0, &shimStateBlockCapture},
        {0x14u, "Apply", Conv::Stdcall, 0, &shimStateBlockApply},
        // ★ 哨兵（fn = nullptr ⇒ comUnsupported），与设备接口 `kLastDeviceSlotOffset` 同一条口径：
        //   `IDirect3DStateBlock9` 的真实 vtable 到 `GetDescription`（+0x18）为止。不填它 ⇒ vtable 只
        //   分配 6 槽，guest `call [vtbl+0x18]` 读到的是**堆里的下一个 DWORD**（不是我们的 stub），
        //   于是间接跳到任意 EA（`REQ-01M7372P560TMY51NJ3ARG4ENG` 第 2 处）。填了 ⇒ loud trap：
        //   打印 iface + 偏移 + 现场后停机器，⛔ 不野跳、⛔ 不静默返回 0。
        {0x18u, "GetDescription", Conv::Stdcall, 1, nullptr},
    };
    return methods;
}

void shimCreateStateBlock(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t type = call.u32(1);
    const std::uint32_t out_ea = call.u32(2);
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::CreateStateBlock(+0xEC)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateStateBlock(+0xEC)", "ppStateBlock=0x%08X 为 NULL / 未提交",
                 out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    if (type < 1u || type > 3u) {  // D3DSBT_ALL=1 / PIXELSTATE=2 / VERTEXSTATE=3
        d3d9Log("CreateStateBlock", "Type=%u 非法（只认 1/2/3）⇒ D3DERR_INVALIDCALL", type);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (!cpu.com) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateStateBlock(+0xEC)", "cpu.com 为空（装配问题）");
        call.result = d3d9::kFail;
        return;
    }
    // ★ 失败面（本单的硬口径）：**分配不到 ⇒ E_OUTOFMEMORY**，⛔ 不 trap、⛔ 不留半个对象。
    //   `out_ea` 上面已经写成 0（真机失败时它也不该是野指针）。
    if (!cpu.heap || !cpu.heap->ready()) {
        d3d9Warn("CreateStateBlock", "guest 堆未就绪 ⇒ E_OUTOFMEMORY（不 trap、不留半个对象）");
        call.result = d3d9::kOutOfMemory;
        return;
    }
    const std::uint32_t handle = cpu.heap->alloc(d3d9::kSbBytes, /*zero=*/true);
    if (handle == 0) {
        d3d9Warn("CreateStateBlock", "guest 堆分配 'SB09' 句柄块失败：%s ⇒ E_OUTOFMEMORY（不 trap）",
                 cpu.heap->lastError());
        call.result = d3d9::kOutOfMemory;
        return;
    }
    // ★ magic **最后**写（见下）：先填字段，对象建不出来时自己 free ⇒ 不存在"看起来有效的半个句柄"。
    cpu.mem->wr32(handle + d3d9::kSbDevice, self);
    cpu.mem->wr32(handle + d3d9::kSbSerial, nextStateBlockSerial());
    cpu.mem->wr32(handle + d3d9::kSbType, type);
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DStateBlock9", stateBlockMethods(),
                                                   handle, &d3d9::destroyStateBlockSnapshot);
    if (obj == 0) {
        cpu.heap->free(handle);  // 还没有对象 ⇒ `on_zero` 不会被调用，这里自己回收
        d3d9Warn("CreateStateBlock", "在 guest 内存里建 IDirect3DStateBlock9 对象失败 ⇒ E_OUTOFMEMORY");
        call.result = d3d9::kOutOfMemory;
        return;
    }
    cpu.mem->wr32(handle + d3d9::kSbMagic, d3d9::kSbMagicValue);
    std::string why;
    bool out_of_memory = false;
    const std::uint32_t hr = d3d9::captureStateBlock(cpu, handle, &why, &out_of_memory);
    if (hr != d3d9::kOk) {
        // ⛔ 不留半个对象：release 到 0 ⇒ `on_zero` 把句柄块 free 掉（magic 已写 ⇒ 钩子认得）。
        cpu.com->release(cpu, obj);
        d3d9Warn("CreateStateBlock", "Type=%u 建块后捕获失败（0x%08X）：%s", type, hr, why.c_str());
        call.result = out_of_memory ? d3d9::kOutOfMemory : hr;
        return;
    }
    cpu.mem->wr32(out_ea, obj);
    d3d9LogDebug("CreateStateBlock",
                 "Type=%u ⇒ S_OK，IDirect3DStateBlock9 对象 0x%08X（句柄 0x%08X，建块时已捕获）", type, obj,
                 handle);
    call.result = d3d9::kOk;
}

// ---------------------------------------------------------------------------------------
// IDirect3DVertexDeclaration9（Live2D 在 `sub_4C1BE5` 用 +0x158 建它，随后 +0x15C 绑定）
//
// ★ 实测声明（`.data` 0x551FF0，`.lst` 段 seg002 的字节）：
//     元素 0: Stream=0 Offset=0 Type=2(D3DDECLTYPE_FLOAT3) Usage=0(POSITION)
//     元素 1: Stream=1 Offset=0 Type=1(D3DDECLTYPE_FLOAT2) Usage=5(TEXCOORD0)
//     结束:   Stream=0xFF
//   ⇒ 位置在流 0、UV 在流 1，两套顶点缓冲分开。本层先把**对象形状**补齐；
//     流水线的 Draw 仍只认 FVF（`d3d9_pipeline.cpp` 的 `drawPrecheck` 会响亮失败），
//     所以这里只是"让 Create/Set 不再炸"，不是"已经能画 Live2D"。
// ★ 声明内容按字节复制到 guest 堆（调用方的 `unk_551FF0` 在 .data，生命周期长；复制更稳）。
// ---------------------------------------------------------------------------------------
// ★ `'VDCL'` 状态块的布局常量**只有一份**：`runtime/d3d9.h` 里 `namespace lift` 的那 5 个
//   （shim / 流水线共用）。⛔ 这里不再重复定义。

// `'VDCL'` 状态块的**唯一**回收实现（幂等：先清 magic 再 free，第二次进来直接返回）。
// ★ 为什么它必须是 `createObject` 的 `on_zero` 而不是只挂在 iface 的 Release shim 上：
//   `ComRegistry::releaseImpl` 是对象销毁的**唯一收敛点** —— guest 走 iface 的 Release、宿主侧
//   内部裸 `cpu.com->release(...)`、带代际的 `releaseIf(...)` 都在那里归零。谁把引用降到 0 不可预知
//   ⇒ 回收挂在"调用点"上就一定会漏（本批给 VB / IB / VD 补 `on_zero` 就是为了这个）。
//   ⛔ 不要在这里读 `self` / 对象表：钩子跑的时候对象已经从表里删掉了（`com.cpp` 的顺序）。
void destroyVertexDeclarationState(X86& cpu, std::uint32_t state) {
    if (state == 0 || !cpu.mem || !cpu.heap) return;
    if (!cpu.mem->committed(state, kVdHeader)) return;
    if (cpu.mem->rd32(state) != kVdMagicValue) return;  // 已经不是 'VDCL'（重复回收 / EA 已复用）
    cpu.mem->wr32(state, 0u);
    cpu.heap->free(state);
}

void shimVertexDeclarationQueryInterface(X86& cpu, ShimCall& call) {
    shimQueryInterface(cpu, call, kIidUnknown, "IDirect3DVertexDeclaration9");
}

void shimVertexDeclarationRelease(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Log("Release", "IDirect3DVertexDeclaration9 this=0x%08X 不是本对象（重复 Release / 野指针）⇒ 0",
                self);
        call.result = 0;
        return;
    }
    const std::uint32_t user = cpu.com->userOf(self);
    const bool last = cpu.com->refCount(self) == 1u;
    if (!cpu.com->release(cpu, self)) {
        call.result = 0;
        return;
    }
    // ★ 归零那一步已经由 `releaseImpl` 的 `on_zero`（= 上面那个函数）回收过 ⇒ 这里只是同一个
    //   幂等函数的第二次调用（老路径保留，形状不变；两处都走同一实现，⛔ 不是两份重复逻辑）。
    if (last) destroyVertexDeclarationState(cpu, user);
    call.result = last ? 0u : cpu.com->refCount(self);
}

void shimVertexDeclarationGetDevice(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3DVertexDeclaration9::GetDevice(+0x0C)", "this=0x%08X 不是本对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DVertexDeclaration9::GetDevice(+0x0C)", "ppDevice=0x%08X 为 NULL / 未提交",
                 out_ea);
        call.result = d3d9::kInvalidArg;
        return;
    }
    const std::uint32_t state = cpu.com->userOf(self);
    const std::uint32_t device =
        state != 0 && cpu.mem->committed(state, kVdHeader) ? cpu.mem->rd32(state + kVdDevice) : 0u;
    // ★ `IDirect3DVertexDeclaration9::GetDevice` 的微软页面**没写**引用计数（该接口只继承 IUnknown），
    //   但 D3D9 的 `Get*` 家族一致 AddRef（`Resource9::GetDevice` / `GetTexture` / `GetStreamSource` /
    //   `GetIndices` / `GetRenderTarget` 的文档都写了"调用方必须 Release"）⇒ 本仓按**家族一致**办
    //   （裁决见缺陷单，⛔ 不用"本仓以前返回裸 EA"当依据）。
    //   · guest 不 Release ⇒ 设备对象永远到不了 0（`destroyDeviceState` 不跑，后缓冲/深度/流水线块全漏）；
    //   · guest 多 Release ⇒ 减的是设备自己的那份宿主引用（CreateDevice 给的那份），不是别人的。
    if (device != 0 && !cpu.com->addRef(cpu, device)) {
        d3d9Log("IDirect3DVertexDeclaration9::GetDevice",
                "设备 0x%08X 借不出引用（已不是本模块的对象）⇒ D3DERR_INVALIDCALL", device);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, device);
    call.result = d3d9::kOk;
}

void shimVertexDeclarationGetDeclaration(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Trap(cpu, "IDirect3DVertexDeclaration9::GetDeclaration(+0x10)", "this=0x%08X 不是本对象", self);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t state = cpu.com->userOf(self);
    if (state == 0 || !cpu.mem->committed(state, kVdHeader) || cpu.mem->rd32(state) != kVdMagicValue) {
        d3d9Trap(cpu, "IDirect3DVertexDeclaration9::GetDeclaration(+0x10)", "状态块 0x%08X 不是 'VDCL'",
                 state);
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t bytes = cpu.mem->rd32(state + kVdBytes);
    const std::uint32_t out_ea = call.u32(1);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, bytes)) {
        d3d9Trap(cpu, "IDirect3DVertexDeclaration9::GetDeclaration(+0x10)",
                 "pElement=0x%08X 为 NULL / 未提交 %u 字节", out_ea, bytes);
        call.result = d3d9::kInvalidArg;
        return;
    }
    std::memcpy(cpu.mem->host(out_ea), cpu.mem->host(state + kVdData), bytes);
    call.result = d3d9::kOk;
}

const std::vector<ComMethod>& vertexDeclarationMethods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimVertexDeclarationQueryInterface},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimVertexDeclarationRelease},
        {0x0Cu, "GetDevice", Conv::Stdcall, 1, &shimVertexDeclarationGetDevice},
        {0x10u, "GetDeclaration", Conv::Stdcall, 1, &shimVertexDeclarationGetDeclaration},
    };
    return methods;
}

// 扫到 D3DDECL_END（Stream=0xFF）为止；返回字节数（含结束元素），最多 64 个元素。
bool scanVertexDeclaration(X86& cpu, std::uint32_t ea, std::uint32_t* bytes, std::string* why) {
    for (std::uint32_t i = 0; i < 64u; ++i) {
        const std::uint32_t at = ea + i * 8u;
        if (!cpu.mem->committed(at, 8)) {
            if (why) {
                char buf[128];
                std::snprintf(buf, sizeof(buf), "顶点声明在元素 %u（0x%08X）处越界", i, at);
                *why = buf;
            }
            return false;
        }
        if (cpu.mem->rd16(at) == 0x00FFu) {
            *bytes = (i + 1u) * 8u;
            return true;
        }
    }
    if (why) *why = "顶点声明 64 个元素内没有 D3DDECL_END（Stream=0xFF）";
    return false;
}

void shimCreateVertexDeclaration(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t elements_ea = call.u32(1);
    const std::uint32_t out_ea = call.u32(2);
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)",
                 "ppDecl=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    if (elements_ea == 0) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", "pVertexElements=NULL");
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::uint32_t bytes = 0;
    std::string why;
    if (!scanVertexDeclaration(cpu, elements_ea, &bytes, &why)) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", "%s", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (bytes > 512u) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", "声明过大（%u 字节）", bytes);
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (!cpu.heap || !cpu.heap->ready()) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", "guest 堆未就绪");
        call.result = d3d9::kFail;
        return;
    }
    const std::uint32_t state = cpu.heap->alloc(kVdHeader + bytes, /*zero=*/true);
    if (state == 0) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)", "guest 堆分配失败：%s",
                 cpu.heap->lastError());
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(state, kVdMagicValue);
    cpu.mem->wr32(state + kVdDevice, self);
    cpu.mem->wr32(state + kVdBytes, bytes);
    std::memcpy(cpu.mem->host(state + kVdData), cpu.mem->host(elements_ea), bytes);
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DVertexDeclaration9", vertexDeclarationMethods(),
                                                   state, &destroyVertexDeclarationState);
    if (obj == 0) {
        cpu.heap->free(state);
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexDeclaration(+0x158)",
                 "在 guest 内存里建 IDirect3DVertexDeclaration9 对象失败");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, obj);
    // 把每个元素摘要打出来：位置/UV 流与类型是后续流水线要不要支持声明的判据。
    std::string summary;
    for (std::uint32_t at = elements_ea, i = 0; i * 8u < bytes; at += 8u, ++i) {
        const std::uint16_t stream = cpu.mem->rd16(at);
        const std::uint16_t offset = cpu.mem->rd16(at + 2);
        const std::uint8_t type = static_cast<std::uint8_t>(cpu.mem->rd8(at + 4));
        const std::uint8_t method = static_cast<std::uint8_t>(cpu.mem->rd8(at + 5));
        const std::uint8_t usage = static_cast<std::uint8_t>(cpu.mem->rd8(at + 6));
        const std::uint8_t usage_index = static_cast<std::uint8_t>(cpu.mem->rd8(at + 7));
        char one[96];
        std::snprintf(one, sizeof(one), "%s[%u:%u t%u m%u u%u i%u]", summary.empty() ? "" : " ", stream,
                      offset, type, method, usage, usage_index);
        summary += one;
    }
    d3d9Log("CreateVertexDeclaration", "元素 %u 个（%u B）⇒ 对象 0x%08X：%s", bytes / 8u, bytes, obj,
            summary.c_str());
    call.result = d3d9::kOk;
}

// ---- CreateVertexBuffer / CreateIndexBuffer（对象 + 方法表）----
void shimCreateVertexBuffer(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::CreateVertexBuffer(+0x68)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t length = call.u32(1);
    const std::uint32_t usage = call.u32(2);
    const std::uint32_t fvf = call.u32(3);
    const std::uint32_t pool = call.u32(4);
    const std::uint32_t out_ea = call.u32(5);
    const std::uint32_t shared = call.u32(6);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexBuffer(+0x68)", "ppVertexBuffer=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    if (shared != 0) {
        d3d9Log("CreateVertexBuffer", "pSharedHandle=0x%08X：本线不支持共享句柄 ⇒ D3DERR_INVALIDCALL", shared);
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t state = d3d9::createVertexBufferState(cpu, call.u32(0), length, usage, fvf, pool, &why);
    if (state == 0) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexBuffer(+0x68)", "%s", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    // ★ `on_zero` = 状态块的回收走 `ComRegistry::releaseImpl` 这个**唯一收敛点**（见
    //   `com.h` 文件头 / `d3dx9.cpp` 的 `destroyTextureState` 同款）：引用到 0 的那一次不一定
    //   是 iface 的 Release shim（宿主侧内部裸 release / SetTexture 换绑 / 设备销毁都会走到）。
    //   把回收只挂在调用点上 ⇒ 漏一处就漏一块 guest 堆 —— 本单把 VB / IB / VD 三类补齐
    //   （此前它们没有 on_zero，内部 release 到 0 时 `'VB09'` 状态块永久留在堆上）。
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DVertexBuffer9", vertexBufferMethods(),
                                                   state, &d3d9::destroyVertexBufferState);
    if (obj == 0) {
        d3d9::destroyVertexBufferState(cpu, state);
        d3d9Trap(cpu, "IDirect3DDevice9::CreateVertexBuffer(+0x68)", "建 COM 对象失败（见上一行 com 日志）");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, obj);
    d3d9Log("CreateVertexBuffer",
            "Length=%u Usage=0x%X FVF=0x%X Pool=%u ⇒ S_OK，IDirect3DVertexBuffer9 0x%08X（状态块 0x%08X）", length,
            usage, fvf, pool, obj, state);
    call.result = d3d9::kOk;
}

void shimCreateIndexBuffer(X86& cpu, ShimCall& call) {
    d3d9::DeviceInfo dev;
    if (!requireDevice(cpu, call, "IDirect3DDevice9::CreateIndexBuffer(+0x6C)", &dev)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t length = call.u32(1);
    const std::uint32_t usage = call.u32(2);
    const std::uint32_t format = call.u32(3);
    const std::uint32_t pool = call.u32(4);
    const std::uint32_t out_ea = call.u32(5);
    const std::uint32_t shared = call.u32(6);
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        d3d9Trap(cpu, "IDirect3DDevice9::CreateIndexBuffer(+0x6C)", "ppIndexBuffer=0x%08X 为 NULL / 未提交", out_ea);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, 0);
    if (shared != 0) {
        d3d9Log("CreateIndexBuffer", "pSharedHandle=0x%08X：本线不支持共享句柄 ⇒ D3DERR_INVALIDCALL", shared);
        call.result = d3d9::kInvalidCall;
        return;
    }
    std::string why;
    const std::uint32_t state = d3d9::createIndexBufferState(cpu, call.u32(0), length, usage, format, pool, &why);
    if (state == 0) {
        d3d9Log("CreateIndexBuffer", "%s ⇒ D3DERR_INVALIDCALL", why.c_str());
        call.result = d3d9::kInvalidCall;
        return;
    }
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DIndexBuffer9", indexBufferMethods(), state,
                                                   &d3d9::destroyIndexBufferState);
    if (obj == 0) {
        d3d9::destroyIndexBufferState(cpu, state);
        d3d9Log("CreateIndexBuffer", "建 COM 对象失败（见上一行 com 日志）⇒ E_FAIL");
        call.result = d3d9::kFail;
        return;
    }
    cpu.mem->wr32(out_ea, obj);
    d3d9Log("CreateIndexBuffer", "Length=%u Usage=0x%X Format=%u Pool=%u ⇒ S_OK，IDirect3DIndexBuffer9 0x%08X", length,
            usage, format, pool, obj);
    call.result = d3d9::kOk;
}

// ---- 顶点 / 索引缓冲对象的方法（槽序 = IUnknown 3 + IDirect3DResource9 8 + Lock/Unlock/GetDesc）----
void shimVertexBufferGetType(X86& cpu, ShimCall& call) {
    (void)cpu;
    (void)call;
    call.result = 6u;  // D3DRTYPE_VERTEXBUFFER
}

void shimIndexBufferGetType(X86& cpu, ShimCall& call) {
    (void)cpu;
    (void)call;
    call.result = 7u;  // D3DRTYPE_INDEXBUFFER
}

// ★ `IDirect3DResource9::GetDevice` 的微软文档明确："Calling this method will increase the internal
//   reference count on the IDirect3DDevice9 interface. Failure to call IUnknown::Release ... results in
//   a memory leak."（VB / IB 都继承 `IDirect3DResource9`）⇒ 借出时 AddRef，调用方负责 Release。
//   · guest 不 Release ⇒ 设备对象永远到不了 0：`destroyDeviceState` 不跑，后缓冲 / 深度 / 流水线块
//     + 纹理一起漏（设备销毁是第一回收点）。
//   · guest 多 Release ⇒ 减掉的是设备自己那份（CreateDevice 给的）—— 数值上"提前少一份"，
//     再少一次设备就会在还有人用的时候被回收（本仓会亮声：对象表里查不到）。
//   校验顺序：⛔ 绝不"先 AddRef 再校验"（那会把引用加到陌生对象身上）。
void shimVertexBufferGetDevice(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    const std::uint32_t device = d3d9::vertexBufferDevice(cpu, user);
    const std::uint32_t out_ea = call.u32(1);
    if (device == 0 || out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (!cpu.com || !cpu.com->addRef(cpu, device)) {
        d3d9Log("IDirect3DVertexBuffer9::GetDevice", "设备 0x%08X 借不出引用（已不是本模块的对象）⇒ D3DERR_INVALIDCALL",
                device);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, device);
    call.result = d3d9::kOk;
}

void shimIndexBufferGetDevice(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    const std::uint32_t device = d3d9::indexBufferDevice(cpu, user);
    const std::uint32_t out_ea = call.u32(1);
    if (device == 0 || out_ea == 0 || !cpu.mem->committed(out_ea, 4)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    // 同 `shimVertexBufferGetDevice` 上面的文档口径（`Resource9::GetDevice` 明确 AddRef）。
    if (!cpu.com || !cpu.com->addRef(cpu, device)) {
        d3d9Log("IDirect3DIndexBuffer9::GetDevice", "设备 0x%08X 借不出引用（已不是本模块的对象）⇒ D3DERR_INVALIDCALL",
                device);
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->wr32(out_ea, device);
    call.result = d3d9::kOk;
}

void shimVertexBufferLock(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    // ★ 诊断（默认关）：谁在填顶点缓冲（渐变层的顶点 alpha 就是在这一笔之后写进去的）。
    if (callSiteTraceOn()) printGuestChain(cpu, "vblock");
    std::string why;
    const std::uint32_t hr =
        d3d9::vertexBufferLock(cpu, user, call.u32(1), call.u32(2), call.u32(3), call.u32(4), &why);
    if (hr != d3d9::kOk) d3d9Log("VertexBuffer::Lock", "失败：%s", why.c_str());
    call.result = hr;
}

void shimVertexBufferUnlock(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    std::string why;
    const std::uint32_t hr = d3d9::vertexBufferUnlock(cpu, user, &why);
    if (hr != d3d9::kOk) d3d9Log("VertexBuffer::Unlock", "失败：%s", why.c_str());
    call.result = hr;
}

void shimIndexBufferLock(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    std::string why;
    const std::uint32_t hr =
        d3d9::indexBufferLock(cpu, user, call.u32(1), call.u32(2), call.u32(3), call.u32(4), &why);
    if (hr != d3d9::kOk) d3d9Log("IndexBuffer::Lock", "失败：%s", why.c_str());
    call.result = hr;
}

void shimIndexBufferUnlock(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    std::string why;
    const std::uint32_t hr = d3d9::indexBufferUnlock(cpu, user, &why);
    if (hr != d3d9::kOk) d3d9Log("IndexBuffer::Unlock", "失败：%s", why.c_str());
    call.result = hr;
}

// GetDesc：D3DVERTEXBUFFER_DESC = { Format, Type, Usage, Pool, Size, FVF }（24 B）
void shimVertexBufferGetDesc(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    const std::uint32_t out_ea = call.u32(1);
    std::uint32_t length = 0;
    std::uint32_t fvf = 0;
    std::uint32_t usage = 0;
    std::uint32_t pool = 0;
    std::string why;
    if (!d3d9::vertexBufferInfoOfState(cpu, user, &length, nullptr, &fvf, &why, &usage, &pool)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 24)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->fillBytes(out_ea, 0, 24);
    cpu.mem->wr32(out_ea + 0, 100u);  // D3DFMT_VERTEXDATA
    cpu.mem->wr32(out_ea + 4, 6u);    // D3DRTYPE_VERTEXBUFFER
    cpu.mem->wr32(out_ea + 8, usage); // D3DUSAGE（创建时的值）
    cpu.mem->wr32(out_ea + 12, pool); // D3DPOOL（创建时的值）
    cpu.mem->wr32(out_ea + 16, length);
    cpu.mem->wr32(out_ea + 20, fvf);
    call.result = d3d9::kOk;
}

void shimIndexBufferGetDesc(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    const std::uint32_t user = cpu.com ? cpu.com->userOf(self) : 0;
    const std::uint32_t out_ea = call.u32(1);
    std::uint32_t length = 0;
    std::uint32_t format = 0;
    std::uint32_t usage = 0;
    std::uint32_t pool = 0;
    std::string why;
    if (!d3d9::indexBufferInfoOfState(cpu, user, &length, nullptr, &format, &why, &usage, &pool)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    if (out_ea == 0 || !cpu.mem->committed(out_ea, 20)) {
        call.result = d3d9::kInvalidCall;
        return;
    }
    cpu.mem->fillBytes(out_ea, 0, 20);
    cpu.mem->wr32(out_ea + 0, format);
    cpu.mem->wr32(out_ea + 4, 7u);    // D3DRTYPE_INDEXBUFFER
    cpu.mem->wr32(out_ea + 8, usage); // D3DUSAGE（创建时的值）
    cpu.mem->wr32(out_ea + 12, pool); // D3DPOOL（创建时的值）
    cpu.mem->wr32(out_ea + 16, length);
    call.result = d3d9::kOk;
}

// Release：按状态块 magic 决定回收哪一类（设备 / 顶点缓冲 / 索引缓冲）
void shimResourceRelease(X86& cpu, ShimCall& call) {
    const std::uint32_t self = call.u32(0);
    if (!cpu.com || !cpu.com->find(self)) {
        d3d9Log("Release", "this=0x%08X 不是本 ComRegistry 的对象（重复 Release / 野指针）⇒ 返回 0", self);
        call.result = 0;
        return;
    }
    const std::uint32_t user = cpu.com->userOf(self);
    const bool last = cpu.com->refCount(self) == 1u;
    if (!cpu.com->release(cpu, self)) {
        call.result = 0;
        return;
    }
    if (last && user != 0 && cpu.mem->committed(user, 4)) {
        const std::uint32_t magic = cpu.mem->rd32(user);
        if (magic == 0x30394256u) {  // 'VB09'
            d3d9::destroyVertexBufferState(cpu, user);
        } else if (magic == 0x30394249u) {  // 'IB09'
            d3d9::destroyIndexBufferState(cpu, user);
        } else if (magic == 0x31443944u) {  // 'D9D1'
            d3d9::destroyDeviceState(cpu, user);
        }
    }
    call.result = last ? 0u : cpu.com->refCount(self);
}

// ---------------------------------------------------------------------------------------
// 导出 + 方法表
// ---------------------------------------------------------------------------------------
void shimDirect3DCreate9(X86& cpu, ShimCall& call) {
    const std::uint32_t sdk_version = call.u32(0);
    if (sdk_version != d3d9::kSdkVersion) {
        // ★ 真机语义：版本不符 ⇒ 返回 NULL（不是"我们没实现"）⇒ 如实返回 + 一行日志
        d3d9Log("Direct3DCreate9", "SDKVersion=%u（真机要求 D3D_SDK_VERSION=%u）⇒ 返回 NULL", sdk_version,
                d3d9::kSdkVersion);
        call.result = 0;
        return;
    }
    if (!cpu.com) {
        d3d9Trap(cpu, "Direct3DCreate9", "cpu.com 为空（装配问题）⇒ 拿不到 guest 可见的 COM 对象");
        call.result = 0;
        return;
    }
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3D9", direct3D9Methods(), 0);
    if (obj == 0) {
        d3d9Trap(cpu, "Direct3DCreate9", "在 guest 内存里建 IDirect3D9 对象失败（见上一行 com 日志）");
        call.result = 0;
        return;
    }
    d3d9Log("Direct3DCreate9", "SDKVersion=%u ⇒ IDirect3D9 对象 0x%08X", sdk_version, obj);
    call.result = obj;
}

// IDirect3D9：17 槽（IUnknown 3 + 14），最后一个方法 CreateDevice 在 +0x40（★ 0x497F44 实测）
const std::vector<ComMethod>& direct3D9Methods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimQueryInterface9},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimRelease},
        {0x10u, "GetAdapterCount", Conv::Stdcall, 0, &shimGetAdapterCount},             // #4
        {0x18u, "GetAdapterModeCount", Conv::Stdcall, 2, &shimGetAdapterModeCount},     // #6 ★实测
        {0x1Cu, "EnumAdapterModes", Conv::Stdcall, 4, &shimEnumAdapterModes},           // #7 ★实测
        {0x20u, "GetAdapterDisplayMode", Conv::Stdcall, 2, &shimGetAdapterDisplayMode},  // #8 ★实测
        {0x28u, "CheckDeviceFormat", Conv::Stdcall, 6, &shimCheckDeviceFormat},         // #10 ★取证
        {0x40u, "CreateDevice", Conv::Stdcall, 6, &shimCreateDevice},                   // #16 ★实测
    };
    return methods;
}

// ---- 顶点缓冲 / 索引缓冲的 vtable（IDirect3DResource9 8 槽 + Lock/Unlock/GetDesc；SDK 顺序）----
// ★ 槽位实测：`vb->Lock` 在 **+0x2C**（0x4A361E `mov eax,[ecx+2Ch]`，4 个参数 =
//   OffsetToLock/SizeToLock/ppbData/Flags）；Unlock +0x30；GetDesc +0x34。
const std::vector<ComMethod>& vertexBufferMethods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimQueryInterfaceVertexBuffer9},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimResourceRelease},
        {0x0Cu, "GetDevice", Conv::Stdcall, 1, &shimVertexBufferGetDevice},
        {0x28u, "GetType", Conv::Stdcall, 0, &shimVertexBufferGetType},
        {0x2Cu, "Lock", Conv::Stdcall, 4, &shimVertexBufferLock},
        {0x30u, "Unlock", Conv::Stdcall, 0, &shimVertexBufferUnlock},
        {0x34u, "GetDesc", Conv::Stdcall, 1, &shimVertexBufferGetDesc},
    };
    return methods;
}

const std::vector<ComMethod>& indexBufferMethods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimQueryInterfaceIndexBuffer9},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimResourceRelease},
        {0x0Cu, "GetDevice", Conv::Stdcall, 1, &shimIndexBufferGetDevice},
        {0x28u, "GetType", Conv::Stdcall, 0, &shimIndexBufferGetType},
        {0x2Cu, "Lock", Conv::Stdcall, 4, &shimIndexBufferLock},
        {0x30u, "Unlock", Conv::Stdcall, 0, &shimIndexBufferUnlock},
        {0x34u, "GetDesc", Conv::Stdcall, 1, &shimIndexBufferGetDesc},
    };
    return methods;
}

// IDirect3DDevice9：119 槽（IUnknown 3 + 116），最后一个方法 CreateQuery 在 +0x1D8。
// ★ 槽号 = 偏移/4；**每一个非哨兵槽都有 `.lst` 站点或明说"未取证"**：
//   #3  +0x0C  TestCooperativeLevel        ★ 0x498842 / 0x498A02（P0：恒 S_OK）
//   #7  +0x1C  GetDeviceCaps              ★ 0x499123
//   #16 +0x40  Reset                      ★ 0x49881F / 0x498878 / 0x498A3E（P0：重建后缓冲 + 清流水线）
//   #17 +0x44  Present                    ★ 第一帧判据（0x498AD6：4 个参数）
//   #20 +0x50  SetDialogBoxMode           ★ 0x4990C5
//   #26 +0x68  CreateVertexBuffer         ★ 0x4A35B4（Length=0x90 Usage=8 FVF=0x244 Pool=1）
//   #27 +0x6C  CreateIndexBuffer          ← 未取证（SDK 顺序）
//   #28 +0x70  CreateRenderTarget         ★ 0x4B4C5F（8 参数；F1 截图 → BMP）
//   #30 +0x78  UpdateSurface              ★ 0x4A479D（存档：复制到缩略图表面；4 个参数）
//   #32 +0x80  GetRenderTargetData        ★ 0x4A05D2（存档缩略图：纹理 RT → 离屏表面）
//   #36 +0x90  CreateOffscreenPlainSurface ★ 0x4A0570（同上；Pool=2 SYSTEMMEM）
//   #41 +0xA4  BeginScene                 ★ 0x497F6F（0 参数）
//   #42 +0xA8  EndScene                   ★ 0x497FC8（0 参数）
//   #43 +0xAC  Clear                      ★ 0x498B6D（6 参数）
//   #44 +0xB0  SetTransform               ★ 0x4A1D79（State=3/2/0x100）
//   #45 +0xB4  GetTransform               ← 未取证（SDK 顺序；夹具用）
//   #46 +0xB8  MultiplyTransform          ← 未取证（SDK 顺序）
//   #47 +0xBC  SetViewport                ★ 0x498907（1 参数 = pViewport）
//   #48 +0xC0  GetViewport                ← 未取证（SDK 顺序；夹具用）
//   #49 +0xC4  SetMaterial                ★ 0x48E156（1 参数；前一站 memset 0x44 = sizeof(D3DMATERIAL9)）
//   #51 +0xCC  SetLight                   ★ 0x4A1E4D（2 参数；表项 0x68 = sizeof(D3DLIGHT9)）
//   #53 +0xD4  LightEnable                ★ 0x4A1E5A（Index, 1）
//   #57 +0xE4  SetRenderState             ★ 0x4A1DFD（ZENABLE=7 等）
//   #58 +0xE8  GetRenderState             ← 未取证
//   #65 +0x104 SetTexture                 ★ 0x479E12（Stage, pTexture）
//   #66 +0x108 GetTexture                 ← 未取证
//   #67 +0x10C SetTextureStageState       ★ 0x479AFA（Stage,Type,Value 各 1 组 = COLOROP/ARG）
//   #68 +0x110 GetTextureStageState       ← 未取证
//   #69 +0x114 SetSamplerState            ★ 0x479ACE（MINFILTER/MAGFILTER=LINEAR）
//   #70 +0x118 GetSamplerState            ← 未取证
//   #71 +0x11C ValidateDevice             ← 未取证
//   #75 +0x12C SetScissorRect             ← 未取证
//   #76 +0x130 GetScissorRect             ← 未取证
//   #77 +0x134 SetSoftwareVertexProcessing ★ 0x479B99 / 0x479D55（P0：只记录）
//   #81 +0x144 DrawPrimitive              ★ 0x4A37C5（TRIANGLESTRIP,0,2 夹在 ZENABLE 开关之间）
//   #82 +0x148 DrawIndexedPrimitive       ★ 0x4C39A9（6 参数）
//   #83 +0x14C DrawPrimitiveUP            ★ 0x48E16D（LINELIST,1,data,0x1C）
//   #84 +0x150 DrawIndexedPrimitiveUP     ← 未取证（SDK 顺序）
//   #87 +0x15C SetVertexDeclaration       ← 未取证（本线只支持 FVF；非空 ⇒ INVALIDCALL）
//   #88 +0x160 GetVertexDeclaration       ← 未取证
//   #89 +0x164 SetFVF                     ★ 0x4A3610（FVF=0x244）· 0x48E0A3（FVF=0x42）
//   #90 +0x168 GetFVF                     ← 未取证
//   #100 +0x190 SetStreamSource           ★ 0x4A35FE（Stream=0, vb, 0, Stride=0x24）
//   #104 +0x1A0 SetIndices                ← 未取证
const std::vector<ComMethod>& device9Methods() {
    static const std::vector<ComMethod> methods = {
        {0x00u, "QueryInterface", Conv::Stdcall, 2, &shimQueryInterfaceDevice9},
        {0x04u, "AddRef", Conv::Stdcall, 0, &shimAddRef},
        {0x08u, "Release", Conv::Stdcall, 0, &shimRelease},
        {0x0Cu, "TestCooperativeLevel", Conv::Stdcall, 0, &shimTestCooperativeLevel},  // #3
        {0x1Cu, "GetDeviceCaps", Conv::Stdcall, 1, &shimGetDeviceCaps},           // #7
        {0x40u, "Reset", Conv::Stdcall, 1, &shimReset},                           // #16
        {0x44u, "Present", Conv::Stdcall, 4, &shimPresent},                       // #17 第一帧判据
        {0x48u, "GetBackBuffer", Conv::Stdcall, 4, &shimGetBackBuffer},           // #18 ★ 0x4A51DF
        {0x50u, "SetDialogBoxMode", Conv::Stdcall, 1, &shimSetDialogBoxMode},     // #20
        {0x68u, "CreateVertexBuffer", Conv::Stdcall, 6, &shimCreateVertexBuffer},  // #26
        {0x6Cu, "CreateIndexBuffer", Conv::Stdcall, 6, &shimCreateIndexBuffer},    // #27
        {0x70u, "CreateRenderTarget", Conv::Stdcall, 8, &shimCreateRenderTarget},  // #28 ★ 0x4B4C5F
        {0x78u, "UpdateSurface", Conv::Stdcall, 4, &shimUpdateSurface},           // #30 ★ 0x4A479D
        {0x80u, "GetRenderTargetData", Conv::Stdcall, 2, &shimGetRenderTargetData},  // #32 ★ 0x4A05D2
        {0x90u, "CreateOffscreenPlainSurface", Conv::Stdcall, 6,
         &shimCreateOffscreenPlainSurface},                                       // #36 ★ 0x4A0570
        {0x94u, "SetRenderTarget", Conv::Stdcall, 2, &shimSetRenderTarget},       // #37 ★ 0x4A778B
        {0xA4u, "BeginScene", Conv::Stdcall, 0, &shimBeginScene},                 // #41
        {0xA8u, "EndScene", Conv::Stdcall, 0, &shimEndScene},                     // #42
        {0xACu, "Clear", Conv::Stdcall, 6, &shimClear},                           // #43
        {0xB0u, "SetTransform", Conv::Stdcall, 2, &shimSetTransform},             // #44
        {0xB4u, "GetTransform", Conv::Stdcall, 2, &shimGetTransform},             // #45
        {0xB8u, "MultiplyTransform", Conv::Stdcall, 2, &shimMultiplyTransform},   // #46
        {0xBCu, "SetViewport", Conv::Stdcall, 1, &shimSetViewport},               // #47
        {0xC0u, "GetViewport", Conv::Stdcall, 1, &shimGetViewport},               // #48
        {0xC4u, "SetMaterial", Conv::Stdcall, 1, &shimSetMaterial},               // #49
        {0xCCu, "SetLight", Conv::Stdcall, 2, &shimSetLight},                     // #51
        {0xD4u, "LightEnable", Conv::Stdcall, 2, &shimLightEnable},               // #53
        {0xE4u, "SetRenderState", Conv::Stdcall, 2, &shimSetRenderState},         // #57
        {0xE8u, "GetRenderState", Conv::Stdcall, 2, &shimGetRenderState},         // #58
        {0xECu, "CreateStateBlock", Conv::Stdcall, 2, &shimCreateStateBlock},     // #59 ★0x478446
        {0x104u, "SetTexture", Conv::Stdcall, 2, &shimSetTexture},                // #65
        {0x108u, "GetTexture", Conv::Stdcall, 2, &shimGetTexture},                // #66
        {0x10Cu, "SetTextureStageState", Conv::Stdcall, 3, &shimSetTextureStageState},  // #67
        {0x110u, "GetTextureStageState", Conv::Stdcall, 3, &shimGetTextureStageState},  // #68
        {0x114u, "SetSamplerState", Conv::Stdcall, 3, &shimSetSamplerState},      // #69
        {0x118u, "GetSamplerState", Conv::Stdcall, 3, &shimGetSamplerState},      // #70
        {0x11Cu, "ValidateDevice", Conv::Stdcall, 1, &shimValidateDevice},        // #71
        {0x12Cu, "SetScissorRect", Conv::Stdcall, 1, &shimSetScissorRect},        // #75
        {0x130u, "GetScissorRect", Conv::Stdcall, 1, &shimGetScissorRect},        // #76
        {0x134u, "SetSoftwareVertexProcessing", Conv::Stdcall, 1,
         &shimSetSoftwareVertexProcessing},                                       // #77 ★0x479B99
        {0x144u, "DrawPrimitive", Conv::Stdcall, 3, &shimDrawPrimitive},          // #81
        {0x148u, "DrawIndexedPrimitive", Conv::Stdcall, 6, &shimDrawIndexedPrimitive},  // #82
        {0x14Cu, "DrawPrimitiveUP", Conv::Stdcall, 4, &shimDrawPrimitiveUP},      // #83
        {0x150u, "DrawIndexedPrimitiveUP", Conv::Stdcall, 8, &shimDrawIndexedPrimitiveUP},  // #84
        {0x158u, "CreateVertexDeclaration", Conv::Stdcall, 2, &shimCreateVertexDeclaration},  // #86 ★0x4C1BF2
        {0x15Cu, "SetVertexDeclaration", Conv::Stdcall, 1, &shimSetVertexDeclaration},  // #87
        {0x160u, "GetVertexDeclaration", Conv::Stdcall, 1, &shimGetVertexDeclaration},  // #88
        {0x164u, "SetFVF", Conv::Stdcall, 1, &shimSetFVF},                        // #89 ★0x4A3610
        {0x168u, "GetFVF", Conv::Stdcall, 1, &shimGetFVF},                        // #90
        {0x190u, "SetStreamSource", Conv::Stdcall, 4, &shimSetStreamSource},      // #100 ★0x4A35FE
        {0x1A0u, "SetIndices", Conv::Stdcall, 1, &shimSetIndices},                // #104
        // ★ 哨兵（fn = nullptr ⇒ comUnsupported）：把 vtable 撑到接口的真实大小，
        //   让还没填的槽也变成"打印 iface+偏移再停机器"，而不是读 vtable 之外的堆字节。
        {kLastDeviceSlotOffset, "unsupported+0x1D8", Conv::Stdcall, 0, nullptr},
    };
    return methods;
}

}  // namespace

void registerD3D9Shims(ShimRegistry& shims) {
    // 本安装**唯一**的 d3d9 导入（`.lst` 0x498D0F `call j_Direct3DCreate9`，参数 0x20）。
    // ★ 静态导入 ⇒ 走 `add`（IAT 桩页），⛔ 不是 dynamic_exports 那条动态解析路。
    shims.add("d3d9", "Direct3DCreate9", Conv::Stdcall, 1, &shimDirect3DCreate9);
}

// =====================================================================================
// 导出面：VB / IB 的对象工厂（`shims/d3d9_buffers.h`）
//
// ★ 与上面 `shimCreateVertexBuffer` / `shimCreateIndexBuffer` 的"建对象"那 10 行**逐行同形**：
//   状态块（`createVertexBufferState` / `createIndexBufferState`）+ `createObject` + 失败回滚。
//   方法表与状态语义仍然只有一份（`vertexBufferMethods()` / `indexBufferMethods()` 复用）。
// ★ 为什么**不**把既有 shim 改成调这里：那会把"状态块失败 ⇒ D3DERR_INVALIDCALL / 建 COM 对象失败
//   ⇒ E_FAIL"这两条既有返回码合成一条（既有 shim 的语义要求"一字不改"）。宁可多 10 行。
// =====================================================================================
namespace d3d9 {

std::uint32_t createVertexBufferObject(X86& cpu, std::uint32_t device_object, std::uint32_t length,
                                       std::uint32_t usage, std::uint32_t fvf, std::uint32_t pool,
                                       std::string* why) {
    if (!cpu.com || !cpu.mem || !cpu.heap) {
        if (why) *why = "建顶点缓冲对象：cpu.com / cpu.mem / cpu.heap 有空（装配问题）";
        return 0;
    }
    const std::uint32_t state = createVertexBufferState(cpu, device_object, length, usage, fvf, pool, why);
    if (state == 0) return 0;
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DVertexBuffer9", vertexBufferMethods(),
                                                    state, &destroyVertexBufferState);
    if (obj == 0) {
        // 半成品不留在 guest 堆（与 shimCreateVertexBuffer 的失败路径同口径）
        destroyVertexBufferState(cpu, state);
        if (why) *why = "在 guest 内存里建 IDirect3DVertexBuffer9 对象失败（见上一行 com 日志）";
        return 0;
    }
    return obj;
}

std::uint32_t createIndexBufferObject(X86& cpu, std::uint32_t device_object, std::uint32_t length,
                                      std::uint32_t usage, std::uint32_t format, std::uint32_t pool,
                                      std::string* why) {
    if (!cpu.com || !cpu.mem || !cpu.heap) {
        if (why) *why = "建索引缓冲对象：cpu.com / cpu.mem / cpu.heap 有空（装配问题）";
        return 0;
    }
    const std::uint32_t state = createIndexBufferState(cpu, device_object, length, usage, format, pool, why);
    if (state == 0) return 0;
    const std::uint32_t obj = cpu.com->createObject(cpu, "IDirect3DIndexBuffer9", indexBufferMethods(), state,
                                                    &destroyIndexBufferState);
    if (obj == 0) {
        destroyIndexBufferState(cpu, state);
        if (why) *why = "在 guest 内存里建 IDirect3DIndexBuffer9 对象失败（见上一行 com 日志）";
        return 0;
    }
    return obj;
}

}  // namespace d3d9

}  // namespace lift
