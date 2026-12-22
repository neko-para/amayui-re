# AGE codegen 只读普查：Top Pattern 与 `sub_4370D0` 型 shared-call / cross-block push

- 日期：2026-12-22
- 基线：`d2af48d5`（`emitted_auto=2830`、`emitted_local_manual=2445`、`manual_function=275`、`manual_rows=32632`）
- 数据源：`apps/age-engine/generated/manual.tsv`、`manifest.tsv`、`functions_*.cpp`；辅以只读取证 `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 与 `apps/age-engine/src/codegen/emit/lower.cpp`
- 只读声明：本次未修改任何仓库跟踪文件、未运行 `cmake --build`；仅生成本报告。

## 口径

1. `manifest.tsv` 共 5,550 行：`emitted_auto=2830`、`emitted_local_manual=2445`、`manual_function=275`（`proc=3813`、`collapsed=1676`、`label=61`）。
2. `manual.tsv` 共 32,632 行，其中：
   - **32,357 行**属于 `emitted_local_manual` 函数（涉及 2,445 个函数）——是真正的 local manual spot；
   - **275 行**属于 `manual_function` 的 `whole_function` 行（`frame_register_read=155`、`frame_modified=98`、`unsupported_control_flow=20`、`decode_failed=2`）。
   下文不特别说明时，spots / 函数均指 **32,357 local spots / 2,445 个 `emitted_local_manual` 函数**。
3. **纯阻塞（pure blocker）定义**：对每个 `emitted_local_manual` 函数取其 manual spots 的 distinct `reason` 集合。若集合恰好为 `{R}` 或 `{R, call_args_unconsumed}`，则记为 reason `R` 的一个纯阻塞函数。它表示「该函数目前没有任何其他 reason 类别的阻塞」；注意这是基于 reason 集合的代理指标，真正翻盘仍需重跑 emitter 验证（修掉一类后可能暴露新的后续诊断）。

---

## 一页结论

- **单因杠杆第一梯队**：`callee_abi_unsupported`（127 个纯阻塞函数）与 `pop_without_push`（108 个纯阻塞函数），明显高于按 spot 数看上去最大的 `call_args_unconsumed`（7,823 spots 但 **0 个纯阻塞函数**，它只是 manual call 的伴生标记）。
- 2,445 个 `emitted_local_manual` 中，**609 个函数（24.9%）** 仅差一个 reason（或其 + `call_args_unconsumed`）就能从 reason 集合上看不出其他阻塞；其中 447 个是单 reason，162 个是 `{R, call_args_unconsumed}`。
- `push_cross_block` 共 **1,339 spots / 329 个函数**；严格仅 `{push_cross_block}` 或 `{push_cross_block, call_args_unconsumed}` 的函数为 **0 个**。把「pending 在汇合点丢失」直接导致的级联 reason 算进来后，全量为 122 个函数；其中真正的「多前驱各自 push、汇合到同一个 call」且所有 push 缺失都由**等 arity 汇合**解释的函数有 150 个，而其中 reason 集合完全落在这套级联里的有 **63 个**。
- `sub_4370D0` 正是典型的 **3-way 等 arity（每条臂 pending 6 个 dword = 2 个保存寄存器 + 4 个调用实参）汇合到同一间接 call（`SetFilePointer`）**：18 条 `push_cross_block` + 1 条 `indirect_target_args_mismatch` + 2 条 `pop_without_push`。
- **建议**：这类 shared-call 汇合 push 的纯收益上限较小且实现要动 `pending` 数据流/值级 phi——**暂按「有限可留手动」处理，不专门做 2-way 窄规则**；若未来因别的原因把 pending 升级为带值的 SSA/phi 栈，可顺带覆盖（等 arity 汇合可覆盖到最多 63 个级联纯阻塞函数；仅 2-way 走窄规则最多 48 个）。

---

## 1. 当前主要影响自动生成的 Pattern 总账

### 1.1 按「纯阻塞函数数」排序的 Top 12 reason

> 排名 12 出现两类并列（都是 12 个纯阻塞函数），故表中给出 13 行。
> `单因 / 伴 cau` = 纯阻塞函数中 `{R}` 与 `{R, call_args_unconsumed}` 的个数。

| 排名 | reason | local spots | 涉及函数 | 纯阻塞函数 | 单因 / 伴 cau | 典型子形态 | 代表 EA（纯阻塞函数） |
|---:|---|---:|---:|---:|---:|---|---|
| 1 | `callee_abi_unsupported` | 1,175 | 670 | **127** | 25 / 102 | `call(sym)`（1141）为主、少量 `jmp(rel)`（34）；detail 为 `callee signature unreliable`，子因：`unknown_reasons=control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed`、`type_unconfirmed`、`width_unconfirmed`、`extent_incomplete`；102/127 伴生 `call_args_unconsumed`（被跳过的 call 旁挂起的 push） | `0x0041A200 sub_41A200`（`esp_stack_unconfirmed`，单因）；`0x004051A0 sub_4051A0`（`type_unconfirmed` + 3×cau） |
| 2 | `pop_without_push` | 2,646 | 1,002 | **108** | 108 / 0 | `pop(r32)`（2644）、`pop(m_abs32)`/`pop(m_ebp32)` 各 1；detail 统一为 `pop with no matching push`；常见于 prologue push 未被识别/未配对的 epilogue pop，或 pending 在跨块处丢失后的残留 pop | `0x004015F0 sub_4015F0`（1 spot）；`0x00402C70 sub_402C70`（3 spots） |
| 3 | `atomic_op` | 209 | 141 | **61** | 61 / 0 | `lock:xadd(m_mem32,r32)`（128）、`lock:cmpxchg(m_mem32,r32)`（78）、`lock:or`/`lock:and`（各 2/1）；detail `atomic prefix`，action `placeholder` | `0x00480030 sub_480030`；`0x00482D70 sub_482D70` |
| 4 | `indirect_jump` | 117 | 104 | **55** | 55 / 0 | `jmp(m_mem32)`（87）、`jmp(r32)`（27）、`jmp(m_abs32)`（3）；detail `indirect jump not lowered`（114）、`stack pointer adjusted before iat jmp`（3） | `0x004034E0 sub_4034E0`；`0x00441E10 sub_441E10` |
| 5 | `call_args_mismatch` | 2,401 | 1,252 | **38** | 0 / 38 | `call(sym)`（1813）、`jmp(rel)`（588）；两类子形态：① `pending stack args N != declared slots M`；② `sparse stack offsets [4]`（如 declared slots 2、pending 2）；**全部 38 纯阻塞函数都伴生 `call_args_unconsumed`** | `0x00406C70 sub_406C70`（sparse `[4]`）；`0x0040A8A0 sub_40A8A0`（同型） |
| 6 | `string_op` | 249 | 128 | **38** | 38 / 0 | `rep:movsd()`（187）、`rep:stosd()`（31）、裸 `stosd()`（24）、`rep:pause()`（4）、`repne:scasb()`（2）、`rep:stosw()`（1）；detail `string instruction` | `0x0040BE10 sub_40BE10`；`0x0040C5C0 sub_40C5C0` |
| 7 | `fp_or_vector` | 6,048 | 180 | **36** | 36 / 0 | x87 4,927、MMX 914、SSE 178、gp 29（Double 返回 call 的 x87 栈高问题）；detail：`x87 stack height not statically determined`（4867）、`floating-point/vector state`（1092）、`x87 instruction has no native double lowering`（60）。spot 数大但集中在少数函数（约 23 spots/函数） | `0x00403500 sub_403500`（33 spots）；`0x00421EA0 sub_421EA0`（38 spots） |
| 8 | `op_unsupported` | 295 | 128 | **31** | 31 / 0 | `ror(r32,imm)`（98）、`movsd()`（76）、`xchg(m_mem32,r32)`（63）、`shld(r32,r32,imm)`（15）、`sahf()`（13）、`rcr(r32,imm)`（8）；detail `unsupported op unclassified`（280）/`unsupported op shld`（15） | `0x0042CBE0 sub_42CBE0`；`0x0042F040 sub_42F040` |
| 9 | `shift_variable` | 462 | 87 | **30** | 30 / 0 | `shl(r32,r8)`（228）、`shr(r32,r8)`（148）、`sar(r32,r8)`（85）、`rol(r32,r8)`（1）；detail `variable shift count` | `0x00403D70 sub_403D70`；`0x004187B0 sub_4187B0` |
| 10 | `indirect_signature_ambiguous` | 229 | 175 | **26** | 11 / 15 | `call(r32)`（180）、`call(m_mem32)`（37）、`call(m_abs32)`（8）、`call(m_ebp32)`（4）；detail：`pending lost after join`、`save-like pending push esi/edi`、`ecx inherited from entry (never written)`、`signature conflict at target slot 0x0055E1B4` | `0x00403200 sub_403200`（`ecx inherited`，单因）；`0x00408620 sub_408620`（slot conflict + 3×cau） |
| 11 | `unknown_target` | 199 | 140 | **15** | 14 / 1 | `jmp(rel)`（134）、`call(sym)`（35）、`jnz(rel)`（16）、`jz(rel)`（13）、`jnle(rel)`（1）；detail `target 0x... is not in the group index`（166 + 2 带 pending）、`conditional target ... is not a decoded block`（30） | `0x0041354C label_0041354C`；`0x004E9B50 remloop` |
| 12= | `esp_relative` | 1,221 | 743 | **12** | 12 / 0 | `mov(r32,m_esp32)`（570）、`fstp(m_esp32)`（399）、`fstp(m_esp64)`（118）、`sub(m_esp32,imm)`（36）；detail `stack-pointer-relative memory` | `0x0047B960 sub_47B960`；`0x004805E0 sub_4805E0` |
| 12= | `indirect_target_ambiguous` | 96 | 70 | **12** | 9 / 3 | `call(r32)`（96）；detail `target register eax/edx/ecx inherited (no same-block write)`，可叠加 `call at block head/join` | `0x0041C7C0 sub_41C7C0`（单因）；`0x00407B20 sub_407B20`（+3×cau） |

**合计**：上述表覆盖 589 个纯阻塞函数；剩余 6 个 reason 共 20 个纯阻塞函数（`flag_label_between=7`、`frame_slot_unknown=5`、`indirect_target_args_mismatch=3`、`flag_prev_not_adjacent=3`、`frame_indexed=2`）；总纯阻塞函数 **609**。

### 1.2 几个关键读法

- **最大 spot 数 ≠ 最大杠杆**：
  - `call_args_unconsumed`：7,823 spots / 1,393 funcs，但单独出现 0 次，纯阻塞函数 **0**；
  - `call_arg_missing`：3,436 spots / 1,008 funcs，纯阻塞 **0**；
  - `push_surplus`：2,171 spots / 754 funcs，纯阻塞 **0**；
  - 它们主要是「call 已被别的 reason 判为 manual」的伴生记录（push 被 manual call 消耗、缺参、多余 push）。
- `fp_or_vector` 的 spot 数（6,048，约 19% 的 local manual spots）与纯阻塞函数数（36）严重不成比例：它集中于 x87 栈高未静态确定的少数大函数（如 `0x00403500`、`0x00421EA0` 各 30+ spots），适合作为「消 spot」目标，但不是「翻函数」杠杆。
- `callee_abi_unsupported`：670 个函数涉及、127 个纯阻塞（其中 102 还是 `callee_abi_unsupported + call_args_unconsumed`）。这是当前单一自动翻盘收益最大的口子。
- `pop_without_push`：1,002 个函数涉及、108 个纯阻塞（全部单因），是第二大。它常与 prologue push / epilogue pop 配对识别相关，单点修复可能同时覆盖大量「单因」函数。

### 1.3 全量 reason 表（emitted_local_manual 口径）

| reason | local spots | 涉及函数 | 纯阻塞函数 | 纯阻塞函数中的该 reason spots |
|---|---:|---:|---:|---:|
| `callee_abi_unsupported` | 1175 | 670 | 127 | 185 |
| `pop_without_push` | 2646 | 1002 | 108 | 177 |
| `atomic_op` | 209 | 141 | 61 | 73 |
| `indirect_jump` | 117 | 104 | 55 | 59 |
| `call_args_mismatch` | 2401 | 1252 | 38 | 53 |
| `string_op` | 249 | 128 | 38 | 50 |
| `fp_or_vector` | 6048 | 180 | 36 | 1828 |
| `op_unsupported` | 295 | 128 | 31 | 85 |
| `shift_variable` | 462 | 87 | 30 | 83 |
| `indirect_signature_ambiguous` | 229 | 175 | 26 | 26 |
| `unknown_target` | 199 | 140 | 15 | 15 |
| `esp_relative` | 1221 | 743 | 12 | 28 |
| `indirect_target_ambiguous` | 96 | 70 | 12 | 17 |
| `flag_label_between` | 128 | 89 | 7 | 8 |
| `frame_slot_unknown` | 1178 | 168 | 5 | 6 |
| `indirect_target_args_mismatch` | 216 | 148 | 3 | 6 |
| `flag_prev_not_adjacent` | 68 | 35 | 3 | 5 |
| `frame_indexed` | 143 | 25 | 2 | 3 |
| `call_args_unconsumed` | 7823 | 1393 | 0 | 0 |
| `call_arg_missing` | 3436 | 1008 | 0 | 0 |
| `push_surplus` | 2171 | 754 | 0 | 0 |
| `push_cross_block` | 1339 | 329 | 0 | 0 |
| `arg_address_taken` | 236 | 66 | 0 | 0 |
| `flag_prev_no_produce` | 161 | 75 | 0 | 0 |
| `form_unsupported` | 103 | 34 | 0 | 0 |
| `indirect_target_unsupported` | 7 | 5 | 0 | 0 |
| `indirect_target_abi_unavailable` | 1 | 1 | 0 | 0 |

---

## 2. `sub_4370D0` 与「共享 call、前驱分支分发 push」场景

### 2.1 `sub_4370D0` (`0x004370D0`) 的具体证据

- manifest（`apps/age-engine/generated/manifest.tsv:1002`）：
  - `status=emitted_local_manual`、`primary_reason=push_cross_block`、`manual_spots=21`
  - `reasons=indirect_target_args_mismatch=1;pop_without_push=2;push_cross_block=18`
  - `abi_source=auto`、`cleanup=Callee`、`ret_imm=20`、`extent_complete=true`
- manual.tsv 中 `0x004370D0` 共 21 行（约 `manual.tsv:6494` 起）：
  - 18 行 `push_cross_block`：`push(r32)` / `push(imm)`，detail 为 `pending push not consumed before block end @<块尾EA>`，分别落在三个汇合前驱块的块尾：`@0x004370F9`、`@0x0043710A`、`@0x0043711D`；
  - 1 行 `0x0043711E call`：`form=call(m_abs32)`、`reason=indirect_target_args_mismatch`、`detail=target stack slots=4 pending=0; pending lost after join`；
  - 2 行 `pop_without_push`：`0x00437133 pop edi`、`0x00437136 pop esi`。
- 生成代码（`apps/age-engine/generated/functions_03.cpp:532-634` 附近）：
  - 入口块 `L_004370D0` 计算分支条件后，分别到 `L_004370E6`（`0x004370E6` 分支）、`L_004370FB`、`L_0043710C`；
  - 三个分支块各自 `goto L_0043711E`，每个块尾部挂 6 条 `// MANUAL ... push: push_cross_block` 注释（三条臂的 detail 块尾分别为 `0x4370F9`、`0x43710A`、`0x43711D`）；
  - 汇合块 `L_0043711E` 只有 `// MANUAL @0x0043711E call: indirect_target_args_mismatch` + placeholder；
  - 结尾 `L_00437133` / `L_00437136` 两个 epilogue `pop` 变成 `pop_without_push`。
