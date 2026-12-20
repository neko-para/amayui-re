# 2026-12-21 lift 范围审计（三审：真 C++ 语义 + 双架构；方向：大规模自动翻译 + 少量局部手动）

> 日期：2026-12-21；基线：`main` @ `6a889a40`。只读审计：未改产品/测试代码、未构建、未跑带写盘的测试。
> **本文件取代同一日期前一版审计中“以 emulator-lift 的 x86 AOT 为基线、只改调用边界”的结论；该结论已撤回。**
> **2026-12-21 当前口径（用户澄清）**：目标为双架构（win x64 + macOS arm64）、大规模自动翻译 + 少量局部手动；90/95 只是方向性描述，不是门槛；C++ 无法直接表达的语义用编译器 intrinsic/项目 soft 呈现；是识别而非模拟；不是通用反汇编器。见 §0.1。
> 审计对象：`apps/age-engine`、`apps/emulator-lift`、`docs/05-redesign/2026-12-17-lift-technical-plan.md` 与
> `2026-12-17-lift-module-design/03-instruction-codegen.md`。

## 0. 当前目标（用户 2026-12-21 再次澄清）

- **最终生成物必须是真 C++ 语义的 C++ 代码**，而不是把 x86 指令逐条翻译成 C++ 语法：
  - 最终代码中**不出现 guest 寄存器文件、EFLAGS、FENV/x87/SSE 控制字等 x86 层状态**；
  - 运算、比较、分支、取整、函数调用都以 C++ 的值/表达式/控制流表达；
  - **目标平台双架构：win x64 + macOS arm64**；C++ 能直接表达的用 C++，无法直接表达的语义用**编译器 intrinsic 或项目 soft 实现**，不依赖 host x87；
  - 这是 C++ 语义的**识别和表达，不是模拟** x86/FPU 状态；
  - 不要求理解原程序在做什么，不重建 C++ 对象/类型/语句结构。
- **调用必须是 C++ 的 typed function call**：C++ 编译出的代码没有“任意参数 call”，那类能力要靠 FFI。
  调用点的 ABI/签名应被探测出来并成为 typed C++ 调用；签名无法确定时 fail closed，不引入 FFI/任意参数派发。
- **不再修改 `apps/emulator-lift` 里基于 x86 的 AOT**：它必须依赖寄存器物化，优化预期不稳定；其执行语义不是
  最终 C++ 代码的语义。可以复制/适配它的 shim 与运行时，但不能把它的 x86 AOT 当作代码生成基线。
- **vtable/函数指针**：
  - 不要求静态解析对象/vtable 目标，也不要求理解 C++ 类型；
  - 翻译成动态函数地址运算/手动 vtable/typed 函数指针分派即可，动态分派本身不是问题，且优于旧 trampoline；
  - 不需要为此建立“对象/vtable 目标解析”这类高层模型。
- 相对“直接 C++ 语义翻译”，额外需要的是：
  1. **ABI 探测**（函数体、调用点）以得到 typed C++ 签名；
  2. **C++ 不可直接表达语义的识别**（例如 x87/SSE/fenv 取整、进位/溢出），但最终要落成 C++ 运算/编译器 intrinsic/项目 soft 实现，不是保留 FENV/x87 状态，也不是 host x87 模拟。
- 因 host stack in arena，`lea`/地址/栈访问仍需额外数值/地址分析；范围限于此，不是高层 C++ 语义重建。
- 预期是：绝大部分指令是 trivial 的 C++ 操作；ABI/调用、C++ 不可直接表达语义、地址/栈/vtable 等少数点需要额外设计，并尽快得到完整函数生成。

### 0.1 语料有限与方向性目标（2026-12-21 当前口径）

