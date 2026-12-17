# fault-bridge-win64 — win x64 验证报告（2026-12-18）

> 范围：07-fault-bridge 的 **P0-2（win64 arena 栈 VEH/SEH 安全转移）** 与 **P0-4（translator/SEH4 搜索顺序）** 最小实验。
> 全部是 `.tmp` 下的一次性原型/探针；没有改产品实现、没有改 `apps/**`、没有 commit。
> 标签：`[已核·win64实测]` = 本次本机运行；`[已核·本机文档/代码]` = 本机工具链源码/文档/代码；`[推断]` = 由已有证据推出；`[待核]` = 本次未证实。

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据/读数 |
|---|---|---|
| P0-2 arena（4G 对齐、commit、低 32 位） | **通过** `[已核·win64实测]` | `VirtualAlloc2`（`MEM_ADDRESS_REQUIREMENTS.Alignment=4G`）成功取到 4G 对齐 base（例：`0x23500000000`，低 32 位 `0`）；候选 `VirtualAlloc(0x100000000/0x200000000/0x300000000/0x400000000)` 四个基址本机均成功；commit `base+0x10000000` 后读写成功，`(uint32_t)addr == handle`。见 §2.1 / `logs/arena.out`。 |
| P0-2 栈切换 + TEB 三字段设置/恢复 | **通过（有条件）** `[已核·win64实测]` | 手动 SP 切入 arena：局部变量/RSP 均在 arena，低 32 位 = arena handle；TEB 字段设 `base=top`、`limit=commit_low`、`DeallocationStack=low` 后切回并恢复原值。`GetCurrentThreadStackLimits()` 在本 build 上**反映 TEB 字段**：mode 2 返回 `[arena_low, arena_top]`；mode 1 返回 `[旧 DeallocStack, 新 StackBase]`；mode 0 返回 OS 栈。见 §2.1 / `logs/stack_switch_teb*.out`。 |
| P0-2 VEH 捕获 AV / 未提交页 / guard / `ud2` / `int3` | **通过** `[已核·win64实测]` | 第一机会 VEH 在 arena 栈上捕获：AV `0xC0000005`（nparams=2，info0=1 写，info1=fault addr）、非法指令 `0xC000001D`、断点 `0x80000003`（nparams=1）、未提交页 AV、guard 页（mode 0 为 `0x80000001`，mode 2/3 为 `0xC00000FD`）。handler 在 VEH 内只写 POD/序号、写预打开日志句柄，不分配/不抛 C++；修改 `CONTEXT.Rip` 后返回 `EXCEPTION_CONTINUE_EXECUTION`，执行成功继续。见 §2.2 / `logs/veh_skip_*.out`、`logs/vehbin_summary.txt`。 |
| **P0-2 T-A 合成调用转移** | **可行，但设计里的对齐假设需修正** `[已核·win64实测]` | 按设计的“Rsp-8 放返回地址=故障 PC，Rip=trampoline，Rsp-=8”确实让 host unwinder 从 trampoline 的 `throw` 穿过 3 层 guest 形状帧（RAII 析构 `f3,f2,f1` 各 1 次）到 arena 内 `catch (GuestThrow&)`：`caught=1`、`dtor=3`、catch 的局部/RSP 在 arena、TEB 切回后三字段恢复。**但**故障 RSP 在本例叶子函数中是 `8 mod 16`（不是 0 mod 16）；若 trampoline 用普通固定栈分配调用 C++（“naive”版本），入口 RSP 不是标准 callee 对齐，第二次 AV 发生在 ntdll `RtlCaptureContext`（RIP = ntdll+`0x126CD7`，fault info1 = `0xFFFFFFFFFFFFFFFF`），`catch(...)` 接住了二次 AV 而没接住 `GuestThrow`。改用**带 frame pointer、动态对齐**的 trampoline 后，同一用例成功；MSVC 与 clang-cl 都复现了 naive 失败和修正后成功。见 §2.3 / `logs/ta_*.out`、`logs/ta_naive_teb2.out`。 |
| P0-2 mid-prologue fault | **可控/可恢复（本原型范围内）** `[已核·win64实测]` | (a) 手写 asm 函数在 `push rbp; mov rbp,rsp` 后、`sub rsp,0x1000` 之前受控 AV（fault RIP `0x...108ED`，unwind info 的 `ALLOC_LARGE` 在 code offset `0x13`，而故障在 offset `0x6`）：VEH 捕获、SEH 捕获、T-A 捕获全部成功，unwinder 只应用 `PUSH_NONVOL/SET_FPREG`，不应用尚未执行的 stackalloc；`slot_match=1`。 (b) 真正的大帧栈探测故障：MSVC 的 `chkstk.asm`/`_alloca_probe`（PDB 符号 `_alloca_probe`）读 `gs:[0x10]`（TEB StackLimit），在仅提交栈顶 64 KiB、StackLimit=commit_low 时 256 KiB 帧探到未提交页，fault 在 `_alloca_probe+0x37`、`info1=StackLimit-0x1000`，SEH 与 T-A 都捕获/恢复成功。 (c) 正常完成大帧 prologue/chkstk 后在函数体 fault，可达；`__chkstk`/probe 在**满提交**时因新 RSP ≥ StackLimit 而跳过探测（TEB mode 0/1/2 都成功）。见 §2.4 / `logs/midprologue_*.out`、`logs/bigframe_*.out`、`logs/fault_probe_disasm.txt`、`logs/unwind.txt`。 |
| P0-2 栈溢出 / guard / TEB | **行为强依赖 TEB 三字段** `[已核·win64实测]` | 栈底页设为 `PAGE_GUARD`：TEB mode 0（不改，TEB 仍指 OS 栈）→ 第一机会 `0x80000001` guard violation，guard 位被清除、不自动 commit，SEH 因栈界不符而失败（进程退出 `0x80000001`）；mode 1（只设 Base/Limit，Dealloc 仍是 OS 栈）→ 访问 guard **没有产生任何异常**，kernel 直接清除 guard 位并让写成功（guard 被静默消耗；不自动提交下一页）；mode 2（三字段都设为 arena）→ 升级为 `0xC00000FD` stack overflow（`info0=1/info1=fault addr`），SEH/T-A 可捕获；mode 3（Base=Limit=top 空范围）→ guard 页给 `0xC00000FD`（可被 SEH 捕获），但普通 SEH/C++ 派发大多失败。未提交页（非 guard，reserve 内）：四种 TEB 档都返回 AV `0xC0000005`，`VirtualQuery` 前后均为 `MEM_RESERVE/PAGE_NOACCESS`，**没有自动 commit**。深递归到栈底 guard：mode 2 第一机会 `0xC00000FD`，mode 0 `0x80000001`，进程终止。见 §2.5 / `logs/guard_*.out`、`logs/uncommitted_*.out`、`logs/recursion_*.out`。 |
| TEB 字段缺失/错误时的异常派发 | **VEH 仍能捕获；SEH/C++ EH/T-A 依赖 TEB 正确** `[已核·win64实测]` | 不改 TEB（mode 0）时 VEH 照常收到/可改 context 继续；但 `RaiseException` SEH、C++ throw/catch、T-A 的 host `throw` 均失败（进程退出 `0x80000001`/`0xE06D7363` 或 SEH 未命中）；`seh_basic_teb0/3`、`cxx_basic_teb0/3`、`ta_teb0/3` 失败，mode 1/2 成功。未直接观测到 `EH_STACK_INVALID` 字段（只在行为上表现为 handler 未执行），是否内部置位 `[待核]`。VEH 在 SEH/C++ handler 之前被调用（`seh_basic`: BEFORE_RAISE → VEH → SEH_FILTER → SEH_HANDLER；`cxx_basic`: VEH(0xE06D7363) → CXX_CATCH）。见 §2.6。 |
| W4/W6/W10/W11 交叉核对 | **与设计预期一致，另有新边界** `[已核·win64实测]` | 同栈 C++ EH（W4 类比）：TEB mode 1/2 通过（`cxx_basic`；T-A 另验证 3 层 RAII）；SEH（W6 类比）：mode 1/2 通过（`seh_basic`/`seh_av`），mode 0/3 失败；TEB 三字段（W10 类比）：见 §2.5/§2.6；跨手动栈切换（W11 类比）：`cross_switch_teb2` 在 arena 内 throw、在 OS 栈外层 catch，结果**未捕获**，进程以 `0xE06D7363` 终止（`SwitchStack` 无 `.pdata`，标准 unwinder 不穿手动切换）。见 §2.6。 |
| P0-4 合成 frame 描述符/搜索原型 | **设计的“搜索先于展开”在合成模型里全部按预期** `[已核·win64实测]`（纯模型） | 共 14 个场景全部 PASS；覆盖：内层 SEH4 AV filter 先于外层 C++ translator、反向、EHFlags=1 跳过 translator、CLR 码 `0xE0434352`/`0xE0434F4D` 排除、C++ 码 `0xE06D7363` 排除、FP filter（含返回 -1）、filter 返回 -1 → `ContinueExecution`、scope 顺序与 filter=0 跳过、translator 返回后继续、catch-all、多 scope、frame 内 translator 抛但无 catch 的外层 SEH4 情形。见 §2.8 / `logs/p04_model.out`。 |
| P0-4 真实 Windows/MSVC CRT 夹具 | **搜索/顺序有真实支持；但发现一个关键反例** `[已核·win64实测]` | MSVC 14.51 `/EHa`：内层 SEH filter 先于外层 C++ translator（顺序 `SEH_FILTER(AV) → TRANSLATOR(AV) → FINALLY → CXX_CATCH`）；反向（内层 C++ translator、外层 SEH `__except`）：translator 只在该内层 frame 被调 1 次，抛出的 `SE_Exception` 被 CRT 的 translator guard 处理，**外层 SEH filter 看到的是原始 AV `0xC0000005`，不是 `0xE06D7363`**（`translator_calls=1`）；若内层 frame 无匹配 catch、外层也是 C++ catch(`SEExc`)，则 translator 被调 **2 次**（内层失败一次 + 外层成功一次）。`/EHs` TU（EHFlags=1）跳过 translator（`translator_calls=0`）；CLR 码跳过（0 次）；FP 码无内层 filter 时可到 translator（1 次）；SEH filter 返回 `-1` 时 fault 指令被重试并成功（`filter_hits=1, continued=1, after=1`）；translator 抛出后内层 `__finally` 跑、外层 C++ catch 接住，但内层 SEH **filter 不会被以 `0xE06D7363` 再次调用**。见 §2.9 / `logs/p04_*.out`。 |
| 对设计的影响 | **需要 06/07 补一个语义点；T-A 需要补对齐处理** | 1) `07 §3.5.2` 把 translator 抛异常描述成“host unwinder 从 translator 调用点展开、内层帧仍在栈上、SE_Exception 先经过内层帧再被译后 catch 接住”。真实 MSVC CRT 的 `_TranslatorGuardHandler`（目标 `.lst` 里同名 `TranslatorGuardHandler`，`0x4E71D4`，0x9F 字节，函数体折叠）**只在调用 translator 的那个 frame 内递归匹配该 frame 的 catch**；没有匹配时先 unwound translator 的嵌套帧，然后**原来的硬件异常继续向外搜索**（外层 SEH4 看到原始 code）。目标静态链接 MSVC CRT，行为很可能相同（`[推断]`；目标 body `[待核]`）。2) 如果外层 frame 也是 C++ 且有匹配 catch，translator 会被逐 frame 再次调用（目标文档说“每个有 try 的 frame 调用一次”一致）。3) T-A 的 trampoline 不能假设故障 RSP 满足函数入口对齐；需要使用 frame pointer/动态对齐或对 RSP 取模判断。见 §2.10。 |
| 宿主参考事实（**不是 guest 语义**） | 记录 | `RaiseException` 的 `ExceptionFlags` 会带上 `0x80`（软件发起标志；Cygwin/公开资料称 `EXCEPTION_SOFTWARE_ORIGINATE`；SDK `winnt.h` 未列该位），`NONCONTINUABLE` 再 `|1`；`ExceptionAddress` 在 kernelbase 内而非调用者返回地址；`nparams`/`info` 按参数复制（0/2/15 实测）。`SetUnhandledExceptionFilter` 在 OS 栈上会被调用；在 arena 栈上的未处理 AV **没有调用** UEF（VEH 开关与 TEB mode 0/1/2 均如此），进程直接以 `0xC0000005` 终止。见 §2.7。 |

