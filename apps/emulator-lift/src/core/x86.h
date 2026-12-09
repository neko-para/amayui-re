// emulator-lift · guest CPU 状态 + 寄存器 / 有效地址 helper
//
// ★ 执行单位是 **basic block**，不是 `sub_`（README §2.2）：`jmp/call/ret` 只改 `eip` 并回 dispatcher。
// ★ 块由**运行时解码**填充（`table[EA]`），本线默认**不产出任何生成代码**（D2）。
// ★ guest 内存是独立地址空间（`GuestMemory`）；⛔ 宿主指针不进 guest 槽。
// ★ x87 的实数模型 = **`double`**（D49，2026-11-15 用户裁决）：尾数 53 位、PC 字段无效、
//   RC 只影响整数转换与 `frndint`。⛔ 不再是 SoftFloat 的 `extF80`（16 字节槽）。
// ★ **这里的字节偏移是生成代码契约**：AOT 发射器把 x87 状态放进 `%cpu`（`X86*`），
//   它用的偏移来自 `runtime/x87_layout.h`（唯一一份常量），由 `lift_abi.cpp` 的
//   `static_assert(offsetof(...))` 钉住。⇒ **改本文件 X87State 的字段顺序 / 类型必须同步
//   `x87_layout.h`**，否则构建当场红（`lift_abi.cpp` 那一组断言就是判据）。
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/clock.h"
#include "core/decode.h"
#include "core/handles.h"
#include "core/heap.h"
#include "core/host_depth.h"  // I6：宿主 call 深度守卫的状态（`X86::host_call_depth`）
#include "core/host_services.h"  // `sehOf(cpu)` 要从 `HostServices::seh()` 回落（P2 接缝）
#include "core/insn.h"
#include "core/memory.h"
#include "core/process_state.h"  // 进程级标量（第二 guest 上下文共享；P2 接缝）
#include "core/regs.h"
#include "core/shims.h"

namespace lift {

struct X86;
struct PeImage;
class HostServices;
class Vfs;
class ComRegistry;
class GuestCallStack;
class WindowManager;
class FontEngine;
class AudioEngine;
class CriticalSectionTable;
// ★ P2 接缝（winmm 设计 v2 §2.8 #1）：第二 guest 上下文的每线程 SEH 状态机与定时器服务。
//   这里只前置声明 —— `x86.h` 不拖 `seh.h` / `winmm_timers.h` 的整条 include 链。
class Seh;
class WinmmTimerService;

// ★ 2026-12-10（P0 产品面清理）：`void* cache` / `cache_hooks` / `BlockCacheHooks` / `BlockCache`
//   与它们的三条 helper（`cachePeek` / `cacheInstallShim` / `noteGuestWrite`）已随解释器
//   （`src/interp`，批次 4A）一起删除。AOT 臂的"桩 EA → 可调用"只有一条通路：`ShimRegistry` 的
//   桩表（`byStubEa` / `idForStub`），见 `src/aot/lift_abi.cpp` 的 `liftShimCommon`。
//   ⇒ ⛔ 不要再把块缓存接回 `X86`：那会改回三处被 `x87_layout.h` 钉住的偏移（`kGuestThreadIsMain` /
//     `kAudioFeeder` / `kInsns` 各 −24），而且 AOT 从来没有消费过它。

// x87 状态（8 寄存器栈 + 控制/状态字 + TOP + tag）
//
// ★ **布局是生成代码契约**（见文件头最后一段 + `runtime/x87_layout.h`）：
//     `regs` = 8 个 double（64 B, +0）· `control` u16 (+64) · `status` u16 (+66) ·
//     `top` u8 (+68) · `tag` u16 (+70)。⚠ 字段顺序/类型一改就要同步 `x87_layout.h`。
struct X87State {
    // ★ D49：每个寄存器一个 **`double`**（不再是 SoftFloat `extFloat80_t` 的 16 字节原位字节）。
    double regs[8] = {};
    std::uint16_t control = 0x037Fu;  // 缺省控制字（x87 reset 值）；PC 位能读能写但**不生效**
    std::uint16_t status = 0;         // 状态字（异常位 + C0..C3 + TOP）
    std::uint8_t top = 0;             // 0..7
    std::uint16_t tag = 0xFFFFu;      // 每 2 位一个寄存器（8 个 = 16 位）：0=valid 1=zero 2=special 3=empty

