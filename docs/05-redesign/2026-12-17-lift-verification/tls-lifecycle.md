# tls-lifecycle — 核实报告（2026-12-17）

> 工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`，HEAD `75ba08b7`，2026-12-17）。
> 只读核实；目标执行源 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`；PE32 x86）。
> 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`；`.lst` 的 COLLAPSED 区间按 PE 字节用 capstone（`cstool x32`）重解码。
> 本 slice = guest TLS/FLS、per-thread CRT 状态（PTD）、异常/translator 在多线程下的生命周期；只读，未改任何 tracked 文件，未构建产品、未跑测试、未 commit、未起子代理。
> 标签：**`[已核]`** = 本次独立读到/机械验证；**`[推断]`** = 从已核事实推出但未直接观测；**`[待核]`** = 未核到或需运行期。
> 一次性脚本/输出在 `.tmp/redesign-verify/tls-lifecycle/`（`pe.py`、`scan.py`、`ptdscan.py`、`fns.py`、`allins.json`、`scan.out`、`ptdscan.out`）。

---

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 1．guest TLS/FLS 清点、TLS/FLS 索引数量、业务是否直接调用 | **`[已核]` 所有 `Tls*`/`Fls*` 调用点都落在 CRT 或 ConcRT；未见游戏业务函数直接调用。** 静态指令站点：`TlsAlloc` **6** 处（含 1 个 fallback 包装 `__crtTlsAlloc`，实际分配点 5 处）、`TlsGetValue` **9**、`TlsSetValue` **12**、`TlsFree` **5**；`Fls*` **无 IAT 直接调用**，只有 `__mtinit` 里对 `GetProcAddress` 动态取到的 4 个 Fls 函数指针的间接调用。**索引不止 1 个**：CRT 有两个槽（`0x55A234` 保存 getter 函数指针；`0x55A230` 保存 PTD，正常走 **FLS**，FLS 不可用时才是 TLS），ConcRT 又分配至少 4 个（`0x55EF58`、`[SchedulerBase+0x18]`、`0x55F14C`、`[ThreadProxyFactoryManager+8]`）。正常启动（含当前 AOT，见 §1.5 日志）走 FLS 路径 | `pe.py tls` 无 TLS 目录；`scan.py` 输出见 §3；`4F0D86`/`4F0E06`/`4F0D09..4F0D36`；`4FA8AC`/`4FBBA1`/`50931B`/`50EF6F` |
| 2．`fs:2C`（TEB TLS 指针）、`__declspec(thread)`、PE TLS 目录 | **`[已核]` 无。** PE 数据目录 TLS 项为 `rva=0,size=0`（无 TLS 目录 ⇒ 无静态 TLS/回调）；全 `.text`（展开 + COLLAPSED 重解码）扫描到的 `fs:` 访问 **2,332** 条，全部是 `fs:0`（展开 2,293 + COLLAPSED 39），没有 `fs:2C`/其他偏移；`.lst` 无 `_tls_index`/`_tls_array`。审计「AGE 只有 `fs:0`」成立 | `python3 .../pe.py tls`：`TLS dir rva 0x0 size 0`；`scan.py`：`Counter({'0': 2293, '[0]': 39})`；`grep -i "_tls_index\|_tls_array"` 0 命中 |
| 3．PTD 的分配/初始化/释放 | **`[已核]`** 大小 **0x214**，由 guest `__calloc_crt` 分配；主线程 `__mtinit`（`0x4F0CE5`，正常 CRT 启动 `0x4EDAF6` 调用）、CRT 线程 `__beginthreadex`（`0x4EA3C2`）、任意线程懒分配 `__getptd_noexit`（`0x4F0AB5`）三条路径；初始化 `__initptd`（`0x4F0A01`）；释放路径 `_freefls`（`0x4F0B48`，同时是 **FLS 回调**）与 `__freeptd`（`0x4F0C77`，`_endthreadex` 使用） | `4F0AD4`/`4F0ADB` `push 0x214; call __calloc_crt`；`4F0E12/4F0E19`；`4EA3EC/4EA3F3`；`4F0B04`；`4F0DF9 push 0x4F0B48`；`4EA302`/`4EA30C` |
| 4．PTD 被使用的偏移、哪些字段由 guest EH 运行时读写 | **`[已核-下界]`** 见 §1.2 表：`+0x00` tid、**`+0x04/+0x54/+0x58` 被 `_threadstartex` 复制**、`+0x08` errno、`+0x0c` doserrno、`+0x14` rand、`+0x68/+0x6c` locale、**`+0x80` translator**、**`+0x88` 当前异常记录 / `+0x8c` 当前 context / `+0x90` 未捕获计数**、`+0x94` 异常规格、`+0x98` 待析构异常对象链、`+0x20c` rethrow/catch 标志。直接调用 `__getptd`/`__getptd_noexit` 的 39 个函数全部是 CRT/ConcRT，**没有游戏业务函数直接读 PTD 偏移** | §1.2；`4EA3A4..4EA3B4`；`4E8C8B/4E8C99`；`50C929..50C994`；`4F03E0`；`4E718D`；`4F0E71`/`4F0E9E` |
| 5．线程生命周期与 CRT 初始化（哪些线程有 PTD） | **`[已核-静态]`** 主线程正常路径有 PTD（`__mtinit` 必走）；**唯一走 `_beginthreadex`/`_threadstartex` 的 guest 线程是 MF session**（`0x47B407` → `__beginthreadex` → `CreateThread 0x4EA437`，start `_threadstartex 0x4EA35D`，用户 start `0x47B200`），仅 WMV/MP4 分支；DirectSound（start `0x4B5AA0`）、DShow（start `0x402380`）、winmm（fptc `0x4D5E40`）都是 raw `CreateThread`/timer 回调，没有 `_threadstartex`，创建时无 PTD；它们在正常路径的直接调用闭包中也没有 `__getptd` 调用者（**下界**），若运行到 CRT 函数（异常/locale/errno 等）才由 `__getptd_noexit` 懒分配 | §1.3；`47B407`/`4EA437`/`4EA35D`；`4B5FE4`→`4B5AA0`；`40261A`→`402380`；`4CFB61`→`4D5E40` |
| 6．异常/translator 生命周期跨线程 | **`[已核]` translator 存在 guest PTD `+0x80`，按 guest 线程一份**；全镜像只有 2 个 `_set_se_translator` 调用点（`0x4122CE` 主循环安装 `sub_4539B0`，`0x41389C` 复位），没有 worker 线程安装；`_threadstartex` 只复制 `+0x54/+0x58/+0x04`，**不复制 `+0x80`** ⇒ 新线程 translator 初值 NULL（`__initptd`/calloc 不写它）。C++ 异常对象在 guest 侧（由 thrower 栈/全局/guest 堆提供；`_CxxThrowException 0x4E8A6E` 自己不分配），`std::exception_ptr` 是 guest 堆对象（`0x54` 字节 `operator new` @`0x50C97B`）可跨线程转移；`std::current_exception` → `0x4FE77F` → `0x50CB73` → `_CurrentException 0x50C912` 读 `+0x88/+0x90`。worker 无 translator，主线程 catch 不能跨线程接住 worker 异常 | `4E8C80`；`4122CE`/`41389C`；`4EA3A4..4EA3B4`；`4FE7B9`→`4FE77F`→`50CB73`→`50C912`；`50C92E/50C93F/50C950/50C994` |
| 7．当前 AOT 实现（TLS/FLS/PTD/第二上下文） | **`[已核-代码]`** `kernel32_error_tls.cpp` 的 `shimTlsAlloc/TlsFree/TlsGetValue/TlsSetValue`；TLS **值**放在 guest `TEB+0x2C` 指向的数组；分配位图在 `ProcessState::tls_bitmap_ea`（进程级）。**主线程与音频 feeder 共用主 TLS 数组**（feeder 只换自己的 TEB 的 `fs:0/栈界/Self/UniqueThread`，`TEB+0x2C` 仍是主数组）；**winmm 第二上下文有独立 TLS 数组**（零初始化，位图仍共享），有自己的 TEB/栈/`Seh`/`GuestCallStack`。当前没有宿主侧 PTD/translator；`FlsAlloc` 回调参数被丢弃、无每线程 teardown ⇒ **`_freefls` 从不执行**（`winmm-second-context` 测试只验 TLS 值隔离，不验 PTD/translator/FLS 回调） | §1.5；`image.cpp:428-439`；`audio.cpp:1522-1590` 注释；`winmm_context.cpp:187-212`；`kernel32_error_tls.cpp:46-91,166-182`；AOT 既有日志 `boot240.log:51-55` |
| 8．新方案含意（真线程 + host C++ EH） | **事实/选项**：§1.4 的「唯一简单线程」必须撤回；每个 guest 线程要有 TLS/FLS 值、LastError、PTD、translator、异常状态；**是否把 guest CRT/EH 运行时翻译还是替换**决定 PTD 是否存在/是否是 guest 对象；若 shim 导出 Fls*，guest `__mtinit` 会选 FLS 路径 ⇒ 必须实现 FLS 线程退出回调（否则 PTD 不释放）；若保留 `_set_se_translator` 必须做 per-thread translator 与硬件异常→guest x86 CONTEXT 桥；`std::exception_ptr` 要能在 guest 堆对象与 host 异常之间转移。win x64 与 macOS arm64 同等适用：两端都必须 shim，平台差异只在 shim 内部实现（Win 可用 VEH/SEH 或自有故障捕获，macOS 用 signal/显式检查；两端都不得把 host 系统对象/线程语义直接当 guest 语义） | §1.6；`context.md` 平台/shim 口径 |
| 9．与审计/既有报告不一致 | **`[已核]` 审计 §2.4 / review-r2 §D.2「TLS 仅 CRT 单索引 `dwTlsIndex`」不成立**：`dwTlsIndex`（`0x55EF58`）是 **ConcRT SchedulerBase** 的索引，不是 CRT PTD；CRT 使用 `0x55A234` + `0x55A230`（正常 FLS）两个槽，ConcRT 另有 4 个索引；`TlsAlloc` 也不只有 `__crtTlsAlloc`。`fs:0`/无 `fs:2C` 的结论成立。`seh-bridge` 的 translator/PTD 结论与本次一致（并确认 `+0x80` 不复制）；`rtti-exception` 的 `current_exception`/`+0x88/+0x90` 结论与本次一致。`apps/emulator-lift/docs/thread-model-feasibility.md` 的「TLS 值数组进程一份」对 **winmm 已过时**（当前 winmm 有独立数组；main/feeder 仍共用） | §1.1、§1.5、§4 |

---

## 1. 逐项核实

### 1.1 guest TLS/FLS 清点（2026-12-17）

#### 1.1.1 方法与总读数

- `python3 .tmp/redesign-verify/tls-lifecycle/pe.py tls`（2026-12-17）：PE32 x86，ImageBase `0x400000`；**TLS 数据目录 `rva=0,size=0`**（无 TLS 目录）。⇒ 没有 `__declspec(thread)` 的静态 TLS 块/IMAGE_TLS_CALLBACK。
- `.lst` 共 530,297 行；`.text` 有 **1,519** 个 COLLAPSED 区间（FUNCTION/CHUNK）。本次把 `.lst` 展开指令 + 这 1,519 个区间按 PE 字节用 capstone 重解码，得到 **359,871** 条指令（`scan.out`，`allins.json`）；PE sha256 与语料头一致。
- `scan.py` 统计全 `.text` 的 `fs:` 访问：**2,332** 条；偏移分布 `fs:0` 2,293、`fs:[0]` 39；**没有 `fs:2C`、`fs:18h`、`fs:20h/24h/30h` 或其他 `fs:` 偏移**。
- `grep -n -E '\bTls(Alloc|GetValue|SetValue|Free)\b|Fls(Alloc|Free|GetValue|SetValue)' ...lst`：全部命中都在 `.text` 的 `TlsGetValue/TlsSetValue/TlsFree` 调用、`.data` 的 IAT 槽声明、`.idata` 的导入字符串、以及 `.data` 的四个 `Fls*` 名称字符串 `0x5303CC..0x5303EC`；**没有游戏业务字符串/业务 IAT**。`Tls*` 字符串共 31 行，全部来自 CRT/IAT/idata 或上述 FLS 名称；`Fls*` 字符串只在 `__mtinit` 被引用（`4F0D09/4F0D11/4F0D1E/4F0D2B`）。

#### 1.1.2 `Tls*` 直接站点（含 COLLAPSED 重解码）

下面每行是 `call` 的目标 IAT（`0x51D0D0=TlsAlloc`、`0x51D0C8=TlsFree`、`0x51D0CC=TlsSetValue`、`0x51D250=TlsGetValue`）或 `.lst` 符号调用；函数名为 `fns.py`/`.lst` 的符号。**全部为 CRT 或 ConcRT**。

| API | 计数 | 站点（EA @ 函数） |
|---|---:|---|
| `TlsAlloc` | 6 | `0x4F094A` `__crtTlsAlloc(x)`（仅 fallback，由 `__mtinit` 作为函数指针调用，且 `ret 4` 吞掉 callback 参数）；`0x4F0D86` `__mtinit`；`0x4FA8AC` `Concurrency::details::SchedulerBase::OneShotStaticConstruction`；`0x4FBBA1` `SchedulerBase::SchedulerBase`；`0x50931B` `UMSThreadScheduler::OneShotStaticConstruction`；`0x50EF6F` `ThreadProxyFactoryManager::ThreadProxyFactoryManager` |
| `TlsGetValue` | 9 | `0x4EA812` `SchedulerBase::CurrentContext`；`0x4F0961` `__fls_getvalue`；`0x4F097C` `___set_flsgetvalue`；`0x4FA941` `SchedulerBase::SafeFastCurrentContext`；`0x4FA951` `sub_4FA94B`（ConcRT helper）；`0x50A413` `ScheduleGroupBase::ScheduleTask`；`0x50D769` `SchedulerProxy::GetCurrentThreadExecutionResource`；`0x50DD6E` `SchedulerProxy::ReferenceCurrentThreadExecutionResource`；`0x50FA1D` `ExecutionResource::SetAsCurrent` |
| `TlsSetValue` | 12 | `0x4F099D` `___set_flsgetvalue`；`0x4F0CDD` `__freeptd`；`0x4FCB13` `sub_4FCB0A`；`0x4FCB2A` `ContextBase::PopContextFromTls`；`0x4FCB4B` `ContextBase::PushContextToTls`；`0x4FCB5D` `sub_4FCB55`；`0x5028D6` `UMSSchedulingContext::Dispatch`；`0x50A457` `ScheduleGroupBase::ScheduleTask`；`0x50FA28` `ExecutionResource::SetAsCurrent`；`0x50FA42` `ExecutionResource::ResetCurrent`；`0x5112C7` `FreeThreadProxy::Dispatch`；`0x512993` `UMSFreeThreadProxy::Dispatch` |
| `TlsFree` | 5 | `0x4F09EF` `__mtterm`（清 `0x55A234`）；`0x4FA8F9` `SchedulerBase::OneShotStaticDestruction`；`0x4FC03F` `SchedulerBase::Cleanup`；`0x50935E` `sub_509358`（`UMSThreadScheduler::OneShotStaticDestruction`）；`0x50EFE1` `ThreadProxyFactoryManager::~ThreadProxyFactoryManager` |

> 注：机器输出里地址用小写十六进制（如 `0x4fbba1`）；本表统一写成 `0x4FBBA1`。`0x50A413`/`0x50A457` 的索引来自 `ScheduleGroupBase` 持有的 `[scheduler+0x18]`；`0x50D769`/`0x50FA1D` 等使用对象中的 `[+0x70]` 索引；均为 ConcRT 内部。

#### 1.1.3 索引与用途

| 存储/索引 | 分配点 | 属主/用途 | 关键读/写点（示例） |
|---|---|---|---|
| `0x55A234`（CRT 第二个 TLS 槽） | `TlsAlloc` @`0x4F0D86` `__mtinit`；之后清理由 `__mtterm` `0x4F09EF` | 保存 **FLS/TLS getter 函数指针**（`___set_flsgetvalue` 写入；`__fls_getvalue` / `__getptd_noexit` 读出后 `call eax`） | `0x4F095B`/`0x4F0961`、`0x4F0976`/`0x4F097C`、`0x4F0997`/`0x4F099D`、`0x4F0C8C`、`0x4F0CD0`/`0x4F0CDD` |
| `0x55A230`（CRT PTD 索引） | 正常：`GetProcAddress("FlsAlloc")` 返回非空 ⇒ 在 `0x4F0E06` 调 **FlsAlloc(callback=0x4F0B48)**，存 `0x55A230`；若 Fls 四函数任一为空 ⇒ `0x4F0D71` 把 `0x55E464` 设成 `0x4F094A`（`__crtTlsAlloc`）再走 **TlsAlloc**，存 `0x55A230` | `__getptd_noexit`/`__getptd` 取 PTD；`__freeptd`/`_freefls` 清理；`__mtterm` 用 `[0x55E470]` 清 | `0x4F0ABF`（push 索引）、`0x4F0AC7`/`0x4F0ACC`（取 getter 后调用）、`0x4F0AE9`/`0x4F0AF5`、`0x4F0C7C`、`0x4F0CB4`/`0x4F0CC0`、`0x4F09CE`/`0x4F09DD` |
| `0x55EF58`（IDA 名为 `dwTlsIndex`） | `TlsAlloc` @`0x4FA8AC` `SchedulerBase::OneShotStaticConstruction` | **ConcRT** SchedulerBase/ContextBase 的当前 scheduler/context TLS；不是 CRT 的 PTD 索引 | `0x4EA80C`/`0x4EA812`、`0x4FA93B`/`0x4FA941`、`0x4FA8F3`/`0x4FA8F9`、`0x4FCB24`/`0x4FCB2A`、`0x4FCB45`/`0x4FCB4B` |
| `[SchedulerBase+0x18]` | `TlsAlloc` @`0x4FBBA1` `SchedulerBase::SchedulerBase` | ConcRT 每个 SchedulerBase 的 TLS 索引；`ScheduleGroupBase::ScheduleTask` 等使用 | `0x50A410`/`0x50A413`、`0x50A454`/`0x50A457`；释放 `0x4FC03F` |
| `0x55F14C`（IDA `dword_55F14C`） | `TlsAlloc` @`0x50931B` `UMSThreadScheduler::OneShotStaticConstruction` | **ConcRT UMS** 调度器 TLS | `0x5028D0`/`0x5028D6`、`0x509358`/`0x50935E` |
| `[ThreadProxyFactoryManager+8]` | `TlsAlloc` @`0x50EF6F` `ThreadProxyFactoryManager::ThreadProxyFactoryManager` | ConcRT 线程代理工厂 TLS | 释放 `0x50EFE1`；其余使用在 ConcRT 内部 |
| FLS 回调 `0x4F0B48` | `FlsAlloc(callback)` 的 callback 参数在 `0x4F0DF9` 压入 | **CRT 的 FLS 析构回调**：释放 PTD 的成员并 `free(ptd)`；`_endthreadex` 在 `0x4EA30C` 调 `__freeptd`，其中 `0x4F0CCB` 也调 `_freefls` | `0x4EA3B7`（`_threadstartex` 释放未用临时块）、`0x4F0CCB`、FLS callback 本身；`__freefls` 入口 `0x4F0B48` |

**`Fls*` 的动态解析（`[已核]`）**：`__mtinit`（`0x4F0CE5`）在 `0x4F0CED` 调 `GetModuleHandleW(L"KERNEL32.DLL")`（字符串 `0x5303B0`），然后在 `0x4F0D09/0x4F0D11/0x4F0D1E/0x4F0D2B` 分别 `GetProcAddress` `"FlsAlloc"`(`0x5303EC`)、`"FlsGetValue"`(`0x5303E0`)、`"FlsSetValue"`(`0x5303D4`)、`"FlsFree"`(`0x5303CC`)，结果存 `0x55E464/0x55E468/0x55E46C/0x55E470`；四个都非空则使用 FLS（`0x4F0D4A..0x4F0D60` 判断），否则全部回退到 `TlsAlloc/Get/Set/Free`（`0x4F0D62..0x4F0D81`）。之后：
- `0x4F0D86` `TlsAlloc` → `0x55A234`；
- `0x4F0D9A/0x4F0DA1` 用 `TlsSetValue` 测索引；`0x4F0DF9` 把 `0x4F0B48` 作为 callback；`0x4F0E04` `DecodePointer` 后 `0x4F0E06 call eax` 得到 `0x55A230`；
- `0x4F0E12..0x4F0E19` `__calloc_crt(1,0x214)`；`0x4F0E26..0x4F0E35` 用 `[0x55E46C]`（FlsSetValue/TlsSetValue）写入；`0x4F0E3E` `__initptd`。
⇒ **目标 CRT 在 Vista+（Fls* 存在）默认使用 FLS；PTD 的线程退出清理依赖 FLS 回调 `_freefls`**（不是 `_tlregdtor`；全镜像无 `_tlregdtor` 符号）。

#### 1.1.4 业务调用与静态可达性

- **业务直接调用 `Tls*`/`Fls*`：本次未发现**（§1.1.2 全部站点是 CRT/ConcRT；`grep` 的字符串也只有 CRT/IAT/idata 和 `__mtinit` 的 FLS 名）。间接调用只能通过 CRT 的函数指针/`__crtTlsAlloc` fallback 发生，均为 CRT 内部；不排除其它未扫描到的通过 `call [IAT]` 的间接路径（下界）。
- **正常启动**：`___tmainCRTStartup` 在 `0x4EDAF6` 调 `__mtinit`（`0x4EDAF6 call 0x4F0CE5`；返回 0 时 `0x4EDAFF/0x4EDB01` 走 fatal 分支）；⇒ 主线程必然分配 `0x55A234` 与 `0x55A230`（或 FLS）并在 `0x4F0E35` 装好主 PTD。`__mtinit` 调用点在 `_WinMain`（`0x4EDB86 call 0x4BA890`）之前。
- **ConcRT 索引**：只有初始化 ConcRT（目标路径是 MF/WMV/MP4 分支，见 `threads.md`）才走 `SchedulerBase`/`UMS`/`ThreadProxyFactoryManager` 的 `TlsAlloc`；正常 MPG 发行资产不触发（静态下界，沿用本任务线程 slice 的结论；本 slice 只核 TLS 站点）。
- **`TlsFree`**：`__mtterm` 仅在 `__mtinit` 失败路径被直接调用（`0x4F0CF9`、`0x4F0E56`）；正常退出路径没有找到对 `__mtterm` 的调用（`.text` 全扫描与 PE 字节搜 `0x4F09C4` 引用为 0）。⇒ 进程正常退出时 CRT 的 TLS/FLS 索引主要由 OS 进程终止回收；线程退出时由 FLS callback/`_endthreadex` 释放 PTD。

### 1.2 PTD（per-thread data）

#### 1.2.1 分配、初始化、释放路径（`[已核]`）

| 路径 | 触发/函数 | 关键 EA 与读数 |
|---|---|---|
| 主线程（正常启动） | `__mtinit` `0x4F0CE5` | `0x4F0E12` `push 0x214`; `0x4F0E19` `call __calloc_crt (0x4F4406)`; `0x4F0E3E` `call __initptd`; `0x4F0E45` `call GetCurrentThreadId`; `0x4F0E4B` `or [esi+4],-1`; `0x4F0E4F` `mov [esi],eax`；`0x4F0E35` 已经把 PTD 写进 FLS/TLS 索引 `0x55A230` |
| CRT 线程（`__beginthreadex`） | `__beginthreadex` `0x4EA3C2` | `0x4EA3EC` `push 0x214`; `0x4EA3F3` `__calloc_crt`; `0x4EA400` `__getptd`（取父 locale 指针）; `0x4EA405` `push [eax+0x6c]`; `0x4EA408` `push esi`; `0x4EA409` `__initptd(new, parent_locale)`; `0x4EA411` `+4=-1`; `0x4EA415` `+0x58=arglist`; `0x4EA41D` `+0x54=start`; `0x4EA42C` `push 0x4EA35D`（`_threadstartex`）→ `0x4EA437` `CreateThread` |
| 懒分配（任意线程，含 raw 线程） | `__getptd_noexit` `0x4F0AB5`（`__getptd 0x4F0B2E` 包装） | 先 `0x4F0ADB` 取 getter 指针并 `call eax` 用 `0x55A230` 取 PTD；为 NULL 则 `0x4F0AD4/4F0ADB` `__calloc_crt(1,0x214)`；`0x4F0AE9/4F0AEF/4F0AFB` 用 setter 写回；`0x4F0B04` `__initptd`; `0x4F0B0B` `GetCurrentThreadId`;
`0x4F0B11` `or [esi+4],-1`; `0x4F0B15` `mov [esi],eax`；`0x4F0B23` 恢复保存的 LastError |
| 初始化字段 | `__initptd` `0x4F0A01` | `0x4F0A1B` `[+0x5c]=0x536440`; `0x4F0A22` `[+8]=0`; `0x4F0A29` `[+0x14]=1`; `0x4F0A2F` byte `[+0xc8]=0x43`; `0x4F0A36` byte `[+0x14b]=0x43`; `0x4F0A3D` `[+0x68]=0x55A3E0`; `0x4F0A70..0x4F0A7F` `[+0x6c]` locale; `0x4F0A50..` 初始化锁/`[+0x68]` |
| 释放（FLS callback） | `_freefls` `0x4F0B48` | 释放 `[+0x24]`、`[+0x2c]`、`[+0x34]`、`[+0x3c]`、`[+0x40]`、`[+0x44]`、`[+0x48]`（均经 `_free` `0x4EA462`）；`[+0x5c]` 非默认 `0x536440` 则 free；`[+0x68]`/`[+0x6c]` 的 locale 资源清理；最后 `0x4F0C51` `_free(ptd)`；`ret 4` |
| 释放（CRT 线程 exit） | `__freeptd` `0x4F0C77` | `0x4F0C7C` 若 `0x55A230 != -1`；`0x4F0C8C` 通过 `0x55A234` 的 getter 取 PTD；`0x4F0CB2..0x4F0CC0` 用 `[0x55E46C]` 把 FLS/TLS 槽清 0；`0x4F0CCB` `_freefls(ptd)`；`0x4F0CD0..0x4F0CDD` 清 `0x55A234` |
| 失败/清理 | `__mtterm` `0x4F09C4` | `0x4F09CE..0x4F09DD` 用 `[0x55E470]`（FlsFree/TlsFree）清 `0x55A230`；`0x4F09E4..0x4F09F5` 用 `TlsFree` 清 `0x55A234`。只被 `__mtinit` 失败路径调用（`0x4F0CF9`、`0x4F0E56`） |

> `__getptd` 在分配失败时 `0x4F0B3C push 0x10; call 0x4EE375`（fatal 路径）；`__getptd_noexit` 返回 NULL 时 `__getptd` 触发该路径。`_threadstartex` 的“已有 PTD”分支 `0x4EA3A1..0x4EA3B7` 会复制 `+0x54/+0x58/+0x04` 并用 `_freefls` 释放临时块；否则 `0x4EA381` 把该临时块写入本线程 FLS/TLS 索引，`0x4EA397/0x4EA39D` 设置 `[+0]=GetCurrentThreadId`，`0x4EA3BC` 调 `__callthreadstartex`。

#### 1.2.2 PTD 偏移与用途（`[已核-下界]`；`ptdscan.py` 的自动 taint 结果 + 人工逐条 disasm 复核）

| 偏移 | 观察到的用途 | 关键访问点 |
|---|---|---|
| `+0x00` | thread id | `__mtinit` `4F0E45/4F0E4F`；`_threadstartex` `4EA397/4EA39D`；`__getptd_noexit` `4F0B0B/4F0B15` |
| `+0x04` | 启动/临时块字段，初值 `-1`；`_threadstartex` 从参数块复制到本线程 PTD。**未找到其他已核读点，语义待核** | `__getptd_noexit` `4F0B11`；`__mtinit` `4F0E4B`；`__beginthreadex` `4EA411`；`_threadstartex` `4EA3B0/4EA3B4` |
| `+0x08` | `errno` | `__errno` `4F15FB` → `4F160A` `add eax,8`；`__initptd` `4F0A22` 清 0 |
| `+0x0c` | `_doserrno` | `___doserrno` `4F160E` → `4F161D` `add eax,0xc` |
| `+0x14` | `rand()` seed | `_srand` `4E8BEC`；`_rand` `4E8BF8/4E8C06`；`__initptd` `4F0A29` = 1 |
| `+0x24/+0x2c/+0x34/+0x3c/+0x40/+0x44/+0x48` | `_freefls` 释放的堆成员（具体名字本次未定） | `_freefls` `4F0B5F..4F0BC0` |
| `+0x54` | CRT 线程 start function | `__beginthreadex` `4EA41D`；`_threadstartex` `4EA3A4/4EA3A7`；`__callthreadstartex` `4EA334` `call [eax+0x54]` |
| `+0x58` | CRT 线程 start argument | `__beginthreadex` `4EA415`；`_threadstartex` `4EA3AA/4EA3AD`；`__callthreadstartex` `4EA331` `push [eax+0x58]` |
| `+0x5c` | 异常动作表指针（默认 `0x536440`；`__XcptFilter` 按 0x90 字节/12 字节项扫描） | `__initptd` `4F0A1B`；`__XcptFilter` `4FA19F/4FA20E`；`_raise` `505052/505130`；`_freefls` `4F0BC1..4F0BCC` |
| `+0x60/+0x64` | 异常过滤/raise 状态（`__XcptFilter` / `_raise` 读写；语义字段名未定） | `__XcptFilter` `4FA1F9..4FA2C9`；`_raise` `5050F0/5050F6` 等 |
| `+0x68` | locale `mbcinfo` 指针 | `_LocaleUpdate` `4E838B`；`___updatetmbcinfo` `4F3A42`；`__setmbcp` `4F3D47/4F3D78`；`__initptd` `4F0A3D` |
| `+0x6c` | locale `locinfo` 指针 | `_LocaleUpdate` `4E8386`；`_setlocale` `4E9A75/4E9ACF`；`___updatetlocinfo` `4F41C8`；`__beginthreadex` `4EA405` 从父 PTD 复制；`__initptd` `4F0A70..` |
| `+0x70` | locale 更新标志位 | `_LocaleUpdate` `4E83A1`；`_setlocale` `4E9A45/4E9AE2`；`___updatetmbcinfo` `4F3A37`；`___updatetlocinfo` `4F41B8` |
| `+0x78` / `+0x7c` | `terminate` / `unexpected` handler 指针（读点已核；写点未在本次 getptd 调用者中出现） | `terminate` `4F0E71`；`unexpected` `4F0E9E` |
| **`+0x80`** | **SEH translator 函数指针** | `_set_se_translator` `4E8C8B` 读 / `4E8C99` 写；`FindHandlerForForeignException` `4F03E0` 读；`_CallSETranslator` `4E718D` 读 |
| **`+0x88`** | 当前异常记录指针（`EHExceptionRecord*`；`_CurrentException` 用 `[+0x88]` 作为当前异常） | `CallCatchBlock` `4EFFD9/4EFFDE/4EFFFA/4F00E4`；`FindHandler` `4F0549/4F055B/4F07B3`；`_CurrentException` `50C92E/50C950/50C967/50C994` |
| `+0x8c` | 当前异常 context 指针（`_CONTEXT*`，与 `+0x88` 成对保存/恢复） | `CallCatchBlock` `4EFFE7/4EFFEC/4F0005/4F0008`；`FindHandler` `4F0564/4F0569/4F07BE/4F07C5` |
| **`+0x90`** | 未捕获/嵌套异常计数（`__uncaught_exception` 读；`_CurrentException` 非 0 直接返回空） | `___FrameUnwindFilter` `4EFD0F/4EFD20/4EFD2E`；`___FrameUnwindToState` `4EFD64/4EFDFF/4EFE0D`；`__uncaught_exception` `4EFEDE`；`_CurrentException` `50C93F/50C945` |
| `+0x94` | 异常规格（`_s_ESTypeList const*`） | `CallUnexpected` `4EFF6F/4EFF9B`；`FindHandler` `4F05B4/4F05C6/4F05D6/4F082B` |
| `+0x98` | 待析构异常对象链（frame info list） | `__CreateFrameInfo` `4E72F9/4E7307`；`__IsExceptionObjectToBeDestroyed` `4E731C`；`__FindAndUnlinkFrame` `4E7347/4E7357/4E7365` |
| `+0x9c/+0xa0/+0xa4/+0xb0/+0xb4/+0xb8` | locale 枚举/过滤状态 | `CountryEnumProc` `4F7E3A..4F7E96`；`LangCountryEnumProc` `4F7F2E`；`LanguageEnumProc` `4F80FE` |
| `+0xbc/+0xc4/+0xc8` | locale 展开缓冲/指针 | `__expandlocale` `4E92CD/4E92D9/4E92DF`；`___get_qualified_locale` `4F8250` |
| `+0xc8/+0x14b`（字节） | `__initptd` 写入 `'C'`（0x43）的初始化字节 | `__initptd` `4F0A2F/4F0A36` |
| `+0x20c` | rethrow/catch 状态标志 | `ExFilterRethrow` `4EFE4D` 写；`CallCatchBlock` `4F0048` 清；`___InternalCxxFrameHandler` `4F0868` 读 |

**读法/口径**：`ptdscan.py` 是静态启发式：从 `call __getptd`/`__getptd_noexit` 后的 `eax` 做简单 taint，记录对 tainted 基址的 `[reg+disp]`；它覆盖 69 个调用站点 / 39 个函数（`GETPTD CALLS 69 in 39 functions`）。复杂控制流/跨分支/父 PTD 复制会漏，所以 `+0x04`、`+0x54/+0x58`、`+0x5c` 等由人工 disasm 补；有未列出的偏移不排除，故标 **下界**。直接调用者清单（39 个函数）全部是 CRT/ConcRT：`_CallSETranslator`、`__CreateFrameInfo`、`__IsExceptionObjectToBeDestroyed`、`__FindAndUnlinkFrame`、`_LocaleUpdate`、`_srand`、`_rand`、`_set_se_translator`、`__expandlocale`、`__setlocale_set_cat`、`_setlocale`、`__callthreadstartex`、`__beginthreadex`、`___FrameUnwindFilter`、`___FrameUnwindToState`、`ExFilterRethrow`、`__uncaught_exception`、`CallUnexpected`、`CallCatchBlock`、`FindHandlerForForeignException`、`FindHandler`、`___InternalCxxFrameHandler`、`__getptd`、`terminate`、`unexpected`、`__errno`、`___doserrno`、`___updatetmbcinfo`、`__setmbcp`、`___updatetlocinfo`、`CountryEnumProc`、`LangCountryEnumProc`、`LanguageEnumProc`、`___get_qualified_locale`、`__XcptFilter`、`__write_nolock`、`_raise`、`__ExceptionPtr::_CurrentException`；**没有游戏业务函数**。

#### 1.2.3 哪些字段是 guest 可见的 / 由 guest EH 运行时读写

- **PTD 本身是 guest 内存对象**（`__calloc_crt` 从 guest 堆分配），所以技术上 guest 代码可以访问；但直接读/写其偏移的是 **guest CRT/ConcRT**，不是业务代码（§1.2.2 的直接调用者清单）。目标没有 `__declspec(thread)`、没有 `fs:2C` 直接访问，PTD 只经 TLS/FLS API 与 CRT 内部函数可达。
- **guest EH 运行时直接读写的字段**（本次已核）：
  - translator：`_set_se_translator` 读/写 `+0x80`（`4E8C8B/4E8C99`）；`FindHandlerForForeignException` 读 `+0x80`（`4F03E0`）；`_CallSETranslator` 读 `+0x80`（`4E718D`）；
  - 当前异常：`+0x88` / `+0x8c`（`CallCatchBlock`/`FindHandler` 保存恢复）；`+0x90`（`___FrameUnwindFilter`/`___FrameUnwindToState`/`__uncaught_exception`）；`+0x94`（`CallUnexpected`/`FindHandler`）；`+0x98`（`__CreateFrameInfo`/`__IsExceptionObjectToBeDestroyed`/`__FindAndUnlinkFrame`）；
  - `+0x20c`：`___InternalCxxFrameHandler` 读（`4F0868`），`ExFilterRethrow` 写（`4EFE4D`），`CallCatchBlock` 清（`4F0048`）；
  - `_CxxThrowException` `0x4E8A6E` 不直接读 PTD：它在栈上构造 `EHExceptionRecord`（从 `0x52FDE8` 拷 8 dwords，写入 pExceptionObject/pThrowInfo），然后 `call [0x51D1DC]`（`RaiseException`）；`___CxxFrameHandler3 0x4E7094` 转 `___InternalCxxFrameHandler 0x4F085B`。**如果新方案替换 guest EH 运行时，这些字段不会自动更新**；保留翻译的 CRT 函数（`_set_se_translator`、`std::current_exception`、`__ExceptionPtr::_CurrentException`、`__uncaught_exception`、`_raise`/`__XcptFilter` 等）仍会按 guest 布局读它们。
- `std::current_exception`（`0x4FE7B9`）的路径：`0x4FE77F` → `0x50C67F`（清空 shared_ptr）与 `0x50CB73` → `0x50C912 __ExceptionPtr::_CurrentException`；后者在 `50C929/50C93A` 检查 `[ptd+0x88] != 0` 且 `[ptd+0x90] == 0`，再查 CLR 码 `0xE0434F4D`/`0xE0434352`，最后 `50C994 push [ptd+0x88]` 交给 `__ExceptionPtr` 构造函数（`0x50C332`），失败路径用 `0x54` 字节 `operator new`（`50C979`）并以 `bad_alloc` 抛。**若 host 异常不写 guest PTD `+0x88/+0x90`，则 guest 的 `std::current_exception` 看不到当前 host 异常**（`[已核]` 路径/字段；`[推断]` 后果）。

### 1.3 线程生命周期与 CRT 初始化

#### 1.3.1 哪些 guest 线程走 `_beginthreadex`/`_threadstartex`

本次全 `.text`（展开 + COLLAPSED）扫描的直接调用：`__beginthreadex` `0x4EA3C2` 唯一直接调用点 **`0x47B407`**（`sub_47B3A0`，MF session）；`_threadstartex` `0x4EA35D` 只在 `__beginthreadex` 的 `0x4EA42C push 0x4EA35D` 被传入；`CreateThread` IAT `0x51D164` 共 4 个站点：`0x40261A`、`0x4B5FE4`、`0x4EA437`、`0x4EC7C8`。

| 创建/调度点 | Start routine / 上下文 | 是否走 CRT `_threadstartex` | 创建时 PTD/CRT 状态 |
|---|---|---|---|
| `CreateThread` `0x40261A`（`sub_4025F0`） | `0x402380`（DShow `CAsyncOutputPin` 工作线程） | **否**（raw `CreateThread`，直接 start） | 无 PTD；线程 start `0x402380` → `0x402330` 的直接调用闭包没有 `__getptd` 调用者（`disasm-fn impact --down` 深度 25 下界；间接调用未完全解） |
| `CreateThread` `0x4B5FE4`（`sub_4B5CF0`） | `0x4B5AA0`（DirectSound 喂料/服务线程）；`0x4B5FDA push 4` = `CREATE_SUSPENDED`，param=`esi`（Sound 对象） | **否**（raw） | 无 PTD；`0x4B5AA0` 调用闭包（`sub_4B6C30` → `sub_4034C0/sub_4B6B60/sub_4B77E0/sub_4E73EB` 等）没有 `__getptd` 调用者 |
| `timeSetEvent` `0x4CFB61`（`sub_4CFB20`） | fptc `0x4D5E40`（`sub_4D5E50` 在 `Delay >= 50ms` 时 `0x4D5EBF push 0x4D5E40`） | **否**（OS timer callback，不是 CreateThread） | 无 PTD；`0x4D5E40` 的调用闭包仅 `sub_4D4200`（下界） |
| `__beginthreadex` `0x47B407`（`sub_47B3A0`） | start `0x47B200`；`__beginthreadex` `0x4EA3C2` 分配临时 PTD；`CreateThread` `0x4EA437`（`0x4EA42C push 0x4EA35D`），线程入口 `_threadstartex` | **是** | CRT 线程：`__beginthreadex` 已分配并 `__initptd`；`_threadstartex` 验证/安装到 FLS/TLS 并设置 tid；`_endthreadex` 清理。仅 WMV/MP4/MF 分支 |
| `CreateThread` `0x4EC7C8`（`LoadLibraryAndCreateThread`，9 个调用者） | ConcRT 内部 9 个 start（见 `threads.md`） | **否**（raw） | 无 CRT PTD；ConcRT 自己的 TLS 索引在 ConcRT 内部懒分配/使用 |
| UMS `CreateRemoteThreadEx`（动态 `0x50D63E`，指针 `[0x55F19C]`） | UMS 内部 | **否** | 无 CRT PTD；仅 ConcRT/UMS |

> `_beginthreadex` 的 **IAT 导入 shim** 当前 AOT 仍未实现（`kernel32_sync.cpp:1602`），但目标 MF 用的是静态 `__beginthreadex`（内部 `CreateThread`），不经过该导入；这两件事不要混。

#### 1.3.2 无 PTD 线程如何懒分配；线程退出清理

- **懒分配（`[已核]`）**：`__getptd_noexit` `0x4F0AB5` 先以 `0x55A230` 调 getter；返回 NULL 则 `__calloc_crt(1,0x214)` → `__initptd` → 用 setter 写回当前线程的 FLS/TLS 槽 → 设置 `[+0]=GetCurrentThreadId`、`[+4]=-1`，并恢复进入时的 LastError。因此 **raw 线程（未走 `_beginthreadex`）只要执行到任何调用 `__getptd` 的 CRT 函数，就会在自己的 FLS/TLS 槽上懒分配一个 PTD**。
- **正常路径下 raw 线程是否真的会懒分配**：`[已核-静态下界]` 三个正常/条件 thread start（DShow `0x402380`、DirectSound `0x4B5AA0`、winmm `0x4D5E40`）的直接调用闭包中没有 `__getptd` 调用者；`[推断]` 正常未触发异常/locale/errno 等 CRT 路径时**不会有 PTD**。运行期是否因错误路径/CRT 函数调用而创建，`[待核]`。
- **线程退出（`[已核]`）**：
  - `_endthreadex` `0x4EA2FD`（`__callthreadstartex` 在 `0x4EA338` 调用）→ `__getptd_noexit` → 若 PTD 非空则 `__freeptd`（清 FLS/TLS 槽并 `_freefls`）→ `ExitThread`（`0x4EA315` 经 `j_ExitThread 0x5C3531` 调 IAT `0x51D25C`）。全镜像唯一 `ExitThread` 直接调用点；`FreeLibraryAndExitThread` 仅 ConcRT `0x4EC824`。
  - **FLS callback**：`FlsAlloc` callback = `0x4F0B48 _freefls`（`0x4F0DF9 push 0x4F0B48`）。在 guest 真 Windows/Fls 路径下，任何**线程退出**（包括 raw `CreateThread` 的 start routine 正常返回、winmm/callback 线程）都会由 OS 调 FLS callback 释放该线程的 PTD。目标没有 `_tlregdtor`；`__mtterm` 只有 `__mtinit` 失败路径调用（正常进程退出不调用）。`TlsFree` 不会自动清每线程值；FLS callback 是目标 CRT 的 PTD 释放机制。
  - 当前 AOT：`shimFlsAlloc` **丢弃 callback**（`kernel32_error_tls.cpp:166-176`），没有 per-thread teardown；`ExitThread` 仍是 `addUnimplemented`（`kernel32_sync.cpp:1604`）。⇒ **AOT 里 `_freefls` 不会被 OS/AOT 调；MF 的 `_endthreadex` 若被走到会先走 guest `ExitThread` 的 loud fail**（`[已核-代码]`）。当前 AOT 正常路径只有主线程/音频 feeder（共享主 PTD）、winmm（独立 TLS 数组）等，不会走到 MF CRT 退出。

#### 1.3.3 各线程正常路径是否有 PTD（结论）

| 线程 | 目标正常路径（已发行 MPG 资产） | 静态/运行期标签 |
|---|---|---|
| 主线程 | **有**：`__mtinit` 在 `0x4EDAF6` 必走，主 PTD 由 `0x4F0E35` 安装到 `0x55A230` | `[已核]` 静态；当前 AOT 日志有 `FlsAlloc`（§1.5） |
| MF session 线程 | 有（若进入 WMV/MP4 分支；`__beginthreadex` 分配 + `_threadstartex` 安装）；正常发行 MPG 不进 MF | `[已核]` 静态，可达性见 `threads.md` |
| DirectSound 线程 | 创建时无；正常路径闭包无 `__getptd` ⇒ 预计无；若异常/CRT 路径触发则懒分配 | `[已核-静态]/[待核-运行期]` |
| DShow 异步 pin 线程 | 创建时无；条件路径（是否调 `IAsyncReader` +0x10 取决于 shim 契约）；预计无 PTD | `[待核]` |
| winmm `timeSetEvent` 回调线程 | 创建时无；当前 AOT 正常路径不 arm；即使 arm，其 fptc 闭包无 `__getptd` ⇒ 预计无；若 guest CRT 被调用则按本线程 FLS/TLS 懒分配 | `[已核-静态]/[待核-运行期]` |
| ConcRT/UMS 线程 | 无 CRT PTD；ConcRT 自己的 TLS（多个索引）可能在 ConcRT 内部使用 | `[已核-静态]`（正常路径不触发） |
| 音频 feeder（仅当前 AOT 的宿主线程，不是目标 OS 线程） | 当前 AOT 中 feeder 与主线程共用主 TLS 数组/PTD；**不是**真实 Windows 每线程 PTD | `[已核-代码]` |

### 1.4 异常/translator 生命周期跨线程

#### 1.4.1 per-thread translator 与 PTD 的关系

- `_set_se_translator` `0x4E8C80`：`call __getptd`（`4E8C86`）→ `mov esi,[eax+0x80]`（旧值）；再 `call __getptd`（`4E8C91`）→ `mov [eax+0x80], ecx`（新值）；返回旧值。**per-thread，存在 PTD+0x80**。
- 调用点只有 `0x4122CE`（`sub_412290` 主循环入口，`0x4122C9 push offset sub_4539B0`）和 `0x41389C`（`0x41389A push 0`，退出复位）。**没有 worker/线程 start routine 的调用点**（全 `.text` 扫描）。
- `_threadstartex` `0x4EA35D` 只复制 `+0x54/+0x58/+0x04`（`4EA3A4..4EA3B4`）；新线程 PTD 经 `__calloc_crt`/`__initptd` 建立，`__initptd` 不写 `+0x80` ⇒ **新线程 translator 初值 NULL**。`[已核]` 与 seh-bridge 结论一致。
- translator 的调用路径：`FindHandlerForForeignException` `0x4F03C2` 读 `+0x80`（`4F03E0`），非空且不是 encoded null 则 `_CallSETranslator` `0x4E70FD`；`_CallSETranslator` 读 `+0x80`（`4E718D`）并调用 `translator(code, &{ExceptionRecord,ContextRecord})`。C++ 异常码 `0xE06D7363`/`0x80000026` 不走 foreign 分支（`[已核]` 同 seh-bridge §1.3）；该路径只处理硬件/foreign 异常。
- 主线程安装的 translator **不会**出现在 worker：每个 guest 线程独立 PTD；`_set_se_translator` 的 MS 文档口径 + 目标未给 worker 设置 ⇒ `[推断]` worker 的 `+0x80` 为 NULL；运行期需核。

#### 1.4.2 异常对象位置、释放与跨线程

- **`_CxxThrowException` `0x4E8A6E`**：在调用者栈上构造 `EHExceptionRecord`（`[ebp-0x20]` 一带，`0x52FDE8` 的 8 个 dword），写 `pExceptionObject`（`[ebp+8]`）与 `pThrowInfo`（`[ebp+0xc]`），然后 `call [0x51D1DC]` = `RaiseException`。**它自己不分配异常对象**；异常对象由 throw 调用方提供（栈/全局/guest 堆，例如 `BadAlloc_Exception` 的构造栈对象在 `0x4EA82E..0x4EA853`）。异常对象/ThrowInfo 在 guest 4G 地址空间内。
- **catch / rethrow**：`FindHandler`/`CallCatchBlock` 用 PTD `+0x88`（当前异常记录）、`+0x8c`（当前 context）、`+0x90`（未捕获计数）、`+0x94`（异常规格）、`+0x98`（待析构对象链）；`__CreateFrameInfo`/`__IsExceptionObjectToBeDestroyed`/`__FindAndUnlinkFrame` 维护 `+0x98`。`CxxThrowException` 的 rethrow 形态（审计：42 处 `push 0; push 0`）依赖当前线程的 guest EH 状态，不在本 slice 逐点复算。
- **`std::exception_ptr`**：`std::current_exception` `0x4FE7B9` → `0x4FE77F` → `0x50C67F`（清空）/`0x50CB73` → `0x50C912 __ExceptionPtr::_CurrentException` 读 PTD `+0x88/+0x90`；`_CurrentException` 用 guest `operator new(0x54)`（`0x50C979`）构造 `__ExceptionPtr` 并从记录复制（`0x50C332`）。它是 **guest 堆对象（shared_ptr 形态）**，构造后不依赖原线程 PTD；**按 C++ 语义可跨线程复制/转移**（`[已核]` 对象/路径；跨线程实际使用点见 `rtti-exception.md` 的 PPL `_TaskCollectionBase::_RaisedException` `0x4FE813` → `0x4FE85D`，运行期是否命中错误路径 `[待核]`）。启动期的 `_InitBadAllocException`/`_CopyException` 区域（`0x50CBB1/0x50CA1F`）不在本次 `__getptd` 调用者清单中（不依赖 PTD 的 `+0x88/+0x90`）——与 rtti-exception 的「不读 PTD」一致。
- **线程约束**：C++ 异常展开/捕获只在抛出线程；`SE_Exception` catch 与 rethrow 也在同一线程的栈/PTD 状态里。`translator`（`sub_4539B0`）在故障线程的 foreign handler 搜索中被调用，`catch(SE_Exception)` 在主线程/worker 上各自独立；主线程的 catch **不会**接住 worker 的异常。worker 没有安装 translator ⇒ 硬件异常不会转成 `SE_Exception`。`[已核]` translator/PTD 语句；`[推断]` 跨线程 catch 不可行（C++/Win32 标准）。
- **线程退出**：`_endthreadex` 只调 `__freeptd`（清 FLS/TLS 槽、`_freefls` 释放 PTD）然后 `ExitThread`；`_freefls` 只释放 PTD 成员，不调用 translator、不处理未捕获异常。若线程有未处理 C++/foreign 异常，目标会走 CRT 的未处理异常过滤器/`terminate`（全局 `SetUnhandledExceptionFilter` 安装点见 seh-bridge）；**没有**任何跨线程 catch。若线程正常退出而 translator 非空，PTD 的 FLS callback 释放它；translator 本身只是函数指针，无析构语义。`[已核]` 清理路径；`[推断]/[待核]` 未处理异常的最终 OS 行为需真机验证。

#### 1.4.3 与 seh-bridge / rtti-exception 结论核对

| 既有报告结论 | 本次核对 | 异同 |
|---|---|---|
| seh-bridge：translator 是 per-thread，主循环安装/复位，worker 未安装 | 一致：`_set_se_translator` 2 个调用点 `0x4122CE`/`0x41389C`；`_CallSETranslator` 读 PTD `+0x80`；`_threadstartex` 不复制 `+0x80` | **一致** |
| seh-bridge：`_threadstartex` 从父 PTD 复制 `+0x54/+0x58/+0x4` | 一致：`4EA3A4..4EA3B4`；copy 源是 `__beginthreadex` 创建的启动块；`+0x80` 不在其中 | **一致**（本 slice 补了分配/初始化 EAs） |
| seh-bridge：`_set_se_translator`/`_CallSETranslator` 读 PTD `+0x80`，`_CurrentException` 读 `+0x88/+0x90` | 一致：`4E8C8B/4E8C99`、`4E718D`、`4F03E0`、`50C929..50C994` | **一致** |
| rtti-exception：`std::current_exception` 0x4FE7B9 有调用点，`_CurrentException` 0x50C912 读 `+0x88/+0x90` | 一致：`4FE7B9→4FE77F→50CB73→50C912`；`0x50C979` 分配 0x54 字节 | **一致** |
| rtti-exception：启动 `_InitBadAllocException`/`_CopyException` 不读 `_getptd` | 本次 `__getptd` 调用者清单中没有 `0x50CA1F`/`0x50CBB1` 路径；一致 | **一致**（本 slice 未逐条重跑启动表，只作静态调用者核对） |
| **审计 §2.4 / review-r2 §D.2：TLS 仅 CRT 单索引 `dwTlsIndex`；`TlsAlloc` 只有 `__crtTlsAlloc`** | **不一致/需更正**：`dwTlsIndex 0x55EF58` 是 ConcRT SchedulerBase 索引；CRT 用 `0x55A234` + `0x55A230`，正常 FLS 路径；`TlsAlloc` 还有 `0x4F0D86`/`0x4FBBA1`/`0x50931B`/`0x50EF6F` 等；`__crtTlsAlloc 0x4F094A` 只是 Fls 不可用时的 fallback 包装 | **明确差异**（依据 §1.1.2/1.1.3） |
| 审计 §2.4：AGE 只有 `fs:0`，无 `fs:2C` | 一致：2,332 条 `fs:` 全是 `fs:0`（含 COLLAPSED）；PE 无 TLS 目录 | **一致** |

### 1.5 当前 AOT 实现（「现在是什么」，不是应当是什么）

#### 1.5.1 代码/符号（HEAD `75ba08b7`）

- **TLS/FLS shim**：`apps/emulator-lift/src/win32-shim/kernel32_error_tls.cpp`：
  - `shimTlsAlloc`（分配槽位）、`shimTlsFree`、`shimTlsGetValue`、`shimTlsSetValue`；`shimFlsAlloc` 转 `shimTlsAlloc`，`shimFlsFree/Get/SetValue` 转对应 TLS（`166-182`）；`FlsAlloc` **丢弃 callback**（文件头偏差 4；首调用记日志）。
  - TLS 值数组地址 = 当前 `cpu.fs_base + 0x2C`（`tlsArrayEa`），槽 0 保留、1..63；分配位图 `ProcessState::tls_bitmap_ea`（装配后 `AotHost::prepare` 设为 `layout_.tls_array_ea + 0x100`，`aot_host.cpp:326`；`Machine::prepare` 同理）。没有 `proc` 的旧夹具回落 `array_ea+0x100`。
  - **不是进程一份值数组**：每个 `X86`（每个 guest 上下文）按自己的 `fs_base+0x2C` 读值数组；但多个 `X86` 可能指向同一数组（见下）。
- **主线程 TEB/TLS**：`image.cpp:428-439` 提交 TEB/PEB/TLS 数组页，`TEB+0x2C = layout.tls_array_ea`；`aot_host.cpp:314` `cpu_.fs_base = setup_.teb`。
- **音频 feeder**（`src/host/audio.cpp`）：`setupFeederContext` 在 `1522` `audio_cpu_ = *cpu_`，`1568-1590` 只提交自己的 TEB 页、覆写 `TEB+0x00/0x04/0x08/0x18/0x24`、`audio_cpu_.fs_base = feeder_teb`；**没有改 `TEB+0x2C`**（注释明说「TLS 数组 / PEB / ProcessId 从主 TEB 抄一份 —— ⛔ 本轮不做 per-thread TLS」）。`audio_cpu_.calls` 是新的；`seh` 字段未改（主 `X86::seh==nullptr` 时 `sehOf` 回落 `hostOf(cpu)->seh()`，故 feeder 与主线程共用主机 `Seh` 状态机）。
- **winmm 第二上下文**（`src/win32-obj/winmm_context.cpp`）：`prepare` 拷贝主 TEB 页，然后覆写 `+0x2C = winmm_tls_array`（`209`）；自己的 TEB/1MiB 栈/`Seh`/`GuestCallStack`/`X86`；`winmm_tls_array` 零初始化，**位图不搬**（沿用 `ProcessState::tls_bitmap_ea`，注释 `187`）；`winmm_cpu_.seh = &winmm_seh_`（`176`）。
- **当前 AOT 没有宿主侧 PTD/translator 状态**：PTD 是 guest CRT 通过 guest `calloc`/TLS 槽产生；translator 存在 guest PTD `+0x80`。`X86::seh` 状态机与 guest PTD 是两件东西。
- **当前 AOT 的 Fls 路径**：`GetProcAddress` 查 shim 注册表返回已登记的 Fls 四个导出（`kernel32_process.cpp:924+`）；既有 AOT 日志（`docs/03-emulator/v13/s4b/logs/boot240.log:51-55`，commit 日期 2026-12-15）显示启动时确实 `GetProcAddress` FlsAlloc/Get/Set/Free 四个成功，随后 `FlsAlloc: 转 TlsAlloc（同一份槽表）；回调不执行（无每线程 teardown）`。⇒ **当前 AOT 下目标 CRT 走 FLS 路径，但 callback 被丢弃**。

#### 1.5.2 主线程/第二上下文的 TLS、PTD、translator 共享/隔离

| 面 | 主线程 | 音频 feeder（宿主线程，当前 AOT） | winmm 第二上下文 |
|---|---|---|---|
| TEB / `fs_base` | `layout.teb_ea` | `layout.feeder_teb`（自己的） | `layout.winmm_teb`（自己的） |
| `TEB+0x2C` TLS 数组 | `layout.tls_array_ea` | **同一个主数组**（拷贝主 TEB 时保留 +0x2C） | `layout.winmm_tls_array`（独立、零初始化） |
| TLS 值隔离 | — | 与主线程**共享**值 | 与主线程**隔离**（`winmm-second-context` 测试断言） |
| 槽位分配位图 | `ProcessState::tls_bitmap_ea` | 同一进程级位图 | 同一进程级位图 |
| PTD | 主线程 `__mtinit` 分配后共享 | 取主 TLS 槽 ⇒ **同一主 PTD**（若已设置） | 自己数组初值 0；若 guest CRT 调 `__getptd` 则用同一 FLS 索引懒分配**自己的 PTD**（当前 AOT 无测试确认是否会触发） |
| LastError / thread_id | 各 `X86::shim` 字段 | feeder 独立 `X86`（`last_error=0`，自己的 tid） | winmm 独立 `X86`（自己 tid） |
| `Seh` 状态机 | 主机 `Seh`（`HostServices::seh()`） | **与主线程共用**同一主机 `Seh`（`cpu.seh` 仍空，回落同一对象） | 自己的 `winmm_seh_` |
| translator | guest PTD `+0x80` | 因与主线程共享 PTD ⇒ **看到主线程的 translator**（若主线程安装） | 若自己的 PTD 被分配，`+0x80` 初值 NULL；当前无测试 |
| FLS callback | AOT 丢弃 | AOT 丢弃 | AOT 丢弃 |

> 说明：`winmm-second-context` 的测试（`tests/winmm_context.cpp:349-352`）只断言 `winmm_tls_array+4` 有值而主 `layout.tls_array_ea+4` 为 0、主线程 `TlsGetValue(1)` 读不到；**未测 guest CRT PTD 的懒分配/translator/FLS callback**。`audio-device/feeder-teb-is-own`（`tests/audio.cpp:1190-1246`）只测 feeder TEB/栈/`fs_base` 分离，不测 `TEB+0x2C`/TLS 值隔离。

#### 1.5.3 现有测试/CTest（名称与读法）

- 相关 CTest（CMake 顶层注册、pure 档）：`shims-core`（`tests/shims_core.cpp`：TLS `tls-slots` + FLS `fls-slots` 一条往返；FLS callback 被丢弃的偏差已写在断言注释）、`winmm-second-context`（`tests/winmm_context.cpp`：worker 线程 id/`fs_base`/TLS 值隔离）、`seh-second-context`（`tests/seh_second_context.cpp`：winmm 自己的 `Seh`）、`winmm-cs-block`（`tests/winmm_cs.cpp`）、`winmm-no-atomic`（`tests/winmm_no_atomic.cpp`）；`audio-device`（`tests/audio.cpp` 的 `feeder-teb-is-own` 等 case）。只读核对未运行。
- 读法（本次只读约束下未执行；命令供复跑）：
  ```bash
  ctest --test-dir apps/emulator-lift/out -R '^(shims-core|winmm-second-context|seh-second-context|winmm-cs-block|winmm-no-atomic)$' --output-on-failure
  # 或读用例名：ctest --test-dir apps/emulator-lift/out -N -R 'winmm|shims-core'
  ```
- 测试覆盖缺口（当前 AOT）：① 没有 guest `__mtinit`/`__getptd`/PTD 懒分配测试；② 没有 `FlsAlloc` callback/`_freefls` 线程退出释放测试（`FlsAlloc` 回调直接丢弃）；③ 没有音频 feeder 的 TLS/PTD 隔离或共用测试（现有测试不断言 `TEB+0x2C`）；④ 没有 winmm 的 PTD/translator 隔离测试；⑤ 没有 `std::current_exception`/translator 跨线程测试；⑥ 没有 `_endthreadex`/`ExitThread` 在真实 guest 线程上的测试（当前 `ExitThread` 是 unimplemented）。
- 与 `apps/emulator-lift/docs/thread-model-feasibility.md` 的差异：该文档（2026-11-07 初版，2026-12-03 注释）把 **TLS 值数组**写成「进程一份（`layout.tls_array_ea`）」；当前 HEAD 的 winmm 已按 `docs/03-emulator/winmm/design.md` §2.5 改为独立 `winmm_tls_array`（`winmm_context.cpp` / `image.h`），但 main 与音频 feeder 仍共享主数组。⇒ 该文档对「进程一份」的描述已被 winmm 部分推翻，对 main/feeder 仍成立。

### 1.6 新方案含意（只列事实/选项/影响，不裁决）

> 平台口径：**win x64 与 macOS arm64 同等重要**；所有 guest 可见 Win32 接口由 shim 实现、⛔ 不透传宿主系统（`context.md` 2026-12-17 用户更正）。以下两端都适用，差异只在 shim 内部如何用宿主设施实现。

1. **前提修正（事实）**：§1.4 的「目标程序只有唯一一个简单线程」不能保留；正常启动路径已创建 DirectSound 线程（boot 路径），当前 AOT 又有音频 feeder/winmm 第二上下文；MF/ConcRT 线程可延后但必须显式设边界。每个 guest 线程要有自己的 TLS/FLS 值、LastError、PTD、translator、异常状态。
2. **FLS 导出面决定 guest CRT 路径（事实/影响）**：目标 `__mtinit` 在 Fls* 四函数都可用时走 **FLS**（当前 AOT 即如此，日志已核），并期望线程退出时回调 `_freefls` 释放 PTD；若新 shim 不导出 Fls*，目标自动回退到 TLS（无 FLS callback，PTD 只能靠 `_endthreadex` 或永不释放）。因此“是否实现 Fls*”不是纯实现细节：它改变 guest CRT 选路与 PTD 生命周期；若导出就必须实现 per-thread FLS 值与线程退出回调（顺序/时机需与 guest 依赖一致，至少保证在 guest 线程上下文仍可执行时调用）。
3. **TLS/FLS 值的表示（选项/影响）**：
   - guest CRT 保留翻译：PTD/FLS/TLS 槽可继续按 guest 内存/guest TEB 布局存在；shim 的 Tls*/Fls* 读写当前 guest 线程的槽。需要每个 guest 线程有独立 TEB/TLS 数组（或等价 guest 可见记录），并在 FLS callback 执行时切换到该线程上下文。
   - 替换 CRT 运行时为 handle-aware 等价实现：TLS/FLS 值可放 host thread_local/自有表；PTD 可不以 guest 对象存在；但 guest 可见 API 语义（每线程值、进程级索引、初始 0、成功/失败 last-error、FLS 回调）必须保持；若 guest 仍调用保留的 CRT 函数（locale/EH/exception_ptr），其隐藏状态也要等价。
   - 目标没有 `fs:2C` 直接访问/无 `__declspec(thread)`（§1.1）⇒ guest TLS 数组的具体地址/布局不是 guest 直接可见契约；但 `Tls*/Fls*` 的 API 语义与 FLS callback 是 guest 可见的。
4. **PTD 建模（选项/影响）**：
   - 若 guest `__mtinit`/`__getptd_noexit`/`__beginthreadex`/`_threadstartex`/`_endthreadex`/`_freefls` 仍按目标代码执行，PTD 自动产生并留在 guest 堆；新方案只需提供正确的 per-thread Tls/Fls shim、线程/退出/回调与 guest 堆。
   - 若按 §1.6 把 guest EH 运行时（`___CxxFrameHandler3`/`_CxxThrowException`/`_CallSETranslator`/`RtlUnwind`）替换成 host C++ 异常，**PTD 的 `+0x88/+0x8c/+0x90/+0x94/+0x98/+0x20c` 不会由 host throw 自动更新**；保留翻译的 `std::current_exception`、`_set_se_translator`、`__ExceptionPtr::_CurrentException`、`__uncaught_exception`、`_raise`/`__XcptFilter`、`_setlocale` 等仍会读 guest PTD。必须二选一（或混合）：在 guest throw/catch 边界同步这些字段；或把这些函数也替换为 host 等价实现。不能只替换 `__CxxFrameHandler3` 而留下会读 PTD 的 CRT 函数。
   - PTD 其他字段（errno/rand/locale/异常过滤/terminate handlers）属于 guest CRT 的线程局部可观察状态；若替换启动/CRT，需要逐一保留/替代，否则错误/locale/异常处理路径改变。
5. **translator（选项/影响）**：
   - 保留 `_set_se_translator`：必须是 per-guest-thread（默认 NULL、不继承，主循环 `0x4122CE`/`0x41389C` 对应）；在硬件 fault 线程上调用 translator 并合 guest x86 `EXCEPTION_RECORD`/`CONTEXT`；**win x64 不能直接使用 host x64 SEH/CONTEXT，macOS arm64 无 SEH**，两端都要自建故障捕获/结构合成/guest EA 映射。影响的业务：3 个 `catch(SE_Exception)` 及 `0x43EB7A` 重抛路径（见 seh-bridge）。
   - 不保留：显式记录偏差（目标硬件异常→`SE_Exception`→错误恢复/重抛语义不复现），触发即 abort/终止；worker 线程本来无 translator，所以不受此条影响。`_CallSETranslator`/`FindHandlerForForeignException` 若随 guest EH 一起被替换，translator 即使保留也需要 host unwinder 的 foreign 异常分支配合。
6. **异常对象与 `std::exception_ptr`（选项/影响）**：
   - 若使用 host C++ 异常承载 guest 异常：host 异常对象/异常指针是 host 形态，不能用 host 指针直接填 guest 内存；需以 32 位 guest handle 指向 guest 异常对象/ThrowInfo/TypeDescriptor，或统一 guest 异常对象 + catch-all/手工类型匹配。异常对象属于 guest 地址空间（thrower 栈/全局/guest 堆），`_CxxThrowException` 不分配；catch 对象复制/析构须按 guest EH 元数据执行。
   - `std::exception_ptr`：guest 实现是 guest 堆 shared_ptr<__ExceptionPtr>（`0x54` 字节对象 + 记录拷贝），构造后不依赖原线程 PTD，**可跨线程转移**；若新方案 retained guest `current_exception`，必须在 guest throw/catch 时同步 PTD `+0x88/+0x90`；若替换 exception_ptr/current_exception，则可用 host 等价实现，但 `_InitBadAllocException` 等启动期 guest 代码若仍执行会依赖 guest `__ExceptionPtr` 布局/ThrowInfo（rtti-exception 已核它不读 PTD）；错误路径上的 PPL chore 异常可能触发 `current_exception`，是否要求首版支持需裁决。
   - `__CreateFrameInfo`/PTD `+0x98` 链跟踪待析构异常对象；host unwind 若接管 catch/cleanup，需保留对象析构/清理（或让 guest EH cleanup 代码继续执行）。
7. **线程退出（选项/影响）**：每个 guest 线程退出（start 返回、`ExitThread`、`_endthreadex`）要有一次线程清理：先跑 guest FLS callbacks（当前 AOT 无），再销毁该线程的 guest TLS/PTD/其他每线程状态；`_endthreadex` 路径还要保留 `__freeptd` 的 clear-slot/free 语义。宿主线程退出时的 `thread_local` 析构顺序不能替代 guest FLS callback（callback 是 guest 代码，需在 guest 上下文/栈上运行）。两端实现方式不同但 guest 可见结果必须相同。
8. **平台差异（事实/选项）**：
   - **win x64**：宿主有线程/TEB/SEH/VEH/`_set_se_translator`/`Fls*` 等，但 guest 是 x86-32；不能用 host `_set_se_translator`/host `CONTEXT`/host `type_info`/host 异常对象布局直接充当 guest；shim 可用宿主设施做内部实现（线程、信号/VEH 等）。`thread_local` 可用于内部每线程状态；若 guest 线程与 host 线程 1:1，TLS/FLS shim 需确保 guest callback 在宿主线程退出钩子之前执行。
   - **macOS arm64**：没有 guest TEB/FS/SEH；guest fs:0 需要按 §1.6 丢弃/映射，TLS 数组不是 guest 直接访问契约；FLS/TLS 全由 shim 自建；硬件异常桥只能靠 signal/Mach/显式 mem helper 检查 + 自行合成 guest x86 ER/CONTEXT；host C++ EH 是 DWARF/Itanium ABI（`__cxa_*`），与 win64 MSVC EH 不同，但都只作为 host 实现，不影响 guest 类型名匹配。
   - 两端都必须自己实现 guest-visible Tls*/Fls*/线程生命周期语义；不得以「Windows 有系统 Fls/SEH」或「macOS 无 SEH」为由省略 shim/合同。
9. **可先 abort/延后（候选，不裁决）**：
   - ConcRT 调度器/UMS/ThreadProxy 及其全部 TLS 索引：只在 MF/ConcRT 路径（WMV/MP4/MF）出现；正常 MPG 不触发，可设显式不支持边界。
   - DShow 异步 pin 线程：取决于 DShow shim 是否采用 `IAsyncReader` +0x10 语义；可为 shim 契约选择不触发/abort。
   - winmm `timeSetEvent` 回调线程：目标当前正常路 AOT 不 arm；若 host 保留延迟 EOS 路径才需真线程/第二上下文。
   - 硬件 SEH/translator 桥：若首版只支持 C++ 标准异常，可明确 abort/偏差；代价是 `catch(SE_Exception)` 错误恢复/重抛不复现。
   - PPL `current_exception`/exception_ptr 错误路径：若正常成功路径不抛异常，可延后并登记；但 guest 启动期 `_InitBadAllocException` 以及任何保留的 guest `__ExceptionPtr` 代码仍需处理（不能因“业务没直接调用”就忽略）。
   - 任何延后项都要把「未实现时触发即 abort/边界」和「与目标真机差异」写成显式裁决；正常 DirectSound 线程/主线程是必须支持项，不能归入延后。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **Fls vs TLS 选路在两端新实现中的运行期确认**：在 `__mtinit` 的 `0x4F0D86`（TlsAlloc）/`0x4F0E06`（FlsAlloc 间接）下断点，或读 guest `0x55E464..0x55E470`/`0x55A230`；当前 AOT 日志已核走 Fls；新的 win/mac shim 若新增/删除 Fls 导出必须重测。`[待核-运行期]`
2. **raw 线程是否懒分配 PTD**：在 DShow `0x402380`、DirectSound `0x4B5AA0`、winmm `0x4D5E40` 线程内断 `__getptd_noexit 0x4F0AB5`/`__calloc_crt` 或 `_freefls 0x4F0B48`；本次仅静态闭包下界（不触发正常路径），错误/异常/CRT 调用是否触发未核。
3. **FLS callback 的线程退出行为**：在真实 Windows（Fls* 路径）断 `_freefls 0x4F0B48`，确认 raw 线程返回/`_endthreadex` 各自何时调到；在 macOS/新 shim 原型确认自实现 callback 的时机与 guest 上下文可用性。当前 AOT 丢弃 callback，无法验证。
4. **worker 线程 translator NULL 与硬件异常行为**：在 DShow/DirectSound/MF/winmm 线程读 PTD `+0x80`，在 worker 制造 AV，确认不会由主线程 `catch(SE_Exception)` 接住、最终走 UEF/terminate；同时记录 `EHFlags` 0/1 的实际帧。需真机/原型两端分别做。
5. **`std::current_exception` / exception_ptr 跨线程实际路径**：PPL chore 抛异常时 `0x4FE85D`/`_CurrentException` 是否触发、异常记录能否跨线程后再 `rethrow`；当前仅静态路径 + rtti-exception 的调用点，运行期 `[待核]`。若采用 host C++ EH，需验证 guest `exception_ptr` 对象在 host throw/catch 边界是否可构造/重抛。
6. **PTD 字段写点未全**：`+0x78/+0x7c`（terminate/unexpected）的 writer 未在本次 getptd 调用者中定位；`+0x04` 的语义/其他 reader 未定；`+0x60/+0x64` 字段名未定。可用全 `.text` 调用点 + 数据流或调试器 watchpoint 补。
7. **FLS 回调顺序/多索引**：目标只分配 1 个 FLS 索引（PTD），但若新方案/其它模块增加多个 FLS 索引，需确认 Windows 与自实现 callback 的顺序（本次未查文档；目标当前只有 1 个，正常路径不受影响）。
8. **AOT 现有适配是否漏 per-thread TLS**：本次只读代码未运行 AOT；音频 feeder 共享主 TLS 数组/主 PTD 是否在实际音频路径造成数据竞争/正确性问题，需要运行期/调试器核（尤其 feeder 上是否执行 `__getptd`/异常路径）。
9. **AOT winmm 线程上是否分配 PTD**：`winmm_tls_array` 独立且初始 0；若 winmm guest 代码调用 `__getptd`，会以共享 FLS 索引分配第二个 PTD 并写入自己数组。当前正常路径不 arm；需要 arm/夹具验证。`[待核]`
10. **平台实测**：以上 1–9 在 win x64 与 macOS arm64 各自需要的最小实验（现存日志只覆盖当前 AOT，不是新 lift 原型）；新方案中的 host C++ EH/unwinder、FLS callback、信号/VEH 故障桥需要两端独立原型。`[待核]`

---

## 3. 复跑命令与读数清单（本次 2026-12-17）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

# 语料与 PE
node tools/disasm.mjs --stats
#   -> .lst 530,297 行；.text 0x401000-0x51c600；sha256 7a7ba237...48a50；Imagebase 0x400000
shasum -a 256 corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
#   -> 1937f086...d3b134
python3 .tmp/redesign-verify/tls-lifecycle/pe.py tls
#   -> TLS dir rva 0x0 size 0；no TLS directory

# 全 .text 展开 + 1519 个 COLLAPSED 区间 PE 重解码；统计 fs / Tls* / 调用者
python3 .tmp/redesign-verify/tls-lifecycle/scan.py > .tmp/redesign-verify/tls-lifecycle/scan.out
#   -> names for targets...；getptd_noexit 6 / getptd 64 / ...；fs: refs 2332
#   -> Counter({'0': 2293, '[0]': 39})
#   -> Tls 站点（本项目脚本内统计，见 §1.1.2）

# PTD 偏移/调用者启发式扫描
python3 .tmp/redesign-verify/tls-lifecycle/ptdscan.py > .tmp/redesign-verify/tls-lifecycle/ptdscan.out
#   -> GETPTD CALLS 69 in 39 functions
#   -> OFF +0x14/+0x54/+0x58/+0x5c/+0x60/+0x64/+0x68/+0x6c/+0x70/+0x78/+0x7c/
#      +0x80/+0x88/+0x8c/+0x90/+0x94/+0x98/+0x9c/+0xa0/+0xa4/+0xb0/+0xb4/+0xb8/
#      +0xbc/+0xc4/+0xc8/+0x20c

# 关键函数逐条确认（脚本用 cstool；EA 为锚）
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4F0CE5 0x17B   # __mtinit
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4F0AB5 0x79    # __getptd_noexit
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4F0A01 0xB4    # __initptd
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4EA35D 0x64    # _threadstartex
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4EA3C2 0xA0    # __beginthreadex
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4F0B48 0x12F   # _freefls
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4F0C77 0x6E    # __freeptd
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x4E8C80 0x24    # _set_se_translator
python3 .tmp/redesign-verify/tls-lifecycle/pe.py dis 0x50C912 0x10D   # __ExceptionPtr::_CurrentException
```

