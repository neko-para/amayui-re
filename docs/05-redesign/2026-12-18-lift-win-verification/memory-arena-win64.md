# memory-arena-win64 — win x64 验证报告（2026-12-18）

> slice：`win-memory`（04 memory/arena/page 平台事实 E1–E4/E8）。
> 口径：**一次性探针**；只看宿主 Windows 设施的可观测行为，供 shim / 设计假设核对，
> **不是 guest 语义来源**；本报告不裁决 fallback / 产品范围，不改任何设计正文。
> 日期：2026-12-18（Asia/Shanghai）；工作树 `E:\Projects\amayui-re`（main，win32 x64）。

## 0. 结论摘要（先看这个）

| 项 | 结论 | 关键证据/读数 |
|---|---|---|
| 系统信息 | **通过**：页 **4 KiB**、分配粒度 **64 KiB**、用户 VA 上限 `0x00007FFFFFFEFFFF`；OS build **26300**；`VirtualAlloc2` 从 `kernelbase.dll` 可调用 | `GetNativeSystemInfo` page=`0x1000` granularity=`0x10000`；`RtlGetVersion` 10.0.26300；日志 `runs/sysinfo.out.log` |
| **E1 / W1** | **通过（4 GiB 对齐 4 GiB 预留可用）**。`VirtualAlloc2` 要求 `Alignment=4GB` 成功拿到 `0x1E400000000`；候选 `0x100000000`/`0x200000000`/`0x300000000`/`0x400000000` 在独立进程中**四个都成功**；`(base & 0xFFFFFFFF)==0`；`base+0x10000000` commit 一页可读写，`VirtualQuery` 为 `MEM_COMMIT/RW`，`low32(base+handle)==handle`；`VirtualFree(MEM_RELEASE)` 成功 | `runs/e1-va2.out.log`、`runs/e1-cand-0x*.out.log`；见 §2.2 |
| **E2** | **通过**：4 KiB 页粒度下 commit/decommit/recommit/protect/guard 的 `VirtualQuery` 状态与保护字段已实测；新页读 0、已提交再 commit 保内容、decommit 再 commit 清零；`PAGE_GUARD` 访问→`0x80000001`，**dispatch 到 VEH/SEH 时 guard 位已清除**；未提交邻页→AV；NOACCESS/RO 写→AV；`PAGE_NOACCESS|PAGE_GUARD` 被 `VirtualProtect` 拒绝（87），`PAGE_READONLY|PAGE_GUARD` 可用 | `runs/e2-*.out.log`；见 §2.3 |
| **E3** | **通过（仅 OS 事实，未接 04 分类器）**：读/写 AV 的 `ExceptionInformation[0]` 实测 **0=读 / 1=写 / 8=执行**；AV/guard 的 fault 地址、`ExceptionAddress`、`RIP` 与 `VirtualQuery` 页状态可记录；按「异常码 + 页状态」可区分 `NotCommitted` / `NoAccess` / `Protection` / `Guard`。**guard 位在 handler 看到的 `VirtualQuery` 里已经是清除后的值** | `runs/e3-*.out.log`、`runs/e2-noaccess-*.out.log`、`runs/e2-ro-write.out.log`；见 §2.4 |
| **E4** | **通过（行为已记录；一处与 04 §3.7 措辞不一致）**：hint 冲突→失败 `487`，不搬到别处；未 reserve 的显式 `COMMIT`→`487`；`RESERVE|COMMIT` 于已保留区域→`487`；`VirtualFree(MEM_RELEASE)` 带非零 size→`87`、非基址→`487`；`VirtualAlloc(NULL, …, MEM_COMMIT)` **成功**并新建已提交区域；未对齐 hint **向下取整到 64 KiB 粒度**（不是失败）。`MEM_TOP_DOWN` 取样地址高于普通分配 | `runs/e4-*.out.log`；见 §2.5 |
| **E8** | **通过（仅 OS 事实，未实现 SMC）**：`PAGE_EXECUTE_READ` 可执行、写入→AV；`PAGE_EXECUTE_READWRITE` 可写可执行；本机 x64 同线程写入代码后**不调用** `FlushInstructionCache` 也观察到新指令（99），调用后再执行也正确（123，函数返回 1/err=0）；`PAGE_EXECUTE` 写入→AV，但本机**读该页未 fault**；代码页 guard 执行→`0x80000001` | `runs/e8-*.out.log`；见 §2.6 |
| 可选：`MEMORY_BASIC_INFORMATION` | host win64 `sizeof=48`，字段偏移已记录；**32 位 guest 布局未测**（本机无 32 位进程/按共用约束不做） | `runs/opt-mbi.out.log`；见 §2.7 |

## 1. 环境与复现

### 1.1 环境（2026-12-18 实测）

- OS：Windows 11 家庭版 中文版，`RtlGetVersion` **10.0.26300**（build 26300）；`cmd /c ver`：`10.0.26300.10251`；x64（`_WIN64=1`、`IsWow64Process=0`、`sizeof(void*)=8`）。
- CPU/系统：AMD Ryzen 7 7735H with Radeon Graphics；`GetNativeSystemInfo` `dwNumberOfProcessors=16`、`wProcessorArchitecture=9`（AMD64）、`dwProcessorType=8664`。
- 页大小 / 分配粒度 / 地址空间上限（`GetNativeSystemInfo` 与 `GetSystemInfo` 一致）：
  - `dwPageSize = 0x1000`（4 KiB）
  - `dwAllocationGranularity = 0x10000`（64 KiB）
  - `lpMinimumApplicationAddress = 0x0000000000010000`
  - `lpMaximumApplicationAddress = 0x00007FFFFFFEFFFF`
