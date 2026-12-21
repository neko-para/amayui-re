# S2c-r2 设计：目标优先的间接调用签名

日期：2026-12-21（Asia/Shanghai）。范围：`decisions.md` §24（S2c 合同）、§25（目标解析边界）、§26
（S2c 修复轮已收口）、§27（S2c-r2 范围）。依据：`indirect-target-resolution-census.md`、
`target-resolution-census/sites.tsv`（4,325 行）、`common.py` / `resolve.py` 的参考口径、当前
`apps/age-engine/src/codegen/emit/{emit.h,lower.cpp,render.cpp,tables.cpp}`、驱动
`tests/body_emit_gen.cpp`、守卫 `tests/body_emit_guard.cpp`、`.tmp/age-abi-all/` 的三份 ABI 输入、
语料 `.lst` 与 PE。

**本文只出设计，不改产品代码、不改 ABI/数据/语料/解码器、不 commit。** 文中的计数是设计期读数
（基准 = 修复后的 `generated/` + 普查 `sites.tsv`），用于验收预期；最终数字以
`s2c-r2-report.md` 的重生成读数为准。

## rev2（2026-12-21）：按设计复审 + §29 修订

本版按 `s2c-r2-design-review.md` 的 P0/P1（及接受的 P2）与 `decisions.md` §29 原地修订；§28 已裁事项
（F=A、所有 call kill、组 ABI 门不额外要求 `abi_source=auto`、4 status、Multi 不后备、冲突只对后备、
override 优先）在正文中改为“已裁定”，不再作为待确认项。

改动摘要：

1. **worklist 固定点（§2.3/§2.7/§8/§9）**：删除 64/256 硬上限；定义有限格
   `⊥ < 具体值 < Multi < Unknown`（每寄存器高度 ≤3、块状态 ≤18），worklist 入队/相等停止；
   防御上界按 `18 × 块数` 推导；超限把可解析形态（r32 / `m_abs32`）统一置 `Unresolved` 并计数/报告，
   `m_mem32` / `m_ebp32` 保持 `NotAttempted`。增加 `EmitOptions.target_worklist_update_limit`
   仅作守卫/诊断的故障注入口（默认 0 = 按格推导），补 >64 块/长循环与故障映射守卫/变异。
2. **`__noreturn` 等属性（§3.4/§3.5/§4.6）**：只认
   `__stdcall`/`__cdecl`/`__fastcall`/`__thiscall`/`__vectorcall`；其它 `__*` 是属性、忽略。
   §29.1 覆盖口径：PE import 310；`.lst` import FP 形注释 **290**、`no_prototype` **20**；
   B **171 槽 / 1,789 点全部有注释**；`ok` **169 槽 / 1,720 点**（`ExitProcess` 1 点转 auto，签名
   无 ecx）；B auto **1,488**、manual **301**；全量 auto **3,652** / manual **673**；
   `indirect_target_abi_unavailable` **70**；`incompatible` **8,401**。`wsprintfA` (67) /
   `SetFilePointerEx` (2) 仍不可用。旧的 287/23/168/1,719/1,487/674/8,402 等数字全部作废。
3. **原型解析（§3.3/§3.4）**：`()` = 0 个固定参数（`(void)` 也 0）；畸形空段（`(int,)`、
   `(int,,)`）→ `parse_error`；声明名提取；多 token 类型按 token 序列归一化，已知宽/聚合 token
   在按值类型中任意出现即拒，未知 typedef 按 4 字节并在报告写明局限；返回类型本轮不建模。
   TSV 严格排序/唯一、`# age-import-contracts v1`/`# pe_sha256`/`# lst_sha256`、严格 10 列、
   `status=ok` 跨字段不变量、非 ok 占位、name/ordinal 声明名一致性、缺行 `NotProvided`、
   `label_mismatch` 身份类最高优先级、所有违规 exit 2。
4. **目标形参可用性（§4.4）**：改为“最近写者”谓词。可用写 = 同块、visible、非 manual、非 structural
   （`structural_noop` 自移动不写）；ecx/edx/ebx/esi/edi 的最近写者含可见/隐藏/structural 非 noop/
   manual 写，**call 不算写者**；eax 的最近写者还含任何先前 direct/indirect call（生成代码
   `eax = ...`）；隐藏写阻断入口继承；更早块的写不作证据；`cdq/mul/div` 等隐藏写阻断继承。
5. **不可达/固定点失败（§2.3/§2.4/§4.6/§8）**：target index 启用时，不可达块/固定点失败的可解析
   形态一律 `Unresolved`（后备）；只有 `m_mem32` / `m_ebp32` / index 禁用是 `NotAttempted`。计数/报告。
6. **发射期 snapshot 降级（§4.3/§7.2/§8）**：auto 计划（target 或 fallback）消费全部 pending；
   snapshot 失败回写 plan（status/reason/detail/live）、补 `IncompatibleCall(kind=indirect_call)`、
   同步 record/manual/incompatible；pending 记账不变（都清空）。override 选中 push 不可物化 →
   `override_errors` → 驱动 exit 2，不静默降级。补“两个间接调用，第一个降级、第二个仍检查”的级联守卫。
7. **`abs_slots` / 写失效 / IAT 初值（§2.5/§3.1/§11）**：只取**非可执行** raw-backed section；
   可执行段槽 → `Unresolved`；校验 raw 边界/4 字节对齐；整函数绝对写失效含调用之后与部分宽度重叠；
   IAT 的 PE 初值是 hint/name RVA（不是 thunk 入口/可调用 EA）；thunk 入口来自
   `EmitIndex.imports`（本语料 329 个 group 入口）；IAT 排除出 `abs_slots`。
8. **note / stdout / 脚本（§6.2/§6.4/§7.3/§10）**：写死字段顺序
   `src; target; abi[; extra_ignored]` + ` | ` 旧 detail；`extra_ignored` 按
   `ecx,edx,eax,ebx,esi,edi`；args mismatch 的 `abi=` 写目标 ABI 来源；form/read-plan 失败
   `target=` 取值按目标解析结果；dll/name 中 `;`/`|`/`%` 采用百分号转义；target 已知分支只用新
   reason，旧 ambiguous 文本只出现在后备。新 stdout 计数只在 target index 启用时输出；
   `regenerate.sh` 定义 `[overrides|-] [contracts|-] [outdir]` 双模式，S2c 对照写独立目录。
9. **fail-closed/守卫（§2.7/§8/§9）**：`EmitInput.index == nullptr` 且 target index 非空时不解引用、
   不崩，group/thunk 查询失败走 `Unresolved`，import 身份仍只由 target index 决定；自移动
   `structural_noop` 不 kill；补间接 call kill、写后/部分宽度、manual 写、不可达、TSV 排序/跨字段/
   名称、snapshot 级联、worklist 上限、`()`、自移动、`index==nullptr` 等守卫；M2 拆 direct/indirect，
   M5 拆 varargs/no_proto 与 ordinal，M8/M9/M10 补 worklist/写失效/manual 写排除。
10. **文本对齐 §28/§29**：删除 F=B/C 可选口径、组 ABI 门 `abi_source=auto` 待裁、call kill 待确认、
    第 5 个 status、`1,721/1,719` 旧覆盖等已裁/已过时表述；§28.1–§28.8 与 §29.1–§29.16 的结论
    在 §5.2/§11 标为已裁定/已否决。

## 0. 摘要

1. **目标解析只做有限传播**：六个值寄存器上的常量 / 函数 EA / 寄存器复制 / `[abs]` 绝对槽读，
   同一函数内前向数据流 + `build_blocks` 前驱合并 + 循环定点。`[ebp+off]`、`[reg+disp]`、
   对象/vtable/points-to/表索引/跨函数传播**全部不做**。目标解析**只决定签名 ABI**，不改写目标表达式、
   不改变量模型、不改生成代码的寄存器直译口径。
2. **Import 身份来自 PE import 表**（`PeImage::imports` 的 `slot_ea` / `dll_name` / `key`），
   **签名来自 `.lst` 的 IAT 槽原型注释**，先做成冻结 TSV + 可复现生成脚本，由驱动作为新输入读入。
   只接受已知调用约定为 `__stdcall`、无变参、宽度可确定为 ≤32 位、参数个数 ≤16 的原型；
   `__noreturn` 等非约定属性忽略；其余（`wsprintfA`、`SetFilePointerEx` 的 64 位按值参数、解析失败、
   非 stdcall）→ manual / override。§29.1 覆盖：B 171 槽/1,789 点全部有原型注释，`ok` 169 槽/1,720 点；
   `ExitProcess`（`__stdcall __noreturn`）按 1 个栈参、无 ecx 的契约处理。
3. **目标 ABI 优先**：目标解析为组内函数且 ABI 可用 → 5,550 组 ABI；解析为 import 且有可用契约 →
   import 契约；解析到但 ABI 不可用 → manual。调用点实参只做一致性检查：栈参个数 == 可靠 pending 数；
   目标要求的寄存器形参按“最近写者”谓词判可用（§4.4）；**目标不取的寄存器多余写忽略**。
   目标合并出多个不同具体值 → `MultipleCandidates` manual_ambiguous（不当作待推断）；目标为
   Unknown（E/F 的未解析）仍走后备（§28.1 已裁定 A）。
4. **后备不变**：目标未解析（E/F）→ 现有 R-A+ 调用点推断（含 P0 修复后的 lost 传播）；override
   仍覆盖任意点且优先；`call_indirect<Fn>` 形态、`support.hpp`、15 列输出合同不变。
5. **预计收益**（设计期读数）：`auto_inferred` 2,377 → 3,652；manual 1,948 → 673；其中 B 类
   1,789 点里 1,488 点可自动、301 点 manual；A 类 2 点里 1 点自动、1 点因目标 ABI 不可用而 manual；
   E 2,427 点与 F 107 点的后备行为不变。
6. **已裁定事项**：§28.1 F=A；§28.2 所有 call kill；§28.3 组 ABI 门不额外要求 `abi_source=auto`；
   §28.4 4 status / 15 列 / note 前缀；§28.5 + §29.1 import 覆盖；§28.6 worklist；§28.7 Multi；
   §28.8 后备/override/冲突；§29.1–§29.16 的 P0/P1 修正。**本轮没有阻塞方向的待裁点**；
   明确后置/不做项见 §11.13/§11.16（import 级 override、返回类型建模、未知 typedef 宽度表、稀疏
   `abs_slots` 等）。

---

## 1. 合同与不变量

- **不做**：points-to、对象/类布局、vtable/类型、SSA/值重命名、完整数据流、跨函数传播、表索引解析、
  对象内槽解析。目标解析的抽象域只有六个值寄存器 + 绝对槽读（§2）。
- **不删调用点推断**：目标未解析时保留现有 R-A+ 全部规则与 P0 修复后的 lost 传播。
- **不改调用点证据口径**（§27.6）：`visible_reg_written_in_block`、`push_is_save_like`、块首/join
  现有推断规则在**后备**原样保留；只有**目标解析内部**使用 call kill；目标已知时的形参可用性用
  §4.4 的“最近写者”谓词（新检查，不改后备规则）；“目标不取的寄存器多余写忽略”只在目标 ABI
  已知时生效。
- **目标表达式不变**：`call(r32)` 仍生成 `rt::call_indirect<Fn>(<寄存器>, ...)`；
  `call(m_abs32)` 仍生成 `rt::call_indirect<Fn>(rt::rd32(<slot>), ...)`。目标解析**不**把目标替换成
  `rt::shim_<slot>`、常量或 `rt::rd32(<slot>)`，不查 EA 静态目标，无运行时校验。
- **不改 5,550 组 ABI**：import 契约不进 `manifest.tsv`、不进 `EmitIndex.abis`；只作为新的
  `EmitTargetIndex.imports` 输入。direct call 继续走现有 `EmitImportThunk` / import shim 路径，
  契约只服务间接调用。
- **输出合同**：`indirect_calls.tsv` 仍 **15 列**，列名/顺序不变；`IndirectStatus` 4 个值不变
  （方案见 §6.2）；`manual.tsv` / `incompatible.tsv` 增加 2 个 reason；`support.hpp` 不变；
  输出文件仍 22 件。
- **新增输入**：`.tmp/age-abi-all/import-contracts.tsv`（冻结 TSV）+
  `.tmp/age-abi-all/build_import_contracts.py`（只读 `.lst`/PE 的生成/校验脚本）。不修改 PE / `.lst` /
  三份组 ABI 输入。
- **总开关**：驱动新增第 8 个位置参数 `[import-contracts.tsv|-]`。省略或 `-` 时 **`target_index` 为
  null，行为回到 S2c（22 件逐字节兼容，且不打印新 stdout 计数）**；提供时启用目标优先。
  `regenerate.sh` 默认传冻结 TSV；其参数为 `[overrides|-] [contracts|-] [outdir]`，S2c 对照必须
  传独立 outdir（§7.3/§10）。

---

## 2. 有限目标解析

### 2.1 抽象域与格

只在六个值寄存器（eax/ecx/edx/ebx/esi/edi）上跟踪：

```
Value =
  ⊥            // 没有路径（块级不可达/未处理）
  Unknown      // 未知（top）
  Const(u32)   // 32 位立即数，或 lea 得到的地址常量
  AbsSlot(u32) // 绝对槽 slot 的 4 字节内容（不是 slot 地址）
  Multi        // 合并出不同具体值（只记“目标不唯一”的标记，不保留候选集）

State = { valid: bool, regs: Value × 6 }   // valid=false 即 ⊥
```

`Multi` 只表示“目标候选不唯一”，**不**进入 R-A+ 后备；在间接调用点它产生
`MultipleCandidates` → `manual_ambiguous`（reason `indirect_target_ambiguous`）。它不表示
points-to/对象/表索引；只是同一个寄存器在两条路径上合并出不同常量/绝对槽值。

- `AbsSlot(slot)` 表示“读 `[slot]` 得到的值”，因此 `mov reg, [iat_slot]` 得到的是
  `AbsSlot(iat_slot)`，在目标解析时按 import 身份处理；**不**把 `Const(iat_slot)`（slot 的地址）
  误当成 import。
- `Const(u32)` 既可来自 `mov reg, imm32`，也可来自 `lea reg, [abs]`。目标解析时只把它当作可能的
  代码 EA；是不是代码由组索引/代码段范围判定。
- `Unknown` 表示“可能是任意值”；`⊥` 表示“没有前驱/不可达”。二者不能混用。
- 不跟踪 esp/ebp、不跟踪帧槽、不跟踪内存内容（除 `[abs]` 的静态初值），不跟踪栈 push/pop 的值。

