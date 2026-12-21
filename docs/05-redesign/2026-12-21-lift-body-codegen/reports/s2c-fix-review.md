# S2c 间接调用 — 复审后修复轮（独立、非实现者）

日期：2026-12-21。对象：`impl-s2c-indirect` 修复轮（未 commit；HEAD `75e5b935`）。
方法：读 `decisions.md` §24/§25/§26、`s2c-indirect-report.md`、`emit/{emit.h,lower.cpp}`、
`tests/body_emit_{gen,guard}.cpp`、`tests/body_emit_driver_support.h`、`generated/`；具名构建/CTest；
独立合成字节 harness（直接链接 `out/` 的 emit 库，不依赖新守卫）；临时改源做变异与计数对照（全部从
`/tmp/review-s2c-backup/` 恢复并核对 sha256）；驱动实际跑 override TSV 正反例；全量两次到 `/tmp`；
16 part `-fsyntax-only`；禁用词 token 扫描。
范围：`emit/**`、两份 body_emit 测试、新增 `body_emit_driver_support.h`、`.tmp/age-codegen/` 的
`OUTPUT.md`/`decisions.md` §24.2/报告。`git status` 里 CMake/decode/ir/validator 的未提交 diff 仍是
S1a/S2a 遗留（内容无 indirect/override/lost 字样）；本轮未改 ABI 数据/解码器/validator/CMake，无 commit。

**结论：放行**。§26 的 P0/P1/P2 合同项全部满足；当前 22 件产物、账目、确定性、守卫、源哈希均正确；
未发现影响当前语料的 P0/P1。另记录 1 个**非阻断** P2 潜在项（lost 传播的 64 次迭代上限，当前 5,550 组
0 命中）和 1 个报告措辞小疵；建议在 S2c-r2 前顺手处理，不阻塞本轮。若父级要求“lost 传播对任意 CFG
严格成立”，则 P2-1 应升为必修（本轮以当前 22 件产物与 §26 验收范围为放行判据）。
（后续修复轮已关闭 P2-1/P2-2，见文末「复审后修复轮 2」。）

## 问题表

| 严重度 | 文件:行 | 判据 / 证据 | 建议 |
|---|---|---|---|
| **P2 潜在（非阻断）** | `apps/age-engine/src/codegen/emit/lower.cpp:4270-4296` | lost taint 的 CFG 传播是 `while (lost_changed && lost_iterations++ < 64)`，超限后静默退出，没有像 `pending_fixed_point_failed_`（`lower.cpp:4231`）那样 fail-closed，也没有记录失败标志。合成反例：入口 `test; jz C; push 0x11; jmp C`（双前驱 pending 不一致）→ C 经 N 个逐块向低地址跳转的 preserving 块链 → `0x401100` 的 `push 0x33; call [0x12345678]`。N=63 实测 `manual_ambiguous`（detail/note `pending lost after join`）；**N=64 实测 `auto_inferred`、stack_args=1**（应为 manual）。当前 5,550 组插桩统计未收敛次数为 **0**，故 22 件产物不受影响。 | 改用 worklist（或把上限提高到与块数同阶并配 fail-closed：未收敛时把 lost 全置真/标记 `pending_lost_failed_`）；若保留为已知限制，写进报告与守卫注释，并补“长反向链”合成守卫。 |
| **P2 文档（非阻断）** | `.tmp/age-codegen/s2c-indirect-report.md:59-62` | “128 个 manual 点的 note 文本从 `pending incomplete at join` 改为 `pending lost after join`（或去掉旧块级 join 原因）”只覆盖了 old→new / old→none；按修复前/后 `indirect_calls.tsv` 实测 128 = **73** old→new + **24** old→none + **31** 原来无 join 原因、新增 lost 原因。总数 128 正确。 | 改为“73 改文本、24 去掉旧 join 原因、31 新增 lost 原因”，或直接说“128 个 manual 点的 note 发生变化”。 |

**必修清单（本轮阻断项）：无。**

## 已核实的 §26 修复项

### 1. P0：join pending lost 的后继传播与解除条件

实现核对：

- `simulate_pending_lost`（`lower.cpp:4157`）与 `analyze_indirect_calls`（`lower.cpp:4771` 起）都按
  “结构性 `clears_pending` / 非 override 的 call / ret（以及非内部 jmp）解除；override 只消费自己的
  `stack_args`，剩余 pending 与 lost 保留；push/pop/jcc 保留 lost”处理，与 `simulate_pending`
  （`lower.cpp:4123`）的 pending 模型一致。