- `VirtualAlloc2`：`GetProcAddress(kernelbase.dll, "VirtualAlloc2")` 返回非空（`00007FF84DADA3C0`，每次进程 ASLR 地址不同）；`kernel32.dll` 上该导出为空（`VirtualAlloc` 在 kernel32 可用）。实际调用成功（见 E1）。
- 编译器：MSVC **19.51.36256 for x64**（`_MSC_VER=1951`、`_MSC_FULL_VER=195136256`、`_MSVC_LANG=201703`）；`cl` 不在默认 PATH，经 `vcvars64.bat` 调用。
- 构建命令（在仓库根执行，产物落在 `.tmp/lift-win-verify/memory/probe.exe`；构建日志 `build.log`）：

  ```powershell
  cmd /c 'call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /EHa /D_CRT_SECURE_NO_WARNINGS /Fe:"E:\Projects\amayui-re\.tmp\lift-win-verify\memory\probe.exe" "E:\Projects\amayui-re\.tmp\lift-win-verify\memory\probe.cpp"'
  ```

  说明：本报告中的 AV/guard 捕获使用 **SEH `__try/__except`（`/EHa`）+ 进程级 VEH（`AddVectoredExceptionHandler`，返回 `EXCEPTION_CONTINUE_SEARCH`）**。
  VEH/SEH 记录器只写静态结构并调用 `VirtualQuery`，**不调用堆分配 / `printf`**；打印在 handler 返回之后由主线程完成。
- 运行命令（每个 case 由父 PowerShell 脚本作为**独立子进程**启动，15 s 超时，日志写到 `runs/<case>.out.log`）：

  ```powershell
  pwsh -NoProfile -File E:\Projects\amayui-re\.tmp\lift-win-verify\memory\run_all.ps1
  ```

  `run_all.ps1` 以 `Start-Process ... probe.exe --case <name> [arg]` 启动；所有 case 本次 **exit=0 / 无超时**（`run_all.log`、`runs/summary.json`）。
  探针源码 `probe.cpp`、构建日志 `build.log`、全部 stdout/stderr 均在 `.tmp/lift-win-verify/memory/`。
- 所有负例都在自建进程内，使用 `SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX|SEM_NOOPENFILEERRORBOX)`；结束后 `VirtualFree` 释放。没有修改注册表/服务/系统配置，没有加载游戏或产品 DLL。

## 2. 逐项结果

### 2.1 系统信息 / OS build / 页大小 / 分配粒度

- 实验：`probe.exe --case sysinfo`（`runs/sysinfo.out.log`）。
- 读数（[已核·win64实测]）：
  - `GetNativeSystemInfo`: `wProcessorArchitecture=9`；`dwPageSize=0x1000`；`dwAllocationGranularity=0x10000`；
    `lpMinimumApplicationAddress=0x10000`；`lpMaximumApplicationAddress=0x7FFFFFFEFFFF`；`dwNumberOfProcessors=16`。
  - `GetSystemInfo`: 同 page=`0x1000`、granularity=`0x10000`、maxApp=`0x7FFFFFFEFFFF`。
  - `RtlGetVersion`: `status=0x0 version=10.0 build=26300 platform=2`。
  - `IsWow64Process=0`，`sizeof(void*)=8`。
  - `VirtualAlloc2`：kernelbase=`00007FF84DADA3C0`、kernel32=`0`；`VirtualAlloc`（kernel32）=`00007FF84EE13160`。
  - `sizeof(MEMORY_BASIC_INFORMATION)=48`；`sizeof(SYSTEM_INFO)=48`。
  - `sizeof(MEM_ADDRESS_REQUIREMENTS)=24`；`sizeof(MEM_EXTENDED_PARAMETER)=16`。
- 判定：**通过**。设计假设中的“宿主页不硬编码、由 `GetSystemInfo` 取”在 win64 实测为 **4 KiB**；分配粒度为 **64 KiB**。地址空间上限为 `0x7FFFFFFEFFFF`（本进程 x64 用户 VA 上界），未做 VA 耗尽实验。

### 2.2 E1 / W1 — 4 GiB 对齐 4 GiB arena

#### E1a：`VirtualAlloc2` + `Alignment=4GB`

- 实验：`probe.exe --case e1-va2`（`runs/e1-va2.out.log`）。
- 调用：`VirtualAlloc2(GetCurrentProcess(), NULL, 0x100000000, MEM_RESERVE, PAGE_NOACCESS, &param, 1)`；
  `MEM_ADDRESS_REQUIREMENTS` 全零后 `Alignment = 0x100000000`，`LowestStartingAddress=0`、`HighestEndingAddress=0`；`param.Type=MemExtendedParameterAddressRequirements`。
