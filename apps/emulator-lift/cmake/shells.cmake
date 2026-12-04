# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# Shape A · 构建期静态 lift 的 **T0** 落点：`emulator-lift-aot`（只做平台 bring-up）
# ★ 为什么是**独立 target**、不是给 `emulator-lift` 加一个 flag：Shape A 的产物是
#   "lift 出来的代码 + runtime/shims 链接进**同一个二进制**，解释器只留在测试构建里"（父级裁决）。
#   新 target 的源在 `src/aot/`：⛔ 不 include `machine.h`、⛔ 不实例化 `Machine`、
#   ⛔ 不碰 `BlockCache` / 解码器。T0 只做：映射 PE、建 guest 栈 / 堆 / TEB、注册并 bind shim、
#   设好 cpu 初始寄存器，**执行 0 条 guest 指令**，打印读数后 exit 0。
# ★ linker map 是 T0 那个读数的**证据**（"到底有哪些只属于解释器的 .obj 被拽进来了"）——
#   固定文件名落在构建目录（preset 的 binaryDir = `out/`）⇒ 可复核、不靠猜。
# ★ 告警口径跟既有 target 走：本块**不加**任何 `-W` / `/W` 覆盖（`/W4 /WX` 属于
#   `emulator-lift-runtime`，⛔ 不在这里放宽、也不另立一套）。
# =====================================================================================
# =====================================================================================
# ★ A2（2026-12-04 裁决）：把 AOT 生成 IR 的**重 LTO** 收进一个 **core DLL**，两个产品 exe 变薄壳。
#   ★ 2026-12-04 起这是**唯一形状**：非 DLL 的 OFF 模式已删除（没有 `LIFT_AOT_CORE_DLL` 这个选项，
#     `-DLIFT_AOT_CORE_DLL=OFF` 也不再是回退手段 —— 要回到两 exe 形状只能回滚源码）。
#   · 8 个 `lift_aot.part*.obj` + `emulator-lift-app` + `emulator-lift-runtime`
#     全部链进 `emulator-lift-aot-core`（SHARED，导出 `lift::aot::runApp`）；`emulator-lift-aot` /
#     `emulator-lift-gui` 只**导入**这一个符号 ⇒ 同一批 IR **只 LTO 一遍**，改壳不重跑 LTO。
#   · IR / 运行期行为与旧的 OFF 形状**一字不变**（旧形状只是把同一批 part obj + app + runtime
#     分别链进两个 exe）⇒ 这不是第二套语义。
#   ★ 名字注意：`emulator-lift-aot-core`（本 target，**产品执行源**）≠ 上面的
#     `emulator-lift-core`（构建期 `emulator-lift-gen` 的 STATIC 闭包）。两者不是同一个东西。
# =====================================================================================

# ★ 共享 AOT app 库：CLI / GUI **同一份 core**（`runApp` + AOT 运行时装配）。
#   生成物 `.obj` ⛔ 不进静态库（避免归档 bitcode / EXTERNAL_OBJECT 的边角）⇒ core DLL 的 source
#   直接列它们（core DLL 是唯一形状）。
add_library(emulator-lift-app STATIC
    src/aot/aot_app.cpp
    src/aot/aot_host.cpp)
# ★ PUBLIC：CLI/GUI 都直接消费 runtime 的公共头（`runtime/font.h` 等）与 SDL；
#   app 库是 core 的"入口壳"，用法要求必须传给两个 exe。
target_link_libraries(emulator-lift-app PUBLIC emulator-lift-runtime)
# ★ 告警门必须覆盖 app 库：`aot_app.cpp` / `aot_host.cpp` 原本在可执行文件里、由文件末尾的
#   统一施加点覆盖；抽进 STATIC 后不再被那个循环命中 ⇒ 必须显式施加（与 app-config / GUI 一致）。
lift_enable_warnings(emulator-lift-app)

