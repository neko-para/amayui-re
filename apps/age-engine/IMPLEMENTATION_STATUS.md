# age-engine 实现状态

> 稳定口径文档：只保留当前阶段/优先级、不可执行边界与“怎么查”，不维护逐模块计数、逐提交快照或逐 CTest 数字。设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)，构建/落点/口径见 [README.md](README.md)。

## 当前阶段

- 03 分析/生成架构重构（R0–R5：唯一 `analyze_function` → `abi_facts_from_analysis` → `resolve_call_plans` → `generate_function` → `CfgEmitter` → `out_writer` 主路径）已完成；旧 probe 路径已退役。
- 唯一主路径的只读覆盖率测量探针已落地（`age_engine_03_coverage_probe`）；测量读数只作本地报告，不入库。WinMain 新能力，以及 01/10/11 的 shim/CRT/启动/EntryInvoker 尚未完成。
- 用户口径：先完成架构梳理和重构，再做覆盖率测量与新功能；之后补 codegen/shim 以实现 WinMain 生成并加载执行。覆盖率测量入口已落地，后续按测量桶推进 WinMain 新能力与 01/10/11 shim/CRT/启动/EntryInvoker。

## 当前边界

- **真实 WinMain/PE entry 仍不可执行**：没有产品 invoker、携带 host 签名的函数表/启动链、EH lowering/runtime；WinMain 的 ABI/绑定可分析不等于可生成/可执行。
- 生成器支持合同 fail closed（I32/EAX/32 返回、`writes` 恰好 `{EAX}`、纯 Stack 或纯六值 GPR 参数等）；未支持形态见 README“唯一分析/生成路径（03）”的 feature 清单，不在此复述。
- 访存 helper 是 unchecked base-first；base 由调用方持有并传入，没有全局 base。契约见 README 与 `src/core/mem_helper.h`。
- 模块边界/落点与目录映射见 README 的“模块目录映射（01–12）”与设计真源；本文件不重复维护。

## 怎么查

```bash
pnpm tools requirements plan                  # 需求/进度真源
ctest --test-dir apps/age-engine/out -N       # 当前注册的 CTest（不手抄数字）
ctest --test-dir apps/age-engine/out -R '^age-engine-03-coverage'   # 覆盖率测量（selftest + 资产门 real）
git log --oneline -- apps/age-engine          # 变更历史
```

- 构建/测试/口径/落点：`apps/age-engine/README.md`；模块设计：`docs/05-redesign/2026-12-17-lift-module-design/README.md`。
- 本地任务台账与历史证据在 `.tmp/age-engine/`（gitignored，非必需路径，不作稳定依据）。
