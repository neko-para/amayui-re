cmake_minimum_required(VERSION 3.24)

project(emulator-lift
    VERSION 0.1.0
    DESCRIPTION "Run AGE.EXE's real machine code on a guest-state x86 interpreter (SDL3 host)"
    LANGUAGES C CXX)

# ★ **产品 / 体验档：不编译 AOT 的每派发 / 每 shim 仪器**。
#   · ON  = dev / 验收档：**显式**传 `-DLIFT_INSTRUMENT=ON`（三个 preset 都这么写；现有 CTest 一条不改）
#   · OFF = 产品 / 体验档：**缺省**（体验构建也是 RelWithDebInfo，只是显式传 `-DLIFT_INSTRUMENT=OFF`）
#   ⛔ 缺省值**恒 OFF**，⛔ 不按 `CMAKE_BUILD_TYPE` / `LIFT_BUILD_TESTS` 推断：
#      产品与体验默认不带仪器；要读数的那一档必须显式开 —— "这个 exe 是哪一档"不靠猜。
option(LIFT_INSTRUMENT
    "Compile AOT per-dispatch/per-shim instrumentation (--profile / window profile / shim-import counters)"
    OFF)
# ★ **目录级**（与 `/utf-8` 同一个落点）：必须覆盖 core + runtime + aot + gen + 全部测试 target，
#   否则 `shims.h` 的 inline `shimNoteCall` 在不同 TU 里编出两份体 = ODR 违规。
#   ⛔ 不要改成某个 target 的 PUBLIC 定义。
add_compile_definitions(LIFT_INSTRUMENT=$<BOOL:${LIFT_INSTRUMENT}>)

# ★ **dev control：编译期开关，缺省 OFF**（记录项 4；产品 / 体验档不编这条命令面）。
#   · ON  = dev / 验收档（三个 preset 显式 `-DLIFT_DEV_CONTROL=ON`）：`--until` / `--max-insns` /
#           `--control-*` 的解析、`Control` 端点与块边界闸门都在。
#   · OFF = 产品档：这些参数**根本不认识**（落到文件末尾的"未知参数" + exit 2，帮助里也不出现），
#           `control_ws.cpp` / `control_input.cpp` 不进 target，块边界只留 guest 路由 + profile。
#   ⛔ 缺省值**不按** `CMAKE_BUILD_TYPE` / `LIFT_INSTRUMENT` / `LIFT_BUILD_TESTS` 推：它就是 OFF。
#   ★ 目录级（与 `LIFT_INSTRUMENT` 同一个落点）：`src/` 的 win32-obj 与 `core/lift_dev_control.h`
#     必须看到**同一个值**，否则头里的 `kDevControl` 与源列表会各说一套。
option(LIFT_DEV_CONTROL
    "Compile dev-control surfaces (--until/--max-insns/--control-* + Control endpoint)"
    OFF)
add_compile_definitions(LIFT_DEV_CONTROL=$<BOOL:${LIFT_DEV_CONTROL}>)

# ★ **guest / shim 写观察 `LIFT_WATCH`：编译期开关，缺省 OFF**（记录项 6 收尾）。
#   · OFF = 产品 / 体验档：`watchOn()` 是 `constexpr false`，热路径**没有** `g_watch_count` load /
#           分支；`memory.*` 的 watch 状态 / 解析 / 观察点 / shim 名作用域**都不编**（无符号）。
#   · ON  = 诊断档：保留今天 `LIFT_WATCH=<spec>` 的全部行为（`fault-report` CTest 就在这一档）。
#   ⛔ 缺省值不按 `CMAKE_BUILD_TYPE` / `LIFT_BUILD_TESTS` 推：产品就是 OFF，要观察就显式开回来。
#   ★ 目录级：`core/memory.*` / `core/shims.cpp` / `aot/lift_abi.cpp` / `entry/run_app.cpp` 必须
#     看到**同一个值**（否则 header 的 `watchOn()` 与实现 / 调用点各说一套）。
option(LIFT_WATCH_BUILD
    "Compile LIFT_WATCH guest/shim write observation (default OFF; fault-report requires ON)"
    OFF)
