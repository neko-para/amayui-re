# 程序装载 / CRT 启动 / `_WinMain` 入口 / 动态模块 — 只读核实报告（2026-12-17）

> 只读核实；目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
> （sha256 `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`，PE32 x86，
> 1,746,944 B；`objdump -p` 与 `pe.mjs` 独立读到同一组头字段）。
> AGERC 只核到**装载 / 导出 / 句柄**层，不研究内部 UI/地图语义。
>
> **★ 平台口径（按 `.tmp/redesign-verify/context.md` 2026-12-17 更正）**：win x64 与 macOS arm64
> **同样重要**，没有「优先 x64 / 优先 win」的说法。本报告用 `[已核]` 标只读读到的静态事实（平台无关）；
> 运行期结论一律按「哪一端实测的」分开，且把「必须两端成立」单列进 §1.8 的缺口清单。
> 本轮没有在任一宿主上运行产品/游戏；涉及运行期的都进 §2。
>
> 标签口径：`[已核]` 本次独立读到/机械验证 · `[推断]` 从已核事实推出 · `[待核]` 没核到。
>
> **修订（2026-12-17 12:47）**：按 lead 的交叉复核，修正 CRT TLS 索引计数：CRT **至少两个 OS 索引**
> （`0x55A234` getter 槽 + `0x55A230` PTD 槽；FLS 正常路径 / TLS 回退；两者都需每线程语义），
> `0x55EF58`（IDA `dwTlsIndex`）是 **ConcRT SchedulerBase** 的索引、不是 CRT 的。
> 见 §1.6 / §1.8.2 J / §1.9；其余结论不变。

## 0. 结论摘要（先看这个）

| # | 待确认问题 | 结论（一句话） | 关键证据 |
|---|---|---|---|
| 1 | PE 头 / 入口 / 镜像基址 | `[已核]` ImageBase `0x400000`，entry RVA `0xEDBDE` → **EA `0x4EDBDE`**（符号 `start`，10 B）；PE32、Linker 10.0、Subsystem=2(GUI)、OS/Image/SubsystemVersion 5.1；**无 `.reloc`、无 DYNAMIC_BASE** | `pe.mjs`（sha 一致）；`objdump -p`（同值）；入口字节 `E8…E9…` |
| 2 | 节表 / 权限 | `[已核]` 8 节；`.text` (=`0x401000..`) 与 `poly` **RWX**；`.data`/两个无名节 RW；`.rsrc`/`.edata`/`.idata` RW；`sec5` RawSize 0（BSS） | `pe.mjs` 节表；`chars 0xE0000060` |
| 3 | 审计说法 `.text RWX / 无 .reloc / 无 debug dir` | `[已核]` 全部成立；**另外**：TLS 目录、LoadConfig、Exception、BoundImport、DelayImport、CLR 目录均为 0；导出目录有 1 个导出 | `pe.mjs` DataDirectory 0..15；`objdump -p` |
| 4 | 导入表 | `[已核]` **18 DLL / 310 函数**（307 按名 + 3 按序号：OLEAUT32 #8/#7/#9）；328 个 thunk 槽（含 18 个 NUL 终止）= 区间 `0x51D000..0x51D520`；18 个描述符的 OriginalFirstThunk **全为 0** | `pe.mjs`/descriptor 扫描；`objdump -p` 同值 |
| 5 | IAT 初始值与旧说法 | `[已核]` 文件里 IAT 槽装的是**hint/name RVA**（如 `0x51D1AC=0x001C1B92` → `OutputDebugStringA`）或 ordinal 标志；**不是**「宿主导入地址」（审计 §2.6 的措辞不准确） | `pe2.mjs 0x51d1ac`；descriptor 扫描 |
| 6 | 入口 → CRT → `_WinMain` 调用链 | `[已核]` `start` → `__security_init_cookie`(0x5044C4) → `__tmainCRTStartup`(0x4EDA71) → 逐项 CRT 初始化 → push 4 参 → **`_WinMain@16`(0x4BA890)** | `csdis`/`annot.mjs` 0x4EDBDE / 0x4EDA71；分步表见 §1.2 |
| 7 | 安全 cookie / 堆初始化 | `[已核]` cookie 全局 `0x559A68`(/补 `0x559A6C`)，默认 `0xBB40E64E`，种子取 GetSystemTimeAsFileTime/GetCurrentProcessId/GetCurrentThreadId/GetTickCount/QueryPerformanceCounter；检查值 `0x4E73EB`；堆由 `__heap_init`→`HeapCreate(0,0x1000,0)`（调用点 0x4FA2DD） | `csdis` 0x5044C4 / 0x4FA2D4；`pe2.mjs 0x51D0D8` |
| 8 | C / C++ 静态初始化 | `[已核]` 两个表在 `.data`：C 初始化器 **7 个**（`__initterm_e(0x51D568,0x51D588)`）；C++ 初始化器 **16 个**（`__cinit` 内直接循环 `0x51D520..0x51D564`）；另有 9 个 atexit 回调（全局析构/清理）+ `__cinit` 注册的 1 个 + 惰性 1 个 `_atexit` | `tables.mjs`；`annot.mjs`/`csdis` 0x4EE154；每个初始化体见 §1.3 |
| 9 | `_set_se_translator` / `_set_new_handler` | `[已核]` 0x4122CE/0x4122D8 在 **`sub_412290`** 内，**不是 CRT 启动**；`_WinMain` 在 0x4BB517 调它；同一个函数在 0x41389C/0x4138A3 把它们**清回 NULL** | `annot.mjs` 0x412290；`annot.mjs` 0x41389A；`csdis` |
| 10 | `_WinMain` 真实形态 | `[已核]` 符号 **`_WinMain@16`**（0x4BA890，`int __stdcall(HINSTANCE,HINSTANCE,LPSTR,int)`，`retn 10h`）；正常返回 0（0x4BB5F6），部分早退返回 -1（0x4BA917）；入口参数：hInstance=0x400000、hPrevInstance=0、lpCmdLine=`__wincmdln` 返回、nShowCmd=STARTUPINFO 或 10 | `.lst` 0x4BA890；`annot.mjs`/`csdis` 0x4EDB7E..0x4EDB86 |
| 11 | Quit / cleanup 路径 | `[已核]` WndProc(0x4B92F0，无 EH) WM_DESTROY → `PostQuitMessage(0)`@0x4B9691；`sub_412290` 的 GetMessageA 返回 0 → throw `Command_Exit_Exception`@0x4123C4 → catch@0x413551 → 清 translator/new_handler、SendMessage(WM_CLOSE)@0x4138C2 → **返回到 `_WinMain` 0x4BB51C**；`_WinMain` 的 `catch(...)` 0x4BB564 只包住**退出后的 delete/清理段**，不是“Quit 本身” | `annot.mjs` 0x412370/0x413551/0x41389A；EH 表 0x54AB0C/0x54AAF8/0x54AAE8；`annot.mjs` 0x4BB51C |
| 12 | `_WinMain` 路径装载 AGERC | `[已核]` 正常路径**必需**：`sub_48E730`@0x48E74B `LoadLibraryA("AGERC.DLL")` → 失败 MessageBox 返回 0 → `_WinMain` 0x4BA936 跳到 0x4BAB77 退出；成功取 3 个导出存 `[RCDLL+8/+0Ch/+10h]`（HMODULE=`+4`），并用 `GetFileVersionInfo*` 读 `[RCDLL+0x14]` | `annot.mjs` 0x48E730；`pe2.mjs`（AGERC 导出 21 个）；`agerc-image.md` 交叉核对 |
| 13 | AGERC 出口真实实现 | `[已核]` 导出表 21 个；AGE 取的 3 个在导出表里是 5 字节 `jmp` thunk：`0x10033121→0x10034D50`、`0x10033446→0x10034D90`、`0x10032A69→0x10034DF0`（与审计 §5.1 的“实现 EA”一致） | `pe2.mjs` on AGERC；`csdis` on AGERC 这三个 EA |
| 14 | 反向依赖：AGERC → AGE | `[已核]` **审计没提**：AGE.EXE 有 1 个导出 `_GetClassObject@4`@0x4B52F0；AGERC 的 `_DllMain@12` 0x10034CA0 在 `DLL_PROCESS_ATTACH` 里 `GetModuleHandleA(NULL)` + `GetProcAddress("_GetClassObject@4")`，存 AGERC 全局；AGERC 的 `_OperateMenu@16`（0x10034E19/0x10034E40）与 0x10038330 又用 `"AGE:reg"` / `"AGE:IAGEService"` 调它 | AGERC `.lst` 0x10034CDE..0x10034D06、0x10034E19/0x10034E40、0x10038360/0x10038387；`tables`/`pe2` 的 AGE 导出目录 |
| 15 | 其他动态模块调用点 | `[已核]` 至少 **21 次 LoadLibraryA + 2 次 LoadLibraryW**（含通过 `edi` 间接的 KERNEL32/COMCTL32）；得名系统 DLL 之外还有 **2 处 DLL 名来自引擎字符串表**（0x422A30 / 0x42FF36，旧文档称由剧本数据指名）；`GetProcAddress` 展开层 31 处 + 折叠层至少 4 处（`__mtinit` 的 FlsAlloc/FlsFree/FlsGetValue/FlsSetValue） | `callsites.mjs`（含 EA/函数/字符串）；`csdis` 0x4F0CE5；`platform-effort.md` §3.9 |
| 16 | TLS / TEB | `[已核]` **无 PE TLS 目录 / 无 TLS 回调**；`fs:` 只出现 2293 次且全是 `fs:0`（SEH 链），无 `fs:2C`；CRT `__mtinit` 优先动态解析 **FLS**（FlsAlloc/FlsFree/FlsGetValue/FlsSetValue），失败回退 Tls*；CRT **至少两个 OS 索引**：`0x55A234`（TlsAlloc@0x4F0D86，每线程缓存 FLS/TLS getter 函数指针）与 `0x55A230`（FlsAlloc(callback=0x4F0B48) 或 TLS fallback，保存 PTD）；`0x55EF58`（IDA `dwTlsIndex`）是 **ConcRT SchedulerBase** 的索引，不是 CRT 的 | `pe.mjs` dir[9]=0；`grep -oE 'fs:...'`；`csdis` 0x4F0CE5/0x4F0D86/0x4F0E06；`pe2.mjs`；交叉核 `.tmp/redesign-verify/tls-lifecycle.md` |
| 17 | 退出 / atexit 顺序 | `[已核]` `doexit`(0x4EE1EB) 先跑 atexit 链（0x55F2F0..）→ 数组 `0x51D58C..0x51D59C` 的 3 个前终止函数（0x4EC889/0x51309D/0x4EDF42）→ 空表 `0x51D5A0..0x51D5A4` → `ExitProcess`(0x4EE0E4，IAT 0x51D224)；`_WinMain` 0/-1 由 CRT 的 `_exit`(0x4EE32B) 传入 | `csdis` 0x4EE1EB/0x4EE0D3；`pe2.mjs 0x51D224`；`annot.mjs` 0x4EDB8E |
| 18 | 当前仓库可对照的旧事实 | `[已核]` 旧 AOT 从 `entry_ea`（0x4EDBDE）执行 guest CRT、固定基址不重定位、IAT 绑到 shim 桩；PE 载入/布局/模块 shim/AGERC 装载都已有实现与文档（**旧机制不自动继承**，见 §1.7） | `image.cpp`、`agerc_load.cpp`、`aot_host.cpp:313`、`kernel32_process.cpp`、`docs/03-emulator/*` |
| 19 | 仍需运行期确认 | `[待核]` AGERC.DLL 实际查找/装载、DllMain 回调、图标/菜单/版本、脚本指名的动态装载、DSOUND/DDRAW/dwmapi/COMCTL32/OleAut32 的可选导出、两端宿主各自的 Win32 模块 API 语义 —— 详见 §2 | 静态可达 ≠ 运行期可达；本机只读、未运行 |

---

## 1. 逐项核实

### 1.1 PE 头、入口、节表、权限、目录、导入/导出、TLS、资源

**命令（2026-12-17）**：

```bash
node .tmp/redesign-verify/startup-loading/pe.mjs                 # 头/节/导入/TLS/debug（输出 pe-out.txt）
node .tmp/redesign-verify/startup-loading/pe2.mjs <PE> <EA...>   # IAT/导出/thunk 解析
node .tmp/redesign-verify/startup-loading/pe3.mjs <PE>           # 资源树 + 目录
objdump -p corpus/assets/age/AGE.EXE__dumped.sectfix.EXE         # 系统工具交叉核对
```

- **`[已核]` 头**：`MZ`/`PE`，`e_lfanew=0x110`；`Machine=0x14C`；`NumberOfSections=8`；
  `SizeOfOptionalHeader=224`；`TimeDateStamp=0x58D91FE8`（2017-03-27T14:21:28Z）；`Magic=0x10B`；
  `AddressOfEntryPoint=0xEDBDE`；`BaseOfCode=0x1000`；`BaseOfData=0x11D000`；`ImageBase=0x400000`；
  `SectionAlignment=0x1000`；`FileAlignment=0x200`；`SizeOfImage=0x1C4000`；`SizeOfHeaders=0x400`；
  `Subsystem=2`；`DllCharacteristics=0x8100`（NX_COMPAT / TERMINAL_SERVER_AWARE，**无 DYNAMIC_BASE**）；
  `COFF characteristics=0x103`（RELOCS_STRIPPED / EXECUTABLE_IMAGE / 32BIT_MACHINE）。
