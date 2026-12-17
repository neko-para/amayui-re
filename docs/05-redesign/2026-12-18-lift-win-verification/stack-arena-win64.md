# stack-arena-win64 — win x64 W1–W12 验证报告（2026-12-18）

> 范围：`docs/05-redesign/2026-12-17-lift-verification/stack-arena.md` §1.4（W1–W12 协议、§1.4.4 fallback 局部映射）、
> `docs/05-redesign/2026-12-17-lift-module-design/05-stack-threads-tls.md` §3.3/§6.4/§8；
> 执行口径与硬约束见 `.tmp/lift-win-verify/context.md`。
> 本报告只记录**本机一次性探针**的读数；没有改产品实现、没有改 tracked 代码（除本文件）。
> 标签：`[已核·win64实测]` 本次真机编译/运行；`[已核·代码]` 本次读源码/反汇编；`[推断]` 由读数推出；`[待核]` 未核到。
> 日期：2026-12-18（Asia/Shanghai）。工作树：`E:\Projects\amayui-re`（main）。

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据 / 读数 |
|---|---|---|
| W1 | **通过** `[已核·win64实测]` | `VirtualAlloc2` + `MEM_ADDRESS_REQUIREMENTS.Alignment=4GB`：base=`0x25400000000`、`GetLastError=0`（MSVC 编译的同一 exe：`0x1FF00000000`）；候选 `VirtualAlloc` `0x100000000`/`0x200000000`/`0x300000000`/`0x400000000` 四个全部成功、err=0；页大小 4096、分配粒度 65536；提交一页读写成对；`VirtualQuery(base)=MEM_RESERVE`、页=`MEM_COMMIT/PAGE_READWRITE`；`(base&0xFFFFFFFF)==0`、`base+handle` 低 32 位=handle。日志 `.tmp/lift-win-verify/stack/logs/clangeha-W1.out`、`msvc-W1.out`。 |
| W2 | **通过** `[已核·win64实测]` | 设置/不设 `DeallocationStack` 两档各 19 checks / 0 fail：`sp=0x1F201800FA0`、局部 `0x1F201800FC4`，`low32(local)=0x1800FC4=handle`；entry 读到的 TEB `StackBase=top`、`StackLimit=usableLow`；setDealloc 档 `DeallocationStack=regionLow`，noDealloc 档保持原 OS 值；返回后 TEB 三段恢复为 `base=0x9A5ED00000 limit=0x9A5ECFB000 dealloc=0x9A5EC00000`。日志 `logs/clangeha-W2.out`。 |
| W3 | **通过** `[已核·win64实测]` | 静态：clang-cl 与 MSVC 两个对象里 6 个帧函数（`frame_4k`/`frame_8k_minus`/`frame_8k_plus`/`frame_16k`/`frame_256k`/`frame_1m`）都出现 `call __chkstk`（`logs/arena_clang_objdump.txt`、`arena_msvc_objdump.txt`、`arena_clang_dumpbin.txt`）；运行：6 个帧返回 2/4/6/8/10/12（=seed*2），caller canary 未变，SP 在 arena，TEB `top/usableLow` 正确，返回后恢复。日志 `logs/clangeha-W3.out`。 |
| W4 | **通过** `[已核·win64实测]` | 17 层 throw/catch：`caught=1234`、`cleanups=17`、`sp=0x23101800F90`、`deepest=0x23101800930` 均在 arena；VEH 第一机会 `code=0xE06D7363 flags=0x81`（= `EXCEPTION_SOFTWARE_ORIGINATE|NONCONTINUABLE`），**未出现** `0x8`（`EXCEPTION_STACK_INVALID`）；TEB 设置/恢复均断言。日志 `logs/clangeha-W4.out`、`clangeha-W4.err`。 |
| W5 | **通过** `[已核·win64实测]` | host shim（不 catch）夹在 guest 外层 catch 与 guest 回调之间：`caught=77`、`host_dtors=1`、`sp=0x23F01800F90` 在 arena。日志 `logs/clangeha-W5.out`。 |
| W6 | **通过**（附工具链条件） `[已核·win64实测]` | 主 exe（clang-cl **/EHa**）与 MSVC **/EHa** 均通过：`RaiseException` → `handled=1 handlerCode=0x12345678`（第一机会 `flags=0x80=EXCEPTION_SOFTWARE_ORIGINATE`）；AV → `handled=1 handlerCode=0xC0000005`（`flags=0x0`）；SP 在 arena、无 unhandled、无 `0x8`。**clang-cl /EHsc 构建的同一 W6 在 AV 子项未被 `__except` 捕获**（退出码 `0xC0000005`），见 §2.6 与 `logs/clangehsc-W6.out/.err`、`seh_min` 对照。 |
| W7 | **通过** `[已核·win64实测]` | 同栈 host 回调两方向：`hostCaught=1077`、`guestCaught=77`；回调 SP `0x1C401800F00`/`0x1C401800F20` 在 arena；TEB 断言通过。日志 `logs/clangeha-W7.out`。 |
| W8 | **通过** `[已核·win64实测]` | 4 个 OS 线程各自 arena 栈，**52 checks / 0 fail**。每线程 pre-switch TEB 在 OS 栈（如 `0x0000000100200000/..FD000`），切后 TEB 指向各自栈（如 `0x17001801000/0x17001001000/0x17001000000`）、`sp=0x17001800F80`，join 正常（exit 0），post==pre；每线程 `big=10 eh=1234/17 host=1077 guestOuter=77 hostDtors=1 seh=1/0x12345678`。日志 `logs/clangeha-W8.out`。 |
| W9 | **通过**（附 2 条平台行为记录） `[已核·win64实测]` | 独立子进程：①独立 `PAGE_GUARD` 页 → `code=0x80000001`、guard 位清除（protectAfter=`0x4`）、`MEM_COMMIT`；②仅预留未提交 + 256KiB 大帧 → `code=0xC0000005`，翻页后 `VirtualQuery` 仍 `MEM_RESERVE`（`0x2000`），**无自动 commit**；③`GetCurrentThreadStackLimits` 在 arena 上返回 `[DeallocationStack, StackBase]`（不是 OS 栈）；`SetThreadStackGuarantee(0)` 返回 `ok=1 prev=0`；`VirtualQuery(sp)=MEM_COMMIT/PAGE_READWRITE`。另记录：**紧贴 TEB StackLimit 下方的 PAGE_GUARD 页给出 `0xC00000FD`（STATUS_STACK_OVERFLOW）**而不是 `0x80000001`。日志 `logs/clangeha-W9.out`、`logs/clangeha-children/W9a.out`、`W9b.out`。 |
| W10 | **通过**（负面对照按预期） `[已核·win64实测]` | 每档独立进程（另加每档 `all` 组进程）：①只设 StackBase/Limit：big/SEH/EH/all 全通过；②再设 `DeallocationStack`：全通过；③完全不改 TEB：**big 通过**，SEH 未处理（exit `0x02345678`）、C++ EH 未处理（exit `0xE06D7363`），all 在 big 后于 SEH 终止。即本 build 上异常派发需要 TEB StackBase/Limit；**`DeallocationStack` 不是这三项测试的必要条件**（但 `GetCurrentThreadStackLimits` 会读它）。日志 `logs/clangeha-W10.out`（父）+ `logs/clangeha-children/W10-*.out/.err`。 |
| W11 | **通过**（按预期未捕获） `[已核·win64实测]` | 独立子进程：arena 内 throw、switch 外层 OS 栈 catch → 无 `CAUGHT_OUTER`，进程以退出码 **`0xE06D7363`**（3765269347）终止，stderr 第一机会 `VEH code=0xE06D7363 flags=0x81`；无超时。日志 `logs/clangeha-W11.out`、`logs/clangeha-children/W11.out/.err`。 |
| W12 | **通过**（记录项） `[已核·win64实测]` | arena 栈上：`GetCurrentThreadStackLimits` 返回 `lo=0x26801000000 hi=0x26801801000` = `[regionLow, StackBase]`，**不返回 OS 栈**（OS 对照为 `0xA7A7200000..0xA7A7300000`）；`CaptureStackBackTrace=3`、`RtlCaptureStackBackTrace=3`，其中 2 帧落在 `w12_capture_here`/`w12_marker1` 代码范围（marker 窗口 3 帧 / MSVC 2 帧）；`SetThreadStackGuarantee(0)` `ok=1 prev=0`；`VirtualQuery(sp)=MEM_COMMIT/PAGE_READWRITE`。日志 `logs/clangeha-W12.out`。 |