- `compute_pending_flow` 的 lost 数据流：`in_lost = pending_join_conflict_[b] || any(pred.out_lost)`，
  `out_lost = simulate_pending_lost(b, in_lost)`；无冲突但某前驱 lost 时仍传播（`lower.cpp:4275-4294`）。
- `infer_indirect_call` 在 `pending_lost` 时追加 `IndirectSignatureAmbiguous / "pending lost after join"`
  （`lower.cpp:4684-4688`），record note 与 manual detail 都带该语义。

独立合成测试（frameless，generated ABI，直接 `emit_function`）：

| 用例 | 字节/结构 | 实测 |
|---|---|---|
| A（复审原字节） | 0x401000：`85 C0 74 07 68 01… EB 05 68 02… 85 C0 74 08 90 90 FF 15 78 56 34 12 C3`（join 0x401010，call 0x401016） | call 0x401016 `manual_ambiguous`；spot detail=`pending lost after join`；record note 同 |
| B（多前驱） | 0x401000 `test; jz P2; push 0x11; jmp X`；P2 测试/分支到 X 与 J；X 是 pending 冲突块→jmp J；J 的另一前驱 pending_out 与 X 相同（均空） | J 的 call 仍 `manual_ambiguous`、note `pending lost after join`；说明“前驱 lost、另一前驱不 lost 但 pending_out 相同”不会漏传播 |
| C（call 解除） | 同 A 的 join；后继块先 `call 0x401000`（此处 manual unknown_target），再 push 0x44 + call | 后继间接 call `auto_inferred stack_args=1`；前驱两个隐藏 push 在 0x401004/0x40100B 为 `push_cross_block` 手工 spot，未被静默丢弃 |
| D（循环/反向边） | join（X）→ 循环头 H（preds=X 与回边）；H 内先 lost 点 call（0x401025）、再 `add esp,4` 清栈、再 push+call（0x401033）、`jnz H`；出口块 push+call（0x401042） | 0x401025 `manual_ambiguous`（lost）；0x401033 `auto_inferred stack_args=1`；出口 0x401042 `auto_inferred stack_args=1` |
| E（同 pending_out 不误报） | 0x401000 push 0x11；`test; jz P` 与 fallthrough jmp 都到 P（两条前驱 pending_out 相同） | P 的 call `auto_inferred stack_args=2` |
| F（override 保留 lost） | join 后继块：override call 0x401014（stack_args=0）后，同块另一个非 override 间接 call 0x40101A | 前者 `auto_override`（override 信任）；后者 `manual_ambiguous`、note `pending lost after join` |
| G（manual 间接 call 解除） | join 后继块：非 override 间接 call 0x401014（lost→manual）后 push 0x44 + call 0x40101F | 前者 `manual_ambiguous`；后者 `auto_inferred stack_args=1` |

全量点核对：修复前→后 81 个 `auto_inferred→manual_ambiguous` **全部**带 `pending lost after join`；
25 个 `manual_ambiguous→auto_inferred` 均不带 lost note；manual 侧共 185 个点带 lost note。

### 2. 计数差异解释成立（已独立复现）

临时把 lost 的解除改成**只保留结构性 `clears_pending`**（去掉 simulate/analyze 中 call/jmp/ret 的
`lost=false`），重建生成器并输出到 `/tmp`：

- `auto_inferred=2,123`；与修复前逐点比较：**317 个 auto→manual、7 个 manual→auto**（净 −310）。
  这正是上一轮复审的“317”，报告写成 −310 是扣除了 7 个逐指令跟踪带来的 manual→auto。
- 恢复 call（同时保留 ret/jmp 保持原实现）后为 **2,377（净 −56）**，即 81 auto→manual、25 manual→auto。
- 只去掉 ret/jmp 的 `lost=false`、保留 call 解除时仍为 **2,377**：ret/jmp 是块终态，对计数无影响；
  −310→−56 的差异实际来自 **call 解除**。
- 语义一致性：现有 pending 模型对任何 call 都 `pending.clear()`（`simulate_pending`），因此 call 后
  丢失的“隐藏 pending”不再属于编译器 pending 列表是新 push 的实参栈顶；前驱中被截断的隐藏 push 已在
  前驱块尾作为 `push_cross_block` spot 记录（用例 C 实测），不是静默丢弃。故 call 后解除 lost
  与 pending 语义一致，反例不成立。

### 3. P1：严格 9 列 override TSV