- 读数（[已核·win64实测]）：
  - `req.Alignment=0x100000000`，`Lowest=0`，`Highest=0`。
  - 返回 `base=0x000001E400000000`，`err=0`（`GetLastError`）。
  - `base & 0xFFFFFFFF = 0` → `align4g=1`；`base >= 0x100000000` → `gte4g=1`。
  - `VirtualQuery(base)`：`Base=0x1E400000000`、`AllocBase=0x1E400000000`、`AllocProt=0x1(NOACCESS)`、
    `RegionSize=0x100000000`、`State=0x2000(RESERVE)`、`Protect=0x0`、`Type=0x20000(PRIVATE)`。
  - 在 `base+0x10000000`（handle=`0x10000000`）执行 `VirtualAlloc(host, 0x1000, MEM_COMMIT, PAGE_READWRITE)` → 成功；
    `VirtualQuery`：`Base=0x1E410000000`、`AllocBase=0x1E400000000`、`RegionSize=0x1000`、`State=0x1000(COMMIT)`、
    `Protect=0x4(READWRITE)`、`AllocProt=0x1(NOACCESS)`。
  - 写入/读取：写 `0x12345678` 后读回 `0x12345678`（`write_read_ok=1`）。
  - `(uintptr_t)host & 0xFFFFFFFF = 0x10000000`，与 handle `0x10000000` 相等 → `match=1`。
  - `VirtualFree(base, 0, MEM_RELEASE)` → 返回 `1`、`err=0`；释放后 `VirtualQuery(base)` 为 `MEM_FREE`（RegionSize 变大、`AllocBase=0`）。
- 额外调用（约束核对）：`VirtualAlloc2(base=0x100000000, size=4GB, requirements.Alignment=4GB)` → **失败** `err=87`（`ERROR_INVALID_PARAMETER`）。同地址、`ParameterCount=0`（无 requirements）→ 成功，返回 `base=0x100000000`、`align4g=1`、`exact_hint=1`（`runs/e1-va2-both.out.log`）。
  这与 `stack-arena` 引用的文档一致：非全零 requirements **不能**与显式 `BaseAddress` 同用。

#### E1b：候选 `VirtualAlloc` 固定基址

- 实验：`probe.exe --case e1-cand 0x100000000` / `0x200000000` / `0x300000000` / `0x400000000`，四个独立进程（`runs/e1-cand-0x*.out.log`）。
- 调用：`VirtualAlloc((void*)hint, 0x100000000, MEM_RESERVE, PAGE_NOACCESS)`。
- 读数（[已核·win64实测]，每个地址单独进程）：

  | 候选 | 结果 | base | `align4g` | commit/读写 | 低 32 位匹配 | release |
  |---|---|---|---|---|---|---|
  | `0x100000000` | 成功，err=0 | `0x100000000` | yes | 成功 | yes | ok，释放后 `MEM_FREE` |
  | `0x200000000` | 成功，err=0 | `0x200000000` | yes | 成功 | yes | ok，释放后 `MEM_FREE` |
  | `0x300000000` | 成功，err=0 | `0x300000000` | yes | 成功 | yes | ok，释放后 `MEM_FREE` |
  | `0x400000000` | 成功，err=0 | `0x400000000` | yes | 成功 | yes | ok，释放后 `MEM_FREE` |

- 每个成功 case 的 `VirtualQuery` 同样为 `State=MEM_RESERVE`、`AllocProt=NOACCESS`、`RegionSize=0x100000000`；commit 一页后为 `MEM_COMMIT/RW`；`low32(base+handle)==handle`。
- 对照（[已核·win64实测]）：`VirtualAlloc(NULL, 0x100000000, MEM_RESERVE, PAGE_NOACCESS)` → 成功，但返回 `0x134ED7B0000`，`align4g=0`（`runs/e1-null-4g.out.log`），说明默认 `VirtualAlloc` **不保证** 4 GiB 对齐。

#### E1 判定 / 影响

- **判定：通过**（`VirtualAlloc2` 对齐路径与四个候选基址路径都成功；失败路径本次未触发，因此“候选失败后的 GetLastError / 已占用区间扫描”在本轮没有实测读数）。
- 对设计：W1 在**本机**成立；但本机结果不能外推到其他 Windows 配置，候选扫描 + 对齐校验仍是必要的。`VirtualAlloc2` non-zero requirements 与显式 base 不能同时给的约束在本机得到确认。

### 2.3 E2 — 4 KiB 页状态 / 提交 / 保护 / guard / 未提交邻页

#### E2a：状态与保护、`VirtualQuery` 字段（`runs/e2-pages.out.log`、`runs/e2-protect.out.log`）

观察（[已核·win64实测]）：

| 步骤 | `VirtualQuery` 读数 |
|---|---|
| `VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS)` | `State=MEM_RESERVE`、`Protect=0x0`、`AllocProt=0x1(NOACCESS)`、`RegionSize=0x10000`、`Type=PRIVATE`、`AllocBase=base` |
| commit 第一页 4 KiB（RW） | `State=MEM_COMMIT`、`Protect=0x4(READWRITE)`、`RegionSize=0x1000`、`AllocProt` 仍为 `NOACCESS` |
| 查询相邻第二页（未提交） | `State=MEM_RESERVE`、`Protect=0x0`、`RegionSize=0xf000`、`AllocBase=base` |
| 第一页写 `0x11223344`，已提交页再次 `MEM_COMMIT` | 读回仍为 `0x11223344`（不归零） |
| commit 第二页（新页） | 读回 `0x00000000` |
| `VirtualProtect(p0, RW -> RO)` | 返回 `old=0x4`；之后 `VirtualQuery` `Protect=0x2(READONLY)`、`State=MEM_COMMIT` |
| `VirtualProtect(p0, RO -> RW)` | 返回 `old=0x2`；之后 `Protect=0x4` |
| 对 **RESERVED** 页调用 `VirtualProtect(..., PAGE_READWRITE)` | **失败 `err=487`**，`old` 不变，页仍 `RESERVE/Protect=0` |
| `VirtualFree(p0, 0x1000, MEM_DECOMMIT)` | `State=MEM_RESERVE`、`Protect=0x0`（不再保留提交状态） |
| 重新 `MEM_COMMIT` p0 | 读回 `0x00000000`（decommit 后重提交清零） |
| `VirtualFree(base, 0, MEM_RELEASE)` | `State=MEM_FREE`、`Protect=0x1(NOACCESS)`、`AllocBase=0`、`AllocProtect=0`、`Type=0` |

