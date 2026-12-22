# age-engine 启动运行期设计（boot-runtime-design）

> 状态：设计稿（只读分析；未修改任何仓库跟踪文件，未运行 `cmake --build`）。
> 日期：2026-12-22。
> 范围：`apps/age-engine` 的启动初始化、宿主栈落入 `MemoryArena`、`manual_trap`、
> `call_indirect` 最小运行期派发、首批 WinAPI shim 路线图。
> 证据快照：`apps/age-engine/generated/` 是本地生成物，其他 agent 可能正在重生成；
> 本文的数字是 2026-12-22 21:xx 的读数，**不是不变量**。设计不依赖这些数字。

---

## 0. 结论摘要

| # | 决策 | 结论 |
|---|---|---|
| D1 | M1 入口 | 先直接调用 `_WinMain@16`（`0x004BA890`），不先走 PE entry `start`（`0x004EDBDE`）→ `__tmainCRTStartup`（`0x004EDA71`）。后者当前是 `WHOLE_MANUAL`，且 CRT 初始化链上大量 helper 仍是 manual。M2 再切回 PE entry。 |
| D2 | 宿主栈 | POSIX（macOS arm64）用 `pthread_attr_setstack` 把线程栈直接建在 arena 内；Windows x64 用极简汇编切换 RSP，并在**切换之后**更新 host TEB 的 `StackBase` / `StackLimit` / `DeallocationStack` / `GuaranteedStackBytes`。 |
| D3 | manual 占位 | 运行期模式（`AGE_ENGINE_USE_RUNTIME`）下，`WHOLE_MANUAL` 与主 manual 点发射 `rt::manual_trap(func_ea, spot_ea, symbol, reason, detail)`，打印后 `std::abort()`；非运行期 `support.hpp` 提供同签名 no-op stub，`-fsyntax-only` 与 `age-engine-body-emit` 保持绿。 |
| D4 | `call_indirect` | 生成 `EA → guest_fn_*` 表；静态 import 的 IAT 槽填生成 thunk 的 EA（thunk 本身在函数表里，调用 shim）；动态 `GetProcAddress` 返回保留 stub 页里的 EA，由 shim stub 表派发；未知目标 loud trap。 |
| D5 | 地址布局 | 映像 `0x00400000..0x005C4000`；heap `0x10000000..0x20000000`；frame stack `0x20000000..0x21000000`；TEB/PEB/TLS `0x30000000..0x30010000`；host stack `0x70000000..0x70804000`（8 MiB + 16 KiB guard）；KUSER_SHARED_DATA `0x7FFE0000`；shim stub 页 `0x7FFE1000`。 |
| D6 | 首撞顺序 | `CreateSemaphoreA`（slot `0x0051D210`，call site `0x004BA8F5`）→ `GetLastError`（`0x0051D160`）→ `CoInitialize`（`0x0051D500`）→ 首个 manual 点 `0x004BA991`（push）→ `sub_48E620`（`0x004BA99C`，callee ABI unsupported）→ `jmp eax`（`0x0048E62C`，indirect jump）。 |

**一句话**：先把“宿主栈在 arena 内”做成硬不变量，再把 PE 映像、guest TEB/PEB、heap、VFS 装好，
用 `_WinMain@16` 直接试跑；所有 manual 点改成 loud abort；`call_indirect` 先支持生成函数表与静态 import thunk；
shim 按首撞顺序一批批补。

---

## 1. 现状与约束

### 1.1 已有件（只读核对）

| 件 | 位置 | 现状 |
|---|---|---|
| 4 GiB 对齐 arena | `apps/age-engine/src/runtime/memory_arena.h:22-34`、`memory_arena.cpp:91-147` | 4 GiB 对齐、4 GiB 长的 OS 虚拟保留；热路径 `fast_rd*/fast_wr*` 直接 `base_ + address`，无锁、无软页表。 |
| 页/区域元数据 | `memory_arena.h:208-267`、`memory_arena.cpp:450-627` | 4 KiB guest page bitmap + OS page 聚合保护；`virtual_alloc` 支持 Reserve / Commit / ReserveCommit；`virtual_free` 支持 Decommit / Release。 |
| 进程/线程状态 | `src/runtime/os_state.h:25-74`、`:108-135`、`:141-201` | `ThreadCtx`（last_error、TLS/FLS、seh_chain_head、frame stack、fs_base/gs_base）；`ThreadActivation` 用 thread_local `g_active_thread`；`ProcessState` 持有 heap/handles/memory/vfs/slot tables。 |
| FrameScope | `src/runtime/frame_scope.h`、`frame_scope.cpp:27-95` | 懒分配 1 MiB guest frame stack（`virtual_alloc(0, 1 MiB, ReserveCommit)`）；`frame_base`/`frame_cursor` 是 guest EA。 |
| 生成运行期 helper | `src/runtime/age_engine_generated_runtime.hpp:88-125` | `rd/wr` 走 `current_process().memory().fast_*`；`addr32` 只取指针低 32 位；`call_indirect` 目前直接 abort。 |
| PE 解析 | `src/loader/pe_image.h`、`pe_image.cpp` | 只读元数据：headers/sections/imports/exports；**不**映射进 arena、不解析 IAT 值、不重定位。 |
| body emitter | `src/codegen/emit/lower.cpp:1869-1900`、`:9051-9110`、`:9250-9300`、`:10286` | `WHOLE_MANUAL` 返回 `{}`/`return`；局部 manual 写 `eax = 0` 或零化 GPR；manual 分支 `if (false) {}` 后 fallthrough；`rt::addr32(&local_xx)` / `rt::addr32(&argN)` 已发射。 |
| support 头 | `src/codegen/emit/render.cpp:107-307` | 非运行期分支是一组空 stub；运行期分支 include `age_engine_generated_runtime.hpp`。 |
| shim 生成物 | `shim/generated/win32_shims.hpp`、`win32_shim_stubs.cpp`、`manifest.tsv` | 310 个 import slot：288 `semantic`、21 `fixed_stdcall`、1 `cdecl_varargs`；语义层目前全部是 loud-trap stub。 |
| 构建 | `apps/age-engine/CMakeLists.txt:242-316` | `age_engine_runtime`、`age_engine_generated`（16 个 part，`AGE_ENGINE_USE_RUNTIME=1`）、`age_engine_win32_shims_stub`、`age_engine_runtime_l0_guard`。 |
| CLI | `src/entry/main.cpp:29-47` | 只有 `--version` / `--help`；没有启动路径。 |

### 1.2 缺口

1. `main.cpp` 没有 `run` 模式；没有 `--exe` / `--install` / `--appdata`。
2. 没有把 PE 映像（headers + sections + BSS）映射进 `MemoryArena` 的代码；没有 IAT materialization。
3. 没有 guest TEB / PEB / TLS / process parameters / KUSER_SHARED_DATA。
4. 宿主栈仍在 OS 栈上；`rt::addr32(&local_xx)` 取到的是 OS 栈指针的低 32 位，不是 arena 内 EA。
5. `manual_function` / 局部 manual 仍是静默 `return {}` / `eax = 0`。
6. `call_indirect` 直接 abort；没有 EA → 函数表、没有 import stub 表、没有 `GetProcAddress` 动态 stub。
7. 310 个 shim 的语义层全是 loud-trap stub；没有实现落点与“已实现 slot”清单。
8. 没有 CRT 启动路径；`__tmainCRTStartup` 是 `WHOLE_MANUAL`。

### 1.3 关键不变量

- **I1（4 GiB 对齐）**：`MemoryArena::base()` 是 4 GiB 的整数倍。对 arena 内任意 host 指针 `p`，
  `static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p))` 就是它的 guest EA；`base_ + EA` 就是 `p`。
- **I2（栈必须在 arena）**：任何会被 guest 看到地址的 host 栈对象（`local_xx`、`argN`、shim 的栈上临时量）
  必须位于 arena 内；否则 `rt::addr32` 得到的低 32 位指向 arena 中无关内存。
- **I3（host 栈不是 guest ESP）**：生成代码不建模 guest ESP/EBP；`push/pop` 是 C++ 临时量，
  `[ebp-d]` 走 `FrameScope` 的 guest frame stack。host 栈只是 C++ locals/args 的载体。
- **I4（fast 路径前提）**：`rt::rd/wr` 的 `fast_*` 不做页检查；栈页必须已 commit 且可读写。
- **I5（manual 不静默）**：运行期模式下 manual 点必须 loud abort；非运行期模式才允许 no-op stub。
- **I6（shim 不暴露 host 指针）**：shim 返回给 guest 的值只能是 guest EA / handle / 整数；
  不能把 host 指针或 host 栈地址写进 guest 可见结构。
- **I7（锁不跨 guest 回调）**：runtime 模块的锁不得跨 guest 回调持有；回调走 `call_guest`。

---

## 2. 启动初始化设计

### 2.1 启动驱动与 CLI

保留现有 `--version` / `--help`，新增 `run` 子命令（或 `--run` 模式）：

```text
age-engine run \
  --exe <path>                 # 必填；AGE.EXE（PE32 x86）
  --install <dir>              # 只读安装根；默认 dist/install（若存在）
  --appdata <dir>              # 可写 overlay；默认 .tmp/age-engine-appdata
  [--entry winmain|crt|ea]     # 默认 winmain；ea 用于直接指定入口 EA
  [--entry-ea 0x004BA890]      # --entry ea 时使用
  [--stack-mib 8]              # 4..8，默认 8
  [--trace-shim]               # 每次 shim 调用打印一行（opt-in）
  [--trace-manual]             # manual trap 额外打印 host RSP/栈范围（opt-in）
  [--stop-at 0x004BA991]       # 诊断：到该 EA 前停（可选）
```

- `--exe` 必填；`--install` 默认 `dist/install`（存在才用）；`--appdata` 默认
  `.tmp/age-engine-appdata`，**绝不**写 install root。
- 启动时一次性打印 readout（不是周期输出）：
  `exe`、`sha256`、`image_base`、`entry`、`arena base`、`stack [lo,hi)`、`guard`、
  `TEB/PEB/heap` 范围、`entry mode`。
- 失败一律 loud：`fprintf(stderr, ...)` + `std::abort()`；不静默 fallback。
- 可选 fault handler：POSIX `sigaction(SIGSEGV/SIGBUS)`；Windows `AddVectoredExceptionHandler`。
  打印 fault address、是否落在 arena、对应 guest EA、host stack 范围。handler 只做 async-signal-safe 的
  `write`/预格式化缓冲，不调用 `fprintf`。
- 按 AGENTS §12.8：默认档不周期输出；`--trace-shim` 是 opt-in。

### 2.2 地址空间布局

建议固定 hint（全部在 `MemoryArena` 的 4 GiB 保留内；`virtual_alloc` 的自动分配从 64 KiB 起，会跳过已占区域）：

| 范围 | 大小 | 用途 | 保护/备注 |
|---|---|---|---|
| `0x00400000..0x005C4000` | `0x1C4000` | PE 映像（headers + sections + BSS） | 按 section 写位；`.text` 在 PE 里是 RWX，映射为 RW；headers RO |
| `0x01000000..0x11000000` | 256 MiB | guest heap（`GuestHeap` 记账区） | `Reserve`；`HeapAlloc`/`VirtualAlloc` 按需 `Commit` |
| `0x20000000..0x21000000` | 16 MiB | frame stack 预留（每线程 1 MiB） | `Reserve`；`ensure_frame_stack` 按需 commit；也可让自动分配在 64 KiB 起 |
| `0x30000000..0x30010000` | 64 KiB | guest TEB / PEB / process params / TLS / GS | `ReserveCommit` RW |
| `0x70000000..0x70804000` | 8 MiB + 16 KiB | host stack（guard + usable） | guard 不 commit；usable `ReserveCommit` RW |
| `0x7FFE0000..0x7FFE1000` | 4 KiB | KUSER_SHARED_DATA（可选） | RO；静态值 |
| `0x7FFE1000..0x7FFE2000` | 4 KiB | shim stub 页（动态 `GetProcAddress`） | RW；数据页，不执行 |
| `0x00010000..` | — | arena 自动分配起点 | 64 KiB 起；frame stack 懒分配可落这里 |

- **host stack hint**：`0x70000000`（16 KiB 对齐）；`guard = max(4096, OS page size)`；
  `usable = 8 MiB`（4–8 MiB 可配）；`hi = guard + guard_bytes + usable`。
- **为什么选高地址**：避开 PE 映像（`0x400000`）、heap（`0x10000000`）、TEB（`0x30000000`）和
  arena 自动分配起点（64 KiB）；guest 代码若读 `fs:[4]/[8]`，看到的是 `0x70000000..0x70800000`。
- **KUSER_SHARED_DATA** 是 Windows 标准地址；若游戏直接读 `0x7FFE0000`（TickCount/SystemTime 等），
  映射一页静态值即可；不读就先不映射（M1 可选）。
