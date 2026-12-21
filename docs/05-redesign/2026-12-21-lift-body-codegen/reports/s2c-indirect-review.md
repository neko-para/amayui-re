# S2c 间接调用复审（独立、非实现者）

日期：2026-12-21。对象：`impl-s2c-indirect`（未 commit；HEAD `75e5b935`）。
方法：读 `emit/**`、两份 body_emit 测试、`generated/`、decisions §24、报告；具名构建/CTest；驱动输出到 `/tmp`；临时改源做变异后全部还原（含守卫源码）。
范围：`emit/**` 与 `tests/body_emit_{gen,guard}.cpp` 为 S2c 新增面；`git status` 里 CMake/decode/ir/validator 的未提交 diff 是 S1a/S2a 遗留（Not/Imul/Adc/Movsx 与 build target），不含 indirect/override 标识；无 commit。

**结论：不放行**（1 个 P0 静默欠计 + 1 个 9 列合同偏差 + 2 个守卫缺口 + 1 处报告不准确）。

## 问题（按严重度）

| 严重度 | 文件:行 | 问题 | 判据 / 证据 | 建议 |
|---|---|---|---|---|
| **P0 阻断** | `apps/age-engine/src/codegen/emit/lower.cpp:4192-4220, 4609-4614` | `pending_join_conflict_` 只标**当前块**；join 的后继块（非块首）不继承“pending 已丢失”，其中的间接调用仍按截断后的 pending 自动推断。§24.1.2 要求“pending 未因 join 丢失”，§24.1.5 也把“多前驱且 pending 不确定”判 manual。 | 临时合成守卫（已还原）：函数 0x401000 字节 `85 C0 74 07 68 01 00 00 00 EB 05 68 02 00 00 00 85 C0 74 08 90 90 FF 15 78 56 34 12 C3`；join 在 0x401010，fallthrough 块 0x401014 的 call 0x401016 实测 `auto_inferred`、stack_args=0、spots=2，应为 manual。全量临时测量（已还原）：把丢失标记传播到后继（遇结构性 `clears_pending` 解除）后，最终 pass 的 2,433 个 auto_inferred 中有 **317** 个处于 lost 状态；不解除则为 **447**。当前产物把这些点都标成了 auto。 | 在 pending flow 增加 lost taint 并传播到后继，明确清除条件（至少结构性清栈/return；保守可直到函数尾）；`infer_indirect_call` 对 lost 点记 `manual_ambiguous`（detail 如 `pending lost after join`）；补“join 后继块”合成守卫，重算 22 件与报告计数。 |
| **P1 合同偏差** | `apps/age-engine/tests/body_emit_gen.cpp:700-703` | TSV 解析接受 **8 或 9 列**（note 可省），但 §24.2/报告/OUTPUT.md 与错误信息都写 9 列；错误信息自称 `expected 9`。 | 实测：8 列 `0x004010D5 0 0 0 0 0 0 1`（制表符分隔）→ exit 0、`auto_override=1`；7 列、10 列 → exit 2 `expected 9 tab-separated fields`。不是静默错值，但校验口径与合同不一致。 | 二选一并统一：严格 9 列（保留末尾空 note 的解析规则），或明确 note 可选并同步改 decisions §24.2、报告、OUTPUT.md、用法与错误文案。 |
| **P2 守卫缺口** | `apps/age-engine/src/codegen/emit/lower.cpp:4132-4145`；`apps/age-engine/tests/body_emit_guard.cpp:2832-2859` | `simulate_pending` 的 override 分支（跨块保留多出 pending）没有守卫覆盖；现有测试 #9 只测**同块**第二次调用。 | 把 `simulate_pending` 中该处 `ov` 置 `nullptr`（不误改 `infer_indirect_call` 的同名行）→ guard **exit 0**、0 条 FAIL；当前实现本身正确（临时跨块用例：override 0x40100C 消费 1 个，后继块 0x401013 仍见 p0，`auto_inferred stack_args=1`）。 | 补跨块 override 保留守卫（并可加一条变异），锁住 pending 流/发射一致。 |
| **P2 守卫/API** | `apps/age-engine/tests/body_emit_gen.cpp:1174-1198, 667-762`；`apps/age-engine/src/codegen/emit/emit.h:215-220`；`lower.cpp:4636-4638` | driver 的冲突分组（按绝对地址、含 manual 候选与 override）、TSV 解析与 exit 2 不在 CTest 守卫内；且 `indirect_conflict_slots` 注释未写“必须有序”，emitter 却用 `binary_search`。 | guard 只直接测 `emit_function`（传入现成 `conflict_slots` 与内存 override）；driver 变体（只算 auto+override）跑全量会把 slots 77→60、auto 2,433→2,475（+42）、local spots 49,712→49,566、incompatible 9,620→9,578，guard 不会因此变红（只有全量哈希/账目会）。 | 在 `emit.h` 注明 sorted，或在 `run()` 内排序；若 driver 分组/TSV 需长期守住，加一条驱动级用例；否则在报告明确只靠全量哈希人工核验。 |
| **P2 报告不准确** | `.tmp/age-codegen/s2c-indirect-report.md:71-73, 267-269` | 两个入口点（call_ea==func_ea）并非都“入口继承/目标继承”：0x4F094A 是签名冲突 0x51D0D0，0x506A04 才是 target eax inherited。若严格按“任何块首”，二者 detail/note 会多出 `block head/join`，产物文本不是完全不变（计数不变）。 | `indirect_calls.tsv` 实读：0x4F094A `manual_ambiguous` reason `indirect_signature_ambiguous` note `signature conflict at target slot 0x0051D0D0`；0x506A04 `indirect_target_ambiguous` note `target register eax inherited`。 | 接受“入口不按 join”（无前驱、pending 确定），但修正报告措辞；不要说“产物不变”。 |
| **P2 潜在（无现产物影响）** | `apps/age-engine/src/codegen/emit/lower.cpp:4369-4400` | 入口继承与 save-like 使用函数线性地址顺序的 `visible_reg_written_before`，不按可达/支配关系；兄弟块里写过同名寄存器即可屏蔽入口继承/save-like 歧义。 | 代码审查；当前全量比对 manifest `ecx/edx=1` 而 `indirect_calls.tsv` 对应列为 0 的 auto 行为 **0**，故本轮未造成 auto 误判；无守卫。 | 若要收紧，至少按可达/支配判定；否则作为已知限制写入报告/守卫注释。 |

