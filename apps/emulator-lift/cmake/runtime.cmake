# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# ★ `emulator-lift-core` = **构建期工具 `emulator-lift-gen` 的默认档闭包**（`LIFT_S7_IAT=OFF`）。
#
#   来源：不是按目录 / 按"看起来像内核"切的，而是**链接闭包本身** ——
#   `ninja -C out -t query emulator-lift-gen` + 带 `-Wl,-map` 的链接复算，
#   统计 `libemulator-lift-runtime.a(...)` 成员（2026-11-27：109 → 18，见下）。
#   理由：`emulator-lift-gen` 是**构建期 host tool**（PE + 闭包 → `.ll`），
#   它只该依赖"解码 / 语义 / 内存 / shim 注册表"这一小块；audio / ui / d3d9 / quickjs /
#   freetype / pl-mpeg 只是**运行期**产品（AOT 臂）需要的东西。
#   ⛔ 不许把整条 runtime 塞进 core 来"让链接过"——那只是把闭包问题藏起来。
#   ★ 同一 `.cpp` ⛔ **不许**同时进 core 与 `emulator-lift-runtime`（两份定义 = 重复符号 / ODR 漂移）。
#   ★ 闭包变了（新增强引用 / 删 TU）⇒ 先复查这条清单，再改这里：
#     `LIFT_S7_IAT=ON` 那一档本来就可以多链（见 `emulator-lift-gen` 的 `if(LIFT_S7_IAT)`）。
#
#   依赖：解码只靠 Zydis（x87 是 `fpu_bridge` 自带的 `double` 模型，D49 ⇒ 无第三方浮点库）⇒ 在这里；
#   FreeType / quickjs /
#   pl-mpeg / boost / PNG / glm 属于运行期，⛔ 不进 core。
#   ⚠ SDL 是**例外**（它也在这里）：`vfs.cpp` 在闭包里，而它用 `SDL_TimeToWindows` 换算
#     宿主文件时间 ⇒ 不链 SDL 就链接不过。为什么这与"把 runtime 整个塞进 core"不同、
#     以及要彻底拿掉 SDL 需要什么，见下面 `target_link_libraries` 的注释。
#   WIN32 的 `shell32` = `host_encoding.cpp` 的 `CommandLineToArgvW`（argv 的 UTF-8 重建）。
# =====================================================================================
add_library(emulator-lift-core STATIC
    src/runtime/memory.cpp
    # ★ fault 追加现场的**线程级种子**（`HostFaultRegs` / `fault_ea`）：写种子的是 memory.cpp
    #   （平台 handler），而 memory.cpp 在本 target（gen 的默认档闭包）⇒ 种子定义必须也在本 target，
    #   否则 gen 链接会报 undefined（实测）。采集 / 格式化依赖 engine_marker（runtime）⇒ 那半在
    #   `emulator-lift-runtime`（见下面的 `fault_diag.cpp`）。⛔ 不定义第二份 thread_local。
    src/runtime/fault_diag_seed.cpp
    src/runtime/sha256.cpp
    src/runtime/image.cpp
    src/runtime/mnemonics.cpp
    src/runtime/decode.cpp
    src/runtime/x86.cpp
    # ★ 单令牌（guest 执行互斥）：主线程按块取、音频 feeder 每块取；违规计数见 guest_token.h
    src/runtime/guest_token.cpp
    src/runtime/exec.cpp
    src/runtime/exec_integer.cpp
    src/runtime/exec_control.cpp
    src/runtime/exec_string.cpp
    src/runtime/exec_fpu.cpp
    src/runtime/fpu_bridge.cpp
    src/runtime/cp932.cpp
    src/runtime/vfs.cpp
    src/runtime/host_encoding.cpp
    src/runtime/shims.cpp
    src/corpus/lst_index.cpp)