补充（`runs/e2-protect.out.log`）：`PAGE_NOACCESS` 提交页可经 `VirtualProtect` 设为 `(PAGE_READWRITE|PAGE_GUARD)`；`VirtualQuery` 的 `Protect` 用 **`0x104` = `PAGE_READWRITE`（0x4）| `PAGE_GUARD`（0x100）** 表示；再 `VirtualProtect` 回 RW 后 `Protect=0x4`。`PAGE_GUARD` 位可由 `VirtualProtect` 清除，也可由一次访问触发异常后由 OS 清除。

#### E2b：`PAGE_GUARD` 访问与 guard 位清除

所有 guard 负例都在独立进程，包含 `VEH` + `SEH` 两层记录（`runs/e2-guard-*.out.log`、`runs/e2-guard-vehcontinue.out.log`、`runs/e8-guard-exec.out.log`）。

- 读 guard（页 RW|GUARD，先写 `0xCAFEBABE`）：访问得到 **`0x80000001` (`STATUS_GUARD_PAGE_VIOLATION`)**，
  `ExceptionInformation`：`numParams=2`、`info0=0`（READ）、`info1=页内地址`；`ExceptionAddress=RIP=调用方指令地址`。
  - 在 **VEH** 记录时 `VirtualQuery` 已经是 `State=MEM_COMMIT`、`Protect=0x4(READWRITE)`；**SEH** 记录时也是 `0x4`。
    即 **guard 位在异常分发给 VEH/SEH 之前已被 OS 清除**（不是等到 handler 返回 `CONTINUE_EXECUTION` 才清除）。
  - 随后第二次读同页成功，读回 `0xCAFEBABE`。
- 写 guard（页 RW|GUARD）：得到 `0x80000001`、`info0=1`（WRITE）、`info1=页内地址`；handler 中 `VirtualQuery` 的 `Protect=0x4`（guard 已清除）；第二次写成功，读回新值。
- `PAGE_READONLY|PAGE_GUARD`（`runs/e2-guard-ro.out.log`）：`VirtualProtect` 成功；`VirtualQuery` 显示 `0x102`；读触发 `0x80000001`、`info0=0`；在 VEH/SEH 中 `Protect=0x2(READONLY)`（guard 已清除）；第二次读成功，读回原值 `0x0BADF00D`。
- `PAGE_EXECUTE_READ|PAGE_GUARD`（`runs/e8-guard-exec.out.log`）：执行该页代码触发 `0x80000001`、`info0=8`（EXECUTE）；
  `ExceptionAddress=RIP=执行入口地址`，`info1=同一地址`；VEH/SEH 中 `Protect=0x20(EXECUTE_READ)`（guard 已清除）；第二次执行返回 42。
- **VEH `CONTINUE_EXECUTION` 对照**（`runs/e2-guard-vehcontinue.out.log`）：VEH 对 guard 异常返回 `EXCEPTION_CONTINUE_EXECUTION`，`continueCount=1`；
  被中断的 volatile 读重试后返回值 `0x5a5a5a5a`，没有进入 SEH；随后 `VirtualQuery` 为 `Protect=0x4`，第二次读也成功。说明无论 handler 是否继续执行，guard 访问后页都只剩底层保护。
- **`PAGE_NOACCESS|PAGE_GUARD`**：`VirtualProtect` **失败 `err=87`**（页保持原 `RW`，`old` 不变，未产生 guard）；随后读/写均成功且无异常（`runs/e2-guard-noaccess.out.log`）。
  即在本机 win64 上，`PAGE_NOACCESS` 与 `PAGE_GUARD` 不能通过 `VirtualProtect` 组合。

#### E2c：未提交邻页 / 未提交页 / 无权限 / 只读

- 未提交邻页（同一 64 KiB 保留区内，p0 已提交，p1 未提交）：读 p1 得到 `0xC0000005`（AV）、`info0=0`、`info1=p1`；
  handler 中 `VirtualQuery(p1)` 为 `State=MEM_RESERVE`、`Protect=0x0`、`RegionSize=0xf000`；p1 仍保持未提交，p0 仍 `MEM_COMMIT` 且值 `0xCAFE1234` 完好（`runs/e2-adjacent-uncommitted-read.out.log`）。
- 未提交页读/写（独立进程）：读/写均 `0xC0000005`，`info0=0/1`，`info1=访问地址`；页仍 `State=MEM_RESERVE`、`Protect=0x0`，没有被自动提交（`runs/e2-uncommitted-read.out.log`、`runs/e2-uncommitted-write.out.log`）。
- `PAGE_NOACCESS` 已提交页：读/写均 `0xC0000005`，`info0=0/1`，页仍 `MEM_COMMIT` + `Protect=0x1(NOACCESS)`（`runs/e2-noaccess-read.out.log`、`runs/e2-noaccess-write.out.log`）。
- `PAGE_READONLY` 已提交页：读成功（`0x1234`）；写 `0xC0000005`、`info0=1`；页仍 `MEM_COMMIT` + `Protect=0x2(READONLY)`（`runs/e2-ro-write.out.log`）。
- 页粒度：`VirtualQuery` 在状态切换处按 **`0x1000`** 分段（`RegionSize=0x1000`，相邻未提交段为 `0xf000`）；与 `dwPageSize=0x1000` 一致。本机 win64 **不存在** macOS 16 KiB 宿主页的“同一宿主页内部分提交”问题。