**一句话**：本机 Windows 11 build 26300 上，W1–W9 正向全部通过，W10 负面对照给出“TEB StackBase/Limit 必需、`DeallocationStack` 对 EH/SEH/大帧非必需但被栈界 API 读取”，W11 按预期不能跨手动切换传播；**没有任何一项需要据此宣布“整个方案不成立”或预设全量物化**（对照 `stack-arena.md` §1.4.4）。

### 0.1 两条会改设计假设的实测（先标注）

1. **`GetCurrentThreadStackLimits` 返回的是 TEB 派生的栈界，不是 OS 栈** `[已核·win64实测]`：Windows 11 26300.10251 上，arena 栈且 TEB 已改时它返回 `[TEB.DeallocationStack, TEB.StackBase]`；只改 StackBase/Limit 不设 DeallocationStack 时返回 `[旧 OS dealloc 低址, arena top]` 的混合界（W2 noDealloc）。这与 `stack-arena.md` §1.2.6 / 设计 §3.3.4 的“仍返回系统分配的 OS 栈”推断相反（至少在 build 26300 上）。详见 §2.9/§2.12。
2. **clang-cl 的 SEH 需要 `/EHa` 才捕获 AV** `[已核·win64实测]`：clang-cl 22.1.2 `/EHsc` 下 `__try/__except` 能捕获 `RaiseException` 但不能捕获空指针 AV（进程以 `0xC0000005` 终止）；`/EHa` 下两者都捕获。MSVC 14.51 的 `/EHsc` 与 `/EHa` 都能捕获（最小对照 `seh_min`）。主 W6 用 clang-cl `/EHa` 与 MSVC `/EHa` 均通过。详见 §2.6。

---

## 1. 环境与复现

### 1.1 机器与工具链（2026-12-18）

- **OS**：`cmd /c ver` → `Microsoft Windows [Version 10.0.26300.10251]`；探针 `RtlGetVersion` → `10.0.26300`（Windows 11 家庭版 中文版，x64）`[已核·win64实测]`。
- **CPU**：AMD Ryzen 7 7735H with Radeon Graphics，16 逻辑处理器 `[已核·win64实测]`。
- **页大小 / 分配粒度**：`GetSystemInfo` → `page_size=4096`、`allocation_granularity=65536`（`logs/clangeha-W1.out` 首行）`[已核·win64实测]`。
- **编译器**：
  - LLVM/clang **22.1.2**（`C:\Program Files\LLVM\bin\clang.exe` / `clang-cl.exe`；Target `x86_64-pc-windows-msvc`），`logs/build.log`。
  - MSVC **19.51.36256**（工具集 **14.51.36231**），经 `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat` 激活；`link.exe`/`ml64.exe` 也在同一环境。
- **工作目录**：所有探针源码、对象、exe、日志在 `.tmp/lift-win-verify/stack/`；**没有**改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、`AGENTS.md`、`CTX.md`、`saves/`、`dist/`、`links/`。

### 1.2 源码与构建

一次性源码（均在本 slice 目录）：

- `switch_x64.s`：win64 栈切换 stub（GNU 语法，clang 集成汇编）。`arena_call(new_sp, entry, arg)` 在旧栈保存 RBX/RBP/RSI/RDI/R12–R15 与 XMM6–XMM15（另留 200B 对齐 + 32B shadow），切到 `new_sp`，`sub rsp,32` 后 `call entry`，返回后恢复。**刻意不加 `.pdata`/unwind 元数据**（作为手动切换边界）。`read_rsp()` 返回调用点 SP。
- `arena_stack_test.cpp`：W1–W12 全部实验；`--case Wn` 运行一项，`--child ID` 运行隔离子进程。TEB 修改走 `TebGuard`（RAII）在返回/异常下恢复；设置 `SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX)`、`_set_abort_behavior(0, _WRITE_ABORT_MSG|_CALL_REPORTFAULT)`、`SetUnhandledExceptionFilter`（只写 stderr 后 `EXCEPTION_EXECUTE_HANDLER`，避免 WER 弹窗）；W4/W6/W10/W11 安装记录型 VEH（只做固定缓冲写 `stderr`，无分配）。
- `seh_min.cpp`：最小 SEH 对照（clang-cl/MSVC × /EHsc//EHa）。
- `build.cmd`、`run_cases.ps1`：构建与逐 case 运行脚本。

