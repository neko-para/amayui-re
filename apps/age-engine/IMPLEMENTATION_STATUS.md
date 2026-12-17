# age-engine 实现状态

> 快照日期：2026-12-17（Asia/Shanghai）  
> 实现基线：`3ebd0ca7`（`feat: add 04 S2 VA manager`）  
> 范围：`apps/age-engine`。设计真源仍是 `docs/05-redesign/2026-12-17-lift-module-design/`；本文件只记录当前实现情况，不替代设计，也不把 probe 能力当产品能力。  
> 状态标记：**已落地** = 有实现与本阶段验证；**部分** = 只有设计中的部分切片；**未开始** = 尚无代码；**暂停/取消** = 明确未继续或已撤回。

## 1. 模块总览（01–12）

| 模块 | 设计 | 状态 | 已落地 | 主要缺口 / 限制 |
|---|---|---|---|---|
| 01 装载 / 模块 / 启动 | [01-loader-modules-startup.md](../../docs/05-redesign/2026-12-17-lift-module-design/01-loader-modules-startup.md) | **部分** | L0a：PE32 读取、SHA-256、导入/导出元数据；L0b：Entry/Export 根；L1：固定基址映射（PE 头、节、BSS、页保护） | 无 ModuleManifest/L2 IAT/L3 AGERC/动态模块/L4 启动包装；无 module 表、PEB、模块号最终分配、导入绑定、根注册；L1 目前只在构建期探针使用，不是产品 loader；pin 未做（开发期按用户裁决延后） |
| 02 函数发现 / ABI / 函数表 | [02-function-abi.md](../../docs/05-redesign/2026-12-17-lift-module-design/02-function-abi.md) | **部分** | 02-0：canonical `GuestAbi`/`FunctionEntry`/最小 `FunctionTable`；02-1：从 03 的 V1 `AbiFacts` 推断 0 参数 I32/EAX leaf ABI | 无函数发现、直接调用/地址取根发现、`register_module_functions` 产品路径；无栈参/寄存器参、`this` 推断、I64/void/FP/EH 返回、varargs/sret/fastcall/T0–T5、合成 `guest_fn32`、invoker、运行期表；无 `Confidence`/来源字段；不是产品 ABI 分析 |
| 03 指令解码 / IR / 代码生成 | [03-instruction-codegen.md](../../docs/05-redesign/2026-12-17-lift-module-design/03-instruction-codegen.md) | **部分** | S0a：Zydis LEGACY_32 解码、归一化 IR、V1 分类/flags 事实；S1a：V1 直线叶低层 C++ codegen；S1b：V1 直线叶 `AbiFacts` | 03 codegen 闭表仍只支持无显式内存、无分支、无调用、无完整帧的 32 位 GPR 直线叶（结构 prologue/epilogue 跳过，写限制 EAX/ECX/EDX）；无栈参/帧分析、ESP/EBP 值化、访存、flags 活性与计算、CFG/SSA 完整、cmp/jcc、call/间接/尾跳、helper 发射、FP/SSE/x87/EH/异常、故障站点；不是完整 S1/S2/S3 |
| 04 地址空间 / arena / 堆 / 句柄 | [04-memory-arena.md](../../docs/05-redesign/2026-12-17-lift-module-design/04-memory-arena.md) | **部分** | S1：4 GiB 对齐/4 GiB Arena、页状态、区域、commit/decommit/protect、宿主页粗化；S2：VA 管理器（64 KiB 保留、4 KiB 提交/退回/保护、query、release），Arena 增补持锁 `snapshotRegion` | 无 S3 多堆/`Heap*`、S4 `HandleTable`（本轮已取消，未提交）、S5 `mem::` 访存 helper、S6 `reserveStack`/TEB/PEB 区域、S7 集成；`ValueRange` 仅声明未实现；镜像 `image_code` 未设置；VA query 对收窄 `ArenaConfig` 的用户窗口分类未反映 |
| 05 栈 / 线程 / TLS / PTD | [05-stack-threads-tls.md](../../docs/05-redesign/2026-12-17-lift-module-design/05-stack-threads-tls.md) | **未开始** | 无 | 无 `GuestThreadCtx`/TEB/TLS/FLS、arena 栈、`run_on_guest_stack`、`FramePlan`、`ThreadControl`/线程表、动态栈、PTD 接入 |
| 06 C++ EH + SEH4 | [06-eh-seh.md](../../docs/05-redesign/2026-12-17-lift-module-design/06-eh-seh.md) | **未开始** | 无 | 无 EH/SEH 计划、帧描述符、cleanup、`NormalExitSpecial`、EH/SEH 生成/运行期 |
| 07 硬件异常 / translator 桥 | [07-fault-bridge.md](../../docs/05-redesign/2026-12-17-lift-module-design/07-fault-bridge.md) | **未开始** | 无 | 无 `FaultRecord`/`GuestExceptionView`、fault 分类/桥、译码器状态、终止/退出码合同 |
| 08 RTTI / exception_ptr | [08-rtti-exceptionptr.md](../../docs/05-redesign/2026-12-17-lift-module-design/08-rtti-exceptionptr.md) | **未开始** | 无 | 无 RTTI 校验/type_match、`exception_ptr`、`StartupExceptionPtrRoute` |
| 09 FP / x87 / SSE / fenv | [09-fp.md](../../docs/05-redesign/2026-12-17-lift-module-design/09-fp.md) | **未开始** | 无 | 无 `CpuFeature`/`MathEntry`、x87/SSE/MMX helper、FP 策略/异常映射 |
| 10 Win32 shim | [10-win32-shim.md](../../docs/05-redesign/2026-12-17-lift-module-design/10-win32-shim.md) | **未开始** | 无；SDL3 尚未接入 vcpkg（用户已说明 shim 预期继续使用 SDL） | 无 `ShimCatalog`/API 声明、Win32 实现/错误域、COM/回调、线程/消息、文件/资源等 |
| 11 CRT / STL 运行时与 helper | [11-crt-stl-runtime.md](../../docs/05-redesign/2026-12-17-lift-module-design/11-crt-stl-runtime.md) | **未开始** | 无 | 无 `CrtManifest`/route/override、分配器接入、格式化/PTD、TLS/FLS、启动/退出 |
| 12 构建 / 生成管线 / 验证 | [12-build-validation.md](../../docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md) | **部分** | CMake/Ninja/C++20 + vcpkg Zydis；一个 `out` 构建树；V1 合成 PE 生成管线；真实 AGE 简单叶生成管线；生成物落 `out/gen/...`；15 条 CTest（其中 2 条资产条件） | 非通用生成器；无 pin/manifest、无 `--verify-generated`、无模块 manifest/runtime table、无 Stage0/Full 产品模式与启动；无 IAT plan/校验；Windows not_run；最近只跑相关具名测试，未跑全量；根/最终身份/模块号仍是 probe 语义 |

