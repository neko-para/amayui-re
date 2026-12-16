# 线程 / 回调 / 动态函数句柄 / 跨模块 —— 原型报告

> 注：本报告中的原型源码/测试/脚本/生成物是 2026-12-17 的临时验证资料，未入库；命令/路径仅记录当时过程。

日期：2026-12-17（Asia/Shanghai）
工作树：`E:\Projects\amayui-re`（main，win32）
目录：`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/threads-dynamic/`
目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha `1937F086…B134`）
语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（只读）

## 0. 结论一句话

4G arena + 每 host 线程 `thread_local` guest ctx + 真实 host 线程 + 32 位句柄/函数表 + host timer
回调 + `EncodePointer/DecodePointer` + 跨模块 `GetProcAddress` 这套形态，在选定的真实 AGE 函数上
**可以编译、可以运行、行为可断言**；线程/回调/动态句柄所需的 shim 语义可以直接落在 host C++ 上。
主要结论不是"策略被推翻"，而是：**方案 §1.4/§1.5/§1.10 的线程、函数句柄注册、模块装载三处必须细化**
（另有 AGERC 翻译范围这一待用户裁决项）。见 §7。

## 1. 范围与选取函数

指令数由 `scripts/count_guest_instrs.py` 读 `.lst` 统计（只计指令行，排除标签/数据声明/`proc`/`endp`）。

| 函数 / 角色 | EA | `.lst` 指令数 | 本原型处理 | 代表性 |
|---|---|---:|---|---|
| `sub_4025F0` | `0x4025F0` | 35 | 逐指令手写翻译 | `CreateThread(StartAddress=0x402380, param=this)`；DirectShow `CAsyncOutputPin` 异步线程 |
| `StartAddress` | `0x402380` | 6 | 逐指令手写翻译 | `__stdcall` 线程入口，转 `sub_402330` |
| `sub_402330` | `0x402330` | 36 | 逐指令手写翻译 | 2 event 的 `WaitForMultipleObjects` 循环，触发 `sub_402240` |
| `sub_402240` | `0x402240` | 73 | **STUB（不译）** | 真实函数含 EH，非本原型必需；桩记录调用与线程 ctx，并可原子写共享 DWORD |
| `sub_4B5AA0` | `0x4B5AA0` | 57（任务给 55，差 2 条是 `call WaitFor…` 后两条 `nop`） | 逐指令手写翻译 | DirectSound 线程入口：61 event 等待循环、`Interlocked*`、临界区、`sub_4B6C30` |
| `sub_4B5B50` / `sub_4B5CF0` | `0x4B5B50` / `0x4B5CF0` | 313（`sub_4B5CF0`） | **有代表性切片**，非全译 | 15 个 CS 初始化段 + 61 个 `CreateEventA` + `CreateThread(flags=4)` + `ResumeThread` + `SetThreadPriority` |
| `sub_4B6C30` | `0x4B6C30` | 338 | **STUB（不译）** | 真实 DirectSound buffer handler，超出代表性范围；桩记录 `(this, arg, ctx)` |
| `sub_4CFB20` | `0x4CFB20` | 23 | 逐指令手写翻译 | `timeSetEvent(..., fptc=0x4D5E40, dwUser, fuEvent)` |
| `sub_4CFAB0` | `0x4CFAB0` | 32 | 逐指令手写翻译 | `GetVersionExA` 版本判断；决定是否给 `fuEvent` 加 `TIME_KILL_SYNCHRONOUS(0x100)` |
| `fptc` | `0x4D5E40` | 6 | 逐指令手写翻译 | `__stdcall` 5 参、`void`、`ret 14h`；`this = dwUser` 转 `sub_4D4200` |
| `sub_4D4200` | `0x4D4200` | 38 | **主体翻译**（guest EH 降 host catch） | 临界区 + `[this+0xC0]` 清除 + `vtable[0x60]` 调用 + cookie 检查 |
| `sub_5080CC` | `0x5080CC` | 134 | 逐指令手写翻译 | `LoadLibraryW("USER32.DLL")` + 5×`GetProcAddress` + `EncodePointer`/`DecodePointer` + 全局表 + `call eax` |
| `sub_48E730` | `0x48E730` | 91 | 逐指令手写翻译 | `LoadLibraryA("AGERC.DLL")` + 3×`GetProcAddress` 存对象字段 + 错误弹框 |
| `sub_48E640` | `0x48E640` | 72 | **STUB（不译）** | AGERC 版本检查（`GetFileVersionInfo*`）；桩只记录调用 |

说明：