#### E2 判定

- **判定：通过**（状态/保护/guard/未提交/清零/重提交语义全部有实测读数）。
- 对设计（仅陈述事实，不裁决）：win64 host page 为 4 KiB，因此 Full 的 4 KiB guest 页模型与宿主页粒度一致；Stage0 无检查路径的“宿主页粗化”问题在 win64 上不因 4 KiB/16 KiB 差异出现（但仍取决于未来是否在别处使用更大页）。

### 2.4 E3 — trap 分类（异常码 / 访问类型 / `ExceptionInformation` / 页状态）

- 实验：`e3-exec-nx`、`e3-free-read`、`e2-*` 负例；每个故障在独立进程、VEH + SEH 捕获，记录 `EXCEPTION_RECORD` 与 handler 内 `VirtualQuery`。
- 读数的统一形状（[已核·win64实测]）：`ExceptionCode`、`NumberParameters=2`、`ExceptionInformation[0]`（访问类型）、
  `ExceptionInformation[1]`（数据地址 / 执行地址）、`ExceptionAddress`、`Context.Rip`、handler 内 `VirtualQuery` 的 `State/Protect/RegionSize/AllocBase`。

| 负例 | 异常码 | `info0` | `info1` / `ExceptionAddress` | handler 内页状态（`VirtualQuery`） | 可归属的分类（按 04 §3.5 名称） |
|---|---|---|---|---|---|
| 读/写已提交 `PAGE_NOACCESS` | `0xC0000005` | `0` / `1` | 数据地址 / 指令地址 | `MEM_COMMIT`、`Protect=0x1(NOACCESS)` | `NoAccess`（已提交且无权限） |
| 读/写未提交（RESERVE）页 | `0xC0000005` | `0` / `1` | 数据地址 / 指令地址 | `MEM_RESERVE`、`Protect=0x0` | `NotCommitted`（`state != Committed`） |
| 读 FREE 页（先 reserve 再 release） | `0xC0000005` | `0` | 数据地址 / 指令地址 | `MEM_FREE`、`Protect=0x1(NOACCESS)` | `NotCommitted`（Free 也非 Committed） |
| 写 `PAGE_READONLY` | `0xC0000005` | `1` | 数据地址 / 指令地址 | `MEM_COMMIT`、`Protect=0x2(READONLY)` | `Protection`（已提交但违反保护） |
| 执行 NX 的 `PAGE_READWRITE` 页 | `0xC0000005` | `8` | 入口地址 / 入口地址 | `MEM_COMMIT`、`Protect=0x4(READWRITE)` | `Protection`（execute 不在允许方向内） |
| 写 `PAGE_EXECUTE_READ` 页 | `0xC0000005` | `1` | 数据地址 / 指令地址 | `MEM_COMMIT`、`Protect=0x20(EXECUTE_READ)` | `Protection` |
| 读/写 `PAGE_GUARD` 页 | `0x80000001` | `0` / `1` | 数据地址 / 指令地址 | `MEM_COMMIT`、`Protect` **已不含 guard**（如 `0x4` 或 `0x2`） | `Guard`（**必须按异常码/04 自己的页表判断，不能依赖 post-fault 的 `VirtualQuery` guard 位**） |
| 执行 `PAGE_EXECUTE_READ|PAGE_GUARD` 页 | `0x80000001` | `8` | 入口地址 / 入口地址 | `MEM_COMMIT`、`Protect=0x20(EXECUTE_READ)` | `Guard` |

- `ExceptionAddress` / `RIP`：数据 fault 时指向发起访问的指令（在 probe 中是 `0x7FF7...` 代码段），`info1` 指向数据地址；执行 fault 时 `ExceptionAddress=info1=入口地址`。二者都可区分。
- handler 安全性：上面所有记录的 `VirtualQuery` 都在 VEH/SEH 记录器中直接完成（无堆分配、无 `printf`、只用静态 `FaultRec` 结构和固定大小 MBI），本机实测可返回；这对 04/07 的“trap 上下文只读页状态、不分配”是正向的 OS 事实。
- **注意**：`PAGE_GUARD` 的 guard 位在 VEH/SEH 记录器执行时已经清除；因此若实现想用“页状态里的 guard 位”在 trap 处理器里分类，`VirtualQuery` 会给出假的“非 Guard”。必须使用异常码 `0x80000001`（或 04 自己维护的页状态表，不依赖 host 的 guard 位）。
- **`PAGE_EXECUTE` 的读行为**（[已核·win64实测]）：`PAGE_EXECUTE` 页读 `+0x100` **未产生异常**（`e8-exec-only-read`，`g_last=0x7ead`），写入产生 AV（`info0=1`，`e8-exec-only-write`）；执行成功。这与“PAGE_EXECUTE 禁止读”的文档措辞在本机观察不一致，记录为实际读数，供 04 的 `Prot`/host 保护映射参考。
- **判定：通过（OS 事实层面）**。未实现 04 的 `classify()` / 07 的 `FaultRecord`，也未在产品路径验证。

### 2.5 E4 — `VirtualAlloc` / `VirtualFree` 组合、hint、清零与 LastError

