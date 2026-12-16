// emulator-lift · Shape A / T1a：`emulator-lift-gen` 的**生成器核心**（分区产物 → LLVM IR 文本）
//
// ★ 本文件只描述"生成器的输入形状"与"一个块的后继边"，⛔ 不含任何 x86 语义：
//   语义只照 `src/runtime/exec_*.cpp`（解释器臂）抄，一处都不新发明（见 lift_gen_emit.cpp 头注）。
//
// ★ 单位 = **入口函数**（父级已裁）：一个 `GenComponent` ⇒ 一个
//   `define i32 @lift_cc_<EA>(ptr %cpu, ptr %mem, i32 %ea)`；`entry:` 里发
//   `%st = getelementptr i8, ptr %cpu, i64 0`（P1a：入口不再收 `%st`，自己从 `%cpu` 派生）。
//   分量根 + 该分量内的 resume EA（`call` 的下一条 EA）都进同一个 `switch i32 %ea`。
//
// ★ 分区（把 guest 的块图切成互不重叠的分量）**不在本文件**：那是 `lift_gen.cpp` 的事
//   （leader 发现 + 冲突提升到收敛）。本文件只消费分区结果。
//
// ★ 后继边的判定**只此一处**（`genBlockEdges`）：分区与发射共用它，⛔ 不写第二份。
//   否则"分区时以为有这条边、发射时又按另一套走"是静默错。
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/insn.h"
#include "gen/lift_entry_policy.h"  // ★ C1b-1：C1 U 例外 / 目标入口符号面（唯一 policy）

