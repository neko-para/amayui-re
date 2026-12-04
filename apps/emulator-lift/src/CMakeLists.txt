# 产品库与产品 target：core / runtime / vendor / app / core DLL / 两个壳 / GUI / install。
# `aot/CMakeLists.txt` 只负责 AOT 生成（lift-gen / closure / part obj）；产品 target 定义在本文件。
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
    # S4IC / LZSS 解压的纯函数（测试侧的 S4 目录读取复用这一份生产实现）。
    runtime/lzss.cpp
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
    runtime/lift_intrinsics.cpp)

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

# ---- LTO 是唯一形状（2026-12-04 起）：运行库一侧的接线 --------------------------------
# `lift_abi.cpp` 的符号（lift_tick / lift_note_write / lift_dyn）恒编 bitcode —— 只有同一趟 LTO
# 里的叶子才可能被内联。source file properties 只对**本目录**定义的 target 生效 ⇒ 这一半放在这里。
# win32 另加 /Ob2：RelWithDebInfo 的 /Ob1 会被 clang-cl 落成函数级 noinline，LTO 结构上内联不了。
if(WIN32)
    set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto;/Ob2")
else()
    set(_LIFT_AOT_ABI_COMPILE_OPTS "-flto")
endif()
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/runtime/lift_abi.cpp"
    PROPERTIES COMPILE_OPTIONS "${_LIFT_AOT_ABI_COMPILE_OPTS}")
# 运行库里始终有 lift_abi bitcode ⇒ 每个链它的 target 的链接行都要 -flto。
target_link_options(emulator-lift-runtime INTERFACE -flto)
if(LIFT_AOT_LTO_RUNTIME)
    # 只把 runtime（含 shims）编 bitcode；core 保持普通对象。
    # ★ 不把 `-flto` 挂到 core：GUI 壳经 app-config → core 继承它，会撞"薄壳不许 -flto"的形状断言；
    #   core 不是本选项的语义面（选项名是 runtime），普通对象仍可被 core DLL 的 LTO 链接闭包消费。
    target_compile_options(emulator-lift-runtime PRIVATE -flto)
endif()

# =====================================================================================
# `emulator-lift-app`：CLI / GUI 同一份 AOT 装配库（runApp + AOT 运行时装配）。
# 生成物 `.obj` ⛔ 不进静态库（避免归档 bitcode / EXTERNAL_OBJECT 的边角）。
# =====================================================================================
add_library(emulator-lift-app STATIC aot/aot_app.cpp aot/aot_host.cpp)
target_link_libraries(emulator-lift-app PUBLIC emulator-lift-runtime)
lift_enable_warnings(emulator-lift-app)
# `--overlay-index` 的编译期根（开发树 = <repo>/dist/adv-overlay）；运行时只在目录里有 manifest 时才用。
target_compile_definitions(emulator-lift-app PRIVATE
    LIFT_ADV_OVERLAY_DIR="${PROJECT_SOURCE_DIR}/../../dist/adv-overlay")
# 标准字体（插件 / UI 绘制的缺省 face）：dev 指向仓库内 Sarasa Gothic SC；
# 文件不存在 ⇒ 运行时继续按系统字体查找。
target_compile_definitions(emulator-lift-app PRIVATE
    LIFT_STD_FONT_PATH="${PROJECT_SOURCE_DIR}/../../corpus/assets/fonts/SarasaGothicSC/SarasaGothicSC-Regular.ttf")
