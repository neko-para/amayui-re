# 新 lift 技术方案审计：review / 目标二进制形态核实 / 原型验证（2026-12-17）

> **性质**：这是对 `docs/05-redesign/2026-12-17-lift-technical-plan.md` 的独立审计记录（只读核实 + 独立原型），
> **不是实现报告，也不是方案修订**。方案正文未改；详细报告在 `docs/05-redesign/2026-12-17-lift-plan-audit/`（本审计的文档附件）；
> 原型源码/脚本/生成物是临时验证材料，不入库。
> **日期**：2026-12-17（Asia/Shanghai）。**目标执行源**：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
> （sha256 `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`，PE32 x86）。
> AGERC 本轮只做来源/角色核实并**留作后续独立研究**（见 §5）。

## 0. 结论

**方案的核心策略通过审计，没有被实测反证推翻**：按 C++ 可见语义翻译成低层 C++、guest 函数 = host ABI 函数、
4G arena + 32 位 handle、宿主 C++ 异常/展开器、数据侧函数地址表 + host shim。

但方案原文有若干**前提与实测不符**，实现前必须改写或细化；这些是“修正前提/补齐合同”，不是“换翻译路线”：

1. **线程**：目标代码里确实存在多条线程创建/回调路径，不是“唯一简单线程”；**哪些在正常路径真实可达仍需确认**。用户已裁决：采用真线程——AOT 侧目前只实现了 dsound（音频）线程，DirectShow/MF/winmm 等其余线程未实现（见 §5）。
2. **EH/SEH**：C++ 异常不是“只在标准库”；业务自定义异常是主线；`_set_se_translator` 把 OS SEH 转成 C++；
   WndProc 无 EH，Quit 清理是 `_WinMain` 的 C++ `catch(...)`，不是 SEH。
3. **函数边界**：函数入口集合 ≠ `proc near`（还有 collapsed functions、EH chunk、非 proc 入口、共享 chunk）。
4. **函数地址来源**：除 guest `offset` 外，还有 IAT、vtable/对象字段、GetProcAddress/EncodePointer、COM、
   跨模块导出；需要**运行期可注册的合成 handle + ABI 标签**。
5. **ABI 签名**：只写“调用约定属性”不够；调用点/函数体必须验证参数/返回类、sret、float/st0、64 位返回、
   varargs、this 的真实签名（反编译签名/`.c` 不可信）。
6. **程序装载 / CRT 初始化 / 动态模块**：方案缺这一章；AGE 的 `WinMain` 会 `LoadLibraryA("AGERC.DLL")` 并
   `GetProcAddress` 3 个导出。
7. **指令/浮点清点方法**：`.lst` 展开视图漏掉 collapsed 函数（AGE 60,859 条指令）；x87→double 是**用户已确认的预期**，
   但需按 `AGENTS.md §12.6` 作为显式裁决留痕；st0 helper（`__CI*`/`__ftol2*`）应列为内建/替换。
8. **栈/物化（2026-12-17 复核后）**：本轮最初建议撤回“宿主 RSP 切进 4G arena”子机制、改用 OS 栈 + 显式物化；
   用户随后指出该路线会为地址逃逸的局部引入 arena 侧平行栈（guest frame pointer），并在函数边界产生物化/回读写成本，
   与本次 redesign 想消除的额外栈状态相悖。复核后改为：**优先保留方案原意——宿主栈在 4G arena**（host RSP 即 guest
   可见栈，取地址局部的低 32 位天然是 handle；普通局部仍走 SSA/寄存器）；只有经平台实验证明不可行时，才对受影响部分
   fallback 到 OS 栈 + 显式物化。见 §3.1 与 §5.2。

**原型结果**：5 个区域、若干真实目标函数（系统库/CRT、渲染/数学/音频、IO/控制/vtable-COM、C++ EH/SEH、
线程/回调/动态句柄）全部实际编译、运行、测试通过；**没有发现需要改变翻译策略的硬反证**。

---

## 1. 审计范围与方法

