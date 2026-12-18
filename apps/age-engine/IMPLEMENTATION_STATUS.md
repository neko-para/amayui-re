# age-engine 实现状态

> 粗粒度模块快照，不逐提交/逐函数维护；设计真源是 [lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)。**当前优先级：WinMain 翻译接入**。

## 模块状态

| 模块 | 状态 | 当前实现与主要缺口 |
|---|---|---|
| 01 装载 / 启动 | 部分 | 产品 `load_module`、PE 解析、固定映射、Entry/Export 根（`0x4EDBDE`/`0x4B52F0`）已有；无 startup/启动包装、IAT/AGERC、ModuleManifest/ModuleScope，不执行 entry。 |
| 02 函数发现 / ABI / 函数表 | 部分 | S2 直接 call/jmp、S3 address-taken、S6 `.lst` 候选与 AOT closure root 对照；公共 ABI lowering/inference、共享 validator/CFG、最小 FunctionTable 已有；无产品 FunctionTable/ownership/root registration/invoker；旧 per-shape wrapper 待 P6 清理。 |
| 03 指令解码 / IR / 代码生成 | 部分 | 共享 decode/IR/CFG/validator/emitter 已建立；15 个真实 AGE 函数 probe 可生成；无 guest call/entry、完整 EH lowering、05 FramePlan；WinMain/entry 尚不可翻译执行。 |
| 04 地址空间 / arena / 堆 / 句柄 | 部分 | Arena/VA、StackRegion/StackDesc、访存 helper 已有；无多堆、HandleTable、完整 checked helper 和 S7 集成。 |
| 05 栈 / 线程 / TLS / PTD | 部分 | host 侧 StackDesc、GuestThreadCtx/TEB、TLS/FLS 真值、macOS arm64 HostStackSwitch、真实 OS 线程 ThreadManager、主线程绑定、ThreadWait 已跑通；无 guest CreateThread/ABI 调用、FLS 回调、PTD、host TEB；10/11 未接。 |
| 06 C++ EH + SEH4 | 部分 | 已识别 544 handler stubs、75 try、39 SEH4 frames；已解析 FuncInfo/TryBlockMap/HandlerType/UnwindMap、SEH4 scopes、EH window/owner candidates；无 02 ownership proof、FunctionPlan、EH lowering/runtime、SEH4 T/E6、filter 执行。 |
| 07 硬件异常 / translator 桥 | 未开始 | 无 FaultRecord/桥/终止协约。 |
| 08 RTTI / exception_ptr | 未开始 | 无 RTTI/exception_ptr 支持。 |
| 09 FP / x87 / SSE / fenv | 部分 | 仅窄 FP leaf probe；无 FP 子系统、x87/SSE/MMX/fenv。 |
| 10 Win32 shim | 未开始 | 无 shim catalog/API 实现；SDL3 尚未接入 vcpkg（预期继续用 SDL）。 |
| 11 CRT / STL 运行时与 helper | 未开始 | 无 CRT manifest/route/分配器/格式化/PTD/TLS 支持。 |
| 12 构建 / 生成管线 / 验证 | 部分 | CMake/Ninja/C++20、Zydis、单一 `out` 构建树和真实资产 probe；无 pin/manifest、产品生成管线和完整启动。当前 CTest 50 条。 |

## 当前边界

- 现有真实函数均通过 probe 夹具调用；**当前不能从 WinMain/PE entry 执行真实游戏**。
- host 调用契约为 base-first；读 helper 接受 const base，写 helper 接受 mutable base；无全局 base。
- WinMain 接入仍被 03 call/entry、02 产品 FunctionTable/ownership/ABI、06 EH lowering、10 shim、11 CRT 和 01 startup 阻塞。
- 资产 pin/SHA/manifest/强制校验按用户裁决推迟到分发阶段。

## 下一步

1. 先做 WinMain 接入证据链：01 Entry/Export + 02 发现候选 + 06 EH 窗口，确认真实 WinMain/entry 归属、ABI 与 SEH 合同。
2. 再补 02 产品 FunctionTable/ownership/ABI 与 03 call/入口 lowering；随后接 06 EH lowering、10/11。
3. 在此之前继续装载/发现/EH/线程的 host 级 probe，不宣称产品可启动。

## 怎么查

```bash
cd apps/age-engine
ctest --test-dir out -N
git log --oneline -- .
```

实现细节看 `README.md`、代码、测试和 `.tmp/age-engine` 报告；本文件不逐项维护。