- `body_emit_driver_support.h:65-170` 的 `parse_indirect_overrides_text` 要求数据行恰好 9 列；表头行
  （前两列 `call_ea/ecx`）与 `#` 注释跳过；末尾 note 可为空；重复 `call_ea`、非法 0/1、stack_args>255
  拒绝。
- 真实驱动实测（非只守卫）：8 列 → exit 2 `expected 9 tab-separated fields`；带表头 + 9 列（空 note）
  → exit 0、`indirect_auto_override=1`；10 列/7 列 → exit 2；重复 call_ea / stack_args>pending /
  call_ea 不是间接调用点 → 均 exit 2。
- 用法（`body_emit_gen.cpp:644`）、错误文案、`OUTPUT.md:24-26`、`decisions.md:571-572`、
  `s2c-indirect-report.md:238-240` 均为“严格 9 列”。driver 与 guard 都 `#include
  "body_emit_driver_support.h"`，无第二份解析器。

### 4. P2：守卫、排序与共享头

- 跨块 override：只变异 `simulate_pending` 的 `if (ov != nullptr)` 分支为不消费/清空（改为
  `if (false && ov != nullptr)`，不动其它同名位置）→ guard **红 4 条**，全部是
  `s2c fix cross-block override keeps pending` 族；说明守卫确实锁住了该分支。当前实现本身正确
  （0x40100C 消费 p1，后继 0x401012 仍见 p0）。
- 冲突分组：`group_indirect_conflict_slots` 遍历全部带 `has_abs_target` 的 record（含
  manual_ambiguous/manual_unsupported 候选与 override 定义），按槽升序返回；把 manual 候选排除的
  变异 → guard 红 1 条（`s2c driver conflicts: manual + override form one conflict`）。
  全量从 `indirect_calls.tsv` 复算：全记录分组 77 个冲突槽，与驱动 stdout/报告一致。
- `emit.h:215-219` 已注明 `indirect_conflict_slots` 必须升序且 `run()` 内防御排序；`lower.cpp:6189-6196`
  实际 `sort` + `unique`。去掉该排序/去重的变异 → guard 红 3 条
  （`s2c fix conflict slots sorted` 族）。
- driver 与 guard 使用同一共享头；driver 的冲突分组/解析改动都在头内，guard 直接测头，且真实驱动
  已另行实测。tsv 解析接受 8 列表头（按前两列识别）不影响“数据行严格 9 列”的合同。

### 5. 报告措辞

- `s2c-indirect-report.md:158-162, 357-360` 已改正入口点归因：`0x004F094A` 是 slot `0x0051D0D0`
  签名冲突、`0x00506A04` 是 target 寄存器 `eax` inherited；与 `indirect_calls.tsv` 实读一致。
- 已明确“不能声称生成文本逐字不变”（仅在“入口不按块首”这一局部规则下计数不变）；未再出现
  “产物不变”的错误说法。
- 小疵见问题表 P2-2（128 个 note 变化的构成描述不全）。

### 6. 产物状态与代码卫生

- 22 件存在（16 part + `functions.hpp` + `support.hpp` + `manifest.tsv` + `manual.tsv` +
  `incompatible.tsv` + `indirect_calls.tsv`）。
- `indirect_calls.tsv`：**4,325** 数据行 / 15 列，按 `(func_ea, call_ea)` 升序；
  status = **2,377** auto_inferred / **1,941** manual_ambiguous / **7** manual_unsupported /
  **0** auto_override；reason 分布与报告一致。
- `manual.tsv` **50,165** 数据行、`incompatible.tsv` **9,676** 数据行；1,948 个 indirect_call manual
  spot 与 1,948 个 `kind=indirect_call` 的 incompatible 行按 `(func_ea, ea, reason)` 完全一一对应；
  443 个 `indirect_jump` manual-only；旧 reason `indirect_call` = **0**。
- 22 件哈希与 `s2c-fix-final-hashes.txt` 全部一致；源文件 6 个哈希与
  `s2c-fix-final-src-hashes.txt` 全部一致。
- 两跑（`/tmp/review-gen-a|b`）逐字节相同，且与 `generated/` 相同。
- 16 part 逐个 `-fsyntax-only`：**16/16** 通过。`support.hpp` 的 `call_indirect` 0/1/2/8 参调用
  单独编译通过。禁用词按 token 口径扫描 22 个 C++/hpp：**0** 命中。
- `git status` 只有既有的 5 个 S1a/S2a 修改和 4 个 S2c 新增路径；`.verify/` 未残留；无未预期文件；
  HEAD 未动、无 commit。
- 代码未引入 points-to/对象/vtable/复杂分析；lost 传播只是布尔 CFG 数据流。

