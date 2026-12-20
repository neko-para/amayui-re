# 新 lift 技术方案：x64 宿主上按 C++ 语义执行（2026-12-17 汇总存档）

> **状态**：2026-12-17 讨论汇总，**尚未实现**；不是实现报告，也不是旧 AOT v13 / D-ABI 方案的增量修订。旧方案及其工作（`%st`/canonical、入口派发表、组件分区/promote、BAIL/HANDOFF、trampoline、C1b 等）不自动成为本方案的前提。
> 本文件只记录新方案的设计口径；旧模型的实现进度、需求单状态与产物读数不在此重复。
>
> **修订（2026-12-17 追加）**：生成形态定为**低层 C++ 代码**，由宿主 C++ 编译器编译（不是源码级 C++ 反编译，也不是直接把 LLVM IR 作为主产物）；异常跨函数/跨 shim 的展开由宿主 ABI/unwinder 负责（§1.6、§1.8）。
>
> **2026-12-21 三审修订**：当前目标是真 C++ 语义输出、双架构（win x64 + macOS arm64）；方向为大规模自动翻译 + 少量局部手动，识别而非模拟，C++ 无法直接表达的语义用编译器 intrinsic/项目 soft；无 guest 寄存器/EFLAGS/FENV，调用是 typed C++，vtable/函数指针走动态 typed 分派；ABI 探测、C++ 不可直接表达语义的识别、host stack in arena/LEA 为额外分析；不追求通用反汇编器，不设 90/95 固定门槛；不再以 `apps/emulator-lift` 的 x86 AOT 为 codegen 基线。现行范围、现有代码审计与最小路线见 [2026-12-21-lift-technical-plan-revision.md](2026-12-21-lift-technical-plan-revision.md) 与 [2026-12-21-lift-plan-audit.md](2026-12-21-lift-plan-audit.md)。本文件保留为 2026-12-17 讨论存档；与本次修订冲突处，以 2026-12-21 三审修订为准。

---

## 0. 定位

新方案不再是"在 x64 上模拟一台完整的 x86 机器"；它是把一个由 C++ 编译出的目标程序放到 x64 宿主上执行，模拟 **C++ 标准规定的可见语义**，而不是完整的 x86 指令/UB 语义。

- **目标程序**：MSVC x86-32 编译出的程序（4G 地址空间、32 位指针、x86 调用约定等是它的实现产物）。
- **宿主**：x64；函数与调用使用 host ABI；可以依赖 C++ 程序自身符合 C++ 语义/编译器生成形态这一前提。
- **函数级模型**：guest 函数翻译成真正的 host 函数；局部变量是 host 的局部变量/SSA 值；函数间只通过 host ABI 的参数/返回值传递；不再有 per-function `%st`/canonical 状态、入口派发表或 trampoline。
- **只负责 C++ 可见语义**：未定义行为、编译器不会生成的任意指令序列、任意中段跳转、栈回溯、自修改代码、非 ABI 要求的精确 EFLAGS 等，不要求模拟；遇到不支持的形态就 abort。
- **生成形态**：低层 C++ 代码（§1.8）；所有 guest 函数最终是标准 host ABI 函数，调用约定/codegen/异常展开由宿主 C++ 编译器与宿主 ABI 承担。

---

## 1. 已定口径（2026-12-17）

### 1.1 地址空间与 handle

- 4G guest 地址空间已经能分配，直接作为 guest 的线性地址空间使用：**4G 基址 + 32 位 guest handle**。
- 所有 guest 指针/地址都是 **32 位 handle**；不做到 host 指针的 bitness 扩张，不把 64 位宿主指针存进 guest 内存。
- 访存统一翻译为 `host_address = base + guest_handle`；`lea` 等地址运算保持 32 位运算，翻译器要识别"这是地址运算"而不是把它当成普通整数或访存。
- **有效地址运算**保证正确；越界、非法指针算术、悬垂指针、数据竞争等本来属于 UB 的用法不要求模拟。
- 基址是全局语义；guest 线程上下文用 `thread_local`。

