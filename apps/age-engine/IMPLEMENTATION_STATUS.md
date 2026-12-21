# age-engine 实现状态

> 状态文档（非稳定契约）：只保留当前阶段、不可执行边界与“怎么查”。设计真源是 [2026-12-21 技术方案](../../docs/05-redesign/2026-12-21-lift-technical-plan-revision.md) 与 [审计](../../docs/05-redesign/2026-12-21-lift-plan-audit.md)；2026-12-17 模块设计是历史背景。当前阶段的父级裁决/设计/复审在 [`docs/05-redesign/2026-12-21-lift-body-codegen/`](../../docs/05-redesign/2026-12-21-lift-body-codegen/README.md)。构建/落点见 [README.md](README.md)。

## 当前阶段（2026-12-21 收尾）

- **body C++ emitter（S1a–S2c-r2）已实现并收口**：`src/codegen/emit/` 逐指令把解码后的函数体降低为 C++；直接使用寄存器名（`eax/ecx/edx/ebx/esi/edi`），flags 不建变量、在读取点向后扫描取前一条生产者的值并排除 label/非直落边界，栈/序言按现有结构跳过、`[ebp+8+4k]`→`argN`、`[ebp-d]`→`rt::frame_base()+off`；x87 降为 `rt::x87_*` 空 helper，FS/GS 访存降为 `rt::fs_*`/`rt::gs_*`；直接调用走 typed `guest_fn_<EA>` / import `rt::shim_<slot>`（门控 fail-closed）；间接调用走 typed `rt::call_indirect<Fn>`。
- **目标优先的间接调用（S2c-r2）**：有限格值传播解析动态目标；IAT/import 身份来自 PE import 表，签名来自 `.lst` 的 IAT 槽原型契约（`abi/import-contracts.tsv`）；解析为组内函数且 ABI 可靠时用 5,550 组 ABI；目标 ABI 优先、调用点只做参数一致性检查（目标不取的寄存器多余写忽略）；`Multi`/ABI 不可用/参数不一致落 manual；未解析目标保留原 R-A+ 调用点推断；**不做** points-to/对象/vtable/类型/SSA/跨函数/表索引/运行时目标校验。import 契约先只收 `__stdcall`、无变参、宽≤32、参数≤16；`wsprintfA`(varargs)/`SetFilePointerEx`(wide) 等走 manual/override。
- **冻结输入/产物**：ABI 输入在 [`abi/`](abi/README.md)（`groups.tsv`/`group-ranges.tsv`/`manual-overrides.tsv`/`import-contracts.tsv`）；脚本在 [`scripts/`](scripts/)（`build_import_contracts.py`、`regenerate.sh`）；22 件生成物在默认本地输出路径 [`generated/`](generated/)（由 `scripts/regenerate.sh` 按需生成；该目录已加入 `.gitignore`、不再入库）。
- **当前快照读数**（2026-12-21，`generated/`）：5,550 组；manifest status `emitted_auto` 1,548 / `emitted_local_manual` 3,667 / `manual_function` 335；`manual.tsv` 46,844 行；`incompatible.tsv` 8,403 行（call 7,034 / tail_jmp 694 / indirect_call 675）；`indirect_calls.tsv` 4,325 行（auto_inferred 3,650 / manual_ambiguous 365 / manual_unsupported 310 / auto_override 0），同槽冲突 77→1，worklist 失败 0；目标类别 Import 1,784 / GroupFunction 2 / Code 0 / Multi 0 / Unresolved 2,285 / NotAttempted 254。
- **主要剩余 manual**：`call_args_unconsumed` 12,947、`push_surplus` 5,109、`arg_address_taken` 5,007、`call_args_mismatch` 4,282、`pop_without_push` 3,949、`call_arg_missing` 3,923、`callee_abi_unsupported` 3,277、`push_cross_block` 1,470、`frame_slot_unknown` 1,178、`esp_relative` 1,161、`fp_or_vector` 1,092、`shift_variable` 462、`indirect_jump` 443、`op_unsupported` 291、`string_op` 244、`atomic_op` 209、`frame_register_read` 215 等；其中未实现的指令类主要是间接 `jmp`、SSE/MMX（`fp_or_vector` 残量）、variable shift、string/atomic；其余是 pending/地址/ABI followups。
- **复审状态**：S1a/S1b（含修复/fix2）、S2a/S2a-2、S2b-x87、S2c-FS、S2c-间接调用、目标解析普查、S2c-r2 设计与实现均已做独立复审；S2c-r2 实现复审的 P1-1（绝对写区间重叠）已修复并复核**放行**（`s2c-r2-review.md` 的“复审后修复轮”）。当前没有在跑的复审/实现任务。

## 当前边界（未做/不做）

- **没有运行期**：runtime、EH/SEH、Win32 shim 的真实行为、CRT、线程/TLS、guest memory/arena 实现、vtable/函数指针真实分派都未实现；`support.hpp` 的 helper/shim/`call_indirect` 是空 stub。
- **不做**：points-to、对象/类布局、vtable/类型恢复、高层 CFG/源结构重建、完整 SSA/寄存器分配；不重建 guest 寄存器/EFLAGS/FENV/x87/SSE 状态；不用 FFI/trampoline/静态目标 EA 解析。
- **保留的 R-A+ 后备**：E（对象/vtable）2,427 点仍按调用点推断；7 个 B 点在不可达 SEH/collapsed chunk 按 Unresolved 后备；2 个 F 点经 `mov ebx,[IAT]`+`lea ebx,[ebx+0]`（self-lea noop）解析为 Import。B 的 `wsprintfA`/wide/no_prototype、varargs、未知 typedef 宽度、`.lst` 原型未按微软文档逐条核验等是已知局限（详见 `s2c-r2-report.md` §11）。
- **ABI 数据 followups**：`.tmp/age-codegen/abi-data-followups.md` 已归档到 `docs/05-redesign/2026-12-21-lift-body-codegen/abi-data-followups.md`；`caller_conflict_*`、`ret_imm_conflict`、稀疏栈偏移等门控口径见 `decisions.md` §17/§24/§30。
- 旧 ABI-only 原型（seed 闭包）与 5,550 组 ABI 骨架仍作为前端/数据基础保留；ABI 骨架阶段的报告/脚本归档在 `docs/05-redesign/2026-12-21-lift-body-codegen/abi-skeleton/`。

## 怎么查

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 具名测试（只按改动面跑）
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
ctest --test-dir apps/age-engine/out -R '^age-engine-group-corpus$' --output-on-failure
# import 契约校验（需 .lst 解压视图）
python3 apps/age-engine/scripts/build_import_contracts.py --check
python3 apps/age-engine/scripts/build_import_contracts.py --selftest
# 重生成 22 件到 generated/
bash apps/age-engine/scripts/regenerate.sh
# 当前测试列表 / 历史
ctest --test-dir apps/age-engine/out -N
git log --oneline -- apps/age-engine
```

- 当前读数的原始证据：`generated/indirect_calls.tsv`、`generated/manifest.tsv`、`generated/manual.tsv`、`generated/incompatible.tsv`（`generated/` 为本地输出，不入库；按需用 `scripts/regenerate.sh` 重生成）与归档里的 `s2c-r2-report.md`、`indirect-target-resolution-census.md`。
- 设计/裁决/复审完整快照：`docs/05-redesign/2026-12-21-lift-body-codegen/`（`decisions.md` 是父级裁决；`reports/` 是各阶段实现/复审）。
- `.tmp/age-codegen/` 的旧阶段输出、变异备份与分析快照仍是本机 scratch，不是真源。
