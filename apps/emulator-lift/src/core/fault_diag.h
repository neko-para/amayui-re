// emulator-lift · guest fault 的**追加现场**：host 异常上下文 / 脚本位置 / local-ptr 池
//
// ★ 为什么需要它（`crash-forensics` 的下一步取证）：
//   `fault_state.cpp` 打的是 **guest** 现场（eip / block / 8 GPR / 栈），缺三样只有运行期才拿得到的东西：
//   ① 宿主异常上下文（`EXCEPTION_POINTERS::ContextRecord` 的 Rip/Rsp/…，用来把"lifted 代码解引用"
//      与"宿主 helper 解引用 guest 指针"分开）；
//   ② 脚本现场（`Engine` 单例 → `cur` → 帧记录 → PC / 脚本 id / 名字 / `pos`）；
//   ③ local-ptr 池（case 12 双解引用里 `pool[idx]` 的那一格）。
//   本模块把三者打**在现有报告之后**（只追加行，⛔ 不改任何既有行）。
//
// ★ 三条硬口径（⛔ 改之前先读 `fault_state.h` 与 `memory.h` 的 `FaultHook` 注释）：
//   ① **缺省零稳态成本**：所有新代码只在 fault 路径上执行（平台 handler 写一个 thread_local POD、
//      钩子里读一次 guest）；执行循环 / 每帧 / 每派发一行都不加。
//   ② **fault 上下文零分配**：只 `fprintf` + 读**已提交**页；⛔ 不构造 `std::string` / `new` / 容器。
//      ⇒ 名字走 `readScriptNameAscii`（ASCII 直拷），⛔ 不走会分配的控制层 `resolveName`。
//   ③ **⛔ 不许在 fault 处理器里二次 fault**：本文件每一次 guest 读都先 `mem.committed()`，
//      再 `rd32`（见 `readU32`）。读失败一律如实记 `why` 并继续，⛔ 不硬解引用。
//
// ★ 纯函数边界：`printFaultDiag(const FaultDiag&, FILE*)` 只格式化**已经采到的值**，
//   不读 guest / 不依赖线程状态 ⇒ 纯 CTest 用合成数据直接驱动（`tests/fault_diag.cpp`）。
//
// ★ `<待核>`：帧记录里 fault 诊断用到的那几格偏移（`+0x14` / `+0x2C` / `+0x60`）与
//   "池格 = 基址 + 4*idx" 的步长来自 `crash-forensics/report.md`（`.lst` + IR 推断），
//   还没有过一次实测校验。**下次触发时用实测值校验**（输出里的 `base` / `count` / `scanned`
//   与 `LIFT_FAULT_DUMP` 的同一段应逐位吻合）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace lift {

class GuestMemory;
struct X86;

// =====================================================================================
// 宿主异常上下文（Windows VEH 的 `ContextRecord`；POSIX 信号上下文**未接入**）
// =====================================================================================
// ★ 命名保持 `rip/rsp/rax/...`（Windows x64 CONTEXT 的字段名）：这是**宿主**寄存器。
//   AOT 臂的 lifted 代码可能把它们当 guest 活寄存器用（`%st` / 参数寄存器），也可能已被宿主
//   运行期复用 ⇒ 输出里**必须**带那句标注，⛔ 不许把它当"guest 寄存器快照"读。
struct HostFaultRegs {
    bool available = false;
    const char* why = "本路径没有平台寄存器快照（safe-mode / 直接调用 guestFault）";
    std::uint64_t rip = 0;
    std::uint64_t rsp = 0;
    std::uint64_t rax = 0;
    std::uint64_t rbx = 0;
    std::uint64_t rcx = 0;
    std::uint64_t rdx = 0;
    std::uint64_t rsi = 0;
    std::uint64_t rdi = 0;
    std::uint64_t rbp = 0;
};

// 一次 fault 的"种子"：平台 handler 在 `guestFault()` **之前**写（线程级）。
//   · `host`     = 平台 handler 拿到的寄存器快照（拿不到 ⇒ `available=false` + `why`）；
//   · `fault_ea` = `fault ea` 行的同一个换算结果（`printFaultEa` 里登记；safe-mode 没有 ⇒ known=false）。
struct FaultDiagSeed {
    bool fault_ea_known = false;
    std::uint32_t fault_ea = 0;
    HostFaultRegs host;
};

// 平台 handler 调（VEH / SIGSEGV 的 guest 分支；⛔ safe-mode 不调 ⇒ 保持"不可用"）。
void noteHostFaultRegs(const HostFaultRegs& regs);
// `printFaultEa` 在换算成功时调（与 `fault ea` 行同一个 EA，⛔ 不另算一遍）。
void noteFaultDiagEa(std::uint32_t ea);
const FaultDiagSeed& currentFaultDiagSeed();