- **`[已核]` 数据目录**：`[0] Export=0x1C0000/0x4C`、`[1] Import=0x1C1000/0x17C`、
  `[2] Resource=0x161000/0x4DE48`、`[3] Exception=0`、`[4] Security=0`、`[5] BaseReloc=0`、
  `[6] Debug=0`、`[7] Architecture=0`、`[8] GlobalPtr=0`、`[9] TLS=0`、`[10] LoadConfig=0`、
  `[11] BoundImport=0`、`[12] IAT=0x11D080/0x520`、`[13] DelayImport=0`、`[14] CLR=0`、`[15]=0`。
  ⇒ 审计说的「无 `.reloc`、无 debug dir」成立；**另外**没有 TLS 目录/回调、没有 LoadConfig
  （= 无 `/GS` cookie 的 LoadConfig 元数据）、没有 x86 Exception 目录（SEH 走 `fs:0`）、没有 CLR 头。
- **`[已核]` 节表**（`pe.mjs`）：

| # | 名 | VA(RVA) | VirtualSize | RawPtr | RawSize | chars | 权限 |
|---|---|---|---|---|---|---|---|
| 0 | `.text` | 0x1000 | 0x11C000 | 0x400 | 0x11B600 | 0xE0000060 | **RWX** |
| 1 | `.data` | 0x11D000 | 0x33000 | 0x11BA00 | 0x32C00 | 0xC0000040 | RW |
| 2 | `(sec3)` | 0x150000 | 0x11000 | 0x14E600 | 0xC000 | 0xC0000040 | RW |
| 3 | `.rsrc` | 0x161000 | 0x4E000 | 0x15A600 | 0x4E000 | 0xC0000040 | RW |
| 4 | `(sec5)` | 0x1AF000 | 0x11000 | 0x1A8600 | 0 | 0xC0000040 | RW（RawSize 0） |
| 5 | `.edata` | 0x1C0000 | 0x1000 | 0x1A8600 | 0x200 | 0xC0000040 | RW |
| 6 | `.idata` | 0x1C1000 | 0x2000 | 0x1A8800 | 0x1800 | 0xC0000040 | RW |
| 7 | `poly` | 0x1C3000 | 0x1000 | 0x1AA000 | 0x800 | 0xE0000060 | **RWX** |

  - `.text` 与 `poly` 都是可执行可写；`poly` 确是 import thunk 区：`0x5C3504` 是
    `jmp dword ptr [0x51D238]`（GetCommandLineA），`0x5C3288` 是 `j_FreeLibrary` 等。
  - 8 节里两个无名节（`sec3`/`sec5`），`sec5` 的 RawSize=0（纯虚拟尾部）。
