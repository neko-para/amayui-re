# CTX — 交接快照（2026-12-22 · Windows x64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（2026-12-21 macOS S2c-r2 快照）已整体替换。
> 代码基线：`ad38f965`（`feat(age-engine): eliminate x87 stack into native double locals and remove x87 stubs`）；`main` 与 `dev` 完全对齐（`0 0`），两棵工作树均干净，**未 push**。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `E:\Projects\amayui-re`（`main`）与 `E:\Projects\amayui-re-dev`（`dev`），Windows x64，`main`/`dev` 已对齐 `ad38f965`。 |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja + clang-cl + vcpkg Zydis 4.1.1；预设 `windows-x64`）。不要新建 `out-*`。 |
| 当前实现（codegen） | body C++ emitter（S1a–S2c-r2 + P1a/P1b/P1c + 返回值机制 S0–S2 + 静态导入/纯 IAT thunk 直调 `rt::shim_<ApiName>` + x87 静态消除为原生 `double fp0..fp7`）。 |
| 当前实现（runtime / shim） | 模块化 OS 状态骨架 `apps/age-engine/src/runtime/`（`os_state`、`guest_heap` O(logN)/O(1)、`handle_table` O(1)、`memory_arena` 两级页表、`vfs` 懒建目录索引+有界正负缓存；尚未接入 `CMakeLists.txt`）；WinAPI shim 骨架生成器 `scripts/gen_win32_shims.py` + `shim/contracts/win32-overrides.tsv` → `shim/generated/`（310/310 正式双层语义骨架，0 trap）。 |
| 冻结 / 手写输入 | `apps/age-engine/abi/`：`groups.tsv`（5,550 组）、`group-ranges.tsv`、`manual-overrides.tsv`（已补 Top 23 高频 callee ABI）、`import-contracts.tsv`（310 槽）。 |
| 本地生成输出 | `apps/age-engine/generated/`：22 件（16 个 part + `functions.hpp` + `support.hpp` + 4 个 TSV）。**已于 `88799e9d` 移出 git 跟踪并加入 `.gitignore`**，本地路径保留以便直接查阅，按需重生成。 |
| 脚本 | `apps/age-engine/scripts/build_import_contracts.py`、`apps/age-engine/scripts/gen_win32_shims.py`、`apps/age-engine/scripts/regenerate.sh`。 |
| 归档 | `docs/05-redesign/2026-12-21-lift-body-codegen/`（`decisions.md`、`design.md`、各阶段报告与普查）。 |
| 在跑 | 无。 |

`generated/` 目前仍是静态可编译快照；`support.hpp` 中的 `rt::shim_*`、`rd/wr`、`call_indirect` 等为空 inline stub，**尚未链接 `src/runtime/` 与真实 WinAPI 实现**。

## 2. 当前读数（2026-12-22，`ad38f965`，本地 `apps/age-engine/generated/`）

- 5,550 组；`manifest.tsv` status：`emitted_auto` **2,470**（44.5%，相对 2026-12-21 基线 1,548 净增 +922）/ `emitted_local_manual` **2,745** / `manual_function` **335**。
- `manual.tsv`：**39,632** 行；`incompatible.tsv`：**4,295** 行（相对基线 8,403 降低 48.9%）；`indirect_calls.tsv`：**4,325** 行。
- 静态导入与纯 IAT thunk 直调：`generated/` 中已直接发射 **1,881 处** `rt::shim_<ApiName>(...)`（含 `CreateFileA`、`SetFilePointerEx` 5 槽、`wsprintfA` cdecl 变参、`D3DXMatrixMultiply` 等 260 个唯一 shim 名，`support.hpp` `missing_decl=0`）；`indirect_jump` 已降至 **115**。
- x87 消除：`support.hpp`（1,513 行）中 `x87_` 声明 **159 → 0**；`functions_*.cpp` 中 `rt::x87_` 调用 **14,119 → 0**；16/16 个分片均有原生 `double fp0..fp7` 浮点降级，高度冲突/负深度/冷门指令 fail-closed。
- WinAPI shim 骨架（`shim/generated/`）：310 槽 = **310** 正式双层语义骨架（288 `ok` + 21 `fixed_stdcall` + 1 `cdecl_varargs`），**0 trap**；`gen_win32_shims.py --check` byte-identical，`--selftest` 147 checks 通过。

## 3. 核心合同 / 新裁决（2026-12-22 更新）

- **无 80-bit 浮点 / 无 x87 软件模拟**：所有 ≥64-bit 浮点数退化为 64-bit `double`；emitter 通过 CFG 静态栈高度分析直接生成 `double fp0..fp7` 与原生算术/`<cmath>`/`fp_sw`，无法静态确定高度时 fail-closed 走 manual。
- **OS 状态管理模型**：采用「宿主显式持有的 `ProcessState`（无 C++ 可变全局单例）+ 每 guest 线程 `ThreadCtx` + `thread_local ThreadCtx*` 仅作查找指针（未绑定硬 abort）」混合模型，按模块独立加锁（`GuestHeap`、`HandleTable`、`MemoryArena`、`Vfs` 各自独立 `std::mutex`，无全局大锁，持锁不阻塞/不回调 guest）。
- **WinAPI Shim 命名与边界**：按符号命名 `rt::shim_<ApiName>`（ordinal 用 `ordinal_NNNN`），`SetFilePointerEx` 按标准 x86 ABI 5 槽，`wsprintfA` 生成为 cdecl 变长调用；语义层显式接 `ThreadCtx&` 且跨平台不依赖 `windows.h`。
- **EH / SEH**：保持完全 fail-closed（正常游玩路径仅唯一退出路径依赖，前期测试不强行翻译异常展开）。
- **生成物不入库**：`apps/age-engine/generated/` 保留在本地路径方便查阅，但已 `.gitignore` 不入 git，仅手写/冻结真源入库。
- **既有红线不变**：无 trampoline/FFI/运行时 EA 解析；不做完整 SSA/phi/points-to/对象布局/jump-table 恢复；不修改 `apps/emulator-lift`；只跑改动面具名测试（`AGENTS.md §18`）。