add_compile_definitions(LIFT_WATCH_BUILD=$<BOOL:${LIFT_WATCH_BUILD}>)

# ★ **B2′/A 导入直呼闸门：编译期开关，缺省 ON**（记录项 6 收尾；与 `LIFT_CLOCK_DIRECT` /
#   `LIFT_SHIM_DIRECT` 同族）。
#   · ON  = 产品 / 验收档：`importGate` 照今天走 `byImportIndex` + 槽值一致性闸门。
#   · OFF = 编译期回退档：`importGate` 直接当 miss（`lift_shim_import` / `lift_peek_direct` 返回槽值，
#           `lift_shim_reg` / `lift_clock_ms_direct` 返回 `regv`）⇒ 等价于"这些站点从未直呼"。
#           它是**另一档构建**，不是运行期 A/B：两臂 IR 不同，要对比就重配 + 重建（见
#           `docs/03-emulator/call-sites-iat.md`）。
#   ⛔ 与 `lift-gen --no-shim-import` 不同层：那个是**生成期**参数（决定发不发 `@lift_shim_import`），
#     这个是**运行期闸门**的编译期开关（生成物不变）。
#   ★ 目录级：`aot/lift_abi.cpp` 与 `core/shim_fast.h` 的 `kShimImport` 必须口径一致。
option(LIFT_SHIM_IMPORT
    "Compile the B2'/A import direct-call gate (default ON; OFF = gate misses at compile time)"
    ON)
add_compile_definitions(LIFT_SHIM_IMPORT=$<BOOL:${LIFT_SHIM_IMPORT}>)

# ★ **D3D9 / D3DX9 逐调用日志：编译期开关，默认 OFF**（用户 2026-12-09 裁决）。
#   · OFF = 产品二进制里**没有**这 279 个调用点（宏展开成 `(void)sizeof(discard(...))`：
#     调用消失、实参不求值）；默认档的 `*Warn` / `*Trap` / 一次性 readout **不受影响**。
#   · ON  = `-DLIFT_D3D9_LOG=ON` 重配 + 重建；逐调用行仍是 `Debug` 级 ⇒ **还要** `--log-level debug`。
#   ⛔ 缺省值**不按** `CMAKE_BUILD_TYPE` / `LIFT_INSTRUMENT` / `LIFT_BUILD_TESTS` 推：它就是 OFF，
#     要取证面就显式开回来（同一棵树 reconfigure + 重建）；这样"我那个 exe 是哪一档"不靠猜。
#   ★ 目录级（与 `LIFT_INSTRUMENT` 同一个落点）：8 个 TU 分布在不同 target 上，必须口径一致。
#   ⚠ 改这一行会改变所有 TU 的编译命令行 ⇒ 切档 = 一次全量重建（§12.3 的同一棵 `out/`）。
option(LIFT_D3D9_LOG
    "Compile per-call D3D9/D3DX9 logging (Debug tier; OFF = call sites vanish)"
    OFF)
add_compile_definitions(LIFT_D3D9_LOG=$<BOOL:${LIFT_D3D9_LOG}>)

# ---- 测试开关：`OFF` ⇒ 只构建产品二进制（不编测试 target / 不注册 CTest）----
# ★ 缺省值随仪器开关走：ON ⇒ 测试 ON（现有门禁一条不改）；OFF ⇒ 测试 OFF（产品档只构建产品）。
# ★ **硬闸**：测试需要每派发 / 每 shim 的仪器（缺口清单 / 帧体读数 / profile 表都建在它上面）
#   ⇒ `LIFT_BUILD_TESTS=ON` + `LIFT_INSTRUMENT=OFF` 在 configure 期直接红，⛔ 不编一棵"测试但没仪器"的树。
#   ⛔ 不给每条测试加 `#if LIFT_INSTRUMENT`：那会把"产品档不测"变成"每个测试自己判档位"。
if(LIFT_INSTRUMENT)
    set(_LIFT_BUILD_TESTS_DEFAULT ON)
