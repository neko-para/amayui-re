# 04 · 内存 / arena / 堆 / 句柄（模块设计）

> **日期**：2026-12-17。**性质**：只读设计；不改代码、不构建、不跑全量测试。
> **前提**：`../2026-12-17-lift-technical-plan.md`、`../2026-12-17-lift-plan-audit.md`、
> `../2026-12-17-lift-verification/decisions.md` 与 `summary.md`。
> **本模块资料来源**：`stack-arena.md`（4G 映射 / guard / 16 KiB 宿主页）、`startup-loading.md`（模块句柄 / PE ImageBase）、
> `special-stack-forms.md`（栈形态，作为 05 接口输入）、`threads.md`（真线程范围）、`tls-lifecycle.md`（TEB/PTD 依赖）、
> `seh-bridge.md`（host fault 现状 / fault 桥选项）、`cost-fault-bridge.md`（显式检查 vs trap 的成本）、
> `review-r2-eh-threads.md` §E（分配器三层形态）、`docs/03-emulator/address-space.md`（UB / 地址值口径）。
> **标签**：`[已核]` = 审计报告已证；`[推断]` = 由已证事实推出但未直接观测；`[待核]` = 需运行期 / 另一平台实验；
> `[设计]` = 本设计选择（不是既有事实）。

## 0. 摘要（先看这个）

- **地址空间模型**：一个 **4 GiB、4 GiB 对齐**的宿主预留作为 guest arena；`host = base + (uint64_t)guest_addr32`。
  基址**不硬编码**：macOS arm64 实测 `0x100000000` / `0x200000000` 不可用、`0x300000000` / `0x400000000` 可用；
  win64 原型只记录过 `0x100000000` 成功（未复跑）——新运行时在两端都做“候选基址 + 对齐校验”，拿不到就启动期 abort。
- **值域分离**：`guest_addr32`（访存地址）、`guest_fn32`（函数指针）、`win_handle32`（内核 / 堆句柄）、
  `module_handle32`、host 指针分开。**用户内存域** `[0x00010000, 0x80000000)` 才是可映射地址；
  含 `win_handle32` 的系统窗口 `[0x80000000, 0xFFFFFFFF]` 恒不可访问。真实模块句柄 / 真实函数地址 = 镜像 EA
  （本来就是 guest 地址）；合成函数句柄的**值域窗口**由 04/01 保留、**02 发号**（不是页区）；系统 / 假模块句柄用
  独立**值域**（不是 `reserveRegion` / 不是 handle-table 条目）。**host 指针不得写入 guest 内存**。
- **堆**逐层实现：Win32 `Heap*/Global*/Local*/Virtual*/CoTaskMem*` 是 shim；当前 11 的 route 是 **T**，
  `malloc/new` 是 guest 静态 CRT 代码（经 04 的堆分配器）；04 提供唯一底层分配器 / 保留区分配器。块元数据在
  **宿主侧**（guest 内存只有载荷），支持多堆、动态扩区、8 B 堆对齐、64 KiB `VirtualAlloc` 对齐与内部
  `allocAligned`。失败返回 0/错误码，**不抛宿主异常**；`BadAlloc_Exception` / `std::bad_alloc` 归 11/06。
- **访存 helper（Mode 驱动）**：canonical 是 `mem::rd*/wr*`、`mem::copy/move/fill` 等。**Full 默认显式检查**：
  检查 guest 4 KiB 页状态 / 保护，失败产生 **07 的 `FaultRecord`**（04 只填其中 `FaultAccessClass`/`FaultOrigin`/
  `FaultSiteInfo` 分类子结构）并交 07；宿主 trap 是兜底。**Stage 0 可关闭检查**，靠宿主 trap + 07 的终止/`FaultSink`。
  `FaultClass` 是 07 的高层语义（`Guest/Host/StackGuard/Unknown`）；04 的 9 值是 `FaultAccessClass`（P3）。
  `FaultRecord` 是运行时唯一记录；04 不再有自己的 `FaultInfo` 运行期类型，不构造 ER/CONTEXT/translator。
  越界（落在已映射块内）、悬垂、数据竞争、非法指针算术按用户口径视为 UB，不模拟、不保证检出；Full 的显式检查
  只覆盖“目标会 fault 的 guest 地址访问”，其余碰巧触发宿主 trap 时按 trap 处理。
- **保护页 / 代码页**：跨平台以 **guest 4 KiB 页**记账（`VirtualQuery` / `VirtualProtect` 的语义面），
  宿主机保护映射按宿主页（macOS 16 KiB）**粗化**；新提交的 guest 页清零。arena 从不映射为可执行，
  guest 代码只以函数句柄 + 函数表进入；**SMC 不支持**，代码页写入可选检测并响亮 abort（默认不保证检出）。
- **Stage 0**：本模块先把 arena / 页表 / 区域分配 / 堆 / 句柄 / 分配 API shim / 模块与栈区域交出来，
  fault 只做“分类 + 交 07 terminate”。完整 07 的 guest SEH / C++ catch、保护异常 / CONTEXT 由 07/06 接手；
  04 只定义它们要用的数据与接口。
- **明确不继承**：旧 `GuestLayout` 的所有固定地址、旧 `GuestMemory` 的非对齐基址、旧“唯一 guest 堆 / 单 token
  串行化”、旧 `VirtualAlloc` bump 窗 `0x20000000..arena_base`、旧 `guestFault → _Exit(3)` / `hostFault → _Exit(4)`
  策略、旧 fake handle 编号 `0x7F000000+…`、旧 AGERC“换基址但不应用 `.reloc`”路径。本版**固定模块基址、不重定位**。
  见 §7。

---

## 1. 范围 / 非目标 / 前提

### 1.1 范围

- 4 GiB guest 地址空间（arena）的预留、基址选择、区域（reservation）分配与释放。
- guest 4 KiB 页状态 / 保护 / 提交 / 退回 / 查询的**数据模型**；与宿主页粒度差异的处理。
- `guest_addr32` / `guest_fn32` / `win_handle32` / `module_handle32` / host 指针的命名空间与类型划分。
- `base + guest_addr32` 的访存 helper（标量 / 块 / volatile / 原子 / 方向拷贝 / 16 字节）。
- 地址空间内的区域：guest 堆（含多堆）、`VirtualAlloc` 保留区、栈区、TEB/PEB/TLS、模块镜像、
  **值域窗口**（合成函数句柄 / 假模块句柄 / 句柄值域；不是页区）、COM / guest 对象内存；各区域的**分配接口**与归属。
- Win32 分配 API 语义层（Heap / Global / Local / Virtual / CoTaskMem）；与 CRT `malloc/new`、`_aligned_*` 的接口。
- 句柄表（`win_handle32`）与对象生命周期原语。
- 内存越界 / 未提交 / 无权 / guard / 非法指针的分类；与 07 的 fault 接口和 Stage 0 terminate 接缝。
- 地址取值（取局部地址 / 取静态对象地址）与 32 位指针算术的规则。

### 1.2 非目标（由别的模块设计）

| 模块 | 不属于本文的内容 |
|---|---|
| 01 装载 / 启动 | PE 文件解析、节映射、导入 / 导出 / IAT 绑定、`LoadLibrary` / `GetProcAddress` 实现、CRT 启动、TEB/PEB 内容初始化、初始线程 |
| 02 函数 / ABI | 函数发现、签名 / ABI 标签、函数表、合成句柄注册的内部实现（本研究只定**值域 / 类型 / 窗口归属**） |
| 03 指令 / 生成 | 解码、SSA、C++ 生成形态、`lea` / `rep` / `lock` 的具体 lowering（本文只定**helper 形状**与地址运算规则） |
| 05 栈 / 线程 / TLS | host 栈切换、TEB 字段、`__chkstk` / guard 行为、线程生命周期、WinMM/DirectSound 回调栈、每线程 TEB/TLS 内容 |
| 06 EH / SEH | 异常对象、catch / cleanup、异常类型匹配、`BadAlloc_Exception` 的构造 / 抛出 |
| 07 fault 桥 | 宿主 fault 捕获（VEH / signal / Mach）、ER / CONTEXT / `SE_Exception`、每线程 translator、安全转移、Stage 0 终止策略 |
| 10 shim | shim 注册 / ABI / 参数读取 / 回调 / 重入 / COM 方法分派 / 句柄表里**放什么对象** / 各 API 的具体语义实现 |
| 11 CRT / STL | `malloc/new` 是翻译还是替换、helper 替换清单、`new_handler` / `bad_alloc` 语义、CRT 线程 / FLS 运行时 |
| 12 构建 / 验证 | 构建管线、诊断开关、全量验收编排（本文只列验证项） |

### 1.3 前提（来自决策）

- **D1**：win x64 与 macOS arm64 同等重要；两端都按同一套 guest 可见语义实现，平台差异只在宿主实现内部。
- **D2**：所有 guest 可见 Win32 接口由 shim 实现、不透传宿主系统；分配 API 也是 shim。
- **D6**：无独立 oracle；用存档跑已知测试路径，不做完全一致状态比较。
- **D9 / D10**：UB 行为可自选或 crash；旧实现是素材，不是新方案前提。
- **方案 §1.1 / §1.3 / §1.10**：guest 指针都是 32 位；`host = base + handle`；栈优先放 4 G arena；
  guest 堆返回 32 位 handle；不把宿主 64 位指针放到 guest 可见结构里。
- **审计 §3.1**：**优先 host 栈在 4G arena**（win64 实验待做）；04 负责“栈区作为 arena 区域”的地址 / 保护，
  栈切换与 TEB 是 05 的事。
- **D4 / `threads.md`**：真线程范围 = DirectSound + WinMM；共享容器（堆 / 句柄表 / 页表）会被多线程访问，
  因此 04 的状态必须线程安全；旧单 token 串行化**不继承**。
- 目标二进制 `AGE.EXE`：PE32 x86、ImageBase `0x400000`、无 `.reloc`、无 TLS 目录（`summary.md` §1 / `startup-loading.md` §0）。
  AGERC 的 PE ImageBase `0x10000000`，旧实现换基址时不应用 `.reloc`（`startup-loading.md` §6）——这是旧实现缺口，
  不是新方案可以继承的行为。
- **复核修订口径（`RESOLUTIONS.md`）**：本版固定模块基址、不重定位（A4）；`FaultRecord` 唯一、04 只填分类子结构（A2）；
  句柄表 `HandleRef acquire/release`、`Other` / `ObjectKind` 二层、模块句柄不是 handle（A8）；合成 `guest_fn32`
  值域由 04/01 保留、02 发号（A11）；**Full 默认显式 fault 检查**（A19）；`mem::copy/move/fill` 为 canonical
  批量名（A26）。其余按 `review-a/b` 与本文 §9“复核修订”处理。

### 1.4 术语与值类型

| 名称 | 含义 | 值域 / 备注 |
|---|---|---|
| `guest_addr32` | guest 线性地址（指针 / “handle”） | 32 位；`host = base + (uint64_t)addr`；可用地址在用户窗口 `[0x00010000,0x80000000)` |
| `guest_fn32` | guest 函数指针 / 函数句柄 | 真实函数 = 镜像 EA（也是 guest 地址）；合成函数在独立保留窗口；**不是**数据指针 |
| `win_handle32` | 内核对象 / 堆 / 线程 / 文件等句柄 | 系统窗口 `[0x80000000,0xFFFFFFFF]` 的槽 + 代际，或文档固定的伪句柄（如 `-1`,`-2`）；**不是**模块句柄 |
| `module_handle32` | `HMODULE` / `HINSTANCE` | 真实模块 = 映射镜像基址；系统 / 假模块 = 独立**值域**（由 01/10 维护、04 保留/校验，不是 handle-table 条目） |
| `HandleRef` | 句柄的引用 / 租约（宿主侧） | 由 `HandleTable::acquire` 返回；带代际校验，close 后对象延迟到最后一个 ref 释放；不是 guest 可见值 |
| host pointer | 宿主地址（`void*` / 宿主对象指针） | **禁止**写入 guest 内存或 guest 可见结构；只在宿主代码内 |
| arena / base | 4 GiB 宿主预留的基址 | 4 GiB 对齐；`base % 2^32 == 0`；全局语义、不可变 |
| 区域（region） | arena 内一段保留的 guest VA 区间 | `[begin, end)`；可由堆 / VA / 栈等二次分配；有页状态 |
| 值域（value range） | guest 32 位空间中保留的**非映射值区间** | 不属于 region / 不提交页；占位（句柄 / 合成函数句柄 / 假模块句柄）；`reserveRegion` / `commit` 必须避开 |

> **存储表示**：guest 可见结构 / 镜像里的所有指针 / 句柄字段都是 **raw `uint32_t`**（guest ABI 布局不能因宿主类型而变）。
> 宿主侧（生成代码、shim 接口、内部对象）使用带类型的包装（`GuestAddr` / `GuestFn` / `WinHandle` / `ModuleHandle`）
> 并禁止隐式互转；进入 guest 内存时一律写成 raw `uint32_t`。`HGLOBAL` / `HLOCAL` 的 `GMEM_FIXED` / `LMEM_FIXED`
> 返回值在本设计里按 **`guest_addr32`**（内存域）处理，不是 `win_handle32`；`GlobalLock` / `LocalLock` 返回同一指针。

---

## 2. 识别策略

### 2.1 总原则：按**使用位置**识别，不按数值识别

guest 程序里的 32 位整数既可以当整数也可以当地址；编译后的 C++ 并不携带运行时标记。因此本设计**不**在运行期
根据数值范围猜“这是指针还是整数”，也不给 guest 指针加 tag。识别发生在**两次生成 / 接口边界的“使用方式”**：

1. **静态访存操作数**（`mov eax,[0x400000]`、`lea` 后解引用、`call [IAT]`）：03 把操作数 / 计算出的 EA 当 `guest_addr32`
   送进访存 helper；操作数本身就是地址。是不是“地址”由指令形式决定，不由数值决定。
2. **API 参数 / 返回值**：10 的 shim 签名表把参数 / 返回分类为 `guest_addr32` / `guest_fn32` / `win_handle32` /
   `module_handle32` / 整数；分配 API 的返回值按 §2.3 的表识别。
3. **函数调用目标**：02 的函数表把 `guest_fn32` 映射到 host 函数；不是查表来源的值一律 abort，不由数值区间推断。
4. **取局部 / 取对象地址**：03 在物化点调用 `Arena::guestOf(host_ptr)`（或等价 helper），用 host 地址在 arena 内的
   低 32 位 / 偏移得到 `guest_addr32`；这是唯一“host 地址 → guest 值”的入口，带调试范围校验。

所以“识别策略”的核心是：**所有访存必须经过 helper / 所有 pointer-like 值必须来自有 provenance 的 API 或地址运算**；
数值范围表（区域表 / 页表）只用于诊断、保护、`VirtualQuery`，**不用于决定语义或做分支**。

> 对 UB 的含意（`address-space.md` §4 的同一条口径）：如果 guest 把整数硬转成指针并解引用，或越界读写，本设计
> 不需要知道它“本来是什么”，不需要模拟越界行为，也不保证捕获；只有它碰到未映射 / 无权限 / guard 页时才成为
> 可诊断的宿主 fault。**禁止**为了让越界“看起来安全”而返回 0 / 静默截断。

### 2.2 值 / 地址分类表（构建期 vs 运行期）

| 种类 | 产生 / 来源 | 识别手段 | 构建期 / 运行期 | 表示与生命周期 |
|---|---|---|---|---|
| 镜像内静态地址（`.data`/`.rdata`/`.rsrc`/字符串等） | PE 节；模块基址 + RVA | 01 的 PE 节映射；03 的绝对操作数 / 取址；**本版固定基址、无重定位** | 构建期已知 RVA 与节属性；模块基址运行期（主模块 `0x400000` / AGERC `0x10000000`） | `guest_addr32`；随模块镜像生命周期（进程 / 卸载） |
| 真实 guest 函数地址 | 函数入口 EA；vtable / 回调 / 取址 / 导出 | 02 的函数表 / 01 的导出；**值 = 镜像基址 + RVA** | 构建期识别入口；运行期注册动态入口（`GetProcAddress`/COM） | `guest_fn32`；函数表条目带 ABI；与 `guest_addr32` 数值重叠是**故意**的 |
| 合成函数句柄 | shim 桩 / `addRuntime` / COM 方法 / `GetProcAddress` 动态目标 | **02 拥有函数表与合成值的确定性分配算法**；04/01 只保留**值域窗口**；10 catalog 引用 02 分配的值；01 IAT 取同一值；12 校验唯一性 | 运行期 | `guest_fn32`；落在独立保留的值域（**非页区**）；**绝不**当数据解引用 |
| 模块句柄 | `GetModuleHandle` / `LoadLibrary` / CRT 传入的 `hInstance` | 01 模块表；真实模块 = 镜像基址；系统 / 假模块 = 独立**值域**里的稳定槽（01/10 分配，04 保留/校验；**不是 handle-table 条目**） | 运行期 | `module_handle32`；真实值同时是可读的镜像地址（guest 可能读 PE 头） |
| 堆块 | `HeapAlloc/GlobalAlloc/LocalAlloc/CoTaskMemAlloc/malloc/new/…` | §2.3 API 表；shim 返回或 11 替换入口 | 运行期 | `guest_addr32`；归堆所有；`free/delete` / 堆销毁时结束；**不可移动** |
| `VirtualAlloc` 区间 | `VirtualAlloc` / `VirtualAllocEx`（若出现） | 同 API；04 的 VA 管理器 | 运行期 | `guest_addr32`；reserve/commit/protect 状态；`VirtualFree` |
| 栈上地址 | host RSP 所在 arena 栈；`&local` / `&arg` / `this` 物化 | 03 的物化点；05 的栈区；`guestOf` 校验 | 运行期（相对 SP） | `guest_addr32`；词法生命周期，返回后悬垂（UB） |
| TEB / PEB / TLS / FLS 槽 | 01/05 装载与线程初始化；API（`Tls*`/`Fls*`） | 01/05 的区域分配；API 返回 | 运行期 | `guest_addr32`；线程 / 进程生命周期 |
| 内核 / GDI / 堆 / 文件等句柄 | 10 的 shim（`CreateEvent`、`CreateFile`、`HeapCreate` …） | 10 的 API 签名表 + 句柄表 | 运行期 | `win_handle32`；系统窗口；`CloseHandle` / `Close`；引用计数 |
| COM / guest 对象 | 10 的 COM 注册 / 04 的堆分配 | 对象构造点；`obj+0` = vtable 地址；vtable 槽为 `guest_fn32` | 运行期 | `guest_addr32`（对象 / vtable 在堆）；引用计数生命周期 |
| host 指针 | 宿主 `malloc` / `std::` / 宿主栈 / host 对象 | 不应出现在 guest 值里；调试断言 | 宿主侧 | `void*`；不进 guest 内存、不进 guest 可见结构 |

**构建期已知 / 运行期分配**的界线：

- **构建期**：模块镜像内的静态位置 / RVA、函数入口 / ABI、IAT 槽（导入目标编译期已知，D7）、节属性、
  代码 / 指针表地址（vtable / RTTI / 导出）。**没有任何堆地址、栈地址、句柄值是构建期已知的**，生成代码不得内嵌它们。
  本版固定基址，不做 `.reloc` 重定位。
- **运行期**：堆地址、栈（host SP）、TEB / TLS、动态模块基址、`VirtualAlloc` 返回值、合成函数句柄、所有句柄、COM 对象。
  这些值只在运行期通过 API 返回 / 分配器 / 栈切换产生。
- **地址值不是 guest 可观察语义**：`HeapAlloc` / `VirtualAlloc` 不承诺同一分配序列的同一地址（`address-space.md` §4）；
  实现可以为了诊断选择确定性首次适配，但**不得**让正确性 / 生成代码依赖某个具体数值。显式的
  `VirtualAlloc(hint, …)` 成功 / 失败是 guest 可观察的（API 合同），见 §3.7。

### 2.3 分配 API 的识别表

**判据是“导入表 / 符号 / CRT 代码位置”，不是 `.c` 或 `.lst` 的名字猜测**；遇到未登记的分配类调用，按缺失 shim 的
响亮 trap 处理，不默认猜成 malloc。

