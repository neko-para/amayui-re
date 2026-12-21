# S1b 修复轮复审（decisions §14 + §15）

日期：2026-12-21（Asia/Shanghai）。复审：非实现者；只读产品代码，临时变异已全部还原。
对象：`apps/age-engine/src/codegen/emit/**`、`tests/body_emit_{gen,guard}.cpp`、`s1b-fix-out-a/`、`s1b-fix-report.md`；对照上一轮 `s1b-direct-review.md`。

**结论：有条件放行。** P0 与 §15 语义、账目、守卫全部验收通过；**唯一未完成的 P1 项是 §14.1.8 注释**（`emit.h:8` / `lower.cpp:9` / `body_emit_guard.cpp:3` 仍写“紧邻同一基本块/adjacent-only”，与 §15 矛盾），补完即可放行。另有 caller_conflict 门收窄建议、`call_args_mismatch` 的 ABI 数据归因、以及 sparse-offset hole 口径裁决（均不阻断）。

## 1 P0 / P1 / §15 验收

| 项 | 结论 | 实测证据 |
|---|---|---|
| P0.1 pN 作用域 | ✅ | 独立扫描 5,550：函数顶 `pN` 53 个且全部被引用；块内 `pN` 6,478；块内重声明/跨块读未声明 pN **0**。4 函数已复核：`0x4EB7BD`（`functions_13.cpp:10384`，新 live `guest_fn_004FD553(ecx,p0)` 等均为同块 p0/p1/p2；`0x4EB7E3` 已 gate）、`0x509A8A`、`0x50C71C`、`0x512454`（实参与报告一致）。 |
| P0.2 call/tail 门 | ✅（附 2 个口径/覆盖点，见 §2） | `incompatible.tsv` 10,074 行（call 9,362 / tail_jmp 712；reason callee_abi_unsupported 7,217、call_args_mismatch 2,688、unknown_target 169）；9 列、按 `(func_ea,site_ea,kind,target_ea,form,reason,detail)` 排序，唯一站点 10,074；**每条都有 `call_skipped` spot 与 `// MANUAL @site`**；gate 原因 `call_skipped` 与 incompatible 表互为完备（0 缺/0 余）；无 live call 指向任一 `callee_abi_unsupported` 目标。`0x401080` 不再有 `guest_fn_004E7400()`，`0x401610` 不再有 0 占位实参 live call。 |
| P0.3 MANUAL 注释 | ✅ | manual.tsv 78,841 行（78,506 local + 335 whole）；独立脚本按函数文本查 `// MANUAL @0x...`：**0 漏**；marker 出现 78,841 次、无无主 marker；driver 生成时硬检查（`body_emit_gen.cpp:998-1017`）0 触发。 |
| P0.4 守卫补洞 | ✅ | 本轮独立变异 5/5 符合预期，两个旧盲区均**红**（见 §3）；新 gate/注释/§15 变异均红。 |
| P1.5 tN 最小化 | ✅ | `tN` 声明 26,955（旧 122,128）、token 71,713；函数顶 tN 332 且全部被引用；单块内 tN 0 未引用。普通 op 直接 `reg = ...;`；`jz` 只物化结果 t0；`sar/shr` 无消费者无临时；`mul` 保留 64 位积、`div/idv` 保留 result；`cmp/test` 无消费者不落代码。 |
| P1.6 pN 死声明 | ✅ | 函数顶 pN 53（旧 30,426）；旧块内遮蔽 30,298→0；块内 pN 6,478；全部被引用（上表）。 |
| P1.7 join pending | ✅（无守卫用例） | `compute_pending_flow`（`lower.cpp:3040-3075`）多前驱 `pending_out` 全等才传播；独立合成“两前驱相同 push→join→call”实测调用收到 p0 且自动；`push_cross_block` 1,470/404。当前 guard 无多前驱 join 用例（建议补）。 |
| P1.8 emit.h 注释 | ❌ **未完成** | `emit.h:8`、`lower.cpp:9`、`body_emit_guard.cpp:3` 仍写“immediately preceding / same basic block / adjacent-only”，与 §15 的“跳过纯指令、可跨无 label fallthrough 块”矛盾；报告称 done 不实。 |
| P1.9 manual 非 call Pop | ✅（无守卫/无语料实例） | `simulate_pending` 与 `compute_push_usage` 对 manual Pop 跳过（`lower.cpp:3040,3144`）；`handle_manual_instruction` 不再 `pop_back`（`lower.cpp:3614`）；pending 保留到块尾/调用显式记账。语料中 pop 类 spot 全为 `pop_without_push`（3,949），故本路径未被语料实例触发；建议补守卫。 |
| §15 flags 扫描 | ✅ | 逐 bit 最近写入者、纯指令跳过、label/分支目标/入口/gap/jmp/ret/call/未知 writer 阻塞、无 label fallthrough、按 bit 跨 producer（`inc` 保 CF、`mul` CF/OF 定义而 ZF 阻塞、shift count、8/16 位、PF）均实测正确（guard + 独立 harness）。计数：`flag_prev_no_produce` 162/76、`flag_prev_not_adjacent` 68/35、`flag_label_between` 127/88；旧合计 1,540→357。无任何 flag 变量；跨 fallthrough 临时值函数顶声明（332，全部被引用）。 |
| 分片/账目/禁词/范围 | ✅ | 16 part 连续 EA、5,550 原型/定义同源、每个定义恰 1 part、manifest `part` 0 mismatch、part decoded 合计 343,303；16/16 `-fsyntax-only` 0 warning；独立重跑 21 个产物与 `s1b-fix-out-a` 逐字节相同（a/b 亦同）；manifest/manual 逐组 0 mismatch；status 1,030/4,185/335；生成物整词禁词扫描无命中（仅 hex 常量含 `x87` 子串）；`git status` 仅 CMake S1a emit 块与新增 emit/tests，`body_abi` 未改，未 commit。 |

