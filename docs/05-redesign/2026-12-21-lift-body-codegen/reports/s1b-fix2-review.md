# S1b 收口定向复审（§17）

日期：2026-12-21（Asia/Shanghai）。复审：非实现者；只读产品代码，临时变异已全部还原。
对象：`s1b-fix2-report.md`、`s1b-fix2-out-a|b`、`abi-data-followups.md`、`decisions.md` §17。

**结论：可宣布 S1b 收口。** §17.1–§17.6 逐项通过，无阻断项；剩余均为已记录的 ABI 数据/后续 S2 类，未发现新的静默错。

## 1 §17 逐项

| 项 | 结论 | 证据 |
|---|---|---|
| §17.1 三处注释 | ✅ | `emit.h:8`、`lower.cpp:9`、`body_emit_guard.cpp:3` 均改为 §15（线性 fallthrough、跳纯指令、label/边界阻塞、无 flag 变量）；三文件中 `immediately preceding|adjacent-only|same basic block` 已 0 命中；全仓 emit/tests 该三词亦 0 命中。 |
| §17.2 call 门收窄 | ✅ | `is_allowed_unknown_reason` 只 allowlist `caller_conflict_ecx/edx`（`lower.cpp:402`）；`call_gate_reliable` 按 token 拆并 fail-closed（`:2778-2787`）；`blocking_unknown_reasons` 只输出 blocking token（`:2789-2798`）。实测 details 中 `caller_conflict` 0 次、`ret_imm_conflict` 仍 94 行；blocking token 分布为 extent_incomplete 1510 / regs_unconfirmed 1166 / esp_stack_unconfirmed 1088 / control_flow_unknown 1016 / decode_failed 220 / ret_imm_conflict 94 / frame_unconfirmed 30 / abi_evidence_missing 2。 |
| — 计数复核 | ✅ | live typed 5,917+1,008=6,925 → 8,245+1,026=9,271（+2,346）；incompatible 10,074→7,728（-2,346；callee_abi_unsupported 7,217→3,277、call_args_mismatch 2,688→4,282、unknown_target 169 不变）；与报告一致。 |
| — 两个样例 | ✅ | 仅 caller_conflict：旧 `0x401540/0x401584 → 0x401000` 标 `unknown_reasons=caller_conflict_ecx`，新 `functions_00.cpp:478` 为 `guest_fn_00401000(p2,p1,p0)`，目标 manifest `ecx=no`、不传 ecx；显式 ECX：新 `functions_10.cpp:27`（caller `0x4BA6B0`）为 `guest_fn_0040B3B0(ecx,p1,p0)`，目标 `functions.hpp:258` 有 `std::uint32_t ecx` 参数，直接传当前 ecx、无额外 mov。 |
| §17.3 sparse | ✅ | `call_gate` 在 pending 数比较前检查声明 offsets 必须恰为 `0,4,…,max`（`lower.cpp:2816/3315-3340`）；有洞 gate 为 `call_args_mismatch`，detail `sparse stack offsets [...] (declared slots N, pending M)`，incompatible 行照写；不透传 live，中间 push 由 `call_args_unconsumed` 记账。 |
| — sparse 分布 | ✅ | 独立解析：137 行 sparse，全部 `call_args_mismatch`；分解为 62 个旧 live 新拦 + 58 个旧 caller_conflict-only 仍拦 + 17 个旧 mismatch 改 detail，与报告一致；**新产物 live call 指向 sparse 目标 = 0**；`0x4C87B0/0x4C8827 → 0x4C8620` 为 `[0,8] (slots 3, pending 3)`，`0x4559C0/0x455A62 → 0x401410` 为 `[4,8] (slots 3, pending 3)`。 |
| §17.4 新守卫 | ✅ | `guard_call_gate_conflicts`（1423）、`guard_sparse_stack_offsets`（1547）、`guard_join_pending`（1590）、`guard_manual_pop_keeps_pending`（1649）、`guard_pf_bit`（1686）均在 main 注册；覆盖 caller_conflict 放行/trim/未知 token/ret_imm_conflict、显式 ecx、sparse [0,8]+3 push、join 相等/不等、manual Pop 保留 pending、jp/jnp 极性。 |
| §17.5 产物/账目 | ✅ | status auto 1107 / local 4108 / whole 335；local spots 72,214；manual 行 72,549；incompatible 7,728（9 列、排序正确）；manual.tsv 72,549 行独立脚本 0 漏；pN 顶 69 全部被引用、跨块未声明/遮蔽 0；**21 个产物独立重跑与 `s1b-fix2-out-a` 逐字节相同，a/b 相同**；16/16 part `-fsyntax-only` exit 0、0 warning。 |
| §17.6 ABI 跟进 | ✅ | `.tmp/age-codegen/abi-data-followups.md` 存在（105 行），按 `call_args_mismatch` 聚合出 sub_4E73EB 965、___CxxFrameHandler3 442、sub_4034C0/D0 315、operator delete/new[]、_sprintf_s、sparse 137 等；emitter 无 heuristic。 |
| 范围/纪律 | ✅ | `git status` 仅 CMake 原 S1a emit 块 + 新增 emit/tests；`body_abi.*`/ABI 骨架/overrides/组数据未改；未 commit；产物与报告只在 `.tmp`。 |

## 2 复跑变异（全部红、已还原）

构建 `age_engine_body_emit_guard`，跑 `ctest -R '^age-engine-body-emit$'`：

1. `is_allowed_unknown_reason` 恒 false（`lower.cpp:402`）：**红**，10 条（caller_conflict ecx/edx live、detail、ret_imm_conflict 等）。
2. 禁用 sparse 门（`lower.cpp:3325` `if (!contiguous)` → `if (false && !contiguous)`）：**红**，4 条（sparse fixture 不 gate、spot/incompatible 断言）。
   还原后 `lower.cpp` sha256 `c4977459…dfa3e5`、`emit.h` `3e4dd8a9…a79886a7`、`body_emit_guard.cpp` `67aced57…cd8536b`；重建后 **1/1 Passed**；`git diff --check` 干净。

## 3 剩余（不阻断）与下一步

- `call_args_mismatch` 4,282（含 sparse 137）、`callee_abi_unsupported` 3,277、`unknown_target` 169 均显式 manual；不要在本 emitter 加 heuristic。`abi-data-followups.md` 交给 ABI 数据/尾跳继承单。
- 其他仍按原计划：**S2a** decode 增 Op（Imul/Adc/Movsx/Not）；**S2b** x87/SSE/string/atomic/segment/间接调用（`indirect_call` 4,325、`fp_or_vector` 15,782 等）；S1c 残量 `push_cross_block` 1,470、`pop_without_push` 3,949、`frame_slot_unknown` 1,156、`arg_address_taken` 5,007 等继续按 >20 类收口。
- 建议把 `abi-data-followups.md` 的 operator delete/new[]、`sub_4E73EB`、`___CxxFrameHandler3`、`sub_4034C0/D0` 作为 ABI 数据单第一批样例；`_sprintf_s` 需单独确认 varargs 口径。
- S1b 里程碑可收口；后续任何 ABI/Op 变更继续用本轮的守卫与 `incompatible`/`manual` 对账方式验收。