| API 族 | 来源（`AGE` 证据） | 返回值 / 类型 | 底层分配器 | 对齐 / 清零 | 释放 | 失败语义 |
|---|---|---|---|---|---|---|
| `Heap*`（`HeapCreate` / `HeapDestroy` / `HeapAlloc` / `HeapReAlloc` / `HeapFree` / `HeapSize` / `GetProcessHeap` / `HeapValidate` / `HeapLock` / `HeapUnlock` / `HeapSetInformation` / `HeapQueryInformation` / `GetProcessHeaps`） | 导入；`HeapAlloc` 2 点（`0x4EA55E` `_malloc`、`0x4FA752`）、`HeapFree` `0x4EA478`、`HeapCreate` `0x4FA2DD`、`HeapReAlloc` `0x4EEAA4` [已核·review-r2 §E] | 分配返回 `guest_addr32`；`HeapCreate`/`GetProcessHeap` 返回堆句柄 `win_handle32` | 04 堆池（多堆） | 32 位宿主对齐 **8 B**；`HEAP_ZERO_MEMORY` 清零；`HEAP_NO_SERIALIZE` 可接受但语义上仍线程安全 | `HeapFree` / 堆销毁 | 返回 0（`nullptr`）+ `ERROR_NOT_ENOUGH_MEMORY`；`HEAP_GENERATE_EXCEPTIONS` 是否触发 guest 异常由 10/07/06 定 |
| `Global*`（`GlobalAlloc` / `GlobalFree` / `GlobalReAlloc` / `GlobalSize` / `GlobalLock` / `GlobalUnlock` / `GlobalFlags` / `GlobalHandle`） | 导入；业务直接调用：`GlobalAlloc` **27**、`GlobalFree` **36** [已核·审计 §2.8；review-r2 §E] | `guest_addr32`（GMEM_FIXED / 把 MOVEABLE 当 FIXED）；`GlobalLock` 返回同一地址 | 进程堆（04 的堆池的一个实例） | 8 B；`GMEM_ZEROINIT` 清零；`GMEM_MOVEABLE` **不移动**（见 §3.6） | `GlobalFree` / 进程堆销毁 | 0 + 错误码 |
| `Local*`（`LocalAlloc` / `LocalFree` / `LocalReAlloc` / `LocalSize` / `LocalLock` / `LocalUnlock` / `LocalFlags` / `LocalHandle`） | 导入：`LocalAlloc` **8**、`LocalFree` **1** [已核] | `guest_addr32` | 进程堆 | 8 B；`LMEM_ZEROINIT` | `LocalFree` | 0 + 错误码 |
| `Virtual*`（`VirtualAlloc` / `VirtualFree` / `VirtualProtect` / `VirtualQuery`；`VirtualLock` 可选） | 导入：`VirtualAlloc` **5**、`VirtualFree` **7**、`VirtualProtect` **1** [已核] | `guest_addr32`（保留 / 提交区间） | 04 VA 管理器（**不是**堆） | `VirtualAlloc` 64 KiB 粒度；commit 新页读 0 | `VirtualFree(MEM_DECOMMIT/RELEASE)` | 按 Win32 文档：失败 0 + 87/487 等 |
| `CoTaskMem*`（`CoTaskMemAlloc` / `CoTaskMemRealloc` / `CoTaskMemFree`；`IMalloc` 若出现另行评估） | ole32 导入：`CoTaskMemAlloc` **5**、`CoTaskMemFree` **3** [已核] | `guest_addr32` | 进程堆 | 8 B；不自动清零 | `CoTaskMemFree` | 0 |
| CRT `malloc/calloc/realloc/free`、`operator new/new[]/delete/delete[]` | **guest 静态 CRT 代码**（非导入）；链：`operator new 0x4E7D0D` → `_malloc 0x4EA519` → `HeapAlloc`；`delete`/`_free` → `HeapFree` [已核·review-r2 §E]；**当前 11 的 route = T（不替换 allocator，11 §3.2.1/S16）** | `guest_addr32`（以 guest 代码语义返回） | 经 CRT 自己的 `HeapCreate` 堆（`__heap_init 0x4FA2DD`） | 由 guest CRT / 堆对齐决定；AGE 无显式对齐计算 | guest `free/delete` | guest CRT：`_callnewh` / `BadAlloc_Exception` / `std::bad_alloc`（§2.5） |
| `_aligned_malloc/_aligned_realloc/_aligned_free/_aligned_offset_malloc/_mm_malloc` | AGE **0 调用**；AGERC 只有定义、0 调用 [已核·review-r2 §E]；11 若未来遇到按 **T** 处理 | 若出现：`guest_addr32` | 04 `allocAligned`（或 VA） | 过对齐（power-of-two） | 对应 free | 0 / 错误码；`new` 过对齐由 11 决定 |
| `HeapCreate` / `HeapDestroy` 的堆句柄 | 同上 | `win_handle32`（kind=Heap） | 04 堆池 | — | `HeapDestroy` | `HeapCreate` 失败 0 |

> 三层结构（review-r2 §E.2 的结论，本文采用）：① **Win32 分配 API 是 shim**；② **guest 静态 CRT 分配器是 guest 代码**
> （**当前 11 的 route = T**；04 的 `HeapSet` 仍保留为将来 R helper 的显式接口）；③ **失败语义**
> （`new_handler` → `BadAlloc_Exception` / `std::bad_alloc`）归 11/06。**不要**再为 `malloc/new` 另建一套 guest 分配器。

**为什么 `malloc/new` 不必由生成器特判**：11 的当前 route 是翻译 guest CRT；它发出的就是普通 `HeapAlloc` shim 调用。
若未来把某入口改成 R，替换清单里给出符号名 → 04 分配器 + 11/06 失败语义；当前不把“翻译 vs 替换”列为 04 的待确认
（11 已选 T，review-b S16）。两种情况下 04 都只提供 `HeapSet::alloc/free/realloc`。

### 2.4 模块镜像 / 固定基址的识别

- **本版固定基址、不重定位（RESOLUTIONS A4；01 L2）**：主模块 `AGE.EXE` 固定 **`0x400000`**、AGERC 固定 **`0x10000000`**
  （AGE 无 `.reloc`、无 TLS 目录，`summary.md` §1；旧 AGERC 换基址不应用 `.reloc` 是旧实现缺口，`startup-loading.md` §6）。
  ⇒ 04 只接受这两个 ImageBase 的固定预留；**任何冲突 = 启动期响亮 abort**（报告冲突区间），不换基址、不 fallback。
  `.reloc`/DYNAMIC_BASE 事实保留，但**重定位是未来独立设计**（需同时处理 01 的基址/映射、04 的区域预留、02 函数表基址、
  08 RTTI/vtable 绝对指针、12 pin），不在本版；04 不解析 `.reloc`。
- 模块句柄 = **映射后的镜像基址**：CRT 直接 `push 0x400000` 作为 `hInstance`；`_WinMain` 把它写进 `WNDCLASSEX`；
  AGERC 的 `GetModuleHandleA(NULL)` 要把主模块句柄传给 `GetProcAddress`；AGERC `hInstance` 还要进 `LoadIconA` 读 `.rsrc`
  [已核·startup-loading §1.5.2]。因此真实模块句柄**不能**定义成不可解引用的纯 token；本设计直接选“真实句柄 = 镜像基址”。
- 动态模块：`LoadLibraryA`（21 个调用点，`startup-loading.md`）/ `AGERC.DLL` 装载由 01 负责；04 只提供**固定区域保留**，
  并要求 01 在映射前先向 04 预留 `[base, base+SizeOfImage)`；模块句柄值由 01 给（真实模块 = base；假系统模块走
  §2.2 的独立值域，不是 handle-table 条目）。
- 04 在构建期需要从 01 / PE 得到：`ImageBase`、`SizeOfImage`、节属性（是否可写 / 是否可执行 / 数据 vs 代码）、
  模块身份（主模块 / 动态模块 / 已导出函数）；**不需要也不使用 `.reloc`**。**04 不解析 PE**，也不设计节映射算法。

### 2.5 栈 / TEB / TLS / 堆 / COM 区域的识别

- **栈区**：由 05 向 04 请求（大小 / 保护 / 预提交 / guard），04 只分配 arena 保留区与页状态。**没有固定地址**
  （旧 `GuestLayout::stack_top = 0x00130000` 等只是旧模型）；host SP 在该区域内，取局部地址的低 32 位 = handle
  （要求基址 4 GiB 对齐；见 §3.1 / §3.9）。如果 05/03 回退到“host 栈在 OS 栈 + 显式物化”，04 只提供物化用区域；
  这时 `guestOf(host_ptr)` 对 OS 栈指针必须失败，03 需把物化对象放入 arena（05/03 决定）。
- **TEB / PEB / TLS / FLS 数组 / argv / env**：01/05 请求区域；04 分配、提交、保护；内容初始化归 01/05。
  `fs:` 段基址是 guest 值，指向 guest TEB；不得写 host TEB / host GS 指针。旧 `teb_ea = 0x7FFD0000` 不是继承项。
- **值域窗口**（不是页区）：`win_handle32` 的槽（04 句柄表）、合成 `guest_fn32`（04/01 保留值域、**02 发号**）、
  假系统模块句柄（01/10 分配、04 保留/校验）。它们占 guest 32 位空间、不提交页、无页状态；`reserveRegion` /
  `commit` 必须避开这些值域。`HandleKind` 与模块句柄表分开（模块句柄不是 handle-table 条目，§3.8）。
- **堆**：运行时由分配 API 产生；堆区域由 04 的区域 / 堆管理器分配，**无固定地址 / 无固定容量**。
- **COM / guest 对象**：运行时由 04 堆分配对象与 vtable 内存；10 写 vtable 槽（`guest_fn32`）与 refcount；
  host 对象状态只在宿主侧。对象地址 / vtable 指针 / 槽全部是 guest 32 位值。
- **栈上的 host ABI 帧元数据**（返回地址、保存的寄存器等）也在 arena 内存里，但**不是 guest 可见对象**；
  生成代码只能按有效 C++ 对象访问自己的局部 / 参数；读它们之外是 UB。这是唯一允许 arena 内出现“宿主机器状态”的地方，
  且由 05 的栈机制承担；不把它当作 guest 数据来分类或保护。

### 2.6 需要的元数据（01 / 02 / 10 / 11 提供，04 消费）

- 模块：ImageBase（本版固定 `0x400000` / `0x10000000`）、SizeOfImage、节属性（image 区域 / 代码页标记）、
  主模块 / 动态模块身份、模块句柄值（真实 = base；假系统模块 = 独立值域）。**本版不需要 `.reloc` 信息**。
- 函数：真实函数地址（= 镜像 EA）、合成 `guest_fn32` 的**值域窗口需求**（02 拥有分配算法；04/01 只保留窗口与
  不重叠校验；10 catalog 引用 02 分配的值；01 IAT 取同一值；12 校验唯一性）、函数表查询接口（04 不需要理解 ABI）。
- API：shim 签名表里的参数 / 返回类型类别（`guest_addr32` / `guest_fn32` / `win_handle32` / `module_handle32` /
  `HandleRef` / 整数）；分配类 API 的 §2.3 表；`HEAP_GENERATE_EXCEPTIONS` 等错误路径由 10/07/06 定。
- 区域请求：01 的固定镜像区域 / TEB/PEB / 模块表（以及 `ShimHandleWindow` 的**值域**请求）；05 的栈区 /
  每线程 TEB/TLS / 物化区 / `DynamicStack` 区；10 的 shim 对象 / 值域使用。**没有独立的 stub 页区**。
- 11：11 当前 route = **T**（guest CRT 代码）；04 需要的是其分配失败 / errno / `new_handler` 交接细节与 `HeapCreate`
  的使用方式，不再问“翻译还是替换”（S16）。
- 04 反给它们的元数据：`Arena` base、区域 / 值域句柄、页状态查询、`guestOf` 调试校验、`FaultClassification`。

### 2.7 误判 / 歧义 / 缺失时的处理

| 情形 | 处理 |
|---|---|
| 主模块 / AGERC 的固定 ImageBase 被占用 | 启动 abort，打印冲突区间；**本版不重定位、不 fallback** |
| 函数调用目标不在函数表 / 跳到中段 | 02 abort；04 不参与 |
| 分配 API 未登记 / 未知 shim | shim 缺失 → 响亮 trap（10/01）；不猜 |
| API 把 host 指针返回给 guest | 调试断言 / abort；不得进入 guest |
| `VirtualAlloc(hint)` 与已占区域 / 值域冲突 | 按 Win32 合同返回 0 + 错误（如 487）/ 87；**不是** abort |
| 堆 / VA 空间耗尽 | 返回 0 + `ERROR_NOT_ENOUGH_MEMORY`；不 abort（除非调用方用 `HEAP_GENERATE_EXCEPTIONS` 走了异常路径，那由 07/06） |
| 写代码页 / SMC 尝试 | 默认仅靠页保护（若可实施）→ fault；可选检测 → 响亮 abort；完整 SMC 不支持（§3.3） |
| `guestOf` 收到的指针不在 arena | 生成期 / 运行期诊断 abort（03/05 的物化配置错误） |
| 值域窗口与页区域 / 另一值域重叠 | `reserveRegion` / `reserveValueRange` 拒绝并报告；**不得**把值域当页分配 |
| 句柄值落在地址域 / 地址值当句柄用 | 类型层避免；guest 侧误用按无效句柄 / 无效地址的诊断处理；不静默成功 |

---

## 3. 生成 / 运行期设计

### 3.1 Arena 基址与 4 GiB 预留

**硬要求**：`base` 是 `4 GiB` 对齐的 4 GiB 预留（`base % 2^32 == 0`，且 `base >= 4 GiB`）。原因（方案 §1.3）：
在 arena 栈上取局部 / 参数的地址时，host 指针的低 32 位就是 `guest_addr32`，不需要每个物化点做 `host-base` 减法；
`base + handle` 与 32 位地址运算逐位一致。**没有 4 GiB 对齐就不启动**，不做“低 32 位减法物化”的替代方案
（替代会渗透到每次取址 lowering，且改变栈机制前提）。

**不能硬编码基址**——实测（`stack-arena.md` §0 / §1.3.2，2026-12-17，macOS arm64）：

```text
fixed 0x100000000 FAIL errno=12 (Cannot allocate memory)
fixed 0x200000000 FAIL
fixed 0x300000000 OK got=0x300000000 align4g=yes
fixed 0x400000000 OK got=0x400000000 align4g=yes
```

win64 原型只记录过 `VirtualAlloc((void*)0x100000000, 4GB, MEM_RESERVE, PAGE_NOACCESS)` 成功（`stack-arena.md` §0/
§1.2.5，**本次未复跑**，`[待核]`）；Windows 另有 `VirtualAlloc2` + `MEM_ADDRESS_REQUIREMENTS.Alignment = 4 GiB`
（Win10 1803+）。因此两端都走**候选扫描 + 对齐校验**：

```text
candidates = 4 GiB 对齐的地址（起点来自配置 / 系统空闲区；不写死某一个）
for each hint:
    p = platform_reserve_4GiB(hint)
      - macOS: mmap(hint, 4GiB, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE)
               （必须核对返回地址 == hint 且 4GiB 对齐；不带 MAP_FIXED 以免覆盖已有映射）
      - win:   VirtualAlloc2(requirements.Alignment=4GiB) 优先；
               否则 VirtualAlloc(hint, 4GiB, MEM_RESERVE, PAGE_NOACCESS)
    if p && ((uintptr)p % 4GiB == 0): accept
    else: 释放 / 换下一个候选
若全部失败: 启动 abort，报平台错误码 + 已尝试的候选区间
```

- **不留任何固定基址常量在代码里**；候选表 / 搜索策略是布局配置（诊断日志必须打印最终 `base` 与对齐结果）。
- base 设好之后**只读**（全局语义）；`thread_local` 只放线程上下文，不放 base / 系统表（方案 §1.4）。
- 必须断言 / 运行期检查：`base % 2^32 == 0`、`host(ea)` 不越过 `base+4GiB`。`base_` 用 64 位（`uintptr_t`）保存。

**两端的映射 / 提交 / 保护差异**（04 的数据模型必须吸收）：

| 项 | win x64 | macOS arm64 |
|---|---|---|
| 宿主页 | 系统页（通常 4 KiB，但**不硬编码**：`GetSystemInfo`） | **16 KiB**（`stack-arena.md` §0；`sysconf(_SC_PAGESIZE)`） |
| 4 GiB 预留 | `VirtualAlloc2` 对齐 / 候选 `VirtualAlloc`；固定地址失败规则按文档 | `mmap` `PROT_NONE` + `MAP_NORESERVE`；候选同上；实测 0x300000000+ |
| 提交 / 清页 | `VirtualAlloc(MEM_COMMIT)` 或 `VirtualProtect`（宿主页对齐） | `mprotect`（**必须宿主页对齐**）；`madvise(MADV_DONTNEED)` 可选 |
| 保护 | `VirtualProtect`；宿主页粒度 | `mprotect`；宿主页粒度（16 KiB） |
| 进程内 fault | VEH / SEH（07 / Stage 0） | `SIGSEGV` / `SIGBUS`（guard 页实测 `SIGBUS` 10）+ `sigaltstack`（07 / Stage 0） |
| 栈 | 不假设系统自动增长；TEB `StackBase/StackLimit/DeallocationStack` 见 05 的 W 实验 | 自定义栈**不自动增长**（`stack-arena.md` §1.3.3） |

> **宿主页 > guest 页的后果**：页面状态 / 保护以 guest 4 KiB 页记账；宿主机保护只能按宿主页做。因此“同宿主页内
> 一部分 guest 页已提交、另一部分未提交”时，**Full 的显式检查**仍按 4 KiB 页状态准确拒绝未提交 guest 页；
> **Stage 0 的无检查路径**可能因为宿主页已可读写而不 fault。这是 [已核] 16 KiB 宿主页的结构后果。保护页的精确
> fault 语义在 Full 显式检查下按 4 KiB 页精确；Stage 0 受宿主页粗化限制（见 §3.3 / §5.3；A19）。

### 3.2 地址空间布局 / 值域模型

**布局不照抄旧 `GuestLayout` 的数值**；只定结构与硬约束：

```text
guest 32-bit 地址空间（按 arena 偏移）
┌────────────────────────────────────────────────────────────────────────────┐
│ [0x00000000, 0x00010000)   空页 / null 区：永不提交（PROT_NONE）              │
├────────────────────────────────────────────────────────────────────────────┤
│ [0x00010000, 0x80000000)   用户内存域（唯一可映射区）                          │
│   · 主模块 AGE：固定 0x400000（本版不重定位）                                 │
│   · AGERC / 动态模块：固定 ImageBase（AGERC 0x10000000；本版不重定位）         │
│   · 其余全部由 04 区域分配器按请求分配（有页状态）：                            │
│       堆、VirtualAlloc 区间、栈区、TEB/PEB/TLS、物化区、guest 对象、argv/env    │
│   · 值域窗口（不是页）：合成 guest_fn32 / 假模块句柄；由 reserveValueRange 保留  │
├────────────────────────────────────────────────────────────────────────────┤
│ [0x80000000, 0x100000000)  系统窗口：永不映射（PROT_NONE）                     │
│   · win_handle32（槽+代际；`-1`/`-2` 等固定伪句柄）                          │
│   · 假模块句柄等独立值域（01/10 定；不经 reserveRegion）                        │
└────────────────────────────────────────────────────────────────────────────┘
```

- **用户窗口上限 `0x80000000` 是 [设计] 的策略**（匹配 x86 用户 / 内核划分；真实 32 位 Windows 用户指针通常在此下）。
  因此 `guest_addr32 ≥ 0x80000000` 是合法 32 位值，但**不是**有效数据地址；解引用会落到系统窗口 → fault。
  这同时让 `win_handle32` 与“可解引用的 guest 地址”在数值上不交（类型层之外再加一层结构护栏）。
  *待确认*：当前目标没有证据要求用户态分配在 `0x80000000` 以上；若发现 LARGEADDRESSAWARE / 高地址映射需求，需重新评估
  （`[待核]`，并会牵动句柄窗口）；旧实现把 TEB 等放 `0x7FFD...`、最高到 `0x7FFE...`，与此策略相容。
- **真实模块句柄 / 真实函数地址**与 `guest_addr32` 数值重叠是**设计允许**的：它们本来就是镜像里的 guest EA，
  guest 代码会直接比较 / 存字段 / 进 vtable；但它们作为“可写数据地址”只有镜像区域内的合法访问才成立。
  合成 `guest_fn32` 放在 04/01 保留的**值域窗口**（不是页区、不提交页）；**02 拥有发号算法**，10 catalog 引用 02 的
  值，01 IAT 取同一值，12 校验唯一性（A11）。
- `module_handle32` 的真实值 = 镜像基址；假系统模块的登记值由 01/10 在独立**值域**里维护，不与用户内存区域相交，
  也不占 `HandleTable` 条目（A8）。
