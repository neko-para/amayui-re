# threads-tls-win64 — win x64 验证报告（2026-12-18）

> 工作树：`E:\Projects\amayui-re`（`main`，HEAD `770570bf2277b69db3367a1c0ce512805d06bc4e`；2026-12-18）。
> 本 slice：**`win-threads`** —— 在**本机 Windows 11 x64** 上对 **W13–W17** 与 FLS/TLS/TEB/`DLL_THREAD_*` 的
> **宿主 OS 语义**做一次性实验（不改产品实现、不改 `apps/**`）。
> 口径：所有 guest 行为在本机按设计**模拟**（x64 宿主线程 + 自建 4G arena 栈 + 0x214 字节模拟 PTD + 模拟
> `_freefls`）；测到的是「Windows 11 x64 宿主设施的可观测行为」，**不是** guest 语义来源——guest 可见 Win32
> 接口都由 shim 实现、不透传宿主系统（`context.md` 2026-12-17 口径）。
> 标签：`[已核·win64实测]` = 本次在本机读到/机械观测；`[已核·本机文档/代码]` = 只读了既有文档/代码；
> `[推断]` = 由已核事实推出但未直接观测；`[待核]` = 未核到/需运行期或另一端。
> 一次性源码/构建/日志全部在 `.tmp/lift-win-verify/threads/`（见 §1.2）。

---

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据/读数 |
|---|---|---|
| **W13** raw guest 线程懒分配 PTD + 正常退出 + FLS 回调 + 顺序 + arena | **通过** `[已核·win64实测]`。raw `CreateThread` 线程上懒分配 PTD、`FlsSetValue` 后正常退出：FLS 回调在**同一 worker 线程**上执行（TEB/TID 为该线程），`PTD` 被回调释放（freed=1）。**线程句柄 signaled 在回调结束之后**（回调 Sleep 300ms：cb_exit_q=5082717867948 < signaled q=5082718023321）。回调栈取决于线程从哪里退出：**正常返回并已切回 OS 栈 ⇒ 回调在 OS 栈**（W13b）；**从 arena 栈 `ExitThread` ⇒ OS 回调在 arena 栈**（W13c/c2）。按设计「05 自己在 arena 上跑 FLS 回调再切回」的模型实测可行（W13d，回调 in_arena=1、os_cb_count=0、guest_cb_q ≤ signaled q）。 | `logs/w13a.out`、`logs/w13b.out`、`logs/w13c.out`、`logs/w13c2.out`、`logs/w13d.out`；§2.1 |
| **W14** 两 guest 线程 TLS/FLS/PTD 隔离、新索引初值 0、translator | **通过** `[已核·win64实测]`。A/B 各自 arena 栈与不同 PTD（`A!=B`、`A!=main`）；两线程**初始** tls0/fls0 为 0/NULL；在两线程存活期间新 `TlsAlloc`/`FlsAlloc` 得到 tls1=3/fls1=7，主线程与 A/B **全部读到 0/NULL**；每线程自己的 tls/fls 值互不可见（各自 same_ptd=1），主线程 `ptd+0x80` 有 translator，两个 worker 的 `ptd+0x80` 为 NULL。**宿主 CRT 事实**：`_set_se_translator` 是每线程的；raw `CreateThread` 与 `_beginthreadex` 线程 `_set_se_translator(worker)` 返回旧值 **NULL**（不继承主线程），主线程安装的仍保留（`_set_se_translator(nullptr)` 返回 TransMain）。 | `logs/w14.out`；§2.2 |
| **W15** WinMM 服务线程 → guest 回调的栈切换 | **通过（真实 WinMM `timeSetEvent` 可用）** `[已核·win64实测]`。回调进入时在服务线程 **OS 栈**（`in_arena=0`）；切到 arena 后 guest 栈 `0x10110FFD8`（`in_arena=1`），TEB 三字段被设/恢复到 saved；**服务线程 OS 栈不被 guest 使用**；回调内懒分配 PTD 并在第二次回调复用（同一 PTD）；回调内重入 `timeSetEvent` 返回新 id（33）且能再触发（同一 OS 线程 tid=936）；回调内 `timeKillEvent(自己的 id, TIME_KILL_SYNCHRONOUS)` 返回 0、未挂死（W15c）。异常边界：在 arena 内 `catch` 后 `TerminateProcess(42)` ⇒ 进程退出码 42（W15b）；反证：异常**未捕获地跨手动切栈** ⇒ 进程以未处理 C++ 异常 `0xE06D7363` 终止（W15escape）。 | `logs/w15.out`、`logs/w15b.out`、`logs/w15c.out`、`logs/w15escape.out`；§2.3 |
| **W16** `CreateThread` 的 `CREATE_SUSPENDED`/Resume/等待/关机 | **通过** `[已核·win64实测]`。挂起期间 thread 未执行（guest_ran 0/0）；`ResumeThread` 返回旧挂起计数 **1**，立即再 `ResumeThread` 返回 **0**；退出码 1001/1002、等待被唤醒；立即 `CloseHandle` 后线程**继续运行**并完成（不终止线程）；`_beginthreadex(CREATE_SUSPENDED)` 同样（Resume 前 guest_ran=0、prev=1）。每线程有自己的 arena 栈与 TEB（各自 sb/sl/ds 在切换期被设置、切回后恢复）；4 个 arena 销毁后 `VirtualQuery` 均为 `MEM_FREE(0x10000)`；句柄计数 57→53（hc0 里含 4 个 event，随后关闭；线程句柄开/关净 0）。 | `logs/w16.out`；§2.4 |
| **W17** 主线程从 guest entry 切 arena + 模拟 `__mtinit` 的 Fls 路径 | **通过** `[已核·win64实测]`。主线程切到 arena 后 `GetModuleHandleW(KERNEL32.DLL)` 非 0；`GetProcAddress` 取到 `FlsAlloc/FlsGetValue/FlsSetValue/FlsFree` 四个非空，且与直接导入地址**逐位相同**；经函数指针分配/设值/取值与直接调用**结果一致**（含非法索引 9999 都返回 0 + err=0x57）；经 gp `FlsFree` 返回 1；直接 `FlsAlloc` 后用 gp `FlsFree` 成功；`EncodePointer/DecodePointer` 往返成功；退出后 TEB 三字段恢复（sb/sl/ds 均=1）。**正常返回主线程**（W17return）与**从 arena 调 `ExitProcess(7)`**（W17exit）都不挂死；宿主 OS 在**进程退出时对调用者线程（主线程）确实执行 FLS 回调**（W17return marker、W17exit marker 均记录 FLS_CALLBACK；W17exit 该回调在 arena 栈上 `0x10110FDB8`；worker 线程的 FLS 值未跑回调）。 | `logs/w17.out`、`logs/w17return.out/.marker.txt`、`logs/w17exit.out/.marker.txt`；§2.5 |
| 额外：FLS/TLS 完整行为 | `[已核·win64实测]` 见 §2.6。要点：新 FLS 值初值 NULL、新 TLS 值初值 0；`FlsGetValue`/`TlsGetValue` 成功后 last error 被清 0；非法索引 `ERROR_INVALID_PARAMETER(87)`；**`FlsFree` 会触发回调**（对调用者线程与其他线程的非 NULL 值，**在调用 `FlsFree` 的线程上同步执行**，返回前完成；与 05 §3.9.1 的「`FlsFree` 不自动跑回调」**相反**）；线程退出回调按**索引升序**（6→7→8 对应值 0x0A→0x0B→0x0C）；回调内 `FlsGetValue` 仍读到旧值、`FlsSetValue` 成功但**不会再次触发回调**、回调内 `FlsAlloc/FlsFree` 可用；索引耗尽：FLS 新增 4074 个后 `FLS_OUT_OF_INDEXES`（last error 0x8=ERROR_NOT_ENOUGH_MEMORY），TLS 新增 1085 个后 `TLS_OUT_OF_INDEXES`（0x8）；`TlsFree` 后再 `TlsAlloc` 复用同一索引且**所有现存线程该槽被清 0**（原先的 0xBBBB/0xAAAA 均读 0）。 | `logs/flstls.out`、`logs/clang_flstls.out`；§2.6 |
| 额外：TEB 栈字段 / `GetCurrentThreadStackLimits` / `SetThreadStackGuarantee` / 新线程默认值 | `[已核·win64实测]` 见 §2.7。主线程默认（本 run 具体地址见 §2.7）：`sb-sl=0x5000`、`sl-ds=0xFB000`、`sb-ds=0x100000`；**`GetCurrentThreadStackLimits` 返回的是 `[DeallocationStack(+0x1478), StackBase(+0x08)]`，不是 `[StackLimit, StackBase]`**（主线程 limits low=ds；probe13 只改 sb/sl 时 low 仍是 OS ds；probe17 只改 ds 时 low=改后的 ds、high=OS sb；在 arena 三字段一致时为 `[region_low, top]`）。`StackLimit` 是**已提交低界（随栈增长下移）**：新线程默认 `sl=top-0x3000`，`_beginthreadex` 默认线程为 `top-0x4000`。`SetThreadStackGuarantee` 取当前/设 64KiB 成功并返回旧值，**三个 TEB 字段均未变**。`W13/W16/W17` 中 arena 上设 TEB 后 `GetCurrentThreadStackLimits` 跟随 TEB 字段；host CRT 的 `printf` 在 arena 栈上若 TEB `StackBase/Limit` 仍指 OS 栈会抛 `STATUS_STACK_OVERFLOW(0xC00000FD)`（probe18），把 sb/sl 设成 arena 后正常。 | `logs/teb.out`、`logs/probe*.out`；§2.7 |
| 额外：`DLL_THREAD_ATTACH/DETACH`（x64 helper DLL） | `[已核·win64实测]` 见 §2.8。新线程（raw 与 `_beginthreadex`）在 FLS 回调**之前**收到 `DLL_THREAD_DETACH`？——**不是：实测顺序是 `DLL_THREAD_ATTACH` → FLS 回调 → `DLL_THREAD_DETACH`**（T1/T2 两条线程的 q 均如此）。**在 `LoadLibrary` 之前已存在、之后才退出的线程**：没有 `DLL_THREAD_ATTACH`，但**收到了 `DLL_THREAD_DETACH`**；**`FreeLibrary` 卸载后仍存活的线程**：有 ATTACH、无 THREAD_DETACH（卸载后不再通知）；**`ExitProcess`**：调用 `DLL_PROCESS_DETACH`，存活线程（T4）无 `DLL_THREAD_DETACH`。 | `logs/dllevents.*`、`logs/dllexit.*`；§2.8 |