构建命令（`cmd /c build.cmd`，完整输出 `logs/build.log`）：

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
clang --target=x86_64-pc-windows-msvc -c switch_x64.s -o switch_x64.obj
clang-cl /nologo /std:c++17 /O2 /EHa  /W3 /c /Fo:arena_clang.obj arena_stack_test.cpp
clang-cl /nologo /std:c++17 /O2 /EHa  /Fe:arena_stack_test.exe arena_clang.obj switch_x64.obj
clang-cl /nologo /std:c++17 /O2 /EHsc /W3 /c /Fo:arena_clang_ehsc.obj arena_stack_test.cpp
clang-cl /nologo /std:c++17 /O2 /EHsc /Fe:arena_stack_test_clang_ehsc.exe arena_clang_ehsc.obj switch_x64.obj
cl /nologo /std:c++17 /O2 /EHa /W3 /c /Fo:arena_msvc.obj arena_stack_test.cpp
cl /nologo /std:c++17 /O2 /EHa /Fe:arena_stack_test_msvc.exe arena_msvc.obj switch_x64.obj
```

- 生成物：`arena_stack_test.exe`（clang-cl `/EHa`，主运行）、`arena_stack_test_clang_ehsc.exe`（`/EHsc` 对照）、`arena_stack_test_msvc.exe`（MSVC `/EHa`）。
- 静态确认：`llvm-objdump -dr --no-show-raw-insn arena_clang.obj` / `arena_msvc.obj`（`logs/arena_clang_objdump.txt`、`logs/arena_msvc_objdump.txt`）；`dumpbin /nologo /disasm arena_clang.obj` / `arena_msvc.obj`（`logs/arena_clang_dumpbin.txt`、`logs/arena_msvc_dumpbin.txt`）。
- 注：clang-cl 在**链接步**对 `/EHa`/`/EHsc` 打 `argument unused during compilation` 警告；编译步已生效（`seh_min` 对照证明 /EHsc vs /EHa 行为不同）。

### 1.3 运行方式

```powershell
cd E:\Projects\amayui-re\.tmp\lift-win-verify\stack
pwsh -NoProfile -File .\run_cases.ps1 -Exe arena_stack_test.exe      -Tag clangeha
pwsh -NoProfile -File .\run_cases.ps1 -Exe arena_stack_test_msvc.exe -Tag msvc
```

`run_cases.ps1` 对 W1–W12 各起一个独立进程：`arena_stack_test.exe --case Wn --logdir logs\<tag>-children`；父进程 stdout/stderr 落 `logs\<tag>-Wn.out/.err`，隔离子进程（W1/W9/W10/W11 内部）落 `logs\<tag>-children\<child>.out/.err`。两个工具链的 12 个 case 全部退出码 0（汇总 `logs/clangeha-summary.txt`、`logs/msvc-summary.txt`）。

> 判读说明：`arena_stack_test.exe` 的 “PASS” 含义是该项**正向断言通过**；W10/W11 中“按预期未处理”由父进程的断言（`caughtOutside=0`、退出码非 0、模式 2 的 handler 未执行）判定，再叠加子进程自身退出码。W10 的 `passes=9/12` 是预期结果，不是失败（mode 2 的 seh/eh/all 三个进程故意失败）。

---

## 2. 逐项结果

### 2.1 W1 — 4G 对齐 4GB arena

**实验/断言**（`--case W1`，父进程起 `W1a`/`W1b` 两个独立子进程）：

- 路径 A：`VirtualAlloc2(GetCurrentProcess(), nullptr, 4GiB, MEM_RESERVE, PAGE_NOACCESS, &param, 1)`，`MEM_ADDRESS_REQUIREMENTS.Alignment=4GiB`（不设 BaseAddress）。
- 路径 B：依次 `VirtualAlloc((void*)0x100000000/0x200000000/0x300000000/0x400000000, 4GiB, MEM_RESERVE, PAGE_NOACCESS)`；成功则提交 `base+0x10000000` 一页、写读、`VirtualQuery`、验证低 32 位，随后释放。
- 断言：`base != 0`、`(base & 0xFFFFFFFF)==0`、`VirtualQuery(base)` 为 `MEM_RESERVE`、页提交后 `MEM_COMMIT/PAGE_READWRITE`、`base+handle` 低 32 位 == `handle`。

**读数**（clang-cl 构建；`logs/clangeha-W1.out`；MSVC 构建 `logs/msvc-W1.out` 同形）：

```text
page_size=4096 allocation_granularity=65536 processors=16
os_version=10.0.26300
VirtualAlloc2 available=1
W1a VirtualAlloc2 alignment=4GB -> base=0x25400000000 err=0
VirtualQuery(base): state=0x2000 protect=0x0 regionSize=4294967296
commit page at 0x25410000000 -> 0000025410000000 err=0
VirtualQuery(page): state=0x1000 protect=0x4
W1b candidate=0x100000000 -> base=0x100000000 err=0
W1b candidate=0x200000000 -> base=0x200000000 err=0
W1b candidate=0x300000000 -> base=0x300000000 err=0
W1b candidate=0x400000000 -> base=0x400000000 err=0
W1b successes=4
CASE W1: PASS (checks=2 failures=0)
```

MSVC 构建对应读数：`VirtualAlloc2 base=0x1FF00000000 err=0`、四个候选同样全部成功。

**判定**：**通过** `[已核·win64实测]`。本机两条路径都能拿到 4G 对齐 4GB arena，且无明显基址/GetLastError 失败可记（所有 `err=0`）；`base` 每次随机、不能硬编码为 `0x100000000`（VirtualAlloc2 给出了 `0x25400000000`/`0x1FF00000000`）。

**与设计异同/失败影响**：对齐、低 32 位=handle、VirtualQuery 语义均符合 `stack-arena.md` §1.2.5；未触发 §1.4.4 的“W1 失败 ⇒ 地址空间/基址问题”。

### 2.2 W2 — 手动切 SP + host TEB（分设/不设 `DeallocationStack`）

**实验/断言**（`--case W2`）：arena（VA2）`base=0x1F200000000`；栈 `regionLow=0x1F201000000`、`usableLow=0x1F201001000`、`top=0x1F201801000`（8MiB 可用 + 4KiB 未提交 guard），预提交可用区。两档：`setDealloc`（写 `GS:[0x1478]=regionLow`）与 `noDealloc`（不写）。

entry 在 arena 上读：`read_rsp()`、volatile 局部地址、`NT_TIB.StackBase(+0x08)`/`StackLimit(+0x10)`、`GS:[0x1478]`。断言：SP/局部在 `[usableLow, top]`；TEB 与栈一致；`local low32 == handle`；返回后 TEB 三段恢复。

**读数**（`logs/clangeha-W2.out`）：

```text
arena: base=0x1F200000000 err=0 viaVA2=1
stack: regionLow=0x1F201000000 usableLow=0x1F201001000 top=0x1F201801000 size=8388608 guard=4096
setDealloc: sp=0x1F201800FA0 local=0x1F201800FC4 low32(local)=0x1800FC4 handle=0x1800FC4
            teb_before base=0x9A5ED00000 limit=0x9A5ECFB000 dealloc=0x9A5EC00000
            TEB during: base=top, limit=usableLow, dealloc=regionLow
            teb_after  base=0x9A5ED00000 limit=0x9A5ECFB000 dealloc=0x9A5EC00000 (restored)
