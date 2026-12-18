# age-engine 实现状态

> 快照日期：2026-12-18（Asia/Shanghai）
> 实现基线：`970bcd81`（`feat: pass arena base as first guest host parameter`）
> 范围：`apps/age-engine`。设计真源仍是 `docs/05-redesign/2026-12-17-lift-module-design/`；本文件只记录当前实现情况，不替代设计，也不把 probe 能力当产品能力。  
> 状态标记：**已落地** = 有实现与本阶段验证；**部分** = 只有设计中的部分切片；**未开始** = 尚无代码；**暂停/取消** = 明确未继续或已撤回。

## 1. 模块总览（01–12）

| 模块 | 设计 | 状态 | 已落地 | 主要缺口 / 限制 |
|---|---|---|---|---|
| 01 装载 / 模块 / 启动 | [01-loader-modules-startup.md](../../docs/05-redesign/2026-12-17-lift-module-design/01-loader-modules-startup.md) | **部分** | L0a：PE32 读取、SHA-256、导入/导出元数据；L0b：Entry/Export 根；L1：固定基址映射（PE 头、节、BSS、页保护） | 无 ModuleManifest/L2 IAT/L3 AGERC/动态模块/L4 启动包装；无 module 表、PEB、模块号最终分配、导入绑定、根注册；L1 目前只在构建期探针使用，不是产品 loader；pin 未做（开发期按用户裁决延后） |
| 02 函数发现 / ABI / 函数表 | [02-function-abi.md](../../docs/05-redesign/2026-12-17-lift-module-design/02-function-abi.md) | **部分** | 02-0：canonical `GuestAbi`/`FunctionEntry`/最小 `FunctionTable`；02-1：从 03 的 V1 `AbiFacts` 推断 0 参数 I32/EAX leaf ABI；probe-only V2 simple-frame（固定 2 个 I32 栈参）、V2 memory（按实际栈参读推断 1 或 2 个 I32 栈参）的 cdecl ABI 与 V3 CFG（由 V3 facts 推断 3 个 I32 栈参、两条 normal return、`normal_ret_count=2`；saved/restored ESI/EDI 不作 clobber） | 无函数发现、直接调用/地址取根发现、`register_module_functions` 产品路径；无通用栈参/寄存器参/`this` 推断、I64/void/FP/EH 返回、varargs/sret/fastcall/T0–T5、合成 `guest_fn32`、invoker、运行期表；无 `Confidence`/来源字段；不是产品 ABI 分析 |
| 03 指令解码 / IR / 代码生成 | [03-instruction-codegen.md](../../docs/05-redesign/2026-12-17-lift-module-design/03-instruction-codegen.md) | **部分** | S0a：Zydis LEGACY_32 解码、归一化 IR、V1 分类/flags 事实；S1a：V1 直线叶低层 C++ codegen；S1b：V1 直线叶 `AbiFacts`；probe-only V2 simple-frame：标准 EBP 帧事实、2 栈参/`div [ebp+disp]` 分析与 base-first host codegen（`const std::uint8_t* base` 首参 + 2 个 guest 参数；`div` 走 header-only helper）；probe-only V2 memory：标准 EBP 帧 + 1/2 栈参 + 只读 32 位一般 guest 内存读（`mov r32,[base+disp]`、`sub/add/and/or/xor r32,[base+disp]`）与 8 位 `movzx r32, byte ptr [base+disp]` 事实/分类与 base-first host codegen（`const std::uint8_t* base` 首参 + 1/2 个 guest 参数；读发射到 `age::engine::mem::rd32(base, ea)`/`rd8(base, ea)`，无全局 base）；probe-only V3 CFG：标准 EBP 帧 + 3 栈参 + ESI/EDI 保存恢复 + 只读 32/8 位一般 guest 内存读 + `mov/add/sub/and/or/xor/cmp/test/sar` + 直接 in-function `jmp/jcc`（CF/ZF 条件）+ 循环/两 returns 的 facts/ABI/codegen（`rd32(base, ea)`/`rd8(base, ea)`，base 首参 host 签名，标签/goto，flags 按 CFG 活性物化；SAR count!=0 写 CF+ZF，ZF=结果==0，count==0 不改 flags） | 03 codegen 闭表仍不支持 call、内存写、局部/LEA/取址、通用帧（V1 跳过结构 prologue/epilogue；V2 simple-frame 只做 `[ebp+positive]` 栈参读/div；V2 memory 只做 probe-only 只读一般 32 位/8 位 `movzx` 读且 1/2 栈参；V3 CFG 只做上述闭表，写限制 EAX/ECX/EDX/ESI/EDI，无 EBX）；无通用帧分析/05 `FramePlan`、ESP/EBP 值化、内存写/取址、完整 SSA/phi、call/间接/尾跳、FP/SSE/x87/EH/异常、07 故障桥（除零目前 helper 显式 abort）、故障站点；不是完整 S1/S2/S3 |
| 04 地址空间 / arena / 堆 / 句柄 | [04-memory-arena.md](../../docs/05-redesign/2026-12-17-lift-module-design/04-memory-arena.md) | **部分** | S1：4 GiB 对齐/4 GiB Arena、页状态、区域、commit/decommit/protect、宿主页粗化；S2：VA 管理器（64 KiB 保留、4 KiB 提交/退回/保护、query、release），Arena 增补持锁 `snapshotRegion`；S5 最小增量：`src/core/mem_helper.h` 的 probe-only unchecked base-first `rd8(base, ea)`/`rd32(base, ea)`（无全局 base；base 由调用方缓存并传入） | 无 S3 多堆/`Heap*`、S4 `HandleTable`（本轮已取消，未提交）、S5 完整 `mem::` helper（无 checked/Full、写/块/volatile/原子、页状态/保护检查、fault site/07 桥；当前只有 unchecked `rd8`/`rd32`）、S6 `reserveStack`/TEB/PEB 区域、S7 集成；`ValueRange` 仅声明未实现；镜像 `image_code` 未设置；VA query 对收窄 `ArenaConfig` 的用户窗口分类未反映 |
| 05 栈 / 线程 / TLS / PTD | [05-stack-threads-tls.md](../../docs/05-redesign/2026-12-17-lift-module-design/05-stack-threads-tls.md) | **未开始** | 无 | 无 `GuestThreadCtx`/TEB/TLS/FLS、arena 栈、`run_on_guest_stack`、`FramePlan`、`ThreadControl`/线程表、动态栈、PTD 接入 |
| 06 C++ EH + SEH4 | [06-eh-seh.md](../../docs/05-redesign/2026-12-17-lift-module-design/06-eh-seh.md) | **未开始** | 无 | 无 EH/SEH 计划、帧描述符、cleanup、`NormalExitSpecial`、EH/SEH 生成/运行期 |
| 07 硬件异常 / translator 桥 | [07-fault-bridge.md](../../docs/05-redesign/2026-12-17-lift-module-design/07-fault-bridge.md) | **未开始** | 无 | 无 `FaultRecord`/`GuestExceptionView`、fault 分类/桥、译码器状态、终止/退出码合同 |
| 08 RTTI / exception_ptr | [08-rtti-exceptionptr.md](../../docs/05-redesign/2026-12-17-lift-module-design/08-rtti-exceptionptr.md) | **未开始** | 无 | 无 RTTI 校验/type_match、`exception_ptr`、`StartupExceptionPtrRoute` |
| 09 FP / x87 / SSE / fenv | [09-fp.md](../../docs/05-redesign/2026-12-17-lift-module-design/09-fp.md) | **未开始** | 无 | 无 `CpuFeature`/`MathEntry`、x87/SSE/MMX helper、FP 策略/异常映射 |
| 10 Win32 shim | [10-win32-shim.md](../../docs/05-redesign/2026-12-17-lift-module-design/10-win32-shim.md) | **未开始** | 无；SDL3 尚未接入 vcpkg（用户已说明 shim 预期继续使用 SDL） | 无 `ShimCatalog`/API 声明、Win32 实现/错误域、COM/回调、线程/消息、文件/资源等 |
| 11 CRT / STL 运行时与 helper | [11-crt-stl-runtime.md](../../docs/05-redesign/2026-12-17-lift-module-design/11-crt-stl-runtime.md) | **未开始** | 无 | 无 `CrtManifest`/route/override、分配器接入、格式化/PTD、TLS/FLS、启动/退出 |
| 12 构建 / 生成管线 / 验证 | [12-build-validation.md](../../docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md) | **部分** | CMake/Ninja/C++20 + vcpkg Zydis；一个 `out` 构建树；V1 合成 PE 生成管线；真实 AGE V1 叶、V2 simple-frame、V2 memory simple-frame、V2 memory getter 与 V3 CFG compare 生成管线；生成物落 `out/gen/...`；23 条 CTest（其中 6 条资产条件） | 非通用生成器；无 pin/manifest、无 `--verify-generated`、无模块 manifest/runtime table、无 Stage0/Full 产品模式与启动；无 IAT plan/校验；Windows not_run；最近只跑相关具名测试，未跑全量；根/最终身份/模块号仍是 probe 语义 |

