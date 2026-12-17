# 2026-12-17 lift redesign — 待确认项核实汇总（父级收口）

> 对象：`docs/05-redesign/2026-12-17-lift-technical-plan.md`、`docs/05-redesign/2026-12-17-lift-plan-audit.md` 的 §5.2（及 §3.2 相关项）。
> 方法：13 个只读 slice + 1 个独立交叉复核；报告全部在 `.tmp/redesign-verify/`；锚点用 EA，读数带命令/日期。
> 用户更正：**win x64 与 macOS arm64 同等重要**；**所有 guest 可见 Win32 接口必须 shim、不透传宿主系统**。
> 本文件是汇总；逐项证据/命令在各自 `*.md` 报告里。

## 0. 一句话

**翻译路线没有被推翻**（低层 C++、guest 函数 = host ABI 函数、4G arena + 32 位 handle、host C++ EH/unwinder、全部 shim）。
但若干净套用原方案/审计，会撞上几个**被实测推翻的前提**：RTTI 必须支持、CRT 有 39 个 SEH4 帧、FP 舍入/控制字模型要重写、ABI 签名推断不可靠（`.c`/IDA）+ helper 内部 EFLAGS 约定、正常线程范围比审计窄、TLS/PTD 是多索引每线程状态。

## 0.1 后续用户口径（2026-12-17，优先级高于本文件早先的“待裁决”）

1. **EFLAGS 跨函数**（`__CIsqrt` 链的 ZF 等）：按用户理解是标准库/CRT 作为优化代码暴露的共用代码段/helper 约定，可**手动标识判定**；**不影响业务代码侧的生成**。报告里归为 helper 内部约定，不作为业务翻译的门槛；若需要可在实现前补一次 flags-liveness 扫描。
2. **验收**：**无需再考虑验收 oracle**。后续主要通过存档跑之前的已知测试路径即可；**完全一致的状态比较不需要也不可能实现**。`oracle.md` 的调研保留为背景，不再作为待裁决项。
3. **IAT**：预期都是**编译期已知**的。静态导入的 `guest_fn32` 可在构建期绑定；运行时注册只留给 `LoadLibrary`/`GetProcAddress`/COM 等真正动态的目标。
4. **RTTI**：相对闭环，直接支持即可（已接受，不再作为大决策项）。
5. **线程**：目前只考虑支持 **DirectSound + WinMM**（WinMM 是 shim 侧需要解决回调堆栈问题）；MF/ConcRT/计时器队列/UMS 等先不支持。真线程口径不变。
6. **签名**：`.c`/`.lst` 都不完全可靠；以**标准 x86 ABI 为准**设计分类/判定机制，语料呈现不一致再特判。
7. **SEH/异常完整实现成本**：用户要求另派 subagent 评估（已得：`cost-eh` = C++ EH + SEH4；`cost-fault` = 硬件异常/translator/每线程异常运行时；合并见 §7）。
8. **FP（2026-12-17 用户口径）**：47 个 `fldcw`+`fistp` 序列按“标准 C++ 强制转换的编译器样板”核实；**UB 行为可自行选择或 crash**，不必复现 x86 不定值；标准/文档定义的接口在 **x87→double** 前提下逐个实现（例如转发 host CRT helper）；`IsProcessorFeaturePresent(10)` 可自行选择同一值（实现细节）。已另派 `fp-persistent` 分析“真正的持久设置”与 PC=53/64 语义。
9. **后续实现落点/代码复用（2026-12-17 用户口径）**：实现预计落在 `apps/` 下的**新目录**；**绝大部分 shim 代码可考虑复用/复制 `apps/emulator-lift` 中的现有实现**。设计可参考现有代码，但 ⛔ 不能以“旧实现是这样写的 / 旧实现依赖了某物”作为新设计的前提或必须实现的理由；旧实现只是素材，每条复用都要按新方案重新论证并说明需改造点。

## 1. 逐项结论（审计 §5.2 顺序）

