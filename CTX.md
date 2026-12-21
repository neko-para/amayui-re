# CTX — 交接快照（2026-12-21 · macOS arm64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（ABI-only 原型/ABI 骨架之前的快照）已整体替换。
> 代码基线：`0189ce7e`（`feat: add body C++ emitter with target-priority indirect calls`）；文档归档 `6cfd48bd` / `bd1e2414`；本 CTX 更新单独提交，HEAD 以 `git log -1` 为准。
> 当前状态：`apps/age-engine` 的 body C++ emitter 已实现到 S2c-r2，并按用户 2026-12-21 的指示收尾；**没有新任务在跑，未 push**。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `/Users/nekosu/Documents/Projects/amayui-re`；macOS arm64；`main`（本机只有这棵工作树）。Windows x64 用 `windows-x64` 预设；若使用 Windows 的 `dev` 工作树，先按 `AGENTS.md §14` 做 `--ff-only` 同步。 |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja；Zydis 4.1.1）。不要新建 `out-*`。 |
| 当前实现 | body C++ emitter（S1a–S2c-r2）；ABI 前端/ABI skeleton；body ABI driver/guard；`age_engine_body_emit_gen` / `age_engine_body_emit_guard`；冻结 5,550 组 ABI 与 import 契约。 |
| 冻结输入 | `apps/age-engine/abi/`：`groups.tsv`、`group-ranges.tsv`、`manual-overrides.tsv`、`import-contracts.tsv`。 |
| 生成快照 | `apps/age-engine/generated/`：22 件（16 个 part + `functions.hpp` + `support.hpp` + `manifest.tsv` + `manual.tsv` + `incompatible.tsv` + `indirect_calls.tsv`），由脚本生成并入库。 |
| 脚本 | `apps/age-engine/scripts/build_import_contracts.py`（PE + `.lst` → import 契约）、`apps/age-engine/scripts/regenerate.sh`（重生成 22 件）。 |
| 归档 | `docs/05-redesign/2026-12-21-lift-body-codegen/`：`decisions.md`（父级裁决 §1–§30）、`design.md`、S2c-r2 设计/复审、分阶段报告 `reports/`、目标解析普查 `census/`、ABI 骨架 `abi-skeleton/`。 |
| 在跑 | 无。S2c-r2 实现复审的 P1-1（绝对写区间重叠）修复后已复核放行。 |

`generated/` 是逐指令 C++ 快照；`support.hpp` 的 helper/shim/`call_indirect` 仍是空 stub，**没有运行期语义**。`-fsyntax-only` 可编译不代表可执行。

## 2. 当前读数（2026-12-21，`apps/age-engine/generated/`）

- 5,550 组；`manifest.tsv` status：`emitted_auto` 1,548 / `emitted_local_manual` 3,667 / `manual_function` 335。
- `manual.tsv` 46,844 行（本地 spots 46,509）；`incompatible.tsv` 8,403 行（call 7,034 / tail_jmp 694 / indirect_call 675）。
- 间接调用 4,325 点：`auto_inferred` 3,650 / `manual_ambiguous` 365 / `manual_unsupported` 310 / `auto_override` 0；同槽冲突 77→1；目标解析 worklist 失败 0 函数 / 0 点；目标类别 Import 1,784 / GroupFunction 2 / Code 0 / Multi 0 / Unresolved 2,285 / NotAttempted 254。
- 间接 manual reason：`indirect_signature_ambiguous` 271、`indirect_target_ambiguous` 94、`indirect_target_unsupported` 7、`indirect_target_abi_unavailable` 70、`indirect_target_args_mismatch` 233。
- import 契约：PE import 310（307 name + 3 ordinal）；`.lst` FP 形注释 290 / `no_prototype` 20；状态 `ok` 288 / `varargs` 1 / `wide_or_aggregate` 1 / `no_prototype` 20；B 用 171 槽 / 1,789 点，`ok` 169 槽 / 1,720 点；`()` 27 槽；`__noreturn` 3 槽。`ExitProcess` 已按 `__stdcall` 接受（1 点 auto，签名无 ecx）；`wsprintfA`(67)/`SetFilePointerEx`(2) 走 manual。
- 主要剩余 manual（按 `manual.tsv` reason）：`call_args_unconsumed` 12,947、`push_surplus` 5,109、`arg_address_taken` 5,007、`call_args_mismatch` 4,282、`pop_without_push` 3,949、`call_arg_missing` 3,923、`callee_abi_unsupported` 3,277、`push_cross_block` 1,470、`frame_slot_unknown` 1,178、`esp_relative` 1,161、`fp_or_vector` 1,092、`shift_variable` 462、`indirect_jump` 443、`op_unsupported` 291、`string_op` 244、`atomic_op` 209、`frame_register_read` 215 等。

