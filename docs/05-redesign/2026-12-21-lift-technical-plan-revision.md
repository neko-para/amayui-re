# 2026-12-21 lift 技术方案修订（三审：真 C++ 语义 + 双架构；方向：大规模自动翻译 + 少量局部手动）

> 依据：`2026-12-21-lift-plan-audit.md`（三审，基线 `main @ 6a889a40`）。
> 本文件**取代同一日期前一版修订中“复用 emulator-lift 的 x86 AOT、只改调用边界”的方向**；该方向已按用户澄清撤回。
> 结论只写入本文档/审计，不写入 goal；用户已确认 `age-engine` 为当前 C++ 语义线，并授权清理与 **ABI-only 原型**（不生成函数体）；不修改 `emulator-lift` 的 x86 AOT。
> **2026-12-21 当前口径（用户澄清）**：目标是**双架构（win x64 + macOS arm64）**和大规模自动翻译 + 少量局部手动；**90/95 只是方向性描述，不是门槛**；所有 C++ 无法直接表达的语义用**编译器 intrinsic 或项目 soft 实现**呈现；这是 C++ 语义的**识别与表达，不是模拟 x86/host x87**。见 §0.1。
>
> **2026-12-21 后续澄清（覆盖本文中任何把“完整 CFG / 类型 / 对象重建”写成前置或任务的表述）**：
> - `age-engine` 就是**无 trampoline 的 C++ 执行模型**本身；不回到/不扩展 x86 AOT、D-ABI 或通用派发器。
> - **不重建高层 CFG、不重建类型/对象/类布局、不做 decompiler 式源结构恢复**；这些都不是本轮或后续的前置任务，不再投入。ABI 分析内部所需的局部 CFG/liveness 事实只是分析手段，不等于重建完整 CFG，也不是 body codegen 的先决条件。
> - 对象/数据一律用 **opaque byte arena + 句柄**表达；大部分 x86 指令可以直接降低为 C++ 值/内存操作，**允许逐指令 lowering**；仍不产生 guest 寄存器/EFLAGS/FENV/x87/SSE 状态。
> - 需要保留的“类型”只在**调用边界**：函数 ABI 签名、调用点/函数指针/vtable 槽的 C++ 签名。函数指针是 typed host callable/句柄表；直接调用或 typed 间接调用，**不使用 FFI、不在调用点解析 EA、不经过 trampoline**。
> - 一个 C++ 调用点只有一个签名；若发现无法用 typed C++/无 FFI 表示的调用点，作为单独不兼容项报告，不引入派发器/trampoline。
> - 已冻结 ABI skeleton 目标集合为 whole-game **5,550 组**（3,813 proc + 1,676 collapsed owner + 61 label-only；CHUNK 归 owner），包含 collapsed/library；ABI 签名 manual override 已作为 ABI 层能力存在，不等于 body 整函数手写。

## 0. 目标与输出契约

- 产物是**可编译的 C++ 源码**：用 C++ 值/内存/调用表达 guest 语义，不产生 guest 寄存器/EFLAGS/FENV 状态；**允许逐指令降低为 C++ 操作**，不要求恢复高层 CFG、类型、类/对象布局或源程序结构，也不是模拟 x86/FPU 状态。
- **目标平台是双架构：win x64 + macOS arm64**。生成代码与 helper 不依赖 host x87；C++ 能表达的内容用 C++ 语义，C++ 无法直接表达的语义用**编译器 intrinsic 或项目 soft 实现**，两者都是 C++ 语义的呈现。
- 最终生成的 C++ 代码中**不得出现**：
  - guest 寄存器文件/`r_eax`/`r_ecx` 等 x86 状态；
  - EFLAGS 变量（`f_cf`/`f_zf`/`f_sf`/`f_of` 等）；
  - FENV/x87/SSE 控制字/状态（`fldcw`/`fnstcw`/MXCSR 等）。
