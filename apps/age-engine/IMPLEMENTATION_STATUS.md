# age-engine 实现状态

> 状态文档（非稳定契约）：只保留当前阶段、不可执行边界与“怎么查”，不维护逐模块计数、逐提交快照或逐 CTest 数字。设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)，构建/落点/口径见 [README.md](README.md)。
> 本文件与 `.tmp/age-engine/winmain-evidence/` 的本地证据只作当前工作的导航；稳定契约以 README、设计真源与代码/具名测试为准。本地证据路径 gitignored，不是必需路径。

## 当前状态

- **03 唯一主路径已切到 action pipeline**：唯一 `analyze_function`（decode/CFG/分类/数据流）→ Action IR/P1 → P4 → P3 → A1 → P5 → P6 → P7/ActionLowerer → 唯一 `out::write_function`。`PassManager`/`AnalysisStore`/`BarrierSpec`/`BarrierLedger`/`HelperCatalog`/`P7TerminalSet` 与共享 validators/`generation_entry` 各一份；`ActionLoweringFlags`/`ActionLoweringPlan` 由 A1/P6 发布，flags plan 已迁到 neutral `flags_plan.{h,cpp}`。P5 消费 A1 发布的 `ActionAvailability`；A1 的 `ValidationInputs` 需求为可选（缺省时发布无 caller ABI allowance 的 availability），P5 的 `ValidationInputs` 需求为必需；validation 输入存在时 `CallerAbi` 是 availability 的 stamp 依赖。
- **旧 `CfgEmitter` 产品路径已删除**：`src/codegen/cfg_emitter.*`、旧 per-instruction emit 与候选 `action_generate_candidate.{h,cpp}` 均不在树中；`generate_function` 只跑唯一 action pipeline。没有第二 analyzer/generator/emitter/writer/产品 driver。
- **M1a/M1b 迁移切片已完成并进入 main**：M1a（Action IR、P1、A1 四项分析、`AnalysisStore`、最小 `BarrierLedger`、`HelperCatalog`、`P7TerminalSet`、observer、M1a 修正）与 M1b（共享 validators、P4/P3/P5/P6/P7、`ActionLowerer`、flags plan neutral 化、M1b-1c 等价硬门、M1b-2 产品原子切换与删除旧路径）均已提交；过程与复审证据见 `.tmp/age-engine/winmain-evidence/` 的 `impl-03-m1a-*.md`、`impl-03-m1b-*.md`、`review-impl-03-m1b-2.md` 与 `REFACTOR-STATUS.md`。
- **M2 已实现并进入 main**：A1 的 `ActionAvailability` 扩展为接收 caller ABI/allowance 与 frameless facts 投影（`CallerAbi` stamp 依赖、可选 `ValidationInputs`），P5 消费 `ActionAvailability` 执行 plan 中寄存器实参的唯一校验；产品序改为 `P1→P4→P3→A1→P5→P6→P7`；`GenerationValidationInputs.calls` 与 `validate_generation_inputs` 第 4 步已从实现删除（无兼容 alias）；L-5 已按 C 方案关闭（A1 保持 `UnknownProvenance`/`NoTrackedInputs` 且不新增失败，P5 对缺/多源/未投影 fact fail-closed）。F2a 当前行为、`generate_function` 公开签名、`GenerateInputs` 与产品首失败保持；F2b 暂停。M2 只迁移消费/暴露，不搬迁 02 `EcxRolePolicy`/selector/`GuestAbi`/`FunctionTable` 或 01/F1 实现（D-M2-5）；caller ABI this/Reg/stack 摘要与 frame facts 仅曝光，P5 不读取（D-M2-6）。独立复审 H=0/M=1（仅文档同步项，本轮关闭）/L=4；过程与证据见本地 `impl-03-m2-policy.md`、`review-impl-03-m2-policy.md`、`review-03-m2-policy.md`/`review-03-m2-policy-r2.md` 与 `docs-sync-m2.md`。
- **M3a/M3b 已实现并进入 main（M3a-2b 未批准/未实现）**：M3a-1/M3a-3 落地逐屏障 sidecar（`out/coverage/closure-barrier-coverage.json`，schema `age-engine-barrier-coverage/1`，旧 `--json` 的固定 sibling）与唯一 `BarrierSpec`/`BarrierLedger` 的 B0–B7 域/处置、owner batch、B6 唯一 writer trace/TextRange 与失败域观测；旧 `closure-coverage.json` 保持辅助投影（旧 schema/8 桶/root 首失败/旧 CTest/exit 语义不变）。M3a-2a 落地 D15 中性单一值头 `generation_fallback.h`、`GenerationFallbackPolicy` additive 输入、P6 读取/记录与 plan stamp 的 policy id/revision、`LeafCodegenResult.outcome`/`known_gap_fallback` 与 coverage probe 成功判定切换；产品成功只 `Generated`/无 marker，显式 FailClosed/Unsupported 失败不产结果，显式 Abort/Trap rule 在 2a 显式失败（无终止输出/marker/第 9 桶），EH Abort 默认不打开。M3b-1/M3b-2 落地唯一 `validator` 的原生 `FrontendReport`/窗口 helper/`run_frontend_inventory`，observer-only 转换为 coverage、`FrontendInventoryBatch`/`commit_frontend_inventory_batch` owner batch、fresh ledger + root batch skip-only（无 retire/replace API）；B1 candidate 与 CFG/IR 成员分离，F1 三条件证据只在 observer 装配；B3（无 P2）/B7（无 ModuleData）保持 `NotApplicable`/`NotEnumerated`，B6 由 writer 观测。M3 设计 r3 与最终独立复核均 ready（M3a-1/M3a-2a/M3b-1/M3b-2 初轮 fix-first 后已关闭；记录见本地 `review-03-m3-coverage-r3.md`、`impl-03-m3*.md`/`review-impl-03-m3*.md`）；**M3a-2b 未批准/未实现，待 07/12 runtime/Invoker/host 终止合同或用户显式授权，不得以 `std::abort`/`std::terminate`/`__builtin_trap`/通用 `HostCallStmt` 替代**。M3 只增加覆盖观测/前端诊断，不新增 WinMain 能力/支持面。
- **`age_engine_pass` 只剩 test-only observer/观测胶水**（`src/codegen/m1a_observer.cpp`、`generation_observer.cpp`、`barrier_sidecar.cpp`）；`age_engine_gen` 不依赖它，`age_engine_build` 与产品 `age-engine` 不链接它。
- **F2a 当前行为保留**（`EcxRolePolicy`/frameless/ECX this/Reg 实参）；**F2b 暂停**（target writes/clobber 不实现、不排期），当前 target writes 仍要求恰好 `{EAX}`。F2a 是已落地的纵向切片，其代码组织不等于最终架构；M2 的消费/暴露迁移已完成，不把 F2a/F2b 切片名或当前支持面写成最终架构。
- **迁移切片待办（尚未实现）**：M3a-2b（Abort/Trap 实际终止输出/`out::FallbackStmt`/writer/第 9 桶实际产出；未批准，待 07/12 runtime/Invoker/host 终止合同或用户显式授权）、M4（idiom/Composite 组合样例）、M5（FramePlan/EhEmitPlan 计划绑定移到 P3，M6 前置）、M6（模块数据/Import 例子；需先单独设计/复审 `ModuleCodegenResult`/12 接缝）。它们未完成，不得写成已实现，也不得把 03 重构称为整体完成；F2b 暂停。
- **WinMain 仍未生成/执行**：个别 root 的 generated 不能代表 WinMain 可生成，也不能代表其可作为 caller target 调用。当前 WinMain 的失败位置/覆盖率读数以本地 coverage 命令与 `.tmp` 证据为准，不在此冻结；不得声称 WinMain 已生成或可执行。
- **01/10/11 启动链未完成**：01 的 LaunchEnv/PEB/模块表、ImportBinding/IAT、启动装配，10 的完整启动链余项（B1–B5 等；已有的启动子集 catalog/wrapper 不是真实启动链），11 的 helper/CRT 运行时，以及 `EntryInvoker` 接入真实 entry/tmain/WinMain（含 typed entry adapter、WinMain-entry event）均未做；01 的 `EntryInvoker` 与 11 的 `CrtRoute` 只是各自的纯底座/数据校验，不是 WinMain/启动链。
- **当前生成前置/边界**：WinMain 仍受地址逃逸 local、未初始化/SEH 相关 local 读、EBP+index 帧写、target writes/clobber、间接/IAT/route、LEA/FramePlan/EH、8-bit/RMW 等约束；旧 probe-only 能力（div、x87/FP/F64、I64/cdq/shld、movzx、混合 Stack/非-this Reg 参数、未覆盖的 this/fastcall target 形状、RMW/8-bit/indexed/absolute/frame 写等）未解决（32-bit base+disp general store 与 F2a 的 ECX this（含 this ECX + Stack）/frameless/单 ECX Reg 实参已由统一路径支持）。M3a/M3b 的 sidecar 与 D6 只提供覆盖观测/前端诊断，不改变这些支持面或 WinMain 能力边界；D15 当前只承诺 FailClosed/Unsupported 语义，Abort/Trap 终止输出未实现。这些是继续工作/未达，不是须由人裁决的硬阻塞；详情与证据见本地 `capability-ledger.md`、`FEATURE-BLOCKERS.md`。
- **后续顺序**：按设计/父级裁决推进 M4/M5/M6 等迁移；M3a-2b 待 07/12 runtime/Invoker/host 终止合同或用户显式授权另立设计；F2b 暂停；01/10/11 的启动链按其设计与依赖推进。不要用删检查/灌 seed/旧 probe/第二 backend 让 WinMain 变绿。