- **shim stub 页** 是数据页；`call_indirect` 只按 EA 范围识别，不执行它。

### 2.3 `ProcessState` 构造顺序

```text
1. 解析 CLI；读 PE 文件（load_pe_file）。
2. ProcessState process(heap_base, heap_size);
     - MemoryArena 构造：4 GiB 对齐保留（Windows: VirtualAlloc 探测；POSIX: mmap 2×4 GiB + trim）
     - GuestHeap 记账（base/size）
     - HandleTable / Vfs / TLS-FLS slot tables
3. process.memory().virtual_alloc(heap_hint, heap_size, Reserve, ReadWrite);
4. HostStack::create(process.memory(), 0x70000000, 8 MiB);
5. 分配 TEB/PEB/process params/TLS/GS 区域；写 guest TEB/PEB。
6. map_pe_image(pe, process.memory()); materialize IAT（thunk EA / stub EA）。
7. vfs.set_install_root(...); vfs.set_appdata_root(...); create_directories(appdata)。
8. auto thread = process.create_thread();
     thread->fs_base = teb_ea; thread->gs_base = gs_ea;
     thread->seh_chain_head = 0xFFFFFFFF; thread->last_error = 0;
     thread->ensure_frame_stack();   // 可选：boot 时预分配，地址稳定
9. 在 host stack 上构造 ThreadActivation，调用入口。
10. join/restore；释放 HostStack；销毁 ProcessState。
```

- `ProcessState` 的成员构造顺序是 `heap_` → `handles_` → `memory_` → `vfs_` → slot tables；
  `MemoryArena` 构造在 `heap_` 之后，但 `GuestHeap` 构造只记 base/size，不要求 arena 已 commit。
- `MemoryArena` 构造失败会 `abort()`（`arena_host_failure`）；这是设计内的 loud failure。
- `ThreadCtx` 在 host heap 上（`std::make_unique`），不随栈切换移动；`ThreadActivation` 在 guest 栈上构造。
- `ProcessState` 必须比 guest 线程活得久；boot driver 先 join/restore，再销毁 `ProcessState`。

### 2.4 PE 映像装载

`PeImage` 解析结果（AGE.EXE 实测）：

- `image_base = 0x00400000`，`entry_rva = 0x000EDBDE` → `entry_ea = 0x004EDBDE`，
  `size_of_image = 0x001C4000`，`size_of_headers = 0x400`。
- `DllCharacteristics = 0x8100`：`DYNAMIC_BASE (0x40)` **未置位**；`has_reloc` 为真但不需要重定位。
- `has_tls_directory = false`；`is_dll = false`；`SizeOfStackReserve = 0x100000`；
  `SizeOfHeapReserve = 0x100000`。
- sections（VA 是 RVA；EA = `0x400000 + VA`）：

| section | VA | vsize | raw_size | chars | 映射 |
|---|---|---|---|---|---|
| `.text` | `0x00001000` | `0x0011C000` | `0x0011B600` | `0xE0000060`（RWX） | RW（PE 写位） |
| `.data` | `0x0011D000` | `0x00033000` | `0x00032C00` | `0xC0000040` | RW |
| `""` | `0x00150000` | `0x00011000` | `0x0000C000` | `0xC0000040` | RW |
| `.rsrc` | `0x00161000` | `0x0004E000` | `0x0004E000` | `0xC0000040` | RW |
| `""` | `0x001AF000` | `0x00011000` | `0x00000000` | `0xC0000040` | RW（BSS） |
| `.edata` | `0x001C0000` | `0x00001000` | `0x00000200` | `0xC0000040` | RW |
| `.idata` | `0x001C1000` | `0x00002000` | `0x00001800` | `0xC0000040` | RW |
| `poly` | `0x001C3000` | `0x00001000` | `0x00000800` | `0xE0000060`（RWX） | RW |

装载算法：

1. 校验 `image_base + size_of_image <= 0xFFFFFFFF`；`dynamic_base == false`；`has_tls_directory == false`；
   `is_dll == false`。若 `dynamic_base == true`，M0 直接 loud fail（不做重定位）。
2. **headers**：`[image_base, image_base + size_of_headers)` 页对齐到 `[0x400000, 0x401000)`；
   拷贝 `size_of_headers` 字节，余下补零；`ReadOnly`。
3. **sections**：对每个 section，`[image_base + va, image_base + va + vsize)` 页对齐；
   拷贝 `min(raw_size, vsize)` 字节，余下补零（BSS 全零）；保护 = `IMAGE_SCN_MEM_WRITE` ? RW : RO。
   AGE 的 sections 页对齐且不重叠；仍建议实现“页区间合并/取最大保护”，以防未来映像有重叠页。
4. **不重定位**：`DllCharacteristics & 0x40 == 0`；若未来映像置位，先 fail。
5. **IAT materialization**：对每个 `ImportSlot`，把 `slot_ea` 写成：
   - 该 slot 对应的生成 import thunk 的 EA（由 `EmitImportThunk {entry_ea, slot_ea}` 生成表），或
   - 若没有 thunk，写 shim stub 页里的 stub EA。
   `slot_ea` 在 `.data`（RW），用 `memory.wr32(slot_ea, value)` 写。
6. `map_image_section` 会把字节拷进 arena；`PeImage.bytes` 之后可释放。
7. 映射顺序：先保留 heap / host stack / TEB 区域，再映射映像；`map_image_section` 的 overlap 检查会拒绝冲突。
8. 校验 `image_base + size_of_image` 与 `0x005C4000` 一致；`poly` 段的 import thunk 是生成函数
   `guest_fn_<thunk_ea>`，其 body 是 `return rt::shim_<Api>(...)`。

> 注意：`.text` 在 PE 里是 RWX；不要擅自改成 RO。guest 可能写 `.text`（自修改/补丁），
> 且 host 从不执行 guest 代码，execute 位对 host 无意义；按 PE 的 write 位映射即可。

### 2.5 Guest TEB / PEB / TLS / KUSER_SHARED_DATA

**guest TEB**（x86-32，`fs_base` 指向它；建议 `0x30000000`，4 KiB）：

| 偏移 | 字段 | 初值 |
|---|---|---|
| `0x00` | `ExceptionList`（SEH 链头） | `0xFFFFFFFF` |
| `0x04` | `StackBase` | `host_stack.hi_ea` |
| `0x08` | `StackLimit` | `host_stack.lo_ea` |
| `0x18` | `Self` | TEB EA |
| `0x20` | `ClientId.UniqueProcess` | fake PID（如 `0x1000`） |
| `0x24` | `ClientId.UniqueThread` | fake TID（如 `0x1004`） |
| `0x2C` | `ThreadLocalStoragePointer` | TLS array EA |
| `0x30` | `ProcessEnvironmentBlock` | PEB EA |
| `0x34` | `LastErrorValue` | 0（与 `ThreadCtx.last_error` 镜像） |
| `0xE0C` | `DeallocationStack` | `host_stack.guard_ea` |
| `0xE10` | `TlsSlots[64]` | 0（与 `ThreadCtx.tls_values` 镜像） |
| `0xF78` | `GuaranteedStackBytes` | 0 |

- 偏移来自 x86 TEB 公开布局；实现时用本地 `struct GuestTeb` + `static_assert(offsetof(...))` 钉住。
- **host TEB**（Windows x64，`gs:[0x30]`）与 **guest TEB**（arena 内，`fs_base`）是两回事：
  host TEB 的 `StackBase/StackLimit/DeallocationStack` 由栈切换器更新；guest TEB 的字段是 guest 可见数据。
- `ThreadCtx.fs_base = teb_ea`；`ThreadCtx.gs_base = gs_ea`（可给一页零内存；若游戏不用 GS 可先 0，
  但 `rt::gs_*` 在 `gs_base == 0` 时会 abort，所以建议给一页）。
- `ThreadCtx.seh_chain_head = 0xFFFFFFFF`；`last_error = 0`；`tls_values`/`fls_values` 与 guest TEB 镜像。

**guest PEB**（建议 `0x30001000`，4 KiB）：

| 偏移 | 字段 | 初值 |
|---|---|---|
| `0x02` | `BeingDebugged` | 0 |
| `0x08` | `ImageBaseAddress` | `0x00400000` |
| `0x0C` | `Ldr` | 0（M1 最小；后续需要模块枚举再补） |
| `0x10` | `ProcessParameters` | `0x30002000` |
| `0x18` | `ProcessHeap` | heap handle（或 heap base；与 `GetProcessHeap` 一致） |
| `0x68` | `NtGlobalFlag` | 0 |
| `0xA4` | `OSMajorVersion` / `OSMinorVersion` / `OSBuildNumber` | 可选；与 `GetVersion` 一致 |

**RTL_USER_PROCESS_PARAMETERS**（建议 `0x30002000`，4 KiB）：
`CommandLine`（UNICODE_STRING）、`ImagePathName`、`CurrentDirectory`、`Environment`、
`WindowFlags`、`ShowWindowFlags`。M1 最小：`CommandLine` 为空或 exe 路径；`Environment` 为空；
`CurrentDirectory` 为 install root 的 guest 表示。

**TLS array**（建议 `0x30003000`，4 KiB）：64+ 个 `uint32_t` slot；`fs:[0x2C]` 指向它；
`ThreadCtx.tls_values` 是 host 侧权威副本，`TlsGetValue`/`TlsSetValue` 同时更新两边。
`TlsAlloc`/`FlsAlloc` 后要扩展现有 `ThreadCtx` 的 vector（或按需 resize）。

**KUSER_SHARED_DATA**（`0x7FFE0000`，4 KiB，RO，可选）：`TickCount`、`TickCountMultiplier`、
`SystemTime`、`InterruptTime`、`NtMajorVersion`、`NtMinorVersion`、`ProcessorFeatures` 等。
M1 可先不映射；若游戏直接读该页，再补静态值。

### 2.6 GuestHeap / Vfs / HandleTable

- **GuestHeap**：`ProcessState(heap_base=0x10000000, heap_size=256 MiB)`；boot 时
  `virtual_alloc(heap_base, heap_size, Reserve, ReadWrite)` 保留整个范围；`HeapAlloc`/`HeapFree` 用
  `GuestHeap` 记账，`HeapAlloc` 对返回块所在页调用 `virtual_alloc(addr, size, Commit)`。
  `VirtualAlloc` shim 直接走 `MemoryArena::virtual_alloc`；两者不能重叠（arena 的 region map 会拒绝）。
- **Vfs**：`set_install_root`（只读）与 `set_appdata_root`（可写 overlay）；boot 时
  `create_directories(appdata)`；路径转换（ANSI/UTF-16 → UTF-8 → VFS 相对路径）由 shim 层做。
  `Vfs` 的路径规则拒绝绝对路径/`..` 逃逸；shim 需要把 `C:\...` 映射到 install root。
- **HandleTable**：现有 `HandleTag` 有 File/Event/Mutex/Thread/Mapping/Find；首批需要
  Semaphore、Process、Window、DC、GdiObject、UserObject 等，建议扩展 `HandleTag` 或加
  `GdiObjectTable`/`UserObjectTable`。handle 值 0 与 `0xFFFFFFFF` 永不发出。
- **TLS/FLS slot tables**：`ProcessState::tls_alloc`/`fls_alloc` 只改 slot table；已有 `ThreadCtx`
  的 vector 需要同步扩展（建议 `ProcessState` 维护 live thread 列表，或 `ThreadCtx` 按需 resize）。

### 2.7 入口点选择与静态初始化

**PE entry 链**：

```text
0x004EDBDE  start (emitted_auto, 2 insns)
  ├─ call 0x005044C4  __security_init_cookie (emitted_auto)
  └─ call 0x004EDA71  __tmainCRTStartup (WHOLE_MANUAL, frame_modified @0x004EDBB4)
        ├─ call 0x004F1230  __SEH_prolog4 (WHOLE_MANUAL, frame_modified)
        ├─ call 0x004FA2D4  __heap_init (emitted_auto)
        ├─ call 0x004F0CE5  __mtinit (emitted_local_manual)
        ├─ call 0x00504478  sub_504478 (emitted_local_manual)
        ├─ call 0x00504233  __ioinit (emitted_local_manual)
        ├─ call 0x0050419C  ___crtGetEnvironmentStringsA (emitted_local_manual)
        ├─ call 0x005040E1  __setargv (emitted_local_manual)
        ├─ call 0x00503E6B  __setenvp (WHOLE_MANUAL, unsupported_control_flow)
        ├─ call 0x00503E0C  __wincmdln (emitted_local_manual)
        ├─ call 0x004EE154  __cinit (emitted_local_manual, pop_without_push)
        │     ├─ call 0x004EE130  __initterm_e (emitted_local_manual, indirect_target_ambiguous)
        │     └─ ... _initterm / C init table ...
        └─ call 0x004BA890  _WinMain@16
```