- `sub_4B5AA0` 的调用目标经读 `.lst` 确认为 `sub_4B6C30`（不是任务猜测的 `sub_4B5B20`）。
- `sub_4B5CF0` 全函数 313 条，本原型只做下列切片，并在源码注释中逐段标了 EA：
  - `0x4B5BB5..0x4B5BF4`（来自被 `sub_4B5CF0` 调用的 `sub_4B5B50`）：15 个临界区的初始化与字段清零；
  - `0x4B5C22..0x4B5C28`：`obj+0x7F8` 的 15 个 refcount 清零；
  - `0x4B5FC0..0x4B5FD4`：61 个自动复位 event 写入 `obj+0x424`；
  - `0x4B5FD6..0x4B6005`：`CreateThread(0x4B5AA0, 4, obj)` 存 `obj+0x518`、`ResumeThread`、`SetThreadPriority(2)`。
- `.c` 只用于确认结构线索，不作为语义来源；每条语义都回 `.lst`（及必要时的 PE 字节）核过。

## 2. 生成方式

**手写、逐指令对照 `.lst` 的低层 C++**，不是自动翻译器产物。具体约定：

- 每个函数体按指令顺序写：`mov`/`cmp`/`push` 变成 load/store/宿主 C++ 变量，分支变成 `if`/`do/while`，
  直接 `call` 变成宿主 C++ 直接调用；间接调用（vtable、timer 回调、`GetProcAddress` 返回值、`EncodePointer` 后的
  `call reg`）走 `guest_fn32 -> host 函数指针表`。
- 指令级证据保留在 `src/guest_lifted.cpp` 的注释里（EA + `.lst` 行号/关键指令）。
- **桩明确标注**：`sub_402240`、`sub_4B6C30`、`sub_48E640`、AGERC 三个导出、全部 Win32 shim。
- `scripts/count_guest_instrs.py` 只读 `.lst`，输出第 1 节的指令数/行区间；`scripts/agerc_probe.py` 只读
  `AGERC.DLL` / `AGERC.DLL.lst`，输出第 6 节的跨模块证据。两个脚本都不改语料。

## 3. 最小 runtime 说明

源码：`src/runtime.h`、`src/runtime.cpp`、`src/guest_lifted.h`、`src/guest_lifted.cpp`、
`src/test_main.cpp`。

### 3.1 4G arena 与访存

- `arena_init()` 在 `0x100000000` 用 `VirtualAlloc(4GB, MEM_RESERVE, PAGE_NOACCESS)` 预留，基址低 32 位为 0；
  需要时按页 `MEM_COMMIT`。guest handle `h` 的宿主地址为 `base + h`。
- bump 分配从 `0x10000000` 起；每个 guest 线程有一个 64KB 的 guest stack（从 arena 分配），
  地址被取的局部量通过 `tls_alloc()` 物化到该栈（`ThreadId`、`Handles[2]`、`OSVERSIONINFOA`、
  `USEROBJECTFLAGS`、`Text[0x104]` 等）。
- 访存 helper：`ld8/st8/ld16/st16/ld32/st32/ld64/st64` 用 `__atomic_*`；`arena_write/memcpy` 用于初始化。
- 全局量按真实 EA 物化：`dword_559A68`（cookie）、`byte_55E384/55E385`、`dword_55F138/13C/140/144/148`、
  字符串 `0x5292D8`/`0x529320`/`0x529330`/`0x529340`/`0x53A180` 等。**本原型不装载整个 PE**；
  只是把用到的地址/字符串/全局量按 EAs commit 并初始化。正式实现需要程序装载器（R1 的 A2 项）。

### 3.2 每线程上下文

`thread_local ThreadCtx`，字段：

- `tid`（guest 线程 id；main=1，`CreateThread` 返回的 id 在 `CreateThread` 里分配并写 `lpThreadId`）；
- `guest_stack_base/top/local_cursor`（64KB guest 栈；原型不回收栈，足够本次短流程）；
- `exception_scratch`（0x40 字节占位，留给未来 guest EH）；
- `fp_temp[8]`（x87/SSE 临时状态占位；本批函数未使用 x87）；
- `last_error`（`GetLastError` 的 per-thread 值）。

### 3.3 函数地址表与 ABI 标签

- `guest_fn32 -> {host function pointer, FnSig, name}`，`std::mutex` 保护。
- 真实 AGE 入口用原 EA 作 key（如 `0x402380`、`0x4D5E40`、`0x4B5AA0`）；
  shim/导出不占用真实 EA，用合成 handle 从 `0x7FFE0000` 起（`GetProcAddress` 返回这种 handle）。
- ABI 标签：`StdCall0/1/3/4/5`、`StdCall5Void`、`ThisCall0/1`、`Cdecl0/3/5`。
  调用前核对标签；缺表项或标签不符立刻 `abort()`（响亮的 miss，符合 §1.5）。