**需要新 lift 才做的**：本轮没有因环境阻塞的必做项（W13–W17 的宿主侧实验全部跑完）；需要新 lift 集成才能验的项列在 §3。**对设计的影响**见 §2.9（含两处需要更正/裁决的既有设计表述）。

---

## 1. 环境与复现

### 1.1 环境（2026-12-18，本机）

- OS：Windows 11 家庭版 中文版，**NT 10.0.26300.0（build 26300）**，x64。
- CPU：AMD Ryzen 7 7735H with Radeon Graphics；**页大小 4096 B**（`[Environment]::SystemPageSize`）。
- 工具链：
  - **MSVC**：`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat`；
    `cl` **19.51.36256 for x64**（报告主数据用 MSVC 编译）。
  - **clang-cl**：`C:\Program Files\LLVM\bin\clang-cl.exe`，**22.1.2**（`x86_64-pc-windows-msvc`）；交叉核对见 §2.10。
  - `ml64.exe`（MASM，在 vcvars64 里）用于栈切换 stub；`winmm.lib` 链接真实 WinMM。
- 记录见 `.tmp/lift-win-verify/threads/logs/env.txt`（含 git HEAD、编译器版本、git status）。

### 1.2 源码 / 构建 / 运行命令 / 日志

**源码（全部在 `.tmp/lift-win-verify/threads/`）**

| 文件 | 作用 |
|---|---|
| `src/common.h` | 日志（QPC+tid，CRITICAL_SECTION）、TEB 读写（`NtCurrentTeb()`；`+0x08`/`+0x10`/`+0x1478`）、arena 栈（4 GiB 对齐预留：`0x100000000` 起、guard 64 KiB、usable 1 MiB 预提交）、`RunOnArena`、模拟 PTD（`HeapAlloc(0x214)`，`+0x80` translator） |
| `src/switch_stack.asm` | win64 手动栈切换 stub `run_on_stack(new_top, entry, arg, &old_rsp)`；保存/恢复 RBX/RSI；**`sub r10,32` 预留 shadow space**（见 §2.7 的坑）；MASM，无 unwind 信息（异常不得跨切换） |
| `src/main.cpp` | 所有 case：`flstls teb w13a w13b w13c w13c2 w13d w14 w15 w15b w15c w15escape w16 w17 w17return w17exit dllevents dllexit` |
| `src/fls_dll.cpp` | x64 helper DLL：`DllMain` 用预打开文件句柄（无 CRT）记录 PROCESS/THREAD attach/detach 的 QPC+tid；导出 `DllPing` |
| `src/stackprobe.cpp` | 最小切栈/TEB 隔离探针（mode 0–18），用于定位 TEB 字段与 host API 的关系 |
| `build.cmd` / `build_clang.cmd` | 构建脚本（MSVC / clang-cl） |
| `run.ps1` | 逐 case 独立子进程 + 12 s 超时（超时只杀自己启动的 pid），写 `logs/<case>.out/.err`、marker、DLL 事件 |

**构建/运行命令（实际执行）**

```powershell
cmd /c "E:\Projects\amayui-re\.tmp\lift-win-verify\threads\build.cmd"
#   ml64 /nologo /c src\switch_stack.asm ; move obj\switch_stack.obj
#   cl /nologo /std:c++17 /O2 /EHa /MD /D_WIN32_WINNT=0x0A00 /D_CRT_SECURE_NO_WARNINGS ^
#      /Fo:obj\main.obj /Fe:bin\winthreads.exe src\main.cpp obj\switch_stack.obj winmm.lib
#   cl /nologo /std:c++17 /O2 /MD /D_WIN32_WINNT=0x0A00 /D_CRT_SECURE_NO_WARNINGS ^
#      /LD /Fo:obj\fls_dll.obj /Fe:bin\fls_dll.dll src\fls_dll.cpp
pwsh -File "E:\Projects\amayui-re\.tmp\lift-win-verify\threads\run.ps1"
#   （先 build.cmd；然后 18 个 case 各起一个子进程；probe 0..18 也各起一个子进程）
cmd /c "E:\Projects\amayui-re\.tmp\lift-win-verify\threads\build_clang.cmd"   # clang-cl 交叉核对
```

**日志路径**（`.tmp/lift-win-verify/threads/logs/`）

- 主数据（MSVC）：`flstls.out`、`teb.out`、`w13a/w13b/w13c/w13c2/w13d.out`、`w14.out`、
  `w15.out`、`w15b.out`、`w15c.out`、`w15escape.out`、`w16.out`、`w17.out`、`w17return.out`、`w17exit.out`；
  `w17return.marker.txt`、`w17exit.marker.txt`；`dllevents.out`/`dllevents.dll_events.log`/`...log.fls`、
  `dllexit.out`/…；`probe0..18.out`；`env.txt`；`run_all.txt`（整轮控制台输出）。
- clang-cl 交叉核对：`clang_<case>.out`、`clang_flstls.out` 等。
- 每个日志行格式：`q=<QPC tick> tid=<线程 id> | <内容>`；`qpf=10000000`（1 tick = 100 ns）。
  QPC 为整机单调时钟，跨进程可比较；同一子进程内可见回调/等待的先后。**`tid` 是十进制**。

### 1.3 模拟口径与实现说明（重要）