add_executable(emulator-lift-aot src/aot/aot_main.cpp)
# 链接边在下面的 AOT core DLL 块里加（`PRIVATE emulator-lift-aot-core`；⛔ 不链 app）。
if(MSVC)
    # clang-cl 也走这一支（MSVC=TRUE）：`/MAP` 交给 lld-link。
    target_link_options(emulator-lift-aot PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot.map")
    # ★ S7（D53）：**宿主栈请求 32 MB**（只预留虚拟地址空间，按需提交）。
    #   为什么：S7 之后每个 guest `call` = 一个宿主 `call` ⇒ 宿主栈深度跟 guest 调用深度同阶。
    #   缺省 1 MB 对深递归的 guest 代码是**新引入的风险**（见 S7 报告）。按 objdump 实测：\n    #   宿主帧 80 B/层（5 个 callee-saved + 0x20 + 返回地址），而 guest 栈 1 MB、每层 guest 帧 ≥4 B\n    #   ⇒ 最坏 1 MB / 4 B × 80 B = 20 MB ⇒ 32 MB 覆盖"guest 自己能装下"的全部深度。与"我们自己
    #   CreateThread 时会给的大小"同一档（D53 §①）。⛔ 这不是语义改动：只影响栈上限。
    target_link_options(emulator-lift-aot PRIVATE "/STACK:33554432")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    # ★ linker map 的驱动 flag **必须按平台分**：Apple ld64 只认小写 `-map`，
    #   GNU ld / ld.lld（ELF）只认大写 `-Map`，大小写**不通用**（Apple 侧给 `-Map` 会
    #   `ld: unknown options: -Map` 直接链接失败）。
    # ★ 这是**链接器驱动的语法差异**，⛔ 不是告警口径 / 不是语义放宽：两支产出的是同一份
    #   map，路径也同一个（上面 T0 的口径不变）。
    if(APPLE)
        target_link_options(emulator-lift-aot PRIVATE "-Wl,-map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot.map")
    else()
        target_link_options(emulator-lift-aot PRIVATE "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/emulator-lift-aot.map")
    endif()
    # macOS/Linux：主线程栈由系统决定（通常 8 MB）⇒ 只需把"请求值"写下来，不改（非 Windows 目标
    # 只做兼容性验证，不阻塞本轮）。
endif()

# ★ C（2026-11-28）：`--overlay-index` 的**编译期根**（开发树 = `<repo>/dist/adv-overlay`）。
#   运行时只在**目录里有 `manifest.json`** 时才用（生成物可能还没生成 / 索引不入库）；
#   缺省查找的顺序与理由见 `src/aot/aot_main.cpp` 的 `hasOverlayManifest` 上方。
target_compile_definitions(emulator-lift-app PRIVATE
    LIFT_ADV_OVERLAY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../dist/adv-overlay")

# =====================================================================================
# Win32 资源：真机图标 + VERSIONINFO（**可复用**；⛔ 不给测试可执行）
# ★ 产品形态：**两个 target、共用同一批核心静态库** —— 现在的 CLI `emulator-lift-aot`
#   （开发 / CTest 用）与将来的 GUI target（发行包入口，带 native 配置界面）。
#   玩家看到的那个图标属于 **GUI target**（任务栏 / 资源管理器）⇒ 资源必须能原样挂上去，
#   所以这里只提供 `lift_apply_win_resources(<target>)`，路径全部是绝对路径、与 target 名无关。
# ★ 只对显式调用者生效：⛔ 不要传给 `lift-*` 测试可执行（会让 `out/tests/` 的产物与发行物混淆）。
# ★ 为什么是 `.rc.in` + `configure_file`：版本号唯一真源 = 上面的 `project(... VERSION ...)`
#   ⇒ 模板里 ⛔ 不写死第二份版本。生成物落构建目录（`out/assets/win/`，gitignored）。
# ★ 为什么不引入任何编译 / 链接 flag：`LIFT_AOT_LTO` 的 configure 期断言只看 IR 的
#   编译命令行（`-c -O2 [-flto]`）。这里只往 target 的 source 列表里加一个 RC 源，
#   ⛔ 不动那些 flag、也不动 `/W4 /WX`。
# ★ 增量：`CMAKE_CONFIGURE_DEPENDS` 让模板 / ico 变化触发 reconfigure；llvm-rc 不产
#   依赖文件 ⇒ 用 `OBJECT_DEPENDS` 钉住 rc.obj 与 ico 的关系（换图标会重编 RC）。
# =====================================================================================
if(WIN32)
    set(LIFT_WIN_ASSET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/win")
    set(LIFT_WIN_RC_TEMPLATE "${LIFT_WIN_ASSET_DIR}/emulator.rc.in")
    set(LIFT_WIN_ICO_SRC "${LIFT_WIN_ASSET_DIR}/amayui.ico")
    # 生成物按 **target** 命名：`VERSIONINFO` 的 `InternalName` / `OriginalFilename` 每个 exe 不同
    # （CLI = `emulator-lift-aot.exe`；发行入口 GUI = `AGE-CN.exe`）。两份 .rc 共用同一个 ico 拷贝。
    set(LIFT_WIN_RC_DIR "${CMAKE_CURRENT_BINARY_DIR}/assets/win")
    set(LIFT_WIN_RC_AOT "${LIFT_WIN_RC_DIR}/emulator-lift-aot.rc")
    set(LIFT_WIN_RC_GUI "${LIFT_WIN_RC_DIR}/AGE-CN.rc")
    set(LIFT_WIN_ICO "${LIFT_WIN_RC_DIR}/amayui.ico")
    # `.rc` 里的 `ICON "amayui.ico"` 由 RC 编译器按**它自己的工作目录**解析 ⇒ 把 ico 拷到 .rc 同目录。
    set(LIFT_WIN_RC_FILES_AOT "${LIFT_WIN_RC_AOT}")
    set(LIFT_WIN_RC_FILES_GUI "${LIFT_WIN_RC_GUI}")

    if(NOT EXISTS "${LIFT_WIN_ICO_SRC}")
        message(FATAL_ERROR "win32 resources: missing icon asset ${LIFT_WIN_ICO_SRC}")
    endif()

    # VERSIONINFO 的 FILEVERSION / PRODUCTVERSION 要 4 段数字 ⇒ 由 PROJECT_VERSION 拼。
    set(LIFT_VERSION_QUAD "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},0")
    set(LIFT_VERSION_STRING "${PROJECT_VERSION}")

    # ★ 模板里的 `@LIFT_RC_INTERNAL_NAME@` / `@LIFT_RC_ORIGINAL_FILENAME@` 每个 target 一份值。
    set(LIFT_RC_INTERNAL_NAME "emulator-lift-aot")
    set(LIFT_RC_ORIGINAL_FILENAME "emulator-lift-aot.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_AOT}" @ONLY)
    set(LIFT_RC_INTERNAL_NAME "AGE-CN")
    set(LIFT_RC_ORIGINAL_FILENAME "AGE-CN.exe")
    configure_file("${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_RC_GUI}" @ONLY)
    configure_file("${LIFT_WIN_ICO_SRC}" "${LIFT_WIN_ICO}" COPYONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${LIFT_WIN_RC_TEMPLATE}" "${LIFT_WIN_ICO_SRC}")

    # 把 ICON + VERSIONINFO 挂到**产品** target（每个 target 用自己的 .rc）：
    #   lift_apply_win_resources(emulator-lift-aot "${LIFT_WIN_RC_AOT}")
    #   lift_apply_win_resources(emulator-lift-gui "${LIFT_WIN_RC_GUI}")   # 在 GUI target 定义之后调用
    # ⛔ 不要传给测试 target。必须在**本目录**里调用（路径变量是本目录作用域）。
    function(lift_apply_win_resources target rc_file)
        if(NOT TARGET "${target}")
            message(FATAL_ERROR "lift_apply_win_resources: no such target: ${target}")
        endif()
        if(NOT EXISTS "${rc_file}")
            message(FATAL_ERROR "lift_apply_win_resources: missing rc: ${rc_file}")
        endif()
        target_sources("${target}" PRIVATE "${rc_file}")
        set_source_files_properties("${rc_file}" PROPERTIES OBJECT_DEPENDS "${LIFT_WIN_ICO}")
        message(STATUS
            "${target}: win32 resources = ${rc_file} (ICON 1 + VERSIONINFO ${LIFT_VERSION_STRING})")
    endfunction()

    lift_apply_win_resources(emulator-lift-aot "${LIFT_WIN_RC_AOT}")
endif()

# ↓ 从 runtime 追加区原样搬来：它要 `emulator-lift-app` 已定义（本文件在 runtime.cmake 之后 include）。
# ★ 标准字体（插件 / UI 绘制的缺省 face；用户口径 2026-11-28）：dev 指向仓库内 Sarasa Gothic SC。
#   ★ 只注入 `emulator-lift-aot`（缺省查找在 `aot_main.cpp`；`fontDefaultConfig()` **不改** ——
#     单测 / 直接构造 `FontEngine` 仍为空 std ⇒ 既有像素断言不变）。
#   ★ 文件不存在 / 未配置 ⇒ 运行时继续按系统字体查找（`YuGothM.ttc` → `msyh.ttc`）。
set(LIFT_STD_FONT_PATH
    "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/fonts/SarasaGothicSC/SarasaGothicSC-Regular.ttf")
target_compile_definitions(emulator-lift-app PRIVATE
    LIFT_STD_FONT_PATH="${LIFT_STD_FONT_PATH}")
