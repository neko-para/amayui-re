# eh-patterns — 核实报告（2026-12-17）

- 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`；`git status --porcelain` 开始/结束见 §4）。
- 目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`，`shasum -a 256` = `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`（与 `context.md` 一致）。
- 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`、`corpus/assets/agerc/AGERC.DLL`、`corpus/disasm/files/AGERC.DLL.{lst,c}`（只读）。
- 读数日期：**2026-12-17（Asia/Shanghai）**，采集时段 12:08–12:55（含 12:46 后的 `COLLAPSED CHUNK` 修正重跑）；本报告所有命令都在上述工作树根执行。每条读数在 §3 给出**命令编号**（K1…K16），表格里引用 K 号。
- 脚本位于 `.tmp/redesign-verify/eh-patterns/`：`pe.py`（PE 节/EA）、`ehmeta.py`/`ehscan.py`（FuncInfo/函数）、`structure.py`、`thrown.py`、`rethrow_forms.py`、`titable.py`、`slotcheck.py`、`statewrites.py`、`statereads.py`、`actions.py`、`handler_cont.py`、`chunks_eh.py`（CHUNK 口径的 EH 调用核对）、`dis.py`（capstone）。全部为只读分析，未入库。
- 标签口径：`[已核]` = 本次从 PE 字节/指令流独立读到或机械验证；`[推断]` = 从已核事实推出但未直接观测；`[待核]` = 没核到。

**指令流口径（本报告）**：本 slice 的调用/指令统计 = `.lst` 的 `.text` 展开指令（299,228 条）+ **`COLLAPSED FUNCTION`**（1,397 个，capstone 解码 59,129 条）+ **`COLLAPSED CHUNK`**（122 个，全部有父函数名；capstone 解码 1,444 条）；合计 **359,801** 条。`poly` 段（import thunk，0x800 字节）**未计入**；已单独扫描 `poly`，无 `E8 → __CxxThrowException`（且 `poly` 是 `FF 25` IAT thunk，不是 C++ EH 调用点）。`.lst` 能直接读到的子集单独叫 `visible`；`.lst` 中 collapsed 的 FUNCTION/CHUNK 解码叫 `hidden`，再分 `hidden_func` / `hidden_chunk`。`__catch$` 是 `.data` 的符号引用，不是指令流统计，不受 CHUNK 口径影响。
- 外部资料仅用于**结构定义**的交叉核对：VC++ 14.16 的 `ehdata.h`（[VC-LTL ehdata.h](https://raw.giteeusercontent.com/hackflame/VC-LTL/raw/master/VC/14.16.27023/include/ehdata.h)）、MS `/EH` 文档（[learn.microsoft.com](https://learn.microsoft.com/en-us/cpp/build/reference/eh-exception-handling-model?view=msvc-170)）、Itanium C++ ABI（[abi-eh.html](https://itanium-cxx-abi.github.io/cxx-abi/abi-eh.html)）。这些不是本 slice 的实验；镜像内的数值以本次字节解析为准。

> **2026-12-17 补充口径（`context.md`「shim 口径」）**：guest 可见的 Win32 接口全部由 shim 实现、**不透传宿主系统**（win x64 / macOS arm64 都是）；平台差异只发生在 **shim 内部**。本 slice 的 C++ EH/翻译边界不依赖宿主 Win32 组件；下文涉及 Windows SEH/`catch(...)` 的地方都是**宿主编译器/运行时**的 ABI 事实，不是把 Windows 系统组件当成 guest 语义来源。任何 guest 可见差异仍需在 shim/翻译层定义。

---

## 0. 结论摘要（先看这个）

| # | 待确认问题 | 结论 | 关键证据（K 号见 §3） |
|---|---|---|---|
| 1 | EH 注册序言 / FuncInfo / try-catch / handler 清点 | `[已核]` 与审计一致：**817** 个 EH 函数（**707** 标准 `push -1; push handler; fs:0` + **110** `__EH_prolog3*`：95/11/3/1）；**544** 个 FuncInfo（magic `0x19930522`，bbtFlags=0）；**75** 个函数有 try/catch（75 个 FI 也有 nTry>0）；**108** 个 TryBlockMapEntry；**146** 个 HandlerType（`catch(...)` 94 + typed 52 / 11 种类型）；**742** 个 cleanup-only 函数。 | K1/K2：`544` magic；`nTry {0:469,1:66,2:6,3:2,24:1}`；`nTry>0=75`；`TryBlockMap=108`；`HandlerType=146`；`std=707, pro3=110` |
| 2 | typed catch 的 11 种类型与函数/EA | `[已核]` 11 种类型、52 个 handler、20 个 typed 函数（业务 9 / ATL+Concurrency 9 / std 2）；完整表见 §1.2。 | K3/K6：`SE_Exception`14、`BadAlloc_Exception`13、`Command_ShowMessage`9、`CAtlException`5、`task_canceled`4、`bad_alloc`2、其余各 1 |
| 3 | catch 形态（值/引用/基类/MI/catch-all/嵌套） | `[已核]` typed：**44 按值**（adjectives 0）、**3 按引用**（8）、**5 const 引用**（9）；catch-all 94 = 81（adj=0，`EHFlags=0` 帧）+ 13（adj=`0x40`=`HT_IsStdDotDot`，`EHFlags=1` 帧）。`dispCatchObj` 为 EBP 负偏移（46 个 handler 非 0；100 个为 0 = catch-all 或未使用对象）。**21 个 try 块（9 个函数）在同一 handler 数组同时有 typed + catch-all，catch-all 总在最后。** 基类 catcher、MI/虚基/非零 PMD 调整：**未发现**（见 §1.2/§1.3）。 | K3：`adjectives {0:125,64:13,9:5,8:3}`；`disp==0 {True:100,False:46}`；K4/K5；K6：65 个 CT 的 `(mdisp,pdisp,vdisp)` 全为 `(0,-1,0)` |
| 4 | 嵌套 try | `[已核]` 存在，两种形态：① try 内嵌 try（状态范围严格嵌套）：**1 个函数** `0x4ECB59`；② catch handler 内再起 try：**4 个函数**（`0x40B510`/`0x412290`/`0x429460`/`0x43E9F0`，共 15 个 handler→tryLow 写入，其中 `0x43E9F0` 12 个）。 | K3：`0x4ECB59 tries [(2,2,3,2),(0,3,4,2)]`；handler state write 列表 |
| 5 | 同帧 cleanup + catch | `[已核]` **存在**：22 个 try 函数同时有非空 UnwindMap action；其中 **14 个函数 / 16 个 try 块**在 try 状态范围 `[tryLow,tryHigh]` 内有非空 action（需在 catch 前执行清理）。原型 `eh-seh` 的「同帧 cleanup+catch 未测」在本镜像有真实样本。 | K3：`try funcs 75, with non-null unwind action 22`；`inside-try action 16 try blocks / 14 funcs`；样本 `0x50C912`、`0x50CA1F`、`0x43E9F0`、`0x4BA890` |
| 6 | rethrow | 审计给的 **42** 是**`.lst` 可见、call 点为零参数**的口径 `[已核]`。按本报告口径（展开 + COLLAPSED FUNCTION + COLLAPSED CHUNK）：零参数 call 点 **44**（**36** 个 `push 0;push 0` + 8 个 `xor reg,reg; push reg;push reg`；其中 42 个 visible、2 个 hidden：`0x50C716` 在 collapsed 函数、`0x4EFFA1` 在 collapsed CHUNK；后者的两个 push 与 call 之间还有一条 `mov [eax+0x94],ecx`）。另有 **4 个 handler 通过 `push 0;push 0; jmp <共享的 CxxThrowException call 点>`** 重抛，这 4 个 call 点同时也是 typed throw 点（**dual-use**）。按控制流计，rethrow 路径 **≥48**。 | K4/K5/K16：`rethrow 44` of 374 call sites；`literal 36 / zeroed-reg 8`；`jmp-into-shared-call 4`；`0x4EB886→0x4EB7E3` 等；`0x4EFFA1` = `CallUnexpected` chunk |
| 7 | `__CxxThrowException@8` 调用总数 | 审计 **288** = `.lst` 可见指令口径 `[已核]`；**展开+FUNCTION+CHUNK 全指令流 374**（288 visible + **86 hidden** = 85 collapsed FUNCTION + 1 collapsed CHUNK；84 typed + 2 rethrow）。hidden 86 个点全部落在 CRT/std/Concurrency 库代码里（`operator new`、`_Xlength_error`、`_Xout_of_range`、`___RTtypeid`、`___RTDynamicCast`、`FindHandler`、`__ExceptionPtr*`、`CallUnexpected` 的 chunk 等），没有业务类型；因此审计的「业务 173/246」在可见口径成立，但若把 288 当全量就不成立。 | K4/K16：`visible 288 (typed 246 + rethrow 42)`；`hidden 86 (typed 84 + rethrow 2)`；`hidden_func 85 + hidden_chunk 1`；`total 374 (typed 330 + rethrow 44)` |
| 8 | `__CxxFrameHandler3` / `__EH_prolog3` / `__unwindfunclet$` / `__catch$` 存在性 | `[已核]` `___CxxFrameHandler3` 存在（`0x4E7094`，544 个 `mov eax,FuncInfo; jmp` stub）；`__EH_prolog3`/`_catch`/`_GS`/`_catch_GS` 都存在（`0x4EFA56/89/ABF/AF5`），`__EH_epilog3` 也存在（`0x4EFB2E`）；`__unwindfunclet$`/`__unwind$` **0**；**`__catch$` 名称出现 20 次**（全在 `.data` 的 HandlerType 操作数，属于 `EHFlags=1` 的 pro3 帧；`.lst` 因这些函数 collapsed 没有 `.text` 标签行）。审计的「`__catch$` 0 次」**与语料不符**。 | K12：`__catch$` 20、`__unwindfunclet$`/`__unwind$` 0；K12 数据符号 |
| 9 | `nIPMapEntries=0` 状态槽机制 | `[已核]` 544/544 `nIP=0`，且 `pIPToStateMap=0`、`pESTypeList=0`；x86 的 IP map 在公开 `ehdata.h` 中是 NYI。状态槽在 **`[ebp-4]`**：707/707 标准 prologue 在 100 字节内出现 `lea eax,[ebp-0xC]; mov fs:0`，`__EH_prolog3` 也无条件写 `[ebp-4]`；817 函数中 **816** 有 `[ebp-4]` 写入，75/75 try 函数有写入；全部 `[ebp-4]` 读取为 0 次（guest 代码只写不读，状态由 guest `__CxxFrameHandler3` 读）。状态写入 **2853** 条，其中**立即数 2279 / 寄存器·其他 574**。 | K7/K9：`707 bad=0`；`816/817`、`75/75`；`writes 2853/imm 2279/reg 574`；K9 `reads 0` |
| 10 | 共享 FuncInfo/chunk 按父函数生成 | `[已核]` 817 函数→544 FI；**94 个 FI 被 367 个函数共享**（最多 21 个函数/FI），450 个 FI 仅 1 函数；544 个 handler stub 与 FI 1:1。样本 `FI 0x54ae0c` 13 个父函数、`FI 0x54b59c`/stub `0x51A5C8` 21 个父函数；共享 cleanup action `0x519ba0`（`mov ecx,[ebp-var_10]; jmp sub_4BC350`）被 13 个父函数共享。必须按父函数生成各自的帧/guard/handler。 | K2/K3/K12：`94 shared FIs / 367 funcs / max 21`；`.lst` `ADDITIONAL PARENT FUNCTION` 列表与之一致 |
| 11 | 异常对象析构 / catch 按值析构 | `[已核]` ThrowInfo 第 2 个指针 `pmfnUnwind`：35 个 TI 中 **26** 个非空且非 `nullsub_1`（业务 7 类为 `nullsub_1`，`CAtlException`/`PAD` 为 0）；`__DestructExceptionObject` 在 `0x4EFE59` 读 `pThrowInfo+4` 并以 `pExceptionObject` 调它。catch 按值的样本：`0x50C9DD`/`0x50CB3E`（`catch(std::bad_alloc)` by value）在 handler 出口对 `dispCatchObj`（`ebp-0x28`/`ebp-0x34`）调用 `std::exception::~exception`（`0x4E88A2`）。CTA 的 `copyFunction` 非空 55/65；缺失的 10 个是 7 个业务类型 + `CAtlException` + `PAD`×2。 | K6/K12：`TIs with destructor 26`；`copyfn non-null 55/65`；`0x50C9DD` disasm |
| 12 | `throw` 非类类型 | `[已核]` **19** 个 `__TI2PAD` 字符串字面量 throw（CTA 为 `.PAD`/`.PAX`，各 4 字节，CT properties=1）；样本 `0x4BD180` 内 `0x4BD19A mov [ebp+pExceptionObject], offset aOutOfRangeMode...` → `0x4BD1A1 call`。没有 handler 捕获指针/非类类型（typed handler 全是 `.?AV...` 类名）。 | K4/K6：`__TI2PAD 19`；`PAD/PAX size=4 properties=1` |
| 13 | 与现有仓库实现/评估对照 | `[已核]` 现有 `apps/emulator-lift` **执行 guest 的 C++ EH 代码**（`_CxxThrowException`/`___CxxFrameHandler3`/`CallCatchBlock` 等），宿主只做 `RaiseException`/`RtlUnwind` 两个 OS 原语、**不解析** FuncInfo/TryBlockMap/HandlerType；旧 `docs/03-emulator/aot-function-abi-design.md` 明确把「运行期解析 FuncInfo/TryBlockMap/HandlerType」列为非目标。旧事实不是新方案前提：新方案是**翻译期**读元数据 + 宿主 C++ EH。 | §1.6：`src/core/seh.h` 头注；`aot-function-abi-design.md` §6.4/§10 |
| 14 | AGERC 是否影响 AGE 的 EH 结论 | `[已核]` 不影响本次 AGE 计数：AGE 的 544 个 FuncInfo 全在 AGE 自己的 `.data`，817 个 EH 函数在 AGE `.text`；AGE 没有静态导入 AGERC（`.idata`/`.edata` 无 AGERC 名字），而是在 `0x48E74B call LoadLibraryA` 动态装载 `"AGERC.DLL"`；AGERC 自己的 EH（含 `__except_handler4`）是另一个模块，未纳入本清点。AGERC 语义按审计 §5.1 延后。 | K14：`AGERC` 10 处 AGE `.lst` 提及、`LoadLibraryA@0x48E74B`；AGERC 自身扫描见 §1.6 |
| 15 | host C++ 映射边界（win64 vs macOS arm64） | `[推断]` 语言级 try/catch、RAII 清理、rethrow、嵌套 try 在两个宿主都可表达；**不能直接表达**的部分是 guest 的「状态→区域」映射、按 guest TypeDescriptor/CTA 的匹配、异常对象 copy/dtor、`HT_IsStdDotDot` 与 `/EHs` vs `/EHa` 语义、共享 call 点的 typed/rethrow 分路径。两个宿主 ABI 差异最大的点见 §1.5；本 slice **未做任何宿主构建/运行实验**。 | §1.5；K13 只做静态可达性下界；未构建 |
| 16 | CHUNK 修正发现的其它 EH 相关调用（跨 slice 提醒） | `[已核]` 除了 1 个 chunk-only `_CxxThrowException`，chunk-only 还有 78 个 `___CxxFrameHandler3` handler stub；另有 **`__SEH_prolog4` 38 个调用 / `__SEH_epilog4` 36 个调用**（其中 2 个 epilog 在 chunk：`0x4E9B6F`、`0x4F3EBC`），`__except1` 5 / `__except2` 1 个调用；`__SEH_prolog4` 硬编码 handler `0x4F1290`（IDA `SEH_505240`）。这些是 **SEH4 帧机制**，不是 `__CxxFrameHandler3` C++ EH；不改本 slice 的 C++ EH 计数/模式，但审计 §2.3「AGE 无 C 风格 SEH frame」需由 SEH bridge slice 复核。 | K16 |

---

## 1. 逐项核实

### 1.1 独立复核 EH 清点（命令 K1/K2/K3）

**结论**：除第 6/7/8 行（rethrow 路径、`__CxxThrowException` 总数、`__catch$` 名称）外，审计 §2.2 的计数与我的独立复核一致。EH 元数据/函数清点按 **PE 字节**重新解析；调用统计按上面的「展开+FUNCTION+CHUNK」口径（`.lst` 可见子集单独标 `visible`），因此能排除 `.lst` 的 collapsed FUNCTION 与 collapsed CHUNK 缺口。

#### K1：`python3 .tmp/redesign-verify/eh-patterns/ehmeta.py`（输出 `ehmeta.out`）

```
FI 544
maxState hist [(1,228),(2,150),(3,56),(4,33),(5,15),(7,12),(6,11),(8,4),(12,4),(13,4),...]
nTry hist   Counter({0:469, 1:66, 2:6, 3:2, 24:1})
nip         Counter({0:544})
EHFlags     Counter({0:362, 1:182})
pESTypeList nonzero Counter({False: 544})
pIPToStateMap nonzero Counter({False: 544}) magic Counter({429065506: 544})
nTry>0      75
TryBlockMap entries 108
HandlerTypes 146
```

`EHFlags` 仅在 0/1；FuncInfo 首 dword 全部是 `0x19930522`（top 3 bit 的 bbtFlags=0）；`pESTypeList=0` 全部（K1 输出 `pESTypeList nonzero Counter({False: 544})`）。`nTry>0` 的 FuncInfo 恰为 75 个；`nTry` 分布显示只有 `0x43E9F0` 有 24 个 try 块。

#### K2：`python3 .tmp/redesign-verify/eh-patterns/ehscan.py`（输出 `ehscan.out`）

```
procs 3810 collapsed 1397 chunks 122 starts 5207
jmp handler3 544 with FI mov 544 distinct FI 544
std prologues 707 distinct funcs 707
prolog3 calls 110 distinct funcs 110
pro3 target Counter({'0x4efa56':95,'0x4efa89':11,'0x4efabf':3,'0x4efaf5':1})
EH functions 817
kinds Counter({'std':707,'pro3':110})
distinct FI 544
```

- 544 个 `jmp ___CxxFrameHandler3` 全部能找到紧邻的 `mov eax, <FuncInfo>`；544 个 stub 与 544 个 FI 一一对应（K2 脚本内 `stub->FI 1:1` 检查；见 §1.4）。
- 707 标准 prologue 中 2 个位于 adjustor thunk 前缀之后（`0x4D6E93`/`0x4D7013`，各自仍是同一函数的入口体），按函数计数仍 707；不影响 817。
- `.lst` **可见**的 `jmp ___CxxFrameHandler3` 只有 466 行（`grep -c`），差 78 行是 **collapsed CHUNK** 里的 stub（`0x51A5DE` 等 78 个；`.lst` 没有这些 CHUNK 的指令行）。总 544 = 466 可见 + 78 chunk；审计主表的 544 正确。`__EH_prolog3` 同理：`0x4EFA56` 等 4 个调用可见，其余 106 个在 collapsed FUNCTION 解码里（无 chunk-only），总计 110。

#### K3/K4：函数级分类

`structure.py`（K3，输出 `structure.out`）给出：

```
817 EH functions category: {'cleanup-only': 742, 'catchall-only': 55, 'typed': 20}
```

与审计的 742/55/20 一致。20 个 typed 函数中业务 9、ATL/Concurrency 9、std 2（明细见 §1.2）。`75` 个 try 函数 = 63 个 `std`（EHFlags=0）+ 12 个 `pro3`（EHFlags=1）。注意：**所有 `EHFlags=1` 的 try 函数都是 `__EH_prolog3*`**；`EHFlags=1` 还有 199 个标准 prologue 的 cleanup-only 函数（合计 309 函数 / 182 FI）。

审计差异集中在：

- **`__CxxThrowException@8` 调用**：审计 288；本 slice 口径（`.lst` + `COLLAPSED FUNCTION` + `COLLAPSED CHUNK`，见开头「指令流口径」）为 **374**。可见 288 = 246 typed + 42 rethrow；hidden 86 = 84 typed + 2 rethrow（hidden_func 85 + hidden_chunk 1）。hidden 的 TI 全是 CRT/std/Concurrency 库类型（`scheduler_resource_allocation_error` 31、`invalid_argument` 18、`bad_alloc` 8、`task_canceled` 4、`missing_wait` 2、`bad_exception` 2、其余 1/2 若干）；2 个 hidden rethrow 是 `0x50C716`（`_Resetp`，collapsed 函数）与 **`0x4EFFA1`（`CallUnexpected` 的 COLLAPSED CHUNK，`0x4EFF8F..0x4EFFA5`）**。完整 **hidden 86 列表**见 `thrown.out` 末尾；`K4`。上一版 373 漏掉 `0x4EFFA1` 的原因：`ehscan.py` 的 collapsed 正则只匹配 `COLLAPSED FUNCTION`、未匹配 `COLLAPSED CHUNK`；并且旧 rethrow 判据要求 call 前最后两条指令都是 push，而该点两条 `push 0` 与 `call` 之间夹着 `mov [eax+0x94],ecx`。两处都已修。
- **rethrow**：审计 42（`visible` 零参数 call 点，与本 slice 可见子集一致）；本 slice 零参数 call 点 **44**（42 visible + 2 hidden：`0x50C716` + `0x4EFFA1`），另有 4 个 `jmp` 重抛路径（见 §1.2），按控制流 **≥48**。
- **`__catch$` 名称**：审计 0；本 slice 20（见 §1.2/§1.6）。

`__CxxThrowException` 的全量分类（K4）：

```
lst instrs 299228 collapsed decoded 60573 total 359801 collapsed_funcs 1397 chunks 122
calls to CxxThrowException (decoded stream) 374 visible(.lst instrs) 288 hidden(function_decode+chunk_decode) 86 hidden_func 85 hidden_chunk 1
visible: typed=246 rethrow=42 unknown=0
hidden:  typed=84  rethrow=2  unknown=0
hidden_func: typed=84 rethrow=1 unknown=0
hidden_chunk: typed=0 rethrow=1 unknown=0
```

可见 typed 的 TI 计数（与审计逐项一致）：

```
72 Command_ShowMessage_Exception
48 Draw_ReadBMP_Exception
19 __TI2PAD
17 Command_Type_Exception
15 invalid_argument
13 Command_Exit_Exception
 9 invalid_operation
 4 bad_target
 4 scheduler_resource_allocation_error
 3 invalid_link_target
 2 Generic_Exception
 2 message_not_found
 1 SE_Exception
 1 BadAlloc_Exception
 1 CAtlException
 1 LDString
 1 nested_scheduler_missing_detach
