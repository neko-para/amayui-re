# loader-win64 — win x64 验证报告（2026-12-18）

> slice：**win-loader**（Windows loader / 模块 / 线程通知宿主语义）。日期：2026-12-18（Asia/Shanghai）。
> 宿主：Windows 11 家庭版中文版，NT 10.0.26300.0，x64；AMD Ryzen 7 7735H（16 逻辑核）；页大小 4096。
> 工作区：`E:\Projects\amayui-re`（main）。一次性源码/二进制/日志：`E:\Projects\amayui-re\.tmp\lift-win-verify\loader\`。
> 本报告只新增该文件；不改产品实现、不改 `apps/**`、不改 `corpus/**`/`dist/**`/`links/**`/`saves/**`。
> 标签：**`[已核·win64实测]`** = 本机探针直接读数；**`[推断]`** = 由读数推广/映射；**`[待核]`** = 需新 lift 实现或运行 guest 才能确认。
> 输入文档：`docs/05-redesign/2026-12-17-lift-module-design/01-loader-modules-startup.md` §3.4/§3.5/§4.3/§5.7/§6.4、`10-win32-shim.md`；`.../2026-12-17-lift-verification/startup-loading.md`、`summary.md` §1/§4、`decisions.md`。

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据/读数 |
|---|---|---|
| 1. 32 位 PE 能否被 64 位宿主当模块装载 | **不能**。AGE 与 AGERC 的 `LoadLibraryA`、`LoadLibraryExA(flags=0 / LOAD_WITH_ALTERED_SEARCH_PATH)` 均失败 `NULL + 193`（ERROR_BAD_EXE_FORMAT）。但 `LOAD_LIBRARY_AS_DATAFILE`/`AS_DATAFILE_EXCLUSIVE`/`AS_IMAGE_RESOURCE` **能成功**做只读映射，返回的是**带低位标记的 datafile/image-resource 句柄**（如 `…0001`/`…0002`），不是模块句柄。 | 见 §2.1。datafile 句柄上 `GetModuleHandleA`/`GetProcAddress`/`GetModuleFileNameA` 全部失败 `0/非0 + 126`，`GetModuleInformation` 失败 `+6`（ERROR_INVALID_HANDLE），`FreeLibrary` 成功。 |
| 2. 资源与版本（宿主 API） | 宿主**可以**直接按文件路径读 32 位 PE 的版本资源：AGE `FileVersion="4.60B"`/固定版本 `4.60.2.0`，AGERC `FileVersion="39.1.0.0"`/固定版本 `39.1.0.0`。datafile 句柄上可 `EnumResourceTypesA`/`EnumResourceNamesA`/`FindResourceA`/`LoadResource`/`LockResource`/`SizeofResource`；AGERC 的 `IDI_ICON1` 可用 `FindResourceA` 找到（`LoadIconA` 亦返回非 0）；AGE 无 `IDI_ICON1`。`GetFileVersionInfo*` **没有**接受模块/datafile 句柄的重载，只能按文件名读。 | 见 §2.2；原日志 `logs/pe32_probe.log`。 |
| 3. DllMain 线程通知 | **`[已核·win64实测]`** `DLL_PROCESS_ATTACH/DETACH` 在 loader 调用线程上；`THREAD_ATTACH` 在新线程的入口**之前**、`THREAD_DETACH` 在线程入口**返回之后**，两者的 `GetCurrentThreadId()` 都是该新线程。`CREATE_SUSPENDED` 线程在 `ResumeThread` 之前**不**收到 ATTACH；`_beginthreadex` 与 raw `CreateThread` 同形。**重要意外**：LoadLibrary 之前创建且仍在运行的线程，不补发 `THREAD_ATTACH`，但它在 DLL 仍装载时退出会收到 `THREAD_DETACH`（3 次独立运行一致）。`ExitProcess` 给已装载 DLL 发 `PROCESS_DETACH`（`lpReserved != NULL`），**不**给仍存活线程发 `THREAD_DETACH`；`FreeLibrary` 在活线程存在时立即发 `PROCESS_DETACH`（`lpReserved == NULL`）并卸载，之后该线程退出不再有通知。 | 见 §2.3；日志 `logs/{basic,prethread,exitalive,freelive,freesuspended}_*.log` 与 `prethread_rerun*`。 |
| 4. 可选项（错误码/搜索路径/模块范围） | `GetProcAddress` 在 datafile 句柄上（含已知导出与缺失导出）均 `0 + 126`；`GetModuleHandleA` 对 datafile 句柄不登记名称；`GetModuleInformation` 对 datafile 句柄返回 `0 + 6`，对正常装载的 64 位 DLL 成功。宿主搜索路径观察：cwd 在仓库根时，裸名 `tdll.dll` 可由 exe 目录找到；`LOAD_LIBRARY_SEARCH_APPLICATION_DIR` 亦找到；不存在的名字 `NULL + 126`。 | 见 §2.4。 |
| 5. 仍 blocked 的 01 §6.4 items | AGERC DllMain 反向回调（`GetModuleHandleA(NULL)`→`GetProcAddress("_GetClassObject@4")`、`"AGE:reg"`/`"AGE:IAGEService"`）、guest 资源/版本走自建 PE 解析、V6–V13 启动探针、退出码、loader limit 等**均未做/不做成通过**；需要新 lift 的模块表/镜像/entry/shim 实现才能运行。 | 见 §3。 |

## 1. 环境与复现

### 1.1 环境读数（`logs/env.log`）

- OS：`Microsoft Windows NT 10.0.26300.0`（Windows 11 家庭版中文版，x64）；页大小 4096；QPC 频率 10,000,000 Hz。
- CPU：AMD Ryzen 7 7735H with Radeon Graphics，8 核 / 16 逻辑处理器。
- 编译器/工具：
  - `clang-cl` 22.1.2，target `x86_64-pc-windows-msvc`（LLVM 位于 `C:\Program Files\LLVM\bin`）；链接器 `lld-link`。
  - 通过 `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat` 提供 MSVC 头/库；该环境里的 `cl` 为 `19.51.36256 for x64`。
  - 构建 flag：`/nologo /EHsc /MD /O2 /std:c++17`；DLL 加 `/LD`；`pe32_probe.exe` 链接 `psapi.lib version.lib user32.lib`。
- 二进制架构（`llvm-readobj --file-headers`）：`AGE.EXE__dumped.sectfix.EXE`、`AGERC.DLL` 为 `IMAGE_FILE_MACHINE_I386 (0x14C)`；`tdll.dll`、`thread_probe.exe`、`pe32_probe.exe` 为 `IMAGE_FILE_MACHINE_AMD64 (0x8664)`。
- 资产 SHA256（探针后复核，与探针前一致）：
  - AGE：`1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`
  - AGERC：`6241DE666D2F533B66BD48CCD09FA5277ACEC6473BF099C7B81B0B2C113F977A`

### 1.2 构建与运行命令

```powershell
# 构建（vcvars64 + clang-cl；完整输出见 logs/build.log）
cmd /c E:\Projects\amayui-re\.tmp\lift-win-verify\loader\build.bat

# 1/2/4：32 位 PE 的 LoadLibrary / datafile / 资源 / 版本探针
$l='E:\Projects\amayui-re\.tmp\lift-win-verify\loader'
& "$l\build\pe32_probe.exe" `
  'E:\Projects\amayui-re\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE' `
  'E:\Projects\amayui-re\corpus\assets\agerc\AGERC.DLL' `
  "$l\build\tdll.dll" > "$l\logs\pe32_probe.log" 2>&1

# 3：DllMain 线程通知五个场景
powershell -NoProfile -ExecutionPolicy Bypass -File "$l\run_thread_probes.ps1"
# 复跑 prethread 两次（logs/prethread_rerun{1,2}_*），并直接取得 exitalive 子进程退出码
& "$l\build\thread_probe.exe" exitalive "$l\build\tdll.dll"   # $LASTEXITCODE = 7
```

- 源文件：`src/pe32_probe.cpp`、`src/tdll.cpp`、`src/thread_probe.cpp`；构建脚本 `build.bat`；运行脚本 `run_thread_probes.ps1`；文件说明见 `README.md`。
- 主日志：`logs/pe32_probe.log`、`logs/basic_main.log`/`logs/basic_tdll.log`、`logs/prethread_*`、`logs/exitalive_*`、`logs/freelive_*`、`logs/freesuspended_*`、`logs/prethread_rerun*`、`logs/exitalive_rerun*`、`logs/env.log`、`logs/build.log`。
- 所有子进程都是本次自建探针；`exitalive` 场景由子进程自己 `ExitProcess(7)` 结束（exit code 实测 7）。未使用宽匹配 kill；运行前 `node tools/experience.mjs status` 为 INACTIVE。

## 2. 逐项结果

### 2.1 32 位 PE 不能被 64 位宿主 `LoadLibrary` 当模块装载

**实验**：对 AGE 与 AGERC（只读文件）在 64 位探针进程逐个调用，每次调用前 `SetLastError(0)`，记录返回句柄与 `GetLastError()`；对成功返回的句柄再测试 `GetModuleHandleA`/`GetProcAddress`/`GetModuleFileNameA`/`GetModuleInformation`/资源 API，并在测试结束后 `FreeLibrary`。另用 64 位 `tdll.dll` 作对照。

**实际读数（`logs/pe32_probe.log`，最终运行）**：

| 目标 | 调用 | 返回 | `GetLastError` | 说明 |
|---|---|---|---|---|
| AGE | `LoadLibraryA(path)` | `0` | `193` | ERROR_BAD_EXE_FORMAT |
| AGE | `LoadLibraryExA(path, NULL, 0)` | `0` | `193` | 普通 Ex 同样失败 |
| AGE | `LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)` | `0` | `193` | — |
| AGE | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_DATAFILE)` | `0x0000020F913D0001` | `0` | 成功；datafile 句柄 |
| AGE | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)` | `0x0000020F913D0001` | `0` | 成功 |
| AGE | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE)` | `0x000000000F5D0002` | `0` | 成功 |
| AGE | `LoadLibraryExA(path, NULL, AS_DATAFILE\|AS_IMAGE_RESOURCE)` | `0x000000000F5D0002` | `0` | 成功 |
| AGERC | `LoadLibraryA(path)` | `0` | `193` | 同上 |
| AGERC | `LoadLibraryExA(path, NULL, 0)` | `0` | `193` | 同上 |
| AGERC | `LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)` | `0` | `193` | 同上 |
| AGERC | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_DATAFILE)` | `0x0000020F91230001` | `0` | 成功 |
| AGERC | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE)` | `0x0000020F91230001` | `0` | 成功 |
| AGERC | `LoadLibraryExA(path, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE)` | `0x000000000F5D0002` | `0` | 成功 |
| AGERC | `LoadLibraryExA(path, NULL, AS_DATAFILE\|AS_IMAGE_RESOURCE)` | `0x000000000F5D0002` | `0` | 成功 |

（句柄值含 ASLR/运行期随机性；上述为最终一次运行的读数，形态 `…0001`/`…0002` 是 datafile/image-resource 句柄的低位标记，不是模块基址。）

**datafile 句柄上的后续调用**（AGE/AGERC 同样结果）：

- `GetModuleHandleA(fullpath)` / `GetModuleHandleA("AGERC.DLL")` → `NULL + 126`（ERROR_MOD_NOT_FOUND）；加载前/卸载后同样是 `NULL + 126`。
- `GetProcAddress(h, "_GetClassObject@4")`（AGE）/ `"_GetInstance@0"`（AGERC）→ `NULL + 126`；不存在的导出名 → `NULL + 126`（不是 127）。
- `GetModuleFileNameA(h, ...)` → `n=0 + 126`。
- `GetModuleInformation(GetCurrentProcess(), h, ...)` → `FALSE + 6`（ERROR_INVALID_HANDLE）。
- `FreeLibrary(h)` → `1`；所有路径都用 `FreeLibrary` 关闭，未泄漏句柄；每种变体卸载后再次 `GetModuleHandleA` 仍为 `NULL + 126`。
- 对照：同一进程里正常装载 64 位 `tdll.dll` 时，`GetModuleHandleA`、`GetProcAddress`、`GetModuleFileNameA`、`GetModuleInformation` 全部成功；把 64 位 `tdll.dll` 用 `AS_DATAFILE` 装载后，`GetProcAddress` 也变为 `NULL + 126`、`GetModuleInformation` 为 `FALSE + 6`、`EnumResourceTypesA` 为 `FALSE + 1812`（ERROR_RESOURCE_DATA_NOT_FOUND，该 DLL 本身无资源）。⇒ 失败是 **datafile 句柄不是模块句柄**，不是 32 位目标特有的偶然。

**判定**：**通过（与 01 §3.2/§6.4 的“win64 上 32 位 PE 不能当 64 位模块用”一致）**。`[已核·win64实测]`

**补充（对措辞的精确化）**：`LoadLibraryExA` 的 `AS_DATAFILE`/`AS_IMAGE_RESOURCE` **确实能**装载这两个 32 位 PE 并读取其 `.rsrc`（见 §2.2）；因此正确口径是“**不能作为 64 位模块装载/不是模块句柄**”，不是“宿主完全不能映射/读取 32 位 PE 的文件资源”。这不改变 01 的“不调用宿主 `LoadLibrary` 装载 guest 模块”的决策。

### 2.2 资源 / 版本：宿主 API 能读什么、不能读什么

#### 2.2.1 直接按文件路径读版本（`GetFileVersionInfo*`）

对 AGE 与 AGERC 调用 `GetFileVersionInfoSizeA`/`GetFileVersionInfoA`/`VerQueryValueA`（直接传 32 位 PE 的文件路径，不经任何模块装载）：

| 目标 | `GetFileVersionInfoSizeA` | 固定版本（`\` 的 `VS_FIXEDFILEINFO`） | Translation | `\StringFileInfo\041103a4\FileVersion` |
|---|---|---|---|---|
| AGE | `1540` | `fileVersion=4.60.2.0`, `productVersion=4.60.2.0` | `041103a4` | `"4.60B"` |
| AGERC | `1636` | `fileVersion=39.1.0.0`, `productVersion=39.1.0.0` | `041103a4` | `"39.1.0.0"` |

- AGE：`ProductVersion="4.60.2.0"`、`CompanyName="ARC Software Laboratory"`；`ProductName` 查询返回 `FALSE + 1813`（ERROR_RESOURCE_TYPE_NOT_FOUND）。AGERC：`ProductVersion="39.1.0.0"`、`ProductName="ARC Software Laboratory AGERC"`、`CompanyName="ARC Software Laboratory"`。
- 对照：`C:\Windows\System32\version.dll` 的同类调用成功（size 1932，固定版本 `6.2.26100.1150`/`10.0.26100.1150`），证明版本 API 在本探针进程可用；AGERC 的 `FileVersion` 首段为 `39`，与核实报告旧文档的 `39` 一致（这里读的是完整字符串 `39.1.0.0`）。
- `GetFileVersionInfoSizeA`/`GetFileVersionInfoA` 只接受**文件名（`LPCSTR`/`LPCWSTR`）**，没有 HMODULE 版本重载；`VerQueryValueA` 操作的是已经取得的版本块缓冲区。本探针只测了按路径读，**没有**“对 handle 调版本 API”这一路径（不存在该重载）。

`[已核·win64实测]`

#### 2.2.2 datafile 句柄上的资源 API

对成功返回的 `AS_DATAFILE`（以及 `AS_DATAFILE_EXCLUSIVE`、`AS_IMAGE_RESOURCE`）句柄调用 `EnumResourceTypesA` → `EnumResourceNamesA`，并对每个资源调用 `FindResourceA`/`SizeofResource`/`LoadResource`/`LockResource`；另外显式查询 `IDI_ICON1` 与 `RT_VERSION`：

| 目标（datafile 句柄） | 枚举到资源名数 | 主要资源类型 | `IDI_ICON1` | `FindResourceA(#1, RT_VERSION)` |
|---|---:|---|---|---|
| AGE | 22 | `#3`(RT_ICON) ×15、`#10`(RT_RCDATA) ×4、`#14`(RT_GROUP_ICON) ×1（名 `#138`）、`#16`(RT_VERSION) ×1、`#24`(RT_MANIFEST) ×1 | `FindResourceA("IDI_ICON1", RT_GROUP_ICON)` → `0 + 1814`（ERROR_RESOURCE_NAME_NOT_FOUND）；`LoadIconA(h,"IDI_ICON1")` → `0 + 1813` | 成功，size 768 |
| AGERC | 40 | `#1`(RT_CURSOR) ×2、`#3`(RT_ICON) ×15、`#4`(RT_MENU) ×2、`#5`(RT_DIALOG) ×17、`#12`(RT_GROUP_CURSOR) ×2、`#14`(RT_GROUP_ICON) ×1（名 `IDI_ICON1`）、`#16`(RT_VERSION) ×1、`#24`(RT_MANIFEST) ×2 | `FindResourceA("IDI_ICON1", RT_GROUP_ICON)` → 成功，size 216；`LoadResource`/`LockResource` 成功；`LoadIconA(h,"IDI_ICON1")` → 非 0（例如 `0x00000000274A0833`，已 `DestroyIcon`） | 成功，size 816 |

所有 `FindResourceA`/`LoadResource`/`LockResource` 在成功路径上 `GetLastError` 均为 0；`EnumResourceTypesA` 返回 TRUE。`AS_DATAFILE_EXCLUSIVE` 与 `AS_IMAGE_RESOURCE` 的资源枚举结果与 `AS_DATAFILE` 一致（地址因映射不同而异）。`FreeLibrary` 均成功。

`[已核·win64实测]`

#### 2.2.3 对 D2 边界的说明（不是 guest 语义）

- **宿主不能提供 guest 模块语义**：32 位 PE 无法被 64 位 loader 当模块装载（§2.1）；datafile 句柄不是 HMODULE，`GetProcAddress`/`GetModuleHandle`/`GetModuleInformation`/`GetModuleFileName` 都拒绝它。因此，AGERC 句柄（设计里 = guest base `0x10000000`）与 `_GetInstance@0`、`GetProcAddress("_GetClassObject@4")`、反向回调所需的“模块/导出查询”**不可能**直接由宿主 `LoadLibrary`/`GetProcAddress` 承担；01/10 的模块表 + PE 解析 + shim 是必需的。
- **宿主能读资源/版本，不等于 guest API 能透传**：本机 Windows 可以用 datafile 句柄读 32 位 `.rsrc`、用文件路径读版本，但这些是**宿主 Windows 设施**（`version.dll` 等），不是 guest 语义来源；D2 要求所有 guest 可见 Win32 由 shim 实现、不透传。`LoadIconA` 对 AGERC 的 datafile 句柄能返回 HICON 也只是宿主行为（且它需要的是 datafile 句柄而不是 guest 的 `0x10000000`），不能用来定义 guest 的 handle/资源语义。
- 版本数据在两端应来自**同一个被 pin 的文件/PE 解析**（与 01 §4.3 “loaded 镜像 = disk 文件”一致）；本机宿主 `GetFileVersionInfoA` 读盘确实能读到 AGE/AGERC 的版本，但它是 Windows-only 的读盘实现，不能作为跨端 shim 的语义真源。01 选择自建 PE/资源/版本解析，**未被本实验推翻**。

### 2.3 DllMain 线程通知（x64 helper DLL 实测）

**探针实现**：`src/tdll.cpp`（x64 DLL）。`DllMain` 在 `DLL_PROCESS_ATTACH` 时以 `GetModuleFileNameA` 取得自路径，打开同目录 `tdll.log`（`FILE_APPEND_DATA | FILE_FLAG_WRITE_THROUGH`），之后每个通知向它 `WriteFile` 一行固定长度（<400 B）的 ASCII：`qpc/seq/pid/tid/name/reason`；`PROCESS_ATTACH` 还记录 `hinst`。`DllMain` 内**不使用 CRT I/O / 堆分配 / 加载**，也没有调用 `DisableThreadLibraryCalls`。`PROCESS_DETACH` 时关闭句柄。主程序 `src/thread_probe.cpp` 以同样 QPC 记录 `LoadLibrary`/`CreateThread`/`_beginthreadex`/`ResumeThread`/`FreeLibrary`/`ExitProcess` 与线程入口/返回。QPC 频率 10 MHz（故 1,000 单位 ≈ 0.1 ms）；日志中的 `qpc` 为系统级计数器，可比较先后。

**场景与读数**（进程 pid、线程 tid 均来自各自日志）：

#### (a) `basic`：LoadLibrary 后三种线程正常退出（`logs/basic_main.log`、`logs/basic_tdll.log`）

`DllMain` 日志顺序：

```
PROCESS_ATTACH tid=<main>                 （LoadLibrary 返回前，在调用线程）
THREAD_ATTACH  tid=24436                  （raw CreateThread 新线程，入口之前）
THREAD_DETACH  tid=24436                  （该线程入口返回之后）
THREAD_ATTACH  tid=39392                  （_beginthreadex 新线程，入口之前）
THREAD_DETACH  tid=39392                  （入口返回之后）
THREAD_ATTACH  tid=6880                   （CREATE_SUSPENDED 线程，ResumeThread 之后）
THREAD_DETACH  tid=6880                   （入口返回之后）
PROCESS_DETACH tid=<main>                 （FreeLibrary 内，调用线程）
```

- `THREAD_ATTACH`/`THREAD_DETACH` 的 `GetCurrentThreadId()` 等于新线程 tid；`PROCESS_ATTACH`/`PROCESS_DETACH` 的 tid 等于主线程 tid。
- 顺序证据（QPC，单位 10 MHz）：raw 线程 `CreateThread` 返回到 `THREAD_ATTACH` 约 +1,367（≈0.14 ms），`THREAD_ATTACH` 比线程入口日志早约 43,724（≈4.37 ms）；入口返回后的 `THREAD_DETACH` 约 +5,463（≈0.55 ms）。`_beginthreadex` 与 suspended 线程的 attach/detach 同样分别位于入口前/返回后（suspended 的 attach 在 `ResumeThread` 之后约 +1,473 ≈0.15 ms）。
- 线程入口与返回由主程序在**新线程**记录；`DllMain` 记录在线程入口之前/返回之后，说明通知是在线程的 loader 启动/退出阶段完成的，不是由主线程在 `CreateThread`/`ResumeThread` 时同步调用。
- 主线程在 LoadLibrary 时**没有** `THREAD_ATTACH`（只收到 `PROCESS_ATTACH`）；CreateThread 本身也不在主线程上触发 `THREAD_ATTACH`。

#### (b) `prethread`：LoadLibrary 之前创建的线程（`logs/prethread_*` + `logs/prethread_rerun{1,2}_*`）

- 先 `CreateThread` 一个 raw 线程（tid 42228），确认它已进入入口并阻塞；再 `LoadLibrary`；再创建一个 post-load 线程（tid 17420）并释放 pre-load 线程。
- 读数：pre-load 线程**没有** `THREAD_ATTACH`（DLL 日志中该 tid 只出现 `THREAD_DETACH`）；post-load 线程有 `THREAD_ATTACH`+`THREAD_DETACH`。
- pre-load 线程在 DLL 装载期间退出时，**收到** `THREAD_DETACH`（tid 42228，在线程入口返回后约 +7,031 ≈0.70 ms）。
- 复跑两次结果相同：每次都是“pre-load 线程无 ATTACH、退出时收到 DETACH”，post-load 线程则正常成对。
- `[已核·win64实测]` 结论：**不追溯补发 ATTACH，但退出时会对“当前已装载的 DLL”发 DETACH**。这是本实验新观察到的非对称性（01 §3.3 只写了“LoadLibrary 时对已存在线程不补发 THREAD_ATTACH；之后新建线程才通知”）。

#### (c) `exitalive`：`ExitProcess` 时仍有存活线程（`logs/exitalive_*`；复跑 `logs/exitalive_rerun_*`）

- LoadLibrary 后创建存活线程 tid 27944（进入入口并阻塞）。主线程调用 `ExitProcess(7)`；DLL 日志出现：`PROCESS_ATTACH`（main）、`THREAD_ATTACH`（27944）、随后 `PROCESS_DETACH`（main，`reserved!=0`，因为 `lpvReserved != NULL`）；**没有** tid 27944 的 `THREAD_DETACH`。
- 子进程退出码实测为 **7**（`$LASTEXITCODE = 7`）；复跑进程 pid 4928 同样只有 `PROCESS_DETACH`（`reserved!=0`），无存活线程的 `THREAD_DETACH`。
- `[已核·win64实测]`：ExitProcess 会为已装载 DLL 调用 `PROCESS_DETACH` 且 `lpReserved != NULL`；不会为其它仍存活线程逐个发 `THREAD_DETACH`。

#### (d) `freelive`：`FreeLibrary` 时有存活/已退出线程（`logs/freelive_*`）

- 先创建 quick 线程正常退出：收到 `THREAD_ATTACH`/`THREAD_DETACH`。
- 再创建 live 线程（tid 24132）阻塞运行；主线程 `FreeLibrary`，DLL 立即收到 `PROCESS_DETACH`（main，`reserved == NULL`），`FreeLibrary` 返回 1；**没有** tid 24132 的 `THREAD_DETACH`。
- DLL 卸载后释放 live 线程，线程正常返回（入口/返回日志有），但 DLL 已不在进程内，日志中无任何后续通知；主程序正常返回 0。
- `[已核·win64实测]`：`FreeLibrary` 不会为存活线程补发 `THREAD_DETACH`，也不等线程结束；DLL 在 `FreeLibrary` 返回前已执行 `PROCESS_DETACH`（引用计数归零即卸载）。

#### (e) `freesuspended`：`CreateThread(..., CREATE_SUSPENDED)` 后先 `FreeLibrary` 再 `ResumeThread`（`logs/freesuspended_*`）

- DLL 加载后创建 suspended 线程 tid 2648；在未 `ResumeThread` 前没有任何 `THREAD_ATTACH`。
- `FreeLibrary` 收到 `PROCESS_DETACH`（main，`reserved == NULL`）；之后 `ResumeThread` 成功（prev=1），线程入口/返回执行，但没有 `THREAD_ATTACH`/`THREAD_DETACH`（DLL 已卸载）。
- 与 (a) 的 suspended 线程对照：如果 `ResumeThread` 发生在 DLL 装载期间，attach 在 resume 之后、入口之前发生。

#### 2.3 小结与边界

- **宿主语义**（`[已核·win64实测]`）：`DLL_THREAD_ATTACH`/`DLL_THREAD_DETACH` 由新线程自己在入口前/返回后收到，tid 为该线程；`PROCESS_ATTACH`/`DETACH` 由调用 LoadLibrary/FreeLibrary/ExitProcess 的线程收到；`ExitProcess` 的 `PROCESS_DETACH` 的 `lpReserved != NULL`，`FreeLibrary` 的为 NULL；**ATTACH 不追溯已有线程，但 DETACH 会发给所有当前已装载 DLL 的退出线程**；`ExitProcess`/`FreeLibrary` 不向仍存活线程发 `THREAD_DETACH`。
- **不是 guest 模块被 Windows 装载**：本实验装载的是我们自建的 64 位 `tdll.dll`，观察的是 Windows loader 对宿主 DLL 的 `DllMain` 语义。01 §3.5 L3 / §4.3 要求的是 **shim 对 guest DllMain 的调用**（AGERC entry、DirectSound 线程等）；如何把上述宿主时序映射到 guest DllMain 调用，是 shim 的内部实现决策，**不能由本实验证明**（`[待核]`）。DirectSound 线程是否真的需要/消费 `DLL_THREAD_ATTACH` 仍要新 lift 运行期验证（§3）。
- 本实验只测了“正常退出”的线程；未测线程被 `TerminateThread`、异常/栈溢出退出、DllMain 返回 FALSE 的 attach 失败回滚等情形（§4）。

### 2.4 可选：错误码 / 搜索路径 / 模块范围

- **`GetProcAddress`/`GetModuleHandle`**：对 32 位 datafile 句柄，已知导出名和不存在导出名都返回 `NULL + 126`（不是 127）；`GetModuleHandleA` 用全路径与 basename 都返回 `NULL + 126`。对正常装载的 64 位模块 `GetProcAddress` 返回非 0、`GetModuleHandleA` 命中（见 §2.1 对照）。`[已核·win64实测]`
- **`GetModuleInformation`/模块范围**：`psapi!GetModuleInformation(GetCurrentProcess(), datafile_handle, ...)` 返回 FALSE + 6；对正常 64 位模块（`tdll.dll`）返回成功并给出 base/size/entry；对 32 位 datafile 句柄没有可用的模块范围。`[已核·win64实测]` 宿主模块枚举/范围 API 无法把 32 位 PE 当模块查询。
- **`LoadLibraryEx` 搜索路径（只记录）**：cwd 为仓库根、exe 目录为 `loader\build` 时：
  - `LoadLibraryA("tdll.dll")` 成功（裸名在 exe 目录被找到）；
  - `LoadLibraryExA("tdll.dll", NULL, LOAD_LIBRARY_AS_DATAFILE)` 成功（返回 datafile 句柄）；
  - `LoadLibraryExA("tdll.dll", NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR)` 成功；
  - `LoadLibraryA("tdll-not-present-xyz.dll")` 失败 `NULL + 126`。
  
  这些只是本机宿主搜索行为记录，**不推断 guest `LoadLibrary` 语义**（D2 下 guest 名字解析只查 manifest/shim catalog，不调用宿主搜索路径）。
- **`GetFileVersionInfo` 读数**：见 §2.2.1（AGE `4.60B`/`4.60.2.0`；AGERC `39.1.0.0`/`39.1.0.0`）。
- 其他：`LoadLibraryEx` 的 `AS_DATAFILE`/`AS_DATAFILE_EXCLUSIVE`/`AS_IMAGE_RESOURCE` 均成功且都可用 `FreeLibrary` 卸载；未验证 `LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE|AS_IMAGE_RESOURCE` 的组合以及 `LOAD_LIBRARY_AS_IMAGE_RESOURCE` 下 32 位镜像的代码执行（后者本来就不应映射为可执行模块）。

## 3. 未验证 / 阻塞 / 需要别端或实现后验证

以下均为 **01 §6.4（及 §6.3 V6–V13）** 的项，**本轮未做、不得写成通过**；原因/前置列在后面。

| 01 §6.4 / 矩阵项 | 状态 | 原因 / 前置（需要什么才能测） |
|---|---|---|
| AGERC DllMain 反向回调：`GetModuleHandleA(NULL)` → `GetProcAddress("_GetClassObject@4")`，以及 `"AGE:reg"`/`"AGE:IAGEService"` 回调 | **未运行（blocked）** | 需要新 lift 先装载主模块/AGERC guest 镜像、建立模块表与主导出查询、执行 AGERC entry（`DllMain`）；宿主 `GetProcAddress` 对 32 位 datafile 句柄直接失败（§2.1/§2.4），不能替代。01 侧最小实验：V6。 |
| guest 资源/版本（`LoadIconA(AGERC handle,"IDI_ICON1")`、`GetFileVersionInfoA("AGERC.DLL")` 经 shim；D2 自建 PE/VFS 解析） | **未运行（blocked）** | 需要 shim 自己按 guest 模块记录/被 pin 的文件解析 `.rsrc`/版本资源并回答 guest API；本报告只测了**宿主** Windows 的资源/版本能力（§2.2），宿主能力不能作为 guest 结果，且宿主 datafile 句柄不是 guest 模块 handle。对应 V7。 |
| V6 AGERC `LoadLibrary`：装载前 `GetModuleHandle("AGERC.DLL")==0`、返回 `0x10000000`、21 导出按名/序号可查、3 个导出可调用 | **未运行（blocked）** | 需要新 lift 的 guest 模块装载/映射/导出表/DllMain 与 03/02 根；本机无 32 位运行/guest 执行环境，本轮也不实现 lift。 |
| V7 AGERC 资源/版本（同上） | **未运行（blocked）** | 同上。 |
| V8 AGERC `FreeLibrary`：Detached、`GetModuleHandle("AGERC.DLL")==0`、不重复 DETACH、再次 LoadLibrary 重新 attach | **未运行（blocked）** | 需要新 lift 模块表引用计数与 guest entry DETACH；宿主 `FreeLibrary` 对 datafile 句柄只是释放映射，不是 guest 模块生命周期。 |
| V9 动态名字/错误语义（未知 LoadLibrary 126、缺导出 127、已知系统模块按 catalog、未实现可选导出 0 等） | **未运行（blocked）** | 需要 10 的 shim catalog + 01 模块表；本轮只观察到宿主 API 在 datafile 句柄上的错误码（§2.4），不是 guest 的 LastError 语义。 |
| V10 启动表识别、V11 CPU 特征、V12 退出/退出码、V13 pin/缺失 | **未运行（blocked）** | V10 需新 lift 的 manifest/静态分析生成器；V11 需 09 `CpuFeature` + 10 shim 转发；V12 需新 lift 的 guest 正常/早退路径以及 07/06 的退出边界；V13 需新 lift 的 pin/文件缺失检查。宿主子进程 `ExitProcess(7)` 的 exit code 7 只是探针自身退出，不能当作 guest 退出码合同验证。 |
| DirectSound 线程 / guest AGERC 的 `DLL_THREAD_ATTACH` 语义（01 §4.3-8、§6.4） | **未运行（blocked）** | 需要 05 创建 guest 真线程 + 01 的 `notify_thread_attach/detach` 调用 guest DllMain；本报告只测到宿主 Windows 对 64 位 DLL 的线程通知时序（§2.3），不能证明 guest AGERC/DirectSound 线程会收到或消费该通知。 |
| loader limit 的 exit 2/4（启动/pin/配置失败 vs 宿主内部不变量） | **未运行（blocked）** | 需要新 lift 的 loader 失败路径实现与运行；本轮未实现、未运行产品。 |
| “验证宿主 Win32 能力没有被当作 guest 语义来源”（01 §6.4 的系统级性质） | **未验证（需要实现后审计/守卫）** | 本报告只说明宿主 Win32 能做什么/不能做什么（§2.1–§2.4）；产品代码是否把宿主 API 当 guest 语义来源，需在新 lift 实现上做符号/代码审查或守卫（01 §6.1-8）。 |

附加的未覆盖项（不在本任务的 1–5 中，但与本 slice 相关）：DllMain 返回 `FALSE` 导致 attach 失败/回滚时是否对依赖发 DETACH（01 §3.3/§5.2 标 `[待核]`）；DllMain 中 `LoadLibrary`/`GetProcAddress` 的重入、loader lock 递归、`DisableThreadLibraryCalls` 的效果；`TerminateThread`/异常退出线程的通知；跨 Windows 版本/架构（ARM64 等）的差异。以上均**未测**。

## 4. 边界与未做

- **只新增本报告文件**；一次性探针源码/构建物/日志全在 `.tmp/lift-win-verify/loader/`，**未改任何 tracked 代码、未改 `apps/**`、未改 `corpus/**`/`dist/**`/`links/**`/`saves/**`**。探针只读打开两个 32 位 PE（哈希见 §1.1，探针后一致）。
- **未运行游戏、未跑全量测试、未构建 `apps/emulator-lift`/`apps/age-engine` 产品、未 commit、未动 dev 工作树**。
- **句柄/进程清理**：所有正常场景都 `FreeLibrary` 了 `tdll.dll`；`exitalive` 的两个子进程由自己的 `ExitProcess(7)` 结束；检查时无本探针残留进程。没有使用 `pkill`/`taskkill /IM` 或按名称宽匹配杀进程；只操作自己启动的子进程。
- **参考文件**：`docs/05-redesign/2026-12-17-lift-module-design/01-loader-modules-startup.md`（§3.4/§3.5/§4.3/§5.7/§6.4）、`10-win32-shim.md`；`docs/05-redesign/2026-12-17-lift-verification/startup-loading.md`（§1.4/§1.5）、`summary.md`（§1/§4）、`decisions.md`；`AGENTS.md`（§5.1、§17）；探针源码见 `loader/src/`。未使用旧原型作为本轮证据。
- **本机限制**：单一 Windows 11 build（26300）、单一 x64 CPU；调用的是 user-mode Windows loader/version/psapi API；QPC 只用于判定同一场景内的先后，不构成实时性契约；DllMain 内的 `WriteFile` 日志可能影响时序（不影响事件顺序结论）。Windows 版本/架构差异未测，不把本机结果外推为所有 Windows/其它终端的保证。
- `git status --porcelain --untracked-files=all` 收口（2026-12-18 00:38 后）：本 slice 仅新增 `docs/05-redesign/2026-12-18-lift-win-verification/loader-win64.md`；`git diff --stat` 为空（无 tracked 修改）。检查时该报告目录还出现另一 slice 的 `memory-arena-win64.md`（非本 slice 产生，未改动）；仓库根另有未跟踪的 `vc140.pdb`（时间戳晚于本 slice 的构建/清理，非本 slice 产生，未改动）。本 slice 的探针产物全部在 `.tmp/lift-win-verify/loader/`。

## 5. 对设计的影响（不改正文）

1. **01 §3.2 的“win64 上 32 位 PE 本就不能当 64 位模块用”** `[已核·win64实测]`：成立。补充精确化——`LoadLibraryExA` 的 `AS_DATAFILE`/`AS_IMAGE_RESOURCE` 可把 32 位 PE 映射为只读数据/资源镜像并读 `.rsrc`，但其句柄不是 HMODULE，不能用于 `GetProcAddress`/`GetModuleHandle`/`GetModuleInformation`/`GetModuleFileName`。设计里“不调用宿主 `LoadLibrary`/`GetProcAddress`/`GetFileVersionInfo` 来装载/回答 guest”仍是正确的边界；不要把“不能当模块”误读成“不能读文件中的资源/版本”。
2. **01 §3.3 的线程通知**：设计写的“LoadLibrary 时对已存在线程不补发 `THREAD_ATTACH`；之后新建线程才通知” `[已核·win64实测]` 成立。但需要知晓本机实测的非对称性：**已存在线程若在 DLL 装载后退出，会收到该 DLL 的 `THREAD_DETACH`（尽管从未收到它的 `THREAD_ATTACH`）**。若新 shim 的 `notify_thread_detach` 对“所有当前已加载 guest DLL”调用（设计已按此描述），会自然复现这一宿主形态；若实现会记录“该线程是否曾 attach”再决定是否 detach，则会与宿主 Windows 不同。建议在实现/文档中显式化这一边界（本报告不改正文）。
3. **01 §3.3 / §5.7 的 ExitProcess 选择**：宿主 `ExitProcess` 会给已装载 DLL 发 `PROCESS_DETACH`（`lpReserved != NULL`）、但不给存活线程发 `THREAD_DETACH`；设计明确选择“`ExitProcess` 不再遍历执行 guest DllMain”，这**是有意的宿主行为偏差**（避免退出时再执行 guest 代码）。本报告只给出宿主对照读数，不推翻该设计选择；未来若要“与宿主进程 detach 行为对齐”，需要独立裁决/实验。
4. **01 §4.3 的资源/版本**：宿主路径无法提供 guest 模块句柄语义（§2.1/§2.4），而版本 API 又不接受句柄（只能读盘）。因此“guest 句柄 = base、资源从映射镜像、版本从被 pin 文件，且由 shim 自建 PE/资源/版本解析”的设计边界得到支持；宿主 `LoadIconA` 对 datafile 句柄成功只是宿主内部事实，不改变 D2。
5. **05/01 的 guest 线程通知映射**：本实验只给出宿主 `DllMain` 的 attach/detach 时序（新线程入口前/返回后、`GetCurrentThreadId` 为新线程、suspend 后 resume 才 attach）。把它映射到 guest DllMain（AGERC/DirectSound）仍 `[待核]`；需要新 lift + 05 的线程钩子运行期验证，不能由宿主 DLL 行为代替。
