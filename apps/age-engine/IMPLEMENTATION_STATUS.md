# age-engine 实现现状（对照 `emulator-lift` 核实版）

> 本文为 `apps/age-engine` 当前实现现状与 shim 逐模块核实结果的最新快照（2026-12-30），已替换旧历史内容。

## 一、生成代码与构建状态

- **代码生成（`age_engine_body_emit_gen`）**：已重新编译并以 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` + `abi/*` 重新生成 `apps/age-engine/generated/`（退出码 `0`）。
  - `input_rows=5550`
  - `status_emitted_auto=5305`、`status_emitted_local_manual=63`、`status_manual_function=1`、`status_host_override=175`、`status_not_generated=6`
  - `output_parts=16`、`indirect_calls=5661`（`auto_inferred=5481`、`auto_override=156`、`manual_ambiguous=19`、`manual_unsupported=5`）
- **二进制构建（Windows x64 / clang-cl + VS 18 Community）**：
  - `apps/age-engine/out/bin/age_engine_body_emit_gen.exe`：构建成功
  - `apps/age-engine/out/bin/age_engine_boot.exe`：构建成功
  - `apps/age-engine/out/bin/age_engine_cli.exe`：构建成功

---

## 二、Shim 模块对照总览（vs `apps/emulator-lift`）

| 模块 / DLL | 静态 IAT 覆盖 | 动态导出 / COM 现状 | 与 `emulator-lift` 对照结论 |
|---|---|---|---|
| **kernel32** | 149 / 149 | 动态导出表收录 6 条（`lift` 另有 ~47 条未进静态导入表的 API） | 核心已齐；本轮已修复 4 个文件中的 6 处高优先级 bug；剩余若干差异与 `GetFileTime`/`SetFileTime` 等待补 |
| **user32** | 62 / 62 | 动态导出已补齐 5 个（`MessageBoxW`、`GetActiveWindow`、`GetLastActivePopup`、`GetProcessWindowStation`、`GetUserObjectInformationW`） | 静态导入与动态导出全覆盖；本轮修复 `wsprintfA` `%p`、`GetQueueStatus` 鼠标键位、`SetWindowPos` 无效区合并；剩余 `GetCursorPos`/`MessageBoxA`/`CreateWindowExA` 无边框等差异 |
| **gdi32** | 23 / 23 | — | 无缺失 API；本轮修复 `AddFontMemResourceEx` 校验顺序；剩余 `GB2312_CHARSET -> FontFace::Std` 路由与 `code_page` 校验等差异 |
| **d3d9** | 全覆盖 | `Direct3DCreate9`、`Direct3DCreate9Ex`（返回 `D3DERR_NOTAVAILABLE`）、`IDirect3D9` 16槽、`IDirect3DDevice9` 57槽、`IDirect3DSwapChain9` 8槽 | 基础对象与资源生命周期齐备（部分接口比 `lift` 更全）；存在 `Reset` 不重置管线状态、`GetRenderTargetData`/`UpdateSurface`/`StretchRect`/`ColorFill` 缺 GPU 屏障、`IDirect3DStateBlock9::Apply` 忽略 `D3DSBT_*` 等差异 |
| **d3dx9_43** | 19 / 19 | Math 11 条、`ID3DXMesh` 21槽、`ID3DXSprite` 12槽、`ID3DXEffect` 25槽 | Math、Mesh、Sprite 与 `lift` 一致；`D3DXCreateTextureFromFileInMemory` 多支持 DXT1/3/5 但缺 16bpp BMP 与全 0 alpha 规则；**`ID3DXEffect` 仍为无头状态机（详见整模块缺失）** |
| **ddraw** | 动态导出 | `DirectDrawCreate`、`IDirectDraw2` 9槽、`IDirectDrawSurface3` 13槽 | 与 `lift` 一致（含 16/32bpp、`Lock`、`GetDC`/`ReleaseDC`、`Flip`） |
| **DSOUND.DLL** | 动态导出 | `DirectSoundCreate`、`IDirectSound8`、`IDirectSoundBuffer8`、`IDirectSoundNotify` + `AudioEngine` + feeder 接管 | 与 `lift` 一致 |
| **WINMM.dll** | 20 / 20 | `time*` (6)、`joy*` (3)、`mixer*` (3)、`mci*` (3)、`mmio*` (5) | 计时与摇杆一致；本轮修复 `mmioRead` 借用句柄偏移与夹紧；`mixer*`/`mci*` 返回码口径与 `lift` 相反（`age` 返回错误码 6/274，`lift` 为成功 no-op） |
| **MFPlat / MF / EVR / dxva2** | 15 / 15 | — | 与 `lift` 一致（Init 返回 `S_OK`，Create/GetService/DXVA2 清出参返回 `E_FAIL`） |
| **quartz / DirectShow** | `CoCreateInstance` + 14 COM | 已接入同步版 `dshow::Graph`（`AddFilter` / `Render` / `IMediaControl` / `IMediaPosition` / `put_Volume`）、`HostObjects`、`MovieDecoder`（`pl_mpeg` + `mpeg1_layer1`）、`DecoderFeed`、`AudioRenderer`（接到 `AudioEngine::pushHostPcm`） | **已全链路接入** |
| **ADVAPI32.dll** | 5 / 5 | 已补齐动态导出 `RegCloseKey` | 基本一致（`age` 参数校验更严） |
| **ole32.dll** | 9 / 9 | — | 与 `lift` 一致 |
| **OLEAUT32.dll** | 3 / 3 (`#7`–`#9`) | 已补齐动态导出 `LoadTypeLib`、`LoadRegTypeLib` | 静态序号与动态导出均已齐备 |
| **VERSION.dll** | 3 / 3 | — | 有差异：不优先读内存 PE/`AGERC.DLL` 资源，非 ASCII 字符转 `'?'` |
| **AGERC.DLL** | 动态模块 | 仅假基址 `0x10000000` + 4 个硬编码导出 | 未装载真实 PE、缺 17 个导出、`_ShowDialog@12` 无系统确认框 |
| **SHLWAPI / SHELL32 / IMM32 / imagehlp** | 全覆盖 | — | 与 `lift` 一致 |

---

## 三、本轮已修复的差异

1. **`kernel32_locale_misc.cpp`**
   - `decode_multibyte`：`byte == 0u` 原样输出 `0x0000`，不再因 `mapped == 0u` 判非法导致 NUL 终止丢失。
   - `encode_multibyte`：将 `0x00A5 -> 0x5C` 与 `0x203E -> 0x7E` 映射移入 `code_page == kCodePage932` 分支。
   - `WideCharToMultiByte`：`use_default` 改为 `default_char_ptr != 0u`，只要传入非空 `lpDefaultChar` 即生效。
2. **`kernel32_sync_mem.cpp`**
   - `VirtualAlloc`：显式非页对齐地址返回 `0 + ERROR_INVALID_PARAMETER (87)`；`address == 0 && mode == Commit` 改走 `ReserveCommit`。
3. **`kernel32.cpp`**
   - `GetProcAddress`：无效 `hModule` 分支错误码由 `127` 改为 `ERROR_MOD_NOT_FOUND (126)`。
   - `TlsAlloc` / `TlsFree` / `FlsAlloc` / `FlsFree`：在分配/释放槽位时清零当前线程对应槽位值，避免复用读到旧值。
4. **`kernel32_thread_slist.cpp`**
   - `GetThreadTimes`：允许 4 个时间输出指针各自为 `NULL`，仅对非空指针校验并写入。
5. **`user32_msg_input.cpp`**
   - `wsprintfA`：`%p` 分支显式清 `alt`，避免 `%#p` 输出 `0X` 前缀。
   - `GetQueueStatus`：`QS_MOUSEBUTTON` 分支从 `0x0201..0x0203` 扩为 `0x0201..0x0209`（补齐右键/中键消息）。
6. **`user32_window.cpp`**
   - `SetWindowPos`：由 `set_region_to_rect` 改为 `add_rect_to_region`，合并而非覆盖原无效区。
7. **`gdi32.cpp`**
   - `AddFontMemResourceEx`：先校验 `pFileView`、`cjSize` 及可读范围，再将 `*pNumFonts` 写 `0`。
8. **`winmm.cpp`**
   - `mmioRead`（借用句柄分支）：按 `stream.end_read` 夹紧读取长度，改用 `kernel32::read_file_handle_at(stream.borrowed_base_offset + stream.pos)`，移除仅检查可读性的限制。

9. **零散动态导出补齐（8 条，`dynamic_exports.tsv` + `gen_win32_shims.py --write`）**
   - `user32`：`MessageBoxW`、`GetActiveWindow`、`GetLastActivePopup`、`GetProcessWindowStation`、`GetUserObjectInformationW`。
   - `oleaut32`：`LoadTypeLib`、`LoadRegTypeLib`。
   - `advapi32`：`RegCloseKey`。

10. **DirectShow 协议层与 4 个宿主侧 COM 接口同步（`com_interfaces.tsv` / `com_methods.tsv` + `gen_win32_shims.py --write`）**
    - 新增 `IPin`（18 槽）、`IMemAllocator`（9 槽）、`IMediaSample`（21 槽，含 `IMediaSample2` `+0x4C/+0x50`）、`IReferenceClock`（7 槽）共 55 个方法契约（`com_interfaces=32`、`com_methods=530`、`com_thunks=723`）。
    - 新增 `src/runtime/win32/dshow/{dshow.h,media_type.cpp,objects.h,objects.cpp}` 并加入 `CMakeLists.txt`，实现非阻塞 `IMemAllocator::GetBuffer`、`IMediaSample2::GetProperties`（`pMediaType=0`）、`IReferenceClock::GetTime` 以及 `AM_MEDIA_TYPE`/`VIDEOINFOHEADER` 构造与释放。

11. **MPG 解码与影片音频渲染模块移植**
    - 新增 `src/runtime/video/{mpeg1_layer1,movie_decoder}.{h,cpp}` 与 `src/runtime/win32/dshow/{decoder_feed,audio_render}.{h,cpp}`，并在 `CMakeLists.txt` 中链接 `emulator-lift/third_party/pl_mpeg/pl_mpeg_impl.cpp` 与其头文件目录。

12. **DirectShow `dshow::Graph` 同步图管线接入 `quartz_dshow.cpp`**
    - 新增 `src/runtime/win32/dshow/graph.{h,cpp}` 并加入 `CMakeLists.txt`，通过 `call_guest_callback` 同步驱动 guest filter / pin / `IAsyncReader` / `IMemInputPin::Receive`，并将 `AudioRenderer` 接到 `AudioEngine::pushHostPcm` / `clearHostPcm`。
    - 更新 `quartz_dshow.cpp`、`com_methods.tsv` 与生成 thunk，将 `AddFilter`、`Render`、`IMediaControl::{Run, Pause, Stop, GetState}`、`IMediaPosition::{get_Duration, get_PrerollTime, get_CurrentPosition, get_StopTime}`、`IBasicAudio::put_Volume` 路由至 `dshow::Graph`。

---

## 四、整模块缺失（需要后续专项引入）

> 注：**D3D9 CPU 软光栅回退预期不支持**，仅走 GPU 光栅管线。

1. **GPU Effect 后端与 `ID3DXEffect` FX 运行时**
   - `d3dx9_effect.cpp` 仅为无头状态机（不解析 FX 文本、不绑定 `EffectDrawScope`、`Begin` 恒写 `*pPasses=1`）；`d3d9_pipeline.cpp` 缺少 `gpuQueueEffectDraw`、CPU `SnowVS` 与内置 shader（`FadePs20`/`FadePs10`/`SlideBlurPs20`/`ZoomBlurPs20`/`SnowPs10`）。
   - 同时 `d3d9.cpp` 声明了 `vs_1_0` / `ps_2_0` 但缺 `effectCapsGuard`，存在诱导引擎走入 Effect 路径后静默误画的风险。
5. **Guest SEH / C++ EH 派发器**
   - `RaiseException` / `RtlUnwind` 仅打印诊断后 `std::exit(0)`，无 `SehState` 派发与栈展开。
6. **`AGERC.DLL` 真实 PE 装载与完整导出表**
   - 目前仅假基址 `0x10000000` + 4 个导出，缺其余 17 个导出及 `id==3` SDL 关闭确认弹窗。

---

## 五、待补齐的小项与次要差异

- **user32**：修正 `SdlHost::{get,set}_cursor_pos` 屏幕坐标偏移、`MessageBoxA` 窗口模式使用 `SDL_ShowMessageBox` 支持 `MB_YESNO`、`CreateWindowExA` 无 `WS_CAPTION` 全屏无边框、`PostQuitMessage` 尾哨兵语义、`MsgWaitForMultipleObjects` 非零有限超时真等句柄。
- **gdi32**：`FontDesc` 补充 `code_page` 字段与 `GB2312_CHARSET -> FontFace::Std` 路由。
- **kernel32**：`SetCurrentDirectoryA`/`GetCurrentDirectoryA`/路径 API 统一走 UTF-8/CP932 与进程 cwd；`LCMapStringW` 补齐 `BYTEREV`/`HIRAGANA`/`KATAKANA`/`HALFWIDTH`/`FULLWIDTH`；`GetFileTime`/`SetFileTime` 改为宿主真实时间戳；`DuplicateHandle` 支持伪句柄实体化；`GetLocaleInfoA/W` 补齐 5 个 `LCType`。
- **d3d9 / d3dx9**：`Reset` 重置渲染/管线状态并同步窗口模式；`GetRenderTargetData`/`UpdateSurface`/`StretchRect`/`ColorFill`/`D3DXLoadSurfaceFromSurface` 补齐 GPU 镜像同步屏障；`IDirect3DStateBlock9::Apply` 按 `D3DSBT_*` 过滤状态子集；`D3DXCreateTextureFromFileInMemory` 补齐 16bpp BMP 与全 0 alpha 32bpp BMP 规则；`GetAdapterDisplayMode` 读取共享显示模式状态。
- **winmm / version**：确认 `winmm` `mixer*`/`mci*` 返回码口径；`VERSION.dll` 优先读取内存 PE/`AGERC.DLL` 资源并使用 CP932 编码；`cli/main.cpp` 结束后检查并报告 `audio().feederFailed()`。
