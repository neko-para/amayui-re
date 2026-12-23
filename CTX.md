# CTX — 交接快照（2026-12-23 · Windows x64 · main）

> 本文件只记录当前交接状态；真源仍是 git、`docs/` 与 `apps/age-engine` 源码。上一版（2026-12-23 macOS arm64 `d898dbfc` 快照）已整体替换。
> 代码基线：`b2417d23`（`Merge branch 'dev'`，含 `fe7f1b47` F 类 join_state 单调合并与 `80d5e0b7` 11 个 `d3dx9_43` 纯数学 shim）；`main` 与 `dev` 完全对齐，工作树干净，**未 push**。

## 1. 当前状态

| 项 | 值 |
|---|---|
| 仓库 / 设备 | `E:\Projects\amayui-re`（`main`）与 `E:\Projects\amayui-re-dev`（`dev`），Windows x64，`main`/`dev` 已对齐 `b2417d23`。 |
| 构建树 | `apps/age-engine/out`（C++20；CMake/Ninja + clang-cl + vcpkg Zydis 4.1.1；预设 `windows-x64`）。不要新建 `out-*`。 |
| 当前实现（codegen） | body C++ emitter：F 类保存对 token-stack 恢复 pass（含多出口 `save_push` 恢复与 `clobbered`/`post_restore_written` 单调 join）+ `rt::resolve_fn<Fn>(target)(args...)` 统一查表调用（废弃 `call_indirect`）+ 规则 R1/R2 + live caller-cleanup `pop r32` + 函数内直线 local thunk 事务性内联 `try_inline_intra_function_call` + 静态 guest 派发表 `guest_dispatch_table.cpp`（5,550 项）。 |
| 当前实现（runtime / boot / shim） | 4 GiB 对齐 OS 虚拟内存 `MemoryArena`（Windows `VirtualAlloc` + `virtual_protect` 已实编验证）；`arena_stack`（Windows x64 栈切换已实编验证）；`dynamic_dispatch`（`GetProcAddress` + `rt::resolve_fn<Fn>` + 不可移除签名校验）；`shim/contracts/implemented.tsv` 已实现 **300 / 310（96.8%）** 静态导入真 shim（16/18 个 DLL 100% 完结），全部编译链接进 `age_engine_boot.exe`。 |
| 冻结 / 手写输入 | `apps/age-engine/abi/`：`groups.tsv`（5,550 组）、`group-ranges.tsv`、`manual-overrides.tsv`（已补 `manual_100` `__initp_eh_hooks`）、`import-contracts.tsv`（310 槽）；`apps/age-engine/shim/contracts/implemented.tsv`（300 条）、`dynamic_exports.tsv`（7 条）。 |
| 本地生成输出 | `apps/age-engine/generated/`：23 件（16 个 part + `functions.hpp` + `support.hpp` + `guest_dispatch_table.cpp` + 4 个 TSV），已 `.gitignore`，默认统一输出到此目录。 |
| 归档设计 | `docs/05-redesign/2026-12-22-age-engine-progress/`：`save-push-f-design.md` 与 `dynamic-call-table-design.md` 均已实施落地。 |
| 在跑 | 无。 |

## 2. 当前读数（2026-12-23，`b2417d23`，本地 `apps/age-engine/generated/`）

- **5,550 组**；`manifest.tsv` status：`emitted_auto` **3,292**（**59.3%**，相对 `79f7b136` 基线 3,025 净增 **+267**）/ `emitted_local_manual` **1,992** / `manual_function` **266**。
- `manual.tsv`：**23,689** 数据行（较 27,336 净减 **−3,647**）；`incompatible.tsv`：**3,840** 数据行（较 4,287 净减 **−447**）；`indirect_calls.tsv`：**4,436** 数据行。
- 统一查表调用：`functions_*.cpp` 中 `rt::call_indirect<` **0**、`rt::resolve_fn<` **2,363+**；`guest_dispatch_table.cpp` **5,550** 项。
- WinAPI shim（`implemented.tsv`）：**300 / 310（96.8%）** 真实现 + 仅剩 **10** 个纯 Direct3D9 COM 图形设备 trap（`d3d9.dll`: `Direct3DCreate9`/`Ex` 2 槽；`d3dx9_43.dll`: `D3DXCreateEffectFromResourceA`/`D3DXCreateTextureFromFileInMemory`/`D3DXFrameFind`/`D3DXLoadMeshHierarchyFromXInMemory`/`D3DXComputeNormals`/`D3DXLoadSurfaceFromSurface`/`D3DXCreateTexture`/`D3DXCreateSprite` 8 槽）。
  - 100% 完结的 16 个 DLL：`KERNEL32` (145/145)、`USER32` (62/62)、`GDI32` (23/23)、`WINMM` (20/20)、`ole32` (9/9)、`MF` (7/7)、`MFPlat` (6/6)、`ADVAPI32` (5/5)、`VERSION` (3/3)、`OLEAUT32` (3/3)、`EVR` (1/1)、`dxva2` (1/1)、`SHLWAPI` (1/1)、`SHELL32` (1/1)、`IMM32` (1/1)、`imagehlp` (1/1)；另 `d3dx9_43` 纯数学 11/19 已完结并与 `emulator-lift` 对拍 0 误差。
  - `gen_win32_shims.py --check` byte-identical，`--selftest` 186 checks 通过。