- **`[已核]` 导入**：18 个 DLL、310 个函数：
  IMM32(1)、WINMM(20)、VERSION(3)、d3dx9_43(19)、d3d9(2)、dxva2(1)、EVR(1)、MF(7)、MFPlat(6)、
  KERNEL32(145)、USER32(62)、GDI32(23)、ADVAPI32(5)、SHELL32(1)、ole32(9)、OLEAUT32(3，按序号
  #8/#7/#9)、SHLWAPI(1)、imagehlp(1)。**无 MSVCR*/MSVCP*/ucrtbase/vcruntime**（静态 CRT），
  **无 AGERC**。每个描述符 `OriginalFirstThunk=0`，所以名字/序号从 `FirstThunk` 指向的数组读；
  文件里这 310 个槽装的是 hint/name RVA（或 ordinal 标志），load 后由 loader 覆盖。
  328 个槽（310 + 18 个 NUL 终止）落在 `0x51D000..0x51D520`，与旧文档 `call-sites-iat.md` 的
  `[0x51D000,0x51D51C)`（310 槽 + 17 个内部空隙 dword）一致。
  - **`[已核]` 一处需要 loader 注意的怪处**：DataDirectory[12]（IAT）
    `RVA=0x11D080, Size=0x520`。按 import descriptor 汇总的 IAT 区间是从 `0x11D000` 到 `0x11D520`
    （`FirstThunk` 最低是 ADVAPI32 的 0x11D000，最大到 IMAGEHLP 的 0x11D4F0+…），
    而目录区间从 `0x11D080` 起、到 `0x11D5A0` 止——既没覆盖前 0x80 字节，又多出 0x80 字节
    （后者已经压在 C++ 初始化器表 0x51D520… 上）。**结论：IAT 槽集合要从 import descriptor 求，
    不能信 DataDirectory[12] 的起止**（`[已核]` 原始值与 `[推断]` 结论）。
- **`[已核]` 导出**：AGE.EXE 有 1 个导出 `_GetClassObject@4`（RVA 0xB52F0 → EA 0x4B52F0），
  `base=1`，`_GetClassObject@4 proc near`，读入参字符串：`"AGE:reg"` 返回
  `dword_55E1BC+0xAA514`，`"AGE:IAGEService"` 返回 `&dword_55E0A8`（0x4B535C..0x4B536B；该对象由 C++ 初始化器 #14 在 0x51C220 写 vftable）；其余字符串返回 0（0x4B536E 分支）。
  AGERC 导出表 21 个（3 个 UI 导出 + 18 个地图/碰撞导出），见 §1.4。
- **`[已核]` TLS**：DataDirectory[9]=0；无 TLS 初始化数据、无 TLS 回调。`fs:` 全量统计
  （2026-12-17，`grep -oE 'fs:\[?[0-9A-Fa-f]+h?\]?'` on AGE.lst）：**2293 次全是 `fs:0`**
  （706 行 `large fs:0` + 1587 行 `large fs:0,`），**无 `fs:2C`**；AGERC 也是 19 次 `fs:0`。
  因此静态 TLS 只有「通过 Win32 API 的 CRT/ConcRT 索引」；CRT 至少使用**两个 OS 索引**（`0x55A234` getter 槽 + `0x55A230` PTD 槽，§1.2.2 的 `__mtinit`），不是 PE TLS；`0x55EF58`（IDA 名 `dwTlsIndex`）属 ConcRT SchedulerBase，不是 CRT 的。
- **`[已核]` 资源**：
  - AGE：`ICON`(15 个 id 1..15)、`RCDATA`(4 个 id 200..203)、`GROUP_ICON`(id 138)、
    `VERSION`(id 1)、`MANIFEST`(id 1, lang 1033)；目录大小 0x4DE48。
  - AGERC（磁盘 `corpus/assets/agerc/AGERC.DLL`，sha `6241de66…f977a`）：40 条资源：
    CURSOR×2、ICON×15、MENU×2（id 110/124）、DIALOG×16、GROUP_CURSOR×2、
    **GROUP_ICON 名为 `IDI_ICON1`**、VERSION、MANIFEST。
  - ⇒ `_WinMain` 里 `LoadIconA(hInstanceFromAGERC, "IDI_ICON1")` 需要**AGERC 模块的 HINSTANCE**，
    不是 AGE 的；这也解释了 `_GetInstance@0` 返回值被当 HINSTANCE 用（§1.4）。

### 1.2 启动序列：entry → CRT → `_WinMain@16`

**命令（2026-12-17）**：`csdis`/`annot.mjs`（capstone 逐字节重解码，覆盖 `.lst` 折叠函数）；
`node tools/disasm.mjs --at --ea …`（`.lst` 展开层）；`pe2.mjs` 消 IAT 槽。

#### 1.2.1 入口 10 字节（`[已核]`）

```text
0x4EDBDE  E8 E1 68 01 00   call 0x5044C4        ; __security_init_cookie
0x4EDBE3  E9 89 FE FF FF   jmp  0x4EDA71        ; __tmainCRTStartup
```

- 入口符号在 `.lst` 是 `start`（`COLLAPSED FUNCTION start`，0xA 字节），**不是** `_WinMainCRTStartup`；
  PE 没有单独导出/符号；唯一的 `_WinMain@16` 调用点是 `__tmainCRTStartup` 内 0x4EDB86。
- `__security_init_cookie`（0x5044C4，0x9B 字节）`[已核]`：
  - 全局 cookie `0x559A68` / 其取反 `0x559A6C`，默认 `0xBB40E64E`；判断非默认且非零则
    `[0x559A6C]=~cookie` 后返回，否则重新生成：
    `GetSystemTimeAsFileTime`（thunk 0x5C34FE → KERNEL32）
    → `GetCurrentProcessId`（0x5C308A）→ `GetCurrentThreadId`（0x5C3270）
    → `GetTickCount`（IAT 0x51D280）→ `QueryPerformanceCounter`（0x5C3090）；
    还处理 `cookie` 高 16 位非法值；结束写 `0x559A68` / `0x559A6C`。
  - 检查函数是 `0x4E73EB`（`cmp ecx,[0x559A68]; jne; rep ret`，即 `__security_check_cookie` 形态）；
    `.lst` 里它被标成 `sub_4E73EB`。
  - `dword_559A68` 的初始值在文件 `.data` 里是 0（重定位/运行时由上述函数初始化）。

#### 1.2.2 `__tmainCRTStartup`（0x4EDA71，0x16D 字节）`[已核]`

按执行顺序（EA → 目标 → 参数/返回值）：

| EA | 目标/符号 | 读数 / 语义 |
|---|---|---|
| 0x4EDA78 | `__SEH_prolog4`(0x4F1230) | `push 0x58`; `push 0x54C858`（handler table）；建立 SEH 帧 |
| 0x4EDA80 | `[0x51D230]` = **GetStartupInfoW** | `push &startupInfo`（local `ebp-0x68`） |
| 0x4EDA96 | `[0x51D234]` = **HeapSetInformation** | 仅当 `[0x560328]==0`：`push 0; push 0; push 1; push 0; call` |
| 0x4EDA9C..0x4EDAE2 | 自身 PE 头扫描 | 读 MZ/PE、magic==0x10B、`NumberOfRvaAndSizes>14`、`DataDirectory[14].RVA != 0` → 存 `[ebp-0x1C]`（“managed/CLR”标志） |
| 0x4EDAE5 | `__heap_init`(0x4FA2D4) | 失败 → `_fast_error_exit(0x1C)` @0x4EDAF0 |
| 0x4EDAF6 | `__mtinit`(0x4F0CE5) | 失败 → `_fast_error_exit(0x10)` @0x4EDB01 |
| 0x4EDB07 | `sub_504478`(0x504478) | 遍历 `[0x543CB8,0x543CB8)`——**空区间**（函数体循环可证明；见 §1.3 备注） |
| 0x4EDB0F | `__ioinit`(0x504233) | `<0` → `__amsg_exit(0x1B)` @0x4EDB1A |
| 0x4EDB20 | `GetCommandLineA`（经 `poly` thunk 0x5C3504 → IAT 0x51D238） | 结果写 `0x560324` |
| 0x4EDB2B | `___crtGetEnvironmentStringsA`(0x50419C) | 结果写 `0x55E404` |
| 0x4EDB35 | `__setargv`(0x5040E1) | `<0` → `__amsg_exit(8)` |
| 0x4EDB46 | `__setenvp`(0x503E6B) | `<0` → `__amsg_exit(9)` |
| 0x4EDB57 | `__cinit`(0x4EE154) | `push 1; call`（initFloatingPrecision=1）；非 0 → `__amsg_exit(eax)` |
| 0x4EDB6A | `__wincmdln`(0x503E0C) | 返回 lpCmdLine（eax） |
| 0x4EDB6F..0x4EDB7E | STARTUPINFO 取 nShowCmd | `test byte [ebp-0x3C],1`：取 `[ebp-0x38]`（wShowWindow）否则 10（SW_SHOWDEFAULT） |
| 0x4EDB7E..0x4EDB86 | **`_WinMain@16`(0x4BA890)** | `push nShowCmd; push lpCmdLine; push 0(hPrevInstance); push 0x400000(hInstance); call` |
| 0x4EDB8B..0x4EDB9E | 成功返回后 | 存 mainret `[ebp-0x20]`；若 `[ebp-0x1C]==0` 则 `push eax; call _exit(0x4EE32B)`；然后调用 `__cexit`(0x4EE357)；jmp 0x4EDBCE |
| 0x4EDBBD..0x4EDBC9 | EH 路径 | 若 managed==0 → `push eax; call __exit(0x4EE341)`；再 `__c_exit`(0x4EE366) |
| 0x4EDBD8 | `__SEH_epilog4`(0x4F1275) | 返回 |

- **`[已核]` 参数口径**：hInstance 固定 `0x400000`（= ImageBase），hPrevInstance=0，
  lpCmdLine=`__wincmdln()` 返回，nShowCmd 由 STARTUPINFO 或 10 决定。
  `_WinMain` 的 4 个参数全部由 CRT 栈传入；`_WinMain` 末尾 `retn 10h` 自己清栈。
- **`[已核]` `__heap_init`**（0x4FA2D4，0x1E 字节）：`push 0; push 0x1000; push 0;
  call [0x51D0D8]`（HEAP：`0x51D0D8=KERNEL32!HeapCreate`）→ 结果存 `0x55E920`，返回 bool。
- **`[已核]` `__mtinit`**（0x4F0CE5，0x17B 字节，折叠函数，按 PE 字节重解码）：
  1. `GetModuleHandleW(L"KERNEL32.DLL")`（宽串在 0x5303B0；IAT 0x51D228）；失败 → 调 0x4F09C4 并返回 0。
  2. 经 `GetProcAddress`（IAT 0x51D2C8）解析 `FlsAlloc`(串 0x5303EC)、`FlsGetValue`(0x5303E0)、
     `FlsSetValue`(0x5303D4)、`FlsFree`(0x5303CC)，存到 `0x55E464/0x55E468/0x55E46C/0x55E470`。
  3. 任一为空则回退：`0x55E468=TlsGetValue`(IAT 0x51D250)、`0x55E464=0x4F094A`（本地包装）、
     `0x55E46C=TlsSetValue`(0x51D0CC)、`0x55E470=TlsFree`(0x51D0C8)。
  4. **两个 OS 索引（`[已核]` 字节级）**：`TlsAlloc`（IAT 0x51D0D0；调用点 0x4F0D86）→ `0x55A234`
     （每线程缓存 FLS/TLS getter 函数指针的槽：`sub_4F0973` 以 `TlsGetValue(0x55A234)` 取，空时 `TlsSetValue`
     写入 getter 地址）；随后 0x4F0DF9 把 `0x4F0B48` 作为 callback、0x4F0DFE/0x4F0E04/0x4F0E06 调
     `FlsAlloc`（或回退 `TlsAlloc`）→ 结果存 `0x55A230`（PTD 槽）；0x4F0E26..0x4F0E35 用 setter（`0x55E46C`）
     把 `calloc_crt(1,0x214)` 的主线程 PTD 写进 `0x55A230`。
  - 旧 `kernel32_process.cpp` 注释称此函数为 `__scrt_initialize_fls`（0x4F0CE5）；`.lst` 的符号名是
    `__mtinit`。**这是 CRT 启动里第一处、也是本报告发现的一处折叠 GetProcAddress（4 个 FLS 导出）**。
- **`[已核]` `__cinit`**（0x4EE154，`int __cdecl __cinit(int)`）——见 §1.3。
- **`[已核]` 命令行 / env 入口**：`GetCommandLineA`@0x4EDB20、`___crtGetEnvironmentStringsA`@0x4EDB2B、
  `__setargv`@0x4EDB35、`__setenvp`@0x4EDB46；`__wincmdln`@0x4EDB6A 生成传给 WinMain 的
  `lpCmdLine`。`_WinMain` 内还用了 `sub_401B40` 解析 `"NH"`(0x4BB11E)、`"D="`(0x4BB14F)、
  `"DOF="`(0x4BB1B8)、`"RPATH="`(0x4BAB99) 等命令行键（`[已核]` 这些调用点存在；
  **键的完整清单与 WinMain 行为不在本 slice**）。
- **`[已核]` 入口链路里没有任何 `CreateThread`**（入口 0x4EDBDE、`__tmainCRTStartup`、`__cinit`、
  `__heap_init`、`__mtinit` 的指令里没有线程创建）；线程创建在后续 WinMain/引擎路径（审计 §2.4 已登记）。
  这不等于「全程序单线程」——那是审计 §2.4/用户裁决的另一个问题。

#### 1.2.3 退出路径（`[已核]`）

- `_WinMain` 正常返回 0 → CRT 在 0x4EDB93 调 `_exit`(0x4EE32B)（`mov edi,edi; push ebp; ...;
  push 0; push 0; push code; call doexit`）。`_exit` 传 `(code, 0, 0)`。
- `doexit`（0x4EE1EB）：
  1. `__SEH_prolog4`；`call 0x4F5AE2(8)`（锁）；若全局 `0x55E450==1` 则跳到结束。
  2. 设 `0x55E44C=1`；把第三参数（retain?）存 `0x55E448`；若第二参数 `[ebp+0xC]==0`：
     - 遍历 atexit 链（`0x55F2F0`/`0x55F2F4` 首尾指针；每项先 `DecodePointer` IAT 0x51D260，
       不是当前哨兵 `0x4F0941` 就调用）；
     - 遍历 `0x51D58C..0x51D59C`：`[0, 0x4EC889(Concurrency::details::SchedulerBase::
       CheckOneShotStaticDestruction 条件包装), 0x51309D(console 收尾), 0x4EDF42(___endstdio)]`
       （**3 个**前终止函数）；
  3. 遍历 `0x51D5A0..0x51D5A4`（空）。
  4. 若第三参数为 0：`0x55E450=1`、解锁、调 0x4EE0D3（内部先 0x4EE0A8(code)，再
     `ExitProcess` IAT 0x51D224），不返回。
- `_WinMain` 早退返回 -1 的路径（0x4BA917 `or eax,-1` / 0x4BA90C）由同一个 `_exit` 传入 CRT。
- 0x4EDB99 的 `__cexit`(0x4EE357) 与 0x4EDBC4 的 `__exit`(0x4EE341) / 0x4EDBC9 的 `__c_exit` 是
  `doexit` 的不同标志组合；非 CLR 正常路径在 `_exit` 里已 `ExitProcess`，不会走回 0x4EDB99
  （`[已核]` 代码布局与 `doexit` 的终止路径；运行期是否真有差异需 Windows 实测）。

### 1.3 CRT 静态初始化 / atexit / new_handler / translator

#### 1.3.1 `__cinit`（0x4EE154）`[已核]`

```
0x4EE159 if ([0x52FDA0] != 0 && IsNonwritableInCurrentImage(0x52FDA0)) [0x52FDA0](arg);  // 0x52FDA0 = off___fpmath
0x4EE17B call __initp_misc_cfltcvt_tab (0x4F2502)
0x4EE180 push 0x51D588; push 0x51D568; call __initterm_e (0x4EE130); push/pop; if (eax != 0) return 255
0x4EE197 push 0x50449E; call _atexit (0x4E873D)          // 在 C++ 初始化器之前登记
0x4EE1A1 mov eax,0x51D520; mov esi,0x51D564; 循环:
              if ([edi] != 0) call [edi]; edi += 4         // 直接内联的 _initterm
0x4EE1C1 if ([0x55F2FC] != 0 && writable) [0x55F2FC](0,2,0)  // 身份待核；间接调用
0x4EE1E7 return 0
```

- `__initterm_e`（0x4EE130）语义：从 first 到 last 逐 4 字节调用，若某次返回非 0 立即停并返回该值。
- `arg`（initFloatingPrecision）来自 `__tmainCRTStartup` 的 `push 1`。`__fpmath` 是函数指针；
  0x52FDA0 是 `off_52FDA0 = offset __fpmath`。

#### 1.3.2 C 初始化器表（`0x51D568..0x51D588`）——**7 个**`[已核]`

`0x51D568=0`（First）；`0x51D56C..0x51D584` = 7 个函数；`0x51D588=0`（Last）。执行顺序：

| # | EA | 名称 | 动作 |
|---|---|---|---|
| 1 | 0x4E86D0 | `___onexitinit` | atexit 表初始化 |
| 2 | 0x4EDE91 | `___initstdio` | stdio 初始化（邻接 `___endstdio` 0x4EDF42） |
| 3 | 0x4EE07A | `sub_4EE07A` | 用 `SystemTimeAsFileTime` 等做初始化（`.lst` 的局部名 `SystemTimeAsFileTime`） |
| 4 | 0x4F110F | `sub_4F110F` | `IsProcessorFeaturePresent(0x0A)` 检查（SSE2/处理器特性） |
| 5 | 0x4F1644 | `sub_4F1644` | 同上（第二次/另一分支） |
| 6 | 0x4F3EC2 | `___initmbctable` | 多字节字符表初始化 |
| 7 | 0x503DFE | `sub_503DFE` | `SetUnhandledExceptionFilter(__CxxUnhandledExceptionFilter)` |

（`[已核]` 每个 EA 的 `.lst`/反汇编；`__initp_misc_cfltcvt_tab` 与 `__onexitinit` 是折叠函数，按符号/字节确认。）

#### 1.3.3 C++ 初始化器表（`0x51D520..0x51D564`）——**16 个**`[已核]`

`0x51D520=0`（首哨兵）；`0x51D524..0x51D560` = 16 个函数指针；`0x51D564=0`。
调用顺序 = **表顺序**（不是地址顺序）；每个函数由 `__cinit` 的循环以 `call eax` 调用，无参数：

| # | 初始化器 EA | 它做什么（读到的） | 登记的 atexit 回调 |
|---|---|---|---|
| 1 | 0x51C25A | `call Concurrency::details::Security::InitializeCookie()`(0x4EC82C) → `[0x55EFC8]` | — |
| 2 | 0x51C265 | `[0x55EFBC]=0` | — |
| 3 | 0x51C270 | `[0x55EFC0]=0` | — |
| 4 | 0x51C291 | `call [0x51D2AC]` = **InitializeSListHead**，参数 `&0x55EFB0` | — |
| 5 | 0x51C27B | `[0x55EFC4]=0` | — |
| 6 | 0x51C29D | — | `_atexit(0x51C418)` |
| 7 | 0x51C286 | `[0x55EFB8]=0` | — |
| 8 | 0x51C236 | 构造 `0x55E3A0`（`call 0x4E6ED7`） | `_atexit(0x51C3FA)` |
| 9 | 0x51C140 | 构造 `0x55BF70`（`call 0x497570`） | `_atexit(0x51C2D0)` |
| 10 | 0x51C160 | 构造 `0x5505E4`（`call 0x40C210(Src=0x51EA3C, Size=0)`，std::string 形态） | `_atexit(0x51C310)` |
| 11 | 0x51C180 | 构造 `0x550600`（`0x40C210(0x51EA3C,0)`） | `_atexit(0x51C340)` |
| 12 | 0x51C1A0 | 构造 `0x55061C`（`0x40C210(0x526624,1)`） | `_atexit(0x51C370)` |
| 13 | 0x51C1C0 | 构造 `0x55DA40`（`call 0x481920`，带 SEH 帧） | `_atexit(0x51C3A0)` |
| 14 | 0x51C220 | 通过 `0x476210` 写 `0x55E0A8` 的 vftable | `_atexit(0x51C3F0)` |
| 15 | 0x51C24C | `call 0x4EDE8B`（返回 `&off_559E90`）`+0x40` → `[0x55E400]` | — |
| 16 | 0x51C2A9 | `__ExceptionPtr::_InitBadAllocException(0x55F170)` | `_atexit(0x51C423)` |

- 这 16 个里有 9 个登记了析构/清理回调；其余 7 个无 atexit。
- `0x40C210` 的签名从 `.lst` 读到 `__thiscall (this, void *Src, size_t Size)`；不排除是 STL/ATL 字符串容器。
- **`[已核]` 还有 1 个非初始化器的 atexit 注册**：`__cinit` 在 0x4EE197 调 `_atexit(0x50449E)`。
  `sub_50449E`（0x50449E）是另一个空 `_initterm` 循环：`[0x543CC0,0x543CC0)`。
- **`[已核]` 另有 1 个条件 atexit**：`sub_429390` 在 0x4293F5 调 `_atexit(0x51C2E0)`（在该函数的
  `try` 内、`0x55D110/0x55D10C/0x55D0FC` 赋值之后）；`sub_429390` 是 `__thiscall`，本报告不判其语义。
- **`[已核]` atexit 调用点下界**：展开 `.lst` 里可见 10 个 `call _atexit`，加上折叠 `__cinit` 里的
  0x4EE19C 共 ≥11；不排除其它折叠函数里还有。
- **`[已核]` 两个空 `_initterm` 形式循环**：
  - `sub_504478`(0x504478)：循环 `[0x543CB8,0x543CB8)`（上下界同址 ⇒ 0 次）；由
    `__tmainCRTStartup` 在 0x4EDB07 **在 `__ioinit` 之前**调用。
  - `sub_50449E`(0x50449E)：循环 `[0x543CC0,0x543CC0)`（0 次）；由 `__cinit` 以
    `_atexit(0x50449E)` 登记，退出时运行。
  - 两者所在地址 0x543CB8/0x543CC0 前后是一段**在 `.lst` 展开层未见代码引用的、指向 `.text` 的 RVA 表**
    （0x543B80..0x543CB4，值形如 0x0011B4EB，≈ 0x51B4EB 的函数起点；不在任何 `.CRT$X*` 已知区间）。
    **这两个循环在当前镜像里是无操作**（`[已核]`）；它们具体对应哪个 CRT 类别（`__xd`/`__xt` 等）
    **`[待核]`**——静态上不影响可观察行为，方案不需要为它们造语义，但 loader 不应把它们当
    “有内容的初始化表”。
- **`[已核]` 退出时表**：`doexit` 里还会遍历 `0x51D58C..0x51D59C`（首项 0 + 3 个函数）与
  `0x51D5A0..0x51D5A4`（空）；见 §1.2.3。`0x51D58C..` 的 3 个函数是
  `0x4EC889`（条件 `Concurrency::details::SchedulerBase::CheckOneShotStaticDestruction`）、
  `0x51309D`（console 收尾）、`0x4EDF42`（`___endstdio`）。
- **`[已核]` `_set_se_translator` / `_set_new_handler`**：
  - `.lst` 展开层可见的唯一安装点 `sub_412290`（折叠函数未穷尽）：0x4122C9 `push offset sub_4539B0` → 0x4122CE `call _set_se_translator`；
    0x4122D3 `push offset sub_453A00` → 0x4122D8 `call _set_new_handler`；`add esp,8`。
  - `sub_412290` 唯一调用方是 `_WinMain@16`（0x4BB517，call ×1），**在 CRT 启动与 `_WinMain` 前半段
    都不执行**，只在 `_WinMain` 建窗/建定时器之后进入主循环前调用。
  - 同一个函数在 catch 终止路径 0x41389C/0x4138A3 以 **NULL** 重置 translator/new_handler，
    随后 SendMessage(WM_CLOSE) 并返回。
  - `sub_4539B0`（translator）构造并抛 `SE_Exception`（`__TI1?AVSE_Exception@@`，0x4539D6/0x4539E9 附近；
    audit 给的这两个 EA 与字节一致）；`sub_453A00`（new handler）抛 `BadAlloc_Exception`
    （0x453A06/0x453A12 附近）。

### 1.4 `_WinMain@16` 形态、Quit、AGERC（RCDLL）装载

#### 1.4.1 `_WinMain@16`（0x4BA890..0x4BB613）`[已核]`

- 签名：`int __stdcall _WinMain@16(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nShowCmd)`
  （`.lst` 头注释写 `WinMain`；IDA 符号 `_WinMain@16`）；结尾 0x4BB613 `retn 10h`；返回值：
  正常结束 `xor eax,eax`（0x4BB5F6）→ 0；CreateSemaphore 失败分支 0x4BA917 `or eax,-1` → -1。
- 栈帧 `0x3C4` 字节 + SEH 帧（`__unwind` `_WinMain@16_SEH` 0x519902）；FuncInfo `0x54AB0C`
  （maxState 6、unwindMap 0x54AB30、1 个 tryBlock、tryBlockMap 0x54AAF8、nIPMapEntries=0）。
  tryBlock `0x54AAF8` = `<tryLow=4, tryHigh=4, catchHigh=5, nCatches=1>`；handlerType `0x54AAE8`
  = `<0,0,0, loc_4BB564>`（**catch(...)**）；即 try 区只有 state 4 = 0x4BB51C..0x4BB55A。
- 流程关键点：
  1. 0x4BA8E2 `sub_48E600(&[ebp-0x338])`——构造 RCDLL 对象（vftable `??_7RCDLL@@6B@`；
     清零 `+4/+8/+0Ch/+14h`；**未清零 +10h**）。
  2. 0x4BA8F5 `CreateSemaphoreA(NULL,0,1,"ARCGameEngine")` → `[ebp+hObject]`；
     `GetLastError()!=0`/失败走 0x4BA905，**返回 -1**。
  3. 0x4BA92F `sub_48E730(&obj)`——装载 AGERC（§1.4.2）；`test eax,eax; jz 0x4BAB77`
     → 失败路径（0x4BAB77 设 `[ebp-4]=-1`，jmp 0x4BB5EB，经析构后返回 0）。
  4. 0x4BA942 `sub_453870(&obj)` 取 `[obj+0Ch]` → 写全局 `dword_55E1B4`；
     0x4BA957 `sub_48E630(&obj)` 取 `[obj+10h]` → 写全局 `dword_55E1B8`。
  5. 0x4BA95D `CoInitialize(NULL)`；0x4BA963 填 `WNDCLASSEXA`（hInstance=0x400000、
     lpfnWndProc=`sub_4B92F0`、类名 `"ARCGameEngine"`）；0x4BAA02 `RegisterClassExA`；
     失败 → 0x4BAB77 退出。
  6. 图标：0x4BA99C `sub_48E620(&obj)`（尾跳 `[obj+8]`，即 `_GetInstance@0`）；
     把返回的 **AGERC 模块 HINSTANCE** 当 hInstance 传给 `LoadIconA(..., "IDI_ICON1")`
     （两次调用分别在 0x4BA9A8 / 0x4BA9C1，hInstance 的 push 在 0x4BA9A1 / 0x4BA9C0）；结果写 `WNDCLASSEXA.hIcon/hIconSm`。
  7. 0x4BAA11 `operator new`、创建 engine 等（本 slice 不展开）；0x4BAA2E 调 `sub_415640` 填表
     （本报告不展开）。
  8. 0x4BAF0A..0x4BAF3A：取 `Reg::get("set:RCVersion")`，与 `[RCDLL+0x14]`（从 AGERC.DLL 的
     `GetFileVersionInfoA` 读到）比较；非 0 且不等 → 0x4BAF2E 起弹
     `"AGERC.DLLのバージョンが異なります．"` 并走错误路径（0x4BAEC4/0x4BAEEB → 0x4BB5EB）。
  9. 0x4BB43C `LoadLibraryA("KERNEL32.DLL")` → 0x4BB456 `GetProcAddress("SetThreadExecutionState")`
     → `dword_55E1C4`，存在即 `call eax(3)`。
     0x4BB46E `LoadLibraryA("COMCTL32.DLL")` → 0x4BB482 `GetProcAddress("_TrackMouseEvent")`
     → `dword_55E1C8`（`node tools/disasm.mjs` 0x4BB43C..0x4BB482；这两个 DLL 的句柄存栈上
     `[ebp+nCmdShow]`/`[ebp+var_344]`，退出时 FreeLibrary）。
  10. 0x4BB4DA..0x4BB511 建窗/取菜单/设定时器（`SetTimer(id=2,10000ms)` @0x4BB50B），
      最后 0x4BB517 `call sub_412290`（主循环，§1.4.3）。
  11. `sub_412290` 返回后 0x4BB51C 进入 try(state=4) 清理和 0x4BB564 catch(...)（见下）。
- **`[已核]` 与审计的差异**：审计 §2.3 说「退出清理是 `_WinMain@16` 的 C++ `catch(...)`（try 0x4BB51C，
  catch handler 0x4BB564）」。EH 元数据确认这个 try **只在 state 4（0x4BB51C..0x4BB55A）**，
  包的是 `sub_412290` 返回之后的那段清理（delete engine、CloseHandle、Sleep、日志）；
  Quit 引发的异常（`Command_Exit_Exception`）其实是**在 `sub_412290` 内**由 0x413551 捕获后返回，
  并不会传播到 `_WinMain` 的 catch(...)。`_WinMain` 的 catch(...) 只在清理段自己抛异常时触发
  （0x4BB564 写 `"delete failed Command\r\n"`）。见 §1.4.3。
- **`[已核]` WndProc**：`sub_4B92F0`（0x4B92F0）序言无 EH（无 FS 链/无 `push -1`），
  `0x4BA973` 把它的地址写入 `WNDCLASSEX.lpfnWndProc`；WM_DESTROY 分支 0x4B9686 →
  `ShowWindow(...,0)`、`PostQuitMessage(0)` @0x4B9691；`PostQuitMessage` 全 `.lst` 只有这一处调用。

#### 1.4.2 AGERC 装载（`sub_48E730`，0x48E730）`[已核]`

- 调用点 **唯一**：`_WinMain@16` @0x4BA92F（`lea ecx,[ebp-0x338]` 在 0x4BA929，`call sub_48E730` 在 0x4BA92F；
  `node tools/disasm-fn.mjs callers 0x48E730` = `_WinMain@16 call ×1`）。
- 成功路径（0x48E744 起）：

| 步骤 | EA | 读数 |
|---|---|---|
| load | 0x48E744 | `push "AGERC.DLL"`（`.data` 0x5292D8）；0x48E74B `call LoadLibraryA`；0x48E751 `[obj+4]=eax` |
| fail | 0x48E758 | `GetLastError()` → `wsprintfA("AGERC.DLLを読み込み出来ません．… ERRORCODE = %d")` → `MessageBoxA(...,"エラー",MB_ICONERROR)` → 返回 0 |
| export1 | 0x48E7A2/0x48E7A8 | `GetProcAddress([obj+4], "_GetInstance@0")` → `[obj+8]` |
| export2 | 0x48E7B4/0x48E7BA | `GetProcAddress([obj+4], "_ShowDialog@12")` → `[obj+0Ch]` |
| export3 | 0x48E7C6/0x48E7CC | `GetProcAddress([obj+4], "_OperateMenu@16")` → `[obj+10h]` |
| fail(proc) | 0x48E7D5 | 任一导出为 0 → 同形 MessageBox `"AGERC.DLLのアドレス設定に失敗しました．…"` → 返回 0 |
| version | 0x48E819 | `sub_48E640(obj)`；成功返回 1 |
| version impl | 0x48E657/0x48E688 | 用 `"AGERC.DLL"` 调 `GetFileVersionInfoSizeA`/`GetFileVersionInfoA`，`VerQueryValueA("\\StringFileInfo\\041103a4\\FileVersion")` → `strchr(',')` → `atoi` → `[obj+0x14]`（`sub_48E640` 的落点） |

- **对象字段（RCDLL）**：`+0` vftable `??_7RCDLL@@6B@`；`+4` HMODULE；`+8` `_GetInstance@0`；
  `+0Ch` `_ShowDialog@12`；`+10h` `_OperateMenu@16`；`+14h` 文件版本号（DWORD）。
  `sub_48E600` 构造函数清零 `+4/+8/+0Ch/+14h`（`+10h` 未写，成功装载时才写）。
- **正常路径可达性**：`_WinMain` 在创建信号量成功后**无条件**调用；失败即进 0x4BAB77 错误退出
  （无 AGERC ⇒ 游戏起不来；旧 `kernel32_process.cpp` 的注释也记录过没有 AGERC 时 AOT 停在
  `poly:005C3627`。那是旧实现的观测，作为旁证）。**所以 AGERC 的装载不是异常分支，而是主路径的前置条件**
  （`[已核]` 控制流）。
- **导出名 / 地址**（独立读 AGERC PE）：
  - 导出表 21 个：`_FindClash@20`、`_GetEv@20`、`_GetInstance@0`（ord 3, rva 0x33121）、
    `_GetLand@20`、`_InitRect@20`、`_OperateMenu@16`（ord 6, rva 0x32A69）、`_SetChParams@20`、
    `_SetMapEvPN/PX/PY@20`、`_SetMapLandIdx/PN/PX/PY@20`、`_SetMapParams@20`、
    `_SetMapWallCr/PN/PX/PY@20`、`_SetNameLenMax@20`、`_ShowDialog@12`（ord 21, rva 0x33446）。
  - 3 个导出在 PE 里是 5 字节 `jmp` thunk（capstone 解码）：`_GetInstance@0` 0x10033121 →
    `0x10034D50`；`_ShowDialog@12` 0x10033446 → `0x10034D90`；`_OperateMenu@16` 0x10032A69 →
    `0x10034DF0`（与审计 §5.1 的「实现 EA」逐一对上）。
  - **重要**：AGE 只静态取 3 个（§上表）；但 AGERC 的导出表还有 18 个地图/碰撞导出。
    旧文档 `platform-effort.md` §3.9（2026-11-12 实测更正）说引擎有一条**由剧本数据指名的通用动态解析**：
    `LoadLibraryA(<剧本给的 DLL 名>)` + `GetProcAddress(h, <剧本给的导出名>)`
    （EA 0x42FF36/0x42FFB1 与 0x422AF0/0x422B0D；失败信息 `"%sのアドレス取得に失敗しました…"`），
    并称 TITLE→LoadData 点过 `_SetNameLenMax@20`（名字来自 `SAVE.BIN`）。
    **本报告独立核到这两个调用点的形态与错误串（`[已核]`）**；「运行期点过哪个导出、DLL 名来自哪」
    是旧文档的运行期读数（`[文档]`，本轮未复跑）。
- **反向依赖（审计没写）**：
  - AGERC 的 `_DllMain@12`（0x10034CA0）在 `DLL_PROCESS_ATTACH`（`fdwReason==1`）里：
    0x10034CDE `GetModuleHandleA(NULL)` → main module handle → 0x10034CF9
    `GetProcAddress(hModule, "_GetClassObject@4")` → 存 AGERC 全局 `_GetClassObject@4`（0x10150E68 处）。
  - AGERC 之后在 `_OperateMenu@16` 实现（0x10034DF0）的 0x10034E19/0x10034E40，以及 0x10038330
    （`_ShowDialog` 相关，12 路 switch）里的 0x10038360/0x10038387，分别用 `"AGE:reg"` /
    `"AGE:IAGEService"` 调用该函数。
  - 对应 AGE 侧：导出目录 **1 个导出** `_GetClassObject@4`@0x4B52F0；两个字符串都返回指针
    （`"AGE:reg"` → `[0x55E1BC]+0xAA514`；`"AGE:IAGEService"` → `&dword_55E0A8`）。⇒ **这是一条运行期跨模块调用链：AGE → LoadLibrary AGERC
    → AGERC DllMain 反查 AGE 导出 → 之后 AGERC 的菜单/对话框再回调 AGE 的对象**。
  - 需要写进装载合同的点：module handle 必须能标识 main exe；`GetProcAddress` 必须能查 main exe
    的 PE 导出目录（不只是 shim 注册表）；返回的导出地址是 32 位 guest 函数指针，并要能被
    `call reg` 调用（跨模块函数地址）。
- **资源/版本关联**：`LoadIconA(hInstanceFromGetInstance, "IDI_ICON1")` 从 AGERC 的 `.rsrc` 读；
  `GetFileVersionInfoA("AGERC.DLL")` 从**磁盘文件**读（不是模块内存），读的是 `\\StringFileInfo\\
  041103a4\\FileVersion` 的 4 段数字的第一段（旧文档实测 `39`)。⇒ 新方案需要：guest 的
  `LoadIconA`/资源 API、`GetFileVersionInfo*`/`VerQueryValueA` shim，以及「文件读取」与
  「已映射模块」两套路径在两端宿主上都能用。

