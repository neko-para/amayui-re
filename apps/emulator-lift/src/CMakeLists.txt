# 产品库与产品 target（S1b：target / 产物名 = `amayui` / `amayui-cli` / `amayui-core`）。
# 分层（架构 §2，依赖只向下）：
#   amayui-cli / amayui（两个壳，只导入 DLL）
#     └ amayui-core（SHARED，唯一 LTO 落点；导出 runApp + 配置 API）
#          ├ WHOLE_ARCHIVE entry（runApp + app_config*；LIFT_CORE_EXPORTS 只在这一档）
#          └ amayui-runtime（STATIC 聚合）
#               └ aot → plugin → win32-shim → win32-obj → ui → host → core
# 测试面（不属产品）：只剩 lift-build（构建期）。解释器 / `Machine` / 解释器音频 feeder 已删除。
# `gen/CMakeLists.txt` 只负责 AOT 生成（lift-build / gen / closure / part obj）；产品 target 在本文件。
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
#   `exec_fpu` / `exec_string` / `fpu_bridge` 归产品 `aot`（`lift_abi` 的 `lift_rep_bulk` /
#   `lift_x87_sem` 要调它们）。解释器面（`execInsn` / `exec_integer` / `exec_control` /
#   `BlockCache` / `Machine` / 解释器音频 feeder）已随 `lift-interp` / `lift-session` 删除。
# =====================================================================================
set(LIFT_CORE_SOURCES
    core/memory.cpp
    # fault 追加现场的线程级种子：写种子的是 memory.cpp（平台 handler，在本 target）
    # ⇒ 种子定义必须也在这里，否则 gen 链接 undefined。
    core/fault_diag_seed.cpp
    core/sha256.cpp
    core/image.cpp
    # AGERC.DLL 当真实 guest 模块装载的纯函数体（`Machine::loadAgercModule` 与测试夹具共用）。
    core/agerc_load.cpp
    core/mnemonics.cpp
    core/decode.cpp
    core/x86.cpp
    # 单令牌（guest 执行互斥）：主线程按块取、音频 feeder 每块取。
    core/guest_token.cpp
    core/cp932.cpp
    # vfs / host_encoding：`image.cpp`（PE 载入）依赖它们 ⇒ 归 core（否则 core 反向依赖 host）。
    core/vfs.cpp
    core/host_encoding.cpp
    core/shims.cpp
    core/heap.cpp
    core/handles.cpp
    core/com.cpp
    core/surface.cpp
    core/region.cpp
    core/seh.cpp
    core/guest_call.cpp
    core/fault_state.cpp
    core/fault_diag.cpp
    core/engine_marker.cpp
    # 启动期脚本索引（name ↔ id；S4IC/S4AC/S4AI 的 TOC 解析 + LZSS；Phase 2a）。
    core/script_index.cpp
    core/pe_resource.cpp
    core/lzss.cpp
    core/lst_index.cpp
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
    host/audio.cpp
    host/video/movie_decoder.cpp
    host/video/mpeg1_layer1.cpp
    host/budget.cpp
    host/present.cpp
    host/frame_blit.cpp
    host/cursor_map.cpp
    host/window_scale.cpp
    host/host_cursor.cpp
    host/font.cpp
    host/message_box.cpp
    host/clipboard.cpp
    host/bundle_manifest.cpp
    host/token_phase0_report.cpp
    host/instr_hook.cpp
    host/age_insn_profile.cpp
    host/pixel_format.cpp)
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
# `ui/raster.cpp` 与 `entry/run_app.cpp` 也要这个值 ⇒ PUBLIC。
target_compile_definitions(host PUBLIC LIFT_HOST_FONT_PATH="${LIFT_HOST_FONT_PATH}")
target_compile_features(host PUBLIC cxx_std_20)
lift_enable_warnings(host)

