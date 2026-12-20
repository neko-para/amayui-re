# 03 — 指令解码 / IR / 低层 C++ 生成

> **性质**：设计文档（只读；不改代码、不构建、不跑测试）。日期：2026-12-17。
> **前提**：`decisions.md`（D1–D13）、`summary.md`、`2026-12-17-lift-technical-plan.md` §1.2–§1.8，以及本目录的核实报告。
> **标签**：`[事实]` = 已由核实报告给出；`[设计]` = 本模块的可执行设计决策；`[接口]` = 需要其它模块提供/确认；`[待核]` = 需要实现或平台实验验证。
> **定位**：把 guest x86-32 指令流变成**低层 C++ 源**，交给宿主编译器。生成物不是源码级反编译，也不是 LLVM IR 主产物；每个 guest 函数是 host ABI 函数，局部/参数/EFLAGS 是函数内值，访存/原子/x87/SSE/MMX/系统指令走受限的 runtime helper。生成期没有覆盖到的形态一律**响亮 abort**；运行期不退回解释器、不 no-op、不回退到旧派发表。
> **复核修订**：2026-12-17 复核后的处理/裁决/待确认见 §9（A5/A7/A12/A17/A19/A26/A30/A31、H4/H5/H8/L4、review-a/b 的 03 条目）。
>
> **2026-12-21 三审修订**：当前目标是真 C++ 语义输出、双架构（win x64 + macOS arm64）；方向为大规模自动翻译 + 少量局部手动，识别而非模拟，C++ 无法直接表达的语义用编译器 intrinsic/项目 soft；无 guest 寄存器/EFLAGS/FENV，调用是 typed C++，vtable/函数指针走动态 typed 分派；ABI 探测、C++ 不可直接表达语义的识别、host stack in arena/LEA 为额外分析；不追求通用反汇编器，不设 90/95 固定门槛；不再以 `emulator-lift` 的 x86 AOT 为 codegen 基线。本文的完整 Pass A/B、SSA/flags/CFG、指令簇、T1–T5/身份感知 facts 等设计不自动属于当前目标；现行范围见 [2026-12-21-lift-technical-plan-revision.md](../2026-12-21-lift-technical-plan-revision.md) 与 [2026-12-21-lift-plan-audit.md](../2026-12-21-lift-plan-audit.md)。实施前须按修订重审本文。

## 0. 摘要（先看）

1. **三层识别**：① 指令级闭世界分类（每根解码指令必须落到「直接 C++ / helper / 状态 / 结构 / abort」之一）；② 函数级形态识别（prologue/epilogue、EH/SEH 注册、call setup/ABI 间接、probe/alloca、fuzzy-sp、GS cookie、跳转表、funclet/chunk）；③ 簇级 lowering（`fldcw` cast pair、x87 比较、`rep`、原子、call/ret 等）。**冲突或缺口按形态报错，不按单个 EA 开特判**。
2. **无 guest 寄存器文件**：ESP/EBP 只存在于**分析期**（栈/帧分析），生成期没有 guest ESP/EBP 变量；guest EBP-relative 访问映射到「SSA 值」或「05 提供的稳定 frame 区」。GS cookie 用稳定 frame handle 保留自洽检验（主方案），丢弃是显式偏差选项。
3. **flags 是值级 SSA + 活性分析**：只物化被消费的位；跨函数 flags 不进入业务 ABI；未定义位若被 live 消费一律生成期错误；`__CIsqrt` 链等 CRT helper 内部约定由 02/09/11 的 helper 合同或整体替换处理。
4. **生成形状**：函数体 = 标签基本块 + `goto`/`switch`；标量局部/SSA 值声明在函数顶端；host 编译器做寄存器和栈分配；guest 内存**只**经 03 的 helper 调用；guest 调用按 03 的生成期 `CallPlan`（消费 02 的 ABI 事实）lowering，不用 guest 栈当参数区。
5. **Stage 0**：识别/剥离 EH 注册、展开 `__EH_prolog3*`/`__SEH_prolog4` 与 `__EH_epilog3`/`__SEH_epilog4` 为正常帧 setup/teardown；**保留** EBP 负偏移范围、SEH4 的 filter=0 cleanup 代码与正常路径直接调用；所有 guest throw/硬件 fault → terminate 桩；`__CxxThrowException` 函数体替换为桩。完整 EH/异常语义由 06 驱动，03 只提供生成钩子。
6. **两端同一份生成源**：生成物不写平台 intrinsics/`long double`/host 指针；SSE/MMX/x87/原子/系统指令都通过平台无关 helper API；平台实现、FMA/舍入编译参数归 09/12。
7. **不继承**旧 AOT 的 `%st`/canonical、入口派发表、trampoline、component/root/promote、`lift_one` 单指令回退、native override、旧 `Conv`/`ShimCall` 读 guest 栈模型、旧 guest SEH 状态机。旧代码只按新方案重新论证后作为语义素材/实现参考（§7）。

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

- x86-32 解码与**归一化指令 IR**（backend 无关；解码器/别名表可复用旧实现，但产物只服务构建期生成）。
- 指令族分类、形态/结构识别、指令簇识别；构建期覆盖门与诊断。
- 函数内值/局部、CFG、控制流、EFLAGS SSA/按需计算、标志活性。
- 访存 helper 的**发射**（不是 04 的内存语义）、原子/字符串/位/系统指令的 helper 边界。
- 函数 prologue/epilogue 的结构化、栈帧（与 05 的 frame plan）、动态 alloca、fuzzy-sp、GS cookie 的生成形状。
- 低层 C++ 的生成形状：函数、基本块、局部/值、类型、标签、`goto`/`switch`、helper 调用、`call`/`return`/间接目标的 lowering 接口。
- 生成期诊断与 trap 边界；Stage 0 的 EH/SEH 结构处理；完整 EH 的生成钩子（语义归 06）。
- 与 02/04/05/06/07/08/09/10/11/12 的接口，以及跨模块待确认清单。

### 1.2 非目标（只定义接口/复用点）

- 函数发现、ABI 签名判定、函数表/间接目标解析、`guest_fn32`（**02**）。
- 4G base+handle、访存/fault/堆/句柄/COM 对象、原子实现（**04**）。
- 栈在 arena 的平台实验、线程/TEB/TLS、动态栈分配/探测/guard（**05**）。
- C++ EH / SEH4 完整语义、try 区域恢复、catch 类型匹配、state 范围、对象 copy/dtor（**06**）。
- 硬件 fault 捕获/translator/ER/CONTEXT（**07**）。
- RTTI / exception_ptr 的 guest 语义（**08**）。
- FP/fenv 策略（M1 vs M2）、x87→double 的数值偏差、47 cast idiom 与 `__ftol2*`/`__CI*` 的替换策略、SSE/MMX 数值（**09**）。
- Win32 shim 体、COM、回调（**10**）；CRT/STL 替换清单与函数体（**11**）。
- 构建管线、分片、编译参数/工具链、LTO、平台目标（**12**）。

### 1.3 前提与已核事实

- **覆盖口径**：按 `instruction-census.md`（stop 口径，展开+collapsed）非 A 并集 **22,812 / 359,134 = 6.35%**、145 个完整助记符形式；`eh-patterns.md` 用 359,801 的另一口径，**不可互引**。D 类只有真实 `int 3` **1 条**（`0x4EF312`），collapsed 的 14 条 `int3` 是尾部 padding。
- **x87/SSE/MMX**：x87 展开 18,675/482 + collapsed 976/109；SSE/SSE2 1,056/34（MXCSR 22）；MMX 950/28；`fldcw` 全量 110/30、`fnstcw` 80；3 个非成对 `fistp`（nearest）与 `__ftol2` 的初次取整见 `fp-rounding.md`/`fp-persistent.md`。
- **栈/结构**：`__alloca_probe*` 直接调用 **49 点 / 31 函数**（38 动态 `_16` + 11 固定）；fuzzy-sp-like **5 个**（2 业务 + 3 CRT）；`fs:0` 2,332/722；GS cookie 相关 `call sub_4E73EB` 全量 1,273（展开 1,144）；`and esp` 14、`mov esp,<非 ebp>` 21；`setjmp/longjmp` 未发现（含下界）。
- **EH/SEH**：817 个 EH 函数（707 标准 + 110 `__EH_prolog3*`）、544 FuncInfo、374 个 `__CxxThrowException`（288 visible + 86 hidden）、SEH4 **39 帧**（38 `__SEH_prolog4` + 1 inline `0x505240`；36 `__SEH_epilog4`；47 scope record = 14 filtered + 33 cleanup；共享 handler `0x4F1290`）。
- **平台/口径**：win x64 与 macOS arm64 同等重要；shim 不透传宿主系统；真线程；host 栈在 arena 是主方向（05 待实验）；x87→double；47 对是编译器 cast 样板；`IsProcessorFeaturePresent(10)` 两端取值由 01/09 决定；验收不设独立 oracle（D6）。

### 1.4 输入 / 输出

**输入**：

| 输入 | 提供方 | 用途 | 备注 |
|---|---|---|---|
| PE 节/原始字节、入口/函数边界、符号名 hints | 01/02、PE | 构建期解码与目标识别 | `.lst`/`.c` 只作线索；**不**从 `.c` 取语义/签名 |
| 函数表、`GuestAbi`/`AbiId`/`GuestParam`/`ReturnDesc`/`CallSiteAbi`/`HostTypeSpec`、`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`、T0–T5 分类、`T4Approval`（默认空）、通用 Codegen facts、`host-varargs` 标记、多签名单、间接目标解析 | 02 | 函数签名/参数位置/返回类/调用、flags helper 注释、ABI/tag 与 T4 审批 | 03 不重推 ABI；02 的 canonical 术语是 `GuestAbi`/`AbiId`（不是 `FunctionAbi`/`AbiVariantId`），03 的 `CallPlan` 是生成期内部计划（§3.8）；T4 仅批准站点（A33） |
| 内存/原子/bulk helper、fault 分类与检查策略（Mode） | 04 | 生成代码的访存/x86 原子/`mem::*` | 03 只发调用；Full 默认显式检查、Stage0 可 trap/terminate（A19） |
| `FramePlan`（frame 存储、稳定 handle、动态栈、对齐、参数物化） | 05 | 帧/prologue/epilogue/alloca；也是 03 `AbiFacts.stack_base_model` 的输入 | 主方案 host 栈在 arena；fallback 形态由 05 给 |
| `EhEmitPlan`（Stage 0 保/弃区块、SEH4 cleanup、完整 EH landing pad/funclet，含 prologue/epilogue 规格） | 06 | 结构处理与生成属性 | 03 生成帧 shape；06 负责语义/保弃/route（A17、H4/L4） |
| 故障记录/终止 API（`FaultRecord`/`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`、`fault_bridge_raise`/`terminate_guest_fault`） | 07 | trap、故障点、15 字段快照 | 03 生成 site/state thunk；07 消费；05 提供栈界/派生 SP（A5） |
| FP/x87/SSE/MMX helper 合同、`MathEntry`/`FpPlan` | 09 | 生成代码的浮点/向量语义 | 含 M1/M2 选择；helper 名以 09 为准（`fp_*`/`x87_*`/`packed_*`） |
| RTTI/CRT/STL 函数接口与替换清单、`CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride`、`host-varargs` 标记 | 08/11 | 被替换函数仍是 host 函数；03 按 route 发 body/host call/终止桩；host-varargs 仅 10/11 host-owned 入口（如 `wsprintfA`）；`_sprintf_s`/`_printf` 已定 T（A35/D14）→ guest `arg_area` | 11 的 route 真源；03 不重复 route；语义归 08/11（A31） |
| shim/COM/回调签名、`wsprintfA` 等 host-owned 入口的 host C++ 变参声明 | 10 | 调用点目标解析；68 点/arity 0–7（均 static direct/IAT） | 03 只按 02/10 的调用描述发 host call；host-varargs 不走 guest `arg_area`（A7） |
| 构建 Mode（`stage0`/`full`）、检查策略、编译/分片/诊断出口码 | 12 | 产物与构建 | Stage0 生成 TU 关闭 host C++ EH（B8）；S0-6B 为显式子配置；Full 不得 `-fno-exceptions` |