## 2. 代码生成能力的当前边界

| 能力 | 当前情况 |
|---|---|
| 03 codegen 能接受的形态 | **V1**：32 位 GPR 直线叶 `mov`、`add/sub/and/or/xor`（含 `xor r,r`/`sub r,r` 清零习语）、`nop`、结构 prologue/epilogue 跳过、`ret`/`ret imm16`；无显式内存/分支/call/完整帧/FP/SSE/MMX/rep/lock/段/EH。**V2 simple-frame probe-only**：标准 EBP 帧 + 32 位 GPR 值形态 + `mov r32,[ebp+positive]`/`div [ebp+positive]` 栈参读（EDX 必须可证为 0）+ 2 个 I32 栈参（host 签名 base 首参 + 2 个 guest `u32` 参数；base 未使用）；无内存写/局部/其他内存基址/分支/call/一般帧。**V2 memory probe-only**：同样的标准 EBP 帧与 1/2 栈参（1 个 `[ebp+8]` 或 2 个 `[ebp+8]/[ebp+0Ch]`）+ 只读 32 位一般 guest 内存读 `mov r32,[base+disp]`/`add/sub/and/or/xor r32,[base+disp]`（base 为非帧 32 位 GPR、无 index）与 8 位 `movzx r32, byte ptr [base+disp]`，分别经 `age::engine::mem::rd32(base, ea)`/`rd8(base, ea)`（`movzx` 显式零扩展；host 签名 base 首参 + 1/2 个 guest `u32` 参数）；无 div/内存写/局部/索引/段/分支/call/一般帧。**V3 CFG probe-only**：标准 EBP 帧 + 3 个 I32 栈参（host 签名 base 首参 + 3 个 guest `u32` 参数）+ ESI/EDI 保存恢复 + 只读 32 位/8 位一般 guest 内存读 + `mov/movzx/add/sub/and/or/xor/cmp/test/sar` + 直接 in-function `jmp/jcc`（仅 B/Ae/E/Ne/Be/A，CF/ZF）+ 循环/两正常返回；标签/goto、局部变量、按 CFG 活性物化 CF/ZF（SAR count!=0 写 CF+ZF，ZF=结果==0；count==0 不改 flags）；无 call/内存写/局部/LEA/取址/FP/SSE/MMX/lock/rep/段/EH/05 `FramePlan`/完整 SSA |
| 03 写限制 | V1/V2 只允许写 EAX/ECX/EDX；V3 允许写 EAX/ECX/EDX 及 ESI/EDI；写 EBX 或 ESP/EBP 值操作仍拒绝。V3 若对 ESI/EDI 做保存/恢复，则必须先保存后写入、按 LIFO 恢复、恢复后不得再使用；**未保存的 ESI/EDI 写不会被自动修复**，会如实进入 `exit_writes`/`GuestAbi.writes` 作为 clobber 报告。代码生成校验 `GuestAbi.writes == facts.exit_writes` |
| 02 ABI 推断范围 | V1：从 V1 `AbiFacts` 推断 0 参数、I32/EAX、`RetImm=0`、`NoStackAccess`/`frame_unknown=false`；V2 simple-frame 固定从 V2 facts 推断 cdecl 2 个 I32 栈参；V2 memory 按实际栈参读推断 1 或 2 个 I32 栈参（0x4E4BD0 2 个、0x4D7090 1 个）；均有 I32/EAX、`Cleanup Caller/0`、`this_unused`、`writes`（0x4CC2D0 含 EAX+EDX，0x4E4BD0 含 EAX+ECX+EDX，0x4D7090 含 EAX+ECX）；V3 CFG 由 facts 推断 3 个 I32 栈参、I32/EAX、Caller/0、`normal_ret_count=2`、`this_unused`，`writes` 取 `exit_writes`（0x401000 为 EAX+ECX+EDX；保存/恢复的 ESI/EDI 不计入；未保存的 ESI/EDI 写会如实列为 clobber）；codegen 校验 `GuestAbi.writes == facts.exit_writes`；均不推断寄存器 `this`/I64/void/FP/EH |
| 已生成的真实 AGE 函数 | **V1 `0x4D3DA0`**：`33 C0 C3`（`xor eax,eax; ret`）→ `lift_fn_1_004d3da0(const std::uint8_t* base)` 返回 `0`（无内存读，probe 传 `nullptr`）；root 是 probe-only 地址取根，module/owner 1 是 probe 临时赋值。**V2 `0x4CC2D0`**：16 字节标准 EBP 帧 + 两栈参 + `div` → `lift_fn_1_004cc2d0(const std::uint8_t* base, u32, u32)` 在 `(0x120,3)` 返回 `0x40`、`(0x100,7)` 返回 `0x16`（无内存读，probe 传 `nullptr` base）；root 是 probe-only 种子（`OtherAddressTaken` 仅占位，不是 address-taken 事实/最终 root 分类），module/owner 1 是 probe 临时赋值。**V2 memory `0x4E4BD0`**：21 字节标准 EBP 帧 + 两栈参 + 一般 32 位 guest 内存读 → `lift_fn_1_004e4bd0(const std::uint8_t* base, u32, u32)` 在两层指针数据上返回 `0x10-0x20=0xFFFFFFF0` 与 `0x89ABCDEF-0=0x89ABCDEF`；root 是 probe-only seed（`OtherAddressTaken` 有 `.text:0x4E4CAF` push 立即数 address-taken 证据，但仍是 seed，不是产品发现/最终 root 分类），module/owner 1 是 probe 临时赋值。**V2 memory getter `0x4D7090`**：14 字节标准 EBP 帧 + 1 栈参 + 32 位读 + `movzx` byte 读 → `lift_fn_1_004d7090(const std::uint8_t* base, u32)` 在 `a0→[a0]→block` 上返回 `block+4` 的字节零扩展值（`0xAB→0xAB`、页尾未对齐 `0x80→0x00000080`）；`.text:0x4D7650` 是直接 call（不是 address-taken），root 的 `OtherAddressTaken` 仅作占位，不是 address-taken 事实/最终 root 分类/产品发现，module/owner 1 是 probe 临时赋值。**V3 CFG compare `0x401000`**：118 字节标准 EBP 帧 + 3 栈参 + ESI/EDI 保存恢复 + 32/8 位 guest 内存读 + CFG 循环 + 两 returns → `lift_fn_1_00401000(const std::uint8_t* base, u32 a0, u32 a1, u32 a2)`；手算断言相等 4/5 字节→0、首字节不同→±1、长度<4、长度 5 第 5 字节不同→±1、长度 0→0、1024 字节大数组相等→0；root 是 probe-only seed（`.text:0x401584` 直接 call 只是 seed 证据；`OtherAddressTaken` 仅占位；不是 address-taken 事实/最终 root 分类/产品发现），module/owner 1 是 probe 临时赋值 |
| 合成 V1 | 仍生成 `mov eax,7; add eax,8; ret` → `15`（module 65535 / EA 0x70001000） |
| 0x4D7090 | 实际为 cdecl 1 参数、两次内存读（32 位指针读 + 8 位 `movzx` byte 读）、无分支的 getter；**已生成 probe-only V2 memory getter**（1 栈参 + `rd8` 闭表）：`lift_fn_1_004d7090(const std::uint8_t* base, u32)`；root 的 `OtherAddressTaken` 仅占位（目标有 `.text:0x4D7650` 直接 call，无 address-taken 证据），模块/owner 1 为 probe 临时赋值 |
| 0x401000 | 当前资产 `.text` 起点上的长度受限**比较函数**，**不是 memcpy，也不是 entry**；真实 entry RVA 为 `0xEDBDE`（EA `0x4EDBDE`）；已由 probe-only V3 CFG compare 探针生成/调用 `lift_fn_1_00401000(const std::uint8_t* base, u32 a0, u32 a1, u32 a2)`（118 字节 body，两处 `retn` 0x40106F/0x401075）；root 的直接 call 证据在 `.text:0x401584`，只是 probe seed，不声称产品函数发现/最终 root 分类；不要误称为 memcpy |
| 0x4D3DA0 之外的真实函数 | 目前有 probe-only V2 `0x4CC2D0`、probe-only V2 memory `0x4E4BD0`、probe-only V2 memory getter `0x4D7090` 与 probe-only V3 CFG compare `0x401000`；不意味着其他真实函数可自动生成（仍受各 probe-only 闭表限制） |