noDealloc:  teb_dealloc unchanged (=0x9A5EC00000)
CASE W2: PASS (checks=19 failures=0)
```

**判定**：**通过** `[已核·win64实测]`（clang-cl 与 MSVC 均 19/0）。

**与设计异同/失败影响**：SP 切换、TEB `StackBase/StackLimit` 设置与恢复、`DeallocationStack` 可选设置均工作；未触发 §1.4.4 的切换/对齐/恢复类失败。**新增读数**：`GetCurrentThreadStackLimits` 在 setDealloc 档返回 `[regionLow, top]`（`0x1F201000000..0x1F201801000`），noDealloc 档返回 `[旧 OS dealloc, arena top]`（`0x9A5EC00000..0x1F201801000`）——即该 API 读 TEB 的 `DeallocationStack` 与 `StackBase`，见 §2.9/§2.12。

### 2.3 W3 — 大帧 / `__chkstk`（预提交栈）

**实验/断言**：

- 静态：6 个 `extern "C" __declspec(noinline)` 帧函数，帧大小 4096、`8K-256`、`8K+256`、16K、256K、1M；函数内用 runtime stride 循环触碰整个数组，防止编译器 SROA 把帧缩小（已实测：只写首尾元素的写法会被 clang 优化成 <200B 帧，见下方说明）。
- 动态：在 arena 预提交栈上依次调用 6 个函数，检查返回值、caller frame canary（8 个 volatile int）、SP、TEB。

**静态读数**（`logs/arena_clang_objdump.txt`、`logs/arena_msvc_objdump.txt`；映射脚本：取每条 `__chkstk` 重定位前最近的 `<func>:` 标签）：

| 构建 | 含 `call __chkstk` 的函数 |
|---|---|
| clang-cl 22.1.2 `/EHa /O2` | `frame_4k`、`frame_8k_minus`、`frame_8k_plus`、`frame_16k`、`frame_256k`、`frame_1m`（6/6） |
| MSVC 14.51 `/EHa /O2` | 同上 6/6 |

- `dumpbin /disasm` 对应看到 `call __chkstk`（`logs/arena_clang_dumpbin.txt`、`arena_msvc_dumpbin.txt`，各 6 处）。
- 说明：初版只对 `volatile unsigned char buf[N]` 的首尾赋值时，clang `/O2` 的 SROA 把数组缩到 8B，导致**没有** `__chkstk`；改为 runtime-index 循环后帧才真实保留（prologue `movl $0x1028/$0x1f28/$0x2130/$0x4030/$0x40030/$0x100030, %eax; call __chkstk; subq %rax,%rsp`）。这是探针自身的坑，记录在此以免误读。

**运行读数**（`logs/clangeha-W3.out`；TEB 设置 `base=top=0x1DE01801000 limit=usableLow=0x1DE01001000`）：

```text
stack low=0x1DE01001000 top=0x1DE01801000
TEB during: base=0x1DE01801000 limit=0x1DE01001000 ; before: base=0x7136540000 limit=0x713653C000 dealloc=0x7136440000
[PASS] big frames return correct values | r4k=2 r8m=4 r8p=6 r16k=8 r256k=10 r1m=12
[PASS] caller frame canary intact after big frames
[PASS] SP inside arena stack
[PASS] TEB stack bounds == arena stack
[PASS] TEB restored after return
CASE W3: PASS (checks=5 failures=0)
```

**判定**：**通过** `[已核·win64实测]`。256KiB/1MiB 帧在预提交 arena 栈上返回正确、无 AV、caller 帧未被破坏；`8K-256`/`8K+256` 两侧都发 `__chkstk`。

**与设计异同/失败影响**：`__chkstk` 在预提交 arena 栈上工作正常，未触发 §1.4.4 的“仅 W3 失败 ⇒ 大帧/栈探测策略”子映射。附带读数为设计 §3.4 提供一个修正点：**本机两套工具链对约 4KiB 帧也发 `__chkstk`**（`frame_4k` 实际帧 0x1018/0x1028），文档所述“x64 8KiB 阈值”不是这里观察到的硬分界；不影响“预提交 + 正确 StackLimit”方案（本机实测均通过）。

### 2.4 W4 — 17 层 C++ throw/catch + RAII

**实验/断言**（`--case W4`）：arena 栈（TEB 设置）上 `throw_17(16)`：17 个 frame（depth 16..0），每层一个 `Cleanup` 析构计数，depth 0 `throw 1234`，entry 内 `catch(int)`。断言 catch 值、析构数、SP/最深 SP、TEB、恢复；VEH 记录异常标志。

**读数**（`logs/clangeha-W4.out`、`clangeha-W4.err`）：

```text
TEB during: base=0x23101801000 limit=0x23101001000
[PASS] throw/catch across 17 layers | caught=1234 cleanups=17 sp=0x23101800F90 deepest=0x23101800930
[PASS] 17 RAII destructors ran
[PASS] SP and deepest SP inside arena
[PASS] TEB stack bounds == arena stack
[PASS] TEB restored after return
CASE W4: PASS (checks=5 failures=0)
--- stderr ---
VEH code=0xE06D7363 flags=0x81 addr=0x7FF84DAB56CA
```

`0x81` = `EXCEPTION_NONCONTINUABLE(0x1) | EXCEPTION_SOFTWARE_ORIGINATE(0x80)`（`EXCEPTION_SOFTWARE_ORIGINATE` 见 Windows SDK 10.0.26100.0 `winnt.h`）；**没有 `0x8`（`EXCEPTION_STACK_INVALID`）**。MSVC 构建同读数（`logs/msvc-W4.out/.err`）。

**判定**：**通过** `[已核·win64实测]`。

**与设计异同/失败影响**：同栈 C++ EH 在 arena 帧上正常派发/展开；未触发 §1.4.4 的“仅 W4/W5 失败”子映射。异常是否被派发器拒绝以“handler 是否被调用 + handler 码”判断；本次 handler 被调用且析构数正确。

### 2.5 W5 — host shim 帧（不 catch）夹在 guest catch 与回调之间

**实验/断言**：entry（guest，arena）外层 `try`；中间 `host_shim_no_catch`（标记 noinline，含带析构计数 `HostFrame`，不 catch）；回调 `guest_cb_throw_77_nosp` 抛 77。断言 guest 外层捕获 77、host 帧析构计数=1、SP 在 arena、TEB 设置/恢复。

**读数**（`logs/clangeha-W5.out`）：

```text
[PASS] guest outer catch caught callback throw | caught=77 host_dtors=1 sp=0x23F01800F90
[PASS] host shim frame unwound (destructor ran)
[PASS] SP inside arena stack
[PASS] TEB stack bounds == arena stack
[PASS] TEB restored after return
CASE W5: PASS (checks=5 failures=0)
```

**判定**：**通过** `[已核·win64实测]`（clang-cl 与 MSVC 相同）。

**与设计异同/失败影响**：同栈 host shim 帧可正常展开、不吞异常；未触发 §1.4.4 的 W5 子映射。

### 2.6 W6 — arena 栈上 SEH（`RaiseException` + AV）

**实验/断言**（`--case W6`）：arena 栈上 `__try { RaiseException(0x12345678,0,...) } __except(filter 记录 code/flags) {...}`，再 `__try { *(volatile int*)0 = 1; } __except(...)`。记录 handler code、filter 看到的 `ExceptionRecord->ExceptionFlags`、SP、TEB；VEH 记录第一机会异常。断言：两个 handler 均执行、handler code 匹配、无 `0x8`、TEB 正确、返回后恢复。

**读数**（clang-cl `/EHa` 主 exe：`logs/clangeha-W6.out/.err`；MSVC `/EHa` 同：`logs/msvc-W6.out/.err`）：

```text
[PASS] SEH RaiseException handled (code ok, no EXCEPTION_STACK_INVALID) | raiseHandled=1 raiseCode=0x12345678 raiseHandlerCode=0x12345678 raiseFlags=0x80
[PASS] SEH AV handled (code ok, no EXCEPTION_STACK_INVALID) | avHandled=1 avCode=0xC0000005 avHandlerCode=0xC0000005 avFlags=0x0
[PASS] SP inside arena stack
[PASS] TEB stack bounds == arena stack
[PASS] TEB restored after return
CASE W6: PASS (checks=5 failures=0)
--- stderr ---
VEH code=0x12345678 flags=0x80 addr=0x7FF84DAB56CA
VEH code=0xC0000005 flags=0x0 addr=0x7FF6ED7816A1
```

- `raiseFlags=0x80` = `EXCEPTION_SOFTWARE_ORIGINATE`（`RaiseException` 的 `dwExceptionFlags=0` 被系统加上软件来源标志）；AV 的 `flags=0`。两者都没有 `0x8`。
- **clang-cl `/EHsc` 的限制**（独立对照）：用 `arena_stack_test_clang_ehsc.exe --case W6` 运行 → 退出码 `-1073741819`（`0xC0000005`，AV 未被 `__except` 捕获），stderr 只有两条 VEH（`logs/clangehsc-W6.out/.err`）。最小对照 `seh_min.cpp`（`logs/seh_eh_variants.txt`）：

```text
--- seh_min_clang_ehsc ---  raise h=1 code=0x12345678 flags=0x80  (随后 AV 未捕获, exit=-1073741819)
--- seh_min_clang_eha  ---  raise h=1 ...; av h=1 code=0xC0000005 flags=0x0; exit=0
--- seh_min_msvc_ehsc  ---  raise h=1 ...; av h=1 code=0xC0000005 flags=0x0; exit=0
--- seh_min_msvc_eha   ---  raise h=1 ...; av h=1 code=0xC0000005 flags=0x0; exit=0
```

**判定**：**通过（条件：对含 `__try/__except` 且要捕获硬件异常（AV/guard）的 TU，clang-cl 必须用 `/EHa`；或改用 MSVC `/EHa`）** `[已核·win64实测]`。主 W6 用 clang-cl `/EHa` 与 MSVC `/EHa` 均通过。

**与设计异同/失败影响**：arena 栈上的非 C++ SEH（含 AV）可以工作，未触发 §1.4.4 的 W6 子映射。是否“clang-cl SEH 支持不足”取决于编译开关：`/EHsc` 不足、`/EHa` 足够；这条应写进构建/12 的编译参数合同（与 Stage 0 的 TU 级 host EH 开关分开处理，`[推断]` 不能把“生成 TU 关闭 host EH”外推到 runtime/shim TU）。

### 2.7 W7 — 同栈 host 回调两方向 catch

**实验/断言**：arena 栈上：①`host_catch_call(guest_cb_throw_1077)`（回调画 `throw 1077`，host `catch(int)` 返回 1077）；②`host_plain_call(guest_cb_throw_77)` 由 guest 外层 `catch` 得 77。回调内记录 SP。

**读数**（`logs/clangeha-W7.out`）：

```text
[PASS] callback throw caught by host frame | hostCaught=1077 guestCaught=77 cbSp1=0x1C401800F00 cbSp2=0x1C401800F20
[PASS] callback throw not caught by host caught by guest
[PASS] callback SP and entry SP inside arena
[PASS] TEB stack bounds == arena stack
[PASS] TEB restored after return
CASE W7: PASS (checks=5 failures=0)
```

**判定**：**通过** `[已核·win64实测]`。**与设计异同**：同栈 host→guest→host 两方向 catch 都工作，SP 在 arena；未触发 §1.4.4 W7 子映射。

### 2.8 W8 — 4 个 OS 线程，各自 arena 栈

**实验/断言**（`--case W8`）：arena 内 4 个独立栈区（`0x01000000 + i*0x01000000` 偏移，各 8MiB 可用 + 4KiB 未提交 guard）；`CreateThread` 入口先记录 pre-switch TEB（应在 OS 栈），再用 `TebGuard` 设本线程 TEB（StackBase/Limit/DeallocationStack）并 `arena_call` 切入；arena 上做 256KiB 大帧、17 层 EH、host 回调两方向（W5/W7 核心）、SEH `RaiseException`；返回 OS 栈后记录 post TEB、断言恢复；主线程 `WaitForSingleObject` + `GetExitCodeThread` + `CloseHandle`。

**读数**（`logs/clangeha-W8.out`，52 checks / 0 fail；MSVC 相同）：

```text
idx=0 pre[base=0x0000000100200000 limit=0x00000001001FD000 dealloc=0x0000000100100000]
     post[base=0x0000000100200000 limit=0x00000001001FD000 dealloc=0x0000000100100000]
     tebIn[base=0x17001801000 limit=0x17001001000 dealloc=0x17001000000]
     sp=0x17001800F80 big=10 eh=1234/17 host=1077 guestOuter=77 hostDtors=1 seh=1/0x12345678