    void setEmpty(int i) { tag = static_cast<std::uint16_t>((tag & ~(3u << (2 * i))) | (3u << (2 * i))); }
    void setValid(int i) { tag = static_cast<std::uint16_t>(tag & ~(3u << (2 * i))); }
    void setZero(int i) { tag = static_cast<std::uint16_t>((tag & ~(3u << (2 * i))) | (1u << (2 * i))); }
    bool empty(int i) const { return ((tag >> (2 * i)) & 3u) == 3u; }
    int phys(int i) const { return (top + i) & 7; }  // ST(i) → 物理槽
    void reset();
};

// guest 回调的续延状态（目前只有 `EnumSystemLocalesA` 用；一个宿主装配一份 ⇒ 放进 ShimState）
//   ★ 原话是"一台 `Machine` 一份" —— `Machine` 已随批次 4（2026-12-10）删除，今天只有 `AotHost`。
//
// ★ 机制（为什么需要它）：shim 是"被 dispatcher 调用的宿主函数"，它**不能**在栈里直接调 guest
//   代码。所以把控制权交回去：
//     ① shim 把 guest 栈铺成回调帧（`[esp]` = 续延桩地址，`[esp+4..]` = 参数），把 `cpu.eip`
//        指向 guest 回调，并置 `ShimCall::take_control` ⇒ `invoke()` 不再改写 esp/eip；
//     ② 回调 `ret` 落到**续延桩**（一条**注册表发过号的真桩 EA** —— 唯一识别集合 =
//        桩页内的 `byStubEa`），它的 shim 读这份状态，决定"下一个回调"还是"恢复原始 esp/eip 返回调用点"。
//   ⛔ 不要用它做"通用异步"：本模拟器没有线程 / APC，这里只是"同步枚举回调"的一条受控通道。
struct GuestCallbackState {
    bool active = false;             // 有未完成的枚举
    std::uint32_t ret_ea = 0;        // 原始调用点的返回地址
    std::uint32_t saved_esp = 0;     // 原始调用点的 esp（指向 ret_ea）
    std::uint32_t cleanup_bytes = 0; // 收尾时要抬的栈字节（= 4 + argc*4，原本由 invoke() 做）
    std::uint32_t callback_ea = 0;   // guest 回调地址
    std::uint32_t scratch_ea = 0;    // 参数缓冲区（guest 堆；由发起方分配）
    std::uint32_t scratch_len = 0;
    // ★ 续延桩的 guest 地址 = 注册表发给 `lift!__guest_callback_return` 的那条 `ShimDef::stub_ea`
    //   （形状 = 桩页基 + 槽号*4）。⛔ 不是字面量：唯一识别集合 = 桩页内 `byStubEa`
    //   （块缓存已于 2026-12-10 删除；字面量 `0x7FFEF000` 在桩页外，从来接不住）。由发起方在
    //   `startGuestCallback` 之前填。
    //   ★ 加这个字段不动任何被钉住的偏移：`lift_abi.cpp` 的 18 条 static_assert 只钉 `shim`
    //     **之前**的字段（r / eip / eflags / fpu / xmm / mxcsr / seg / fs_base / gs_base）。
    std::uint32_t cont_ea = 0;
    std::vector<std::uint32_t> args; // 每次回调的第 0 个参数（指向 scratch 里的一个串）
    std::size_t next = 0;            // 下一个要传的参数下标
    const char* api = nullptr;       // 诊断用（"EnumSystemLocalesA"）
};

// ★ AOT winmm runner 用：`WinmmContext::beginFrame` 把这次 guest 调用的返回地址写成它，
//   `AotWinmmRunner::run` 认出它即回调返回。**主线程不再识别**（非 AOT 定时器路径已删除）。
constexpr std::uint32_t kTimerCallbackReturnEa = 0x7FFEF004u;

// shim 需要跨调用保存的**进程级**状态（⛔ 不要用 C++ 静态变量：一台机器一份）。
// ★ 进程级标量（`va_cursor` / `va_limit` / 发号 / TLS 位图）在 P2 收归 `ProcessState`（见
//   `runtime/process_state.h`）：装配后的宿主（今天只有 `AotHost`；`Machine` 已随批次 4 删除）
//   另有一份并经 `X86::proc` 共享。**没有 proc 的旧夹具**仍用本结构里的三个旧字段 —— `processOf(cpu)`
//   的视图会把"有 proc / 没有 proc"统一成同一组读写入口（⛔ 不复制存储、⛔ 不删这些字段）。
struct ShimState {
    std::uint32_t last_error = 0;        // GetLastError / SetLastError
    std::uint32_t process_id = 0x00001000u;
    std::uint32_t thread_id = 0x00001004u;
    // ★ 伪线程（SCOPE §1）：CreateThread 只发句柄、不执行 start routine。
    //   id 从 0x1008 起递增，保证 trace 确定且不同伪线程可区分。
    //   ★ P2 起：装配后的进程走 `ProcessState::allocGuestThreadId()`（唯一发号器）；
    //     这个字段**保留**为没有 `proc` 的旧夹具的 fallback 存储。
    std::uint32_t next_pseudo_thread_id = 0x00001008u;
    std::uint32_t process_handle = 0xFFFFFFFFu;   // 伪句柄
    std::uint32_t thread_handle = 0xFFFFFFFEu;
    std::uint32_t heap_handle = 0x00010000u;      // GetProcessHeap 的返回
    std::uint32_t module_handle = 0;              // 主模块（= image_base）
    std::uint32_t module_size = 0;                // 主模块的映射长度（SizeOfImage；GetModuleHandleEx(FROM_ADDRESS) 用）
    // ★ 2026-11-04 改口径：AGERC.DLL 是**真实装载的 guest 模块**（今天的落点是
    //   `core/agerc_load.h` 的 `loadAgercModuleImage`；当初写在 `Machine::loadAgercModule`，
    //   `Machine` 已随批次 4 删除）。
    //   `agerc_base` 是它真实的 HINSTANCE / ImageBase（节已映射进 guest）；`agerc_image` 指向
    //   那份 `PeImage`（资源 / 版本从这里解析，⛔ 不重读宿主文件）。
    //   两者为 0 / nullptr ⇒ **没有装载 AGERC 镜像**（LoadLibrary 返回 0 + 126，⛔ 不假装成功）。
    const PeImage* agerc_image = nullptr;
    std::uint32_t agerc_base = 0;
    std::uint32_t agerc_instance = 0;             // 旧口径的假实例（2026-11-04 起不再使用；真实 HINSTANCE = agerc_base）
    bool agerc_loaded = false;                    // guest 调过 LoadLibrary("AGERC.DLL") 吗（GetProcAddress 的前提）
    std::uint32_t cmdline_ea = 0;                 // guest 里的命令行
    std::uint32_t exe_path_ea = 0;                // guest 里的 exe 全路径
    std::uint32_t env_ea = 0;                     // guest 里的环境块（UTF-16）
    // ★ P2：这两个字段**保留**为没有 `X86::proc` 的旧夹具的 fallback 存储（产品路径改走
    //   `ProcessState`，见 `processOf(cpu)`）。⛔ 不要删：`tests/region_layout` 以外的旧夹具 /
    //   手工装配 `X86` 的用例仍靠它们拿 `VirtualAlloc` 的 bump 区。
    std::uint32_t va_cursor = 0;                  // VirtualAlloc 的 bump 指针
    std::uint32_t va_limit = 0;
    std::uint32_t exit_code = 0;
    std::uint32_t critical_section_count = 0;      // 统计用
    std::uint32_t unimplemented_calls = 0;         // 缺口计数（A5）
    // ★ 帧导出（宿主诊断，不参与 guest 语义）：`{frame}` 替换成 4 位帧号；
    //   为空 = 不导出。`max_frames != 0` 时 Present 到该帧数后主动停（--max-frames）。
    std::string frame_dump;
    std::uint32_t max_frames = 0;
    // ★ alertable 等待的语义缺口只提示一次（无 APC 队列 ⇒ 永不返回 WAIT_IO_COMPLETION）
    bool warned_alertable = false;
    GuestCallbackState callback;                   // guest 回调续延（EnumSystemLocalesA）
};

// ★ 停机**种类**（纯宿主状态，`X86` 上的一份提示）：`shim` 置 `running=false` 时顺手写下
//   "这不是正常结局"，宿主 run 循环（今天 = `AotHost::run`，`aot_run.cpp`；原 `Machine::run`
//   已随批次 4 删除）在 shim 返回后据此把停机原因归到
//   `AotStop::ResourceExhausted` / `AotStop::Trap`（原 `RunResult::reason` / `StopReason` 已删）。
//   ★ 为什么必须有它：run 循环的汇入点只能看 `def->fn != nullptr`（`had_impl`），
//     而 `ExitProcess` 与 `d3dxResourceStop` / `comUnsupported` 的 `had_impl` **都是真** ——
//     没有这份提示就只能一律落 `Stopped`（ok ⇒ exit 0，正是本单要消掉的缝）。
//   ★ 生命周期：run 循环每轮开头重置成 `None`（`aot_run.cpp` 的"按轮重置"；原 `Machine::run`
//     的同一处置已随批次 4 删除）；**只有** shim 的停机点写它，⛔ 不进 guest 内存、不影响 guest 布局 / API。
enum class HostStopKind : std::uint8_t {
    None = 0,           // 正常主动停（ExitProcess / TerminateProcess / --max-frames / 影片放完 …）
    ResourceExhausted,  // 我方 arena / guest 堆不够
    Trap,               // 已注册但方法槽 / 形态没实现（含 COM 装配错）
};

struct X86 {
    // ---- 通用寄存器（下标见 GprIndex）----
    // ★ 前 40 B 是**生成代码 / ABI 契约**：`r[8]@0..31 / eflags@32 / eip@36` ⇒ 与 `LiftRegs`
    //   （r + eflags，sizeof 36）逐字节同布局、`eip` 紧跟在其后；`seg@40` 起才是另一组字段。
    //   判据 = `lift_abi.cpp` / `tests/lift_abi_probe.cpp` 的 `offsetof` 断言（⛔ 不要换顺序）。
    std::uint32_t r[8] = {};   // EAX ECX EDX EBX ESP EBP ESI EDI
    std::uint32_t eflags = 0x202u;  // IF=1
    std::uint32_t eip = 0;
    std::uint16_t seg[6] = {};      // ES CS SS DS FS GS（选择子）
    std::uint32_t fs_base = 0;      // guest TEB（⛔ 不是宿主 fs）
    std::uint32_t gs_base = 0;
    X87State fpu;
    // MMX 复用 x87 寄存器槽的**低 64 位**（Intel：MMX 与 x87 共用同一组物理寄存器）；
    // SSE 的 XMM 是独立寄存器文件（32 位 guest 只有 xmm0..7）。按 32 位小端 lane 存：
    // `xmm[i][0]` = 最低 dword。⛔ 不要动已有寄存器 / 内存接口。
    std::uint32_t xmm[8][4] = {};
    std::uint8_t* xmmBytes(int i) { return reinterpret_cast<std::uint8_t*>(xmm[i & 7]); }
    const std::uint8_t* xmmBytes(int i) const { return reinterpret_cast<const std::uint8_t*>(xmm[i & 7]); }
    // ★ SSE 的 MXCSR（Intel Vol.1 §10.2.3）：本仓**只建模 IE（bit0 = invalid）**。
    //   为什么只建模这一位：`comiss` 与 `ucomiss` 对 **QNaN** 的差别（前者置 #I、后者不置）
    //   是 SDM 明确分开的语义，而它是**唯一**能观测这条差别的地方。其余位（DE/ZE/OE/UE/PE、
    //   掩码位、舍入控制）没有消费者（本仓没有 `ldmxcsr` / `stmxcsr` / `fxsave`，也不投递 #XM）⇒
    //   ⛔ 不假装建模：只保留复位值 0x1F80（= 全部异常屏蔽 + 就近舍入）并只置 IE。
    // ★ 与 x87 的关系：MXCSR 是**独立**寄存器，`finit` / `fldcw` / `emms` 都不碰它。
    std::uint32_t mxcsr = 0x1F80u;
    ShimState shim;