## 3. 当前合同 / 口径（摘要，详见归档 `decisions.md`）

- **变量模型**：直接用寄存器名（`eax`…`edi`），不做 SSA/`vN`/phi/liveness；`esp/ebp` 不物化；标准 prologue/epilogue 结构跳过；`[ebp+8+4k]`→`argN`、`[ebp-d]`→`rt::frame_base()+off`。
- **flags**：不建 flag 变量；读取点向后扫描同一直落序列，跳过纯/保留 flags 的指令，从最近生产者取所需位；label/分支目标/`jmp`/`ret`/gap/未知生产者 → manual。
- **指令**：基础整数/分支/call/ret/push/pop/栈帧已 lowering；新增 Op `Not/Imul/Adc/Movsx`；x87→`rt::x87_*` 空 helper；FS/GS 访存→`rt::fs_*`/`rt::gs_*` 空 helper；SSE/MMX、string、atomic、variable shift 等仍未做。
- **直接调用**：typed `guest_fn_<EA>` / import `rt::shim_<slot>`；callee ABI 不可靠/栈参不符/sparse stack hole/ret_imm 冲突等 fail-closed 到 manual/incompatible。
- **间接调用（S2c-r2）**：有限格值传播（`⊥/Unknown/Const/AbsSlot/Multi`，worklist 单调固定点，无 64/256 业务上限，超限 fail-closed 到 Unresolved）解析目标；IAT 身份来自 PE import 表，签名来自 `.lst` IAT 槽原型契约；组内函数用 5,550 ABI（须过 direct-call 可靠性门）；目标 ABI 优先，调用点只做栈参/寄存器一致性检查，目标不取的寄存器多余写忽略；寄存器形参按“最近写者”谓词（eax 的 call 写者、隐藏写/manual 写阻断继承）；`Multi`/ABI 不可用/参数不一致→manual；未解析目标（E/F）保留 R-A+ 备用推断；override 优先。**不做** points-to/对象/vtable/类型/SSA/跨函数/表索引/运行时目标校验。
- **无运行时/FFI/trampoline/x86 状态**：`support.hpp` 全为空 stub；不生成 guest 寄存器/EFLAGS/FENV/x87/SSE 状态变量；不重建对象/类/vtable/高层 CFG。
- **测试纪律**：只跑改动面具名测试；不把全量 CTest 当日常门禁；变异走临时改源+恢复核 sha（见归档各报告）。

## 4. 已知局限 / 边界（详见 `IMPLEMENTATION_STATUS.md`）

- **无运行期**：runtime、EH/SEH、Win32 shim 真实行为、CRT、线程/TLS、arena、vtable/函数指针真实分派都未实现。
- **E 仍占多数**：对象/vtable 2,427 点按既有调用点推断（auto 2,134 / manual 293），没有目标 ABI；不引入 points-to。
- **7 个 B 点不可达**：SEH cleanup / collapsed chunk 的 `call(m_abs32)` 在 emitter 块图中不可达，按 Unresolved 走备用（4 auto / 3 manual_ambiguous）；**2 个 F 点**经 `mov ebx,[IAT]` + `lea ebx,[ebx+0]`（self-lea noop）解析为 Import。设计期 Import 预计 1,791（1,789 B + 2 F），实际 1,784（−7 B +2 F）。
- **import 契约局限**：`.lst` 原型未按微软文档逐条核验；只收 `__stdcall`、无变参、宽≤32、参数≤16；未知按值聚合 typedef 按 4 字节；返回类型不建模；`wsprintfA`/`SetFilePointerEx` 等走 manual/override。
- **ABI 数据 followups**：`abi-data-followups.md`（已归档）；`caller_conflict`、`ret_imm_conflict`、sparse stack hole 等门控口径见 `decisions.md` §17/§24/§30。
- **剩余指令类**：间接 `jmp` 443、SSE/MMX（`fp_or_vector` 残量）、variable shift 462、string 244、atomic 209 等；`arg_address_taken`/`pop_without_push`/`push_cross_block`/`frame_slot_unknown`/`esp_relative` 等仍 manual。