#### 1.4.3 Quit / cleanup（`[已核]`，与审计措辞不同）

1. WndProc `0x4B92F0` 收到 WM_DESTROY → 0x4B9691 `PostQuitMessage(0)`（无 SEH）。
2. 主循环 `sub_412290`（`__thiscall __noreturn`，唯一调用方 `_WinMain` 0x4BB517）里：
   0x41237D `PeekMessageA` → 0x412391 `GetMessageA`；`test eax,eax; jz`：
   `GetMessageA` 返回 0（WM_QUIT）→ 0x4123A0 `OutputDebugStringA("Exit\r\n")` →
   0x4123A6 `[esi+5EB54h]=0`（清 hWnd）→ 0x4123C4 `__CxxThrowException(
   Command_Exit_Exception)`（`__TI1?AVCommand_Exit_Exception@@`）。
3. `sub_412290` 内 `catch(Command_Exit_Exception)`：0x413551 设 `var_75C=1`，0x413562 `retn`
   回到 landing pad 0x41389A；该处 0x41389C/0x4138A3 用 NULL 重置 translator/new_handler，
   0x4138AB 读 `[engine+5EB54h]`（hWnd），非 0 则 0x4138C2 `SendMessageA(hWnd, 0x10(WM_CLOSE), 1, 0)`，
   然后 0x4138C8 恢复 `fs:0`、0x4138E3 `retn`（**真正返回到 `_WinMain` 0x4BB51C**）。
4. `_WinMain` 0x4BB51C：try(state 4) { 0x4BB52A 虚拟调用删除 Command 对象（`push 1; call [vtable]`）、
   0x4BB539 `CloseHandle(semaphore)`、0x4BB544 `Sleep(500)`、0x4BB555 `OutputDebugStringA(
   "delete Command\r\n")` } catch(...)@0x4BB564 → `OutputDebugStringA("delete failed Command\r\n")`。
