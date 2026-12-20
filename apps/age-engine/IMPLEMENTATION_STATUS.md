# age-engine 实现状态

> 状态文档（非稳定契约）：只保留当前阶段、不可执行边界与“怎么查”，不维护逐模块计数、逐提交快照或逐 CTest 数字。设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)，构建/落点/口径见 [README.md](README.md)。
> 本地证据路径 gitignored，不是必需路径。

## 当前状态

- **03 只有一条直接生成路径**：唯一 `analyze_function`（decode/CFG/分类/数据流）→ Action IR/P1 → P4 → P3 → A1 → P5 → P6 → P7/ActionLowerer → 唯一 `out::write_function`。`PassManager`/`AnalysisStore`/`HelperCatalog`/`P7TerminalSet` 与共享 validators/`generation_entry` 各一份；`ActionLoweringFlags`/`ActionLoweringPlan` 由 A1/P6 发布，flags plan 在 neutral `flags_plan.{h,cpp}`。P5 消费 A1 发布的 `ActionAvailability`；A1 的 `ValidationInputs` 需求为可选（缺省时发布无 caller ABI allowance 的 availability），P5 的 `ValidationInputs` 需求为必需；validation 输入存在时 `CallerAbi` 是 availability 的 stamp 依赖。
- **P3 计划绑定是当前产品路径**：`action_plan_binding.*` 校验 FramePlan/EhEmitPlan，并移除由 host frame plan 吸收的 FrameStructure 节点。不能把它当作待迁移项。
- **旧 `CfgEmitter` 产品路径已删除**：`src/codegen/cfg_emitter.*`、旧 per-instruction emit 与候选 `action_generate_candidate.{h,cpp}` 均不在树中；`generate_function` 只跑唯一 action pipeline。没有第二 analyzer/generator/emitter/writer/产品 driver。
- **`GenerateInputs` 只有 calls/frame_plan/eh_emit_plan/validation；生成结果只有 symbol/declaration/definition**。生成主路径不再有 observer/ledger/sidecar/coverage 库，测试直接链接 `age_engine_gen`。
- **F2a 当前行为保留**（frameless/ECX this/Reg 实参）；**F2b 暂停**（target writes/clobber 不实现），当前 target writes 仍要求恰好 `{EAX}`。
- **WinMain 仍未生成/执行**：个别 root 的 generated 不能代表 WinMain 可生成，也不能代表其可作为 caller target 调用；不得声称 WinMain 已生成或可执行。
- **01/10/11 启动链未完成**：01 的 LaunchEnv/PEB/模块表、ImportBinding/IAT、启动装配，10 的完整启动链余项（已有的启动子集 catalog/wrapper 不是真实启动链），11 的 helper/CRT 运行时，以及 `EntryInvoker` 接入真实 entry/tmain/WinMain 均未做；01 的 `EntryInvoker` 与 11 的 `CrtRoute` 只是各自的纯底座/数据校验。
- **当前生成前置/边界**：WinMain 仍受地址逃逸 local、未初始化/SEH 相关 local 读、EBP+index 帧写、target writes/clobber、间接/IAT/route、LEA/FramePlan/EH、8-bit/RMW 等约束；旧 probe-only 能力（div、x87/FP/F64、I64/cdq/shld、movzx、混合 Stack/非-this Reg 参数、未覆盖的 this/fastcall target 形状、RMW/8-bit/indexed/absolute/frame 写等）未解决（32-bit base+disp general store 与 F2a 的 ECX this（含 this ECX + Stack）/frameless/单 ECX Reg 实参已由统一路径支持）。这些是继续工作/未达，不是须由人裁决的硬阻塞；详情与证据见本地 `capability-ledger.md`、`FEATURE-BLOCKERS.md`。
- **模块数据/Import 仍未实现**：模块数据/Import 例子不在当前产品中；相关形态在 03 侧 fail closed。间接/IAT/route、EH lowering/runtime 同样未实现。

## 当前边界

- **真实 WinMain/PE entry 仍不可执行**：没有真实 entry 的启动装配/IAT/CRT/tmain/WinMain 生成与执行链，也没有产品 invoker/携带 host 签名的函数表/运行期派发、06 EH lowering/runtime。
- **03 生成器 fail closed**：ABI/指令形态超出唯一 analyzer 与 P6 共享 support predicate 支持面时拒绝，不静默生成；host call 只建模 EAX 返回，target writes 仍要求恰好 `{EAX}`（隐藏输出传播未支持）。当前支持的 general store 是 32-bit `mov dword [base+disp], r32/imm32`（六 GPR base、无 index/absolute/frame）；其余形态与支持面以具名测试/本地台账为准，不在 README 复述清单。
- **11 `CrtRoute` 边界**：`startup_crt_manifest()` 是 `StartupSubset`，不是完整 11 manifest；未声明入口 fail closed（`crt_manifest_incomplete`），只有 `CompleteRouteTable` 才允许默认 T；R 条目的 `abi_id`/host 元数据是占位（`abi_id_placeholder`/`host_metadata_placeholder`）；无运行期 route 表、无 helper、无 CRT 生成/执行。
- 访存 helper 是 unchecked base-first；base 由调用方持有并传入，没有全局 base。契约见 README 与 `src/core/mem_helper.h`。
- 模块边界/落点与目录映射见 README 的“模块目录映射（01–12）”与设计真源；本文件不重复维护。
- 非阻塞 follow-up：`tests/m1b_regression_probe.cpp` 的换行规范化与 `age-engine-03-m1b-regression` 覆盖精度、`age-engine-03-m1b-lowering` 合成 case 的 declaration 逐字期望、若干源码注释仍引用旧 emitter；见本地 `review-impl-03-m1b-2.md`，不把本地工作树快照写进本文件。

## 怎么查

```bash
pnpm tools requirements plan                  # 需求/进度真源
ctest --test-dir apps/age-engine/out -N       # 当前注册的 CTest（不手抄数字）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m1b-regression$' # 唯一生成入口 current-output 回归
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m2-availability$' # ActionAvailability/CallerAbi 与 P5 迁移（pure）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-m1b-(static|lowering|plan-call)$' # pass pipeline/边界（按改动面）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-(action-ir|pass-data|m1a-static|m1a-flags-lowering|m1a-sparse)$' # Action IR/A1/视图
ctest --test-dir apps/age-engine/out -R '^age-engine-03-unified-analyzer$' # 唯一前端 analyzer/窗口 helper（pure）
ctest --test-dir apps/age-engine/out -R '^age-engine-11-crt-route$' # CRT route 纯数据/校验
ctest --test-dir apps/age-engine/out -R '^age-engine-(01-entry-invoker|03-general-write)' # 01 EntryInvoker / general write（按改动面）
git log --oneline -- apps/age-engine          # 变更历史
```

- 构建/测试/口径/落点：`apps/age-engine/README.md`；模块设计：`docs/05-redesign/2026-12-17-lift-module-design/README.md`。
- 本地任务台账与历史证据在 `.tmp/age-engine/winmain-evidence/`（gitignored，非必需路径，不作稳定依据）；能力与阻塞见 `capability-ledger.md`、`FEATURE-BLOCKERS.md`。
