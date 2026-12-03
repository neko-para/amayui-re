// emulator-lift · guest CPU 状态 + 寄存器 / 操作数 / 栈 helper + 块缓存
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

#include "runtime/clock.h"
#include "runtime/decode.h"
#include "runtime/handles.h"
#include "runtime/heap.h"
#include "runtime/host_depth.h"  // I6：宿主 call 深度守卫的状态（`X86::host_call_depth`）
#include "runtime/host_services.h"  // `sehOf(cpu)` 要从 `HostServices::seh()` 回落（P2 接缝）
#include "runtime/insn.h"
#include "runtime/memory.h"
#include "runtime/process_state.h"  // 进程级标量（第二 guest 上下文共享；P2 接缝）
#include "runtime/regs.h"
#include "runtime/shims.h"

namespace lift {

struct X86;
struct PeImage;
class Machine;
class HostServices;
class BlockCache;
class LstIndex;
class Vfs;
class ComRegistry;
class GuestCallStack;
class WindowManager;
class FontEngine;
class AudioEngine;
class CriticalSectionTable;
class NativeOverrideTable;
class NativeBlockTable;
struct NativeOverride;
// ★ P2 接缝（winmm 设计 v2 §2.8 #1）：第二 guest 上下文的每线程 SEH 状态机与定时器服务。
//   这里只前置声明 —— `x86.h` 不拖 `seh.h` / `winmm_timers.h` 的整条 include 链。
class Seh;
class WinmmTimerService;

// ★ SMC 钩子：`X86::writeMem` 在类定义之前，不能直接调 `BlockCache::noteWrite`（不完整类型）。
//   `cache == nullptr` 时（测试里没装缓存）是 no-op。
void noteGuestWrite(BlockCache* cache, std::uint32_t ea, std::size_t n);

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

// guest 回调的续延状态（目前只有 `EnumSystemLocalesA` 用；一台 Machine 一份 ⇒ 放进 ShimState）
//
// ★ 机制（为什么需要它）：shim 是"被 dispatcher 调用的宿主函数"，它**不能**在栈里直接调 guest
//   代码。所以把控制权交回去：
//     ① shim 把 guest 栈铺成回调帧（`[esp]` = 续延桩地址，`[esp+4..]` = 参数），把 `cpu.eip`
//        指向 guest 回调，并置 `ShimCall::take_control` ⇒ `invoke()` 不再改写 esp/eip；
//     ② 回调 `ret` 落到**续延桩**（一条**注册表发过号的真桩 EA** —— 两条臂都认它：
//        解释器用 `BlockCache::installShim` 装块，AOT 用桩页内的 `byStubEa`），它的 shim 读这份状态，
//        决定"下一个回调"还是"恢复原始 esp/eip 返回调用点"。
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
    //   （形状 = 桩页基 + 槽号*4）。⛔ 不是字面量：解释器与 AOT **都**只认这种真桩 EA
    //   （AOT 的识别集合 = 派发表 ∪ 桩页内 `byStubEa`）。由发起方在 `startGuestCallback` 之前填。
    //   ★ 加这个字段不动任何被钉住的偏移：`lift_abi.cpp` 的 18 条 static_assert 只钉 `shim`
    //     **之前**的字段（r / eip / eflags / fpu / xmm / mxcsr / seg / fs_base / gs_base）。
    std::uint32_t cont_ea = 0;
    std::vector<std::uint32_t> args; // 每次回调的第 0 个参数（指向 scratch 里的一个串）
    std::size_t next = 0;            // 下一个要传的参数下标
    const char* api = nullptr;       // 诊断用（"EnumSystemLocalesA"）
};

// ★ winmm 多媒体定时器的**协作式**实现（**只服务 `Machine` 旧夹具**；AOT 产品臂已改 `WinmmTimerService` + 第二 `X86`）
//
// 机制：`timeSetEvent` 只把定时器登记进 `ShimState::timers`（到期时刻用**墙钟**算）。
// dispatcher 在**块边界**检查"有没有到期的"；到期就把 guest 栈铺成回调帧、把 eip 指向回调：
//     [esp]     = kTimerCallbackReturnEa（回调的返回地址）
//     [esp+4..] = uID / uMsg(0) / dwUser / dw1(0) / dw2(0)     ← 文档的 TimeProc 五个参数
// 回调 `ret 20` 回到 `kTimerCallbackReturnEa` ⇒ dispatcher 认出它、恢复被打断的 esp/eip，
// 周期定时器重新排队。
// ★ 这条路径的差别：回调在块边界触发、不抢占 basic block；⛔ AOT 产品臂不再走它（`timeSetEvent`
//   在 AOT 上路由到 `WinmmTimerService`，回调在专用宿主线程 + 第二 `X86` 上执行）。
constexpr std::uint32_t kTimerCallbackReturnEa = 0x7FFEF004u;

