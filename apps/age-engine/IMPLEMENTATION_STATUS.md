# age-engine 实现状态

> 稳定口径文档：只保留当前阶段/优先级、不可执行边界与“怎么查”，不维护逐模块计数、逐提交快照或逐 CTest 数字。设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)，构建/落点/口径见 [README.md](README.md)。

## 当前阶段

- 03 分析/生成架构重构（R0–R5）已完成：唯一 `analyze_function` → `abi_facts_from_analysis` → `resolve_call_plans` → `generate_function` → `CfgEmitter` → `out_writer` 主路径；旧 probe 路径已退役。
- 唯一主路径的只读覆盖率测量探针已落地（`age_engine_03_coverage_probe`）；读数只作本地报告，不入库。覆盖率的 `generated` 是逐 root 的 codegen 结果，不等于 target 闭包可链接/可执行。
- 已落地的能力切片：01-S1 `EntryInvoker`（纯入口调用底座）、03 通用 32-bit guest 写（`mov [base+disp], r32/imm32`，六 GPR base、no index/absolute/frame，发射 `mem::wr32`）、11-S1 `CrtRoute`（纯数据/校验，`StartupSubset` 启动子集）。每片只覆盖自身接口，不是 WinMain/真实启动。
- **WinMain 仍未生成/执行**：覆盖率测量中 `0x4BA890` 仍停在 `call_plan_failed`（`TargetNotCallable`，`call 0x4BA8E2` → target `0x48E600`）；`0x4D88B0` 等 root 已 generated 不等于作为 caller target 可调用（target writes 仍恰好 `{EAX}`）。
- **当前 03 下一片尚未实现**：F2（frameless / ECX this / caller-target ABI + target writes/clobber）设计已复审但未通过（H1/M1–M5 待修；需修后短复审），尚未实现；F2a 还不能进入；不得把 this/frameless/target writes/clobber 写成已支持。
- **01/10/11 启动链未完成**：01-S2 LaunchEnv/PEB/模块表、01-S3 ImportBinding/IAT、01-S4 启动装配/真实入口，10-B1..B5，11-S2 `_memcpy/_memcpy_0/_memmove/_memset` helper，以及 EntryInvoker 接入真实 entry/tmain/WinMain（含 typed entry adapter `03/12-E`、`12/03-E` WinMain-entry one-shot event）均未做。11-S1 不是完整 11 manifest、不是 CRT 运行时、不是真实启动。
- 其他缺口：05 TlsFlsService/FramePlan 消费、06 Stage0/EH 发射、07 trap/terminate、09 CpuFeature、12 运行期函数表/pin/启动管线，以及 03 的 LEA/FramePlan/EH、RMW/8-bit/indexed/absolute/frame 写等 feature；WinMain 生成前置还包括 23 条 non-seed local read（22 条地址逃逸 + 1 条未初始化/SEH 相关）与 11 条 EBP+index 帧写（见本地 `FEATURE-BLOCKERS.md` §1–§3）。
- **后续顺序**：10-P0（01/10 端口/数据所有权冻结）可做；11-S2 等 04 `mem::copy/move/fill`；01-S2 在 01/10-P0 之后；F2 需先修设计（H1/M1–M5）并短复审，之后才可进入 F2a。
- 工程前置与剩余切片是“未达/继续工作”，不是必须由人裁决的硬阻塞。

## 当前边界

- **真实 WinMain/PE entry 仍不可执行**：01-S1 `EntryInvoker` 只是纯入口调用底座，不是 WinMain/PE entry/CRT/tmain 启动链；没有真实 entry 的启动装配/IAT/CRT/tmain/WinMain 生成与执行链，也没有产品 invoker/携带 host 签名的函数表/运行期派发、06 EH lowering/runtime。
- 03 生成器支持合同 fail closed（I32/EAX/32 返回、`writes` 恰好 `{EAX}`、纯 Stack 或纯六值 GPR 参数；target `this`/寄存器参数、target writes 超出 `{EAX}` 仍拒绝）；当前唯一支持的 general store 是 32-bit `mov dword [base+disp], r32/imm32`（六 GPR base、no index/absolute/frame）；其余未支持形态见 README“唯一分析/生成路径（03）”的 feature 清单，不在此复述。
- **11-S1 `CrtRoute` 边界**：`startup_crt_manifest()` 是 `StartupSubset`，不是完整 11 manifest；未声明入口 fail closed（`crt_manifest_incomplete`），只有 `CompleteRouteTable` 才允许默认 T；R 条目的 `abi_id`/host 元数据是占位（`abi_id_placeholder`/`host_metadata_placeholder`）；无运行期 route 表、无 11-S2 helper、无 CRT 生成/执行。
- 访存 helper 是 unchecked base-first；base 由调用方持有并传入，没有全局 base。契约见 README 与 `src/core/mem_helper.h`。
- 模块边界/落点与目录映射见 README 的“模块目录映射（01–12）”与设计真源；本文件不重复维护。

## 怎么查

```bash
pnpm tools requirements plan                  # 需求/进度真源
ctest --test-dir apps/age-engine/out -N       # 当前注册的 CTest（不手抄数字）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-coverage'   # 覆盖率测量（selftest + 资产门 real）
ctest --test-dir apps/age-engine/out -R '^age-engine-11-crt-route$' # 11-S1 CrtRoute 纯数据/校验
ctest --test-dir apps/age-engine/out -R '^age-engine-(01-entry-invoker|03-general-write)' # 01-S1 / general write（按改动面）
git log --oneline -- apps/age-engine          # 变更历史
```

- 构建/测试/口径/落点：`apps/age-engine/README.md`；模块设计：`docs/05-redesign/2026-12-17-lift-module-design/README.md`。
- 本地任务台账与历史证据在 `.tmp/age-engine/`（gitignored，非必需路径，不作稳定依据）。