---

## 1. 环境与复现

### 1.1 本机环境

- OS：Windows 11（中文版），NT `10.0.26300.0`，`cmd /c ver` 显示 `10.0.26300.10251`；x64。
- CPU：AMD Ryzen 7 7735H（16 逻辑处理器）；页大小 **4096**；分配粒度 **65536**。
- MSVC：Visual Studio Community 2026 18.9.2，MSVC 工具集 **14.51.36231**，`cl.exe` **19.51.36256.0**。
- clang：LLVM/clang **22.1.2**（`clang-cl` 可用，需显式把 `C:\Program Files\LLVM\bin` 放进 PATH；本机默认 PATH 没有）。
- Windows SDK：`10.0.26100.0`；`ml64.exe` 可用。
- 所有实验都在 **独立子进程** 中跑：父脚本 `run.ps1` 用 `Start-Process` + 每 case 超时（默认 10 s，本报告最终跑用 20 s），子进程开头 `SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX)`；没有 kill 其他进程。

### 1.2 构建

源码/构建目录：`.tmp/lift-win-verify/fault/`（以下相对仓库根）。一次性源码：

- [fault_main.cpp](../../../.tmp/lift-win-verify/fault/fault_main.cpp)：全部 P0-2/ P0-4 用例、VEH handler、TEB/arena 辅助、纯模型、真实 SEH/CRT 夹具。
- [switch_x64.asm](../../../.tmp/lift-win-verify/fault/switch_x64.asm)：`SwitchStack`、`SkipProbe*`、`MidPrologueFault`、`TaTrampoline`（frame-pointer/动态对齐）与 `TaTrampolineNaive`（复现对齐失败）、`TaTrampolineCpp` 的 asm 入口。
- [ehs_tu.cpp](../../../.tmp/lift-win-verify/fault/ehs_tu.cpp)：用 **`/EHs`** 单独编译的 TU（模拟目标 182 个 `EHFlags=1` 帧）；[p04_ehs_main.cpp](../../../.tmp/lift-win-verify/fault/p04_ehs_main.cpp)：**`/EHa`** 的 minimal main；[ehs_shared.h](../../../.tmp/lift-win-verify/fault/ehs_shared.h)。
- [build.ps1](../../../.tmp/lift-win-verify/fault/build.ps1)、[run.ps1](../../../.tmp/lift-win-verify/fault/run.ps1)。

有效命令行（MSVC；完整批处理见 `build/build_msvc.bat`）：

```powershell
cmd /c "call ""C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"" >nul && ^
  ml64 /nologo /c /Fo build\switch_x64.obj switch_x64.asm && ^
  cl /nologo /std:c++20 /O2 /EHa /Zi /D_CRT_SECURE_NO_WARNINGS /Fo:build\ ^
     /Fe:build\fault_probe.exe fault_main.cpp build\switch_x64.obj /link /DEBUG && ^
  cl /nologo /std:c++20 /O2 /EHa /D_CRT_SECURE_NO_WARNINGS /c /Fo:build\p04_ehs_main.obj p04_ehs_main.cpp && ^
  cl /nologo /std:c++20 /O2 /EHs /D_CRT_SECURE_NO_WARNINGS /c /Fo:build\ehs_tu.obj ehs_tu.cpp && ^
  link /nologo /OUT:build\p04_ehs.exe build\p04_ehs_main.obj build\ehs_tu.obj"
```

- clang-cl 对照（仅主 probe，不含单独 `/EHs` 小 exe）：`clang-cl /nologo /std:c++20 /O2 /EHa /D_CRT_SECURE_NO_WARNINGS /Fo:build\ /Fe:build\fault_probe_clang.exe fault_main.cpp build\switch_x64.obj`（要先 `set PATH=C:\Program Files\LLVM\bin;%PATH%`）。clang-cl 22.1.2 接受 `/EHa` 与 `__try/__except`，能编译/链接。
- build 日志：`logs/build_msvc_full.txt`、`logs/build_clang_full.txt`、`build/build_msvc.bat`、`build/build_clang.bat`。
- 未使用 `/O2` 以外的优化开关；未改 `/GS`（默认开启）；`/EHa` 用于所有含 `__try` 或 host C++ throw 的 C++ TU；`/EHs` 仅用于 `ehs_tu.cpp`。
- 静态确认（dumpbin 等价）保存在 `logs/fault_probe_disasm.txt`、`logs/unwind.txt`；关键点：`_alloca_probe`（PDB 源路径 `...\crt\vcstartup\src\misc\amd64\chkstk.asm`，见 §2.4）被大帧函数调用；`TaTrampoline` 的 `UNWIND_INFO` 为 `FrameRegister=RBP, FrameOffset=0, SET_FPREG RBP, PUSH_NONVOL RBP`（动态对齐的 `and rsp,-16; sub rsp,32` 不在 unwind codes 中，靠 frame pointer 恢复）；`TaTrampolineNaive` 为 `ALLOC_SMALL 40`、无 frame register。

### 1.3 运行 / 日志

```powershell
cd .tmp/lift-win-verify/fault
pwsh -File run.ps1 -TimeoutSec 20
# 对照：-Exe build\fault_probe_clang.exe -Suffix _clang
```

- 每个子进程的名字/参数：`--case <case> --teb <0|1|2|3> --veh <0|1|2|3|4> --vehlog logs/<tag>.vehbin`。
- 输出：`logs/<tag>.out`（stdout）、`logs/<tag>.err`（stderr，基本为空）、`logs/<tag>.vehbin`（每个 VEH/UEF 事件 80 字节 POD，父脚本解码后汇总在 `logs/vehbin_summary.txt`）。
- 退出码汇总：`logs/run_all_msvc.txt`（MSVC 全部 ~70 个 case）。clang-cl 子集见 `logs/*_clang.out`。
- VEH 日志记录字段（`.vehbin`）：`type`(1=VEH,2=UEF), `seq`, `code`, `flags`, `nparams`, `veh_mode`, `exception_address`, `info0`, `info1`, `ctx_rip`, `ctx_rsp`, `ctx_rbp`, `extra`。VEH handler 中不调用 malloc/`new`/`std::string`/C++ throw，不调用 guest 代码；只做固定 POD 写、序号递增、`WriteFile` 到预先打开的日志句柄；这是诊断用的放宽（07 §3.3.1 的最终限制更严格）。

### 1.4 已读设计/核实文档（只读）