## 2 关键裁决建议与新增观察

### 2.1 caller_conflict_ecx：**建议从“签名不可靠”门中排除**
- `body_abi.cpp:1026-1066`：`caller_conflict_ecx` 只在 `body.ecx_param == false` 时由“部分 caller 写 ECX、部分不写”产生；`resolution.ecx` 保持 false（no parameter added）。body 本身未读 ECX，签名仍由 body 决定；该 marker 是 **caller 侧推断冲突**，不是签名内容不确定（`body_abi.cpp:1497-1509`；`body_abi.h:232` 也写明它是 carried-in-comment 的 unknown marker，而非 unsupported）。
- 数据：3,940 条 incompatible 仅因 `caller_conflict_ecx`（4,012 条含该 token，其中 72 条还有其他 blocker）；若放行，**2,463 条**（call 2,445 + tail 18）pending 与声明栈槽相等、可恢复 live；**1,477 条**仍会因 `pending != declared` 落入 `call_args_mismatch`。预计 live typed calls 6,925→9,388，incompatible 10,074→7,611。
- 建议实现：把 `unknown_reasons` 按 token 拆开，**仅 allowlist `caller_conflict_ecx` / `caller_conflict_edx`**（edx 当前不会产生：`body_abi.cpp:1042` 恒 false 且未拷入 resolution；将来产生同理）；其余 token（`extent_incomplete/regs_unconfirmed/esp_stack_unconfirmed/control_flow_unknown/decode_failed/ret_imm_conflict/frame_unconfirmed/abi_evidence_missing`）仍 fatal，未知 token fail-closed。`width_unconfirmed/type_unconfirmed/unsupported_reason` 保持 fatal。
- `ret_imm_conflict`：**暂保留 blocking**。auto 路径在 `resolve_body_abi` 把它变成 `unsupported_reason`（`body_abi.cpp:1487-1489`），目标本来就没有 generated ABI；当前 94 条含该 token 的调用行全部同时含其他 unknown token（无单独放行收益）；若未来单独出现，属 ABI/cleanup 数据裁决，不宜在 emitter allowlist 里放开。
- 这是覆盖/质量问题，不是安全性问题：当前过拦不会产出错码；但会让 2,463 个本可 live 的调用保持 manual。建议下一轮按上述 allowlist 收窄并加 guard（`caller_conflict_ecx` 应 live）。