| 项 | 结论 | 关键证据 / 报告 |
|---|---|---|
| 线程清单与可达性 | 正常 MPG 下**唯一必触发**的是 DirectSound feeder 线程（`0x4B5FE4`，start `0x4B5AA0`）；winmm 仅 EOS `Delay>=50ms`（`0x4D5EAB`）；DShow 异步 pin 仅当 host 调 `IAsyncReader::Request`（槽 +0x10 = `0x402DA0`）；MF/CRT/ConcRT/计时器队列/UMS 仅 WMV/MP4 或未证实。当前 AOT：guest CreateThread 伪线程，音频 feeder 真线程，winmm 已是真线程。 | `threads.md` §0/§5 |
| SEH→C++ 桥 | `_set_se_translator` per-thread（PTD `+0x80`），只有 `0x4122CE` 安装/`0x41389C` 复位；worker 不安装。`SE_Exception` 828 B（ER 0x50 + x86 CONTEXT 0x2CC + desc 0x20）；14 handler stubs/20 catch 子句；3 个函数。`0x42966A` 抛 `Command_ShowMessage_Exception`（非 Draw_ReadBMP）；`0x47F8A5` 静态死分支；`RaiseException` IAT 4 点。**另发现 39 个 SEH4 帧**（见下）。 | `seh-bridge.md` §0/§1.7–1.9 |
| 程序装载 / CRT / WinMain | 入口 `start 0x4EDBDE` → `__tmainCRTStartup` → `_WinMain@16 0x4BA890`；C 初始化 7、C++ 16、atexit 9。无 `.reloc`/TLS 目录。IAT 文件里是 hint/name RVA、不是宿主地址；**静态 IAT 的导入目标编译期已知**（可按构建期绑定 `guest_fn32`；运行时注册留给 `LoadLibrary`/`GetProcAddress`/COM 等动态目标）。Quit 由 `sub_412290` 捕获 `Command_Exit_Exception`（非 `_WinMain` catch）。AGERC：`LoadLibraryA` + 3 导出；AGE 导出 `_GetClassObject@4`，AGERC DllMain 反向回调 AGE。 | `startup-loading.md` §0；用户 IAT 口径 |
| 栈机制 | 仓库现有实现/原型**都没有** host RSP→arena；现有全是 guest 模拟栈 + OS host 栈。macOS arm64 实测同栈子集 **30 checks/0 fail**（SP 切换、256 KiB 大帧、17 层 EH、host 回调、4 pthread、guard/不自动增长）；**异常不能跨手动栈切换**（exit 134）。win64 未测（W1–W12 协议已给；补 `DeallocationStack`、`GetCurrentThreadStackLimits`、`SetThreadStackGuarantee`）；基址不能硬编码（macOS `0x100000000` 不可用）。 | `stack-arena.md` §0/§1.3/§1.4 |
| ABI 签名合同 | `.c`/IDA **签名推断**不可靠：`sub_4CF190` 实为 ST0 double（非 void）、`sub_407540`/`sub_4BF8D0`/`sub_4D7100` 为 `EDX:EAX`；varargs 调用点下界 **683**（不是 68）；sret 未确认；同目标多签名/函数指针 cast 存在。**注意：ST0/EDX:EAX 返回、寄存器实参、`ret n`、sret、varargs 都是 x86 ABI/签名属性**（方案 §1.2 本就说要按调用点推断并 lower），不是“隐式寄存器状态”冲突；**`__CIsqrt` 链的 EFLAGS.ZF 是 CRT helper 内部约定**（按用户口径可手动标识，不影响业务代码生成；可内建/替换 CRT helper）；caller-local EDX 跨调用是 clobber/存活规则。host lowering 两端不同（win x64 vs AAPCS64）。 | `abi-signature.md` §0/§1.5/§1.1.9；用户 EFLAGS 口径 |
| 验收 oracle | **用户口径：无需再考虑**；后续通过存档跑已知测试路径；不做完全一致状态比较。原调研保留作背景：树里已无解释器（git 可恢复）；`emulator-cxx` 不是机器码 oracle；旧 AOT 只能作次级参考。 | `oracle.md` §0；用户 2026-12-17 口径 |
| RTTI / dynamic_cast | 正常路径**必须支持**：238/238 `.MOC` 含 type 70 `DDTexture`（5047 处），`sub_4C4320` draw 循环 → `DDTexture` vtable+0x14 = `0x4C87B0` → RTTI（`0x4C87EF`/`0x4C87FD`/`0x4C8815`）；TITLE/ADV Live2D 有既有运行记录。Concurrency 第二处 `___RTDynamicCast 0x50DF1E` 仅 WMV/MP4 条件路径。`exception_ptr` 启动/退出无条件（`0x51C2A9` → `_InitBadAllocException`），但不读 PTD；`current_exception` 仅 PPL 条件。`type_info::name()` 不存在；`what()` 仅 vtable。 | `rtti-exception.md` §0/§5 |
| alloca / fuzzy-sp / 显式栈 / GS / setjmp | `__alloca_probe*` **49 调用点/31 函数**（38 动态 `_16` + 11 固定；业务动态 alloca 全在 Ogg/Vorbis 音频簇）；`fuzzy-sp` 2 业务 + 3 CRT（MSVC 16 B 对齐序言，非 context save）；`and esp,imm` 14、`mov esp,<非ebp>` 21；GS cookie 展开 1144 次 `call sub_4E73EB`；`setjmp/longjmp` 未发现（含下界）。 | `special-stack-forms.md` §0 |
| TLS / PTD / 异常生命周期 | TLS/FLS 调用全在 CRT/ConcRT；CRT 两个 OS 索引（`0x55A234` getter 槽、`0x55A230` PTD 槽），`0x55EF58` 是 ConcRT；无 `fs:2C`/静态 TLS。PTD 0x214；只有 MF 走 `__beginthreadex/_threadstartex`，DSound/DShow/winmm raw CreateThread 初始无 PTD。translator 仅主线程；`exception_ptr` 是 guest 堆对象（0x54 B）。当前 AOT：主线程+音频 feeder 共用 TLS/PTD，winmm 独立；FlsAlloc 回调丢弃。 | `tls-lifecycle.md` §0 |
| **SEH4（新发现）** | AGE 有 **39 个 C 风格 SEH4 帧** = 38 个 `__SEH_prolog4` + 1 个 inline（`__IsNonwritableInCurrentImage 0x505240`）；scope record 47（14 filtered `__except` + 33 cleanup `__finally` 形状）；共享 handler `0x4F1290`（不是 `_except_handler4` 符号）；全在 CRT/STL/ConcRT，无业务 `sub_*` 自有帧；`___tmainCRTStartup` 的帧包住 `_WinMain` 调用。`__except1/2` 是 FP 数学 helper，不是 filter。**审计「AGE 没有 `__try/__except`/`__finally`」作废**。 | `seh-bridge.md` §1.7–1.9；`eh-patterns.md` K16 |
| 浮点 §1.7 | `OBS` 的 47 = 47 个 `or ...,0C00h` 截断窗口（47 设置 + 47 还原 = 94 `fldcw`）；**collapsed CRT 有 PC=64 窗口**（`start_11 0x5061D0/D9`、`__trandisp1/2`、`_ldexp`/`__CIfmod` 业务调用点），OBS「PC 从不改」只在展开层成立。3 个非成对 `fistp` 走 nearest；`__ftol2` 有 `fild/fistp qword` nearest 初次取整；`tbyte/xword` 全量 32；`fldcw` 全量 110/30；MXCSR 22。 | `fp-rounding.md` §0/§1.5 |
| C++ EH 模式 | 817 EH 函数/544 FI/75 try/108 TryBlockMap/146 HandlerType/742 cleanup-only 均复现。全量 `__CxxThrowException` **374**（288 可见 + 86 hidden：85 FUNCTION + 1 CHUNK；84 typed + 2 rethrow）；零参 rethrow call 点 44、路径 ≥48；`__catch$` 20（在 `.data` handler 操作数）；同帧 cleanup+catch 14 函数/16 try 块；嵌套 try 1 函数 + 4 函数 handler 内再 try；按值析构真实样本；**无基类/MI catch 样本**；`[ebp-4]` 状态槽 816/817、2853 写。 | `eh-patterns.md` §0 |
| 指令覆盖 | 非 A 并集 **22,812/359,134 = 6.35%**、145 形式；D 只有 1 条真实 `int 3`；无“无法表达”的业务指令。需写的边界是 helper/内建（x87/SSE2/MMX/CRT st0/字符串/原子）与状态（x87 CW、MXCSR、DF、跨函数 ZF）。总指令数有 298,008/298,275/298,294/299,228/359,134/359,801 多个口径，不可互引；族系计数一致。 | `instruction-census.md` §0；`cross-review.md` §1 |