[PASS] pre-switch TEB points at OS stack (outside arena)
[PASS] TEB restored after thread returns to OS stack
[PASS] SP inside this thread's arena stack
[PASS] TEB fields inside arena match this thread's stack
[PASS] thread big frame 256KiB correct
[PASS] thread C++ EH 17 layers correct
[PASS] thread host callback catch correct
[PASS] thread W5 host shim frame unwound/guest catch
[PASS] thread callback SP inside arena
[PASS] thread SEH RaiseException handled
... (idx=1..3 同样通过；每个线程的 arena 栈顶部在 0x17101801000/0x17201801000/0x17301801000，互不重叠) ...
CASE W8: PASS (checks=52 failures=0)
```

- 线程创建前/切前 TEB 指向 OS 栈（各线程 `base` ≈ `0x00000001_00200000` 等，在 arena 外）；切后 TEB 指向各自 arena 栈且 dealloc=regionLow；join 均 `WAIT_OBJECT_0`、exit=0；post==pre。

**判定**：**通过** `[已核·win64实测]`。**与设计异同**：每线程独立的栈/TEB 与线程入口 wrapper 可行；未触发 §1.4.4 的 W8 子映射。

### 2.9 W9 — guard / 溢出 / 自动增长（独立子进程）

**实验/断言**（`--case W9`，父进程起 `W9a`/`W9b` 两个独立子进程，另做 ③ 的记录）：

- **W9a/A**：独立提交一页 `PAGE_READWRITE|PAGE_GUARD`（不在栈底，也不紧邻 TEB StackLimit），在 arena 栈上 SEH 访问它，断言 guard 位清除与异常码。
- **W9a/B**：把 `PAGE_GUARD` 页放在栈底，且 TEB `StackLimit=usableLow` 紧邻其上（模拟 stack guard）。记录异常码（**附加观察**）。
- **W9b**：arena 内只预留不提交（只提交顶部 128KiB），TEB `StackLimit=committedLow`，在 arena 栈上跑 256KiB 帧（触发 `__chkstk` 探测），SEH 捕获异常后 `VirtualQuery(committedLow-4096)`。断言未自动 commit。
- **W9c**：分别在 OS 栈与 arena 栈调 `GetCurrentThreadStackLimits`、`SetThreadStackGuarantee(0)`，记录返回值与 `VirtualQuery`；`SetThreadStackGuarantee` 前把 `LastError` 置成 `0xABCD1234` 以观察是否清错。
- child 里**不安装 VEH**；SEH filter 只写静态结构字段（不分配）；handler 返回后才 `VirtualQuery`/打印（`[已核·代码]`）。

**读数**（`logs/clangeha-W9.out` 与 `logs/clangeha-children/W9a.out`、`W9b.out`；MSVC 同）：

```text
W9a/A: standaloneGuard=0x1FF02000000 stack[low=0x1FF01001000 top=0x1FF01101000] guardProtectOk=1 oldProt=0x4
W9a/A: handled=1 code=0x80000001 flags=0x0 handlerCode=0x80000001 protectAfter=0x4 stateAfter=0x1000 sp=0x1FF01100F70
W9a/A: PASS (expect STATUS_GUARD_PAGE_VIOLATION 0x80000001, guard bit cleared)
W9a/B: stackGuard=0x1FF03000000 usableLow=0x1FF03001000 top=0x1FF03101000
W9a/B: handled=1 code=0xC00000FD flags=0x0 handlerCode=0xC00000FD protectAfter=0x4 stateAfter=0x1000 sp=0x1FF03100F70
W9a/B: codeIsGuardPageViolation=0 codeIsStackOverflow=1 guardBitCleared=1
W9a/B: PASS (record-only ...)
W9b: regionLow=0x1B501000000 committedLow=0x1B501020000 top=0x1B501040000 commit=131072
W9b: handled=1 code=0xC0000005 flags=0x0 bigResult=0 probeStateAfter=0x2000 probeProtectAfter=0x0 probeRegionSize=4096 sp=0x1B50103FF70
W9b: codeIsAV=1 probeStillReserve=1
W9b: PASS
W9c OS-stack:     stackLimits lo=0x6A45C00000 hi=0x6A45D00000 ; SetThreadStackGuarantee(req0) ok=1 prev=0 err=2882343476
W9c arena-stack:  stackLimits lo=0x17101000000 hi=0x17101801000 ; SetThreadStackGuarantee(req0) ok=1 prev=0 err=2882343476 ;
                  sp=0x17101800F50 ; VirtualQuery state=0x1000 protect=0x4 ; TEB base=0x17101801000 limit=0x17101001000