target_include_directories(emulator-lift-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# ★ 依赖：解码只靠 Zydis；x87 不需要第三方库（D49 后是 `fpu_bridge` 的 `double` 模型）。
# ★ `SDL3` 为什么也在这里（⚠ 与"SDL 留 runtime"的初衷不同，2026-11-27 实测）：
#   `src/runtime/vfs.cpp` 在**默认档闭包里**（`image.cpp` 的 `guestEnvironment` /
#   `openHostFileUtf8` / `Vfs::guestExePath`，`corpus/lst_index.cpp` 的 `openHostFileUtf8`），
#   而它用 SDL 取宿主文件时间：`SDL_TimeToWindows`（所有平台）+ `SDL_GetPathInfo`（非 Apple）。
#   ⇒ 不链 SDL 时链接器会报 `_SDL_TimeToWindows`（实测：`vfs.cpp.o` 的
#   `hostFileTimes` / `hostFileInfo` / `readCache*`）。这不是"把 runtime 塞进 core"：
#   core 仍然只有 18 个 TU；要彻底拿掉 SDL，得把 `vfs.cpp` 的时间 / 读缓存那半拆成独立 TU
#   （超出本轮"只解两条边 + 拆 target"的范围，⛔ 不在本轮动）。
target_link_libraries(emulator-lift-core PRIVATE Zydis::Zydis SDL3::SDL3)
if(WIN32)
    # host_encoding.cpp 的 CommandLineToArgvW（argv 的 UTF-8 重建）
    target_link_libraries(emulator-lift-core PRIVATE shell32)
endif()
target_compile_features(emulator-lift-core PUBLIC cxx_std_20)

# ---- 运行时 ----
add_library(emulator-lift-runtime STATIC
    # ★ AOT 臂的 guest fault 现场（`runtime/fault_state.h` 的唯一实现）：`guestFault` 的钩子在这里，
    #   打印 eip / 当前块 EA / 8 GPR + eflags / 32 字 guest 栈。归属本 target 而不是 AOT target：
    #   纯 CTest `fault-report` 只链本 target（合成 fault 直接驱动打印函数），AOT 臂也链它
    #   ⇒ **一份实现两处用**（⛔ 只放进 AOT target 会让测试链接失败）。
    src/runtime/fault_state.cpp
    # ★ fault 报告的**追加现场**（`runtime/fault_diag.h`）：host 异常上下文 / 脚本位置 / local-ptr 池。
    #   归属本 target 的理由与 `fault_state.cpp` 相同：纯 CTest `fault-diag` 只链本 target
    #   （`printFaultDiag` 是纯函数，合成数据直接驱动），AOT 臂也链它 ⇒ **一份实现两处用**。
    #   ★ 只在 fault 路径上执行（`printGuestFaultSite` 末尾）⇒ 缺省档零稳态成本。
    #   ★ 它依赖 `engine_marker.cpp`（同为 runtime）⇒ 不能进 core；只用 seed 的那半在
    #     `fault_diag_seed.cpp`（core）。
    src/runtime/fault_diag.cpp
    # ★ 窗口 profile 的**闭式实现**（`aot/window_prof.h` 的唯一 out-of-line 部分）。
    #   归属本 target 而不是 AOT target：纯 CTest `lift-aot-window-profile` 只链本 target，
    #   AOT 臂也链它 ⇒ **一份实现两处用**。⛔ 只放进 AOT target 会让测试链接失败。
    #   ★ 为什么不做成纯头：头被 `aot_host.h` 包含 ⇒ 头里施加变异 = 整条 AOT 臂重编
    #     （一条变异 12 分钟）；搬成 TU 后单条变异只重编 1 个 TU（见 `tools/mutate-check.mjs` 那条）。
    src/aot/window_prof.cpp
    # ★ 按帧 shim 分桶（`--profile-slow-frames`）的**纯逻辑实现**（`aot/frame_bucket.h` 的
    #   out-of-line 部分：名字合并 + 有界 top-N + 有界慢帧表）。归属本 target 的理由与
    #   `window_prof.cpp` 相同：纯 CTest `lift-aot-frame-bucket` 只链本 target，AOT 臂也链它
    #   ⇒ **一份实现两处用**（⛔ 只放进 AOT target 会让测试链接失败）。
    src/aot/frame_bucket.cpp
    src/runtime/guest_call.cpp
    src/runtime/audio.cpp
    src/runtime/host_window.cpp
    # ★ 输入：`input.cpp` = SDL 真实事件与（机器内）注入的**唯一**汇合点；
    #   `input_script.cpp` = 指令式时间线（`at frame N` / `at guest_ms T` / click / key ...）。
    #   ⚠ 2026-11-16 起时间线的 **CLI 入口已退役**（`--input-script` 整族）；它只剩机器内 actuator
    #     与 pure CTest 夹具两个消费者（见 `runtime/input_script.h` 头注）。
    src/runtime/input.cpp
    # ★ 输入设备实体（S1：6 组输入状态 + 三套 owner 的规则；`WindowManager` 私有持有并同名转发）。
    src/runtime/input_device.cpp
    src/runtime/input_script.cpp
    #   ★ 输入**投递层**（S1：骨架 + 计数）与控制层立即队列：`control_input.h` 的头注是形状真源。
    #     ⛔ 它不在执行循环里被调用（守卫 `tools/test/input-plan-shape.test.mjs` ①）。
    src/runtime/control_input.cpp
    #   ★ **指针施加核心**（C1a：click 两段 / 三个闸门 / 写预算的**唯一**实现）。`ControlInput`
    #     与（C1b）executor 共用它 ⇒ 放进本 target（同 `control_input.cpp` 的理由；纯 CTest 只链它）。
    #     ⛔ 同样不在执行循环里被调用。
    src/runtime/pointer_core.cpp
    #   ★ **插件运行时**的核心（`docs/03-emulator/plugin-runtime.md` §4.2 / §5 C1）：
    #     `budget.cpp`（回调 CPU 预算的唯一读数来源）。归属本 target 的理由与
    #     `control_input.cpp` / `pointer_core.cpp` 相同：纯 CTest 只链本 target。
    #     ⛔ 它们同样不在执行循环里被调用（守卫 `tools/test/input-plan-shape.test.mjs` ① 与
    #     `tools/test/core-shape.test.mjs`）。
    src/runtime/budget.cpp
    #   ★ **插件运行时 C1c 的核心**（`docs/03-emulator/plugin-runtime.md` §4.3 / §4.4a / §5 C1）：
    #     `intent_queue.cpp`（staged→ready 两级 / 回执 / owner）、`intent_executor.cpp`（六步 pump：
    #     写预算 → beginReadPoint → releaseDue → pressDue → drainQueue → 收口）、
    #     `edit_sink.cpp`（Edit 的**立即**写；⛔ 不排进 Input）。
    src/runtime/intent_queue.cpp
    src/runtime/intent_executor.cpp
    src/runtime/edit_sink.cpp
    #   `engine_marker.cpp` = 脚本身份（marker）采样器：`TriggerKind::Marker` 的**唯一**取数口
    #   （VM 循环头 `0x4123F0` / 消息泵回来的块入口 `0x4123E5`；常量与 EA 锚在头文件）。
    src/runtime/engine_marker.cpp
    #   `instr_hook.cpp` = **脚本指令位置钩子**（插件面能力：在标记位置覆盖一次读到的值，指令后恢复；
    #   入口 = AOT 在 3 个派发点注入的 `lift_instr_hook`；缺省零成本）。
    src/runtime/instr_hook.cpp
    src/runtime/pe_resource.cpp
    src/runtime/surface.cpp
    # ★ 画面特征采样（交互模型的 `screen` 源）：采样点 = Present。
    src/runtime/screen_sample.cpp
    src/runtime/present.cpp
    src/runtime/present_sdl.cpp
    # ★ 画面 ↔ 窗口客户区的 letterbox 映射的**唯一一份**（鼠标事件入 + 宿主光标 warp 出共用；
    #   `--cursor-warp` 的几何判据在 `tests/cursor_warp.cpp` 的 `cursor-map/*`）。
    src/runtime/cursor_map.cpp
    # ★ `--scale <auto|数值>` 的**唯一一份**口径（窗口客户区尺寸 / auto 的 DPI→scale / 启动
    #   readout 文案）。`aot_main.cpp`（解析 + 打印）与 `present_sdl.cpp`（建窗口）都只调它；
    #   pure CTest = `tests/window_scale.cpp`（用例 `window-scale/*`）。
    src/runtime/window_scale.cpp
    # ★ 宿主光标原语（`--cursor-warp` 的唯一 OS 出口；单 TU 按 `#ifdef` 选平台实现）。
    src/runtime/host_cursor.cpp
    # ★ M0 / B：UI display list 的最终模型子集（`ui/element.h` 的 POD + `UiBuilder`）、宿主字体文本
    #   栅格化（`ui/raster.cpp`；唯一外部依赖 FontEngine / FreeType，支持中文）、统一合成入口
    #   （`ui/present_ui.cpp` → `PresentSink::presentOverlay`）。⛔ 不另开 HUD 专用渲染路径（D12）。
    #   ★ HUD 的**内容**不再在 C++ 里：它由外置脚本 `scripts/ui/hud.js` 产出（`--plugin hud`）。
    src/ui/raster.cpp
    # ★ B：唯一的"脚本 → 窗口像素"入口（几何 → 画布原点 → `UiScript::render` → 栅格化 → sink）。
    src/ui/present_ui.cpp
    # ★ 宿主自绘模态框（MessageBox；`REQ-01M75S724...` / `REQ-01M75T14...`）：
    #   纯逻辑（uType→spec / 布局 / 命中 / 状态机）+ 唯一一处模态循环 + CPU 合成一整幅 RGBA8。
    src/runtime/message_box.cpp
    src/runtime/frame_blit.cpp
    src/runtime/d3d9_gpu.cpp
    src/runtime/ddraw_surface.cpp
    src/runtime/com.cpp
    src/runtime/machine.cpp
    # ★ Phase-0 四行读数（tokenhold / holdhist / waithist / shimmax）的**唯一**实现：
    #   解释器 `Machine::dumpRunSummary` 与 AOT `AotHost::printRunSummary` 都调它
    #   （2026-11-18：AOT 臂以前根本没有这四行 —— 而音频 feeder 只在 AOT 上跑）。
    src/runtime/token_phase0_report.cpp
    src/runtime/handles.cpp
    src/runtime/heap.cpp
    # ★ native override：机制 / 已知表在 `native_overrides.cpp`；各热点实现按域拆在 `native_*.cpp`
    #   （2026-11-08，纯搬运；契约见 native_overrides.h）
    src/runtime/native_overrides.cpp
    src/runtime/native_crt.cpp
    src/runtime/native_lzss.cpp
    src/runtime/native_image_upload.cpp
    src/runtime/native_texture_fill.cpp
    src/runtime/native_glyph.cpp
    src/runtime/native_map.cpp
    src/runtime/native_movie.cpp
    src/runtime/native_block.cpp
    # ★ 段级 · `sub_48D610` 的 PCM 转换循环（entry 0x48D767 / resume 0x48D89A；
    #   REQ-01M75W6BB3PY3MF42ZTS23KTBS；契约与闸门 G1–G10 见 native_pcm.cpp 的头注）
    src/runtime/native_pcm.cpp
    src/runtime/native_affine.cpp
    # ★ 每帧固定税 `sub_4BBAB0`（Voice::Tick）的 stateless 快路径
    #   （REQ-01M6XVZF3VDC5NSBJ20J2451VJ；契约见 native_overrides.h）
    src/runtime/native_voice.cpp
    # ★ libvorbis `mdct_backward`（`sub_4E0B40`）= 语音起播那一下的 FFT/MDCT 内核
    #   （**数值容忍档**，契约与已知偏差见 native_mdct.h）
    src/runtime/native_mdct.cpp
    # ★ Huffman 子树的两片叶子（`sub_4E1570` = look/首表/二分/adv、`sub_4E1950` = 码本向量）
    #   —— REQ-01M75WED0VFTEYXX43KGHNPPP0 的 S2；契约与逐字依据见 native_huffman.h
    src/runtime/native_huffman.cpp
    # ★ 存档 CRC-32 的两个变体（`sub_436D00` 反射 / `sub_436D50` 非反射）：表从 guest 的
    #   `[this, this+0x800)` 读，⛔ 不硬编码多项式。契约见 native_overrides.h 的 `CrcWhy` 段
    #   （REQ-01M7BY4D1ZWA4HB97T8M8TVEYQ）
    src/runtime/native_crc32.cpp
    src/runtime/window_profile.cpp
    # ★ SEH / C++ EH 的两个 OS 原语（`RaiseException` / `RtlUnwind` 的派发状态机；
    #   契约与取证见 runtime/seh.h 的头注）。shim 只搬参数，派发在 Machine 的块边界。
    src/runtime/seh.cpp
    src/shims/register.cpp
    src/shims/register_import_gaps.cpp
    src/shims/kernel32_sync.cpp
    src/shims/kernel32_mem.cpp
    src/shims/kernel32_error_tls.cpp
    src/shims/kernel32_process.cpp
    src/shims/kernel32_file.cpp
    src/shims/kernel32_time.cpp
    src/shims/kernel32_string.cpp
    src/shims/kernel32_agerc.cpp
    src/shims/kernel32_version.cpp
    src/shims/user32_menu.cpp
    src/shims/user32_window.cpp
    src/shims/user32_input.cpp
    src/shims/user32_resource.cpp
    src/shims/gdi32_boot.cpp
    src/shims/ddraw.cpp
    src/shims/dynamic_exports.cpp
    src/shims/shell32.cpp
    # ★ P4 小族（只追加源文件）：shlwapi 路径族 + imagehlp 递归建目录
    src/shims/shlwapi.cpp
    src/shims/imagehlp.cpp
    src/shims/advapi32_registry.cpp
    src/shims/winmm_audio.cpp
    # ★ M2 · DirectSound silent 层（SCOPE §1「音频 = 延后实现（silent）」）：
    #   `LoadLibraryA("DSOUND.DLL")` 的假句柄 + `DirectSoundCreate` 动态导出 + IDirectSound8 /
    #   IDirectSoundBuffer8（`Lock` 给真 guest 内存，`Play`/`Set*` 记账）。⛔ 不静默 no-op。
    src/shims/dsound.cpp
    src/shims/winmm_joystick.cpp
    src/shims/mf_video.cpp
    # ★ M4 起步：DirectShow / AMultiMediaStream 形状层（CoCreateInstance 不再 loud trap）
    src/shims/quartz_video.cpp
    src/shims/kernel32_bootstrap.cpp
    # ★ winmm 定时器服务（设计 v2 §1.3 / §1.4）。表 / id 发号 / kill 同步 / 有界 stop +
    #   `WinmmRunner` 接口。★ 产品路径经 `X86::winmm` 接它（P4）；`kernel32_time.cpp` 的
    #   `cpu.winmm == nullptr` 是响亮停 —— 非 AOT 的旧协作式表已删除（2026-12-03）。
    src/runtime/winmm_timers.cpp
    # ★ winmm 的第二 guest 上下文（设计 v2 §1.2 / §1.5 / §2.5；P3 的 C-1）。
    #   第二 `X86` + 自己的 1 MiB 栈 / TEB / TLS 数组 / `Seh` / `GuestCallStack`。
    #   ★ 产品路径经 `AotWinmmRunner` 使用它（P4）；非 AOT 定时器路径已删除。
    src/runtime/winmm_context.cpp)
target_include_directories(emulator-lift-runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(emulator-lift-runtime
    PUBLIC SDL3::SDL3 emulator-lift-core
    PRIVATE Zydis::Zydis)
if(WIN32)
    # ★ `shell32` 随 `host_encoding.cpp` 一起搬去了 `emulator-lift-core`（`CommandLineToArgvW`）。
    # d3d9_gpu.cpp 用 D3DCompile 在运行时把 HLSL 编成 DXBC
    target_link_libraries(emulator-lift-runtime PRIVATE d3dcompiler)
endif()
if(APPLE)
    # host_cursor.cpp：CGWarpMouseCursorPosition / CGAssociateMouseAndMouseCursorPosition /
    # CGEventCreate+CGEventGetLocation（CoreGraphics）都在 ApplicationServices 里。
    # ★ 只有 macOS 需要；Windows 走 user32 的 SetCursorPos（本文件不需要额外库）。
    target_link_libraries(emulator-lift-runtime PRIVATE "-framework ApplicationServices")
endif()
target_compile_features(emulator-lift-runtime PUBLIC cxx_std_20)

# ★ `/utf-8` 已在 `project()` 之后用目录级 `add_compile_options` 覆盖所有 target（见文件顶部）。
lift_enable_warnings(emulator-lift-runtime)
# ★ core 与 runtime **同一档**告警（"警告即错误"只有一份实现 ⇒ 两处都施加，⛔ 不另立一套）。
lift_enable_warnings(emulator-lift-core)

# =====================================================================================
# P2 · GDI 字体 / 文本（宿主 Amayui CN + 三档 GGO + 自洽）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# =====================================================================================
find_package(Freetype REQUIRED)
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/font.cpp
    src/shims/gdi32_object.cpp
    src/shims/gdi32_font.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE Freetype::Freetype)
# 宿主字体路径由 CMake 注入（照 emulator-cxx 的 EMULATOR_CXX_FONT_PATH）：
#   ⛔ 源码里不硬写相对路径；CLI 的 `--font` 是调试覆盖。
set(LIFT_HOST_FONT_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/fonts/Amayui-CN_cnjp.ttf")
target_compile_definitions(emulator-lift-runtime PRIVATE
    LIFT_HOST_FONT_PATH="${LIFT_HOST_FONT_PATH}")

# =====================================================================================
# P4 · GDI region（矩形表 / 椭圆 / 多边形 + CombineRgn + RGNDATA）+ 窗口无效区
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/region.cpp
    src/shims/gdi32_region.cpp)
# =====================================================================================
# M2 · D3D9 最小设备簇（用户 2026-11-05 裁决"确认需要实现 D3D 接口"）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
#   `d3d9!Direct3DCreate9` 从 stub 变真实现（register.cpp 里的 addUnimplemented 已删）；
#   IDirect3D9 / IDirect3DDevice9 只填**取证到的那几个槽**，其余 = comUnsupported 的 loud trap。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/d3d9.cpp
    src/shims/d3d9.cpp)