- 注意：PE 里没有名为 `WinMainCRTStartup` 的导出/符号；实际符号是 `___tmainCRTStartup`
  （`0x004EDA71`），由 `start`（`0x004EDBDE`）调用。下文的“CRT 入口”都指它。
- `__tmainCRTStartup` 在入口就调用 `__SEH_prolog4`（`0x004F1230`，`WHOLE_MANUAL`），
  所以从 PE entry 起跑会**立刻**在 `0x004EDA71` 的 WHOLE_MANUAL 上 abort。
- `__cinit`（`0x004EE154`）本身是 manual，它内部调用 `_initterm_e`（`0x004EE130`，manual）
  并跑 C init 表；即使修掉 `__SEH_prolog4`，静态初始化表也跑不起来。
- `__security_init_cookie`（`0x005044C4`）是 `emitted_auto`，但它调用
  `GetSystemTimeAsFileTime`、`GetCurrentProcessId`、`GetCurrentThreadId`、`GetTickCount`、
  `QueryPerformanceCounter`（通过 thunk `0x005C34FE` / `0x005C308A` / `0x005C3270` / `0x005C3090`）。
  这些 shim 未实现时会 loud trap。

**静态初始化表**（PE 数据，boot 时可读）：

- C++ init：`0x0051D568..0x0051D588`，7 个非空项：
  `0x004E86D0 __onexitinit`（manual）、`0x004EDE91 __initstdio`（manual）、
  `0x004EE07A`（user；调用 `GetSystemTimeAsFileTime`，写 `0x0055E418/0x0055E41C`）、
  `0x004F110F`（user；`IsProcessorFeaturePresent(0xA)`，写 `0x0055F2E8`）、
  `0x004F1644`（user；`IsProcessorFeaturePresent(0xA)`，写 `0x0055F2E4`）、
  `0x004F3EC2 __initmbctable`（manual）、
  `0x00503DFE`（user；`SetUnhandledExceptionFilter(0x00503DBC)`）。
- C init：`0x0051D520..0x0051D564`，16 个非空项：
  `0x0051C25A`、`0x0051C265`、`0x0051C270`、`0x0051C291`、`0x0051C27B`、`0x0051C29D`、
  `0x0051C286`、`0x0051C236`、`0x0051C140`、`0x0051C160`、`0x0051C180`、`0x0051C1A0`、
  `0x0051C1C0`、`0x0051C220`、`0x0051C24C`、`0x0051C2A9`。
  其中混有 CRT 内部初始化（`InitializeSListHead`、`_atexit`、`InitializeCookie`、
  `_InitBadAllocException` 等）和用户静态构造；状态混合（auto/manual）。

**入口选择建议**：

1. **M1（推荐）**：直接调 `_WinMain@16`（`0x004BA890`），参数按生成签名：
   `guest_fn_004BA890(0x00400000, lpCmdLine, 1)`。
   - 生成签名是 `std::uint32_t guest_fn_004BA890(std::uint32_t arg0, std::uint32_t arg2, std::uint32_t arg3)`；
     `arg1`（hPrevInstance）未使用，被 ABI 推断省略。**不要**按 4 个参数硬调。
   - `hInstance = 0x00400000`；`hPrevInstance = 0`；`lpCmdLine` 是 arena 内 ANSI 字符串；
     `nShowCmd = SW_SHOWNORMAL (1)`（或 `SW_SHOWDEFAULT (10)`，与 CRT 一致）。
   - 可选先调 `__security_init_cookie`（`0x005044C4`）；若 5 个依赖 shim 未实现，跳过，
     cookie 保持默认 `0xBB40E64E`（`/GS` 检查仍自洽）。
   - **static-init-lite**：先跑 4 个 user C++ initializer（`0x004EE07A`、`0x004F110F`、
     `0x004F1644`、`0x00503DFE`）和 C init 表里 `emitted_auto` 的项；跳过 CRT 内部 manual 项。
     第一轮可以先不跑，等首个 manual trap 之后再决定是否加；如果游戏全局对象未初始化导致异常，
     再加 runner。
2. **M2**：切回 PE entry `0x004EDBDE`；实现 `__tmainCRTStartup` 或等价 CRT-lite，
   跑完整 C/C++ init 表，再进 WinMain。这是长期正确路径。
3. **不要**在 M1 直接跑 PE entry：会在 `0x004EDA71` 的 WHOLE_MANUAL 上 abort，看不到 WinMain 的首撞点。

**为什么不能永远跳过静态初始化**：4 个 user initializer 会写时间种子、CPU feature 标志、
unhandled exception filter；C init 表里还有用户静态构造。跳过它们可能在后续逻辑里表现为
未初始化全局。M1 先用最小路径拿到首撞点；M1.5/M2 补 static-init-lite 或完整 CRT。

### 2.8 启动读数与失败策略

- 一次性 readout（示例）：

```text
[age-engine] exe=... sha256=...
[age-engine] image_base=0x00400000 entry=0x004EDBDE size_of_image=0x001C4000
[age-engine] arena base=0x... stack=[0x70004000,0x70800000) guard=0x70000000
[age-engine] guest teb=0x30000000 peb=0x30001000 heap=[0x10000000,0x20000000)
[age-engine] entry=winmain ea=0x004BA890
```

- 失败：`MemoryArena` 保留失败、`pthread_attr_setstack`/`pthread_create` 失败、`VirtualAlloc` commit 失败、
  PE 校验失败、`manual_trap`、未知 shim、未知 `call_indirect` 目标，全部打印后 `std::abort()`。
- 不静默 fallback；不把 host 指针写进 guest 可见值。
- `--trace-shim` 只在显式开启时打印；默认不周期输出。

---

## 3. 宿主栈落入 `MemoryArena`

### 3.1 不变量与为什么

`MemoryArena` 的 `base_` 是 4 GiB 对齐（`memory_arena.cpp:143-146` 校验）。因此：

```text
host 地址 p = base_ + guest_ea
(uint32_t)(uintptr_t)p = guest_ea
rt::rd32(guest_ea) = *(uint32_t*)(base_ + guest_ea) = *(uint32_t*)p
```

生成代码里：

- `rt::addr32(&local_xx)`（`lower.cpp:9759`）取 host 栈上 C++ local 的低 32 位；
- `rt::addr32(&argN)`（`lower.cpp:9771`）取 host 栈上参数副本的低 32 位；
- `rt::rd/wr`（`age_engine_generated_runtime.hpp:88-112`）用 `base_ + EA` 直接访存。

如果 host 栈仍在 OS 栈上，`&local_xx` 的低 32 位是 OS 栈地址的碎片，`rt::rd32` 会访问 arena 中
无关的 guest EA；`rt::wr32` 会写坏无关内存。**把 host 栈放进 arena 后，低 32 位就是合法 guest EA，
`rt::rd/wr` 与 host 访存指向同一块内存，零拷贝、零软页表。**

快照读数（2026-12-22）：`rt::addr32` 共 2,438 处，其中 `&local_*` 1,719 处、`&argN` 719 处。
这些都需要 I2。

**重要边界**：host 栈不是 guest ESP。生成代码不建模 ESP/EBP；`push/pop` 是 C++ 临时量；
`[ebp-d]` 走 `FrameScope` 的 guest frame stack（`frame_scope.cpp`）。host 栈只是 C++ locals/args 的载体。
因此“栈切换”只解决**地址空间**，不解决 **host 栈布局 ≠ guest 栈布局**：

- `&argN` 是 host 编译器放置的参数副本；`&arg0 + 4` 不保证等于 `&arg1`。
- `&local_xx` 是 host 编译器放置的 local；相邻 local 的地址关系不保证与 guest `[ebp-d]` 一致。
- 如果 guest 只对单个 local/arg 取地址并读写，没问题；如果做跨 slot 指针算术，可能语义不对。
  这是既有模型的限制，M1 首跑要观察；后续可考虑“address-taken 参数/局部统一放进 guest frame”
  或让 host 布局匹配 guest 布局。

### 3.2 栈区布局与 `MemoryArena` 改动

**布局**：

```text
guard_ea                 lo_ea                         hi_ea
   |---- guard ----|--------- usable (8 MiB) ---------|
   |  uncommitted  |  committed RW                     |
   |  PROT_NONE    |                                   |
   ^ DeallocationStack  ^ StackLimit                  ^ StackBase
```

- `guard_bytes = max(4096, OS page size)`：macOS arm64 是 16 KiB，Windows x64 是 4 KiB。
- `usable_bytes = 8 MiB`（可配 4–8 MiB），必须是 OS page size 的整数倍。
- `guard_ea` 必须 OS page 对齐；`lo_ea = guard_ea + guard_bytes`；`hi_ea = lo_ea + usable_bytes`。
- guard 页**不 commit**（Windows `MEM_DECOMMIT`；POSIX `PROT_NONE` + `MADV_DONTNEED`）。
- usable 页 `ReserveCommit` RW；`rt::rd/wr` fast 路径可用；checked helper 也可用。

**`MemoryArena` 改动**：

1. `Region` 增加 `bool host_stack = false`（或 `RegionKind`）。
2. 新增 API：

```cpp
struct HostStackRegion {
    std::uint32_t guard_ea = 0;
    std::uint32_t lo_ea = 0;
    std::uint32_t hi_ea = 0;
};

[[nodiscard]] std::optional<HostStackRegion>
MemoryArena::virtual_alloc_host_stack(std::uint32_t hint,
                                      std::uint32_t guard_bytes,
                                      std::uint32_t usable_bytes);
```

实现：校验 hint/guard/usable 对齐与大小；`virtual_alloc(hint, guard+usable, Reserve, ReadWrite)`
建一个 region；`virtual_alloc(lo_ea, usable, Commit, ...)` 提交 usable；guard 保持未提交；
设置 `host_stack = true`；返回 `{guard_ea, lo_ea, hi_ea}`。

3. `virtual_free` 对 `host_stack` region 的 Release/Decommit 一律返回 false（guest 不能释放栈）。
4. `virtual_alloc(..., AllocMode::Commit)` 对 `host_stack` region 返回 `kNoAddress`
   （guest 不能 commit guard 页）。
5. `map_image_section` 的 overlap 检查已经会拒绝与栈区重叠；无需额外改。
6. `stats()` 可加 `host_stack_regions` / `host_stack_bytes`（诊断用，可选）。
7. `refresh_os_page_locked` 对 guard OS page 的聚合保护为 NoAccess → 保持未提交/PROT_NONE；
   usable OS page 为 RW。macOS 的 OS page 是 16 KiB，所以 guard 必须是 16 KiB（4 个 guest page），
   否则同一 OS page 里只要有一个 committed guest page，整页就会被 mprotect 成 RW，guard 失效。

**生命周期**：

- `HostStack` 由 boot driver 创建/释放，不由 `ThreadCtx` 释放（`ThreadCtx` 只释放 frame stack）。
- `HostStack` 必须在 guest 线程 join/restore 之后释放；`ProcessState` 析构前必须释放。
- `MemoryArena` 析构会 `munmap`/`VirtualFree` 整个 4 GiB；此时 host 栈不能还在使用。

### 3.3 POSIX（macOS arm64）方案

**用 `pthread_attr_setstack` 把线程栈直接建在 arena 内，零汇编。**

```cpp
struct PosixThreadStart {
    ThreadCtx* thread;
    HostStackEntry entry;
    void* context;
};

void* posix_thread_main(void* p) {
    auto* s = static_cast<PosixThreadStart*>(p);
    ThreadActivation active(*s->thread);   // g_active_thread 是 thread_local
    s->entry(s->context);
    return nullptr;
}

void HostStack::run(HostStackEntry entry, void* context) {
    pthread_attr_t attr;
    check_pthread(pthread_attr_init(&attr), "pthread_attr_init");
    check_pthread(pthread_attr_setstack(&attr,
        reinterpret_cast<void*>(arena_base + lo_ea), usable_bytes),
        "pthread_attr_setstack");
    check_pthread(pthread_attr_setguardsize(&attr, 0),
        "pthread_attr_setguardsize");   // 自己管 guard
    PosixThreadStart start{thread_, entry, context};
    pthread_t th;
    check_pthread(pthread_create(&th, &attr, posix_thread_main, &start),
        "pthread_create");
    pthread_attr_destroy(&attr);
    check_pthread(pthread_join(th, nullptr), "pthread_join");
}
```

**macOS arm64 实测约束**（本机 macOS 26.3.1 / arm64 / page size 16 KiB；探针在 `/tmp/bootstack-probe`，未入库）：