- **内部区域摆放策略** [设计]：模块镜像先占 ImageBase（主模块 / AGERC 优先，保留在它们被装载前）；其余系统管理的
  区域由区域分配器从用户域**高地址向下**分配，尽量把中低地址留给 guest 显式 `VirtualAlloc(hint)`；具体上下界是
  配置 / 可调，不写死为“旧堆地址 / 旧栈地址”。*理由*：`VirtualAlloc` 的 hint 成功 / 失败是 guest 可观察的；
  旧 `image.h` 注释记录引擎的 `VirtualAlloc` 随机窗约在 `0x30..0x4D`（`sub_414AC0`），把内部区域放在更高处
  可减少无谓的 hint 冲突；但**不承诺**任何 hint 必定成功（Win32 也不承诺）。
- **区域（reservation）是唯一页分配入口**：堆、VA、栈、TEB、镜像都必须先 `reserveRegion`；
  任何两个页区域不重叠；固定基址请求冲突时返回失败（主模块 / AGERC 固定基址 ⇒ abort；`VirtualAlloc` hint ⇒ 按文档失败）。
  **值域窗口不是 region**：用 `reserveValueRange` / `validateValueRange` 单独登记，不提交页；但有页区域不得与值域重叠。
- **无堆 / 栈固定容量**：堆按需扩区；栈区大小由 05 定；`VirtualAlloc` 大小由 guest 请求；总空间受 4 GiB 约束。
  旧 `heap_size = 0x08000000` / `arena_size = 0x10000000` / `stack_top = 0x00130000` 等数值不是语义。

### 3.3 guest 页状态 / 保护 / 代码页

**页状态表**：每 **guest 4 KiB 页**一个 `uint32_t` 原子字（4 GiB / 4 KiB = 1,048,576 项；4 MiB，定长分配）。
字段建议：`state`（Free / Reserved / Committed）、`prot`（Win32 归一化保护位）、`flags`（Guard / ImageCode / …）、
`regionKind`。区域表（区域基址 / 大小 / 名字 / 所有者）是宿主侧独立结构，供分配、`VirtualQuery`、诊断使用；
**fault 上下文中只能原子读页状态表**，不得拿锁、不得分配（见 §3.5）。页状态由页锁保护写；读可无锁。
页状态表必须允许 `fault` 中无锁读取；旧实现的 `regions_` 是 `std::vector` 追加表（fault 中不安全），**不继承**。

**提交 / 清零**：

- `Arena::commit` 对新提交的 **guest 页**清零（`VirtualAlloc(MEM_COMMIT)` 新页读 0；已提交页再 commit 内容不变）。
  这可以由 `mmap` / `VirtualAlloc` 的零页语义 + 对“同一宿主页内以前已提交的邻页”做选择性清零实现；
  **不能**把整个宿主页清零（会抹掉邻页已提交的数据）。
- `decommit` 只退“被请求区间完整覆盖”的宿主页（16 KiB 宿主上 4 KiB 边缘页保持宿主可读，与旧
  `memory.cpp` 的同一口径）；页状态按 guest 4 KiB 标为未提交；再次 commit 必须清零。跨 4 GiB 的结束地址用
  `uint64_t` 算（旧 `memory.cpp` 已有“最后页用 uint32 回绕”的教训，见 §7）。
- `VirtualAlloc` 的 `MEM_RESERVE` / `MEM_COMMIT` / `MEM_DECOMMIT` / `MEM_RELEASE` 语义与状态机见 §3.7。

**保护**：

- 页状态里的 `prot` 保存归一化后的 Win32 保护位（`PAGE_NOACCESS` / `RO` / `RW` / `X` / `XR` / `XRW` … 以及
  `PAGE_GUARD` 标志）。`VirtualProtect` 更新它并返回旧值；`VirtualQuery` 按 guest 4 KiB 页报告。
- **宿主机保护是粗化的**：一个宿主页内所有 guest 页保护一致时才真正 `mprotect` / `VirtualProtect` 到对应值；
  不一致时宿主页保持 RW（不主动制造假 fault）。**Full 的显式检查按 guest 4 KiB 页状态拒绝**不一致 / 无权访问；
  Stage 0 的无检查路径接受宿主页粗化。这是 [设计] 取舍：**不因为 16 KiB 宿主页而让不属于本次访问的邻页 fault**；
  宁可放宽（UB / 归 07 处理），也不错误终止。
- **guard 页**（尤其是栈底）必须是真正的 `PROT_NONE` / `PAGE_NOACCESS`；跨平台由页状态与宿主保护共同表达。
  guard 内存访问 → 宿主 trap；分类为 `Guard`；Stage 0 终止；全量 07 映射到 guest 异常（07 决定）。
- **代码页 / SMC** [设计]：arena 内的 `IMAGE_CODE` 页只作**数据**（guest 代码已翻译为宿主代码，宿主机不执行 arena 字节）。
  因此：
  - 宿主 **从不**把 arena 映射为可执行；guest 执行只能经函数表（02）。跳到非函数入口 = 02 abort，不产生“执行数据页”的语义。
  - `.text` 等可执行节在 guest 页状态中标为 `Read`（不可写）；若宿主页保护能一致设置就设为只读。
    `VirtualProtect` 允许把 `IMAGE_CODE` 页改为可写（按 API 记账），但 **SMC 不支持**：改写后的字节不会被翻译 / 执行；
    后续仍按原函数执行，这是**显式不支持**。
  - 可选诊断：对 `IMAGE_CODE` 页的写做检测（Full 的显式检查 / 可选的写观察 hook）→ 响亮 abort；“不保证检出”
    是 `[设计]` 的取舍（与方案 §0“不支持 SMC、遇不支持形态 abort”的接口一致，检出率另计）。
  - `VirtualProtect` 请求写代码页【不】直接 abort（目标有 1 处 `VirtualProtect` 调用、不能凭地址猜用途）；
    只有真的写代码页 / 可选检测才报。

**越界 / 权限 / 未提交分类**：见 §3.5；**落在已提交块内部的越界**不属于页状态可判定的范围（不模拟，见 §5.2）。

### 3.4 访存 helper（形状）

生成代码的所有 guest 访存经 04 的 helper；**EA 是 32 位 guest 值**，helper 内部才做 `base + EA`。
`base` 是启动后不可变的全局（生成代码直接引用一个全局 `base`；`thread_local` 不参与）。host 上的全局基址 / helper
函数与生成代码在同一个宿主模块里（内联可被编译器优化，但**不保证**；性能归 03/12 评估）。

```cpp
namespace mem {

using gaddr = std::uint32_t;              // 32-bit; zero-extended when added to base
// base 全局：uint8_t* g_base，4 GiB 对齐，启动后只读
inline std::uint8_t* host(gaddr a) { return g_base + static_cast<std::uint64_t>(a); }

// 04 的站点分类子结构见 §4.3 的 FaultSiteInfo（Site 是它的别名；与 07 的 FaultSiteInfo 同字段，只有一个定义）；
// 03 的 FaultSiteDesc 是完整生成期真源（含 op_kind/state_fields/state_thunk_id 等），04 只取这里用到的字段。
using Site = FaultSiteInfo;

// —— 标量：无 site 重载 = Stage0 的 unchecked 路径；带 Site 重载 = Full 默认检查路径（§3.5 / A19）。
//    host 端用 memcpy 避免 host 对齐 UB（guest 允许未对齐访问）。——
inline std::uint8_t  rd8 (gaddr a) { std::uint8_t  v; std::memcpy(&v, host(a), 1); return v; }
inline std::uint16_t rd16(gaddr a) { std::uint16_t v; std::memcpy(&v, host(a), 2); return v; }
inline std::uint32_t rd32(gaddr a) { std::uint32_t v; std::memcpy(&v, host(a), 4); return v; }
inline std::uint64_t rd64(gaddr a) { std::uint64_t v; std::memcpy(&v, host(a), 8); return v; }
inline void wr8 (gaddr a, std::uint8_t  v) { std::memcpy(host(a), &v, 1); }
inline void wr16(gaddr a, std::uint16_t v) { std::memcpy(host(a), &v, 2); }
inline void wr32(gaddr a, std::uint32_t v) { std::memcpy(host(a), &v, 4); }
inline void wr64(gaddr a, std::uint64_t v) { std::memcpy(host(a), &v, 8); }
// Full 检查重载：rd8(a, site) / rd16(a, site) / ... / wr64(a, v, site)；失败 → 07 的 FaultRecord。
// （实现先查页状态/保护，再读/写；不抛主机异常；具体见 §3.5。）

// —— 16 字节（SSE/MMX / 结构体）不要求对齐；按字节语义 ——
inline void rd128(gaddr a, void* out16)  { std::memcpy(out16, host(a), 16); }
inline void wr128(gaddr a, const void* in16) { std::memcpy(host(a), in16, 16); }
// Full：rd128(a, out, site) / wr128(a, in, site)。

// —— 块操作（A26 canonical）：copy 不重叠（C++ memcpy 语义）；move 可重叠；fill = memset ——
void copy(gaddr dst, gaddr src, std::size_t n);    // n=0 允许；重叠是 UB（与 memcpy 同）
void move(gaddr dst, gaddr src, std::size_t n);    // 允许重叠（x86 rep movs 按方向用专用前后向实现）
void fill(gaddr dst, std::uint8_t v, std::size_t n);
int  compare(gaddr a, gaddr b, std::size_t n);
// Full 检查重载：copy/move/fill(dst, src/v, n, site)；一次范围校验覆盖整块，失败 → FaultRecord。

// —— volatile：8/16/32/64；不省略/不重排，但不保证多字节原子 ——
std::uint8_t  volRd8 (gaddr a); std::uint16_t volRd16(gaddr a);
std::uint32_t volRd32(gaddr a); std::uint64_t volRd64(gaddr a);
void volWr8 (gaddr a, std::uint8_t  v); void volWr16(gaddr a, std::uint16_t v);
void volWr32(gaddr a, std::uint32_t v); void volWr64(gaddr a, std::uint64_t v);

// —— 原子：32/64；x86 locked 语义 → 宿主 seq_cst；返回 old（flags 由 03 算）——
struct CmpXchg32 { std::uint32_t old; bool equal; };
struct CmpXchg64 { std::uint64_t old; bool equal; };
std::uint32_t atomicAdd32 (gaddr a, std::uint32_t v);
std::uint32_t atomicOr32  (gaddr a, std::uint32_t v);
std::uint32_t atomicAnd32 (gaddr a, std::uint32_t v);
std::uint32_t atomicXchg32(gaddr a, std::uint32_t v);
CmpXchg32     atomicCmpXchg32(gaddr a, std::uint32_t expected, std::uint32_t desired);
std::uint64_t atomicAdd64 (gaddr a, std::uint64_t v);
std::uint64_t atomicOr64  (gaddr a, std::uint64_t v);
std::uint64_t atomicAnd64 (gaddr a, std::uint64_t v);
std::uint64_t atomicXchg64(gaddr a, std::uint64_t v);
CmpXchg64     atomicCmpXchg64(gaddr a, std::uint64_t expected, std::uint64_t desired); // 需 8 B 对齐
void          fence(std::memory_order);            // mfence/lfence/sfence 的映射

}  // namespace mem
```

- **Mode / 检查策略（A19 / review-a-post P5）**：检查不是“验证专用开关”。04 直接引用/投影 12 的 `Mode`
  （`Stage0 | Full`）+ `CheckPolicy` 与 07 的 `FaultPolicy`；映射如下（04 的 helper 选择读这个投影，不读独立 `checks`）：

  | 12 `Mode` | 07 `FaultPolicy` | 12 `CheckPolicy`（Auto 解析后） | 04 helper 默认 |
  |---|---|---|---|
  | `Mode::Stage0` | `FaultPolicy::Stage0_Terminate` | `CheckPolicy::Unchecked`（Stage0 可显式覆盖为 `Checked` 作调试/诊断，失败仍 terminate） | unchecked |
  | `Mode::Full` | `FaultPolicy::Full` | `CheckPolicy::Checked` | checked |

  - 若 07 对 `FaultPolicy` 的枚举名有微调，04 只认上表的语义投影（`Stage0_Terminate` / `Full`）；需要 07 在
    `FaultPolicy` 定义处确认这两个枚举值（见 §9.2）。`CheckPolicy::Auto` 由 12 解析，不作为 04 的运行期输入。
  - **Full**：04 的 helper 提供 checked 实现并默认被选中（03 生成带 `Site` 的调用）；每次（或每块）先查 4 KiB 页状态 /
    保护，失败构造 `FaultRecord`（04 填分类子结构）交 07 的 `fault_bridge_raise`/sink；正常路径读/写；宿主 trap
    仅兜底“未过 helper 的意外 trap”。
  - **Stage 0**：03 可生成无 `Site` 的 **unchecked** helper（默认），失败靠宿主 trap → 07 `terminate_guest_fault`/sink；
    也可显式选 `CheckPolicy::Checked`，失败仍 terminate。两种模式都不得在运行期静默换语义。
  - `checks` 不是独立语义开关；12 的 `CheckPolicy` 与 04 的 helper 选择必须与 `Mode`/`FaultPolicy` 同投影。
  - **精确性**：Full 的 checked helper 按 guest 4 KiB 页判断，因此能拒绝“同一 16 KiB 宿主页内未提交的邻页”；
    Stage0 的 unchecked 路径接受宿主页粗化（§3.1 / §3.3）。
- **命名（A26 / review-a N2）**：`mem::rd*/wr*`、`mem::copy/move/fill/compare`、`mem::volRd*/volWr*`、`mem::atomic*` 是
  canonical；03 的 `mem_ld*/mem_st*`、`mem_copy/mem_set` 是别名（最终生成头以 04 名字为准，12 生成公共声明）。
  `_memmove` 必须走 `mem::move`；`_memcpy` 的重叠行为按目标语义单列（默认 `copy` / UB），11/03 不得擅自用 move 冒充；
  `_memset` 走 `mem::fill`（review-b M8 / A26）。
- **地址运算规则**（与 03 的接口）：guest 地址运算是 **32 位无符号回绕**；`lea`、指针加减、`add/sub/es` 结果都按
  `uint32_t` 计算，不把 host `base` 或 host 指针卷进来。只在 `mem::rd*/wr*`（或 `host()`）里转换。
  取局部地址：`std::uint32_t p; mem::guestOf(&local, &p)`；`guestOf` 用 `(uintptr_t)host_ptr - (uintptr_t)base`（基址对齐时 = 低 32 位），
  并在调试模式校验落在 arena 内；**不能**直接 `static_cast<uint32_t>(&local)` 之外再绕过校验使用。
- **host 栈 / 物化**：`&local` 的 host 指针低 32 位 = guest 地址**仅当**局部在 arena 栈里（§3.1 前提）；若 05 走
  OS 栈 fallback，局部必须先物化到 arena 区再经 `guestOf`；跨 `host` 对象（宿主 `std::` / 宿主堆）的地址不得转换。
- **未对齐**：guest 允许未对齐标量访问（x86 语义）；helper 用 `memcpy`，因此宿主 arm64 也不会因未对齐加载而 UB，
  且不会因宿主对齐假设出错。`cmpxchg8b` / 原子操作要求自然对齐（见 §5.2，未对齐原子为 UB）。
- **volatile**：`volatile` 读写必须真的发生、不得被编译器合并 / 消除；helper 对 `volatile` 对象使用 `volatile` 访问或
  等价实现。volatile 不等于原子：多字节 volatile 不保证原子性（与 C++ 一致）。
- **原子**：guest 的 `lock` 前缀 / `xchg`（内存）/ `Interlocked*` 用宿主 `std::atomic_ref<T>`（4 / 8 B，自然对齐；
  需要全部 RMW 真原子，不用普通 load/store 假装）。x86 locked 语义统一取 `seq_cst`（`xadd/cmpxchg/xchg/or/and/inc/dec`
  的 old 值返回给 03 算 flags）；`mfence` / `lfence` / `sfence` 映射到宿主 fence。arena 地址是同一块宿主内存，
  所有 guest 线程都经同一 helper，宿主原子跨线程成立。**不模拟完整 x86 TSO**：没有锁 / 原子的 guest 并发读写属于
  C++ 数据竞争（UB）；**不承诺**能按 x86 顺序规则观察到它们（方案 §1.1 允许，用户 UB 口径）。
- **`rep movs/stos/cmps`**：方向（DF）与重叠语义由 03 用 `mem::move/copy` 的方向特化处理；旧
  `src/aot/guest_copy.h` 的“按方向分块 + 图样填充”可复用（§7）。`rep movs` 的重叠不是 C++ `memcpy` 语义，不能直接
  交给宿主 `memcpy` 处理重叠（UB）。
- **检查入口 / 诊断**：`Arena::classify(ea, access, size)` 与 `classifyHostFault(...)` 是纯查询；`probe` / `valid`
  可用于 shim 的指针参数校验与诊断（10 的边界合同：shim 的错误 guest 指针先校验，不靠 trap 变 guest AV）。
  **没有独立的 `MemCheck` 模式**；检查语义由 `Mode` 决定。
- **fault site**：03 的 `FaultSiteDesc` 是完整生成期表（`guest_instr_ea/op_kind/access/access_size/state_fields/
  state_thunk_id`，07 §2.3.4/§4.1）；04 的 `Site` 只取 helper 需要的精简字段。04 不发明 site id / state thunk；
  没有 site 的 Stage0 调用可把 access/size 直接给分类（site_id=0）。
- **不把 host 指针入 guest 内存**：helper 的 `host()` 只返回给宿主代码；任何 shim / 运行时要用 guest 字符串 / 结构体时，
  必须在 arena 中分配并拷贝（或引用镜像 / guest 原有对象），**不能**把宿主 `std::string::c_str()` 等指针写进 guest 结构。

### 3.5 fault 边界 / 分类 / 与 07 和 Stage 0 的接缝

**分层（A2 / A19）**：

1. **Full：显式检查为主**。03 生成的 checked helper 先查 guest 4 KiB 页状态 / 保护（可精确到页），失败时 04 填
   `FaultClassification`（`FaultAccessClass` / 07 的 `FaultClass` / `FaultOrigin` / `FaultSiteInfo`），由 07 的访问故障工厂（`make_access_fault` 等，
   07 §3.2 伪代码）形成 `FaultRecord`，再经 04 的 `FaultSink` / 07 的入口（`fault_bridge_raise` 等）进入 07 搜索。
   这是正常 C++ 调用上下文，不依赖 signal/VEH 安全转移。
2. **宿主 trap 兜底**：未过 helper 的意外 trap（Stage 0 的 unchecked 路径、宿主编译器/运行时访问、未覆盖指令等）
   由 07 的 VEH/signal 捕获；07 调 04 的 `classifyHostFault()`（纯读页状态，无锁无分配）填 `FaultClassification`
   （`origin = HostTrap`），再由 07 组装 `FaultRecord`。Stage 0 走 trap/terminate。
3. **记录 / 分类**：**07 的 `FaultRecord`（及 `GuestExceptionView`）是运行时唯一记录**。04 不再有自己的 `FaultInfo`
   运行期类型；04 只提供分类子结构（`FaultAccessClass` / 07 的 `FaultClass` / `FaultOrigin` / `FaultSiteInfo`）与页状态。**07 的
   `FaultClass {Guest,Host,StackGuard,Unknown}` 是 07 的高层语义，04 不定义、不复制、不改名**；它和 04 的
   `FaultAccessClass` 同时存在但不同名（P3）。`FaultRecord` 内嵌 04 定义的 `FaultClassification`（其 `site` 类型为
   `FaultSiteInfo`）；区域名字等仅供正常上下文打印（fault 上下文只读页状态里的 `regionKind`）。04 **不构造**
   guest `EXCEPTION_RECORD` / `CONTEXT` / translator。
4. **动作**：Stage 0 = 07 统一 `terminate_guest_fault` / sink + 诊断；Full = 07/06 的搜索、translator、SEH4、C++ catch；
   纯 UB 不保证。04 不决定异常码 / 退出码 / 恢复。

**访问分类（`FaultAccessClass`，属于 04 `FaultClassification.cls`；不是 07 的 `FaultClass`）**：

| 分类 | 条件（guest 页状态 / 地址） | 说明 |
|---|---|---|
| `NullPage` | `ea < 0x10000` | 空页永不提交；null 解引用 |
| `SystemWindow` | `ea >= 0x80000000` | 句柄 / 非地址窗口；被当指针解引用 |
| `NotCommitted` | 页 `state != Committed`（Free / Reserved / 已 decommit） | 包括从未 reserve 与 reserve 未 commit |
| `Guard` | 页 `flags` 的 guard / 栈 guard 区 | 栈溢出等；Stage 0 也终止 |
| `NoAccess` | `PAGE_NOACCESS` / 无权限 | 与 guard 区分仅诊断 / 07 语义需要 |
| `Protection` | 已提交但访问方向 / 大小违反 `prot` | Full checked helper 按 4 KiB 页精确判断；Stage 0 受宿主页粗化 |
| `MisalignedAtomic` | 原子 / 某些 SSE 要求的自然对齐不满足 | UB；诊断用；不要求模拟 |
| `HostOutsideArena` | host fault 地址不在 `[base, base+4 GiB)` | 宿主自身 bug，不是 guest fault（07 用） |
| `Ok` | 有效 | 查询 / probe 用；Full 检查通过 |