# =====================================================================================
# M2 · D3DX9 Sprite 簇（D3DXCreateSprite → 第一帧；用户 2026-11-05 裁决"确认需要实现 D3D 接口"）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
#   `d3dx9_43!D3DXCreateSprite` 从 stub 变真实现（register_import_gaps.cpp 里那一行随
#   `pnpm tools lift sync --write` 消失）；ID3DXSprite 的 14 槽里 +0x18/+0x1C = loud trap。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/d3dx9_sprite.cpp
    src/shims/d3dx9.cpp)
# ★ GPU 路线 P0/P1：`d3dx9.cpp` 的 `registerD3DX9Shims` **无条件**调
#   `d3dx9::registerD3DX9EffectShims` ⇒ 实现必须**无条件**进 runtime。
#   ⛔ 不能只挂在 `LIFT_BUILD_TESTS` 里：体验版 `-DLIFT_BUILD_TESTS=OFF` 会在链接
#   `emulator-lift-aot` 时 `undefined symbol: lift::d3dx9::registerD3DX9EffectShims`
#   （2026-11-18 实测；`out-user` 的 runtime lib 里只有 `d3dx9.cpp.obj`，没有 effect 的 obj）。
target_sources(emulator-lift-runtime PRIVATE
    src/shims/d3dx9_effect.cpp)