- 本项目是面向当前 AGE 语料的 x86→C++ 反汇编/提升，**不是通用反汇编器**；方向是**大规模自动翻译 + 少量局部手动处理**。**90/95 等百分比只是方向性描述，不是验收门槛；不设固定百分比 gate。**
- 默认尽量自动：函数 prologue/epilogue、CFG、ABI/调用、frame/地址、普通指令，以及识别得出的特殊语义（x87/SSE/fenv 取整、atomic、string/div、GS 等）都走自动；**局部手动只用于识别/翻译不出来的函数内局部点**（特殊指令/无法理解的偏移/形态），不默认整函数手写。
- C++ 无法直接表达的语义用**编译器 intrinsic 或项目 soft 实现**呈现；不是 host x87/FENV 模拟。双架构（win x64 + macOS arm64）都要能表达同一语义。
- 手动代码的具体形式后置到实际评估后设计；不预先建整函数 manual list/override 框架。局部手动点仍须保持相同 typed ABI、无 guest 状态；若改到 prologue/epilogue/CFG/ABI/frame，就不算局部点，要作为结构性问题单独报告。
- 度量（报告，不设门）：指令级自动/局部手动份额、结构/prologue-epilogue 自动、函数三桶（FullyAuto/LocalManual/WholeManualOrFail）、spot 数与分布。P0 先冻结目标函数集/分母；语料形态报告建议 whole-game 5,550 functions / 359,160 instructions 并分 game/library，尚未由用户确认。
- 由此，“完整 C++ 语义 / 全部指令 / 完整 EH-SEH / 通用 fenv”不再是目标；此前 90–95/5–10 的固定目标和 40–70/60–90 等近完整语义估算都不作为当前预算，等 P0 + 代表性 spike 后再估。

## 1. 代码与方案审计事实

### 1.1 当前 `age-engine` 的规模

- 起始 `142662fe`（2026-12-17）；触及 `apps/age-engine` 的提交 164 个；源码 156 文件、49,342 行；
  tests 目录 85 个文件、83,448 行；`IMPLEMENTATION_STATUS.md` 明确 WinMain 仍未生成/执行。
- 最近 20 个提交（2026-12-20/21）集中在 analyzer/ABI/call plan/指令接受；没有完整函数生成闭环。
- `src/codegen` 23,592 行；当前唯一生成路径是 **Action IR + P1/P4/P3/A1/P5/P6/P7 + ActionLowerer**；
  旧直接 `CfgEmitter` 已删除。`src/eh` 9,374、`src/abi` 4,436、`src/analysis` 1,741。

### 1.2 生成代码仍是 x86 层翻译（用户观察得到证实）

当前 Action 流水线的生成物/期望输出在现有测试中存在明确的 x86 状态：

- `tests/m1b_lowering_probe.cpp` 期望生成：
  - `u32 r_eax = 0u; u32 r_ecx = 0u; u32 r_edx = 0u;`
  - `f_of = ...`、`f_cf`/`f_zf` 等 flags 变量；
  - `age::engine::mem::rd32(base, r_ecx)`、`lift_fn_1_...` 调用；
  - `return r_eax;` 等。
- `tests/m1b_regression_probe.cpp` 明确检查 `if (f_cf) goto` / `if (f_zf) goto` / `if (f_sf != f_of) goto`。
- `src/codegen/action_lowering.cpp` 在几乎所有值/目的操作数上调用 `out::guest_reg_var(...)`；`action_cpp_lowering.cpp`
  的 CallDirect 路径直接要求 `r_eax` 在 `local_registers` 中。
- `out_model.h` 的 flags 槽是 `f_cf/f_zf/f_sf/f_of`；当前生成的“C++”仍是 x86 寄存器 + EFLAGS 语义的语法包装。
- `apps/age-engine/README.md`/`IMPLEMENTATION_STATUS.md` 也承认：guest 值寄存器建模为函数内局部，flags 按 CFG 物化；
  这是当前实现的语义层级，不是真 C++ 语义。
- 当前源码目录**没有 `src/fp` 模块**，fenv/取整转换尚未实现；更谈不上“不出现 FENV”的 C++ 取整语义。

因此问题不只是“实现太大”，而是**生成语义层级不对**：当前是个 x86-in-C++ 的翻译器，用户要的是 C++ 语义输出。

### 1.3 设计文档与当前实现的偏差

- 2026-12-17 技术方案的 §0/§1.4/§1.7/§1.8/§1.9 目标是“按 C++ 可见语义”，方向是对的；但它仍写：
  - 寄存器/EFLAGS 的 SSA 化（§1.4）；
  - 默认 fenv、x87/SSE 的 per-thread 临时状态（§1.4、§1.7）；
  - 低层 C++ 代码/helper（§1.8）。
  这些表述没有明确禁止最终代码暴露 guest 寄存器/EFLAGS/FENV，当前实现正是按低层形式落地成了 x86 状态翻译。
- `03-instruction-codegen.md` 摘要写“无 guest 寄存器文件 / flags 是值级 SSA / SSA+CFG+flags 活性/指令簇/T1–T5/身份感知 facts”，
  本身已经是完整编译器设计；当前实现又在其上构建 Action IR/P1–P7 流水线。设计既没有约束“最终必须是真 C++ 操作”，
  又把工作量扩成完整 C++ 语义编译器。