    // ---- 服务（由 AotHost 装配；shim 直接从这里取）----
    GuestMemory* mem = nullptr;
    GuestHeap* heap = nullptr;
    HandleTable* handles = nullptr;
    Clock* clock = nullptr;
    ShimRegistry* shims = nullptr;
    Vfs* vfs = nullptr;
    // ★ 2026-12-10：`void* cache` / `LstIndex* lst` / `Machine* machine` 三个指针已删（P0 产品面
    //   清理；解释器随批次 4A 退役）⇒ 下面 `image` 起的字段各前移 24 B，`x87_layout.h` 的三条常量
    //   同步 −24（`kGuestThreadIsMain` 616 / `kAudioFeeder` 1696 / `kInsns` 1664，+skew）。
    const PeImage* image = nullptr;
    ComRegistry* com = nullptr;
    GuestCallStack* calls = nullptr;
    WindowManager* windows = nullptr;
    // ★ P2：宿主字体层（FreeType 桥 + 合成字形接缝）；gdi32 的字体 / 文本 shim 从这里取。
    FontEngine* fonts = nullptr;
    // ★ 方案 D（docs/thread-model-feasibility.md §5.1）：音频设备模型 + 喂料泵。
    //   nullptr / mode=Off ⇒ 旧 silent 口径；kernel32_sync 的 CreateThread/SetEvent/Wait 钩子
    //   只在 `audio->enabled()` 时接管音频喂料线程。
    AudioEngine* audio = nullptr;
    // ★ 方案 C：guest CRITICAL_SECTION 的宿主递归锁（真线程 feeder 与主线程共用）。
    //   nullptr ⇒ 旧的单线程账本口径（纯档夹具 / 未装配）。
    CriticalSectionTable* cs_table = nullptr;
    // ★ 2026-12-10：`Machine* machine`（宿主侧归属）已删 —— 解释器 / `Machine` 随批次 4A 退役，
    //   AOT **有意**没有 Machine。宿主归属的唯一判据就是 `host` + `HostServices::ownsCpu(cpu)`
    //   （见 `hostOf` 的说明）。⛔ 不要再加一个"指向某台装配者"的字段：那是同一个问题第二份答案。