#### E4a：保留 / 提交 / 释放（`runs/e4-alloc.out.log`）

| 操作 | 结果 | `GetLastError` | 页状态 / 备注 |
|---|---|---|---|
| `VirtualAlloc(NULL, 0x4000, MEM_RESERVE, PAGE_NOACCESS)` | 成功，返回 `0x204F3A50000`（64 KiB 对齐） | 0 | `MEM_RESERVE`、`Protect=0`、`AllocProtect=NOACCESS`、`RegionSize=0x4000` |
| `VirtualAlloc(r, 0x1000, MEM_COMMIT, PAGE_READWRITE)` | 返回 `r` | 0 | `MEM_COMMIT`、`Protect=RW`、`RegionSize=0x1000` |
| 再写 `0xDEADBEEF` 后重新 `MEM_COMMIT` 同页 | 成功，返回原地址 | 0 | 值仍为 `0xDEADBEEF`（已提交页重提交不清零） |
| `VirtualAlloc(r, 0x10000, MEM_RESERVE, PAGE_NOACCESS)`（hint 与已有保留重叠） | 失败，返回 `0` | **487** | `VirtualQuery(r)` 仍为原 `MEM_COMMIT/RW`；未被搬到别处 |
| 对已保留的 r 做 `MEM_RESERVE|MEM_COMMIT` | 失败，返回 `0` | **487** | 不重复保留 |
| 对保留区内未提交页 `r+0x2000` 只做 `MEM_COMMIT` | 成功 | 0 | 新页读 0；`VirtualQuery` 显示该页独立 `MEM_COMMIT/RW` |
| `VirtualAlloc(free_explicit, 0x1000, MEM_COMMIT, RW)`（未 reserve 的显式地址） | 失败，返回 `0` | **487** | 显式 commit 必须落在已保留范围 |
| 同一空闲地址 `MEM_RESERVE|MEM_COMMIT` | 成功 | 0 | `RegionSize=0x4000`、`State=MEM_COMMIT`、`Protect=RW`、`AllocProtect=RW` |
| `VirtualFree(r, 0x1000, MEM_DECOMMIT)` | 成功 | 0 | `State=MEM_RESERVE`、`Protect=0` |
| 对已 decommit 页再 `MEM_COMMIT` | 成功 | 0 | 读回 `0x00000000`（清零） |
| 对仅保留、未提交页 `r+0x3000` 做 `MEM_DECOMMIT` | 成功 | 0 | 无内容可退；记录为成功调用 |
| `VirtualFree(r, 0x1000, MEM_RELEASE)`（基址但 size 非 0） | 失败 | **87** | 未释放 |
| `VirtualFree(r+0x1000, 0, MEM_RELEASE)`（非基址） | 失败 | **487** | 未释放 |
| `VirtualFree(r, 0, MEM_RELEASE)` | 成功 | 0 | `MEM_FREE`、`Protect=NOACCESS`、`AllocBase=0`、`AllocProtect=0` |

#### E4b：hint 冲突 / 已保留区域（`runs/e4-hint-conflict.out.log`）

- `A = VirtualAlloc(NULL, 0x10000, MEM_RESERVE, PAGE_NOACCESS)` 成功。
- `VirtualAlloc(A, 0x10000, MEM_RESERVE, ...)` → **失败 487**；`VirtualQuery(A)` 不变（仍是原 `MEM_RESERVE`）。
- `VirtualAlloc(A, 0x1000, MEM_RESERVE, ...)` → **失败 487**。
- `VirtualAlloc(A+0x2000, 0x1000, MEM_COMMIT, RW)` → **成功**（hint 落在已保留区内用于 commit）。
- 对已有保留区 `A+0x2000` 用 `MEM_RESERVE|MEM_COMMIT` → **失败 487**。
- `B = VirtualAlloc(NULL, ...)` 成功（地址 `A+0x10000` 附近，成功调用时 `GetLastError` 已被清零/未依赖）。
- 释放 A 后再用 hint=A reserve → 成功且**精确返回 A**（`got_hint=1`）。
- 结论：hint 冲突时 Windows **失败（487），不静默换地址**；hint 用于已有保留区的 commit 时成功。没有观察到落别处。

#### E4c：`lpAddress == NULL` 的 COMMIT、未对齐 hint、`MEM_TOP_DOWN`

- `VirtualAlloc(NULL, 0x1000, MEM_COMMIT, PAGE_READWRITE)` → **成功**，返回一个 `State=MEM_COMMIT`、`Protect=RW`、`RegionSize=0x1000`、`AllocProtect=RW` 的区域（`runs/e4-commit-null.out.log`）。即本机 win64 上“只有 COMMIT、没有显式 reserve”会自动建立已提交区域。
- 未对齐 hint（`runs/e4-unaligned.out.log`）：先 reserve 再 release 得到基址 `r`，然后
  `VirtualAlloc(r+0x1234, 0x4000, MEM_RESERVE, PAGE_NOACCESS)` → 返回 **`r`**（不是失败）；`RegionSize=0x6000`。
  即 `lpAddress` 向下取整到分配粒度（64 KiB），并因结束地址 `r+0x5234` 向上取整到页边界，区域大小变成 `0x6000`。
- `MEM_TOP_DOWN`（`runs/e4-topdown.out.log`）：同一进程内普通分配 `0x140D7960000`、`MEM_TOP_DOWN` 分配 `0x7FF4A32B0000`，`topdown_higher=1`（仅一次取样，不作为稳定性判据）。
- 判定：**通过（行为记录）**。失败码 `487`/`87` 与成功/失败分界已实测；未做多线程/压力/容量耗尽。