- 允许/要求的是 C++ 层面的值、表达式、控制流、函数调用，以及 C++ 无法直接表达时使用的编译器 intrinsic/soft 实现：
  - 比较/分支/条件赋值用 C++ 条件表达；需要进位/溢出等 C++ 不能直接表达的语义，用 C++ 值/表达式、编译器 intrinsic 或 soft helper，不留 EFLAGS 状态；
  - x87/SSE/fenv 等指令的取整/转换/数值语义要**识别**并落成 C++ 操作、编译器 intrinsic 或 soft 实现，不保留/不模拟 FENV/x87/SSE 状态；
  - guest 函数是 host C++ 函数，函数体由宿主 C++ 编译器做寄存器/SSA/优化；不再自己搭完整 C++ 编译器。
- **这是识别而非模拟**：识别 guest 指令/idiom 的语义，输出 C++ 操作/类型/调用/intrinsic/soft 实现；不运行时模拟 x86 寄存器、EFLAGS、FENV/x87/SSE 状态。
- **调用必须是 typed C++ call**：C++ 源码没有任意参数调用；需要 ABI 探测给出调用点/函数签名，
  签名无法确定时拒绝，不引入 FFI/任意参数运行时派发。
- 不要求理解原程序的对象/类型/高层语义；不重建 C++ 类/类型/对象布局。

### 0.1 语料有限与方向性目标（2026-12-21 当前口径）

- 本项目不是通用反汇编器；方向是**大规模自动翻译 + 少量局部手动处理**。**90/95 等百分比只是方向性描述，不是验收门槛；不设固定百分比 gate。**
- 默认尽量自动：函数 prologue/epilogue、函数边界/必要的控制转移、ABI/调用、frame/地址、普通指令，以及识别得出的特殊语义（x87/SSE/fenv 取整、atomic、string/div、GS 等）都应走自动；**局部手动只用于识别/翻译不出来的函数内局部点**（特殊指令/无法理解的偏移/形态），不默认整函数手写。不把“完整 CFG 重建”列为任务或前置；控制流可按指令/块直接降低为 C++ 分支/标签。
- C++ 无法直接表达的语义（如 x87 80-bit、x87/SSE 取整模式、进位/溢出等）用**编译器 intrinsic 或项目 soft 实现**表达；不是 host x87/FENV 模拟，也不是默认局部手动。双架构（win x64 + macOS arm64）都要能呈现这些语义。
- ABI 签名层的 manual override 已作为 ABI 层能力存在（一次性 ABI 探测/签名补齐，不等同于 body 整函数手写）。**body 的局部手动形式仍后置**；不把整函数手写作为默认。局部手动点仍须保持相同 typed ABI、无 guest 状态；如果手动改到 prologue/epilogue/调用签名/ABI/frame，就不能算局部点，要作为结构性问题单独报告。
- 度量（报告，不设门）：指令级自动/局部手动份额、结构/prologue-epilogue 自动率、函数三桶（FullyAuto/LocalManual/WholeManualOrFail）、局部 spot 数与分布。目标集合已按用户确认采用 whole-game **5,550 组**（3,813 proc + 1,676 collapsed owner + 61 label-only，CHUNK 归 owner）；ABI skeleton 已覆盖该全量，body 生成目标同集合，后续不再把 collapsed/library 排除在外。
- 此前 90–95/5–10 的固定目标、40–70/60–90 等近完整语义估算都不作为当前预算；等 P0 和代表性 spike 后再估。EH/SEH 是 C++ 语义的结构性部分，需按识别/表达原则另行评估，不能用 x86 模拟替代。

## 1. 不做什么：撤回 x86 AOT 基线

- **不再修改 `apps/emulator-lift` 的基于 x86 的 AOT**：它依赖寄存器物化与不稳定的优化预期，是旧的 x86 层实现；
  不能把它的 codegen 或状态模型作为新 C++ 语义的基线。
- 可以复制/适配 `emulator-lift` 的 **shim 本体、loader/memory/runtime、必要平台层**；
  但不为这个目标保留其 AOT 寄存器/入口/派发机制。
- 上一版 2026-12-21 审计中“复用 emulator-lift x86 AOT、仅重写调用边界”的建议和 25–40 人日估算作废。

## 2. 最小架构