- **arena 栈**：`0x100000000` 起 `MEM_RESERVE` 4 GiB（成功时 `fourG=1`；否则回退普通 `VirtualAlloc`）。栈区
  `region_low = base + 0x01000000`（guard 起点）= 设计里的 `StackRegion.base`；guard 64 KiB 保持 reserved/no-access；
  `usable_low = region_low + 0x10000`；`top = usable_low + 0x100000`（16 字节对齐）；`usable` 一次性 commit RW。
  设计里的 `DeallocationStack` 取 `region_low`、`TEB.StackBase=top`、`TEB.StackLimit=usable_low`（按 05 §3.3.3）。
- **TEB 访问**：`NT_TIB* t = NtCurrentTeb()`；`t->StackBase`（+0x08）、`t->StackLimit`（+0x10）；`DeallocationStack`
  用 `*(void**)((char*)t + 0x1478)`（未公开字段）。
- **线程**：全部用 raw `CreateThread`（W16/DLL 对照用 `_beginthreadex`）；每个 case 独立子进程；`SetErrorMode`
  抑制 WER 弹窗；`_set_abort_behavior(0, …)`。
- **PTD 模拟**：`HeapAlloc(0x214)` 零初始化，`+0x00` 写 tid，`+0x80`（translator）由模拟 `_set_se_translator`
  写/读；`_freefls` 模拟为回调里 `HeapFree`。**不是** guest x86-32 CRT 对象。`Fls*`/`Tls*`/`timeSetEvent`/`FlsFree`
  等是**真实宿主 Win32 API**。
- **栈切换 stub 的坑**：最初把 `RSP` 设成 `top` 后直接 `call entry`，结果 `QueryPerformanceCounter`/`printf` 读
  `[top+8]` 触发 AV（我们的 bug，不是 OS 事实）；原因是 win64 调用约定要求 callee 的 32 字节 shadow space 位于
  返回地址之上。修正为 `call` 前 `RSP = top - 32`（entry 处 `RSP = top - 40`，16 字节对齐）后正常；见 §2.7。
- 这个细节对 05 的 `HostStackSwitch` 实现有直接要求（见 §2.9）。

---

## 2. 逐项结果

### 2.1 W13 — raw guest 线程、懒分配 PTD、FLS 回调、句柄 signaled 顺序、arena 栈

实验 5 个变体（源码 `src/main.cpp` 的 `CaseW13A/B/C/D`；日志 `logs/w13*.out`）：

#### W13a（raw `CreateThread`，不切栈；OS 栈）

- 主线程 `FlsAlloc(W13Cb)` → 索引 **6**；raw 线程（tid=14612）初始 `FlsGetValue(6)=NULL`，懒分配模拟 PTD
  （`0x000001E7C258A3D0`）并 `FlsSetValue`；Sleep(20) 后正常返回。
- 回调 `W13Cb`：`ENTER value=…A3D0 tid=14612 stack=0x7705CFFD08 in_arena=0 enter_q=5082714745185`；
  Sleep(300ms)；`EXIT value=…A3D0 freed=1 exit_q=5082717867948`。
- 主线程轮询 `WaitForSingleObject(h,0)` 第一次 signaled：**q=5082718023321**。回调 enter/exit 都在 signaled 之前
  （exit→signaled 约 15.5 ms，属轮询粒度）；`same_tid=1`（回调 tid = worker tid）；`GetExitCodeThread=0`；`freed=1`。
- 判定：**通过** `[已核·win64实测]`。raw 线程的 FLS 回调在**本线程**上执行；**线程句柄 signaled 发生在 FLS 回调
  完成之后**（等待者看不到「尚未跑回调」的 signaled）；PTD 在回调中释放一次。

#### W13b（raw `CreateThread` + arena 切换，正常返回；回调栈在 OS 栈）

- worker：入口在 OS 栈（`saddr=0x2E7FDFF878`；TEB `sb=0x2E7FE00000 sl=0x2E7FDFD000 ds=0x2E7FD00000`）→
  `RunOnArena` 设置 TEB（`sb=0x101110000, sl=0x101010000, ds=0x101000000`）→ guest 栈 `0x10110FFD8 in_arena=1`；
  懒分配 PTD（`0x000001381281A520`）、`FlsSetValue`；返回；`RunOnArena` 恢复 TEB、切回 OS 栈（`in_arena=0`，
  TEB sb/sl/ds 回到系统值）。
- 线程 proc 返回后 OS 执行 FLS 回调：`W13 FLS-cb ENTER value=… tid=2456 stack=0x2E7FDFF6D8 in_arena=0`
  （FLS 回调在 **worker 的 OS 栈**），`EXIT freed=1 exit_q=5082718945168`；主线程 signaled q=5082719084190，
  `cb_exit<=signaled=yes`（同一 tid=2456）。
- 判定：**通过** `[已核·win64实测]`。**正常返回的 OS FLS 回调不在 arena 栈上**（它在线程返回后的 OS 栈上跑）。
  ⇒ 05 要求「回调在 arena 栈上执行」时**不能依赖 OS 的 FLS 回调机制**；必须像 W13d 那样由 05 的 FLS 服务在
  **切回 OS 栈之前、尚在 arena 栈上**显式调用 guest 回调（本实测证明该模型可行）。这一点与 05 §3.7.3/§3.9.1 的
  「FLS 回调在 arena 栈上」目标一致，但实现路径是 05 自己跑回调，不是宿主 OS。

#### W13c / W13c2（从 arena 栈 `ExitThread(77)`；回调在 arena 栈）

- 变体 c：三字段全设（`ds=region_low=0x101000000`）；变体 c2：只设 sb/sl、`ds` 保留 OS 值。
- 两者 guest 都在 arena（`0x10110FFA8 in_arena=1`）懒分配 PTD、`FlsSetValue`，然后从 arena 调 `ExitThread(77)`。
- OS 在两条线程上都执行了 FLS 回调：`W13 FLS-cb ENTER value=… tid=3032 stack=0x10110FE08 in_arena=1`；
  `main: thread exit_code=77; cb_count=1 cb_tid=3032 cb_stack=0x10110FE08 in_arena=1 freed=1`。
- 主线程 `WaitForSingleObject` 返回 **0（signaled）**，退出码 77；线程结束之后 `VirtualQuery(usable_low)` 仍是
  `state=0x1000(MEM_COMMIT) protect=0x4`，`region_low` 仍是 `state=0x2000(MEM_RESERVE)`（OS 没有把我们的
  arena 释放掉；这里 `region_low=base+0x01000000` 不是有效 `VirtualAlloc` 基址，即使 OS 尝试也不动预留）。
- 判定：**通过** `[已核·win64实测]`。若线程**直接从 arena 栈终止**，OS 的 FLS 回调就在 arena 栈上执行（且
  signaled 在回调之后）。这只说明 OS 行为；05 的设计是「先跑回调再切回 OS 栈再释放」，不要反过来依赖
  「从 arena 直接 ExitThread」；c2 还说明 `ds` 不一致时宿主仍能完成线程退出（**仅本 build 观察，不作保证**）。

#### W13d（设计式：05 自己在 arena 上跑 guest `_freefls`，再切回）

- 线程入口在 OS 栈 → `RunOnArena`（TEB 三字段）→ guest start 在 arena（`0x10110FFD8 in_arena=1`）懒分配 PTD 并
  `FlsSetValue`（OS `FlsAlloc` 注册的回调是 `W13DOSCb`，用于反证）；guest start 返回后**仍在 arena**：
  `W13D wrapper after start: still on arena=1`，wrapper 直接调用模拟 guest `_freefls`（`HeapFree` + 清 FLS 槽：
  `W13D wrapper: guest _freefls done (freed=1) q=5082721008953`，`in_arena=1`）。
- 之后切回 OS 栈、线程正常返回：OS 的 `W13DOSCb` **没有被调用**（`os_cb_count=0`）；主线程 signaled q=5082721068834；
  `ordering guest_cb<=signaled=yes`。
- 判定：**通过** `[已核·win64实测]`。05 的「回调在 arena 栈上、先于切回和句柄 signaled」的模型可以实现；清空
  槽位可阻止 OS 回调在退出时再跑一次（`os_cb_count=0`）。

