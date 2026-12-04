# 产品库：解码 / 语义 / shim 内核（core）、运行期（runtime）、vendor（pl_mpeg / quickjs）与 AOT 子目录。
# 产品二进制落 out/ 根；测试 exe 由顶层测试块改到 out/tests（这里先定下产品侧的落点）。
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

# QuickJS-ng（vendor）建 lift-qjs；runtime 的脚本适配器链它。二进制目录保持 out/third_party/quickjs-ng。
add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/quickjs-ng"
                 "${PROJECT_BINARY_DIR}/third_party/quickjs-ng")

# =====================================================================================
# `emulator-lift-core` = 构建期工具 `emulator-lift-gen` 的默认档链接闭包。
# 不是按目录切的，而是按"gen 真正需要什么"：解码 / 语义 / 内存 / shim 注册表；
# audio / ui / d3d9 / quickjs / freetype / pl-mpeg 只属于运行期。同一个 .cpp
# ⛔ 不许同时进 core 与 runtime（两份定义 = 重复符号 / ODR 漂移）。
# SDL 是例外：vfs.cpp 在闭包里，它用 SDL_TimeToWindows 换算宿主文件时间。
# =====================================================================================
add_library(emulator-lift-core STATIC
    runtime/memory.cpp
    # fault 追加现场的线程级种子：写种子的是 memory.cpp（平台 handler，在本 target）
    # ⇒ 种子定义必须也在这里，否则 gen 链接 undefined。
    runtime/fault_diag_seed.cpp
    runtime/sha256.cpp
    runtime/image.cpp
    runtime/mnemonics.cpp
    runtime/decode.cpp
    runtime/x86.cpp
    # 单令牌（guest 执行互斥）：主线程按块取、音频 feeder 每块取。
    runtime/guest_token.cpp
    runtime/exec.cpp
    runtime/exec_integer.cpp
    runtime/exec_control.cpp
    runtime/exec_string.cpp
    runtime/exec_fpu.cpp
    runtime/fpu_bridge.cpp
    runtime/cp932.cpp
    runtime/vfs.cpp
    runtime/host_encoding.cpp
    runtime/shims.cpp
    corpus/lst_index.cpp)