## 5. 构建 / 验证 / 重生成

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 只构建需要的 target
cmake --build apps/age-engine/out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
# 具名测试
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
ctest --test-dir apps/age-engine/out -R '^age-engine-group-corpus$' --output-on-failure
# import 契约校验（需 corpus/disasm/files 的 .lst 解压视图；缺了先 pnpm tools disasm build）
python3 apps/age-engine/scripts/build_import_contracts.py --check
python3 apps/age-engine/scripts/build_import_contracts.py --selftest
# 重生成 22 件到 apps/age-engine/generated/
bash apps/age-engine/scripts/regenerate.sh
# S2c 兼容对照（contracts='-'；必须独立 outdir）
bash apps/age-engine/scripts/regenerate.sh - - /tmp/s2c-compat
```

- 重生成会改 `apps/age-engine/generated/`；改 emitter 后重新生成并把快照一起提交。S2c 对照必须写独立目录；脚本拒绝 `contracts=-` 写 `apps/age-engine/generated` 或其别名。
- `generated/` 的哈希基线见归档 `docs/05-redesign/2026-12-21-lift-body-codegen/generated-hashes.txt`；当前 22 件与之一致。
- 更早的 ABI 骨架/原型构建命令见 `apps/age-engine/README.md`；body skeleton/emit driver 的完整参数见各源码用法。

## 6. 下一步（本轮未启动；按用户指示只收尾）

本轮没有再安排后续开发任务。恢复后可选的剩余项（按需选，不要一次全开）：

1. 间接 `jmp`（443）——与间接 call 的 typed 目标/ABI 规则相关，需先定策略。
2. SSE/MMX（`fp_or_vector` 残量）→ x87 残量（esp_relative/frame_slot_unknown/frame_indexed）→ string/atomic/移位等指令类。
3. `arg_address_taken`、`pop_without_push`、`push_cross_block`、`frame_slot_unknown`、`esp_relative` 等栈帧/pending 类。
4. `call_args_mismatch` / `callee_abi_unsupported` / `unknown_target` 的 ABI 数据 followups；`abi-data-followups.md`。
5. 若要做真正运行期：`support.hpp` helper/shim/`call_indirect`、arena/内存/EH/线程/CRT——目前均为空 stub 或未实现。

## 7. 文档 / 路径

- 当前实现边界/读数：[`apps/age-engine/IMPLEMENTATION_STATUS.md`](apps/age-engine/IMPLEMENTATION_STATUS.md)
- 构建/数据/脚本：[`apps/age-engine/README.md`](apps/age-engine/README.md)
- 冻结输入：[`apps/age-engine/abi/README.md`](apps/age-engine/abi/README.md)
- 本轮设计/裁决/复审归档：[`docs/05-redesign/2026-12-21-lift-body-codegen/`](docs/05-redesign/2026-12-21-lift-body-codegen/README.md)
- 更早的 ABI 原型/清理/调研证据归档：[`docs/05-redesign/2026-12-21-lift-evidence/`](docs/05-redesign/2026-12-21-lift-evidence/README.md)
- 当前方案/审计：[`docs/05-redesign/2026-12-21-lift-technical-plan-revision.md`](docs/05-redesign/2026-12-21-lift-technical-plan-revision.md)、[`docs/05-redesign/2026-12-21-lift-plan-audit.md`](docs/05-redesign/2026-12-21-lift-plan-audit.md)
- 变更历史：`git log --oneline -- apps/age-engine docs/05-redesign/2026-12-21-lift-body-codegen CTX.md`
- `.tmp/age-codegen/` 仍保留旧阶段输出、变异备份与分析缓存（本机 scratch，不是真源）；归档/入库副本见上。

## 8. 交接口径 / 文档漂移

- 不要复活已删除的 Action IR/P1–P7、guest 寄存器/flags 输出模型、静态 vtable/call-plan、旧 x86-state 测试；不要修改/复用 `apps/emulator-lift` 的 x86 AOT codegen。
- 需要“类型”的地方只在调用边界；不做对象/类/vtable 布局重建、points-to、完整 SSA、FFI、trampoline、运行时 EA 目标解析。
- import 契约/ABI 输入是冻结数据；更新它们要重新生成、复核并更新 `generated/`、读数与 CTX。`apps/age-engine/abi/README.md` 说明了来源。
- 本轮未 push；本机只有 `main` 一棵工作树；Windows 侧 `dev` 树若使用先按 `AGENTS.md §14` 同步。
- **文档漂移**：`docs/05-redesign/2026-12-21-lift-technical-plan-revision.md` 仍把 body emitter 写成“后置”；当前实现状态以本 CTX、`IMPLEMENTATION_STATUS.md` 与归档为准。`docs/05-redesign/README.md` 已补本轮归档入口，不再写“没有实现”。