# =====================================================================================
# M2 · D3D9 fixed-function 流水线（设备状态机 + 软件光栅 → 第一帧）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
#   `runtime/d3d9_pipeline.{h,cpp}` = 变换 / 渲染状态 / 顶点缓冲 / 光栅 / 深度 / 纹理采样；
#   `shims/d3d9.cpp` 里补的槽见那边的注释（每条都带 `.lst` 站点 EA）。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/d3d9_pipeline.cpp)
# =====================================================================================
# M2 · 公共数学层（D3DX 行主序/行向量 ↔ GLM 列主序/列向量 的唯一适配点）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
#   `runtime/math.h` 把 `<glm/glm.hpp>` 带进公开头，所以 include dir 必须 PUBLIC。
# =====================================================================================
find_package(glm CONFIG REQUIRED)
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/math.cpp
    src/runtime/pixel_format.cpp)
target_link_libraries(emulator-lift-runtime PUBLIC glm::glm)
# =====================================================================================
# M2 · DirectXMath（**只在 `runtime/math.cpp` 里用**：`XMMatrixDecompose` 是
#   `D3DXMatrixDecompose` 的语义真源 —— 134 例与 native d3dx9_43 对拍一致，
#   见 `docs/03-emulator/d3dx-math.md`。⛔ `XMVECTOR` / DirectXMath 头**不准**进任何公共头
#   （`runtime/math.h` 继续只暴露 glm）⇒ 链接一律 PRIVATE。
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# =====================================================================================
find_package(directxmath CONFIG REQUIRED)
target_link_libraries(emulator-lift-runtime PRIVATE Microsoft::DirectXMath)
# =====================================================================================
# 宿主侧 MPEG-1 影片解码（vendor pl_mpeg；无 COM / 无 guest / 无 SDL / 无线程）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ pl_mpeg 是单文件库：`third_party/pl_mpeg/pl_mpeg_impl.cpp` 是**唯一**定义
#   PL_MPEG_IMPLEMENTATION 的 TU；其余代码只看见 `src/runtime/video/movie_decoder.h`
#   （公共头不含 pl_mpeg.h，见那边注释）。
# ★ 三处 pl_mpeg.h 必须逐字节相同（本处 + emulator-cxx + emulator-new），
#   守卫：`tools/test/emulator-cxx-pl-mpeg-sync.test.mjs`。
# =====================================================================================
add_library(lift-pl-mpeg STATIC third_party/pl_mpeg/pl_mpeg_impl.cpp)
target_include_directories(lift-pl-mpeg PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pl_mpeg)
# 解码是第三方代码、且是热点：Debug 构建也对它开优化（与 emulator-cxx 的 movie.cpp 同一口径）。
if(MSVC)
    target_compile_options(lift-pl-mpeg PRIVATE /O2)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lift-pl-mpeg PRIVATE -O2)