- **上一版 2026-12-21 修订中“复用 emulator-lift x86 AOT、仅改调用边界”的建议与 25–40 人日估算作废**：
  它会把 x86 语义和寄存器物化带进新代码，正好违背本次目标；且 25–40 是建立在复用 x86 指令语义上的错误前提。

## 2. 审计分类（按真 C++ 语义目标）

### 2.1 真正必需

1. **真 C++ 语义 emitter**：guest 指令映射为 C++ 值/表达式/语句/控制流；不出现 guest 寄存器、EFLAGS、
   FENV/x87/SSE 控制状态。SSA/寄存器分配/优化交给宿主 C++ 编译器，不再自己搭完整编译器。
2. **ABI 探测**：函数体与调用点；产生 typed C++ 函数签名/参数/返回/cleanup；函数表/取址函数/回调的 typed 信息。
3. **C++ 级调用**：普通 typed C++ 调用；直接调用与 shim 调用都是 typed；函数指针/vtable 通过手动 vtable/
   typed 函数指针动态分派，不静态解析目标，不用 FFI/任意参数派发。
4. **C++ 不可直接表达语义的识别与表达**：把 guest 的 x87/SSE/fenv 取整/控制、进位/溢出等语义识别并翻译成 C++ 运算、
   **编译器 intrinsic 或项目 soft 实现**；最终产物不含 FENV/x87/SSE 控制状态，不依赖 host x87。
5. **host stack in arena / LEA / 地址分析**：取址局部/参数/栈槽、EBP/ESP 相关地址变成 C++ 值/arena handle；
   数值/地址分析只做这一目的。
6. **shim 复制与 boundary 适配**：复制 emulator-lift 的 shim 本体与必要运行时，仅重写 ABI/参数边界为 typed host 调用。
7. **fail closed**：不能以 C++ 语义表达的形态明确拒绝，不退回到寄存器物化/trampoline。

### 2.2 当前方案/代码中多余或方向错误的部分

1. **x86 寄存器/EFLAGS/FENV 输出模型**：`r_eax`/`r_ecx`/`r_edx`、`f_cf/f_zf/f_sf/f_of`、guest memory/FP helpers 以 x86 状态暴露在最终代码——核心错误。
2. **Action IR + P1/P4/P3/A1/P5/P6/P7 + ActionLowerer 的全套编译流水线**：对“大部分指令直接翻译成 C++”是过度基建；
   现有输出模型还把它落成 x86 状态。
3. **静态 vtable/目标解析、call plan 参数语义归属**：不必要；动态手动 vtable/typed 函数指针已经足够，
   且与“不要求理解代码”冲突。
4. **在 emulator-lift 的 x86 AOT 上改/复用代码生成**：已被用户明确否定；会带回寄存器物化和不稳定的优化预期。
5. **01/04/05/06/10/11 的独立运行时全量重写**（loader/memory/threads/EH/shim/CRT）：若可复制 emulator-lift 的现有实现，
   则不应为当前目标重造；当前 `age-engine` 的这部分属于额外基础设施。
6. **FFI/任意参数 ABI-tagged runtime dispatch**：不应作为调用模型；C++ 没有任意参数 call，调用点必须有 typed 签名。
7. **现有 tests 把 `r_eax/f_cf/f_of` 等 x86 状态写成期望输出**：它们是在固化错误语义层级，不能作为目标判据。

### 2.3 缺失/需要重建

1. **真 C++ 语义输出模型/emitter**（当前生成物是 x86 状态翻译）。
2. **flags → C++ 条件/值**的翻译（比较/条件跳转/条件赋值/进位溢出等按 C++ 语义表达，不留 EFLAGS）。
3. **x87/SSE/fenv 取整/控制及进位/溢出等语义 → C++ 运算/编译器 intrinsic/项目 soft**（当前没有 `src/fp`；无最终无 FENV 的 C++ 语义；双架构）。
4. **typed ABI/调用边界**（ABI 探测存在部分基础，但调用模型还绑定 x86 寄存器/静态目标解析）。
5. **typed 动态 vtable/函数指针分派**（手动 vtable + typed function pointer；不静态解析目标）。
6. **一个完整函数的真 C++ 生成闭环**（当前没有）。

## 3. 修正方向