**Stage 0 无检查路径的含意**（A19 允许）：未提交页是否触发 fault 取决于宿主页粒度（16 KiB 宿主上同一宿主页里
已提交邻页会让未提交 guest 页也可读）；Stage 0 不保证精确到 4 KiB 页。**Full 的显式检查**按 guest 4 KiB 页状态
精确拒绝。越界到已提交块内部不产生任何 fault（UB，不模拟）。旧 `LIFT_SAFE_MEMORY=1` 的“诊断档”定位不再作为新
检查模型的依据——检查是 Full 的默认语义实现策略，不是诊断开关。

**接口**（04 提供，07 消费；详见 §4.7）：

- `FaultAccessClass Arena::classify(gaddr ea, Access, std::uint8_t size) const`（纯函数、可无锁）。
- `bool Arena::classifyHostFault(uintptr_t host_addr, Access, std::uint8_t size, FaultClassification* out) const`：
  把 host fault 地址转成 guest EA（减 base）并填分类子结构；不在 arena 内返回 false（HostOutsideArena / 宿主 bug）。
- `using FaultSink = void (*)(const FaultRecord&);` 全局一个；**由 07 安装**（Full 指向其 raise 路径，Stage 0 指向
  其 terminate / Stage0 转接）。04 只在 checked helper 失败 / fallback 处调用它；不决定异常 / 恢复。
- `FaultClassification` 只含数值字段（`FaultAccessClass` / 07 的 `FaultClass` / `FaultOrigin` / `FaultSiteInfo`），不含 `std::string` / 堆分配；
  `FaultRecord` 由 07 定义并**内嵌**该子结构（A2/P3）；`FaultSiteInfo` 是两侧共享的唯一字段定义（`Site` 是别名）。
  名字格式化由 07 / 诊断在安全上下文做。
- **Stage 0**：由 07 安装其 Stage 0 sink（`terminate_guest_fault` 或等价）；04 不写死默认退出码，也不继承旧
  `guestFault`/`hostFault` 的 `_Exit(3/4)` 策略。若 07 尚未安装 sink 而 04 必须处理（启动早期 bug），04 只做
  最后防线的零分配诊断 + abort。
- **完整 07**：guest x86 `EXCEPTION_RECORD` / `CONTEXT`、translator、SEH4/C++ catch、每线程 pending fault、安全转移
  ——全部不在 04 内。04 提供“地址 → 页状态 / 分类 + Site 携带”的数据前提；07 负责 `FaultRecord` 构造、搜索、恢复。
- **Stage 0 的接缝**：07 在 guest 执行前安装 `FaultSink`（启动期一次、之后只读；不在运行期切换语义）。sink 的实现
  必须**零分配 / 无锁**且可在 07 的 trap 上下文被调用（若 07 选择）；04 的 checked helper 在正常上下文调用它。

### 3.6 堆 / allocator

**堆池（04 的值语义）**：

- `HeapSet`：多个逻辑堆（处理 `HeapCreate`/`HeapDestroy`/`GetProcessHeap`）；每个堆有自己的块表与区域。**进程堆**
  在启动时建立，供 `Local*` / `Global*` / `CoTaskMem*` 使用；`HeapCreate` 建立额外的堆（CRT 的 `_crtheap` 就是创建的堆，
  见 review-r2 §E：`__heap_init 0x4FA2DD`、`HeapAlloc(0x55E920)`）。是否真的需要多堆是按 Win32 合同实现；
  旧“所有分配器共用一个堆、`HeapCreate` 返回进程堆”是偏差，**不继承**。
- **`HeapHandle` 就是 `HandleTable` 的 `HandleKind::Heap` 条目**（review-a N4）：`HeapCreate` / `GetProcessHeap` 返回值是
  `win_handle32`；payload 是 04 的堆状态（含 destroy）；04 的 `HeapSet` 通过该句柄解析堆，10 **不要**再存一份堆句柄表。
  `HeapSet::create/destroy` 与 handle table 的 add/close 必须成对（创建失败 / 销毁回滚由 04 保证）。
- 块元数据（大小 / 请求大小 / 对齐 / 所属堆 / 状态）**只在宿主侧**（例如 `std::map<gaddr, Block>` / 区间表）。
  guest 内存里**不放块头 / magic**（旧 `GuestHeap` 的 8 B header 是旧选择）：
  - 好处：guest 写越界不能破坏 allocator 元数据；`free` 只需在宿主表里查精确指针；
  - 代价：每次 alloc/free 多一次宿主数据结构操作；诊断（dump）从宿主表出。
- 分配：首次适配（或等价），块不移动；载荷按 **8 B** 对齐（32 位 Win32 堆）；`HEAP_ZERO_MEMORY` / `*_ZEROINIT` 清零。
  分配器自身不抛宿主异常；失败返回 0 / 失败原因（shim 映射错误码）。
- 过对齐：`allocAligned(n, align)` 要求 `align` 是 2 的幂；`align <= 4096` 可在堆里用内部 padding（返回对齐后的
  `guest_addr32`，宿主表记原块）；更大对齐用 04 的 VA 保留区（或限制策略）——具体上限 / 回退由 11/10 需要决定。
  `operator new(size_t, align_val_t)` / 对应 `delete` 若出现在 11 的替换清单里，同样走 `allocAligned`；`_aligned_realloc` /
  `_aligned_offset_malloc` 由 10/11 按需组合（`allocAligned` + copy + free），04 只提供底层原语。
  **当前 AGE 无 `_aligned_*` 调用**（review-r2 §E），所以这是为未来 / AGERC / 动态模块准备的接口，不假设调用存在。
- `realloc`：保留旧内容到 `min(old, new)`，失败不动原块；`free`：精确匹配；野指针 / double free 是 API 误用，
  默认**响亮诊断终止**（不静默成功）；旧 `HeapSize/LocalSize/GlobalSize` 对非法指针的“返回 0 + 错误 87”与 free 的
  响亮失败可按 10 的 API 合同区分。
- 生命周期：块在 `free` / `HeapDestroy` 前一直有效；**不移动**。`GlobalAlloc(GMEM_MOVEABLE)` 按 fixed 处理
  （`GlobalLock` 恒返回同一地址）——这是旧的简化，**本文继续采用**：移动会让 guest 持有的裸指针失效，且没有证据要求
  可移动语义；登记为显式简化而不是 Windows 等价。释放后块可立即复用（旧指针读到新内容 = 悬垂 UB）；诊断可**选择**延迟复用 /
  隔离区，但不进入语义。`HeapDestroy` 后该堆所有块失效；进程堆随进程结束。
- 堆的生命周期与启动顺序：进程堆在启动早期建立；CRT 的 `HeapCreate`（`__heap_init 0x4FA2DD`）之后才分配；04 的堆管理器不依赖
  任何 guest 线程 / shim 已初始化；不要求「主线程先调用一次 malloc」之类的隐式前置。
- 容量：**不设固定堆容量**；堆区域可向区域分配器追加（按需扩区）；总受 4 GiB 与宿主提交限制。旧堆 / surface arena 的
  固定容量（`0x08000000` / `0x10000000`）只是模型，不是前提；新实现不应把“容量满”当作正常路径。
  但分配失败语义必须正确（返回 0 + 错误，不崩）。
- **释放归属 / cross-free** [设计]：`Local*` / `Global*` / `CoTaskMem*` 的 fixed 分配都在**进程堆**上；因此
  `LocalFree` / `GlobalFree` / `CoTaskMemFree` 可释放进程堆上的块，`HeapFree(GetProcessHeap(), p)` 也接受这些块
  （按 `owns` 校验，不按调用过哪个 API 区分）；`HeapCreate` 创建的**独立堆**只接受该堆句柄的 `HeapFree`，
  用错堆句柄 / 跨独立堆释放返回失败并出声。`VirtualAlloc` 区间不属于任何堆，不接受堆 free。
- `HeapSize` / `LocalSize` / `GlobalSize` 的精确返回值（请求大小 vs 实际块大小）由 10 的 API 合同确认；04 内部
  同时保存二者，默认返回**请求大小**（旧实现口径）；如需实际块大小可切换，但不得把它变成验收判据。
- **surface arena / 纹理像素** 在新设计里是另一个**堆实例**（由 10 / 图形对象申请），不是固定 `0x28000000` 区。
  guest 可见的纹理地址仍是 `guest_addr32`；何时释放由对象生命周期（引用计数）决定；04 不定义 D3D 语义。

**Win32 API 语义层**（由 10 暴露、04 提供语义实现）：

| 组 | 需要保持的可观察语义（来自项目文档 / 旧合同，作为输入） |
|---|---|
| `HeapAlloc/HeapReAlloc/HeapFree/HeapSize` | 8 B 对齐；`HEAP_ZERO_MEMORY` 清零；`HeapAlloc(0)` / `HeapReAlloc` 的边界行为按 Win32 文档；`HeapFree` 用创建该堆的句柄；`HeapCreate` 的初始 / 最大字节数；`HeapSetInformation` 可记录但不改变语义 |
| `GlobalAlloc/GlobalFree/GlobalLock/...` | `GMEM_FIXED` / `GMEM_MOVEABLE` 都返回可直接用的 `guest_addr32`；`GMEM_ZEROINIT` 清零；`GlobalLock/Unlock` 恒等；`GlobalFlags` 返回 0（旧偏差 2 保留）；`GlobalSize` |
| `LocalAlloc/...` | 同上（`LMEM_ZEROINIT`） |
| `VirtualAlloc/Free/Protect/Query` | §3.7；`MEM_COMMIT` 新页读 0、已提交页不改；`MEM_COMMIT` 必须已在保留区内（明确地址时）；`VirtualFree(MEM_RELEASE)` 要求基址且 size=0；`VirtualProtect` 返回旧保护；`VirtualQuery` 报告 guest 4 KiB 页状态 |
| `CoTaskMemAlloc/ReAlloc/Free` | 进程堆；不自动清零；`IMalloc` 若出现另行评估（本设计不接受“宿主 COM 分配器直接当 guest 堆”） |
| 失败 / LastError | 分配失败返回 0 + 适当 `LastError`（如 8 / 87 / 487）；`HeapAlloc` 的失败不崩；`VirtualAlloc` 与 hint 冲突按文档 |
| 释放 / 句柄错误 | 无效句柄 / 错误堆句柄 / 错误 free：按 10 的 API 合同返回失败或响亮 trap；**不得**静默成功 |

**CRT `malloc/new`（与 11 的接口）**：

- **当前 11 的 route 是 T（11 §3.2.1 / review-b S16）**：`malloc/calloc/realloc/free` / `new/delete` 是 guest 代码，
  最终走到 `HeapAlloc`/`HeapFree` shim；`_set_new_handler(sub_453A00)` 在 `0x4122D8` 安装（`sub_453A00` 抛
  `BadAlloc_Exception`；无 handler 时 CRT 抛 `std::bad_alloc`，33 个 throw 点）[已核·review-r2 §E]。这些失败语义是
  guest 代码 + 06/11 的异常模型，04 不参与。
- 04 的 `HeapSet::alloc/free/realloc` 作为**未来 R helper / 04 内部堆**的显式接口保留；当前 11 的 T 代码不直接调用它。
  若未来 11 把某入口改为 R：R helper 调用 `HeapSet` 拿 `guest_addr32`，失败后是否调用 guest new handler、抛
  `BadAlloc_Exception` / `std::bad_alloc` 由 11/06 决定。**不要**在 04 里抛 `std::bad_alloc`（宿主 `std::bad_alloc`
  会越过 guest 异常边界，且对象在 host，不应作为 guest 可见异常对象）。
- `_aligned_*`：若 11/10 暴露（11 设默认 T），调用 04 `allocAligned`；对齐、错误码、失败返回 0；不假设当前目标调用它们。

### 3.7 虚拟地址管理（`VirtualAlloc` 系）

04 用一个 **VA 管理器**（与堆分开）管理 guest 的保留 / 提交 / 保护：

- 保留：在用户域找出满足对齐（`VirtualAlloc` 64 KiB 粒度）/ 大小的空闲区间；`lpAddress==NULL` 由管理器选（可按
  `MEM_TOP_DOWN` 偏好）；`lpAddress!=NULL` 必须精确满足（冲突 / 不对齐 / 越界 → 失败 + 文档错误码，不静默搬到别处）。
- 提交：`MEM_COMMIT` 的区间必须落在已保留范围内（明确地址时）；新提交的 guest 页清零；已经提交的页不改内容。
  未保留就 COMMIT 明确地址 → 失败（487）。`lpAddress==NULL` 的 COMMIT 语义按 Win32 文档，若文档允许则新建区间；
  旧实现在“addr==0 + 仅 COMMIT”上作了偏离，**不继承**该偏离。
- 退回 / 释放：`MEM_DECOMMIT` 退到页边界；`MEM_RELEASE` 要求基址、size=0；释放后区间回到空闲；跨区间的释放
  按文档错误处理。
- 保护 / 查询：`VirtualProtect` 在 guest 页状态上生效；`VirtualQuery` 按页状态 / 区域表返回 `MEMORY_BASIC_INFORMATION`
  的 guest 32 位版本。执行权限只是记账（arena 不执行）。
- **地址空间冲突**：任何 `VirtualAlloc` 区间都与模块、栈、堆、TEB、值域窗口、保留区共用地址空间；冲突按文档失败
  （值域窗口不是页，但也不允许 `VirtualAlloc` 覆盖其值域）。内部系统区域的摆放策略见 §3.2（尽量让出中低地址，
  但不承诺 hint 成功）。
- **4 GiB 边界**：所有计算（`base + size`、页号、上界）用 `uint64_t`；最后一页 / 等于 4 GiB 的结束地址不得回绕。
  任何请求越出 4 GiB → 失败。
- **线程安全**：VA 管理器可被多个 guest 线程调用；区间表与页状态由锁 / 原子保护；回调 / 诊断不得持锁。
- **与堆的关系**：`VirtualAlloc` 不走堆；`Heap*` 不走 VA 管理器（除非堆内部向区域分配器要区域）；`Global/Local/CoTaskMem`
  走进程堆。不同 API 块的释放应匹配（见 §3.6 的 cross-free 处理）。

### 3.8 句柄表 / guest 对象 / COM

**句柄值** [设计]：

- `win_handle32` 位于系统窗口；建议 `0x80000000 | (slot << gen_bits) | gen`（低位代际、高位槽号；具体位宽实现定）。
  `0` = NULL；`0xFFFFFFFF` / `0xFFFFFFFE` 等固定伪句柄（`GetCurrentProcess` / `GetCurrentThread` 等）由 shim 特判，
  不占表槽；`INVALID_HANDLE_VALUE` 与 `GetCurrentProcess` 的 `-1` 在 Win32 本来就重叠，按 API 语境区分。
- 关闭后槽位可复用，但**代际变化** ⇒ 过期句柄无效（比旧实现“值单调、永不回收”更适合有生命周期对象；
  也避免 ABA）；槽位耗尽 / 代际耗尽 → 响亮失败（不静默回绕）。句柄值在 04 保留的 `ValueDomain::WinHandle`
  值域内（§3.2 / §4.2）；该值域不是页、不可映射。
- 系统窗口永不映射；因此把 handle 当指针解引用 → guest fault（`SystemWindow`），不会意外读到某个内存。
- **句柄表**：宿主侧表（`kind`、`payload`、`destroy`、引用计数、关闭状态、继承 / 访问位、名字）。接口是
  `add` / `acquire(handle, expect_kind)` / `release(HandleRef)` / `close`；**不提供裸 `get()`**（10 必须用
  `HandleRef`；诊断用 `valid` 快照）。`HandleRef` 带槽 + 代际校验，保证 `close` 与 `use` 并发安全：
  - `acquire` 在表锁内查“句柄值匹配、槽活着、代际一致、kind 期望一致”，把引用计数 +1，返回 `HandleRef`；
  - `close` 把该句柄从查找域移除（代际 / used 变化）并标 closing；若引用计数为 0 立即销毁，否则延后到最后一个
    `release`；`release` 减引用，到 0 且 closing 时销毁；
  - **销毁回调在表锁外调用**（至少不在持有表锁时调用 guest / host 回调）；槽在销毁完成后才可复用；
  - `HandleRef` 是非 guest 的宿主 token；10 保证每个 acquire 恰好一次 release（可用 RAII 包装，但不得拷贝 token）。
- **`HandleKind`**（A8）：保留内核对象种类（File / Event / Mutex / Semaphore / Thread / Heap / GDI…）并增加通用
  **`Other`**；**删除 `Module`**（模块句柄不是 handle-table 条目，见 §2.4 / §3.2）。10 的
  `Find/Window/Menu/RegistryKey` 等通过 `HandleKind::Other` + payload 指向带 `ShimObject::ObjectKind` 的 10 对象
  作为第二层；若 10 选择显式枚举，必须在 04/10 同步冻结（默认采用 `Other + ObjectKind`）。`Other` 条目的 payload
  必须满足 10 的 `ShimObject` 契约（至少能读出 `ObjectKind`）；04 不解释它。
- 具体对象类型 / 生命周期 / 等待语义归 10；04 只提供 `HandleTable`、`HandleRef`、`win_handle32` 值域与
  `ValueDomain::WinHandle` 的保留/校验。
- **线程安全**：表内部锁保护；`close` / `release` 调用 `destroy` 时不得持锁调用 guest 回调（10 负责在安全上下文
  释放）；`HandleRef` 返回的 `entry` 在持有 ref 期间有效；无 ref 的裸 payload 不保证有效期。旧单 token 不继承。
- **模块句柄**：真实模块句柄 = base；假系统模块句柄 = 01/10 维护的独立值域；两者都**不进入** `HandleTable`。
  `HeapHandle` 例外地就是 `HandleTable` 的 `HandleKind::Heap` 条目（§3.6）。

**guest 对象 / COM**：

- 对象与 vtable 在 guest 堆（`guest_addr32`）上分配；宿主侧状态（C++ 对象、容器）只在宿主内存。
- 旧布局（`obj+0` = vtable guest EA、`obj+4` = refcount、vtable 槽 = 函数 EA；`com.h`）只作参考；
  新布局由 10 定义但必须满足：所有 guest 可见字段 32 位、vtable 槽是 `guest_fn32`（真实或合成）、宿主不写 vtable
  的 64 位指针。
- 对象构造 / 分派 / 析构语义归 10；04 提供：
  - 堆分配 / 释放对象与 vtable 块；
  - `HandleTable`（若对象还需要句柄）、`guest_addr32` / `guest_fn32` 类型；
  - 释放时确保 guest 内存回到堆、宿主侧对象只在 refcount 到 0 时释放（由 10 的 onZero 调）。
- **对象地址 / vtable 地址不能放系统窗口**；对象是 guest 可解引用的数据，必须在用户堆内。
- **不把 host COM 指针 / vtable 给 guest**：guest 的 `call [vtable]` 由 10 的 shim 机制解释为对宿主实现的调用；
  guest 内存中的槽必须仍是 32 位 guest_fn32（可以是合成桩）。

### 3.9 模块镜像 / 栈 / TEB 区域的对外接口（与 01 / 05 的分工）

**模块镜像（01 ↔ 04）**：

- 01 在映射前调用 `Arena::reserveRegion({size, align=SectionAlignment, kind=Image, fixed=true, fixedBase=ImageBase})`。
  **本版固定基址（A4）**：主模块必须在 `0x400000`；AGERC 必须在 `0x10000000`；冲突 → **启动 abort**。
  **不重定位、不 fallback**；04 不应用 `.reloc`（本版不用 `.reloc`）。
- 映射后 04 将 `[base, base+SizeOfImage)` 记为 Image 区域、按节的属性给页 `prot`（`.text` 标 `ImageCode`、只读语义）；
  如果 PE 头 / 节超出 / 落在系统窗口则失败。
- 模块句柄由 01 返回（= base）；系统 / 假模块句柄由 01/10 在**独立值域**里维护 / 分配，04 用
  `reserveValueRange`（`ValueDomain::ModuleFake`）保留该值域并校验；它们不是页区域、不是 handle-table 条目。