    // ★ 宿主服务（`runtime/host_services.h`）：shim 侧要的那几份状态对象（surfaces / presenter /
    //   gpuRaster / seh / decoder / close-confirm）从**这里**取，⛔ 不从"某台装配者对象"取 ——
    //   AOT 臂不构造解释器那套装配，但它必须能跑**同一批** shim（父级裁决 D4）。
    //   · AOT：`AotHost::init()` 自己那份（这些对象都归它）；
    //   ★ 纯宿主指针：不进 guest 内存、不改 guest 布局 / 地址 / COM ABI。
    //   ★ 取用面只有一个：`hostOf(cpu)`（见本文件末尾）。
    HostServices* host = nullptr;

    // =================================================================================
    // ★ P2 接缝（winmm 设计 v2 §2.8 #1）：第二 guest 上下文必须先落在结构上。
    //   `cpu_.winmm` 在 P2 **仍为 nullptr**（接服务是 P4）⇒ AOT 行为逐位不变。
    // =================================================================================
    // 进程级标量（`va_cursor/va_limit/thread id 发号/TLS 位图`）：装配后的宿主各拥有一份，
    // 第二 `X86`（`winmm_cpu_ = *cpu_`）只共享同一个指针。见 `processOf(cpu)` 与
    // `runtime/process_state.h`。nullptr ⇒ 回落 `ShimState` 的旧字段（旧夹具）。
    ProcessState* proc = nullptr;
    // 每线程 SEH 状态机（`Seh` 只存 EA/整数，可实例化多份）。nullptr ⇒ 回落 `hostOf(cpu)->seh()`
    // （今天的行为）；见 `sehOf(cpu)`。winmm 的第二上下文在 P3 把自己的 `Seh` 接到这里。
    Seh* seh = nullptr;
    // winmm 定时器服务（非拥有；回调里再 `timeSetEvent/killEvent` 要回到同一张表）。
    // ★ P2 **不接线**：这个字段只保证第二 `X86` 的拷贝能带上它（P4 才由 `AotHost` 设上）。
    WinmmTimerService* winmm = nullptr;
    // 这份 `X86` 是不是**主线程**（P3 的原子闸 / 宿主 UI 闸判据；P2 只落字段）。
    // ★ 拷贝 `X86` 时会一起带走 —— `winmm_cpu_` 的装配方（P3）必须显式置 false；
    //   `audio_cpu_ = *cpu_` 今天也会拷贝 true，但 P2 不消费这个字段 ⇒ 行为不变。
    bool guest_thread_is_main = true;