## 2. 代码生成能力的当前边界

| 能力 | 当前情况 |
|---|---|
| 03 codegen 能接受的形态 | 32 位 GPR 直线叶：`mov`、`add/sub/and/or/xor`（含 `xor r,r`/`sub r,r` 清零习语）、`nop`、结构 prologue/epilogue 跳过、`ret`/`ret imm16`；无显式内存、无分支、无 call/间接、无完整帧、无 FP/SSE/MMX/rep/lock/段/EH |
| 03 写限制 | 只允许写 EAX/ECX/EDX；写 EBX/ESI/EDI 或 ESP/EBP 值操作拒绝 |
| 02 ABI 推断范围 | 仅从 V1 `AbiFacts` 推断 0 参数、I32/EAX、`RetImm=0`、`NoStackAccess`/`frame_unknown=false`；不推断栈参/寄存器 `this`/I64/void/FP/EH |
| 已生成的真实 AGE 函数 | **`0x4D3DA0` 一个**：`33 C0 C3`（`xor eax,eax; ret`）→ `lift_fn_1_004d3da0()` 返回 `0`；root 是 probe-only 地址取根，module/owner 1 是 probe 临时赋值 |
| 合成 V1 | 仍生成 `mov eax,7; add eax,8; ret` → `15`（module 65535 / EA 0x70001000） |
| 0x4D7090 | 实际为 cdecl 1 参数、两次内存读、无分支的 getter；**尚未生成**（需要栈参数 ABI、简单帧/参数映射、访存 helper） |
| 0x401000 | 当前资产 `.text` 起点上的长度受限**比较函数**，**不是 memcpy，也不是 entry**；真实 entry RVA 为 `0xEDBDE`（EA `0x4EDBDE`）；**尚未生成**（需要栈参数、帧、内存、flags/jcc/CFG、callee-saved 保存等）；不要生成或误称为 memcpy |
| 0x4D3DA0 之外的真实函数 | 目前不能生成；不是“基础设施完成就会自动生成” |