- 04 提供 `guestOf` 给 01/03 取镜像内静态地址（**镜像内静态地址**可直接用 `base + RVA` 计算，不必 `guestOf`；
  `guestOf` 只用于 host 指针转 guest 值）。

**栈区（05 ↔ 04）**：

- 05 调用 **`Arena::reserveStack(StackRequest{usable_bytes, guard_bytes, align}, &StackRegion)`**（或等价的
  `reserveRegion(Stack)` + `commit(usable)` + `protect(guard, NoAccess)` 组合）；04 返回 `StackRegion`
  （`base` / `guard_base` / `usable_low` / `top` / `usable_bytes` / `guard_bytes` / `host_base` / `host_top`，
  与 05 的 `StackDesc` 对齐；review-a M2 / 05 §3.2/§4.1.1）。可用区**预提交**（不依赖系统自动增长；`stack-arena.md`
  §1.3.3）；guard 页是真正的 NOACCESS。
- 05 负责：选 `size` / guard / 提交策略、host SP 切换、每线程栈、TEB `StackBase/StackLimit/DeallocationStack`
  （win64 的具体字段 / 实验 W2/W9/W10 归 05）、`DynamicStack` 区、栈溢出处理、跨栈异常边界。
- 04 负责：区域不重叠、页状态、guard `PROT_NONE`、宿主页对齐、把栈内存计入区域表（诊断 / `VirtualQuery`）。
  **不**负责 SP / TEB / `__chkstk`；`StackRegion.host_base` 只是宿主指针，不得进入 guest 结构。
- 若 05 实验失败选择“OS 栈 + 显式物化”：04 提供物化区域的分配；`guestOf` 只能接受 arena 内指针；
  03 必须把物化对象放在 arena（05/03 决定），04 不改变这一约束。**没有**固定的旧栈地址。

**TEB / PEB / TLS / argv（01/05 ↔ 04）**：

- 01/05 按需要请求页 / 区域（可固定为某块选址，但值不是旧 `0x7FFD...` 的继承；若 guest 代码需要 `fs:` 自读，
  由 05 的 `fs` 基址 / 03 的 lowering 决定）；04 分配 / 提交 / 保护，内容由 01/05 写。
- 04 **不**写 guest TEB / PEB，也不把 host TEB / GS / TLS 指针混进 guest 结构。TEB 的 guest 布局归 05 / 01。
- 每线程 TLS 数组 / FLS 由 05 与 10（API）设计；04 只提供地址空间与堆（PTD / 线程对象如果需要 guest 内存）。

### 3.10 线程安全

- 04 会被宿主线程（主线程、DirectSound feeder、WinMM 回调）并发访问；**不能**用旧 `GuestToken` 假设。
- 不可变项：arena base、已建立的模块 / 固定区域映射（之后不再移动）；生成代码只读 base。
- 需要同步的状态：区域分配表、页状态表（写）、堆块表、句柄表、VA 区间表、堆 / 映射生命周期。
  - 读页状态 / checked / unchecked 访存：无锁（生成代码热路径）；写由锁串行化；页状态字段用原子读写。
  - 堆 / 句柄 / VA / 值域：各自内部锁（或由 10 提供的统一锁，但 04 的接口不要求外部持锁；避免锁序死锁）。
    `HandleTable::acquire/release/close` 的 refcount 在表锁内维护，destroy 在锁外调用。
  - **不得在持锁时调用 guest 回调 / shim / 可能阻塞的宿主 API**；释放资源、回调等移出锁。
  - 空闲 / 分配 / 释放的锁粒度按性能再定；正确性先保证（真线程）。
- 04 的 `FaultSink` 在 trap 上下文被调用时（07 选择这样转接）：只能做无锁页状态读取与写 stderr；07 负责其内部安全。
  04 的 checked helper 在正常上下文调用它；04 不再提供独立于 07 的默认终止策略（最后防线只做诊断 + abort，见 §3.5）。
- 旧“每次 guest 执行一个 token / 容器只在 token 里访问”**不继承**（`guest_token.h`）；但“共享容器需要互斥”的原则
  仍然成立，由 04 内部锁 / 10 的锁实现。

---

## 4. 数据模型与跨模块接口

> 名称是 [设计] 建议；具体命名空间 / 文件名取决于未来实现目录。核心是不变量与接口形状。

### 4.1 类型与值域

```cpp
namespace lift::mem {

// —— 值类型（宿主侧强类型；guest 内存里仍是 raw uint32_t）——
struct GuestAddr { std::uint32_t v; };       // guest_addr32
struct GuestFn   { std::uint32_t v; };       // guest_fn32（真实 EA 或合成）
struct WinHandle { std::uint32_t v; };       // win_handle32
struct ModuleHandle { std::uint32_t v; };    // module_handle32

// 值域规则（由 Arena::init / 模块 / 句柄表建立并校验）
constexpr std::uint32_t kUserBase   = 0x00010000u;   // null 页以下永不映射（[0,0x10000)）
constexpr std::uint32_t kUserLimit  = 0x80000000u;   // 用户内存域上界
constexpr std::uint32_t kSystemBase = 0x80000000u;   // 句柄 / 非地址窗口下界

}  // namespace
```

- 值域校验只用于**诊断 / 接口防御**（如 shim 收到明显非法的句柄）；不用于决定访存语义。
- `GuestAddr` 允许 0（NULL）；NULL 解引用落到 `NullPage` / fault（不补 0）。
- `GuestFn` 的真实值与 `GuestAddr` 相同（镜像 EA）；合成值由 02 的分配算法在 04/01 保留的值域窗口里发号；
  04 不区分“真实 vs 合成”的语义（函数表归 02）。
- `WinHandle` / `ModuleHandle` 不允许隐式转为 `GuestAddr`；guest 内存边界处的读写使用原始 `uint32_t`。
  真实 `ModuleHandle`（= 镜像 base）与 `GuestAddr` 数值重叠是有意的；假模块句柄在独立值域。

### 4.2 Arena / 区域分配

```cpp
enum class RegionKind : std::uint8_t {
    Null, Image, Heap, Virtual, Stack, StackGuard, Teb, Peb, Tls,
    Materialized, Other
};   // 注意：没有 Stub / ShimHandleWindow；合成 guest_fn32 与假模块句柄是值域（§4.2 的 ValueDomain）

struct ReserveRequest {
    std::uint64_t size = 0;        // 字节；可为 0 仅用于查询时由调用方校验
    std::uint32_t align = 0x1000;  // 2 的幂；模块 = 节对齐 / 页对齐
    RegionKind kind = RegionKind::Other;
    bool fixed = false;            // fixed 时 fixedBase 必须精确可用
    std::uint32_t fixedBase = 0;
    bool preferHigh = true;        // 非 fixed 时的摆放偏好
};

struct Result {
    bool ok = false;
    std::uint32_t error = 0;       // 平台 / 内部错误；对 guest API 由 10 映射到 LastError
};

struct Region {
    std::uint32_t begin = 0, end = 0;   // [begin, end)
    RegionKind kind = RegionKind::Other;
    const char* name = nullptr;          // 诊断；fault 上下文不读
};

// —— 值域：不提交页 / 不做页状态；与页区域共用 32 位空间，但两者互不重叠 ——
enum class ValueDomain : std::uint8_t { WinHandle, ModuleFake, SyntheticFn, Other };
struct ValueRange {
    ValueDomain domain = ValueDomain::Other;
    std::uint32_t begin = 0, end = 0;    // [begin, end)
};

// —— 栈区域（与 05 的 StackDesc 对齐；review-a M2 / A8）——
struct StackRequest {
    std::uint64_t usable_bytes = 0;      // 可用区大小（不含 guard）
    std::uint64_t guard_bytes = 0;       // 底部 NOACCESS guard（≥1 OS 页；05 选默认）
    std::uint32_t align = 0x10000;       // 区域基址对齐
};
struct StackRegion {
    std::uint32_t base = 0;              // region_low（guard 起）
    std::uint32_t guard_base = 0;        // == base；给 05 的 StackDesc 用
    std::uint32_t usable_low = 0;        // base + guard_bytes
    std::uint32_t top = 0;               // base + guard_bytes + usable_bytes
    std::uint64_t usable_bytes = 0;
    std::uint64_t guard_bytes = 0;
    std::uintptr_t host_base = 0;        // = host(base)；仅宿主持有，不入 guest
    std::uintptr_t host_top = 0;         // = host(top)
};
// 与 05 StackDesc 的字段映射（A8 / P4）：region_low = base；usable_low = usable_low（= base + guard_bytes，
// 不是 base）；top = top；host_base = host_base；host_top = host_top。guard 起点是 base/guard_base，
// 可用区起点是 usable_low。

struct ArenaConfig {
    std::uint64_t alignment = 1ull << 32;  // 必须 4 GiB
    std::uint32_t user_base  = 0x00010000u;
    std::uint32_t user_limit = 0x80000000u;
    // 平台候选基址 / 搜索策略由平台层提供；不序列化到 guest 可见结构
};

class Arena {
public:
    // 启动：选 4 GiB 对齐 4 GiB 基址，建立页表 / 区域表 / 值域表；失败返回 false + err
    Result init(const ArenaConfig& cfg, std::string* err);

    std::uintptr_t base() const;
    std::uint8_t*  host(std::uint32_t ea) const;               // base + (uint64_t)ea；不检查
    Result         guestOf(const void* host_ptr, std::uint32_t* out) const;  // 不在 arena 内 ⇒ 失败（不猜 0）
    bool           containsHost(std::uintptr_t host_addr) const;

    // 区域保留（VA 区间，不提交）；不得与任何 ValueRange / 固定模块范围重叠
    Result reserveRegion(const ReserveRequest& req, std::uint32_t* base_out);
    Result releaseRegion(std::uint32_t base);
    const Region* regionOf(std::uint32_t ea) const;            // 诊断 / VirtualQuery（不在 trap 中用）

    // 值域保留 / 校验（A8 / A11 / review-a M12）：不是页；不 commit / 不 protect / 不进 RegionKind。
    // begin==0 时可由 04 在 domain 的合适窗口选址；非 0 时必须精确可用（冲突返回失败）。
    Result reserveValueRange(ValueDomain domain, std::uint32_t begin, std::uint32_t size,
                             ValueRange* out = nullptr);
    bool   validateValueRange(ValueDomain domain, std::uint32_t value) const;

    // 栈区域：保留 + guard(None) + 可用区预提交；返回 05 需要的完整描述
    Result reserveStack(const StackRequest& req, StackRegion* out);
    Result releaseStack(const StackRegion& region);

    // 页操作（guest 4 KiB 页语义；宿主对齐 / 粗化在实现内）；拒绝值域 / 非保留范围
    Result commit(std::uint32_t ea, std::uint64_t len, Prot prot, bool zero_new = true);
    Result decommit(std::uint32_t ea, std::uint64_t len);
    Result protect(std::uint32_t ea, std::uint64_t len, Prot prot, Prot* old_out = nullptr);
    PageInfo page(std::uint32_t ea) const;                     // 无锁读
    FaultAccessClass classify(std::uint32_t ea, Access a, std::uint8_t size) const;
    bool classifyHostFault(std::uintptr_t host_addr, Access a, std::uint8_t size,
                           FaultClassification* out) const;
};
```

- **不变量**：所有已保留 / 已提交 / 已映射页区域都在用户域 `[0x10000,0x80000000)`；`[0x80000000,0x100000000)`
  永不映射页；`[0,0x10000)` 永不映射；任意两个页区域不相交；模块 ImageBase 优先（`0x400000` / `0x10000000`）；
  region 释放后其 guest 页状态回 Free。**页区域与值域窗口也不相交**（值域可落在用户域或系统窗口，但它永不提交页；
  `reserveRegion` / `commit` 必须拒绝与值域重叠）。
- `Arena::init` 必须校验 `base % 2^32 == 0`；失败时不得把 `base` 暴露给别的模块。
- 值域窗口：`WinHandle`（**系统窗口**里的句柄域）、`ModuleFake`（01/10 分配假模块句柄）、`SyntheticFn`（04/01
  保留窗口、02 分配合成 `guest_fn32`）。`reserveValueRange` **不**调用 `reserveRegion`，也不写页状态；它只占
  guest 32 位值域。
  `WinHandle` 必须在系统窗口；`ModuleFake` / `SyntheticFn` 的位置由调用方给出或由 04 选址，二者都不得与页区域 /
  其它值域重叠。`Arena::host(ea)` 对未提交的值域地址仍按公式算（但访问会因页状态 / PROT_NONE fault）；
  不要把值域当地址解引用。

### 4.3 页状态 / 保护

```cpp
enum class PageState : std::uint8_t { Free = 0, Reserved = 1, Committed = 2 };
enum class Prot : std::uint8_t { NoAccess = 0, Read, ReadWrite, Execute, ReadExecute, ReadWriteExecute };
enum class Access : std::uint8_t { Read = 0, Write = 1, Execute = 2 };
// 04 的页 / 访问分类（原 9 值 FaultClass；P3 改名）。不是 07 的 FaultClass（见下）。
enum class FaultAccessClass : std::uint8_t {
    Ok, NullPage, SystemWindow, NotCommitted, Guard, NoAccess, Protection,
    MisalignedAtomic, HostOutsideArena
};

struct PageInfo {
    PageState state;
    Prot prot;
    RegionKind region;
    bool guard;
    bool image_code;
};

// —— FaultRecord 的分类子结构（A2 / P3）——
// FaultOrigin 是 07 的 enum（07 §4.1）：ExplicitCheck / ExplicitLowering / HostTrap / GuestRaise /
// GuestBreakpoint / FpRaise；04 不重定义它（包含 07 的类型头）。FaultRecord / GuestExceptionView 由 07 拥有并定义。
// 07 的 FaultClass {Guest, Host, StackGuard, Unknown} 是 07 自己的高层语义（FaultRecord.fault_class）；
// 04 不定义、不改名，只在 FaultClassification 中用 07 的这个类型作为字段（fault_class）。下面的 FaultAccessClass
// 是另一个类型、另一个字段（FaultClassification.cls）。
struct FaultSiteInfo {                      // 04 定义；07 的 FaultRecord 分类子结构中的 site 与本结构必须同字段（A2/P3）
    std::uint32_t site_id = 0;              // 03 给的站点 id；0 = 未提供（Stage0 / 非生成访问）
    std::uint32_t guest_instr_ea = 0;
    std::uint32_t fault_guest_ea = 0;
    std::uint8_t  access = 0;               // read / write / execute
    std::uint8_t  access_size = 0;          // 访问字节数
    std::uint8_t  region = 0;               // RegionKind 值（uint8_t，与 07 FaultSiteInfo 同字段）
};
using Site = FaultSiteInfo;                 // 只保留一个定义；04 的 helper/Site 与 07 的 FaultSiteInfo 同字段

struct FaultClassification {                // A2/P3 的分类子结构；07 的 FaultRecord 内嵌它
    FaultAccessClass cls{};                 // 04 的 9 值访问分类，见 §3.5 分类表
    FaultClass fault_class{};               // 07 的高层语义（Guest/Host/StackGuard/Unknown）；04 不定义/不改名
    FaultOrigin origin{};                   // 07 的值
    FaultSiteInfo site{};                   // 与 07 的 FaultSiteInfo 同字段（Site 是别名）
};
// 04 不再定义运行期 FaultInfo。07 的 FaultRecord 内嵌 FaultClassification classification；
// 07 的 FaultClass 仍由该字段承载（04 不复制/不改名），另外 ER/CONTEXT/translator 字段仍由 07 拥有。
```

- 页状态表是 4 GiB / 4 KiB 的定长数组（约 4 MiB）；每项用原子字打包 `state/prot/flags/regionKind`；
  07 可以在 trap 上下文安全读取。区域表的完整信息（名字 / 所有者 / 精确范围）**不**在 trap 中读。
- `FaultAccessClass` 的取值与条件见 §3.5；`FaultOrigin` / `FaultClass` / `FaultRecord` 的所有权在 07（A2）；07 的
  `FaultClass` 保留 07 高层语义（P3）。04 的 `classifyHostFault` 填 `FaultClassification`（`cls`、`fault_class`、
  `origin`、`site`）：`Guard → StackGuard`、`HostOutsideArena → Host`、其余 guest 地址 → `Guest`、无法判定 →
  `Unknown`；07 可按自己的 `HostFaultClass` 细化/覆盖 `fault_class`。`FaultRecord` 的
  `code/flags/ER/CONTEXT/translator` 由 07/06 负责。**04 不复制 ER/CONTEXT 字段**，也不定义第二套 `FaultClass`。
- `Prot` 到 Win32 `PAGE_*` 的映射归 10（`VirtualProtect/Query` 的 API 层）；04 只存归一化值。需要保留
  `PAGE_WRITECOPY` / `PAGE_EXECUTE_WRITECOPY` / `PAGE_NOCACHE` 等位时由 10 在 API 层处理（或扩展 `prot` 字段）。
- `VirtualQuery` 的 `MEMORY_BASIC_INFORMATION` 字段（BaseAddress / AllocationBase / AllocationProtect / RegionSize / State /
  Protect / Type）由 04 + 10 的页 / 区域表生成；32 位布局归 10 的 shim。

### 4.4 堆接口

```cpp
using HeapHandle = std::uint32_t;   // 就是 HandleTable 的 HandleKind::Heap 条目（N4 / §3.6）；10 不再另存堆句柄
class HeapSet {
public:
    Result create(std::uint64_t initial_bytes, std::uint64_t max_bytes, HeapHandle* out);
    Result destroy(HeapHandle h);
    Result process_heap(HeapHandle* out) const;

    Result alloc(HeapHandle h, std::uint64_t bytes, std::uint32_t align, bool zero,
                 std::uint32_t* out_guest_ptr);
    Result realloc(HeapHandle h, std::uint32_t ptr, std::uint64_t bytes,
                   std::uint32_t align, std::uint32_t* out);
    Result free(HeapHandle h, std::uint32_t ptr);
    Result size(std::uint32_t ptr, std::uint32_t* out);
    bool   owns(HeapHandle h, std::uint32_t ptr) const;   // 诊断 / 跨 API 释放判定
};
```

- `alloc` 的 `align` 是 2 的幂，最小 8（堆级别）；`zero` = 清零；`bytes==0` 的 API 行为由 10 的 shim 决定（堆内部可分配最小块）。
- 所有地址都是 guest 32 位；`bytes` 超过 32 位可用空间 → 失败，不截断。
- `HeapSet` 内部用 04 的区域分配器拿区域；block 元数据宿主侧。
- `free` 的误用策略由 10 选：响亮诊断或返回失败；**不得**静默成功。`owns` 用于帮助区分“有效堆 / 未知堆”与
  “跨 API 释放”（`LocalFree` / `GlobalFree` 对进程堆块、`HeapFree` 对进程堆块按 §3.6 的规则处理）。

### 4.5 句柄表接口

```cpp
enum class HandleKind : std::uint16_t {
    File, Event, Mutex, Semaphore, Thread, Heap, GdiDc, GdiFont, GdiBitmap,
    GdiFontMem, GdiRegion, Other
};   // 没有 Module；模块句柄不是 handle-table 条目（§2.4/§3.2）。Other 由 10 以 ShimObject::ObjectKind 细分。

struct HandleEntry {
    HandleKind kind{};
    void* payload = nullptr;                    // 宿主对象；不进 guest；Other 时必须指向 10 的 ShimObject
    void (*destroy)(void*) = nullptr;
    std::uint32_t refs = 0;                     // 当前 acquire 的引用数
    std::uint32_t access = 0;
    bool inherit = false;
    bool closing = false;                       // close 后等待最后一个 release
    // 名字 / 诊断字段 / ObjectKind 由 10 维护；不要求 POD
};

// 宿主侧引用 / 租约；不是 guest 可见值；10 必须恰好一次 release（可包 RAII，但不可拷贝伪释放）。
struct HandleRef {
    std::uint32_t handle = 0;                   // 原句柄值（诊断）
    std::uint32_t slot = 0;
    std::uint32_t generation = 0;
    HandleEntry* entry = nullptr;               // 仅宿主；持有 ref 期间有效
};

class HandleTable {
public:
    Result add(HandleKind kind, void* payload, void (*destroy)(void*), std::uint32_t* out_handle);
    Result acquire(std::uint32_t handle, HandleKind expect_kind, HandleRef* out);  // 表锁内 +ref / 代际校验
    void   release(HandleRef ref);             // -ref；closing && refs==0 时锁外 destroy
    bool   close(std::uint32_t handle);        // 移除查找；销毁延后到最后一个 release（无 ref 则立即）
    bool   valid(std::uint32_t handle) const;  // 仅快照 / 诊断；不要据此做 use
    // 命名对象查找 / 文件等派生索引由 10 定义；标准句柄 / 伪句柄验证由 10 维护
};
```