5. 0x4BB58A `CoUninitialize()`；0x4BB595 `FreeLibrary(KERNEL32 handle)`；0x4BB5A4
   `FreeLibrary(COMCTL32 handle)`；0x4BB5AA jmp 0x4BB0A8 → 0x4BB0B1 `sub_454920(&var_340)`；
   0x4BB0BD 跳到 0x4BB5EB → 0x4BB5F1 `sub_48E720(&RCDLL)`（经共享 chunk 0x452F80：
   `if ([obj+4]) FreeLibrary([obj+4])`，释放 AGERC）→ `xor eax,eax` → epilogue → `retn 10h`。
   - `_WinMain` 里的另一个错误出口 0x4BB5AF（`call ds:dword_55E1B4` = `_ShowDialog@12` 传
     `9,0,&...` 后清理）是另一分支（本 slice 只记它与 AGERC 导出的关联，不判其业务）。
6. Quit 的可能另一来源：`sub_412290` 内部其它位置 `Command_Exit_Exception`（`__CxxThrowException`
   在 0x4123B8 / 0x412485 / 0x412893 三处；同一函数内的 catch 0x413551 同一处理）。

⇒ 与审计的精确差异：
- 审计说「WndProc 无 EH」`[已核]` 成立；「Quit 清理是 `_WinMain@16` 的 C++ `catch(...)`」**只说对了一半**：
  Quit 的 `Command_Exit_Exception` 在 `sub_412290` 内部被捕获并转成 WM_CLOSE + 返回；
  `_WinMain` 的 catch(...) 是**退出后清理段的兜底**，不是捕获 Quit 异常的地方。
- `sub_412290` 被 IDA 标 `__noreturn`，但本报告看到它在 0x4138E3 `retn`（把控制还给 `_WinMain`）；
  “noreturn”至少对「由 Command_Exit_Exception 走到的路径」不成立（`[已核]` 字节级）。

### 1.5 AGERC / 其它动态模块装载：调用点与模块句柄的 32 位用法

**命令（2026-12-17）**：`callsites.mjs`（从 `.lst` 展开层抽 EA/所在 proc/最近 `push offset` 字符串，
输出 `callsites-out.txt`）；`csdis` 补折叠函数；`pe2.mjs` 消 IAT。

#### 1.5.1 展开层调用点（`[已核]`，均属 `.lst` 展开，不含折叠/间接隐藏项）

- `LoadLibraryA` **19 个直接调用点 + 2 个经 `edi`**（`_WinMain` 0x4BB43C 设 `edi=LoadLibraryA`，
  0x4BB442 KERNEL32、0x4BB46E COMCTL32）= **21 次**：
  - `sub_407B20`(0x407B2C) `USER32.DLL`；`sub_408790`(0x4088C4)/`sub_408A40`(0x408B24)/
    `sub_409A40`(0x409B24)/`sub_4350F0`(0x435214)/`sub_4900F0`(0x4901C6) `Shell32.dll`；
    `sub_415640`(0x415A6C) `KERNEL32.DLL`；`sub_417800`(0x418155) `USER32.DLL`；
    `sub_4229D0`(0x422A30) **名字来自引擎数据**；`sub_42FEF0`(0x42FF36) **名字来自引擎数据**；
    `sub_43AE30`(0x43AE39) `DDRAW.DLL`；`sub_452F30`(0x452F38) `dwmapi.dll`；
    `sub_477B70`(0x477BC6)/`sub_477CE0`(0x477D14) `USER32.DLL`；
    `sub_48E730`(0x48E74B) `AGERC.DLL`；`sub_4B5C50`(0x4B5C69) `DSOUND.DLL`；
    `sub_4B92F0`(0x4B9AA5/0x4B9F1E) `USER32.DLL`；`_WinMain`(0x4BB442) `KERNEL32.DLL`+`COMCTL32.DLL`；
    `sub_4D3410`(0x4D341E) `OleAut32.dll`。
    （`sub_4B92F0` 是 WndProc，它内部按需加载 USER32 触屏/手势 API 以实现 touch 分支。）
  - `LoadLibraryW` **2 次**：`sub_4EC6D8`(0x4EC71C)、`sub_5080CC`(0x508107)（CRT/Concurrency 路径；
    后者还有 6 个 GetProcAddress：MessageBoxW/GetActiveWindow/GetLastActivePopup/
    GetUserObjectInformationW/GetProcessWindowStation）。
  - 引擎**动态名字**的两处：`sub_4229D0`（0x422A1A `push 1; call sub_41BF50` → `sub_454FA0`
    → `LoadLibraryA`；0x422AE8 取 `[esi+77A58h]` 后 `GetProcAddress`）；`sub_42FEF0`
    （同形，0x42FF36 `LoadLibraryA`、0x42FFB1 `GetProcAddress`）。
    旧文档 `platform-effort.md` §3.9 说这是「由剧本数据指名的通用动态解析」；
    本报告只确认**名字不是静态立即数**（由 `sub_41BF50`/`sub_454FA0` 从引擎数据取）。
    **`[待核]`** 两个函数在正常游玩中的可达性、实际请求的 DLL/导出（本轮无 Windows 实跑）。
- `GetProcAddress` 展开层 **31 个调用点**（`callsites-out.txt`）；折叠层至少 **4 个**
  （`__mtinit` 的 FLS 四元组，§1.2.2）⇒ **下界 35**。展开层的 31 个里包括：
  - `sub_407B20` 2 个（RegisterTouchWindow/UnregisterTouchWindow）；
    Shell32 5 个（SHGetFolderPathA）；`sub_415640` 1（IsDebuggerPresent）；
    `sub_417800` 1（SetGestureConfig）；`sub_4229D0` 1（动态名）；`sub_42FEF0` 1（动态名）；
    `sub_43AE30` 1（DirectDrawCreate）；`sub_452F30` 2（DwmIsCompositionEnabled/DwmEnableComposition）；
    `sub_477B70` 1（GetTouchInputInfo）；`sub_477CE0` 1（GetGestureInfo）；
    `sub_48E730` 3（AGERC 三个导出）；`sub_4B5C50` 1（DirectSoundCreate）；
    `sub_4B92F0` 2（CloseGestureInfoHandle/CloseTouchInputHandle）；
    `_WinMain` 2（SetThreadExecutionState/_TrackMouseEvent）；`sub_4D60F0` 2（LoadRegTypeLib/LoadTypeLib）；
    `sub_5080CC` 6；合计 31。
- `GetModuleHandleA`：展开层只有 `sub_4EC6D8`(0x4EC6EF) 一处；`GetModuleHandleW`：展开层 0 处，
  **折叠层** `__mtinit`(0x4F0CED) 有 `GetModuleHandleW(L"KERNEL32.DLL")`；另有 AGERC 的
  `GetModuleHandleA(NULL)`（AGERC.lst 0x10034CDE）与 `jmp ds:GetModuleHandleA/W`（AGERC 的
  0x10044A0E/0x1009514E 等 thunk）。**“未发现”只是下界，不是不存在**。
- `FreeLibrary`：展开层 28 个 `call j_FreeLibrary[_n]`（含 0x407B7D…0x4D33F9 等），另有：
  - **AGERC 的卸载**：经 RCDLL 析构 0x48E720 → 共享 chunk 0x452F80 → `j_FreeLibrary_12`（0x452F8B）；
  - **KERNEL32/COMCTL32 的卸载**：`_WinMain` 0x4BB595/0x4BB5A4；
  - DSOUND/DDRAW/USER32/Shell32 等按各自函数内的加载/释放配对。
  - 折叠层未完整枚举（下界）。
- **`__mtinit` 的 FLS 路径是 CRT 启动的隐藏动态解析**：`GetProcAddress(KERNEL32, "FlsAlloc"…)`
  ×4；没有这些导出时回退 `Tls*`（见 §1.2.2）。⇒ 新 shim 的 `GetProcAddress` 若回答 0，
  CRT 会走不同分支（FLS→TLS），行为会分叉；两端宿主都必须给出确定的导出答案。

#### 1.5.2 模块句柄如何作为 32 位 guest 值被使用（`[已核]` 实例）

- **主模块句柄 = 0x400000**：CRT 直接 `push 0x400000` 作为 hInstance 给 `_WinMain`；`_WinMain`
  把它存 `[ebp+var_344]`（0x4BA8C4）并写 `WNDCLASSEX.hInstance`（0x4BA963）；随后
  `sub_48E620` 把 `_GetInstance@0` 返回值（AGERC 自己的 HINSTANCE）也传入 `LoadIconA`
  （hInstance 参数）。⇒ hInstance/HMODULE 在 guest 里就是 32 位整数，会被当参数传递、比较、
  存对象字段；**其中一部分还要被资源 API 当 HINSTANCE 解引用到模块资源**。
- **RCDLL 对象**（栈上 `ebp-0x338`）：`+4` HMODULE；`+8/+0Ch/+10h` 三个 32 位函数指针；
  `+14h` 版本整数。这些字段由 `sub_48E730` 写、被 `sub_48E620`/`sub_453870`/`sub_48E630`
  尾跳/读出，作为 `call eax` 调用（后续 `dword_55E1B4`/`dword_55E1B8` 全局也是 32 位函数指针，
  被 `call ds:dword_55E1B4` 直接调用；如 0x40597B、0x405E86、0x4086B1、0x42FCB8、0x433BAE、
  0x4B929F、0x4BB5C2；`dword_55E1B8` 在 0x41422C、0x4B9A2E、0x4B9A6D、0x4BB0F7）。
- **各动态模块句柄存字段**：DSOUND `[esi+0x418]`（0x4B5C6F）；DDRAW `[esi+0xFA4]`（0x43AE3F）；
  dwmapi `[esi+4]`（0x452F3E）；OleAut32 全局 `hLibModule`（0x4D3424）；运行时名字加载
  `[esi+0x77A58]`（0x422A36）；`_WinMain` 的 KERNEL32/COMCTL32 句柄只在栈上；
  AGERC `[obj+4]`。
- **AGERC 侧**：`hInstance` 全局（0x10034CD5 写自 `hinstDLL`）；`GetModuleHandleA(NULL)` 的返回值
  当 hModule 传给 `GetProcAddress`；`_GetClassObject@4` 全局（0x10150E68）也是 32 位函数指针。
- **AGERC 的句柄用法不是“仅作令牌”**：`GetInstance` 返回值直接进 `LoadIconA` 的 hInstance 参数
  （读 `.rsrc`）。所以新方案不能把 AGERC 的模块句柄定义成「不可解引用的假值」——若沿用旧 shim
  的“AGERC 句柄=真实 ImageBase”，资源解析可用；若定义为纯令牌，则资源 API 需要额外映射。
- **旧 shim 的口径（作为输入，不是新方案继承）**：`kernel32_process.cpp` 文件头写
  「模块句柄 = `cpu.shim.module_handle`（= image base，不是宿主模块句柄）」；
  系统模块为确定性假句柄 `0x7F000000 + 序号*0x10000`；AGERC 句柄 = 真实映射基址；
  `GetModuleHandle` 回答「此刻在进程里吗」（导入表+kernel32/ntdll），`LoadLibrary` 回答
  「系统里有没有」，导出真源是 shim 注册表（AGERC 优先查注册表、否则读 PE export directory）；
  `FreeLibrary` 恒 TRUE；`GetProcAddress` 的句柄不认得回 126、导出没有回 127。

### 1.6 TLS / TEB / SEH 链 / 线程（与装载/CRT 相关的部分）

- **`[已核]` 无 PE TLS 目录、无 TLS 回调**（§1.1）；`fs:0` 2293 次 = SEH 链头；
  无 `fs:2C`（TEB 的 `ThreadLocalStoragePointer` 字段没有被 guest 直接读——由 old shim/API 提供 Tls*）。
- **`[已核]` CRT 的 TLS/FLS**：`__mtinit` 优先用 FLS（GetProcAddress 4 个 Fls*），失败回退 Tls*。
  CRT **至少使用两个 OS 索引**（字节级）：
  - `0x55A234`：`TlsAlloc`@0x4F0D86 得到的 TLS 索引；每线程保存 **FLS/TLS getter 函数指针**
    （`sub_4F0973` 用 `TlsGetValue(0x55A234)` 读，空时用 `TlsSetValue` 写入 getter 地址；
    IAT 0x51D250/0x51D0CC）。
  - `0x55A230`：PTD 槽。正常路径由 `FlsAlloc(callback=0x4F0B48)` 分配（0x4F0E06 `call eax` →
    0x4F0E08），FLS 不可用时回退 `TlsAlloc`（`__crtTlsAlloc` 0x4F094A）；`__getptd_noexit`
    0x4F0ABF/0x4F0AC7 用 0x55A234 的 getter 以 0x55A230 取 PTD；0x4F0E26..0x4F0E35 用 setter
    （0x55E46C）把 `calloc_crt` 出的 0x214 B PTD 写进 0x55A230。
  - `[推断]` 若宿主不实现 FLS，CRT 会走 TLS 回退；**FLS 路径与 TLS 回退路径都必须给这两个索引
    各自的每线程语义**，否则 PTD / 线程退出清理（FLS callback 0x4F0B48 `_freefls` 释放 PTD）
    与 CRT 的线程/locale 等会失败。
  - **`[已核·交叉]`** IDA 名为 `dwTlsIndex` 的 `0x55EF58` 是 **ConcRT SchedulerBase** 的索引
    （`TlsAlloc`@0x4FA8AC，在 `SchedulerBase::OneShotStaticConstruction` 0x4FA89F 内，`.lst` 名
    `dwTlsIndex`），不是 CRT 的；CRT 的两个槽是 `0x55A234`/`0x55A230`。ConcRT 另有
    `[SchedulerBase+0x18]`、`0x55F14C`、`[ThreadProxyFactoryManager+8]` 等至少 4 个索引
    （`.tmp/redesign-verify/tls-lifecycle.md` §1.1 表）。
  - **不需要 PE TLS 目录也能跑**（无 TLS 目录/回调的结论不变）；但两端宿主必须提供 Fls*/Tls* shim。