#### E4 对设计的影响（不改正文）

1. **win64 的 hint 语义与 04 §3.7 的“不对齐→失败”措辞不一致**：实际 Windows 对未对齐 `lpAddress` 是**向下取整到分配粒度**再处理，结束地址按页边界向上取整（本机 `r+0x1234`/`0x4000` → 返回 `r`、`RegionSize=0x6000`），不是返回错误。04 §3.7 若要“按 Win32 文档”实现 `VirtualAlloc` 的 hint，应重新核对此处；本报告不裁决设计应否改为精确/失败语义，只给出 win64 实测。
2. **`VirtualAlloc(NULL, size, MEM_COMMIT, prot)` 在本机成功并新建区域**：04 §3.7 已写“若文档允许则新建区间”，本机行为是该分支会实际发生（不是必然失败），实现时需明确 shim 对 `lpAddress==NULL` 的 `MEM_COMMIT` 走哪条语义（不在此裁决）。
3. `VirtualQuery` 的 `AllocationProtect` 是**原始分配时的保护**（reserve 为 NOACCESS 后 commit RW，`AllocProtect` 仍为 NOACCESS；`RESERVE|COMMIT` 一起分配时 `AllocProtect=RW`），与当前 `Protect` 不同；`State=MEM_RESERVE` 时 `Protect` 字段返回 **0**（不是 `PAGE_NOACCESS`），`MEM_FREE` 时 `Protect` 为 `PAGE_NOACCESS`。shim 构造 32 位 `MEMORY_BASIC_INFORMATION` 时必须保留独立字段（不能用当前 protect 反推），尤其是 `AllocationProtect` 和 reserve 的 `Protect=0`。
4. `MEM_TOP_DOWN` 只是本机一次取样高位地址；设计不依赖固定地址，符合“地址值不是 guest 语义”的口径。

### 2.6 E8 — 代码页保护 / 写 / 执行 / `FlushInstructionCache`

- 实验：`runs/e8-code.out.log`、`runs/e8-rx-write.out.log`、`runs/e8-exec-only-read.out.log`、`runs/e8-exec-only-write.out.log`、`runs/e8-guard-exec.out.log`。
- 代码页（probe 自己的 host 页，**不是**产品 arena；只测 OS 页保护行为）：
  1. 分配 `MEM_RESERVE|MEM_COMMIT`、`PAGE_READWRITE` 的页，写入 `mov eax,42; ret`（`B8 2A 00 00 00 C3`）。
  2. `VirtualProtect(..., PAGE_EXECUTE_READ)` → 成功，`old=0x4(READWRITE)`；`VirtualQuery` 显示 `Protect=0x20(EXECUTE_READ)`；执行返回 **42**。
  3. 写 `PAGE_EXECUTE_READ` 页（`+0x100`）→ `0xC0000005` AV，`info0=1`（WRITE），`info1=写入地址`，`ExceptionAddress` 为指令地址；页保护仍为 `0x20`。
  4. `VirtualProtect(..., PAGE_EXECUTE_READWRITE)` → 成功，`old=0x20(EXECUTE_READ)`；`VirtualQuery` 显示 `0x40(EXECUTE_READWRITE)`。
  5. 写 `mov eax,99; ret` 后**不调用** `FlushInstructionCache` 直接执行 → 返回 **99**。
  6. 写 `mov eax,123; ret` → `FlushInstructionCache(GetCurrentProcess(), page, 0x1000)` 返回 **1**、`err=0`；再执行 → 返回 **123**。
  7. `PAGE_EXECUTE`（仅执行）页：写 `+0x100` → AV `info0=1`；读 `+0x100` **未 fault**（返回成功，见 §2.4）；执行代码返回 **42**；`VirtualQuery` 显示 `Protect=0x10(EXECUTE)`。
  8. `PAGE_EXECUTE_READ|PAGE_GUARD` 页执行 → `0x80000001`，`info0=8`；handler 中 `VirtualQuery` 已为 `0x20`（guard 清除）；第二次执行成功。
- 判定：**通过（OS 事实）**。
- 对设计（不实现 SMC，仅列 OS 能力）：
  - OS 可以给代码页设 `PAGE_EXECUTE_READ`，此时写会得到 AV（可用于“写代码页”检测的宿主页保护基础）；也可以设 `PAGE_EXECUTE_READWRITE`，此时写被允许（不提供检测）。
  - `PAGE_GUARD` 可在 RW/RO/RX 页上提供**一次性**访问 trap（写/读/执行都带 `info0`），但 guard 位在异常分发时已清除；如需持续检测，每次处理后要重新设置，且不能与 `PAGE_NOACCESS` 组合（本机 87）。
  - 本机 x64 同线程的代码写入**不调用** `FlushInstructionCache` 也能被后续执行看到；调用它返回成功但本次没有观察到差异。这只是本机行为，不能当成跨平台/跨核或 SMC 支持的语义保证。
  - 04 设计说“arena 从不映射为可执行、guest 代码不执行 arena 字节”：本 E8 测的是 probe 私有页的 OS 保护/缓存行为，不改变该设计前提；未在目标 guest 路径上验证是否发生写代码页（E8 的已知路径部分仍待后续 lift）。

### 2.7 可选：win64 `MEMORY_BASIC_INFORMATION` 布局 / 字段可用性