target_include_directories(emulator-lift-core PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(emulator-lift-core PRIVATE Zydis::Zydis SDL3::SDL3)
if(WIN32)
    # host_encoding.cpp 的 CommandLineToArgvW（argv 的 UTF-8 重建）。
    target_link_libraries(emulator-lift-core PRIVATE shell32)
endif()
target_compile_features(emulator-lift-core PUBLIC cxx_std_20)
lift_enable_warnings(emulator-lift-core)

# =====================================================================================
# vendor MPEG-1 解码器：单文件库，pl_mpeg_impl.cpp 是唯一定义 PL_MPEG_IMPLEMENTATION 的 TU。
# 第三方热点代码，Debug 构建也对它开 -O2。
# =====================================================================================
add_library(lift-pl-mpeg STATIC "${PROJECT_SOURCE_DIR}/third_party/pl_mpeg/pl_mpeg_impl.cpp")
target_include_directories(lift-pl-mpeg PUBLIC ${PROJECT_SOURCE_DIR}/third_party/pl_mpeg)
if(MSVC)
    target_compile_options(lift-pl-mpeg PRIVATE /O2)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(lift-pl-mpeg PRIVATE -O2)
endif()

# =====================================================================================
# `emulator-lift-runtime` = AOT 臂 / 测试共用的运行期。
# fault_state / fault_diag / window_prof / frame_bucket 归这里而不是 AOT target：
# 纯 CTest 只链 runtime，AOT 臂也链它 ⇒ 一份实现两处用。
# =====================================================================================
add_library(emulator-lift-runtime STATIC
    runtime/fault_state.cpp
    runtime/fault_diag.cpp
    aot/window_prof.cpp
    aot/frame_bucket.cpp
    runtime/guest_call.cpp
    runtime/audio.cpp
    runtime/host_window.cpp
    # input.cpp = SDL 事件与机器内注入的唯一汇合点；input_script.cpp = 指令式时间线。
    runtime/input.cpp
    runtime/input_device.cpp
    runtime/input_script.cpp
    # 输入投递层 + 控制层立即队列；⛔ 不在执行循环里被调用。
    runtime/control_input.cpp
    # 指针施加核心（click 两段 / 三个闸门 / 写预算的唯一实现），ControlInput 与 executor 共用。
    runtime/pointer_core.cpp
    runtime/budget.cpp
    # 插件运行时：intent 两级队列 / 六步 pump / Edit 的立即写。
    runtime/intent_queue.cpp
    runtime/intent_executor.cpp
    runtime/edit_sink.cpp
    # 脚本身份（marker）的唯一取数口 + 脚本指令位置钩子（缺省零成本）。
    runtime/engine_marker.cpp
    runtime/instr_hook.cpp
    runtime/pe_resource.cpp
    runtime/surface.cpp
    # 画面特征采样（采样点 = Present）+ present 两档实现。
    runtime/screen_sample.cpp
    runtime/present.cpp
    runtime/present_sdl.cpp
    # 画面 ↔ 客户区 letterbox 映射、--scale 口径、宿主光标 warp 的唯一 OS 出口。
    runtime/cursor_map.cpp
    runtime/window_scale.cpp
    runtime/host_cursor.cpp
    # UI display list 的最终模型子集 + 宿主字体文本栅格化 + 统一合成入口。
    ui/raster.cpp
    ui/present_ui.cpp
    # 宿主自绘模态框（MessageBox）：纯逻辑 + 唯一一处模态循环 + CPU 合成 RGBA8。
    runtime/message_box.cpp
    runtime/frame_blit.cpp
    runtime/d3d9_gpu.cpp
    runtime/ddraw_surface.cpp
    runtime/com.cpp
    runtime/machine.cpp
    # Phase-0 四行读数（tokenhold / holdhist / waithist / shimmax）的唯一实现。
    runtime/token_phase0_report.cpp
    runtime/handles.cpp
    runtime/heap.cpp
    # native override：机制在 native_overrides.cpp，各热点实现按域拆在 native_*.cpp。
    runtime/native_overrides.cpp
    runtime/native_crt.cpp
    runtime/native_lzss.cpp
    runtime/native_image_upload.cpp
    runtime/native_texture_fill.cpp
    runtime/native_glyph.cpp
    runtime/native_map.cpp
    runtime/native_movie.cpp
    runtime/native_block.cpp
    runtime/native_pcm.cpp
    runtime/native_affine.cpp
    runtime/native_voice.cpp
    runtime/native_mdct.cpp
    runtime/native_huffman.cpp
    runtime/native_crc32.cpp
    runtime/window_profile.cpp
    # SEH / C++ EH 的两个 OS 原语（RaiseException / RtlUnwind 的派发状态机）。
    runtime/seh.cpp
    shims/register.cpp
    shims/register_import_gaps.cpp
    shims/kernel32_sync.cpp
    shims/kernel32_mem.cpp
    shims/kernel32_error_tls.cpp
    shims/kernel32_process.cpp
    shims/kernel32_file.cpp
    shims/kernel32_time.cpp
    shims/kernel32_string.cpp
    shims/kernel32_agerc.cpp
    shims/kernel32_version.cpp
    shims/user32_menu.cpp
    shims/user32_window.cpp
    shims/user32_input.cpp
    shims/user32_resource.cpp
    shims/gdi32_boot.cpp
    shims/ddraw.cpp
    shims/dynamic_exports.cpp
    shims/shell32.cpp
    shims/shlwapi.cpp
    shims/imagehlp.cpp
    shims/advapi32_registry.cpp
    shims/winmm_audio.cpp
    # DirectSound silent 层：假句柄 + 动态导出 + 真 guest 内存的 Lock（⛔ 不静默 no-op）。
    shims/dsound.cpp
    shims/winmm_joystick.cpp
    shims/mf_video.cpp
    # DirectShow / AMultiMediaStream 形状层。
    shims/quartz_video.cpp
    shims/kernel32_bootstrap.cpp
    # winmm 定时器服务与第二 guest 上下文（产品路径经 X86::winmm 接它）。
    runtime/winmm_timers.cpp
    runtime/winmm_context.cpp)
target_include_directories(emulator-lift-runtime PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(emulator-lift-runtime
    PUBLIC SDL3::SDL3 emulator-lift-core
    PRIVATE Zydis::Zydis)
if(WIN32)
    # d3d9_gpu.cpp 用 D3DCompile 在运行时把 HLSL 编成 DXBC。
    target_link_libraries(emulator-lift-runtime PRIVATE d3dcompiler)
endif()
if(APPLE)
    # host_cursor.cpp 的 CGWarpMouseCursorPosition / CGEvent* 在 ApplicationServices 里。
    target_link_libraries(emulator-lift-runtime PRIVATE "-framework ApplicationServices")
endif()
target_compile_features(emulator-lift-runtime PUBLIC cxx_std_20)
lift_enable_warnings(emulator-lift-runtime)

# ---- GDI 字体 / 文本（宿主字体 + 三档 GGO）------------------------------------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/font.cpp
    shims/gdi32_object.cpp
    shims/gdi32_font.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE Freetype::Freetype)
# 宿主字体路径由顶层注入（源码不硬写相对路径；CLI 的 --font 是调试覆盖）。
target_compile_definitions(emulator-lift-runtime PRIVATE LIFT_HOST_FONT_PATH="${LIFT_HOST_FONT_PATH}")

# ---- GDI region（矩形表 / 椭圆 / 多边形 + CombineRgn + RGNDATA）----------------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/region.cpp
    shims/gdi32_region.cpp)