**输出**：每个 guest 函数一份低层 C++ 定义（或整模块分片）、生成头、结构化清单/诊断（EA、函数、失败码/原因）、helper 调用点表、生成期自检读数；以及给 02 的 **`AbiFacts`**（§4.1）和给 07 的 **`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC→guest EA 表**（§4.1；Stage0 可按 Mode 省略 state thunk，但类型/接口保留）。清单/分片的具体文件落点由 12 决定。**本模块不产出运行时解码器**。

**阶段顺序（提议；`FramePlan`/`AbiFacts` 与 02 的 ABI 推断有交互，构建期需收敛）**：

1. 03 Pass A：解码 + 指令分类 + 函数级结构识别/分簇 + 栈/帧分析 → 共享的 `GModule`（全部指令、CFG、结构注解、chunk/region）。
2. 05 消费 Pass A → `FramePlan`；03 结合帧分析 + `FramePlan` → **`AbiFacts`**（含 `stack_base_model`、`frame_unknown`）→ 02；02 消费 → `GuestAbi`/`AbiId`/`CallSiteAbi`/函数表；06 消费 Pass A + EH 元数据 → `EhEmitPlan`；11 独立产出 `CrtManifest`/`CrtEntry`。
3. 03 Pass B：消费 02 的 ABI 事实 + 05 `FramePlan` + 06 `EhEmitPlan` + 11 `CrtManifest` + 04 Mode/09 helper 合同 → flags 活性/SSA/帧映射/调用 lowering → 低层 C++。
4. 12 编译/链接/验证（含 host PC 表从生成/链接产物补齐，§4.1）。

这样 02/05/06 不需要各自再解码；Pass A 不要求 ABI 结论。若 02 的最终 ABI 改变参数物化，05/03 需重算 `FramePlan`/`AbiFacts` 到不动点；在收敛前 `frame_unknown` 必须显式传出（不猜）。共享 IR 的**所有权和只读约定**仍需确认（§4.4）。

## 2. 识别策略

### 2.1 三层识别与「不按 EA 特判」

**规则键**必须是下列之一：opcode/前缀/操作数种类与宽度、CFG 形状、栈效应序列、call/jmp 的目标**类别**（PE import/export/符号名/已识别 helper 形态/数据表项）、函数入口/元数据关系。**EA 只用于诊断、数据寻址和符号解析结果**；符号名解析成地址后仍要用形态校验。

允许的「表」只有：① PE 导入/导出/重定位/数据表索引；② `.lst`/`.c` 符号名作为**假设**，命中地址后必须由形态/调用图验证；③ 02/06/09/11 提供的函数/ABI/FP 描述表。⛔ 禁止「这个 EA 慢/特殊，所以加一条 C++ 重实现」或「这个 EA 走捷径」。若某个符号的体不符合预期形态 ⇒ 生成期 abort（而不是当普通指令/普通调用继续）。

### 2.2 指令级分类（闭世界）

每根解码指令必须分类：

```
enum class InsnRole : uint8_t {
  Direct,       // 直接 C++ 表达式/控制流；允许 inline flags
  Helper,       // 运行时 helper 调用（内存/原子/x87/SSE/MMX/字符串/系统/位操作等）
  State,        // 需状态语义的指令（由 09/05/11 的模型/替换处理；默认不保留 per-thread 状态）
  Structural,   // 帧/ABI/EH/prologue/epilogue/call setup 等，不按字面发指令
  Abort         // 不支持/陷阱（未解码、未知形态、明确不可用）
};
```

| 族 | 语料事实（引报告） | 分类 / 生成策略 | 边界 |
|---|---|---|---|
| 整数算术/逻辑/比较/位/移位/乘除 | A 的大头；`div/idiv` 386 | Direct；C++ 用 `uint32_t` 等无符号类型，flags 按 SDM 公式；`div/idiv` 走 helper（除零/商溢出→07 trap） | 有符号溢出用无符号/显式符号处理；不产生 host C++ UB |
| `mov/movzx/movsx/lea/cmovcc/setcc` | 直接 | Direct；`lea` 是 32 位地址算术（32 位回绕），不转 host 指针 | `lea` 的结果若是地址，由访存 helper 消费 |
| 移位/旋转（含 `rcr`/变量计数） | `rcr` 10 collapsed | Direct 或小 helper；计数掩码/`count==0` 时不改 flags 按 x86 | 变量计数需分支/helper；`CF` 必须读出 |
| `mul/imul` | 直接 | Direct（64 位结果）；CF/OF 定义，其余位 tainted | tainted 位被 live 消费 ⇒ 生成期错误 |
| `shld/shrd`、`bt/bts/btr/btc`、`bswap/bsf/bsr` | 前两者/bt 有出现；后两类 0 | 小 helper 或 inline；位下标按 x86 取模 | 未出现也要有分类表（闭世界） |
| `x87` 全套（算术/比较/load/store/状态） | 18,675/482 + collapsed 976/109；`fnstsw` 362+62 | Direct 值/比较值 + 09 的 x87 helper；默认值级 double（函数内跟踪 x87 栈深度），不保留 per-thread 状态；状态指令（`fldcw`/`fnstcw`/`fnsave`/`frstor`/`fnclex`/`fxam` 等）按 09 的 M1/M2 处理 | `fldcw` cast pair 必须整簇识别（09）；不能把非成对 `fldcw` 当 no-op |
| `SSE/SSE2`（标量 double/float、打包整数、MXCSR、`cvttsd2si`） | 1,056/34；MXCSR 22 | 标量 double 可内联 `double` 表达式；打包整数/位运算/转换走平台无关 SSE helper；`stmxcsr/ldmxcsr` 走 09 helper | 不依赖宿主 MXCSR/FPCR；`REAL4` 必须按 `float` 存 |
| `MMX`/`emms` | 950/28 业务 | 64 位打包 helper；`emms` 若 helper 不占 MMX 寄存器则 no-op，否则 helper | 两端 helper 可用性待 09/12 |
| `rep`/字符串（movs/stos/lods/scas/cmps） | `rep movsd` 267+14、`rep stosd` 31+4、`repne scasb` 2；`cld` 5、`std` 1 | helper 调用，显式传 DF/计数/元素宽度；`DF` 是**函数内 flags 值**，不跨函数 | 方向/重叠/4G 边界归 helper/04；`DF` 违反 ABI 见 §3.5 |
| 原子（`lock *`、隐式 lock 的 `xchg [mem]`、`lock xadd/cmpxchg/or/and`） | lock 折叠 190 + 展开 20；`xchg` 6+62 | 04 的原子 helper 返回 old value；flags 由 03 按 SDM 从 old/结果计算；真线程下必须是真原子 | 单线程简化不是默认前提；`xchg` 隐式 lock 必须识别 |
| `cpuid/rdtsc/pause` | `cpuid` 1、`rdtsc` 1 collapsed、`pause` 3+4 | helper；`cpuid/rdtsc` 的 guest 可见值由 01/12 决定；`pause` 走 yield helper | 不用宿主 API 冒充 guest 语义（D2） |
| `xlatb`、`sahf`、`pushfd`/`popfd` | `xlatb` 3、`sahf` 1+12、`pushfd` 2 | `xlatb` 表查 helper；`sahf`/`pushfd` 走 flags 值化/物化 helper；未出现的助记符仍需在表中有明确分类（Abort/未实现），不默认支持 | `pushfd` 的保留位/IF/IOPL 用确定性常量，不模拟 OS 状态 |
| `int 3`、`int n` | 真实 `int 3` 1（`0x4EF312`）；padding 14 | 可达的 `int 3` → 07 trap；padding 不进入指令流 | 只按 CFG 可达性区分，不按 EA 区分 |
| `fs:0` / 其它 `fs:` | `fs:0` 2,332/722 | `fs:0` 属 EH 结构（§2.4）；其它 `fs:` 是 TLS/其他，交 05/11；未识别则 abort | 不能把任意 `fs:` 当 EH |
| `__alloca_probe*` | 49/31（38 动态+11 固定） | 固定型在 prologue → host 帧/探测；动态型 → 05 动态栈 helper；紧随的 `mov reg,esp` → 返回 handle | 不合成一个函数一个 alloca；循环内累积 |
| `and esp`/`mov esp`/`xchg esp`/其余 ESP 写（含 `push/pop esp`） | `and esp` 14、`mov esp,<非ebp>` 21、`xchg esp,eax` 1 | 结构（fuzzy-sp/EH helper/对齐/动态栈）；其余未识别 → abort | 生成期不得留下 guest ESP 状态 |
| 位扫描/`cmov`/`setcc` 等条件 | 条件码表 | Direct；条件值从 flags 值读 | flags 未定义被读 ⇒ 生成期错误 |
| 未解码字节/未知 opcode | collapsed `_memcpy`/`_memcpy_0` 仍 1,134 字节不可线性解码 | 可达则 abort；不可达则不生成；由 11 替换或有 CFG 解码 | 不能按「停下来的字节」静默跳过 |

**闭世界覆盖率门**：解码器产出的每个 `Op` 必须在分类表有唯一角色；`Decode` 失败 / `Op::Other` / 角色缺失 = 生成期错误。分类表以 opcode+前缀+操作数形态为键，新增助记符只按表扩，不按 EA。

### 2.3 必须机械识别的形态（缺一不可）

| # | 形态 | 检测（形态类） | 必须的动作 | 失败时 |
|---|---|---|---|---|
| 1 | x87 全套 | `opIsX87` 家族 + 操作数宽度/寄存器/内存形态 | 按 09 的值/状态模型发表达式/helper；x87 栈效应建栈/平衡表 | 未覆盖形态/栈深度不明 ⇒ `x87_unsupported` |
| 2 | SSE/SSE2/MMX/MXCSR | XMM/MM 操作数、SSE opcode、`stmxcsr/ldmxcsr` | 09/平台无关 helper；内存宽度/对齐按指令 | 未知子语义 ⇒ `simd_unsupported` |
| 3 | 字符串/`rep` | rep 前缀 + movs/stos/lods/scas/cmps | helper；DF 值化；计数/元素宽度；不逐字面展开 | 元素宽度/前缀组合不明 ⇒ abort |
| 4 | 原子/`lock`/`xchg [mem]` | `lock` 前缀、xchg 内存、xadd/cmpxchg | 04 原子 helper；单线程/真线程语义由 04/12 合同给 | 未知原子形态 ⇒ abort |
| 5 | 位扫描/位测试/`shld/shrd` | opcode 家族 | Direct/小 helper；下标取模 | 未实现 ⇒ abort |
| 6 | 系统指令 | `cpuid/rdtsc/pause` | helper；值/特性由 01/12 决定 | 其它系统指令（`sysenter/hlt/...`）⇒ abort |
| 7 | `int 3`/`int` | 可达指令流中的真实 `int` | 07 trap/terminate；padding 不发射 | 可达但无 trap 接口 ⇒ 生成期错误（不得 no-op） |
| 8 | `fs:0` | 段前缀 + offset 0，且在 EH 注册/节点模式中 | 结构；Stage 0 丢弃注册；完整集 06 | 不匹配/残留 `fs:0` ⇒ abort |
| 9 | 栈探测 | call 目标类别 = probe 家族；固定是前驱 `mov eax,imm`；动态是计算值 | 固定→host 帧/探测；动态→05；每个函数先扫描**所有**站点 | 目标疑似 probe 但形态不符 ⇒ abort |
| 10 | `and esp`/`mov esp`/`xchg esp`/`push esp`/`pop esp` | 对 ESP 的写/读 | 结构识别：fuzzy-sp/对齐/EH/动态栈；已知模式重写 | 任意未识别 ⇒ `esp_unsupported`（不能继续当普通指令） |
| 11 | fuzzy-sp | `push ebx; mov ebx,esp; ...; and esp,-16; ...; mov ebp,[ebx+4]; ...`（含 collapsed 同型） | 重写帧/参数：去掉 retaddr 副本与对齐序言；`[ebx+4]`/`[ebx+8]` 映射为参数/物化参数；保留被取址参数 | 同型但字段不同 ⇒ abort |
| 12 | 动态 alloca | 动态 `__alloca_probe_16` + 后续 `mov reg,esp`/使用 | 05 动态栈；循环累积；`mov reg,esp` 用 handle | 动态 ESP 无法静态跟踪 ⇒ abort/交 05 |
| 13 | GS cookie | 序言读全局 cookie→xor 稳定帧锚→存帧槽；尾声读→xor→调检查函数（形态/符号校验） | 主方案保留（共用 frame handle）；`__security_check_cookie` 是普通 guest 函数调用；检查失败→07/06 terminate | 形态不识别 ⇒ 明确按偏差丢弃或 abort；不得一半保留一半删 |
| 14 | flags-liveness | 每条指令的定义/使用位；跨块/跨调用；SDM undefined 位 | 只算 live 位；未定义位 live ⇒ 生成期错误；跨函数未注释 ⇒ 错误 | 不得用「读不到就 0」静默补 |
| 15 | FP cast idiom | 47 对 `fnstcw; or 0C00h; fldcw; fistp; fldcw`（窗口内只有该 `fistp`）及 3 个 nearest/`__ftol2` 形态 | 整簇交 09 的截断/nearest helper；不能把 `fldcw`/`fistp` 分散当普通指令 | 结构不匹配就不折叠，交 09/11 判定为状态/替换或 abort |
| 16 | EH/SEH 结构 | 标准 EH 注册、`__EH_prolog3*`/`__EH_epilog3`、`__SEH_prolog4`/`__SEH_epilog4`、inline `fs:0`、state 写、handler/funclet/chunk | 按 06 的 `EhEmitPlan` 剥离/展开/保留；Stage 0 见 §3.11 | prologue/helper 目标疑似但形态不认识 ⇒ abort（不猜） |
| 17 | call/ret/间接 ABI | 直接 call、`call reg/mem`、tail `jmp`、IAT/indirect thunk | 03 的生成期 `CallPlan`（消费 02 的变体/函数表）；03 只 lowering；未知变体⇒错误/trap | 运行期 miss ⇒ trap、不得盲 cast |
| 18 | 不可解码/尾部 padding | 解码失败；非入口字节；chunk 尾 `0xCC` | 不可达→不发射；可达→生成期错误/07 trap | 不能以「数据」静默吞 |

> 这张表的**判定全部是形态/目标类别**。例如 GS cookie 检查函数不以 `sub_4E73EB` 地址作条件，而以「是否匹配 `cmp ecx,<cookie global>; jnz report_gsfailure; ret` 形态」+符号 hint 校验；`__alloca_probe` 不以地址 0x4E7480/0x4EEB20 硬编码，而以「调用目标属 probe 家族形态」识别。

### 2.4 正常指令 vs 结构 / 异常 / ABI 间接形态

**判据顺序**（先结构、后 SSA；避免把「看似普通」的栈写当普通指令）：

1. **函数级结构**：识别 prologue/epilogue 模板、EH/SEH 注册、`__EH_prolog3*`/`__SEH_prolog4`、probe、fuzzy-sp、GS cookie、尾跳/跳转表、函数入口/边界。
2. **函数级 PUSH/CALL 簇**：识别「参数物化 + call + 清理」和「ret」，交 03 的生成期 `CallPlan`；不能按字面 `push/pop` 执行 guest 栈。
3. **区域标注**：正常区、handler 区、cleanup 区、filter 区、padding/非代码区；由 06 的 `EhEmitPlan` 和调用图/可达性共同确定。
4. **指令级**：剩余指令按 §2.2 分类；Direct/Helper 进入 SSA/flags；State 交 09/11；Abort 报错。

| 形态 | 识别依据 | 处理 | 生成物 |
|---|---|---|---|
| 标准帧序言/尾声 | `push ebp; mov ebp,esp; sub esp,imm`、`mov esp,ebp; pop ebp; ret`、`leave` | 结构；host 编译器生成 host 帧 | 无 guest ESP/EBP；帧槽按 05 |
| EH 注册段（707） | `push -1; push handler; mov fs:0; ...; lea eax,[ebp-0xC]; mov fs:0,eax` | 06 提供 EH plan；Stage 0 丢掉注册、保留正常帧 | 无 `fs:0` 写；state 槽按 06（Stage 0 默认保留为帧内存） |
| `__EH_prolog3*` / `__EH_epilog3` | call 目标类别 + 形态校验；110/107 展开 | 展开为正常帧 setup/teardown；guest callee-saved 值由 SSA/host ABI 保持，不生成 guest push/pop；完整负偏移范围；不调用 helper 本体 | 正常帧；无 EH 注册；帧偏移覆盖 helper 总栈效应 |
| `__SEH_prolog4` / `__SEH_epilog4` | push `frame_size`/`scope_table` + call 目标类别；38/36；1 inline 帧 | 展开；frame_size 不等于完整帧大小（如 `_setlocale` 0x14 但用 `[ebp-0x24]`，`_printf` 0xc 但用 `[ebp-0x1c]`）；guest callee-saved 值由 SSA/host ABI 保持，不生成 guest push/pop；丢弃 fs0/scope/cookie/EH state（Stage 0） | 正常帧；完整 EBP 负偏移范围；cleanup 代码见 §3.11 |
| EH state 写 | `[ebp-4]`/帧槽写（816/817 有；无直接读） | Stage 0 默认保留为普通帧存储；完整集由 06 使用/决定 | 内存写按帧映射；不硬编码 offset |
| GS cookie | 序言/尾声形态 + 检查函数形态 | 主方案保留自洽；`cookie^frame_handle`，用稳定帧锚；不把检查失败交给 host unwinder | 普通 guest 调用 + frame handle；失败→07/06 terminate |
| fuzzy-sp | `and esp,-16` 模板；`[ebx+4]`/`[ebx+8]`；2 业务+3 CRT | 重写为正常帧；参数/取址参数物化；保留 16 字节对齐需求 | host 函数；无 retaddr 副本/ESP 改写 |
| 固定栈探测 | prologue 内 `mov eax,imm; call probe` | 丢弃 guest 探测；host 帧由 05/12 处理；帧大小至少保留声明的 guest 分配量 | 无 probe 调用（除非 05 要求显式探测） |
| 动态栈探测/alloca | 非恒定 EAX + `call __alloca_probe_16` | 05 动态栈 helper；循环内累积；`mov reg,esp` 取 handle | 05 helper；函数返回时整体恢复 |
| 普通 `push/pop`/`[esp+...]` | 不在上述结构内，且是 call setup/局部写 | 栈分析期跟踪 guest ESP 相对帧；call setup 进 03 的生成期 `CallPlan`；局部按帧/SSA | 生成物中**没有** guest push/pop 栈指针状态 |
| 直接 `call/jmp rel32`/条件跳转 | 目标为已发现函数入口/本函数块 | 02 的 ABI 变体；函数内静态目标 → `goto`；尾跳 → host call+return（或 12 允许的 tail call） | 标签/调用 |
| 间接 `call reg/mem`、`jmp reg/mem` | 目标运行时才知道 | 02 的函数表/变体/tag；本函数内可恢复的跳转表 → `switch(EA)`；否则经 02 的 dispatch/adapter | 查表/`switch`；miss→trap |
| 跳转表 `jmp [table+reg*4]` | 数据表 + 边界/目标可恢复 | 目标集合必须在同一函数内已知；否则走 02 的 dispatch 或 abort | `switch(target_ea)`；未命中 trap |
| handler/filter/funclet/chunk | 06 元数据给出的 handler/funclet/chunk 入口 | 不是 guest 函数入口；Stage 0 按 §3.11 保/弃；完整集由 06 映射 | 同帧标签/冷函数；共享 chunk 按父函数实例化 |
| 不可达/尾部 padding | CFG 不可达；chunk 尾 `0xCC` | 不发射、不计 trap | 无 |
| 其它 `fs:`/`gs:` | 非 `fs:0` 的段访问 | TLS/其他（05/11）；未识别 abort | 05/11 helper，不生成裸宿主段访问 |

**「异常/ABI 间接」不是普通指令**：`__CxxThrowException`、`RaiseException`、`RtlUnwind`、`__EH_prolog3*`、`__EH_epilog3`、`__SEH_prolog4`/`__SEH_epilog4`、`__CxxFrameHandler3`、`0x4F1290` 等由目标类别/形态识别；不能因为「它是一条 call」就当普通 guest 函数调用。它们是否有函数体（桩/替换/缺失）由 02/06/11 的 plan/route（含 11 `CrtManifest`/`CrtEntry`）决定。`__except1/2` **不是** SEH4 filter，是 FP 数学错误 helper；**其生成/保弃/route 由 06 per-owner 表 + 09/11 route 决定**（A17：M1 默认不生成数学错误 helper，若直接到达则 trap/terminate；M2/其它按 06/11 保留），03 不自行保留或删除。`__XcptFilter` 按 A17 的 route（11 T(full)+09 FP 码表+06 消费；Stage0 不入正常路径），`___set_fpsr_sse2` 由 11/09 route 决定。

### 2.5 指令簇与 helper 边界

**簇**（在分类后、SSA 前整体识别；同一字节只能归一个簇）：

| 簇 | 形状 | 结果 / helper 边界 | 归属 |
|---|---|---|---|
| `C_FP_CAST` | 47 对 `fnstcw; or eax,0C00h; fldcw; fistp; fldcw`（窗口内只有一个 `fistp`、无其它 x87/SSE/call） | 值级 trunc conversion；删除 CW 指令；09 提供 helper/语义 | 03 检测 + 09 策略 |
| `C_X87_CMP` | `fcom/fcomp/fucom*` + `fnstsw ax` + `test ah,mask` 或 `sahf` | 比较结果值 → AH 条件码位/EFLAGS 位；不建 x87 状态字 | 03 形状 + 09 predicate |
| `C_X87_STATE` | `fnstcw/fldcw/fnsave/frstor/fnclex/fxam` 等非 cast/非替换 | 09 的 M1/M2 helper；不匹配 cast 不能当 no-op | 03 检测 + 09 |
| `C_REP` | `rep`/`repne` + 字符串 | 一个 helper 调用；DF 是值；EFLAGS 按指令定义 | 03 发射 + 04/运行时 |
| `C_ATOMIC` | `lock` + op / `xchg [mem]` | 原子 helper；返回 old；flags 由 03 算 | 03 发射 + 04 |
| `C_CALL` | 参数物化 + `call` + 清理（含 shim/间接） | 03 的生成期 `CallPlan`（输入 02 ABI）；host 调用；flags 按 ABI kill；参数块按 02 | 02 主 + 03 发射 |
| `C_TAIL` | `jmp <函数入口>` / thunk chain | host tail call（可行时）或 call+return；**不能**把 tail call 当本函数内跳转 | 02 + 03 + 12 |
| `C_RET` | `ret`/`ret imm`/`leave` 后的返回 | host return；不模拟 guest 栈清理；02 提供返回类 | 02 主 + 03 |
| `C_EH_REG` | 标准 EH 注册序言/`__EH_prolog3*`/`__SEH_prolog4`/inline `fs:0` | 06 `EhEmitPlan`；Stage 0 见 §3.11 | 06 主 + 03 结构 |
| `C_EH_EPILOG` | `__EH_epilog3`/`__SEH_epilog4`/`mov fs:0` 恢复 | 正常 epilogue / 06 `EhEmitPlan` | 06 + 03 |
| `C_ALLOCA` | `call __alloca_probe*` + 后续 `mov reg,esp`/使用 | 05 动态栈；固定探测→host 帧 | 05 主 + 03 |
| `C_FUZZY_SP` | `and esp,-16` 模板 | 重写参数/帧 | 03 + 05 |
| `C_GS` | cookie 序言/尾声 + 检查调用 | frame handle 自洽；检查失败→terminate | 03 + 05/07 |
| `C_JUMPTABLE` | 间接跳转的可恢复目标集合 | `switch(guest_ea)` | 03 + 02 |
| `C_SYS` | cpuid/rdtsc/pause | helper；值由 01/12 | 03 + 01/12 |
| `C_TRAP` | 可达 `int 3`/`int` | 07 trap | 03 + 07 |

**边界规则**：

- 簇内低层指令**不再**被独立 lowering（例如 `fldcw` 不会变成普通 helper，`push` 不会变成 guest 栈写）。
- 所有 helper 调用是生成 C++ 中的**外部函数调用**（语义上可观察、可重排屏障）；不得把其中的内存/状态语义内联进一个会重排 guest 语义的优化表达式（12 编译选项负责保证）。
- flags 活性在簇的边界上按簇的读写集计算；`C_CALL`/helper 调用默认 kill flags（除非 02/11 的显式注释）；`C_X87_CMP` 产生 flags 值；`C_FP_CAST` 不保留 CW/状态。
- 簇识别遇到部分匹配/重叠（例如 `fldcw` 不在 47 对、动态 ESP 无法追踪、`__SEH_prolog4` 参数缺失）⇒ 生成期错误；**不得**把片段当普通指令继续。
- 同一形态在不同函数中一致处理；**不按 EA**。EA 仅出现在诊断和表项中（表项由符号/数据解析得来并经验证）。

### 2.6 构建期识别 vs 运行期识别

- **构建期（本模块的全部主要识别）**：解码、分类、结构/簇识别、CFG/帧/ABI/FP 合同校验、flags 活性、生成与自检。覆盖范围由 01/02 的模块/函数入口集合决定；数据表/取址函数也必须在集合里（按 02 的函数表），不能只按直接调用图剪枝。
- **运行期**：**不做 x86 解码**，不做形态猜测。只做：
  - 02 的函数表/ABI tag 查表与变体匹配（含间接目标）；
  - 跳转表的 `switch` 目标命中检查；
  - helper/ABI 合同的前置断言（如所需变体不存在）；
  - 07 的 trap/terminate/fault 路径；
  - 05 的动态栈/帧 helper 的运行时边界。
- **动态模块/运行时新代码**：本模块不提供运行时解码器；若 `LoadLibrary`/AGERC 等带来未在构建期生成的 guest 代码，应由 01/12 的增量生成流程处理，或在本次运行中以明确 trap 拒绝。AGERC 按 D13 延后，不作为本轮前提。
- **识别失败**：
  - 构建期：写结构化诊断并退出非零（具体出口码/文件名由 12 定）；诊断字段见 §5.5。
  - 运行期：未知目标/缺失变体/跳转表 miss → trap，带 EA/函数/原因；不静默返回、不猜目标、不调用宿主函数。

### 2.7 误判 / 歧义 / 缺失

- **歧义**（一个形态匹配多个簇/结构）：报错并列出候选，禁止按启发式挑一个。
- **疑似结构但形态不完整**（如 `and esp` 不是已知 fuzzy-sp、call 目标像 probe 但形态不符、`fs:0` 在非 EH 区域）：报错；不能让生成器按普通指令发指令。
- **缺失元数据**：函数入口/ABI 缺失 → 02 的 fallback 或错误；frame plan 缺失 → 05 错误；EH plan 缺失（完整集）→ 06 错误；helper 合同缺失（09/11）→ 错误。03 不私下补默认 ABI/默认帧。
- **不可达代码**：不要求翻译；但**函数入口集合里的每一项**必须有定义/桩/替换，不能因不可达而不生成。
- **代码/数据边界**：按 CFG 可达性与 02/06 的入口/label 元数据确定；不按 `.lst` 行/段线性猜测。chunk 由 06 元数据给出入口；chunk 尾 padding 不发射。

### 2.8 要求的元数据（输入/输出）

- **输入（提供方）**：模块/节/PE 哈希与入口；函数入口/名字/边界/取址；chunk/funclet/handler 入口及父函数（02/06）；`GuestAbi`/`AbiId`/`CallSiteAbi`/`HostTypeSpec`/`ReturnDesc`/`Cleanup`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`、T0–T5/`T4Approval`/`host-varargs` 标记、通用 Codegen facts（02）；FuncInfo/TryBlockMap/HandlerType/UnwindMap 的解析结果、Stage 0 保/弃 plan、状态槽/handler cleanup 依赖、`EhEmitPlan`/prologue 规格（06）；`FramePlan`（05）；helper 原型/`MemCheck`/Mode（04）、`MathEntry`/FP helper（09）、`CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride`（11；含 `host-varargs` 标记）、shim 签名（10；含 `wsprintfA` host C++ 变参声明）；CPU 特性/CPUID 值（01）；`stage0|full`、`T-FP/T-EH`、平台编译合同（12）。
- **输出（03 提供）**：`AbiFacts`（§4.1，给 02）；`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC→guest EA 表（§4.1，给 07；Stage0 可按 Mode 省略 state thunk）；生成清单/覆盖/结构/帧/flags/ABI 自检读数（给 12/07/02）。
- `stack_base_model` 由 03 的帧分析 + 05 `FramePlan` 共同产生，`frame_unknown` 显式（§4.1）；02 消费 03 的 `AbiFacts`，03 不自行猜帧基址。

## 3. 生成 / 运行期设计

### 3.1 生成层次与产物

- **单位**：一个 guest 函数（含其同帧 handler/cleanup 区域，按 06 `EhEmitPlan`）生成一个 C++ 函数定义；函数边界/符号来自 02。共享 FuncInfo/chunk 按**父函数实例化**，不能把 chunk 当独立 guest 入口。
- **产物**：生成头（类型/helper 声明/函数声明）、生成源（函数定义）、生成清单（§4）。分片/文件组织/是否多 TU 由 12；生成源必须满足：无平台条件编译、无宿主标准库容器、无宿主指针进 guest 值。
- **确定性**：输入相同 → 输出逐字节确定；排序按 EA/名字；不依赖 hash 容器迭代顺序。
- **可编译性**：只依赖语言核心 + runtime helper 头；Stage 0 不依赖 host C++ EH 语义（宿主展开表是否生成由 12/工具链定）；完整集由 06 决定是否启用 host EH/RTTI 语义。具体标准/选项（`-ffp-contract=off`、禁 fast-math、`/EH`、LTO 等）由 12 定，且必须满足 §3.12 的约束。

### 3.1.1 生成器边界与 identity-aware 例外（硬不变量）

- **阶段分离**：**设计/分析阶段**可以人工分析 guest 代码以决定支持哪些形态（例如识别某 `fldcw` 簇、某 alloca 站、某 varargs 入口）；**生成阶段**只消费 02 的通用 ABI facts/函数表/**Codegen facts**（通用分析输出，不是按名字的人工结论）、03 Pass A 的通用解码/CFG/栈分析、10/11 的外部契约/catalog/manifest、01 的模块根/函数表数据和显式批准清单。生成器**不得按函数名/EA 选择 ABI、arity、FP 宽度或行为**（禁止“人工分析 `sub_abc` 是 ABI2 → 生成 ABI2”；`sub_4D3DA0`/`wsprintfA` 只作例子/数据来源，不写成生成器 `if (ea==...)`）。
- **允许的 identity-aware 来源（穷举）**：① 外部 PE import/export/shim/CRT 契约（10 `ShimCatalog`/import 契约、11 `CrtManifest`/`CrtEntry`）；② 模块根/函数表数据（01/02 通用分析输出）；③ 显式批准/覆盖清单（`T4Approval` 等，带 site/EA/owner/reason/evidence/abi_id）；④ 诊断/日志的 site EA（不驱动 ABI/行为）。除此之外，生成的 ABI/行为选择不得以函数/调用点 EA 或名字为条件。
- **host-varargs**：`wsprintfA` 的目标身份来自 10 `ShimCatalog`/import 契约；**每个调用点的 vararg 槽数由通用栈/CFG 分析产生**，不能硬编码 68 点的 arity；guest 自定义 varargs 的 `arg_area` 同样由通用分析产生。68 点/arity 分布只是当前语料诊断事实，不是生成器表。
- **T3/T4**：T3 查表/typed trampoline 依据 entry 的通用 ABI facts/兼容集合（`expected_abi`/tag），不按目标函数名或“AI 记忆”；T4 仅显式 `T4Approval` 清单。
- **生成物不变量**：生成代码不得含 per-EA 的 ABI/行为分支（除诊断/外部契约）；不得以 guest 函数/调用点 EA 为条件选择 ABI、arity、FP 宽度或实现路径；生成器里不写 `if (ea == ...)`。外部契约的选择必须来自 10/11 catalog/manifest 的**表项**，而不是按 EA 的生成器特判。违反即 `prohibited_ea_abi_branch`（§5.1）并拒绝生成。

### 3.2 函数形状

```cpp
// 形状示意（名字/参数/返回类型由 02 的 ABI 描述决定；此处只示形态）
// guest fn 0x4081B0; Stage 0: noexcept 语义; 无 guest throw/catch; 宿主 EH 属性由 06/12 决定
static g32 lift_fn_4081B0(g32 a0, g32 a1) {
    // 所有 SSA 标量局部在顶端声明（不初始化/可确定初始化），保证 goto 合法
    g32 v_r_eax, v_tmp;
    bool f_cf, f_zf;
    goto L_B0;

L_B0:
    v_tmp = mem::rd32(a0);                   // guest mov
    v_r_eax = (g32)(v_tmp + a1);             // guest add (无符号回绕)
    // 只在 flags 活性需要时算；公式见 §3.5
    f_cf = (bool)((((g64)v_tmp + (g64)a1) >> 32) != 0);
    f_zf = (v_r_eax == 0);
    if (f_zf) goto L_B2;
    goto L_B1;

L_B1:
    mem::wr32(a1, v_tmp);
    goto L_B2;

L_B2:
    return v_r_eax;                          // 返回类由 02 决定；不模拟 guest ret n
}
```

- **返回值/参数**严格按 02 的类型化 lowering：EDX:EAX→host 64 位返回、ST0→`double`、sret/聚合见 02；03 不自行做 ABI 推断。`ret`/`ret n` 只作函数返回，不执行 guest 栈清理。
- **属性**：Stage 0 生成 `noexcept` 语义（任何 guest throw 是 terminate 桩；host 异常不跨生成函数），完整集属性/EH 由 06 决定。`[[noreturn]]` 只按 02 提供的 no-return 信息；无 host RTTI/无 host `std::string`/无 varargs `...`（guest varargs 用 02 的 `g32 arg_area`，可选 `slot_count`）。
- **函数身份**：符号稳定且唯一（EA/变体编码）；函数表项可指向它/其适配器。生成器不把 guest 函数改成宿主重实现（native override 已删除）。
- **故障站点/状态（A5/P5）**：每个可能 fault 的指令/helper 站点在生成清单中对应 `FaultSiteDesc`（§4.1，含 `FaultSiteId site_id`/`state_fields`/`state_thunk_id`）；**统一调度器 `state_thunk(FaultSiteId site_id, GuestStateSnapshot* out)`**（03 生成/提供，07 按 site_id 调用；每站点 thunk 为内部 `lift_site_thunk_<StateThunkId>(FaultSiteId, GuestStateSnapshot*)`，由 `StateThunkDesc`/`FaultSiteDesc` 映射）。Full 生成精确 state thunk，Stage0 可按 Mode 不生成调度器/thunk（`state_thunk_id=0`、`StateThunkDesc` 空，类型/接口保留）；`GuestStateSnapshot` 的字段由 03 在正常 C++ 上下文填（不在信号 handler 内）。所有检查路径产生的 `FaultRecord`/终止由 07 拥有（`fault_bridge_raise`/`terminate_guest_fault`）；03 只引用 `FaultRecord`/`FaultSiteDesc`，不复制 `FaultClass`/`FaultAccessClass`（A2/P5）。

### 3.3 值 / SSA / 局部 / 类型

- **值模型**：guest GPR 不是数组，是 SSA 局部（`v_<name>`）；每条指令产生新值或赋值；写 8/16 位只更新对应字节语义（`g32` 掩码/合并）。x87 栈在函数内按 09 的值模型表示，默认是 `double` 值（栈深度/TOP 由函数内 CFG 的 x87 栈效应静态跟踪；join 不一致/深度不明 ⇒ 生成期错误，或按 09 的 M2 状态模型）；M2 才引入 09 的 per-thread x87 状态 helper。
- **不手写 SSA/phi**：生成物是普通局部变量 + 块间赋值（值在函数顶端声明），SSA/寄存器分配由宿主 C++ 编译器完成；生成器内的 SSA/值编号/活性分析只用于正确性与优化决策（flags、确定赋值、死值），不作为产物文本形态。
- **局部**：
  - 非取址（包括编译器 spill 的 EBP 槽）→ C++ 局部变量（可 SSA 化）；不做 guest 内存写。
  - 地址被取、被 handler/cleanup 引用、或属于 `FramePlan` 的物化区 → 帧槽，经访存 helper 访问；**不能**把 host 局部地址直接当 guest handle（除非 05 的 host 栈在 arena 合同明确允许且该对象属于 frame plan）。
  - **EH 函数（Stage 0）**：所有被正常代码、cleanup、handler 区块引用的 EBP 槽走物化帧；handler/filter 区块按 06 `EhEmitPlan` 可能不发射，但只要它被发射，其引用也纳入帧分析。
  - 证据：`_setlocale`/`_printf` 的 frame_size 参数小于函数体 `[ebp-...]` 使用范围，见 `cost-eh.md` §9 / `seh-bridge.md`；不能只按 frame_size 分配。
- **类型**：`g8=uint8_t/g16=uint16_t/g32=uint32_t/g64=uint64_t`；`gfloat=float`、`gdouble=double`；guest 指针/函数指针都是 `g32` handle；**没有 host 指针类型进 guest 值**。不用 `long double`、`size_t`、`ptrdiff_t`、平台 `long` 表示 guest 对象；128 位聚合用值结构 + helper，不依赖 host `__int128` 出现在生成源。访存的字节宽度/float 落盘由 helper/09 保证。
- **不发射 guest 结构体布局**：按技术方案 §1.9，生成器不把 C++ 类型/布局作为输入；访存按宽度，跨 shim/COM 的 32 位布局由 10/11 接口定义。只有跨模块的 ABI 类型（02）可以是聚合时，按 02 的 host lowering 参数/返回值，不在生成源里“猜” guest struct。
- **确定赋值**：所有 SSA 局部在使用前必须确定赋值；不确定（含未初始化 guest 栈读取）→ 生成期错误（guest UB 不要求模拟，不引入 host UB）。不把未初始化 C++ 局部用作“随便的 0”。

### 3.4 控制流形状

```cpp
// 块内 goto；跳转表用 switch(guest_ea)
L_B0:
  ...
  goto L_B1;