> 结论：01 L1 映射、04 Arena/VA、02 ABI 数据模型等是运行期/分析基建，**不会自动扩大 03 的可生成函数集**。要生成更多真实代码，下一步必须补 02/03 的栈参数/帧/访存/flags/CFG 以及 04 S5（和 05 `FramePlan` 等）；`0x4D7090` 已由 probe root（直接 call 证据）走通，`0x401000` 还不在地址取根结果里，需要 probe root 或 02 函数发现。

## 3. 构建、测试与隔离

| 项 | 当前状态 |
|---|---|
| 构建 | `apps/age-engine/out` 唯一构建树；CMake/Ninja/C++20；vcpkg manifest 提供 Zydis 4.1.1#1 / Zycore 1.5.2 |
| 目标 | `age_engine_contracts` INTERFACE；`age_engine_core` STATIC（04 + runtime entry）；`age_engine_gen` STATIC（01/02/03 构建期，PRIVATE Zydis 与 core，产品不链）；`age-engine` 产品只链 core；V2 simple-frame 有 `age_engine_v2_real_probe_gen`（构建期）与 `age_engine_v2_real_leaf_probe`（宿主，只链 contracts + header-only div helper include path）；V2 memory 有 `age_engine_v2_real_memory_probe_gen`（构建期）与 `age_engine_v2_real_memory_probe`（宿主，链 core 供 Arena + header-only mem helper include path）；V2 memory getter 新增 `age_engine_v2_real_getter_probe_gen`（构建期）与 `age_engine_v2_real_getter_probe`（宿主，链 core 供 Arena + header-only mem helper include path）；V3 CFG compare 有 `age_engine_v3_real_compare_probe_gen`（构建期）与 `age_engine_v3_real_compare_probe`（宿主，链 core 供 Arena + header-only mem helper include path）；`age_engine_v3_cfg_facts_probe` / `age_engine_v3_cfg_codegen_probe`（纯 03/02 探针，链 gen）；`age_engine_v3_cfg_sar_probe_gen`（合成的 V3 SAR-ZF 夹具生成器，链 gen）与 `age_engine_v3_cfg_sar_probe`（宿主，编译/调用合成 SAR-ZF 夹具，链 contracts + src include path）；`age_engine_mem_helper_probe`（纯 04 S5 helper 探针，链 core） |
| 生成物 | 只在 `out/gen/v1`、`out/gen/v1_real`、`out/gen/v2_real`、`out/gen/v2_mem`、`out/gen/v2_getter`、`out/gen/v3_compare`、`out/gen/v3_sar`；不入库；没有 `out-*` |
| CTest | 当前资产在场时 23 条：17 条顶层（pure）+ `age-engine-v1-real-leaf`、`age-engine-v2-real-leaf`、`age-engine-v2-real-memory`、`age-engine-v2-real-getter`、`age-engine-v3-real-compare`、`age-engine-image-map-real` 六条资产条件；缺资产时不注册这六条（17 条，不静默 skip） |
| 最近验证 | base-first host 签名实现：全部生成路径（V1/V2 arithmetic/V2 memory/V3 CFG，含 V3 SAR 夹具）签名首参为 `const std::uint8_t* base`；生成函数体内无 `g_base`/`set_base`；helper `rd8(base, ea)`/`rd32(base, ea)` 无全局 base；V2 memory/getter、V3 compare probes 从 04 Arena 取 base 并缓存为局部后传入（不在调用点每轮 reload 全局）；无内存读的 V1/V2 arithmetic/V3 SAR probes 传 `nullptr`。真实 V3 compare `0x401000` 手算多组（相等 4/5、首字节 ±1、长度 <4、长度 5 第 5 字节 ±1、长度 0、1024 字节大数组相等）；V3 facts/ABI 与 codegen 探针（3 栈参、两 returns、CF/ZF、CFG 循环、ESI/EDI 保存恢复、ABI writes 校验负例）；合成 V3 SAR-ZF 夹具探针（x=5/6、0/1、0x7FFFFFFF/0、0x80000000/same、0xFFFFFFFF/0 分别→0、0、0、1、1；SAR ZF 覆盖 cmp）；真实 V2 memory `0x4E4BD0` / V2 getter `0x4D7090`、helper `rd8`/`rd32`、V1/V2 既有叶、ABI/facts/leaf codegen、合成 V1 等具名用例通过；V2 `div` 零除数由 header-only helper 显式 trap；V2 memory helper 为 unchecked；**未跑全量 CTest**；Windows not_run；Linux not_run |
| 优化编译检查 | 当前 preset `RelWithDebInfo`（`-O2 -g -DNDEBUG`）下，base-first 生成的 `lift_fn_1_00401000(const std::uint8_t* base, u32 a0, u32 a1, u32 a2)`：入口 base 在 x0、a0..a2 在 x1..x3；函数内无 `g_base`/GOT 全局 load，`rd32`/`rd8` 全部内联为 ldr/ldrb（无 helper call）、无 host 栈帧/无无谓 spill、flags 只在消费点物化（`cmp/sub` 直接比较，`sar`/`or` 不计算 flags）、两个源码 return 落为两个 `ret`、循环/条件分支保留，guest ESI/EDI push/pop 被优化掉且无 guest 栈。V2 memory/getter 同样无全局 base load、base 留在 x0；V1 常量函数仍折叠为 `mov w0,#imm; ret`。性能验证条件：调用方缓存 base、当前目标全是 leaf、arm64 -O2；只有 V2 memory 类有稳定显著收益，V2 getter 与 V3 compare 在噪声内（无已确立的时间收益）。详见 `.tmp/age-engine/impl-base-first-signatures-report.md`；历史 `m03-v3-compare-report.md` 中“`g_base` 在循环 preheader/tail 各加载一次”的观测属旧 global-base 实现，已被本批 base-first 取代 |
| 链接隔离 | 产品只链 core；V1/V2 arithmetic host probes 只链 contracts + 生成源（V2 另加 src include path 供 header-only div helper），不链 gen/Zydis/core；V2 memory/getter 与 V3 compare host probe 链 core（Arena）+ src include path 供 header-only mem helper，不链 gen/Zydis；V1/V2/V2 memory/V2 getter/V3 compare generator 链 gen（含 Zydis 与经 gen 的 core）；映射探针链 gen+core；这些不是产品链接 |
| 测试资产 | 真实 AGE 资产 SHA-256：`1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`；真实映射固定 `0x400000`、`SizeOfImage 0x1C4000`、8 节、452 页、310 个导入槽保持原值 |
| 真实映射观测 | `0x401000` 处只读打印 `55 8B EC 8B 4D 0C 8B 55 08 56 8B 75 10 57 83 FE`；仅作映射字节核对，不生成函数 |