### 2.2 W14 — 两个 guest 线程的 TLS/FLS/PTD 隔离；新索引初值；translator

日志 `logs/w14.out`（源码 `CaseW14`）。

- 两个 guest 线程（各 `CREATE_SUSPENDED` + Resume，随后切换 arena）：A 的 guest 栈 `0x10110FFD8`（arena A
  `0x1…`），B 的 `0x20110FFD8`（arena B `0x2…`）；两者 `in_arena=1`。
- 主线程 `tls0=2`、`fls0=6`（`FlsAlloc(W14FlsCb)`）。两 worker **初始** `tls0=0 / fls0=NULL`（err=0）。
- 各自懒分配 PTD 并写入自己的 `tls0`/`fls0`：main=`0x186EB37B9F0`、A=`0x186EB37CF80`、
  B=`0x186EB37CD60`（`A!=B=1, A!=main=1`）。
- 两线程存活期间主线程 `TlsAlloc()=3`、`FlsAlloc(nullptr)=7`（**新索引**）；主线程、A、B 三者读到的
  `tls1/fls1` 全部为 `0/NULL`（err=0）。⇒ **新索引对所有现存线程初值 0/NULL** `[已核·win64实测]`。
- 读回自己的 tls0/fls0 均等于本线程 PTD（`same_ptd=1`）；`ptd+0x80`：main=`0x7FF62A175C40`（TransMain），
  A/B 都是 **NULL**。隔离成立。
- 退出时 FLS 回调在两个 worker 线程上各释放自己的 PTD（`W14 FLS-cb #1 value=A tid=workerA`
  `#2 value=B tid=workerB`）；主线程自己的值保留（`after threads, main tls0=fls0=main ptd`）。
- **宿主 CRT `_set_se_translator`（注意：这是 host CRT 事实，不是 guest 语义）**：
  - 主线程 `_set_se_translator(TransMain)` 返回旧值 **0**；
  - raw `CreateThread` 线程 `_set_se_translator(TransWorker)` 返回旧值 **0**（不继承）；随后恢复返回
    `0x7FF62A175C40`（即它自己刚装的 TransWorker）——日志 `restore returned old=…`；
  - `_beginthreadex` 线程 `_set_se_translator(TransWorker)` 返回旧值 **0**（不继承）；
  - 主线程末尾 `_set_se_translator(nullptr)` 返回 `0x7FF62A175C40`（`same_as_TransMain=1`）。
  ⇒ `[已核·win64实测，宿主 CRT]`：`_set_se_translator` per-thread，且 raw 与 `_beginthreadex` 新线程都**不继承**
  主线程的 translator；与目标 guest CRT（PTD+0x80 不复制）的静态结论方向一致，但这里只作为 host CRT 事实记录。

- 备注（W14 进程退出时）：日志末尾还有 `W14 FLS-cb #3 value=main ptd tid=main`——那是进程正常退出时宿主对
  **主线程**执行的 FLS 回调（见 W17return/W17exit），不是 worker 的隔离失败。

### 2.3 W15 — WinMM 服务线程 → guest 回调（真实 `timeSetEvent`）

日志 `logs/w15.out`（`CaseW15`）；本机 `timeSetEvent` **可用**（不是 blocked）。

- 主线程 tid=37776；`timeSetEvent(100, 10, W15Cb, ctx, TIME_ONESHOT)` → id=**16**，err=0。
- 回调进入（服务线程）：`tid=936 main_tid=37776 stack=0x766A7FF7C8 in_arena=0`；TEB
  `sb=0x766A800000 sl=0x766A7FD000 ds=0x766A700000`（服务线程自己的 OS 栈；tid ≠ 主线程）。
- 切到 arena：guest `stack=0x10110FFD8 in_arena=1`；TEB `sb=0x101110000 sl=0x101010000 ds=0x101000000`
  （`[region_low, top]` limits）；**懒分配 PTD=0x24B4765DD40（fire #1）**；在 guest（arena）内重入
  `timeSetEvent(80,10,W15Cb,…)` → 新 id=**33**。
- 回调返回后：`stack_after_restore=0x766A7FF7C8`，TEB `sb`/`sl` 恢复到 saved（日志 `teb.sb=…(saved=…)` 均相等）。
- 第二次回调（id=33）：同一 OS 线程 tid=936；进入时仍在服务线程 OS 栈（`in_arena=0`）；guest 切 arena 后
  **复用同一 PTD**（`W15 guest: reuse PTD=0x24B4765DD40 (fire #2)`）；再次恢复。
- 主线程 `wait=0`、`fires=2 guest_fires=2`；`distinct OS tid count=1: os-tid[0]=936 (same_as_main=0)`。
- 判定：**通过** `[已核·win64实测]`。真实 WinMM 定时服务线程（此机稳定为同一 OS 线程）上的回调可被切到 arena；
  服务线程 OS 栈只用于回调入口（`in_arena=0`），guest 代码不在其上；TEB 三字段设置/恢复正确；本 ctx 的 PTD
  在回调内懒分配并跨回调复用；回调内重入 `timeSetEvent` 可用。

#### W15b — 回调异常边界（Stage 0 terminate）

- 在 arena 内 `try { W15BGuest(); } catch (const std::exception&) { Log(...); TerminateProcess(GetCurrentProcess(), 42); }`；
  guest 在 arena（`stack=0x10110FF48 in_arena=1`）`throw std::runtime_error`。
- 实际：`W15B boundary caught in arena: stack=0x10110FFD8 in_arena=1 msg=simulated guest exception`；进程退出码
  **42**；主线程没有返回（`WaitForSingleObject(ev, 4000)` 处进程已结束）。
- 判定：**通过** `[已核·win64实测]`（边界在 arena 内捕获，终止由我们模拟；未接 06/07 的 terminate 实现）。
- 反证 **W15escape**：同样的 throw，但**不**在 arena 内 catch，异常未捕获地跨手动切栈 ⇒ 进程以 **0xE06D7363**
  （未处理 C++ 异常）终止（PowerShell 看到 exit=-529697949）；没有回到回调/主线程。⇒ `[已核·win64实测]` 异常
  不能跨手动切栈；边界必须在 arena 内。

#### W15c — 回调内 `timeKillEvent(own id, TIME_KILL_SYNCHRONOUS)`

- 回调（id=16）中在 arena 内调 `timeKillEvent(16)`；日志：`W15C guest: timeKillEvent(own id)=0 (returned) err=0`；
  随后回调正常 `EXIT`；主线程 `wait=0 hit=1`（**没有挂死**）。
- 判定：**通过** `[已核·win64实测，本 build]`：回调内 kill 自己的、带 `TIME_KILL_SYNCHRONOUS` 的 one-shot
  timer 返回 `MMSYSERR_NOERROR` 且不阻塞（旧 AOT 的「服务线程自己调 kill 时不等待自己」的处理在本机宿主上
  没有触发死锁）。只测了 one-shot；周期/其他线程 kill 未做（§3）。

### 2.4 W16 — `CREATE_SUSPENDED` / `ResumeThread` / 句柄等待 / 关闭 / 清理

日志 `logs/w16.out`（`CaseW16`）。