L_B1:
  switch (v_target_ea) {
    case 0x...: goto L_T0;
    case 0x...: goto L_T1;
    default: lift_rt::trap_site(kSiteJumpTableMiss, v_target_ea); // 03 local wrapper → 07
  }
```

- 函数内静态目标（`jmp/jcc rel32`、已知 `jcc` 臂、可恢复跳转表）→ 标签/goto/switch；不把函数内跳转先转成宿主调用/派发。
- 函数间静态 `call` → host 调用（02 的变体）；`ret` → host return；尾跳按 §3.8。
- 间接跳转若目标集合无法在同一函数内恢复 → 交 02 的函数表/dispatch（会校验 EA 是函数入口；中段地址不合法）。跳转表目标 miss → trap。
- 块布局：只用 `goto` 和 `switch`，不用宿主 `longjmp`/汇编/计算 goto；块标签名含序号/EA（确定性）。
- **完整 EH**：若 06 要求 host `try`/landing pad，标签不得违反宿主 C++ 的 `goto` 限制（不能跳入/跳出 try 块）；由 06 的区块结构产生合法 shape，03 只提供块。Stage 0 无 try，故自由 `goto`。
- `call` 后的 continuation 不是函数入口；不按旧 AOT 的 resume EA/派发表概念建模。

### 3.5 flags、32 位语义与 DF

**表示**：flags 不是全局/每线程状态；每个函数内是若干布尔值（或位元组）的生产者。只有被使用的位才必须计算；跨函数 flags 不进入业务 ABI（D8）。

```cpp
// add32（无符号运算，避免 host UB）
g32 r = (g32)(a + b);
bool cf = (bool)(((g64)a + (g64)b) >> 32);
bool of = (bool)(((~(a ^ b)) & (a ^ r)) >> 31);
bool zf = (r == 0);
bool sf = (bool)(r >> 31);
bool pf = lift_rt::parity8((g8)r);
bool af = (bool)(((a ^ b ^ r) >> 4) & 1);
// 其它算术/移位/旋转按 SDM 各自公式；inc/dec 不写 CF；lea 不写 flags。
```

- **活性**：对每个基本块做 flags 位读写反向数据流（块内后向 + 块间不动点）；只在出口/helper 边界物化需要传播的位；`C_CALL`/普通 helper 调用按 ABI/合同 kill；`C_X87_CMP` 产生值；`sahf`/`pushfd`/`popfd` 走值化 helper。
- **未定义位**：SDM 规定为 undefined 的位（如 `mul` 除 CF/OF 外、部分移位）生成 tainted 值；若被 live 消费 → 生成期错误，不静默置 0/1。**x86 里被定义但宿主 C++ 会 UB 的运算**用无符号/显式分支实现；`div/idiv` 的除零/商溢出交 helper→07。
- **跨函数**：业务函数的入口 flags 无定义、返回 flags 无定义；任何未注释的跨函数 live use → 生成期错误。`__CIsqrt` 链（`cmp`→`ret`→`je`，3 函数/2 call，见 `instruction-census.md` §1.5）是 CRT helper 内部约定：**不**为它建 per-thread EFLAGS，也不改 host 函数签名；由 09/11 整体替换/内建或由 02/11 的 helper 合同显式处理。03 只消费 02/11 给出的注释；没有注释就按普通 flags 规则报错。
- **x87 条件码**：`fcom/fcomp/fucom/fcompp` 等产生比较结果值；`fnstsw ax`/`fstsw` 按 09 的 NaN/unordered predicate 生成 AH 的 C0/C2/C3（以及必要的 C1/TOP 位）；随后 `test ah,mask`/`sahf` 是普通位运算/flags 设置。业务用到的掩码有 `41h/5/44h/1`（`fp-persistent.md` §1.5）；`fcomi/fucomi*` 在 AGE 为 0，但表要为未来模块保留。`sahf` 映射 SF/ZF/AF/PF/CF（OF 不变），按 SDM。
- **DF**：DF 是函数内 flags 值；`cld/std` 写入它；字符串 helper 显式接收它。按 x86 ABI，函数入口和返回要求 DF=0；03 在函数入口假定 DF=0、在调用点前检查/要求 DF=0、在返回前检查/要求 DF=0；违反（未识别的 `std` 跨调用/剩余 DF=1）→ 生成期错误（或按 11 的替换清单交给替换函数）。AGE 的 `std` 在 CRT 字符串/EH helper，若翻译则按此规则；若被 11 替换则无此问题。**不把 DF 放 per-thread 全局**。
- **其它 EFLAGS 位**：`pushfd`/`popfd` 才需要物化/恢复的位用确定性常量（IF/IOPL 等非 guest-C++ 可见位按 12/07 的合同）；没有 `pushfd`/`popfd` 的消费者时只保留已定义算术位。`pushfd` 在 AGE 仅见于 `___report_gsfailure`/`__call_reportfault` 等终止路径（2 条）。

### 3.6 访存 / 原子 / volatile helper

**规则**：生成代码中**所有** guest 内存访问（含 float/double 槽、参数物化区、字符串/原子）都通过 helper，不形成 host 指针的 deref。

```cpp
// 04 的 canonical 形状（A26；名字/签名最终以 04/12 的公共头为准）
namespace mem {
g8  rd8 (g32 ea);  g16 rd16(g32 ea);  g32 rd32(g32 ea);  g64 rd64(g32 ea);
void wr8(g32 ea, g8 v);  void wr16(g32 ea, g16 v);
void wr32(g32 ea, g32 v); void wr64(g32 ea, g64 v);
void rd128(g32 ea, void* out16);   // 宿主侧 16 B 本地缓冲，不是 guest 指针
void wr128(g32 ea, const void* in16);
// volatile：不省略/不重排；04 当前有 volRd32/volWr32，03 需要 8/16 版（M1 冻结项）
g32 volRd32(g32 ea); void volWr32(g32 ea, g32 v);
// 原子：canonical 32/64 形状；返回 old 或 bool + expected 引用；
// 04 还需补 atomicOr/And、atomicXchg64/atomicAdd64（M1；03 的 lock or/and 需要）
g32 atomicAdd(g32 ea, g32 v);
g32 atomicXchg(g32 ea, g32 v);
bool atomicCmpxchg32(g32 ea, g32& expected, g32 desired);
bool atomicCmpxchg64(g32 ea, g64& expected, g64 desired);
void fence(std::memory_order);
// bulk：copy 不重叠、move 可重叠、fill 填充（A26）
void copy(g32 dst, g32 src, std::size_t n);
void move(g32 dst, g32 src, std::size_t n);
void fill(g32 dst, g8 v, std::size_t n);
int  compare(g32 a, g32 b, std::size_t n);
}
```

- **别名/重排**：guest 内存只能经 `mem::*` 访问；helper 是外部调用，生成 C++ 不以宿主 `memcpy`/`memmove` 直接操作 guest 内存。宿主局部缓冲区/`expected` 引用可以传给 helper（不是 guest 值）。若 12 启用 LTO 把 helper 内联，必须保持其 guest 可见副作用与内存顺序；具体屏障/属性由 04/12 给（`[接口]`）。
- **volatile**：guest volatile 读写必须保留次数/顺序；03 用 04 的 `volRd*/volWr*`（8/16 位由 04 补齐），不能依赖 C++ `volatile` 变量的宿主对象语义，也不能把 volatile 优化掉。
- **原子**：AGE 语料有 `lock xadd/cmpxchg/or/and` 与隐式 lock 的 `xchg [mem]`；03 按 04 的 `atomicAdd`/`atomicXchg`/`atomicCmpxchg32`/`atomicCmpxchg64` 等（及 04 补齐的 OR/AND）发调用；**flags 由 03 按 SDM 从 old/结果计算**。真线程口径（D12）下默认实现为真实原子；单线程简化只有在 04/12 证明无共享/无观察且明确登记后才可选。x86 的 acquire/release/seq_cst 映射与混合大小访问由 04 合同给（`[接口]`）。`xchg` 的隐式 lock 不得漏；cmpxchg 的 expected 是宿主局部引用，失败后取回 old（04 形状）。
- **未对齐/4G 边界/故障（A19）**：x86 允许未对齐；helper 处理字节精确读写，fault/UB 边界归 04/07。03 不把 `base+handle` 算成 host 指针，也不假设未对齐会 fault。**Full 默认显式检查**：03 按 04 的 Mode/检查 helper（`MemCheck` 对应 checked 入口）发射，失败产生 `FaultRecord` 并走 07；**Stage0 可用 trap/terminate**（检查可关闭）；`checks` 不是仅供验证的诊断开关。检查 helper 的具体名字/返回形状以 04/12 的最终表为准（M1/A19）。
- **`memcpy`/字符串重叠（A26）**：`mem::copy` 不重叠、`mem::move` 可重叠、`mem::fill` 填充；`_memmove` 必须 `move`，`_memcpy` 重叠按目标语义（默认 `copy`/UB）由 04/11 决定，不擅自改成 `move`。AGE 的 `rep movs` 有 DF 方向/重叠语义，必须走 04 的方向感知/`rep` 入口（若 `mem::move` 不接受 DF，由 04 提供方向参数或 rep helper；M1/M8 冻结项）；生成器不自行替换成宿主 `memmove`。
- **上下文**：03 只传 `gaddr`/guest handle 与宿主局部值/缓冲区；4G base 由 04 内部持有（D1/技术方案 §1.1），生成源不形成 `base+handle` 的 host 指针。
- **宿主 C++ EH 合同（A30 / 12 B8）**：普通 Stage0 生成 TU 关闭 host C++ EH，04/07/09 helper 不得把 host 异常传播进生成函数（Stage0 失败→trap/terminate）；Full 的 helper 可在 06/07 的 host 异常/展开语义下工作；03 按 12 Mode 发调用，不自行切换编译 flags。

### 3.7 指令簇/指令 lowering 细则

| 形态 | 生成形状 / 关键点 |
|---|---|
| 8/16/32 位写 | 写低 8/16 位保留高位；AH/CH/DH/BH 通过掩码合并；所有运算在 `g32` 中做，符号扩展按指令 |
| `add/sub/adc/sbb/cmp/test` | `cmp` 只产生 flags，不写目的；`test` 只 flags；`adc/sbb` 输入 CF；公式引 §3.5 |
| `inc/dec/neg/not` | `inc/dec` 不碰 CF；`neg` 按 sub(0,x)；`not` 不写 flags |
| 移位/旋转 | 计数 `&0x1F`；`count==0` 不改 flags（动态计数需分支/helper）；`rcr/rcl` 读旧 CF；`shld/shrd` 小 helper 或 inline |
| `lea` | 32 位地址计算（disp+base+index*scale 回绕）；不访存、不写 flags；作为地址传给 helper 时才被使用 |
| `mul/imul` | `imul` 有符号 32×32→64 结果分 EDX:EAX；`mul` 无符号；CF/OF 定义，其它 tainted |
| `div/idiv` | 走 helper；除数为 0 或商溢出按 07/终止；不得用 host C++ 除零 UB |
| `cdq/cwd/cbw/cwde` | 直接符号扩展 |
| `cmovcc/setcc` | 读 flags 值；条件码按 SDM 有符号/无符号归一化 |
| `push/pop` | 仅作结构/调用 setup 或帧分析；不生成 guest 栈指针；`pushfd/popfd` 走 flags 物化 |
| `rep` 字符串 | 一个 helper；参数 `(dst,src,ecx,df,width)` 或等价；EFLAGS 定义按指令（`scas/cmps` 的 ZF 等），其余标志不改；`rep` 计数 0 时不访存 |
| `xlatb` | helper 读表（AL→表[AL+EBX]） |
| `bt/bts/btr/btc` | 位下标取模；内存位串跨字按 x86，宽操作数走 helper |
| `bswap/bsf/bsr` | 若出现：helper/内建；语料 0，但闭世界表保留 |
| `sahf` | AH→SF/ZF/AF/PF/CF（OF 不变）；`pushfd` 物化 |
| `lock`/xchg | 原子 helper 返回 old；flags 由 03 按 SDM 算；不拆成读改写裸指令 |
| `cpuid/rdtsc/pause` | helper；`rdtsc` 同步/序列化语义由 01/12；`pause` 调 yield helper |
| `int 3` | 可达 → 03 local wrapper `lift_rt::trap_site(<site_id>)`（→ 07 `fault_bridge_raise`/Stage0 `terminate_guest_fault`）；不可达尾 padding 不发射 |
| 未定义/未实现 | 生成期错误（不 no-op、不返回伪造值） |

### 3.8 call / return / 间接目标（与 02）

**`CallPlan` 形状**（**03 的生成期内部计划**，消费 02 的 `GuestAbi`/`AbiId`/`CallSiteAbi`/`HostTypeSpec`/`ReturnDesc`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；02 不再提供 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 这些类型）：

```cpp
// 03 内部；A7/A33（RESOLUTIONS）
enum class VarargsKind : uint8_t { None, GuestArgArea, HostVarargs };
enum class ResolutionClass : uint8_t { T0, T1, T2, T3, T4, T5 }; // 02 的 rclass；T4 需批准
enum class IatFold : uint8_t { None, DirectMem, RegThrough }; // T1 两种静态 IAT 形态

struct CallPlan {
  enum Kind { DirectTyped, TypedTrampoline, ApprovedT4Invoker, TrapT5, ShimDirect, Tail } kind;
  g32 callee_ea;          // 直接/尾跳目标；间接时为目标句柄表达式由 03 求值
  AbiId abi_id;           // 02 的 AbiId；03 内部曾称 AbiVariantId，不再作为跨模块类型
  const GuestAbi* abi;    // 02 的 canonical ABI（参数/返回/cleanup/varargs/写集）
  const CallSiteAbi* site; // 02 的调用点事实（provided/return_consumed/varargs）
  ResolutionClass rclass; // 02 的 T0..T5；03 不重分类
  IatFold iat_fold;       // T1：DirectMem=`call [IAT]`；RegThrough=`mov reg,[IAT]; call reg`（数据流已证明）
  bool t4_approved; T4ApprovalId t4_approval; // 仅 T4；默认空/不批准（A33）
  vector<ArgSource> args; // 03 内部：由 02 CallShape.provided + Pass A 栈/CFG 值构造
  ReturnPlan ret;         // 03 内部：由 02 ReturnDesc 派生；varargs_kind 原样带入
  bool may_throw;         // 06 的语义
  bool callee_pops;       // 仅作分析（02 Cleanup）；不生成 guest 栈清理
  VarargsKind varargs_kind; // 区分 guest arg_area 与 host varargs
  // GuestArgArea（guest 自定义 varargs / T 的 CRT varargs）：
  g32 arg_area;           // 02 的 g32 arg_area（guest 32 位参数块）；0 = 未物化
  bool has_slot_count; u32 slot_count; // 仅当 02/10/11 接口显式需要长度时
  // HostVarargs（host-owned 入口，如 wsprintfA；A7 例外）：
  vector<ArgSource> host_varargs; // ArgSource.kind=HostU32Slot；每项是一个 guest 4 字节栈槽
  u32 host_vararg_words;          // 传入的 host u32 实参个数 = guest 4 字节槽数
  bool host_varargs_direct;       // 当前 wsprintfA 68 点均为 T1 direct/IAT；不可套固定 InvokerFn
};
```
`ArgSource` 增加 `kind = Reg | GuestStack | GuestArgArea | HostU32Slot`；`ReturnPlan` 携带 `varargs_kind`，但返回类/位置仍由 02 `ReturnDesc` 派生（host-varargs 不改变返回类）。`T4Approval` 由 02 提供（§4.1；字段按 A33，默认空表）。

生成：

```cpp
// T0/T1：02 HostTypeSpec 的 typed host 签名；T1 静态 IAT/import 直接绑定
//   T1a `call [IAT]` / T1b `mov reg,[IAT]; call reg`（唯一来源+IAT+仅 call target）
//   ⇒ 直接 host 函数调用；不生成 IAT load/lookup_fn32/invoker 中转，不把合成 guest_fn32 当调用中转
g32 r = lift_fn_target(args...);             // host ABI typed call
// T2/T3：运行期查表 + expected ABI 校验的 typed trampoline；tag/ABI 不匹配 → trap/abort
// （若 expected ABI 不存在 → T5/trap/abort；⛔ 不自动降级 T4）
g32 r = /* 02 typed trampoline（tag==expected_abi）*/;
// T4：仅对已批准的 T4Approval 站点生成；构建期清单未批准 ⇒ 生成期失败
GuestRetBuf ret; GuestCallFrame frame = /* 由 site 的 provided_locations/arg_area 构造 */;
g32 r = /* invoker(host_fn, &frame, &ret) */; // 仅 ApprovedT4Invoker
// T5 / 未批准 T4：不生成 T4；运行期 abi_mismatch/表 miss → 03 local wrapper → 07 trap
// host-varargs T1（wsprintfA 等 host-owned 入口）：直接 host C++ 变参调用（无 per-arity wrapper）
g32 r = /* host 入口(固定参数..., (u32)guest_slot0, (u32)guest_slot1, ...) */;
```


- **参数读取**：guest 栈槽/寄存器来源由 02 的 `CallSiteAbi.shape.provided` 与 Pass A 的栈/CFG 数据给出；03 把值整理成 02 `HostTypeSpec` 的 host 参数或 `GuestCallFrame`。03 不把 `push` 序列当 guest 栈。参数表达式中的副作用必须保序；只有纯参数物化的栈写被删。
- **T0–T5 与 T4 审批（A33）**：03 只按 02 的 `rclass`/`expected_abi` 生成，不自行把 T2/T3 降级 T4。T1 的静态 IAT/import 槽被改写/目标变更时按 02 的规则重分类（有 expected ABI → T3 typed trampoline；无 → T5/trap）；**T2/T3 运行期 tag/ABI 不匹配**：有 expected ABI → T3 typed trampoline 校验（不匹配 trap/abort），无 expected ABI → T5/trap/abort。T3 的查表/兼容性依据 entry 的通用 ABI facts/兼容集合，不按目标函数名或“AI 记忆”。**T4 仅对构建期 `T4Approval` 清单中的 site 生成**（`site_ea`/`function_ea`/owner/`reason`/`evidence`/`abi_id`；默认清单为空）；未批准 T4 站点 → 生成期 `t4_unapproved`（12 也 fail/report）；T4 只用 `GuestCallFrame`+`InvokerFn`，不靠“未知 ABI 兜底”。
- **varargs/`va_list`（A7/H8，guest 侧）**：guest 自定义 varargs（6 个函数）与 T 的 CRT varargs 继续按 `ArgAreaMode::InMemory` 物化 **`g32 arg_area`**（指向 guest 32 位参数块；与 `GuestCallFrame.arg_area` 一致）+ **可选显式 `u32 slot_count`**；guest `va_list` 是 32 位 guest 指针。**不使用 host `...`/host `va_list` 冒充 guest varargs，也不使用按值 host 聚合/`VarArgSpan`**。固定/变参栈槽、byval 复制、取地址参数和 `va_start` 的布局按 02 §3.3/§4.1；03 生成参数块写入（经 05/04）并传 guest handle。**guest varargs 调用点 = 6 个 guest 自定义函数（252）+ `_sprintf_s`（365）+ `_printf`（5）= 622**；`_sprintf_s`/`_printf` 已定 **T（A35/decisions D14）**，按此 guest `arg_area`/guest `va_list`，**不调用 `FormatService`**；**不得把 622 误算为 host-varargs 调用**。
- **T1 静态 IAT 直接折叠（用户补充）**：T1 覆盖两种形态：① `call [IAT]`；② `mov reg,[IAT]; call reg`（Pass A 数据流证明该寄存器唯一来源是 IAT、只作 call target）。二者都**直接生成 host 函数调用**；**不得**生成 IAT load → `lookup_fn32` → invoker 链，也不把合成 `guest_fn32` 当作调用中转。IAT 槽/合成值只用于 **guest-visible 数据读/取址/未被折叠的未知间接调用**；若所有 IAT 使用都静态折叠且无数据读，则**不物化合成值/IAT 写入**。函数表项只为真正 address-taken/未知间接调用需要（T2/T3/批准的 T4/T5）。若该寄存器还有数据用途/逃逸：call 仍可折叠直调，值只作数据；无法证明时才保留动态路径（T3/T5，按 A33，无默认 T4）。IAT 绑定/合成值的物化由 01/02 按需决定，03 不改写 IAT；12 校验直接调用形状。
- **host-owned varargs 例外（A7/A24）**：`wsprintfA` 等由 10/11 自己实现的 host 入口可直接是 **host C++ 变参函数**（**`_sprintf_s`/`_printf` 已定 T，不在此列**）；生成调用点把每个 guest **4 字节栈槽**作为一个 host **`u32`** 实参（64-bit/double 占两槽），**不走 guest `arg_area`/guest `va_list`，不生成 per-arity wrapper**。`wsprintfA` 本版 **68 点（61 direct + 7 IAT）**，arity 0–7（0:16、1:31、2:17、3:2、4:1、7:1），**全部是静态 direct/IAT**，按 T1 直接调用；**每点 vararg 槽数由该点通用栈/CFG 分析产生**，68 点/arity 分布只是诊断事实，不是生成器表；IAT 槽/合成 `guest_fn32` 由 01/02 按需物化（仅 guest 数据读/取址/未知间接需要；全部 IAT 使用折叠且无数据读则不物化/不写 IAT），03 不改写 IAT。函数表标 **`host-varargs`**，**不能套固定 `InvokerFn`**；若未来出现非 direct/IAT 的 host-varargs 目标，03 不自行造 frame/invoker，按 02/10 的新接口或 T5/trap/abort 处理。host-varargs 调用的 `CallPlan.varargs_kind=HostVarargs`，`ArgSource.kind=HostU32Slot`；返回类仍按 02 `ReturnDesc`。
- **sret/聚合**：按 02 选择（显式 `g32 sret` 参数或 host 返回 + 写回）；byval 聚合走 `arg_area` 的 guest 内存，不按值 host 聚合；03 不假设 host 聚合返回等于 guest 聚合内存布局。
- **返回**：按 02 `ReturnDesc` 派生 03 的 `ReturnPlan`（如 EDX:EAX 组合成 `uint64_t`、ST0 值作为 `double`、sret 写 guest 缓冲）；`ReturnPlan.varargs_kind` 区分 `GuestArgArea`/`HostVarargs`，但 host-varargs 不改变返回类/位置；`ret n` 的 guest 栈清理不发射。
- **11 route 消费（A31）**：03 消费 11 的 `CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 作为 route 真源；T 生成 guest body，R/F/S 发 host call/helper，Abort 发 07/06 终止桩（见 §3.11）；route 真源不复制进 03。`CrtEntry.host_signature` 必须与 02 `GuestAbi`/`HostTypeSpec` 一致；`_sprintf_s`/`_printf` 的 `CrtEntry` 是 T（A35/D14），调用点 guest `arg_area`/guest `va_list`，不调用 `FormatService`。
- **尾跳**：`jmp` 到已知 guest 函数入口且 ABI 变体兼容 → 尽量 `return callee(args)` 以便编译器尾调用；若 12 平台不支持保证尾调用或变体不兼容 → 普通 call+return（语义正确，栈用量可能增长；见风险）。**不能**因省栈就猜 ABI；不能对未知变体作函数指针强转。
- **间接调用/间接跳转**：02 的函数表/ABI tag 校验；T2/T3 的 tag/ABI 不匹配只走 T3 typed trampoline 或 T5/trap/abort，**不降级 T4**；T4 只对已批准站点构 `GuestCallFrame`；host-varargs 入口不可套固定 `InvokerFn`。运行期 miss → 03 local wrapper → 07 trap（不调用宿主地址、不把 guest handle 直接当 host 指针）。返回地址/续延不是 guest 函数入口；没有派发表/trampoline（旧模型）。
- **回调/shim**：shim 是真正 host call；回调 guest 经 02 的函数表 + 06/05 的回调栈约束；03 只按 02 的签名发调用，不建 trampoline。
- **函数身份/优化**：生成函数的地址必须稳定可被 02 的函数表引用；不因内联而丢失定义。12 若允许跨函数优化，须保留函数入口符号/表项与 EH/fault 所需映射。