- 原始反汇编（`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:86143-86210`）：
  - `0x4370D6 push esi`、`0x4370D7 push edi`（保存寄存器，**所有分支共享**）；
  - 三路分支各自再 push **4 个 dword 实参**：
    - `0x43710C`（arg3==0）：`push 0; push 0; push ecx; push edx`（`0x437118/119/11C/11D`）
    - `0x4370FB`（arg3==1）：`push 1; push 0; push edx; push eax`（`0x437104/106/108/109`）
    - `0x4370E6`（默认）：`push ecx; push ecx; push eax; push ecx`（`0x4370EF/F3/F7/F8`）
  - 三路汇合到 `0x43711E call SetFilePointer`（原始反汇编显示为间接 import call，经 `m_abs32`）；该调用实际需要 **4 个栈参数**（`target stack slots=4`），但 pending 在 join 处被清成 `pending=0`；
  - 函数 epilogue 的 `pop edi` / `pop esi` 又因 pending 丢失而找不到对应 push。
- **机制根因**（`apps/age-engine/src/codegen/emit/lower.cpp`）：
  - `compute_pending_flow`（约 5532-5658 行）规定：汇合点只有在**所有可达前驱的 `pending_out` 逐项完全相等**时才继承 pending，否则 `pending_in=∅` 并标记 `pending_join_conflict`（注释 P1.7）；
  - 之后 `pending_lost_` 沿 CFG 传播，间接 call 在 `0x43711E` 得到 `pending=0`，`evaluate_call_gate` / 间接调用计划看到 `stack slots=4 pending=0; pending lost after join`（约 6890-6920 行）；
  - 块尾未被后继继承的等待 push 由 `clear_pending_with_spots`（约 7545 行）逐条记成 `push_cross_block`（detail `pending push not consumed before block end @<at_ea>`），故 `0x4370D6`/`0x4370D7` 两条共享 push 在三个前驱块中各记一次（2×3 + 每臂 4×3 = 18 条 spots，存在同一 spot 在多前驱重复记录）。