- 两个 `CreateThread(…, CREATE_SUSPENDED)`（h1/h2，tid **3016/35692**）：150 ms 后 `guest_ran=0/0`（未执行）。
- `ResumeThread(h1) prev=1`；**立刻再 `ResumeThread(h1) prev=0**；`ResumeThread(h2) prev=1`。
- 两个线程在各自 arena（`0x10110FFD8` / `0x20110FFD8`，`in_arena=1`）执行；TEB 三字段设置正确，切回后恢复
  （日志 `TEB[W16 thread after restore]` sb/sl/ds=系统值）；退出码 `1001/1002`；`WaitForSingleObject` 返回，
  `done` events 均为 signaled（poll 0）；两个线程互相独立。
- **关闭句柄**：第三个非挂起线程 `h3`，创建后立刻 `CloseHandle(h3)=1`；50 ms 后 `guest_ran=1`（线程仍活着），
  等待 `done` 事件返回 0（线程完成了）。⇒ 关闭线程句柄**不终止**线程；线程句柄等待在句柄有效时可用
  `[已核·win64实测]`。
- **`_beginthreadex`**：`CREATE_SUSPENDED` 创建 h4；Resume 前 `guest_ran=0`；`ResumeThread` prev=**1**；完成后
  `guest_ran=1`；同样在 arena 执行（`0x40110FFD8 in_arena=1`）。
- **清理**：4 个 arena 的 `destroy()` 后 `VirtualQuery(saved usable_low)` 全部 `MEM_FREE(0x10000)`；进程句柄计数
  从 57 到 53（Δ=-4；hc0 时已计入 4 个 event，随后关闭；4 个线程句柄 + 1 个 `_beginthreadex` 句柄均关闭）。
  每个线程的 TEB 在切回后与 saved 一致（日志 sb/sl/ds 相等）。⇒ 本 wrapper 层面没有遗漏的栈/TEB/句柄。
- 判定：**通过** `[已核·win64实测]`。

### 2.5 W17 — 主线程切 arena + 模拟 `__mtinit` 的 `Fls*` GetProcAddress 路径

日志 `logs/w17.out`（`CaseW17`）、`logs/w17return.*`、`logs/w17exit.*`。

- 主线程：OS 栈 TEB `sb=0x34D5370000 sl=0x34D536B000 ds=0x34D5270000` → 切到 arena（`base=0x100000000`，
  `region_low=0x101000000, usable_low=0x101010000, top=0x101110000`），guest 栈 `0x10110FFD8 in_arena=1`；
  退出后 TEB 三字段恢复（`sb=1 sl=1 ds=1`）。
- 在 arena 中模拟 `__mtinit`：
  - `GetModuleHandleW(L"KERNEL32.DLL")=0x7FF84EDE0000`（非 0）；
  - `GetProcAddress`：`FlsAlloc=0x7FF84EE1FA50`、`FlsGetValue=0x7FF84EDF2A00`、`FlsSetValue=0x7FF84EE17CF0`、
    `FlsFree=0x7FF84EE223A0`；与直接导入地址（`&FlsAlloc` 等）**完全相等**（`gp==direct: alloc=1 get=1 set=1 free=1`）；
  - 经 gp：`FlsAlloc(W17Cb)=6`、`FlsSetValue(6,ptd)=1`；`gp FlsGetValue=ptd`，`direct FlsGetValue=ptd`，
    `equal=1`；直接 `FlsSetValue` 后 gp 读也一致；非法索引 `9999`：gp/direct 均 `NULL + err=0x57`（equal=1）；
  - gp `FlsFree(6)=1`；释放后 gp `FlsGetValue` 返回 `NULL + err=0`（与直接调用一致）；
  - 直接 `FlsAlloc(nullptr)=6` 后用 gp `FlsFree(6)=1` 成功；
  - `EncodePointer/DecodePointer` 往返 `roundtrip=1`（`__mtinit` 类似做法）。
- **W17return**：主线程在 arena 里 `FlsAlloc(W17Cb)`、设值（值保留），切回 OS 栈并 `return 0`。进程退出时
  **主线程的 FLS 回调被执行**（marker：`ev=FLS_CALLBACK tid=33472 q=5082735837714 value=… stack=0x65370F808`），
  此时栈已恢复为 OS 栈。
- **W17exit**：主线程在 arena 里再设自己的 FLS 值，然后**从 arena 调 `ExitProcess(7)`**；同时有一个 worker
  （tid=36248）已设自己的 FLS 值并在 Sleep。实际：进程退出码 **7**，不挂死；marker 只有一条
  `ev=FLS_CALLBACK tid=41612 q=... value=... stack=0x10110FDB8`（主线程，**arena 栈**），worker 的 FLS 值
  **没有**回调。
- 判定：**通过** `[已核·win64实测]`。宿主 `GetProcAddress(kernel32)` 取到的 4 个 Fls* 与直接调用行为一致（含
  错误码）；主线程从 arena 调 `ExitProcess` 不挂死；**进程退出时宿主对调用者线程执行 FLS 回调**（见 §2.9 对
  05「进程退出不跑」的影响）。

### 2.6 额外 OS 语义 — FLS / TLS（`flstls`，`logs/flstls.out`；clang 对照 `logs/clang_flstls.out`）

`[已核·win64实测]`，MSVC 14.51 构建、Windows 11 build 26300。以下为本轮实际读数（`q` 省略）：

**FLS**

| 观察 | 读数 |
|---|---|
| 索引/初值 | 进程启动后首个空闲 FLS 索引为 **6**（0..5 已被 CRT/进程占用）；`FlsGetValue(6)=NULL`；先 `SetLastError(0x1111)`，调用成功后的 last error 为 **0**（成功会清 last error）；`FlsSetValue(6,0x1234)=1` 后 last error 仍为 0x1111（成功不改） |
| 非法索引 | `FlsGetValue(9999)`/`FlsSetValue(9999,…)`/`FlsFree(9999)` 均失败，last error = **0x57 ERROR_INVALID_PARAMETER**；`FLS_OUT_OF_INDEXES` 同样 0x57 |
| `FlsFree` 触发回调 | **会触发**。主线程 `FlsSetValue(0x2222)`，worker `FlsSetValue(0x3333)`，主线程 `FlsFree(6)=1` 时：`detail-cb call#1 value=0x2222 tid=main stack=main stack`，`call#2 value=0x3333 tid=main`——**两个线程的值都在调用 `FlsFree` 的主线程上同步执行（返回前完成）**；`callback count right after=2`、`last_tid=main`；之后 worker 读到 `FlsGetValue(6)=0 err=0`（值被清）；worker 退出时不再有回调（count 仍 2） |
| `FlsFree` 后读 | `FlsGetValue(6)` = NULL、err=0（非 0x57） |
| 线程退出回调顺序 | 三个索引 6/7/8（值 0x0A/0x0B/0x0C）→ 回调顺序 **0x0A、0x0B、0x0C**（索引**升序**）；回调 tid=worker |
| 回调与 signaled | 回调 Sleep(300ms)：`cb_exit=5082712382877`，首次 signaled 在其后（`ordering cb_enter_before_signaled=yes cb_exit_before_signaled=yes`） |
| 回调内 | `FlsGetValue(当前 idx)` 仍返回**旧值 0x5555**（回调前槽未清）；`FlsSetValue(…,0x5678)=1`，回调计数仍为 **1**（不会再次调用）；`FlsAlloc(nullptr)` 在回调内成功返回 7，`FlsFree(7)=1` 成功 |
| 回调内 last error | 回调内成功调用不把 last error 改成 0（继承进入时 0x1234） |
| 耗尽 | 依次 `FlsAlloc` 直到失败：**新增 4074 个**后 `FlsOutOfIndexes`，`GetLastError=0x8 ERROR_NOT_ENOUGH_MEMORY`；已分配的 6 个在进程启动时已被占用（clang 构建首个空闲为 5，新增 4075 个，合计仍 4080） |

**TLS**

| 观察 | 读数 |
|---|---|
| 索引/初值 | 进程启动后首个空闲 TLS 索引 **2**（0/1 被 CRT 占用）；`TlsGetValue(2)=0`，成功清 last error（set 0x1111 → 读后 0） |
| 非法索引 | `TlsGetValue/TlsSetValue/TlsFree(9999)` 失败，last error = **0x57** |
| `TlsFree`/复用 | `TlsFree(2)=1`（成功不改 last error=0x1234）；`TlsGetValue(freed 2)=0 err=0`；再 `TlsAlloc()=2`（**同一索引**）；`TlsSetValue` 成功 |
| 新索引是否清所有线程 | 主线程（原值 0xAAAA）与 worker（原值 0xBBBB）在 `TlsFree`+`TlsAlloc` 后都读到 **0**；之后主线程 `TlsSetValue(t2,0xCCCC)`，worker 退出后主线程读回 0xCCCC（线程私有） |
| 耗尽 | 依次 `TlsAlloc` 直到失败：**新增 1085 个**后 `TlsOutOfIndexes`，`GetLastError=0x8`（TLS 上限大于 64；本 build 实际可分配 1085 个新索引） |
| 线程退出 | TLS 没有线程退出回调（本 slice 未观察到）；`TlsFree` 不调用任何回调（TLS 无回调接口） |