- `docs/05-redesign/2026-12-17-lift-module-design/07-fault-bridge.md` §3 / §4 / §8.2（P0-1..P0-4）
- `docs/05-redesign/2026-12-17-lift-module-design/06-eh-seh.md` §3.6–§3.7
- `docs/05-redesign/2026-12-17-lift-verification/seh-bridge.md`、`cost-fault-bridge.md`、`cost-fault-bridge-evidence.md`、`stack-arena.md`、`summary.md` §4/§7
- `docs/05-redesign/2026-12-17-lift-module-design/05-stack-threads-tls.md` §3.10/§6.4
- `docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md` §6.4
- 本机工具链源码（只读参考）：`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\MSVC\14.51.36231\crt\src\vcruntime\risctrnsctrl.cpp`（`SehTransFilter`、`_CallSETranslator`）、`...\crt\src\i386\trnsctrl.cpp`（`_TranslatorGuardHandler`、`_CallSETranslator`）、`...\crt\src\vcruntime\frame.cpp`；`Windows Kits\10\Include\10.0.26100.0\um\winnt.h` 的 `EXCEPTION_*` 常量。
- 目标 `0x4E71D4` 的 `.lst` 行是折叠函数，工具 `node tools/disasm-fn.mjs show 0x4E71D4` 明确说它落在 collapsed block（0x9F 字节）；仅能确认符号名/大小，未能独立反汇编目标 body。

---

## 2. 逐项结果

### 2.1 P0-2：4G arena、arena 栈、SP 切换、TEB 字段

**实验/断言**：`VirtualAlloc2`（alignment 4G）或候选 `VirtualAlloc` 取 4G 对齐 base；提交页读写；低 32 位等于 handle；栈区在 arena 内；手动切 SP 与 TEB 设置/恢复。

**命令/日志**：`run.ps1 -Filter '^(arena|stack_switch_teb[0-3])$'`；`logs/arena.out`、`logs/stack_switch_teb0..3.out`。

读数（本次 MSVC，2026-12-18）：

- `VirtualAlloc2`：`base=0000025600000000`（示例），`err=0`，`low32=0x0`；在该 base 的 `+0x10000000` 提交一页后 `ptr=0000025610000000`，`read=42`，`handle=(ptr-base)=0x10000000`；`VirtualQuery(base)` 为 `state=0x2000 (MEM_RESERVE), protect=0x0 (PAGE_NOACCESS)`。
- 候选 `VirtualAlloc`：`0x100000000`、`0x200000000`、`0x300000000`、`0x400000000` 四个固定基址都返回对应 base（`err=0`）。本机未出现 `0x100000000` 失败（与 macOS arm64 报告不同；不能跨端外推）。
- 页大小 4096，分配粒度 65536，逻辑 CPU 16。
- TEB 偏移实证：`NtCurrentTeb()` 的 `+0x08` = `StackBase`、`+0x10` = `StackLimit`、`+0x1478` = `DeallocationStack`。启动时（例）：`StackBase=0x...D00000`，`StackLimit=0x...CFB000`，`Dealloc=0x...C00000`，`GetCurrentThreadStackLimits()` 返回 `[Dealloc, Base]`（本 build 上三者关系成立）。
- `stack_switch_entry`（arena 栈上）：局部变量地址 `0x...7FFF20`，RSP `0x...7FFFD8`，`in_arena=1`，`low32 = arena handle`；TEB 设置后 `base/limit/dealloc` 与栈区一致。切回后 `base_ok=1 limit_ok=1 dealloc_ok=1`，TEB 三字段完全恢复。`VirtualAlloc` 提交区在 arena 内。
- **`GetCurrentThreadStackLimits()` 行为（重要）**：
  - TEB mode 0（完全不改 TEB，仅切到 arena 栈）：返回 **OS 栈** `[old_dealloc, old_base]`。
  - mode 1（只写 Base/Limit，Dealloc 仍为 OS 栈）：返回 **混合值** `[old_dealloc, new_base]`（例 `[0xF766400000, 0x21301800000]`）。
  - mode 2（三字段都写 arena）：返回 `[arena_low, arena_top]`。
  - mode 3（Base=Limit=top、Dealloc=low）：返回 `[arena_low, arena_top]`。
  - ⇒ 在本 build 上该 API 不是“总返回系统为该线程创建的 OS 栈”，而是直接反映 TEB 的 `DeallocationStack/StackBase`（`[已核·win64实测]`；具体内核实现未查）。`stack-arena.md §1.2.6` 的“仍返回系统栈”推断在本机不成立（至少设过 TEB 后）。`SetThreadStackGuarantee(0x10000)` 在 arena 栈上返回 TRUE（`err` 为陈旧值 126，无意义）；`CaptureStackBackTrace` 在 mode 0 返回 n=0，mode 1/2/3 返回 n=3（信息项，未作为判据）。
- **SP 切换 stub**（`SwitchStack`）：保存/恢复 RBX/RBP/RSI/RDI/R12–R15 及 XMM6–XMM15；`new_sp` 16 字节对齐，切栈后 `sub rsp,32` 调用 entry。没有使用系统 fiber；没有修改 ETHREAD。
- **对齐要求**：`SwitchStack` 的调用入口在 OS 栈，entry 在 arena 栈；entry 返回后恢复旧 RSP 并恢复 XMM。测试中无崩溃/无破坏调用者帧（mode 0/1/2/3 均正常返回）。

判定：**通过**（arena/TEB 设置与恢复、SP 切换、低 32 位 handle 语义）。**注意**：`GetCurrentThreadStackLimits` 的观测与 `stack-arena.md` 的推断不同。

### 2.2 P0-2：VEH 捕获 AV / 非法指令 / 未提交页 / guard

**方法**：`AddVectoredExceptionHandler(1, veh_handler)`；handler 记录 `code/flags/nparams/ExceptionAddress/info0/info1/Context.Rip/Rsp/Rbp` 到 POD 与日志；对 skip 用例把 `CONTEXT.Rip` 设为故障后的 label（asm 探针里预先把 label 存到全局）并返回 `EXCEPTION_CONTINUE_EXECUTION`；对 T-A 用例按 §2.3。VEH 在 arena 栈上运行。

读数（`logs/veh_skip_*.out`、`logs/uncommitted_veh_teb*.out`、`logs/guard_veh_teb*.out`、`vehbin_summary.txt`）：

| 触发 | code | flags | nparams | ExceptionAddress / Rip | `info0, info1` | 结果 |
|---|---:|---:|---:|---|---|---|
| `SkipProbeNull` 写 NULL（arena 栈） | `0xC0000005` | 0 | 2 | `exe+0x1089A`（写指令） | `1, 0` | VEH 捕获，改 Rip 后继续，`skip_done=1` |
| `SkipProbeUd2` | `0xC000001D` | 0 | 0 | `exe+0x108B4` | `0,0` | 捕获，继续 |
| `SkipProbeInt3` | `0x80000003` | 0 | 1 | `exe+0x108CA` | `0,0` | 捕获，继续 |
| 未提交页（arena reserve 内、StackLimit 下方）写 | `0xC0000005` | 0 | 2 | `exe+0x108DF`（SkipProbePtr 写指令） | `1, fault_addr` | 捕获，继续；页仍 reserve/noaccess（见 §2.5） |
| guard 页写（TEB mode 0） | `0x80000001` | 0 | 2 | `exe+0x108DF` | `1, fault_addr` | 捕获，继续；guard 位被清除 |
| guard 页写（TEB mode 2/3） | `0xC00000FD` | 0 | 2 | `exe+0x108DF` | `1, fault_addr` | 捕获，继续；guard 位被清除 |
| guard 页写（TEB mode 1） | **无异常** | — | — | — | — | 写成功且 guard 被清除（见 §2.5） |

- `CONTEXT.Rip` 与 `ExceptionAddress` 对 AV/非法/断点均指向 `exe` 内故障指令（符号：`SkipProbeNull` 等，`exe` 基址随 ASLR 每次运行不同，日志记录 `modules:` 行）；`CONTEXT.Rsp` 在 arena（例 `0x...7FFFA0`），`Rbp` 为调用者保留值。
- VEH 返回 `EXCEPTION_CONTINUE_EXECUTION` 后执行确实继续（skip 探针返回，`skip_done=1`；T-A 进入 trampoline）。没有观察到 VEH 自身重入或无限循环。
- VEH 捕获**不依赖** TEB 字段（mode 0 下 AV/未提交页仍被捕获并可改 context 继续），但后续的 host SEH/C++ 派发依赖（见 §2.6）。
- 异常地址/异常码是 host 值；设计要求 guest `ER.ExceptionAddress` 用 guest EA、`CONTEXT.Eip` 不能用 host PC，本实验只验证宿主设施。

判定：**通过**（win64 VEH 在 arena 栈上可捕获并继续执行；未提交页/guard/非法指令/断点均可达）。

### 2.3 P0-2：T-A 合成调用转移（VEH 修改 CONTEXT → trampoline 抛 host C++ → host unwinder 穿过 guest 形状帧）

#### 2.3.1 步骤（实际实现，记录哪一步手工改 CONTEXT）

1. `ta_f3`（host C++，形状类似生成帧，含 `DtorCounter`）在 arena 栈上写 NULL 触发 AV。`ta_f1 → ta_f2 → ta_f3` 三层，每层一个 RAII 析构计数器。
2. VEH（第一机会，arena 栈上）把 `ContextRecord.Rip/Rsp/Rbp` 及异常记录保存到 per-thread POD；然后：
   - 在 `[fault_rsp - 8]` 写入 **故障 PC**（`Context.Rip`）——作为合成调用的返回地址；
   - `Context.Rsp = fault_rsp - 8`；
   - `Context.Rip = &TaTrampoline`；
   - 返回 `EXCEPTION_CONTINUE_EXECUTION`。
   这一步是**唯一**手工改 CONTEXT 的地方（Rip/Rsp；写返回地址槽）。没有改其他寄存器。