```text
x86 guest 指令/函数
        │
        ├─ function 发现/边界 + ABI 探测（函数体 + 调用点）
        ├─ 地址/栈分析：host stack in arena / LEA / 取址局部
        ├─ C++ 不可直接表达的语义识别（x87/SSE/fenv 取整、进位等 → 编译器 intrinsic / soft；非 host x87 模拟）
        │
        ▼
 真 C++ 语义 emitter（值/表达式/控制流/typed call；无 EFLAGS/FENV/guest 寄存器）
        │
        ├─ 直接调用 → typed host C++ 函数
        ├─ shim 调用 → 复制/适配的 shim，typed 参数边界
        ├─ 函数指针/vtable → opaque handle / typed function pointer 表
        ▼
 目标平台 C++ 编译器（win x64 / macOS arm64） → 生成函数
```

### 2.1 C++ 语义输出（核心）

- 每条 guest 指令按指令/块翻译为 C++ 值/表达式/控制流（允许逐指令 lowering；不要求恢复高层 CFG/表达式/类型/对象结构）；**不产生** guest 寄存器/EFLAGS/FENV/x87/SSE 状态的 C++ 变量。
- 对象/数据用 opaque byte arena + 句柄/地址表示；字段访问用偏移/宽度/内存 helper，不重建结构体/类/布局。
- C++ 编译器负责函数内 SSA、寄存器分配、常量折叠和优化；我们不复制这些编译器能力。
- flags 只在需要其语义时以 C++ 表达式/局部值出现（比较、条件、进位/溢出 helper），不作为 EFLAGS 状态跨指令存活。
- 取整/conversion 等 x86 语义要识别并表达为 C++ 运算；C++ 不能直接表达的语义用编译器 intrinsic 或项目 soft 实现；最终源码没有 guest 寄存器/EFLAGS/FENV/x87/SSE 状态，也不依赖 host x87。
- `host stack in arena`/LEA/地址逃逸等只生成 C++ 值/arena handle/内存 helper，不生成 x86 寄存器模型。

### 2.2 ABI 与调用

- ABI 探测：
  - 函数体：参数、返回、cleanup、callee-saved/被调用者保存约定、栈布局；
  - 调用点：调用约定、实际参数/返回、cleanup、直接/间接/签名。
- 直接调用/ shim 调用生成普通 typed C++ 调用。
- 函数指针/vtable：不解析静态目标、不推断对象/类/类型；按调用点签名构造 typed function pointer / opaque handle 表，调用点做 typed 间接调用；不查 EA、不经过 trampoline。
  vtable/函数地址的加载和运算按 C++ 指针/整数操作翻译；目标由运行期句柄/函数指针值决定。对象数据仍是不透明 arena。
- 不建立“guest ABI 标签 + 任意参数列表”的 FFI 派发器；不能确定 typed 签名就 fail closed。

### 2.3 C++ 不能直接表达的语义：编译器 intrinsic / soft 实现

- 识别 x86 的取整/控制字 idioms（如 `fldcw/fnstcw` 与相关 cast/转换）以及进位/溢出、x87/SSE 数值等语义；**不是**模拟 host x87/FENV，也不是保留 guest FPU 状态。
- C++ 能直接表达的内容用 C++ 运算/类型；C++ 不能直接表达的语义用**编译器 intrinsic 或项目 soft 实现**，在双架构（win x64 / macOS arm64）上呈现同一语义。
- 具体 helper 形态（C++ 标准库 / 编译器 intrinsic / soft 整数或 FP 实现）按目标语料与平台确认；当前 `age-engine` 没有 `src/fp`，这是缺失项。

### 2.4 shim

- 尽量复制 `emulator-lift` 的 shim 本体和必要运行时；
- 只重写 shim 边界的 ABI/参数处理，使其变成 typed C++ host 调用；shim 本体不理解 C++ 对象语义。

### 2.5 局部手动（少量；无固定百分比）

- **默认自动**：函数 prologue/epilogue、函数边界/必要的控制转移、ABI/调用、frame/地址和普通指令仍由自动 emitter 生成；不是整函数手写；“控制转移”按指令/块直接降低为 C++ 分支/标签，**不重建完整 CFG**。
- **局部手动**只用于识别/翻译不出来的函数内局部点（特殊指令/无法理解的偏移/形态）；必须保持相同 typed ABI、无 guest 状态，并用 C++/编译器 intrinsic/soft 表达语义。
- 若手动改动到 prologue/epilogue、调用/ABI 或 frame，就不再是局部点，要作为结构性问题（`WholeManualOrFail`）单独报告，不能算作“少量手动处理”。
- ABI 签名层的 manual override 已存在（一次性 ABI 探测）；**body 的局部手动形式后置**，不预先建整函数 body manual 框架，不静默跳过，不用 x86 状态替代。