- 也就是说：`0x4370D6/0x4370D7` 的 `push esi/edi` 是先于分派的公共保存 push；三臂各自 push 等量（4 个）但**值不同**的实参；这是「等 arity 多路汇合到同一 call」的标准样例。

### 2.2 `push_cross_block` 全量统计

在 `emitted_local_manual` 的 2,445 个函数中（`manual.tsv` 按 reason 与 detail 统计）：

- **`push_cross_block` 共 1,339 spots，涉及 329 个函数**（全部 `class=gp`、`action=placeholder`）。
- 形态：`push(r32)=829`、`push(imm)=482`、`push(m_ebp32)=24`、`push(m_abs32)=2`、`push(m_mem32)=2`（r32/imm 占 1,311/1,339 ≈ 97.9%；含内存操作数的 push 仅 28 spots，分布在 12 个函数）。
- detail 分类：
  - `pending push not consumed before block end`：**1,291 spots / 305 函数**（主形态：块尾 pending 未被任何后继继承；含汇合冲突与分支出口不一致）；
  - `pending push cleared by stack update`：**48 spots / 29 函数**（结构性 esp 更新/栈重置清空 pending；与汇合 push 不是同一类）。

### 2.3 「多前驱各自 push、汇合到同一个 call」精确规模

口径：从 `functions_*.cpp` 解析每个函数的 `L_xxxx` 块与 `goto`/条件 `goto` 得到 CFG；对每个 `push_cross_block` 块，若其后继是 **入度 ≥2 的 join 块**，且该 join 块本身或其后**单后继链**上出现 call（逗号 `guest_fn_*`/`rt::shim_*`/manual call 注释），则把这些 push 归因为「shared-call / diamond push」。