else()
    set(_LIFT_BUILD_TESTS_DEFAULT OFF)
endif()
option(LIFT_BUILD_TESTS "Build emulator-lift tests / CTest suite" ${_LIFT_BUILD_TESTS_DEFAULT})
if(LIFT_BUILD_TESTS AND NOT LIFT_INSTRUMENT)
    message(FATAL_ERROR
        "LIFT_BUILD_TESTS=ON requires LIFT_INSTRUMENT=ON: tests need per-dispatch/per-shim "
        "instrumentation (gap list / frame readouts / profile tables). "
        "To run tests pass -DLIFT_INSTRUMENT=ON; product/experience builds keep "
        "LIFT_INSTRUMENT=OFF and must not set LIFT_BUILD_TESTS=ON.")
endif()
# ★ 与上面同形的硬闸（记录项 4）：控制层三件套（endpoint / snapshot / globals）与
#   `--until` / `--max-insns` 是 **dev 面** ⇒ 不编 dev control 的树里没有这些用例可跑。
#   ⛔ 不要改成"测试里各自 skip"：那会让"没跑"与"跑绿了"在 ctest 输出里长得一样。
if(LIFT_BUILD_TESTS AND NOT LIFT_DEV_CONTROL)
    message(FATAL_ERROR
        "LIFT_BUILD_TESTS=ON requires LIFT_DEV_CONTROL=ON: control-endpoint / control-snapshot / "
        "control-globals / --until / --max-insns are dev surfaces. "
        "To run tests pass -DLIFT_DEV_CONTROL=ON; product builds keep LIFT_DEV_CONTROL=OFF "
        "and must not set LIFT_BUILD_TESTS=ON.")
endif()
# ★ 同形硬闸（记录项 6 收尾）：`fault-report` 整条 CTest 建在 `LIFT_WATCH` 的解析器 / 写观察上
#   （`parseFaultWatchSpec` / `initFaultWatchFromEnv` 在 OFF 档**不编**）⇒ OFF 档没有这条用例可跑。
#   ⛔ 不要改成"测试里自己跳过"：那会让"没跑"与"跑绿了"在 ctest 输出里长得一样。
if(LIFT_BUILD_TESTS AND NOT LIFT_WATCH_BUILD)
    message(FATAL_ERROR
        "LIFT_BUILD_TESTS=ON requires LIFT_WATCH_BUILD=ON: fault-report (and its LIFT_WATCH "
        "parser / write-observation cases) is compiled only in the watch tier. "
        "To run tests pass -DLIFT_WATCH_BUILD=ON; product builds keep LIFT_WATCH_BUILD=OFF "
        "and must not set LIFT_BUILD_TESTS=ON.")
endif()

# ★ **目录级** `/utf-8`：源码里有中日文注释 / 字面量；MSVC 默认按本地码页（中文 Windows = 936）
#   读源文件并生成窄字符串字面量 ⇒ 输出双重乱码。放在 `project()` 之后、任何 target / 子目录之前，
#   这样以后新增的 target（以及 vendored C）都不会漏；只加 `/utf-8`，不动 `/W4 /WX`。
if(MSVC)
    add_compile_options(/utf-8)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# vcpkg 由 CMakePresets 的 toolchain 注入；这里只做显式检查，缺依赖时给可读的失败信息。
if(NOT DEFINED VCPKG_TARGET_TRIPLET AND NOT DEFINED ENV{VCPKG_ROOT})
    message(WARNING
        "no vcpkg toolchain detected. Use CMakePresets.json (it reuses ../vcpkg across directories),"
        "or pass -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake.")
endif()

# SDL_GetGPURendererDevice / SDL_CreateRenderer("gpu") 需要 SDL >= 3.4；
# vcpkg baseline 当前 pin 3.4.18；这里显式写版本下限，换 baseline 时不会静默退回 3.2/3.3。
find_package(SDL3 3.4 CONFIG REQUIRED)
# Zydis 只**解码**，语义是我们自己的（plan §7.1）。
find_package(Zydis CONFIG REQUIRED)