W9c stackLimitsReturnedOS=0 stackLimitsReturnedArenaUsable=0 stackLimitsReturnedDeallocTop=1
[PASS] W9a guard-page child passed
[PASS] W9b uncommitted-stack child passed
CASE W9: PASS (checks=4 failures=0)
```

（`probeStateAfter=0x2000` 即 `MEM_RESERVE`；`stateAfter/state=0x1000` 即 `MEM_COMMIT`；`protectAfter=0x4` 即 `PAGE_READWRITE`。）

**判定**：**通过** `[已核·win64实测]`（两项必测 + ③ 记录均符合；`0xC00000FD` 是附加平台行为记录，不是必测失败）。

**与设计异同/失败影响**：

- ① 独立 `PAGE_GUARD` 页按文档给出 `STATUS_GUARD_PAGE_VIOLATION (0x80000001)`，且系统清除 guard 位（`protectAfter=0x4`）。
- **新发现**：若 `PAGE_GUARD` 页恰好是 TEB `StackLimit` 正下方一页（栈底 guard），本机得到 `STATUS_STACK_OVERFLOW (0xC00000FD)` 且 guard 位也清除——不是 `0x80000001`。设计 §3.2 明确**不使用 `PAGE_GUARD`**（用 `PAGE_NOACCESS`/未提交 guard），所以这仅是“若改用 PAGE_GUARD 需注意”的记录，不是当前方案阻断。
- ② 仅预留未提交 + 大帧 → AV（`0xC0000005`），`VirtualQuery` 确认页仍 `MEM_RESERVE`（`0x2000`）、Protect=0；**没有自动 commit**。与设计“预提交 + 不依赖 OS 自动增长”一致。
- ③ `SetThreadStackGuarantee(0)` 在 arena 栈上返回 `ok=1 prev=0`，且**不清除已有的 LastError**（保持 `2882343476=0xABCD1234`）——记录，不作语义外推。
- **`GetCurrentThreadStackLimits` 在 arena 上返回 `[DeallocationStack, StackBase]`**（此处 `0x29401000000..0x29401801000`），不是 OS 栈；在 OS 上才返回 `[0xA35E8E0000, 0xA35E9E0000]`。与 §2.12 一致。
- 未触发 §1.4.4 的“仅 W9 失败 ⇒ 预提交 + fatal”子映射。

### 2.10 W10 — TEB 依赖负面对照（每档独立进程）

**实验/设计**：3 档 × 3 个单测 + 3 个 `all` 组，共 12 个独立子进程（同一档的设置代码相同）：

- 档 0：只设 `StackBase=top`、`StackLimit=usableLow`（不碰 `DeallocationStack`）。
- 档 1：再设 `GS:[0x1478]=regionLow`。
- 档 2：完全不改 TEB（只切 SP）。
- 单测：`big`（256KiB 帧）、`seh`（`RaiseException(0x12345678)` + `__except`）、`eh`（17 层 throw/catch）。
- `all`：同一进程内按 big → seh → eh 顺序跑完整组（`[设计选择]` 单测拆分是为了避免前一项崩溃遮蔽后一项；`all` 组用于满足“同一组”的字面口径）。

**读数**（`logs/clangeha-W10.out`；MSVC 同型，`logs/msvc-W10.out`）：

| 档 | big | seh | eh | all（big→seh→eh） |
|---|---|---|---|---|
| 0（只 StackBase/Limit） | PASS（result=10, sp in arena） | PASS（handled=1, 0x12345678, flags=0x80） | PASS（caught=1234, cleanups=17） | PASS（三子项全 PASS，exit 0） |
| 1（+ DeallocationStack） | PASS | PASS | PASS | PASS（exit 0） |
| 2（完全不改 TEB） | **PASS**（result=10；teb 仍是 OS 栈） | **FAIL**：handler 未执行，进程 exit=`0x02345678`（36984440） | **FAIL**：handler 未执行，进程 exit=`0xE06D7363`（3765269347） | big PASS 后于 seh 终止（exit=`0x02345678`），eh 未执行 |

- 档 2 子进程 stderr 第一机会只有 `VEH code=0x12345678 flags=0x80` / `VEH code=0xE06D7363 flags=0x81`；没有 handler 输出。该失败形态是“异常未被派发到 handler，进程以异常码终止”；**没有**在异常记录中直接观察到 `0x8`（handler 没被调到，VEH 第一机会也不带 `0x8`），所以只能报形态，不能谎称观察到了 `EH_STACK_INVALID` 标志 `[已核·win64实测]/[待核]`。
- 档 0/1 的 TEB 读数（例如档 0 的 `teb[base=top limit=usableLow dealloc=0x000000CDB6650000]`）显示 `DeallocationStack` 保持旧 OS 值；档 1 则为 arena regionLow。

**判定**：**通过（负面对照符合预期：档 0/1 通过，档 2 的 SEH/EH 失败；big 帧在档 2 仍通过，如实记录，不假设需要 TEB）** `[已核·win64实测]`。

**与设计异同/失败影响**：

- 本 build 上异常派发（C++ EH 与 SEH）依赖 `StackBase/Limit`：档 2（完全不变）handler 不执行；档 0 只设这两个字段就足够（档 1 加 `DeallocationStack` 后结果相同）。
- `DeallocationStack` 对这三项测试**不是必需**；但 `GetCurrentThreadStackLimits` 读它（§2.9/§2.12），且它是未公开字段（设计 §3.3.3）；建议仍按设计设置/恢复，并保留版本 gate `[推断]`。
- 大帧不依赖改 TEB（档 2 big 通过）——不要据此说 TEB 对 `__chkstk` 无意义（只说明本机 setup 下 `__chkstk` 探查没有越出已提交区/未触发 StackLimit 分支）；也不能外推到 OS 栈地址高于/低于 arena 的其他进程布局 `[推断]/[待核]`。
- 对应 §1.4.4 的 W10 行：字段合同结论为“StackBase/Limit 必需；DeallocationStack 在本 build 对 EH/SEH/大帧非必需，但对 `GetCurrentThreadStackLimits` 有影响”。

### 2.11 W11 — 跨手动栈切换的异常负面对照

**实验/断言**（`--case W11`，父进程起 `W11` 子进程）：arena 栈（TEB 设置）上 `throw 42`；`try/catch(int)` 位于 `arena_call` 外层的 OS 栈。断言按预期：无 `CAUGHT_OUTER`、进程非 0 退出、不超时。

**读数**（`logs/clangeha-W11.out`；子进程 `logs/clangeha-children/W11.out/.err`；MSVC 同）：

```text
--- child W11: spawnOk=1 exit=0xE06D7363 (3765269347) timedOut=0 ---
stdout:
W11: about to throw inside arena, catch outside switch; teb_before base=0x0000000D89FF0000 limit=0x0000000D89FEC000 dealloc=0x0000000D89EF0000
stderr:
VEH code=0xE06D7363 flags=0x81 addr=0x7FF84DAB56CA
W11: caughtOutside=0 exit=0xE06D7363 timedOut=0
[PASS] W11 child ended within timeout
[PASS] W11 expected: throw inside arena NOT caught outside switch
[PASS] W11 expected: process terminated (nonzero exit)
CASE W11: PASS (checks=3 failures=0)
```

- 没有 `AFTER_SWITCH caught=42` / `CAUGHT_OUTER`；进程以异常码 `0xE06D7363` 终止（本 harness 设了 `SetErrorMode` + UEF，未观察到 WER 弹窗；未观察到我们的 UEF 日志行，终止仍由系统异常路径完成）。`0x81` = `NONCONTINUABLE | SOFTWARE_ORIGINATE`。

**判定**：**通过（按预期未捕获）** `[已核·win64实测]`。**与设计异同/失败影响**：与 macOS 的 `exit 134` 结论同向，win64 上标准 unwinder 也不能跨过手动栈切换 stub 恢复旧 RSP；这是架构边界，不是“物化”能替代的，支持设计“异常在 arena 内处理或显式桥”的约束（对应 §1.4.4 的 W11 行）。

### 2.12 W12 — host API / 回溯（arena 栈上）

**实验/断言**（`--case W12`）：先在 OS 栈记录对照，再在 arena 栈（TEB 设置）调用 `GetCurrentThreadStackLimits`、`SetThreadStackGuarantee(0)`、`VirtualQuery(sp)`、`CaptureStackBackTrace`、`RtlCaptureStackBackTrace`（`GetProcAddress(ntdll,"RtlCaptureStackBackTrace")`），并经过 `w12_marker1 → w12_capture_here` 两层标记函数以检验是否能枚举 arena 帧。

**读数**（`logs/clangeha-W12.out`；MSVC 同）：

```text
W12 OS-stack:     stackLimits lo=0xA7A7200000 hi=0xA7A7300000 ;
                  SetThreadStackGuarantee(0) ok=1 prev=0 err=2882343476 ; sp=0xA7A72FE580 ;
                  mbi(state=0x1000 MEM_COMMIT protect=0x4 PAGE_READWRITE) ; CaptureStackBackTrace=5