- **close / use 竞态安全（A8 / H9）**：`acquire` 必须与 `close` 在同一表锁下判代际与 used；`close` 先让该句柄从查找域
  消失（代际 / used 变化），再按 `refs` 决定何时 `destroy`。`HandleRef` 持有期间对象不销毁；`release` 是唯一 -ref 入口。
  **`get()` 不再提供**（10 不能拿裸指针跨锁使用）；诊断若需看 payload 只能在不并发销毁的上下文 / 用 `valid`。
- 句柄值不在 `guest_addr32` 用户域（系统窗口，§3.8 / §4.1）；错误窗口 / 代际不符 / kind 不符 ⇒ `acquire` 失败。
- **销毁纪律**：`destroy` 不在表锁内调用（至少不调用 guest 回调）；槽在 destroy 完成后才可复用。`HandleEntry` 以 10 的
  线程约定使用；04 保证表内部同步，不保证 `payload` 线程安全。
- `HandleKind::Other` 的 payload 必须满足 10 的 `ShimObject` 契约（能给出 `ObjectKind`）；`Find/Window/Menu/RegistryKey`
  等不新增到 04 的枚举，而用 `Other + ObjectKind`。`HandleKind::Heap` 的 payload 是 04 的堆状态（`HeapHandle`）。
- 标准句柄 / 伪句柄（`STD_*`、`GetCurrentProcess` 等）由 10 在 API 层特判；04 的表不收录伪句柄。
- 模块句柄不在此表；`HandleKind::Module` 已删除。若 10 需要新增 04 的枚举种类，必须与 04 同步冻结（默认 `Other`）。

### 4.6 访存 helper 接口（03 消费）

- 签名见 §3.4：标量 `rd8/16/32/64`、`wr8/16/32/64`、`rd128/wr128`、块 `copy/move/fill/compare`、
  volatile `volRd8/16/32/64` / `volWr*`、原子
  `atomicAdd32/Or32/And32/Xchg32/CmpXchg32` 与 `atomicAdd64/Or64/And64/Xchg64/CmpXchg64`、`fence`。
- **检查形态由 Mode 选**：`Site` 重载 → Full 的 checked helper（默认）；无 `Site` 重载 → Stage0 的 unchecked helper
  （默认）/ 特殊快路径。映射见 §3.4：`Mode::Stage0 → FaultPolicy::Stage0_Terminate + CheckPolicy::Unchecked`；
  `Mode::Full → FaultPolicy::Full + CheckPolicy::Checked`。`Mode` 由 12 的 `BuildConfig.mode` 投影；`checks` 不再是
  独立验证开关。03 必须让 Full 生成的访存走 checked 重载，Stage0 可走 unchecked；03 不自行实现检查。
- `mem::base` 全局在启动期设置；03 生成的代码只使用 helper 与 `uint32_t` 地址运算，不直接 `reinterpret_cast`
  `guest_addr32` 成 host 指针（除非使用 04 的 `host()`，且该指针不得离开当前语句）。
- `Arena::classify(ea, access, size)` / `classifyHostFault(...)` 是纯查询；`probe` / `valid` 可给 shim 的参数校验与
  诊断使用。没有独立的 `MemCheck` 模式；检查语义由 `Mode` 决定。
- 03 需确认：哪些指令用 helper（大概率全部访存）；`rep` / 字符串 / `lock` / SSE/MMX 用哪一组；Full 的 `Site`
  （`site_id` / `guest_instr_ea` / access / size）如何从 `FaultSiteDesc` 带出；Stage0 是否全走无 site 重载；
  `lea` 与地址运算全部保持 32 位。**待 03 确认**（helper 名字以 04 为准，见 §3.4 / A26）。

### 4.7 fault 接口（07 / Stage 0 消费）

```cpp
// 07 拥有并定义 FaultRecord / GuestExceptionView / FaultSiteDesc / GuestStateSnapshot；
// 04 只定义分类子结构（§4.3）与查询。FaultOrigin 是 07 的 enum。
using FaultSink = void (*)(const FaultRecord&);      // A2：07 安装；可无锁调用（07 选择 trap 转接时）
void setFaultSink(FaultSink sink);                  // 启动期一次；07 安装；之后只读

// 04 提供：
FaultAccessClass Arena::classify(std::uint32_t ea, Access, std::uint8_t size) const;
bool       Arena::classifyHostFault(std::uintptr_t host_addr, Access, std::uint8_t size,
                                    FaultClassification* out) const;  // 填 FaultRecord 的分类子结构
// 07 的访问故障工厂（07 §3.2 伪代码中的 make_access_fault 一类；正式名由 07 冻结）：
// FaultRecord make_access_fault(const FaultClassification&, std::uint32_t fault_guest_ea);
```

- **唯一记录 / 嵌入**：07 的 `FaultRecord`（及 `GuestExceptionView`）是运行时唯一记录（A2）；04 **不**定义运行期
  `FaultInfo`。04 的 `FaultClassification` 是 `FaultRecord` 内的分类子结构（`FaultAccessClass` / 07 的 `FaultClass` /
  `FaultOrigin` / `FaultSiteInfo`）；07 的 `FaultRecord` 显式内嵌该子结构，且其 `FaultSiteInfo` 与本文件 §4.3
  **同字段**（A2/P3）。**07 的 `FaultClass {Guest,Host,StackGuard,Unknown}` 保留为 07 自己的高层语义**（作为
  `FaultClassification.fault_class` 字段），与 04 的 `FaultAccessClass` 不是同一类型（P3）；04 不复制
  `EXCEPTION_RECORD` / `CONTEXT` / `ExceptionInformation[]` / translator 字段。
- **Full 显式路径（A19）**：04 的 checked helper 填 `FaultClassification`，经 07 的访问故障工厂得到 `FaultRecord`，
  调 `FaultSink`（07 安装为 Full raise 路径）或 07 的 `fault_bridge_raise`。这是正常 C++ 调用上下文。
- **Host trap 兜底**：07 捕获宿主 trap → 04 的 `classifyHostFault` 填分类子结构（`origin = HostTrap`）→
  07 组装自己的 `FaultRecord` → 搜索 / terminate。07 在 VEH / signal handler 内不能直接抛 C++ 异常
  （`seh-bridge` §1.6.1 / `cost-fault-bridge` §2.1）；04 不提供“从 trap 恢复”机制；安全转移点归 07。
- **04 不构造** guest `EXCEPTION_RECORD` / `CONTEXT` / `SE_Exception` / translator 状态；不决定硬件异常 code
  （AV / 栈溢出 / 非法指令）；不决定退出码 / 终止策略。04 只提供 fault 是“读 / 写 / 执行、大小、EA、页状态、区域类型”
  的事实与 `Site` 字段。
- **Stage 0**：由 07 安装其 Stage 0 sink（`terminate_guest_fault` 或等价），04 不做自己的终止策略；只要求“能分类 +
  把 `FaultRecord` 交给 07 + 零分配诊断”。Stage0 的 unchecked 路径靠宿主 trap；error 仍由 07 终止。
- **全量 07**：默认显式检查（A19）；宿主 trap 仅兜底未过 helper 的意外。16 KiB 宿主页上的保护 / 部分提交精度问题
  对 Full 的 checked 路径不再成立（4 KiB 页状态）；Stage0 仍受粗化限制。04 不替 07 选 A/B（A19 已定）。

### 4.8 模块 / 栈 / TEB 接口（01 / 05 消费）

```cpp
// 模块（01）——本版固定基址、不重定位（A4）
Result Arena::reserveRegion(ReserveRequest{ .kind=Image, .fixed=true, .fixedBase=0x400000 /*AGE*/ });
Result Arena::reserveRegion(ReserveRequest{ .kind=Image, .fixed=true, .fixedBase=0x10000000 /*AGERC*/ });
// 01 读 PE、映射节；04 不读 PE、不应用 .reloc；冲突 ⇒ 01/04 启动 abort。
// 假系统模块句柄：Result Arena::reserveValueRange(ValueDomain::ModuleFake, begin, size);
//   01/10 在值域内分配槽；04 提供 validateValueRange；不是页区 / 不是 handle-table 条目。

// 合成 guest_fn32（01/02/04/10/12，A11）：
//   Result Arena::reserveValueRange(ValueDomain::SyntheticFn, begin, size);
//   04/01 只保留值域窗口；02 拥有 alloc_synthetic_fn_value/函数表；10 catalog 引用；
//   01 IAT 取同一值；12 校验唯一性。04 不 reserveRegion、不提交这些页。

// 栈（05，M2 / A8）
Result Arena::reserveStack(StackRequest{ .usable_bytes=..., .guard_bytes=..., .align=... }, &StackRegion);
// StackRegion = {base, guard_base, usable_low, top, usable_bytes, guard_bytes, host_base, host_top}
// 05 的 StackDesc 映射：region_low = base；usable_low = usable_low（= base + guard_bytes，**不是 base**）；
// top = top；host_base = host_base；host_top = host_top。guard 起点 base/guard_base；可用起点 usable_low。
// 05 负责 host SP / TEB / 栈切换；04 只分配 / 页状态 / guard。

// TEB / PEB / TLS / argv（01 / 05）
// 由请求方 reserveRegion + commit；内容由请求方初始化；04 只记账 / 保护。
```

- **模块**：04 的 `RegionKind::Image` 区域包含镜像的完整 `SizeOfImage`；页状态标出节属性；`ImageCode` 页用于 §3.3 的
  SMC 诊断。`guest_addr32` 仍由 01/03 通过“模块 base + RVA”直接算；不需要 `guestOf`。**固定基址；冲突 abort；
  本版不重定位**。
- **栈**：04 用 `reserveStack` / `StackRegion` 返回 `base / guard_base / usable_low / top / host_base` 等（与 05 的
  `StackDesc` 对齐）；只要求 guard 真实 `PROT_NONE`、可用区预提交、页状态能分类；`StackBase/StackLimit/DeallocationStack`
  的具体设置与 win64 实验由 05 做（`stack-arena.md` §1.4 W1–W12 的 W2/W9/W10 归 05，W1 的 arena 基址归 04）。
- **TEB/TLS**：04 不定义 guest TEB 字段布局；05 / 01 给出版本（x86 guest 的 `+0x04/+0x08` 与 host x64 TEB 的
  `+0x08/+0x10` 不是一回事——旧 `image.cpp` 的 guest 偏移不能直接抄到 host TEB，见 `stack-arena.md` §1.5）。

### 4.9 模块间责任与依赖表

| 对方 | 04 提供 | 04 需要对方提供 / 确认 |
|---|---|---|
| 01 装载 / 启动 | 4G arena、固定区域保留、页状态、`guestOf`、`reserveValueRange`（模块假句柄 / 合成函数值域） | 固定 ImageBase（0x400000 / 0x10000000）、SizeOfImage、节属性、模块句柄与假模块句柄值域需求、IAT → 分配 API 的绑定、TEB/PEB 区域请求、谁先调 `Arena::init`；**本版不用 `.reloc`** |
| 02 函数 / ABI | `guest_fn32` 类型与值域约束、`SyntheticFn` 值域窗口保留（不提交页）、函数表查询不涉及内存 | 真实函数地址 = 镜像 EA；**02 拥有合成值分配算法**；04/01 只有窗口保留 / 不重叠校验；函数表是否按值域冲突检测；`guest_fn32` 与 `guest_addr32` 是否允许数值重叠（本文允许） |
| 03 指令 / 生成 | helper 形态（checked/unchecked 重载）、地址运算 / 取址规则、原子 / volatile / 方向拷贝、`Site` 精简字段 | 是否全部访存走 helper；Full 走 checked / Stage0 走 unchecked；`lea` 32 位；物化点 / `guestOf`；`lock` / `rep` / SSE/MMX lowering 选哪组 helper；`FaultSiteDesc` → `Site` 的字段；helper 名字按 04 canonical |
| 05 栈 / 线程 / TLS | `StackRegion` / `reserveStack`、TEB/TLS 区域分配、guard、页状态；物化区 | `StackRequest`（usable/guard/align）；host 栈在 arena 或 fallback；每线程栈；TEB 字段与 `fs`；线程创建 / 退出顺序；`GetCurrentThreadStackLimits` 等宿主 API 行为 |
| 06 EH / SEH | 堆内存给 guest 异常对象；`BadAlloc` 分配失败语义（只提供失败结果） | 4G 内存中的异常对象 / C++ EH 模型如何承载；04 不抛宿主异常；`std::bad_alloc` / `BadAlloc_Exception` 的 guest 对象分配与释放 |
| 07 fault 桥 | 页状态 / 区域、`classify` / `classifyHostFault`（填 `FaultClassification`）、`FaultSink(const FaultRecord&)` | 安装 sink 的时机 / 线程安全；`FaultRecord` 内嵌分类子结构的字段布局；访问故障工厂（`make_access_fault`）的正式签名；ER/CONTEXT 构造；安全转移；终止码 / 输出格式；每线程 fault 状态 |
| 10 Win32 shim | 堆 / 句柄 / 对象内存、值域类型、`HeapSet` / `HandleTable`（`acquire/release`）、`Other+ObjectKind` 二层、页 / 区域查询接口 | shim 签名表的 handle 类别；API 具体语义（Heap/Global/Local/Virtual/CoTaskMem）；锁 / 重入 / 回调约定；COM 对象布局 / 分派；std / 伪句柄；LastError；同步对象表；`ObjectKind` 枚举 |
| 11 CRT / STL | 唯一分配器（`HeapSet`）、`allocAligned`、失败结果；CRT 的 `HeapCreate` 堆可真实创建 | 当前 route = T；分配失败 / errno / `new_handler` / `BadAlloc_Exception` / `std::bad_alloc` 交接；`_aligned_*` 支持范围；CRT 栈 / PTD / FLS 分配（不再问“翻译还是替换”） |
| 12 构建 / 验证 | 平台差异、`Mode` 驱动的检查策略（Full checked / Stage0 unchecked）、base / 页状态可观测性 | 构建参数；`Mode` 与 `FaultPolicy` 同步；`checks` 的派生规则（不再独立）；探针 / 诊断输出、存档路径验证编排 |

### 4.10 待其他模块确认（显式清单）

1. **01**：主模块固定 `0x400000` / AGERC 固定 `0x10000000` 的保留顺序与冲突处理（**本版不重定位，不用 `.reloc`**）；
   假系统模块句柄值域（`ValueDomain::ModuleFake`）的窗口需求；KUSER / TEB / 启动区域的请求方；01 的固定范围接口
   按 `reserveRegion(fixed=true)` + `Arena::base()/host()` 落地（review-a N6）；01 的
   `FixedGuestRange::Kind::ShimHandleWindow` 改为 **ValueRange**（`reserveValueRange`），不是页 region（A8 / M12）；
   `reserve_fixed_ranges` 的旧批量接口可保留为 01 侧的循环包装，不是 04 必需 API。
2. **02**：**02 拥有合成 `guest_fn32` 的分配算法 / 函数表**；04/01 只提供 `ValueDomain::SyntheticFn` 保留值域与
   `validateValueRange`、不重叠校验；10 catalog 引用 02 的值；01 IAT 取同一值；12 校验唯一性。真实函数地址 = 镜像 EA；
   04 需要 02 确认值域窗口的规模 / 位置需求（不替 02 发号）。
3. **03**：全部访存是否都走 helper；Full 使用带 `Site` 的 checked 重载、Stage0 无 `Site`；`guestOf` 物化点；`lea` /
   地址运算 32 位；`lock` / `rep` / SSE/MMX 使用哪组 helper（04 名字为 canonical）；`FaultSiteDesc` → `Site` 的字段；
   helper 调用是否传 `Site`；`Memory` 访问是否允许被宿主编译器优化（volatile / 原子）。**不再问 `MemCheck` 开关。**
4. **05**：`StackRequest`（usable/guard/align）与 `StackRegion`（base/guard_base/top/host_base）对齐；host 栈在 arena 的
   最终可行性（win64 W1–W12）；fallback 时物化区需求；TEB/PEB/TLS/argv 区域请求；`fs:[0]` / TEB 改写在何处、
   是否仍需 guest-visible TEB；每线程栈与线程出口；`DynamicStack` 区分配。
5. **06**：`BadAlloc_Exception` / `std::bad_alloc` 对象在 guest 堆的分配 / 释放；异常对象是否要 04 保证对齐 / 寿命；
   分配失败是否通过 06 的异常路径表达。
6. **07**：`FaultSink(const FaultRecord&)` 的安装 / 替换时机与线程安全性；`FaultRecord` 内嵌 04 的
   `FaultClassification`（字段见 §4.3；`FaultSiteInfo` 两侧同字段）；`FaultPolicy` 枚举（`Stage0_Terminate`/`Full`）；
   访问故障工厂（`make_access_fault`）的正式名字 / 签名；`classifyHostFault` 回填的 `FaultOrigin`；Stage 0 终止码 /
   输出格式；`GuestStateSnapshot` / 精确 CONTEXT 归 03/07；保护页 / guard 的精确 fault 需求；每线程 pending fault。
   **Full 默认显式检查 / Stage0 trap 已按 A19 定，不再问 A/B。**
7. **10**：`HandleRef acquire/release` 的调用约定与销毁回调的锁外纪律；`HandleKind` 保留核心枚举 + `Other` +
   `ShimObject::ObjectKind`（Find/Window/Menu/RegistryKey 等）；`Heap*/Global*/Local*/Virtual*/CoTaskMem*` 的完整语义 /
   LastError / `HEAP_GENERATE_EXCEPTIONS`；多线程锁 / 回调 / 重入；COM vtable 布局与 `guest_fn32` 槽；std / 伪句柄值；
   `HeapHandle` 就是 `HandleKind::Heap` 条目（不再另存一份）；模块句柄的 shim 处理；`VirtualQuery` / 32 位结构布局。
8. **11**：11 当前 route = **T**（已选，不再列为 04 待确认）；仍待确认的是分配 API / 对齐 / `_aligned_*` 的失败 / errno
   细节、CRT 自己的 `HeapCreate` 堆与 04 进程堆的分工、`new_handler` 安装 / 清除。
9. **12**：`Arena` 初始化顺序（早于任何 shim / agent 线程）；`Mode`（Stage0/Full）→ `CheckPolicy` 与 07 `FaultPolicy`
   同投影（§3.4 映射：Stage0→Stage0_Terminate+Unchecked；Full→Full+Checked）；`checks` 改为 Mode 派生，不再独立作为
   验证开关；base / 页状态 / 错误日志格式；探针 / 压力测试 / 已知存档路径的编排。
10. **共同**：4 GiB 对齐 base 在两端都必须可用（macOS 已实测；win64 W1 待复跑）；若 win64 的实验发现需要非 4 GiB 对齐
    才能映射，本设计的前提（低 32 位 = handle）需重新评估，而不是局部打补丁。
11. **值域窗口位置**：`SyntheticFn` / `ModuleFake` 的具体窗口位置与大小由 01/02/10 的需求决定；04 只保证不与其他
    值域与页区域重叠，并在启动期拒绝冲突。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期 / 启动期 abort

| 情形 | 层 | 行为 |
|---|---|---|
| 4 GiB 对齐 4 GiB 预留拿不到 | 启动（04） | 打印平台错误与候选，abort / 非 0 退出；不提供“降级到非对齐 base” |
| 主模块 / AGERC 的固定 ImageBase 被占 | 启动（01/04） | 明确报告冲突区间，abort；本版不重定位、不 fallback |
| 模块 / 区域请求越出用户域 / 4 GiB | 启动 / 运行（04） | 返回失败；启动路径 abort |
| 生成代码看到无法物化 / 非 arena 的取址 | 启动 / 运行（03/05） | 诊断 abort；不在运行期猜一个 handle |
| 函数表查不到 / 调用中段 | 02 | abort（不是 04 的职责） |
| 把 host 指针写进 guest 可见结构 | 调试断言 / abort | 类型 & 运行期检查；不得静默 |
| 不支持的 SMC / 写代码页（若检出） | 运行（03/04） | 响亮 abort；没有完整 SMC 支持 |

### 5.2 运行期失败 / trap vs UB