| 探针 | 结果 |
|---|---|
| `sysconf(_SC_PAGESIZE)` | `16384` |
| `pthread_attr_setstack(base_page_aligned, 8 MiB)` | 返回 0；`pthread_create` 返回 0；worker SP 在 `[base, base+8MiB)` 内 |
| `pthread_attr_setstack(base+1, 8MiB-1)` | 返回 `EINVAL (22)` |
| `pthread_attr_setstack(base, 8MiB-1)` / `8MiB-16` | 返回 `EINVAL (22)` |
| `pthread_attr_setstack(base+16, 8MiB-16)` | 返回 `EINVAL (22)` |
| `pthread_attr_setguardsize(&attr, 0)` | 返回 0；`getguardsize` 为 0 |
| 默认 guard（16 KiB）对 user stack | 探针显示整段 region 仍是 `prot=3`（RW），**guard 属性对 user stack 被忽略**；必须自己管 guard |
| 64 KiB / 1 MiB / 8 MiB 栈 | 均接受（page 对齐、page 倍数） |
| `PTHREAD_STACK_MIN` | macOS 头文件未定义；用 4–8 MiB 即可 |

**结论**：

- base 必须 page 对齐（16 KiB），size 必须是 page 的整数倍；否则 `EINVAL`。
- 默认 guard 属性对 user stack 不生效（至少本机如此）；**显式 `setguardsize(0)` + 自己把 guard 页留成
  uncommitted/PROT_NONE**。
- `pthread_attr_setstack` 在 macOS 上可用；Linux glibc 也支持（但 `PTHREAD_STACK_MIN` 等约束不同，
  需在 Linux 上另测）。macOS 是兼容性验证，Windows 优先。
- 线程栈在 arena 内，worker 的 `&local` 低 32 位就是 guest EA；`rt::addr32`/`rt::rd/wr` 直接工作。
- `ThreadActivation` 在 pthread 入口构造；`g_active_thread` 是 thread_local，主线程保持 null。
- 主线程 `pthread_join` 等待；guest 运行期间主线程不碰 guest 状态。
- macOS arm64 PAC 不影响低 32 位；`addr32` 仍取低 32 位。
- 错误处理：每个 pthread 调用检查返回值；失败打印 `strerror(rc)` 后 abort。

### 3.4 Windows x64 方案

Windows 没有公开 API 能把线程栈放到指定地址（`CreateThread` 只给 reserve size；
`CreateFiber` 自己分配栈）。因此用**极简汇编切换 RSP**，并更新 host TEB。

**必须更新的 TEB 字段**（x64，`gs` 指向 TEB）：

| 偏移 | 字段 | 新值 | 为什么 |
|---|---|---|---|
| `gs:[0x08]` | `NT_TIB.StackBase` | `hi_ea`（top，exclusive） | SEH/unwind 校验栈帧；栈回溯 |
| `gs:[0x10]` | `NT_TIB.StackLimit` | `lo_ea`（first usable page） | `__chkstk` 比较目标 RSP；低于它要 probe |
| `gs:[0x1478]` | `TEB.DeallocationStack` | `guard_ea`（lowest reserved page） | 栈增长/释放逻辑；不设会 PAGE_GUARD 违例或误增长 |
| `gs:[0x1748]` | `TEB.GuaranteedStackBytes` | 0 | 不保留额外 stack guarantee |
| `gs:[0x00]` | `NT_TIB.ExceptionList` | 不动（x64 表驱动 SEH 不用） | — |

- 偏移来自公开 TEB 布局（koffi `win32.hh` 的 `static_assert`、Vergilius `_TEB`、StackOverflow 的
  custom-stack 讨论）；实现时用本地 `struct Win64TebPrefix` + `static_assert(offsetof(...))` 钉住，
  并在 boot 时用 `GetCurrentThreadStackLimits`（Windows 8+）核对 `StackBase`/`StackLimit`。
- **顺序至关重要**：必须**先切 RSP 到新栈，再写 TEB**。如果先在旧栈写 TEB，旧栈上的后续函数调用
  会落在新的 `[StackLimit, StackBase)` 之外，`__chkstk`/SEH 可能误杀。
- 返回时：**先恢复 TEB，再切回旧 RSP**；或者切回旧 RSP 后在旧栈恢复 TEB（两种都可，
  但不要在“新栈 + 旧 TEB”或“旧栈 + 新 TEB”状态下调用任何函数）。
- `__chkstk` 在 x64 上先比较目标地址与 `gs:[0x10]`；低于 StackLimit 才逐页 probe。
  如果 StackLimit 还是旧栈，新栈上的大帧函数会被判越界，可能 fastfail 或 probe 到错误地址。
- SEH/unwind：`RtlDispatchException` / `RtlVirtualUnwind` 会用 StackBase/StackLimit 校验帧；
  `DeallocationStack` 用于栈增长/释放。只改 StackBase/StackLimit 不够，必须同时改 DeallocationStack。

**汇编切换器**（MASM 语法示意；clang/GAS 用 `.seh_*` 等价指令）：

```asm
; void age_host_stack_enter(HostStackSwitch* sw)   ; RCX = sw
; struct HostStackSwitch 字段偏移见下
age_host_stack_enter proc frame
    push rbp
    .pushreg rbp
    push rbx
    .pushreg rbx
    push rdi
    .pushreg rdi
    push rsi
    .pushreg rsi
    push r12
    .pushreg r12
    push r13
    .pushreg r13
    push r14
    .pushreg r14
    push r15
    .pushreg r15
    sub  rsp, 0A8h          ; 160 bytes XMM6-15 + 8 pad; 16-byte aligned
    .allocstack 0A8h
    .endprolog

    movdqu [rsp+00h], xmm6
    movdqu [rsp+10h], xmm7
    movdqu [rsp+20h], xmm8
    movdqu [rsp+30h], xmm9
    movdqu [rsp+40h], xmm10
    movdqu [rsp+50h], xmm11
    movdqu [rsp+60h], xmm12
    movdqu [rsp+70h], xmm13
    movdqu [rsp+80h], xmm14
    movdqu [rsp+90h], xmm15

    mov  r15, rcx                  ; sw (callee-saved; entry preserves it)
    mov  [r15+00h], rsp            ; saved_rsp
    mov  rax, gs:[08h]
    mov  [r15+08h], rax            ; old_stack_base
    mov  rax, gs:[10h]
    mov  [r15+10h], rax            ; old_stack_limit
    mov  rax, gs:[1478h]
    mov  [r15+18h], rax            ; old_dealloc
    mov  eax, gs:[1748h]
    mov  [r15+20h], eax            ; old_guaranteed

    mov  rsp, [r15+28h]            ; new_stack_base (hi_ea)
    sub  rsp, 20h                  ; shadow space; RSP 16-byte aligned
    mov  rax, [r15+28h]
    mov  gs:[08h], rax             ; StackBase = hi
    mov  rax, [r15+30h]
    mov  gs:[10h], rax             ; StackLimit = lo
    mov  rax, [r15+38h]
    mov  gs:[1478h], rax           ; DeallocationStack = guard
    mov  dword ptr gs:[1748h], 0   ; GuaranteedStackBytes = 0

    mov  rcx, [r15+48h]            ; context
    call qword ptr [r15+40h]       ; entry(context)

    ; entry returned; restore TEB on new stack
    mov  rax, [r15+08h]
    mov  gs:[08h], rax
    mov  rax, [r15+10h]
    mov  gs:[10h], rax
    mov  rax, [r15+18h]
    mov  gs:[1478h], rax
    mov  eax, [r15+20h]
    mov  gs:[1748h], eax

    mov  rsp, [r15+00h]            ; back to old stack
    movdqu xmm6, [rsp+00h]
    movdqu xmm7, [rsp+10h]
    movdqu xmm8, [rsp+20h]
    movdqu xmm9, [rsp+30h]
    movdqu xmm10, [rsp+40h]
    movdqu xmm11, [rsp+50h]
    movdqu xmm12, [rsp+60h]
    movdqu xmm13, [rsp+70h]
    movdqu xmm14, [rsp+80h]
    movdqu xmm15, [rsp+90h]
    add  rsp, 0A8h
    pop  r15
    pop  r14
    pop  r13
    pop  r12
    pop  rsi
    pop  rdi
    pop  rbx
    pop  rbp
    ret
age_host_stack_enter endp
```

`HostStackSwitch` 布局（`extern "C"`，`static_assert` 钉住）：

| 偏移 | 字段 |
|---|---|
| `0x00` | `saved_rsp` |
| `0x08` | `old_stack_base` |
| `0x10` | `old_stack_limit` |
| `0x18` | `old_dealloc` |
| `0x20` | `old_guaranteed`（4 字节）+ pad |
| `0x28` | `new_stack_base`（`hi_ea`） |
| `0x30` | `new_stack_limit`（`lo_ea`） |
| `0x38` | `new_dealloc`（`guard_ea`） |
| `0x40` | `entry`（`void (*)(void*)`） |
| `0x48` | `context` |

**对齐与 shadow space**：

- `hi_ea` 16 字节对齐；`RSP = hi_ea - 0x20`（16 字节对齐）；`call entry` 把返回地址压到
  `hi_ea - 0x28`；entry 入口 `RSP ≡ 8 (mod 16)`，符合 Windows x64 ABI。
- shadow space `[hi_ea - 0x20, hi_ea)` 在栈内；返回地址也在栈内。
- 非易失寄存器：RBX/RBP/RDI/RSI/R12–R15 + XMM6–15 在旧栈保存/恢复；`r15` 跨 `entry` 保存 `sw`
  （entry 按 ABI 保留 r15）。
- 旧栈上的 `HostStackSwitch` 在切换期间保持有效（旧栈仍映射）；`saved_rsp` 指向保存区。

**unwind/SEH**：

- 该汇编函数是 non-leaf（调用 entry），必须带 unwind info（MASM `.pushreg`/`.allocstack`/`.endprolog`；
  clang/GAS `.seh_proc`/`.seh_pushreg`/`.seh_stackalloc`/`.seh_endprolog`），否则
  `RtlLookupFunctionEntry` 找不到它，栈回溯/异常展开会错。
- 即使有 unwind info，跨栈切换的异常展开语义仍复杂；M0/M1 **不允许 host C++ 异常跨过切换**：
  shim 不 throw；如果发生 host 异常，进程 abort。guest SEH 目前未建模（`__SEH_prolog4` 是 manual）。
- 可选：`RtlCaptureContext`/`RtlRestoreContext` + 手工 CONTEXT 的替代方案；不推荐 M0，
  因为 CONTEXT 构造、unwind 语义、返回地址/栈对齐更容易出错。汇编更小、更显式。

**guard 页**：

- guard 页不 commit；`StackLimit = lo_ea`，`DeallocationStack = guard_ea`。
- 栈溢出访问 guard 页时，Windows 可能报 `STATUS_STACK_OVERFLOW` 或 `STATUS_ACCESS_VIOLATION`；
  fault handler 打印 fault address / guest EA。不要设置 `GuaranteedStackBytes` 非零。
- 不要给 guest 的 `VirtualProtect`/`VirtualFree` 改栈页；`MemoryArena` 的 `host_stack` 标志拒绝。

**Windows x86 host**：不在本轮范围；x86 TEB 的 `DeallocationStack` 在 `0xE0C`、
`GuaranteedStackBytes` 在 `0xF78`，与 x64 不同；如需要另做布局。

### 3.5 跨平台 API 与调用顺序

```cpp
struct HostStackSpec {
    std::uint32_t guard_ea = 0;
    std::uint32_t lo_ea = 0;
    std::uint32_t hi_ea = 0;
};

using HostStackEntry = void (*)(void*);

class HostStack {
public:
    static std::optional<HostStack> create(MemoryArena& arena,
                                           std::uint32_t hint,
                                           std::uint32_t usable_bytes);
    void release(MemoryArena& arena);
    HostStackSpec spec() const noexcept;

    // Windows: 在当前 host 线程上切换 RSP/TEB，entry 返回后恢复。
    // POSIX: 创建 pthread（栈在 arena 内），join 后返回。
    void run(HostStackEntry entry, void* context);
};
```

- `run` 在 Windows 上同步切换当前线程；在 POSIX 上创建 pthread 并 join。
- `ThreadActivation` 在 `entry` 内构造（Windows 在切换后的新栈上；POSIX 在 pthread 入口）。
- boot driver 示例：

```cpp
ProcessState process(0x10000000, 256u << 20);
auto stack = HostStack::create(process.memory(), 0x70000000, 8u << 20);
auto thread = process.create_thread();
thread->fs_base = teb_ea;
thread->gs_base = gs_ea;
BootContext ctx{&process, thread.get(), entry_ea, ...};
stack->run([](void* p) {
    auto* c = static_cast<BootContext*>(p);
    ThreadActivation active(*c->thread);
    c->call_entry();
}, &ctx);
stack->release(process.memory());
```

- **嵌套回调**：shim 调 guest 回调时不需要再切栈；当前已经在 arena 栈上，直接 `call_guest`。
- **新 guest 线程**：每个线程有自己的 `ThreadCtx` + `HostStack`；Windows 上 host 线程从 OS 栈启动，
  在入口切换到 arena 栈；POSIX 上直接 `pthread_attr_setstack`。