### 3.9 帧 / prologue / epilogue（与 05/11）

**主方案（05 host 栈在 arena）**：host 编译器为生成函数创建 host 栈帧；没有 guest ESP/EBP 变量。guest 的 `[ebp+disp]` 用**稳定 frame handle** `fh` 表示（函数入口捕获，动态 alloca 不改变它；供 GS cookie/帧槽地址使用）；`[esp+disp]` 在分析期按 guest 栈跟踪归一化为帧槽/参数槽。

```cpp
// 05 的 FramePlan 驱动；[ebp+disp] 映射示意
enum class SlotKind { Ssa, Materialized, ArgMaterialized };
// disp 为 EBP 偏移；均按 32 位回绕
//  - Ssa：不生成访存，直接用局部值
//  - Materialized：fh + (g32)disp；经 mem helper 访问
//  - ArgMaterialized：02/05 物化的参数槽
```

**FramePlan（05）必须包含**：`extent_lo/extent_hi`（覆盖所有被发射 code region 的 EBP/ESP 访问）、物化槽集合、稳定 `fh` 获取方式、对齐（fuzzy-sp 的 16 字节等）、参数物化、动态栈 mark/restore、是否 host 栈在 arena 或 fallback 显式物化。**frame_size 不是完整帧大小**（`__SEH_prolog4` 例子）；`extent` 取「声明的栈分配量」与「所有实际访问」的最大包络，并计入 06 要求的 helper 自身栈效应（具体数值由 05/06）。**03 把帧分析 + `FramePlan` 的 `stack_base_model` 与 `frame_unknown` 写入 `AbiFacts`（§4.1）供 02 消费**；`EhEmitPlan`/prologue 规格决定 prologue helper 的帧 shape（L4），`FramePlan` 提供 extent/物化的事实（A5）。

- **固定 probe**：prologue 中常量 EAX 的 `__alloca_probe` 丢弃，由 host 帧/05 的探测处理；guest 声明的栈用量至少保留，避免宿主把大帧缩得太小。**动态 probe**：`__alloca_probe_16` + `mov reg,esp` → 05 的动态栈 helper，返回 guest handle；循环内每次调用累积，函数退出整体 restore；不能合并成一次 `alloca`（例 `sub_4E2130` 多站点/循环，见 `special-stack-forms.md` §1.1）。
- **fuzzy-sp**：`and esp,-16` 模板重写为正常 host 帧；`[ebx+4]` 返回地址副本不产生语义值；`[ebx+8]` 读参数按 02 参数/05 物化；`lea [ebx+8]` 取参数地址必须在 arena 有稳定对齐副本。16 字节对齐由 FramePlan 保证（对齐取 max(guest 要求, 宿主 ABI 16)；参数/局部若被 D3DX/D3D shim 依赖，需 05/10 确认）。`sub_479A80`/`sub_4B0360` 是业务正常路径，不能按 abort 默认丢弃（`special-stack-forms.md` §1.2）。
- **GS cookie**：主方案保留自洽检查；`fh` 为稳定 handle；`sub_4E73EB` 类检查函数作为普通 guest 函数/替换函数调用；失败进入 07/06 terminate。**不**把 guest cookie 与宿主 stack protector 混为一谈；若选「丢弃」必须作为显式偏差（正常控制流不变，失去 guest 栈破坏 abort），不能同时保留半个序列。两方案都不保留 guest EBP 原值。
- **prologue/epilogue**：`push`/`pop` 被调用者保存寄存器由 host 编译器处理；guest 的 `sub esp,imm`/`mov esp,ebp`/`leave`/`pop ebp` 不生成 guest SP 操作；host 返回由 C++ `return` 发。
- **禁止**：host `alloca`/VLA、`__builtin_frame_address`/`_AddressOfReturnAddress` 作为 guest 值来源、宿主栈指针读写、host `longjmp`/`setjmp`、异常跨手动栈切换（05）。`fh` 由 05 提供（可为显式物化锚）；生成器不自行读 RSP。
- **Stage 0**：按 12 B8 关闭普通 Stage0 生成 TU 的 host C++ EH（S0-6B 显式子配置除外）；帧仍是正常帧；`__EH_prolog3*`/`__SEH_prolog4` 展开见 §3.11；EH 函数的 handler/cleanup 若被 06 `EhEmitPlan` 保留，其 EBP 访问也进 FramePlan。
- **完整集**：按 06 `EhEmitPlan` 决定函数/landing pad 的展开属性与 shape；03 保持正常帧和块 shape，不自行引入 guest SEH 链/ESP 恢复；可传播 guest 异常的生成函数不得 `-fno-exceptions`。

### 3.10 x87 / SSE / MMX helper 形状（与 09）

- **生成源中立**：不在生成源里直接写 x86 SSE/MMX intrinsics 或 NEON/scalar 条件代码；统一调用 09 的平台无关 helper。平台实现（win x64：intrinsics；macOS arm64：scalar/NEON；或用 C++ 可移植实现）在 runtime 库中，由 09/12 编译。这样两端共用同一份生成源。
- **x87 值**：默认 M1：值级 `double`，无 per-thread x87 栈/控制字；算术用 host double 表达式（顺序/舍入由 12 的 FP 合同与 09 策略约束）。M2 若被裁决为保留 guest x87 状态：03 发 09 的状态 helper，不在函数内自造状态。
- **T1 IAT 与 FP/SSE**：静态 IAT 指向的 FP/SSE/数学 host 入口同样直接 typed host call；不因 FP 身份/宽度做 IAT load → `lookup_fn32`；FP 宽度/模型仍由指令、02 ABI facts、09 `FpPlan`/`MathEntry` 决定。7 个 `wsprintfA` IAT 点是直接调用形状的验证样例/读数，不是生成器常量。
- **FP 宽度/行为不由函数身份选择**：FP 宽度（REAL4/REAL8/x87/打包宽度）来自指令/操作数、02 ABI facts、09 `FpPlan`/`MathEntry`/`CrtRoute`；不得按函数名/EA 选择 FP 模型或宽度（`sub_4D3DA0` 之类只作例子/数据来源）。
- **x87 栈拓扑**：每基本块跟踪 x87 栈深度/TOP（`fld/fild/fldz/...` 上推、`fstp/fstp st(i)` 下压/弹出、`fxch` 交换、二元运算的 pop）；块间 join 必须一致；函数内没有 per-thread x87 栈。跨函数 ST0 参数/返回只按 02 的 ABI（例如 `__CI*`/`__ftol2*`），其内部拓扑由替换/翻译方负责；`fnsave/frstor` 等整栈状态不属值级 SSA，走 09 的 M1/M2 决策。
- **x87 比较**：09 的 `x87_cmp(a,b,quiet)` 返回 `FpCmp`（lt/eq/gt/unordered），03 转成 `fnstsw` 的 AH 位；不由 03 解释 NaN 策略（09 给）。
- **转换/`fldcw`**：47 对按 09 的 `lift_rt::fp_to_i32_trunc`/`fp_to_i64_trunc`；3 个非成对 nearest 用 `fp_to_i32_near`/`fp_to_i64_near`；`__ftol2*` 由 11 整函数替换为 09 的转换 helper。03 识别簇并删除 CW 指令；不直接用 host `(int)`。`fistp/cvttsd2si` 的 NaN/越界结果由 09 的 UB 政策（D9：可自定义/crash）定义。
- **SSE/MMX**：标量 double 可 inline；打包整数/位/转换/比较用 `lift_rt::packed_*`/`sse_*` helper（64/128 位值结构）；`emms` 按 helper 实现决定 no-op/调用；MXCSR 读/写用 09 的 `mxcsr_*` helper（默认返回确定性默认值；M2 才保留状态）。`stmxcsr/fnstcw` 快速路径检查若要保留 guest CRT，由 09/11 的替换或 M2 处理。
- **特殊指令**：`fsin/fcos/fpatan/fyl2x/f2xm1/fscale/fprem...` 用 09 的 `fp_x87_*`/`fp_*`/`math_*` helper 映射；`fnsave/frstor/fnclex/fxam` 按 M1/M2 处理；`tbyte/xword` 80 位内存操作数只可能在 CRT（32 条），交 11/09；业务 10 字节异常用 07/09。
- **FP 异常/状态（A17）**：默认 M1 不模拟 host/guest FP 异常标志/PE；业务只读 AH 条件码。`__except1/2`/`__raise_exc*`/`__XcptFilter`/`___set_fpsr_sse2` 的生成/保弃/route 只引用 06/09/11 的 per-owner/route 表（M1 默认不生成数学错误 helper，若直接到达则 trap/terminate；M2/其它按 route），03 不自行保留或删除。`__ftol2_sse_excpt` 的 CW 检查同样交 09/11。
- **host-varargs 槽宽（A7）**：64-bit/double 的 guest 栈实参占两个 guest 4 字节槽；host-varargs 调用（如 `wsprintfA`；`_sprintf_s`/`_printf` 已定 T，不走此路）把每槽作为 host `u32` vararg 传出，**不把它合并成 host `double`/`u64` 单参**，也不做额外 FP 舍入/收缩；10/11 的 host 实现从 host `va_list` 用 u32 槽重建。03 的 SSA/内存宽度仍按 guest（64-bit/double 两槽），不因 host varargs 改变。

### 3.11 Stage 0 的结构化处理（与 06/05/11）

**目标**：正常路径不需要异常；保留正常帧/正常清理/启动对象模型；所有 guest throw、SEH4 filter/handler、硬件 fault → 统一 terminate/abort；**不得**把 Stage 0 当作完整 EH。

1. **识别**（生成期）：707 标准 EH 序言、110 `__EH_prolog3*`、107 `__EH_epilog3`、38 `__SEH_prolog4`、36 `__SEH_epilog4`、1 inline 帧、39 scope table/47 record；374 `__CxxThrowException`、`RaiseException`/`RtlUnwind`/handler（`__CxxFrameHandler3`、`0x4F1290`）/filter/`__XcptFilter`；27/38 个函数内直接调 cleanup 的 33 个 call 目标（`cost-eh.md` §9.3）。**不按 EA 硬编码**：以目标形态/06 元数据为准。
2. **正常帧**：
   - 标准 EH 序言：保留普通帧/EBP 布局/栈探测；guest 寄存器值由 SSA/host ABI 保持；丢弃 EH 注册（`push -1; push handler; fs:0`）、handler/FuncInfo 关联、state 初始化、`fs:0` 写入。
   - `__EH_prolog3*`/`__EH_epilog3`：替换/展开为正常帧 setup/teardown（栈分配/释放、参数）；guest callee-saved 值由 SSA/host ABI 保持，不生成 guest push/pop/EBP；丢弃 fs0/异常注册/state；完整负偏移范围由 FramePlan 包络。
   - `__SEH_prolog4`/`__SEH_epilog4`：同样展开；**frame_size 不等于完整帧**；guest callee-saved 值由 SSA/host ABI 保持；丢弃 fs0/scope/cookie/state（cookie 若作为 GS 检查则独立处理，不混为 EH 偏差）；不得把 helper 调用当普通调用。
   - `__EH_prolog3*`/`__SEH_prolog4` 的帧 shape 由 **03 按 06 的 `EhEmitPlan`/prologue 规格生成**；06 负责语义/保弃/route，**不是**开放分工（L4）。`EhEmitPlan` 含 prologue/epilogue 规格、区块集合、状态值、try 区、funclet/handler 列表和退出分类（06 §4.1）。
   - state 写：Stage 0 默认保留为普通帧存储（不依赖对 2853 条写的逐条分类；避免误删/漏读）；完整集由 06 使用/改写。不硬编码偏移。
   - GS cookie：与 EH 分开（保留或显式丢弃，见 §3.9）；`__EH_prolog3_GS`/`__SEH_prolog4` 的 cookie 部分按 05/11/06 接口。
3. **异常/硬件触发**：
   - `__CxxThrowException` 函数体 → terminate 桩（记录 guest 类型/TI/对象、EA、函数、线程）；374 个调用点（含 hidden/dual-use/间接路径）都自然到桩；不区分 typed/rethrow、不做类型匹配/copy。
   - `RaiseException`/`RtlUnwind`/`__CxxFrameHandler3`/handler/filter 的 guest 路径：Stage 0 不作为正常运行时调用；若正常调用到 → terminate。`__CxxFrameHandler3` 作为 guest 函数若仍在函数表，发 terminate 桩/不生成正常体（06 `EhEmitPlan`）。
   - 硬件 fault：07 最小捕获/terminate（两端）；不构造 guest ER/CONTEXT/`SE_Exception`，不调 translator；03 只发 03 local wrapper/07 API；`int 3` → `trap_site`。
   - `_set_se_translator`/`_set_new_handler`：保留为普通 guest 函数或 no-op stub（06/11）；不维护 per-thread translator。
   - 正常退出：**06 定义唯一的 `NormalExitSpecial` call-site override**（`call_ea=0x4123C4` + owner + Stage 0 disposition）；11 的 `CrtCallOverride` 引用它；**03 消费该 override 生成分支**；12 验证；01 只接退出接缝。S0-6A（接受 abort）vs S0-6B（特判/最小 host try）仍待 06/用户裁决（A12）；03 不自行决定、不造第二数据项。
4. **保留 cleanup / route**：SEH4 的 33 条 filter=0 cleanup 代码与正常路径直接调用（27/38 个函数）**不能删**；只删 scope/filter/handler 注册与异常派发。`___tmainCRTStartup` 帧（包住 `_WinMain`）保留正常 prologue/epilogue，filter 丢弃；inline `__IsNonwritableInCurrentImage` 按 06 `EhEmitPlan` 可忽略；`__except1/2` **不是** filter，其生成/保弃/route 由 06 per-owner 表 + 09/11 route 决定（A17：M1 默认不生成数学错误 helper，直接到达则 trap/terminate；M2/其它按 06/11 保留），03 不自行保留或删除。`__XcptFilter` 按 A17 的 route（11 T(full)+09 FP 码表+06 消费；Stage0 不生成/不入正常路径）；`___set_fpsr_sse2` 由 11/09 route 决定。06 `EhEmitPlan` 给「保留/丢弃」区块清单；被丢弃区块若有正常入边 ⇒ 生成期错误。`_sprintf_s`/`_printf` 已定 T（A35/D14）：调用点 guest `arg_area`/guest `va_list`，不调用 `FormatService`；`_printf` 的 SEH4/正常帧按 06 `EhEmitPlan`/per-owner 保留（不改 R/F）。
5. **启动 `exception_ptr`**：按 08/11 的 `StartupExceptionPtrRoute`（默认 Keep）以及 06/08 方案保留或 stub；`_InitBadAllocException`/`__ExceptionPtr`/`_CopyException`/`_CallCopyCtor`/atexit 正常路径；其失败 throw → terminate；不读 PTD/current_exception。03 只生成普通函数/调用。
6. **生成属性（A30 / 12 B8）**：Stage 0 的普通生成 TU 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`），不生成 guest landing pad/catch/cleanup；**仅显式 S0-6B 的单函数/TU 子配置**可保留最小 host try（03 按 06 override 生成该子配置的形状，不把它冒充普通 Stage 0）；完整集/可传播 guest 异常的生成函数**不得 `-fno-exceptions`**（需 host unwind/异常表）；03 不自行决定编译 flags，按 12 Mode/06 形状生成。`noexcept` 只按 06/12 规则放在 Stage0/不传播边界，不能放在可能传播 guest 异常的完整集边界。

**完整集（仅接口）**：06 提供 try 区范围、landing pad/cleanup/funclet、catch 类型匹配、对象 copy/dtor；03 提供：
- 按 `EhEmitPlan` 把 try/catch/cleanup 区块生成 host `try`/`catch`/清理块（或 06 指定的 landing pad 形态）；
- 保留状态槽/帧槽访问（供 06 的状态恢复）；
- 保证生成 shape 不违反宿主 `goto`/EH 限制；
- 不生成 guest `fs:[0]` 链/`___CxxFrameHandler3` 运行时/SEH 派发/`RtlUnwind`；
- 不把 host 异常误接进 guest（06/07 的边界）。
**03 不设计完整 EH 语义**；Stage 0 与完整集在生成的差异必须显式列在清单/文档。

### 3.12 编译器可见的形状与两端

**生成源约束**（12 编译参数仍可加，但不得改变下列 guest 语义）：

- 纯 C++ 核心/固定宽度整数；无平台 intrinsics、无 host `long double`、无无符号/signed 溢出 UB、无未初始化读、无严格别名/对象生命周期违规、无 C 可变参数 `...` 用于 guest varargs、无 VLA/host alloca/`setjmp`/`longjmp`。
- guest 内存只经 `mem::*` helper；生成源不取 guest 的 host 指针、不把 `g32` 当 host 指针解引用；helper 接受 `g32` 与宿主局部值/缓冲区（如 `rd128` 的本地 16 B 缓冲）。
- 生成函数使用 host 默认调用约定；不手写 x64/arm64 ABI 关键字/寄存器变量；host 编译器负责 host ABI/栈帧/调用保存。02 的 `GuestAbi`/`HostTypeSpec` 在两端由 host 编译器正确 lowering（float/double 返回、64 位返回、sret/聚合/varargs 的特殊 lowering 归 02）。
- 不把 host 标准库对象/容器/分配器/字符串/线程作为 guest 对象；guest 堆/对象在 04/11/08；C++ 异常对象由 06；生成源不把 host 指针/`size_t` 写进 guest 结构。
- **RTTI/exception_ptr（M19）**：生成源不发射宿主 `typeid`/`dynamic_cast`/宿主 RTTI 类型匹配；guest RTTI 函数按 11 route T/R，RTTI/ThrowInfo/TypeDescriptor/exception_ptr 数据不是函数入口；`push imm` 类型实参只是 `g32` 数据；类型匹配/CTA/HT 语义归 06/08。03 不把 RTTI 数据当函数目标或函数表入口。
- 生成源不假设 host 与 guest 的位宽/对齐/字节序相同：只通过 `g8..g64` 与 helper；host 页/栈/信号差异在 05/07。
- **两端差异隔离**：win x64/macOS arm64 的差异只在 helper 实现/平台编译/06/07 运行时；生成源同一份。SSE/MMX 用 09 的中性 helper；FMA/舍入/`-ffp-contract` 等交 12/09（按 L6 覆盖生成 TU **和** helper/runtime 编译单元）；x87 80 位/PC=64 偏差登记见 09。
- **host-varargs**：生成源直接写 host C++ `...` 调用（`wsprintfA` 等），host ABI 差异由宿主编译器/10/11 实现承担；03 不生成 per-arity wrapper/平台条件代码；10/11 用 host `va_list` 读 `u32` 槽并重建（A7）。
- **host C++ EH 编译合同（A30 / 12 B8）**：普通 Stage0 生成 TU 关闭 host C++ EH（`-fno-exceptions`/不传 `/EH*`），无 guest landing pad/catch/cleanup；S0-6B 的唯一窄 host try 是显式单函数/TU 子配置并由清单标记；Full/可传播 guest 异常的生成函数不得 `-fno-exceptions`；03 不自行改编译 flags。
- 生成源要允许 12 的 LTO/分片优化：函数定义可被外部表引用；helper 调用语义不被 inline 破坏；不得依赖生成 TU 内的静态初始化顺序（guest 初始化由 01/11 执行）。
- **生成物不变量**：生成源不得含以 guest 函数/调用点 EA 为条件选择 ABI、arity、FP 宽度或行为的代码（除诊断/外部契约）；身份只允许来自外部契约表项（10/11 catalog）、模块根/函数表、`T4Approval`、诊断 site EA（§3.1.1）。


### 3.13 生成物、清单与可编译性检查

- 生成器先自检（§6），再编译；失败必须报告**哪个 guest 函数/EA/形态/原因**。生成的源应带 guest EA/函数/块注释，便于宿主调试/反汇编定位；不依赖 `.c` 文本。
- 清单至少包含：模块标识/哈希、函数 EA/名字/ABI 变体（`GuestAbi`/`AbiId`）、块/指令数、指令角色/helper 表计数、frame 范围/物化槽、`AbiFacts` 摘要（含 `stack_base_model`/`frame_unknown`）、`FaultSiteDesc` 表/`state_thunk_id`/host PC→guest EA 映射源、EH 模式与保留区块、11 route 消费摘要、trap 名单、flags 活性异常、生成文件列表。具体 schema/落点交 12。
- **Stage 0 vs 完整集** 的生成清单字段必须显式区分（如 `eh_mode = stage0|full`、`cleanup_regions`、`terminate_stubs`、S0-6B 子配置标记、`state_thunk` 生成情况）；禁止把 Stage 0 产物标成完整 EH。`mode`/`eh_mode` 与 12 的配置一致；host PC 表的最终地址由 12 从生成/链接产物补齐，03 提供符号/行/EA 映射源。

## 4. 数据模型与跨模块接口

### 4.1 内部数据结构（建议；最终命名由实现定）

**ABI 术语（A7/H4）**：02 的 canonical 类型是 `GuestAbi`/`AbiId`/`GuestParam`/`ReturnDesc`/`CallSiteAbi`/`HostTypeSpec`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`；03 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 只是**生成期内部计划**（`AbiVariantId` 并入/别名到 `AbiId`），不是跨模块提供项。`FunctionAbi` 不再使用，统一 `GuestAbi`。

