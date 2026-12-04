# 产品库与产品 target（S1a：只重排库 / 闭包；**target 名与产物名不变**）。
# 分层（架构 §2，依赖只向下）：
#   emulator-lift-aot / emulator-lift-gui（两个壳，只导入 DLL）
#     └ emulator-lift-aot-core（SHARED，唯一 LTO 落点；导出 runApp + 配置 API）
#          ├ WHOLE_ARCHIVE entry（runApp + app_config*；LIFT_CORE_EXPORTS 只在这一档）
#          └ amayui-runtime（STATIC 聚合）
#               └ aot → plugin → win32-shim → win32-obj → ui → host → core
# 测试面（不属产品）：lift-build（构建期）、lift-interp（解释器）、lift-session（Machine + feeder）。
# `aot/CMakeLists.txt` 只负责 AOT 生成（lift-build / gen / closure / part obj）；产品 target 在本文件。
# 产品二进制落 out/ 根；测试 exe 由顶层测试块改到 out/tests（这里先定下产品侧的落点）。
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

# QuickJS-ng（vendor）建 lift-qjs；ui 的脚本适配器链它。二进制目录保持 out/third_party/quickjs-ng。
add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/quickjs-ng"
                 "${PROJECT_BINARY_DIR}/third_party/quickjs-ng")

# =====================================================================================
# `core`：执行核心 + 小对象原语 + shim 框架 + 诊断 decode（架构 §2 / §3）。
# ★ 这份清单被**两份** target 编：产品的 `core` 与构建期的 `lift-build`（后者另加 gen TU）。
#   两份编进**两个不同二进制**是故意的；同一个 exe 里只许一份（ODR）。
# ★ 成员集合按"它是不是执行核心 / 对象原语 / shim 框架 / 诊断 decode"切，⛔ 不按目录切：
#   `execInsn`（`exec.cpp`）/ `exec_integer` / `exec_control` / `BlockCache` 归 `lift-interp`；
#   `exec_fpu` / `exec_string` / `fpu_bridge` 归产品 `aot`（`lift_abi` 的 `lift_rep_bulk` /
#   `lift_x87_sem` 要调它们）；`Machine` 归 `lift-session`；音频 feeder 归 `lift-session`。
# =====================================================================================
set(LIFT_CORE_SOURCES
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
    runtime/cp932.cpp
    # vfs / host_encoding：`image.cpp`（PE 载入）依赖它们 ⇒ 归 core（否则 core 反向依赖 host）。
    runtime/vfs.cpp
    runtime/host_encoding.cpp
    runtime/shims.cpp
    runtime/heap.cpp
    runtime/handles.cpp
    runtime/com.cpp
    runtime/surface.cpp
    runtime/region.cpp
    runtime/seh.cpp
    runtime/guest_call.cpp
    runtime/fault_state.cpp
    runtime/fault_diag.cpp
    runtime/engine_marker.cpp
    runtime/pe_resource.cpp
    runtime/lzss.cpp
    corpus/lst_index.cpp
    # S1a 拆出的三个 core TU（op_class 出 exec.cpp / 纯语义 helper / 诊断）
    core/op_class.cpp
    core/semantics.cpp
    core/diag.cpp)