struct GuestTimer {
    std::uint32_t id = 0;
    std::uint64_t due_100ns = 0;     // 墙钟的到期时刻
    std::uint32_t period_ms = 0;     // 0 = 一次性
    std::uint32_t callback = 0;      // guest TimeProc
    std::uint32_t user = 0;          // dwUser
    std::uint32_t resolution = 0;
    bool oneshot = true;
};

// 定时器回调**打断**的那份通用寄存器组。
// ★ 为什么必须整份存：`Machine` 夹具仍是单线程协作式（在块边界插入），只保住 EIP/ESP；
//   AOT 产品的回调在自己的 `X86` 里，不需要保存被打断线程的现场。
//   不足以让插入点继续正确执行 —— 回调（MSVC stdcall：只保 ebx/esi/edi/ebp，eax/ecx/edx 随便改）
//   会把插入点仍然活着的值改坏。实测形态：native override 刚把 `this` 写进 ECX 就交出控制权，
//   定时器回调把它改掉 ⇒ `sub_48AC40` 拿到错的 this。
// ⛔ 这不是时钟语义（到期判定仍是 `Clock` 那一份墙钟），只是上下文保存。
struct TimerSavedRegs {
    std::uint32_t eax = 0;
    std::uint32_t ebx = 0;
    std::uint32_t ecx = 0;
    std::uint32_t edx = 0;
    std::uint32_t esi = 0;
    std::uint32_t edi = 0;
    std::uint32_t ebp = 0;
    std::uint32_t eflags = 0;
};

// shim 需要跨调用保存的**进程级**状态（⛔ 不要用 C++ 静态变量：一台机器一份）。
// ★ 进程级标量（`va_cursor` / `va_limit` / 发号 / TLS 位图）在 P2 收归 `ProcessState`（见
//   `runtime/process_state.h`）：装配后的宿主（`Machine` / `AotHost`）另有一份并经 `X86::proc`
//   共享。**没有 proc 的旧夹具**仍用本结构里的三个旧字段 —— `processOf(cpu)` 的视图会把
//   "有 proc / 没有 proc"统一成同一组读写入口（⛔ 不复制存储、⛔ 不删这些字段）。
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
    // ★ 2026-11-04 改口径：AGERC.DLL 是**真实装载的 guest 模块**（见 `Machine::loadAgercModule`）。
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
    // ★ winmm 定时器（协作式；见上面的 GuestTimer / kTimerCallbackReturnEa）
    std::vector<GuestTimer> timers;
    std::uint32_t next_timer_id = 1;
    bool timer_firing = false;                     // 正在跑某个定时器回调（不嵌套触发）
    std::uint32_t timer_resume_ea = 0;             // 被打断的 eip
    std::uint32_t timer_saved_esp = 0;             // 被打断的 esp
    std::uint32_t timer_firing_id = 0;
    TimerSavedRegs timer_saved_regs;               // 被打断的通用寄存器（见 TimerSavedRegs）
};