# 产品与测试共用同一个依赖面（imported target 是目录作用域 ⇒ 都在顶层找，子目录与测试块才都看得见）。
find_package(Freetype REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(directxmath CONFIG REQUIRED)
find_package(PNG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Boost CONFIG REQUIRED COMPONENTS asio beast)
find_package(nlohmann_json CONFIG REQUIRED)


# 宿主字体路径：runtime 编进去的默认路径，测试的输入盘点 / bold 派生也读它。
set(LIFT_HOST_FONT_PATH "${PROJECT_SOURCE_DIR}/../../corpus/assets/fonts/Amayui-CN_cnjp.ttf")

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/options.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/functions.cmake)

# 产品 target 按目录定义：src/（core / host / win32-obj / win32-shim / aot / entry / gui / interp / gen）+ src/aot/（AOT 执行臂）。
# ★ add_subdirectory 的顺序就是目标顺序：target_link_libraries 引用尚未定义的 target 会静默
#   变成 -l<name> ⇒ src/ 里 runtime 先于 aot，aot 里 app / runtime 先于 core DLL 与两个壳。
# 测试大块 / enable_testing / 两条形状 CTest / compliance 留在本文件。
add_subdirectory(src)

enable_testing()

# =====================================================================================
# ★ AOT 形状守卫 ①：**分片清单自洽**（顶层无条件 ⇒ `pure` 档，默认 `ctest` 就跑）
#   判据在**被测二进制** `emulator-lift-gen --verify-split`（Σfunctions == PIN_FUNCTIONS / 符号集合
#   两两不交且并集 == 派发表 / 每份 ≤ 30 MiB（固定上界，见 verifyAotSplit 的 kMaxPartBytes）/
#   份数 == LIFT_AOT_SPLIT / 清单 sha256 与文件一致）。
#   ⛔ 不断言任何"当前数字"：全部由 `out/aot/` 的产物自己算。
#   没有生成物（缺 clang / 执行源 / closure.txt）时 `--verify-split` 自己 skip（exit 0，不红）。
#   ★ 2026-11-16：原来这条跑的是 `tests/cmake/lift_aot_split.cmake`（COMMAND ${CMAKE_COMMAND}）——
#     那不是 target、没有 `main(`，`cmake-test-entry` 的"注册名 ↔ 源文件"判据判不了它
#     （那条守卫防的是"空壳用例 ctest 照样绿"）。现在判据落在被测二进制自己身上，一点没弱。
# =====================================================================================
add_test(NAME lift-aot-split-manifest
         COMMAND emulator-lift-gen --verify-split "${LIFT_AOT_DIR}" --split ${LIFT_AOT_SPLIT})

# =====================================================================================
# ★ AOT 形状守卫 ②：**IR 的 target 函数属性与运行库对齐**（顶层无条件 ⇒ `pure` 档）。
#   判据在**被测二进制** `emulator-lift-gen --verify-ir-target`：每份 `.ll` 恰好一行
#   `attributes #0 = {`（两个值逐字等于 configure 期探针的读数）+ 每个 `define i32 @lift_cc_`
#   行都以 ` #0 {` 结尾。
#   为什么这是判据（⛔ 不是风格检查）：LLVM 的 LTO 内联器 `areInlineCompatible()` 比的是**函数属性**
#   —— 一侧缺属性 ⇒ `lift_tick` / `lift_note_write` 一条都不内联，而**没有任何东西会喊**
#   （构建成功、产物正常、运行结果一样，只是没有收益）。
#   ★ 期望值就是"生成命令用的那两个变量"（同一份），⛔ 不从 `.ll` 里反读（那是自证）。
#   ★ `LIFT_AOT_SPLIT=1` 也在这同一处注册：份数由 `LIFT_AOT_SPLIT` 决定，产物名口径与
#     `--verify-split` 一致（N=1 ⇒ `lift_aot.ll`；N>1 ⇒ `lift_aot.partNN.ll`）。
#   没有生成物（缺 clang / 执行源 / closure.txt）时 `--verify-ir-target` 自己 skip（exit 0，不红）。
# =====================================================================================
add_test(NAME lift-aot-ir-target-attrs
         COMMAND emulator-lift-gen --verify-ir-target "${LIFT_AOT_DIR}" --split ${LIFT_AOT_SPLIT}
                 --ir-target-cpu "${LIFT_AOT_IR_TARGET_CPU}"
                 --ir-target-features "${LIFT_AOT_IR_TARGET_FEATURES}")