## 3. 标准 CRT 启动实跑进度（`age_engine_boot.exe`）

```powershell
.\apps\age-engine\out\bin\age_engine_boot.exe corpus\assets\age\AGE.EXE__dumped.sectfix.EXE
```

- **已跑通**：`0x004EDBDE (start)` → `__security_init_cookie (0x005044C4)` → `___tmainCRTStartup (0x004EDA71)` → `__mtinit (0x004F0CE5)`（已 100% `emitted_auto` 110/110，含 `GetProcAddress`/`TlsAlloc`/`TlsSetValue`/`InitializeCriticalSectionAndSpinCount`）→ `__initptd (0x004F0A01)`（`emitted_auto` 51/51）→ `__init_pointers (0x004EE0FD)`（`emitted_auto`）→ 进入 `__ioinit (0x00504233)`（`emitted_auto`）。
- **当前精确阻塞**（exit `0xC0000005`，`RIP=0`）：
  - `0x00504233` 内部逻辑已全部执行完，但在 `ret` 返回时弹出被覆盖为 `0` 的返回地址槽。
  - **根因（LLDB 实测确认）**：`0x00504233` 调用 `rt::shim_GetStartupInfoW(rt::addr32(&local_4c))` 写入 `0x44` 字节的 `STARTUPINFOW` 结构体；但 emitter 把 `local_4c` 提升为了独立的 4 字节 C++ 标量局部变量，写 `0x44` 字节直接越界覆盖了宿主函数栈上的返回地址槽（与此前 `__security_init_cookie` 用 Windows-only `/GS-` 临时绕过的是同一个根因）。

## 4. 构建 / 验证 / 重生成（Windows x64）

```powershell
# 配置与增量构建
cd apps/age-engine
cmake --preset windows-x64
cmake --build out --target age_engine_body_abi_guard age_engine_body_emit_gen age_engine_body_emit_guard age_engine_group_corpus_guard age_engine_runtime_l0_guard age_engine_boot --parallel 4

# 具名测试（只跑改动面）
ctest --test-dir out -R "^(age-engine-body-abi|age-engine-body-emit|age-engine-group-corpus|age-engine-runtime-l0)$" --output-on-failure

# WinAPI shim 校验（仓库根目录）
python apps/age-engine/scripts/gen_win32_shims.py --check
python apps/age-engine/scripts/gen_win32_shims.py --selftest

# 重生成本地 23 件到 apps/age-engine/generated/（Windows 直接调 exe）
.\apps\age-engine\out\bin\age_engine_body_emit_gen.exe `
  corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  apps\age-engine\abi\groups.tsv `
  apps\age-engine\generated `
  apps\age-engine\abi\manual-overrides.tsv `
  apps\age-engine\abi\group-ranges.tsv `
  - `
  apps\age-engine\abi\import-contracts.tsv

# 标准 CRT 启动试跑
.\apps\age-engine\out\bin\age_engine_boot.exe corpus\assets\age\AGE.EXE__dumped.sectfix.EXE
```

## 5. 下一步建议

1. **高优先（根治栈帧覆盖崩溃）**：修改 `apps/age-engine/src/codegen/emit/lower.cpp` 的局部帧提升门控——凡函数内存在对 `[ebp-d]` 取址（`rt::addr32(&local_XX)`）时，不再将其拆成独立 4 字节 C++ 标量，改为连续 `FrameScope` / 固定大小局部字节数组 `alignas(16) std::uint8_t frame_buf[N]`，彻底解决 `GetStartupInfoW` / `GetSystemTimeAsFileTime` 等结构体写入越界覆盖宿主栈的问题（并可评估移除 `CMakeLists.txt` 中 Windows `/GS-` 临时绕过）。
2. **继续沿 `age_engine_boot.exe` 推进 CRT 启动链**：打通 `0x00504233` 返回后继续推进至 `__cinit` / `_WinMain@16`。
3. **最后 10 个 Direct3D9 COM 图形设备 shim**：按需设计 COM vtable + GPU 后端并收口剩余 10 槽（`300 → 310`）。