- `scan.py` 输出关键行：`fs: refs 2332`；`Counter({'0': 2293, '[0]': 39})`；`TlsAlloc 6`、`TlsGetValue 9`、`TlsSetValue 12`、`TlsFree 5`（站点见 §1.1.2）；`getptd_noexit` 6 站点（`0x4EA302/0x4F0B31/0x4F15FB/0x4F160E/0x4FA190/0x505030`）；`getptd` 64 站点（列表见 `ptdscan.out`，39 个函数）。
- `ptdscan.out` 关键行：`GETPTD CALLS 69 in 39 functions`；偏移表见 §1.2.2。
- 现有 AOT 日志（不是本次运行；commit 2026-12-15）：
  ```bash
  sed -n '49,56p' docs/03-emulator/v13/s4b/logs/boot240.log
  # [shim] kernel32!GetProcAddress: kernel32!FlsAlloc ⇒ thunk 0x7FFE14D8（已实现）
  # ... FlsGetValue/FlsSetValue/FlsFree ...
  # [shim] kernel32!FlsAlloc: 转 TlsAlloc（同一份槽表）；回调不执行（无每线程 teardown）
  ```
- 当前 AOT 代码/测试（只读）：
  - `apps/emulator-lift/src/win32-shim/kernel32_error_tls.cpp`（TLS/FLS shim；`FlsAlloc` 丢 callback）
  - `apps/emulator-lift/src/core/image.cpp:428-439`（主 TEB/TLS）
  - `apps/emulator-lift/src/aot/aot_host.cpp:314,326`（`fs_base`、`tls_bitmap_ea`）
  - `apps/emulator-lift/src/host/audio.cpp:1522,1568-1590`（feeder TEB；+0x2C 仍主数组）
  - `apps/emulator-lift/src/win32-obj/winmm_context.cpp:176,187-212`（winmm 独立 TLS 数组/Seh）
  - `apps/emulator-lift/tests/winmm_context.cpp:349-352`、`tests/audio.cpp:1190-1246`、`tests/shims_core.cpp:526-600`；CMake `add_test`：`shims-core`、`winmm-second-context`、`seh-second-context`、`winmm-cs-block`、`winmm-no-atomic`。