33 bad_alloc
42 rethrow
```

hidden 84 typed 的类型见 `thrown.out`；没有业务类型，均为 `std`/`Concurrency`/`operator new`/`_Xlength_error`/`_Xout_of_range`/`___RTtypeid`/`___RTDynamicCast`/`FindHandler`/`__ExceptionPtr*` 等库函数；2 个 hidden rethrow 见上（`0x50C716`、`0x4EFFA1`）。

---

### 1.2 模式清单（重点）

#### 1.2.1 typed catch 的 11 种类型 → 函数/EA（K3/K6）

完整读数（handler EA 是 `HandlerType.addressOfHandler`；disp 为 `dispCatchObj`，负数为 EBP 偏移；adj 是 `HandlerType.adjectives`）：

```
.?AVSE_Exception@@                       n=14  functions 0x412290,0x429460,0x43e9f0
   0x412290 handler 0x413628 disp -1872 adj0
   0x429460 handler 0x42966a disp -848  adj0
   0x43e9f0 handlers 0x43eb7a,-848; 0x43f0e7,-1676; 0x43f2a9,-7472; 0x43f46b,-2504;
                        0x43f62d,-4160; 0x43f7ef,-6644; 0x43f9b1,-8300; 0x43fb73,-9956;
                        0x43fd35,-5816; 0x43ff24,-4988; 0x4400e6,-3332; 0x4402a8,-9128  (adj0)
.?AVBadAlloc_Exception@@                 n=13  functions 0x412290,0x43e9f0
   0x412290 handler 0x4137d6 disp -2128; 0x43e9f0 12 个 handler: 0x43ecb3/-10200,
   0x43f220/-10236, 0x43f3e2/-10244, 0x43f5a4/-10208, 0x43f766/-10240,
   0x43f928/-10216, 0x43faea/-10232, 0x43fcac/-10224, 0x43fe6e/-10204,
   0x44005d/-10212, 0x44021f/-10220, 0x4403e1/-10228  (adj0)
.?AVCommand_ShowMessage_Exception@@      n= 9  functions 0x40ed40,0x410160,0x412290,0x48db80,0x4b5090,0x4bc120
   handler EAs: 0x40f6ff; 0x410cf5,0x411323,0x411464; 0x413568; 0x48dc78,0x48dd40;
                0x4b512d; 0x4bc226  (adj0)
