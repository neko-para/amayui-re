# CTX — 交接快照（2026-12-23 · macOS arm64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（2026-12-22 Windows x64 `ad38f965` 快照）已整体替换。
> 代码基线：`79f7b136`（`feat(age-engine): implement CRT heap, startup info, and module handle KERNEL32 shims`）；HEAD `f0669f87`（含 `chore: add saves`），工作树干净，**未 push**。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `/Users/nekosu/Documents/Projects/amayui-re`（`main`，macOS arm64，单工作树），最新代码基线 `79f7b136`。 |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja + AppleClang + vcpkg Zydis 4.1.1；预设 `macos-arm64`）。不要新建 `out-*`。 |
| 当前实现（codegen） | body C++ emitter（S1a–S2c-r2 + P1a/P1b/P1c + 全量返回值推断接线 & Double 调用写回 `fp<depth>` + `REGS st0` 入参 ABI & `<cmath>` x87 机械指令 + `EhEbp` write-only `[ebp-0x10]` 解锁 `_WinMain@16` + 局部帧槽提升 `local_<hex>` & `rt::addr32(&local/&argN)` + `StandardEbp` 前导 `push ecx` + MSVC `/GS` cookie 成对 structural 忽略 + `pop_without_push` S2 + `shift_variable` / `atomic_op` / `string_op` 机械 lowering + `__SEH_prolog4`/`__SEH_epilog4` 识别与不可达 `__except` 降级局部 `manual_trap`）。 |
| 当前实现（runtime / boot / shim） | 4 GiB 对齐 OS 虚拟内存 `MemoryArena`（热路径无锁 `fast_rd/fast_wr`，POSIX `mmap`/`mprotect` 16 KiB OS 页聚合保护，Windows `VirtualAlloc` 已实现但未实编）；Win32 对齐地址布局 `address_layout.h`；`boot_loader`（PE 映像映射 + TEB/PEB 初始化）；`arena_stack`（POSIX `pthread_attr_setstack` 将宿主栈落入 arena 使 `rt::addr32` 硬件直通，Windows x64 栈切换已实现未实编）；`rt::manual_trap`（运行期 loud abort）；`shim/contracts/implemented.tsv` 渐进式 shim 替换机制（已实现 **24** 个真 shim：`advapi32` 5 个 + `kernel32` 19 个，`win32_shim_stubs.cpp` 自动跳过剩 304 个 trap）；标准 CRT 启动入口 `age_engine_boot`。 |
| 冻结 / 手写输入 | `apps/age-engine/abi/`：`groups.tsv`（5,550 组）、`group-ranges.tsv`、`manual-overrides.tsv`（含 `RET manual_047 u64`、`REGS manual_089 st0`、`RETEA double` 等）、`import-contracts.tsv`（310 槽）；`apps/age-engine/shim/contracts/implemented.tsv`（24 条）。 |
| 本地生成输出 | `apps/age-engine/generated/`：22 件（16 个 part + `functions.hpp` + `support.hpp` + 4 个 TSV），已 `.gitignore`，默认统一输出到此目录。 |
| 归档与待实施设计 | `docs/05-redesign/2026-12-22-age-engine-progress/`：含最新 manual 普查、x87/call-args/GS-cookie 普查、`boot-runtime-design.md`，以及已完成但尚未实施的两份新设计：`save-push-f-design.md`（F 类保存对）与 `dynamic-call-table-design.md`（`GetProcAddress` + `rt::resolve_fn<Fn>` 统一查表调用）。 |
| 在跑 | 无（已暂停所有后续任务）。 |

## 2. 当前读数（2026-12-23，`79f7b136`，本地 `apps/age-engine/generated/`）

- **5,550 组**；`manifest.tsv` status：`emitted_auto` **3,025**（**54.5%**，相对 `ad38f965` 基线 2,470 净增 **+555**）/ `emitted_local_manual` **2,259** / `manual_function` **266**（较 335 净减 **−69**，含 `_WinMain@16` 与 `___tmainCRTStartup` 解锁）。
- `manual.tsv`：**27,336** 数据行（较 39,632 净减 **−12,296**，−31.0%）；`incompatible.tsv`：**4,287** 数据行；`indirect_calls.tsv`：**4,436** 数据行。
- 非 `u32` 返回签名：`std::uint64_t` **6** 个 + `double` **33** 个（含 `manual_089`/`0x41C300` 等新增 override）；`shift_variable` **0**、`atomic_op` **0**、`string_op` **6**、`arg_address_taken` **236**、`fp_or_vector` **2,442**（x87 栈高不确定 4,896 → 1,320）。
- 局部变量提升：`local_<hex>` 提升 **1,100+** 函数，`FrameScope` 压至 **578** 函数，`rt::addr32` **2,438** 处；`rt::manual_trap` **14,391** 处。
- WinAPI shim：`implemented.tsv` **24** 个真实现 + `win32_shim_stubs.cpp` **304** 个 trap（`gen_win32_shims.py --check` byte-identical，`--selftest` 178 checks 通过）。
- 具名 CTest：`age-engine-body-abi` / `age-engine-body-emit` / `age-engine-runtime-l0` **3/3 passed**；16/16 分片非运行期 `-fsyntax-only` 通过。

## 3. 标准 CRT 启动实跑进度（`age_engine_boot`）

