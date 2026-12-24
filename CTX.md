# CTX — 交接快照（2026-12-24 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`cb7d625f`（`feat(age-engine): add AGERC.DLL module loading and 4 dynamic exports`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI**：
  - 已完成 `frame_buf` 模式下的 `frame_indexed`（`143 → 36`）与 indexed LEA（`69 → 7`，`-O2` 实测纯 32 位 `A-u32` 写法折叠为单条访存，已知上界循环 0 越界检查）。
  - 已完成通用 `Op::Int3` / `FlowClass::Trap` 终结支持（`unsupported_control_flow` `20 → 1`）、`FlowClass::Trap` save-pair 与跨块 caller-cleanup `pop` 保守 join、间接 typed call caller-cleanup 槽位保留、`pending_lost` 实参窗口级可靠性收窄、0-slot `Callee` thunk surplus pending 放行、低 EA chunk 的 `flag_prev_not_adjacent` 修复（`64 → 0` 彻底清零）。
  - 已完成 `sub_48B090` 4 项通用 codegen 改进（循环 SCC 内等 arity pending φ、间接调用承认外层入口寄存器、跨块 flag φ、非入口 callee-save 配对）：`sub_48B090` 转 `emitted_auto`（`1029/1029`，0 manual），全仓 `manual.tsv` 再降 612 行。
  - 已新增只读统计脚本 `apps/age-engine/scripts/manual_stats.mjs`（支持 `--top` / `--reason` / `--json`）。
  - 已补齐 CRT / ABI overrides：`__crtGetStringTypeA_stat` / `__crtLCMapStringA_stat`、`_parse_cmdline`、`__setenvp`、`_strlen`（待后续移除回退）、`__IsNonwritableInCurrentImage`（PE 字节忠实，锚 `0x005052A7`）、`__setdefaultprecision`、`__initterm_e`、`__cinit`、`0x0051C2A9`（`m_badAllocExceptionPtr`）、5 个 `atexit` 析构器（`0x0051C3F0` 等）、`0x0048E720` 共享 chunk `0x00452F80`。
- **`apps/age-engine` SDL3 宿主层与 Win32 shim**：
  - **Step 1**：接入 SDL3 3.4.18、`SdlHost`、`--present window|hidden`（`hidden` 仍创建真实 SDL 窗口提供 GPU 上下文，仅保持 `SDL_WINDOW_HIDDEN`）、窗口/事件泵/键鼠状态与 `DispatchMessageA`/`SendMessageA` 的 guest `WndProc` 回调。
  - **Step 2**：打通 `Device::Present` / `SwapChain::Present` 呈像；补齐 D3D9 8 个 COM 槽位 + 2 接口，照搬 `GpuRaster` / `sdl_gpu_raster.cpp`（macOS MSL / Windows DXBC）/ `d3d9_pipeline` / `d3dx9_sprite` / `StateBlock` 并修正 3 处 D3D9 默认值。
  - **Step 3**：照搬 SDL3 `AudioEngine`、DirectSound COM/动态导出与 `CreateThread(0x4B5AA0)` feeder 线程（`--audio off|sdl --sound --audio-dump`）。
  - **Step 4**：接入 FreeType `FontEngine` + `gdi32.cpp` `GetGlyphOutlineA` 真字形、`MessageBoxA`、光标与剪贴板。
  - 已修复 `CreateSemaphoreA` / `CreateEventA` 新建成功清 `last_error=0`、`GetFileType` 识别标准句柄，并接入 `AGERC.DLL` 加载与 4 个动态导出（`_GetInstance@0` / `_ShowDialog@12` / `_OperateMenu@16` / `_SetNameLenMax@20`）。

## 2. 当前读数（`cb7d625f`，5,550 组）

- `manifest.tsv`（`node apps/age-engine/scripts/manual_stats.mjs`）：
  - `emitted_auto`：**4,217（75.98%）**
  - `emitted_local_manual`：**1,042（18.77%）**
  - `manual_function`：**216（3.89%）**
  - `host_override`：**75（1.35%）**
- `manual.tsv`：**6,175** 数据行 / **1,258** 唯一函数 / 26 种 reason（其中 `flag_prev_not_adjacent = 0`、`frame_indexed = 36`、`esp_relative = 620`）。

## 3. 启动实跑进度（`age_engine_cli --present hidden`）

- **已跑通**：完整 CRT 启动链（`start` → `___tmainCRTStartup` → `__setmbcp` → `__setargv` → `__setenvp` → `__cinit` 含全部 7 个 C 初始化器与 16 个 C++ 初始化器）→ 正式进入 **`_WinMain@16`（`0x004BA890`）** → 通过多开检测门（`CreateSemaphoreA`）→ 通过 `0x0048E730`（`LoadLibraryA("AGERC.DLL")` 与 3 个 `GetProcAddress`）→ 进入游戏初始化主流程 `sub_48E640`。
- **当前停点**：`func=0x0048E640 spot=0x0048E6DB mnemonic=call reason=callee_abi_unsupported`（`call _strchr`）。

## 4. 下一步计划（已明确）

1. **对齐 `address_layout.h`**：对照 `apps/emulator-lift` 与真实 Win32 地址布局调整 `apps/age-engine/src/runtime/address_layout.h`（腾出 `0x10000000` 经典 DLL 基址区，避免后续 `VirtualAlloc` / 模块加载冲突）。
2. **通用实现无帧 `[esp+disp]` 入参支持并回退 `_strlen` override**：在 `lower.cpp` 通用支持无帧函数的 `[esp+disp]` 参数读取（覆盖 `_strchr` / `_strcmp` / `_memchr` / `_strstr` 及全仓大量 `esp_relative` 无帧函数），移除不必要的 `_strlen`（`0x004F4620`）host override 使其走正常生成代码，再继续推进 `age_engine_cli`。