- 线程入口按 `StdCall1`（`DWORD fn(LPVOID)`）调用；`timeSetEvent` 回调按 `StdCall5Void` 调用；
  guest vtable 槽 `vtable[0x60]` 按 `ThisCall0` 调用（self 作为 host ABI 第一个参数）。
- 本原型没有 guest 入口派发表/trampoline；间接目标只查这个表。

### 3.4 线程 / 同步 shim

- `CreateThread(attrs, stack, start, param, flags, lpThreadId)`：校验 start 的 ABI 标签，
  创建真实 `std::thread`；`CREATE_SUSPENDED(4)` 时线程先等 `ResumeThread`；启动时绑定 preassigned guest tid；
  线程结束把 done 置位并唤醒等待者。`lpThreadId` 指向的 guest 内存确实被写。
- `CreateEventA`（自动/手动复位）、`SetEvent`、`ResetEvent`：
  `WaitForMultipleObjects(n, handles, bWaitAll, ms)` 在 host 条件变量上等待；
  `bWaitAll=FALSE` 返回最低已触发 index，并复位自动复位 event；`bWaitAll=TRUE` 等待全部并按 Windows
  语义复位自动 event；支持 `INFINITE`、`0`、有限超时；线程 handle 的"已触发"= 线程已结束。
- `Enter/LeaveCriticalSection`：以 guest `CRITICAL_SECTION*` 地址为 key 的 `recursive_mutex`；
  未初始化就 `Enter` 会 abort（本原型显式调用 `InitializeCriticalSection`，用于检验 init 路径）。
- `InterlockedIncrement/Decrement`：对 guest 内存用 `__atomic_add_fetch/__atomic_sub_fetch`。
- `GetLastError/SetLastError`：`ThreadCtx::last_error`。

### 3.5 定时器回调

- `shim_timeSetEvent` 启动一个真实 host timer thread；按 `fuEvent` 识别 `TIME_PERIODIC(1)`、
  `TIME_KILL_SYNCHRONOUS(0x100)`；定时器线程通过函数表以 `StdCall5Void` 调 guest `fptc`，
  实参 `(uTimerID, 0, dwUser, 0, 0)`；`timeKillEvent` 置 kill、join、从表移除。
- 定时器线程与 guest 线程一样拥有 thread_local ctx（测试读到不同的 tid/stack）。
- 这是原型级定时器：用 `std::chrono::milliseconds`，不调用 winmm；未模拟 `timeBeginPeriod`/分辨率。

### 3.6 动态函数句柄与模块

- 模块表：`module_define` / `module_add_export`；`LoadLibraryA/W` 按（不区分大小写的）模块名返回
  `0x3000` 起的模块 handle；`GetProcAddress(hmod, name)` 查导出名并返回合成函数 handle；
  失败置 `last_error=126/127`。
- 预置模块：
  - `USER32.DLL`：`MessageBoxW`、`GetActiveWindow`、`GetLastActivePopup`、
    `GetUserObjectInformationW`、`GetProcessWindowStation` 五个 host shim；
  - `AGERC.DLL`：`_GetInstance@0`、`_ShowDialog@12`、`_OperateMenu@16` 三个 **STUB** 导出
    （见 §6：真实 AGERC 这三个导出是有实体的代码，不是 stub）。
- `EncodePointer/DecodePointer`：`v ^ 0xA5C3F19B`（进程内固定 cookie）。`__encoded_null()` = cookie（非零），
  与 guest 代码用"encoded value 是否等于 encoded null"判空一致。encode 后的值**不保证可直接调用**；
  guest 必须先 Decode 再查表（`sub_5080CC` 正是这样做的）。

### 3.7 异常与 security cookie

- 本批函数不含业务 C++ EH；`sub_4D4200` 有一处 guest `__try/__finally` 风格的
  "异常时离开临界区"清理，已降成 host `try/catch` 再 `LeaveCriticalSection`；
  guest EH 注册链（`fs:0`）与 cookie 的 EBP 异或都丢弃。
- `sub_4CFAB0`、`sub_4D4200`、`sub_5080CC`、`sub_48E730` 的 `__security_check_cookie`
  （`.lst` 里 `mov eax,ds:559A68; xor eax,ebp; ... call sub_4E73EB`）降为：
  读 guest `0x559A68` 的 cookie 并核对；不符直接 abort。

## 4. 编译 / 运行命令与实际输出

### 4.1 构建与运行

```powershell
cd E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\threads-dynamic
pwsh -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
pwsh -NoProfile -ExecutionPolicy Bypass -File .\run.ps1
```

等价手工命令：

```powershell
clang++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter `
  -o threads_dynamic_test.exe src/runtime.cpp src/guest_lifted.cpp src/test_main.cpp
```

实际输出（2026-12-17，win32，宿主指针 8 字节）：

```text
built: E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\threads-dynamic\threads_dynamic_test.exe
== threads-dynamic prototype ==
host pointer size = 8, arena base = 0x100000000, low32 = 0x00000000, main tid = 1