## 4. 当前未决 / 暂停 / 取消

| 项 | 状态 |
|---|---|
| pin / SHA / manifest / 资产校验 | 按用户裁决 **开发期暂停**；未提交 pin 改动；最终分发时再处理。当前真实探针能读到资产 SHA 并写入生成注释，但没有 pin 强制/最终 manifest |
| 04 S4 `HandleTable` | 本轮已启动后按“基建不等于代码生成”的优先级 **取消**；未提交，工作树已撤回 |
| 04 S3 堆 / S5 访存 / S6 栈/TEB | 未开始（S5 仅有 probe-only 最小 unchecked base-first `rd8(base, ea)`/`rd32(base, ea)`；无全局 base；完整 checked/写/块/volatile/原子/fault 未开始） |
| 05–11 | 未开始 |
| 02 函数发现 / 直接调用根 / 运行期函数表 | 未开始；真实 V1 只用 probe-only address-taken 候选扫描 |
| B2 产品基座 | 需要用户裁决：Stage0 是否首阶段（U3）、S0-6 正常退出（U4）、ModuleScope/AGERC 默认（U16）、Win64 参考编译器（U2）；当前未进入产品启动路径 |
| 代码生成下一步目标 | V2 simple-frame `0x4CC2D0`、V2 memory `0x4E4BD0`、V2 memory getter `0x4D7090` 与 V3 CFG compare `0x401000` 已走通；下一步仍需用户选择，可能涉及 call/内存写/05 FramePlan/函数发现/完整 SSA |
| 当前状态 | 用户已恢复推进；真实 `0x4CC2D0` 的 V2 simple-frame、真实 `0x4E4BD0` 的 V2 memory、真实 `0x4D7090` 的 V2 memory getter 与真实 `0x401000` 的 V3 CFG compare 生成/调用已走通；下一步代码生成目标待定 |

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
  - `057102f8` V2 real AGE arithmetic leaf codegen（`0x4CC2D0`）
  - `a2d3068b` V2 real AGE memory comparator codegen（`0x4E4BD0`）
  - `f870bbe8` V2 real AGE memory getter codegen（`0x4D7090`）
  - `215cc5a4` V3 CFG real AGE compare codegen（`0x401000`）
  - `2bdb2c9f` docs: update implementation status for V3 compare
  - `970bcd81` base-first host signatures（`const std::uint8_t* base` 首参；helper 无全局 base）
- 更早的 contract/PE/decoder S0a/02-0/03 S1a/12 V1 提交见 `git log --oneline`。
- 本文件是状态快照；实现或用户裁决变化后应更新，不把本表当设计真源。