# ---- D3D9 最小设备簇 + D3DX9 Sprite / effect + fixed-function 流水线 -------------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/d3d9.cpp
    shims/d3d9.cpp)
target_sources(emulator-lift-runtime PRIVATE
    runtime/d3dx9_sprite.cpp
    shims/d3dx9.cpp)
# d3dx9.cpp 的 registerD3DX9Shims 无条件调 registerD3DX9EffectShims ⇒ effect 必须无条件进 runtime
# （只挂测试开关会让 LIFT_BUILD_TESTS=OFF 的体验版链接 undefined）。
target_sources(emulator-lift-runtime PRIVATE shims/d3dx9_effect.cpp)
target_sources(emulator-lift-runtime PRIVATE runtime/d3d9_pipeline.cpp)

# ---- 公共数学层（D3DX 行主序 ↔ GLM 列主序的唯一适配点；include dir 必须 PUBLIC）-------
target_sources(emulator-lift-runtime PRIVATE
    runtime/math.cpp
    runtime/pixel_format.cpp)
target_link_libraries(emulator-lift-runtime PUBLIC glm::glm)
# DirectXMath 只在 runtime/math.cpp 里用（D3DXMatrixDecompose 的语义真源）⇒ 只 PRIVATE 链。
target_link_libraries(emulator-lift-runtime PRIVATE Microsoft::DirectXMath)

# ---- 宿主侧影片解码：pl_mpeg + MP1 音频（游戏 MVS*.MPG 的音轨是 Layer I）-------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/video/movie_decoder.cpp
    runtime/video/mpeg1_layer1.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE lift-pl-mpeg)

# ---- DirectShow 协议核心（图状态机 + 宿主侧 COM 对象）--------------------------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/dshow/audio_render.cpp
    runtime/dshow/graph.cpp
    runtime/dshow/media_type.cpp
    runtime/dshow/objects.cpp
    runtime/dshow/guest_invoke.cpp
    runtime/dshow/decoder_feed.cpp)

# ---- PNG 解码（D3DXCreateTextureFromFileInMemory 的真解码 + 上传）----------------------
target_sources(emulator-lift-runtime PRIVATE runtime/png_decode.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE PNG::PNG)

# ---- D3DX9 binary .x 解析（MSZip 用 zlib；显式链接，避免幽灵依赖）---------------------
target_sources(emulator-lift-runtime PRIVATE runtime/d3dx9_x.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE ZLIB::ZLIB)

# ---- D3DX9 mesh hierarchy loader + ID3DXMesh（宿主状态块 + 导出 shim）-----------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/d3dx9_mesh.cpp
    shims/d3dx9_mesh.cpp)

# ---- 控制层（WebSocket over boost::asio / beast + nlohmann）----------------------------
# boost-asio / boost-beast / nlohmann-json 都从 vcpkg 清单来；control_ws.cpp 是唯一 include
# beast 的 TU，bundle_manifest.cpp 是唯一 include nlohmann 的 runtime TU（头 nlohmann-free）。
target_sources(emulator-lift-runtime PRIVATE
    runtime/control_snapshot.cpp
    runtime/control_ws.cpp
    runtime/bundle_manifest.cpp)
target_link_libraries(emulator-lift-runtime PRIVATE
    Boost::asio Boost::beast nlohmann_json::nlohmann_json)