// ★ 停机**种类**（纯宿主状态，`X86` 上的一份提示）：`shim` 置 `running=false` 时顺手写下
//   "这不是正常结局"，`Machine::run` 在 shim 返回后据此把 `RunResult::reason` 归到
//   `StopReason::ResourceExhausted` / `StopReason::Trap`。
//   ★ 为什么必须有它：`machine.cpp` 的汇入点只能看 `def->fn != nullptr`（`had_impl`），
//     而 `ExitProcess` 与 `d3dxResourceStop` / `comUnsupported` 的 `had_impl` **都是真** ——
//     没有这份提示就只能一律落 `Stopped`（ok ⇒ exit 0，正是本单要消掉的缝）。
//   ★ 生命周期：`Machine::run` 每轮开头重置成 `None`（同一台 Machine 可以跑多轮，tests 的
//     `runAsmRaw` 就是）；**只有** shim 的停机点写它，⛔ 不进 guest 内存、不影响 guest 布局 / API。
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

    // ---- 服务（由 Machine 装配；shim 直接从这里取）----
    GuestMemory* mem = nullptr;
    GuestHeap* heap = nullptr;
    HandleTable* handles = nullptr;
    Clock* clock = nullptr;
    ShimRegistry* shims = nullptr;
    Vfs* vfs = nullptr;
    BlockCache* cache = nullptr;
    LstIndex* lst = nullptr;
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
    // ★ 方案 C：feeder 的私有 dispatcher 也要跑 `--native-overrides`（_memcpy/_memset 在
    //   Ogg 解码里是热路径）；指向 Machine 的只读表，AudioEngine 在启动线程时**拷贝**一份。
    const NativeOverrideTable* native_overrides = nullptr;
    // ★ 段级 override 的**快照来源**（= `Machine::block_overrides_`；`Machine::wire()` 装配）。
    //   ★ 只作快照来源：`AudioEngine::setupFeederContext()` 按 `feeder_ok` 过滤后**拷进私有表**
    //     （`audio.h` 的 `audio_block_overrides_`），feeder 的 dispatch 只查私有副本。
    //   ⛔ **不许**在 dispatcher 里解引用它跑段级项：`NativeBlockOverride` 的
    //     `hits / declines / fallbacks / disabled` 全是非原子裸字段 ⇒ 两条执行流共享 = 数据竞争；
    //     更糟的是 feeder 的一次 `Declined` 会把 `disabled = true`，**永久停用主线程**那一项
    //     （反之亦然）。见 `audio.cpp` 的 `runFeederGuest` 与 `.tmp/audio-token/feeder-seg-analysis.md` §1.1。
    const NativeBlockTable* native_blocks = nullptr;
    // ★ 宿主诊断（**不进 guest 状态**）：`NativeOverrideTable::invoke()` 在调 native 实现期间指向
    //   "正在执行的那一项"，返回后复位 nullptr。为什么需要这条通道：`NativeFn` 的签名是
    //   `(cpu, mem, result)`，条件式 override（例如 `sub_4BBAB0` 的 stateless 查询短路）没有别的位置
    //   能把自己的 `fast_hits` / `declines[]` 记到**自己那一项**上（`hits` / `fallbacks` 仍由 invoke 记）。
    //   ⛔ 只许写诊断计数，不许借它改语义；也⛔ 不要把它写进 guest 内存。
    NativeOverride* current_override = nullptr;
    // ★ 宿主侧归属：这台 cpu 属于哪台 Machine（`Machine::wire()` 装配时设置，`machineOf()` 读）。
    //   为什么不能只靠 `activeMachine()`：那是"**最后 init 的那台**"的进程级全局，会被别的 Machine
    //   合法改写（连 `~Machine` 也会把它清成 nullptr）⇒ 销毁路径拿它当"该不该回收"的判据时，
    //   判据一失败资源就**永久**失去回收入口（REQ-01M6X4MSCMMFEXYXCSK6V61QR2）。
    //   ★ 纯宿主指针：不进 guest 内存、不改 guest 布局 / 地址 / arena 容量 / COM ABI。
    //   ★ X86 的副本（`AudioEngine` 的 `audio_cpu_ = *cpu_`）继承它 —— 副本是**同一台 Machine**
    //     的另一个 X86 视图，回收仍然落到同一个 SurfaceArena（容器只在持令牌的 shim 里访问，
    //     见 runtime/guest_token.h 的不变式）。
    Machine* machine = nullptr;

    // ★ 宿主服务（`runtime/host_services.h`）：shim 侧要的那几份状态对象（surfaces / presenter /
    //   gpuRaster / seh / decoder / close-confirm）从**这里**取，⛔ 不从 `Machine` 取 ——
    //   AOT 臂不构造 `Machine`，但它必须能跑**同一批** shim（父级裁决 D4）。
    //   · 解释器：`Machine::wire()` 把它自己接上（`Machine : public HostServices`）；
    //   · AOT：`AotHost::init()` 自己那份（T0 还没有这些对象 ⇒ 保持 nullptr）。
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
    // ★ 2026-11-14（阶段 B 复审判 P2-1）：24 → 64。原因不是"诊断想多看几条"，而是
    //   `tests/lift_ir_shim.cpp` 现在**真的**从这个缓冲拼解释器臂的控制流序列（28 条）：
    //   24 时前 4 条（含函数入口自己）已经滚出窗口，"三个目标 EA 都在窗口里"只是**载荷长度**
    //   的巧合，不是机制。64 让 28 条完整可见；测试另断言 `last_count == insns`（截断即红）。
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
    // ★ 停机种类提示（见上面的 `HostStopKind`）：只由 shim 的停机点写，`Machine::run` 每轮重置；
    //   纯宿主状态，⛔ 不进 guest 内存 / 不改 guest 可见地址。
    HostStopKind stop_kind = HostStopKind::None;

    // ★ 宿主 stop 的**控制层原因**（控制层 `bye.reason` 用；`runtime/host_stop.h` 那一族）。
    //   **纯宿主状态**：⛔ 不进 guest 内存、不改任何 guest 可见地址 / ABI / 偏移。
    //   唯一生产者 = 关窗观察点（`noteHostStopIfRequested`，定义在 `host_window.cpp`），
    //   它只装 `PresentSink::controlStopReason()`（如 `"window-closed"`），**不装**普通关窗的
    //   文本 —— 普通关窗靠 `stop_why == kPresenterWindowClosedWhy` 的指针同一性识别。
    //   `AotHost::run` / `Machine::run` 每轮清空；收口把它拷进 `AotRunResult::host_stop_reason`。
    //   ⚠ `AudioEngine` 的 feeder 副本（`audio_cpu_ = *cpu_`）会把它一起拷走，但 feeder 上的写入
    //     被 `HostServices::ownsCpu` 拒掉（`noteHostStopIfRequested` 第一行）。
    const char* host_stop_reason = nullptr;

    // ★ 诊断面（**纯宿主状态**）：这份 `X86` 是不是 `AudioEngine` 的 feeder **私有副本**
    //   （`audio.cpp` 的 `setupFeederContext` 在 `audio_cpu_ = *cpu_` 之后置 true；
    //   ⛔ 主 CPU 永远 false ⇒ 同一台 Machine 的另一个视图不会被误认成 feeder）。
    //   唯一用途 = `dumpRecentInsns` 的"feeder 不维护 ring ⇒ 下面是启动时快照"提示行：
    //   feeder 的块执行路径刻意不调 `noteInsn`（Ogg 解码热路径，见 `audio.cpp` 的 `runFeederGuest`），
    //   所以它那份 ring 是启动时从主 CPU 拷来的，不能当 feeder 现场读。
    //   ⛔ 不是 guest 状态、不进 guest 内存、不改任何执行语义；也⛔ 不用它替代
    //   `AudioEngine::onFeederThread()`（后者的消费者是 message_box / user32_menu 的"我是不是
    //   在 feeder 线程上"，答的是**当前线程**，与"这份 CPU 是谁的副本"是两件事）。
    bool audio_feeder = false;

    // ---- `rep movs*` / `rep stos*` 的宿主快路径（REQ-01M75XK0XRTSWCZ4G8A5W2GW8）----
    // ★ 纯宿主状态：⛔ 不进 guest 内存、不改 `Insn`、不改 guest 可见地址或寄存器语义。
    //   `rep_bulk = false` ⇒ 走**逐元素臂**（就是加这份快路径之前的实现）⇒ 差分夹具的 oracle
    //   不需要第二份语义。⛔ 不要改成环境变量：`static const bool` 在一个进程里翻不过来，
    //   两臂就得分两个进程，pure 夹具也没法逐用例切（`.tmp/audio-perf/rep.md` §6.1 的裁决）。
    bool rep_bulk = true;
    // 诊断计数（只增；没有消费者时也不会影响行为）。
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

    // ---- 操作数读写（含 guest 内存；`fs:` / `gs:` 前缀走 fs_base / gs_base）----
    std::uint32_t eaOf(const MemOperand& m) const;
    std::uint32_t readMem(const MemOperand& m) const;
    void writeMem(const MemOperand& m, std::uint32_t value);
    std::uint32_t readOp(const Operand& op) const;
    void writeOp(const Operand& op, std::uint32_t value);

    // 有符号读到 64 位（imul / idiv / movsx 用）
    std::int32_t readOpS32(const Operand& op) const;
    std::int32_t readMemS32(const MemOperand& m) const;

    // ---- 栈 ----
    void push32(std::uint32_t v);
    std::uint32_t pop32();
    void pushFlags();
    void popFlags();
    // 第 i 个栈参数（返回地址在 `[esp]`）
    std::uint32_t arg(int i) const { return mem->rd32(esp() + 4 + 4u * static_cast<std::uint32_t>(i)); }

    // ---- I6：宿主 call 深度守卫（**纯宿主诊断**；AOT 的 `AotHost::run` 安装，解释器恒不安装）----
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

    // inline 缓存命中 / 未命中统计（bench 用）
};