## 4. 已知局限 / 待接线项

- **`functions.hpp` 返回值目前仍全为 `std::uint32_t`**：返回值识别的**机制层**（`body_abi` 的 `ReturnKind`/`RET`/`RETEA`/`infer_return_kind`、`lower.cpp`/`render.cpp` 的 `u32/u64/double/void` 发射与泛型 `call_indirect`）已落地并通过合成守卫，但**尚未将自动推断接线到 `body_emit_gen.cpp` 全量重生成，也未在 `abi/manual-overrides.tsv` 写入 6 个 `u64` + 27 个 `double` 候选的 `RET`/`RETEA`**；因此全量生成时 `return_kind` 仍为 `Unknown`，默认渲染为 `std::uint32_t`。
- **运行期尚未接入 CMake 与链接**：`src/runtime/*.cpp`（5 个模块）与 `shim/generated/win32_shims.hpp` 已通过独立 `clang-cl /W4` 与 `clang++` 编译及冒烟测试，但尚未写入 `apps/age-engine/CMakeLists.txt`，也尚未联编 `generated/functions_*.cpp`；另外 `rt::frame_base()` 进入运行期前需在生成函数入口补局部 RAII `FrameScope`（不改签名）。
- **剩余 manual 残量**：`manual_function` 335 个（含 `_WinMain@16`，因 `frame_register_read`）与 2,745 个局部 manual 函数暂按策略忽略，后续增量逐个清。

## 5. 构建 / 验证 / 重生成（Windows x64）

```powershell
# 配置与增量构建
cd apps/age-engine
cmake --preset windows-x64
cmake --build out --target age_engine_body_abi_guard age_engine_body_emit_gen age_engine_body_emit_guard age_engine_group_corpus_guard --parallel 4

# 具名测试（只跑改动面）
ctest --test-dir out -R "^age-engine-body-(abi|emit)$" --output-on-failure
ctest --test-dir out -R "^age-engine-group-corpus$" --output-on-failure

# 契约与 WinAPI shim 骨架校验（仓库根目录）
python apps/age-engine/scripts/build_import_contracts.py --check
python apps/age-engine/scripts/build_import_contracts.py --selftest
python apps/age-engine/scripts/gen_win32_shims.py --check
python apps/age-engine/scripts/gen_win32_shims.py --selftest

# 重生成本地 22 件到 apps/age-engine/generated/
apps/age-engine/out/bin/age_engine_body_emit_gen.exe `
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE `
  apps/age-engine/abi/groups.tsv `
  apps/age-engine/generated `
  apps/age-engine/abi/manual-overrides.tsv `
  apps/age-engine/abi/group-ranges.tsv `
  - `
  apps/age-engine/abi/import-contracts.tsv
```

## 6. 下一步建议

1. **接通全量返回值推断与 override**：将 callee+caller 双侧返回值推断接入 `body_emit_gen.cpp`，并在 `abi/manual-overrides.tsv` 补齐已核验的 `u64` / `double` `RET`/`RETEA`，重生成后验证 `functions.hpp` 出现真实 `std::uint64_t` / `double` 签名。
2. **CMake 联编与 L0 叶子运行期闭环**：将 `src/runtime/*.cpp`、`shim/generated/win32_shims.hpp` 与 `generated/functions_*.cpp` 接入 `apps/age-engine/CMakeLists.txt`，为 `frame_base()` 补局部 `FrameScope`，跑通首个 `emitted_auto` 叶子函数真实执行校验。
3. **增量清 manual**：按需推进 `pop_without_push` S2、`frame_register_read`（解锁 `WinMain`）等剩余高杠杆项。

## 7. 文档 / 路径索引

- 实现边界/读数：[`apps/age-engine/IMPLEMENTATION_STATUS.md`](apps/age-engine/IMPLEMENTATION_STATUS.md)
- 构建/数据/脚本：[`apps/age-engine/README.md`](apps/age-engine/README.md)
- 冻结输入：[`apps/age-engine/abi/README.md`](apps/age-engine/abi/README.md)
- WinAPI shim 骨架与覆盖：[`apps/age-engine/shim/contracts/win32-overrides.tsv`](apps/age-engine/shim/contracts/win32-overrides.tsv)、[`apps/age-engine/shim/generated/win32_shims.hpp`](apps/age-engine/shim/generated/win32_shims.hpp)
- 模块化 runtime：[`apps/age-engine/src/runtime/`](apps/age-engine/src/runtime/os_state.h)
- 历史设计/裁决/复审归档：[`docs/05-redesign/2026-12-21-lift-body-codegen/`](docs/05-redesign/2026-12-21-lift-body-codegen/README.md)