1. **不再修改 emulator-lift 的 x86 AOT**；它是旧的 x86 层实现。可复制 shim/runtime，但不能复用其代码生成或寄存器物化模型。
2. **以 `age-engine` 为真 C++ 语义生成器的载体**：
   - 输出模型/emitter/ABI 边界重写为真 C++ 语义：C++ 值/操作/控制流；无 guest 寄存器/EFLAGS/FENV；
   - 保留/复用 `src/abi`、`src/analysis` 与 decoder/instruction facts 中用于 ABI 探测和指令语义的部分；
   - 删除/停用 Action IR/pass 流水线、静态 vtable/目标解析、guest 寄存器/flags 输出模型（不是继续在其上打补丁）。
3. **调用**：ABI 探测产生 typed C++ 签名；直接/间接调用都通过 typed 函数指针/手动 vtable；
   不解析对象/vtable 目标；不建 FFI/任意参数派发；签名不可确定时拒绝。
4. **C++ 不能直接表达的语义**：x86 取整/FP 控制、进位/溢出等语义在生成期识别，落成 C++ 运算/编译器 intrinsic/项目 soft；最终代码无 FENV/x87/SSE 控制状态，不依赖 host x87；目标是双架构（win x64 / macOS arm64）。
5. **host stack in arena**：`lea`/地址/取址/栈的数值分析保留，但输出为 C++ 值/arena handle；不是 x86 状态。
6. **先做最小真 C++ spike**：一个完整函数，输出中确认没有 `r_eax`/`f_cf`/`f_of`/FENV/eFLAGS，调用为 typed C++；
   再做指令覆盖、C++ 不可直接表达语义的 intrinsic/soft、vtable/函数指针动态分派、shim 边界。

## 4. 估算影响

- 上一版基于“复用 x86 codegen”的 **25–40 人日估算作废**；它没有解决真正的 C++ 语义层级。
- 2026-12-17 的 03 codegen 估算 **30–55 人日** 是基于一个更完整的 C++ 编译器设计（含 Pass A/B、SSA/flags 活性等），
  比旧 x86 复用估算更接近“真 C++ 语义 emitter”的工作量，但那仍是过宽设计（用户已要求控制复杂度）。
- 40–70/60–90 人日是“**近完整**真 C++ 语义”的参考，**不是**当前方向性目标的预算；**不设 90/95 固定门槛**。
  第 0 天先做 **P0 覆盖清点**：冻结目标函数集/分母（语料形态报告建议 whole-game 5,550/359,160 并分 game/library），
  统计指令/形态分布、自动支持面、局部手动点、局部可替换性与结构性问题；不新建 pass/ledger/registry。
  没有清点前不报新的固定工期；EH/SEH 的 50–90 人日不是本目标默认预算。
- 先做 2–3 天的“无 x86 状态的真 C++ 输出”spike（flags→C++、typed call、手动 vtable、C++ 不可直接表达语义的 intrinsic/soft），
  再按 P0 清点决定自动支持面与工期。

## 5. 已确认与仍待定

**已确认**：`age-engine` 为当前 C++ 语义线；不修改 `emulator-lift` 的 x86 AOT；双架构（win x64 + macOS arm64）；无 host x87，C++ 不能直接表达的语义用编译器 intrinsic/项目 soft；识别而非模拟；自动大规模 + 少量局部手动；无 guest 寄存器/EFLAGS/FENV，调用必须 typed，vtable/函数指针走动态 typed 分派、不用 FFI；不设 90/95 固定门槛。用户已授权清理 `age-engine` 旧代码并做 **ABI-only 原型**（不生成函数体）。

**仍待定（不阻塞 ABI-only 原型；内部代码生成前需要定）**：
1. 统计口径/目标集合（whole-game 5,550/359,160 是语料报告建议，尚非最终分母；无固定百分比 gate）；
2. typed 间接调用/vtable 的精确契约（typed function pointer/手动 vtable 的表表示、签名不足时 fail closed）；
3. EH/SEH 结构性语义如何按“识别/表达”（C++ EH/编译器 intrinsic/soft）处理；
4. shim/runtime 的 per-API 复用矩阵与边界；
5. 双架构下 intrinsic/soft 实现的具体策略与可用性。

---

本审计只做范围/方向判断，不修改产品代码。详细修订见
[`2026-12-21-lift-technical-plan-revision.md`](2026-12-21-lift-technical-plan-revision.md)。