- `HostStack` 必须比 guest 线程活得久；join/restore 后再 release。

### 3.6 与生成代码 / FrameScope / `addr32` 的关系

- `rt::addr32` 只取低 32 位；I1+I2 保证它是 guest EA。建议加一个 debug-only 检查
  （`addr32_checked` 或 `#ifndef NDEBUG`）验证指针在 `[base, base+4GiB)`；热路径保持无检查。
- `FrameScope` 的 frame stack 是**另一个** arena region（`virtual_alloc(0, 1 MiB)`），
  `rt::frame_base()` 返回 guest EA；它和 host 栈都在 arena 内，但互不重叠。
- `argN`/`local_xx` 的 host 布局 ≠ guest 布局（见 §3.1）；栈切换只修地址空间。
- `rt::rd/wr` fast 路径要求栈页已 commit；`HostStack` 的 usable 页必须 `ReserveCommit`。
- `ThreadCtx.frame_stack_*` 与 host stack 是两套；`ThreadCtx.fs_base` 是 guest TEB，host TEB 是 OS 的。
- `g_active_thread` 是 thread_local：Windows 切栈不换线程，仍有效；POSIX 新 pthread 在入口设置。

### 3.7 风险与验证

**风险**：

1. host 栈布局 vs guest 栈布局（跨 arg/local 指针算术）。
2. Windows unwind/SEH 跨切换；必须加 unwind info，M0/M1 避免 host 异常。
3. `__chkstk` / TEB 偏移；用 `static_assert` + `GetCurrentThreadStackLimits` 核对。
4. macOS pthread guard 属性对 user stack 不生效；自己管 guard，`setguardsize(0)`。
5. 栈溢出 / guard 页 fault；fault handler 打印。
6. guest `VirtualFree`/`VirtualProtect` 栈页；arena `host_stack` 标志拒绝。
7. ASan/TSan 对 4 GiB mmap 的兼容性；不是 M0 优先项。
8. Windows x86 host 未覆盖。

**验证**（实现后跑，不是现在）：

- 栈内地址：在 guest 入口取 `&local`，断言 `(uintptr_t)&local` 在 `[base+lo, base+hi)`；
  `rt::addr32(&local) == (uint32_t)(uintptr_t)&local`；`rt::rd32(rt::addr32(&local))` 读回 local 值。
- `__chkstk`：在新栈上调用一个 >4 KiB 局部变量的函数（MSVC/clang 会插 `__chkstk`），确认不 fastfail。
- guard：写 guard 页，确认 fault；fault handler 打印 guest EA。
- TEB：`GetCurrentThreadStackLimits` 与 `NtCurrentTeb()->NtTib.StackBase/StackLimit` 一致；
  切换后为新栈，返回后恢复旧栈。
- 恢复：`run` 返回后 `GetCurrentThreadStackLimits` 回到原值；旧栈可继续使用。
- 嵌套：连续 `run` 两次；无泄漏/无 TEB 残留。
- macOS：`pthread_attr_setstack` 返回 0；worker SP 在区间内；guard 页 PROT_NONE；join 成功。
- Windows：`__chkstk` 大帧；可选 SEH/栈回溯测试。

---

## 4. `manual_trap`

### 4.1 现状

- `make_whole`（`lower.cpp:1869-1900`）：
  ```cpp
  // WHOLE_MANUAL: frame_modified
  // MANUAL @0x00401100 -: frame_modified
  return {};
  ```
- `handle_manual_call`（`lower.cpp:9051-9088`）：非 tail 写 `eax = 0x00000000u; // placeholder for MANUAL @...`；
  tail 走 `emit_return_value(code, true)`。
- `handle_manual_instruction`（`lower.cpp:9089-9110`）：对每个被写的 GPR 写 `reg = 0; // placeholder for MANUAL @...`。
- manual 分支（`lower.cpp:9250-9300`、`:9350-9370`）：`if (false) {}` 后 fallthrough。
- `emit_manual_marker`（`lower.cpp:6505-6512`）：`// MANUAL @<ea> <mnemonic>: <reason>`。
- `manual.tsv` 快照：27,647 行；action：`placeholder` 15,046、`manual_call_args` 7,709、
  `call_skipped` 4,292、`manual_branch_not_taken` 325、`whole_function` 275。
- `WHOLE_MANUAL` 定义 275 个；`placeholder for MANUAL` 行 7,628 个（快照，随重生成变化）。

**问题**：运行期模式下静默返回 0 / 零化寄存器 / fallthrough，会让错误结果继续传播，难以定位。
用户要求：运行期模式 loud abort，打印精确 EA/符号/原因。

### 4.2 运行期 API 与消息

在 `age_engine_generated_runtime.hpp` 的 `age::generated::rt` 中新增：

```cpp
[[noreturn]] inline void manual_trap(std::uint32_t func_ea,
                                     std::uint32_t spot_ea,
                                     const char* symbol,
                                     const char* reason,
                                     const char* detail) {
    std::fprintf(stderr,
                 "age-engine MANUAL trap: func=0x%08X symbol=%s spot=0x%08X "
                 "reason=%s detail=%s\n",
                 static_cast<unsigned>(func_ea), symbol ? symbol : "?",
                 static_cast<unsigned>(spot_ea), reason ? reason : "?",
                 detail ? detail : "");
    std::fflush(stderr);
    std::abort();
}
```

- `func_ea`：函数入口 EA（`in_.entry_ea`）。
- `spot_ea`：manual 点 EA（whole 函数时等于入口 EA）。
- `symbol`：`in_.symbol`（如 `_WinMain@16`、`sub_401100`）；空则 `"?"`。
- `reason`：`reason_name(reason)`（如 `call_args_unconsumed`、`frame_modified`）。
- `detail`：emitter 的 detail（如 `consumed by manual call @0x004BA99C call`）。
- 说明：用户给的三参形式是 `manual_trap(func_ea, spot_ea, reason)`；这里增加 `symbol` 与
  `detail` 两个参数，是为了满足“打印精确 EA/符号/原因”。如果坚持三参，可把 symbol/detail 放进
  生成期静态表或 thread-local，但那样会多一次查表且更容易漏；推荐五参。
- 消息示例：
  ```text
  age-engine MANUAL trap: func=0x004BA890 symbol=_WinMain@16 spot=0x004BA991 reason=call_args_unconsumed detail=consumed by manual call @0x004BA99C call
  ```
- 可选 `--trace-manual`：额外打印 host RSP / host stack 范围（验证栈切换）；默认不打印。
- `std::abort()`；Windows 上可选 `_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT)`
  避免 WER 弹窗（boot 时设置；不改变 abort 语义）。

### 4.3 发射器改动

在 `Lowerer` 中新增 helper：

```cpp
void emit_manual_trap(std::string& code, guest_ea spot_ea, Reason reason,
                      const std::string& detail) const;
```

实现：

```cpp
code += kIndent + "rt::manual_trap(" + hex_u32(in_.entry_ea) + "u, " +
        hex_u32(spot_ea) + "u, " + cpp_string_literal(symbol_) + ", " +
        cpp_string_literal(reason_name(reason)) + ", " +
        cpp_string_literal(detail) + ");\n";
```

`cpp_string_literal`：转义 `\`、`"`、`\n`、`\r`、`\t`；非可打印字节用 `\xNN`（若后接 hex digit，
拆成相邻字符串字面量）；detail 里可能有 `@`、`:`、空格，都是普通字符。

**发射点**：

| 位置 | 改动 |
|---|---|
| `make_whole` | 在 `return {}`/`return` 之前发射 `manual_trap(entry, entry, symbol, reason, detail)`；保留 `WHOLE_MANUAL` 与 `// MANUAL @` 注释。 |
| `handle_manual_call` | 在 `eax = 0` / tail return 之前发射 `manual_trap(func, insn.ea, ...)`；保留 `// MANUAL @` 与 `placeholder for MANUAL` 注释。 |
| `handle_manual_instruction` | 在零化 GPR 之前发射一次 `manual_trap(func, insn.ea, ...)`；保留零化赋值。 |
| manual 分支（indirect Jcc / UnknownTarget / FlagPrevNoProduce） | 在 `if (false) {}` 之前发射 `manual_trap(func, insn.ea, ...)`。 |
| `clear_pending_with_spots` | 对每个 pending push 发射 `manual_trap(func, entry.push_ea, ...)`（这是主 gap；pending 被清掉）。 |
| `emit_tail_call` 的 manual 路径 | 在 `emit_return_value` 之前发射 `manual_trap`。 |
| `record_gate_diagnostics` / `handle_manual_call` 的 pending push 循环 | **不**单独发射 trap（secondary；call 的 trap detail 已包含 `pending_push=...`）。 |

**为什么 secondary 不单独 trap**：

- `manual_call_args`（7,709 行）是“被 manual call 消费的 push”诊断；call 本身会 trap，
  detail 里带 `pending_push=0x...`。如果在 push 处也 trap，会先报 push 的 reason，掩盖 call 的
  `callee_abi_unsupported`/`call_args_mismatch` 等更具体原因。
- 如果希望“所有 manual.tsv 行都 trap”，可加 `--manual-trap=all` 选项；默认 `primary`。
- 代码体积：primary 约 19k 个 trap 调用；all 约 27k。先按 primary 实现，测量编译时间/二进制大小。

**保留旧文本**：

- `// MANUAL @<spot_ea>` 注释必须保留（`age_engine_body_emit_guard` 的 manual comment coverage 检查）。
- `WHOLE_MANUAL` 注释保留（诊断）。
- `placeholder for MANUAL @...` 注释保留（诊断；guard 不强制，但便于 grep）。
- 零化赋值 / `return {}` 保留在 trap 之后：非运行期 stub 返回后仍执行，保持原语义；
  运行期 `[[noreturn]]` 之后不可达（编译器可能警告 unreachable，但不影响编译；项目未开 `-Werror`）。

### 4.4 非运行期兼容

`render_support_header` 的非运行期分支（`render.cpp:140-305`）新增：

```cpp
inline void manual_trap(std::uint32_t func_ea, std::uint32_t spot_ea,
                        const char* symbol, const char* reason,
                        const char* detail) {
    (void)func_ea; (void)spot_ea; (void)symbol; (void)reason; (void)detail;
}
```

- 不加 `[[noreturn]]`：stub 返回，后面的零化/return 继续执行。
- 运行期分支（`age_engine_generated_runtime.hpp`）是 `[[noreturn]]` 真实现。
- 生成代码**无条件**发射 `rt::manual_trap(...)`；不包 `#ifdef AGE_ENGINE_USE_RUNTIME`。
  这样两种模式文本一致，guard 可检查 trap 调用；非运行期靠 stub 编译。
- `-fsyntax-only` 16 个 part：stub 同签名，编译通过；`manual_trap` 调用参数是字符串字面量，
  没有链接需求。
- `age_engine_body_emit_guard`：`// MANUAL @` 标记仍在；`require_no_manual` 的 auto 函数没有 trap；
  现有断言不受影响。
- `age_engine_body_emit_gen`：输出文本变化；manual comment coverage 仍通过。
- `age_engine_runtime_l0_guard`：运行期 header 定义 `manual_trap`；三个 auto leaf 不触发。
- `age_engine_generated`：16 个 part 编译；`manual_trap` 定义可见。

### 4.5 守卫与测试

- **文本守卫**：合成 manual 函数的 `result.definition` 含 `rt::manual_trap(` 且含 `// MANUAL @`；
  非运行期 support 头含 `inline void manual_trap(`。
- **运行期守卫**（可选）：在子进程里调用一个 manual 函数，期望 abort 且 stderr 含
  `func=0x... spot=0x... reason=...`；父进程检查退出码/信号。
- **语法**：16 个 part `c++ -std=c++20 -fsyntax-only -I generated`。
- **具名 CTest**：`ctest -R '^age-engine-body-emit$'`、`ctest -R '^age-engine-runtime-l0$'`。
- 按 AGENTS §18：只跑改动面的具名测试，不默认跑全量；不默认加 mutation 条目
  （这是 loud-failure 诊断，不是静默语义守卫）。

### 4.6 边界

- `manual_trap` 不是“实现缺失 lowering”的替代；它只是 loud failure。
- 不是所有 `manual.tsv` 行都单独 trap：secondary push 诊断由 primary call trap 的 detail 覆盖。
- 不可达块里的 manual 点不会 trap；这是正确的。
- 非运行期模式仍是 no-op stub；`-fsyntax-only` 不执行。
- `WHOLE_MANUAL` 在函数入口 trap；局部 manual 在 spot EA trap。
- 运行期模式不再有静默 `return {}` / `eax = 0`。

---

## 5. `call_indirect` 与运行期派发

### 5.1 目标分类

`rt::call_indirect<Fn>(target, args...)` 的 `target` 是 guest EA，可能是：