**总量**：这类 join-call 归因的 `push_cross_block` 共 **1,021 spots / 210 个函数**（占 `push_cross_block` 总量 1,339 spots / 329 函数的 76% / 64%）。按 join 的前驱形态拆分：

| 前驱形态（到达同一 call 的 join） | push_cross_block spots | 涉及函数 | join 数 | 备注 |
|---|---:|---:|---:|---|
| 所有前驱都 push 且**等 arity**，2-way | 644 | 143 | 171 | 对应「2-way 相等 arity 的 phi-push」候选 |
| 所有前驱都 push 且**等 arity**，N-way（3–7 路） | 198 | 36 | 37 | `sub_4370D0` 属此类（3-way，每臂 6 个 pending dword） |
| 所有前驱都 push 但 **arity 不等** | 79 | 9 | 10 | 需更复杂的深度对齐，不适合简单 phi-push |
| 仅**部分**前驱 push（另一路 0 push 或 arity 差别使部分前驱无 pending） | 100 | 46 | 49 | 典型为循环回边/单侧 push，语义上不是对称 phi |
| **合计（join-call 归因）** | **1,021** | **210** | **267** | 全量函数集合；同函数可有多个 join |

- 「所有前驱都 push」的函数并集 = **174 个**（其中等 arity 172 个：2-way 143 + N-way 36，去重后；9 个含不等 arity）。
- 其余 256 `push_cross_block` spots（104 个函数，含与上述重叠的函数）来自 `pending push cleared by stack update` 或块尾未传播但不直接汇入 join-call 的情形。
- 只被「等 arity 汇合」解释全部 `push_cross_block` spots 的函数（即函数内没有一个 `push_cross_block` 是 stack-update/其它形态）有 **150 个**；其中仅 2-way 等 arity 的为 **120 个**。