## 3. 明确不做

- 不修改/继承 `emulator-lift` 的 x86 AOT codegen 或寄存器物化/入口派发；
- 不生成 guest 寄存器、EFLAGS、FENV/x87/SSE 控制状态的 C++ 变量；
- 不做 Action IR + P1/P4/P3/A1/P5/P6/P7 + ActionLowerer 的完整编译流水线；
- 不做静态 vtable/对象/vtable-slot 目标解析、call-arg 语义归属、early-push/this-setup/local-address 语义归属；
- 不做 FFI/任意参数 ABI-tagged 调用派发；
- 不做高层 CFG 重建、类型/对象/类布局重建、decompiler 式源结构恢复；不做目标 EA 解析/多 ABI 派发器/trampoline；
- 不重建 01–12 全套 runtime（可复制/适配现有 shim/loader/memory/runtime 的部分）；
- EH/SEH 语义仍须按“识别/表达”处理（C++ EH/编译器 intrinsic/soft），不是 x86 状态模拟；其结构性的实现范围/成本另评估，不默认局部手动；
- 不新增 pass/ledger/coverage/诊断/模块数据/registry/ActionKind 等基建。

## 4. 现有 `age-engine` 的处置

- **保留/评估**：`src/abi`、`src/analysis`、decoder/instruction facts 中 ABI 探测和指令语义素材；
  现有 ABI 模型/函数表的基础。
- **重写/停用**：`src/codegen` 的 Action IR/pass 流水线、guest 寄存器/flags 输出模型、静态 vtable/call-plan 解析、
  action/out lowering；这些是把 x86 状态写进 C++ 的部分，需按真 C++ 语义重建。
- **缺失**：真 C++ 语义 emitter、flags→C++ 条件、x87/SSE/fenv 等不可直接表达语义→C++/intrinsic/soft、typed vtable/函数指针分派、完整函数闭环。
- **不修改** `emulator-lift` 的 x86 AOT；可按需复制 shim/runtime 到新项目。

## 5. 里程碑与估算（先做清理/ABI-only 原型，不按“完整语义”预算）

**当前已授权下一步**：清理 `age-engine` 的无关旧代码，并用小 seed（如 WinMain 直接调用闭包）做一个 **ABI-only 原型**，验证“函数发现 → 解码 → ABI 探测 → typed 签名/ABI facts”流程；不做内部代码生成、不执行 WinMain。ABI skeleton 现已覆盖冻结的 5,550 组目标（含 collapsed/library），ABI 层已铺到全量；body emitter/runtime 仍后置。

**P0 覆盖清点**：目标函数集已按用户确认冻结为 whole-game **5,550 组**（3,813 proc + 1,676 collapsed owner + 61 label-only，CHUNK 归 owner；分 game/library）；统计指令/形态分布、自动支持面、局部手动点和结构性问题；不做固定百分比 gate，不新建 pass/ledger/registry。**先看这份清点，再给工期。**

| 里程碑 | 粗估（P0 后校准） |
|---|---|
| P0 冻结目标集合/分母 + 覆盖/局部手动点/局部可替换性清点 | 以实际为准 |
| P1 真 C++ 语义 emitter + 一个完整简单函数（无 x86 状态、typed call、识别取整语义） | 先做 2–3 天 spike；通过后按清点估 |
| P2 常见 ABI/typed 调用边界 + typed vtable/函数指针句柄表 + C++ 不可直接表达语义的 intrinsic/soft + host stack/LEA | P0 后估 |
| P3 目标闭包自动覆盖报告（指令级/函数级/局部 spot/三桶），列出残留局部手动与结构例外 | P0 后估；不设固定阈值 |
| P4 启动链/CRT/EH/shims；残留局部手动点/结构例外补齐 | 另评；按识别/表达原则处理 EH/SEH |