1. **生成函数**：`guest_fn_<EA>`（5,550 组，含 manual 函数；manual 函数内部会 trap）。
2. **静态 import thunk**：如 `0x005C34E6`（`j_CreateSemaphoreA`），生成函数 body 是
   `return rt::shim_CreateSemaphoreA(...)`。
3. **IAT 槽值**：boot 时 materialize 成 thunk EA（或 stub EA）。
4. **动态 `GetProcAddress` 返回值**：shim stub 页里的 EA。
5. **回调**：shim 收到的 guest 函数指针，通常是生成函数 EA。
6. **未知**：loud trap。

### 5.2 生成函数表

- 新增生成物 `dispatch.cpp`（或 `dispatch_table.inc`），由 `body_emit_gen` 输出：
  ```cpp
  namespace age::generated {
  struct GuestFunctionEntry { std::uint32_t ea; void* fn; };
  const GuestFunctionEntry kGuestFunctions[] = {
      {0x00401000u, reinterpret_cast<void*>(&guest_fn_00401000)},
      ...
  };
  const std::size_t kGuestFunctionCount = ...;
  }
  ```
- 按 EA 排序；`call_indirect` 二分查找。
- 包含全部 5,550 个函数（含 manual）；manual 函数被调用时在其内部 trap。
- 函数指针转换：`void*` ↔ 函数指针在 Windows/macOS 上可用；也可用 `using GenericFn = void (*)();`
  中转，避免 `-Wpedantic` 警告。
- `call_indirect<Fn>` 保持现有签名（guard 的文本断言依赖它）：
  ```cpp
  template <class Fn, class... Args>
  std::invoke_result_t<Fn, Args...> call_indirect(std::uint32_t target, Args... args) {
      if (auto* fn = find_guest_function(target)) {
          return reinterpret_cast<Fn*>(fn)(args...);
      }
      if (auto* shim = find_shim_stub(target)) {
          // pack args; check arity/return kind; call trampoline
      }
      detail::generated_runtime_abort("call_indirect: unknown target", target);
  }
  ```
- 返回类型支持：M1 先支持 `std::uint32_t` 与 `void`；`double` / `std::uint64_t` 先 trap
  （`if constexpr` 检查 `std::is_same_v<R, std::uint32_t>` / `std::is_void_v<R>`）。
- 参数：M1 先要求所有 `Args` 可转 `std::uint32_t`；否则 trap。
- 调用点 EA：现有 `call_indirect` 只传 target；M1 先报 target EA，调用点可从
  `indirect_calls.tsv` 反查。后续可加 `call_indirect_at<Fn>(site_ea, target, args...)` 或
  thread-local `g_last_indirect_site`；这会改 guard 文本，单独一轮做。
- 表大小：5,550 × 16 B ≈ 89 KiB；可接受。
- CMake：把 `dispatch.cpp` 加入 `AGE_ENGINE_GENERATED_SOURCES`；`age_engine_generated` 链接。

### 5.3 import stub 页与 shim 表

**静态 import**：

- boot 时对每个 `ImportSlot`，把 `slot_ea` 写成对应生成 thunk 的 EA（`EmitImportThunk` 表：
  `{entry_ea, slot_ea}`）。thunk 函数在生成函数表里，body 调 `rt::shim_<Api>`。
- 若某 slot 没有 thunk，则写 shim stub 页里的 stub EA。
- 这样 IAT 槽值是合法 guest EA；间接调用通过 IAT 时，`call_indirect` 先命中生成函数表，
  调用 thunk，再进 shim。**不需要**为每个静态 import 单独建 stub 表项。

**动态 stub 页**：

- 保留 `0x7FFE1000..0x7FFE2000`（4 KiB，1024 个 4 字节项；可扩到 64 KiB）。
- 每个 stub EA 是页内一个 4 字节槽的地址；`call_indirect` 按范围识别。
- shim stub 表：`{stub_ea, trampoline, arity, return_kind, dll, name}`。
- trampoline 签名：`std::uint32_t (*)(ThreadCtx&, const std::uint32_t* args)`；
  按 arity 调语义层函数。`void`/`double`/`uint64_t` 返回用单独 adapter 或先 trap。
- `GetProcAddress` 动态分配 stub EA；`LoadLibraryA` 返回 fake module handle；
  `GetModuleHandleA` 返回主映像 handle。
- 已知但未实现的函数：返回一个 stub，调用时 trap 并打印 dll/name（loud）。
- 未知函数：按 Windows 语义返回 0 + `SetLastError(ERROR_PROC_NOT_FOUND)`（让 fallback 路径工作）；
  可选 `--trap-unknown-getproc` 改成 trap。
- stub 表项数量：静态 310 + 动态若干；1024 项够 M1/M2；不够时扩页或 fail loud。

**`call_indirect` 顺序**：

1. 查生成函数表（EA 命中 → 调 `guest_fn_*`）。
2. 查 shim stub 表（EA 命中 → 调 trampoline）。
3. 否则 `generated_runtime_abort("call_indirect: unknown target", target)`。

**为什么不用“IAT 槽直接写 shim 函数地址”**：host 函数地址不是 guest EA，guest 代码可能读 IAT
做比较/保存；写 host 指针会违反 I6，且 `call_indirect` 无法从 guest EA 反查。用 thunk EA / stub EA
保持 guest 可见值都是 guest EA。

### 5.4 `GetProcAddress` 动态 stub

- `GetProcAddress(hModule, lpProcName)`：
  1. 从 guest 内存读 name（ANSI）或 ordinal。
  2. 查模块导出表 / shim manifest。
  3. 命中：返回静态 thunk EA（主映像内）或分配动态 stub EA；登记 `{dll, name, trampoline}`。
  4. 未命中：`SetLastError(ERROR_PROC_NOT_FOUND)`；返回 0。
  5. `--trace-shim` 时打印请求。
- `LoadLibraryA/W`：fake module handle（`HandleTable` 或 `ModuleTable`）；记录 DLL 名；
  未知 DLL 返回 0 + last error。
- `FreeLibrary`：fake handle；no-op。
- `GetModuleHandleA/W`：主映像 handle（如 `0x00400000` 或 handle 表值）；已加载模块 handle。
- 动态 stub 的 `Fn` 类型来自调用点推断；trampoline 检查 arity/return kind；不匹配时 trap 并打印
  dll/name/expected/actual。这是 M2 的主要风险点。

### 5.5 回调与线程

- `call_guest<Fn>(ea, args...)`：与 `call_indirect` 同一张表；shim 用它调 WndProc、EnumWindows
  回调、SetTimer 回调、CreateThread 入口。
- `CreateThread`：分配 `ThreadCtx` + `HostStack`；Windows 上 host 线程从 OS 栈启动，入口切到 arena 栈；
  POSIX 上 pthread 栈直接在 arena；调用 guest start routine（参数是 guest EA）；返回 handle。
- `WaitForSingleObject` / `WaitForMultipleObjects`：条件变量；不持 runtime 锁跨 guest 回调。
- `ThreadCtx.message_queue`：per-thread 消息队列；`GetMessageA`/`PeekMessageA` 用。
- `ExitThread` / `ExitProcess`：终止；`ExitProcess` 不返回穿过栈切换。
- `TlsAlloc`/`TlsGetValue`/`TlsSetValue`：`ThreadCtx.tls_values`；镜像 guest TEB `TlsSlots`。
- `GetLastError`/`SetLastError`：`ThreadCtx.last_error`；镜像 guest TEB `LastErrorValue`。
- `RaiseException`/SEH：M1 不建模；先 trap/stub；后续再做。

### 5.6 最小策略与后续

- **M1 最小**：生成函数表 + 静态 import thunk IAT materialization；`call_indirect` 支持
  `uint32_t`/`void` 返回、`uint32_t` 参数；未知目标 trap。动态 `GetProcAddress` 先返回 0 或
  trap stub（按需）。
- **M2**：完整 shim trampoline 表；`GetProcAddress` 动态 stub；回调；线程。
- **后续**：调用点 EA 诊断；`double`/`uint64_t` 返回 adapter；vtable/对象不需要专门建模
  （vtable 只是 guest 内存里的函数指针，走函数表）。
- **风险**：间接调用点的 `Fn` 类型是推断的；签名不匹配会破坏 host 栈。loud trap 是安全网；
  首跑会暴露。`GetProcAddress` 动态调用点的签名尤其不确定；trampoline 要检查 arity/return kind。
- **风险**：函数指针 cast 的 UB；用 generic function pointer 中转；Windows/macOS 实测。

---

## 6. 首批 WinAPI Shim 路线图

### 6.1 manifest 读数（2026-12-22 快照）

`apps/age-engine/shim/generated/manifest.tsv`：310 个 slot。

| disposition | 数量 |
|---|---|
| `semantic` | 288 |
| `fixed_stdcall` | 21 |
| `cdecl_varargs` | 1 |

DLL 分布（前 12）：KERNEL32 145、USER32 62、GDI32 23、WINMM 20、d3dx9_43 19、ole32 9、
MF 7、MFPlat 6、ADVAPI32 5、OLEAUT32 3、VERSION 3、d3d9 2。

- `win32_shims.hpp` 的 machine wrapper 调
  `age::runtime::win32::<dll>::<Api>(current_thread(), args...)`。
- `win32_shim_stubs.cpp` 目前为所有 semantic 声明提供 loud-trap 定义。
- `gen_win32_shims.py` 生成这些文件；`--check` 校验字节一致。

### 6.2 WinMain 首撞点（实测生成代码 + .lst）

`_WinMain@16`（`0x004BA890`）的源码顺序（生成代码 `functions_10.cpp`）：

| 顺序 | EA | 调用 | 说明 |
|---|---|---|---|
| 1 | `0x004BA8F5` | `call j_CreateSemaphoreA`（thunk `0x005C34E6`） | **首个 shim**；slot `0x0051D210` |
| 2 | `0x004BA91F` | `call GetLastError` | slot `0x0051D160` |
| 3 | `0x004BA95D` | `call CoInitialize` | slot `0x0051D500` |
| 4 | `0x004BA991` | `push offset IconName` | **首个 manual 点**：`call_args_unconsumed` / `push_surplus` |
| 5 | `0x004BA99C` | `call sub_48E620` | `callee_abi_unsupported`；`sub_48E620` 是 `__thiscall` 分发器 |
| 6 | `0x0048E62C` | `jmp eax`（在 `sub_48E620` 内） | `indirect_jump`；真正的语义 gap |
| 7 | `0x004BA9A8` | `call esi`（`LoadIconA`） | 之后 |
| 8 | `0x004BA9CF` | `call LoadCursorA` | slot `0x0051D3C0` |
| 9 | `0x004BA9EF` | `call GetStockObject` | slot `0x0051D05C` |

- `sub_48E620` 的生成代码：
  ```cpp
  if (rt::rd32(ecx + 4) != 0) {
      eax = rt::rd32(ecx + 8);
      // MANUAL @0x0048E62C jmp: indirect_jump
      return eax;   // 目前是静默返回 target EA；manual_trap 后会在 0x48E62C abort
  }
  ```
- 所以首跑顺序是：`CreateSemaphoreA` shim trap → `GetLastError` → `CoInitialize` →
  `0x004BA991` manual trap（如果前 3 个 shim 已实现）。**首个 manual trap 是 codegen gap，
  不是 shim**；要过它，需要支持 `sub_48E620` 的 indirect tail jump（或加 override）。
- 首个“通过 guest 指针写 host local”的 shim 是 `GetSystemTimeAsFileTime`（被
  `__security_init_cookie` 和 user initializer `0x004EE07A` 调用）；它写 `rt::addr32(&local_08)`，
  是栈切换的早期验证点。

### 6.3 批次

> 顺序由 boot trace 决定；以下是基于 WinMain 首撞点与 manifest 的起始批次，不是硬编码清单。

**Batch 0（M1，到首个 manual trap）**

- `CreateSemaphoreA`（`0x0051D210`）
- `GetLastError`（`0x0051D160`）
- `CoInitialize`（`0x0051D500`）

**Batch 1（M1/M2，WinMain 启动设置）**