| 情形 | 处理 |
|---|---|
| 堆 / VA 空间不足 | API 失败：返回 0 / 错误码（`VirtualAlloc` 不崩溃）；04 不抛宿主异常 |
| `VirtualAlloc` 显式地址冲突 / 未 reserve 就 commit | 按 Win32 文档失败（如 487 / 87），不是 abort |
| `HeapFree` / `LocalFree` / `GlobalFree` 野指针 / double free | API 误用：响亮诊断 / abort（旧合同；10 可按 API 区分返回失败，但不得静默成功） |
| 无效句柄 / 关闭后句柄 | `HandleTable::acquire` 失败（代际 / kind）；10 的 API 合同返回失败或响亮 trap；不静默当有效；`HandleRef` 保活到 release |
| 未提交 / guard / 无权页被访问 | **Full**：checked helper 显式发现 → `FaultRecord` → 07 搜索 / 异常；**Stage0**：unchecked → 宿主 trap → 07 terminate |
| 越界到已提交块内部 | **不模拟**（UB）；可能静默读写邻块；不保证检出；不因此返回 0 / 截断 |
| 悬垂指针 | UB；不模拟；可能读到已释放 / 被复用块的内容；不保证检出 |
| 非法指针算术（32 位回绕 / 不属于本对象） | 按 32 位回绕保留机器结果；解引用后果按 UB / 页状态；不模拟对象边界 |
| 数据竞争 / 非原子并发 | UB；不模拟；不提供 x86 全 TSO；guest 正确同步用原子 / 锁 / volatile（volatile 不保证原子） |
| 未对齐原子 / 需要自然对齐的指令 | UB；诊断 `MisalignedAtomic`（若检查到）；不承诺与 x86 相同 |
| 读 / 写宿主栈帧元数据 | 不是 guest 可见对象；越界访问是 UB；不保护、不分类 |
| 用 `win_handle32` 当指针 / 用 `GuestAddr` 当句柄 | 值域不相交会落到 `SystemWindow` fault / 无效句柄；诊断；不静默转换 |
| 分配失败后的 `new` / `BadAlloc_Exception` | 11/06：guest 可见异常；04 只返回失败（不抛宿主 `std::bad_alloc`） |

**注意“未提交”与“越界”的区分**：`NotCommitted` 是页状态可判定的（Full 的 checked helper / Stage0 的 host trap）；
`越界` 在已提交块内是不可判定的（C++ UB），本设计不承诺检测。旧 `GuestMemory` 的“未提交即 fault”护栏在 Full 的
显式检查下精确到 4 KiB 页；不通过“把整个 arena 填 0”来掩盖越界。

### 5.3 分阶段

| 能力 | Stage 0（04 必做） | 之后（完整 07 / 06 / 03 协作） |
|---|---|---|
| arena 基址 / 4 GiB 预留 / 页表 / 区域分配 | 做 | 不变 |
| 堆（多堆 / 对齐 / 清零 / realloc / 动态扩区） | 做 | 通过已知路径验证容量 / 行为 |
| Win32 分配 API shim 语义 | 做（10 注册） | 补齐边界 / `HEAP_GENERATE_EXCEPTIONS` 等 |
| `VirtualAlloc/Free/Protect/Query` 状态机 | 做（至少正常路径） | 精确保护 fault / guard / 跨平台精度 |
| helper（标量 / 块 / volatile / 原子 / 方向拷贝） | 做（Stage0 可 unchecked；Full 生成 checked） | Full：默认显式检查（A19）、精确保护 / site 信息；Stage0 仍可 trap |
| fault 分类 / 诊断 / 终止 | 做（宿主 trap 分类；`FaultClassification`；07 sink/terminate） | 全量 07：ExplicitCheck 默认 + trap 兜底；FaultRecord/ER/CONTEXT/translator/SEH4/C++ catch；安全转移 |
| SMC / 写代码页检测 | 可选（页保护 / 诊断） | 显式不支持 / 检出策略（不承诺完整 SMC） |
| 模块 / 栈 / TEB 区域接口 | 做 | 05 的 win64 实验 / fallback 结果接入 |
| 保护页 / guard 语义 | 记录 / 宿主保护 / 终止 | Full 显式检查按 4 KiB 页精确；Stage0 接受宿主页粗化；07 决定 AV / 栈溢出 / SEH 处理 |

**Stage 0 terminate 接缝（A2 / A19）**：04 只提供“分类 + `FaultClassification` + 把 `FaultRecord` 交给 07”；04 **不**
内置 Windows 异常转换 / `_set_se_translator` / C++ throw，也不拥有终止退出码。Stage 0 下 guest 硬件 fault 由 07 的
`FaultSink` / `terminate_guest_fault` terminate；正常 guest C++ `throw` 的语义另由 06/11 负责
（`Command_Exit_Exception` 的 Stage 0 处理是 06 的待决项，不在 04）。sink 的实现必须不需要堆、锁、`std::string`；
04 只做最后防线诊断（启动早期 sink 未装时）。

---

## 6. 验证 / 观测

> 验收仍按用户口径（D6）：无独立 oracle；用存档跑已知测试路径；不做完全一致状态比较。下面列的是 04 需要的不变量探针 /
> 诊断读数；它们是**改动本模块时的回归工具**，不是每轮全量门禁（`AGENTS.md` §18）。

### 6.1 不变量 / 探针矩阵

| 项 | 探针 / 方法 | 通过判据 | 平台 / 状态 |
|---|---|---|---|
| 4 GiB 对齐 base | 启动探针打印 base；`base % 2^32 == 0`；`base != 0`；`base` 在 64 位可表示；候选失败后重试 | base 存在且对齐；候选失败有日志；全部失败时 abort | macOS **已实测** 0x300000000/0x400000000 可用；win64 **W1 待复跑** |
| `base+handle` 低 32 位 = handle | 在 arena 栈上取局部地址，检查 `low32(&local) == guestOf(&local)`（`guestOf` 成功且在 arena）；`guestOf` 校验在 arena | 相等；不在 arena 时失败 | 依赖 05 的栈；macOS 同栈子集 30 checks/0 fail（`stack-arena`） |
| 页状态 / 提交 / 清零 | 提交、读 0、写值、再提交保内容、decommit、再 commit 清零；4 GiB 末页边界；16 KiB 宿主上相邻 guest 页 | guest 4 KiB 页状态与 Full checked helper 一致；边界不回绕；新页读 0 | 两端；macOS 16 KiB 实测页粒度 |
| 保护 / guard | 提交后设 RO/NOACCESS/GUARD；Full checked helper / Stage0 trap 分类；栈 guard 访问 | 分类 `Protection` / `NoAccess` / `Guard`；Full 按 4 KiB 页精确；Stage0 接受粗化（不误杀邻页） | macOS guard 实测 SIGBUS；win64 待测 |
| 区域 / 值域分配 | 重复 reserve / fixed 冲突 / 释放 / 与模块 / VA / 值域重叠；`reserveValueRange` / `validateValueRange` | 不重叠；冲突返回失败；释放后可复用；模块优先；值域不提交页 | 两端 |
| 堆 | alloc/free/realloc、0 字节、对齐 8/64 KiB、清零、失败、多堆、`HeapDestroy`、多线程并发 | 语义表；失败不崩；无宿主崩溃；重复释放响亮 | 两端 |
| `VirtualAlloc` | reserve/commit/decommit/release、显式 hint 冲突、未 reserve commit、`VirtualProtect` 旧值、`VirtualQuery`、跨 4 GiB | 按文档返回 / 错误码；新页 0；已提交内容不变 | 两端 |
| 句柄 | 分配 / `acquire` / `release` / `close` 并发竞态 / 代际 / 复用 / 伪句柄 / 错误窗口 / 与 guest 地址不交 / `Other+ObjectKind` | 过期句柄 acquire 失败；close 后可延后销毁；`destroy` 不在锁内；`win_handle32` 不在用户域；模块句柄不是表项 | 两端 |
| 分配 API 识别 | 构建期 API 表与 IAT；`HeapAlloc` / `Global*` / `CoTaskMem*` / `Virtual*` 路径；`malloc/new` 链 | 实际调用落到 04；无 host 指针入 guest；无第二分配器 | 两端；当前 11 = T |
| 模块镜像 / 固定基址 | 主模块 0x400000；AGERC 0x10000000；冲突（本版不重定位）；模块句柄 = base；资源 API 可读 `.rsrc` | 镜像在 ImageBase；冲突响亮失败；句柄值可用于资源 API | 两端；AGERC 资源路径按 10 的 shim |
| fault 分类 | 注入空指针 / 未提交 / guard / 系统窗口 / 未对齐原子；Full checked helper 与 Stage0 trap 对比；`FaultClassification` 字段 | 分类正确；诊断 / `FaultRecord` 含 EA / 访问 / 大小 / 区域 / Site；Stage 0 安全终止 | 两端；macOS SIGBUS/SIGSEGV 待接；win64 VEH 待接 |
| 无 host 指针泄漏 | 调试扫描 guest 可见结构 / 分配返回值；断言 | 所有 guest 可见 32 位值来自地址域 / 句柄域；无 host 指针 | 两端 |

### 6.2 已知路径验证（存档 / 已知测试路径）

- 用已有的已知测试路径跑存档（D6）：重点观察 TITLE / FIELD / 播片 / 退出链上的分配与 `VirtualAlloc` 行为；
  通过判据是“无新分配失败 / 无新 fault / 路径完成”，**不是**地址数值逐位一致。地址值不比较（不是 guest 语义）。
- 观测项（可写入日志 / 诊断，不手写成“状态表”）：
  - `[arena] base=0x… size=4G align=yes host_page=…`（启动一次）；
  - 区域 / 值域分配 / 释放（模块 / 栈 / 堆 / VA / TEB / 值域）摘要；泄漏检查（退出时未释放块 / 区域，仅诊断）；
  - 堆 / VA / 句柄计数与高水位（诊断；不是验收判据）；
  - fault 行（EA / access / size / class / origin / regionKind / site（若提供））；
  - 全部错误路径（分配失败 / 无效句柄 / 非法释放）都必须有明确日志。
- 地址 / 容量读数的记录与日期 / 平台 / 构建类型随文档（不进 test 断言）；**不**把“旧 128 MiB / 固定 0x00800000”当基准。

### 6.3 平台实验 / 需补读数

- **win64**：W1（4G 对齐 arena；`VirtualAlloc2` / 候选）、宿主页大小（**不写死 4 KiB**）、`VirtualProtect` /
  `VirtualQuery` 行为、VEH 分类；W2 等栈实验归 05。**本机只有 macOS arm64，未做 win64 / macOS x64（Rosetta）**。
- **macOS arm64**：已实测（`stack-arena`）：候选地址、4G 对齐、guard SIGBUS、无自动增长、16 KiB 页。
- **Rosetta / x64 macOS**：本设计不依赖；若将来支持需重测宿主页 / signal / 地址。
- **12 的验证**：已知路径的通过 / 失败记录；任何 SMC / 保护异常 / 保护页命中要单独标出来，别混进“正常路径绿”。

---

## 7. 复用评估（`apps/emulator-lift` 与现有文档）

> 按 D10：可参考 / 复制，但每条复用按新方案重新论证；旧实现只是素材。下面“复用”= 逻辑 / 代码可改造复用；
> “重写”= 旧假设与新方案冲突，不能直接搬。

### 7.1 候选文件 / 符号

| 旧文件 / 符号 | 结论 | 理由 / 改造点 |
|---|---|---|
| `src/core/memory.h/.cpp`：`GuestMemory`、`VaRangeTable`、`hostPageSize()`、`commitPages`、`platformReserve/Commit/Decommit`、`inGuestSpace`、`dumpRegions` | **复用逻辑，重写接口** | 复用 4 GiB 预留 + 按页提交 / 按宿主页对齐 / 页位图 / 区域诊断的思路，以及“宿主页大小系统取、不硬编码”的教训（16 KiB 踩坑）。重写：基址必须 **4 GiB 对齐**（旧 `reserve()` 用未指定 `mmap` / `VirtualAlloc` 地址，不保证）；不得沿用旧固定 `g_memory` / `X86` 绑定；页表需有 state/prot/flag/regionKind、可无锁读（旧图 + 追加式 vector 只够提交 / 诊断）；去掉 `LIFT_SAFE_MEMORY` 作为语义前提，改成 **Mode 驱动**（Full 默认显式检查 / Stage0 可 trap）；`guestFault`/`hostFault` 的 `_Exit(3/4)` 策略与 fault hook 不搬（归 07/Stage 0）；`VaRangeTable` 的单 bump 窗重写为区域分配器 / VA 管理器。`FaultDump` / `LIFT_WATCH` 可作可选诊断素材，不改语义。 |
| `src/core/heap.h/.cpp`：`GuestHeap`（first-fit、合并、`free_offsets_`、`pending_merge_`、`firstFitScans` 等） | **复用算法，重写存储 / 锁 / 生命周期** | 复用首次适配 + 合并的算法与“元数据宿主侧”的方向；重写：去掉 guest 内存里的 8 B header / `kMagic`（元数据全宿主侧）；支持多堆、向区域分配器动态扩区、过对齐；去 `guestToken().check`（旧单 token 不成立），换内部锁；`realloc` / 零 / 失败 / 释放语义按 04 接口；旧固定 `GuestLayout` 容量 / 地址不再用。`firstFitScans` 等可观测计数可保留为诊断，不参与语义。 |
| `src/core/handles.h/.cpp`：`HandleTable`、`HandleEntry`、`payload_refs_`、`releasePayload`、`HandleKind`、标准句柄三元组 | **复用结构与生命周期思路，重写值域 / 同步** | 复用 `payload` + `destroy` + 引用计数 / 最后的 close 才销毁 / 无效句柄响亮失败 / 标准句柄槽思想；重写：句柄值移入**系统窗口**（不得与 guest 地址混），槽 + 代际；表必须线程安全（旧 `guestToken` 不继承）；裸 `get` 改为 `acquire/release` 租约（A8）；`kind` 与对象种类归 10 决定（`Other+ObjectKind`）；`stdHandle` 数值不再当语义。 |
| `src/core/com.h/.cpp`：`ComRegistry`、guest 对象布局 `[vtable,refcount]`、vtable 槽 = 桩 EA、`release` / `onZero` / `releasePayload` | **复用“对象在 guest 堆上、vtable 槽是 guest 值、按 refcount 释放”的模型** | 具体注册 / 分派 / 反射归 10 的新 shim 层；重写：合成函数句柄窗口 / 值域；对象分配改 04 新堆；去 `X86` / 旧 `ShimRegistry` 依赖；线程安全；对象 / vtable 布局由 10 定，但必须 32 位、无 host 指针。旧 `obj+0/+4` 的参考价值保留。 |
| `src/win32-shim/kernel32_mem.cpp`：`Heap*/Global*/Local*/Virtual*/CoTaskMem` 语义、错误码 / 零标志 / 偏差说明、`VaRangeTable` 维护、`checkFreePtr` | **复制 API 语义表，重写实现** | 复用：`HEAP_ZERO_MEMORY` / `*_ZEROINIT`、8 B / 64 KiB 对齐、失败 0 + 错误码、`VirtualFree(MEM_RELEASE)` 任意顺序（真实 Windows 行为）、`VirtualAlloc(hint)` 需已 reserve、新页清零 / 已提交页不改、`VirtualQuery` 等合同；以及“不要两个分配器各管一半”的正确性诉求（新设计用多堆 + 进程堆 cross-free 规则实现）。重写：去“唯一 guest 堆 / `HeapCreate` 返回进程堆 / `GlobalAlloc` MOVEABLE 固定 / bump 窗 `kVaBase=0x20000000` / `kVaEnd=GuestLayout::arena_base` / `VirtualProtect` 不记账 / 不真正保护”的实现；换 04 的 `HeapSet` / VA 管理器 / `Arena` / 新 `HandleTable`；`cpu.heap` / `cpu.mem` 的旧 `X86` 耦合去掉；线程安全由 04/10 设计。 |
| `src/win32-shim/kernel32_bootstrap.cpp` 中 `shimCoTaskMemAlloc/Free`、`CoInitialize` 等 | **复制薄包装** | 改为调用 04 进程堆；`CoTaskMemAlloc/Realloc/Free` 的失败 / 清零语义按 §3.6；不保留旧堆指针耦合。 |
| `src/core/image.h/.cpp`：`PeImage`、`mapPeImageAt`、`GuestLayout`、`setupProcessStructures` | **复用 PE 解析 / 节映射逻辑；`GuestLayout` 明确不继承** | `PeImage` / `mapPeImageAt` 的校验（先全量验证再写）、节属性、镜像映射思路可复用；但固定 `GuestLayout` 的所有字段（`0x00800000` 堆、`0x28000000` arena、`0x00130000` 栈、`0x7FFD0000` TEB、`0x7FFE1000` 桩页、`0x40000000` AGERC fallback 等）只是旧模型，**不继承**；映射改为先向 04 `reserveRegion(fixedBase=ImageBase)`；**本版固定基址、不重定位，不走旧 fallback**；`setupProcessStructures` 的 TEB/PEB 内容归 01/05。 |
| `src/core/guest_token.h` | **不继承** | 旧“任一时刻最多一个宿主线程持有 token / 容器只在 token 里访问”的串行化与真线程（D4）矛盾；04 的堆 / 句柄 / 页表 / VA 用内部锁 / 原子。可保留“共享容器需要互斥、诊断计数”的思想，但不是具体机制；不得让 04 依赖 token。 |
| `src/aot/guest_copy.h`：`copyForwardBytes` / `copyBackwardBytes` / `fillPatternBytes` | **复用** | 方向感知拷贝 / 图样填充（`rep movs/stos`）的等价性论证与实现思路；改为 04 的 `mem::move/fill` 实现，并接受 Full checked / Stage0 unchecked 重载；不改变 guest `rep` 语义。 |
| `src/core/guest_call.h` / `seh.h/.cpp` / `x86.h` 的 guest 栈 / SEH 状态机 | **不继承（不用于新执行模型）** | 新方案的函数调用是 host ABI、异常是 host EH；旧续延哨兵 / `GuestCallStack` / `Seh` 沿 `fs:[0]` 派发 / guest ESP/EBP 状态都不是新方案；04 不依赖它们。旧代码只可作 Windows 语义 / 布局调研素材。 |
| `docs/03-emulator/address-space.md` | **原则参考，不是实现** | “越界 / 未写 / misaligned 的分类、UB 不模拟、地址值不是 guest 语义、固定地址是模型选择”与本文一致；但它是 TS 脚本引擎的地址空间模型，不提供本 C++ 运行时的实现。`docs/03-emulator/contracts-win32.md` 的 L1-MEM 合同、`external-docs.md` 的偏差表可作 10/04 的输入清单。 |
| `docs/03-emulator/design-notes.md` / `guest-fault-report.md` 等 | **仅作背景 / 缺陷史** | 旧“一个堆 / 固定 arena / `VirtualProtect` 不改保护 / `safe memory`”的取舍不可作新前提；其中的缺陷（`uint32` 末页回绕、`VirtualAlloc` 重叠 / 别名、16 KiB 宿主页踩坑）是新实现要显式避免的坑。 |

### 7.2 **不继承的旧假设**（清单）

1. **旧 `GuestLayout` 的布局数值**（堆、arena、栈、TEB/PEB/TLS、argv、桩页、AGERC fallback、feeder/winmm 栈等）
   都是模型选择，不是 Win32 语义；新布局由区域分配器 / 请求方决定。旧 `GuestLayout` 的字段值不得进入回归判据或
   生成代码。（主模块 ImageBase / PE 节信息来自 PE 头，不是 `GuestLayout` 的布局选择。）
2. **旧 `GuestMemory::reserve()` 的基址**：`mmap(nullptr,…)` / `VirtualAlloc(nullptr,…)` 不保证 4 GiB 对齐；
   新实现必须强制 **4 GiB 对齐**，否则取址低 32 位 = handle 不成立。旧 `base_` 直接加 `ea` 的写法在新实现里保留，
   但 `base_` 的**必须对齐**前提是新加的。
3. **旧 `g_memory` / `X86` / 解释器中心的状态耦合**：新 arena 是宿主运行时的全局设施，不属于某个 guest 寄存器上下文；
   所有线程共享 base，线程上下文 `thread_local`。不得把 `cpu.mem` 当唯一入口。
4. **旧“一个 guest 堆、`HeapCreate` 返回同一个堆、free 跨 API 全通”**：新实现按 §3.6 区分多堆 / 进程堆 / VA；
   cross-API free 规则按 Windows 语义与 10 合同，不再以“一个堆”为默认理由。
5. **旧 `VirtualAlloc` 的 bump 窗（`0x20000000..arena_base`）+ 固定 arena（`0x28000000`）**：新实现用 VA 管理器；
   `VirtualAlloc` 不与堆 / arena 固定区抢地址；任意顺序 `MEM_RELEASE`、64 KiB 对齐、新页清零、已提交内容保留等
   语义按文档。旧“单个 bump 块容量不足”是旧实现限制，不是新设计前提。