> 这些是宿主 OS 观察，**guest 可见的 FLS/TLS 语义仍由 shim 定义**；尤其 `FlsFree` 是否触发回调、触发在哪个线程、
> 以及进程退出时是否对主线程回调，都需要 shim 明确实现并与上述宿主行为对照（§2.9）。

### 2.7 额外 OS 语义 — TEB 栈字段 / `GetCurrentThreadStackLimits` / `SetThreadStackGuarantee` / 新线程默认值

日志 `logs/teb.out` 与 `logs/probe*.out`。`[已核·win64实测]`。

**主线程默认（`TEB[main-default]`）**

- `StackBase(+0x08)=0xC604B60000`，`StackLimit(+0x10)=0xC604B5B000`，`DeallocationStack(+0x1478)=0xC604A60000`；
  `sb-sl=0x5000`、`sl-ds=0xFB000`、`sb-ds=0x100000`（1 MiB，PE 默认栈预留）。
- `GetCurrentThreadStackLimits` 返回 **`[0xC604A60000, 0xC604B60000] = [ds, sb]`**（不是 `[sl, sb]`）。
- `VirtualQuery`：`sb-16` 页 = `MEM_COMMIT, PAGE_READWRITE(0x4)`；`sl-8` 页 = `MEM_COMMIT, protect 0x104`
  （**PAGE_GUARD|PAGE_READWRITE**）；`ds` 起 = `MEM_RESERVE size 0xF8000, protect 0`。⇒ `StackLimit` 紧贴
  guard 页之上；guard 页在 `StackLimit-0x1000`。
- `SetThreadStackGuarantee`：`in=0` → ok=1、out=0；`in=0x10000` → ok=1、out(prev)=0；再取 → out=**0x10000**；
  **这三次调用前后 `StackBase/StackLimit/DeallocationStack` 三个字段都没有变化**（日志逐行相同）。⇒ 该 API 的
  保证值不体现在这三个字段上（本 build 观察；不推断 guard 增长/溢出细节）。在 arena 的 SetThreadStackGuarantee
  也取到 `prev=0x10000`（进程内保证状态延续）。

**新线程默认值（本 run）**

| 创建方式 | `StackBase` | `StackLimit` | `DeallocationStack` | `sb-ds` |
|---|---|---|---|---:|
| `CreateThread(0, 0)`（默认） | `0xC605200000` | `0xC6051FD000` | `0xC605100000` | 1 MiB |
| `CreateThread(0, 2 MiB)`（DwStackSize=2M） | `0xC605300000` | `0xC605100000` | `0xC605100000` | 2 MiB（此时 sl=ds；2 MiB 区整段 committed） |
| `CreateThread(0, 2 MiB, STACK_SIZE_PARAM_IS_A_RESERVATION)` | `0xC605300000` | `0xC6052FD000` | `0xC605100000` | 2 MiB 预留、顶部 0x3000 已提交 |
| `_beginthreadex(0, 0)` | `0xC605200000` | `0xC6051FC000` | `0xC605100000` | 1 MiB |

- `StackLimit` 是**动态**的低界：默认新线程为 `top-0x3000`，`_beginthreadex` 默认线程为 `top-0x4000`（多用了
  一页）——不是固定等于 `ds`。因此**不能**把 `StackLimit` 当成分配区低界，也不能把 `GetCurrentThreadStackLimits`
  的 low 等价为 `StackLimit`。

**`GetCurrentThreadStackLimits` 与 TEB 的关系（决定性的隔离实验，probe 7/13/17）**

- `probe7`（sb/sl/ds 全部设成 arena：`sb=0x101110000 sl=0x101010000 ds=0x101000000`）：API 返回
  `lo=0x101000000 hi=0x101110000` = `[ds, sb]`。arena guest 内也读到同一对值。
- `probe13`（只设 **sb/sl=arena**，`ds` 保留 OS 值）：API 返回 `lo=<OS ds> hi=0x101110000`。⇒ low 取 **ds**，不是 sl。
- `probe17`（只设 **ds=arena region_low**，sb/sl 保留 OS 值）：API 返回 `lo=0x101000000 hi=<OS sb>`。⇒ high 取 **sb**。
- 结论：`GetCurrentThreadStackLimits` 在该 build 上**读取 host TEB 的 `DeallocationStack`（low）与 `StackBase`（high）**，
  不读取 `StackLimit`；因此当 05 把 TEB 的 ds=region_low、sb=top 设成 arena 后，host API 会返回 `[region_low, top]`
  （arena 内已实测）。**它不会返回 OS 栈边界**——这与 `stack-arena.md` §1.2.6 的 W12 推断（“host API 仍返回系统
  栈边界”）不同；也应与 05 §3.3.4 的「guest API 由 shim 返回 `usable_low`/`top`」区分开：**host TEB 的 ds 是 guard
  起点，而 guest `StackDesc.usable_low` 是 guard 之上**，shim 自己必须返回 `usable_low/top`（D2），不能透传 host API。

**host CRT 在 arena 栈上对 TEB 边界的依赖（probe 12/13/14/15/16/17/18）**

- `probe18`：**不改 TEB**（sb/sl/ds 仍指 OS 栈），在 arena 栈上调用 `printf` → 进程因 **`0xC00000FD`
  STATUS_STACK_OVERFLOW** 崩溃（VEH：`code=0xc00000fd addr=0x7ff84e0ad3d7`；exit=-1073741571）；`QPC`/`GetCurrentThreadId`/
  `EnterCriticalSection`/8 KiB 局部变量则正常。
- `probe14`（只改 ds=arena，sb/sl=OS）+ `printf`：同样 0xC00000FD；`probe15`（只改 ds + QPC）、`probe16`
  （只改 ds + noop）、`probe17`（只改 ds + 调 `GetCurrentThreadStackLimits` 并存值，不 printf）均正常。
- `probe7/13`（sb/sl 设为 arena，ds 全设或保留）+ `printf`：正常；`probe2/3/5/6/8/9`（三字段一致 + Log/QPC/
  printf/大帧/临界区）均正常。
- ⇒ **host CRT 的栈探测路径要求 TEB `StackBase/StackLimit` 包含当前 RSP**（至少 `printf` 依赖）；05 的
  `HostStackSwitch` 在进入 guest/回调前设好 sb/sl（以及 ds）是必要的（与 §2.1/§2.3 的日志一致），只设 ds 不够。

**实现坑（stub 的 shadow space）**

- 最初 `run_on_stack` 在 `RSP=top` 后直接 `call entry`：在 arena 栈上调用 `QueryPerformanceCounter` 触发 AV，
  VEH 显示访问 `[top+8]`（`info1=0x101110008`）；改成在 `call` 前 `RSP=top-32` 后全部正常（entry 处
  `RSP=top-40`，→ shadow space `[top-32, top)` 有效）。⇒ win64 的 `HostStackSwitch::enter`
  必须在切换前预留 **32 字节 shadow space**，并在 `call` 前保持 16 字节对齐（05 §3.3.2 的「sub rsp,32 shadow
  space」在 stub 中的具体位置要按此实现）。

### 2.8 额外 OS 语义 — `DLL_THREAD_ATTACH/DETACH`（x64 helper DLL）

日志：`logs/dllevents.dll_events.log`、`logs/dllevents.dll_events.log.fls`、`logs/dllexit.*`；DLL 源码
`src/fls_dll.cpp`。`DllMain` 只用预打开句柄的 `CreateFileA/WriteFile` + `GetCurrentThreadId/QueryPerformanceCounter`
（无 CRT、无 malloc），主程序用 `FLS_DLL_LOG` 环境变量告诉 DLL 写哪个日志。`[已核·win64实测]`。

**dllevents**（主线程 tid=35504；DLL 加载前已有 T0 tid=33704 阻塞等待）：