endif()

target_sources(emulator-lift-runtime PRIVATE
    src/runtime/video/movie_decoder.cpp
    # ★ MPEG-1 Layer I（MP1）音频：vendored pl_mpeg 只解 Layer II；游戏的 `MVS*.MPG` 卡片影片
    #   音轨是 Layer I（`FF FF 60 00` / 192 kbps / 44.1 kHz / 208 B 帧）。本 TU 自带 PS 的 0xC0
    #   PES 抽取 + 反量化 + 512 窗多相合成，⛔ 不改 vendored `third_party/pl_mpeg`。
    src/runtime/video/mpeg1_layer1.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE lift-pl-mpeg)
# =====================================================================================
# M4 · 纹理影片 = 真 DirectShow 服务端的**协议核心**（契约：docs/movie-dshow-protocol.md）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ 本段只落**新模块 + pure 测试**：⛔ 还没接 `src/shims/quartz_video.cpp`
#   （下一段才把 IGraphBuilder / IMediaControl / IMediaPosition 的槽接过来）。
#   `runtime/dshow/` = 图状态机（filter 表 / 接线 / 控制 / 位置 / 泵）+ 宿主侧
#   IPin / IMemAllocator / IMediaSample 的 guest 可见 COM 对象 + AM_MEDIA_TYPE 构造。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/dshow/audio_render.cpp
    src/runtime/dshow/graph.cpp
    src/runtime/dshow/media_type.cpp
    src/runtime/dshow/objects.cpp
    src/runtime/dshow/guest_invoke.cpp
    src/runtime/dshow/decoder_feed.cpp)