### 2.4 仅被这类 shared-call / cross-block push 阻塞的函数有多少？

先给最严格口径，再给「pending 丢失级联」口径（两者都列出避免把级联误当独立 blocker）：

1. **严格纯阻塞：`{push_cross_block}` 或 `{push_cross_block, call_args_unconsumed}` → 329 个函数中 0 个。**
   - 原因：pending 在 join 处丢失后，汇合 call 的 pending 变为 0，必然再触发 call 侧诊断（direct call → `call_args_mismatch` + `call_arg_missing`；manual/indirect call → `indirect_target_args_mismatch`/`indirect_signature_ambiguous`/`indirect_target_ambiguous`，以及后续 `pop_without_push`/`push_surplus`/`call_args_unconsumed`）。因此 `push_cross_block` 从不孤立出现。
2. **最小级联集合 `{push_cross_block, pop_without_push}`**：全 329 函数中有 **17 个**（其中 7 个属于 join-call 类，其余是未汇入 call 的汇合/其它块尾）。
3. **把 pending 丢失的直接后果全部闭合的级联集合 C2**：
   ```
   C2 = { push_cross_block,
          call_args_unconsumed, call_arg_missing, call_args_mismatch,
          pop_without_push, push_surplus,
          indirect_target_args_mismatch, indirect_signature_ambiguous,
          indirect_target_ambiguous }
   ```
   （不包括独立的 `callee_abi_unsupported`、`fp_or_vector`、`atomic_op`、`shift_variable`、`esp_relative`、`frame_*`、`flag_*` 等。）
   - 全部 329 个 `push_cross_block` 函数中，reason 集合 ⊆ C2 的有 **122 个**。
   - 所有 `push_cross_block` spots 都能由等 arity join-call 解释的 150 个函数中，reason 集合 ⊆ C2 的有 **63 个**（含 `sub_4370D0`）；
   - 仅 2-way 等 arity join-call 全部解释的 120 个函数中，reason 集合 ⊆ C2 的有 **48 个**。
   - 「所有前驱都 push（含不等 arity）」的 174 个函数中，reason 集合 ⊆ C2 的有 **71 个**（等 arity 172 个中也是 71 个）。