3. `TaTrampoline`（asm，有 host `.pdata`/`.xdata`）保存 RBP、建立 frame pointer、把 RSP 动态对齐到 16 字节、留 32B shadow space；读取 `[rbp+8]`（合成返回地址）记录到 `g_ta_slot_value`；调用 `TaTrampolineCpp`。
4. `TaTrampolineCpp`（正常 C++ 调用上下文）从 POD 取异常信息，`throw GuestThrow{code,fault_addr,host_rip,host_rsp,...}`。这是 host C++ 异常，不是 guest 对象（原型用 `GuestThrow` 代替 06 的异常对象）。
5. host unwinder 展开：
   - `TaTrampolineCpp` → `TaTrampoline`（frame pointer 恢复 RSP、弹出合成返回地址 = 故障 PC）；
   - 以 `Rip = 故障 PC`、`Rsp = fault_rsp` 继续解开 `ta_f3` → `ta_f2` → `ta_f1`（RAII 析构各一次）；
   - 到 `ta_entry` 的 `catch (const GuestThrow&)`。
6. `ta_entry` 的 catch 在 arena 栈上执行；切回 OS 栈后 TEB 恢复。

#### 2.3.2 结果（MSVC）

`logs/ta_teb2.out`（`--teb 2 --veh 2`，2026-12-18）：

```text
ta: caught=1 other=0 code=0xC0000005 flags=0x0 fault=0x0 host_rip=0x7FF7348BD9C1 host_rsp=0x20D017FFF38
ta: first_veh code=0xC0000005 addr=0x7FF7348BD9C1 info0=0x1 info1=0x0 rip=0x7FF7348BD9C1 rsp=0x20D017FFF38
ta: trampoline_ran=1 slot_value=0x7FF7348BD9C1 first_fault_rip=0x7FF7348BD9C1 slot_match=1
ta: entry_local=0x20D017FFFC0 entry_rsp_local=0x20D017FFFD8 asm_entry_rsp=0x20D017FFF30
ta: catch_rsp=0x20D017FFFD8 in_arena_entry=1 in_arena_catch=1
ta: ctor=3 dtor=3 dtor_names=f3,f2,f1
ta veh_hits=2 code=0xE06D7363 flags=0x81 nparams=4 addr=0x7FF84DAB56CA info0=0x19930520 info1=0x20D017FFEC0
ta: teb_restored base_ok=1 limit_ok=1 dealloc_ok=1
seq[0] = VEH 0xC0000005
seq[1] = VEH 0xE06D7363   (host C++ throw 的第二机会/第一次 VEH 记录)
seq[2] = CXX_CATCH 0xC0000005
```

- 故障 RIP 在 `ta_f3`（`RVA 0xD9C1`，`llvm-symbolizer` = `ta_f3`）；`fault_rsp=0x...FFF38`，低 4 位是 **8**（不是 16 对齐）。`TaTrampoline` 入口 RSP = `fault_rsp-8`（`0x...FFF30`，低 4 位 0）。
- `dtor=3`（`f3,f2,f1`）证明 host unwinder **真实展开了三层 guest 形状 RAII 帧**（不是 longjmp/直接跳）。
- catch 的局部与 RSP 都在 arena（`in_arena_catch=1`）；TEB 切回原值（`base_ok/limit_ok/dealloc_ok=1`）。
- 第二 VEH 记录 `0xE06D7363`、flags=0x81、nparams=4、info0=`0x19930520` 是 host C++ `throw` 的 record（MSVC x64 的 host 形状；不是 guest 的 3 参数 `RaiseException`）。
- `slot_match=1`：合成返回地址在 trampoline 入口未被 dispatcher 覆盖；`TaTrampoline` 读到故障 PC，unwinder 用它回到 `ta_f3`。
- MSVC `--teb 1` 同样成功；`--teb 0` 与 `--teb 3`：VEH 仍捕获/重定向，但 host `throw` 无法派发，进程以 `0xE06D7363` 终止（`ta_teb0/3`，见 `run_all_msvc.txt`）。**所以 T-A 对 TEB 有效性的依赖是 host C++ unwind/派发层的，不是 VEH 层的。**
- clang-cl 22.1.2 同一测试（`ta_teb2_clang`）：同样 `caught=1, dtor=3, slot_match=1, in_arena_catch=1`；`fault_rsp=0x...FEF8`（8 mod 16）——clang-cl 下同样需要对入口 RSP 做动态对齐。

#### 2.3.3 失败形态与修正（naive 对齐）

`logs/ta_naive_teb2.out`（`--veh 4`，使用 `TaTrampolineNaive`：固定 `sub rsp,40`、无 frame pointer；MSVC）：

```text
ta: caught=0 other=1 code=0x00000000 ...
ta: first_veh code=0xC0000005 addr=0x7FF7348BD9C1 info0=0x1 info1=0x0 rip=0x7FF7348BD9C1 rsp=0x19D017FFF38
ta: trampoline_ran=1 slot_value=0x7FF7348BD9C1 first_fault_rip=0x7FF7348BD9C1 slot_match=1
ta: dtor=3 (f3,f2,f1)
ta veh_hits=2 code=0xC0000005 flags=0x0 nparams=2 addr=0x7FF850656CD7 info0=0x0 info1=0xFFFFFFFFFFFFFFFF
   ctx_rip=0x7FF850656CD7 ctx_rsp=0x19D017FF528 ctx_rbp=0x19D017FFC18
seq[0] = VEH 0xC0000005
seq[1] = VEH 0xC0000005
```

- 第一 VEH 捕获到的是正确的 AV（`ta_f3`，RSP 8 mod 16）；slot 写入正确（`slot_match=1`）；但以固定 `sub rsp,40` 调用 host C++ 时，入口 RSP 破坏 ABI 的 16 字节调用对齐条件。随后在 host C++ throw 路径出现**第二次 AV**：`0x7FF850656CD7` = `ntdll!RtlCaptureContext+0x126CD7`（`movaps %xmm6,0x200(%rcx)`，info1=`-1`）。第二次 AV 被 `catch(...)` 接住（因 `/EHa` 下 `catch(...)` 能接 SEH），所以 `caught=0 other=1`；若没有 `catch(...)` 它会是未处理异常。`dtor=3` 说明析构仍发生了，但 `GuestThrow` 没有被捕获。
- 修正：`TaTrampoline` 在入口 `push rbp; mov rbp,rsp; setframe rbp,0`，然后 `and rsp,-16; sub rsp,32` 再 `call`。`UNWIND_INFO` 用 `FrameRegister=RBP`（`SET_FPREG`）恢复入口 RSP；动态对齐不进入固定 unwind codes。修正后同一用例成功（§2.3.2）。clang-cl 22.1.2 的 naive 用例同样失败（`ta_naive_teb2_clang`，第二次 VEH 同样在 `ntdll+0x126CD7`、info1=`-1`），修正后同样成功。
- **对设计的含义**：`07 §3.3.4` 写的“在故障栈 Rsp-8 放返回地址、保持 ABI 16 字节调用对齐条件”只在故障 RSP 满足 **0 mod 16** 时成立；本次叶子函数/部分 prologue 故障时 RSP 是 8 mod 16。trampoline 必须像本原型一样显式处理入口对齐（frame pointer + 动态对齐，或按 RSP 取模分支），不能假定故障点在“正常函数体、RSP 16 对齐”的位置。`[已核·win64实测]`。

### 2.4 P0-2：mid-prologue fault / 大帧 / `__chkstk` 类探测

区分三种形态：

**(A) 正常函数体 fault（prologue 已完成）** — `ta_f3` 的 NULL 写（§2.3）；以及 `bigframe_body_ta_teb2`：`big_frame_body_fault` 的 256 KiB 局部数组使编译器在 prologue 调用 probe，探测完成后进入函数体，`ta_f1 → ta_f2 → ta_f3` fault，VEH T-A 捕获 `caught=1`（`code=0xC0000005`，第一 VEH 在 `ta_f3` RVA `0xD9C1`，`rsp=0x237017BFF08`，`entry_rsp=0x237017BFF00`，`slot_match=1`）。这说明大帧 prologue/chkstk 完成后，函数体 fault 可被 T-A 恢复。

**(B) 真正的 mid-prologue 受控 fault（asm）** — `MidPrologueFault`：`push rbp; mov rbp,rsp; mov [rax],1; sub rsp,0x1000; ...`。fault 发生在 `0x108ED`；函数 unwind info 在 `0x108E7`：`PrologSize=19`，codes `0x13: ALLOC_LARGE 4096`、`0x04: SET_FPREG RBP`、`0x01: PUSH_NONVOL RBP`。故障点距函数起点 `0x6`，在 `ALLOC_LARGE`（offset `0x13`）之前，所以 unwinder 只应用 `PUSH_NONVOL/SET_FPREG`，不应用尚未执行的 `sub rsp,0x1000`。结果：
- `midprologue_seh_teb2`（VEH log + SEH）：`first_veh code=0xC0000005 info0=0x1 info1=0x0 rip=exe+0x108ED rsp=0x...FFF90`；`handled=1 filter_hits=1`，顺序 `VEH → SEH_FILTER → SEH_HANDLER`。
- `midprologue_ta_teb2`（VEH T-A）：`caught=1 other=0 code=0xC0000005`，`first_veh rip=exe+0x108ED rsp=0x...FFF90`，`slot_match=1`、`trampoline_ran=1`；TEB 恢复。
- 结论：**真正的 mid-prologue fault 可以被 VEH/SEH/T-A 捕获并由 host unwinder 从部分 prologue 恢复**（本 asm 形状）。`[已核·win64实测]`。