## 当前边界

- **真实 WinMain/PE entry 仍不可执行**：没有真实 entry 的启动装配/IAT/CRT/tmain/WinMain 生成与执行链，也没有产品 invoker/携带 host 签名的函数表/运行期派发、06 EH lowering/runtime。
- **03 生成器 fail closed**：ABI/指令形态超出唯一 analyzer 与 P6 共享 support predicate 支持面时拒绝，不静默生成；host call 只建模 EAX 返回，target writes 仍要求恰好 `{EAX}`（隐藏输出传播未支持）。当前支持的 general store 是 32-bit `mov dword [base+disp], r32/imm32`（六 GPR base、无 index/absolute/frame）；其余形态与支持面以具名测试/本地台账为准，不在 README 复述清单。
- **D15 当前边界**：`FailClosed` 为默认；`Unsupported` 显式失败、不产 stub/结果；`Abort`/`Trap` 的类型/policy/`KnownGapFallbackMarker` 合同存在，但产品**不生成终止输出**、不设 marker、不产第 9 桶；clean 成功只 `Generated` 且无 marker；第 9 桶只在未来显式 Abort/Trap 终止输出实际产生时出现。
- **11 `CrtRoute` 边界**：`startup_crt_manifest()` 是 `StartupSubset`，不是完整 11 manifest；未声明入口 fail closed（`crt_manifest_incomplete`），只有 `CompleteRouteTable` 才允许默认 T；R 条目的 `abi_id`/host 元数据是占位（`abi_id_placeholder`/`host_metadata_placeholder`）；无运行期 route 表、无 helper、无 CRT 生成/执行。
- 访存 helper 是 unchecked base-first；base 由调用方持有并传入，没有全局 base。契约见 README 与 `src/core/mem_helper.h`。
- 模块边界/落点与目录映射见 README 的“模块目录映射（01–12）”与设计真源；本文件不重复维护。
- 非阻塞 follow-up（来自 M1b-2 独立复审，本地台账）：`age-engine-03-m1b-regression` 的成功文本/失败 `reason` 覆盖精度（L-1）、`age-engine-03-m1b-lowering` 合成 case 的 declaration 逐字期望（L-2）、若干源码注释仍引用旧 emitter（L-5），以及 `tests/m1b_regression_probe.cpp` 的换行规范化 follow-up（L-3）；见本地 `review-impl-03-m1b-2.md`，不把本地工作树快照写进本文件。
- 非阻塞 follow-up（来自 M2 独立复审，本地台账）：L-1 `tests/m1b_regression_probe.cpp` 工作树 CRLF（提交已按 LF 归一）；L-2 实现报告“唯一 availability 发布者”措辞需限定为产品路径（测试内有 crafted publisher）；L-3 `action_lowering_inputs.h` 旧注释与 observation 摘要“exposure only”说明；L-4 `pass_pipeline.cpp` 为 revision 传递 include 整份 `action_lowering_inputs.h` 的可选收紧。见本地 `review-impl-03-m2-policy.md`；本轮只做文档同步，未改代码/测试。
- 非阻塞 follow-up（来自 M3 各片独立复审，本地台账）：`out_writer` 默认路径的 path 字符串构造开销（M3a-1 L-7，语义不变）；sidecar 在无 `--json` 时仍做结构校验、sidecar 成功而旧 JSON 写失败时两文件不成对更新、自定义旧 JSON basename 的 projection 仍写默认名（M3a-3 L-1..L-3）；M3b-2 的 many helper 非全局事务（单 batch 原子、头文件合同说明）、B0 root/inventory 共用 `B0_FunctionCandidates` domain、`Other` evidence 只对失败/gap 候选生效、B0 gap 无证据 Unresolved 归 `FrontendWindowFailed` owner03（已披露接受边界）；设计 r3 的版本标记/stage 命名文字一致性在本轮同步说明。见本地 `review-impl-03-m3*.md`、`review-03-m3-coverage-r3.md`；本轮只做文档同步，未改代码/测试。