> 结论：01 L1 映射、04 Arena/VA、02 ABI 数据模型等是运行期/分析基建，**不会自动扩大 03 的可生成函数集**。要生成更多真实代码，下一步必须补 02/03 的栈参数/帧/访存/flags/CFG 以及 04 S5（和 05 `FramePlan` 等）；`0x401000` / `0x4D7090` 还不在地址取根结果里，需要 probe root 或 02 函数发现。

## 3. 构建、测试与隔离

| 项 | 当前状态 |
|---|---|
| 构建 | `apps/age-engine/out` 唯一构建树；CMake/Ninja/C++20；vcpkg manifest 提供 Zydis 4.1.1#1 / Zycore 1.5.2 |
| 目标 | `age_engine_contracts` INTERFACE；`age_engine_core` STATIC（04 + runtime entry）；`age_engine_gen` STATIC（01/02/03 构建期，PRIVATE Zydis 与 core，产品不链）；`age-engine` 产品只链 core |
| 生成物 | 只在 `out/gen/v1`、`out/gen/v1_real`；不入库；没有 `out-*` |
| CTest | 当前资产在场时 15 条：13 条顶层（pure）+ `age-engine-v1-real-leaf`、`age-engine-image-map-real` 两条资产条件；缺资产时不注册这两条，不静默 skip |
| 最近验证 | 映射、真实叶、VA、ABI、facts、leaf codegen、合成 V1 等具名用例通过；**未跑全量 CTest**；Windows not_run；Linux not_run |
| 链接隔离 | 产品只链 core；V1 host probes 只链 contracts + 生成源，不链 gen/Zydis/core；V1 generator 链 gen（含 Zydis 与经 gen 的 core）；映射探针链 gen+core；这些不是产品链接 |
| 测试资产 | 真实 AGE 资产 SHA-256：`1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`；真实映射固定 `0x400000`、`SizeOfImage 0x1C4000`、8 节、452 页、310 个导入槽保持原值 |
| 真实映射观测 | `0x401000` 处只读打印 `55 8B EC 8B 4D 0C 8B 55 08 56 8B 75 10 57 83 FE`；仅作映射字节核对，不生成函数 |

## 4. 当前暂停 / 取消 / 未决

| 项 | 状态 |
|---|---|
| pin / SHA / manifest / 资产校验 | 按用户裁决 **开发期暂停**；未提交 pin 改动；最终分发时再处理。当前真实探针能读到资产 SHA 并写入生成注释，但没有 pin 强制/最终 manifest |
| 04 S4 `HandleTable` | 本轮已启动后按“基建不等于代码生成”的优先级 **取消**；未提交，工作树已撤回 |
| 04 S3 堆 / S5 访存 / S6 栈/TEB | 未开始 |
| 05–11 | 未开始 |
| 02 函数发现 / 直接调用根 / 运行期函数表 | 未开始；真实 V1 只用 probe-only address-taken 候选扫描 |
| B2 产品基座 | 需要用户裁决：Stage0 是否首阶段（U3）、S0-6 正常退出（U4）、ModuleScope/AGERC 默认（U16）、Win64 参考编译器（U2）；当前未进入产品启动路径 |
| 代码生成下一步目标 | 待用户选择：`0x4D7090` getter（较小） / `0x401000` compare（更大） / 先补函数发现 + 05 FramePlan + 04 S5 等基础 |
| 当前节奏 | 用户已选择“暂停、先看总结”；不要在本状态文档之外自动恢复实现；恢复时更新本表 |

## 5. 证据与提交

- 设计模块目录：[lift-module-design](../../docs/05-redesign/2026-12-17-lift-module-design/README.md)
- 主要实现提交（由旧到新）：
  - `b865a7cb` V1 synthetic generation/host probe
  - `d94f5605` 03 S1b `AbiFacts`
  - `b51df147` 02-1 leaf ABI inference
  - `52703df9` real AGE leaf probe（`0x4D3DA0`）
  - `ef0d5937` 01 L1 fixed mapping
  - `3d9f95e3` 0x401000 fact correction / disclaimers
  - `3ebd0ca7` 04 S2 VA manager
- 更早的 contract/PE/decoder S0a/02-0/03 S1a/12 V1 提交见 `git log --oneline`。
- 本文件是状态快照；实现或用户裁决变化后应更新，不把本表当设计真源。