if(LIFT_AOT_HOST_DEPTH_GUARD)
    target_compile_definitions(emulator-lift-app PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
endif()

add_subdirectory(aot)

# =====================================================================================
# 薄壳 `emulator-lift-aot`：只导入 core DLL 的 runApp（链接边在 core DLL 建立之后）。
# =====================================================================================
add_executable(emulator-lift-aot aot/aot_main.cpp)
if(MSVC)
    # clang-cl 也走这一支：/MAP / /STACK 交给 lld-link。
    target_link_options(emulator-lift-aot PRIVATE "/MAP:${PROJECT_BINARY_DIR}/emulator-lift-aot.map")
    # 宿主栈请求 32 MB（只预留、按需提交）：S7 之后每个 guest call = 一个宿主 call。
    target_link_options(emulator-lift-aot PRIVATE "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 链接器驱动语法差异：Apple ld64 只认小写 -map，GNU ld / ld.lld 只认大写 -Map。
    if(APPLE)
        target_link_options(emulator-lift-aot PRIVATE "-Wl,-map,${PROJECT_BINARY_DIR}/emulator-lift-aot.map")
    else()
        target_link_options(emulator-lift-aot PRIVATE "-Wl,-Map,${PROJECT_BINARY_DIR}/emulator-lift-aot.map")
    endif()
endif()
lift_enable_warnings(emulator-lift-aot)

# ---- Win32 资源：真机图标 + VERSIONINFO（模板 + ico 拷进构建目录，按 target 各一份 .rc）----
if(WIN32)
    set(LIFT_WIN_ASSET_DIR "${PROJECT_SOURCE_DIR}/assets/win")
    set(LIFT_WIN_RC_TEMPLATE "${LIFT_WIN_ASSET_DIR}/emulator.rc.in")
    set(LIFT_WIN_ICO_SRC "${LIFT_WIN_ASSET_DIR}/amayui.ico")
    set(LIFT_WIN_RC_DIR "${PROJECT_BINARY_DIR}/assets/win")
    set(LIFT_WIN_RC_AOT "${LIFT_WIN_RC_DIR}/emulator-lift-aot.rc")
    set(LIFT_WIN_RC_GUI "${LIFT_WIN_RC_DIR}/AGE-CN.rc")
    set(LIFT_WIN_ICO "${LIFT_WIN_RC_DIR}/amayui.ico")

    if(NOT EXISTS "${LIFT_WIN_ICO_SRC}")
        message(FATAL_ERROR "win32 resources: missing icon asset ${LIFT_WIN_ICO_SRC}")
    endif()

    # VERSIONINFO 的 FILEVERSION / PRODUCTVERSION 要 4 段数字 ⇒ 由 PROJECT_VERSION 拼。
    set(LIFT_VERSION_QUAD "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
    set(LIFT_VERSION_STRING "${PROJECT_VERSION}")

    set(LIFT_RC_INTERNAL_NAME "emulator-lift-aot")
    set(LIFT_RC_ORIGINAL_FILENAME "emulator-lift-aot.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_AOT}" @ONLY)
    set(LIFT_RC_INTERNAL_NAME "AGE-CN")
    set(LIFT_RC_ORIGINAL_FILENAME "AGE-CN.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_GUI}" @ONLY)
    # `.rc` 的 ICON 按 RC 编译器自己的工作目录解析 ⇒ ico 拷到 .rc 同目录。
    configure_file("${LIFT_WIN_ICO_SRC}" "${LIFT_WIN_ICO}" COPYONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_ICO_SRC}")

    lift_apply_win_resources(emulator-lift-aot "${LIFT_WIN_RC_AOT}" "${LIFT_WIN_ICO}")
endif()

# =====================================================================================
# `emulator-lift-aot-core`（SHARED）：唯一一份 AOT LTO 的落点。
# 组成 = part obj（IR）+ app + runtime；lift_abi.cpp 必须和它们在同一个链接里才会被内联。
# 导出面只有 `lift::aot::runApp`；两个壳从 import lib 只导入这一个符号。
# =====================================================================================
if(LIFT_AOT_OBJS)
    add_library(emulator-lift-aot-core SHARED ${LIFT_AOT_OBJS})
    # ★ 2026-12-04（A 部分实测）：`EXTERNAL_OBJECT` 的 `.obj` 不会自动进 Ninja 图（见
    #   `src/aot/CMakeLists.txt` 的 `emulator-lift-aot-objs`）⇒ 必须显式 order-only 依赖，
    #   否则改 `.ll` 后 core 静默链旧对象（undefined symbol / 旧语义）。
    if(TARGET emulator-lift-aot-objs)
        add_dependencies(emulator-lift-aot-core emulator-lift-aot-objs)
    endif()
else()
    # 替身（缺 clang / 执行源 / closure.txt）：仍产出 DLL，运行期由 runApp 响亮报告并 exit 1。
    file(WRITE "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
         "// generated stub: no AOT IR in this tree (see src/aot/CMakeLists.txt stub branch)\n")
    add_library(emulator-lift-aot-core SHARED "${LIFT_AOT_DIR}/lift_aot_stub.cpp")
endif()
# 只有 EXTERNAL_OBJECT / 无 C++ TU 的 SHARED 库：链接语言必须显式给。
set_target_properties(emulator-lift-aot-core PROPERTIES LINKER_LANGUAGE CXX)
target_link_libraries(emulator-lift-aot-core PRIVATE
    # WHOLE_ARCHIVE 是导出面的必要条件：runApp 的定义在 app 的成员对象里，其 dllexport 指令
    # 只有在成员被链接器拉进来时才被处理（否则 DLL 的 export table 是空的）。
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,emulator-lift-app>"
    emulator-lift-runtime)
# runApp 的定义在 aot_app.cpp（属于 app）⇒ 编它的 target 必须看到 LIFT_CORE_EXPORTS。
target_compile_definitions(emulator-lift-app PRIVATE LIFT_CORE_EXPORTS)
target_compile_definitions(emulator-lift-aot-core INTERFACE LIFT_CORE_IMPORT)
# 壳要 include aot/aot_app.h / ui/config_ui.h ⇒ 由 DLL 的 PUBLIC 头目录提供。
target_include_directories(emulator-lift-aot-core INTERFACE ${PROJECT_SOURCE_DIR}/src)
if(MSVC)
    target_link_options(emulator-lift-aot-core PRIVATE
        "/MAP:${PROJECT_BINARY_DIR}/emulator-lift-aot-core.map"
        # 与薄 exe 同一档：线程栈来自主 exe 的 PE 头，这里保留是为了 DLL 自身入口口径一致。
        "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 驱动语法差异与两个壳同口径（Apple ld64 只认小写 -map）。
    if(APPLE)
        target_link_options(emulator-lift-aot-core PRIVATE
            "-Wl,-map,${PROJECT_BINARY_DIR}/emulator-lift-aot-core.map")
    else()
        target_link_options(emulator-lift-aot-core PRIVATE
            "-Wl,-Map,${PROJECT_BINARY_DIR}/emulator-lift-aot-core.map")
    endif()
endif()
# 薄壳：只导入 runApp。⛔ 不链 app（否则 app + runtime 又被静态链进 exe = 两份代码 / 两份状态）。
target_link_libraries(emulator-lift-aot PRIVATE emulator-lift-aot-core)

# LTO 是唯一形状的链接面（2026-12-04 起）：core DLL 恒带 -flto（8 份 part + lift_abi.cpp 都是
# bitcode）；壳里没有 IR，⛔ 不带（由 `lift_assert_aot_shape` 断言）。Linux 与 mac / win32 同形状，
# ⛔ 不再有"未验证"告警。
target_link_options(emulator-lift-aot-core PRIVATE -flto)
message(STATUS
    "emulator-lift-aot: LIFT_AOT_LTO_RUNTIME=${LIFT_AOT_LTO_RUNTIME} (shape=${LIFT_AOT_SHAPE})")

# =====================================================================================
# 配置载入（GUI 与 pure CTest 用；CLI ⛔ 不链 —— CLI 不读配置）。
# app_config_json.cpp 是唯一 include nlohmann 的 TU，只依赖 core。
# =====================================================================================
add_library(emulator-lift-app-config STATIC aot/app_config.cpp aot/app_config_json.cpp)
target_link_libraries(emulator-lift-app-config
    PUBLIC emulator-lift-core nlohmann_json::nlohmann_json)
target_include_directories(emulator-lift-app-config PUBLIC ${PROJECT_SOURCE_DIR}/src)
lift_enable_warnings(emulator-lift-app-config)

# =====================================================================================
# GUI target = 发行入口（配置窗口 + require_game_dir）。壳只导入 runApp；
# config_ui.cpp / config_window.cpp 仍编进壳（改 UI 不重跑 LTO）。⛔ 不加 WIN32 位
# （控制台是 stderr / --help 的前提）。
# =====================================================================================
# Dear ImGui 1.93（vcpkg port；features: sdl3-binding + sdl3-renderer-binding + freetype）。
# ★ 只给 GUI 壳：CLI / core / 生成物 / 测试都不链它（ImGui 只是配置窗口的渲染面）。
find_package(imgui CONFIG REQUIRED)
add_executable(emulator-lift-gui aot/gui_main.cpp ui/config_ui.cpp ui/config_window.cpp)
# 只导入 runApp。SDL 显式给壳：配置窗口直接用 SDL3 + SDL_Renderer3。
target_link_libraries(emulator-lift-gui PRIVATE
    emulator-lift-aot-core emulator-lift-app-config SDL3::SDL3 imgui::imgui)
if(APPLE)
    # ★ macOS 走 CMake 原生 bundle：Contents/MacOS/AGE-CN + Info.plist + Resources/AppIcon.icns
    #   都由 CMake 生成 / 打包，不再由 package 脚本手工拼 .app。
    # dev 构建不读 release/CHANGELOG（版本号不参与开发路径）；固定一个可测试的 dev 版本。
    # release zip 要版本号时显式 -DLIFT_BUNDLE_SHORT_VERSION=X.Y。
    set(LIFT_BUNDLE_SHORT_VERSION "0.0.0" CACHE STRING
        "mac CFBundleShortVersionString for dev builds (release can override)")
    string(REGEX REPLACE "[^0-9]" "" LIFT_BUNDLE_VERSION "${LIFT_BUNDLE_SHORT_VERSION}")
    if(NOT LIFT_BUNDLE_VERSION)
        set(LIFT_BUNDLE_VERSION "0")
    endif()
    set(LIFT_MAC_INFO_PLIST "${PROJECT_BINARY_DIR}/assets/mac/Info.plist")
    configure_file("${PROJECT_SOURCE_DIR}/assets/mac/Info.plist.in"
                   "${LIFT_MAC_INFO_PLIST}" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/assets/mac/Info.plist.in")

    find_program(LIFT_NODE_EXECUTABLE NAMES node)
    if(NOT LIFT_NODE_EXECUTABLE)
        message(FATAL_ERROR "mac GUI bundle: 需要 node 来生成 AppIcon.icns（CMake 找不到 node）")
    endif()
    set(LIFT_MAC_ICON_SRC "${PROJECT_SOURCE_DIR}/assets/win/amayui.ico")
    set(LIFT_MAC_ICNS "${PROJECT_BINARY_DIR}/assets/mac/AppIcon.icns")
    add_custom_command(
        OUTPUT "${LIFT_MAC_ICNS}"
        COMMAND "${LIFT_NODE_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/../../tools/make-icns.mjs"
                "${LIFT_MAC_ICON_SRC}" "${LIFT_MAC_ICNS}"
        DEPENDS "${LIFT_MAC_ICON_SRC}" "${PROJECT_SOURCE_DIR}/../../tools/make-icns.mjs"
                "${PROJECT_SOURCE_DIR}/../../tools/lib/icns.mjs"
        COMMENT "lift-aot: amayui.ico -> AppIcon.icns"
        VERBATIM)
    add_custom_target(emulator-lift-gui-resources DEPENDS "${LIFT_MAC_ICNS}")

    set_target_properties(emulator-lift-gui PROPERTIES
        OUTPUT_NAME "AGE-CN"
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "AmayuiCN"
        MACOSX_BUNDLE_ICON_FILE "AppIcon"
        MACOSX_BUNDLE_INFO_PLIST "${LIFT_MAC_INFO_PLIST}"
        # install 时由 CMake 把 build-tree 的绝对 rpath 改成 @loader_path；core 在同一个
        # Contents/MacOS 目录，GUI 的 @rpath/libemulator-lift-aot-core.dylib 因此可解析。
        INSTALL_RPATH "@loader_path")
    set_target_properties(emulator-lift-aot-core PROPERTIES INSTALL_NAME_DIR "@rpath")
    set_source_files_properties("${LIFT_MAC_ICNS}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(emulator-lift-gui PRIVATE "${LIFT_MAC_ICNS}")
else()
    set_target_properties(emulator-lift-gui PROPERTIES OUTPUT_NAME "AGE-CN")
endif()
# 开发构建（distRoot = out/）没有 fonts/ ⇒ 配置窗口用仓库主字体兜底；发行包仍优先
# <distRoot>/fonts/Amayui-CN_cnjp.ttf。⛔ 不链 runtime（只借用同一个路径常量）。
target_compile_definitions(emulator-lift-gui PRIVATE
    LIFT_GUI_FONT_PATH="${LIFT_HOST_FONT_PATH}")
if(MSVC)
    target_link_options(emulator-lift-gui PRIVATE
        "/MAP:${PROJECT_BINARY_DIR}/emulator-lift-gui.map" "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(APPLE)
        target_link_options(emulator-lift-gui PRIVATE "-Wl,-map,${PROJECT_BINARY_DIR}/emulator-lift-gui.map")
    else()
        target_link_options(emulator-lift-gui PRIVATE "-Wl,-Map,${PROJECT_BINARY_DIR}/emulator-lift-gui.map")
    endif()
endif()
lift_enable_warnings(emulator-lift-gui)
if(WIN32)
    # 玩家看到的图标属于 GUI（发行入口）⇒ 用 GUI 自己那份 RC（AGE-CN.exe）。
    lift_apply_win_resources(emulator-lift-gui "${LIFT_WIN_RC_GUI}" "${LIFT_WIN_ICO}")
endif()

lift_assert_aot_shape("${LIFT_AOT_OBJS}")

# =====================================================================================
# GUI install tree：CMake 负责“二进制 + core dylib/DLL + install rpath”；签名归 package。
# package / gui-config-preflight 只认这个确定路径，⛔ 不再在构建树里找 GUI 入口。
#   mac:  <prefix>/AmayuiCN.app/Contents/MacOS/{AGE-CN,libemulator-lift-aot-core.dylib}
#   win:  <prefix>/{AGE-CN.exe,emulator-lift-aot-core.dll}
#   linux:<prefix>/{AGE-CN,libemulator-lift-aot-core.so}
# =====================================================================================
if(APPLE)
    # CMake 的 MACOSX_BUNDLE 产物是完整的 AGE-CN.app（Info.plist / 图标 /
    # Contents/MacOS/AGE-CN 都由 CMake 放好）；install 只负责整包落 prefix，
    # 之后 `install(CODE)` 把目录名改成发行名 AmayuiCN.app；ad-hoc 签名由 package 做。
    install(TARGETS emulator-lift-gui
        BUNDLE DESTINATION "."
        COMPONENT gui)
    install(TARGETS emulator-lift-aot-core
        LIBRARY DESTINATION "AGE-CN.app/Contents/MacOS"
        COMPONENT gui)
else()
    install(TARGETS emulator-lift-gui
        RUNTIME DESTINATION "."
        COMPONENT gui)
    install(TARGETS emulator-lift-aot-core
        RUNTIME DESTINATION "."
        LIBRARY DESTINATION "."
        COMPONENT gui)
endif()
if(APPLE)
    # CMake 只做 bundle 目录改名；ad-hoc 签名由外部 package 脚本在最终分发包上执行一次
    # （Ninja 构建树不负责签名；package 用 codesign --force --deep --sign -）。
    install(CODE [[
        # CMake 的 bundle 名由 target OUTPUT_NAME 决定（AGE-CN.app）；发行目录名固定
        # AmayuiCN.app，因此在 install 阶段做一次纯 rename（不重写 bundle 内容）。
        if(EXISTS "${CMAKE_INSTALL_PREFIX}/AGE-CN.app")
            if(EXISTS "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
                file(REMOVE_RECURSE "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
            endif()
            file(RENAME "${CMAKE_INSTALL_PREFIX}/AGE-CN.app" "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
        endif()
        # 构建树可能残留旧签名的 _CodeSignature；install tree 必须无签名，
        # 由 package 对最终 .app 统一签一次。
        file(REMOVE_RECURSE "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app/Contents/_CodeSignature")
    ]] COMPONENT gui)
endif()

set(LIFT_GUI_STAGE "${PROJECT_BINARY_DIR}/gui-stage")
set(LIFT_GUI_RESOURCE_DEP "")
if(APPLE)
    set(LIFT_GUI_RESOURCE_DEP emulator-lift-gui-resources)
endif()
add_custom_command(
    OUTPUT "${LIFT_GUI_STAGE}/.stamp"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIFT_GUI_STAGE}"
    COMMAND ${CMAKE_COMMAND} --install "${PROJECT_BINARY_DIR}"
            --prefix "${LIFT_GUI_STAGE}" --component gui
    COMMAND ${CMAKE_COMMAND}
            -DBUILD_DIR=${PROJECT_BINARY_DIR}
            -DSTAGE_DIR=${LIFT_GUI_STAGE}
            -P "${PROJECT_SOURCE_DIR}/cmake/stage_gui.cmake"
    DEPENDS emulator-lift-gui emulator-lift-aot-core ${LIFT_GUI_RESOURCE_DEP}
            "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
            "${CMAKE_BINARY_DIR}/cmake_install.cmake"
    COMMENT "stage GUI install tree (AGE-CN + core dylib/DLL) -> out/gui-stage"
    VERBATIM)
add_custom_target(emulator-lift-gui-stage DEPENDS "${LIFT_GUI_STAGE}/.stamp")


# 顶层两条形状 CTest 与两个测试读这些值；目录局部变量只在子目录作用域可见 ⇒ 逐级回传。
foreach(_lift_v IN ITEMS LIFT_AOT_DIR LIFT_AOT_CLOSURE LIFT_AOT_INTRINSICS LIFT_AOT_AGE_EXE
                           LIFT_AOT_IR_TARGET_CPU LIFT_AOT_IR_TARGET_FEATURES)
    set(${_lift_v} "${${_lift_v}}" PARENT_SCOPE)
endforeach()