- kernel32：`SetLastError`、`CloseHandle`、`GetModuleHandleA/W`、`GetModuleFileNameA/W`、
  `GetCommandLineA/W`、`GetStartupInfoW`、`GetProcessHeap`、`HeapAlloc`、`HeapFree`、`HeapReAlloc`、
  `HeapSize`、`VirtualAlloc`、`VirtualFree`、`VirtualProtect`、`TlsAlloc`、`TlsFree`、
  `TlsGetValue`、`TlsSetValue`、`GetCurrentThreadId`、`GetCurrentProcessId`、`GetCurrentThread`、
  `GetCurrentProcess`、`QueryPerformanceCounter`、`QueryPerformanceFrequency`、`GetTickCount`、
  `GetSystemTimeAsFileTime`、`GetSystemTime`、`GetLocalTime`、`IsProcessorFeaturePresent`、
  `SetUnhandledExceptionFilter`、`GetSystemInfo`、`GetVersion`、`GetVersionExA`、`GetACP`、
  `GetOEMCP`、`MultiByteToWideChar`、`WideCharToMultiByte`、`GetStringTypeW`、`GetLocaleInfoA/W`、
  `IsValidLocale`、`EnumSystemLocalesA`、`GetEnvironmentStringsA/W`、`FreeEnvironmentStringsA/W`、
  `GetEnvironmentVariableA/W`、`GetCurrentDirectoryA/W`、`SetCurrentDirectoryA/W`、
  `GetFileAttributesA/W`、`CreateFileA/W`、`ReadFile`、`WriteFile`、`SetFilePointer`、
  `SetFilePointerEx`、`GetFileSize`、`GetFileSizeEx`、`FlushFileBuffers`、`FindFirstFileA/W`、
  `FindNextFileA/W`、`FindClose`、`GetFullPathNameA/W`、`GetTempPathA/W`、
  `GetWindowsDirectoryA/W`、`GetSystemDirectoryA/W`、`LoadLibraryA/W`、`GetProcAddress`、
  `FreeLibrary`、`Sleep`、`DeleteFileA`、`GetAsyncKeyState`、`DrawMenuBar`、`SetTimer`、
  `CoUninitialize`。
- user32：`LoadIconA`、`LoadCursorA`、`GetStockObject`（GDI32）、`GetSystemMetrics`、
  `GetCursorPos`、`SetCursor`、`ShowCursor`、`SetCapture`、`ReleaseCapture`、`GetFocus`、
  `SetFocus`、`GetActiveWindow`、`SetActiveWindow`、`GetForegroundWindow`、`SetForegroundWindow`、
  `GetDesktopWindow`、`GetParent`、`GetWindow`、`GetWindowTextA`、`SetWindowTextA`、
  `GetClassNameA`、`FindWindowA`、`EnumWindows`、`GetWindowThreadProcessId`、`IsWindow`、
  `IsWindowVisible`、`IsIconic`、`IsZoomed`、`SendMessageA`、`PostMessageA`、`CallWindowProcA`、
  `SetWindowsHookExA`、`UnhookWindowsHookEx`、`CallNextHookEx`、`GetMessagePos`、`GetMessageTime`、
  `GetDoubleClickTime`、`GetCaretBlinkTime`、`CreateDialogParamA`、`DialogBoxParamA`、`EndDialog`、
  `GetDlgItem`、`SetDlgItemTextA`、`GetDlgItemTextA`、`SendDlgItemMessageA`、`GetDlgItemInt`、
  `SetDlgItemInt`、`CheckDlgButton`、`IsDlgButtonChecked`、`EnableWindow`、`MessageBoxA/W`、
  `wsprintfA`。

**Batch 2（M2，窗口/消息循环）**

- `RegisterClassExA`、`CreateWindowExA`、`ShowWindow`、`UpdateWindow`、`GetMessageA`、
  `PeekMessageA`、`TranslateMessage`、`DispatchMessageA`、`DefWindowProcA`、`PostQuitMessage`、
  `DestroyWindow`、`SetWindowLongA`、`GetWindowLongA`、`SetWindowPos`、`MoveWindow`、
  `GetClientRect`、`GetWindowRect`、`AdjustWindowRect`、`SetTimer`、`KillTimer`、`LoadIconA`、
  `LoadImageA`、`LoadBitmapA`、`LoadMenuA`、`GetSystemMetrics`、`GetDC`、`ReleaseDC`、
  `BeginPaint`、`EndPaint`、`InvalidateRect`、`ValidateRect`、`GetCursorPos`、`SetCursor`、
  `ShowCursor`、`SetCapture`、`ReleaseCapture`、`GetAsyncKeyState`、`GetKeyState`、
  `GetKeyboardState`、`MapVirtualKeyA`、`GetFocus`、`SetFocus`、`GetActiveWindow`、
  `SetActiveWindow`、`GetForegroundWindow`、`SetForegroundWindow`、`GetDesktopWindow`、
  `GetParent`、`GetWindow`、`GetWindowTextA`、`SetWindowTextA`、`GetClassNameA`、`FindWindowA`、
  `EnumWindows`、`GetWindowThreadProcessId`、`IsWindow`、`IsWindowVisible`、`IsIconic`、
  `IsZoomed`、`SendMessageA`、`PostMessageA`、`CallWindowProcA`、`SetWindowsHookExA`、
  `UnhookWindowsHookEx`、`CallNextHookEx`、`GetMessagePos`、`GetMessageTime`、
  `GetDoubleClickTime`、`GetCaretBlinkTime`、`CreateDialogParamA`、`DialogBoxParamA`、`EndDialog`、
  `GetDlgItem`、`SetDlgItemTextA`、`GetDlgItemTextA`、`SendDlgItemMessageA`、`GetDlgItemInt`、
  `SetDlgItemInt`、`CheckDlgButton`、`IsDlgButtonChecked`、`EnableWindow`、`MessageBoxA/W`、
  `wsprintfA`。

**Batch 3（M2/M3，GDI/字体/文本）**

- `CreateCompatibleDC`、`CreateDIBSection`、`CreateBitmap`、`CreateFontIndirectA`、`SelectObject`、
  `DeleteObject`、`DeleteDC`、`GetTextExtentPoint32A`、`GetTextMetricsA`、`GetGlyphOutlineA`、
  `TextOutA`、`SetTextColor`、`SetBkMode`、`SetBkColor`、`GetStockObject`、`CreateRectRgn`、
  `CombineRgn`、`PtInRegion`、`GetRegionData`、`GetRgnBox`、`CreatePolygonRgn`、
  `CreateEllipticRgnIndirect`、`GetCurrentObject`、`GetObjectA`、`BitBlt`、`StretchBlt`、
  `SetDIBitsToDevice`、`StretchDIBits`、`CreatePalette`、`SelectPalette`、`RealizePalette`、
  `GetDeviceCaps`、`GetSystemPaletteEntries`、`CreateICA`、`EnumFontFamiliesExA`、
  `AddFontMemResourceEx`、`RemoveFontMemResourceEx`、`GetFontData`。

**Batch 4（M3，D3D9/D3DX/COM/音频）**

- `Direct3DCreate9`、`Direct3DCreate9Ex`、`D3DXCreateEffectFromResourceA`、
  `D3DXCreateTextureFromFileInMemory`、`D3DXMatrix*`、`D3DXFrameFind`、
  `D3DXLoadMeshHierarchyFromXInMemory`、`D3DXComputeNormals`、`D3DXLoadSurfaceFromSurface`、
  `D3DXCreateTexture`、`D3DXCreateSprite`、`D3DXVec*`、`CoCreateInstance`、`CoTaskMemAlloc/Free`、
  COM `QueryInterface`/`AddRef`/`Release`（vtable 派发）、`DirectSoundCreate8`、`DirectDrawCreateEx`、
  `waveOutOpen`、`waveOutWrite`、`waveOutReset`、`waveOutClose`、`timeGetTime`、`mciSendStringA`。

**Batch 5（M3+，线程/SEH/CRT）**

- `CreateThread`、`WaitForSingleObject`、`WaitForMultipleObjects`、`Sleep`、
  `InitializeCriticalSection`、`EnterCriticalSection`、`LeaveCriticalSection`、
  `DeleteCriticalSection`、`CreateEventA`、`SetEvent`、`ResetEvent`、`CreateMutexA`、
  `ReleaseMutex`、`Interlocked*`、`RaiseException`、`SetUnhandledExceptionFilter`、
  `UnhandledExceptionFilter`、`GetCurrentThread`、`GetCurrentProcess`、`DuplicateHandle`、
  `GetThreadContext`、`SetThreadContext`、`SuspendThread`、`ResumeThread`、`TerminateThread`、
  `ExitThread`、`ExitProcess`、`GetExitCodeThread`、`GetExitCodeProcess`、`TlsAlloc`/`TlsFree`/
  `TlsGetValue`/`TlsSetValue`、`FlsAlloc`/`FlsGetValue`/`FlsSetValue`/`FlsFree`、
  `GetLastError`/`SetLastError`。

### 6.4 shim 实现落点与生成器改动

**问题**：`win32_shim_stubs.cpp` 为所有 semantic 声明提供定义；如果另写真实实现，会重复符号。

**建议**：

1. 新增 `apps/age-engine/shim/implemented.tsv`：
   ```text
   slot_ea	dll	import_key	impl_file	note
   0x0051D210	KERNEL32.dll	CreateSemaphoreA	src/shim/win32/kernel32.cpp	...
   ```
2. `gen_win32_shims.py` 增加 `--implemented <tsv>`（默认 `shim/implemented.tsv`）：
   - 校验每个 implemented slot 存在于 manifest，且不是 trap；
   - `render_stubs` 跳过 implemented slot；
   - `--check` 用同一输入校验生成物；
   - `--selftest` 覆盖“跳过 implemented”的行为。
3. 真实实现放 `apps/age-engine/src/shim/win32/<dll>.cpp`，定义
   `age::runtime::win32::<dll>::<Api>(ThreadCtx&, uint32_t...)`，与 `win32_shims.hpp` 声明完全一致。
4. CMake 新增 `age_engine_win32_shims` 静态库（真实实现），链接进 `age_engine_generated`
   （或 `age_engine_runtime`）；`age_engine_win32_shims_stub` 仍提供未实现 slot 的 loud trap。
   两者不能有重复符号；generator 的 skip list 保证。
5. `win32_shim_stubs.cpp` 注释改为“未实现 slot 的 loud trap”。
6. 可选：生成 `win32_shim_dispatch.cpp`（stub EA → trampoline 表）供 `call_indirect` 使用；
   或由 `GetProcAddress` 动态注册。

**语义层实现契约**：

- 签名：`std::uint32_t <Api>(ThreadCtx& thread, std::uint32_t arg0, ...)`；
  `thread.process` 提供 memory/heap/vfs/handles。
- guest 指针：用 `MemoryArena::rd*/wr*`（checked）或 `rt::rd/wr`（fast，仅对已知有效地址）；
  guest 传入的指针必须先验证，避免 host fault。
- 不返回 host 指针；handle 用 `HandleTable`（扩展 tag）；0/0xFFFFFFFF 无效。
- `last_error`：`thread.last_error`；镜像 guest TEB `LastErrorValue`。
- TLS：`thread.tls_values`；镜像 guest TEB `TlsSlots`。
- 字符串：ANSI/UTF-16 → UTF-8；VFS 相对路径；不泄露 host 路径。
- 锁：不持 runtime 锁跨 guest 回调；回调走 `call_guest`。
- 阻塞：`Sleep`/`WaitFor*` 用条件变量；不忙等。
- 返回：32-bit flat；64-bit 返回需要 EDX:EAX 约定（M1 先避开）。
- 日志：默认不周期输出；`--trace-shim` opt-in。

### 6.5 实现契约（摘要）

- 不把 host 指针写进 guest 可见值（I6）。
- 不持锁跨 guest 回调（I7）。
- 所有 guest 内存访问经 arena；不直接 `reinterpret_cast` guest EA 为 host 指针。
- 失败 loud：未实现 shim 的 stub trap、未知 `call_indirect`、manual trap。
- 一次启动只打印一次 readout；不周期输出。

---

## 7. 分阶段实施计划

### M0：堆栈切换 + PE 装载 + `manual_trap`

**任务**：

1. `MemoryArena`：`host_stack` region + `virtual_alloc_host_stack` + 拒绝 guest free/commit；
   guard 页未提交；OS page 对齐。
2. `HostStack`：POSIX `pthread_attr_setstack`；Windows x64 汇编切换 + TEB 更新 + unwind info。
3. `map_pe_image`：headers/sections/BSS/protection；IAT materialization（thunk EA / stub EA）；
   校验 `dynamic_base == false`。
4. guest TEB/PEB/TLS/process params builder；`ThreadCtx.fs_base/gs_base`。
5. `manual_trap`：runtime 实现 + emitter 发射 + 非运行期 stub。
6. boot driver：`run` 子命令、readout、fault handler、`--entry`。
7. 测试：栈切换、`__chkstk`、guard、TEB、PE 映射、manual trap。

**验收**：

- `age-engine run --entry ea --entry-ea 0x004EDA71` → `WHOLE_MANUAL` trap：
  `func=0x004EDA71 symbol=___tmainCRTStartup spot=0x004EDA71 reason=frame_modified ...`。
- `age-engine run --entry winmain` → 首个 shim trap：
  `slot=0x0051D210 dll=KERNEL32.dll import=CreateSemaphoreA symbol=CreateSemaphoreA`。
- 栈切换测试：`&local` 在 arena；`rt::addr32` round-trip；`__chkstk` 大帧；guard fault；
  TEB 字段；返回后恢复。