    // ---- 最近执行过的指令（诊断用环形缓冲；停在 eip=0 这类地方时能看见"从哪来"）----
    // ★ 2026-11-14（阶段 B 复审判 P2-1）：24 → 64。原因不是"诊断想多看几条"，而是当年
    //   `tests/lift_ir_shim.cpp` 要**真的**从这个缓冲拼解释器的控制流序列（28 条）：
    //   24 时前 4 条（含函数入口自己）已经滚出窗口，"三个目标 EA 都在窗口里"只是**载荷长度**
    //   的巧合，不是机制。64 让 28 条完整可见；测试另断言 `last_count == insns`（截断即红）。
    // ★ 2026-12-10（P0b §5）：解释器臂已从 `lift-ir-shim` 删除 ⇒ 那条"拼控制流序列"的用法**不再存在**
    //   （今天没有任何用例读 `last_count` / `last_eip`）。缓冲与 `kLastInsns=64` 只为诊断保留：
    //   `dumpRecentInsns` 仍读它，停机现场仍需"从哪来"。⛔ 不要按它曾经的长度需求去调参数。
    static constexpr int kLastInsns = 64;
    std::uint32_t last_eip[kLastInsns] = {};
    const char* last_mnemonic[kLastInsns] = {};
    std::uint32_t last_flags[kLastInsns] = {};
    int last_count = 0;
    int last_head = 0;
    void noteInsn(std::uint32_t ea, const char* mn) {
        last_eip[last_head] = ea;
        last_mnemonic[last_head] = mn;
        last_flags[last_head] = eflags;
        last_head = (last_head + 1) % kLastInsns;
        if (last_count < kLastInsns) ++last_count;
    }