namespace lift {
namespace aot {

// 一个**基本块**：从 leader 起，到控制流指令（含）或到"下一条是 leader"为止。
struct GenBlock {
    std::uint32_t ea = 0;
    std::vector<lift::Insn> insns;
    bool terminated = false;  // 最后一条是不是控制流（false ⇒ 落空到下一个 leader）
};

// 一个入口函数（分量）的产物。`blocks` / `entries` 一律**升序**（确定性来自容器本身的顺序）。
struct GenComponent {
    std::uint32_t root = 0;
    std::vector<std::uint32_t> entries;         // 升序；含 root
    std::map<std::uint32_t, GenBlock> blocks;   // 块首 EA → 块（升序遍历）
};

struct GenEdge {
    std::uint32_t ea = 0;
    bool call_ret = false;  // true ⇒ 这条边是 `call` 的下一条 EA（resume EA ⇒ 入口）
    bool dynamic = false;   // true ⇒ 目标运行期才知道（`jmp reg/mem` / `ret` 弹栈）；`ea` 无意义
};

// 块的后继边（唯一一份判据）。`dynamic` 的边不参与静态分区。
std::vector<GenEdge> genBlockEdges(const GenBlock& block);

// `jmp/jcc/call rel32` 的目标 = ea + length + (int32)imm（32 位回绕），与 `exec_control.cpp` 同式。
std::uint32_t genBranchTarget(const lift::Insn& insn);

// 一个分量的入口函数符号名（`lift_cc_<root>`）。
// ★ **唯一一份**：`.ll` 里的 `define i32 @<名>` 与 AOT 派发表（`--table` 的 `EA → <名>`）都从这里来。
//   ⛔ 不要在别处自己拼：拼法（大小写 / 补零 / 前缀）一漂，链接期就是满屏 undefined symbol，
//   而那种错只在**构建**里显形、不在生成物里显形（`lift-gen` 自己会"成功"）。
std::string genFunctionName(std::uint32_t root);

// ★ C1b-1（2026-12-16）：目标入口符号面。**只声明/定义，不改当前发射**——
//   C1b-1 不切换 host entry / U body 命名，`genFunctionName`（`lift_cc_`）的调用点一个都不动；
//   C1b-2+3 才改为 `genHostDEntryName`（D root → `lift_d_<root>`）/ `genUEntryName`
//   （U 例外 root → `u_<root>`）。U 例外的唯一来源是 `lift_entry_policy.h`。
std::string genHostDEntryName(std::uint32_t root);
std::string genUEntryName(std::uint32_t root);
// 按 policy 选前缀：U 例外 root ⇒ `u_<root>`，其它 ⇒ `lift_d_<root>`。
std::string entryNameFor(std::uint32_t owner_root);

// ★ C1b-2+3：目标入口表行的**唯一来源**（`writeAotTable` / `writeAotPin` / `@lookup_entry` 同源）。
//   D 分量只有 root 一行（表 fn = `@lift_d_<root>`）；U 例外组件每个 entry 一行（表 fn = `@u_<root>`）。
struct AotEntryRow {
    std::uint32_t ea = 0;
    std::uint32_t owner_root = 0;
    bool u_exception = false;
};
std::vector<AotEntryRow> buildAotEntryRows(const std::vector<GenComponent>& components);
// 派发表（host 直接调用）的函数名：D root ⇒ `lift_d_<root>`，U entry ⇒ `u_<root>`。
std::string aotTableEntryFunctionName(const AotEntryRow& row);
// `@lookup_entry` 的 kind0/kind1 fn：D root ⇒ `g_<root>`（generic thunk），U entry ⇒ `u_<root>`。
std::string aotLookupEntryFunctionName(const AotEntryRow& row);

// 本轮不支持的 guest 指令（EA + op 名 + 原因）。**只剩 `llvm.trap`**：T1c 起"未实现的 op"
// 一律走单指令宿主原语 `lift_one`（见 `lift_gen_emit.cpp` 的头注），所以这个清单为空是正常态；
// 有内容 ⇒ 生成器内部不一致（控制转移掉进了默认路径）⇒ 退出码 3。
struct GenUnsupported {
    std::uint32_t ea = 0;
    const char* op = "?";
    std::string reason;
};

// ★ D14（T3a）：**静态调用闭包**在生成期的账（只进 `.ll` 头部注释与 stderr 读数，⛔ 不参与语义）。
//   软根 = `call rel32` 的目标里、原先不在入口集、也不是 shim 桩 EA、且落在可执行节内的那些 EA。
//   ⛔ 不在这里放 EA 清单：`.ll` 只写计数（清单由 `--verbose` / stderr 样例承担），否则产物会带
//   "输入顺序无关但集合顺序相关"的隐患，也让 `.ll` 头部膨胀。
// ★ D15（G1）/ D17（G3）：软根有**三类**，账**按类分开**（⛔ 不合并成一个数）：
//   第一类（D14）= `call rel32` 的目标；
//   第二类（D15）= **写内存的 `mov` 的 imm32**（代码指针立即数，函数指针表初始化那一类）；
//   第三类（D17）= **非可执行节里静态初始化的代码指针**（`.data` 里 4 字节对齐、值落在可执行节内的
//                  dword：PE 阶段就写好的函数指针表，没有任何静态代码边指向它）。
//   每类都有 added + 三档丢弃（越界 / 解不出 / 重叠）+ shim 跳过，字段一一对应。
struct GenClosureStats {
    bool close_calls = false;            // 本次是否开着第一类软根（D14 静态调用闭包）
    std::uint64_t soft_roots = 0;        // 被接受为软根（= 新增 unit 根）的 EA 数
    std::uint64_t soft_outside = 0;      // 丢弃：`call rel32` 目标不在任何可执行节
    std::uint64_t soft_undecodable = 0;  // 丢弃：软根解不出
    std::uint64_t soft_overlap = 0;      // 丢弃：软根落在已发射块的字节区间内（D10 P3 ②）
    std::uint64_t shim_targets = 0;      // 跳过：目标是 shim 桩页里的 EA（不是 guest 单元）
    // ---- 第二类（D15）：写内存 mov 的 imm32 ----
    bool close_stores = false;                 // 本次是否开着第二类软根
    std::uint64_t store_soft_roots = 0;        // 被接受为软根的 imm32 数
    std::uint64_t store_outside = 0;           // 丢弃：imm32 不落在任何可执行节（绝大多数是数据常量）
    std::uint64_t store_undecodable = 0;       // 丢弃：该软根解不出
    std::uint64_t store_overlap = 0;           // 丢弃：该软根落在已发射块的字节区间内（D10 P3 ②）
    std::uint64_t store_shim_targets = 0;      // 跳过：imm32 是 shim 桩页里的 EA
    std::uint64_t store_imm_sites = 0;         // 读数（不是判据）：解出来的 `mov [mem], imm32` 站点数
    std::uint64_t store_imm_in_exec = 0;       // 读数：其中 imm 落在可执行节内的
    // ---- 第三类（D17）：非可执行节里静态初始化的代码指针 ----
    bool close_data = false;                   // 本次是否开着第三类软根
    std::uint64_t data_soft_roots = 0;         // 被接受为软根的 dword 目标数
    std::uint64_t data_outside = 0;            // 丢弃：目标不在任何可执行节（结构性为 0：候选定义就是"在内"）
    std::uint64_t data_undecodable = 0;        // 丢弃：该软根解不出
    std::uint64_t data_overlap = 0;            // 丢弃：该软根落在已发射块的字节区间内（D10 P3 ②）
    std::uint64_t data_overlap_pre = 0;        // 读数：其中在**收之前**就挡下的（候选集是静态的 ⇒ 判据前移）
    std::uint64_t data_shim_targets = 0;       // 跳过：目标是 shim 桩页里的 EA
    std::uint64_t data_ptr_sites = 0;          // 读数：扫过的 4 字节对齐 dword 站点数（判据的输入面）
    std::uint64_t data_ptr_in_exec = 0;        // 读数：其中值落在可执行节内的站点数
    std::uint64_t data_ptr_distinct = 0;       // 读数：去重后的候选目标数
    std::uint64_t data_ptr_skipped = 0;        // 读数：候选里已在入口集 / 已判过 ⇒ 不重复收
    // ---- 分区收敛的护栏读数（不是软根，是"入口集"里没有块的那些 EA）----
    std::uint64_t unbuildable_entries = 0;     // 入口 EA 里没有块（落在已发射块字节区间内 / 解不出）⇒ 退出入口集
    // ---- 第四类（D21）：**可执行节**里 4 字节对齐的跳表 dword（值 = 已发射块的首 EA）----
    //   ★ 这一类**不是软根**：它不解码、不新增块 / 指令，只把已有的块变成"可被 trampoline 派发"
    //     （switch 多一个 case + 派发表多一行）。⛔ 别把 added 读成"新增 unit 根"。
    std::uint64_t jump_table_sites = 0;        // 读数：可执行节里 4 字节对齐的 dword 站点数
    std::uint64_t jump_table_hits = 0;         // 读数：其中值 == 某个已建块首 EA 的站点数
    std::uint64_t jump_table_distinct = 0;     // 读数：不同目标 EA 数
    std::uint64_t jump_table_added = 0;        // 新加进 entries（switch case + 派发表行）的 EA 数
    std::uint64_t jump_table_skipped = 0;      // 已在入口集 / 已判过 ⇒ 不重复加
    std::uint64_t jump_table_unclaimed = 0;    // 是块首但没有任何分量 claim ⇒ 走既有孤儿提升
    // ---- 第五类（D26）：**可执行节**里 4 字节对齐的 dword → **尚未解码**的代码 ----
    //   ★ 与第四类的本质区别：这一类**会新增块**（`added` = 新增 unit 根），所以它记在"软根"这一侧，
    //     但账**独立成一组**（⛔ 不与 D14/D15/D17 合并）。
    bool close_jmptab = false;                 // 本次是否开着第五类软根
    std::uint64_t jumptab_soft_roots = 0;      // 被接受为软根（= 新增 unit 根 / 新增块 / 新指令）的 EA 数
    std::uint64_t jumptab_outside = 0;         // 丢弃：目标不在任何可执行节（候选定义就是"在内" ⇒ 结构性为 0）
    std::uint64_t jumptab_undecodable = 0;     // 丢弃：该软根解不出
    std::uint64_t jumptab_overlap = 0;         // 丢弃：该软根落在已发射块的字节区间内（D10 P3 ②）
    std::uint64_t jumptab_shim_targets = 0;    // 跳过：目标是 shim 桩页里的 EA
    std::uint64_t jumptab_rounds = 0;          // 读数：不动点迭代跑了几轮（0 = 关 / 无候选）
    // ---- 第五类的**候选面**（"先量后收"；⛔ 不是判据）----
    //   恒等式：`distinct = in_entries + shim + block_starts + overlap_pre + decodable + undecodable_pre`
    //   （每个候选**只归一类**；`decodable` 里再分出事后被丢的 `jumptab_undecodable` / `jumptab_overlap`）
    std::uint64_t jumptab_sites = 0;           // 扫过的可执行节 4 字节对齐 dword 站点数
    std::uint64_t jumptab_in_exec = 0;         // 其中值落在可执行节内的站点数
    std::uint64_t jumptab_distinct = 0;        // 去重后的不同候选目标数
    std::uint64_t jumptab_in_entries = 0;      // 已在入口集（含前三类软根）/ 已被前三类判过
    std::uint64_t jumptab_shim = 0;            // 落在 shim 桩页（不是 guest 单元）
    std::uint64_t jumptab_block_starts = 0;    // **已是已建块首** ⇒ 第四类（D21）负责，这一趟不收
    std::uint64_t jumptab_overlap_pre = 0;     // 落在已发射块的字节区间内 ⇒ 收之前就挡下
    std::uint64_t jumptab_decodable = 0;       // 剩下里 `Decoder::decode` 成功的（收之前的试解一次）
    std::uint64_t jumptab_undecodable_pre = 0;  // 剩下里试解失败的（收之前的读数）
    std::uint64_t jumptab_live_roots = 0;      // 最终**仍在入口集**的第五类软根数（= 实际新增 unit 根）
};

// ★ S7（D53）：结构翻译的**输入形状**。判据在 `aot/lift_struct.*`（跑在 `lift-gen` 自己的
//   Zydis 解码结果上），发射器**只消费结论**、⛔ 不在这里重新判定。
struct GenStructure {
    // ★ `--no-s7` 时 false：**整套** S7 lowering 关闭（宿主 call / lift_dyn / 返回判据），
    //   回到 D55 之前的形状（每个 `call`/`ret`/间接跳转都回 trampoline）。
    //   用途见 `lift_gen.cpp` 的 `Options::s7`：协议形状夹具（`lift-ir-gen-shim`）断言的是旧形状。
    bool enabled = true;
    // ★ `--resume-tail`（CMake `LIFT_AOT_RESUME_TAIL`，**缺省 false**）：宿主 call / `lift_dyn`
    //   **正常返回**（`%r == resume`）但 resume 块**不在本分量**时，把 else 分支的
    //   `ret i32 resume`（回 trampoline 查表派发）改成对**已知 owner** 的
    //   `tail call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 resume)` + `ret i32 %r`。
    //   ⛔ 只动"确实要回 trampoline"的那条 else 分支；`br` 分支一个字都不动。
    //   保守条件（判据，不是启发式）见 `FnEmit::emitCallReturnCheck`：
    //   owner != 0 · resume 是入口 EA · 不是钩子 · 未 dropped · 不是 intrinsic 根 ·
    //   不在 shim 桩页 · 本单元结构化 · owner 单元结构化。任一不满足 ⇒ 保持 `ret i32 resume`。
    //   false ⇒ 生成物与今天**逐字节相同**（else 分支的 IR 一个字节都不多）。
    bool resume_tail = false;
    // ★ `--edge-tail`（CMake `LIFT_AOT_EDGE_TAIL`，**缺省 false**）：`emitEdge` 的跨分量出口
    //   （现在 `ret i32 <EA>` 回 trampoline 查表派发）在目标 owner 已知且可结构化时，改成
    //   `tail call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 <EA>)` + `ret i32 %r`。
    //   ⛔ 只动 `emitEdge` 里发 `ret i32 <EA>` 的那一支；`br` 分支、`emitCallReturnCheck`、
    //   `emitRet`、`emitJmp` / `emitJcc` 的尾巴调用**一个字都不动**。
    //   判据 = `tailCallEdge` 的同一份（本开关只把"跨分量边出口"那一处接上它们）：
    //   owner != 0 · EA 是入口 EA · 不是钩子 · 未 dropped · 不是 intrinsic 根 · 不在 shim 桩页 ·
    //   本单元结构化 · owner 单元结构化。任一不满足 ⇒ 保持 `ret i32 <EA>`（并分桶计数）。
    //   false ⇒ 生成物与今天**逐字节相同**（`ret i32` 分支的 IR 一个字节都不多）。
    bool edge_tail = false;
    // ★ `--host-call-nonstruct`（CMake `LIFT_AOT_HOST_CALL_NONSTRUCT`，**缺省 false**）：
    //   `emitCall` 的**静态目标**分支把 caller 侧判据从 `selfStructured()` 放宽成
    //   `selfStructured() || host_call_nonstruct` ⇒ 非结构化 caller 对**可结构化 callee** 的
    //   静态 `call` 也发宿主 `call`（同一宿主帧里按 `%r == resume` 续接）。判据见
    //   `FnEmit::emitCall` 的静态目标分支；`selfStructured()` **不在**宿主 call 的局部语义判据里
    //   （分析单 `.tmp/aot/hostcall-gate.md` 的 A–E 五条）。
    //   ⛔ 只改 caller 侧这一个条件：`!inShimPage(target)` / `!mustDispatchAt(target)` /
    //   `owner != 0` / `structuredRoot(owner)`（callee 侧结构证明**必须**保留）/
    //   `emitCallReturnCheck` / `emitRet` / `tailCallEdge` / `emitEdge` 一个字都不动。
    //   false ⇒ 生成物与今天**逐字节相同**。
    bool host_call_nonstruct = false;
    // ★ P0：**跳表 devirt**（`--devirt-jmptab`）的生成期结论：间接 `jmp` 站点 EA → 该站点
    //   在 **owner 分量内**的 local case 块 EA（升序）。发射器在 `emitTerminator` 的间接 `jmp`
    //   分支把 `tail call @lift_dyn`（U 路径）或动态 HANDOFF（D 路径）换成函数内 `switch`
    //   （U 的默认边仍是 `@lift_dyn`；D 的默认边是动态 HANDOFF，语义不变）。
    //   ★ 缺省空 map ⇒ 所有直接调 `emitModule` 的夹具 / `--check` / 小根集模块**逐字节不变**。
    //   ⛔ 只有每个 case 的块都在 `comp_.blocks` 里才会被发射；缺一个就整站回退 `lift_dyn` /
    //   D 路径的动态 HANDOFF。
    std::map<std::uint32_t, std::vector<std::uint32_t>> jmptab_devirt;
    std::set<std::uint32_t> structured_roots;  // 可一对一转译的单元根（`analyzeStructure` 的 fixpoint 结果）
    // ★ 宿主语义钩子 EA（skip-logo / recovery）：指向它们的静态边**必须**留在派发边界
    //   （`ret i32 <EA>`）—— 否则 S7 之后它们再也见不到 trampoline ⇒ 钩子静默失效。
    //   见 `aot/aot_hook_ea.h` 的完整理由。
    std::set<std::uint32_t> hook_eas;
    // ★ 固定 EA 的**宿主钩子注入点**（skip-logo / recovery；`--closure-gate` 唯一填充者）：
    //   EA → `lift_host_hook` 的 id（0 = recovery / 1 = skip-logo）。这些 EA 是**块入口**，
    //   发射器在 `bb_<EA>:` + phi **之后**、第一条 guest 指令之前发
    //   `call void @lift_host_hook(i32 <id>, ptr %cpu)`（状态 / 语义见 `aot/host_hook.h`）。
    //   ★ 缺省空 ⇒ 所有夹具 / `--no-s7` / 小根集模块**逐字节不变**（那两格不在入口集）。
    std::map<std::uint32_t, std::uint8_t> host_hook_eas;
    // ★ 插件私有 opcode `0x3F2` 的**一次性安装点**（`lift-gen --closure-gate` 唯一填充者）：
    //   这些 EA 是**块入口**，发射器在 `bb_<EA>:` + phi **之后**发一条
    //   `call void @lift_plugin_opcode_init(ptr %cpu)`（整个模块一次；见 `core/plugin_opcode_ea.h`）。
    //   ★ 缺省空 ⇒ 所有夹具 / `--no-s7` 生成物**逐字节不变**（小根集模块不含 WinMain ⇒ 不注入）。
    std::set<std::uint32_t> plugin_init_eas;
    std::uint32_t shim_begin = 0;  // shim 桩页（`GuestLayout::shim_page`）
    std::uint32_t shim_end = 0;    // `shim_page + shim_slots*4`
    // ★ 构建期库内建表（`aot/intrinsics.txt` 的实际内容；EA → 内建名）：这些 EA 的**单元根入口**
    //   直接发宿主 `llvm.memmove` + cdecl 收尾，⛔ 没有闸门 / 回退（见 `emitIntrinsicMemcpyEntry`）。
    //   ⚠ 只允许**单元根**（`lift-gen` 已硬校验）；resume EA 不进这张表。
    std::map<std::uint32_t, std::string> intrinsic_roots;
    // =================================================================================
    // ★ B2′（2026-11-29）：`call [IAT 槽]` 的**生成期**直呼表。
    //
    //   `import_slots`: 槽 EA（= `image_base + PeImportInfo::iat_rva`）→ `PeImage::imports` 下标。
    //   ⛔ **只从 `PeImage::imports` 建**（`lift_gen.cpp`）：不碰 `ShimRegistry`、不打开
    //     `LIFT_S7_IAT`、不把 shim 注册链链进这个构建期工具。运行期那半边（`byImportIndex()`）
    //     由 `bind()` 按**同一条遍历序**填 ⇒ 两边唯一的共同输入就是 PE 导入表的下标。
    //
    //   `enable_shim_import`: 正交开关（`lift-gen --no-shim-import`，缺省 true）。关掉时生成物与
    //   今天**逐字节相同**（与 `--no-s7` 同一口径的回退面）。
    std::map<std::uint32_t, std::uint32_t> import_slots;
    bool enable_shim_import = true;
    // ★ A（2026-11-30）：寄存器来源的导入站点表 —— **键是站点 EA**（`call r` 那条指令的 EA），
    //   值是 `(PeImage::imports 下标, 槽 EA)`。
    //   ⛔ 与上面的 `import_slots`（槽 EA → 下标）不是一回事；也**不**是"槽表"。
    //   只有 `lift-gen --no-shim-import` 时为空（那一档的生成物必须与今天逐字节相同）。
    //   ★ S5 前置 C（2026-12-14）：第二个消费者 = `emitProtoCall` 的**寄存器来源**分支 ——
    //     站点命中本表 ∧ 槽 ∈ `shim_shell_slots` ⇒ `emitProtoCallShell(in, 槽)`（D 体）。
    //     本表就是"唯一到达定义可证是 `mov r32,[纯绝对地址]`"的**既有**判据（8-GPR must 格），
    //     ⇒ ⛔ 不要在发射器里另写一份寄存器溯源。
    std::map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> import_call_sites;
    // ★ direct-clock（2026-11-30）：`import_call_sites` 的一个**子集** —— 只含
    //   `fastShimFor(module, name) == FastShim::ClockMs` 的站点（键 = **站点 EA**，与上面同键）。
    //   · 生成期由 `lift_gen.cpp` 用**名字判定**填（⛔ 不写死 idx 7）；
    //   · `--no-clock-direct` / `--no-shim-import` / `--no-s7` ⇒ 空（生成物与 A-only / 今天逐字节相同）；
    //   · 发射器只对这些站点发 `@lift_clock_ms_direct`，其余 `import_call_sites` 仍发 `@lift_shim_reg`。
    std::set<std::uint32_t> clock_direct_sites;
    // ★ Peek direct（2026-11-30）：**绝对 IAT 槽**站点的 `PeekMessageA` 直呼集合。
    //   与上面两张表都不同：键是 **`PeImage::imports` 下标**（绝对槽分支手里只有
    //   `(import_index, slot_ea)`；`import_slots` 的表就是"槽 EA → 下标"）⇒ ⛔ 不是站点 EA。
    //   · 生成期由 `lift_gen.cpp` 用**名字判定**填（`fastShimFor == PeekDirect`；⛔ 不写死 idx/名字）；
    //   · `--no-shim-direct` / `--no-shim-import` / `--no-s7` ⇒ 空（生成物与今天逐字节相同）；
    //   · 发射器只在这些下标对应的**绝对槽**分支发 `@lift_peek_direct`，其余仍发 `@lift_shim_import`。
    std::set<std::uint32_t> peek_direct_imports;
    // ★ AOT v13 / S1b（`REQ-01M9R2K5NYTBZAGJEP1G009TA1`）：**被选槽**的 IAT 槽 EA 集合。
    //   · 生成期由 `lift_gen.cpp` 用 `gen/lift_iat.h` 的名字清单 `shimShellMigrated()` 从
    //     **同一份** `PeImage::imports` 填（与 `import_slots` 同一条遍历 ⇒ 槽 EA 口径不可能漂）；
    //   · 空集 ⇒ 发射器**一个字节都不改**（今天所有夹具 / `--proto-dabi` 的既有产物逐字节相同）；
    //   · 非空 ⇒ 这些槽在 **D 体**里的 `call [IAT 槽]` 站点改走 `%ShimOut` 薄壳（§13.3.2），
    //     不在本集合里的槽**没有旧路可退**（S5a 删掉了 `mode 0` + 五分类）⇒ 生成期响亮 fail；
    //     想走壳就逐槽入单，⛔ 不要静默退回旧语义。
    //     ★ S5 前置 C 起，两个**既有**站点形状的站点也消费本集合（同一个 `emitProtoCallShell`）：
    //       `call <导入 thunk>`（前置 A，`import_thunk_slots`）与 `mov %reg,[槽]` + `call %reg`
    //       （前置 C，`import_call_sites`）。三者只在"站点 → 槽"的解析方式上不同。
    //   · `--no-shim-import` / `--no-s7` ⇒ 空（与 `import_slots` 的回退面同一口径）。
    //   ★ S5 时清空清单（改成全量槽）；⛔ 不要在这里按"哪些槽快"加条目。
    std::set<std::uint32_t> shim_shell_slots;
    // ★ AOT v13 / S5 前置 B（`REQ-01M9R2K8N6WDR7M2577GY3MGVA`）：**导入 thunk** 的单元根 EA 集合。
    //   形状（poly 段 `j_<name>`）= 单元的**唯一指令**是 `jmp <纯绝对 IAT 槽>`，且那个槽是 PE 导入
    //   表的一项。两条判据都是**既有**的：`absoluteSlotEa`（纯绝对地址的唯一判据）+ `import_slots`
    //   （`PeImage::imports` 的槽表）。⛔ 不按 EA 范围 / 段名 / 助记符猜。
    //   两个消费者：① 前置 B 的"非 D-ABI callee ⇒ HANDOFF"分支把它当**排除条件**（经 thunk 的调用
    //   不是 guest callee）；② 前置 A 的 thunk 分支（见下）把它当**分类条件**。
    //   ★ 空集 ⇒ 发射器一个字节都不改（既有夹具 / 不走 D-ABI 的产物）。
    std::set<std::uint32_t> import_thunk_eas;
    // ★ AOT v13 / S5 前置 A（`REQ-01M9RS451CP1XY2CZJ4BFABZE4`）：**导入 thunk → 它唯一的槽**。
    //   键集**就是** `import_thunk_eas`（同一次遍历、同一个 `absoluteSlotEa` 判据填的；⛔ 不是第二份分类），
    //   值 = 那个 thunk 的**唯一指令** `jmp <纯绝对 IAT 槽>` 的槽 EA（**同一个** `import_slots` 里的 EA）。
    //   为什么要带过来：发射器拿不到别的单元的指令，而"调用 thunk ≡ 调用那个槽的 shim"必须先知道槽。
    //   ⛔ 不在发射器里重新解码 / 重新猜；这里就是唯一一次解析（生成期、确定性）。
    //   消费者 = `emitProtoCall` 的 thunk 分支：`target ∈ 本表` ∧ `槽 ∈ shim_shell_slots`（**清单**才是
    //   "能不能走壳"的判据）⇒ `emitProtoCallShell(in, 槽)`（与 `call [IAT 槽]` 站点**同一个**形状）。
    //   ★ 槽不在 `shim_shell_slots` ⇒ 这个分支不命中 ⇒ 落到 `emitProtoCall` 末尾的响亮 fail
    //     （清单外的槽已没有旧路可退；⛔ 不放宽成"所有 thunk 都走壳"）。
    std::map<std::uint32_t, std::uint32_t> import_thunk_slots;
};

// ★ 2026-12-14（D 体静态跨分量转移 / S1）：D 体 `emitProtoHandoffImpl` 的**来源分类**（运行期计数
//   与生成期站点计数共用一套编号；数值是 `.ll` 里 `@lift_proto_handoff(host, i32 <kind>)` 的
//   立即数，⛔ 不可重排 —— 运行期 `lift_proto_handoff` 按同一份编号分桶）。
//   · Hook        = 宿主语义钩子 EA（`mustDispatchAt`）
//   · Dyn         = D 体动态 / 间接调用目标（S5/D）
//   · ResumeD2d   = D→D 调用 resume 落在分量外
//   · ResumeShell = `%ShimOut` 壳调用 resume 落在分量外
//   · ResumeDu    = D→U 真调用 resume 落在分量外
//   · CycleKeep   = 静态环闸口保留 HANDOFF 的 D-root 目标站点（S2 起）
//   · Other       = 其余（静态 jmp/jcc/fallthrough 未转化者、单根 guest call 等）
enum class HandoffKind : std::uint32_t {
    Hook = 0,
    Dyn = 1,
    ResumeD2d = 2,
    ResumeShell = 3,
    ResumeDu = 4,
    CycleKeep = 5,
    Other = 6,
};
inline constexpr int kHandoffKindCount = 7;

struct GenEmitStats {
    std::uint64_t traps_unsupported = 0;  // 未实现 op 的 `llvm.trap`（T1c 起应恒为 0）
    std::uint64_t traps_bad = 0;          // 每个入口函数 switch 的 `bad:` 一个 `llvm.trap`
    // ★ S3-a / S3-b 的读数（**生成期确定性计数**，⛔ 不是运行期埋点；只进 `.ll` 头部注释）。
    //   口径见 `.tmp/aot/s3design/plan.md` §1.8：物化 / 逐位交付 / 融合读者 / 回退原因分桶。
    //   ★ "融合读者"是本步的**收益指标**（⛔ 不用墙钟）。
    std::uint64_t flags_materialize_calls = 0;   // `materialize(mask != 0)` 的调用次数
    std::uint64_t flags_materialize_stores = 0;  // 其中**真的发了 IR** 的（有 lazy 位 ⇒ 一次 store）
    std::uint64_t flags_deliver[6] = {0, 0, 0, 0, 0, 0};  // 按位 deliverBit 次数（cf..of）
    std::uint64_t flags_kill = 0;                // killBit 次数（死位；S3-a/b 应恒 0）
    std::uint64_t flags_fused = 0;               // 融合读者总数（jcc+setcc+cmovcc）
    std::uint64_t flags_fused_jcc = 0;
    std::uint64_t flags_fused_setcc = 0;
    std::uint64_t flags_fused_cmovcc = 0;
    std::uint64_t flags_fallback_pf = 0;          // 退化：cc ∈ {P,NP}（PF 不是一条 icmp）
    std::uint64_t flags_fallback_multi = 0;       // 退化：需要的位有多个生产者
    std::uint64_t flags_fallback_other_op = 0;    // 退化：最近写者不是 cmp/test
    std::uint64_t flags_fallback_cross_block = 0;  // 退化：块内没有写者（跨块）
    std::uint64_t flags_fallback_not_direct = 0;   // 退化：cmp 的 o/no（OF 不是一条 icmp）
    std::uint64_t flags_fuse_missed = 0;           // 读数：后向扫描说不能融、前向其实能（应恒 0）
    // ★ S3-c：块图上的 flags 活性读数（**生成期确定性计数**，⛔ 不是运行期埋点；只进 `.ll` 头部）。
    //   口径见 `.tmp/aot/s3design/plan.md` §1.4 / §1.8：零 flags 块 / escape 分类 / 块尾物化位数分布。
    std::uint64_t flags_blocks = 0;                // 参与活性计算的块数（= 发射的块数）
    std::uint64_t flags_zero_blocks = 0;           // 零 flags 块：need_out=∅ 且块内没有活写
    std::uint64_t flags_escape_blocks = 0;         // escape（need_out = ALL）的块数
    std::uint64_t flags_escape_ret = 0;            // 其中末条是 `ret`（目标运行期才知道）
    std::uint64_t flags_escape_indirect = 0;       // 其中末条是间接 `jmp`/`call`（目标运行期才知道）
    std::uint64_t flags_escape_no_block = 0;       // 其中"边目标 ∉ 任何块"（shim 桩/合成 EA/dropped/…）
    std::uint64_t flags_edge_no_block = 0;         // 静态边落空（逐条计；应 = 0 之外的都必须可解释）
    std::uint64_t flags_need_in_all = 0;           // need_in == kAllBits 的块数（含屏障的块 + 其前驱）
    std::uint64_t flags_need_out_all = 0;          // need_out == kAllBits 的块数
    std::uint64_t flags_tail_bits[6] = {0, 0, 0, 0, 0, 0};  // 块尾 `need_out` 的按位分布（cf..of）
    // ★ T1c：单指令宿主原语的站点数 —— **必须恒 0**（`lift_one` 已拆除）。保留字段是为了让
    //   "生成期后置条件"有一个可取数的对象：`emitBodies` 收尾若 >0 ⇒ 生成器 exit 1。
    //   ⛔ 不要重新给它加写者（A 部分已经把五类原子 RMW 改成 inline + C2 闸）。
    std::uint64_t lift_one_sites = 0;
    // ★ 2026-12-04：C2 原子闸的站点数（inline 的 `lock` / `xchg [mem]` 各一个闸）。
    //   只作读数（确定性计数）；判据在 `tests/atomic_inline.cpp` 的 IR 断言。
    std::uint64_t atomic_gate_sites = 0;
    // ★ 检查点 2 / D49：x87 抬进 IR 的读数（**生成期确定性计数**，⛔ 不是运行期埋点）
    //   `x87_inline_sites` = 发射成普通 LLVM 浮点指令 / 状态机的站点数；
    //   `x87_helper_sites` = 走 `@lift_x87_sem`（超越函数 + fprem/fscale/fxtract/fxam）的站点数。
    std::uint64_t x87_inline_sites = 0;
    std::uint64_t x87_helper_sites = 0;
    bool used_x87_sem = false;
    bool used_tick = false;       // 发过 `@lift_tick`（= call 路径；决定发不发 `declare`）
    // ★ 2026-12-09（P2a）：tick 的两种发射形状的站点数（生成期确定性读数）。
    //   `tick_inline_sites` = 发成 `load i64 / add i64 / store i64 %cpu.insns` 的站点数；
    //   `tick_call_sites`   = 发成 `call void @lift_tick(ptr %cpu, i32 N)` 的站点数。
    //   两者互斥（同一份产物里只会有一种形状）；`used_tick` 只由 call 路径置 true。
    std::uint64_t tick_inline_sites = 0;
    std::uint64_t tick_call_sites = 0;
    // ★ P2a（单函数 D-ABI 原型）：被切的那个 component root（0 = 关）。
    //   `proto_dabi_wrapper_loads/stores` = `@g_<EA>` 出入口的 `%st` 访问条数（应为 10 / 10）；
    //   `proto_dabi_mode` 只让 `emitPrologue` 决定要不要发类型 / declare。
    bool proto_dabi_mode = false;
    // ★ P3.5 / v18：`--proto-dabi-skip-unsupported` 的覆盖读数（**生成期确定性计数**）。
    //   `proto_dabi_specialized` = 真的切成 D-ABI 体的根数（= 选中且形状支持的根）；
    //   `proto_dabi_skipped` = 选中但形状不支持、退回普通 thunk 的根，每项 `"0x<EA> <原因>"`，
    //   由 `emitModule*` 打**一次性**汇总（⛔ 不是周期性输出）。
    std::uint64_t proto_dabi_specialized = 0;
    std::vector<std::string> proto_dabi_skipped;
    // ★ T0（`--proto-dabi-probe`）：只分类、不发射的探针模式跑了几轮不动点（每轮重跑当前幸存候选）。
    //   只用于诊断读数；默认（不传探针旗标）恒 0，产物字节不变。
    std::uint64_t proto_dabi_probe_rounds = 0;
    // ★ T0：探针模式最后一轮仍留存的候选数（= D-eligible；⛔ 不是“已发 body”的 specialized）。
    //   默认 0；只有 `--proto-dabi-probe` 会填（由 `emitBodies` 的分类结果直接给出）。
    std::uint64_t proto_dabi_probe_eligible = 0;
    // ★ C1a（`--c1a-audit`；只诊断）：探针模式最后一轮的幸存候选 EA 集合
    //   （= eff_proto.proto_dabi_eas）。默认空；只由 `--proto-dabi-probe` / `--c1a-audit`
    //   路径填，供 C1a 的 selection-dependent 尾转移口径复算；⛔ 不改产物。
    std::set<std::uint32_t> proto_dabi_probe_survivors;
    std::uint64_t proto_dabi_wrapper_loads = 0;
    std::uint64_t proto_dabi_wrapper_stores = 0;
    bool used_note_write = false;
    bool used_ctpop = false;
    bool used_cttz = false;
    bool used_ctlz = false;
    // ★ 2026-11-15（本轮：`lift_one` 调用点 → 0）：停机原语 `@lift_stop` 的站点数
    //   （`Hlt/Int3/Int/Other/Invalid` + `Div/Idiv` 的 `#DE`）。`used_lift_stop` 决定发不发 `declare`。
    bool used_lift_stop = false;
    std::uint64_t lift_stop_sites = 0;
    // ★ 同轮：MMX/SSE / 串操作 / 乘除 的内联站点数（生成期确定性读数）
    std::uint64_t packed_sites = 0;
    std::uint64_t sse_sites = 0;
    std::uint64_t string_sites = 0;
    // ★ `rep movs*` / `rep stos*` 发**闸门快路径探针**（`@lift_rep_bulk`）的站点数。
    //   `used_rep_bulk` 决定发不发 `declare`；逐元素 IR 仍在（闸门拒绝时唯一的那条路）。
    //   ⚠ 这是"发过探针的站点数"，⛔ 不是"命中快路径的条数"（后者只有运行期 `rep_bulk_hits` 能说）。
    std::uint64_t rep_bulk_sites = 0;
    bool used_rep_bulk = false;
    // ★ P2b-5：闭包里走 `@lift_proto_rep_bulk`（canonical ↔ cpu 各 40 B）的站点数。
    //   `used_rep_bulk` 对闭包**不置位**（不发 `@lift_rep_bulk` 的 declare）；两者互斥。
    std::uint64_t proto_dabi_rep_sites = 0;
    // ★ AOT v13 / S1b（REQ-01M9R2K5NYTBZAGJEP1G009TA1）：D 体里走 `%ShimOut` 薄壳的**站点数**
    //   （= `structure_.shim_shell_slots` 命中的 `call [IAT 槽]` 站点；生成期确定性计数）。
    //   只进报告 / `[shim-shell]` 读数；⛔ 空清单时恒 0（产物逐字节不变）。
    std::uint64_t proto_dabi_shim_shell_sites = 0;
    // ★ 2026-12-14（S1）：D 体 HANDOFF 的**生成期站点计数**，按 `HandoffKind` 分桶（一次 run 一次性
    //   汇总，⛔ 不是运行期埋点；默认 OFF 档恒 0 / 一行都不打）。运行期动态量在 `ProtoDabiStats`。
    std::uint64_t proto_dabi_handoff_sites[kHandoffKindCount] = {0, 0, 0, 0, 0, 0, 0};
    // ★ 2026-12-14（S2）：D 体静态跨分量 `jmp`/`jcc`/fallthrough 的**生成期站点读数**。
    //   `candidates_*` = 资格判定为可转的 D-root / 非 root 站点（**按当前 IR 重算**；SCC 图边数）；
    //   `droot_*` / `uref_*` = 实际发成真转移的站点（转化）；`skipped_cycle_*` = 环闸口保留 HANDOFF；
    //   `cycle_gate_sites` = 环闸口集合大小（后置条件：`skipped_cycle_sites == cycle_gate_sites`）；
    //   `cycle_sccs` / `cycle_nodes` = 当前 IR 的 D-root 转移图上非平凡 SCC 数 / 环节点数。
    //   分桶 = `jcc`（`emitJcc` 的非本地臂）与 `inline`（`emitEdge` / `Op::Jmp` 的静态出口）。
    bool proto_tail_mode = false;
    std::uint64_t proto_tail_candidates_droot = 0;
    std::uint64_t proto_tail_candidates_droot_jcc = 0;
    std::uint64_t proto_tail_candidates_droot_inline = 0;
    std::uint64_t proto_tail_candidates_uref = 0;
    std::uint64_t proto_tail_candidates_uref_jcc = 0;
    std::uint64_t proto_tail_candidates_uref_inline = 0;
    std::uint64_t proto_tail_droot_sites = 0;
    std::uint64_t proto_tail_droot_jcc = 0;
    std::uint64_t proto_tail_droot_inline = 0;
    std::uint64_t proto_tail_uref_sites = 0;
    std::uint64_t proto_tail_uref_jcc = 0;
    std::uint64_t proto_tail_uref_inline = 0;
    std::uint64_t proto_tail_skipped_cycle_sites = 0;
    std::uint64_t proto_tail_skipped_cycle_jcc = 0;
    std::uint64_t proto_tail_skipped_cycle_inline = 0;
    std::uint64_t proto_tail_cycle_gate_sites = 0;
    std::uint64_t proto_tail_cycle_sccs = 0;
    std::uint64_t proto_tail_cycle_nodes = 0;
    // ★ 构建期库内建（v1：`_memcpy`）的站点数。`used_intrinsic_memcpy` 决定发不发
    //   `llvm.memmove` 的 `declare`；每个带内建表的单元根入口 = 1 个站点（一次 `llvm.memmove`）。
    std::uint64_t intrinsic_memcpy_sites = 0;
    bool used_intrinsic_memcpy = false;
    std::uint64_t imul_sites = 0;
    std::uint64_t div_sites = 0;
    std::uint64_t rotate_sites = 0;
    std::uint64_t shxd_sites = 0;
    std::uint64_t cmpxchg_sites = 0;
    bool used_ldexp = false;
    bool used_ctlz64 = false;
    // ★ S7（D53）读数：**按 `.ll` 里实际发射的站点**分类（⛔ 不是估值）。口径见 `lift_struct.h`。
    //   ret：在可结构化单元里 ⇒ 宿主 `ret`（返回给宿主调用者）；否则 ⇒ 回派发器（`ret i32`）。
    std::uint64_t s7_ret_host = 0;
    std::uint64_t s7_ret_dispatch = 0;
    std::uint64_t s7_call_host = 0;       // 静态目标 + 可结构化 caller/callee ⇒ 宿主 `call`
    std::uint64_t s7_call_lift_dyn = 0;   // 间接 `call reg/mem` ⇒ `lift_dyn`（**普通 call**：返回值被 resume 判据使用）
    // ★ B2′（2026-11-29）：`call [IAT 槽]` 命中 `GenStructure::import_slots` ⇒
    //   `%r = call i32 @lift_shim_import(i32 <idx>, i32 <slot_ea>, ptr %cpu)`（**普通 call**）。
    //   ⛔ 与 `s7_call_lift_dyn` 互斥：命中就不发 `lift_dyn`，也不读槽（少 3 条 IR 语句 + 一次 load）。
    //   ★ P1b（2026-12-09）：helper 不再收 `%st` —— 下面四条 call 形状都只剩 `ptr %cpu`。
    std::uint64_t s7_call_import = 0;
    // ★ A（2026-11-30）：寄存器来源的导入直呼 —— `mov r32,[槽]` + `call r` 命中站点表 ⇒
    //   `%r = call i32 @lift_shim_reg(i32 <idx>, i32 <slot_ea>, i32 <regv>, ptr %cpu)`。
    //   ⛔ 与 `s7_call_import` **分开计数 / 分开打印**（两条机制、两个回退面）。
    std::uint64_t s7_call_import_reg = 0;
    // ★ direct-clock（2026-11-30）：`clock_direct_sites` 命中 ⇒
    //   `%r = call i32 @lift_clock_ms_direct(i32 <idx>, i32 <slot_ea>, i32 <regv>, ptr %cpu)`。
    //   ⛔ 与 `s7_call_import_reg` **分开计数 / 分开打印**（两条机制、两个回退面）；命中 direct 时
    //   不再走 `@lift_shim_reg`，所以两者之和 = A 的总站点数（今天 481）。
    std::uint64_t s7_call_clock_direct = 0;
    // ★ Peek direct（2026-11-30）：`peek_direct_imports` 命中的**绝对槽**站点 ⇒
    //   `%r = call i32 @lift_peek_direct(i32 <idx>, i32 <slot_ea>, ptr %cpu)`。
    //   ⛔ 与 `s7_call_import` **分开计数 / 分开打印**（两条机制、两个回退面）；命中时不再走
    //   `@lift_shim_import`。
    std::uint64_t s7_call_peek_direct = 0;
    std::uint64_t s7_call_shim = 0;       // 目标 = shim 桩 ⇒ 保持今天的 `ret i32`（派发）
    std::uint64_t s7_call_dispatch = 0;   // 其余 ⇒ 保持今天的 `ret i32`（派发）
    std::uint64_t s7_jmp_tail = 0;        // 跨单元 `jmp` + 目标可结构化 ⇒ 尾调用
    std::uint64_t s7_jmp_lift_dyn = 0;    // 间接 `jmp` ⇒ `lift_dyn` 尾调用
    std::uint64_t s7_jmp_dispatch = 0;    // 跨单元 `jmp` + 目标不可结构化 ⇒ `ret i32`
    // ★ P0：跳表 devirt 的生成期读数（**按 `.ll` 里实际发射的站点**计；⛔ 不是估值）。
    //   `jmptab_devirt_sites` = 发成函数内 `switch` 的间接 `jmp` 站点数；
    //   `jmptab_devirt_cases` = 这些 `switch` 的 case 总数；
    //   `jmptab_devirt_fallback` = 有 devirt 结论但因"case 块不在本分量"整站回退 `lift_dyn` 的站点数。
    std::uint64_t jmptab_devirt_sites = 0;
    std::uint64_t jmptab_devirt_cases = 0;
    std::uint64_t jmptab_devirt_fallback = 0;
    // ★ D2（2026-11-24）：跨单元 `jcc` 的**臂** ⇒ 尾巴调用（与静态 `jmp` 同一形态 / 同一判据）。
    //   一个 `jcc` 可能给两个臂各发一个尾巴块 ⇒ 这个数按**臂**计，⛔ 不是按 jcc 计。
    std::uint64_t s7_jcc_tail = 0;
    std::uint64_t s7_tail_calls = 0;      // 所有**真** `tail call` 站点（jmp 尾调用 + 间接 jmp 的 lift_dyn）
    // ★ `--resume-tail`（CMake `LIFT_AOT_RESUME_TAIL`，缺省 OFF）的生成期确定性读数：
    //   `resume_tail_sites` = `emitCallReturnCheck` 的 else 分支里真的发成"对已知 owner 的
    //   `tail call` + `ret i32 %r`"的站点数；其余分项 = 每个**被跳过**的站点只落进一个桶
    //   （判据见 `FnEmit::emitCallReturnCheck`）。`resume_tail_mode` 决定 `.ll` 头行打不打
    //   这一段 —— OFF 档恒 false ⇒ 头行一个字节都不多。
    bool resume_tail_mode = false;
    std::uint64_t resume_tail_sites = 0;
    std::uint64_t resume_tail_skipped_owner = 0;      // owner 已结构化不了（structuredRoot(owner)==false）
    std::uint64_t resume_tail_skipped_caller = 0;     // 本单元不可结构化（selfStructured()==false）
    std::uint64_t resume_tail_skipped_hook = 0;       // resume 是宿主语义钩子 EA
    std::uint64_t resume_tail_skipped_dropped = 0;    // resume 是被丢弃的派生 leader
    std::uint64_t resume_tail_skipped_intrinsic = 0;  // resume 是 intrinsic 根
    std::uint64_t resume_tail_skipped_shim = 0;       // resume 落在 shim 桩页
    std::uint64_t resume_tail_skipped_noowner = 0;    // resume 不是入口 EA / 查不到 owner
    // ★ `--edge-tail`（CMake `LIFT_AOT_EDGE_TAIL`，缺省 OFF）的生成期确定性读数：
    //   `edge_tail_sites` = `FnEmit::emitEdge` 的 `ret i32 <EA>` 分支里真的发成"对已知 owner 的
    //   `tail call` + `ret i32 %r`"的站点数；其余分项 = 每个**被跳过**的站点只落进一个桶
    //   （判据与 `tailCallEdge` 同一套）。`edge_tail_mode` 决定 `.ll` 头行打不打这一段 ——
    //   OFF 档恒 false ⇒ 头行一个字节都不多。
    bool edge_tail_mode = false;
    std::uint64_t edge_tail_sites = 0;
    std::uint64_t edge_tail_skipped_owner = 0;      // owner 不可结构化（structuredRoot(owner)==false）
    std::uint64_t edge_tail_skipped_caller = 0;     // 本单元不可结构化（selfStructured()==false）
    std::uint64_t edge_tail_skipped_hook = 0;       // 目标是宿主语义钩子 EA
    std::uint64_t edge_tail_skipped_dropped = 0;    // 目标是被丢弃的派生 leader
    std::uint64_t edge_tail_skipped_intrinsic = 0;  // 目标是 intrinsic 根
    std::uint64_t edge_tail_skipped_shim = 0;       // 目标落在 shim 桩页
    std::uint64_t edge_tail_skipped_noowner = 0;    // 目标不是入口 EA / 查不到 owner
    // ★ `--host-call-nonstruct`（CMake `LIFT_AOT_HOST_CALL_NONSTRUCT`，缺省 OFF）的生成期确定性读数：
    //   `host_call_nonstruct_sites` = `FnEmit::emitCall` 的静态目标分支里**因为本开关**才发成宿主
    //   `call` 的站点数（= caller 非结构化，但 shim/钩子/owner/callee 结构条件全部通过）。
    //   `host_call_nonstruct_mode` 决定 `.ll` 头行打不打这一段 —— OFF 档恒 false ⇒ 头行一个字节都不多。
    //   ⛔ 只作读数：判据在发射点，`[S7 criteria]` 的分析行不读这个开关。
    bool host_call_nonstruct_mode = false;
    std::uint64_t host_call_nonstruct_sites = 0;
    // ★ 脚本派发点注入的宿主钩子（`aot_hook_ea.h` 的 3 个 EA）：本数按**站点**计（应为 3）。
    std::uint64_t s7_instr_hook_sites = 0;
    // ★ 插件私有 opcode `0x3F2` 的一次性安装点（`GenStructure::plugin_init_eas`）：按 `.ll` 里
    //   **实际发射**的 `call void @lift_plugin_opcode_init(ptr %cpu)` 计（产品闭包应 = 1）。
    //   `used_plugin_init` 决定发不发 `declare void @lift_plugin_opcode_init(ptr)`。
    std::uint64_t plugin_init_sites = 0;
    // ★ 宿主语义钩子（`GenStructure::host_hook_eas`）：按 `.ll` 里**实际发射**的
    //   `call void @lift_host_hook(i32 <id>, ptr %cpu)` 计（产品闭包应 = 2：recovery + skip-logo）。
    //   `used_host_hook` 决定发不发 `declare void @lift_host_hook(i32, ptr)`。
    std::uint64_t host_hook_sites = 0;
    bool used_host_hook = false;
    bool used_plugin_init = false;
    bool used_lift_dyn = false;
    bool used_instr_hook = false;
    bool used_lift_shim_import = false;  // ★ B2′：决定发不发 `declare i32 @lift_shim_import(i32, i32, ptr)`
    bool used_lift_shim_reg = false;     // ★ A：决定发不发 `declare i32 @lift_shim_reg(i32, i32, i32, ptr)`
    bool used_lift_clock_ms_direct = false;  // ★ direct-clock：决定发不发 `declare i32 @lift_clock_ms_direct(...)`
    bool used_lift_peek_direct = false;      // ★ Peek direct：决定发不发 `declare i32 @lift_peek_direct(...)`
};

// =====================================================================================
// ★ 本单：AOT `.ll` 里每个 `define i32 @lift_cc_*` 的**函数属性**（`"target-cpu"` /
//   `"target-features"`）—— 与运行库 TU 对齐的那一份。
//
//   为什么需要它（⛔ 不是"让 codegen 用上更多指令"）：
//   · `clang -###` 摊开看，`.ll` 输入与 C++ 输入的 codegen 参数**逐项相同**（同一 `-target-cpu`
//     + 同一串 feature）⇒ **codegen 早就一致**，差的只是**函数属性**这一层。
//   · LLVM 的 LTO 内联判据 `areInlineCompatible()` 比的是**函数属性**（callee 的 feature 必须是
//     caller 的子集）：C++ 前端会把 CPU 名写进每个函数的属性，而本生成器过去一条都不写
//     ⇒ 一侧缺属性 = 不相容 ⇒ `lift_tick` / `lift_note_write` 一条都内联不进 AOT。
//   · 给 `.ll` 的 driver 加 `-mcpu=...` **无效**（实测产物逐字节相同）：`-mcpu` 只影响 codegen，
//     ⛔ 不会给函数补属性。
//   · 补属性是 **codegen 中性** 的：手工把 C++ TU 的属性串注进 part00 后 `.obj` 与默认逐字节相同
//     （`.tmp/codegen/report.md`）⇒ 本单的判据就是"8 个 obj 的 sha256 逐一不变"。
//
//   ★ **取值唯一来源** = configure 期的 clang 探针（`CMakeLists.txt` 的 `ir_target_probe.c` →
//     `lift-gen --ir-target-cpu/--ir-target-features`）。⛔ 不写死 `apple-m1`：win 上是
//     `x86-64` + 空 feature 集，写死就等于把 mac 的裁决带进别处。
//   ★ **两者任一为空 ⇒ 输出必须逐字节等于今天**（默认构造的 POD 走的就是这条路）：
//     既有 C++ 测试 / `--check` / golden 夹具都直接调这些 API，⛔ 不能因为"顺手对齐一下"变字节。
struct GenIrTarget {
    std::string cpu;
    std::string features;
    // =================================================================================
    // ★ `--note-write`（CMake `LIFT_AOT_NOTE_WRITE`，**缺省 false**）：是否发射
    //   `lift_note_write`（opt-in 的 `LIFT_WATCH` guest 写观察；SMC 记账半边已于 2026-12-10 删除）。
    //   ⛔ 缺省**不发** —— Release / RelWithDebInfo 里它是纯税：
    //   而每个 guest store 之前都要为它做一次 `syncBeforeHostCall()`（= `flushTick() + flushRegs()`），
    //   默认关时那是一笔**纯税**。实测（2026-11-20 / win32 / shape=split8-O2-lto-abi，同一份闭包）：
    //   note 站点 39,644；关掉后 `.ll` 里 `store i32 … align 4`（`%st` 回写）202,937 → 187,604（−7.6%）、
    //   `call void @lift_tick` 107,827 → 74,375、AOT 可执行体 `__text` 15,126,710 → 12,760,422（−15.6%）。
    //   只在 debug / 诊断（`LIFT_WATCH` 观测 SMC）构建里打开。
    //   ★ false ⇒ **不发** `lift_note_write` call / `declare`、不置 `stats_->used_note_write`，
    //     也**不发** `syncBeforeHostCall()`（纯 guest store 不是宿主调用）。
    //   ★ true ⇒ 与今天逐字节一致（debug 诊断保留）。
    bool note_write = false;
    // =================================================================================
    // ★ `--tick-inline`（`lift-gen`，**CLI 缺省 false**；CMake 在 `NOT LIFT_AOT_HOST_DEPTH_GUARD`
    //   时显式传）：把 `flushTick()` 的发射从 `call void @lift_tick(ptr %cpu, i32 N)` 改成内联
    //   `load i64 / add i64 / store i64 %cpu + kInsns`（`src/core/x87_layout.h` 的常量，由
    //   `src/aot/lift_abi.cpp` 的 `static_assert` 钉住）。
    //   · 为什么不是编译宏：`add_custom_command` 的 COMMAND 不变时，改
    //     `LIFT_AOT_HOST_DEPTH_GUARD` 只重新 configure、**不保证**重新生成 `.ll` ⇒ 会出现
    //     "运行库 guard ON、`.ll` 还是内联形状"的静默 split-brain。flag 进命令行 ⇒ ninja 会重跑。
    //   · guard ON 的探针（`lift_abi.cpp` 的 `hostCallDepthProbe`）挂在 `@lift_tick` 里
    //     ⇒ guard ON 时 CMake **不传**本 flag，生成物继续走 call。
    //   · **false ⇒ tick 仍走 `call @lift_tick`**（既有测试 / 裸 `lift-gen` / `--check` 走的就是
    //     这条路；P1a 的 3 参 define / `%st` 派生与这个开关无关）。
    bool tick_inline = false;
    // ★ `--quiet`（CMake 的 AOT 生成命令带它）：只静音**非错误**的读数打印（`emitPrologue` 里
    //   `[S7 结构翻译]` / `[EFLAGS 活性]` 两条 stderr 汇总）。这两条读数**同一份内容**也写在 `.ll`
    //   头部注释里 ⇒ quiet 下不丢信息；⛔ 判据 / 产物字节一个都不动。缺省 false = 输出逐字不变。
    bool quiet = false;
    // =================================================================================
    // ★ `--gpr-live-flush`（`lift-gen`，**CLI 缺省 false**；CMake `LIFT_AOT_GPR_LIVE_FLUSH`，**缺省 OFF**）：
    //   ⛔ **保持 OFF**：它的 dropped / doing 裁决另案，不随 SSA / JOIN 翻默认。
    //   内部 `br` / `jcc` / 单元内 `jmp` 的块出口 `%st` 回填按**目标块的 GPR live_in** 过滤。
    //   live_in(B) 的 bit i = GPR i 的旧值在 B 的入口还活着（从 `comp_.blocks` 的 `Insn` 走
    //   use/def 不动点算；⛔ 不从 `.ll` 文本反推）。**不在** live_in 里的槽 ⇒ 前驱的 store 是死值。
    //   保守边界（§4 的 11 条）**一律仍全量回填**：component 入口 / 多入口 case / 宿主调用前 /
    //   两种 `ret i32` / 间接控制流 / SEH / shim 续延 / dropped / intrinsic 根 / 钩子 / shim 桩。
    //   ★ false ⇒ 产物与今天**逐字节相同**（所有 `flushRegs` 走缺省 mask = 0xFF）。
    //   ★ true 只允许少 `store i32 …, ptr %tN, align 4` 行：GEP / 临时编号 / `#0` / 头注释一律不动
    //     （守卫 `tests/lift_gpr_live_flush.cpp` 断言"删掉这些 store 行后 OFF/ON 逐字节相同"）。
    bool gpr_live_flush = false;
    // ★ `--gpr-live-stats`（**缺省 false**）：只算并打印 GPR 活性统计（每 component + 全量的
    //   可省 store 条数 / 按边类型分档 / 边界挡下的条数）。**不改一个字节 IR**（不打开回填过滤）。
    bool gpr_live_stats = false;
    // =================================================================================
    // ★ `--gpr-ssa`（`lift-gen`，**CLI 缺省 false**；CMake `LIFT_AOT_GPR_SSA`，**CMake 默认 ON**，2026-12-04 起）：
    //   CMake 的默认口径靠**它传 `--gpr-ssa`** 实现；CLI 裸跑（不传这个 flag）仍是 false。
    //   **region 内 SSA 第一级 —— 只做 load 侧**（父级裁决 2026-12-01；契约 =
    //   `docs/03-emulator/aot-region-ssa-design.md`）。边 P→Q 的 Q 有**恰好一个 guest 级前驱** P
    //   （内联子块的 `br` 先折回所属 guest 块）且不是派发入口 / 钩子 / dropped / shim / 不可达、
    //   P 没中途停机、`P.ea < Q.ea` ⇒ Q 的入口**不读 `%st`**，直接用 P 出口快照里的 SSA 值。
    //   ★ **flush / store 一条不动**：P 的块出口回填照发（快照里的值因此都是干净的），
    //     slot 8（EFLAGS）与 `%st` GEP 也照旧块内决定 ⇒ A 的风险面只有"seed 的支配性"一条。
    //   ★ false ⇒ **不算 preds/succs**、不发任何新 IR ⇒ 产物与今天**逐字节相同**（结构性）。
    bool gpr_ssa = false;
    // ★ `--gpr-ssa-stats`（**缺省 false**，**只 CLI、CMake 不传**）：只算并打印 region-SSA 的读数
    //   （free-edges / seed-blocks / would-skip-loads / deny 桶 / seed-lost + B 级 store 侧证据）。
    //   与发射共用同一份 `cacheFree`；`gpr_ssa=false` 时**不改一个字节 IR**（Gate 0 的入口）。
    bool gpr_ssa_stats = false;
    // ★ `--gpr-ssa-join-stats`（**缺省 false**，**只 CLI、CMake 不传**；region B 的 **Phase 0 影子档**）：
    //   只算并打印 "join/phi 能删多少块出口 `%st` store" 的读数：`would-skip-total` /
    //   `would-skip-over-s1`（扣掉 S1 本来就能删的）/ deny 桶 / 单前驱 vs join / 逐 slot。
    //   三个静态分析（`esc` / `avail` / 发射序 `pos`）的口径 = 独立复审
    //   `.tmp/regionb-review/review.md` 的修法（⛔ 不是 `analysis.md` 的原公式）。
    //   ★ 本阶段**只统计、不发射**：不发 phi、不改任何 store / mask ⇒ 8 份 `.ll` 必须逐字节不变。
    bool gpr_ssa_join_stats = false;
    // ★ `--gpr-ssa-join`（`lift-gen`，**CLI 缺省 false**；CMake `LIFT_AOT_GPR_SSA_JOIN`，**CMake 默认 ON**，
    //   2026-12-04 起；**硬依赖 `gpr_ssa`** —— 未给 `--gpr-ssa` ⇒ `lift-gen` exit 2）：
    //   **region B 的 Phase 1 = 单前驱 store 删除（不需要 phi）**。
    //   · 判据：块出口 flush 时，某 dirty 槽 s 的目标块**全部**只有唯一一个归一化 guest 级前驱
    //     （= 本块；复用 `cacheFreeCore` 的同一份 `preds_` 归一化）、`esc[P]` 没有 s、且读 s 的目标
    //     都拿得到值（`avail`）⇒ 这次 flush **抑制** s 的 `store` 行；join 一律 deny（Phase 1 不落 phi）。
    //   · 值不丢：目标块入口的 seed 复制前驱出口快照（快照在 flush **之前**取，携带 B 的抑制位），
    //     所以被删的 store 在目标块里仍可读；只有 `esc` 证明"没有下游观察点"时才允许删。
    //   · B ON 的 diff **只允许少 `store i32 …, ptr %tN` 行**：⛔ Phase 1 不新增任何行（不发 phi / 不补 load）。
    //   · OFF ⇒ 一个字节都不改（所有 B 分支）⇒ `S0` / `A` / `S1` 产物逐字节不变。
    bool gpr_ssa_join = false;
    // ★ P2a（单函数 D-ABI 原型，`lift-gen --proto-dabi <hex>`，**CLI 缺省 0 = 关**）：
    //   命中这个 component root 时，它的 body 改成
    //   `%GuestRet @g_<EA>(ptr %host, ptr %mem, i32 %ret_ea)` + 一个**同名的旧 ABI wrapper**
    //   （wrapper 仍 `i32(ptr %cpu, ptr %mem, i32 %ea)`，派发表 / `lift_dyn` 零改动）。
    //   ⇒ 其余所有 `lift_cc_*` 逐字节不变。生成期硬检查会拒绝"多 entry / 内部边 / guest call /
    //   shim / stop / 非 ret 收尾"的 component（它们需要 D↔old 桥，超出单函数原型）。
    std::uint32_t proto_dabi_ea = 0;
    // ★ P2b-2（小闭包）：`--proto-dabi` 可以给**逗号分隔的 root 集合**。集合非空时
    //   `proto_dabi_closure = true`：闭包函数用固定 9 槽 live-in/out（过渡 ABI），多 block 用 phi，
    //   直接 call 到集合内 root 走 D→D（`@g_<callee>_s` 直呼），其余 call / stop 走显式 D↔old 桥。
    //   ⛔ 单 EA 时仍是 v1 的最小 live-in/live-out 形态（42C74E 的读数不变）。
    std::set<std::uint32_t> proto_dabi_eas;
    bool proto_dabi_closure = false;
    // ★ P3.5（`--proto-dabi-skip-unsupported`；CMake `LIFT_AOT_PROTO_DABI_SKIP`，**缺省 false**）：
    //   被选中的 root 若形状不支持（SSE / shim 桩页块入口 / host hook 入口 /
    //   plugin-init 入口 / 非闭包的多 entry / 多 block / 非 `ret` 收尾 / intrinsic），
    //   **退回普通 thunk** 并记进覆盖报告 —— ⛔ 不再是整趟生成失败。
    //   false ⇒ 那些形状仍然 `fail()`（P2a / P2b 的既有语义与读数逐字不变）。
    bool proto_dabi_skip_unsupported = false;
    // ★ T0（`--proto-dabi-probe`；**只 CLI / 诊断**，缺省 false）：
    //   只跑 `--proto-dabi-skip-unsupported` 的**同一份** per-root 分类探针（`FnEmit(..., probe_mode=true)`），
    //   把结果（eligible / skip 原因 / 不动点轮数）交给 `lift-gen` 打诊断报告，**不发 body / support /
    //   prologue，不写 .ll / pin / table**，随后退出。
    //   false ⇒ `emitBodies` / `emitModule*` 的既有路径与产物**逐字节不变**（⛔ 不要把这里接成 CMake 产品选择）。
    bool proto_dabi_probe_only = false;
    // ★ C1b-2+3（2026-12-16）：**目标入口模式**（产品生成 = true；probe/audit = false）。
    //   目标模式下 `emitBodies` 把 eff `proto_dabi_eas` 覆盖为**全部非 U 例外 component roots**
    //   （policy 唯一来源）并强制 `proto_dabi_closure = true`；`--proto-dabi*` / selection 只作
    //   probe/audit 对照，⛔ 不再决定产品 D 集（C3 才删 flag）。缺省 false = 旧 U ABI 形状
    //   （直接调 API 的既有夹具 / probe 分类路径）。
    bool proto_dabi_target_mode = false;
    // ★ 2026-12-14（D 体静态跨分量转移 / S2）：**静态环闸口**的站点集合。键 =
    //   `(源块 EA << 32) | 目标 EA`（`emitProtoTailTransfer` 的站点键，见 `lift_gen_emit.cpp`）。
    //   `emitBodies` 在发射前按"跨分量 jmp/jcc/fallthrough 的 D-root 目标边"算一次 SCC；
    //   位于非平凡 SCC（或自环）内的边**保留 HANDOFF**（`HandoffKind::CycleKeep`）。
    //   空集 ⇒ 行为回到 S1（所有 D-root 站点都 HANDOFF）——仍是合法形状。
    std::set<std::uint64_t> proto_tail_cycle_sites;
    // ★ `--no-gpr-ssa-phi`（**只 CLI、CMake 不传**；缺省 **true**）：`--gpr-ssa-join` 从此表示
    //   **Phase 1 + Phase 2**（join 处发逐槽 `phi i32`、前驱块出口 store 可删）。给
    //   `--no-gpr-ssa-phi` ⇒ 退回 **Phase 1**（只删单前驱 store、join 一律 deny、不发 phi）：
    //   这样 Phase 1 的历史读数（`deleted=1,745` / `deny-join=12,700` / `deny-carry=1,159`）仍可复现。
    //   ★ 判据（父级裁决）：`allow_phi = gpr_ssa_join && gpr_ssa_phi` —— 只在 phi 打开时启用：
    //     ① `computeGprLiveness` 的 `free`（删 `allTargetsSinglePred` 前置 + 用 `phiable`）；
    //     ② phi 的入口/出口缓存**下近似**模型（`entry|def`，见 computeGprLiveness 里 `entry_g`）；
    //     ③ `joinExitSkipMask`（join 从"提前 deny"降级为"free 归因"）与 `emitJoinPhi`。
    //     phi 关时上述全走 Phase 1 的旧路径 ⇒ 与 HEAD 逐字节相同（`--no-gpr-ssa-phi` 的硬门）。
    //   ★ 缺省 false = **API 缺省关**（⛔ 不代表 CLI 缺省）：直接 `emitModule` 的调用方必须显式打开；
    //     `lift-gen` 的 CLI 缺省是 ON（只有 `--no-gpr-ssa-phi` 能关）。
    bool gpr_ssa_phi = false;
    // 两个都非空才发属性（见上：任一为空 ⇒ 今天的字节）。
    bool empty() const { return cpu.empty() || features.empty(); }
};

// 把分区结果整份吐成 LLVM IR 文本（单模块）。
// `entry_set` = 全部分量根 ∪ 全部 resume EA（决定"目标是不是入口 EA ⇒ ret i32"）。
// `dropped_blocks` = 被丢弃的派生 leader（D10 P3）：它们**没有块**，所以任何指向它们的边
//   一律发 `ret i32 <EA>`（交回 trampoline ⇒ 解释器裁决），⛔ 不发 `br`（那会指向不存在的标签）。
// `closure` = 静态调用闭包的读数（D14），只写进 `.ll` 头部注释。
// 返回 false 只表示生成器内部不一致（不是 guest 代码的问题）。
bool emitModule(const std::vector<GenComponent>& components,
                const std::set<std::uint32_t>& entry_set,
                const std::set<std::uint32_t>& dropped_blocks, const GenClosureStats& closure,
                const GenStructure& structure, std::string* out, GenEmitStats* stats,
                std::vector<GenUnsupported>* unsupported,
                const GenIrTarget& ir_target = GenIrTarget{});

// ★ 拆分输出（`lift-gen --split N`）：**全局分析一次**，只把"输出"按分量分桶。
//   红线的机械形态（design.md §3.2-3）：`entry_owner` / `block_flags` / `structure.structured_roots`
//   全部由**全集**算一次，且走的是与 `emitModule` **同一个** `emitBodies`（⛔ 不许每份重算 ——
//   按份重算会让跨份 `call` 静默退化成 `ret i32`、并改变 flags 物化）。
//   `parts[i]` = 第 i 份的完整 `.ll` 文本（头部注释 + `declare` + 该份 body）；
//   `part_roots[i]` = 该份里的分量根（升序；各份两两不交、并集 = 全部根）。
//   分桶规则（确定性）：
//     · OFF / split=1 / 实际 selected=0：按分量根 EA 升序、贪心填到 `Σbody/N`（旧形状，字节不变）；
//     · split>1 且实际 selected 非空：support 块与首个选中分量固定 part0，其余按 (chunk 大小降序,
//       root EA 升序) 做 LPT（最小负载 / 最小桶号）；跨份引用走 per-part declare。
//   `split == 1` ⇒ `parts[0]` 与 `emitModule` 的 `out` **逐字节相同**（同一份实现拼出来的）。
bool emitModuleSplit(const std::vector<GenComponent>& components,
                     const std::set<std::uint32_t>& entry_set,
                     const std::set<std::uint32_t>& dropped_blocks, const GenClosureStats& closure,
                     const GenStructure& structure, std::size_t split, GenEmitStats* stats,
                     std::vector<GenUnsupported>* unsupported, std::vector<std::string>* parts,
                     std::vector<std::vector<std::uint32_t>>* part_roots,
                     const GenIrTarget& ir_target = GenIrTarget{});

}  // namespace aot
}  // namespace lift
