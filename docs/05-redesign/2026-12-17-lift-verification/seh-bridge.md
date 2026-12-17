# seh-bridge — 核实报告（2026-12-17）

> slice：**SEH→C++ 桥 + 硬件异常 / translator 生命周期**（审计 §5.2 第 2 项；覆盖方案 §3.2 的「非 C++ SEH/硬件异常 abort 形态」与「多线程下 per-thread translator」）。
> 只读核实；工作树 `/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，无 `dev` worktree）。
> 目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`；本次 `shasum -a 256` = `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`（与 context 一致）。
> 日期：2026-12-17（Asia/Shanghai）；读数命令均在本日、本机执行。锚点均用 **EA**；`.lst` 行号只是派生视图。
> 标签：`[已核]` = 本次独立读到/机械验证；`[推断]` = 由已核事实推出但未直接观测；`[待核]` = 未核到/需别的设备或运行期。

> **平台口径（2026-12-17 用户更正，来自 context.md §平台口径）**：**win x64 与 macOS arm64 同样重要**，没有「win 优先」；下面 §1.6 两端分列，§2.1/§2.2 列两端各自的运行实验。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| `_set_se_translator` 安装点、参数、translator 的异常类型/代码 | `[已核]` 安装点 `0x4122CE`（`push offset sub_4539B0` 在 `0x4122C9`）；主循环退出处 `0x41389C` 复位为 0。translator `sub_4539B0` 忽略传入的 code 参数，只取 `_EXCEPTION_POINTERS*`，原样复制 **0x50 字节 EXCEPTION_RECORD + 0x2CC 字节 x86 CONTEXT** 到 0x33C 字节的对象，再以 `__TI1?AVSE_Exception@@` 调用 `__CxxThrowException`。 | `0x4122C9/0x4122CE`、`0x41389A/0x41389C`、`0x4539B0`、`0x453830`、`0x546030/0x54605C`；命令见 §3 |
| 所有 `catch(SE_Exception)` 站点与形态 | `[已核]` 审计给的 **3 个函数**（`sub_412290`/`sub_429460`/`sub_43E9F0`）正确；函数级下有 **14 个 catch handler stub、20 个 owning try 块**（部分 stub 被多个 try 共用）。`0x43EB7A` 读 CONTEXT 后抛 `Draw_ReadBMP_Exception`；`0x42966A` **抛的是 `Command_ShowMessage_Exception`**（不是 `Draw_ReadBMP_Exception`）；`0x413628` 只格式化并继续，不重抛。 | `0x413628`、`0x42966A`、`0x43EB7A`、`0x43EC61/0x43EC6D`、`0x42976A/0x429776`；`ctxoffsets.py`/`catchsum.py` |
| translator 在什么异常码下被调用 | `[已核]` CRT 的 `FindHandlerForForeignException`（`0x4F03C2`）在 translator 非空时调用 `_CallSETranslator`（`0x4E70FD`）；translator 从 **per-thread PTD 的 `+0x80`** 读出（`_CallSETranslator` 在 `0x4E7188` 调 `__getptd`、`0x4E718D` 读 `[eax+0x80]`）。它不是只认 AV：除 CLR 码 `0xE0434F4D`/`0xE0434352` 外，foreign 异常可进入 translator；C++ EH 码 `0xE06D7363`/`0x80000026` 走常规 C++ 路径。触发还取决于函数 EH 元数据（见 §1.3）。 | `0x4F03E0/0x4F03FD/0x4F0406/0x4F0420`、`0x4E7188/0x4E718D`、`0x4F085B/0x4F089C` |
| `SE_Exception` 携带什么；`0x43EB7A` 读 CONTEXT 哪些偏移 | `[已核]` 对象布局：`+0x00` EXCEPTION_RECORD（0x50）、`+0x50` CONTEXT（0x2CC）、`+0x31C` char[0x20]（异常码名，`strcpy_s`），总大小 **828（0x33C）**。**14 个 handler 全部**读取 CONTEXT 的同一组 15 个偏移：`0x8C/0x90/0x94/0x98/0x9C/0xA0/0xA4/0xA8/0xAC/0xB0/0xB4/0xBC/0xC0/0xC4/0xC8`（GS/FS/ES/DS/EDI/ESI/EBX/EDX/ECX/EAX/EBP/CS/EFLAGS/ESP/SS）；**不读 EIP（0xB8）**、不读 ContextFlags；`EXEC_ADDRESS` 来自 EXCEPTION_RECORD.ExceptionAddress（`+0x0C`）；AV 的方向/地址来自 ExceptionInformation[0]/[1]（`+0x14/+0x18`）。 | `0x453830`、`0x4539A0`、`0x43EB7A`、`0x453860/0x453870/0x453880/0x453890/0x4538B0`、`0x54605C`；`ctxoffsets.py` |
| 硬件/SEH 异常来源枚举 | `[已核]` IAT `RaiseException`（`0x51D1DC`）在 `.text` 共 **4 个** `FF 15` 调用点：`0x47F8A5`（`sub_47F890`，code `0xC0000005`, flags 1, nargs 0）、`0x4E8AB0`（`_CxxThrowException`，code `0xE06D7363`, flags 1, nargs 3）、`0x50567A`（`__raise_exc_ex`，FP 异常码, flags 0, nargs 1）、`0x50C5A9`（`__ExceptionPtr::_RethrowException`，保存的异常码）。`0x47F8A5` 的 null 分支在全部 4 个调用点上**静态不可达**（调用前已判非空，未发现取址）。另：GS 失败 `0x4F0F4F`（`0xC0000409`，走 `UnhandledExceptionFilter`，不是 `RaiseException`）、`__call_reportfault`（`0x4F142E`）、`int 3` `0x4EF312`、39 处 `__alloca_probe*`（栈溢出可能）、`RtlUnwind` 3 处（0x4E7066/0x506071/0x5068E3）。 | `sehsources.py`、`pedec.py 0x47F890`、`0x4E8A6E/0x505456/0x50C4D0`、`0x4F0F4F`、`0x4F142E`、`0x4EF312` |
| per-thread translator：主线程/线程 start/跨线程 | `[已核]` `_set_se_translator` 在 guest CRT 内是 per-thread：读/写 `__getptd()` 返回的 PTD `+0x80`（`0x4E8C80`）。全镜像只有 **2 个** `_set_se_translator` 调用点：`0x4122CE`（`sub_412290` 主循环入口）与 `0x41389C`（退出复位），无任何线程 start routine 设置它。`_threadstartex` 只从父 PTD 复制 `+0x54/+0x58/+0x4`，**不复制 `+0x80`**。按 MS 文档每个新线程需自行安装；目标没有，因此 `[推断]` worker 线程的 translator 为 NULL，主线程的 catch 不会跨线程接住 worker 的异常。 | 2 个 xref；`0x4EA35D` 的 `_threadstartex` 复制字段；MS 文档 URL（§1.3） |
| 当前 AOT 怎么处理 guest fault / SEH | `[已核]` 宿主 fault 捕获（Windows VEH `vectoredHandler` 只处理 AV/IN_PAGE/STACK_OVERFLOW；POSIX `segvHandler` 只接 SIGSEGV/SIGBUS）**只做诊断**：guest 空间内 → `guestFault` → `_Exit(3)`；宿主空间内 → `hostFault` → `_Exit(4)`。没有 host fault → guest x86 CONTEXT → guest SEH/translator 的桥。另有一个 **guest 侧 `Seh` 状态机**，只为 guest 调用的 `RaiseException`/`RtlUnwind` 铺 x86 EXCEPTION_RECORD(0x50)/CONTEXT(0x2CC)/DISPATCHER_CONTEXT(0x40) 并派发 fs:[0] 链；它明确「不做把宿主 fault 变成 guest SEH」，且 `beginRaise` 拒绝嵌套 `RaiseException`（translator 在 handler 里再抛就会撞上）。 | `memory.cpp:710/859/914/978/1122`、`seh.h:54-56`、`seh.cpp:251-263`、`kernel32_bootstrap.cpp:1050/1070` |
| 若保留 `_set_se_translator` 需要什么；不保留的差异 | `[事实/选项]` 公共部分见 §1.6：需要 guest 侧 per-thread translator 状态、故障捕获（helper 显式检查 或 宿主 trap）、guest x86 ER/CONTEXT 合成、故障点 guest EA 映射、host C++ throw/unwinder 与 guest catch 类型匹配、异常对象布局。**win64** 侧不能直接拿 host `_set_se_translator`/host x64 CONTEXT 当 guest 的；**macOS arm64** 没有 SEH/TEB，只能用 signal/Mach exception 或访存 helper 显式检查 + 自行合成 guest 结构。不保留则所有 guest 硬件异常触发即 abort，目标 3 处 `catch(SE_Exception)` 的错误恢复/重抛语义都消失（详见 §1.6.4）。 | 见 §1.6；不裁决 |
| 审计 §2.2/§2.3 的 EH 清点与 SEH4 帧 | `[已核]` **名称口径**：`_except_handler3/4`=0、`__try`=0、`__finally`=0 仍成立；但独立复核发现实际有 **39 个 SEH4 帧**（38 个 `__SEH_prolog4` 调用 + 1 个 inline `0x505240`；`__SEH_epilog4` 36；`__except1` 5 / `__except2` 1；38+1 个 scope table、46+1=47 条 scope record：14 条有 filter、33 条 filter=0；全部在 CRT/STL/ConcRT，未发现业务 `sub_*`），handler `0x4F1290`；`___tmainCRTStartup` 帧在 PE entry 启动链上（`start 0x4EDBDE` → `___tmainCRTStartup 0x4EDA71` → `_WinMain 0x4EDB86`）。⇒ 审计「AGE 没有 `__try/__except`/`__finally`/C 风格 SEH frame」被**推翻**（名称 0 只是 symbol/标签计数）。 | §1.7/§1.9；`seh4scan.py`/`seh4map.py`/`seh4tables.py`；`0x4F1230/0x4F1275/0x4F1290` |
| Quit 路径与 SEH 的区分 | `[已核]` Quit = WndProc `sub_4B92F0` 的 `PostQuitMessage`（唯一调用 `0x4B9691`，WndProc 无 EH）+ `_WinMain@16` 的 C++ catch(...)（`0x4BB564`，try 从 `0x4BB51C` 起，位于主循环调用 `0x4BB517` 之后）；**不是 SEH**。新增 SEH4 事实：`___tmainCRTStartup` 的 SEH4 frame 包住 `_WinMain` 调用（`0x4EDB86`），filter 0x4EDBA0 调 `__XcptFilter`（FP/signal）；Quit 正常退出不经过 filter，Quit 不是 SEH 的结论不变。 | `0x4B92F0`、`0x4B9691`、`0x4BB51C/0x4BB564`、`0x4BB517`、`0x4BA890`、`0x4EDBDE/0x4EDA71/0x4EDB86` |
| 与审计/附件不一致处 | `[已核]`（1）`review-r2-eh-threads.md:401` 说 `sub_429460` 的 SE handler 重抛 `Draw_ReadBMP_Exception`，实际抛 `Command_ShowMessage_Exception`。（2）`sub_47F890` 的 `0x47F8A5` 分支在 4 个调用点均被非空检查挡住，未发现取址；r2 的「显式抛 AV（调用方 MF 相关）」作为「运行期可达的错误路径」不成立（作为死代码存在）。（3）`RaiseException` 的 IAT 调用共 4 处，审计/r2 只点了 2 处；另 2 处是 CRT FP 异常 / exception_ptr 重抛。（4）`SetUnhandledExceptionFilter` 本次字节扫描找到 3 个 `FF 15` 调用点，未复现审计说的 4 处；需按审计脚本口径复核。 | 见 §1.8 |

---

## 1. 逐项核实

### 1.1 `_set_se_translator`：安装点、translator、SE_Exception/CONTEXT

#### 1.1.1 安装/复位与调用约定

**命令（2026-12-17）**：`node tools/disasm.mjs --search --match "_set_se_translator" --limit 30`、`node tools/disasm.mjs --at --ea 0x4122C0 --lines 14`、`--at --ea 0x413890 --lines 14`。

读数：
- 全 `.lst` 只有 3 条相关行：`0x4122CE` call、`0x41389C` call、`0x4E8C80`（折叠函数定义）。`0x4E8C80` 在 `.text`，是静态链接 CRT，不是导入。
- `0x4122C9 push offset sub_4539B0; 0x4122CE call _set_se_translator`，位于 `sub_412290`（主循环）入口，后接 `_set_new_handler(sub_453A00)`。
- `0x41389A push 0; 0x41389C call _set_se_translator`，位于 `sub_412290` 的退出/清理 chunk（函数返回前复位为 0）。
- 调用约定：`_set_se_translator` 是一参 cdecl，返回旧 translator（`0x4E8C80` 里把旧 `[ptd+0x80]` 存到 `esi`，写新值后 `mov eax,esi` 返回）。

**`[已核]`**：安装点/复位点与审计一致（`0x4122CE`、`0x41389C`）；全镜像只有这两处调用。

#### 1.1.2 translator `sub_4539B0`

**命令**：`node tools/disasm.mjs --at --ea 0x4539B0 --lines 35`、`--at --ea 0x453830 --lines 40`、`python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4E8C80 36`（后者是 `_set_se_translator` 的实现）。

读数/解码：
- `sub_4539B0`（`__cdecl`，`__noreturn`）参数为 `(unsigned int, _EXCEPTION_POINTERS*)`；它只读 `arg_4`（`0x4539C3 mov eax,[ebp+arg_4]`），**不读 code 参数**。
- `0x4539C9 lea ecx,[ebp+var_67C]; 0x4539CF call sub_453830`；`sub_453830` 从 `_EXCEPTION_POINTERS` 做：
  - `[edx]`（ExceptionRecord）复制 `0x14` 个 dword = **0x50** 字节到 `this+0x00`（`0x45383C..0x453845`）；
  - `[edx+4]`（ContextRecord）复制 `0xB3` 个 dword = **0x2CC** 字节到 `this+0x50`（`0x453848..0x453853`）。
- `0x4539D6 push offset __TI1?AVSE_Exception@@`；`0x4539DB lea eax,[ebp+pExceptionObject]`；`0x4539E1 mov ecx,0CFh`（0xCF × 4 = 0x33C）；`0x4539ED rep movsd`；`0x4539EF call __CxxThrowException@8`。
- 因此 translator 的「异常类型」是 **`SE_Exception`**，不是它自己构造的带独立 code 成员的类；**异常码随 EXCEPTION_RECORD（对象 +0）携带**，由 `sub_453860` 从 `[ecx]` 读出。传入 translator 的 `unsigned int` 参数被忽略。