W12 arena-stack:  stackLimits lo=0x26801000000 hi=0x26801801000 ;
                  SetThreadStackGuarantee(0) ok=1 prev=0 err=2882343476 ; sp=0x26801800F60 ;
                  mbi(state=0x1000 protect=0x4 regionSize=4096) ;
                  CaptureStackBackTrace=3 ; RtlCaptureStackBackTrace=3 ;
                  marker1=0x7FF6ED781E30 capture=0x7FF6ED781E40 markerFrames=3 captureFrames=2 ;
                  TEB base=0x26801801000 limit=0x26801001000
W12 stackLimitsReturnedOS=0 stackLimitsReturnedArenaUsable=0 stackLimitsReturnedDeallocTop=1
```

**判定**：**通过（记录项）** `[已核·win64实测]`：

- `GetCurrentThreadStackLimits` 在 arena 上**不返回 OS 栈**，返回 `[TEB.DeallocationStack, TEB.StackBase]`（此处 `regionLow..top`）；W2 noDealloc 进一步说明“只改 StackBase/Limit 时返回混合界”。这说明本 build 的实现读 TEB 字段（`[已核·win64实测]`；`[推断]` 具体实现路径为读取 TEB，与 W2 混合界一致）。
- `CaptureStackBackTrace` 与 `RtlCaptureStackBackTrace` 都返回 3 帧，能枚举 arena 栈上的调用帧（2 帧落在 `w12_capture_here` 范围，marker 窗口 3 帧/ MSVC 2 帧）；帧数少于 OS 栈的 5–6 帧，在 `arena_call`（无 unwind 信息）边界处截断 `[推断]`。
- `SetThreadStackGuarantee(0)` 成功（`prev=0`）且未改 LastError；`VirtualQuery(sp)` 为 `MEM_COMMIT/PAGE_READWRITE`。
- **与设计异同**：设计 §3.3.4 写“host 该 API 返回系统栈边界（`stack-arena.md` §1.2.6），不能透传”——本机实测该前提不成立（至少 build 26300）：宿主 API 会随 TEB 返回 arena 界。对方案的影响是：guest 可见 shim 更不能透传（D2 已定），而宿主库若用该 API 做“当前 SP 是否在系统栈内”的检查，会在 arena 期间看到 arena 界（不是误判到 OS 栈），需要另行核对是否有库依赖它做安全判断（§3）。

### 2.13 对设计的影响（不改正文）

1. `[已核·win64实测]` **`GetCurrentThreadStackLimits` 不是 OS 栈读数**（build 26300）：arena/TEB 已设时返回 `[DeallocationStack, StackBase]`。建议后续设计文档修订 §3.3.4/`stack-arena.md` §1.2.6 的“仍返回 OS 栈”措辞；shim 语义仍按 D2 自己实现（返回 guest 栈界），宿主库调用点要按 W12 重新评估。
2. `[已核·win64实测]` **TEB `StackBase/StackLimit` 是异常派发的必要条件**（W10 档 2 的 SEH/C++ EH 未处理）；`DeallocationStack` 在本 build 对这三项非必需，但被栈界 API 读取，建议保留设置/恢复（设计 §3.3.3 的三字段合同不必改，仅去掉“对 EH 必须”的隐含推断）。未公开偏移 `0x1478` 的版本差异仍 `[待核]`。
3. `[已核·win64实测]` **clang-cl 含 `__try/__except` 且需捕获 AV 的 TU 必须 `/EHa`**；`/EHsc` 下只捕获 `RaiseException`，AV 会未处理（`seh_min` 对照）。MSVC 14.51 的 `/EHsc` 与 `/EHa` 都能捕获。构建/12 的编译参数合同应按 TU 写明（runtime/shim TU；不要与 A30 的 Stage 0 生成 TU 关闭 host EH 混为一谈）。
4. `[已核·win64实测]` **`PAGE_GUARD` 紧贴 TEB `StackLimit` 时是 `STATUS_STACK_OVERFLOW`（0xC00000FD），不是 `0x80000001`**；独立 `PAGE_GUARD` 页才是 `0x80000001`。设计选择 NOACCESS/未提交 guard，W9b 证实是 AV 且不自动 commit；若将来改用 `PAGE_GUARD`，要按 0xC00000FD 处理。
5. `[已核·win64实测]` 两工具链对约 4KiB 帧也发 `__chkstk`（6/6 函数都有 call）；“x64 8KiB 阈值”在本机不是硬编码分界。W3 在预提交栈上通过，未影响方案。
6. `[已核·win64实测]` W1–W9 正向通过、W10 负面对照按预期、W11 按预期不跨切换、W12 记录项；**没有证据要求降低到 OS 栈/全量物化**，也没有触发 §1.4.4 的任何 fallback 子映射。此结论仅限本机 build 26300.10251、这两套编译器；不向其他 Windows 版本外推 `[待核]`。

---

## 3. 未验证 / 阻塞 / 需要别端或实现后验证

1. **未做（本 slice 明示不做）**：W13–W17（PTD/FLS/线程隔离/WinMM 切换/主线程 `__mtinit` 等）由其他 slice 负责；P0-2/P0-4 不做；32 位 guest 代码未运行（宿主 x64，无 32 位进程/wine）；没有改任何产品代码、没有构建 `apps/emulator-lift` 或 `apps/age-engine`（本 slice 没有新产品可运行）。
2. **Windows 版本差异**：只在 Windows 11 build 26300.10251 测过；`DeallocationStack` 偏移 `0x1478`、`GetCurrentThreadStackLimits` 读 TEB 的行为、`PAGE_GUARD` 与 `StackLimit` 的关系在其他 build/更新上是否一致 `[待核]`；需要时加版本 gate（设计 §8.1 U1/U4）。
3. **EH_STACK_INVALID 的直接观测**：W4/W6 通过 VEH 第一机会 flags 看到无 `0x8`；W10 档 2 的 handler 根本没被调用，第一机会也没有 `0x8`，因此“派发器拒绝时是否置 `EXCEPTION_STACK_INVALID`（0x8）”未直接读到 `[待核]`。若需要，可在调试器或自定义 dispatcher 捕获第二机会/失败路径的 ExceptionRecord；不影响本报告对“handler 未执行、进程以异常码终止”的结论。
4. **动态 alloca/VLA、`longjmp`、真实深递归溢出后的恢复、异步 host 回调/APC、调试器栈回溯（WinDbg/cdb）、完整 4GiB 用满、`RtlCreateUserStack`/fiber 对照、跨进程/跨线程栈切换**：本 slice 未测，按 `stack-arena.md` §2 继续 `[待核]`。
5. **宿主库依赖**：哪些宿主库在 arena 栈上会调用 `GetCurrentThreadStackLimits`（现在会看到 arena/TEB 界）或 `SetThreadStackGuarantee`，需要在实现后按真实 shim/运行时路径核对（W12 只给了 API 读数，未审计全部宿主库；`[推断]` 需新 lift 或实现后验证）。
6. **clang-cl SEH 的更多形态**：本次只验证了 `/EHa` 下 `__try/__except`（RaiseException + AV）与 C++ EH 同 TU；`/EHa` 下 `catch(...)` 捕获 SEH、SEH 与 C++ 异常交互、filter 内再异常等未测 `[待核]`（W6 的“AV+RaiseException”已覆盖最小集）。
7. **big frame 与 TEB 的进一步关系**：W10 档 2 big 通过；若 OS 栈地址与 arena 相对位置不同（例如 arena 低于 OS stack Limit），`__chkstk` 是否会更广泛探测/触发失败，`[待核]`；本机现有布局（arena 远高于 OS 栈）已记录。
8. **`SetThreadStackGuarantee` 的语义**：只记录了 `req=0` 的返回值/LastError；非零请求、超过可用栈、对 arena 是否产生任何内部影响未测；按 design §3.3.4 仅作记录 `[待核]`。

---

## 4. 边界与未做

- **只新增本报告**（`docs/05-redesign/2026-12-18-lift-win-verification/stack-arena-win64.md`）；没有改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、`docs/**` 其它文件、`AGENTS.md`/`CTX.md`；没有 `git add`/`commit`/改分支/动 `E:\Projects\amayui-re-dev`。
- **没有**构建产品、跑 `pnpm test`/`pnpm verify`/全量 `ctest`、启动游戏、动 `saves/`/`dist/`/`links/`、改注册表/系统全局设置；只在自己的子进程内做 `VirtualAlloc`/`VirtualProtect`/TEB 设置并在进程退出前恢复（探针内部 `TebGuard`；OS 进程退出会回收 arena）。
- 一次性源码/对象/exe/日志全部在 `.tmp/lift-win-verify/stack/`：
  - 源码：`arena_stack_test.cpp`、`switch_x64.s`、`seh_min.cpp`、`build.cmd`、`run_cases.ps1`；
  - 构建：`arena_stack_test.exe`（clang-cl `/EHa`）、`arena_stack_test_clang_ehsc.exe`（`/EHsc` 对照）、`arena_stack_test_msvc.exe`（MSVC `/EHa`）、`arena_clang.obj`、`arena_clang_ehsc.obj`、`arena_msvc.obj`、`switch_x64.obj`、`seh_min_*.exe`；
  - 日志：`logs/build.log`、`logs/clangeha-W1..W12.out/.err`、`logs/msvc-W1..W12.out/.err`、`logs/clangeha-children/*`、`logs/msvc-children/*`、`logs/arena_clang_objdump.txt`、`logs/arena_msvc_objdump.txt`、`logs/arena_clang_dumpbin.txt`、`logs/arena_msvc_dumpbin.txt`、`logs/clangehsc-W6.out/.err`、`logs/seh_eh_variants.txt`、`logs/clangeha-summary.txt`、`logs/msvc-summary.txt`、`logs/seh_min_build.log`。
- 参考文件：`context.md`、`stack-arena.md`（§1.2/§1.4/§1.4.4）、`05-stack-threads-tls.md`（§1.3/§2.6/§3.2/§3.3/§3.4/§6.4/§8.1）、`summary.md` §4/§5、`decisions.md`；未引用或复写其未读数结论。
- 开始时与结束时 `git status --porcelain`：本 slice 开始时无 tracked 改动；**收尾时**输出为
  `?? docs/05-redesign/2026-12-18-lift-win-verification/` 与 `?? vc140.pdb`。该目录里还有并发 slice 的
  `loader-win64.md`、`memory-arena-win64.md`，**不是本 slice 写入**；本 slice 只新增 `stack-arena-win64.md`。
  没有本 slice 修改的 tracked 文件。
- 根目录的 `vc140.pdb`（167,936 B，创建 2026-12-18 0:38:42、最后写入 0:42:22）是**并发 slice 的 MSVC 调试库产物**
  （本 slice 所有 `cl`/`link` 均在 `.tmp/lift-win-verify/stack/` 下运行，且当前没有本 slice 的 `cl`/`link` 进程；
  `.tmp/lift-win-verify/fault/` 下也可见同类 `vc140.pdb`）。本 slice **未创建、未修改、未删除**它；按硬约束不触碰别人的文件。
  本 slice 的 MSVC 构建对象/日志均写入 `.tmp/lift-win-verify/stack/`。