| 事件 | 事件日志（DLL 文件） | 主程序 stdout / FLS 回调文件 |
|---|---|---|
| T0（**LoadLibrary 之前**创建）退出 | `DLL_THREAD_DETACH tid=33704 q=5082740102391` —— **没有** `DLL_THREAD_ATTACH`，但**有 DETACH** | main `T0 (created before LoadLibrary) exited` |
| T1 raw（加载后创建） | `ATTACH tid=11160 q=5082740108158` … `DETACH tid=11160 q=5082740118177` | FLS 回调 `tid=11160 q=5082740114440 value=0xAAAA` → **在 DETACH 之前** |
| T2 `_beginthreadex`（加载后） | `ATTACH tid=18060 q=5082740120624` … `DETACH tid=18060 q=5082740137278` | FLS 回调 `tid=18060 q=5082740135811 value=0xBBBB` → **在 DETACH 之前** |
| T3（加载后创建、跨 `FreeLibrary` 存活） | `ATTACH tid=29620 q=5082740139473`；随后 `PROCESS_DETACH tid=35504 q=5082741231423`；**无 T3 的 `DLL_THREAD_DETACH`** | main `FreeLibrary=1`；T3 之后退出，不再通知 |

**dllexit**（主线程 tid=12136；`ExitProcess(0)` 时不 `FreeLibrary`，T4 tid=33072 仍存活）：

- `PROCESS_ATTACH` → T1/T2 的 ATTACH/FLS 回调/DETACH（顺序同上）→ T4 `ATTACH tid=33072` → `ExitProcess(0)`
  触发 **`DLL_PROCESS_DETACH tid=12136`**；**没有 T4 的 `DLL_THREAD_DETACH`**；T1/T2 的 FLS 回调在各自 DETACH
  之前（q：T1 回调 5082742793269 < DETACH 5082742797576；T2 回调 5082742821884 < DETACH 5082742824350）。
- 判定：**通过** `[已核·win64实测，宿主 OS + helper DLL]`。
  - 线程退出的通知顺序：**`DLL_THREAD_ATTACH` → FLS 回调 → `DLL_THREAD_DETACH`**（与 05 顶部 `[待确认] #1` 引用的
    「Vista+ FLS 回调先于 DllMain thread detach」一致）。
  - `LoadLibrary` 不会补发已存在线程的 `THREAD_ATTACH`，但该线程退出时**会**收到 `THREAD_DETACH`（Win11 26300
    实测；对 01 的 guest 模块 loader 的 `notify_thread_detach` 契约有意义）。
  - `FreeLibrary` 后卸载的 DLL 不再收到 thread detach；`ExitProcess` 只发 `DLL_PROCESS_DETACH`，存活线程不发
    thread detach。

### 2.9 对设计的影响（不改正文；仅记录实测与偏差）

1. **`GetCurrentThreadStackLimits` 的 host 语义（05 §3.3.4 / `stack-arena.md` W12）**：本机实测该 API 返回
   `[DeallocationStack, StackBase]`（TEB +0x1478/+0x08），**不是** `[StackLimit, StackBase]`，且会跟随被改写的
   TEB 字段（probe7/13/17）。`stack-arena.md` §1.2.6 的「在 arena 栈上调用仍返回系统栈边界」[推断] 与本机不符；
   05 §3.3.4 已决定 guest API 由 shim 返回 `usable_low/top`（正确，不要透传 host API），但**host 库**在 arena 上
   调用它时会读到 `[region_low, top]`（不是 OS 栈、也不是 `usable_low`）；W12 / 05 的「host API 返回系统栈」措辞
   需要按本机读数更新。另：该 API 的 low 与 `StackLimit` 不同，`StackLimit` 是动态低界（guard 之上）。
2. **FLS 回调的运行栈（05 §3.7.3/§3.9.1）**：正常返回的 OS FLS 回调在**切回后的 OS 栈**（W13b），不在 arena；
   只有从 arena 直接 `ExitThread` 时 OS 才把回调放在 arena（W13c，不推荐依赖）。05 的「回调在 arena 栈上」必须
   靠 05 自己的 FLS 服务在**切回之前**显式调用 guest 回调（W13d 已证可行，且需清槽防止 OS 再调用一次）。
3. **`FlsFree` 是否触发回调（05 §3.9.1 的「`FlsFree` 不自动跑回调」）**：**本机 Win11 26300 实测 `FlsFree` 会
   触发回调**（对调用者与其他线程的非 NULL 值，**在调用线程上同步**，返回前完成；flstls）。这是一条与设计
   表述相反的宿主事实；若 shim 要实现 guest 可见的 `FlsFree`，需要按 Windows 语义决定是否复现（目标 CRT 只在
   `__mtinit` 失败路径调 `FlsFree`，正常路不受影响；但 shim 的 API 契约应显式写清）。同一次测量还确认：FLS
   回调顺序为索引升序（设计选升序，且原「多索引顺序 [待核]」在 host 上有读数）；回调内 `FlsGetValue` 仍读旧值、
   `FlsSetValue` 不再次触发、回调内 `FlsAlloc/FlsFree` 可用。
4. **进程退出时的 FLS 回调（05 §3.7.3/§3.9.1 的「进程退出不跑」）**：本机实测**正常 return 与 `ExitProcess`
   都会对调用者线程（主线程）执行 FLS 回调**（W17return/W17exit marker；ExitProcess 时回调在调用者当前栈上，
   W17exit 为 arena 栈）；其他线程的 FLS 值**不**执行。设计若坚持「进程退出不跑 guest FLS」，必须在自己的
   FLS 服务里显式抑制（不能直接用 OS FLS 实现该语义）；这是 guest 可观察的差异点，需确认。
5. **TEB 三字段与 host CRT 的依赖（05 §3.3.3）**：主机 CRT 的 `printf` 在 arena 栈上需要 TEB `StackBase/Limit`
   含当前 RSP，否则 `0xC00000FD`（probe18）；仅改 `DeallocationStack` 不够（probe14）。因此 `HostStackSwitch`
   必须先设好 sb/sl（以及 ds）再切栈，并在切换/退出时恢复；本 slice 的 W13/W15/W16/W17 都按此观察到恢复
   （日志 sb/sl/ds 与 saved 相等）。`StackLimit` 在新线程上是动态值，不能当成分配低界。
6. **Win64 shadow space（05 §3.3.2 的 stub）**：`call entry` 前要预留 32 字节 shadow space（且 16 字节对齐）；
   否则 host API 会读 `[top+8]` 触发 AV（§2.7）。`HostStackSwitch` 汇编 stub 需要按此写。
7. **WinMM（05 §3.8）**：真实 WinMM 服务线程在本机稳定为同一线程（两次 100/80 ms 回调 tid 均 936，≠主线程）；
   进入时在服务线程 OS 栈，回调内切 arena 后 TEB 设置/恢复正确，本 ctx 的 PTD 懒分配并跨回调复用；回调内重入
   `timeSetEvent` 成功；回调内 `timeKillEvent(own id, TIME_KILL_SYNCHRONOUS)` 返回 0、不阻塞（W15c）。这些为
   10 的 `WinmmTimerService` 实现提供了 host 参考，但**设计自建服务未跑**（§3）。
8. **`CreateThread` 语义（05 §3.7.2/§3.7.3）**：`CREATE_SUSPENDED` 下 thread 不执行、`ResumeThread` 返回旧计数
   （1→0）、句柄可等待并在退出后 signaled、`CloseHandle` 不终止线程——均与设计一致（W16）。