# =====================================================================================
# ★ AOT 形状守卫 ③：**固定 EA 的宿主钩子注入**（顶层无条件 ⇒ `pure` 档）。
#   判据在**被测二进制** `emulator-lift-gen --verify-host-hook`：`bb_4BA718` 块里恰好一条
#   `call void @lift_host_hook(i32 0`（recovery）、`bb_4BAA33` 块里恰好一条 `... (i32 1`（skip-logo），
#   全树合计 == 2；id 顺序 = `core/aot_hook_ea.h` 的 `kHostHookEas`。
#   为什么这是判据（⛔ 不是风格检查）：注入丢失 ⇒ boot 弹 MessageBoxA **挂住**（recovery）或
#   `--skip-logo` **静默不生效**；生成器退出码仍是 0，运行期没有早期症状。
#   没有 `.ll` 产物（缺 clang / 执行源 / closure.txt）时 `--verify-host-hook` 自己 skip（exit 0，不红）。
# =====================================================================================
add_test(NAME lift-gen-host-hook
         COMMAND emulator-lift-gen --verify-host-hook "${LIFT_AOT_DIR}")

# =====================================================================================
# 测试（`LIFT_BUILD_TESTS`，默认 ON；`-DLIFT_BUILD_TESTS=OFF` ⇒ 只构建产品二进制）
# ★ 开关只包**测试 target 与 `add_test`**：产品二进制 `amayui-cli`（+ 构建期工具
#   `emulator-lift-gen` / `-closure`）与依赖库 `lift-pl-mpeg` 在 `src/`（OFF 时照样能编）。
# ★ 测试可执行文件统一落到 `${CMAKE_BINARY_DIR}/tests`（= `out/tests/`）；产品仍在 `${CMAKE_BINARY_DIR}`。
#   multi-config 生成器要为每个配置各设一次（Ninja 是单配置，用不带后缀那个）。
# ★ 本块**不缩进**：整块缩进会把 diff 变成全文件重写；CMake 不要求缩进。
# ★ **档位口径（2026-11-14 测试模型重做；判据 = 注册位置，⛔ 不建清单文件）**：
#   ① **接口合同 / 默认档**：顶层无条件 `add_test` ⇒ 默认 `ctest` 就跑；
#      判据 = **微软文档 / 公开规范**（返回值、错误码、边界、引用计数、所有权、pitch/stride、caps、
#      状态机）。⛔ 业务正确性不作判据（"到达某界面 / 存档链走通 / 播完了"是游戏的事）。
#   ② **压力/效率档（`LIFT_STRESS`）**：`if(DEFINED ENV{LIFT_STRESS})` ⇒ 只在 `LIFT_STRESS=1` 时注册；
#      判据 = **读数 + 阈值**（fps / 帧时间 p95 / 堆峰值 / 音频 underrun / 启动耗时 / 长跑稳定）。
#      **它是唯一允许跑真游戏的一档**；⛔ 判据里不许出现业务断言（稳定性除外：长跑不崩、guest fault = 0）。
#   ★ `repro` 档**已取消**（2026-11-14）：缺陷复现件**不进测试**，只作复现命令留在
#     `docs/03-emulator/defects.md` / `observations.md`（口径见 `REQ-01M7ATAB5A18W7XBCKFBEQS7HB`）。
# ★ **档位按用途，⛔ 不按"资产在不在"**（2026-11-13 用户裁决：「资产总是在场，总是用 `links/install`」）：
#   `if(EXISTS …)` 当**档位开关**是错的轴 —— 在我们的机器上它恒真，唯一效果是让"哪条用例存在"
#   随机器漂移（并让 README 变成假话）。⇒ `add_executable` / `add_test` 的注册位置**只**由
#   "这是合同 / 压力与效率"决定。**本文件里剩下的 `if(EXISTS …)` 只有"打印 STATUS
#   盘点"这一类，⛔ 不决定注册**。
# ★ **输入假定在场**：`LIFT_STRESS_GAME_DIR`（缺省 `links/install`）、LFS 语料（执行源 + `.lst`）、
#   两份宿主字体（`corpus/assets/fonts/Amayui-CN_cnjp{, -Bold}.ttf`）。
#   configure 期**总是**打一行 STATUS 盘点（每个输入 present / MISSING + 全路径）；
#   `LIFT_STRESS` **被显式打开**而它要的输入 MISSING ⇒ `message(FATAL_ERROR …)`；
#   默认档**不** FATAL —— 缺了就是那条用例自己红 / `LIFT_SKIP`(77)（由测试体自己判，⛔ 不缩水）。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    include(${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt)
endif()