**估算声明**：上一版基于 x86 codegen 复用的 25–40 人日已作废。40–70/60–90 是“近完整真 C++ 语义”的参考，
不是当前方向性目标的预算；**不设 90/95 等固定门槛**。P0 覆盖清点和代表性 spike 后再估；EH/SEH 50–90 人日不是默认预算。

## 6. 已确认与仍待定

**已确认**：`age-engine` 是当前 C++ 语义线，且就是无 trampoline 的 C++ 执行模型；不修改 `emulator-lift` 的 x86 AOT；双架构（win x64 + macOS arm64）；无 host x87，C++ 不能直接表达的语义用编译器 intrinsic/项目 soft；识别而非模拟；自动大规模 + 少量局部手动；不设 90/95 固定门槛；清理与 ABI-only 原型已授权；**不做高层 CFG/类型/对象重建**；对象用 opaque arena/句柄；ABI 只保留函数/调用点签名与 typed function pointer；无 FFI/无 trampoline；目标集合采用 whole-game 5,550。

**仍待定（不阻塞 ABI-only 原型；内部代码生成前需要定）**：
1. 目标集合细节/统计（whole-game 5,550 已确认纳入；game/library 的分列与 body 覆盖/局部手动统计待 P0；无固定百分比 gate）；
2. typed 间接调用/vtable 的精确契约（typed function pointer/opaque handle 表的表表示、签名不足时 fail closed）；
3. EH/SEH 结构性语义如何按“识别/表达”（C++ EH/编译器 intrinsic/soft）处理；
4. shim/runtime 的 per-API 复用矩阵与边界；
5. 双架构下 intrinsic/soft 实现的具体策略与可用性。

## 7. 已有算法/方法结论（2026-12-21 技术调研）

调研报告：`docs/05-redesign/2026-12-21-lift-evidence/disasm-research.md`（归档快照，非稳定 truth；以下为其结论摘要）。

- **ABI 探测是成熟的数据流问题，不需要从零设计。** ABI-only 所需的最小集合是：函数边界/必要的局部控制流与 liveness 事实、栈/帧 abstract interpretation、entry live-in、栈参数读写、reaching definitions、normal return/`ret imm`、call-site/返回使用事实、以及基于约束的调用约定推断；这里的局部 CFG/liveness 只是分析事实，不是全程序 CFG 重建，也不是 body codegen 的前置。不需要全 SSA、dominators、源码类型恢复或 decompiler-style variable merging。当前 `AbiFacts → AbiEvidence/policy → AbiInference` 的分离方向正确，应补事实而不是换 decompiler。
- **后续函数体生成**需要函数内的 value/flag graph、flag liveness/condition fusion 和 idiom recognition；仍不需要通用 decompiler。SSA/寄存器分配/优化由宿主 C++ 编译器负责；guest registers/EFLAGS 只存在于分析域；guest memory 作为不透明 helper 边界，不做 memory SSA/points-to、不做源变量/类型/结构恢复。
- **复用现有 decoder 与 ABI 事实/推断层**；Ghidra/IDA/Binary Ninja/RetDec/angr 等应作为离线 oracle/算法来源，不作为产品内嵌 decompiler；解码器不替换。
- **x87/SSE/fenv 与 C++ 不能直接表达的语义**参考 SoftFloat 等 value-level 实现（80-bit、舍入、异常），但必须包装成显式 mode/值返回的 helper，不能把全局 FENV 状态暴露为 guest 状态。
- **下一轮 ABI 原型增强**：增加 backward liveness/栈槽 reaching-definitions、caller/callee 双侧证据与 `unused`/`extra args`/return-use 对比、EH 隔离、import/thunk 分类、多签名 variant；间接/vtable 签名没有 typed table/contract 时继续 unresolved，不能从 target 猜测或 FFI 兜底。
- **主要边界风险**：间接/vtable typed 契约、EH/SEH funclet/filter、varargs/sret/`this`、x87/FP 异常语义、guest x86 与 host win-x64/macOS-arm64 ABI/layout 差异，以及 C++ UB 与编译器优化对 liveness 证据的影响。这些应在后续代码生成前的设计和 P0 中显式处理。

---

相关审计证据见 [`2026-12-21-lift-plan-audit.md`](2026-12-21-lift-plan-audit.md)。