## 实测变异（全部已还原）

还原基准：`lower.cpp` sha256 `95471d10…`、`body_emit_driver_support.h` sha256 `22320a81…`；每次还原后
`sha256sum -c` 通过并重建/重跑具名 CTest 绿；`generated/` 内容未变。

| # | 变异 | 实测 | 说明 |
|---|---|---|---|
| 1 | `simulate_pending` 的 override 分支 `if (false && ov != nullptr)` | guard red 4 条（cross-block override 族） | 只改该一处；证明 P2 跨块 override 守卫覆盖 `simulate_pending` |
| 2 | 共享 TSV 解析允许 8 列（`fields.size()!=9 && !=8`，note 安全取值） | guard red 2 条（`8 columns rejected` 等） | 证明 P1 严格 9 列守卫生效 |
| 3 | lost 后继传播 `if (false && out_lost[p])` | guard red 5 条（join successor lost 族） | 证明 P0 后继传播守卫生效 |
| 4 | 冲突分组跳过 manual/manual_unsupported record | guard red 1 条（manual+override conflict） | 证明保守口径守卫生效 |
| 5 | `analyze_indirect_calls` 结构性清栈处去掉 `lost=false` | guard red 4 条（join reset recovers auto 族） | 证明逐指令清栈恢复守卫生效 |
| 6 | `run()` 去掉 `conflict_slots_` 的 sort+unique | guard red 3 条（conflict slots sorted 族） | 证明防御排序入口守卫生效 |
| 7 | 只保留结构性 `clears_pending` 解除（去 call/jmp/ret 的 lost clear） | 生成 `auto_inferred=2,123`；修复前→变异 317 auto→manual / 7 manual→auto | 复现报告 −310 与复审 317；非守卫变异 |
| 8 | 只去 ret/jmp 的 lost clear（保留 call 解除） | 生成仍 `auto_inferred=2,377` | 证明 ret/jmp 是终态，计数差异来自 call |
| 9 | lost 传播加非收敛 stderr 插桩 | 5,550 组 **0** 次未收敛 | 支持当前语料不受 P2-1 影响 |
| 10 | 长反向链 N=63 vs N=64 | N=63 `manual_ambiguous`；N=64 `auto_inferred stack_args=1` | 发现 P2-1（阈值边界） |

## 最终干净重建读数

- `cmake --build apps/age-engine/out --target age_engine_body_emit_guard age_engine_body_emit_gen --parallel 4`
  → exit 0。
- `ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure`
  → **1/1 Passed**；`age_engine_body_emit_guard` 直接运行 → `all checks passed`。
- 干净重建后生成到 `/tmp/review-gen-final2` 与 `generated/` 逐字节一致；22 件哈希一致。
- 汇总读数：`manual_spots_local=49,830`、`manual_rows=50,165`、`incompatible_calls=9,676`、
  `indirect_calls=4,325`、`indirect_auto_inferred=2,377`、`indirect_manual_ambiguous=1,941`、
  `indirect_manual_unsupported=7`、`indirect_slot_conflicts=77`。
- 只跑了改动面具名的两个 target 与 `^age-engine-body-emit$` CTest；未跑全量 CTest/pnpm。

## 结论与建议

**放行**：本轮 P0 后继 lost 传播（含多前驱、循环、结构性清栈/call 解除、override 保留）、P1 严格 9 列、
P2 守卫与排序/共享头、报告入口归因与“产物不变”删除，均有独立实测证据；当前 22 件账目正确、确定性、
可编译、无禁词、无未预期改动。

非阻断建议：

1. P2-1：把 lost 传播改成 worklist（或加 `pending_lost_failed_` 并 fail-closed），补“长反向链”合成守卫；
   当前语料 0 命中，不影响本轮放行。
2. P2-2：修正报告 128 个 note 变化的构成描述。
3. 可选守卫：目前“call 解除 lost”和“override 保留 lost”只有本次独立合成用例覆盖，CTest 守卫未直接锁住；
   若后续要防回归可各加一条。


---

# 复审后修复轮 2（P2-1 / P2-2 收口复核，2026-12-21）

对象：上节 P2-1（lost 传播 64 轮上限静默 fail-open）与 P2-2（报告 128 个 note 措辞）的后续修复。
仍不 commit；HEAD `75e5b935`。改动：`lower.cpp` 的 lost 传播改为 worklist 固定点 + 防御性
fail-closed；`tests/body_emit_guard.cpp` 新增 `guard_s2c_lost_convergence()`；报告 128 构成改写。
三个源/报告哈希与 `s2c-fix2-final-src-hashes.txt` 全一致；22 件哈希与
`s2c-fix-final-hashes.txt`、`s2c-fix2-final-hashes.txt` 全一致（产物逐字节不变）。