**生成器输入边界（用户补充；与 §3.1.1 同源）**：生成阶段只消费 02 的通用 ABI facts/函数表/**Codegen facts**、10/11 外部契约/catalog/manifest、01 模块根/函数表数据和显式批准清单；不得按函数名/EA 选择 ABI、arity、FP 宽度或行为。允许的 identity-aware：外部 import/export/shim/CRT 契约（10/11 `ShimCatalog`/`CrtManifest`）、模块根/函数表（01/02 通用输出）、`T4Approval` 等显式批准/覆盖、诊断/日志 site EA。`sub_4D3DA0`/`wsprintfA` 是例子/数据来源，不是生成器条件。

```cpp
enum class InsnRole : uint8_t { Direct, Helper, State, Structural, Abort };
enum class RegionKind : uint8_t { Normal, Handler, Cleanup, Filter, Padding, NotCode };
enum class HelperGroup : uint8_t {
  None, Mem, Atomic, String, Frame, Fp, Packed, Sse, Sys, Trap, Eh, Dispatch, Crt, Rtti, Shim
};

struct GInsn {
  uint32_t ea; uint8_t len;
  x86::Op op; x86::Operand ops[3];           // 归一化操作数（来自解码器）
  uint8_t rep; bool lock; uint8_t opsz;       // 前缀/宽度
  InsnRole role; HelperGroup group; HelperId helper;
  // 结构注解：所属簇、是否已由结构/lowering 消费、目标类别等
};

struct GBlock {
  uint32_t ea;
  vector<GInsn> insns;                        // 或索引到 GFunction 平面
  vector<Edge> succ;                          // 静态块边；动态边不在此
  bool reachable; FlagsReadSet flags_in;      // 活性结果（按位）
};

// ---- A5：02 消费的 AbiFacts（字段按 02 §2.4.2；嵌套类型/名字以 02/03 冻结为准）----
struct AbiFacts {
  RegSet entry_live_in;                        // 入口读前未写的 GPR（含 width/子寄存器）/ST0/XMM
  vector<SavedRestored> saved_restored;        // callee-saved 及保存点
  StackBaseModel stack_base_model;             // EBP/ESP/FPO/fuzzy-sp/EH prologue；第一栈参数基准
  bool frame_unknown;                          // 显式未知（不猜帧基址）
  vector<StackArgRead> stack_arg_reads;        // 地址/宽度/读前写/byval 复制/对象字段区分
  vector<g32> arg_address_taken;               // 被取地址的栈参数/参数区
  vector<NormalReturn> normal_returns;         // 正常返回点（排除 handler/chunk/funclet）；
                                               //   ret_imm、尾跳目标、返回输出定义来源、ret vs 尾跳
  RegSet exit_writes;                          // 正常返回路径写的位置
  vector<g32> tail_targets;                    // 纯尾跳/带 setup 壳
  struct CallSiteFact {
    g32 ea; g32 callee_ea; vector<g32> targets; bool in_eh_funclet;
    vector<ProvidedLocation> provided_locations; u32 provided_stack_bytes;
    vector<StackOp> stack_ops;
    vector<ReturnConsumed> return_consumed_locations; bool is_varargs_call; u32 extra_stack_words;
  };
  vector<CallSiteFact> call_sites;             // 调用点 EA/目标/参数位置/栈操作/返回使用/EH 内标志
  vector<ByvalCopyShape> byval_copy_shape;     // rep movs/memcpy 复制的源范围/字节数
  vector<FrameLocalAlias> frame_local_aliases; // 局部/参数槽取址/out 传递（sret 候选）
  EhRegions eh_region;                         // 正常 body/chunk/funclet/handler 范围
  vector<FlagsCrossCall> flags_cross_call;     // 仅 helper 内部诊断，不进业务 ABI
  RegSet address_taken;                        // 取址集合
  vector<FunctionPointerUse> function_pointer_uses; // 函数地址用途（若 03 已做）
};

// ---- A33：02 的 T4 例外审批（03 只读/校验，不自行批准；默认空）----
using T4ApprovalId = uint32_t;
struct T4Approval {
  T4ApprovalId id;         // 清单项 id；CallPlan.t4_approval 引用
  g32 site_ea;             // 被批准的调用点
  g32 function_ea;
  string owner;            // 02/10/11/12 的责任 owner
  string reason;
  string evidence;
  AbiId abi_id;            // 该站点使用的 ABI
};

// ---- A5：07 消费的故障站点/状态（07 §4.1/§4.5；字段与质量标签以 07 为准）----
using FaultSiteId  = uint32_t;  // 07 FaultSiteInfo.site_id 与 FaultSiteDesc.site_id 共用
using StateThunkId = uint32_t;  // 0 = 无 thunk；每站点函数 id

struct FaultSiteDesc {       // 03 生成期表；FaultSiteId/site_id 与 07 FaultSiteInfo 对齐
  FaultSiteId site_id;       // 稳定 site id（07 按它调用 state_thunk）
  uint32_t guest_instr_ea;   // 逐指令 guest EA
  uint8_t op_kind;           // Memory / Divide / Int3 / Illegal / FpRaise / …（07 值域）
  uint8_t access;            // read/write/execute/unknown
  uint8_t access_size;
  uint8_t state_fields;      // bitmask：哪些 GuestStateSnapshot 字段有精确值
  StateThunkId state_thunk_id; // 0 = 无（近似/Unknown）；Full 由 03 生成
};
// 07 FaultSiteInfo 以同一 site_id 关联/携带 state_fields、state_thunk_id（字段以 07 修订为准）；
// 03 只引用 FaultRecord/FaultSiteDesc，不复制 07 的 FaultClass 或 04 的 FaultAccessClass
// （04 的页/访问分类为 FaultAccessClass；FaultClass 归 07）。
struct GuestStateSnapshot {  // 07 §4.1；03 的 state_thunk 在正常 C++ 上下文填
  g32 eax, ecx, edx, ebx, esp, ebp, esi, edi;
  g32 eip, eflags;
  g32 cs, ds, es, fs, gs, ss;
  g32 valid_mask;             // 位图；Unknown 字段填 0
};
struct StateThunkDesc {       // 03 生成/调度器的清单；Full 才有实体
  StateThunkId id; FaultSiteId site_id; g32 fn_ea; g32 guest_instr_ea;
  uint8_t state_fields; string host_symbol; // 每站点 thunk 的生成符号
};
// 映射：FaultSiteDesc.state_thunk_id == StateThunkDesc.id；StateThunkDesc.site_id == FaultSiteDesc.site_id。
// ---- P5：统一调用约定（07 只按 site_id 调用；03 生成调度器/每站点函数）----
// 公共入口（namespace 由 03/07/12 公共头固定；canonical 名 state_thunk）：
void state_thunk(FaultSiteId site_id, GuestStateSnapshot* out); // 07 的唯一调用入口
// 每站点内部函数由 dispatcher 调，不导出给 07：
//   void lift_site_thunk_<StateThunkId>(FaultSiteId site_id, GuestStateSnapshot* out);
// 语义：按 site_id 查 FaultSiteDesc/StateThunkDesc，调对应每站点 thunk。
// 所有签名第一参 site_id、第二参 GuestStateSnapshot*；调度器只做 id→函数/表分派并在正常
// C++ 上下文调用（不得在信号/VEH handler 内调用）。Stage0 可按 Mode 不生成调度器/每站点
// thunk（StateThunkDesc 为空、state_thunk_id=0，类型/接口保留）；Full 必须有调度器，且
// state_fields/质量按 07 要求；07 不直接调每站点内部函数。
struct HostPcMapSource {      // 03 输出的映射源（给 12 补齐最终 host PC；07 消费最终表）
  string fn_symbol; g32 guest_fn_ea; g32 guest_insn_ea_lo, guest_insn_ea_hi;
  uint32_t site_id;            // 0 = 无 site
};
struct HostPcRange {         // 12 从生成物/link map 填的最终表项；07 按 host PC 查
  uintptr_t host_pc_lo, host_pc_hi; g32 guest_fn_ea; g32 guest_insn_ea_lo, guest_insn_ea_hi;
  uint32_t site_id;
};

struct GFunction {
  uint32_t ea; string name; FunctionKind kind; // normal / stub / replaced / handler-parent?
  GuestAbi abi;                                // 02 canonical；不是 FunctionAbi
  vector<GBlock> blocks;
  vector<GRegion> regions;                     // Normal/Cleanup/Handler/...; 06 EhEmitPlan
  FramePlan frame;                             // 05
  EhEmitPlan eh;                               // 06（Stage 0 / full）
  vector<CallSiteAbi> calls;                   // 02 的 CallSiteAbi；03 的 CallPlan 派生
  AbiFacts facts;                              // A5：给 02（§4.1 上方）
  vector<FaultSiteDesc> fault_sites;           // A5：给 07；Full 含 state_thunk_id
  vector<StateThunkDesc> state_thunks;         // A5：Full 生成；Stage0 可空但接口保留
};

struct GenFailure {
  Phase phase; uint32_t fn_ea; uint32_t insn_ea;
  DiagCode code; string detail; string hint;
};
```

模块级：`GModule { pe_hash, functions, abi_facts, fault_sites, state_thunks, host_pc_map_source, t4_approvals, entries, replaced_functions, helper_decls, failures }`。`t4_approvals` 是 02 的批准清单的 03 侧只读视图（默认空）；共享 IR 只读；02 消费 `AbiFacts`，05 提供 `FramePlan` 作为 `stack_base_model` 输入，06/07 消费区块/故障信息，12 补齐 host PC 表；不得回写（除 interface 字段）。

### 4.2 Helper 清单（03 发射；实现方如下）

| 组 | helper 形状示例 | 实现/提供方 | 说明 |
|---|---|---|---|
| 访存 | `mem::rd8/16/32/64`、`wr*`、`rd128/wr128`、`volRd*/volWr*`、`copy/move/fill/compare`（A26）；Full 的 checked 变体按 04 Mode | 04（+12 构建） | 03 只调用；对 fault/UB/对齐负责；Full 默认显式检查、Stage0 可 trap/terminate（A19） |
| 原子 | `mem::atomicAdd`、`atomicXchg`、`atomicCmpxchg32/64`、`fence`；04 还需补 `atomicOr/atomicAnd` 等（M1） | 04 | 返回 old 或 bool+expected 引用；flags 由 03 按 SDM 算；真线程下真实原子 |
| 帧/栈 | `frame_base()`、`frame_alloca(size, align)`、`frame_restore(mark)`、`frame_materialize_arg/...` | 05 | 主方案 host 栈 arena；fallback 显式物化；`FramePlan` 也是 `AbiFacts.stack_base_model` 输入 |
| flags 物化 | `parity8`、`materialize_eflags`（只有当 `pushfd`/`sahf` 等需要） | 03 runtime 同行（可由 03 内联小公式） | 算术位公式在生成源内联；不建全局 EFLAGS |
| x87/FP | 09 的 `fp_to_i32_trunc`/`fp_to_i64_trunc`/`fp_to_i32_near`/`fp_to_i64_near`、`x87_cmp`、`fp_x87_sin/cos/...`、`x87_state_*`（M2 才用） | 09（+11 替换） | M1 默认值级 double；47 簇→09 helper；名字以 09 §4.2 为准 |
| SSE/MMX | `lift_rt::packed_*`、`sse_*`、`mxcsr_*` | 09 | 平台无关声明；平台实现 per 12/09 |
| 系统 | `cpu_id()`, `rdtsc()`, `pause()` | 01/12（CPU 语义）/09 | guest 可见值策略 |
| 陷阱/终止 | 03 local wrapper `trap_site(site_id)`/`terminate_site(site_id)` → 07 `fault_bridge_raise`/`terminate_guest_fault`；06 的 `__CxxThrowException` Stage0 terminate | 07/06（Stage 0 最小/完整） | 不静默；退出码/日志由 12；03 不自造平行 trap API |
| 故障站点/状态 | `FaultSiteDesc`（`FaultSiteId site_id`）/`GuestStateSnapshot`/`StateThunkDesc`/`state_thunk(FaultSiteId, GuestStateSnapshot*)`/`HostPcRange` | 03 生成（dispatcher/每站点 thunk/site 表/映射源）；07 按 site_id 消费；05 提供栈界/派生 SP；12 补最终 host PC | Full 精确；Stage0 可按 Mode 设 `state_thunk_id=0`、不生成 dispatcher/thunk，类型/接口保留（A5/P5）；07 的 `FaultSiteInfo.site_id`/`state_fields`/`state_thunk_id` 与此对齐 |
| 调度/函数表 | 02 的 `GuestCallFrame`/`GuestRetBuf`/`InvokerFn`（仅已批准 T4）；typed trampoline（T2/T3）；`T4Approval` 清单；`host-varargs` 入口；T1 静态 IAT 直接绑定 | 02（+07 miss/trap） | 03 不 cast `void*`；T4 仅批准站点；T2/T3 不匹配不降级 T4；host-varargs 不可套固定 `InvokerFn`（A33/A7）；**T1 IAT 直接 host call、无 IAT load/lookup_fn32/invoker 链**；合成值/函数表仅按需（A33/IAT 用户补充）；miss→07 trap |
| EH | 完整集 landing pad/cleanup 调用的 host 入口；Stage 0 终止桩 | 06/07 | 03 不实现语义；按 `EhEmitPlan` |
| CRT/STL/RTTI/shim | 11 的 `CrtManifest`/`CrtEntry`/`CrtCallRequirement` route、`host-varargs` 标记；10 shim catalog（`wsprintfA` 68 点）；09 `MathEntry`；08/10/11 入口 | 08/09/10/11 | 03 按 route T/R/F/S/Abort 发 body/host call/终止桩，不复制 route 表（A31）；host-varargs 仅 host-owned 入口（A7）；`_sprintf_s`/`_printf` 已定 T（A35/D14）走 guest `arg_area`，不调用 FormatService |

**命名/调用约定**：helper 统一按 04 的 `mem::*`、09 的 `lift_rt::*`（`fp_*`/`x87_*`/`packed_*`/`sse_*`/`mxcsr_*`）命名，固定非重载符号（最终名字以 04/05/07/09/12 为准）；参数/返回只用固定宽度标量/值结构/`g32` handle 及宿主局部值/缓冲区/引用（如 `rd128` 的本地 16 B 缓冲、`expected` 引用），不把 guest 地址变成 host 指针解引用。调用约定用宿主默认 C++ 约定并由 12 固定（生成源与 helper 共用声明头）。Stage 0 的 helper 不抛 host 异常；“可抛/可恢复”只由 06 的完整 EH 接口定义。生成 guest 函数的符号/ABI 变体前缀由 02/12 定。trap/terminate 的生成调用若不在 07 直接 API 形态上，统一走 03 local wrapper 并只转 `FaultRecord` 到 07（不新建平行 API/枚举）。

### 4.3 接口（谁提供 / 谁消费）

| 提供方 | 给 03 的内容 | 03 给回 | 状态 |
|---|---|---|---|
| 01 | 模块/入口集合、CPU 特性/CPUID 值（消费 09 的 `CpuFeature`）、动态模块范围、TEB/TLS/FLS 映射接口、**IAT 绑定/合成 `guest_fn32` 物化策略** | Pass A 的函数/指令/目标信息；T1 两形态 IAT 站点/折叠需求 | CPUID 值 owner 09；IAT 绑定/写入由 01/02 按需；03 不改写 IAT |
| 02 | 函数表、`GuestAbi`/`AbiId`/`GuestParam`/`ReturnDesc`/`CallSiteAbi`/`HostTypeSpec`/`Cleanup`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`、T0–T5 分类（含 T1 两形态 IAT）、`T4Approval` 清单（默认空）、**通用 Codegen facts**（函数/调用点/栈/CFG 分析输出）、多签名单、间接解析、flags 注释、`host-varargs` 函数表标记 | Pass A 指令/CFG/可达目标；**`AbiFacts`（§4.1）**；helper 站点；`t4_unapproved`/host-varargs 映射问题；T1 折叠/合成值需求 | **主要依赖**；A5/A7/A33；03 的 `CallPlan` 是内部计划（§3.8） |
| 04 | `mem::*`/原子/bulk/volatile helper、fault 分类、`MemCheck`/Mode 策略 | 访存宽度/float 落盘/原子站点/`FaultSiteDesc`/检查 helper 需求 | A19/A26；04 需补 atomicOr/And、vol8/16、rep 方向入口（M1） |
| 05 | `FramePlan`/帧 handle/动态栈/对齐/物化/平台栈策略 | 帧槽访问/EBP/ESP 偏移/alloca 站点；`stack_base_model` 输入 | **主要依赖**；`stack_base_model` 由 03 帧分析 + 05 FramePlan 产生（A5） |
| 06 | `EhEmitPlan`/prologue 规格（Stage 0 保/弃、cleanup、full EH landing pad/funclet、`NormalExitSpecial` override、throw 语义） | 区块/指令/帧槽/状态写访问、终止桩调用点、帧 shape | 03 生成 frame shape；06 语义/保弃/route（L4）；A12/A17 |
| 07 | `FaultRecord`/`FaultSiteInfo`/`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk(FaultSiteId, GuestStateSnapshot*)`、`fault_bridge_raise`/`terminate_guest_fault`/`guest_unhandled`、`int 3`/除零/越界语义 | `FaultSiteDesc`/site 表、`StateThunkDesc`、`state_thunk` 调度器/每站点 thunk、host PC 映射源、trap 站点 | A5/P5；Full 精确，Stage0 可省略 dispatcher/thunk；03 只做 local wrapper（A7）；03 不复制 `FaultClass`/`FaultAccessClass` |
| 08 | RTTI/exception_ptr 替换或翻译接口、route | 正常调用/数据引用；RTTI 数据不作函数入口 | 03 不发射 host RTTI/typeid/dynamic_cast（M19） |
| 09 | FP/x87/SSE/MMX helper 合同、`MathEntry`/`FpPlan`、M1/M2、47 簇语义、UB 策略、`IsProcessorFeaturePresent` 相关 | 簇/指令站点/所需 helper | **主要依赖**；A17；helper 名以 09 §4.2 为准 |
| 10 | shim 原型/回调/COM/动态目标、varargs 合同；`wsprintfA` 等 host-owned 入口声明为 host C++ 变参 `...`（68 点、arity 0–7、均 static direct/IAT）；其它 guest varargs 仍 `arg_area` | 调用点/站点的 ABI 需求；host-varargs 站点 68 点清单/arity；guest arg_area 站点清单 | A7/A33；host-varargs 不走 guest `arg_area`/guest `va_list` |
| 11 | `CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride`、`__CIsqrt`/`__ftol2*`/`__CI*` 等 route 与函数体；`CrtEntry` 的 `host-varargs` 标记（仅 10/11 host-owned R/F 入口，如 `wsprintfA`；T 走 guest `arg_area`）；`_sprintf_s`/`_printf` 已定 T（A35/D14） | 调用点/函数体需求/route 消费摘要；host-varargs vs guest-varargs 站点（guest=622，host-varargs=68） | **route 真源在 11**；03 不复制（A31）；`_sprintf_s`/`_printf` 走 guest `arg_area`/guest `va_list`，不调用 FormatService |
| 12 | `stage0 / full`、`CheckPolicy`（`Auto`/`Checked`/`Unchecked`；投影到 07 `FaultPolicy`，03 只接收投影）、`T-FP/T-EH`、编译目标/参数/分片/LTO/诊断出口码/平台 helper 库、link map；T4Approval 构建期门、host-varargs 生成头、**IAT 直接调用/合成值按需/IAT 写入校验** | 生成源/清单/自检读数、`AbiFacts`/`FaultSiteDesc`/`StateThunkDesc`/host PC 映射源、T4 未批准/ varargs 分类问题、IAT 直接调用形状/合成值需求 | 构建合同；A30/P5/A33；host PC 最终表由 12 补；12 发现未批准 T4 站点失败；校验 T1 IAT 无 lookup_fn32/invoker 链、无多余合成值 |

### 4.4 待其他模块确认（已按 A5/A7/A12/A17/A19/A26/A30/A31/A33 冻结的见括号）

1. **02（A5/A7/A33）**：确认消费 03 的 `AbiFacts`（字段按 02 §2.4.2；`stack_base_model` 由 03 帧分析+05 `FramePlan` 产生、`frame_unknown` 显式）；**确认通用 Codegen facts 的聚合/字段与 T3 兼容集合来源（不按函数名/AI 记忆）**；确认 `CallSiteAbi`/`GuestCallFrame`/`InvokerFn` 的具体字段映射与 `arg_area`/可选 `slot_count` 的形状；确认 sret/varargs/byval 的 host lowering 与 `ret n` 只作元数据；**确认 T0–T5 分类、`T4Approval` 清单字段/默认空、`host-varargs` 函数表标记、T1 两形态 IAT 折叠/合成值按需（01/02/12 对齐）**；`CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 是 03 内部 plan，不再是 02 提供项。
2. **02/11/09**：`__CIsqrt` 等跨函数 flags 链是整体替换还是 `HelperAnnotation.flags_contract` 注释；若注释，host 函数如何表达 flags 返回（不能改业务 ABI）；`__ftol2*`/`__CI*` 的替换签名与数据流（03 只按 `CrtManifest`/ABI 发调用）。
3. **04（A19/A26）**：`mem::*` 最终签名与 03 需要的补齐项（`atomicOr`/`atomicAnd`、`volRd/Wr8/16`、方向 `rep` 入口）；Full 默认显式检查的 checked helper 名称/返回形状、Stage0 的 trap/terminate 路线；`MemCheck`/`FaultRecord`/`FaultSink` 的最终接口（07 消费）；LTO/内联屏障。03 只发调用并携带 `FaultSiteDesc`。
4. **05（A5）**：host 栈在 arena 能否按 W1–W17 通过（尤其 win64）；fallback 的显式物化接口；稳定 `fh` 的获取；`FramePlan` 的 extent/对齐/入口参数物化；`__alloca_probe_16`/`_alloca_probe` 运行时 helper；GS cookie frame handle；host stack/fault 捕获交互；`FramePlan` 与 03 `stack_base_model`/`frame_unknown` 的迭代收敛。**若 05 选 fallback，§3.9 的物化槽/句柄仍是共同接口。**
5. **06（A12/A17/L4）**：确认 `EhEmitPlan` 的字段/命名与 prologue/epilogue 规格（本文按 06 §4.1/§5 使用）；Stage 0 的区块保/弃清单（尤其 27/38 的 cleanup 和 `___tmainCRTStartup`）；`NormalExitSpecial` override 的唯一数据形状（`call_ea=0x4123C4`+owner+disposition）与 11 `CrtCallOverride` 的映射；`__CxxThrowException` 函数体桩签名/终止日志；state 槽保留；S0-6A/B 仍由 06/用户裁（03 只消费）；完整集 landing pad/函数属性/块结构；`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` 的 per-owner route 以 06/09/11 表为准；`_printf`（T，A35/D14）的 SEH4/正常帧由 06 `EhEmitPlan` 保留。**展开主责已定：03 生成帧 shape、06 语义/保弃/route，不再开放。**
6. **07（A5/A7/P5）**：`FaultSiteDesc.op_kind` 值域、`GuestStateSnapshot` 字段/`state_fields` 质量、**07 的 `FaultSiteDesc`/`FaultSiteInfo` 使用同一 `FaultSiteId site_id`，并与 03 的 `state_fields`/`state_thunk_id` 对齐**、**`state_thunk(FaultSiteId, GuestStateSnapshot*)` 调度器/每站点 thunk** 的最终符号与 host PC→guest EA 表 schema（03 出调度器/映射源/12 补 host 地址/07 按 site_id 消费）；`FaultPolicy` 由 07 定义、03 只引用/投影（Mode/CheckPolicy→FaultPolicy 见 §5.4）；`FaultClass` 归 07、04 的页/访问分类为 `FaultAccessClass`，03 只引用 `FaultRecord`/`FaultSiteDesc`、不复制分类类型；`int 3`（真实 1 条）/除零/商溢出/栈探针越界的语义；Stage 0 两端 fault 捕获与 `terminate_guest_fault`；Full exact 字段的 P0-1 验证；03 local wrapper `trap_site`/`terminate_site` 与 07 `fault_bridge_raise`/`terminate_guest_fault` 的映射。**不再向 07 要 `guest_trap`/`guest_terminate` 平行 API。** 03 不引用搜索/descriptor 接口；若后续需要，统一 `guest_dispatch_search(view)`（06 生成描述符、07 驱动），03 只提供 frame shape/描述符的 03 侧部分；不引用 3 参 `call_filter`/`handler.pType`。
7. **08（M19）**：`___RTtypeid`/`___RTDynamicCast`/`type_info::operator==` 的 T/R route 与数据引用；RTTI/TypeDescriptor/ThrowInfo 数据不作函数入口；exception_ptr 启动对象模型（`StartupExceptionPtrRoute`）；03 不发射 host RTTI/typeid/dynamic_cast；类型匹配/CTA/HT 归 06/08。
8. **09（A17）**：FP 模型 M1/M2 最终裁决；`lift_rt::fp_*`/`x87_*`/`packed_*`/`mxcsr_*` 最终 helper 名与值表示；47 簇、3 nearest、`__ftol2*` 的 helper 合同；`MathEntry`/`FpPlan`/`FpRoute` 与 11 `CrtRoute` 的映射；`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` route；`REAL4` 落盘、NaN/UB、`IsProcessorFeaturePresent(10)`；03 只按 route/09 合同发调用，不保留或删除数学错误 helper。
9. **10（A7/A33）**：shim 调用/回调/COM/动态目标的 ABI 与句柄；**`wsprintfA` 的目标身份来自 10 `ShimCatalog`/import 契约；host-owned 入口用 host C++ 变参 `...`**（68 点、arity 0–7、均 static direct/IAT 是诊断事实；每点 vararg 槽数由通用栈/CFG 分析产生，生成调用把 guest 4 字节槽作为 host `u32`）；其它 guest varargs 仍 `arg_area`；回调 guest 的栈/异常边界；不把宿主地址当 guest handle。
10. **11（A31、A12、A7/A33、A35）**：`CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 与 02 `GuestAbi`/`CallSiteAbi` 的映射；**`CrtEntry` 的 `host-varargs` 标记**（仅 10/11 host-owned R/F 入口，如 `wsprintfA`；T 仍 guest `arg_area`/`va_list`）；**`_sprintf_s`/`_printf` 已定 T（A35/D14），走 guest `arg_area`/guest `va_list`、不调用 `FormatService`**；`__CxxThrowException`/`__CxxFrameHandler3`/`__CIsqrt`/`__ftol2*`/`__CI*`/`_memcpy`/`_memmove`/`_memset`/`__security_check_cookie`/`___report_gsfailure`/`_set_se_translator`/`_InitBadAllocException`/`__ExceptionPtr`/`__ArrayUnwind` 等 route/函数体；`CrtEntry.host_signature` 与 02 一致；`CrtCallOverride` 引用 06 `NormalExitSpecial`；**route 真源在 11，03 不复制**。
11. **12（A30、A5、P5、A33、IAT）**：生成文件/分片/清单 schema（含 `AbiFacts`/`FaultSiteDesc`/`StateThunkDesc`/`state_thunk`/host PC 源/route 消费摘要、`T4Approval` 与 host-varargs 生成头/清单）；**T4Approval 构建期门（未批准 T4 站点失败/报告）**；**T1 IAT 直接调用校验（无 `lookup_fn32`/IAT load/invoker 链；合成 `guest_fn32`/IAT 写入仅数据读/取址/未知间接需要；7 个 `wsprintfA` IAT 点是样例）**；`stage0 / full`、`eh_mode`、`T-FP/T-EH/T-SOURCE`；**`CheckPolicy`（12）→ 07 `FaultPolicy` 投影**（Stage0 `Unchecked`/`Stage0_Terminate`；Full `Checked`/07 完整桥值，最终名以 07 定义为准；03 只接收投影，不定义 `FaultPolicy`）；Stage0 生成 TU 关闭 host C++ EH（B8）；S0-6B 显式子配置；Full 可传播异常函数不得 `-fno-exceptions`；LTO/helper 屏障/符号可见性；生成源/头文件落点；诊断出口码/`--emit-manifest`；host PC 最终表由 link map/line 表补齐；两端编译/运行验证。

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期错误（响亮 abort；非零退出；带 EA/函数/原因）