### 1.2 函数、调用约定与 host ABI

- guest 函数就是 host 函数：函数体、局部变量、参数、返回值、调用/返回、回调都按 host ABI 表达。
- cdecl / stdcall / fastcall / thiscall 等 **只是"调用函数并传参"的不同形态**；翻译器按调用点分析出的参数位置/返回方式/栈清理，lower 成 host ABI 调用。分析结果是函数的调用约定属性。
- 跨函数边界只通过 host ABI 的参数/返回值传递；**不再因为"被调方能看到调用方的某个寄存器值"而依赖隐式状态**。
- 调用 shim 就是一次真正的 host call，不经过 trampoline/入口表转发。
- 宿主 shim 接口使用 32 位 handle 类型（不能把宿主 `void*`/`size_t` 放进 guest 可见结构）；guest 内存通过基址访问。
- 不使用宿主系统库来实现 guest 对象/内存：guest 的 4G 对象不能放进宿主 64 位标准库容器里。guest 的 CRT/STL 代码按目标代码处理；必要时由我们提供 handle-aware 的等价运行时，但这不是翻译器的前提。

### 1.3 栈、局部变量与取地址

- 栈帧放在 4G 区域内（进入 lifted 代码前让宿主栈指针指向该区域）。翻译后**不存在 guest ESP/EBP 状态**；guest 的 ESP/EBP 只是编译器生成的寻址痕迹，局部变量变为 host 的局部变量/SSA 值。
- 只有"取地址"的局部变量/参数/`this` 必须在 4G arena 内有稳定内存位置；此时取 host 地址的低 32 位作为 guest handle（要求 4G 基址 4G 对齐，且 guest 可见对象都在 arena 内）。其余局部变量可以完全 SSA 化/寄存器化。
- host ABI 的栈帧维护信息（返回地址、保存的寄存器等）不是 guest 可见对象；C++ 代码按有效对象访问时不会碰到它们。
- `alloca`/VLA、`va_list`/变参、inline asm、stack probe、显式读写 ESP/EBP 的代码需要机械识别；不属于编译器规范模式或识别不了的，abort/单独评估。

### 1.4 寄存器、SSA、线程状态

- 函数内寄存器全部 SSA 化；EFLAGS 也按需 SSA 化（比较/进位/溢出等按定义算出）。
- 跨函数只走 host ABI；不再保留"逐函数保存/恢复 guest 寄存器现场"的模型。
- x87/SSE 等少数难以完全 SSA 化的内容允许用 per-thread 的临时全局状态；除此之外不靠全局寄存器状态传递语义。
- **目标程序只有唯一一个简单线程**（本轮前提）；线程相关的 guest ctx 用 `thread_local`，基址/系统上下文是全局语义；内存序/原子可以在单线程前提上简化或特殊处理，但 `volatile`/显式原子访问的 C++ 可见语义仍要保留。

### 1.5 控制流与函数边界

- 按**真正的函数**处理；函数边界由被调用的函数入口决定，不再用组件/root/promote 去切分函数。
- 不在函数中段随意跳转。所有"调用时完全未知"的目标，都必须来自前面**取函数地址**的取值：运行时用 guest EA → native 函数指针的机械查表；查不到（含跳到函数中段的地址）就 abort。
- 唯一的规范化"函数中段进入"是 C++ 异常处理的 landing pad/funclet；它属于同一函数内的异常路径，不作为 guest 函数入口。
- 回调（包括 shim 回调 guest）同样通过函数地址表/真正的 host call 进入，不靠入口派发表。

### 1.6 异常