4. 因此，**真正「仅被 shared-call / cross-block push 这一族阻塞」而不能 `emitted_auto` 的，按最贴近事实的 C2 级联口径是 63 个「全部 spots 为等 arity join-call push」的函数（若只认 2-way 则 48 个）**；若放宽到「只要有至少一个 join-call push 且其余 reason 均在 C2 内」为 87 个左右（旧分类里的 212 个 join-call 函数中 87 个 ⊆ C2；口径微差见上表）。

### 2.5 建议：有限可留手动，还是做 2-way 等 arity phi-push 窄规则？

**建议：当前按「有限可留手动」处理，不专门为 2-way 等 arity 做窄规则。**

依据：

- **收益上限明确但不大**：
  - 2-way 等 arity 全部解释且无其他 blocker：**48 个函数**，占 2,445 个 `emitted_local_manual` 的 **1.96%**，占 609 个纯阻塞函数的 7.9%；
  - 把 N-way 等 arity（含 `sub_4370D0`）一起做：**63 个函数**，占 2,445 的 **2.58%**，占 609 的 10.3%；
  - 即使扩展到「所有前驱都 push」的 C2 口径也只有 71 个函数（2.9%）；而且这还是 reason-set 代理上限，真正翻盘数量需重跑 emitter 才能确认。