- 实验：`probe.exe --case opt-mbi`（`runs/opt-mbi.out.log`）。
- 读数（[已核·win64实测]）：
  - `sizeof(MEMORY_BASIC_INFORMATION)=48`，`alignof=8`。
  - 字段偏移：`BaseAddress=0`、`AllocationBase=8`、`AllocationProtect=16`、`PartitionId=20`、`RegionSize=24`、`State=32`、`Protect=36`、`Type=40`。
  - 字段宽度：`sizeof(void*)=8`、`DWORD=4`、`WORD=2`、`SIZE_T=8`。
  - `sizeof(MEM_ADDRESS_REQUIREMENTS)=24`、`sizeof(MEM_EXTENDED_PARAMETER)=16`。
- 32 位 guest 的 `MEMORY_BASIC_INFORMATION`（28 B 口径）**未在本机测量**：按共用约束本轮不启动 32 位进程；04 设计明确由 shim 自行构造 32 位结构，本报告只记录 host 结构的字段与偏移可用性。
- 判定：**通过（host 结构）**；32 位布局见 §3。

## 3. 未验证 / 阻塞 / 需要别端或实现后验证

1. **E1 失败分支**：本机 `VirtualAlloc2` 与四个候选 `VirtualAlloc` 均成功，未触发失败；因此“候选全部失败后的 `GetLastError`、已占用区间扫描、启动 abort 诊断”没有运行期读数。需要新 lift 或人为占满候选区间后再做一次（本轮未做）。
2. **32 位 guest `MEMORY_BASIC_INFORMATION` 布局**：未测（无 32 位进程 / 不运行 x86-32 guest）；由 shim 自行构造的 32 位结构仍需按 Win32 头文件/后续实现验证。
3. **`low32(&local) == guestOf(&local)` / host 栈在 arena**：本 slice 只验证了 `base+handle` 低 32 位 = handle；局部变量地址的低 32 位前提依赖 05 的栈实验（W2/W4/W9 等），本报告未测。
4. **4 GiB 边界 / 末页回绕**：未测试 arena 末尾页（`base+0xFFFFFFFF` 附近）的 commit、`VirtualQuery`、`VirtualFree`；也未测试 `base+size` 溢出的保护行为。需要实现 04 后补边界探针。
5. **E2/E3 的多线程/并发 fault、SEH/VEH 重入、handler 内 `VirtualQuery` 的正式安全性**：本探针是单线程顺序 fault；没有压力，也没有验证产品 07 的 `FaultRecord`/translator。这里只证明本机 OS 事实和记录路径可行。
6. **SMC 目标路径**：E8 只做了 probe 私有代码页的 OS 保护/缓存事实，**没有**在 AGE / 已知存档路径上观测写代码页；04 的“默认不保证检出 SMC”是否足够仍待后续真实运行验证。
7. **E4 的容量/耗尽、多线程 VA 分配、`MEM_TOP_DOWN` 稳定性、`VirtualAlloc2` 的 `LowestStartingAddress`/`HighestEndingAddress` 约束**：本轮未测；`VirtualAlloc2` 只测了 `Alignment=4GB` 与“requirements+显式 base”失败组合。另 `VirtualAlloc2` 的 `Process` 句柄传 `GetCurrentProcess()`；未测跨进程。
8. **`PAGE_GUARD` 与更多保护组合**：实测 `PAGE_NOACCESS|PAGE_GUARD` 失败 `87`，RW/RO/RX|GUARD 可用；未穷举 `PAGE_WRITECOPY`/`PAGE_EXECUTE_WRITECOPY`/`PAGE_NOCACHE` 等组合。
9. **E1 的候选基址结论只对本机**：四个候选都成功不代表其他 Windows 配置；跨机仍必须候选扫描 + 对齐校验。

## 4. 边界与未做

- 只新增了本报告文件：`docs/05-redesign/2026-12-18-lift-win-verification/memory-arena-win64.md`。
  没有修改 `apps/**`、`tools/**`、`data/**`、`corpus/**`、`AGENTS.md`、`CTX.md` 或既有设计/核实文档；
  没有 `git add` / `git commit` / 改分支；没有动 `E:\Projects\amayui-re-dev`。
- 没有运行产品构建（`apps/emulator-lift` / `apps/age-engine`）、没有跑游戏、没有跑全量测试；
  没有动 `saves/`、`dist/`、`links/install`；没有改系统/注册表/服务。
- 探针源码与日志：`.tmp/lift-win-verify/memory/probe.cpp`、`probe.exe`、`build.log`、`run_all.ps1`、
  `run_all.log`、`runs/*.out.log`、`runs/*.err.log`、`runs/summary.json`。
- 参考文件：
  - `docs/05-redesign/2026-12-17-lift-module-design/04-memory-arena.md`（§3 / §6 / §8.2 / §1 / §2）
  - `docs/05-redesign/2026-12-17-lift-verification/stack-arena.md`（§1.2.4–§1.2.6、§1.4 的 W1/W9）
  - `docs/05-redesign/2026-12-17-lift-verification/summary.md`（§1 / §4）
  - `.tmp/lift-win-verify/context.md`（共用约束/环境/报告模板）
  - `.tmp/lift-redesign/prototype/` 仅作背景，不作为本轮证据。
- 所有结论均已按标签区分：本报告主要读数为 `[已核·win64实测]`；未测 / 阻塞项为 `[待核]`；
  对设计含义仅作 `[推断]` 并在 §2.5 / §2.6 的“对设计的影响（不改正文）”标出，不替设计裁决。