### 2.2 `call_args_mismatch` 2,688 的成因：**主要不是 pending join，机械可修项很少**
- 2,688 行 / 1,242 函数 / 596 目标；target abi_source auto 1,704、manual 984；pending=0 的 1,512；target slots=0 的 690；仅 564 行在“函数也含 push_cross_block”的函数里。
- 头部目标：`sub_4E73EB` 965（manual_043 声明 1 个栈槽，调用点 0 push；例如 `0x4017DF call sub_4E73EB`，`.lst` 无 push）；`___CxxFrameHandler3` 442（auto 4 栈槽，异常处理 overlay 块 tail_jmp，0 push）；`sub_4034C0` 267 / `sub_4034D0` 48（tail-jump thunk，目标 `sub_497620` 需 1 栈槽，thunk 自身 ABI 0，caller 推 1）；`sub_4BC360` 81。
- 若按 §2.1 放行 caller_conflict，仍有 1,477 条 mismatch；其中 `operator delete(void*)` 563、`operator delete[](void*)` 169、`_sprintf_s` 133、`operator new[](uint)` 131——这些目标 manifest `stack_offsets` 为空而 caller 推 1，属冻结 ABI 对 no_ret/尾跳包装函数少报栈参；不是 pending join。
- P1.7 已修“多前驱 pending 全等”的 join；不一致的 join 按 §14.1.7 本应保持 manual。剩余 mismatch 若要继续消，需要 ABI 层修 tail-target 继承/no_ret 栈参或再扩张 pending 表示为路径相关（超出 §14 的“不引入寄存器 phi/活性”）。建议单列 ABI 数据/尾跳继承单，不在本轮加 heuristic。
- 这是 manual 覆盖问题，不是静默错：所有 mismatch call 已 gate 成 `call_skipped`，没有 live 丢参。

### 2.3 sparse-offset hole：**待父级口径裁决（62 个 live call 未传未声明槽的 push）**
- `callee_stack_slots` 取 `max(stack_off/4)+1`（`lower.cpp:2746-2760`），gate 只比 pending 数（`:3257`），`live_typed_arguments` 只传 `stack_offsets` 列出的偏移（`:3294-3338`），`record_gate_diagnostics` 只在 `n>slots` 记 surplus（`:3357`）。
- 当 `stack_offsets` 有洞（如 `[0,8]`、`[4,8]`），pending 数等于 max+1 槽时 live，但洞槽对应的 push 既不在 C++ 参数里、也无 `push_surplus`：当前 62 个 live call / 40 个目标（61 个 1 个洞、1 个 2 个洞），如 `functions_10.cpp:28541` 调 `guest_fn_004C8620(ecx,p8,p6)`（目标 `[0,8]`，中槽 offset4 被丢）、`functions_04.cpp:6370` 调 `guest_fn_00401410(ecx,p1,p0)`（目标 `[4,8]`，offset0 被丢）；`0x401410` 的 .lst 确认不读 `[ebp+8]`，故若 ABI 可信则无错值，但字面违反“pending 与声明栈槽恰好一致、无丢 surplus”。
- 建议二选一：①按 offset 集合 gate（要求声明偏移恰为 `0,4,...,4*(slots-1)`；否则 `call_args_mismatch` 并给洞 push 记 `push_surplus`）；②明确“洞 = 非参数 padding，允许不传也不记 spot”并写进合同/报告 + 加一条守卫。当前实现/报告只隐含了 ②，未明示。