**(C) 栈探测（`__chkstk`/`_alloca_probe`）在半提交栈上触发 fault** — `bigframe_uncommitted_*`：栈区 8 MiB，只提交顶部 64 KiB；TEB `StackLimit=commit_low`；函数有 256 KiB 局部数组。静态反汇编（`logs/fault_probe_disasm.txt`）显示 `big_frame_*` 调用 `0x1400111E0` 的 probe，该 probe 的 PDB 源路径是 `...\crt\vcstartup\src\misc\amd64\chkstk.asm`，符号为 `_alloca_probe`；其代码（与 `__chkstk` 同类）：
```asm
mov  r11, gs:[0x10]      ; TEB.StackLimit
...
cmp  r10, r11            ; new_rsp vs StackLimit
jae  skip
lea  r11, [r11-0x1000]
loop: mov byte [r11], 0
      ...
```
即：只有当计算出的新 RSP < TEB StackLimit 时，才从 `StackLimit-0x1000` 开始向下逐页触碰。读数：
- `bigframe_uncommitted_seh_teb2`：`first_veh code=0xC0000005 flags=0 info0=0x1 info1=0x1B9017EF000 rip=exe+0x11217`（`_alloca_probe` 的 `mov byte [r11],0`），`rsp=0x...FFF90`；SEH 捕获并 `handled=1`（顺序 VEH → SEH_FILTER → SEH_HANDLER）。fault 地址 = `StackLimit-0x1000`（commit_low 下方一页，未提交）。说明 fault 发生在**调用者的 prologue 尚未完成、尚未执行 `sub rsp` 时**（RSP 还在高地址已提交区），unwinder 需穿过 `_alloca_probe`（unwind info `ALLOC_SMALL 16`）与调用者尚未完成的 prologue；成功。
- `bigframe_uncommitted_ta_teb2`：`caught=1`、`code=0xC0000005`、`fault=0x...7EF000`、`trampoline_ran=1`、`slot=exe+0x11217`、`entry_rsp=...`；T-A 也穿过 `_alloca_probe`/部分 prologue 到 C++ catch。TEB mode 2 正常。
- 对照 `bigframe_call_teb0/1/2`（满提交 8 MiB，256 KiB 帧）：三种 TEB 模式下都成功完成，`veh_hits=0`。原因由 probe 代码看出：满提交时 `new_rsp >= StackLimit`（mode 2 的 StackLimit=栈 low；mode 0 的 StackLimit 是更低的 OS 栈 low），所以 probe 直接跳过触碰页；它不会因为 TEB 值“较低”而多探。`[已核·win64实测]`。
- 结论：`__chkstk`/`_alloca_probe` 在 win64 上确实读 TEB `StackLimit`（`gs:[0x10]`），并且本次实现只在新 RSP 低于 StackLimit 时才探测；把未提交页放在 `StackLimit-0x1000` 会触发 AV，这是真实的“mid-prologue（prologue 内调用 probe）”故障形状。`[已核·win64实测]`（本工具链的 `chkstk.asm` 实现；跨工具链/版本的 probe 实现不同，需以实际产物核对）。

### 2.5 P0-2：栈溢出 / guard / 未提交页 / 递归 —— 与 TEB 三字段的交叉

**设置**：arena 内栈区 8 MiB；`stack_low = arena+0x01000000`，`top = low+8 MiB`。
- guard 用例：整段提交，`VirtualProtect(low, 0x1000, PAGE_READWRITE|PAGE_GUARD)`；TEB `limit = low+0x1000`（guard 在 StackLimit 下方），`base=top`，`dealloc=low`（mode 2）；mode 1 保持 dealloc 为 OS 栈低；mode 0 不改 TEB；mode 3 用 `base=limit=top`。
- 未提交用例：只提交顶部 1 MiB（或 64 KiB），访问紧邻已提交区下方一页（`commit_low-0x10`），TEB `limit=commit_low`。
- 递归：整段提交 + 底部 guard，小帧递归至 guard。
- 每档独立进程；VEH（mode 1 log-only 或 mode 3 skip）+ SEH/T-A 观察；`VirtualQuery` 前后记录。

读数（`logs/guard_seh_teb*.out`、`logs/guard_veh_teb*.out`、`logs/uncommitted_*.out`、`logs/recursion_*.out`；VEH 汇总见 `vehbin_summary.txt`）：

| 场景 | TEB mode 0（不改） | TEB mode 1（Base+Limit，Dealloc=OS） | TEB mode 2（三字段=arena） | TEB mode 3（Base=Limit=top） |
|---|---|---|---|---|
| guard 页写（VEH log-only + SEH） | 第一机会 **`0x80000001`**（info0=1, info1=fault addr）；SEH **未命中**，进程退出 `0x80000001` | **无异常**（`veh_hits=0`, `filter_hits=0`, handled=0）；guard 位被清除（`protect 0x104→0x4`），写成功 | 第一机会 **`0xC00000FD`**（info0=1, info1=fault addr）；SEH 命中（`handled=1`），handler 内可继续执行 | 第一机会 **`0xC00000FD`**；SEH 命中（`handled=1`） |
| guard 页写（VEH skip） | 捕获 `0x80000001`，skip 后继续；guard 位清除 | **无异常**，继续；guard 位清除 | 捕获 `0xC00000FD`，skip 后继续；guard 位清除 | 捕获 `0xC00000FD`，skip 后继续；guard 位清除 |
| 未提交页写（VEH skip） | `0xC0000005`，skip 后继续；页仍 `MEM_RESERVE/PAGE_NOACCESS` | 同左 | 同左 | 同左 |
| 未提交页写（SEH） | `0xC0000005`；SEH **未命中**，进程退出 `0xC0000005` | `0xC0000005`；SEH 命中（`handled=1`） | 同左，SEH 命中 | `0xC0000005`；SEH **未命中**，进程退出 `0xC0000005` |
| 递归到栈底 guard | 第一机会 `0x80000001`，进程退出 `0x80000001` | —（未跑） | 第一机会 `0xC00000FD`，进程退出 `0xC00000FD`（外层 SEH 未恢复） | — |

补充读数：
- `VirtualQuery`（guard 页）：访问前 `state=0x1000 (MEM_COMMIT), protect=0x104 (PAGE_READWRITE|PAGE_GUARD), region=0x1000`；访问后（handler/VEH skip 后）`protect=0x4`，`region=0x800000`（与上方 RW 区合并）。下一页（`low+0x1000`）始终 `protect=0x4`、`state=0x1000`，没有新的 guard。
- 未提交页：访问前后都是 `state=0x2000 (MEM_RESERVE), protect=0x0`；**没有自动提交**。`guard` 页被访问后只清 guard，不会把下方页提交。
- `recursion` fault：`RIP=exe+0xBE87`（`recurse_fn` 内的写），`info1=stack_low+0xF50`，`RSP=stack_low+0xF30`——确实在栈底。mode 2 报 `STACK_OVERFLOW`（`0xC00000FD`），mode 0 报 `GUARD_PAGE_VIOLATION`（`0x80000001`）；两者进程都终止（未恢复）。
- 这组行为与“OS 利用 TEB 栈界/kernel 栈信息识别 guard 增长/溢出”的解释一致；本机 mode 1 的 **guard 静默消耗** 是明确的可观察风险：只设置 Base/Limit 而保留旧 DeallocationStack 时，访问栈底 guard 不会以异常暴露，而是被 kernel 当作可增长栈清掉 guard 位；若设计把 guard 当“栈溢出哨兵”，必须把 `DeallocationStack`/`StackLimit` 设到正确范围，并在产品语义里把 guard 归栈模型（05）处理。`[已核·win64实测]`；内核判定细节 `[推断]/[待核]`。

### 2.6 P0-2：TEB 三字段缺失/错误的派发行为；VEH 与 SEH 的调用顺序；W4/W6/W10/W11 交叉

**TEB 档位**：
- mode 0：不写 TEB（TEB 仍指 OS 栈）。
- mode 1：写 `StackBase=arena_top`、`StackLimit=arena_commit_low`、**不写** `DeallocationStack`。
- mode 2：写三字段（`Dealloc=stack_low`）。
- mode 3：写 `Base=Limit=arena_top`（空范围）、`Dealloc=stack_low`（错误档）。

**派发结果**（MSVC，`logs/run_all_msvc.txt` 与各 `.out`）：

| 用例（在 arena 栈上） | mode 0 | mode 1 | mode 2 | mode 3 |
|---|---|---|---|---|
| `seh_basic`：`RaiseException(0x12345678)` + `__try/__except` | **失败**（进程退出 `0x02345678`；VEH 见 `0x12345678`，SEH filter 未执行） | 成功（`handled=1`，`filter_hits=1`） | 成功 | **失败**（exit `0x02345678`） |
| `seh_av`：NULL 写 + SEH | （未跑 mode 0，按同构预期失败） | （未跑） | 成功（`handled=1`） | （未跑） |
| `cxx_basic`：C++ throw/catch（带 RAII） | **失败**（exit `0xE06D7363`；VEH 见 `0xE06D7363`） | 成功（`caught=1`, `dtor_after=1`） | 成功 | **失败**（exit `0xE06D7363`） |
| `ta`：T-A（host throw） | **失败**（exit `0xE06D7363`；VEH 两次记录均存在，trampoline 后 host unwind 未成功） | 成功（`caught=1, dtor=3`，TEB 恢复） | 成功 | **失败**（exit `0xE06D7363`） |
| `guard_seh`：guard 页 | 失败（exit `0x80000001`，SEH 未命中） | **无异常（静默消耗 guard）** | 成功（`0xC00000FD` 被捕获） | 成功（`0xC00000FD` 被捕获） |
| `uncommitted_seh`：未提交页 | 失败（exit `0xC0000005`） | 成功（`0xC0000005` 捕获） | 成功 | 失败（exit `0xC0000005`） |
| `bigframe_call`（满提交大帧） | 成功 | 成功 | 成功 | — |
| `bigframe_uncommitted_seh/ta` | — | — | 成功 | — |
| `recursion_overflow` | 第一机会 `0x80000001`，终止 | — | 第一机会 `0xC00000FD`，终止 | — |
| `cross_switch`（W11 类比） | — | — | **失败**：arena 内 throw，OS 栈外层 catch 不执行；进程 exit `0xE06D7363` | — |