[test 1] sub_4025F0 CreateThread -> StartAddress 0x402380 (2 guest threads)
  readings: 2 guest threads, main_tid=1, worker tids={2,3}, distinct guest stacks=2, shared guest DWORD=4, proc calls=4
[test 1] PASS

[test 2] sub_4B5AA0 61-event wait loop + sub_4B5CF0 slice
  readings: events=61 unique, flags=4(CREATE_SUSPENDED), ResumeThread->1, SetThreadPriority(2)->1, worker tid=4 main=1, worker stack=0x10030D10, sub_4B6C30 calls=3, refcounts all 0
[test 2] PASS

[test 3] sub_4CFB20 -> timeSetEvent -> fptc 0x4D5E40 (stdcall 5)
  readings: timeSetEvent fuEvent=0x101, timer id=0x5000, periodic callbacks=3, timer thread tid=5 (main=1) stack=0x10040F10, vtable calls=1, one-shot callbacks=1
[test 3] PASS

[test 4] sub_5080CC GetProcAddress + Encode/DecodePointer + call reg
  readings: LoadLibraryW(USER32.DLL) once, GetProcAddress x5, dword_55F138=0xDA3DF19A -> DecodePointer=0x7FFE0001, MessageBoxW path1 hwnd=0x7003 type=0x20, path2(hidden station) hwnd=0x0 type=0x200020
[test 4] PASS

[test 5] sub_48E730 LoadLibraryA(AGERC.DLL) + 3 GetProcAddress + call reg
  readings: module=0x00003001, handles GetInstance=0x7FFE0006 ShowDialog=0x7FFE0007 OperateMenu=0x7FFE0008; calls GetInstance->0x10000000, ShowDialog->1, OperateMenu->0; error path MessageBoxA type=0x10 text="guest wsprintfA fmt=00529350 error=126"
[test 5] PASS