.?AVCAtlException@ATL@@                  n= 5  functions 0x47cd20,0x47ce00,0x47ecb0,0x47eea0,0x485ba0
   0x47cdc7/-24 adj8; 0x47cf30/-24 adj8; 0x47ee5b/-44 adj8; 0x47f053/0 adj0; 0x485ce0/0 adj0
.?AVtask_canceled@details@Concurrency@@  n= 4  functions 0x4eb88b,0x4ec964,0x4ecb59
   0x4ebad0,0x4ec9da,0x4ecc69,0x4ecce7  全部 disp0 adj9
.?AVbad_alloc@std@@                      n= 2  functions 0x50c912,0x50ca1f
   0x50c9dd/-40 adj0; 0x50cb3e/-52 adj0
Command_Exit_Exception                   n=1  0x412290 handler 0x413551/-2124 adj0
Command_Type_Exception                   n=1  0x412290 handler 0x4135c1/-2068 adj0
Draw_ReadBMP_Exception                   n=1  0x429460 handler 0x429604/-868  adj0
Generic_Exception                        n=1  0x441410 handler 0x441d7a/-136  adj0
scheduler_resource_allocation_error      n=1  0x512454 handler 0x5125e6/-28   adj9
```

函数归类（K3）：业务 typed 函数 = `0x40ed40,0x410160,0x412290,0x429460,0x43e9f0,0x441410,0x48db80,0x4b5090,0x4bc120`（9）；ATL/Concurrency = `0x47cd20,0x47ce00,0x47ecb0,0x47eea0,0x485ba0,0x4eb88b,0x4ec964,0x4ecb59,0x512454`（9）；std = `0x50c912,0x50ca1f`（2）。与审计的 9/9/2 一致。

#### 1.2.2 catch 形态（按值/按引用、const、dispCatchObj、基类、MI）

- **`HandlerType.adjectives`**：观测到 `{0:125, 64:13, 9:5, 8:3}`（K3）。按公开 `ehdata.h` 定义（`HT_IsConst=0x1`、`HT_IsVolatile=0x2`、`HT_IsUnaligned=0x4`、`HT_IsReference=0x8`、`HT_IsResumable=0x10`、`HT_IsStdDotDot=0x40`、`HT_IsBadAllocCompat=0x80`）：
  - typed catch 中：**44 个按值**（adj=0）；**3 个按引用**（adj=8：`CAtlException` 的 3 个 handler）；**5 个 const 引用**（adj=9：`task_canceled` 4 + `scheduler_resource_allocation_error` 1）。没有 `const` 按值（adj=1）、volatile、指针 catch（typed handler 的 pType 全是 `.?AV...` 类名；无 `.PAD`/`.PAX` handler）。
  - catch-all 中：**81 个 adj=0** 且全部在 `EHFlags=0` 帧；**13 个 adj=0x40** 且全部在 `EHFlags=1` 帧（且全部是 pro3 函数）。这个位正是 `HT_IsStdDotDot`（「std C++ catch(...)，只捕获 C++ 异常」），与 /EHs 语义交叉支持；位语义来自公开头 + 审计附件的 /EH 口径，本 slice 只独立核对了 **数据分布** 和 `EHFlags` 位测试指令（见 1.2.7）。
- **按引用** 的代码证据：`CAtlException` handler `0x47CDC7` 读 `mov ecx,[ebp-18h]; mov edx,[ecx]`（`disp=-24` = 指针槽，先取指针再访问对象）；`task_canceled`/`scheduler` 的 adj=9 handler 有的未使用对象（disp=0），`scheduler` handler `0x5125E6` 读 `[ebp-1Ch]` 作为 this 指向对象。
- **按值** 的代码证据：`Command_ShowMessage_Exception` handler `0x413568` 的 `disp=-2088=-0x828`，直接读 `[ebp-0x828]`/`[ebp-0x824]` 两个对象字段；`bad_alloc` handler `0x50C9DD` 对 `[ebp-0x28]`（dispCatchObj）执行析构（见 1.2.5）。
- **`dispCatchObj`**：100/146 为 0（全部 catch-all + 6 个 typed：`CAtlException` 2 个 adj=0、`task_canceled` 4 个）；46/146 非 0（typed 对象槽）。这不是 MI adjustor：adjustor 在 CatchableType 的 `mdisp/pdisp/vdisp`，本镜像 65 个 CT 全为 `(0,-1,0)`（K6）。
- **基类 / 多继承 / 虚基**：`ThrowInfo::pCatchableTypeArray` 有 27 个 TI 含 >1 个 CT（2 项或 3 项）；基类 CT 类型为 `.?AVexception@std@@`、`.?AVlogic_error@std@@`、`.?AVLDObject@live2d@@`、`.PAX`（K3/K6）。**没有一个 handler 的 pType 等于任何非 primary CT 类型**；因此本镜像没有实际执行基类 catch 的 handler。所有 CT 的 `mdisp=0, pdisp=-1, vdisp=0`，CT properties 只有 0（63 个）与 1（2 个 `.PAD`/`.PAX` 简单类型），没有任何 `CT_HasVirtualBase(0x4)`/`CT_ByReferenceOnly(0x2)` 位；**未发现 MI/虚基调整器样本**。`0x4BD180` 的 `__TI2PAD` 是唯一带基类项的非类类型（`.PAD` primary、`.PAX` 基/可转换项），但无 handler 捕获它。
- **catch-all + typed 组合**：21 个 try 块（9 个函数）在同一 handler 数组里同时有 typed 与 catch-all；**全部 catch-all 都在数组最后**（K3）。函数：`0x429460,0x43e9f0,0x441410,0x4eb88b,0x4ec964,0x4ecb59,0x50c912,0x50ca1f,0x512454`。

#### 1.2.3 嵌套 try（K3）

- **try 内嵌 try（状态范围严格包含）**：1 个函数 `0x4ECB59`（`_UnstructuredChoreWrapper`）：`[(2,2,3,2),(0,3,4,2)]` —— try `[2,2]` 落在 `[0,3]` 内。`0x4ECB59` 同时是 4 个有 `inside-try` cleanup action 的函数之一（见 1.2.4）。
- **catch handler 内再起 try**：4 个函数（`0x40B510`、`0x412290`、`0x429460`、`0x43E9F0`），共 **15** 个 handler→tryLow 写入：`0x40B599→2`、`0x413628→2`、`0x42966a→2`、`0x43E9F0` 的 12 个 handler（`0x4402a8→3`、`0x4400e6→7`、`0x43eb7a→11`、`0x43ff24→15`、`0x43fd35→19`、`0x43fb73→24`、`0x43f9b1→28`、`0x43f7ef→32`、`0x43f62d→36`、`0x43f46b→40`、`0x43f2a9→45`、`0x43f0e7→49`）。这些 handler 的 tryLow 都等于同一 FI 里另一 try 块的 `tryLow`；`0x43E9F0` 的 24 个 try 块呈「外 try → catch 里 inner try」的链式模式。

#### 1.2.4 同帧 cleanup + catch（K3/K10）

- 75 个 try 函数中 **22 个函数**同时有非空 UnwindMap action（`toState/action`）：`0x40aae0,0x40c910,0x40c9f0,0x40e740,0x40ed40,0x42ab70,0x43e9f0,0x441410,0x45d400,0x45d4e0,0x47aaf0,0x47e500,0x47ecb0,0x47eea0,0x485ba0,0x48a520,0x4aa490,0x4aa570,0x4ba890,0x4ecb59,0x50c912,0x50ca1f`。
- **try 状态范围内有 cleanup action**：16 个 try 块 / 14 个函数（动作状态列表见 `structure.out`）：`0x40aae0`（states 2,3）、`0x40e740`（1）、`0x42ab70`（1,2）、`0x43e9f0`（1/22/43 等）、`0x441410`（1）、`0x45d400`（1）、`0x45d4e0`（1,2）、`0x47e500`（1,2）、`0x47ecb0`（1,2）、`0x485ba0`（1,2）、`0x48a520`（1）、`0x4ecb59`（1）、`0x50c912`（2）、`0x50ca1f`（2,3,4）。
- 因此「同帧 cleanup+catch」不是待核假说：**存在**，并且存在「异常在 try 内被本帧 catch、但先把 try 内的对象 cleanup」的组合（例如 `0x50C912`：try `[1,2]`、catchHigh 4，state 2 的 action `0x51bd82` 在 catch 前要执行；同函数还有 `catch(std::bad_alloc)`，见 1.2.5）。
- `_WinMain@16`（`0x4BA890`，FI `0x54ab0c`）是「同帧 cleanup+catch」但 try 是 state 4、catchHigh 5，4 个 cleanup action 在 state 0..3（不在 try 范围内）；这对应原型切片里没有覆盖的「函数级 guard 只能覆盖异常离开本帧」的情况。

#### 1.2.5 异常对象析构 / catch 按值析构（K6/K12）

- **异常对象析构**：`ThrowInfo` 结构 16 字节为 `{attributes, pmfnUnwind, pForwardCompat, pCatchableTypeArray}`（本次按字节解析，与公开头一致；`pForwardCompat` 全 0）。`pmfnUnwind`：35 TI 中 **26** 个非 0 且非 `nullsub_1`（16×`0x4EC47C` 是跳 `std::exception::~exception` 的 thunk、4×`0x47FF80`、2×`0x4E88A2`、`0x4049C0`、`0x47F8E0`、`0x4BF060`、`0x4EFC58`）；7 个业务 TI 为 `nullsub_1`（`0x404CA0`），`CAtlException`/`PAD` 为 0。`___DestructExceptionObject`（`0x4EFE59`）的字节代码读 `pThrowInfo+4`，若非空就以 `pExceptionObject` 调用它（disassembly：`mov eax,[ecx+0x1c]; mov eax,[eax+4]; ... push eax; push [ecx+0x18]`）。
- **catch 按值析构的真实样本**：`0x50C912` `__ExceptionPtr::_CurrentException` 的 `catch(std::bad_alloc)` handler `0x50C9DD`：`lea ecx,[ebp-0x28]`（`dispCatchObj=-40`）→ `mov [ebp-0x28], 0x51DD7C`（`.data:??_7bad_alloc@std@@6B@`）→ `call 0x4E88A2`（`std::exception::~exception`）。同型样本 `0x50CB3E`（`0x50CA1F`）对 `ebp-0x34` 做同样序列。`0x50C9DD`/`0x50CB3E` 的 handler 代码里先调用 `__ExceptionPtr::_BadAllocException`（`0x50C8BC`）并设置状态，然后析构 catch 对象、返回 continuation。
- **copyFunction**：65 个 CT 中 55 个非空、10 个为 0（7 个业务类型 + `CAtlException` + `.PAD`/`.PAX`）；`__BuildCatchObject`/`__BuildCatchObjectHelper`（`0x4F02C2`/`0x4F0143`）存在。原型 `eh-seh` 的 `materialize_catch` 只用 memcpy；因此对 `bad_alloc`（`copyFunction=0x407D70`）等 55 个 CT 的按值 catch，memcpy 版本不足以代表 guest 语义（本次未实现/实验，标 `[待核]` 对原型的影响）。
- **注意** 这里有两层析构：① 异常对象自身（throw 时/处理完成后由 `__DestructExceptionObject` 用 `ThrowInfo.pmfnUnwind` 调用）；② catch 按值副本（由 handler 自己的析构序列调用）。二者不可混同。

#### 1.2.6 `throw` 非类类型（K4/K6/K12）

- `__TI2PAD` 共 19 个可见 throw 点，分布在 12 个函数：`0x4BD180,0x4BD3E0,0x4BD6F0,0x4BD770,0x4BDB40,0x4C7220,0x4C7870,0x4C8940,0x4CAB10,0x4CAD50,0x4CDB40,0x4CEE70`（`thrown.out` 的 `TI2PAD sites`）。
- 样本 `0x4BD180`：`0x4BD191 push offset __TI2PAD`；`0x4BD196 lea eax,[ebp+pExceptionObject]`；`0x4BD19A mov [ebp+pExceptionObject], offset aOutOfRangeMode`（字符串字面量）；`0x4BD1A1 call __CxxThrowException@8`。所以 threw 的是 4 字节 `char const*`（字符串字面量），不是类对象。
- CTA：`__TI2PAD` 有 2 个 CT：`.PAD`、`.PAX`，各 `size=4`、`properties=1`（`CT_IsSimpleType`）、`copyFunction=0`；无 handler 捕获两者（typed handler 全是类；见 1.2.2）。这是「基类/可转换类型项」在非类 throw 上的唯一出现。

#### 1.2.7 `EHFlags` / HandlerType flags / 运行时符号

- **FuncInfo 结构（36 字节）**：`magicNumber:29 + bbtFlags:3`、`maxState`、`pUnwindMap`、`nTryBlocks`、`pTryBlockMap`、`nIPMapEntries`、`pIPToStateMap`、`pESTypeList`、`EHFlags`。本次 544 个 FI 的 magic 都恰为 `0x19930522`（bbtFlags=0）、`pESTypeList=0`、`nIPMapEntries=0`；`EHFlags` 仅 0/1（FI 362/182；函数 508/309，flags=1 含全部 110 pro3 + 199 std）。
- **`EHFlags` bit0**：指令 `0x4F089C test byte ptr [eax+0x20], 1; jne ...` 位于 `__InternalCxxFrameHandler`（disassembly 直接读到；`eax` 为 FuncInfo 指针，`+0x20` 正是 `EHFlags` 偏移）；即该位参与 foreign-exception 路径的门控。其「/EHs」解释来自公开 `/EH` 文档和 seh-bridge slice 的取证；本 slice 的**数据关联**独立支持它：所有 13 个 `adj=0x40`（`HT_IsStdDotDot`）的 catch-all 都落在 `EHFlags=1` 帧，所有 81 个 `adj=0` catch-all 都在 `EHFlags=0` 帧；且 `EHFlags=1` 的 try 函数全为 pro3。
- **HandlerType（16 字节）**：`{adjectives, pType, dispCatchObj, addressOfHandler}`。观测到的 adjectives 只有 0/8/9/64（见 1.2.2）；没有其他位。`pType=0` = catch-all；typed pType 全指向 `??_R0...` TypeDescriptor，名称见 1.2.1。
- **TryBlockMapEntry（20 字节）**：`{tryLow,tryHigh,catchHigh,nCatches,pHandlerArray}`；**没有独立 flags 字段**。`UnwindMapEntry`（8 字节）`{toState,action}`，**没有 flags**。`maxState` = UnwindMap 表项数（按 `maxState` 个条目读；所有读取未越界）。
- **ThrowInfo/CTA/CT**：ThrowInfo 16 字节、CTA `{n, ptr...}`、CT 28 字节（`properties,pType,mdisp,pdisp,vdisp,sizeOrCopyOffset,copyFunction`）。35 TI、65 CT、CTA 计数 `{1:8,2:24,3:3}`；`TI.attributes` 全 0；`CT.properties` `{0:63,1:2}`；`(mdisp,pdisp,vdisp)` 全部 `(0,-1,0)`。
- **运行时符号**：
  - `___CxxFrameHandler3` = `0x4E7094`（collapsed，`0x36` 字节）；544 个 `mov eax,<FI>; jmp` stub。
  - `_CxxThrowException` = `0x4E8A6E`（collapsed，`0x4C` 字节）；374 个直接 `call` 指令（K4；288 visible + 85 collapsed FUNCTION + 1 collapsed CHUNK `0x4EFFA1`）。
  - `__EH_prolog3` = `0x4EFA56`、`_catch` = `0x4EFA89`、`_GS` = `0x4EFABF`、`_catch_GS` = `0x4EFAF5`、`__EH_epilog3` = `0x4EFB2E`；对应 110/95/11/3/1 的使用数。
  - `__DestructExceptionObject` = `0x4EFE59`；`__BuildCatchObject` = `0x4F02C2`、`__BuildCatchObjectHelper` = `0x4F0143`；`CatchIt` = `0x4F0354`；`CallCatchBlock` = `0x4EFFA7`；`FindHandler` = `0x4F063D` 附近（入口 `0x4F05xx`，未逐一列）。
  - `__catch$`：**20** 处（K12），全在 `.data` 的 `HandlerType.addressOfHandler` 操作数中；它们对应 12 个 pro3 函数/20 个 handler（`_Schedule`、`_RunAndWait`、`_StructuredChoreWrapper`、`_UnstructuredChoreWrapper`、`CallUnexpected`、`SchedulerPolicy::_Initialize`、`__ExceptionPtr::_CallCopyCtor`、`_Resetp` ×2、`__ExceptionPtr::_CurrentException`、`_CopyException`、`PrimaryInvocation` 等）；`.text` 侧这些函数/ handler chunk 是 COLLAPSED，所以 `.lst` 没有对应的 `.text:` 标签行。`__unwindfunclet$`/`__unwind$` 符号确实 0；但 IDA 以 `; __unwind {` 注释标出 1195 个 chunk（另有 1682 条 `cleanup()` 注释）——这些是 IDA 派生注释，不是编译器符号或元数据。
  - `_except_handler3/4` **0** 名称；`; __try` **0**；`; __finally` **0**；`__except1`/`__except2` 函数存在（`0x505AF0`/`0x505BBA`）。但 **`__SEH_prolog4`/`__SEH_epilog4` 辅助存在且被 CRT 函数使用**（K16：`__SEH_prolog4` 38 个调用、`__SEH_epilog4` 36 个调用，其中 2 个 epilog 在 chunk；`__except1` 5 / `__except2` 1 个调用；handler `0x4F1290`），所以「AGE 无 C 风格 SEH 帧」不能由 `_except_handler3/4` 名称 0 推出，需 SEH bridge slice 复核；它不属于本 slice 的 C++ EH 计数/模式。

---

### 1.3 原型未验证语义：是否有实际样本

> 原型 `eh-seh/REPORT.md` §6 的未验证项（同帧 cleanup+catch、基类/MI、rethrow、异常对象析构、按值/按引用/const/volatile、catch 对象大小、完整 catch 匹配）逐项对照。可达性只给**静态直接调用下界**（K13；`allins` 含 collapsed 解码）；间接调用/取址/collapsed 调用者未计入，所以「0 个直接调用方」不等于不可达。

| 原型未验证语义 | 本镜像样本（EA / 函数） | 静态可达性（K13） | 判定 |
|---|---|---|---|
| 基类 CTA / MI / 虚基 catch | **无 handler 捕获基类或指针**；`ThrowInfo` CTA 的基类项存在（27 个 TI 有 2–3 个 CT）：`std::exception`、`std::logic_error`、`LDObject`、`.PAX`。全部 CT `(mdisp,pdisp,vdisp)=(0,-1,0)`，无 `CT_HasVirtualBase`。 | 所有 146 个 HandlerType 都枚举；typed 的 11 个类型均不是 base CT 类型。无样本可给可达性。 | `[已核]` 语料**无**基类/MI catch 样本（handler 侧完整枚举）；CTA 结构支持基类项但本镜像未用。MI/virtual-base 调整器 **未发现** |
| rethrow | 44 个零参数 call 点 + 4 个 jmp 重抛（见 1.2.2 下方/rethrow 段；样本 `0x40B654`，`sub_40B510` 的 `catch(...)` handler `0x40B62B`（owned by `0x40B5A2` / try state 2）里 `push 0;push 0;call`；`0x4EB879` `_Schedule` 的 catch-all `push 0;push 0;jmp 0x4EB7E3`） | `sub_40B510` 直接调用方 6 个；`sub_441410` 8 个；`_Schedule`/`_Resetp`/`SchedulerPolicy::_Initialize`/`UMSFreeVirtualProcessorRoot::PrimaryInvocation` 的直接调用方 0/2/1/0；4 个 jmp 路径全在 collapsed 函数里（`0x4EB886`/`0x509B8B`/`0x50C79B`/`0x512608`）。 | `[已核]` 有真实样本；审计 42 只是 visible zero-arg call 点；另有 chunk `0x4EFFA1`；完整形态见 1.2.2 重抛段 |
| 异常对象析构 | `ThrowInfo.pmfnUnwind` 非空 26/35；样本 `__TI2?AVbad_alloc` pfn=`0x4049C0`；`__TI2?AVtask_canceled` pfn=`0x4EC47C`（jmp `0x4E88A2`）；`__DestructExceptionObject`@`0x4EFE59`。业务 7 个 pfn=`nullsub_1`，`CAtlException`/`PAD` pfn=0。 | `bad_alloc` 的 throw 点包括 `operator new` `0x4E7D87`（hidden）、`0x4EA853` 等；`operator new`/`std` 的调用图未向上展开到 `_WinMain`（`0x4E7D87` 直接调用方 0，hidden；可能间接）。 | `[已核]` 样本存在；`[推断]` 只在分配失败/库异常路径触发；正常游玩可达性未证 |
| catch 按值析构 | `0x50C9DD`/`0x50CB3E`（`std::bad_alloc` by value）；`0x50C9DD` 对 dispCatchObj 调 `0x4E88A2`；`copyFunction` 非空 55/65。 | `0x50C912` 直接调用方 1（`__ExceptionPtrCurrentException`）；`0x50CA1F` 直接调用方 1（`_InitBadAllocException`）；`__ExceptionPtrCurrentException` 再被 `unknown_libname_17` 调用，未见业务调用方（`[推断]` 属于 exception_ptr 库内部）。 | `[已核]` 样本存在；`[推断]` 业务正常路径可达性不足；原型 memcpy 未覆盖 copyFunction |
| 同帧 cleanup+catch | 22 个函数有非空 Unwind action；14 个函数/16 个 try 块在 try 状态范围有 action；样本 `0x50C912`、`0x50CA1F`、`0x43E9F0`、`0x4BA890`、`0x4ecb59`。 | `0x50C912` 1；`0x50CA1F` 1；`0x43E9F0` 3；`_WinMain` 1；`0x4ECB59` 0。 | `[已核]` 有真实样本；`0x50C912` 是「try 内 action 后进 bad_alloc catch」的直接样本 |
| 嵌套 try | `0x4ECB59`（try 内嵌 try）；`0x40B510`/`0x412290`/`0x429460`/`0x43E9F0`（catch 内 try）。 | 直接调用方：`0x4ECB59` 0（可能函数指针/间接）；`0x40B510` 6；`0x412290` 1（`_WinMain`）；`0x429460` 0；`0x43E9F0` 3。 | `[已核]` 两种形态都存在 |
| catch(...) 同时带 typed handler | 21 try 块/9 函数；样本 `0x441410`（`Generic_Exception` + catch-all）、`0x429460`（Draw/SE/catch-all）、`0x50C912`（`bad_alloc` + catch-all）、`0x43E9F0`（SE/BadAlloc + catch-all 多组） | `0x441410` 8；`0x429460` 0；`0x50C912` 1；`0x43E9F0` 3。 | `[已核]` 存在；catch-all 总在最后 |
| `throw` 非类类型 | 19 个 `__TI2PAD`；样本 `0x4BD19A` 字符串字面量；CTA `.PAD`/`.PAX`。 | 12 个抛点函数直接调用方：`0x4BD3E0` 2、`0x4C7220` 14、`0x4C7870` 2、`0x4C8940` 1、`0x4CAB10` 4、`0x4CAD50` 4，其余 0；`0x4BD180` 有 2 个 vtable 取址（`??_7Live2DModelD3D`/`??_7ALive2DModel`，K13 的 `disasm-fn callers`）。 | `[已核]` 存在；`[推断]` Live2D/模型调用路径可达（取址）；正常游玩是否触发未证 |
| 按引用 / const / volatile / 指针 catch | 3 个 adj=8 引用（CAtlException），5 个 adj=9 const 引用（task_canceled 4 + scheduler 1）；无 const 按值、volatile、指针 catch。 | 同类型函数见 1.2.1；CAtl/task 多为库函数（0x47xx/0x4exx/0x485bxx）。 | `[已核]` 按值/引用/const 有样本；volatile/指针 `[已核]` 无样本（handler pType 全类） |

**rethrow 的形态**（K4/K5）单独展开：

- call 点：`374` 个 `__CxxThrowException` 直接 call。其中 `330` 是 typed，`44` 的**call 点**带零参数：36 个 `push 0;push 0`（可见 34 + hidden 2：`0x50C716` 与 chunk 的 `0x4EFFA1`）和 8 个 `xor reg,reg; push reg;push reg`（全部可见）。`0x4EFFA1` 的两条 `push 0` 与 call 之间有 `mov [eax+0x94],ecx`，但仍在同一基本块内；旧的「最后两条指令必须是 push」判据会漏掉它（已修）。
- 另有 4 个 handler 用 `push 0;push 0;jmp <call 点>` 做重抛（全在 collapsed 函数；目标 call 点同时是 typed 抛点，dual-use）：`0x4EB886→0x4EB7E3`（`_Schedule`，typed `invalid_multiple_scheduling`）、`0x509B8B→0x509AFC`（`SchedulerPolicy::_Initialize`，typed `invalid_scheduler_policy_key`）、`0x50C79B→0x50C75F`（`_Resetp`，typed `bad_alloc`）、`0x512608→0x5124C1`（`UMSFreeVirtualProcessorRoot::PrimaryInvocation`，typed `scheduler_resource_allocation_error`）。
- 因此：**审计的 42 = visible zero-arg call 点**；本口径零参数 call 点 44；按控制流 rethrow 路径 ≥48。另：这 4 个 call 点在 `K4` 的“每 call 点按最近 TI push 分类”里被归为 typed，翻译时必须按**控制流路径**而不是按 call 指令一次性替换。`0x4EFFA1` 的调用者是 `CallUnexpected` 的 catch chunk：`push 0;push 0` 之后的 `mov` 只是写异常对象字段，不改变两个栈参数为零。

---

### 1.4 `nIPMapEntries=0` 状态槽机制（K7–K10）

#### 1.4.1 状态槽 = `[ebp-4]`（机械可定位）

- `FuncInfo.pIPToStateMap=0`、`nIPMapEntries=0` 544/544；公开 `ehdata.h` 明确 x86 FuncInfo 的 `pIPtoStateMap` 是「NYI (reserved)」，`IptoStateMapEntry` 只定义在 AMD64/ARM 分支。故 x86 的目标代码**没有** IP→state 表；状态只由代码写。
- 标准 prologue：`push ebp; mov ebp,esp; push -1; push handler; mov eax,fs:0; push eax; ...; lea eax,[ebp-0xC]; mov fs:0,eax`。`push -1` 写入 `[ebp-4]`，frame handler 注册节点在 `[ebp-0xC]`（`{next, handler, state}`；state 在节点 +8 = `[ebp-4]`）。K7 对 **707/707** 检查了 `lea eax,[ebp-0xC]` 编码（`8D 45 F4`，100 字节内）；0 个坏。
- `__EH_prolog3*`：helper `0x4EFA56` 实测 `push [ebp-4]; mov [ebp-4],-1; lea eax,[ebp-0xC]; mov fs:0,eax`（K7/K12），所以 pro3 帧状态也在 `[ebp-4]`；所有 110 个 pro3 函数因此使用同一槽。
- 状态槽写入统计（K7/K8）：**816/817** EH 函数至少有一条 `[ebp-4]` 写；**75/75** try 函数有；唯一无写的是 `sub_4BF940`（`FI 0x54ae0c`，`maxState=1`、`nTry=0`、unwind action `0x519ba0`，只由 prologue 设为 -1；该 FI 与另 12 个函数共享，action 在它的父函数里被别的函数使用）。
- 全部 EH 函数中 `[ebp-4]` 的**非目标读取=0**（K9）：guest 代码只写状态槽；读取者是 guest `___CxxFrameHandler3`（不在本函数的 `[ebp-4]` 命名空间内，它从注册节点/异常记录取状态）。这降低了「状态被 guest 代码当普通变量读取」的风险，但**不能**证明不存在通过地址泄露/共享内存的间接读（[待核]）。

#### 1.4.2 状态值来自哪里有机械/数据流两种

- 2853 条状态槽写：**2279 条为立即数**，**574 条为寄存器/其它来源**（K7/K8）。
- 立即数样本：`sub_4B5090`：`0x4B50EA mov [ebp-4],0`（tryLow 0）、`0x4B5123 mov [ebp-4],-1`、handler `0x4B5139 mov [ebp-4],-1`；`_WinMain`：`0x4BB51C mov byte [ebp-4],4`（tryLow 4）、`0x4BB56F mov [ebp-4],3`（catch 后）、`0x4BB576 mov eax, offset loc_4BB57C; retn`。
- 寄存器样本：`sub_4BC120`（FI `0x54ab94`，try `[0,0]`/catchHigh 1）的 `0x4BC184 mov [ebp-4], ebx`，其值来自 `0x4BC176 xor ebx,ebx`（=0）；`0x4EC964` 的 `0x4EC9AE mov [ebp-4],ebx`（类似，需传播）。这 8 类的 574 条写入中**没有**做全量逐条证明「寄存器值可静态确定」；本 slice 只核了抽样和 6 个 try 函数没有匹配 tryLow/tryHigh/catchHigh 的立即数写（`0x4bc120,0x483940,0x4ec964,0x512454,0x47c4f0,0x47ce00`，K8 的 `missing_const` 列表）。**机械 vs 推断**见 1.4.5。
- 状态槽的写入**与 try 元数据吻合**的样本：`sub_4B5090` 的 FI `0x54a87c` 仅 try `(0,0,1)`；代码写 0（进入 try）、-1（离开）；handler 写 -1。`0x43E9F0` 的 24 个 try 的 tryLow/tryHigh 与 0x43EA78/8E/A3/... 的 state 写入对应（K12）。
- **状态写入的立即数没有覆盖所有情况**：6 个 try 函数的 try 状态进入通过寄存器赋值；`0x4BC120` 的 `tryLow=0` 需要把 `0x4BC184` 的 `ebx` 追到 `0x4BC176 xor ebx,ebx`。因此「仅匹配 `mov [ebp-4], imm`」会漏掉这类函数；需要基本块内常量传播/CFG 数据流。

#### 1.4.3 从 EH 元数据 + CFG 机械恢复 try state（建议形态，不裁决）

1. **读元数据**：`FuncInfo` 的 `UnwindMap`（state→`(toState,action)`）、`TryBlockMap`（`tryLow/tryHigh/catchHigh/nCatches/Handlers`）、`HandlerType`（`adjectives/pType/dispCatchObj/addressOfHandler`）；以及 `ThrowInfo`/CTA/CT 用于异常匹配。[已核] 全部字段可解析。
2. **定位状态槽**：由 prologue 的注册节点 `lea eax,[ebp-0xC]` / `__EH_prolog3` helper 推出 state = `[ebp-4]`（本镜像如此；一般化可读节点+8，而不是硬编码）。[已核]
3. **建 CFG + 状态数据流**：从函数入口（state=-1）和每个 handler/action funclet 入口（由元数据指定）出发，跟踪每个基本块出口的 state；`mov [ebp-4], imm` 直接赋常量；寄存器写法做常量传播（`xor r,r`→0；`mov [ebp-4], r` 取 r 的常量；`or [ebp-4], -1`→-1；`and [ebp-4], 0`→0）。6 个 try 函数属于需要此步的样本；574 条非立即数写尚未逐条归类。[已核+推断]
4. **try 区域 = 状态∈[tryLow,tryHigh] 的可达块**；`catchHigh` 说明 catch 状态上界；handler 入口是独立入口（不是普通 CFG 边），catch 体内的 try 需要把 handler chunk 作为新的入口继续做数据流（0x43E9F0 的 12 个 handler→tryLow 样本证明这点）。`[推断]`/需 CFG 结构。
5. **把 try 区域结构化为宿主 try/catch**：如果 guest CFG 的 try 区域不是结构化的（从 try 外跳入/从中跳出/不可规约），低层 C++ 的 `try` 语法不能直接容纳；需要 CFG 结构化或用宿主 landing-pad/手写运行时表。**本 slice 只证明了「状态范围可由数据流恢复」，没有做全量结构化的可行性证明**。[待核]
6. **cleanup action**：`UnwindMap` 是 `(toState, action)` 的 state 表；action 是普通 guest 代码（funclet），不是宿主函数。它在当前 state 被异常穿越时调用，然后 state 变为 `toState`。宿主映射选项：在 try 作用域/函数作用域生成 guard 对象（其析构执行相应的 action 调用），或先手工模拟 `__FrameUnwindToState` 再进入 catch。**action 地址和 toState 机械可提取；action 对应的对象类型/语义需要读 funclet 代码（偏移→对象）**。
7. **handler continuation**：handler funclet 结束时通常是 `mov eax, offset loc_X; retn`，`eax` 是宿主/guest 运行时续延地址；`0x4B5140-45`（sub_4B5090）、`0x4BB576-7B`（_WinMain）、`0x4137xx` 等。翻译时可把 handler 内联到宿主 catch 块并以 `loc_X` 为 catch 后落点；但 42/146 才有这种「第一个 ret 前是 mov eax,imm」的形态（K11），其余中有 `__EH_epilog3`（如 `0x50CA0C`：`call 0x4F0E60; ...; call __EH_epilog3; ret`）、`jmp` 到共享 throw 块（如 `0x4EB879→0x4EB7E3`）、或直接新 throw（`0x429604` 等）。**其余 104 个 handler 的出口形态未逐一归类** [待核]；不能把「所有 handler 都以 mov eax,loc;ret 结束」当成已核事实。
8. **共享 FuncInfo/chunk**：按父函数生成。`0x54ae0c` 的 13 个父函数、`0x54b59c`/stub `0x51A5C8` 的 21 个父函数、共享 action `0x519ba0` 的 13 个父函数，均要求每个父函数有各自的 state 槽/guard/handler 实例；共享的只是翻译期输入（action/Handler 表）和相同的 chunk 代码。[已核] 共享计数；`[推断]` 逐父函数生成是唯一可行形态（不能把 chunk 当函数入口）。

#### 1.4.4 清理动作的提取形态（K10）

- 1464 个非空 `UnwindMap` 条目、**1463 个不同 action 地址**、全部在 `.text`（0 个坏指针）。9 个 action 地址重复（`toState`/父函数共享造成）。`cleanup()` 注释（IDA 派生）有 1682 条；这不是独立于元数据的第二来源，不能当头注。
- 形状（首条指令）：`mov ecx,[ebp-...]` 722、`lea ecx,[ebp-...]` 475、`mov eax,...` 228、`lea eax,...` 9、`push [ebp-...]` 等；样本：
  - `0x513410: lea ecx,[ebp-0xD454]; jmp sub_454920`（sub_401100 的 state0）
  - `0x51341B: lea ecx,[ebp-0xD440]; jmp sub_436500`（sub_401100 state1）
  - `0x519BA0: mov ecx,[ebp-var_10]; jmp sub_4BC350`（13 个父函数共享）
  - `0x51B628: mov ecx,[ebp-var_18]; add ecx,8; jmp nullsub_3`（event dtor；`0x4FAAA9` 是 `ret`，原型已注意）
- 这些 action 是 **UnwindMap 的 action 入口**，不是函数入口；翻译时按当前 state 调用的 guest 函数/对象清理动作生成宿主调用（或让宿主 guard 调用）。

#### 1.4.5 机械可提取 / 需要推断

| 项 | 结论 | 依据 |
|---|---|---|
| FuncInfo/UnwindMap/TryBlockMap/HandlerType/ThrowInfo/CTA/CT 字段与地址 | `[已核]` 机械可提取 | K1/K6/K7 |
| 函数↔FI↔handler stub 的对应、共享关系 | `[已核]` 机械可提取（由 prologue 立即数 + PE 引用） | K2/K3 |
| prologue 形态（标准/pro3 4 变体）与状态槽 | `[已核]` 机械可提取 | K2/K7 |
| 状态 immediate 写 | `[已核]` 机械可提取 | K7 |
| 状态 register 写（574 条） | `[推断]` 需数据流/常量传播；未逐条证明全部可静态确定 | K8/1.4.2 |
| try 区域边界（nIP=0） | `[推断]` 必须由 CFG + 状态数据流恢复；本 slice 只证明可恢复性，不做全量结构化 | 1.4.3 |
| cleanup action 列表、toState | `[已核]` 机械可提取 | K10 |
| cleanup action→对象/析构语义 | `[推断]` 要读 funclet 的 `[ebp+off]`/jmp 目标（原型已示范） | 1.4.4 |
| handler 入口/类型/dispCatchObj | `[已核]` 机械可提取 | K1/K3 |
| handler continuation（42 个样本） | `[已核]` 42/146；其余出口形态 `[待核]` | K11 |
| 异常对象 copy/dtor 的调用规则 | `[推断]`/`[待核]`：CTA.copyFunction、ThrowInfo.pmfnUnwind 已核；`__BuildCatchObject` 的完整分支未逆向 | 1.2.5 |
| 共享 chunk 的逐父函数生成 | `[推断]`（元数据/IDA parents 已核，生成语义待实现） | 1.4.3 |
| 静态可达性 | `[已核]` 直接调用下界；间接/取址/collapsed 之外 `[待核]` | §1.3 |

#### 1.4.6 具体样本（sub_4B5090）完整读数

- FI `0x54a87c`：`magic=0x19930522, maxState=2, nTry=1, nIP=0`；unwind `[(-1,0),(-1,0)]`；TryBlockMap `(tryLow=0,tryHigh=0,catchHigh=1,nCatches=1)`；HandlerType `{adj=0,pType=0x5502ec(Command_ShowMessage_Exception),disp=-36(0x24),addr=0x4b512d}`。
- 状态/控制：`0x4B50EA mov [ebp-4],0`（进入 try）；`0x4B5123 mov [ebp-4],-1`（正常）；handler `0x4B512D` 读 `[ebp-0x24]`（catch 对象）→ `sub_4034C0`；`0x4B5139 mov [ebp-4],-1`；`0x4B5140 mov eax,offset loc_4B5146`；`0x4B5145 retn` → continuation `0x4B5146`（读回 esi/edi 后继续循环）。
- 原型对本函数的处理（内联 handler、手写 try 范围、memcpy catch 对象）与这里的元数据一致；`Command_ShowMessage_Exception` 的 CT copyFunction=0（size 8），按值拷贝等价于 memcpy；`dispCatchObj=-36` 已在 handler 使用。
- 直接调用方：`sub_410160` ×4（K13）；函数本身在 `.lst` 可见，无 collapsed 缺口。

---

### 1.5 新方案映射边界（host C++：win64 MSVC/SEH ABI vs macOS arm64 Itanium/libc++abi）

> 本报告只给事实/选项/影响，不裁决。所有宿主实验均未做（[待核]）；以下 ABI 差异是**宿主实现层**的差异，不改变 guest 可见合同；按 2026-12-17 shim 口径，guest 可见 Win32 由 shim 实现，不能用宿主 Windows 组件冒充 guest 语义。

#### 1.5.1 可直接表达 vs 需要手工匹配

| guest 模式 | 宿主 C++ 可直接表达？ | 需要手工/额外机制 | 影响/备注 |
|---|---|---|---|
| 结构化 try/catch | 是（两个宿主都支持） | 需先把 **状态区间** 恢复成结构化 try 区域；guest CFG 若不可结构化，低层 `goto` + 宿主 `try` 不能直接容纳 | `[推断]`；需要 CFG 结构化或 landing pad 级方案 |
| typed catch（`HandlerType.pType`） | 若手工匹配：用一个 `GuestThrow` + `catch(const GuestThrow&)`，在 catch 里按 guest TypeDescriptor 匹配；若用宿主类型：生成合成宿主类层次 | guest 的 11 种类型、`HandlerType.adjectives`（const/ref）、`dispCatchObj`、CTA/CT 的类型匹配需自行实现；宿主 ABI 的 `type_info` 不等于 guest `TypeDescriptor` | 两种宿主都可行；手动匹配 ABI 独立，但必须处理 CTA/base/PMD |
| 按值/按引用/const | 是（`catch(T)`、`catch(T&)`、`catch(const T&)`） | catch-by-value 的 copy 必须遵循 guest CTA `copyFunction` 或 memcpy；`dispCatchObj` 的 frame slot、handler 内析构要与 guest 一致；按引用槽存指针 | 本镜像按值 44、引用 8、const 引用 5；`bad_alloc` 按值有真实析构样本 |
| 基类 / MI / 虚基 | 宿主类型系统可做基类匹配；但 guest 是 MSVC x86 的 CTA/`mdisp/pdisp/vdisp` | 本镜像无实际基类 handler；MI/virtual-base 调整器为 0/未出现。若出现，可手工套 PMD 或 abort；不要假设 host 类型布局=guest 布局 | `[已核]` 无样本；`[推断]` abort/实现选项 |
| `catch(...)` | 宿主 `catch(...)` | **语义不等价**：guest `EHFlags=0` 的 catch-all（adj=0，81 个）对应 `/EHa` 可接 SEH/foreign；`EHFlags=1` 的 catch-all（adj=0x40 `HT_IsStdDotDot`，13 个）只接 C++ 异常。宿主 Windows 上 `catch(...)` 是否接 SEH 取决于 `/EHa` `/EHs`；macOS 无 SEH（信号不是 C++ 异常）。建议用显式 `catch(const GuestThrow&)` + 仅当 guest 侧另有翻译时接收 SEH 转换异常 | 跨平台差异最大项之一；不能把宿主的 `catch(...)` 行为当 guest 行为 |
| rethrow | `throw;`（在宿主 catch 上下文） | 必须按**路径**处理 dual-use call 点；部分 guest rethrow 用 `jmp` 跳到共享 `__CxxThrowException` call（4 个 hidden 样本）；共享 call 点的 typed 路径和 rethrow 路径要拆开；若宿主采用手工 dispatch，需要保存 active exception 状态 | 本镜像零参数 call 点 44 + 4 jmp；42 是 visible 零参数口径 |
| cleanup（UnwindMap action） | RAII/作用域 guard 的析构可由宿主 unwinder 在异常穿越时调用 | 要按 try 状态/作用域把 guest action 挂到正确的宿主对象；`while(state>target)` 的 state machine 不能直接被宿主 unwinder 触发，需转换；同帧 try 内 cleanup 需要 try 作用域内的 guard，而不是只做函数级 guard | 22 函数同帧 cleanup+catch；16 try 块/14 函数在 try 内需 cleanup；`0x50C912` 样本 |
| 嵌套 try | 宿主支持嵌套 `try` | 需保留 handler 内再次进入 try 的结构；`0x43E9F0` 等 15 个「catch 内 try」样本要求 catch 块内的 try 映射正确 | 两种形态都已存在 |
| 异常对象 dtor / copy | 宿主有自己 exception 对象的 copy/dtor；若用统一 `GuestThrow` 则宿主只复制句柄 | 必须显式调用 guest `ThrowInfo.pmfnUnwind`/CTA.copyFunction（或按 guest 语义 memcpy），并在正确时间销毁 throw 对象和 catch 副本 | 26/35 TI 有非 null dtor；55/65 CT 有 copyFunction；`__DestructExceptionObject`/`__BuildCatchObject` 是 guest 运行时 |
| handler continuation | 宿主 catch 块结束后自然继续 | guest `mov eax,offset loc_X; retn` 要映射到 catch 后落点；部分 `__EH_epilog3`/共享 rethrow/新 throw 的出口需单独规则 | 42/146 直接 continuation；其他 `[待核]` |
| 跨函数/跨 shim 展开 | 宿主编译器为生成的 host 函数生成 unwind 信息；宿主 unwinder 负责 | 需确保所有生成函数都开启 host EH 并带 unwind info；栈在 4G arena 的可行性另见 stack slice；shim 也需是可展开的 host 函数（或明确的边界合同） | win64 x64 是表驱动 unwind，arm64 是 Itanium LSDA/compact unwind；栈方案未验证 |
| `std::exception_ptr` / current/rethrow/nested | 宿主 `std::exception_ptr` 可表达 | 但 guest 的 `__ExceptionPtr` 是 guest 代码；是否需要逐语义复刻属于 RTTI/exception_ptr slice（本 slice 不展开） | 本镜像有 `__ExceptionPtr` 库代码；审计称无业务调用证据 |

#### 1.5.2 两个宿主 ABI 的差异（[推断]/公开 ABI，未在本机实验）

| 维度 | win64（clang-cl/MSVC 兼容 ABI） | macOS arm64（clang/Itanium/libc++abi） | 对方案的影响 |
|---|---|---|---|
| C++ EH 运行时/exception 对象 | MSVC 兼容：`_CxxThrowException`、`__CxxFrameHandler*`/`vcruntime`；异常对象由 ThrowInfo 风格机制管理 | Itanium ABI：`__cxa_throw`/`__cxa_begin_catch`/`__cxa_rethrow`/`__cxa_end_catch`、`__gxx_personality_v0`，libc++abi | 生成代码本身用宿主编译器；不要假设两端异常对象的 copy/dtor/type_info 同形 |
| SEH/foreign 异常 | Windows 有 SEH；`/EHsc`/`/EHs` 下 `catch(...)` 不接异步 SEH，`/EHa` 才接；异常对象/SEH 交互是平台特性 | 无 SEH；`catch(...)` 不等价于接硬件异常（SIGSEGV 不是 C++ 异常） | guest `/EHa` catch-all 与 OS 故障转 C++ 的语义不能靠宿主 `catch(...)` 跨平台自动实现；需要 shim/翻译层的故障桥（SEH 桥是另一 slice） |
| RTTI/类型匹配 | 若用宿主类型，MSVC RTTI 数据/名称格式；若手工匹配，无差异 | Itanium RTTI/type_info；若手工匹配，无差异 | 推荐选项之一是用统一 `GuestThrow` + 手工 CTA 匹配；否则要为两端生成/维护宿主类型及 RTTI |
| exception 对象析构/复制 | 宿主异常对象由 MSVC runtime 管理；若用统一句柄则需手工 guest dtor/copy | 同上（Itanium `__cxa_*`）；语义机制不同 | 必须显式映射 guest `pmfnUnwind`/`copyFunction`；不能依赖宿主 ABI 代替 |
| unwind 表/栈 | x64 `.pdata`/unwind info；表驱动 | arm64 compact unwind/DWARF `.eh_frame`/LSDA | 生成函数必须由编译器生成展开信息；4G arena 栈需两端实验（stack slice） |
| 跨模块/CRT | Windows 上 C++ 异常跨 DLL/不同 CRT 易受运行时边界影响 | mac 单一 libc++abi（共享） | 方案若把 guest 函数/宿主 shim 分散在模块，需统一 runtime；本次未设计 |
| 终止/未处理 | Windows `__CxxUnhandledExceptionFilter`/SEH 终止路径 | `std::terminate`/libc++abi | 需显式 abort/terminate 合同；不是 EH 翻译核心 |

**建设性但非裁决的选项**（只列选项/影响）：

1. **统一 `GuestThrow` + 手工匹配**：在两端宿主用同一个宿主异常类型/句柄，按 guest TypeDescriptor/CTA 做匹配；好处是类型系统不依赖宿主 RTTI、两端一致；代价是 base/MI（若有）和 copy/dtor 要自己实现。
2. **生成合成宿主类型**：按 guest 类型名字生成宿主异常类并让编译器做 catch 匹配；好处是能用宿主 `try/catch` 类型匹配；代价是 guest 类布局/继承/名称与宿主 RTTI 的差异、`type_info::name()` 等可观察行为要额外处理。
3. **catch(...) 用显式 `catch(const GuestThrow&)` 或宿主 `/EHs`**：避免 Windows `/EHa` 下宿主 catch-all 接 SEH 与 mac 不接 SEH 的平台差异；把 `/EHs` 与 `/EHa` 的 guest flag 映射为显式策略（由 EHFlags/HT_IsStdDotDot 驱动）；`/EHa` 的 guest 语义需要 SEH 桥（另一 slice）才能复现。
4. **返回 continuation 的 handler**：在宿主 catch 块结束后跳到 `loc_X`；对 `__EH_epilog3`/共享 rethrow/新 throw 的 handler，生成前先做出口分类；分类不了的按 abort 边界。

#### 1.5.3 建议登记的 abort/边界候选（只给事实与选项，不裁决）

- **语料中未出现、遇到即需裁决**：CTA `mdisp/pdisp/vdisp` 非零或 `CT_HasVirtualBase` 置位（本镜像 65 个 CT 全 0/-1/0）；typed handler 捕获基类/指针/非类类型（本镜像无）；`HandlerType.adjectives` 出现 0/8/9/0x40 之外位（本镜像无）；`ThrowInfo.attributes` 非 0（本镜像全 0）；`nIPMapEntries>0`（本镜像 0，x64 才用）。
- **已出现但需要规则**：共享 call 点的 typed/rethrow dual-use（4 个）；`__EH_prolog3_catch`/`_GS`/`_catch_GS` 变体（12 个函数）；handler 出口为 `__EH_epilog3`/共享 rethrow/新 throw（42 之外的 104 个 handler，未全部归类）；`catch(...)` 的 `/EHa` vs `/EHs` 差异（13/81）；同帧 try 内 cleanup（16 try 块/14 函数）；异常对象 dtor/copy（26/35 TI、55/65 CT）。这些不能「静默跳过」；要么实现，要么按计划 §1.6 的「识别不了的 EH 模式 → 响亮 abort」登记。
- **已核的「缺少可翻译清理信息」**：C 函数/无 FI 帧没有 EH 元数据；host unwinder 可以穿过其宿主帧（但生成函数仍应有 host unwind info）；guest 侧的 EH 清理只来自 UnwindMap action，本镜像 1464 个 action 都可读。没有发现「有 EH 注册但无 FuncInfo」的帧（544 stub 都有 FI）。
- **共享元数据**：不能把 544 个 handler stub、20 个 `__catch$` handler chunk 当作独立 guest 函数入口翻译；应按父函数生成（§1.4）。

**未做的验证（[待核]）**：`win64`（clang-cl 预设）与 `macos-arm64`（clang/Itanium）上，实际生成代码的 landing pad/异常表/跨帧展开、4G arena 栈上的展开、`catch(...)` 对 SEH/foreign 的行为、exception_ptr/rethrow、带 cleanup 的 catch，均未编译/运行。本 slice 不跑产品构建/全量测试，因此这些都不能写成「已验证可行」。

---

### 1.6 与现有仓库材料对照

**本 slice 独立核到的现有仓库材料（只读）**：

| 文件 | 符号/内容 | 事实 | 对新方案的意义 |
|---|---|---|---|
| `apps/emulator-lift/src/core/seh.h` | 头注 `guest 侧 SEH / C++ EH 的两个 OS 原语`；`SehStep`、`class Seh`、`kSehDispatchEa`、`kSehHandlerReturnEa`、`kSehChainEnd` | 注释明确：AGE 静态链接 CRT；guest 自己执行 `_CxxThrowException`/`___CxxFrameHandler3`/`CallCatchBlock`/`_UnwindNestedFrames`；**宿主只做 `RaiseException`/`RtlUnwind`，不解析 FuncInfo/RTTI/TryBlockMap/HandlerType**；并列出「明确不做」：RTTI/catch 对象拷贝/`__finally` 等 | 这是**旧实现**的核心口径；它验证了「guest EH 元数据在 guest 代码里」但不自动成为新方案（翻译期解析 + host EH）的前提。新方案若按 §1.6 改成宿主 C++ EH，旧 `seh.*` 的「不解析」不是约束，但旧代码的 `RaiseException`/`RtlUnwind` 路径与新方案如何共存需要单独裁决 |
| `apps/emulator-lift/src/core/seh.cpp` | `Seh::reset/placeStructures/emitStructures/absorbStructures/snapshotContext/loadContext/pruneAbandoned/beginRaise/beginUnwind/step/dispatchHandler/finishUnwind` | 状态机实现，`RaiseException`/`RtlUnwind` 的 OS 两原语；不解析 C++ EH 表 | 同上；它提供 guest SEH 链的现有行为基线，但不是新方案的 EH 翻译实现 |
| `apps/emulator-lift/src/aot/seh_boundary.h` / `.cpp` | `SehBoundaryKind`、`sehBoundaryOf`、`SehPumpSettlement`、`sehPumpStartsEpisode`、`sehPumpSettlement` | `pumpSeh` 的边界三态（SEH 展开不得跨宿主回调帧） | 旧 AOT 的边界判据；新方案中 host unwinder 的宿主帧边界可能不再同为 `GuestCallStack` 语义，需重新定义，不能照搬 |
| `apps/emulator-lift/src/aot/aot_run.cpp` | `pumpSeh`、`pumpSyntheticEas`、`seh_guest_boundary_` | 旧 AOT 的 SEH 泵与同步调用保留帧 | 旧实现事实，不是新方案前提 |
| `apps/emulator-lift/src/core/guest_call.{h,cpp}` | `pushSyncFrame`/`retainSyncFrameForSeh`/`hasRetainedSehFrame`/`popRetainedSehFrame` | 旧 sync-SEH 帧保留/注销 | 属线程/TLS/同步或旧 ABI 面；本 slice 不展开 |
| `apps/emulator-lift/tests/seh.cpp`、`seh_boundary.cpp`、`seh_second_context.cpp` | SEH 状态机/边界/第二上下文测试 | 旧 SEH 行为测试面；无 C++ 元数据解析测试 | 新方案不能直接把旧测试当 EH 元数据测试；需要新判据 |
| `docs/03-emulator/v13/sync-seh/design.md`（+ design-review/impl/change-review） | 结论：SEH 仅用于退出路径；接受显式差异 | 2026-12-16 的旧 SEH/sync 口径 | 旧裁决；不是新方案 C++ EH 支持范围的自动前提 |
| `docs/03-emulator/aot-function-abi-design.md` | §6.4 `@seh_probe` 只认 `handler==0x513B90`；§10 明确「运行期解析 FuncInfo/TryBlockMap/HandlerType」为非目标；`seh.h:13` 硬口径；v4 曾试图在 `pRN+8` 当 FuncInfo，被 M33 反证删掉 | 旧方案明确**不做**运行期 EH 元数据解析；并记录 `pRN+8` 是 SEH state 不是 FuncInfo | 旧事实是「旧方案不解析」；新方案要**翻译期**解析这些结构（§1.6 的映射），因此旧结论不能直接套用，但旧反证提醒：`fs:0` 注册节点 `+8` 是 state，不是 FuncInfo，不能把两者混用 |
| `apps/emulator-lift/SCOPE.md` 第 1 节 | 硬错误：SEH / C++ 异常「不展开：「RaiseException」/「RtlUnwind」一律响亮失败」；`docs/plan-m1-cpu-base.md` R1/`plan-m2-2d-text.md` 也把 C++ 异常列为大工程/硬错误 | 旧 SCOPE/计划状态（2026-11-03 等）；后续已有 sync-SEH 实现，**这些旧条目不能代表当前代码** | 旧文档可能互相矛盾（SCOPE 硬错误 vs 现有 seh 状态机）；用旧事实作新前提前需标明哪一版 |

**「旧方案事实不自动成为新方案前提」的说明**：以上旧实现/评估证明的是「guest 端的 C++ EH 表与 CRT 代码真实存在，旧宿主通过 OS SEH 原语让 guest 自己跑它们」；而新方案 §1.6 决定翻译期解析 `FuncInfo/TryBlockMap/HandlerType` 并映射到宿主 C++ EH。这是两种不同模型。旧 `seh.h` 的「宿主不解析」、旧 AOT 的「运行期解析是 non-goal」、旧 sync-SEH 的「SEH 仅退出路径」都应标注为**旧方案立场**，不能作为新方案不需要解析/不需要支持 C++ EH 的依据。反过来，旧实现的反证点（如 `pRN+8` 是 state、不是 FuncInfo）对新方案的元数据解析仍有价值。

#### AGERC

- `AGE` 的 `AGERC` 相关引用只出现在 `.text` 字符串/版本检查/加载路径：`0x48E657/0x48E688 push "AGERC.DLL"`（`GetFileVersionInfoSizeA`/`GetFileVersionInfoA`）和 **`0x48E74B call LoadLibraryA`**，错误字符串 `AGERC.DLLを読み込み出来ません`；`grep 'AGERC' AGE.lst` 共 10 行、`.idata`/`.edata` 中出现 0 行（K14）。即 AGE **没有静态导入** AGERC；AGERC 是动态装载的另一个 guest 模块。
- AGE 的 544 个 FuncInfo / 817 个 EH 函数全在 AGE 自己的 `.data`/`.text`；AGE 的 throw/catch 站点/元数据不依赖 AGERC 的 EH 表。AGERC 自己有独立的 CRT/EH（含 `__except_handler4`），其元数据不在本次 544/817 计数内。[已核]
- 影响 AGE EH 结论的只有一点：如果运行期 guest 调用 AGERC，在**跨模块**异常传播时 OS `fs:0` 链上的帧可能属于两个模块（guest 运行时按各自 FuncInfo 处理），新方案的宿主 unwinder 会穿过 host/guest 翻译模块。但这是**模块装载/跨模块展开**问题（审计 §5.1 已延后），不改变 AGE 本模块的 EH 清点/模式结论。本 slice 不展开 AGERC 语义。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **host 编译/运行实验**（[待核]）：win64（clang-cl/MSVC ABI）与 macOS arm64（clang/Itanium）上实际生成代码的 EH landing pad、异常表、跨帧展开、`catch(...)` 对 SEH/foreign 的行为、4G arena 栈上的展开、跨 shim 展开。需要构建最小夹具、两个平台分别跑；本 slice 未构建产品/未跑 CTest。
2. **6 个 try 函数的寄存器状态写入**（[待核]）：`0x4bc120,0x483940,0x4ec964,0x512454,0x47c4f0,0x47ce00` 的 tryLow/tryHigh 写入需要常量传播；574 条非立即数状态写的全量可静态定性尚未逐条证明。
3. **104/146 个 handler 的出口形态**（[待核]）：除 42 个 `mov eax,offset loc;retn` 外，已见 `__EH_epilog3`、`jmp` 共享 rethrow、新 throw 等；未全部归类。需要把每个 handler 的出口与 continuation 地址表做完，才能给「handler 全覆盖」的判据。
4. **`__BuildCatchObject`/`__BuildCatchObjectHelper` 的完整 copy 规则**（[待核]）：`CT.copyFunction` 非空/为空、`CT_IsSimpleType`、size/offset 的分支未完整逆向；本 slice 只确认 `bad_alloc` 的按值 handler 会析构、55/65 CT 有 copyFunction。
5. **进入 `_WinMain`/正常游玩可达性**（[待核]）：只给了直接调用下界；`sub_4BD180` 仅有 vtable 取址；`sub_4ECB59`/`sub_429460`/`sub_4EB7BD`/`sub_512454` 直接调用方 0（可能是 vtable/函数指针/间接）；`__ExceptionPtr` 路径的 `bad_alloc`/rethrow 可能在库内部，未见业务调用证据。需要更完整的调用图（含取址/虚表/间接）或运行期采样。
6. **异常对象 dtor 的可观察性**：`std::exception::_Tidy` 会释放异常消息内存；`std::bad_alloc` 的构造/复制/析构是否改变 guest 堆/引用计数（如 `__ExceptionPtr` 的引用计数）需要单独语义分析。
7. **EHFlags/gate 的完整语义**：本 slice 只核实 `0x4F089C` 的 `test byte [eax+0x20],1` 与数据分布；`/EHs` 语义来自公开文档/seh-bridge，未在本机读编译命令行；`/EHa` 下 translator 行为属另一 slice（不重复）。
8. **AGERC**：按审计 §5.1 延后；本 slice 只确认其动态装载和不影响 AGE 本模块的 EH 清点。
9. **RTTI/`std::exception_ptr`**：另一个 slice；本报告只提到与 EH 样本交叉的 `__ExceptionPtr` 函数/异常类型（bad_alloc 按值、`_RethrowException` 抛 bad_exception 等），不展开其语义。

---

## 3. 复跑命令与读数清单

> 所有命令在 2026-12-17（Asia/Shanghai）于仓库根运行；`.out` 文件由这些脚本生成，位于 `.tmp/redesign-verify/eh-patterns/`。脚本只读语料/PE，不修改工作树。

| K | 命令 | 关键读数 |
|---|---|---|
| K1 | `python3 .tmp/redesign-verify/eh-patterns/ehmeta.py` | `FI 544`；`nTry {0:469,1:66,2:6,3:2,24:1}`；`nip {0:544}`；`EHFlags {0:362,1:182}`；`TryBlockMap 108`；`HandlerTypes 146`；`nTry>0 75`。输出 `ehmeta.out` |
| K2 | `python3 .tmp/redesign-verify/eh-patterns/ehscan.py` | `jmp handler3 544`；`with FI mov 544`；`std 707`；`pro3 110`（95/11/3/1）；`EH functions 817`；`distinct FI 544`；`collapsed 1397` + `chunks 122`；输出 `ehscan.out` |
| K3 | `python3 .tmp/redesign-verify/eh-patterns/structure.py` | `cleanup-only 742/catchall-only 55/typed 20`；`adjectives {0:125,64:13,9:5,8:3}`；`disp0 100/146`；`same-frame cleanup+catch 22`；`inside-try 16 try/14 funcs`；`nested try ranges 1`；`handler nested catch 15 entries/4 funcs`；`catchall+typed 21/9`；`ThrowInfo 35`、`CTA {1:8,2:24,3:3}`、`CT properties {0:63,1:2}`、`(mdisp,pdisp,vdisp) (0,-1,0)`、`TI>1CT 27`；`handlers first ret preceded by mov eax,imm 42/146`；`shared FIs 94/367/max21`。输出 `structure.out` |
| K4 | `python3 .tmp/redesign-verify/eh-patterns/thrown.py` | `calls 374`；`visible 288 = typed 246 + rethrow 42`；`hidden 86 = hidden_func 85 + hidden_chunk 1`（typed 84 + rethrow 2）；visible TI counts；hidden TI counts；`TI2PAD sites 19`；hidden 86 站点列表。输出 `thrown.out` |
| K5 | `python3 .tmp/redesign-verify/eh-patterns/rethrow_forms.py` | `literal 36`、`zeroed-reg 8`、`other 330`（总 374）；`jmp-into-shared-call 4`（4 个函数/目标）。输出 `rethrow_forms.out` |
| K6 | `python3 .tmp/redesign-verify/eh-patterns/titable.py` | 35 TI 表；pfn；CTA/CT；`pmfnUnwind` 分布；CT copyfn。输出 `titable.out` |
| K7 | `python3 .tmp/redesign-verify/eh-patterns/slotcheck.py` | `707/707` 标准 prologue 有 `lea eax,[ebp-0xC]`；`__EH_prolog3` 写 `[ebp-4]`；`816/817` 有状态写；`75/75`；`2853` 写、`2279` immediate、`574` reg/other。输出 `slotcheck.out` |
| K8 | `python3 .tmp/redesign-verify/eh-patterns/statewrites.py` | 6 个 try 函数无 immediate 匹配（列表）；`0x4bf940` 无状态写；样本写。输出 `statewrites.out` |
| K9 | `python3 .tmp/redesign-verify/eh-patterns/statereads.py` | 817 EH 函数内 `[ebp-4]` 非目标读取 **0**。输出 `statereads.out` |
| K10 | `python3 .tmp/redesign-verify/eh-patterns/actions.py` | 非空 UnwindMap 条目 `1464`、distinct action `1463`、outside .text `0`；首指令 shapes；样本 `0x513410,0x51341B,0x519BA0,0x51B628`。输出 `actions.out` |
| K11 | `python3 .tmp/redesign-verify/eh-patterns/handler_cont.py` | handler `146`；first-ret 前 `mov eax,imm` 的 `42`；其余样本。输出 `handler_cont.out` |
| K12 | 符号/结构检查（`grep`/`dis.py`，见下） | `except_handler` 0；`; __try` 0；`; __finally`/`__except` 2 行是 `__except1`/`__except2` 的定义注释（K16 另外核到它们有 5/1 个 collapsed FUNCTION 调用）；`__catch$` 20；`__unwindfunclet$`/`__unwind$` 0；`__EH_prolog3` 4 定义；`__EH_epilog3` `.lst` 可见 7 行（含定义；全指令流 107 个 call）；`jmp ___CxxFrameHandler3` 可见 466 行 + chunk 78 = 544；`dis.py` 样本（`0x4EFA56`,`0x4049C0` 等）。 |
| K13 | 直接调用方（`node tools/disasm-fn.mjs callers` 与 `allins` 扫描） | `sub_4B5090` 1/4；`sub_43E9F0` 3/3；`sub_40B510` 6/6；`sub_441410` 8/8；`sub_50C912` 1；`sub_50CA1F` 1；`sub_4ECB59` 0；`sub_4BD180` 0 + 2 vtable；`sub_429460` 0；`sub_4EB7BD` 0；`sub_4BA890` 1；`sub_412290` 1；`sub_50C6B1` 2。 |
| K14 | AGERC/装载 | `grep 'AGERC' AGE.lst` 10 行（.text 6 行）；`LoadLibraryA@0x48E74B`；AGE `.idata`/`.edata` 无 AGERC；AGERC 自身 PE magic 扫描/`__catch$`/`__except_handler4` 读数为独立检查。 |
| K15 | `git status --porcelain` | 开始：4 个 untracked（`refs.err/refs.txt/vcall4.err/vcall4.txt`）；结束：空；本 slice 仅写 `.tmp/redesign-verify/eh-patterns.md` 与 `.tmp/redesign-verify/eh-patterns/`（均被 `.gitignore:19:/.tmp` 忽略）。 |
| K16 | `python3 .tmp/redesign-verify/eh-patterns/chunks_eh.py` | CHUNK 口径的 EH 调用核对：`_CxxThrowException` chunk-only **1**（`0x4EFFA1`）；`___CxxFrameHandler3` chunk-only **78** 个 handler stub；`__SEH_epilog4` chunk-only **2**；`__SEH_prolog4` 38 / `__SEH_epilog4` 36 个调用（SEH4，不是 C++ EH）。输出 `chunks_eh.out` |

**K12 的命令与关键输出**（2026-12-17）：

```text
S=corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
grep -c 'except_handler' $S                 -> 0
grep -c '; __try' $S                        -> 0
grep -c '__finally\|__except' $S            -> 2
grep -c '__unwindfunclet\$\|__catch\$\|__unwind\$' $S -> 20
grep -c '__catch\$' $S                      -> 20
grep -c '__unwindfunclet\$' $S              -> 0
grep -c '__unwind\$' $S                     -> 0
grep -c 'jmp     ___CxxFrameHandler3' $S    -> 466   # .lst 可见；chunk 78；总 544
grep -n 'COLLAPSED FUNCTION __EH_prolog3' $S -> 4 lines (0x4EFA56/89/ABF/AF5)
grep -c '__EH_epilog3' $S                   -> 7   # .lst 可见（含定义）；全指令流 107 个 call
grep -c '; __unwind {' $S                  -> 1195   # IDA 注释，不是符号
grep -c ';   cleanup()' $S                 -> 1682   # IDA 注释
grep -c ';   try {' $S                      -> 1773   # IDA 注释
grep -c ';   catch' $S                      -> 169    # IDA 注释
```

`dis.py` 样本：

```text
python3 .tmp/redesign-verify/eh-patterns/dis.py 0x4EFA56 51
  0x4EFA75 push [ebp-4] ; 0x4EFA78 mov [ebp-4],-1 ; 0x4EFA7F lea eax,[ebp-0xC]
python3 .tmp/redesign-verify/eh-patterns/dis.py 0x513410 20
  lea ecx,[ebp-0xD454]; jmp 0x454920
python3 .tmp/redesign-verify/eh-patterns/dis.py 0x4B5140 8
  0x4B5140 mov eax,offset loc_4B5146 ; 0x4B5145 retn
python3 .tmp/redesign-verify/eh-patterns/dis.py 0x50C9DD 80
  lea ecx,[ebp-0x28] ; mov [ebp-0x28],0x51DD7C ; call 0x4E88A2
python3 .tmp/redesign-verify/eh-patterns/dis.py 0x4EFE59 90
  ... [ecx+0x1c] -> [eax+4] -> call ...（__DestructExceptionObject）
```

**K13 的补充说明**：直接调用方是用 `thrown.allins`（`.lst` 指令 + collapsed FUNCTION + collapsed CHUNK 的 capstone 解码）解析 `call/jmp` 立即数；未包含 `call eax`/`call [reg]`/vtable/取址。表中「0」是**下界**，不等于不可达；`sub_4BD180` 另有 2 个 vtable 取址（来自 `node tools/disasm-fn.mjs callers sub_4BD180` 的 `取址证据`）。

**K14 的 AGERC 最小读数**：

```text
grep -n 'AGERC' AGE.lst                 -> 10 行（.text 6 行：版本检查/LoadLibraryA/错误字符串）
grep -n 'LoadLibraryA' AGE.lst | ...    -> 0x48E74B call LoadLibraryA（push offset "AGERC.DLL"）
grep 'AGERC' AGE.lst | grep -c '^\.idata\|^\.edata' -> 0
python3 （AGERC 自身 PE 节扫描）          -> magic 命中 .text 14 / .rdata 10（仅计数；非本 slice 清点）
grep -c '_ThrowInfo' AGERC.DLL.lst      -> 2
grep -c '__catch\$' AGERC.DLL.lst        -> 1
```

（AGERC 的 10 个 .rdata magic 命中未当 FuncInfo 解析；只用于说明该模块有自己的 EH 数据，不能并入 AGE 的 544。）

**K16：CHUNK 口径的 EH 调用核对**（`python3 .tmp/redesign-verify/eh-patterns/chunks_eh.py`，输出 `chunks_eh.out`）：

- 122 个 `COLLAPSED CHUNK` 全部有父函数名（与 `COLLAPSED FUNCTION` 区间无重叠）；其中 87 个 chunk 属于 817 个 EH 函数。
- **chunk-only** 的 EH 运行时调用：`_CxxThrowException` **1**（`0x4EFFA1`，父函数 `CallUnexpected(_s_ESTypeList const *)`）；`___CxxFrameHandler3` **78 个 handler stub**（`0x51A5DE` 等；与 `.lst` 可见 466 合计 544，和 K2 的 stub 数一致）；`__SEH_epilog4` **2**（`0x4E9B6F` 在 `_setlocale`、`0x4F3EBC` 在 `__setmbcp`）。
- 除此之外，`__SEH_prolog4` **38** 个调用（全部在 collapsed FUNCTION；无 chunk-only）和 `__SEH_epilog4` **34** 个 collapsed FUNCTION 调用 + 2 个 chunk 调用，合计 36；相关函数如 `_setlocale`、`__setmbcp`、`__ArrayUnwind`、`___tmainCRTStartup`、`_printf`、`_flsall` 等。`__SEH_prolog4` 的 helper 代码（`0x4F1230`）以 `push 0x4F1290` 硬编码 handler（`.lst` 名 `SEH_505240`）；`__except1` 5 个 / `__except2` 1 个调用也在 collapsed FUNCTION。这是 SEH4 帧机制，不是 `__CxxFrameHandler3` C++ EH；本 slice **不展开**，但据此把审计 §2.3 的「AGE 无 C 风格 SEH frame」标为需 SEH bridge slice 复核的差异（名称 0 不能证明帧不存在）。
- 因此 CHUNK 修正只改 `__CxxThrowException` 总数（373→374）与 rethrow（hidden 2、零参数 call 点 44、路径 ≥48），不改 EH 元数据/HandlerType/共享 FI/同帧 cleanup 等结论。4 个 `push 0;push 0;jmp <call 点>` 路径仍为 4 个（`0x4EB886`/`0x509B8B`/`0x50C79B`/`0x512608`），无新增。


---

## 4. 边界与未做

- **未改任何 tracked 文件**：只写 `.tmp/redesign-verify/eh-patterns.md` 和 `.tmp/redesign-verify/eh-patterns/`（`.gitignore:19:/.tmp` 覆盖）；未改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`。
- **未构建产品、未跑 CTest/pnpm 测试、未 commit、未启动子代理**。本报告是静态字节/指令/元数据核实；所有可达性都是直接调用下界，未做运行期验证。所有宿主 win64/macOS arm64 的 EH 行为均为 `[推断]/[待核]`，不是本机实测。
- **开始/结束工作树**：开始时 `git status --porcelain` 有 4 个 untracked（`refs.err`、`refs.txt`、`vcall4.err`、`vcall4.txt`）；结束为空。本 slice 未读写这 4 个文件；它们在此期间被其它进程清理（非本 slice 的行为）。`.tmp` 报告/脚本是 ignored；`git check-ignore -v .tmp/redesign-verify/eh-patterns.md` 显示 `.gitignore:19:/.tmp`。
- **只读了**：`.tmp/redesign-verify/context.md`；`docs/05-redesign/2026-12-17-lift-technical-plan.md`；`docs/05-redesign/2026-12-17-lift-plan-audit.md`；`docs/05-redesign/2026-12-17-lift-plan-audit/review-r2-eh-threads.md`；`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/REPORT.md`；`docs/03-emulator/aot-function-abi-design.md` 相关节；`docs/03-emulator/v13/sync-seh/*`；`apps/emulator-lift/src/core/seh.{h,cpp}`、`src/aot/seh_boundary.{h,cpp}`、`src/aot/aot_run.cpp`、`src/core/guest_call.{h,cpp}` 相关符号；`apps/emulator-lift/SCOPE.md`、`docs/plan-m1-cpu-base.md`/`plan-m2-2d-text.md` 相关行；`apps/emulator-lift/tests/seh*.cpp` 目录/符号；`corpus` 的 PE/lst 只读；外部 `ehdata.h`（VC-LTL）、MS `/EH` 文档、Itanium ABI 文档仅用于结构定义交叉核对。未读 AGERC `.c` 语义。
- **未做**：未展开 AGERC 语义/跨模块异常；未展开 RTTI/`std::exception_ptr`（另 slice）；未重做 SEH 桥/`_set_se_translator`（另 slice）；未为 146 个 handler 的 104 个非直接 continuation 出口逐一分类；未做完 `__BuildCatchObject` 分支；未做 win64/macOS 的宿主编译/异常表实验；未验证 `sub_4ECB59` 等 0-direct-caller 函数的真正运行可达性；未验证状态槽是否存在地址泄露/间接读（只核了直接 `[ebp-4]` 读 = 0）；未穷举非 EH 函数中其它 `fs:0`/SEH 形态（审计/另 slice 已给）。
- **脚本可复跑**：见 §3 的 K1–K16；`.out` 文件为 2026-12-17 采集。若需重跑 capstone 解码需 `/opt/homebrew/lib/libcapstone.dylib`（本机存在）；`node tools/disasm-fn.mjs` 的 `callers` 用例见 §3 K13。