## 实测变异

临时改 `lower.cpp`/`body_emit_guard.cpp` → 重建 guard → 运行 → 还原；每次 `lower.cpp` 还原后 sha256 `443322a5…`，guard 源 `20a50bd9…`。

| # | 变异 | 实测 |
|---|---|---|
| 1 | 去掉 `call r32` 目标寄存器排除（`cand_edx` 去 `!target_reg_edx`） | FAIL `s2c indirect target register excluded: shape ...` |
| 2 | 忽略同槽冲突（`if (false && ...binary_search...)`） | FAIL `s2c indirect slot conflict: no live call` |
| 3 | override 不生效（`infer_indirect_call` 内 `ov = nullptr`） | exit 1，18 条 FAIL（与报告一致）；注意同名行在 `simulate_pending` 的第一处改写为 `nullptr` **仍绿**（见上表 P2 守卫缺口） |
| 4 | 栈参顺序反（`pending_[k]` 替代 `pending_[n-1-k]`） | FAIL `s2c indirect override live: shape ...` |
| 5 | 无效 override 不报错（`if (false && !err.empty())`） | FAIL `s2c indirect override error: stack_args exceeds pending` |
| 6（新） | Fn 类型形参顺序错（反转 `param_decls`） | FAIL `s2c indirect r32 stack ecx edx: shape ...` |
| 7（新） | save-like 判定失效（`push_is_save_like` 返回 false） | FAIL `s2c indirect save-like ebx: no live call` |