# ---- IR ↔ runtime 的 ABI 薄层 + 库内建函数 + 解码缓存 --------------------------------
# 产品二进制也要链它们（lifted 代码 call 的是这两个 C 入口）；不是测试专用。
target_sources(emulator-lift-runtime PRIVATE
    runtime/lift_abi.cpp
    runtime/lift_intrinsics.cpp
    runtime/decode_cache.cpp)

# ---- UI 脚本内核适配器（唯一 include quickjs.h 的产品 TU）-----------------------------
target_sources(emulator-lift-runtime PRIVATE ui/script_quickjs.cpp)
target_link_libraries(emulator-lift-runtime PUBLIC lift-qjs)
# 开发回退根：--plugin / HUD 解析在源码树里找脚本。
target_compile_definitions(emulator-lift-runtime PUBLIC
    LIFT_UI_SCRIPT_DIR="${PROJECT_SOURCE_DIR}/scripts/ui")

# ---- 帧列表 / script global / UI 命中原语 / 系统剪贴板 --------------------------------
target_sources(emulator-lift-runtime PRIVATE
    runtime/engine_frames.cpp
    runtime/script_globals.cpp
    ui/hit.cpp
    runtime/clipboard.cpp)

# ---- QJS 单插件运行时适配层（src/plugin/**；⛔ 不 include quickjs.h）-------------------
target_sources(emulator-lift-runtime PRIVATE
    plugin/guest_read.cpp
    plugin/plugin_host.cpp
    plugin/plugin_appdata.cpp
    plugin/plugin_config.cpp
    plugin/plugin_patch_index.cpp
    plugin/plugin_search.cpp
    plugin/plugin_index.cpp)
# 开发根：--plugin <id> 查 <exeDir>/scripts/plugins 与源码树的同目录（发行 / 开发两档）。
target_compile_definitions(emulator-lift-runtime PUBLIC
    LIFT_PLUGIN_DIR="${PROJECT_SOURCE_DIR}/scripts/plugins")

# ---- AOT 可选项：宿主 call 深度探针（代码在 lift_abi.cpp 的 lift_tick 里）-------------
if(LIFT_AOT_HOST_DEPTH_GUARD)
    target_compile_definitions(emulator-lift-runtime PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
endif()

# ---- LTO 档：运行库一侧的接线 ---------------------------------------------------------
# lift_abi.cpp 的符号（lift_tick / lift_note_write / lift_dyn）要进 LTO，那个 TU 必须是 bitcode。
# source file properties 只对**本目录**定义的 target 生效 ⇒ 这一半放在这里（runtime 定义处）。
# win32 另加 /Ob2：RelWithDebInfo 的 /Ob1 会被 clang-cl 落成函数级 noinline，LTO 结构上内联不了。
if(LIFT_AOT_LTO)
    if(LIFT_AOT_LTO_ABI)
        if(WIN32)
            set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto;/Ob2")
        else()
            set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto")
        endif()
        set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/runtime/lift_abi.cpp"
            PROPERTIES COMPILE_OPTIONS "${_LIFT_AOT_ABI_COMPILE_OPTS}")
    endif()
    if(LIFT_AOT_LTO_RUNTIME)
        target_compile_options(emulator-lift-runtime PRIVATE -flto)
        target_compile_options(emulator-lift-core PRIVATE -flto)
        # core 里出现 bitcode ⇒ 直接链 core 的 target（默认档的 gen）也要 -flto。
        target_link_options(emulator-lift-core INTERFACE -flto)
    endif()
    if(LIFT_AOT_LTO_ABI OR LIFT_AOT_LTO_RUNTIME)
        # 运行库里出现 bitcode ⇒ 每个链它的 target 的链接行都要 -flto。
        target_link_options(emulator-lift-runtime INTERFACE -flto)
    endif()
endif()

add_subdirectory(aot)

# 顶层两条形状 CTest 与两个测试读这些值；目录局部变量只在子目录作用域可见 ⇒ 逐级回传。
foreach(_lift_v IN ITEMS LIFT_AOT_DIR LIFT_AOT_CLOSURE LIFT_AOT_INTRINSICS LIFT_AOT_AGE_EXE
                           LIFT_AOT_IR_TARGET_CPU LIFT_AOT_IR_TARGET_FEATURES)
    set(${_lift_v} "${${_lift_v}}" PARENT_SCOPE)
endforeach()