### 2.4 其它（低）
- **P1.8 注释**：`emit.h:8` / `lower.cpp:9` / `guard.cpp:3` 三处与 §15 不符，需改（非语义）。
- guard 覆盖：多前驱一致 join pending、manual 非 call Pop、PF（jp/jnp）目前无断言；本轮已用独立 harness 验证实现正确，建议补。
- `unknown_target` 口径：manual.tsv 199 = incompatible 169（direct call/tail_jmp）+ 30 个 Jcc 条件分支；`indirect_call` 4,325 不进 `incompatible.tsv`；这是 schema 定义，不是缺行。

## 3 实测变异（全部还原；源哈希与备份一致）

构建/判定：`cmake --build out --target age_engine_body_emit_guard --parallel 4`；`ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure`。

1. `lower.cpp:3075` 关闭跨块 pending 传播（`if (any && same)`→`if (false && ...)`）：**红**，6 条（cross-block pending auto/函数顶 p0/push 赋值/call 实参/incompatible）。
2. `lower.cpp:3348` 去掉 `CallArgMissing` 的 `add_spot`：**红** `gate missing: missing stack arg spot retained`。
3. `lower.cpp:2740` `call_gate_reliable` 直接 `return true`（绕过门）：**红** `gate unreliable: no live call is emitted` 等 3 条。
4. `lower.cpp:3100` `emit_manual_marker` 不再发 marker：**红** 大量 `manual comment coverage @0x...`。
5. `lower.cpp:2910/2962` 关闭 `is_branch_target_` 检查（flag 扫描跨 label）：**红** `flag label between` 与 `flag consumer target`。

还原后：`lower.cpp` sha256 `a54c28e3…f6134c5a`、`tables.cpp` `1266a2bd…e17f3b44`（与修复报告一致）；重建后 `age-engine-body-emit` **1/1 Passed**；`age-engine-body-abi` 1/1 Passed；`git diff --check` 干净；未 commit。

## 4 我认为对了的 3 件事

1. **P0 的 pN/call 门/注释三件事真收敛**：pN 作用域与跨块实参正确（4 函数复核）；call 门拦下 10,074 个点、无 0 占位 live call、无 unreliable target live call、incompatible/spot/注释三方完备；78,841 行 spot 的指令位 marker 0 漏。
2. **§15 的 flags 语义正确**：独立 harness 验证了 `rol;ja` 跨 bit producer、`mul;jb/jz`、`shl` OF count、`dec;jo`、`cmp;lea/xchg/cmov;jz`、`imul/cmpsd` unknown writer 阻塞、8/16 位、PF、跨 fallthrough 函数顶 temp；没有发现可复现的静默错。
3. **tN/pN 压缩与账目/确定性**：tN 26,955 全部被引用、函数顶 pN 53、join pending 合成测试通过；21 产物独立重跑逐字节一致、16/16 语法检查 0 warning、manifest/manual/incompatible 可对账。

## 5 放行决定与下一步

**放行（有条件）**：生成物、守卫、账目、§15 无阻断性缺陷；**唯一未完成的 P1 是 P1.8 三处注释**，补完即可收口（不重跑生成物）。

**必修（收尾，非语义）**
1. 修正 `emit.h:8`、`lower.cpp:9`、`body_emit_guard.cpp:3` 的“紧邻同一基本块/adjacent-only”描述为 §15（纯指令跳过、无 label fallthrough、label/边界阻塞）。

**建议下一轮（不阻断本轮）**
1. 按 §2.1 收窄 `call_gate_reliable` 的 unknown token allowlist（只放 `caller_conflict_ecx`，edx 同理）；补 guard 用例；预计恢复 2,463 live call。
2. 对 `call_args_mismatch`（含 2.1 后新增的 1,477）做 ABI 数据归因：operator delete/new[] 等 no_ret 包装、tail-jump 继承、manual 组多报（sub_4E73EB）与异常处理块；不在 emitter 加 heuristic。
3. 裁决 §2.3 sparse-offset hole 口径，并同步 guard/报告。
4. 补 P1.7/P1.9/PF/sparse-hole 守卫用例。