    // ---- 运行状态 ----
    bool running = true;
    std::uint64_t insns = 0;      // 已执行指令数（确定性 trace / bench 用）
    const char* stop_why = nullptr;
    // ★ 停机种类提示（见上面的 `HostStopKind`）：只由 shim 的停机点写，宿主 run 循环
    //   （`AotHost::run`）每轮重置；纯宿主状态，⛔ 不进 guest 内存 / 不改 guest 可见地址。
    HostStopKind stop_kind = HostStopKind::None;

    // ★ 宿主 stop 的**控制层原因**（控制层 `bye.reason` 用；`runtime/host_stop.h` 那一族）。
    //   **纯宿主状态**：⛔ 不进 guest 内存、不改任何 guest 可见地址 / ABI / 偏移。
    //   唯一生产者 = 关窗观察点（`noteHostStopIfRequested`，定义在 `host_window.cpp`），
    //   它只装 `PresentSink::controlStopReason()`（如 `"window-closed"`），**不装**普通关窗的
    //   文本 —— 普通关窗靠 `stop_why == kPresenterWindowClosedWhy` 的指针同一性识别。
    //   `AotHost::run` 每轮清空（原 `Machine::run` 的同一处置已随批次 4 删除）；
    //   收口把它拷进 `AotRunResult::host_stop_reason`。
    //   ⚠ `AudioEngine` 的 feeder 副本（`audio_cpu_ = *cpu_`）会把它一起拷走，但 feeder 上的写入
    //     被 `HostServices::ownsCpu` 拒掉（`noteHostStopIfRequested` 第一行）。
    const char* host_stop_reason = nullptr;

    // ★ 诊断面（**纯宿主状态**）：这份 `X86` 是不是 `AudioEngine` 的 feeder **私有副本**
    //   （`audio.cpp` 的 `setupFeederContext` 在 `audio_cpu_ = *cpu_` 之后置 true；
    //   ⛔ 主 CPU 永远 false ⇒ 同一个宿主的另一个视图不会被误认成 feeder）。
    //   唯一用途 = `dumpRecentInsns` 的"feeder 不维护 ring ⇒ 下面是启动时快照"提示行：
    //   feeder 的块执行路径刻意不调 `noteInsn`（Ogg 解码热路径，见 `aot/aot_feeder.cpp`），
    //   所以它那份 ring 是启动时从主 CPU 拷来的，不能当 feeder 现场读。
    //   ⛔ 不是 guest 状态、不进 guest 内存、不改任何执行语义；也⛔ 不用它替代
    //   `AudioEngine::onFeederThread()`（后者的消费者是 message_box / user32_menu 的"我是不是
    //   在 feeder 线程上"，答的是**当前线程**，与"这份 CPU 是谁的副本"是两件事）。
    bool audio_feeder = false;

    // ---- `rep movs*` / `rep stos*` 的宿主快路径（REQ-01M75XK0XRTSWCZ4G8A5W2GW8）----
    // ★ 纯宿主状态：⛔ 不进 guest 内存、不改 `Insn`、不改 guest 可见地址或寄存器语义。
    //   2026-12-10：**恒开** —— 原 `bool rep_bulk` 测试开关已删（两臂差分夹具随 `Machine` 退役；
    //   产品从不置 false ⇒ 删掉与今天逐位相同，只少一次 bool load + 分支）。
    //   诊断计数（只增；没有消费者时也不会影响行为）。
    //   `rep_bulk_hits`     = 真的走了快路径的 `rep` 条数
    //   `rep_bulk_declines` = 本来够格、被闸门拦下而退回逐元素臂的 `rep` 条数
    // ★ 两者都按**整条 rep** 计（不是按元素），且 `ECX == 0` / 非 movs·stos 的形态两者都不计。
    std::uint64_t rep_bulk_hits = 0;
    std::uint64_t rep_bulk_declines = 0;

    // ---- 命名寄存器便捷访问 ----
    std::uint32_t& eax() { return r[kEax]; }
    std::uint32_t& ecx() { return r[kEcx]; }
    std::uint32_t& edx() { return r[kEdx]; }
    std::uint32_t& ebx() { return r[kEbx]; }
    std::uint32_t& esp() { return r[kEsp]; }
    std::uint32_t& ebp() { return r[kEbp]; }
    std::uint32_t& esi() { return r[kEsi]; }
    std::uint32_t& edi() { return r[kEdi]; }
    std::uint32_t eax() const { return r[kEax]; }
    std::uint32_t ecx() const { return r[kEcx]; }
    std::uint32_t edx() const { return r[kEdx]; }
    std::uint32_t ebx() const { return r[kEbx]; }
    std::uint32_t esp() const { return r[kEsp]; }
    std::uint32_t ebp() const { return r[kEbp]; }
    std::uint32_t esi() const { return r[kEsi]; }
    std::uint32_t edi() const { return r[kEdi]; }