#### 1.1.3 `SE_Exception` 对象布局（`[已核]`）

- `0x4539A0 lea eax,[ecx+50h]`：`SE_Exception::getContext()` 返回 **对象 +0x50**。
- `0x4538B0` 在 `ecx+31Ch` 写 code 名（`push 20h; push esi; call _strcpy_s`），即对象尾部 `char desc[0x20]`。
- CatchableType `__CT??_R0?AVSE_Exception@@@8` 在 `0x54605C` 标 `size of thrown object = 828`（0x33C）。
- 表：

| 对象偏移 | 大小 | 内容 | 证据 |
|---|---:|---|---|
| `+0x00` | 0x50 | `EXCEPTION_RECORD` 原样拷贝 | `sub_453830` 的 `0x14` dword；`0x43EB7A` 经 getter 读 ER 字段 |
| `+0x50` | 0x2CC | x86 `CONTEXT` 原样拷贝 | `sub_453830` 的 `0xB3` dword；`sub_4539A0` 返回 `this+0x50` |
| `+0x31C` | 0x20 | 异常码名（`sub_4538B0` 写 `strcpy_s`） | `0x453950 lea esi,[ecx+31Ch]`、`0x453959 call _strcpy_s` |
| 总大小 | 0x33C (828) | `SE_Exception` | `0x54605C` |

#### 1.1.4 CONTEXT/EXCEPTION_RECORD 字段的写入与读取（`[已核]`）

- CONTEXT 是 Win32 x86 布局，0x2CC 字节；旧 AOT `apps/emulator-lift/src/core/seh.cpp:24-42` 的常量与标准布局一致。字段：`ContextFlags@0x00`，`SegGs@0x8C`，`SegFs@0x90`，`SegEs@0x94`，`SegDs@0x98`，`Edi@0x9C`，`Esi@0xA0`，`Ebx@0xA4`，`Edx@0xA8`，`Ecx@0xAC`，`Eax@0xB0`，`Ebp@0xB4`，`Eip@0xB8`，`SegCs@0xBC`，`EFlags@0xC0`，`Esp@0xC4`，`SegSs@0xC8`。
- `0x43EB7A` 的 handler 用 `sub_4539A0` 取 `SE_Exception+0x50` 后，**写死的读取偏移**为：`0x8C, 0x90, 0xC8, 0x94, 0x98, 0xBC, 0xC0, 0xB4, 0xC4, 0x9C, 0xA0, 0xA8, 0xAC, 0xA4, 0xB0`（按 push 顺序），即 GS/FS/SS/ES/DS/CS/EFLAGS/EBP/ESP/EDI/ESI/EDX/ECX/EBX/EAX；**没有读 EIP（0xB8）**、没有读 ContextFlags（0x00）。
- 14 个 catch stub 用脚本逐一扫（`ctxoffsets.py`）得到完全相同的 15 个 CONTEXT 偏移；`0x413628` 还出现 `0x5D894/0x5D898/0x5D8D0/0x5D8F4/0x5EB54`，那些是 `eax` 被后续代码重新装载后的对象字段，**不是 CONTEXT**（同段其它指令已不复用 `eax=CONTEXT`）。
- `EXCEPTION_RECORD` 读取：`sub_453860` 读 `+0x00`（ExceptionCode）；`sub_453870` 读 `+0x0C`（ExceptionAddress，显示为 `EXEC_ADDRESS`）；`sub_453880` 在 code==`0xC0000005` 时读 `+0x18`（ExceptionInformation[1]，显示为 `VALUE` 的 fault address）；`sub_453890` 在 code==`0xC0000005` 时读 `+0x14`（ExceptionInformation[0]：非 0 → `WRITE`，否则 `READ`；非 AV → `Unknown`）。`sub_4538B0` 按 code 给出名称并在对象 +0x31C 写 desc。
- 已知 code 名（`0x4538B0` 的 switch）：AV、`EXCEPTION_SINGLE_STEP`、`BREAKPOINT`、`DATATYPE_MISALIGNMENT`、`ARRAY_BOUNDS_EXCEEDED`、`FLT_DENORMAL_OPERAND`/`DIVIDE_BY_ZERO`/`INEXACT_RESULT`/`INVALID_OPERATION`/`OVERFLOW`/`STACK_CHECK`/`UNDERFLOW`、`INT_DIVIDE_BY_ZERO`/`INT_OVERFLOW`、`PRIV_INSTRUCTION`、`Unknown`。说明目标期望的 hardware/SEH code 面不止 AV；但本次只对 AV 做字段特判。
- `sub_4539B0` 本身不读 CONTEXT 字段；它只做整块拷贝。所有字段读取都在 catch handler（错误文本）。

### 1.2 所有 `catch(SE_Exception)` 站点（逐条 EA / 形态）

**命令/脚本（2026-12-17）**：`node tools/disasm.mjs --search --match "SE_Exception" --limit 100`、`python3 .tmp/redesign-verify/seh-bridge/catchsum.py`、`python3 .tmp/redesign-verify/seh-bridge/ctxoffsets.py`、`node tools/disasm-fn.mjs show <EA>`。

- 全 `.lst` 有 **14 个** `catch(SE_Exception)` handler stub、**20 条** `owned by`（catch 子句）注解；`grep -c 'catch(SE_Exception)'` = 20；`grep -c 'HandlerType.*SE_Exception'` = 14。审计的「3 个业务函数」是函数级结论，不是 handler 数；具体如下（`HandlerType` 的 `addressOfHandler` 都在 `0x413628..0x4402A8`）：