- **`[已核]` SEH**：`__tmainCRTStartup` 用 `__SEH_prolog4` + handler table `0x54C858`；
  `_WinMain` 用内联 SEH 帧 + `_WinMain@16_SEH`；`__cinit` 的 C++ 初始化器 0x51C1C0 带 `fs:0` 帧；
  大量业务函数用 `push -1; push handler; fs:0`。新方案按 §1.6 把 C++ EH 翻到宿主异常机制；
  **非 C++ 的 SEH 注册/链**（CRT 的 `__SEH_prolog4`、`__try/__except`、`__XcptFilter`）是启动路径
  实际用到的—必须明确它们在新方案里是翻译、替换还是丢弃（§2 待裁决）。
- **`[已核]` 进程启动没有线程创建**（§1.2）；但旧审计/裁决已确认目标程序有多个后续线程路径。
  本 slice 只指出：装载/CRT 阶段的线程假设是单线程；动态模块/后续 winmm/DSound 线程不属于
  CRT 启动段，它的宿主承载（`thread_local` ctx、TEB/TLS）是 §1.8 的另一项。

### 1.7 当前仓库可对照的装载/入口实现与文档

**已读（只读）**：`apps/emulator-lift/src/core/{image.h,image.cpp,agerc_load.h,agerc_load.cpp,
x86.h,shims.cpp}`、`apps/emulator-lift/src/aot/aot_host.cpp`、`apps/emulator-lift/src/win32-shim/
kernel32_process.cpp`、`apps/emulator-lift/docs/{agerc-image.md,thread-model-feasibility.md}`、
`docs/03-emulator/{address-space.md,call-sites-iat.md,platform-effort.md,entry-binary.md,
observations.md,design-notes.md,aot-function-abi-design.md}`、`docs/03-emulator/defects.md`。

#### 1.7.1 可作为**事实输入**的旧记录

- **PE 读取**：`image.cpp`（2026-12-17 读）——只认 PE32；固定 `imageBase`、**不做重定位**
  （文件头注释：“换基址要先读 `.reloc`（M1 不做）”）；读 `entry_rva/entry_ea`、`size_of_image`、
  `size_of_headers`、导入表、资源目录；`mapPeImageAt` 先全量校验再写；把 PE 头整段拷进 guest
  （理由：guest 可能按 PE 头反查模块）；`setupProcessStructures` 写 TEB/PEB/TLS 数组、命令行/环境块
  （guest 的 exe = `<guest 根>\AGE.EXE`，不是宿主 `--exe` 串）；`ProcessSetup` 记录 guest 的 cmdline/env。
- **AGERC 装载**：`agerc_load.cpp` / `agerc_load.h`——读 PE、优先用 PE ImageBase
  （AGERC=0x10000000），冲突时 fallback `GuestLayout::agerc_fallback_base = 0x40000000`；
  冲突表覆盖 main image/堆/栈/TEB/PEB/TLS/argv/桩页/arena/已提交区域/假模块句柄空间。
  **注意：`mapPeImageAt` 不处理 `.reloc`**——若真走到 fallback，AGERC 的绝对指针仍指向
  0x10000000 一侧；代码把 fallback 标成 “layout bug：heap 移开后 fallback 应永不触发”。
  这是一个**旧实现未覆盖的重定位路径**（`[已核]` 代码事实），新方案不能默认它能 work。
- **地址空间模型**：`docs/03-emulator/address-space.md`——统一 4G 地址空间、扁平/合成/稀疏地址；
  `0x10000000` 预留给 AGERC 的 PE ImageBase、堆 `0x00800000`、VirtualAlloc bump `0x20000000` 等
  是**旧模型的布局选择**（文档明说“不是 Win32 的承诺”）；新方案不能把具体地址当 Windows 语义，
  但“模块/堆/栈/arena 互不相交、确定性”是可输入的布局要求。
- **CRT 在旧 AOT 里是“执行 guest 代码”**：`AotHost::prepare` 设 `cpu_.eip = image_.entry_ea`
  （= 0x4EDBDE）、`fs_base = TEB`、`esp = stack_top-4`，然后从 entry 跑；`aot_host.cpp:219`
  校验 pin（sha256 + entry）；`lift_gen.cpp` 把 PE entry 作为闭包 root 检查（“starting-line invariant”）。
  ⇒ 旧实现证明“把 guest CRT 原样纳入执行面”是可行的；但那是旧解释器/AOT 机制，新方案不自动继承。
- **模块 shim 的 Windows 语义研究**：`kernel32_process.cpp` 头部注释给出
  `GetModuleHandle` / `LoadLibrary` / `GetProcAddress` / `FreeLibrary` 的语义区分与失败码
  （126 vs 127；已在进程 vs 系统可有）；对 AGERC 用真实 PE export directory；`LoadLibrary` 不提供导出。
  这些是对**Windows 语义**的既有取证，可作为新 shim 的输入；具体 fake handle 编号是旧模型。
- **旧文档里已有的 AGERC 装载事实**：`agerc-image.md` §5——"AGERC.DLL" 在 AGE 里只有 3 处代码引用
  （0x48E744 LoadLibraryA、0x48E657/0x48E688 GetFileVersionInfo*）；load 后的版本比较
  （0x4BAF0A..0x4BAF3A），`set:RCVersion` 来自 `SYS4INI.BIN`；图标经 AGERC 的 hInstance；
  原版加壳件的资源 26/40 不可映射、免壳件 40/40。*这些是本轮独立核到的同一批 EA/字符串的
  更细运行期读数；新的独立读数见 §1.1/§1.4。*
- **IAT 事实**：`call-sites-iat.md` §1——IAT 在 `.data`、310 槽、[0x51D000,0x51D51C)、17 个空隙；
  `call [IAT]` 1450 / `mov` 135 / `jmp` 3；`.idata:0x5C1024` 是“遗留原 IAT”（⚠ 见 §1.9 的核对）。
- **AGERC 外部接口面的旧清单**：`platform-effort.md` §3.9——21 个导出、AGE 只取 3 个、
  但有剧本数据指名的通用动态解析（可能取 18 个地图导出中的任一个）、7 DLL/150 导入、
  旧文档建议「AGERC 原生 shim，不 lift」且旧实现故意让对话框/菜单 no-op
  （`observations.md` OBS-20261112-04：`_ShowDialog` 的 `-1` 状态查询被改成返回 1）。
  这些是**旧产品口径**，新方案需要显式决定是否沿用。

#### 1.7.2 **旧 AOT/模拟器机制（新方案不自动继承）**

- `ShimRegistry::bind` 把 IAT 槽写成 shim 桩页 EA；`lift_shim`/`lift_dyn` 的派发；`call reg`
  的静态绑定/回退（`call-sites-iat.md` §4 落点）；`--no-shim-import` 等。新方案 §1.5/§1.8 是
  `guest_fn32` + 函数地址表 + host ABI 真调用，不是这套 dispatcher。
- 旧 AOT 从 entry 执行 guest CRT（选择权在旧实现）；新方案允许“翻译 CRT 代码”或“handle-aware
  等价运行时”，**不能把旧选择当新合同**。
- fake module handle 编号 `0x7F000000 + index*0x10000`、`ShimRegistry` 的导出表/shim 覆盖优先；
  新方案需要一套两端宿主一致、且能承载资源（hInstance）与跨模块导出（`_GetClassObject@4`）的
  handle/模块表合同。
- `AGERC` 装载的 base 选择/`agerc_fallback_base`/不做 reloc 的实现；`Machine`/`AotHost` 的
  `agerc_*` shim 三格；这些是旧装配/运行时机制。
- `aot/closure.txt`、入口派发表/组件/root/promote、`%st`/canonical、BAIL/HANDOFF、trampoline：
  方案 §2 已明确不再作为模型；`call-sites-iat.md` 的静态 import binding 属旧 AOT 优化。
- 旧 `SCOPE` 里的「AGERC 菜单/对话框永久 no-op、`_ShowDialog` 返回 1」是旧产品 de-scope。
- 旧 `docs/03-emulator/entry-binary.md` **不是 guest 入口文档**：它是「**发行二进制**里的配置界面：
  单二进制 vs 两段式」——讨论我们自己的 CLI/GUI target、配置界面、打包/签名；§⑥ 的用户裁决是
  两个 target（CLI + GUI）+ 共享 core。**与 guest 的 0x4EDBDE / `_WinMain` / CRT 无关**，不要混用。

### 1.8 新方案「程序装载 / CRT 初始化 / WinMain 入口」章需要的合同（事实 + 清单，不裁决）

本节只列「方案/审计已定 / 仍缺 / 两端必须成立」；不替方案做决定。
**平台口径**：方案 §0 写「宿主：x64」、审计多处按 win64 叙述；按 `.tmp/redesign-verify/context.md`
2026-12-17 更正，本报告把它们理解为「win x64 与 macOS arm64 同等重要」，不改方案正文。

#### 1.8.1 已由方案/审计/用户口径确定（输入）

- **地址空间/句柄命名空间**：4G guest 空间 + 32 位 handle；`guest_addr32`（arena 偏移）、
  `guest_fn32`（EA/合成函数 handle）、`win_handle32`（内核对象）、模块 handle、宿主指针分离
  （方案 §1.1；审计 §3 表 §0/§1.1）。
- **模块映射规则必须明确**：审计要求「模块按原 imagebase 装载（或定义重定位规则）」。
- **IAT / vtable / COM / GetProcAddress / EncodePointer / 跨模块导出**：都需要**运行期可注册的
  合成 handle + ABI 标签**（审计 §2.6、§3 表 §1.5）；`GetProcAddress` 返回值是 32 位 guest
  函数指针，要被 `call reg` 调用。
- **guest 函数 = host ABI 函数 / 函数地址表**（方案 §1.2/§1.5/§1.8）；shim 是 host 函数、
  guest 交换只用 32 位 handle（§1.10）。
- **CRT/STL 代码按目标代码翻译或等价 handle-aware 运行时**（方案 §1.2、§1.8、§1.10）；
  guest 堆返回 32 位 handle（§1.10）；不把宿主容器/64 位指针暴露给 guest。
- **AGERC 位置**：用户 2026-12-17 裁决为第二模块、后续独立研究，**不能默认为纯 stub**；
  x87→double、真线程（具体清单待确认）等同日裁决；平台按 2026-12-17 更正为 win x64 与
  macOS arm64 同等重要。
- 审计 §5.2 把「程序装载 / CRT 启动 / `_WinMain` 入口」列为仍待裁决；§5.3 建议并入方案章。
- **当前方案没有这一章**：`docs/05-redesign/2026-12-17-lift-technical-plan.md` 只有 §1.1/§1.2/
  §1.5/§1.8/§1.10 的通用句柄/函数/shims 措辞，未写程序装载、CRT、WinMain、动态模块。

#### 1.8.2 仍缺的合同项（本 slice 的缺口清单；每条附本轮证据）