// =====================================================================================
// 脚本现场（Engine 单例 → 帧记录；读法复用 `engine_marker` 的唯一实现）
// =====================================================================================
struct FaultDiagScript {
    bool identities_available = false;  // 身份（Engine 已发布 + cur 合法 + 帧记录已装好）
    const char* why = nullptr;          // 不可用原因（`MarkerSampler` 的静态字面量）
    std::uint32_t engine = 0;           // `[0x55E1BC]`（0 = 未发布）
    std::uint32_t slot = 0;             // `cur`（当前帧槽）
    std::uint32_t script_id = 0;        // 帧记录 +0x3C（统一文件 id）
    bool name_available = false;
    char name[96] = {};                 // ASCII 脚本名（`readScriptNameAscii`；空 = 不可用）
    const char* name_why = nullptr;
    bool pos_available = false;
    std::uint32_t pos = 0;              // `kScriptHeaderLen + (pc - base)`
    std::uint32_t pos_dwords = 0;       // (pos - kScriptHeaderLen) / 4
    const char* pos_why = nullptr;
    std::uint32_t record = 0;           // `engine + 0x5D894 + 0x78*slot`（记录基址）
    bool record_available = false;      // 记录 +0x04（PC）读得到
    const char* record_why = nullptr;
    std::uint32_t pc = 0;               // 记录 +0x04（当前指令地址）
    bool pc_available = false;
    std::uint32_t opcode = 0;           // `[pc]`
    bool opcode_available = false;
    const char* opcode_why = nullptr;
    // 记录 +0x60 = 操作数个数（`2*argc+1`，`<待核>`）；只作输出。
    std::uint32_t operand_count = 0;
    bool operand_count_available = false;
};

// =====================================================================================
// local-ptr 池（帧记录 `+0x2C` = 池基址；`+0x14` = 计数；格 = 基址 + 4*idx）
// =====================================================================================
struct FaultDiagPoolEntry {
    std::uint32_t index = 0;
    std::uint32_t value = 0;
};

struct FaultDiagPool {
    static constexpr std::uint32_t kMaxRows = 40;  // 打印上限（超过 ⇒ 一行"还有 K 项"）
    bool available = false;
    const char* why = nullptr;
    std::uint32_t base = 0;
    std::uint32_t count = 0;          // 记录 +0x14 的原始值（⛔ 不是扫的格数）
    std::uint32_t stride = 4;         // <待核> 池格步长（`pool[idx] = base + 4*idx`）
    std::uint32_t scanned = 0;        // 实扫格数 = min(count + 1, 120)（+1 = 装载器 memset 的格数）
    bool clamped = false;             // count+1 超过 120 ⇒ 按 120 扫
    std::uint32_t nonzero_total = 0;  // 扫到的非零项总数（含被截断的）
    std::uint32_t uncommitted = 0;    // 未提交 / 跨 4 GiB 而跳过的格数
    std::uint32_t truncated = 0;      // 未打印出来的非零项数
    bool fault_value_found = false;   // 池里是否有 == `fault_ea` 的值（known 时才算）
    std::uint32_t shown = 0;
    FaultDiagPoolEntry rows[kMaxRows] = {};
};

// =====================================================================================
// "该解引用的槽号"的推断（case 12：`[pc+8*arg-4]` = 类型、`[pc+8*arg]` = 下标）
// =====================================================================================
// ★ 依据（crash-forensics §2.3）：`sub_41BF50` 的分派块在块尾把 `eax = pc + 8*arg` /
//   `edx = 类型标签` / `esi = 8*arg` 写回 `%st`；case 12 到 fault 点之间**没有宿主调用** ⇒
//   `cpu.r[esi]` 仍是分派时的 `8*arg`。⛔ 但这是**块内快照**：别的路径（块已被改写过 / 在 shim 里）
//   推不出唯一槽号 ⇒ 输出带 `<待核>`，并把人能复核的 `esi/edx/type/value` 一并打出来。
struct FaultDiagSlotInfer {
    bool available = false;
    const char* why = nullptr;
    std::uint32_t slot = 0;
    std::uint32_t arg = 0;    // 1-based（esi/8）
    std::uint32_t esi = 0;    // guest 快照（`cpu.r[kEsi]`）
    std::uint32_t edx = 0;    // guest 快照（类型标签的交叉核对）
    std::uint32_t type = 0;   // `[pc + 8*arg - 4]`
    std::uint32_t value = 0;  // `[pc + 8*arg]`（= 下标）
};

struct FaultDiag {
    FaultDiagSeed seed;
    FaultDiagScript script;
    FaultDiagPool pool;
    FaultDiagSlotInfer slot;
};

// 采集（fault 上下文）：读线程级 seed + guest 内存（逐次 `committed()`）。**零分配**。
FaultDiag collectFaultDiag(const GuestMemory& mem, const X86& cpu);

// 纯格式化：只读 `diag` 的字段，不读 guest / 不依赖线程状态（⛔ 同输入逐字节同输出）。
void printFaultDiag(const FaultDiag& diag, std::FILE* out);

// fault 钩子里的入口 = collect + print（`printGuestFaultSite` 末尾调用）。
void printFaultDiagAtFault(const GuestMemory& mem, const X86& cpu, std::FILE* out);

}  // namespace lift