| 码（建议） | 触发 | 例 / 证据 |
|---|---|---|
| `decode_error` | 可达字节解码失败 | collapsed `_memcpy`/`_memcpy_0` 未解码字节（`instruction-census.md` §1.1.4）若可达且未替换 |
| `op_unclassified` | 解码成功但闭世界分类表无角色 | 新助记符 / 表漏项 |
| `form_unsupported` | 角色明确但形态未实现 | 未知 x87/SSE 子语义、80 位 x87 内存（未交 09/11）、异常宽度的 `div` 等 |
| `struct_unrecognized` | 疑似 prologue/EH/SEH/fuzzy-sp/probe/cookie 形态不匹配 | `fs:0` 残留、`and esp` 非模板、prologue 目标但参数缺 |
| `esp_unsupported` | 结构处理后仍有未识别的 ESP/EBP 写/取址 | 动态 ESP 无法静态跟踪、`mov esp,[mem]`（未交 06/11） |
| `frame_plan_missing` | 被取址/被 handler 引用的槽无 FramePlan | 05 未给 extent/物化槽/句柄 |
| `abi_missing` | 无 02 `GuestAbi`/`AbiId`/`CallSiteAbi`；`CallPlan` 内部计划与 ABI 事实矛盾；参数/返回类无法 lower | 多签名/未发现目标/未知 varargs；03 不猜 ABI |
| `flags_undefined_use` | SDM undefined 位被 live 使用；跨函数 flags 无注释 | `mul` 后 `setcc` 等 |
| `flags_cross_function` | 业务函数入口/返回/helper 边界有 live flags 且无注释 | `__CIsqrt` 链若未替换且无 helper 注释 |
| `df_violation` | 函数入口/调用边界/返回时 DF 非 0（ABI 违反）或 `std` 跨调用未识别 | `_strrchr` 等若翻译且返回时 DF 非 0 |
| `undef_value_use` | SSA 局部确定赋值分析失败 | guest 未初始化读取；不引入 host UB |
| `helper_missing` | 需要 helper 但 04/09/11/12 未提供原型/实现 | 原子/SSE/字符串/x87 helper 缺；04 待补 `mem::atomicOr/And`、vol8/16、rep 方向入口 |
| `fault_site_missing` | Full 下可能 fault 的指令/helper 无 `FaultSiteDesc`/`site_id` | A5；07 要求 `guest_instr_ea`/方向/大小/质量 |
| `state_thunk_missing` | Full 下 site 声明精确字段但无 `state_thunk` 或质量 bitmask 不完整 | A5；Stage0 可按 Mode 省略，Full 不得静默近似 |
| `crt_route_missing` | 11 `CrtManifest`/`CrtEntry` 未覆盖目标/调用点，或 route 与 02 ABI 矛盾 | A31；03 不自行补 route |
| `t4_unapproved` | 02 `rclass=T4` 但站点不在 `T4Approval`（默认空） | A33；03 不生成 T4、不自动从 T2/T3 降级；12 也 fail/report |
| `host_varargs_unsupported` | host-varargs 入口被非 T1 direct/IAT 调用、缺 10/11 host 声明，或试图套固定 `InvokerFn` | A7/A33；03 不造 per-arity wrapper/frame；按 02/10 新接口或 T5/trap/abort |
| `prohibited_ea_abi_branch` | 生成器/生成代码以 guest 函数/调用点 EA（或函数名）为条件选择 ABI、arity、FP 宽度或行为（诊断/外部契约除外） | 用户补充；生成期拒绝；身份只允许 10/11 catalog/manifest 表项、模块根/函数表、`T4Approval`、诊断 site EA |
| `host_varargs_arity_hardcoded` | host-varargs 调用点的 vararg 槽数未由通用栈/CFG 分析产生，而硬编码 68 点/arity 分布 | A7/A33；68 点/arity 分布是诊断事实，不是生成器表 |
| `iat_direct_not_folded` | T1 静态 IAT 调用点（`call [IAT]` 或已证明的 `mov reg,[IAT]; call reg`）生成 IAT load/`lookup_fn32`/invoker 链，或把合成 `guest_fn32` 当调用中转 | 用户补充；应直接 host 调用；12 也校验 |
| `varargs_class_mismatch` | 把 `_sprintf_s`/`_printf`（已定 T）当 host-varargs 或调用 `FormatService`，或把 622 guest varargs 混算进 host-varargs 68 | A35/D14；guest arg_area/guest va_list；host-varargs 仅 10/11 host-owned |
| `iat_unneeded_materialization` | 全部 IAT 使用已静态折叠且无 guest 数据读/取址/未知间接，仍物化合成 `guest_fn32`/IAT 写入 | 用户补充；01/02 按需；03 不改写 IAT |
| `target_unresolved` | 函数内静态跳转目标不是本函数块；调用目标不是 02 函数入口 | 中段跳转、数据区目标 |
| `eh_emit_plan_mismatch` | 06 `EhEmitPlan` 保/弃区块与正常入边/函数入口矛盾；cleanup 被丢但有正常引用 | Stage 0 误删 33 个 cleanup |
| `layout_mismatch` | 函数入口/帧/参数布局与 02/05 不一致 | `ret n` 与 ABI 栈参字节、varargs 首槽不一致 |
| `trap_unreachable` | 无可达 `int3` 等 trap 接口（生成策略缺失） | 配置错误，不是 guest 特性 |

**处理原则**：生成期错误不尝试「跳过这个函数」或「按旧机制回退」；一个错误即整个生成失败（或按 12 的模块级失败策略，但必须显式、可定位）。诊断必须含：阶段、模块/PE、函数 EA/名、指令 EA、mnemonic（若可）、结构/簇、原因/候选、相关报告锚（如已知）。**不要**把「未实现」变成 `no-op`、0 返回、跳过、解释器回退、host 重实现。

### 5.2 运行期 trap（生成代码显式路径 / 07 接口；A5/A7）

| 情况 | 生成形状 | 语义 |
|---|---|---|
| 函数表/ABI 变体 miss | 03 local wrapper `lift_rt::trap_site(<site_id>, ...)` → 07 `fault_bridge_raise(FaultRecord)`（Full）/ `terminate_guest_fault`（Stage0） | 未知目标/中段地址/变体不符；不猜；`FaultOrigin` 由 07 的 `FaultRecord` 承载 |
| T2/T3 expected ABI 不匹配（无 T4） | T3 typed trampoline 校验失败 → trap/abort；无 expected ABI → T5/trap/abort；**不生成 T4** | A33；03 不在生成期/运行期自动转 T4 |
| T4 站点未批准 | 生成期 `t4_unapproved`（不是运行期 fallback）；不生成 frame/invoker | A33；`T4Approval` 默认空；12 构建期也拦截 |
| host-varargs 间接/缺声明 | T5/trap/abort 或 `host_varargs_unsupported`；不套固定 `InvokerFn` | A7/A33；`wsprintfA` 68 点均 T1 direct/IAT |
| 跳转表 miss | 同上 local wrapper + `FaultSiteDesc` | 目标不在静态集合 |
| 可达 `int 3`（`0x4EF312`） | `trap_site`（`op_kind=Int3`/`FaultOrigin::GuestBreakpoint` 或 07 约定） | Stage 0 terminate；完整集 07 决定 |
| 除零/商溢出 | helper 内显式检查 → `FaultRecord`/07 | guest #DE；不依赖 host 除零 |
| 内存 fault/检查失败 | 04 checked helper（Full default）→ `FaultRecord`/07；Stage0 helper 可 trap/terminate | Full 精确；Stage0 可关闭检查（A19） |
| 栈溢出/guard/动态 alloca 失败 | 05/07 | Stage 0 terminate；完整集按 07 |
| `__CxxThrowException`（Stage 0） | 06 的 terminate 桩；03 只发调用/生成桩体 | 记录类型/对象/EA；不类型匹配 |
| `RaiseException`/`RtlUnwind`/handler/filter 被正常调用（Stage 0） | 07 `terminate_guest_fault`（或 06 终止入口）；不进入 guest SEH 派发 | 不作为 guest SEH 派发 |
| 硬件 fault | 07 宿主捕获 → terminate（Stage 0）/桥（完整集） | 07 主；03 不直接捕获 |
| host/guest 边界异常 | 06/07；生成函数不吞 | 不把 host 异常当 guest catch |

运行期 trap 必须写日志（字段/出口码由 12/07 定）并终止，不允许静默继续；trap 原因必须可由 EA 映射回函数/指令（生成清单/映射）。03 的 local wrapper 只转 `FaultRecord`（或 `FaultSiteDesc` + 故障 EA）到 07；**不再定义 `guest_trap`/`kTrap*`/`guest_terminate` 平行 API**（A7）。`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk` 的定义与 Full/Stage0 差异见 §4.1、§5.4。

**IAT 直接调用（用户补充）**：T1 的 `call [IAT]` 与已证明的 `mov reg,[IAT]; call reg` 在运行期直接进入 host 函数；不得出现 IAT load→`lookup_fn32`→invoker 链；合成 `guest_fn32`/函数表只用于数据读、取址、未知间接或批准的 T4；未证明来源的动态路径走 T3/T5，不默认 T4。

**A35/D14（`_sprintf_s`/`_printf`）**：二者保持 T，调用点用 guest `g32 arg_area`/guest `va_list`，不调用 `FormatService`；不按 host-varargs、不计入 68/不把 622 guest varargs 混算；`_printf` 的 SEH4/正常帧归 06。

**身份边界（用户补充）**：生成的 ABI/arity/FP 宽度/行为选择不得以 guest 函数/调用点 EA 或函数名作条件；运行期只有 02 的函数表/tag、10/11 外部契约表项、`T4Approval` 和诊断 site EA 可以出现身份信息。生成期扫描到 per-EA ABI/行为分支即 `prohibited_ea_abi_branch`，不得生成。

### 5.3 UB 口径

- 采用技术方案 §0：只要求 C++ 可见语义；未定义行为/任意中段跳转/自修改代码/精确非 ABI EFLAGS 不要求模拟。遇到时按上表选择**确定性 crash/terminate 或生成期错误**，并在报告/文档登记；不伪造结果。
- D9 的 FP UB（NaN/越界 float→int）由 09 选一个行为/crash；03 只调用 09 helper，不用 host `(int)` 直接承担。
- 不把 UB 作为「生成器 bug 的沉默出口」：若生成代码可能产生 host UB（有符号溢出、未初始化、越界宿主指针），必须在生成期避免或用定义行为实现。
- `int 3`/`ud2` 等若在语料中出现按 trap；AGE 没有 `ud2/bound/into`。未来模块/AGERC 若出现，按形态分类，不默认支持。

### 5.4 Stage 0 vs 完整集（生成层面的分界）

**Mode / CheckPolicy / FaultPolicy 投影（A19/P5）**：`FaultPolicy` 由 **07 定义**，03 只引用/投影，不自建枚举；`CheckPolicy` 是 12 的构建配置（`Auto` 由 Mode 派生，`Checked`/`Unchecked` 可显式覆盖）；`Mode` 是 12 的 `stage0/full`。03 接收 12 的 `Mode`/`CheckPolicy`，选择 04 checked/unchecked helper 与是否生成 `state_thunk`，并把 07 `FaultPolicy` 当作 07 的投影结果消费。

| 12 `Mode` | 12 `CheckPolicy`（默认） | 07 `FaultPolicy`（07 定义，03 只引用） | 03 生成策略 |
|---|---|---|---|
| `stage0` | `Unchecked`（可显式覆盖；检查可关） | `FaultPolicy::Stage0_Terminate` | 默认 unchecked/trap/terminate；`StateThunkDesc` 可空、`state_thunk_id=0`、调度器/每站点 thunk 可省略；类型/接口保留 |
| `full` | `Checked`（默认） | `FaultPolicy` 完整桥值（`Full`/`Full_Bridge`；07 定义，最终枚举名以 07 为准） | checked helper（04 Mode）；必须生成 `state_thunk(FaultSiteId, GuestStateSnapshot*)` 调度器及所需每站点 thunk；Full 精确按 `state_fields`/07 质量 |

03 不把 `Stage0`/`Full` 在运行期互换；`Mode`/`CheckPolicy`/07 `FaultPolicy` 不同投影是构建期错误（12 门），03 的生成清单记录投影与是否生成 state thunk。

| 面 | Stage 0 | 完整集 |
|---|---|---|
| 识别/剥离 EH/SEH prologue | 是；正常帧保留 | 是；03 按 06 `EhEmitPlan` 生成帧 shape/landing pad |
| `__CxxThrowException` | 函数体 terminate 桩 | host throw/06（不在此设计） |
| SEH4 filter/scope/handler | 丢弃异常语义；**保留 cleanup 代码/正常调用** | 06 映射/替换/偏差（待定） |
| 正常帧/cleanup/启动对象模型 | 保留 | 保留 + EH 语义 |
| host C++ try/catch | 普通 Stage0 生成 TU 关闭 host C++ EH（12 B8）；S0-6B 显式子配置可保留唯一窄 host try | Full 需要 host EH 属性/unwind；可传播 guest 异常的生成函数不得 `-fno-exceptions` |
| flags 跨函数 | 不用业务 ABI；CRT helper 注释/替换 | 同；helper 注释（02 `HelperAnnotation`/11）同 |
| `FaultSiteDesc`/`state_thunk(FaultSiteId, GuestStateSnapshot*)` | 可生成 site；按 Mode 可设 `state_thunk_id=0`/不生成 dispatcher/thunk，接口保留 | **Full 生成精确 `state_thunk` dispatcher + 每站点 thunk**（按 `state_fields` bitmask；不能精确的字段显式 Unknown 并交 07/用户，不静默） |
| 硬件 fault | 07 最小 terminate/诊断；`trap_site`/local wrapper | 07 完整桥；`fault_bridge_raise` + 精确/质量标记 `FaultRecord` |
| `__except1/2`/`__raise_exc*`/`__XcptFilter`/`___set_fpsr_sse2` | 按 06 per-owner + 09/11 route：M1 默认不生成数学错误 helper，直接到达则 trap/terminate；`__XcptFilter` Stage0 不入正常路径 | 按 06/09/11 route；M2/其它才保留 guest 数学/错误代码；03 只引用 route（A17） |
| `_set_se_translator`/`_set_new_handler` | 普通调用/no-op stub | 06/05 决定 |
| `exception_ptr` | 按 08/11 `StartupExceptionPtrRoute`（默认 Keep）保留/stub；不读 PTD | 06/08 完整 |
| 正常退出 `Command_Exit_Exception` | 06 `NormalExitSpecial` override；S0-6A 退出 abort / S0-6B 特判/最小 host try；03 消费 override，11 `CrtCallOverride` 引用 | C++ EH 正常 catch 退出 |
| 产物清单 | `eh_mode=stage0`、cleanup 保留/丢弃、terminate 桩、S0-6B 标记、state_thunk 省略 | `eh_mode=full`、landing pad 元数据、state_thunk/精确字段、route 摘要 |

Stage 0 **不是**完整集的子集（含丢弃策略/桩/帧处理）；完整集实施时生成器要支持 06 的 `EhEmitPlan`/landing pad/try 结构（§3.11），并返工「丢弃/terminate」策略。

### 5.5 诊断/失败合同

- 生成期错误输出到 stderr/清单；阶段（decode/analyze/structure/frame/flags/codegen）+ 函数 + EA + 原因；生成器退出码由 12 定（建议区分「guest 未覆盖」与「工具链/IO 错」）。
- 运行期 trap/terminate 日志字段由 07/12 定；必须包含 guest EA/函数/原因；Stage 0 两端一致（D1）；默认不周期输出（`AGENTS.md` §12.8 口径），一次性终止/启动信息保留。
- 03 不自行决定最终用户体验的错误文本/退出码；只提供稳定字段/接口。

### 5.6 分阶段（实现层面）

- **Stage 0 必需**：覆盖门+结构识别（§2）、整数/控制/值/帧/调用/内存 helper 的生成、EH/SEH 结构剥离/展开、cleanup 保留、throw/fault 桩、生成期诊断。**不要求**：完整 try/catch/类型匹配、SEH4 filter/handler、translator/ER/CONTEXT、`exception_ptr` current、full EH landing pad。
- **完整集增量（与 06/07/09/11 一起）**：06 的 `EhEmitPlan` 完整块结构、host EH 属性、try/catch/cleanup/catch 对象、异常对象 copy/dtor；07 full fault；09 FP 细节（若 M2）；11 替换扩展。03 提供生成形状/帧/状态访问，不用重写解码/分类门。
- **延后/不做**：setjmp/longjmp（未发现，出现则 abort/单独评估）、自修改代码/动态解码、任意中段入口、旧派发表/解释器路径、AGERC（D13）。

## 6. 验证 / 观测

### 6.1 构建期自检（默认门禁；不依赖运行游戏）

生成器在写文件前完成并输出读数：