| # | 合同项 | 现状（已定/缺） | 本轮证据 / 需要写清什么 | 两端必须成立 |
|---|---|---|---|---|
| A | **4G 内模块映射与基址** | 缺具体规则 | AGE 无 `.reloc`+无 DYNAMIC_BASE ⇒ 必须落 0x400000；AGERC PE ImageBase=0x10000000、`.reloc` 在、DYNAMIC_BASE 置位 ⇒ 可选原位或重定位；旧实现只支持原位（不做 reloc）。需定：布局里为两个模块预留哪段 / 冲突时 abort 还是重定位 / 是否实现 `.reloc` 应用 | win x64 + macOS arm64 都要同一布局/同一结果 |
| B | **模块 handle 命名空间与稳定性** | 缺 | 本 slice 的 32 位用法：hInstance=0x400000、RCDLL/DLL 字段、AGERC 的 hinstDLL、`GetModuleHandleA(NULL)`、句柄可被比较/传给资源 API。需定：主模块/AGERC/系统 DLL 的 handle 值域；是否=基址；无镜像/未装载时的 0 + LastError；两端一致 | 两端必须同一套语义（值可不同但规则同） |
| C | **IAT → `guest_fn32`** | 缺映射细节 | 310 个导入函数（307 名 + 3 序号）；OFT=0，IAT 文件值为 hint/name RVA；DataDirectory[12] 不可信（覆盖不全/溢出）；需要：load-time 解析、每个导入唯一的合成 handle、函数地址表条目/ABI 标签、与 `call reg` 的衔接、跨模块（系统 DLL/AGERC）分流；**不能**只按静态 EA 查表 | 两端各自的 shim 实现都要给同一 guest-visible 值/行为 |
| D | **PE 导出表 / GetProcAddress** | 部分（原则有，实现合同缺） | AGE 导出 1 个 `_GetClassObject@4`；AGERC 导出 21 个且是 5 字节 thunk；AGERC DllMain 要 `GetModuleHandleA(NULL)` + `GetProcAddress(AGE export)`；系统 DLL 导出由 shim 回答；`GetProcAddress` 的 126/127、ordinal、`MAKEINTRESOURCE` 序号、AGERC 的“未 LoadLibrary 就没有句柄”需定 | 两端都必须能查 main/AGERC 的真实 PE 导出；系统导出两端 shim 可用性需对齐 |
| E | **LoadLibrary / FreeLibrary 与 DllMain** | 缺 | AGE 至少 21 次 LoadLibraryA + 2 次 LoadLibraryW；AGERC 是唯一被当作真实 guest 模块装载的；`LoadLibraryA("AGERC.DLL")` 的名称查找语义（Win32 搜索路径、cwd vs exe 目录）需定；DLL_PROCESS_ATTACH 的 DllMain 会让**AGERC 反查 AGE 导出**；`FreeLibrary` 在 RCDLL 析构被调；重复装载/引用计数需定 | 两端都要实现“模块装载=映射+注册导出+DllMain 调用”，并且失败码/返回值同形 |
| F | **静态初始化：C（7）/ C++（16）/ 顺序 / 参数** | 事实已核，合同缺 | `__initterm_e(0x51D568,0x51D588)` 返回非 0 早停；C++ 表 0x51D520..0x51D564 的 16 个顺序固定、无参数；需决定：翻译 __cinit/表还是 host 预先执行；若 host 执行，要复现顺序、失败语义、每个初始化器的副作用（含 `SetUnhandledExceptionFilter`、`InitializeSListHead`、std::string 构造等） | 两端一致（顺序与失败语义是 guest 可观察） |
| G | **atexit / 前终止 / 退出** | 事实已核，合同缺 | 9 个全局析构 + 1 个 `_atexit(0x50449E)` + 1 个条件 `_atexit(0x51C2E0)`；`doexit` 的 atexit 链→`0x51D58C..` 3 函数→空表→`ExitProcess`；`_WinMain` 0/-1；需定 atexit 表与析构顺序、C++ EH 清理、进程退出建模（`ExitProcess` shim、退出码） | 两端一致 |
| H | **`_set_new_handler` / `_set_se_translator` / 异常注册** | 位置已核，合同缺 | 安装点在 `sub_412290`（不是启动）；参数 `sub_453A00`/`sub_4539B0`；清 NULL 在 0x41389C/0x4138A3；CRT 的 `__SEH_prolog4` / `_WinMain@16_SEH` / `SetUnhandledExceptionFilter(__CxxUnhandledExceptionFilter)` / C++ EH（`__CxxFrameHandler3`）；需定这些在新方案里：翻译/替换/丢弃，及 SEH→C++ 桥（审计 §5.2 未决） | 两端一致；平台 ISV/EH 机制不同，必须做同一 guest 可见行为 |
| I | **命令行 / 环境 / 代码页** | 入口事实已核，合同缺 | `GetCommandLineA`@0x4EDB20、`__crtGetEnvironmentStringsA`@0x4EDB2B、`__setargv`/`__setenvp`、`__wincmdln`、WinMain 的 `NH`/`D=`/`DOF=`/`RPATH=` 等键；需定：guest 的 exe 路径/argv/env 从哪来（旧实现用 `<guest 根>\AGE.EXE`，非宿主 --exe 串）；A/W 编码（CP932 vs UTF-16）；空/非法 argv 的失败语义 | 两端一致；Windows 用 CP932，macOS 也必须给同一 guest 可见字符串 |
| J | **TEB / TLS / FLS** | 事实已核，合同缺 | 无 PE TLS 目录/回调；`fs:0` 是 SEH 链；CRT **至少两个 OS 索引**（`0x55A234` getter 槽 + `0x55A230` PTD 槽；FLS 正常路径 / TLS 回退），两者都必须保持每线程语义；`0x55EF58` 是 ConcRT SchedulerBase 索引、不是 CRT 的；guest 无 `fs:2C` 访问；方案 §1.4 说 guest ctx `thread_local`。需定：TEB 布局/字段（fs:0、fs:2C、fs:30…）是合成还是 host 原生；TLS 数组/FS 段基址如何在两端承载；FlsAlloc/FlsGetValue/FlsSetValue/FlsFree 与 Tls* 的 shim（含 FLS callback `_freefls` 与 PTD 释放语义）；CRT 启动前这些 API 就要可用 | 两端必须提供同一 guest TEB/TLS 视图；host 原生 TEB/TLS 都不能直接当 guest 的 |
| K | **资源 / 版本 API** | 事实已核，合同缺 | AGE `.rsrc` 有图标/清单/版本；AGERC 40 条资源（含 `IDI_ICON1`、菜单/对话框）；`LoadIconA(AGERC hInstance,...)`、`GetFileVersionInfoA("AGERC.DLL")`/`VerQueryValueA`、`CreateDialogParamA` 等；需定：shim 从 guest 内存还是磁盘读、句柄→模块资源映射、资源可见性/不显示 AGERC 内部 bug | 两端都要能读 guest PE 资源/版本（不能依赖宿主 Win32 的 32 位模块） |
| L | **GDI/User32 模块 API 与 GUI 副作用** | 事实已核（存在），合同缺 | WndProc/消息循环/Quit 走 `PeekMessageA`/`GetMessageA`/`DispatchMessageA`/`PostQuitMessage`/`SendMessageA`；`_WinMain` 的窗口类/图标/定时器/信号量；AGERC 的菜单/对话框。新 lift 的宿主层必须承载 | 两端；macOS 无 Win32 模块 API，全部自写 |
| M | **动态模块的“任意名字”路径** | 缺 | 两处 LoadLibraryA/GetProcAddress 的 DLL 名/导出名来自引擎数据（旧文档称由剧本数据指名）；可能是 AGERC 的地图导出，也可能是任意外部 DLL。需定：只允许已知 shim 模块/清单 → abort；还是支持加载并翻译任意 PE；AGERC 18 个地图导出怎么处理（读导出表 vs shim） | 两端 |
| N | **翻译范围：CRT 与 AGERC** | 缺口/需裁决 | 旧实现：guest CRT 从入口执行 + AGERC 真模块翻译（或旧 shim）；新方案：`CRT/STL 翻译或 handle-aware 运行时` 未定；AGERC 是否翻译 / 只 shim / 子集；这两个决定决定 A–M 的实现形态 | 两端都要给出该决定并验证 |
| O | **跨模块函数指针/对象 ABI** | 依据方案 §1.5/§1.10，细节缺 | `_GetClassObject@4` 返回 `[0x55E1BC]+0xAA514`（对象指针）；AGERC 通过它回 AGE；`GetProcAddress` 返回的 32 位函数指针被 call；`__thiscall`/`stdcall`（AGERC 导出是 stdcall，20 字节参数）需 ABI 标签；跨模块对象布局/堆共享旧文档标待核 | 两端一致 |
| P | **两端宿主承载差异（必须显式写）** | 缺 | win x64：宿主能调 Win32，但 guest 的 PE 是 x86-32，不能把 x86-32 的 AGERC.DLL 直接塞进 64 位宿主进程；guest 的 32 位模块 handle/指针不能交给宿主 API。macOS arm64：没有 Win32 API，也没有 x86-32 原生产物可执行；PE 载入/资源/版本/模块/api 全部自写。⇒ **两端都必须自己实现 guest 侧模块装载与 Win32 模块 shim**；不能用“在 Windows 上调真 LoadLibrary”当路径；平台差异要写进验收矩阵 | **必须两端成立** |
| Q | **验收 / 观测 oracle（本 slice）** | 缺 | 旧 AOT 以“从 entry 跑、pin sha256+entry、closure 含 pe-entry”为形；新方案需要有各条合同在 win x64 与 macOS arm64 上的可执行判据（或明确哪些是平台手测、哪些是静态） | 两端 |

#### 1.8.3 平台承载的具体差异（写进合同，不裁决）

- **Windows x64 宿主**：
  - 能提供 Win32 API（文件/注册表/COM/窗口等），但**不能**把 guest 的 32 位模块/函数指针/结构
    直接交给 64 位宿主 API；`agent` 的 4G guest 地址空间的访问仍必须经 `base+32bit handle`
    的访存 helper。
  - `GetModuleHandleW(L"KERNEL32.DLL")` / `FlsAlloc` / `GetFileVersionInfoA` 等在 guest 里被调用时，
    回答应来自 **shim 的 guest-visible 语义**，不是宿主进程自己加载的 64 位 kernel32/version.dll
    的句柄（[已核] 旧 shim 的注释也这样要求）。
  - `LoadLibraryA("AGERC.DLL")` 若在 win x64 上调用宿主 `LoadLibraryA` 会因 32 位 DLL 与 64 位
    进程不兼容而失败（**`[推断，待 Windows 实测]`**）——不能把这条当“Windows 上可以走系统 loader”。
  - 需要在 Windows 上实测：PE32 映射 / 资源 / 版本 / 文件 API 的 guest 语义、`GetVersionEx`/
    `GetSystemInfo` 等宿主相关答案（旧 shim 已定 XP 5.1 口径）。
- **macOS arm64 宿主**：
  - 没有 Win32 API、没有 Windows loader、不能原生执行 x86-32；所有模块 API/资源/版本/对话框/
    注册表都要 shim 自己实现；
  - 需要实测：同一套 guest 模块语义（handle、IAT、导出、DllMain）在 mac 上是否成立；
    编码（CP932/UTF-16）、文件路径（guest 路径）、资源解析与 Windows 端一致；
  - 不能把 macOS 的结果推给 win x64，反之亦然（按 context.md 2026-12-17 口径）。
- 共同点（两端都必须）：**guest 的 4G 地址空间、模块/函数/对象句柄都是 32 位值**；
  主模块句柄（0x400000 或约定值）与 AGERC 句柄必须在两端一致地可用于 `GetProcAddress`/资源 API；
  IAT 绑定结果、跨模块导出返回值必须是 32 位 `guest_fn32`。

### 1.9 与审计 / 旧文档的差异与补充（明确列出）

1. **审计没提但已核**：
   - 无 TLS 目录 / 无 TLS 回调（`dir[9]=0`）；无 LoadConfig（`dir[10]=0`）；AGE 有 **1 个导出**
     `_GetClassObject@4`（导出目录 `dir[0]=0x1C0000/0x4C`）。
   - AGERC 的 `_DllMain@12`（0x10034CA0）在装载时反查 AGE 的 `_GetClassObject@4`，AGERC 的
     `_OperateMenu`/`_ShowDialog` 关联代码又用它取 `"AGE:reg"`/`"AGE:IAGEService"`。
     这与审计 §2.6 只写“AGE 静态导入无 AGERC / AGE LoadLibrary AGERC 取 3 导出”的**单向**描述不同：
     存在双向动态依赖；审计 §5.1 的 AGERC 清单也未列。
   - CRT 启动里的隐藏动态解析：`__mtinit` 用 `GetModuleHandleW(L"KERNEL32.DLL")` 后
     `GetProcAddress` 4 个 Fls*（失败回退 Tls*）。这不在 `.lst` 展开的 GetProcAddress 列表里，
     是折叠函数按 PE 字节补出来的。
   - AGERC 的版本检查：`sub_48E730` 成功后调 `sub_48E640`（`GetFileVersionInfoA`/
     `VerQueryValueA` 从**磁盘**读 AGERC 版本 → `[RCDLL+0x14]`），`_WinMain` 0x4BAF0A 与
     `set:RCVersion` 比较；不匹配就弹窗退出。审计 §2.6/§5.1 未列。
   - `.text` 里 `.text`/`poly` 之外还有两个无名节、`.rsrc` 等节的权限是 RW（不是常见的只读）。
   - IAT 目录 `DataDirectory[12]` 与 descriptor 汇总的 IAT 区间不重合（见 §1.1）。
2. **审计措辞需要修正**：
   - §2.6「IAT 槽初始值是宿主导入地址（如 0x51D1AC=0x001C1B92）」：`0x1C1B92` 是 hint/name RVA
     （指向 `OutputDebugStringA`），不是宿主导入地址；**loader 才会把它写成导入地址**。
   - §2.3「退出清理是 `_WinMain@16` 的 C++ `catch(...)`」：EH 元数据表明 try 区是 state 4
     （0x4BB51C..0x4BB55A），`catch(...)` 0x4BB564 只兜住清理段，不捕 Quit；
     Quit 的 `Command_Exit_Exception` 在 `sub_412290` 内 catch@0x413551。
   - §2.4「TLS 仅 CRT 单索引 dwTlsIndex」**不成立**（review-r2 §D.2 同）：
     `dwTlsIndex`（`0x55EF58`）是 **ConcRT SchedulerBase** 的索引（`TlsAlloc`@0x4FA8AC，在
     `SchedulerBase::OneShotStaticConstruction` 0x4FA89F 内）；CRT 使用 **`0x55A234`**
     （`TlsAlloc`@0x4F0D86，getter 槽）与 **`0x55A230`**（`FlsAlloc`/TLS fallback，PTD 槽）
     两个 OS 索引；CRT 优先 FLS、失败回退 TLS，两个索引都需保持每线程语义；ConcRT 另有至少
     4 个索引（见 `.tmp/redesign-verify/tls-lifecycle.md` §1.1）。无 PE TLS 目录/回调、
     无 `fs:2C` 的结论仍成立。
3. **审计 + 旧文档一致、本轮独立复现**：
   - 导入 18 DLL / 310 函数（307 名 + 3 序号）；AGE 无 AGERC 静态导入；
   - `_set_se_translator`@0x4122CE / `_set_new_handler`@0x4122D8；
   - AGERC 3 个导出及实现 EA（经 5 字节 jmp thunk）；
   - WndProc 0x4B92F0 无 EH、`lpfnWndProc` 0x4BA973、`PostQuitMessage` 0x4B9691；
   - `.text` RWX、无 `.reloc`、无 debug dir；
   - 入口 0x4EDBDE（PE entry）与 `_WinMain@16` 0x4BA890。
4. **旧文档的一处存疑（`call-sites-iat.md` §1）**：它说「`.idata:0x5C1024` 是遗留的原 IAT，
   代码零引用」。本轮把 EA 0x5C1024 读成该处 dword = `0x11D438`，且该地址落在
   **导入描述符表**（0x5C1000 起，20 字节/条；0x5C1024 是第 1 条描述符的 FirstThunk 字段）里。
   本轮没有找到一份独立的 `.idata` IAT 副本；请按“描述符字段”理解，不要把 0x5C1024 当 IAT 槽。
   （若旧文档另有所指，需要它给出对应字节读数；本报告只陈述本轮读数。）
5. **审计 §5.1 的 AGERC 来源说明**：`AGERC.DLL` 磁盘 sha `6241de66…`（本轮直读）与
   `corpus/disasm/files/AGERC.DLL.lst` 头部的输入 sha `F48D1C0F…` 不同（旧文档 `agerc-image.md`
   已说明：A 汉化免壳件 vs B `.lst` 原件的差异；`.text`/`.data`/`.reloc` 逐字节相同，
   差异在 `.rsrc`/少量 `.rdata`/`.idata`）。本报告只在“装载/句柄层”使用磁盘 A 的 PE 头和导出表，
   并在需要跨到 `AGERC.DLL.lst` 时按旧文档的 A/B 关系（EA 相同）理解；AGERC 内部语义不在本轮。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