- PE 映射测试：headers/sections/BSS/IAT；`image_base=0x00400000`；无重定位。
- `-fsyntax-only` 16 个 part；`age-engine-body-emit`；`age-engine-runtime-l0`。

**风险**：Windows unwind/SEH；host 栈布局；macOS pthread guard；TEB 偏移。

### M1：首个启动试跑与首撞点

**任务**：

1. 实现 Batch 0 shim：`CreateSemaphoreA`、`GetLastError`、`CoInitialize`。
2. 跑 `_WinMain@16`；捕获首个 manual trap（`0x004BA991`）。
3. 修首个 manual gap：`sub_48E620` 的 indirect tail jump（`0x0048E62C`）——让 emitter 支持
   typed `call_indirect` tail jump，或加 ABI override；不要用 native override。
4. 继续按 trace 补 shim（Batch 1）与 manual 点。
5. 可选：`__security_init_cookie`；static-init-lite（4 个 user initializer + auto C init）。
6. 加 `--trace-shim` / `--trace-manual` 诊断。

**验收**：

- 首个 manual trap 消息含精确 `func`/`symbol`/`spot`/`reason`/`detail`。
- 首个 shim trap 消息含 slot/dll/import/symbol。
- 栈切换在真实 WinMain 路径上验证（`GetSystemTimeAsFileTime` 写 host local）。
- 无静默 zero；所有 manual 点 loud。

**风险**：首个 manual gap 是 codegen 问题，不是 shim；`sub_48E620` 的 ABI/签名需要确认；
`__security_init_cookie` 依赖 5 个 shim。

### M2：首批核心 kernel32/user32 shim

**任务**：

1. Batch 1/2 shim；`shim/implemented.tsv` + generator skip list + 真实实现库。
2. `HandleTable` 扩展 tag；`GuestHeap`/`VirtualAlloc`；VFS 路径；TLS/last_error 镜像。
3. 窗口/消息循环：`RegisterClassExA`、`CreateWindowExA`、`GetMessageA`、`DispatchMessageA`、
   `DefWindowProcA`、`PostQuitMessage`；`MessageQueue`。
4. 回调：`call_guest`；`WndProc`、`SetTimer`、`EnumWindows`。
5. GDI Batch 3（字体/文本/区域/位图）。
6. `GetProcAddress` 动态 stub；`LoadLibraryA` fake module。

**验收**：

- `RegisterClassExA` / `CreateWindowExA` 返回 handle；`GetMessageA` 循环运行；
  `DispatchMessageA` 调 WndProc；无 shim stub trap（boot 路径）。
- 首个窗口/消息循环可达；不要求完整渲染。

**风险**：窗口消息语义；GDI 对象生命周期；`GetProcAddress` 动态签名；线程/消息队列。

### M3+：GDI/字体/文本、D3D9/D3DX/COM/音频、线程/SEH/CRT

- Batch 4/5；`CreateThread` + `HostStack` per thread；SEH；CRT startup；完整静态初始化。
- 长期：PE entry `start` → `__tmainCRTStartup`；完整 CRT。

---

## 8. 测试与验证命令

> 以下是实现后要跑的命令；本轮只读设计，**没有运行**。按 AGENTS §18，只跑改动面的具名测试，
> 不默认跑全量。

```bash
# 16 个 part 语法检查（非运行期）
for f in apps/age-engine/generated/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I apps/age-engine/generated "$f" || exit 1
done

# 具名 CTest
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
ctest --test-dir apps/age-engine/out -R '^age-engine-runtime-l0$' --output-on-failure

# shim 生成物一致性
python3 apps/age-engine/scripts/gen_win32_shims.py --check

# 重新生成 body 输出（改 emitter 后）
bash apps/age-engine/scripts/regenerate.sh

# 启动试跑（实现后）
apps/age-engine/out/bin/age-engine run \
  --exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --install dist/install \
  --appdata .tmp/age-engine-appdata \
  --entry winmain
```

- 新增 `age-engine-boot-smoke`（可选）：合成 PE/合成入口，验证栈切换 + manual trap + PE 映射。
- 不默认加 mutation 条目；loud-failure 诊断不是静默语义守卫。

---

## 9. 开放问题

1. **host 栈布局 vs guest 栈布局**：`&argN` / `&local_xx` 的跨 slot 指针算术不保证正确；
   首跑观察，必要时把 address-taken 参数/局部放进 guest frame。
2. **Windows unwind/SEH 跨切换**：需要 unwind info；M0/M1 避免 host 异常；guest SEH 未建模。
3. **CRT 启动**：`__tmainCRTStartup` / `__SEH_prolog4` / `_initterm_e` / `__cinit` 仍 manual；
   M2 再切 PE entry。
4. **静态初始化**：4 个 user initializer + C init 表；M1 可先跳过，M1.5/M2 补。
5. **`GetProcAddress` 动态签名**：调用点推断的 `Fn` 可能与实际 API 不匹配；trampoline 检查。
6. **64-bit / double 返回**：M1 先 trap；后续 adapter。
7. **线程/SEH/TLS 镜像**：`CreateThread`、`ThreadCtx` 扩展、guest TEB 同步。
8. **KUSER_SHARED_DATA**：是否映射、哪些字段。
9. **ASan/TSan**：4 GiB mmap + 栈切换的兼容性。
10. **Linux**：`pthread_attr_setstack` 的 `PTHREAD_STACK_MIN`/guard 行为需另测。
11. **Windows x86 host**：TEB 偏移不同；本轮不覆盖。

---

## 附录 A：关键 EA / 符号表

| EA | 符号 | 状态/说明 |
|---|---|---|
| `0x00400000` | image base | PE32；`SizeOfImage=0x1C4000` |
| `0x004EDBDE` | `start` | PE entry；`emitted_auto`；调 `__security_init_cookie` + `__tmainCRTStartup` |
| `0x004EDA71` | `___tmainCRTStartup` | `WHOLE_MANUAL`（`frame_modified` @`0x004EDBB4`） |
| `0x004F1230` | `__SEH_prolog4` | `WHOLE_MANUAL`（`frame_modified`） |
| `0x004EE130` | `__initterm_e` | `emitted_local_manual`（`indirect_target_ambiguous`） |
| `0x004EE154` | `__cinit` | `emitted_local_manual`（`pop_without_push`） |
| `0x004EE32B` | `_exit` | manual |
| `0x004EE357` | `__cexit` | manual |
| `0x004EE375` | `__amsg_exit` | manual |
| `0x005044C4` | `___security_init_cookie` | `emitted_auto`；依赖 5 个 shim |
| `0x004BA890` | `_WinMain@16` | `emitted_local_manual`；99 个 manual spot；首个 `0x004BA991` |
| `0x0048E620` | `sub_48E620` | `emitted_local_manual`；`indirect_jump` @`0x0048E62C` |
| `0x0051D210` | `CreateSemaphoreA` slot | 首个 shim；thunk `0x005C34E6`；call site `0x004BA8F5` |
| `0x0051D160` | `GetLastError` slot | 第二个 shim；call site `0x004BA91F` |
| `0x0051D500` | `CoInitialize` slot | 第三个 shim；call site `0x004BA95D` |
| `0x0051D3C0` | `LoadCursorA` slot | 之后 |
| `0x0051D05C` | `GetStockObject` slot | 之后 |
| `0x0051D230` | `GetStartupInfoW` slot | CRT startup 用 |
| `0x0051D234` | `HeapSetInformation` slot | CRT startup 用 |
| `0x0051D568..0x0051D588` | C++ init table | 7 个非空项 |
| `0x0051D520..0x0051D564` | C init table | 16 个非空项 |
| `0x004EE07A` | user initializer | `GetSystemTimeAsFileTime`；写 `0x0055E418/0x0055E41C` |
| `0x004F110F` | user initializer | `IsProcessorFeaturePresent(0xA)`；写 `0x0055F2E8` |
| `0x004F1644` | user initializer | `IsProcessorFeaturePresent(0xA)`；写 `0x0055F2E4` |
| `0x00503DFE` | user initializer | `SetUnhandledExceptionFilter(0x00503DBC)` |
| `0x004E86D0` | `__onexitinit` | manual |
| `0x004EDE91` | `__initstdio` | manual |
| `0x004F3EC2` | `__initmbctable` | manual |
| `0x005C34E6` | `j_CreateSemaphoreA` | import thunk；生成函数调 `rt::shim_CreateSemaphoreA` |
| `0x005C34FE` | `j_GetSystemTimeAsFileTime_1` | `__security_init_cookie` 用 |
| `0x005C308A` | `j_GetCurrentProcessId` | `__security_init_cookie` 用 |
| `0x005C3270` | `j_GetCurrentThreadId_15` | `__security_init_cookie` 用 |
| `0x005C3090` | `j_QueryPerformanceCounter` | `__security_init_cookie` 用 |

## 附录 B：证据命令与读数（2026-12-22 快照）

**PE 事实**（Python 读 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`）：

```text
image_base=0x400000 entry_rva=0xedbde entry_ea=0x4edbde size_of_image=0x1c4000
size_of_headers=0x400 dll_chars=0x8100 (DYNAMIC_BASE clear)
stack_reserve=0x100000 stack_commit=0x1000
heap_reserve=0x100000 heap_commit=0x1000
```

**生成物读数**（`apps/age-engine/generated/`，随重生成变化）：

```text
manifest.tsv: 5550 rows
  emitted_auto 3025 / emitted_local_manual 2250 / manual_function 275
manual.tsv: 27647 rows
  placeholder 15046 / manual_call_args 7709 / call_skipped 4292 /
  manual_branch_not_taken 325 / whole_function 275
incompatible.tsv: 4292 rows (call 2992 / tail_jmp 756 / indirect_call 544)
indirect_calls.tsv: 4432 rows
  auto_inferred 3888 / manual_ambiguous 323 / manual_unsupported 221
WHOLE_MANUAL defs: 275
placeholder for MANUAL lines: 7628
MANUAL markers: 27647
rt::addr32: 2438 (local 1719 / arg 719)
```

**shim manifest**（`apps/age-engine/shim/generated/manifest.tsv`）：

```text
310 rows: semantic 288 / fixed_stdcall 21 / cdecl_varargs 1
KERNEL32 145, USER32 62, GDI32 23, WINMM 20, d3dx9_43 19, ole32 9,
MF 7, MFPlat 6, ADVAPI32 5, OLEAUT32 3, VERSION 3, d3d9 2
```

**macOS arm64 pthread 探针**（`/tmp/bootstack-probe`，未入库；macOS 26.3.1 / arm64）：

```text
page=16384
setstack(page-aligned 8MiB)=0; pthread_create=0; worker sp inside=1
setstack(base+1, 8MiB-1)=22 (EINVAL)
setstack(base, 8MiB-1)=22; setstack(base, 8MiB-16)=22
setstack(base+16, 8MiB-16)=22
setguardsize(0)=0; getguardsize=0
default guard=16384; user-stack region prot=3 (RW) throughout (guard ignored)
64KiB/1MiB/8MiB page-aligned stacks accepted
```

**参考**（外部资料，仅作 TEB/`__chkstk` 布局依据；实现时以本地 `static_assert` + 运行时核对为准）：

- koffi `win32.hh` TEB offsets: <https://cdn.jsdelivr.net/npm/koffi@3.3.6/src/koffi/src/win32.hh>
- Vergilius `_TEB` x64: <https://www.vergiliusproject.com/kernels/x64/windows-8.1/update-1/_TEB>
- StackOverflow custom stack / `DeallocationStack`: <https://stackoverflow.com/questions/78317328>
- StackOverflow `__chkstk`: <https://stackoverflow.com/questions/8400118>
- macOS `man 3 pthread_attr_setstack`（本机）。

---

## 附录 C：首跑预期输出（实现后）

```text
$ apps/age-engine/out/bin/age-engine run \
    --exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
    --install dist/install --appdata .tmp/age-engine-appdata --entry winmain
[age-engine] exe=... sha256=...
[age-engine] image_base=0x00400000 entry=0x004EDBDE size_of_image=0x001C4000
[age-engine] arena base=0x... stack=[0x70004000,0x70800000) guard=0x70000000
[age-engine] guest teb=0x30000000 peb=0x30001000 heap=[0x10000000,0x20000000)
[age-engine] entry=winmain ea=0x004BA890
age-engine win32 shim stub trap: slot=0x0051D210 dll=KERNEL32.dll import=CreateSemaphoreA symbol=CreateSemaphoreA
```

实现 Batch 0 后：

```text
age-engine MANUAL trap: func=0x004BA890 symbol=_WinMain@16 spot=0x004BA991 reason=call_args_unconsumed detail=consumed by manual call @0x004BA99C call
```

修 `sub_48E620` 的 indirect tail jump 后，继续到 `LoadIconA` / `LoadCursorA` / `GetStockObject` 等。