    // ---- 标志位 ----
    bool flag(std::uint32_t f) const { return (eflags & f) != 0; }
    void set(std::uint32_t f, bool on) { if (on) eflags |= f; else eflags &= ~f; }
    bool cf() const { return flag(FLAG_CF); }
    bool pf() const { return flag(FLAG_PF); }
    bool af() const { return flag(FLAG_AF); }
    bool zf() const { return flag(FLAG_ZF); }
    bool sf() const { return flag(FLAG_SF); }
    bool df() const { return flag(FLAG_DF); }
    bool of() const { return flag(FLAG_OF); }
    void setCf(bool v) { set(FLAG_CF, v); }
    void setPf(bool v) { set(FLAG_PF, v); }
    void setAf(bool v) { set(FLAG_AF, v); }
    void setZf(bool v) { set(FLAG_ZF, v); }
    void setSf(bool v) { set(FLAG_SF, v); }
    void setDf(bool v) { set(FLAG_DF, v); }
    void setOf(bool v) { set(FLAG_OF, v); }

    // ---- 寄存器读写（8 位高半 / 16 位合并规则统一在这里）----
    std::uint32_t readReg(Reg reg) const;
    void writeReg(Reg reg, std::uint32_t value);

    // ---- 有效地址（含 guest 内存的 `fs:` / `gs:` 前缀走 fs_base / gs_base）----
    // ★ 2026-12-10：`readMem/writeMem/readOp/writeOp/readOpS32/readMemS32/push32/pop32/
    //   pushFlags/popFlags/arg` 已删（它们只服务解释器语义层；产品走 `cpu.mem->rd*/wr*` 与
    //   `exec_fpu.cpp` 自己的 `eaOf` 调用）。⛔ 不要再往 `X86` 上加"操作数 / 栈"原语：
    //   那会让 core 重新长出一份执行语义。
    std::uint32_t eaOf(const MemOperand& m) const;

    // ---- I6：宿主 call 深度守卫（**纯宿主诊断**；AOT 的 `AotHost::run` 安装，
    //      解释器那条"恒不安装"的口径已随 `Machine` 在批次 4 删除）----
    //   ★ 为什么是 `X86` 的字段：探针在 `lift_tick` 里，而生成物把 `lift_tick` 声明成
    //     `argmemonly`（只许读写 `%cpu` 指向的内存）⇒ 状态不能是全局 / TLS。详见 `runtime/host_depth.h`。
    //   ★ 按 CPU 实例隔离 ⇒ 天然按线程隔离：`AudioEngine` 的 `audio_cpu_` 是另一份副本，
    //     它的 `low == 0`（`AotHost::run` 在 `audio_.begin()` 之后才安装守卫，且每轮开头先清零）。
    //   ⛔ 不进 guest 内存、不改任何执行语义（未安装时 `low == 0` ⇒ 逐 tick 的 `frame < low` 恒假）。
    HostCallDepth host_call_depth;

    // ★ C2 原子硬闸的**诊断面**（winmm 设计 v2 §1.7；P3 的 C-3）。
    //   唯一生产者 = `src/runtime/guest_atomic.h` 的 `guestAtomicGate`（只在"非主线程 / 非音频
    //   feeder 的上下文执行了未建模的原子 RMW"这一条路径上写）。`stop_why` 保持静态字面量，
    //   详细文本（EA / kind / API）放这里，供 P4 的宿主在 join 之后读。
    //   ★ 加在**结构体末尾**：⛔ 不动前 40 B / `shim` / x87 / `fs_base` 等被钉住的偏移
    //     （`lift_abi.cpp` 的 `static_assert` 只管 `shim` 之前；本字段在最后）。
    std::uint32_t atomic_stop_ea = 0;
    const char* atomic_stop_api = nullptr;