## 2. 与审计/方案不一致的要点（决策相关）

1. **RTTI 必须支持**：审计说“Concurrency 路径是否可达待核”；实际在 Live2D（`DDTexture`），正常路径用到；不能只设 abort 边界。
2. **SEH4 真实存在 39 帧**：审计 §2.3 的“无 `__try/__except`/无 `__finally`”被推翻；`_except_handler3/4` 名称 0 仍真。方案 §1.6“非 C++ SEH 除 Quit 外一律 abort”要分层重写：C++ EH 之外还有 CRT/STL/ConcRT 的 SEH4 帧（含 startup 包住 `_WinMain`、RTTI/FP 函数内的 AV/非法指令 filter）。translator 与 SEH4 互不替代。
3. **FP §1.7**：“默认 fenv/不模拟舍入”与 `OBS`、PC=64 窗口、3 个非成对 `fistp`/`__ftol2` 冲突；需二选一决定（不保留 per-thread CW + 显式 helper/偏差；或保留 per-thread CW）。x87→double 本身不变。
4. **ABI §1.2**：ST0/EDX:EAX 返回、`__usercall` 寄存器实参、`ret n`、sret、varargs **都是 x86 ABI/签名属性**（§1.2 本就要求按调用点分析并 lower），不构成“隐式寄存器状态”反例；真正超出 ABI 的是 EFLAGS 跨函数（`__CIsqrt` 链的 ZF）与 CRT helper 的 ST0-in 约定；按用户口径前者是**可手动标识的 helper 内部约定、不影响业务代码生成**（内建/替换可解）。要补的是**签名推断可靠性**（`.c`/IDA 会把 `sub_4CF190` 的 double 返回标成 void、`sub_407540` 的假寄存器参数）和完整签名字段，而不是推翻“无隐式状态”原则。
5. **线程范围**：正常 MPG 只有 DirectSound 必触发；winmm/DShow 条件；MF/CRT/ConcRT/UMS 仅 WMV/MP4 或未证实；AOT 的 winmm 已是真线程（审计“只实现 dsound”过时）。首版是否支持 WMV/MP4 需裁决。
6. **TLS/PTD/exception_ptr**：CRT 双 TLS/FLS 索引、PTD 0x214；多数游戏线程是 raw CreateThread 初始无 PTD；translator 仅主线程；`exception_ptr` 启动/退出无条件（不读 PTD）。真线程 + host EH 需明确 per-thread CRT 状态与 PTD 字段（`+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 等）的同步/替换。
7. **验收**：用户口径已定——无需 oracle；用存档跑已知测试路径，不做完全一致状态比较。原 oracle 调研仅留作背景，不再是待裁决项。
8. **装载章**：IAT 文件里是 hint/name RVA；**静态 IAT 目标编译期已知，可构建期绑定 `guest_fn32`**（运行时注册只给 `LoadLibrary`/`GetProcAddress`/COM 等动态目标）；Quit 由 `sub_412290` 捕获 `Command_Exit_Exception`；AGERC 有反向回调（AGE 导出 `_GetClassObject@4`）；动态模块 `LoadLibraryA` 21 点。装载/CRT/WinMain 章需扩。

## 3. 旧口径下界（报告中已标/需注意）

- `__CxxThrowException` 审计 288 是 `.lst` 可见口径；全量 374。
- `__alloca_probe*` 审计 39/22 是展开口径；全量 49/31。
- `fs:0` 审计 2,293/706 是展开口径；全量 2,332/722。
- `fldcw` 审计 94/16 是展开口径；全量 110/30。
- `tbyte` 审计 8/3 只是 `tbyte ptr`；全量 32（展开 14 + collapsed `fld xword` 18）。
- `__CxxThrowException` / `tbyte` / `call sub_4E73EB`（cookie 1144）等数字已由原作者修正；`SetUnhandledExceptionFilter` 审计 4 处 vs 复现 3 处仍未解。
- 总指令数的多个读数来自不同 parser，不应互引。

## 4. 仍需运行期 / 别的设备验证

- **win64**：W1–W12（4G 对齐 arena、TEB StackBase/Limit/DeallocationStack、`__chkstk`、C++ EH 跨帧、host 回调、多线程、guard、`GetCurrentThreadStackLimits`/`SetThreadStackGuarantee`、跨 switch 异常负面对照、host API 回溯）。本机只有 macOS arm64，未做 mac x64（Rosetta）。
- **运行期计数**：DirectSound `0x4B5FE4`、DShow `0x402DA0/0x40261A`、winmm `0x4CFB61`/`0x4D5EAB`、MF `0x47B407`、ConcRT `0x4EC7C8`、UMS `0x50D63E` 等；RTTI `0x4C87B0/0x4C87EF/0x4C87FD/0x4C8815`；`exception_ptr` 启动/退出 `0x51C2A9/0x50CBB1/0x50CA1F/0x50C332/0x51C423`；SEH4/BMP/AGF 错误路径、`0x47F8A5` 死代码的运行时确认；`SetUnhandledExceptionFilter` 第 4 处。
- **FP 数值**：PC=64 窗口、3 个非成对 `fistp`、`__ftol2`、80→double 偏差的实际 A/B；win x64 MSVC 侧 codegen/转换行为。
- **ABI**：sret 全量、82 个寄存器注解、`call reg` 来源细分/vtable/函数指针表签名、`__CI*`/`__ftol2*` flags 依赖（按用户口径 helper 内部、可手动标识；不作为业务生成门槛）。
- **宿主 helper**：macOS arm64 的 SSE/MMX/x87 helper 可用性（SSE/MMX 头文件 x86-only；FMA 默认；`fesetround` 在 O2 下有重排风险）；两端 CPU 特性 flag（`IsProcessorFeaturePresent` 语义由 shim 给）。
- **验收**：不再单列（用户口径用存档跑已知测试路径；不做完全一致状态比较）。

## 5. 需要裁决/写进方案的条目（不在此裁决）

1. RTTI/dynamic_cast：**用户已定直接支持**（Live2D；Concurrency 条件路径随不支持的线程范围关闭）。
2. SEH4：翻译、替换 CRT 函数并保留 filter/cleanup、或 abort/显式偏差；与 translator 的先后关系（**完整成本评估进行中**）。
3. FP §1.7：per-thread CW/MXCSR 二选一 + 47 站点/3 个 `fistp`/PC=64 边界 + x87→double 偏差登记。
4. 线程：**用户已定只支持 DirectSound + WinMM**（WinMM shim 解决回调堆栈）；MF/ConcRT/计时器队列/UMS 先不支持。
5. ABI：**用户已定以标准 x86 ABI 为准** + 语料不一致特判；仍需设计签名表字段与 CRT helper 替换清单。
6. TLS/PTD/EH 运行时：PTD 字段同步、`exception_ptr` 对象模型、translator per-thread、`std::current_exception` 只在条件路径还是也模拟。
7. （已由用户口径关闭）验收 oracle 选择——用存档跑已知测试路径，不做完全一致状态比较。
8. 平台：win x64 与 macOS arm64 的 shim/宿主实现差异（shim 内部）。
9. 方案措辞：§0“宿主：x64”、§1.6 SEH 边界、§1.7 fenv、§1.2 ABI、§1.3 栈、§1.8 指令/拒绝边界、§1.9 RTTI、§1.10 线程/TLS。
10. IAT：静态 IAT 目标编译期已知（构建期绑定）；运行时注册只用于 `LoadLibrary`/`GetProcAddress`/COM 等动态目标。

## 6. 报告索引

- `stack-arena.md`（栈机制实验/协议）
- `seh-bridge.md`（SEH→C++ 桥 + SEH4）
- `startup-loading.md`（装载/CRT/入口/模块）
- `threads.md`（线程清单/可达性 + 追加）
- `abi-signature.md`（ABI 签名合同）
- `special-stack-forms.md`（alloca/fuzzy-sp/ESP/GS/setjmp）
- `rtti-exception.md`（RTTI/exception_ptr + 追加）
- `eh-patterns.md`（C++ EH 模式/计数）
- `oracle.md`（验收 oracle/参考执行路径）
- `tls-lifecycle.md`（TLS/PTD/异常生命周期）
- `instruction-census.md`（指令清点）
- `fp-rounding.md`（浮点控制字/舍入）
- `cross-review.md`（独立交叉复核；§6 为 post-review）
- `cost-eh.md`（C++ EH + SEH4 的完整语义增量成本）
- `cost-fault-bridge.md`（硬件异常/translator/每线程异常运行时的增量成本）
- 一次性脚本/派生读数在各 slice 对应子目录（`.tmp/redesign-verify/<slice>/`）。

> 所有报告只读仓库、未改 tracked 文件；`git status --porcelain` 收口为空。

## 7. SEH/异常完整语义实现成本（增量，2026-12-17 评估）

> 口径：新 lift 基础翻译器之上的**增量**；单工程师、含实现+自测、win x64 + macOS arm64；不含产品级验收、基础翻译器、RTTI 实现、ABI 推断、栈/线程基础设施、AGERC。是估算，不是承诺。

| 范围 | 人日 [估] | 置信度 | 报告 |
|---|---:|---|---|
| C++ EH + SEH4 完整集 A1（元数据→host try/catch/cleanup + 39 个 SEH4 帧 + `exception_ptr`/PTD 同步；不做整套 CRT 替换） | **50–90**（点估 65–75） | 中低 | `cost-eh.md` |
| └ 其中最小可用集 M（cleanup-only + typed/catch-all + rethrow + 同帧 cleanup+catch） | 30–55（点估 ~40） | 中 | `cost-eh.md` |
| 硬件异常/translator/每线程异常运行时 完整集 F | **40–71**（点估 ~55） | 低 | `cost-fault-bridge.md` |
| └ 其中最小集 M（仅 AV/非法指令/显式 RaiseException → translator → `SE_Exception`，主线程、CONTEXT 近似） | 11–19（中位 ~15） | 低–中 | `cost-fault-bridge.md` |
| **完整语义合计（毛）** | **90–161 人日** | 低–中 | 两者相加 |
| 两份估算的重叠（共享异常对象/SEH4/exception_ptr 等） | **10–18 人日** | — | `cost-fault-bridge.md` §7 |
| **完整语义合计（净，扣除重叠）** | **约 72–151 人日（中位约 110）≈ 3.5–7.5 人月**（20 工作日/人月，点估约 5.5 人月） | 低–中 | 父级合并 |
| P0 去风险实验（建议前置） | 3–6 人日 | — | `cost-fault-bridge.md` |
| 可选：在 A1 上再替换 39 个 SEH4 帧所属 CRT 函数 | 额外 30–70 人日 | 低 | `cost-eh.md` |
| 可选：自实现 guest EH 运行时替代 host EH | 80–150+ 人日 | 低 | `cost-eh.md` |

**主要成本驱动/风险**：
1. `nIPMapEntries=0` 的 CFG 状态范围恢复/结构化（2853 条状态写，574 非立即数，6 个需常量传播）；146 个 handler 中仅 42 个续延形态已核、104 个未分类。
2. 故障点精确还原 15 个 CONTEXT 字段（新模型寄存器 SSA 化，无天然 guest 寄存器；需基础翻译器提供故障点/状态契约）。
3. 宿主 trap 的安全转移点（signal/VEH 内不能直接 throw；需显式访存检查或“改 context 回正常栈后 throw”实验）。
4. SEH4 filter 与 translator 的内层优先级（39 帧中 4 个直接捕 AV/非法指令，2 个 `__XcptFilter` 捕 FP）+ `0x4F1290` 的 `0xE06D7363` 清理接缝。
5. per-thread PTD/translator/`exception_ptr` 生命周期（raw 线程初始无 PTD；线程退出清理）。
6. 两端同价交付（win x64 VEH/SEH vs macOS Mach/signal；arena 栈上的异常展开；x87/SSE 转换差异）。

**分阶段建议（只列选项，不裁决）**：
- 仅 EH/SEH4：50–90 人日；仅硬件 fault/translator：40–71 人日；完整语义净约 72–151 人日。
- 若先做最小可用：EH M 30–55 + fault M 11–19 = 约 41–74 人日（不含 SEH4 完整/exception_ptr/FP/多线程完整语义），后续按增量补。
- 建议先做 **P0 去风险实验 3–6 人日**（SSA 故障点 CONTEXT 可恢复性、win64 VEH/SEH 在 arena 栈上的行为、macOS signal/ucontext 安全转移、translator 与 SEH4 顺序），再决定完整投入。

**会改变估算的因素**：SSA CONTEXT 可恢复性、win64 arena 栈的 VEH/SEH 行为、macOS 异常转移、translator/SEH4 顺序、raw 线程 per-thread 状态、`exception_ptr` 跨线程、CRT 翻译 vs 替换归属、`/EHa`/`catch(...)` foreign 语义、AGERC/COM 跨模块、FP 控制字最终选择。均未运行实测。

### 7.1 Stage 0（异常路径作为独立早期阶段；`cost-eh.md` §9）

用户提出：正常主路径不依赖异常，前期只做识别/忽略，任何 guest throw/硬件 fault 立即 terminate（类似 `noexcept`）。评估结论：

- **可独立先做，但成本不是“零”**：**16–30 人日**（点估 ~20–22；不含基础翻译器/产品验收；含干净退出/启动异常对象）。完整集仍按 50–90 人日准备；Stage 0 不能直接抵扣完整集的大头。
- **关键反证：正常退出本身就是 C++ 异常**：`sub_412290` 在 `GetMessageA` 返回 0 时 `0x4123B8 push __TI1?AVCommand_Exit_Exception@@` → `0x4123C4 call __CxxThrowException`，由同函数 `catch(Command_Exit_Exception)`（`0x413551`）捕获并退出。若 Stage 0 把所有 throw 都 terminate，**正常退出会在 `0x4123C4` abort**。可特判这一处（S0-6，约 0–3 人日），或接受“退出即 abort”偏差；若验证路径含退出，必须先裁决。
- **SEH4 cleanup 不能整体丢弃**：27/38 个 SEH4 prolog 帧函数内有 **33 个直接 call** 指向 filter=0 cleanup handler 代码附近（`_setlocale`/`_printf`/`_fflush`/`__onexit`/`_flsall` 等正常路径会直接调），正常 `__finally` 清理是正常指令流里的 call；只能丢 scope table/handler `0x4F1290`/filter 的异常语义，不能删 cleanup 代码。
- **`__SEH_prolog4`/`__SEH_epilog4` 兼任正常帧分配/恢复**：不能丢；需替换/展开为正常帧 setup/teardown；`_setlocale` 参数 `0x14` 但函数体用 `[ebp-0x24]`、`_printf` 参数 `0xc` 但用 `[ebp-0x1c]`（helper 还压了 EH/状态槽）——frame_size 不是完整帧大小。110 `__EH_prolog3*`/107 `__EH_epilog3` 同理。
- **启动 `exception_ptr`**：`_InitBadAllocException`/atexit `0x51C423` 无条件执行；成功路径不抛/不读 PTD，但使用 guest ThrowInfo/CTA/`_CopyException`/`_CallCopyCtor`/`__ExceptionPtr` 对象模型；必须保留或显式 stub，不能静默忽略。
- **Stage 0 必须做**：EH/SEH4 识别清单；标准 EH 序言的帧保留/注册丢弃；`__EH_prolog3*`/`__EH_epilog3`、`__SEH_prolog4`/`__SEH_epilog4` 帧 lowering；保留 SEH4 共享 cleanup；`__CxxThrowException`/`RaiseException`/硬件 fault 的 terminate 桩；启动 `exception_ptr` 保留或 stub；正常退出决定；正常 RTTI/stdio/locale 帧。
- **可延后**：CFG 状态恢复、try 区结构化、host try/catch/landing pad、catch 类型匹配、异常对象 copy/dtor、rethrow/嵌套/同帧、SEH4 filter/scope/handler、`exception_ptr`/PTD、translator、CRT 替换。
- **与 `cost-fault`**：translator/ER/CONTEXT/`SE_Exception`/per-thread translator 在 Stage 0 不需要；只需两端最小宿主 fault 捕获（安全 terminate/诊断）约 **2–5 人日**（接受裸 SIGSEGV 崩溃可 0–2），可从其最小集 11–19 中省约 7–14 人日；P0 3–6 基本不需要。