## 怎么查

```bash
pnpm tools requirements plan                  # 需求/进度真源
ctest --test-dir apps/age-engine/out -N       # 当前注册的 CTest（不手抄数字）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m1b-regression$' # 唯一生成入口 current-output 回归
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m2-availability$' # ActionAvailability/CallerAbi 与 P5 迁移（pure）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m1b-(static|lowering|plan-call)$' # pass pipeline/边界（按改动面）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-(action-ir|pass-data|pass-ledger|fallback-policy|m1a-static|m1a-flags-lowering|m1a-sparse)$' # Action IR/A1/账本
ctest --test-dir apps/age-engine/out -R '^age-engine-03-coverage'   # 覆盖率测量（selftest + 资产门 real；同目录写/校验 barrier sidecar）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-(barrier-coverage|unified-analyzer|fallback-policy)$' # 屏障 sidecar/前端诊断/D15 policy（pure）
ctest --test-dir apps/age-engine/out -R '^age-engine-11-crt-route$' # CRT route 纯数据/校验
ctest --test-dir apps/age-engine/out -R '^age-engine-(01-entry-invoker|03-general-write)' # 01 EntryInvoker / general write（按改动面）
git log --oneline -- apps/age-engine          # 变更历史
```

- 构建/测试/口径/落点：`apps/age-engine/README.md`；模块设计：`docs/05-redesign/2026-12-17-lift-module-design/README.md`。
- 本地任务台账与历史证据在 `.tmp/age-engine/winmain-evidence/`（gitignored，非必需路径，不作稳定依据）；当前迁移切片与 M1a/M1b/M2/M3 记录见 `REFACTOR-STATUS.md`，能力与阻塞见 `capability-ledger.md`、`FEATURE-BLOCKERS.md`；本轮文档同步报告见 `docs-sync-m3.md`。