# =====================================================================================
# M2 · PNG 解码（`D3DXCreateTextureFromFileInMemory` 的真解码 + 上传）
#   `REQ-01M738VYG0DP3TNJKYDSA49J7H` —— 三张 2048² Live2D 图集页（`texserial=21/22/23`）
#   原先"只读文件头、像素全 0"。`runtime/png_decode.cpp` = libpng **简化 API** 的解码层，
#   `shims/d3dx9.cpp` 把它解出来的 RGBA 经**既有** `d3d9::lockRect/unlockRect` 写进纹理 arena。
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ libpng 本来就躺在 vcpkg 安装树里（freetype 的传递依赖）—— 但那是**幽灵依赖**：
#   不显式 find_package + 链接，换一次依赖树或去掉 freetype 就会在链接期炸。
#   `vcpkg.json` 的 `dependencies` 里也已显式加 `libpng`（端口已装 ⇒ 不触发重建）。
# ★ 判据见 `tests/d3dx9.cpp` 的 `d3dx9/texture-from-memory` / `d3dx9/texture-from-memory-png`
#   （8×8 内嵌 PNG 的逐像素 + 脏区/版本不变量 + 坏输入不 trap）/ `d3dx9/png-decode`
#   （模块级：RGBA / 调色板 / 灰度 + 坏输入矩阵）/ `d3dx9/texture-upload-rollback`
#   （上传失败的失败面：arena + 状态块回滚）。
# =====================================================================================
find_package(PNG REQUIRED)
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/png_decode.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE PNG::PNG)