- **标准 C++ 异常链翻译成 host 异常**。目标二进制里预期只有 C++ 库/标准库使用异常，且是高度规范化、固定化的代码；翻译按 MSVC 生成的 EH 元数据做模式识别，不要求模拟完整 x86 SEH 指令语义。
- **跨函数异常传播/展开由宿主 ABI/unwinder 负责**：所有生成函数按 host ABI 编译并带宿主展开信息；异常穿过无 EH 元数据的帧、或跨 shim/函数边界时，由宿主 unwinder 逐帧展开。不需要我们维护 guest 调用链/SEH 链，也不需要 BAIL/HANDOFF 式的逐帧续接。
- 每函数机械判定的是"**有没有 EH 清理/catch 动作**"，而不是猜它支不支持异常：
  - 有 EH 元数据：`FuncInfo` / `TryBlockMap` / `HandlerType`（`.data` EH 表）、序言里的 EH 注册 / `___CxxFrameHandler3` / `_except_handler3`、`__unwind`/`__catch$`/`__unwindfunclet$` funclet、catch/finally 块等；
  - 无 EH 元数据的函数：C 风格、无清理动作；异常穿过它时由 host unwinder 展开宿主帧即可。
- 翻译模式：
  - guest `throw` / `_CxxThrowException` → host 异常（异常对象/类型描述使用 guest handle，不暴露宿主指针）；
  - guest catch / `HandlerType` → host 异常处理/landing pad，按 guest 类型描述（RTTI/类型名）匹配；`catch(...)` 为 catch-all；
  - guest cleanup / unwind funclet → host 清理路径，调用对应的 guest 析构/清理函数；这些本来就是普通函数调用；
  - guest EH 运行时（`___CxxFrameHandler3`、`RtlUnwind`、用于 C++ EH 的 `RaiseException` 等）不再按指令翻译，由宿主 C++ 编译器/异常运行时替代；
  - `std::exception_ptr` / `current_exception` / rethrow / nested 等标准库规范模式，在 host 异常运行时中映射；
  - 识别不了的 EH 模式、或异常要穿过的帧缺少可翻译的清理信息：响亮 abort，不静默跳过。
- 异常 cleanup 的来源是 **guest 原有的 EH 元数据/unwind funclet 调用链**；不需要模拟 ESP/EBP/SEH 链。funclet 里原本按 frame offset 访问对象的部分，翻译时映射到对应的 host 局部变量/物化对象；属于帧操作/SEH 注册的指令丢弃（host 异常机制接管）。
- 生成 C++ 时，landing pad/清理表/异常表由宿主 C++ 编译器生成；我们负责把 guest EH 元数据映射成对应的 cleanup/catch 代码。catch 类型匹配可映射成宿主 C++ 异常类型，或用统一的 guest 异常对象 + catch-all/手工匹配/重抛；逐帧展开仍由宿主 unwinder 完成。
- **非 C++ 的 SEH/硬件异常**不属于 C++ 标准语义：除 WndProc 的特殊退出路径（Quit 路径）保留支持外，其余触发即 crash；Quit 路径中若走 C++ 异常链，按标准 C++ 异常翻译。是否确实“异常只在标准库”要用 EH 元数据清点确认（见 §3）。

### 1.7 浮点

- 浮点语义统一退化为 **double**：不再保留 x87 80 位扩展精度/控制字差异；使用默认 fenv（不模拟舍入模式/FP 异常标志）。
- 对象存储宽度仍按 MSVC x86 的 C++ 数据模型理解：`float` 4 字节、`double`/`long double` 8 字节（MSVC x86 的 `long double` 本来就是 8 字节）；"统一 double"指求值精度/FP 语义不再保留 x87 扩展精度，不是把 `float` 的存储扩大成 8 字节。
- x87/SSE 若需要临时状态，使用 per-thread 全局状态。

### 1.8 生成目标：低层 C++ 代码

