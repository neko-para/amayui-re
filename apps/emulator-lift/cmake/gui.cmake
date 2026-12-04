# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# 配置载入（GUI 与 pure CTest 用；**CLI ⛔ 不链** —— CLI target 不读配置）
#   ★ `app_config_json.cpp` 是**唯一** include nlohmann 的 TU；CLI 的 app 库零第三方 JSON 依赖。
#   ★ 只依赖 core（`openHostFileUtf8` / `utf8ToWide`），不拖 runtime。
# =====================================================================================
add_library(emulator-lift-app-config STATIC
    src/aot/app_config.cpp
    src/aot/app_config_json.cpp)
target_link_libraries(emulator-lift-app-config
    PUBLIC emulator-lift-core nlohmann_json::nlohmann_json)
target_include_directories(emulator-lift-app-config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
lift_enable_warnings(emulator-lift-app-config)

# =====================================================================================
# GUI target = **发行入口**（配置界面 + `require_game_dir`）
# ★ 必须定义在 `if(LIFT_BUILD_TESTS)` **之前**（那个块把产物目录改成 `out/tests/`）。
# ★ core DLL 是唯一形状 ⇒ 壳只导入 `runApp`（⛔ 不链 app / runtime）；`config_ui.cpp` 仍编进壳
#   （改 UI 不重跑 LTO）。
# ★ ⛔ 不加 `WIN32` 位：控制台子系统是 stderr / `--help` 可见的前提（图标由 RC 提供）。
# ★ mac 上 SDL 是静态库 ⇒ GUI 不引入新 dylib（判据：`otool -L out/emulator-lift-gui`）。
# =====================================================================================
add_executable(emulator-lift-gui
    src/aot/gui_main.cpp
    src/ui/config_ui.cpp)
# 只导入 `runApp`。★ SDL 显式给壳：`config_ui.cpp` 直接用 SDL 原生对话框，而 DLL 的
# `SDL3::SDL3` 是 PRIVATE（不会把 include dir 传给壳）。
target_link_libraries(emulator-lift-gui PRIVATE
    emulator-lift-aot-core emulator-lift-app-config SDL3::SDL3)
if(MSVC)
    # 与 CLI 同一组（`/MAP` 名不同；clang-cl 也走这一支）。
    target_link_options(emulator-lift-gui PRIVATE
        "/MAP:${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-gui.map" "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # 驱动语法差异同 CLI（Apple ld64 只认小写 `-map`）。
    if(APPLE)
        target_link_options(emulator-lift-gui PRIVATE "-Wl,-map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-gui.map")
    else()
        target_link_options(emulator-lift-gui PRIVATE "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-gui.map")
    endif()
endif()
lift_enable_warnings(emulator-lift-gui)
if(WIN32)
    # 玩家看到的图标属于 GUI（发行入口）⇒ 用 GUI 自己那份 RC（`AGE-CN.exe`）。
    lift_apply_win_resources(emulator-lift-gui "${LIFT_WIN_RC_GUI}")
endif()