（注：`seh_basic` 的 `ok exit 0x02345678` 是进程退出码，不是异常码；VEH 记录的 `ExceptionCode` 是 `0x12345678`。用 Python `subprocess` 复核也是 `0x02345678`，可能与非 error-severity 的用户异常码/退出码转换有关；`[待核]`，不影响“SEH 未命中”的判定。）

**VEH 与 SEH/C++ 的调用顺序**（first-chance VEH 先于 frame handler）：
- `seh_basic_teb1/2`：`BEFORE_RAISE → VEH(0x12345678) → SEH_FILTER(0x12345678) → SEH_HANDLER`。
- `seh_av_teb2`：`BEFORE_FAULT → VEH(0xC0000005) → SEH_FILTER(0xC0000005) → SEH_HANDLER`。
- `cxx_basic_teb1/2`：`VEH(0xE06D7363) → CXX_CATCH`（`CXX_CATCH` 是 catch 内记录）。
- `guard_seh_teb2/3`：`VEH(0xC00000FD) → SEH_FILTER(0xC00000FD) → SEH_HANDLER`。
- 即 VEH 是 first-chance，先于 SEH filter / C++ catch；VEH 若返回 `CONTINUE_EXECUTION`，SEH filter 不执行（skip/T-A 用例）。
- VEH 的第二次调用？在 `ta` 中第二 VEH 对应 host C++ throw 的 `0xE06D7363`（不是同一异常重入）。没有观察到同一异常在 VEH 中重复调用；第二机会 UEF 见 §2.7。

**W4/W6/W10/W11 对应**：
- W4（C++ EH 跨帧 + RAII）：`cxx_basic` + `ta`（3 层 RAII）在 mode 1/2 通过；mode 0/3 失败。T-A 修正后 `caught=1, dtor=3`。
- W6（SEH）：`seh_basic` / `seh_av` 在 mode 1/2 通过；mode 0/3 失败。`guard_seh` 的 stack overflow 在 mode 2/3 被 SEH 捕获（但递归深处失败）。
- W10（TEB 三字段档位）：上表；`DeallocationStack` 的影响在 mode 1 的 guard 静默消耗中最明显；只设 Base/Limit 不足以得到与 mode 2 相同的 guard/溢出/派发语义。
- W11（跨手动切换异常）：`cross_switch_teb2` 在 arena 内抛 `CrossExc`，`SwitchStack` 外层 OS 栈的 `catch (CrossExc&)` 未执行；进程 exit `0xE06D7363`（`logs/cross_switch_teb2.out` 无 catch 行）。与设计“异常不得跨手动栈切换、unwinder 只认同栈”一致；本原型的 `SwitchStack` 无 `.pdata`，标准 host unwinder 无法穿过。

### 2.7 宿主参考事实（明确不是 guest 语义）

1. **`RaiseException`**（`logs/raise_flags_teb2.out`，MSVC）：
   - `RaiseException(0x12345678, 0, 2, args2)`：SEH filter 看到的 record 为 `flags=0x80`、`NumberParameters=2`、`info[0]=0x11111111`、`info[1]=0x22222222`、`ExceptionAddress` = kernelbase 内地址（本次 `0x7FF84DAB56CA`；kernelbase base `0x7FF84D9F0000`，即 `kernelbase+0xC56CA`），不是调用者返回地址。
   - `RaiseException(0x12345679, EXCEPTION_NONCONTINUABLE, 0, nullptr)`：`flags=0x81`。
   - `flags=0x2` 实测 `flags=0x80`（不是 0x82）；`flags=0x80` 实测 `flags=0x80`。`nparams=0`；15 参数时 `nparams=15`、`info[0..14]=0xA000..0xA00E`。
   - `0x80` 不是本机 `winnt.h` 中的公开 `EXCEPTION_*` 常量（`winnt.h` 只列出 `NONCONTINUABLE=1`、`UNWINDING=2`、`EXIT_UNWIND=4`、`STACK_INVALID=8`、`NESTED_CALL=0x10`、`TARGET_UNWIND=0x20`、`COLLIDED_UNWIND=0x40`、`UNWIND=0x66`）；公开资料称 `0x80` 为 `EXCEPTION_SOFTWARE_ORIGINATE`（见 Cygwin 2025 提交说明/网络资料；非 Microsoft SDK 文档）。C++ `throw` 的 host record 为 `flags=0x81`、`nparams=4`、`info0=0x19930520`（不同于目标 `_CxxThrowException` 的 3 参数/`flags=1`）。
   - VEH 与 SEH filter 都先看到该异常（顺序见 §2.6）。`RaiseException` 在未处理且 flags=0 时，进程退出码实测为 `0x02345678`（≠ `0x12345678`；`seh_basic_teb0/3`）；不是 guest 语义参考，仅记录观测。
2. **`SetUnhandledExceptionFilter` / UEF**（`logs/uef*.out`、`uef_*.vehbin`）：
   - 在 OS 栈上触发 NULL AV：VEH（若装 log-only）先记录，随后 `UnhandledExceptionFilter` 被调用（`type=2` 记录；`veh0` 时 `type=2` 是唯一记录；`veh1` 时为 `type=1, type=2`，seq 1/2），我们的 filter 返回 `EXCEPTION_EXECUTE_HANDLER` 后进程以 `0xC0000005` 终止。
   - 在 arena 栈上触发同样的未处理 NULL AV（已测 mode 0/1/2 的代表组合：mode 0 veh0/veh1、mode 1 veh1、mode 2 veh0/veh1）：**UEF 没有被调用**（只有 `type=1`，或没有记录；`uef_teb0/1/2`、`uef_teb2_veh0` 均无 `type=2`），进程直接以 `0xC0000005` 终止。原因本次未定位（可能和自定义栈不在 kernel/ETHREAD 栈登记有关，`[待核]`）；结论：**不能依赖宿主 UEF 处理 arena 栈 fault**，guest UEF 必须按 07/10 shim 实现。
3. **`GetCurrentThreadStackLimits` / `SetThreadStackGuarantee` / `CaptureStackBackTrace`**：见 §2.1（信息项；`GetCurrentThreadStackLimits` 反映 TEB 字段；`CaptureStackBackTrace` 在 mode 0 返回 0、mode 1/2 返回 3）。没有把该 API 当 guest 语义来源。

### 2.8 P0-4：纯模型 frame 描述符 / 搜索

**方法**：`fault_main.cpp` 的 `p04_model_case()` 按 `07-fault-bridge §3.5.2` 的伪代码实现一个纯数据模型（`MFrame{kind,foreign_eligible,ehflags1,catch_all,translator_present,translator_returns,scopes[]}` + `guest_dispatch_search()` + 简单的 phase2 清理模拟）。它是**合成模型**，不是真实 Windows SEH，也不是真实 06 生成物。日志：`logs/p04_model.out`。

**输入/输出/顺序**（全部 PASS；代码/调用/事件顺序见日志）：

| # | 场景（输入 code；frames 内→外） | 搜索调用顺序（摘要） | 输出 |
|---:|---|---|---|
| 1 | `inner_seh4_av_vs_outer_cxx`（AV；内 SEH4 filter AV→1，外 Cxx translator） | filter(1) → 1 | `Selected(inner,0x101)`；translator 0 次；filter 1 次 |
| 2 | `inner_cxx_tr_vs_outer_seh4`（AV；内 SEH4 cleanup(filter=0) → 中 Cxx translator throws → 外 SEH4 AV） | 清理 filter=0 跳过；translator(AV) throws | `TranslatorThrew(SE_Exception)`；phase2：内 cleanup 看到 `0xE06D7363` 1 次；外层 filter 未被搜索 |
| 3 | `ehflags1_skips_translator`（AV；内 Cxx EHFlags=1，外 SEH4 AV） | 内 Cxx no translator；外 filter(1) → 1 | `Selected(outer,0x101)`；translator 0 次 |
| 4 | `clr_code_0xE0434352` / `0xE0434F4D`（内 Cxx translator，外 SEH4 AV） | 码被排除，no translator；外 filter(0) | `Unhandled`；translator 0 次 |
| 5 | `cpp_code_0xE06D7363`（内 Cxx translator） | 码被排除，no translator | `Unhandled`；translator 0 次 |
| 6 | `fp_inner_seh4_filter_vs_cxx`（FP `0xC000008E`；内 SEH4 FP filter→1，外 Cxx） | filter(2) → 1 | `Selected(inner,0x201)`；translator 0 次 |
| 7 | `fp_inner_cxx_tr_vs_outer_seh4`（FP；内 Cxx translator，外 SEH4 FP） | translator(FP) throws | `TranslatorThrew`；translator 1 次；filter 0 次 |
| 8 | `filter_minus1_continue`（AV；内 SEH4 filter→-1，外 Cxx） | filter(4) → -1 | `ContinueExecution`；translator 0 次；无 unwind |
| 9 | `scope_order_skip_filter0`（AV；单 SEH4：filter0, filter 3→0, filter 1→1） | filter0 跳过；filter(3)→0；filter(1)→1 | `Selected(0x402)`；filter_hits=2 |
| 10 | `translator_returns_then_outer`（AV；内 Cxx translator 正常返回，外 SEH4 AV） | translator returns；外 filter(1)→1 | `Selected(outer,0x101)`；translator 1 次 |
| 11 | `multi_raw_filter_scopes`（AV；单 SEH4 两个 filter） | 第一个 filter(1)→1 | `Selected(0x501)`；第二个未调用 |
| 12 | `outer_cxx_catch_all_foreign`（AV；内 SEH4 cleanup，外 Cxx catch-all） | cleanup 跳过；catch-all | `Selected(outer,0xCA7A11)` |
| 13 | `fp_filter_minus1_continue`（FP；内 SEH4 FP filter→-1，外 Cxx） | filter(6) → -1 | `ContinueExecution`；translator 0 次 |
| 14 | `translator_throw_no_frame_catch_outer_seh4`（AV；内 Cxx translator throws，外 SEH4 AV） | translator(AV) throws；按设计模型 stop | 设计模型 `TranslatorThrew`；phase2 无 catch；**外层 SEH4 从未被搜索**（与真实 CRT 不符，见 §2.9/§2.10） |