- **2026-12-17 追加决定**：源端产物是**低层 C++ 代码**，由宿主 C++ 编译器编译成 host 代码；不是源码级 C++ 反编译（不要求恢复原始类/类型层次/可读结构），也不是把 LLVM IR 作为主产物。
- 形态：
  - 每个 guest 函数 → 一个 host ABI 的 C++ 函数；
  - 基本块用 `goto`/`switch` 等控制流表达；
  - 局部变量/参数/`this` 是 C++ 局部变量或值；取地址时物化到 4G arena（§1.3）；
  - guest 句柄用 32 位整数类型；访存通过 arena + handle 的 helper（字节级/`memcpy`/volatile）；
  - guest 异常按 §1.6 翻译成宿主 C++ 异常/landing pad/cleanup；
  - shim/函数指针/COM 的调用目标解析按 §1.5 的函数地址表；调用本身是 host ABI 调用。
- 宿主 C++ 编译器负责：host 调用约定/codegen、栈帧/寄存器分配、C++ 异常的展开表和 landing pad、跨函数/跨 shim 的异常展开，以及该宿主平台默认 ABI 细节。所有生成函数按 host ABI 编译并开启宿主展开信息。
- 指令语义以 C++ 表达式/内建或小 helper 表达：整数/位运算/比较/分支、访存、SSE/SSE2 向量（使用宿主编译器的向量扩展/内建，不能用的走 helper）、原子（单线程前提可简化）、位扫描/bswap/`rep movs` 类等；x87/SSE 等需要 per-thread 临时状态或 helper；没有精确语义的指令 helper 或 abort。
- 不使用宿主系统库承载 guest 对象：guest 的 4G 对象不放进宿主 64 位标准库容器；guest 的 CRT/STL 代码按目标代码翻译或由 handle-aware 等价运行时实现。
- 指令/形态覆盖范围需要按目标语料做一次清点（见 §3）：哪些能直接用 C++ 表达、哪些需要临时状态/helper、哪些 abort；不在文档里预先写死。
- LLVM IR 只是宿主 C++ 编译器的内部中间产物；不以“手写 LLVM IR 作为主产物”为路线。不使用 guest 入口派发表/trampoline。

### 1.9 C++ / 对象模型

- 翻译器**不以理解 C++ 类型/对象布局为输入**：访存按字节翻译，调用按 ABI 翻译；结构体布局由 guest 代码自身保留，跨 shim/COM/Win32 边界处按 32 位 guest 布局定义（其中函数指针是 32 位 handle）。
- 生成代码不承担 C++ 构造/析构的隐藏语义：构造/析构是源程序里的显式函数调用，照常翻译；只有异常展开时需要执行 EH 元数据里的 cleanup/析构调用。
- 标准库/C++ 库的可观察行为（`type_info::name()`、异常 `what()`、locale/time 等）不单独作为翻译模型；若实际出现且影响语义，再单独评估。
- `setjmp`/`longjmp` 预期不存在、不支持；若发现再单独评估。

### 1.10 宿主 shim / 运行时

- shim 是真正的宿主函数：host ABI 传参/返回，guest 内存经 4G 基址访问；guest 对象/函数指针在 guest 内存里保持 32 位 handle/layout。
- 宿主运行时/shim 可以有自己的 C++ 实现，但不得把宿主标准库容器/64 位指针当作 guest 可见对象；与 guest 交换的只能是 32 位 handle 和 guest 兼容结构。
- **GlobalAlloc**：guest 堆（`malloc`/`new`/对齐分配等）在 4G arena 内返回 32 位 handle；实现要处理对齐（含 over-aligned）、生命周期、failure/异常语义；不能用宿主 64 位分配器直接充当 guest 堆。
- 线程：guest 线程的 ctx 用 `thread_local`；系统上下文和 4G 基址全局；单线程前提下的内存序简化是显式设计前提。

---

## 2. 与旧方案的关系

旧 AOT v13 / D-ABI 方案中的以下机制，不再作为新方案的模型：