最终干净重建后：`ctest -R '^age-engine-body-emit$'` 1/1 Passed，guard 全通过；源哈希与还原前一致。

## 我认为对了的 3 件事

1. **推断形状与真实语料对上了**（抽 5 点对 `.lst`/生成码）：0x40193A `call edx`→`call_indirect<...ecx,arg0>(edx, ecx, p1)`（目标 edx 排除、ecx 来自同块 `mov ecx,esi`、arg0=最后 push）；0x403FC4 `call SetRectEmpty`→`rt::rd32(0x0051d37c)`；0x4300CF `call [ebp+var_10C]`→`rt::rd32(rt::frame_base()+0xfffffef4)` 且 ecx + 3 个栈参按 p17/p16/p15；0x511E75 `call [eax+8]`→`rt::rd32(eax+0x8)`+ecx；0x40148C 冲突槽落 manual+incompatible。
2. **输出/账目完整且确定**：22 件；`indirect_calls.tsv` 4,325 数据行/15 列、按 `(func_ea,call_ea)` 排序；status 2,433 auto_inferred / 1,885 manual_ambiguous / 7 manual_unsupported / 0 auto_override；1,892 条 manual 与 incompatible 一一对应（manual-only 443 全是旧的 indirect_jump）；`manual.tsv` 旧 `indirect_call` 0。22 个文件哈希与 `s2c-indirect-final-hashes.txt` 全一致；干净二跑字节全同；16 part 逐个 `-fsyntax-only` 通过；support 的 `call_indirect` 0/1/2/8 参编译通过；禁词按 token 口径 0 命中（子串命中仅为 MANUAL 注释里的 guest 助记符 `stmxcsr`）。
3. **override fail-closed 与核心变异成立**：不存在 call_ea、重复 call_ea、`stack_args>pending`、目标 read plan 失败均 exit 2；有效 override 0x4010D5 生成 `call_indirect<...arg0...>(edi, p0)`、`auto_override=1`；跨块多出 pending 保留当前实现正确；实现者 5 个变异按正确落点均红，新变异 6/7 也红，源恢复后 CTest 绿。

## 是否放行 + 必修清单 + 两个裁决点 + 下一步

**不放行**：先修 P0。若父级明确把 §24.1 的 join 规则收窄为“只检查当前块”，可改为有条件放行；但这会留下 317–447 个 auto 点的静默欠计风险，且必须同步改 decisions、报告与守卫——我不建议。

**必修**
1. P0：join pending-loss taint 向后续块传播；补后继块合成守卫；重生成并更新 counts/report。
2. P1：TSV 9 列口径统一（严格 9 列或明确 note 可选并改文档/错误信息）。
3. 守卫：补跨块 override 保留（`simulate_pending`）守卫；修正报告入口点/“产物不变”表述；`emit.h` 明确 `indirect_conflict_slots` 有序或 `run()` 内排序。

**裁决点 1（冲突签名集）**：**保留当前保守口径**（某绝对槽所有 `call(m_abs32)` 候选签名 + override 定义都参与）。实测只算 auto_inferred+override 时，冲突槽 77→60、auto_inferred 仅 2,433→2,475（+42）、local spots 49,712→49,566、incompatible 9,620→9,578；为 42 个点引入“manual 候选可能才是真签名”的静默风险不划算。

**裁决点 2（入口块首）**：**接受入口不按 join**。入口无前驱，pending 确定；2 个入口点都已因其它原因 manual。仅需更正报告：0x4F094A 是签名冲突、0x506A04 是 target inherited；若按严格块首，detail/note 会变而计数不变。

**下一步**：P0 修后复跑全量账目；再按顺序做间接 jmp（443）或 SSE/MMX（1,092）、栈帧类、ABI followups；import 表给 `m_abs32` 槽签名（census 126 符号/1,053 点）是可选降 manual 方向；运行时 typed handle 表/校验/trampoline 仍按合同后置。