# =====================================================================================
# D3DX9 · binary `.x` 解析器（`src/runtime/d3dx9_x.{h,cpp}`；host-only）
#   `D3DXLoadMeshHierarchyFromXInMemory` 的第一刀（C1）：把 `xof 0303bin0032` / `xof 0303bzip0032`
#   解成 `Document`（帧树 + mesh 的规范 FVF 形态 + 材质）。下一棒 C2 才接 guest 回调 / ID3DXMesh。
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ MSZip（`bzip` 容器）用 **zlib**：`inflateInit2(-15)` + 块头 `CK` + 32 KiB 窗口续用。
#   zlib 本来是 libpng 的传递依赖 —— 但那是**幽灵依赖**，和上面 PNG 段同一个理由，这里显式
#   `find_package` + 链接；`vcpkg.json` 的 dependencies 也显式列了 `zlib`（端口已装 ⇒ 不触发重建）。
# ★ 判据见 `tests/d3dx9_x.cpp`（CTest `d3dx9/x-parse`）：合成 binary `.x` 的逐字段 + bzip 往返 +
#   反例矩阵 + 可选的真实 `SAKURA1.X`（`LIFT_D3DX_X_SAMPLE`）。
# =====================================================================================
find_package(ZLIB REQUIRED)
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/d3dx9_x.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE ZLIB::ZLIB)