9. **FLS/DllMain 顺序（05 顶部 `[待确认] #1` / 01 §3.5）**：宿主 OS 实测 `DLL_THREAD_ATTACH → FLS 回调 →
   `DLL_THREAD_DETACH`（T1/T2）；`LoadLibrary` 之前已存在线程无 ATTACH 但有 DETACH；`FreeLibrary` 后无后续
   DETACH；`ExitProcess` 仅 PROCESS_DETACH。若 01/05 要对 guest DLL 复刻该顺序，可用作参考；但 guest 模块的
   DllMain 通知本身仍需新 lift 集成验证（§3）。
10. **`_set_se_translator`（host CRT）**：per-thread，raw `CreateThread`/`_beginthreadex` 新线程旧值均为 NULL
    （W14）。与 guest CRT 的 PTD+0x80 不复制方向一致；但这是 host CRT 事实，不当作 guest 语义来源。

### 2.10 clang-cl 22.1.2 交叉核对

- 用 `build_clang.cmd` 把 `main.cpp` 以 clang-cl 22.1.2（同样的 MSVC CRT/头文件与 vcvars64 环境）重编为
  `bin/winthreads_clang.exe`，运行 `flstls teb w13a w13b w13d w14 w15 w16 w17`：全部 exit=0；日志
  `logs/clang_<case>.out`。
- 观察一致：`flstls` 首个空闲 FLS 索引为 **5**（MSVC 为 6；CRT 预占不同），FLS 耗尽新增 4075（合计仍 4080）、
  TLS 耗尽新增 1085；`FlsFree` 仍触发两次回调（tid=main）；`w13b` 回调 `in_arena=0`、`cb_exit<=signaled=yes`；
  `w15` guest 在 arena、PTD 复用、回调同 OS 线程；`w17` gp==direct、错误码一致。⇒ 这两套编译器下宿主行为一致
  `[已核·win64实测]`（clang-cl 的 `w16` 是在加入句柄计数/memory-free 断言之前的构建上跑的，exit=0；该两项只在
  MSVC 最终 run 中有读数，见 `logs/w16.out`）。

---

## 3. 未验证 / 阻塞 / 需要别端或实现后验证

1. **真实 x86-32 guest 代码未运行**（本机无 32 位进程，`context.md`）：本 slice 的 guest 侧（PTD 懒分配、
   `_freefls`、`__mtinit`、`Winmm` 回调）都是 x64 宿主上的模拟；真实 guest CRT 的 `__getptd_noexit`/
   `_threadstartex`/`_endthreadex`/`_freefls` 行为仍需新 lift 完成后在 guest 侧验证。**不是 blocked（环境限制已
   在 context 明示），而是需实现后验证**。
2. **05 自建 WinMM 服务（而非宿主 WinMM）** 未运行：本 slice 用真实 `timeSetEvent` 测宿主服务线程语义；
   设计里的 `WinmmTimerService`/`WinmmContext` 的锁纪律、`TIME_KILL_SYNCHRONOUS` 等待、周期 timer、其他线程
   kill 未验。前置：10/05 实现。最小实验：用 05/10 的服务在回调内 kill/kill-sync/重入周期 timer 并记录挂死。
3. **W15 异常边界**只验证了「arena 内 catch → TerminateProcess(42)」与「不捕获跨切栈 → 0xE06D7363」；未接
   06/07 的真实 terminate/故障处理，也未测真实 guest HP 异常/SEH 在 WinMM 回调上的路径（07 负责）。最小：
   Stage 0 terminate 桩接上后复跑 W15b/W15escape。
4. **DllMain 线程通知对 guest 模块（如 AGERC）** 未测：本 slice 的 helper 是宿主 x64 DLL；新 lift 的 guest 模块
   （AGERC 的 `DllEntryPoint`/`_DllMain@12`）的 `DLL_THREAD_ATTACH/DETACH` 与 FLS 顺序仍归 01/05 集成验证。
   需 01 的 loader `notify_thread_attach/detach` 与 05 的 FLS 服务落地后，复跑本 helper 观察的等价路径。
5. **05 的 `GuestEnvProfile.fls_exports=Present` 与 `AbsentXp`** 未在 lift 中跑：W17 只验证了 host 的
   `GetProcAddress(kernel32)` + Fls* 可直接用、行为一致；guest `__mtinit` 的选路/回退、`_freefls` 作为 FLS 回调
   的完整 guest 路径需 01/10/11 集成后验证。最小：lift 启动后用 `GetProcAddress` 取 Fls* 并断言走 FLS 路径 +
   线程退出 `_freefls`。
6. **`SetThreadStackGuarantee` 的深层语义**（guard 增长、溢出、`guarantee > stack` 失败/错误码、对即将增长的
   `StackLimit` 的影响）未测；只观察到 `Get/Set(64K)` 返回值和三个 TEB 字段不变。**W10 的
   `DeallocationStack` 必要性**不在本 slice（其他 slice 负责）；本 slice 只测了 ds 单独不一致会致 host CRT 的
   printf 栈溢出（probe14/18），未做 W10 的三档对照。
7. **FLS/TLS 的其他细节**：多进程/多线程竞争下的分配释放、`TlsAlloc` 并发、FLS 回调内 `FlsFree`（本 slice 只
   测了回调内 `FlsAlloc/FlsFree` 另一个索引）、线程创建与 `TlsAlloc` 并发的锁序未测（05 U-series 的设计项）。
   回调 `FlsFree` 触发的“current vs other thread”顺序本机观察到当前线程值先于 worker 值（call#1 0x2222, #2
   0x3333），但不是文档契约，需 shim 决策时注意。
8. **需要新 lift 的集成项（非根因阻塞）**：05 的 `FlsService`/`ThreadManager`/`WinmmCallbackRunner` 与 10 的
   shim/`WinmmTimerService`、01 的 loader 线程钩子、11 的 PTD/`__mtinit`/`_freefls` 都尚未实现（`apps/age-engine`
   Windows not_run；按 `context.md` 本轮不实现）。本报告的 host 读数只作为设计与实现参考，不替代 lift 内的
   运行期验证。

---

## 4. 边界与未做

- **未改 tracked 代码**：本 slice 只写本报告（`docs/05-redesign/2026-12-18-lift-win-verification/threads-tls-win64.md`）；
  一次性源码/构建/日志全在 gitignored 的 `.tmp/lift-win-verify/threads/`。未改 `apps/**`、`tools/**`、其它
  `docs/**`、`data/**`、`corpus/**`、`AGENTS.md`、`CTX.md`；未动 dev 工作树。
- **未 commit / 未分支**；未跑 `pnpm test`/`pnpm verify`/全量 `ctest`；未构建/启动 `apps/emulator-lift` 或
  `apps/age-engine` 产品；未启动游戏、未动 `saves/`、`dist/`、`links/`；未改注册表/系统设置；未执行宽匹配
  `pkill`/`taskkill`。超时保护只对自己启动的子进程 pid 调用 `Stop-Process`（最终一轮无超时；probe14/18 是它们
  自身的 0xC00000FD 崩溃）。
- **参考的既有资料**：`docs/05-redesign/2026-12-17-lift-module-design/05-stack-threads-tls.md` §3.6–3.10/§6.4、
  `01-loader-modules-startup.md` §3.5/§6.4、`summary.md` §4、`decisions.md`（本轮未改）；
  `docs/05-redesign/2026-12-17-lift-verification/tls-lifecycle.md`、`threads.md`、`stack-arena.md` §1.4
  （只读）。`.tmp/redesign-verify/` 在本机不存在，因此栈切换 stub 是自己写的（`src/switch_stack.asm`），
  未复用其它 slice 的原型。
- 本轮未做 W1–W12、P0、其它 slice 的项；`GetCurrentThreadStackLimits`/`SetThreadStackGuarantee` 的读数只在
  本机（Windows 11 26300）有效，不能外推到 macOS arm64 或其它 Windows 版本。
- 收尾 `git -C E:\Projects\amayui-re status --porcelain` 读数（本 slice 完成时）：
  ```
  ?? docs/05-redesign/2026-12-18-lift-win-verification/
  ?? vc140.pdb
  ```
  `--untracked-files=all` 时该目录下还有其它 slice 的 `loader-win64.md`/`memory-arena-win64.md`/
  `stack-arena-win64.md`；本 slice **只新增** `threads-tls-win64.md`。`vc140.pdb` 在仓库根、不在本 slice 的
  工作目录，不是本 slice 创建/修改的；没有 tracked 文件被修改。