// ---- 块缓存（懒解码；`table[EA]` 的实体）----
class BlockCache {
public:
    BlockCache(Decoder* dec, GuestMemory* mem) : dec_(dec), mem_(mem) {}

    // 取块；没有就解码并缓存。失败 ⇒ nullptr（`lastError()` 说明原因）
    Block* get(std::uint32_t ea);
    // 安装一个 shim 块（S5：导入的唯一 guest 地址）
    Block* installShim(std::uint32_t ea, std::uint32_t shim_id);
    // 是否已缓存
    Block* peek(std::uint32_t ea) const;
    // profile 用：guest 指令块（不含 shim 块；块实体生命周期 = 缓存，SMC 清空后失效）
    const std::unordered_map<std::uint32_t, std::unique_ptr<Block>>& guestBlocks() const { return blocks_; }

    std::size_t blockCount() const { return blocks_.size() + shim_blocks_.size(); }
    std::size_t insnCount() const { return insn_count_; }
    std::size_t hits() const { return hits_; }
    std::size_t misses() const { return misses_; }
    const char* lastError() const { return last_error_; }
    std::uint32_t lastErrorEa() const { return last_error_ea_; }
    void clear();
    // ★ SMC（自修改代码）：guest 写到"已解码过的代码页"时清空**guest 指令块**，下一次从新字节重新解码。
    //   `X86::writeMem` 每写一次调一次；实现是**一次位图查询**（最多 0x100000 位 = 128 KiB），
    //   堆 / 栈的写会落在"未标记"分支 ⇒ 不影响热路径的量级。
    //   ⛔ shim 块不参与失效（它不在 `blocks_` 里，是导入的唯一地址、不是解出来的代码）。
    void noteWrite(std::uint32_t ea, std::size_t n);

private:
    void markCodePage(std::uint32_t page);
    bool codePageMarked(std::uint32_t page) const;
    void dropBlocks();