# =====================================================================================
# `ui`：游戏内 UI（display list / 光栅 / Present 合成 / 命中 / 脚本接口 / 插件面）。
# 也放 intent / edit sink（脚本接口的词汇；plugin 与 ui 共用，放在 ui 里避免 ui→plugin 反向边）。
# =====================================================================================
add_library(ui STATIC
    ui/intent_queue.cpp
    ui/intent_executor.cpp
    ui/edit_sink.cpp
    ui/engine_frames.cpp
    ui/guest_string.cpp
    ui/script_globals.cpp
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
#   ★ `control_input` / `control_ws` 是 **dev control 面** ⇒ 只在 `LIFT_DEV_CONTROL=ON` 时进 target
#     （见本块末尾的 `target_sources`）。`control_snapshot` 恒编（无 beast；值类型被宿主共用）。
# =====================================================================================
add_library(win32-obj STATIC
    win32-obj/host_window.cpp
    win32-obj/winmm_context.cpp
    win32-obj/winmm_timers.cpp
    win32-obj/input.cpp
    win32-obj/input_device.cpp
    win32-obj/input_script.cpp
    win32-obj/pointer_core.cpp
    win32-obj/control_snapshot.cpp
    win32-obj/d3d9.cpp
    win32-obj/d3d9_pipeline.cpp
    win32-obj/d3d9_gpu.cpp
    win32-obj/d3dx9_sprite.cpp
    win32-obj/d3dx9_x.cpp
    win32-obj/d3dx9_mesh.cpp
    win32-obj/ddraw_surface.cpp
    win32-obj/math.cpp
    win32-obj/png_decode.cpp
    win32-obj/present_sdl.cpp
    win32-obj/dshow/audio_render.cpp
    win32-obj/dshow/graph.cpp
    win32-obj/dshow/media_type.cpp
    win32-obj/dshow/objects.cpp
    win32-obj/dshow/guest_invoke.cpp
    win32-obj/dshow/decoder_feed.cpp)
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

# ★ dev control（记录项 4）：控制层源**只在 `LIFT_DEV_CONTROL=ON` 时进 target**。
#   `control_ws.cpp` 是唯一带 beast / nlohmann 的 TU，`control_input.cpp` 是暂停态 click/move 的
#   落地面；两者都只服务 `--control-root`。OFF 档产品里这条命令面不存在 ⇒ 整个 TU 不编，
#   链接面自然没有 `Control` / `ControlInput` 符号（`input.h` 的 `atPoint` 调用也在 `#if` 内）。
#   ★ `control_snapshot.cpp`（无 beast）留在上面：它的值类型是 `ControlHostSide` 的一部分，
#     与端点是否编译无关。
if(LIFT_DEV_CONTROL)
    target_sources(win32-obj PRIVATE
        win32-obj/control_input.cpp
        win32-obj/control_ws.cpp)
endif()

# =====================================================================================
# `win32-shim`：guest Win32 / D3D9 / DDraw / DSound / DShow / winmm 的接口层（`win32-shim/**`）。
# 用户裁决的边界名；只做参数搬运与 guest 语义。
# =====================================================================================
add_library(win32-shim STATIC
    win32-shim/register.cpp
    win32-shim/register_import_gaps.cpp
    win32-shim/kernel32_sync.cpp
    win32-shim/kernel32_mem.cpp
    win32-shim/kernel32_error_tls.cpp
    win32-shim/kernel32_process.cpp
    win32-shim/kernel32_file.cpp
    win32-shim/kernel32_time.cpp
    win32-shim/kernel32_string.cpp
    win32-shim/kernel32_agerc.cpp
    win32-shim/kernel32_version.cpp
    win32-shim/kernel32_bootstrap.cpp
    win32-shim/user32_menu.cpp
    win32-shim/user32_window.cpp
    win32-shim/user32_input.cpp
    win32-shim/user32_resource.cpp
    win32-shim/gdi32_boot.cpp
    win32-shim/gdi32_object.cpp
    win32-shim/gdi32_font.cpp
    win32-shim/gdi32_region.cpp
    win32-shim/ddraw.cpp
    win32-shim/d3d9.cpp
    win32-shim/d3dx9.cpp
    win32-shim/d3dx9_effect.cpp
    win32-shim/d3dx9_mesh.cpp
    win32-shim/dynamic_exports.cpp
    win32-shim/shell32.cpp
    win32-shim/shlwapi.cpp
    win32-shim/imagehlp.cpp
    win32-shim/advapi32_registry.cpp
    win32-shim/winmm_audio.cpp
    # DirectSound silent 层：假句柄 + 动态导出 + 真 guest 内存的 Lock（⛔ 不静默 no-op）。
    win32-shim/dsound.cpp
    win32-shim/winmm_joystick.cpp
    win32-shim/mf_video.cpp
    # DirectShow / AMultiMediaStream 形状层。
    win32-shim/quartz_video.cpp)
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
    plugin/plugin_script_bins.cpp
    plugin/plugin_config.cpp
    plugin/plugin_patch_index.cpp
    plugin/plugin_search.cpp
    plugin/plugin_index.cpp
    # 注入引擎脚本派发表的 opcode 业务层（0x3F2 / 操作数取值器 / 表项安装器 / cmd=1 格式化）。
    # ★ POC 私有 opcode（块边界探针那条路）已于 2026-12-09 删除（测试用、无消费者；见 `core/plugin_opcode_ea.h` 头注）。
    plugin/plugin_script_opcode_install.cpp
    plugin/plugin_script_operands.cpp
    plugin/plugin_script_format.cpp
    plugin/plugin_script_opcode.cpp)