# =====================================================================================
# 把 `lift_enable_warnings` 施加到本目录里**所有可执行文件**（产品 + 测试；唯一施加点）
# ★ 为什么在文件末尾统一扫一遍：target 分散在本文件多处（测试还有末尾多个独立
#   `if(LIFT_BUILD_TESTS)` 块）⇒ 逐处手写调用一定会漏；`BUILDSYSTEM_TARGETS` 只列**本目录**
#   创建的 target（⛔ 不含 `third_party/quickjs-ng` 子目录里的 `lift-qjs`）。
# ★ 判据 = 类型 EXECUTABLE + 名字是 `amayui`（裸名，GUI）/ `amayui-*` / `lift-*` / `emulator-lift-*`。
#   注意 `amayui` 没有连字符：正则必须是 `amayui(-|$)`，只写 `amayui-` 会让 GUI 静默丢 /W4 /WX。
#   （`lift-pl-mpeg` 是 STATIC，被类型过滤；STATIC 库的 warning 档在各自 `add_library` 后单独调）。
# ★ 不放在 `if(LIFT_BUILD_TESTS)` 里：关掉测试时产品 target 照样要有这一档。
# =====================================================================================
get_property(_lift_dir_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_lift_t IN LISTS _lift_dir_targets)
    get_target_property(_lift_t_type ${_lift_t} TYPE)
    if(_lift_t_type STREQUAL "EXECUTABLE" AND _lift_t MATCHES "^(lift|emulator-lift|amayui)(-|$)")
        lift_enable_warnings(${_lift_t})
    endif()
endforeach()

# =====================================================================================
# 被信任子系统（`tools/trusted.json`）：组内文件自 `at` 起没改 ⇒ 该组 CTest 标 `DISABLED TRUE`。
#
# ★ 2026-12-10（批次 4A）：`tools/trusted.json` 组已**清空**（`{}`）⇒ 今天没有要 DISABLE 的 CTest；
#   原来这段里的"组 → CTest 名字"映射（`lift-ir-proto` / `lift-ir-shim` 那一组）随该组一起删除
#   （`src/interp` / `lift-session` 已退役，那两条用例不再需要按"冻结"跳过）。
#   工具面仍在：`node tools/trusted.mjs --status|--check|--mark`（说明见 `tools/trusted.md`）。
# ★ 要重新加组时：在这里恢复 foreach（映射**只在这里**，⛔ 不新增 `add_test`、不改注册位置 ——
#   判据是注册位置，§12.4），并同步 `tools/trusted.md` 与 `tools/trusted.mjs --describe` 的组名。
# ★ 删 / 禁 CTest 后必须 reconfigure（`cmake --preset windows-x64`），否则 `mutate-check --list`
#   会报"守卫不存在"（它读 `out/CTestTestfile.cmake`）。
# ★ 组为空 ⇒ 没有 `DISABLED TRUE` 面，`-D LIFT_ALL_TESTS=ON` 今天没有可强制的对象（留着是为了
#   将来加组时口径不变）。
# =====================================================================================
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/../../tools/trusted.json")