| handler EA | 所属函数 | owning try 起点 EA | 形态 |
|---|---|---|---|
| `0x413628` | `sub_412290`（主循环） | `0x4122E2` | 读 CONTEXT 15 字段 + ER 字段；格式化 `例外 %X (%s) が発生しました…FILE=%s…`；调用 `sub_4034F0`（虚分派）后继续；**不重抛** |
| `0x42966A` | `sub_429460`（BMP 读取） | `0x42954C` | 读同样字段；格式化 `画像ファイル %s の読み込み時に例外 %X (%s)…`；**抛 `Command_ShowMessage_Exception`**（`0x42976A push __TI1?AVCommand_ShowMessage_Exception@@`；`0x429776 call __CxxThrowException`） |
| `0x43EB7A` | `sub_43E9F0` | `0x43EB20` | 格式化 `BMPファイルの読み込み時に 例外 %X (%s)…`；**抛 `Draw_ReadBMP_Exception`**（`0x43EC61 push __TI1?AVDraw_ReadBMP_Exception@@`；`0x43EC6D call __CxxThrowException`） |
| `0x43F0E7` | `sub_43E9F0` | `0x43F0AE` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43F2A9` | `sub_43E9F0` | `0x43EFE7`、`0x43F014`、`0x43F027` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43F46B` | `sub_43E9F0` | `0x43EF89` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43F62D` | `sub_43E9F0` | `0x43EED2` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43F7EF` | `sub_43E9F0` | `0x43EE67` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43F9B1` | `sub_43E9F0` | `0x43EE2B` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43FB73` | `sub_43E9F0` | `0x43EDEB`、`0x43EE05`、`0x43EE1A` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43FD35` | `sub_43E9F0` | `0x43EDA1` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x43FF24` | `sub_43E9F0` | `0x43ED3C` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x4400E6` | `sub_43E9F0` | `0x43EAB4` | 同形；抛 `Draw_ReadBMP_Exception` |
| `0x4402A8` | `sub_43E9F0` | `0x43EA78`、`0x43EA8E`、`0x43EAA3` | 同形；抛 `Draw_ReadBMP_Exception` |

**`[已核]`**：
- 3 个函数 `sub_412290`/`sub_429460`/`sub_43E9F0` 的说法正确；`0x43EB7A` 确实读 CONTEXT 后重抛 `Draw_ReadBMP_Exception`。
- `0x42966A` 的具体重抛类型与 `review-r2-eh-threads.md:401` 不一致：不是 `Draw_ReadBMP_Exception`，而是 **`Command_ShowMessage_Exception`**。`sub_429460` 另有 `catch(Draw_ReadBMP_Exception)`（`0x429604`），但那是另一个 handler，不是 SE handler。
- `0x413628` 的 catch 没有 rethrow；`sub_4034F0` 是 `mov ecx,[ecx+4]; mov eax,[ecx]; jmp [eax+4]` 的虚分派，不是抛异常；之后 `jmp loc_41359B` 回主循环（`0x4137A4..0x4137B2`）。
- 这 3 个函数目前看到的静态调用点/调用链都在主线程路径上（`sub_412290` 由 `_WinMain@16` 在 `0x4BB517` 直接调用；`sub_429460` 只有 `sub_415640` 的取址证据；`sub_43E9F0` 的直接调用方为 `sub_40BF20`/`sub_410160`/`sub_4B8490`）；是否会被 worker 线程间接调到，见 §1.3 的静态边界说明。

### 1.3 translator 的调用条件、per-thread 语义与线程

#### 1.3.1 调用链（`[已核]`）

命令：`python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4E70FD 215`、`... 0x4F03C2 263`、`... 0x4F085B 230`、`... 0x4E7094 36`、`python3 .tmp/redesign-verify/seh-bridge/xref.py`。

- `__CxxFrameHandler3`（`0x4E7094`，36 字节）跳到 `__InternalCxxFrameHandler`（`0x4F085B`）。
- `__InternalCxxFrameHandler` 在 `0x4F0863 call __getptd`，读 PTD；`0x4F0875..0x4F087F` 设置 `E06D7363`/`0x80000026`/`0x1FFFFFFF`/`0x19930522` 常量；`0x4F0886` 若首参数 record 的 code 不是 `0xE06D7363` 且不是 `0x80000026`，再检查 FuncInfo magic >= `0x19930522`；`0x4F089C test byte [eax+0x20],1; jne 0x4F0939` —— **FuncInfo `EHFlags` bit 0 为 1 时直接返回（ContinueSearch）**。这解释 `EHFlags` 为 `/EHs` 的帧不走 foreign/translator 路径（位语义见 §1.3.3）。
- 非 unwinding 分支最终 `0x4F0931 call FindHandler`（`0x4F04C9`）；`FindHandler` 在 `0x4F081E call FindHandlerForForeignException`（`0x4F03C2`）。
- `FindHandlerForForeignException`：
  - `0x4F03DB call __getptd`；`0x4F03E0 cmp [eax+0x80],0; je 0x4F0430`（translator 为空则跳过）；
  - `0x4F03F4 call __encoded_null`，比较 translator 与 encoded null；
  - `0x4F03FD/0x4F0404` 排除 `0xE0434F4D`、`0xE0434352`；
  - `0x4F0420 call _CallSETranslator`；若 `_CallSETranslator` 返回非 0（translator 抛了/已处理），`0x4F0428` 直接跳到函数尾；否则 `0x4F0430` 继续常规 foreign handler 搜索。
- `_CallSETranslator`（`0x4E70FD`）：
  - `0x4E7188 call __getptd`；`0x4E718D mov eax,[eax+0x80]`（translator）；`0x4E7193 mov [ebp-0x2c],eax`；
  - `0x4E7175` 起在 guest 栈上铺一个 `TranslatorGuardRN`（`fs:[0]` 挂 0x4E71D4 的 `TranslatorGuardHandler`）；`0x4E717C` 读 first arg 的 code，`0x4E7182` 读 `[ebp+0x10]`（ContextRecord 指针），在 `ebp-0x34` 建 `_EXCEPTION_POINTERS` 对；
  - `0x4E7196..0x4E719F`：`lea eax,[ebp-0x34]; push eax; mov eax,[ebp+8]; push [eax]; call [ebp-0x2c]` —— 即调用 `translator(code, &{ExceptionRecord,ContextRecord})`。
- 因此 **translator 不是靠 `RaiseException` 的 `translator` 参数直接调用的**；是 C++ frame handler 的 foreign 分支在搜索 try 块时调用。`0xE06D7363`（C++ throw）、`0x80000026` 不走该分支；`0xE0434F4D`/`0xE0434352` 被 `FindHandlerForForeignException` 直接排除。其他异常码（含 `0xC0000005`、FP 码等）可进入，前提是 frame 的 `EHFlags` 位为 0、FuncInfo magic 达标且到达 `FindHandler` 路径。

**`[已核]`**：`_CallSETranslator` 调用 translator 时传入的 code 来自 `EHExceptionRecord` 的首 dword（`[ebp+8]` 指向的记录），第二个参数是 `_EXCEPTION_POINTERS*`（ExceptionRecord/ContextRecord 两指针）。translator 忽略 code；对象中的 code 由拷贝的 EXCEPTION_RECORD 得来。

#### 1.3.2 Win32 文档：按线程维护（引 URL）

- Microsoft `_set_se_translator`（MSVC 170 文档，读取日期 2026-12-17）：
  - “Set a **per-thread** callback function to translate Win32 exceptions …”
  - “In a multithreaded environment, translator functions are maintained separately for each thread. **Each new thread needs to install its own translator function.** Thus, each thread is in charge of its own translation handling. `_set_se_translator` is specific to one thread.”
  - “You must use the `/EHa` option when you use `_set_se_translator`.”
  - “The translator function … is called once for each function invocation on the stack that has `try` blocks.”
  URL: <https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/set-se-translator?view=msvc-170>
- `[已核]` 目标二进制内 `_set_se_translator` 的实现（`0x4E8C80`）与文档一致：两次 `call __getptd`（`0x4F0B2E`），`mov esi,[eax+0x80]`，`mov [eax+0x80],ecx`，返回旧值。`_CallSETranslator` 也从同一个 `[ptd+0x80]` 读 translator。
- `[已核]` 目标 `sub_412290` 的 FuncInfo `0x5447B4` 的 `EHFlags` = 0；`sub_429460` 的 `0x544D80` = 0；`_WinMain` 的 `0x54AB0C` = 0。全镜像 544 个 FuncInfo 中 `EHFlags=0` 362 个、`EHFlags=1` 182 个（`funcinfo.py`）；`EHFlags & 1` 在 `0x4F089C` 会跳过 foreign 路径。结合 `/EHa` 文档，`[推断]` 目标的相关业务函数是按 `/EHa` 形态编译的；`EHFlags=1` 的 182 个函数不会触发 translator。位语义（bit0=/EHs）是公开资料口径；本次未从 PE 读取编译命令行。
- `[待核]` `__InternalCxxFrameHandler` 在 `0x4F0863` 还读 PTD `+0x20C` 并据此跳过 foreign 路径（`0x4F0868..0x4F0884`）；该字段含义本切片未定。

#### 1.3.3 线程 start routine 是否设置 translator；有无跨线程 catch

`[已核]`：
- 全镜像 `_set_se_translator` 调用点只有 `0x4122CE`（`sub_412290` 主循环）和 `0x41389C`（复位）；**没有任何线程 start routine / CRT 线程启动代码调用它**。
- 已核线程创建点与 start routine（沿用/复核审计 §2.4）：
  - DShow 异步 pin：`0x40261A call CreateThread`（`push offset StartAddress`），start = `0x402380`（→ `sub_402330`），无 EH 序言、无 `_set_se_translator`；
  - DirectSound：`0x4B5FE4 call CreateThread`，start = `0x4B5AA0`，无 EH 序言、无 `_set_se_translator`；
  - MF session：`0x47B407 __beginthreadex`，start = `0x47B200`，有 C++ EH 注册（`SEH_47B200`）与 `try`，但无 catch 注解、无 `_set_se_translator`；
  - winmm `timeSetEvent`：`0x4CFB61` 调用点（审计给的回调 `0x4D5E40` 是 `fptc`；本次未独立核到 `0x4D5E40` 的取址引用），`fptc` 无 EH 序言、无 `_set_se_translator`；
  - CRT `_threadstartex`（`0x4EA35D`）与 `__callthreadstartex`（`0x4EA31C`）：`_threadstartex` 从父 PTD 只复制 `+0x54/+0x58/+0x4` 等字段（`0x4EA3A1..0x4EA3B7`），**不复制 `+0x80`**；没有设置 translator。
- `[推断]` 新线程的 PTD `+0x80` 初值为 NULL；按文档每个新线程需自行 `_set_se_translator`，目标没有做，因此 worker 线程上的硬件异常不会拿到主线程安装的 `sub_4539B0` translator。
- `[已核]` 目标没有跨线程的 SEH/EH 传递机制：Windows SEH 在 faulting thread 的 `fs:[0]` 链上派发，C++ catch 也是线程内展开；`catch(SE_Exception)` 站点全在 `sub_412290`/`sub_429460`/`sub_43E9F0`（主循环调用在 `_WinMain`；另外两个函数的调用方见 §1.2），且 3 个函数内无 worker start routine。`[待核]` 这些函数是否会被某个 worker 线程间接调用，需要运行期/更深调用图确认（间接调用只给下界）。
- `sub_412290` 的安装/复位位置：`0x4122CE` 在入口 `try`（`0x4122E2`）之前，`0x41389C` 在退出清理 chunk；复位发生在主循环退出时、`_WinMain` 的 cleanup catch 之前（见 §1.7）。

### 1.4 全 AGE.EXE 硬件/SEH 异常来源

#### 1.4.1 `RaiseException`（IAT `0x51D1DC`）全部调用点

**命令**：`python3 .tmp/redesign-verify/seh-bridge/sehsources.py`、`python3 .tmp/.../pedec.py` 各点、`node tools/disasm.mjs --at --ea 0x47F890 --lines 60`。

`.lst` 搜索只显示 1 个非折叠调用（`0x47F8A5`）；按 PE 字节扫描 `FF 15 DC D1 51 00` 共 **4 个** `FF 15` 调用点（折叠函数也能抓到）：

| 调用点 | 所在函数/作用 | code | flags | nargs | lpArguments | 可达性/说明 |
|---|---|---|---:|---:|---:|---|---|
| `0x47F8A5` | `sub_47F890`（cleanup 回调链表 helper） | `0xC0000005` | 1 | 0 | 0 | 仅当传入的 pointer 参数为 NULL；4 个调用点全部先判过该 pointer 非空，见下 |
| `0x4E8AB0` | `_CxxThrowException`（`0x4E8A6E`） | `0xE06D7363` | 1 | 3 | `{0x19930520 或 0x1994000, pExceptionObject, pThrowInfo}` | C++ throw 的统一出口；`0x52FDE8` 模板 dword：code `E06D7363`、flags 1、nargs 3、info[0] `0x19930520`；若 `pThrowInfo->attributes & 8` 则 info[0] 改 `0x1994000`。`__CxxThrowException` 调用点 288 个（审计同数） |
| `0x50567A` | `__raise_exc_ex`（`0x505456`） | FP 码：`0xC000008F`（inexact）、`0xC0000093`（underflow）、`0xC0000091`（overflow）、`0xC000008E`（divide-by-zero）、`0xC0000090`（invalid） | 0 | 1 | 指向第一个参数的指针 | CRT 数学/FP 异常 helper；直接调用方 `0x50574B`（`__raise_exc`）、`0x505B48`（`__except1`）、`0x505C21`（`__except2`）。`[推断]` 仅 FP 异常/数学错误路径，非正常游戏路径；`[待核]` 运行期触发 |
| `0x50C5A9` | `__ExceptionPtr::_RethrowException`（`0x50C4D0`） | 保存的异常码（期望 `0xE06D7363`）；flags/nargs 也来自保存记录，nargs 上限 15 | 存 | 存 | 保存的 ExceptionInformation | `exception_ptr` 重抛；检查 code==`0xE06D7363`、nargs==3、magic 属于 `0x19930520/21/22/0x1994000`；`[推断]` 标准库/错误路径，不是硬件异常源 |

**`0x47F8A5` 的用途/调用方/可达性（`[已核]`）**：
- `sub_47F890` 把参数当指针 `p`：`if (!p) RaiseException(0xC0000005,1,0,0);`；否则 `v=[p+8]`，遍历链表节点 `{fn@0, arg@4, next@8}`：`fn(arg)`，`operator delete` 节点，最后 `[p+8]=0`。它是一个「执行 cleanup 回调链表」的 helper（参数 `p` 的 `+8` 是链表头；调用方传入的是对象 `this+4`，其 `+8` = `this+0xC`；详见 `0x47F8AB..0x47F8D8`），null 分支是防御性快失败，不是业务错误路径。
- 调用方（`grep` 全 EAs：只有 4 个 call，无取址/其它引用）：`0x480254`、`0x480D31`、`0x481A38`、`0x481A80`。这些点分属 `sub_480CF0`、`sub_4819D0` 及其共享 chunk `0x480240`；每处都在前面 `cmp [this+4],0; jz …`（或 `cmp [esi],0`）判过传入 pointer 非空，且 `lea` 的是 `this+4`（或 `edi+4`），**没有 NULL 实参**。
- `sub_4819D0` 的调用方：`sub_482350`（vtable `??_7CDummyModule@@6B@` 对应的析构）与 `sub_51C3A0`（静态 teardown）；`sub_480CF0` 无直接调用方（共享 chunk 由 `sub_481920` 等使用）。因此 **`[已核]` 在已识别的直接调用图上，`0x47F8A5` 分支不可达**；这是「死代码，作为运行时 null 防御存在」。不能推广为「运行期绝对不可能」：若有未识别的间接入口/内存破坏，理论上可到（不把静态不可达当运行期绝对）。
- 与审计/附件的差异：r2 称「显式抛 ACCESS_VIOLATION（调用方 `sub_480CF0`/`sub_4819D0`，MF 相关）」；本次读数支持它是 cleanup helper 的 null 守卫，调用链落在 `CDummyModule` 析构/静态 teardown，**不是 MF 错误恢复路径**；审计只给位置未给全貌，这一点补全后结论不同。

#### 1.4.2 不是 `RaiseException` 的异常/失败路径

- **GS cookie 失败**（`[已核]`）：`sub_4E73EB` 比较 `ecx` 与 cookie `ds:0x559A68`，不匹配 `jmp ___report_gsfailure`（`0x4F0F4F`）。`___report_gsfailure` 把全局 EXCEPTION_RECORD `0x55E478` 写成 code `0xC0000409`、flags 1、ExceptionAddress=`[0x55E588]`（`[ebp+4]`），建全局 CONTEXT `0x55E4D0`，`push 0; call SetUnhandledExceptionFilter`（`0x4F101F`），`push 0x5303F8; call UnhandledExceptionFilter`（`0x4F102A`），最后 `TerminateProcess(GetCurrentProcess(),0xC0000409)`。**它不是 SEH 链派发，也不是 `RaiseException`**；translator 不会从这条路径被调用（除非 UEF 自己转，但目标安装的 `__CxxUnhandledExceptionFilter` 对非 C++ 码返回 0）。展开的 cookie 检查 call 站点 **1,144** 个（`grep -c 'call    sub_4E73EB'`；每个带 cookie 的函数 epilogue）；宽松的 `grep -c 'call.*sub_4E73EB'` 会报 **1,145**，多出的 1 行是函数定义注释 `; void __thiscall sub_4E73EB(void *this)` 里的 `__thiscall` 命中 `call` 子串——这正是与审计同源的差 1 原因。只有 cookie 破坏才走这里。
- **`__call_reportfault`**（`0x4F142E`）：构造局部 EXCEPTION_RECORD/CONTEXT，`0x4F1522 SetUnhandledExceptionFilter`（`push 0; call`，置 NULL），`0x4F152F UnhandledExceptionFilter`。调用方：`sub_4F1557`（`0xC0000417`，`__invalid_parameter` 默认路径）与 `_abort`（`0x4FA2F2`，`0x40000015`）。`[已核]` 是 CRT 失败/无效参数/abort 路径，不是硬件 SEH 派发；`[推断]` 只在错误路径。
- **`int 3` / `__debugbreak`**（`[已核]`）：全 `.lst` 精确匹配到 1 处：`0x4EF312 int 3`，位于 `sub_4EF310`（`Concurrency::details::MultiWaitBlock`，`__debugbreak` 的桩，`0x4EF310..0x4EF312`）。取址证据指向 3 个 vtable 表项（`??_7SingleWaitBlock@@6B@` 等）；`[推断]` 防御/不可达 stub；若命中会产生 breakpoint 异常 `0x80000003`。
- **栈溢出/堆栈探测**：`__alloca_probe` / `__alloca_probe_16` / `__alloca_probe_8` 共 **39 个** `call` 点（`grep -c 'call.*__alloca_probe'`）；它们是 CRT 栈探测（`sub_43E9F0` 也在 `0x43EA07` 处调用）。目标无 `_resetstkoflw`（grep 无）；`.lst` 文本无 `__try/__except`，但 CRT 确有 SEH4 帧（§1.9，部分 filter 捕 AV/非法指令/FP），不是「没有任何 SEH」；`[推断]` 深度递归/大帧命中 guard page 会产生 `EXCEPTION_STACK_OVERFLOW`（`0xC00000FD`），而目标没有内建恢复；`[待核]` 运行期是否发生。
- **`RtlUnwind`**（`[已核]`）：IAT `0x51D268` 本身无直接 `FF 15` 调用；只有 thunk `j_RtlUnwind`（`0x5130B4`）被 3 处 `call`：`0x4E7066`、`0x506071`、`0x5068E3`。这是 C++ EH unwind 原语，不是异常来源；业务代码不直接调用（与审计一致）。
- **UEF 安装**：`SetUnhandledExceptionFilter` `FF 15` 调用点 **3 个**：`0x4F101F`（`___report_gsfailure` 置 NULL）、`0x4F1522`（`__call_reportfault` 置 NULL）、`0x503E03`（`sub_503DFE` 安装 `__CxxUnhandledExceptionFilter`）；`UnhandledExceptionFilter` 调用点 2 个（`0x4F102A`、`0x4F152F`）。`__CxxUnhandledExceptionFilter`（`0x503DBC`）只对 code `0xE06D7363` + nargs==3 + info[0] ∈ {`0x19930520`,`0x19930521`,`0x19930522`,`0x1994000`} 调 `terminate`（`0x4F0E60`），否则返回 0。`[待核]` 审计 §2.3 的「4 处」与本切片的 3 个 IAT 调用点不一致，可能是计数口径不同。
- **`setjmp`/`longjmp`**：`.lst` 无 `setjmp`/`longjmp` 调用；只有 `_seh_longjmp_unwind4`（`0x506016`）的折叠 helper 定义（未被直接 call，`[待核]` 是否完全无引用）。

#### 1.4.3 正常路径 vs 错误路径（`[已核]/[推断]`）

- **正常/业务异常路径**：`_CxxThrowException`（288 个调用点）是 C++ business exception 的主路径（含 14 个 SE_Exception catch、`BadAlloc_Exception`、`Draw_ReadBMP_Exception` 等）；但它本身不是硬件异常，translator 也不会因 `0xE06D7363` 被调用。`_set_se_translator` 的 translator 是**硬件/foreign 异常**转成 `SE_Exception` 的入口；`catch(SE_Exception)` 的 3 个函数是目标自己写的错误恢复/错误消息路径。
- **错误路径**：`sub_429460`/`sub_43E9F0` 的 SE handlers 只在 BMP/AGF/压缩等错误时触发；`sub_412290` 的 SE handler 是主循环的总兜底（格式化 + 虚分派 + 继续）。`___report_gsfailure`、`__call_reportfault`、`_abort`、`__invalid_parameter`、FP `__raise_exc_ex`、栈溢出都是错误/终止路径。
- **死代码/防御**：`0x47F8A5` 的 null 分支（静态不可达）、`0x4EF312 int3`。
- `[待核]` 正常游玩是否实际发生硬件 AV（BMP/AGF 数据坏、缺文件、越界等）——需要 Windows 上真实运行/注入故障确认；不能从静态路径断言。

### 1.5 当前 AOT 的 guest fault / SEH 处理

文件/符号（`[已核]`，读取日期 2026-12-17）：
- `apps/emulator-lift/src/core/memory.cpp`
  - `guestFault`（`memory.cpp:710`）：打印 `=== guest memory fault ===` 诊断（why/access/region/fault ea/hook）后 `std::_Exit(3)`；注释明确「**不是**可恢复的异常（M1 不做 SEH 展开，见 plan §9 R1）」。
  - Windows `vectoredHandler`（`memory.cpp:914`）：只对 `EXCEPTION_ACCESS_VIOLATION` / `EXCEPTION_IN_PAGE_ERROR` / `EXCEPTION_STACK_OVERFLOW` 采样；若 fault address 在 guest 空间 → `guestFault(...,&plat)` → `_Exit(3)`；否则 `hostFault` → `_Exit(4)`（`memory.cpp:859`）。`hostRegsFromContext`（`878`）只把宿主 x64/x86 `CONTEXT` 的寄存器抄成 `HostFaultRegs` 用于打印，**不是 guest x86 CONTEXT**。
  - POSIX `segvHandler`（`memory.cpp:1069` 附近）：只安装 SIGSEGV/SIGBUS（`installPlatformFaultHandler`，`1122`）；guest 分支 `guestFault` → `_Exit(3)`（且不打 ucontext guest 寄存器：`memory.cpp:1079` 注释 "POSIX 信号上下文未接入"）；host 分支 `captureHostFaultCtx` 后 `hostFault` → `_Exit(4)`。没有安装 SIGFPE/SIGILL。
  - `memory.h` 的 `FaultHook`、`fault_state.cpp` 的 `aotFaultHook` 只是诊断钩子（打印 guest 寄存器/栈/脚本现场）；`docs/03-emulator/guest-fault-report.md` 说明 `eip` 是块 EA（不是逐指令），`fault ea` 才是本次 fault。
- `apps/emulator-lift/src/core/seh.h` / `seh.cpp`
  - guest 侧 `Seh` 状态机只处理 **guest 调用** `RaiseException`/`RtlUnwind`：`shimRaiseException`（`kernel32_bootstrap.cpp:1050`）与 `shimRtlUnwind`（`1070`）只搬参数并把控制交给 `kSehDispatchEa`（`0x7FFEF010`）；`Seh::beginRaise`（`seh.cpp:251`）/`beginUnwind`（`326`）在 guest 栈铺 `EXCEPTION_RECORD` 0x50、x86 `CONTEXT` 0x2CC、`DISPATCHER_CONTEXT` 0x40，`snapshotContext`（`197`）写 GPR/EFLAGS/EIP/ESP/段，`dispatchHandler`（`410`）沿 `fs:[0]` 链调用 guest handler；`loadContext` 装载 CONTEXT；`RtlUnwind` 支持 TargetIp/TargetFrame。`seh.h:54-56` 的明确不做包括「**把宿主 fault 变成 guest SEH**」。
  - `beginRaise` 有一条明确限制（`seh.cpp:254-263`）：`levels_` 非空时直接 `pending_stop_ = "嵌套 RaiseException … 本线不支持嵌套异常"`；嵌套深度上限为 1。`beginUnwind` 允许嵌套到 `>=16` 才停。
- 结论：**当前 AOT 没有任何 host fault → guest x86 CONTEXT / `_EXCEPTION_POINTERS` → guest translator / guest SEH 的路径**。它有「guest 自己调用 `RaiseException`/`RtlUnwind`」的 x86 SEH 状态机（并合成 guest ER/CONTEXT），但这与「宿主硬件 fault 转 guest SEH」是两件事。
- `[推断]` 由于目标 CRT 是静态链接、旧的 AOT closure 包含 `sub_412290`（`aot/closure.txt:139`）与 `_set_se_translator`（`aot/closure.txt:1058`），旧的 AOT 本来可以让 guest `_set_se_translator` 写入 guest PTD；但：
  - 没有 host fault 进入状态机的入口；
  - 即使显式 `RaiseException` 触发 CRTT 的 `__CxxFrameHandler3` → translator，translator 在 handler 里再 `RaiseException(0xE06D7363)` 会撞 `beginRaise` 的嵌套限制（`seh.cpp:254-263`）。
- 缺口清单（给新方案的证据，不是新方案前提）：
  1. 宿主 fault 捕获目前只到诊断/退出，没有可恢复的 guest fault 语义；
  2. 没有 host fault → guest x86 `EXCEPTION_RECORD`/`CONTEXT`/`_EXCEPTION_POINTERS` 的合成；
  3. 没有 **fault 点 guest EA** 的逐指令映射（AOT 只有块 EA；`guest-fault-report.md`）；
  4. 没有 per-thread translator 状态到 host fault 的接线；
  5. 没有允许 translator 在 SEH handler 内再抛的嵌套机制；
  6. 旧的 `guestFault` 是 `_Exit(3)`，没有 `_set_se_translator`/`catch(SE_Exception)` 语义；
  7. POSIX 侧连 guest fault 的 host ucontext 都没接入（guest 分支）；
  8. 旧 AOT 的 SEH 状态机只覆盖 x86；不能直接用于新的 host C++ EH 模型。

### 1.6 新方案若保留/不保留 `_set_se_translator`：机制、选项、影响

> 只列事实/选项/影响，不裁决。两端按 2026-12-17 平台口径并列；**win64 与 macOS arm64 同等重要**。

#### 1.6.1 公共部分（两端都适用，guest 侧语义）

1. **Per-thread translator 状态**：
   - 目标语义：`_set_se_translator(fn)` 是每个 guest 线程一份；返回旧值；无默认 translator；新线程不继承（目标没给 worker 设置）；主循环安装 `sub_4539B0`、退出复位 0。
   - 新方案需要两选一（或组合）：① 把 guest CRT 的 `_set_se_translator`/PTD（`__getptd` 的 FLS/TLS，`+0x80`）按目标代码翻译；② 提供 handle-aware CRT/运行时等价，把 translator 句柄存在每 guest 线程的 `thread_local`/guest TEB 状态中，返回旧值。`[推断]` 若选 ②，必须同时覆盖 `_set_new_handler`/FLS/TLS 等 CRT 启动状态（审计 §5.2 的程序装载/CRT 启动项）才不会与 guest CRT 代码不一致。
   - 线程模型：用户已定真线程；每个 guest 线程要有一份 guest TEB/PTD（win64 也需模拟 guest FS/TEB；macOS 更没有 TEB）；新线程初始化 translator=NULL。主线程 install/reset 对应 0x4122CE/0x41389C。
2. **故障捕获与故障点映射**：
   - 选项 A（helper 显式检查）：所有 guest 访存经生成的 helper；helper 检查 guest 范围/提交状态，失败时构造 guest ER/CONTEXT 并在正常调用上下文里抛/转交。优点：可移植（两端同构）、不依赖 signal/VEH、确定性好；缺点：本来属于 §1.1 UB 的非法指针也被建模（与「UB 不要求模拟」冲突，需要裁决），每次访存多检查，非访存硬件异常（除零/FP/int3/栈溢出）另需检查。
   - 选项 B（宿主 trap）：win64 用 VEH / host SEH；macOS 用 SIGSEGV/SIGBUS（或 Mach exception ports）；由 handler 记录 fault 地址、宿主 PC 与访问方向，再转到安全点处理。优点：无每访问检查、覆盖硬件 trap；缺点：需要 host PC→guest EA 映射、宿主/guest fault 区分、从 handler 安全转出（不能在信号/VEH handler 里直接 throw C++），并且两端实现不同。
   - 故障点字段：ER 的 `ExceptionCode`（AV=`0xC0000005`）、`ExceptionFlags`（硬件 AV 通常 0；目标 `_CxxThrowException` 是 1）、`ExceptionAddress`（faulting guest EIP）、`NumberParameters`（AV 为 2）、`ExceptionInformation[0]`（0=read,1=write,8=execute）、`[1]`（fault guest EA）；CONTEXT 的 0x2CC 布局（上表）。**`ExceptionRecord.ExceptionAddress` 与 `CONTEXT.Eip` 都必须来自 guest 指令 EA**，不能是 host PC。当前目标 catch handler 不读 `CONTEXT.Eip`，但读 `ER.ExceptionAddress` 且打印；ERA 需准确；若以后其他 handler 读 Eip，同样需要。
3. **Guest x86 CONTEXT 的完整性与「guest 寄存器已 SSA 化」的冲突**：
   - 目标 handler 读 **15 个 CONTEXT 字段**（GPR、ESP、EBP、EFLAGS、段寄存器）；translator 整块复制 0x2CC。新方案 §1.3/§1.4 取消 guest ESP/EBP/逐函数寄存器状态，`[推断]` 无法自然还原这些字段。
   - 选项：① 维护 shadow guest 寄存器/栈指针（代价与 SSA/host 栈目标冲突）；② 在故障点/访存 helper 传入所需字段的元数据（编译器要为每个可能 fault 的访存保留这些值，实际等于部分保留 guest 状态）；③ 只合成 ER 与最小 CONTEXT（Eip/Eip/fault address），其余置 0/近似，接受错误文本差异（显式行为差异）；④ 仅在 translator/错误路径按需重建（需要 compiler 映射/恢复点）。**这是保留 translator 的主要成本/影响之一**。
4. **translator 调用与异常对象/类型**：
   - 目标真实路径：硬件异常 → 帧 handler 搜索到 foreign 分支 → 以 `(code, &_EXCEPTION_POINTERS)` 调 translator → translator 抛 `SE_Exception`（0x33C 对象，ER+CONTEXT+desc）→ C++ EH 按 `SE_Exception` 类型匹配并进入 catch。translator 本身 `noreturn`（总是抛），目标只装一个 translator。
   - 新方案（§1.6 计划用 host C++ 编译器/异常运行时替代 guest EH 运行时）需要：① 保留/实现 per-thread translator 句柄与调用时机；② 把 translator 的 `__CxxThrowException` 表示成 host throw；③ host 异常对象携带与 guest 布局兼容的 payload（或 guest arena 对象句柄）；④ 把 guest `catch(SE_Exception)` 映射为宿主 catch/手工类型匹配（`SE_Exception` 类型描述、`catch(...)`、RTTI/多态）；⑤ host unwinder 沿翻译后的 guest 帧展开（§1.6 已定），不要在 guest 侧再走 x86 `fs:[0]`/`RtlUnwind`。**注意**：`SE_Exception` 是业务自定义类型，不是标准库；不能只按「库形态识别」处理。
   - 若目标 translator 抛出点所在的 frame 有 `/EHs` 标志（EHFlags bit0=1），目标不会调 translator；目标业务相关函数 EHFlags=0。新方案若要完全等价，需要保留类似「heterogeneous frame flags」判定；若只保留「故障→translator」的统一处理，需登记与目标在 `/EHs` 帧上的差异。
   - `0x43EB7A` 等 handler 读 CONTEXT 只是错误文本；但错误文本会进入 `Draw_ReadBMP_Exception`/`Command_ShowMessage_Exception` 对象（作为字符串/指针），可能显示给用户。若把 CONTEXT 字段近似/置零，错误信息会变；这是显式差异，不是完全不可观察。
5. **异常展开与 host C++ / host 异常的关系**：
   - 若在 helper 内直接 throw host 异常，host unwinder 自然沿 host 栈展开到翻译后的 guest catch；这与 new plan §1.6 的 host unwinder 一致。
   - 若用宿主 trap（win64 VEH / macOS signal），不能在 trap handler 直接做 C++ throw（信号/异常回调上下文约束）；需要：捕获 → 设置 per-thread pending fault/CONTEXT → 在安全点（如返回 guest 函数/shim 边界）抛 host 异常，或用宿主机制恢复栈。新旧方案都需要明确这个「安全点」。
   - 宿主自身的 C++ 异常与 guest 异常要隔离：host shim/运行时错误不能被 guest `catch(...)` 误接；guest `SE_Exception` 也不能被 host 的兜底 catch 吞掉。需要明确的异常标记/类型/边界。
6. **多线程**：
   - per-thread translator + per-thread guest TEB/PTD + per-thread host fault context；worker 线程的 translator 为 NULL（目标未安装），所以 worker 上的 `catch(SE_Exception)` 不应凭空生效；C++ 异常/Guest EH 不跨线程。主循环的 catch 也不是 worker 线程的 handler。
   - 线程创建（目标用 `CreateThread`/`__beginthreadex`）必须初始化新线程的 guest 状态（`thread_local`/TEB/PTD）且不继承主线程 translator。若用真线程，host 的 `thread_local` 与 guest TEB 映射要一致。
   - 并发 fault handler 需区分线程；POSIX 信号 handler 是进程/线程语义（每线程信号栈/`ucontext`），需按 faulting thread 取 guest 上下文；win64 VEH 需按当前线程取 guest 状态。

#### 1.6.2 win64 侧要点

- `[已核/事实]` 目标 `_set_se_translator` 是 guest CRT 静态函数；win64 宿主自己的 CRT 也提供 `_set_se_translator`，但它接收的是**宿主 x64** Win32 异常/`CONTEXT`，**不是** guest x86 布局；不能直接拿它充当目标桥。
- 如果要保留目标 translator 行为：
  - 可以用 host VEH / host SEH 捕获 guest 访存 fault，但要把 host x64 `EXCEPTION_POINTERS`/`CONTEXT` 映射为 guest x86 `EXCEPTION_RECORD`/`CONTEXT`（0x50/0x2CC），再由 guest translator 消费；host `ExceptionAddress`/`CONTEXT.Rip` 不是 guest EIP，需要生成代码的 guest EA 映射。
  - 或走 §1.6.1 的 helper 显式检查，避开 host SEH 回调；这样 win64 与 macOS 可以共用同一 guest 语义层。
  - 宿主 TEB/FS：guest 代码的 `fs:[0]` 是 guest TEB 的 SEH 链；host x64 的 FS/GS 不是它。新方案若不保留 guest SEH 链，需确保 guest 代码不再依赖它（或提供 guest TEB 模拟）。per-thread translator 状态可选 guest TEB/PTD 或 host `thread_local`，但必须与 guest 线程 1:1。
  - host `/EHa`、host `catch(...)`、host 异常过滤器不能误接 guest 异常；host 的 `__CxxUnhandledExceptionFilter` 行为（只处理 C++ 异常码）说明「UEF 不等于 SEH 派发」。
- `[推断]` 在 win64 上，host 端抛 C++ 异常跨 x64 帧是自然可用的；但「guest 的 translator 语义」仍需要 guest x86 结构合成和 per-frame/try 判定，不是把 host `_set_se_translator` 打开就自动得到。

#### 1.6.3 macOS arm64 侧要点

- 没有 Windows SEH、没有 TEB、没有 `_set_se_translator` 运行时；guest 的 `SE_Exception`/translator/CONTEXT 只能由模拟器**自行实现**。
- 捕获选项：
  1. **访存 helper 显式检查**（优先可移植的做法，选项而非裁决）：在 guest arena 的 helper 检查范围/提交位，失败时在正常 C++ 调用上下文构造 guest ER/CONTEXT 并抛/路由；两端可共用。代价同 §1.6.1。
  2. **signal**：`sigaction(SIGSEGV/SIGBUS/SIGFPE/SIGILL...)` + `sigaltstack`；从 `ucontext`（arm64）读 host PC/fault 地址；记录 pending fault 后转到安全点，再构造 guest 结构/throw。不能从 signal handler 直接 C++ throw。`[待核]` host arm64 signal handler 内栈/异常安全细节。
  3. **Mach exception ports**：用 task/thread exception port 捕获 `EXC_BAD_ACCESS` 等；比 signal 更底层，需设置端口、读取 thread state、回复；`[待核]` 权限与实现成本。无论哪种，最终仍要合成 guest x86 结构、per-thread 状态和安全点。
- macOS arm64 没有 guest TEB：若翻译 guest CRT/TLS/FLS（`_set_se_translator` 通过 `__getptd` 写 `+0x80`），需在 arena 建 guest TEB/FLS 或把 CRT 函数 shim 掉；`thread_local` 只能做 host 侧索引，不能替代 guest `fs`。
- macOS arm64 宿主页 16KiB（旧 AOT 注释）与 guest x86 4KiB 页差异会影响 guest 提交/故障粒度；不是 SEH 语义本身，但影响「哪些访问会 fault」；新方案的 guest 地址空间设计需注意。
- 若目标硬件异常在 macOS 侧是「ABI/语义模拟」而非真实 Windows SEH，那么 `_set_se_translator` 的保留与否在 macOS 上完全是新运行时的实现选择；不能拿 win64 的宿主实验结果直接推断 macOS（反之亦然）。

#### 1.6.4 不保留 `_set_se_translator` 的显式行为差异

- 行为：所有 guest 硬件异常（AV、FP、int3、栈溢出等）在新运行时按 abort/诊断处理，不再转成 `SE_Exception`，也不再进入目标业务 catch。
- 目标会失去的错误恢复/消息路径（`[已核]` 代码路径存在，`[待核]` 正常玩法触发频率）：
  - `sub_412290` 主循环 `catch(SE_Exception)`（`0x413628`）：目标把异常格式化（异常码/名、EXEC_ADDRESS、MODE、VALUE、15 个寄存器、段 selectors）并调用 `sub_4034F0` 虚拟分派，然后继续主循环；新运行时则 abort；
  - `sub_429460` 的 `catch(SE_Exception)`（`0x42966A`）：目标抛 `Command_ShowMessage_Exception`（显示/上抛）；新运行时 abort；
  - `sub_43E9F0` 的 12 个 `catch(SE_Exception)`：目标格式化 BMP/AGF/compress 等错误文本并抛 `Draw_ReadBMP_Exception`；新运行时 abort。
- `/EHa` 下目标的 `catch(...)` 还可能接住 foreign 异常（若 translator 未安装/未抛）；不保留整个硬件 SEH 语义时，这些 `catch(...)` 行为也不复现（需按 `/EHa` 的实际可达面另核）。
- 显式 guest `RaiseException`（例如 CRT FP helper `__raise_exc_ex`、C++ `_CxxThrowException`）与「宿主硬件 fault」要分清：`_CxxThrowException` 在计划中改为 host throw（不依赖 translator）；FP helper 的显式 `RaiseException` 若仍作为 guest API 执行，会走目标 SEH/translator 语义；若也改成 abort/host throw，需单独登记差异。`0x47F8A5` 按 §1.4 静态不可达。
- 保留 vs 不保留的影响面（不裁决）：保留需要 §1.6.1 的所有机制、影响正常路径之外的错误路径与多线程；不保留则需要在方案 §1.6/§3.2 写明「目标 `_set_se_translator`/`catch(SE_Exception)` 错误恢复不复现」以及 abort 形态（win64/macOS 分别是什么），并接受错误消息/错误恢复差异。
- 需要写进方案/裁决的字段：是否保留；若保留，支持哪些异常码（至少 AV；是否 FP/INT/栈溢出/int3）；故障捕获用 helper 显式检查还是 host trap；CONTEXT 哪些字段必须精确（目标读的 15 个）以及其余字段/错误文本是否允许差异；per-thread/TLS/FLS 的表示（翻译 guest CRT 还是 shim）；host C++ 异常与 guest catch 的匹配/边界；多线程/worker 线程策略；abort 形态与诊断。这里只列事项，不裁决。

### 1.7 审计 §2.2/§2.3 的 EH 清点、SEH4 帧与 Quit 路径

**命令/读数（2026-12-17）**：
- 名称/文本口径（`.lst`）：`grep -c '_except_handler[34]'` = **0**；`grep -c '__try'` = **0**；`grep -c '__finally'` = **0**；`grep -c ';   try {'` = **1773**（C++ try 注解）。
- 其他：`grep -c 'catch(SE_Exception)'` = **20**；`grep -c 'HandlerType.*SE_Exception'` = **14**；`grep -c 'call.*__alloca_probe'` = **39**；`grep -c 'call    sub_4E73EB'` = **1,144**（宽松 `call.*` = 1,145，多 1 行函数定义注释，见 §1.4.2）。
- **补扫（`seh4scan.py`/`seh4map.py`/`seh4tables.py`）**：`__SEH_prolog4` 调用 **38**、`__SEH_epilog4` 调用 **36**、`__except1` 调用 **5**、`__except2` 调用 **1**（与 `eh-patterns` 一致；call 点都在 collapsed 区间，所以 `.lst` 展开视图里看不到）。38 个 `__SEH_prolog4` 调用落在 38 个互不相同的函数（全部 CRT/STL/ConcRT；无业务 `sub_*`）；36 个 `__SEH_epilog4` 中 34 个是 collapsed FUNCTION、2 个是 collapsed chunk（`_setlocale` 0x4e9b6f、`__setmbcp` 0x4f3ebc）。缺 epilog 的 2 个函数是 `__callthreadstartex`、`_inconsistency`（两者无正常返回路径，见 §1.9）。
- **额外 inline 帧（本切片新增）**：`__IsNonwritableInCurrentImage`（`0x505240`）直接 `push -2; push 0x54d420; push 0x4f1290; fs:[0]`，不经过 `__SEH_prolog4`；其 scope table `0x54d420` 是第 39 个 GSCookie 表。因此实际 SEH4 帧 = **39**、scope table = **39**、records = **47**（14 条非零 filter + 33 条 filter=0）。
- 名称计数 `_except_handler3/4`=0 **仍然成立**，但只是 symbol/标签计数：实际共享 handler 是 `0x4F1290`（IDA 名 `SEH_505240`，没有 `_except_handler4` 符号），`__SEH_prolog4` 硬编码 `0x4F1290`（`0x4F1230` 字节起始 `68 90 12 4F 00`）；`_EH4_CallFilterFunc`/`_EH4_TransferToHandler`/`_EH4_GlobalUnwind2`/`_EH4_LocalUnwind` 是它的组成部分，不是死代码。**⇒ 审计 §2.1/§2.2/§2.3 的「AGE 没有 `__try/__except` / 无 `__finally` / 无 C 风格 SEH frame」被独立复核推翻**（grep 的名称/文本读数仍为 0；实际帧不是 0）。详见 §1.9。
- `_seh_longjmp_unwind4`（`0x506016`）定义存在，但 `.lst` 无 `setjmp`/`longjmp` 调用（1 行提到 longjmp 就是函数名）；`[推断]` 不构成业务异常路径。

**Quit 与 SEH 区分（`[已核]`）**：
- WndProc = `sub_4B92F0`；`0x4B92F0` 序言是 `push ebp; mov ebp,esp; sub esp,124h; mov eax,ds:dword_559A68; xor eax,ebp; mov [ebp-4],eax`，**无 `push -1; push handler; fs:0`、无 EH 注册**。函数中 `0x4BA973 mov [ebp+var_37C.lpfnWndProc], offset sub_4B92F0` 是注册 WndProc；全镜像 `PostQuitMessage` 唯一代码调用 `0x4B9691`（在 `sub_4B92F0` 的 WM_DESTROY case 附近；`0x4B9686` 有 `ShowWindow`）。
- `_WinMain@16` 在 `0x4BA890` 的标准 EH 序言：`push -1; push _WinMain@16_SEH; fs:0; ... fs:0 = &EC`，FuncInfo `0x54AB0C`。
- 主循环调用：`0x4BB517 call sub_412290`；随后 `0x4BB51C ; try {` 才开始，catch(...) 在 `0x4BB564`（`catch(...) // owned by 4BB51C`），清理块附近有 `CloseHandle`、`Sleep`、`CoUninitialize`、`FreeLibrary` 等（`0x4BB538..0x4BB5A4`）。
- ⇒ Quit 路径 = `PostQuitMessage`（OS 消息）→ 主循环退出（复位 translator 于 `0x41389C`）→ `_WinMain` 的 C++ `catch(...)` 清理。**不是 WndProc 的 SEH**；`_WinMain` 的 catch 也不覆盖 `0x4BB517` 的主循环调用（try 在其后开始）。若方案 §1.6 写「WndProc 的 Quit 路径保留支持」，需要裁清/改写为「`_WinMain` 的 C++ EH 退出清理」；本报告不裁决方案文字。
- 新增 SEH4 事实：PE entry `start`（`0x4EDBDE`，`call 0x5044C4; jmp 0x4EDA71`）→ `___tmainCRTStartup`（`0x4EDA71`，SEH4 prolog 在 `0x4EDA78`）→ `_WinMain`（调用点 `0x4EDB86`）。`___tmainCRTStartup` 的 SEH4 frame 包住 `_WinMain` 调用，其 filter `0x4EDBA0` 调 `__XcptFilter`；但 Quit 的正常退出不触发 filter，Quit 不是 SEH 的结论不变。

### 1.8 与审计/附件不一致或需补全的地方（汇总）

1. **`sub_429460` 的 SE handler 重抛类型**（`review-r2-eh-threads.md:401`）：实际为 `Command_ShowMessage_Exception`（`0x42976A/0x429776`），不是 `Draw_ReadBMP_Exception`。`sub_429460` 同时有独立的 `catch(Draw_ReadBMP_Exception)`（`0x429604`），可能被混淆。
2. **`RaiseException(0xC0000005)` 的「显式抛 AV（MF 相关）」**（r2:255-256）：代码存在，但 `sub_47F890` 的 null 分支在 4 个直接调用点都被非空检查挡住，且未发现取址/间接入口；调用链是 `CDummyModule` 析构/静态 teardown 的 cleanup helper。按静态可达性它是死 defensive branch；不能当作正常/错误恢复路径。审计只给位置，补全后应避免把它列为 MF 可达 AV 源。
3. **`RaiseException` IAT 调用点数量**：本次 4 处（`0x47F8A5`、`0x4E8AB0`、`0x50567A`、`0x50C5A9`）；审计/r2 只列前两处。新增两处属于 CRT FP 异常/`exception_ptr` 重抛，不是业务硬件错误。
4. **`SetUnhandledExceptionFilter` 数量**：本次按 `FF 15 B8 D0 51 00` 找到 3 个调用点（`0x4F101F`/`0x4F1522`/`0x503E03`）；审计 §2.3 写「4 处」。未复现第 4 处；需确认审计脚本/口径。
5. **3 个 `catch(SE_Exception)` 站点**：函数级 `0x412290`/`0x429460`/`0x43E9F0` 正确；实际 handler stub 14 个、catch 子句 20 条（部分 try 共用 handler）。`0x413628` 不重抛，`0x42966A` 抛 `Command_ShowMessage_Exception`，其余 12 个抛 `Draw_ReadBMP_Exception`。
6. **Quit 路径的表述**：审计「Quit 清理是 `_WinMain` 的 C++ catch(...)」正确；需补「try 从 `0x4BB51C` 开始，位于主循环调用 `0x4BB517` 之后；WndProc 没有 SEH」。方案 §1.6 若保留「WndProc 的特殊退出路径」措辞，需要按此载明（由方案作者裁决）。
7. **审计「AGE 没有 C 风格 SEH frame」被推翻（§2.1/§2.2/§2.3，新增 §1.9）**：`_except_handler3/4` 名称计数 0、`__try`/`__finally` 文本 0 仍成立，但实际有 **39 个 SEH4 帧**（38 个 `__SEH_prolog4` 调用 + 1 个 inline `0x505240`；`__SEH_epilog4` 36；39 个 scope table、47 条 record：14 条有 filter 的 `__except` 形状 + 33 条 filter=0 的 `__finally`/cleanup 形状；全部在 CRT/STL/ConcRT，未发现业务 `sub_*` 自有 SEH4 帧），共享 handler `0x4F1290`（无 `_except_handler4` 符号）；`_EH4_*` 是它的组成部分，不是死代码。审计的「无 `__try/__except`、无 `__finally`」不能由名称 0 推出。`___tmainCRTStartup` 的 SEH4 帧在 PE entry → `_WinMain` 的启动链上。
8. **`eh-patterns` 数字的独立复核**：`__SEH_prolog4` 38 / `__SEH_epilog4` 36 / `__except1` 5 / `__except2` 1 与 `eh-patterns` 一致；但实际 SEH4 帧 **39**（多 1 个 inline `__IsNonwritableInCurrentImage @0x505240`、scope table `0x54D420`）。5/1 个 `__except1/2` 调用不是 SEH4 filter：它们位于 `_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`，是 CRT FP 数学错误 helper（调用 `__raise_exc_ex`）。`eh-patterns` 的 `___CxxFrameHandler3` 78 个 chunk-only handler stub 与 466 个可见合计 544 本切片未独立复核（不影响 SEH4 结论）。

### 1.9 SEH4 帧补充复核（eh-patterns 补扫；独立复核）

#### 1.9.1 读数与 `eh-patterns` 的异同

- `seh4scan.py`（按 PE 字节扫 `E8` 到目标函数，读 2026-12-17）：`__SEH_prolog4` = **38**、`__SEH_epilog4` = **36**、`__except1` = **5**、`__except2` = **1**——四个数与 `eh-patterns` 完全一致。
- 38 个 prolog 调用点落在 **38 个不同函数**（`seh4map.py`，全部 CRT/STL/ConcRT；无业务 `sub_*`）；36 个 epilog 与 36 个函数一一对应；差 2 个函数是 `__callthreadstartex`（prolog call `0x4EA323`）与 `_inconsistency`（`0x4F0EB3`）——两者正常路径都以 noreturn 调用结束（`__callthreadstartex` 调 `0x4EA2FD`→`ExitThread`；`_inconsistency` 调 `terminate`），没有正常 `ret` 路径调用 epilog。`__SEH_epilog4` 的 36 个调用点中 34 个是 collapsed FUNCTION、2 个是 collapsed chunk（`_setlocale` 的 `0x4E9B6F`、`__setmbcp` 的 `0x4F3EBC`），与 `eh-patterns` 的“34 + 2”一致。
- **本次独立复核新增 1 个 inline SEH4 帧**：`__IsNonwritableInCurrentImage`（`0x505240`）没有调用 `__SEH_prolog4`，而是直接执行
  `0x505245 push -2; 0x505247 push 0x54D420; 0x50524C push 0x4F1290; 0x505251 mov eax,fs:[0]; ...; 0x50526C mov fs:[0], eax`。
  其 scope table `0x54D420` 是 `.data` 中第 **39** 个 `GSCookieOffset` 表（38 个被 `__SEH_prolog4` 调用引用，这个未被）。所以：**实际 SEH4 帧 = 39，而不是 38**；scope table = 39，scope record = **47**（38 个 prolog 帧的 46 条 + inline 帧的 1 条：14 条非零 filter + 33 条 filter=0）。`eh-patterns` 的 38 是 `__SEH_prolog4` 调用数；把 inline 帧也算上应为 39。
- `__SEH_prolog4`（`0x4F1230`）字节起始 `68 90 12 4F 00`（`push 0x4F1290`），后续 `push fs:[0]`、`mov eax,[esp+0x10]`、`mov [esp+0x10],ebp`、`lea ebp,[esp+0x10]`、`sub esp,eax`、保存 ebx/esi/edi、cookie、`push [ebp-8]`、`lea eax,[ebp-0x10]`、`mov fs:[0],eax`、`ret`；`__SEH_epilog4`（`0x4F1275`）恢复 `fs:[0]`、寄存器、`esp/ebp` 后 `ret`。调用方先 `push <frame_size>; push <scope_table>; call 0x4F1230`（例：`__ArrayUnwind` `0x4E7811: push 0x14; push 0x54C358; call 0x4F1230`）。`__SEH_prolog4` 硬编码 handler `0x4F1290`；全 `.text` 只有两处 `68 90 12 4F 00`：`0x4F1230`（helper 本身）和 `0x50524C`（inline 帧），所以本轮枚举的 39 个帧共用同一个 handler。
- 39 个 SEH4 帧全部在 CRT/STL/ConcRT 命名函数内；**未发现业务 `sub_*` 函数作为这 39 个帧的所属函数**。这是“按本切片可见的调用/帧枚举”的结论；不排除未被识别到的其它 handler 形式（下界）。

#### 1.9.2 handler `0x4F1290` 是谁、处理哪些异常码

- `0x4F1290`（`.lst` 名 `SEH_505240`，399 字节）**没有** `_except_handler4` 这个符号/名字；它由 `__SEH_prolog4` 硬编码，功能上就是 MSVC 的 SEH4 handler（`_except_handler4` 角色）：
  - `ebx = EstablisherFrame`；`esi = [ebx+8] ^ cookie`（scope table）；校验 `GSCookieOffset`/`EHCookieOffset` 相关 cookie（`[esi]/[esi+8]` 等）；`edi = ebx+0x10`。
  - 若 `ExceptionRecord->ExceptionFlags & 0x66` 非 0（unwinding），跳到 `0x4F13FF`：按 scope record 的 `EnclosingLevel` 链调用 `_EH4_LocalUnwind`（`0x50607B`），收尾处理。
  - 否则从 `[ebx+0xC]` 的当前 state（prolog 后由函数体写，如 `__ArrayUnwind` 在 `0x4E781D` 写 `0`）遍历 scope record：`if [entry+4] != 0` 调 `_EH4_CallFilterFunc`（`0x506032`），filter 返回值 `<0` → 继续执行、`0` → 下一个 state、`>0` → `_EH4_GlobalUnwind2`（`0x506062`）/`_EH4_LocalUnwind`（`0x50607B`）/`_EH4_TransferToHandler`（`0x506049`）。
  - `if (ExceptionRecord->ExceptionCode == 0xE06D7363 && off_530390 != 0)`：先调 `__IsNonwritableInCurrentImage(&off_530390)`（`0x505240`），再调 `___DestructExceptionObject(ExceptionRecord, 1)`（`[0x530390]`，`0x4F139A`）。`off_530390` 在 `.data` 是 `___DestructExceptionObject` 指针。这是 C++ 异常对象清理钩子，**不是** translator。
  - `0x4F1290` 本身**没有按异常码白名单**：除上述 `0xE06D7363` 特判外，所有异常码都交给 scope filter；`__except1/2` 不在这个 handler 的 filter 调用里。处理哪些码取决于具体 filter（见 §1.9.3/§1.9.4）。
- `_EH4_CallFilterFunc`（`0x506032`）把 EBP 设为 `EstablisherFrame` 后 `call ecx`（filter），因此 filter 代码可以使用所属函数的 `[ebp-...]` 局部；`_EH4_TransferToHandler`/`_EH4_LocalUnwind` 是真正的 handler/finally 转移/清理。

#### 1.9.3 38 个 `__SEH_prolog4` 帧 + 1 个 inline 帧（scope table / record）

下表的记录格式为 `FilterFunc / HandlerFunc`（`0` = 无 filter）。scope table 头部 4 个 dword 为 `GSCookieOffset`/`GSCookieXOROffset`/`EHCookieOffset`/`EHCookieXOROffset`（`.lst` 标签已给），每条 record 为 `{EnclosingLevel, FilterFunc, HandlerFunc}`。

| prolog call EA | 所属函数 | scope table | records | FilterFunc / HandlerFunc |
|---|---|---|---|---|
| `0x4e7818` | __ArrayUnwind(void *,uint,int,void (*)(void *)) | `0x54c358` | 1 | F=offset loc_4E7834 / H=offset loc_4E785D |
| `0x4e7876` | eh vector destructor iterator'(void *,uint,int,void (*)(void *)) | `0x54c378` | 1 | F=0 / H=offset loc_4E78BA |
| `0x4e8708` | __onexit | `0x54c398` | 1 | F=0 / H=offset loc_4E8737 |
| `0x4e8b81` | eh vector constructor iterator'(void *,uint,int,void (*)(void *),void (*)(void *)) | `0x54c3b8` | 1 | F=0 / H=offset loc_4E8BC7 |
| `0x4e9a10` | _setlocale | `0x54c3d8` | 3 | F=0 / H=offset loc_4E9B75; F=0 / H=offset loc_4E9B32; F=0 / H=offset loc_4E9B44 |
| `0x4ea323` | __callthreadstartex | `0x54c410` | 1 | F=offset byte_4EA33D / H=offset loc_4EA351 |
| `0x4eda78` | ___tmainCRTStartup | `0x54c858` | 1 | F=offset loc_4EDBA0 / H=offset loc_4EDBB4 |
| `0x4edbef` | _printf | `0x54c878` | 1 | F=0 / H=offset loc_4EDC7C |
| `0x4edd5c` | _flsall | `0x54c898` | 2 | F=0 / H=offset loc_4EDE26; F=0 / H=offset loc_4EDDF2 |
| `0x4ede36` | _fflush | `0x54c8c0` | 1 | F=0 / H=offset loc_4EDE78 |
| `0x4ee1f2` | _doexit | `0x54c8e0` | 1 | F=0 / H=offset loc_4EE316 |
| `0x4ee497` | ___RTtypeid | `0x54c920` | 1 | F=offset loc_4EE4EF / H=offset loc_4EE503 |
| `0x4ee7ac` | ___RTDynamicCast | `0x54c9a0` | 1 | F=offset word_4EE8B6 / H=offset loc_4EE8CA |
| `0x4ee959` | _fclose | `0x54c9e8` | 1 | F=0 / H=offset loc_4EE9BB |
| `0x4efb67` | type_info::_Type_info_dtor(type_info *) | `0x54cb20` | 1 | F=0 / H=offset loc_4EFBC7 |
| `0x4efd3f` | ___FrameUnwindToState | `0x54cb40` | 2 | F=0 / H=offset loc_4EFDF4; F=offset loc_4EFDB6 / H=offset loc_4EFDC0 |
| `0x4efe60` | ___DestructExceptionObject | `0x54cb68` | 1 | F=offset loc_4EFE9C / H=offset loc_4EFEA5 |
| `0x4effae` | CallCatchBlock(EHExceptionRecord *,EHRegistrationNode *,_CONTEXT *,_s_FuncInfo const *,void *,int,ulong) | `0x54cbe0` | 2 | F=0 / H=offset loc_4F00C7; F=offset loc_4F0037 / H=offset loc_4F0040 |
| `0x4f014a` | ___BuildCatchObjectHelper | `0x54cc08` | 1 | F=offset loc_4F02AE / H=offset loc_4F02B2 |
| `0x4f02c9` | ___BuildCatchObject | `0x54cc28` | 1 | F=offset loc_4F0347 / H=offset loc_4F034B |
| `0x4f0a08` | __initptd | `0x54cc80` | 2 | F=0 / H=offset loc_4F0A9D; F=0 / H=offset loc_4F0AAC |
| `0x4f0b4f` | _freefls(x) | `0x54cca8` | 2 | F=0 / H=offset loc_4F0C5F; F=0 / H=offset loc_4F0C6B |
| `0x4f0e67` | terminate(void) | `0x54ccd0` | 1 | F=offset loc_4F0E80 / H=offset loc_4F0E84 |
| `0x4f0eb3` | _inconsistency(void) | `0x54ccf0` | 1 | F=offset loc_4F0ED0 / H=offset loc_4F0ED4 |
| `0x4f3a26` | ___updatetmbcinfo | `0x54cd10` | 1 | F=0 / H=offset loc_4F3AB7 |
| `0x4f3d2f` | __setmbcp | `0x54cd30` | 1 | F=0 / H=offset loc_4F3E89 |
| `0x4f41a7` | ___updatetlocinfo | `0x54cd50` | 1 | F=0 / H=offset loc_4F420D |
| `0x4f5a27` | __mtinitlocknum | `0x54cd70` | 1 | F=0 / H=offset loc_4F5AD9 |
| `0x4fd420` | Concurrency::details::ContextBase::DetachStealers(void) | `0x54cfe0` | 2 | F=0 / H=offset loc_4FD53C; F=0 / H=offset loc_4FD52D |
| `0x504d33` | __write | `0x54d3a0` | 1 | F=0 / H=offset loc_504DF5 |
| `0x504e2d` | __commit | `0x54d3c0` | 1 | F=0 / H=offset loc_504EF4 |
| `0x504f06` | __fcloseall | `0x54d3e0` | 1 | F=0 / H=offset loc_504F92 |
| `0x505004` | _raise | `0x54d400` | 1 | F=0 / H=offset loc_50515E |
| `0x505d3f` | ___set_fpsr_sse2 | `0x54d440` | 1 | F=offset loc_505D65 / H=offset loc_505D81 |
| `0x505e4d` | __close | `0x54d460` | 1 | F=0 / H=offset loc_505EFF |
| `0x507152` | __lseeki64 | `0x54d480` | 1 | F=0 / H=offset loc_50722B |
| `0x50b572` | Concurrency::details::WorkQueue::TryToSteal(bool &) | `0x54d738` | 1 | F=0 / H=offset loc_50B5AE |
| `0x51027d` | ___lock_fhandle | `0x54dcf8` | 1 | F=0 / H=offset loc_510307 |
| `0x505240`（inline，无 prolog call） | `__IsNonwritableInCurrentImage` | `0x54d420` | 1 | F=`loc_5052CB` / H=`loc_5052DE` |

**汇总**：39 个帧中，**14 个帧含非零 filter**（13 个 prolog 帧 + inline 帧），对应 `__except(filter)` 形状；**33 条 record 的 `FilterFunc=0`**，对应 `__finally`/cleanup 形状（handler 在 unwind 相位由 `_EH4_LocalUnwind` 调用，非搜索 filter）；其中 12 个帧只有 filter 型 record，25 个帧只有 filter=0 record，2 个帧（`___FrameUnwindToState`、`CallCatchBlock`）同时含 1 条 filter=0 + 1 条 filter 型 record。`FilterFunc=0` 记录是否在 C 源码层就是 `__finally` 是 [推断]（handler 语义与 scope table 形状支持）；非零 filter 记录是 `__except` 形状为 [已核]（handler 调用 `_EH4_CallFilterFunc`）。

#### 1.9.4 filter 行为（14 个）

| 帧 | FilterFunc | 行为/检查的异常码 | HandlerFunc |
|---|---|---|---|
| `__ArrayUnwind` | `0x4E7834` | code == `0xE06D7363` → `terminate`；否则返回 0（继续搜索） | `0x4E785D` |
| `__callthreadstartex` | `0x4EA33D` | 调 `__XcptFilter`（`0x4FA18A`）；其识别 FP 异常码 `0xC000008D/8E/8F/90/91/92/93/0xC00002B4/0xC00002B5`（转 CRT signal/FP 处理） | `0x4EA351` |
| `___tmainCRTStartup` | `0x4EDBA0` | 调 `__XcptFilter`（同上） | `0x4EDBB4` |
| `___RTtypeid` | `0x4EE4EF` | code == `0xC0000005`（AV）→ 1 | `0x4EE503` |
| `___RTDynamicCast` | `0x4EE8B6` | code == `0xC0000005`（AV）→ 1 | `0x4EE8CA` |
| `___FrameUnwindToState` | `0x4EFDB6` | 调 `0x4EFCE9`：`0xE0434352`/`0xE0434F4D`（CLR）调整 PTD+0x90；`0xE06D7363` 清 PTD+0x90 并 `terminate`；其它返回 0 | `0x4EFDC0` |
| `___DestructExceptionObject` | `0x4EFE9C` | `byte [ebp+0xc] != 0` → 1（其第二参数；handler 在 C++ 码路径传 1） | `0x4EFEA5` |
| `CallCatchBlock` | `0x4F0037` | 调 `0x4EFE14`：code `0xE06D7363`、nargs==3、info[0]∈{0x19930520,21,22}、`[eax+0x1c]==0` → 置 PTD+0x20C=1 并返回 1；否则 0 | `0x4F0040` |
| `___BuildCatchObjectHelper` | `0x4F02AE` | 恒返回 1 | `0x4F02B2` |
| `___BuildCatchObject` | `0x4F0347` | 恒返回 1 | `0x4F034B` |
| `terminate` | `0x4F0E80` | 恒返回 1 | `0x4F0E84` |
| `_inconsistency` | `0x4F0ED0` | 恒返回 1 | `0x4F0ED4` |
| `___set_fpsr_sse2` | `0x505D65` | code == `0xC0000005` 或 `0xC000001D` → 1；否则 0 | `0x505D81` |
| `__IsNonwritableInCurrentImage`（inline） | `0x5052CB` | code == `0xC0000005` → 1；否则 0 | `0x5052DE` |

- `__XcptFilter`（`0x4FA18A`）的 FP 码到 signal 映射在 `0x4FA221..0x4FA2B4`；它属于 CRT 信号/FP 过滤，不是 translator。`0x4EDBA0`/`0x4EA33D` 作为 `__SEH_prolog4` frame 的 filter，说明顶层 CRT startup 与线程启动函数对 FP（及可能的 signal）异常有 SEH4 过滤。
- `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 的 filter **直接检查 AV（`0xC0000005`）**：硬件 AV 落在这些函数里时，会由 SEH4 filter 先接（转到 handler），而不是 C++ frame handler 的 translator 路径；这是 SEH4 与 translator 的交点之一（见 §1.9.6）。
- `___BuildCatchObject*`/`terminate`/`_inconsistency` 的 filter 恒返回 1，即 catch-all 形状，handler 一般是 abort/terminate/清理。`__ArrayUnwind`/`___FrameUnwindToState` 在 C++ 异常码上调用 `terminate`，其它码继续搜索，属防御性 guard。

#### 1.9.5 `__except1` / `__except2` 不是 SEH4 scope filter

- 5 个 `__except1` 调用点：`0x4EEE2F`（`_frexp`）、`0x4F171B`（`__modf_default`）、`0x4FA17E`（`__ceil_default`）、`0x502E2C`（`__floor_default`）、`0x51117B`（`_fabs`）；1 个 `__except2` 调用点：`0x4EEBE5`（`_ldexp`）。这些调用点都在 collapsed 区间，函数本身（`_frexp` 等）不在 38 个 `__SEH_prolog4` 调用函数表里。
- `__except1`（`0x505AF0`）/`__except2`（`0x505BBA`）是 CRT **浮点数学错误 helper**：调用 `__handle_exc`（`0x505755`）计算/处理 FP 异常，再以 `__raise_exc_ex`（`0x505456`）的 flags 路径（`0xC000008E/8F/90/91/93` 等，见 §1.4.1）或 `__raise_exc` 抛出 FP 异常；它们没有 scope table/filter，也没有 `__SEH_prolog4`。所以 `eh-patterns` 的计数 5/1 是“对 `__except1/2` 的 call 数”，**不是**“5/1 个 SEH4 filter”；不可把这 5/1 算进 SEH4 scope record/帧。
- 这些函数是 FP 错误路径（见 §1.4.1 的 `__raise_exc_ex`）；正常 FP 控制字下是否触发 `[待核]`。

#### 1.9.6 正常路径/静态可达性（CRT 内部 vs 业务；触发条件）

- **确定在每次启动执行**：PE entry `start`（`0x4EDBDE`: `call 0x5044C4; jmp 0x4EDA71`）→ `___tmainCRTStartup`（SEH4 prolog `0x4EDA78`）→ `_WinMain`（`0x4EDB86`）。`___tmainCRTStartup` 的 SEH4 frame 在启动到游戏退出期间一直在 `fs:[0]` 链上；其 filter `0x4EDBA0` 调 `__XcptFilter`。
- **由 business `sub_*` 进入的 CRT 函数（静态 call 证据）**：`_setlocale` 被 `sub_430940 @0x430962`、`sub_434260 @0x4342CC` 调用；`_printf` 被 `sub_4C11C0 @0x4C1225`、`sub_4CAD50 @0x4CAD77` 调用；`_fflush` 被 `sub_4BCDC0 @0x4BCE2C` 调用；`___RTtypeid`/`___RTDynamicCast` 被 `sub_4C87B0 @0x4C87EF/0x4C8815` 调用；`_ldexp` 被 `sub_4D9230 @0x4D925F` 调用。⇒ 这些 SEH4 帧不是“只在 CRT 启动/退出才可能执行”，正常/错误路径经业务调用可进入；具体是否在正常游玩触发 `[待核]`。
- **线程路径**：`__callthreadstartex`（SEH4 prolog `0x4EA323`）被 `_threadstartex` 调用（`0x4EA3BC`）；目标 MF session 在 `0x47B407` 用 `__beginthreadex`，若该线程真实运行，则该 SEH4 帧在线程启动执行；线程可达性见 §2/线程清单 `[待核]`。
- **异常/错误路径（CRT C++ EH/RTTI/stdio/FP）**：`__ArrayUnwind`（被 `eh vector destructor/constructor iterator` 调用）、`CallCatchBlock`（被 `FindHandler` `0x4F03AD` 调用）、`___FrameUnwindToState`、`___DestructExceptionObject`、`___BuildCatchObjectHelper`、`___BuildCatchObject`、`___RTtypeid`、`___RTDynamicCast`、`terminate`、`_inconsistency`、`__IsNonwritableInCurrentImage`、`__XcptFilter` 均在 C++ EH/RTTI/异常/错误路径；`__ArrayUnwind`/`CallCatchBlock` 等是 C++ 异常处理运行时的一部分，不是“硬件异常才跑”。`_printf`/`_fflush`/`_fclose`/`__write`/`__commit`/`__close`/`__lseeki64`/`__fcloseall`/`_raise` 在 stdio/文件/信号路径；`ContextBase::DetachStealers`/`WorkQueue::TryToSteal` 在 ConcRT 线程池路径；`___set_fpsr_sse2` 在 SSE/FP 状态设置路径（调用方 `0x510FB3`）。
- **frame 的 prolog/epilog 在每次调用执行**：SEH4 的 prolog/epilog 本身不是“只在异常时”；每次进入/离开这些 CRT 函数都会执行。filter/handler 才在异常时执行；`__finally` 记录在正常返回时走 epilog 清理，不调用 handler。新方案若翻译这些 CRT 函数，必须处理 prolog/epilog 的 `fs:[0]` 结构；若替换这些 CRT 函数，需由 host runtime 提供等价行为（见 §1.9.7）。
- **业务 `sub_*` 自身**：本次 39 个帧的所属函数全部是 CRT/STL/ConcRT；没有业务 `sub_*` 使用 `__SEH_prolog4`/`0x4F1290`（按本切片的枚举）。业务代码调用到这些 CRT 函数时会进入它们的 SEH4 帧。

#### 1.9.7 对审计口径、translator、Quit、方案的影响

- **审计口径被推翻**（`[已核]`）：
  - `_except_handler3/4` 名称计数 0 仍是事实；但实际 SEH4 handler `0x4F1290` + `__SEH_prolog4` 38 / `__SEH_epilog4` 36 + 1 inline `0x505240` 证明 AGE **有** C 风格 SEH frame。审计 §2.1/§2.2/§2.3 的「AGE 没有 `__try/__except`/无 `__finally`」不能从名称 0 推出，应改为「`_except_handler3/4` 名称 0；CRT/STL/ConcRT 有 39 个 SEH4 帧（14 条 filtered `__except` 形状 + 33 条 filter=0 `__finally`/cleanup 形状）；未发现业务 `sub_*` 自有 SEH4 帧」。
  - `_EH4_*` 不是死静态代码；它们是 `0x4F1290` 的组成部分。
  - `eh-patterns` 的 38/36/5/1 与本切片一致；额外发现 1 个 inline 帧（39 帧）；`__except1/2` 的 5/1 不是 SEH4 filter（见 §1.9.5）。
- **与 translator 的交点**（`[已核]` + `[推断]`）：
  - `_set_se_translator` 的 translator 由 `__CxxFrameHandler3`/`FindHandlerForForeignException` 调用；**不是**由 SEH4 handler `0x4F1290` 调用。所以 SEH4 frame 本身不会调用 translator。
  - 但 SEH4 frame 是 `fs:[0]` 链上的 frame：硬件 AV 若落在 `___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 等函数内，其 filter 直接检查 `0xC0000005` 并接走，不会到达 C++ frame handler 的 translator；`__XcptFilter` filter 处理 FP/signal 码；`__ArrayUnwind`/`___FrameUnwindToState` 对 C++ 码 terminate。这些路径与 translator 的“foreign exception → SE_Exception”是并行的 handler 路径，可能先于 translator 消费异常。
  - 反过来，translator 抛出的 `SE_Exception` 是 `0xE06D7363`（C++ 异常码）；它回退/展开时经过 SEH4 frame，`0x4F1290` 的 C++ 码分支会调 `___DestructExceptionObject`（经 `__IsNonwritableInCurrentImage` 检查）并可能执行 `__finally`。所以有 `0xE06D7363` 的 C++ 异常传播交点；这不是 `_set_se_translator` 调用点本身。
  - 结论：保留 translator 不能替代 SEH4 filter/`__finally`；去掉 translator 也不能忽略 SEH4（反之亦然）。新方案必须分别决定 SEH4 frames 的去留/替换。
- **对 abort 边界/正常路径的影响**：
  - 若新方案把「非 C++ SEH/硬件异常」简单写成 abort，则这些 SEH4 frame 中：
    * 33 条 `__finally`/cleanup 是 C++/C 异常展开时的清理；新方案若替换相关 CRT 函数需 host 运行时重实现，否则可能丢清理；
    * 14 条 filter 中，`___RTtypeid`/`___RTDynamicCast`/`___set_fpsr_sse2`/`__IsNonwritableInCurrentImage` 直接捕 AV/非法指令，且 `__XcptFilter` 捕 FP；如果这些 CRT 函数仍被翻译/执行，按 abort 处理会与目标行为不同；如果这些 CRT 函数被 host 等价实现替换，需在等价实现中保留/显式登记这些 filter 语义；
    * `CallCatchBlock`/`___FrameUnwindToState`/`___DestructExceptionObject`/`___BuildCatchObject*`/`__ArrayUnwind` 是 C++ EH 运行时自身的一部分；如果方案 §1.6 用 host EH 运行时替代 guest EH 运行时，这些函数及其 SEH4 frame 可能一起不再运行，但必须保证 host 运行时覆盖它们的可观察行为（catch 对象构造/析构、unwind、异常对象生命周期）；如果它们仍被翻译，则必须翻译其 SEH4 帧。
    * `___tmainCRTStartup` 的帧在每次启动都执行；它的 filter 通过 `__XcptFilter` 处理 FP/signal；新方案若完全丢弃 SEH4，需要确认启动/异常路径的等价性，不能只把“无 `_except_handler4` 名称”当作没有帧。
  - **Quit 结论不变**：`PostQuitMessage`/WndProc 无 EH；`_WinMain` C++ catch 清理仍是 C++ EH（不是 SEH）；`___tmainCRTStartup` 的 SEH4 frame 包住 `_WinMain` 调用，但 Quit 正常退出不经过 filter；Quit 不是 SEH。
- **平台口径**（沿用 2026-12-17 更正）：SEH4 scope table、prolog/epilog、handler `0x4F1290`、filter 都是 **guest x86 形态**；win64 和 macOS arm64 两端都需要承载（翻译成 host EH/landing pad 或由 host 运行时替换 CRT 函数）。**不能用 Windows 系统 SEH/TEB/`_except_handler4` 直接当 guest 语义来源**：guest 的 `fs:[0]`/scope table/`_EXCEPTION_POINTERS` 是 guest 内存/ABI，host x64 的 SEH 是另一套。macOS arm64 没有 SEH，更必须自行实现或替换。

---

## 2. 仍未核 / 需要 Windows 上真实硬件异常实验确认的

### 2.1 必须在 Windows x86/WOW64 真实运行确认

1. **正常游玩是否触发 SE_Exception**：目标只在错误时 `catch(SE_Exception)`；需要制造/观察 BMP/AGF/压缩错误（坏数据、缺文件、越界、无效指针）或调试器注入，确认 3 个函数（`sub_412290`/`sub_429460`/`sub_43E9F0`）在真实流程中的触发频率与用户可见效果。
2. **translator 的真实调用**：在 `0x4539B0` / `_CallSETranslator`（`0x4E70FD`）下断点，确认硬件 AV 进入 translator 时：
   - 传入的 `code`、`_EXCEPTION_POINTERS` 指针、ER/CONTEXT 内容（ExceptionAddress、NumberParameters、ExceptionInformation[0/1]、各 GPR/段/EFLAGS/ESP/EBP）；
   - 实际 `CONTEXT.ContextFlags`、EIP/ESP/EBP 取值；
   - 哪些 frame 调用了 translator（只调一次还是多次；`EHFlags` 0/1 的实际帧）；
   - `SE_Exception` 0x33C 对象里的 desc 字符串与目标错误文本。
3. **`/EHa` 证据**：从真实编译/PEFlags 或运行行为确认业务函数确按 `/EHa`（本次 FuncInfo `EHFlags=0` + 代码路径只作推断；`EHFlags` 位语义为公开资料）。
4. **worker 线程**：在 DShow/DirectSound/MF/winmm/CRT 线程 attach 调试器，读 PTD `+0x80`，确认 Translator 为 NULL；在 worker 制造 AV，确认不会由主线程 `catch(SE_Exception)` 接住、目标实际是 catch(...) 还是 UEF/进程终止。
5. **`0x47F8A5` null 分支**：静态死代码结论需要运行时验证（例如通过调试器改写/内存破坏测试）；在此之前不要把它当可达错误路径。
6. **`__raise_exc_ex` FP 路径**：确认目标是否可能因 FP 异常/数学错误到达 `__raise_exc_ex`，以及 args 的指针内容；默认 FP 控制字是否屏蔽了这些异常。
7. **`___report_gsfailure`/`__call_reportfault`/`_abort`/`__invalid_parameter`**：确认正常游戏是否从不触发；若触发，确认 `UnhandledExceptionFilter`/UEF 的实际路径和 translater 是否介入（静态推断为不介入）。
8. **`SetUnhandledExceptionFilter` 第 4 处**：用审计原脚本/调试器确认计数口径。
9. **栈溢出**：大帧/递归/`__alloca_probe` 命中 guard page 的 `EXCEPTION_STACK_OVERFLOW`（0xC00000FD）是否发生；Windows 上 translator/SEH 的实际情况。
10. **SEH4 帧的真实执行（`eh-patterns` 的后续）**：在 `__SEH_prolog4`（`0x4F1230`）、共享 handler `0x4F1290`、顶层 filter `0x4EDBA0` 下断点，确认 `___tmainCRTStartup` 帧在启动/`_WinMain` 期间的实际状态；逐项确认 `_setlocale`（业务调用 `sub_430940`/`sub_434260`）、`_printf`/`_fflush`/`_ldexp`/`___RTtypeid`/`___RTDynamicCast`（业务调用 `sub_4C11C0`/`sub_4CAD50`/`sub_4BCDC0`/`sub_4D9230`/`sub_4C87B0`）在正常游玩是否真的执行；`__callthreadstartex` 在真实 `__beginthreadex` 线程启动时是否执行。
11. **SEH4 filter 与 translator 的交点**：在 `___RTtypeid`（filter `0x4EE4EF`）、`___RTDynamicCast`（`0x4EE8B6`）、`___set_fpsr_sse2`（`0x505D65`）、`__IsNonwritableInCurrentImage`（`0x5052CB`）制造 AV/非法指令，观察 SEH4 filter 是否先接走、translator 是否被调用；在 C++ 异常（0xE06D7363）传播穿过 SEH4 frame 时观察 `0x4F1290` 的 `___DestructExceptionObject`/`__finally` 路径；验证 `0x4F1290` 本身不调用 translator。
12. **`__except1/2` FP 路径**：确认 5/1 个调用点（`_frexp`/`__modf_default`/`__ceil_default`/`__floor_default`/`_fabs`/`_ldexp`）在正常 FP 控制字下是否触发；确认它们不是 SEH4 filter。
13. **`eh-patterns` 的 `___CxxFrameHandler3` 78 个 chunk-only handler stub**（与本切片无关但未独立复核）：需要时用 `eh-patterns` 原口径复核 78+466=544。本轮已独立核 SEH4：38/36/5/1 与 39 帧（含 inline）。


### 2.2 macOS arm64 / 新运行时的实验（Windows 无法验证）

1. **故障捕获方案**：signal（SIGSEGV/SIGBUS/SIGFPE/SIGILL）与 Mach exception port 哪个能安全捕获并转出；`sigaltstack`、ucontext 读取、从 handler 到安全点的转移（不能直接 throw C++）需要实测。
2. **访存 helper 显式检查**：覆盖率/性能；是否能覆盖所有 guest 访存（含 `rep`、x87/SSE、字符串操作等）；与 `§1.1` UB 口径的冲突需要用户裁决。
3. **guest x86 CONTEXT 合成**：在新方案的 SSA/host 栈下，目标 handler 读的 15 个字段能否在故障点取得（需要 shadow/元数据/降级）；translator 整块 0x2CC 拷贝的源数据如何构造。
4. **host C++ 异常跨翻译后的 guest 帧**：macOS arm64 与 win64 上，translator 的 host throw → translated guest catch 的展开、SE_Exception 类型匹配、object layout 与 arena 生命周期；`catch(...)`/typed catch 的映射。
5. **per-thread/TLS/FLS**：`_set_se_translator` 若按 guest CRT 翻译，`__getptd` 的 FLS/TLS 在 macOS 上的实现；若 shim，返回旧 translator 的语义；新线程初始化/不继承。
6. **多线程 fault**：signal handler 的每线程上下文、thread_local、guest TEB 的同步；worker fault 不跨线程。
7. **性能**：helper 检查 vs trap 的开销；win64 与 macOS 分别测；不能把一端结果当另一端结论。
8. **SEH4 在 macOS 的承载**：`__SEH_prolog4`/`__SEH_epilog4` 的 `fs:[0]`、scope table、handler `0x4F1290`、filter（含 AV/FP）在 macOS 无宿主体 SEH 的情况下如何翻译/替换；不能用 Windows host SEH 代替 guest 语义。
9. **host EH 替换 CRT 时的 SEH4 等价性**：若 `__ArrayUnwind`/`CallCatchBlock`/`___BuildCatchObject*`/`___FrameUnwindToState`/`___DestructExceptionObject`/`_setlocale` 等 CRT 函数被 host 等价实现替换，需验证 catch 对象构造/析构、`__finally` 清理、`__XcptFilter` FP/signal、AV guard 的可观察行为。
10. **`__XcptFilter` 的逐码返回值**：`0xC000008D/8E/8F/90/91/92/93/0xC00002B4/0xC00002B5` 在 filter 中各自返回 EXECUTE_HANDLER / CONTINUE_EXECUTION / CONTINUE_SEARCH 的实测行为；本切片只确认映射存在。


---

## 3. 复跑命令与读数清单

> 全部在 2026-12-17（Asia/Shanghai）、工作树 `/Users/nekosu/Documents/Projects/amayui-re` 执行；`AGE...lst` = `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`，二进制 sha 见文件头。

| 读数 | 命令 | 结果/要点 |
|---|---|---|
| 环境/身份 | `date '+%F %T %Z'; git branch --show-current; shasum -a 256 corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` | 2026-12-17, main, sha 1937F086…3B134 |
| `_set_se_translator` 安装/复位 | `node tools/disasm.mjs --search --match "_set_se_translator" --limit 30`；`--at --ea 0x4122C0 --lines 14`；`--at --ea 0x413890 --lines 14` | 仅 `0x4122CE`、`0x41389C` 两个调用；参数 `sub_4539B0` / 0 |
| `_set_se_translator` 实现 | `node tools/disasm.mjs --at --ea 0x4E8C80 --bytes 36`；`python3 .tmp/redesign-verify/seh-bridge/pedec.py 0x4E8C80 36` | 两次 `call 0x4f0b2e`（`__getptd`），读写 `[eax+0x80]`，返回旧值 |
| translator | `node tools/disasm.mjs --at --ea 0x4539B0 --lines 35`；`--at --ea 0x453830 --lines 40`；`--at --ea 0x4539A0 --lines 12`；`--at --ea 0x453900 --lines 80`；`--at --ea 0x4538B0` 附近 | 忽略 code 参数；复制 ER 0x50 + CONTEXT 0x2CC；`__TI1?AVSE_Exception@@`；`SE_Exception` 828 字节 |
| SE_Exception catch handlers | `node tools/disasm.mjs --search --match "SE_Exception" --limit 100`；`python3 .tmp/.../catchsum.py`；`python3 .tmp/.../ctxoffsets.py` | 14 handler、20 catch 子句；`0x42966A`→`Command_ShowMessage_Exception`；其余 12→`Draw_ReadBMP_Exception`；`0x413628` 无重抛；15 个 CONTEXT 偏移 |
| `0x43EB7A` 细节 | `node tools/disasm.mjs --at --ea 0x43EB7A --lines 90`；`--at --ea 0x43EC3A --lines 8`；`--at --ea 0x524FB0 --lines 20` | 读 CONTEXT 15 字段；格式化 `BMPファイル…`；抛 `Draw_ReadBMP_Exception` |
| translator 调用链 | `python3 .tmp/.../pedec.py 0x4E70FD 215`；`... 0x4F03C2 263`；`... 0x4F085B 230`；`... 0x4E7094 36`；`python3 .tmp/.../xref.py` | `_CallSETranslator` 从 PTD+0x80 读；`FindHandlerForForeignException` 0x4F0420 调用；排除 CLR 码；EHFlags 位门 |
| 线程/PTD | `python3 .tmp/.../xref.py`（`_set_se_translator`）；`python3 .tmp/.../pedec.py 0x4EA31C 100`；`... 0x4EA35D 100`；`node tools/disasm.mjs --at --ea 0x402380/0x4B5AA0/0x47B200/0x4D5E40` | 仅 2 个 set 调用；`_threadstartex` 复制 +0x54/+0x58/+0x4，不复制 +0x80 |
| `RaiseException` IAT | `python3 .tmp/.../sehsources.py`；`node tools/disasm.mjs --at --ea 0x47F890 --lines 60`；`python3 .tmp/.../pedec.py 0x4E8A6E 76`；`... 0x505456 732`；`... 0x50C4D0 250` | 4 个调用点；`_CxxThrowException` 0xE06D7363/1/3；FP helper；exception_ptr |
| `sub_47F890` 可达性 | `node tools/disasm-fn.mjs callers sub_47F890`；`grep -n '47F890' AGE...lst`；`node tools/disasm.mjs --at --ea 0x480CF0/0x4819D0/0x482350/0x51C3A0` | 4 个 call；均在非空检查后；无取址；`CDummyModule` 析构/静态 teardown |
| SEH4 帧枚举 | `python3 .tmp/redesign-verify/seh-bridge/seh4scan.py`；`.../seh4map.py`；`.../seh4tables.py`；`.../seh4callers.py` | `__SEH_prolog4` 38 / `__SEH_epilog4` 36 / `__except1` 5 / `__except2` 1；38 个函数（全 CRT/STL/ConcRT）；39 个 SEH4 帧（+inline 0x505240）；39 scope table、47 record；14 filtered / 33 filter0；2 个 prolog 无 epilog |
| SEH4 handler/prolog/PE entry | `python3 .tmp/.../pedec.py 0x4F1230 69`、`0x4F1275 20`、`0x4F1290 399`、`0x505240 188`；`python3` 读 PE entry / `pedec.py 0x4EDBDE 10`；`node tools/disasm.mjs --at --ea 0x4EDA71` | handler 硬编码 `0x4F1290`；scope table/record 解析；PE entry `0x4EDBDE`→`___tmainCRTStartup`→`_WinMain 0x4EDB86` |
| SEH4 filter/业务调用 | `python3 .tmp/.../pedec.py <filter EA> 48`；`node tools/disasm-fn.mjs show <call EA>`（对 0x430962/0x4342CC/0x4C1225/0x4CAD77/0x4BCE2C/0x4C87EF/0x4C8815/0x4D925F） | 14 个 filter 行为；`_setlocale`/`_printf`/`_fflush`/`_ldexp`/`___RTtypeid`/`___RTDynamicCast` 有业务调用方；`__except1/2` 调用点在 FP math 函数 |
| GS / reportfault / int3 / probes | `python3 .tmp/.../pedec.py 0x4F0F4F 262`；`... 0x4F142E 297`；`node tools/disasm.mjs --at --ea 0x4EF312 --lines 5`；`grep -c` 计数 | GS 0xC0000409 via UEF；reportfault；1 个 int3；39 alloca_probe；1,144 cookie call sites（宽松 `call.*`=1,145，多 1 行函数定义注释） |
| EH 清点 | `grep -c '_except_handler[34]'` / `'__try'` / `'__finally'` / `';   try {'` | 0 / 0 / 0 / 1773 |
| FuncInfo | `python3 .tmp/.../funcinfo.py` | 544 FuncInfo；EHFlags {0:362, 1:182}；3 个关键 FuncInfo 为 0 |
| Quit/WndProc | `node tools/disasm.mjs --search --match "PostQuitMessage" --limit 20`；`--at --ea 0x4B92F0 --lines 25`；`--at --ea 0x4B9680 --lines 20`；`--at --ea 0x4BA890 --lines 70`；`--at --ea 0x4BB4F0 --lines 120` | WndProc 无 EH；PostQuitMessage 0x4B9691；`_WinMain` 标准 EH；try 0x4BB51C 在 call 0x4BB517 之后；catch 0x4BB564 |
| 当前 AOT | 读 `apps/emulator-lift/src/core/memory.cpp`、`memory.h`、`fault_state.cpp`、`seh.h/.cpp`、`win32-shim/kernel32_bootstrap.cpp`；`docs/03-emulator/guest-fault-report.md` | VEH/信号仅诊断 `_Exit(3/4)`；guest SEH 状态机只接 guest RaiseException/RtlUnwind；不做 host fault→guest SEH；拒绝嵌套 |
| 文档 | `<https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/set-se-translator?view=msvc-170>`（2026-12-17 读取）；`/EHa` 文档 `https://learn.microsoft.com/en-us/cpp/build/reference/eh-exception-handling-model?view=msvc-170` | per-thread、每线程需自行安装、必须 `/EHa`、每个有 try 的栈帧调用一次 |

一次性脚本（不入库）：`.tmp/redesign-verify/seh-bridge/{pedec.py,xref.py,funcinfo.py,catchsum.py,ctxoffsets.py,sehsources.py,seh4scan.py,seh4map.py,seh4tables.py,seh4callers.py}`。`pedec.py` 用 `/opt/homebrew/lib/libcapstone.dylib`（capstone 5.0.9）按 PE 原始字节重解码折叠函数；`xref.py`/`sehsources.py` 扫 `E8`/`FF 15` 字节找直接调用/IAT 调用；`funcinfo.py` 扫 `.data` FuncInfo；`catchsum.py`/`ctxoffsets.py` 读 `.lst` 的 handler 块。

---

## 4. 边界与未做

- **没有修改任何 tracked 文件**：未改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`；本报告与脚本只写在 `.tmp/redesign-verify/`。
- **没有构建产品、没有跑全量测试、没有 commit、没有起子代理**。
- 只读了：`.tmp/redesign-verify/context.md`；`docs/05-redesign/2026-12-17-lift-technical-plan.md`（§1.6、§1.4、§3.2）；`docs/05-redesign/2026-12-17-lift-plan-audit.md`（§2.2/§2.3/§5.2）；`review-r2-eh-threads.md`（相关段）；`prototype/eh-seh/REPORT.md`（相关段）；`docs/03-emulator/guest-fault-report.md`；`apps/emulator-lift/src/core/{memory,seh,fault_state}.{h,cpp}`、`src/gen/lift_gen_emit.cpp`（相关注释）、`src/win32-shim/kernel32_bootstrap.cpp`、`aot/closure.txt`；以及二进制/反汇编语料。
- 没有核：AGERC 的 SEH（按 context 延后独立研究）；`nIPMapEntries=0` 的完整清点（不属于本 slice）；`PTD+0x20C` 字段含义；`0x47F8A5` 是否有未被静态发现的间接入口的运行时确认；`RaiseException`/`SEH` 的真实 Windows 运行实验（§2）；`eh-patterns` 的 `___CxxFrameHandler3` 78 chunk-only handler stub 与 466 个可见合计 544 未独立复核；`__XcptFilter` 各 FP 码的返回 disposition 未逐项运行验证。
- 12:05 曾观察到工作树根目录存在未跟踪文件 `refs.err`、`refs.txt`、`vcall4.err`、`vcall4.txt`（11:57/12:05 创建），不是本 slice 写入的（本 slice 只写 `.tmp/redesign-verify/`）；按只读约束未删除、未修改。12:09 收尾时 `git status --porcelain` 已为空（这些文件已不在，亦非本 slice 删除）。
- 证据限制：`.lst` 对 `collapsed` 函数不可读；本报告用 `pedec.py` 按 PE 字节重解码补足。间接调用/取址/collapsed 未覆盖的调用图仍为下界；静态可达不等于运行期可达，反之亦然。