```bash
apps/age-engine/out/bin/age_engine_boot corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
```

- **地址布局**：`image_base=0x00400000`（PE `[0x00400000, 0x10000000)`）、动态 `VirtualAlloc`=`[0x10000000, 0x70000000)`（`GuestHeap` `[0x10000000, 0x20000000)`）、Arena 宿主栈 `[0x7E004000, 0x7E404000)`（guard `0x7E000000`）、`TEB=0x7FFDE000` / `PEB=0x7FFDF000`。
- **已跑通**：`0x004EDBDE (start)` → `__security_init_cookie (0x005044C4)`（完整返回）→ `___tmainCRTStartup (0x004EDA71)`（依次跑通 `GetStartupInfoW` → `HeapSetInformation` → `HeapCreate` → `GetModuleHandleW`）→ 进入 `__mtinit (0x004F0CE5)`。
- **当前精确停点**（exit 134）：
  ```text
  age-engine manual trap: func=0x004F0CE5 spot=0x004F0D0F mnemonic=call reason=indirect_target_args_mismatch
  ```
  - 根因：`__mtinit`（frameless）中 `0x004F0D02 push esi` 未被识别为 callee-saved 保存对，混入 `GetProcAddress`（2 槽）的 `pending` 栈（`pending=3 != 2`）；紧随其后 `0x004F0E04/0E06` 与 `0x004F0E33/0E35` 还有 `DecodePointer` + `call eax`（`FlsAlloc`/`FlsSetValue`）。

## 4. 核心架构裁决（2026-12-22/23 更新）

- **4 GiB 对齐 OS 虚拟内存直访**：废除软页表与热路径锁，`rt::rd/wr` 直接无锁访存 `base_ + address`；宿主线程栈通过 `arena_stack` 落入 arena 区间，使 `rt::addr32(&local/&argN)` 与 `rt::rd/wr` 硬件直通。
- **统一查表调用 `rt::resolve_fn<Fn>(target)(args...)`（已定设计，待实施）**：废弃 `rt::call_indirect` 黑盒；无论是 `GetProcAddress` 返回的动态 shim 索引（专属区间 `[0x7FFE0000, 0x80000000)`，stride=16，不放机器码）还是 PE `.text` 中的 guest 函数 EA，统一在调用点通过 `rt::resolve_fn<Fn>(target)` 查表 + 不可移除的 ABI 签名校验 abort → 返回强类型 `Fn*` → 直接调用。
- **按标准 CRT 流程启动**：从 PE entry `0x004EDBDE` 逐步推进，不绕过 CRT 直接调 `WinMain`。
- **默认生成目录**：一律输出到 `apps/age-engine/generated/`。
- **渐进式 shim 替换**：通过 `shim/contracts/implemented.tsv` 登记真实现，`gen_win32_shims.py` 自动跳过对应 trap stub。

## 5. 构建 / 验证 / 试跑（macOS arm64）

```bash
# 具名构建与测试（AGENTS.md §18：只跑改动面）
cmake --build apps/age-engine/out --target age_engine_body_abi_guard age_engine_body_emit_gen age_engine_body_emit_guard age_engine_runtime_l0_guard age_engine_boot --parallel 4
ctest --test-dir apps/age-engine/out -R '^(age-engine-body-abi|age-engine-body-emit|age-engine-runtime-l0)$' --output-on-failure

# WinAPI shim 生成与校验
python3 apps/age-engine/scripts/gen_win32_shims.py --check
python3 apps/age-engine/scripts/gen_win32_shims.py --selftest

# 重生成本地 22 件到 apps/age-engine/generated/
bash apps/age-engine/scripts/regenerate.sh

# 标准 CRT 启动试跑
apps/age-engine/out/bin/age_engine_boot corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
```

## 6. 下一步建议（设计均已就绪）

1. **实施 F 类保存对识别**（[`save-push-f-design.md`](docs/05-redesign/2026-12-22-age-engine-progress/save-push-f-design.md)）：在 `structural_analysis()` 末尾新增 token-stack save-pair 恢复 pass，解决 `__mtinit` `0x004F0D02 push esi` 及全量 297 处 F 类参数不匹配（`call_args_mismatch −223`、`indirect_target_args_mismatch −78`、`pop_without_push −575+`）。
2. **实施 `GetProcAddress` + `rt::resolve_fn<Fn>` 统一查表调用**（[`dynamic-call-table-design.md`](docs/05-redesign/2026-12-22-age-engine-progress/dynamic-call-table-design.md)）：替换 `call_indirect` 为 `rt::resolve_fn<Fn>(target)(args...)`，补齐 `lower.cpp` 规则 R1（`stdcall` 消费栈顶 `slots` 项保留外层预压实参）与 R2（同块前序 `call` 视为对 `eax` 的写入），接入 `dynamic_exports.tsv`（`FlsAlloc/GetValue/SetValue/Free`、`EncodePointer`/`DecodePointer`、`GetProcAddress`）与 `guest_dispatch_table.cpp`，打通 `__mtinit` 继续沿 CRT 启动链推进至 `__cinit` / `_WinMain@16`。
3. **Windows 侧兼容性验证**：在 Windows x64 设备上实编并验证 `memory_arena.cpp`（`VirtualAlloc` 4 GiB 对齐保留）与 `arena_stack.cpp`（Windows x64 栈切换）分支。