> 静态可达 ≠ 运行期可达；“没看到调用”只说明下界（间接/折叠/取址都未穷尽）。
> 本轮只在一台 macOS arm64 上做只读分析，**没有运行产品、没有 Windows 实测**。

### 2.1 必须 Windows（或两端各自）运行才能确认

1. **`LoadLibraryA("AGERC.DLL")` 的真实行为**：按 Win32 搜索路径找到哪一份文件（游戏根? cwd?）、
   返回的 HMODULE/`GetLastError`、DllMain 返回 1 后的状态；无 AGERC 时错误码（126）和
   MessageBox 文案（AGE 侧 0x48E758 / 0x48E7D5 两条）。
2. **AGERC DllMain 的反向解析**：在 `LoadLibraryA` 过程中 `GetModuleHandleA(NULL)` 是否返回
   AGE 的模块句柄；`GetProcAddress("_GetClassObject@4")` 是否成功；AGERC 的静态初始化
   （`dword_10150E68`）在 attach 时的初值/执行顺序；后续 `"AGE:reg"`/`"AGE:IAGEService"` 返回的
   对象指针与 AGE `dword_55E1BC+0xAA514` 的实际对应。
3. **AGERC 资源/版本的实际使用**：`LoadIconA(hInstAGERC,"IDI_ICON1")` 返回非空；
   `WNDCLASSEXA` 实际图标；`GetMenu`+`_OperateMenu@16` 实际菜单；`_ShowDialog@12` 打开设置框；
   `GetFileVersionInfoA("AGERC.DLL")` 返回 39 与 `set:RCVersion`（SYS4INI）实际值比较的结果；
   汉化安装树下 AGERC 的 `FileVersion`/资源差异。
4. **脚本指名的动态解析**（`sub_4229D0`/`sub_42FEF0`）：正常游玩中是否被调用、从哪个数据源拿到
   DLL 名/导出名、实际请求的是不是 AGERC 的 `_SetNameLenMax@20` 等；旧文档 `platform-effort.md`
   §3.9 的 TITLE→LoadData 测试需在两端复跑（该读数属旧设备旧轮）。
5. **其它动态模块**：`DSOUND.DLL`/`DDRAW.DLL`/`dwmapi.dll`/`COMCTL32.DLL`/`OleAut32.dll`/
   `USER32.DLL`/`Shell32.dll` 的 `LoadLibrary`/`GetProcAddress` 结果（尤其是现代 Windows 上
   `DwmEnableComposition`、`SHGetFolderPathA`、`_TrackMouseEvent` 等可选导出是否仍存在/返回 0）；
   哪些在正常路径触发；`FreeLibrary` 后的句柄/指针是否仍可用（旧实现恒 TRUE）。
6. **CRT 启动的真实依赖**（两端各自）：`GetModuleHandleW(L"KERNEL32.DLL")` 返回非 0、Fls*
   或 Tls* 路径哪条被走、`HeapSetInformation`/`HeapCreate`、`GetStartupInfoW` 返回值、
   `GetCommandLineA`/`__crtGetEnvironmentStringsA`/`__setargv`/`__setenvp` 的实参、退出时
   doexit 的 atexit/前终止数组执行顺序、`ExitProcess` 路径。
7. **Quit/SEH 路径在真机/宿主上的行为**：Windows 真机 `_set_se_translator` 收到
   硬件异常时构造的 `SE_Exception`/CONTEXT（新方案若保留，需要宿主故障捕获与 guest x86 CONTEXT
   合成；审计 §5.2 未决）。当前静态只看到调用点/函数体，无法验证结构化异常到 C++ catch 的
   运行期链路。
8. **线程**（审计 §5.2 已有）：CRT 启动没有 `CreateThread`，但主循环/DSound/DShow/MF/winmm
   等后续路径可能建线程；哪些在正常路径可达、两端宿主如何提供每线程 TEB/TLS、`thread_local`
   语义。本 slice 只确认与启动相关的约束（无 PE TLS 目录/回调、fs:0 SEH 链）。
9. **Windows x64 宿主上的 32 位模块限制**：本轮 `[推断]` Windows x64 不能直接 `LoadLibraryA`
   32 位 guest DLL（ERROR_BAD_EXE_FORMAT 类）；需在 Windows 上用同一 PE 实测确认，
   并把“两端都自实现 guest loader”写进合同。
10. **macOS arm64 宿主的同套语义**：模块映射/handle/导出/资源/版本/编码/文件路径/对话框 API
    全部需 mac 实测；本轮只有静态分析，mac 上的运行期读数 [待核]。

### 2.2 静态上仍未核（本 slice 范围）

- `__cinit` 的 `[0x55F2FC]` 间接调用（参数 0,2,0）身份；两个空 `_initterm` 循环
  （0x543CB8/0x543CC0）对应的具体 CRT 数组类别；0x543C80..0x543CB7 那段 RVA 表的用途；
  **不影响本轮事实**（运行时都是空/间接），但属 `[待核]`。
- 所有折叠函数里可能还有更多 `LoadLibrary`/`GetProcAddress`/`LoadLibraryW` 调用（本轮只补了
  `__mtinit` 等显式检查的），以及通过 `call reg`/对象字段的间接模块调用 —— 名单是下界。
- `sub_412290` 的完整业务语义（主循环/命令系统/`Command_*` 异常族）不在本 slice；只在 Quit 链上
  用它的事实。
- AGERC 的内部实现语义（UI/菜单/地图导出/`/RTC`/`_except_handler`/longjmp/`setjmp`）明确延后，
  本轮不研究；只核到装载/句柄/导出表/资源与 `_GetClassObject@4` 的跨模块关系。
- 旧 AOT/新方案对 `EncodePointer/DecodePointer`、RTTI、`__CxxUnwind` 等未在本 slice 展开。

---

## 3. 复跑命令与读数清单

> 日期：2026-12-17（Asia/Shanghai）· 工作树 `/Users/nekosu/Documents/Projects/amayui-re`（main）
> 所有脚本/输出都在 `.tmp/redesign-verify/startup-loading/`（临时、不入库；`csdis` 是
> clang++ 链接 `/opt/homebrew/lib/libcapstone` 的一次性反汇编器）。

### 3.1 已生成的脚本 / 输出

| 文件 | 用途 |
|---|---|
| `.tmp/redesign-verify/startup-loading/pe.mjs` → `pe-out.txt` | 头/节/目录/导入/TLS/debug |
| `pe2.mjs` | IAT 槽 ↔ 导入名、poly thunk → IAT、AGE/AGERC 导出表 |
| `pe3.mjs` → `pe3-out.txt` | 资源树、AGE / AGERC |
| `tables.mjs` | 按 EA 读 32 位表（0x51D520、0x51D568、0x543CB8…） |
| `csdis.cpp` → `csdis` | capstone x86-32 逐字节反汇编 |
| `annot.mjs` | 把 `csdis` 输出回标 `.lst` 符号 / 引用 |
| `callsites.mjs` → `callsites-out.txt` | 动态模块 API 调用点清单（显示 EA、所在 proc、最近字符串） |

### 3.2 关键读数（均本次独立读取）

- PE：`AddressOfEntryPoint=0x0EDBDE`、`ImageBase=0x400000`、入口 EA **0x4EDBDE**；
  8 节；`.text`/`poly` RWX；`BaseReloc=0`；`Debug=0`；`TLS=0`；`LoadConfig=0`；
  `Export=1`（`_GetClassObject@4`@0x4B52F0）；`Import=18 DLL / 310 func`；
  `Resource` 在 0x161000/0x4DE48。
- 入口 0x4EDBDE 字节：`E8 E1 68 01 00 E9 89 FE FF FF`；`start` 0xA 字节。
- 静态表：C 初始化 7 个（0x4E86D0、0x4EDE91、0x4EE07A、0x4F110F、0x4F1644、0x4F3EC2、0x503DFE）；
  C++ 初始化 16 个（0x51C25A、0x51C265、0x51C270、0x51C291、0x51C27B、0x51C29D、0x51C286、
  0x51C236、0x51C140、0x51C160、0x51C180、0x51C1A0、0x51C1C0、0x51C220、0x51C24C、0x51C2A9）。
- `_WinMain@16` 0x4BA890（`retn 10h`）；入口参数 hInstance=0x400000、hPrev=0；
  `sub_48E730` 唯一调用点 0x4BA92F；AGERC 对象字段 +4/+8/+0Ch/+10h/+14h。
- AGERC 导出 21 个；`_GetInstance@0` 0x10033121→0x10034D50；`_ShowDialog@12` 0x10033446→
  0x10034D90；`_OperateMenu@16` 0x10032A69→0x10034DF0；AGERC DllMain 0x10034CA0；
  `GetModuleHandleA(NULL)` 0x10034CDE；`GetProcAddress` 0x10034CF9；
  `"AGE:reg"` 在 0x10034E19 / 0x10038360，`"AGE:IAGEService"` 在 0x10034E40 / 0x10038387。
- `fs:`：AGE 2293 次全 `fs:0`（706 `large fs:0` + 1587 `large fs:0,`），无 `fs:2C`；AGERC 19 次 `fs:0`。
- TLS/FLS：PE 无 TLS 目录/回调；CRT `__mtinit` 正常路径 FLS、失败回退 TLS；两个 OS 索引
  `0x55A234`（`TlsAlloc`@0x4F0D86，每线程缓存 getter 函数指针）与 `0x55A230`（`FlsAlloc`/回退，
  PTD 槽）；`0x55EF58`（IDA `dwTlsIndex`）是 ConcRT SchedulerBase 的索引、不是 CRT 的。
- 展开层模块 API：LoadLibraryA 19 直接 + 2 间接 = 21；LoadLibraryW 2；GetProcAddress 31
  （+折叠层 4 FLS 隐藏 = ≥35）；GetModuleHandleA 展开 1（0x4EC6EF）+ 折叠 `__mtinit`
  GetModuleHandleW（0x4F0CED）+ AGERC 的 0x10034CDE；FreeLibrary 展开 28 个 `j_*`。

### 3.3 复跑提示

```bash
# 从头复现本报告的主要读数（在仓库根跑）
node .tmp/redesign-verify/startup-loading/pe.mjs
node .tmp/redesign-verify/startup-loading/pe2.mjs corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x51d1ac
node .tmp/redesign-verify/startup-loading/pe2.mjs corpus/assets/agerc/AGERC.DLL 0x10033121
node .tmp/redesign-verify/startup-loading/pe3.mjs corpus/assets/agerc/AGERC.DLL
node .tmp/redesign-verify/startup-loading/tables.mjs 0x51d520 0x51d568
node .tmp/redesign-verify/startup-loading/annot.mjs 0x4eda71 0x16d
node .tmp/redesign-verify/startup-loading/annot.mjs 0x4ba890 0x40
node .tmp/redesign-verify/startup-loading/callsites.mjs
```

（`node tools/disasm.mjs --at --ea 0x4EDBDE --bytes 16` / `--search --match ...` 可作为独立工具核对；
`node tools/disasm-fn.mjs callers 0x48E730 / 0x412290` 复核调用方。）

---

## 4. 边界与未做

- **没有改任何 tracked 文件**；没有构建产品、没有跑 `pnpm test`/`ctest`、没有 commit、没有起子代理。
- 只读文件（tracked）：`docs/05-redesign/2026-12-17-lift-technical-plan.md`、
  `docs/05-redesign/2026-12-17-lift-plan-audit.md`（及 `review-r4-calls.md`、旧的 `README`/附件
  按需引用）、`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`、
  `corpus/assets/agerc/AGERC.DLL`、`corpus/disasm/files/{AGE.EXE__dumped.sectfix.EXE,AGERC.DLL}.{lst,c}`；
  `tools/disasm.mjs`、`tools/disasm-fn.mjs`、`tools/lib/ledger.mjs`；旧实现/旧文档：
  `apps/emulator-lift/src/core/{image.h,image.cpp,agerc_load.h,agerc_load.cpp,x86.h,shims.cpp}`、
  `apps/emulator-lift/src/aot/aot_host.cpp`、`apps/emulator-lift/src/win32-shim/kernel32_process.cpp`、
  `apps/emulator-lift/docs/{agerc-image.md,thread-model-feasibility.md}`、
  `docs/03-emulator/{address-space.md,call-sites-iat.md,platform-effort.md,entry-binary.md,
  observations.md,design-notes.md,aot-function-abi-design.md,defects.md}`（只读；未跑这些文档里的运行读数）。
- **一次性脚本/输出**：`.tmp/redesign-verify/startup-loading/`（`pe*.mjs`、`tables.mjs`、
  `callsites.mjs`、`annot.mjs`、`csdis.cpp`/`csdis` 与 `*-out.txt`）。脚本/产物本来就不会入库；
  `.tmp/**` 已被 gitignore（但本报告文件本身也在 `.tmp` 下，按本任务约定写入）。
- **`git status --porcelain`**：开始时（2026-12-17 11:54 首次运行该命令）**无输出（干净）**；
  12:08 复查时曾出现 `?? refs.err`、`?? refs.txt`、`?? vcall4.err`、`?? vcall4.txt`（根目录；
  mtime 11:57/12:05，**不是本 slice 生成**，本 slice 未创建/读取/移动/删除它们）；12:47 本轮修正后
  复查 = **无输出（干净）**。本 slice 的写入只有 `.tmp/redesign-verify/startup-loading.md`
  与 `.tmp/redesign-verify/startup-loading/` 下的脚本/输出。
- **没做**：AGERC 内部语义（`/RTC`、菜单/对话框、18 个地图导出、`/except_handler`、longjmp）、
  线程可达性、`EncodePointer/DecodePointer` 语义、RTTI、`__CxxUnwind`、指令清点复算、
  原型复跑/Windows 实跑；这些属于其它 slice 或 §2 的运行期验证。