threads created through shim: 3
RESULT: 0 check(s) failed
```

退出码：`0`（`run.ps1` 最后一行打印 `RUN_EXIT=0`）。

### 4.2 负对照（证明断言会在语义错误时失败）

临时把 `src/guest_lifted.cpp` 中 `sub_4B5AA0` 的参数低位计算从
`uint32_t arg = esi & 3u;` 改成 `uint32_t arg = esi;`（只改一行，未改测试），
编到 `_negative_control.exe` 运行；随后恢复源码并核对 SHA256 与备份一致，再重新构建通过。

负对照实际输出节选：

```text
[test 2] sub_4B5AA0 61-event wait loop + sub_4B5CF0 slice
FAIL src/test_main.cpp:239: c.arg == 1
[test 2] FAIL
RESULT: 1 check(s) failed
NEG_EXIT=1
```

> 恢复后的正常构建/运行读数见 §4.1（`RESULT: 0 check(s) failed`）。

### 4.3 `.lst` 指令数（可复跑）

```powershell
python scripts/count_guest_instrs.py
```

输出（节选；完整表含全部 14 个起点的 proc 行区间）：

```text
| sub_4025F0 | 0x004025F0 | 2877 | 2925 | 35 |
| StartAddress | 0x00402380 | 2578 | 2593 | 6 |
| sub_402330 | 0x00402330 | 2526 | 2576 | 36 |
| sub_4B5AA0 | 0x004B5AA0 | 287803 | 287876 | 57 |
| sub_4B5CF0 | 0x004B5CF0 | 288036 | 288401 | 313 |
| sub_4CFB20 | 0x004CFB20 | 336766 | 336806 | 23 |
| sub_4CFAB0 | 0x004CFAB0 | 336717 | 336763 | 32 |
| fptc | 0x004D5E40 | 350058 | 350077 | 6 |
| sub_4D4200 | 0x004D4200 | 346592 | 346649 | 38 |
| sub_5080CC | 0x005080CC | 387303 | 387468 | 134 |
| sub_48E730 | 0x0048E730 | 226706 | 226813 | 91 |
```

## 5. 验证断言（期望 vs 实际）

| 测试 | 期望 | 实际（§4.1 读数） |
|---|---|---|
| 1 `sub_4025F0`/`StartAddress` | 2 个真实 host 线程；线程入口 `StartAddress=0x402380`；`CreateThread` 的 flags=0、`lpThreadId` 被写；两线程各被 trigger 两次、看到不同 tid/guest stack；共享 guest DWORD 并发自增到 4 | 2 threads、tids {2,3}、2 stacks、shared=4、proc calls=4；`CreateThread` 记录 flags=0/wrote_thread_id=true；通过 |
| 1 停止 | stop event 让 `WaitForMultipleObjects` 返回 index 0；线程退出；`WaitForSingleObject(thread)`=0 | 两线程均退出、join；通过 |
| 2 `sub_4B5AA0` | 61 个唯一 event；`CreateThread` flags=4；`ResumeThread` 返回 1；priority=2；event 1/5/2 分别映射 `(group0,arg1)/(group1,arg1)/(group0,arg2)`；event 8 的 group 指针为 0 时不调 `sub_4B6C30`；event 60 退出 | events=61 unique、flags=4、Resume→1、Priority→1、worker tid=4、`sub_4B6C30` calls=3、refcounts 全 0；通过 |
| 3 `sub_4CFB20`/`fptc` | `GetVersionExA` 只调一次；`byte_55E384=1`/`byte_55E385=1`；`fuEvent` 从 1 变 0x101；timer id 非零；回调实参 `(timer_id,0,this,0,0)`；回调线程 tid≠main；`[this+0xC0]` 只使 vtable[0x60] 调一次；`timeKillEvent` 后不再回调；one-shot 无 `TIME_PERIODIC` 时只回调一次（`fuEvent=0x100`） | `fuEvent=0x101`、timer=0x5000、periodic callbacks=3、timer tid=5、vtable calls=1、one-shot callbacks=1；通过 |
| 4 `sub_5080CC` | 首次 `LoadLibraryW(USER32.DLL)` 一次、`GetProcAddress` 五次（顺序 MessageBoxW→GetActiveWindow→GetLastActivePopup→GetUserObjectInformationW→GetProcessWindowStation）；5 个全局都为"编码后的函数 handle"，解码后等于模块表的同名导出；第二次调用不再 LoadLibrary/GetProcAddress；可见 window station 路径 `MessageBoxW` 的 hwnd=GetLastActivePopup(GetActiveWindow)、type=0x20；隐藏 station 路径 type 加 0x200000 且跳过活动窗口得到 hwnd=0 | LoadLibraryW once、GPA x5；`55F138=0xDA3DF19A -> decode 0x7FFE0001`；path1 hwnd=0x7003 type=0x20；path2 hwnd=0 type=0x200020；通过 |
| 5 `sub_48E730` | `LoadLibraryA("AGERC.DLL")` 一次；3 个 GPA 按 `_GetInstance@0` → `_ShowDialog@12` → `_OperateMenu@16`；存入 `[obj+8]/[obj+C]/[obj+10]`；调用这些字段：GetInstance 返回 HINSTANCE、ShowDialog/Menu 记录参数；`sub_48E640` 桩被调；LoadLibrary 失败路径：wsprintfA 一次、MessageBoxA type=0x10、返回 0、`[obj+4]=0` | module=0x3001、handles 0x7FFE0006/7/8、结果 0x10000000/1/0；错误路径 type=0x10、text 含 `error=126`；通过 |

（`get_last_error` 的 per-thread 语义在错误路径被使用：`CreateThread` 失败时 `E_*` 转换、`LoadLibrary`/
`GetProcAddress` 失败时 `wsprintfA` 打印错误码。）

## 6. AGERC / 跨模块证据（[已核]）

### 6.1 复跑命令

```powershell
python scripts/agerc_probe.py
```

### 6.2 读数

- 磁盘 `corpus/assets/agerc/AGERC.DLL`：大小 848,896，sha256
  `6241de66…f977a`；`.lst` 头 `Input SHA256` 是 `F48D1C0F…297F4`，
  **两者不同源**（与 review-r3/r4 的已知事实一致；不是本原型才发现）。
- 磁盘导出表里三个名字及 thunk（`.lst` 源对应的实现地址在括号中）：

| 导出名 | 磁盘 export RVA / EA | 磁盘首条指令 | `.lst` 实现 proc | `.lst` 位置 |
|---|---|---|---|---|
| `_GetInstance@0` | `0x33121` / `0x10033121` | `jmp 0x10034d50` | `_GetInstance@0_0` | 行 2085..2109（EA `0x10034D50`） |
| `_ShowDialog@12` | `0x33446` / `0x10033446` | `jmp 0x10034d90` | `_ShowDialog@12_0` | 行 2117..2151（EA `0x10034D90`） |
| `_OperateMenu@16` | `0x32a69` / `0x10032A69` | `jmp 0x10034df0` | `_OperateMenu@16_0` | 行 2159..2247（EA `0x10034DF0`） |

- 三个 `.lst` 实现体的内容（摘要）：
  - `_GetInstance@0_0`（`0x10034D50`）：`... mov eax, hInstance ... retn`（`mov eax,hInstance` 在 `0x10034D6E`）。
  - `_ShowDialog@12_0`（`0x10034D90`）：接收 3 个参数后 `call sub_10032B3B`。
  - `_OperateMenu@16_0`（`0x10034DF0`）：引用了 `"AGE:reg"`、`"AGE:IAGEService"`，调用
    `_GetClassObject@4`、`sub_10032CBC`、`sub_10032924`、`sub_10032B04`（4 个栈参）。
- 对 `AGERC.DLL.lst` 的 grep（只读）没有发现 `CreateThread` / `timeSetEvent` / `_beginthreadex` /
  `WaitForMultipleObjects`；与 review-r2 的"AGERC 自身未见线程创建点"一致（[已核]，仅指 `.lst` 文本）。
- 由 review-r3 提供、本原型**未重新做完整代码对齐测量**的线索：磁盘 6241 与 `.lst` f48d 的代码段约 99.93%
  指令对齐；本原型只独立确认了三个导出 thunk 的目标与 `.lst` 实现 EA 一致。

### 6.3 对"AGERC 是否需翻译"的回答

- **不是数据/纯 stub 模块**：三个导出在 `.lst` 里都是有实体的函数；`_ShowDialog@12` 与
  `_OperateMenu@16` 会进入 UI/类对象路径。因此"AGERC 完全只 shim"不能仅凭"它是辅助 DLL"成立，
  除非能证明这两个导出在运行期不被调用，或为它们写等价 shim。
- `_GetInstance@0` 只是返回 `hInstance`，可以 shim；另外两个需要翻译/等价实现/或明确裁决不调用。
- 本原型的 `AGERC.DLL` 是**预置模块 + 三个桩导出**，只验证"模块句柄 + 导出查找 + 存字段 + 通过句柄调用"
  这条路径；**没有执行 AGERC 的任何真实代码**。所以本原型对 AGERC 的结论是：
  句柄/调用路径可行；AGERC 的实际翻译范围仍需裁决（属 §7 的"需用户裁决"项）。
- 来源不一致的工程影响：执行源（6241 或 f48d）与语料源（f48d `.lst`）必须显式分开 pin；
  否则"按 `.lst` 生成、按哪份 DLL 执行"会落到不同字节。本原型的字符串/全局量只按 EA 物化了当前
  语料所需片段，没有做模块装载/full image pin。

## 7. 发现的方案问题 / 反证

### 7.1 需细化（不改策略）

1. **§1.4/§1.10 线程模型要落成可执行接口。** `thread_local` 上下文只是一半；还需要明确：
   `CreateThread` 的 `CREATE_SUSPENDED`/`ResumeThread`/`SetThreadPriority`、线程 handle 的"结束"信号、
   `lpThreadId` 写回、每线程 last error、guest 栈大小/溢出策略、线程退出时 ctx/TLS 清理。
   证据：`sub_4025F0`（`0x40261A`）、`sub_4B5AA0`/`sub_4B5CF0`（`0x4B5FE4`）和本原型实际运行。
2. **§1.5 的函数表要扩展为"运行期可注册 + 合成 handle + ABI 标签"。** 本原型里
   - 真实 guest 函数用真实 EA（如 `0x402380`、`0x4D5E40`）；
   - `GetProcAddress` 返回合成 handle（`0x7FFE0001` 等），不是任何代码 EA；
   - `EncodePointer` 之后的值不能直接查表，`DecodePointer` 后才可调用；
   - vtable 槽里的 `vtable[0x60]` 也是 32 位 guest handle。
   因此 §1.5 的"取地址→查表"必须明确包含 **IAT/COM vtable/GetProcAddress/EncodePointer/预置模块导出**
   的注册规则，以及 handle 命名空间（函数/模块/内核对象）和 ABI 签名标签。证据：`sub_5080CC`
   （`0x50812D..0x508223`）、`sub_48E730`（`0x48E7A8/BA/CC`）、`sub_4D4200`（`0x4D424A..0x4D4251`）。
3. **§1.10 的 guest 线程/同步 shim 清单**至少要有：
   `CreateEventA`/`SetEvent`/`ResetEvent`/`WaitForMultipleObjects`/`WaitForSingleObject`/`CreateThread`/
   `ResumeThread`/`SetThreadPriority`/`Enter/Leave/InitializeCriticalSection`/`Interlocked*`/`GetLastError`/
   `Tls*`（本轮未覆盖 TLS）/`timeSetEvent`/`timeKillEvent`。要定义自动复位 event 的"返回 index 并复位"、
   多事件同时 signaled 时的顺序、timeout/`WAIT_FAILED`、错误码。证据：`sub_4B5AA0` 的 61 事件循环、
   `sub_4B5CF0` 创建 `CreateEventA(0,0,0,0)` 即自动复位（`0x4B5FC0..0x4B5FD4`）。
4. **定时器回调 ABI/flags 要写进方案。** `sub_4CFB20` 的 `fptc` 是 `__stdcall` 5 参 `void`，
   guest `ret 14h`；回调参数里 `dwUser` 作为 `this` 进入 `sub_4D4200`（`0x4D5E43..0x4D5E46`）。
   `fuEvent` 会被 guest 按 OS 版本加 `TIME_KILL_SYNCHRONOUS(0x100)`（`0x4CFB46`），
   因此 version shim 的返回值会改变传给 timer 的 flags；本原型用 host 线程 + join 实现 kill。
   另：`sub_4CFAB0` 的 `GetVersionExA` 是 shim 兼容性的一部分（报告见 §4/§5）。
5. **跨模块装载/错误路径要写明。** `LoadLibraryA/W` 失败时 `GetLastError` → `wsprintfA`（cdecl 变参）
   → `MessageBoxA`；`GetProcAddress` 失败后也走同一路径（`0x48E758..0x48E7E8`）。方案要决定
   `wsprintfA` 这类 varargs shim 的处理方式（本原型用固定 3 参的专用 shim；真正实现要么按 call site
   做 ABI lowering，要么做通用 varargs）。
6. **`GetVersionExA`/OS 版本类 shim 的取值 policy。** 本原型的 shim 返回 Win10；它让 guest 走了
   `TIME_KILL_SYNCHRONOUS` 分支。方案应显式说明这类系统信息 shim 是"按宿主 OS"还是"按目标时代固定"，
   以及是否影响业务分支。
7. **栈/取地址默认形态。** 本原型保持 OS 宿主栈，只把取址的 locals 放到 guest 栈/arena；
   这组函数都成立。若推广到 `varargs`/`alloca`/显式 ESP/EBP（review 已列 `__alloca_probe` 39 点）还需要
   明确物化规则（与 R1 A5 一致）。
8. **host timer 回调线程的 guest ctx 也要按线程建。** 本原型给 timer 线程独立 tid/64KB guest 栈；
   回调里如果做 EH/TLS/alloc，必须和普通 guest 线程同规则。测试读数：timer tid=5 与 guest worker tid=4 不同。
9. **线程安全：** 本原型的函数表/模块表/同步状态都用 host mutex；guest 自身的懒初始化
   （如 `sub_5080CC` 先查 `dword_55F138==0` 再 LoadLibrary/GetProcAddress/写 5 个全局）没有 guest 锁，
   若多线程同时首次进入会有 guest 数据竞争。正式实现需要至少保证 host 表注册是线程安全的，并记录
   guest 懒初始化是否有可达并发路径（本轮未证明）。
10. **`GetProcAddress`/函数表 miss 的响亮 abort 已按 §1.5 实现；** 本原型的函数表对缺表/标签不符会
    abort。建议方案把该行为写成实现约束，并保留测试（本原型的错误注入只覆盖了 LoadLibrary/CreateThread 失败）。

### 7.2 可能改策略 / 必须改前提

1. **§1.4 "唯一简单线程"必须撤回或限定为"主线程执行语义"。**
   本原型用真实 host 线程实际跑出了：`sub_4025F0` 创建的 guest 线程等待/处理事件；
   `sub_4B5AA0` 的 61 事件 DirectSound 循环（在 `CREATE_SUSPENDED` + `ResumeThread` 后启动）；
   `timeSetEvent` 从 host 定时器线程回调 guest。单线程前提下的内存序简化不能原样保留；
   至少 `thread_local` ctx + 同步 shim + 原子/volatile 规则要成为方案的一部分。
   （代码路径可达性/触发频率仍属 review 的 `[待核]`；本原型证明的是"这些形态能执行且行为可断言"。）
2. **§1.5 "未知间接目标都来自前面的函数地址取值"需要扩展到 host 侧合成地址。**
   `GetProcAddress` 的合成 handle、`EncodePointer` 后的间接调用、预置模块导出、vtable 槽，
   都不是"guest 代码里被取过地址的真实 EA"；如果函数表只记静态 EA，`sub_5080CC`（`0x5081E9/0x508220`）
   与 `sub_48E730`（`0x48E7A8` 等）会 miss。正确形态仍是 32 位 handle 表，但必须允许运行期注册合成 handle。
   （这不是推翻"handle/表"策略，而是把 §1.5 的覆盖范围补全。）
3. **AGERC 的翻译/只 shim 边界是策略级范围决定。** 本原型的证据表明三个导出里有真实代码；
   `_GetInstance@0` 可以 shim，`_ShowDialog@12`/`_OperateMenu@16` 需要翻译或等价 shim/证明不可达。
   如果选择翻译，需同时把 AGERC 作为第二模块装载（base `0x10000000`、导出 thunk、RTC/CRT 等），
   并解决 f48d `.lst` 与 6241 磁盘 DLL 的来源 pin。
4. **§1.10 的 guest 堆/线程资源生命周期**：本原型未实现 `CloseHandle`/线程 TLS 清理/堆对齐/失败语义；
   这些是 R1 A6/A7 的已列项，线程路径实际跑起来后它们会变成可达需求（TLS 索引、线程退出清理），
   不能只作为"以后再说"的占位。验证：review-r2 的 `TlsAlloc/TlsGetValue/TlsSetValue` 3 个调用点 +
   本原型只用了 `ThreadCtx` 占位，没有 guest `Tls*` shim。

## 8. 未做 / 限制

- 未做完整 DirectSound/COM/DirectShow/媒体实现：`sub_4B6C30`、`sub_402240`、`sub_4B5CF0` 的其余 313 条、
  AGERC 实现均为桩/切片；`sub_48E640` 版本检查是桩。
- 未做 guest `TlsAlloc/TlsGetValue/TlsSetValue`/Fls、`GetCurrentThreadId`、`CloseHandle`、
  `timeBeginPeriod`/`timeEndPeriod`、真实 `SetThreadPriority` 内核优先级。
- 未覆盖 `_beginthreadex` / CRT 线程包装（`sub_47B3A0` 0x47B407）与 Concurrency/CRT 内部线程。
- 未覆盖 guest C++ EH/SEH 跨线程/跨 shim；`sub_4D4200` 的清理只演示了 host catch 版本。
- 未做完整 image loader / 重定位 / IAT 填充 / AGERC 装载；全局量与字符串仅按 EA 物化。
- 未做程序的可执行入口级端到端运行；所有测试是**函数级**原型 harness。
- 未覆盖 x87/SSE（本批函数不需要；`fp_temp` 只是占位）。
- 未做完整模块版本 pin、哈希 pin；AGERC 磁盘/语料源不一致未在本原型里解决。
- timer 只是毫秒级 host `std::thread` 实现，不保证 winmm 定时精度；`dw1/dw2` 对
  `TIME_CALLBACK_FUNCTION` 传 0（本原型未测 `TIME_CALLBACK_EVENT_SET` 等其它 fuEvent 语义）。
- 未实现"多事件同时 signaled 的 Windows 精确选择顺序"；本原型的 `WaitForMultipleObjects`
  在 `bWaitAll=FALSE` 时取最低 index（`sub_4B5AA0` 的测试每次只 set 一个事件）。
- 未把本原型接入产品构建/CMake 产品树；它是独立的小型 harness。
- 未跑全量 ctest / 未改 `apps/**`、`corpus/**`、`data/**`、`docs/**`、`tools/**`、`AGENTS.md`；未 commit。

## 9. 文件清单

```text
docs/05-redesign/2026-12-17-lift-plan-audit/prototype/threads-dynamic/
  REPORT.md
  build.ps1
  run.ps1
  src/
    runtime.h
    runtime.cpp
    guest_lifted.h
    guest_lifted.cpp
    test_main.cpp
  scripts/
    count_guest_instrs.py
    agerc_probe.py
  threads_dynamic_test.exe        # 生成物，不入库
```

## 10. 关键 EA 索引

- 线程创建：`0x40261A`（`sub_4025F0` → `CreateThread(0x402380, this)`）；`0x4B5FE4`（`sub_4B5CF0` →
  `CreateThread(0x4B5AA0, 4, obj)`）；`0x4B5FC0..0x4B5FD4`（61 event）；`0x4B5FEB`（`ResumeThread`）；
  `0x4B6000`（`SetThreadPriority`）。
- 线程等待：`0x402356`（`WaitForMultipleObjects(2)`）、`0x4B5AB6`/`0x4B5B29`（`WaitForMultipleObjects(61)`）。
- 回调：`0x4CFB61`（`timeSetEvent` fptc）、`0x4D5E46`（`fptc` → `sub_4D4200`）、
  `0x4D424A..0x4D4251`（vtable[0x60] call）。
- 动态句柄：`0x508123`（GetProcAddress MessageBoxW）、`0x508134`/`0x508144`/`0x508154`/`0x508164`/
  `0x508178`（EncodePointer）、`0x50817A`..`0x5081E9`（DecodePointer + call eax）、
  `0x50813C`/`0x50814C`/`0x50815C`/`0x508166`/`0x50817A`（`dword_55F138..148` 的 5 次 store）。
- 跨模块：`0x48E74B`（LoadLibraryA("AGERC.DLL")）、`0x48E7A8/0x48E7BA/0x48E7CC`（3×GetProcAddress）、
  `0x48E7AA/0x48E7BC/0x48E7CE`（存 `[esi+8/C/10]`）。
- AGERC 三个导出（`.lst` 源 f48d）：export thunk EA `0x10033121/0x10033446/0x10032A69`；
  实现 EA `0x10034D50/0x10034D90/0x10034DF0`（真实代码）。