add_library(core STATIC ${LIFT_CORE_SOURCES})
target_include_directories(core PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(core PRIVATE Zydis::Zydis SDL3::SDL3)
if(WIN32)
    # host_encoding.cpp 的 CommandLineToArgvW（argv 的 UTF-8 重建）。
    target_link_libraries(core PRIVATE shell32)
endif()
target_compile_features(core PUBLIC cxx_std_20)
lift_enable_warnings(core)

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
# `host`：宿主平台（audio / video / input / present / cursor / font 栅格 / 消息框 / VFS 的上层用法）。
# ⛔ 只经 `core` 的访存 / 时钟 / 日志原语；地址空间 / guest 对象模型都在下层或上层。
# =====================================================================================
add_library(host STATIC
    runtime/audio.cpp
    runtime/video/movie_decoder.cpp
    runtime/video/mpeg1_layer1.cpp
    runtime/budget.cpp
    runtime/present.cpp
    runtime/screen_sample.cpp
    runtime/frame_blit.cpp
    runtime/cursor_map.cpp
    runtime/window_scale.cpp
    runtime/host_cursor.cpp
    runtime/font.cpp
    runtime/message_box.cpp
    runtime/clipboard.cpp
    runtime/bundle_manifest.cpp
    runtime/token_phase0_report.cpp
    runtime/instr_hook.cpp
    runtime/pixel_format.cpp)
target_include_directories(host PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(host PUBLIC core SDL3::SDL3)
target_link_libraries(host PRIVATE
    Zydis::Zydis
    Freetype::Freetype
    lift-pl-mpeg
    nlohmann_json::nlohmann_json
    Boost::asio
    Boost::beast)
# 宿主字体路径由顶层注入（源码不硬写相对路径；CLI 的 --font 是调试覆盖）。
# `ui/raster.cpp` 与 `entry/aot_app.cpp` 也要这个值 ⇒ PUBLIC。
target_compile_definitions(host PUBLIC LIFT_HOST_FONT_PATH="${LIFT_HOST_FONT_PATH}")
target_compile_features(host PUBLIC cxx_std_20)
lift_enable_warnings(host)

# =====================================================================================
# `ui`：游戏内 UI（display list / 光栅 / Present 合成 / 命中 / 脚本接口 / 插件面）。
# 也放 intent / edit sink（脚本接口的词汇；plugin 与 ui 共用，放在 ui 里避免 ui→plugin 反向边）。
# =====================================================================================
add_library(ui STATIC
    runtime/intent_queue.cpp
    runtime/intent_executor.cpp
    runtime/edit_sink.cpp
    runtime/engine_frames.cpp
    runtime/script_globals.cpp
    ui/raster.cpp
    ui/present_ui.cpp
    ui/hit.cpp
    ui/script_quickjs.cpp)
target_include_directories(ui PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(ui PUBLIC core host lift-qjs)
# 开发回退根：--plugin / HUD 解析在源码树里找脚本。
target_compile_definitions(ui PUBLIC LIFT_UI_SCRIPT_DIR="${PROJECT_SOURCE_DIR}/scripts/ui")
target_compile_features(ui PUBLIC cxx_std_20)
lift_enable_warnings(ui)

# =====================================================================================
# `win32-obj`：guest 可见对象模型（窗口 / 消息 / 定时器 / D3D9 / DDraw / DShow / 输入状态机）。
# ★ 输入与控制的"施加"函数要 `WindowManager`（本 target 的对象）⇒ 它们也归这里：
#   `input*` / `control_input` / `pointer_core` / `control_ws` / `control_snapshot`。
# =====================================================================================
add_library(win32-obj STATIC
    runtime/host_window.cpp
    runtime/winmm_context.cpp
    runtime/winmm_timers.cpp
    runtime/input.cpp
    runtime/input_device.cpp
    runtime/input_script.cpp
    runtime/control_input.cpp
    runtime/pointer_core.cpp
    runtime/control_snapshot.cpp
    runtime/control_ws.cpp
    runtime/d3d9.cpp
    runtime/d3d9_pipeline.cpp
    runtime/d3d9_gpu.cpp
    runtime/d3dx9_sprite.cpp
    runtime/d3dx9_x.cpp
    runtime/d3dx9_mesh.cpp
    runtime/ddraw_surface.cpp
    runtime/math.cpp
    runtime/png_decode.cpp
    runtime/present_sdl.cpp
    runtime/dshow/audio_render.cpp
    runtime/dshow/graph.cpp
    runtime/dshow/media_type.cpp
    runtime/dshow/objects.cpp
    runtime/dshow/guest_invoke.cpp
    runtime/dshow/decoder_feed.cpp)
target_include_directories(win32-obj PUBLIC ${PROJECT_SOURCE_DIR}/src)
# present_sdl.cpp 调 ui 的合成入口（presentUi / hit）⇒ 单向下行边；ui 不反向 include 本 target。
target_link_libraries(win32-obj PUBLIC host ui glm::glm core)
target_link_libraries(win32-obj PRIVATE
    Zydis::Zydis
    Microsoft::DirectXMath
    PNG::PNG
    ZLIB::ZLIB)
if(WIN32)
    # d3d9_gpu.cpp 用 D3DCompile 在运行时把 HLSL 编成 DXBC。
    target_link_libraries(win32-obj PRIVATE d3dcompiler)
endif()
if(APPLE)
    # host_cursor.cpp 的 CGWarpMouseCursorPosition / CGEvent* 在 ApplicationServices 里。
    target_link_libraries(win32-obj PRIVATE "-framework ApplicationServices")
endif()
target_compile_features(win32-obj PUBLIC cxx_std_20)
lift_enable_warnings(win32-obj)

# =====================================================================================
# `win32-shim`：guest Win32 / D3D9 / DDraw / DSound / DShow / winmm 的接口层（`shims/**`）。
# 用户裁决的边界名；只做参数搬运与 guest 语义。
# =====================================================================================
add_library(win32-shim STATIC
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
    shims/kernel32_bootstrap.cpp
    shims/user32_menu.cpp
    shims/user32_window.cpp
    shims/user32_input.cpp
    shims/user32_resource.cpp
    shims/gdi32_boot.cpp
    shims/gdi32_object.cpp
    shims/gdi32_font.cpp
    shims/gdi32_region.cpp
    shims/ddraw.cpp
    shims/d3d9.cpp
    shims/d3dx9.cpp
    shims/d3dx9_effect.cpp
    shims/d3dx9_mesh.cpp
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
    shims/quartz_video.cpp)
target_include_directories(win32-shim PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(win32-shim PUBLIC core win32-obj host)
target_compile_features(win32-shim PUBLIC cxx_std_20)
lift_enable_warnings(win32-shim)

# =====================================================================================
# `plugin`：单插件运行时适配层（QJS 的宿主侧；`quickjs.h` 只在 `ui/script_quickjs.cpp`）。
# =====================================================================================
add_library(plugin STATIC
    plugin/guest_read.cpp
    plugin/plugin_host.cpp
    plugin/plugin_appdata.cpp
    plugin/plugin_config.cpp
    plugin/plugin_patch_index.cpp
    plugin/plugin_search.cpp
    plugin/plugin_index.cpp)
target_include_directories(plugin PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin PUBLIC ui core host)
target_link_libraries(plugin PRIVATE nlohmann_json::nlohmann_json)
# 开发根：--plugin <id> 查 <exeDir>/scripts/plugins 与源码树的同目录（发行 / 开发两档）。
target_compile_definitions(plugin PUBLIC LIFT_PLUGIN_DIR="${PROJECT_SOURCE_DIR}/scripts/plugins")
target_compile_features(plugin PUBLIC cxx_std_20)
lift_enable_warnings(plugin)

# =====================================================================================
# `aot`：AOT 执行臂（aot_run / aot_host / aot_feeder / aot_winmm / lift_abi / lift_intrinsics /
# exec_fpu / exec_string / fpu_bridge / 诊断）。
# ★ `aot_dispatch.cpp` / `call_diag.cpp` **不在**这里：4 个 dispatch 测试各自编它们（各自的
#   `lift_table.inc`）；产品 DLL 把它们直接列进源。否则会重复定义 / 两份派发表。
# =====================================================================================
add_library(aot STATIC
    aot/aot_run.cpp
    aot/aot_host.cpp
    aot/aot_feeder.cpp
    aot/aot_winmm.cpp
    runtime/lift_abi.cpp
    runtime/lift_intrinsics.cpp
    runtime/exec_fpu.cpp
    runtime/exec_string.cpp
    runtime/fpu_bridge.cpp
    aot/memcpy_diag.cpp
    aot/window_prof.cpp
    aot/frame_bucket.cpp
    runtime/window_profile.cpp)
target_include_directories(aot PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(aot PUBLIC plugin win32-shim win32-obj ui host core)
if(LIFT_AOT_HOST_DEPTH_GUARD)
    target_compile_definitions(aot PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
endif()
target_compile_features(aot PUBLIC cxx_std_20)
lift_enable_warnings(aot)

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
target_link_options(aot INTERFACE -flto)
if(LIFT_AOT_LTO_RUNTIME)
    # 只把 runtime 一侧（aot + ui + plugin + win32-shim + win32-obj + host）编 bitcode；core 保持普通对象。
    # ★ 不把 `-flto` 挂到 core：GUI 壳经 DLL → core 的 include 面继承它，会撞"薄壳不许 -flto"的形状断言。
    foreach(_t IN ITEMS aot ui plugin win32-shim win32-obj host)
        target_compile_options(${_t} PRIVATE -flto)
    endforeach()
endif()

# =====================================================================================
# `lift-build` / `emulator-lift-gen` / `emulator-lift-closure` / part obj（构建期，不属产品）。
# =====================================================================================
add_subdirectory(aot)

# =====================================================================================
# `entry`：`runApp` + 配置 API（`app_config*`）。**`LIFT_CORE_EXPORTS` 只在这一档**。
# =====================================================================================
add_library(entry STATIC
    aot/aot_app.cpp
    aot/app_config.cpp
    aot/app_config_json.cpp)
target_include_directories(entry PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(entry PUBLIC aot)
target_link_libraries(entry PRIVATE nlohmann_json::nlohmann_json)
# `--overlay-index` 的编译期根（开发树 = <repo>/dist/adv-overlay）；运行时只在目录里有 manifest 时才用。
target_compile_definitions(entry PRIVATE
    LIFT_CORE_EXPORTS
    LIFT_ADV_OVERLAY_DIR="${PROJECT_SOURCE_DIR}/../../dist/adv-overlay"
    # 标准字体（插件 / UI 绘制的缺省 face）：dev 指向仓库内 Sarasa Gothic SC；
    # 文件不存在 ⇒ 运行时继续按系统字体查找。
    LIFT_STD_FONT_PATH="${PROJECT_SOURCE_DIR}/../../corpus/assets/fonts/SarasaGothicSC/SarasaGothicSC-Regular.ttf"
    LIFT_AOT_SHAPE="${LIFT_AOT_SHAPE}"
    LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT_ACTUAL})
if(LIFT_AOT_HOST_DEPTH_GUARD)
    target_compile_definitions(entry PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
endif()
target_compile_features(entry PUBLIC cxx_std_20)
lift_enable_warnings(entry)

# =====================================================================================
# `amayui-runtime`：产品聚合（aot + ui + plugin + 下层），只 `target_link_libraries` 消费下层。
# 自己有一个 anchor TU（CMake 不给"无源 STATIC"）；没有语义。
# =====================================================================================
add_library(amayui-runtime STATIC core/runtime_anchor.cpp)
target_include_directories(amayui-runtime PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(amayui-runtime PUBLIC
    aot plugin win32-shim win32-obj ui host core
    SDL3::SDL3 glm::glm lift-qjs)
target_compile_features(amayui-runtime PUBLIC cxx_std_20)
lift_enable_warnings(amayui-runtime)

# =====================================================================================
# `emulator-lift-aot-core`（SHARED）：唯一一份 AOT LTO 的落点（S1a 产物名不变）。
# 组成 = part obj（IR）+ aot_dispatch + call_diag + WHOLE_ARCHIVE entry + amayui-runtime。
# 导出面 = `entry` 的 `runApp` + 配置 API；两个壳从 import lib 只导入这些符号。
# =====================================================================================
set(LIFT_AOT_PRODUCT_SOURCES aot/aot_dispatch.cpp aot/call_diag.cpp)
if(LIFT_AOT_OBJS)
    add_library(emulator-lift-aot-core SHARED ${LIFT_AOT_OBJS} ${LIFT_AOT_PRODUCT_SOURCES})
    # ★ 2026-12-04（A 部分实测）：`EXTERNAL_OBJECT` 的 `.obj` 不会自动进 Ninja 图（见
    #   `src/aot/CMakeLists.txt` 的 `emulator-lift-aot-objs`）⇒ 必须显式 order-only 依赖，
    #   否则改 `.ll` 后 core 静默链旧对象（undefined symbol / 旧语义）。
    if(TARGET emulator-lift-aot-objs)
        add_dependencies(emulator-lift-aot-core emulator-lift-aot-objs)
    endif()
    if(TARGET emulator-lift-aot-generated)
        add_dependencies(emulator-lift-aot-core emulator-lift-aot-generated)
    endif()
    # `aot_dispatch.cpp` `#include "lift_table.inc"`（生成物）⇒ 文件级依赖（clean build 的并行坑）。
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/aot/aot_dispatch.cpp"
        PROPERTIES OBJECT_DEPENDS "${LIFT_AOT_DIR}/lift_table.inc")
    target_compile_definitions(emulator-lift-aot-core PRIVATE LIFT_AOT_HAS_GENERATED=1)
else()
    # 替身（缺 clang / 执行源 / closure.txt）：仍产出 DLL，运行期由 runApp 响亮报告并 exit 1。
    file(WRITE "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
         "// generated stub: no AOT IR in this tree (see src/aot/CMakeLists.txt stub branch)\n")
    add_library(emulator-lift-aot-core SHARED "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
                ${LIFT_AOT_PRODUCT_SOURCES})
endif()
# 只有 EXTERNAL_OBJECT / 无 C++ TU 的 SHARED 库：链接语言必须显式给。
set_target_properties(emulator-lift-aot-core PROPERTIES LINKER_LANGUAGE CXX)
target_include_directories(emulator-lift-aot-core PRIVATE "${LIFT_AOT_DIR}")
target_link_libraries(emulator-lift-aot-core PRIVATE
    # WHOLE_ARCHIVE 是导出面的必要条件：runApp / 配置 API 的定义在 entry 的成员对象里，其
    # dllexport 指令只有在成员被链接器拉进来时才被处理（否则 DLL 的 export table 是空的）。
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,entry>"
    amayui-runtime)
# `LIFT_CORE_IMPORT` 是 DLL 的 INTERFACE 定义 ⇒ 两个壳自动拿到 `dllimport`。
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
# LTO 是唯一形状的链接面（2026-12-04 起）：core DLL 恒带 -flto（8 份 part + lift_abi.cpp 都是
# bitcode）；壳里没有 IR，⛔ 不带（由 `lift_assert_aot_shape` 断言）。Linux 与 mac / win32 同形状。
target_link_options(emulator-lift-aot-core PRIVATE -flto)
lift_enable_warnings(emulator-lift-aot-core)
message(STATUS
    "emulator-lift-aot: LIFT_AOT_LTO_RUNTIME=${LIFT_AOT_LTO_RUNTIME} (shape=${LIFT_AOT_SHAPE})")

# =====================================================================================
# 薄壳 `emulator-lift-aot`（S1a **保留旧名 / 旧产物名**）：只导入 core DLL 的 runApp。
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
# 薄壳：只导入 runApp。⛔ 不链 amayui-runtime / entry（否则静态链进第二份代码 / 两份状态）。
target_link_libraries(emulator-lift-aot PRIVATE emulator-lift-aot-core)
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
# `lift-config`：**只给测试**的配置静态库（`lift-gui-config` 用；S1a 的裁决二选一取"少改测试"）。
# 与 `entry` 编同一份 `app_config*`（不同二进制，不共享 target）；GUI 壳走 DLL 的导出面。
# ⛔ 产品路径不要链它（产品用 `entry`）。
# =====================================================================================
add_library(lift-config STATIC aot/app_config.cpp aot/app_config_json.cpp)
target_include_directories(lift-config PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(lift-config PUBLIC core)
target_link_libraries(lift-config PRIVATE nlohmann_json::nlohmann_json)
target_compile_features(lift-config PUBLIC cxx_std_20)
lift_enable_warnings(lift-config)

# =====================================================================================
# GUI target = 发行入口（配置窗口 + require_game_dir）。壳只导入 DLL 的 runApp + 配置 API；
# config_ui.cpp / config_window.cpp 仍编进壳（改 UI 不重跑 LTO）。⛔ 不加 WIN32 位
# （控制台是 stderr / --help 的前提）。
# =====================================================================================
# Dear ImGui 1.93（vcpkg port；features: sdl3-binding + sdl3-renderer-binding + freetype）。
# ★ 只给 GUI 壳：CLI / core / 生成物 / 测试都不链它（ImGui 只是配置窗口的渲染面）。
find_package(imgui CONFIG REQUIRED)
add_executable(emulator-lift-gui aot/gui_main.cpp ui/config_ui.cpp ui/config_window.cpp)
# ★ 壳的 `aot/app_paths.h` 在头内 inline 调 `utf8ToWide` / `wideToUtf8`（宿主编码原语）。
#   旧的 `emulator-lift-app-config` 静态链把 `host_encoding.o` 带进壳；S1a 取消那个中间层之后，
#   壳必须自己编这一份 TU（⛔ 不从 DLL 导出内部符号 —— 那会扩大导出面；壳与 DLL 是两个二进制，
#   各一份不构成 ODR 问题）。
target_sources(emulator-lift-gui PRIVATE runtime/host_encoding.cpp)
if(WIN32)
    # host_encoding.cpp 的 argvUtf8 用 CommandLineToArgvW（shell32）。
    target_link_libraries(emulator-lift-gui PRIVATE shell32)
endif()
# 只导入 runApp + 配置 API。SDL 显式给壳：配置窗口直接用 SDL3 + SDL_Renderer3。
target_link_libraries(emulator-lift-gui PRIVATE
    emulator-lift-aot-core SDL3::SDL3 imgui::imgui)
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

# =====================================================================================
# 解释器 / 测试面（**不属产品**）：
#   `lift-interp` = execInsn / exec_integer / exec_control / BlockCache（不含 core）；
#   `lift-session` = Machine + 解释器 FeederGuestRunner + 诊断适配（链 amayui-runtime + lift-interp）。
# ★ 测试链这两档 ⇒ 复用产品那份 `core`（同一 exe 只一份），⛔ 不另编一份 core。
# =====================================================================================
add_library(lift-interp STATIC
    runtime/exec.cpp
    runtime/exec_integer.cpp
    runtime/exec_control.cpp
    interp/block_cache.cpp)
target_include_directories(lift-interp PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(lift-interp PUBLIC cxx_std_20)
lift_enable_warnings(lift-interp)

add_library(lift-session STATIC
    runtime/machine.cpp
    session/audio_interp_feeder.cpp)
target_include_directories(lift-session PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(lift-session PUBLIC amayui-runtime lift-interp)
target_compile_features(lift-session PUBLIC cxx_std_20)
lift_enable_warnings(lift-session)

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
