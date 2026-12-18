# age-engine 实现状态

> 粗粒度里程碑快照：不随每次提交实时更新，不记录逐函数、逐提交或逐读数的细节。设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)。当前能力与提交历史以 `git log`、代码和测试为准。

## 模块状态

| 模块 | 状态 | 当前实现与主要缺口 |
|---|---|---|
| 01 装载 / 模块 / 启动 | 部分 | PE 读取、Entry/Export 根、固定基址映射已有；无产品 loader、IAT/AGERC、启动包装和模块 manifest。 |
| 02 函数发现 / ABI / 函数表 | 部分 | `GuestAbi`/`FunctionEntry`/最小 `FunctionTable` 与若干 probe-only ABI 形状；无函数发现、通用调用点/方法槽 ABI 分类和产品函数表。ABI 是分析与边界 lowering，不按函数形状枚举生成路径。 |
| 03 指令解码 / IR / 代码生成 | 部分 | 有 Zydis decode、IR、若干 probe-only 代码生成路径和真实函数夹具；无 call、完整 SSA、guest 栈/`FramePlan` 和完整控制流/异常。当前在收敛 ABI 与 codegen 的分层，避免每种函数形状一套 parse/gen。 |
| 04 地址空间 / arena / 堆 / 句柄 | 部分 | 4 GiB Arena/VA、页管理和 probe-only 访存 helper 已有；无多堆、`HandleTable`、完整 checked helper、S6 栈/TEB 和 S7 集成。 |
| 05 栈 / 线程 / TLS / PTD | 未开始 | 无 `GuestThreadCtx`/TEB/TLS/FLS、arena 栈、`FramePlan`、线程表。 |
| 06 C++ EH + SEH4 | 未开始 | 无 EH/SEH 分析与运行期。 |
| 07 硬件异常 / translator 桥 | 未开始 | 无 `FaultRecord`/fault 桥/终止协约。 |
| 08 RTTI / exception_ptr | 未开始 | 无 RTTI/exception_ptr 支持。 |
| 09 FP / x87 / SSE / fenv | 部分 | 仅有窄 FP leaf 夹具；无 FP 子系统、x87/SSE/MMX 翻译、fenv/MXCSR。 |
| 10 Win32 shim | 未开始 | 无 shim catalog/API 实现；SDL3 尚未接入 vcpkg（shim 预期继续用 SDL）。 |
| 11 CRT / STL 运行时与 helper | 未开始 | 无 CRT manifest/route/分配器/格式化/TLS 支持。 |
| 12 构建 / 生成管线 / 验证 | 部分 | CMake/Ninja/C++20、Zydis、单一 `out` 构建树和真实资产 probe 已有；无 pin/manifest、产品生成管线和完整启动。 |

## 当前边界

- 现有代码生成主要是 probe-only 的指令/形态切片；真实 AGE 函数是夹具，不等于产品可自动生成范围。
- host 调用契约是 base-first；读 helper 接受 const base，写 helper 接受 mutable base；没有全局 base。
- guest 栈、call、EH/SEH、fault 桥、完整 FP、产品 loader 和产品 invoker 尚未实现。
- 资产 pin/SHA/manifest/强制校验按用户裁决推迟到分发阶段。

## 未决 / 暂停

- 模块 05–08、10–11 尚未开始。
- 02 函数发现、调用点 ABI 分类和产品函数表待做。
- 04 S3 堆、S4 `HandleTable`、S6 栈/TEB 等未开始；`HandleTable` 此前已取消。
- B2 产品基座决策（Stage0/Full、正常退出、ModuleScope/AGERC 默认、Win64 参考编译器）未定。

## 怎么查

```bash
git log --oneline -- apps/age-engine
ctest --test-dir apps/age-engine/out -N
```

实现细节看 `apps/age-engine/README.md`、代码和 design 文档；本文件不再维护逐项细节。