- 该模型也覆盖 `filter=0` 跳过、`filter` 返回 -1（`ContinueExecution`）、CLR 码排除、EHFlags=1、`catch(...)` foreign、`translator` 返回（继续本 frame C++ 匹配）。

判定：**通过（作为设计伪代码的合成验证）**；但场景 14 在真实 MSVC CRT 上出现反例（下面 §2.9）。

### 2.9 P0-4：真实 Windows / MSVC CRT 夹具

**方法**：主 probe 用 MSVC `/EHa`（`ehs_tu.cpp` 用 `/EHs` 单独 TU；`p04_ehs.exe` 是 minimal 独立 exe），全部在 OS 栈上（不切 arena）安装 `_set_se_translator`。`translator_fn` 每次记录 code 后 `throw SEExc{code}`；`translator_returns_fn` 记录后正常返回。SEH filter 直接读 `ExceptionRecord`，或者 C++ catch 捕获 `SEExc`。MSVC 和 clang-cl 22.1.2 都跑；日志 `logs/p04_*.out`。

**MSVC 14.51 结果**：

| case | 事件顺序（seq 摘要） | 关键读数 |
|---|---|---|
| `p04_inner_seh_outer_cxx`（内层 SEH `__except` filter + `__finally`，外层 C++ try/catch(SEExc)） | `BEFORE_FAULT → SEH_FILTER(0xC0000005) → TRANSLATOR(0xC0000005) → FINALLY → CXX_CATCH` | translator_calls=1；finally=1；caught=1。内层 filter 只被调用一次（原 AV）；翻译后的 SEExc 被外层 C++ catch 接住，内层 finally 在 translator 之后、catch 之前运行。 |
| `p04_inner_cxx_outer_seh`（内层 C++ try/catch(int)，外层 SEH `__except` filter） | `BEFORE_FAULT → TRANSLATOR(0xC0000005) → SEH_FILTER(0xC0000005) → SEH_HANDLER` | translator_calls=1；**外层 SEH filter 看到的是原始 AV，而不是 0xE06D7363**；translator 的 SEExc 没有到外层；外层 SEH 处理了原始 AV。 |
| `p04_inner_cxx_nonmatch_outer_cxx`（内层 C++ catch(int)，外层 C++ catch(SEExc)） | `BEFORE_FAULT → TRANSLATOR → TRANSLATOR → CXX_CATCH` | translator_calls=**2**；外层第二次 translator 抛出的 SEExc 被外层 catch 接住。 |
| `p04_translator_returns`（translator 安装为“记录后正常返回”，同 frame catch(...)） | `TRANSLATOR → CXX_CATCH(0xCA7A)` | translator_calls=1；catch(...) 接住原始 AV（/EHa）；支持“translator 返回后继续本 frame 匹配”。 |
| `p04_clr`（`RaiseException(0xE0434352)`；内 C++ try/catch(SEExc)，外 SEH） | `SEH_FILTER(0xE0434352) → SEH_HANDLER(0xE0434352)` | translator_calls=0；CLR 码不走 translator；外层 SEH filter 看到 CLR 码。 |
| `p04_fp`（FP `0xC000008E`；内 SEH FP filter，外 C++） | `SEH_FILTER(0xC000008E) → SEH_HANDLER(0xC000008E)` | translator_calls=0；内层 SEH filter 先接走；外层 C++ 未触发 translator。 |
| `p04_fp_noinner`（FP；无内层 filter，外 C++ catch(SEExc)） | `TRANSLATOR(0xC000008E) → CXX_CATCH(0xC000008E)` | translator_calls=1；FP 码在没有内层 SEH filter 时可达 translator。 |
| `p04_filter_continue`（SEH filter 看到 AV 后 `VirtualProtect` 改页并返回 -1；fault 指令在 `__try` 内） | filter → `VirtualProtect ok=1 old=0x1`，返回 -1 | filter_hits=1；continued=1；`after=1`（faulting load 被重试并成功，`__except` 未执行）。真实 Windows SEH 支持 filter 返回 `EXCEPTION_CONTINUE_EXECUTION` 并重试故障指令。 |
| `p04_ehs`（`/EHs` TU 的 `EhsFrameFault` 含 C++ try/catch，外 SEH `__except`） | — | translator_calls=0；outer_filter_code=0xC0000005；handled=1；caught_in_ehs_frame=0。`/EHs`（EHFlags=1）帧跳过 translator；原始 AV 到外层 SEH。 |

**MSVC CRT 源码/目标证据**（`[已核·本机文档/代码]` / `[推断]`）：
- 本机 VS CRT 源码 `crt\src\vcruntime\risctrnsctrl.cpp` 的 `SehTransFilter`（约 338–376 行）与 `_CallSETranslator`（约 379–422 行）：translator 调用包在 `__try { translator(...) } __except(SehTransFilter(...))`；filter 用 `ExPtrs->ExceptionRecord`（翻译后的异常 record）递归调用 `__InternalCxxFrameHandlerWrapper` 检查**调用 translator 的那个 frame** 的 catch；然后 `*pResult = TRUE` 并返回 `EXCEPTION_EXECUTE_HANDLER`。
- 32 位 CRT 源码 `crt\src\i386\trnsctrl.cpp` 的 `_TranslatorGuardHandler`（约 649–703 行）：在翻译后异常搜索时，递归调用 `__InternalCxxFrameHandlerWrapper` 检查调用 frame；若 `!DidUnwind`（没有 catch 匹配）则 `_UnwindNestedFrames` 后返回 `ExceptionContinueSearch`，让**原始异常**继续向外层 frame 搜索。
- 目标 AGE.EXE 的 `.lst` 在 `0x4E71D4` 有符号 `TranslatorGuardHandler(EHExceptionRecord *, TranslatorGuardRN *, void *, void *)`，大小 `0x9F` 字节（折叠）；`_CallSETranslator` 在 `0x4E70FD`（`seh-bridge.md §1.3.1`）。目标静态链接 MSVC CRT，且该符号名/形态与上述源码一致；但 `.lst` 没有展开 body，本次用 `node tools/disasm-fn.mjs show 0x4E71D4` 得到“落在 folded block，没有函数体可给”，所以**目标 body 的行为等同性仍为 `[推断]/[待核]`**。
- 由此，MSVC 实验结果与源码一致：translator 抛出的 `SE_Exception` 是 **frame-local** 的：只有调用 translator 的那个 frame 的 catch 会被递归匹配；没有匹配则原异常继续搜索（外层 SEH filter 看到原始 code；如果外层也是 C++ 且匹配则 translator 再次被调用）。

**clang-cl 22.1.2 对比**（`*_clang` 日志）：`p04_inner_seh_outer_cxx`、`p04_clr`、`p04_fp`、`p04_fp_noinner`、`p04_filter_continue`、`p04_translator_returns` 与 MSVC 相同；但：
- `p04_inner_cxx_outer_seh`：**translator_calls=0**（MSVC=1），seq 只有 `SEH_FILTER(0xC0000005) → SEH_HANDLER`；clang-cl 的内层 C++ frame（catch(int)）没有调用 translator。
- `p04_inner_cxx_nonmatch_outer_cxx`：**translator_calls=1**（MSVC=2），只有外层 frame 调用了 translator。
- 结论：clang-cl 22.1.2 的 `__CxxFrameHandler3`/`/EHa` 对 translator 的适用 frame 行为与 MSVC 不同（至少对“只有 catch(int) 的 frame”不调用 translator）。这不是目标语义；如果宿主编译本采用 clang-cl，P0-4 类行为会与 MSVC 生成的目标形态不一致，需要单独裁决/验证（`12-build-validation` 的 T-EH/平台构建合同）。`[已核·win64实测]`；原因（clang 的 foreign-eligibility 判定）未进一步定位。

### 2.10 对设计的影响（不改正文；只给核实结论）

1. **T-A 对齐**：`07 §3.3.4` 的“Rsp-8，保持 16 字节调用对齐”必须加条件：仅当故障 RSP 是 16 字节对齐（函数体中有正常栈布局）成立；叶子/无 prologue/部分 prologue 故障的 RSP 可能为 8 mod 16。建议 trampoline 固定使用 frame pointer + 动态对齐，或按故障 RSP 取模选择路径；否则在 win64 上会在 host C++ 抛异常路径出现二次 AV（本原型已复现，RtlCaptureContext+0x126CD7，`info1=-1`）。`[已核·win64实测]`（本工具链/本 shape）。
2. **T-A 可行性**：在 arena 栈上 VEH 修改 `Rip/Rsp` 并返回 `CONTINUE_EXECUTION` 可行；host unwinder 能穿过 trampoline、原故障帧和带 RAII 的多层 guest 形状帧到 arena 内的 catch；destructor 计数、catch 的 SP 在 arena、TEB 恢复均满足。未观察到 `EH_STACK_INVALID` 字段（只观察到 TEB 不正确时 handler 不执行/进程退出）；若要把它当判据，需要额外在 dispatcher 路径取证。**仍需新 lift 以真实的 03/06 生成帧与 guest 状态替换本原型的 host C++ 帧/`GuestThrow`**。
3. **P0-4 关键反例**：设计 §3.5.2 的“translator 抛异常 → host unwinder 从 translator 调用点展开 → 内层帧仍在栈上、SE_Exception 经过内层帧再到译后 catch”**不是目标 MSVC CRT 的完整行为**。真实 CRT 的 `_CallSETranslator`/`TranslatorGuardHandler` 是在调用 frame 的 handler 内递归匹配该 frame 的 catch；匹配失败会恢复原始异常继续向外搜索（外层 SEH4 看到原始 code）；匹配成功时才 unwound 到 catch（内层 cleanup 在相同时刻执行，但内层 SEH **filter** 不会以 `0xE06D7363` 再被调用）。要让 07 的 `guest_dispatch_search`/`GuestExceptionView` 与目标一致，需要：
   - 06/07 的 translator 接口区分“本 frame 有匹配的 SE_Exception catch”与“无匹配 → 继续原 code 搜索”；
   - 不能把 translator 的 throw 简单当成一个新的 host 异常让 host unwinder 跨所有内层帧；否则内层 SEH4 filter 可能被错误地以 `0xE06D7363` 触发（或完全没有触发）以及外层 frame 的搜索/translator 调用次数会不同；
   - 目标 `0x4E71D4` 的 body 行为要由目标 x86 运行/反汇编或新 lift 实测确认（`[待核]`）。
