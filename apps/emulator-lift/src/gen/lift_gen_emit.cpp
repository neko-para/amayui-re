// emulator-lift · Shape A / T1a：guest 基本块 → LLVM IR 文本（`lift-gen` 的发射器）
//
// ★ 语义真源 = 解释器臂的 `src/runtime/exec*.cpp` + `x86.cpp`：
//   · 寄存器写回/合并（8 位高半、16 位）照 `X86::writeReg`；
//   · 有效地址照 `X86::eaOf`（disp + base + index*scale，32 位回绕）；
//   · flags 照 `exec.cpp` 的 `setLogicFlags` / `setAddFlags` / `setSubFlags` 与 `exec_integer.cpp`
//     的逐条实现（CF/PF/AF/ZF/SF/OF 的公式**逐位**一致；其它位原样保留）；
//   · `push/pop` 照原解释器的 `push32/pop32` 语义（那两个 `X86` 成员已随解释器删除，2026-12-10；
//     **不**走写通道 ⇒ **不**调 `lift_note_write`）；
//   · 唯一的数据写通道 = 原 `X86::writeMem` 的语义：`LIFT_AOT_NOTE_WRITE=ON` 时先
//     `lift_note_write(cpu, ea, n)` 再写；**缺省（Release/RelWithDebInfo）不发** —— 见
//     `GenIrTarget::note_write` 的头注。
//   ⛔ 一处都不"顺手优化"成另一套语义：与解释器逐位一致是 AOT 唯一的正确性判据。
//
// ★ 寄存器状态**留在 `%st`（LiftRegs）里**：`%st` 仍然是**唯一真源**，但**块内**用一份寄存器缓存
//   （E2 / S2：`reg_cache_` / `reg_dirty_`）保活 —— 只在**块出口**与**宿主调用之前**写回 `%st`。
//   · 语义不变：`%st` 只在"宿主可观察点"被读（宿主调用入口 / `ret` 回 trampoline / `br` 进下一个
//     IR 块 / 原子闸的停机冷块），这些点之前一律 `flushRegs()`；缓存**跨块作废**（每个 `bb_<EA>`
//     开头清空 —— 否则会用到不支配本块的值 ⇒ 非法 IR）。
//   · 宿主调用可能改写 `cpu.r[]`（= `%st` 指向的那块内存；`lift_shim` 等）⇒ 调用后缓存**整份失效**。
//     ★ P1b 起 helper 不再收 `st`、也**不再**"整块回读 `LiftRegs`" —— 它们直接改 `cpu.r[]`，
//     而 `%st` 就是同一块内存 ⇒ 缓存失效的原因不变（宿主可观察点），少掉的只是搬运本身。
//   · EFLAGS 走**同一个**缓存槽（下标 8 = `%st+32`），但**六位不再逐条整字物化**（S3）：
//     六位各有一个三态槽（`Slot::FromBase` / `Value` / `Poison`），写者只**交付**（`deliverBit`）
//     该算的位、按位**生产者**只发 mask 里的语句，唯一出口 `materialize(mask)` 把 lazy 位并进
//     base 字。哪些位要算/要物化 = **块图上的 flags 活性**（`computeFlagsLiveness`，S3-c）：
//     `need_out(B) = escape(B) ? ALL : ∪ need_in(succ)`、`need_in(B) = backScan(B, need_out)`，
//     迭代到不动点；块尾只物化 `need_out`，写者的掩码 = `live & W`（死位 = 0 语句 + `killBit`）。
//     设计真源 `.tmp/aot/s3design/plan.md` §1.4–§1.6；语义真源仍是解释器（⛔ 不是 SDM 的 undefined）。
//   · 于是仍然不需要跨块 SSA / phi，控制流直接 `br`；这也是"语义等价、但**不**逐字节等于手写 golden"
//     的原因（golden 是 SSA 形态，本生成器是内存形态）。⛔ 不改 golden 去迁就生成器。
//
// ★ 入口函数形状（父级已裁；P1a 2026-12-09 去掉 `%st` 参数）：
//   `define i32 @lift_cc_<EA>(ptr %cpu, ptr %mem, i32 %ea)`，`entry:` 里
//   `%st = getelementptr i8, ptr %cpu, i64 0`（所有 `%st` use 逐字不变）；
//   `switch i32 %ea` 表外 ⇒ `bad:` = `llvm.trap` + `unreachable`（⛔ 不返回哨兵）。
//   · 目标**不是**入口 EA 的 fallthrough / jcc rel32 / jmp rel32 ⇒ 宿主 `br`；
//   · 目标是**入口 EA**：
//       · 目标块在**本分量**里（`comp_.blocks`）且不是钩子 / intrinsic 根 / dropped
//         ⇒ 仍然 `br label %bb_<目标 EA>`（**D1**，2026-11-24：派发回来只会 `switch` 到同一个块）；
//       · 跨分量 + 可结构化（`structuredRoot`）的静态 `jmp` / **`jcc` 臂** ⇒ 尾巴调用
//         `%r = tail call i32 @lift_cc_<owner>(...); ret i32 %r`（`jmp` 早就有；**D2** 把
//         `jcc` 的两个臂并进来 —— 两者在 guest 语义上都是 `eip := 目标`，不压返回地址）；
//       · 其余 ⇒ `ret i32 <目标 EA>`（交回 trampoline；钩子 EA / intrinsic 根 / dropped /
//         不可结构化目标 / shim 桩都留在这条路上，⛔ 不许改成直连）；
//   · `call` ⇒ 压返回 EA 到 guest 栈，然后 `ret i32 <被调方 EA>`（rel32 是常量；
//     reg/mem 从操作数**先读**再压栈 —— 与 `exec_control.cpp` 的顺序一致）；
//   · `ret`/`retn imm16` ⇒ 弹 EA、`esp += 4 [+ imm]`、`ret i32 <弹出的 EA>`；
//   · `jmp reg/mem` ⇒ 读目标后 `ret i32 <目标>`（运行期才知道，必须回 trampoline）。
//
// ★ 2026-12-04（REQ-01M90KQJEGZ32MG7AAQG0BEDW3 的 A 部分）：**没有**"不 inline 的指令"这条
//   默认路径了 —— 单指令宿主原语 `lift_one` 已拆除。发射器覆盖不到的形态 = **生成期硬失败**
//   （`unsupportedReasonOf` 非空 ⇒ `FnEmit::fail()` ⇒ `lift-gen` exit 1），⛔ 不许退回解释器。
//   · 曾经走它的五类 guest 原子 RMW（`lock xadd` / `lock cmpxchg` / `xchg [mem]` / `lock or` /
//     `lock and`）现在是 **inline RMW + C2 闸**（`emitAtomicGate`；U / 旧体 → 函数尾
//     `lift_stop(..., kLiftStopAtomic)`，C2-4 起 D closure → inline `emitProtoHaltExit`）；
//     判据 = `runtime/guest_atomic.h` 的 `guestAtomicKindOf`。
//   · 其余曾走它的形态（x87 环境 / 80 位内存 / `lods` / `Rcl` / 特殊移位计数 / 非 Mem 的 `lea` /
//     XMM 操作数 / x87 寄存器操作数 / 64·80·128 位内存）当前语料 **0 站点** ⇒ 生成期硬失败。
//   ⛔ **控制转移**（`jmp/jcc/call/ret`）不走这条路：那些由生成器自己 inline / 回 trampoline；
//   它们掉进 unsupported 检查 ⇒ 仍然 `llvm.trap`（那是生成器内部不一致，⛔ 不许静默）。
// ★ 计数（D2）：`lift_tick(cpu, n)` 在**块边界**发一次静态条数、在**任何宿主调用之前**把挂账的
//   先 flush 掉 ⇒ 观测点看到的 `insns` 精确；`rep` 按 1 条算（与解释器同一口径）。
#include "gen/lift_gen_emit.h"
#include "core/aot_hook_ea.h"  // 脚本 VM 的 3 个派发点（注入 `@lift_instr_hook` 的唯一判据）
#include "gen/lift_iat.h"     // `absoluteSlotEa`（"纯绝对地址"的唯一判据；B2′ 与 IatModel 共用）

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "core/op_class.h"  // opIsControl / opIsX87（与解释器同一份判据）
#include "core/guest_atomic.h"  // C2 原子闸的**唯一判据**（`guestAtomicKindOf` / `guestAtomicGate`）
#include "core/seh.h"  // ★ S4b / ⑤-1：`kSehDispatchEa`（同步调用续接里判 SEH-PENDING 的**唯一**来源；
                       //   ⛔ 不在发射器里写 2147414032 那种裸魔数）
#include "aot/lift_abi.h"  // kLiftHalt（停机哨兵）/ kLiftStopAtomic（原子闸的停机 kind）
#include "core/x87_layout.h"  // ★ 检查点 2：x87 状态在 %cpu 里的**生成代码契约**（唯一一份常量）

namespace lift {
namespace aot {
namespace {

// ★ 2026-11-15：x87 / SSE / 段基址在 `%cpu`（即 `X86`）里的偏移契约
//   （唯一一份：`runtime/x87_layout.h`）。
//   提到 TU 顶部：`eaOf`（fs:/gs:）与 MMX/SSE 的向量读写都要用，而它们的定义在 x87 那一段之前。
//   ★ U1：D 体没有 `%cpu` **形参**；fs/gs 基址走 `%host` → `HostCtx.cpu` → `X86`（同一组 kFsBase/kGsBase）。
//   ★ C2-x87 / C2-1：D body 实际引用 `%cpu`（x87 / note_write / 段寄存器 / Packed）时，`finalizeProtoV1` 按需
//     从 `%host → HostCtx.cpu` 派生**局部** `%cpu`（`dabi_cpu_needed_`）；fs/gs 仍走两级取址，
//     ⛔ 不依赖那个局部 `%cpu`。
namespace x87l = lift::x87layout;

// EFLAGS 位（`regs.h` 的同一组常量；这里只用于生成常量掩码）
constexpr std::uint32_t kCf = 0x00000001u;
constexpr std::uint32_t kPf = 0x00000004u;
constexpr std::uint32_t kAf = 0x00000010u;
constexpr std::uint32_t kZf = 0x00000040u;
constexpr std::uint32_t kSf = 0x00000080u;
constexpr std::uint32_t kDf = 0x00000400u;
constexpr std::uint32_t kOf = 0x00000800u;

// 与 golden 同一张"比较集合"（`kDiffFlags` = 0x8D5）：CF|PF|AF|ZF|SF|OF。
constexpr std::uint32_t kSixFlags = kCf | kPf | kAf | kZf | kSf | kOf;
static_assert(kSixFlags == 0x8D5u, "六位比较集合必须与 tests 的 kDiffFlags 一致");

// =====================================================================================
// S3-a：flags 的**表示**（六位 i1 槽 + base 字）
// =====================================================================================
// ★ 设计真源 = `.tmp/aot/s3design/plan.md` §1.1 / §1.6(c) / §3.1；语义真源照旧是**解释器**
//   （`exec.cpp` / `exec_integer.cpp`），⛔ 不是 Intel 手册（SDM 说"未定义"的那些位，
//   解释器都写成了确定值 —— `div/idiv` 一位不写、逻辑运算 AF=0、`mul size==1` 写 ZF/SF）。
//
// 表示：
//   · **base 字** = `reg_cache_[8]`（`%st+32` 的块内缓存）。它承载六位之外的**一切**
//     （DF / IF / bit1 / bit3 / bit5 / …），是那些位**唯一**的真源；⛔ 不许在别处另存一份 flags 字。
//   · **六个 i1 槽**（位序 = EFLAGS 位位置）各有一个三态：
//       `FromBase` = 该位的当前值就在 base 里（读它 ⇒ 一次 `and`+`icmp`）；
//       `Value`    = 该位有一个还没并进 base 的 i1 SSA 值；`Poison` = 写过但**是死的**。
//   · **唯一出口** = `materialize(mask)`：把 mask 里有 `Value` 的位并进 base 字（结构性 overlay），
//     mask 之外的位一律**原样来自 base**。
//   ⛔ 物化里**不许**强置 bit1=1 / 清 bit3,5,15：解释器从不规范化（`x86.h:330-344` 是逐位读-改-写、
//      `popfd` 只 `or 0x200`），把 bit1 强置成 1 就与解释器**逐位不同**（`popfd` 能把它清成 0）。
enum FlagBit : std::uint8_t { kBitCf = 0, kBitPf = 1, kBitAf = 2, kBitZf = 3, kBitSf = 4, kBitOf = 5 };
constexpr std::uint8_t kAllBits = 0x3Fu;
// 位序与 `kCf..kOf` 一一对应（plan §1.1 的 static_assert 逐字落地）。
constexpr std::uint32_t kBitWeight[6] = {kCf, kPf, kAf, kZf, kSf, kOf};
static_assert((kBitWeight[0] | kBitWeight[1] | kBitWeight[2] | kBitWeight[3] | kBitWeight[4] |
               kBitWeight[5]) == 0x8D5u,
              "六位集合必须与 tests 的 kDiffFlags 一致");

// §1.3 条件 → 需要的位（**唯一一份**；三个消费者共用：惰性读、融合判据、物化掩码）。
// ⛔ 不许在第二个地方再写一遍条件语义（少算一位就是静默错）。
std::uint8_t condBits(Cond cc) {
    switch (cc) {
        case Cond::O: return 1u << kBitOf;
        case Cond::NO: return 1u << kBitOf;
        case Cond::B: return 1u << kBitCf;
        case Cond::AE: return 1u << kBitCf;
        case Cond::E: return 1u << kBitZf;
        case Cond::NE: return 1u << kBitZf;
        case Cond::BE: return (1u << kBitCf) | (1u << kBitZf);
        case Cond::A: return (1u << kBitCf) | (1u << kBitZf);
        case Cond::S: return 1u << kBitSf;
        case Cond::NS: return 1u << kBitSf;
        case Cond::P: return 1u << kBitPf;
        case Cond::NP: return 1u << kBitPf;
        case Cond::L: return (1u << kBitSf) | (1u << kBitOf);
        case Cond::GE: return (1u << kBitSf) | (1u << kBitOf);
        case Cond::LE: return (1u << kBitZf) | (1u << kBitSf) | (1u << kBitOf);
        case Cond::G: return (1u << kBitZf) | (1u << kBitSf) | (1u << kBitOf);
        default: return 0;
    }
}

// =====================================================================================
// S3-c：§1.2 的逐位 R/W 表 + 屏障判定 + 块图上的 flags 活性（plan §1.4 / §1.6）
// =====================================================================================
// ★ 判据唯一性（plan §1.2 末尾那条星号）：`flagsRW()` 与"这条指令能不能 inline"必须**同一份**判据。
//   ⇒ 本 TU 里只有一份：`unsupportedReasonOf`（能不能 inline）+ `flagsWriteMaskOf`（inline 的 W 表）+
//   `flagsWriteMaskOf`（inline 的 W 表）+ `flagsRWOf`（R/W/屏障）—— 2026-12-04 起不再有
//   `lift_one` 站点，也就没有按 op 分类的屏障 R/W（那条表随原语一起删除）。
//   `flagsRWOf`（把两条路并成 R/W/屏障）。`FnEmit::unsupportedReason` / `FnEmit::flagsWriteMask` 都转发到这里，
//   ⛔ 不许在第二个地方再写一遍表（少算一位 = 静默错，多算一位 = 白算）。
// ★ 活性单位 = **块首 EA**（plan §1.5 坑③）：重叠块只来自"两个根互相重叠"⇒ 同一段字节会有
//   两个块、两份独立的 need_in/need_out。⛔ 不按字节区间/区域索引。
// ★ `escape`（plan §1.4 的表）：`ret` · 间接 `jmp/call` · 边目标 ∉ 任何块（自动覆盖 shim 桩 EA /
//   三个合成 EA / dropped 派生 leader / unbuildable 入口）⇒ `need_out = kAllBits`。
//   `hlt/int3/int` **不是**额外 escape：它们走 `emitStop`（`@lift_stop` + `ret kLiftHalt`）；
//   原子 RMW 的 C2 闸是 `need_out` 之外的**块中途停机**（见观察面表）。

// 这条指令能不能 inline。**唯一一份**。
// ★ 2026-12-04（REQ-01M90KQJEGZ32MG7AAQG0BEDW3 的 A 部分）：本函数**不再**为任何形态返回
//   "退回单指令宿主原语"的通道 —— 非 nullptr = **生成期硬失败**（`FnEmit::emitInsn` 入口
//   `fail()` ⇒ `lift-gen` exit 1）。当前语料里只有 guest 原子 RMW 曾走那条路，它们已经改成
//   inline 发射 + C2 闸（`emitAtomicGate`；U / 旧体 → `@lift_stop(..., kLiftStopAtomic)`，
//   C2-4 起 D closure → `emitProtoHaltExit(..., kLiftStopAtomic)`）。
//   ⛔ 不要给某个形态重新加"deopt 到解释器"的分支：AOT 臂的执行来源只有 IR + shim（AGENTS §12.8）。
const char* unsupportedReasonOf(const Insn& in) {
    // ★ 2026-11-15（本轮：`lift_one` 调用点 → 0）：`Op::Other` 与 `Invalid` **不走**
    //   `lift_one` —— 解释器对它们**恒**走"响亮停"（`exec.cpp:209-210` 的 `unimplemented`），
    //   所以发射器只表达同一条停机面（`emitStop` → `@lift_stop`），不解释执行任何指令。
    if (in.op == Op::Invalid) return nullptr;
    if (in.op == Op::Other) return nullptr;
    // ★ 检查点 2（D49）：x87 **不再整族走 `lift_one`** —— 逐个 op 判定，覆盖表见下。
    if (opIsX87(in.op)) {
        switch (in.op) {
            // ---- 仍走 lift_one：只有"环境 / 状态保存区"与 80 位内存格式这两类 ----
            // 理由（逐条）：它们操作的是 **28 字节环境区 / 108 字节保存区 / 10 字节内存格式**，
            // 不属于"寄存器栈 + 算术"；本语料 0 站点（300 帧直方图里没有它们），内联它们的
            // IR 体积与风险都不划算。⛔ 不是"整族图省事"：其余 60 余条 x87 op 全部内联。
            case Op::Fldenv:
            case Op::Fnstenv:
            case Op::Fnsave:
            case Op::Frstor:
                // ★ 2026-11-15（本轮）：**已内联**（`emitX87SaveEnv` / `emitX87RestoreEnv`）。
                break;
            case Op::Fld:
            case Op::Fst:
            case Op::Fstp:
                // ★ 2026-11-15（本轮）：10 字节扩展精度**已内联**（`m80ToDouble` / `doubleToM80`）。
                break;
            case Op::Fild:
            case Op::Fist:
            case Op::Fistp:
            case Op::Fisttp:
                if (in.op0().kind == OpKind::Mem && in.op0().mem.size != 2 &&
                    in.op0().mem.size != 4 && in.op0().mem.size != 8)
                    return "x87 整数内存操作数的宽度不是 16/32/64 ⇒ lift_one";
                break;
            default: break;
        }
        return nullptr;  // 其余 x87：内联发射（超越函数族走 `@lift_x87_sem` helper）
    }
    if (in.op == Op::Packed) {
        // ★ 2026-11-15（本轮：`lift_one` → 0）：MMX / SSE 整数打包**全部内联**。
        //   语义真源 = `exec_fpu.cpp:470-920`（`execPacked` + `pkLoad/pkStore/pkShift/pkBinary`）。
        //   本语料的形态（movd/movq/pand/psrlw/…）都在 `emitPacked` 的覆盖里；若出现覆盖外的
        //   形态 ⇒ `emitPacked` **生成期硬错**（⛔ 不许悄悄退回 lift_one）。
        return nullptr;
    }
    if (in.op == Op::Sse) {
        // ★ 同上：`execSse`（`exec_fpu.cpp:1020-1259`）。本语料只有 movdqa / movsd 两种子语义。
        return nullptr;
    }
    if (in.op == Op::Div || in.op == Op::Idiv) return nullptr;  // 内联（#DE 走 `lift_stop`）
    if (in.op == Op::Hlt) return nullptr;                       // 停机面 → `lift_stop`
    if (in.op == Op::Int3 || in.op == Op::Int) return nullptr;  // 停机面 → `lift_stop`
    if (in.op == Op::Other) return nullptr;                     // 解释器也**恒**停 ⇒ `lift_stop`
    if (in.op == Op::Movs || in.op == Op::Stos || in.op == Op::Lods || in.op == Op::Scas ||
        in.op == Op::Cmps) {
        // ★ 2026-11-15：`movs`/`stos`/`scas`/`cmps` 发**真实 IR 循环**（`emitString`）。
        //   `lods` 本语料 0 站点（`.ll` 按 op 的静态站点里没有它）⇒ 保留 `lift_one` 路径。
        if (in.op == Op::Lods) return "串操作：lods 本语料 0 站点（保留 lift_one 路径）";
        return nullptr;
    }
    if (in.op == Op::Rcl) return "Rcl（要读旧 CF；本语料 0 站点）⇒ lift_one";
    if (in.op == Op::Rcr) return nullptr;  // 内联（`doShift` 的 rcr 分支逐行照抄）
    if (in.op == Op::Rol || in.op == Op::Ror) return nullptr;  // 立即数 + 寄存器计数都已内联
    if (in.op == Op::Shld || in.op == Op::Shrd) return nullptr;  // `doShxd` 逐行照抄
    if (in.op == Op::Imul) return nullptr;                        // `doImul` 逐行照抄
    if (in.op == Op::Cmpxchg) return nullptr;                     // `exec_integer.cpp:414-427`
    if (in.op == Op::Cpuid) return nullptr;                       // 虚构 CPU 常量表（同一份）
    // ★ 2026-11-15：`shl/shr/sar` 的寄存器计数（CL）与内存目的操作数都已内联。
    if (in.op == Op::Shl || in.op == Op::Shr || in.op == Op::Sar) {
        if (in.op1().kind != OpKind::Imm && in.op1().kind != OpKind::Reg)
            return "移位计数的操作数既不是立即数也不是寄存器 ⇒ lift_one";
    }
    if (in.op == Op::Setcc && in.op0().kind == OpKind::Mem) return nullptr;  // 条件写内存已内联
    if (in.op == Op::Lea && in.op1().kind != OpKind::Mem) return "Lea 的第二操作数不是内存";
    for (int i = 0; i < 3; ++i) {
        const Operand& op = in.ops[i];
        if (op.kind == OpKind::Xmm) return "XMM 操作数（只有 Packed/Sse 两族内联）";
        // ★ P2（D10）：段寄存器 / x87 寄存器操作数。`LiftRegs` 里没有 `seg[]` / `st[]`
        //   ⇒ 生成器的 `readRegValue` 会把它**静默读成 0**、`writeRegValue` 会**静默丢写**
        //   （解释器 `x86.cpp:31/55` 是真读真写）。⛔ 不给它编语义：让它走 `lift_one`，
        //   由解释器读/写真的 `cpu.seg[]` / `cpu.fpu`。
        if (op.kind == OpKind::Reg) {
            const RegClass cls = regSpec(op.reg).cls;
            // ★ 2026-11-15：段寄存器操作数**已内联**（`cpu.seg[]` 在 `%cpu` 里，偏移见
            //   `runtime/x87_layout.h` 的 kSeg；读/写在 `readRegValue` / `writeRegValue`，
            //   与 `x86.cpp:31` / `:55` 逐位相同）。
            if (cls == RegClass::X87) return "x87 寄存器操作数（LiftRegs 没有 st[]）⇒ lift_one";
        }
        if (op.kind == OpKind::Mem) {
            // ★ 2026-11-15：`fs:` / `gs:` **已内联**（`eaOf` 读 U 体 `%cpu` / D 体
            //   `%host → HostCtx.cpu → X86` 的 fs_base / gs_base，与 `x86.cpp:68-75` 的
            //   `X86::eaOf` 同一条加法）。这里只保留 1/2/4 字节内存大小门。
            if (op.mem.size != 1 && op.mem.size != 2 && op.mem.size != 4)
                return "64/80/128 位内存操作数（只有 Packed/Sse 会用，见各自的发射器）";
        }
    }
    return nullptr;
}

// =====================================================================================
// GPR 活性 / 回填过滤（`--gpr-live-flush` / `--gpr-live-stats`）
// =====================================================================================
// ★ 一条指令对 8 个 GPR 的**保守**读 / 写分类（⛔ 只服务"目标块的块入口值是否还活着"，
//   不参与任何发射语义）：
//   · `read`  = 这条指令**可能**读该槽的旧值 —— 含 8/16 位 partial 写（它必须保留其余位）；
//   · `write` = 这条指令**确定**把整个 32 位寄存器覆写成与原值无关的值。
//   ⛔ 不确定 ⇒ `read = 0xFF` / `write = 0`：漏算读会让 kill 偏大，而 kill 偏大 = **静默少写
//     `%st`**（目标块读到上上个块的值）；多算读只少省几条 store（可测的收益损失，不是语义错）。
// ★ Phase 0.5（REQ-01M8SA66SSZ2CJN5Y695D89ZCE）：`write` 同时是 region B 的 `def`（"确定产出
//   了一个新值"）⇒ **只**把"无条件 32 位整写、无 partial、无保留位"的指令族放进来
//   （push/pop 的 ESP、ALU/移位目的、mul/imul 的隐式与目的、cwde/bswap/bts 族/xchg/xadd/
//   cpuid/leave/popad）。**不加**：条件写（cmovcc/setcc/cmpxchg/bsf/bsr）、8/16 位 partial
//   （cbw/cwd、mul r/m16、lahf、fnstsw ax）、`#DE` 中途停机（div/idiv）、以及"写完之后又被
//   `invalidateRegs()` 清掉缓存"（串操作）——理由逐条写在各自的 `case`。
// ★ 宿主调用（`lift_one` / `lift_dyn` / `lift_cc_*` / shim / `lift_rep_bulk` / `lift_x87_sem` /
//   `lift_stop`）会把 `%st` 整份交给宿主 ⇒ 一律"读全部"（见 `gprRWOf` 的三个入口）。
struct GprRW {
    std::uint8_t read = 0;
    std::uint8_t write = 0;
};

void gprReadReg(GprRW* rw, lift::Reg reg) {
    const lift::RegSpec spec = lift::regSpec(reg);
    if (spec.cls == lift::RegClass::Gpr8 || spec.cls == lift::RegClass::Gpr16 ||
        spec.cls == lift::RegClass::Gpr32)
        rw->read = static_cast<std::uint8_t>(rw->read | (1u << spec.index));
}

void gprReadMem(GprRW* rw, const lift::MemOperand& m) {
    if (m.base != lift::Reg::None) gprReadReg(rw, m.base);
    if (m.index != lift::Reg::None) gprReadReg(rw, m.index);
}

void gprReadOperand(GprRW* rw, const lift::Operand& op) {
    if (op.kind == OpKind::Reg) gprReadReg(rw, op.reg);
    else if (op.kind == OpKind::Mem) gprReadMem(rw, op.mem);
}

// 目的操作数：32 位寄存器整写 ⇒ `write`；8/16 位 partial 写 ⇒ `read`（旧值必须保留）；
// 内存目的 ⇒ 只读地址计算用的 base/index。段 / x87 / XMM 不影响 GPR。
void gprWriteDest(GprRW* rw, const lift::Operand& op) {
    if (op.kind == OpKind::Mem) {
        gprReadMem(rw, op.mem);
        return;
    }
    if (op.kind != OpKind::Reg) return;
    const lift::RegSpec spec = lift::regSpec(op.reg);
    if (spec.cls == lift::RegClass::Gpr32) {
        // 16 位前缀在解码器里已经把 Reg 归一成 AX/…；这里再核一次操作数宽度（防御未来变化）。
        if (op.size == 0 || op.size == 4)
            rw->write = static_cast<std::uint8_t>(rw->write | (1u << spec.index));
        else
            rw->read = static_cast<std::uint8_t>(rw->read | (1u << spec.index));
    } else if (spec.cls == lift::RegClass::Gpr8 || spec.cls == lift::RegClass::Gpr16) {
        rw->read = static_cast<std::uint8_t>(rw->read | (1u << spec.index));
    }
}

// 操作数宽度：`Operand::size == 0` = 解码器没填（缺省 32 位）。只服务下面"这条路是不是 32 位整写"。
unsigned gprOperandSize(const Operand& op) { return op.size == 0 ? 4u : op.size; }
unsigned gprBitsOf(unsigned size) { return size == 1 ? 8u : (size == 2 ? 16u : 32u); }

// x87 的"宿主 helper"族（`emitX87HelperCall`）：调用前 `syncBeforeHostCall()` 把整个 `%st` 交出去
// ⇒ 与 `lift_one` 同一个口径（读全部）。判据 = `emitX87` 的 helper 分支（唯一一份）。
bool gprX87HelperOp(Op op) {
    switch (op) {
        case Op::Fsin:
        case Op::Fcos:
        case Op::Fsincos:
        case Op::Fptan:
        case Op::Fpatan:
        case Op::Fyl2x:
        case Op::Fyl2xp1:
        case Op::F2xm1:
        case Op::Fscale:
        case Op::Fprem:
        case Op::Fprem1:
        case Op::Fxtract:
        case Op::Fxam: return true;
        default: return false;
    }
}

GprRW gprRWOf(const Insn& in) {
    GprRW rw;
    constexpr std::uint8_t kAllGpr = 0xFFu;
    // `lift_one` 站点 = 宿主调用：解释器整份回读 / 读 GPR ⇒ 读全部、不算任何写。
    if (unsupportedReasonOf(in) != nullptr) {
        rw.read = kAllGpr;
        return rw;
    }
    if (gprX87HelperOp(in.op)) {
        rw.read = kAllGpr;
        return rw;
    }
    switch (in.op) {
        // ---- 纯写目的（kill 的主要来源）----
        case Op::Mov:
        case Op::Movzx:
        case Op::Movsx:
        case Op::Lea:
            gprReadOperand(&rw, in.op1());
            gprWriteDest(&rw, in.op0());
            return rw;
        case Op::Pop:
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEsp));
            gprWriteDest(&rw, in.op0());
            // `popValue` 的 `storeReg(4, esp+4)` ⇒ ESP 整写（无 partial / 无保留位）。
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEsp));
            return rw;
        // ---- 读 / 读-改-写 / 条件写：旧值一定被读 ⇒ 绝不进 kill ----
        case Op::Push:
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEsp));
            gprReadOperand(&rw, in.op0());
            // `pushValue` 的 `storeReg(4, esp−4)` ⇒ ESP 整写（发射器不读 `operand16` ⇒ IR 恒 esp−4）。
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEsp));
            return rw;
        case Op::Pushad:
            // 8 次 `pushValue` ⇒ 只有 ESP 被写；8 个 GPR 都被读（保守 read=ALL 不动）。
            rw.read = kAllGpr;
            rw.write = static_cast<std::uint8_t>(1u << lift::kEsp);
            return rw;
        case Op::Popad:
            // 8 次 `popValue`（ESP 加 8 次）+ `storeReg(i)`（i≠4）⇒ 8 个 GPR 全部整写。
            rw.read = kAllGpr;
            rw.write = kAllGpr;
            return rw;
        case Op::Pushfd:
        case Op::Popfd:
            // 两者都过 `pushValue`/`popValue` ⇒ ESP 整写（flags 不在这张位图里）。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEsp));
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEsp));
            return rw;
        case Op::Xchg:
        case Op::Xadd:
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            // 两个操作数都整写：`xchg` 交换；`xadd` 的 op0 = op0+op1、op1 = 旧 op0
            // （`emitInsn` 的 `Xchg`/`Xadd`：两次 `writeDest`）⇒ 32 位时都是 def。
            gprWriteDest(&rw, in.op0());
            gprWriteDest(&rw, in.op1());
            return rw;
        case Op::Cmpxchg:
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax));
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            return rw;
        case Op::Add:
        case Op::Or:
        case Op::And:
        case Op::Sub:
        case Op::Xor:
        case Op::Adc:
        case Op::Sbb:
        case Op::Inc:
        case Op::Dec:
        case Op::Neg:
        case Op::Not:
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            // `emitAlu` / `emitIncDec` / `Neg` / `Not` 都无条件 `writeDest(op0)`：
            // 32 位目的 = 整写（RMW 也整写；partial 写由 `gprWriteDest` 记成 read）。
            gprWriteDest(&rw, in.op0());
            return rw;
        case Op::Cmp:
        case Op::Test:
            // 只写 flags（`emitAlu` 的 Cmp/Test 分支没有 `writeDest`）⇒ 目的寄存器一个字节都不写。
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            return rw;
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcl:
        case Op::Rcr:
        case Op::Shld:
        case Op::Shrd: {
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            gprReadOperand(&rw, in.op2());
            // 目的整写的**唯一**例外是立即数计数 0（`emitShift` 的 `c==0 ⇒ return`；`shld/shrd`
            // 还有 `c >= 位宽`，见 `emitShldShrd`）——那时发一条语句都不发，旧值穿过 ⇒ 不给 def。
            // 寄存器计数（CL）走 `select(c_nz, 新, 旧)`，运行期无条件写 ⇒ 给 def。
            bool writes_dest = true;
            if (in.op == Op::Shld || in.op == Op::Shrd) {
                // `emitShldShrd`：count = op2（op1 是 src）；`c == 0 || c >= 位宽 ⇒ return`（两侧都不写）。
                if (in.op2().kind == OpKind::Imm) {
                    const unsigned c = static_cast<unsigned>(in.op2().imm) & 0x1Fu;
                    writes_dest = (c != 0 && c < gprBitsOf(gprOperandSize(in.op0())));
                }
            } else if (in.op1().kind == OpKind::Imm) {
                // `emitShift`：只有 `c == 0` 早退；`c >= 位宽` 仍然写（结果 0 / 符号位）。
                const unsigned c = static_cast<unsigned>(in.op1().imm) & 0x1Fu;
                writes_dest = (c != 0);
            }
            if (writes_dest) gprWriteDest(&rw, in.op0());
            return rw;
        }
        // ---- 乘除 / 符号扩展：隐式 eax/edx 一律算读（保守；`div` 的写**不**加，见下）----
        case Op::Mul:
        case Op::Imul: {
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax) | (1u << lift::kEdx));
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            gprReadOperand(&rw, in.op2());
            if (in.op == Op::Imul && in.op1().kind != OpKind::None) {
                // 2 / 3 操作数 `imul`：`writeDest(op0)`（不碰 EDX）⇒ 32 位目的整写。
                gprWriteDest(&rw, in.op0());
            } else if (gprOperandSize(in.op0()) == 4) {
                // 1 操作数 `mul/imul r/m32`：`storeReg(0/2)` ⇒ EAX+EDX 整写。
                // ⚠ 16/8 位形态是 `writeRegValue(AX/DX/AL/AH)` = **partial** ⇒ 只算 read（不动）。
                rw.write =
                    static_cast<std::uint8_t>(rw.write | (1u << lift::kEax) | (1u << lift::kEdx));
            }
            return rw;
        }
        case Op::Div:
        case Op::Idiv:
            // ★ `div/idiv` 是 inline 的，但它的 `#DE` 停在**块中间**发 `ret i32 kLiftHalt`
            //   （块出口 flush **之前**，见 `emitDivIdiv`）⇒ 本块还没写过的槽会以"未 flush 的旧值"
            //   到达那个出口。§2.4 的 IR 检查把 `ret` 当观察点 ⇒ 这里必须"读全部"，否则
            //   `use ∪ (live_out \ def)` 会用**div 之后**的写把入口值错误地判死。
            // ★ Phase 0.5：**不加 def** —— 成功路径的 `storeReg(0/2)` 是整写，但三条 `#DE`
            //   出口（除零 / idiv 溢出 / 商溢出）一条都不写 EAX/EDX，而 `gprSiteOf` 没把 div
            //   标成 host/stop（`obs_all` 不存在）⇒ 前驱的 store 仍要保留（`待核`）。
            rw.read = kAllGpr;
            return rw;
        case Op::Cdq:
            // `cdq` 读 eax、**整写** edx（无 partial）⇒ 唯一可 kill 的隐式整写（§7-5）。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax));
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEdx));
            return rw;
        case Op::Cwd:
            // 写 DX（16 位 partial）⇒ 读 eax / edx。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax) | (1u << lift::kEdx));
            return rw;
        case Op::Cwde:
            // `cwde`：AX 符号扩展到 EAX ⇒ `storeReg(0, …)` 整写 EAX。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax));
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEax));
            return rw;
        case Op::Cbw:
            // `cbw`：AL 符号扩展到 AX ⇒ `writeRegValue(AX)` = 16 位 **partial**（高 16 位保留）。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax));
            return rw;
        case Op::Bswap:
            // `bswap r32`：`writeRegValue(op0)` 整写（无 16 位形态；partial 由 `gprWriteDest` 兜住）。
            gprReadOperand(&rw, in.op0());
            gprWriteDest(&rw, in.op0());
            return rw;
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            // `emitBitTest`：`bt` 只写 CF；`bts/btr/btc` 的**寄存器形** `writeDest(op0)` 整写
            // （内存形只写内存，`gprWriteDest` 只算地址读）。
            if (in.op != Op::Bt) gprWriteDest(&rw, in.op0());
            return rw;
        case Op::Bsf:
        case Op::Bsr:
            gprReadOperand(&rw, in.op0());
            gprReadOperand(&rw, in.op1());
            return rw;
        case Op::Setcc:
        case Op::Cmovcc:
            gprReadOperand(&rw, in.op0());  // 条件写 / partial 写：旧值必须保留
            gprReadOperand(&rw, in.op1());
            return rw;
        // ---- 控制流：call 会把当前 GPR 全暴露给被调方；jmp/jcc 只读目标操作数 ----
        case Op::Call:
            rw.read = kAllGpr;
            return rw;
        case Op::Jmp:
        case Op::Jcc:
            gprReadOperand(&rw, in.op0());
            return rw;
        case Op::Ret:
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEsp));
            return rw;
        case Op::Leave:
            // `leave`：`mov esp, ebp` + `pop ebp` ⇒ `storeReg(5, saved)` + `storeReg(4, ebp+4)`，
            // 两个都是 32 位整写（无 partial）。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEsp) | (1u << lift::kEbp));
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEsp) | (1u << lift::kEbp));
            return rw;
        case Op::Nop:
        case Op::Pause:
        case Op::Cld:
        case Op::Std:
            return rw;
        case Op::Sahf:
        case Op::Lahf:
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax));
            return rw;
        case Op::Cpuid:
            // 读 leaf（eax）/ 子 leaf（ecx）；**四个输出全都整写**：`emitCpuid` 无条件
            // `storeReg(0/3/1/2)`（每个 leaf 都写 0 或常量）⇒ EAX/EBX/ECX/EDX 都是 def。
            rw.read = static_cast<std::uint8_t>(rw.read | (1u << lift::kEax) | (1u << lift::kEcx));
            rw.write = static_cast<std::uint8_t>(rw.write | (1u << lift::kEax) | (1u << lift::kEbx) |
                                                (1u << lift::kEcx) | (1u << lift::kEdx));
            return rw;
        // ---- 串操作：rep 可能一条都不执行 / 覆盖 esi/edi/ecx/eax ⇒ 读全部、**暂不算写** ----
        // ★ Phase 0.5：`movs/stos/scas/cmps` 的 ECX/ESI/EDI 确实是无条件 32 位 `storeReg`，
        //   **但**这些写发生在最后一次 `invalidateRegs()` **之前**（`rep movs/stos` 的合并点
        //   `done` / `rep scas/cmps` 的 `exit` 之后缓存已清；非 rep 单元素路径也被 `gprSiteOf`
        //   标成 invalidate）⇒ 加进 `write` 会同时进 `def` 与 `postdef`，而 `avail`/`postdef`
        //   的语义是"**出口缓存里**有这个 SSA 名"——那一位是假的。按指令的位置模型表达不了
        //   "先写、后被 kill"⇒ 本阶段**不加**（见 Phase 0.5 报告 §5 待核）。
        case Op::Movs:
        case Op::Stos:
        case Op::Lods:
        case Op::Scas:
        case Op::Cmps:
            rw.read = kAllGpr;
            return rw;
        case Op::Hlt:
        case Op::Int3:
        case Op::Int:
        case Op::Other:
        case Op::Invalid:
            rw.read = kAllGpr;
            return rw;
        default:
            break;
    }
    // x87 / Packed / Sse：寄存器操作数可能是 GPR（`movd` / `fnstsw ax` 等），内存操作数读 base/index。
    //   ⇒ 逐操作数算读、不算写（这几族的 GPR 写很少，不值得冒险）。
    for (int i = 0; i < 3; ++i) gprReadOperand(&rw, in.ops[i]);
    if (opIsX87(in.op) || in.op == Op::Packed || in.op == Op::Sse) return rw;
    // 一切没点名的 op ⇒ 读全部（"不确定就按全读"）。
    rw.read = kAllGpr;
    return rw;
}

// §1.2 的 W 表：**这条指令写哪些位**（0 = 不碰 flags；kAllBits = 整字覆写）。
// ★ 只覆盖 **inline** 的 op（现在就是全部）：`unsupportedReasonOf()` 非空 = 生成期硬失败，
//   ⛔ 不再有"不 inline 的一律 W=ALL"那条退路。
std::uint8_t flagsWriteMaskOf(const Insn& in) {
    // ★ 检查点 2（D49）：x87 的 W 表 —— 只有 `fcomi` 族碰 EFLAGS（写 ZF/PF/CF 并清 OF/SF/AF），
    //   其余 x87 只动 x87 自己的状态字（那不是 EFLAGS）⇒ W = ∅。
    //   ★ `fnstsw` 写的是 **GPR**（AX）或内存，不是 EFLAGS ⇒ 也是 ∅。
    if (opIsX87(in.op)) {
        switch (in.op) {
            case Op::Fcomi:
            case Op::Fcomip:
            case Op::Fucomi:
            case Op::Fucomip: return kAllBits;
            default: return 0;
        }
    }
    switch (in.op) {
        // 第 1 行：一个 `setXxx` 都没有（`Not` / `Mov` / `Lea` / `Push` / `Pop` / …）
        case Op::Nop:
        case Op::Pause:
        case Op::Mov:
        case Op::Movzx:
        case Op::Movsx:
        case Op::Lea:
        case Op::Xchg:
        case Op::Push:
        case Op::Pop:
        case Op::Pushad:
        case Op::Popad:
        case Op::Cdq:
        case Op::Cwd:
        case Op::Cwde:
        case Op::Cbw:
        case Op::Bswap:
        case Op::Leave:
        case Op::Not:
        // 第 2/6 行：`pushfd` 只**读**整字、`lahf` 只读五位 ⇒ 不是写者
        case Op::Pushfd:
        case Op::Lahf:
        // 第 4 行：`cld/std` 只动 DF（六位一位都不改）★ 最容易写错的一行
        case Op::Cld:
        case Op::Std:
        // 读者（第 18/19 行）
        case Op::Jcc:
        case Op::Setcc:
        case Op::Cmovcc:
        // 控制转移（第 20 行）
        case Op::Call:
        case Op::Ret:
        case Op::Jmp:
            return 0;
        // ★ 2026-11-15（本轮：`lift_one` → 0）新增的 inline 族：
        //   · `Div/Idiv`：`exec_integer.cpp:270-332` 的 `doDiv` 一位 flags 都不写；
        //   · 串操作 `movs/stos`：`exec_string.cpp:236-254` 不碰 flags；
        //   · `Cpuid`：`exec_integer.cpp:595-614` 只写 4 个 GPR；
        //   · `Packed`：`exec_fpu.cpp:844-920` 全族不碰 EFLAGS（`emms` 只改 x87 tag）；
        //   · `Sse` 的 movdqa/movsd：`exec_fpu.cpp:1026-1125` 不碰 flags；
        //   · 停机类 `Hlt/Int3/Int/Other/Invalid`：停机面本身不写 flags
        //     （`exec_control.cpp:62-72` / `exec.cpp:209-210`）—— 它们之后没有任何后继。
        case Op::Div:
        case Op::Idiv:
        case Op::Movs:
        case Op::Stos:
        case Op::Cpuid:
        case Op::Packed:
        case Op::Hlt:
        case Op::Int3:
        case Op::Int:
        case Op::Other:
        case Op::Invalid:
            return 0;
        case Op::Sse:
            // 只有 comiss/ucomiss 写 EFLAGS（`exec_fpu.cpp:1214-1254`：写 ZF/PF/CF + 清 OF/SF/AF）；
            // 本语料的两个子语义（movdqa/movsd）一位都不写。
            return (in.sse == SseOp::Comiss || in.sse == SseOp::Ucomiss) ? kAllBits : 0;
        case Op::Scas:
        case Op::Cmps:
            // `exec_string.cpp:255-269` 的 setCmpFlags（= setSubFlags）⇒ 六位全写；
            // `rep` 且计数为 0 时整条不执行 ⇒ 旧值穿过（由 `emitString` 的 select 门表达）。
            return kAllBits;
        case Op::Imul:
            // `exec_integer.cpp:214-268` 的 doImul：只 setCf/setOf（1/2/3 操作数三种形态都一样）
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitOf));
        case Op::Cmpxchg:
            // `exec_integer.cpp:414-427`：setSubFlags（:420）⇒ 六位全写
            return kAllBits;
        case Op::Shld:
        case Op::Shrd: {
            // `exec_integer.cpp:157-183`：计数 0 或 ≥ 位宽 ⇒ 一位不写（:164）；
            // 否则写 CF/OF/ZF/SF/PF（:176-180，⛔ 不写 AF）。立即数计数可在生成期定型。
            // ★ 操作数序 `[dst, src, count]`：count 是 op2（op1 是 src）。
            const unsigned bits = (in.op0().size == 1 ? 8u : (in.op0().size == 2 ? 16u : 32u));
            if (in.op2().kind == OpKind::Imm) {
                const std::uint8_t c = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(in.op2().imm) & 0x1Fu);
                if (c == 0 || c >= bits) return 0;
            }
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitPf) | (1u << kBitZf) |
                                             (1u << kBitSf) | (1u << kBitOf));
        }
        case Op::Rcr: {
            // `exec_integer.cpp:131-142`：CF 无条件写（c≠0）；OF = (c==1) ? 新值 : 旧值 ⇒ 读-改-写。
            if (in.op1().kind == OpKind::Imm) {
                const std::uint8_t c = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(in.op1().imm) & 0x1Fu);
                if (c == 0) return 0;
                if (c != 1) return static_cast<std::uint8_t>(1u << kBitCf);
            }
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitOf));
        }
        // 第 3 行：整字覆写
        case Op::Popfd:
        // 第 5 行：`sahf` 写五位 + bit1，OF 要读旧值
        case Op::Sahf:
        // 第 7 行：六位全写（逻辑运算连 AF 都写 0）
        case Op::Add:
        case Op::Adc:
        case Op::Sub:
        case Op::Sbb:
        case Op::Cmp:
        case Op::Test:
        case Op::And:
        case Op::Or:
        case Op::Xor:
        case Op::Neg:
        case Op::Xadd:
            return kAllBits;
        // 第 9 行：`inc/dec` **不写 CF**（`exec_integer.cpp:502-508` 的 saved_cf）
        case Op::Inc:
        case Op::Dec:
            return static_cast<std::uint8_t>(kAllBits & ~(1u << kBitCf));
        // 第 10–13 行：移位。计数 0 ⇒ 一位都不改；`shr imm c>1` 的 OF 是读-改-写（不算 def）。
        case Op::Shl:
        case Op::Shr:
        case Op::Sar: {
            const bool imm = (in.op1().kind == OpKind::Imm);
            if (imm) {
                const std::uint8_t c = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(in.op1().imm) & 0x1Fu);
                if (c == 0) return 0;
                if (in.op == Op::Shr && c != 1)  // OF 保留（不写）
                    return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitPf) |
                                                     (1u << kBitZf) | (1u << kBitSf));
            }
            // 寄存器计数（运行期）：OF 可能被写（c==1）⇒ 保守当写者
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitPf) | (1u << kBitZf) |
                                             (1u << kBitSf) | (1u << kBitOf));
        }
        // 第 16 行：`rol/ror` 只写 CF/OF（AF 五个 op 都不写；ZF/SF/PF 只有 shl/shr/sar 写）
        // ★ 2026-11-15：立即数计数可在生成期定型 —— `c==0` ⇒ 一位都不写（`:71` 的早退）；
        //   `ror` 的 OF 是**读-改-写**（`:116`：只在 c==1 时替换）⇒ c!=1 时不进 W。
        case Op::Rol:
        case Op::Ror: {
            if (in.op1().kind == OpKind::Imm) {
                const std::uint8_t c = static_cast<std::uint8_t>(
                    static_cast<std::uint32_t>(in.op1().imm) & 0x1Fu);
                if (c == 0) return 0;
                if (in.op == Op::Ror && c != 1) return static_cast<std::uint8_t>(1u << kBitCf);
            }
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitOf));
        }
        // 第 14/15 行：`mul size==1` 写 ZF/SF（解释器显式写）；size 2/4 只写 CF/OF
        case Op::Mul: {
            const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
            if (size == 1)
                return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitOf) |
                                                 (1u << kBitZf) | (1u << kBitSf));
            return static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitOf));
        }
        // 第 16/17 行
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc:
            return 1u << kBitCf;
        case Op::Bsf:
        case Op::Bsr:
            return 1u << kBitZf;
        default:
            // 屏障：2026-12-04 起没有 `lift_one` 站点 ⇒ 这里只剩"W 表漏了一行"的硬错语义。
            // 剩下的 inline op 若走到这里，说明 W 表漏了一行 ⇒ 生成期硬错（⛔ 不默认"不碰"）。
            return kAllBits;
    }
}

// §1.2 的 R/W（+ 屏障 / 条件写）。三态与不变式见 plan §1.1 / §1.2a。
struct FlagsRW {
    std::uint8_t read = 0;   // 需要读的位（`barrier` 时 = 解释器**真读**的位，⛔ 不按活性收窄）
    std::uint8_t write = 0;  // 会写的位
    bool barrier = false;    // 走 `lift_one`（宿主调用；发射侧按位保留/重置槽，不再整字 reset）
    // 写是运行期有条件的 ⇒ 旧值必须原样穿过：inline 写者把 read 收紧成 `write & live`，
    // `lift_one` 站点则在宿主调用前把 `write & live` 的旧值物化（见 `backScanBlock` / `emitLiftOne`）。
    bool conditional = false;
};

FlagsRW flagsRWOf(const Insn& in) {
    FlagsRW rw;
    rw.write = flagsWriteMaskOf(in);
    switch (in.op) {
        case Op::Pushfd: rw.read = kAllBits; break;                   // 整字读（push32(eflags)）
        case Op::Sahf: rw.read = static_cast<std::uint8_t>(1u << kBitOf); break;  // 只有 OF 要旧值
        case Op::Lahf:                                                // 读五位（不含 OF）
            rw.read = static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitPf) |
                                                (1u << kBitAf) | (1u << kBitZf) |
                                                (1u << kBitSf));
            break;
        case Op::Adc:                                                 // CF 是输入（先读后写）
        case Op::Sbb: rw.read = static_cast<std::uint8_t>(1u << kBitCf); break;
        case Op::Jcc: {
            // §2.4 情形 8：**退化 jcc**（target == fall）在 `emitJcc` 里一位都不读 ⇒ R = 0。
            const bool degenerate = (genBranchTarget(in) == in.ea + in.length);
            rw.read = degenerate ? 0 : condBits(in.cc);
            break;
        }
        case Op::Setcc:
        case Op::Cmovcc: rw.read = condBits(in.cc); break;
        // ★ 检查点 2（D49）：x87 的 `fcmovcc` 族读 EFLAGS（`condHolds` 同一条判据，
        //   `exec_fpu.cpp` 的 `fcmov()`）。⚠ 它们的条件在 `in.op` 里、`in.cc` 是 None ⇒
        //   必须逐个 op 映射（⛔ 不能 `condBits(in.cc)`）。
        case Op::Fcmovb:
        case Op::Fcmovnb: rw.read = static_cast<std::uint8_t>(1u << kBitCf); break;
        case Op::Fcmove:
        case Op::Fcmovne: rw.read = static_cast<std::uint8_t>(1u << kBitZf); break;
        case Op::Fcmovbe:
        case Op::Fcmovnbe:
            rw.read = static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitZf));
            break;
        case Op::Fcmovu:
        case Op::Fcmovnu: rw.read = static_cast<std::uint8_t>(1u << kBitPf); break;
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcr:
            // 寄存器计数移位：整条指令的运行期条件写（计数 0 ⇒ 一位都不写）⇒ 旧值必须保留。
            // `emitShiftReg` 用 `select(c_nz, 新值, 旧值)` 表达它 ⇒ 只有**活的位**才要读旧值。
            if (in.op1().kind == OpKind::Reg) {
                rw.read = rw.write;
                rw.conditional = true;
            }
            break;
        case Op::Shld:
        case Op::Shrd:
            // 操作数序 `[dst, src, count]`：计数是 op2（op1 是 src）⇒ 条件写判据看 op2。
            if (in.op2().kind == OpKind::Reg) {
                rw.read = rw.write;
                rw.conditional = true;
            }
            break;
        case Op::Scas:
        case Op::Cmps:
            // `rep` 前缀且 ECX==0 ⇒ 整条不执行、六位一位不动（`exec_string.cpp:279`）。
            // 计数是运行期值 ⇒ 条件写；`emitString` 用 `select(executed, 新, 旧)` 表达。
            // ★ 与 ShiftReg 条件写同一口径：旧值必须保留 ⇒ R = W（否则同块先前写者的活位被
            //   kill 成 Poison，deliver_guard_ 读旧位时生成期硬失败）。
            rw.read = rw.write;
            rw.conditional = true;
            break;
        default: break;
    }
    // ★ 2026-11-15：`rcr` **读旧 CF**（它是输入，`exec_integer.cpp:131-142`）。立即数计数 0 ⇒
    //   整条不执行（`:71` 的早退）⇒ 那一位不必读。
    if (in.op == Op::Rcr) {
        const bool skip = (in.op1().kind == OpKind::Imm &&
                           (static_cast<std::uint32_t>(in.op1().imm) & 0x1Fu) == 0);
        if (!skip) rw.read = static_cast<std::uint8_t>(rw.read | (1u << kBitCf));
    }
    return rw;
}

// §2.1 的可融合判据（**纯判据、不发 IR**；发射侧是 `directCond`，两处同一份条件语义）。
bool fusableCond(Op op, Cond cc) {
    if (op != Op::Cmp && op != Op::Test) return false;
    const std::uint8_t need = condBits(cc);
    if (need == 0) return false;
    if ((need & (1u << kBitPf)) != 0) return false;  // PF 不是一条 icmp
    if (op == Op::Cmp && (cc == Cond::O || cc == Cond::NO)) return false;  // cmp 的 OF 不可直读
    return true;
}

// 一个块的 flags 活性（plan §1.6(a) 的 BlockFlags）。⛔ 不进头文件：只有本 TU 的两个消费者
// （活性计算 / FnEmit）用它。
struct BlockFlags {
    std::uint8_t need_in = 0;
    std::uint8_t need_out = 0;
    bool escape = false;
    std::vector<std::uint8_t> wr_mask;   // 与 insns 同长：这条写者该算哪些位
    std::vector<std::uint8_t> mat_mask;  // 与 insns 同长：lift_one 调用前必须先物化的位（c2-lite）
    std::vector<int> fuse_from;          // 与 insns 同长：-1 = 不融合；>=0 = 融合的生产者下标
};

struct BlockScan {
    std::uint8_t live_in = 0;
    std::vector<std::uint8_t> wr_mask;
    // ★ c2-lite：`lift_one` 站点在宿主调用**之前**必须先并进 base 的位
    //   = 解释器真读的位 ∪ 条件写可能原样穿过的活位。inline 站点恒 0（不用）。
    std::vector<std::uint8_t> mat_mask;
    std::vector<int> fuse_from;
};

// **一次后向扫描**同时产出 `wr_mask[]` / `mat_mask[]` / `fuse_from[]`（plan §1.4 + §2.1）。
// ★ 融合候选先做一遍前向游标（它只依赖 W/op/cc，**与活性无关**），后向扫描再把它当成 R=0 的读者。
BlockScan backScanBlock(const GenBlock& b, std::uint8_t need_out, bool full_flag_observe = false) {
    const std::size_t n = b.insns.size();
    BlockScan s;
    s.wr_mask.assign(n, 0);
    s.mat_mask.assign(n, 0);
    s.fuse_from.assign(n, -1);
    // ---- ① 融合候选（前向：最近一次写这些位的指令必须是 cmp/test 且可直读）----
    int owner[6] = {-1, -1, -1, -1, -1, -1};
    for (std::size_t i = 0; i < n; ++i) {
        const Insn& in = b.insns[i];
        const FlagsRW rw = flagsRWOf(in);
        const bool reader = (in.op == Op::Jcc || in.op == Op::Setcc || in.op == Op::Cmovcc);
        const bool degenerate = (in.op == Op::Jcc && genBranchTarget(in) == in.ea + in.length);
        if (!rw.barrier && reader && !degenerate) {
            const std::uint8_t need = condBits(in.cc);
            int j = -1;
            bool ok = (need != 0);
            for (int bit = 0; ok && bit < 6; ++bit) {
                if ((need & (1u << bit)) == 0) continue;
                if (owner[bit] < 0) ok = false;
                else if (j < 0) j = owner[bit];
                else if (j != owner[bit]) ok = false;
            }
            if (ok && j >= 0 && fusableCond(b.insns[static_cast<std::size_t>(j)].op, in.cc))
                s.fuse_from[i] = j;
        }
        for (int bit = 0; bit < 6; ++bit)
            if ((rw.write & (1u << bit)) != 0) owner[bit] = static_cast<int>(i);
    }
    // ---- ② 后向扫描（live = 块尾的 need_out；R 在 W 之后并：RMW 先读后写）----
    std::uint8_t live = need_out;
    for (std::size_t i = n; i-- > 0;) {
        const Insn& in = b.insns[i];
        const FlagsRW rw = flagsRWOf(in);
        std::uint8_t r = rw.read;
        // ★ C2-3/C2-4/C2-5：D closure 的 mid-block halt（div/idiv #DE、atomic 闸冷块、SSE 对齐
        //   失败冷块）会观察**完整 EFLAGS** ⇒ 该站点视为"读全部 6 位"；这只在 D 发射的专用活性表里
        //   打开（U / 旧体用原表，产物不变）。判据与发射侧同一份：`guestAtomicKindOf`。
        if (full_flag_observe && (in.op == Op::Div || in.op == Op::Idiv || guestAtomicKindOf(in, nullptr) || in.op == Op::Sse)) r = kAllBits;
        if (s.fuse_from[i] >= 0) r = 0;  // 融合读者**不**从 flags 槽读任何位（§2.5）
        std::uint8_t keep = 0;
        if (rw.barrier) {
            // ★ c2-lite：`lift_one` 不是"整字屏障"了 —— `read` 是**解释器真读**的位（⛔ 不按活性
            //   收紧：那些位可能决定非 flags 结果，例如 `setcc [mem]` 的条件、`rcr` 的 CF 输入）。
            //   条件写（`cmps/scas` 的 rep 计数 0、`shld/shrd` 的计数 0）⇒ 写可能不发生，
            //   于是**调用之后还活着**的那些 W 位必须原样穿过 ⇒ 它们的旧值要在调用前物化。
            //   其余 W 位（无条件写）调用后一定被解释器覆盖，不必物化；~W 的活位留在槽里即可
            //   （调用后只重置 W 位的槽，见 `emitLiftOne`）。
            if (rw.conditional) keep = static_cast<std::uint8_t>(live & rw.write);
            s.wr_mask[i] = static_cast<std::uint8_t>(r | keep);
            s.mat_mask[i] = static_cast<std::uint8_t>(r | keep);
        } else {
            // 条件写的 inline 写者（`shl …, cl` 等）：只读"活着的旧值"（emitShiftReg 用它 select）。
            if (rw.conditional) r = static_cast<std::uint8_t>(r & live);
            s.wr_mask[i] = static_cast<std::uint8_t>(live & rw.write);
        }
        live = static_cast<std::uint8_t>((live & ~rw.write) | r | keep);
    }
    s.live_in = live;
    return s;
}

// 块图上的 flags 活性（plan §1.4）：`needOut(B) = escape(B) ? ALL : ∪ needIn(succ)`、
// `needIn(B) = backScan(B, needOut(B)).live_in`，迭代到不动点（单调增 ⇒ 必收敛）。
bool computeFlagsLiveness(const std::vector<GenComponent>& comps,
                          const std::set<std::uint32_t>& entries,
                          std::map<std::uint32_t, BlockFlags>* out, GenEmitStats* stats,
                          std::string* err,
                          const std::set<std::uint32_t>* full_flag_observe_blocks = nullptr) {
    std::map<std::uint32_t, const GenBlock*> block_of;
    std::map<std::uint32_t, const GenComponent*> comp_of;
    for (const GenComponent& c : comps) {
        for (const auto& kv : c.blocks) {
            block_of[kv.first] = &kv.second;
            comp_of[kv.first] = &c;
        }
    }
    out->clear();
    std::map<std::uint32_t, std::vector<std::uint32_t>> succs;
    std::map<std::uint32_t, std::vector<std::uint32_t>> preds;
    // ---- ① escape 分类 + 已解析的静态后继（唯一来源：`genBlockEdges` + 坑①的补边）----
    for (const auto& kv : block_of) {
        const std::uint32_t ea = kv.first;
        const GenBlock& b = *kv.second;
        const GenComponent& comp = *comp_of.at(ea);
        BlockFlags f;
        std::vector<std::uint32_t> ss;
        bool esc = false;
        auto resolve = [&](std::uint32_t t, bool dynamic) {
            if (dynamic) {
                esc = true;  // 间接 jmp/call：目标运行期才知道
                ++stats->flags_escape_indirect;
                return;
            }
            const bool local = comp.blocks.count(t) != 0;
            const auto it = block_of.find(t);
            // 跨分量的边：目标必须是**入口 EA**（trampoline 才派发得到）⇒ 用它的 need_in。
            // 目标 ∉ 任何块（shim 桩 / 三个合成 EA / dropped 派生 leader / unbuildable 入口）
            // 或"有块但不是入口"（派发不出去 = 既有缺陷面）⇒ escape，并逐条计数（⛔ 不静默）。
            if (local || (it != block_of.end() && entries.count(t) != 0)) {
                ss.push_back(t);
                return;
            }
            esc = true;
            ++stats->flags_escape_no_block;
            ++stats->flags_edge_no_block;
        };
        if (!b.insns.empty()) {
            const Insn& last = b.insns.back();
            if (b.terminated && last.op == Op::Ret) {
                // `ret`：目标运行期才知道（保守版 = plan §1.4 的默认实现；S3-d 才收紧）。
                esc = true;
                ++stats->flags_escape_ret;
            } else {
                // ★ 坑①：`call` 有**两条** flags 后继 —— `genBlockEdges` 只给 resume（因为分区把
                //   call-resume 当软根）⇒ 被调方在这里自己补。⛔ 不改 `genBlockEdges`（分区依赖它）。
                //   ★ 补边时必须**自己**判"目标能不能静态知道"：`genBlockEdges` 对 `call` 只发 resume，
                //     **不发** `dynamic` 边（`dynamic` 只来自 `jmp reg/mem` 与 `ret`）⇒ `call reg/mem`
                //     若照抄"没有 dynamic 边"就会漏掉 escape（被调方的 need_in 未知 ⇒ 必须 ALL）。
                if (b.terminated && last.op == Op::Call) {
                    if (last.op0().kind == OpKind::Imm) resolve(genBranchTarget(last), /*dynamic=*/false);
                    else resolve(0, /*dynamic=*/true);  // 目标运行期才知道（reg/mem）⇒ escape
                }
                for (const GenEdge& e : genBlockEdges(b)) resolve(e.ea, e.dynamic);
            }
        }
        f.escape = esc;
        f.need_out = esc ? kAllBits : 0;
        succs[ea] = std::move(ss);
        for (std::uint32_t t : succs[ea]) preds[t].push_back(ea);
        (*out)[ea] = std::move(f);
    }
    // ---- ② 不动点（worklist；初值 ⊥ = 0，escape 固定 ALL，单调增 ⇒ 有限步到顶）----
    std::map<std::uint32_t, std::uint8_t> need_in;
    for (const auto& kv : *out) need_in[kv.first] = 0;
    std::vector<std::uint32_t> work;
    work.reserve(out->size());
    for (const auto& kv : *out) work.push_back(kv.first);
    std::size_t cursor = 0;
    std::size_t steps = 0;
    // 护栏（6 位 × 每块最多 6 次变化 ⇒ 16×(块+边)+64K 绰绰有余）。撞到 = 生成器内部不一致。
    std::size_t edge_count = 0;
    for (const auto& kv : succs) edge_count += kv.second.size();
    const std::size_t kMaxSteps = 16u * (out->size() + edge_count) + 65536u;
    while (cursor < work.size()) {
        if (++steps > kMaxSteps) {
            *err = "flags 活性不动点不收敛（worklist 超过护栏）";
            return false;
        }
        const std::uint32_t ea = work[cursor++];
        BlockFlags& f = (*out)[ea];
        std::uint8_t no = f.escape ? kAllBits : 0;
        for (const std::uint32_t t : succs[ea]) no = static_cast<std::uint8_t>(no | need_in.at(t));
        f.need_out = no;
        const BlockScan sc = backScanBlock(
            *block_of.at(ea), no,
            full_flag_observe_blocks != nullptr && full_flag_observe_blocks->count(ea) != 0);
        if (sc.live_in != need_in[ea]) {
            need_in[ea] = sc.live_in;
            for (const std::uint32_t p : preds[ea]) work.push_back(p);
        }
    }
    // ---- ③ 定型：按最终的 need_out 再扫一遍，存 wr_mask / mat_mask / fuse_from；并记生成期读数 ----
    for (auto& kv : *out) {
        BlockFlags& f = kv.second;
        const BlockScan sc = backScanBlock(
            *block_of.at(kv.first), f.need_out,
            full_flag_observe_blocks != nullptr && full_flag_observe_blocks->count(kv.first) != 0);
        f.need_in = need_in.at(kv.first);
        f.wr_mask = std::move(sc.wr_mask);
        f.mat_mask = std::move(sc.mat_mask);
        f.fuse_from = std::move(sc.fuse_from);
        ++stats->flags_blocks;
        if (f.escape) ++stats->flags_escape_blocks;
        if (f.need_in == kAllBits) ++stats->flags_need_in_all;
        if (f.need_out == kAllBits) ++stats->flags_need_out_all;
        bool any_write = false;
        for (const std::uint8_t m : f.wr_mask)
            if (m != 0) any_write = true;
        if (f.need_out == 0 && !any_write) ++stats->flags_zero_blocks;
        for (int bit = 0; bit < 6; ++bit)
            if ((f.need_out & (1u << bit)) != 0) ++stats->flags_tail_bits[bit];
    }
    return true;
}

// =====================================================================================
// region B（join/phi）的**静态影子分析** —— 块内位置模型
//
// 口径 = `.tmp/regionb-review/review.md`（独立复审；⛔ **不按 analysis.md 的原公式**）：
//   · `esc`（必须物化）= 反向 worklist 不动点。块内观察点 = **宿主调用 / 块中途停机**。
//     屏障块对前驱的贡献是 `(ALL & ~predef) | (esc[w] & ~def[w])`；一个块有多个观察点时取
//     **第一个**（`predef` 只含第一个观察点之前的整写 —— 取最后一个会把"第一个之后、最后一个
//     之前"的整写吞进 `predef`，从而**静默**漏掉第一个观察点要看的旧值）。
//     `stopped_mid` 也是块内观察点：它的**前驱**同样要被保护（`emitStop` 的 `syncBeforeHostCall`
//     只 flush 当前缓存，声明的终结符根本不可达）。
//   · `avail`（must 可用）= 正向 worklist ∩ 不动点。块中途的宿主调用 / 停机 ⇒ 出口只有
//     `postdef`（观察点**之后**才写的槽）；块中途的 `invalidateRegs()` 合并点同样 kill
//     （`rep/div/string/shld/cmpxchg/sse` 的缓存被清空 ⇒ 观察点之前的 def 不在出口缓存里；
//     C2-2 起 D 体的 shld/shift/cmpxchg/string-scas-cmps 站点在 invalidate 后立刻从 canonical
//     reload 9 槽，但本影子分析仍保守地按 kill 处理 —— 这是过近似，不是判据变更）。
//   · `pos` = 发射序（`comp_.blocks` 升序 = EA 升序）：前驱必须先发射，phi / seed 才拿得到值。
//   ⛔ 三个都是**整块图**不动点，不是按 EA 序单趟扫（后向边会漏）。
// =====================================================================================
struct GprInsnSite {
    bool host = false;        // 宿主调用：`syncBeforeHostCall()` 把 `%st` 交出去（读全部槽）
    bool stop = false;        // 块中途 `emitStop`（`lift_stop` 前 `syncBeforeHostCall()`）
    bool invalidate = false;  // 块中途 `invalidateRegs()`（缓存 + dirty 全清）
};

// =====================================================================================
// ★★ **观察面表（唯一来源）** ★★
//   规则：emitter 在一条指令里调了 `invalidateRegs()`（缓存被丢 ⇒ 内存必须是真值）、
//   `lift_stop()`（dump `cpu.r` / `%st` 现场）或**宿主调用**（`syncBeforeHostCall()` 把 `%st`
//   交出去）⇒ 这条指令就是块内观察点（`esc` 的 `obs_all` 语义：`ALL & ~predef` 必须物化）。
//   ★ 表旁边逐条给出 emitter 的调用点（行号会漂，按分支描述；⛔ 不按 op 名猜）：
//     · `guestAtomicKindOf` 命中的**原子形态** → `emitAtomicGate`：inline 闸 + 条件停机（块中途
//       停机 ⇒ 观察点）；U / 旧体条件分支到函数尾 `lift_stop(…, kLiftStopAtomic)`，C2-4 起
//       D closure 在 RMW 之前发 inline `emitProtoHaltExit(…, kLiftStopAtomic)`（`fault_commit` 不调）
//     · `gprX87HelperOp` → `emitX87HelperCall`：宿主 `@lift_x87_sem`（读整份 `%st`）
//     · `Call` → 宿主 `call` / shim / `lift_dyn`（continuation 的 `emitCallReturnCheck` invalidate）
//     · `Hlt/Int3/Int/Other/Invalid` → `emitStop`：`lift_stop`
//     · `Div/Idiv` → `emitDivIdiv`：`invalidateRegs()`；三条 `#DE` → U `lift_stop` / D closure 的
//       `emitProtoHaltExit`（inline `@lift_proto_stop`；C2-3）
//     · `Movs/Stos/Scas/Cmps` **+ rep** → `emitString`：`@lift_rep_bulk`（宿主）+ `invalidateRegs()`
//         ★ 非 rep 的单元素路径 emitter **不** invalidate ⇒ 不算观察面（旧实现是过度保守）
//     · 移位 / 循环移位 的 **mem 目的 + 寄存器计数** → `emitShiftReg`：`invalidateRegs()`
//         ★ imm 计数走 `emitShift` 的 `writeDest`，**不** invalidate ⇒ 不算
//         ★ C2-2 起 D 体：分支前 9 槽全量 spill → 合并点 invalidate → 立即 reload 9 槽
//     · `Shld/Shrd` 的 **mem 目的 + 寄存器计数** → `emitShldShrd`：`invalidateRegs()`（C2-2 同上）
//     · `Cmpxchg` 的 **mem 目的** → `emitCmpxchg`：`invalidateRegs()`（C2-2 同上；lock 仍由原子门拒）
//     · `Scas/Cmps` **+ rep** → `emitString`：循环前 9 槽 spill → 合并点 invalidate → reload（C2-2）
//     · `Sse` 的 `Movdqa/Movaps` + mem → `emitSse`：对齐时 `invalidateRegs()`，D closure 分支前
//       9 槽 spill → 合并点 invalidate → reload；不对齐 `sse_bad` → U `lift_stop` / D closure 的
//       `emitProtoHaltExit(kLiftStopSseAlign)`（C2-5）
//   ⛔ **新增 / 修改任何 `invalidateRegs()` / `lift_stop` / 宿主调用站点，必须同步改这张表**。
//   `gprSiteOf` 只做「表 → `GprInsnSite`」的映射，⛔ 不再另写一份镜像。
// =====================================================================================
bool insnInvalidatesRegs(const Insn& in) {
    switch (in.op) {
        case Op::Div:
        case Op::Idiv: return true;  // emitDivIdiv
        case Op::Movs:
        case Op::Stos:
        case Op::Scas:
        case Op::Cmps: return in.rep != 0;  // emitString：只有 rep 路径 invalidate
        case Op::Shl:
        case Op::Shr:
        case Op::Sar:
        case Op::Rol:
        case Op::Ror:
        case Op::Rcl:
        case Op::Rcr:
            // emitShift → emitShiftReg（只有寄存器计数）⇒ mem 目的 + 非 imm 计数
            return in.op0().kind == OpKind::Mem && in.op1().kind != OpKind::Imm;
        case Op::Shld:
        case Op::Shrd:
            return in.op0().kind == OpKind::Mem && in.op2().kind != OpKind::Imm;
        case Op::Cmpxchg: return in.op0().kind == OpKind::Mem;
        case Op::Sse:
            return (in.sse == SseOp::Movdqa || in.sse == SseOp::Movaps) &&
                   (in.op0().kind == OpKind::Mem || in.op1().kind == OpKind::Mem);
        default: return false;
    }
}

bool insnStopsMidBlock(const Insn& in) {
    if (in.op == Op::Hlt || in.op == Op::Int3 || in.op == Op::Int || in.op == Op::Other ||
        in.op == Op::Invalid)
        return true;  // emitStop
    if (in.op == Op::Div || in.op == Op::Idiv) return true;  // 三条 #DE → lift_stop
    if (in.op == Op::Sse)  // sse_bad → lift_stop
        return (in.sse == SseOp::Movdqa || in.sse == SseOp::Movaps) &&
               (in.op0().kind == OpKind::Mem || in.op1().kind == OpKind::Mem);
    // ★ 2026-12-04：原子 RMW 的 C2 闸是**块中途的条件停机**（gate 不成立 ⇒ U / 旧体函数尾
    //   `lift_stop(kLiftStopAtomic)`；C2-4 起 D closure 走 inline `emitProtoHaltExit`）⇒ 它是观察点。
    //   判据必须与发射侧同一份：`guestAtomicKindOf`。
    if (guestAtomicKindOf(in, nullptr)) return true;
    return false;
}

bool insnHostCall(const Insn& in) {
    if (gprX87HelperOp(in.op)) return true;               // @lift_x87_sem
    if (in.op == Op::Call) return true;                   // 宿主 call / shim / lift_dyn
    if (in.rep != 0 && (in.op == Op::Movs || in.op == Op::Stos || in.op == Op::Scas ||
                        in.op == Op::Cmps))
        return true;  // @lift_rep_bulk（宿主直接读写 cpu.r[]，= `%st` 指向的那块内存）
    return false;
}

bool isObservationPoint(const Insn& in) {
    return insnHostCall(in) || insnInvalidatesRegs(in) || insnStopsMidBlock(in);
}

GprInsnSite gprSiteOf(const Insn& in) {
    GprInsnSite s;
    // 观察面 ⇒ esc 的 `obs_all`（`%st` 必须是真值）。
    s.host = isObservationPoint(in);
    s.stop = insnStopsMidBlock(in);
    // postdef / exit_cache 只需要知道"缓存被丢"；宿主调用已由 host 覆盖 obs_kill。
    s.invalidate = insnInvalidatesRegs(in);
    return s;
}

// 每块的块内位置模型 + 两个整图不动点的结果（`--gpr-ssa-join-stats` 的影子；未来 B 的发射共用）。
struct GprBlockFlow {
    std::uint8_t use = 0;     // 块内 upward-exposed 读（`gprRWOf` 的**过**近似读）
    std::uint8_t def = 0;     // 块内**无条件 32 位整写**（`gprRWOf` 的 `write`；Phase 0.5 加严后
                              // 仍是欠近似：div/串操作/条件写/partial 写都不在里面）
    std::uint8_t predef = 0;  // 第一个"读全部"观察点（宿主调用/块中途停机）之前的整写
    std::uint8_t postdef = 0; // 最后一个 avail-kill 点（宿主调用/停机/invalidateRegs）之后的整写
    // ★ 复审 blocker（`def` 的位置语义）：块内**某次读发生在第一个 avail-kill 之后、且此前没有
    //   完整 32 位整写** ⇒ 这次读要从 `%st` 读源值（seed 已经不在缓存里了）⇒ `def[t]` 再真也
    //   **不能**证明源 store 可删。
    //   例（probe3 Case E）：`cmpxchg [ecx],edx`（invalidate）; `add ebx,1`（先读旧 EBX）——
    //   `def[Q]`/`postdef[Q]` 都含 EBX，旧 `def` 判据会放行；`needs_mem` 会 deny。
    std::uint8_t needs_mem = 0;
    std::uint8_t esc = 0;     // 必须物化（这些槽的块出口 store 删不得）
    // ★ B Phase 1 的**净删除**判据（最大不动点）：这个槽的值在本块出口被抑制后，**沿 live_true
    //   的 seed 链**能一路走到"后继自己整写"或"不再是 live"而**不需要在别处补一条 store**。
    //   没有这条，被抑制的 store 会在下游 join/不可 seed 的出口**物化**（搬一条 store，净不减少），
    //   甚至沿两条分支各物化一次（菱形 1→2）。
    std::uint8_t free = 0;
    std::uint8_t avail = 0;   // 块入口处"每个前驱的出口缓存都供得上"的槽（单前驱=seed / 多前驱=phi）
    bool escape = false;      // 终结符把 `%st` 交给 region 外（ret/call/间接/非内部目标/停机面）
    bool escape_term = false; // 终结符本身交出控制（ret/call/间接/停机/trap）⇒ `esc = ALL`
    bool stopped_mid = false; // 块中途停机（`emitStop` 之后本块不再发指令）
    bool obs_all = false;     // 有"读全部"的观察点（宿主调用 / 块中途停机）
    bool obs_kill = false;    // 有 avail kill 点（宿主调用 / 停机 / invalidateRegs 合并点）
    bool reach = false;       // 从本分量 `entries` 沿本地静态边可达
    std::uint8_t live_true = 0;  // **真** live_in（不把入口块种成 ALL；只给 boundary 后继用）
    std::vector<std::uint32_t> succs;           // **内部可直连**后继（与 `computeGprLiveness` 同源）
    std::vector<std::uint32_t> boundary_succs;  // 静态本地、但不是内部可直连（入口/钩子/…）
};
struct GprJoinFlow {
    std::map<std::uint32_t, GprBlockFlow> blocks;
};

// =====================================================================================
// GPR 块级活性（`--gpr-live-flush` / `--gpr-live-stats`）：`live_in(B)` 的 bit i = 槽 i 的
// **块入口值**在 B 里还活着（或沿后继闭包可能被观察）。⛔ 数据源 = `comp_.blocks` 的 `Insn`
// + `gprRWOf`（⛔ 不从 `.ll` 文本反推；文本只当 §2.4 的独立校验器）。
//
// 边界（§4，全部 seed 成 ALL）：
//   · 入口块（component 根 / call resume / D21 跳表 case）的 `live_in` **固定 0xFF** —— 它们可以
//     被 dispatcher 从 `%st` 直接进入（§4-1/2/3）；★ 这里的 `entries` 参数必须是**派发入口集**
//     （`components` 的 `entries` 并集，含 D21），⛔ 不是 `all_entries`（后者故意不含 D21）；
//   · 任何"不可直连 / 不可过滤"的后继（跨分量 / 入口 / 钩子 / dropped / intrinsic 根 / shim 桩 /
//     `ret` / 间接 `jmp`/`call` / 停机面）⇒ 该块 `live_out = 0xFF`（§4-4/5/6/7/9/10/11）。
//   ⇒ 这两条合起来保证"被过滤的槽在目标块（及后继闭包）里一定先被整写"。
bool gprInternalTarget(const GenComponent& comp, std::uint32_t t,
                       const std::set<std::uint32_t>& entries,
                       const std::set<std::uint32_t>& dropped, const GenStructure& structure) {
    if (!structure.enabled) return false;                       // §4-11（--no-s7 ⇒ 没有内部直连）
    if (comp.blocks.count(t) == 0) return false;                // §4-3 其它分量 / dispatcher
    if (entries.count(t) != 0) return false;                    // §4-1/2 多入口 / switch case
    if (dropped.count(t) != 0) return false;                    // §4-11 dropped
    if (structure.hook_eas.count(t) != 0) return false;         // §4-4/11 宿主钩子（派发边界）
    if (structure.intrinsic_roots.count(t) != 0) return false;  // §4-10 intrinsic 根
    if (structure.shim_begin != structure.shim_end && t >= structure.shim_begin &&
        t < structure.shim_end)
        return false;                                           // §4-8 shim 桩 / 回调续延
    return true;
}

// ★ C2-x87（verifier 根因）：发射器遇到停机类指令（`Hlt/Int3/Int/Other/Invalid`）会 `emitStop`
//   就地收尾（D closure 是 `emitProtoStop` 的 `ret`；U 体是 `@lift_stop` + `ret`），**不会**
//   再发声明后继边。`genBlockEdges` 只看块尾控制流 ⇒ 含停机 op 的块（即使块尾声明了
//   jmp / fallthrough）不向 SSA 图贡献边；`preds_`/`succs_` 必须与发射器一致。
//   判据只有这一份（S3 候选扫描 / buildSsaGraph 共用；⛔ 不要各处各写一份停机 op 列表）。
static bool blockHasStopOp(const GenBlock& block) {
    for (const Insn& in : block.insns) {
        switch (in.op) {
            case Op::Hlt:
            case Op::Int3:
            case Op::Int:
            case Op::Other:
            case Op::Invalid:
                return true;
            default:
                break;
        }
    }
    return false;
}

bool computeGprLiveness(const std::vector<GenComponent>& comps,
                        const std::set<std::uint32_t>& entries,
                        const std::set<std::uint32_t>& dropped, const GenStructure& structure,
                        std::map<std::uint32_t, std::uint8_t>* out, GprJoinFlow* join,
                        bool allow_phi, std::string* err) {
    std::map<std::uint32_t, const GenBlock*> block_of;
    std::map<std::uint32_t, const GenComponent*> comp_of;
    for (const GenComponent& c : comps) {
        for (const auto& kv : c.blocks) {
            block_of[kv.first] = &kv.second;
            comp_of[kv.first] = &c;
        }
    }
    out->clear();
    std::map<std::uint32_t, std::uint8_t> use, def;
    std::map<std::uint32_t, std::vector<std::uint32_t>> succs, preds;
    std::map<std::uint32_t, bool> escape;
    for (const auto& kv : block_of) {
        const std::uint32_t ea = kv.first;
        const GenBlock& b = *kv.second;
        const GenComponent& comp = *comp_of.at(ea);
        // ---- use / def（按**指令顺序**；partial 写是 read，然后才轮到 write）----
        // ★ 同时算块内位置模型（region B 的 `esc`/`avail` 用；`--gpr-ssa-join-stats`）：
        //   · `predef` = **第一个**"读全部"观察点之前的整写（多个观察点取第一个：取最后一个会把
        //     "第一个之后、最后一个之前"的整写吞进来 ⇒ 静默漏掉第一个观察点要看的旧值）；
        //   · `postdef` = **最后一个** avail-kill 点之后的整写（屏障/停机/invalidate 都清缓存）；
        //   · `obs_all` / `obs_kill` 分别是这两类观察点的存在性。
        std::uint8_t u = 0, d = 0, wrote = 0;
        std::uint8_t predef = 0, postdef = 0;
        std::uint8_t needs_mem = 0;
        bool killed = false;
        bool seen_obs_all = false, obs_all = false, obs_kill = false;
        for (std::size_t ii = 0; ii < b.insns.size(); ++ii) {
            const Insn& in = b.insns[ii];
            const GprRW rw = gprRWOf(in);
            // ★ 块出口 flush 发生在**终结指令之前** ⇒ 终结指令自己的观察点不算进本块的
            //   `predef`/`postdef`（它不会改变"出口缓存里有什么"）。`use`/`def` 照旧吃它
            //   （`call` 的 read=ALL 是 reader_ok 的输入）。
            const bool is_term = b.terminated && (ii + 1 == b.insns.size());
            const GprInsnSite site = is_term ? GprInsnSite{} : gprSiteOf(in);
            // ★ 位置语义：先看这条指令的**读**（在它的 flush/invalidate 之前）。若缓存已经被
            //   前面的 kill 清掉、且这个槽在此之前没有整写 ⇒ 这次读要从 `%st` 读源值。
            if (killed) needs_mem = static_cast<std::uint8_t>(needs_mem | (rw.read & ~wrote & 0xFFu));
            if (site.host && !seen_obs_all) {
                predef = wrote;  // 第一个观察点之前已经整写过的槽
                seen_obs_all = true;
                obs_all = true;
            }
            if (site.host || site.invalidate) {
                // avail kill：从这里之后缓存里只剩"之后才写"的槽（观察点自己这条指令的写算之后）。
                postdef = 0;
                obs_kill = true;
                killed = true;  // 对**后续**指令的"读"而言，缓存已经没了
            }
            u = static_cast<std::uint8_t>(u | (rw.read & ~wrote));
            wrote = static_cast<std::uint8_t>(wrote | rw.write);
            d = static_cast<std::uint8_t>(d | rw.write);
            postdef = static_cast<std::uint8_t>(postdef | rw.write);
        }
        use[ea] = u;
        def[ea] = d;
        // ---- 静态后继（唯一来源 = 发射器同一条判据：块最后一条指令 + 块图）----
        // ★ `esc`（活性口径）= 任一后继不可过滤 / 终结符交出控制（与改动前逐字相同，S1 的合同不动）。
        // ★ `escape_term` / `boundary_succs` 只服务 region B 的 `esc`（**逐 slot**，不是整块 0xFF）：
        //   · 终结符本身交出控制（ret/call/间接/停机/trap）⇒ `esc = ALL`；
        //   · 静态本地后继但不可直连（入口/钩子/intrinsic/dropped/shim）⇒ 用目标的**真** live_in
        //     （复审 §1.2 的 `e = live_in[w]`），⛔ 不沿用 S1 的整条 0xFF；
        //   · 目标不在任何块（跨分量 / shim 桩 / dropped）⇒ 状态未知 ⇒ 保守 ALL。
        bool esc = false;
        bool escape_term = false;
        std::vector<std::uint32_t> ss;
        std::vector<std::uint32_t> bss;
        auto resolve = [&](std::uint32_t t, bool dynamic) {
            if (dynamic) {
                esc = true;  // 目标运行期才知道（间接 jmp/call / ret）
                escape_term = true;
                return;
            }
            if (!gprInternalTarget(comp, t, entries, dropped, structure)) {
                esc = true;  // 不可直连 / 不可过滤 ⇒ 目标入口状态未知
                if (block_of.count(t) != 0) bss.push_back(t);
                else escape_term = true;
                return;
            }
            ss.push_back(t);
        };
        if (b.insns.empty()) {
            esc = true;
            escape_term = true;
        } else if (blockHasStopOp(b)) {
            // ★ C2-x87（verifier 根因）：含停机 op 的块（含块尾 `Other`/`Invalid`）在发射器里
            //   `emitStop` 早退，不再发声明后继边 ⇒ 与 genBlockEdges / buildSsaGraph 同源。
            esc = true;
            escape_term = true;
        } else if (!b.terminated) {
            resolve(b.insns.back().ea + b.insns.back().length, /*dynamic=*/false);
        } else {
            const Insn& last = b.insns.back();
            switch (last.op) {
                case Op::Call:
                    // 被调方 / resume 都从 `%st` 进；宿主调用本身读全部 GPR。
                    esc = true;
                    escape_term = true;
                    break;
                case Op::Ret:
                    esc = true;  // §4-6（目标运行期才知道）
                    escape_term = true;
                    break;
                case Op::Jmp:
                    if (last.op0().kind == OpKind::Imm) resolve(genBranchTarget(last), false);
                    else {
                        esc = true;  // §4-9 间接控制流
                        escape_term = true;
                    }
                    break;
                case Op::Jcc:
                    resolve(genBranchTarget(last), false);
                    resolve(last.ea + last.length, false);
                    break;
                default:
                    esc = true;  // §4-10 停机面 / trap
                    escape_term = true;
                    break;
            }
        }
        // `stopped_mid`：**非末条**出现停机类 ⇒ `emitStop` 提前 `ret`（与 `buildSsaGraph` 同一判据）。
        bool stopped_mid = false;
        for (std::size_t i = 0; i + 1 < b.insns.size(); ++i) {
            const Op op = b.insns[i].op;
            if (op == Op::Hlt || op == Op::Int3 || op == Op::Int || op == Op::Other ||
                op == Op::Invalid) {
                stopped_mid = true;
                break;
            }
        }
        escape[ea] = esc;
        succs[ea] = std::move(ss);
        if (join != nullptr) {
            GprBlockFlow& jb = join->blocks[ea];
            jb.use = u;
            jb.def = d;
            jb.predef = predef;
            jb.postdef = postdef;
            jb.needs_mem = needs_mem;
            jb.escape = esc;
            jb.escape_term = escape_term;
            jb.stopped_mid = stopped_mid;
            jb.obs_all = obs_all;
            jb.obs_kill = obs_kill;
            jb.succs = succs[ea];
            jb.boundary_succs = std::move(bss);
        }
        for (const std::uint32_t t : succs[ea]) preds[t].push_back(ea);
    }
    // ---- 不动点（单调增 ⇒ 必收敛；入口块固定 ALL）----
    std::map<std::uint32_t, std::uint8_t> live_in;
    for (const auto& kv : block_of) live_in[kv.first] = 0;
    for (const auto& kv : block_of)
        if (entries.count(kv.first) != 0) live_in[kv.first] = 0xFFu;
    std::vector<std::uint32_t> work;
    work.reserve(block_of.size());
    for (const auto& kv : block_of) work.push_back(kv.first);
    std::size_t cursor = 0, steps = 0;
    std::size_t edge_count = 0;
    for (const auto& kv : succs) edge_count += kv.second.size();
    const std::size_t kMaxSteps = 16u * (block_of.size() + edge_count) + 65536u;
    while (cursor < work.size()) {
        if (++steps > kMaxSteps) {
            *err = "GPR 活性不动点不收敛（worklist 超过护栏）";
            return false;
        }
        const std::uint32_t ea = work[cursor++];
        std::uint8_t lo = 0;
        if (escape[ea]) {
            lo = 0xFFu;
        } else {
            for (const std::uint32_t t : succs[ea])
                lo = static_cast<std::uint8_t>(lo | live_in.at(t));
        }
        const std::uint8_t li =
            entries.count(ea) != 0
                ? 0xFFu
                : static_cast<std::uint8_t>(use[ea] | (lo & static_cast<std::uint8_t>(~def[ea])));
        if (li != live_in[ea]) {
            live_in[ea] = li;
            for (const std::uint32_t p : preds[ea]) work.push_back(p);
        }
    }
    // =================================================================================
    // region B 的两个整图不动点（`--gpr-ssa-join-stats` 的影子；未来 B 的发射共用）
    // ⛔ 不是按 EA 序单趟：后向边会漏。`avail` 是 must（从 ALL 往下 ∩），`esc` 是 must
    //    （从 0 往上 ∪）；两者都单调 ⇒ 必收敛。
    // =================================================================================
    if (join != nullptr) {
        // ---- 可达性：每个分量从自己的 `entries` 沿**本地**静态边 BFS（与 `buildSsaGraph` 同形）----
        std::map<std::uint32_t, std::set<std::uint32_t>> local;
        for (const auto& kv : block_of) {
            const auto cit = comp_of.find(kv.first);
            if (cit == comp_of.end()) continue;
            // ★ C2-x87：含停机 op 的块不发声明边（与 buildSsaGraph / 发射器同源）。
            if (blockHasStopOp(*kv.second)) continue;
            for (const GenEdge& e : genBlockEdges(*kv.second)) {
                if (e.dynamic) continue;
                if (cit->second->blocks.count(e.ea) == 0) continue;
                local[kv.first].insert(e.ea);
            }
        }
        for (const GenComponent& c : comps) {
            std::vector<std::uint32_t> stack;
            for (const std::uint32_t e : c.entries)
                if (c.blocks.count(e) != 0) {
                    join->blocks[e].reach = true;
                    stack.push_back(e);
                }
            while (!stack.empty()) {
                const std::uint32_t v = stack.back();
                stack.pop_back();
                for (const std::uint32_t w : local[v])
                    if (!join->blocks[w].reach) {
                        join->blocks[w].reach = true;
                        stack.push_back(w);
                    }
            }
        }
        auto internal_enterable = [&](std::uint32_t ea) {
            const auto cit = comp_of.find(ea);
            if (cit == comp_of.end()) return false;
            const auto bit = join->blocks.find(ea);
            if (bit == join->blocks.end() || !bit->second.reach) return false;
            return gprInternalTarget(*cit->second, ea, entries, dropped, structure);
        };
        std::map<std::uint32_t, std::vector<std::uint32_t>> jpreds;
        for (const auto& kv : join->blocks)
            for (const std::uint32_t t : kv.second.succs) jpreds[t].push_back(kv.first);
        // ★ B Phase 1 的 join 判据必须与发射器的 `preds_` **同一份**（= `genBlockEdges` 的
        //   **全部**静态本地边，含入口/钩子/dropped 等不可直连目标；去重后按 distinct 块）。
        //   ⛔ 不能用 `jpreds`（它只含"内部可直连"边）：边界目标的静态前驱数会被低估，
        //   `free` 会放过一条"下游立刻在 join 处物化"的 store（净 0 / 菱形 +1）。
        std::map<std::uint32_t, std::set<std::uint32_t>> static_preds;
        for (const GenComponent& c : comps)
            for (const auto& kv : c.blocks) {
                // ★ C2-x87：含停机 op 的块不发声明边（与 buildSsaGraph / 发射器同源）。
                if (blockHasStopOp(kv.second)) continue;
                for (const GenEdge& e : genBlockEdges(kv.second)) {
                    if (e.dynamic) continue;
                    if (c.blocks.count(e.ea) == 0) continue;
                    static_preds[e.ea].insert(kv.first);
                }
            }
        auto singlePredOf = [&](std::uint32_t t, std::uint32_t p) {
            const auto it2 = static_preds.find(t);
            return it2 != static_preds.end() && it2->second.size() == 1 &&
                   *it2->second.begin() == p;
        };
        const std::size_t kJoinCap =
            64u * (join->blocks.size() + 1u) + 65536u;

        // ---- 真 live_in（**不**把入口块种成 ALL）：给 boundary 后继用 ----
        //   复审 §1.2 的 `e = live_in[w]`：入口 / 钩子 / intrinsic / dropped 这类"不能被 seed/phi
        //   的目标"只按**它自己会不会先读**这个槽决定要不要保留上游 store（⛔ 不是整条 0xFF）。
        {
            std::vector<std::uint32_t> wl;
            wl.reserve(block_of.size());
            for (const auto& kv : block_of) wl.push_back(kv.first);
            std::size_t cur = 0, steps2 = 0;
            while (cur < wl.size()) {
                if (++steps2 > kMaxSteps) {
                    *err = "GPR join live_in(真) 不动点不收敛（超过护栏）";
                    return false;
                }
                const std::uint32_t ea = wl[cur++];
                std::uint8_t lo = 0;
                if (escape[ea]) {
                    lo = 0xFFu;
                } else {
                    for (const std::uint32_t t : succs[ea])
                        lo = static_cast<std::uint8_t>(lo | join->blocks.at(t).live_true);
                }
                const std::uint8_t li =
                    static_cast<std::uint8_t>(use[ea] | (lo & static_cast<std::uint8_t>(~def[ea])));
                if (li != join->blocks[ea].live_true) {
                    join->blocks[ea].live_true = li;
                    for (const std::uint32_t p : preds[ea]) wl.push_back(p);
                }
            }
        }

        // ---- Phase 2 的**下近似**入口/出口缓存模型（只有 `allow_phi` 用）----
        //   ⛔ 不能拿 `avail` 直接当"前驱出口缓存"来推 phi：`avail` 是**潜力**（多前驱块在 A-only
        //   里既不 seed 也不发 phi，入口缓存实际是空；单前驱块也可能被 `cacheFreeCore` 的边界 deny
        //   挡住）。真闭包实测（`bb_40E976 slot 4 from bb_40E936`）就是这条：静态说供得上、发射器
        //   快照是空 ⇒ 硬错。这里按**发射器真正能保证**的集合做下近似：
        //     entry(p) = 唯一前驱 q 可 seed 时的 exit(q)，否则 0
        //     exit(p)  = stopped_mid ? 0 : obs_kill ? postdef : (entry(p) | def(p))
        //   `use` **不能**进：`gprRWOf` 的 read 是保守过近似（例：2 操作数 `imul` 也把
        //   EAX/EDX 记成读），发射器并不会因此 `loadReg`，`reg_cache_` 里没有名字（真闭包实测：
        //   `bb_40F905` 的 `use` 含 EDX，但它的 IR 一个 EDX 字节都没读）。
        //   ⇒ `exit_g(p) ⊆ 实际出口快照`（归纳：seed 只复制非空槽、`def` 都是发射器真的写进
        //     `reg_cache_` 的槽），因此 "`avail[t]` 有 bit ⇒ 每个前驱的快照都有该名字"是结构保证，
        //     发射期硬检查只是兜底。
        //   ⛔ 多前驱块的 phi 值**不**计入 `exit_g`（那正是"潜力 vs 已决定"的分界；穿过 join 的
        //     carry 由 `free` 的链条件自己表达，见下）。
        std::map<std::uint32_t, std::uint8_t> entry_g, exit_g;
        if (allow_phi) {
            auto seedPredOf = [&](std::uint32_t p) -> std::uint32_t {
                if (!internal_enterable(p)) return 0;
                const auto pc = comp_of.find(p);
                if (pc == comp_of.end() || pc->second->root == p) return 0;  // A 的 #1
                const auto pit2 = static_preds.find(p);
                if (pit2 == static_preds.end() || pit2->second.size() != 1) return 0;
                const std::uint32_t q = *pit2->second.begin();
                if (!(q < p)) return 0;                       // A 的 #13（发射序）
                const auto qit = join->blocks.find(q);
                if (qit == join->blocks.end() || qit->second.stopped_mid) return 0;  // A 的 #15
                // ⛔ 不核前驱 q 的"可直连"身份：A 的 `cacheFreeCore` 只核**目标** p 的边界 deny，
                //   前驱即使自己是 root / 入口，它的出口快照也已经拍过、可以拿来 seed。
                return q;
            };
            for (auto& kv : join->blocks) {  // `std::map` 升序 ⇒ 前驱 q < p 的 exit_g 已算
                const std::uint32_t ea = kv.first;
                const GprBlockFlow& bf = kv.second;
                const std::uint32_t q = seedPredOf(ea);
                const std::uint8_t e =
                    (q != 0 && exit_g.count(q) != 0) ? exit_g.at(q) : static_cast<std::uint8_t>(0u);
                entry_g[ea] = e;
                exit_g[ea] = bf.stopped_mid
                                 ? 0u
                                 : (bf.obs_kill
                                        ? bf.postdef
                                        : static_cast<std::uint8_t>(e | bf.def));
            }
        }

        // ---- avail：块入口处"每个前驱的出口缓存都供得上这个槽" ----
        for (auto& kv : join->blocks)
            kv.second.avail = internal_enterable(kv.first) ? 0xFFu : 0u;
        bool changed = true;
        std::size_t it = 0;
        while (changed) {
            if (++it > kJoinCap) {
                *err = "GPR join avail 不动点不收敛（超过护栏）";
                return false;
            }
            changed = false;
            for (auto& kv : join->blocks) {
                const std::uint32_t ea = kv.first;
                if (!internal_enterable(ea)) {
                    if (kv.second.avail != 0) {
                        kv.second.avail = 0;
                        changed = true;
                    }
                    continue;
                }
                const auto pit = jpreds.find(ea);
                std::uint8_t nv = 0xFFu;
                if (pit == jpreds.end() || pit->second.empty()) {
                    nv = 0;
                } else if (allow_phi) {
                    // Phase 2：单前驱 = A 的 seed（`entry_g` 已含发射序 / 边界 deny）；
                    // 多前驱 = phi 的**潜力**（∩ 前驱的保证出口缓存 + 发射序 + all-clean deny）。
                    if (pit->second.size() == 1) {
                        nv = entry_g.at(ea);
                    } else {
                        for (const std::uint32_t p : pit->second)
                            nv = static_cast<std::uint8_t>(nv & exit_g.at(p));
                        for (const std::uint32_t p : pit->second)
                            if (!(p < ea)) {
                                nv = 0;
                                break;
                            }
                        std::uint8_t phi_mask = 0;
                        for (const std::uint32_t p : pit->second)
                            phi_mask = static_cast<std::uint8_t>(phi_mask | join->blocks.at(p).def);
                        nv = static_cast<std::uint8_t>(nv & phi_mask);
                    }
                } else {
                    for (const std::uint32_t p : pit->second) {
                        const GprBlockFlow& pf = join->blocks.at(p);
                        // 块中途屏障 / 停机 ⇒ 出口只有 `postdef`（观察点之后才写的槽）；
                        // 块中途 invalidateRegs ⇒ 同样只剩 `postdef`；前驱中途停机 ⇒ 这条边不可达。
                        const std::uint8_t pv =
                            pf.stopped_mid
                                ? 0u
                                : (pf.obs_kill ? pf.postdef
                                               : static_cast<std::uint8_t>(pf.avail | pf.def));
                        nv = static_cast<std::uint8_t>(nv & pv);
                    }
                    for (const std::uint32_t p : pit->second)
                        if (!(p < ea)) {  // `pos`：前驱必须先发射（A 的 #13 的多前驱推广）
                            nv = 0;
                            break;
                        }
                    if (pit->second.size() > 1) {
                        // all-clean join：所有前驱都没"确定写过"这个槽 ⇒ 按设计**不发 phi**
                        // ⇒ 目标入口缓存为空。这里**静态 deny**（⛔ 不留成运行期硬错）。
                        std::uint8_t phi_mask = 0;
                        for (const std::uint32_t p : pit->second)
                            phi_mask = static_cast<std::uint8_t>(phi_mask | join->blocks.at(p).def);
                        nv = static_cast<std::uint8_t>(nv & phi_mask);
                    }
                }
                if (nv != kv.second.avail) {
                    kv.second.avail = nv;
                    changed = true;
                }
            }
        }

        // ---- esc：这个槽的值**必须**在块出口之前物化到 `%st` ----
        for (auto& kv : join->blocks) {
            GprBlockFlow& bf = kv.second;
            bf.esc = bf.stopped_mid ? 0u : (bf.escape_term ? 0xFFu : 0u);
        }
        changed = true;
        it = 0;
        while (changed) {
            if (++it > kJoinCap) {
                *err = "GPR join esc 不动点不收敛（超过护栏）";
                return false;
            }
            changed = false;
            for (auto& kv : join->blocks) {
                GprBlockFlow& bf = kv.second;
                if (bf.escape_term || bf.stopped_mid) continue;  // 固定点
                std::uint8_t nv = 0;
                for (const std::uint32_t w : bf.succs) {
                    const GprBlockFlow& wf = join->blocks.at(w);
                    // 后继出口要的（被它自己整写覆盖的部分不必由本块承担）
                    std::uint8_t e = static_cast<std::uint8_t>(wf.esc & ~wf.def);
                    // 块内观察点：第一个宿主调用/停机之前的旧值必须已经在 `%st` 里
                    if (wf.obs_all) e = static_cast<std::uint8_t>(e | (0xFFu & ~wf.predef));
                    nv = static_cast<std::uint8_t>(nv | e);
                }
                // 不可 seed/phi 的后继（入口 / 钩子 / intrinsic / dropped）：按它**自己**的
                // 真 live_in 逐槽判断（复审 §1.2 的 `e = live_in[w]`）。
                for (const std::uint32_t w : bf.boundary_succs) {
                    const auto wit = join->blocks.find(w);
                    if (wit == join->blocks.end()) {  // 目标不在块里（跨分量 / shim 桩）：保守 ALL
                        nv = 0xFFu;
                        break;
                    }
                    nv = static_cast<std::uint8_t>(nv | wit->second.live_true);
                }
                if (nv != bf.esc) {
                    bf.esc = nv;
                    changed = true;
                }
            }
        }

        // ---- free：B Phase 1 的净删除判据（**最大**不动点，从"esc 之外全允许"往下收） ----
        //   对每个块 b 与槽 s：
        //     free(b,s) = s ∉ esc[b]
        //       ∧ **b 的每个出口目标都只有唯一静态前驱**（Phase 1：多前驱 = join ⇒ 不落 phi）
        //       ∧ ∀ 后继 t（本块图的内部可直连边）:
        //           s ∉ live_true[t]                     // 目标不需要这个值 ⇒ 可以就地丢
        //           ∨ ( seedable(b,t)                    // 目标能从 b 的 seed 拿值（单前驱 + 发射序）
        //               ∧ ( s ∈ def[t]                   // 目标自己整写 ⇒ 它本来就有 store
        //                   ∨ ( s ∈ exit_cache(t)        // 目标出口缓存里**还有**这个值
        //                       ∧ free(t,s) ) ) )        // 并且目标出口也能继续"只传不写"
        //   ★ `exit_cache(t) = obs_kill ? postdef : (avail|def)`（与 `avail` 不动点同一口径）。
        //     ⛔ 缺这一条就是复审 blocker：`t` 的块内 **`invalidateRegs`**（div / mem-shift /
        //     shld / cmpxchg / SSE-align / 非 rep 串）不是 host、不进 `esc`；clean seed 的值既不在
        //     `%st`、也不在 `t` 的出口快照 ⇒ `t` 的后继 load 读到旧值（静默错）。
        //   ★ `def[t]` 单独就够：`t` 自己的 store 在 OFF 里存在于**某次 flush**（块出口，或屏障前的
        //     `flushRegs`）；B 只抑制块出口 flush，不会删它 ⇒ 下游从 `%st` 读得到。
        //   ★ Phase 2（`allow_phi`）：多前驱后继不再一票否决 —— 只要 `avail[t]` 有位（每个前驱出口
        //     缓存都供得上 + 全部前驱已发射 + ≥1 前驱确定写过），join 入口的 phi 就接得住这个值。
        //     `allow_phi=false` 时**保留** Phase 1 的 `allTargetsSinglePred` 前置与旧的 `seedable`：
        //     `--no-gpr-ssa-phi` 必须与 Phase 1 逐字节相同（历史读数可复现）。
        auto allTargetsSinglePred = [&](const GprBlockFlow& bf) {
            for (const std::uint32_t t : bf.succs) {
                const auto pit = static_preds.find(t);
                if (pit != static_preds.end() && pit->second.size() > 1) return false;
            }
            for (const std::uint32_t t : bf.boundary_succs) {
                const auto pit = static_preds.find(t);
                if (pit != static_preds.end() && pit->second.size() > 1) return false;
            }
            return true;
        };
        auto freeBase = [&](const GprBlockFlow& bf) -> std::uint8_t {
            if (bf.stopped_mid) return 0u;
            if (!allow_phi) {
                return allTargetsSinglePred(bf) ? static_cast<std::uint8_t>(~bf.esc & 0xFFu) : 0u;
            }
            return static_cast<std::uint8_t>(~bf.esc & 0xFFu);
        };
        // Phase 1 的链条件口径（`--no-gpr-ssa-phi` 必须逐字节复现 Phase 1；Phase 2 的
        // phi 目标走上面的 `!obs_kill && free(t,s)`，不需要这里的出口缓存模型）。
        auto exitCacheOf = [](const GprBlockFlow& tf) -> std::uint8_t {
            if (tf.stopped_mid) return 0;
            return tf.obs_kill ? tf.postdef : static_cast<std::uint8_t>(tf.avail | tf.def);
        };
        for (auto& kv : join->blocks) kv.second.free = freeBase(kv.second);
        changed = true;
        it = 0;
        while (changed) {
            if (++it > kJoinCap) {
                *err = "GPR join free 不动点不收敛（超过护栏）";
                return false;
            }
            changed = false;
            for (auto& kv : join->blocks) {
                GprBlockFlow& bf = kv.second;
                const std::uint32_t b = kv.first;
                std::uint8_t nv = freeBase(bf);
                for (int s = 0; s < 8 && nv != 0; ++s) {
                    const std::uint8_t sbit = static_cast<std::uint8_t>(1u << s);
                    if ((nv & sbit) == 0) continue;
                    for (const std::uint32_t t : bf.succs) {
                        const GprBlockFlow& tf = join->blocks.at(t);
                        if ((tf.live_true & sbit) == 0) continue;  // 目标不需要它
                        const bool seedable = singlePredOf(t, b) && (b < t);
                        // ★ Phase 2：多前驱目标由 `avail` 判（= 每个前驱出口都有 s + ∀p<t + ≥1 def）。
                        const auto spi = static_preds.find(t);
                        const bool phiable =
                            allow_phi && spi != static_preds.end() && spi->second.size() > 1 &&
                            (join->blocks.at(t).avail & sbit) != 0;
                        if (!seedable && !phiable) {
                            nv = static_cast<std::uint8_t>(nv & ~sbit);
                            break;
                        }
                        // ★ 复审 blocker：`def[t]` 只说明"块内有过整写"，**不说明**这个整写发生在
                        //   该槽的首次读之前。`needs_mem` = "某次读在第一个 kill 之后、且此前没有
                        //   整写" ⇒ 这次读要从 `%st` 读源值 ⇒ 源 store 必须保留（无论 def 真假）。
                        //   其余情况：有 def ⇒ 源值要么在 kill 前就被读（seed 满足）、要么被整写
                        //   覆盖（t 的 store 在 OFF 里本来就有）；没有 def ⇒ 值必须靠 t 的出口缓存
                        //   继续 carry（`exit_cache ∧ free`）。
                        if ((tf.needs_mem & sbit) != 0) {
                            nv = static_cast<std::uint8_t>(nv & ~sbit);
                            break;
                        }
                        const bool has_def = (tf.def & sbit) != 0;
                        bool ok_chain;
                        if (has_def) {
                            ok_chain = true;
                        } else if (allow_phi) {
                            // Phase 2：b 的抑制会把值**确定**送进 t（seed 或 phi）⇒ 只要 t 没有
                            // avail-kill，值一定活到 t 的出口快照 ⇒ 链条件只剩"t 的出口也能继续
                            // 不物化"（`free(t,s)`）。有 kill 的块不能这么假设。
                            ok_chain = !tf.obs_kill && (tf.free & sbit) != 0;
                        } else {
                            ok_chain = (exitCacheOf(tf) & sbit) != 0 && (tf.free & sbit) != 0;
                        }
                        if (!ok_chain) {
                            nv = static_cast<std::uint8_t>(nv & ~sbit);
                            break;
                        }
                    }
                }
                if (nv != bf.free) {
                    bf.free = nv;
                    changed = true;
                }
            }
        }
    }
    *out = std::move(live_in);
    return true;
}

std::uint32_t maskOfSize(unsigned size) {
    return size == 1 ? 0xFFu : (size == 2 ? 0xFFFFu : 0xFFFFFFFFu);
}
unsigned bitsOfSize(unsigned size) { return size == 1 ? 8u : (size == 2 ? 16u : 32u); }
std::uint32_t signOfSize(unsigned size) {
    return size == 1 ? 0x80u : (size == 2 ? 0x8000u : 0x80000000u);
}

std::string i32c(std::uint32_t v) { return std::to_string(static_cast<std::int32_t>(v)); }
std::string i64c(std::uint64_t v) { return std::to_string(static_cast<std::int64_t>(v)); }
std::string hexEa(std::uint32_t ea) {
    char b[16];
    std::snprintf(b, sizeof(b), "%X", ea);
    return b;
}

// ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：`%ShimOut` 薄壳的**唯一**名字口径
//   （定义 = `emitProtoSupport`，调用点 = `emitProtoCallShell` ⇒ 两边共用这一个函数）。
//   split=1：薄壳与调用点在同一份 `.ll` 里，保持 `define internal`（不导出符号；没被调用的薄壳
//   由 LLVM 自己丢）。split>1：薄壳只在 support 份（part0）定义一次、改为外部 linkage；其它份按
//   引用到的槽发 `declare %ShimOut @shim_p0_<slot>(ptr, ptr, i32)`。
// =====================================================================================
// ★ AOT v13 / S3a（REQ-01M9R2K74MHJKSTDXH7976KS4G）：`%ShimOut` 的**字段编号**（唯一口径）。
//
//   `%ShimOut = type { i32 status, i32 next, i32×9, i64 st0, <2 x i64> xmm0 }`
//     0 = status · 1 = next · 2+s = canonical 的槽 s（EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS）
//     11 = st0 · 12 = xmm0
//
//   ★ 发类型串（`emitProtoShimShells`）与**所有** `extractvalue`（`emitProtoCallShell`：status /
//     next / 9 槽）**都从这几个常量取**，代码里不留字段号字面量。
//     第一道闸 = 本文件下面那组 `static_assert`（字段口径自洽；S3 复审实测：把
//     `kShimOutSlotBase` 2→1 先在这里红 `10 == 11`）；绕过它才轮到第二道闸 ——
//     `extractvalue` 越界（槽数与类型串不符时）与 `lift_abi.cpp` 里 `ShimOutRaw` 的布局断言。
//   ★ 为什么要 `kShimOutStatus / kShimOutNext` 也是常量：`offsetof(r) == 8` / `sizeof == 80` 对
//     "status 与 next 换序"是**对称**的（换序后那几条全过）⇒ 0/1 的次序必须由**同一组常量**
//     同时决定类型串、`extractvalue` 与运行期结构的 `offsetof(status)==0 / next==4`。
//   ⇒ "薄壳带回哪些寄存器"从一条经验契约变成**类型保证**（S0 复审点名的 6 槽静默回滚缺口）。
// =====================================================================================
constexpr int kShimOutStatus = 0;  // 字段 0 = status（§3.3 闭集合）
constexpr int kShimOutNext = 1;    // 字段 1 = next（HANDOFF / 停机 / SEH 的目标 EA）
constexpr int kShimOutSlots = 9;   // canonical 的槽数（= `reg_cache_` / `ShimOutRaw::r[9]`）
constexpr int kShimOutSlotBase = kShimOutNext + 1;  // = 2；槽 s 的字段号 = kShimOutSlotBase + s
constexpr int kShimOutSt0 = kShimOutSlotBase + kShimOutSlots;
constexpr int kShimOutXmm0 = kShimOutSt0 + 1;
constexpr int kShimOutIFields = kShimOutSt0;  // status/next + 9 槽 = 11 个 i32
static_assert(kShimOutStatus == 0 && kShimOutNext == 1,
              "status/next 必须是字段 0/1（与 ShimOutRaw 的 offsetof(status)==0 / next==4 同一条口径）");
static_assert(kShimOutSlotBase == 2, "9 槽必须紧跟 status/next（字段 2..10）");
static_assert(kShimOutSlots == 9, "canonical 的槽数必须与 reg_cache_ 的 9 槽一致");

std::string shimShellName(std::uint32_t slot_ea) { return "shim_p0_" + hexEa(slot_ea); }

// =====================================================================================
// `--gpr-live-stats` 的读数（生成期确定性计数；⛔ 不进 `.ll` 头部，只进 stderr）
// =====================================================================================
struct GprLiveStats {
    std::uint64_t blocks = 0;
    std::uint64_t filter_edges = 0;  // 可过滤的内部边（jcc 按一次 flush 计 1 条）
    std::uint64_t skippable_br = 0;
    std::uint64_t skippable_jcc = 0;
    std::uint64_t skippable_fall = 0;
    std::uint64_t entry_blocked = 0;     // 目标 = 入口 / case ⇒ 整条 flush 不能过滤
    std::uint64_t boundary_blocked = 0;  // ret / 宿主调用 / 间接 / 钩子 / dropped / intrinsic / shim
    std::uint64_t st_stores = 0;         // 实际发射的 `%st` store 行（分母）
    std::uint64_t skipped = 0;           // 实际跳过（只在 --gpr-live-flush 下非 0）
    std::uint64_t skippable() const { return skippable_br + skippable_jcc + skippable_fall; }
    void add(const GprLiveStats& o) {
        blocks += o.blocks;
        filter_edges += o.filter_edges;
        skippable_br += o.skippable_br;
        skippable_jcc += o.skippable_jcc;
        skippable_fall += o.skippable_fall;
        entry_blocked += o.entry_blocked;
        boundary_blocked += o.boundary_blocked;
        st_stores += o.st_stores;
        skipped += o.skipped;
    }
};

int popcount8(std::uint8_t v) {
    int n = 0;
    while (v != 0) {
        v = static_cast<std::uint8_t>(v & static_cast<std::uint8_t>(v - 1));
        ++n;
    }
    return n;
}

// =====================================================================================
// `--gpr-ssa-stats` 的读数（生成期确定性计数；⛔ 不进 `.ll` 头部，只进 stderr）
// 与发射共用**同一份** `cacheFree` / `flushFree`（契约 §2 的唯一判据）。
// ★ `gpr_ssa=false` 时是**影子**（`would-skip-*` = 若不切断会省多少，IR 一个字节不改）；
//   `gpr_ssa=true` 时同一批计数就是**实际**删除量（store 条 / seed 命中 load 条），
//   ⇒ 契约 §4.2-3 的 `actual == stats` 由同一个计数器给出。
// =====================================================================================
struct GprSsaStats {
    std::uint64_t free_edges = 0;    // `cacheFree(P→Q)` 为真的 distinct 本地边
    std::uint64_t free_br = 0;       // 按前驱终结符分档：本地 `jmp` / 非终结 fall-through / jcc
    std::uint64_t free_jcc = 0;
    std::uint64_t free_fall = 0;
    std::uint64_t seed_blocks = 0;   // 被 seed 的目标块数（每个 Q 至多 1 次；= free_edges）
    std::uint64_t crossed_slots = 0; // 跨边携带的槽数（Σ 快照里的非空槽）
    // ★ A 级 = **只做 load 侧**（父级裁决 2026-12-01）：`would-skip-loads` 是 A 的收益；
    //   下面两个 `b_*` 是"如果做 store 侧（唯一后继 + 目标可 seed）会省多少"的**结构性证据**
    //   （B 级 join/phi 的量级），⛔ 不是 A 的行为。
    std::uint64_t would_skip_loads = 0;   // 因 seed 而消失的 entry load（只数 seed 带来的命中）
    std::uint64_t b_store_would_skip = 0; // B 级：flush-skip 会省的 GPR 回填 store（slot 0..7）
    std::uint64_t b_flush_free_blocks = 0;// B 级：`flushFree(P)` 的前驱块数
    // denied 桶（每个"本地静态边"落在第一个失败的判据上；A 的 11 条 deny + 新增 5 条）
    std::uint64_t deny_multi_pred = 0;
    std::uint64_t deny_order = 0;
    std::uint64_t deny_entry = 0;
    std::uint64_t deny_hook = 0;
    std::uint64_t deny_intrinsic = 0;
    std::uint64_t deny_dropped = 0;
    std::uint64_t deny_shim = 0;
    std::uint64_t deny_stopped = 0;
    std::uint64_t deny_unreachable = 0;
    std::uint64_t deny_dynamic = 0;  // = 有 dynamic 出边的块数（它们没有任何本地静态边可 seed）
    // flush 侧的诊断（store 收益去哪了）：有 succ 的块数 / 恰好 1 个 distinct 后继的块数，
    //   以及这些 succ1 块的唯一后继被 deny 的原因分布。
    std::uint64_t blocks_with_succ = 0;
    std::uint64_t blocks_succ1 = 0;
    std::uint64_t flush_deny_multi_pred = 0;
    std::uint64_t flush_deny_order = 0;
    std::uint64_t flush_deny_entry = 0;
    std::uint64_t flush_deny_hook = 0;
    std::uint64_t flush_deny_nonlocal = 0;  // 唯一本地后继，但该块还有 dynamic / 非本地静态出边
    std::uint64_t flush_deny_other = 0;
    std::uint64_t deny_no_s7 = 0;
    std::uint64_t seed_lost_barrier = 0;           // seed 之后遇到宿主调用（syncBeforeHostCall）
    std::uint64_t seed_lost_internal = 0;          // seed 之后块内 invalidateRegs（lift_one/rep/div/…）
    std::uint64_t st_store_lines = 0;              // 本分量实际发射的 `%st` store 行（分母口径）
    std::uint64_t denied() const {
        return deny_multi_pred + deny_order + deny_entry + deny_hook + deny_intrinsic + deny_dropped +
               deny_shim + deny_stopped + deny_unreachable + deny_no_s7;
    }
    bool any() const {
        return free_edges != 0 || seed_blocks != 0 || b_flush_free_blocks != 0 ||
               b_store_would_skip != 0 || would_skip_loads != 0 || denied() != 0;
    }
    void add(const GprSsaStats& o) {
        free_edges += o.free_edges;
        free_br += o.free_br;
        free_jcc += o.free_jcc;
        free_fall += o.free_fall;
        seed_blocks += o.seed_blocks;
        crossed_slots += o.crossed_slots;
        would_skip_loads += o.would_skip_loads;
        b_store_would_skip += o.b_store_would_skip;
        b_flush_free_blocks += o.b_flush_free_blocks;
        deny_multi_pred += o.deny_multi_pred;
        deny_order += o.deny_order;
        deny_entry += o.deny_entry;
        deny_hook += o.deny_hook;
        deny_intrinsic += o.deny_intrinsic;
        deny_dropped += o.deny_dropped;
        deny_shim += o.deny_shim;
        deny_stopped += o.deny_stopped;
        deny_unreachable += o.deny_unreachable;
        deny_dynamic += o.deny_dynamic;
        deny_no_s7 += o.deny_no_s7;
        blocks_with_succ += o.blocks_with_succ;
        blocks_succ1 += o.blocks_succ1;
        flush_deny_multi_pred += o.flush_deny_multi_pred;
        flush_deny_order += o.flush_deny_order;
        flush_deny_entry += o.flush_deny_entry;
        flush_deny_hook += o.flush_deny_hook;
        flush_deny_nonlocal += o.flush_deny_nonlocal;
        flush_deny_other += o.flush_deny_other;
        seed_lost_barrier += o.seed_lost_barrier;
        seed_lost_internal += o.seed_lost_internal;
        st_store_lines += o.st_store_lines;
    }
};

// =====================================================================================
// `--gpr-ssa-join-stats` 的读数（region B 的**影子档**：一个字节 IR 都不改）
//
// 计数口径（Gate 0 在真闭包上读的就是这些数；每个槽 = 一次块出口 `%st` store）：
//   exit-gpr-stores   所有块**出口 flush** 真的会写的 GPR 槽（dirty & slot 0..7）之和。
//                     这是候选池的分母；块中途停机的块没有出口 flush ⇒ 不计。
//   would-skip-total  B 会删掉的 store 数（按下方判据；**不扣** S1 已经删掉的）。
//   would-skip-over-s1 B 的**增量**：`would-skip-total` 里扣掉"`--gpr-live-flush` 本来就会删"
//                     的槽（= 这次 flush 的 mask 已把该槽置 0）⇒ **Gate 0 用这个**。
//   single / join     按"目标块是否多前驱"分档（任一后继 preds>1 ⇒ join）。
//   deny-boundary     P 的后继里有一个不是本分量内部可直连目标（入口 / 钩子 / shim /
//                     intrinsic / dropped / 不可达 / 跨分量 / ret / call / 间接 / 停机面 /
//                     `--no-s7`）⇒ **整块**没有候选（沿用 `blockExitGprMask` 的 0xFF 口径）。
//   deny-esc          该槽在 `esc[P]` 里（值可能在 region 外 / 屏障 / 停机点被观察）⇒ 必须保留。
//   deny-reload       某后继 w 先读该槽（`use[w]`），而 w 拿不到值：`avail[w]` 缺位，或
//                     seed/phi 的发射序不成立（单前驱 P<w / 多前驱 ∀p<w）。
//     deny-reload-avail 其中 `avail[w]` 缺位的（= 模型里"目标会 reload"的对应桶）。
//     deny-reload-order 其中纯粹发射序不成立的（后向边）。
//   already-s1        候选里"`--gpr-live-flush` 已经删掉"的槽（S1 OFF 时恒 0）。
//   slot-*[8]         逐槽（slot 0..7）的 total / over-s1。
// ⚠ 模型（`region_b_model.py`）的 13,585 / 2,481 / 8,761 是**另一份口径**（IR 级、按 region
//   支配子树切分、没有建模屏障/停机/invalidate/边界 deny）⇒ 只作对照，⛔ 不当判据。
// =====================================================================================
struct GprJoinStats {
    std::uint64_t exit_gpr_stores = 0;
    std::uint64_t would_skip_total = 0;
    std::uint64_t would_skip_over_s1 = 0;
    std::uint64_t would_skip_single = 0;
    std::uint64_t would_skip_join = 0;
    std::uint64_t deny_boundary = 0;
    std::uint64_t deny_esc = 0;
    std::uint64_t deny_esc_exit = 0;  // 其中：本块终结符交出控制（ret/call/间接/停机）
    std::uint64_t deny_esc_prop = 0;  // 其中：从后继 / 块内观察点回传的"必须物化"
    std::uint64_t deny_reload = 0;
    std::uint64_t deny_reload_avail = 0;
    std::uint64_t deny_reload_order = 0;
    std::uint64_t deny_no_s7 = 0;
    // ★ B ON（`--gpr-ssa-join`）新增的桶：Phase 1 **只做单前驱**，目标多前驱的槽一律 deny
    //   （Phase 1 不落 phi）；`seed-only-*` 是"脏值只来自前驱 seed"的槽在块出口的去向
    //   （压制 = 值在下游死掉，不是删除；物化 = 兜底写回，净 store 不减少）。
    std::uint64_t deny_join = 0;
    std::uint64_t deny_carry = 0;  // `free` 不动点为假：删了会在下游物化（净 0 / 菱形 +1）
    // ★ Phase 2（join / phi）发射档的实际读数：`phi_blocks` = 发过 phi 的目标块数；
    //   `phi_slots` = 实际发射的 `phi i32` 指令条数（逐槽一条）。B OFF / phi OFF ⇒ 恒 0。
    std::uint64_t phi_blocks = 0;
    std::uint64_t phi_slots = 0;
    std::uint64_t already_s1 = 0;
    std::uint64_t s1_mask_mismatch = 0;  // S1 ON 时"静态复算 vs 真实 mask"不一致的槽（应恒 0）
    std::uint64_t slot_total[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    std::uint64_t slot_over_s1[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    bool any() const {
        return would_skip_total != 0 || exit_gpr_stores != 0 || deny_boundary != 0 ||
               deny_esc != 0 || deny_reload != 0 || deny_no_s7 != 0 || already_s1 != 0 ||
               phi_blocks != 0 || phi_slots != 0;
    }
    void add(const GprJoinStats& o) {
        exit_gpr_stores += o.exit_gpr_stores;
        would_skip_total += o.would_skip_total;
        would_skip_over_s1 += o.would_skip_over_s1;
        would_skip_single += o.would_skip_single;
        would_skip_join += o.would_skip_join;
        deny_boundary += o.deny_boundary;
        deny_esc += o.deny_esc;
        deny_esc_exit += o.deny_esc_exit;
        deny_esc_prop += o.deny_esc_prop;
        deny_reload += o.deny_reload;
        deny_reload_avail += o.deny_reload_avail;
        deny_reload_order += o.deny_reload_order;
        deny_no_s7 += o.deny_no_s7;
        deny_join += o.deny_join;
        deny_carry += o.deny_carry;
        phi_blocks += o.phi_blocks;
        phi_slots += o.phi_slots;
        already_s1 += o.already_s1;
        s1_mask_mismatch += o.s1_mask_mismatch;
        for (int i = 0; i < 8; ++i) {
            slot_total[i] += o.slot_total[i];
            slot_over_s1[i] += o.slot_over_s1[i];
        }
    }
};

// =====================================================================================
// 一个入口函数的发射器
// =====================================================================================
// ★ P3.5：`--proto-dabi-skip-unsupported` 的判据函数在下面（10157 行附近）定义；
//   `FnEmit` 的构造函数要用它，所以在类之前前置声明。
static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure);

// =====================================================================================
// ★ 2026-12-14（D 体静态跨分量 `jmp` / `jcc` / fallthrough → 同帧真转移）
//   目标资格（生成期判定，唯一一份；调用点与 SCC 环闸口共用）：
//     none / droot / uref —— 判据顺序必须是这一份（钩子 / shim / dropped / intrinsic / 导入 thunk
//     先排除；D root 优先于非 root；非 root 必须是派发表入口且有 owner）。
//   ⛔ 不在这里重新解码 / 不看助记符 / 不按 EA 数值猜。
// =====================================================================================
enum class ProtoTailKind { None, DRoot, URef };

static ProtoTailKind protoTailKindOf(std::uint32_t ea, const GenIrTarget& ir_target,
                                     const GenStructure& structure,
                                     const std::set<std::uint32_t>& gpr_entries,
                                     const std::set<std::uint32_t>& dropped,
                                     const std::map<std::uint32_t, std::uint32_t>& owner) {
    if (ea == 0) return ProtoTailKind::None;
    if (structure.hook_eas.count(ea) != 0) return ProtoTailKind::None;  // 钩子必须经过一次派发
    if (ea >= structure.shim_begin && ea < structure.shim_end) return ProtoTailKind::None;  // 桩页
    if (dropped.count(ea) != 0) return ProtoTailKind::None;  // 没有块
    if (structure.intrinsic_roots.count(ea) != 0) return ProtoTailKind::None;  // 内建根保守保留
    if (structure.import_thunk_eas.count(ea) != 0) return ProtoTailKind::None;  // 导入 thunk 保持 HANDOFF
    if (ir_target.proto_dabi_eas.count(ea) != 0) return ProtoTailKind::DRoot;  // D root（过滤后的集合）
    const auto it = owner.find(ea);
    if (gpr_entries.count(ea) != 0 && it != owner.end() && it->second != 0) return ProtoTailKind::URef;
    return ProtoTailKind::None;
}

// 站点键 = (源块 EA << 32) | 目标 EA（`emitEdge` / `emitJcc` 臂 / `Op::Jmp` 的静态出口各一个站点）。
static std::uint64_t protoTailSiteKey(std::uint32_t block_ea, std::uint32_t target) {
    return (static_cast<std::uint64_t>(block_ea) << 32) | static_cast<std::uint64_t>(target);
}

class FnEmit {
public:
    // ★ `gpr_entries` = **派发入口集**（`components` 的 `entries` 并集，含 D21 跳表 case），
    //   与 `entries`（= `all_entries`，决定"边目标要不要 `ret i32`"）**刻意不同**：
    //   前者是 §4-2/§4-3 的"回填 must be 全量"判据，后者是边形状判据（见 `lift_gen.cpp:2216`）。
    FnEmit(const GenComponent& comp, const std::set<std::uint32_t>& entries,
           const std::set<std::uint32_t>& gpr_entries,
           const std::set<std::uint32_t>& dropped_blocks,
           const std::map<std::uint32_t, BlockFlags>& flags, const GenStructure& structure,
           const std::map<std::uint32_t, std::uint32_t>& entry_owner, GenEmitStats* stats,
           std::vector<GenUnsupported>* unsupported, const GenIrTarget& ir_target,
           const std::map<std::uint32_t, std::uint8_t>* gpr_live, GprLiveStats* gpr_stats,
           GprSsaStats* ssa_stats, const GprJoinFlow* join_flow, GprJoinStats* join_stats,
           bool old_body = false, std::string fn_name = "", bool emit_support = true,
           bool probe_mode = false, bool split_external_support = false)
        : comp_(comp), entries_(entries), gpr_entries_(gpr_entries), dropped_(dropped_blocks), flags_(flags),
          structure_(structure), owner_(entry_owner), stats_(stats), unsupported_(unsupported),
          ir_target_(ir_target), old_body_(old_body), emit_proto_support_(emit_support),
          split_external_support_(split_external_support),
          fn_name_(std::move(fn_name)), gpr_live_(gpr_live), gpr_stats_(gpr_stats) {
        track_off_body_ = ir_target_.gpr_live_flush;
        a_on_ = ir_target_.gpr_ssa;
        b_on_ = ir_target_.gpr_ssa_join;
        phi_on_ = ir_target_.gpr_ssa_join && ir_target_.gpr_ssa_phi;
        cur_ea_ = comp.root;  // ★ P3.5：构造期 fail 也能点名 EA（否则报 `@ 0x00000000`）
        dabi_ = !old_body_ && ir_target_.proto_dabi_eas.count(comp.root) != 0;
        // ★ P3.5：选中但形状不支持的根 ⇒ **退回普通 thunk**（⛔ 不再让整趟生成失败）。
        //   判据与 `emitProtoBody` 的硬检查同源；skip 关掉时它们仍然 fail()。
        // ★ P3.5：静态判据**不管 skip 开关都要跑一次**——
        //   · `probe_mode`（分类探针）：判据非空 ⇒ `fail()`，与主发射**同一份**输入/判据对齐
        //     （否则"探针通过、主发射 skip" ⇒ `@g_<EA>` 悬空，实测 `use of undefined value '@g_40EA00'`）；
        //   · 主发射 + skip ON：判据非空 ⇒ 退回普通 thunk（`dabi_=false`）+ 记进覆盖报告；
        //   · 主发射 + skip OFF：**保持旧行为**（判据非空不在这里处理，交给体内的硬检查 fail）——
        //     ⛔ 不要把静态判据升级成"skip OFF 时也 fail"：它比体内检查更**保守**，会把既有能过的
        //     P2a/P2b 形状挡掉。
        if (dabi_) {
            const std::string why = dabiUnsupportedReason(ir_target_.proto_dabi_closure);
            if (!why.empty()) {
                if (probe_mode) {
                    fail("proto-dabi: " + why);
                } else if (ir_target_.proto_dabi_skip_unsupported) {
                    dabi_ = false;
                    if (stats_ != nullptr)
                        stats_->proto_dabi_skipped.push_back("0x" + hexEa(comp.root) + " " + why);
                }
            }
        }
        dabi_closure_ = dabi_ && ir_target_.proto_dabi_closure;
        // ★ U→D gate：闭包档里**每个** D 分量都要有 U 体（`@lift_old_<root>`）。
        //   判据 = `dabi_ && dabi_closure_`，⛔ 不再要求 `comp_.entries.size() > 1`：
        //   U 分量的 in-frame 调用要落到 callee 的 U 体，单 entry 的 D 分量也必须有。
        has_old_body_ = dabi_ && dabi_closure_;
        if (dabi_) {
            stats_->proto_dabi_mode = true;
            ++stats_->proto_dabi_specialized;
        }
        ssa_stats_ = ssa_stats;
        join_flow_ = join_flow;
        join_stats_ = join_stats;
    }

    std::string run();
    // ★ split>1 全闭包（REQ-01M9SCS8AKZ550C33N1R0FNG90）：**只发 support 文本**（类型 / declare /
    //   `@lookup_entry` / `@lift_enter` / sync / present / shim 壳），不跑 body。由 `emitModuleSplit`
    //   放在 part0 的 prologue 之后、所有 body 之前（LLVM 要求命名类型先定义后使用）。
    std::string runSupportOnly();
    // ★ S3：生成期硬错（不是警告）。`emitModule` 见到 true ⇒ 返回 false ⇒ `lift-gen` 退出码 1。
    bool failed() const { return failed_; }
    const std::string& failWhy() const { return fail_why_; }
    // `--gpr-live-stats`：把本分量的读数累加出去（只读，不改一个字节 IR）。
    void collectGprLiveStats(GprLiveStats* out) const;

private:
    // ---- 基础 ----
    std::string tmp() { return "%t" + std::to_string(tmp_++); }
    // ★ `off_body_` = 同一份发射文本，但**被跳过的 store 行仍在**（只有 `--gpr-live-flush` 时维护）。
    //   它是 §2.4 生成期硬检查的输入：检查器必须看到"目标块本来会写的那个 store"，否则
    //   "目标块自己就是被跳过的 store 的落点"（自环 / 链式跳过）会被误判成"没人写"。
    void add(const std::string& s) {
        body_ += "  " + s + "\n";
        if (track_off_body_) off_body_ += "  " + s + "\n";
    }
    void addOffOnly(const std::string& s) {
        if (track_off_body_) off_body_ += "  " + s + "\n";
    }
    void put(const std::string& s) {
        body_ += s;
        if (track_off_body_) off_body_ += s;
        // ★ A（父级裁决 ③）：内联子块（`x87p_*` / `s7_*` / `dv_*` / `st_*` / `cx*` / `sse*`…）的
        //   `br` 是**所属 guest 块的出口** ⇒ 前驱/后继必须先把它们归一化到所属块。
        //   归属**只用生成器自己的结构**（发射序 + 当前块号 `cur_block_ea_`），⛔ 不从 IR 文本反推。
        {
            std::size_t n = s.size();
            while (n > 0 && (s[n - 1] == '\n')) --n;
            if (n >= 2 && s[n - 1] == ':') {
                std::size_t b = 0;
                while (b < n && (s[b] == '\n' || s[b] == ' ')) ++b;
                const std::string lab = s.substr(b, n - 1 - b);
                const bool single_token =
                    !lab.empty() && lab.find_first_of(" \t\n") == std::string::npos;
                if (single_token) {
                    // ★ 当前 IR label：块出口的 `br` 用它记"这条 guest 边的实际源 label"
                    //   （B1：join 的 phi incoming 必须写**实际** IR 前驱，而不是 guest 块号）。
                    cur_ir_label_ = lab;
                    if (in_block_body_ && lab.compare(0, 3, "bb_") != 0)
                        inline_owner_[lab] = cur_block_ea_;
                }
            }
        }
    }

    std::string bin(const char* op, const char* ty, const std::string& a, const std::string& b) {
        std::string r = tmp();
        add(r + " = " + op + " " + ty + " " + a + ", " + b);
        return r;
    }
    std::string bin1(const char* op, const std::string& a, const std::string& b) {
        std::string r = tmp();
        add(r + " = " + op + " i1 " + a + ", " + b);
        return r;
    }
    std::string not1(const std::string& a) { return bin1("xor", a, "true"); }
    std::string and1(const std::string& a, const std::string& b) { return bin1("and", a, b); }
    std::string or1(const std::string& a, const std::string& b) { return bin1("or", a, b); }
    std::string select1(const std::string& c, const char* ty, const std::string& a,
                        const std::string& b) {
        std::string r = tmp();
        add(r + " = select i1 " + c + ", " + ty + " " + a + ", " + ty + " " + b);
        return r;
    }
    // ★ A2：`and i32 %x, -1` 是**恒等** ⇒ 零语句（`maskVal` 已经对 size==4 早退；
    //   这里兜住 `emitShift` / `emitShiftReg` 直接拿 `maskOfSize(4)` 的那些站点）。
    //   语义零风险：`x & 0xFFFFFFFF == x`（i32 位精确）。
    std::string andv(const std::string& a, std::uint32_t mask) {
        if (mask == 0xFFFFFFFFu) return a;
        return bin("and", "i32", a, i32c(mask));
    }
    std::string maskVal(const std::string& v, unsigned size) {
        return size >= 4 ? v : andv(v, maskOfSize(size));
    }
    std::string orList(std::initializer_list<std::string> xs) {
        std::string acc;
        for (const std::string& x : xs) acc = acc.empty() ? x : bin("or", "i32", acc, x);
        return acc;
    }

    // ---- 寄存器 / 内存 ----
    std::string loadReg(int index);
    // ★ A3：`%st + 4*index` 的 GEP —— **按需**发射、同一块内同槽复用（见 `FnEmit::stGep`）。
    std::string stGep(int index);
    void storeReg(int index, const std::string& v);
    std::string readRegValue(Reg reg);
    void writeRegValue(Reg reg, const std::string& v);
    std::string eaOf(const MemOperand& m);
    std::string loadMemValue(const MemOperand& m);
    void storeMemValue(const MemOperand& m, const std::string& v);
    // ★ 按**显式 EA**（而不是 `MemOperand`）读 / 写一个 guest 值。为什么需要第二组：
    //   `bt/bts/btr/btc` 的内存形要在**运行时**按位偏移调整地址
    //   （SDM：`EA + (BitOffset DIV 位宽) * 字节数`）—— 那个 delta 是 SSA 值，
    //   塞不进 `MemOperand::disp`（编译期常量）。`loadMemValue/storeMemValue` 本身就是这一组
    //   的薄包装 ⇒ 读写语义（align 1 / zext / `lift_note_write`）只有一份。
    std::string loadMemAt(const std::string& ea, unsigned size);
    void storeMemAt(const std::string& ea, unsigned size, const std::string& v);
    std::string loadAt(const std::string& ea);
    std::string memPtrFor(const std::string& ea);
    std::string readValue(const Operand& op);
    void writeDest(const Operand& op, const std::string& v);

    // ---- 栈（原 `push32` / `pop32` 的语义；⛔ 不调 lift_note_write）----
    void pushValue(const std::string& v);
    std::string popValue();

    // ---- flags（S3-a：六位 i1 槽 + base 字；唯一出口 materialize）----
    // 读：`readBit`（FromBase ⇒ 从 base 位取；Value ⇒ 直接给 SSA）；写：`deliverBit` / `killBit`；
    // 出口：`materialize(mask)`（把 mask 里的 lazy 位并进 base 字并 store 到缓存槽 8）。
    std::string loadEflags();
    void storeEflags(const std::string& v);
    std::string readBit(int b);
    void deliverBit(int b, std::string v);
    void killBit(int b);
    void beginFlagWrite(std::uint8_t w, std::uint8_t mask);
    std::uint8_t valueMask() const;
    void materialize(std::uint8_t mask, bool allow_poison = false);
    void resetFlagsSlots();
    std::string flagCond(const std::string& eflags, std::uint32_t bit);
    std::string parity(const std::string& v);
    // §1.7 的**按位生产者**（只算 mask 里的位；mask==0 ⇒ 一条语句都不发）
    void deliverLogicBits(std::uint8_t mask, const std::string& result, unsigned size);
    void deliverAddBits(std::uint8_t mask, const std::string& a, const std::string& b,
                        const std::string& result, unsigned size, bool with_carry);
    void deliverSubBits(std::uint8_t mask, const std::string& a, const std::string& b,
                        const std::string& result, unsigned size, bool with_borrow);
    // §1.3 + §1.2 的唯一读法（不融合时）：按条件码只读它需要的位
    std::string condValue(Cond cc);
    // §1.2 的 W 表（这条指令写哪些位；0 = 不碰 flags；kAllBits = 屏障/整字覆写）
    std::uint8_t flagsWriteMask(const Insn& in) const;
    // ★ S3-c：这条指令该**真的算**哪些位（= `BlockFlags::wr_mask[i]`；块内第 i 条）。
    //   `mask ⊆ W`；`W \ mask` 的位是**死位** ⇒ `beginFlagWrite` 会 `killBit`（⛔ 不许留旧 Value）。
    std::uint8_t wrMaskAt(int index) const;
    // ★ c2-lite：`lift_one` 站点宿主调用前必须物化的位（= `BlockFlags::mat_mask[i]`；inline 恒 0）。
    std::uint8_t matMaskAt(int index) const;
    // S3-b：发射后记账（每位最后写者 + 最近一条 cmp/test 的 SSA 操作数）。
    // `write_mask` = 这条指令**逻辑上的 W**（`flagsWriteMaskOf`；原子 RMW 的 flags 走同一张表）。
    void recordFlagsWrites(const Insn& in, int index, std::uint8_t write_mask);
    // S3-b：条件值（能融合 ⇒ 直接 icmp/常量；否则退化到逐位惰性读）。
    // `kind` 只用于计数分桶：0 = jcc、1 = setcc、2 = cmovcc。
    std::string condForReader(Cond cc, int kind);
    // §2.2 的 16 种条件 → 直接 IR（空串 = 不可融合 ⇒ 调用方退化）
    std::string directCond(Op op, Cond cc, const std::string& a, const std::string& b,
                           const std::string& r, unsigned size);
    // 按 size 的**符号扩展**（size==4 ⇒ 零语句；否则 shl+ashr 两条）
    std::string signExt(const std::string& v, unsigned size);
    // 生成期硬错（⛔ 不是警告）：emitModule 返回 false ⇒ `lift-gen` 退出码 1（构建红）
    void fail(const std::string& why);

    // ---- 控制流 ----
    // ★ D1：目标 EA 是**本分量**里有块的 EA ⇒ 这条边可以**直连**（`br label %bb_<EA>`），
    //   不必回 trampoline 再派发回来（那会多付一次 prologue + switch 树 + epilogue）。
    //   三类**必须**继续派发（⛔ 一处都不许改成直连）：
    //     ① 宿主语义钩子 EA（`mustDispatchAt`，`aot/aot_hook_ea.h`）—— 钩子跑在派发边界上，
    //        直连等于让它静默失效；
    //     ② intrinsic 根（`aot/intrinsics.txt`，今天只有 `_memcpy` @ 0x4E74B0）—— 内建块
    //        `lintr_entry_<root>` **只从派发边界的根进**（U 旧体：`switch` 根 case，
    //        `switchLabelFor`；D 形：`entry_pdabi` 的根分支）；直连 `bb_<root>` 会跳过内建、
    //        静默退化成"没有内建快路径"；
    //     ③ `dropped_`（被丢弃的派生 leader）—— 它们**没有块**，直连会指向不存在的标签。
    bool localBlockEdge(std::uint32_t ea) const;
    // ★ B（2026-12-14）：D 体跳表 devirt 的本地 case 集。
    //   站点 EA 命中 `structure_.jmptab_devirt`（S1 表 + 并根后的 local case），且**所有** case
    //   都能直连（在 `comp_.blocks` 里、且不是钩子 / intrinsic 根 / dropped / 桩页）⇒ 返回该集合，
    //   发射器发函数内 `switch`（default = 动态 HANDOFF）；否则返回 nullptr（保持 A 的
    //   动态 HANDOFF）。⛔ 判据只有这一份：`emitTerminator` 与 `buildSsaGraph` 都调它，
    //   否则 SSA 图会缺 switch 的 case 边、目标块 phi incoming 静默缺项。
    const std::vector<std::uint32_t>* protoDevirtCases(std::uint32_t site) const;
    // ★ D2：跨分量 `jcc` 的臂能否走**尾巴调用**——判据与静态 `jmp`（`emitTerminator`）**同一份**，
    //   参数 / 返回值约定也同一份（`emitTailCallTo`）。`false` ⇒ 保持今天的 `ret i32 <EA>`（派发）。
    bool tailCallEdge(std::uint32_t ea) const;
    std::string labelFor(std::uint32_t ea);
    // ★ 构建期库内建（v1：`_memcpy`）：`switch` 里**单元根 EA** 的 case 走这里（不是 `bb_<root>`）：
    //   只给"从派发边界 fresh entry 进根"的那一次发内建 `llvm.memmove`；单元内部的 `br` 仍去
    //   `bb_<root>`，所以 resume EA / 内部回边**永远走原 lifted 函数体**（它们不是一次 `_memcpy` 调用）。
    std::string switchLabelFor(std::uint32_t ea) const;
    // ★ C2-7：本分量是「D closure 形态的 intrinsic 单元根」⇒ D 体入口走 `entry_pdabi` →
    //   `lintr_entry_<root>` 的内部快路径（不是新的非 root host entry；`bb_<root>` 仍照发）。
    bool dabiIntrinsicRoot() const {
        return dabi_ && dabi_closure_ && structure_.intrinsic_roots.count(comp_.root) != 0;
    }
    void emitIntrinsicMemcpyEntry(std::uint32_t root);
    void emitEdge(std::uint32_t ea);
    // ---- S7（D53）：一对一结构翻译 ----
    // ★ 判据（能否结构化 / 传递闭包）在 `aot/lift_struct.*`，这里**只消费结论**：
    //   · `selfStructured()`：本单元根可一对一转译（它的 `ret` 返回给宿主调用者）；
    //   · `structuredRoot(r)`：某个 callee 单元可结构化的前提；
    //   · `mustDispatchAt(ea)`：宿主语义钩子 EA（skip-logo / recovery）**必须**留在派发边界
    //     （见 `aot/aot_hook_ea.h`：S7 之后控制流不再逐函数回派发器 ⇒ 钩子会静默失效）。
    bool selfStructured() const { return structure_.structured_roots.count(comp_.root) != 0; }
    bool structuredRoot(std::uint32_t root) const {
        return structure_.structured_roots.count(root) != 0;
    }
    bool inShimPage(std::uint32_t ea) const {
        return ea >= structure_.shim_begin && ea < structure_.shim_end;
    }
    // ★ P3.5：`--proto-dabi-skip-unsupported` 的判据 —— 与 `emitProtoBody` 的硬检查**同源**
    //   （那边保留作二次防线：skip 关掉时它们仍然 `fail()`）。
    //   返回空串 = 可切 D-ABI；否则是"退回普通 thunk"的原因（进一次性覆盖报告）。
    //   ⛔ 这里不改任何 IR：真发射路径仍只由 `dabi_` 决定。
    std::string dabiUnsupportedReason(bool closure) const {
        if (!closure) {
            if (comp_.entries.size() != 1 || comp_.entries[0] != comp_.root)
                return "component must have exactly one entry (the root)";
            if (comp_.blocks.size() != 1) return "component must have exactly one block";
            const GenBlock& only = comp_.blocks.begin()->second;
            if (only.ea != comp_.root || !only.terminated || only.insns.empty() ||
                only.insns.back().op != Op::Ret)
                return "block must end with guest `ret`";
        }
        // ★ C2-7：intrinsic 根的 D 形态入口（`lintr_entry_<root>` → memmove → `dabiCommitAndReturn`）
        //   只在 **closure** 放行（固定 9 槽 live-in/out 的 `%g_out` 形状）；单根 D 没有 closure 的
        //   9 槽 live-out，无法安全走 `dabiCommitAndReturn` ⇒ 保留原拒因（⛔ 不半开 / 不发非法 `%g_out`）。
        if (structure_.intrinsic_roots.count(comp_.root) != 0 && !closure)
            return "intrinsic root is out of scope";
        for (const auto& bkv : comp_.blocks) {
            const GenBlock& b = bkv.second;
            if (inShimPage(b.ea)) return "shim stub page block entry";
            if (structure_.host_hook_eas.count(b.ea) != 0) return "host hook entry (@lift_host_hook)";
            if (structure_.plugin_init_eas.count(b.ea) != 0) return "plugin opcode init entry";
            for (const Insn& in : b.insns) {
                // ★ C2-1：段寄存器**操作数**门已删 —— D 体的 `readRegValue` / `writeRegValue`
                //   的 `RegClass::Seg` 分支走 `cpuGep()`，共用 x87 已落的按需 `%cpu` prelude
                //   （`dabi_cpu_needed_` / `offsetof(HostCtx, cpu)`），读写的是活 `X86.seg`。
                //   ⛔ 这里不得再按 `RegClass::Seg` 拒；1/2/4 字节内存大小门仍在 `unsupportedReasonOf`。
                if (const char* why = protoDabiNeedsCpuReason(in, closure)) {
                    return std::string(why) + " @ insn 0x" + hexEa(in.ea);
                }
            }
        }
        return std::string();
    }
    // ★ AOT v13 / S0（REQ-01M9R8E746D8MJPTZY00TDRZ7P）：`call` 的 resume 落在**本分量外**时，
    //   本帧唯一合法的收口 = HANDOFF `{0x40000000, resume}`（宿主从 resume 继续）。前提 = 宿主
    //   **真的**能从 resume 继续 ⇒ 它必须是派发表的一个入口（`lift_table.inc` 的一行 = 某个分量的
    //   `entries` 之一），且不是被丢弃的 leader / 不在桩页。
    //   ⛔ 不满足 ⇒ 调用点仍 `fail()`（响亮），⛔ 不放宽成"任何 resume 在外的都放行"。
    //   为什么 `ownerOf` 也要查：`entries_` 只说明"它该是入口"，`owner_` 说明"它真的被某个分量
    //   声明"（未声明 ⇒ 派发表里没有它 ⇒ 宿主那次派发是 `table misses` 响亮停）。
    bool resumeDispatchable(std::uint32_t ea) const {
        return entries_.count(ea) != 0 && ownerOf(ea) != 0 && dropped_.count(ea) == 0 &&
               !inShimPage(ea);
    }
    bool mustDispatchAt(std::uint32_t ea) const { return structure_.hook_eas.count(ea) != 0; }
    std::uint32_t ownerOf(std::uint32_t ea) const;
    // 宿主 `call` / `lift_dyn` 之后的**唯一** continuation 判据：
    //   `%r == 本次 call 的 resume EA` ⇔ 目标正常返回（它 `ret` 弹的就是我们压的那一格）
    //   ⇒ 在本宿主帧里 `br` 到 resume 块继续；否则它把控制权交给了别处 ⇒ 原样上抛 `ret i32 %r`
    //   （单调回退：goal 语义仍是"下一个 guest EA"，与今天的 trampoline 口径逐位相同）。
    void emitCallReturnCheck(const std::string& r, std::uint32_t resume);
    // `tail call` 到目标单元 + `ret i32 %r`（跨函数 jmp 的落点；LLVM 会把它变成 jmp）。
    void emitTailCallTo(std::uint32_t owner_root, std::uint32_t target);

    // ---- 指令计数（D2）/ 单指令宿主原语（T1c）----
    // flushTick：把**已经执行完**的条数一次 `lift_tick` 发出去（块边界 + 任何宿主调用之前）。
    void flushTick();
    // ---- 块内寄存器缓存（E2 / S2）----
    // 口径：`%st` 仍是**唯一真源**，缓存只在**块内**有效。
    //   · flushRegs()：把脏槽写回 `%st`（`reg_dirty_` 过滤 ⇒ 没写过就不发 store）；**不**清缓存
    //     （写回后缓存里的值仍等于 `%st` 里的值 ⇒ 后续 load 仍可命中）。
    //   · invalidateRegs()：整份作废（`lift_one` 之后 / 每个块开头 —— 前者的 `%st` 被整块回读，
    //     后者是"块开头的状态来自调用方"）。
    //   · syncBeforeHostCall()：`flushTick()` + `flushRegs()` —— **任何**宿主调用之前调它。
    // ★ `gpr_flush_mask`（`--gpr-live-flush`）：bit i = 1 ⇒ 槽 i 的 dirty 值要写回。
    //   缺省 0xFF = 今天的全量回填（EFLAGS 槽 8 不在掩码里，**恒写**）。被跳过的 dirty 槽也
    //   清脏：调用点只有"块出口"，目标块的 live_in 已证明它先写后读，本块到此结束。
    void flushRegs(std::uint8_t gpr_flush_mask = 0xFFu);
    void invalidateRegs();
    void syncBeforeHostCall();
    // ★ C2-2：D 体 mid-block canonical 同步（**唯一一份**；调用点只在 `dabi_` 分支）。
    //   · spillAllRegsToCanonical()：用 `loadReg` 取**当前 9 槽**（r0..r7 + EFLAGS，空缓存 ⇒ 入口值 /
    //     前驱 phi）全量写到 `%st`。⛔ 不是只写 dirty 的 `flushRegs()`，⛔ 不是会发宿主 tick 的
    //     `syncBeforeHostCall()`；⛔ 不清 `written_this_block_`。
    //   · reloadAllRegsFromCanonical()：清掉 `st_gep_` 后把 9 槽从 canonical 读回 SSA cache。必须紧接在
    //     `invalidateRegs()` 之后、该站点后续 `storeReg` / flags 写之前。
    //   · 每个 D invalidate 站点的顺序：spill →（条件分支/循环）→ invalidate → reload；生成期用
    //     `verifyProtoRepStoresCoverReload(..., "midblock")` 从已发射 IR 核对 spill store ⊇ reload load。
    void spillAllRegsToCanonical();
    void reloadAllRegsFromCanonical();
    // ---- GPR 回填过滤（`--gpr-live-flush`）----
    // 目标块可过滤 ⇒ `*kill` = "在目标入口已死"的 GPR（bit i）；不可过滤 ⇒ false（调用方用 0xFF）。
    // ⛔ §4 的 11 条否定清单（第一份实现；发射前逐条挡）。
    bool gprKillOfEdge(std::uint32_t target, std::uint8_t* kill) const;
    // 内部单目标边的 flush mask（不可过滤 ⇒ 0xFF；OFF ⇒ 0xFF）。
    std::uint8_t gprFlushMaskForEdge(std::uint32_t target) const;
    // `jcc` 两臂共用的 flush mask：**两臂都死**的槽才跳过（= live_in(t) | live_in(f)）。
    std::uint8_t gprFlushMaskForJcc(std::uint32_t target, std::uint32_t fall) const;
    // 块尾终结指令的 flush mask（只对 jcc / 单元内 jmp 收窄；其余 0xFF）。
    std::uint8_t blockExitGprMask(const Insn& term) const;
    // 块出口 flush：先按 mask 记账"真要跳过"的 (target, slots)（生成期硬检查的输入），再 flush。
    void flushBlockExit(const std::vector<std::uint32_t>& targets, std::uint8_t mask);
    // region B 的影子档（`--gpr-ssa-join-stats`）：在块出口 flush **之前**按 `join_flow_` 的
    //   `esc`/`avail`/`pos` 复算"这些 dirty 槽删不删"，只记计数（⛔ 不改 mask、不改 IR）。
    //   `mask` = S1 这次真正用的回填掩码（用来把"B 的增量"从"总收益"里扣出来）。
    void countJoinShadow(std::uint32_t block_ea, const std::vector<std::uint32_t>& targets,
                         std::uint8_t mask);
    // region B 的**发射档**（`--gpr-ssa-join`，Phase 1）：同一个 flush 点算"哪些 dirty 槽的
    //   store 要抑制"，并把这些槽的计数记进 `join_stats_`（B ON 时 `single` 桶 = 实际删除量）。
    //   返回 bit 0..7 的抑制掩码；B OFF ⇒ 0（一个字节都不改）。
    std::uint8_t joinExitSkipMask(std::uint32_t block_ea, const std::vector<std::uint32_t>& targets,
                                  std::uint8_t mask);
    // region B **Phase 2**（`--gpr-ssa-join` 且 phi 未关）：在 join 目标块的 `bb_<EA>:` 之后
    //   **紧跟**（块内第一条指令）发逐槽 `phi i32`。incoming = `exit_cache_[p].cache[s]`、
    //   label = `%bb_<p>`（`std::set<uint32_t>` 升序 ⇒ 确定性）；结果写进 `reg_cache_[s]` 并
    //   **标 clean**（与 A 的 seed 同一理由：⛔ 不让被删的值在下游重新物化）。
    //   ★ 发射集合 = `avail[Q] & live_true[Q]`（`avail` 现在是"每个前驱出口快照的**保证下界**"）：
    //     多发的是死 phi（安全），但**不能**只看"直接前驱真的抑制过 store"——pass-through 中间块
    //     没有 store 可抑制，会让 join 少一条 phi（B2 的静默丢值）。
    //   ★ 硬错不降级：任何被需要的入值缺快照 / 缺实际源 label / 一条边多义 ⇒ `fail("GPRSSA-PHI: …")`
    //     并点名 bb_Q / slot / bb_p。
    //   ★ incoming 的 label = `edge_src_label_[p][Q]`（实际 IR 源 label；可能在内联续接块里）。
    void emitJoinPhi(std::uint32_t block_ea);
    // ★ 插件私有 opcode `0x3F2` 的**一次性安装调用**（`GenStructure::plugin_init_eas` 的块入口）：
    //   块入口 tick=0、寄存器缓存空、槽位刚按 `need_in` 定过 ⇒ `syncBeforeHostCall()` 一条 IR 都不发；
    //   发 `call void @lift_plugin_opcode_init(ptr %cpu)`，然后按 `emitCallReturnCheck` 同一条纪律
    //   作废寄存器缓存 + 六位 flags 回 `FromBase`（宿主调用可能改 `%st`；这里虽然不改，但纪律不破）。
    //   ⛔ 只由 `emitBlock` 在 `bb_<EA>:` + `emitJoinPhi` **之后**调用（phi 必须是块内第一条）。
    void emitPluginInitCall();
    // ★ 固定 EA 的**宿主语义钩子**（`GenStructure::host_hook_eas` 的块入口）：skip-logo / recovery。
    //   注入位置 / 纪律与 `emitPluginInitCall()` 逐条相同（块入口 tick=0、缓存空 ⇒ `syncBeforeHostCall()`
    //   零条多余 IR）；`id` = 0（recovery）/ 1（skip-logo）。
    //   ⛔ 只由 `emitBlock` 在 `bb_<EA>:` + `emitJoinPhi` **之后**调用（phi 必须是块内第一条）。
    void emitHostHookCall(std::uint8_t id);
    // Phase 2 的 label 级硬校验（读已发射的 IR 文本；⛔ 不是按 owner 折叠的 `verifySsaPredsAgainstIr`）：
    //   ① 只认 `%bb_<EA>` 形式的 incoming；② 每个 phi 块的 incoming label 集合必须**等于** `preds_`
    //   （去重、无缺无多）；③ phi 行必须在 `bb_` 标签后连续出现（块内第一条）；④ 单前驱块不得有 phi。
    void verifyJoinPhiAgainstIr();
    // `--gpr-live-stats`：在**块出口**的 flush 之前记下还脏的 GPR 掩码。同一块可能 flush 多次
    //   （`emitBlock` 块尾 + `emitJcc`/`emitEdge`），**只记第一次真正的出口**（`gpr_exit_recorded_`）：
    //   第二次的 dirty 已空，覆盖会把"退化 jcc"的跳过记成 0（复审 B.5 undercount 的机制）。
    void recordExitMaskIfStats();
    // §4 的**第二份**否定清单（⛔ 不调用 gprKillOfEdge / localBlockEdge）：命中 = 本来就不许过滤。
    bool gprBoundaryDenyIndependent(std::uint32_t target) const;
    // §2.4 的生成期硬检查（读**已发射的 IR 文本**，与 `gprRWOf` 不共享代码）：
    // 每条被跳过的 (edge, slot)，目标块沿后继闭包第一次访问必须是 store（或宿主屏障/`ret` 之前
    // 必须已经 store）；否则 `exit 1` 并点名 EA/slot。
    void verifyGprSkipsAgainstIr();
    // ★ D 体 mid-block canonical 同步的不变量（读**已发射的 IR 文本**）：spill 区间的 canonical
    //   store 槽集合必须覆盖 reload 区间的 load 槽集合。`tag` 只用于报错前缀（rep / midblock）。
    //   最初只服务 rep（`@lift_proto_rep_bulk` 前 ↔ `st_done_*` 合并点 reload，C2-2 起推广到
    //   cmpxchg / mem-dest shift / shld-shrd / scas-cmps 的 D invalidate 站点）。⛔ 不读发射器计数器
    //   （否则删掉一条 store 语句判据不会跟着变 ⇒ 恒真）。
    void verifyProtoRepStoresCoverReload(std::uint32_t ea, std::size_t store_begin,
                                         std::size_t store_end, std::size_t load_begin,
                                         std::size_t load_end, const char* tag);
    // ★ 2026-12-04：不 inline 的形态 = 生成期硬失败（`fail()` ⇒ lift-gen exit 1）。
    //   `lift_one` 已拆除；⛔ 不要再加"退回解释器"的分支。
    bool checkSupported(const Insn& in);
    // ★ C2 原子闸：inline 的 guest 原子 RMW 前先判"主线程 / 音频 feeder"，否则 U / 旧体跳到函数尾
    //   `lift_stop(…, kLiftStopAtomic)`；C2-4 起 D closure 走 inline `emitProtoHaltExit`。
    //   判据与 `guestAtomicKindOf` 同一份（发射侧只用它定位站点）。
    void emitAtomicGate(const Insn& in);

    // ---- region 内 SSA 第一级（`--gpr-ssa` / `--gpr-ssa-stats`）----
    // 判据只有一份（契约 §2 + 父级裁决 ③）：`buildSsaGraph()` 在 `run()` 的块循环之前算
    //   preds/succs（distinct **guest 块**，唯一来源 = `genBlockEdges`；内联子块的边由
    //   `generate` 时记的 `inline_owner_` 在 IR 对账里折回所属块）。
    // ★ A 级 = **只做 load 侧**（父级裁决 ①）：`cacheFree` 决定目标块入口要不要恢复前驱快照；
    //   flush / store 一条都不动。
    void buildSsaGraph();
    bool cacheFreeCore(std::uint32_t p, std::uint32_t q) const;
    bool cacheFree(std::uint32_t p, std::uint32_t q) const { return a_on_ && cacheFreeCore(p, q); }
    // ★ B 级证据（**不是** A 的行为）：如果按"唯一后继 + 目标可 seed"跳整条 flush 会省多少。
    //   保留它只为把"为什么 A 拿不到 store"（39,461 / 24,710 / 13,745）算给报告。
    bool flushSkipWouldBeFree(std::uint32_t p) const;
    // stats 用：一条本地静态边被 deny 的**第一原因**（顺序与 `cacheFreeCore` 一致）；nullptr = 可 seed。
    const char* cacheDenyReason(std::uint32_t p, std::uint32_t q) const;
    // 块出口快照：`{reg_cache_[0..7]}`（slot 8 / `st_gep_` **不跨**）。
    //   ★ B ON 只删 store 行、seed **标 clean**（§`joinExitSkipMask` 的注释）⇒ 快照只需要 SSA 名；
    //     在 `flushRegs` **之后**拍（flush 不动 cache）与原 A 的落点逐字节一致。
    void snapshotExit(std::uint32_t ea);
    std::uint8_t dirtyGprMask() const;
    // 父级裁决 ③：从**已发射的 IR 文本**数每个被 seed 的 `bb_<EA>` 的 distinct 前驱，
    //   先把内联子块 label 折成**所属 guest 块**，再与 `preds_` 对账；不一致 ⇒ 生成期硬错。
    void verifySsaPredsAgainstIr();

    // ---- 指令 ----
    void emitBlock(const GenBlock& block);
    void emitInsn(const Insn& in);
    void emitAlu(const Insn& in);
    void emitIncDec(const Insn& in);
    void emitShift(const Insn& in);
    void emitShiftReg(const Insn& in);
    void emitMul(const Insn& in);
    void emitBitTest(const Insn& in);
    void emitBitScan(const Insn& in);
    // ---- 2026-11-15（本轮：`lift_one` 调用点 → 0）----
    // 每条都照抄解释器的 handler（`文件:行` 写在定义处）；⛔ 不发明第二份语义。
    void emitStop(const Insn& in, std::uint32_t kind);   // Hlt/Int3/Int/Other/Invalid → `lift_stop`
    void emitImul(const Insn& in);                       // `exec_integer.cpp:214-268`
    void emitDivIdiv(const Insn& in);                    // `exec_integer.cpp:270-332`（#DE）
    void emitString(const Insn& in);                     // `exec_string.cpp:219-304`
    void emitShldShrd(const Insn& in);                   // `exec_integer.cpp:157-183`
    void emitCmpxchg(const Insn& in);                    // `exec_integer.cpp:414-427`
    void emitCpuid(const Insn& in);                      // `exec_integer.cpp:595-614`
    void emitPacked(const Insn& in);                     // `exec_fpu.cpp:470-920`
    void emitSse(const Insn& in);                        // `exec_fpu.cpp:1020-1259`
    // MMX/SSE 的向量读写（与 `pkLoad`/`pkStore` 同一份形态判据）：统一载成 `<16 x i8>`。
    //   · `mm`（`RegClass::X87`）⇒ 固定物理槽的低 8 字节（⛔ 不过 `phys()`，见 `exec_fpu.cpp:518-522`）
    //   · `xmm` ⇒ `%cpu + kXmm + 16*idx`
    //   · `m32/m64/m128` ⇒ guest 内存（align 1）
    std::string vecLoad(const Operand& op, int* bytes);
    void vecStore(const Operand& op, const std::string& v, int bytes);
    std::string cpuBytePtr(std::uint64_t off);
    // 通用：把 `<16 x i8>` 按 lane 类型 bitcast / 还原
    std::string bc(const std::string& v, const char* ty);
    // x87 的 10 字节扩展格式（`fpu_bridge.cpp:27-50` 的 m80ToDouble）与其反向（`:52-...`）
    std::string m80ToDouble(const std::string& p);
    void doubleToM80(const std::string& v, const std::string& p);
    // 环境 / 保存区（`exec_fpu.cpp:337-379`：doSaveEnv / doLoadEnv / doFnsave / doFrstor / doFninit）
    void emitX87SaveEnv(const MemOperand& m, bool with_regs);
    void emitX87RestoreEnv(const MemOperand& m, bool with_regs);

    // ---- x87（D49：状态在 `%cpu` 里；偏移契约见 `runtime/x87_layout.h`）----
    // ★ 语义真源 = `exec_fpu.cpp` 的 `execFpu`（解释器臂）。这里逐条照抄它的**状态机**：
    //   8 个 double 槽 / TOP / tag word / 状态字 C0..C3 / 控制字（PC 无效，RC 只给 fist*/frndint）。
    //   ⛔ 算术用普通 LLVM 浮点指令（`fadd double` / `fmul double` / `fptosi`…），⛔ 不调宿主 helper。
    //   ★ 只有"超越函数 + fprem/fscale/fxtract/fxam"走宿主 helper `@lift_x87_sem(ptr, i32)`：
    //     它们在本语料合计 <100 次/300 帧，且实现在 `exec_fpu.cpp` 里**同一份**（⛔ 不重写公式）。
    std::string cpuGep(std::uint64_t off);
    std::string x87LoadU16(std::uint64_t off);
    void x87StoreU16(std::uint64_t off, const std::string& v);
    std::string x87LoadTop();
    void x87StoreTop(const std::string& v);
    std::string x87Phys(int logical);
    std::string x87SlotPtr(int logical);
    std::string x87LoadSt(int logical);
    void x87StoreSt(int logical, const std::string& v);
    std::string x87TagBitsAt(int logical);  // i16：(tag >> (2·phys)) & 3
    void x87WriteTagSlot(int logical, int known_zero);  // known_zero: -1 未知 / 0 valid / 1 zero
    void x87SetTagEmpty(int logical);
    void x87SetCC(const std::string& c0, const std::string& c1, const std::string& c2,
                  const std::string& c3);
    // status |= （异常位 | ES）—— ES（0x0080）= 状态字里任一异常位非零（任务 0 / D55）
    void x87OrStatus(const std::string& bits, const std::string& why = std::string());
    // ★ 任务 0：上溢 / 下溢的**同一份判据**（与 `fpu_bridge.cpp` 的
    //   `x87RaiseOverflowUnderflow` 逐条对应）：
    //     OE ⇐ `r` 是 ±inf 且 `a`、`b` 都有限（⇒ 运算上溢，不是 inf 传播 / 除零）
    //     UE ⇐ `r` 是次正规（`|r| < DBL_MIN && r != 0`）
    //   `not_zero_den` 非空时（`fdiv`/`fdivr`）⇒ OE 还要 `not_zero_den` 为真（除零是 ZE）。
    //   PE **恒 0**（⛔ 不发射任何 PE 判据；见 `fpu_bridge.h` 文件头 §5）。
    void x87RaiseFloatFlags(const std::string& a, const std::string& b, const std::string& r,
                            const std::string& not_zero_den = std::string());
    void x87SyncTop();                          // 状态字的 TOP 镜像（解释器 syncStatus 同一条）
    void x87Push(const std::string& val, int known_zero);
    void x87Pop();
    void x87StoreConst(double v);  // 已知零性 ⇒ tag 位常量（省一条 fcmp）
    std::string x87LoadMemF64(const MemOperand& m);
    void x87StoreMemF64(const MemOperand& m, const std::string& v);
    std::string x87LoadMemF32(const MemOperand& m);
    void x87StoreMemF32(const MemOperand& m, const std::string& v);
    std::string x87ToInt(const std::string& v, unsigned size);  // 按 RC 四档 + 越界钳制
    void x87FistStore(const Insn& in);
    void emitX87(const Insn& in);
    void emitX87Arith(const Insn& in);
    void emitX87Compare(const Insn& in, bool pop_after, bool quiet);
    void emitX87CmpEflags(const Insn& in, bool pop_after, bool quiet);
    void emitX87Fcmov(const Insn& in);
    void emitX87HelperCall(const Insn& in);
    std::string x87CondValue(const Insn& in);

    void emitTerminator(const Insn& in);
    void emitCall(const Insn& in);
    void emitJcc(const Insn& in);
    void emitRet(const Insn& in);
    void emitTrap(const Insn& in, const char* reason);
    // ---- P2a / P2b：单函数 D-ABI 原型（P2b v1：specialized body + generic thunk）----
    //   `emitProtoSupport` = 类型 / declare / `@lookup_entry` / `@lift_enter`（一个 `.ll` 一份）；
    //   `finalizeProtoV1`  = 把后置的 header / live-in prelude 插进 specialized body，再发 thunk / wrapper；
    //   `emitProtoThunk`   = generic thunk（canonical → `%g_F_in` 装载 + 调 specialized + `%GuestRet`）；
    //   `emitProtoWrapper` = **同名旧 ABI wrapper**（`LiftFn` 签名不变；host 边界按字段同步）；
    //   `dabiCommitAndReturn` = specialized body 出口：live-out payload + status/detail（`%g_F_out`）。
    void emitProtoSupport();
    // ★ AOT v13 / S1b：`%ShimOut` 类型 + 每个被选槽一个 `define internal @shim_p0_<slot>` 薄壳。
    void emitProtoShimShells();
    // ★ AOT v13 / S4a：`%GuestOut` + `@lift_call_guest_sync`（宿主 → guest 的**同步调用**；
    //   设计 §13.3.4）。一个 `.ll` 一份；与 `@lift_enter` 在同一个 support chunk。
    void emitProtoCallGuestSync();
    void finalizeProtoV1();
    void emitProtoThunk();
    void emitProtoWrapper();
    void dabiCommitAndReturn(const std::string& target);
    // ★ U→D gate（父级裁决）：U 分量 in-frame 的 call / tail call 到 **D 分量的 root**
    //   必须执行 callee 的 U 体（`@lift_old_<root>`）；只有 trampoline 派发
    //   （派发表 root entry → `@lift_cc_<root>` 的 `pd_go`）才允许进 D 体。
    //   目标是非 root 入口时**不改道**：`lift_cc_` 的 `pd_old` 本来就落 U 体。
    //   D 体内部的 D→D / D→U 不走这里（`emitCall` 在 `dabi_` 时早退到 `emitProtoCall`）。
    //   返回 callee 符号名；若 U 分量里仍是 `@lift_cc_`（无 U 体 / gate 被改回）⇒ 点名 fail。
    std::string uCallCallee(std::uint32_t owner_root, std::uint32_t target);
    // ★ P2b-2：闭包的 9 槽 / 多块 / D→D。
    void emitProtoPhi(std::uint32_t block_ea);
    void emitProtoCall(const Insn& in);
    // ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：**被选槽**的 `call [IAT 槽]` 站点 ⇒
    //   13.3.2 的真调用形状（压返回地址 → `call %ShimOut @shim_…` → status 0 ⇒ 落回 SSA → `br bb_<resume>`）。
    //   ⛔ 只由 `emitProtoCall` 在"槽 ∈ `structure_.shim_shell_slots`"时进入；其余站点一个字节都不变。
    void emitProtoCallShell(const Insn& in, std::uint32_t slot_ea);
    // ★ D→U 真调用（`A′`）：静态 guest call（S5/B）在**闭包档**走
    //   `syncBeforeHostCall()` → `call %GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret)`。
    //   status 0 ⇒ 9 槽全部落回 `reg_cache_` + `bb_<ret>`（或非本地 → HANDOFF(ret)）；
    //   非 0 ⇒ 原样把 helper 的 status/next/9 槽装进 `%g_<root>_out` 上抛。
    //   ⛔ 不改 U 体 ABI / D→D / shim 薄壳；目标不是 D root（D root 已在 d2d 分支）。
    void emitProtoCallGuest(const Insn& in, std::uint32_t target);
    void emitProtoStop(const Insn& in);
    // ★ C2-3：D closure 的 mid-block 停机冷块（div/idiv #DE；C2-4/5 可复用）。
    //   从分支点发射一个 `put()` 记账的内联冷块：按 kind 决定 `@lift_proto_fault_commit` →
    //   `@lift_proto_stop(ptr %host, ea, kind)` → 当前 9 槽 + eip 写 canonical → `%g_<root>_out`
    //   （status 1 / detail ea / 9 槽）→ `ret`。⛔ 不内联复用 `emitProtoStop`（它的 `trapped_` /
    //   `flushTick()` 归零 `pending_ticks_` / `st_store_lines_` / `put` 等发射期副作用会污染正常臂）。
    void emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind);
    // ★ P2b-2：把本帧 9 槽 + eip 提交到 canonical，并返回 HANDOFF（detail = next EA）。
    //   ★ AOT v13 §13.3.5：跨分量 `jmp` / `call` resume 在本分量外 —— **所有** HANDOFF 都是这
    //     一种形状（本帧明确放弃，宿主派发循环从 target 继续）。⛔ 不再有"在同一个宿主调用里
    //     把余下的帧跑完"的收口（S5b 删除），也⛔ 不在发射器里铸造 status 0。
    void emitProtoHandoff(std::uint32_t target, HandoffKind kind = HandoffKind::Other);
    // ★ S5 前置 D（父单 S5 `REQ-01M9R2K8N6WDR7M2577GY3MGVA`）：**动态目标**（运行期才知道）的
    //   HANDOFF —— detail / eip 都是 SSA 值。语义与上面静态版**逐字相同**（同一份实现）：
    //   9 槽 + eip 提交 canonical → `{0x40000000, detail}`，本帧**明确放弃**，由宿主派发循环
    //   从动态目标继续。⛔ 静态版的行为不因这个重载改变。
    void emitProtoHandoff(const std::string& target_ssa, HandoffKind kind = HandoffKind::Other);
    // 上面两个入口的**唯一实现**（⛔ 不要复制第二份收口形状）：
    //   `target_operand` = 写进 eip / detail 的 IR 操作数（常量文本或 SSA）。
    void emitProtoHandoffImpl(const std::string& target_operand, HandoffKind kind = HandoffKind::Other);
    // ★ 2026-12-14（S2）：D 体静态跨分量出口的**同帧真转移**（目标是 D root ⇒ 直呼 `@g_<t>_s`）。
    //   目标资格判定唯一一份 = `protoTailKindOf`；环闸口集合在 `ir_target_.proto_tail_cycle_sites`。
    ProtoTailKind protoTailTargetKind(std::uint32_t ea) const;
    bool protoTailIsCycleSite(std::uint32_t target) const;
    bool protoTailConvertible(std::uint32_t target) const;
    // 返回 true = 本站点已处理（发真转移 / 环闸口发 CycleKeep HANDOFF）；false = 调用点落回 HANDOFF。
    bool tryProtoTailTransfer(std::uint32_t target, bool jcc_bucket);
    void emitProtoTailTransferDroot(std::uint32_t target);
    // ★ 2026-12-14（S3）：目标 = 非 root / U entry ⇒ 复用 `@lift_call_guest`（并在 status 0 之外的
    //   status 0 返回路径写 canonical.eip = `%nx` —— U 体的 `ret` 不更新 cpu.eip）。
    void emitProtoTailTransferUref(std::uint32_t target);
    // ★ P2b-3 / M1：闭包 mode 的 `bb_exit_<EA>` **就地**发（唯一 label），⛔ 不再在函数尾用"最后一个块"
    //   的缓存（review M1：`%t128` 定义在另一个后继、不支配 `bb_exit_4E7860`）。判据与 `labelFor`
    //   的 exit 分支**同一份**（`protoExitTarget`）；`emitProtoHandoff` 用的就是分支点当刻的缓存。
    bool protoExitTarget(std::uint32_t ea) const;
    // ★ P3.5 / M3：`dabiCommitAndReturn` 的**站点号**（每次 `ret` 一个，保证出口 label 唯一）。
    //   一个 component 可以有多个 `ret` 块（0x40C210 = 5 个）⇒ 写死 label 会发出重复块名。
    int proto_ret_site_ = 0;
    // ★ P2b-4：跨分量 jcc / jmp 的**一次性**读数（裁决依据，见 `run()` 的闭包收尾）。
    std::string proto_cross_exits_;
    // ★ P2b-3 / M2：延迟 phi 的占位 token。块按 EA 升序发射 ⇒ 回边前驱 / join 的某些前驱**还没发**，
    //   旧代码静默取 `v1EntryValue`（一旦路径变活就是错值）。这里先记 token，全部块发完后按前驱
    //   `exit_cache_` 文本替换（单前驱不需要 phi 指令：前驱支配它；多前驱照常发 phi）。
    struct ProtoPhiFill {
        std::string token;
        std::uint32_t pred = 0;
        int slot = 0;
    };
    std::vector<ProtoPhiFill> proto_phi_fills_;
    // ★ C2-x87（verifier 根因）：回边 / self-edge 的 IR 源 label 在 phi 发射时可能还没登记
    //   （EA 升序；x87 内联续接 label 是 `x87p_cont_*` 而不是 `bb_<p>`）。先记占位 token，全部块
    //   发完后从 `edge_src_label_` 解析；缺失 / 多义 ⇒ 生成期硬错（⛔ 不再猜 `bb_<p>`）。
    struct ProtoPhiLabelFill {
        std::string token;
        std::uint32_t block = 0;
        std::uint32_t pred = 0;
    };
    std::vector<ProtoPhiLabelFill> proto_phi_label_fills_;
    // ★ 实际发过 proto phi 的块（根块必须有回边时必在其中；生成期守卫 `run()` 用它点名）。
    std::set<std::uint32_t> proto_phi_blocks_;
    void resolveProtoPhiLabelTokens();
    void resolveProtoPhiTokens();
    // ★ P2b-3 / M2：本块写过哪些槽（bit i）。块内 `invalidateRegs()` **不清**它 —— 那正是
    //   "写过之后被清掉"的判据（review M2）；只有 `emitBlock` 的块首清。
    //   ★ P2b-4 / P3-M1：**必须覆盖 slot 8（EFLAGS）** —— `1u << 8 = 0x100`，`uint8_t` 会截成 0
    //   ⇒ flags 的"本块写过"永远丢失，commit / payload 会静默拿入口 flags 顶替（正是 M2 要挡的形状）。
    //   9 bit ⇒ `std::uint16_t`（+ 下面的 static_assert；⛔ 不要再退回 8 bit / ⛔ 不要用 `uint8_t` 拼两个）。
    std::uint16_t written_this_block_ = 0;
    static_assert(sizeof(std::uint16_t) * 8 >= 9,
                  "written_this_block_ 必须覆盖 9 个槽（GPR0..7 + EFLAGS@8）");
    // ★ P2b-3 / M3 的块内 touched 计数基线已随 C2-6 删除；D→D 判据 = `loadReg` 当前值-or-fail。
    std::uint64_t st_gep_lines_ = 0;  // 本分量发出的 `%st` GEP 行数（诊断/统计；C2-6 起不再作 D→D 判据）
    std::string v1EntryValue(int slot);
    std::string fnName() const { return fn_name_.empty() ? genFunctionName(comp_.root) : fn_name_; }
    // `%t = getelementptr i8, ptr <base>, i64 <off>`（P2b：字段同步的逐字 GEP；⛔ 不是 typed GEP）。
    std::string protoGep(const std::string& base, long long off);
    // live-out 槽（本函数写过的槽），按槽号升序 —— `%g_<F>_out` payload 与 canonical 提交的唯一顺序。
    std::vector<int> protoLiveOutSlots() const;
    const char* unsupportedReason(const Insn& in) const;
    const GenComponent& comp_;
    const std::set<std::uint32_t>& entries_;
    // ★ §4-2/§4-3 的入口判据 = **派发入口集**（含 D21 跳表 case）；⛔ 不是 `entries_`。
    const std::set<std::uint32_t>& gpr_entries_;
    const std::set<std::uint32_t>& dropped_;  // 被丢弃的派生 leader（没有块 ⇒ 边发 `ret i32`）
    const std::map<std::uint32_t, BlockFlags>& flags_;  // ★ S3-c：块首 EA → 活性（全部块，全局一份）
    const GenStructure& structure_;                      // ★ S7：结构翻译的判据结论（全局一份）
    const std::map<std::uint32_t, std::uint32_t>& owner_;  // ★ S7：入口 EA → 单元根
    GenEmitStats* stats_;
    std::vector<GenUnsupported>* unsupported_;
    // ★ 本单：`define` 行的 `#0 {` 与 `emitPrologue` 的 `attributes #0 = {...}` 是**同一份**取值
    //   （都由 `lift-gen --ir-target-*` 传进来）。`empty()` ⇒ 定义行与今天逐字节相同（⛔ 不发 `#0`）。
    const GenIrTarget& ir_target_;
    std::string body_;
    // ★ §2.4 的检查输入：完整 store 集合的那份文本（只在 `--gpr-live-flush` 时维护）。
    std::string off_body_;
    bool track_off_body_ = false;
    int tmp_ = 0;
    std::set<std::uint32_t> exit_ea_;  // 需要单独 `ret` 块的入口 EA（jcc 的两个出口）
    int closure_exit_id_ = 0;          // ★ P2b-3：闭包出口块的唯一后缀（就地发）
    // ★ 块内寄存器缓存（E2 / S2）：下标 = `LiftRegs` 的 dword 下标（0..7 = GPR，8 = EFLAGS@+32）。
    //   非空 = 该槽的**当前值**（一个 i32 SSA 值名，不一定已经在 `%st` 里）；`reg_dirty_` = 还没写回。
    //   ★ EFLAGS 与 GPR 走**同一套**槽（索引 8）—— 这正是"只搬一次，而不是每条指令整份搬"的落点。
    std::string reg_cache_[9];
    bool reg_dirty_[9] = {false, false, false, false, false, false, false, false, false};
    // ★ A3：`%st + 4*i` 的 GEP 值（**块内**缓存；空 = 还没发过）。
    //   为什么块内有效就够：GEP 是纯计算（不读不写内存），唯一要求是**支配**使用点 ——
    //   "首次使用时发射"保证同一块里后面的使用都在它之后；块入口 / `lift_one` 之后由
    //   `invalidateRegs()` 清空（⛔ 不复用别的块里定义的值，那会是不支配的 SSA 使用）。
    std::string st_gep_[9];
    // ★ 2026-12-09（P2a · `--tick-inline`）：`%cpu + kInsns` 的 GEP 值（每函数**一条**，`entry` 里发）。
    //   空 = 本函数没开内联（或还没跑到 `run()` 的 entry 段）。
    //   为什么每函数一条就够：`entry` 支配所有 `flushTick()` 站点（`switch` 从 `entry` 出发；
    //   `bad` 只 trap），GEP 又是纯计算 ⇒ 全函数复用一个 SSA 值，而不是每站点一条。
    std::string insns_ptr_;
    // ---- P2a / P2b：单函数 D-ABI 原型（P2b v1）----
    //   `dabi_` = 本 component 命中 `--proto-dabi`。specialized body **不从 canonical load**：
    //   块内第一次读某槽 ⇒ 该槽是 live-in（记为 `%g_<F>_in` 的一个字段，由 prelude 的
    //   `extractvalue` 绑到占位 SSA 名）；块内写某槽 ⇒ 该槽是 live-out（`%g_<F>_out` 的 payload）。
    bool dabi_ = false;
    bool dabi_closure_ = false;  // ★ P2b-2：小闭包的 9 槽过渡 ABI + 多块 phi + D→D
    // ★ C2-x87：D body 里**实际发射了引用 `%cpu` 的 IR** 时置位（唯一 prelude 的判据，
    //   由 `finalizeProtoV1` 读取）。在发射点置位（`emitX87` 入口 / `cpuGep` /
    //   `storeMemAt` 的 `@lift_note_write(ptr %cpu)`），⛔ 不是按指令形状猜测；
    //   `dabi_` 门控 ⇒ U 体不置位、不发 prelude。
    bool dabi_cpu_needed_ = false;
    void noteDabiCpuUse() {
        if (dabi_) dabi_cpu_needed_ = true;
    }
    bool old_body_ = false;      // ★ P2b-2 / U→D gate：发一份旧 ABI body（`lift_old_<EA>` = U 体）
    bool has_old_body_ = false;  // ★ 闭包里**每个** D 分量都发（判据 = dabi_ && dabi_closure_）
    bool emit_proto_support_ = true;
    // ★ split>1 全闭包：shim 壳在 split>1 时必须**外部 linkage**（定义一次在 part0，其它份 declare）；
    //   split=1/OFF 保持 `define internal`（单文件字节不变）。
    bool split_external_support_ = false;
    std::string fn_name_;        // 空 = `genFunctionName(comp_.root)`；old body 用 `lift_old_<EA>`
    std::string v1_in_[9];                              // 槽 → live-in 占位 SSA 名（空 = 尚未被读）
    bool v1_in_used_[9] = {false, false, false, false, false, false, false, false, false};
    bool v1_written_[9] = {false, false, false, false, false, false, false, false, false};
    std::vector<int> v1_in_order_;                      // live-in 字段顺序（首次读的顺序）
    std::size_t v1_fn_start_ = 0;                       // body_ 里 specialized body 的起点
    std::size_t v1_prelude_pos_ = 0;                    // body_ 里 `%st` / extractvalue 的插入点
    // ★ S3-a：六个 flags 位的三态槽（下标 = EFLAGS 位位置：0=CF 1=PF 2=AF 3=ZF 4=SF 5=OF）。
    enum class Slot : std::uint8_t { FromBase, Value, Poison };
    Slot slot_[6] = {Slot::FromBase, Slot::FromBase, Slot::FromBase,
                     Slot::FromBase, Slot::FromBase, Slot::FromBase};
    std::string slot_val_[6];  // 只有 `Slot::Value` 有意义
    // ★ S3-b / S3-c：融合账。`bit_owner_[b]` = 本块内最后一条写过该位的指令下标（-1 = 本块内没有写者）；
    //   `cmp_recs_[i]` = 第 i 条指令若是 cmp/test 时**当刻**的 SSA 操作数（⛔ 不用 `const Insn*` 重算：
    //   寄存器可能已经被后面改过，融合要的是**生产者那一刻**的值）。
    //   ★ 融合判据由后向扫描给出（`fuse_from[i]` = 生产者下标），前向发射处只做**一致性校验**
    //   （`fuse_from` 说能融 ⇒ `bit_owner_`/`cmp_recs_` 必须对得上，否则生成期硬错）。
    int bit_owner_[6] = {-1, -1, -1, -1, -1, -1};
    struct CmpRec {
        bool valid = false;
        int index = -1;
        Op op = Op::Invalid;
        std::string a, b, r;
        unsigned size = 4;
    };
    std::vector<CmpRec> cmp_recs_;  // 与 block.insns 同长（每块重新赋值）
    // ★ S3-c：当前块的活性（块尾要物化哪些位 / 每条写者的掩码 / 融合候选）。
    const BlockFlags* fb_ = nullptr;
    std::uint8_t need_out_ = 0;
    int cur_index_ = -1;  // 当前发射的指令在本块 `insns` 里的下标（-1 = 不在块内）
    // `emitAlu` 在发射 cmp/test 时把操作数记在这里，`recordFlagsWrites` 再挂上指令下标。
    struct CmpOps {
        Op op = Op::Invalid;
        std::string a, b, r;
        unsigned size = 4;
    };
    CmpOps cmp_ops_;
    // ★ 2026-11-15：条件写者的 `deliverBit` 门（非空 ⇒ `deliverBit(b, v)` 变成
    //   `deliverBit(b, select(guard, v, 旧值))`）。用在"整条指令可能一条都不执行"的站点
    //   （`rep scas/cmps` 的 ECX==0、`shld/shrd`/`rcr` 的计数 0）。空 = 不设门（绝大多数字段）。
    std::string deliver_guard_;
    // 生成期硬错（⛔ 不许静默）：`emitModule` 检查它并返回 false。
    bool failed_ = false;
    std::string fail_why_;
    std::uint32_t cur_ea_ = 0;  // 当前发射的 guest 指令 EA（只用于错误信息）
    // ★ 挂账的**已执行**条数（D2）：每发射完一条 guest 指令 +1，在块边界 / 宿主调用之前 flush。
    //   `lift_one` 的那一条只在**成功**路径上算（失败 ⇒ 停机，与解释器"失败的这条不算执行过"同口径）。
    int pending_ticks_ = 0;
    // ★ `lift_one` 的两个出口：`lo_ok_<n>` 在块内继续，`lo_halt_<n>` 收集起来在**函数尾**统一发
    //   （不能就地发：`ret` 之后的指令会被 LLVM 当成不可达块的新指令）。序号 = 发射顺序 ⇒ 确定性。
    // ★ 2026-11-15：停机出口（label, EA, `@lift_stop` 的 kind；kind = 0xFFFFFFFF ⇒ 只发 `ret kLiftHalt`）。
    struct HaltSite {
        std::string label;
        std::uint32_t ea;
        std::uint32_t kind;
    };
    std::vector<HaltSite> halt_labels_;
    int label_id_ = 0;
    // ★ `emitTrap` 之后**必须**停止发射本块（P5：`unreachable` 后面再发指令 = 非法 IR）。
    //   机械判据（而不是"今天到不了"的隐式不变量）。
    bool trapped_ = false;
    // ---- GPR 回填过滤（`--gpr-live-flush` / `--gpr-live-stats`）----
    // 块首 EA → `live_in`（bit i = GPR i 在块入口活着）。nullptr = 两个开关都关 ⇒ 所有 mask = 0xFF。
    const std::map<std::uint32_t, std::uint8_t>* gpr_live_ = nullptr;
    GprLiveStats* gpr_stats_ = nullptr;
    std::uint32_t cur_block_ea_ = 0;  // 当前发射块的块首 EA（只给 stats 记块出口 dirty 掩码）
    // 块首 EA → 块出口时**还脏**的 GPR 掩码（stats 的分母面；**只记第一次真正的出口**）。
    std::map<std::uint32_t, std::uint8_t> gpr_exit_mask_;
    // 已记过出口掩码的块（`recordExitMaskIfStats` 的 once 判据）。⚠ 块出口 flush 会被调两次
    //   （`emitBlock` 块尾 + `emitJcc`/`emitEdge`），第二次 dirty 已空 —— 不记 once 的话 stats 会把
    //   "退化 jcc 的 undercount" 记成 0（复审 B.5 的机制 2）。
    std::set<std::uint32_t> gpr_exit_recorded_;
    // 在块**中途**停机的块（`emitStop` 时后面还有不可达后缀）：它的 `b.insns.back()` 不是真实出口，
    //   stats 必须按"全量 flush"归类（复审 B.5 的机制 1：`stmxcsr` 后面的不可达 Jcc 被当成出口）。
    std::set<std::uint32_t> gpr_stopped_mid_;
    // 真要跳过的 (前驱块 EA, 目标块 EA, 槽集合)。§2.4 的生成期硬检查按它逐条验。
    struct GprSkipped {
        std::uint32_t pred = 0;
        std::uint32_t target = 0;
        std::uint8_t slots = 0;
    };
    std::vector<GprSkipped> gpr_skipped_;
    // 本分量实际发射的 `%st` store 行数（= `--gpr-live-stats` 的分母；188,029 口径可复算）。
    std::uint64_t st_store_lines_ = 0;
    // ---- region 内 SSA 第一级（`--gpr-ssa` / `--gpr-ssa-stats`）----
    bool a_on_ = false;                // `--gpr-ssa`（缺省 false）：**只做 load 侧 seed**
    // ---- region B Phase 1（`--gpr-ssa-join`）：单前驱 store 删除 ----
    //   ★ 硬依赖 A（CLI / emitBodies 都核）⇒ b_on_ 恒蕴含 a_on_。
    bool b_on_ = false;
    // ---- region B Phase 2（`--gpr-ssa-join` 且 `gpr_ssa_phi`）：join 处发 phi ----
    //   ★ 独立计数器 `%pN`：⛔ 不占 `tmp_`（否则 Phase 1 的"摘掉 store 行后逐字节相同"失效）。
    bool phi_on_ = false;
    int phi_tmp_ = 0;
    std::string phiTmp() { return "%p" + std::to_string(phi_tmp_++); }
    // ★ B1：guest 边 `(pred 块, 目标块)` → 实际发出这条 `br` 的 IR label（可能是内联续接 label，
    //   如 `x87p_cont_*` / `st_done_*` / `dv_done_*`）。phi 的 incoming 必须写它。
    std::map<std::uint32_t, std::map<std::uint32_t, std::set<std::string>>> edge_src_label_;
    std::string cur_ir_label_;  // `put()` 维护的当前 IR label（不含 `%`）
    void noteGuestEdge(std::uint32_t target) {
        if (cur_ir_label_.empty()) return;
        edge_src_label_[cur_block_ea_][target].insert(cur_ir_label_);
    }
    std::set<std::uint32_t> ssa_phi_;  // 实际发过 phi 的目标块（label 级校验用）
    GprSsaStats* ssa_stats_ = nullptr; // `--gpr-ssa-stats`（缺省 nullptr ⇒ 不记）
    // ---- region B 的**影子档**（`--gpr-ssa-join-stats`）：只读分析结果 + 只记计数 ----
    //   ⛔ `join_flow_` 只读；`join_stats_` 只写 stderr 的计数（不进 `.ll`）。
    const GprJoinFlow* join_flow_ = nullptr;
    GprJoinStats* join_stats_ = nullptr;
    std::set<std::uint32_t> join_counted_;  // 每块只记一次（flushBlockExit 会被调多次）
    // 边的唯一来源 = `genBlockEdges`（契约 §2.1）；distinct **块**，在 `run()` 的块循环前算一次。
    std::map<std::uint32_t, std::set<std::uint32_t>> preds_, succs_;
    std::set<std::uint32_t> dynamic_src_;   // 有 dynamic 出边（ret / 间接 jmp / call）
    std::set<std::uint32_t> nonlocal_src_;  // 有「静态但不在 `comp_.blocks`」的出边
    std::set<std::uint32_t> ssa_reach_;     // 从 `comp_.entries` 沿本地静态边可达
    std::set<std::uint32_t> stopped_mid_;   // 块中途停机（非末条 `Hlt/Int3/Int/Other/Invalid`）
    // 块出口的 GPR 0..7 快照。★ A 只做 load 侧、B 的 seed 标 clean ⇒ 只存 SSA 名，不存 dirty；
    //   slot 8 / `st_gep_` **不跨**（目标块入口照 `need_in` 重新决定）。
    struct ExitSnap {
        std::string cache[9];  // 0..7 GPR；8 = EFLAGS（只有 P2b-2 的闭包 phi 读它）
    };
    std::map<std::uint32_t, ExitSnap> exit_cache_;
    // 内联子块 label → 所属 guest 块 EA（`put()` 在块体里记录；判据只用生成器结构）。
    std::map<std::string, std::uint32_t> inline_owner_;
    bool in_block_body_ = false;
    // 被 seed 过的目标块（只给 IR pred 对账）。
    std::set<std::uint32_t> ssa_seeded_;
    // 本块入口由 seed 带来的槽（bit i）。stats 用它只数"seed 带来的命中"，⛔ 不把块内本来
    //   就有的缓存命中算进 A 的收益。`storeReg` / 消费掉一个槽就清对应位。
    std::uint8_t seeded_ = 0;
    // 只给非终结块：flush 已提到 `emitBlock`（为了在 flush 之后拍快照），`emitEdge` 里的那次
    //   必须直接 return，否则 flush 会发两遍（store 翻倍）。终结块不受影响。
    bool suppress_exit_flush_ = false;
};

// ---------------------------------------------------------------------------------------
// 基础：寄存器 / 内存
// ---------------------------------------------------------------------------------------
// ★ E2 / S2：这两个函数**走块内缓存**（语义与"每条指令直接读写 `%st`"逐位相同，见文件头注）。
std::string FnEmit::stGep(int index) {
    std::string& g = st_gep_[index];
    if (g.empty()) {
        g = tmp();
        add(g + " = getelementptr i8, ptr %st, i64 " + std::to_string(4 * index));
        ++st_gep_lines_;  // 诊断/统计：本分量发出的 `%st` GEP 行数（C2-6 起不再作 D→D 门判据）
    }
    return g;
}

std::string FnEmit::loadReg(int index) {
    if (!reg_cache_[index].empty()) {
        // ★ A：这个值可能是**上一条边 seed 进来的**（不是本块自己 load 的）⇒ 数进 A 的收益。
        //   ⛔ 只数 seed 带来的命中；块内本来就有的缓存命中不算（契约 §5 第 1 条）。
        if (ssa_stats_ != nullptr && index < 8 && (seeded_ & (1u << index)) != 0) {
            ++ssa_stats_->would_skip_loads;
            seeded_ = static_cast<std::uint8_t>(seeded_ & ~(1u << index));
        }
        return reg_cache_[index];  // 块内已有当前值 ⇒ 零 IR
    }
    // ★ P2b v1：specialized body **禁止**从 canonical load（§3.2 / §3.8 的 B13）。
    //   块内第一次读某槽 ⇒ 它是 live-in；用占位 SSA 名，header / `extractvalue` 由
    //   `finalizeProtoV1` 后置插入（此时字段集合已经确定）。
    if (dabi_) {
        // ★ P2b-2 闭包：9 槽固定 live-in；块内没有缓存 = **本块没写过**的入口值
        //   （或前驱 phi / seed 已放进缓存）。
        //   ★ P2b-3 / M2：块内写过又被 `invalidateRegs()` 清掉 ⇒ **点名 fail**，⛔ 不许拿入口值顶替
        //   （那正是 review M2 要挡的静默错值）。判据 = 本块位图，⛔ 不是函数级的 `v1_written_`
        //   （多块会误报）。
        if (dabi_closure_) {
            if ((written_this_block_ & (1u << index)) != 0) {
                fail("proto-dabi v1: closure register value lost (slot " + std::to_string(index) +
                     ", written in this block then invalidated)");
                return "%v1_error";
            }
            reg_cache_[index] = v1EntryValue(index);
            reg_dirty_[index] = false;
            return reg_cache_[index];
        }
        if (v1_written_[index]) {
            // 写过之后又被 invalidate 清掉 ⇒ 唯一出路是读 canonical；那是 thunk / 边界，不是
            // specialized body。⛔ 不许静默发射一条 `%st` load（那会把 v1 退化成 v0b）。
            fail("proto-dabi v1: specialized body would re-read canonical for a written register");
            return "%v1_error";
        }
        if (!v1_in_used_[index]) {
            v1_in_used_[index] = true;
            v1_in_[index] = tmp();
            v1_in_order_.push_back(index);
        }
        reg_cache_[index] = v1_in_[index];
        reg_dirty_[index] = false;
        return reg_cache_[index];
    }
    const std::string g = stGep(index);  // ★ A3：同块同槽只发一条 GEP（原来每次访问都重发）
    std::string v = tmp();
    add(v + " = load i32, ptr " + g + ", align 4");
    // ★ `--gpr-ssa-stats`（A OFF 的影子）：这条 load 在 A 下会被 seed 命中 ⇒ 只记不删。
    if (ssa_stats_ != nullptr && index < 8 && (seeded_ & (1u << index)) != 0) {
        ++ssa_stats_->would_skip_loads;
        seeded_ = static_cast<std::uint8_t>(seeded_ & ~(1u << index));
    }
    reg_cache_[index] = v;
    reg_dirty_[index] = false;  // 刚从 `%st` 读出来 ⇒ 干净
    return v;
}

void FnEmit::storeReg(int index, const std::string& v) {
    reg_cache_[index] = v;
    reg_dirty_[index] = true;
    // ★ P2b v1：块内写过 ⇒ live-out（`%g_<F>_out` 的 payload；顺序在出口按槽号升序取）。
    if (dabi_) v1_written_[index] = true;
    // ★ P2b-3 / M2：块内位图（块内 `invalidateRegs()` 不清 ⇒ 空缓存 + 本块写过 = 丢失）。
    //   ★ P2b-4 / P3-M1：9 bit（含 EFLAGS@8）⇒ `uint16_t`，见成员声明处的 static_assert。
    written_this_block_ = static_cast<std::uint16_t>(written_this_block_ | (1u << index));
    // ★ A：整写覆盖了 seed 进来的旧值 ⇒ 这个槽不再有"seed 省一条 load"的收益。
    if (index < 8) seeded_ = static_cast<std::uint8_t>(seeded_ & ~(1u << index));
}

// 把脏槽写回 `%st`。⛔ 只在"宿主可观察点"之前调：块出口（`ret` / `br`）与任何宿主调用之前。
// ★ `gpr_flush_mask`：只写掩码里的 GPR（slot 8 = EFLAGS 恒写）。★ GEP **照旧先发**（即使这条
//   store 被过滤）⇒ ON/OFF 的 IR 差异**只有** `%st` store 行，没有临时编号 / 其它形状变化。
void FnEmit::flushRegs(std::uint8_t gpr_flush_mask) {
    for (int i = 0; i < 9; ++i) {
        if (!reg_dirty_[i]) continue;
        const std::string g = stGep(i);  // ★ A3：与 `loadReg` 共用同一条 GEP（原来这里重发一条）
        const bool skip = (i < 8) && ((gpr_flush_mask & (1u << i)) == 0);
        const std::string st = "store i32 " + reg_cache_[i] + ", ptr " + g + ", align 4";
        if (!skip) {
            add(st);
            ++st_store_lines_;
        } else {
            // 被跳过的 store 仍进 `off_body_`（生成期硬检查要看到它）；输出字节里没有它。
            addOffOnly(st);
            if (gpr_stats_ != nullptr) ++gpr_stats_->skipped;
        }
        // 被过滤的槽也清脏：调用点只有块出口（目标块的 live_in 已证明它先写后读）。
        reg_dirty_[i] = false;
    }
}

void FnEmit::invalidateRegs() {
    // ★ A：块内作废（`lift_one` / rep / div / 对齐闸门…）⇒ seed 的链在这一点断开（契约 §2.4 的
    //   自然止损）。块入口的作废在 `emitBlock` 里先把 `seeded_` 清 0 再调，所以不会误计。
    if (seeded_ != 0) {
        if (ssa_stats_ != nullptr) ++ssa_stats_->seed_lost_internal;
        seeded_ = 0;
    }
    for (int i = 0; i < 9; ++i) {
        reg_cache_[i].clear();
        reg_dirty_[i] = false;
        st_gep_[i].clear();  // ★ A3：GEP 缓存与寄存器缓存同寿命（块内）
    }
}

void FnEmit::syncBeforeHostCall() {
    // ★ A：宿主调用可能改写 `%st` ⇒ 从 seed 继承来的缓存值不再是权威（链在此断开）。
    if (seeded_ != 0) {
        if (ssa_stats_ != nullptr) ++ssa_stats_->seed_lost_barrier;
        seeded_ = 0;
    }
    flushTick();
    if (dabi_) {
        // ★ 2026-12-14（全闭包 M4）：D 体的 canonical **不在块出口物化** —— `flushBlockExit` 对
        //   `dabi_` 直接 return，跨块值走 `emitProtoPhi` 的 SSA（并标 clean）。因此 `reg_dirty_`
        //   只表示"本块写过"，**不等于** canonical 完整；此前只 flush dirty 槽 ⇒ `g_4745A0_s`
        //   在 rep 前丢了从 `bb_4745A0` 带来的 edx/ebp/eflags（`%st+8/+20/+32`），`st_done_*`
        //   又整份 reload 9 槽 ⇒ 旧值覆盖 SSA（崩溃根因）。
        //   ⇒ 任何 D 体内的 helper 调用前按 host 契约把**整份 9 槽**物化（`loadReg` 在空缓存时
        //     取 `%g_<F>_in` 的入口值，仍是正确值）。⛔ 下次别退回"只 store dirty"。
        for (int s = 0; s < 9; ++s) {
            const std::string g = stGep(s);
            add("store i32 " + loadReg(s) + ", ptr " + g + ", align 4");
            ++st_store_lines_;
            reg_dirty_[s] = false;
        }
        return;
    }
    flushRegs();
}

// ★ C2-2：D 体 mid-block canonical 同步 —— 每个 D invalidate 站点紧前 spill、invalidate 后立即 reload。
//   为什么不是 `flushRegs()`：它只写 dirty 槽；块内没脏过的槽（前驱 phi / 入口值）不会进 canonical，
//   后续 reload 就会把它们当"当前值"再读回来 ⇒ 旧值覆盖 SSA（或下一块静默回入口值，P0-1）。
//   为什么不清 `written_this_block_`：它是 M2 的丢失判据（`loadReg` / `dabiCommitAndReturn` 的 fail 面）。
void FnEmit::spillAllRegsToCanonical() {
    for (int s = 0; s < 9; ++s) {
        const std::string g = stGep(s);
        add("store i32 " + loadReg(s) + ", ptr " + g + ", align 4");
        ++st_store_lines_;
        reg_dirty_[s] = false;
    }
}

void FnEmit::reloadAllRegsFromCanonical() {
    // `invalidateRegs()` 已经清掉 `st_gep_`（GEP 是块内寿命）；这里重新发 GEP，逐槽 load 回 cache。
    for (auto& g : st_gep_) g.clear();
    for (int s = 0; s < 9; ++s) {
        const std::string g = stGep(s);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + g + ", align 4");
        reg_cache_[s] = v;
        reg_dirty_[s] = false;
    }
}

// ---- `--gpr-live-flush`：§4 的 11 条否定清单（第一份实现）------------------------------
// 目标块可过滤 ⇔ 它是**本分量内部、非入口、非钩子、非 dropped、非 intrinsic 根、非 shim 桩**的块。
// 命中任一 ⇒ 返回 false（调用方把整条 flush 的 mask 退回 0xFF）。
bool FnEmit::gprKillOfEdge(std::uint32_t target, std::uint8_t* kill) const {
    if (gpr_live_ == nullptr) return false;
    // §4-1 / §4-2 / §4-3：component 入口块、多入口（call resume / D21 跳表 case）、dispatcher 入口。
    //   这三类都可以被派发器从 `%st` 直接进入 ⇒ 前驱的 store 是它的**唯一输入**，不许过滤。
    if (!structure_.enabled) return false;  // §4-11：「--no-s7」⇒ 根本没有内部直连边
    if (target == comp_.root) return false;
    // ★ §4-2/§4-3 必须用**派发入口集**（含 D21 跳表 case / `comp_.entries`），⛔ 不是 `entries_`
    //   （= `all_entries`，故意不含 D21）。用错会让"switch case 目标"的前驱回填被过滤。
    if (gpr_entries_.count(target) != 0) return false;
    if (comp_.blocks.count(target) == 0) return false;  // 别的分量 / 派发器 / 无块
    // §4-4 / §4-11：宿主语义钩子（钩子跑在派发边界上，不是普通块入口）。
    if (mustDispatchAt(target)) return false;
    // §4-10 / §4-11：intrinsic 根（内建块只从派发边界的根进：U switch 根 case / D entry_pdabi 根分支）
    //   与被丢弃的派生 leader。
    if (structure_.intrinsic_roots.count(target) != 0) return false;
    if (dropped_.count(target) != 0) return false;
    // §4-8：shim 桩页 / shim 回调续延。
    if (inShimPage(target)) return false;
    const auto it = gpr_live_->find(target);
    if (it == gpr_live_->end()) return false;
    // 块入口仍活着的槽 ⇒ 值不是死值；只有 `~live_in` 的槽可以跳过。
    *kill = static_cast<std::uint8_t>(~it->second & 0xFFu);
    return true;
}

std::uint8_t FnEmit::gprFlushMaskForEdge(std::uint32_t target) const {
    if (!ir_target_.gpr_live_flush) return 0xFFu;
    std::uint8_t kill = 0;
    if (!gprKillOfEdge(target, &kill)) return 0xFFu;
    return static_cast<std::uint8_t>(~kill & 0xFFu);
}

std::uint8_t FnEmit::gprFlushMaskForJcc(std::uint32_t target, std::uint32_t fall) const {
    if (!ir_target_.gpr_live_flush) return 0xFFu;
    std::uint8_t k1 = 0;
    std::uint8_t k2 = 0;
    // ★ 两臂**都能过滤**才过滤，且只跳过**两个目标都 kill** 的槽（交集）；任一臂不可过滤 ⇒ 0xFF。
    if (!gprKillOfEdge(target, &k1) || !gprKillOfEdge(fall, &k2)) return 0xFFu;
    return static_cast<std::uint8_t>(~(k1 & k2) & 0xFFu);
}

std::uint8_t FnEmit::blockExitGprMask(const Insn& term) const {
    if (!ir_target_.gpr_live_flush) return 0xFFu;
    if (term.op == Op::Jcc) {
        // 退化 jcc（target == fall）由 `emitJcc` 走 `emitEdge`；这里的交集对同目标等价。
        return gprFlushMaskForJcc(genBranchTarget(term), term.ea + term.length);
    }
    if (term.op == Op::Jmp && term.op0().kind == OpKind::Imm) {
        const std::uint32_t target = genBranchTarget(term);
        // 与 `emitTerminator` 的单元内 `br` 分支同一判据（`gprKillOfEdge` 会再核 entry 等）。
        if (comp_.blocks.count(target) != 0 && !mustDispatchAt(target))
            return gprFlushMaskForEdge(target);
    }
    // 宿主调用 / guest ret / 尾巴调用 / 派发 / 间接控制流 / 停机面：契约上的全量（§4-4/5/6/7/9/10）。
    return 0xFFu;
}

void FnEmit::recordExitMaskIfStats() {
    if (gpr_stats_ == nullptr) return;
    // ★ 只记**第一次**真正的出口：块尾已经记过之后，`emitJcc`/`emitEdge` 会再 flush 一次（此时
    //   dirty 已被清空）⇒ 覆盖会把真实跳过量记成 0（复审 B.5 的 undercount 机制）。
    if (!gpr_exit_recorded_.insert(cur_block_ea_).second) return;
    std::uint8_t dirty = 0;
    for (int i = 0; i < 8; ++i)
        if (reg_dirty_[i]) dirty = static_cast<std::uint8_t>(dirty | (1u << i));
    gpr_exit_mask_[cur_block_ea_] = dirty;
}

void FnEmit::flushBlockExit(const std::vector<std::uint32_t>& targets, std::uint8_t mask) {
    // P2a：D-ABI 的出口由 `dabiCommitAndReturn` 一次写全 10 字（8 GPR + eflags + eip），
    //   这里再 flush 一次会重复（且会少写 eflags/eip）⇒ 整条跳过。
    if (dabi_) return;
    // ★ A：非终结块的 flush 已提到 `emitBlock`（为了在 flush **之后**拍出口快照）⇒ `emitEdge`
    //   里的那次必须直接 return，否则同一条 flush 会发两遍（store 翻倍）。
    if (suppress_exit_flush_) return;
    // ★ region B 影子档：在 `flushRegs` **之前**读 dirty（它会把 dirty 清掉）。只记计数。
    countJoinShadow(cur_block_ea_, targets, mask);
    if (mask != 0xFFu) {
        // 先算"真要跳过"的 dirty GPR（flushRegs 会清脏）⇒ §2.4 的生成期硬检查按它逐条验。
        std::uint8_t skipped = 0;
        for (int i = 0; i < 8; ++i)
            if (reg_dirty_[i] && ((mask & (1u << i)) == 0))
                skipped = static_cast<std::uint8_t>(skipped | (1u << i));
        for (const std::uint32_t t : targets) {
            if (skipped != 0) gpr_skipped_.push_back(GprSkipped{cur_block_ea_, t, skipped});
        }
    }
    flushRegs(mask);
}

// region B 影子档：**在同一个 flush 点上**用静态分析复算"这些 dirty 槽删不删"。
//   输入与将来真正实现完全相同（本块 EA / 出口 targets / 这次 flush 的 mask），
//   只是这里**不**改 mask、不发 phi —— 所以 IR 一个字节都不变（硬自检 = sha256 逐份）。
void FnEmit::countJoinShadow(std::uint32_t block_ea, const std::vector<std::uint32_t>& targets,
                             std::uint8_t mask) {
    if (b_on_) return;  // ★ B ON：同一个 flush 点的计数由 `joinExitSkipMask()` 按**实际**口径做
    if (join_stats_ == nullptr || join_flow_ == nullptr) return;
    if (!join_counted_.insert(block_ea).second) return;  // 每块只数**第一次真正的出口 flush**
    const std::uint8_t dirty = dirtyGprMask();
    if (dirty == 0) return;
    GprJoinStats& st = *join_stats_;
    st.exit_gpr_stores += static_cast<std::uint64_t>(popcount8(dirty));
    // 边界口径（复审 §1.2）：**逐 slot** —— 不能被 seed/phi 的后继（入口 / 钩子 / intrinsic /
    //   dropped）只按它**自己**的 `live_in` 决定要不要保留上游 store（`esc` 不动点里已折入），
    //   ⛔ 不再沿用 S1 的"整条 flush 0xFF"。只有"目标根本不在块图里"（跨分量 / shim 桩 / nonlocal）
    //   才是状态未知 ⇒ 保守 deny。
    const bool no_s7 = !structure_.enabled;
    bool unknown_target = false;
    for (const std::uint32_t t : targets) {
        if (join_flow_->blocks.find(t) == join_flow_->blocks.end()) {
            unknown_target = true;
            break;
        }
    }
    if (!unknown_target && !targets.empty()) {
        // 出口 flush 的 targets 必须覆盖本块**全部**静态本地后继（结构自检；否则有一条边没被保护）。
        //   targets 为空 = ret / call / 停机面：由 `esc = ALL`（escape_term）覆盖，不做覆盖率检查。
        const auto sit = succs_.find(block_ea);
        if (sit != succs_.end()) {
            for (const std::uint32_t w : sit->second) {
                bool listed = false;
                for (const std::uint32_t t : targets)
                    if (t == w) {
                        listed = true;
                        break;
                    }
                if (!listed) {
                    unknown_target = true;
                    break;
                }
            }
        }
    }
    const auto bit = join_flow_->blocks.find(block_ea);
    if (bit == join_flow_->blocks.end()) unknown_target = true;
    // ★ S1 的"本来就会删"= 与 `gprKillOfEdge` / `gprFlushMaskForEdge(Jcc)` **同一判据**的静态复算
    //   （⛔ 不看 `mask`：`--gpr-live-flush` OFF 时 mask 恒 0xFF，但 B 的**增量**仍要扣掉 S1 的证据）。
    //   单目标：目标 killable 且 `s ∉ live_in[target]`；jcc：**两臂都 killable 且两臂都 `s ∉ live_in`**。
    bool s1_ok = gpr_live_ != nullptr && !targets.empty();
    std::uint8_t s1_kill = 0xFFu;
    if (s1_ok) {
        for (const std::uint32_t t : targets) {
            std::uint8_t k = 0;
            if (!gprKillOfEdge(t, &k)) {
                s1_ok = false;
                break;
            }
            s1_kill = static_cast<std::uint8_t>(s1_kill & k);
        }
    }
    for (int s = 0; s < 8; ++s) {
        if ((dirty & (1u << s)) == 0) continue;
        const bool s1_skipped = s1_ok && ((s1_kill & (1u << s)) != 0);
        if (s1_skipped) ++st.already_s1;  // 这个槽 S1 本来就能删 ⇒ 不是 B 的增量
        if (ir_target_.gpr_live_flush && (((mask & (1u << s)) == 0) != s1_skipped))
            ++st.s1_mask_mismatch;  // S1 ON 时静态复算必须与真实 mask 逐位一致
        const char* why = nullptr;
        bool reload_avail = false;
        bool reload_order = false;
        if (no_s7) {
            why = "no-s7";
        } else if (unknown_target) {
            why = "boundary";
        } else if ((bit->second.esc & (1u << s)) != 0) {
            why = "esc";
            // 细分：本块自己的终结符把 `%st` 交出去（ret/call/间接/停机）vs 从后继/屏障回传。
            if (bit->second.escape_term) ++st.deny_esc_exit;
            else ++st.deny_esc_prop;
        } else {
            // `reader_ok(w, s)`：w 不先读 ⇒ 平凡可删；否则 w 必须拿得到值（avail + 发射序）。
            for (const std::uint32_t t : targets) {
                const auto wit = join_flow_->blocks.find(t);
                if (wit == join_flow_->blocks.end()) {
                    why = "boundary";
                    break;
                }
                if ((wit->second.use & (1u << s)) == 0) continue;
                if ((wit->second.avail & (1u << s)) == 0) {
                    why = "reload";
                    reload_avail = true;
                    break;
                }
                // `pos`：单前驱 = P 已发射；多前驱 = **全部**前驱都已发射（否则 phi 写不出来）。
                const auto pit = preds_.find(t);
                bool order_ok = pit != preds_.end() && !pit->second.empty();
                if (order_ok)
                    for (const std::uint32_t p : pit->second)
                        if (!(p < t)) {
                            order_ok = false;
                            break;
                        }
                if (!order_ok) {
                    why = "reload";
                    reload_order = true;
                    break;
                }
            }
        }
        if (why == nullptr) {
            ++st.would_skip_total;
            ++st.slot_total[s];
            if (!s1_skipped) {
                ++st.would_skip_over_s1;
                ++st.slot_over_s1[s];
            }
            bool join = false;
            for (const std::uint32_t t : targets) {
                const auto pit = preds_.find(t);
                if (pit != preds_.end() && pit->second.size() > 1) {
                    join = true;
                    break;
                }
            }
            if (join) ++st.would_skip_join;
            else ++st.would_skip_single;
        } else if (!s1_skipped) {
            if (std::strcmp(why, "no-s7") == 0) ++st.deny_no_s7;
            else if (std::strcmp(why, "boundary") == 0) ++st.deny_boundary;
            else if (std::strcmp(why, "esc") == 0) ++st.deny_esc;
            else {
                ++st.deny_reload;
                if (reload_avail) ++st.deny_reload_avail;
                if (reload_order) ++st.deny_reload_order;
            }
        }
    }
}

// =====================================================================================
// region B **Phase 1**（`--gpr-ssa-join`）：块出口按 mask 抑制"单前驱 + 值在下游死掉"的 store。
//   判据 = 与影子档**同一份** `esc` / `avail` / `preds_` / `free`（⛔ 不写第二套），只多两条
//   Phase 1 约束：
//     · 任一目标块的前驱数 > 1 ⇒ **join，一律 deny**（Phase 1 不落 phi）；
//     · 读该槽的目标必须能 seed：`avail` 有位 + 发射序 + `cacheFreeCore`（与 A 同一份归一化/否定表）。
//   返回抑制位；被抑制的槽的 `store` 行不会发（`flushRegs` 的 mask 已经把它们清掉）。
//   ★ 计数口径：`single` 桶 = **OFF 里本来就有这条 store** 且这次真的删掉的槽（B 的 seed 标 clean，
//     没有"seed 带进来的脏值"这种第二类候选 ⇒ 不存在 `seed-only-*` 桶）。
// =====================================================================================
std::uint8_t FnEmit::joinExitSkipMask(std::uint32_t block_ea,
                                      const std::vector<std::uint32_t>& targets,
                                      std::uint8_t mask) {
    if (!b_on_ || join_stats_ == nullptr || join_flow_ == nullptr) return 0;
    // 每块只做**第一次真正的出口**（第二次 flush 时 dirty 已空）。
    if (!join_counted_.insert(block_ea).second) return 0;
    const std::uint8_t dirty = dirtyGprMask();
    GprJoinStats& st = *join_stats_;
    st.exit_gpr_stores += static_cast<std::uint64_t>(popcount8(dirty));
    if (dirty == 0) return 0;
    // 边界口径与影子档完全相同（见 `countJoinShadow` 的头注）。
    const bool no_s7 = !structure_.enabled;
    bool unknown_target = false;
    for (const std::uint32_t t : targets)
        if (join_flow_->blocks.find(t) == join_flow_->blocks.end()) {
            unknown_target = true;
            break;
        }
    if (!unknown_target && !targets.empty()) {
        const auto sit = succs_.find(block_ea);
        if (sit != succs_.end()) {
            for (const std::uint32_t w : sit->second) {
                bool listed = false;
                for (const std::uint32_t t : targets)
                    if (t == w) {
                        listed = true;
                        break;
                    }
                if (!listed) {
                    unknown_target = true;
                    break;
                }
            }
        }
    }
    const auto bit = join_flow_->blocks.find(block_ea);
    if (bit == join_flow_->blocks.end()) unknown_target = true;
    // S1 的静态复算（与影子档同一份；B ON 时通常 S1 OFF，但 both-ON 必须一致）。
    bool s1_ok = gpr_live_ != nullptr && !targets.empty();
    std::uint8_t s1_kill = 0xFFu;
    if (s1_ok) {
        for (const std::uint32_t t : targets) {
            std::uint8_t k = 0;
            if (!gprKillOfEdge(t, &k)) {
                s1_ok = false;
                break;
            }
            s1_kill = static_cast<std::uint8_t>(s1_kill & k);
        }
    }
    std::uint8_t skip = 0;
    for (int s = 0; s < 8; ++s) {
        const std::uint8_t sbit = static_cast<std::uint8_t>(1u << s);
        if ((dirty & sbit) == 0) continue;
        const bool s1_skipped = s1_ok && ((s1_kill & sbit) != 0);
        if (s1_skipped) ++st.already_s1;  // 这个槽 S1 本来就能删 ⇒ 不是 B 的增量
        if (ir_target_.gpr_live_flush && (((mask & sbit) == 0) != s1_skipped))
            ++st.s1_mask_mismatch;
        const char* why = nullptr;
        bool reload_avail = false;
        bool reload_order = false;
        if (no_s7) {
            why = "no-s7";
        } else if (unknown_target) {
            why = "boundary";
        } else if ((bit->second.esc & sbit) != 0) {
            why = "esc";
            if (bit->second.escape_term) ++st.deny_esc_exit;
            else ++st.deny_esc_prop;
        } else {
            // ---- join 的两种语义（`allow_phi` 的分叉点之一；另一处是 `computeGprLiveness`）----
            //   phi OFF（Phase 1）：join **提前 deny**（不落 phi ⇒ 多前驱目标没有值来源）。
            //   phi ON（Phase 2）：join 不再一律 deny —— 判据全在 `free`（`phiable` 已要求
            //   `avail`），这里只把失败**归因**到 join / carry 两个桶（⛔ 不再有第二份 join 判据）。
            bool is_join = false;
            for (const std::uint32_t t : targets) {
                const auto pit = preds_.find(t);
                if (pit != preds_.end() && pit->second.size() > 1) {
                    is_join = true;
                    break;
                }
            }
            if (is_join && !phi_on_) {
                why = "join";
            } else if ((bit->second.free & sbit) == 0) {
                // ★ 不作为纯删除：值虽然在本块出口"没人要"，但沿 live 的 seed/phi 链会在下游某个
                //   不可 seed / 会物化的出口补一条 store（净 0），或者沿两条分支各补一条（净 +1）。
                //   `free` 是整图最大不动点，见 `computeGprLiveness`。
                why = is_join ? "join" : "carry";
            }
        }
        if (why == nullptr) {
            skip = static_cast<std::uint8_t>(skip | sbit);
            ++st.would_skip_total;
            ++st.slot_total[s];
            if (!s1_skipped) {
                ++st.would_skip_over_s1;
                ++st.slot_over_s1[s];
            }
            if (phi_on_) {
                bool is_join = false;
                for (const std::uint32_t t : targets) {
                    const auto pit = preds_.find(t);
                    if (pit != preds_.end() && pit->second.size() > 1) {
                        is_join = true;
                        break;
                    }
                }
                if (is_join) ++st.would_skip_join;
                else ++st.would_skip_single;
            } else {
                ++st.would_skip_single;  // Phase 1：只有单前驱能走到这里
            }
        } else if (!s1_skipped) {
            if (std::strcmp(why, "no-s7") == 0) ++st.deny_no_s7;
            else if (std::strcmp(why, "boundary") == 0) ++st.deny_boundary;
            else if (std::strcmp(why, "esc") == 0) ++st.deny_esc;
            else if (std::strcmp(why, "join") == 0) ++st.deny_join;
            else if (std::strcmp(why, "carry") == 0) ++st.deny_carry;
            else {
                ++st.deny_reload;
                if (reload_avail) ++st.deny_reload_avail;
                if (reload_order) ++st.deny_reload_order;
            }
        }
    }
    return skip;
}

// =====================================================================================
// region B **Phase 2**（`--gpr-ssa-join` + `gpr_ssa_phi`）：join 目标块入口的逐槽 phi。
//   · 发射集合 = `avail[Q] & live_true[Q]`（`avail` = 每个前驱出口快照的**保证下界**）。
//     ⛔ 不能只看"直接前驱真的抑制过 store"：pass-through 中间块没有 store 可抑制，会让 join
//     少一条 phi（B2 的静默丢值）。多发的是死 phi，安全。
//   · incoming 的 label = `edge_src_label_[p][Q]` —— 这条 guest 边**实际**是从哪个 IR label
//     发出的（可能是 `x87p_cont_*` / `st_done_*` / `dv_done_*` 等内联续接 label）。找不到 /
//     一条边对应多个 label ⇒ `fail()`（⛔ 不猜 guest 块 `%bb_<p>`）。
//   · 先**整块校验**每个被需要的入值与实际源 label，再发射 —— ⛔ 不许边发边发现缺失。
// =====================================================================================
void FnEmit::emitJoinPhi(std::uint32_t block_ea) {
    if (!phi_on_ || join_flow_ == nullptr) return;
    const auto pit = preds_.find(block_ea);
    if (pit == preds_.end() || pit->second.size() <= 1) return;  // 单前驱由 A 的 seed 负责
    const auto jit = join_flow_->blocks.find(block_ea);
    if (jit == join_flow_->blocks.end()) {
        fail("GPRSSA-PHI: bb_" + hexEa(block_ea) + " needs a phi but is missing from the join flow");
        return;
    }
    const std::uint8_t want =
        static_cast<std::uint8_t>(jit->second.avail & jit->second.live_true & 0xFFu);
    if (want == 0) return;  // 入口根本不需要这些槽 ⇒ 不发明死 phi
    // ---- ① 解析每条 guest 边的**实际 IR 源 label**（缺失 / 多义 ⇒ 硬错，⛔ 不猜）----
    struct Incoming {
        std::uint32_t pred = 0;
        std::string label;
    };
    std::vector<Incoming> incoming;
    incoming.reserve(pit->second.size());
    for (const std::uint32_t p : pit->second) {
        const auto hit = edge_src_label_.find(p);
        if (hit == edge_src_label_.end() || hit->second.count(block_ea) == 0 ||
            hit->second.at(block_ea).empty()) {
            fail("GPRSSA-PHI: bb_" + hexEa(block_ea) + " has no recorded IR source label for the "
                 "guest edge from bb_" + hexEa(p));
            return;
        }
        const std::set<std::string>& labs = hit->second.at(block_ea);
        if (labs.size() != 1) {
            std::string all;
            for (const std::string& l : labs) all += (all.empty() ? "" : ", ") + l;
            fail("GPRSSA-PHI: bb_" + hexEa(block_ea) + " guest edge from bb_" + hexEa(p) +
                 " has ambiguous IR source labels (" + all + ")");
            return;
        }
        incoming.push_back(Incoming{p, *labs.begin()});
    }
    // ---- ② 先整块校验快照（⛔ 不许边发边发现缺失）----
    for (int s = 0; s < 8; ++s) {
        const std::uint8_t sbit = static_cast<std::uint8_t>(1u << s);
        if ((want & sbit) == 0) continue;
        for (const Incoming& inc : incoming) {
            const auto cit = exit_cache_.find(inc.pred);
            if (cit == exit_cache_.end() || cit->second.cache[s].empty()) {
                fail("GPRSSA-PHI: bb_" + hexEa(block_ea) + " slot " + std::to_string(s) +
                     " needs an incoming from bb_" + hexEa(inc.pred) +
                     " but the exit snapshot has no value");
                return;
            }
        }
    }
    // ---- ③ 发射：每个槽一条 phi，incoming 按前驱 EA 升序（`std::set` ⇒ 确定性）----
    for (int s = 0; s < 8; ++s) {
        const std::uint8_t sbit = static_cast<std::uint8_t>(1u << s);
        if ((want & sbit) == 0) continue;
        const std::string ph = phiTmp();  // ★ 先取名：一行里不能调两次
        std::string line = ph + " = phi i32 ";
        bool first = true;
        for (const Incoming& inc : incoming) {
            if (!first) line += ", ";
            first = false;
            line += "[ " + exit_cache_.at(inc.pred).cache[s] + ", %" + inc.label + " ]";
        }
        add(line);
        reg_cache_[s] = ph;
        // ★ clean（与 A 的 seed 同一理由）：dirty 会在目标块的中途屏障 / 出口 flush 把被删的
        //   store**搬**到下游再写一次（新增 store 行），违反"store 只减不增"。
        reg_dirty_[s] = false;
        if (join_stats_ != nullptr) ++join_stats_->phi_slots;
    }
    ssa_phi_.insert(block_ea);
    if (join_stats_ != nullptr) ++join_stats_->phi_blocks;
}

// ★ P2b-2：闭包 specialized body 的块入口值传递（9 槽，含 EFLAGS）。
//   单前驱：直接从前驱出口快照恢复（没有快照的槽保持空 ⇒ `loadReg` 用 `%g_in` 的 entry 值）。
//   多前驱：逐槽 phi；incoming = 前驱快照值，缺快照的前驱用 `%g_in` 的 entry 值。
//   ⛔ 不在这里发任何 `%st` load（canonical 只在 commit / 桥边界碰）。
// ★ P2b-3 / M2：块按 **EA 升序**发射 ⇒ 回边前驱（`bb_4E7D17` 的 `bb_4E7D2C`）与 join 的某些前驱
//   （`bb_4E7D24` 的 `bb_4E7D1F`）在发射时**还没有** `exit_cache_`。旧代码静默 `v1EntryValue`
//   （一旦路径变活就是错值）。现在改成**占位 token**，全部块发完后按前驱快照文本替换：
//     · 单前驱 ⇒ 不需要 phi 指令（前驱支配它），直接把缓存设成 token；
//     · 多前驱 ⇒ 照常发 phi，未发前驱的 incoming 用 token。
//   替换时快照仍空 = 该槽沿那条路**没人写过** ⇒ 真正的入口值（seed/phi 链已保证）。
void FnEmit::emitProtoPhi(std::uint32_t block_ea) {
    auto tokenFor = [&](std::uint32_t pred, int slot) {
        ProtoPhiFill f;
        f.token = "$PDABI_PHI_" + hexEa(block_ea) + "_" + hexEa(pred) + "_" + std::to_string(slot) + "$";
        f.pred = pred;
        f.slot = slot;
        proto_phi_fills_.push_back(f);
        return f.token;
    };
    const auto pit = preds_.find(block_ea);
    if (pit == preds_.end() || pit->second.empty()) return;
    std::vector<std::uint32_t> preds(pit->second.begin(), pit->second.end());
    // ★ 根块也有 guest 前驱（自环 / 回边）⇒ 它除 guest 前驱外**还有** synthetic entry 的边
    //   （`entry_pdabi` → `bb_<root>`）⇒ 不能走单前驱捷径，必须发本块 phi（否则回边读到的是
    //   入口值，不是上一轮的出口值）。非根块维持原判据。
    const bool is_root = (block_ea == comp_.root);
    if (preds.size() == 1 && !is_root) {
        const auto cit = exit_cache_.find(preds[0]);
        for (int s = 0; s < 9; ++s) {
            if (cit != exit_cache_.end() && !cit->second.cache[s].empty()) {
                reg_cache_[s] = cit->second.cache[s];
            } else if (cit == exit_cache_.end()) {
                // 前驱还没发（EA 升序的回边）⇒ 延迟解析（⛔ 不静默取入口值）。
                reg_cache_[s] = tokenFor(preds[0], s);
            }
            // 快照存在但该槽空 ⇒ 沿这条路没人写过 ⇒ 保持空（`loadReg` 用 entry 值）。
            reg_dirty_[s] = false;
        }
        return;
    }
    // 解析每条 guest 边的实际 IR 源 label（缺失 / 多义 ⇒ 生成期硬错，⛔ 不猜）。
    struct Incoming {
        std::uint32_t pred = 0;
        std::string label;
        bool entry = false;  // ★ synthetic entry 边（根块专属；值 = `%g_<root>_in` 的抽取）
    };
    std::vector<Incoming> incoming;
    incoming.reserve(preds.size() + (is_root ? 1u : 0u));
    for (const std::uint32_t p : preds) {
        const auto hit = edge_src_label_.find(p);
        if (hit != edge_src_label_.end() && hit->second.count(block_ea) != 0 &&
            !hit->second.at(block_ea).empty()) {
            const std::set<std::string>& labs = hit->second.at(block_ea);
            if (labs.size() != 1) {
                fail("proto-dabi v1: bb_" + hexEa(block_ea) + " guest edge from bb_" + hexEa(p) +
                     " has ambiguous IR source labels");
                return;
            }
            incoming.push_back(Incoming{p, *labs.begin()});
            continue;
        }
        // ★ C2-x87（verifier 根因）：回边 / self-edge 的前驱在 EA 升序下还没发射（或本块的
        //   自环出口还没发）⇒ IR 源 label 尚未登记。⛔ 不能猜 `bb_<p>`：x87 的 `x87Push`/
        //   `x87Pop` 会把块出口放在 `x87p_cont_*`，调用续接在 `pd_d2d_ok_*`，其它内联序列也
        //   可能是 `st_done_*` / `dv_done_*`。先记 token，全部块发完后由
        //   `resolveProtoPhiLabelTokens()` 按真实 `edge_src_label_` 解析；缺失 / 多义 ⇒ fail。
        ProtoPhiLabelFill f;
        f.token = "$PDABI_PLABEL_" + hexEa(block_ea) + "_" + hexEa(p) + "$";
        f.block = block_ea;
        f.pred = p;
        proto_phi_label_fills_.push_back(f);
        incoming.push_back(Incoming{p, f.token});
    }
    // ★ 根块：`entry_pdabi:` 末尾的 `br label %bb_<root>` 是一条真实入边 ⇒ LLVM 要求 phi 的
    //   incoming **覆盖所有前驱**（含它）。值就是入口的 `%g_<root>_in` 抽取（`v1EntryValue`），
    //   与"根块无前驱、块首读入口值"的旧假设对齐。只给根块补，且只补一次。
    // ★ C2-7：D intrinsic 根的 prelude 分支去 `lintr_entry_<root>`（不是 `bb_<root>`）⇒
    //   它没有 `entry_pdabi → bb_<root>` 这条真实入边，不能补该 incoming（否则 LLVM 拒绝）。
    if (is_root && !dabiIntrinsicRoot()) incoming.push_back(Incoming{0u, "entry_pdabi", true});
    for (int s = 0; s < 9; ++s) {
        const std::string ph = phiTmp();
        std::string line = ph + " = phi i32 ";
        bool first = true;
        for (const Incoming& inc : incoming) {
            if (!first) line += ", ";
            first = false;
            std::string v;
            if (inc.entry) {
                v = v1EntryValue(s);
            } else {
                const auto cit = exit_cache_.find(inc.pred);
                v = (cit != exit_cache_.end() && !cit->second.cache[s].empty())
                        ? cit->second.cache[s]
                        : tokenFor(inc.pred, s);
            }
            line += "[ " + v + ", %" + inc.label + " ]";
        }
        add(line);
        reg_cache_[s] = ph;
        reg_dirty_[s] = false;
    }
    proto_phi_blocks_.insert(block_ea);
}

// ★ C2-x87（verifier 根因）：把延迟 phi 的 **label** token 换成真实 IR 源 label（全部块发完后）。
//   缺失 / 多义 ⇒ 生成期硬错（⛔ 不再落回 `bb_<p>` 猜）。与 `resolveProtoPhiTokens` 同一套
//   “全部块发完后文本替换”纪律，但 token 前缀/结构独立（`$PDABI_PLABEL_`）。
void FnEmit::resolveProtoPhiLabelTokens() {
    if (proto_phi_label_fills_.empty()) return;
    for (const ProtoPhiLabelFill& f : proto_phi_label_fills_) {
        const auto hit = edge_src_label_.find(f.pred);
        if (hit == edge_src_label_.end() || hit->second.count(f.block) == 0 ||
            hit->second.at(f.block).empty()) {
            fail("proto-dabi v1: bb_" + hexEa(f.block) + " guest edge from bb_" + hexEa(f.pred) +
                 " has no recorded IR source label (deferred phi label)");
            return;
        }
        const std::set<std::string>& labs = hit->second.at(f.block);
        if (labs.size() != 1) {
            std::string all;
            for (const std::string& l : labs) all += (all.empty() ? "" : ", ") + l;
            fail("proto-dabi v1: bb_" + hexEa(f.block) + " guest edge from bb_" + hexEa(f.pred) +
                 " has ambiguous IR source labels (" + all + ")");
            return;
        }
        const std::string label = *labs.begin();
        std::size_t pos = 0;
        while ((pos = body_.find(f.token, pos)) != std::string::npos) {
            body_.replace(pos, f.token.size(), label);
            pos += label.size();
        }
    }
    if (body_.find("$PDABI_PLABEL_") != std::string::npos)
        fail("proto-dabi v1: unresolved deferred phi label token");
}

// ★ P2b-3 / M2：把延迟 phi 的占位 token 换成前驱出口快照里的真实 SSA 名（文本替换，全部块发完后）。
//   前驱快照仍空 ⇒ 该槽沿那条路没人写过 ⇒ `v1EntryValue`（真正的入口值）。
//   多趟：前驱的值本身可能是另一个 token（回边链）。
void FnEmit::resolveProtoPhiTokens() {
    if (proto_phi_fills_.empty()) return;
    for (int pass = 0; pass < 4; ++pass) {
        bool any = false;
        for (const ProtoPhiFill& f : proto_phi_fills_) {
            std::size_t pos = 0;
            while ((pos = body_.find(f.token, pos)) != std::string::npos) {
                any = true;
                const auto cit = exit_cache_.find(f.pred);
                std::string v;
                if (cit != exit_cache_.end() && !cit->second.cache[f.slot].empty())
                    v = cit->second.cache[f.slot];
                else
                    v = v1EntryValue(f.slot);
                body_.replace(pos, f.token.size(), v);
                pos += v.size();
            }
        }
        if (!any || body_.find("$PDABI_PHI_") == std::string::npos) break;
    }
    if (body_.find("$PDABI_PHI_") != std::string::npos)
        fail("proto-dabi v1: unresolved deferred phi token (predecessor snapshot never emitted)");
}

// ★ 插件私有 opcode `0x3F2` 的一次性安装调用（判据见 `core/plugin_opcode_ea.h` / 类内声明）。
//   注入位置 = `bb_4BB412:` + `emitJoinPhi` 之后：那是 `0x4BB40D call sub_417800`（整张 handler 表
//   重填）的 **resume EA**，也是派发入口 ⇒ init 只在这个点执行一次，之后 0x3F2 已经是桩 EA。
//   ★ 顺序纪律：`syncBeforeHostCall()`（块入口 tick=0、无脏寄存器 ⇒ **零条多余 IR**）→ call →
//     `invalidateRegs()` + 六位 flags 回 `FromBase`（与 `emitCallReturnCheck` 同一条）。
void FnEmit::emitPluginInitCall() {
    syncBeforeHostCall();
    add("call void @lift_plugin_opcode_init(ptr %cpu)");
    stats_->used_plugin_init = true;
    ++stats_->plugin_init_sites;
    invalidateRegs();
    for (int b = 0; b < 6; ++b) {
        slot_[b] = Slot::FromBase;
        slot_val_[b].clear();
    }
}

// ★ 固定 EA 的**宿主语义钩子**（skip-logo / recovery；判据见 `aot/host_hook.h`）。
//   与 `emitPluginInitCall()` 同形：`syncBeforeHostCall()`（块入口 tick=0、无脏寄存器 ⇒ 零条多余 IR）
//   → call → `invalidateRegs()` + 六位 flags 回 `FromBase`（宿主调用可能改 `%st`）。
//   ★ 语义等价性：helper 读写的就是 `cpu.r[]`（`%st` 别名）与 `cpu.mem` ⇒ 与旧块边界在
//     "`fn` 之前、同一份 `cpu_` 现场"做这件事**逐位等价**；⛔ 不改 eip / 其他寄存器。
void FnEmit::emitHostHookCall(std::uint8_t id) {
    syncBeforeHostCall();
    add("call void @lift_host_hook(i32 " + std::to_string(id) + ", ptr %cpu)");
    stats_->used_host_hook = true;
    ++stats_->host_hook_sites;
    invalidateRegs();
    for (int b = 0; b < 6; ++b) {
        slot_[b] = Slot::FromBase;
        slot_val_[b].clear();
    }
}

// label 级硬校验（读已发射的 IR 文本）。⛔ 不复用 `verifySsaPredsAgainstIr`：它把内联子块
// **按 owner 折叠**，看不见"同一 guest 块给出两条 label 边"；phi 的 incoming 必须逐 label 等于
// **已发射 IR 的实际前驱 label 集合**（可能是 `x87p_cont_*` 这类内联续接 label，B1）。
void FnEmit::verifyJoinPhiAgainstIr() {
    struct PhiBlock {
        bool is_bb = false;
        std::uint32_t ea = 0;
        int phi_lines = 0;
        std::vector<std::string> first_labels;  // 第一条 phi 的 incoming label（不含 `%`）
        bool instr_seen = false;                // 块内已经发过非 phi 指令
        bool phi_after_instr = false;
    };
    std::map<std::uint32_t, std::set<std::string>> ir_preds;  // 目标 guest 块 → 实际 IR 源 label
    PhiBlock cur;
    std::string cur_label;
    auto parse_bb_label = [](const std::string& tok, std::uint32_t* ea) -> bool {
        if (tok.compare(0, 3, "bb_") != 0 || tok.size() <= 3) return false;
        for (std::size_t i = 3; i < tok.size(); ++i) {
            const char c = tok[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                return false;
        }
        *ea = static_cast<std::uint32_t>(std::strtoul(tok.c_str() + 3, nullptr, 16));
        return true;
    };
    auto finish = [&]() -> bool {
        if (cur.phi_lines == 0) return true;
        if (!cur.is_bb) {
            fail("GPRSSA-PHI: a phi was emitted outside a bb_ block");
            return false;
        }
        if (cur.phi_after_instr) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " has a phi after the first instruction of the block");
            return false;
        }
        const auto pit = preds_.find(cur.ea);
        const std::size_t n = pit == preds_.end() ? 0u : pit->second.size();
        if (n <= 1) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) + " has a phi but only " +
                 std::to_string(n) + " preds_");
            return false;
        }
        std::set<std::string> got(cur.first_labels.begin(), cur.first_labels.end());
        if (got.size() != cur.first_labels.size()) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " has duplicate predecessor labels in a phi");
            return false;
        }
        const auto iit = ir_preds.find(cur.ea);
        const std::set<std::string> real =
            iit == ir_preds.end() ? std::set<std::string>() : iit->second;
        if (got != real) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " phi incoming labels do not match the actual IR predecessors (IR=" +
                 std::to_string(real.size()) + ", phi=" + std::to_string(got.size()) + ")");
            return false;
        }
        // 实际 IR 源 label 折回所属 guest 块后，必须与 `preds_` 一致（不允许"多一条内联边"）。
        std::set<std::uint32_t> owners;
        for (const std::string& lab : real) {
            std::uint32_t ea = 0;
            if (parse_bb_label(lab, &ea)) {
                owners.insert(ea);
                continue;
            }
            const auto oit = inline_owner_.find(lab);
            if (oit == inline_owner_.end()) {
                fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) + " has actual IR predecessor label '" +
                     lab + "' that is neither a guest block nor a known inline subblock");
                return false;
            }
            owners.insert(oit->second);
        }
        if (pit != preds_.end() && owners != pit->second) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " actual IR predecessor owners do not match preds_ (IR=" +
                 std::to_string(owners.size()) + ", preds_=" + std::to_string(pit->second.size()) +
                 ")");
            return false;
        }
        if (ssa_phi_.count(cur.ea) == 0) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " emits a phi but was not recorded as a phi target");
            return false;
        }
        return true;
    };
    std::size_t pos = 0;
    while (pos <= body_.size() && !failed_) {
        std::size_t nl = body_.find('\n', pos);
        if (nl == std::string::npos) nl = body_.size();
        const std::string line = body_.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) continue;
        if (line[0] != ' ' && line[0] != '\t') {
            if (line.back() == ':') {
                if (!finish()) return;
                cur = PhiBlock{};
                cur_label = line.substr(0, line.size() - 1);
                if (cur_label.compare(0, 3, "bb_") == 0) {
                    cur.is_bb = true;
                    cur.ea = static_cast<std::uint32_t>(
                        std::strtoul(cur_label.c_str() + 3, nullptr, 16));
                }
            }
            continue;
        }
        const std::size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        const std::string ins = line.substr(b);
        // ---- 实际 IR 边：`br label %X` / `br i1 …, label %X, label %Y` ----
        if (ins.compare(0, 2, "br") == 0) {
            std::size_t q = 0;
            while ((q = ins.find("label %", q)) != std::string::npos) {
                q += 7;
                std::size_t e = q;
                while (e < ins.size() && ins[e] != ',' && ins[e] != ']' && ins[e] != ' ' &&
                       ins[e] != '\t')
                    ++e;
                std::uint32_t dst = 0;
                if (parse_bb_label(ins.substr(q, e - q), &dst)) ir_preds[dst].insert(cur_label);
                q = e;
            }
        }
        // ---- 只认**我们发的** join phi：LHS 是独立计数器 `%pN` ----
        const bool is_phi = ins.size() > 2 && ins[0] == '%' && ins[1] == 'p' && ins[2] >= '0' &&
                            ins[2] <= '9' && ins.find(" = phi i32 ", 2) != std::string::npos;
        if (!is_phi) {
            cur.instr_seen = true;
            continue;
        }
        if (cur.instr_seen) cur.phi_after_instr = true;
        ++cur.phi_lines;
        std::vector<std::string> labels;
        std::size_t q = 0;
        while ((q = ins.find(", %", q)) != std::string::npos) {
            q += 3;
            std::size_t e = q;
            while (e < ins.size() && ins[e] != ',' && ins[e] != ']' && ins[e] != ' ' &&
                   ins[e] != '\t')
                ++e;
            labels.push_back(ins.substr(q, e - q));
            q = e;
        }
        if (cur.phi_lines == 1) {
            cur.first_labels = labels;
        } else if (labels != cur.first_labels) {
            fail("GPRSSA-PHI: bb_" + hexEa(cur.ea) +
                 " phi lines disagree on their incoming label set");
            return;
        }
    }
    if (!finish()) return;
    for (const std::uint32_t ea : ssa_phi_) {
        bool found = false;
        std::size_t p2 = 0;
        while (p2 <= body_.size()) {
            std::size_t nl = body_.find('\n', p2);
            if (nl == std::string::npos) nl = body_.size();
            const std::string line = body_.substr(p2, nl - p2);
            if (line == "bb_" + hexEa(ea) + ":") {
                const std::size_t next = nl + 1;
                if (next < body_.size()) {
                    std::size_t nl2 = body_.find('\n', next);
                    if (nl2 == std::string::npos) nl2 = body_.size();
                    const std::string l2 = body_.substr(next, nl2 - next);
                    const std::size_t t2 = l2.find_first_not_of(" \t");
                    if (t2 != std::string::npos && l2.compare(t2, 2, "%p") == 0 &&
                        l2.find(" = phi i32 ", t2) != std::string::npos)
                        found = true;
                }
                break;
            }
            p2 = nl + 1;
        }
        if (!found) {
            fail("GPRSSA-PHI: bb_" + hexEa(ea) + " was recorded for phi but emits none");
            return;
        }
    }
}

// =====================================================================================
// region 内 SSA 第一级（`--gpr-ssa` / `--gpr-ssa-stats`）：判据 / 出口快照 / 归一化 pred 对账
// 实施契约 = `docs/03-emulator/aot-region-ssa-design.md` §2（判据只此一份）+ 父级裁决 2026-12-01
// （**A 级 = 只做 load 侧**：flush / store 一条不动；`flushFree` 已删除、归 B 级 join/phi）。
// ★ `--gpr-ssa-stats` 是**影子**（一个字节 IR 都不改）；`--gpr-ssa` 用同一份 `cacheFree` 真 seed。
// =====================================================================================
void FnEmit::buildSsaGraph() {
    preds_.clear();
    succs_.clear();
    dynamic_src_.clear();
    nonlocal_src_.clear();
    ssa_reach_.clear();
    stopped_mid_.clear();
    exit_cache_.clear();
    // 边的**唯一**来源 = `genBlockEdges`（分区与发射共用；⛔ 不从 `.ll` 文本反推）。
    // `jcc target == fall` ⇒ 两条相同的边，`std::set` 去重成 1 个 distinct 块。
    for (const auto& kv : comp_.blocks) {
        const std::uint32_t ea = kv.first;
        const GenBlock& b = kv.second;
        // ★ C2-x87（verifier 根因）：含停机 op 的块在发射器里 `emitStop` 早退 ⇒ 不向 SSA 图
        //   贡献 `genBlockEdges` 的声明边（否则目标块 phi 拿到幽灵前驱；`bb_4ECDED -> bb_4ECE14`
        //   就是 `movlpd` = `Op::Other` 的块）。`stopped_mid_` 仍按下面的判据记。
        if (!blockHasStopOp(b)) {
            for (const GenEdge& e : genBlockEdges(b)) {
                if (e.dynamic) {
                    dynamic_src_.insert(ea);
                    continue;
                }
                if (comp_.blocks.count(e.ea) == 0) {
                    nonlocal_src_.insert(ea);
                    continue;
                }
                succs_[ea].insert(e.ea);
                preds_[e.ea].insert(ea);
            }
            // ★ B：D 体跳表 devirt 的 case 边。`genBlockEdges` 对非立即数 `Jmp` 只给 dynamic（默认
            //   HANDOFF 边），但发射器对全 local 的 devirt 表会发 `switch` 直连 `%bb_<item>` ⇒ 这些
            //   case 是**真实 SSA 边**，必须进 `preds_`（目标块 `emitProtoPhi` 的 incoming 要含它），
            //   否则跨块值静默缺项。⛔ 不改 `genBlockEdges`（U 路径的 switch 边不在本轮改动面）。
            if (dabi_ && !b.insns.empty() && b.insns.back().op == Op::Jmp &&
                b.insns.back().op0().kind != OpKind::Imm) {
                if (const std::vector<std::uint32_t>* cases = protoDevirtCases(b.insns.back().ea)) {
                    for (const std::uint32_t item : *cases) {
                        succs_[ea].insert(item);
                        preds_[item].insert(ea);
                    }
                }
            }
        }
        // `stopped_mid(P)`：**非末条**出现停机类 ⇒ `emitStop` 提前 `ret`，声明的终结符不可达。
        for (std::size_t i = 0; i + 1 < b.insns.size(); ++i) {
            const Op op = b.insns[i].op;
            if (op == Op::Hlt || op == Op::Int3 || op == Op::Int || op == Op::Other || op == Op::Invalid) {
                stopped_mid_.insert(ea);
                break;
            }
        }
    }
    // 可达性（只用来挡不可达块；根 = 本分量的 switch case 集）。
    std::vector<std::uint32_t> work;
    for (const std::uint32_t e : comp_.entries) {
        if (comp_.blocks.count(e) != 0 && ssa_reach_.insert(e).second) work.push_back(e);
    }
    while (!work.empty()) {
        const std::uint32_t u = work.back();
        work.pop_back();
        const auto it = succs_.find(u);
        if (it == succs_.end()) continue;
        for (const std::uint32_t v : it->second)
            if (ssa_reach_.insert(v).second) work.push_back(v);
    }
    // stats 的边级读数（与将来发射共用同一份判据）。
    if (ssa_stats_ != nullptr) {
        ssa_stats_->deny_dynamic += dynamic_src_.size();
        ssa_stats_->blocks_with_succ += succs_.size();
        for (const auto& kv : succs_) {
            if (kv.second.size() != 1) continue;
            ++ssa_stats_->blocks_succ1;
            const char* why = cacheDenyReason(kv.first, *kv.second.begin());
            if (why == nullptr) {
                // `flushFree` 还要求这条边是**唯一**出边（另一臂是 dynamic / 非本地时，P 的
                // flush 仍要发）。
                if (dynamic_src_.count(kv.first) != 0 || nonlocal_src_.count(kv.first) != 0)
                    ++ssa_stats_->flush_deny_nonlocal;
                continue;
            }
            if (std::strcmp(why, "multi-pred") == 0) ++ssa_stats_->flush_deny_multi_pred;
            else if (std::strcmp(why, "order") == 0) ++ssa_stats_->flush_deny_order;
            else if (std::strcmp(why, "entry") == 0) ++ssa_stats_->flush_deny_entry;
            else if (std::strcmp(why, "hook") == 0) ++ssa_stats_->flush_deny_hook;
            else ++ssa_stats_->flush_deny_other;
        }
        for (const auto& kv : succs_) {
            const GenBlock& pb = comp_.blocks.at(kv.first);
            const bool fall = !pb.terminated;
            const bool jcc = pb.terminated && !pb.insns.empty() && pb.insns.back().op == Op::Jcc;
            for (const std::uint32_t q : kv.second) {
                const char* why = cacheDenyReason(kv.first, q);
                if (why == nullptr) {
                    ++ssa_stats_->free_edges;
                    if (fall) ++ssa_stats_->free_fall;
                    else if (jcc) ++ssa_stats_->free_jcc;
                    else ++ssa_stats_->free_br;
                } else if (std::strcmp(why, "multi-pred") == 0) {
                    ++ssa_stats_->deny_multi_pred;
                } else if (std::strcmp(why, "order") == 0) {
                    ++ssa_stats_->deny_order;
                } else if (std::strcmp(why, "entry") == 0) {
                    ++ssa_stats_->deny_entry;
                } else if (std::strcmp(why, "hook") == 0) {
                    ++ssa_stats_->deny_hook;
                } else if (std::strcmp(why, "intrinsic") == 0) {
                    ++ssa_stats_->deny_intrinsic;
                } else if (std::strcmp(why, "dropped") == 0) {
                    ++ssa_stats_->deny_dropped;
                } else if (std::strcmp(why, "shim") == 0) {
                    ++ssa_stats_->deny_shim;
                } else if (std::strcmp(why, "stopped") == 0) {
                    ++ssa_stats_->deny_stopped;
                } else if (std::strcmp(why, "unreachable") == 0) {
                    ++ssa_stats_->deny_unreachable;
                } else if (std::strcmp(why, "no-s7") == 0) {
                    ++ssa_stats_->deny_no_s7;
                }
            }
        }
    }
}

bool FnEmit::cacheFreeCore(std::uint32_t p, std::uint32_t q) const {
    // #11 `--no-s7`：没有内部直连边（那个开关的语义 = 回到逐块回 trampoline）。
    if (!structure_.enabled) return false;
    // #1 component 根：dispatcher 能从 `%st` 直接进根。
    if (q == comp_.root) return false;
    // #2/#3 派发入口集（★ 含 D21 跳表 case；⛔ 不是 `entries_` = all_entries）。
    if (gpr_entries_.count(q) != 0) return false;
    // #3 别的分量 / 无块（本地边上机械为假，保留同形判断）。
    if (comp_.blocks.count(q) == 0) return false;
    // #4 宿主语义钩子：必须由 dispatcher 进。
    if (mustDispatchAt(q)) return false;
    // #10 intrinsic 根（内建块只从派发边界的根进：U switch 根 case / D entry_pdabi 根分支）。
    if (structure_.intrinsic_roots.count(q) != 0) return false;
    // #9 被丢弃的派生 leader（没有块 ⇒ 交回 trampoline）。
    if (dropped_.count(q) != 0) return false;
    // #8 shim 桩页 / 回调续延。
    if (inShimPage(q)) return false;
    // #16 不可达块（A 拿不到快照的依据不成立；也避免 LLVM 支配判定拒）。
    if (ssa_reach_.count(q) == 0) return false;
    // #15 前驱中途停机：声明的终结符不可达 ⇒ 它的"出口"不是一个出口。
    if (stopped_mid_.count(p) != 0) return false;
    // #12 ★ 目标**恰好**一个前驱且就是 P（多前驱 Q 被 seed ⇒ 用单一前驱的值，另一条路径错）。
    const auto it = preds_.find(q);
    if (it == preds_.end() || it->second.size() != 1) return false;
    if (*it->second.begin() != p) return false;
    // #13 ★ 发射序：`comp_.blocks` 按 EA 升序发射（`run()`），快照必须**已经拍过**。
    if (!(p < q)) return false;
    return true;
}

bool FnEmit::flushSkipWouldBeFree(std::uint32_t p) const {
    // ⚠ **B 级证据**，不是 A 的判据（A 只做 load 侧，flush 一条都不动）。留着它只为报告里的
    //   "为什么 A 拿不到 store"：唯一后继 + 目标可 seed 的块只有 48 个（真闭包）。
    if (dynamic_src_.count(p) != 0) return false;
    if (nonlocal_src_.count(p) != 0) return false;
    const auto it = succs_.find(p);
    if (it == succs_.end() || it->second.size() != 1) return false;
    return cacheFreeCore(p, *it->second.begin());
}

const char* FnEmit::cacheDenyReason(std::uint32_t p, std::uint32_t q) const {
    if (!structure_.enabled) return "no-s7";
    if (q == comp_.root) return "entry";
    if (gpr_entries_.count(q) != 0) return "entry";
    if (comp_.blocks.count(q) == 0) return "entry";
    if (mustDispatchAt(q)) return "hook";
    if (structure_.intrinsic_roots.count(q) != 0) return "intrinsic";
    if (dropped_.count(q) != 0) return "dropped";
    if (inShimPage(q)) return "shim";
    if (ssa_reach_.count(q) == 0) return "unreachable";
    if (stopped_mid_.count(p) != 0) return "stopped";
    const auto it = preds_.find(q);
    if (it == preds_.end() || it->second.size() != 1) return "multi-pred";
    if (*it->second.begin() != p) return "multi-pred";
    if (!(p < q)) return "order";
    return nullptr;
}

void FnEmit::snapshotExit(std::uint32_t ea) {
    ExitSnap& s = exit_cache_[ea];
    for (int i = 0; i < 9; ++i) s.cache[i] = reg_cache_[i];
}

std::uint8_t FnEmit::dirtyGprMask() const {
    std::uint8_t m = 0;
    for (int i = 0; i < 8; ++i)
        if (reg_dirty_[i]) m = static_cast<std::uint8_t>(m | (1u << i));
    return m;
}

void FnEmit::verifySsaPredsAgainstIr() {
    // ★ 父级裁决 ③：内联子块（`x87p_*` / `s7_*` / `dv_*` / `st_*` / `cx*` / `sse*`…）的 `br` 是
    //   **所属 guest 块的出口** ⇒ 先折回所属块，再与 `preds_` 对账。只核**被 seed 的**目标块。
    //   ⛔ 不把"内联子块的入口"当 seed 目标（保守：它们仍然从当前块的状态继续）。
    if (ssa_seeded_.empty()) return;
    std::map<std::uint32_t, std::set<std::uint32_t>> folded;  // 目标块 → 归一化后的前驱 guest 块
    std::string cur_label;
    auto noteTarget = [&](const std::string& target_label) {
        if (target_label.compare(0, 3, "bb_") != 0) return;
        const std::uint32_t q =
            static_cast<std::uint32_t>(std::strtoul(target_label.c_str() + 3, nullptr, 16));
        if (ssa_seeded_.count(q) == 0) return;
        // 源 label 归一化：`bb_<EA>` 就是它自己；否则查发射期记下的**所属 guest 块**。
        std::uint32_t owner = 0;
        if (cur_label.compare(0, 3, "bb_") == 0) {
            owner = static_cast<std::uint32_t>(std::strtoul(cur_label.c_str() + 3, nullptr, 16));
        } else {
            const auto it = inline_owner_.find(cur_label);
            if (it == inline_owner_.end()) {
                fail("GPRSSA: bb_" + hexEa(q) + " has predecessor label '" + cur_label +
                     "' that is neither a guest block nor a known inline subblock");
                return;
            }
            owner = it->second;
        }
        folded[q].insert(owner);
    };
    std::size_t p = 0;
    while (p <= body_.size()) {
        std::size_t nl = body_.find('\n', p);
        if (nl == std::string::npos) nl = body_.size();
        const std::string line = body_.substr(p, nl - p);
        if (!line.empty() && line[0] != ' ' && line[0] != '}' && line.back() == ':')
            cur_label = line.substr(0, line.size() - 1);
        std::size_t pos = 0;
        const std::string needle = "label %";
        while ((pos = line.find(needle, pos)) != std::string::npos) {
            pos += needle.size();
            std::size_t e = pos;
            while (e < line.size() && line[e] != ',' && line[e] != ']' && line[e] != ' ' && line[e] != '\t')
                ++e;
            noteTarget(line.substr(pos, e - pos));
            if (failed_) return;
            pos = e;
        }
        p = nl + 1;
    }
    for (const std::uint32_t q : ssa_seeded_) {
        const auto pit = preds_.find(q);
        const std::set<std::uint32_t> want = pit == preds_.end() ? std::set<std::uint32_t>() : pit->second;
        const auto fit = folded.find(q);
        const std::set<std::uint32_t> got = fit == folded.end() ? std::set<std::uint32_t>() : fit->second;
        if (got != want) {
            fail("GPRSSA: normalized IR predecessor mismatch for bb_" + hexEa(q) + " (IR=" +
                 std::to_string(got.size()) + " guest_preds, " + std::to_string(want.size()) + " preds_)");
            return;
        }
    }
}

// ---- §4 的**第二份**否定清单（⛔ 不调用 gprKillOfEdge / localBlockEdge）-------------------
// 每条边界一个独立判断；任一条命中 ⇒ 这条边本来就不许过滤 ⇒ 生成期硬错（第一份实现漏了）。
bool FnEmit::gprBoundaryDenyIndependent(std::uint32_t target) const {
    // 1. component 入口块（`switch` 的根 case / `entry:` 进来的状态来自 `%st`）。
    if (target == comp_.root) return true;
    // 2. 多入口 / switch case 目标（含 call resume 与 D21 跳表加进来的 EA）。
    //    ★ 同样用**派发入口集**（`gpr_entries_`）—— 两张清单的输入必须都是它，否则 D21 共模漏。
    for (const std::uint32_t e : gpr_entries_)
        if (e == target) return true;
    // 3. dispatcher 入口 / 别的分量：本分量里没有这个块。
    if (comp_.blocks.find(target) == comp_.blocks.end()) return true;
    // 4. 宿主调用边界（`mustDispatchAt` 的同一张表：S7 之后钩子必须留在派发边界）。
    for (const std::uint32_t h : structure_.hook_eas)
        if (h == target) return true;
    // 5. `ret i32 <const>` / `ret i32 %t` 的落点不在余下判断里 —— 它们不是"块目标"，由调用方
    //    只在内部 `br` / `jcc` / 单元内 `jmp` 上记账（`emitEdge` / `blockExitGprMask`）。
    // 6. 间接控制流：同上（`dynamic` 边永不进 `gpr_skipped_`）。
    // 7. SEH 派发边界：`ret i32` 出口 + shim 调用，同上。
    // 8. shim 回调续延 / shim 桩页。
    if (structure_.shim_begin != structure_.shim_end && target >= structure_.shim_begin &&
        target < structure_.shim_end)
        return true;
    // 9. 钩子 / dropped（`dropped_` 没有块，但保留一条独立判断，防止将来口径变化）。
    for (const std::uint32_t d : dropped_)
        if (d == target) return true;
    // 10. `bb_exit_*` / `bad` / halt / intrinsic 根。
    for (const auto& kv : structure_.intrinsic_roots)
        if (kv.first == target) return true;
    // 11. `--no-s7`：没有内部直连边，一切 mask 都该是 0xFF。
    if (!structure_.enabled) return true;
    return false;
}

// ---- §2.4 的生成期硬检查：读**已发射的 IR 文本**，独立验"被跳过的槽在目标闭包里先被写" ------
// ⛔ 与 `gprRWOf` / `computeGprLiveness` 不共享任何代码：这里解析 `%st` 的 GEP / store / load /
//   宿主调用 / 终结符。表漏一个 use 会以"IR 里先 load"的形式当场暴露 ⇒ `lift-gen` exit 1。
void FnEmit::verifyGprSkipsAgainstIr() {
    struct IrBlock {
        std::uint8_t first_bad = 0;    // 块内对某槽的第一次访问是 load / 宿主屏障
        std::uint8_t first_store = 0;  // 块内对某槽的第一次访问是整写
        bool escape = false;           // 块出口把 %st 交给别人（ret / switch / trap / 无静态后继）
        std::vector<std::string> succ;
    };
    std::map<std::string, IrBlock> blocks;
    IrBlock* cur = nullptr;
    std::map<std::string, int> gep;  // 本块内 temp → %st 槽（0..7；8 = EFLAGS，不参与）
    auto mark = [&](std::uint8_t* dst, int slot) {
        *dst = static_cast<std::uint8_t>(*dst | (1u << slot));
    };
    auto mark_bad_all_pending = [&]() {
        if (cur == nullptr) return;
        for (int s = 0; s < 8; ++s) {
            const std::uint8_t bit = static_cast<std::uint8_t>(1u << s);
            if ((cur->first_bad & bit) == 0 && (cur->first_store & bit) == 0)
                cur->first_bad = static_cast<std::uint8_t>(cur->first_bad | bit);
        }
    };
    auto is_host_call = [](const std::string& ins) {
        const std::size_t c = ins.find("call ");
        if (c == std::string::npos) return false;
        const std::size_t at = ins.find('@', c);
        if (at == std::string::npos) return false;
        std::size_t end = at + 1;
        while (end < ins.size() && ((ins[end] >= 'a' && ins[end] <= 'z') ||
                                    (ins[end] >= 'A' && ins[end] <= 'Z') ||
                                    (ins[end] >= '0' && ins[end] <= '9') || ins[end] == '_' ||
                                    ins[end] == '.'))
            ++end;
        const std::string callee = ins.substr(at + 1, end - at - 1);
        // `lift_tick` 只碰 `%cpu->insns`，不读 `%st`；`llvm.*` 是内建（不读 `%st`）。
        if (callee == "lift_tick") return false;
        if (callee.size() > 5 && callee.compare(0, 5, "llvm.") == 0) return false;
        return true;
    };
    const std::string& ir = off_body_;  // ★ 完整 store 集合的那份（见 `off_body_` 的注释）
    std::size_t pos = 0;
    while (pos <= ir.size()) {
        std::size_t nl = ir.find('\n', pos);
        if (nl == std::string::npos) nl = ir.size();
        const std::string line = ir.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.empty()) continue;
        if (line[0] != ' ' && line[0] != '\t') {
            if (line.back() == ':') {
                const std::string name = line.substr(0, line.size() - 1);
                cur = &blocks[name];
                gep.clear();
            }
            continue;
        }
        if (cur == nullptr) continue;
        if (line.size() > 1 && line[1] == ';') continue;  // 缩进的注释行
        std::size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        const std::string ins = line.substr(b);
        // ---- GEP：%tN = getelementptr i8, ptr %st, i64 <off> ----
        {
            const std::string needle = " = getelementptr i8, ptr %st, i64 ";
            const std::size_t at = ins.find(needle);
            if (at != std::string::npos) {
                const std::string name = ins.substr(0, at);
                const std::string off_s = ins.substr(at + needle.size());
                char* endp = nullptr;
                const long long off = std::strtoll(off_s.c_str(), &endp, 10);
                if (endp != off_s.c_str() && off >= 0 && off % 4 == 0 && off / 4 <= 8)
                    gep[name] = static_cast<int>(off / 4);
            }
        }
        // ---- 宿主调用 = 屏障（它读到 `%st` 的当前值 ⇒ 还没写过的槽就是前驱的值）----
        if (is_host_call(ins)) mark_bad_all_pending();
        // ---- store i32 <v>, ptr %tX, align 4 ----
        if (ins.compare(0, 10, "store i32 ") == 0) {
            const std::size_t at = ins.find(", ptr ");
            if (at != std::string::npos && ins.find(", align 4", at) != std::string::npos) {
                const std::size_t lo = at + 6;
                const std::size_t hi = ins.find(',', lo);
                const std::string name = ins.substr(lo, hi == std::string::npos ? hi : hi - lo);
                const auto it = gep.find(name);
                if (it != gep.end() && it->second < 8) mark(&cur->first_store, it->second);
            }
        }
        // ---- %tY = load i32, ptr %tX, align 4 ----
        {
            const std::string needle = " = load i32, ptr ";
            const std::size_t at = ins.find(needle);
            if (at != std::string::npos && ins.find(", align 4", at) != std::string::npos) {
                const std::size_t lo = at + needle.size();
                const std::size_t hi = ins.find(',', lo);
                const std::string name = ins.substr(lo, hi == std::string::npos ? hi : hi - lo);
                const auto it = gep.find(name);
                if (it != gep.end() && it->second < 8) mark(&cur->first_bad, it->second);
            }
        }
        // ---- 终结符 / 后继 ----
        auto add_succ = [&](const std::string& s) {
            std::size_t k = s.find("label %");
            while (k != std::string::npos) {
                std::size_t lo = k + 7;
                std::size_t hi = lo;
                while (hi < s.size() && s[hi] != ',' && s[hi] != ' ' && s[hi] != ']') ++hi;
                cur->succ.push_back(s.substr(lo, hi - lo));
                k = s.find("label %", hi);
            }
        };
        if (ins.compare(0, 9, "br label ") == 0) add_succ(ins);
        else if (ins.compare(0, 6, "br i1 ") == 0) add_succ(ins);
        else if (ins.compare(0, 4, "ret ") == 0) cur->escape = true;
        else if (ins == "unreachable") cur->escape = true;
        else if (ins.compare(0, 7, "switch ") == 0) cur->escape = true;
    }
    // ---- 不动点：bad(B) = 块内先读的槽 ∪ （块内没访问过的槽 ∩ 后继 bad / escape）----
    // ★ 初值必须取"下界"：escape 块的正确值 = first_bad ∪ (块内没访问过的槽)，**不是**裸 0xFF。
    //   （裸 0xFF 会被同一轮里先访问的后继读到 ⇒ 再降下来 ⇒ 非单调 ⇒ 假红。）
    std::map<std::string, std::uint8_t> bad;
    for (const auto& kv : blocks) {
        const std::uint8_t no_access = static_cast<std::uint8_t>(
            ~(kv.second.first_bad | kv.second.first_store) & 0xFFu);
        bad[kv.first] = static_cast<std::uint8_t>(
            kv.second.first_bad | (kv.second.escape ? no_access : 0u));
    }
    bool changed = true;
    std::size_t rounds = 0;
    while (changed) {
        if (++rounds > 4 * blocks.size() + 64) break;  // 单调增 ⇒ 8 位至多 8 轮
        changed = false;
        for (const auto& kv : blocks) {
            const IrBlock& ib = kv.second;
            std::uint8_t inherited = 0;
            if (ib.escape) {
                inherited = 0xFFu;
            } else {
                for (const std::string& s : ib.succ) {
                    const auto it = bad.find(s);
                    inherited = static_cast<std::uint8_t>(
                        inherited | (it == bad.end() ? 0xFFu : it->second));
                }
            }
            const std::uint8_t no_access = static_cast<std::uint8_t>(
                ~(ib.first_bad | ib.first_store) & 0xFFu);
            const std::uint8_t cand =
                static_cast<std::uint8_t>(ib.first_bad | (no_access & inherited));
            if (cand != bad[kv.first]) {
                bad[kv.first] = cand;
                changed = true;
            }
        }
    }
    static const char* kSlotNames[8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
    for (const GprSkipped& sk : gpr_skipped_) {
        // 第二份 §4 否定清单（与 `gprKillOfEdge` 互不共享）：命中 ⇒ 第一份实现漏了一条边界。
        if (gprBoundaryDenyIndependent(sk.target)) {
            fail("GPRLIVE: edge " + hexEa(sk.pred) + " -> " + hexEa(sk.target) +
                 " 落在 §4 的保守边界上（第二份否定清单命中；第一份实现不一致）");
            return;
        }
        const std::string label = "bb_" + hexEa(sk.target);
        const auto it = blocks.find(label);
        if (it == blocks.end()) {
            fail("GPRLIVE: edge " + hexEa(sk.pred) + " -> " + hexEa(sk.target) +
                 " 的目标块在已发射的 IR 里不存在");
            return;
        }
        for (int s = 0; s < 8; ++s) {
            if ((sk.slots & (1u << s)) == 0) continue;
            if ((bad[it->first] & (1u << s)) != 0) {
                fail(std::string("GPRLIVE: edge ") + hexEa(sk.pred) + " -> " + hexEa(sk.target) +
                     " slot=" + std::to_string(s) + " (" + kSlotNames[s] +
                     ") 在目标块的后继闭包里先被读（live_in 不一致）");
                return;
            }
        }
    }
}

void FnEmit::collectGprLiveStats(GprLiveStats* out) const {
    if (out == nullptr) return;
    out->st_stores += st_store_lines_;
    if (gpr_live_ == nullptr) return;
    for (const auto& kv : comp_.blocks) {
        const GenBlock& b = kv.second;
        ++out->blocks;
        if (b.insns.empty()) continue;
        const Insn& last = b.insns.back();
        std::uint8_t exit = 0;
        const auto em = gpr_exit_mask_.find(b.ea);
        if (em != gpr_exit_mask_.end()) exit = em->second;
        // ★ 块中途停机的块：真实出口是那次 `emitStop`（全量 flush），不是不可达后缀的终结符。
        //   ⇒ 按 §4 的边界归类（0 条跳过），与实际删除量一致（复审 B.5 overcount 的修复）。
        if (gpr_stopped_mid_.count(b.ea) != 0) {
            out->boundary_blocked += static_cast<std::uint64_t>(popcount8(exit));
            continue;
        }
        // ★ 入口 / case 判据 = **派发入口集**（含 D21），与 `gprKillOfEdge` 同一份输入。
        auto is_entry = [&](std::uint32_t t) { return gpr_entries_.count(t) != 0; };
        if (!b.terminated) {
            const std::uint32_t t = last.ea + last.length;
            std::uint8_t kill = 0;
            if (gprKillOfEdge(t, &kill)) {
                out->skippable_fall += static_cast<std::uint64_t>(popcount8(exit & kill));
                ++out->filter_edges;
            } else if (is_entry(t)) {
                out->entry_blocked += static_cast<std::uint64_t>(popcount8(exit));
            } else {
                out->boundary_blocked += static_cast<std::uint64_t>(popcount8(exit));
            }
            continue;
        }
        if (last.op == Op::Jcc) {
            const std::uint32_t t = genBranchTarget(last);
            const std::uint32_t f = last.ea + last.length;
            std::uint8_t k1 = 0;
            std::uint8_t k2 = 0;
            if (gprKillOfEdge(t, &k1) && gprKillOfEdge(f, &k2)) {
                out->skippable_jcc +=
                    static_cast<std::uint64_t>(popcount8(static_cast<std::uint8_t>(exit & k1 & k2)));
                ++out->filter_edges;
            } else if (is_entry(t) || is_entry(f)) {
                out->entry_blocked += static_cast<std::uint64_t>(popcount8(exit));
            } else {
                out->boundary_blocked += static_cast<std::uint64_t>(popcount8(exit));
            }
            continue;
        }
        if (last.op == Op::Jmp && last.op0().kind == OpKind::Imm) {
            const std::uint32_t t = genBranchTarget(last);
            std::uint8_t kill = 0;
            if (comp_.blocks.count(t) != 0 && !mustDispatchAt(t) && gprKillOfEdge(t, &kill)) {
                out->skippable_br += static_cast<std::uint64_t>(popcount8(exit & kill));
                ++out->filter_edges;
            } else if (is_entry(t)) {
                out->entry_blocked += static_cast<std::uint64_t>(popcount8(exit));
            } else {
                out->boundary_blocked += static_cast<std::uint64_t>(popcount8(exit));
            }
            continue;
        }
        // ret / call / 间接 / 停机面 / trap：契约上的全量回填（§4-4/5/6/7/9/10）。
        out->boundary_blocked += static_cast<std::uint64_t>(popcount8(exit));
    }
}

std::string FnEmit::readRegValue(Reg reg) {
    const RegSpec spec = regSpec(reg);
    // ★ 2026-11-15：段寄存器**在 `%cpu` 里**（`X86::seg[6]`，u16；偏移契约 = `x87l::kSeg`）。
    //   语义真源 `x86.cpp:31`：`case RegClass::Seg: return seg[spec.index];`（零扩展到 i32）。
    //   ⛔ 不走 `loadReg`（那是 `%st` 的 8 GPR + eflags，里面没有 seg）。
    if (spec.cls == RegClass::Seg) {
        const std::string h = tmp();
        add(h + " = load i16, ptr " + cpuGep(x87l::kSeg + x87l::kSegStride * spec.index) +
            ", align 2");
        const std::string z = tmp();
        add(z + " = zext i16 " + h + " to i32");
        return z;
    }
    const std::string full = loadReg(spec.index);
    switch (spec.cls) {
        case RegClass::Gpr32: return full;
        case RegClass::Gpr16: return andv(full, 0xFFFFu);
        case RegClass::Gpr8: {
            if (spec.byte_off == 0) return andv(full, 0xFFu);
            std::string hi = bin("lshr", "i32", full, "8");
            return andv(hi, 0xFFu);
        }
        default: return "0";
    }
}

// 照 `X86::writeReg`：32 位整写；16 位保留高 16；8 位低/高半各自只改自己的字节。
void FnEmit::writeRegValue(Reg reg, const std::string& v) {
    const RegSpec spec = regSpec(reg);
    // ★ 2026-11-15：段寄存器写（`x86.cpp:55`：`seg[index] = value & 0xFFFF`）。
    if (spec.cls == RegClass::Seg) {
        const std::string t = tmp();
        add(t + " = trunc i32 " + v + " to i16");
        add("store i16 " + t + ", ptr " + cpuGep(x87l::kSeg + x87l::kSegStride * spec.index) +
            ", align 2");
        return;
    }
    switch (spec.cls) {
        case RegClass::Gpr32: storeReg(spec.index, v); break;
        case RegClass::Gpr16: {
            const std::string cur = loadReg(spec.index);
            storeReg(spec.index, bin("or", "i32", andv(cur, 0xFFFF0000u), andv(v, 0xFFFFu)));
            break;
        }
        case RegClass::Gpr8: {
            const unsigned shift = 8u * spec.byte_off;
            const std::string cur = loadReg(spec.index);
            std::string cleared = andv(cur, ~(0xFFu << shift));
            std::string part = andv(v, 0xFFu);
            if (shift != 0) part = bin("shl", "i32", part, i32c(shift));
            storeReg(spec.index, bin("or", "i32", cleared, part));
            break;
        }
        default: break;
    }
}

// 照 `X86::eaOf`：disp 起头，+ base，+ index*scale（32 位回绕）。
// ★ A2：**不带零项**（`add i32 0, %x` / `add i32 %x, 0` 是恒等 ⇒ 零语句）。
//   求值顺序与旧式 `((disp + base) + index*scale)` 完全一致，只是把 disp==0 那一项省掉；
//   全空（disp==0 且无 base/index）仍然是常量 `0`。⚠ 32 位回绕语义不变（加法仍逐条发）。
std::string FnEmit::eaOf(const MemOperand& m) {
    std::string ea;
    if (m.disp != 0) ea = i32c(m.disp);
    if (m.base != Reg::None) {
        const std::string b = loadReg(regSpec(m.base).index);
        ea = ea.empty() ? b : bin("add", "i32", ea, b);
    }
    if (m.index != Reg::None) {
        std::string ix = loadReg(regSpec(m.index).index);
        if (m.scale != 1) ix = bin("mul", "i32", ix, i32c(m.scale));
        ea = ea.empty() ? ix : bin("add", "i32", ea, ix);
    }
    // ★ 2026-11-15：`fs:` / `gs:` 覆盖 —— 语义真源是 `x86.cpp:68-75` 的 `X86::eaOf`：
    //   `if (m.seg_fs && fs_base) ea += fs_base;`（加 0 是恒等 ⇒ 这里无条件加，逐位相同）。
    //   偏移契约在 `runtime/x87_layout.h`（kFsBase / kGsBase），⛔ 不是宿主段寄存器。
    //   · U 体：基址来自 `%cpu`；
    //   · D 体（U1）：fs/gs 必须走 `%host`（HostCtx*）→ `HostCtx.cpu`（X86*）→
    //     `X86.fs_base/gs_base` 两级取址，**不依赖**局部 `%cpu`（即使 x87 / note_write 路径
    //     让入口派生了它）。⛔ 不能把 `%host` 直接按 52/56 取址 ——
    //     `HostCtx+52/56` 是 `HostCtx.state.s.fs_base/gs_base`（不是活镜像，值可能是 0/陈旧）。
    //     `HostCtx.cpu` 的偏移用 `offsetof`（布局漂移自动跟随，⛔ 裸 272）。
    if (m.seg_fs || m.seg_gs) {
        const std::uint64_t xoff = m.seg_fs ? x87l::kFsBase : x87l::kGsBase;
        const std::string b = tmp();
        if (dabi_) {
            const std::string hp = tmp();
            add(hp + " = getelementptr i8, ptr %host, i64 " +
                std::to_string(offsetof(lift::proto::HostCtx, cpu)));
            const std::string cpup = tmp();
            add(cpup + " = load ptr, ptr " + hp + ", align 8");
            const std::string bp = tmp();
            add(bp + " = getelementptr i8, ptr " + cpup + ", i64 " + std::to_string(xoff));
            add(b + " = load i32, ptr " + bp + ", align 4");
        } else {
            add(b + " = load i32, ptr " + cpuGep(xoff) + ", align 4");
        }
        ea = ea.empty() ? b : bin("add", "i32", ea, b);
    }
    return ea.empty() ? std::string("0") : ea;
}

std::string FnEmit::loadMemAt(const std::string& ea, unsigned size) {
    const std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    const std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    const std::string v = tmp();
    // ★ 一律 align 1：guest 地址不保证对齐（夹具里 kBuf 就是故意非对齐的）；
    //   `align 4` 在 LLVM 里是"我保证对齐"的承诺，违约是 UB。语义优先。
    switch (size) {
        case 1: {
            add(v + " = load i8, ptr " + p + ", align 1");
            const std::string z = tmp();
            add(z + " = zext i8 " + v + " to i32");
            return z;
        }
        case 2: {
            add(v + " = load i16, ptr " + p + ", align 1");
            const std::string z = tmp();
            add(z + " = zext i16 " + v + " to i32");
            return z;
        }
        default: add(v + " = load i32, ptr " + p + ", align 1"); return v;
    }
}

std::string FnEmit::loadMemValue(const MemOperand& m) { return loadMemAt(eaOf(m), m.size); }

// 数据写通道（原 `X86::writeMem` 的语义；那个成员已删）：先 `lift_note_write`（现在只剩
// `LIFT_WATCH` 的写观察）再写。`push/pop` 不走这里。
// ★ `ir_target_.note_write`（CMake `LIFT_AOT_NOTE_WRITE`，缺省 OFF）：
//   OFF ⇒ 只发 store（纯 guest store **不是**宿主调用 ⇒ ⛔ 不发 `syncBeforeHostCall()`，也就
//   不需要为它 `flushTick/flushRegs`）；ON ⇒ 与今天逐字节一致（SMC 记账 + 调用前的同步）。
void FnEmit::storeMemAt(const std::string& ea, unsigned size, const std::string& v) {
    if (ir_target_.note_write) {
        // ★ C2-x87：`@lift_note_write(ptr %cpu, …)` 直接引用 `%cpu`（不经 cpuGep）⇒ 在 D body
        //   里也必须在发它之前置位，入口才会派生局部 `%cpu`（`LIFT_AOT_NOTE_WRITE=ON` 路径）。
        noteDabiCpuUse();
        // ★ 宿主调用之前先把挂账的条数发出去 + 把块内寄存器缓存写回 `%st`（E2 / S2）：
        //   `lift_note_write` 也是宿主调用（口径：**任何**宿主调用之前 `%st` 都是同步的）。
        //   本条自己**还没**执行完 ⇒ 不在这批 tick 里（pending 只含之前的指令）。
        //   ★ 顺序：先 tick 再 flush —— 两者都在调用之前，互不依赖；`flushRegs()` **不**清缓存，
        //     所以 `ea` 在调用方算得再早也不受影响（flush 只写回 `%st`，不改 SSA 值）。
        syncBeforeHostCall();
        add("call void @lift_note_write(ptr %cpu, i32 " + ea + ", i32 " + std::to_string(size) + ")");
        stats_->used_note_write = true;
    }
    const std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    const std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    switch (size) {
        case 1: {
            const std::string t = tmp();
            add(t + " = trunc i32 " + v + " to i8");
            add("store i8 " + t + ", ptr " + p + ", align 1");
            break;
        }
        case 2: {
            const std::string t = tmp();
            add(t + " = trunc i32 " + v + " to i16");
            add("store i16 " + t + ", ptr " + p + ", align 1");
            break;
        }
        default: add("store i32 " + v + ", ptr " + p + ", align 1"); break;
    }
}

void FnEmit::storeMemValue(const MemOperand& m, const std::string& v) {
    storeMemAt(eaOf(m), m.size, v);
}

// 从显式 EA 读一个 i32（`ret` 的返回地址 / `leave` 的保存 EBP 用）。
std::string FnEmit::loadAt(const std::string& ea) {
    const std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    const std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    const std::string v = tmp();
    add(v + " = load i32, ptr " + p + ", align 1");
    return v;
}

// 照 `rd(cpu, op) = readOp(op) & maskOf(op.size)`。
std::string FnEmit::readValue(const Operand& op) {
    const unsigned size = op.size != 0 ? op.size : 4u;
    switch (op.kind) {
        case OpKind::Reg: return maskVal(readRegValue(op.reg), size);
        case OpKind::Imm: return i32c(static_cast<std::uint32_t>(op.imm) & maskOfSize(size));
        case OpKind::Mem: return maskVal(loadMemValue(op.mem), size);
        default: return "0";
    }
}

// 照 `wr(cpu, op, v)`：先按 op.size 截断，再按 Reg（合并）/ Mem（writeMem）写。
void FnEmit::writeDest(const Operand& op, const std::string& v) {
    const unsigned size = op.size != 0 ? op.size : 4u;
    const std::string x = maskVal(v, size);
    switch (op.kind) {
        case OpKind::Reg: writeRegValue(op.reg, x); break;
        case OpKind::Mem: storeMemValue(op.mem, x); break;
        default: break;
    }
}

void FnEmit::pushValue(const std::string& v) {
    const std::string esp = loadReg(4);
    const std::string esp2 = bin("sub", "i32", esp, "4");
    storeReg(4, esp2);
    const std::string p_ea = memPtrFor(esp2);
    add("store i32 " + v + ", ptr " + p_ea + ", align 1");
}

// `pushValue` 的地址计算抽出来（避免两条语句里各写一遍 zext/gep 的样板）。
std::string FnEmit::memPtrFor(const std::string& ea) {
    const std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    const std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    return p;
}

std::string FnEmit::popValue() {
    const std::string esp = loadReg(4);
    const std::string v = loadAt(esp);
    const std::string esp2 = bin("add", "i32", esp, "4");
    storeReg(4, esp2);
    return v;
}

// ---------------------------------------------------------------------------------------
// flags（S3-a：六位 i1 槽 + base 字；逐位照 exec.cpp / exec_integer.cpp）
// ---------------------------------------------------------------------------------------
std::string FnEmit::loadEflags() { return loadReg(8); }
void FnEmit::storeEflags(const std::string& v) { storeReg(8, v); }

std::string FnEmit::flagCond(const std::string& eflags, std::uint32_t bit) {
    return bin("icmp ne", "i32", andv(eflags, bit), "0");
}

std::string FnEmit::parity(const std::string& v) {
    const std::string low = andv(v, 0xFFu);
    const std::string pc = tmp();
    add(pc + " = call i32 @llvm.ctpop.i32(i32 " + low + ")");
    stats_->used_ctpop = true;
    const std::string odd = andv(pc, 1u);
    return bin("icmp eq", "i32", odd, "0");
}

void FnEmit::fail(const std::string& why) {
    if (failed_) return;
    failed_ = true;
    char b[24];
    std::snprintf(b, sizeof(b), "0x%08X", cur_ea_);
    fail_why_ = why + " @ " + b;
}

std::string FnEmit::uCallCallee(std::uint32_t owner_root, std::uint32_t target) {
    // ★ 不变量：U 分量 in-frame 的 U→D 调用必须执行 callee 的 **U 体**；只有 trampoline
    //   派发（派发表 root entry → `@lift_cc_<root>` 的 `pd_go`）才允许进 D 体。
    //   U 体只在闭包档发射（D 分量上 `has_old_body_ = dabi_ && dabi_closure_`）⇒ 非闭包时没有
    //   可用的 `@lift_old_`，此时⛔ 不能落回 `@lift_cc_`（会进 D 体），而是点名 fail。
    const bool d_root = target == owner_root && ir_target_.proto_dabi_eas.count(owner_root) != 0;
    std::string name = genFunctionName(owner_root);
    // ⚠ 用**全局**闭包开关（`ir_target_.proto_dabi_closure`），⛔ 不是本分量的 `dabi_closure_`：
    //   U 分量 / old body 的 `dabi_` 是 false ⇒ 那个成员恒 false，会永远走 fail 而不是改道。
    if (!dabi_ && d_root && ir_target_.proto_dabi_closure)
        name = "lift_old_" + hexEa(owner_root);
    // ★ 生成期自检（防 gate 被改回）：U 分量里，目标是 D root 的 call/tail call 绝不许
    //   发成 `@lift_cc_<root>`（那会经 `pd_go` 进 D 体）。
    if (!dabi_ && d_root && name.compare(0, 8, "lift_cc_") == 0) {
        fail("proto-dabi gate: U in-frame call/tail call to D root 0x" + hexEa(target) +
             " would enter the D body (@lift_cc_ + pd_go)");
        return "lift_cc_gate_bad";
    }
    return name;
}

std::uint8_t FnEmit::valueMask() const {
    std::uint8_t v = 0;
    for (int b = 0; b < 6; ++b)
        if (slot_[b] == Slot::Value) v = static_cast<std::uint8_t>(v | (1u << b));
    return v;
}

// 读一位：Value ⇒ 直接给 SSA；FromBase ⇒ 从 base 的位取（今天的 `flagCond`）；
// Poison ⇒ **生成期硬错**（"写了但没人读"与"有人读"同时成立 = 活性自相矛盾）。
std::string FnEmit::readBit(int b) {
    if (slot_[b] == Slot::Value) return slot_val_[b];
    if (slot_[b] == Slot::FromBase)
        return bin("icmp ne", "i32", andv(loadEflags(), kBitWeight[b]), "0");
    fail("读了 Poison 位（flags 活性自相矛盾）");
    return "false";
}

void FnEmit::deliverBit(int b, std::string v) {
    // ★ 2026-11-15：条件写门（见 `deliver_guard_` 的声明）。先读旧值 —— deliver 会覆盖槽。
    if (!deliver_guard_.empty()) v = select1(deliver_guard_, "i1", v, readBit(b));
    slot_[b] = Slot::Value;
    slot_val_[b] = std::move(v);
    ++stats_->flags_deliver[b];
}

// ★ 写者死位必须 kill：否则槽里留着的旧 `Value` 会在下一次 `materialize` 里**复活**（静默错）。
void FnEmit::killBit(int b) {
    slot_[b] = Slot::Poison;
    slot_val_[b].clear();
    ++stats_->flags_kill;
}

// 统一三段式的第一段（`plan.md` §1.6(d)）：W 里**不**在 mask 里的位 = 死位 ⇒ kill。
// S3-a/b 里 mask == W（全量物化）⇒ 这一段恒为空；S3-c 收紧掩码后它才起作用。
void FnEmit::beginFlagWrite(std::uint8_t w, std::uint8_t mask) {
    for (int b = 0; b < 6; ++b)
        if ((w & (1u << b)) != 0 && (mask & (1u << b)) == 0) killBit(b);
}

void FnEmit::resetFlagsSlots() {
    for (int b = 0; b < 6; ++b) {
        slot_[b] = Slot::FromBase;
        slot_val_[b].clear();
    }
}

// ★ 唯一出口：把 mask 里有 lazy 值的位并进 base 字（**结构性 overlay**），其余位原样来自 base。
//   `mask == 0` ⇒ 零 IR；mask 里的位都没有 lazy 值（全 FromBase）⇒ 也零 IR
//   （那正是"这些位已经在 base 里"的等价说法 —— S3-a/b 的块尾物化因此不发任何指令）。
//   ⛔ 不 flush：真正落盘由既有的 `flushRegs()` 负责（`materialize` 只改缓存 + 记脏）。
void FnEmit::materialize(std::uint8_t mask, bool allow_poison) {
    if (mask == 0) return;
    ++stats_->flags_materialize_calls;
    const std::uint8_t v = static_cast<std::uint8_t>(mask & valueMask());
    for (int b = 0; b < 6; ++b) {
        if ((mask & (1u << b)) != 0 && slot_[b] == Slot::Poison && !allow_poison) {
            fail("要向 base 物化一个 Poison 位（块尾/读者处 flags 活性自相矛盾）");
            return;
        }
    }
    if (v == 0) return;  // 这些位已经都在 base 里 ⇒ 零 IR
    ++stats_->flags_materialize_stores;
    std::uint32_t clear = 0;
    for (int b = 0; b < 6; ++b)
        if ((v & (1u << b)) != 0) clear |= kBitWeight[b];
    std::string word = andv(loadEflags(), ~clear);  // 只清"真的有 lazy 值"的位
    for (int b = 0; b < 6; ++b)
        if ((v & (1u << b)) != 0)
            word = bin("or", "i32", word, select1(slot_val_[b], "i32", i32c(kBitWeight[b]), "0"));
    storeEflags(word);
    for (int b = 0; b < 6; ++b)
        if ((mask & (1u << b)) != 0) {
            slot_[b] = Slot::FromBase;  // 值已经并进 base
            slot_val_[b].clear();
        }
}

// §1.7 的按位生产者：**每一条只算 mask 里的位**（mask==0 ⇒ 一条语句都不发）。
// 记号照 plan：`rm = maskVal(result,size)`、`sg = signOfSize(size)`。
void FnEmit::deliverLogicBits(std::uint8_t mask, const std::string& result, unsigned size) {
    if (mask == 0) return;  // 死写 = 零语句（S3-c）
    const std::string r = maskVal(result, size);
    if (mask & (1u << kBitZf)) deliverBit(kBitZf, bin("icmp eq", "i32", r, "0"));
    if (mask & (1u << kBitSf))
        deliverBit(kBitSf, bin("icmp ne", "i32", andv(r, signOfSize(size)), "0"));
    if (mask & (1u << kBitPf)) deliverBit(kBitPf, parity(r));
    // 逻辑运算：CF/OF/AF 解释器都写 0（`exec.cpp:40` 的 setLogicFlags 最后一行也写 AF）⇒ **常量 false**。
    if (mask & (1u << kBitCf)) deliverBit(kBitCf, "false");
    if (mask & (1u << kBitOf)) deliverBit(kBitOf, "false");
    if (mask & (1u << kBitAf)) deliverBit(kBitAf, "false");
}

void FnEmit::deliverAddBits(std::uint8_t mask, const std::string& a, const std::string& b,
                            const std::string& result, unsigned size, bool with_carry) {
    if (mask == 0) return;  // 死写 = 零语句（S3-c）
    const std::uint32_t smask = maskOfSize(size);
    const std::uint32_t sign = signOfSize(size);
    // 操作数已经按宽度截断（见 readValue）⇒ maskVal 在 size==4 时是**零语句**（⛔ 不发 and -1）
    const std::string r = maskVal(result, size);
    const std::string av = maskVal(a, size);
    const std::string bv = maskVal(b, size);
    if (mask & (1u << kBitCf)) {
        if (!with_carry) {
            // CF = (a+b) 溢出宽度 ⇔ r < a（无符号回绕）
            deliverBit(kBitCf, bin("icmp ult", "i32", r, av));
        } else {
            // carry-in 只占 0.0003%（`adc`）：走 i64 的 full > mask 老路，与解释器逐位一致。
            const std::string a64 = tmp();
            add(a64 + " = zext i32 " + av + " to i64");
            const std::string b64 = tmp();
            add(b64 + " = zext i32 " + bv + " to i64");
            std::string full = bin("add", "i64", a64, b64);
            const std::string carry = select1(readBit(kBitCf), "i64", "1", "0");
            full = bin("add", "i64", full, carry);
            deliverBit(kBitCf, bin("icmp ugt", "i64", full, i64c(static_cast<std::uint64_t>(smask))));
        }
    }
    if (mask & (1u << kBitZf)) deliverBit(kBitZf, bin("icmp eq", "i32", r, "0"));
    if (mask & (1u << kBitSf))
        deliverBit(kBitSf, bin("icmp ne", "i32", andv(r, sign), "0"));
    if (mask & (1u << kBitPf)) deliverBit(kBitPf, parity(r));
    if (mask & (1u << kBitAf)) {
        const std::string ax = bin("xor", "i32", av, bv);
        deliverBit(kBitAf, bin("icmp ne", "i32", andv(bin("xor", "i32", ax, r), kAf), "0"));
    }
    if (mask & (1u << kBitOf)) {
        const std::string x1 = bin("xor", "i32", av, r);
        const std::string x2 = bin("xor", "i32", bv, r);
        deliverBit(kBitOf, bin("icmp ne", "i32", andv(bin("and", "i32", x1, x2), sign), "0"));
    }
}

// setSubFlags：CF = av < bv + borrow（无符号）；AF = (av^bv^r)&0x10；OF = (a^b)&(a^r) 的符号位。
void FnEmit::deliverSubBits(std::uint8_t mask, const std::string& a, const std::string& b,
                            const std::string& result, unsigned size, bool with_borrow) {
    if (mask == 0) return;  // 死写 = 零语句（S3-c）
    const std::uint32_t smask = maskOfSize(size);
    const std::uint32_t sign = signOfSize(size);
    // 操作数已经按宽度截断（见 readValue）⇒ maskVal 在 size==4 时是**零语句**（⛔ 不发 and -1）
    const std::string av = maskVal(a, size);
    const std::string bv = maskVal(b, size);
    const std::string r = maskVal(result, size);
    if (mask & (1u << kBitCf)) {
        if (!with_borrow) {
            deliverBit(kBitCf, bin("icmp ult", "i32", av, bv));
        } else {
            const std::string av64 = tmp();
            add(av64 + " = zext i32 " + av + " to i64");
            const std::string bv64 = tmp();
            add(bv64 + " = zext i32 " + bv + " to i64");
            const std::string borrow = select1(readBit(kBitCf), "i64", "1", "0");
            const std::string bp = bin("add", "i64", bv64, borrow);
            deliverBit(kBitCf, bin("icmp ult", "i64", av64, bp));
        }
    }
    if (mask & (1u << kBitZf)) deliverBit(kBitZf, bin("icmp eq", "i32", r, "0"));
    if (mask & (1u << kBitSf))
        deliverBit(kBitSf, bin("icmp ne", "i32", andv(r, sign), "0"));
    if (mask & (1u << kBitPf)) deliverBit(kBitPf, parity(r));
    if (mask & (1u << kBitAf)) {
        const std::string x = bin("xor", "i32", bin("xor", "i32", av, bv), r);
        deliverBit(kBitAf, bin("icmp ne", "i32", andv(x, kAf), "0"));
    }
    if (mask & (1u << kBitOf)) {
        const std::string x1 = bin("xor", "i32", av, bv);
        const std::string x2 = bin("xor", "i32", av, r);
        deliverBit(kBitOf, bin("icmp ne", "i32", andv(bin("and", "i32", x1, x2), sign), "0"));
    }
}

// 不融合时的读法：按 §1.3 只读**它需要的位**（⛔ 不再无条件读五位）。
std::string FnEmit::condValue(Cond cc) {
    switch (cc) {
        case Cond::O: return readBit(kBitOf);
        case Cond::NO: return not1(readBit(kBitOf));
        case Cond::B: return readBit(kBitCf);
        case Cond::AE: return not1(readBit(kBitCf));
        case Cond::E: return readBit(kBitZf);
        case Cond::NE: return not1(readBit(kBitZf));
        case Cond::BE: return or1(readBit(kBitCf), readBit(kBitZf));
        case Cond::A: return not1(or1(readBit(kBitCf), readBit(kBitZf)));
        case Cond::S: return readBit(kBitSf);
        case Cond::NS: return not1(readBit(kBitSf));
        case Cond::P: return readBit(kBitPf);
        case Cond::NP: return not1(readBit(kBitPf));
        case Cond::L: return bin1("xor", readBit(kBitSf), readBit(kBitOf));
        case Cond::GE: return not1(bin1("xor", readBit(kBitSf), readBit(kBitOf)));
        case Cond::LE: return or1(readBit(kBitZf), bin1("xor", readBit(kBitSf), readBit(kBitOf)));
        case Cond::G:
            return and1(not1(readBit(kBitZf)),
                        not1(bin1("xor", readBit(kBitSf), readBit(kBitOf))));
        default: return "false";
    }
}

// 按 size 的符号扩展：size==4 ⇒ 零语句（A/B 已经是 i32）；否则 shl+ashr（隐含按 size 掩码）。
std::string FnEmit::signExt(const std::string& v, unsigned size) {
    if (size >= 4) return v;
    const unsigned sh = 32u - bitsOfSize(size);
    const std::string l = bin("shl", "i32", v, i32c(sh));
    return bin("ashr", "i32", l, i32c(sh));
}

// §2.2 的 16 种条件 → 直接 IR。返回**空串** = 不可融合（`o/no` 配 `cmp`、以及 `p/np`）。
// ★ 整张表由 §1.3 的 `condBits` 驱动（每个条件只允许出现在这张表里一次）。
std::string FnEmit::directCond(Op op, Cond cc, const std::string& a, const std::string& b,
                               const std::string& r, unsigned size) {
    const bool is_test = (op == Op::Test);
    switch (cc) {
        // `o/no`：`cmp` 的 OF 不是一条 icmp ⇒ 不融合；`test` 的 OF 恒 0（逻辑运算）⇒ 常量。
        case Cond::O: return is_test ? std::string("false") : std::string();
        case Cond::NO: return is_test ? std::string("true") : std::string();
        // `b/ae`：`test` 的 CF 恒 0 ⇒ 常量（"test; jae 恒真"这类惯用法在这里变零语句）。
        case Cond::B: return is_test ? std::string("false") : bin("icmp ult", "i32", a, b);
        case Cond::AE: return is_test ? std::string("true") : bin("icmp uge", "i32", a, b);
        case Cond::E: return is_test ? bin("icmp eq", "i32", r, "0") : bin("icmp eq", "i32", a, b);
        case Cond::NE: return is_test ? bin("icmp ne", "i32", r, "0") : bin("icmp ne", "i32", a, b);
        case Cond::BE: return is_test ? bin("icmp eq", "i32", r, "0") : bin("icmp ule", "i32", a, b);
        case Cond::A: return is_test ? bin("icmp ne", "i32", r, "0") : bin("icmp ugt", "i32", a, b);
        case Cond::S: return bin("icmp slt", "i32", signExt(r, size), "0");
        case Cond::NS: return bin("icmp sge", "i32", signExt(r, size), "0");
        case Cond::P: return std::string();  // PF 不是一条 icmp ⇒ 退化
        case Cond::NP: return std::string();
        case Cond::L:
            return is_test ? bin("icmp slt", "i32", signExt(r, size), "0")
                           : bin("icmp slt", "i32", signExt(a, size), signExt(b, size));
        case Cond::GE:
            return is_test ? bin("icmp sge", "i32", signExt(r, size), "0")
                           : bin("icmp sge", "i32", signExt(a, size), signExt(b, size));
        case Cond::LE:
            return is_test ? bin("icmp sle", "i32", signExt(r, size), "0")
                           : bin("icmp sle", "i32", signExt(a, size), signExt(b, size));
        case Cond::G:
            return is_test ? bin("icmp sgt", "i32", signExt(r, size), "0")
                           : bin("icmp sgt", "i32", signExt(a, size), signExt(b, size));
        default: return std::string();
    }
}

// S3-b：能融合就发一条（最多三条）直接 IR；否则退化成逐位惰性读（语义不变）。
// ★ S3-c：判断"能不能融合"的唯一来源是后向扫描给出的 `fuse_from[cur_index_]`（plan §2.1）；
//   这里只做**前后两遍一致性校验**：`fuse_from` 说能融 ⇒ 需要的每一位的"最近写者"必须就是它、
//   且那条 cmp/test 的当刻操作数在账上。对不上 ⇒ 生成期硬错（⛔ 不许静默退化成读一个 Poison 位）。
//   反方向（后向说不能融、前向其实能）**不**报错：那只是少省几条语句，语义仍然正确 —— 记在
//   `flags_fuse_missed` 读数里（应恒 0；非 0 说明两份判据漂了）。
std::string FnEmit::condForReader(Cond cc, int kind) {
    const std::uint8_t need = condBits(cc);
    const int idx = cur_index_;
    const int fused_from =
        (fb_ != nullptr && idx >= 0 && static_cast<std::size_t>(idx) < fb_->fuse_from.size())
            ? fb_->fuse_from[static_cast<std::size_t>(idx)]
            : -1;
    if (fused_from >= 0) {
        bool match = static_cast<std::size_t>(fused_from) < cmp_recs_.size() &&
                     cmp_recs_[static_cast<std::size_t>(fused_from)].valid &&
                     cmp_recs_[static_cast<std::size_t>(fused_from)].index == fused_from;
        for (int b = 0; match && b < 6; ++b) {
            if ((need & (1u << b)) == 0) continue;
            if (bit_owner_[b] != fused_from) match = false;
        }
        if (!match) {
            fail("融合账前后两遍不一致（fuse_from 与最近写者 / cmp 记录对不上）");
            return "false";
        }
        const CmpRec& rec = cmp_recs_[static_cast<std::size_t>(fused_from)];
        const std::string c = directCond(rec.op, cc, rec.a, rec.b, rec.r, rec.size);
        if (c.empty()) {
            fail("融合账前后两遍不一致（被融合的生产者却给不出直接 IR）");
            return "false";
        }
        ++stats_->flags_fused;
        if (kind == 0) ++stats_->flags_fused_jcc;
        else if (kind == 1) ++stats_->flags_fused_setcc;
        else ++stats_->flags_fused_cmovcc;
        return c;
    }
    // ---- 退化：分桶（读数，不是判据）----
    if ((need & (1u << kBitPf)) != 0) {
        ++stats_->flags_fallback_pf;
    } else {
        int owner = -2;  // -2 = 还没见到任何需要的位
        bool cross = false, multi = false;
        for (int b = 0; b < 6; ++b) {
            if ((need & (1u << b)) == 0) continue;
            const int o = bit_owner_[b];
            if (o < 0) { cross = true; break; }
            if (owner == -2) owner = o;
            else if (owner != o) { multi = true; break; }
        }
        if (cross) ++stats_->flags_fallback_cross_block;
        else if (multi) ++stats_->flags_fallback_multi;
        else {
            const bool owner_is_cmp =
                owner >= 0 && static_cast<std::size_t>(owner) < cmp_recs_.size() &&
                cmp_recs_[static_cast<std::size_t>(owner)].valid &&
                cmp_recs_[static_cast<std::size_t>(owner)].index == owner;
            if (owner_is_cmp) {
                // 是 cmp/test 却没融：只在 o/no（cmp）与 p/np 上该发生（后者已在上面的桶里）。
                ++stats_->flags_fallback_not_direct;
                ++stats_->flags_fuse_missed;
            } else {
                ++stats_->flags_fallback_other_op;
            }
        }
    }
    return condValue(cc);
}

// §1.2 的 W 表（**唯一一份**在文件上半部分：`flagsWriteMaskOf`）。这里只转发。
// ★ 只用于 **inline** 的 op（现在就是全部；⛔ 没有再走宿主原语的形态）。
std::uint8_t FnEmit::flagsWriteMask(const Insn& in) const { return flagsWriteMaskOf(in); }

// ★ S3-c：这条写者该**真的算**哪些位。`mask ⊆ W`；`W \ mask` 的位是死位 ⇒ `beginFlagWrite`
//   把它们 `killBit`（⛔ 漏了它会留下旧 `Value`，下一次物化就把它复活 = 静默错）。
//   表格缺失（块没进活性表）⇒ 保守回退到 W（并且 `emitBlock` 已经硬错过 —— 不会走到这里）。
std::uint8_t FnEmit::wrMaskAt(int index) const {
    if (fb_ != nullptr && index >= 0 && static_cast<std::size_t>(index) < fb_->wr_mask.size())
        return fb_->wr_mask[static_cast<std::size_t>(index)];
    return kAllBits;
}

// ★ c2-lite：`lift_one` 宿主调用前要先把哪些位并进 base。表缺失（不该发生）⇒ 保守回退到 ALL，
//   让 `materialize` 的 Poison 自检把生成期不一致**响亮**打出来（⛔ 不静默少物化）。
std::uint8_t FnEmit::matMaskAt(int index) const {
    if (fb_ != nullptr && index >= 0 && static_cast<std::size_t>(index) < fb_->mat_mask.size())
        return fb_->mat_mask[static_cast<std::size_t>(index)];
    return kAllBits;
}


// S3-b / S3-c：发射后的账。`write_mask` = 这条指令**逻辑上的 W**（不按活性收窄）——
// 融合判据（`fuse_from`）与"最近写者"两遍必须用同一份判据；收窄只影响"算/算不算"。
// `cmp_recs_[index]` 记下 cmp/test **当刻**的 SSA 操作数（生产者的值），读者按 `fuse_from` 取用。
void FnEmit::recordFlagsWrites(const Insn& in, int index, std::uint8_t write_mask) {
    for (int b = 0; b < 6; ++b)
        if ((write_mask & (1u << b)) != 0) bit_owner_[b] = index;
    if (in.op == Op::Cmp || in.op == Op::Test) {
        CmpRec r;
        r.valid = true;
        r.index = index;
        r.op = in.op;
        r.a = cmp_ops_.a;
        r.b = cmp_ops_.b;
        r.r = cmp_ops_.r;
        r.size = cmp_ops_.size;
        if (index >= 0 && static_cast<std::size_t>(index) < cmp_recs_.size())
            cmp_recs_[static_cast<std::size_t>(index)] = std::move(r);
    }
}


// ---------------------------------------------------------------------------------------
// 控制流
// ---------------------------------------------------------------------------------------
// ★ D1（2026-11-24）：**同分量的块**也是一条可以直连的边。
//   为什么这不是"另一个语义"：目标块就在**同一个 `define` 里**（同一个 `switch` 的 case），
//   `ret i32 <EA>` 之后 trampoline 做的全部事情就是"查表 → 用同一个 `%st`/`%mem`/`%cpu` 和
//   同一个 `ea` 调回**这个函数** → `switch` 到 `%bb_<EA>`"⇒ 直连与派发回来的 guest 可见状态
//   逐位相同（寄存器 / flags / 内存都在 `%st`/`%mem` 里，块首由 `invalidateRegs()` 重新装载）。
//   ⛔ 三类必须继续派发：见类内声明的注释（钩子 / intrinsic 根 / dropped）。
//   ★ `--no-s7`（`structure_.enabled == false`）⇒ **整条 D1 关掉**：那个开关的语义是
//     "回到 D55 之前的形状（每个块边界都回 trampoline）"，而 D1 恰好改的是"哪些边回 trampoline"。
//     用法见 `lift_gen.cpp` 的 `Options::s7`：ops / x87 / intrinsics 那几条**逐块**差分夹具
//     （`ops_diff.cpp` 的 `if (++dispatches > 1) break;`）就是按"一次宿主调用 = 一个块"写的
//     ⇒ 不关掉 D1 它们会把一个 guest 循环整段跑在一次调用里（夹具的预算失效，不是语义差）。
bool FnEmit::localBlockEdge(std::uint32_t ea) const {
    if (!structure_.enabled) return false;
    if (comp_.blocks.count(ea) == 0) return false;
    if (mustDispatchAt(ea)) return false;
    if (dropped_.count(ea) != 0) return false;
    if (structure_.intrinsic_roots.count(ea) != 0) return false;
    return true;
}

// ★ B：D 体跳表 devirt 的唯一判据（发射器与 SSA 图共用）。
//   `jmptab_devirt` 的值 = S1 表里**已并回本 owner 分量**的 local case（非 local 的表项本来就不在表里，
//   它们由 `switch` 的 default 边走动态 HANDOFF）。这里再核一遍"这些 case 真的能直连"：
//   在 `comp_.blocks` 里 + `localBlockEdge`（钩子 / intrinsic / dropped / 桩页 / `--no-s7` 全挡）。
//   ⛔ 把非 local case 放进来 = switch 指向不存在的 `%bb_<EA>`；把钩子/intrinsic 直连 = 静默绕过派发。
const std::vector<std::uint32_t>* FnEmit::protoDevirtCases(std::uint32_t site) const {
    const auto jt = structure_.jmptab_devirt.find(site);
    if (jt == structure_.jmptab_devirt.end() || jt->second.empty()) return nullptr;
    for (const std::uint32_t item : jt->second)
        if (comp_.blocks.count(item) == 0 || !localBlockEdge(item)) return nullptr;
    return &jt->second;
}

// ★ D2（2026-11-24）：跨分量 `jcc` 的臂 ⇒ 与静态 `jmp` **同一个**尾巴调用形态。
//   判据逐条对应 `emitTerminator` 的 `Op::Jmp` 分支（那里是唯一一份既有约定）：
//     单元内 ⇒ 不在这里（走 `br`）；钩子 ⇒ 派发；单元根不是入口 ⇒ 派发；
//     跨函数 + 目标可结构化 ⇒ 尾巴调用；其余 ⇒ `ret i32`。
//   ⇒ 参数顺序 / 返回值语义**一个字都不新发明**：`emitTailCallTo(owner, target)`。
//   ★ 与 D1 同一个开关：`--no-s7` ⇒ 关（理由同上：那条开关 = 旧派发形状）。
bool FnEmit::tailCallEdge(std::uint32_t ea) const {
    if (!structure_.enabled) return false;
    if (dabi_closure_) return false;  // 闭包 body 的跨分量转移走 HANDOFF，不用 `tail call i32`
    if (comp_.blocks.count(ea) != 0) return false;               // 单元内 ⇒ `br`（D1）
    if (mustDispatchAt(ea)) return false;                        // 钩子 ⇒ 必须过一次派发
    if (dropped_.count(ea) != 0) return false;                   // 没有块 ⇒ 只能派发
    if (structure_.intrinsic_roots.count(ea) != 0) return false;  // intrinsic 根 ⇒ 必须派发
    if (entries_.count(ea) == 0) return false;                   // 不是入口 EA ⇒ 表里没有它
    if (inShimPage(ea)) return false;                            // shim 桩 ⇒ 不是 guest 单元
    if (!selfStructured()) return false;                         // 与静态 `jmp` 同一判据
    const std::uint32_t owner = ownerOf(ea);
    return owner != 0 && structuredRoot(owner);
}

std::string FnEmit::labelFor(std::uint32_t ea) {
    // ★ D1：同分量的块 ⇒ `%bb_<EA>` 直连（钩子 / intrinsic 根 / dropped 除外，理由见上）。
    if (localBlockEdge(ea)) return "%bb_" + hexEa(ea);
    // 入口 EA / 被丢弃的派生 leader（没有块）/ **宿主语义钩子 EA** ⇒ 统一的 `bb_exit_<EA>` 出口块
    //   （`ret i32 <EA>`）。最后那一类见 `aot/aot_hook_ea.h`：S7 之后控制流不再逐函数回派发器，
    //   钩子 EA 若不强制过一次派发就再也见不到 trampoline ⇒ 钩子静默失效。
    if (entries_.count(ea) != 0 || dropped_.count(ea) != 0 || mustDispatchAt(ea)) {
        exit_ea_.insert(ea);
        return "%bb_exit_" + hexEa(ea);
    }
    return "%bb_" + hexEa(ea);
}

// ★ P2b-3 / M1：`labelFor` 的 exit 判据（唯一一份）。闭包 mode 的就地出口块只认这三类；
//   其它非本地目标 = 生成器不一致 ⇒ 点名 fail（⛔ 不发一个没有块的定义）。
bool FnEmit::protoExitTarget(std::uint32_t ea) const {
    if (localBlockEdge(ea)) return false;
    return entries_.count(ea) != 0 || dropped_.count(ea) != 0 || mustDispatchAt(ea);
}

// ★ P2b-4：`protoCallBridgeTarget`（P2b-3 的 D↔old 桥判据）已删 —— 闭包 body 的**所有**非 D→D
//   调用点都由"壳 / HANDOFF / D→D"三条形状之一承接，不再按"直接静态 guest call / 其它"分两条
//   发射路径。★ S5a 起旧路（`mode 0` 派发 + 五分类）已整条删除 ⇒ 不属于这三条的站点在
//   `emitProtoCall` 末尾响亮 fail。⛔ 不要把旧路加回来。

std::string FnEmit::switchLabelFor(std::uint32_t ea) const {    if (ea == comp_.root && structure_.intrinsic_roots.count(ea) != 0) {
        return "%lintr_entry_" + hexEa(ea);
    }
    return "%bb_" + hexEa(ea);
}

// ★ 构建期库内建（v1：`_memcpy`）的入口块。**只从派发边界的根进**，两种形状共用同一张表 /
//   同一个根入口块标签 `lintr_entry_<root>`（⛔ 不是新的非 root host entry）：
//     · U 旧体：`switch` 的根 case 进（见 `switchLabelFor`）；
//     · D 形（C2-7，closure-only）：`entry_pdabi` 的根分支进（见 `finalizeProtoV1` / `dabiIntrinsicRoot`）。
//   一次 fresh `_memcpy` 调用在 guest 栈上一定是 `[esp]=返回地址 / [esp+4]=dst / [esp+8]=src /
//   [esp+12]=n`（cdecl；反汇编已核）。**没有闸门 / 回退**：入口直接发 `llvm.memmove`（用户裁决
//   2026-12-09），单元内部的 `br` 仍去原入口块 `bb_<root>`。
//
// ★ U 形快路径自己写 `%st` 的 EAX / ESP（不调 `storeReg`）：这是单元根入口，寄存器缓存是空的；
//   直接 store 与 `flushRegs()` 的产物同形，而且 `ret` 之前不需要再 flush 别的槽。
//   D 形不是 guest 块（不进 `emitBlock`）⇒ 先建立**自己的块状态**（`invalidateRegs` 清
//   reg_cache_/st_gep_，复位 written_this_block_/trapped_/seeded_），再用 `storeReg` 更新
//   EAX/ESP 并走 `dabiCommitAndReturn(resume)`（⛔ 不 `ret i32` 进 `%g_out` 函数）。
//
// ★ `resume` 必须在 `memmove` **之后**才读 `mem32[esp]`：`_memcpy` 允许 `dst` 指向返回地址所在槽
//   （原函数体也会先写再 `ret`）⇒ 先读会静默改变"返回到被写坏的地址"这个 guest 可见结果。
void FnEmit::emitIntrinsicMemcpyEntry(std::uint32_t root) {
    const auto it = structure_.intrinsic_roots.find(root);
    if (it == structure_.intrinsic_roots.end()) return;
    if (it->second != "memcpy") {
        // 表解析已经拒绝未知内建名 ⇒ 这里只防"解析通过了、发射器不认识"的静默失效。
        fail("intrinsic `" + it->second + "` @ " + hexEa(root) + " is not implemented by this emitter");
        return;
    }
    if (dabi_) {
        // ★ C2-7：D intrinsic 块不是 `emitBlock` 的 guest 块（不走块入口复位）⇒ 在这里建立**自己的**
        //   块状态：`invalidateRegs()` 清 reg_cache_/st_gep_，并复位 written_this_block_/trapped_/
        //   seeded_（⛔ 不复用上一 guest 块的缓存 / 计数；块内 `storeReg` 的 live-out 判据仍按本块）。
        trapped_ = false;
        seeded_ = 0;
        written_this_block_ = 0;
        invalidateRegs();
        fb_ = nullptr;
        cur_index_ = -1;
    }
    put("lintr_entry_" + hexEa(root) + ":\n");
    const std::string esp = loadReg(4);  // `%st + 16`（E2 的寄存器缓存：块内一次 GEP + 一次 load）
    const std::string dst_ea = bin("add", "i32", esp, "4");
    const std::string src_ea = bin("add", "i32", esp, "8");
    const std::string n_ea = bin("add", "i32", esp, "12");
    const std::string dst = loadAt(dst_ea);
    const std::string src = loadAt(src_ea);
    const std::string n = loadAt(n_ea);
    // ★ 用户裁决（2026-12-09）：不再走 gate/do + 回退；直接把 guest `_memcpy` 的
    //   (dst, src, n) 变成宿主 `llvm.memmove`。无 fail 路径：未提交页 / 越界 / 重叠之外的
    //   异常都不再建模（出现了就让宿主 crash）；重叠语义仍用 memmove（guest `_memcpy` 本身
    //   是 memmove 等价）。
    //   ★ 先 zext 到 i64 再 GEP：guest 地址是 32 位无符号，i32 GEP 会被符号扩展。
    const std::string dst64 = tmp();
    const std::string src64 = tmp();
    const std::string dstp = tmp();
    const std::string srcp = tmp();
    add(dst64 + " = zext i32 " + dst + " to i64");
    add(src64 + " = zext i32 " + src + " to i64");
    add(dstp + " = getelementptr i8, ptr %mem, i64 " + dst64);
    add(srcp + " = getelementptr i8, ptr %mem, i64 " + src64);
    add("call void @llvm.memmove.p0.p0.i32(ptr " + dstp + ", ptr " + srcp + ", i32 " + n +
        ", i1 false)");
    if (dabi_) {
        // ★ C2-7：D 形（closure）用 `storeReg` 更新 EAX=dst / ESP=esp+4，再走
        //   `dabiCommitAndReturn(resume)`（⛔ 不 `ret i32 resume` —— 那是 U ABI，D 体返回 `%g_out`）。
        //   `resume` 仍在 memmove **之后**读 `[esp]`（dst 覆盖返回地址槽的契约与 U 形一致）。
        storeReg(0, dst);
        const std::string resume = loadAt(esp);
        const std::string esp2 = bin("add", "i32", esp, "4");
        storeReg(4, esp2);
        dabiCommitAndReturn(resume);
    } else {
        // EAX = dst（cdecl 返回值）；ESP += 4（只弹返回地址）；EBX/ESI/EDI/EBP 未动（没执行 prologue）。
        add("store i32 " + dst + ", ptr " + stGep(0) + ", align 4");
        ++st_store_lines_;
        const std::string resume = loadAt(esp);
        const std::string esp2 = bin("add", "i32", esp, "4");
        add("store i32 " + esp2 + ", ptr " + stGep(4) + ", align 4");
        ++st_store_lines_;
        add("ret i32 " + resume);
    }
    // ★ C2-7：D 形也要置位（`declare void @llvm.memmove...` 只靠这个标志；不能让 U 路径成为唯一来源）。
    stats_->used_intrinsic_memcpy = true;
    ++stats_->intrinsic_memcpy_sites;
}

void FnEmit::emitEdge(std::uint32_t ea) {
    // ★ 块出口（E2 / S2）：`ret`/`br` 之后 `%st` 就是下一个执行者的输入 ⇒ 先写回缓存。
    // ★ `--gpr-live-flush`：内部边只写 `live_in(目标)` 里的槽；其它出口仍全量（mask = 0xFF）。
    recordExitMaskIfStats();
    flushBlockExit({ea}, gprFlushMaskForEdge(ea));
    // ★ P2b-2：闭包 body 的跨分量转移 = HANDOFF（旧的 `ret i32 <EA>` 语义，宿主派发）。
    //   本帧 9 槽 + eip 已提交；**不**在这里展开另一套调用约定。
    if (dabi_closure_ && !localBlockEdge(ea)) {
        // ★ S2：D root 目标 ⇒ 同帧真转移（环闸口集合内仍 HANDOFF/CycleKeep）；其余保持 HANDOFF。
        if (tryProtoTailTransfer(ea, /*jcc_bucket=*/false)) return;
        emitProtoHandoff(ea, mustDispatchAt(ea) ? HandoffKind::Hook : HandoffKind::Other);
        return;
    }
    // ★ D1：同分量的块 ⇒ 直连（派发回来只会 `switch` 到**同一个** `%bb_<EA>`）。
    if (!localBlockEdge(ea) &&
        (entries_.count(ea) != 0 || dropped_.count(ea) != 0 || mustDispatchAt(ea))) {
        // ★ P3.5（2026-12-13）：**D 体的非局部边一律 HANDOFF**。
        //   `ret i32 <EA>` 与 `tail call i32 @lift_cc_*` 都是**老（U-ABI）形状**：它们用 `i32` 返回、
        //   并且实参是 `%cpu` —— D 体里 `%cpu` 根本不存在、返回类型是 `%g_<F>_out`。
        //   手挑的 8 根从没走过这条（它们的跨分量出口都走 jcc 的 `bb_exit_*` 臂）⇒ 全闭包 rollout
        //   第一次撞上：`0x401C50` 的块以一条非局部 `jmp` 收尾，产物里出现
        //   `tail call i32 @lift_cc_401AC0(ptr %cpu, …); ret i32 %t3`（clang 直接拒）。
        if (dabi_) {
            emitProtoHandoff(ea, mustDispatchAt(ea) ? HandoffKind::Hook : HandoffKind::Other);
            return;
        }
        // 目标是入口 EA ⇒ 交回 trampoline（状态已经在 %st 里）。
        // 目标是被丢弃的派生 leader ⇒ 同样交回 trampoline（它没有块；解释器会自己解那段字节）。
        // 目标是宿主钩子 EA ⇒ 必须经过一次派发（trampoline 在那里跑钩子）。
        // ★ `--edge-tail`（CMake `LIFT_AOT_EDGE_TAIL`，缺省 OFF）：这是**控制转移** —— 本函数
        //   之后没有工作，trampoline 对 `ea` 的全部动作就是 `lookup(ea) → lift_cc_<owner>` +
        //   `fn(cpu, mem, ea)`（见 `aot_run.cpp` 的派发环）⇒ 目标 owner 已知且可结构化时，直接
        //   `tail call` 到**同一个函数**，它的 `ret i32 %r` 原样回到我们的 caller。
        //   判据**与 `tailCallEdge` 同一套**（⛔ 不猜：任一不满足就保持 `ret i32 ea`，只落一个桶）。
        //   ⛔ 只改这一支：`br` / `emitCallReturnCheck` / `emitRet` / jmp / jcc 一个字都不动。
        std::uint32_t owner = 0;
        bool tail = false;
        if (structure_.edge_tail) {
            owner = ownerOf(ea);
            if (mustDispatchAt(ea)) {
                ++stats_->edge_tail_skipped_hook;
            } else if (dropped_.count(ea) != 0) {
                ++stats_->edge_tail_skipped_dropped;
            } else if (structure_.intrinsic_roots.count(ea) != 0) {
                ++stats_->edge_tail_skipped_intrinsic;
            } else if (entries_.count(ea) == 0 || owner == 0) {
                // 不是入口 EA ⇒ 派发表里没有它（trampoline 会响亮停）⇒ 那条路不可能被这次替换。
                ++stats_->edge_tail_skipped_noowner;
            } else if (inShimPage(ea)) {
                // shim 桩 EA 不是 guest 单元（它由 trampoline / shim 分派处理）⇒ 必须派发。
                ++stats_->edge_tail_skipped_shim;
            } else if (!selfStructured()) {
                // 本单元自己不可结构化 ⇒ 它的 `ret` 不按宿主返回约定收口，跨函数尾调用不成立。
                ++stats_->edge_tail_skipped_caller;
            } else if (!structuredRoot(owner)) {
                // owner 单元不可结构化 ⇒ 不能按 `lift_cc_<owner>` 的宿主调用约定直接进它。
                ++stats_->edge_tail_skipped_owner;
            } else {
                tail = true;
                ++stats_->edge_tail_sites;
            }
        }
        if (tail) {
            emitTailCallTo(owner, ea);
        } else {
            add("ret i32 " + i32c(ea));
        }
        return;
    }
    // ★ B1：phi 的 incoming 用**实际** IR 源 label（可能就是当前内联续接 label）。
    noteGuestEdge(ea);
    add("br label %bb_" + hexEa(ea));
}

std::uint32_t FnEmit::ownerOf(std::uint32_t ea) const {
    const auto it = owner_.find(ea);
    return it == owner_.end() ? 0u : it->second;
}

// 宿主 `call` / `lift_dyn` 之后的 continuation（D53 的唯一判据，见类内声明的长注释）。
void FnEmit::emitCallReturnCheck(const std::string& r, std::uint32_t resume) {
    // 被调方在退出前把 GPR / EFLAGS 写回了 `%st`（`ret` 出口是 flags 的 escape 块 ⇒ ALL 位物化）
    // ⇒ 本块的寄存器缓存整份作废；flags 槽回到 FromBase（下一块按自己的 need_in 取）。
    invalidateRegs();
    for (int b = 0; b < 6; ++b) {
        slot_[b] = Slot::FromBase;
        slot_val_[b].clear();
    }
    const std::string ok = tmp();
    add(ok + " = icmp eq i32 " + r + ", " + i32c(resume));
    const std::string id = std::to_string(label_id_++);
    add("br i1 " + ok + ", label %s7_ok_" + id + ", label %s7_esc_" + id);
    put("s7_esc_" + id + ":\n");
    add("ret i32 " + r);  // 目标把控制权交给了别处（`lift_dyn` 尾调用 / 派发出口 / 停机）⇒ 上抛
    put("s7_ok_" + id + ":\n");
    if (comp_.blocks.count(resume) != 0 && !mustDispatchAt(resume)) {
        // resume 块就在**本单元**里 ⇒ 直接进块（今天的 trampoline 会派发到同一个块）。
        add("br label %bb_" + hexEa(resume));
    } else {
        // resume EA 在别的单元 / 或被丢弃 / 是钩子点 ⇒ 交回派发器（一次派发；语义与今天相同）。
        // ★ `--resume-tail`（CMake `LIFT_AOT_RESUME_TAIL`，缺省 OFF）：owner 在生成期已知、且
        //   resume 是那张派发表里的**入口 EA** 时，trampoline 对它的全部动作就是
        //   `lookup(resume) → lift_cc_<owner>` + `fn(cpu, mem, resume)`（见 `aot_run.cpp` 的派发环）
        //   ⇒ 可以直接 `tail call` 到**同一个函数**，回来时 `ret i32 %r` 原样上抛。
        //   判据保守到"trampoline 那一步只可能是这一次查表 + 这一次调用"：任一不满足 ⇒ 保持
        //   `ret i32 resume`，并只落进**一个** skip 桶（读数；⛔ 不猜）。
        //   ⛔ 只在 else 分支改；上面 `br` 分支一个字都不动（那是同分量直连，与查表无关）。
        std::uint32_t owner = 0;
        bool tail = false;
        if (structure_.resume_tail) {
            owner = ownerOf(resume);
            if (mustDispatchAt(resume)) {
                ++stats_->resume_tail_skipped_hook;
            } else if (dropped_.count(resume) != 0) {
                ++stats_->resume_tail_skipped_dropped;
            } else if (structure_.intrinsic_roots.count(resume) != 0) {
                ++stats_->resume_tail_skipped_intrinsic;
            } else if (entries_.count(resume) == 0 || owner == 0) {
                // 不是入口 EA ⇒ 派发表里没有它（trampoline 会响亮停）⇒ 那条路不可能被这次替换。
                ++stats_->resume_tail_skipped_noowner;
            } else if (inShimPage(resume)) {
                // shim 桩 EA 不是 guest 单元（它由 trampoline / shim 分派处理）⇒ 必须派发。
                ++stats_->resume_tail_skipped_shim;
            } else if (!selfStructured()) {
                // 本单元自己不可结构化 ⇒ 它的 `ret` 不按宿主返回约定收口，跨函数尾调用不成立。
                ++stats_->resume_tail_skipped_caller;
            } else if (!structuredRoot(owner)) {
                // owner 单元不可结构化 ⇒ 不能按 `lift_cc_<owner>` 的宿主调用约定直接进它。
                // ★ 本桶就是"RAS / 结构化 host call 的剩余空间"的直接读数。
                ++stats_->resume_tail_skipped_owner;
            } else {
                tail = true;
                ++stats_->resume_tail_sites;
            }
        }
        if (tail) {
            emitTailCallTo(owner, resume);
        } else {
            add("ret i32 " + i32c(resume));
        }
    }
}

void FnEmit::emitTailCallTo(std::uint32_t owner_root, std::uint32_t target) {
    // ★ P3.5（2026-12-13）：**D 体里不存在 old-ABI 尾调用这个形状** —— 它是
    //   `%r = tail call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 <EA>); ret i32 %r`，
    //   而 D 体的返回类型是 `%g_<F>_out`、**签名没有 `%cpu` 形参**（局部 `%cpu` 只在
    //   实际引用它的 body 里由入口按需 prelude 派生）。
    //   ⇒ 非局部出口在 D 体里一律走 `emitProtoHandoff`（status = HANDOFF/BAIL + live-out payload）。
    //   为什么在这一处收口而不是每个调用者各改一遍：`emitTailCallTo` 是**唯一**的老形状尾调用
    //   发射点（`emitEdge` 的非局部边 / `emitCallReturnCheck` 的 resume 尾），漏一处就是非法 IR。
    if (dabi_) {
        emitProtoHandoff(target);
        return;
    }
    // ★ `tail` 关键字是**要求**而不是提示：`ret i32 %r` 紧跟其后 ⇒ LLVM 必须把它落成 jmp
    //   （否则宿主栈会随跨函数 `jmp` 增长）。真正的保证由构建期 objdump 守卫复核。
    const std::string callee = uCallCallee(owner_root, target);
    if (failed_) return;
    const std::string r = tmp();
    add(r + " = tail call i32 @" + callee +
        "(ptr %cpu, ptr %mem, i32 " + i32c(target) + ")");
    add("ret i32 " + r);
    ++stats_->s7_tail_calls;
}

void FnEmit::emitProtoHandoff(std::uint32_t target, HandoffKind kind) {
    emitProtoHandoffImpl(i32c(target), kind);
}

void FnEmit::emitProtoHandoff(const std::string& target_ssa, HandoffKind kind) {
    emitProtoHandoffImpl(target_ssa, kind);
}

void FnEmit::emitProtoHandoffImpl(const std::string& target_operand, HandoffKind kind) {
    // ★ P2b-5：HANDOFF 结束一个块；**同一块可能有多条 cross-component 出口**（各发一个出口块）⇒
    //   ⛔ 不能复用上一个块里的 `%st` GEP（那样第二个块会引用不支配它的 SSA 值，clang 实测：
    //   `Instruction does not dominate all uses!`）。清掉 GEP 缓存 ⇒ 每个出口块重新发 GEP
    //   （值缓存 `reg_cache_` 不动：那是本块的入口值 / 已算出的 SSA）。
    for (auto& g : st_gep_) g.clear();
    // ★ 2026-12-14（S1）：来源分类只在这里计一次（唯一 funnel）——
    //   生成期站点数按 kind 分桶；运行期 helper 只在 LIFT_PROTO_DABI_STATS 打开时写原子计数
    //   （⛔ 默认档只多一次普通 call，与 @lift_proto_d2d 同一先例；⛔ 无周期性输出）。
    ++stats_->proto_dabi_handoff_sites[static_cast<int>(kind)];
    add("call void @lift_proto_handoff(ptr %host, i32 " +
        std::to_string(static_cast<std::uint32_t>(kind)) + ")");
    for (int s = 0; s < 9; ++s) {
        add("store i32 " + loadReg(s) + ", ptr " + stGep(s) + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    add("store i32 " + target_operand + ", ptr " + protoGep("%st", 36) + ", align 4");
    auto emitOut = [&](std::uint32_t status, const std::string& detail, bool from_canonical) {
        const std::string h0 = tmp();
        add(h0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " +
            std::to_string(status) + ", 0");
        const std::string h1 = tmp();
        add(h1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + h0 + ", i32 " + detail + ", 1");
        std::string out = h1;
        for (int s = 0; s < 9; ++s) {
            std::string v;
            if (from_canonical) {
                v = tmp();
                add(v + " = load i32, ptr " + stGep(s) + ", align 4");
            } else {
                v = loadReg(s);
            }
            const std::string n = tmp();
            add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + v + ", " +
                std::to_string(2 + s));
            out = n;
        }
        add("ret %g_" + hexEa(comp_.root) + "_out " + out);
    };
    // ★ AOT v13 §13.3.5 / §13.4：跨分量 `jmp` / `jcc` / `call` resume 在分量外 / 动态目标 ——
    //   三者**同一条**出口：9 槽 + eip(target) 已提交 canonical，返回 HANDOFF
    //   `{0x40000000, target}`，本帧到此为止；宿主派发循环从 target 继续。
    //   ⛔ 不再有"在同一个宿主调用里迭代到本帧 `%ret_ea`"的收口（S5b 删除）：那条循环把帧边界
    //   交给发射器，而 status 0 只能由真 `ret` 产生（§13.4 / 返回点 b）。
    //   ⛔ 也不在这里判回调活动：HANDOFF 一律交回宿主，回调帧与普通帧没有分叉。
    emitOut(1073741824u, target_operand, false);
    // ★ 本函数刚刚用 `stGep` 发过 `%st` GEP（只在本块内支配）。调用方可能在**兄弟块**里
    //   继续发 IR（例：`pd_d2d_esc_*` / `pd_sh_esc_*` 是同一个 `br i1` 的另一臂）⇒ 清掉缓存，让那个块发
    //   自己的 GEP。⛔ 不清就是 `Instruction does not dominate all uses!`（实测 26 根构建红）。
    for (auto& g : st_gep_) g.clear();
}

ProtoTailKind FnEmit::protoTailTargetKind(std::uint32_t ea) const {
    return protoTailKindOf(ea, ir_target_, structure_, gpr_entries_, dropped_, owner_);
}

bool FnEmit::protoTailIsCycleSite(std::uint32_t target) const {
    return ir_target_.proto_tail_cycle_sites.count(protoTailSiteKey(cur_block_ea_, target)) != 0;
}

// 站点是否**真的**发真转移（资格 + 环闸口）。S2 只有 D-root 目标可转；非 root 在 S3 接上。
bool FnEmit::protoTailConvertible(std::uint32_t target) const {
    const ProtoTailKind k = protoTailTargetKind(target);
    if (k == ProtoTailKind::None) return false;
    if (k == ProtoTailKind::DRoot) return !protoTailIsCycleSite(target);
    return true;  // ★ S3：非 root / U entry 走 @lift_call_guest
}

bool FnEmit::tryProtoTailTransfer(std::uint32_t target, bool jcc_bucket) {
    const ProtoTailKind k = protoTailTargetKind(target);
    if (k == ProtoTailKind::None) return false;
    if (k == ProtoTailKind::DRoot) {
        if (protoTailIsCycleSite(target)) {
            // ★ 环闸口（S2）：静态转移图上在非平凡 SCC / 自环内的 D-root 边**保留 HANDOFF**。
            //   源分类 = CycleKeep（与普通 HANDOFF 可区分）；站点计数 = `skipped_cycle`。
            ++stats_->proto_tail_skipped_cycle_sites;
            ++(jcc_bucket ? stats_->proto_tail_skipped_cycle_jcc
                          : stats_->proto_tail_skipped_cycle_inline);
            emitProtoHandoff(target, HandoffKind::CycleKeep);
            return true;
        }
        emitProtoTailTransferDroot(target);
        ++stats_->proto_tail_droot_sites;
        ++(jcc_bucket ? stats_->proto_tail_droot_jcc : stats_->proto_tail_droot_inline);
        return true;
    }
    if (k == ProtoTailKind::URef) {
        // ★ S3：非 root / U entry ⇒ 复用 `@lift_call_guest`（不查派发表；helper 返回 {0, HANDOFF}）。
        emitProtoTailTransferUref(target);
        ++stats_->proto_tail_uref_sites;
        ++(jcc_bucket ? stats_->proto_tail_uref_jcc : stats_->proto_tail_uref_inline);
        return true;
    }
    return false;
}

void FnEmit::emitProtoTailTransferDroot(std::uint32_t target) {
    // ★ S2：目标 = D root ⇒ 同帧真调用（尾转语义：caller 这一帧结束）。
    //   ⛔ 不是 D→D（不压返回地址、不继续本地块）；⛔ 不是 musttail（per-root 名义类型不可达）。
    if (!dabi_closure_) {
        fail("proto-dabi tail: D-root tail transfer is only valid in closure mode");
        return;
    }
    if (ir_target_.proto_dabi_eas.count(target) == 0) {
        fail("proto-dabi tail: target 0x" + hexEa(target) + " is not a specialized D root");
        return;
    }
    if (ownerOf(target) != target) {
        fail("proto-dabi tail: D root 0x" + hexEa(target) + " is not its own component owner");
        return;
    }
    if (protoTailIsCycleSite(target)) {
        fail("proto-dabi tail: target 0x" + hexEa(target) +
             " is inside a cyclic SCC (must stay HANDOFF)");
        return;
    }
    // 兄弟出口块不能复用 `%st` GEP（与 `emitProtoHandoffImpl` 同一理由）。
    for (auto& g : st_gep_) g.clear();
    // ① 当前 SSA 9 槽 → `%g_<target>_in`（D 体不从 canonical load；与 D→D 同一前提）。
    std::string in = "zeroinitializer";
    for (int s = 0; s < 9; ++s) {
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(target) + "_in " + in + ", i32 " + loadReg(s) + ", " +
            std::to_string(s));
        in = n;
    }
    // ② 同帧真调用：`%ret_ea` 原样透传（jmp 不压栈；⛔ 不重读 [esp]）。
    const std::string r = tmp();
    add(r + " = call %g_" + hexEa(target) + "_out @g_" + hexEa(target) +
        "_s(ptr %host, ptr %mem, i32 %ret_ea, %g_" + hexEa(target) + "_in " + in + ")");
    // ③ callee 的 out（status / detail / 9 槽）逐字段重装成 caller 的 `%g_<root>_out` 后 `ret`
    //    （尾转语义：caller 这一帧结束；⛔ 不把 status 0 当回本地块的 D→D 语义）。
    const std::string st = tmp();
    add(st + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", 0");
    const std::string dt = tmp();
    add(dt + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", 1");
    std::vector<std::string> payload;
    for (int s = 0; s < 9; ++s) {
        const std::string v = tmp();
        add(v + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", " + std::to_string(2 + s));
        payload.push_back(v);
    }
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st + ", 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + dt + ", 1");
    std::string out = o1;
    for (int s = 0; s < 9; ++s) {
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + payload[s] +
            ", " + std::to_string(2 + s));
        out = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + out);
    for (auto& g : st_gep_) g.clear();
}

void FnEmit::emitProtoTailTransferUref(std::uint32_t target) {
    // ★ S3：目标 = 非 root / U entry ⇒ 与 `emitProtoCallGuest` 同一 helper 的**真调用**，但这里是
    //   **尾转**：caller 这一帧结束，不压 guest 返回地址、不续接本地块（jmp/jcc 不压栈）。
    if (!dabi_closure_) {
        fail("proto-dabi tail: U-ref tail transfer is only valid in closure mode");
        return;
    }
    const auto it = owner_.find(target);
    if (it == owner_.end() || it->second == 0) {
        fail("proto-dabi tail: target 0x" + hexEa(target) + " has no component owner");
        return;
    }
    const std::uint32_t owner = it->second;
    if (ir_target_.proto_dabi_eas.count(target) != 0) {
        fail("proto-dabi tail: target 0x" + hexEa(target) +
             " is a specialized D root (must take the D-root path)");
        return;
    }
    for (auto& g : st_gep_) g.clear();
    // ① helper 入向只拷 36 B canonical ⇒ 先把整份 9 槽物化（与 `emitProtoCallGuest` 同一纪律）。
    syncBeforeHostCall();
    // ② 真调用：`fn` = 生成期解析出的 `@lift_cc_<owner>`；⛔ 不查派发表；`%ret_ea` 原样透传。
    const std::string r = tmp();
    add(r + " = call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @" + genFunctionName(owner) +
        ", i32 " + i32c(target) + ", i32 %ret_ea)");
    const std::string st = tmp();
    add(st + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutStatus));
    const std::string nx = tmp();
    add(nx + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutNext));
    std::vector<std::string> payload;
    for (int s = 0; s < kShimOutSlots; ++s) {
        const std::string v = tmp();
        add(v + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutSlotBase + s));
        payload.push_back(v);
    }
    // ③ ★ U 体的 `ret` 不更新 cpu.eip；helper 出向把 cpu 的 40 B 拷回 canonical（含陈旧 eip）。
    //   caller 若 status 0 返回，wrapper 的 `pd_ok` 读 canonical.eip ⇒ **必须**写 `%nx`。
    //   它同时覆盖 status 0（`%nx == %ret_ea`）与 HANDOFF（`%nx` = next，等价于旧 HANDOFF 写的 eip=target）。
    {
        const std::string eip_g = protoGep("%st", 36);
        add("store i32 " + nx + ", ptr " + eip_g + ", align 4");
    }
    // ④ status 0 ⇒ detail 用 0（与 `dabiCommitAndReturn` 同口径）；非 0（helper 只给 HANDOFF）⇒ next。
    const std::string is0 = tmp();
    add(is0 + " = icmp eq i32 " + st + ", 0");
    const std::string dt = tmp();
    add(dt + " = select i1 " + is0 + ", i32 0, i32 " + nx);
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st + ", 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + dt + ", 1");
    std::string out = o1;
    for (int s = 0; s < kShimOutSlots; ++s) {
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + payload[s] +
            ", " + std::to_string(2 + s));
        out = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + out);
    for (auto& g : st_gep_) g.clear();
}

// ★ C2-3：mid-block 冷块按 kind 显式决定是否 `@lift_proto_fault_commit`。
//   `fault_state_store` / canonical 的 `cpu → canonical` 语义不变：div/idiv 的 #DE 与 SSE 对齐
//   #GP 是真 fault；`Other` / 原子闸（C2-4）不是。Hlt/Int3/Int/Invalid 与现有 `emitProtoStop`
//   同口径（也是 fault 类）。⛔ 不要按调用点悄悄省略 / 追加。
static bool protoHaltExitCommitsFault(std::uint32_t kind) {
    switch (kind) {
        case ::kLiftStopHlt:
        case ::kLiftStopInt3:
        case ::kLiftStopInt:
        case ::kLiftStopInvalid:
        case ::kLiftStopDivZero:
        case ::kLiftStopDivOverflow:
        case ::kLiftStopIdivOverflow:
        case ::kLiftStopSseAlign:
            return true;
        case ::kLiftStopOther:
        case ::kLiftStopAtomic:
        default:
            return false;
    }
}

void FnEmit::emitProtoHaltExit(const std::string& label, std::uint32_t ea, std::uint32_t kind) {
    // ★ 发射期状态的保存 / 恢复：这是**正常路径上的一个分支调用**，不是本块终点。
    //   · `trapped_`：冷块自己的 `ret` 只终结这个内联子块；不能让它把本块后续 guest 指令静默跳过。
    //   · `pending_ticks_`：`flushTick()` 会把挂账归零。冷路径需要与 `emitProtoStop` 同口径把
    //     **已执行**条数发出去（否则 halt 的 insns 少计），但正常路径仍必须保留同一笔计数
    //     （否则正常路径少计 / 若直接全局归零则两臂合计语义错）。因此先保存、冷块内 flush、
    //     再恢复；两条路径各自从同一份 `pending_ticks_` 继续，不会落在同一次执行里重复计。
    //   · `st_store_lines_` / `st_gep_lines_` 照实计入：它们就是真实发射的 `%st` store / GEP 行
    //     （C2-6 起不再作为 D→D 门；统计口径应包含冷块的真实行）。`stats_->used_lift_stop` **不**置。
    const bool saved_trapped = trapped_;
    const int saved_pending_ticks = pending_ticks_;
    put(label + ":\n");
    add("; C2-3 D halt exit @ " + hexEa(ea) + " — inline 冷块（正常臂继续）");
    flushTick();
    pending_ticks_ = saved_pending_ticks;  // 冷路径的 tick 是本次分支的执行；正常路径继续挂账
    if (protoHaltExitCommitsFault(kind))
        add("call void @lift_proto_fault_commit(ptr %host)");
    add("call void @lift_proto_stop(ptr %host, i32 " + i32c(ea) + ", i32 " + std::to_string(kind) + ")");
    std::vector<std::string> vals;
    vals.reserve(9);
    for (int s = 0; s < 9; ++s) vals.push_back(loadReg(s));  // 当前 SSA/cache 值（⛔ 入口旧值）
    for (int s = 0; s < 9; ++s) {
        add("store i32 " + vals[s] + ", ptr " + stGep(s) + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    {
        const std::string eip_g = protoGep("%st", 36);
        add("store i32 " + i32c(ea) + ", ptr " + eip_g + ", align 4");
    }
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 1, 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + i32c(ea) + ", 1");
    std::string cur = o1;
    for (int s = 0; s < 9; ++s) {
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + cur + ", i32 " + vals[s] +
            ", " + std::to_string(2 + s));
        cur = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + cur);
    trapped_ = saved_trapped;
    pending_ticks_ = saved_pending_ticks;
}

void FnEmit::emitProtoStop(const Insn& in) {
    // ★ P2b-2：闭包里的停机面。`@lift_proto_stop` 在 `ProtoHost.cpu` 上执行 `lift_stop`（宿主状态），
    //   然后本帧写 `%full_out`（9 槽 + eip）并返回 status 1；wrapper 翻成 kLiftHalt。
    flushTick();
    std::uint32_t kind = ::kLiftStopOther;
    switch (in.op) {
        case Op::Hlt: kind = ::kLiftStopHlt; break;
        case Op::Int3: kind = ::kLiftStopInt3; break;
        case Op::Int: kind = ::kLiftStopInt; break;
        case Op::Other: kind = ::kLiftStopOther; break;
        case Op::Invalid: kind = ::kLiftStopInvalid; break;
        default: break;
    }
    add("; P2b-2 proto stop @ " + hexEa(in.ea) + " — 走 @lift_proto_stop（宿主状态）");
    // ★ P2b-6：fault 类停机（hlt/int3/int/invalid）是**真冷块**：在 `@lift_proto_stop` 之前把当前
    //   GPR+eflags+eip 精确提交到 canonical，并计 `fault_state_store`。⛔ 正常路径 / 非 fault 类不发
    //   （`Other` 不算 x86 fault）。⛔ 这不是 v14 的 `@guest_exception`（那条 = P4 + SEH）。
    if (in.op == Op::Hlt || in.op == Op::Int3 || in.op == Op::Int || in.op == Op::Invalid) {
        add("call void @lift_proto_fault_commit(ptr %host)");
    }
    add("call void @lift_proto_stop(ptr %host, i32 " + i32c(in.ea) + ", i32 " + std::to_string(kind) + ")");
    for (int s = 0; s < 9; ++s) {
        const std::string v = reg_cache_[s].empty() ? v1EntryValue(s) : reg_cache_[s];
        add("store i32 " + v + ", ptr " + stGep(s) + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    const std::string eip_g = protoGep("%st", 36);
    add("store i32 " + i32c(in.ea) + ", ptr " + eip_g + ", align 4");
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 1, 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + i32c(in.ea) + ", 1");
    std::string cur = o1;
    for (int s = 0; s < 9; ++s) {
        const std::string v = reg_cache_[s].empty() ? v1EntryValue(s) : reg_cache_[s];
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + cur + ", i32 " + v + ", " +
            std::to_string(2 + s));
        cur = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + cur);
    trapped_ = true;
}

void FnEmit::emitProtoCall(const Insn& in) {
    const std::uint32_t ret = in.ea + in.length;
    const Operand& op = in.op0();
    const std::uint32_t target = (op.kind == OpKind::Imm) ? genBranchTarget(in) : 0;
    const bool d2d = (op.kind == OpKind::Imm) && ir_target_.proto_dabi_eas.count(target) != 0;
    const std::string pair = hexEa(cur_block_ea_) + "_" + hexEa(ret);  // ★ P2b-3：确定性 label
    if (d2d) {
        // ---- D→D：返回地址写 guest 内存（SSA esp），live-in 从本站 SSA 摆参数；⛔ 不写 canonical。
        // ★ C2-6：旧判据「本块碰过 canonical（`st_store_lines_` / `st_gep_lines_` 增量 != 0）⇒ fail」
        //   过宽：rep movs/stos 的 `syncBeforeHostCall` + `st_done` reload、C2-2 invalidate 站点的
        //   `spillAllRegsToCanonical` → `invalidateRegs` → `reloadAllRegsFromCanonical` 都已经把 9 槽
        //   恢复成当前 SSA；D→D 需要的正是这 9 个当前值，⛔ 不是"本块不许碰 canonical"。
        //   新判据 = 每个 `loadReg(s)` 返回**当前值**（缓存 / 前驱 phi / 合法入口值；已 spill 的槽由
        //   reload 回缓存），本块写过又被清掉、且未由 C2-2 reload 恢复的 true-lost 仍由 `loadReg` 的
        //   `closure register value lost` 生成期点名 fail；`dabiCommitAndReturn` 的
        //   `live-out value lost` / `live-out payload lost` 保留。⛔ 不要用"canonical 被碰过 ⇒ 要求
        //   reg_cache_ 全就绪"或计数器替代：那既不必要也会漏掉合法入口值。
        pushValue(i32c(ret));
        std::string cur = "zeroinitializer";
        for (int s = 0; s < 9; ++s) {
            const std::string n = tmp();
            add(n + " = insertvalue %g_" + hexEa(target) + "_in " + cur + ", i32 " + loadReg(s) +
                ", " + std::to_string(s));
            cur = n;
        }
        const std::string r = tmp();
        add(r + " = call %g_" + hexEa(target) + "_out @g_" + hexEa(target) +
            "_s(ptr %host, ptr %mem, i32 " + i32c(ret) + ", %g_" + hexEa(target) + "_in " + cur + ")");
        const std::string st = tmp();
        add(st + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", 0");
        const std::string dt = tmp();
        add(dt + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", 1");
        std::vector<std::string> payload;
        for (int s = 0; s < 9; ++s) {
            const std::string v = tmp();
            add(v + " = extractvalue %g_" + hexEa(target) + "_out " + r + ", " + std::to_string(2 + s));
            payload.push_back(v);
        }
        const std::string ok = tmp();
        add(ok + " = icmp eq i32 " + st + ", 0");
        add("br i1 " + ok + ", label %pd_d2d_ok_" + pair + ", label %pd_d2d_esc_" + pair);
        put("pd_d2d_ok_" + pair + ":\n");
        // ★ P2b-3 / M3：`d2d-calls` = 站点**进入**（status 判定之后、两臂各记一次）；`d2d-ok` = callee
        //   **status 0 返回**。⛔ 直呼之后立刻计数会把 HANDOFF / BAIL 也算成"正常返回"。
        add("call void @lift_proto_d2d(ptr %host)");
        add("call void @lift_proto_d2d_ok(ptr %host)");
        for (int s = 0; s < 9; ++s) {
            reg_cache_[s] = payload[s];
            reg_dirty_[s] = false;
        }
        if (comp_.blocks.count(ret) != 0 && !mustDispatchAt(ret)) {
            snapshotExit(cur_block_ea_);
            edge_src_label_[cur_block_ea_][ret].insert("pd_d2d_ok_" + pair);
            add("br label %bb_" + hexEa(ret));
        } else if (comp_.blocks.count(ret) == 0 && resumeDispatchable(ret)) {
            // ★ AOT v13 / S0（REQ-01M9R8E746D8MJPTZY00TDRZ7P）：`call` 的 resume 在**本分量外**
            //   ⇒ 本帧在 SSA 里没有可继续的块。站点已经压过返回地址、callee 也已正常返回
            //   （status 0）⇒ 此刻的 live-out 就是 resume 处的现场：提交 canonical 并 HANDOFF
            //   `{0x40000000, resume}`，宿主从 resume 继续（设计 §13.3.3 的落地）。
            //   ⛔ 不是 `br bb_<resume>`（那个块不在本分量里，发出来就是"标签不存在"）。
            emitProtoHandoff(ret, HandoffKind::ResumeD2d);
            // ⚠ 不能 `return`：下面 `pd_d2d_esc_` 仍是非 0 臂（status != 0）的唯一出口。
        } else if (comp_.blocks.count(ret) == 0) {
            // ★ S0 的**响亮失败面**：resume 在分量外、但宿主接不住它（不是派发表入口 / 被丢弃 /
            //   桩页）⇒ ⛔ 不放宽成"任何 resume 在外的都放行"。点名 EA，让覆盖报告说清原因。
            fail("proto-dabi v1: direct-call resume 0x" + hexEa(ret) +
                 " is outside the component and is not a dispatchable entry (lift_table.inc)");
            return;
        } else {
            fail("proto-dabi v1: direct-call resume 0x" + hexEa(ret) + " is outside the component");
            return;
        }
        put("pd_d2d_esc_" + pair + ":\n");
        // ★ P2b-3 / M3：非 0 臂也记一次 `d2d-calls`（站点进入），但**不**记 `d2d-ok`。
        add("call void @lift_proto_d2d(ptr %host)");
        // 非 0（BAIL / HALT / HANDOFF）：**原样传播 callee 的 status/detail/9 槽**。
        //   callee 已经在出口写过 `%full_out`（BAIL/HALT）或 handoff 的 eip；⛔ 不用本帧的
        //   cache 覆盖它（那会丢掉 callee 的现场）。
        const std::string o0 = tmp();
        add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st + ", 0");
        const std::string o1 = tmp();
        add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + dt + ", 1");
        std::string out = o1;
        for (int s = 0; s < 9; ++s) {
            const std::string n = tmp();
            add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + payload[s] + ", " +
                std::to_string(2 + s));
            out = n;
        }
        add("ret %g_" + hexEa(comp_.root) + "_out " + out);
        return;
    }
    // ---- 非 D→D ----
    //   ★ AOT v13 / S1b：**被选槽**的 `call [IAT 槽]` 站点走 13.3.2 的真调用（薄壳）。
    //     判据只有两条：① 操作数是**纯绝对** IAT 槽（`absoluteSlotEa`，与 `IatModel` 同一份）；
    //     ② 槽 ∈ `structure_.shim_shell_slots`（构建期常量清单，见 `gen/lift_iat.h`）。
    //   ★ S5a：旧路（`mode 0` 派发 + 五分类）已整条删除 ⇒ 不满足下面任一条迁移判据的静态站点
    //     在本函数末尾**响亮 fail**（⛔ 不静默退回旧路）。
    {
        std::uint32_t shell_slot = 0;
        if (op.kind == OpKind::Mem && absoluteSlotEa(op, &shell_slot) &&
            structure_.shim_shell_slots.count(shell_slot) != 0) {
            emitProtoCallShell(in, shell_slot);
            return;
        }
    }
    // ---- ★ AOT v13 / S5 前置 A（`REQ-01M9RS451CP1XY2CZJ4BFABZE4`）：**经导入 thunk 的 shim 调用** ----
    //   `poly` 段的 `j_<name>`（`REQ-01M9R2K8N6WDR7M2577GY3MGVA` 的前置 B 已把它收成
    //   `structure_.import_thunk_eas`，共 328 个）是**一条** `jmp <纯绝对 IAT 槽>`。所以
    //   `call <thunk EA>` 在 guest 语义上**就是**"调那个槽的 shim"——多出来的只有一次尾跳，而尾跳
    //   不写内存 / 不写 flags / 不发异常 ⇒ 它没有 guest 可见的副作用可丢。
    //   判据（两条，全部是**既有**结论；⛔ 不在发射器里重新解码 / 不看助记符 / 不看 EA 范围）：
    //     ① 静态目标 ∈ `import_thunk_slots`（键集 = `import_thunk_eas`）—— 间接目标**不进**；
    //     ② 解析出的槽 ∈ `structure_.shim_shell_slots`（**构建期常量清单**，`gen/lift_iat.h`）——
    //        "哪些槽能走壳"仍只由清单回答（前置 A 已把 26/28/50 三档里 5 个 thunk 槽**逐槽**入单）。
    //   满足 ⇒ 与上面 `call [IAT 槽]` 站点**同一个** `emitProtoCallShell(in, 槽)` 形状：压 `ret` →
    //   9 槽 → canonical → `call %ShimOut @shim_p0_<槽>(host, mem, %sp)` → status 0 时 9 槽落回 SSA +
    //   `br bb_<ret>`（槽的 runtime 闸仍是 `rd32(槽) == def->stub_ea`）。
    //   ★ 不满足 ② 时**不再有旧路可退**（S5a 已删）：落到本函数末尾的响亮 fail ⇒ 想走壳就
    //     逐槽显式入单（"清单外的槽一个字节都不变"这条口径随旧路一起消失）。
    {
        std::uint32_t thunk_slot = 0;
        if (op.kind == OpKind::Imm && target != 0) {
            const auto it = structure_.import_thunk_slots.find(target);
            if (it != structure_.import_thunk_slots.end()) thunk_slot = it->second;
        }
        if (thunk_slot != 0 && structure_.shim_shell_slots.count(thunk_slot) != 0) {
            emitProtoCallShell(in, thunk_slot);
            return;
        }
    }
    // ---- ★ AOT v13 / S5 前置 C（父单 = S5 `REQ-01M9R2K8N6WDR7M2577GY3MGVA`）：**寄存器来源的导入调用** ----
    //   `mov %reg, [<纯绝对 IAT 槽>]` 之后的 `call %reg`：寄存器只是把槽值搬了一次，
    //   所以该站点在 guest 语义上**就是**"调那个槽的 shim"，与 `call [IAT 槽]` 同一条形状。
    //
    //   判据（两条，全部是**既有**结论；⛔ 不放宽到"任何间接调用"）：
    //     ① 站点在 `structure_.import_call_sites` 里 —— 键 = **站点 EA**，值 = (import 下标, 槽 EA)。
    //        这张表是 `lift_struct.cpp` 的 8-GPR **must 格**结论：只有 `%reg` 的**唯一到达定义**
    //        可证是 `mov %reg,[纯绝对地址]` 时才记一行（中间任何写清掉事实；join 上两臂事实
    //        不一致 ⇒ kMustUndef；槽不是纯绝对地址 ⇒ 不记）。⛔ 不是"运行期猜寄存器值"。
    //     ② 槽 ∈ `structure_.shim_shell_slots`（**构建期常量清单** `gen/lift_iat.h`）——
    //        "哪些槽能走壳"仍只由清单回答（本批逐槽加了 `GlobalFree`，见该文件）。
    //   满足 ⇒ 与上面 `call [IAT 槽]` / 导入 thunk **同一个** `emitProtoCallShell(in, 槽)` 形状
    //   （压 `ret` → 9 槽 → canonical → `call %ShimOut @shim_p0_<槽>` → status 0 时 9 槽落回 SSA +
    //   `br bb_<ret>`；槽的 runtime 闸仍是 `rd32(槽) == def->stub_ea`）。
    //   ★ 不满足 ①/② 时**不再有旧路可退**（S5a 已删）：清单外的槽 / 溯源不唯一的站点由下面
    //     的动态目标 HANDOFF 或本函数末尾的响亮 fail 承接（⛔ 不发明"任何间接调用都走壳"）。
    {
        std::uint32_t reg_slot = 0;
        if (op.kind == OpKind::Reg) {
            const auto it = structure_.import_call_sites.find(in.ea);
            if (it != structure_.import_call_sites.end()) reg_slot = it->second.second;
        }
        if (reg_slot != 0 && structure_.shim_shell_slots.count(reg_slot) != 0) {
            emitProtoCallShell(in, reg_slot);
            return;
        }
    }
    // ---- ★ AOT v13 / S5 前置 B（`REQ-01M9R2K8N6WDR7M2577GY3MGVA` · 设计 §13.9 裁决 (c)）----
    //   **未特化 guest 函数的调用**不再走 `mode 0` 派发 + 五分类，而是直接 HANDOFF：
    //     压返回地址（SSA esp，写 guest 内存）→ 9 槽 + `eip = callee` 提交 canonical →
    //     `emitProtoHandoff(callee)` = `{0x40000000, callee}`。
    //   本帧**明确放弃**：返回地址已经在 guest 栈上（callee 的 `ret` 会弹回 `ret` 那个 EA），
    //   宿主从 callee 继续；callee 返回后宿主在 `ret` 上做一次普通派发（= S0 已收口的 resume 形状：
    //   那个 EA 是 `call` 的下一条 ⇒ 它在派发表里，落到同一个分量的 `bb_<resume>`）。
    //   判据（全部是**既有**的那几条，⛔ 不看 EA 数值 / 段名 / 助记符）：
    //     ① 静态目标（`op.kind == Imm`）—— 间接目标运行期才知道，**不进**本分支；
    //     ② 目标在**派发表**里（`dispatchable(target)`，见下）—— "宿主能从它继续"；
    //     ③ 不是**导入 thunk**（`structure_.import_thunk_eas`，判据 = `absoluteSlotEa` +
    //        `import_slots`，见 `lift_gen.cpp` 的解析）—— 经 thunk 的 shim 调用**保持现状**
    //        （前置 A 的处置面；这里一个字节都不改）；
    //     ④ 返回地址可派发（`dispatchable(ret)`）—— 本帧放弃后宿主必须能从 `ret` 继续，
    //        否则与别的 HANDOFF 一样**响亮失败**（⛔ 不放宽成"任何 resume 都放行"）。
    //   ★ `dispatchable` 与 S0 的 `resumeDispatchable()` **同一组谓词**（owner / dropped / 桩页），
    //     只差第一项：这里用**派发入口集** `gpr_entries_`（components 的 entries 并集，含 D21
    //     跳表 case —— 那才是 `lift_table.inc` 的真集合），而不是 `entries_`（= `all_entries`，
    //     它只决定"边目标要不要 `ret i32`"）。26/28/50 三档上两者逐项相同（没有站点依赖那个差）；
    //     差别只在"D21 跳表 case 当 callee"这一类 —— `entries_` 会把它误判成"不可派发"。
    //     ⛔ 不改 `resumeDispatchable()` 本身（S0 的面一个字都不动）。
    //   `call [IAT 槽]`（Mem）在上面两个分支里处置；清单外的槽不再有旧路可退（S5a）。
    auto dispatchable = [this](std::uint32_t ea) {
        return gpr_entries_.count(ea) != 0 && ownerOf(ea) != 0 && dropped_.count(ea) == 0 &&
               !inShimPage(ea);
    };
    if (op.kind == OpKind::Imm && target != 0 && dispatchable(target) &&
        structure_.import_thunk_eas.count(target) == 0) {
        if (!dispatchable(ret)) {
            fail("proto-dabi v13 S5/B: guest-call resume 0x" + hexEa(ret) +
                 " is outside the component and is not a dispatchable entry (lift_table.inc)");
            return;
        }
        // ★ D→U 真调用（`A′`，**只对闭包档 `dabi_closure_` 启用**）：
        //   `emitProtoCallGuest` = `syncBeforeHostCall()`（物化 9 槽）→
        //   `call %GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea)` →
        //   status 0 ⇒ 9 槽落回 `reg_cache_` + 本地续接 `bb_<ret>`（或交回宿主）；
        //   非 0 ⇒ 原样 HANDOFF 上抛（助手只返 `{0, kProtoHandoff}` 两档）。
        //   ★ 单根模式（`!dabi_closure_`）保持现状 HANDOFF：没有 U 体 / 闭包形状可直调。
        //   ★ `preds_` 清理必须按 `local` 条件化：旧路在本地块的多前驱里删本条 guest 边
        //     （成功臂是 HANDOFF、没有 IR 边）；新路本地成功臂是**真实 `br`** ⇒ 必须保留
        //     `preds_` 并登记 `edge_src_label_`。非本地（跨分量 / 钩子 / 内建根）仍保留旧清理。
        const bool local_resume = dabi_closure_ && comp_.blocks.count(ret) != 0 &&
                                  !mustDispatchAt(ret) &&
                                  structure_.intrinsic_roots.count(ret) == 0;
        if (!local_resume && comp_.blocks.count(ret) != 0) {
            const auto pit = preds_.find(ret);
            if (pit != preds_.end() && pit->second.size() > 1) pit->second.erase(cur_block_ea_);
        }
        pushValue(i32c(ret));
        if (dabi_closure_) {
            emitProtoCallGuest(in, target);
        } else {
            // 单根模式保持 HANDOFF（无闭包 U 体可直调；SSA 重载与旧静态版同一份实现）。
            emitProtoHandoff(i32c(target));
        }
        return;
    }
    // ---- ★ AOT v13 / S5 前置 D（父单 S5 `REQ-01M9R2K8N6WDR7M2577GY3MGVA`）：**运行期才知道目标的调用** ----
    //   `call %reg` / `call [esp+x]` 的目标**静态上解析不出**（不是纯绝对 IAT 槽，也不在
    //   `import_call_sites` 的 must 格结论里）⇒ 不再走 `mode 0` 派发 + 五分类，而是：
    //     ① 读目标（`call [esp+x]` 必须在 push 之前读）；② 压返回地址（SSA esp）；
    //     ③ 9 槽 + `eip = <运行期目标>` 提交 canonical；④ `emitProtoHandoff(<SSA>)` =
    //        `{0x40000000, <运行期目标>}` —— 本帧**明确放弃**，宿主派发循环从动态目标继续。
    //   为什么不需要新原语：宿主派发循环（`aot_run.cpp` ⑥）本来就按 EA 分派 guest 函数与 shim 桩页，
    //   动态目标只是"一个运行期才知道的 EA"；callee 的 `ret` 会回到本站压的 `ret`，而**每个 call
    //   resume 都是派发表入口**（`writeAotTable` 的 `comp.entries` 含全部 call ret）⇒ 宿主能从
    //   `ret` 继续。与前置 B 的静态版**同一条语义**（`{0x40000000, callee}`，本帧放弃），
    //   只差 target 是运行期值（同一份实现；生成期不需要知道 target 在哪）。
    //   判据（与上面三个静态分支互补，⛔ 不放宽到"所有间接调用"）：
    //     · `call %reg` 且站点**不在** `structure_.import_call_sites`（must 格没有唯一定义 ⇒
    //       vtable / 计算地址；前置 C 已把"溯源唯一且槽在清单里"的站点迁壳）；
    //     · `call [mem]` 且操作数**不是 `import_slots` 中的一项**：纯绝对地址但不是 PE 导入槽
    //       = 运行期才知道目标的绝对全局（如 WndProc 里的 `call [0x55E1B8]`）⇒ 本分支动态 HANDOFF；
    //       未迁的 IAT 槽**仍是静态已解析**（不进本分支）⇒ 落到末尾 S5 响亮 fail（⛔ 不许用动态
    //       HANDOFF 绕过壳的栈清理 / esp 断言与 S5 闸门）。
    //   ⇒ 静态可解析的站点（`import_slots` 中的槽 / 导入 thunk / `import_call_sites`）一个字节都不改；
    //     不满足本分支的站点（命中上面任一静态面）也一个字节都不改。
    if (op.kind == OpKind::Reg || op.kind == OpKind::Mem) {
        bool statically_resolved = false;
        if (op.kind == OpKind::Reg) {
            statically_resolved = structure_.import_call_sites.count(in.ea) != 0;
        } else {
            std::uint32_t slot = 0;
            // ★ C2：`absoluteSlotEa` 只说明"操作数是纯绝对地址"，**不等于**它是 PE 导入槽。
            //   未迁 IAT 槽要落 S5 fail；非 IAT 绝对 call 走运行期动态 HANDOFF。
            statically_resolved =
                absoluteSlotEa(op, &slot) && structure_.import_slots.count(slot) != 0;
        }
        if (!statically_resolved) {
            // 与前置 B 同一条**响亮失败面**：本帧放弃后宿主必须能从 `ret` 继续（call resume 在
            // `comp.entries` 里 ⇒ 三档上都成立；⛔ 不放宽成"任何 resume 都放行"）。
            if (!dispatchable(ret)) {
                fail("proto-dabi v13 S5/D: dynamic-call resume 0x" + hexEa(ret) +
                     " is outside the component and is not a dispatchable entry (lift_table.inc)");
                return;
            }
            // 同前置 B 的 `preds_` 清理：`bb_<ret>` 还在本分量里、且多前驱时，本帧放弃后这条
            // 调用边没有成功臂块 ⇒ 把这条 guest 边从 `preds_` 里拿掉（否则 phi 引用一个
            // 不存在的 label）。单前驱时不必动（与静态分支同一条理由）。
            if (comp_.blocks.count(ret) != 0) {
                const auto pit = preds_.find(ret);
                if (pit != preds_.end() && pit->second.size() > 1) pit->second.erase(cur_block_ea_);
            }
            const std::string dyn_target =
                readValue(op);  // ⛔ 必须在 pushValue 之前读（`call [esp+x]` 的 esp 语义）
            // ★ 静态站点面的一行标记（观测用；⛔ 不参与任何判据 —— IR 注释不影响 codegen）：
            //   本趟把"运行期才知道目标"的站点从 `mode 0` 派发里拿掉后，`.ll` 里不再有
            //   `@lift_proto_step(…, 0)` / `@shim_p0_*` 可数 ⇒ 这一行是这些站点的静态计数锚。
            add("; S5/D dynamic-call @ " + hexEa(in.ea) + " — HANDOFF dynamic target（本帧放弃）");
            pushValue(i32c(ret));
            emitProtoHandoff(dyn_target, HandoffKind::Dyn);  // SSA 版：detail / eip 都是运行期值
            return;
        }
    }
    // ---- ★ S5a：旧路（`mode 0` 派发 + 五分类）**整条已删除** ----
    //   走到这里说明这个调用点**不属于任何已迁移的形状**：不是 D→D、不是被选槽的 `call [IAT 槽]` /
    //   导入 thunk / `import_call_sites` 壳站点，也不是可派发的静态 guest call / 动态目标 HANDOFF。
    //   ⛔ 不静默退回旧路：迁移清单是**全局**的，每一个槽都必须**逐槽显式入单**；没入单的站点
    //   如果悄悄走旧语义，就正是"清单空了 = 全迁完了"的那种假绿。
    //   ⇒ 生成期响亮 fail 并点名站点（覆盖报告据此说清原因），⛔ 不放宽成"任何调用都放行"。
    fail("proto-dabi v13 S5: call site 0x" + hexEa(in.ea) +
         " matches no migrated shape (shim shell / D->D / HANDOFF)");
    return;
}

// =====================================================================================
// ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：**一个被选槽的真调用站点**（§13.3.2）
//
// 形状（构建期决定，运行期零分类）：
//   push <resume>                        ; 与旧路径同一条 `pushValue`（SSA esp）
//   9 槽 → canonical                    ; 与旧路径**逐字相同**（shim 看到的寄存器现场不变）
//   %r = call %ShimOut @shim_p0_<slot>(ptr %host, ptr %mem, i32 %sp)
//   status == 0 ⇒ **9 槽**（含 ESP）全部从 `%ShimOut` 落回本站 SSA（⛔ 不读 canonical），
//                 `br bb_<resume>`；★ 若 `%resume` 在**本分量外**（S0）⇒ 不 `br`，走
//                 HANDOFF `{0x40000000, resume}`（站点已压返回地址、shim 已正常返回 ⇒
//                 本帧明确放弃，宿主从 resume 继续）。
//   否则       ⇒ 与一次普通调用出口**同形**（canonical 已是 runtime 薄壳写回的现场 / eip = next；status 3 ⇒ HANDOFF）。
//
// ★ AOT v13 / S3a（REQ-01M9R2K74MHJKSTDXH7976KS4G）：status 0 臂**一个槽都不许挑** ——
//   `%ShimOut` 携带 canonical 的全部 9 槽（字段 2..10），这里 9 条 `extractvalue` 一一落回
//   `reg_cache_`。这样"迁一个会写 ECX/EBX/ESI/EDI/EBP/EFLAGS 的槽会不会静默回滚"由**类型**回答：
//   漏带 ⇒ `extractvalue` 越界 ⇒ 构建期红，而不是运行期悄悄用回本站 SSA 的旧值。
//   ⛔ 不要退回"按需挑 eax/edx/esp"（S0 的 3 槽形状）。
// ⛔ 不读 IAT 槽的值当目标（真调用的目标就是"这个槽的 shim"）：槽一致性由 runtime 薄壳判
//    （`lift_proto_shim_shell` 的 `rd32(slot_ea) == def->stub_ea`；不成立 ⇒ 响亮停，⛔ 不静默改道）。
// ⛔ `st0` / `xmm0` 字段由薄壳填好，但调用点**不消费**它们：D 体不按 shim 返回通道收浮点
//    （x87 状态在 `X86.fpu`，SSE 的 XMM 在 `X86.xmm`，D 体都经按需 prelude 的局部 `%cpu`
//    直接读写；C2-5 起 SSE 也已放行），且本镜像没有 shim 用这两个通道返回 ⇒ 值在 `cpu` 里
//    已是真值；S3 的候选表（报告）说明为什么浮点 / sret 的返回值通道在本镜像**没有可测槽**。
// =====================================================================================
void FnEmit::emitProtoCallShell(const Insn& in, std::uint32_t slot_ea) {
    const std::uint32_t ret = in.ea + in.length;
    const std::string pair = hexEa(cur_block_ea_) + "_" + hexEa(ret);  // ★ P2b-3：确定性 label
    // ① 压返回地址（SSA esp；`%sp` = 压完之后的 esp —— 与 runtime 薄壳的 `[%sp]` = 返回地址同一口径）。
    pushValue(i32c(ret));
    // ② 本帧 9 槽 → canonical（**与旧的非 D→D 分支逐字相同**：shim 观察到的寄存器现场不变，
    //    `proto_dabi_wrapper_stores` 的口径也不变）。
    for (int s = 0; s < 9; ++s) {
        add("store i32 " + loadReg(s) + ", ptr " + stGep(s) + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    const std::string sp = loadReg(4);  // = 压完返回地址之后的 SSA esp
    // ③ 真调用薄壳（一个槽一个壳；壳里只有一次 `@lift_proto_shim_shell` + 一次 aggregate 返回）。
    const std::string r = tmp();
    add(r + " = call %ShimOut @" + shimShellName(slot_ea) + "(ptr %host, ptr %mem, i32 " + sp + ")");
    const std::string st = tmp();
    add(st + " = extractvalue %ShimOut " + r + ", " + std::to_string(kShimOutStatus));
    const std::string ok = tmp();
    add(ok + " = icmp eq i32 " + st + ", 0");
    add("br i1 " + ok + ", label %pd_sh_ok_" + pair + ", label %pd_sh_esc_" + pair);
    put("pd_sh_ok_" + pair + ":\n");
    // ④ 返回值落回**本站 SSA**（⛔ 不读 canonical）：`%ShimOut` 携带 canonical 的**全部 9 槽**
    //   （字段 2..10 = EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS；`st0`/`xmm0` 在 11/12，S3 未消费）。
    //   ★ S3a：**9 个一个不漏**地落回 `reg_cache_` —— 不看"这个 shim 写不写某个寄存器"。
    //   `%ShimOut.ESP`（槽 4）已含 `4 + (Stdcall ? argc*4 : 0)`（runtime 的唯一实现
    //   `invokePrepared` 弹的）⇒ 这里**不再**做栈记账。
    for (int s = 0; s < kShimOutSlots; ++s) {
        const std::string v = tmp();
        add(v + " = extractvalue %ShimOut " + r + ", " + std::to_string(kShimOutSlotBase + s));
        reg_cache_[s] = v;
        reg_dirty_[s] = false;             // 值已经是新的 ⇒ 不是"待回写 canonical"的脏值
        if (dabi_) v1_written_[s] = true;  // live-out / "写过又被清"的判据要看见它
    }
    ++stats_->proto_dabi_shim_shell_sites;
    if (comp_.blocks.count(ret) != 0 && !mustDispatchAt(ret)) {
        snapshotExit(cur_block_ea_);
        edge_src_label_[cur_block_ea_][ret].insert("pd_sh_ok_" + pair);
        add("br label %bb_" + hexEa(ret));
    } else if (comp_.blocks.count(ret) == 0 && resumeDispatchable(ret)) {
        // ★ AOT v13 / S0（REQ-01M9R8E746D8MJPTZY00TDRZ7P）：`call` 的 resume 在**本分量外**
        //   ⇒ 本帧在 SSA 里没有可继续的块。status 0 的现场 = 上面刚从 `%ShimOut` 落回 SSA 的
        //   **9 槽**（S3a 起一个不漏）⇒ 提交 canonical + HANDOFF `{0x40000000, resume}`，
        //   宿主从 resume 继续（设计 §13.3.3 的落地）。
        //   ⛔ 不是 `br bb_<resume>`（那个块不在本分量里）。
        emitProtoHandoff(ret, HandoffKind::ResumeShell);
        // ⚠ 不能 `return`：下面 `pd_sh_esc_` 仍是非 0 臂（status != 0）的唯一出口。
    } else if (comp_.blocks.count(ret) == 0) {
        // ★ S0 的响亮失败面（理由见 `emitProtoCall` 的 D→D 分支同一条）。
        fail("proto-dabi v13 S1: shim-shell resume 0x" + hexEa(ret) +
             " is outside the component and is not a dispatchable entry (lift_table.inc)");
        return;
    } else {
        fail("proto-dabi v13 S1: shim-shell resume 0x" + hexEa(ret) + " is outside the component");
        return;
    }
    // ⑤ 非 0 出口：与普通调用出口**同形**
    //    （canonical 已是 runtime 薄壳写回的现场 ⇒ 逐槽 load；eip = next；status 3 ⇒ HANDOFF）。
    //    ★ **S1 的显式临时偏离（复审 P3 点名）**：`status == 3`（SEH-pending）在这里翻成
    //      `0x40000000`（HANDOFF）是**沿用旧的非 0 出口翻法**，目的是 S1 的"零行为变化"。
    //      ★ 2026-12-16 用户 SEH 裁决（覆盖设计 §13.3.2 的 in-place pump 终态）：已知 SEH 业务
    //      路径只有 WndProc 与 `RaiseException` / `RtlUnwind`；其余 SEH 直接 abort。B5b 的两槽已
    //      入壳，本出口保持 status3→HANDOFF（SEH 仅退出 / 不改语义），⛔ 不做 in-place pump。
    //      守卫：`tools/test/seh-policy-shape.test.mjs`。
    put("pd_sh_esc_" + pair + ":\n");
    const std::string nx = tmp();
    add(nx + " = extractvalue %ShimOut " + r + ", " + std::to_string(kShimOutNext));
    add("store i32 " + nx + ", ptr " + protoGep("%st", 36) + ", align 4");
    const std::string is3 = tmp();
    add(is3 + " = icmp eq i32 " + st + ", 3");
    const std::string st2 = tmp();
    add(st2 + " = select i1 " + is3 + ", i32 1073741824, i32 " + st);
    for (int s = 0; s < 9; ++s) {
        const std::string v = tmp();
        add(v + " = load i32, ptr " + stGep(s) + ", align 4");
        reg_cache_[s] = v;
        reg_dirty_[s] = false;
    }
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st2 + ", 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + nx + ", 1");
    std::string out = o1;
    for (int s = 0; s < 9; ++s) {
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + reg_cache_[s] +
            ", " + std::to_string(2 + s));
        out = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + out);
}

void FnEmit::emitProtoCallGuest(const Insn& in, std::uint32_t target) {
    // ★ D→U 真调用（`A′`）：**唯一**发射点 = `emitProtoCall` 的 S5/B（静态 guest call，非 D root）。
    //   前置（由调用点保证）：`dabi_closure_` 且 `target` 已在 `dispatchable` 里、不是 D root
    //   （D root 走 d2d 分支）。`pushValue(ret)` 已在调用点做过。
    const std::uint32_t ret = in.ea + in.length;
    const std::string pair = hexEa(cur_block_ea_) + "_" + hexEa(ret);  // 确定性 label
    const std::uint32_t owner = ownerOf(target);
    if (!dabi_closure_) {
        fail("proto-dabi D→U: emitProtoCallGuest is only valid in closure mode");
        return;
    }
    if (owner == 0) {
        fail("proto-dabi D→U: target 0x" + hexEa(target) + " has no component owner");
        return;
    }
    if (ir_target_.proto_dabi_eas.count(target) != 0) {
        fail("proto-dabi D→U: target 0x" + hexEa(target) +
             " is a specialized D root (must take the D→D path)");
        return;
    }
    // ① 调用前 9 槽 → canonical（已含调用点 `pushValue` 后的 ESP；与 M4 的 host-call 契约同一份）。
    syncBeforeHostCall();
    // ② 真调用：`fn` = 生成期解析出的 `@lift_cc_<owner>`（U 体；D 分量非 root 经 wrapper 的
    //   `pd_old` 落 U 体）。⛔ 不查 `liftDynLookup`；helper 内入向 36 B / 出向 40 B。
    const std::string r = tmp();
    add(r + " = call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @" +
        genFunctionName(owner) + ", i32 " + i32c(target) + ", i32 " + i32c(ret) + ")");
    const std::string st = tmp();
    add(st + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutStatus));
    const std::string ok = tmp();
    add(ok + " = icmp eq i32 " + st + ", 0");
    add("br i1 " + ok + ", label %pd_du_ok_" + pair + ", label %pd_du_esc_" + pair);
    put("pd_du_ok_" + pair + ":\n");
    // ③ status 0（helper 只在 `next == ret_ea` 时给 0）：**9 个槽一个不漏**从 `%GuestOut` 落回 SSA
    //   （⛔ 不从 canonical load；`%GuestOut` 字段 2..10 = EAX..EFLAGS）。
    for (int s = 0; s < kShimOutSlots; ++s) {
        const std::string v = tmp();
        add(v + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutSlotBase + s));
        reg_cache_[s] = v;
        reg_dirty_[s] = false;
    }
    // ④ 本地续接 ⇔ `ret` 在本分量里、不是钩子、不是内建根（与 d2d 的本地判据同源 + intrinsic 根）。
    //   本地：真实 `br bb_<ret>` ⇒ 登记 `edge_src_label_` 并 `snapshotExit`（phi 的 IR 源 label）；
    //   ⛔ `preds_` 已由调用点按 `local_resume` 条件化保留/清理（与这里同一套判据）。
    //   非本地：沿用既有 HANDOFF(ret)（跨分量 / 钩子 / 内建根 ⇒ 宿主从 ret 继续）。
    const bool local_resume = comp_.blocks.count(ret) != 0 && !mustDispatchAt(ret) &&
                              structure_.intrinsic_roots.count(ret) == 0;
    if (local_resume) {
        snapshotExit(cur_block_ea_);
        edge_src_label_[cur_block_ea_][ret].insert("pd_du_ok_" + pair);
        add("br label %bb_" + hexEa(ret));
    } else {
        emitProtoHandoff(ret, HandoffKind::ResumeDu);
    }
    // ⑤ 非 0（helper 的闭集合只有 kProtoHandoff）：**原样**传播 status/next + 9 槽（与 d2d 的
    //   `pd_d2d_esc` 同形）。helper 已把 cpu → canonical 40 B（含 callee 最终 eip）拷回 ⇒
    //   ⛔ 这里**不**把 next 写进 canonical.eip（会在 halt/SEH 哨兵上把停点写坏）。
    put("pd_du_esc_" + pair + ":\n");
    const std::string nx = tmp();
    add(nx + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutNext));
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st + ", 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 " + nx + ", 1");
    std::string out = o1;
    for (int s = 0; s < kShimOutSlots; ++s) {
        const std::string v = tmp();
        add(v + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutSlotBase + s));
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + out + ", i32 " + v + ", " +
            std::to_string(2 + s));
        out = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + out);
}

void FnEmit::emitCall(const Insn& in) {
    // ★ P3.5：判据是 `dabi_`（⛔ 不是 `dabi_closure_`）—— 任何 D 体里都**不许**出现老形状
    //   （`flushRegs()` + `ret i32 <EA>` / `call i32 @lift_cc_*(%cpu…)`）。单根模式本来就禁止
    //   带 call 的分量，这里只是把"漏网 ⇒ 非法 IR"变成"走 D 路径 ⇒ 要么对、要么点名 fail"。
    if (dabi_) {
        emitProtoCall(in);
        return;
    }
    const std::uint32_t ret = in.ea + in.length;
    const Operand& op = in.op0();
    // ★ S7 / B2′：`call` 只有两大类 —— 静态目标（`Imm`）与间接（`reg` / `mem`）。
    //   ★ 先读目标（`call [esp+x]` 依赖压栈前的 ESP；与 exec_control.cpp 同序），再压栈。
    //     B2′ 的唯一例外：命中 PE 导入槽的**纯绝对** `call [slot]` 在**压栈之后**由宿主读槽
    //     （`lift_shim_import`）⇒ 这里不发那次 load（省 3 条 IR 语句 + 一次访存）。
    //     "压栈前读"与"压栈后读"的等价性只依赖"槽与 guest 栈**不相交**"：槽在镜像的节里，
    //     栈区间由 `GuestLayout` 给出（当前 = `[0x0002F000,0x00130000)`，镜像从 `0x00400000` 起）
    //     ⇒ 压栈写的是 `[esp-4]`，与槽不可能相交（设计单 §1.6；⛔ 不依赖某个具体的栈顶数值）。
    if (op.kind != OpKind::Imm) {
        if (!structure_.enabled) {
            // `--no-s7`：回到 D55 之前的形状（目标 EA 交回 trampoline）
            const std::string dyn = readValue(op);
            pushValue(i32c(ret));
            recordExitMaskIfStats();
            flushRegs();
            add("ret i32 " + dyn);
            ++stats_->s7_call_dispatch;
            return;
        }
        // ★ B2′（2026-11-29）：生成期识别 `call [IAT 槽]`（三条，缺一不可）：
        //   ① `structure_.enable_shim_import`（`lift-gen --no-shim-import` 的正交回退面）；
        //   ② 纯绝对 disp（`absoluteSlotEa` —— 与 `IatModel` **同一份**判据：无 base/index、无 fs/gs）；
        //   ③ 命中 `import_slots`（只从 `PeImage::imports` 建，⛔ 不碰 shim 注册表）。
        //   命中 ⇒ 发一条直呼；未命中 / vtable / 未证来源的 `call eax` ⇒ 原样走 `lift_dyn`。
        //   ★ A（2026-11-30）：`call r` 的**寄存器来源**另有一条旁路 —— 站点命中
        //     `structure_.import_call_sites` 时同样发直呼（`@lift_shim_reg`，多带 `regv`）。
        //   ★ 这段**必须**在 `--no-s7` 早退之后（见上）：那条路要用 `dyn`，且 `--no-s7` 的生成物
        //     必须逐字节不变。
        std::uint32_t slot_ea = 0;
        std::uint32_t import_index = 0;
        bool import_hit = false;
        // ★ A（2026-11-30）：寄存器来源。`mov r32,[槽]`（中间无写 r）之后的 `call r` 由
        //   `analyzeStructure` 的 must 格记进 `structure_.import_call_sites`（键 = **站点 EA**）。
        //   命中 ⇒ 用**同一个**发射块，但发 `@lift_shim_reg`（多带 `regv` 当回退目标）。
        bool reg_hit = false;
        if (structure_.enable_shim_import) {
            if (absoluteSlotEa(op, &slot_ea)) {
                const auto it = structure_.import_slots.find(slot_ea);
                if (it != structure_.import_slots.end()) {
                    import_index = it->second;
                    import_hit = true;
                }
            } else if (op.kind == OpKind::Reg) {
                const auto it = structure_.import_call_sites.find(in.ea);
                if (it != structure_.import_call_sites.end()) {
                    import_index = it->second.first;
                    slot_ea = it->second.second;
                    import_hit = true;
                    reg_hit = true;
                }
            }
        }
        std::string dyn;
        // ★ 寄存器来源要**值**（`regv` 既是闸门输入也是回退目标）；绝对槽直呼不读槽。
        //   读必须在 `pushValue` 之前（与今天同序：`call [esp+x]` 依赖压栈前的 ESP）。
        if (!import_hit || reg_hit) dyn = readValue(op);
        pushValue(i32c(ret));
        recordExitMaskIfStats();
        flushRegs();  // 块出口（E2/S2）：`pushValue` 刚改过 ESP ⇒ 必须在宿主调用 / `ret` 之前写回 `%st`
        // ★ 脚本 VM 的 3 个派发点：在宿主调用**之前**注入一次钩子（见 `aot_hook_ea.h`）。
        //   ★ B2′：**两条分支都发**（直呼 / `lift_dyn`），位置与条件不变 ⇒ 钩子不会因为直呼而静默失效。
        if (isScriptDispatchEa(in.ea)) {
            add("call void @lift_instr_hook(ptr %cpu)");
            stats_->used_instr_hook = true;
            ++stats_->s7_instr_hook_sites;
        }
        if (import_hit) {
            // ★ B2′ / A：一条直呼。参数里的 `import_index` 是 `PeImage::imports` 下标，`slot_ea` 是那个
            //   IAT 槽（闸门要读它）。续接仍用**既有** `emitCallReturnCheck`（判据一个字没改）：
            //   宿主返回 resume EA ⇒ 本帧继续；返回桩 EA / 槽值 / `regv` ⇒ `ret i32` 交回 trampoline 裁决。
            //   ★ A 的寄存器来源：多发一个 `regv`（`dyn`）当**回退目标** —— 闸门只在
            //     `regv == rd32(slot_ea) == def->stub_ea` 时直呼；否则宿主 `lift_shim_reg` 转 `lift_dyn`。
            const std::string r = tmp();
            // ★ direct-clock（2026-11-30）：A 站点表里 `ClockMs` 子集的站点再多一档 ——
            //   helper 命中且 `clockMsShimFastAllowed` 时**执行既有快叶子**并返回 resume EA
            //   （同一宿主帧继续）；否则返回 stub 交回 trampoline（原分支语义一行不丢）。
            const bool clock_direct_hit =
                reg_hit && structure_.clock_direct_sites.count(in.ea) != 0;
            // ★ Peek direct（2026-11-30）：**绝对槽**站点里 `fastShimFor == PeekDirect` 的那个导入
            //   （集合键 = `PeImage::imports` 下标）。helper 命中且 `peekShimFastAllowed` 时执行既有
            //   叶子 `liftPeekShimFast` 并返回 resume EA（同一宿主帧继续）；否则返回 stub 交回
            //   trampoline（原分支语义一行不丢）。`reg_hit` 与绝对槽互斥 ⇒ 只可能在 else 侧出现。
            const bool peek_direct_hit =
                !reg_hit && structure_.peek_direct_imports.count(import_index) != 0;
            if (peek_direct_hit) {
                add(r + " = call i32 @lift_peek_direct(i32 " + i32c(import_index) + ", i32 " +
                    i32c(slot_ea) + ", ptr %cpu)");
                stats_->used_lift_peek_direct = true;
                ++stats_->s7_call_peek_direct;
            } else if (clock_direct_hit) {
                add(r + " = call i32 @lift_clock_ms_direct(i32 " + i32c(import_index) + ", i32 " +
                    i32c(slot_ea) + ", i32 " + dyn + ", ptr %cpu)");
                stats_->used_lift_clock_ms_direct = true;
                ++stats_->s7_call_clock_direct;
            } else if (reg_hit) {
                add(r + " = call i32 @lift_shim_reg(i32 " + i32c(import_index) + ", i32 " +
                    i32c(slot_ea) + ", i32 " + dyn + ", ptr %cpu)");
                stats_->used_lift_shim_reg = true;
                ++stats_->s7_call_import_reg;
            } else {
                add(r + " = call i32 @lift_shim_import(i32 " + i32c(import_index) + ", i32 " +
                    i32c(slot_ea) + ", ptr %cpu)");
                stats_->used_lift_shim_import = true;
                ++stats_->s7_call_import;
            }
            emitCallReturnCheck(r, ret);
            return;
        }
        // ★ D3（2026-11-24）：这里是**普通 `call`**，⛔ 不是 `tail call`。
        //   理由（判据，不是风格）：`%r` 紧接着被 `emitCallReturnCheck` 的 `icmp` 使用 ⇒ 该点
        //   **不在尾位置**；`tail` 标记会让 IR 的"这个调用点没有 caller 帧"读法的前提不成立
        //   （D53 判据 4 与 D4 放宽的论证都建立在这件事上）。旧标记是错的，已撤回。
        //   ⛔ 不要动 `lift_dyn` **内部**的 `return fn(...)`（那才是真尾调用，见 lift_abi.cpp）。
        const std::string r = tmp();
        add(r + " = call i32 @lift_dyn(ptr %cpu, i32 " + dyn + ")");
        stats_->used_lift_dyn = true;
        ++stats_->s7_call_lift_dyn;
        // `lift_dyn` 内部的 `return fn(cpu, mem, ea)` 是真尾调用（P1a：入口自派生 `%st`）⇒ 目标正常 `ret` 时
        // `%r` 就是 resume EA（判据与宿主 `call` 完全相同）；而**本调用点**有 caller 帧，
        // 所以 `%r != resume` 的兜底 `ret i32 %r` 仍然是"原样上抛"。
        emitCallReturnCheck(r, ret);
        return;
    }
    pushValue(i32c(ret));
    recordExitMaskIfStats();
    flushRegs();  // 块出口（E2/S2）：`pushValue` 刚改过 ESP ⇒ 必须在宿主调用 / `ret` 之前写回 `%st`
    const std::uint32_t target = genBranchTarget(in);
    // ---- 静态目标 ----
    // 宿主 `call` 的条件（D53 + 传递闭包）：caller 可结构化、目标不是 shim 桩、不是钩子点、
    // 且目标的单元根也可结构化。⚠ 这些条件对"结构化 caller"是**由判据保证**的（`analyzeStructure`
    // 已经要求所有静态 callee 都可结构化）；写成显式判断是为了让发射器的形状**自证**。
    const std::uint32_t owner = ownerOf(target);
    // ★ `--host-call-nonstruct`（CMake `LIFT_AOT_HOST_CALL_NONSTRUCT`，缺省 OFF）：只把 **caller 侧**
    //   判据从 `selfStructured()` 放宽成 `selfStructured() || structure_.host_call_nonstruct`。
    //   其余条件（A 目标不是 shim/钩子、B callee 的单元根可结构化、owner != 0）**一个字不改**：
    //   它们才是宿主 call 的局部语义判据（分析单 `.tmp/aot/hostcall-gate.md` 的 A–E）。
    //   caller 的 `selfStructured()` 只决定本单元自己的 `ret` 能否按宿主返回约定收口；
    //   `emitCallReturnCheck` 的 `%r == resume` continuation 本来就不看它（间接 call 同用一套）。
    const bool host_caller_ok = selfStructured() || structure_.host_call_nonstruct;
    if (host_caller_ok && !inShimPage(target) && !mustDispatchAt(target) && owner != 0 &&
        structuredRoot(owner)) {
        const std::string callee = uCallCallee(owner, target);
        if (failed_) return;
        const std::string r = tmp();
        add(r + " = call i32 @" + callee + "(ptr %cpu, ptr %mem, i32 " +
            i32c(target) + ")");
        ++stats_->s7_call_host;
        // ★ 读数：本开关**新增**的宿主 call 站点（caller 本来非结构化）。OFF 档不可能进这里。
        if (!selfStructured()) ++stats_->host_call_nonstruct_sites;
        emitCallReturnCheck(r, ret);
        return;
    }
    // ---- 其余：保持今天的语义（`ret i32 <目标>` 交回 trampoline）----
    if (inShimPage(target)) ++stats_->s7_call_shim;
    else ++stats_->s7_call_dispatch;
    add("ret i32 " + i32c(target));
}

void FnEmit::emitJcc(const Insn& in) {
    const std::uint32_t target = genBranchTarget(in);
    const std::uint32_t fall = in.ea + in.length;
    if (target == fall) {
        // 退化 jcc（§2.4 情形 8）：不读 flags，走既有的 emitEdge 分支。
        emitEdge(target);
        return;
    }
    // ★ S3-b：能融合 ⇒ 一条 icmp（不产生任何 flag 位）；否则逐位惰性读。
    const std::string cond = condForReader(in.cc, /*kind=*/0);
    // ★ 块出口（E2/S2）：两个后继块都以 `%st` 为输入。`--gpr-live-flush` 下只写
    //   `live_in(两臂)` 并集的槽（= 只跳过**两臂都死**的槽）；任一臂不可过滤 ⇒ 全量。
    //   块尾的 `blockExitGprMask` 已经按同一掩码写过一次 ⇒ 这里通常是空操作。
    flushBlockExit({target, fall}, gprFlushMaskForJcc(target, fall));
    // ★ D2（2026-11-24）：两个臂**各自**判"要不要走尾巴调用"——形态 / 参数 / 返回值与静态 `jmp`
    //   完全相同（`emitTailCallTo`：`%r = tail call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 <目标 EA>)`
    //   + `ret i32 %r`），判据见 `tailCallEdge`。为什么可以：guest `jcc` 的"跳成功"与 `jmp` 是同
    //   一件事（`eip := 目标`，不压返回地址）⇒ 尾巴调用后目标最终 `ret i32` 回到我们的 caller，
    //   就是 trampoline 下一步要做的那件事；跳失败那一支（`fall`）同理。
    //   ⚠ 每个走尾巴调用的臂要**自己一个块**（`br` 只能带 label）⇒ IR 体积 +1 块 / 臂。
    const bool tail_hi = tailCallEdge(target);
    const bool tail_lo = tailCallEdge(fall);
    // ★ P2b-3 / M1：闭包 mode 的**出口臂**就地发 `bb_exit_<EA>_<n>`（HANDOFF 用**分支点当刻**的缓存）。
    //   ⛔ 不再 `exit_ea_.insert` 后统一在函数尾发（那读到的是最后一个块的缓存；review M1 的 `%t128`）。
    if (dabi_closure_) {
        struct ClosureExitSite {
            std::uint32_t ea = 0;
            std::string label;
            bool tail = false;  // ★ S2：可转 ⇒ `bb_tail_`；保留 HANDOFF ⇒ `bb_exit_`
        };
        std::vector<ClosureExitSite> exits;
        auto labelForArm = [&](std::uint32_t ea) -> std::string {
            if (localBlockEdge(ea)) return "%bb_" + hexEa(ea);
            if (protoExitTarget(ea)) {
                const bool tail = protoTailConvertible(ea);
                const std::string lab = std::string(tail ? "bb_tail_" : "bb_exit_") + hexEa(ea) + "_" +
                                        std::to_string(closure_exit_id_++);
                exits.push_back(ClosureExitSite{ea, lab, tail});
                return "%" + lab;
            }
            fail("proto-dabi v1: non-local closure branch target 0x" + hexEa(ea) + " is not an exit EA");
            return "%bb_bad";
        };
        const std::string lt = labelForArm(target);
        const std::string lf = labelForArm(fall);
        // 内部臂的边源 label = 当前 `bb_<pred>`（phi incoming 要用）；出口臂没有 phi，记了也无害。
        noteGuestEdge(target);
        noteGuestEdge(fall);
        add("br i1 " + cond + ", label " + lt + ", label " + lf);
        for (const ClosureExitSite& x : exits) {
            put(x.label + ":\n");
            // ★ S2：可转臂走同帧真转移；环闸口内 / 不可转臂保持 HANDOFF（环上站点由
            //   `tryProtoTailTransfer` 发 CycleKeep，标签仍是 `bb_exit_`）。
            if (tryProtoTailTransfer(x.ea, /*jcc_bucket=*/true)) continue;
            if (x.tail) {
                fail("proto-dabi tail: eligible closure branch target 0x" + hexEa(x.ea) +
                     " could not tail-transfer");
                return;
            }
            emitProtoHandoff(x.ea, mustDispatchAt(x.ea) ? HandoffKind::Hook : HandoffKind::Other);
        }
        return;
    }
    if (!tail_hi && !tail_lo) {
        noteGuestEdge(target);
        noteGuestEdge(fall);
        add("br i1 " + cond + ", label " + labelFor(target) + ", label " + labelFor(fall));
        return;
    }
    const std::string id = std::to_string(label_id_++);
    if (!tail_hi) noteGuestEdge(target);  // 非尾巴调用的那一臂仍是 `%bb_<target>`
    if (!tail_lo) noteGuestEdge(fall);
    const std::string l_hi = tail_hi ? "%s7_jc_" + id + "_hi" : labelFor(target);
    const std::string l_lo = tail_lo ? "%s7_jc_" + id + "_lo" : labelFor(fall);
    add("br i1 " + cond + ", label " + l_hi + ", label " + l_lo);
    // ⚠ 两个尾巴块都发在 `br` **之后**：`emitJcc` 是块的最后一条（`emitBlock` 调完就 `return`）
    //   ⇒ 不会把后续指令发进这两个块（与 `emitCallReturnCheck` 的 `s7_ok_/s7_esc_` 同一手法）。
    if (tail_hi) {
        put("s7_jc_" + id + "_hi:\n");
        emitTailCallTo(ownerOf(target), target);
        ++stats_->s7_jcc_tail;
    }
    if (tail_lo) {
        put("s7_jc_" + id + "_lo:\n");
        emitTailCallTo(ownerOf(fall), fall);
        ++stats_->s7_jcc_tail;
    }
}

void FnEmit::emitRet(const Insn& in) {
    // ★ S7：形状**一个字都没改** —— `ret i32 <弹出的 guest EA>` 在 LLVM 里就是**宿主 `ret`**。
    //   区别只在"谁调用了这个函数"：可结构化单元用宿主 `call` 进来（caller 的 continuation 由
    //   `emitCallReturnCheck` 按 `%r == resume` 判），非结构化单元仍由 trampoline 派发进来。
    //   ⇒ "宿主 `ret` 与 guest 栈上那个返回 EA 一一对应"这件事由 call 站点的判据**当场核对**，
    //   ⛔ 不靠静态假设（任何对不上都退化成"原样上抛给派发器"，语义等价）。
    if (selfStructured()) ++stats_->s7_ret_host;
    else ++stats_->s7_ret_dispatch;
    const std::string ret = popValue();
    if (in.op0().kind == OpKind::Imm) {
        const std::uint32_t imm = static_cast<std::uint32_t>(in.op0().imm) & 0xFFFFu;
        if (imm != 0) storeReg(4, bin("add", "i32", loadReg(4), i32c(imm)));
    }
    recordExitMaskIfStats();
    if (dabi_) {
        // P2a：D 函数出口 —— 10 store（8 GPR + eflags + eip）+ `%GuestRet`。
        //   ⛔ 不再 `flushRegs()`：那次只会写 dirty 槽、且不写 eflags/eip。
        dabiCommitAndReturn(ret);
        return;
    }
    flushRegs();  // 块出口（E2/S2）：弹出的返回地址 + `esp += 4 [+ imm]` 都要先写回 `%st`
    add("ret i32 " + ret);
}

void FnEmit::emitTerminator(const Insn& in) {
    switch (in.op) {
        case Op::Call: emitCall(in); break;
        case Op::Jcc: emitJcc(in); break;
        case Op::Ret: emitRet(in); break;
        case Op::Jmp: {
            const Operand& op = in.op0();
            if (dabi_ && op.kind != OpKind::Imm) {
                // ★ 间接 `jmp`（`jmp reg` / `jmp [mem]` / 跳表）：目标运行期才知道 ⇒ D 体**已有的动态
                //   HANDOFF 形状**（与动态 `call reg/mem` 同一个出口，`HandoffKind::Dyn`）：
                //   9 槽 + eip = 运行期 target 提交 canonical，返回 `{0x40000000, target}`，本帧放弃；
                //   宿主派发循环从 target 继续。target 仍必须是派发表入口或 shim 桩，否则 trampoline
                //   响亮停（与 U 路径 `lift_dyn` miss 同档）。
                //   ⚠ 静态判据不挡它：`dabiUnsupportedReason` / `protoDabiNeedsCpuReason` 都不看
                //   `Op::Jmp` —— 以前挡住 computed jump 的就是这里这条 `fail`（探针把它记成 skip）。
                const std::string target = readValue(op);
                // ★ B（2026-12-14）：S1 跳表 + devirt 命中（case 全可直连）⇒ 函数内 `switch`：
                //   local case 直接进 `%bb_<item>`（留在 D 体，不再回 trampoline → U 旧体），
                //   default（非 local 表项 / 越界）仍走 A 的**动态 HANDOFF**（同一份 target SSA）。
                //   每条 case 调 `noteGuestEdge`：目标块 `emitProtoPhi` 用实际 IR 源 label 拼 incoming。
                if (const std::vector<std::uint32_t>* cases = protoDevirtCases(in.ea)) {
                    const std::string id = std::to_string(label_id_++);
                    add("switch i32 " + target + ", label %pd_jmptab_fb_" + id + " [");
                    for (const std::uint32_t item : *cases) {
                        add("i32 " + i32c(item) + ", label %bb_" + hexEa(item));
                        noteGuestEdge(item);
                    }
                    put("  ]\n");
                    put("\npd_jmptab_fb_" + id + ":\n");
                    emitProtoHandoff(target, HandoffKind::Dyn);
                    break;
                }
                emitProtoHandoff(target, HandoffKind::Dyn);
                break;
            }
            if (op.kind != OpKind::Imm) {
                // 间接 `jmp`：目标运行期才知道 ⇒ `lift_dyn` 尾调用（⛔ 不回宿主主循环）。
                const std::string target = readValue(op);
                if (!structure_.enabled) {
                    // `--no-s7`：回到 D55 之前的形状（目标 EA 交回 trampoline）
                    add("ret i32 " + target);
                    ++stats_->s7_jmp_dispatch;
                    break;
                }
                // ★ P0：**跳表 devirt** —— 站点命中一条 S1 识别出的表，且表里的 local case
                //   （= 已并回本 owner 分量的 case 块）全部在 `comp_.blocks` 里 ⇒ 发函数内
                //   `switch`。默认边仍走 `@lift_dyn`：表项里那些"真函数入口 / 未合并"的项
                //   与今天**逐位相同**，`--gpr-ssa` / flags 也照旧（间接 jmp 的块出口 mask=0xFF、
                //   flags escape ALL，见 `emitBlock` / `blockExitGprMask`）。
                {
                    const auto jt = structure_.jmptab_devirt.find(in.ea);
                    if (jt != structure_.jmptab_devirt.end() && !jt->second.empty()) {
                        bool all_local = true;
                        for (const std::uint32_t item : jt->second) {
                            if (comp_.blocks.count(item) == 0) {
                                all_local = false;
                                break;
                            }
                        }
                        if (all_local) {
                            const std::string id = std::to_string(label_id_++);
                            add("switch i32 " + target + ", label %jmptab_fb_" + id + " [");
                            for (const std::uint32_t item : jt->second) {
                                add("i32 " + i32c(item) + ", label %bb_" + hexEa(item));
                            }
                            put("  ]\n");
                            put("\njmptab_fb_" + id + ":\n");
                            const std::string r = tmp();
                            add(r + " = tail call i32 @lift_dyn(ptr %cpu, i32 " + target + ")");
                            add("ret i32 " + r);
                            stats_->used_lift_dyn = true;
                            ++stats_->s7_jmp_lift_dyn;
                            ++stats_->s7_tail_calls;
                            ++stats_->jmptab_devirt_sites;
                            stats_->jmptab_devirt_cases += jt->second.size();
                            break;
                        }
                        ++stats_->jmptab_devirt_fallback;
                    }
                }
                const std::string r = tmp();
                add(r + " = tail call i32 @lift_dyn(ptr %cpu, i32 " + target + ")");
                add("ret i32 " + r);
                stats_->used_lift_dyn = true;
                ++stats_->s7_jmp_lift_dyn;
                ++stats_->s7_tail_calls;
                break;
            }
            const std::uint32_t target = genBranchTarget(in);
            if (comp_.blocks.count(target) != 0 && !mustDispatchAt(target)) {
                // 单元内 ⇒ `br`（今天的形状；块入口标签唯一）
                // ★ `--gpr-live-flush`：内部 `br` 只写 `live_in(target)` 里的槽。
                flushBlockExit({target}, gprFlushMaskForEdge(target));
                noteGuestEdge(target);
                add("br label %bb_" + hexEa(target));
                break;
            }
            if (mustDispatchAt(target)) {
                // ★ P3.5：D 体 ⇒ HANDOFF（钩子点必须经过一次派发，语义由 HANDOFF 的 status 表达）。
                if (dabi_) {
                    emitProtoHandoff(target, HandoffKind::Hook);
                    break;
                }
                // 钩子 EA：必须经过一次派发（trampoline 在那里跑钩子后再派发回来）
                flushRegs();
                add("ret i32 " + i32c(target));
                ++stats_->s7_jmp_dispatch;
                break;
            }
            if (dabi_closure_) {
                // ★ S2：D 体静态跨分量 `jmp` 与 jcc 臂同一形状（jmp 不压栈）。
                if (tryProtoTailTransfer(target, /*jcc_bucket=*/false)) break;
                emitProtoHandoff(target, HandoffKind::Other);
                break;
            }
            const std::uint32_t owner = ownerOf(target);
            if (selfStructured() && owner != 0 && structuredRoot(owner)) {
                // 跨函数 `jmp` ⇒ **尾巴调用**（不新增 guest 栈帧，也不多一次派发）
                emitTailCallTo(owner, target);
                ++stats_->s7_jmp_tail;
                break;
            }
            // 目标运行期才知道 / 不可结构化 ⇒ `ret i32 <目标>` 也是块出口（E2/S2：先写回缓存）。
            // ★ P3.5：D 体 ⇒ HANDOFF（老形状是 `flushRegs + ret i32`，D 体里非法）。
            if (dabi_) {
                emitProtoHandoff(target, HandoffKind::Other);
                break;
            }
            flushRegs();
            add("ret i32 " + i32c(target));
            ++stats_->s7_jmp_dispatch;
            break;
        }
        default: emitTrap(in, "控制流指令本轮不支持");
    }
}

void FnEmit::emitTrap(const Insn& in, const char* reason) {
    add("; unsupported @ " + hexEa(in.ea) + " (" + (in.mnemonic ? in.mnemonic : "?") + ") — " + reason);
    add("call void @llvm.trap()");
    add("unreachable");
    ++stats_->traps_unsupported;
    unsupported_->push_back(GenUnsupported{in.ea, opName(in.op), reason});
    trapped_ = true;  // ⛔ 之后不许再发指令（P5：`unreachable` 后面跟指令 = 非法 IR）
}

// ---------------------------------------------------------------------------------------
// 指令计数（D2）与**生成期支持性检查**（A 部分：单指令宿主原语 `lift_one` 已拆除）
// ---------------------------------------------------------------------------------------
void FnEmit::flushTick() {
    if (pending_ticks_ <= 0) return;
    if (dabi_) {
        // P2a：D 函数只认 `%host` ⇒ tick 走 runtime 的 `@lift_tick_host`（它用
        // `ProtoHost.cpu` 加 `insns`，⛔ 不把 `1664` 写回 `.ll`）。
        // ⛔ 不置 `stats_->used_tick`：那会给**每一份** split 都加一条 `@lift_tick` declare，
        //   让未切中的 part 也变（本原型的隔离判据是"只有命中 component 的 part 变"）。
        add("call void @lift_tick_host(ptr %host, i32 " + std::to_string(pending_ticks_) + ")");
        ++stats_->tick_call_sites;
        pending_ticks_ = 0;
        return;
    }
    if (ir_target_.tick_inline) {
        // ★ 2026-12-09（P2a）：内联 `cpu.insns += n`（与 `lift_tick` 的 `+=` 逐位相同，含回绕）。
        //   · 宽度必须是 i64：`X86::insns` 是 `std::uint64_t`（`lift_abi.cpp` 的 static_assert 钉住）；
        //     写成 i32 会把高 32 位写坏。
        //   · 三条语句 / 站点（GEP 已在 `run()` 的 entry 里发过一条，全函数复用）。
        //   · `pending_ticks_` 的归零点不变（不发完就归零 = 重复加）。
        const std::string v = tmp();
        add(v + " = load i64, ptr " + insns_ptr_ + ", align 8");
        const std::string v2 = tmp();
        add(v2 + " = add i64 " + v + ", " + std::to_string(pending_ticks_));
        add("store i64 " + v2 + ", ptr " + insns_ptr_ + ", align 8");
        ++stats_->tick_inline_sites;
    } else {
        add("call void @lift_tick(ptr %cpu, i32 " + std::to_string(pending_ticks_) + ")");
        stats_->used_tick = true;  // 只有 call 路径需要 `declare void @lift_tick`
        ++stats_->tick_call_sites;
    }
    pending_ticks_ = 0;
}

// ★ 2026-12-04（REQ-01M90KQJEGZ32MG7AAQG0BEDW3 的 A 部分）：不 inline 的形态**不再**退到
//   单指令宿主原语（`@lift_one` 已从生成物里消失）。`unsupportedReasonOf()` 非空 ⇒ 生成期硬失败：
//   点名原因 + `lift-gen` exit 1（产物不落盘）。⛔ 不要把它降级成"发一条 llvm.trap 继续生成"：
//   那会让"某个形态悄悄没有发射器"变成运行期才发现的坑。
bool FnEmit::checkSupported(const Insn& in) {
    const char* why = unsupportedReasonOf(in);
    if (why == nullptr) return true;
    fail(why);
    trapped_ = true;  // 本块就地收尾；`emitBodies` 见到 `failed_` 即返回 false
    return false;
}

// ★ C2 原子闸（inline）。判据 = `guestAtomicKindOf`（`runtime/guest_atomic.h`，**唯一一份**）：
//   主线程 / 音频 feeder 放行；其余执行流（winmm 第二上下文）**在 RMW 之前**停。
//   · U / 旧体：跳到函数尾的 `lift_stop(…, kLiftStopAtomic)` 冷块（`halt_labels_` 由 run() 收口）。
//   · C2-4 D closure：失败臂走 C2-3 的 inline `emitProtoHaltExit(..., kLiftStopAtomic)`（不提交
//     `fault_commit`、D 不 push `halt_labels_`）；成功臂继续既有 RMW 发射器。冷块要写**当前**
//     EFLAGS ⇒ 分支前 `materialize(kAllBits)`，D 发射的活性表把原子站点视为"读全部 6 位"。
//   两种形状都读 `HostCtx.cpu`（活 `X86`）的 `guest_thread_is_main` / `audio_feeder`：
//   这两个 bool 在 `HostCtx.state` 40 B 活镜像之外，只能经 `cpuGep` 读活 `X86`。
//   ⛔ 不要改成宿主调用：那会新增 declare + 每站点 flush，而且把"命中原子形态"这件事从 IR 里抹掉。
//   形状：2×load i8（`%cpu` 的两个 bool）→ or → icmp eq 0 → br halt/ok；ok 块就是 RMW 本体。
void FnEmit::emitAtomicGate(const Insn& in) {
    const std::string main8 = tmp();
    add(main8 + " = load i8, ptr " + cpuGep(x87l::kGuestThreadIsMain) + ", align 1");
    const std::string feeder8 = tmp();
    add(feeder8 + " = load i8, ptr " + cpuGep(x87l::kAudioFeeder) + ", align 1");
    const std::string either = tmp();
    add(either + " = or i8 " + main8 + ", " + feeder8);
    const std::string bad = tmp();
    add(bad + " = icmp eq i8 " + either + ", 0");
    const std::string id = std::to_string(label_id_++);
    const std::string ok_label = "ag_ok_" + id;
    const std::string halt_label = "ag_halt_" + id;
    add("; atomic @ " + hexEa(in.ea) + " (" + (in.mnemonic ? in.mnemonic : "?") + " / " + opName(in.op) +
        ") — inline RMW + C2 闸（winmm 第二上下文 ⇒ 响亮停）");
    if (dabi_closure_) {
        // ★ C2-4：失败冷块写当前 9 槽/EFLAGS。flags 槽是 lazy 的（`loadReg(8)` 只拿 base）⇒ 先物化。
        //   D-only 活性表把原子站点视为读全部 6 位；`allow_poison` 只给仍用原表的分类探针兜底。
        materialize(kAllBits, /*allow_poison=*/true);
        // ★ C2-4：冷块在 branch 之后的子块里，而 `stGep` / `loadReg` 是**块内缓存**；不先 spill 的话
        //   冷块里新建的 `%st` GEP 会被正常臂继续使用（不支配 ⇒ `opt -passes=verify` 红）。
        //   分支前 9 槽全量落 canonical（当前 SSA 值），冷块复用同一批 GEP / 当前值；正常臂继续 RMW。
        spillAllRegsToCanonical();
    }
    add("br i1 " + bad + ", label %" + halt_label + ", label %" + ok_label);
    if (dabi_closure_) {
        // ★ C2-4：失败臂在 RMW **之前**的 D halt 冷块（`@lift_proto_stop` + 当前 9 槽/eip + status 1）；
        //   不提交 `fault_commit`（atomic 不是 x86 fault），D 不 push `halt_labels_`。
        emitProtoHaltExit(halt_label, in.ea, static_cast<std::uint32_t>(::kLiftStopAtomic));
        put(ok_label + ":\n");
    } else {
        put(ok_label + ":\n");
        halt_labels_.push_back(HaltSite{halt_label, in.ea, static_cast<std::uint32_t>(::kLiftStopAtomic)});
    }
    stats_->atomic_gate_sites++;
}

// ---------------------------------------------------------------------------------------
// 本轮不支持的判定（父级裁定 + 本单的 (L) 缺口，都是**响亮**路）
// ---------------------------------------------------------------------------------------
// 这条指令能不能 inline（**唯一一份**在文件上半部分：`unsupportedReasonOf`）。这里只转发。
const char* FnEmit::unsupportedReason(const Insn& in) const { return unsupportedReasonOf(in); }

// ---------------------------------------------------------------------------------------
// 单条指令
// ---------------------------------------------------------------------------------------
void FnEmit::emitAlu(const Insn& in) {
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const std::string a = readValue(in.op0());
    const std::string b = readValue(in.op1());
    // ★ S3-a 的统一三段式：`w` = 这条写哪些位、`mask` = 其中**要真的算出来**的位（S3-c：按活性收窄）。
    //   `w \ mask` 的位是死位 ⇒ `beginFlagWrite` 把它们 kill（⛔ 不许留旧 Value）。
    //   `mask == 0` ⇒ 生产者一条语句都不发（"死写 = 0 语句"就是这里）。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t mask = wrMaskAt(cur_index_);
    switch (in.op) {
        case Op::Add: {
            const std::string r = bin("add", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverAddBits(mask, a, b, r, size, /*with_carry=*/false);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Adc: {
            // CF 是**输入**（先读后写）：必须在 beginFlagWrite 之前读它。
            const std::string cin = select1(readBit(kBitCf), "i32", "1", "0");
            const std::string r = bin("add", "i32", bin("add", "i32", a, b), cin);
            beginFlagWrite(w, mask);
            deliverAddBits(mask, a, b, r, size, /*with_carry=*/true);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Sub: {
            const std::string r = bin("sub", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverSubBits(mask, a, b, r, size, /*with_borrow=*/false);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Sbb: {
            const std::string borrow = select1(readBit(kBitCf), "i32", "1", "0");
            const std::string r = bin("sub", "i32", bin("sub", "i32", a, b), borrow);
            beginFlagWrite(w, mask);
            deliverSubBits(mask, a, b, r, size, /*with_borrow=*/true);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Cmp: {
            const std::string r = bin("sub", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverSubBits(mask, a, b, r, size, /*with_borrow=*/false);
            // ★ S3-b：记下**当刻**的操作数（后续写寄存器不影响它；任何六位写者会作废这条记录）。
            cmp_ops_ = CmpOps{in.op, a, b, r, size};
            return;
        }
        case Op::Test: {
            const std::string r = bin("and", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverLogicBits(mask, r, size);
            cmp_ops_ = CmpOps{in.op, a, b, r, size};
            return;
        }
        case Op::And: {
            const std::string r = bin("and", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverLogicBits(mask, r, size);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Or: {
            const std::string r = bin("or", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverLogicBits(mask, r, size);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Xor: {
            const std::string r = bin("xor", "i32", a, b);
            beginFlagWrite(w, mask);
            deliverLogicBits(mask, r, size);
            writeDest(in.op0(), r);
            return;
        }
        default: emitTrap(in, "算逻族未实现的 op");
    }
}

void FnEmit::emitIncDec(const Insn& in) {
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const std::string a = readValue(in.op0());
    const std::string r = in.op == Op::Inc ? bin("add", "i32", a, "1") : bin("sub", "i32", a, "1");
    // ★ 第 9 行：`inc/dec` **不写 CF**（`exec_integer.cpp:502-508` 的 saved_cf）。
    //   ⇒ CF 既不出现在 W 里、也不 kill：它必须保持原来的 FromBase/Value（这里 = base）。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t mask = wrMaskAt(cur_index_);
    beginFlagWrite(w, mask);
    if (in.op == Op::Inc) deliverAddBits(mask, a, "1", r, size, /*with_carry=*/false);
    else deliverSubBits(mask, a, "1", r, size, /*with_borrow=*/false);
    writeDest(in.op0(), r);
}

// 移位：**立即数计数**（编译期展开，本函数）与**寄存器计数**（运行期，`emitShiftReg`）两条路。
// 语义逐行照 `doShift`（`exec_integer.cpp:65-155`）。
void FnEmit::emitShift(const Insn& in) {
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const unsigned bits = bitsOfSize(size);
    const std::uint32_t mask = maskOfSize(size);
    const std::uint32_t sign = signOfSize(size);
    if (in.op1().kind != OpKind::Imm) {
        emitShiftReg(in);
        return;
    }
    const std::uint8_t c = static_cast<std::uint8_t>(static_cast<std::uint32_t>(in.op1().imm) & 0x1Fu);
    if (c == 0) return;  // 计数 0：什么都不改（含 flags）
    const std::string a = readValue(in.op0());
    // ★ S3-c：按活性只算**要交付**的位（`fmask ⊆ W`）；`W \ fmask` 的位是死位 ⇒ `beginFlagWrite` kill。
    //   `of` 的公式里有两条要用 `cf`（Shl / Rol）⇒ 那种情形即使不交付 CF 也要把它的值算出来。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t fmask = wrMaskAt(cur_index_);
    const bool need_cf = (fmask & (1u << kBitCf)) != 0;
    const bool need_of = (fmask & (1u << kBitOf)) != 0;

    std::string r;
    std::string cf;      // 空 = 常量 false
    std::string of;      // 空 = **保留** OF（Shr c>1）；非空 = 替换为这个 i1
    switch (in.op) {
        case Op::Shl:
            if (c < bits) {
                r = andv(bin("shl", "i32", a, i32c(c)), mask);
                if (need_cf || need_of)
                    cf = bin("icmp ne", "i32",
                             andv(bin("lshr", "i32", a, i32c(bits - c)), 1u), "0");
            } else {
                r = "0";
                if (c == bits && (need_cf || need_of))
                    cf = bin("icmp ne", "i32", andv(a, 1u), "0");
            }
            // OF = MSB(result) != CF（`doShift:85` 无条件替换）
            if (need_of) {
                const std::string msb = bin("icmp ne", "i32", andv(r, sign), "0");
                if (cf.empty()) of = msb;
                else of = bin1("xor", msb, cf);
            }
            break;
        case Op::Shr:
            if (c < bits) {
                r = andv(bin("lshr", "i32", a, i32c(c)), mask);
                if (need_cf)
                    cf = bin("icmp ne", "i32",
                             andv(bin("lshr", "i32", a, i32c(c - 1)), 1u), "0");
            } else {
                r = "0";
                if (c == bits && need_cf) cf = bin("icmp ne", "i32", andv(a, sign), "0");
            }
            // ★ `shr imm c>1`：OF 是**读-改-写**（`:95`）⇒ 不在 W 里，`of` 留空、不交付
            //   ⇒ 物化不会碰它，base 的旧 OF 原样保留。
            if (c == 1 && need_of) of = bin("icmp ne", "i32", andv(a, sign), "0");
            break;
        case Op::Sar: {
            std::string sa = a;
            if (size != 4) {
                const std::string shifted = bin("shl", "i32", a, i32c(32u - bits));
                sa = bin("ashr", "i32", shifted, i32c(32u - bits));
            }
            const unsigned sh = std::min<unsigned>(c, bits);
            if (need_cf)
                cf = bin("icmp ne", "i32", andv(bin("ashr", "i32", sa, i32c(sh - 1)), 1u), "0");
            r = andv(bin("ashr", "i32", sa, i32c(sh)), mask);
            if (need_of) of = "false";  // doShift 对 Sar 无条件 of = false
            break;
        }
        case Op::Rol: {
            // `exec_integer.cpp:105-111`：k = c % bits；r = (a<<k)|(a>>((bits-k)%bits))；
            //   CF = r&1；OF = MSB(r) != CF（**无条件**替换 OF）。
            const std::uint8_t k = static_cast<std::uint8_t>(c % bits);
            const std::uint8_t l = static_cast<std::uint8_t>((bits - k) % bits);
            r = andv(bin("or", "i32", bin("shl", "i32", a, i32c(k)),
                        bin("lshr", "i32", a, i32c(l))),
                     mask);
            if (need_cf || need_of) cf = bin("icmp ne", "i32", andv(r, 1u), "0");
            if (need_of) of = bin1("xor", bin("icmp ne", "i32", andv(r, sign), "0"), cf);
            break;
        }
        case Op::Ror: {
            // `exec_integer.cpp:112-118`：CF = MSB(r)；OF 是**读-改-写**（只在 c==1 时替换，
            //   `:116`）—— c!=1 时 W 里没有 OF（`flagsWriteMaskOf` 已收窄），这里也不交付。
            const std::uint8_t k = static_cast<std::uint8_t>(c % bits);
            const std::uint8_t l = static_cast<std::uint8_t>((bits - k) % bits);
            r = andv(bin("or", "i32", bin("lshr", "i32", a, i32c(k)),
                        bin("shl", "i32", a, i32c(l))),
                     mask);
            if (need_cf || need_of) cf = bin("icmp ne", "i32", andv(r, sign), "0");
            if (need_of && c == 1)
                of = bin1("xor", bin("icmp ne", "i32", andv(a, sign), "0"), cf);
            break;
        }
        case Op::Rcr: {
            // `exec_integer.cpp:131-142`：k = c % (bits+1)；把 (CF,a) 当成 bits+1 位的数右旋 k 位。
            const unsigned span = bits + 1;
            const std::uint8_t k = static_cast<std::uint8_t>(c % span);
            const std::string cfw = select1(readBit(kBitCf), "i64", i64c(1ull << bits), "0");
            const std::string a64 = tmp();
            add(a64 + " = zext i32 " + a + " to i64");
            const std::string wv = bin("or", "i64", cfw, a64);
            const std::string r64 = bin("or", "i64", bin("lshr", "i64", wv, i64c(k)),
                                        bin("shl", "i64", wv, i64c(span - k)));
            const std::string rsp = bin("and", "i64", r64, i64c((1ull << span) - 1ull));
            const std::string r32 = tmp();
            add(r32 + " = trunc i64 " + rsp + " to i32");
            r = andv(r32, mask);
            const std::string cfb = tmp();
            add(cfb + " = lshr i64 " + rsp + ", " + std::to_string(bits));
            cf = bin("icmp ne", "i64", bin("and", "i64", cfb, "1"), "0");
            if (need_of && c == 1)
                of = bin1("xor", bin("icmp ne", "i32", andv(a, sign), "0"),
                          bin("icmp ne", "i32", andv(r, sign), "0"));
            break;
        }
        default: emitTrap(in, "移位族未实现的 op"); return;
    }

    // ---- 写者（S3-a 三段式）：只交付 `fmask` 里那几位；`shr imm c>1` 的 OF 不写 ⇒ 保持 base 的旧值 ----
    beginFlagWrite(w, fmask);
    if ((fmask & (1u << kBitZf)) != 0) deliverBit(kBitZf, bin("icmp eq", "i32", r, "0"));
    if ((fmask & (1u << kBitSf)) != 0)
        deliverBit(kBitSf, bin("icmp ne", "i32", andv(r, sign), "0"));
    if ((fmask & (1u << kBitPf)) != 0) deliverBit(kBitPf, parity(r));
    if ((fmask & (1u << kBitCf)) != 0) deliverBit(kBitCf, cf.empty() ? std::string("false") : cf);
    if ((fmask & (1u << kBitOf)) != 0) deliverBit(kBitOf, of);  // 常量 `false`（sar）⇒ 零语句
    writeDest(in.op0(), r);
}

// ---------------------------------------------------------------------------------------
// 寄存器计数移位 / 循环移位（`shl/shr/sar/rol/ror r/m, CL`）
// ---------------------------------------------------------------------------------------
// ★ 语义真源 = 解释器 `doShift`（`src/runtime/exec_integer.cpp:65-155`），⛔ 不是 SDM：
//   · 计数 = `readReg(op1) & 0xFF` 再 `& 0x1F`（`shiftCount`，`:55-63`）—— 8/16/32 位操作数**一律 5 位**，
//     所以"计数 > 31"永远是**先掩码**再看（8/16 位操作数也可能掩码后 ≥ 宽度）；
//   · 计数 == 0 ⇒ 整条指令**什么都不改**（`:71` 的早退）：既不写 EFLAGS、也不写目的操作数；
//   · 只有 `shl/shr/sar` 写 ZF/SF/PF（`:148-152`）；`rol/ror` **只**写 CF/OF；AF 五个 op 都不写；
//   · `shl`/`rol` **无条件**替换 OF（`:85`/`:109`）；`sar` 无条件 `of = false`（`:102`）；
//     `shr`/`ror` **只在计数 == 1** 时替换 OF，计数 > 1 时 OF 原样保留（`:95`/`:116`）；
//   · 计数 ≥ 宽度时的 CF：`shl` 只有 c == bits 才是原 LSB、`shr` 只有 c == bits 才是原 MSB，其余为 0
//     （`:78-94`）；`sar` 的 CF 取"最后移出的那一位"（`:100`，宽度被 `min(c,bits)` 夹住）。
// ★ 为什么**无分支**（IR 里没有 `br`）：
//   · 计数是运行期值 ⇒ 用 `select` 表达"计数 0 / 计数 ≥ 宽度 / 计数 == 1"这三种运行期条件；
//     于是本函数**不必**拆基本块 ⇒ 不碰 `trapped_` / `label_id_` / `halt_labels_` 那套记账。
//   · ⚠ LLVM 里 `i32` 的位移量 ≥ 32 或 < 0 是 **poison**：所有运行期位移量进 `shl/lshr/ashr` **之前**
//     一律 `& 31`（`(bits-c)`、`(c-1)`、`(sh-1)`、`(bits-k)` 在各自条件不成立时本来是负数或正好 == 32）
//     ⇒ 生成物里连 poison 都不存在，不依赖"select 只传播被选中那一支"这条规则。
//   · 计数 == 0 时五个 op 都满足 `r == a`（恒等式：`a<<0`、`a>>0`、`asr(a,0)&mask`、
//     `rol/ror` 的 k==0 ⇒ `a|a`）⇒ 目的操作数**不必**再 select 一次（写回同值 ⇒ 观察不到），
//     只有 EFLAGS 需要 `select(计数 != 0, 新值, 旧值)`。
//   · ⛔ 目的操作数是**内存**时这里根本不会被调用（`unsupportedReason` 让它走 `lift_one`）：
//     计数 0 时解释器不写内存 ⇒ 生成器不能无条件发 `lift_note_write`。
void FnEmit::emitShiftReg(const Insn& in) {
    const bool is_rot = (in.op == Op::Rol || in.op == Op::Ror);
    if (in.op1().kind != OpKind::Reg) {
        emitTrap(in, "移位计数既不是立即数也不是寄存器");
        return;
    }
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const unsigned bits = bitsOfSize(size);
    const std::uint32_t mask = maskOfSize(size);
    const std::uint32_t sign = signOfSize(size);

    const std::string a = readValue(in.op0());
    // 照 `shiftCount`：`readReg(op1) & 0xFF` 再 `& 0x1F`。`readValue` 已按操作数宽度截断
    // （CL 是 8 位 ⇒ 已经是 `& 0xFF`）⇒ 这里只补 `& 0x1F`。
    const std::string c = andv(readValue(in.op1()), 0x1Fu);
    const std::string c_nz = bin("icmp ne", "i32", c, "0");
    // ★ S3-c：按活性收窄（`fmask ⊆ W`）。计数 0 的"整条不写"仍然用 `select(c_nz, 新, 旧)` 表达，
    //   但**死位**根本不该算：`W \ fmask` 由 `beginFlagWrite` kill，连旧值都不读（§2.5 的口径）。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t fmask = wrMaskAt(cur_index_);
    const bool need_cf = (fmask & (1u << kBitCf)) != 0;
    const bool need_of = (fmask & (1u << kBitOf)) != 0;
    const std::string c_lt = bin("icmp ult", "i32", c, i32c(bits));   // c < bits
    const std::string c_eq_bits = bin("icmp eq", "i32", c, i32c(bits));
    std::string msb_a;  // 惰性（只有 Shr/Ror 的 OF 用它）
    auto msbOfA = [&]() -> const std::string& {
        if (msb_a.empty()) msb_a = bin("icmp ne", "i32", andv(a, sign), "0");
        return msb_a;
    };

    std::string r;    // 结果（已按宽度截断）
    std::string cf;   // i1；空 = 常量 false
    std::string of;   // i1；空 = 常量 false（`sar`）；`shr`/`ror` 里 = **c == 1 时的新值**
                      //   （c == 0 / c > 1 保留旧值 —— 由组装段的 `select(c_eq_one, 新, 旧)` 表达）
    switch (in.op) {
        case Op::Shl: {
            // 计数 < 宽度：r = a << c、CF = a 的第 (bits-c) 位；否则 r = 0、CF 只在 c == bits 时是 a&1
            r = select1(c_lt, "i32", andv(bin("shl", "i32", a, c), mask), "0");
            if (need_cf || need_of) {  // `of` 的公式要用 cf 的值
                const std::string sh = andv(bin("sub", "i32", i32c(bits), c), 31u);  // (bits - c) & 31
                const std::string cf_lt =
                    bin("icmp ne", "i32", andv(bin("lshr", "i32", a, sh), 1u), "0");
                const std::string cf_ge =
                    select1(c_eq_bits, "i1", bin("icmp ne", "i32", andv(a, 1u), "0"), "false");
                cf = select1(c_lt, "i1", cf_lt, cf_ge);
            }
            // OF = MSB(r) != CF（`:88` 无条件替换）
            if (need_of) of = bin1("xor", bin("icmp ne", "i32", andv(r, sign), "0"), cf);
            break;
        }
        case Op::Shr: {
            r = select1(c_lt, "i32", andv(bin("lshr", "i32", a, c), mask), "0");
            if (need_cf) {
                const std::string s1 = andv(bin("sub", "i32", c, "1"), 31u);  // (c - 1) & 31
                const std::string cf_lt =
                    bin("icmp ne", "i32", andv(bin("lshr", "i32", a, s1), 1u), "0");
                const std::string cf_ge = select1(c_eq_bits, "i1", msbOfA(), "false");
                cf = select1(c_lt, "i1", cf_lt, cf_ge);
            }
            // ★ 修（正确性）：OF 只在计数 == 1 时被替换（`exec_integer.cpp:95` 的
            //   `of = c == 1 ? msbOf(a, size) : of`）。c > 1 与 c == 0 都**保留旧值** ——
            //   旧实现 `and(c_eq_one, msb(a))` 在 c > 1 时给 false（与解释器不同）。
            //   ⇒ 这里只算"c == 1 时的新值"，保留旧值的 select 在下面的组装段（`of_when1`）。
            if (need_of) of = msbOfA();
            break;
        }
        case Op::Sar: {
            std::string sa = a;
            if (size != 4) {
                const std::string sh = bin("shl", "i32", a, i32c(32u - bits));
                sa = bin("ashr", "i32", sh, i32c(32u - bits));
            }
            // `doShift` 里 `sh = (c > bits) ? bits : c` == min(c, bits)；`sh - 1` 再 & 31
            // （计数 0 时它是 31：值不会被选中，但必须**已定义**）。
            const std::string sh = select1(c_lt, "i32", c, i32c(bits));
            if (need_cf) {
                const std::string sh1 = andv(bin("sub", "i32", sh, "1"), 31u);
                cf = bin("icmp ne", "i32", andv(bin("ashr", "i32", sa, sh1), 1u), "0");
            }
            r = andv(bin("ashr", "i32", sa, sh), mask);
            // `of` 留空 = **不放进 six**，但掩码里含 kOf ⇒ OF 被清 0（`:102` 的 `of = false`）
            break;
        }
        case Op::Rol:
        case Op::Ror: {
            // k = c % bits == c & (bits-1)（bits 是 2 的幂）；l = (bits - k) % bits == (bits-k) & (bits-1)
            const std::string k = andv(c, bits - 1u);
            const std::string l = andv(bin("sub", "i32", i32c(bits), k), bits - 1u);
            const std::string rot = (in.op == Op::Rol)
                                        ? orList({bin("shl", "i32", a, k), bin("lshr", "i32", a, l)})
                                        : orList({bin("lshr", "i32", a, k), bin("shl", "i32", a, l)});
            r = andv(rot, mask);
            std::string msb_r;
            if (need_cf || need_of) msb_r = bin("icmp ne", "i32", andv(r, sign), "0");
            if (in.op == Op::Rol) {
                if (need_cf || need_of) cf = bin("icmp ne", "i32", andv(r, 1u), "0");
                if (need_of) of = bin1("xor", msb_r, cf);  // 无条件替换 OF（`:109`）
            } else {
                if (need_cf) cf = msb_r;                   // `cf = msbOf(r)`（`:115`）
                // ★ 修（正确性）：只在计数 == 1 时被替换（`exec_integer.cpp:116` 的
                //   `of = (c == 1) ? (msbOf(a) != msbOf(r)) : of`）。c > 1 与 c == 0 都**保留旧值** ——
                //   旧实现 `and(c_eq_one, msb(a) ^ msb(r))` 在 c > 1 时给 false（与解释器不同）。
                if (need_of) of = bin1("xor", msbOfA(), msb_r);
            }
            break;
        }
        case Op::Rcr: {
            // `exec_integer.cpp:131-142`：k = c % (bits+1)（运行期）；(CF,a) 当 bits+1 位数右旋 k。
            //   ★ CF 是**输入**（`flagsRWOf` 已把 CF 并进 R），OF 只在 c==1 时替换（`:140`）。
            const unsigned span = bits + 1;
            const std::string k32 = bin("urem", "i32", c, i32c(span));
            const std::string cfw = select1(readBit(kBitCf), "i32", i32c(1u << bits), "0");
            const std::string wv = bin("or", "i32", cfw, a);  // bits+1 位值（i32 够）
            const std::string k64 = tmp();
            add(k64 + " = zext i32 " + k32 + " to i64");
            const std::string s64 = tmp();
            add(s64 + " = sub i64 " + std::to_string(span) + ", " + k64);
            const std::string w64 = tmp();
            add(w64 + " = zext i32 " + wv + " to i64");
            const std::string r64 = bin("or", "i64", bin("lshr", "i64", w64, k64),
                                        bin("shl", "i64", w64, s64));
            const std::string rsp = bin("and", "i64", r64, i64c((1ull << span) - 1ull));
            const std::string r32 = tmp();
            add(r32 + " = trunc i64 " + rsp + " to i32");
            r = andv(r32, mask);
            const std::string cfb = tmp();
            add(cfb + " = lshr i64 " + rsp + ", " + std::to_string(bits));
            cf = bin("icmp ne", "i64", bin("and", "i64", cfb, "1"), "0");
            if (need_of)
                of = bin1("xor", msbOfA(), bin("icmp ne", "i32", andv(r, sign), "0"));
            break;
        }
        default: emitTrap(in, "移位族未实现的 op"); return;
    }
    // `c_nz == false` ⇒ 整条指令**一位都不写**（`:71` 的早退）。槽是 i1 ⇒ 用
    // `select(c_nz, 新值, 旧值)` 表达"这一条到底写没写这一位"（旧值 = base/前一个生产者的那一位）。
    const bool of_always = (in.op == Op::Shl || in.op == Op::Rol);   // of 表达式 + 无条件写
    const bool of_never = (in.op == Op::Sar);                       // 常量 0 + 无条件写
    const bool of_when1 =
        (in.op == Op::Shr || in.op == Op::Ror || in.op == Op::Rcr);  // 只在计数 == 1 时替换
    beginFlagWrite(w, fmask);
    auto sel = [&](FlagBit b, const std::string& newbit) {
        const std::string old = readBit(b);  // ★ 先读旧值（deliverBit 会覆盖槽）
        deliverBit(b, select1(c_nz, "i1", newbit, old));
    };
    if (!is_rot) {
        if ((fmask & (1u << kBitZf)) != 0) sel(kBitZf, bin("icmp eq", "i32", r, "0"));
        if ((fmask & (1u << kBitSf)) != 0)
            sel(kBitSf, bin("icmp ne", "i32", andv(r, sign), "0"));
        if ((fmask & (1u << kBitPf)) != 0) sel(kBitPf, parity(r));
    }
    if ((fmask & (1u << kBitCf)) != 0) sel(kBitCf, cf.empty() ? std::string("false") : cf);
    if ((fmask & (1u << kBitOf)) != 0) {
        if (of_always || of_never) {
            sel(kBitOf, of.empty() ? std::string("false") : of);
        } else if (of_when1) {
            // ★ 修（正确性）：`shr/ror r/m, cl` 的 OF 是**读-改-写**，不是"只在 c==1 写、其余写 false"。
            //   解释器 `exec_integer.cpp:95`（shr）/ `:116`（ror）都写成
            //       `of = (c == 1) ? 新值 : of;`
            //   ⇒ **c == 0 ⇒ 旧值**、**c == 1 ⇒ 新值**、**c > 1 ⇒ 旧值**（逐位照抄，⛔ 不是 SDM 的
            //   "undefined"）。旧实现 `select(c_nz, and(c_eq_one, 新值), 旧值)` 在 c > 1 时给 `false`，
            //   与解释器不同；这里换成 `select(c_eq_one, 新值, 旧值)`（c == 0 也自然落旧值）。
            //   ⚠ 覆盖限制（如实说明）：**按解释器 `:95/:116` 修，本语料无差分覆盖，理由：无读者**
            //     —— 全语料 `sar/shr …, cl` 的 CF/OF 没有任何 guest 读者（`tests/lift_ir_proto.cpp`
            //     §2b 的"可观察性边界"实测：640 处 `…, cl` 里没有一处这两位的值能活到出口），
            //     所以 ⛔ 不为此造假 case；本修靠"逐行照抄解释器"保证。
            //   `readBit` 必须在 `deliverBit` 之前（先取旧值，deliver 会覆盖槽）。
            const std::string old = readBit(kBitOf);
            const std::string c_eq_one = bin("icmp eq", "i32", c, "1");
            deliverBit(kBitOf, select1(c_eq_one, "i1", of, old));
        }
    }
    // 计数 == 0 时 `r == a` ⇒ 写回同值（地址/宽度合并规则照 `writeDest`/`writeRegValue`）。
    // ★ 目的操作数是**内存**时，计数 0 解释器**根本不写**（`:71` 的早退）⇒ 必须条件写
    //   （分支，⛔ 不能无条件 `lift_note_write` + store）。
    if (in.op0().kind == OpKind::Mem) {
        const std::string id = std::to_string(label_id_++);
        const std::string yes = "sh_yes_" + id, skip = "sh_skip_" + id;
        // ★ C2-2：D 体在分支前把**当前 9 槽**全量物化（`spillAllRegsToCanonical`）；分支里可能发
        //   宿主调用（note_write），不能让空槽的入口值定义在 yes 分支里。非 D 仍是只写脏槽的 flushRegs。
        const std::size_t spill_begin = body_.size();
        if (dabi_)
            spillAllRegsToCanonical();
        else
            flushRegs();  // ★ 分支之前：脏寄存器先写回 `%st`（块内缓存跨分支不成立）
        const std::size_t spill_end = body_.size();
        add("br i1 " + c_nz + ", label %" + yes + ", label %" + skip);
        put(yes + ":\n");
        storeMemValue(in.op0().mem, r);
        add("br label %" + skip);
        put(skip + ":\n");
        if (dabi_) {
            invalidateRegs();
            const std::size_t reload_begin = body_.size();
            reloadAllRegsFromCanonical();
            const std::size_t reload_end = body_.size();
            verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin, reload_end,
                                            "midblock");
            if (failed_) return;
        } else {
            invalidateRegs();  // ★ 合并点之后（同上）
        }
    } else {
        writeDest(in.op0(), r);
    }
}

// `mul r/m`：照 `doMul`（`exec_integer.cpp:188-215`）。
// ★ S3-a：`W` 按第 14/15 行 —— `size==1` 写 {CF,OF,ZF,SF}（解释器**显式**写 ZF/SF），
//   `size==2/4` 只写 {CF,OF} ⇒ AF/PF 一位都不碰（保持 base 的旧值）。
void FnEmit::emitMul(const Insn& in) {
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const std::uint32_t mask = maskOfSize(size);
    const std::string src = readValue(in.op0());
    const std::string eax = loadReg(0);
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    if (size == 4) {
        const std::string a64 = tmp();
        add(a64 + " = zext i32 " + eax + " to i64");
        const std::string b64 = tmp();
        add(b64 + " = zext i32 " + src + " to i64");
        const std::string prod = bin("mul", "i64", a64, b64);
        const std::string lo = tmp();
        add(lo + " = trunc i64 " + prod + " to i32");
        const std::string hi64 = bin("lshr", "i64", prod, "32");
        const std::string hi = tmp();
        add(hi + " = trunc i64 " + hi64 + " to i32");
        storeReg(0, lo);
        storeReg(2, hi);
        beginFlagWrite(w, m);
        if ((m & ((1u << kBitCf) | (1u << kBitOf))) != 0) {
            const std::string nz = bin("icmp ne", "i32", hi, "0");
            if ((m & (1u << kBitCf)) != 0) deliverBit(kBitCf, nz);
            if ((m & (1u << kBitOf)) != 0) deliverBit(kBitOf, nz);
        }
        return;
    }
    const std::string al = andv(eax, mask);
    const std::string bv = andv(src, mask);
    const std::string prod = bin("mul", "i32", al, bv);
    const std::string hi = andv(bin("lshr", "i32", prod, i32c(bitsOfSize(size))),
                                size == 2 ? 0xFFFFu : 0xFFu);
    if (size == 2) {
        writeRegValue(Reg::AX, andv(prod, 0xFFFFu));
        writeRegValue(Reg::DX, hi);
    } else {
        writeRegValue(Reg::AX, andv(prod, 0xFFFFu));
    }
    beginFlagWrite(w, m);
    if ((m & ((1u << kBitCf) | (1u << kBitOf))) != 0) {
        const std::string nz = bin("icmp ne", "i32", hi, "0");
        if ((m & (1u << kBitCf)) != 0) deliverBit(kBitCf, nz);
        if ((m & (1u << kBitOf)) != 0) deliverBit(kBitOf, nz);
    }
    if (size == 1) {
        // ★ 照抄 `doMul` 的 size==1 分支：ZF = (r & 0xFFFF)==0、SF = msbOf(r, 2)（bit15）。
        if ((m & (1u << kBitZf)) != 0)
            deliverBit(kBitZf, bin("icmp eq", "i32", andv(prod, 0xFFFFu), "0"));
        if ((m & (1u << kBitSf)) != 0)
            deliverBit(kBitSf, bin("icmp ne", "i32", andv(prod, 0x8000u), "0"));
    }
}

// `bt/bts/btr/btc`：只动 CF（+ 条件写目的操作数）。
// ★ SDM：**寄存器形**才把位偏移截到操作数宽度的低位；**内存形**的位偏移是**地址**偏移 ——
//   访问 `EA + (BitOffset DIV 位宽) * 字节数`，只有余数选位。语义真源 = 解释器
//   `exec_integer.cpp` 的 `Op::Bt/Bts/Btr/Btc`（⛔ 两臂不许各写一份判据）。
void FnEmit::emitBitTest(const Insn& in) {
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const unsigned bits = bitsOfSize(size);
    const std::string idx = readValue(in.op1());
    const std::string bit = andv(idx, bits - 1u);
    // ★ 只有内存形才调整地址。`sdiv`（有符号截断除法）而不是 `udiv`：偏移是**有符号**的
    //   （`bt eax, -1` 合法）；余数由 `& (bits-1)` 取，与解释器的 `off & (bits-1)` 同形。
    const bool is_mem = in.op0().kind == OpKind::Mem;
    std::string mem_ea;
    if (is_mem) {
        const std::string slot = bin("sdiv", "i32", idx, i32c(bits));
        const std::string delta = bin("mul", "i32", slot, i32c(size));
        mem_ea = bin("add", "i32", eaOf(in.op0().mem), delta);
    }
    const std::string v = is_mem ? maskVal(loadMemAt(mem_ea, size), size) : readValue(in.op0());
    // ★ 第 16 行：`bt/bts/btr/btc` **只写 CF**（其余五位一位都不碰 ⇒ 保持 base 的旧值）。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    beginFlagWrite(w, m);
    if ((m & (1u << kBitCf)) != 0)
        deliverBit(kBitCf, bin("icmp ne", "i32", andv(bin("lshr", "i32", v, bit), 1u), "0"));
    if (in.op == Op::Bt) return;
    const std::string one = bin("shl", "i32", "1", bit);
    std::string nv;
    switch (in.op) {
        case Op::Bts: nv = bin("or", "i32", v, one); break;
        case Op::Btr: nv = bin("and", "i32", v, bin("xor", "i32", one, i32c(0xFFFFFFFFu))); break;
        default: nv = bin("xor", "i32", v, one); break;
    }
    if (is_mem) storeMemAt(mem_ea, size, nv);
    else writeDest(in.op0(), nv);
}

// `bsf/bsr`：只动 ZF；v==0 时不写目的寄存器（用 select 写回原值 ⇒ 观察不到差别）。
void FnEmit::emitBitScan(const Insn& in) {
    const unsigned size = in.op1().size != 0 ? in.op1().size : 4u;
    const std::string v = readValue(in.op1());
    // ★ 第 17 行：`bsf/bsr` **只写 ZF**。
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    // `zf` 同时是**结果**要用的（`nz = !zf` 决定写不写目的寄存器）⇒ 无论如何都要算。
    const std::string zf = bin("icmp eq", "i32", v, "0");
    beginFlagWrite(w, m);
    if ((m & (1u << kBitZf)) != 0) deliverBit(kBitZf, zf);
    const std::string nz = not1(zf);
    std::string idx;
    if (in.op == Op::Bsf) {
        idx = tmp();
        add(idx + " = call i32 @llvm.cttz.i32(i32 " + v + ", i1 false)");
        stats_->used_cttz = true;
    } else {
        const std::string lz = tmp();
        add(lz + " = call i32 @llvm.ctlz.i32(i32 " + v + ", i1 false)");
        stats_->used_ctlz = true;
        idx = bin("sub", "i32", "31", lz);
    }
    const std::string cur = readRegValue(in.op0().reg);
    writeDest(in.op0(), select1(nz, "i32", idx, cur));
}

// =====================================================================================
// 2026-11-15 · 本轮：把 `lift_one` 的调用点降到 0（剩下的都是**真翻译**）
// =====================================================================================
// ★ 每条都照抄解释器的 handler（行号写在定义处），⛔ 不发明第二份语义。
// ★ 停机面（`Hlt/Int3/Int/Other/Invalid` 与 `Div/Idiv` 的 `#DE`）发 `@lift_stop`：
//   它不是"执行一条 guest 指令"，而是把解释器在同一个停机点上的两步
//   （`running=false` + `stop_why=<同一句>`）表达出来（见 `lift_abi.h` 的 `LiftStopKind`）。
void FnEmit::emitStop(const Insn& in, std::uint32_t kind) {
    if (dabi_closure_) {
        (void)kind;
        emitProtoStop(in);
        return;
    }
    // ★ `--gpr-live-stats`：块**中途**停机（后面还有不可达后缀）时，`b.insns.back()` 不是真实
    //   出口 ⇒ 记下来，让 stats 按"全量 flush"归类（复审 B.5 overcount 的机制：`stmxcsr` 后的
    //   不可达 Jcc 曾被当成块出口记了 1 条从未发生的跳过）。
    if (gpr_stats_ != nullptr) {
        const auto bit = comp_.blocks.find(cur_block_ea_);
        if (bit != comp_.blocks.end() &&
            cur_index_ + 1 < static_cast<int>(bit->second.insns.size()))
            gpr_stopped_mid_.insert(cur_block_ea_);
    }
    // 宿主调用之前同步 `%st`（`lift_stop` 会打印寄存器现场）。
    recordExitMaskIfStats();
    syncBeforeHostCall();
    add("; lift_stop @ " + hexEa(in.ea) + " (" + (in.mnemonic ? in.mnemonic : "?") + " / " +
        opName(in.op) + ") — 解释器在同一条停机面上（⛔ 不是解释执行一条指令）");
    add("call void @lift_stop(ptr %cpu, i32 " + i32c(in.ea) + ", i32 " + std::to_string(kind) + ")");
    add("ret i32 " + i32c(::kLiftHalt));
    stats_->used_lift_stop = true;
    ++stats_->lift_stop_sites;
    trapped_ = true;  // `ret` 之后不许再发指令（否则是非法 IR）
}

// `imul`：逐行照 `exec_integer.cpp:214-268`（`doImul`）。
//   · 1 操作数（`imul r/m`）：被乘数 = EAX/AX/AL，结果写 EDX:EAX / DX:AX / AX；
//   · 2 操作数（`0F AF`）：r = r * r/m；
//   · 3 操作数（`6B`/`69`）：r = **r/m** * imm（不是 r * imm —— `:244-248`）。
//   CF/OF = **有符号结果放不进目的宽度**（`sext(trunc(prod)) != prod`）。
void FnEmit::emitImul(const Insn& in) {
    ++stats_->imul_sites;
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const unsigned bits = bitsOfSize(size);
    const std::uint32_t mask = maskOfSize(size);
    const bool has_dst = in.op1().kind != OpKind::None;
    const bool has_imm = in.op2().kind != OpKind::None;
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    auto sext64 = [&](const std::string& v) {
        const std::string r = tmp();
        add(r + " = sext i32 " + v + " to i64");
        return r;
    };
    auto ovfOf = [&](const std::string& prod) {
        const std::string lo = tmp();
        add(lo + " = trunc i64 " + prod + " to i" + std::to_string(bits));
        const std::string back = tmp();
        add(back + " = sext i" + std::to_string(bits) + " " + lo + " to i64");
        return bin("icmp ne", "i64", back, prod);
    };
    if (!has_dst) {
        // 1 操作数形态：与 `mul` 同形，但按**有符号**算（`:217-242`）
        const std::string src = readValue(in.op0());
        const std::string eax = loadReg(0);
        const std::string prod =
            bin("mul", "i64", sext64(signExt(andv(eax, mask), size)), sext64(signExt(src, size)));
        const std::string t32 = tmp();
        add(t32 + " = trunc i64 " + prod + " to i32");
        if (size == 4) {
            const std::string hi = tmp();
            add(hi + " = trunc i64 " + bin("lshr", "i64", prod, "32") + " to i32");
            storeReg(0, t32);
            storeReg(2, hi);
        } else if (size == 2) {
            writeRegValue(Reg::AX, andv(t32, 0xFFFFu));
            writeRegValue(Reg::DX, andv(bin("lshr", "i32", t32, "16"), 0xFFFFu));
        } else {
            writeRegValue(Reg::AX, andv(t32, 0xFFFFu));
        }
        beginFlagWrite(w, m);
        if ((m & ((1u << kBitCf) | (1u << kBitOf))) != 0) {
            const std::string ovf = ovfOf(prod);
            if ((m & (1u << kBitCf)) != 0) deliverBit(kBitCf, ovf);
            if ((m & (1u << kBitOf)) != 0) deliverBit(kBitOf, ovf);
        }
        return;
    }
    // 2 / 3 操作数形态
    const Operand& mul_op = has_imm ? in.op1() : in.op0();
    const std::string a = sext64(signExt(readValue(mul_op), size));
    std::string b32;
    if (has_imm) {
        // `:253-257`：立即数按 **32 位有符号**取；只有 size==1 再截成 int8。
        b32 = i32c(static_cast<std::uint32_t>(in.op2().imm));
        if (size == 1) b32 = signExt(b32, 1);
    } else {
        b32 = signExt(readValue(in.op1()), size);
    }
    const std::string prod = bin("mul", "i64", a, sext64(b32));
    const std::string t32 = tmp();
    add(t32 + " = trunc i64 " + prod + " to i32");
    beginFlagWrite(w, m);
    if ((m & ((1u << kBitCf) | (1u << kBitOf))) != 0) {
        const std::string ovf = ovfOf(prod);
        if ((m & (1u << kBitCf)) != 0) deliverBit(kBitCf, ovf);
        if ((m & (1u << kBitOf)) != 0) deliverBit(kBitOf, ovf);
    }
    writeDest(in.op0(), t32);
}

// `div` / `idiv`：逐行照 `exec_integer.cpp:270-332`（`doDiv`）。
//   ★ 三条 `#DE` 判据与解释器**同一条**：除零、`idiv` 的 `MIN/-1`、商放不进目的宽度。
//     命中 ⇒ U 体 `lift_stop`（`cpuFault` 的同一停机面）/ D closure 的 inline
//     `emitProtoHaltExit`（`@lift_proto_stop` + 当前 9 槽/EFLAGS/eip）；商/余数一个字节都不写。
//   ★ 除法**必须在守卫之后**的块里发（`udiv/sdiv` 除以 0 是 UB ⇒ LLVM 可以合法利用）。
void FnEmit::emitDivIdiv(const Insn& in) {
    ++stats_->div_sites;
    const bool sign = (in.op == Op::Idiv);
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const std::uint32_t mask = maskOfSize(size);
    const std::string src = readValue(in.op0());   // 已按 size 截断
    const std::string eax = loadReg(0);
    const std::string edx = loadReg(2);
    const std::string id = std::to_string(label_id_++);
    // ★ 两个停机出口（除零/special 与商溢出）各发一条 `lift_stop`（`exec_integer.cpp` 的 `cpuFault` 同一条面）
    const std::string halt_zero = "lo_halt0_" + id;
    const std::string halt_ovf = "lo_halt1_" + id;
    const std::string ok = "dv_ok_" + id;
    const std::string done = "dv_done_" + id;

    // ---- 被除数 / 除数 / 三条 #DE 判据（全部是纯计算，不发除法）----
    std::string zero_cond;     // i1：除数为 0（⇒ cpuFault "除零（#DE）"）
    std::string special_cond;  // i1：`idiv` 的 MIN/-1（⇒ cpuFault "idiv 商溢出（#DE）"），其余恒 false
    std::string dividend;  // 除法用的带宽度的值
    std::string divisor;
    const char* op_ty = nullptr;
    if (size == 1) {
        op_ty = "i32";
        const std::string d = andv(eax, 0xFFFFu);
        const std::string v = andv(src, 0xFFu);
        if (sign) {
            dividend = signExt(d, 2);   // int16 → i32
            divisor = signExt(v, 1);    // int8 → i32
        } else {
            dividend = d;
            divisor = v;
        }
        const std::string zero = bin("icmp eq", "i32", divisor, "0");
        if (sign) {
            const std::string lo = bin("icmp slt", "i32", dividend, "-32768");
            const std::string hi = bin("icmp sgt", "i32", dividend, "32767");
            zero_cond = zero;  // size==1 的 idiv 不会溢出 i32 ⇒ 没有 special
            special_cond = "false";
            (void)lo;
            (void)hi;
        } else {
            zero_cond = zero;
            special_cond = "false";
        }
    } else if (size == 2) {
        op_ty = "i32";
        const std::string d = bin("or", "i32", bin("shl", "i32", andv(edx, 0xFFFFu), "16"),
                                  andv(eax, 0xFFFFu));
        const std::string v = andv(src, 0xFFFFu);
        dividend = d;
        divisor = sign ? signExt(v, 2) : v;
        const std::string zero = bin("icmp eq", "i32", divisor, "0");
        if (sign) {
            // `:290`：INT32_MIN / -1 必须在**除法之前**判（C++ 里那是 UB）
            const std::string sp1 = bin("icmp eq", "i32", dividend, i32c(0x80000000u));
            const std::string sp2 = bin("icmp eq", "i32", divisor, "-1");
            zero_cond = zero;
            special_cond = and1(sp1, sp2);
        } else {
            zero_cond = zero;
            special_cond = "false";
        }
    } else {
        op_ty = "i64";
        const std::string e64 = tmp();
        add(e64 + " = zext i32 " + edx + " to i64");
        const std::string hi = bin("shl", "i64", e64, "32");
        const std::string lo = tmp();
        add(lo + " = zext i32 " + eax + " to i64");
        dividend = bin("or", "i64", hi, lo);
        const std::string z = tmp();
        add(z + " = zext i32 " + src + " to i64");
        if (sign) {
            const std::string s = tmp();
            add(s + " = sext i32 " + src + " to i64");
            divisor = s;
            const std::string zero = bin("icmp eq", "i64", divisor, "0");
            const std::string sp1 = bin("icmp eq", "i64", dividend,
                                        "-9223372036854775808");
            const std::string sp2 = bin("icmp eq", "i64", divisor, "-1");
            zero_cond = zero;
            special_cond = and1(sp1, sp2);
        } else {
            divisor = z;
            zero_cond = bin("icmp eq", "i64", divisor, "0");
            special_cond = "false";
        }
    }
    // ★ C2-3：D closure 的分支前 9 槽全量物化（C2-2 的 canonical 恢复）；非 D 仍是只写脏槽的 flushRegs。
    const std::size_t spill_begin = body_.size();
    if (dabi_closure_) {
        // ★ C2-3：flags 槽 8 是 lazy 的（`slot_` 里待物化的 6 位）；`loadReg(8)` 只拿 base。
        //   #DE 冷块要写**当前 EFLAGS** ⇒ spill 之前先把 lazy 位并进 base。D 发射的活性表把
        //   div/idiv 视为"读全部 flags"（`emitBodies` 的 `dabi_full_flag_observe_blocks`），
        //   所以真实 D 体这里不会有 Poison；`allow_poison` 只给分类探针（它仍用原表）兜底。
        materialize(kAllBits, /*allow_poison=*/true);
        spillAllRegsToCanonical();
    } else {
        flushRegs();  // ★ 同上
    }
    const std::size_t spill_end = body_.size();
    const std::string halt_special = "lo_halt2_" + id;
    const std::string sp = "dv_sp_" + id;
    add("br i1 " + zero_cond + ", label %" + halt_zero + ", label %" + sp);
    if (dabi_closure_) emitProtoHaltExit(halt_zero, in.ea, static_cast<std::uint32_t>(::kLiftStopDivZero));
    put(sp + ":\n");
    add("br i1 " + special_cond + ", label %" + halt_special + ", label %" + ok);
    if (dabi_closure_) emitProtoHaltExit(halt_special, in.ea, static_cast<std::uint32_t>(::kLiftStopIdivOverflow));
    put(ok + ":\n");
    if (dabi_closure_) {
        // ★ C2-2/C2-3：合并点 invalidate 后立即恢复 9 槽（在后续除法 / storeReg / flags 之前）。
        invalidateRegs();
        const std::size_t reload_begin = body_.size();
        reloadAllRegsFromCanonical();
        const std::size_t reload_end = body_.size();
        verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin, reload_end,
                                        "midblock");
        if (failed_) return;
    } else {
        invalidateRegs();  // ★ 合并点之后（同上）
    }
    // ---- 除法（此块里除数 != 0、且不是 idiv 的 MIN/-1）----
    std::string q;
    std::string rem;
    if (size == 4) {
        q = bin(sign ? "sdiv" : "udiv", "i64", dividend, divisor);
        rem = bin(sign ? "srem" : "urem", "i64", dividend, divisor);
    } else {
        q = bin(sign ? "sdiv" : "udiv", "i32", dividend, divisor);
        rem = bin(sign ? "srem" : "urem", "i32", dividend, divisor);
    }
    // ---- 商的宽度判据（`:281/293/303/312/319/326`）----
    std::string ovf;
    if (size == 1) {
        ovf = sign ? or1(bin("icmp slt", "i32", q, "-128"), bin("icmp sgt", "i32", q, "127"))
                   : bin("icmp ugt", "i32", q, "255");
    } else if (size == 2) {
        ovf = sign ? or1(bin("icmp slt", "i32", q, "-32768"), bin("icmp sgt", "i32", q, "32767"))
                   : bin("icmp ugt", "i32", q, "65535");
    } else {
        ovf = sign ? or1(bin("icmp slt", "i64", q, "-2147483648"),
                         bin("icmp sgt", "i64", q, "2147483647"))
                   : bin("icmp ugt", "i64", q, "4294967295");
    }
    add("br i1 " + ovf + ", label %" + halt_ovf + ", label %" + done);
    if (dabi_closure_)
        emitProtoHaltExit(halt_ovf, in.ea,
                          sign ? static_cast<std::uint32_t>(::kLiftStopIdivOverflow)
                               : static_cast<std::uint32_t>(::kLiftStopDivOverflow));
    put(done + ":\n");
    // ---- 写回（`:282-328` 逐支照抄）----
    const std::string q32 = (size == 4) ? [&] {
        std::string t = tmp();
        add(t + " = trunc i64 " + q + " to i32");
        return t;
    }() : q;
    const std::string r32 = (size == 4) ? [&] {
        std::string t = tmp();
        add(t + " = trunc i64 " + rem + " to i32");
        return t;
    }() : rem;
    if (size == 1) {
        writeRegValue(Reg::AL, andv(q32, 0xFFu));
        writeRegValue(Reg::AH, andv(r32, 0xFFu));
    } else if (size == 2) {
        writeRegValue(Reg::AX, andv(q32, 0xFFFFu));
        writeRegValue(Reg::DX, andv(r32, 0xFFFFu));
    } else {
        storeReg(0, q32);
        storeReg(2, r32);
    }
    (void)mask;
    if (!dabi_closure_) {
        // ★ C2-3：D closure 的三条 #DE 已经是上面的 inline 冷块（不 push）；`halt_labels_` 仍是 U 的
        //   函数尾停机面，且 `run()` 对 D 体的残留断言继续生效（⛔ 不要在这里 clear）。
        halt_labels_.push_back(HaltSite{halt_zero, in.ea, static_cast<std::uint32_t>(::kLiftStopDivZero)});
        halt_labels_.push_back(HaltSite{halt_special, in.ea, static_cast<std::uint32_t>(::kLiftStopIdivOverflow)});
        halt_labels_.push_back(HaltSite{halt_ovf, in.ea, sign ? static_cast<std::uint32_t>(::kLiftStopIdivOverflow) : static_cast<std::uint32_t>(::kLiftStopDivOverflow)});
    }
}

// ★ 2026-12-14（全闭包 M4 守卫）；★ C2-2 起推广到 mid-block invalidate 站点。
//   判据（读**已发射的 IR 文本**，⛔ 不读发射器计数器）：
//     ① spill 区间（`syncBeforeHostCall()` 的 9 槽物化；或 C2-2 的 `spillAllRegsToCanonical()`）
//        里所有 `store i32 … ptr %st_slot` 的槽集合；
//     ② reload 区间（`st_done_*` 合并点；或 invalidate 后的 `reloadAllRegsFromCanonical()`）里
//        所有 `load i32, ptr %st_slot` 的槽集合；
//     要求 ① ⊇ ②。缺一个 = 合并点会从 canonical 取回旧值覆盖 SSA（M4 崩溃根因：缺 edx/ebp/eflags）。
//   解析不到 `%st` GEP 的指针 / reload 区间为空 ⇒ 点名 fail（⛔ 不许静默当"没缺"）。
//   `tag` 只进报错前缀（既有 rep 调用仍传 "rep" ⇒ 文案逐字不变；新站点传 "midblock"）。
void FnEmit::verifyProtoRepStoresCoverReload(std::uint32_t ea, std::size_t store_begin,
                                             std::size_t store_end, std::size_t load_begin,
                                             std::size_t load_end, const char* tag) {
    auto trim = [](std::string s) {
        const std::size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return std::string();
        const std::size_t b = s.find_last_not_of(" \t\r\n");
        return s.substr(a, b - a + 1);
    };
    static const std::string kGep = " = getelementptr i8, ptr %st, i64 ";
    std::map<std::string, int> slot_of;
    const std::size_t scan_end = std::max(store_end, load_end);
    const std::size_t fn_start = v1_fn_start_ < scan_end ? v1_fn_start_ : 0;
    {
        std::istringstream in(body_.substr(fn_start, scan_end - fn_start));
        std::string line;
        while (std::getline(in, line)) {
            const std::size_t at = line.find(kGep);
            if (at == std::string::npos) continue;
            const std::string name = trim(line.substr(0, at));
            if (name.empty() || name[0] != '%') continue;
            const std::size_t p = at + kGep.size();
            std::size_t q = p;
            while (q < line.size() && (line[q] == '-' || (line[q] >= '0' && line[q] <= '9'))) ++q;
            if (q == p) continue;
            const int off = std::atoi(line.substr(p, q - p).c_str());
            if (off >= 0 && off <= 32 && off % 4 == 0) slot_of[name] = off / 4;
        }
    }
    auto collect = [&](std::size_t b, std::size_t e, bool is_store, const char* kind) {
        std::uint16_t mask = 0;
        std::istringstream in(body_.substr(b, e - b));
        std::string line;
        while (std::getline(in, line)) {
            const std::string t = trim(line);
            if (t.empty() || t[0] == ';') continue;
            std::size_t pstart = std::string::npos;
            if (is_store) {
                const std::size_t at = t.find("store i32 ");
                if (at == std::string::npos) continue;
                const std::size_t comma = t.find(", ptr ", at);
                if (comma == std::string::npos) continue;
                pstart = comma + 6;
            } else {
                const std::size_t at = t.find(" = load i32, ptr ");
                if (at == std::string::npos) continue;
                pstart = at + std::string(" = load i32, ptr ").size();
            }
            const std::size_t pend = t.find(',', pstart);
            const std::string ptr = trim(t.substr(pstart, pend == std::string::npos ? std::string::npos : pend - pstart));
            const auto it = slot_of.find(ptr);
            if (it == slot_of.end()) {
                fail(std::string("proto-dabi ") + tag + " @ 0x" + hexEa(ea) + ": " + kind +
                     " references pointer '" + ptr +
                     "' that is not a %st slot GEP in this D body (guard cannot verify coverage)");
                return mask;
            }
            mask = static_cast<std::uint16_t>(mask | (1u << it->second));
        }
        return mask;
    };
    const std::uint16_t store_mask = collect(store_begin, store_end, true, "store");
    if (failed_) return;
    const std::uint16_t load_mask = collect(load_begin, load_end, false, "load");
    if (failed_) return;
    if (load_mask == 0) {
        const std::string where = std::string(tag) == "rep" ? "rep" : "mid-block invalidate";
        fail(std::string("proto-dabi ") + tag + " @ 0x" + hexEa(ea) +
             ": guard observed no canonical reload after " + where + " (empty reload set)");
        return;
    }
    const std::uint16_t missing = static_cast<std::uint16_t>(load_mask & ~store_mask);
    if (missing != 0) {
        static const char* const kSlotNames[9] = {"eax", "ecx", "edx", "ebx", "esp",
                                                  "ebp", "esi", "edi", "eflags"};
        std::string names;
        for (int s = 0; s < 9; ++s) {
            if ((missing & (1u << s)) == 0) continue;
            if (!names.empty()) names += ", ";
            names += std::string(kSlotNames[s]) + "(%st+" + std::to_string(4 * s) + ")";
        }
        const std::string before =
            std::string(tag) == "rep" ? "@lift_proto_rep_bulk" : "mid-block invalidate";
        fail(std::string("proto-dabi ") + tag + " @ 0x" + hexEa(ea) +
             ": canonical store set before " + before + " misses reloaded slots: " + names);
        return;
    }
}

// 串操作：逐行照 `exec_string.cpp:219-304`（`execString`）。
//   · `movs`/`stos`（**带 `rep`**）：先在**解码那一层**认出"这是 `rep movs*` / `rep stos*`"
//     （`in.rep != 0 && (in.op == Movs || in.op == Stos)`；`F3 A4/A5/AA/AB` 解码后就是这两个 op）
//     ⇒ 发**一次** `@lift_rep_bulk(ptr %cpu, i32 <EA>, i32 <kind>, i32 <size>)`：
//     `true` = 闸门放行、整段已搬完（跳过逐元素 IR）；`false` = 闸门拒绝 ⇒ 落回下面那对
//     **真实 IR 循环**（DF 正向 / 反向各一份 ⇒ 正向那份本来指望 `LoopIdiomRecognize` 认成 memcpy）。
//     ★ 判据不在发射器里：闸门**唯一真源** = `runtime/rep_bulk.h` 的 `repBulkPlan`，执行 = 同一个
//       `repBulkExecute`（`exec_string.cpp`）⇒ 今天只有 AOT 臂，仍是"一条判定 + 一份实现 + 一份计数"
//       （当年解释器臂也共用同一套，那条臂已随批次 4 删除）。
//       ⛔ 这里不许出现第二条"跨 4 GiB / committed / 方向×重叠"的判断（那是第二套闸门）。
//   · `scas`/`cmps`：单循环 + 运行期步长（每元素写 EFLAGS，且 `repe/repne` 会提前结束）。
//   ★ DF 的**唯一来源**是 `%st` 的 eflags 基字（`exec_string.cpp` 的 `advance` 读 `cpu.df()`）。
//   ★ SMC 记账：`movs`/`stos` 的**逐元素臂**在循环之前发一次 `lift_note_write(lo, n)`（`rep_bulk.h`
//     的旧口径 —— 2026-12-10 块缓存 / `noteGuestWrite` 删除后，它只剩 `LIFT_WATCH` 的写观察）。
//     这一处与 `storeMemAt` 走**同一道门**：`LIFT_AOT_NOTE_WRITE` 缺省 OFF ⇒ 一条都不发。
//     ★ 快路径那支不发 `lift_note_write`：搬运之前不再需要 SMC 记账（块缓存已删）。
//   ★ 非 rep 的单元素形态走 `writeElem`（**没有**逐元素 SMC 钩子了；见 `exec_string.cpp`）。
void FnEmit::emitString(const Insn& in) {
    ++stats_->string_sites;
    const unsigned size = in.opsz != 0 ? in.opsz : 4u;
    const std::uint32_t mask = maskOfSize(size);
    const std::string ity = size == 1 ? "i8" : (size == 2 ? "i16" : "i32");
    const bool rep = (in.rep != 0);
    const bool repne = (in.rep == 0xF2);
    const std::string id = std::to_string(label_id_++);
    const std::string esi0 = loadReg(6);
    const std::string edi0 = loadReg(7);

    auto loadElem = [&](const std::string& ea) {
        const std::string v = tmp();
        add(v + " = load " + ity + ", ptr " + memPtrFor(ea) + ", align 1");
        return v;
    };
    auto noteWriteAt = [&](const std::string& ea, const std::string& nbytes) {
        // ★ 与 `storeMemAt` 同一道门（`LIFT_AOT_NOTE_WRITE`，缺省 OFF ⇒ 这里什么都不发）。
        if (!ir_target_.note_write) return;
        // ★ C2-x87（变更复审 must-fix）：这里也直接发 `@lift_note_write(ptr %cpu, …)`（不经
        //   `cpuGep` / `storeMemAt`）⇒ 与 storeMemAt 同一口径，在发 call 之前置共享 flag。
        //   覆盖非 rep 的 `movs/stos` 与 D 闭包 rep 慢路径。
        noteDabiCpuUse();
        syncBeforeHostCall();
        add("call void @lift_note_write(ptr %cpu, i32 " + ea + ", i32 " + nbytes + ")");
        stats_->used_note_write = true;
    };
    auto eaxMasked = [&]() { return andv(loadReg(0), mask); };
    auto stosValue = [&]() {
        // ★ size==4 时 EAX 本身就是元素值（⛔ 不要发 `trunc i32 to i32`：非法 IR，实测 clang 红）
        if (size >= 4) return eaxMasked();
        const std::string v = tmp();
        add(v + " = trunc i32 " + eaxMasked() + " to " + ity);
        return v;
    };

    // ---------- 无 rep：单元素（`exec_string.cpp:275-278`）----------
    if (!rep) {
        const std::string dfb = bin("icmp ne", "i32", andv(loadEflags(), kDf), "0");
        const std::string step = select1(dfb, "i32", i32c(0u - size), i32c(size));
        if (in.op == Op::Movs || in.op == Op::Stos) {
            const std::string v = (in.op == Op::Movs) ? loadElem(esi0) : stosValue();
            noteWriteAt(edi0, std::to_string(size));  // ★ 先记账再写（与 `writeElem` 同序）
            add("store " + ity + " " + v + ", ptr " + memPtrFor(edi0) + ", align 1");
            if (in.op == Op::Movs) storeReg(6, bin("add", "i32", esi0, step));
            storeReg(7, bin("add", "i32", edi0, step));
            return;
        }
        if (in.op == Op::Scas) {
            const std::string b16 = loadElem(edi0);
            const std::string b = tmp();
            add(b + (size >= 4 ? std::string(" = or i32 ") + b16 + ", 0" : std::string(" = zext ") + ity + " " + b16 + " to i32"));
            const std::string a = eaxMasked();
            const std::string r = bin("sub", "i32", a, b);
            beginFlagWrite(flagsWriteMask(in), wrMaskAt(cur_index_));
            deliverSubBits(wrMaskAt(cur_index_), a, b, r, size, /*with_borrow=*/false);
            storeReg(7, bin("add", "i32", edi0, step));
            return;
        }
        // Cmps
        const std::string a16 = loadElem(esi0);
        const std::string b16 = loadElem(edi0);
        const std::string a = tmp();
        add(a + (size >= 4 ? std::string(" = or i32 ") + a16 + ", 0" : std::string(" = zext ") + ity + " " + a16 + " to i32"));
        const std::string b = tmp();
        add(b + (size >= 4 ? std::string(" = or i32 ") + b16 + ", 0" : std::string(" = zext ") + ity + " " + b16 + " to i32"));
        const std::string r = bin("sub", "i32", a, b);
        beginFlagWrite(flagsWriteMask(in), wrMaskAt(cur_index_));
        deliverSubBits(wrMaskAt(cur_index_), a, b, r, size, /*with_borrow=*/false);
        storeReg(6, bin("add", "i32", esi0, step));
        storeReg(7, bin("add", "i32", edi0, step));
        return;
    }

    // ---------- rep ----------
    const std::string ecx0 = loadReg(1);
    const std::string lim = tmp();
    add(lim + " = zext i32 " + ecx0 + " to i64");
    const std::string n = bin("mul", "i32", ecx0, i32c(size));
    const std::string dfb = bin("icmp ne", "i32", andv(loadEflags(), kDf), "0");

    if (in.op == Op::Movs || in.op == Op::Stos) {
        // ===================== ① 闸门快路径探针 =====================
        // 判据全在 runtime：`@lift_rep_bulk` → `lift::repBulkTry` → `repBulkPlan` + `repBulkExecute`。
        // 发射器只发**一次**调用，并把"放行了吗"当分支条件；拒绝 ⇒ 走下面那段逐元素 IR。
        // ★ P2b-5：闭包（`dabi_`）走 `@lift_proto_rep_bulk(ptr %host, …)` —— 同一份闸门 / 执行，
        //   只是同步改到 canonical ↔ cpu（各 40 B）；D 闭包签名没有 `%cpu` 形参（局部 `%cpu`
        //   只在实际引用它的 body 里按需由入口 prelude 派生），也⛔ 不复制第二套闸门。
        const std::string handled = tmp();
        const std::string slow = "st_slow_" + id, done = "st_done_" + id;
        // ★ D 体 rep 边界守卫的取样区间（见 `verifyProtoRepStoresCoverReload`）：
        //   `syncBeforeHostCall()` 在 `dabi_` 下会物化**整份 9 槽**（P2b helper 契约）；
        //   `st_done_*` 再整份 reload。守卫读**已发射的 IR 文本**核对 store ⊇ reload。
        const std::size_t rep_store_begin = body_.size();
        syncBeforeHostCall();  // ★ 宿主调用前：挂账 tick 结算 + 脏寄存器物化（`%st` / canonical 才是最新）
        const std::size_t rep_store_end = body_.size();
        if (dabi_) {
            add(handled + " = call i1 @lift_proto_rep_bulk(ptr %host, i32 " + i32c(in.ea) + ", i32 " +
                (in.op == Op::Stos ? "1" : "0") + ", i32 " + std::to_string(size) + ")");
            ++stats_->proto_dabi_rep_sites;
        } else {
            add(handled + " = call i1 @lift_rep_bulk(ptr %cpu, i32 " + i32c(in.ea) + ", i32 " +
                (in.op == Op::Stos ? "1" : "0") + ", i32 " + std::to_string(size) + ")");
            stats_->used_rep_bulk = true;
        }
        ++stats_->rep_bulk_sites;
        add("br i1 " + handled + ", label %" + done + ", label %" + slow);
        put(slow + ":\n");
        // ★ 拒绝路径**重新读**寄存器：宿主调用可能改了 8 GPR（放行时 ECX/ESI/EDI 都变了）⇒ 缓存作废。
        //   ⚠ `esi0`/`edi0`/`ecx0`/`n`/`dfb` 是**调用之前**算出来的 SSA 值 —— 它们在 `slow` 与 `done`
        //     两个块里都支配（`done` 的写回要用），而拒绝路径不写 guest 状态（`rep_bulk.h` 的契约）。
        //   ★ P2b-5：闭包不能 `invalidateRegs()`（`written_this_block_` 会撞 M2 的"值丢失"认据）；
        //     拒绝时 canonical 未被写 ⇒ 这些 SSA 值仍是当前值，直接沿用。
        if (!dabi_) invalidateRegs();
        // ---- ② 逐元素臂（闸门拒绝时唯一的路；与改动前逐字节相同）----
        // SMC：整段一次（只剩 `LIFT_WATCH` 的写观察；见函数头注）
        const std::string dn = bin("sub", "i32", edi0, n);
        const std::string lo = select1(dfb, "i32", bin("add", "i32", dn, i32c(size)), edi0);
        noteWriteAt(lo, n);
        // ★ 循环不变量：`stos` 的值必须**提到两个循环之前**（在循环体里 loadReg 会在第一个体块里
        //   定义、第二个体块里复用 ⇒ 不支配；实测 clang：Instruction does not dominate all uses）
        const std::string stos_v = (in.op == Op::Stos) ? stosValue() : std::string();
        const std::string pf = "st_pf_" + id, hf = "st_hf_" + id, bf = "st_bf_" + id;
        const std::string xf = "st_xf_" + id, pb = "st_pb_" + id, hb = "st_hb_" + id;
        const std::string bb = "st_bb_" + id, xb = "st_xb_" + id, after = "st_after_" + id;
        flushRegs();  // ★ 分支之前：把脏寄存器写回 `%st`（块内缓存跨分支不成立）
        add("br i1 " + dfb + ", label %" + pb + ", label %" + pf);
        // ---- 正向循环（步长 = +size 常量 ⇒ `LoopIdiomRecognize` 可识别）----
        put(pf + ":\n");
        add("br label %" + hf);
        put(hf + ":\n");
        const std::string i_f = tmp();
        const std::string i_fn = i_f + "_n";
        const std::string d_f = tmp();
        add(i_f + " = phi i64 [ 0, %" + pf + " ], [ " + i_fn + ", %" + bf + " ]");
        add(d_f + " = icmp uge i64 " + i_f + ", " + lim);
        add("br i1 " + d_f + ", label %" + xf + ", label %" + bf);
        put(bf + ":\n");
        {
            const std::string off = bin("mul", "i64", i_f, std::to_string(size));
            const std::string ib = tmp();
            add(ib + " = trunc i64 " + off + " to i32");
            const std::string de = bin("add", "i32", edi0, ib);
            const std::string v =
                (in.op == Op::Movs) ? loadElem(bin("add", "i32", esi0, ib)) : stos_v;
            add("store " + ity + " " + v + ", ptr " + memPtrFor(de) + ", align 1");
            add(i_fn + " = add i64 " + i_f + ", 1");
            add("br label %" + hf);
        }
        put(xf + ":\n");
        add("br label %" + after);
        // ---- 反向循环（`DF=1`：地址递减）----
        put(pb + ":\n");
        add("br label %" + hb);
        put(hb + ":\n");
        const std::string i_b = tmp();
        const std::string i_bn = i_b + "_n";
        const std::string d_b = tmp();
        add(i_b + " = phi i64 [ 0, %" + pb + " ], [ " + i_bn + ", %" + bb + " ]");
        add(d_b + " = icmp uge i64 " + i_b + ", " + lim);
        add("br i1 " + d_b + ", label %" + xb + ", label %" + bb);
        put(bb + ":\n");
        {
            const std::string off = bin("mul", "i64", i_b, std::to_string(size));
            const std::string ib = tmp();
            add(ib + " = trunc i64 " + off + " to i32");
            const std::string de = bin("sub", "i32", edi0, ib);
            const std::string v =
                (in.op == Op::Movs) ? loadElem(bin("sub", "i32", esi0, ib)) : stos_v;
            add("store " + ity + " " + v + ", ptr " + memPtrFor(de) + ", align 1");
            add(i_bn + " = add i64 " + i_b + ", 1");
            add("br label %" + hb);
        }
        put(xb + ":\n");
        add("br label %" + after);
        put(after + ":\n");
        if (!dabi_) invalidateRegs();  // ★ 合并点之后：分支/循环里 load 过的缓存值不许再用
        // 收尾：ECX = 0；ESI/EDI 各走 `n`（32 位回绕）。两个方向都用 `dfb` 选 ⇒ 无 phi 合并。
        storeReg(1, "0");
        if (in.op == Op::Movs)
            storeReg(6, select1(dfb, "i32", bin("sub", "i32", esi0, n), bin("add", "i32", esi0, n)));
        storeReg(7, select1(dfb, "i32", bin("sub", "i32", edi0, n), bin("add", "i32", edi0, n)));
        // ★ 慢路径在**自己的块里**把写回落盘：`done` 是合并点，那里必须让缓存为空（快路径没有这些值）。
        flushRegs();
        add("br label %" + done);
        // ===================== ③ 合并点（两条路都到这里；寄存器已在 `%st` / canonical 里）=========
        put(done + ":\n");
        if (dabi_) {
            // ★ P3.5：合并点必须**重新发** `%st` 的 GEP。`done` 有两条前驱（快路径直接跳进来），
            //   `after` 块里算出的 GEP **不支配**它 ⇒ 复用就是 `Instruction does not dominate all uses!`
            //   （实测：`%t323 = getelementptr ... %st, i64 4` 在 `st_after_0`，被 `st_done_0` 的
            //   `%t326 = load ...` 使用）。GEP 缓存是块内寿命 ⇒ 这里显式清掉。
            for (auto& g : st_gep_) g.clear();
            // ★ P2b-5：快路径（helper 写了 canonical）/ 慢路径（`flushRegs` 刚写了 canonical）都让
            //   canonical 成为唯一真源 ⇒ 合并点**逐字段 reload 9 槽**（⛔ 不 invalidate：闭包里
            //   `written_this_block_` 会让后续 `loadReg` 撞 M2 的"值丢失"判据）。
            // ★ 2026-12-14（全闭包 M4）：reload 集合必须 ⊆ 之前 `syncBeforeHostCall()` 的 store
            //   集合（守卫从已发射文本核对；缺一个就是入口旧值覆盖 SSA）。
            const std::size_t rep_load_begin = body_.size();
            for (int s = 0; s < 9; ++s) {
                const std::string g = stGep(s);
                const std::string v = tmp();
                add(v + " = load i32, ptr " + g + ", align 4");
                reg_cache_[s] = v;
                reg_dirty_[s] = false;
            }
            const std::size_t rep_load_end = body_.size();
            verifyProtoRepStoresCoverReload(in.ea, rep_store_begin, rep_store_end,
                                            rep_load_begin, rep_load_end, "rep");
            if (failed_) return;
        } else {
            invalidateRegs();
        }
        return;
    }

    // ---------- scas / cmps：单循环 + 运行期步长 + `repe/repne` 提前结束 ----------
    // 判据（`exec_string.cpp:293-302`）等价于：`i < ecx0 && (i == 0 || (repne ? zf : !zf))`，
    // `i` = 已完成的元素数；`i == 0` 那一支由 `inz` 门表达（初值 zf=false 不会被选中）。
    const std::string pre = "st_pre_s" + id, head = "st_head_s" + id;
    const std::string body = "st_body_s" + id, exit = "st_exit_s" + id;
    const std::string step = select1(dfb, "i32", i32c(0u - size), i32c(size));
    const std::string i_v = tmp();
    const std::string a_v = tmp();
    const std::string b_v = tmp();
    const std::string z_v = tmp();
    const std::string i_n = i_v + "_n", a_n = a_v + "_n", b_n = b_v + "_n", z_n = z_v + "_n";
    // ★ C2-2：D 体在循环前把当前 9 槽全量物化（循环体内 `loadReg(0)` 读到的是缓存值，循环不改
    //   guest canonical）；非 D 仍是只写脏槽的 flushRegs。
    const std::size_t spill_begin = body_.size();
    if (dabi_)
        spillAllRegsToCanonical();
    else
        flushRegs();  // ★ 循环之前（同上）
    const std::size_t spill_end = body_.size();
    add("br label %" + pre);
    put(pre + ":\n");
    add("br label %" + head);
    put(head + ":\n");
    add(i_v + " = phi i64 [ 0, %" + pre + " ], [ " + i_n + ", %" + body + " ]");
    add(a_v + " = phi i32 [ 0, %" + pre + " ], [ " + a_n + ", %" + body + " ]");
    add(b_v + " = phi i32 [ 0, %" + pre + " ], [ " + b_n + ", %" + body + " ]");
    add(z_v + " = phi i1 [ false, %" + pre + " ], [ " + z_n + ", %" + body + " ]");
    const std::string done = tmp();
    add(done + " = icmp uge i64 " + i_v + ", " + lim);
    const std::string inz = tmp();
    add(inz + " = icmp ne i64 " + i_v + ", 0");
    const std::string brk = tmp();
    add(brk + " = and i1 " + inz + ", " + (repne ? z_v : not1(z_v)));
    const std::string stp = tmp();
    add(stp + " = or i1 " + done + ", " + brk);
    add("br i1 " + stp + ", label %" + exit + ", label %" + body);
    put(body + ":\n");
    {
        // ★ 每轮按当前迭代下标前进 EA：`ea = base ± i_v * size`（32 位回绕；DF=1 时 step 为负）。
        //   循环体原先直接用入口 `edi0`/`esi0`，多元素会反复读起始字节、只有退出点才走 off。
        const std::string iv32 = tmp();
        add(iv32 + " = trunc i64 " + i_v + " to i32");
        const std::string offv = bin("mul", "i32", iv32, step);
        if (in.op == Op::Scas) {
            add(a_n + " = and i32 " + loadReg(0) + ", " + i32c(mask));
            const std::string be = loadElem(bin("add", "i32", edi0, offv));
            add(b_n + (size >= 4 ? std::string(" = or i32 ") + be + ", 0" : std::string(" = zext ") + ity + " " + be + " to i32"));
        } else {
            const std::string ae = loadElem(bin("add", "i32", esi0, offv));
            const std::string be = loadElem(bin("add", "i32", edi0, offv));
            add(a_n + (size >= 4 ? std::string(" = or i32 ") + ae + ", 0" : std::string(" = zext ") + ity + " " + ae + " to i32"));
            add(b_n + (size >= 4 ? std::string(" = or i32 ") + be + ", 0" : std::string(" = zext ") + ity + " " + be + " to i32"));
        }
        const std::string rr = tmp();
        add(rr + " = sub i32 " + a_n + ", " + b_n);
        add(z_n + " = icmp eq i32 " + rr + ", 0");
        add(i_n + " = add i64 " + i_v + ", 1");
        add("br label %" + head);
    }
    put(exit + ":\n");
    if (dabi_) {
        // ★ C2-2：循环合并点 invalidate 后立即把 9 槽 reload 回 SSA cache（⛔ 放在下面 ECX/ESI/EDI
        //   与 flags 的 store 之前）；未 spill 的 fail 面（written_this_block_）保持不动。
        invalidateRegs();
        const std::size_t reload_begin = body_.size();
        reloadAllRegsFromCanonical();
        const std::size_t reload_end = body_.size();
        verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin, reload_end,
                                        "midblock");
        if (failed_) return;
    } else {
        invalidateRegs();  // ★ 合并点之后（同上）
    }
    const std::string i32v = tmp();
    add(i32v + " = trunc i64 " + i_v + " to i32");
    const std::string off = bin("mul", "i32", i32v, step);
    storeReg(1, bin("sub", "i32", ecx0, i32v));
    if (in.op == Op::Cmps) storeReg(6, bin("add", "i32", esi0, off));
    storeReg(7, bin("add", "i32", edi0, off));
    // flags：`executed` 为假 ⇒ 六位一位不动（旧值穿过），与 `:279` 的早退同口径。
    const std::string ex = tmp();
    add(ex + " = icmp ne i64 " + i_v + ", 0");
    const std::string rr = bin("sub", "i32", a_v, b_v);
    beginFlagWrite(flagsWriteMask(in), wrMaskAt(cur_index_));
    deliver_guard_ = ex;
    deliverSubBits(wrMaskAt(cur_index_), a_v, b_v, rr, size, /*with_borrow=*/false);
    deliver_guard_.clear();
}

// `shld` / `shrd`：逐行照 `exec_integer.cpp:157-183`（`doShxd`）。
//   ★ 计数 0 或 ≥ 位宽 ⇒ **整条什么都不做**（`:164`）—— 目的操作数不写、六位一位不写。
//   ★ `shld` 的 `wide = (dst<<bits)|src`、`shrd` 的 `wide = (src<<bits)|dst`（`:167-175`）。
void FnEmit::emitShldShrd(const Insn& in) {
    ++stats_->shxd_sites;
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const unsigned bits = bitsOfSize(size);
    const std::uint32_t mask = maskOfSize(size);
    const std::uint32_t sign = signOfSize(size);
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    const std::string dstv = readValue(in.op0());
    const std::string srcv = readValue(in.op1());  // 操作数序 [dst, src, count]
    const bool imm_form = (in.op2().kind == OpKind::Imm);
    std::string cond;  // 空 = 无条件（imm 且 0<c<bits）
    if (imm_form) {
        const std::uint8_t c0 = static_cast<std::uint8_t>(
            static_cast<std::uint32_t>(in.op2().imm) & 0x1Fu);
        if (c0 == 0 || c0 >= bits) return;  // `:164` 的早退：一条语句都不发
    } else {
        const std::string c0 = andv(readValue(in.op2()), 0x1Fu);
        const std::string nz = bin("icmp ne", "i32", c0, "0");
        const std::string lt = bin("icmp ult", "i32", c0, i32c(bits));
        cond = and1(nz, lt);
    }
    // 计数（i64；imm 是常量、reg 是运行期值。poison 已用 `& 31` 挡掉）
    std::string c64;
    if (imm_form) {
        c64 = i64c(static_cast<std::uint32_t>(in.op2().imm) & 0x1Fu);
    } else {
        const std::string c0 = andv(readValue(in.op2()), 0x1Fu);
        c64 = tmp();
        add(c64 + " = zext i32 " + c0 + " to i64");
    }
    const std::string c32 = imm_form ? i32c(static_cast<std::uint32_t>(in.op2().imm) & 0x1F)
                                     : andv(readValue(in.op2()), 0x1Fu);
    // ---- wide / 结果 ----
    const std::string d64 = tmp();
    add(d64 + " = zext i32 " + dstv + " to i64");
    const std::string s64 = tmp();
    add(s64 + " = zext i32 " + srcv + " to i64");
    const std::string wide =
        (in.op == Op::Shld)
            ? bin("or", "i64", bin("shl", "i64", d64, i64c(bits)), s64)
            : bin("or", "i64", bin("shl", "i64", s64, i64c(bits)), d64);
    std::string r64;
    if (in.op == Op::Shld)
        r64 = bin("lshr", "i64", bin("shl", "i64", wide, c64), i64c(bits));
    else
        r64 = bin("lshr", "i64", wide, c64);
    const std::string r32 = tmp();
    add(r32 + " = trunc i64 " + r64 + " to i32");
    const std::string rm = andv(r32, mask);
    // ---- CF / OF ----
    std::string cf;
    if (in.op == Op::Shld) {
        const std::string sh = andv(bin("sub", "i32", i32c(bits), c32), 31u);
        cf = bin("icmp ne", "i32", andv(bin("lshr", "i32", dstv, sh), 1u), "0");
    } else {
        const std::string sh = andv(bin("sub", "i32", c32, "1"), 31u);
        cf = bin("icmp ne", "i32", andv(bin("lshr", "i32", dstv, sh), 1u), "0");
    }
    // ---- 目的操作数（imm ⇒ 无条件；reg ⇒ 条件写。内存目的操作数用分支，⛔ 不无条件 store）----
    if (cond.empty()) {
        writeDest(in.op0(), rm);
    } else if (in.op0().kind == OpKind::Mem) {
        const std::string id = std::to_string(label_id_++);
        const std::string yes = "sx_yes_" + id, skip = "sx_skip_" + id;
        // ★ C2-2：D 体在分支前把当前 9 槽全量物化；非 D 仍是只写脏槽的 flushRegs。
        const std::size_t spill_begin = body_.size();
        if (dabi_)
            spillAllRegsToCanonical();
        else
            flushRegs();  // ★ 分支之前：脏寄存器先写回 `%st`（块内缓存跨分支不成立）
        const std::size_t spill_end = body_.size();
        add("br i1 " + cond + ", label %" + yes + ", label %" + skip);
        put(yes + ":\n");
        storeMemValue(in.op0().mem, rm);
        add("br label %" + skip);
        put(skip + ":\n");
        if (dabi_) {
            invalidateRegs();
            const std::size_t reload_begin = body_.size();
            reloadAllRegsFromCanonical();
            const std::size_t reload_end = body_.size();
            verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin, reload_end,
                                            "midblock");
            if (failed_) return;
        } else {
            invalidateRegs();  // ★ 合并点之后（同上）
        }
    } else {
        writeDest(in.op0(), select1(cond, "i32", rm, dstv));
    }
    // ---- flags（CF/OF/ZF/SF/PF；⛔ 不写 AF）----
    beginFlagWrite(w, m);
    deliver_guard_ = cond;  // 空 ⇒ 无条件
    if ((m & (1u << kBitCf)) != 0) deliverBit(kBitCf, cf);
    if ((m & (1u << kBitOf)) != 0)
        deliverBit(kBitOf, bin1("xor", bin("icmp ne", "i32", andv(dstv, sign), "0"),
                                bin("icmp ne", "i32", andv(rm, sign), "0")));
    if ((m & (1u << kBitZf)) != 0) deliverBit(kBitZf, bin("icmp eq", "i32", rm, "0"));
    if ((m & (1u << kBitSf)) != 0)
        deliverBit(kBitSf, bin("icmp ne", "i32", andv(rm, sign), "0"));
    if ((m & (1u << kBitPf)) != 0) deliverBit(kBitPf, parity(rm));
    deliver_guard_.clear();
}

// `cmpxchg`：逐行照 `exec_integer.cpp:414-427`。
//   · flags = `setSubFlags(ACC, DST)`（:420）⇒ 六位全写；
//   · 相等 ⇒ DST := SRC；不等 ⇒ EAX 的低 `size` 字节 := DST。
void FnEmit::emitCmpxchg(const Insn& in) {
    ++stats_->cmpxchg_sites;
    const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
    const std::uint32_t mask = maskOfSize(size);
    const std::string dstv = readValue(in.op0());
    const std::string eax = loadReg(0);
    const std::string acc = andv(eax, mask);
    const std::string src = readValue(in.op1());
    const std::string r = bin("sub", "i32", acc, dstv);
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    beginFlagWrite(w, m);
    deliverSubBits(m, acc, dstv, r, size, /*with_borrow=*/false);
    const std::string eq = bin("icmp eq", "i32", acc, dstv);
    const std::string neweax = bin("or", "i32", andv(eax, ~mask), andv(dstv, mask));
    storeReg(0, select1(eq, "i32", eax, neweax));
    if (in.op0().kind == OpKind::Mem) {
        // 条件写内存：用分支（⛔ 不无条件 store —— 解释器只在相等时写）
        const std::string id = std::to_string(label_id_++);
        const std::string yes = "cx_yes_" + id, skip = "cx_skip_" + id;
        // ★ C2-2：D 体在分支前把当前 9 槽全量物化（含刚写的 EAX / flags）；非 D 仍是只写脏槽的 flushRegs。
        const std::size_t spill_begin = body_.size();
        if (dabi_)
            spillAllRegsToCanonical();
        else
            flushRegs();  // ★ 分支之前：脏寄存器先写回 `%st`（块内缓存跨分支不成立）
        const std::size_t spill_end = body_.size();
        add("br i1 " + eq + ", label %" + yes + ", label %" + skip);
        put(yes + ":\n");
        storeMemValue(in.op0().mem, src);
        add("br label %" + skip);
        put(skip + ":\n");
        if (dabi_) {
            invalidateRegs();
            const std::size_t reload_begin = body_.size();
            reloadAllRegsFromCanonical();
            const std::size_t reload_end = body_.size();
            verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin, reload_end,
                                            "midblock");
            if (failed_) return;
        } else {
            invalidateRegs();  // ★ 合并点之后（同上）
        }
    } else {
        writeDest(in.op0(), select1(eq, "i32", src, dstv));
    }
}

// `cpuid`：逐行照 `exec_integer.cpp:595-614`（虚构 CPU 的固定常量表）。
void FnEmit::emitCpuid(const Insn& in) {
    (void)in;
    const std::string leaf = loadReg(0);
    const std::string l0 = bin("icmp eq", "i32", leaf, "0");
    const std::string l1 = bin("icmp eq", "i32", leaf, "1");
    const std::string l2 = bin("icmp eq", "i32", leaf, i32c(0x80000000u));
    auto pick = [&](const char* a, const char* b, const char* c, const char* d) {
        const std::string s1 = select1(l2, "i32", c, d);
        const std::string s2 = select1(l1, "i32", b, s1);
        return select1(l0, "i32", a, s2);
    };
    storeReg(0, pick("1", "1778", i32c(0x80000004u).c_str(), "0"));
    storeReg(3, pick(i32c(0x756E6547u).c_str(), "2048", "0", "0"));
    storeReg(1, pick(i32c(0x6C65746Eu).c_str(), "0", "0", "0"));
    storeReg(2, pick(i32c(0x49656E69u).c_str(), "1", "0", "0"));
}

// ---------------------------------------------------------------------------------------
// MMX / SSE 的向量读写（`exec_fpu.cpp:511-575` 的 pkLoad / pkStore 同一份形态判据）
// ---------------------------------------------------------------------------------------
// ★ 统一载成 `<16 x i8>`：mm = 8 字节（高 8 字节**补 0**，与 `pkLoad` 的 `memset(v.b,0,…)` 同）、
//   xmm = 16 字节、内存 = 4/8/16 字节（同样补 0 到 16）、GPR（只有 movd 的源）= 低 4 字节。
// ★ 内存一律 `align 1`（guest 不保证对齐）。
std::string FnEmit::cpuBytePtr(std::uint64_t off) { return cpuGep(off); }

std::string FnEmit::bc(const std::string& v, const char* ty) {
    const std::string r = tmp();
    add(r + " = bitcast <16 x i8> " + v + " to " + ty);
    return r;
}

// `<n x i8>` → `<16 x i8>`（高字节补 0；n ∈ {4,8}）
static std::string widenMaskStr(int n) {
    std::string s = "<16 x i32> <";
    for (int i = 0; i < 16; ++i) {
        if (i) s += ", ";
        s += "i32 " + std::to_string(i < n ? i : n);
    }
    return s + ">";
}

// 取 `<16 x i8>` 的低 `n` 个字节（n < 16）
static std::string lowMaskStr(int n) {
    std::string s = "<" + std::to_string(n) + " x i32> <";
    for (int i = 0; i < n; ++i) {
        if (i) s += ", ";
        s += "i32 " + std::to_string(i);
    }
    return s + ">";
}

std::string FnEmit::vecLoad(const Operand& op, int* bytes) {
    if (op.kind == OpKind::Xmm) {
        if (op.vec >= 8) {
            fail("xmm 下标越界");
            return "zeroinitializer";
        }
        const std::string v = tmp();
        add(v + " = load <16 x i8>, ptr " +
                cpuGep(x87l::kXmm + x87l::kXmmStride * static_cast<std::uint64_t>(op.vec)) +
                ", align 1");
        *bytes = 16;
        return v;
    }
    if (op.kind == OpKind::Reg) {
        const RegSpec sp = regSpec(op.reg);
        if (sp.cls == RegClass::X87) {
            // ★ MMX = **固定物理槽**的低 8 字节（⛔ 不过 `phys()`，理由见 `exec_fpu.cpp:518-522`）
            const std::string h = tmp();
            add(h + " = load <8 x i8>, ptr " +
                cpuGep(x87l::kRegs + 8ull * static_cast<std::uint64_t>(sp.index)) + ", align 1");
            *bytes = 8;
            const std::string v = tmp();
            add(v + " = shufflevector <8 x i8> " + h + ", <8 x i8> zeroinitializer, " +
                widenMaskStr(8));
            return v;
        }
        const std::string g = readRegValue(op.reg);
        const std::string h = tmp();
        add(h + " = bitcast i32 " + g + " to <4 x i8>");
        *bytes = 4;
        const std::string v = tmp();
        add(v + " = shufflevector <4 x i8> " + h + ", <4 x i8> zeroinitializer, " +
            widenMaskStr(4));
        return v;
    }
    if (op.kind == OpKind::Mem) {
        const int nb = op.mem.size;
        if (nb != 4 && nb != 8 && nb != 16) {
            fail("MMX/SSE 的内存操作数宽度不是 4/8/16");
            return "zeroinitializer";
        }
        const std::string p = memPtrFor(eaOf(op.mem));
        const std::string h = tmp();
        add(h + " = load <" + std::to_string(nb) + " x i8>, ptr " + p + ", align 1");
        *bytes = nb;
        if (nb >= 16) return h;
        const std::string v = tmp();
        add(v + " = shufflevector <" + std::to_string(nb) + " x i8> " + h + ", <" +
            std::to_string(nb) + " x i8> zeroinitializer, " + widenMaskStr(nb));
        return v;
    }
    fail("MMX/SSE 的操作数形态不支持");
    return "zeroinitializer";
}

void FnEmit::vecStore(const Operand& op, const std::string& v, int bytes) {
    if (op.kind == OpKind::Xmm) {
        if (op.vec >= 8) {
            fail("xmm 下标越界");
            return;
        }
        add("store <16 x i8> " + v + ", ptr " +
            cpuGep(x87l::kXmm + x87l::kXmmStride * static_cast<std::uint64_t>(op.vec)) +
            ", align 1");
        return;
    }
    if (op.kind == OpKind::Reg && regSpec(op.reg).cls == RegClass::X87) {
        const unsigned idx = static_cast<unsigned>(regSpec(op.reg).index);
        const std::string h = tmp();
        add(h + " = shufflevector <16 x i8> " + v + ", <16 x i8> zeroinitializer, " +
            lowMaskStr(8));
        add("store <8 x i8> " + h + ", ptr " + cpuGep(x87l::kRegs + 8ull * idx) + ", align 1");
        return;
    }
    if (op.kind == OpKind::Mem) {
        // ★ 与 `pkStore` 同口径：**不**发 `lift_note_write`（`exec_fpu.cpp:568-572` 直接 wr8）
        const std::string p = memPtrFor(eaOf(op.mem));
        if (bytes >= 16) {
            add("store <16 x i8> " + v + ", ptr " + p + ", align 1");
            return;
        }
        const std::string h = tmp();
        add(h + " = shufflevector <16 x i8> " + v + ", <16 x i8> zeroinitializer, " +
            lowMaskStr(bytes));
        add("store <" + std::to_string(bytes) + " x i8> " + h + ", ptr " + p + ", align 1");
        return;
    }
    fail("MMX/SSE 的目标操作数形态不支持");
}

// ---------------------------------------------------------------------------------------
// MMX / SSE 整数打包（`Op::Packed`）：逐条照 `exec_fpu.cpp:844-920` 的 `execPacked`
// ---------------------------------------------------------------------------------------
void FnEmit::emitPacked(const Insn& in) {
    ++stats_->packed_sites;
    const Operand& dst = in.op0();
    const Operand& src = in.op1();
    // ---- EMMS（`:848-851`）：tag word = 全 empty，TOP 不动 ----
    if (in.pk == PkOp::Ems) {
        add("store i16 -1, ptr " + cpuGep(x87l::kTag) + ", align 2");
        return;
    }
    auto vecTy = [](const char* base, int n) {
        return std::string("<") + std::to_string(n) + " x " + base + ">";
    };
    // ★ LLVM 的**二元运算**只写一次类型（`add <8 x i16> %a, %b`）⇒ 常量操作数要**不带类型前缀**
    //   （`<i16 0, i16 0, …>`）；`select` / `call` 的每个操作数各自带类型。
    //   ⇒ `splat()` 给"值"（不带类型），`tv()` 给"类型 + 值"。两者一起用，⛔ 不要混。
    auto splat = [&](const char* base, int n, const std::string& val) {
        std::string s = "<";
        for (int i = 0; i < n; ++i) {
            if (i) s += ", ";
            s += std::string(base) + " " + val;
        }
        return s + ">";
    };
    auto tv = [&](const char* base, int n, const std::string& x) {
        return vecTy(base, n) + " " + x;
    };
    auto asLanes = [&](const std::string& v, const char* base, int n) {
        // ⛔ `bitcast <16 x i8> ... to <16 x i8>` 是非法 IR（实测 clang：invalid cast opcode）
        if (std::string(base) == "i8" && n == 16) return v;
        const std::string r = tmp();
        add(r + " = bitcast <16 x i8> " + v + " to " + vecTy(base, n));
        return r;
    };
    auto toVec = [&](const std::string& v, const char* base, int n) {
        if (std::string(base) == "i8" && n == 16) return v;  // 已经是 <16 x i8>
        const std::string r = tmp();
        add(r + " = bitcast " + vecTy(base, n) + " " + v + " to <16 x i8>");
        return r;
    };
    auto vop = [&](const char* opn, const char* base, int n, const std::string& a,
                   const std::string& b) {
        const std::string r = tmp();
        add(r + " = " + opn + " " + vecTy(base, n) + " " + a + ", " + b);
        return r;
    };
    auto ext = [&](const std::string& v, const char* from, int nf, const char* to, int nt,
                   bool sign) {
        const std::string r = tmp();
        add(r + " = " + (sign ? "sext" : "zext") + " " + vecTy(from, nf) + " " + v + " to " +
            vecTy(to, nt));
        return r;
    };
    auto truncv = [&](const std::string& v, const char* from, int nf, const char* to, int nt) {
        const std::string r = tmp();
        add(r + " = trunc " + vecTy(from, nf) + " " + v + " to " + vecTy(to, nt));
        return r;
    };
    auto icmpv = [&](const char* pred, const char* base, int n, const std::string& a,
                     const std::string& b) {
        const std::string r = tmp();
        add(r + " = icmp " + std::string(pred) + " " + vecTy(base, n) + " " + a + ", " + b);
        return r;
    };
    // 操作数 → "类型 + 值"（`splat()` 已经带类型 ⇒ 原样用；SSA 值 ⇒ 补类型）
    auto selv = [&](const std::string& c, const char* base, int n, const std::string& t,
                    const std::string& f) {
        const std::string r = tmp();
        add(r + " = select " + vecTy("i1", n) + " " + c + ", " + tv(base, n, t) + ", " +
            tv(base, n, f));
        return r;
    };
    // 标量 i1 条件 + 向量操作数（LLVM 允许；shift 的 `over` 是标量比较）
    auto selvS = [&](const std::string& c, const char* base, int n, const std::string& t,
                     const std::string& f) {
        const std::string r = tmp();
        add(r + " = select i1 " + c + ", " + tv(base, n, t) + ", " + tv(base, n, f));
        return r;
    };
    auto shuffle = [&](const std::string& a, const std::string& b, const char* base, int n,
                       const std::vector<int>& idx) {
        std::string mk = "<" + std::to_string(idx.size()) + " x i32> <";
        for (std::size_t i = 0; i < idx.size(); ++i) {
            if (i) mk += ", ";
            mk += "i32 " + std::to_string(idx[i]);
        }
        mk += ">";
        const std::string r = tmp();
        add(r + " = shufflevector " + vecTy(base, n) + " " + a + ", " + vecTy(base, n) + " " + b +
            ", " + mk);
        return r;
    };
    auto clampTo = [&](bool sgn, const char* base, int n, const std::string& v,
                       const std::string& lo, const std::string& hi) {
        // ★ 顺序很重要：无符号形态要**先**把负数夹到 0（`pkClamp` 的 v<lo 分支），再夹上界；
        //   反过来用无符号比较会把 -1 当成 65535 夹成 255（实测：`packuswb` 的差分当场红）。
        std::string r0 = v;
        if (!sgn) {
            const std::string c0 = icmpv("slt", base, n, v, splat(base, n, "0"));
            r0 = selv(c0, base, n, splat(base, n, "0"), v);
        }
        const std::string c1 = icmpv(sgn ? "sgt" : "ugt", base, n, r0, splat(base, n, hi));
        const std::string r1 = selv(c1, base, n, splat(base, n, hi), r0);
        if (!sgn) return r1;
        const std::string c2 = icmpv("slt", base, n, r1, splat(base, n, "0"));
        const std::string c3 = icmpv("slt", base, n, r1, splat(base, n, lo));
        return selv(c3, base, n, splat(base, n, lo), r1);
    };
    auto sat = [&](const char* opn, const char* base, int n, const std::string& a,
                   const std::string& b) {
        const std::string r = tmp();
        add(r + " = call " + vecTy(base, n) + " @llvm." + opn + ".v" + std::to_string(n) +
            base + "(" + vecTy(base, n) + " " + a + ", " + vecTy(base, n) + " " + b + ")");
        return r;
    };

    // ---- movd / movq（`:852-878`）----
    if (in.pk == PkOp::Movd || in.pk == PkOp::Movq) {
        const bool q = (in.pk == PkOp::Movq);
        const int width = q ? 8 : 4;
        int nb = 0;
        const std::string v = vecLoad(src, &nb);
        (void)nb;
        std::string z = v;
        if (width < 16) {
            std::vector<int> mk;
            for (int i = 0; i < 16; ++i) mk.push_back(i < width ? i : 16);
            z = shuffle(v, "zeroinitializer", "i8", 16, mk);
        }
        if (dst.kind == OpKind::Xmm ||
            (dst.kind == OpKind::Reg && regSpec(dst.reg).cls == RegClass::X87)) {
            vecStore(dst, z, 16);
            return;
        }
        if (dst.kind == OpKind::Reg) {
            if (q) {
                fail("32 位 guest 里没有 movq 到通用寄存器");
                return;
            }
            const std::string l = tmp();
            add(l + " = bitcast <16 x i8> " + z + " to <4 x i32>");
            const std::string e = tmp();
            add(e + " = extractelement <4 x i32> " + l + ", i32 0");
            writeRegValue(dst.reg, e);
            return;
        }
        if (dst.kind == OpKind::Mem) {
            vecStore(dst, z, width);
            return;
        }
        fail("movd/movq 的目标操作数形态不支持");
        return;
    }

    if (!(dst.kind == OpKind::Xmm ||
          (dst.kind == OpKind::Reg && regSpec(dst.reg).cls == RegClass::X87))) {
        fail("MMX/SSE 的打包指令要求目标是 mm / xmm 寄存器");
        return;
    }
    int an = 0;
    const std::string a = vecLoad(dst, &an);
    const int bytes = (an == 16) ? 16 : 8;

    // ---- 移位族（`:888-908`）----
    if (in.pk >= PkOp::Psllw && in.pk <= PkOp::Psrad) {
        const bool arith = (in.pk == PkOp::Psraw || in.pk == PkOp::Psrad);
        const bool left = (in.pk == PkOp::Psllw || in.pk == PkOp::Pslld || in.pk == PkOp::Psllq);
        const bool qw = (in.pk == PkOp::Psllq || in.pk == PkOp::Psrlq);
        const bool dw = (in.pk == PkOp::Pslld || in.pk == PkOp::Psrld || in.pk == PkOp::Psrad);
        const char* base = qw ? "i64" : (dw ? "i32" : "i16");
        const int n = qw ? 2 : (dw ? 4 : 8);
        const unsigned maxsh = qw ? 63u : (dw ? 31u : 15u);
        std::string c32;  // i32 计数
        if (in.op1().kind == OpKind::Imm) {
            c32 = i32c(static_cast<std::uint32_t>(in.op1().imm) & 0xFFu);
        } else {
            int bn = 0;
            const std::string bv = vecLoad(src, &bn);
            const std::string b64 = asLanes(bv, "i64", 2);
            const std::string lo64 = tmp();
            add(lo64 + " = extractelement <2 x i64> " + b64 + ", i32 0");
            const std::string big = tmp();
            add(big + " = icmp ugt i64 " + lo64 + ", 4294967295");
            const std::string t = tmp();
            add(t + " = trunc i64 " + lo64 + " to i32");
            c32 = select1(big, "i32", "-1", t);
        }
        const std::string over = bin("icmp ugt", "i32", c32, i32c(maxsh));
        const std::string sh32 = select1(over, "i32", i32c(maxsh), c32);
        // 位移量：按 lane 类型的 splat（i16/i32/i64 —— LLVM 要求向量位移量是同型向量）
        std::string shexpr;
        if (qw) {
            const std::string z = tmp();
            add(z + " = zext i32 " + sh32 + " to i64");
            const std::string o = tmp();
            add(o + " = insertelement <2 x i64> poison, i64 " + z + ", i32 0");
            shexpr = tmp();
            add(shexpr + " = shufflevector <2 x i64> " + o + ", <2 x i64> poison, " +
                "<2 x i32> <i32 0, i32 0>");
        } else if (dw) {
            const std::string o = tmp();
            add(o + " = insertelement <4 x i32> poison, i32 " + sh32 + ", i32 0");
            shexpr = tmp();
            add(shexpr + " = shufflevector <4 x i32> " + o + ", <4 x i32> poison, " +
                "<4 x i32> <i32 0, i32 0, i32 0, i32 0>");
        } else {
            const std::string t16 = tmp();
            add(t16 + " = trunc i32 " + sh32 + " to i16");
            const std::string o = tmp();
            add(o + " = insertelement <8 x i16> poison, i16 " + t16 + ", i32 0");
            shexpr = tmp();
            add(shexpr + " = shufflevector <8 x i16> " + o + ", <8 x i16> poison, " +
                "<8 x i32> <i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0, i32 0>");
        }
        const std::string av = asLanes(a, base, n);
        std::string r;
        if (arith) {
            // 算术右移：计数 > 位宽-1 ⇒ 整 lane 填符号位 = ashr(x, max)（`:655-663`）
            const std::string ra = tmp();
            add(ra + " = ashr " + vecTy(base, n) + " " + av + ", " + shexpr);
            r = ra;
        } else if (left) {
            const std::string sl = tmp();
            add(sl + " = shl " + vecTy(base, n) + " " + av + ", " + shexpr);
            r = selvS(over, base, n, splat(base, n, "0"), sl);
        } else {
            const std::string sl = tmp();
            add(sl + " = lshr " + vecTy(base, n) + " " + av + ", " + shexpr);
            r = selvS(over, base, n, splat(base, n, "0"), sl);
        }
        vecStore(dst, toVec(r, base, n), bytes);
        return;
    }

    // ---- 二元族：源宽度必须是 64 / 128（`punpckl*` 允许 m32 —— `:914`）----
    int bn = 0;
    const std::string b = vecLoad(src, &bn);
    {
        const bool low_unpack = (in.pk == PkOp::Punpcklbw || in.pk == PkOp::Punpcklwd ||
                                 in.pk == PkOp::Punpckldq);
        if (bn != 8 && bn != 16 && !(low_unpack && bn == 4)) {
            fail("MMX/SSE 的源宽度必须是 64 / 128 位（punpckl* 允许 m32）");
            return;
        }
    }
    // punpck：按 `pkUnpack`（`:577-589`）的 lane 置换
    auto punpck = [&](int elem, bool high) -> std::string {
        const char* base = elem == 1 ? "i8" : (elem == 2 ? "i16" : (elem == 4 ? "i32" : "i64"));
        const int n = 16 / elem;
        const int half = bytes / 2;
        const int off = (high ? half : 0) / elem;
        const int elems = half / elem;
        std::vector<int> mk(static_cast<std::size_t>(n), 0);
        for (int j = 0; j < 2 * elems; ++j) {
            const int src_l = off + j / 2;
            mk[static_cast<std::size_t>(j)] = (j % 2 == 0) ? src_l : (n + src_l);
        }
        return shuffle(asLanes(a, base, n), asLanes(b, base, n), base, n, mk);
    };
    // pack：按 `pkPack`（`:591-618`）的饱和 + 拼接
    auto packBytes = [&](bool sgn) -> std::string {
        const std::string av16 = asLanes(a, "i16", 8);
        const std::string bv16 = asLanes(b, "i16", 8);
        // ★ `packsswb` 钳到 [-128,127]；`packuswb` 钳到 **[0,255]**（`exec_fpu.cpp:596-607`）
        const std::string lo = sgn ? "-128" : "0";
        const std::string hi = sgn ? "127" : "255";
        const std::string pa = clampTo(sgn, "i16", 8, av16, lo, hi);
        const std::string pb = clampTo(sgn, "i16", 8, bv16, lo, hi);
        const std::string ta = truncv(pa, "i16", 8, "i8", 8);
        const std::string tb = truncv(pb, "i16", 8, "i8", 8);
        const int nn = bytes / 2;
        std::vector<int> mk(16, 0);
        for (int j = 0; j < 2 * nn; ++j) mk[static_cast<std::size_t>(j)] = (j < nn) ? j : (8 + j - nn);
        return shuffle(ta, tb, "i8", 8, mk);
    };
    auto packWords = [&]() -> std::string {
        const std::string av32 = asLanes(a, "i32", 4);
        const std::string bv32 = asLanes(b, "i32", 4);
        const std::string pa = clampTo(true, "i32", 4, av32, "-32768", "32767");
        const std::string pb = clampTo(true, "i32", 4, bv32, "-32768", "32767");
        const std::string ta = truncv(pa, "i32", 4, "i16", 4);
        const std::string tb = truncv(pb, "i32", 4, "i16", 4);
        const int nn = bytes / 4;
        std::vector<int> mk(8, 0);
        for (int j = 0; j < 2 * nn; ++j) mk[static_cast<std::size_t>(j)] = (j < nn) ? j : (4 + j - nn);
        return toVec(shuffle(ta, tb, "i16", 4, mk), "i16", 8);
    };

    std::string res;  // <16 x i8>
    switch (in.pk) {
        case PkOp::Pand: res = vop("and", "i8", 16, a, b); break;
        case PkOp::Pandn: {
            const std::string na = vop("xor", "i8", 16, a, splat("i8", 16, "-1"));
            res = vop("and", "i8", 16, na, b);
            break;
        }
        case PkOp::Por: res = vop("or", "i8", 16, a, b); break;
        case PkOp::Pxor: res = vop("xor", "i8", 16, a, b); break;
        case PkOp::PaddB: res = vop("add", "i8", 16, a, b); break;
        case PkOp::PaddW:
            res = toVec(vop("add", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)), "i16", 8);
            break;
        case PkOp::PaddD:
            res = toVec(vop("add", "i32", 4, asLanes(a, "i32", 4), asLanes(b, "i32", 4)), "i32", 4);
            break;
        case PkOp::PaddQ:
            res = toVec(vop("add", "i64", 2, asLanes(a, "i64", 2), asLanes(b, "i64", 2)), "i64", 2);
            break;
        case PkOp::PsubB: res = vop("sub", "i8", 16, a, b); break;
        case PkOp::PsubW:
            res = toVec(vop("sub", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)), "i16", 8);
            break;
        case PkOp::PsubD:
            res = toVec(vop("sub", "i32", 4, asLanes(a, "i32", 4), asLanes(b, "i32", 4)), "i32", 4);
            break;
        case PkOp::PsubQ:
            res = toVec(vop("sub", "i64", 2, asLanes(a, "i64", 2), asLanes(b, "i64", 2)), "i64", 2);
            break;
        case PkOp::PaddSb: res = sat("sadd.sat", "i8", 16, a, b); break;
        case PkOp::PaddSw:
            res = toVec(sat("sadd.sat", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)),
                        "i16", 8);
            break;
        case PkOp::PaddUsb: res = sat("uadd.sat", "i8", 16, a, b); break;
        case PkOp::PaddUsw:
            res = toVec(sat("uadd.sat", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)),
                        "i16", 8);
            break;
        case PkOp::PsubSb: res = sat("ssub.sat", "i8", 16, a, b); break;
        case PkOp::PsubSw:
            res = toVec(sat("ssub.sat", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)),
                        "i16", 8);
            break;
        case PkOp::PsubUsb: res = sat("usub.sat", "i8", 16, a, b); break;
        case PkOp::PsubUsw:
            res = toVec(sat("usub.sat", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)),
                        "i16", 8);
            break;
        case PkOp::PcmpeqB: {
            const std::string c = icmpv("eq", "i8", 16, a, b);
            const std::string s = tmp();
            add(s + " = sext <16 x i1> " + c + " to <16 x i8>");
            res = s;
            break;
        }
        case PkOp::PcmpeqW: {
            const std::string c = icmpv("eq", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8));
            const std::string s = tmp();
            add(s + " = sext <8 x i1> " + c + " to <8 x i16>");
            res = toVec(s, "i16", 8);
            break;
        }
        case PkOp::PcmpeqD: {
            const std::string c = icmpv("eq", "i32", 4, asLanes(a, "i32", 4), asLanes(b, "i32", 4));
            const std::string s = tmp();
            add(s + " = sext <4 x i1> " + c + " to <4 x i32>");
            res = toVec(s, "i32", 4);
            break;
        }
        case PkOp::PcmpgtB: {
            const std::string c = icmpv("sgt", "i8", 16, a, b);
            const std::string s = tmp();
            add(s + " = sext <16 x i1> " + c + " to <16 x i8>");
            res = s;
            break;
        }
        case PkOp::PcmpgtW: {
            const std::string c = icmpv("sgt", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8));
            const std::string s = tmp();
            add(s + " = sext <8 x i1> " + c + " to <8 x i16>");
            res = toVec(s, "i16", 8);
            break;
        }
        case PkOp::PcmpgtD: {
            const std::string c = icmpv("sgt", "i32", 4, asLanes(a, "i32", 4), asLanes(b, "i32", 4));
            const std::string s = tmp();
            add(s + " = sext <4 x i1> " + c + " to <4 x i32>");
            res = toVec(s, "i32", 4);
            break;
        }
        case PkOp::Punpcklbw: res = punpck(1, false); break;
        case PkOp::Punpcklwd: res = toVec(punpck(2, false), "i16", 8); break;
        case PkOp::Punpckldq: res = toVec(punpck(4, false), "i32", 4); break;
        case PkOp::Punpcklqdq: res = toVec(punpck(8, false), "i64", 2); break;
        case PkOp::Punpckhbw: res = punpck(1, true); break;
        case PkOp::Punpckhwd: res = toVec(punpck(2, true), "i16", 8); break;
        case PkOp::Punpckhdq: res = toVec(punpck(4, true), "i32", 4); break;
        case PkOp::Punpckhqdq: res = toVec(punpck(8, true), "i64", 2); break;
        case PkOp::Packsswb: res = packBytes(true); break;
        case PkOp::Packuswb: res = packBytes(false); break;
        case PkOp::Packssdw: res = packWords(); break;
        case PkOp::Pmullw:
            res = toVec(vop("mul", "i16", 8, asLanes(a, "i16", 8), asLanes(b, "i16", 8)), "i16", 8);
            break;
        case PkOp::Pmulhw: {
            const std::string x = ext(asLanes(a, "i16", 8), "i16", 8, "i32", 8, true);
            const std::string y = ext(asLanes(b, "i16", 8), "i16", 8, "i32", 8, true);
            const std::string p = vop("mul", "i32", 8, x, y);
            const std::string sh = tmp();
            add(sh + " = lshr <8 x i32> " + p + ", " + splat("i32", 8, "16"));
            res = toVec(truncv(sh, "i32", 8, "i16", 8), "i16", 8);
            break;
        }
        case PkOp::Pmulhuw: {
            const std::string x = ext(asLanes(a, "i16", 8), "i16", 8, "i32", 8, false);
            const std::string y = ext(asLanes(b, "i16", 8), "i16", 8, "i32", 8, false);
            const std::string p = vop("mul", "i32", 8, x, y);
            const std::string sh = tmp();
            add(sh + " = lshr <8 x i32> " + p + ", " + splat("i32", 8, "16"));
            res = toVec(truncv(sh, "i32", 8, "i16", 8), "i16", 8);
            break;
        }
        default: break;
    }
    if (res.empty()) {
        fail(std::string("MMX/SSE 打包族没有内联实现：pk=") +
             std::to_string(static_cast<int>(in.pk)));
        return;
    }
    vecStore(dst, res, bytes);
}

// `Op::Sse`：本语料只有 movdqa / movsd（`exec_fpu.cpp:1020-1259`）
void FnEmit::emitSse(const Insn& in) {
    ++stats_->sse_sites;
    const Operand& dst = in.op0();
    const Operand& src = in.op1();
    if (in.sse == SseOp::Movdqa || in.sse == SseOp::Movaps || in.sse == SseOp::Movups ||
        in.sse == SseOp::Movdqu) {
        const bool aligned = (in.sse == SseOp::Movdqa || in.sse == SseOp::Movaps);
        const Operand& mop = (dst.kind == OpKind::Mem) ? dst : src;
        if (aligned && mop.kind == OpKind::Mem) {
            // `exec_fpu.cpp:1010-1016`：m128 未按 16 字节对齐 ⇒ **响亮停**（⛔ 不按 MOVUPS 处理）
            const std::string ea = eaOf(mop.mem);
            const std::string bad = bin("icmp ne", "i32", andv(ea, 15u), "0");
            const std::string id = std::to_string(label_id_++);
            const std::string ok = "sse_ok_" + id;
            // ★ C2-5：D closure 的对齐失败臂走 C2-3 的 inline `emitProtoHaltExit`
            //   （`kLiftStopSseAlign` 是真 fault ⇒ helper 提交 `fault_commit`）；分支前按 C2-2
            //   把**当前 9 槽**全量落 canonical、并先物化 lazy flags（失败冷块写当前 EFLAGS，
            //   ⛔ 入口旧值；D 专用 flags 活性表把 SSE 站点视为读全部 6 位）。
            //   非 D（U / 旧体）保持原形状：`flushRegs()` + `@lift_stop(ptr %cpu)` + `ret i32 -2`。
            const std::size_t spill_begin = body_.size();
            if (dabi_closure_) {
                materialize(kAllBits, /*allow_poison=*/true);
                spillAllRegsToCanonical();
            } else {
                flushRegs();  // ★ 同上
            }
            const std::size_t spill_end = body_.size();
            add("br i1 " + bad + ", label %sse_bad_" + id + ", label %" + ok);
            if (dabi_closure_) {
                emitProtoHaltExit("sse_bad_" + id, in.ea,
                                  static_cast<std::uint32_t>(::kLiftStopSseAlign));
            } else {
                put("sse_bad_" + id + ":\n");
                add("call void @lift_stop(ptr %cpu, i32 " + i32c(in.ea) + ", i32 " +
                    std::to_string(::kLiftStopSseAlign) + ")");
                stats_->used_lift_stop = true;
                add("ret i32 " + i32c(::kLiftHalt));
            }
            put(ok + ":\n");
            if (dabi_closure_) {
                // ★ C2-2/C2-5：合并点 invalidate 后立即恢复 9 槽（在搬移 / 后续 storeReg / 出口之前）。
                invalidateRegs();
                const std::size_t reload_begin = body_.size();
                reloadAllRegsFromCanonical();
                const std::size_t reload_end = body_.size();
                verifyProtoRepStoresCoverReload(in.ea, spill_begin, spill_end, reload_begin,
                                                reload_end, "midblock");
                if (failed_) return;
            } else {
                invalidateRegs();  // ★ 合并点之后（同上）
            }
        }
        if (dst.kind == OpKind::Xmm) {
            int nb = 0;
            const std::string v = vecLoad(src, &nb);
            if (nb != 16) {
                fail("SSE 搬移的源必须是 xmm / m128");
                return;
            }
            vecStore(dst, v, 16);
            return;
        }
        if (dst.kind == OpKind::Mem && dst.mem.size == 16 && src.kind == OpKind::Xmm) {
            int nb = 0;
            const std::string v = vecLoad(src, &nb);
            vecStore(dst, v, 16);
            return;
        }
        fail("SSE 搬移的操作数形态不支持");
        return;
    }
    if (in.sse == SseOp::Movsd) {
        // `exec_fpu.cpp:1092-1125`：reg-reg 只写低 64 位（高 64 位原样）；m64 源 ⇒ 高 64 位清 0；
        //   m64 目标 ⇒ 只写 8 字节。⛔ 不碰 EFLAGS、⛔ 不发 `lift_note_write`（解释器也没发）。
        if (dst.kind == OpKind::Xmm) {
            if (dst.vec >= 8) {
                fail("xmm 下标越界");
                return;
            }
            const std::string dp =
                cpuGep(x87l::kXmm + x87l::kXmmStride * static_cast<std::uint64_t>(dst.vec));
            if (src.kind == OpKind::Xmm) {
                if (src.vec >= 8) {
                    fail("xmm 下标越界");
                    return;
                }
                const std::string v = tmp();
                add(v + " = load i64, ptr " +
                    cpuGep(x87l::kXmm + x87l::kXmmStride * static_cast<std::uint64_t>(src.vec)) +
                    ", align 1");
                add("store i64 " + v + ", ptr " + dp + ", align 1");
                return;
            }
            if (src.kind == OpKind::Mem && src.mem.size == 8) {
                const std::string v = tmp();
                add(v + " = load i64, ptr " + memPtrFor(eaOf(src.mem)) + ", align 1");
                add("store i64 " + v + ", ptr " + dp + ", align 1");
                add("store i64 0, ptr " +
                    cpuGep(x87l::kXmm + 8u +
                           x87l::kXmmStride * static_cast<std::uint64_t>(dst.vec)) +
                    ", align 1");
                return;
            }
            fail("movsd 的源操作数形态不支持");
            return;
        }
        if (dst.kind == OpKind::Mem && dst.mem.size == 8 && src.kind == OpKind::Xmm) {
            if (src.vec >= 8) {
                fail("xmm 下标越界");
                return;
            }
            const std::string v = tmp();
            add(v + " = load i64, ptr " +
                cpuGep(x87l::kXmm + x87l::kXmmStride * static_cast<std::uint64_t>(src.vec)) +
                ", align 1");
            add("store i64 " + v + ", ptr " + memPtrFor(eaOf(dst.mem)) + ", align 1");
            return;
        }
        fail("movsd 的目标操作数形态不支持");
        return;
    }
    fail(std::string("SSE 族没有内联实现：sse=") + std::to_string(static_cast<int>(in.sse)));
}

void FnEmit::emitInsn(const Insn& in) {
    // ★ 2026-12-04：不 inline 的形态 ⇒ 生成期硬失败（⛔ 不再退回单指令宿主原语）。
    if (!checkSupported(in)) return;
    // ★ C2 原子闸：只对 `guestAtomicKindOf` 命中的**原子形态**发（非 lock 的 cmpxchg /
    //   寄存器形 xchg 本来就不是原子形态，⛔ 不要给它们也加闸）。
    if (guestAtomicKindOf(in, nullptr)) emitAtomicGate(in);
    // ★ 检查点 2（D49）：x87 整族在这里分派（是否真的内联由 `unsupportedReasonOf` 先判过）。
    if (opIsX87(in.op)) {
        emitX87(in);
        return;
    }
    switch (in.op) {
        // ★ 2026-11-15（本轮：`lift_one` 调用点 → 0）：停机类与新增的 inline 族
        case Op::Hlt: emitStop(in, ::kLiftStopHlt); return;
        case Op::Int3: emitStop(in, ::kLiftStopInt3); return;
        case Op::Int: emitStop(in, ::kLiftStopInt); return;
        case Op::Other: emitStop(in, ::kLiftStopOther); return;
        case Op::Invalid: emitStop(in, ::kLiftStopInvalid); return;
        case Op::Imul: emitImul(in); return;
        case Op::Div:
        case Op::Idiv: emitDivIdiv(in); return;
        case Op::Movs:
        case Op::Stos:
        case Op::Scas:
        case Op::Cmps: emitString(in); return;
        case Op::Shld:
        case Op::Shrd: emitShldShrd(in); return;
        case Op::Cmpxchg: emitCmpxchg(in); return;
        case Op::Cpuid: emitCpuid(in); return;
        case Op::Packed: emitPacked(in); return;
        case Op::Sse: emitSse(in); return;
        case Op::Nop:
        case Op::Pause: return;
        case Op::Mov: writeDest(in.op0(), readValue(in.op1())); return;
        case Op::Movzx: writeDest(in.op0(), readValue(in.op1())); return;
        case Op::Movsx: {
            const unsigned size = in.op1().size != 0 ? in.op1().size : 4u;
            std::string v = readValue(in.op1());
            if (size == 1) {
                const std::string t = tmp();
                add(t + " = trunc i32 " + v + " to i8");
                const std::string s = tmp();
                add(s + " = sext i8 " + t + " to i32");
                v = s;
            } else if (size == 2) {
                const std::string t = tmp();
                add(t + " = trunc i32 " + v + " to i16");
                const std::string s = tmp();
                add(s + " = sext i16 " + t + " to i32");
                v = s;
            }
            writeDest(in.op0(), v);
            return;
        }
        case Op::Lea: writeDest(in.op0(), eaOf(in.op1().mem)); return;
        case Op::Xchg: {
            const std::string a = readValue(in.op0());
            const std::string b = readValue(in.op1());
            writeDest(in.op0(), b);
            writeDest(in.op1(), a);
            return;
        }
        case Op::Push: pushValue(readValue(in.op0())); return;
        case Op::Pop: {
            const std::string v = popValue();
            writeDest(in.op0(), v);
            return;
        }
        case Op::Pushad: {
            const std::string esp0 = loadReg(4);
            for (int i = 0; i < 8; ++i) pushValue(i == 4 ? esp0 : loadReg(i));
            return;
        }
        case Op::Popad: {
            for (int i = 7; i >= 0; --i) {
                const std::string v = popValue();
                if (i != 4) storeReg(i, v);
            }
            return;
        }
        case Op::Pushfd:
            // ★ 第 2 行：整字**读** ⇒ 先把六位并进 base（S3-a 里恒为 no-op，S3-c 起才必需）。
            materialize(kAllBits);
            pushValue(loadEflags());
            return;
        case Op::Popfd: {
            const std::string v = popValue();
            // 原 `X86::popFlags` 的语义：eflags = pop32() | FLAG_IF ⇒ **整字覆写**（DF 也一起变）。
            storeEflags(bin("or", "i32", v, i32c(0x200u)));
            resetFlagsSlots();  // 六位现在全部来自刚写进去的 base 字
            return;
        }
        case Op::Xadd: {
            const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
            const std::string a = readValue(in.op0());
            const std::string b = readValue(in.op1());
            const std::string r = bin("add", "i32", a, b);
            const std::uint8_t w = flagsWriteMask(in);  // 第 7 行：W = ALL
            const std::uint8_t m = wrMaskAt(cur_index_);
            beginFlagWrite(w, m);
            deliverAddBits(m, a, b, r, size, /*with_carry=*/false);
            writeDest(in.op0(), r);
            writeDest(in.op1(), a);
            return;
        }
        case Op::Add:
        case Op::Or:
        case Op::And:
        case Op::Sub:
        case Op::Xor:
        case Op::Cmp:
        case Op::Test:
        case Op::Adc:
        case Op::Sbb: emitAlu(in); return;
        case Op::Inc:
        case Op::Dec: emitIncDec(in); return;
        case Op::Neg: {
            const unsigned size = in.op0().size != 0 ? in.op0().size : 4u;
            const std::string a = readValue(in.op0());
            const std::string r = bin("sub", "i32", "0", a);
            const std::uint8_t w = flagsWriteMask(in);  // 第 7 行：W = ALL
            const std::uint8_t m = wrMaskAt(cur_index_);
            beginFlagWrite(w, m);
            deliverSubBits(m, "0", a, r, size, /*with_borrow=*/false);
            writeDest(in.op0(), r);
            return;
        }
        case Op::Not: {
            writeDest(in.op0(), bin("xor", "i32", readValue(in.op0()), i32c(0xFFFFFFFFu)));
            return;
        }
        case Op::Shl:
        case Op::Shr:
        case Op::Sar: emitShift(in); return;
        // ★ 2026-11-15：循环移位（`rol/ror/rcr`）的**立即数**计数与寄存器计数都内联
        //   （`emitShift` 内部按 `op1.kind` 分流；`emitShiftReg` 负责运行期无条件写）。
        case Op::Rol:
        case Op::Ror:
        case Op::Rcr: emitShift(in); return;
        case Op::Mul: emitMul(in); return;
        case Op::Cdq: {
            const std::string eax = loadReg(0);
            const std::string neg = bin("icmp ne", "i32", andv(eax, 0x80000000u), "0");
            storeReg(2, select1(neg, "i32", "-1", "0"));
            return;
        }
        case Op::Cwd: {
            const std::string ax = readRegValue(Reg::AX);
            const std::string neg = bin("icmp ne", "i32", andv(ax, 0x8000u), "0");
            writeRegValue(Reg::DX, select1(neg, "i32", i32c(0xFFFFu), "0"));
            return;
        }
        case Op::Cwde: {
            const std::string eax = loadReg(0);
            const std::string neg = bin("icmp ne", "i32", andv(eax, 0x8000u), "0");
            const std::string hi = select1(neg, "i32", i32c(0xFFFF0000u), "0");
            storeReg(0, bin("or", "i32", hi, andv(eax, 0xFFFFu)));
            return;
        }
        case Op::Cbw: {
            const std::string eax = loadReg(0);
            const std::string neg = bin("icmp ne", "i32", andv(eax, 0x80u), "0");
            const std::string hi = select1(neg, "i32", i32c(0xFF00u), "0");
            writeRegValue(Reg::AX, bin("or", "i32", hi, andv(eax, 0xFFu)));
            return;
        }
        case Op::Bswap: {
            const Reg reg = in.op0().reg;
            const std::string v = loadReg(regSpec(reg).index);
            const std::string b0 = bin("shl", "i32", andv(v, 0xFFu), "24");
            const std::string b1 = bin("shl", "i32", andv(v, 0xFF00u), "8");
            const std::string b2 = bin("lshr", "i32", andv(v, 0xFF0000u), "8");
            const std::string b3 = bin("lshr", "i32", andv(v, 0xFF000000u), "24");
            writeRegValue(reg, orList({b0, b1, b2, b3}));
            return;
        }
        case Op::Bt:
        case Op::Bts:
        case Op::Btr:
        case Op::Btc: emitBitTest(in); return;
        case Op::Bsf:
        case Op::Bsr: emitBitScan(in); return;
        case Op::Sahf: {
            const std::string ah = andv(bin("lshr", "i32", loadReg(0), "8"), 0xFFu);
            // ★ 第 5 行：`sahf` 写 CF/PF/AF/ZF/SF（+ bit1=1），**只有 OF 要读旧值** ⇒ 先物化它。
            //   整字公式 `(eflags & ~0xD5) | (ah & 0xD5) | 2` 是**唯一允许**的整字覆写之一
            //   （另一个是 `popfd`）；⛔ 不许在别处手搓 flag 字。
            materialize(static_cast<std::uint8_t>(1u << kBitOf));
            const std::string eflags = loadEflags();
            storeEflags(bin("or", "i32",
                            bin("or", "i32", andv(eflags, ~0xD5u), andv(ah, 0xD5u)),
                            "2"));
            resetFlagsSlots();  // base 里的六位现在是权威值
            return;
        }
        case Op::Lahf: {
            // ★ 第 6 行：`lahf` 读 CF/PF/AF/ZF/SF（**不含 OF**）⇒ 先把这五位并进 base。
            materialize(static_cast<std::uint8_t>((1u << kBitCf) | (1u << kBitPf) |
                                                  (1u << kBitAf) | (1u << kBitZf) |
                                                  (1u << kBitSf)));
            const std::string v = bin("or", "i32", andv(loadEflags(), 0xD5u), "2");
            writeRegValue(Reg::AH, v);
            return;
        }
        // ★ 第 4 行：`cld/std` **只改 base 的 DF**，六位一位都不改 ⇒ 不抹 lazy 槽
        //   （⛔ 写成"整字覆盖"会把 lazy 槽抹掉 = 静默错）。所以这里直接 `storeReg(8, …)`，
        //   不走 `storeEflags`（那是整字覆写的名字）。
        case Op::Cld: storeReg(8, andv(loadEflags(), ~kDf)); return;
        case Op::Std: storeReg(8, bin("or", "i32", loadEflags(), i32c(kDf))); return;
        case Op::Setcc: {
            // ★ S3-b：`setcc` ⇒ `zext i1 cond to i32`（比 `select ... 1, 0` 少一条；clang 出 `cset`）。
            const std::string cond = condForReader(in.cc, /*kind=*/1);
            const std::string z = tmp();
            add(z + " = zext i1 " + cond + " to i32");
            writeDest(in.op0(), z);
            return;
        }
        case Op::Cmovcc: {
            const std::string cond = condForReader(in.cc, /*kind=*/2);
            const std::string cur = readRegValue(in.op0().reg);
            const std::string src = readValue(in.op1());
            writeDest(in.op0(), select1(cond, "i32", src, cur));
            return;
        }
        case Op::Leave: {
            const std::string ebp = loadReg(5);
            const std::string saved = loadAt(ebp);
            storeReg(5, saved);
            storeReg(4, bin("add", "i32", ebp, "4"));
            return;
        }
        default: emitTrap(in, "T1a 未实现的 op");
    }
}

// =====================================================================================
// x87（检查点 2 / D49）：把 x87 抬进 IR
// =====================================================================================
// ★ 语义真源 = `exec_fpu.cpp` 的 `execFpu`（解释器臂）—— 下面每一条都照抄它的**状态机**：
//   8 个 double 槽 / TOP / tag word / 状态字（C0..C3 + IE/ZE）/ 控制字（PC 无效、RC 只给 fist*/frndint）。
// ★ **算术是普通 LLVM 浮点指令**（`fadd double` / `fmul double` / `fptosi`…）—— 这是 D49 的
//   全部目的：x87 不再是"最难忠实翻译的一族"。⛔ 不调宿主 helper 做四则。
// ★ 状态全部在 `%cpu`（X86）里，偏移见 `runtime/x87_layout.h`（唯一一份常量，`lift_abi.cpp`
//   用 static_assert 钉住）。⛔ 不动 `LiftRegs` 的 ABI（它只有 8 GPR + eflags）。
// ★ 只有"超越函数 + fprem/fscale/fxtract/fxam"走宿主 helper `@lift_x87_sem(ptr %cpu, i32 <Op>)`：
//   本语料合计 <100 次/300 帧；helper 的实现就是解释器的 `execFpu`（同一份语义，⛔ 不重写公式）。
// ★ `fldenv`/`fnstenv`/`fnsave`/`frstor` 与 `fld/fst(p) tbyte`（10 字节内存格式）仍走 `lift_one`：
//   见 `unsupportedReasonOf` 里的逐条理由。
namespace x87l = lift::x87layout;

// `ST(i)` 的下标（与 `exec_fpu.cpp` 的 `stIndex` 同一份判据：非 Reg ⇒ 缺省值）。
int x87StIndex(const Operand& op, int def) {
    return (op.kind == OpKind::Reg) ? static_cast<int>(regSpec(op.reg).index) : def;
}

std::string FnEmit::cpuGep(std::uint64_t off) {
    noteDabiCpuUse();  // D 体走 cpuGep（段寄存器等）⇒ 需要入口派生的局部 %cpu
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %cpu, i64 " + std::to_string(static_cast<long long>(off)));
    return p;
}

std::string FnEmit::x87LoadU16(std::uint64_t off) {
    std::string v = tmp();
    add(v + " = load i16, ptr " + cpuGep(off) + ", align 2");
    return v;
}

void FnEmit::x87StoreU16(std::uint64_t off, const std::string& v) {
    add("store i16 " + v + ", ptr " + cpuGep(off) + ", align 2");
}

std::string FnEmit::x87LoadTop() {
    std::string v = tmp();
    add(v + " = load i8, ptr " + cpuGep(x87l::kTop) + ", align 1");
    std::string z = tmp();
    add(z + " = zext i8 " + v + " to i32");
    return z;
}

void FnEmit::x87StoreTop(const std::string& v) {
    std::string t = tmp();
    add(t + " = trunc i32 " + v + " to i8");
    add("store i8 " + t + ", ptr " + cpuGep(x87l::kTop) + ", align 1");
}

// phys = (top + i) & 7（**每次现取 top**：x87 的 top 是内存里的状态，块内不做缓存 ——
//   缓存会引入"哪条路径改了 top"的支配关系问题，本轮的判据优先于几十条 IR 的节省）。
std::string FnEmit::x87Phys(int logical) {
    const std::string top = x87LoadTop();
    std::string s = top;
    if (logical != 0) s = bin("add", "i32", top, std::to_string(logical));
    return bin("and", "i32", s, "7");
}

std::string FnEmit::x87SlotPtr(int logical) {
    const std::string phys = x87Phys(logical);
    const std::string bytes = bin("shl", "i32", phys, "3");
    std::string off = tmp();
    add(off + " = zext i32 " + bytes + " to i64");
    std::string boff = tmp();
    add(boff + " = add i64 " + off + ", " + std::to_string(static_cast<long long>(x87l::kRegs)));
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %cpu, i64 " + boff);
    return p;
}

std::string FnEmit::x87LoadSt(int logical) {
    std::string v = tmp();
    add(v + " = load double, ptr " + x87SlotPtr(logical) + ", align 8");
    return v;
}

void FnEmit::x87StoreSt(int logical, const std::string& v) {
    add("store double " + v + ", ptr " + x87SlotPtr(logical) + ", align 8");
}

// i16：(tag >> (2·phys(logical))) & 3（= 该槽的 tag 位；3 = empty）
std::string FnEmit::x87TagBitsAt(int logical) {
    const std::string tag = x87LoadU16(x87l::kTag);
    const std::string sh = bin("mul", "i32", x87Phys(logical), "2");
    std::string sh16 = tmp();
    add(sh16 + " = trunc i32 " + sh + " to i16");
    std::string lsr = tmp();
    add(lsr + " = lshr i16 " + tag + ", " + sh16);
    std::string low = tmp();
    add(low + " = and i16 " + lsr + ", 3");
    return low;
}

// tag[phys] := (val == 0.0) ? 01 (zero) : 00 (valid)
//   `known_zero`：1 = 生成期已知是零、0 = 已知非零、-1 = 未知（现算一条 fcmp）。
void FnEmit::x87WriteTagSlot(int logical, int known_zero) {
    const std::string phys = x87Phys(logical);
    const std::string sh = bin("mul", "i32", phys, "2");
    std::string sh16 = tmp();
    add(sh16 + " = trunc i32 " + sh + " to i16");
    std::string bit;
    if (known_zero == 1) {
        bit = "1";
    } else if (known_zero == 0) {
        bit = "0";
    } else {
        const std::string v = x87LoadSt(logical);
        const std::string z = tmp();
        add(z + " = fcmp oeq double " + v + ", 0.0");
        bit = tmp();
        add(bit + " = select i1 " + z + ", i16 1, i16 0");
    }
    const std::string three = tmp();
    add(three + " = shl i16 3, " + sh16);
    const std::string clr = tmp();
    add(clr + " = xor i16 " + three + ", -1");
    const std::string tag = x87LoadU16(x87l::kTag);
    const std::string cleared = tmp();
    add(cleared + " = and i16 " + tag + ", " + clr);
    if (bit == "0") {
        x87StoreU16(x87l::kTag, cleared);
        return;
    }
    const std::string shifted = tmp();
    add(shifted + " = shl i16 " + bit + ", " + sh16);
    const std::string nv = tmp();
    add(nv + " = or i16 " + cleared + ", " + shifted);
    x87StoreU16(x87l::kTag, nv);
}

// tag[phys] := 11（empty）；`ffree` 用
void FnEmit::x87SetTagEmpty(int logical) {
    const std::string phys = x87Phys(logical);
    const std::string sh = bin("mul", "i32", phys, "2");
    std::string sh16 = tmp();
    add(sh16 + " = trunc i32 " + sh + " to i16");
    const std::string three = tmp();
    add(three + " = shl i16 3, " + sh16);
    const std::string tag = x87LoadU16(x87l::kTag);
    const std::string nv = tmp();
    add(nv + " = or i16 " + tag + ", " + three);
    x87StoreU16(x87l::kTag, nv);
}

// 状态字的 C0..C3（其余位原样）—— 照 `exec_fpu.cpp` 的 `setCC`。
// 每个参数是 `"true"` / `"false"` / 一个 i1 SSA 值名。
void FnEmit::x87SetCC(const std::string& c0, const std::string& c1, const std::string& c2,
                      const std::string& c3) {
    // 位值与位移：C0=0x0100 C1=0x0200 C2=0x0400 C3=0x4000
    struct Term {
        const std::string* v;
        int bit;
    };
    const Term terms[4] = {{&c0, 0x0100}, {&c1, 0x0200}, {&c2, 0x0400}, {&c3, 0x4000}};
    std::string acc;
    for (const Term& t : terms) {
        std::string piece;
        if (*t.v == "false") continue;
        if (*t.v == "true") {
            piece = std::to_string(t.bit);
            if (acc.empty()) { acc = piece; continue; }
            acc = bin("or", "i16", acc, piece);
            continue;
        }
        piece = tmp();
        add(piece + " = select i1 " + *t.v + ", i16 " + std::to_string(t.bit) + ", i16 0");
        acc = acc.empty() ? piece : bin("or", "i16", acc, piece);
    }
    const std::string st = x87LoadU16(x87l::kStatus);
    const std::string cleared = tmp();
    add(cleared + " = and i16 " + st + ", -18177");  // ~0x4700
    const std::string nv = acc.empty() ? cleared : bin("or", "i16", cleared, acc);
    x87StoreU16(x87l::kStatus, nv);
}

// status |= <bits>（i16 常量串）+ **ES**（任务 0 / D55）。
// ★ ES（0x0080）= 状态字里任一异常位（0x003F：IE/DE/ZE/OE/UE/PE）非零 —— 与解释器
//   `syncStatus` 的最后一步**同一条**判据（D49 之前的实现就是这样；真机的栈上溢 = IE + ES）。
//   ⇒ 所有把异常位并进状态字的站点都必须走这里，⛔ 不许在图里直接 `or i16 st, 1`：
//   那样生成代码的 ES 恒 0，而解释器的 ES 会被置 ⇒ 差分当场红（两臂逐位比较状态字）。
void FnEmit::x87OrStatus(const std::string& bits, const std::string& why) {
    // `bits` 是生成期常量（十进制串）；异常位 ⇒ 同时置 ES。
    std::uint16_t v = 0;
    try {
        v = static_cast<std::uint16_t>(std::stoul(bits));
    } catch (...) {
        fail("x87OrStatus 的 bits 不是数字常量：" + bits);
        return;
    }
    if ((v & 0x003Fu) != 0) v = static_cast<std::uint16_t>(v | 0x0080u);
    (void)why;
    const std::string st = x87LoadU16(x87l::kStatus);
    const std::string nv = tmp();
    add(nv + " = or i16 " + st + ", " + std::to_string(v));
    x87StoreU16(x87l::kStatus, nv);
}

// ★ 任务 0：上溢 / 下溢（判据与 `fpu_bridge.cpp` 的 `x87RaiseOverflowUnderflow` **同一份**）。
//   全部是 `double` 的位型判断（⛔ 不调宿主 helper、⛔ 不读 MXCSR）：
//     abs_r == 0x7FF0000000000000            ⇒ r 是 ±inf
//     abs_a/b >= 0x7FF0000000000000          ⇒ a/b 不是有限值（inf 或 NaN）
//     abs_r <  0x0010000000000000 && abs_r!=0 ⇒ r 是次正规
//   ⚠ 这里用整型位比较而不是 `fcmp`：NaN 的 abs 位型 > inf 的位型，所以 ">= 0x7FF0…" 一次
//   就把 inf 与 NaN 都归到"不有限"，与 `std::isfinite` 的用法一致（NaN 操作数时 r 是 NaN，
//   `abs_r == inf` 为假 ⇒ 不会误置 OE）。
void FnEmit::x87RaiseFloatFlags(const std::string& a, const std::string& b, const std::string& r,
                                const std::string& not_zero_den) {
    auto absBits = [&](const std::string& d) {
        const std::string bits = tmp();
        add(bits + " = bitcast double " + d + " to i64");
        const std::string v = tmp();
        add(v + " = and i64 " + bits + ", 9223372036854775807");
        return v;
    };
    const std::string abs_r = absBits(r);
    const std::string inf_r = tmp();
    add(inf_r + " = icmp eq i64 " + abs_r + ", 9218868437227405312");  // 0x7FF0000000000000
    const std::string abs_a = absBits(a);
    const std::string nonfinite_a = tmp();
    add(nonfinite_a + " = icmp uge i64 " + abs_a + ", 9218868437227405312");
    const std::string abs_b = absBits(b);
    const std::string nonfinite_b = tmp();
    add(nonfinite_b + " = icmp uge i64 " + abs_b + ", 9218868437227405312");
    const std::string both_finite = tmp();
    add(both_finite + " = and i1 " + not1(nonfinite_a) + ", " + not1(nonfinite_b));
    std::string oe = tmp();
    add(oe + " = and i1 " + inf_r + ", " + both_finite);
    if (!not_zero_den.empty()) oe = and1(oe, not_zero_den);
    const std::string subnormal = tmp();
    add(subnormal + " = icmp ult i64 " + abs_r + ", 4503599627370496");  // 0x0010000000000000
    const std::string nonzero = tmp();
    add(nonzero + " = icmp ne i64 " + abs_r + ", 0");
    const std::string ue = and1(subnormal, nonzero);
    // 状态字位：OE = 0x0008、UE = 0x0010；都带 ES（0x0080）⇒ 0x88 / 0x90（见 `x87OrStatus`）。
    const std::string oe_m = tmp();
    add(oe_m + " = select i1 " + oe + ", i16 136, i16 0");
    const std::string ue_m = tmp();
    add(ue_m + " = select i1 " + ue + ", i16 144, i16 0");
    const std::string mask = bin("or", "i16", oe_m, ue_m);
    const std::string st = x87LoadU16(x87l::kStatus);
    const std::string nv = tmp();
    add(nv + " = or i16 " + st + ", " + mask);
    x87StoreU16(x87l::kStatus, nv);
}

// 状态字的 TOP 镜像（`exec_fpu.cpp` 的 `syncStatus` 的最后一步；每次 top 变化都要做）。
void FnEmit::x87SyncTop() {
    const std::string top = x87LoadTop();
    const std::string st = x87LoadU16(x87l::kStatus);
    const std::string cleared = tmp();
    add(cleared + " = and i16 " + st + ", -14337");  // ~0x3800
    std::string t16 = tmp();
    add(t16 + " = trunc i32 " + top + " to i16");
    const std::string sh = tmp();
    add(sh + " = shl i16 " + t16 + ", 11");
    const std::string nv = tmp();
    add(nv + " = or i16 " + cleared + ", " + sh);
    x87StoreU16(x87l::kStatus, nv);
}

// 压栈：照 `exec_fpu.cpp` 的 `push()`（含栈上溢 = C1=1 + IE + 退回原状）。
void FnEmit::x87Push(const std::string& val, int known_zero) {
    const std::string top = x87LoadTop();
    const std::string next = bin("and", "i32", bin("sub", "i32", top, "1"), "7");
    // 判据 = `next` 槽的 tag 位是不是 11（empty）
    const std::string tag = x87LoadU16(x87l::kTag);
    const std::string sh = bin("mul", "i32", next, "2");
    std::string sh16 = tmp();
    add(sh16 + " = trunc i32 " + sh + " to i16");
    const std::string lsr = tmp();
    add(lsr + " = lshr i16 " + tag + ", " + sh16);
    const std::string low = tmp();
    add(low + " = and i16 " + lsr + ", 3");
    const std::string is_empty = tmp();
    add(is_empty + " = icmp eq i16 " + low + ", 3");
    const std::string id = std::to_string(label_id_++);
    add("br i1 " + is_empty + ", label %x87p_ok_" + id + ", label %x87p_ovf_" + id);
    // ---- 上溢臂（冷）：C1=1、IE、TOP 镜像、不改栈 ----
    put("x87p_ovf_" + id + ":\n");
    x87SetCC("false", "true", "false", "false");
    x87OrStatus("1", "栈上溢：IE（0x0001）+ ES（0x0080）");  // ⛔ 不是 bridge 的 16
    x87SyncTop();
    add("br label %x87p_cont_" + id);
    // ---- 正常臂：top=next、写槽、tag=valid/zero、TOP 镜像 ----
    put("x87p_ok_" + id + ":\n");
    x87StoreTop(next);
    {
        const std::string bytes = bin("shl", "i32", next, "3");
        std::string off = tmp();
        add(off + " = zext i32 " + bytes + " to i64");
        std::string boff = tmp();
        add(boff + " = add i64 " + off + ", " + std::to_string(static_cast<long long>(x87l::kRegs)));
        std::string p = tmp();
        add(p + " = getelementptr i8, ptr %cpu, i64 " + boff);
        add("store double " + val + ", ptr " + p + ", align 8");
    }
    // tag 位：用 `next`（此刻 top 已经是 next ⇒ `x87WriteTagSlot(0, …)` 等价；这里直接按 next 算，
    //   省一次 load —— 但为了与 `x87WriteTagSlot` 的唯一实现保持一致，仍走它（top 已就位）。
    x87WriteTagSlot(0, known_zero);
    x87SyncTop();
    add("br label %x87p_cont_" + id);
    put("x87p_cont_" + id + ":\n");
}

// 弹栈：照 `exec_fpu.cpp` 的 `pop()`（空栈不检查 —— 解释器也不检查，两臂一致）。
void FnEmit::x87Pop() {
    const std::string top = x87LoadTop();
    const std::string sh = bin("mul", "i32", top, "2");
    std::string sh16 = tmp();
    add(sh16 + " = trunc i32 " + sh + " to i16");
    const std::string three = tmp();
    add(three + " = shl i16 3, " + sh16);
    const std::string tag = x87LoadU16(x87l::kTag);
    const std::string nv = tmp();
    add(nv + " = or i16 " + tag + ", " + three);
    x87StoreU16(x87l::kTag, nv);
    const std::string next = bin("and", "i32", bin("add", "i32", top, "1"), "7");
    x87StoreTop(next);
    x87SyncTop();
}

// 已知常数的压栈（tag 位在生成期就定了 ⇒ 省掉 fcmp）
void FnEmit::x87StoreConst(double v) {
    // LLVM IR 的十六进制浮点常量：直接给**位型**（⛔ 不用十进制字面量，免得二次舍入）
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, 8);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(bits));
    x87Push(buf, v == 0.0 ? 1 : 0);
}

std::string FnEmit::x87LoadMemF64(const MemOperand& m) {
    const std::string ea = eaOf(m);
    std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    std::string v = tmp();
    add(v + " = load double, ptr " + p + ", align 1");
    return v;
}

void FnEmit::x87StoreMemF64(const MemOperand& m, const std::string& v) {
    const std::string ea = eaOf(m);
    std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    add("store double " + v + ", ptr " + p + ", align 1");
}

std::string FnEmit::x87LoadMemF32(const MemOperand& m) {
    const std::string ea = eaOf(m);
    std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    std::string f = tmp();
    add(f + " = load float, ptr " + p + ", align 1");
    std::string d = tmp();
    add(d + " = fpext float " + f + " to double");  // m32 → double 是**精确**的
    return d;
}

void FnEmit::x87StoreMemF32(const MemOperand& m, const std::string& v) {
    const std::string ea = eaOf(m);
    std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    std::string f = tmp();
    add(f + " = fptrunc double " + v + " to float");  // 就近偶数（x87 的 fst m32 同样按 RC；本模型固定就近）
    add("store float " + f + ", ptr " + p + ", align 1");
}

// double → 整数：照 `fpu_bridge.cpp` 的 `toI32` / `toI64`
//   · 按控制字的 RC 四档取整（`llvm.roundeven` / `floor` / `ceil` / `trunc`）
//   · 越界 / NaN ⇒ 置 IE + 整数不定值（⛔ 不做裸 `fptosi`：越界是 poison）
// `size` = 2 / 4 → i32 路径（与解释器一致：m16 也走 i32 再截低 16 位）；8 → i64
std::string FnEmit::x87ToInt(const std::string& v, unsigned size) {
    const bool wide = (size == 8);
    const std::string cw = x87LoadU16(x87l::kControl);
    const std::string rc = tmp();
    add(rc + " = and i16 " + cw + ", 3072");  // RC 位 = bit10-11
    const std::string is_near = tmp();
    add(is_near + " = icmp eq i16 " + rc + ", 0");
    const std::string is_down = tmp();
    add(is_down + " = icmp eq i16 " + rc + ", 1024");
    const std::string is_up = tmp();
    add(is_up + " = icmp eq i16 " + rc + ", 2048");
    const std::string rn = tmp();
    // ★ `llvm.rint` = "按**当前舍入模式**取整"（宿主 MXCSR 是就近偶数，且我们从不改它）⇒ 就是
    //   x87 的 RC=最近偶数那一档，而且**不引 libm 调用**（`llvm.roundeven` 在 MSVC 目标上会落到
    //   链接期找不到的 `roundeven` —— 实测 lld-link: undefined symbol）。
    add(rn + " = call double @llvm.rint.f64(double " + v + ")");
    const std::string rd = tmp();
    add(rd + " = call double @llvm.floor.f64(double " + v + ")");
    const std::string ru = tmp();
    add(ru + " = call double @llvm.ceil.f64(double " + v + ")");
    const std::string rz = tmp();
    add(rz + " = call double @llvm.trunc.f64(double " + v + ")");
    const std::string s1 = select1(is_near, "double", rn, rz);
    const std::string s2 = select1(is_down, "double", rd, s1);
    const std::string r = select1(is_up, "double", ru, s2);
    // 区间判据：`r >= lo && r < hi`（NaN 两项都是 false ⇒ 落"越界"，与解释器同）
    const char* lo = wide ? "-9223372036854775808.0" : "-2147483648.0";
    const char* hi = wide ? "9223372036854775808.0" : "2147483648.0";
    const std::string ge = tmp();
    add(ge + " = fcmp oge double " + r + ", " + lo);
    const std::string lt = tmp();
    add(lt + " = fcmp olt double " + r + ", " + hi);
    const std::string in = tmp();
    add(in + " = and i1 " + ge + ", " + lt);
    const std::string safe = select1(in, "double", r, "0.0");
    const std::string conv = tmp();
    add(conv + " = fptosi double " + safe + " to " + (wide ? "i64" : "i32"));
    const std::string bad = not1(in);
    const std::string indef = wide ? "-9223372036854775808" : "-2147483648";
    const std::string res = select1(bad, wide ? "i64" : "i32", indef, conv);
    const std::string ie = tmp();
    // 0x0001 | 0x0080：IE + ES（任务 0；ES = 任一异常位，见 `x87OrStatus`）
    add(ie + " = select i1 " + bad + ", i16 129, i16 0");
    const std::string st = x87LoadU16(x87l::kStatus);
    const std::string nv = tmp();
    add(nv + " = or i16 " + st + ", " + ie);
    x87StoreU16(x87l::kStatus, nv);
    return res;
}

// `fist` / `fistp`：按**当前 RC** 取整写内存（`fisttp` 的"恒朝零"在 `emitX87` 里单独一条路径）
void FnEmit::x87FistStore(const Insn& in) {
    const std::string v = x87LoadSt(0);
    const unsigned size = in.op0().mem.size;
    const std::string iv = x87ToInt(v, size);
    // 写内存（只写 m.size 个字节，小端）
    const std::string ea = eaOf(in.op0().mem);
    std::string e64 = tmp();
    add(e64 + " = zext i32 " + ea + " to i64");
    std::string p = tmp();
    add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
    if (size == 8) {
        add("store i64 " + iv + ", ptr " + p + ", align 1");
    } else if (size == 4) {
        add("store i32 " + iv + ", ptr " + p + ", align 1");
    } else {
        const std::string t = tmp();
        add(t + " = trunc i32 " + iv + " to i16");
        add("store i16 " + t + ", ptr " + p + ", align 1");
    }
}

// 比较的 C0/C2/C3（无序 = C3=C2=C0=1；相等 ⇒ C3；小于 ⇒ C0；大于 ⇒ 全 0）
void FnEmit::emitX87Compare(const Insn& in, bool pop_after, bool quiet) {
    std::string b;
    if (in.op1().kind == OpKind::Reg) {
        b = x87LoadSt(x87StIndex(in.op1(), 1));
    } else if (in.op0().kind == OpKind::Reg) {
        b = x87LoadSt(x87StIndex(in.op0(), 1));
    } else if (in.op0().kind == OpKind::Mem) {
        b = (in.op0().mem.size == 4) ? x87LoadMemF32(in.op0().mem) : x87LoadMemF64(in.op0().mem);
    } else {
        b = x87LoadSt(1);  // 隐式源 = ST(1)
    }
    const std::string a = x87LoadSt(0);
    const std::string uno = tmp();
    add(uno + " = fcmp uno double " + a + ", " + b);
    const std::string eq = tmp();
    add(eq + " = fcmp oeq double " + a + ", " + b);
    const std::string lt = tmp();
    add(lt + " = fcmp olt double " + a + ", " + b);
    const std::string c0 = or1(uno, lt);
    const std::string c3 = or1(uno, eq);
    x87SetCC(c0, "false", uno, c3);
    // IE：`fcom*`（quiet=false）任何 NaN 都置；`fucom*` 只在 **SNaN** 置（与 `x87Compare` 同）
    if (!quiet) {
        const std::string ie = tmp();
        add(ie + " = select i1 " + uno + ", i16 129, i16 0");
        const std::string st = x87LoadU16(x87l::kStatus);
        const std::string nv = tmp();
        add(nv + " = or i16 " + st + ", " + ie);
        x87StoreU16(x87l::kStatus, nv);
    } else {
        // SNaN 判据（quiet 位 = double 尾数的 bit51）：只对 signaling NaN 置 IE
        auto snanOf = [&](const std::string& d) {
            const std::string bitsv = tmp();
            add(bitsv + " = bitcast double " + d + " to i64");
            const std::string absb = tmp();
            add(absb + " = and i64 " + bitsv + ", 9223372036854775807");
            const std::string isnan = tmp();
            add(isnan + " = icmp ugt i64 " + absb + ", 9218868437227405312");  // > 0x7FF0…
            const std::string q = tmp();
            add(q + " = and i64 " + bitsv + ", 2251799813685248");  // 0x0008_0000_0000_0000
            const std::string isq = tmp();
            add(isq + " = icmp ne i64 " + q + ", 0");
            const std::string sn = tmp();
            add(sn + " = and i1 " + isnan + ", " + not1(isq));
            return sn;
        };
        const std::string sn = or1(snanOf(a), snanOf(b));
        const std::string ie = tmp();
        add(ie + " = select i1 " + sn + ", i16 129, i16 0");
        const std::string st = x87LoadU16(x87l::kStatus);
        const std::string nv = tmp();
        add(nv + " = or i16 " + st + ", " + ie);
        x87StoreU16(x87l::kStatus, nv);
    }
    if (pop_after) x87Pop();
}

// `fcomi` / `fcomip` / `fucomi` / `fucomip`：结果进 **EFLAGS**
void FnEmit::emitX87CmpEflags(const Insn& in, bool pop_after, bool quiet) {
    const int i = (in.op1().kind == OpKind::Reg) ? x87StIndex(in.op1(), 0) : x87StIndex(in.op0(), 1);
    const std::string b = x87LoadSt(i);
    const std::string a = x87LoadSt(0);
    const std::string uno = tmp();
    add(uno + " = fcmp uno double " + a + ", " + b);
    const std::string eq = tmp();
    add(eq + " = fcmp oeq double " + a + ", " + b);
    const std::string lt = tmp();
    add(lt + " = fcmp olt double " + a + ", " + b);
    const std::string zf = or1(uno, eq);
    const std::string cf = or1(uno, lt);
    // `exec_fpu.cpp`：OF/SF/AF 清 0，ZF/PF/CF 按比较结果
    const std::uint8_t w = flagsWriteMask(in);
    const std::uint8_t m = wrMaskAt(cur_index_);
    beginFlagWrite(w, m);
    if (m & (1u << kBitZf)) deliverBit(kBitZf, zf);
    if (m & (1u << kBitPf)) deliverBit(kBitPf, uno);
    if (m & (1u << kBitCf)) deliverBit(kBitCf, cf);
    if (m & (1u << kBitOf)) deliverBit(kBitOf, "false");
    if (m & (1u << kBitSf)) deliverBit(kBitSf, "false");
    if (m & (1u << kBitAf)) deliverBit(kBitAf, "false");
    // IE：只有 fcom* 对 QNaN 也置；fucom* 只对 SNaN（这里与 `emitX87Compare` 同口径）
    (void)quiet;
    if (!quiet) {
        const std::string ie = tmp();
        add(ie + " = select i1 " + uno + ", i16 129, i16 0");
        const std::string st = x87LoadU16(x87l::kStatus);
        const std::string nv = tmp();
        add(nv + " = or i16 " + st + ", " + ie);
        x87StoreU16(x87l::kStatus, nv);
    }
    if (pop_after) x87Pop();
}

std::string FnEmit::x87CondValue(const Insn& in) {
    switch (in.op) {
        case Op::Fcmovb: return readBit(kBitCf);
        case Op::Fcmove: return readBit(kBitZf);
        case Op::Fcmovbe: return or1(readBit(kBitCf), readBit(kBitZf));
        case Op::Fcmovu: return readBit(kBitPf);
        case Op::Fcmovnb: return not1(readBit(kBitCf));
        case Op::Fcmovne: return not1(readBit(kBitZf));
        case Op::Fcmovnbe: return and1(not1(readBit(kBitCf)), not1(readBit(kBitZf)));
        case Op::Fcmovnu: return not1(readBit(kBitPf));
        default: return "false";
    }
}

void FnEmit::emitX87Fcmov(const Insn& in) {
    const std::string cond = x87CondValue(in);
    const int i = (in.op1().kind == OpKind::Reg) ? x87StIndex(in.op1(), 1) : x87StIndex(in.op0(), 1);
    // 照 `exec_fpu.cpp`：**条件成立才写**（不成立时连 tag 都不动）⇒ 用分支，不用 select。
    const std::string id = std::to_string(label_id_++);
    add("br i1 " + cond + ", label %x87f_take_" + id + ", label %x87f_cont_" + id);
    put("x87f_take_" + id + ":\n");
    x87StoreSt(0, x87LoadSt(i));
    x87WriteTagSlot(0, -1);
    add("br label %x87f_cont_" + id);
    put("x87f_cont_" + id + ":\n");
}

// 超越函数族：`@lift_x87_sem(ptr %cpu, i32 <Op>)` —— 实现在 `exec_fpu.cpp`（解释器同一份）
void FnEmit::emitX87HelperCall(const Insn& in) {
    syncBeforeHostCall();  // 宿主调用前的既有纪律（tick + 寄存器写回）
    add("call void @lift_x87_sem(ptr %cpu, i32 " + std::to_string(static_cast<int>(in.op)) + ")");
    stats_->used_x87_sem = true;
    ++stats_->x87_helper_sites;
}

// 二元算术（非 p 形态）：照 `exec_fpu.cpp` 的 `arith()`
void FnEmit::emitX87Arith(const Insn& in) {
    std::string a;
    std::string b;
    int dst = 0;
    if (in.op0().kind == OpKind::Mem) {
        b = (in.op0().mem.size == 4) ? x87LoadMemF32(in.op0().mem) : x87LoadMemF64(in.op0().mem);
        a = x87LoadSt(0);
        dst = 0;
    } else {
        dst = static_cast<int>(regSpec(in.op0().reg).index);
        a = x87LoadSt(dst);
        if (in.op1().kind == OpKind::Reg) {
            b = x87LoadSt(static_cast<int>(regSpec(in.op1().reg).index));
        } else if (in.op1().kind == OpKind::Mem) {
            b = (in.op1().mem.size == 4) ? x87LoadMemF32(in.op1().mem) : x87LoadMemF64(in.op1().mem);
        } else {
            b = x87LoadSt(0);
        }
    }
    std::string r;
    switch (in.op) {
        case Op::Fadd: r = bin("fadd", "double", a, b); break;
        case Op::Fsub: r = bin("fsub", "double", a, b); break;
        case Op::Fsubr: r = bin("fsub", "double", b, a); break;
        case Op::Fmul: r = bin("fmul", "double", a, b); break;
        case Op::Fdiv: r = bin("fdiv", "double", a, b); break;
        default: r = bin("fdiv", "double", b, a); break;  // Fdivr
    }
    if (in.op == Op::Fdiv || in.op == Op::Fdivr) {
        // 照 `x87Div`：**除数为 0** 时 —— 分子是 0 或 NaN ⇒ IE；否则 ⇒ ZE。
        const std::string den = (in.op == Op::Fdiv) ? b : a;
        const std::string num = (in.op == Op::Fdiv) ? a : b;
        const std::string dz = tmp();
        add(dz + " = fcmp oeq double " + den + ", 0.0");
        const std::string num_zero = tmp();
        add(num_zero + " = fcmp oeq double " + num + ", 0.0");
        const std::string num_nan = tmp();
        add(num_nan + " = fcmp uno double " + num + ", " + num);
        const std::string bad = or1(num_zero, num_nan);
        const std::string ie_cond = and1(dz, bad);
        const std::string ze_cond = and1(dz, not1(bad));
        const std::string ie = tmp();
        // 0x0001 | 0x0080：IE + ES（任务 0）
        add(ie + " = select i1 " + ie_cond + ", i16 129, i16 0");
        const std::string ze = tmp();
        // 0x0004 | 0x0080：ZE + ES（任务 0）
        add(ze + " = select i1 " + ze_cond + ", i16 132, i16 0");
        const std::string st = x87LoadU16(x87l::kStatus);
        const std::string with_ie = tmp();
        add(with_ie + " = or i16 " + st + ", " + ie);
        const std::string with_ze = tmp();
        add(with_ze + " = or i16 " + with_ie + ", " + ze);
        x87StoreU16(x87l::kStatus, with_ze);
        // ★ 任务 0：OE / UE 与解释器**同一份判据**（`b == 0` 的 inf 是 ZE，⛔ 不是上溢）。
        //   ⚠ 这里**不 return**：结果照旧要 `x87StoreSt` / `x87WriteTagSlot` 落盘。
        x87RaiseFloatFlags(a, b, r, not1(dz));
    } else {
        x87RaiseFloatFlags(a, b, r);
    }
    x87StoreSt(dst, r);
    x87WriteTagSlot(dst, -1);
}

// ---------------------------------------------------------------------------------------
// x87 的 10 字节扩展精度内存格式（`fpu_bridge.cpp:27-50` / `:52-...`）
// ---------------------------------------------------------------------------------------
// ★ 为什么字面量全是十进制：`add()` 直接把字符串拼进 IR，i64 的十六进制字面量在 LLVM 文本里
//   不认 `0x` 前缀；这里用常量表把每个魔数写成十进制并标注原值（`⛔ 不许改值`）。
std::string FnEmit::m80ToDouble(const std::string& p) {
    const std::string sig = tmp();
    add(sig + " = load i64, ptr " + p + ", align 1");
    const std::string p8 = tmp();
    add(p8 + " = getelementptr i8, ptr " + p + ", i64 8");
    const std::string se = tmp();
    add(se + " = load i16, ptr " + p8 + ", align 1");
    const std::string negb = tmp();
    add(negb + " = and i16 " + se + ", -32768");  // 0x8000
    const std::string neg = tmp();
    add(neg + " = icmp ne i16 " + negb + ", 0");
    const std::string e16 = tmp();
    add(e16 + " = and i16 " + se + ", 32767");  // 0x7FFF
    const std::string e32 = tmp();
    add(e32 + " = zext i16 " + e16 + " to i32");
    const std::string sgn64 = select1(neg, "i64", "-9223372036854775808", "0");  // 1<<63
    // ---- NaN / Inf（`e == 0x7FFF`）----
    const std::string e_all = tmp();
    add(e_all + " = icmp eq i32 " + e32 + ", 32767");
    const std::string sh1 = tmp();
    add(sh1 + " = shl i64 " + sig + ", 1");
    const std::string is_inf = tmp();
    add(is_inf + " = icmp eq i64 " + sh1 + ", 0");
    const std::string fs = tmp();
    add(fs + " = lshr i64 " + sig + ", 11");
    const std::string fm = tmp();
    add(fm + " = and i64 " + fs + ", 4503599627370495");  // 0xFFFFFFFFFFFFF
    const std::string fz = tmp();
    add(fz + " = icmp eq i64 " + fm + ", 0");
    const std::string fr = select1(fz, "i64", "2251799813685248", fm);  // 0x8000000000000
    const std::string nb0 = tmp();
    add(nb0 + " = or i64 " + fr + ", 9218868437227405312");  // 0x7FF0000000000000
    const std::string nanb = tmp();
    add(nanb + " = or i64 " + nb0 + ", " + sgn64);
    const std::string infb = tmp();
    add(infb + " = or i64 9218868437227405312, " + sgn64);
    const std::string spb = select1(is_inf, "i64", infb, nanb);
    // ---- 零（`e == 0 && sig == 0`）----
    const std::string zs = tmp();
    add(zs + " = icmp eq i64 " + sig + ", 0");
    const std::string ze = tmp();
    add(ze + " = icmp eq i32 " + e32 + ", 0");
    const std::string is_zero = and1(zs, ze);
    // ---- 有限（`biased = (e==0) ? 1 : e`；`v = sig · 2^(biased-16383-63)`）----
    const std::string biased = select1(ze, "i32", "1", e32);
    const std::string m = tmp();
    add(m + " = uitofp i64 " + sig + " to double");
    const std::string ex = bin("sub", "i32", biased, "16446");  // 16383 + 63
    const std::string lv = tmp();
    add(lv + " = call double @llvm.ldexp.f64(double " + m + ", i32 " + ex + ")");
    stats_->used_ldexp = true;
    const std::string nlv = tmp();
    add(nlv + " = fneg double " + lv);
    const std::string fin = select1(neg, "double", nlv, lv);
    const std::string zv = tmp();
    add(zv + " = bitcast i64 " + sgn64 + " to double");
    const std::string sv = tmp();
    add(sv + " = bitcast i64 " + spb + " to double");
    const std::string nz = select1(is_zero, "double", zv, fin);
    return select1(e_all, "double", sv, nz);
}

void FnEmit::doubleToM80(const std::string& v, const std::string& p) {
    const std::string bits = tmp();
    add(bits + " = bitcast double " + v + " to i64");
    const std::string nb = tmp();
    add(nb + " = lshr i64 " + bits + ", 63");
    const std::string neg = tmp();
    add(neg + " = icmp ne i64 " + nb + ", 0");
    const std::string ex = tmp();
    add(ex + " = lshr i64 " + bits + ", 52");
    const std::string e64 = tmp();
    add(e64 + " = and i64 " + ex + ", 2047");  // 0x7FF
    const std::string e32 = tmp();
    add(e32 + " = trunc i64 " + e64 + " to i32");
    const std::string frac = tmp();
    add(frac + " = and i64 " + bits + ", 4503599627370495");  // 0xFFFFFFFFFFFFF
    // 正规：signif = 1<<63 | frac<<11；se = e + 15360（= 16383 - 1023）
    const std::string fs = tmp();
    add(fs + " = shl i64 " + frac + ", 11");
    const std::string msb = tmp();
    add(msb + " = or i64 9223372036854775808, " + fs);
    const std::string se_n = bin("add", "i32", e32, "15360");
    // 次正规（e==0 && frac!=0）：先规格化（`fpu_bridge.cpp:67-75` 的 while）
    //   sh = clz64(frac) - 11 = 52 - floor(log2(frac))；signif = 1<<63 | ((frac<<sh) & mask)<<11
    //   se = 16383 - 1022 - sh = 15361 - sh
    const std::string lz = tmp();
    add(lz + " = call i64 @llvm.ctlz.i64(i64 " + frac + ", i1 false)");
    stats_->used_ctlz64 = true;
    const std::string sh = tmp();
    add(sh + " = sub i64 " + lz + ", 11");
    const std::string sh32 = tmp();
    add(sh32 + " = trunc i64 " + sh + " to i32");
    const std::string fsh = tmp();
    add(fsh + " = shl i64 " + frac + ", " + sh);
    const std::string fshm = tmp();
    add(fshm + " = and i64 " + fsh + ", 4503599627370495");
    const std::string fsh11 = tmp();
    add(fsh11 + " = shl i64 " + fshm + ", 11");
    const std::string ms = tmp();
    add(ms + " = or i64 9223372036854775808, " + fsh11);
    const std::string se_s = bin("sub", "i32", "15361", sh32);
    // Inf / NaN：se = 0x7FFF；signif = 1<<63 | (frac==0 ? 0 : frac<<11)
    const std::string fz = tmp();
    add(fz + " = icmp eq i64 " + frac + ", 0");
    const std::string fsp = select1(fz, "i64", "0", fs);
    const std::string msp = tmp();
    add(msp + " = or i64 9223372036854775808, " + fsp);
    // ---- 组装 ----
    const std::string is_special = bin("icmp eq", "i32", e32, "2047");
    const std::string is_sub = and1(bin("icmp eq", "i32", e32, "0"), not1(fz));
    const std::string is_zero = and1(bin("icmp eq", "i32", e32, "0"), fz);
    const std::string sig1 = select1(is_special, "i64", msp, msb);
    const std::string sig2 = select1(is_zero, "i64", "0", sig1);
    const std::string sig3 = select1(is_sub, "i64", ms, sig2);
    const std::string se1 = select1(is_special, "i32", "32767", se_n);
    const std::string se2 = select1(is_sub, "i32", se_s, se1);
    const std::string se3 = select1(is_zero, "i32", "0", se2);
    const std::string negb = select1(neg, "i32", "-32768", "0");  // 0x8000
    const std::string sef = bin("or", "i32", se3, negb);
    add("store i64 " + sig3 + ", ptr " + p + ", align 1");
    const std::string p8 = tmp();
    add(p8 + " = getelementptr i8, ptr " + p + ", i64 8");
    const std::string se16 = tmp();
    add(se16 + " = trunc i32 " + sef + " to i16");
    add("store i16 " + se16 + ", ptr " + p8 + ", align 1");
}

// 保存环境 / 保存区（`exec_fpu.cpp:337-367`：doSaveEnv + doFnsave + doFninit）
void FnEmit::emitX87SaveEnv(const MemOperand& m, bool with_regs) {
    x87SyncTop();  // `syncStatus`：状态字的 TOP 镜像（`exec_fpu.cpp:1425` 先 sync 再 save）
    const std::string p = memPtrFor(eaOf(m));
    auto store_u16_as_u32 = [&](std::uint64_t off, const std::string& v16) {
        const std::string z = tmp();
        add(z + " = zext i16 " + v16 + " to i32");
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string((long long)off));
        add("store i32 " + z + ", ptr " + q + ", align 1");
    };
    store_u16_as_u32(0, x87LoadU16(x87l::kControl));
    store_u16_as_u32(4, x87LoadU16(x87l::kStatus));
    store_u16_as_u32(8, x87LoadU16(x87l::kTag));
    for (int i = 12; i <= 24; i += 4) {  // FIP / FCS+FOP / FDP / FDS：解释器一律写 0
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string(i));
        add("store i32 0, ptr " + q + ", align 1");
    }
    if (!with_regs) return;
    for (int i = 0; i < 8; ++i) {
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string(28 + 10 * i));
        doubleToM80(x87LoadSt(i), q);
    }
    // `doFnsave` 之后 FPU 处于 init 状态（`exec_fpu.cpp:366` → `doFninit`：`X87State::reset()`）
    x87StoreU16(x87l::kControl, "956");  // 0x037F
    x87StoreU16(x87l::kStatus, "0");
    x87StoreTop("0");
    x87StoreU16(x87l::kTag, "-1");  // 0xFFFF
    for (int i = 0; i < 8; ++i) {
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr %cpu, i64 " +
            std::to_string(static_cast<long long>(x87l::kRegs + 8u * static_cast<unsigned>(i))));
        add("store double 0.0, ptr " + q + ", align 8");
    }
}

// 恢复环境 / 保存区（`exec_fpu.cpp:347-353` 的 doLoadEnv + `:369-379` 的 doFrstor）
void FnEmit::emitX87RestoreEnv(const MemOperand& m, bool with_regs) {
    const std::string p = memPtrFor(eaOf(m));
    auto load_u16 = [&](std::uint64_t off) {
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string((long long)off));
        const std::string v = tmp();
        add(v + " = load i16, ptr " + q + ", align 1");
        return v;
    };
    x87StoreU16(x87l::kControl, load_u16(0));
    const std::string st = load_u16(4);
    x87StoreU16(x87l::kStatus, st);
    x87StoreU16(x87l::kTag, load_u16(8));
    const std::string sh = tmp();
    add(sh + " = lshr i16 " + st + ", 11");
    const std::string t7 = tmp();
    add(t7 + " = and i16 " + sh + ", 7");
    const std::string top = tmp();
    add(top + " = zext i16 " + t7 + " to i32");
    x87StoreTop(top);  // ★ 必须在读寄存器**之前**（`phys(i)` 依赖 top）
    if (!with_regs) return;
    for (int i = 0; i < 8; ++i) {
        const std::string q = tmp();
        add(q + " = getelementptr i8, ptr " + p + ", i64 " + std::to_string(28 + 10 * i));
        x87StoreSt(i, m80ToDouble(q));
        // ★ `doFrstor`（`exec_fpu.cpp:369-379`）**不写 tag**：tag 来自环境区（上面已 store）。
        //   ⛔ 不要在这里 `x87WriteTagSlot` —— 那会把环境里的 tag 覆盖成 valid。
    }
    x87StoreTop(top);  // `exec_fpu.cpp:378` 再算一次（值相同，照抄）
}

// `fld` / `fst(p)` 的 10 字节扩展精度内存形态（`exec_fpu.cpp:1266-1304` + `x87LoadMem(..,10)`）
void FnEmit::emitX87(const Insn& in) {
    noteDabiCpuUse();  // x87 的 inline / helper / raw GEP 都引用 %cpu（D 体按需派生）
    ++stats_->x87_inline_sites;
    switch (in.op) {
        // ---- 压栈族 ----
        case Op::Fld: {
            if (in.op0().kind == OpKind::Reg) {
                const int i = x87StIndex(in.op0(), 0);
                x87Push(x87LoadSt(i), -1);
            } else if (in.op0().mem.size == 4) {
                x87Push(x87LoadMemF32(in.op0().mem), -1);
            } else if (in.op0().mem.size == 10) {
                // ★ 2026-11-15：10 字节扩展精度（`x87LoadMem(..,10)` → `m80ToDouble`）
                const std::string ea = eaOf(in.op0().mem);
                const std::string e64 = tmp();
                add(e64 + " = zext i32 " + ea + " to i64");
                const std::string p = tmp();
                add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
                x87Push(m80ToDouble(p), -1);
            } else {
                x87Push(x87LoadMemF64(in.op0().mem), -1);
            }
            return;
        }
        case Op::Fild: {
            const MemOperand& m = in.op0().mem;
            const std::string ea = eaOf(m);
            std::string e64 = tmp();
            add(e64 + " = zext i32 " + ea + " to i64");
            std::string p = tmp();
            add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
            std::string v;
            if (m.size == 2) {
                const std::string l = tmp();
                add(l + " = load i16, ptr " + p + ", align 1");
                const std::string s = tmp();
                add(s + " = sext i16 " + l + " to i32");
                v = tmp();
                add(v + " = sitofp i32 " + s + " to double");
            } else if (m.size == 4) {
                const std::string l = tmp();
                add(l + " = load i32, ptr " + p + ", align 1");
                v = tmp();
                add(v + " = sitofp i32 " + l + " to double");
            } else {
                const std::string l = tmp();
                add(l + " = load i64, ptr " + p + ", align 1");
                v = tmp();
                add(v + " = sitofp i64 " + l + " to double");
            }
            x87Push(v, -1);
            return;
        }
        case Op::Fldz: x87StoreConst(0.0); return;
        case Op::Fld1: x87StoreConst(1.0); return;
        case Op::Fldpi: x87StoreConst(3.14159265358979323846); return;
        case Op::Fldln2: x87StoreConst(0.69314718055994530942); return;
        case Op::Fldlg2: x87StoreConst(0.30102999566398119521); return;
        case Op::Fldl2e: x87StoreConst(1.44269504088896340736); return;
        case Op::Fldl2t: x87StoreConst(3.32192809488736234787); return;
        // ---- 落盘族 ----
        case Op::Fst:
        case Op::Fstp: {
            const std::string v = x87LoadSt(0);
            if (in.op0().kind == OpKind::Reg) {
                const int i = x87StIndex(in.op0(), 0);
                if (i != 0) {
                    x87StoreSt(i, v);
                    x87WriteTagSlot(i, -1);
                }
            } else if (in.op0().mem.size == 4) {
                x87StoreMemF32(in.op0().mem, v);
            } else if (in.op0().mem.size == 10) {
                // ★ 2026-11-15：10 字节扩展精度（`x87StoreMem(..,10)` → `doubleToM80`）
                const std::string ea = eaOf(in.op0().mem);
                const std::string e64 = tmp();
                add(e64 + " = zext i32 " + ea + " to i64");
                const std::string p = tmp();
                add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
                doubleToM80(v, p);
            } else {
                x87StoreMemF64(in.op0().mem, v);
            }
            if (in.op == Op::Fstp) x87Pop();
            return;
        }
        case Op::Fist:
        case Op::Fistp:
        case Op::Fisttp: {
            if (in.op == Op::Fisttp) {
                // `fisttp` 恒朝零：临时把 RC 写成 3 是**不对**的（那是状态字的一部分）
                // ⇒ 用 `llvm.trunc` 单独一条路径（与 `x87ToI32Trunc` 同语义）。
                const std::string v = x87LoadSt(0);
                const unsigned size = in.op0().mem.size;
                const bool wide = (size == 8);
                const std::string t0 = tmp();
                add(t0 + " = call double @llvm.trunc.f64(double " + v + ")");
                const char* lo = wide ? "-9223372036854775808.0" : "-2147483648.0";
                const char* hi = wide ? "9223372036854775808.0" : "2147483648.0";
                const std::string ge = tmp();
                add(ge + " = fcmp oge double " + t0 + ", " + lo);
                const std::string lt = tmp();
                add(lt + " = fcmp olt double " + t0 + ", " + hi);
                const std::string inr = tmp();
                add(inr + " = and i1 " + ge + ", " + lt);
                const std::string safe = select1(inr, "double", t0, "0.0");
                const std::string conv = tmp();
                add(conv + " = fptosi double " + safe + " to " + (wide ? "i64" : "i32"));
                const std::string indef = wide ? "-9223372036854775808" : "-2147483648";
                const std::string iv = select1(not1(inr), wide ? "i64" : "i32", indef, conv);
                const std::string ie = tmp();
                add(ie + " = select i1 " + not1(inr) + ", i16 129, i16 0");
                const std::string st = x87LoadU16(x87l::kStatus);
                const std::string nv = tmp();
                add(nv + " = or i16 " + st + ", " + ie);
                x87StoreU16(x87l::kStatus, nv);
                // 写内存
                const std::string ea = eaOf(in.op0().mem);
                std::string e64 = tmp();
                add(e64 + " = zext i32 " + ea + " to i64");
                std::string p = tmp();
                add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
                if (wide) {
                    add("store i64 " + iv + ", ptr " + p + ", align 1");
                } else if (size == 4) {
                    add("store i32 " + iv + ", ptr " + p + ", align 1");
                } else {
                    const std::string tr = tmp();
                    add(tr + " = trunc i32 " + iv + " to i16");
                    add("store i16 " + tr + ", ptr " + p + ", align 1");
                }
                x87Pop();
                return;
            }
            x87FistStore(in);
            if (in.op == Op::Fistp) x87Pop();
            return;
        }
        // ---- 四则 ----
        case Op::Fadd:
        case Op::Fsub:
        case Op::Fsubr:
        case Op::Fmul:
        case Op::Fdiv:
        case Op::Fdivr:
            emitX87Arith(in);
            return;
        case Op::Faddp:
        case Op::Fsubp:
        case Op::Fsubrp:
        case Op::Fmulp:
        case Op::Fdivp:
        case Op::Fdivrp: {
            // `faddp st(i), st` ⇒ ST(i) = ST(i) op ST0，然后 pop（照 `exec_fpu.cpp` 的重写）
            const int i = (in.op0().kind == OpKind::Reg) ? static_cast<int>(regSpec(in.op0().reg).index) : 1;
            const std::string a = x87LoadSt(i);
            const std::string b = x87LoadSt(0);
            std::string r;
            switch (in.op) {
                case Op::Faddp: r = bin("fadd", "double", a, b); break;
                case Op::Fsubp: r = bin("fsub", "double", a, b); break;
                case Op::Fsubrp: r = bin("fsub", "double", b, a); break;
                case Op::Fmulp: r = bin("fmul", "double", a, b); break;
                case Op::Fdivp: r = bin("fdiv", "double", a, b); break;
                default: r = bin("fdiv", "double", b, a); break;
            }
            // ★ 任务 0：OE / UE（解释器走 `x87Div`/`x87Add`… 的同一份判据）
            x87RaiseFloatFlags(a, b, r);
            x87StoreSt(i, r);
            x87WriteTagSlot(i, -1);
            x87Pop();
            return;
        }
        case Op::Fiadd:
        case Op::Fisub:
        case Op::Fisubr:
        case Op::Fimul:
        case Op::Fidiv:
        case Op::Fidivr: {
            const MemOperand& m = in.op0().mem;
            const std::string ea = eaOf(m);
            std::string e64 = tmp();
            add(e64 + " = zext i32 " + ea + " to i64");
            std::string p = tmp();
            add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
            std::string b;
            if (m.size == 2) {
                const std::string l = tmp();
                add(l + " = load i16, ptr " + p + ", align 1");
                const std::string s = tmp();
                add(s + " = sext i16 " + l + " to i32");
                b = tmp();
                add(b + " = sitofp i32 " + s + " to double");
            } else if (m.size == 4) {
                const std::string l = tmp();
                add(l + " = load i32, ptr " + p + ", align 1");
                b = tmp();
                add(b + " = sitofp i32 " + l + " to double");
            } else {
                const std::string l = tmp();
                add(l + " = load i64, ptr " + p + ", align 1");
                b = tmp();
                add(b + " = sitofp i64 " + l + " to double");
            }
            const std::string a = x87LoadSt(0);
            std::string r;
            switch (in.op) {
                case Op::Fiadd: r = bin("fadd", "double", a, b); break;
                case Op::Fisub: r = bin("fsub", "double", a, b); break;
                case Op::Fisubr: r = bin("fsub", "double", b, a); break;
                case Op::Fimul: r = bin("fmul", "double", a, b); break;
                case Op::Fidiv: r = bin("fdiv", "double", a, b); break;
                default: r = bin("fdiv", "double", b, a); break;
            }
            // ★ 任务 0：OE / UE（与解释器 `integerArith` → `x87Div`/`x87Add`… 同一份判据）
            x87RaiseFloatFlags(a, b, r);
            x87StoreSt(0, r);
            x87WriteTagSlot(0, -1);
            return;
        }
        // ---- 比较 ----
        case Op::Fcom: emitX87Compare(in, false, false); return;
        case Op::Fcomp: emitX87Compare(in, true, false); return;
        case Op::Fucom: emitX87Compare(in, false, true); return;
        case Op::Fucomp: emitX87Compare(in, true, true); return;
        case Op::Fcompp:
            emitX87Compare(in, false, false);
            x87Pop();
            x87Pop();
            return;
        case Op::Fucompp:
            emitX87Compare(in, false, true);
            x87Pop();
            x87Pop();
            return;
        case Op::Ftst: {
            const std::string a = x87LoadSt(0);
            const std::string uno = tmp();
            add(uno + " = fcmp uno double " + a + ", 0.0");
            const std::string eq = tmp();
            add(eq + " = fcmp oeq double " + a + ", 0.0");
            const std::string lt = tmp();
            add(lt + " = fcmp olt double " + a + ", 0.0");
            x87SetCC(or1(uno, lt), "false", uno, or1(uno, eq));
            const std::string ie = tmp();
            add(ie + " = select i1 " + uno + ", i16 1, i16 0");
            const std::string st = x87LoadU16(x87l::kStatus);
            const std::string nv = tmp();
            add(nv + " = or i16 " + st + ", " + ie);
            x87StoreU16(x87l::kStatus, nv);
            return;
        }
        case Op::Fcomi: emitX87CmpEflags(in, false, false); return;
        case Op::Fcomip: emitX87CmpEflags(in, true, false); return;
        case Op::Fucomi: emitX87CmpEflags(in, false, true); return;
        case Op::Fucomip: emitX87CmpEflags(in, true, true); return;
        case Op::Fcmovb:
        case Op::Fcmove:
        case Op::Fcmovbe:
        case Op::Fcmovu:
        case Op::Fcmovnb:
        case Op::Fcmovne:
        case Op::Fcmovnbe:
        case Op::Fcmovnu:
            emitX87Fcmov(in);
            return;
        // ---- 控制 / 状态字 ----
        case Op::Fnstsw: {
            x87SyncTop();  // = `syncStatus` 的 TOP 部分（挂账异常位在这一层不存在）
            const std::string sw = x87LoadU16(x87l::kStatus);
            const std::string z = tmp();
            add(z + " = zext i16 " + sw + " to i32");
            if (in.op0().kind == OpKind::Reg) {
                writeRegValue(in.op0().reg, z);
            } else if (in.op0().kind == OpKind::Mem) {
                const std::string ea = eaOf(in.op0().mem);
                std::string e64 = tmp();
                add(e64 + " = zext i32 " + ea + " to i64");
                std::string p = tmp();
                add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
                add("store i16 " + sw + ", ptr " + p + ", align 1");
            } else {
                writeRegValue(Reg::AX, z);
            }
            return;
        }
        case Op::Fldcw: {
            const std::string ea = eaOf(in.op0().mem);
            std::string e64 = tmp();
            add(e64 + " = zext i32 " + ea + " to i64");
            std::string p = tmp();
            add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
            const std::string cw = tmp();
            add(cw + " = load i16, ptr " + p + ", align 1");
            x87StoreU16(x87l::kControl, cw);
            return;
        }
        case Op::Fnstcw: {
            const std::string cw = x87LoadU16(x87l::kControl);
            const std::string ea = eaOf(in.op0().mem);
            std::string e64 = tmp();
            add(e64 + " = zext i32 " + ea + " to i64");
            std::string p = tmp();
            add(p + " = getelementptr i8, ptr %mem, i64 " + e64);
            add("store i16 " + cw + ", ptr " + p + ", align 1");
            return;
        }
        // ---- 栈操作 ----
        case Op::Fxch: {
            const int i = (in.op0().kind == OpKind::Reg) ? static_cast<int>(regSpec(in.op0().reg).index) : 1;
            const std::string v0 = x87LoadSt(0);
            const std::string v1 = x87LoadSt(i);
            x87StoreSt(0, v1);
            x87StoreSt(i, v0);
            return;
        }
        case Op::Ffree: {
            const int i = (in.op0().kind == OpKind::Reg) ? static_cast<int>(regSpec(in.op0().reg).index) : 0;
            x87SetTagEmpty(i);
            return;
        }
        case Op::Fdecstp:
        case Op::Fincstp: {
            const std::string top = x87LoadTop();
            // `fdecstp` = (top + 7) & 7；`fincstp` = (top + 1) & 7（与 `exec_fpu.cpp` 同一条）
            const char* d = (in.op == Op::Fdecstp) ? "7" : "1";
            x87StoreTop(bin("add", "i32", top, d));
            x87SyncTop();
            return;
        }
        // ---- 状态字 / 控制字 ----
        case Op::Fninit: {
            // 照 `X87State::reset()`：8 个槽清零、控制字回 0x037F、状态字 0、top 0、tag 全 empty。
            // ⚠ 解释器的 `reset()` 会 `memset(regs)` ⇒ 这里也必须清（否则 `fninit; fstp` 的载荷不同）。
            for (int k = 0; k < 8; ++k) {
                const std::string p = tmp();
                add(p + " = getelementptr i8, ptr %cpu, i64 " +
                    std::to_string(static_cast<long long>(x87l::kRegs + 8ull * static_cast<unsigned>(k))));
                add("store double 0.0, ptr " + p + ", align 8");
            }
            x87StoreU16(x87l::kControl, "959");  // 0x037F
            x87StoreU16(x87l::kStatus, "0");
            x87StoreTop("0");
            x87StoreU16(x87l::kTag, "-1");  // 0xFFFF
            return;
        }
        case Op::Fclex: {
            // 清 IE/DE/ZE/OE/UE/PE/SF/ES = 低 8 位（与 `exec_fpu.cpp` 同一条掩码）
            const std::string st = x87LoadU16(x87l::kStatus);
            const std::string nv = tmp();
            add(nv + " = and i16 " + st + ", -256");  // ~0x00FF
            x87StoreU16(x87l::kStatus, nv);
            return;
        }
        // ---- 一元 ----
        case Op::Fchs: {
            const std::string v = x87LoadSt(0);
            const std::string r = tmp();
            add(r + " = fneg double " + v);
            x87StoreSt(0, r);
            x87WriteTagSlot(0, -1);
            return;
        }
        case Op::Fabs: {
            const std::string v = x87LoadSt(0);
            const std::string r = tmp();
            add(r + " = call double @llvm.fabs.f64(double " + v + ")");
            x87StoreSt(0, r);
            x87WriteTagSlot(0, -1);
            return;
        }
        case Op::Fsqrt: {
            const std::string v = x87LoadSt(0);
            const std::string neg = tmp();
            add(neg + " = fcmp olt double " + v + ", 0.0");
            const std::string r = tmp();
            add(r + " = call double @llvm.sqrt.f64(double " + v + ")");
            const std::string ie = tmp();
            add(ie + " = select i1 " + neg + ", i16 129, i16 0");
            const std::string st = x87LoadU16(x87l::kStatus);
            const std::string nv = tmp();
            add(nv + " = or i16 " + st + ", " + ie);
            x87StoreU16(x87l::kStatus, nv);
            x87StoreSt(0, r);
            x87WriteTagSlot(0, -1);
            return;
        }
        case Op::Frndint: {
            const std::string v = x87LoadSt(0);
            const std::string r = x87ToInt(v, 8);  // 复用 RC 四档（返回 i64）
            const std::string back = tmp();
            add(back + " = sitofp i64 " + r + " to double");
            x87StoreSt(0, back);
            x87WriteTagSlot(0, -1);
            return;
        }
        case Op::Fwait:
        case Op::Fnop: return;
        // ---- 超越函数族：宿主 helper（解释器的同一份实现）----
        case Op::Fsin:
        case Op::Fcos:
        case Op::Fsincos:
        case Op::Fptan:
        case Op::Fpatan:
        case Op::Fyl2x:
        case Op::Fyl2xp1:
        case Op::F2xm1:
        case Op::Fscale:
        case Op::Fprem:
        case Op::Fprem1:
        case Op::Fxtract:
        case Op::Fxam: emitX87HelperCall(in); return;
        // ---- 环境 / 保存区（2026-11-15：`lift_one` → 0，改成内联的 28B/108B 读写）----
        //   `exec_fpu.cpp:1412-1433` 的四个 case 逐条照抄：`fnsave` 之后 FPU 处于 init 状态。
        case Op::Fldenv:
            if (in.op0().kind != OpKind::Mem) { emitTrap(in, "fldenv 只支持内存操作数"); return; }
            emitX87RestoreEnv(in.op0().mem, /*with_regs=*/false);
            return;
        case Op::Fnstenv:
            if (in.op0().kind != OpKind::Mem) { emitTrap(in, "fnstenv 只支持内存操作数"); return; }
            emitX87SaveEnv(in.op0().mem, /*with_regs=*/false);
            return;
        case Op::Fsave:
        case Op::Fnsave:
            if (in.op0().kind != OpKind::Mem) { emitTrap(in, "fnsave 只支持内存操作数"); return; }
            emitX87SaveEnv(in.op0().mem, /*with_regs=*/true);
            return;
        case Op::Frstor:
            if (in.op0().kind != OpKind::Mem) { emitTrap(in, "frstor 只支持内存操作数"); return; }
            emitX87RestoreEnv(in.op0().mem, /*with_regs=*/true);
            return;
        default:
            // `unsupportedReasonOf` 应当把这些挡在 `lift_one` 路上（生成器内部不一致 ⇒ 响亮 trap）
            emitTrap(in, "x87 族：覆盖判定漏了这条（生成器内部不一致）");
            return;
    }
}

void FnEmit::emitBlock(const GenBlock& block) {
    // ★ G3 修的一个**既有**缺陷：`trapped_` 的语义是"**本块**里已经发过 `unreachable`，后面不许再发
    //   指令"（P5：`unreachable` 之后跟指令 = 非法 IR）。但它原来是**跨块**留着的 ⇒ 只要某个块以
    //   停机类指令（`hlt/int3/int` 的 `lift_one(terminating=true)`）收尾，同一函数里**后面每个块**
    //   都会在 `if (trapped_) return;` 处提前返回 ⇒ 块没有终结指令 ⇒ clang 报
    //   `expected instruction opcode`（G3 实测：`bb_50C5C6` 是 `int`，紧随其后的 `bb_50C694` 就断了）。
    //   每个基本块是独立的 IR 块 ⇒ 这里按块复位。
    trapped_ = false;
    cur_block_ea_ = block.ea;
    // ★ E2 / S2：块入口的寄存器状态**来自调用方**（`%st`），缓存必须空起步 ——
    //   跨块复用一个"只在本块里定义过"的 SSA 值会用到不支配本块的值（非法 IR，且语义错）。
    seeded_ = 0;  // 块入口的作废不是"seed 丢失"（`invalidateRegs` 只在有 pending seed 时记）
    written_this_block_ = 0;  // ★ P2b-3 / M2：块内写过的槽（M2 的判据；`invalidateRegs` 不清它）
    invalidateRegs();
    // ★ P2b v1：specialized body 的 live-in 由 `loadReg` 惰性登记（不在这里预装 9 条 load）。
    //   原 P2a 的 9 load 是 v0b 形状；v1 只按实际读到的槽建 `%g_<F>_in` 字段。
    // ★ A（`--gpr-ssa`，**只做 load 侧**）：目标 Q 的 **guest 级**前驱恰好一个 P 且
    //   `cacheFree(P→Q)` ⇒ 用 P 的出口快照**恢复 0..7 的干净值**（不碰 flush：store 一条不变）。
    //   slot 8 / `st_gep_` 不跨（上面 `invalidateRegs()` 已清；slot 8 由本块 `need_in` 重新决定）。
    //   `--gpr-ssa-stats` 且 A OFF 时只推演"会省哪些 entry load"，一个字节 IR 都不改。
    if (a_on_ || ssa_stats_ != nullptr) {
        // ★ 判据只有一份：这里只挑一个**候选前驱**（最早的那个），"恰好一个前驱且就是它" 由
        //   `cacheFreeCore` 自己核（⛔ 不要在这里再写一遍尺寸判断 —— 那会让判据出现第二份，
        //   改判据时只改一处、守卫生效）。
        const auto pit = preds_.find(block.ea);
        if (pit != preds_.end() && !pit->second.empty()) {
            const std::uint32_t pred = *pit->second.begin();
            if (cacheFreeCore(pred, block.ea)) {
                const auto cit = exit_cache_.find(pred);
                const ExitSnap* snap = cit == exit_cache_.end() ? nullptr : &cit->second;
                std::uint8_t present = 0;
                for (int i = 0; i < 8; ++i)
                    if (snap != nullptr && !snap->cache[i].empty()) present |= 1u << i;
                if (a_on_) {
                    // ★ 生成期硬错：说可 seed 但快照缺失 ⇒ ⛔ 不许静默退化成 `invalidateRegs()`
                    //   （那会把"省 load"悄悄变成"多 load"而不报错，Gate 读数就不可信）。
                    if (snap == nullptr) {
                        fail("GPRSSA: cacheFree says edge from bb_" + hexEa(pred) + " can seed bb_" +
                             hexEa(block.ea) + " but the exit snapshot is missing");
                        return;
                    }
                    for (int i = 0; i < 8; ++i) {
                        if (snap->cache[i].empty()) continue;
                        reg_cache_[i] = snap->cache[i];
                        // ★ A：P 已 flush ⇒ 值干净。
                        // ★ B Phase 1：seed **标 clean**。为什么不是 dirty（复审 §1.6a 的建议）：
                        //   本阶段的合同是"只删 store 行、⛔ 不新增任何行"。dirty 的 seed 会在
                        //   (a) 目标块的中途 `syncBeforeHostCall()`（`lift_one`/x86 helper）与
                        //   (b) 目标出口的 `free` 判据之外，把被删的 store **搬**到下游再写一次
                        //   ⇒ IR 里出现**新增的 store 行**（实测 `--gpr-ssa-join` 首版：
                        //   2,831 条"删"换来 1,236+ 条新增）。而 `free` 判据（含 `exit_cache`）已经
                        //   保证：只有"值沿 seed 链走到 def 或死点、且中间块的出口缓存还留着它"的
                        //   store 才会被删 ⇒ 不需要靠 dirty 兜底；需要被宿主调用 / `#DE` 停下来看的
                        //   值，`esc` 的 `obs_all` 项会挡住上游删除。
                        reg_dirty_[i] = false;
                    }
                    ssa_seeded_.insert(block.ea);
                }
                seeded_ = present;
                if (ssa_stats_ != nullptr) {
                    ++ssa_stats_->seed_blocks;
                    ssa_stats_->crossed_slots += static_cast<std::uint64_t>(popcount8(present));
                }
            }
        }
    }
    // ★ S3-c：块首按 `need_in` 逐位决定 `FromBase` / `Poison`（plan §1.6(b)）。
    //   `FromBase` = 这位在块首就正确（前面某条边把它物化过）；`Poison` = 块内没人读它
    //   ⇒ 写它的时候也不算（死写 = 0 语句）。⛔ 顺序：`need_in` 必须在块首就位。
    const auto fit = flags_.find(block.ea);
    if (fit == flags_.end()) {
        // 活性表必须覆盖**每一个**块（`computeFlagsLiveness` 的来源与 `components` 同源）。
        fail("flags 活性表里没有这个块（生成器内部不一致）");
        return;
    }
    fb_ = &fit->second;
    need_out_ = fit->second.need_out;
    for (int b = 0; b < 6; ++b) {
        slot_[b] = (fit->second.need_in & (1u << b)) != 0 ? Slot::FromBase : Slot::Poison;
        slot_val_[b].clear();
    }
    // ★ S3-b：融合账也整份复位 —— 跨块的生产者**不能**当本块的"最近写者"。
    for (int b = 0; b < 6; ++b) bit_owner_[b] = -1;
    cmp_recs_.assign(block.insns.size(), CmpRec{});
    cur_index_ = -1;
    put("bb_" + hexEa(block.ea) + ":\n");
    in_block_body_ = true;  // 之后 `put()` 记到的非 bb_ 标签 = 本块的内联子块
    // ★ Phase 2：join 的逐槽 phi 必须是本块**第一条指令**（LLVM 的 phi 必须在 block 头部且连续）。
    //   触发集合见 `emitJoinPhi`；phi OFF / 没有需要它的槽 ⇒ 一条 IR 都不发。
    // ★ P2b-2：闭包 mode 用自己的 9 槽 phi（含 EFLAGS）——**根块也发**：根块有自环 / 回边时
    //   它除 guest 前驱外还有 synthetic entry 的边，旧"根块永远读 `%g_in` 入口值"的假设不成立
    //   （否则回边读到的是入口值 ⇒ 0x4942C0 的 mov cl,[eax]; inc eax; test; jnz 挂死）。
    if (dabi_closure_)
        emitProtoPhi(block.ea);
    else
        emitJoinPhi(block.ea);
    if (failed_) return;
    // ★ 固定 EA 的宿主语义钩子（`--closure-gate` 填 `host_hook_eas`：recovery / skip-logo）：
    //   必须在 phi **之后**（LLVM 要求 phi 是块首），且在块内第一条 guest 指令之前 —— 那也是旧
    //   块边界判定发生的时刻（"`fn` 之前、同一份 `cpu_` 现场"）。缺省空集 ⇒ 对所有夹具逐字节无影响。
    {
        const auto hit = structure_.host_hook_eas.find(block.ea);
        if (hit != structure_.host_hook_eas.end()) {
            emitHostHookCall(hit->second);
            if (failed_) return;
        }
    }
    // ★ 插件私有 opcode `0x3F2` 的一次性安装点（`--closure-gate` 填 `plugin_init_eas`，唯一 EA =
    //   `0x4BB412`）：必须在 phi **之后**（LLVM 要求 phi 是块首），且在块内第一条 guest 指令之前
    //   （那条指令就是"读重填后的 handler 表"）。缺省空集 ⇒ 这一行对所有夹具逐字节无影响。
    if (structure_.plugin_init_eas.count(block.ea) != 0) {
        emitPluginInitCall();
        if (failed_) return;
    }
    // ★ P3.5：prelude 现在由 `run()` 在**第一个块之前**发的 synthetic entry 块承载
    //   （`entry_pdabi:` + `br label %bb_<root>`）⇒ 这里**不再**往 root 块里插任何东西。
    //   ⛔ 不要改回"记 `body_.size()` 偏移"或"插进 root 块"：前者会被 phi token 的文本替换弄旧，
    //   后者在 entry≠root 时不支配后续块。
    for (std::size_t i = 0; i < block.insns.size(); ++i) {
        const int index = static_cast<int>(i);
        const Insn& in = block.insns[i];
        cur_ea_ = in.ea;
        cur_index_ = index;
        const bool last = (i + 1 == block.insns.size());
        if (last && block.terminated) {
            // ---- 控制流收尾 ----
            // ★ 控制转移（`jmp/jcc/call/ret`）由生成器自己 inline / 回 trampoline。
            //   停机类（`hlt/int3/int` 与 `Other`/`Invalid`）**不是**控制转移 ⇒ 交给 `emitStop`
            //   （`@lift_stop` + `ret i32 kLiftHalt`，与解释器的停机面**逐字**相同）。
            if (in.op == Op::Hlt || in.op == Op::Int3 || in.op == Op::Int ||
                in.op == Op::Other || in.op == Op::Invalid) {
                emitStop(in, in.op == Op::Hlt       ? ::kLiftStopHlt
                             : in.op == Op::Int3    ? ::kLiftStopInt3
                             : in.op == Op::Int      ? ::kLiftStopInt
                             : in.op == Op::Other    ? ::kLiftStopOther
                                                     : ::kLiftStopInvalid);
                recordFlagsWrites(in, index, 0);
                return;
            }
            if (const char* reason = unsupportedReason(in)) {
                // ★ 2026-12-04：不 inline 的形态一律**生成期硬失败**（不再有解释器退路）。
                //   控制转移落到这里本来就是"生成器内部不一致"——以前发 `llvm.trap`，
                //   现在让它直接点名原因 + 退出码 1（产物不落盘）。
                fail(reason);
                trapped_ = true;
                return;
            }
            ++pending_ticks_;  // 控制转移指令本身也是一条已执行指令
            // 块边界 ⇒ 挂账的静态条数一次发出去 + 寄存器缓存写回 `%st`（E2 / S2）。
            //   `emitTerminator` 自己还会再 flush 一次（比如 `call` 的 push、`ret` 的 esp 调整）。
            // ★ S3-c：退出前把**后继真的要读**的位并进 base（`need_out`；escape 块 = ALL）。
            //   ⚠ 必须在 `flushRegs()` 之前（`materialize` 只改缓存 + 记脏）。
            materialize(need_out_);
            // ★ `--gpr-live-flush`：与 `syncBeforeHostCall()` 同一份序列（flushTick + flushRegs），
            //   但块出口的 GPR mask 按终结指令收窄（只对 jcc / 单元内 jmp；其余 = 0xFF = 今天）。
            //   ⛔ 不改 `syncBeforeHostCall()` 本身：`lift_one` / note-write 等宿主调用前仍是全量。
            const std::uint8_t exit_mask = blockExitGprMask(in);
            std::vector<std::uint32_t> exit_targets;
            if (in.op == Op::Jcc) {
                exit_targets.push_back(genBranchTarget(in));
                exit_targets.push_back(in.ea + in.length);
            } else if (in.op == Op::Jmp && in.op0().kind == OpKind::Imm) {
                exit_targets.push_back(genBranchTarget(in));
            }
            recordExitMaskIfStats();
            flushTick();
            if (ssa_stats_ != nullptr) {
                // ★ B 级证据（不是 A 的行为）：这里若跳整条 flush 会省几条 store。
                if (flushSkipWouldBeFree(block.ea)) {
                    ++ssa_stats_->b_flush_free_blocks;
                    ssa_stats_->b_store_would_skip +=
                        static_cast<std::uint64_t>(popcount8(dirtyGprMask()));
                }
            }
            // ★ region B Phase 1：在 flush **之前**（dirty 还在）算"哪些槽的 store 要抑制"，
            //   并把结果交给快照 ⇒ 目标块 seed 进来的这些槽会被标 dirty（值不在 `%st` 里）。
            //   B OFF ⇒ `joinExitSkipMask` 恒 0，`exit_mask` 一个位都不动 ⇒ 产物逐字节不变。
            const std::uint8_t b_skip = joinExitSkipMask(block.ea, exit_targets, exit_mask);
            const std::uint8_t final_mask = static_cast<std::uint8_t>(exit_mask & ~b_skip);
            // ★ A：flush **照发**（store 一条不变）；B：final_mask 只是把 B 抑制的槽去掉。
            flushBlockExit(exit_targets, final_mask);
            // ★ P2b-3 / M2：闭包 mode **无条件**拍出口快照 —— 延迟 phi 要在前驱发完后读它
            //   （旧条件只看 `--gpr-ssa`；闭包 body 的块入口值传递不能依赖那个开关）。
            if (a_on_ || ssa_stats_ != nullptr || dabi_closure_) snapshotExit(block.ea);
            emitTerminator(in);
            return;
        }
        emitInsn(in);
        // ★ S3-b：逐位记账（`W` 表 + 最近一条 `cmp/test` 的 SSA 操作数）。
        recordFlagsWrites(in, index, flagsWriteMask(in));
        ++pending_ticks_;
        if (trapped_) return;  // `emitInsn` 内部的 trap（生成器不一致）⇒ 该块就地收尾
    }
    // 没以控制流收尾 ⇒ 落空到下一个 leader（它一定在 blocks 里）。
    const Insn& last = block.insns.back();
    materialize(need_out_);  // 块出口：只物化后继要读的位（S3-c；escape 块才是 ALL）
    flushTick();  // 块边界：把本块挂账的静态条数一次发出去（寄存器写回由 `emitEdge` 负责）
    // ★ P2b-4 / P3-M2：闭包 mode **必须**走下面那条 "flush → snapshotExit → emitEdge" ——
    //   旧快路径（`!a_on_ && ssa_stats_ == nullptr`）**不拍快照**，而闭包的延迟 phi 要靠前驱快照
    //   解析（`resolveProtoPhiTokens`：缺快照 ⇒ 静默 `v1EntryValue` = 入口值，正是 P2b-2 M2 的形状）。
    //   `--gpr-ssa` 默认 ON 时这条路径本来就不走，但生成器**没有** "closure ⇒ 必须 gpr-ssa" 的交叉校验
    //   ⇒ 这里显式把闭包留在快照路径上（评审建议 1；⛔ 不改 `--gpr-ssa` 的默认值）。
    if (!a_on_ && ssa_stats_ == nullptr && !dabi_closure_) {
        emitEdge(last.ea + last.length);
        return;
    }
    // ★ A / 影子 / B：非终结块的 flush 在 `emitEdge` 里。要拍快照就必须在 flush **之前**
    //   （拿 dirty）⇒ 把 flush 提到这里（发射序与今天**逐字节相同**：record → flush → `br`），
    //   `emitEdge` 里的 flush 由 `suppress_exit_flush_` 抑制。store 行一条不变（B 只允许少）。
    const std::uint32_t next = last.ea + last.length;
    recordExitMaskIfStats();
    if (ssa_stats_ != nullptr && flushSkipWouldBeFree(block.ea)) {
        ++ssa_stats_->b_flush_free_blocks;
        ssa_stats_->b_store_would_skip += static_cast<std::uint64_t>(popcount8(dirtyGprMask()));
    }
    const std::uint8_t s1_mask = gprFlushMaskForEdge(next);
    const std::uint8_t b_skip = joinExitSkipMask(block.ea, {next}, s1_mask);
    const std::uint8_t final_mask = static_cast<std::uint8_t>(s1_mask & ~b_skip);
    flushBlockExit({next}, final_mask);
    snapshotExit(block.ea);
    suppress_exit_flush_ = true;
    emitEdge(next);
    suppress_exit_flush_ = false;
}

// =====================================================================================
// P2a / P2b：单函数 D-ABI 原型的发射件（只在 `--proto-dabi <EA>` 命中的 component 里跑）
//
//   ① `@lookup_entry` / `@lift_enter`：生成的 IR adapter（最小骨架；不是 runtime 符号）；
//   ② `@g_<EA>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<EA>_in %ins)`：v1 specialized body
//      （live-in 参数 + `%g_<EA>_out` 返回；**不从 canonical load**，正常返回**不写 canonical**）；
//   ③ `@g_<EA>(ptr %host, ptr %mem, i32 %ret_ea) -> %GuestRet`：generic thunk（canonical → live-in
//      装载 + 调 specialized + status 0 时 live-out 写回 canonical）；
//   ④ `@lift_cc_<EA>` = **同名的旧 ABI wrapper**（`LiftFn` 签名不变 ⇒ 派发表 / `lift_dyn` /
//      其它函数的 call 站点**零改动**）；host 边界只按字段同步，**0 次整块 268 B 拷贝**。
// =====================================================================================
void FnEmit::emitProtoSupport() {
    if (!emit_proto_support_) return;  // 同一份 split 里只发一次（第一个选中的 root）
    // split=1：类型 / declare 嵌在首个 selected 分量的 chunk（module scope）；本 chunk 在 prologue
    //   之后、body 之前。split>1：support 由 `emitModuleSplit` 单独发到 part0（body 之前），其它份
    //   只发各自的最小 header / declare（不再嵌在本 chunk 里）。
    put("%GuestRet = type { i32, i32 }\n");
    put("%LiftEntry = type { i32, ptr }\n");
    // ★ P2b-2 闭包：所有 selected root 的 live-in/out 类型必须在**任何** D→D 调用点之前定义
    //   （D→D 的 caller 可能在本 root 之前发射）。这里一次性发全，`finalizeProtoV1` 不再重发。
    if (ir_target_.proto_dabi_closure) {
        for (const std::uint32_t ea : ir_target_.proto_dabi_eas) {
            if (ea == 0) continue;
            const std::string hx = hexEa(ea);
            put("%g_" + hx + "_in = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }\n");
            put("%g_" + hx + "_out = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32 }\n");
        }
    }
    put("declare void @lift_tick_host(ptr, i32)\n");
    put("declare ptr @lift_proto_host(ptr)\n");
    put("declare void @lift_proto_d2d(ptr)\n");
    // ★ P2b-3：`d2d-ok`（status 0 返回）与 D↔old 桥（一次普通派发 + 逐字段同步）。
    put("declare void @lift_proto_d2d_ok(ptr)\n");
    put("declare void @lift_proto_handoff(ptr, i32)\n");
    put("declare void @lift_proto_stop(ptr, i32, i32)\n");
    // ★ S5a：五分类 IR adapter 已删除 ⇒ 它自己独占的三个 declare（进入 / ok / 预算耗尽）不再发。
    //   ★ S4b / ⑥a：死回调泵（P2b-6 的内联泵）已整段删除 ⇒ 只被它引用的 12 条
    //   `declare`（`_shim_post_stop` / `_callback_*`）一并删除。下面两条仍是**活引用**
    //   （S4a 同步调用的 `cs_cont_stub` 分支）⇒ 声明保留。
    put("declare i32 @lift_proto_in_stub_page(ptr, i32)\n");
    put("declare i32 @lift_proto_shim_stub(ptr, ptr, i32)\n");
    // ★ S5b：跨分量 HANDOFF 的续接收口已删除 ⇒ `@lift_proto_step` 的**唯一**发射点是 S4a 的
    //   同步调用续接（`emitProtoCallGuestSync` 的 `cs_cont_step`，mode 1）⇒ 仍然声明。
    put("declare i32 @lift_proto_step(ptr, ptr, i32, i32)\n");
    // ★ P2b-5：rep 快路径的 D-ABI 版本（D 闭包签名没有 `%cpu` 形参；canonical ↔ cpu 各 40 B）。
    put("declare i1 @lift_proto_rep_bulk(ptr, i32, i32, i32)\n");
    // ★ P2b-6：fault 冷块提交（只在 fault 类停机的冷块里发）。
    put("declare void @lift_proto_fault_commit(ptr)\n");
    put("declare %GuestRet @lift_entry_miss(ptr, i32, i32)\n\n");
    // `{kind, fn}`：本切片的**全部** selected root；miss = {-1, null}。
    put("define %LiftEntry @lookup_entry(i32 %ea) {\n");
    put("entry:\n");
    put("  switch i32 %ea, label %le_miss [\n");
    for (const std::uint32_t ea : ir_target_.proto_dabi_eas) {
        if (ea == 0) continue;
        put("    i32 " + i32c(ea) + ", label %le_hit_" + hexEa(ea) + "\n");
    }
    put("  ]\n");
    for (const std::uint32_t ea : ir_target_.proto_dabi_eas) {
        if (ea == 0) continue;
        put("le_hit_" + hexEa(ea) + ":\n");
        add("ret %LiftEntry { i32 0, ptr @g_" + hexEa(ea) + " }");
    }
    put("le_miss:\n");
    add("ret %LiftEntry { i32 -1, ptr null }");
    put("}\n\n");

    // host 侧唯一入口（§3.7 / §4.5 的最小骨架）：lookup + `switch i32 %kind` 两臂。
    put("define %GuestRet @lift_enter(ptr %host, ptr %mem, i32 %ret_ea, i32 %ea) {\n");
    put("entry:\n");
    const std::string e = tmp();
    add(e + " = call %LiftEntry @lookup_entry(i32 %ea)");
    const std::string kind = tmp();
    add(kind + " = extractvalue %LiftEntry " + e + ", 0");
    const std::string fn = tmp();
    add(fn + " = extractvalue %LiftEntry " + e + ", 1");
    add("switch i32 " + kind + ", label %en_miss [ i32 0, label %en_d i32 1, label %en_u ]");
    put("en_d:\n");
    const std::string r = tmp();
    add(r + " = call %GuestRet " + fn + "(ptr %host, ptr %mem, i32 %ret_ea)");
    add("ret %GuestRet " + r);
    put("en_u:\n");
    const std::string r2 = tmp();
    add(r2 + " = call %GuestRet @lift_entry_miss(ptr %host, i32 %ea, i32 1)");
    add("ret %GuestRet " + r2);
    put("en_miss:\n");
    const std::string r3 = tmp();
    add(r3 + " = call %GuestRet @lift_entry_miss(ptr %host, i32 %ea, i32 2)");
    add("ret %GuestRet " + r3);
    put("}\n\n");
    // ★ AOT v13 / S4a：同步调用（`%GuestOut` + `@lift_call_guest_sync`）。与 `@lift_enter`
    //   同一个 support chunk（ON 只改 part00；OFF 一个字节都不发）。
    emitProtoCallGuestSync();
    emitProtoShimShells();
}

// ★ split>1 全闭包：只产 support 文本（见头注）。`emit_proto_support_` 由调用方置 true 的实例
//   调用；这里不跑任何 body 发射 / 不改 stats（构造时用 old_body=true 避免计 specialized）。
std::string FnEmit::runSupportOnly() {
    body_.clear();
    if (track_off_body_) off_body_.clear();
    tmp_ = 0;
    const bool saved = emit_proto_support_;
    emit_proto_support_ = true;
    emitProtoSupport();
    emit_proto_support_ = saved;
    return body_;
}

// =====================================================================================
// ★ AOT v13 / S4a（REQ-01M9R2K7WSF01NZ7FY34ZSXH1B）：`%GuestOut` + `@lift_call_guest_sync`
//
//   宿主 → guest 的**同步调用**（设计 §13.3.4）：在**当前 guest 栈**上按 stdcall 压 `%argc`
//   个参数 + **桩页发号的哨兵返回地址**，真调 `@g_<callee>` thunk（`%ret_ea = 哨兵`），
//   跑到它**自己的 `ret`** 返回。
//     · 入口判据：`@lookup_entry(%callee)` 的 kind 必须是 0（D-ABI 入口）；否则
//       `@lift_proto_sync_not_dabi`（响亮停并点名 EA）+ status 1（⛔ 不退回 resume 风格）。
//     · status 0 = thunk 的 `ret` 真的从 `[esp]` 弹出了哨兵（**事实**，不是 §13.1 的
//       "next == 哨兵"推断 —— 这正是 v13 要消灭的那条推断）。
//     · `%GuestOut` 与 `%ShimOut` 同形（status / next / 9 槽 / st0 / xmm0）；st0/xmm0 留 0，
//       由 C++ 边界（`callGuestSync`）从 `cpu` 现填（S3b：本镜像没有 shim 用浮点通道返回）。
//     · 参数按 stdcall 压栈：`[esp]` = 哨兵，`[esp+4+4i]` = 第 i 个参数（§3.4）。
//   ★ S4b / ⑤-1（设计 §13.3.4 的 P0-4）：HANDOFF 续接的目标若就是 **SEH 派发哨兵**
//     （`core/seh.h` 的 `kSehDispatchEa`）⇒ `cs_cont_body` 的第一步就认出它、**原样上行 status 3**
//     （`cs_seh_cur`），⛔ 不再喂给 `@lift_proto_step` 走成"miss ⇒ 假失败"。status 3 时帧登记
//     **不注销**（`proto::callGuestSync` 的 `retainSyncFramesForSeh` 按 depth 保留整条同步链）；
//     链活到哨兵被派发（`shimGuestSyncReturn` 分类停）或 run reset，⛔ 不在 `seh_.busy()` 转
//     false 时 pop（`ContinueExecution` 后 guest 回调可能继续执行 / 再抛 SEH）。
//   ★ S4b / ④：HANDOFF 续接的三种失败（64 步预算 / 派发表 miss / 其它负数）走
//     `@lift_proto_sync_lost` 的 `cause` 0/1/2，⛔ 不与入口判据 `@lift_proto_sync_not_dabi` 共用文案。
//   ★ C++ → IR 的接缝 = **链接期符号**（复审 P0，2026-12-14）：本函数是外部可见的
//     `define`，C++ 侧直接 `extern "C"` 调用；OFF / 没有生成物的消费方由
//     `aot/lift_sync_stub.cpp` 的**弱符号**占位（链接期被这里覆盖）。同批再发一个探针
//     `@lift_call_guest_sync_present`（返回 1）⇒ 缺接缝时 `runApp` **启动即响亮停**。
//     ⛔ 不要改回 ctor + 函数指针 + 全局 hook：那条在接缝被丢时是**静默**退回旧 resume。
// =====================================================================================
void FnEmit::emitProtoCallGuestSync() {
    {
        std::string ty = "%GuestOut = type {";
        for (int f = 0; f < kShimOutIFields; ++f) ty += (f == 0 ? " i32" : ", i32");
        ty += ", i64, <2 x i64> }\n";
        put(ty);
    }
    // ★ D→U 直接调用（`A′`）：`%GuestOut` 类型已在上面定义 ⇒ 这里才能 declare（⚠ 顺序不能反）。
    //   `fn` 是生成期已知的 `@lift_cc_<owner>` 函数指针（`emitProtoCallGuest` 发射）。
    put("declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)\n");
    put("declare void @lift_proto_sync_not_dabi(ptr, i32)\n");
    // ★ S4b / ④：HANDOFF 续接失败的分档响亮停（`cs_lost_budget` / `cs_lost_miss` / `cs_lost_other`）。
    put("declare void @lift_proto_sync_lost(ptr, i32, i32)\n");
    put("define %GuestOut @lift_call_guest_sync(ptr %host, ptr %mem, i32 %callee, i32 %ret_sentinel, "
        "i32 %argc, ptr %args) {\n");
    put("entry:\n");
    const std::string e = tmp();
    add(e + " = call %LiftEntry @lookup_entry(i32 %callee)");
    const std::string kind = tmp();
    add(kind + " = extractvalue %LiftEntry " + e + ", 0");
    const std::string is_dabi = tmp();
    add(is_dabi + " = icmp eq i32 " + kind + ", 0");
    add("br i1 " + is_dabi + ", label %cs_go, label %cs_bad");

    // 把 status / next + canonical 的 9 槽装进 `%GuestOut`（st0 / xmm0 保持 zeroinitializer）。
    const auto build_out = [this](const std::string& st, const std::string& nx) -> std::string {
        std::string cur = tmp();
        add(cur + " = insertvalue %GuestOut zeroinitializer, i32 " + st + ", 0");
        const std::string c1 = tmp();
        add(c1 + " = insertvalue %GuestOut " + cur + ", i32 " + nx + ", 1");
        cur = c1;
        for (int s = 0; s < kShimOutSlots; ++s) {
            const std::string gp = tmp();
            add(gp + " = getelementptr i8, ptr %host, i64 " + std::to_string(4 * s));
            const std::string v = tmp();
            add(v + " = load i32, ptr " + gp + ", align 4");
            const std::string n = tmp();
            add(n + " = insertvalue %GuestOut " + cur + ", i32 " + v + ", " +
                std::to_string(kShimOutSlotBase + s));
            cur = n;
        }
        return cur;
    };

    put("cs_bad:\n");
    add("call void @lift_proto_sync_not_dabi(ptr %host, i32 %callee)");
    {
        // status 1（STOP）+ next = callee（点名的那个 EA）；9 槽是当前现场。
        const std::string o = build_out("1", "%callee");
        add("ret %GuestOut " + o);
    }
    put("cs_go:\n");
    const std::string fn = tmp();
    add(fn + " = extractvalue %LiftEntry " + e + ", 1");
    // canonical 的 esp（+16）；压栈后 = esp0 - 4*(argc+1)。
    const std::string espg = tmp();
    add(espg + " = getelementptr i8, ptr %host, i64 16");
    const std::string esp0 = tmp();
    add(esp0 + " = load i32, ptr " + espg + ", align 4");
    const std::string n1 = tmp();
    add(n1 + " = add i32 %argc, 1");
    const std::string nb = tmp();
    add(nb + " = shl i32 " + n1 + ", 2");
    const std::string esp1 = tmp();
    add(esp1 + " = sub i32 " + esp0 + ", " + nb);
    const std::string sp64 = tmp();
    add(sp64 + " = zext i32 " + esp1 + " to i64");
    const std::string retp = tmp();
    add(retp + " = getelementptr i8, ptr %mem, i64 " + sp64);
    add("store i32 %ret_sentinel, ptr " + retp + ", align 4");
    add("br label %cs_ah");
    // 参数拷贝循环（argc 是运行期值；stdcall：`[esp+4+4i]` = 第 i 个参数）。
    put("cs_ah:\n");
    const std::string it = tmp();
    const std::string it1 = tmp();
    add(it + " = phi i32 [ 0, %cs_go ], [ " + it1 + ", %cs_ab ]");
    const std::string done = tmp();
    add(done + " = icmp uge i32 " + it + ", %argc");
    add("br i1 " + done + ", label %cs_call, label %cs_ab");
    put("cs_ab:\n");
    const std::string ap = tmp();
    add(ap + " = getelementptr i32, ptr %args, i32 " + it);
    const std::string av = tmp();
    add(av + " = load i32, ptr " + ap + ", align 4");
    const std::string i64 = tmp();
    add(i64 + " = zext i32 " + it + " to i64");
    const std::string i4 = tmp();
    add(i4 + " = shl i64 " + i64 + ", 2");
    const std::string off = tmp();
    add(off + " = add i64 " + i4 + ", 4");
    const std::string a64 = tmp();
    add(a64 + " = add i64 " + sp64 + ", " + off);
    const std::string dp = tmp();
    add(dp + " = getelementptr i8, ptr %mem, i64 " + a64);
    add("store i32 " + av + ", ptr " + dp + ", align 4");
    add(it1 + " = add i32 " + it + ", 1");
    add("br label %cs_ah");
    put("cs_call:\n");
    add("store i32 " + esp1 + ", ptr " + espg + ", align 4");
    const std::string r = tmp();
    add(r + " = call %GuestRet " + fn + "(ptr %host, ptr %mem, i32 %ret_sentinel)");
    const std::string st = tmp();
    add(st + " = extractvalue %GuestRet " + r + ", 0");
    const std::string dt = tmp();
    add(dt + " = extractvalue %GuestRet " + r + ", 1");
    const std::string is0 = tmp();
    add(is0 + " = icmp eq i32 " + st + ", 0");
    add("br i1 " + is0 + ", label %cs_done, label %cs_chk_ho");
    // ---- HANDOFF（回调体把控制交给了另一段）⇒ 在**本宿主调用**里把那一帧跑完 ----
    //   ★ 这条续接循环是**同步调用自己的**（S4a）：C++ 帧还在栈上，控制流不能离开它。
    //   ⛔ 与 HANDOFF 出口无关 —— 那边已无续接收口（S5b 起一律交回宿主）。
    //   `@lift_proto_step(mode 1)` 就是 trampoline 对同一个 EA 的那一跳；跑到**哨兵**
    //   （callee 的 `ret` 弹出了我们压的那一格）= 本帧真的结束。
    //   ⛔ 不把 HANDOFF 交回宿主：同步调用的 C++ 帧还在栈上，控制流**不能**离开它。
    put("cs_chk_ho:\n");
    const std::string isho = tmp();
    add(isho + " = icmp eq i32 " + st + ", 1073741824");
    add("br i1 " + isho + ", label %cs_ho, label %cs_esc");
    put("cs_ho:\n");
    add("br label %cs_cont_hdr");
    put("cs_cont_hdr:\n");
    const std::string cur = tmp();
    const std::string cit = tmp();
    const std::string cit1 = tmp();
    const std::string nxt_stub = tmp();
    const std::string nxt_step = tmp();
    const std::string nxt = tmp();
    add(cur + " = phi i32 [ " + dt + ", %cs_ho ], [ " + nxt + ", %cs_cont_next ]");
    // ★ 复审 P2（活性）：**步数上界 64**（与 ⑤ 的 64 上界同一常数）。旧的续接循环都有
    //   上界；这里没有的话，guest 若在"到不了哨兵"的环上，宿主会卡死在这**一次 shim 调用**里，
    //   `--time-limit` 的块边界检查永远轮不到。超限 ⇒ `cs_lost`（响亮停 + 点名 `%cur`）。
    //   ⛔ 这里没有"交回宿主"的语义 —— 我们站在同步调用里，必须返回。
    //   ⛔ 不要为了"不触发"调大：S5 才讨论批处理长度（设计 §13.7 的 S4 判据）。
    add(cit + " = phi i32 [ 0, %cs_ho ], [ " + cit1 + ", %cs_cont_next ]");
    const std::string over = tmp();
    add(over + " = icmp uge i32 " + cit + ", 64");
    add("br i1 " + over + ", label %cs_lost_budget, label %cs_cont_body");
    put("cs_cont_body:\n");
    // ★ S4b / ⑤-1（设计 §13.3.4 的 P0-4）：交接目标就是 **SEH 派发哨兵** ⇒ 原样上行 status 3
    //   （调用点立即交给 SEH 泵；⛔ 不再喂给 `@lift_proto_step` ⇒ miss ⇒ `cs_lost` 那条假失败）。
    //   常数 = `core/seh.h` 的 `kSehDispatchEa`（0x7FFEF010），⛔ 不写字面量。
    const std::string is_seh_cur = tmp();
    add(is_seh_cur + " = icmp eq i32 " + cur + ", " + std::to_string(kSehDispatchEa));
    add("br i1 " + is_seh_cur + ", label %cs_seh_cur, label %cs_cont_body2");
    put("cs_cont_body2:\n");
    // 交接目标可能是**桩页 EA**（WndProc 的 `jmp DefWindowProc` 这类尾调用）⇒ 与宿主主循环
    //   ⑥ 同一判据：页内 ⇒ `@lift_proto_shim_stub`（③ 的唯一实现）；页外 ⇒ `@lift_proto_step`（⑤）。
    const std::string in_stub = tmp();
    add(in_stub + " = call i32 @lift_proto_in_stub_page(ptr %host, i32 " + cur + ")");
    const std::string has_stub = tmp();
    add(has_stub + " = icmp ne i32 " + in_stub + ", 0");
    add("br i1 " + has_stub + ", label %cs_cont_stub, label %cs_cont_step");
    put("cs_cont_stub:\n");
    add(nxt_stub + " = call i32 @lift_proto_shim_stub(ptr %host, ptr %mem, i32 " + cur + ")");
    add("br label %cs_cont_chk");
    put("cs_cont_step:\n");
    add(nxt_step + " = call i32 @lift_proto_step(ptr %host, ptr %mem, i32 " + cur + ", i32 1)");
    add("br label %cs_cont_chk");
    put("cs_cont_chk:\n");
    add(nxt + " = phi i32 [ " + nxt_stub + ", %cs_cont_stub ], [ " + nxt_step + ", %cs_cont_step ]");
    // ②b SEH pending（`core/seh.h` 的 `kSehDispatchEa` = 0x7FFEF010；⛔ 不写字面量）
    const std::string is_seh = tmp();
    add(is_seh + " = icmp eq i32 " + nxt + ", " + std::to_string(kSehDispatchEa));
    add("br i1 " + is_seh + ", label %cs_seh, label %cs_cont_neg");
    put("cs_cont_neg:\n");
    const std::string neg = tmp();
    add(neg + " = icmp slt i32 " + nxt + ", 0");
    add("br i1 " + neg + ", label %cs_cont_neg2, label %cs_cont_chk2");
    put("cs_cont_neg2:\n");
    const std::string is_halt = tmp();
    add(is_halt + " = icmp eq i32 " + nxt + ", -2");  // ::kLiftHalt = 0xFFFFFFFE
    add("br i1 " + is_halt + ", label %cs_stop, label %cs_cont_neg3");
    // ★ S4b / ④：非停机负数再分一档 —— `-3`（`kProtoNotDispatched` = 0xFFFFFFFD）是**派发表 miss**，
    //   其它负数归"其它"（成因 2）。分档只改文案，不改行为（三条都是 status 1 响亮停）。
    put("cs_cont_neg3:\n");
    const std::string is_miss = tmp();
    add(is_miss + " = icmp eq i32 " + nxt + ", -3");  // ::kProtoNotDispatched
    add("br i1 " + is_miss + ", label %cs_lost_miss, label %cs_lost_other");
    put("cs_cont_chk2:\n");
    const std::string is_ret = tmp();
    add(is_ret + " = icmp eq i32 " + nxt + ", %ret_sentinel");
    add("br i1 " + is_ret + ", label %cs_done, label %cs_cont_next");
    put("cs_cont_next:\n");
    add(cit1 + " = add i32 " + cit + ", 1");
    add("br label %cs_cont_hdr");
    // ---- 非 0 / 非 HANDOFF：原样上行（Stop / SEH / BAIL；⛔ 不吞）----
    put("cs_esc:\n");
    {
        const std::string o = build_out(st, dt);
        add("ret %GuestOut " + o);
    }
    // 续接里跑出来的 SEH pending（桩页 shim 返回 `kSehDispatchEa`）⇒ 原样上行（status 3）。
    put("cs_seh:\n");
    {
        const std::string o = build_out("3", nxt);
        add("ret %GuestOut " + o);
    }
    // ★ S4b / ⑤-1：`cs_cont_body` 一进门就认出"交接目标 = SEH 派发哨兵"的那条边。
    //   ⚠ `next` 只能用 `%cur`：`%cur` 就是 `kSehDispatchEa`；`%nxt` 定义在**没有到达**的
    //   `cs_cont_chk`（phi），用它 = 非支配使用 ⇒ 非法 IR。
    put("cs_seh_cur:\n");
    {
        const std::string o = build_out("3", cur);
        add("ret %GuestOut " + o);
    }
    put("cs_stop:\n");
    {
        const std::string o = build_out("1", "0");
        add("ret %GuestOut " + o);
    }
    // HANDOFF 续接失败 = 宿主缺口 ⇒ 响亮停并点名 EA。
    //   ★ S4b / ④：三条成因**分开**（runtime `@lift_proto_sync_lost` 的 `cause` 0/1/2），
    //   ⛔ 不再与入口判据（`@lift_proto_sync_not_dabi`）共用一句文案。
    put("cs_lost_budget:\n");
    add("call void @lift_proto_sync_lost(ptr %host, i32 " + cur + ", i32 0)");
    {
        const std::string o = build_out("1", "0");
        add("ret %GuestOut " + o);
    }
    put("cs_lost_miss:\n");
    add("call void @lift_proto_sync_lost(ptr %host, i32 " + cur + ", i32 1)");
    {
        const std::string o = build_out("1", "0");
        add("ret %GuestOut " + o);
    }
    put("cs_lost_other:\n");
    add("call void @lift_proto_sync_lost(ptr %host, i32 " + cur + ", i32 2)");
    {
        const std::string o = build_out("1", "0");
        add("ret %GuestOut " + o);
    }
    put("cs_done:\n");
    {
        const std::string o = build_out("0", "0");
        add("ret %GuestOut " + o);
    }
    put("}\n\n");
    // ★ 复审 P0（2026-12-14）：接缝 = **链接期符号**，C++ **直接调用** `@lift_call_guest_sync`
    //   （⛔ 没有 ctor / 函数指针 / 全局 hook —— 那条在接缝被丢时是静默退回旧路）。
    //   本定义是外部可见的**强符号**；OFF / 测试消费方由 `aot/lift_sync_stub.cpp` 的弱符号
    //   占位（链接期被本定义覆盖，lld-link 实测）。`present` 探针让"生成物缺这段"在 `runApp`
    //   启动时**响亮停**（`LIFT_AOT_HAS_PROTO_DABI` 门内），⛔ 不再是"跑绿 + sync-call=0"。
    put("define i32 @lift_call_guest_sync_present() {\n");
    put("entry:\n");
    add("ret i32 1");
    put("}\n\n");
}

// =====================================================================================
// ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：`%ShimOut` + **每个被选槽一个薄壳**
//   （设计单 §13.3.1）。split=1 时与 `emitProtoSupport` 同一份 chunk ⇒ 薄壳与调用点永远在同一个
//   `.ll` 里，保持 `internal`、不需要跨份声明。
//   ★ split>1 全闭包（REQ-01M9SCS8AKZ550C33N1R0FNG90）：薄壳只在 support 份（part0）定义一次、
//   改为外部 linkage；其它份按引用到的槽发 `declare %ShimOut @shim_p0_<slot>(ptr, ptr, i32)`。
//
//   %ShimOut = type { i32 status, i32 next, i32×9(槽), i64 st0, <2 x i64> xmm0 }
//     · status 只用 §3.3 的闭集合（0 正常 / 1 STOP / 0x40000000 HANDOFF / 3 SEH-pending）；
//     · **字段 2..10 = canonical 的 9 槽**（EAX ECX EDX EBX ESP EBP ESI EDI EFLAGS）—— S3a 起
//       `emitProtoCallShell` 把这 9 个全落回 SSA（字段号口径 = 上面的 `kShimOutSlotBase`）；
//     · `%sp` 入参 = 调用点**压完返回地址之后**的 guest esp（`[%sp]` = 返回地址）；
//     · 薄壳只做两件事：调 runtime 的**唯一**实现 `@lift_proto_shim_shell`、把 80 B aggregate 返回。
//   ⛔ 空清单 ⇒ **一个字节都不发**（今天所有 `--proto-dabi` 产物逐字节不变）。
//   ⛔ 薄壳里**不许**加分支 / 不许比较 `cpu.eip`（§13.1：那正是要消灭的推断）；四档由 runtime 返。
// =====================================================================================
void FnEmit::emitProtoShimShells() {
    if (structure_.shim_shell_slots.empty()) return;
    // 字段号与 `emitProtoCallShell` 共用 `kShimOut*` 常量 ⇒ 类型串与消费不会各自漂移。
    static_assert(kShimOutSt0 == 11 && kShimOutXmm0 == 12, "%ShimOut 的字段口径必须与 kShimOut* 一致");
    {
        std::string ty = "%ShimOut = type {";
        for (int f = 0; f < kShimOutIFields; ++f) ty += (f == 0 ? " i32" : ", i32");
        ty += ", i64, <2 x i64> }\n";
        put(ty);
    }
    // 参数：`(host, import_index, slot_ea, sp, out*)`。`import_index` = `PeImage::imports` 下标
    // （运行期 `byImportIndex` 的**唯一**共同输入，与 B2′ 直呼同一口径）；`slot_ea` 只用于
    // 槽一致性闸（`rd32(slot_ea) == def->stub_ea`）。
    put("declare void @lift_proto_shim_shell(ptr, i32, i32, i32, ptr)\n\n");
    for (const std::uint32_t slot : structure_.shim_shell_slots) {
        const auto it = structure_.import_slots.find(slot);
        if (it == structure_.import_slots.end()) {
            // 不该发生（槽集合是从同一份 `PeImage::imports` 生成的）⇒ 点名，⛔ 不静默跳过。
            fail("proto-dabi v13 S1: shim-shell slot 0x" + hexEa(slot) + " is not an import slot");
            return;
        }
        // ★ split>1：薄壳的调用点可能落在别的 part ⇒ 必须外部 linkage；split=1/OFF 保持 internal
        //   （单文件字节不变）。定义仍只在 support 份出现一次。
        put(std::string("define ") + (split_external_support_ ? "" : "internal ") + "%ShimOut @" +
            shimShellName(slot) + "(ptr %host, ptr %mem, i32 %sp) {\n");
        put("entry:\n");
        const std::string o = tmp();
        // ★ S3a（复审缺口 C）：`%ShimOut` 含 `<2 x i64>`（16 B 自然对齐）⇒ 槽本身必须 **16 对齐**：
        //   runtime 的 `ShimOutRaw` 有 `alignas(16)`、`xmm0` 在 +64。写 `align 8` 会让实参落到
        //   `8 mod 16`（今天 codegen 恰好用 movups 才没炸，LTO 下是对齐相关的潜在崩溃面）。
        //   ⛔ 不要改回 8。
        add(o + " = alloca %ShimOut, align 16");
        // `%mem` 不传：runtime 从 `cpu.mem` 取（与 `@lift_proto_shim_stub` 同一条来源）。
        add("call void @lift_proto_shim_shell(ptr %host, i32 " + i32c(it->second) + ", i32 " +
            i32c(slot) + ", i32 %sp, ptr " + o + ")");
        const std::string v = tmp();
        add(v + " = load %ShimOut, ptr " + o + ", align 16");
        add("ret %ShimOut " + v);
        put("}\n\n");
    }
}

std::string FnEmit::protoGep(const std::string& base, long long off) {
    const std::string g = tmp();
    add(g + " = getelementptr i8, ptr " + base + ", i64 " + std::to_string(off));
    // ★ P2b-3 / M3：`%st` 的 GEP 也是 canonical 访问（eip 用 `%st+36`）⇒ 计入 D→D 站点前的判据。
    if (base == "%st") ++st_gep_lines_;
    return g;
}

std::string FnEmit::v1EntryValue(int slot) {
    if (v1_in_[slot].empty()) {
        v1_in_[slot] = tmp();
        v1_in_used_[slot] = true;
    }
    return v1_in_[slot];
}

std::vector<int> FnEmit::protoLiveOutSlots() const {
    std::vector<int> outs;
    if (dabi_closure_) {
        for (int i = 0; i < 9; ++i) outs.push_back(i);
        return outs;
    }
    for (int i = 0; i < 9; ++i)
        if (v1_written_[i]) outs.push_back(i);
    return outs;
}

void FnEmit::dabiCommitAndReturn(const std::string& target) {
    // ★ P3.5 / M3（2026-12-13）：**每个 `ret` 站点**必须有自己的出口 label。
    //   一个 component 可以有 N 个以 guest `ret` 收尾的块（实测 `0x40C210` 有 5 个），写死
    //   `pd_v1_ok/commit/out` 会让同一函数里出现 N 份同名 label ⇒ LLVM **不报重定义**，而是把第二份
    //   当作同名块继续 ⇒ `Terminator found in the middle of a basic block! label %pd_v1_ok`（构建红）。
    //   ⛔ 不要改回写死的名字；用单调站点号（确定性：块按 EA 升序发射）。
    const std::string site = "_" + std::to_string(proto_ret_site_++);
    const std::string lab_ok = "pd_v1_ok" + site;
    const std::string lab_commit = "pd_v1_commit" + site;
    const std::string lab_out = "pd_v1_out" + site;
    // ★ P2b v1 specialized body 的返回点（设计 v14 §4.4(b)）：
    //   ① status/detail = { target == %ret_ea ? 0 : BAIL|target, 0 }；
    //   ② live-out payload（本函数写过的槽，按槽号升序）装进 `%g_<F>_out`；
    //   ③ status == 0 ⇒ 只写 canonical.eip（P2b-2 / M4：wrapper 的 status 0 要返回 target）；
    //      status != 0（BAIL / 停机 / 异常）⇒ 先写 `%full_out`（完整现场）到 canonical，再 ret。
    const std::string ok = tmp();
    add(ok + " = icmp eq i32 " + target + ", %ret_ea");
    const std::string bail = tmp();
    add(bail + " = or i32 " + target + ", -2147483648");
    const std::string st = tmp();
    add(st + " = select i1 " + ok + ", i32 0, i32 " + bail);
    const std::string nz = tmp();
    add(nz + " = icmp ne i32 " + st + ", 0");
    add("br i1 " + nz + ", label %" + lab_commit + ", label %" + lab_ok);
    put(lab_ok + ":\n");
    // ★ P2b-2 / M4：status 0 也写 eip（只写 eip，不写 GPR）⇒ wrapper 的 status 0 分支能拿到 next EA。
    {
        const std::string eip_g = protoGep("%st", 36);
        add("store i32 " + target + ", ptr " + eip_g + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    add("br label %" + lab_out);
    put(lab_commit + ":\n");
    const std::vector<int> outs = protoLiveOutSlots();
    // ★ P2b-2 / M1：%full_out = live-in ∪ live-out + eip（闭包 = 9 槽；42C74E = 3 字）。
    //   ⛔ 空 reg_cache_ 是 mid-block `invalidateRegs()`（M3）⇒ 生成期点名 fail，不许发空 SSA 名。
    std::vector<int> commit_slots = outs;
    if (!dabi_closure_) {
        for (const int s : v1_in_order_)
            if (std::find(commit_slots.begin(), commit_slots.end(), s) == commit_slots.end())
                commit_slots.push_back(s);
        std::sort(commit_slots.begin(), commit_slots.end());
    }
    for (const int i : commit_slots) {
        // 闭包里没碰过的槽 = `%g_in` 的 entry 值（不是“丢失”）；**本块写过又被清掉**才是 M2 的丢失
        //   （P2b-3：判据 = 块内位图，⛔ 不是"空缓存就取入口值"）。
        if (reg_cache_[i].empty() && dabi_closure_ && (written_this_block_ & (1u << i)) != 0) {
            fail("proto-dabi v1: live-out value lost to mid-block invalidation (slot " +
                 std::to_string(i) + ")");
            return;
        }
        const std::string v = reg_cache_[i].empty()
                                  ? (dabi_closure_ ? v1EntryValue(i) : std::string())
                                  : reg_cache_[i];
        if (v.empty()) {
            fail("proto-dabi v1: live-out value lost to mid-block invalidation (slot " + std::to_string(i) + ")");
            return;
        }
        add("store i32 " + v + ", ptr " + stGep(i) + ", align 4");
        ++st_store_lines_;
        ++stats_->proto_dabi_wrapper_stores;
    }
    {
        const std::string eip_g = protoGep("%st", 36);
        add("store i32 " + target + ", ptr " + eip_g + ", align 4");
        ++stats_->proto_dabi_wrapper_stores;
    }
    add("br label %" + lab_out);
    put(lab_out + ":\n");
    // `%g_<F>_out = { status, detail, <live-out payload…> }`。⛔ 聚合字面量里不许出现 SSA 名 ⇒ 逐字段 insertvalue。
    const std::string o0 = tmp();
    add(o0 + " = insertvalue %g_" + hexEa(comp_.root) + "_out zeroinitializer, i32 " + st + ", 0");
    const std::string o1 = tmp();
    add(o1 + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + o0 + ", i32 0, 1");
    std::string cur = o1;
    for (std::size_t k = 0; k < outs.size(); ++k) {
        const int slot = outs[k];
        // ★ P2b-3 / M2：与 commit 循环同一条判据（本块写过 + 空缓存 = 丢失，⛔ 不用入口值顶替）。
        if (reg_cache_[slot].empty() && dabi_closure_ && (written_this_block_ & (1u << slot)) != 0) {
            fail("proto-dabi v1: live-out payload lost to mid-block invalidation (slot " +
                 std::to_string(slot) + ")");
            return;
        }
        const std::string v = reg_cache_[slot].empty() ? v1EntryValue(slot) : reg_cache_[slot];
        const std::string n = tmp();
        add(n + " = insertvalue %g_" + hexEa(comp_.root) + "_out " + cur + ", i32 " + v + ", " +
            std::to_string(2 + k));
        cur = n;
    }
    add("ret %g_" + hexEa(comp_.root) + "_out " + cur);
}

void FnEmit::emitProtoThunk() {
    // ★ P2b generic thunk（v0b 形状；设计 v14 §3.2 / §3.6）：表项 / 间接 / host 边界 / BAIL 走它。
    //   只做 **canonical → live-in 装载** + **live-out → canonical 写回**（status 0 分支）+ 调 specialized；
    //   ⛔ 不做整块 268 B 拷贝。
    const std::uint32_t root = comp_.root;
    put("define %GuestRet @g_" + hexEa(root) + "(ptr %host, ptr %mem, i32 %ret_ea)" +
        (ir_target_.empty() ? "" : " #0") + " {\n");
    put("entry:\n");
    invalidateRegs();  // 新函数：清掉 specialized body 的块内缓存 / GEP（SSA 值不跨函数）
    const std::string stg = tmp();
    add(stg + " = getelementptr i8, ptr %host, i64 0");
    // live-in 字段装载（顺序 = `%g_<F>_in` 的字段顺序）。
    std::vector<std::string> vals;
    for (std::size_t k = 0; k < v1_in_order_.size(); ++k) {
        const int slot = v1_in_order_[k];
        const std::string g = tmp();
        add(g + " = getelementptr i8, ptr " + stg + ", i64 " + std::to_string(4 * slot));
        const std::string v = tmp();
        add(v + " = load i32, ptr " + g + ", align 4");
        vals.push_back(v);
        ++stats_->proto_dabi_wrapper_loads;
    }
    std::string ins = "zeroinitializer";
    if (!vals.empty()) {
        std::string cur = "zeroinitializer";
        for (std::size_t k = 0; k < vals.size(); ++k) {
            const std::string n = tmp();
            add(n + " = insertvalue %g_" + hexEa(root) + "_in " + cur + ", i32 " + vals[k] +
                ", " + std::to_string(k));
            cur = n;
        }
        ins = cur;
    }
    const std::string r = tmp();
    add(r + " = call %g_" + hexEa(root) + "_out @g_" + hexEa(root) + "_s(ptr %host, ptr %mem, i32 %ret_ea, %g_" +
        hexEa(root) + "_in " + ins + ")");
    const std::string st = tmp();
    add(st + " = extractvalue %g_" + hexEa(root) + "_out " + r + ", 0");
    const std::string dt = tmp();
    add(dt + " = extractvalue %g_" + hexEa(root) + "_out " + r + ", 1");
    const std::string nz = tmp();
    add(nz + " = icmp ne i32 " + st + ", 0");
    add("br i1 " + nz + ", label %th_ret, label %th_live");
    put("th_live:\n");
    // status == 0：BAIL 之外的正常返回。thunk 的职责是把 live-out 写回 canonical（§3.8 host 边界的
    // "状态有效"承诺）；status != 0 时 specialized body 已经在出口提交过（不重复写）。
    const std::vector<int> outs = protoLiveOutSlots();
    for (std::size_t k = 0; k < outs.size(); ++k) {
        const std::string v = tmp();
        add(v + " = extractvalue %g_" + hexEa(root) + "_out " + r + ", " + std::to_string(2 + k));
        const std::string g = tmp();
        add(g + " = getelementptr i8, ptr " + stg + ", i64 " + std::to_string(4 * outs[k]));
        add("store i32 " + v + ", ptr " + g + ", align 4");
        ++stats_->proto_dabi_wrapper_stores;
    }
    add("br label %th_ret");
    put("th_ret:\n");
    const std::string rv = tmp();
    add(rv + " = insertvalue %GuestRet zeroinitializer, i32 " + st + ", 0");
    const std::string rv2 = tmp();
    add(rv2 + " = insertvalue %GuestRet " + rv + ", i32 " + dt + ", 1");
    add("ret %GuestRet " + rv2);
    put("}\n\n");
}

void FnEmit::emitProtoWrapper() {
    const std::uint32_t root = comp_.root;
    // ★ P2b v1：旧 ABI wrapper（`LiftFn` 签名不变）仍是 **host 边界**。正常 dispatch 不做整块 268 B
    //   拷贝，只按字段同步；`%full_out` 的实现 = **入口全 9 槽同步 + 出口写所有有 SSA 值的槽**。
    //   ★ P2b-2：多 entry component 的 non-root entry 走 `@lift_old_<EA>`（旧 ABI body）；
    //     root entry 走 v1。`ret_ea` = 入口 ESP 指向的那一格（根派发的返回地址）。
    put("define i32 @" + genFunctionName(root) + "(ptr %cpu, ptr %mem, i32 %ea)" +
        (ir_target_.empty() ? "" : " #0") + " {\n");
    put("entry:\n");
    invalidateRegs();  // 新函数：清掉上一个函数的块内缓存 / GEP
    const std::string ea_ok = tmp();
    add(ea_ok + " = icmp eq i32 %ea, " + i32c(root));
    if (has_old_body_) {
        add("br i1 " + ea_ok + ", label %pd_go, label %pd_old");
        put("pd_old:\n");
        const std::string ro = tmp();
        add(ro + " = call i32 @lift_old_" + hexEa(root) + "(ptr %cpu, ptr %mem, i32 %ea)");
        add("ret i32 " + ro);
    } else {
        add("br i1 " + ea_ok + ", label %pd_go, label %pd_bad");
        put("pd_bad:\n");
        add("call void @llvm.trap()");
        add("unreachable");
    }
    put("pd_go:\n");
    const std::string host = tmp();
    add(host + " = call ptr @lift_proto_host(ptr %cpu)");
    // 入口全 9 槽同步（M1 的 `%full_out` 口径：未触碰 / 只读槽在 canonical 也是当前值）。
    for (int slot = 0; slot < 9; ++slot) {
        const std::string gc = protoGep("%cpu", 4 * slot);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gc + ", align 4");
        const std::string gh = protoGep(host, 4 * slot);
        add("store i32 " + v + ", ptr " + gh + ", align 4");
    }
    // `%ret_ea = load i32, [%mem + %cpu.esp]`（根派发时 ESP 指向返回地址；非根 entry 已走 old body）。
    const std::string esp = tmp();
    add(esp + " = load i32, ptr " + protoGep("%cpu", 16) + ", align 4");
    const std::string esp64 = tmp();
    add(esp64 + " = zext i32 " + esp + " to i64");
    const std::string ea_ptr = tmp();
    add(ea_ptr + " = getelementptr i8, ptr %mem, i64 " + esp64);
    const std::string ret_ea = tmp();
    add(ret_ea + " = load i32, ptr " + ea_ptr + ", align 4");
    const std::string r = tmp();
    add(r + " = call %GuestRet @lift_enter(ptr " + host + ", ptr %mem, i32 " + ret_ea + ", i32 %ea)");
    const std::string st = tmp();
    add(st + " = extractvalue %GuestRet " + r + ", 0");
    const std::string dt = tmp();
    add(dt + " = extractvalue %GuestRet " + r + ", 1");
    // ★ P2b-2 过渡：HANDOFF（status = 0x40000000，detail = next EA）⇒ 把 next 交回宿主；
    //   canonical 的 9 槽 + eip 已是当前现场。⛔ 不把它当 BAIL / halt。
    const std::string is_handoff = tmp();
    add(is_handoff + " = icmp eq i32 " + st + ", 1073741824");
    add("br i1 " + is_handoff + ", label %pd_handoff, label %pd_check_bail");
    put("pd_handoff:\n");
    for (int slot = 0; slot < 9; ++slot) {
        const std::string gh = protoGep(host, 4 * slot);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 4 * slot);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    {
        const std::string gh = protoGep(host, 36);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 36);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    add("ret i32 " + dt);
    put("pd_check_bail:\n");
    const std::string is_bail = tmp();
    add(is_bail + " = icmp slt i32 " + st + ", 0");
    add("br i1 " + is_bail + ", label %pd_bail, label %pd_notbail");
    put("pd_bail:\n");
    // BAIL：canonical 的 9 槽 + eip 已是最终现场（specialized body 的 `%full_out`）⇒ 同步回 `cpu_`。
    for (int slot = 0; slot < 9; ++slot) {
        const std::string gh = protoGep(host, 4 * slot);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 4 * slot);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    {
        const std::string gh = protoGep(host, 36);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 36);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    const std::string tgt = tmp();
    add(tgt + " = and i32 " + st + ", 2147483647");
    add("ret i32 " + tgt);
    put("pd_notbail:\n");
    const std::string is_ok = tmp();
    add(is_ok + " = icmp eq i32 " + st + ", 0");
    add("br i1 " + is_ok + ", label %pd_ok, label %pd_halt");
    put("pd_ok:\n");
    // status 0：thunk 已把 live-out 写回 canonical；入口全同步补齐其余槽。
    //   ★ P2b-2 / M4：返回 canonical.eip（body 在 status 0 写了 target），而不是 detail。
    for (int slot = 0; slot < 9; ++slot) {
        const std::string gh = protoGep(host, 4 * slot);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 4 * slot);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    {
        const std::string gh = protoGep(host, 36);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 36);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
        add("ret i32 " + v);
    }
    put("pd_halt:\n");
    // 停机：`@lift_proto_stop` 只写了宿主状态；canonical 是本帧的 `%full_out` ⇒ 同步回 `cpu_`，
    //   让宿主的停机现场（`stop_why` / 寄存器 dump / SEH 快照）看到当前值。
    for (int slot = 0; slot < 9; ++slot) {
        const std::string gh = protoGep(host, 4 * slot);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 4 * slot);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    {
        const std::string gh = protoGep(host, 36);
        const std::string v = tmp();
        add(v + " = load i32, ptr " + gh + ", align 4");
        const std::string gc = protoGep("%cpu", 36);
        add("store i32 " + v + ", ptr " + gc + ", align 4");
    }
    add("ret i32 -2");  // kLiftHalt（status 1 / 其它）
    put("}\n\n");
}

void FnEmit::finalizeProtoV1() {
    // ① 后置插入 header（`%g_<F>_in` / `%g_<F>_out` + specialized define）：live-in / live-out 集合
    //    只有 body 发射完才知道（由 `loadReg` / `storeReg` 登记）。
    // ② 在 block label / phi 之后插入 `%st` + live-in 的 `extractvalue`（占位 SSA 名的定义）。
    const std::uint32_t root = comp_.root;
    const std::string hx = hexEa(root);
    const std::vector<int> outs = protoLiveOutSlots();
    if (dabi_closure_) {
        // ★ P2b-2 闭包：固定 9 槽（GPR0..7 + EFLAGS）；字段顺序 = 槽号。
        v1_in_order_.clear();
        for (int s = 0; s < 9; ++s) {
            v1EntryValue(s);
            v1_in_order_.push_back(s);
        }
    }
    std::string h;
    if (!dabi_closure_) {
        if (v1_in_order_.empty()) {
            h += "%g_" + hx + "_in = type { }\n";
        } else {
            h += "%g_" + hx + "_in = type { ";
            for (std::size_t k = 0; k < v1_in_order_.size(); ++k) h += (k == 0 ? "i32" : ", i32");
            h += " }\n";
        }
        h += "%g_" + hx + "_out = type { i32, i32";
        for (std::size_t k = 0; k < outs.size(); ++k) h += ", i32";
        h += " }\n";
    }
    h += "define %g_" + hx + "_out @g_" + hx + "_s(ptr %host, ptr %mem, i32 %ret_ea, %g_" + hx +
         "_in %ins)" + (ir_target_.empty() ? "" : " #0") + " {\n";
    body_.insert(v1_fn_start_, h);
    // ★ P3.5（复审 M1）：**用占位 marker 而不是记字节偏移**。
    //   为什么：`resolveProtoPhiTokens()` 在**所有块发完之后**才对 `body_` 做文本替换，把
    //   `$PDABI_PHI_*$`（27 字符）换成 `%tNNN`（5/6 字符）⇒ 任何**先记下**的偏移都会变旧；
    //   若 root 块不是最先发射的块，它前面的 token 缩短量就会把 prelude 插到半行/错块里
    //   （实测全闭包 3/1688：`4C7010` / `4E2E2E` / `4F5286`，差 236 字符 = 11 个 token）。
    //   marker 是**文本锚**，替换量不影响它；行首断言是第二道防线（⛔ 不静默拼坏）。
    // ★ P3.5：marker 在 `run()` 里**第一个块之前**就发（synthetic entry 的位置）——
    //   这里不再往 root 块里插；保留这个注释提醒 ⛔ 不要改回"记偏移"或"插进 root 块"。
    const std::string kPreludeMarker = "; $PDABI_PRELUDE$\n";
    std::string pre;
    pre += "entry_pdabi:\n";
    pre += "  %st = getelementptr i8, ptr %host, i64 0\n";
    for (std::size_t k = 0; k < v1_in_order_.size(); ++k) {
        pre += "  " + v1_in_[v1_in_order_[k]] + " = extractvalue %g_" + hx + "_in %ins, " +
               std::to_string(k) + "\n";
    }
    if (dabi_cpu_needed_) {
        // ★ C2-x87：D body 实际引用了 `%cpu`（x87 / note_write / 段寄存器等）⇒ 在入口从
        //   `%host → HostCtx.cpu → X86*` 派生**一个**局部 `%cpu`（只 load 一次、支配全块）。
        //   ⛔ 裸写 272；偏移用 offsetof（布局漂移自动跟随）。⛔ 不读 `%host+64` /
        //   `HostCtx.state.f`（那是陈旧 canonical，不是活 `X86.fpu`）。
        pre += "  %pd_cpu_host = getelementptr i8, ptr %host, i64 " +
               std::to_string(offsetof(lift::proto::HostCtx, cpu)) + "\n";
        pre += "  %cpu = load ptr, ptr %pd_cpu_host, align 8\n";
    }
    // ★ C2-7：intrinsic 根的 D 形态入口是 `lintr_entry_<root>`（root-entry 的内部快路径）；
    //   其它根仍 `bb_<root>`。guest 根块 `bb_<root>` 仍照发（内部边 / 目标形态）。
    pre += "  br label %" + (dabiIntrinsicRoot() ? ("lintr_entry_" + hx) : ("bb_" + hx)) + "\n\n";
    const std::size_t at = body_.find(kPreludeMarker);
    if (at == std::string::npos) {
        fail("proto-dabi v1: prelude marker lost (run() did not emit it before the first block)");
        return;
    }
    if (at == 0 || body_[at - 1] != '\n') {
        fail("proto-dabi v1: prelude marker is not at a line boundary");
        return;
    }
    if (comp_.blocks.count(comp_.root) == 0) {
        fail("proto-dabi v1: component root has no block (synthetic entry would branch to a missing label)");
        return;
    }
    body_.replace(at, kPreludeMarker.size(), pre);
    // ③ thunk / wrapper（两者都依赖 live-in / live-out 集合）。
    emitProtoThunk();
    emitProtoWrapper();
    // ④ 一次性头行（读数；⛔ 不是 gate）。
    put("; P2b v1 proto-dabi: root=" + hx + " live-in=" + std::to_string(v1_in_order_.size()) +
        " live-out=" + std::to_string(outs.size()) + " full-host-copies=0 cross-component-exits=" +
        (proto_cross_exits_.empty() ? std::string("n/a") : proto_cross_exits_) + "\n\n");
}

// =====================================================================================
// P2b / M1（v13 / #78；`p2a-review` M1 的 20 行扫描）：P2a 的 dabi 分支里"需要 %cpu"的形状
//
//   P2a 的硬检查只有 5 条（多 entry / intrinsic root / 多 block / 非 `ret` 收尾 / 发完后 exit-halt）；
//   guest call / shim / host hook / SSE 这些形状**引用 `%cpu`**（或需要 D↔old 桥），而 D-ABI 的
//   `%g_<EA>(ptr %host, ptr %mem, i32 %ret_ea)` 没有 `%cpu` 形参 ⇒ 今天只会撞 clang 的 undefined value / 构建红。
//   M1 把它们变成**点名 fail()**：命中 = 需要全量 P2（D↔old 桥 / shim 同步 / SEH），⛔ 不是本原型的放宽点。
//   ★ U1：`fs:` / `gs:` 内存操作数**不再**在这里拒 —— D 体的 `eaOf` 经 `%host → HostCtx.cpu →
//     X86.fs_base/gs_base` 两级取址，不需要 `%cpu`（见 `FnEmit::eaOf`）。
//   ★ C2-x87：x87 **不再**在这里拒 —— D body 若实际发射了引用 `%cpu` 的 IR（`emitX87` /
//     `cpuGep` / `storeMemAt` 的 note_write），入口 `finalizeProtoV1` 按需从 `%host →
//     HostCtx.cpu → X86` 派生局部 `%cpu`（`dabi_cpu_needed_`），复用 U 体发射器与
//     `@lift_x87_sem`。⛔ 这里仍按"发射器会引用 `%cpu`"判形状，但 x87 的引用由 prelude 提供。
//
//   ★ C2-1：`Op::Packed` 与段寄存器**操作数**也不再在这里拒 —— D 状态访问由同一套按需 prelude
//     （`cpuGep` → `noteDabiCpuUse()`）提供，读写活 `X86.xmm / X86.fpu / X86.seg`。
//   ★ C2-5：`Op::Sse` 也改为 **closure-only 放行** —— D closure 的 XMM 读写走 `cpuGep`
//     （活 `X86.xmm`）；`movdqa/movaps` 带 mem 的对齐分支失败走 C2-3 的 inline
//     `emitProtoHaltExit(kLiftStopSseAlign)`（真 fault），成功臂按 C2-2 spill → invalidate →
//     reload 覆盖；`!closure` 保留原拒因 `SSE`（单根 D 没有 closure 的 9 槽 live-out 形状）。
//   ★ C2-2：mem 目的 + 寄存器计数的 shift / shld / shrd 与**非 lock** `cmpxchg [mem]` 也不再在这里拒
//     —— 它们的 mid-block canonical 恢复由 D 发射器每个 invalidate 站点的 spill → invalidate →
//     reload 覆盖；`lock cmpxchg` 仍由下一行 `guestAtomicKindOf` 归 atomic（C2-4）。
//   判据 = 发射器对这条 insn 会引用 `%cpu`（逐条对照见 `.tmp/radical-aot/p2b-plan.md` §1.2）：
//     `Op::Call`（lift_dyn / lift_cc / shim）· `Op::Sse`（cpuGep kXmm）·
//     停机类与原子闸（`@lift_stop`）· Div/Idiv（C2-3 起 closure 走 inline `emitProtoHaltExit`）·
//     rep 串操作（`@lift_rep_bulk`）。
//     （`opIsX87` 已从本表移除；它的 `%cpu` 由 D 入口的按需 prelude 提供。）
// =====================================================================================
static const char* protoDabiNeedsCpuReason(const Insn& in, bool closure) {
    if (in.op == Op::Call) {
        if (!closure) return "guest call / shim / host call";
        return nullptr;  // 闭包：D→D 或显式桥
    }
    if (in.op == Op::Sse) return closure ? nullptr : "SSE";
    switch (in.op) {
        case Op::Hlt:
        case Op::Int3:
        case Op::Int:
        case Op::Other:
        case Op::Invalid:
            return closure ? nullptr : "guest stop";
        case Op::Div:
        case Op::Idiv:
            // ★ C2-3：D closure 已能发 inline halt 冷块（`emitProtoHaltExit`）；单根 D 没有
            //   closure 的 9 槽 live-out 形状 ⇒ 保留原拒因（⛔ 不要为此把单根半开）。
            return closure ? nullptr : "div/idiv #DE stop";
        default:
            break;
    }
    // ★ C2-2：mem 目的 + 寄存器计数的移位 / shld / shrd、以及**非 lock** 的 `cmpxchg [mem]`
    //   不再在这里拒 —— 它们的块中途 `invalidateRegs()` 站点现在由
    //   `spillAllRegsToCanonical()` → invalidate → `reloadAllRegsFromCanonical()` 覆盖（发射器
    //   `emitShiftReg` / `emitShldShrd` / `emitCmpxchg` 的 D 分支，生成期同形 IR 检查见
    //   `verifyProtoRepStoresCoverReload`）。⛔ 不要在这里按 op0 Mem 重新加门。
    // ★ C2-4：原子 RMW 的 D gate 改为 **closure-only 放行**（判据仍是 `guestAtomicKindOf`，唯一分类器）：
    //   D closure 的 `emitAtomicGate` 读 `HostCtx.cpu` 的 bool、失败走 inline `emitProtoHaltExit`
    //   （`kLiftStopAtomic`，不提交 `fault_commit`），成功臂继续既有 RMW（lock cmpxchg 走 C2-2 canonical）；
    //   单根（`!closure`）仍保留原拒因。⛔ 不得在这里按 op / EA 另开小门（第二套 atomic 判定）。
    if (guestAtomicKindOf(in, nullptr)) return closure ? nullptr : "guest atomic RMW (C2 gate)";
    if (in.rep != 0 && (in.op == Op::Movs || in.op == Op::Stos || in.op == Op::Lods ||
                        in.op == Op::Scas || in.op == Op::Cmps)) {
        // ★ P2b-5：闭包里的 rep 走 `@lift_proto_rep_bulk`（D-ABI 版本，canonical ↔ cpu 各 40 B）；
        //   非 rep 的 scas/cmps 本来就是纯 IR，不引用 `%cpu`。单函数原型仍然拒绝 rep。
        if (closure) return nullptr;
        return "rep string op";
    }
    // ★ U1：`fs:` / `gs:` 内存操作数不再拒 —— D 体 `eaOf` 的两级取址不引用 `%cpu`。
    // ★ C2-1：段寄存器**操作数**（`mov ax, fs` / `mov [mem], ss`）也不再拒 ——
    //   `readRegValue` / `writeRegValue` 的 `RegClass::Seg` 分支走 `cpuGep()`，由 D 入口的
    //   按需 prelude 提供 `%cpu`；读写活 `X86.seg`。
    //   ⛔ 1/2/4 字节内存大小门仍在 `unsupportedReasonOf`。
    return nullptr;
}

std::string FnEmit::run() {
    // ★ 三个开关都关 ⇒ **整段跳过**（连 preds/succs 都不算）⇒ 默认档逐字节不变是结构性的。
    // ★ P2b-5 / P4-M1：**闭包的块入口 phi 传播不依赖 A / JOIN 开关**。`emitProtoPhi` 读 `preds_`
    //   / `succs_`，而它们只在 `buildSsaGraph()` 里建。OFF-SSA + closure 时若不建图，
    //   `emitProtoPhi` 早退 ⇒ 跨块寄存器**静默回到 `v1EntryValue`（入口值）**——正是 P3-M2 的
    //   形状（实测：`bb_4E8BDE` 的 ESP 用了入口值而不是 D→D callee 的 live-out）。
    //   ⇒ `dabi_closure_` 也建图（只做分析，不改 A 的发射）；默认档 `dabi_closure_ == false` 不变。
    if (a_on_ || ssa_stats_ != nullptr || join_stats_ != nullptr || b_on_ || dabi_closure_) buildSsaGraph();
    std::vector<std::uint32_t> entries = comp_.entries;
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());

    // ★ 本单：`ir_target_` 非空 ⇒ 定义行挂 `#0 {`（属性组在 `emitPrologue` 里发；两组值同源）；
    //   空 ⇒ **不挂属性组**（既有夹具 / `--check` / golden 走的就是这条路；P1a 之后 define 形状
    //   已是 3 参，⛔ 不要再按“与旧产物逐字节相同”理解）。
    if (dabi_) {
        // ---- P2a：单函数 D-ABI 原型（只允许"一个 entry / 一个块 / 以 ret 收尾"）----
        //   ⛔ 放宽这条 = 需要 D↔old 桥 / shim 同步 / SEH，那是全量 P2，不是本原型。
        // ★ P2b v1 的 header / live-in prelude 是**后置插入**的（集合在发射完才知道）。
        //   `--gpr-live-flush` 维护的 `off_body_` 是 body_ 的另一份带被跳过 store 的文本，插入会错位
        //   ⇒ 这条组合显式拒绝（默认 OFF，原型 route 也不用）。
        if (track_off_body_) {
            fail("proto-dabi: --gpr-live-flush is not supported with the v1 specialized body");
            return body_;
        }
        if (!dabi_closure_) {
            if (entries.size() != 1 || entries[0] != comp_.root) {
                fail("proto-dabi: component must have exactly one entry (the root)");
                return body_;
            }
        }
        if (structure_.intrinsic_roots.count(comp_.root) != 0 && !dabi_closure_) {
            // ★ C2-7：closure 的 D intrinsic 根走 D 形态入口（与 dabiUnsupportedReason 同判据）；
            //   单根 D 保留原拒因（没有 closure 的 9 槽 live-out 形状）。
            fail("proto-dabi: intrinsic root is out of scope");
            return body_;
        }
        if (!dabi_closure_ && comp_.blocks.size() != 1) {
            fail("proto-dabi: component must have exactly one block (needs D<->old bridge otherwise)");
            return body_;
        }
        if (!dabi_closure_) {
            const GenBlock& only = comp_.blocks.begin()->second;
            if (only.ea != comp_.root || !only.terminated || only.insns.empty() ||
                only.insns.back().op != Op::Ret) {
                fail("proto-dabi: block must end with guest `ret`");
                return body_;
            }
        }
        // ---- P2b / M1（v13 / #78）：把"dabi 体里出现需要 %cpu 的形状"从 clang 的 undefined value
        //   （构建红）改成**点名 fail()**。与上面 5 条并列，⛔ 不静默。
        //   ★ P2b-2：闭包模式下 `Op::Call` / 停机类走显式桥（由 `emitProtoCall` / `emitProtoStop`
        //     接管），所以扫描对这两类放行。
        //   ★ C2-x87 / C2-1 / C2-2 / C2-3 / C2-4 / C2-5：x87、Packed / 段、mem-dest shift/shld 与
        //     非 lock cmpxchg、div/idiv、atomic、SSE 都已按各自批次放行；扫描仍按
        //     `protoDabiNeedsCpuReason(in, dabi_closure_)` 判形状（SSE 是 closure-only）。
        //   ★ U1：`fs:` / `gs:` 内存操作数也已放行（`eaOf` 走 `%host → HostCtx.cpu → X86`）。
        //   `cur_ea_` 置成 root：`fail()` 会拼 `@ 0x<cur_ea_>`，不让它带上一轮/上一个块的陈旧 EA。
        cur_ea_ = comp_.root;
        for (const auto& bkv : comp_.blocks) {
            const GenBlock& b = bkv.second;
            const char* block_why = nullptr;
            if (inShimPage(b.ea))
                block_why = "shim stub page block entry";
            else if (structure_.host_hook_eas.count(b.ea) != 0)
                block_why = "host hook entry (@lift_host_hook)";
            else if (structure_.plugin_init_eas.count(b.ea) != 0)
                block_why = "plugin opcode init entry";
            if (block_why != nullptr) {
                fail(std::string("proto-dabi: guest call/shim/stop/SSE is out of scope "
                                 "(needs full P2) [") +
                     block_why + " @ block 0x" + hexEa(b.ea) + "]");
                return body_;
            }
            for (const Insn& in : b.insns) {
                if (const char* why = protoDabiNeedsCpuReason(in, dabi_closure_)) {
                    fail(std::string("proto-dabi: guest call/shim/stop/SSE is out of scope "
                                     "(needs full P2) [") +
                         why + " @ insn 0x" + hexEa(in.ea) + "]");
                    return body_;
                }
            }
        }
        // ★ 先发 support（类型 / declare / `@lookup_entry` / `@lift_enter`）：
        //   LLVM 的命名类型必须先定义再使用（`extractvalue %GuestRet` 在 opaque 类型上非法）。
        // ★ P2b v1：specialized body 的 live-in / live-out 集合要到 body 发射完才知道 ⇒ header /
        //   `%g_<F>_in` / `%g_<F>_out` / `%st` / extractvalue 由 `finalizeProtoV1` 后置插入；
        //   这里只记 body 起点，**不发 P2a 的 9 条入口 load**（那是 v0b 形状）。
        emitProtoSupport();
        v1_fn_start_ = body_.size();
        // ★ P3.5（复审 M2 的结构版）：**synthetic entry 块**。
        //   为什么不是"root 块第一个发射"：root 不一定是 CFG 的入口（回边可以跳回 root），
        //   把它当 entry 会让"回到 root 的边"变成"entry 有前驱"⇒ LLVM 直接拒
        //   （实测 `Entry block to function must not have predecessors!` @ `bb_42A550` / `bb_42CC60`）。
        //   也不该把 prelude 放进 root 块：entry≠root 时 `%st`/`%ins` 的 extractvalue 不支配后续块。
        //   ⇒ 单开一个只做 prelude 的 entry 块，末尾 `br label %bb_<root>`：它支配全部块，
        //     且 root 块从此**有前驱**（回边合法）。块的发射顺序仍是 EA 升序（⛔ 不改）。
        put("; $PDABI_PRELUDE$\n");
    } else {
        put("define i32 @" + fnName() + "(ptr %cpu, ptr %mem, i32 %ea)" +
            (ir_target_.empty() ? "" : " #0") + " {\n");
        put("entry:\n");
        // ★ 2026-12-09（P1a）：`%st` 不再由调用方传 —— 入口自己从 `%cpu` 派生（零偏移 i8 GEP =
        //   `cpu.r[0]` 的别名）。所有 `%st` use（`stGep` / `loadReg` / `flushRegs` / 内建块）逐字不变。
        //   ⚠ 优化后会折叠成 `%cpu`；这不影响正确性，只是"IR 文本里看得到 `%st = gep`"只在未优化
        //   `.ll` 层成立。⛔ 不要改成非零偏移（会读错字段）。
        put("  %st = getelementptr i8, ptr %cpu, i64 0\n");
        // ★ 2026-12-09（P2a · `--tick-inline`）：`%cpu + kInsns` 的 GEP **每函数一条**，发在 entry 里。
        //   它支配所有 `flushTick()` 站点（`switch` 从 `entry` 出发，`bad` 只 trap）⇒ 全函数复用。
        //   OFF 档一行都不发 ⇒ 产物逐字节不变。
        if (ir_target_.tick_inline) {
            insns_ptr_ = tmp();
            put("  " + insns_ptr_ + " = getelementptr i8, ptr %cpu, i64 " +
                std::to_string(static_cast<long long>(x87l::kInsns)) + "\n");
        }
        // ★ A3：这里**不再**预先发 9 条 `%p_sN = getelementptr i8, ptr %st, i64 K`。
        //   那些 GEP 在旧实现里**一次都没被用过**（`loadReg` / `flushRegs` 各自另发），
        //   每函数 9 行纯死语句。现在 GEP 由 `stGep(i)` 在**首次使用处**按需发射、块内复用。
        put("  switch i32 %ea, label %bad [\n");
        for (std::uint32_t ea : entries) {
            // ★ 内建表里的**单元根**：case 走内建块 `lintr_entry_<EA>`；其他 entry（含 resume EA）仍是 `bb_<EA>`。
            put("    i32 " + i32c(ea) + ", label " + switchLabelFor(ea) + "\n");
        }
        put("  ]\n\n");

        put("bad:\n");
        add("call void @llvm.trap()");
        add("unreachable");
        ++stats_->traps_bad;
    }

    // ★ 内建入口块（v1：`_memcpy`）必须在 block 之前发（U：switch 根 case → lintr_entry；
    //   D：entry_pdabi 根分支 → lintr_entry；两者都仍发原 guest 根块 `bb_<root>`）。
    for (const auto& kv : structure_.intrinsic_roots) {
        if (kv.first != comp_.root) continue;
        put("\n");
        emitIntrinsicMemcpyEntry(kv.first);
    }
    if (failed_) return body_;

    // ★ P3.5（复审 M2，**结构版**）：块的发射顺序**恢复 EA 升序**。
    //   曾经试过"root 块第一个发射"（让 entry = root），但那会让"回到 root 的回边"变成
    //   "entry 有前驱" ⇒ LLVM 拒：`Entry block to function must not have predecessors!`
    //   （实测 `bb_42A550` / `bb_42CC60`）。现在的形状是：`run()` 先发一个 synthetic entry 块
    //   （`entry_pdabi:`，只放 `%st` + 全部 `%ins` extractvalue，末尾 `br label %bb_<root>`）
    //   ⇒ 它支配所有块；root 块有前驱（回边合法）；顺序不变。
    for (const auto& kv : comp_.blocks) {
        put("\n");
        emitBlock(kv.second);
        // ★ 2026-12-04：生成期硬失败（不 inline 的形态 / flags 活性自相矛盾）⇒ 不再继续发射。
        if (failed_) return body_;
    }
    in_block_body_ = false;  // 函数尾的 `bb_exit_*` / 停机出口不是任何 guest 块的内联子块
    if (dabi_) {
        if (dabi_closure_) {
            // ★ P2b-3 / M1：闭包出口块**已就地发**（`emitJcc` 的两臂 / `emitEdge` 的非本地边）——
            //   用的是**分支点当刻**的寄存器缓存。函数尾再统一发会读到"最后一个块"的缓存
            //   （review M1：`%t128` 不支配 `bb_exit_4E7860`）⇒ 这里只留**硬断言**，⛔ 不兜底。
            if (!exit_ea_.empty()) {
                fail("proto-dabi v1: exit block emitted without a branch-site snapshot (bb_exit_" +
                     hexEa(*exit_ea_.begin()) + ")");
                return body_;
            }
            if (!halt_labels_.empty()) {
                fail("proto-dabi v1: unexpected halt site after block emission");
                return body_;
            }
            // ★ 生成期守卫（能红）：根块有 guest 前驱（自环 / 回边）⇒ 它除 `entry_pdabi` 外还有
            //   真实入边 ⇒ **必须**发过本块 proto phi。把"根块也发 phi"的条件改回 / 漏补
            //   synthetic entry 入边，都在这里点名（⛔ 不靠"生成物看起来对"）。
            {
                const auto rpit = preds_.find(comp_.root);
                if (rpit != preds_.end() && !rpit->second.empty() &&
                    proto_phi_blocks_.count(comp_.root) == 0) {
                    fail("proto-dabi v1: ROOT-PHI: root bb_" + hexEa(comp_.root) +
                         " has guest predecessors (back edge / self-loop) but emitted no block phi");
                    return body_;
                }
            }
            // ★ P2b-3 / M2：延迟 phi 的 token 必须在插入 header / prelude **之前**替换掉
            //   （token 只出现在 specialized body 的块里 ⇒ 一定在 `v1_prelude_pos_` 之后，
            //   替换不会让已记录的插入点偏移）。
            resolveProtoPhiLabelTokens();
            if (failed_) return body_;
            resolveProtoPhiTokens();
            if (failed_) return body_;
            // ★ P2b-4：**跨分量 jcc / jmp 的一次性读数**（裁决依据，见 p2b4-plan §4）。
            //   这些边在 v1 里只能发 `bb_exit_<EA>_<n>`（HANDOFF）：目标 component 没有被选进闭包
            //   ⇒ 没有 `%bb_<EA>` 可 `br`，也没有 D 帧续接（本帧的 `%ret_ea` 对不上 funclet 的
            //   `ret n`）。读数是"这个闭包里有几条这样的边、分别是谁" —— 判据不是"看着像"。
            {
                std::string xs;
                for (const auto& bkv : comp_.blocks) {
                    const GenBlock& b = bkv.second;
                    if (!b.terminated || b.insns.empty()) continue;
                    const Insn& term = b.insns.back();
                    std::uint32_t tgts[2] = {0, 0};
                    int nt = 0;
                    if (term.op == Op::Jcc) {
                        tgts[nt++] = genBranchTarget(term);
                        tgts[nt++] = term.ea + term.length;
                    } else if (term.op == Op::Jmp && term.op0().kind == OpKind::Imm) {
                        tgts[nt++] = genBranchTarget(term);
                    }
                    for (int k = 0; k < nt; ++k) {
                        if (localBlockEdge(tgts[k]) || !protoExitTarget(tgts[k])) continue;
                        if (!xs.empty()) xs += ", ";
                        xs += "bb_" + hexEa(b.ea) + "->0x" + hexEa(tgts[k]);
                    }
                }
                proto_cross_exits_ = xs.empty() ? "none" : xs;
            }
        } else if (!exit_ea_.empty() || !halt_labels_.empty()) {
            fail("proto-dabi: unexpected exit / halt site after block emission");
            return body_;
        }
        put("}\n");  // specialized body 的收尾（header 在 finalizeProtoV1 里后置插入）
        finalizeProtoV1();
        return body_;
    }
    for (std::uint32_t ea : exit_ea_) {
        put("\nbb_exit_" + hexEa(ea) + ":\n");
        add("ret i32 " + i32c(ea));
    }
    // ★ `lift_one` 的停机出口：`lift_one` 返回 false ⇒ `ret i32 kLiftHalt`
    //   （trampoline 见到它就按 `cpu.stop_kind` / `stop_why` 报停机，⛔ 不许当成"跑完了"）。
    //   统一在函数尾发：块中间发 `ret` 会让后面的指令变成新块的第一条。
    for (const HaltSite& hs : halt_labels_) {
        put("\n" + hs.label + ":\n");
        if (hs.kind != 0xFFFFFFFFu) {
            // ★ `#DE` 等停机面：先 `lift_stop`（置 running/stop_why），再回 trampoline
            add("call void @lift_stop(ptr %cpu, i32 " + i32c(hs.ea) + ", i32 " + std::to_string(hs.kind) + ")");
            stats_->used_lift_stop = true;
            ++stats_->lift_stop_sites;
        }
        add("ret i32 " + i32c(::kLiftHalt));
    }
    put("}\n");
    // ★ §2.4 的生成期硬检查（只在 `--gpr-live-flush` 且真的跳过过 store 时跑）：读**已发射的
    //   IR 文本**复算"目标闭包里该槽第一次访问是不是 store"；不一致 ⇒ `failed_` ⇒ `lift-gen` exit 1。
    // ★ 父级裁决 ③：内联子块 → 所属 guest 块归一化后的 pred 数必须与 `preds_` 一致。
    if (!failed_ && a_on_) verifySsaPredsAgainstIr();
    // ★ Phase 2 的 label 级硬校验（incoming 必须逐 label 等于 `preds_`、phi 必须在块首、
    //   单前驱块不得有 phi）。⛔ 不复用上面那条（它按 owner 折叠）。
    if (!failed_ && phi_on_) verifyJoinPhiAgainstIr();
    // ★ S1 的生成期硬检查只对"S1 单独决定跳过"的槽成立（它要求目标块沿后继闭包第一次访问是
    //   store）。B ON 时被跳过的槽是由 seed 接住的（目标块从缓存读，不一定有 store）⇒ 这个检查
    //   在 both-ON 下会**假红**（设计契约 §2.4 的已知形状）。B 的等价检查是 `joinExitSkipMask`
    //   的 `cacheFree` 逐目标核 + `tests/lift_gpr_ssa_join.cpp` 的槽集合断言。
    if (!failed_ && ir_target_.gpr_live_flush && !b_on_ && !gpr_skipped_.empty())
        verifyGprSkipsAgainstIr();
    if (ssa_stats_ != nullptr) ssa_stats_->st_store_lines = st_store_lines_;
    return body_;
}

}  // namespace

// =====================================================================================
// 块的后继边（分区与发射共用；唯一一份）
// =====================================================================================
std::string genFunctionName(std::uint32_t root) { return "lift_cc_" + hexEa(root); }

// ★ C1b-1：目标入口符号面（只建立稳定 helper；C1b-1 不调用、不切换当前发射命名）。
std::string genHostDEntryName(std::uint32_t root) {
    return std::string(kHostDEntryPrefix) + hexEa(root);
}

std::string genUEntryName(std::uint32_t root) {
    return std::string(kUEntryPrefix) + hexEa(root);
}

std::string entryNameFor(std::uint32_t owner_root) {
    return isUExceptionRoot(owner_root) ? genUEntryName(owner_root) : genHostDEntryName(owner_root);
}

std::uint32_t genBranchTarget(const lift::Insn& insn) {
    if (insn.op0().kind != OpKind::Imm) return 0;
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(insn.ea) + insn.length +
                                      static_cast<std::int64_t>(
                                          static_cast<std::int32_t>(static_cast<std::uint32_t>(
                                              insn.op0().imm))));
}

std::vector<GenEdge> genBlockEdges(const GenBlock& block) {
    std::vector<GenEdge> out;
    if (block.insns.empty()) return out;
    const lift::Insn& last = block.insns.back();
    if (!block.terminated) {
        out.push_back(GenEdge{last.ea + last.length, false, false});
        return out;
    }
    switch (last.op) {
        case Op::Call:
            out.push_back(GenEdge{last.ea + last.length, true, false});
            break;
        case Op::Jmp:
            if (last.op0().kind == OpKind::Imm) out.push_back(GenEdge{genBranchTarget(last), false, false});
            else out.push_back(GenEdge{0, false, true});
            break;
        case Op::Jcc:
            out.push_back(GenEdge{genBranchTarget(last), false, false});
            out.push_back(GenEdge{last.ea + last.length, false, false});
            break;
        case Op::Ret: out.push_back(GenEdge{0, false, true}); break;
        default: break;  // Hlt/Int3/Int：没有静态后继（本轮也只会生成 trap）
    }
    return out;
}

namespace {

// ★ 2026-12-14（S2）：**静态环闸口** —— 按当前 IR 重算"跨分量 jmp/jcc/fallthrough 的 D-root 目标边"
//   转移图的 SCC。只把 **D-root 目标**的可转站点纳入图（非 root 目标不在 S2 的转化面里，
//   S3 的 `@lift_call_guest` 也不在旧分析里产生新环）；节点 = D component root，边 = root → target root。
//   ⚠ 这里**必须**与发射器用同一份资格判定（`protoTailKindOf`）与同一份本地块判据：否则闸口会
//   "少挡 / 多挡"而站点账对不上（后置条件会红）。
//   返回值 = 环上站点键集合；同时写 stats 的候选 / SCC 读数。
static std::set<std::uint64_t> computeProtoTailCycleSites(
    const std::vector<GenComponent>& components, const GenIrTarget& proto_target,
    const GenStructure& structure, const std::set<std::uint32_t>& gpr_entries,
    const std::set<std::uint32_t>& dropped,
    const std::map<std::uint32_t, std::uint32_t>& entry_owner, GenEmitStats* stats) {
    struct Site {
        std::uint32_t root;
        std::uint32_t block;
        std::uint32_t target;
        bool jcc;
    };
    std::map<std::uint32_t, std::set<std::uint32_t>> edges;
    std::vector<Site> droot_sites;
    std::vector<Site> uref_sites;
    for (const GenComponent& comp : components) {
        if (proto_target.proto_dabi_eas.count(comp.root) == 0) continue;
        for (const auto& bkv : comp.blocks) {
            const GenBlock& b = bkv.second;
            if (b.insns.empty()) continue;
            // ★ C2-x87（既有 S3 站点账的修正）：闭包 D 体里的停机类指令经 `emitStop` →
            //   `emitProtoStop` 就地 `ret`，**不会**发 fallthrough / 控制流边。候选扫描若仍按
            //   块尾指令计边，`proto_tail_uref_sites != proto_tail_candidates_uref` 会硬红
            //   （x87 放行后 `_cos` 的 `movlpd` = Op::Other 首次暴露；⛔ 不是 x87 语义）。
            //   判据 = 发射器同一组停机 op（与 buildSsaGraph 共用 `blockHasStopOp`）。
            if (blockHasStopOp(b)) continue;
            const Insn& last = b.insns.back();
            struct Cand {
                std::uint32_t ea;
                bool jcc;
            };
            std::vector<Cand> cands;
            if (!b.terminated) {
                // fallthrough（`emitEdge(last.ea + last.length)`）
                cands.push_back(Cand{last.ea + last.length, false});
            } else if (last.op == Op::Jmp && last.op0().kind == OpKind::Imm) {
                cands.push_back(Cand{genBranchTarget(last), false});
            } else if (last.op == Op::Jcc) {
                const std::uint32_t t = genBranchTarget(last);
                const std::uint32_t f = last.ea + last.length;
                cands.push_back(Cand{t, true});
                if (f != t) cands.push_back(Cand{f, true});  // 退化 jcc 只走一次 emitEdge
            }
            for (const Cand& c : cands) {
                // 三条发射路径都在 tail 之前先判本地块 ⇒ 本地块不是跨分量出口。
                if (comp.blocks.count(c.ea) != 0) continue;
                const ProtoTailKind k =
                    protoTailKindOf(c.ea, proto_target, structure, gpr_entries, dropped, entry_owner);
                if (k == ProtoTailKind::None) continue;
                const Site site{comp.root, b.ea, c.ea, c.jcc};
                if (k == ProtoTailKind::DRoot) {
                    edges[comp.root].insert(c.ea);
                    droot_sites.push_back(site);
                } else {
                    uref_sites.push_back(site);
                }
            }
        }
    }
    for (const Site& site : droot_sites) {
        ++stats->proto_tail_candidates_droot;
        ++(site.jcc ? stats->proto_tail_candidates_droot_jcc
                    : stats->proto_tail_candidates_droot_inline);
    }
    for (const Site& site : uref_sites) {
        ++stats->proto_tail_candidates_uref;
        ++(site.jcc ? stats->proto_tail_candidates_uref_jcc
                    : stats->proto_tail_candidates_uref_inline);
    }
    // ---- Tarjan SCC（节点 = 边图里出现的 D-root；边数 = 候选 D-root 站点数，去重）----
    std::set<std::uint32_t> nodeset;
    for (const Site& site : droot_sites) {
        nodeset.insert(site.root);
        nodeset.insert(site.target);
    }
    const std::vector<std::uint32_t> nodes(nodeset.begin(), nodeset.end());
    std::map<std::uint32_t, int> id;
    for (std::size_t i = 0; i < nodes.size(); ++i) id[nodes[i]] = static_cast<int>(i);
    std::vector<std::vector<int>> adj(nodes.size());
    for (const auto& kv : edges) {
        const int a = id.at(kv.first);
        for (const std::uint32_t t : kv.second) adj[a].push_back(id.at(t));
    }
    std::vector<int> index(nodes.size(), -1);
    std::vector<int> low(nodes.size(), 0);
    std::vector<int> comp_id(nodes.size(), -1);
    std::vector<char> on_stack(nodes.size(), 0);
    std::vector<int> stack;
    std::vector<int> comp_size;
    int counter = 0;
    int ncomp = 0;
    std::function<void(int)> strong = [&](int v) {
        index[v] = low[v] = counter++;
        stack.push_back(v);
        on_stack[v] = 1;
        for (const int w : adj[v]) {
            if (index[w] < 0) {
                strong(w);
                low[v] = std::min(low[v], low[w]);
            } else if (on_stack[w]) {
                low[v] = std::min(low[v], index[w]);
            }
        }
        if (low[v] == index[v]) {
            int sz = 0;
            while (true) {
                const int w = stack.back();
                stack.pop_back();
                on_stack[w] = 0;
                comp_id[w] = ncomp;
                ++sz;
                if (w == v) break;
            }
            comp_size.push_back(sz);
            ++ncomp;
        }
    };
    for (int v = 0; v < static_cast<int>(nodes.size()); ++v)
        if (index[v] < 0) strong(v);
    std::vector<char> self_loop(nodes.size(), 0);
    for (std::size_t a = 0; a < nodes.size(); ++a)
        for (const int w : adj[a])
            if (w == static_cast<int>(a)) self_loop[a] = 1;
    std::vector<char> cyc_comp(ncomp, 0);
    for (int c = 0; c < ncomp; ++c)
        if (comp_size[c] > 1) cyc_comp[c] = 1;
    for (std::size_t a = 0; a < nodes.size(); ++a)
        if (self_loop[a]) cyc_comp[comp_id[a]] = 1;
    std::uint64_t sccs = 0;
    std::uint64_t cycle_nodes = 0;
    for (int c = 0; c < ncomp; ++c) {
        if (!cyc_comp[c]) continue;
        ++sccs;
        cycle_nodes += static_cast<std::uint64_t>(comp_size[c]);
    }
    stats->proto_tail_cycle_sccs = sccs;
    stats->proto_tail_cycle_nodes = cycle_nodes;
    std::set<std::uint64_t> gate;
    for (const Site& site : droot_sites) {
        const int a = id.at(site.root);
        const int b = id.at(site.target);
        if (comp_id[a] == comp_id[b] && cyc_comp[comp_id[a]] != 0)
            gate.insert(protoTailSiteKey(site.block, site.target));
    }
    stats->proto_tail_cycle_gate_sites = gate.size();
    return gate;
}

// ★ 所有 body 发射的**唯一**入口（`emitModule` 与 `emitModuleSplit` 都只经这里）。
//   ★★ 红线（design.md §3.2-3）：`entry_owner` 与 `block_flags` 都在这里按 **全集** 算一次。
//   拆分的每一份**复用**这一份结论；按份重算会让跨份静态 `call` 静默退化成 `ret i32`
//   （`ownerOf` 查不到目标 ⇒ 走派发），并改变 `call` 边的 flags 物化 —— 语义还"等价"，
//   但产物形状与 `s7_*` 读数全变，而且**没有任何东西会喊**。
bool emitBodies(const std::vector<GenComponent>& components,
                const std::set<std::uint32_t>& entry_set,
                const std::set<std::uint32_t>& dropped_blocks, const GenStructure& structure,
                GenEmitStats* stats, std::vector<GenUnsupported>* unsupported,
                std::vector<std::string>* chunks, const GenIrTarget& ir_target,
                bool externalize_support = false,
                std::set<std::uint32_t>* eff_selected = nullptr) {
    // ★ `--resume-tail` 的开关照进 stats：`emitPrologue` 只拿得到 `GenEmitStats`，而头行
    //   `resume-tail sites=…` 必须**只在 ON 档**出现 ⇒ 用一个显式模式位，⛔ 不靠"计数非零"猜
    //   （ON 档也可能所有站点都被保守条件跳过，那时仍要打出分项读数）。
    stats->resume_tail_mode = structure.resume_tail;
    // ★ `--edge-tail` 的开关照进 stats：同一条理由（头行只在 ON 档出现，⛔ 不靠计数非零猜）。
    stats->edge_tail_mode = structure.edge_tail;
    // ★ `--host-call-nonstruct` 的开关照进 stats：同一条理由（头行只在 ON 档出现，⛔ 不靠计数非零猜）。
    stats->host_call_nonstruct_mode = structure.host_call_nonstruct;
    // ★ S7：入口 EA → 单元根（调用目标的归属）。**用 components 自己的 entries**（含 D21 跳表加进来的），
    //   与派发表同一份来源 ⇒ 不会出现"表里有、这里没有"。
    std::map<std::uint32_t, std::uint32_t> entry_owner;
    for (const GenComponent& c : components) {
        for (const std::uint32_t ea : c.entries) entry_owner.emplace(ea, c.root);
    }
    // ★ S7：钩子 EA 必须在**派发边界**上（否则 `ret i32 <EA>` 会在 trampoline 里响亮停）。
    //   `lift-gen` 已经按"这一份模块的入口集"过滤过（小根集模块里可能没有钩子点）；
    //   这里再复核一次，防止将来有人绕过那条过滤 ⇒ 生成期硬错（⛔ 不静默降级成"钩子失效"）。
    for (const std::uint32_t hook : structure.hook_eas) {
        if (entry_owner.count(hook) == 0) {
            std::fprintf(stderr,
                         "emulator-lift-gen: host hook EA %08X is not in the entry set (S7 cannot stay on a dispatch boundary)\n",
                         hook);
            return false;
        }
    }
    // ★ S3-c：**任何** FnEmit 构造之前跑一次块图上的 flags 活性（plan §1.6(b) 的第 1 步）。
    //   失败 = 生成器内部不一致（不动点不收敛）⇒ 返回 false ⇒ `lift-gen` 退出码 1（构建红）。
    std::map<std::uint32_t, BlockFlags> block_flags;
    {
        std::string liveness_err;
        if (!computeFlagsLiveness(components, entry_set, &block_flags, stats, &liveness_err)) {
            std::fprintf(stderr, "emulator-lift-gen: flags liveness computation failed: %s\n", liveness_err.c_str());
            return false;
        }
    }
    // ★ GPR 活性（`--gpr-live-flush` / `--gpr-live-stats`）：同一份块图、**全局算一次**（与
    //   `entry_owner` / `block_flags` 同一红线：按份重算会让跨份边静默退化）。两个开关都关 ⇒
    //   `gpr_live` 保持空、指针为 nullptr ⇒ 所有 mask = 0xFF ⇒ 产物与今天**逐字节相同**。
    // ★ 入口判据 = **派发入口集**（`entry_owner` 的键 = `components` 的 `entries` 并集，含 D21 跳表
    //   case）。⛔ 不能用 `entry_set`（= `all_entries`）：那是"边目标要不要 `ret i32`"的判据，
    //   故意不含 D21（`lift_gen.cpp` 的 `addJumpTableEntries` 头注）⇒ 用它会让 switch case 目标的
    //   前驱回填被过滤，违反 §4-2/§4-3（复审 verify-stage1 §A.3 / R1）。
    std::set<std::uint32_t> gpr_entries = entry_set;
    for (const GenComponent& c : components) gpr_entries.insert(c.entries.begin(), c.entries.end());
    std::map<std::uint32_t, std::uint8_t> gpr_live;
    // ★ 复审 (d)：`want_gpr` 必须覆盖 region B —— `S0B1`（A OFF / B ON）时 `gpr_live_` 不能是空指针。
    //   ★ Phase 1：B **硬依赖 A**（CLI 已 exit 2；这里再兜一次，⛔ 不许绕过 API 拿到"没有 seed 的删
    //   store"—— 那会静默丢值）。
    if (ir_target.gpr_ssa_join && !ir_target.gpr_ssa) {
        std::fprintf(stderr,
                     "emulator-lift-gen: gpr_ssa_join requires gpr_ssa (region B Phase 1 needs region A "
                     "exit snapshots)\n");
        return false;
    }
    const bool want_join = ir_target.gpr_ssa_join_stats || ir_target.gpr_ssa_join;
    const bool want_gpr = ir_target.gpr_live_flush || ir_target.gpr_live_stats || want_join;
    GprJoinFlow join_flow;
    if (want_gpr) {
        std::string gpr_err;
        if (!computeGprLiveness(components, gpr_entries, dropped_blocks, structure, &gpr_live,
                                want_join ? &join_flow : nullptr,
                                ir_target.gpr_ssa_join && ir_target.gpr_ssa_phi, &gpr_err)) {
            std::fprintf(stderr, "emulator-lift-gen: GPR liveness computation failed: %s\n",
                         gpr_err.c_str());
            return false;
        }
    }
    GprLiveStats gpr_total;
    GprSsaStats ssa_total;
    GprJoinStats join_total;
    bool proto_support_emitted = false;
    // ★ P3.5（`--proto-dabi-skip-unsupported`）：**先分类、再发射**。
    //   为什么不能"发射失败再回退"：闭包模式下 D→D 站点 / `@g_<EA>` 的引用是**发射前**就决定的
    //   （`d2d = proto_dabi_eas.count(target)`、`%g_<EA>_in/_out` 类型），中途丢掉一个根会在 IR 里
    //   留下未定义引用（实测 `use of undefined value '@g_4C1EA0'`）。
    //   ⇒ 先用**同一份发射器**对每个选中的根做一次"探针"发射（丢弃文本、用 scratch stats），
    //   失败者从 `proto_dabi_eas` 里剔除并记进覆盖报告；主发射只看幸存者。
    //   代价 = 选中根的一次额外发射（8 根约 1 s；⛔ 不影响 OFF 产物一个字节）。
    GenIrTarget eff_proto = ir_target;
    if ((ir_target.proto_dabi_skip_unsupported || ir_target.proto_dabi_probe_only) &&
        !ir_target.proto_dabi_eas.empty()) {
        // ★ 探针必须**关掉 skip** 再跑：否则静态预检会把"不支持的根"直接当 thunk 发成功，
        //   探针就会把它误判成幸存者 ⇒ `@lookup_entry` 仍然引用一个不存在的 `@g_<EA>`
        //   （实测 `use of undefined value '@g_4C1EA0'`）。关掉 skip ⇒ D 体的硬检查真的 fire。
        // ★ M1（复审）：**不动点迭代** —— 探针的输入必须是"当前候选集"（`eas` + `closure` 都跟着变），
        //   否则 closure 翻转 / D→D↔桥翻转会让"探针通过的根在主发射里 fail()"（或反之）。
        //   每轮只剔除、不新增 ⇒ 必然收敛（≤ |eas| 轮）。
        std::set<std::uint32_t> candidates = ir_target.proto_dabi_eas;
        // ★ M1 / 复审：上限**从输入推出来**（每轮至少少 1 个根 ⇒ ≤|eas| 轮必收敛）。
        //   ⛔ 不要写死 64：|eas| ≥ 65 时会在"用上一轮超集探出来的幸存者"上退出 —— 那**不是**不动点，
        //   而且最后一轮若收缩到 1 个根，closure 会在主发射翻成 false ⇒ 静默的覆盖损失。
        for (std::size_t round = 0; round <= ir_target.proto_dabi_eas.size(); ++round) {
            // ★ T0（`--proto-dabi-probe`）：不动点轮数只作诊断读数（默认同样计数，但不打印）。
            ++stats->proto_dabi_probe_rounds;
            GenIrTarget probe_target = ir_target;
            probe_target.proto_dabi_eas = candidates;
            // ★ 复审 m（closure 同源）：用**用户请求的** closure，⛔ 不要用 `candidates.size()>1` ——
            //   否则"请求 2 根、1 根被剔"会让主发射按单根模式重判（多块根被判 unsupported）。
            //   闭包模式本身允许闭包只有 1 个根；探针与主发射从此看同一个 closure。
            probe_target.proto_dabi_closure = ir_target.proto_dabi_closure;
            probe_target.proto_dabi_skip_unsupported = false;
            std::set<std::uint32_t> survivors;
            std::vector<std::string> round_skips;
            for (const GenComponent& comp : components) {
                if (!candidates.count(comp.root)) continue;
                GenEmitStats probe_stats{};
                std::vector<GenUnsupported> probe_unsupported;
                // 探针的文本会被丢弃 ⇒ **不发 support**（省一整份 `@lookup_entry` 等 support 定义），
                //   也避免"support 自身 fail()"被误记成本根的原因。
                FnEmit probe(comp, entry_set, gpr_entries, dropped_blocks, block_flags, structure,
                             entry_owner, &probe_stats, &probe_unsupported, probe_target,
                             want_gpr ? &gpr_live : nullptr, nullptr, nullptr,
                             want_join ? &join_flow : nullptr, nullptr,
                             /*old_body=*/false, std::string(), /*emit_support=*/false,
                             /*probe_mode=*/true);
                probe.run();
                if (probe.failed()) {
                    round_skips.push_back("0x" + hexEa(comp.root) + " " + probe.failWhy());
                } else {
                    survivors.insert(comp.root);
                }
            }
            for (const std::string& s : round_skips) stats->proto_dabi_skipped.push_back(s);
            if (survivors.size() == candidates.size()) break;
            candidates = std::move(survivors);
            if (candidates.empty()) break;
        }
        // ★ M2（复审）：点名**没匹配到任何 component root** 的 EA（打错一位不该静默 specialized=0）。
        {
            std::set<std::uint32_t> roots;
            for (const GenComponent& c : components) roots.insert(c.root);
            for (const std::uint32_t ea : ir_target.proto_dabi_eas) {
                if (roots.count(ea) == 0)
                    stats->proto_dabi_skipped.push_back("0x" + hexEa(ea) + " not a component in this module");
            }
        }
        eff_proto.proto_dabi_eas = candidates;
        eff_proto.proto_dabi_ea = candidates.empty() ? 0u : *candidates.begin();
        eff_proto.proto_dabi_closure = ir_target.proto_dabi_closure;
    }
    // ★ T0（`--proto-dabi-probe`）：**只分类、不发射**。上面对每个被请求的 component root 做了与
    //   `--proto-dabi-skip-unsupported` **同一份**探针（probe_mode / skip 原因文本 / 不动点），
    //   结果已经在 `stats->proto_dabi_skipped`（每根一条原因）里；此处直接返回，⛔ 不发 SCC / body /
    //   support / prologue。调用方（`lift-gen`）从 stats 打诊断报告并在落盘前退出。
    //   false ⇒ 本行不参与任何路径，产物逐字节不变。
    if (ir_target.proto_dabi_probe_only) {
        stats->proto_dabi_probe_eligible = eff_proto.proto_dabi_eas.size();
        // ★ C1a（只诊断）：把幸存集合留下，供 audit 的 selection-dependent 口径复算
        //   （candidates / distinct target）。⛔ 不改变分类、不写任何产物。
        stats->proto_dabi_probe_survivors = eff_proto.proto_dabi_eas;
        return true;
    }
    // ★ S2：发射前按当前 IR 重算 D-root 转移图的 SCC ⇒ 环闸口站点集合（写进 `eff_proto` 的拷贝）。
    if (eff_proto.proto_dabi_closure && !eff_proto.proto_dabi_eas.empty()) {
        eff_proto.proto_tail_cycle_sites = computeProtoTailCycleSites(
            components, eff_proto, structure, gpr_entries, dropped_blocks, entry_owner, stats);
        stats->proto_tail_mode = true;
    }
    const GenIrTarget& proto_target = eff_proto;
    // ★ split>1 全闭包（REQ-01M9SCS8AKZ550C33N1R0FNG90）：把 `--proto-dabi-skip-unsupported`
    //   剔除后的**实际 specialized 幸存者集合**显式交回调用方（`emitModuleSplit` 用它做
    //   header / @lookup_entry / LPT 分桶）。⛔ 不要再用原始请求集 `ir_target.proto_dabi_eas`。
    if (eff_selected != nullptr) *eff_selected = proto_target.proto_dabi_eas;
    // ★ C2-3：D closure 的 div/idiv mid-block halt 会观察完整 EFLAGS ⇒ 给 D 发射一份**专用** flags
    //   活性表（把含 div/idiv 的 D 块视为"读全部 6 位"）。旧 U 体继续用原表（产物不变）；
    //   分类探针也仍用原表（它只验形状，不发最终 IR）。
    std::set<std::uint32_t> dabi_full_flag_observe_blocks;
    if (proto_target.proto_dabi_closure && !proto_target.proto_dabi_eas.empty()) {
        for (const GenComponent& c : components) {
            if (proto_target.proto_dabi_eas.count(c.root) == 0) continue;
            for (const auto& bkv : c.blocks) {
                for (const Insn& in : bkv.second.insns) {
                    if (in.op == Op::Div || in.op == Op::Idiv ||
                        guestAtomicKindOf(in, nullptr) || in.op == Op::Sse) {
                        dabi_full_flag_observe_blocks.insert(bkv.first);
                        break;
                    }
                }
            }
        }
    }
    std::map<std::uint32_t, BlockFlags> dabi_block_flags;
    if (!dabi_full_flag_observe_blocks.empty()) {
        GenEmitStats dabi_flags_stats{};
        std::string dabi_flags_err;
        if (!computeFlagsLiveness(components, entry_set, &dabi_block_flags, &dabi_flags_stats,
                                  &dabi_flags_err, &dabi_full_flag_observe_blocks)) {
            std::fprintf(stderr, "emulator-lift-gen: D flags liveness computation failed: %s\n",
                         dabi_flags_err.c_str());
            return false;
        }
    }
    for (const GenComponent& comp : components) {
        GprLiveStats gpr_comp;
        GprSsaStats ssa_comp;
        GprJoinStats join_comp;
        const bool selected = proto_target.proto_dabi_eas.count(comp.root) != 0;
        const bool closure_comp = proto_target.proto_dabi_closure && selected;
        std::string oldone;
        if (closure_comp) {
            // ★ P2b-2 + U→D gate：closure 里**每个** D 分量都发旧 ABI body（`lift_old_<EA>`）。
            //   多 entry：non-root entry 走它（wrapper 只对 root entry 走 v1，原有语义不动）。
            //   单 entry：U 分量 in-frame 的 U→D root 调用要靠它执行 callee 的 U 体
            //   （`FnEmit::uCallCallee` 把 call/tail call 改道到这里）。
            FnEmit old_emit(comp, entry_set, gpr_entries, dropped_blocks, block_flags, structure,
                            entry_owner, stats, unsupported, proto_target,
                            want_gpr ? &gpr_live : nullptr,
                            ir_target.gpr_live_stats ? &gpr_comp : nullptr,
                            ir_target.gpr_ssa_stats ? &ssa_comp : nullptr,
                            want_join ? &join_flow : nullptr, want_join ? &join_comp : nullptr,
                            /*old_body=*/true, "lift_old_" + hexEa(comp.root), false);
            oldone = old_emit.run();
            if (old_emit.failed()) {
                std::fprintf(stderr, "emulator-lift-gen: hard error in old body: %s (component root 0x%08X)\n",
                             old_emit.failWhy().c_str(), comp.root);
                return false;
            }
        }
        // ★ split>1 全闭包：support 不嵌进 chunk（由 `emitModuleSplit` 单独发到 part0）；split=1 保持
        //   旧路径（support 嵌在第一个 selected 分量的 chunk 里，逐字节不变）。
        const bool emit_support_here =
            externalize_support ? false : (selected ? !proto_support_emitted : true);
        const std::map<std::uint32_t, BlockFlags>& d_flags =
            (closure_comp && !dabi_block_flags.empty()) ? dabi_block_flags : block_flags;
        FnEmit emit(comp, entry_set, gpr_entries, dropped_blocks, d_flags, structure,
                    entry_owner, stats, unsupported, proto_target, want_gpr ? &gpr_live : nullptr,
                    ir_target.gpr_live_stats ? &gpr_comp : nullptr,
                    ir_target.gpr_ssa_stats ? &ssa_comp : nullptr,
                    want_join ? &join_flow : nullptr, want_join ? &join_comp : nullptr,
                    /*old_body=*/false, std::string(), emit_support_here);
        std::string one = emit.run();
        if (selected) proto_support_emitted = true;
        if (!oldone.empty()) {
            one = oldone + "\n" + one;
            proto_support_emitted = true;  // 旧 body 不依赖 support；v1 body 的 support 已发
        }
        if (emit.failed()) {
            // ★ S3-a：生成期硬错（"读了/要物化一个 Poison 位"= flags 活性自相矛盾）。
            //   ⛔ 不降级成警告：产物一旦带着错的 flags 状态出去，就是**静默**错。
            std::fprintf(stderr, "emulator-lift-gen: hard error during flags emission: %s (component root 0x%08X)\n",
                         emit.failWhy().c_str(), comp.root);
            return false;
        }
        // ★ 2026-12-04（A 部分）：`lift_one` 已拆除 ⇒ **后置条件**必须恒成立。这不是"读数"：
        //   只要还有写者（将来有人把某条指令退回单指令宿主原语），生成器就 exit 1。
        if (stats->lift_one_sites != 0) {
            std::fprintf(stderr,
                         "emulator-lift-gen: hard error: 单指令宿主原语站点 %llu != 0（必须为 0；"
                         "该原语已拆除，⛔ 不许重新加写者；component root 0x%08X）\n",
                         static_cast<unsigned long long>(stats->lift_one_sites), comp.root);
            return false;
        }
        if (ir_target.gpr_live_stats) {
            emit.collectGprLiveStats(&gpr_comp);
            if (gpr_comp.skippable() != 0) {
                std::fprintf(stderr,
                             "lift-gen: [GPR 活性] root=%08X blocks=%llu filter-edges=%llu "
                             "skippable=%llu (br=%llu jcc=%llu fall=%llu) · entry-blocked=%llu · "
                             "boundary-blocked=%llu\n",
                             comp.root, static_cast<unsigned long long>(gpr_comp.blocks),
                             static_cast<unsigned long long>(gpr_comp.filter_edges),
                             static_cast<unsigned long long>(gpr_comp.skippable()),
                             static_cast<unsigned long long>(gpr_comp.skippable_br),
                             static_cast<unsigned long long>(gpr_comp.skippable_jcc),
                             static_cast<unsigned long long>(gpr_comp.skippable_fall),
                             static_cast<unsigned long long>(gpr_comp.entry_blocked),
                             static_cast<unsigned long long>(gpr_comp.boundary_blocked));
            }
            gpr_total.add(gpr_comp);
        }
        if (ir_target.gpr_ssa_stats) {
            // 每分量一行（只打有活动的分量）；全量汇总在循环之后（Gate 0 读那一行）。
            if (ssa_comp.any()) {
                std::fprintf(stderr,
                             "gpr-ssa: [component %08X] free-edges=%llu (br=%llu jcc=%llu fall=%llu) · "
                             "seed-blocks=%llu · crossed-slots=%llu · would-skip-loads=%llu · denied=%llu\n",
                             comp.root, static_cast<unsigned long long>(ssa_comp.free_edges),
                             static_cast<unsigned long long>(ssa_comp.free_br),
                             static_cast<unsigned long long>(ssa_comp.free_jcc),
                             static_cast<unsigned long long>(ssa_comp.free_fall),
                             static_cast<unsigned long long>(ssa_comp.seed_blocks),
                             static_cast<unsigned long long>(ssa_comp.crossed_slots),
                             static_cast<unsigned long long>(ssa_comp.would_skip_loads),
                             static_cast<unsigned long long>(ssa_comp.denied()));
            }
            ssa_total.add(ssa_comp);
        }
        if (want_join) {
            // ★ 只有显式 `--gpr-ssa-join-stats` 才打；`--gpr-ssa-join` 本身是**发射档**，
            //   默认构建（CMake 传 `--gpr-ssa-join`）必须保持 stdout/stderr 安静。
            //   每分量一行（只打有活动的分量）；Gate 0 读循环之后的全量汇总。
            if (ir_target.gpr_ssa_join_stats && join_comp.any()) {
                std::fprintf(stderr,
                             "gpr-ssa-join: [component %08X] exit-gpr-stores=%llu · would-skip-total=%llu "
                             "· over-s1=%llu · single=%llu join=%llu · denied: boundary=%llu esc=%llu "
                             "reload=%llu no-s7=%llu\n",
                             comp.root, static_cast<unsigned long long>(join_comp.exit_gpr_stores),
                             static_cast<unsigned long long>(join_comp.would_skip_total),
                             static_cast<unsigned long long>(join_comp.would_skip_over_s1),
                             static_cast<unsigned long long>(join_comp.would_skip_single),
                             static_cast<unsigned long long>(join_comp.would_skip_join),
                             static_cast<unsigned long long>(join_comp.deny_boundary),
                             static_cast<unsigned long long>(join_comp.deny_esc),
                             static_cast<unsigned long long>(join_comp.deny_reload),
                             static_cast<unsigned long long>(join_comp.deny_no_s7));
            }
            join_total.add(join_comp);
        }
        one += "\n";
        chunks->push_back(std::move(one));
    }
    // ★ S2 后置条件（能红；⛔ 不接受"资格判定说可转、但发射分支悄悄落 HANDOFF"）：
    //   ① 环闸口集合的**每一个**站点都必须真的落进 `skipped_cycle`（漏挡 = 环变成宿主递归）；
    //   ② `transferred_droot + skipped_cycle == candidates_droot`（站点账必须闭合）。
    if (proto_target.proto_dabi_closure) {
        if (stats->proto_tail_skipped_cycle_sites != stats->proto_tail_cycle_gate_sites) {
            std::fprintf(stderr,
                         "emulator-lift-gen: hard error: proto tail cycle gate mismatch: "
                         "skipped_cycle=%llu gate_sites=%llu (site accounting must close)\n",
                         static_cast<unsigned long long>(stats->proto_tail_skipped_cycle_sites),
                         static_cast<unsigned long long>(stats->proto_tail_cycle_gate_sites));
            return false;
        }
        if (stats->proto_tail_droot_sites + stats->proto_tail_skipped_cycle_sites !=
            stats->proto_tail_candidates_droot) {
            std::fprintf(stderr,
                         "emulator-lift-gen: hard error: proto tail D-root accounting mismatch: "
                         "transferred=%llu skipped_cycle=%llu candidates=%llu\n",
                         static_cast<unsigned long long>(stats->proto_tail_droot_sites),
                         static_cast<unsigned long long>(stats->proto_tail_skipped_cycle_sites),
                         static_cast<unsigned long long>(stats->proto_tail_candidates_droot));
            return false;
        }
        // ★ S3：非 root 站点（无环闸口）必须全部转走；漏一个 = 静默多一次派发。
        if (stats->proto_tail_uref_sites != stats->proto_tail_candidates_uref) {
            std::fprintf(stderr,
                         "emulator-lift-gen: hard error: proto tail U-ref accounting mismatch: "
                         "transferred=%llu candidates=%llu\n",
                         static_cast<unsigned long long>(stats->proto_tail_uref_sites),
                         static_cast<unsigned long long>(stats->proto_tail_candidates_uref));
            return false;
        }
    }
    if (want_join && ir_target.gpr_ssa_join_stats) {
        // ★ Gate 0 读这三行（`--gpr-ssa-join-stats`；影子档，⛔ 不进 `.ll`）。
        //   ⛔ 不要在 `--gpr-ssa-join`（实际发射档）下无条件打：那是每次构建的噪声。
        std::fprintf(stderr,
                     "gpr-ssa-join: exit-gpr-stores=%llu · would-skip-total=%llu · "
                     "would-skip-over-s1=%llu · single-pred=%llu join=%llu\n",
                     static_cast<unsigned long long>(join_total.exit_gpr_stores),
                     static_cast<unsigned long long>(join_total.would_skip_total),
                     static_cast<unsigned long long>(join_total.would_skip_over_s1),
                     static_cast<unsigned long long>(join_total.would_skip_single),
                     static_cast<unsigned long long>(join_total.would_skip_join));
        std::fprintf(stderr,
                     "gpr-ssa-join: denied(over-s1): boundary=%llu esc=%llu (exit=%llu prop=%llu) "
                     "reload=%llu (avail=%llu order=%llu) no-s7=%llu · already-s1=%llu · "
                     "s1-mask-mismatch=%llu\n",
                     static_cast<unsigned long long>(join_total.deny_boundary),
                     static_cast<unsigned long long>(join_total.deny_esc),
                     static_cast<unsigned long long>(join_total.deny_esc_exit),
                     static_cast<unsigned long long>(join_total.deny_esc_prop),
                     static_cast<unsigned long long>(join_total.deny_reload),
                     static_cast<unsigned long long>(join_total.deny_reload_avail),
                     static_cast<unsigned long long>(join_total.deny_reload_order),
                     static_cast<unsigned long long>(join_total.deny_no_s7),
                     static_cast<unsigned long long>(join_total.already_s1),
                     static_cast<unsigned long long>(join_total.s1_mask_mismatch));
        std::fprintf(stderr,
                     "gpr-ssa-join: slots-total=[%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu] "
                     "slots-over-s1=[%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu]\n",
                     static_cast<unsigned long long>(join_total.slot_total[0]),
                     static_cast<unsigned long long>(join_total.slot_total[1]),
                     static_cast<unsigned long long>(join_total.slot_total[2]),
                     static_cast<unsigned long long>(join_total.slot_total[3]),
                     static_cast<unsigned long long>(join_total.slot_total[4]),
                     static_cast<unsigned long long>(join_total.slot_total[5]),
                     static_cast<unsigned long long>(join_total.slot_total[6]),
                     static_cast<unsigned long long>(join_total.slot_total[7]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[0]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[1]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[2]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[3]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[4]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[5]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[6]),
                     static_cast<unsigned long long>(join_total.slot_over_s1[7]));
        if (ir_target.gpr_ssa_join) {
            // ★ Phase 2 的实际读数（`--gpr-ssa-join`）：`deleted` = 抑制的 `%st` store 槽数；
            //   `single` = 其中目标是单前驱的槽（Phase 1 的桶）；`phi-blocks / phi-slots` = join 处
            //   实际发出的 `phi i32`（逐块 / 逐槽）；`deny-join` / `deny-carry` = `free` 失败归因。
            //   phi OFF（`--no-gpr-ssa-phi`）⇒ `phi-*` 恒 0、其余三桶与 Phase 1 逐位相同。
            std::fprintf(stderr,
                         "gpr-ssa-join: [B phase1] deleted=%llu (single=%llu) · phi-blocks=%llu · "
                         "phi-slots=%llu · deny-join=%llu · deny-carry=%llu\n",
                         static_cast<unsigned long long>(join_total.would_skip_total),
                         static_cast<unsigned long long>(join_total.would_skip_single),
                         static_cast<unsigned long long>(join_total.phi_blocks),
                         static_cast<unsigned long long>(join_total.phi_slots),
                         static_cast<unsigned long long>(join_total.deny_join),
                         static_cast<unsigned long long>(join_total.deny_carry));
        }
    }
    if (ir_target.gpr_live_stats) {
        const double pct = gpr_total.st_stores == 0
                               ? 0.0
                               : 100.0 * static_cast<double>(gpr_total.skippable()) /
                                     static_cast<double>(gpr_total.st_stores);
        std::fprintf(stderr,
                     "gpr-live: blocks=%llu edges=%llu skippable=%llu (%.2f%% of %llu %%st stores) · "
                     "entry-blocked=%llu · ret/boundary-blocked=%llu · by-edge br=%llu jcc=%llu "
                     "fall=%llu · actual-skipped=%llu\n",
                     static_cast<unsigned long long>(gpr_total.blocks),
                     static_cast<unsigned long long>(gpr_total.filter_edges),
                     static_cast<unsigned long long>(gpr_total.skippable()), pct,
                     static_cast<unsigned long long>(gpr_total.st_stores),
                     static_cast<unsigned long long>(gpr_total.entry_blocked),
                     static_cast<unsigned long long>(gpr_total.boundary_blocked),
                     static_cast<unsigned long long>(gpr_total.skippable_br),
                     static_cast<unsigned long long>(gpr_total.skippable_jcc),
                     static_cast<unsigned long long>(gpr_total.skippable_fall),
                     static_cast<unsigned long long>(gpr_total.skipped));
    }
    if (ir_target.gpr_ssa_stats) {
        // ★ Gate 0 读这三行（契约 §5 第 1 条的形状）。A OFF 时 `would-skip-*` 是影子；
        //   A ON 时同一批计数器就是**实际**删除量（`actual == stats`）。
        std::fprintf(stderr,
                     "gpr-ssa: free-edges=%llu (br=%llu jcc=%llu fall=%llu) · seed-blocks=%llu · "
                     "crossed-slots=%llu · would-skip-loads=%llu · st-stores=%llu\n",
                     static_cast<unsigned long long>(ssa_total.free_edges),
                     static_cast<unsigned long long>(ssa_total.free_br),
                     static_cast<unsigned long long>(ssa_total.free_jcc),
                     static_cast<unsigned long long>(ssa_total.free_fall),
                     static_cast<unsigned long long>(ssa_total.seed_blocks),
                     static_cast<unsigned long long>(ssa_total.crossed_slots),
                     static_cast<unsigned long long>(ssa_total.would_skip_loads),
                     static_cast<unsigned long long>(ssa_total.st_store_lines));
        std::fprintf(stderr,
                     "gpr-ssa: denied: multi-pred=%llu order=%llu entry=%llu hook=%llu intrinsic=%llu "
                     "dropped=%llu shim=%llu stopped=%llu unreachable=%llu dynamic-blocks=%llu no-s7=%llu\n",
                     static_cast<unsigned long long>(ssa_total.deny_multi_pred),
                     static_cast<unsigned long long>(ssa_total.deny_order),
                     static_cast<unsigned long long>(ssa_total.deny_entry),
                     static_cast<unsigned long long>(ssa_total.deny_hook),
                     static_cast<unsigned long long>(ssa_total.deny_intrinsic),
                     static_cast<unsigned long long>(ssa_total.deny_dropped),
                     static_cast<unsigned long long>(ssa_total.deny_shim),
                     static_cast<unsigned long long>(ssa_total.deny_stopped),
                     static_cast<unsigned long long>(ssa_total.deny_unreachable),
                     static_cast<unsigned long long>(ssa_total.deny_dynamic),
                     static_cast<unsigned long long>(ssa_total.deny_no_s7));
        // ★ B 级证据（父级裁决 ②：store 侧归 B 级 join/phi；这行是"为什么 A 拿不到 store"）。
        std::fprintf(stderr,
                     "gpr-ssa: b-level: flush-free-blocks=%llu would-skip-stores=%llu · "
                     "blocks-with-succ=%llu blocks-succ1=%llu flush-denied: "
                     "multi-pred=%llu order=%llu entry=%llu hook=%llu nonlocal=%llu other=%llu\n",
                     static_cast<unsigned long long>(ssa_total.b_flush_free_blocks),
                     static_cast<unsigned long long>(ssa_total.b_store_would_skip),
                     static_cast<unsigned long long>(ssa_total.blocks_with_succ),
                     static_cast<unsigned long long>(ssa_total.blocks_succ1),
                     static_cast<unsigned long long>(ssa_total.flush_deny_multi_pred),
                     static_cast<unsigned long long>(ssa_total.flush_deny_order),
                     static_cast<unsigned long long>(ssa_total.flush_deny_entry),
                     static_cast<unsigned long long>(ssa_total.flush_deny_hook),
                     static_cast<unsigned long long>(ssa_total.flush_deny_nonlocal),
                     static_cast<unsigned long long>(ssa_total.flush_deny_other));
        std::fprintf(stderr, "gpr-ssa: seed-lost: barrier=%llu internal-invalidate=%llu\n",
                     static_cast<unsigned long long>(ssa_total.seed_lost_barrier),
                     static_cast<unsigned long long>(ssa_total.seed_lost_internal));
    }
    return true;
}

// 模块头 + `declare` 清单（**全局读数**；拆分时每份重复这一段 ⇒ 每份都是独立可编译模块）。
// ★ `stats` 是**全部** body 发射之后的累计值 ⇒ 头部读数与单份模块完全一致（同输入同字节）。
std::string emitPrologue(const GenClosureStats& closure, const GenEmitStats* stats,
                         const GenIrTarget& ir_target) {
    std::string text;
    text += "; emulator-lift · Shape A / T1c —— 由 `emulator-lift-gen` 生成，⛔ 不手改、不 commit。\n";
    text += "; 契约：%cpu = X86*（入口第一个参数）；%st = getelementptr i8, ptr %cpu, i64 0（= cpu.r[0] 的别名；r[0..7] + eflags@+32）；\n";
    text += ";       %mem = guest EA 0 的宿主基址；%ea = resume EA；返回值 = 下一个 guest EA。\n";
    text += "; 不 inline 的指令 = 生成期硬失败（发射器不再有单指令宿主原语）；\n";
    // ★ 2026-12-09（P2a）：tick 的**发射形状**与头注释必须一致。
    //   `tick_inline_sites == 0`（默认档 / guard ON 的 call 路径）⇒ **逐字节不变**的旧句。
    if (stats->tick_inline_sites != 0) {
        text += "; 指令计数 = 块边界 / 宿主调用前的内联 load/add/store `%cpu.insns`（D2 / D2b：只记条数，不推进虚拟时间）。\n";
    } else {
        text += "; 指令计数 = 块边界 / 宿主调用前的 @lift_tick（D2 / D2b：只记条数，不推进虚拟时间）。\n";
    }
    // ★ 一次性读数（⛔ 不是周期输出）：只在真发过 tick 站点时打一行，`--quiet` 静音。
    //   ⛔ 判据 / 产物字节都不动。
    if ((stats->tick_inline_sites != 0 || stats->tick_call_sites != 0) && !ir_target.quiet) {
        std::fprintf(stderr,
                     "lift-gen: [D2 tick] 内联 load/add/store=%llu · @lift_tick call=%llu\n",
                     static_cast<unsigned long long>(stats->tick_inline_sites),
                     static_cast<unsigned long long>(stats->tick_call_sites));
    }
    // ★ 构建期库内建（`aot/intrinsics.txt`）：只写站点数，不写 EA 清单（清单是入库件的真源）。
    //   ⛔ 站点为 0 时**一行都不加**：不带内建表的生成路径（golden / x87 / ops / s7）不加这条。
    if (stats->intrinsic_memcpy_sites != 0) {
        text += "; 构建期库内建：单元根直接 llvm.memmove = " +
                std::to_string(stats->intrinsic_memcpy_sites) + "\n";
    }
    // ★ S7（D53）：**覆盖率读数**（按 `.ll` 里实际发射的站点数；⛔ 不是估值）。
    //   判据 = 单元根"可一对一结构翻译"（`aot/lift_struct.*` 的 fixpoint），
    //   没转换的站点**保持今天的语义**（`ret i32` 回 trampoline）⇒ 部分完成是安全的。
    text += "; S7 结构翻译（D53）：ret 站点 宿主ret=" + std::to_string(stats->s7_ret_host);
    text += " 回派发器=" + std::to_string(stats->s7_ret_dispatch);
    text += "；call 站点 宿主call=" + std::to_string(stats->s7_call_host);
    text += " lift_dyn=" + std::to_string(stats->s7_call_lift_dyn);
    text += " shim派发=" + std::to_string(stats->s7_call_shim);
    text += " 其余派发=" + std::to_string(stats->s7_call_dispatch);
    text += "；跨函数 jmp 尾巴调用=" + std::to_string(stats->s7_jmp_tail);
    text += " lift_dyn=" + std::to_string(stats->s7_jmp_lift_dyn);
    text += " 派发=" + std::to_string(stats->s7_jmp_dispatch);
    text += "；跨函数 jcc 尾巴调用=" + std::to_string(stats->s7_jcc_tail);
    text += "（D2：按**臂**计）";
    text += "；tail call 站点合计=" + std::to_string(stats->s7_tail_calls) + "\n";
    // ★ P0：跳表 devirt 的一次性读数（站点数为 0 ⇒ 一行都不加 ⇒ 既有夹具逐字节不变）。
    if (stats->jmptab_devirt_sites != 0 || stats->jmptab_devirt_fallback != 0) {
        text += "; P0 跳表 devirt：函数内 switch 站点=" + std::to_string(stats->jmptab_devirt_sites) +
                " case=" + std::to_string(stats->jmptab_devirt_cases) +
                " 整站回退 lift_dyn=" + std::to_string(stats->jmptab_devirt_fallback) + "\n";
    }
    if (!ir_target.quiet) std::fprintf(stderr,
                 "lift-gen: [S7 结构翻译] ret 站点 宿主ret=%llu 回派发器=%llu · call 站点 宿主call=%llu "
                 "lift_dyn=%llu shim派发=%llu 其余派发=%llu · 跨函数 jmp 尾巴调用=%llu lift_dyn=%llu "
                 "派发=%llu · 跨函数 jcc 尾巴调用（臂）=%llu · tail call 合计=%llu\n",
                 static_cast<unsigned long long>(stats->s7_ret_host),
                 static_cast<unsigned long long>(stats->s7_ret_dispatch),
                 static_cast<unsigned long long>(stats->s7_call_host),
                 static_cast<unsigned long long>(stats->s7_call_lift_dyn),
                 static_cast<unsigned long long>(stats->s7_call_shim),
                 static_cast<unsigned long long>(stats->s7_call_dispatch),
                 static_cast<unsigned long long>(stats->s7_jmp_tail),
                 static_cast<unsigned long long>(stats->s7_jmp_lift_dyn),
                 static_cast<unsigned long long>(stats->s7_jmp_dispatch),
                 static_cast<unsigned long long>(stats->s7_jcc_tail),
                 static_cast<unsigned long long>(stats->s7_tail_calls));
    // ★ `--resume-tail`（CMake `LIFT_AOT_RESUME_TAIL`，缺省 OFF）的**一次性读数**：站点数 + 每个
    //   被跳过的分项。只在 ON 档出现（`resume_tail_mode` = `GenStructure::resume_tail`）⇒ OFF 档
    //   的 `.ll` 头部与今天**逐字节相同**。⛔ 判据在发射点，这里只写读数。
    if (stats->resume_tail_mode) {
        text += "; resume-tail sites=" + std::to_string(stats->resume_tail_sites) +
                " skipped_owner=" + std::to_string(stats->resume_tail_skipped_owner) +
                " skipped_caller=" + std::to_string(stats->resume_tail_skipped_caller) +
                " skipped_hook=" + std::to_string(stats->resume_tail_skipped_hook) +
                " skipped_dropped=" + std::to_string(stats->resume_tail_skipped_dropped) +
                " skipped_intrinsic=" + std::to_string(stats->resume_tail_skipped_intrinsic) +
                " skipped_shim=" + std::to_string(stats->resume_tail_skipped_shim) +
                " skipped_noowner=" + std::to_string(stats->resume_tail_skipped_noowner) + "\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr,
                     "lift-gen: [resume-tail] sites=%llu skipped_owner=%llu skipped_caller=%llu "
                     "skipped_hook=%llu skipped_dropped=%llu skipped_intrinsic=%llu skipped_shim=%llu "
                     "skipped_noowner=%llu\n",
                     static_cast<unsigned long long>(stats->resume_tail_sites),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_owner),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_caller),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_hook),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_dropped),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_intrinsic),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_shim),
                     static_cast<unsigned long long>(stats->resume_tail_skipped_noowner));
    }
    // ★ `--edge-tail`（CMake `LIFT_AOT_EDGE_TAIL`，缺省 OFF）的**一次性读数**：站点数 + 每个
    //   被跳过的分项。只在 ON 档出现（`edge_tail_mode` = `GenStructure::edge_tail`）⇒ OFF 档
    //   的 `.ll` 头部与今天**逐字节相同**。⛔ 判据在发射点，这里只写读数。
    if (stats->edge_tail_mode) {
        text += "; edge-tail sites=" + std::to_string(stats->edge_tail_sites) +
                " skipped_owner=" + std::to_string(stats->edge_tail_skipped_owner) +
                " skipped_caller=" + std::to_string(stats->edge_tail_skipped_caller) +
                " skipped_hook=" + std::to_string(stats->edge_tail_skipped_hook) +
                " skipped_dropped=" + std::to_string(stats->edge_tail_skipped_dropped) +
                " skipped_intrinsic=" + std::to_string(stats->edge_tail_skipped_intrinsic) +
                " skipped_shim=" + std::to_string(stats->edge_tail_skipped_shim) +
                " skipped_noowner=" + std::to_string(stats->edge_tail_skipped_noowner) + "\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr,
                     "lift-gen: [edge-tail] sites=%llu skipped_owner=%llu skipped_caller=%llu "
                     "skipped_hook=%llu skipped_dropped=%llu skipped_intrinsic=%llu skipped_shim=%llu "
                     "skipped_noowner=%llu\n",
                     static_cast<unsigned long long>(stats->edge_tail_sites),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_owner),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_caller),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_hook),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_dropped),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_intrinsic),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_shim),
                     static_cast<unsigned long long>(stats->edge_tail_skipped_noowner));
    }
    // ★ `--host-call-nonstruct`（CMake `LIFT_AOT_HOST_CALL_NONSTRUCT`，缺省 OFF）的一次性读数：
    //   **因为本开关**才发成宿主 `call` 的静态目标站点数（caller 非结构化、但 shim/钩子/owner/
    //   callee 结构条件全部通过）。只在 ON 档出现（`host_call_nonstruct_mode`）⇒ OFF 档的 `.ll`
    //   头部与今天**逐字节相同**。⛔ 判据在发射点，这里只写读数。
    if (stats->host_call_nonstruct_mode) {
        text += "; host-call-nonstruct sites=" + std::to_string(stats->host_call_nonstruct_sites) + "\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr, "lift-gen: [host-call-nonstruct] sites=%llu\n",
                     static_cast<unsigned long long>(stats->host_call_nonstruct_sites));
    }
    // ★ 插件私有 opcode `0x3F2` 的一次性安装点（`--closure-gate` 的 `plugin_init_eas`；产品闭包 = 1）。
    //   只在**非零**时加这一行 ⇒ 所有小根集夹具 / `--no-s7` 的产物**逐字节不变**。
    if (stats->plugin_init_sites != 0) {
        text += "; 插件私有 opcode 0x3F2 的一次性安装点：`call @lift_plugin_opcode_init` = " +
                std::to_string(stats->plugin_init_sites) +
                "（IR 生成期注入在 `0x4BB412` 块入口 = `sub_417800` 重填之后）\n";
    }
    // ★ B2′（2026-11-29）：`call [IAT 槽]` → `@lift_shim_import` 的站点数（按 `.ll` 里**实际发射**的
    //   站点计；⛔ 不是估值）。★ 只在**非零**时加这一行 ⇒ `--no-s7` / `--no-shim-import` / 无导入
    //   站点的夹具产物**逐字节不变**（与 `intrinsic_memcpy_sites` 同一手法）。
    if (stats->s7_call_import != 0) {
        text += "; B2′ 导入直呼（`call [IAT 槽]` → `@lift_shim_import`）：站点=" +
                std::to_string(stats->s7_call_import) + "（不再读槽 / 不进 `lift_dyn`）\n";
        if (!ir_target.quiet) std::fprintf(stderr,
                     "lift-gen: [B2′ 导入直呼] `call [IAT 槽]` → `@lift_shim_import` 站点=%llu\n",
                     static_cast<unsigned long long>(stats->s7_call_import));
    }
    // ★ A（2026-11-30）：寄存器来源导入直呼（`mov r32,[槽]` + `call r` → `@lift_shim_reg`）的站点数。
    //   只在**非零**时加这一行 ⇒ `--no-shim-import` / `--no-s7` / 无站点的夹具产物**逐字节不变**。
    if (stats->s7_call_import_reg != 0) {
        text += "; A 导入直呼（`mov r32,[IAT 槽]` + `call r` → `@lift_shim_reg`）：站点=" +
                std::to_string(stats->s7_call_import_reg) + "（闸门命中直呼 / 否则回退 `lift_dyn`）\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr,
                     "lift-gen: [A 导入直呼] `mov r32,[IAT 槽]` + `call r` → `@lift_shim_reg` 站点=%llu\n",
                     static_cast<unsigned long long>(stats->s7_call_import_reg));
    }
    // ★ direct-clock（2026-11-30）：A 站点表里 `ClockMs` 子集 → `@lift_clock_ms_direct` 的站点数。
    //   只在**非零**时加这一行 ⇒ `--no-clock-direct` / 无站点的夹具 / `--no-shim-import` /
    //   `--no-s7` 的生成物**逐字节不变**。
    if (stats->s7_call_clock_direct != 0) {
        text += "; direct-clock（`ClockMs` 的 `call r` → `@lift_clock_ms_direct`）：站点=" +
                std::to_string(stats->s7_call_clock_direct) +
                "（命中执行快叶子并原地续接 / 否则返回 stub 走 trampoline）\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr,
                     "lift-gen: [Clock direct] `ClockMs` 的 `call r` → `@lift_clock_ms_direct` 站点=%llu\n",
                     static_cast<unsigned long long>(stats->s7_call_clock_direct));
    }
    // ★ Peek direct（2026-11-30）：`PeekDirect` 的**绝对槽**站点 → `@lift_peek_direct` 的站点数。
    //   只在**非零**时加这一行 ⇒ `--no-shim-direct` / 无站点的夹具 / `--no-shim-import` /
    //   `--no-s7` 的生成物**逐字节不变**。
    if (stats->s7_call_peek_direct != 0) {
        text += "; shim-direct（`PeekDirect` 的绝对槽 → `@lift_peek_direct`）：站点=" +
                std::to_string(stats->s7_call_peek_direct) +
                "（命中执行快叶子并原地续接 / 否则返回 stub 走 trampoline）\n";
        if (!ir_target.quiet) std::fprintf(
                     stderr,
                     "lift-gen: [Peek direct] `PeekDirect` 的绝对槽 → `@lift_peek_direct` 站点=%llu\n",
                     static_cast<unsigned long long>(stats->s7_call_peek_direct));
    }
    // ★ D14：静态调用闭包的读数写进产物头部 —— 拿到一份 `.ll` 就能看出它收了多少软根、
    //   丢了多少（⛔ 不让"生成了什么"只存在于 stderr 里）。数字全部由输入确定 ⇒ 同输入同字节。
    text += "; 静态调用闭包（D14；--no-close-calls 关）= ";
    text += closure.close_calls ? "on" : "off";
    text += "：soft-roots=" + std::to_string(closure.soft_roots);
    text += "；丢弃 越界=" + std::to_string(closure.soft_outside);
    text += " 解不出=" + std::to_string(closure.soft_undecodable);
    text += " 重叠=" + std::to_string(closure.soft_overlap);
    text += "；shim 目标跳过=" + std::to_string(closure.shim_targets) + "\n";
    // ★ D15：第二类软根（写内存 mov 的 imm32）的读数**独立一行**，三档丢弃同样各一个数
    //   （⛔ 不与 D14 那行合并：两类软根的账要能分别读）。
    text += "; 代码指针立即数（D15；--no-close-stores 关）= ";
    text += closure.close_stores ? "on" : "off";
    text += "：soft-roots=" + std::to_string(closure.store_soft_roots);
    text += "；丢弃 越界=" + std::to_string(closure.store_outside);
    text += " 解不出=" + std::to_string(closure.store_undecodable);
    text += " 重叠=" + std::to_string(closure.store_overlap);
    text += "；shim 目标跳过=" + std::to_string(closure.store_shim_targets);
    text += "；写内存 mov 的 imm32 站点=" + std::to_string(closure.store_imm_sites);
    text += "（imm 落在可执行节内=" + std::to_string(closure.store_imm_in_exec) + "）\n";
    // ★ D17：第三类软根（非可执行节里静态初始化的代码指针 = `.data` 指针表）的读数**独立一行**，
    //   三档丢弃同样各一个数（⛔ 不与 D14/D15 那两行合并：三类的账要能分别读）。
    text += "; 静态代码指针（D17；--no-close-data 关）= ";
    text += closure.close_data ? "on" : "off";
    text += "：soft-roots=" + std::to_string(closure.data_soft_roots);
    text += "；丢弃 越界=" + std::to_string(closure.data_outside);
    text += " 解不出=" + std::to_string(closure.data_undecodable);
    text += " 重叠=" + std::to_string(closure.data_overlap);
    text += "（其中收之前就挡下=" + std::to_string(closure.data_overlap_pre) + "）";
    text += "；shim 目标跳过=" + std::to_string(closure.data_shim_targets);
    text += "；非可执行节的 4 字节对齐 dword 站点=" + std::to_string(closure.data_ptr_sites);
    text += "（值落在可执行节内=" + std::to_string(closure.data_ptr_in_exec);
    text += "，不同候选=" + std::to_string(closure.data_ptr_distinct);
    text += "，已在入口集/已判过=" + std::to_string(closure.data_ptr_skipped) + "）\n";
    // ★ G3：分区收敛的护栏读数（⛔ 不是软根）：入口 EA 里**没有块**、因而不可能成为 unit 根的那些
    //   （落在别人块的字节区间内 / 解不出）⇒ 退出入口集，指向它们的边发 `ret i32`。
    //   这一行是为了"⛔ 不静默"：不写它的话，覆盖面缩小这件事在产物里看不见。
    text += "; 入口集收敛护栏（G3）：没有块的入口 EA=" + std::to_string(closure.unbuildable_entries);
    text += "（⇒ 退出入口集、指向它的边发 ret i32）\n";
    // ★ D21（第四类）：可执行节里的跳表 dword = 已建块首 EA、但不在入口集 ⇒ **只加 entries**
    //   （switch case + 派发表行），⛔ 0 新块 / 0 新指令。这一行让"加了几条"在产物里看得见。
    text += "; 跳表入口（D21）：added=" + std::to_string(closure.jump_table_added);
    text += "（只加 entries；⛔ 0 新块 / 0 新指令）";
    text += "；可执行节 4 字节对齐 dword 站点=" + std::to_string(closure.jump_table_sites);
    text += "（值=已建块首=" + std::to_string(closure.jump_table_hits);
    text += "，不同目标=" + std::to_string(closure.jump_table_distinct) + "）";
    text += "；已在入口集=" + std::to_string(closure.jump_table_skipped);
    text += "；孤儿提升=" + std::to_string(closure.jump_table_unclaimed) + "\n";
    // ★ D26（第五类）：可执行节里"值指向**尚未解码**的代码"的 dword ⇒ **新增软根 = 新增块**
    //   （与上一条 D21 相反：D21 只加 entry、0 新块）。候选面五档相加 = `不同候选`。
    text += "; 可执行节跳表目标（D26；--no-close-jmptab 关）= ";
    text += closure.close_jmptab ? "on" : "off";
    text += "：soft-roots=" + std::to_string(closure.jumptab_soft_roots);
    text += "（新增 unit 根 = **会新增块**；最终仍在入口集=" + std::to_string(closure.jumptab_live_roots) + "）";
    text += "；丢弃 越界=" + std::to_string(closure.jumptab_outside);
    text += " 解不出=" + std::to_string(closure.jumptab_undecodable);
    text += " 重叠=" + std::to_string(closure.jumptab_overlap);
    text += "；shim 目标跳过=" + std::to_string(closure.jumptab_shim_targets);
    text += "；不动点轮数=" + std::to_string(closure.jumptab_rounds);
    text += "；候选面：站点=" + std::to_string(closure.jumptab_sites);
    text += "（值在可执行节内=" + std::to_string(closure.jumptab_in_exec);
    text += "，不同候选=" + std::to_string(closure.jumptab_distinct);
    text += "，已在入口集=" + std::to_string(closure.jumptab_in_entries);
    text += "，已是块首=" + std::to_string(closure.jumptab_block_starts);
    text += "，可解码=" + std::to_string(closure.jumptab_decodable);
    text += "，解不出=" + std::to_string(closure.jumptab_undecodable_pre);
    text += "，被重叠挡下=" + std::to_string(closure.jumptab_overlap_pre);
    text += "，shim 桩=" + std::to_string(closure.jumptab_shim) + "）\n";
    // ★ S3-a / S3-b：flags 的表示与融合读数（**全部确定性计数**，⛔ 不是运行期埋点）。
    //   口径：`物化调用` = `materialize(mask != 0)` 的次数；`真的发 IR` = 其中有 lazy 位的
    //   （`mask == 0` 或"六位全 FromBase"⇒ 零 IR，那正是"没有活位"的等价说法）。
    //   `deliver 按位` = 逐位生产者真的算出来的次数；`kill` = 死位（S3-a/b 应恒 0）。
    text += "; EFLAGS 表示（S3-a：六位 i1 槽 + base 字；唯一出口 materialize）：物化调用=";
    text += std::to_string(stats->flags_materialize_calls);
    text += "（真的发 IR=" + std::to_string(stats->flags_materialize_stores) + "）";
    text += "；deliver 按位 cf=" + std::to_string(stats->flags_deliver[0]);
    text += " pf=" + std::to_string(stats->flags_deliver[1]);
    text += " af=" + std::to_string(stats->flags_deliver[2]);
    text += " zf=" + std::to_string(stats->flags_deliver[3]);
    text += " sf=" + std::to_string(stats->flags_deliver[4]);
    text += " of=" + std::to_string(stats->flags_deliver[5]);
    text += "；kill（死位）=" + std::to_string(stats->flags_kill) + "\n";
    // ★ 融合（S3-b：只做 cmp/test；`o/no` 与 `p/np` 退化）。融合读者 = 本步的**收益指标**。
    text += "; 条件融合（S3-b：只做 cmp/test）：融合读者=" + std::to_string(stats->flags_fused);
    text += "（jcc=" + std::to_string(stats->flags_fused_jcc);
    text += " setcc=" + std::to_string(stats->flags_fused_setcc);
    text += " cmovcc=" + std::to_string(stats->flags_fused_cmovcc) + "）";
    text += "；回退：P/NP=" + std::to_string(stats->flags_fallback_pf);
    text += " 多生产者=" + std::to_string(stats->flags_fallback_multi);
    text += " 非cmp/test=" + std::to_string(stats->flags_fallback_other_op);
    text += " 跨块=" + std::to_string(stats->flags_fallback_cross_block);
    text += " 无直读式=" + std::to_string(stats->flags_fallback_not_direct) + "\n";
    // ★ S3-c：块图上的 flags 活性读数（plan §1.8 的"看门处"）。全部确定性计数，⛔ 不是运行期埋点。
    //   判据：`零 flags 块` 应 ≈ 50%（e3flags 3,322/6,549）；`物化站点数` 应从"每条写者一次"降到
    //   "每块尾一次（且只物化活位）"。⚠ c2-lite **之前** `lift_one` 一律 R=W=ALL，含它的块
    //   need_in=ALL ⇒ 实测物化率高于 e3flags 的 0.081；c2-lite 之后差额只剩第 3 类（ALL）的站点。
    text += "; EFLAGS 活性（S3-c：块图上按 need_in/need_out 物化；escape = ALL；原子闸是块中途停机）：块=";
    text += std::to_string(stats->flags_blocks);
    text += "；零 flags 块（need_out=∅ 且无活写）=" + std::to_string(stats->flags_zero_blocks);
    text += "；need_in=ALL 的块=" + std::to_string(stats->flags_need_in_all);
    text += "；need_out=ALL 的块=" + std::to_string(stats->flags_need_out_all);
    text += "；escape=ALL 的块=" + std::to_string(stats->flags_escape_blocks);
    text += "（ret=" + std::to_string(stats->flags_escape_ret);
    text += " 间接jmp/call=" + std::to_string(stats->flags_escape_indirect);
    text += " 无块/shim/合成/dropped=" + std::to_string(stats->flags_escape_no_block) + "）";
    text += "；静态边落空=" + std::to_string(stats->flags_edge_no_block) + "\n";
    text += ";   块尾物化位数按位：cf=" + std::to_string(stats->flags_tail_bits[0]);
    text += " pf=" + std::to_string(stats->flags_tail_bits[1]);
    text += " af=" + std::to_string(stats->flags_tail_bits[2]);
    text += " zf=" + std::to_string(stats->flags_tail_bits[3]);
    text += " sf=" + std::to_string(stats->flags_tail_bits[4]);
    text += " of=" + std::to_string(stats->flags_tail_bits[5]);
    text += "（合计=";
    {
        std::uint64_t total = 0;
        for (int b = 0; b < 6; ++b) total += stats->flags_tail_bits[b];
        text += std::to_string(total);
    }
    text += "）；单指令宿主原语站点（必须为 0）=" + std::to_string(stats->lift_one_sites);
    text += "；C2 原子闸站点=" + std::to_string(stats->atomic_gate_sites);
    text += "；融合漏判（应恒 0）=" + std::to_string(stats->flags_fuse_missed) + "\n";
    // 同一条读数也打到 stderr（要求：⛔ 不静默；`.ll` 头部之外也要能看见）。
    if (!ir_target.quiet) std::fprintf(stderr,
                 "lift-gen: [EFLAGS 活性 S3-c] 块=%llu 零 flags 块=%llu need_in=ALL=%llu "
                 "need_out=ALL=%llu escape=%llu（ret=%llu 间接=%llu 无块=%llu）静态边落空=%llu · "
                 "物化站点=%llu（真的发 IR=%llu）· 块尾位数 cf/pf/af/zf/sf/of=%llu/%llu/%llu/%llu/%llu/%llu · "
                 "屏障站点=%llu（必须 0）· 原子闸站点=%llu · 融合读者=%llu\n",
                 static_cast<unsigned long long>(stats->flags_blocks),
                 static_cast<unsigned long long>(stats->flags_zero_blocks),
                 static_cast<unsigned long long>(stats->flags_need_in_all),
                 static_cast<unsigned long long>(stats->flags_need_out_all),
                 static_cast<unsigned long long>(stats->flags_escape_blocks),
                 static_cast<unsigned long long>(stats->flags_escape_ret),
                 static_cast<unsigned long long>(stats->flags_escape_indirect),
                 static_cast<unsigned long long>(stats->flags_escape_no_block),
                 static_cast<unsigned long long>(stats->flags_edge_no_block),
                 static_cast<unsigned long long>(stats->flags_materialize_calls),
                 static_cast<unsigned long long>(stats->flags_materialize_stores),
                 static_cast<unsigned long long>(stats->flags_tail_bits[0]),
                 static_cast<unsigned long long>(stats->flags_tail_bits[1]),
                 static_cast<unsigned long long>(stats->flags_tail_bits[2]),
                 static_cast<unsigned long long>(stats->flags_tail_bits[3]),
                 static_cast<unsigned long long>(stats->flags_tail_bits[4]),
                 static_cast<unsigned long long>(stats->flags_tail_bits[5]),
                 static_cast<unsigned long long>(stats->lift_one_sites),
                 static_cast<unsigned long long>(stats->atomic_gate_sites),
                 static_cast<unsigned long long>(stats->flags_fused));
    text += "\n";
    // ★ 本单：**函数属性组**（`#0`）—— 注释头之后、`declare` 之前，**恰好一行**。
    //   · 值**原样**拼进去（不转义）：`--ir-target-*` 从 configure 期的 clang 探针来，
    //     与运行库 TU 的函数属性串**逐字相同**（mac 期望读数见 `.tmp/codegen/attrs-min.txt`）。
    //   · ⛔ 只在 `ir_target` 两个值都非空时发：任一为空 ⇒ 产物与今天**逐字节相同**
    //     （既有 C++ 测试 / `--check` / golden 夹具都直接调这些 API，不能因为"顺手对齐"变字节）。
    //   · 为什么这行是 LTO 内联的**唯一**开关（不是 codegen 开关）：LLVM 的
    //     `areInlineCompatible()` 比函数属性，一侧缺 ⇒ callee 的 feature 不是 caller 的子集 ⇒
    //     `lift_tick` / `lift_note_write` 一条都内联不进 AOT（`.tmp/lto/report.md` §5.2/§5.3）。
    if (!ir_target.empty()) {
        text += "attributes #0 = { \"target-cpu\"=\"" + ir_target.cpu + "\" \"target-features\"=\"" +
                ir_target.features + "\" }\n";
    }
    // ★ E2 / S1：给两个**逐指令**宿主原语加内存属性 —— 这是"clang 愿不愿把 `%st` 保活"的许可实验。
    //   `argmemonly`：`lift_tick` 只碰 `cpu->insns`、`lift_note_write` 只碰 `cpu->eip`（`LIFT_WATCH`
    //   的写观察；SMC 记账半边已于 2026-12-10 随块缓存删除）⇒ 两者**只访问指针参数
    //   所指的内存**，属性成立（⚠ 证明来自它们的实现，⛔ 不是"看起来像"）。
    //   `willreturn`：两者都不循环（只有空指针 ⇒ `_Exit`，那是调用方编程错误路径）。
    //   `nounwind`：两者都不抛（`lift_tick` 只在错误路径 `fprintf` + `_Exit`）。
    //   ⛔ **`lift_one` 不加 `argmemonly`**：它经由 `cpu->mem` 读写 guest 内存 —— 那是"参数里**存的**
    //      指针"指向的内存（两层），不是"参数所指的内存"；而 `noalias`（plan §2.1.1 的第 4 条）
    //      一上，LLVM 就能证明 guest 内存与 `%st`/`%cpu` 不相交 ⇒ 带 `argmemonly` 的 `lift_one`
    //      会被当成"不碰 guest 内存"⇒ **静默重排/删 store**。今天没加 `noalias` 才看不出问题
    //      （见 §S1 的探针：`argmemonly` 单独上时 clang 连一条 `%st` 的 load 都消不掉）。
    //   `willreturn` 对 `lift_one` 也不成立（`execInsn` 会 `_Exit` / 报停机）。
    // ★ P2a 单函数 D-ABI 原型（`lift-gen --proto-dabi <EA>`；CLI 缺省 0 ⇒ **一行都不加**，
    //   既有夹具 / `--check` / golden 产物逐字节不变）。
    //   ★ 类型 / declare / 头行都放在**命中 component 的 chunk 里**（`emitProtoSupport`），
    //     ⛔ 不放 prologue：split 的 `prologue` 是每份共用的 ⇒ 放那里会让**未切中的 7 份也变**。
    if (stats->used_note_write)
        text += "declare void @lift_note_write(ptr, i32, i32) argmemonly nounwind willreturn\n";
    // ★ 2026-11-22：`rep movs*` / `rep stos*` 的整段快路径（闸门 = `runtime/rep_bulk.h`）。
    //   返回 `i1`：`true` = 闸门放行、整段已搬完（生成代码跳过逐元素 IR）；`false` = 拒绝 ⇒ 落回循环。
    //   ⚠ 声明**无属性**（⛔ `argmemonly` / `readnone` / `nounwind`）：它经由 `cpu->mem` 读写 guest 内存
    //   （"参数里**存的**指针"那一层），与 `lift_one` / `lift_x87_sem` 同一条理由；它还会推进
    //   ECX/ESI/EDI 并把 `rep_bulk_hits/declines` 记进 `cpu`。给属性 = 允许 LLVM 重排/删掉访存。
    if (stats->used_rep_bulk) text += "declare i1 @lift_rep_bulk(ptr, i32, i32, i32)\n";
    // ★ 构建期库内建（v1：`_memcpy`）：单元根入口直接发 `llvm.memmove`（⛔ 无 gate/do 两个宿主入口）。
    //   这里只按需补 `llvm.memmove` 的 `declare`（`argmemonly` 语义由 LLVM 内建定义给出）。
    if (stats->used_intrinsic_memcpy) {
        text += "declare void @llvm.memmove.p0.p0.i32(ptr, ptr, i32, i1 immarg)\n";
    }
    if (stats->used_tick) text += "declare void @lift_tick(ptr, i32) argmemonly nounwind willreturn\n";
    // ★ 2026-11-15（本轮：`lift_one` 调用点 → 0）：停机原语。**不加属性**（它写 `%cpu` 的
    //   `running` / `stop_why`，而且它是"停机面"本身；`readnone`/`argmemonly` 都是假前提）。
    if (stats->used_lift_stop) text += "declare void @lift_stop(ptr, i32, i32)\n";
    // ★ MMX/SSE 的饱和加减（`llvm.sadd.sat` / `uadd.sat` / `ssub.sat` / `usub.sat`）：
    //   语义与解释器 `pkClamp`（`exec_fpu.cpp:502-504`）的三个分支逐位相同；有 Packed 站点就全声明。
    if (stats->packed_sites != 0) {
        text += "declare <16 x i8> @llvm.sadd.sat.v16i8(<16 x i8>, <16 x i8>)\n";
        text += "declare <8 x i16> @llvm.sadd.sat.v8i16(<8 x i16>, <8 x i16>)\n";
        text += "declare <16 x i8> @llvm.uadd.sat.v16i8(<16 x i8>, <16 x i8>)\n";
        text += "declare <8 x i16> @llvm.uadd.sat.v8i16(<8 x i16>, <8 x i16>)\n";
        text += "declare <16 x i8> @llvm.ssub.sat.v16i8(<16 x i8>, <16 x i8>)\n";
        text += "declare <8 x i16> @llvm.ssub.sat.v8i16(<8 x i16>, <8 x i16>)\n";
        text += "declare <16 x i8> @llvm.usub.sat.v16i8(<16 x i8>, <16 x i8>)\n";
        text += "declare <8 x i16> @llvm.usub.sat.v8i16(<8 x i16>, <8 x i16>)\n";
    }
    // ★ S7（D53）：`lift_dyn(cpu, ea)` = 查派发表 + 尾调用进目标（实现见 `runtime/lift_abi.cpp`）。
    //   ⚠ 声明**无属性**（⛔ `argmemonly` / `noalias` / `readnone`）：它经由 `cpu->mem` 读写
    //   guest 内存（"参数里**存的**指针"那一层），与 `lift_one` 同一条理由 —— 一上属性就是
    //   静默数据损坏的许可。
    if (stats->used_lift_dyn) text += "declare i32 @lift_dyn(ptr, i32)\n";
    // ★ B2′（2026-11-29）：`lift_shim_import(import_index, slot_ea, cpu)` —— AOT 在 `call [IAT 槽]`
    //   站点**直呼**的那条宿主调用（实现见 `runtime/lift_abi.cpp`；判定顺序见 `lift_abi.h`）。
    //   ⚠ 声明**无属性**（⛔ `argmemonly` / `readnone` / `nounwind`）：它经由 `cpu->mem` 读写 guest
    //   内存（"参数里**存的**指针"那一层），并且会改 `cpu` 的 EAX/ESP/EIP 与计数器 ⇒ 与
    //   `lift_dyn` / `lift_one` 同一条理由，一上属性就是静默数据损坏的许可。
    if (stats->used_lift_shim_import)
        text += "declare i32 @lift_shim_import(i32, i32, ptr)\n";
    // ★ A（2026-11-30）：`lift_shim_reg(import_index, slot_ea, regv, cpu)` —— 寄存器来源的
    //   导入直呼（`mov r32,[槽]` + `call r`；实现见 `runtime/lift_abi.cpp`）。同样**无属性**：
    //   它经由 `cpu->mem` 读槽，失败时会转 `lift_dyn`（读内存 + 改 cpu 状态）。
    if (stats->used_lift_shim_reg)
        text += "declare i32 @lift_shim_reg(i32, i32, i32, ptr)\n";
    // ★ direct-clock（2026-11-30）：`lift_clock_ms_direct(import_index, slot_ea, regv, cpu)` ——
    //   A 站点表里 `ClockMs` 子集的直呼（实现见 `runtime/lift_abi.cpp`）。同样**无属性**：
    //   它经由 `cpu->mem` 读槽、写 `cpu` 的 EAX/ESP/EIP，失败时转 `lift_dyn`。
    if (stats->used_lift_clock_ms_direct)
        text += "declare i32 @lift_clock_ms_direct(i32, i32, i32, ptr)\n";
    // ★ Peek direct（2026-11-30）：`lift_peek_direct(import_index, slot_ea, cpu)` —— 绝对槽
    //   站点里 `PeekDirect` 子集的直呼（实现见 `runtime/lift_abi.cpp`）。同样**无属性**：
    //   它经由 `cpu->mem` 读槽、写 `cpu` 的 EAX/ESP/EIP，并可能执行 shim 体。
    if (stats->used_lift_peek_direct)
        text += "declare i32 @lift_peek_direct(i32, i32, ptr)\n";
    // ★ 脚本派发点的宿主钩子（`aot_hook_ea.h` 的 3 个 EA）：无属性（读写 `cpu->mem` 那一层）。
    if (stats->used_instr_hook) text += "declare void @lift_instr_hook(ptr)\n";
    // ★ 插件私有 opcode `0x3F2` 的一次性安装（`core/plugin_opcode_ea.h` 的 `kPluginOpcodeInitEa`）：
    //   实现 = `plugin/plugin_script_opcode.cpp` 的 `extern "C" lift_plugin_opcode_init`。同样**无属性**：
    //   它经 `cpu->mem` 读写 guest（handler 表项那一格）。每份 split 各一条（每份独立可编译）。
    if (stats->used_plugin_init) text += "declare void @lift_plugin_opcode_init(ptr)\n";
    // ★ 宿主语义钩子（skip-logo / recovery）的 IR 注入点（`GenStructure::host_hook_eas`）：
    //   实现 = `aot/host_hook.cpp` 的 `extern "C" lift_host_hook`。同样**无属性**：
    //   它经 `cpu->mem` 读写 guest 内存、并按 recovery 写 EAX ⇒ 一上属性就是静默数据损坏的许可。
    if (stats->used_host_hook) text += "declare void @lift_host_hook(i32, ptr)\n";
    // ★ 检查点 2（D49）：x87 的宿主 helper 与它用到的 LLVM 内建。
    //   `@lift_x87_sem(ptr %cpu, i32 <Op>)` 的实现 = 解释器的 `execFpu`（`exec_fpu.cpp`，同一份语义）
    //   ⇒ 语义只有一处；这里只声明。⚠ **不加任何属性**：它读写 `%cpu` 指向的状态（两层指针），
    //   与 `lift_one` 同一条理由（`argmemonly` / `readnone` 会变成可被合法利用的假前提）。
    if (stats->x87_helper_sites != 0) text += "declare void @lift_x87_sem(ptr, i32)\n";
    if (stats->x87_inline_sites != 0) {
        // 取整 / 开方 / 取绝对值：**只声明用得到的**会给发射器加一堆记账 ⇒ 有 x87 内联站点就全声明
        // （未使用的 `declare` 是合法的，且 clang 不会为它生成任何代码）。
        text += "declare double @llvm.rint.f64(double)\n";
        text += "declare double @llvm.floor.f64(double)\n";
        text += "declare double @llvm.ceil.f64(double)\n";
        text += "declare double @llvm.trunc.f64(double)\n";
        text += "declare double @llvm.sqrt.f64(double)\n";
        text += "declare double @llvm.fabs.f64(double)\n";
    }
    text += "declare void @llvm.trap()\n";
    if (stats->used_ldexp) text += "declare double @llvm.ldexp.f64(double, i32)\n";
    if (stats->used_ctlz64) text += "declare i64 @llvm.ctlz.i64(i64, i1)\n";
    if (stats->used_ctpop) text += "declare i32 @llvm.ctpop.i32(i32)\n";
    if (stats->used_cttz) text += "declare i32 @llvm.cttz.i32(i32, i1)\n";
    if (stats->used_ctlz) text += "declare i32 @llvm.ctlz.i32(i32, i1)\n";
    text += "\n";
    return text;
}

}  // namespace

// ★ P3.5：`--proto-dabi-skip-unsupported` 的**一次性**覆盖汇总（⛔ 周期性输出；一次 run 一行 + 每跳过根一行）。
//   只在开了 skip 时打；`--quiet` 不影响它（它是"被跳过的覆盖面"的唯一消息面）。
//   ⛔ 不是判据：判据在 `GenEmitStats.proto_dabi_specialized / _skipped`（生成期确定性计数）。
static void reportProtoDabiCoverage(const GenIrTarget& ir_target, const GenEmitStats& stats) {
    if (!ir_target.proto_dabi_skip_unsupported) return;
    const std::size_t requested = ir_target.proto_dabi_eas.size();
    std::fprintf(stderr, "proto-dabi: specialized=%llu skipped=%zu of %zu\n",
                 static_cast<unsigned long long>(stats.proto_dabi_specialized),
                 stats.proto_dabi_skipped.size(), requested);
    // ★ 不变量：`specialized + skipped == |eas|`（每根要么切了、要么记了一条原因）。
    //   ⛔ 这不是判据（判据是生成器 exit code / 产物），但它让"ctor 悄悄拒掉一个幸存者"这类回归当场显形。
    if (stats.proto_dabi_specialized + stats.proto_dabi_skipped.size() != requested) {
        std::fprintf(stderr,
                     "proto-dabi: WARNING: specialized+skipped=%llu != requested=%zu "
                     "(one root was neither cut nor reported)\n",
                     static_cast<unsigned long long>(stats.proto_dabi_specialized +
                                                     stats.proto_dabi_skipped.size()),
                     requested);
    }
    for (const std::string& s : stats.proto_dabi_skipped) {
        std::fprintf(stderr, "proto-dabi:   skip %s\n", s.c_str());
    }
}

// ★ 2026-12-14（S1）：D 体 HANDOFF 来源的**生成期站点计数**（一次性；只在真的切了 D 体时出现）。
//   与运行期 `proto-dabi-handoff:`（`ProtoDabiStats`，只在 LIFT_PROTO_DABI_STATS 打开时）同名不同面：
//   这一行是静态站点数（生成期确定性），那一行是动态执行次数。⛔ 周期性输出。
static void reportProtoDabiHandoffSites(const GenEmitStats& stats) {
    if (!stats.proto_dabi_mode) return;
    std::uint64_t total = 0;
    for (int i = 0; i < kHandoffKindCount; ++i) total += stats.proto_dabi_handoff_sites[i];
    std::fprintf(stderr,
                 "proto-dabi-handoff-sites: hook=%llu dyn=%llu resume-d2d=%llu resume-shell=%llu "
                 "resume-du=%llu cycle-keep=%llu other=%llu total=%llu\n",
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::Hook)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::Dyn)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::ResumeD2d)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::ResumeShell)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::ResumeDu)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::CycleKeep)]),
                 static_cast<unsigned long long>(stats.proto_dabi_handoff_sites[static_cast<int>(HandoffKind::Other)]),
                 static_cast<unsigned long long>(total));
}

// ★ 2026-12-14（S2）：D 体静态跨分量转移的生成期站点读数（一次性；只在真的跑了 D 闭包时出现）。
//   口径：candidates = 资格判定为可转；transferred = 实际发成真转移；skipped-cycle = 环闸口保留
//   HANDOFF；cycle-sccs/nodes/gate-sites = 当前 IR 的 D-root 转移图的 SCC 结果。
static void reportProtoDabiTailSites(const GenEmitStats& stats) {
    if (!stats.proto_tail_mode) return;
    std::fprintf(stderr,
                 "proto-dabi-tail: candidates-droot=%llu (jcc=%llu inline=%llu) "
                 "transferred-droot=%llu (jcc=%llu inline=%llu) "
                 "skipped-cycle=%llu (jcc=%llu inline=%llu) "
                 "candidates-uref=%llu (jcc=%llu inline=%llu) "
                 "transferred-uref=%llu (jcc=%llu inline=%llu) "
                 "cycle-sccs=%llu cycle-nodes=%llu cycle-gate-sites=%llu\n",
                 static_cast<unsigned long long>(stats.proto_tail_candidates_droot),
                 static_cast<unsigned long long>(stats.proto_tail_candidates_droot_jcc),
                 static_cast<unsigned long long>(stats.proto_tail_candidates_droot_inline),
                 static_cast<unsigned long long>(stats.proto_tail_droot_sites),
                 static_cast<unsigned long long>(stats.proto_tail_droot_jcc),
                 static_cast<unsigned long long>(stats.proto_tail_droot_inline),
                 static_cast<unsigned long long>(stats.proto_tail_skipped_cycle_sites),
                 static_cast<unsigned long long>(stats.proto_tail_skipped_cycle_jcc),
                 static_cast<unsigned long long>(stats.proto_tail_skipped_cycle_inline),
                 static_cast<unsigned long long>(stats.proto_tail_candidates_uref),
                 static_cast<unsigned long long>(stats.proto_tail_candidates_uref_jcc),
                 static_cast<unsigned long long>(stats.proto_tail_candidates_uref_inline),
                 static_cast<unsigned long long>(stats.proto_tail_uref_sites),
                 static_cast<unsigned long long>(stats.proto_tail_uref_jcc),
                 static_cast<unsigned long long>(stats.proto_tail_uref_inline),
                 static_cast<unsigned long long>(stats.proto_tail_cycle_sccs),
                 static_cast<unsigned long long>(stats.proto_tail_cycle_nodes),
                 static_cast<unsigned long long>(stats.proto_tail_cycle_gate_sites));
}

bool emitModule(const std::vector<GenComponent>& components,
                const std::set<std::uint32_t>& entry_set,
                const std::set<std::uint32_t>& dropped_blocks, const GenClosureStats& closure,
                const GenStructure& structure, std::string* out, GenEmitStats* stats,
                std::vector<GenUnsupported>* unsupported, const GenIrTarget& ir_target) {
    if (out == nullptr || stats == nullptr || unsupported == nullptr) return false;
    std::vector<std::string> chunks;
    if (!emitBodies(components, entry_set, dropped_blocks, structure, stats, unsupported, &chunks,
                    ir_target))
        return false;
    // ★ T0（`--proto-dabi-probe`）：只分类、不发射（`emitBodies` 已在分类后返回）；`lift-gen`
    //   会从 stats 打报告并在落盘前退出。这里给空文本，保证任何调用方都拿不到“半份产物”。
    if (ir_target.proto_dabi_probe_only) {
        out->clear();
        return true;
    }
    // ★ P2a：请求了 `--proto-dabi` 却没有任何 component 命中 ⇒ **响亮失败**（⛔ 不静默 no-op）。
    //   ★ P3.5：`--proto-dabi-skip-unsupported` 时**不**在这里失败 —— 跳过是有意的，由下面
    //     的一次性覆盖汇总（`specialized=0 skipped=N` + 每根原因）承担消息面。
    if (ir_target.proto_dabi_ea != 0 && !stats->proto_dabi_mode && !ir_target.proto_dabi_skip_unsupported) {
        std::fprintf(stderr,
                     "emulator-lift-gen: --proto-dabi %08X matched no component root (nothing was cut)\n",
                     ir_target.proto_dabi_ea);
        return false;
    }
    reportProtoDabiCoverage(ir_target, *stats);
    reportProtoDabiHandoffSites(*stats);
    reportProtoDabiTailSites(*stats);
    std::string text = emitPrologue(closure, stats, ir_target);
    for (const std::string& c : chunks) text += c;
    *out = std::move(text);
    return true;
}

// split>1 全闭包（REQ-01M9SCS8AKZ550C33N1R0FNG90）：剥掉 IR 的 `;` 行注释后再扫符号引用。
// 生成的 IR 没有字符串字面量里的 `;`，注释内容不是引用（避免注释里提到的符号被误发 declare）。
static std::string stripIrLineComments(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool in_comment = false;
    for (const char c : text) {
        if (c == '\n') {
            in_comment = false;
            out += c;
            continue;
        }
        if (in_comment) continue;
        if (c == ';') {
            in_comment = true;
            continue;
        }
        out += c;
    }
    return out;
}

bool emitModuleSplit(const std::vector<GenComponent>& components,
                     const std::set<std::uint32_t>& entry_set,
                     const std::set<std::uint32_t>& dropped_blocks, const GenClosureStats& closure,
                     const GenStructure& structure, std::size_t split, GenEmitStats* stats,
                     std::vector<GenUnsupported>* unsupported, std::vector<std::string>* parts,
                     std::vector<std::vector<std::uint32_t>>* part_roots,
                     const GenIrTarget& ir_target) {
    if (stats == nullptr || unsupported == nullptr || parts == nullptr || part_roots == nullptr)
        return false;
    if (split == 0) split = 1;
    if (components.empty()) {
        parts->assign(split, std::string());
        part_roots->assign(split, std::vector<std::uint32_t>());
        return true;
    }
    if (split > components.size()) split = components.size();
    // ★ 全局分析一次（entry_owner / block_flags / body 全部在这里；⛔ 不按份重算）。
    // ★ split>1 全闭包：把 skip 剔除后的实际 selected 集合带出来（⛔ 不用原始请求集）；
    //   split>1 时 support 不嵌进 chunk（由本函数单独发到 part0）。
    std::vector<std::string> chunks;
    std::set<std::uint32_t> eff_selected;
    if (!emitBodies(components, entry_set, dropped_blocks, structure, stats, unsupported, &chunks,
                    ir_target, /*externalize_support=*/split > 1, &eff_selected))
        return false;
    // ★ T0（`--proto-dabi-probe`）：只分类、不发射（`emitBodies` 已在分类后返回）；给空分片
    //   保证调用方拿不到任何产物文本。
    if (ir_target.proto_dabi_probe_only) {
        parts->assign(split, std::string());
        part_roots->assign(split, std::vector<std::uint32_t>());
        return true;
    }
    // ★ P2a：请求了 `--proto-dabi` 却没有任何 component 命中 ⇒ **响亮失败**（⛔ 不静默 no-op）。
    //   ★ P3.5：同 `emitModule` —— skip 模式下由覆盖汇总负责消息面。
    if (ir_target.proto_dabi_ea != 0 && !stats->proto_dabi_mode && !ir_target.proto_dabi_skip_unsupported) {
        std::fprintf(stderr,
                     "emulator-lift-gen: --proto-dabi %08X matched no component root (nothing was cut)\n",
                     ir_target.proto_dabi_ea);
        return false;
    }
    reportProtoDabiCoverage(ir_target, *stats);
    reportProtoDabiHandoffSites(*stats);
    reportProtoDabiTailSites(*stats);
    // ★ split>1 全闭包（REQ-01M9SCS8AKZ550C33N1R0FNG90）：新形状只在
    //   `split > 1 && 实际 selected 非空` 生效；否则（OFF / split=1 / 实际 selected=0）走原分桶
    //   与原文拼装（OFF 的 8 份产物逐字节不变）。
    const bool split_support = split > 1 && !eff_selected.empty();
    std::string support_text;
    std::uint32_t support_anchor_root = 0;
    if (split_support) {
        support_anchor_root = *eff_selected.begin();
        const GenComponent* anchor_comp = nullptr;
        for (const GenComponent& c : components) {
            if (c.root == support_anchor_root) {
                anchor_comp = &c;
                break;
            }
        }
        if (anchor_comp == nullptr) {
            std::fprintf(stderr,
                         "emulator-lift-gen: split: proto-dabi selected root 0x%08X is not a component\n",
                         support_anchor_root);
            return false;
        }
        GenIrTarget eff_target = ir_target;
        eff_target.proto_dabi_eas = eff_selected;
        eff_target.proto_dabi_ea = support_anchor_root;
        eff_target.proto_dabi_closure = ir_target.proto_dabi_closure;
        // FnEmit 构造函数需要这些引用；support 发射不使用 owner/flags/gpr/join（只产 support 文本）。
        std::map<std::uint32_t, BlockFlags> dummy_flags;
        std::map<std::uint32_t, std::uint32_t> dummy_owner;
        GenEmitStats support_stats{};
        std::vector<GenUnsupported> support_unsupported;
        FnEmit support(*anchor_comp, entry_set, entry_set, dropped_blocks, dummy_flags, structure,
                       dummy_owner, &support_stats, &support_unsupported, eff_target,
                       nullptr, nullptr, nullptr, nullptr, nullptr,
                       /*old_body=*/true, std::string(), /*emit_support=*/true,
                       /*probe_mode=*/false, /*split_external_support=*/true);
        support_text = support.runSupportOnly();
        if (support.failed()) {
            std::fprintf(stderr, "emulator-lift-gen: split: support emission failed: %s\n",
                         support.failWhy().c_str());
            return false;
        }
    }
    // ★ 分桶（确定性纯函数）：
    //   · OFF / split=1 / 实际 selected=0：保持原规则 —— 分量根 EA 升序、贪心填到 `Σbody/split`
    //     （实际 selected 用 eff 集合，⛔ 不再用原始请求集把 skip root 钉进 part0）。
    //   · split>1 且实际 selected 非空：support 所在的第一块固定 part0（含 support 字节计入
    //     part0 初始负载），其余分量按 (chunk 大小降序, root EA 升序) 做确定性 LPT
    //     （每次放入当前负载最小的桶，负载相同取最小桶号）。split <= components 时无空桶。
    std::vector<std::size_t> order(components.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return components[a].root < components[b].root;
    });
    std::vector<std::vector<std::size_t>> buckets(split);
    if (split_support) {
        std::size_t anchor_idx = components.size();
        for (std::size_t i = 0; i < components.size(); ++i) {
            if (components[i].root == support_anchor_root) {
                anchor_idx = i;
                break;
            }
        }
        if (anchor_idx == components.size()) {
            std::fprintf(stderr,
                         "emulator-lift-gen: split: proto-dabi support anchor 0x%08X is not a component\n",
                         support_anchor_root);
            return false;
        }
        std::vector<std::uint64_t> loads(split, 0);
        buckets[0].push_back(anchor_idx);
        loads[0] = static_cast<std::uint64_t>(chunks[anchor_idx].size()) +
                   static_cast<std::uint64_t>(support_text.size());
        std::vector<std::size_t> items;
        items.reserve(order.size());
        for (const std::size_t idx : order) {
            if (idx != anchor_idx) items.push_back(idx);
        }
        std::stable_sort(items.begin(), items.end(), [&](std::size_t a, std::size_t b) {
            if (chunks[a].size() != chunks[b].size()) return chunks[a].size() > chunks[b].size();
            return components[a].root < components[b].root;
        });
        for (const std::size_t idx : items) {
            std::size_t best = 0;
            for (std::size_t b = 1; b < split; ++b) {
                if (loads[b] < loads[best]) best = b;
            }
            buckets[best].push_back(idx);
            loads[best] += static_cast<std::uint64_t>(chunks[idx].size());
        }
    } else {
        std::uint64_t total = 0;
        for (const std::string& c : chunks) total += static_cast<std::uint64_t>(c.size());
        const std::uint64_t target = (total + split - 1) / split;
        std::vector<bool> placed(order.size(), false);
        for (const std::size_t idx : order) {
            if (eff_selected.count(components[idx].root) == 0) continue;
            buckets[0].push_back(idx);
            placed[idx] = true;
        }
        std::size_t bi = 0;
        std::uint64_t acc = 0;
        for (const std::size_t idx : order) {
            if (placed[idx]) continue;
            const std::uint64_t sz = static_cast<std::uint64_t>(chunks[idx].size());
            if (!buckets[bi].empty() && acc + sz > target && bi + 1 < split) {
                ++bi;
                acc = 0;
            }
            buckets[bi].push_back(idx);
            acc += sz;
        }
    }
    const std::string prologue = emitPrologue(closure, stats, ir_target);
    parts->clear();
    part_roots->clear();
    for (std::size_t b = 0; b < split; ++b) {
        std::vector<std::size_t> idxs = buckets[b];
        // 桶内按**原始分量顺序**拼接（与单份文件的字节顺序一致；`std::sort` 稳定化不需要）。
        std::sort(idxs.begin(), idxs.end());
        std::string body;
        std::set<std::string> defined;
        for (const std::size_t idx : idxs) {
            body += chunks[idx];
            defined.insert(genFunctionName(components[idx].root));
        }
        std::vector<std::uint32_t> roots;
        roots.reserve(idxs.size());
        for (const std::size_t idx : idxs) roots.push_back(components[idx].root);
        if (split_support) {
            // ---- split>1 全闭包的新形状 ----
            const bool support_part = (b == 0);
            // 本份定义的**全部**生成符号（不只是 lift_cc）：避免同 module declare+define（LLVM 硬错）。
            const bool closure_mode = ir_target.proto_dabi_closure;
            for (const std::size_t idx : idxs) {
                const std::uint32_t root = components[idx].root;
                if (eff_selected.count(root) == 0) continue;
                const std::string hx = hexEa(root);
                defined.insert("g_" + hx);
                defined.insert("g_" + hx + "_s");
                if (closure_mode) defined.insert("lift_old_" + hx);
            }
            if (support_part) {
                defined.insert("lookup_entry");
                defined.insert("lift_enter");
                defined.insert("lift_call_guest_sync");
                defined.insert("lift_call_guest_sync_present");
                for (const std::uint32_t slot : structure.shim_shell_slots) {
                    defined.insert(shimShellName(slot));
                }
            }
            std::string scan_body = stripIrLineComments(body);
            if (support_part) scan_body += stripIrLineComments(support_text);
            std::string decls;
            std::set<std::string> declared;
            auto addDecl = [&](const std::string& name, const std::string& line) {
                if (defined.count(name) != 0) return;
                if (!declared.insert(name).second) return;
                decls += line;
            };
            std::set<std::uint32_t> g_hexes;
            auto parseHex = [](const std::string& hx) -> std::uint32_t {
                char* endp = nullptr;
                return static_cast<std::uint32_t>(std::strtoul(hx.c_str(), &endp, 16));
            };
            // ① `@lift_cc_<root>`：保留原扫描（子串匹配也覆盖 `ptr @lift_cc_` 地址引用）。
            {
                std::set<std::string> cc_refs;
                for (std::size_t pos = body.find("@lift_cc_"); pos != std::string::npos;
                     pos = body.find("@lift_cc_", pos + 1)) {
                    std::size_t end = pos + 9;  // skip "@lift_cc_"
                    while (end < body.size() &&
                           std::isxdigit(static_cast<unsigned char>(body[end])) != 0) {
                        ++end;
                    }
                    cc_refs.insert(body.substr(pos + 1, end - pos - 1));
                }
                for (const std::string& name : cc_refs) {
                    addDecl(name, "declare i32 @" + name + "(ptr, ptr, i32)\n");
                }
            }
            // ② `@lift_old_<EA>`（U/旧体 → D root 的 in-frame call / tail call；原扫描完全没有）。
            {
                const std::string pfx = "@lift_old_";
                for (std::size_t pos = scan_body.find(pfx); pos != std::string::npos;
                     pos = scan_body.find(pfx, pos + 1)) {
                    const std::size_t hstart = pos + pfx.size();
                    std::size_t end = hstart;
                    while (end < scan_body.size() &&
                           std::isxdigit(static_cast<unsigned char>(scan_body[end])) != 0) {
                        ++end;
                    }
                    if (end == hstart) continue;
                    const std::string name = "lift_old_" + scan_body.substr(hstart, end - hstart);
                    addDecl(name, "declare i32 @" + name + "(ptr, ptr, i32)\n");
                }
            }
            // ③ `@g_<EA>_s`（跨份 D→D / 尾转）与 `@g_<EA>` thunk（`@lookup_entry` 取地址）：
            //    按 `_s` 后缀区分；`@g_<EA>_s` declare 带目标 `%g_*_in/_out` 类型。
            {
                for (std::size_t pos = scan_body.find("@g_"); pos != std::string::npos;
                     pos = scan_body.find("@g_", pos + 1)) {
                    const std::size_t hstart = pos + 3;
                    std::size_t end = hstart;
                    while (end < scan_body.size() &&
                           std::isxdigit(static_cast<unsigned char>(scan_body[end])) != 0) {
                        ++end;
                    }
                    if (end == hstart) continue;
                    const std::string hx = scan_body.substr(hstart, end - hstart);
                    const bool is_s = end + 1 < scan_body.size() && scan_body[end] == '_' &&
                                      scan_body[end + 1] == 's';
                    if (is_s) {
                        const std::string name = "g_" + hx + "_s";
                        if (defined.count(name) == 0) {
                            addDecl(name, "declare %g_" + hx + "_out @" + name +
                                              "(ptr, ptr, i32, %g_" + hx + "_in)\n");
                            g_hexes.insert(parseHex(hx));
                        }
                    } else {
                        const std::string name = "g_" + hx;
                        addDecl(name, "declare %GuestRet @" + name + "(ptr, ptr, i32)\n");
                    }
                }
            }
            // ④ support 份：对不在本份定义的全部实际 selected root 发 thunk declare。
            if (support_part) {
                for (const std::uint32_t ea : eff_selected) {
                    const std::string name = "g_" + hexEa(ea);
                    addDecl(name, "declare %GuestRet @" + name + "(ptr, ptr, i32)\n");
                }
            }
            // ⑤ `@shim_p0_<slot>`（split>1 时壳是外部定义一次在 support 份；其它份 declare）。
            {
                const std::string pfx = "@shim_p0_";
                for (std::size_t pos = scan_body.find(pfx); pos != std::string::npos;
                     pos = scan_body.find(pfx, pos + 1)) {
                    const std::size_t hstart = pos + pfx.size();
                    std::size_t end = hstart;
                    while (end < scan_body.size() &&
                           std::isxdigit(static_cast<unsigned char>(scan_body[end])) != 0) {
                        ++end;
                    }
                    if (end == hstart) continue;
                    const std::string name = "shim_p0_" + scan_body.substr(hstart, end - hstart);
                    addDecl(name, "declare %ShimOut @" + name + "(ptr, ptr, i32)\n");
                }
            }
            // ⑥ `@lift_enter`（非 support 份 declare；support 份有定义）。
            {
                const std::string pfx = "@lift_enter";
                for (std::size_t pos = scan_body.find(pfx); pos != std::string::npos;
                     pos = scan_body.find(pfx, pos + 1)) {
                    const std::size_t after = pos + pfx.size();
                    if (after < scan_body.size() &&
                        (std::isalnum(static_cast<unsigned char>(scan_body[after])) != 0 ||
                         scan_body[after] == '_' || scan_body[after] == '$' ||
                         scan_body[after] == '.')) {
                        continue;
                    }
                    addDecl("lift_enter", "declare %GuestRet @lift_enter(ptr, ptr, i32, i32)\n");
                }
            }
            // ⑦ 本份 body 引用到的 `%g_<hex>_in/_out` 类型（closure 时；只发引用集合，
            //    ⛔ 不要全量发 807 个）。
            if (closure_mode) {
                for (std::size_t pos = scan_body.find("%g_"); pos != std::string::npos;
                     pos = scan_body.find("%g_", pos + 1)) {
                    const std::size_t hstart = pos + 3;
                    std::size_t end = hstart;
                    while (end < scan_body.size() &&
                           std::isxdigit(static_cast<unsigned char>(scan_body[end])) != 0) {
                        ++end;
                    }
                    if (end == hstart || end >= scan_body.size() || scan_body[end] != '_') continue;
                    const bool is_in = end + 3 <= scan_body.size() &&
                                       scan_body.compare(end, 3, "_in") == 0;
                    const bool is_out = end + 4 <= scan_body.size() &&
                                        scan_body.compare(end, 4, "_out") == 0;
                    if (!is_in && !is_out) continue;
                    g_hexes.insert(parseHex(scan_body.substr(hstart, end - hstart)));
                }
            }
            std::string head;
            if (support_part) {
                // support 完整块（类型 + 16 declare + 定义，外部 shim 壳）只发一次、放 part0 且置于
                // body 之前；part0 不再重复同名类型/declare。跨份 declare 插在 support 的定义之前
                // （类型已在 support 文本开头定义），避免任何"先用后声明"的顺序风险。
                std::string support_head = support_text;
                std::string support_defs;
                const std::size_t first_define = support_text.find("define ");
                if (first_define != std::string::npos) {
                    support_head = support_text.substr(0, first_define);
                    support_defs = support_text.substr(first_define);
                }
                head = support_head + decls + support_defs;
            } else if (!idxs.empty()) {
                // 非 support 份：最小命名类型（4 个基础类型 + 该份引用到的 %g_*）+ 同一份 16 条
                // runtime declare + 跨份 declare。空份不发任何东西（纯 prologue）。
                head += "%GuestRet = type { i32, i32 }\n";
                head += "%LiftEntry = type { i32, ptr }\n";
                {
                    std::string ty = "%GuestOut = type {";
                    for (int f = 0; f < kShimOutIFields; ++f) ty += (f == 0 ? " i32" : ", i32");
                    ty += ", i64, <2 x i64> }\n";
                    head += ty;
                }
                {
                    std::string ty = "%ShimOut = type {";
                    for (int f = 0; f < kShimOutIFields; ++f) ty += (f == 0 ? " i32" : ", i32");
                    ty += ", i64, <2 x i64> }\n";
                    head += ty;
                }
                if (closure_mode) {
                    for (const std::uint32_t h : g_hexes) {
                        const std::string hx = hexEa(h);
                        head += "%g_" + hx +
                                "_in = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }\n";
                        head += "%g_" + hx +
                                "_out = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32 }\n";
                    }
                }
                head += "declare void @lift_tick_host(ptr, i32)\n";
                head += "declare ptr @lift_proto_host(ptr)\n";
                head += "declare void @lift_proto_d2d(ptr)\n";
                head += "declare void @lift_proto_d2d_ok(ptr)\n";
                head += "declare void @lift_proto_handoff(ptr, i32)\n";
                head += "declare void @lift_proto_stop(ptr, i32, i32)\n";
                head += "declare i32 @lift_proto_in_stub_page(ptr, i32)\n";
                head += "declare i32 @lift_proto_shim_stub(ptr, ptr, i32)\n";
                head += "declare i32 @lift_proto_step(ptr, ptr, i32, i32)\n";
                head += "declare i1 @lift_proto_rep_bulk(ptr, i32, i32, i32)\n";
                head += "declare void @lift_proto_fault_commit(ptr)\n";
                head += "declare %GuestRet @lift_entry_miss(ptr, i32, i32)\n";
                head += "declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)\n";
                head += "declare void @lift_proto_sync_not_dabi(ptr, i32)\n";
                head += "declare void @lift_proto_sync_lost(ptr, i32, i32)\n";
                head += "declare void @lift_proto_shim_shell(ptr, i32, i32, i32, ptr)\n";
                head += decls;
            }
            std::string text = prologue;
            if (!head.empty()) {
                // 插在 prologue 末尾那个空行**之前**（header 与 body 之间仍隔一空行）。
                text = prologue.substr(0, prologue.size() - 1) + head + "\n";
            }
            text += body;
            parts->push_back(std::move(text));
            part_roots->push_back(std::move(roots));
            continue;
        }
        // ---- OFF / split=1 / 实际 selected=0：原形状（OFF 的 8 份产物逐字节不变）----
        // ★ 跨份静态 `call` / `tail call` 的目标在本份里**只有声明**（定义在别的份里）：LLVM 要求
        //   使用前可见 ⇒ 每份为自己的"外部 callee"补 `declare i32 @lift_cc_<root>(ptr, ptr, i32)`。
        //   签名与定义**逐字相同**（`FnEmit::run` 的 `define` 那一行）；名字集合 = body 里出现过的
        //   `@lift_cc_*` 减掉本份自己的定义（`std::set` ⇒ 升序 ⇒ 确定性）。
        //   ⚠ 单份（`split == 1`）时差集恒空 ⇒ 产物与今天的 `.ll` **逐字节相同**。
        std::set<std::string> referenced;
        for (std::size_t pos = body.find("@lift_cc_"); pos != std::string::npos;
             pos = body.find("@lift_cc_", pos + 1)) {
            std::size_t end = pos + 9;  // skip "@lift_cc_"（9 字符）
            while (end < body.size() &&
                   std::isxdigit(static_cast<unsigned char>(body[end])) != 0) {
                ++end;
            }
            referenced.insert(body.substr(pos + 1, end - pos - 1));  // 去掉 '@'
        }
        std::string extra;
        for (const std::string& name : referenced) {
            if (defined.count(name) != 0) continue;
            extra += "declare i32 @" + name + "(ptr, ptr, i32)\n";
        }
        std::string text = prologue;
        if (!extra.empty()) {
            // 插在 prologue 末尾那个空行**之前**（declare 与 body 之间仍隔一空行）。
            text = prologue.substr(0, prologue.size() - 1) + extra + "\n";
        }
        text += body;
        parts->push_back(std::move(text));
        part_roots->push_back(std::move(roots));
    }
    return true;
}

}  // namespace aot
}  // namespace lift