- **对象**：方案全文 §0–§4；重点核实 §3.1 的 7 项清点与 §3.2 的边界。
- **目标二进制**：AGE.EXE（基线，sha 与 `.lst` 头一致）；AGERC.DLL 只做来源/角色核实。
- **语料**：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`、`AGERC.DLL.{lst,c}`（只读）。
- **工具**：`node tools/disasm.mjs`、`node tools/disasm-fn.mjs`；原型用 `clang++ 22.1.2`（x86_64-pc-windows-msvc）编译运行。
  一次性只读脚本（PE/capstone）属于临时验证资料，未入库。
- **独立性**：方案 review、EH/线程、指令、调用/边界分别由四个只读 subagent 完成；原型由另外五个独立 subagent 完成；
  父级复跑了 5 个原型的 build/run。详细报告在 `docs/05-redesign/2026-12-17-lift-plan-audit/`；脚本与原型源码均为临时验证资料，未入库。
- **没做**：审计/原型工作没有构建产品、没有跑全量 ctest、没有改 `corpus/**`/`data/**`/`apps/**`/`tools/**`/方案正文；
  审计产物在完成后作为文档入库。
- 旧 AOT/v13 资料只作为历史线索，不作为审计结论的前提。

---

## 2. 目标二进制形态（`[已核]`）

### 2.1 编译器 / 运行时

- PE32 x86（machine 0x14c），Linker 10.0，时间戳 2017-03-27；Rich header 以 **VS2010（build 40219/30319）**为主，
  含少量旧对象（VS2005/2008）。
- **静态 CRT**：导入表无 `MSVCR*`/`MSVCP*`/`ucrtbase`/`vcruntime`；`operator new`/`_malloc`/`_CxxThrowException`/
  `___CxxFrameHandler3` 等都在镜像内；`/GS` 开；AGE 为 release，AGERC 为 Debug + `/RTC`。
- `poly` 段是 import thunk 区（`FF 25 <IAT>`），不是运行时壳；`.text` 为 RWX，缺少 `.reloc`/debug dir，符合
  dump/sectfix 产物形态（与方案策略无关）。
- `_except_handler3/4` 在 AGE **0** 处；无 `__try/__except`、无 `__finally`。

### 2.2 C++ EH 清点（方案 §3.1.1）

命令/读数（PE 字节 + `.lst` 校验，脚本 `census.py`/`ehscan.py`/`ehdetail.py`/`throwscan.py`）：

- 带 EH 注册序言的函数 **817**（707 个标准 `push -1; push handler; fs:0` + 110 个 `__EH_prolog3*`）；
  独立 FuncInfo **544**（magic `0x19930522`）。
- 有 try/catch 的函数 **75**；TryBlockMap **108**、HandlerType **146**：`catch(...)` **94**、typed **52**（11 种类型）；
  cleanup-only 函数 **742**。
- typed catch 类型（共 52 个 handler）：`SE_Exception`(14)、`BadAlloc_Exception`(13)、
  `Command_ShowMessage_Exception`(9)、`CAtlException`(5)、`task_canceled`(4)、`std::bad_alloc`(2)、
  `Command_Exit_Exception`(1)、`Command_Type_Exception`(1)、`Draw_ReadBMP_Exception`(1)、`Generic_Exception`(1)、
  `scheduler_resource_allocation_error`(1)。
- **业务 typed catch 函数 9 个**；业务 typed throw 约 **173 / 246**（含 72 个 `Command_ShowMessage_Exception`、
  48 个 `Draw_ReadBMP_Exception`、19 个字符串字面量 throw 等）；`__CxxThrowException@8` 调用 **288**，其中 **42 rethrow**
  （`push 0; push 0`）。
- `_set_se_translator(sub_4539B0)` 在 `0x4122CE`，translator 在 `0x4539D6/0x4539EF` 构造并抛出 `SE_Exception`；
  业务 `catch(SE_Exception)` 在 `0x412290`/`0x429460`/`0x43E9F0` 三个函数；`0x43EB7A` 的 handler 读 CONTEXT 字段后
  重抛 `Draw_ReadBMP_Exception`。
- **`nIPMapEntries=0`（544/544）**：x86 VC10 的 FuncInfo 没有 IP→state 表；try 区域/状态由函数体内的状态槽写入
  （如 `mov [ebp-4], imm`）决定。544 FuncInfo / handler stub 被 817 个函数共享（如 handler `0x51A5C8` 有 21 处 `.text` 引用）。
- cleanup 动作在 UnwindMap 中，1464 个非空 action 全部落在 `.text`；x86 的 cleanup/catch 是 chunk 里的 `loc_`/`jmp`
  形态（不是 `__unwindfunclet$`/`__catch$` 这些名字）；catch continuation 用 `mov eax, offset loc_X; retn`
  返回中段地址（EH 机制内）。

⇒ 方案 §1.6 的“异常只在 C++ 库/标准库”**不成立**；但“按 EH 元数据翻译到 host C++/unwinder”本身**可行**
（原型 eh-seh 验证了 cleanup-only、typed catch、catch(...)、`__EH_prolog3`、SEH translator 的形态）。

### 2.3 SEH / Quit（方案 §1.6）

- WndProc = `sub_4B92F0`（`0x4BA973` 写入 `lpfnWndProc`）；其序言无 EH。`PostQuitMessage` 唯一代码调用点
  `0x4B9691`；无 SEH。
- 退出清理是 `_WinMain@16` 的 C++ `catch(...)`（try `0x4BB51C`，catch handler `0x4BB564`，FuncInfo `0x54ab0c`）。
- `RaiseException` 直接调用 `0x47F8A5`（`sub_47F890`，`0xC0000005`）；`RtlUnwind` 只在 CRT 内部（`0x4E7066`/`0x506071`/
  `0x5068E3`）；`SetUnhandledExceptionFilter` 4 处（CRT 安装 `__CxxUnhandledExceptionFilter`）。
- **AGE 没有 `__try/__except`**；AGERC 有 `__except_handler4` 代码，但未发现函数序言使用它；两模块 `__finally` 均 0。
- OS 硬件异常到 C++ 的实际桥：`_set_se_translator` 只转成 `SE_Exception`，由业务 catch；宿主侧还需
  “故障捕获 + guest x86 `_EXCEPTION_POINTERS`/CONTEXT 构造 + 故障点映射”才能真实复现（见 §4.4 与 §5）。

### 2.4 线程 / TLS / 同步（方案 §1.4、§1.10、§3.1.6）

**目标代码里确实存在多条线程路径（创建/回调代码已核；运行期可达性待确认）**：

| 位置 | 序列/用途 |
|---|---|
| `0x40261A`（`sub_4025F0`） | `CreateThread(StartAddress 0x402380, this)`；DirectShow `CAsyncOutputPin` 异步线程 |
| `0x4B5FE4`（`sub_4B5CF0`） | 61 个 event + `CreateThread(..., sub_4B5AA0, ...)` + `ResumeThread`/`SetThreadPriority`；DirectSound；`_WinMain → 0x4BB40D → sub_417800 → sub_406CE0 → 0x406D86 → sub_4B5CF0` |
| `0x47B407`（`sub_47B3A0`） | `__beginthreadex(..., sub_47B200, ...)`；MF session |
| `0x4CFB61`（`sub_4CFB20`） | `timeSetEvent(..., fptc 0x4D5E40, ...)`；DirectShow 渲染器定时回调 |
| CRT/ConcRT 内部 | `0x4EA437`（`__beginthreadex` 内部）、`0x4EC7C8`（`Concurrency::details::LoadLibraryAndCreateThread`）等 |

- 同步/原子：`Enter/LeaveCriticalSection` 约 335 处/132 函数（`.lst` 计数），`Interlocked*` 55 调用点/30 函数，
  `lock xadd`/`lock cmpxchg` 只在 collapsed 的 ConcRT 中出现（109/78 条线性扫描上界）；Wait/Event 67/47。
- TLS：`.lst` 中所有 `fs:` 均为 **`fs:0`**（2293 处/706 函数；SEH 链），无 `fs:2C`/TEB 访问；TLS 仅 CRT 单索引
  `dwTlsIndex`（`TlsAlloc/Get/Set/Free` 包装）。
- **用户裁决（2026-12-17）**：线程采用**真线程**；**具体有哪些线程需确认**——AOT 侧目前只实现了 dsound 线程，
  其余（DShow/MF/winmm 等）未实现。因此“多线程代码存在”已是事实，但“哪些线程在游戏正常路径可达”仍是**待核实项**。
- 对照：`apps/emulator-lift/docs/thread-model-feasibility.md` 也说明通用真线程/TSO 尚未实施、只开了音频相关线程
  （仅作为用户口径的旁证，旧 AOT 不作为新方案前提）。

### 2.5 指令形态与语料口径（方案 §3.1.2）

- **`.lst` 展开视图不完整**：AGE 展开 298,008 条指令；**另有 60,859 条在 COLLAPSED**（AGERC 17,340 展开 + 75,156 collapsed）。
  SSE2/MXCSR/`lock cmpxchg`/`fnsave/frstor/f2xm1/fsqrt` 等只在补齐后出现。清点口径必须是
  **`.lst` 展开 + 按 EA 从 PE 字节重解码 COLLAPSED**（并标线性扫描噪声）。
- **x87**：AGE 展开 **18,675 条 / 482 函数**（其中 `sub_*` 18,580 条）；算术+超越 4,818 条/247 函数；
  177 个“多步算术→落 4/8 字节”的扩展精度候选。`tbyte` 仅 8 条/3 个 CRT NaN helper；无用户级 10 字节 `long double` 对象。
  **x87→double 是用户 2026-12-17 确认的预期**；偏差仍需显式登记（原型实测：`sub_4B5A30` 低 32 位差 1；
  `sub_4C8D00` 最大绝对误差 8.3e-17、抵消区约 15.9 ULP）。
- **st0 跨函数 helper**：`__CI*` 97 个调用点 + `__ftol2*` 388 个 = **485**（AGE）；`__ftol2_sse` 0x4E82C0
  （st0 入 + `cvttsd2si`）、`__CIsqrt` 0x4E7F70（st0 入/出）等。`__CIsqrt` 链
  `0x4E7F70 → 0x4F2808 → 0x4E7F8D` 还跨 call 传 **EFLAGS.ZF**（0x4F2808 的 `cmp` 后 `ret`，0x4E7F8D 的 `je` 消费它）。
  建议按 CRT 数学 helper **内建/整体替换**，不逐函数翻译。
- **SSE/SSE2**：展开中 SSE=0（`movsd` 都是字符串）；collapsed 中 AGE 1,056 条/34 函数（`__pow_pentium4`、
  `_modf`、`_memcpy`/`_memset` 的 SSE2 chunk 等）、AGERC 41/10；MXCSR 22+12 条。
- **MMX**：AGE 950 条/28 个业务 `sub_*` 函数；无 AGERC；3DNow 0。clang 22 x64 用 `__m64`/`_m_*` 可编，
  codegen 落 XMM、仍发 `emms`。
- **`fldcw`**：AGE 94 条/16 函数，全部是 `fnstcw; or 0C00h; fldcw; fistp` 的编译器截断序列（无用户改精度/舍入）。
- **alloca**：10 个 `__alloca_probe` 为固定帧探测；**29 个 `__alloca_probe_16` 的 eax 是计算值**（真实动态 alloca，
  `0x4D9B28..0x4E3F28`，涉及 `sub_4D9AC0`/`sub_4E2130` 等）。合计 39 点/22 函数。
- **系统/特殊**：`cpuid` 1（AGE）/11（AGERC）、`rdtsc` 0/4、`int 3` 1/8、`pause` 3/0；无 `sysenter/syscall`、
  `in/out`、`hlt/cli/sti`、`fxsave/fxrstor`、fence、bswap/bsf/popcnt/lzcnt/tzcnt；无 8/16 位 `div`。
- **AGERC `/RTC`**：`__RTC_CheckEsp` 938、`_RTC_CheckStackVars` 37、`_RTC_framedesc` 64、`rep stosd` 87；
  这些依赖 guest ESP/EBP，翻译时须识别/丢弃或映射（AGERC 研究后处理）。

### 2.6 函数边界 / 调用 / 地址来源 / shim（方案 §1.5、§1.10、§3.1.4/5）

- **函数发现**：AGE `proc near` **3813**；`COLLAPSED FUNCTION` **1683**（含 328 个 `j_*` import thunk）；
  `START OF FUNCTION CHUNK` **502**（97 个多 parent，最多 17；例 `0x401C90` 13 parents）；`COLLAPSED CHUNK` 122。
  AGERC proc 221、collapsed 1478。
- **非 proc 入口**：vtable 指向 proc 内的 adjustor `loc_4D6E80`/`loc_4D6E70`（`sub_4D6E60` 内；vtable 0x52F7D4/0x52F7D8）、
  数据表指向 `loc_487BF0`、`_atexit` 回调 `loc_51C310/51C340/51C370`（独立函数，只是 IDA 没标 proc）、
  runtime helper（`__ftol2_sse_excpt`/`fFMOD`/`__rttospopde` 等无 proc label）。此外 21 个“proc 外真代码块”。
- **中段进入**：机器码解码 `call rel32` 目标只有 procStart 与 collapsed（**call 到中段=0**）；`jmp` 到别的 proc 中段仅 3 处，
  全是 `sub_412290` 同一逻辑函数的 EH 路径；switch 跳表 56 站点/62 表/473 目标全在本函数内。
  结论：方案“唯一规范化中段进入是 EH”在**按逻辑函数**口径下成立；入口集合须从 proc 扩到
  **address-taken 目标 ∪ EH chunk/funclet ∪ shim 合成 handle**。
- **间接目标来源**（`.lst`/机器码解码）：AGE `call rel32` 到 proc 11752 + collapsed 4226；`call [IAT]` **1457**；
  `call reg` **3028**（约 2631 来自 `[reg+disp]` 对象/vtable，167 来自 IAT 槽，**36 来自 call 返回值**
  （GetProcAddress/EncodePointer 等））；`call` 非绝对 r/m 3043；`jmp` 间接约 88。
  vtable 323 个、2427 个条目（4 个指向 proc 内 adjustor；大量命名/多名单）；IAT 槽初始值是宿主导入地址
  （如 `0x51D1AC=0x001C1B92`），lift 后必须是合成 `guest_fn32`。⇒ **不能只靠静态 EA 表**，需运行期合成 handle 表 + ABI 标签。
- **调用约定/ABI**：`retn` 2617 / `retn imm` 2971（约 53% 带栈清理）；`.c` 中 `__thiscall` 7282、`__stdcall` 3014、
  `__cdecl` 799、`__fastcall` 26、`__usercall/__userpurge` 122/42（Hex-Rays 推断，不可全信）；
  varargs 68 处（`sub_4BFD50` 等，MSVC x86 `va_list` = 指向首个变参槽的 32 位指针；`wsprintfA` 61 个调用点）；
  sret/浮点返回需全量枚举（原型已发现 `sub_4CF190` 实际返回 double、`sub_407540` 实际返回 `EDX:EAX` 64 位）。
- **shim/COM**：AGE 310 个导入/18 个 DLL（KERNEL32 145、USER32 62、GDI32 23、WINMM 20、d3dx9_43 19、ole32 9、MF 7…）；
  AGERC 150 个导入/7 个 DLL。调用形态三种：`call [IAT]`、import thunk、IAT 槽装寄存器后 `call reg`。
  COM 创建点 `CoCreateInstance` 13 处、`Direct3DCreate9`/`Direct3DCreate9Ex`；vtable 调用
  `mov eax,[obj]; mov ecx,[eax+off]; call ecx`；WndProc（0x4B92F0）、`EnumFontFamiliesExA` 回调（`Proc` 0x45EAC0）、
  winmm `fptc`（0x4D5E40）、`_set_se_translator`（0x4539B0）、`_set_new_handler`（0x453A00）、`_atexit` 回调。
  guest 结构里的函数指针/回调都是 32 位 guest 值；host COM vtable 也必须物化在 4G arena（guest 直接读槽）。
- **跨模块**：AGE 静态导入无 AGERC；`sub_48E730` 在运行期 `LoadLibraryA("AGERC.DLL")` + `GetProcAddress`
  3 个导出（`_GetInstance@0`/`_ShowDialog@12`/`_OperateMenu@16`），存对象字段。AGERC 磁盘/语料不同源（§5）。

### 2.7 关键子形态

- **2 个 `fuzzy-sp` 函数**：`sub_479A80`、`sub_4B0360`（`and esp,-16`、读 `[ebx+4]` retaddr、`.c` 自报 bad sp）。
  超出常规 MSVC 帧，需机械识别/单独评估（不是 setjmp，但接近 context save）。
- **GS cookie**：`xor reg, ebp` 1520、`call sub_4E73EB` 1145、`dword_559A68` 954；cookie 用 EBP 数值参与异或，
  但只在函数内自洽比较；可识别后丢弃或用稳定 frame handle 替代（原型 io-control/system-lib 验证）。
- **栈上取址**：`lea reg,[ebp±…]` 7073 处（其中 `lea [ebp+arg]` 833 处）；`&local`/`&arg` 是高频现实；
  varargs、EH 可见对象、返回槽也要物化。
- **`__alloca_probe`**：见 §2.5。
- **RTTI**：`___RTtypeid` 调用点 `0x4C87EF`、`___RTDynamicCast` `0x4C8815`（均在 `sub_4C87B0`，Concurrency 调度器相关）；
  `??_R0` 1334、`??_R4` 659；可达性待核实。
- **`std::exception_ptr`/`current_exception`**：只见定义/内部符号，无业务调用证据（待核实）。

### 2.8 内存分配

- `operator new` 0x4E7D0D → `_malloc` 0x4EA519 → IAT `HeapAlloc` 0x51D254；`_free` → `HeapFree` 0x51D258；
  `__heap_init` 0x4FA2DD 调 `HeapCreate`。均 guest 静态 CRT 代码，后端是 Win32 Heap API（shim）。
- 业务直接调 Win32：`GlobalAlloc` **27**、`GlobalFree` 36、`LocalAlloc` 8、`LocalFree` 1、`VirtualAlloc` 5、
  `VirtualFree` 7、`VirtualProtect` 1、`CoTaskMemAlloc` 5、`CoTaskMemFree` 3。
- 失败语义：`_set_new_handler(sub_453A00)` 于 `0x4122D8`，`sub_453A00` 抛 `BadAlloc_Exception`；
  CRT 内部无 handler / `__ExceptionPtr` 路径抛 `std::bad_alloc`（33 个 throw 点）。
- 无 `_aligned_malloc/_aligned_free/_mm_malloc` 调用证据；`HeapAlloc` 8B、`VirtualAlloc` 64KB 对齐需 shim 保持。

---

## 3. 方案需要修改/细化的条目（审计结论，不改策略）

> 详细清单见 `docs/05-redesign/2026-12-17-lift-plan-audit/review-r1-plan.md` §4/§5/§8；以下按方案章节列出实现前必须落地的合同。

| 方案处 | 要求 |
|---|---|
| §0 / §1.1 | 增加**地址空间/句柄命名空间**：`guest_addr32`（arena 内偏移）、`guest_fn32`（EA/合成函数 handle）、`win_handle32`（内核对象）、模块 handle、host 指针分离；低 32 位 = handle 只对 arena 对象；模块按原 imagebase 装载（或定义重定位规则）。 |
| §1.2 | 增加**签名/ABI 合同**：参数类/个数、返回类（sret、64 位 EDX:EAX、float/double st0）、varargs、thiscall/fastcall/stdcall、`ret n`；必须从调用点 + 函数体 + 寄存器 liveness 推断/校验，不能只靠 `.c`/IDA；表项带 ABI 标签；未知间接调用有 canonical fallback。把 CRT 数学/转换 helper（`__CI*`/`__ftol2*`）列为内建/整体替换。 |
| §1.3 | **栈机制：优先 host 栈在 4G arena**（原方案 §1.3）：host RSP 位于 arena，取地址局部低 32 位天然是 handle，避免为 escape 局部维护平行 ESP 与边界读写。需先做平台实验（Windows x64 的 TEB StackBase/Limit、`__chkstk`/guard、C++ EH/SEH 展开、线程栈/回调）；只在证明有阻塞的子情形 fallback 到 OS 栈 + 显式物化（此时 arena 侧 frame/parallel stack 的成本是真实的，不能当零成本）。其余：物化条件 = 取址 ∪ EH 可见 ∪ varargs/alloca/返回槽/按值结构体/编译器临时；chunk→owner；GS cookie/`fs:0`/EBP 丢弃或映射；动态 `__alloca_probe_16` 的 lowering 或 abort；AGERC `/RTC` 识别丢弃；`fuzzy-sp` 2 函数单列。 |
| §1.4 | 撤回“唯一简单线程”；写 guest 线程 = host 线程、每线程 `thread_local` ctx/guest 栈/TLS/last error/异常 translator/FP temp、同步 shim 清单、内存序/原子/volatile。具体线程清单待确认（§5）。 |
| §1.5 | 函数发现规则（proc ∪ collapsed ∪ address-taken ∪ EH chunk/funclet ∪ 非 proc 入口）；chunk→owner/共享 chunk 按父函数生成；入口集合与函数表；**运行期可注册的合成函数 handle**；IAT/vtable/COM/GetProcAddress/EncodePointer/跨模块导出；miss/中段入口响亮 abort；区分函数内 switch 与跨函数中段。 |
| §1.6 | 业务自定义 EH 是主线；去掉“只 stdlib/固定模式”和“Quit 是 SEH”；EH 元数据→host try/catch/RAII 的映射；`nIPMapEntries=0` 的状态槽/CFG 恢复；同帧 cleanup+catch；共享 FuncInfo/chunk；CTA/基类/`dispCatchObj`/rethrow/exception_ptr；host 异常与 guest 异常隔离；SEH→C++ 桥（OS SEH 捕获、guest x86 CONTEXT、guest 故障源映射、`RaiseException` 路径）。 |
| §1.7 / §3.2 | x87→double 已由用户确认（2026-12-17）；需按 `AGENTS §12.6` 作为显式裁决留痕；SSE2/MXCSR、`fldcw` 截断、st0 helper、MMX 内建/helper、宿主 FP flags（`-ffp-contract=off`、禁 fast-math、不用 host `long double`）。 |
| §1.8 | 指令清点包含 COLLAPSED 的 PE 字节重解码；生成 pipeline/输入 pin/覆盖清单/诊断 abort（EA+函数+原因）/增量/构建；运行期不解释 guest 指令的 invariant；旧机制/旧读数的重定义。 |
| §1.9 | `type_info`/RTTI/dynamic_cast 的边界；CRT/STL“翻译还是替换”的判据；`__CxxThrowException`/`__CxxFrameHandler3`/`_set_se_translator`/new handler/RTTI/startup 逐项决定；host 容器不得承载 guest 对象。 |
| §1.10 | shim ABI 合同（32 位 handle、访存 helper、回调签名、异常/停止/线程/重入、COM vtable）；分配器三层（Win32 Heap/Global/Local/Virtual/CoTaskMem shim；guest CRT malloc/new；失败语义）；线程/同步 shim；`LoadLibrary`/`GetProcAddress`/模块句柄；GIL/锁与线程安全。 |
| §3.1 / §3.2 | 变成 gate matrix：每项给工具/命令/读数/通过判据/输出文件；补模块装载、线程/TLS、varargs/alloca、EH/SEH、验收 oracle；把仍待定的（SEH 桥、RTTI、验收 oracle、动态 alloca）写进 §3.2。 |

### 3.1 栈/物化复核（2026-12-17 用户意见）

- 用户指出：很多函数把栈变量地址传给子函数；若宿主栈不在 arena，就必须为这些 escape 局部维护 arena 帧，
  等价于一个平行 ESP；即使值被 SSA 到寄存器，在函数边界也要物化/回读。这些额外成本正是新方案要避免的。
- 复核：该意见成立。审计最初的“OS 栈 + 按需物化”是从平台风险出发的保守建议，没有把这项成本计入。
- 结论：**优先 host 栈在 4G arena**（原方案 §1.3）：host RSP 本身位于 arena，取地址局部自然有 handle；
  普通局部继续 SSA/寄存器。每个函数只在“取址/被观察”的局部上花 native C++ 本来就会花的栈内存，
  不需要 guest ESP/EBP 状态，也不需要在函数边界做通用的额外物化。
- 代价转移到**平台适配**（不是每个函数的额外成本）：TEB StackBase/Limit、栈探测/guard/overflow、
  C++ EH/SEH 展开、每 guest 线程栈、host 回调、跨平台。
- 仍需局部处理的例外：EH funclet 按 guest frame offset 访问、varargs、alloca/VLA、`fuzzy-sp` 2 函数、
  GS cookie/`fs:0`；这些需要 guest frame 布局映射/特殊处理，不应推广为所有局部都走平行栈。
- 下一步：做 win64 最小实验（在 4G 对齐 arena 内建栈、切 RSP、设 TEB 栈界，测试大帧 `__chkstk`、C++ throw/catch
  跨帧、host 回调、多线程、栈溢出/guard）；结果写入后续记录。若失败，再评估 fallback 的具体范围（而不是全量物化）。

**明确不需要再裁决的**（用户 2026-12-17）：
- x87 80→double 是预期（不是“要不要支持 80 位”的悬案）；按偏差登记即可。
- AGERC：后续独立研究（本轮不阻塞；方案里写明它是第二个模块/延后项即可，不能默认为纯 stub）。

---

## 4. 原型验证结果（2026-12-17，实编译/实运行）

> 原型是**手工逐指令 lowering / 小脚本生成**，不是完整翻译器；目的是验证方案的生成形态与运行时合同。
> 每个区域的验证报告在 `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/<area>/REPORT.md`；有逐函数对照。
> 原型源码/测试/脚本/编译产物/运行日志/生成物均属于临时验证资料，未入库。
> 五个原型均为 win64（clang 22.1.2）真实可执行；父级复跑过 build/run。

| 区域 | 选取函数（EA） | 实测 | 关键验证/发现 |
|---|---|---|---|
| 系统库 / CRT / ABI | `__ftol2_sse` 0x4E82C0、`__CIsqrt` 0x4E7F70、`_memset` 0x4E7400、`operator new` 0x4E7D0D、`_malloc` 0x4EA519、`_free` 0x4EA462（+`__callnewh`/`_set_new_handler`） | **135 checks, 0 failures** | 4G arena base `0x100000000`、`base+handle` 低 32 位=handle；未提交访问=OS AV `0xC0000005`；st0 helper 必须内建；`__CIsqrt` 链跨调用 ZF；`_memset` chunk 入口 0x4F1055（不是 0x4F10B5）、chunk→owner；new/malloc→HeapAlloc shim、失败→BadAlloc_Exception（ThrowInfo 0x544044/vftable 0x51DD7C）；Encode/Decode handle 往返 |
| 渲染 / 数学 / 音频 | `sub_4C8D00`（fcos）、`sub_44AD70`（MMX）、`sub_4B5A30`（x87 截断）、`sub_4CF190`（fpatan，+helper 0x4CF130） | **100 checks, 0 failures**；4C8D00 max abs 8.3e-17 | x87 全 SSA double、无 per-thread 状态；MMX `__m64` 可编、codegen 落 XMM、`emms` 仍发；`fldcw` 截断序列降 helper；签名必须验调用点（4CF190 实际返回 double）；EFLAGS 跨 x87/mov 的活跃性；80→double 偏差可观察（用户已确认预期） |
| IO / 控制 / vtable-COM | `sub_4BFD50`/`sub_4BFDA0`（varargs）、`sub_401080`（FPO this）、`sub_418B90`（switch）、`sub_403240`（adjustor）、`sub_407540`（COM/CoCreateInstance） | **135 passed, 0 failures** | varargs 参数区/`va_list` 物化；switch 9 表项+default；`sub_403240` 在次级虚表 `_2`（0x51D8BC slot1）而非主虚表；COM vtable 在 arena、槽为 32 位合成 handle；IAT 槽须合成 `guest_fn32`；`sub_407540` 64 位 EDX:EAX 返回，`.c` 类型/寄存器参数不可靠 |
| C++ EH / SEH | `sub_401100`（cleanup-only + 54KB 帧 + alloca + GlobalFree）、`sub_4B5090`（typed catch）、`sub_4539B0`（SEH translator）、`sub_4EF04C`（`__EH_prolog3` cleanup）、`_WinMain` catch 切片 | **68 passed, 0 failed** | cleanup-only→host RAII/unwind；typed catch 按 guest TypeDescriptor 名匹配 + `dispCatchObj` 复制；`SE_Exception` 828B 构造/字段保留；`__EH_prolog3` 映射；共享 FuncInfo 按父函数生成；**动态 `__alloca_probe_16` 29 处**；SEH 桥需 guest 故障合成/guest x86 CONTEXT |
| 线程 / 回调 / 动态句柄 / 跨模块 | `sub_4025F0` 0x4025F0 + `StartAddress` 0x402380；`sub_4B5AA0` 0x4B5AA0；`sub_4CFB20` + `fptc` 0x4D5E40；`sub_5080CC` 0x5080CC；`sub_48E730` 0x48E730 | **5 组测试 0 failed**（含负对照） | 真实 host 线程（tids 2/3/4/5）、61 事件等待循环、`CREATE_SUSPENDED`/`ResumeThread`/priority、timer 回调 stdcall 5 参、合成函数 handle `0x7FFE…`、Encode/Decode、AGERC 3 导出句柄路径；负对照（改一行参数）能红 |

当时的复跑命令（父级已执行；原型脚本未入库，以下仅作记录）：

```powershell
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\build_run.ps1            # 135 checks, 0 failures
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\render-math-audio\build.ps1
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\render-math-audio\run.ps1          # 100 checks, 0 failures
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\io-control\build.ps1
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\io-control\run.ps1                  # 135 passed, 0 failed
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\eh-seh\build.ps1
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\eh-seh\run.ps1                      # 68 passed, 0 failed
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\threads-dynamic\build.ps1
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\threads-dynamic\run.ps1             # 0 failed
```

**原型没有验证/限制**：

- 完整程序装载/CRT 初始化/真实 `WinMain` 端到端（原型都是函数级 harness；全局量按 EA 物化片段）。
- “宿主 RSP 切进 arena”未实验；本轮原型按 OS 栈 + 显式物化做，**但这不是最终推荐**（见 §3.1）；该实验已列为下一步优先项。
- 真实硬件 SEH/AV → translator → `catch(SE_Exception)` 完整链路（原型用合成 `_EXCEPTION_POINTERS`）；
  guest 故障源映射/x86 CONTEXT 合成仍需设计。
- 多线程下异常/TLS/每线程 translator 的生命周期；guest 懒初始化竞态。
- AGERC 真实代码翻译/执行（原型只用预置桩模块走句柄路径）。
- 完整 EH 语义（基类 CTA/多继承 catch/rethrow/异常对象析构/exception_ptr/同帧 cleanup+catch）。
- `__alloca_probe_16` 动态 alloca、`fuzzy-sp` 2 函数、RTTI/dynamic_cast 路径可达性。
- 宿主/guest 浮点最终可接受性（用户已定 x87→double 为预期；业务数值差异未做游戏路径 A/B）。

---

## 5. 用户裁决与后续

### 5.1 本轮用户裁决（2026-12-17）

1. **x87→double**：是预期；不再作为“是否要保留 80 位/控制字”的悬案。按 `AGENTS.md §12.6` 做显式偏差登记即可。
2. **AGERC**：情况复杂，**后续独立安排研究**；本轮不要求给出结论。已确认的事实（供后续研究）：
   - `.lst` 源 sha `F48D1C0F…297F4`（Debug/unpacked），磁盘 `corpus/assets/agerc/AGERC.DLL` sha `6241DE66…F977A`
     （改文案 install），代码段助记符约 99.93% 对齐，数据/文案可能不同；
   - 3 个导出的实现 EA：`_GetInstance@0_0` 0x10034D50、`_ShowDialog@12_0` 0x10034D90、`_OperateMenu@16_0` 0x10034DF0；
     `_GetInstance@0` 只是返回 hInstance，后两个进入真实 UI/对象代码，不能默认纯 stub；
   - AGERC 自身无 `CreateThread`/`timeSetEvent` 调用证据；`/RTC` 检查依赖 guest ESP/EBP。
3. **线程**：必须用**真线程**；具体哪些线程真实存在/可达仍需确认。已知：
   - 代码路径：DirectSound 线程（`_WinMain` 启动链 → `sub_4B5CF0` → `0x4B5FE4`）、DShow 异步 pin（`0x40261A`）、
     MF session（`0x47B407`）、winmm `timeSetEvent`（`0x4CFB61`）、CRT/ConcRT 内部线程；
   - **AOT 侧目前只实现了 dsound 线程**，其余（DShow/MF/winmm 等）未实现（用户口径；`apps/emulator-lift/docs/thread-model-feasibility.md`
     也说明通用真线程/TSO 未实施、只开了音频相关线程）。
   ⇒ 不能把“静态上出现 CreateThread/取址”直接等同于“正常游戏路径必然运行这些线程”；需逐条确认可达性，
   再决定新方案要不要支持哪些线程/同步原语。
4. **栈/物化复核意见（2026-12-17）**：按需物化会引入 arena 侧平行栈（平行 ESP/guest frame pointer），并在函数边界产生
   物化/回读；这不是本次 redesign 想消除的额外成本。栈机制应**优先 host 栈在 4G arena**（原方案 §1.3），
   平台可行性再做实验；只在实验证明阻塞的局部范围 fallback。详见 §3.1。

### 5.2 仍待裁决/确认（未在本轮解决）

- **线程清单与可达性**：DShow 异步 pin、MF session、winmm 定时器、CRT/ConcRT 内部线程各自在正常游玩中是否触发、
  是否属于主流程；与 AOT 现有 dsound 实现的差异；新方案的首版支持范围。
- **SEH→C++ 桥**：是否保留 `_set_se_translator` 行为（需要宿主故障捕获 + guest x86 CONTEXT 合成 + 访存 helper
  故障语义）；若不保留，明确写成显式行为差异。
- **程序装载 / CRT 启动 / `WinMain` 入口**：完整模块映射、重定位、IAT、静态初始化、`_set_se_translator`/
  `_set_new_handler`/atexit、动态模块句柄；AGERC 在其中的位置（后续研究）。
- **栈机制**：host 栈在 4G arena 的平台可行性实验（TEB StackBase/Limit、`__chkstk`/guard、C++ EH/SEH 展开、
  每 guest 线程栈、host 回调、栈溢出）；结论出来前不决定物化 fallback 的范围。
- **ABI 签名合同**：全程序签名推断 vs canonical fallback（影响 §1.2 的“真 host ABI 函数”措辞）。
- **验收 oracle**：旧解释器已删；旧 AOT 是否可作测试专用差分参考、或需要新参考执行器。
- **RTTI / dynamic_cast**：`___RTtypeid`/`___RTDynamicCast` 所在 Concurrency 路径是否可达；若可达需策略/abort 边界。
- **`__alloca_probe_16`（29 点）**：动态 alloca 的 lowering 或 abort 边界；`fuzzy-sp` 2 函数的具体处理。
- **主路径/多线程下的异常对象、TLS、per-thread translator 生命周期**。

### 5.3 建议的下一步

1. **先做栈机制的最小实验**（host 栈在 4G arena vs OS 栈 + 物化）：4G 对齐 arena 内建栈、切 RSP、设 TEB 栈界，
   测试大帧 `__chkstk`、C++ throw/catch 跨帧、host 回调、多线程、guard/overflow；结果决定 §1.3 最终写法。
   当前优先按 §3.1 采用 host 栈在 arena。
2. 把 §3 的“前提修正/合同补充”并入方案（至少线程、EH/SEH、函数入口集/函数表、ABI 签名、程序装载、
   物化/栈、x87 预期登记、AGERC 延后说明）；**不要按当前文字直接进入完整实现**。
3. 单独立一条**线程清单/可达性调查**（按 §5.2 第一项）；可先以 AOT 现有 dsound 线程为准，逐一核对 DShow/MF/winmm/CRT 线程。
4. 单独立一条 **AGERC 研究**（源 pin + 翻译/只 shim/不可达 + `/RTC` 处理）；本轮不阻塞。
5. 决定 SEH 桥、验收 oracle、RTTI 边界与动态 alloca；再开实现。

---

## 6. 文档索引（审计附件，已入库）

- 附件说明：`docs/05-redesign/2026-12-17-lift-plan-audit/README.md`
- Review 报告：
  - `docs/05-redesign/2026-12-17-lift-plan-audit/review-r1-plan.md`（设计评审/A/B 类清单）
  - `docs/05-redesign/2026-12-17-lift-plan-audit/review-r2-eh-threads.md`（EH/SEH、线程/TLS、CRT/分配器）
  - `docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md`（指令清点、x87/SSE/MMX、collapsed）
  - `docs/05-redesign/2026-12-17-lift-plan-audit/review-r4-calls.md`（函数边界、调用/取址、shim/COM）
- 原型验证报告：
  - `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/REPORT.md`
  - `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/render-math-audio/REPORT.md`
  - `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/io-control/REPORT.md`
  - `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/REPORT.md`
  - `docs/05-redesign/2026-12-17-lift-plan-audit/prototype/threads-dynamic/REPORT.md`
- 审计文档（本文件）：`docs/05-redesign/2026-12-17-lift-plan-audit.md`

> 原型源码/测试/脚本、一次性分析脚本、编译产物、反汇编提取、运行日志、生成 JSON/汇编等均未入库：
> 它们只是 2026-12-17 验证时的临时材料，不属于需要长期保存的文档。

> 本文件只记录 2026-12-17 的审计结论与用户裁决；方案后续修订、线程/AGERC 的独立研究另行开日期化文件或需求单。