**结论：P2-1、P2-2 均已关闭；本轮放行，无新 P0/P1/P2。**

## P2-1：worklist + fail-closed

实现核对（`lower.cpp:4263-4334` 一带）：

- 删除 `lost_iterations++ < 64` 的 sweep 上限；改为显式 worklist（初始所有块入队；`pending_lost_` /
  `out_lost` 变化时把可达后继重新入队；`queued` 去重）。
- `relaxation_limit = count + edge_count + 1`；超限时 `converged=false`，随后
  `pending_lost_.assign(count, true)` fail-closed（全部块按 lost 处理，块内结构性清栈仍可恢复）。
- 单调性成立：join conflict 是永久种子、`simulate_pending_lost(false)` 恒为 false，每块最多一次
  false→true 变化；`count + edge_count + 1` 足以覆盖“每块一次 + 每条边一次”的重新入队。

独立实测：

- 沿用上节的长反向链 harness（0x401100 起始 70 块逐块向低地址跳转；入口双前驱在最高地址合流）：
  `N=58/60/62/63/64/65/66/70` **全部**为 `manual_ambiguous` 且 note 含 `pending lost after join`；
  修复前 N≥64 会变 `auto_inferred`。N=64–70 的边界已过。
- 上节自造 A–G 用例（原 join 字节、多前驱同 pending_out、循环/反向边、call 清栈、同 pending_out
  不误报、override 保留 lost、manual call 解除）全部保持原判。
- 全量 5,550 重新生成到 `/tmp/review2-gen-a|b`：两跑逐字节一致、与 `generated/` 一致；counts
  2,377 / 1,941 / 7 / 0、manual 50,165、incompatible 9,676、conflict slots 77 与修复前相同
  ⇒ 当前语料未触发 fail-closed，且 worklist 与旧实现产物完全一致。

新守卫与变异：

- `guard_s2c_lost_convergence()` 覆盖：① 反向 70 块链（入口无关 call 必须仍 auto；远端 call 必须
  `manual_ambiguous` + `pending lost after join`）；② 正向 70 块长链（远端 lost call 为 manual；
  结构性清栈后恢复 `auto_inferred stack_args=1` 并断言生成形状）；③ 循环/回边（header lost call
  manual、清栈后 auto）。
- 变异“回到旧的 64 轮 fail-open”（`relaxation_limit=64` 且禁掉 fail-closed 赋值）→ guard **红 3 条**
  （reverse far call manual/detail、forward far call manual）。
- 变异“`relaxation_limit=64` 但保留 fail-closed” → guard **红 1 条**（`entry call stays auto`：
  全 lost 会保守地把入口无关调用也变 manual），证明 fail-closed 分支确实生效。
- 变异后均已从 `/tmp/review2-backup/` 恢复；`lower.cpp` sha256
  `9736cc7d…`、`body_emit_guard.cpp` sha256 `5bdc44ab…` 与
  `s2c-fix2-final-src-hashes.txt` 一致，重建后 CTest 绿。

## P2-2：报告 128 构成

报告 `s2c-indirect-report.md:61-63` 已改为：73 个 old→new、24 个 old→none、31 个新增 lost；
按修复前/后 `indirect_calls.tsv` 逐点复算仍为 73/24/31（合计 128），与修复前结论一致。

## 最终干净重建读数

- 具名构建 `age_engine_body_emit_guard` + `age_engine_body_emit_gen` → exit 0；
  `ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure` → **1/1 Passed**；
  guard 直接运行 → `all checks passed`。
- 干净重建后生成到 `/tmp/review2-final`，与 `generated/` 逐字节一致；22 件哈希与
  `s2c-fix2-final-hashes.txt` 一致；`generated/` 与上轮 `s2c-fix-final-hashes.txt` 也一致。
- 16 part `-fsyntax-only` **16/16**；禁用词 token 扫描 **0** 命中；无未预期文件；
  `git status` 与上轮相同（仅既有的 S1a/S2a 修改 + S2c 新增路径）；HEAD 未动、无 commit。
- 只跑了具名两个 target 与 `^age-engine-body-emit$`；未跑全量 CTest/pnpm。

## 必修清单

**无。** P2-1（64 轮 cap）与 P2-2（报告措辞）均已关闭；未发现新的 P0/P1/P2。