    Decoder* dec_ = nullptr;
    GuestMemory* mem_ = nullptr;
    // ★ 两类块**分开两张表**（2026-11-04 修 P0）：`blocks_` = 从 guest 字节解出来的指令块，
    //   可以被 SMC 整张丢掉；`shim_blocks_` = `installShim` 声明的 shim 块，与"哪一页被写过"无关。
    //   放进同一张表就必须在失效时逐条挑出来（O(n)），而且一漏就静默丢 shim（decode-error 误归因）。
    std::unordered_map<std::uint32_t, std::unique_ptr<Block>> blocks_;
    std::unordered_map<std::uint32_t, std::unique_ptr<Block>> shim_blocks_;
    bool stale_ = false;  // 有代码页被写过 ⇒ 下一个 get 先清 guest 块（不能当场清：当前块还在执行）
    std::vector<std::uint64_t> code_page_bits_;  // 已解码块覆盖的 guest 页（4 KiB 粒度）
    std::size_t insn_count_ = 0;
    std::size_t hits_ = 0;
    std::size_t misses_ = 0;
    char last_error_[192] = {};
    std::uint32_t last_error_ea_ = 0;
};

// 这台 cpu 的**宿主服务**（`Machine` 或 AOT 宿主的装配；见 x86.h 的 `X86::host`）。
//   ★ 与 `machineOf()` 的分工：`machineOf` 回答"谁装配了这台 cpu"（要 `Machine` 具体类型）；
//     `hostOf` 只回答"shim 要的状态在哪"（接口，AOT 也有）。
//   ★ **归属**判据不是 `host != nullptr`，而是 `host != nullptr && host->ownsCpu(cpu)`
//     （`HostServices::ownsCpu`）：`host` 会被 `X86` 的整份拷贝带走（`audio.cpp` 的 feeder 副本
//     `audio_cpu_ = *cpu_`）⇒ 光看非空认不出"这是别人那一份副本"。碰 `SurfaceArena` / `GpuRaster`
//     这类无锁共享状态的地方必须用它（见 `host_services.h` 的说明）。
//   ★ 没有 `activeMachine()` 式的兜底：`Machine::wire()` / `AotHost::init()` 是**唯一**的装配点，
//     没装配就是 nullptr ⇒ 调用点必须显式处理（降级或响亮停，见各调用点）。
inline HostServices* hostOf(const X86& cpu) { return cpu.host; }

// 这台 cpu 的**进程级标量视图**（winmm 设计 v2 §1.2 #3 / §2.8 #3）：
//   · 装配后的宿主（`Machine` / `AotHost`）在 `wire()` / `init()` 里设 `cpu.proc = &proc_`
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