1. **闭世界覆盖**：所有可达指令有唯一角色/lowering 规则；按族计数对账（可与 `instruction-census.md` 的族系计数比较，但要声明口径）；未知 op=错误。
2. **结构与簇**：所有识别出的 prologue/EH/SEH/alloca/fuzzy-sp/cookie/GS/47 pair 有结果；无部分匹配残留；无 `fs:0`/ESP 写遗漏；chunk/region 与 06 `EhEmitPlan` 一致；`NormalExitSpecial` override 若存在则对应已知 `call_ea`/owner。
3. **帧**：所有被发射 region 的 EBP/ESP 访问进 `FramePlan`；`extent` 包络；物化槽/参数/对齐/动态栈；不硬编码 frame_size/`-4`。
4. **ABI/调用（A7/A33/IAT）**：所有调用点有 02 的 `GuestAbi`/`CallSiteAbi`/参数源/返回类；T1 静态 IAT（`call [IAT]`/已证明的 `mov reg,[IAT]; call reg`）直接 host 调用；guest varargs/T 用 `g32 arg_area`（+可选 `slot_count`）；host-varargs（`wsprintfA` 等，68）用 host C++ `...`、slot→`u32`、不走 arg_area/guest va_list；`_sprintf_s`(365)/`_printf`(5) 已定 T，与 guest 自定义 252 = **622** guest varargs，用 `g32 arg_area`；T0–T5 分类正确；T2/T3 不匹配不降级 T4；T4 只在 `T4Approval` 清单中；host-varargs 不套固定 `InvokerFn`；函数表入口有定义/桩/替换；间接目标有解析接口；`ret n`/清理不进入生成栈；IAT 绑定/合成 `guest_fn32` 由 01/02 按需物化；全部折叠且无数据读不物化，03 不改写 IAT。
5. **flags**：所有 live 位有定义；undefined 位 live=错误；跨函数无注释 live=错误；DF 契约检查。
6. **SSA**：确定赋值；无 guest UB 被转成 host UB；无宿主指针泄漏进 guest 值（宿主局部缓冲/引用按 §3.6 规则）。
7. **机器事实/故障（A5）**：`AbiFacts` 全部字段可回填（`stack_base_model` 来自 03 帧分析+05 FramePlan，`frame_unknown` 显式）；每个可能 fault 的指令/helper 有 `FaultSiteDesc`；Full 下声明精确字段有 `state_thunk(FaultSiteId, GuestStateSnapshot*)` dispatcher/每站点 thunk 且 `state_fields` 位图/质量完整，Stage0 可按 Mode 省略但标记清楚；host PC 映射源覆盖所有生成函数/站点，交 12 补最终地址。
8. **route/清单（A31/A12）**：03 消费的 `CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 覆盖所有相关目标/调用点；route T/R/F/S/Abort 与 02 ABI 一致；不生成第二份 route 真源；清单 `eh_mode` 与 12 Mode 一致。
9. **生成源约束**：无 host `alloca`/VLA/intrinsics/平台条件编译/宿主标准库；helper 原型齐全；Stage0 无 host C++ EH landing pad（S0-6B 子配置标记），Full 可传播异常函数不 `-fno-exceptions`；两端目标都能编译（编译本身由 12 做，自检可做词法/声明检查）。
10. **确定性**：同输入同输出（排序、计数、文件名）。
11. **身份边界（用户补充）**：扫描生成源/清单的 ABI/arity/FP 宽度/行为选择逻辑，不得出现 guest 函数/调用点 EA 常量（或函数名）作为条件；只允许 10/11 catalog/manifest 表项、模块根/函数表、`T4Approval`、诊断 site EA。
12. **IAT 直接折叠（用户补充）**：T1 两形态（`call [IAT]`/已证明的 `mov reg,[IAT]; call reg`）生成直接 host 调用；生成物无 IAT load/`lookup_fn32`/invoker 链；合成 `guest_fn32`/IAT 写入只在 guest 数据读/取址/未知间接需要时物化，全部折叠且无数据读则不物化；函数表只对 address-taken/未知间接调用需要。7 个 `wsprintfA` IAT 点为验证样例，不是生成器常量。
`wsprintfA` 每个调用点的 vararg 槽数必须由通用栈/CFG 分析复算并一致，不能硬编码 68 点/arity 分布；T3 来自 entry 通用 ABI facts/兼容集合；T4 全在批准清单。


自检失败必须暴露 EA/函数/原因；读数写入清单/诊断；不是“看起来差不多”。

### 6.2 局部语义探针（不是整机 oracle）

- 对**公式/形状**做小范围单元探针：flags 公式（add/sub/adc/sbb/inc/dec/移位/rotate/bit）、8/16/32 位写合并、符号扩展、`div/idiv` 边界（转 helper）、`REP` 方向/计数、原子 old/结果与 flags（03 算）、`fnstsw` AH 位映射、`fcom` predicate 到 AH 位、frame 映射、call/return 形状、47 pair 簇识别、prologue/`__SEH_prolog4` extent。
- **机器事实/故障探针**：`AbiFacts` 的 `stack_base_model`/`frame_unknown` 在 FramePlan 有/无时都显式；`FaultSiteDesc` 覆盖每个可能 fault 的站点；Full `state_thunk(site_id, snapshot)` 填的字段/`valid_mask`（不精确字段显式 Unknown）与 `GuestStateSnapshot` 一致；Stage0 不生成 dispatcher/thunk 时 `state_thunk_id=0`；host PC 源表能由 12 补齐并映射回 guest EA。
- **IAT 直接调用探针**：覆盖 7 个 `wsprintfA` IAT 点（样例，非生成器常量）与其它 T1 IAT 点；检查生成物/反汇编无 IAT load→`lookup_fn32`→invoker 链；覆盖 `mov reg,[IAT]; call reg` 折叠、reg 另有数据用途（call 折叠、值仅作数据）、无法证明时走 T3/T5、全折叠无数据读不物化合成值/IAT。
- **identity 边界探针**：扫描生成源/清单中 ABI/arity/FP 宽度/行为选择是否出现函数/调用点 EA 常量或函数名；对 `wsprintfA` 各点用通用栈/CFG 复算 vararg 槽数并比对 68 点/arity 诊断事实；构造 `if (ea == ...)` 选择 ABI 的负例，确认 `prohibited_ea_abi_branch` 失败；T3 只看 entry facts/tag，T4 只看 `T4Approval`。
- **varargs 分类探针**：guest varargs 622（6 自定义 252 + `_sprintf_s` 365 + `_printf` 5）与 host-varargs 68（`wsprintfA`）分开统计；`_sprintf_s`/`_printf` route=T、使用 guest `arg_area`/guest `va_list`、不调用 `FormatService`；若被归为 host-varargs 或调用 FormatService 则失败。
- **route 探针**：11 `CrtManifest` T/R/F/S/Abort 与 03 生成的 body/host call/终止桩一一对应；`CrtCallOverride` 只改指定调用点；不出现 03 自建 route 表。
- 探针输入是可手算的已知指令序列/小模块；期望值来自 SDM/已知常量的独立推导（可用旧 `exec_*`/独立 x86-32 小探针交叉核对，但**旧实现不是新方案的需求来源/oracle**）。不要求整机状态一致。
- 重点探针： 
  - `call` 参数/返回 lowering：先 `push`/`mov [esp]` 再 host 调用，验证不生成 guest 栈；varargs/sret 走 02 的 `g32 arg_area`（+可选 `slot_count`）。
  - 动态 alloca 循环/多次调用（`sub_4E2130` 的循环形态）不合并成一个 alloca。
  - `sub_4B0360` 的 `&arg`/`[ebx+8]` 物化 + 16 字节对齐；`_setlocale`/`_printf` 的 SEH4 帧 extent。
  - GS cookie 用稳定 `fh`（与 `sub_4E73EB` 形态）与丢弃方案的差异；不依赖 guest EBP 原值。
  - `__ftol2*` 与 3 个 nearest 簇只由 09 语义决定；03 不把它们走成普通 cast。
  - `_memcpy`/`_memcpy_0` 源：若 11 替换则无问题；若翻译，需 CFG 解码并报告未覆盖字节；线性 stop 口径不能直接当覆盖上界。
- 诊断探针：故意注入未覆盖 opcode/未识别 prologue/跨函数 flags/DF 违反，确认生成器**响亮失败**（变红），而不是静默生成。

### 6.3 已知路径（存档）验证（D6）

- 不设独立 oracle、不做完全一致状态比较；用存档跑已知测试路径。03 的观测面：
  - 生成期：自检/清单全绿；两端编译通过。
  - 运行期：到达预期场景（由 01/05/10 等现有的已知路径验证负责；03 不新增端到端业务判据）；无 trap/terminate 意外；若有 trap，EA 映射回函数/指令并作为缺陷处理。
  - Stage 0：覆盖启动、RTTI（Live2D 的 `___RTtypeid`/`___RTDynamicCast` 正常调用）、`_setlocale`/`_printf`/`_fflush` 的 SEH4 正常 cleanup、`__ArrayUnwind`/vector 清理、`_InitBadAllocException` 启动/退出析构；注入 guest throw/fault（或在已知路径中触发）确认 terminate；正常退出若走 `Command_Exit_Exception`，记录 abort/特判结果（S0-6 待决）。
  - 完整集：异常路径/类型匹配/cleanup 由 06/07 的用例验证；03 只验证生成形状/帧/块结构不会阻止它们。
- **不做**：把某次运行“看起来到达某屏”当 03 正确性的唯一证据；不要求位级/全状态逐位相同。

### 6.4 两端验证

- 同一份生成源在 win x64 与 macOS arm64 编译；编译/链接/每次运行行为由 12 的管线统一执行。两端都要验证：
  - 自检/清单相同（生成源确定）；
  - 帧/调用/访存在 arena 栈（05 实验通过后）可运行；
  - helper 实现差异（SSE/MMX 标量/NEON、原子、x87）只在运行时；
  - `-ffp-contract=off`/无 fast-math/FP 行为由 09/12 检查（生成源不嵌入平台 flag；helper/runtime 同受合同，L6）；
  - Stage 0 fault 终止日志/退出码一致（07）；Stage0 无 host C++ EH（S0-6B 子配置除外）与 Full 有 unwind/异常表由 12 `T-EH` 判定（B8）；
  - `AbiFacts`/`FaultSiteDesc`/`state_thunk`/host PC 映射源与 11 `CrtManifest` route 消费摘要两端一致；host PC 最终表由 12 补齐后 07 可查。
- 生成源本身的「同文」检查：生成器可输出 hash/清单；两端编译同一源；平台差异不允许在生成源里出现。

### 6.5 仍需的实验

- 05：host 栈在 arena 的 W1–W17（win64 未做；macOS 只到同栈子集/无自动增长）；本模块的帧映射在 fallback/主方案两种形态下的行为；`AbiFacts.stack_base_model` 与 `FramePlan` 的迭代收敛。
- 02：`AbiFacts` 消费；函数表/ABI 变体/`CallSiteAbi`/`GuestCallFrame`/`InvokerFn`/间接 adapter 的真实形状；`arg_area`/`slot_count`、varargs/sret 的 host lowering；`ret n` 清理不再进入生成栈的验证。
- 04：`mem::*`/Mode/`MemCheck` 的真实语义；原子 `atomicOr/And`、vol8/16、`rep` 方向入口；volatile/未对齐/4G/重叠；LTO 内联屏障。
- 06：`EhEmitPlan`/prologue 规格；Stage 0 的区块保/弃、SEH4 cleanup 正常调用；`NormalExitSpecial` override；完整 EH landing pad 与 `goto` 约束。
- 07：`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC→guest EA 表 schema；两端 fault 终止/捕获；Full exact 字段（P0-1）。
- 09：M1/M2 裁决；47 簇/3 nearest/`__ftol2`/SSE/MMX helper 的数值；helper 名（`fp_*`/`x87_*`）；PC=64、x87→double 偏差（登记）；`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` route。
- 11：`CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 与 02 ABI 对齐、route 消费。
- 12：编译器 flags（FMA 收缩/`/fp`/`T-EH`/`stage0|full`）、B8/S0-6B 子配置、分片/LTO、两端构建、host PC 最终表。
- 本模块实现实验（见 §8.3）：解码覆盖、帧 extent、`AbiFacts`、flags 活性、簇识别、`FaultSiteDesc`/`state_thunk`、trap 响应；生成器身份边界（ABI/arity/FP 宽度/行为无 per-EA/名字条件）扫描；T1 IAT 直接调用/无 lookup_fn32/invoker 链、合成值按需物化。

### 6.6 观测/日志口径

- 默认不周期输出；生成期一次性 summary/失败清单；运行期 trap/terminate 一次性日志；opt-in 的 coverage/helper 计数用于调试（不进入默认路径，不当判据）。读数/诊断属归因，参照 `AGENTS.md` §10/§12.8；03 不自建面向用户的进度表。
- 生成清单应可重新生成；不手改生成物（标准“别手改”头注由 12/03 生成器提供）。

## 7. 复用评估（`apps/emulator-lift` 与旧文档）

### 7.1 可复用事实 / 候选（必须按新方案重新论证）

| 旧文件/符号 | 可复用事实/实现 | 在 03 中的用途 | 必须改造 / 不直接继承 |
|---|---|---|---|
| `src/core/decode.{h,cpp}`（Zydis → `Insn`）、`src/core/insn.h`、`regs.h` | 指令解码/操作数归一化/助记符别名/寄存器定义/EFLAGS 位定义/`Cond`/`MemOperand` | 构建期解码器与分类表的输入；`.lst` 对照/诊断 | 当前 `Insn` 缺完整 SSE/MMX/x87 子语义/系统/原子/结构信息；解码器依赖 `GuestMemory`/运行期块缓存；新实现从 PE/字节视图解码，扩展分类/结构字段，**不再**运行时解码；不把 `Insn` 当生成 IR |
| `src/core/op_class.cpp`（`opIsControl`/`opIsX87`/`opImplemented`） | 家族分类/控制流边界 | 闭世界表的起点 | 旧 `opImplemented`/`Op::Other` 的「执行失败」语义不是新生成策略；新表要完整角色/helper |
| `src/core/mnemonics.cpp` | IDA/Zydis 助记符归一 | `.lst` 对照/诊断；不用于语义 | 只是别名表 |
| `src/core/guest_atomic.h` | x86 原子形态识别/语义约定 | 04/03 的原子站点表/语义参考 | 旧实现用 `X86` 状态；新 helper 返回 old（flags 由 03 算）、真线程；不继承旧 `X86` 寄存器模型 |
| `src/aot/exec_string.cpp`、`src/aot/rep_bulk.h`、`src/aot/guest_copy.h` | `rep movs/stos` 方向/重叠/4G 边界/DF 语义、快路径闸门 | 03/运行时的字符串 helper 语义参考（需 port 到 handle 内存接口） | 旧 `X86`/`GuestMemory`/`GuestCopy` 接口；新 helper 显式 DF/计数/宽；不把 host 快路径当生成源语义；不继承旧 `lift_rep_bulk` 运行时入口 |
| `src/aot/fpu_bridge.{h,cpp}`、`src/aot/exec_fpu.cpp` | x87→double 值模型、转换/舍入/NaN/异常位、SSE/MMX 打包整数/标量实现（scalar/portable 形态） | 09 的 helper 语义参考；03 只发 helper 调用 | 旧模型保留 CW/状态/PC/RC/异常位（D49）；新 M1 以值级 double/显式截断/默认 nearest 等 09 政策为准；不继承旧 per-thread x87 状态/`lift_x87_*` 接口/`X86` 参数；SSE/MMX 需平台无关 helper 化 |
| `src/aot/exec_integer.cpp` 等（旧 `exec.cpp` 家族） | 整数/flags 逐 op 语义、PF 偶数校验、8/16 位写合并 | 03 的 flags 公式/局部 lowering 参考 | 旧实现读 `X86`/写回寄存器；新生成值是 SSA；不继承旧寄存器文件/内存状态 |
| `src/gen/lift_struct.{h,cpp}` | 「按函数机械判据 + 单调降级 + 原因记录」的方法论；栈/不可结构化分析经验 | 新模块的**结构识别/诊断**方法参考 | 旧的 S7 判据针对 guest ESP/EBP 与 trampoline/派发；新模型无 guest ESP/EBP 状态，S7「不可结构化→回退派发」不适用；仅保留「按函数判、可解释、不静默」的原则 |
| `src/gen/lift_gen_emit.cpp` / `lift_gen.cpp` | 旧 AOT 的逐指令 lowering 公式/EA/宽度/8·16 位写/flags 语义（可作为**语义对照**） | 03 的公式/边界用例参考（需重新实现为 C++） | **必须重写**：旧发射器输出 LLVM IR，使用 `%st`/canonical/块级寄存器缓存/`%cpu` 内存态/入口派发表/trampoline/`lift_one`/hook/component/U-D 分区；新模型是 C++ 函数 + SSA 局部 + host call + no guest regs；不得把旧 IR 形状/降级机制搬入 |
| `src/gen/lift_iat.*`、`lift_entry_policy.h`、`closure_build.*` | IAT/入口/闭包/函数边界经验 | 01/02 的处理参考（03 不决定 IAT/入口） | 不继承旧派发/闭包根/入口策略为 03 前提；函数入口集合由 02 给 |
| `src/core/seh.{h,cpp}`、`src/aot/seh_boundary.*` | guest `ER`/`CONTEXT` 布局/诊断字段/旧未实现边界 | 06/07 的背景事实；03 不再走 guest `fs:0`/RtlUnwind | **必须重写**：旧 SEH 状态机是 guest 栈/fs:0 派发；新方案 host unwinder/06；Stage 0 只需 terminate；旧 `beginRaise`/嵌套限制不继承 |
| `src/core/memory.{h,cpp}`、`fault_diag.*`、`fault_state.*`、`host_depth.h` | guest 内存区域/故障诊断/栈深度读数 | 04/07 的参考；03 的 helper 边界/诊断字段参考 | 04 管内存；不继承旧 `GuestMemory`/`X86` 状态；旧 fault 只做诊断/`_Exit(3/4)`，不是新阶段的 fault 语义 |
| `src/aot/aot_host.cpp`、`aot_run.cpp`、`aot_dispatch.cpp`、`lift_abi.*` | 旧宿主装载/运行/派发/ABI 原型经验 | 01/02/05/06 参考 | **不继承** `aot_run` trampoline/`lift_abi`/dispatch-table 模型、%st/canonical；不把旧 AOT 形状当新生成物 |
| `tests/fake_x86.h`、`tests/*`（decode_crosscheck/emit_edges/atomic_inline/fpu_thread 等） | 解码/语义/原子/FP 测试夹具与边界用例经验 | 03 的探针/用例素材 | 旧夹具依赖 `X86`/解释器语义；新探针需适配生成器/新 IR；旧测试不作需求/oracle |
| `docs/03-emulator/aot-function-abi-design.md`、`aot-s7-evaluation.md`、`aot-alloca-evaluation.md`、`thread-model-feasibility.md`、`p2-204/*`、`guest-fault-report.md`、`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/*` | guest ABI 事实、栈/结构/故障/EH/FP 观测 | 交叉核对/事实引用 | 旧 D-ABI/U-ABI/%in/%out/状态机/派发/trampoline、旧 `%st`、old prototype 的 OS 栈+显式物化（新主方向待 05）**都不作为前提**；引用时按新设计重述 |

### 7.2 必须重写（不是「改造旧发射器」）

- 解码/IR 的构建期管线、指令角色表、结构/簇识别、CFG/SSA/flags 活性、帧/调用 lowering、生成 C++ 发射器、清单/自检。
- 每个 guest 函数 → host C++ 函数、局部 SSA、`goto`/`switch`、host 调用、handler 边界。
- helper 接口（内存/原子/帧/FP/SSE/MMX/trap/dispatch）按 04/05/07/09/12 的新 API 重写；旧的 `X86`/`GuestMemory`/`LiftRegs`/`%st` 参数/运行时入口全部换掉。
- Stage 0 的 EH/SEH prologue 展开、cleanup 保留、throw 桩是新增工作（旧 AOT 是执行 guest EH 代码，不解析元数据）。

### 7.3 不继承的旧假设（硬清单）

- 旧 AOT 的 `%st`/canonical 寄存器/逐函数状态保存恢复、`%cpu` 内存态、块内寄存器缓存/跨块作废的 IR 形状。
- 入口派发表/`@lookup_entry`/`lift_d_*`/`lift_cc_*` 的按 EA 中段进入、trampoline、resume EA 派发、component/root/promote、`D`/`U` 分区、BAIL/HANDOFF、`lift_call_guest`、尾转/续接。
- `lift_one` 单指令宿主原语/解释器块缓存/运行时解码作为后备；`Op::Other` 执行时失败的做法（现在是生成期失败）。
- native override / 段级/函数级宿主重实现；`--native-overrides`/`.lst` 作为语义来源。
- 旧 `Conv {Stdcall,Cdecl,Varargs}` 作为完整 ABI；`ShimCall` 从 guest 栈读参数；旧 `lift_iat` 清栈模型作为合同。
- 旧 x87 per-thread 状态/`lift_x87_*`/旧 D49 的 CW/PC/状态位模型作为新默认（09 另裁）；旧 80 位/`extF80` 模型（已删）不恢复。
- 旧 guest SEH 状态机/`fs:[0]` 链/`RtlUnwind`/`SE_Exception`/translator 作为 Stage 0 语义；旧 VEH/signal 仅诊断/`_Exit` 作为新 fault 合同。
- 旧 `X86` 寄存器/ESP/EBP/guest 栈状态、`push/pop` 执行模型；旧 host 栈保持 OS 栈 + 显式物化是**旧原型**选择，新主方向由 05 的 arena 栈实验决定（不继承旧原型的作为前提）。
- 旧 closure/entry 集合、旧测试/旧读数作为新方案需求/验收 oracle；旧文档的"未实现"当新设计的理由。
- 旧构建形状/LLVM IR 主产物/分片参数（12 另定）；旧 `%st` 形态的产物不能直接作为新生成物。

**旧文档的使用方式**：只作为语义事实/边界案例/测试素材的来源，逐条按新方案重新论证（D10）。凡与新决策冲突（如旧 `%st`/派发表/native override、旧 FP per-thread 状态/PC 固定、旧 interpreter fallback），以新方案为准。

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险表

| 风险 | 触发/影响 | 缓解 / 归属 |
|---|---|---|
| 单 EA 特判/隐式捷径回潮 | 语义分叉、静默错 | 识别规则只按形态/目标类别；清单/测试检查；review 禁止 EA 条件 |
| 身份泄漏到生成器（按函数 EA/名字选 ABI/arity/FP 宽度/行为） | 语义分叉、人工结论固化、覆盖盲区 | 生成阶段只消费通用 facts；`prohibited_ea_abi_branch`；identity 扫描；只允许 10/11 catalog、模块根/函数表、`T4Approval`、诊断 site EA |
| T1 IAT 调用被无意义中转（IAT load→lookup_fn32→invoker）或合成值多余物化 | 调用形状错/性能与语义偏差 | 直接 host 调用（两形态）；`iat_direct_not_folded`/`iat_unneeded_materialization`；IAT 扫描；合成值/函数表按需 |
| 未覆盖指令/形态被静默跳过 | 运行错但不报 | 闭世界覆盖门；生成期失败；不 no-op/不解释器回退 |
| 结构识别误判（正常指令 vs prologue/ESP/EH） | 帧错、栈错、正常 cleanup 丢失 | 先结构后 SSA；部分匹配即报错；06 `EhEmitPlan`；明确列出 Stage 0 保/弃 |
| frame extent 漏（frame_size 小于实际 `[ebp-]`） | 越界/写坏 | 全 region 访问包络；EH 函数物化；探针 `_setlocale`/`_printf` |
| address-taken/alias 漏 | 局部被误 SSA | 帧物化规则；指针逃逸分析保守；handler/cleanup 引用纳入 |
| flags 活性/undefined 处理错 | 分支/条件错或 host UB | SDM 公式；tainted 位；跨函数禁止；探针；不静默 0 |
| x87/SSE/MMX helper 两端不一致 | FP/渲染/音频数值差异 | 09 政策；平台无关 helper；12 编译合同；偏差登记；不做 bit-identical 承诺 |
| 47 cast/3 nearest/`__ftol2` 语义误判 | 整数索引/颜色错 | 09 语义 + 11 替换；簇识别探针；不把全部 `fistp` 当截断 |
| call/ABI lowering 错（varargs/sret/EDX:EAX/ST0/栈清理） | 参数/返回值错、静默 | 02 主导；类型化 host 函数；探针/负例；不 cast `void*` |
| 间接目标/跳转表 miss | 运行 trap/无法执行 | 02 函数表/tag；静态可恢复表；miss 显式 trap |
| T2/T3 自动降级 T4 / 未批准 T4 | 语义/覆盖/安全；T4 无授权 | A33 禁止自动；`T4Approval` 默认空；`t4_unapproved` 生成期/12 门 |
| host-varargs 误走 guest arg_area 或固定 InvokerFn | `wsprintfA` 参数错/无实现 | A7 例外：host C++ `...`、guest 4B 槽→u32、无 per-arity wrapper/无固定 invoker；68 点 T1 direct/IAT |
| host-varargs 槽宽/arity 错（64/double 两槽） | 参数错位 | 每 guest 4B 槽一个 u32；64-bit/double 两槽；arity 0–7 探针（0:16,1:31,2:17,3:2,4:1,7:1） |
| 尾跳/深递归栈 | host 栈增长/溢出 | host tail call 可行时；否则登记栈用量；05 栈界/07 |
| 动态 alloca/循环/对齐/fuzzy-sp | 栈错/对齐错/音频路径失败 | 05 helper；不合并 alloca；FramePlan 对齐；`sub_4B0360` 探针 |
| EH/SEH prologue 展开漏栈效应/寄存器 | 帧错、cleanup 错 | variant 元数据（06/11）；全访问 extent；不使用 frame_size 当总大小 |
| Stage 0 误删正常 cleanup | 正常路径回归/崩溃 | 06 保/弃清单；正常入边检查；27/38 的 33 个调用目标 |
| GS cookie 丢/保留半途 | guest 安全/自洽差异 | 明确选一（主方案稳定 handle）；不改一半；偏差登记 |
| `__ftol2*`/`__CIsqrt`/`__CI*` 替换后 flags/ST0 依赖 | 参数/返回错/链接 | 09/11 整体替换；02 签名；helper 注释；替换清单 |
| `_memcpy`/`_memcpy_0` 不可解码 | 覆盖/可达性 | 11 替换或 CFG 解码；不把 stop 口径当完整上界 |
| host 编译器优化/LTO 破坏 helper 语义 | 内存序/volatile/原子/未定义重排 | helper 屏障/属性（04/12）；生成源约束；两端汇编检查 |
| 两端 intrinsics/FP/FMA 差异 | 结果不同/编译失败 | 平台无关 helper；12 参数；09 数值政策 |
| 运行时动态模块 | 未生成代码 | 01/12 增量生成或 trap；不运行时解码 |
| 测试被当 oracle/状态比较 | 过度承诺/掩盖差异 | D6；探针只验证公式/形状；已知路径 |
| 与 02/04/05/06/07/09/11/12 接口反复 | 返工 | §4.4 清单先行；共享 Pass A IR；接口变更走评审 |

### 8.2 未决 / 依赖

- **FP 模型 M1 vs M2**（09/用户）→ 影响 x87/SSE 状态 helper、per-thread 状态、47/`__ftol2` 形态；03 默认按 M1 形状设计，M2 需额外状态 helper；A17 的 per-owner route 仍以 06/09/11 表为准。
- **Stage 0 是否首阶段**（用户/06）→ 生成属性/桩/cleanup 策略；03 两边都留钩子，不自行裁决。
- **正常退出 `Command_Exit_Exception`**（A12）→ 06 已定义 `NormalExitSpecial` override 数据、11 `CrtCallOverride` 引用、03 消费；S0-6A/B 仍由 06/用户裁。
- **SEH4/完整异常范围**（06/用户）→ 哪些帧翻译/替换/abort；03 只提供区块/帧/funclet 形状；`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` 按 06/09/11 route。
- **win64 arena 栈实验**（05）→ 帧物化/`fh` 的实现形态；`AbiFacts.stack_base_model`/`frame_unknown` 与 `FramePlan` 的迭代；macOS arm64 已验证部分。
- **FP 模型下的 `IsProcessorFeaturePresent(10)` 值**（01/09）→ SSE2/x87 路径与 helper 需求。
- **02 的 `AbiFacts` 消费 / `CallSiteAbi` / `GuestCallFrame` / `arg_area` 映射** → 03 内部 `CallPlan` 的实现细节；需要 02 确认字段名/顺序（A5/A7）。
- **04 的 `mem::*` 补齐项（atomicOr/And、vol8/16、rep 方向入口）/Mode/`MemCheck` 名称**、**07 的 `FaultSiteDesc.op_kind`/host PC 表 schema**、**12 的 B8/S0-6B/`eh_mode`/host PC 最终表**。
- **06 的 `EhEmitPlan` 字段/命名**与 `__EH_prolog3*`/`__SEH_prolog4` prologue 规格（L4 已定分工，字段名以 06 为准）。
- **AGERC/动态模块**（D13 延后）→ 不阻塞本模块 Stage 0。
- **共享 Pass A IR 所有权**（03/02/05/06）→ 需确认只读接口/版本。
- **T1 IAT 折叠（01/02/12）**：01 的 IAT 绑定/合成 `guest_fn32` 按需物化、02 的 T1 两形态与数据流证明规则、12 的直接调用校验；全部 IAT 使用折叠且无数据读时不物化/不写 IAT；7 个 `wsprintfA` IAT 点仅作验证样例。
- **02 通用 Codegen facts**：聚合形态/字段（函数/调用点/栈/CFG 事实）与 03 `AbiFacts` 的关系；生成器不得按函数名/EA 选 ABI/arity/FP 宽度/行为；只消费通用输出+外部契约+批准清单。
- **A33 `T4Approval` 清单/`host-varargs` 标记**：02 的 T0–T5 字段/默认空清单、10/11 的 host-varargs 声明/68 点 arity 与 IAT 站点、12 的未批准 T4 构建期门；`T4Approval` 默认空时所有 T4 站点生成期失败，无自动兜底。
- **Full 的 `state_thunk` 精确字段实现可行性**（07 P0-1）→ 若 03 不能生成某些字段，必须在 `state_fields`/07 `valid_mask` 显式 Unknown，不能静默；是否接受此偏差由 07/用户裁决。

### 8.3 需要的实验（与 03 直接相关）

1. 生成器覆盖实验：对 `instruction-census` 的 359,134 条（或选定模块全量）跑分类表+结构识别，产出未覆盖清单/角色计数；验证所有非 A 家族有表，无 `Op::Other` 漏网。
2. 小函数 C++ 生成原型：整数/控制/flags/帧/调用/访存 helper；在 win x64/macOS arm64 编译并运行局部探针（不设整机 oracle）。
3. 帧/地址实验：`[ebp-disp]` 非取址 SSA vs 取址物化；`&arg`、16 字节对齐、动态 alloca 循环、GS cookie frame handle；05 的 host 栈 arena 两种模式；`AbiFacts.stack_base_model`/`frame_unknown` 与 `FramePlan` 的迭代。
4. 结构实验：标准 EH/`__EH_prolog3*`/`__SEH_prolog4`/fuzzy-sp/probe/cookie 的识别与 extent；`_setlocale`/`_printf` 及其 cleanup 的帧覆盖；按 06 `EhEmitPlan`/prologue 规格生成 frame shape。
5. flags 实验：算术/移位/rotate/ADC/SBB/bit/`sahf`/`fnstsw` 位公式与活性；undefined 位/跨函数检测的负例。
6. 调用 lowering 实验：03 内部 `CallPlan`（由 02 `GuestAbi`/`CallSiteAbi` 派生）、`g32 arg_area`+可选 `slot_count`（guest varargs 622 = 6 自定义 252 + `_sprintf_s` 365 + `_printf` 5；`_sprintf_s`/`_printf` 已定 T，不调用 FormatService）、sret/EDX:EAX/ST0、T2/T3 typed trampoline/不匹配 trap（无 T4）、T4Approval 未批准 gate/已批准 frame、host-varargs `wsprintfA` 68 点 arity 0–7（61 direct+7 IAT，slot→u32，无 per-arity wrapper/无固定 InvokerFn）、`ret n` 不进生成栈。
7. helper 实验：`mem::atomic*` old/结果 + flags（真线程）、`mem::copy/move/fill` 与 `rep` 方向/重叠、`atomicOr/And`、vol8/16；SSE/MMX/FP 在两端（09/12 协同）；x87 值级/`fistp` 边界。
8. 故障站点实验：`FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`（Full）与 Stage0 省略；host PC 源表→12 最终表→07 查表；A19 checked helper/Mode。
9. Stage 0/route 实验：`__CxxThrowException` 桩、`int 3` trap、SEH4 filter 丢弃、cleanup 保留、`NormalExitSpecial`、11 `CrtManifest`/`CrtCallOverride` 消费；S0-6A/B 分支。
10. 编译器合同实验：`-ffp-contract=off`/禁 fast-math、Stage0 无 host C++ EH vs Full 异常表、S0-6B 窄 try、LTO/分片、`noexcept`/EH 属性、helper 屏障/内联剥离；两端汇编检查（09/12）。
11. 生成器边界实验：扫描生成源/清单的 ABI/arity/FP 宽度/行为选择是否以函数/调用点 EA 常量或函数名作条件；只允许 10/11 catalog 表项、模块根/函数表、`T4Approval`、诊断 site EA；`wsprintfA` 68 点 vararg 槽数由通用栈/CFG 复算而非硬编码；构造 `if (ea==...)` 负例确认 `prohibited_ea_abi_branch`。
12. IAT 直接折叠实验：覆盖 7 个 `wsprintfA` IAT 点（样例）+ 其它 T1 IAT 点；`call [IAT]` 与 `mov reg,[IAT]; call reg` 两形态直接 host 调用；生成物/反汇编无 IAT load→`lookup_fn32`→invoker 链；reg 数据用途/逃逸、无法证明→T3/T5、全部折叠无数据读不物化合成值/IAT、函数表仅 address-taken/未知间接。

### 8.4 实现顺序与切片（`[估]`，本模块自身增量；不含 02/04/05/06/07/09/11/12 的实现）

> 估算含设计/实现/自测/两端编译验证，不含产品级验收/全量测试；与其它模块的估算有重叠，**不能相加当总预算**。范围依赖上面的未决项。

| 切片 | 内容 | `[估]` 人日 | 依赖/说明 |
|---|---|---:|---|
| S0 解码/IR/分类门 | 归一化 IR、闭世界角色表、结构注解字段、覆盖清单；复用/改造旧解码器 | 4–8 | 需 01/02 的入口集合；需 PE/字节视图 |
| S1 值/CFG/SSA/flags | 函数内 SSA、块/标签、flags 活性、整数/控制/位/乘除 lowering、帧槽/局部判定（分析部分）；`AbiFacts` 非栈事实 | 8–14 | 需 02/05 接口；探针 |
| S2 帧/栈/调用 | `FramePlan` 消费、EBP/ESP 映射、prologue/epilogue、固定/动态 probe、fuzzy-sp、GS cookie、`AbiFacts.stack_base_model`/`frame_unknown`、内部 `CallPlan`（T0–T5/`T4Approval`/host-varargs/guest arg_area）/返回/间接/尾跳 | 8–14 | **主要依赖 02/05**；与 Stage 0 帧工作重叠；A7/A33 |
| S3 helper 边界 | 内存/原子/字符串/位/系统/陷阱 helper 站点与接口；`int 3`/div/fault 终止路径；`FaultSiteDesc`/`state_thunk`/host PC 映射源 | 5–9 | 04/07；helper 语义在别模块；A5/A19 |
| S4 FP/SIMD 接线 | x87 值/比较/47 簇/3 nearest/`__ftol2` 站点、SSE/MMX/MXCSR helper 调用 | 4–8 | 09 政策；不做数值/替换策略 |
| S5 Stage 0 结构 | 标准 EH/SEH 注册剥离、按 06 `EhEmitPlan`/prologue 规格生成 `__EH_prolog3*`/`__SEH_prolog4` 帧 shape、cleanup 保留、`__CxxThrowException` 桩、handler/filter 保弃、`NormalExitSpecial` 消费 | 5–10 | 06 `EhEmitPlan`；与 S2 重叠；S0-6B 可能另需最小 try |
| S6 诊断/清单/编译验证 | 生成期失败/清单/自检、11 `CrtManifest` route 消费校验、两端编译、生成物约束检查、host PC 表补齐接口 | 2–5 | 12；A31 |
| **Stage 0 必需合计（S0–S3 + S5 + S6）** | 不含完整 EH/FP 全面替换 | **约 32–60** | 粗估；缺省/范围取决于 05/02/06/07 接口成熟度 |
| **完整集增量（生成层）** | 06 landing pad/try/cleanup/catch/异常对象形状；07 full fault 接缝；09 M2；11 替换扩展 | 依 06/07/09/11 的估算另计；本模块 hook/回归约 5–15 | 不把 Stage 0 当预付款 |

**建议顺序**：S0 → S1（可与 S0 并行的接口准备）→ S2（先 02/05 接口稳定）→ S3/S5（Stage 0 结构，优先保 cleanup/帧）→ S4（按 09 决策）→ S6（随每片）；完整集只做与 06 的 landing pad/异常形状对接，不重复解码/结构门。**Stage 0 的最小竖切**：解码/分类→一个只含整数+call+简单帧的函数生成→两端编译/局部探针→帧/结构→EH 剥离/cleanup/throw 桩→已知路径。每片必须有覆盖/负例/两端检查；不把“全量测试全绿”当每片验收（AGENTS.md §18）。

### 8.5 本模块完成判据（建议）

1. 对指定模块的所有函数入口，所有可达指令有唯一角色并有 lowering/结构结果；无未解释的 `Op::Other`/ESP/`fs:0`/prologue/alloca/fuzzy-sp/cookie 残留；`AbiFacts` 完整（`stack_base_model`/`frame_unknown` 显式）；Full 的 `FaultSiteDesc`/`state_thunk` 覆盖（Stage0 可按 Mode 省略 thunk）；11 `CrtManifest` route 覆盖消费点；`NormalExitSpecial` override 按 06/11 表达；T2/T3 不自动 T4、T4 全在 `T4Approval` 中、host-varargs 走 host C++ `...` 且不套固定 InvokerFn；ABI/arity/FP 宽度/行为选择无 per-EA/名字条件（除允许身份源）；T1 IAT 直接 host 调用、无 lookup_fn32/invoker 链，合成值/函数表按需。
2. 生成源可在 win x64 与 macOS arm64 编译（12 编译合同下），无 guest 的 host 指针解引用/`alloca`/VLA/平台 intrinsics 进入生成源；helper 原型/ABI 引用完整；宿主局部缓冲/引用仅按 §3.6/§4.2 的 helper 形状出现。
3. 至少一个可运行的已知路径（Stage 0）通过正常路径：启动/已知场景/退出（退出行为按 06 `NormalExitSpecial`/S0-6 决定）；无意外 trap/terminate；注入 throw/fault 走 terminate；Stage0/S0-6B/Full 的 host EH 形态与 12 Mode 一致。
4. 失败面可验证：未覆盖/歧义/缺接口/缺 `FaultSiteDesc`/缺 route 的注入会产生带 EA/函数/原因或 site 的生成期失败；运行期 miss/可达 `int 3`/除零等经 03 local wrapper→07 trap/terminate，不 no-op。
5. 生成形状满足 §3.12 的约束；清单/自检/两端编译记录可复现（不写死状态数字在 README；读数来自命令）；host PC 映射源可由 12 补齐为 07 可查表。
6. 不修改/不依赖旧归档/方案/代码作为前提；旧复用项有逐条新方案论证（§7）；不继承 §7.3 的旧假设；A5/A7/A12/A17/A19/A26/A30/A31/A33 与 §9 的复核修订一致。

## 9. 2026-12-17 复核修订（本模块）

> 依据 `RESOLUTIONS.md` A1–A35、`review-a.md`、`review-b.md` 与后续澄清（A7 host-varargs 例外、A33 T4Approval、IAT 直接调用、生成器边界）；只修订本文件；不改其它模块/归档/方案/代码；未构建、未测试、未 commit、未起子代理。以下为本模块的处理/裁决引用/仍待确认项。

### 9.1 已处理的复核条目与落点

| 条目 | 处理（本文件落点） |
|---|---|
| **A5 / review-a H4,H5 / review-b H5** | §4.1 增加 02 消费的 `AbiFacts`（entry live-in、saved/restored、`stack_base_model`、`frame_unknown`、stack arg reads、arg address-taken、normal returns、exit writes、tail targets、call sites、byval copy shape、frame local aliases、EH region、flags cross call、address-taken/function pointer uses；call-site 事实）；`stack_base_model` 由 03 帧分析+05 `FramePlan` 产生、`frame_unknown` 显式、02 消费。增加 `FaultSiteDesc`/`GuestStateSnapshot`/`state_thunk`/host PC→guest EA 映射源（03 出、12 补 host 地址、07 消费；Full 精确、Stage0 可省略 thunk 但接口保留）。同步 §1.4/§2.8/§4.2/§4.3/§5.1/§5.2/§5.4/§6.1/§6.2/§8.2。 |
| **A7 / review-b H4 / review-a N2,N3** | §3.8 的 `CallPlan`/`ArgSource`/`ReturnPlan`/`AbiVariantId` 改为 **03 生成期内部计划**（消费 02 `GuestAbi`/`AbiId`/`CallSiteAbi`/`HostTypeSpec`/`ReturnDesc`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`）；`FunctionAbi` 统一为 `GuestAbi`；guest 自定义 varargs / T 用 `g32 arg_area`（+可选 `u32 slot_count`），不用按值聚合/`VarArgSpan`；**host-owned 例外（A7）用 host C++ `...`**。trap/terminate 改为 03 local wrapper `trap_site`/`terminate_site` → 07 `fault_bridge_raise`/`terminate_guest_fault`，删除 `guest_trap`/`kTrap*`/`guest_terminate` 平行定义（§4.2/§5.2）。 |
| **A33 T4 例外审批 / A7 host-varargs** | §3.8/§3.10/§4.2/§4.4/§5：T2/T3 不自动 T4；T1/T2/T3 运行时不匹配按 expected ABI→T3 typed trampoline，否则 T5/trap/abort；T4 只生成 `T4Approval` 批准的 site（默认空，未批准→`t4_unapproved`/12 门）；`CallPlan` 增加 `VarargsKind`/`T4ApprovalId`，去除未知 ABI T4 兜底。host-owned `wsprintfA` 68 点（61 direct+7 IAT，arity 0–7，均 static direct/IAT）生成 host C++ 变参调用：guest 4 字节槽→host `u32`（64-bit/double 两槽），不走 guest `arg_area`/guest `va_list`，无 per-arity wrapper；函数表标 `host-varargs`、不套固定 `InvokerFn`，IAT/合成 `guest_fn32` 按需物化；guest varargs 622（6 自定义 252 + `_sprintf_s` 365 + `_printf` 5）用 guest `arg_area`；`_sprintf_s`/`_printf` 已定 T（A35/D14），不调用 `FormatService`；host varargs 仅 `wsprintfA` 等 10/11 host-owned 68 点。 |
| **IAT 直接调用（用户补充）** | §3.8/§3.10/§4.2/§4.3/§4.4/§5/§6/§8：T1 覆盖 `call [IAT]` 与已证明的 `mov reg,[IAT]; call reg`，均直接 host 函数调用，**无 IAT load→`lookup_fn32`→invoker 链/不把合成 `guest_fn32` 当调用中转**；IAT 槽/合成值仅数据读/取址/未知间接需要，全部折叠且无数据读不物化；函数表仅真正 address-taken/未知间接；reg 有数据用途仍折叠 call、值仅数据；无法证明→T3/T5（A33 无默认 T4）；7 个 `wsprintfA` IAT 点为验证样例/读数，不是生成器常量；与 02 T1、01 IAT 绑定、12 校验对齐。 |
| **A35 / D14 `_sprintf_s`/`_printf` 保持 T** | §1.4/§3.8/§3.10/§3.11/§4.2/§4.3/§4.4/§5/§6/§9：`_sprintf_s`（365）+`_printf`（5）已定 T，调用点用 guest `g32 arg_area`/guest `va_list`；不调用 `FormatService`；`_printf` 的 SEH4/正常帧由 06 `EhEmitPlan`；guest varargs 622（6 自定义 252 + 365 + 5）不得算 host varargs；host varargs 仍仅 `wsprintfA` 68 点（host 槽/u32）；删除这两函数的 R/F 条件/未决。 |
| **生成器边界 / identity-aware（用户补充）** | §3.1.1/§3.8/§3.10/§3.12/§4.1/§4.4/§5.1/§5.2/§6.1/§6.2/§8：设计/分析阶段可人工决定支持形态；生成阶段只消费 02 通用 ABI facts/函数表/Codegen facts、10/11 外部契约、模块根/函数表、`T4Approval`、诊断 site EA；**禁止按函数名/EA 选择 ABI/arity/FP 宽度/行为**（`sub_4D3DA0`/`wsprintfA` 只作例子/数据来源）；host-varargs 目标身份来自 10 `ShimCatalog`/import 契约，每点 vararg 槽数由通用栈/CFG 分析（不硬编码 68 点/arity）；T3 依据 entry 通用 ABI facts/兼容集合，T4 仅批准清单；生成物不变量 `prohibited_ea_abi_branch` + identity 扫描。 |
| **P5（review-a-post）** | §4.1 增加 `FaultSiteId`/`StateThunkId`、`FaultSiteDesc.site_id`、`StateThunkDesc{id,site_id,guest...}`；统一调度器 `state_thunk(FaultSiteId, GuestStateSnapshot*)`、每站点内部 `lift_site_thunk_<StateThunkId>(FaultSiteId, GuestStateSnapshot*)`，07 按 site_id 调用、不直接调每站点函数；`FaultSiteInfo`/`FaultSiteDesc` 的 `site_id`/`state_fields`/`state_thunk_id` 对齐；`FaultClass` 归 07、04 为 `FaultAccessClass`，03 只引用不复制。§5.4 增加 12 `Mode`/`CheckPolicy`→07 `FaultPolicy` 投影（Stage0 `Unchecked`/`Stage0_Terminate`；Full `Checked`/07 完整桥值，`FaultPolicy` 由 07 定义、03 只投影）。**保留 A5/A7/A12/A17/A19/A26/A30/A31。** |
| **A12 / review-a M8** | §3.11/§5.4：06 定义唯一 `NormalExitSpecial` call-site override（`call_ea=0x4123C4`+owner+Stage0 disposition）；11 `CrtCallOverride` 引用；03 消费生成分支；12 验证；01 只接退出接缝。S0-6A/B 仍由 06/用户裁；03 不再写“只提供 hook”。 |
| **B3 / R8（review-b-post）** | 03 不引用搜索/descriptor 接口；若后续引用统一 `guest_dispatch_search(view)`（06 生成描述符、07 驱动），03 只生成 frame shape/描述符的 03 侧部分；§5.5 旧节号改为 `AGENTS.md §12.8`；03 未引用 3 参 `call_filter`/`handler.pType`。 |
| **A17 / review-a M4 / review-b M13** | §2.4/§3.10/§3.11/§4.4/§5.4：`__except1/2`/`__raise_exc*`/`__XcptFilter`/`___set_fpsr_sse2` 的生成/保弃/route 只引用 06 per-owner + 09/11 route；M1 默认不生成数学错误 helper、直接到达则 trap/terminate；删除“`__except1/2` 必须保留为 FP 代码”的自行裁决。 |
| **A19 / review-b H1 中的 03 侧** | §3.6/§4.2/§4.4/§5.2/§5.4：Full 默认显式检查（03 按 04 Mode 发 checked helper，失败→`FaultRecord`/07）；Stage0 可 trap/terminate；`checks` 不是仅验证开关；03 的 helper 调用与 04 策略对齐。 |
| **A26 / review-a M1 / review-b M8,N2,N14** | §3.6/§3.7/§4.2/§4.4：`mem_ld*/mem_st*/mem_copy/mem_set/mem_atomic*` 统一到 04 canonical `mem::rd*/wr*/volRd*/volWr*/atomicAdd/atomicXchg/atomicCmpxchg32/64/copy/move/fill`；`_memmove` 用 `move`，`_memcpy` 重叠按 04/11，`rep movs` DF/重叠由 04 方向入口；04 待补 `atomicOr/And`、vol8/16（M1）。 |
| **A30 / review-b M14 / review-a L5** | §3.11/§3.12/§4.4/§5.4：普通 Stage0 生成 TU 关闭 host C++ EH（12 B8）；S0-6B 唯一窄 host try 为显式子配置；Full/可传播 guest 异常函数不得 `-fno-exceptions`；03 不自改 flags。 |
| **A31 / review-b M16 / review-a N1** | §1.4/§3.8/§4.2/§4.3/§4.4/§6.1：03 消费 11 `CrtManifest`/`CrtEntry`/`CrtCallRequirement`/`CrtCallOverride` 与 09 `MathEntry`，02 `GuestAbi`/`CallSiteAbi` 为 ABI 输入；route 真源在 11，不复制；`CrtEntry.host_signature` 与 02 一致；`CrtCallOverride` 的 `NormalExitSpecial` 由 06 定义。 |
| **H4/H8/L4（review-a L4、review-b H4）** | §1.4/§3.8/§3.11/§4.1/§4.4：ABI 术语统一 02 canonical；varargs 用 `arg_area`；**删除**“`__EH_prolog3*`/`__SEH_prolog4` 展开由 03 还是 06 主责”的开放项——03 按 06 `EhEmitPlan`/prologue 规格生成帧 shape，06 负责语义/保弃/route。 |
| **review-b M19 / N10** | §3.12 增加“不发射宿主 RTTI/typeid/dynamic_cast；RTTI 数据不作函数入口/类型实参只是 `g32` 数据”；§3.13/§5.4 `eh_mode` 改为 12 的 `stage0 / full`。 |
| **其它 03 相关中/低条目** | review-a M2（`StackDesc` 归 04/05）不归 03，03 只在 §3.9/§4.3 消费 `FramePlan`；review-a M4/M8 见 A17/A12；review-a L6 见 §3.12；review-b M1（`CrtRoute` 五值）由 11 真源，03 只按 `CrtEntry.route` 消费、不做 06/11 值域映射（§3.8/§4.3）；review-b M8 见 A26；M13 见 A17；M14 见 A30；M16 见 A31；M19 见本表 RTTI 行；H4/H5/H8/L4 见对应行。 |
| **review-a M1/L6、review-b N8/N13** | 04/09/11/12 的 helper 名/route 对齐；03 只发调用、不设第二份 helper/route；§3.12 的 FP 合同仍归 09/12，且适用于 helper/runtime 编译单元（L6）；本模块不单独设 flags。 |

### 9.2 仍待其他模块确认（未处理/依赖）

- **04**：`mem::*` 最终补齐项与 checked helper 名称/返回形状；`atomicOr/And`、`volRd/Wr8/16`、`rep` 方向入口（M1/M8）；`MemCheck`/Mode、`FaultRecord`/`FaultSink` 的最终接口（A2/A19）。
- **07**：`FaultSiteDesc.op_kind` 值域、`GuestStateSnapshot` 字段/质量、`state_thunk(FaultSiteId, GuestStateSnapshot*)` 调度器的最终符号/每站点符号、`StateThunkDesc`/`FaultSiteInfo` 字段对齐、host PC→guest EA 表 schema；Full exact 字段的 P0-1 验证；03 local wrapper 与 07 API 的最终签名；`FaultPolicy` 枚举由 07 定义，03 只投影。
- **06**：`EhEmitPlan` 字段/命名与 prologue/epilogue 规格的最终文本；Stage 0 区块保/弃清单；`NormalExitSpecial` override 的精确形状；S0-6A/B（用户/06 裁决）；完整 EH landing pad/函数属性。
- **12**：B8 的 `stage0`/S0-6B 子配置、`eh_mode`/Mode、`T-EH/T-FP`、host PC 最终表（link map/line 表）与清单 schema。
- **02**：`AbiFacts` 字段名/顺序与消费方式；`CallSiteAbi`/`GuestCallFrame`/`InvokerFn`/`arg_area`/`slot_count` 的最终映射。
- **05**：`FramePlan`/`AbiFacts.stack_base_model`/`frame_unknown` 的迭代收敛；host 栈在 arena 的 W 实验。
- **09/11**：M1/M2 与 helper 名（`fp_*`/`x87_*`）、`MathEntry`/`FpPlan` 到 `CrtRoute` 的映射、`__except1/2`/`__XcptFilter`/`___set_fpsr_sse2` route、`CrtManifest`/`CrtCallOverride` 最终表。
- **08**：RTTI/TypeDescriptor/exception_ptr 的 T/R route 与数据边界（03 只消费正常调用/不作函数入口）。
- **T1 IAT 折叠（01/02/12）**：01 的 IAT 绑定/合成 `guest_fn32` 按需物化、02 的 T1 两形态与数据流证明、12 的直接调用/无 lookup_fn32/invoker 链校验；全部 IAT 使用折叠且无数据读不物化/不写 IAT；7 个 `wsprintfA` IAT 点仅作验证样例。
- **02 通用 Codegen facts / identity 来源**：聚合字段与 03 `AbiFacts` 的关系；生成器身份边界（ABI/arity/FP 宽度/行为选择不得按函数/调用点 EA 或名字）由 12 的生成物扫描/清单校验；外部契约表项来自 10/11 catalog/manifest。
- **A33 `T4Approval` 清单与 host-varargs 标记**：02 的 T0–T5 字段/默认空清单、10/11 的 host-varargs 声明/68 点 arity 与 IAT 站点、12 的未批准 T4 构建期门；`T4Approval` 默认空时所有 T4 站点生成期失败，无自动兜底。
- **AGERC/动态模块**（D13 延后）→ 不阻塞本模块 Stage 0；运行时新代码仍不提供运行时解码，按 01/12 增量生成或 trap。

### 9.3 明确不处理（非本模块 owner）

A1/A2/A3/A4/A6/A8/A9/A10/A11/A13/A14/A15/A16/A18/A20/A21/A22/A23/A24/A25/A27/A28/A29/A32 的语义/数据 owner 在其它模块；03 只在接口处引用其结果（如上），不重复设计，也不改本模块以外的文档/代码。上述“未处理”均是**待对端接口最终名/字段/实验**，不是 03 自行裁决的缺口；任何缺口在生成期按 §5.1 响亮失败，不静默。