---

## 4. 边界与未做

- **没有改任何 tracked 文件**；`git status --porcelain` 开始时为空；结束时唯一输出是 `?? alloca_sites.json`（13783 字节，mtime 12:40；不是本 slice 写的——本 slice 只写了 gitignored 的 `.tmp/redesign-verify/tls-lifecycle.md` 和 `.tmp/redesign-verify/tls-lifecycle/` 下的临时脚本/输出；该文件留待产生它的会话处理，本 slice 未改动它）。
- **没有构建产品、没有跑 `pnpm test`/`ctest`/任何测试、没有 commit、没有起子代理**。所有 AOT 结论来自只读代码与既有日志；本报告没有把静态下界当运行期可达。
- 读过的背景/线索（不替代本次独立核对）：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（§1.4/1.6/1.10）、`docs/05-redesign/2026-12-17-lift-plan-audit.md`（§2.4/§5.2/§3.2）、`docs/05-redesign/2026-12-17-lift-plan-audit/review-r2-eh-threads.md`、`.tmp/redesign-verify/context.md`、`threads.md`、`seh-bridge.md`、`rtti-exception.md`、`apps/emulator-lift/docs/thread-model-feasibility.md`；以及相关源码/测试（见 §3）。
- **未做**：AGERC 本轮未展开（其 TLS 是另一模块，未核；按审计 §5.1 延后）；`c` 文件未作为锚（只作线索）；未对每个 `Fls*`/`Tls*` 间接调用点做数据流证明（静态下界）；未运行任何真机/新原型。