target_include_directories(plugin PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(plugin PUBLIC ui win32-obj core host)
target_link_libraries(plugin PRIVATE nlohmann_json::nlohmann_json)
# 开发根：--plugin <id> 查 <exeDir>/scripts/plugins 与源码树的同目录（发行 / 开发两档）。
target_compile_definitions(plugin PUBLIC LIFT_PLUGIN_DIR="${PROJECT_SOURCE_DIR}/scripts/plugins")
target_compile_features(plugin PUBLIC cxx_std_20)
lift_enable_warnings(plugin)

# =====================================================================================
# `aot`：AOT 执行臂（aot_run / aot_host / aot_feeder / aot_winmm / host_hook / lift_abi /
# exec_fpu / exec_string / fpu_bridge / 诊断）。
# ★ `aot_dispatch.cpp` **不在**这里：dispatch 测试各自编它们（各自的 `lift_table.inc`）；
#   产品 DLL 把它直接列进源。否则会重复定义 / 两份派发表。
# =====================================================================================
add_library(aot STATIC
    aot/aot_run.cpp
    # S4b：`pumpSeh` 的边界判据（可测的纯函数；`tests/seh_boundary.cpp` 直驱）。
    aot/seh_boundary.cpp
    aot/aot_host.cpp
    aot/aot_feeder.cpp
    aot/aot_winmm.cpp
    aot/host_hook.cpp
    aot/lift_abi.cpp
    # ★ S4a（复审 P0）：`lift_call_guest_sync` 的**弱符号**占位（OFF / 没有生成物的消费方）。
    #   ON 生成物的强定义在链接期覆盖它；缺接缝时探针返回 0 ⇒ `runApp` 启动即响亮停。
    aot/lift_sync_stub.cpp
    aot/exec_fpu.cpp
    aot/exec_string.cpp
    aot/fpu_bridge.cpp
    aot/window_prof.cpp
    aot/frame_bucket.cpp
    aot/window_profile.cpp)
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
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/aot/lift_abi.cpp"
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
add_subdirectory(gen)

# =====================================================================================
# `entry`：`runApp` + 配置 API（`app_config*`）。**`LIFT_CORE_EXPORTS` 只在这一档**。
# =====================================================================================
add_library(entry STATIC
    entry/run_app.cpp
    entry/app_config.cpp
    entry/app_config_json.cpp
    entry/cli_config.cpp
    entry/cli_config_json.cpp)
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
# ★ S4a（复审 P0）：ON 构建（`LIFT_AOT_PROTO_DABI` / `_FILE` 任一非空）⇒ 生成物**必须**定义
#   同步调用接缝（`@lift_call_guest_sync` + `@lift_call_guest_sync_present`）。
#   `runApp` 在这条门下**启动即硬检查探针**：缺接缝 ⇒ 响亮停（exit 2），⛔ 不许静默退回旧 resume。
#   ⛔ 不是新 option：由既有两个变量派生；OFF 不编这段（原语合法缺席）。
if(NOT LIFT_AOT_PROTO_DABI STREQUAL "" OR NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL "")
    target_compile_definitions(entry PRIVATE LIFT_AOT_HAS_PROTO_DABI=1)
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
# `amayui-core`（SHARED）：唯一一份 AOT LTO 的落点（S1b 起 target / 产物名 = `amayui-core`）。
# 组成 = part obj（IR）+ aot_dispatch + WHOLE_ARCHIVE entry + amayui-runtime。
# 导出面 = `entry` 的 `runApp` + 配置 API；两个壳从 import lib 只导入这些符号。
# =====================================================================================
set(LIFT_AOT_PRODUCT_SOURCES aot/aot_dispatch.cpp)
if(LIFT_AOT_OBJS)
    add_library(amayui-core SHARED ${LIFT_AOT_OBJS} ${LIFT_AOT_PRODUCT_SOURCES})
    # ★ 2026-12-04（A 部分实测）：`EXTERNAL_OBJECT` 的 `.obj` 不会自动进 Ninja 图（见
    #   `src/gen/CMakeLists.txt` 的 `emulator-lift-aot-objs`）⇒ 必须显式 order-only 依赖，
    #   否则改 `.ll` 后 core 静默链旧对象（undefined symbol / 旧语义）。
    if(TARGET emulator-lift-aot-objs)
        add_dependencies(amayui-core emulator-lift-aot-objs)
    endif()
    if(TARGET emulator-lift-aot-generated)
        add_dependencies(amayui-core emulator-lift-aot-generated)
    endif()
    # `aot_dispatch.cpp` `#include "lift_table.inc"`（生成物）⇒ 文件级依赖（clean build 的并行坑）。
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/aot/aot_dispatch.cpp"
        PROPERTIES OBJECT_DEPENDS "${LIFT_AOT_DIR}/lift_table.inc")
    target_compile_definitions(amayui-core PRIVATE LIFT_AOT_HAS_GENERATED=1)