### 2.2 传输规则（块内逐指令）

对每个已解码指令 `i`：

| 指令形态 | 寄存器结果 |
|---|---|
| `mov r32, imm32` | `r = Const(imm)` |
| `mov r32, r32'`（两者均 Gpr32、有效宽度 32） | `r = r'` |
| `mov r32, [abs32]`（无 base/index、地址宽 32、非 FS/GS、访问宽度 32） | `r = AbsSlot(abs_ea)` |
| `lea r32, [abs32]`（同上无 base/index、地址宽 32、非 FS/GS） | `r = Const(abs_ea)` |
| `call`（direct **或** indirect） | **在记录完间接调用目标之后**：eax/ecx/edx = Unknown；ebx/esi/edi 不变（标准 ABI，§27.2） |
| `pop r`、`xchg`、`cdq/mul/div`、`movzx` 等其他写寄存器指令 | 按 `DecodedInsn::gpr_write_mask`（含隐藏写）置 Unknown |
| 任何不写寄存器的指令（含 push、flag 指令、内存写、jmp/jcc） | 状态不变（内存写只影响 §2.5 的失效集合） |

补充规则：

- **只对“会真正降低”的指令做特殊传输**：`states_[i].structural == false` 且
  `states_[i].manual_pre == false`。结构指令/manual 指令只做“写寄存器 → Unknown”的保守 kill；
  manual 指令的值结果不可信（不会按 `mov` 传播）。特殊传输覆盖该指令的目的寄存器；同一指令的
  其他写寄存器（如 `mul` 的 edx、`cdq` 的 edx）仍按 `gpr_write_mask` kill（`call` 显式 kill
  eax/ecx/edx）。
- **`structural_noop` 不 kill**：`is_self_mov_noop_insn` / `is_self_lea_noop_insn` 标记的自移动
  （`mov reg,reg`、`lea reg,[reg]`）在生成代码里不写目标寄存器（hotpatch/占位），目标数据流不对其
  做“写 → Unknown”的 kill；其余 structural（`pop` 恢复、帧操作等）仍按实际写 kill。该例外与 §4.4
  的“可用写”谓词一致：structural_noop 不算写者，也不算可用写。守卫见 §8。
- `pop` 不向栈取回被 push 的值：栈值模型不在本轮范围。`push` 不写值寄存器。
- 写寄存器集合用解码器的 `gpr_write_mask`（含隐藏写）；**不用** `visible_gpr_write_mask` 做 kill，
  因为 `cdq/mul/div` 的隐藏写也必须让值失效。参数/目标解析需要的“显式写”判断仍用 visible 掩码。
- 对 FS/GS、地址宽非 32、带 base/index 的访存一律不做值传输（写目标寄存器则 Unknown）。
- 目标解析不使用 pending 栈、帧槽或函数入口参数值：入口状态六个寄存器全 Unknown。

### 2.3 控制流、合并与 worklist 固定点

- 基本块直接沿用 `Lowerer::build_blocks()` 的 `blocks_`、`block_preds_`、`blocks_[b].reachable`、
  `insn_block_`；**不新建 CFG**，不把 call 设成 leader（与现有 pending/flag 模型一致）。
- 有限格（每寄存器）：`⊥ < 具体值(Const/AbsSlot) < Multi < Unknown`，高度 ≤3；块状态是六个寄存器
  的乘积，高度 ≤18。`Unknown` 是 top，`⊥` 是 bottom。合并按格 join：
  - `⊥ ∧ x = x`；
  - 两个具体值相同 → 保留；**不同 → `Multi`**（只记不唯一，不保留候选集）；
  - `Multi` 与具体值/`Multi` 合并 → `Multi`；
  - 任一为 `Unknown`（且无 `⊥` 覆盖）→ `Unknown`（“可能任意值”优先于“多候选”）。
- **worklist 驱动**（不用固定迭代次数/64/256 硬截断）：
  - 入口块 in-state = 六个寄存器全 `Unknown`；其他块初始 `⊥`；入口块入队。
  - 弹出块 `b`，按 §2.2 传输得到 out-state；对每个后继 `s`，把 out 与 `s` 的 in-state 做 join；
    只有 join 改变 `s` 的 in-state 时才更新并再次入队；状态相等即停止。`blocks_[s].reachable == false`
    的块不参与传播（其 in-state 保持 `⊥`）。
  - **防御上界（按格高推导，不是业务截断）**：设 `B = blocks_.size()`，块状态高度 `H = 18`；每个块
    的 in-state 最多改变 `H` 次（每次至少一个寄存器上升一级），故总改变次数 ≤ `H × B`。实现计数
    in-state 改变次数；若还需要第 `H × B + 1` 次改变（或 worklist 弹出数超过 `B + H × B`），
    判为 **worklist 失败**。`EmitOptions.target_worklist_update_limit`（默认 0 = 按 `H×B` 推导；
    非 0 仅供守卫/诊断注入小上界）用于测试故障路径，不用于正常生成。
  - worklist 失败：把**所有可解析形态**（`call(r32)`、`call(m_abs32)`）的 `target_resolution` 置为
    `Unresolved`（走 R-A+ 后备），`call(m_mem32)` / `call(m_ebp32)` 保持 `NotAttempted`；不把整个函数
    降级为 manual；不改变 pending/flag 的既有失败语义。设置 `EmitResult.target_worklist_failed`，
    由驱动计数（`indirect_target_worklist_failed_functions/sites`）并写报告；**不静默放弃**。
    `target_index == nullptr` 时不做目标解析，也不计这个失败。
- 循环回边初始为 `⊥`，第一轮不参与合并，随后按前驱值合并；无需特殊“迭代上限”。
- 默认结果与不可达块：当 `target_index != nullptr` 时，**每个**间接调用先按形态取默认值——
  `call(r32)` / `call(m_abs32)` 默认 `Unresolved`，`call(m_mem32)` / `call(m_ebp32)` 默认
  `NotAttempted`。可达块的分析可以把它改写为 Resolved/Multi；**不可达块、未被 worklist 处理的块、
  以及 worklist 失败**都保持默认（可解析形态 = `Unresolved`，后备用；不是 `NotAttempted`）。
  `target_index == nullptr` 时全部 `NotAttempted`（S2c 兼容）。
- 收敛后再做一遍最终扫描：在每个间接调用**之前**取当时的状态，记录该点的目标值；然后按上表
  继续传输（call 的 kill 在记录之后）。这样同一函数里后续调用不会看到调用前的旧值。
- 落点与顺序：`run()` 中在 `check_instruction()`（`manual_pre` 已确定）之后、
  `analyze_indirect_calls()` 之前调用新函数 `analyze_indirect_targets()`；它只读 `insns_` /
  `blocks_` / `states_` / `in_`，写 `target_resolutions_`（每指令一个结果）。不改变
  `compute_pending_flow()`、`analyze_indirect_calls()` 的既有顺序。
- 只对非 whole-manual 的函数运行；whole-manual 函数在更早的检查中已经返回。

### 2.4 目标形态与解析结果

目标解析的结果分六类，写入内部记录（不进 15 列，note 见 §6.3）：

| 结果 | 含义 |
|---|---|
| `NotAttempted` | 不是可解析形态：`call(m_mem32)`、`call(m_ebp32)`；或者 `target_index == nullptr` |
| `Unresolved` | 形态可解析但目标值不可确定：Unknown、非代码全局值、被本函数写过、目标不在代码段、**不可达块**、**worklist 失败**、**`EmitIndex == nullptr` 导致查询不可用** |
| `MultipleCandidates` | 目标寄存器的抽象值是 `Multi`（两条及以上路径合并出不同具体值）；manual，不走后备 |
| `Import` | IAT 槽 / import thunk 身份；来自 `EmitTargetIndex.imports` |
| `GroupFunction` | 目标 EA 在 5,550 组索引内 |
| `CodeOutsideGroups` | 目标 EA 在 PE 可执行段内但不在 5,550 组索引内（C 类） |

解析步骤：

1. **`call(m_abs32)`**：取操作数绝对地址 `slot_ea`，直接按 §2.6 解析 slot。
2. **`call(r32)`**：取目标寄存器的抽象值。
   - `AbsSlot(slot)` → 按 §2.6 解析 slot；
   - `Const(c)` → 先查 `EmitIndex.imports`（thunk entry → slot，若是则按 import），再查
     `EmitIndex.abis`（组函数），再查 `EmitTargetIndex.code_ranges`（组外代码段）；否则 Unresolved；
   - `Multi` → `MultipleCandidates`（不做候选 ABI 比较；note `target=multi`，manual_ambiguous）；
   - `Unknown` / 非值寄存器 → Unresolved。
3. **`call(m_mem32)` / `call(m_ebp32)`**：`NotAttempted`，**不解析**，保持现有 R-A+ /
   manual 行为。即使 base 是常量也不解析（§27.1/§27.3 的边界）。
   普查里 307 个 B 类 `call(r32)` 是“目标寄存器无同块写（跨块/继承）、最终值来自 `abs[IAT]`”；
   它们靠 §2.3 的前驱合并解决（目标寄存器全是 ebx/esi/edi，call kill 不影响目标值）。
4. 目标形态/read plan 校验仍在现有 `indirect_target_ok`；若它失败（如 `frame_slot_unknown`、
   读计划失败），沿用现有 `IndirectTargetUnsupported` manual。目标解析不绕过这项校验。
5. 目标解析为 import / 组函数 / 组外代码时，目标表达式仍是原寄存器或 `rt::rd32(abs)`（§1）。

### 2.5 绝对槽读取与失效

- `[abs]` 的静态值来自 `EmitTargetIndex.abs_slots`：只取**非可执行**、raw-backed、4 字节对齐、
  位于 `min(vsize, raw_size)` 内的 dword 初值，按 EA 升序；**IAT 槽从该表排除**，import 身份优先。
  构造时校验 raw 边界与 4 字节对齐；可执行段（`.text`/`poly` 等）里的 dword 不进表。