# =====================================================================================
# D3DX9 · mesh hierarchy loader（`D3DXLoadMeshHierarchyFromXInMemory` + `ID3DXMesh`）
#   `src/runtime/d3dx9_mesh.{h,cpp}` = 状态块 / 数据上传 / 查询（不认 COM）；
#   `src/shims/d3dx9_mesh.{h,cpp}` = 导出 shim + 29 槽方法表 + `registerD3DX9MeshShims`。
#   VB/IB 的对象工厂在 `shims/d3d9_buffers.h`（由 `shims/d3d9.cpp` 导出，⛔ 不复制方法表）。
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ 判据见 `tests/d3dx9_mesh.cpp`（CTest `d3dx9/mesh-hierarchy`，pure）：
#   合成 binary `.x` → guest 的 4 槽 ID3DXAllocateHierarchy → 帧树/容器字段归属 →
#   ID3DXMesh 的 FVF/计数/锁定字节/属性表 → 反例（坏 magic / fvf==0）+ 未实现槽的 loud trap。
# =====================================================================================
target_sources(emulator-lift-runtime PRIVATE
    src/runtime/d3dx9_mesh.cpp
    src/shims/d3dx9_mesh.cpp)

# =====================================================================================
# 控制层（`--control-root`）：WebSocket over `boost::asio` / `boost::beast` + `nlohmann::json`
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ 依赖从**清单**来（`vcpkg.json`；⛔ 不手工 vcpkg install、⛔ 不改 out/vcpkg_installed/）：
#   `boost-asio`（`"default-features": false`）+ `boost-beast` + `nlohmann-json`。
#   ⚠ 实测：`boost-beast` 依赖 `boost-asio` 时**没有**写 default-features ⇒ vcpkg 的"特性可加"模型
#     会把 asio 的默认特性重新打开 ⇒ 仍然装了 `boost-context` / `boost-date-time`（各一个静态库）。
#     这是**依赖账的事实**，记在报告里（design-ws §1.2 的"35 个 header-only 端口"因此不成立）。
# ★ `control_ws.cpp` 是**唯一** include beast 的 TU；nlohmann 另有一个消费者
#   `src/plugin/plugin_config.cpp`（2026-11-25，`ctx.config` 的 JSON 文本层；头是 PIMPL）。
#   别的 TU 只 include `runtime/control.h` / `plugin/plugin_config.h`（零第三方头 ⇒ 编译时间不受影响）。
# =====================================================================================
find_package(Boost CONFIG REQUIRED COMPONENTS asio beast)
find_package(nlohmann_json CONFIG REQUIRED)
target_sources(emulator-lift-runtime PRIVATE
    # `control_snapshot.cpp` = 快照的**主线程取数**（位置走 engine_marker 的唯一公式；⛔ 不碰 GPU）。
    #   它**不** include beast / nlohmann ⇒ pure CTest 可以直接驱动它。
    src/runtime/control_snapshot.cpp
    src/runtime/control_ws.cpp
    # ★ 发行 bundle 清单（`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）：`bundle_manifest.cpp` 是**唯一**
    #   include nlohmann 的 runtime TU（头 nlohmann-free）；pure CTest 直接驱动 `verifyBundleManifest`。
    src/runtime/bundle_manifest.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE
    Boost::asio Boost::beast nlohmann_json::nlohmann_json)