4. **其他支持/约束**：
   - 内层 SEH filter 先于外层 C++ translator（`p04_inner_seh_outer_cxx` 与 `p04_fp`）；`EHFlags=1` 帧跳过 translator（`p04_ehs`）；CLR 码排除（`p04_clr`）；translator 正常返回 → 继续本 frame 匹配（`p04_translator_returns`）；filter `-1` 重试语义真实存在（`p04_filter_continue`）。这些与设计一致。
   - 但“内层 cleanup 是否看到 `0xE06D7363`”：模型里 phase2 cleanup 看到 `0xE06D7363`；真实 MSVC 夹具里内层 `__finally` 确实在 translator 抛出后执行，但内层 SEH filter 没有再次被调用；target 的 SEH4 handler `0x4F1290` 在 unwind 时收到 `0xE06D7363` 是否与目标一致应由 06/07 的实现/新 lift 验证。
   - **Frozen 口径提醒**：所有这些都是宿主 Windows/MSVC CRT 行为；guest 语义仍按 07/06 的 guest 模型实现，shim 不得透传宿主 `_set_se_translator`/`__try/__except`。
5. **TEB/栈**：
   - 05 必须在切到 arena 栈时把 `StackBase/StackLimit` 设到 [top/已提交下限]，并按 05 的预提交策略正确设置 `DeallocationStack`；只设 Base/Limit 会让 guard 页访问静默消耗（§2.5 mode 1）。`GetCurrentThreadStackLimits` 在本机反映 TEB 字段，05/10 的 shim 不能把它当作“系统栈”外部信息（若要 guest 语义，shim 应自己算）。
   - 未提交页不会自动 commit；guard 页在 mode 2 下被 kernel 当作 stack overflow（`0xC00000FD`）而不是 `0x80000001`；05 的栈模型必须把 guard/overflow 分类与设计一致。`[已核·win64实测]`（本机 build；跨 Windows 版本需另测）。
   - 深递归栈溢出在外层 SEH 下仍终止；设计“栈溢出捕获/诊断 + 终止、不恢复”与本实验一致；本原型也没有恢复能力。
6. **UEF**：host `SetUnhandledExceptionFilter` 在 arena 栈上未触发；若 07 使用宿主 UEF 作为兜底会漏掉这些 fault。guest UEF 必须按 10 的 shim 实现，宿主只提供诊断/终止。`[已核·win64实测]`（本机 build/本栈形状；原因未定位）。

---

## 3. 未验证 / 阻塞 / 需要新 lift 或别端验证

1. **真实 guest 帧/描述符未接**：本报告所有 T-A/SEH/C++ 用例的“guest 帧”都是 host C++/asm 原型（RAII/`GuestThrow`），不是 03 生成的 guest 代码，也不是 06 的 `GuestFrameDesc`/`GuestFrameNode`/`call_filter`/`throw_selected`。P0-4 的真实夹具是 host MSVC CRT 的 translator/SEH，不是目标 guest 的 SEH4 结构。需要在新 lift 上接真实 03/06 生成物并重复本报告的关键断言。`[待核]`
2. **目标 `TranslatorGuardHandler` (0x4E71D4) body**：本机 `.lst` 折叠，未独立反汇编；仅有符号名/大小和同源 MSVC CRT 源码。需要目标 x86/WOW64 运行（或在有反汇编器时展开 body）确认目标行为是否与 MSVC 14.51 CRT 一致。特别是目标 `__CxxFrameHandler3`/`FindHandlerForForeignException` 的 `EHFlags`、translator 调用次数、外层 SEH4 是否看到原始 code 需要真实 guest。`[待核]`
3. **P0-1（SSA CONTEXT 可恢复性）不在本 slice**；本报告没有验证 guest ER/CONTEXT/`SE_Exception` 828B 布局、`0x4539B0` translator 的真实运行，也没有运行目标 x86 代码。
4. **`__XcptFilter` 实际 disposition**：真实 CRT 内部的 `__XcptFilter` 不是公开入口，本实验只做了合成的“FP SEH filter”与真实的 `RaiseException(FP code)`；没有直接调用/观测 `__XcptFilter` 的逐码 disposition、signal/PTD 副作用或 `__except1/2`。需要保留给 11/09/06 的唯一 owner 或新 lift。`[待核]`
5. **T-A mid-prologue 的形状有限**：只测了 (a) 手写 asm `push rbp` 后、`sub rsp,0x1000` 前受控 AV；(b) 编译器 stack probe（`_alloca_probe`，`chkstk.asm`）在未提交页的 AV；(c) 大帧 prologue 完成后函数体 fault。没有覆盖 `__EH_prolog3*`/`__SEH_prolog4`、`fuzzy-sp`、动态 `alloca`、`__chkstk` 的不同 CRT 版本、>8KiB 帧的其它编译器形态、N=多线程/新线程入口；Windows 版本差异也需另测（`chkstk.asm` 实现依 CRT/编译器版本可能不同）。`[待核]`
6. **UEF 在 arena 栈上不调用**：本机观测明确，但原因未定位；没有验证是否与 ETHREAD 栈登记、kernel 第二机会路径或 TEB 有关；没有测试 `UnhandledExceptionFilter` 直接调用/`EXCEPTION_CONTINUE_EXECUTION` 返回等其它分支。`[待核]`
7. **跨工具链**：clang-cl 22.1.2 的 P0-4 translator 调用行为与 MSVC 14.51 不同（内层 catch(int) frame 不调用 translator），需要 12/06 决定宿主编译器和生成 EH 形状；本报告未用 clang-cl 构 `/EHs` 小 exe，也未验证 clang-cl 的 `__CxxFrameHandler3` 在 `EHFlags` 上的实现。
8. **多线程/线程入口/TEB 恢复**：所有实验单线程；05 的 `GuestThreadCtx`/per-thread TEB、线程入口 wrapper、`ExitThread`/FLS 回调等未在本报告验证；W1–W12 只做了与 P0-2 相关的子集（arena 映射、切栈/TEB、SEH/C++、guard/未提交/递归、跨切换），没有重做完整 W1–W12 或 W13–W17。
9. **`GetCurrentThreadStackLimits` 的 API 语义随 Windows 版本/内核实现可能不同**；本报告只记录本机 build 26300 的实测。
10. **未处理异常退出码**：`RaiseException` 任意用户码（如 `0x12345678`）的进程退出码出现 `0x02345678`；未分析原因，不影响 guest 的 Fp/C++/AV 码路径结论。`[待核]`

---

## 4. 边界与未做

- **未改 tracked 文件**：本报告是唯一新增的 tracked 文件（`docs/05-redesign/2026-12-18-lift-win-verification/fault-bridge-win64.md`）；所有源码/构建/日志都在 `.tmp/lift-win-verify/fault/`（gitignored）。没有改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、`AGENTS.md`、`CTX.md`、其它 docs。
- 没有 `git add`/`git commit`/改分支；没有动 `E:\Projects\amayui-re-dev`；没有改系统/注册表/服务；没有启动游戏；没有改 `saves/`、`dist/`、`links/`；没有跑全量 `pnpm test`/`pnpm verify`/`ctest`；没有构建产品。
- 负面对照/崩溃 case 全部在独立子进程 + 超时（20 s）下运行；没有宽匹配 kill，只 kill 本次自己启动且超时的子进程（本次没有触发超时）。
- 运行过程没有使用 `subagent`；所有实验由本 slice 亲自在本机执行。
- 参考了：context.md；07/06/05/12 设计文档的相关章节；seh-bridge/cost-fault-bridge/cost-fault-bridge-evidence/stack-arena/summary 的所读章节；本机 VS CRT 源码（只读）；Windows SDK 头（只读）；`.tmp/lift-win-verify/fault/` 下的原型与日志；未把旧审计原型当本轮证据。
- 收口检查：写入本报告后 `git status --porcelain` 显示 `?? docs/05-redesign/2026-12-18-lift-win-verification/`；`git status --porcelain -uall` 在该新目录下除本报告 `fault-bridge-win64.md` 外，还看到 `loader-win64.md`、`memory-arena-win64.md`、`stack-arena-win64.md`、`threads-tls-win64.md`、`toolchain-fp-win64.md`（均为其它 slice 并发写入；本 slice 没有创建/修改/读取它们）。**本 slice 只新增了 `fault-bridge-win64.md`**；没有任何 tracked 文件的 diff（`git diff --stat` 为空）。`[已核·win64实测]`