- 目标解析按 `slot_ea` 查表（二分）；不存在（BSS/无 raw/未对齐/**可执行段内**）→ Unresolved。
  因此代码区里一个“恰好像函数 EA”的 dword 不会被当成函数指针表（见 §8 守卫）。
- **本函数写过该槽 ⇒ 不信静态初值**：先扫描本函数所有指令的 memory 操作数，凡 `operand.write`、
  无 base/index、地址宽 32、非 FS/GS 的绝对写，记录区间 `[ea, ea+width)`；目标解析时若 4 字节槽
  与该区间重叠，则该槽的静态初值/import 身份一律 Unresolved。这个扫描是**整函数**的（保守，
  不按路径/先后），因此写发生在调用之后也会失效；写宽度按实际操作数宽度记录，**部分宽度**
  （8/16 位写落在槽内）同样按区间重叠失效。
- 只考虑本函数内的显式绝对写；**其他函数/loader/通过指针的写不跟踪**。IAT 的 loader 初始化由
  import 身份表达，不用 PE 初值；`abs_slots` 只用镜像初值，不做运行期推断。
- 写失效对 IAT 也适用（保守）：本函数显式写 IAT 槽 ⇒ 该槽 Unresolved。
- `EmitInput.index == nullptr` 时（§2.7/§8），`abs_slots` 非 IAT 槽无法再判代码/组，统一 Unresolved；
  import 身份仍只由 `EmitTargetIndex` 决定。

### 2.6 Slot / 常量解析顺序

`resolve_slot(slot_ea)`：

1. 若本函数写过该槽（§2.5）→ Unresolved（detail 记 `absolute slot written in function`）。
2. 在 `EmitTargetIndex.imports` 找到 `slot_ea` → `Import`（身份 + 契约状态）。
3. 否则在 `abs_slots` 找到 `slot_ea` → 取 PE 初值 `v`，再按常量 `v` 解析（步骤 4）。
4. 常量 `v`：
   - `EmitInput.index == nullptr`：不能查 thunk/组，也无法证明不在组内，直接 Unresolved
     （**不**用 code_ranges 猜 C；import 身份只由 `EmitTargetIndex` 决定）。
   - `v` 在 `EmitIndex.imports` 的 thunk entry 集合 → 对应 slot → `Import`；
   - `v` 在 `EmitIndex.abis` → `GroupFunction`；
   - `v` 在 `EmitTargetIndex.code_ranges` → `CodeOutsideGroups`；
   - 否则 Unresolved（`target value not code`）。

说明：

- IAT 判定**只**用 `PeImage::imports` 的 `slot_ea`；不用 `.lst` 的符号名猜，不用 `__imp_` 前缀猜，
  不用 PE 初值猜。ordinal 身份用 PE 的 `by_ordinal + ordinal`。
- `EmitInput.index == nullptr` 且 target index 非空：import 槽/契约仍可从 `EmitTargetIndex` 解析；
  组/thunk/常量/PE 初值的目标一律 Unresolved（fail-closed，不解引用空 index）。
- 组外代码（C）在实现中可识别（`code_ranges`）；语料 C=0。多候选（D）由 `Multi` 显式表达：
  合并出不同具体值 → `MultipleCandidates`，manual_ambiguous（reason `indirect_target_ambiguous`，
  note `target=multi`）；**不**走 R-A+ 后备。语料 D=0，所以不计收益；这条规则的目的是
  避免“两条路径两个目标”被后备当成单一调用点签名自动采纳。
- 普查里 12 个 E 点的 chain 形如 `multi(mem<...>, abs[...], ...)`：本设计不跟踪 `[reg+disp]`/
  对象 load，其中 `mem<...>` 分支是 Unknown；与 `abs` 分支合并得到 Unknown（不是 Multi），
  仍走后备。只有**所有分支都是 Const/AbsSlot 具体值**的合并才产生 Multi；语料没有这种 D 点。
- 非 IAT 槽的 `.lst` 原型注释**不**用于解析（§3.5 的非 import 地址注释，口径相关、不是 import
  契约），它们不是 import 契约；非 import 注释的数量随解析口径不同，不进入合同覆盖表。

### 2.7 目标解析的接口（设计级）

`emit.h` 追加（不新增输出列）：

```
enum class ImportContractState : u8 {
    Usable, VarArgs, NonStdcall, NoPrototype, ParseError,
    WideOrAggregate, TooManyArgs, LabelMismatch, NotProvided
};
enum class TargetResolution : u8 {
    NotAttempted, Unresolved, MultipleCandidates, Import, GroupFunction,
    CodeOutsideGroups
};
enum class TargetAbiSource : u8 {
    None, GroupAbi, ImportContract, CallSiteInfer, Override
};

struct EmitImportContract {
    guest_ea slot_ea = 0;
    std::string dll;
    bool by_ordinal = false;
    u16 ordinal = 0;
    std::string name;                  // name import; ordinal 时为空
    ImportContractState state = ImportContractState::NotProvided;
    u8 stack_slots = 0;                // state==Usable 时有效，0..16
    std::string detail;                // 契约不可用原因（审计用）
};
struct EmitAbsSlot { guest_ea ea = 0; u32 value = 0; };
struct EmitCodeRange { guest_ea begin = 0; guest_ea end = 0; };
struct EmitTargetIndex {
    std::span<const EmitImportContract> imports;   // 按 slot_ea 严格升序、唯一
    std::span<const EmitAbsSlot> abs_slots;        // 按 ea 升序；不含 IAT、不含可执行段
    std::span<const EmitCodeRange> code_ranges;    // 按 begin 升序
};
```

- `EmitInput` 追加 `const EmitTargetIndex* target_index = nullptr;`。
- `EmitOptions` 追加 `std::size_t target_worklist_update_limit = 0;`（0 = 按 `18×块数` 推导；
  非 0 只供守卫/诊断注入小上界，驱动不设置）。
- `EmitResult` 追加 `bool target_worklist_failed = false;`（固定点防御上界命中；驱动计数/报告）。
- `IndirectCallRecord` 追加内部字段（不出现在 TSV 列）：`TargetResolution target_resolution`、
  `TargetAbiSource abi_source`、`guest_ea resolved_ea`（组函数/组外代码/import slot 的审计值）。
- `IndirectPlan` 追加：`target_attempted`、`target_resolution`、`target_abi_usable`、
  `abi_source`、`resolved_ea`、`target_slot`、`target_identity` 文本、`extra_ignored`、`target_detail`。
- 新增内部方法（名称可调整，职责固定）：
  `analyze_indirect_targets()`、`apply_target_transfer()`、`join_target_states()`、
  `resolve_indirect_target_value()`、`resolve_indirect_target_slot()`、
  `target_analysis_written_slots()`、`format_target_note()`。
- 新增内部数据：`target_resolutions_`（按指令）、`target_states_`（按块）、`written_abs_`（区间表）。
- `EmitInput.index == nullptr` 时目标解析不得解引用；import 槽/契约只用 `EmitTargetIndex`，
  组/thunk/常量目标按 §2.6 走 Unresolved（fail-closed）；守卫见 §8。
- **不改** `EmitInput.ranges`、`EmitIndex`、`EmitImportThunk`、`render_support_header()` 的形状。

---

## 3. Import 身份与签名契约

### 3.1 IAT 身份

- 权威源：`PeImage::imports`（`slot_ea`、`dll_name`、`key{name|ordinal}`、`hint` 等）。
  现有 `EmitIndex.imports` 只记录“import thunk entry → slot”，供 direct call 的目标解析
  （本语料 329 个 group 入口，首指令为 `jmp/call [IAT]`）；新的 `EmitTargetIndex.imports` 记录
  “**所有** PE import slot → 身份 + 契约”，供间接调用。两者可以同时存在：direct call 继续用
  `resolve_target()`；间接调用用新表。
- `call(r32)` 通过 `mov reg, [abs]` 得到 `AbsSlot(slot)`，IR 不知道 slot 是 IAT；到目标解析时按
  `slot_ea` 查新表。`call(m_abs32)` 同理。**不**在 `indirect_target_ok` 里做 IAT 判定。
- **IAT 槽的 PE 初值是 hint/name RVA（本镜像，例如 `0x51d10c -> 0x1c18ef`），不是代码 thunk
  入口、不是可调用 EA**；设计只用 PE import 表做身份，不用该初值解析目标/thunk。代码 thunk 入口
  来自 `EmitIndex.imports`（group 入口首指令 `jmp/call [IAT]`），不是 IAT 初值。
- import 名/序号：PE 是唯一身份源。`.lst` 的 data label 只作为 `listing_name` 审计列；
  **307 个 name import 的 data label 与 PE name 全等（307/307）；3 个 ordinal 不做 label 比较**，
  label 只作显示。声明名一致性/`label_mismatch` 规则见 §3.3/§3.4。
- 语料 310 个 import slot = 307 name + 3 by-ordinal（OLEAUT32 #7/#8/#9，11 个 B 点）；`.lst` 标签为
  `SysStringLen` / `VariantInit` / `VariantClear`，原型都是 `__stdcall`；按 PE ordinal 身份接受。

### 3.2 来源选择：冻结 TSV + 生成脚本，还是驱动直接读 `.lst`

**结论：冻结 TSV + 生成脚本（推荐）。**

| 方案 | 优点 | 缺点 |
|---|---|---|
| 驱动直接读 `.lst` | 无中间件；`.lst` 更新即生效 | 驱动要新增一个 IDA 文本解析器（嵌套函数指针/逗号/序数注释）；每次生成读大文件；`.lst` 是 gitignore 的解压视图，需新路径参数；身份/槽错配仍在 C++ 里核对；难以像 TSV 一样独立审阅覆盖 |
| 冻结 TSV + 脚本 | 驱动只读小 TSV；与 `groups.tsv` / `manual-overrides.tsv` 同构；生成脚本可用 Python 做严格解析、`--check` 校验与指纹；驱动用 PE sha 防错套；有明确覆盖清单 | 需保证 TSV 与 `.lst` 同步（用 `--check` + 指纹 + 报告解决） |

脚本为 `.tmp/age-abi-all/build_import_contracts.py`（只读 `.lst`/PE；不硬编码机器路径；只用标准库），
输出 `.tmp/age-abi-all/import-contracts.tsv`。`.tmp/` 是既有 ABI 输入/生成物所在区；脚本和 TSV 是
**点名的新增输入**，不改 PE / `.lst` / 三份组 ABI 输入。若将来要让契约成为入库真相，只需把同一份
确定性 TSV/脚本移入版本管理，驱动接口不变。`.lst` 缺失（未解压）时脚本报错并提示
`pnpm tools disasm build`，不静默生成空表。

### 3.3 TSV 格式、指纹与 PE 核对

**TSV（10 列，严格）**：

```
slot_ea <TAB> dll <TAB> import_key <TAB> listing_name <TAB> proto_conv <TAB>
proto_nargs <TAB> varargs <TAB> stack_slots <TAB> status <TAB> prototype
```

- `import_key`：name import 为 PE 名字；ordinal 为 `#<ordinal>`。`listing_name`：`.lst` data label；
  缺失写 `-`（只应与 `no_prototype`/`label_mismatch` 行同时出现）。
- `proto_conv`：已知约定（`__stdcall` / `__cdecl` / `__fastcall` / `__thiscall` / `__vectorcall`）
  或 `-`；非约定属性（如 `__noreturn`）不写进这一列。`proto_nargs`：顶层固定参数个数（变参只计
  固定参数）；`varargs`：0/1；`stack_slots`：仅 `status=ok` 时为 0..16，否则 `-`。
- `status`：`ok` / `varargs` / `non_stdcall` / `no_prototype` / `parse_error` /
  `wide_or_aggregate` / `too_many_args` / `label_mismatch`。
- **非 ok 行占位规则（写死）**：
  - `no_prototype`：`proto_conv=-`、`proto_nargs=-`、`varargs=0`、`stack_slots=-`、`prototype` 为空；
  - `parse_error`：`proto_conv=-`、`proto_nargs=-`、`varargs=0`、`stack_slots=-`、`prototype` 原文；
  - `label_mismatch` / `varargs` / `non_stdcall` / `wide_or_aggregate` / `too_many_args`：
    `proto_conv` 写解析出的约定或 `-`，`proto_nargs` 写解析出的固定参数数或 `-`，`varargs` 写 0/1，
    `stack_slots=-`，`prototype` 原文。
  - `status=ok` 才要求 `proto_conv=__stdcall`、`varargs=0`、`stack_slots` 0..16 且
    `proto_nargs == stack_slots`。
- 文件头（`#` 行，必须有）：

```
# age-import-contracts v1
# pe_sha256 <64hex>
# lst_sha256 <64hex>
# generated_by build_import_contracts.py
```

后跟可选列名行（`slot_ea ... prototype`）。所有 310 个 PE import slot 都写一行（缺失原型的
也写 `no_prototype`），按 `slot_ea` **严格升序且唯一**、LF、无时间戳、确定性格式化。

驱动读取 `[import-contracts.tsv]`（新第 8 位置参数）时：

1. 必须有 `# age-import-contracts v1`、`# pe_sha256`、`# lst_sha256`；`# pe_sha256` 必须等于
   `PeImage.sha256`；`# lst_sha256` 必须为 64 hex（驱动无 `.lst`，由脚本 `--check` 逐字节核对）；
   缺失/格式错/不符 → **exit 2**（fail-closed）。
2. 严格 10 列；`#` 注释/可选表头接受；数据行 `slot_ea` 必须**严格升序且唯一**；重复/乱序 → exit 2。
3. `status` 必须在白名单；`status=ok` 必须满足
   `proto_conv=__stdcall`、`varargs=0`、`stack_slots` 0..16、`proto_nargs==stack_slots`；
   非 ok 行必须满足上面的占位规则；违反 → exit 2。
4. 每行的 `slot_ea`/`dll`/`import_key` 必须与 PE import 表完全一致（name 精确；ordinal 解析为
   数值后比较）；出现 PE 没有的 slot、或身份不符 → exit 2（防槽错配/旧表）。
5. **声明名/标签一致性由脚本保证**（与 `decisions.md` §30.1 一致）：驱动只校验 TSV 结构/排序/
   版本/双 sha/跨字段不变量，以及与 PE 的 `slot_ea`/`dll`/`import_key` 身份；驱动**不**比较
   `listing_name` 与 `prototype` 声明名，也不因二者不等 exit 2。`status=ok` 的声明名一致性
   （name import：声明名 = listing label = PE name；ordinal：声明名 = listing label，身份仍按
   ordinal）由脚本 `build_import_contracts.py` 保证。`label_mismatch` 是契约状态（不可用，
   `abi=unavailable`），不是驱动 exit 2；脚本状态优先级与 §3.4 一致。
6. TSV 缺少某个 PE import slot 行：仍建立该 import slot，状态 `NotProvided`（目标 ABI 不可用）；
   不会静默当 `ok`。`--stats` 会列出缺失数。
7. 驱动把全部 import slot + 契约装入 `EmitTargetIndex.imports`；`abs_slots` 只用**非可执行**
   raw-backed section 的 PE 初值构造、排除 IAT、校验 4 字节对齐；`code_ranges` 用可执行段构造。
   只有提供 TSV 时才构造并传 `target_index`（§1）。

脚本校验（不作为 CTest，但作为交付命令）：

- `--check`：重新从 `.lst`/PE 生成，与现有 TSV **逐字节**比较；核对 `pe_sha256`/`lst_sha256`；
  不一致 exit 1。
- `--stats`：输出覆盖表（见 §3.5，含每状态计数、`()` 计数、`label_mismatch` 计数）供报告引用。
- `--selftest`：解析器/身份/状态优先级/`()`/`(void)`/`(int,)`/`(int,,)`/`__noreturn`/
  `OriginalFirstThunk==0`/ordinal/重复 DLL 的内建用例（不读语料）。
- 脚本从 PE optional header 解析 import directory（**禁止硬编码 RVA**），与 `PeImage` 语义一致
  （`OriginalFirstThunk==0`、ordinal、重复 DLL 拒绝等），`--selftest` 覆盖这些分支。

### 3.4 `.lst` 提取与原型解析

**提取**：

- 只读 `.lst` 的 data 定义行与紧邻的 `;` 注释；对每个 PE import slot 的 `slot_ea` 收集注释。
- 只对 PE import slot 建契约。**非 import 地址上的函数指针原型注释一律忽略**；其数量依解析口径
  不同（普查正则 16、本设计解析器形状 13），不进入合同覆盖表，也不是 import 契约。
- 每个 slot 恰好一个匹配函数指针原型形态的注释：0 个 → `no_prototype`；>1 个 → `parse_error`。
- **没有 `.lst` data label（本语料 0 例）**：若该 slot 无原型注释 → `no_prototype`；若找到原型但取不到
  data label → `label_mismatch`，`listing_name=-`（身份类 fail-closed；driver 对该行按不可用处理，
  不因 `listing_name=-` 再 exit，见 §3.3）。
- name import 的 `.lst` data label 必须等于 PE name；不等 → `label_mismatch`（本语料 307/307 全等）。
  ordinal import 的 label 只作显示，不做 PE name 比较；声明名仍须等于 `listing_name`（§3.3）。

**解析**（不能照搬普查 `resolve.py` 的 `rfind(')(')`；它是计数参考，不够健壮）：

1. 在原型字符串中找**第一个顶层括号组**且组内含 `*` 的声明组（`ret (__stdcall *Name)` 或
   `ret (*Name)`，可含 `__noreturn` 等属性）；它必须紧跟一个参数括号组 `(...)`，否则 `parse_error`。
   从声明组提取**声明名**（供名字一致性）：声明组中 `*` 之后第一个标识符（属性/约定/返回类型
   不在名字里；`(__stdcall __noreturn *ExitProcess)` 取 `ExitProcess`）。用括号深度匹配，不用
   `rfind`。
2. 声明组内提取调用约定：只认 `__stdcall` / `__cdecl` / `__fastcall` / `__thiscall` /
   `__vectorcall`；其它 `__*` 是属性（如 `__noreturn`），**忽略、不参与约定判定**。恰好一个已知
   约定 → 该约定；多个不同已知约定 → `parse_error`；没有已知约定 → `non_stdcall`。
3. 参数组按顶层逗号切分；深度跟踪 `()[]{}`（可含 `<>` 防御）。`...` 只在顶层判定为变参；
   参数内的函数指针类型（如 `int (*)(int,int)`）里的逗号不切分。**空参数列表 `()` = 0 个固定
   参数**；`(void)` = 0；畸形空段（如 `(int,)`、`(int,,)`、`void` 与其他参数混用）→ `parse_error`。
   `--selftest` 必须覆盖 `()`、`(void)`、`(int,)`、`(int,,)`。
4. **宽度/大小**：参数若在顶层是指针/数组/函数指针声明（含 `*`、`[` 或函数指针声明）→ 4 字节，
   不检查被指向类型；否则把参数声明归一化为**类型 token 序列**（去掉参数名、限定词/指针/数组
   声明），已知 >32 位/聚合 token **在按值类型中任意出现即拒绝**（`__int64`、`LONGLONG`、
   `ULONGLONG`、`LARGE_INTEGER`、`ULARGE_INTEGER`、`DWORD64`、`QWORD`、`double`、`FILETIME`、
   `SYSTEMTIME`、`POINT`、`SIZE`、`RECT`、`MSG`、`MMCKINFO`、`JOYINFO`、`JOYINFOEX`、
   `SECURITY_ATTRIBUTES`、`OVERLAPPED`、`GUID`、`LUID`、`VARIANT`、`PROPVARIANT`、`struct`/`union`）
   → `wide_or_aggregate`；`float`/`double` 按值同样拒绝。**多 token 类型按序列归一化**：
   `unsigned __int64` 由 `__int64` token 命中；`long double` 由 `double` 命中；`long long` 由连续
   两个 `long` token 判宽（不能只看单个 `long`，它在 x86-32 是 4 字节）；`const LARGE_INTEGER`
   去掉 qualifier 后由 `LARGE_INTEGER` 命中。其余 typedef 假定占 1 个 4 字节栈槽（未知 8 字节
   聚合 typedef 的 fail-open 是已知局限，报告写明；语料唯一命中的按值宽类型是 `SetFilePointerEx`
   的 `LARGE_INTEGER`，2 个 B 点）。**按完整标识符相等，不能用子串**：
   `LPSECURITY_ATTRIBUTES` / `PLARGE_INTEGER` / `LPSYSTEMTIME` 是 4 字节指针 typedef，不能被
   `SECURITY_ATTRIBUTES` / `LARGE_INTEGER` / `SYSTEMTIME` 子串误伤。**返回类型本轮不建模**
   （不检查返回宽/浮点；报告写明）。
5. `stack_slots = 固定参数个数`（每个 ≤32 位参数占一个 4 字节栈槽；`...` 不计；`()`/`(void)`=0；
   每个参数占 1 个 4 字节槽，即使 8/16 位参数也按 4 字节压栈）。参数数 >16 → `too_many_args`。
6. 状态优先级（总序）：`no_prototype` > `parse_error` > `label_mismatch` > `varargs` >
   `non_stdcall` > `wide_or_aggregate` > `too_many_args` > `ok`。`no_prototype`/`parse_error`
   因拿不到可比较的声明名而更早；可解析后身份类 `label_mismatch` 优先于约定/变参/宽度。
   `wsprintfA` 同时无约定且变参，记 `varargs`（报告显示 `proto_conv=-`）；`__noreturn` 不算约定，
   `ExitProcess` 记 `ok`。只有 `ok` 是可用的 import 契约。
7. `.lst` 的 `prototype` 原文只作审计列；脚本把其中的 tab/CR/LF 规范成空格，字段数量不受影响。

**失败策略**：任何解析不确定、约定不是 `__stdcall`、有变参、宽度命中已知宽/聚合类型、参数数 >16、
>1 个候选注释、声明名/标签不符 → 契约不可用（`status != ok`），目标解析得到 `Import` 但
`abi=unavailable` → manual_unsupported；**不猜、不按名字查微软文档、不补默认签名**。
`wsprintfA`（67 点）、`SetFilePointerEx`（2 点）走 manual；`ExitProcess`（1 点）按 `__stdcall`
+ 忽略 `__noreturn` + 1 个栈参处理为 auto（签名无 ecx）。需要自动时由人用现有
`indirect-overrides.tsv` 按点定义，或将来单独裁决契约覆盖机制（本轮不新增第二套 override）。

### 3.5 覆盖读数（设计期）

PE import slot 共 **310**（307 name + 3 ordinal）。其中 `.lst` 有 FP 形 import 原型注释的
**290**、`no_prototype` **20**。290 个中：`ok` **288**、`varargs` 1（`wsprintfA`）、
`wide_or_aggregate` 1（`SetFilePointerEx`）。3 个 `__noreturn` import 槽
（`ExitProcess`、`FreeLibraryAndExitThread`、`ExitThread`）按 §29.1 忽略属性后计为 `__stdcall`；
B 只用到了 `ExitProcess`（1 点）。非 import 地址的 FP 注释忽略；其计数依口径（普查正则 16 /
设计解析器形状 13），不影响合同。

B 类目标实际用到的 slot：**171 个 / 1,789 点，全部有原型注释**。

| 合同状态 | slot | 点 |
|---|---:|---:|
| `ok` | 169 | 1,720 |
| `varargs` (`wsprintfA`) | 1 | 67 |
| `wide_or_aggregate` (`SetFilePointerEx`) | 1 | 2 |
| `no_prototype` | 0 | 0 |
| 合计 | 171 | 1,789 |

- **`ExitProcess`**：`.lst` `void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)`；B 点
  `0x004EE0E4`（`sites.tsv:3554`，当前 `auto_inferred`、`stack_args=1`、`ecx=1`）。目标优先后
  `ok`、`stack_slots=1`、无 ecx；pending=1 匹配 → auto，签名从“有 ecx”纠正为无 ecx。B auto
  因此为 1,488。`FreeLibraryAndExitThread`/`ExitThread` 同属性但不在 B 点。
- **`()` 零参数**：27 个 import 槽、12 个 B 槽 / 165 个 B 点使用 `()`；按 0 参接受（其中当前 6 个
  auto）。`(void)` 同 0；畸形空段 `(int,)`/`(int,,)` → `parse_error`。
- 3 个 ordinal slot（11 点）都在 `ok` 内；按 PE ordinal 身份接受。**307 个 name import 的 data
  label 与 PE name 全等（307/307），3 个 ordinal 不比较**。
- **普查/§28.5 口径更正**：旧 `303/310`、`287/23`、`168/1,719`、`1,788/1,789`、`ExitProcess
  无原型` 都建立在旧正则 `\(\s*(?:__\w+\s+)?\*` 上，漏掉 `__stdcall __noreturn *`。按本设计
  解析器（§3.4）和 §29.1：import FP 注释 290、no_prototype 20；B 171 槽/1,789 点全部有注释；
  `ok` 169 槽/1,720 点。`wsprintfA` 67 / `SetFilePointerEx` 2 仍 manual。
- §27.3 的“1,721 个 `__stdcall` 点”是旧口径（未计 `ExitProcess` 的 `__stdcall` 属性）；按 §29.1
  的 B stdcall 点为 1,722，按 §27.5 宽度规则去掉 `SetFilePointerEx` 的 2 点 → 可用契约 1,720 点。
- 当前 B auto 212；目标优先后 B auto 1,488。当前 auto 中 **7 点**（`wsprintfA` 5 +
  `SetFilePointerEx` 2）因契约不可用转 manual；`ExitProcess` 1 点仍是 auto 但签名纠正为无 ecx。

---

## 4. 目标 ABI 与调用点一致性

### 4.1 组内函数目标：复用 direct-call 的可靠性门

目标 `GroupFunction` 的 ABI 可用性 = 现有 direct-call 目标判断的口径（避免两套 ABI 判断）。
这里的“generated”指 `BodyAbiResolution.generated`（手工 override 也为 true），**不是** manifest 的
`abi_source=auto`；§28.3 已裁定**不额外要求 `abi_source=auto`**，手工 ABI 只要过同一门即可用。

- 在 `EmitIndex.abis` 找到、非 `label_only`、`abi != nullptr`、`abi->generated`；
- `call_gate_reliable(*abi)`：`width_unconfirmed` / `type_unconfirmed` / `unsupported_reason` 为空，
  `unknown_reasons` 全部是既有允许集合；
- `stack_params` 无 `width_bits > 32`；`callee_stack_offsets` 从 0 开始连续（0,4,8,…），
  无稀疏/非连续；stack slot 数 ≤ 16。

满足才用 5,550 组 ABI；否则 `abi=unavailable`。**目标函数本身是 `manual_function` 不单独阻塞**：
只要 ABI 门可靠，direct call 可以发 typed call，间接调用用同一判断；手工 ABI（`resolution.manual`
但 `generated` 且过门）按同一规则可用（§28.3）。

语料 A 类 2 点（`m_abs32` → 非 IAT 槽初值）：

| call_ea | 目标 | 证据 | 结果 |
|---|---|---|---|
| `0x004EE174` | `0x004E7F38 __fpmath` | manifest `abi_source=auto`、`stack_offsets=[0]`（1 槽）、`target_stack_n=1`；无 direct-call 不兼容记录 | 目标 ABI 可用；栈 1 == pending 1；auto target |
| `0x004F139A` | `0x004EFE59 ___DestructExceptionObject` | manifest `abi_source=manual`、`unknown_reasons` 含 `control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed`、`width_unconfirmed`；direct call 到它已有 `callee_abi_unsupported` 记录（同原因） | 目标 ABI 不可用 → `indirect_target_abi_unavailable` manual |

（普查把第二点标成“ABI 不一致（extra edx）”；按 §27.4，目标不取的 edx 本应忽略。真正阻止自动化的
原因是目标 ABI 本身没有通过现有可靠性门，不是 extra 写。§28.3 已裁定复用该门。实现时以
`call_gate_reliable` 的实测为准：若 `__fpmath` 的门也不过，A 会变成 0 auto/2 manual，报告按实际
重算，不手改数字。）

### 4.2 Import 目标

`Import` 的 ABI 可用性只取决于契约：`state == Usable`，`stack_slots` 0..16；不要求目标函数
在组表内。`stack_slots` 即目标栈参数槽数，无寄存器形参（`__stdcall`；含 `this` 的约定已被拒绝）。
`by_ordinal` 与 name import 同等对待。

### 4.3 栈参一致（目标 ABI 优先）

目标栈槽数 `S`：

- 组函数：`callee_stack_slots(*abi)`（已保证连续）；
- import：`contract.stack_slots`。

可靠 pending 的口径（沿用现有 pending 模型，**只对 known-target 去掉旧阻塞**）：

- `pending_lost == true` → 不可靠（§27.5；P0 修复语义不变）；
- 调用点是块首（非入口）**不**单独阻塞；pending 由 `pending_in_` 确定即可；
- save-like pending（EBX/ESI/EDI 在写前 push）**不**单独阻塞；已知目标栈槽数且 pending 数一致时
  按栈参；
- `pending.size() == S`（**相等**；多了/少了都 manual）；
- 选中的全部 pending push 宽度必须 = 32（栈槽 4 字节）；selected push 的 snapshot 可物化性在
  发射期检查（下文）；auto 降级/override_errors 的规则见下；
- `S ≤ 16`；`pending.size() ≤ 16` 由相等推出。

不满足 → `manual_unsupported` / `indirect_target_args_mismatch`；detail 写明
`target stack slots=S pending=P [pending lost after join]` 等。`pending_lost` 的 old reason
在目标已知时改为新 reason，但在 detail 中保留 `pending lost after join` 文本。
cleanup/ret_imm 不参与本轮一致性判断（与 direct-call gate 的栈参匹配口径一致）；import 只接受
`__stdcall`，组 ABI 的 cleanup 属于目标签名本身，`call_indirect` 的运行时栈语义后置。
**发射期 snapshot 降级（§29.5，写死）**：

- auto 计划（目标优先或后备）都要求 `stack_args == pending.size()`，即消费全部 pending。发射期
  `emit_indirect_call` 若发现 selected push 的 snapshot 不可物化：
  1. 回写 plan（live=false、status=`manual_unsupported`、reason：目标 ABI 已知/已用的 plan 用
     `indirect_target_args_mismatch`，否则后备用现有 `indirect_signature_unsupported`；detail
     写 `pending snapshot not materialized`；note 按 §6.2 重算）；
  2. 通过 `handle_manual_call` 生成 manual spot，并补一条 `IncompatibleCall`
     （kind=indirect_call，reason/detail 与 plan 一致）；
  3. record 用回写后的 plan 生成，保证 `indirect_calls.tsv` / `manual.tsv` /
     `incompatible.tsv` 三者一致；
  4. pending 记账不变：auto 原本就要清空全部 pending；降级后同样清空，后续点按计划看到空 pending。
     `push_needed_` 仍按 auto 计划标记（已生成的 push 快照可保留），不改变后续 pending/规划。
  5. 守卫构造“两个间接调用、第一个降级、第二个仍被检查/记录”的级联用例（§8）。
- **override 计划**可能只消费 top `stack_args`、保留多余 pending：其选中的 push 不可物化时
  **不**静默降级；记 `override_errors`（call_ea + `pending snapshot not materialized`），驱动
  exit 2（fail-closed）。现有 override 校验/错误顺序不变。
- 只有 live 的 override/auto 计划才检查 snapshot；已经 manual 的计划不会进入发射检查。

### 4.4 寄存器形参（最近写者谓词，§29.3）

目标要求的寄存器集合：

- 组函数：`abi.ecx/edx/eax/ebx/esi/edi`；
- import：空集。

**证据扫描**：对调用点 `call_index`，沿函数内解码顺序扫描 `0 .. call_index-1`，对每个寄存器记录
最近一条 **writer**（不按 CFG 路径；线性顺序，与现有调用点证据口径一致）：

- `writer`（对 ecx/edx/ebx/esi/edi）：指令的 `gpr_write_mask` 位（visible + hidden，含
  `cdq/mul/div/loop`）、structural 非 noop 的实际写、或 manual 写；**call 不算 writer**
  （直译模型，§27.6）；`structural_noop` 自移动/自 lea 不算 writer（§2.2）。
- `writer`（对 eax）：上述全部 **加 任何先前的 direct/indirect `Op::Call`**
  （生成代码在调用点写 `eax = ...`）；call 在 eax 上算 writer。
- **可用写（usable write）**：该 writer 与 `call_index` 同一基本块、`visible_gpr_write_mask` 置位、
  `manual_pre == false`、`structural == false`；`structural_noop` 和 `call` 都不是可用写。

对每个目标要求的寄存器 `r`：

1. 若 `call` 是 `call r32` 且 `r` 就是该调用的目标寄存器 → **不可用**（目标寄存器被函数指针占用，
   不能同时当独立形参）。
2. 否则，若 `r` 的最近 writer 是**可用写** → 可用（同块显式写）。
3. 否则，若 `r` 在调用前**从无 writer**，且 `is_abi_param_reg(r)`（当前函数 ABI 含该入口参数），
   并且（`r == eax` 时）没有先前 direct/indirect call → 可用（入口继承）。
4. 否则 → 不可用（最近 writer 在更早块/是隐藏写/是 manual/是 structural/是 eax 的 call，或当前
   函数 ABI 不提供入口参数）。

推论（守卫按此写）：

- **更早块的写不可用**：最近 writer 不在同一块，既不是可用写也不是“从无 writer”。
- **隐藏写阻断继承**：`cdq/mul/div/loop` 等写 edx/eax 会成为 writer（不是可用写），因此不能算
  “从无 writer”，入口继承失败。
- **manual 写不可用**：manual 指令生成占位写（如 `reg = 0`），它是 writer 但不是可用写；不能当
  目标形参证据。structural 非 noop 写同理。
- **call 对 ecx/edx/ebx/esi/edi 不算写者**：同块在 direct/indirect call 之前的可见 ecx/edx 写仍是
  最近 writer（若同块可见）→ 可用；生成代码的 C++ 局部变量口径（§27.6）与目标解析内部 call kill
  是两套口径，本检查按前者。
- **eax 被 call 覆盖**：任何先前 direct/indirect call 都是 eax 的 writer；调用前更早的 eax 显式写
  或入口继承都会因此失效；只有该 call 之后、调用点之前的同块可见 eax 写才可能可用。
- **自移动不算写者**：`structural_noop` 的 `mov reg,reg`/`lea reg,[reg]` 不阻断继承，也不作为
  可用写。
- **实现不得直接复用** `visible_reg_written_in_block` / `visible_reg_written_before` 作为目标 ABI
  的可用性谓词：它们不排除 `manual_pre`、不把 eax 的先前 call 当 writer、也不处理隐藏写阻断
  继承；目标检查按上面的线性 writer 扫描实现（后备仍用原 helper）。
- **目标不要求的寄存器**：同块/跨块写都不进签名、不算冲突；目标 ABI 已知时 extra 写被忽略。
  note 的 `extra_ignored` 仅列同块可用写、目标不要求、非 call r32 目标寄存器，顺序固定
  `ecx,edx,eax,ebx,esi,edi`（§6.2）。
- `call r32` 目标寄存器本身不是形参；即使目标 ABI 不要求它，也不进 `extra_ignored`。
- 目标 ABI 要求的寄存器若同块可写但写法是 manual/structural，不可用；目标 ABI 不要求时不产生
  任何 manual。目标已知分支只使用新 reason；旧 `block head/join/save-like/entry inherited`
  文本只在后备输出（§4.5/§6.3）。

### 4.5 目标已知时的判定顺序

```
override?                         → 先走 override 校验/发送（§5.3）；目标一致性不检查，
                                     但“目标本身无法形成/栈参超 pending”仍是 override 无效 → exit 2
target form/read plan 失败?       → 现有 manual_unsupported（IndirectTargetUnsupported）
target 解析为 MultipleCandidates? → manual_ambiguous / indirect_target_ambiguous
                                     （src=target; target=multi; abi=unavailable）
target 解析为 Import/Group/Code?
    ABI 不可用                    → manual_unsupported / indirect_target_abi_unavailable
    ABI 可用，栈不一致            → manual_unsupported / indirect_target_args_mismatch
    ABI 可用，必需寄存器不可用    → manual_unsupported / indirect_target_args_mismatch
    全部一致                      → auto_inferred，签名取目标 ABI
target Unresolved / NotAttempted? → R-A+ 后备（§5.1），现有 reason/status
```

- **单目标 ABI 已知分支**（Import / GroupFunction / CodeOutsideGroups 且有 ABI）只用新 reason
  `indirect_target_abi_unavailable` / `indirect_target_args_mismatch`；旧 `indirect_signature_ambiguous`
  / `indirect_target_ambiguous` / 块首/join/save-like/entry-inherited 文本只出现在后备。
- `MultipleCandidates` 按 §29.7 用 `indirect_target_ambiguous`（它是“多候选”，不是单目标 ABI
  分支）；不把它算进上面的“单目标 ABI 已知分支”。
- 目标 form/read-plan 失败保留现有 `indirect_target_unsupported`（这是形态门，不是 ABI 一致性）；
  note 的 `target=` 写目标解析结果（Import/Group/Code/Multi/Unresolved/NotAttempted），`abi=`
  写 `unavailable`（若形态不是 m_mem32/m_ebp32）或按 §6.2 的 not_attempted 规则。

手动（非 override）时 `indirect_calls.tsv` 的签名列：

- ABI 可用但一致性失败：写**目标 ABI 的签名**（目标要求的寄存器 / `stack_args=S`），note/detail
  写 pending 数、缺失寄存器；
- ABI 不可用（组函数不可靠/契约失败）：写**现有调用点候选**（R-A+ 的 ecx/edx/栈参），
  note/detail 写目标身份与 ABI 不可用原因；
- 多候选（MultipleCandidates）：写**现有调用点候选**（没有单一目标 ABI），note 记 `target=multi`；
- 目标 form/read plan 失败：沿用现有候选/记录；
- 后备：沿用现有候选；
- override：override 定义。
这样 `indirect_calls.tsv` 对 manual 行仍可看出“目标要求什么”或“调用点候选是什么”，且不会把
ABI 不可用误显示成目标签名。

### 4.6 设计期计数（基准：修复后 `generated/` + census `sites.tsv`）

| 类别 | 点 | auto | manual | 说明 |
|---|---:|---:|---:|---|
| A 组内函数 | 2 | 1 | 1 | `__fpmath` auto；`___DestructExceptionObject` 目标 ABI 不可用 |
| B import | 1,789 | 1,488 | 301 | 契约不可用 69（67 varargs + 2 wide；`ExitProcess` 已转 ok）；args mismatch 232（161 个数不符 + 71 pending lost） |
| C 组外代码 | 0 | 0 | 0 | 实现可识别，语料 0 |
| D 多候选 | 0 | 0 | 0 | `Multi` → `MultipleCandidates` → manual_ambiguous（语料 0） |
| E 对象/vtable | 2,427 | 2,134 | 293 | R-A+ 后备不变 |
| F 未解析/继承 | 107 | 29 | 78 | §28.1 已裁定 A：R-A+ 后备不变，F auto 29 保留 |
| **合计** | **4,325** | **3,652** | **673** | |

B 的 1,720 可用契约点：auto 1,488 + manual 232。B 的 69 契约不可用点 + A 的 1 点 →
`indirect_target_abi_unavailable` 预计 70 条；`indirect_target_args_mismatch` 预计 232 条。
旧 fallback manual reason 预计：`indirect_signature_ambiguous` 268、`indirect_target_ambiguous`
96、`indirect_target_unsupported` 7。B 当前 auto 212；目标优先后 7 个当前 auto（`wsprintfA` 5 +
`SetFilePointerEx` 2）转 manual，`ExitProcess` 1 点仍 auto 但签名由“有 ecx”纠正为无 ecx。

目标解析结果类别（预计）：`Import` 1,789、`GroupFunction` 2、`CodeOutsideGroups` 0、
`MultipleCandidates` 0、`Unresolved` 2,280（E r32 2,194 + F r32 81 + F m_abs32 5）、
`NotAttempted` 254（E m_mem32 233 + F m_ebp32 21）。即 2,534 个目标未解决/未尝试点继续走后备。
`Unresolved` 含 F 的 22 个不可达点（§29.4）；不可达块不落 `NotAttempted`。worklist 失败的设计期
预计为 0 个函数/0 个点，实现后由 `indirect_target_worklist_failed_*` 报告实际。

前后 status（设计期预计；before = S2c 修复后产物）：

| status | before | after |
|---|---:|---:|
| auto_inferred | 2,377 | 3,652 |
| auto_override | 0 | 0（无 override 文件） |
| manual_ambiguous | 1,941 | 364 |
| manual_unsupported | 7 | 309 |
| 合计 | 4,325 | 4,325 |

after 的 309 个 manual_unsupported = 新 `indirect_target_abi_unavailable` 70 + 新
`indirect_target_args_mismatch` 232 + 旧 `indirect_target_unsupported` 7；364 个 manual_ambiguous =
旧 `indirect_signature_ambiguous` 268 + 旧 `indirect_target_ambiguous` 96。

预计 **77 个同槽冲突 → 1 个**（仅 `0x0055E1B4` 的 4 个 F 点；IAT 的 76 个槽全部由目标 ABI 接管，
不再因调用点签名冲突变 manual）。`incompatible_calls` 9,676 → 8,401（间接 manual 1,948 → 673，
direct-call 部分不变）；`manual.tsv` 行数与函数状态变化需实际重生成后按 diff 对账（目标自动化的点
不再产生 `call_skipped` 与因它而记的 pending spot）。

---

## 5. 后备、override 与共存

### 5.1 后备

- `Unresolved` / `NotAttempted` → 走现有 `infer_indirect_call` 的 R-A+ 路径：候选栈参=pending 数，
  ECX/EDX 仅同块显式写，目标寄存器排除，块首/join/lost/save-like/继承/同槽冲突规则原样保留
  （**不回退到 §27.5 的放宽**，因为目标 ABI 未知）。P0 修复后的 lost 传播不变。
- `call(m_mem32)` / `call(m_ebp32)` 永远 `NotAttempted`；现有 read plan/`frame_slot_unknown`
  行为不变。
- `MultipleCandidates` **不**走后备：直接 manual_ambiguous / `indirect_target_ambiguous`
  （§2.4/§2.6/§4.5）。
- `target_index == nullptr` 时全部走 R-A+，与 S2c 逐字节兼容（用于对照/回归）。
- F 按 §28.1 的 A：F 现有的 **78 个 manual**（71 ambiguous + 7 unsupported）保持 manual（目标未解析）；
  F 的 **29 个 R-A+ auto** 保留。B/C 口径已否决（§5.2）。

### 5.2 F 的处理（§28.1 已裁定 A）

§27.1 的“F 保持 manual”与 §27.7 的“E/F 沿用 R-A+”冲突，**§28.1 已裁定按 §27.7 的 A**：
目标解析的 `Unresolved` / `NotAttempted` 全部沿用现有 R-A+ 调用点推断，F 现有 29 个 auto 保留
（10 个 `call(m_ebp32)`、18 个 `call(r32)`、1 个 `call(m_abs32)`；31 是普查快照的修复前读数）。
不新增 F 子类检测器（复刻普查根因分类 = 复杂分析）；§27.1 的“F 保持 manual”作废——F 只是
“不因目标解析获得目标 ABI”，其 manual/auto 仍由既有后备规则决定。

已否决口径（保留供追溯，**不实现**）：

- **B（按 §27.1 字面）**：所有 unresolved/not_attempted 强制 manual。会让 F 29 个 auto 与 E 的
  2,134 个 auto 一起变 manual（除非另做 F 检测器），与 §27.1 的“E 保持 R-A+”也冲突。
- **C（最小 F 检测器）**：只对 emitter 能机械判定的 F 子类（`m_ebp32` not-attempted、目标值来自
  `[abs]` 且非代码、direct call 后 kill 导致目标丢失、入口继承）强制 manual；需要新增 F 子类
  判定与 reason，§28.1 明确不做。

`MultipleCandidates` 仍按 §29.7 manual，不属于 F 后备；它只在目标合并不唯一时出现（语料 D=0）。

### 5.3 override

- 语义不变：`call_ea` 命中即用定义签名生成 live typed call；`stack_args <= pending`；只消费 top
  `stack_args` 个 pending，多余保留；目标本身无法形成/栈参超 pending → 现有 fail-closed exit 2。
  选中 push 不可物化（§4.3）→ `override_errors` → exit 2，不静默降级。
- 优先级不变：override 覆盖目标优先与 R-A+；override 点不检查目标 ABI 一致性（人定义优先）。
- 目标解析仍会运行并写入 note 的目标身份（若解析到）；`src=override`、`abi=override`。
- 现有文件、9 列格式、报错文案不变；不新增 import 级 override 文件（§11.6）。

### 5.4 同槽冲突分组的范围

- 现有“`call(m_abs32)` 同绝对槽多签名 → 非 override 点 manual”只对**后备**（Unresolved /
  NotAttempted）保留；目标已解析的站点不参与，也不被它阻塞。
- emitter：`conflict_slots_` 检查仅当 `target_resolution` 为 Unresolved/NotAttempted 时执行。
- driver：`group_indirect_conflict_slots` 跳过 `Import` / `GroupFunction` / `CodeOutsideGroups` /
  `MultipleCandidates` 的记录；其余（Unresolved/NotAttempted）沿用保守口径（含 manual 候选/override
  定义）。
- 结果：IAT 的 76 个冲突槽消解；仅非 IAT 未解析槽（`0x0055E1B4`）保留冲突。`indirect_slot_conflicts`
  的含义在报告/用法中改为“后备冲突槽”。
- `target_index == nullptr` 时所有记录都是 NotAttempted → 与 S2c 的 77 槽完全一致。

### 5.5 `call_indirect` 形态

- `support.hpp` 的 `template <class Fn, class... Args> std::uint32_t call_indirect(...)` 不变。
- 目标优先生成的类型仍是 `std::uint32_t(...)`，参数顺序 ecx, edx, eax, ebx, esi, edi, arg0…；
  import 目标没有寄存器参数，只有 argN。
- 目标表达式不变；不替换成 shim；无运行时检查；无 FFI/trampoline。
- 无目标 ABI 的点仍按现有候选签名生成（后备）；manual 不发调用。

---

## 6. 记录与输出

### 6.1 15 列合同保留

`indirect_calls.tsv` 仍严格 15 列，表头不变：

```
func_ea symbol call_ea form target_kind ecx edx eax ebx esi edi stack_args status reason note
```

不新增列。`target_kind` 仍只表示指令形态（reg/abs/mem/ebp/unknown）；目标类别、import 身份、
ABI 来源、目标槽、`extra_ignored` 全进 `note`。`func_ea/symbol/call_ea/form` 不变。

### 6.2 状态与 note

**状态保持 4 值**（`auto_inferred` / `auto_override` / `manual_ambiguous` / `manual_unsupported`）：
§28.4 已裁定保持 4 个 `IndirectStatus`、15 列、来源写 note；不新增 `auto_target` 等第 5 个值。
目标优先自动点仍是 `auto_inferred`；来源由 note 的 `src=` 区分。

**note 结构化前缀**（仅当 `target_index != nullptr` 时输出；否则完全保留 S2c 旧 note 文本）：

```
src=<target|infer|override>; target=<...>; abi=<...>[; extra_ignored=<regs>][ | <旧 detail>]
```

- **字段顺序固定**：`src`、`target`、`abi`、可选 `extra_ignored`；之后若 detail 非空，用 ` | ` 分隔。
  旧 detail 是 opaque 文本；解析器只按第一个 ` | ` 切分，detail 内出现 `|` 不再切字段。
- `target` 取值：
  - `import <dll>!<name>` 或 `import <dll>!#<ordinal>`；
  - `func 0xXXXXXXXX`（组函数）；
  - `code 0xXXXXXXXX`（组外可执行段）；
  - `multi`（MultipleCandidates；不保留候选值）；
  - `unresolved`（尝试过但未知/不可达/固定点失败）；
  - `not_attempted`（`m_mem32`/`m_ebp32`；target_index 禁用时不输出前缀）。
  `target` 的 `import` 标识值（dll/name）做百分号转义：`%`→`%25`、`;`→`%3B`、`|`→`%7C`、
  tab/CR/LF→`%09`/`%0D`/`%0A`；报告端按同一规则解码。TSV 内的原始身份字段不转义（用 tab 分隔）。
- `abi` 取值：`import_contract` / `group_abi` / `unavailable` / `infer` / `override`。
- `extra_ignored` 的寄存器顺序固定 `ecx,edx,eax,ebx,esi,edi`；只列目标不要求、调用点同块**可用写**
  （§4.4）、非 call r32 目标寄存器的寄存器；仅单目标 ABI 已知且 ABI 可用（auto 或 args mismatch）
  时出现。
- `| ` 之后的旧 detail 保留既有 token（`target_abs=0x...`、`pending lost after join`、
  `signature conflict at target slot ...` 等）；`target_slot=0x...` 也放 detail。没有 detail 时省略
  ` | `。目标已知单 ABI 分支不出现旧 `block head/join/save-like/entry inherited` 文本（§4.5）。
- **各失败路径的 `src/target/abi`（写死）**：

| 路径 | src | target | abi |
|---|---|---|---|
| 目标 ABI 自动/目标 ABI 可用但 args mismatch | `target` | `import`/`func` | `import_contract`/`group_abi` |
| 目标 ABI 不可用 | `target` | `import`/`func`/`code` | `unavailable` |
| 多候选 MultipleCandidates | `target` | `multi` | `unavailable` |
| form/read-plan 失败（`call(r32)`/`call(m_abs32)`） | `target` | 该点目标解析结果（import/func/code/multi/unresolved） | `unavailable` |
| form/read-plan 失败（`m_mem32`/`m_ebp32`） | `infer` | `not_attempted` | `infer` |
| 后备 Unresolved | `infer` | `unresolved` | `infer` |
| 后备 NotAttempted | `infer` | `not_attempted` | `infer` |
| override（有效） | `override` | 该点目标解析结果/`not_attempted`/`unresolved` | `override` |
| `target_index == nullptr` | 不输出前缀（S2c 旧 note） | — | — |

- 无目标解析时 note 仍是旧格式（auto 可为 `-`）；目标解析启用后 auto 也有结构化前缀。
- 例（预期形态；数字为 rev2 §29 口径）：

```
src=target; target=import KERNEL32.dll!LeaveCriticalSection; abi=import_contract; extra_ignored=ecx,edx | target_abs=0x0051D148
src=target; target=import KERNEL32.dll!ExitProcess; abi=import_contract | target_abs=0x0051D224
src=target; target=import USER32.dll!wsprintfA; abi=unavailable | target_abs=0x0051D378; contract=varargs
src=target; target=func 0x004E7F38; abi=group_abi
src=target; target=func 0x004EFE59; abi=unavailable | target_abs=0x00530390; target ABI unavailable: unknown_reasons=... width_unconfirmed
src=target; target=import KERNEL32.dll!LeaveCriticalSection; abi=import_contract | target_abs=0x0051D148; target stack slots=2 pending=1
src=target; target=multi; abi=unavailable
src=infer; target=unresolved; abi=infer | target_abs=0x0055E1B4; signature conflict at target slot 0x0055E1B4
src=override; target=import KERNEL32.dll!GetLastError; abi=override | <override note>
```

- 旧 detail 在 `manual.tsv`/`incompatible.tsv` 的 `detail` 列仍保留（目标优先失败的 detail 以目标
  身份/原因开头，后接现有 pending 说明）；`note` 只进 `indirect_calls.tsv`。

### 6.3 新 reason 与状态对应

`Reason` 追加（只追加，保持既有枚举值）：

| reason | 含义 | status | 进入 |
|---|---|---|---|
| `indirect_target_abi_unavailable` | 目标已解析，但组 ABI 不可靠/不可用，或 import 契约不可用（varargs/non-stdcall/no proto/wide/>16/无行） | `manual_unsupported` | `indirect_calls.tsv` 的 manual 行、`manual.tsv`、`incompatible.tsv`（kind=indirect_call） |
| `indirect_target_args_mismatch` | 目标 ABI 可用，但调用点参数与其不一致/不可核对：栈数不符、pending lost、push 宽度≠32、目标要求的寄存器不可用 | `manual_unsupported` | 同上 |

`auto_inferred`（无论 target 还是 fallback）与 `auto_override` 的 `reason` 列仍为 `-`；新 reason
只用于 manual。

既有 reason 保留：目标 form/read plan 失败仍是 `indirect_target_unsupported`；后备的
`indirect_signature_ambiguous` / `indirect_target_ambiguous` / `indirect_signature_unsupported`
不变；override 非法仍走现有 reason。多候选（MultipleCandidates）复用
`indirect_target_ambiguous`（status `manual_ambiguous`），不新增第三个 reason。
**单目标 ABI 已知分支**只用新 reason；旧 `indirect_signature_ambiguous` / `indirect_target_ambiguous`
/ 块首/join/save-like/entry-inherited 文本只出现在后备（§4.5）。

`indirect_target_args_mismatch` 的 status 本文取 `manual_unsupported`（目标 ABI 已知但调用点
对不上/不可核对的硬性拒绝），不采用 `manual_ambiguous`；§28.4 只固定 4 个 status 值。

发射期 snapshot 失败（§4.3）：目标 ABI 已知/已用的 plan → `indirect_target_args_mismatch`；
fallback auto → `indirect_signature_unsupported`；两者都回写 plan、补 `IncompatibleCall`
（kind=indirect_call）并保持 record/manual/incompatible 一致；override 选中 push 不可物化走
`override_errors`（exit 2），不降级。

- `manual.tsv`：目标优先 manual 点是 `call_skipped`，reason 新值；detail 带目标身份/原因；
  snapshot 降级也补一行。
- `incompatible.tsv`：`kind=indirect_call`，reason 新值；detail 带目标身份/原因；snapshot 降级
  补一行；override 无效仍按现有 fail-closed 路径（exit 2）。
- `support.hpp`：不变。
- `manifest.tsv`：5,550 组 ABI 不变；函数 status/manual_spots 可能因间接点自动而变（正常重生成）。
- 22 件输出不变，无新文件。

### 6.4 driver 输出计数（仅 target index 启用时）

在现有 `indirect_*` stdout 计数之外增加（由记录字段计算，供报告与复核）；**`target_index == nullptr`
的 S2c 对照模式不改变可见 stdout，不打印这些新计数**（§29.10）：

`indirect_target_import` · `indirect_target_group` · `indirect_target_code` ·
`indirect_target_multiple` · `indirect_target_unresolved` · `indirect_target_not_attempted` ·
`indirect_source_target_auto` · `indirect_source_target_manual` ·
`indirect_source_infer_auto` · `indirect_source_infer_manual` · `indirect_source_override` ·
`indirect_target_abi_unavailable` · `indirect_target_args_mismatch` ·
`indirect_target_worklist_failed_functions` · `indirect_target_worklist_failed_sites`。

`indirect_slot_conflicts` 保留；在 target index 启用时语义为“后备冲突槽”（resolved 跳过），
S2c 模式下仍是旧口径（77 槽）。`indirect_calls` 及 4 个 status 计数保留。

---

## 7. 实施映射（文件 / 接口 / 步骤）

### 7.1 `emit.h` / `emit.cpp`

- 追加 §2.7 的 `ImportContractState` / `TargetResolution` / `TargetAbiSource` / `EmitImportContract`
  / `EmitAbsSlot` / `EmitCodeRange` / `EmitTargetIndex`。
- `EmitInput` 加 `target_index`。
- `EmitOptions` 加 `target_worklist_update_limit`（默认 0；仅守卫/诊断）；`EmitResult` 加
  `target_worklist_failed`。
- `IndirectCallRecord` 加内部字段（`target_resolution`、`abi_source`、`resolved_ea`）。
- `Reason` 在 `IndirectTargetUnsupported` 之后追加 2 个值
  （`IndirectTargetAbiUnavailable`、`IndirectTargetArgsMismatch`）；`reason_name()` 追加对应名字
  （`indirect_target_abi_unavailable`、`indirect_target_args_mismatch`）。现有 `IndirectStatus`
  不变。
- 不改 `render.cpp`（`call_indirect` stub 已存在）；不改 `support.hpp` 生成。

### 7.2 `lower.cpp`

- 在 `Lowerer` 上增加 §2.7 的方法/数据；新增 `TargetValue` / `TargetState` 内部结构
  （含 `⊥`、具体值、`Multi`、`Unknown` 与块级 valid/bottom）。
- worklist：按 §2.3 的有限格/入队/相等停止实现；统计 in-state 改变次数；防御上界
  `18 × blocks_.size()`（或测试注入口），超限置 `target_worklist_failed`，所有可解析形态的
  `target_resolution` 为 Unresolved，NotAttempted 保持；**不**使用 64/256 硬上限。
- `run()`：`check_instruction()` 之后、`analyze_indirect_calls()` 之前调用
  `analyze_indirect_targets()`；目标解析失败（固定点上界命中）时记录标志，所有可解析形态按
  Unresolved 后备（NotAttempted 保持），不改变 pending 失败语义。`EmitInput.index == nullptr`
  时不触碰 index，import 仍可由 target index 解析。
- `infer_indirect_call()` 重构为：
  1. 现有 `indirect_target_ok` 目标表达式/形态校验；
  2. override 分支（保留现有校验/错误；选中 push 不可物化 → override_errors → exit 2）；
  3. 目标解析结果分支（§4.5，含 MultipleCandidates / form failure）；
  4. 后备分支（§5.1）。
  候选签名/旧 R-A+ 规则保留在 fallback 分支；目标分支新写一致性检查（§4.4 最近写者谓词）。
- `analyze_indirect_calls()`：目标已知时 `plan.stack_args = S`；仍消费 top `S` 个 pending；目标
  可用且一致时等于 pending 总数，故后续 pending 流与 S2c 相同（不改变既有 pending 记账）。
- `compute_push_usage()`：目标已知且 auto 时与现有 live plan 相同（消费全部 pending）；无需新
  规则，但确认 `push_needed_` 标记覆盖这些 push。
- `emit_indirect_call()`：签名参数来自 `plan`（目标或候选/override）；目标已知时寄存器/栈参数
  顺序与现有相同；目标表达式不变；无运行时检查。auto 计划的 pending snapshot 失败必须回写
  `indirect_plans_[i]`（当前取的是拷贝）：live=false、manual、reason/detail、note，并补
  `IncompatibleCall`/manual spot；record 用回写后的 plan（§4.3、§8.19）。override 选中 push
  不可物化 → `override_errors`，不静默降级。
- `record` 组装：目标解析启用时先放结构化前缀，再放 `target_abs`/detail；禁用时保持旧顺序。
  target 已知单 ABI 分支只用新 reason；旧 ambiguous 文本不混入。
- 冲突检查：仅 `target_resolution == Unresolved/NotAttempted` 时查 `conflict_slots_`。
- 目标已知时跳过旧块首/save-like/入口继承歧义检查（这些检查只属于 fallback）；**不是删除**，
  而是只在 fallback 分支执行。

### 7.3 驱动 `tests/body_emit_gen.cpp`

- 参数：`argc` 上限 4→8；第 8 个位置参数 `[import-contracts.tsv|-]`；用法文本更新。
- 加载契约（新共享解析/校验函数，见 §7.5）；提供时构造并传 `EmitTargetIndex`（import slots 全部、
  abs slots **仅非可执行 raw-backed** 且排除 IAT、code ranges 可执行段）；省略/`-` 则不传，
  S2c 兼容。TSV 的排序/版本/sha/跨字段/身份/声明名/占位规则违反 → exit 2。
- 报告/冲突：`group_indirect_conflict_slots` 跳过 resolved/Multi 记录（§5.4）；第二跑仍只针对
  后备冲突。
- 输出：不改 15 列；增加 §6.4 的 stdout 计数，且**只在 target index 启用时输出**；worklist
  失败函数/点数也在此输出。
- `regenerate.sh`：`[overrides|-] [contracts|-] [outdir]`；默认 contracts 为
  `.tmp/age-abi-all/import-contracts.tsv`、outdir 为 `.tmp/age-codegen/generated`；`contracts=-`
  走 S2c 对照，**必须传独立 outdir**（例如 `.tmp/age-codegen/s2c-compare`），不得覆盖 `generated/`；
  缺契约表时给出明确报错/说明，不静默省略。

### 7.4 生成脚本（新，非产品代码）

- `.tmp/age-abi-all/build_import_contracts.py`：读 PE 与 `.lst`，按 §3.4 生成 TSV；支持
  `--out` / `--check` / `--stats` / `--selftest`；路径参数化；不硬编码 `/Users/...`；不写 PE/`.lst`。
- **从 PE optional header 解析 import directory**（禁止硬编码 RVAs，例如普查 `common.py` 的
  `0x1c1000`）；按与 `PeImage` 相同的语义处理 `OriginalFirstThunk==0`、ordinal、重复 DLL 拒绝；
  `--selftest` 覆盖这三类分支。`--selftest` 还覆盖 `()`/`(void)`/`(int,)`/`(int,,)`、
  `__noreturn` 属性忽略、状态优先级、声明名/标签一致性。
- 输出指纹（PE sha / `.lst` sha）写入表头；脚本 `--check` 逐字节核对并核对两个 sha；`--stats`
  输出覆盖/状态/`()`/`label_mismatch` 计数。

### 7.5 共享测试头 `tests/body_emit_driver_support.h`

- 新增契约 TSV 解析：严格 10 列、表头/注释、`# age-import-contracts v1` / `# pe_sha256` /
  `# lst_sha256`、slot 严格升序唯一、`status=ok` 跨字段不变量、非 ok 占位、PE 身份核对、
  声明名提取（只取声明组名字）与 `label_mismatch` 优先级、缺失行 `NotProvided`、错误 exit 2。
- 提供纯函数（入参是期望 slot 列表/文本）供 guard 测试，不依赖 PE 文件。
- `group_indirect_conflict_slots` 增加 resolved/Multi 过滤（§5.4）。
- 这些函数只被 driver/guard 使用，不改变 emitter 公共 API；无需 CMake 改动。

### 7.6 不需要改的

`abi/`、`codegen/decode`、`codegen/ir`、`validator`、`render_support_header`、CMake、三份组 ABI
输入、PE/`.lst`。不新增 `.cpp`，因此不新增 CMake target。

---

## 8. 守卫/合成用例清单

在 `body_emit_guard.cpp` 新增 `guard_s2c_r2_target_priority()`（emitter 级）与
`guard_s2c_r2_driver_support()`（TSV/冲突/身份级），扩展 `emit_bytes` 以接收 `EmitTargetIndex`。
所有用例用合成字节 + 合成 `EmitIndex` / `EmitTargetIndex`，不依赖语料。建议断言标签（前缀 `s2c r2`）：

1. **IAT m_abs32 目标**：`call [iat_slot]`，契约 `stdcall, stack_slots=1`，pending=1 →
   `auto_inferred`；`call_indirect` 类型无 ecx/edx；note 含 `src=target`、`target=import`、
   `abi=import_contract`；record `target_resolution=Import`。
2. **IAT r32 同块**：`mov ebx, [iat_slot]; call ebx` → 同上（目标寄存器是 ebx 不改写）；
   契约 stack=0 时不需 pending。
3. **IAT r32 跨块/前驱合并**：两个前驱都装同一 IAT → `call ebx` auto；合并后不同 IAT →
   `MultipleCandidates`，`manual_ambiguous` / `indirect_target_ambiguous`，note `target=multi`
   （**不**走 R-A+ 后备）；该点加 override → auto_override。
4. **循环定点**：目标装载在循环前、循环内无写/无 clobber 目标 reg → auto；循环回边改写成别的
   具体值 → 合并为 `Multi`（manual_ambiguous）；回边改写为 `Unknown` → 合并为 Unresolved（后备）。
5. **PE 初值组函数**：非 IAT 槽初值 = 组函数 G1，`call [slot]` 或 `mov reg,[slot]; call reg` →
   `target=func`；G1 要求 ecx+stack1，调用点写 ecx、pending=1 → auto；缺 ecx 且当前函数 ABI
   不含 ecx → manual_unsupported/`indirect_target_args_mismatch`；当前函数 ABI 含 ecx 且从未写 →
   auto（入口继承）。G1 ABI 的 `unknown_reasons`/`width_unconfirmed` → `indirect_target_abi_unavailable`。
6. **栈参一致/不一致**：目标 stack 1，pending 1 → auto；pending 0/2 → manual args mismatch；
   pending lost → manual args mismatch（detail 含 `pending lost after join`）；push 宽度 16 →
   manual args mismatch。
7. **多余 ecx/edx 忽略**：import 契约无寄存器，调用点同块写 ecx/edx 且 pending 匹配 → auto；
   `ecx/edx=0`（签名不含它们）；note `extra_ignored=ecx,edx`。
8. **必需寄存器缺/目标寄存器冲突**：目标要求 edx，调用点未写 edx、无 entry 继承 → manual；
   目标要求 edx 且 `call edx` → manual（target register 不能当独立形参）。
9. **块首 / save-like 已知 ABI**：块首（非入口）`call [slot]`，pending 由前驱确定且匹配 → auto；
   `push ebx`（ebx 未写）后 `call [slot]`（stack 1）→ auto（已知 ABI 下是栈参，不按 save-like 阻塞）。
10. **目标 ABI 不可用**：组 ABI 稀疏 offsets（0,8）、stack>16、width>32、`label_only`/无 generated →
    `indirect_target_abi_unavailable`；import 契约 varargs/no_proto/non_stdcall/wide/缺失行 → 同。
11. **override 优先**：目标可 auto 的点加 override（含 ecx、stack 更小）→ `auto_override`，
   签名/调用用 override；目标不可用的点加 override → `auto_override`；invalid override 仍报错。
12. **lost/后备**：Unresolved r32 无目标写 → 现有 target ambiguous manual；Unresolved m_abs32 同槽
    不同签名 → 现有 conflict manual；m_mem32/m_ebp32 未尝试 → 现有行为且 note `target=not_attempted`；
    `target_index=nullptr` 时输出与 S2c 旧形状一致。
13. **直接 call kill**：`mov ebx,[iat]; call direct; call ebx` → ebx 保留，目标仍 Import；
    `mov eax,[iat]; call direct; call eax` → 目标 Unresolved（即使 R-A+ 仍可能 auto）；
    断言 record `target_resolution`，不只看 status。
14. **绝对槽写失效**：`mov [global_slot], imm; call [global_slot]`（PE 初值原本是组函数）→
    Unresolved；IAT 槽写同理。
15. **组外代码 C**：`mov eax, <可执行段内、不在组索引的 EA>; call eax` → `CodeOutsideGroups` →
    `indirect_target_abi_unavailable`；常量不在代码段 → Unresolved。
16. **同槽冲突范围**：相同 IAT 槽两个调用点不同调用点签名 → 仍都 auto target（不被 conflict 阻塞）；
    相同非 IAT 未解析槽两个不同候选签名 → 仍按后备 conflict manual。
17. **driver 契约 TSV**：10 列接受、`# age-import-contracts v1`/`# pe_sha256`/`# lst_sha256`
    存在、pe_sha 匹配、表头/注释、ORDINAL `#8`、status 校验；11/9 列拒绝、重复/乱序 slot 拒绝、
    未知 status 拒绝、pe_sha 不符/缺失/lst_sha 格式错拒绝、身份不符拒绝；`status=ok` 的
    `proto_conv`/`varargs`/`stack_slots`/`proto_nargs` 跨字段不变量；非 ok 占位规则；`status=ok`
    的声明名 == `listing_name`（name import 的 ok 行还须 == PE name）；非 ok/`label_mismatch` 行
    按 `abi=unavailable` 接受（不因声明名不等 exit）；`label_mismatch` 优先级、缺行 →
    NotProvided；compat 冲突分组跳过 resolved/Multi。`()`/`(void)` 的可解析原型。
18. **note 前缀解析**：断言字段顺序 `src; target; abi[; extra_ignored]`、`extra_ignored` 顺序
    `ecx,edx,eax,ebx,esi,edi`、` | ` 分隔；args mismatch 的 `abi=` 写目标 ABI 来源；form/read-plan
    失败的 `target` 取值（§6.2 表）；`target=import` 中 `;`/`|`/`%` 百分号转义与解码；旧 detail
    `target_abs=`/`pending lost` 仍在；禁用 target_index 时旧 note 不变。
19. **发射期 snapshot 降级**：构造“selected push 不能物化”的合成点，断言 plan/record/status/
    manual.tsv/incompatible.tsv 一致为 manual（不出现代码 manual 但 record auto）；**再构造两个
    间接调用（第一个降级、第二个仍被检查/记录）**，断言级联后第二个点的 plan/pending/record 不变；
    override 选中 push 不可物化 → `override_errors`（驱动 exit 2），不降级。
20. **worklist 有限格/长循环**：构造 >64 块的长链/长循环（合成字节），断言 worklist 收敛、目标
    解析正确且 `target_worklist_failed == false`；不得因块数 >64 或长循环放弃。用
    `EmitOptions.target_worklist_update_limit` 注入小上界，断言故障路径把 r32/m_abs32 置
    `Unresolved`、`m_mem32`/`m_ebp32` 保持 `NotAttempted`、函数/点计数正确。
21. **不可达块**：不可达块中的 `call(r32)`/`call(m_abs32)` 在 target index 启用时 →
    `Unresolved`（不是 `NotAttempted`）；同函数的 m_mem32/m_ebp32 仍 `NotAttempted`。
22. **间接 call 自身 kill**：`mov ebx,[iat]; call indirect; call ebx` → ebx 保留；`mov ecx,[iat];
    call indirect; call ecx`/`mov eax,[iat]; call indirect; call eax` → 目标 Unresolved（断言
    record target_resolution，不只看 status）；与 direct call kill 分开断言。
23. **写失效**：调用之后写槽仍使目标 Unresolved；8/16 位部分写落在槽内使 Unresolved；IAT 槽写
    同理；可执行段内的 dword 槽（即使值恰好像组函数 EA）→ Unresolved（`abs_slots` 不含可执行段）。
24. **manual/structural 写与自移动**：manual 写目标要求寄存器 → `indirect_target_args_mismatch`
    （不能当可用写）；structural 非 noop 写不可用；`structural_noop` 的 `mov reg,reg`/`lea
    reg,[reg]` 不 kill、不阻断入口继承。
25. **eax/隐藏写继承**：目标要求 eax，先 direct/indirect call → 不可用；目标要求 edx，先
    `cdq`/`mul`/`div` 隐藏写 → 不称入口继承（不可用）；目标要求 ecx，先同块可见写再 direct
    call → 仍可用（call 对 ecx 不算 writer）。
26. **`EmitInput.index == nullptr`**：target index 有 import、`index==nullptr` 时不解引用、不崩；
    import 目标仍由 target index 解析，组/thunk/常量目标走 Unresolved。
27. **原型 selftest/覆盖**：`()`/`(void)` = 0；`(int,)`/`(int,,)` = parse_error；`__noreturn`
    属性忽略、`ExitProcess` 仍 stdcall；`OriginalFirstThunk==0`/ordinal/重复 DLL；多 token 类型
    （`const LARGE_INTEGER`、`unsigned __int64`、`long long`、`long double`）拒绝；`LPSECURITY_ATTRIBUTES`
    不误伤；未知 typedef 4 字节/返回类型不建模写进报告。
28. **stdout/S2c 对照**：target index 启用时打印 §6.4 新计数；禁用时不打印、22 件与 S2c 旧产物
    一致；`regenerate.sh` 的 `contracts=-` 写独立 outdir，不覆盖 `generated/`。

## 9. 变异（≥3，均须机制命名并能红）

不做全局 mutation 清单条目；按现有做法临时改源、重建 guard、跑具名 CTest、恢复并比对 sha256。
建议以下分组（M2/M5/M6 拆开，覆盖 §29 的 P0/P1 机制）：

| # | 变异 | 预期红的守卫（§8 项） |
|---|---|---|
| M1 | 目标要求的寄存器把 `call r32` 目标寄存器当可用形参 | 8（target register not a separate formal） |
| M2a | 去掉 **direct** call 对 eax/ecx/edx 的 kill | 13/22（direct kill） |
| M2b | 去掉 **indirect** call 对 eax/ecx/edx 的 kill | 22（indirect kill） |
| M3 | 前驱合并不同具体值时取第一个而不是 `Multi` | 3/4（join disagreement = MultipleCandidates） |
| M4 | 目标 ABI 已知时仍把 extra ecx/edx 当冲突 | 7（extra registers ignored） |
| M5a | `varargs`/`no_prototype` 契约当作可用 | 10/17（contract unavailable） |
| M5b | 忽略 ordinal 身份（按 name 比较/错配） | 17（ordinal identity） |
| M6a | driver 冲突分组不跳过 resolved/Multi | 16/17（resolved sites not slot-conflict manual） |
| M6b | emitter 对 resolved 仍查 conflict_slots_ | 16（emitter conflict scope） |
| M7 | 目标优先仍执行旧块首/save-like 阻塞 | 9（known ABI block-head/save-like auto） |
| M8 | worklist 改回 64/256 硬上限或去掉故障映射 | 20（>64 块/长循环、worklist failure） |
| M9 | 去掉绝对槽写失效（或只查 full-width/调用前） | 23（write after/partial width/executable slot） |
| M10 | 去掉 manual 写排除或 eax 的 call writer | 24/25（manual write / eax call） |
| M11 | 把 `structural_noop` 自移动当写者 kill | 24（self-mov not writer） |
| M12 | 把 `__noreturn` 当约定，或把 `()` 判 parse_error | 17/27（`__noreturn`/`()`） |
| M13 | snapshot 降级不回写 plan/不补 incompatible（或不做级联） | 19（plan/record/manual/incompatible + cascade） |
| M14 | target index 禁用时仍打印新 stdout 计数 | 28（S2c stdout 不变） |

每条都应出现**具体断言标签**的 FAIL（不是只靠 exit code）；实现报告写清修复后的失败标签。
M6/M2/M5 的拆分按复审 P1-8；worklist 机制至少一条变异（M8）。

---

## 10. 验收 / 重生成 / 报告

```bash
cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure   # 1/1 Passed

# 1) import 契约（只读 .lst/PE）
python3 .tmp/age-abi-all/build_import_contracts.py --selftest
python3 .tmp/age-abi-all/build_import_contracts.py --check
python3 .tmp/age-abi-all/build_import_contracts.py --stats

# 2) 主输出（22 件）与确定性二跑：默认 contracts = .tmp/age-abi-all/import-contracts.tsv
bash .tmp/age-codegen/regenerate.sh
# 第二跑写 .tmp/age-codegen/.verify/，22 件 sha256 与 generated/ 全部一致后删除 .verify/
apps/age-engine/out/bin/age_engine_body_emit_gen \
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  .tmp/age-abi-all/groups.tsv .tmp/age-codegen/.verify \
  .tmp/age-abi-all/manual-overrides.tsv .tmp/age-abi-all/group-ranges.tsv - \
  .tmp/age-abi-all/import-contracts.tsv
# 16 part 逐个 c++ -std=c++20 -fsyntax-only -I generated

# 3) S2c 对照：必须写独立 outdir，不覆盖 generated/
#    实施前保留一份 S2c 修复后参考目录（例如 .tmp/age-codegen/s2c-reference/）；
#    然后 bash .tmp/age-codegen/regenerate.sh - - .tmp/age-codegen/s2c-compare
#    22 件与该参考目录逐字节比较；stdout 不出现 §6.4 新计数
```

- 22 件：`functions_00..15.cpp`、`functions.hpp`、`support.hpp`、`manifest.tsv`、`manual.tsv`、
  `incompatible.tsv`、`indirect_calls.tsv`（无新增/删除文件）。
- 语法检查 16/16；禁止词扫描照旧。
- 二跑哈希必须逐件一致；契约 TSV 是输入，不进这 22 件。
- `target_index=nullptr` 对照跑（`regenerate.sh - - <独立 outdir>`）：22 件应与实施前的 S2c 修复后
  参考目录逐字节一致，且 stdout 不打印新计数；不得覆盖 `generated/`。
- 与普查对账（建议一次性分析命令）：把 `indirect_calls.tsv` 的 `note` 目标 token 与
  `sites.tsv` 的 `target_class` 左右连接，检查 B 的 1,789 点是否全部 `target=import`、A 的 2 点
  是否 `target=func`、C/D 是否为 0；差异逐点列出。若有 collapsed/range 差异，先在报告里解释，
  不把差异静默当“目标解析错”。

### 报告 `s2c-r2-report.md` 必须有的计数口径

1. 前后 status（`auto_inferred / auto_override / manual_ambiguous / manual_unsupported`）：
   before 2,377 / 0 / 1,941 / 7；after 预计 3,652 / 0 / 364 / 309。
2. 前后 reason 分布（旧间接 reason + 新 2 个；分 status）；预计 after：
   `indirect_signature_ambiguous` 268、`indirect_target_ambiguous` 96、
   `indirect_target_abi_unavailable` 70、`indirect_target_args_mismatch` 232、
   `indirect_target_unsupported` 7。
3. 目标来源（`src=target|infer|override` × auto/manual）与状态交叉表。
4. 目标类别（import/group/code/multi/unresolved/not_attempted）与 `abi` 来源；worklist 失败
   函数/点数、不可达点数。
5. import 覆盖（§29.1）：310 import slots（307 name + 3 ordinal）/ 290 FP 形注释 / 20 no proto /
   288 ok / 1 varargs / 1 wide；B 用 171 slots/1,789 点**全部有注释**；ok 169 slots/1,720 点；
   3 ordinal；27 个 `()` 槽 / 12 B 槽 / 165 B 点；`__noreturn` 3 槽（`ExitProcess` 1 个 B 点）；
   非 import 注释忽略（口径 16 / 13）。
6. B 失败明细：69 契约不可用（67 varargs + 2 wide）+ 232 args mismatch（161 栈数 + 71 lost）；
   B auto 1,488 / manual 301；当前 B auto 212 中 7 点转 manual（`wsprintfA` 5 +
   `SetFilePointerEx` 2）；`ExitProcess` 1 点仍 auto、签名从有 ecx 纠正为无 ecx；实际以重生成
   读数为准。
7. E/F 后备：E 2,427（auto 2,134/manual 293）、F 107（auto 29/manual 78），§28.1 已裁定 A；
   F 不因目标解析取得目标 ABI，manual/auto 仍由后备规则决定。
8. 未解决：目标 unresolved/not_attempted 的构成（r32/abs/m_mem32/m_ebp32）；不可达点不得落
   NotAttempted；worklist 失败计数。
9. A/C/D：A 2（1 auto/1 ABI 不可用）、C 0、D 0；A 表 `stack_offsets=[0]` = 1 槽；
   `target_stack_n=1`。
10. 同槽冲突：77 → 1（后备口径）；`incompatible_calls` 9,676 → 8,401（间接 manual 1,948 → 673）；
    `manual.tsv` 行数前后，并说明目标自动化导致的 pending spot 变化。
11. 生成样例（B auto、B varargs manual、ExitProcess 无 ecx、A auto/unavailable、后备、override、
    args mismatch、form failure、multi）。
12. 守卫/变异读数（失败标签）、22 件二跑哈希、16 part syntax-only、具名 CTest；S2c 对照与
    实施前参考目录的 22 件哈希/独立 outdir。
13. `.tmp/age-abi-all/import-contracts.tsv` 的文件 sha256、`--stats` 输出、脚本 `--check`/`--selftest`
    读数；PE/`.lst` sha。
14. 不做的/已裁定后置项（§11.13/§11.16）；无阻塞待裁点。

---

## 11. 风险、局限与后置项（无阻塞待裁点）

1. **call-clobber 双口径（§27.6 / §28.2 已裁定）**：生成代码的 direct/indirect call 是 C++ 调用，
   调用者的 ecx/edx 本地变量不被改写；但目标解析按标准 ABI 对所有 `Op::Call` 在 call 后 kill
   eax/ecx/edx、保留 ebx/esi/edi（§28.2）。所以目标解析看到的“调用后值”可能比生成代码实际保留的
   更少。本设计**不改**调用点证据/生成代码的寄存器口径，也不引入 call-boundary 重扫；差异写报告。
   B 的 r32 目标寄存器全是 ebx/esi/edi（190 edi/142 esi/88 ebx），kill 口径不影响 B 覆盖；
   受影响的是 A/E/F 的少量跨 call 目标，保守地走后备。
2. **`.lst` 原型可信度**：全部契约来自 IDA 数据注释，**未按微软文档逐条核验**；脚本只做语法/
   约定/属性/变参/宽度/身份/声明名核对。`.lst` 的转写/反汇编误差会直接变成契约误差。
   §29.1 已裁定 `__noreturn` 等属性忽略；`()`/`(void)` = 0 参。宽度分类是启发式：已知宽/聚合
   token 在按值类型中任意出现即拒，其余 typedef 假定 4 字节；C++/Windows 里未知的按值聚合
   typedef 可能漏判；**返回类型本轮不建模**。语料目标里唯一命中的按值宽类型是 `SetFilePointerEx`
   的 `LARGE_INTEGER`。若将来发现误判，用 override 按点修正，或扩展黑名单（作为后置 hardening）。
3. **组内函数 ABI 的可靠性门（§28.3 已裁定）**：本文复用 direct-call 的 `call_gate_reliable` +
   连续栈/宽度/≤16；**不额外要求 `abi_source=auto`**。语料唯一的 A 类“不一致”点
   （`___DestructExceptionObject`）因此是“目标 ABI 不可用”，不是“extra edx 冲突”。若将来
   要求只接受 `abi_source=auto` 或接受任意 generated（含 unknown_reasons），那是另一次裁决，
   不在本轮。
4. **E 仍占多数**：目标解析新增 auto 主要来自 import（1,488）；E 的 2,427 点仍靠 R-A+（auto
   2,134），F 107 点也仍靠后备。目标优先不是“全量静态解析”；不要在报告里把它写成 E 已解决。
5. **A 组只有 2 点**：组内函数目标解析/目标 ABI 一致性（包括必需寄存器、入口继承、目标寄存器
   冲突）在语料上没有大样本验证，只有合成守卫。A 的 2 点中还有 1 点目标 ABI 不可用。
6. **collapsed/ndisasm 与 range**：目标解析只看 emitter 实际解码到的指令（驱动提供的 ranges +
   sidecar），不看 `.lst` 的全部行；普查对 770 个 collapsed 点用了 ndisasm。若目标装载指令不在
   实际 ranges 内，实现会比普查少解析（落到后备）。验收必须与 `sites.tsv` 对账，逐点解释差异；
   不把 ndisasm 加进产品。
7. **PE 初值/运行期写**：`abs_slots` 只用**非可执行** raw-backed section 的 PE 镜像初值；只对
   **本函数**的显式绝对写做失效（含调用之后、部分宽度重叠）。其他函数、指针写、loader 写、
   重定位/ASLR 后的值不跟踪。IAT 身份按 import 表，不按 PE 初值；IAT 的 PE 初值是 hint/name RVA
   （本镜像，不是 thunk 入口/可调用 EA）；代码 thunk 入口来自 `EmitIndex.imports`（329 个 group
   入口）。IAT 槽若被运行期改写也不感知；IAT 槽在 PE 中可写（普查 1,797 点所在槽可写），本设计
   以静态身份为准。
8. **非 import 原型注释**：`.lst` 的非 import 地址函数指针原型（含 `0x55E1B4` 等 F 目标槽、C++
   类型描述符）一律忽略；具体数量随解析口径（普查正则 16 / 设计解析器形状 13），不进入合同覆盖。
   若误当 import 契约会制造错误目标 ABI；脚本/报告显示 ignored 计数，驱动 identity 核对失败关闭。
9. **状态/来源表达（§28.4 已裁定）**：保留 4 个 status，来源/身份/ABI/extra 走 note 前缀；
   不新增 `auto_target` 第 5 个值。消费方若只读 status 看不出 target/fallback，需要读 note。
10. **F 的处理（§28.1 已裁定 A）**：`Unresolved`/`NotAttempted` 全部走 R-A+，F 现有 29 个 auto
    保留；§27.1 的“F 保持 manual”作废，不新增 F 子类检测器。详见 §5.2。
11. **call kill（§28.2 已裁定）**：目标解析内所有 `Op::Call`（direct/indirect）都 kill
    eax/ecx/edx、保留 ebx/esi/edi；不改变生成代码/调用点证据口径。B 的目标 reg 是 ebx/esi/edi，
    不受此口径影响。
12. **§27.3 的旧 1,721 点**：未计 `ExitProcess` 的 `__stdcall` 属性；§29.1 更正后 B stdcall 点
    1,722，按宽度去掉 `SetFilePointerEx` 2 点 → 可用 1,720。`wsprintfA`（67）与
    `SetFilePointerEx`（2）仍 manual；`ExitProcess`（1）自动、无 ecx。这是 §29.1 的覆盖口径，
    不是待裁项。
13. **import 级 override（后置，不在本轮）**：只有按调用点的 `indirect-overrides.tsv`；一个
    import 原型错/缺影响很多点时需逐点 override。是否新增“import 契约 override/人工行”将来另裁；
    本轮不新增第二套覆盖机制，以免破坏“TSV 确定性生成”和来源审计。
14. **`abs_slots` 大小**：只取非可执行 raw-backed section 后约 145,792 个 dword（约 1.2 MB，
    按 8 byte/项），驱动构造一次、emitter 二分；不是每个函数的分析开销。若仍担心内存，可改成
    只收集被引用槽的稀疏表（需额外解码扫描，后置可选项）；本文取简单静态表。
15. **多候选的保守性（§28.7/§29.7 已裁定）**：`Multi` 只是“目标不唯一”的标记，不保留候选集、
    不比较候选身份/ABI、不折叠同身份；语料 D=0。两条路径装载两个不同 IAT slot、但实际指向同一
    import 时也按 `MultipleCandidates` manual（保守）；不做同身份折叠。
16. **后置/未做**：间接 jmp（443 条）仍 manual；SSE/x87/栈帧类仍不做；不做 points-to/对象/vtable/
    类型/跨函数；不做运行时目标校验/句柄表；不把 import ABI 放进 5,550 `manifest.tsv`；不
    修改解码器/ABI 数据/CMake；不 commit。返回类型不建模、未知 typedef 宽度按 4 字节（报告写明）。
17. **worklist 防御上界命中**：按 §2.3 的 `18×块数` 上界只作防御；命中时把可解析形态置
    `Unresolved` 并计数/报告（`EmitResult.target_worklist_failed`、驱动 stdout），不静默放弃，
    NotAttempted 保持。设计期预计 0 个函数/0 个点；实现后以实际计数为准。

---

## 附录 A：关键读数复现

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

# 普查汇总（目标分类/ABI 对比）
python3 .tmp/age-codegen/target-resolution-census/summarize.py

# 目标映射（PE import / .lst / 分组表）
python3 .tmp/age-codegen/target-resolution-census/resolve.py

# S2c-r2 预期计数（设计期联表；原型解析按 §3.4：忽略 __noreturn 属性、()=0）
python3 - <<'PY'
import csv, collections, re, sys
sys.path.insert(0, '.tmp/age-codegen/target-resolution-census')
import common
lst = common.parse_lst(); pe = lst['pe']
sites = {int(r['call_ea'], 16): r for r in csv.DictReader(
    open('.tmp/age-codegen/target-resolution-census/sites.tsv'), delimiter='\t')}
gen = {int(r['call_ea'], 16): r for r in csv.DictReader(
    open('.tmp/age-codegen/generated/indirect_calls.tsv'), delimiter='\t')}
def has_fp(c):
    # 允许 __stdcall __noreturn *Name 这种多个 __* 的声明组。
    return re.search(r'\(\s*(?:__\w+\s+)*\*', c) is not None
protos = {}
for slot in pe.iat:
    matches = [c for c in lst['data_comments'].get(slot, []) if has_fp(c)]
    if matches: protos[slot] = matches[0]
def top_args(p):
    idx = p.find(')(')
    if idx < 0: return None
    args, parts, cur, depth = p[idx + 2:-1], [], '', 0
    for ch in args:
        if ch in '([<{': depth += 1
        elif ch in ')]>}': depth -= 1
        if ch == ',' and depth == 0:
            parts.append(cur.strip()); cur = ''
        else:
            cur += ch
    if cur.strip(): parts.append(cur.strip())
    return parts
def contract(slot):
    p = protos.get(slot)
    if not p: return 'no_prototype', None
    args = top_args(p)
    if args is None: return 'parse_error', None
    if args == ['void']: args = []
    if any(a == '...' for a in args): return 'varargs', None
    params = [a for a in args if a != '...']
    mg = re.search(r'\(\s*([^)]*)\)\s*\(', p)
    group = mg.group(1) if mg else ''
    known = [x for x in re.findall(r'__\w+', group)
             if x in ('__stdcall', '__cdecl', '__fastcall', '__thiscall',
                      '__vectorcall')]
    if not known: return 'non_stdcall', None
    if len(set(known)) > 1: return 'parse_error', None
    if known[0] != '__stdcall': return 'non_stdcall', None
    wide = re.compile(r'\b(LARGE_INTEGER|ULARGE_INTEGER|__int64|LONGLONG|'
                      r'ULONGLONG|DWORD64|QWORD|FILETIME|SYSTEMTIME|POINT|'
                      r'RECT|SIZE|MSG|MMCKINFO|JOYINFO|JOYINFOEX|'
                      r'SECURITY_ATTRIBUTES|OVERLAPPED|GUID|LUID|VARIANT|'
                      r'PROPVARIANT|double|float|struct|union)\b')
    for a in params:
        if '*' in a or '[' in a: continue      # 指针/数组参数 4 字节
        if wide.search(a): return 'wide_or_aggregate', None
    if len(params) > 16: return 'too_many_args', None
    return 'ok', len(params)
c = collections.Counter()
for cea, r in sites.items():
    g = gen[cea]; cls = r['target_class']
    lost = 'pending lost after join' in g['note']
    if cls == 'B':
        k, n = contract(int(r['slot'], 16))
        if k != 'ok': c['B_abi_' + k] += 1
        elif lost: c['B_args_lost'] += 1
        elif int(g['stack_args']) != n: c['B_args_count'] += 1
        else: c['B_auto'] += 1
    elif cls == 'A':
        c['A_auto' if r['target_ea'].lower() == '0x4e7f38' else 'A_abi_unavailable'] += 1
    elif cls in ('E', 'F'):
        c[cls + '_' + g['status']] += 1
print(c)
print('protos', len(protos),
      collections.Counter(contract(s)[0] for s in pe.iat))
PY
```

（上面的脚本是设计期联表口径；最终以实现后的 driver stdout / `s2c-r2-report.md` 与
`build_import_contracts.py --stats` 为准。）
