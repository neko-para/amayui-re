# review-r2-eh-threads —— 异常（C++ EH / SEH）、线程/TLS、运行时/CRT、内存分配/对齐 形态核实

> 注：报告中的一次性分析脚本、工作上下文与生成物是 2026-12-17 的临时验证资料，未入库；相关路径仅记录当时使用位置。

- 日期：2026-12-17（Asia/Shanghai）
- 工作树：`E:\Projects\amayui-re`（win32，只读取证）
- 目标：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F086…B134`，1,746,944 B）与 `corpus/assets/agerc/AGERC.DLL`（sha256 `6241DE66…977A`，848,896 B）
- 版本语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（530,297 行）与 `AGERC.DLL.lst`
- 工具：`tools/disasm.mjs`、`tools/disasm-fn.mjs`、本报告的一次性只读脚本 `docs/05-redesign/2026-12-17-lift-plan-audit/tools/*.py`
- 一句话结论：**目标确实是 MSVC x86-32 / VS2010 时代编译、静态 CRT 的 C++ 程序，没有打包壳迹象；但方案 §1.6 的两个前提（"C++ 异常只在标准库"、"非 C++ SEH 除 Quit 外可不支持"）与 §1.4/§1.10 的"唯一一个简单线程"在目标代码里都不成立**。EH 元数据可机械清点（817 个注册函数 / 544 个 FuncInfo），但其中 75 个有 try/catch（含 9 个业务函数、7 个业务异常类型、40 个业务 typed catch、173/246 个业务 typed throw 点、42 个 rethrow），且 `_set_se_translator` 把 OS SEH 转成 C++ `SE_Exception` 由业务 `catch` 接住；目标在 `_WinMain` 启动路径就创建 DirectSound 工作线程，另有 DirectShow/MF/winmm 定时器线程路径。方案需要改策略的部分见"硬反证候选"。

---

## 0. 方法（命令与脚本，全部只读）

```bash
# PE 头 / 段 / 导入 / Rich header
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/peinfo.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE --rich --imports
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/peinfo.py corpus/assets/agerc/AGERC.DLL --rich --exports --imports

# FuncInfo 结构扫描（.data 里的 0x19930522 魔数，校验 unwind/try 指针）
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/ehscan.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/ehscan.py corpus/assets/agerc/AGERC.DLL

# catch TypeDescriptor 名单（读 HandlerType.pType -> RTTI Type Descriptor.name）
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/ehdetail.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/ehdetail.py corpus/assets/agerc/AGERC.DLL

# throw 点按 ThrowInfo 类型分类（向前 12 行找 push offset __TI...）
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/throwscan.py corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst

# 全量函数级清点：707 个标准 fs:0 序言 + 110 个 __EH_prolog3* 辅助序言 + 每个函数 -> FuncInfo
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/census.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/census.py corpus/assets/agerc/AGERC.DLL
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/classes.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  "corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst"

# 核对单点（示例）
node tools/disasm.mjs --at --ea 0x401100 --lines 40
node tools/disasm.mjs --at --ea 0x4bb55b --lines 20
node tools/disasm.mjs --at --ea 0x4b9691 --lines 12
node tools/disasm-fn.mjs show 0x4025f0
node tools/disasm-fn.mjs show 0x4b5cf0
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/cap.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x4E7D0D 130
```

说明：`.lst` 里 AGE 有 **1,683 个 `COLLAPSED FUNCTION`**（IDA 折叠了函数体，只留一行注释），所以任何"按 `.lst` 数的 API 调用点数"都是**下界**；`census.py` / `raw` 字节扫描能覆盖折叠函数里的某些模式的，另行注明。

---

## A. 编译器 / 运行时身份

### A.1 PE 头与 Rich header

`peinfo.py`（AGE）读数：

```text
machine 0x14c nsec 8 timestamp 0x58d91fe8 (2017-03-27T14:21:28) optsz 224 characteristics 0x103
optional magic 0x10b
linker 10.0 entry 0xedbde imagebase 0x400000 salign 0x1000 falign 0x200
os 5.1 image 0.0 subsystem 5.1 dllchar 0x8100 sizeimage 0x1c4000 stackres 0x100000 heapres 0x100000
SECTIONS:
  .text    va 0x001000 vs 0x11c000 raw 0x000400..0x11ba00 ch 0xe0000060
  .data    va 0x11d000 vs 0x033000 raw 0x11ba00..0x14e600 ch 0xc0000040
           va 0x150000 vs 0x011000 raw 0x14e600..0x15a600 ch 0xc0000040
  .rsrc    va 0x161000 vs 0x04e000 raw 0x15a600..0x1a8600 ch 0xc0000040
           va 0x1af000 vs 0x011000 raw 0x1a8600..0x1a8600 ch 0xc0000040
  .edata   va 0x1c0000 vs 0x001000 raw 0x1a8600..0x1a8800 ch 0xc0000040
  .idata   va 0x1c1000 vs 0x002000 raw 0x1a8800..0x1aa000 ch 0xc0000040
  poly     va 0x1c3000 vs 0x001000 raw 0x1aa000..0x1aa800 ch 0xe0000060
dirs: [(0,'0x1c0000','0x4c'), (1,'0x1c1000','0x17c'), (2,'0x161000','0x4de48'), (12,'0x11d080','0x520')]
```

- `[已核]` **x86-32 PE32**（machine 0x14c），Linker **10.0**，子系统 5.1。
- `[已核]` 时间戳 2017-03-27；AGERC 为 2016-11-28（`linker 10.0`，base 0x10000000，Debug 构建，见下）。
- `[已核]` Rich header 存在且可解码（`Rich` 在文件 0x100；key `0xF7F4AA32`）：AGE 有 product id 0x009e/0x00aa/0x00ab/0x009b–0x009d 等、**build 40219**（VS2010 SP1）与 0x00ab 的 build 30319（VS2010 RTM）；另有 0x0093 build 30729、0x0084 build 21022（VS2008）、0x007b build 50727（VS2005 SP1）等旧对象。AGERC 同样是 VS2010 40219/30319 为主的混合构建。
- `[已核]` `.text` 段是 **RWX**（0xe0000060），还有两个无名字段、缺 `.reloc` 目录；`poly` 段是全 `FF 25 <IAT>` 的 import thunk 区（0x5c3000 起，IDA 里全是 `j_*` 折叠函数）。这符合"**内存 dump + sectfix**"的产物形态，**不是运行时打包壳**（Rich/CRT/符号都在，字符串里没有 UPX/ASPack/Themida/VMProtect/Enigma 等；`poly` 只是 import 跳转表，不是代码逻辑）。
- `[已核]` 导入里**没有 `MSVCR*.DLL` / `MSVCP*.DLL` / `ucrtbase` / `vcruntime`**（只有 KERNEL32/USER32/GDI32/ole32/… 与 d3dx9_43、d3d9、MF、MFPlat、EVR、dxva2、WINMM 等）。CRT 字符串/函数在 `.text` 里（见下）。⇒ **静态 CRT**。

### A.2 静态 CRT / C++ 标准库 / 第三方库

`[已核]` 通过 `.lst` 符号与调用点：

- `operator new`（`??2@YAPAXI@Z`）目标 `0x4E7D0D`、`operator delete`（`??3@YAXPAX@Z`）目标 `0x4E6F18`；`_malloc` `0x4EA519`、`_free` `0x4EA462`、`_calloc` `0x4EA5AD`、`_realloc` `0x4EEA65`；`__beginthreadex` `0x4EA3C2`（折叠定义）、`_set_se_translator` `0x4E8C80`、`_set_new_handler` `0x4E8C21`、`__callnewh` `0x4E8C58`、`_CxxThrowException` `0x4E8A6E`、`___CxxFrameHandler3` `0x4E7094`。handler stub 里的 cookie 校验 helper 是 `sub_4E73EB`（`.lst` 中未被 IDA 命名为 `__security_check_cookie`，按调用形态与 `0x559A68` cookie 判定）。这些全是模块内**静态链接**函数（不是导入）。
- `[已核]` C++ 标准库形态：`std::exception` / `std::bad_alloc`、`std::tr1::shared_ptr<__ExceptionPtr>`、`__ExceptionPtr*`、`std::current_exception(void)`（`0x4FE7B9`，定义在 .text）、`std::vector<void *>::_Xlen`、`std::_Container_base` 等符号；`??_7...std@@` vtable 和 `??_R0.../??_R4...` RTTI 描述符。
- `[已核]` 第三方/平台静态库：`ATL::`（`CAtlException`、`?AVCAtlException@ATL@@`，5 个 catch handler）、`Concurrency::`（VS2010 PPL：`Concurrency::event`、`_TaskCollection`、`task_canceled`、`scheduler_resource_allocation_error`、`UMSFreeVirtualProcessorRoot` 等）、`live2d::`（`LDVector`、`MotionQueueManager` 等）。
- `[已核]` 编译器身份：`__CxxFrameHandler3` + `__EH_prolog3*` + `__security_init_cookie` + Cookie 模式（全局 `0x559A68` 与 `ebp` 异或，handler stub 调 `sub_4E73EB`）+ `_RTC_*`（**AGE 0 处**，AGERC 940 处 `_RTC_CheckEsp`）⇒ AGE release；AGERC Debug（PDB 路径串 `C:\Git\System4\System\AGERC\3900EU-018\Debug\AGERC.pdb`，见字符串扫描）。
- `[已核]` 没有 .NET/CLR（导入无 mscoree）、没有 MSVC 以外运行时/语言标记。
- `[待核]` "是否存在极少数手写 asm" 无法静态证明为 0；只能说明整体是 MSVC 编译产物、无壳、`poly` 只是 thunk。

### A.3 `/GS` 与 SEH 相关身份

- `[已核]` 每个 EH 函数标准序言形如（`0x401100`）：
```text
.text:00401100 push    ebp
.text:00401101 mov     ebp, esp
.text:00401103 push    0FFFFFFFFh
.text:00401105 push    offset SEH_401100
.text:0040110A mov     eax, large fs:0
.text:00401110 push    eax
...
.text:00401128 push    eax            ; cookie
.text:00401129 lea     eax, [ebp+var_C]
.text:0040112C mov     large fs:0, eax
```
  以及 handler stub（chunk 0x513410 里的 `SEH_401100`）：`call sub_4E73EB`（cookie check）→ `mov eax, offset stru_543CD8` → `jmp ___CxxFrameHandler3`。⇒ `/GS` 开，`fs:0` 链是 **C++ EH 注册链**，不是 C 风格 SEH。
- `[已核]` `_except_handler3` 在 AGE **0 处**，`_except_handler4` 0 处；AGERC 有 `__except_handler4`（`0x10055BD0` 定义 + `0x1003263B jmp`），但**未发现任何函数把 0x1003263B 作为 frame handler 推入**（无 `__try` 标注、无对应序言）。`__finally` 两模块均 0。

---

## B. C++ 异常元数据清点（方案 §3.1.1）

### B.1 总量（AGE.EXE）

`census.py` 读数（AGE）：

```text
FuncInfo: 544 with nTry>0: 75 catch entries: 146
catch types: {'CAtlException':5,'catch(...)':94,'Command_ShowMessage_Exception':9,'bad_alloc':2,
 'SE_Exception':14,'BadAlloc_Exception':13,'Draw_ReadBMP_Exception':1,
 'scheduler_resource_allocation_error':1,'task_canceled':4,'Generic_Exception':1,
 'Command_Exit_Exception':1,'Command_Type_Exception':1}
FI category: {'cleanup-only':469,'ATL/Concurrency-typed':9,'catchall-only':55,'business-typed':9,'std-typed':2}
EH functions (raw): std=707 prolog=110 total=817 distinct FI=544
EH functions with try/catch: 75 cleanup-only: 742
function-level category: {'cleanup-only':742,'catchall-only':55,'business-typed-catch':9,
 'ATL/Concurrency-typed-catch':9,'std-typed-catch':2}
FuncInfo nIPMapEntries>0: 0 distinct unwind actions: 1463
unwind actions in .text: 1464 bad: 0
catch handlers in .text: 146 bad: 0
```

`[已核]`（直接由 PE 字节 + `.lst` 校验）：

| 项 | 数值 | 说明 |
|---|---:|---|
| 有 C++ EH 注册序言的函数 | **817** | 707 个 `push -1; push handler` 标准序言 + 110 个 `push frame; mov eax, handler; call __EH_prolog3*` 辅助序言；按标准序言模式（`6A FF 68 imm→有效 handler`）与 `E8 → __EH_prolog3*` 调用点扫描得到 |
| 独立 `FuncInfo` 记录 | **544** | 全为 magic `0x19930522`（VS2010 时代）；544 个 `mov eax,FuncInfo; jmp ___CxxFrameHandler3` handler stub 一一对应 |
| 有 try/catch 尝试的函数 | **75** | 其中 108 个 TryBlockMapEntry、146 个 HandlerType；`nTry=0` 的 742 个函数只有 cleanup |
| catch 类型（146） | catch(...) **94**；typed **52** | typed 名单见下 |
| 函数级分类（817） | business-typed-catch **9**；std-typed-catch **2**；ATL/Concurrency **9**；catch-all-only **55**；cleanup-only **742** |

catch TypeDescriptor 名单（`ehdetail.py`）：

```text
 94  catch(...)
 14  .?AVSE_Exception@@
 13  .?AVBadAlloc_Exception@@
  9  .?AVCommand_ShowMessage_Exception@@
  5  .?AVCAtlException@ATL@@
  4  .?AVtask_canceled@details@Concurrency@@
  2  .?AVbad_alloc@std@@
  1  .?AVCommand_Exit_Exception@@
  1  .?AVCommand_Type_Exception@@
  1  .?AVDraw_ReadBMP_Exception@@
  1  .?AVGeneric_Exception@@
  1  .?AVscheduler_resource_allocation_error@Concurrency@@
```

`[已核]` **"C++ 异常只出现在 C++ 库/标准库"不成立**。判据/证据：

1. **业务异常类型的 catch**：9 个函数含业务 typed catch（不是 std::、不是 ATL/Concurrency）：
```text
0x40ed40 sub_40ED40   FI=0x544610 ntry=1  catch=Command_ShowMessage_Exception
0x410160 sub_410160   FI=0x5446e4 ntry=3  catch=Command_ShowMessage_Exception
0x412290 sub_412290   FI=0x5447b4 ntry=2  catch=catch(...),Command_Exit,Command_ShowMessage,Command_Type,SE_Exception,BadAlloc_Exception
0x429460 sub_429460   FI=0x544d80 ntry=2  catch=catch(...),Draw_ReadBMP_Exception,SE_Exception
0x43e9f0 sub_43E9F0   FI=0x54593c ntry=24 catch=catch(...),SE_Exception,BadAlloc_Exception
0x441410 sub_441410   FI=0x545f88 ntry=1  catch=Generic_Exception,catch(...)
0x48db80 sub_48DB80   FI=0x549a88 ntry=2  catch=Command_ShowMessage_Exception
0x4b5090 sub_4B5090   FI=0x54a87c ntry=1  catch=Command_ShowMessage_Exception
0x4bc120 sub_4BC120   FI=0x54ab94 ntry=1  catch=Command_ShowMessage_Exception
```
   （`SE_Exception` 出现在 3 个函数、`BadAlloc_Exception` 2 个；`Command_ShowMessage_Exception` 6 个函数。）

2. **throw 点按 ThrowInfo 分类**（`throwscan.py`，AGE；288 个 `call __CxxThrowException@8`）：

```text
 72  __TI1?AVCommand_ShowMessage_Exception@@
 48  __TI1?AVDraw_ReadBMP_Exception@@
 19  __TI2PAD            （字符串字面量 throw，见 0x4BD19A 附近 "out of range ModelDrawContext@..."
 17  __TI1?AVCommand_Type_Exception@@
 15  __TI3?AVinvalid_argument@std@@
 13  __TI1?AVCommand_Exit_Exception@@
  9  __TI2?AVinvalid_operation@Concurrency@@
  4  __TI2?AVbad_target@Concurrency@@
  4  __TI2?AVscheduler_resource_allocation_error@Concurrency@@
  3  __TI2?AVinvalid_link_target@Concurrency@@
  2  __TI1?AVGeneric_Exception@@
  2  __TI2?AVmessage_not_found@Concurrency@@
  1  __TI1?AVSE_Exception@@
  1  __TI1?AVBadAlloc_Exception@@
  1  __TI1?AVCAtlException@ATL@@
  1  __TI2?AVLDString@live2d@@
  1  __TI2?AVnested_scheduler_missing_detach@Concurrency@@
 33  __TI2?AVbad_alloc@std@@
 42  （push 0 / push 0 → `__CxxThrowException(0,0)`）  ← rethrow 模式
```
   ⇒ 246 个 typed throw 中，**业务类型约 173**（154 个业务异常类 + 19 个字符串字面量），std 48（bad_alloc 33 + invalid_argument 15），Concurrency 23，ATL 1，live2d 1；另有 42 个 rethrow。

3. **业务代码主动安装的异常转换**：`sub_412290`（`__noreturn` 主循环）入口 `0x4122CE` 调用 `_set_se_translator(sub_4539B0)`、`0x4122D3/0x4122D8` 调用 `_set_new_handler(sub_453A00)`；退出时 `0x41389C/0x4138A3` 复位为 0。`sub_4539B0` 在 `0x4539D6/0x4539EF` 用 `__TI1?AVSE_Exception@@` throw；`sub_453A00` 在 `0x453A06/0x453A12` 用 `__TI1?AVBadAlloc_Exception@@` throw。
   ⇒ 分配失败与 OS SEH（硬件异常）被显式转成**业务 C++ 异常**。

4. `catch(SE_Exception)` 实例如 `0x43EB7A`（`catch(SE_Exception)`，读取异常 CONTEXT 字段后 push 一串字段、`_sprintf_s` 写出 `"BMPファイルの読み込み時に 例外 %X (%s) が発生しました…"` 于 0x43EC3A，再于 0x43EC61/0x43EC6D 以 `__TI1?AVDraw_ReadBMP_Exception@@` 抛新异常）。⇒ 是业务错误转换，不是标准库容器异常。

5. **catch(...)**：94 个 handler、55 个 catch-all-only 函数，包括 `_WinMain@16`（0x4BA890）、`sub_40A4C0(HWND, const CHAR*, ...)`、`sub_40BC60`、`sub_42A2C0` 等大量非 std 函数；不能解释为标准库专属形态。

### B.2 cleanup 的机械可提取性

- `[已核]` FuncInfo 的 UnwindMap 条目给出 `(nextState, action)`，**1464 个非空 action 全部落在 `.text`**、0 个坏指针；146 个 catch handler 也全部在 `.text`。例：
```text
FI 0x543cd8 (sub_401100): magic=0x19930522 maxState=2 nTry=0
   unwind = [(-1,0x513410),(0,0x51341b)]
FI 0x54ab0c (_WinMain@16): maxState=6 nTry=1
   try(4,4,5) handler=0x4bb564；unwind=[(-1,0x5198d0),(0,0x5198db),(0,0x5198e9),(0,0x5198f7),(3,0),(3,0)]
FI 0x5447b4 (sub_412290): nTry=2；第二 try 的 5 个 HandlerType 含 SE_Exception/BadAlloc_Exception/Command_*/catch(...)
```
- `[已核]` 但 **`nIPMapEntries=0`（544/544）**：x86 VC10 的 FuncInfo **没有 IP→state 映射表**；state 由函数体里的状态变量写入（如 `0x401144 mov [ebp+var_4], ebx`、`0x401152 mov byte ptr [ebp+var_4], 1`、`0x4BB51C mov byte ptr [ebp+var_4], 4`）表示。IDA 的 `;   try {` / `;   cleanup() // owned by <EA>`（AGE 共 1,682 条 cleanup 标注）是从这些状态写推导的注释，**不是可引用元数据**。要机械恢复帧状态，除了 FuncInfo 还要识别这些状态赋值/比较点。
- `[已核]` **共享**：544 个 FuncInfo / handler stub 被 817 个函数引用（707 标准序言函数共用 465 个 FuncInfo；110 个 `__EH_prolog3*` 函数共用 79 个；`sub_4BC840` 与 `sub_4C9870` 等共享 handler stub 0x51A5C8 / FuncInfo 0x54B59C）；cleanup-only 的 FuncInfo 可被多个同构构造/析构函数共用。**不能假设"一函数一 FuncInfo / 一函数一 handler"**。
- `[已核]` **序言形态不唯一**：除标准 `push -1; push handler`（707）外，还有 110 个 `push frame; mov eax,handler; call __EH_prolog3*`（`__EH_prolog3` 95、`__EH_prolog3_catch` 11、`__EH_prolog3_GS` 3、`__EH_prolog3_catch_GS` 1）。例如 `Concurrency::event::~event`（0x4EF04C）：`6A 0C B8 33 B6 51 00 E8 ...`（push 0Ch; mov eax,0x51B633; call __EH_prolog3）。只按"序言里有 fs:0 注册"扫会漏掉这批。
- `[待核]` 折叠函数（1,683 个）的 funclet 归属：ID/列表的 `ADDITIONAL PARENT FUNCTION` 只给部分；共享 chunk 需由 handler 立即数反查。

### B.3 未识别的 EH 模式 / RTTI / exception_ptr

- `[已核]` AGE 无 C 风格 SEH frame（`_except_handler3/4` 0；无 `; __try`；无 `__finally`）；`fs:0` 只用于 C++ EH 注册链（全文件 fs: 访问全是 `fs:0`，见 D）。AGERC 有 `__except_handler4` 代码与 thunk，但没有函数序言使用它；亦无 `__try`/`__finally` 标注。
- `[已核]` 高级 EH 模式：42 个 rethrow（见 B.1）；`catch(...)` 94；typed catch 需按 RTTI Type Descriptor 名匹配 + `dispCatchObj`（如 `0x5447b4` 第二 try 的 5 个 catch 带负 disp）；`std::bad_alloc` 只出现在 2 个 `__ExceptionPtr` 相关 FI（0x54d91c、0x54d99c，catch(bad_alloc), catch(...)）。
- `[已核]` RTTI 数据与代码：`??_R0` 1334 处、`??_R4` 659 处、`type_info` 393 处；`___RTtypeid` 调用点 `0x4C87EF`、`___RTDynamicCast` 调用点 `0x4C8815`，都在 `sub_4C87B0`（原型 `... Concurrency::details::SchedulerProxy *` 相关）。⇒ 链接进来的库代码确实用 `typeid/dynamic_cast`；`[待核]` 该路径在正常游玩是否可达。若可达，方案"翻译器不以 C++ 类型为输入"需要 RTTI 匹配/运行期 `__RTDynamicCast` 的对应策略或明确 abort。
- `[已核]` `std::current_exception(void)` 定义在 `0x4FE7B9`（折叠，0x18 字节），无任何调用点；`__ExceptionPtr*` 函数存在（`std::tr1::shared_ptr<__ExceptionPtr>` 等），但无直接 `call __ExceptionPtr*`；`current_exception`/`make_exception_ptr`/`rethrow_exception`/`nested_exception` 在 `.lst` 中仅此一处定义，无业务调用证据。⇒ exception_ptr 是静态 CRT 链接进来但**未有业务使用证据**；`[待核]`（可能只在折叠/库内部）。
- `[已核]` 名字里带过的 `__unwindfunclet$`/`__catch$`/`__unwind$` 在 AGE `.lst` 中 0 次（x86 不用这些名字；cleanup 以 chunk 里的 `loc_` + jmp 形态存在，如 `0x513410`、`0x51341b`）。

---

## C. SEH / 非 C++ 异常

### C.1 WndProc / Quit（旧资料提到的路径）

- `[已核]` WndProc 是 `sub_4B92F0`（`_WinMain` 在 `0x4BA973` 把 `var_37C.lpfnWndProc` 设为 `offset sub_4B92F0`）。`PostQuitMessage` 全模块唯一代码调用点 **`0x4B9691`**；上下文：
```text
.text:004B9691 call    PostQuitMessage
.text:004B9697 push    offset aDestroyed ; "Destroyed\r\n"
.text:004B969C call    j_OutputDebugStringA_21
```
  `sub_4B92F0` 的序言是 `55 8B EC 81 EC 24 01 00 00 A1 68 9A 55 00 33 C5 89 45 FC`：**没有 EH 注册**（无 `push -1; push handler`，无 `fs:0`），也没有 `__try/__except`。⇒ **不存在"WndProc 的 SEH Quit 路径"**。
- `[已核]` 与 Quit/退出清理相关的 C++ EH 在 `_WinMain@16` 里：`0x4BB51C ;   try { ... }` 有 `catch(...)` 于 `0x4BB564`（`loc_4BB564 ; catch(...) // owned by 4BB51C`，输出 `"delete failed Command\r\n"`）；`_WinMain@16` 的标准 EH 序言在 `0x4BA890`（handler `_WinMain@16_SEH` = 0x5198d0，chunk 0x5198D0），FuncInfo **`0x54ab0c`**，TryBlockMap `(4,4,5)` → handler `0x4BB564`。这是 **C++ catch(...)**，由 `___CxxFrameHandler3` 注册，不是 SEH。
  ⇒ 若方案把"WndProc Quit 路径"当作"非 C++ SEH 的唯一保留支持"，该前提对不上二进制；Quit 的清理是标准 C++ EH（应走正常 EH 翻译）。WndProc 只有 `PostQuitMessage(0)`（OS 消息层，不是异常）。

### C.2 操作系统 SEH → C++：`_set_se_translator` / `RaiseException` / `RtlUnwind`

- `[已核]` `_set_se_translator` 只有两处代码调用：
  - `0x4122C9 push offset sub_4539B0; 0x4122CE call _set_se_translator`（在 `sub_412290` 主循环入口）
  - `0x41389A push 0; 0x41389C call _set_se_translator`（主循环退出复位）
- `[已核]` 转换器 `sub_4539B0`（`__noreturn`，`0x4539CB` 调 `sub_453830` 拷贝 `_EXCEPTION_POINTERS`，`0x4539D6 push offset __TI1?AVSE_Exception@@`，`0x4539EF call __CxxThrowException`）；`SE_Exception` 的 catch handler 在 3 个业务函数（`0x412290`、`0x429460`、`0x43E9F0`），其中 `0x43EB7A` 的 handler 读取异常对象里的 CONTEXT 字段并格式化日文错误文本，再抛 `Draw_ReadBMP_Exception`。
  ⇒ **硬件异常（OS SEH）在目标里被转成 C++ 异常并被业务代码捕获**（至少 BMP 读取等错误路径）。`[待核]` 正常游玩是否真的触发（需要运行期）；但代码路径与 handler 都在。
- `[已核]` `RaiseException` 导入 1 个 IAT（0x51D1DC）；实际调用：
  - `_CxxThrowException`（0x4E8A6E）内 `0x4E8AB0 call dword ptr [0x51D1DC]`（构造 `_EXCEPTION_RECORD`，code 0xE06D7363 等，走 RaiseException）；
  - 直接调用 `0x47F8A5 call RaiseException`（在 `sub_47F890` 内，`nNumberOfArguments==0` 时 `dwExceptionCode=0xC0000005, dwExceptionFlags=1`）——**显式抛 ACCESS_VIOLATION**（调用方 `sub_480CF0`/`sub_4819D0`，MF 相关）。
- `[已核]` `RtlUnwind` 导入；只有 CRT 的 3 个调用点：`0x4E7066`（`_UnwindNestedFrames`，0x4E7040）、`0x506071`（`_EH4_GlobalUnwind2`，0x506062）、`0x5068E3`（`__global_unwind2`，0x5068D0），均通过 thunk `j_RtlUnwind`（0x5130B4）。guest 业务代码不直接调 `RtlUnwind`。
- `[已核]` `SetUnhandledExceptionFilter` 代码调用 `0x503E03`（CRT 安装 `__CxxUnhandledExceptionFilter`）；这是 CRT 行为，不是业务 SEH。
- `[已核]` `_setjmp` 0 处；`longjmp` 仅 `_seh_longjmp_unwind4`（0x506016，折叠 CRT 函数）且无任何 call/jmp 引用；`_seh_longjmp_unwind` 1 处。⇒ **未见 setjmp/longjmp 业务使用**。

---

## D. 线程 / TLS / 内存序（方案 §3.1.6）

### D.1 线程创建点（不是只看导入）

`[已核]` AGE 的 import 里有 `CreateThread`，并且实际代码调用点如下（`.lst` 可见 2 处 + 原始 IAT `FF 15` 扫描 4 处）：

| 位置 | 序列 | 线程入口 / 用途线索 |
|---|---|---|
| `0x40261A`（`sub_4025F0`） | `ResetEvent` + `CreateThread(hStart=StartAddress(0x402380), param=esi)` | `StartAddress` → `sub_402330`：`WaitForMultipleObjects(2, [event+7C, +68])` 循环调 `sub_402240`。调用链 `sub_4025F0 ← sub_402650 ← sub_4027F0 ← sub_402DA0`，`sub_402DA0` 在 vtable `??_7CAsyncOutputPin@@6B@`（DirectShow **CAsyncOutputPin** 异步 I/O 线程） |
| `0x4B5FE4`（`sub_4B5CF0`） | 创建 0x3D（61）个 Event，`CreateThread(..., 4, esi, sub_4B5AA0, ...)` + `ResumeThread` + `SetThreadPriority(2)` | `sub_4B5AA0` 等待这 61 个事件做循环；`sub_4B5CF0` 内有 `"dsCreate エラー：DSOUND.DLL が読み込まれていません…"`、`"dsCreateBuffer"` 等字符串 ⇒ **DirectSound 音频线程**。调用链 `_WinMain` → `0x4BB40D call sub_417800` → `sub_406CE0` → `0x406D86 call sub_4B5CF0` |
| `0x47B407`（`sub_47B3A0`） | `_beginthreadex(..., offset sub_47B200, ...)` + `CreateEventA` | `sub_47B3A0` 调用方 `sub_484760`（原型含 `IMFTopologyNode *`、`_WinMain` 外调 `MFCreateMediaSession`/`MFCreateSourceResolver` 的 **MFSession** 类）；入口 `sub_47B200` 循环调 `sub_47A900`/`sub_47AAF0`（`MFInvokeCallback`、`WaitForSingleObject`、临界区） |
| `0x4CFB61`（`sub_4CFB20`） | `timeSetEvent(..., fptc(0x4D5E40), dwUser=this, ...)` | `timeSetEvent` 回调 `fptc` → `sub_4D4200`；`sub_4CFB20` 调用方 `sub_4D5E50` 是 `CMovieTextureRenderer`/`CBaseRenderer`/`CBaseVideoRenderer` vtable 方法 ⇒ **winmm 多媒体定时器线程**上的 guest 回调 |
| `0x4EA437`（`_beginthreadex` 内部）、`0x4EC7C8`（`Concurrency::details::LoadLibraryAndCreateThread`） | 静态 CRT / Concurrency 内部各自 `call CreateThread` | CRT/Concurrency 库路径；一旦 guest 调 `_beginthreadex`（上面 0x47B407）或 Concurrency 调度器启动，也会创建线程 |

命令证据：`Select-String -Pattern 'CreateThread' AGE.lst` 命中的 `.text:0040261A call CreateThread`、`.text:004B5FE4 call CreateThread`、`0x4EC78B` 的 `Concurrency::details::LoadLibraryAndCreateThread` 折叠函数、`0x4EA3C2` 的 `__beginthreadex`。`0x4BB40D call sub_417800` 在 `_WinMain` 中，而主循环 `0x4BB517 call sub_412290` 在其后 ⇒ **启动路径（声音初始化成功时）就会多出 DirectSound 线程**。
`[已核]` AGERC：导入/代码里**没有** `CreateThread`/`_beginthreadex`/`_beginthread` 调用，也没 `timeSetEvent`；AGERC 自身未见线程创建点（但可能被 AGE 的某线程调用，`[待核]`）。
`[已核]` 同步/原子调用（AGE `.lst` 可见，折叠体内的调用不在内，故为下界）：`EnterCriticalSection` 106、`LeaveCriticalSection` 156、`InitializeCriticalSection` 8、`InitializeCriticalSectionAndSpinCount` 6、`DeleteCriticalSection` 17；`WaitForSingleObject` 17、`WaitForMultipleObjects` 5、`MsgWaitForMultipleObjects` 1；`SetEvent` 27、`ResetEvent` 9；`InterlockedIncrement` 21、`InterlockedDecrement` 26；`InitializeSListHead` 3；`lock` 前缀指令 20、`xadd` 20、`xchg` 6。业务例子：`sub_402650` 用 `Enter/LeaveCriticalSection` 包围 `SetEvent`；`sub_4025F0` 用 `ResetEvent`；`sub_4B5CF0` 建 61 个事件后开线程。
⇒ **多线程是代码事实**；"单线程前提下简化内存序"不成立（至少必须按 guest 实际线程模型实现同步/原子，或明确 serialize 且证明不改变语义——那是产品裁决）。

### D.2 TLS / `fs:` / `gs:`

- `[已核]` AGE `.lst` 中 **所有 `fs:` 访问都是 `fs:0`**（2293 处）；`fs:2Ch`(TLS 数组)、`fs:18h`(TEB)、`fs:20h/24h/30h` 等均 0；`gs:` 仅出现在 `assume … gs:nothing` 注释（2 条）。AGERC 同样只有 `fs:0`（19 处）、无其它偏移。⇒ **guest 代码没有直接用 fs:TEB/TLS；fs:0 只是 C++ EH 注册链**。
- `[已核]` TLS 通过 API：`TlsAlloc` 只有 `__crtTlsAlloc`（0x4F094A 折叠，`jmp ds:TlsAlloc`）；`TlsGetValue` 包装 `sub_4FA94B`（`push ds:dwTlsIndex; call TlsGetValue` 于 `0x4FA951`），调用方 `sub_4FA958`（CRT `_getptd` 类）；`TlsSetValue` 包装 `sub_4FCB0A`（`0x4FCB13` 等），调用方 `sub_4FE545`；`TlsFree` 包装 `0x509358`（`0x50935E`），无调用方。⇒ 只有 **CRT 每线程数据**用一个 TLS 索引（全局 `dwTlsIndex`）；没有 `__declspec(thread)` / `_tls_index` 证据。
- 结论：plan 的"thread_local/guest TLS"在**没有**多线程时可以简化；但目标是多线程，`Tls*` shim 必须按 guest 线程给不同值，且 CRT 的 `dwTlsIndex` 是对应关系的一部分。`[待核]` 是否还有通过 `GetCurrentThreadId` 间接实现的每线程状态：`GetCurrentThreadId` 调用 18 处（16 函数，含业务 `sub_4BC120`）。

---

## E. 内存分配 / 对齐 / GlobalAlloc（方案 §3.1.7）

### E.1 分配器形态（guest 静态 CRT vs 导入 Win32）

`[已核]` 分配调用链（AGE）：

```text
operator new(uint) 0x4E7D0D:
  call _malloc 0x4EA519 (0x4E7D27)
  失败时 call __callnewh 0x4E8C58 (0x4E7D1A)，再失败时构造 std::bad_alloc 并 __CxxThrowException
_malloc 0x4EA519:
  0x4EA558 push dword ptr [0x55E920]   ; hHeap（全局，__heap_init 写入）
  0x4EA55E call dword ptr [0x51D254]    ; IAT HeapAlloc
_free 0x4EA462: 0x4EA478 call [0x51D258] ; IAT HeapFree
__heap_init 0x4FA2D4:
  0x4FA2DD call [0x51D0D8]              ; IAT HeapCreate(0, 0x1000, 0)
  0x4FA2EA mov [0x55E920], eax
```

⇒ **`malloc/new` 是模块内静态 CRT 代码（可翻译）**，但它们的后端是**导入的 `HeapCreate/HeapAlloc/HeapFree/HeapReAlloc/HeapSize`**（必须 shim；否则 guest CRT 堆没有落点）。
`[已核]` `_malloc`/`_free` 里没有显式对齐计算，地址对齐完全由 `HeapAlloc` 决定（Win32 堆在 32 位上的默认对齐是 8 字节；`VirtualAlloc` 是 64 KB 页对齐）。`[已核]` 没有 `_aligned_malloc/_aligned_free/_aligned_realloc/_aligned_offset_malloc/_mm_malloc` 符号/调用（AGE 0 次；AGERC 只有 CRT 侧这些函数定义，0 次调用）。

`[已核]` 分配失败语义：
- `_set_new_handler(sub_453A00)` 于主循环入口 `0x4122D8`（`0x4122D3 push offset sub_453A00`）；`sub_453A00` 是 `__noreturn`，用 `__TI1?AVBadAlloc_Exception@@` 调 `__CxxThrowException`（0x453A12）。⇒ 在主循环内 new 失败走 **BadAlloc_Exception**（业务 catch 2 个函数可见）。
- CRT `operator new` 自身在无可用 handler 时走 `std::bad_alloc`（其 ThrowInfo 为 `0x544044`=`__TI2?AVbad_alloc@std@@`；throw 点 33 处）；`std::exception_ptr` 相关代码里另 2 个 `catch(bad_alloc)`。
- 释放/复用：guest 侧 `delete/free`（`operator delete` 604 次、`_free` 99 次等）最终到 `HeapFree`；语义 = Windows 堆的分配/释放/复用规则（没有看到独立的自定义 arena 默认分配器；[待核] 某些子系统可能用 `VirtualAlloc` 大块缓存）。

`[已核]` 直接导入的 Win32/COM 分配 API 调用点（原始 `FF 15 IAT` 扫描，含折叠/非折叠；计数为下界）：

| API | 调用点数 | 例子（EA ∈ 函数） |
|---|---:|---|
| `HeapAlloc` | 2 | `0x4EA55E`（`_malloc`）、`0x4FA752`（CRT 内部函数，0x4FA700 之后） |
| `HeapFree` | 1 | `0x4EA478`（`_free`） |
| `HeapCreate` | 1 | `0x4FA2DD`（`__heap_init`） |
| `HeapReAlloc` | 1 | `0x4EEAA4`（`_realloc`） |
| `GlobalAlloc` | 27 | `0x40172A`（sub_4016C0）、`0x40EE44`、`0x414E19`、`0x417A7F`、`0x41A6E2`、`0x43EDB8` 等（业务函数；flags `0x40`=GMEM_ZEROINIT + GMEM_FIXED 0，例 `0x401727 push 40h`） |
| `GlobalFree` | 36 | `0x401278`（sub_401100）、`0x40139D`、`0x40177D`、`0x40EA21`… |
| `LocalAlloc` / `LocalFree` | 8 / 1 | `0x40190D`（sub_4017F0）、`0x403691`… / `0x40366E` |
| `VirtualAlloc` / `VirtualFree` / `VirtualProtect` | 5 / 7 / 1 | `0x4151FD`（sub_414AC0）、`0x4551C8`（sub_455170）、`0x4D32F5`（sub_4D3240）；`VirtualFree` 同族；`0x5009E6`（CRT） |
| `CoTaskMemAlloc` / `CoTaskMemFree` | 5 / 3 | `0x4CF885`、`0x4D0767`、`0x4D36BF`…；COM/媒体路径 |

`[已核]` 静态 CRT 内部计数（`.lst` 的 `call` 点，不含折叠体；折叠函数内可能更多）：`operator new` 148、`operator new[]` 185、`operator delete` 604、`operator delete[]` 187、placement new 6、`_malloc` 33、`_calloc` 35、`_realloc` 6、`_free` 99。这些是**guest 代码（可翻译）**，不是导入。`GetProcessHeap` 未导入（CRT 用自己 `HeapCreate` 的堆）。

### E.2 对方案 §1.10 的直接影响

- `GlobalAlloc` 不是"guest 堆"的泛称：在这个二进制里它是**被业务代码直接调用的 Win32 API**（27 个调用点，GMEM_ZEROINIT 等）；必须作为 shim 实现并返回 4G arena 内 handle。真正的 `malloc/new` 是 guest 静态 CRT 代码，但它内部调 `HeapCreate/HeapAlloc/HeapFree/HeapReAlloc`。
- 因此方案需要分开三层：① Win32 heap API shim（Heap*/Global*/Local*/Virtual*/CoTaskMem*）；② guest 静态 CRT 分配器（`_malloc`/`operator new` 等，翻译）；③ 失败语义（`_callnewh`→业务 `BadAlloc_Exception` / `std::bad_alloc`）。如果 shim 用 4G arena 实现 `HeapCreate/HeapAlloc`，则 guest CRT 的内存自然落在 arena；不要另建一套 guest `malloc`。
- 对齐：二进制里没有 over-aligned 分配 API（无 `_aligned_malloc` 等）；`HeapAlloc` 的 8 字节对齐（32 位 Windows 堆）与 `VirtualAlloc` 的 64 KB 页对齐需要在 shim 里保持；若未来发现需要 16 字节对齐的堆对象（SSE），需单独补齐（`[待核]`，当前无证据）。
- `[待核]` `VirtualAlloc` 的调用点用途（sub_414AC0/455170/4D3240 等）：从地址看属游戏/媒体子系统，具体是纹理/解码缓冲还是别的，本次只确认调用与释放配对关系（见上表），未做语义判定。

---

## 计数表汇总

| 项 | AGE.EXE | AGERC.DLL | 证据命令 |
|---|---:|---:|---|
| 映像类型 / linker | PE32 x86 / 10.0 | PE32 x86 / 10.0 | `peinfo.py` |
| 时间戳 | 2017-03-27 | 2016-11-28 | 同上 |
| Rich build（主要） | 40219、30319、30729、21022、50727 | 40219、30319、30729 等 | `peinfo.py --rich` |
| 导入 MSVC 运行时 DLL | 无（静态 CRT） | 无（静态 CRT） | `peinfo.py --imports` |
| FuncInfo (0x19930522) | 544 | 10 | `ehscan.py` |
| 有 EH 注册的函数 | 817（707 std + 110 `__EH_prolog3*`） | 10 | `census.py` |
| 有 try/catch 的函数 | 75 | 5 | `census.py` |
| TryBlockMap 条目 / HandlerType 条目 | 108 / 146 | 5 / 5 | `ehscan.py` / `census.py` |
| catch(...) / typed catch | 94 / 52（11 种 typed） | 5 / 0 | `ehdetail.py` |
| 业务 typed catch 函数数 | 9（SE_Exception 3、BadAlloc_Exception 2…） | 0 | `classes.py` / `ehreport.py` |
| std / ATL / Concurrency typed catch 函数 | 2 / 5 / 4（ATL+Concurrency 合并类 9） | 0 | 同上 |
| catch-all-only 函数 | 55 | 5 | `census.py` |
| cleanup-only EH 函数 | 742 | 5 | `census.py` |
| `call __CxxThrowException` | 288（含 42 rethrow） | 0 | `throwscan.py` |
| typed throw 中业务 / std / Concurrency（另 ATL 1、live2d 1） | 173 / 48 / 23 | — | 同上 |
| `fs:0` 访问 | 2293（全部 `fs:0`） | 19（全部 `fs:0`） | `Select-String 'fs:'` |
| `fs:2C/18h/24h/20h/30h` | 0 | 0 | 同上 |
| 线程创建代码点 | `CreateThread` 2 处 + `__beginthreadex` 1 处 + `timeSetEvent` 1 处（另有 CRT/Concurrency 内部） | 0 | `Select-String` / IAT 扫描 |
| TLS API 用户代码 | 仅 CRT 的 `TlsGetValue/TlsSetValue/TlsFree` 单索引 | 仅 CRT（导入 Tls*，未见用户调用） | `Select-String` |
| 显式对齐分配 API | 0 | 0 调用（CRT 有定义） | `Select-String` |
| 分配失败 new handler | `sub_453A00` 抛 BadAlloc_Exception（`_set_new_handler` 2 处装/卸） | — | `disasm.mjs` |
| 业务直接调用的 `GlobalAlloc` | 27 点 | 2 点（`10036C1D`、`100417BB`） | IAT 扫描 / `.lst` |

---

## 方案需要细化 / 明确的地方（建议不改总体策略）

1. **§1.6 的事实前提改写**：把"C++ 异常只在 C++ 库/标准库、高度规范"改为"存在业务自定义异常（7 个类型，173/246 typed throw 点）与 55 个 catch-all-only 函数、42 个 rethrow；需要按 FuncInfo/TryBlockMap/HandlerType/TypeDescriptor 做通用 catch 匹配（含 `dispCatchObj`、catch(...)、rethrow）"。措辞从"模式识别固定库形态"改为"按语义翻译 + 可枚举的边界"。
2. **§1.6 的 SEH 边界**：`__try/__except` 在 AGE/AGERC 中确实没有；但 `_set_se_translator` 在 `sub_412290` 安装（`0x4122CE`），把硬件异常转成 `SE_Exception` 后被 3 个业务函数捕获（BMP 读取等）。建议明确：是否支持"host 侧硬件异常 → 调用 guest translator → C++ throw"（至少 AV/非法内存访问）；若不支持，需在方案里把"崩溃"与"目标可恢复路径"的差异写成显式边界，而不是以"Quit 路径"为唯一例外。
3. **Quit 措辞**：`WndProc`（0x4B92F0）没有 SEH/EH；只有 `PostQuitMessage`（0x4B9691）。旧资料说的 Quit 续延（0x4BB51C）实际是 `_WinMain` 的 **C++ catch(...)** 清理块（0x4BB564），走标准 C++ EH。建议从方案里删除"WndProc/SEH Quit 特殊路径"的表述或改为"C++ EH 的退出清理块"。
4. **§1.4/§1.10 单线程前提**：必须撤回或明确限定"仅主线程执行语义"；代码层面至少 4 条 guest 可见线程路径（DirectSound 在 WinMain 启动链建线程、DirectShow 异步 pin、Media Foundation session、winmm timeSetEvent 回调），还有 Concurrency/CRT 内部线程；同步 API 大量使用（293 个临界区调用点、Interlocked 47 个调用点）。`thread_local` 上下文只解决"多个执行上下文"的内存模型问题；还需要线程创建/同步 API 的 shim 与宿主线程模型（或显式裁决 serialize 的语义风险）。
5. **TLS 细化**：guest 无 `__declspec(thread)`、无 TEB/`fs:2C` 访问；只有 CRT 用单一 `dwTlsIndex` 的 `TlsGetValue/TlsSetValue/TlsFree`。方案可写"guest TLS 只有 CRT per-thread data，通过 Tls* shim 每 guest 线程一份；fs 只需保留 fs:0 语义（EH 链）或直接丢弃"。
6. **§1.10 分配器细化**：明确 `Heap*/Global*/Local*/Virtual*/CoTaskMem*` 是导入 shim（`GlobalAlloc` 27 个业务调用点），`malloc/new/delete` 是 guest 静态 CRT、后端是 `HeapCreate/HeapAlloc/HeapFree`（`0x4FA2DD`/`0x4EA55E`/`0x4EA478`）；分配失败语义分两档（`new`→`__callnewh`→业务 `BadAlloc_Exception`；无 handler / CRT 内部→`std::bad_alloc`）。over-aligned：本二进制无 `_aligned_*` 调用，但 shim 仍应按 `HeapAlloc` 对齐（32 位 8 B）与 `VirtualAlloc` 页对齐实现。
7. **RTTI 边界**：`__RTtypeid`/`__RTDynamicCast` 各 1 个调用点（0x4C87EF/0x4C8815，Concurrency 的 `sub_4C87B0`），`??_R0/??_R4` 数据大量存在。方案"不承担 C++ 类型语义"需加一条：若走到 RTTI 调用或 catch 类型匹配，就按 TypeDescriptor 名匹配 / 或列为 abort 边界；不能默认"标准库异常只有规范模式"。
8. **序言/元数据形态**：110 个函数用 `__EH_prolog3*` 辅助序言；544 个 FuncInfo/ handler stub 被 817 个函数共享；x86 FuncInfo 的 `nIPMapEntries=0`，状态由代码中的 `mov [ebp-4], imm` 表示。方案应明确"从 handler 立即数反查 FuncInfo、从状态写恢复状态转移"的机械方法（不能按"一函数一 FuncInfo/一函数一 prologue"假设）。
9. **反 dump 产物**：AGE 的 `.text` 是 RWX、缺 `.reloc`/debug dir、`.text` 的 `dllchar=0x8100` 等是 dump/sectfix 形态；不要把这些当成编译器/链接器的原始 section 属性做策略判断。

---

## 硬反证候选（可能否决/改写方案策略）

1. **多线程（硬反证）**：`_WinMain` 在进入主循环前调 `sub_417800`（0x4BB40D）→ `sub_406CE0` → `0x406D86 call sub_4B5CF0` → `0x4B5FE4 call CreateThread`；另有 DirectShow `CAsyncOutputPin` 线程（0x40261A）、MF session 的 `__beginthreadex`（0x47B407）、winmm `timeSetEvent` 回调（0x4CFB61 → fptc 0x4D5E40）。这直接违反 §1.4 "目标程序只有唯一一个简单线程"以及基于它的内存序简化前提；若不实现线程/同步 shim，真游戏运行会挂起/竞态/行为偏离。`[已核]`（代码路径）；`[待核]` 各路径在具体运行中的触发条件/频率。
2. **异常不只在标准库 + SEH→C++ 桥（前提被推翻）**：9 个业务函数以 7 种业务类型 catch；40 个业务 typed catch handler；173/246 typed throw 为业务；`_set_se_translator` 将 OS SEH 变成 `SE_Exception` 并被业务捕获（0x43EB7A→文字串→重抛 `Draw_ReadBMP_Exception`）。这推翻 §1.6 的"异常只在 C++ 库/标准库""非 C++ SEH 除 Quit 外可不支持"的表述；按方案中"通用 EH 翻译 + host unwinder"仍可行，但需要把**业务 catch/重抛**与**硬件异常转换**纳入设计（不是"库形态识别"能覆盖的）。
3. **（边界）RTTI dynamic_cast/typeid**：存在 `___RTtypeid`/`___RTDynamicCast` 调用点（Concurrency 调度器）。若该库路径可达，方案"翻译器不以 C++ 类型为输入"需要 RTTI 策略或显式 abort；`[待核]` 可达性。
4. **（非策略级但需改文档）Quit 路径不是 SEH**：旧资料/方案若仍按"WndProc SEH Quit"设计，属于对二进制形态的误判；实际 `PostQuitMessage` 在无 EH 的 WndProc（0x4B9691），退出清理是 `_WinMain` 的 C++ catch(...)（0x4BB564）。

---

## 原型候选函数（供后续生成试验覆盖）

| EA | 名称 / 可信形态 | 代表性（为什么选它） |
|---|---|---|
| `0x401100` | `sub_401100(int, LPCSTR, const char*)`；标准 fs:0 EH 序言；FI 0x543cd8 | 业务文件加载器（含 `GlobalFree`、读文件头 magic 的分支）；只有 cleanup（unwind actions 0x513410/0x51341B），无 catch；覆盖 `mov [ebp-4], imm` 状态 + cleanup funclet + 共享 chunk 形态 |
| `0x40ED40` | `sub_40ED40`；FI 0x544610 ntry=1 | 业务 fastcall，typed `catch(Command_ShowMessage_Exception)`；覆盖 typed catch（TypeDescriptor 名）与 catch object |
| `0x412290` | `sub_412290`（__noreturn 主循环：`_WinMain@16` 在 0x4BB517 调用；函数体调 PeekMessage/GetMessage/DispatchMessage）；FI 0x5447b4 ntry=2 | 唯一同时有 `_set_se_translator`/`_set_new_handler` 的函数；6 个 catch（业务 + SE + catchall，跨 2 个 try）、6 个 HandlerType；最佳 EH 全形样本（虽 0x854 栈帧很大） |
| `0x429460` | `sub_429460`；FI 0x544d80 ntry=2 | BMP 读取：`catch(SE_Exception)` → 格式化 → 重抛 `Draw_ReadBMP_Exception`；覆盖 SEH 桥 + 业务 throw |
| `0x43E9F0` | `sub_43E9F0`；FI 0x54593c ntry=24 | 24 个 TryBlockMap、SE_Exception/BadAlloc_Exception/catch(...)；压力样本 |
| `0x4BA890` | `_WinMain@16`；FI 0x54ab0c ntry=1；handler `_WinMain@16_SEH` 0x5198d0 | 主 WinMain；含 catch(...) 清理块（0x4BB564，Quit 清理）；也直接 `call` 线程/声音初始化链 |
| `0x4EF04C` | `Concurrency::event::~event`；`__EH_prolog3` 序言（`6A 0C B8 ... E8`） | 覆盖非标准序言 + cleanup-only + 已被 IDA 命名可核对；[待核] 运行期是否调用 |
| `0x4E7D0D` / `0x4EA519` / `0x4E6F18` | `operator new` / `_malloc` / `operator delete`（折叠，用 capstone 可看） | 内存链：new→_malloc→HeapAlloc、free→HeapFree、失败→__callnewh/BadAlloc_Exception |
| `0x4025F0` | `CreateThread` 包装（StartAddress 0x402380） | 线程入口/等待循环；配合 `0x4B5CF0` 看 DirectSound 线程（CreateThread + 61 events + ResumeThread） |
| `0x4D5E40` | `fptc`（winmm 回调）→ `sub_4D4200` | 覆盖 OS 线程回调 guest（timeSetEvent）；线程模型/回调入口候选 |
| `0x4C87B0` | `sub_4C87B0`（Concurrency::SchedulerProxy 相关） | 唯一 `___RTtypeid`/`___RTDynamicCast` 调用点；RTTI 边界原型 |
| `0x4539B0` / `0x453A00` | SEH 转换器 / new handler | 业务异常来源：SE_Exception 与 BadAlloc_Exception 的 `_CxxThrowException` |

---

## 待核（缺证据 / 需运行期或更深入分析）

- `[待核]` DirectSound/MF/DirectShow/winmm 线程路径在**典型启动/游玩**中实际是否全部触发（本报告只证明代码路径与 `_WinMain` 启动链；运行时不可在本次 review 执行）。特别：DirectSound 初始化是否因无声卡/配置而跳过；电影播放是否打开 DShow/MF 线程；`timeSetEvent` 是否在 CMovieTextureRenderer 初始化时调用。
- `[待核]` `SE_Exception` 对应的硬件异常在正常游玩中的触发频率（BMP 读取等错误路径）；若正常运行从不触发，可作为"策略边界"但要写明会与文件损坏/错误输入下的目标行为不同。
- `[待核]` RTTI（`__RTtypeid`/`__RTDynamicCast`）所在 Concurrency 路径是否会被游戏业务调用（调用链/动态分派无法静态闭合）。
- `[待核]` 16 字节以上对齐的堆对象是通过手工对齐还是根本没有；本二进制无 `_aligned_*` 调用，`HeapAlloc` 32 位对齐由 OS 决定；SSE 对齐需求未逐一检查。
- `[待核]` 折叠函数体内部的 API 调用点数（`.lst` 折叠了 1,683 个函数；本报告的调用点计数是下界）。
- `[待核]` `ExceptionPtr`/`std::current_exception` 是否经 Concurrency/CRT 折叠代码间接使用（只见定义，未见调用；`__ExceptionPtr*` 86 处引用为内部符号）。
- `[待核]` `poly` 段/ RWX 段/缺 reloc 的具体来源（sectfix 工具做了什么），以及这是否影响加载器/内存布局的假设；本报告只确认它不改变"代码本身是 MSVC 产物"的判定。
- `[待核]` AGERC 的 10 个 EH 函数/10 个 FuncInfo 具体业务身份（4 个已知是带 timeGetTime + RTC 检查的 UI/计时类函数；另外 6 个折叠函数名未在 `.lst` 中展开）。

---

## 附：关键命令/读数备忘（便于复核）

- `get_sha256(AGE.EXE__dumped.sectfix.EXE) = 1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`（与 `.lst` 头 sha 一致）；`AGERC.DLL = 6241DE666D2F533B66BD48CCD09FA5277ACEC6473BF099C7B81B0B2C113F977A`。
- `node tools/disasm.mjs --at --ea 0x4122c0 --lines 20`：`push offset sub_4539B0; call _set_se_translator; push offset sub_453A00; call _set_new_handler`。
- `node tools/disasm.mjs --at --ea 0x4bb55b --lines 12`：`try` / `catch(...) // owned by 4BB51C`。
- `node tools/disasm.mjs --at --ea 0x4b9691 --lines 4`：`PostQuitMessage` + `"Destroyed"`。
- `node tools/disasm.mjs --at --ea 0x4025f0 --lines 30`：`CreateThread(StartAddress, esi, ...)`。
- `node tools/disasm.mjs --at --ea 0x4b5fe4...`（`disasm-fn show 0x4b5cf0`）：`CreateThread(..., sub_4B5AA0, ...)`。
- `node tools/disasm.mjs --at --ea 0x4b9691 --lines 4`、`Select-String '^\.text:004BA973 '`：`lpfnWndProc = offset sub_4B92F0`。
- `python docs/05-redesign/2026-12-17-lift-plan-audit/tools/cap.py ... 0x4E7D0D 130`：new→`_malloc`→`__callnewh` 的调用链；`0x4EA519` 的 `call [0x51D254]`（HeapAlloc）。
- `Select-String AGE.lst 'fs:'`：2293 次全为 `fs:0`；`gs:` 只在 `assume` 注释。