    // ★ 2026-12-10：`const BlockCacheHooks* cache_hooks`（结构体末尾）已随块缓存一起删除。
};

// 这台 cpu 的**宿主服务**（`AotHost` 的装配；见 x86.h 的 `X86::host`）。
//   ★ `hostOf` 只回答"shim 要的状态在哪"（接口面）。解释器的 `machineOf()` 随 `Machine` 退役
//     （2026-12-10 P0 产品面清理删掉 `X86::machine`）⇒ 这里**不再**有第二个归属问题。
//   ★ **归属**判据不是 `host != nullptr`，而是 `host != nullptr && host->ownsCpu(cpu)`
//     （`HostServices::ownsCpu`）：`host` 会被 `X86` 的整份拷贝带走（`audio.cpp` 的 feeder 副本
//     `audio_cpu_ = *cpu_`）⇒ 光看非空认不出"这是别人那一份副本"。碰 `SurfaceArena` / `GpuRaster`
//     这类无锁共享状态的地方必须用它（见 `host_services.h` 的说明）。
//   ★ 没有 `activeMachine()` 式的兜底：`AotHost::init()` 是**唯一**的装配点，
//     没装配就是 nullptr ⇒ 调用点必须显式处理（降级或响亮停，见各调用点）。
inline HostServices* hostOf(const X86& cpu) { return cpu.host; }

// 这台 cpu 的**进程级标量视图**（winmm 设计 v2 §1.2 #3 / §2.8 #3）：
//   · 装配后的宿主（`AotHost`）在 `init()` 里设 `cpu.proc = &proc_`
//     ⇒ 主线程与第二 guest 上下文（`winmm_cpu_ = *cpu_`，P3）共享**同一份** `ProcessState`；
//   · 没有 `proc` 的旧夹具回落到 `ShimState` 的旧字段（`va_cursor` / `va_limit` /
//     `next_pseudo_thread_id`），语义逐位不变。
// ★ 为什么是**视图**而不是 `ProcessState&`：让任一侧继承另一侧都会使 `X86` 变成
//   **非 standard-layout** ⇒ `lift_abi.cpp` 的 `offsetof(X86, fpu / fs_base / xmm / mxcsr / seg)`
//   契约断言在 `-Winvalid-offsetof` 下构建红（布局是生成代码契约，见 `x87_layout.h`）。
//   视图只有两个指针、⛔ 不复制存储 ⇒ 不会出现"两份 va_cursor 各自 bump"。
// ⛔ 不要新增第二份 `va_cursor` / 发号器：两处各自 bump = 静默重叠地址 / id 撞号。
class ProcessStateView {
public:
    explicit ProcessStateView(X86& cpu) : proc_(cpu.proc), shim_(&cpu.shim) {}

    std::uint32_t& va_cursor() { return proc_ != nullptr ? proc_->va_cursor : shim_->va_cursor; }
    std::uint32_t& va_limit() { return proc_ != nullptr ? proc_->va_limit : shim_->va_limit; }
    // TLS 位图地址：装配后由 `ProcessState::tls_bitmap_ea` 给出；0 = 未装配（旧夹具）
    // ⇒ 调用点（`kernel32_error_tls.cpp`）回退到 `array_ea + kTlsBookOff`。
    std::uint32_t tls_bitmap_ea() const { return proc_ != nullptr ? proc_->tls_bitmap_ea : 0u; }
    // 唯一发号器：装配后用 `ProcessState`；旧夹具从 `ShimState::next_pseudo_thread_id` 发号
    // （起点 / 步进相同 ⇒ trace 逐位不变）。
    std::uint32_t allocGuestThreadId() {
        if (proc_ != nullptr) return proc_->allocGuestThreadId();
        const std::uint32_t id = shim_->next_pseudo_thread_id;
        shim_->next_pseudo_thread_id += 4u;
        return id;
    }

private:
    ProcessState* proc_ = nullptr;
    ShimState* shim_ = nullptr;
};

inline ProcessStateView processOf(X86& cpu) { return ProcessStateView(cpu); }

// 这台 cpu 的 **SEH 状态机**（winmm 设计 v2 §1.2 #6 / §2.5 / §2.8 #2）：
//   `cpu.seh` 优先（第二上下文自己的那一台，P3 接线），否则回落 `hostOf(cpu)->seh()`
//   —— **与改动前 `host->seh()` 逐字等价**（今天所有调用点都没有第二台 `Seh`）。
// ★ 调用点必须先处理 `hostOf(cpu) == nullptr`（那是"装配没做"的响亮错；见
//   `kernel32_bootstrap.cpp` 的 RaiseException / RtlUnwind）。本函数在**两者都没有**时
//   直接宿主 abort —— 那是编程错误，不是可降级的运行状态（且它不在任何正常路径上）。
inline Seh& sehOf(X86& cpu) {
    if (cpu.seh != nullptr) return *cpu.seh;
    HostServices* host = hostOf(cpu);
    if (host == nullptr) {
        std::fprintf(stderr,
                     "[seh] sehOf：这台 cpu 既没有 X86::seh 也没有宿主服务（装配错误）\n");
        std::abort();
    }
    return host->seh();
}

}  // namespace lift