- 逐函数的 `%st` / canonical 状态、`%g_<root>_in/out` 这类输入输出载荷、状态保存/恢复；
- 入口派发表、`@lookup_entry`/kind 分派、按 EA 进入函数中段的派发、`@lift_entry_miss` 的入口停站点角色；
- 组件分区、root/promote、D 非 root entry 的 ownership/缩表模型、共享块/续接的切分逻辑；
- D→D/D→U 尾转、BAIL/HANDOFF、`lift_call_guest` 这套跨函数续接与状态契约；
- trampoline、逐函数入口转发、以及为这些机制服务的入口表/节点表。

这些机制在旧模型中承担的作用（`%st`、入口表、分区等）在新方案里分别由：**4G 基址 + 32 位 handle、host ABI 直调、真正的函数边界/函数地址表、host 异常**承接。
若旧方案仍有需要保留的诊断/读物，必须按新模型重新定义，不能直接沿用旧形状。

---

## 3. 进入实现前需要验证/裁决的事项

### 3.1 机械清点（先行验证）

1. **异常元数据清点**：枚举目标二进制中每个函数的 EH 登记/元数据（`FuncInfo`/`TryBlockMap`/`HandlerType`、`___CxxFrameHandler3`/`_except_handler3` 序言、`__unwind`/`__catch$`/`__unwindfunclet$`、catch 块），确认：
   - 哪些函数有 cleanup/catch 动作、哪些没有；
   - “异常只在标准库”是否成立；
   - 清理动作能否从 guest 原调用链/元数据中**机械提取**；
   - 是否存在无法识别的 EH 模式（若有，按 abort 边界登记）。
2. **指令覆盖清点（C++ 生成形态）**：按目标语料统计实际出现的指令/形态，判断哪些可直接用 C++ 表达式/内建表达、哪些需要 x87/SSE 临时状态或 helper、哪些 abort；尤其 x87（统一 double，不再保留 80 位精度）、SSE/MXCSR、原子/内存序、系统指令。
3. **栈/取地址验证**：4G 基址对齐、宿主栈指向 4G 区域、取地址局部/参数/`this` 物化到 arena 后低 32 位 = handle；确认 host ABI 帧维护信息不会被 guest 有效访问。
4. **函数地址表验证**：目标二进制里函数地址取值/传递/回调的实际形态；确认“未知间接目标都来自前面的函数地址取值”；中途跳转/查表 miss 的 abort 边界。
5. **shim/COM 边界验证**：guest 结构中的 32 位字段/函数指针、Win32/COM 结构布局、host 回调 guest 的 host ABI 形态、C++ 异常跨 shim 的传播/终止边界。
6. **单线程/内存序验证**：确认目标二进制确实只有一个简单线程；`volatile`/原子访问的可见语义；`thread_local`/guest TLS/`fs`/`gs` 基址的表示。
7. **GlobalAlloc/对齐**：guest 分配器返回 handle、对齐/over-aligned、failure/new 异常语义、释放/复用规则。

### 3.2 仍需裁决的边界

- 非 C++ 的 SEH/硬件异常的具体 abort 形态（Quit 路径除外）；
- 若 EH 清点发现“异常不只出现在标准库”，哪些函数/模式需要扩展支持；
- 若指令清点发现无法用 C++ 表达/降级的指令超出小集合，helper/abort 的边界；
- 标准库可观察行为（`type_info::name()` 等）是否需要在某个边界上保持一致；
- `setjmp`/`longjmp`（预期不存在）；`va_list`/`alloca`/显式栈指针出现时的处理；
- 浮点存储宽度细节（默认保持 MSVC x86 的 `float` 4 / `double`、`long double` 8；如要改需显式裁决）。

---

## 4. 备注

- 本文件是 2026-12-17 讨论后的**方案存档**；同日修订在顶部修订记录标明，跨日修订另起日期化文件。
- 旧方案相关的提交/产物（包括仓库里已有的 C1b-2+3、split=16、M1 等）不因本文件自动作废或自动纳入；它们的处置按新方案另行裁决。