6. **旧 `VirtualProtect` 不真正改保护**：新实现在页状态里记账并尽量以宿主页粒度施加；Full 的显式检查按 4 KiB
   页状态精确拒绝，保护异常 / `PAGE_GUARD` 的语义交 07。不能依赖旧“永远 RW”的观测。
7. **旧 `guestFault` → `_Exit(3)` / `hostFault` → `_Exit(4)`**：这是旧诊断策略；新实现有 `FaultSink`、Stage 0 与完整 07 的分层。
   旧退出码 / 文本不是新语义。
8. **旧 `guest_token` 的全局串行化**：真线程下不成立；04 用内部锁 / 原子。旧 `g_access` 是每线程的诊断意图，不得
   当成当前 fault 的判定依据（旧 0xC0000005 归因 bug 的教训）。
9. **旧 `Regions` 的追加式 `std::vector` 作为 fault 查询源**：fault 上下文不能读可能重新分配的宿主容器；
   新实现用定长原子页状态 + 安全上下文区域表。
10. **旧句柄值域 / 伪句柄编号**（`0x100 + 4n` 内核句柄、`0x7F000000+index*0x10000` fake 模块、`0x0C/0x10/0x14` 标准句柄等）：
    新设计把 `win_handle32` / 假模块句柄放进不与用户内存相交的窗口；具体数值由 01/10/04 的登记表决定；旧值不是语义。
11. **旧 AGERC“换基址但不应用 `.reloc`”**：不得继承；**本版固定基址、不重定位（A4）**：AGE `0x400000` /
    AGERC `0x10000000`，冲突即启动 abort。重定位是未来独立设计（需同时改 01/04/02/08/12，见 RESOLUTIONS A4）。
12. **旧“模块句柄 = 纯 token / 只需 GetProcAddress”**：AGERC 的 `hInstance` 还要进资源 API；真实模块句柄必须映射回
    镜像（= base）。假系统模块句柄可以由 10 维护，但不能破坏主模块 / AGERC 的可读镜像 / 资源路径。
13. **旧 `HeapAlloc` 8 B 对齐之外的对齐假设**：没有 `_aligned_*` 调用证据，不得假设 16 B；SSE / 过对齐需求通过
    `allocAligned` 显式提供并验证。
14. **旧 `GlobalAlloc(GMEM_MOVEABLE)` / `LocalLock` 的“移动 / 锁定”语义**：本设计把它当 fixed；这是显式简化，
    不得反过来要求 guest 依赖移动。
15. **旧 `VirtualAlloc` 地址窗口 / 堆容量 / arena 容量作为“必须装得下”的上限**：新设计动态扩区；容量不足是正常失败，
    不是越界 / 静默覆盖。因此旧 128/256 MiB 读数、旧 `resource-exhausted` 的语义不作为新判据。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 风险 / 未决（按优先级）

1. **win64 的 4 GiB 对齐 4 GiB 预留尚未复跑**（W1；`stack-arena.md` §0 只记录旧原型成功、本次未跑）；macOS 已实测
   `0x300000000` / `0x400000000` 可用。**这是本模块的 P0 去风险项**：拿不到对齐 base 就没有低 32 位 = handle 的前提。
   若两端都无法拿 4 GiB 对齐，需要重新评估方案前提（不是局部 fallback）。
2. **16 KiB 宿主页 vs 4 KiB guest 页**：**Full 默认显式检查**（A19）按 4 KiB 页状态精确拒绝未提交 / 无权邻页，
   但仍要付每访问检查成本（03/12 性能评估）；**Stage 0** 可 unchecked，接受宿主页粗化（§3.3 / §5）。这不再是
   “A/B 二选一”的未决项；需要验证 Full 检查与 07 的 `FaultRecord` 对齐。
3. **host 栈在 arena**：05 的 win64 W1–W12 未做；若失败 fallback 到 OS 栈 + 物化，`guestOf` 只能用 arena 物化区，
   03/05 必须配合；04 的接口不承诺低 32 位 = handle 对 OS 栈成立。审计 §3.1 的方向优先保留。
4. **值域策略（用户域 < 0x80000000、句柄 / 假模块句柄系统窗口）**：基于 x86 一般用户态模型，目标没有证据要求高地址
   用户分配；若某个 guest 代码假设低句柄 / 高地址映射，可能暴露。句柄是 opaque 的，但任何“按数值处理句柄 / 模块句柄”
   的 guest 用法都需要实测；已知句柄用法（CRT `hInstance=0x400000`、事件 / 线程 / 文件句柄）要跑已知路径确认。
5. **`VirtualAlloc` hint 与内部系统区域冲突**：内部区域从高地址下分配只是策略；hint 成功 / 失败是 guest 可见的。
   需要针对已知存档路径记录 hint 分布 / 失败情况；必要时调布局偏好；**不**对某个 EA 加特判。
6. **SMC / 写代码页**：默认不支持且不保证检出；若目标代码真的修改 `IMAGE_CODE` 页并期望新代码，会出现“仍执行旧翻译”
   的静默偏差。需要检查已知路径是否发生；可选诊断 / 页保护能检出部分写入，但不构成完整 SMC。
7. **堆 / 句柄的多线程正确性**：真线程必须共享堆 / 句柄表；旧单 token 不成立。锁粒度 / 死锁 / 释放回调不能在锁内调 guest
   是主要实现风险；压力探针必要。
8. **分配 API 语义边界**：`HeapAlloc(0)`、`HeapReAlloc` 失败 / 旧块、`GlobalSize` / 实际 vs 请求大小、`HEAP_GENERATE_EXCEPTIONS`、
   `VirtualAlloc` 的各种 flag 组合。需要按 10 的 API 合同逐条确认；不要用“旧实现如此”做判据。
9. **固定镜像基址（本版不重定位）**：主模块 0x400000 / AGERC 0x10000000 必须保留；若 04 的区域分配器 / 01 的启动
   顺序交错，可能误占；需要启动顺序的明确合同（01 先 reserve 模块区域，再建堆 / 栈 / 其他）。
10. **句柄代际 / 槽耗尽**：大量对象（纹理 / 事件）可能消耗槽；位宽 / 复用策略实现时要压测；槽耗尽必须响亮失败。
11. **`VirtualQuery` / 32 位结构布局**：页状态 / 区域表给 10 的字段必须能构成 32 位 `MEMORY_BASIC_INFORMATION`；
   需要 10 确认结构 / 对齐 / 保护位。
12. **确定性地址**：本设计不要求固定 / 可复现地址；如果诊断 / 对比工具希望可复现，可在区域分配器选确定性首次适配，
    但不得进入语义判据（`address-space.md` §4 同口径）。
13. **Host 指针泄漏 / 类型混用**：`win_handle32` 与 `guest_addr32` 数值分离只是第一道；接口 `GuestAddr` / `WinHandle`
    的工程化用法要贯穿 10/11，否则 guest 合法解引用一个 handle 会读系统窗口 fault（至少不会静默读到宿主内存）。

### 8.2 需要实验

| ID | 实验 | 目的 / 判据 | 平台 / 状态 |
|---|---|---|---|
| E1 | 4G 对齐 4G 预留（W1） | base 存在、`% 2^32 == 0`、`base+handle` 低 32 位 = handle、提交一页可读写 | macOS 已测；**win64 待复跑** |
| E2 | 4 KiB 页状态 / 16 KiB 宿主页：commit/decommit/protect/guard/未提交邻页 | `VirtualQuery` 与 Full checked helper 一致；Stage0 不误 fault 邻页；guard 分类 | macOS 16 KiB 可做（页粒度已知）；win64 4 KiB |
| E3 | 宿主 trap → 分类（信号 / VEH）| fault 地址 → guest EA；分类正确；trap 上下文只读页状态、无分配 | 07 + 04 联合；macOS 可先做，win64 待做 |
| E4 | `VirtualAlloc` hint 冲突 / release / commit 语义 | 按文档错误码 / 清零 / 状态机；与内部区域不重叠 | 两端；用已知路径观测 |
| E5 | host 栈在 arena（W2/W4/W5/W7/W8/W9 等，05） | 局部地址低 32 位 = handle；guard / 异常 / 线程栈 | **05**；04 提供区域 |
| E6 | 堆 / 句柄多线程压力 | 无数据损坏 / 死锁；回收正确；失败不崩 | 两端 |
| E7 | 句柄值域 / 假模块句柄兼容性 | 已知路径的句柄比较 / 传递正常；资源 API 可用 | 两端；01/10 配合 |
| E8 | SMC / `VirtualProtect` 代码页 | 是否发生写代码页；页保护 / 可选检测是否可行 | 两端；已知路径 |
| E9 | `guestOf` / 非 arena 指针检测 | 物化点 / OS 栈 fallback 下失败可见 | 03/05 联合 |

### 8.3 实现顺序 / 切片（[估] 人日，仅为 04 核心，不含 07/05/03/11 等的完整工作）

| 切片 | 内容 | 依赖 | [估] |
|---|---|---|---|
| S1 | arena base 候选 / 4G 预留 + 页状态表 + 区域分配器（两端映射 / 提交 / 保护 / 无锁页状态） | 01 启动顺序；E1 | 3–5 |
| S2 | VA 管理器 + `VirtualAlloc/Free/Protect/Query` shim 语义 | S1；10 | 3–5 |
| S3 | 堆（多堆、元数据宿主侧、清零 / realloc / 动态扩区 / 过对齐）+ 进程堆 / `Heap*` / `Global*` / `Local*` / `CoTaskMem*` | S1、S2；10 | 4–6 |
| S4 | 句柄表（`HandleRef acquire/release`、close/use 竞态、`Other+ObjectKind`）+ 值域 / 代际 + 对象 / COM 内存原语 | S1；10 | 2–4 |
| S5 | 访存 helper（标量 / 块 / volatile / 原子 / 方向拷贝；Full checked / Stage0 unchecked）+ `FaultClassification` + `FaultSink` / 07 转接 | S1；03、07 接口 | 3–5 |
| S6 | 模块固定基址接口 / 冲突 abort / 假模块值域确认；`reserveStack` / `StackRegion` / TEB 区域接口 | S1；01、05 | 2–3 |
| S7 | 已知路径集成 / 诊断 / 平台验证（W1、E2–E9） | 全部；12 | 3–5 |
| 合计 | | | **约 20–33**（[估]；与 03/05/07/10/11 有重叠，不能简单相加为总预算） |

- **建议顺序**：S1（先做 macOS 与 win64 的基址/页表探针）→ S5 的最小 helper / fault 分类（Stage 0 可用）→ S3（分配器）
  → S4 / S6 → S2（VA）→ S7。堆 / 句柄 / VA 的 API 语义必须等 10 的 shim 合同；不要在 04 里先实现一套旧式 shim。
- 依赖未决项：Stage 0 是否首阶段（影响 S5 的 sink / 终止策略与是否需要 ER/CONTEXT 接口）；win64 栈实验（影响 S6 / host 栈）；
  11 已选 T（`malloc/new` 不替换）；本轮线程范围（D4）确定堆 / 句柄必须线程安全，但不需为 ConcRT 规模优化。
- **明确不把旧 AOT 的 layout / 地址 / 容量读数当目标**；本模块的验收只按 §6 的不变量 + 已知路径，不设独立 oracle。

---

## 附：与关键报告的对应（便于复核）

- 4G 基址可移植性 / 4G 对齐：`stack-arena.md` §0、§1.2.5、§1.3.2；`summary.md` §1（栈机制行）、§4（win64 待验证）。
- 宿主页 16 KiB / guard SIGBUS / 不自动增长：`stack-arena.md` §1.3.3、§1.3.4、§1.3.6。
- 分配器三层 / 对齐 / 失败语义：`review-r2-eh-threads.md` §E；审计 §2.8；`summary.md` §1（ABI 行、装载行）。
- 模块句柄 0x400000 / AGERC hInstance / 资源：`startup-loading.md` §1.5.2、§6；AGERC 换基址不重定位：同 §6。
- fault 现状 / 显式检查 vs trap / 16 KiB 粒度：`seh-bridge.md` §1.5 / §1.6；`cost-fault-bridge.md` §2.1 / §2.4；
  `summary.md` §7.1（Stage 0）。
- TLS/TEB 依赖 / 真线程：`tls-lifecycle.md` §0 / §1；`threads.md` §0 / §5；`decisions.md` D4。
- 地址值不是 Win32 承诺 / UB 口径：`docs/03-emulator/address-space.md` §4。
- 旧实现文件：`apps/emulator-lift/src/core/memory.h` / `memory.cpp` / `heap.h` / `heap.cpp` / `handles.h` / `handles.cpp` /
  `com.h` / `com.cpp` / `image.h` / `image.cpp` / `guest_token.h`；`src/aot/guest_copy.h`；`src/win32-shim/kernel32_mem.cpp` /
  `kernel32_bootstrap.cpp`（CoTaskMem）；`docs/03-emulator/contracts-win32.md`（L1-MEM 合同输入）。

---

## 9. 2026-12-17 复核修订（RESOLUTIONS + review-a/b + review-a-post P3/P5）

> 只改本文；未改 `RESOLUTIONS.md` / `review-a.md` / `review-b.md` / 归档 / 代码。口径以 `RESOLUTIONS.md` 为准；
> review 条目中未与 A 冲突的按建议处理。本节列出处理、裁决与仍待确认项。

### 9.1 已处理（按条目）

| 条目 | 处理 / 落在哪 | 说明 |
|---|---|---|
| **A2 / review-a H7 / review-b H1、N4** | §0、§3.5、§4.3、§4.7 | 07 的 `FaultRecord` / `GuestExceptionView` 是运行时唯一记录；04 的 `FaultInfo` 收敛为 `FaultClassification`（`FaultAccessClass`/07 `FaultClass`/`FaultOrigin`/`FaultSiteInfo`），07 的 `FaultRecord` 内嵌；`FaultSink = void(*)(const FaultRecord&)` 由 07 安装；04 不构造 ER/CONTEXT/translator；`FaultOrigin` 引 07 的 enum，不重定义 |
| **A19 / review-b H1** | §0、§3.4、§3.5、§4.6、§4.7、§5.3、§6、§8 | Full **默认显式检查**（带 `Site` 的 checked helper）；Stage0 可关检查、trap/terminate；`MemCheck`/`checks` 不再是验证专用开关，按 `Mode` 驱动（12 的 `checks` 派生） |
| **review-a-post P3** | §0、§3.5、§4.3、§4.7、§9 | 04 的页 / 访问分类改名 `FaultAccessClass`；07 的 `FaultClass {Guest,Host,StackGuard,Unknown}` 保留不动、不复制；04 定义 `FaultClassification` + `FaultSiteInfo`（`Site` 是别名，**同字段唯一实现**）；07 的 `FaultRecord` 显式内嵌 `FaultClassification classification`，两侧 `FaultSiteInfo` 同字段 |
| **review-a-post P5** | §3.4、§4.6、§4.10 | 补 `Mode` / `CheckPolicy` / 07 `FaultPolicy` 映射表：`Mode::Stage0 → FaultPolicy::Stage0_Terminate + CheckPolicy::Unchecked`（可显式 Checked）；`Mode::Full → FaultPolicy::Full + CheckPolicy::Checked`；04 只读该投影，`checks` 非独立语义开关 |
| **review-a-post P4（04 侧）** | §4.2、§4.8、§9.2 | 明确 `StackRegion.base/guard_base` 是 guard 起点、`usable_low = base + guard_bytes` 是可用起点；05 的 `StackDesc.region_low = base`、`usable_low = StackRegion.usable_low`（不是 `base`） |
| **A4 / review-a H3** | §2.4、§3.2、§3.9、§4.10、§5.1、§7.1/§7.2、§8.1/§8.3 | AGE `0x400000` / AGERC `0x10000000` **固定基址、本版不重定位**；删除“有 `.reloc` 才…”措辞；冲突 abort |
| **A8 / review-a H9、M12 / review-b M10** | §3.2、§3.6、§3.8、§3.9、§4.2、§4.5、§4.8、§4.10 | `HandleRef acquire/release` + 代际校验 + close/use 竞态安全；`HandleKind::Other` + `ObjectKind` 二层；删除 `HandleKind::Module`；`HeapHandle` 就是 `HandleKind::Heap` 条目；`reserveValueRange`/`validateValueRange`（非页）；`reserveStack`/`StackRegion`（base/guard_base/top/host_base）与 05 对齐 |
| **A11 / review-a H12** | §2.2、§2.6、§3.2、§4.2、§4.8、§4.10 | 04/01 只保留合成 `guest_fn32` 的**值域窗口**（不提交页）；**02 拥有分配算法 / 函数表**；10 catalog 引用；01 IAT 取同一值；12 校验唯一性；删除“向 02 要窗口位置 / 分配器”的待确认 |
| **A26 / review-b M8** | §3.4、§4.6 | `mem::copy/move/fill` 为 canonical；`_memmove` → `move`；`_memcpy` 重叠按目标语义单列（默认 copy/UB）；`_memset` → `fill`；03/11 的平行命名作别名 |
| **review-a M1** | §3.4、§4.6 | 原子表补齐 `atomicOr/And`（32/64）、`atomicAdd64/Xchg64/CmpXchg64`；`CmpXchg32/64{old,equal}` 返回形状；volatile 8/16/32/64；`xadd/xchg/or/and` 返回 old，flags 由 03 算 |
| **review-a M2** | §3.9、§4.2、§4.8 | `StackRequest`/`StackRegion`/`reserveStack`；字段与 05 的 `StackDesc` 对齐 |
| **review-a N2 / review-b N14** | §3.4、§4.6 | 04 名字冻结为 canonical；03 的 `mem_ld*/mem_st*/mem_copy` 为别名，12 生成公共头 |
| **review-a N4 / review-b N15** | §3.6、§4.4 | `HeapHandle` 就是 `HandleTable` 的 `HandleKind::Heap` 条目；10 不另存 |
| **review-a N6** | §4.10 | 01 的固定范围改为 `reserveRegion(fixed=true)` + `Arena::base()/host()` 落地；`reserve_fixed_ranges` 只是 01 侧包装 |
| **review-b S16** | §2.3、§3.6、§4.9、§4.10 | 11 已选 **T**；04 不再问 malloc/new 翻译 vs 替换；只保留失败/errno/`new_handler` 细节待确认 |
| **review-b N15** | §3.4、§4.5、§4.6 | `HandleKind` 去 `Module` + `Other` 二层；批量 helper 名称与 A26 统一 |

### 9.2 仍待确认（不阻塞本设计）

1. **07**：完成 `FaultRecord` 内嵌 `FaultClassification`（字段见 §4.3：`FaultAccessClass`/`FaultClass`/`FaultOrigin`/`FaultSiteInfo`）；
   07 的 `FaultPolicy` 枚举落地（`Stage0_Terminate` / `Full`，与 §3.4 映射一致）；访问故障工厂（07 §3.2 的
   `make_access_fault`）的正式名字 / 签名；`FaultSink` 的安装时机 / trap 转接的安全约束；07 的 `FaultClass`
   保留高层语义（不复制到 04）。
2. **02**：合成 `guest_fn32` 的**值域窗口规模 / 位置需求**（分配算法与发号归 02，04 只保留值域）。
3. **01**：`ShimHandleWindow` 改为 `ValueDomain::ModuleFake` 值域；固定基址的保留顺序；KUSER / TEB 启动区域请求方。
4. **03**：Full 使用 checked 重载 / Stage0 使用无 `Site` 重载；`FaultSiteDesc` → `Site` 的字段；helper 名字按 04 canonical。
5. **05**：`StackRequest` / `StackRegion` 字段确认（`StackDesc.region_low = base`、`usable_low = StackRegion.usable_low`
   = `base + guard_bytes`，不是 `base`）；`DynamicStack` 区分配；win64 栈实验（W1–W12）仍**未运行**。
6. **10**：`HandleRef` 调用约定 / 销毁锁外纪律；`ObjectKind` 枚举与 `Other` 二层；`HEAP_GENERATE_EXCEPTIONS` 等错误路径。
7. **11**：11 当前 T 路线下的失败 / errno / `new_handler` 细节；`HeapCreate` 堆与 04 进程堆分工。
8. **12**：`Mode` → `CheckPolicy` / 07 `FaultPolicy` 映射（§3.4）：`Stage0 → Stage0_Terminate + Unchecked`；
   `Full → Full + Checked`；`checks` 从 Mode 派生；探针 / 已知路径编排。
9. **win64 平台**：4G 对齐 4G arena 的 W1 仍未复跑（macOS 已实测）；`VirtualAlloc2` / 候选路径、VEH 分类、宿主页相关读数待做。