- **实现成本 / 风险高**：
  - 当前 `pending` 是不带值的指令索引栈，汇合语义刻意 fail-closed（所有前驱 `pending_out` 完全相同才传播，否则整个清空并置 `pending_lost`）。要支持 phi-push，需要把 pending 改为**带值的槽位**、在每个前驱出口把 push 值快照成独立变量、在 join 处按前驱生成 phi/选择，并把 consume 逻辑（direct call gate、typed import、indirect call 的 stack slot 映射、`__stdcall` callee cleanup、epilogue pop 配对、`push` 的 32-bit 宽度约束）一并打通。
  - 这条改动会触碰 `compute_pending_flow`、`compute_push_usage`、`evaluate_call_gate`、间接调用计划与 emission 的块尾 flush 等多处 fail-closed 关键路径；为了 48–63 个函数（约 2%–2.6%）引入值级 SSA 语义，回归风险与维护成本不成比例。
  - 且等 arity join 函数共 172 个，其中只有 63 个（36.6%）没有其他独立 blocker；其余 109 个仍会被 `fp_or_vector`/`atomic_op`/`shift_variable`/`callee_abi_unsupported` 等卡住，进一步稀释收益。
- **机会成本**：同样的工程投入用于 `callee_abi_unsupported`（127 纯阻塞函数）或 `pop_without_push`（108 纯阻塞函数）杠杆明显更高。
- **如果未来要做**：不要按「2-way only」写死特例，而应作为**通用 pending 值级化 / stack phi** 的一部分实现；覆盖条件至少要求：
  1. join 所有前驱都有 pending push 且 arity 相等（先覆盖 2-way 143 函数，再扩到 N-way 36 函数；不等 arity 与单侧 push 继续 fail-closed 留 manual）；
  2. push 值以块内快照变量保存，仅在 32-bit `push(r32)`/`push(imm)`（必要时含 `m_*`）上启用；
  3. 保持间接调用目标的原有 fail-closed 歧义规则，避免把 `pending lost after join` 的歧义误判为可推断签名。
  在该通用机制出现前，把这 63 个函数视为**有限、可接受的手动残留**更稳妥。

---

## 附：复现方法摘要（只读）

- 统计脚本读取 `apps/age-engine/generated/manifest.tsv`、`manual.tsv`，用 `func_ea` 分组；`status=emitted_local_manual` 共 2,445 个函数、32,357 行 local spots。
- CFG 由 `apps/age-engine/generated/functions_*.cpp` 的 `L_<HEX>: { ... }` 块与 `goto L_<HEX>;` 解析得到（含 `proc` 与 `collapsed`，共 5,489 个函数块结构）；manual 注释行给出 `push_cross_block` 所在块与 spot EA。
- `sub_4370D0` 生成代码：`functions_03.cpp:532` 起；manifest：`manifest.tsv:1002`；反汇编：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:86143-86210`。
- emitter 机制代码：`apps/age-engine/src/codegen/emit/lower.cpp`（`compute_pending_flow` 约 5532 行、`clear_pending_with_spots` 约 7545 行、pending-lost 细节约 6913/7020/7398 行、块尾 flush 约 9290-9315 行）。