else()
    # 替身（缺 clang / 执行源 / closure.txt）：仍产出 DLL，运行期由 runApp 响亮报告并 exit 1。
    file(WRITE "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
         "// generated stub: no AOT IR in this tree (see src/gen/CMakeLists.txt stub branch)\n")
    add_library(amayui-core SHARED "${LIFT_AOT_DIR}/lift_aot_stub.cpp"
                ${LIFT_AOT_PRODUCT_SOURCES})
endif()
# 只有 EXTERNAL_OBJECT / 无 C++ TU 的 SHARED 库：链接语言必须显式给。
set_target_properties(amayui-core PROPERTIES LINKER_LANGUAGE CXX)
target_include_directories(amayui-core PRIVATE "${LIFT_AOT_DIR}")
target_link_libraries(amayui-core PRIVATE
    # WHOLE_ARCHIVE 是导出面的必要条件：runApp / 配置 API 的定义在 entry 的成员对象里，其
    # dllexport 指令只有在成员被链接器拉进来时才被处理（否则 DLL 的 export table 是空的）。
    "$<LINK_LIBRARY:WHOLE_ARCHIVE,entry>"
    amayui-runtime)
# `LIFT_CORE_IMPORT` 是 DLL 的 INTERFACE 定义 ⇒ 两个壳自动拿到 `dllimport`。
target_compile_definitions(amayui-core INTERFACE LIFT_CORE_IMPORT)
# 壳要 include entry/run_app.h / gui/config_ui.h ⇒ 由 DLL 的 PUBLIC 头目录提供。
target_include_directories(amayui-core INTERFACE ${PROJECT_SOURCE_DIR}/src)
if(MSVC)
    target_link_options(amayui-core PRIVATE
        "/MAP:${PROJECT_BINARY_DIR}/amayui-core.map"
        # 与薄 exe 同一档：线程栈来自主 exe 的 PE 头，这里保留是为了 DLL 自身入口口径一致。
        "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 驱动语法差异与两个壳同口径（Apple ld64 只认小写 -map）。
    if(APPLE)
        target_link_options(amayui-core PRIVATE
            "-Wl,-map,${PROJECT_BINARY_DIR}/amayui-core.map")
    else()
        target_link_options(amayui-core PRIVATE
            "-Wl,-Map,${PROJECT_BINARY_DIR}/amayui-core.map")
    endif()
endif()
# LTO 是唯一形状的链接面（2026-12-04 起）：core DLL 恒带 -flto（8 份 part + lift_abi.cpp 都是
# bitcode）；壳里没有 IR，⛔ 不带（由 `lift_assert_aot_shape` 断言）。Linux 与 mac / win32 同形状。
target_link_options(amayui-core PRIVATE -flto)
lift_enable_warnings(amayui-core)
message(STATUS
    "amayui-core: LIFT_AOT_LTO_RUNTIME=${LIFT_AOT_LTO_RUNTIME} (shape=${LIFT_AOT_SHAPE})")

# =====================================================================================
# 薄壳 `amayui-cli`（S1b 起 target / 产物名 = `amayui-cli`）：只导入 core DLL 的 runApp。
# =====================================================================================
add_executable(amayui-cli entry/main.cpp)
if(MSVC)
    # clang-cl 也走这一支：/MAP / /STACK 交给 lld-link。
    target_link_options(amayui-cli PRIVATE "/MAP:${PROJECT_BINARY_DIR}/amayui-cli.map")
    # 宿主栈请求 32 MB（只预留、按需提交）：S7 之后每个 guest call = 一个宿主 call。
    target_link_options(amayui-cli PRIVATE "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 链接器驱动语法差异：Apple ld64 只认小写 -map，GNU ld / ld.lld 只认大写 -Map。
    if(APPLE)
        target_link_options(amayui-cli PRIVATE "-Wl,-map,${PROJECT_BINARY_DIR}/amayui-cli.map")
    else()
        target_link_options(amayui-cli PRIVATE "-Wl,-Map,${PROJECT_BINARY_DIR}/amayui-cli.map")
    endif()
endif()
# 薄壳：只导入 runApp。⛔ 不链 amayui-runtime / entry（否则静态链进第二份代码 / 两份状态）。
target_link_libraries(amayui-cli PRIVATE amayui-core)
lift_enable_warnings(amayui-cli)

# ---- Win32 资源：真机图标 + VERSIONINFO（模板 + ico 拷进构建目录，按 target 各一份 .rc）----
if(WIN32)
    set(LIFT_WIN_ASSET_DIR "${PROJECT_SOURCE_DIR}/assets/win")
    set(LIFT_WIN_RC_TEMPLATE "${LIFT_WIN_ASSET_DIR}/emulator.rc.in")
    set(LIFT_WIN_ICO_SRC "${LIFT_WIN_ASSET_DIR}/amayui.ico")
    set(LIFT_WIN_RC_DIR "${PROJECT_BINARY_DIR}/assets/win")
    set(LIFT_WIN_RC_AOT "${LIFT_WIN_RC_DIR}/amayui-cli.rc")
    set(LIFT_WIN_RC_GUI "${LIFT_WIN_RC_DIR}/amayui.rc")
    set(LIFT_WIN_ICO "${LIFT_WIN_RC_DIR}/amayui.ico")

    if(NOT EXISTS "${LIFT_WIN_ICO_SRC}")
        message(FATAL_ERROR "win32 resources: missing icon asset ${LIFT_WIN_ICO_SRC}")
    endif()

    # VERSIONINFO 的 FILEVERSION / PRODUCTVERSION 要 4 段数字 ⇒ 由 PROJECT_VERSION 拼。
    set(LIFT_VERSION_QUAD "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
    set(LIFT_VERSION_STRING "${PROJECT_VERSION}")

    set(LIFT_RC_INTERNAL_NAME "amayui-cli")
    set(LIFT_RC_ORIGINAL_FILENAME "amayui-cli.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_AOT}" @ONLY)
    set(LIFT_RC_INTERNAL_NAME "amayui")
    set(LIFT_RC_ORIGINAL_FILENAME "amayui.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_GUI}" @ONLY)
    # `.rc` 的 ICON 按 RC 编译器自己的工作目录解析 ⇒ ico 拷到 .rc 同目录。
    configure_file("${LIFT_WIN_ICO_SRC}" "${LIFT_WIN_ICO}" COPYONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_ICO_SRC}")

    lift_apply_win_resources(amayui-cli "${LIFT_WIN_RC_AOT}" "${LIFT_WIN_ICO}")
endif()

# =====================================================================================
# `lift-config`：**只给测试**的配置静态库（`lift-gui-config` 用；S1a 的裁决二选一取"少改测试"）。
# 与 `entry` 编同一份 `app_config*`（不同二进制，不共享 target）；GUI 壳走 DLL 的导出面。
# ⛔ 产品路径不要链它（产品用 `entry`）。
# =====================================================================================
add_library(lift-config STATIC entry/app_config.cpp entry/app_config_json.cpp
    entry/cli_config.cpp entry/cli_config_json.cpp)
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
# ★ 产物名（S1b）：GUI 壳 = `amayui.exe` / `amayui.app`（`Contents/MacOS/amayui`）。
#   bundle 目录名由 OUTPUT_NAME 决定；install 路径与 stage_gui 的 `_CodeSignature` 清理
#   都从这一组变量取（⛔ 不在三处各写一个字面量）。
set(LIFT_GUI_OUTPUT_NAME "amayui")
set(LIFT_GUI_APP_NAME "${LIFT_GUI_OUTPUT_NAME}.app")
add_executable(amayui entry/gui_main.cpp gui/config_ui.cpp gui/config_window.cpp)
# ★ 壳的 `entry/app_paths.h` 在头内 inline 调 `utf8ToWide` / `wideToUtf8`（宿主编码原语）。
#   旧的 `emulator-lift-app-config` 静态链把 `host_encoding.o` 带进壳；S1a 取消那个中间层之后，
#   壳必须自己编这一份 TU（⛔ 不从 DLL 导出内部符号 —— 那会扩大导出面；壳与 DLL 是两个二进制，
#   各一份不构成 ODR 问题）。
target_sources(amayui PRIVATE core/host_encoding.cpp)
if(WIN32)
    # host_encoding.cpp 的 argvUtf8 用 CommandLineToArgvW（shell32）。
    target_link_libraries(amayui PRIVATE shell32)
endif()
# 只导入 runApp + 配置 API。SDL 显式给壳：配置窗口直接用 SDL3 + SDL_Renderer3。
target_link_libraries(amayui PRIVATE
    amayui-core imgui::imgui)
if(APPLE)
    # ★ macOS 走 CMake 原生 bundle：`amayui.app/Contents/MacOS/amayui` + Info.plist +
    #   Resources/AppIcon.icns 都由 CMake 生成 / 打包，不再由 package 脚本手工拼 .app。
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
        message(FATAL_ERROR "mac GUI bundle: requires node to generate AppIcon.icns (CMake cannot find node)")
    endif()
    set(LIFT_MAC_ICON_SRC "${PROJECT_SOURCE_DIR}/assets/win/amayui.ico")
    set(LIFT_MAC_ICNS "${PROJECT_BINARY_DIR}/assets/mac/AppIcon.icns")
    add_custom_command(
        OUTPUT "${LIFT_MAC_ICNS}"
        COMMAND "${LIFT_NODE_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/../../tools/make-icns.mjs"
                "${LIFT_MAC_ICON_SRC}" "${LIFT_MAC_ICNS}"
        DEPENDS "${LIFT_MAC_ICON_SRC}" "${PROJECT_SOURCE_DIR}/../../tools/make-icns.mjs"
                "${PROJECT_SOURCE_DIR}/../../tools/lib/icns.mjs"
        COMMENT "amayui: amayui.ico -> AppIcon.icns"
        VERBATIM)
    add_custom_target(amayui-resources DEPENDS "${LIFT_MAC_ICNS}")

    set_target_properties(amayui PROPERTIES
        OUTPUT_NAME "${LIFT_GUI_OUTPUT_NAME}"
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_BUNDLE_NAME "amayui"
        MACOSX_BUNDLE_ICON_FILE "AppIcon"
        MACOSX_BUNDLE_INFO_PLIST "${LIFT_MAC_INFO_PLIST}"
        # install 时由 CMake 把 build-tree 的绝对 rpath 改成 @loader_path；core 在同一个
        # Contents/MacOS 目录，GUI 的 @rpath/libamayui-core.dylib 因此可解析。
        INSTALL_RPATH "@loader_path")
    set_target_properties(amayui-core PROPERTIES INSTALL_NAME_DIR "@rpath")
    set_source_files_properties("${LIFT_MAC_ICNS}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(amayui PRIVATE "${LIFT_MAC_ICNS}")
else()
    set_target_properties(amayui PROPERTIES OUTPUT_NAME "${LIFT_GUI_OUTPUT_NAME}")
endif()
# 开发构建（distRoot = out/）没有 fonts/ ⇒ 配置窗口用仓库主字体兜底；发行包仍优先
# <distRoot>/fonts/Amayui-CN_cnjp.ttf。⛔ 不链 runtime（只借用同一个路径常量）。
target_compile_definitions(amayui PRIVATE
    LIFT_GUI_FONT_PATH="${LIFT_HOST_FONT_PATH}")
if(MSVC)
    target_link_options(amayui PRIVATE
        "/MAP:${PROJECT_BINARY_DIR}/amayui.map" "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    if(APPLE)
        target_link_options(amayui PRIVATE "-Wl,-map,${PROJECT_BINARY_DIR}/amayui.map")
    else()
        target_link_options(amayui PRIVATE "-Wl,-Map,${PROJECT_BINARY_DIR}/amayui.map")
    endif()
endif()
lift_enable_warnings(amayui)
if(WIN32)
    # 玩家看到的图标属于 GUI（发行入口）⇒ 用 GUI 自己那份 RC（amayui.exe）。
    lift_apply_win_resources(amayui "${LIFT_WIN_RC_GUI}" "${LIFT_WIN_ICO}")
endif()

lift_assert_aot_shape("${LIFT_AOT_OBJS}")

# =====================================================================================
# GUI install tree：CMake 负责“二进制 + core dylib/DLL + install rpath”；签名归 package。
# package 只认这个确定路径，⛔ 不再在构建树里找 GUI 入口。
#   mac:  <prefix>/amayui.app/Contents/MacOS/{amayui,libamayui-core.dylib}
#   win:  <prefix>/{amayui.exe,amayui-core.dll}
#   linux:<prefix>/{amayui,libamayui-core.so}
# =====================================================================================
if(APPLE)
    # CMake 的 MACOSX_BUNDLE 产物就是完整的 `amayui.app`（Info.plist / 图标 /
    # Contents/MacOS/amayui 都由 CMake 放好）；install 只负责整包落 prefix；
    # ad-hoc 签名由 package 做。
    install(TARGETS amayui
        BUNDLE DESTINATION "."
        COMPONENT gui)
    install(TARGETS amayui-core
        LIBRARY DESTINATION "${LIFT_GUI_APP_NAME}/Contents/MacOS"
        COMPONENT gui)
else()
    install(TARGETS amayui
        RUNTIME DESTINATION "."
        COMPONENT gui)
    install(TARGETS amayui-core
        RUNTIME DESTINATION "."
        LIBRARY DESTINATION "."
        COMPONENT gui)
endif()
if(APPLE)
    # bundle 目录名已由 OUTPUT_NAME = `${LIFT_GUI_OUTPUT_NAME}` 决定（`amayui.app`），
    # ⛔ 不再做 AGE-CN.app → AmayuiCN.app 的 rename。这里只清掉构建树可能残留的
    # `_CodeSignature`：install tree 必须无签名，由 package 对最终 .app 统一签一次。
    install(CODE "
        file(REMOVE_RECURSE \"\${CMAKE_INSTALL_PREFIX}/${LIFT_GUI_APP_NAME}/Contents/_CodeSignature\")
    " COMPONENT gui)
endif()

set(LIFT_GUI_STAGE "${PROJECT_BINARY_DIR}/gui-stage")
set(LIFT_GUI_RESOURCE_DEP "")
if(APPLE)
    set(LIFT_GUI_RESOURCE_DEP amayui-resources)
endif()
add_custom_command(
    OUTPUT "${LIFT_GUI_STAGE}/.stamp"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${LIFT_GUI_STAGE}"
    COMMAND ${CMAKE_COMMAND} --install "${PROJECT_BINARY_DIR}"
            --prefix "${LIFT_GUI_STAGE}" --component gui
    COMMAND ${CMAKE_COMMAND}
            -DBUILD_DIR=${PROJECT_BINARY_DIR}
            -DSTAGE_DIR=${LIFT_GUI_STAGE}
            -DGUI_APP_NAME=${LIFT_GUI_APP_NAME}
            -P "${PROJECT_SOURCE_DIR}/cmake/stage_gui.cmake"
    DEPENDS amayui amayui-core ${LIFT_GUI_RESOURCE_DEP}
            "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
            "${CMAKE_BINARY_DIR}/cmake_install.cmake"
    COMMENT "stage GUI install tree (amayui + core dylib/DLL) -> out/gui-stage"
    VERBATIM)
add_custom_target(amayui-stage DEPENDS "${LIFT_GUI_STAGE}/.stamp")


# 顶层两条形状 CTest 与两个测试读这些值；目录局部变量只在子目录作用域可见 ⇒ 逐级回传。
foreach(_lift_v IN ITEMS LIFT_AOT_DIR LIFT_AOT_CLOSURE LIFT_AOT_INTRINSICS LIFT_AOT_AGE_EXE
                           LIFT_AOT_IR_TARGET_CPU LIFT_AOT_IR_TARGET_FEATURES)
    set(${_lift_v} "${${_lift_v}}" PARENT_SCOPE)
endforeach()
