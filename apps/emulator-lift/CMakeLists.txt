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
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/tests")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/tests")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}/tests")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}/tests")

# ---- 测试侧公共支持库（P1）：跨平台子进程 helper 的**唯一**实现 -------------------------
# ★ 为什么是 STATIC 库而不是头：POSIX 分支要 `<unistd.h>` / `<sys/wait.h>`，Windows 分支要
#   `CreateProcessW` + `tests/cmdline.h`；放进头会让每个 include 它的测试各编一份平台代码。
# ★ include 根 = `tests/`（调用方写 `#include "support/subprocess.h"`）。
add_library(lift-test-support STATIC tests/support/subprocess.cpp)
target_include_directories(lift-test-support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tests)
lift_enable_warnings(lift-test-support)

# ---- 测试也走"警告即错误"（与业务 target **同一份实现**，见文件上方的 `lift_enable_warnings`）----
# ★ 为什么测试也要：测试里的隐式收窄（`std::uint8_t` 存 `0xFF204060u`）**不会**让用例红 ——
#   它只是把"ARGB 填充"静默变成每字节 0x60，判据照旧全绿（`control-snapshot` 就是这么藏着的）。
#   没人看的警告 = 静默的错误输入。
# ★ 施加点在文件末尾（统一扫本目录的 `lift-*` 可执行文件）—— 测试 target 分散在多处，
#   逐处手写调用一定会漏。

# ---- pure：**GPU 是唯一光栅实现**（`REQ-01M78BF1FNNH6K8N8GEY6GQYXX`）----
# ① 无 GPU ⇒ **拒绝启动**（非 0 退出 + stderr 明确指路）。用 `SDL_VIDEODRIVER=dummy` 强制
#    "建不出 GPU device"（⛔ 不靠真拔显卡）；后端在**执行源定位之前**建 ⇒ 这条不需要游戏资产。
# ★ 判据落在进程边界（退出码 + stderr 文案）上 ⇒ 由 `tests/gpu_batch.cpp` 起真子进程收输出；
#   子进程实参 = `$<TARGET_FILE:amayui-cli>`（2026-11-16 从解释器臂换到 AOT 臂：两臂的
#   拒绝点与文案同源，实测同为 9 checks / 0 failures；⛔ 判据一条不变）。
# ★ 原 `lift/raster-flag-gone`（"`--raster` 必须继续不存在"）**已摘注册**：那条判的是**设计冻结**
#   （flag 已从代码里消失、没有静默失败路径；有人加回来 `git diff` 看得见）⇒ 按测试模型不配守卫。
add_test(NAME lift/no-gpu-refuses-start
    COMMAND lift-gpu-batch --no-gpu-refuses-start $<TARGET_FILE:amayui-cli>)
set_tests_properties(lift/no-gpu-refuses-start PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy"
    TIMEOUT 120)

# ---- pure：`SetCursorPos` 的宿主光标 warp（`--cursor-warp`，缺省关）----
# 判据见 tests/cursor_warp.cpp 的头注释：① 缺省档一次也不挪；② 开着时用**guest 客户区坐标**
# 调一次（非零窗口原点 ⇒ 忘掉"减窗口原点"当场红）；③ 挪不动 ⇒ FALSE；④ 没有 guest 窗口 ⇒
# 只改虚拟位置、TRUE；⑤ 全链不 clamp（负坐标 / 越界原样送进 warp）。
# ★ 夹具 = 裸 Machine + 假 PresentSink（**不建窗口、不碰真光标**）⇒ 顶层无条件注册 = pure 档。
add_executable(lift-cursor-warp tests/cursor_warp.cpp)
target_link_libraries(lift-cursor-warp PRIVATE amayui-runtime)
add_test(NAME cursor-warp COMMAND lift-cursor-warp)

# ---- pure：`--scale <auto|数值>` 的窗口尺寸 / DPI / readout / 鼠标映射 ----
# 判据见 tests/window_scale.cpp 的头注释：① 缺省 1.0 = 1280×720（readout 逐字）；
# ② 数值倍率 round(1280×s)×round(720×s)（1.25 / 1.5 / 1.33 的取整与非 16:9 残差）；
# ③ 鼠标映射只走 `cursor_map.h` 的既有公式（与 control_endpoint 判据 4 的参考点互逆）；
# ④ auto 的 DPI→scale 纯函数（取不到 ⇒ 1.0，readout 写明原因）；⑤ parse 的拒绝口径；
# ⑥ `--present headless` 下 readout 明说"不生效"。
# ★ 夹具 = 纯头（`window_scale.h` / `cursor_map.h`）：不建窗口、不碰 GPU、不读资产
#   ⇒ 顶层无条件注册 = pure 档（判据 = 注册位置，见 AGENTS.md §12.4）。
add_executable(lift-window-scale tests/window_scale.cpp)
target_link_libraries(lift-window-scale PRIVATE amayui-runtime)
add_test(NAME window-scale COMMAND lift-window-scale)

# ---- pure：**AOT 臂**的 `--cursor-warp` / `--sound` 参数面（CLI 级 + 真子进程）----
# 判据见 tests/cli_aot_flags.cpp：① `--help` 里两个 flag 都在；② `--cursor-warp --present headless`
# ⇒ exit 2 且文案是"headless 不接受窗口参数"（⛔ 不是 `未知参数`）；③ 错拼 `--cursor-wrap`
# **仍然**是 `未知参数`（钉住 ② 不是靠"接受任何参数"）；④ `--sound` 被**接受**并打**恰好一条**
# 说明（含理由"没有音频管线" + 跟踪单占位 `TODO(REQ)`，⛔ 不是拒绝启动）；⑤ 对照组：不给
# `--sound` 时那条说明不出现。
# ★ 五条全部判在 **GPU bring-up 之前**（`entry/main.cpp` 的参数校验早于 `SdlWindow::init`）
#   ⇒ 不需要 GPU、不需要 LFS / 游戏安装 ⇒ **没有** `LIFT_SKIP_IF_NO_GPU`。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，见 AGENTS.md §12.4）。
add_executable(lift-cli-aot-flags tests/cli_aot_flags.cpp)
target_link_libraries(lift-cli-aot-flags PRIVATE amayui-runtime lift-test-support)
# ★ **必须显式依赖产品 exe**（`REQ-01M7K04EY6D3GQNB5DRWP0DYJ8` 洞 7 的连带发现）：
#   本用例**spawn** `amayui-cli` 去读它的 `--help` / 退出码，而变异自检的
#   `buildTarget: 'lift-cli-aot-flags'` 只重建守卫 exe ⇒ 产品 exe 会停在**变异前** ⇒ 那条变异**假绿**。
#   加这一行之后 `cmake --build --target lift-cli-aot-flags` 会把产品 exe 一起重编重链。
#   ⚠ **任何 spawn 产品 exe 的 CTest 都要有这一行**（对照：`lift-aot-audio-wiring` 同形）。
#   ⛔ 不要把它当"顺手加的依赖"删掉 —— 删了不会红，只会让变异自检**静默**变成声称。
add_dependencies(lift-cli-aot-flags amayui-cli)
add_test(NAME cli-aot-flags COMMAND lift-cli-aot-flags $<TARGET_FILE:amayui-cli>)
set_tests_properties(cli-aot-flags PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：**bundle 清单缺件 ⇒ exit 2**（CLI 级 + 真子进程；`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）----
# 判据见 tests/bundle_manifest_cli.cpp：给 `--bundle-dir` + 缺件清单 ⇒ exit 2 且输出含缺件名 + `清单`；
# 对照组（同 argv 去掉 `--bundle-dir`）输出**不含** `清单`（证明不是"任何失败都 exit 2"）。
# ★ 顶层无条件注册 ⇒ pure 档；无 GPU 用 `LIFT_SKIP_IF_NO_GPU` 判 SKIP 77（bundle 校验在 GPU 之后，
#   这是分析里已知的代价 —— 不为了测试改错误优先级）。
# ★ **必须**显式依赖产品 exe（与 cli-aot-flags 同一条：否则变异自检只重建守卫 exe）。
add_executable(lift-bundle-manifest-cli tests/bundle_manifest_cli.cpp)
target_link_libraries(lift-bundle-manifest-cli PRIVATE amayui-runtime lift-test-support)
add_dependencies(lift-bundle-manifest-cli amayui-cli)
add_test(NAME bundle-manifest-exit2 COMMAND lift-bundle-manifest-cli $<TARGET_FILE:amayui-cli>)
set_tests_properties(bundle-manifest-exit2 PROPERTIES SKIP_RETURN_CODE 77)
# ★ A2 的形状代价（不是把用例改弱）：本用例把产品 exe **单独**复制到 temp dist 再起
#   （判据面必须如此：distRoot = temp），而薄壳的 `amayui-core.dll` 不在 temp 里
#   ⇒ 子进程 `0xC0000135`（实测）。把产品目录加进该用例的 PATH：DLL 与它的 vcpkg 依赖都在
#   `out/`（两个 exe 的 z-applocal 落点）。⛔ 不改用例、不动任何断言 / 期望退出码。
#   （`gui-config-preflight` 不 spawn 子进程 ⇒ 不需要这条 PATH。）
set_tests_properties(bundle-manifest-exit2 PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_CURRENT_BINARY_DIR}")

# ---- pure：**GUI 配置的纯模型**（不 spawn GUI 子进程；不需要 install tree / GPU / SDL_VIDEODRIVER）----
# 判据见 tests/gui_config.cpp 的头注释：写回模板 / 写回决策 / 插件启停模型（`plugin-ui-model`）/
# preflight 纯判定（`missing-game-dir-before-gpu`）/ 主字体解析（`explicit-font-missing`）/ 坏 schema。
# ★ 产品 GUI 是产品不是开发工具（S1b-2）：没有 `--config` / `--no-ui`，也没有非交互入口
#   ⇒ 本用例**只编 `tests/gui_config.cpp` + `lift-config`**（+ 纯头模型），
#   ⛔ 不 `add_dependencies(amayui-stage)`、不传 install root、不钉 `SDL_VIDEODRIVER`。
add_executable(lift-gui-config tests/gui_config.cpp)
target_link_libraries(lift-gui-config PRIVATE lift-config)
add_test(NAME gui-config-preflight COMMAND lift-gui-config)
set_tests_properties(gui-config-preflight PROPERTIES TIMEOUT 120)

# ---- pure：`--cli-config`（CLI 的 JSON 参数预设）——**纯**解析 / 展开（不 spawn 产品 exe）----
# 判据见 tests/cli_config.cpp：JSON 形状 + 展开语义的 16 组（args 顺序 / 缺省 / `_` 键 / schema /
# 顶层非对象 / 未知键 / 语法错 / 空串 / 超长 / 超项数 / 递归 / 多路径 / 裸写缺省 / `=` 与分离写法 /
# 展开顺序 + 触发 token 剥掉 / 无触发逐字返回且不读盘）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，见 AGENTS.md §12.4）。
# ★ 只编 `tests/cli_config.cpp` + `lift-config`（与 gui-config-preflight 同形）：
#   ⛔ 不 spawn 产品 exe、不需要 GPU / 资产；配置路径由入参 cwd 注入 ⇒ ⛔ 不读真 `amayui-cli.json`。
add_executable(lift-cli-config tests/cli_config.cpp)
target_link_libraries(lift-cli-config PRIVATE lift-config)
add_test(NAME cli-config COMMAND lift-cli-config)

# ---- pure：跨平台子进程 helper 的自检（argv / 捕获 / 退出码 / 超时 / cwd）------------------
# ★ 判据见 `tests/support/probe_child.cpp`；这个二进制**自己既是测试又是子进程**
#   （`argv[1] == "--child"` 走子进程模式）⇒ 不需要资产 / GPU / 产品 exe。
# ★ 顶层无条件注册 ⇒ **pure** 档（判据 = 注册位置，AGENTS.md §12.4）；纯逻辑，没有 `SKIP_RETURN_CODE`。
# ★ Windows 上子进程 argv 用 `CommandLineToArgvW` 还原（与产品同一套规则）⇒ 链 shell32。
add_executable(lift-support-child-proc tests/support/probe_child.cpp)
target_link_libraries(lift-support-child-proc PRIVATE lift-test-support)
if(WIN32)
    target_link_libraries(lift-support-child-proc PRIVATE shell32)
endif()
add_test(NAME support-child-proc COMMAND lift-support-child-proc)

# ---- pure：guest 退出码 → **宿主进程**退出码的纯映射（`REQ-01M7HP2YRZG222E0NE2H6MW6NK`）----
# 判据见 tests/guest_exit.cpp 文件头：0 ⇒ 0；非 0（含 127/128/255/256/259/0xFFFFFFFF 边界）⇒ 2
# 且**不透传** n。映射本身在 `src/runtime/guest_exit.h`（AOT 臂与解释器臂**同一份**）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，见 AGENTS.md §12.4）。
# ★ 本用例**故意只 include `runtime/guest_exit.h`**（不 include `machine.h`）——它同时是
#   "AOT 臂拿得到这条纯函数、不必把 `Machine` 拖进来"的编译期证据。
# ⚠ **弱守卫**：AOT 的 e2e 进程退出码面结构性测不到（`exit-code` 的夹具是合成 PE，AOT 只跑
#   被 pin 的 PE）⇒ 这里钉的是映射，钉不到 `entry/main.cpp` 的接线；接线靠代码审阅 + 手工读数。
# ★ 用例名 = `lift-guest-exit`：`tools/mutate-check.mjs` 的 `ctest:lift-guest-exit` 指向它。
add_executable(lift-guest-exit tests/guest_exit.cpp)
target_link_libraries(lift-guest-exit PRIVATE amayui-runtime)
add_test(NAME lift-guest-exit COMMAND lift-guest-exit)

# ---- pure：SEH / C++ EH 的两个 OS 原语（`RaiseException` / `RtlUnwind` 的派发状态机）----
# 判据见 tests/seh.cpp 的头注释（A 参数逐位/时机、B "未处理必须响亮"、C RtlUnwind 端点与 esp 口径、
# D 影子栈展开丢帧）。红了意味着：`room-exit` 那条 C++ throw 的退出路径又断了，或者异常变成静默 no-op。
# ★ **顶层无条件**注册 ⇒ pure 档（判据 = 注册位置，见 AGENTS.md §5）。
# ★ 用例名 = `seh`：`tools/mutate-check.mjs` 的 `ctest:seh` 指向它。
add_executable(lift-seh tests/seh.cpp)
target_link_libraries(lift-seh PRIVATE amayui-runtime)
add_test(NAME seh COMMAND lift-seh)

# ---- pure：SEH 边界判据（`pumpSeh` 的"展开不许跨宿主 guest 回调帧"）的 **可测**三态 ----------
# 判据见 tests/seh_boundary.cpp 的头注释：① 同步帧登记（哨兵就是登记的那个 / pop 清空）·
# ② 旧 resume 帧与同步帧嵌套取最内层（LIFO）· ③ `resume()` 遇同步帧**响亮错**（⛔ 不静默 pop）·
# ④ `sehBoundaryOf` 三态（Found / SlotMismatch / NoBoundary）· ⑤ `stack_top` 边界 / 空栈不越界读
# （退提交页当"读了就炸"的证据）。
# 红了意味着：`pumpSeh` 的边界判据退化成静默放行（展开跨宿主帧 / 槽被改写仍继续跑），
# 或者同步调用帧被 resume 静默弹掉。
# ★ 为什么必须是夹具：游戏路由到不了这段（唯一真 raise 的 `aot-quit-exit` 在主循环里抛，无帧；
#   guest 访问违例是 `_Exit(3)` 不进 SEH 泵）—— 取证见 `.tmp/radical-aot/p35/seh-route.md`。
# ★ **顶层无条件**注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）。
add_executable(lift-seh-boundary tests/seh_boundary.cpp)
target_link_libraries(lift-seh-boundary PRIVATE amayui-runtime)
add_test(NAME seh-boundary COMMAND lift-seh-boundary)

# ---- pure：**控制层端点**（`--control-root`；S0 传输 + S1 闸门/时钟）----
# 判据见 tests/control_endpoint.cpp 的头注释：监听失败点名端口 / 只绑 loopback /
# 错 token 与带 Origin 被拒 / hello 与 `ctl.<pid>.<nonce8>.json` 逐字段一致 /
# 未知 op ⇒ unknown_op 且 res.nonce 回显 / 收口只删自己那个文件 /
# 暂停 2 s 的 guest_ms 差 < 5 ms（判据 6）且配方守卫钟同冻。
# 红了意味着：端点能被人从非 loopback 连上、或"暂停对 guest 不可见"不成立、
# 或 hello 与端点文件各写了一份身份（两个来源漂）。
# ★ **顶层无条件**注册 ⇒ pure 档：自带裸 WS 客户端 + 注入时钟，⛔ 不 spawn 子进程、
#   不载 PE、不读 LFS、不碰游戏安装。
# ★ 用例名 = `lift-control-endpoint`：`tools/mutate-check.mjs` 的 `ctest:lift-control-endpoint` 指向它。
# ★ `WORKING_DIRECTORY` 钉在构建树：用例用相对路径建 `control-endpoint-work/`，
#   缺了它从源码树直接跑 exe 就会往 `apps/emulator-lift/` 里丢 untracked 目录（⛔ 不用 .gitignore 掩盖）。
add_executable(lift-control-endpoint tests/control_endpoint.cpp)
target_link_libraries(lift-control-endpoint PRIVATE amayui-runtime
    $<$<PLATFORM_ID:Windows>:ws2_32>)
add_test(NAME lift-control-endpoint COMMAND lift-control-endpoint
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

# ---- pure：**控制层快照**（S3）----
# 判据见 tests/control_snapshot.cpp 的头注释：① 读不到时 `why` ∈ engine_marker 既有 8 个字面量
# （判据 3d）；② 位置只走 `readScriptPositionSample` 的唯一公式、`header_len == 0x3C`、`pos % 4 == 0`
# （判据 3a 的机制面）；③ `script_sha` 覆盖脚本体（文件 +4 字节 ⇒ sha 变；解析不到 ⇒ 枚举理由，判据 3c）；
# ④ 同一份快照序列化两次逐字节相同且**没有墙钟 / 自增字段**（判据 3b 的机制面）。
# 红了意味着：`sample` 的某格开始随"采样时刻"漂（同一暂停点两次不一样），或位置公式被第二份实现接管。
# ★ **顶层无条件**注册 ⇒ pure 档：只构造 GuestMemory + 临时目录里的 TITLE.BIN，⛔ 不碰 GPU / LFS。
add_executable(lift-control-snapshot tests/control_snapshot.cpp)
target_link_libraries(lift-control-snapshot PRIVATE amayui-runtime)
add_test(NAME lift-control-snapshot COMMAND lift-control-snapshot)

# ---- pure：`HostServices::ownsCpu` 的**归属**判据（"这份 X86 是谁的"）----# 判据见 tests/host_services_owns_cpu.cpp 的头注释：① 真 owner 的那份 cpu ⇒ true；
# ② `X86 copy = f.cpu`（= `audio.cpp` 的 `audio_cpu_ = *cpu_`）⇒ `host` 非空
# 但 `ownsCpu(copy) == false`；③ 真实入口 `ddraw::createSurfaceState`（第一句就是
# `requireMachine(...)`）对副本**拒绝**、对 owner 成功。
# 红了意味着：`ownsCpu` 退化成"只判 host 非空" ⇒ 音频 feeder 的私有 `X86` 副本能从**非主线程**
# 碰无锁的 `SurfaceArena` / `GpuRaster`（静默数据竞争，见 runtime/host_services.h）。
# ★ **顶层无条件**注册 ⇒ pure 档（判据 = 注册位置，见 AGENTS.md §5）：`initBare()` 不载 PE、
#   不读 LFS、不碰游戏安装。
# ★ 用例名 = `lift-host-services-owns-cpu`：`tools/mutate-check.mjs` 的
#   `ctest:lift-host-services-owns-cpu` 指向它（变异 = `ddraw_surface.cpp` 的 `requireMachine`
#   去掉归属判据 ⇒ 副本也能过；⛔ 不再变异 `Machine::ownsCpu` —— 该 target 已不链解释器面，
#   `Machine` 随批次 4A 整文件删除）。
add_executable(lift-host-services-owns-cpu tests/host_services_owns_cpu.cpp)
target_link_libraries(lift-host-services-owns-cpu PRIVATE amayui-runtime)
add_test(NAME lift-host-services-owns-cpu COMMAND lift-host-services-owns-cpu)
set_tests_properties(lift-host-services-owns-cpu PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# 输入（C）：**路径只在这里定义一次**，下面的 STATUS 盘点与各 `add_test` 都引用它们。
# ★ 存在性**不**决定档位（见上面的档位口径）——它只进"盘点行"与"显式开档而缺 ⇒ FATAL"。
# =====================================================================================
# 真机安装根：仓库根的 `links/install`（本机符号链接，总指向真实安装树）。
# ★ 为什么是变量而不是字面量：本仓在 macOS 上也要跑要真机安装的那些用例（`tests/option_roundtrip.cpp`
#   等 e2e 的 POSIX 分支就是为它写的）。安装根写死成某个盘符会让 macOS / 换机器的用例**指着不存在的
#   路径** —— 而"没跑"与"跑绿了"在 `ctest` 输出里长得一样（AGENTS.md §5 的分级判据正是防这个）。
# ★ 落点只有一处：仓库根的 `links/install`（Windows / macOS 都是它，见 `.gitignore` 的 `/raw`、`/install`）。
#   ⛔ 它只决定"去哪找安装树"，**不决定档位**：档位只由用途（接口合同 / 压力与效率）决定。
#   显式覆盖：`cmake --preset <preset> -DLIFT_STRESS_GAME_DIR=<含 SYS4INI.BIN 的目录>`。
set(LIFT_STRESS_GAME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../links/install"
    CACHE PATH "install root for the LIFT_STRESS profile (must contain SYS4INI.BIN)")
# LFS 语料：执行源（拆壳件）+ 反汇编 `.lst`（符号 / 对照 / 覆盖真源）。
set(AGE_SECTFIX_EXE "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE")
set(AGE_LST "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst")
# 两份宿主字体：常规字体的路径由顶层 `LIFT_HOST_FONT_PATH` 注入；粗体走同一条派生规则
# （`src/runtime/font.cpp` 的 `boldPathFor`：换掉 `.ttf` 后缀为 `-Bold.ttf`）——⛔ 不要写第二份字面量。
string(REGEX REPLACE "\\.ttf$" "-Bold.ttf" LIFT_HOST_FONT_BOLD_PATH "${LIFT_HOST_FONT_PATH}")
set(LIFT_INSTALL_SYS4INI "${LIFT_STRESS_GAME_DIR}/SYS4INI.BIN")

# ---- C：configure 期**总是**打这几行盘点（每个输入 present / MISSING + 全路径）----
foreach(_lift_input
        "${LIFT_INSTALL_SYS4INI}"
        "${AGE_SECTFIX_EXE}"
        "${AGE_LST}"
        "${LIFT_HOST_FONT_PATH}"
        "${LIFT_HOST_FONT_BOLD_PATH}")
    # 盘点行要写**全路径**（`..` 也归一化掉）：出问题时能直接复制去查。
    get_filename_component(_lift_abs "${_lift_input}" ABSOLUTE)
    if(EXISTS "${_lift_abs}")
        message(STATUS "input inventory: present  ${_lift_abs}")
    else()
        message(STATUS "input inventory: MISSING  ${_lift_abs}")
    endif()
endforeach()

# ---- C：**显式**开了 LIFT_STRESS 而它要的输入 MISSING ⇒ 响亮地失败 ----
# ★ 默认档**不** FATAL：缺输入时那条用例自己红 / SKIP 77（⛔ 不静默缩水成"没这条用例"）。
if(DEFINED ENV{LIFT_STRESS})
    foreach(_lift_required
            "${LIFT_INSTALL_SYS4INI}"
            "${AGE_SECTFIX_EXE}"
            "${AGE_LST}")
        if(NOT EXISTS "${_lift_required}")
            message(FATAL_ERROR
                "LIFT_STRESS was explicitly enabled for its purpose (it really runs the install tree), but inputs are missing:\n"
                "  MISSING  ${_lift_required}\n"
                "how to fix:\n"
                "  - install tree: link the real game install dir to `links/install` at the repo root (it must contain SYS4INI.BIN), or\n"
                "    `cmake --preset <preset> -DLIFT_STRESS_GAME_DIR=<dir containing SYS4INI.BIN>`;\n"
                "  - LFS corpus: `git lfs install && git lfs pull` (manifest: `corpus/assets.json`).\n"
                "do not disable inputs to make configure pass: the profile is chosen by purpose, and its inputs are assumed present.")
        endif()
    endforeach()
    # ★ TITLE→Quit 的 E2E 要的是**原版**安装树（`links/raw`），不是 `LIFT_STRESS_GAME_DIR`（缺省
    #   `links/install` = 汉化修订版，脚本偏移会漂）。⇒ 这一份输入**另判**，但⛔ 不新增全局输入变量：
    #   路径就是仓库根的 `links/raw`（与 `links/install` 同一条 `.gitignore` 口径）。
    set(_LIFT_STRESS_RAW_GAME_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../links/raw")
    if(NOT EXISTS "${_LIFT_STRESS_RAW_GAME_DIR}/AGE.EXE")
        message(FATAL_ERROR
            "LIFT_STRESS was explicitly enabled for its purpose, but the TITLE->Quit E2E needs the ORIGINAL install tree:\n"
            "  MISSING  ${_LIFT_STRESS_RAW_GAME_DIR}/AGE.EXE\n"
            "how to fix: link the original game install dir to `links/raw` at the repo root (not `links/install`: that one is the localized build,\n"
            "        its script offsets drift, so the exit-path coordinates/bytes are not comparable).\n"
            "do not disable inputs to make configure pass: the stress profile's inputs are assumed present.")
    endif()
endif()

# =====================================================================================
# 默认档：**真机安装根**上的设计合同（安装树**假定在场**；缺 ⇒ 用例自己 SKIP 77 / 红）
# ★ 2026-11-13 用户裁决：档位按**用途**，⛔ 不按"资产在不在" —— 这条是设计的合同（游戏自带字体的
#   缺字后备），就注册在**默认档**；⛔ 不要再用 `if(EXISTS …/SYS4INI.BIN)` 让它随机器漂。
# ★ 2026-11-13 CTest 瘦身：`overlay-window-smoke` 已删（叠层的像素判据由 pure 的 `overlay` ③④
#   覆盖；"带 `--plugin hud` 的真 boot 不崩"由其它起子进程的 CTest 覆盖）。
# =====================================================================================

# ---- 默认：游戏自带 `AGE-EXTEND.TTF` 的 U+E010（`REQ-01M79N1ZV391BCM7MYSKK0GVV0`）----
# 判据见 tests/gdi_font_fallback.cpp 的 `runAssets`（同一个可执行文件的 `--assets` 臂；先例 =
# `lift-overlay` 的 pure / assets 两次注册）：从 `SYS4INI.BIN` 的 ALF 索引按名字取出
# `AGE-EXTEND.TTF`（族名 `AGE Extend`）⇒ ①`FT_Get_Char_Index(face, 0xE010) != 0` 且
# `FT_Load_Char` 位图非空；②宿主 Amayui CN 下 `glyph(0xE010)` = `.notdef`（notdef +1）；
# ③登记成缺字后备之后同一码位由 `AGE Extend` 提供（fallback +1、mask 有墨迹、advance>0）；
# ④移除后备 ⇒ 回到 `.notdef`（notdef +1）。
# ★ 缺安装 / 缺宿主字体 / 索引里没这一条 ⇒ 测试自己 `LIFT_SKIP`(77) + 原因（⛔ 不假绿）；
#   ⛔ 不要为它加存在性闸（那就又回到"档位按资产在不在"的老路）。
add_test(NAME gdi-font-fallback-assets COMMAND lift-gdi-font-fallback --assets
    "${LIFT_STRESS_GAME_DIR}")
set_tests_properties(gdi-font-fallback-assets PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 300)

# =====================================================================================
# 压力/效率档（`LIFT_STRESS=1`）：**唯一允许跑真游戏的一档**；判据 = **读数 + 阈值**
# ★ 判据口径（2026-11-14，测试模型单 `REQ-01M7ATAB5A18W7XBCKFBEQS7HB`）：
#   ⛔ 业务正确性不作判据（"到达某界面 / 存档链走通 / 播完了"是游戏的事）；
#   压力档只回答"模拟器自身"的量：fps / 帧时间 p95 / 堆峰值 / 音频 underrun / 启动耗时 / 长跑稳定。
# ★ `repro` 档**已取消**：缺陷复现件不进测试，只作复现命令留在
#   `docs/03-emulator/defects.md` / `observations.md`。
# ★ `DEFINED ENV{…}` 是**配置期**求值 ⇒ 改了环境变量必须重新 configure（`cmake --preset windows-x64`），
#   `ctest -N` 才会跟着变；`add_executable` 也在同一个 `if` 里 ⇒ 没开这档连 target 都不编。
# ★ **2026-11-16 退役了 6 条**（用户裁决：AOT 速度已远超解释器，"测试目标已不存在"）：
#   `feeder-seg-e2e` / `movie-logo` / `stress-boot` / `stress-title-steady` / `stress-adv-audio` /
#   `stress-gpu-coverage`（+ 6 个独占源文件），登记单 `REQ-01M7HQ57XV66FZQA5ECGHWD71N`。
#   ⇒ 那 6 条都是"带 `--native-overrides` 的解释器压力/效率读数"；该机制已在 2026-12-04 整体删除。
#   ⚠ **空窗期**：端到端压力档在 AOT 侧还没建（新档见 `REQ-01M7HQJEEENYDJ91FB5DAC4K23`）⇒
#     这一段里端到端速度只能人手跑（`amayui-cli --control-root` 的暂停 / 采样读数，
#     或 JS 插件场景 `scripts/plugins/routes/scenario-*.ts`），⛔ 不许把"没有读数"说成"没有退化"。
# =====================================================================================
if(DEFINED ENV{LIFT_STRESS})
    # ---- LIFT_STRESS：TITLE→Quit 退出路径的**端到端复现件**（2026-11-17）----
    # ★ 为什么是 stress 而不是默认档：它**真跑原版安装树**（`links/raw` + TITLE 界面 + 135 帧），
    #   判据是"guest 自己的退出路径走完"（`Command_Exit_Exception` 的 catch 续延 → `ExitProcess`），
    #   ⛔ 不是某个 shim 接口的合同 ⇒ 按用途只能进"唯一允许跑真游戏"的 stress 档。
    # ★ 默认档的**机制守卫**是 `lift-closure-imm32`（候选集 + 派发表里必须有三行
    #   `LIFT_AOT_ENTRY`）—— 它在顶层无条件注册，跑的是扫描 + 生成物，不跑游戏。
    #   本 E2E 是它的**端到端复现件**，不是门禁；缺 `links/raw` ⇒ 测试自己 `LIFT_SKIP(77)`。
    # ★ 输入检查：configure 期已在上面把 `links/raw/AGE.EXE` 缺省判成 `FATAL_ERROR`（stress 档口径），
    #   ⛔ 不新增第二个全局输入变量。
    add_executable(lift-aot-quit-exit tests/aot_quit_exit.cpp)
    target_link_libraries(lift-aot-quit-exit PRIVATE amayui-runtime)
    # ★ 读的是**产品 target 的产物**（`amayui-cli`）⇒ 显式依赖：否则 `--target
    #   lift-aot-quit-exit` 只编守卫 exe、产品 exe 停在变异前 ⇒ 变异自检假绿。
    add_dependencies(lift-aot-quit-exit amayui-cli)
    # ★ 2026-11-27（用户裁决：`--input-plan` 整体退役）：本用例的**驱动器**从 `.plan` 换成
    #   JS 插件 `scripts/plugins/routes/quit-at-title.ts`（`bootToTitle` 门 + TITLE 上一条 `ctx.input.click`）。
    #   第 5 个参数 = 插件入口的**绝对路径**（2026-11-28 插件布局 v2：相对 import 的允许边界 =
    #   **plugin 根** `scripts/plugins/`（settings 所在目录）⇒ `routes/` 的入口可以 `../lib/…`；
    #   越出该根仍拒。夹具仍不能放 `tests/plugin_fixtures/` 再向上 import —— 那不在 plugin 根下）。
    #   判据不变：TITLE 门命中 → click 被 guest 消费 → guest 自己的退出路径走完 ⇒ exit 0 + stop stopped
    #   + misses=0，且**不含** `达到 --time-limit`（防"用时间上限蒙出 exit 0"）。
    add_test(NAME aot-quit-exit
        COMMAND lift-aot-quit-exit
                "$<TARGET_FILE:amayui-cli>" "${_LIFT_STRESS_RAW_GAME_DIR}"
                "${_LIFT_STRESS_RAW_GAME_DIR}/AGE.EXE" "${AGE_SECTFIX_EXE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/plugins/routes/quit-at-title.ts")
    set_tests_properties(aot-quit-exit PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 420)

    # ---- 2026-11-27：`aot-stress-plan-exit5` / `aot-stress-boot-title` **已按用户裁决删除** ----
    #   两条的主题都是 `.plan` 驱动（永不满足的门 ⇒ exit 5 / 门 + quit 配方 + profile 窗）；
    #   `--input-plan` 整体退役的裁决见 `REQ-01M875NDRETPPNN68VCE3VMCT1`（测试面 + 产品入口 /
    #   `InputPlan` 类一起清）。⚠ 连带：`tests/fixtures/boot-title-exit-never.plan` 与
    #   `scripts/recipes/*.plan` 全部删除。
    #   端到端的"boot → TITLE → guest 自己的退出路径"唯一保留在 `aot-quit-exit`（已改 JS 插件驱动）。

    # ---- LIFT_STRESS：**路径 2（打开 FELLOW，6 次立绘切换）**的读数面 ----
    # ★ 判据（详见 `tests/aot_stress_fellow_switch.cpp` 文件头）：真库驱动
    #   `scripts/plugins/routes/scenario-fellow-switch.ts`（2026-11-28 插件布局 v2：路由入口在
    #   `routes/`，库在 `lib/`；允许边界 = plugin 根，入口用 `../lib/…`）⇒ **exit 0** +
    #   readout `run=finished exit=0` + stdout 里 `=== profile window:` **恰好 6 条**（6 个切换
    #   窗口标签逐字齐全）。⛔ 不断言 ms（读数进文档）。
    # ★ 为什么判 readout 而不只判退出码：`--plugin` 路的失败**不**改宿主退出码
    #   （`plugin_host.cpp` 的合同：receipt + 一行，⛔ 不让核心 exit 5）⇒ 只看退出码会把失败读成绿。
    # ★ `--time-limit 240` 兜底（单跑 60–120 s）；CTest 上限 420 s。
    # ★ `saves/` 是**只读**复现素材 ⇒ 用例自己复制进 `.tmp/` 私有 `--appdata`（⛔ 不就地写）。
    # =====================================================================================
    # ★★ 2026-11-25：**`DISABLED TRUE` 已删**（两张挡路单都收口）：
    #      · `REQ-01M86VRRTPY8W9RP1SFDT0N200`（S2 · `loadSave` 翻页窗 60→1200 读点 + 点行前核页）；
    #      · `REQ-01M86VRT1YP53CJS0M885FCCJM`（S3 · 2 ms 预算改为"宿主调用暂停"：`ctx.profile.end`
    #        的宿主成本不进用户 JS 的 2 ms；守卫 `plugin/callback-host-pause`）。
    #    ⛔ 不要把它改成 SKIP 77（"没修好"不是"输入不在场"）、⛔ 不要放宽 6 个窗口 / 标签 / readout 的断言。
    # =====================================================================================
    add_executable(lift-aot-stress-fellow-switch tests/aot_stress_fellow_switch.cpp)
    target_link_libraries(lift-aot-stress-fellow-switch PRIVATE amayui-runtime lift-test-support)
    add_dependencies(lift-aot-stress-fellow-switch amayui-cli)
    add_test(NAME aot-stress-fellow-switch
        COMMAND lift-aot-stress-fellow-switch
                "$<TARGET_FILE:amayui-cli>" "${AGE_SECTFIX_EXE}"
                "${LIFT_STRESS_GAME_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../saves"
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/plugins/routes/scenario-fellow-switch.ts")
    # ★ 2026-11-24 曾登记 `DISABLED TRUE`（两张既有缺口挡路）；2026-11-25 两张单都收口 ⇒ **已删除**。
    #   ⛔ 今后再红就当一个真回归修，⛔ 不要用 `DISABLED` 藏起来（`ctest -N` 里 Disabled 看得见，
    #   但"没跑"与"跑绿了"在输出里长得一样 —— 那正是 AGENTS §12.4 反对的形状）。
    set_tests_properties(aot-stress-fellow-switch PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 420)
endif()

# =====================================================================================
# 测试分级（AGENTS.md §5「CTest 那一档不写 pragma，判据是注册位置」）：
#   - **顶层无条件注册** ⇒ 默认 ctest 就跑（**按 shim 接口设计的接口合同**）⇒ pure
#   - `if(DEFINED ENV{LIFT_STRESS})` 里 ⇒ **压力/效率档**（判据 = 读数 + 阈值；唯一允许跑真游戏的一档）
# ★ 档位只看**用途**，⛔ 不看"资产在不在"（见文件顶部的档位口径）；输入假定在场。
# ⛔ 不要用 `if(EXISTS …)` 决定 `add_executable` / `add_test` 注册：那会让"哪条用例存在"随机器漂，
#   并让"没跑"与"跑绿了"在输出里长得一样。
# ★ `repro` 档已取消（2026-11-14）：缺陷复现件不进测试，只作复现命令留在
#   `docs/03-emulator/defects.md` / `observations.md`（口径见 `REQ-01M7ATAB5A18W7XBCKFBEQS7HB`）。
# =====================================================================================

# ---- pure：`rep movs*` / `rep stos*` 宿主快路径的两臂差分 + 闸门 ----
# ★ 判据（`tests/rep_bulk.cpp` 的头注）：同一份 guest 字节、`X86::rep_bulk` 开/关两臂 ⇒
#   目标区逐字节 + ECX/ESI/EDI/EAX/EFLAGS + insns + `g_access` 全同；闸门逐条（跨 4 GiB 的
#   64 位乘 / safe-mode committed / ECX==0 / 方向×重叠）另用 `repBulkPlan` 直接断言；
#   命中计数保证"快路径真的被走到"（否则全绿也可能是快路径一直没生效）。
# 规格：REQ-01M75XK0XRTSWCZ4G8A5W2GW8。
add_executable(lift-rep-bulk tests/rep_bulk.cpp)
target_link_libraries(lift-rep-bulk PRIVATE amayui-runtime)
add_test(NAME rep-bulk COMMAND lift-rep-bulk)

add_executable(lift-input-tick tests/input_tick.cpp)
target_link_libraries(lift-input-tick PRIVATE amayui-runtime)
add_test(NAME input-tick COMMAND lift-input-tick)

# ---- pure：**脚本指令位置钩子**（S0：owner 生命周期 / patch 恢复 CAS / `--no-s7` 可见性）----
# ★ 判据（红了意味着什么）见 `tests/instr_hook.cpp` 的头注（5 条 case）：
#   ① 窗口里别人写同一地址 ⇒ CAS 不写回 + `restore_conflicts`；② 没人写 ⇒ 恢复原 raw；
#   ③ `instrHookSetInjectionSites(0)` ⇒ `no_injection`（⛔ 不是永远 hits=0 的假句柄）；
#   ④ `instrHookReleaseOwner(a)` 只删 a 的；⑤ `ctx.edit` 的持久写撤销 pending（持久写赢）。
# ★ 顶层无条件注册 ⇒ **pure** 档（假 guest 内存 + 只填 `mem` 的 `X86`；零 AOT / 零安装 / 零 LFS）。
add_executable(lift-instr-hook tests/instr_hook.cpp)
target_link_libraries(lift-instr-hook PRIVATE amayui-runtime)
add_test(NAME instr-hook COMMAND lift-instr-hook)

# ---- pure：**skip-logo / recovery 的宿主语义钩子**（`aot/host_hook.*`）----
# ★ 判据（红了意味着什么）见 `tests/host_hook.cpp` 的头注（6 条 case）：
#   ① recovery 第一次 EAX→0 + 记 prior、第二次 no-op；② skip-logo flag 关 ⇒ 一个字节都不写；
#   ③ flag 开 ⇒ 写 0 + 记 prior、只写一次；④ object==0 / 未提交 ⇒ 命中但不写；
#   ⑤ `resetHostHookState` 按轮清 latch；⑥ prior != 1 ⇒ 仍写 0 且 stderr 有告警。
# ★ 顶层无条件注册 ⇒ **pure** 档（假 `GuestMemory` + 只填 `mem` 的 `X86`；零 AOT / 零安装 / 零 LFS）。
add_executable(lift-host-hook tests/host_hook.cpp)
target_link_libraries(lift-host-hook PRIVATE amayui-runtime)
add_test(NAME host-hook COMMAND lift-host-hook)

# ---- pure：**P2b-6 / M45 的 4 组 canonical 同步单测** + fault 冷块计数器 + canonical 兜底 ----
# ★ 判据（红了意味着什么）见 `tests/proto_dabi.cpp` 的头注：canonical 与 cpu 同一字段设成**不同**
#   值，helper 之后 canonical 必须等于 **helper 写完的值**（clock/peek 的 EAX/ESP/EIP、rep 的
#   ECX/EDI/ESI（stos 不写 ESI）、host hook 的 EAX=0、instr hook 的逐字节不变）。
# ★ 顶层无条件注册 ⇒ **pure** 档（假 GuestMemory / X86 / ShimRegistry / Clock；零 AOT / 零安装）。
add_executable(lift-proto-dabi tests/proto_dabi.cpp)
target_link_libraries(lift-proto-dabi PRIVATE amayui-runtime)
add_test(NAME proto-dabi COMMAND lift-proto-dabi)
# ★ C1b-2+3：目标入口模型的 runtime ABI 夹具（`lift_call_guest` 状态契约 / `lift_entry_miss` 点名 /
#   D→U→D 多层 BAIL / sync kind1 拒绝）。与 IR 形状夹具 `lift-entry-model` 分开落点。
add_executable(lift-entry-abi tests/lift_entry_abi.cpp)
target_link_libraries(lift-entry-abi PRIVATE amayui-runtime)
add_test(NAME lift-entry-abi COMMAND lift-entry-abi)

# ---- pure：**同步调用的 status 3 协议 + ④ 的文案分档**（S4b 批 3：⑤-1 + ④）-------------------
# ★ 判据（红了意味着什么）见 `tests/sync_call.cpp` 的头注：
#   ① status 3（SEH-PENDING）逃出同步调用时，帧登记与哨兵边界槽**必须还在**（`depth()==1` /
#      `innermostBoundary` 仍是哨兵槽 / `sehBoundaryOf == Found` / `stop_why == nullptr`）；
#      红了 ⇒ `pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据看不到边界（设计 §13.3.4 的 P0-4）。
#   ② 其它 status 的映射 + "当场注销"不变；闭集合外的 status 响亮停。
#   ③ ④ 的文案分档：入口文案只讲入口（不含 HANDOFF）；续接的三条成因文案各自不同且点名 EA。
# ★ 测试面 = 本 TU 里的**强符号** `lift_call_guest_sync` / `lift_call_guest_sync_present`（覆盖
#   `src/aot/lift_sync_stub.cpp` 的弱符号）⇒ 只考 C++ 侧协议；生成物的 `cs_seh_cur` / `cs_lost_*`
#   分支只有生成物形状读数（IR 级夹具见 `.tmp/v13-s4b/plan.md` 的 Q4）。
# ★ **顶层无条件**注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）。
add_executable(lift-sync-call tests/sync_call.cpp)
target_link_libraries(lift-sync-call PRIVATE amayui-runtime)
add_test(NAME sync-call COMMAND lift-sync-call)


# ---- 2026-11-27：`tests/input_plan.cpp` 的 20 个子用例（CTest 注册已整块删）----
#   `--input-plan` / `.plan` 整体退役（`REQ-01M875NDRETPPNN68VCE3VMCT1`）⇒ 这个纯 DSL 面的
#   单元套件随类一起退场；`InputPlan` 类 / `recipe.*` / `interaction_graph.*` / `recipe_json.*`
#   与产品入口 `--input-plan` / `--input-plan-trace` 同批删除。
#   ⚠ 台账里仍有 4 条 `done` 单的 `verify:` 指着旧 CTest 名 —— 那几行**预期红**（父级改锚）。

# ---- 2026-11-28：`tests/trigger_runner.cpp` 随 v1 兼容层删除（TriggerRunner / armed 集合）----
#   `ctx.at` / `once` / `waitAny` 的行为由 `plugin-runtime` 覆盖；`IntentExecutor` 的一读点一条
#   由 `input-inject-visible` 与 `plugin-runtime` 的 Tick.input 用例覆盖。

# ---- pure：**注入真的能被引擎看见**（2026-11-19 裁决；`tests/input_inject_visible.cpp`）----
# ★ 判据（红了意味着什么）：
#   ① click 的**两段形状**回来了吗（move 与 down 同读点 = 引擎用的还是 move 之前的锁存位置）；
#   ② 抬起闸门是不是"按下之后至少 N 个 **KeyLevel** 读点"（换回 `inputSampleCount()` 就红 ——
#      那个计数把 `GetCursorPos` 也算样本，位置读点能满足它而按键一次都没被读到，2026-11-19 的根因）；
#   ③ 两条墙钟兜底（不读位置 ⇒ 一定按下；不读按键 ⇒ 一定抬起，且到期之前不许动作）；
#   ④ 注入会话结束（配方走完 / `releaseAll`）⇒ 光标所有权交还 OS（真鼠标重新生效）。
# ★ 顶层无条件注册 ⇒ **pure** 档（不建 SDL 窗口、不需要游戏 / LFS）。
# ⚠ "引擎会不会命中那个宝藏"不在这里（那是人工 SAVE05 的事）；本用例只判注入层的时序与所有权。
add_executable(lift-input-inject-visible tests/input_inject_visible.cpp)
target_link_libraries(lift-input-inject-visible PRIVATE amayui-runtime)
add_test(NAME input-inject-visible COMMAND lift-input-inject-visible)

# ---- 2026-11-14：`interaction-graph`（`tests/interaction_graph.cpp`）已按测试模型删除 ----
# 判据是"交互图走通 / 等一屏 → 点一下"这类**业务正确性**（测试模型单
# `REQ-01M7ATAB5A18W7XBCKFBEQS7HB` 点名取消）；它**不进测试**。复现命令见
# `docs/03-emulator/defects.md` BUG-16。
# ★ 2026-11-16：**入口本身也退役了**（`--interaction-graph` / `--interaction-trace` /
#   `--interaction-fail-dump` 三个 CLI 参数 + 仓根 `graphs/` + `scripts/interaction/`）。登记单
#   `REQ-01M7HQ57XV66FZQA5ECGHWD71N`。★ 2026-11-27（`REQ-01M875NDRETPPNN68VCE3VMCT1`）：
#   `runtime/interaction_graph.*` / `recipe.*` / `recipe_json.*` 与 `--input-plan` 一起整体删除。

add_executable(lift-memory-pages tests/memory_pages.cpp)
target_link_libraries(lift-memory-pages PRIVATE amayui-runtime)
add_test(NAME memory-pages COMMAND lift-memory-pages)

# ---- pure：PE 载入的坏输入（自造最小 PE；坏节 / 坏导入必须拒绝启动）----
add_executable(lift-pe-loader tests/pe_loader.cpp)
target_link_libraries(lift-pe-loader PRIVATE amayui-runtime)
add_test(NAME pe-loader COMMAND lift-pe-loader)

# ---- pure：fault 归因（宿主 AV 不许被报成"上一次 guest 访存"）----
# ★ 原口径：顶层无条件注册 ⇒ pure 档；两平台都**真跑**（POSIX = fork + 管道，Windows = 同一个 exe 再启动一次
#   + 临时文件，平台差异在 tests/fault_report.cpp 内部用 `#ifdef` 处理）。
#   ⛔ 不 LIFT_SKIP、⛔ 不因为平台差异把它降成 assets（REQ-01M6JFZFN15MBPG7Y89WNZACFW #1）。
# ★ 记录项 6：`fault-report` 的 `LIFT_WATCH` 解析器 / 写观察用例只在 `LIFT_WATCH_BUILD=ON` 档存在
#   （OFF 档 `memory.*` 的 watch 实现不编 ⇒ 不能构建这条用例）。configure 硬闸保证任何
#   `LIFT_BUILD_TESTS=ON` 的树都不可能 `LIFT_WATCH_BUILD=OFF` ⇒ 这个 `if` 在测试树里恒真。
#   ★ 档位：`add_test` 留在 `if(LIFT_WATCH_BUILD)` **之外**（target 仍只在 ON 档编）⇒ 注册位置是
#     "顶层无条件"（`cmakeTestTier()` 透明 `if(LIFT_BUILD_TESTS)`）⇒ 仍是 **pure** 档。
#     硬闸已保证"测试树 ⇒ WATCH=ON" ⇒ `add_test` 指向的 target 一定存在；产品树（tests OFF）不注册。
if(LIFT_WATCH_BUILD)
add_executable(lift-fault-report tests/fault_report.cpp)
target_link_libraries(lift-fault-report PRIVATE amayui-runtime)
endif()
add_test(NAME fault-report COMMAND lift-fault-report)

# ---- pure：fault 报告的**追加现场**（host ctx / 脚本 / local-ptr 池）的格式化与采集保护 ----
# ★ 顶层无条件注册 ⇒ pure 档：合成 `FaultDiag` 直接驱动纯函数 `printFaultDiag`
#   （⛔ 不制造真 AV），另用 `GuestMemory` 的未提交页断言"每一次 guest 读都先 committed()、
#   读失败不崩"。真 fault 的端到端面仍由上面的 `fault-report` 钉。
add_executable(lift-fault-diag tests/fault_diag.cpp)
target_link_libraries(lift-fault-diag PRIVATE amayui-runtime)
add_test(NAME fault-diag COMMAND lift-fault-diag)

# ---- pure：P0 嵌套 guest 回调栈 + headless 窗口 / 消息队列 ----
add_executable(lift-guest-call tests/guest_call.cpp)
target_link_libraries(lift-guest-call PRIVATE amayui-runtime)
add_test(NAME guest-call COMMAND lift-guest-call)

add_executable(lift-host-window tests/host_window.cpp)
target_link_libraries(lift-host-window PRIVATE amayui-runtime)
add_test(NAME host-window COMMAND lift-host-window)

add_executable(lift-user32-window tests/user32_window.cpp)
target_link_libraries(lift-user32-window PRIVATE amayui-runtime)
add_test(NAME user32-window COMMAND lift-user32-window)

# ---- pure：GetMessageA + 宿主事件源（P3；假事件源，不建 SDL 窗口）----
add_executable(lift-window-events tests/window_events.cpp)
target_link_libraries(lift-window-events PRIVATE amayui-runtime)
add_test(NAME window-events COMMAND lift-window-events)

# =====================================================================================
# pure：**注入通道不依赖 OS**（2026-11-08）
# ★ 判据（红了意味着什么）：一份 `--input-script` 时间线在**没有 SDL 视频、没有窗口焦点、
#   没有任何人挪过真实光标**的进程里跑完之后，guest 通过它自己的读点看到注入：
#   `GetAsyncKeyState` 返回 0x8000、`GetCursorPos` 返回注入坐标 + 窗口原点、`PeekMessageA`
#   取到 WM_LBUTTONDOWN / WM_KEYDOWN / WM_LBUTTONUP；而 `click` 的按下与抬起跨了一帧
#   （guest 必须两态都采到）。
# ★ 顶层无条件注册 ⇒ **pure** 档（不建 SDL 窗口、不需要游戏 / LFS）。
# ⛔ 不许给它 `SDL_VIDEODRIVER=dummy` 之类的环境：那会掩盖"注入其实靠 SDL 事件泵"的回归。
# =====================================================================================
add_executable(lift-input-injection tests/input_injection.cpp)
target_link_libraries(lift-input-injection PRIVATE amayui-runtime)
add_test(NAME input-injection COMMAND lift-input-injection)

# ---- 2026-11-14：`skip-logo`（`tests/skip_logo.cpp`）已按测试模型删除 ----
# 它断的是**我方钩子的内部形态**（只写 `T_Command+0x5EB5C` 这一格、邻居不动）⇒ BUG-14 反模式；
# 口径留在 `apps/emulator-lift/README.md` §4.1b 与 `docs/03-emulator/defects.md`，
# 复现命令见 `docs/03-emulator/observations.md`。

# ---- pure：MessageBox（uType→返回值表 / headless 不阻塞 / 模态状态机 / Yield 单令牌）----
# ★ 判据见 `tests/messagebox.cpp` 文件头。顶层无条件注册 ⇒ **pure** 档（不需要安装 / 窗口 / LFS）：
#   假 sink 覆盖系统框缝（`showSystemMessageBox`）；真闭窗链是**缺陷复现件**，不进测试
#   （复现命令见 `docs/03-emulator/observations.md`；测试模型单 `REQ-01M7ATAB5A18W7XBCKFBEQS7HB`）。
add_executable(lift-messagebox tests/messagebox.cpp)
target_link_libraries(lift-messagebox PRIVATE amayui-runtime)
add_test(NAME messagebox COMMAND lift-messagebox)

# ---- pure：guest 后缓冲格式选择（六种 masks，不按 bpp 猜）----
add_executable(lift-frame-blit tests/frame_blit.cpp)
target_link_libraries(lift-frame-blit PRIVATE amayui-runtime)
add_test(NAME frame-blit COMMAND lift-frame-blit)

# ---- SDL 窗口 / 呈现（需要窗口系统；无桌面 ⇒ SKIP 77）----
# dummy + software：测窗口/纹理/上传/渲染/回读的机械正确性（明确打印“不是 GPU”）。
# --gpu：默认 GPU 驱动列表；必须 SDL_GetGPURendererDevice()!=NULL 才算通过（不许 software 假绿）。
add_executable(lift-present-window tests/present_window.cpp)
target_link_libraries(lift-present-window PRIVATE amayui-runtime)
add_test(NAME present-window COMMAND lift-present-window)
set_tests_properties(present-window PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)
add_test(NAME present-window-gpu COMMAND lift-present-window --gpu)
set_tests_properties(present-window-gpu PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# 窗口调试叠层（sink 的内部 `overlay` 位，默认关；AOT CLI 的 `--overlay` 已删除）
# —— 判据见 `tests/overlay.cpp` 文件头
# =====================================================================================
# ★ 顶层无条件注册 ⇒ **pure** 档（字体 / 格式化 / 只写矩形 + software 渲染器上的可见性）。
#   dummy 视频下只测窗口/纹理/上传/回读的机械正确性；`--gpu` 那条测**直出**（无 GPU ⇒ SKIP 77）。
#   ★ `overlay-gpu` 必须不带 SDL_VIDEODRIVER=dummy：直出要真的 claim 窗口。
add_executable(lift-overlay tests/overlay.cpp)
target_link_libraries(lift-overlay PRIVATE amayui-runtime)
add_test(NAME overlay COMMAND lift-overlay)
set_tests_properties(overlay PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)
add_test(NAME overlay-gpu COMMAND lift-overlay --gpu)
set_tests_properties(overlay-gpu PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# M0 · UI 画布原点（`ui/canvas.h`）+ 宿主字体文本栅格化（`ui/raster.cpp` / `ui/hud.cpp`）
# =====================================================================================
# ★ `ui-canvas`：纯函数 `uiCanvasOrigin`（B2 的唯一一份算术）—— 顶层无条件注册 ⇒ **pure** 档。
#   红了 = 16:9 偏移非 0 / 非 16:9 的居中偏移丢了（HUD 会落到黑边里或贴边）。
add_executable(lift-ui-canvas tests/ui_canvas.cpp)
target_link_libraries(lift-ui-canvas PRIVATE amayui-runtime)
add_test(NAME ui-canvas COMMAND lift-ui-canvas)

# ★ `ui-text`：中文（`天結`）经宿主字体出字 + display list 栅格化 + 字体缺失 = 硬失败。
#   顶层无条件注册 ⇒ pure 档；**缺字体文件 ⇒ SKIP 77**（与 `gdi-font` 同一档，⛔ 不假绿）。
add_executable(lift-ui-text tests/ui_text.cpp)
target_link_libraries(lift-ui-text PRIVATE amayui-runtime)
add_test(NAME ui-text COMMAND lift-ui-text)
set_tests_properties(ui-text PROPERTIES SKIP_RETURN_CODE 77)

# ---- GPU 光栅化（唯一实现）：独立 SDL_GPUDevice + 离屏 target + 读回 ----
# 两档都要求真的 GPU 设备：dummy 视频下建不出设备 ⇒ 返回 77（SKIP），⛔ 不是"跑绿"。
add_executable(lift-gpu-raster tests/gpu_raster.cpp)
target_link_libraries(lift-gpu-raster PRIVATE amayui-runtime)
add_test(NAME gpu-raster COMMAND lift-gpu-raster)
set_tests_properties(gpu-raster PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)
add_test(NAME gpu-raster-gpu COMMAND lift-gpu-raster --gpu)
set_tests_properties(gpu-raster-gpu PROPERTIES SKIP_RETURN_CODE 77)

# ---- GPU 直出（`--present window`）：窗口 claim + target→swapchain ----
# 判据是**窗口像素 == 送进去的后缓冲**（含 16bpp 转换 / 尺寸变化 / 连续两帧）。
# 窗口 claim 不成立（dummy 视频 / 无桌面）⇒ SKIP 77：⛔ 不拿 renderer 路径冒充直出。
# ★ 顶层无条件注册（不需要游戏 / LFS）⇒ pure 档；缺窗口系统时按 SKIP 处理。
add_executable(lift-gpu-direct-present tests/gpu_direct_present.cpp)
target_link_libraries(lift-gpu-direct-present PRIVATE amayui-runtime)
add_test(NAME gpu-direct-present COMMAND lift-gpu-direct-present)
set_tests_properties(gpu-direct-present PROPERTIES SKIP_RETURN_CODE 77)

# ---- GPU 合批（入队 + 一次 flush）：pure 档（Mock 后端，不碰 SDL / GPU）----
# 判据：N 次 Draw 只 flush 1 次；Clear(TARGET) / Present / 换 target 各触发 flush + syncToGuest 1 次，
# 且 syncFromGuest 在队列非空时被拒绝（⛔ 静默覆盖）。去掉 flush ⇒ 队列不清空 ⇒ 当场红。
add_executable(lift-gpu-batch tests/gpu_batch.cpp)
target_link_libraries(lift-gpu-batch PRIVATE amayui-runtime)
# ★ **必须显式依赖产品 exe**（`REQ-01M7K2J7VXKJMK1BJ3H7YCVJFJ`）：`lift/no-gpu-refuses-start`
#   （`tests/gpu_batch.cpp` 的子进程臂，见上方 `:650`）**spawn** `$<TARGET_FILE:amayui-cli>`
#   去读它的退出码与 stderr；而变异自检的 `buildTarget: 'lift-gpu-batch'` 只重建**守卫** exe
#   ⇒ 落在 `src/entry/main.cpp` 的那个变异会让产品 exe 停在**变异前** ⇒ 守卫跑的是旧二进制
#   ⇒ 那条变异**假绿**（`cli-aot-flags` / `aot-audio-wiring` 的同形坑）。
#   加这一行之后 `cmake --build out --target lift-gpu-batch` 会把产品 exe 一起重编重链。
#   ⛔ 删了不会红，只会让「无 GPU 时不再拒绝启动」这条变异自检**静默**变成声称。
add_dependencies(lift-gpu-batch amayui-cli)
# ★ 顶层无条件注册 ⇒ pure 档（`AGENTS.md` §5：判据是注册位置）。
#   这条同时承载后缓冲 LockRect 的屏障用例（`caseBackBufferLockBarrier`）—— 只注册 `--gpu` 那条的话，
#   在无 GPU 机器上它会 SKIP 77 ⇒ "删屏障"的变异静默逃逸。
add_test(NAME gpu-batch-order COMMAND lift-gpu-batch)

# ---- 同一份夹具的真后端判据：Clear / 纹理 LockRect / SetRenderTarget 之后像素块对、队列空 ----
# dummy 视频下建不出 SDL_GPU 设备 ⇒ SKIP 77（⛔ 不拿 pure 档冒充真后端绿）。
add_test(NAME gpu-batch-barrier COMMAND lift-gpu-batch --gpu)
set_tests_properties(gpu-batch-barrier PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)

add_executable(lift-mechanism tests/mechanism.cpp)
target_link_libraries(lift-mechanism PRIVATE amayui-runtime)
add_test(NAME mechanism COMMAND lift-mechanism)

# ---- pure：`ShimRegistry` 的桩 EA 解析 —— **槽位索引 ≡ 线性扫描**（S1 性能修的等价合同）----
# 判据见 `tests/shim_stub_index.cpp` 头注释：① 每个已登记 shim 都由索引直接命中（`stubIndexSlowPathHits`
# 不动，⛔ 不是墙钟断言）；② 桩页**逐槽**（含从未发号的那些）`byStubEa`/`idForStub` 与"扫 defs_ 取
# 第一条"的定义相同；③ 页外/未对齐 ⇒ nullptr；④ addRuntime 追加后旧槽映射仍指向同一条（存 id 不存
# 指针）；⑤ 夹具直写 stub_ea 后仍等于线性扫描（慢路径兜底）。
# ★ 不需要游戏资产 / GPU ⇒ 顶层无条件注册 = pure 档。
add_executable(lift-shim-stub-index tests/shim_stub_index.cpp)
target_link_libraries(lift-shim-stub-index PRIVATE amayui-runtime)
add_test(NAME lift-shim-stub-index COMMAND lift-shim-stub-index)

# ---- pure：P1 / B2 —— DirectDraw 2D 核心（动态导出 + COM 对象 + surface/Blt/Lock/Flip/枚举）----
add_executable(lift-ddraw tests/ddraw.cpp)
target_link_libraries(lift-ddraw PRIVATE amayui-runtime)
add_test(NAME ddraw COMMAND lift-ddraw)

# ---- pure：M2 —— DirectSound **silent 层**（SCOPE §1「音频 = 延后实现（silent）」）----
# 判据：`LoadLibraryA("DSOUND.DLL")` + `GetProcAddress("DirectSoundCreate")` → 假模块句柄 + 动态导出；
#       IDirectSound8 / IDirectSoundBuffer8 的取证槽；`Lock` 给**真 guest 内存**（引擎往里写 PCM）、
#       `Unlock` / `Play` 记账，日志里能断言"累计 PCM 字节 / Play 了几次"（见 tests/dsound.cpp）。
add_executable(lift-dsound tests/dsound.cpp)
target_link_libraries(lift-dsound PRIVATE amayui-runtime)
add_test(NAME dsound COMMAND lift-dsound)

# ---- pure：方案 D 的音频设备模型（逐缓冲格式 / 通知次序 / dump / 喂料身份；不碰 SDL 设备）----
add_executable(lift-audio tests/audio.cpp)
target_link_libraries(lift-audio PRIVATE amayui-runtime)
add_test(NAME audio-device COMMAND lift-audio)

# ---- pure 的机械部分总是跑；`LIFT_AGE_EXE` **无条件**注入（语料假定在场）----
# ★ 2026-11-13：以前这条 injection 只在 `if(EXISTS …sectfix.EXE)` 里做（存在性闸）⇒ 去掉：
#   资产部分由测试自己判（`LIFT_AGE_EXE` 指向的文件缺失 ⇒ 它自己红；变量缺失 ⇒ SKIP 77）。
add_executable(lift-pe-resource tests/pe_resource.cpp)
target_link_libraries(lift-pe-resource PRIVATE amayui-runtime)
add_test(NAME pe-resource COMMAND lift-pe-resource)
set_tests_properties(pe-resource PROPERTIES
    ENVIRONMENT "LIFT_AGE_EXE=${AGE_SECTFIX_EXE}" SKIP_RETURN_CODE 77)

add_executable(lift-agerc-module tests/agerc_module.cpp)
target_link_libraries(lift-agerc-module PRIVATE amayui-runtime)
add_test(NAME agerc-module COMMAND lift-agerc-module)
set_tests_properties(agerc-module PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：guest 区域布局的**关系**不变量（`runtime/image.h` 的 `GuestLayout` 是唯一真源）----
# 判据见 `tests/region_layout.cpp` 头注释：① 所有命名区间两两不相交；② AGERC 的 fallback base
# 不在任何区间里（尤其不在 arena 内）且 ≥ arena 上界；③ 区间不倒扣 / 不越出 4 GiB。
# ★ 只钉关系、⛔ 不钉"容量够用 / 地址等于多少"（那是读数）。★ 只算结构体里的数 ⇒ 资产 / GPU 都不需要
# ⇒ 顶层无条件注册 = pure 档。★ 会红的那种改法：抬 arena 不搬 AGERC fallback base（或把它改回 arena 里）。
# ★ P2 起还钉 winmm 第二上下文的三页：`winmm-disjoint`（与所有区间两两不相交）+
#   `winmm-stack-gap`（与主栈 / feeder 栈各 ≥ 1 MiB）。变异 `winmm-layout`（把栈挪进主栈）
#   在 `winmm-disjoint` 上红。
add_executable(lift-region-layout tests/region_layout.cpp)
target_link_libraries(lift-region-layout PRIVATE amayui-runtime)
add_test(NAME region-layout COMMAND lift-region-layout)

# ---- pure：`Clock` 的 seqlock 暂停快照（winmm 设计 v2 §2.7；P2）----
# 判据：冻结中 `now100ns` 不前进；解冻后扣掉暂停；`pausedCommittedMs` 只含已结算区间
# （`pausedTotalMs` 含当前冻结）；`hostPaused` 与 `snap().frozen` 同源；测试缝重置暂停账。
# ★ 只读 `Clock` 的公开读数、不真睡 ⇒ 顶层无条件注册 = pure 档。
# ★ 变异 `clock-snapshot`：删掉 `unfreeze()` 的 `paused_100ns_` 累加 ⇒ 本用例红。
add_executable(lift-clock-snapshot tests/clock_snapshot.cpp)
target_link_libraries(lift-clock-snapshot PRIVATE amayui-runtime)
add_test(NAME clock-snapshot COMMAND lift-clock-snapshot)

add_executable(lift-mnemonics tests/mnemonics.cpp)
target_link_libraries(lift-mnemonics PRIVATE amayui-runtime)
add_test(NAME mnemonics COMMAND lift-mnemonics)

# ---- pure：码页 / 字符串（wsprintfA varargs + CP932 表）----
add_executable(lift-strfmt tests/strfmt.cpp)
target_link_libraries(lift-strfmt PRIVATE amayui-runtime)
add_test(NAME strfmt COMMAND lift-strfmt)

# ---- pure：码页族（MultiByteToWideChar / WideCharToMultiByte 走真 CP932 表）----
add_executable(lift-codepage tests/codepage.cpp)
target_link_libraries(lift-codepage PRIVATE amayui-runtime)
add_test(NAME codepage COMMAND lift-codepage)

# ---- pure：`0x3F2` 桥接的**通用操作数取值器**（设计 utf8-text-bridge-design.md §3）----
# 判据见 tests/plugin_script_text.cpp 的头注释：int 池编码（DEC 公式）/ int 表 type 0/1/3/9/0x8003、
# 28 B 记录与 type 14 名字行、4096 B 上限、UTF-8 / CP932 坏字节的"照画"降级、全角数字 + `%d` 模板、
# `readRecordOperand`（只取记录地址）/ `encodeUtf8`（写侧，孤立代理 ⇒ U+FFFD）。
# 夹具 = 假 Engine + 假池 + 假指令（全部合成）；⛔ 不读游戏 / LFS ⇒ 顶层无条件注册 = pure 档。
add_executable(lift-plugin-script-text tests/plugin_script_text.cpp src/plugin/plugin_script_operands.cpp)
target_link_libraries(lift-plugin-script-text PRIVATE core)
add_test(NAME plugin-script-text COMMAND lift-plugin-script-text)

# ---- pure：`0x3F2 cmd=1 format-text`（设计 utf8-text-bridge-design.md §2.3 / §3 / §6 S4）----
# 判据见 tests/plugin_script_format.cpp 的头注释：模板 → UTF-8 → local string 记录（内联 / 不分配 /
# grow / 第二次 grow / 不缩容）+ 六类失败（bad_target / bad_op / too_long / bad_record / out_of_memory）
# 都保证记录 24 B 与 `bytesInUse()` 前后不变。
# 夹具 = 假 Engine + 假帧 + local string 池 + 真 `GuestHeap`（≥64 KiB）；⛔ 不读游戏 / LFS
# ⇒ 顶层无条件注册 = pure 档（AGENTS §12.4）。
add_executable(lift-plugin-script-format tests/plugin_script_format.cpp
               src/plugin/plugin_script_format.cpp
               src/plugin/plugin_script_operands.cpp
               src/ui/guest_string.cpp)
target_link_libraries(lift-plugin-script-format PRIVATE core)
add_test(NAME plugin-script-format COMMAND lift-plugin-script-format)

# ---- pure：`0x3F2` 的 handler 表项**安装器**（设计 `.tmp/plugin-profile/design-opcode-probe.md` §4.2）----
# 判据：桩未发号 ⇒ NoStub / 首次安装 old==默认 handler 且回读==桩 EA / 再调幂等（wrote==false）/
# 模拟引擎重填 ⇒ 重写且 old 照实回填 / 表页未提交与地址溢出 ⇒ BadTable / Engine 未发布 ⇒ NoEngine。
# 夹具 = 纯 `GuestMemory`（⛔ 不读游戏 / LFS / 不装配 CPU）⇒ 顶层无条件注册 = pure 档。
# ★ 运行期只在 `0x4BB412` 的一次性调用点进它；"生成物 1 个 call + 紧跟 bb_4BB412"由构建期
#   `--closure-gate` 硬闸 + `out/aot/lift_aot.part*.ll` 的 `rg` 读数核对（不是本用例的判据）。
add_executable(lift-plugin-script-opcode-install tests/plugin_script_opcode_install.cpp
               src/plugin/plugin_script_opcode_install.cpp)
target_link_libraries(lift-plugin-script-opcode-install PRIVATE core)
add_test(NAME plugin-script-opcode-install COMMAND lift-plugin-script-opcode-install)

add_executable(lift-log-policy tests/log_policy.cpp)
target_link_libraries(lift-log-policy PRIVATE amayui-runtime)
add_test(NAME log-policy COMMAND lift-log-policy)

add_executable(lift-quartz-video tests/quartz_video.cpp)
target_link_libraries(lift-quartz-video PRIVATE amayui-runtime)
add_test(NAME quartz-video COMMAND lift-quartz-video)

# ---- pure：文件与路径族（S6；临时目录，不碰游戏）----
add_executable(lift-file-io tests/file_io.cpp)
target_link_libraries(lift-file-io PRIVATE amayui-runtime)
add_test(NAME file-io COMMAND lift-file-io)

# ---- pure：**读侧 bundle 层 + 清单缺件**（`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）----
# 判据见 tests/bundle_layer.cpp 头注释：① bundle 赢安装根 ② 影子仍压过 bundle（层不是整树切换）
# ③ `find()` 三侧合并且无重名 / 按 UTF-8 排序 ④ 清单缺件必须走 bundle 专用解析（安装根补不上）
# ⑤ size / sha256 的 kind 不混 ⑥ schema 硬错 ⑦ `setBundleDir("")` 关闭 ⑧ 写侧：copy-up 内容
# 来源 = bundle，且 bundle-only 的删除 / 改名 / 建目录返回 install_tree（⛔ 不写 bundle）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）；不 spawn 产品 exe、不需要 GPU。
add_executable(lift-bundle-layer tests/bundle_layer.cpp)
target_link_libraries(lift-bundle-layer PRIVATE amayui-runtime)
add_test(NAME bundle-layer COMMAND lift-bundle-layer)

# ---- pure：本轮从 stub 变真实现的四族（M1c）----
# ★ 判据是 A5（七族内的导入不许是 stub）：每族一组行为夹具，见 tests/*_ext.cpp 的文件头。
add_executable(lift-sync-ext tests/sync_ext.cpp)
target_link_libraries(lift-sync-ext PRIVATE amayui-runtime)
add_test(NAME sync-ext COMMAND lift-sync-ext)

add_executable(lift-file-path-ext tests/file_path_ext.cpp)
target_link_libraries(lift-file-path-ext PRIVATE amayui-runtime)
add_test(NAME file-path-ext COMMAND lift-file-path-ext)

add_executable(lift-locale-ext tests/locale_ext.cpp)
target_link_libraries(lift-locale-ext PRIVATE amayui-runtime)
add_test(NAME locale-ext COMMAND lift-locale-ext)

add_executable(lift-process-ext tests/process_ext.cpp)
target_link_libraries(lift-process-ext PRIVATE amayui-runtime)
add_test(NAME process-ext COMMAND lift-process-ext)

# ---- pure：**墙钟 vs uptime** 的拆分（BUG-30；判据见 tests/kernel32_time.cpp 文件头）----
# ★ 修前的形状：GetLocalTime / GetSystemTime 把宿主 uptime 当 1970 epoch 展开（存档显示 1970/1/6）。
#   这里同时钉两条：uptime 仍是单调 uptime（GetTickCount），墙钟 / 本地时间 / FILETIME 走真实 epoch；
#   时区通过 `shims/time_zone.h` 的测试缝注入（⛔ 不依赖本机 TZ、不断言当前年份）。
add_executable(lift-kernel32-time tests/kernel32_time.cpp)
target_link_libraries(lift-kernel32-time PRIVATE amayui-runtime)
add_test(NAME kernel32-time COMMAND lift-kernel32-time)

# ---- pure：S6 前三族的**核心行为**（内存 / 错误码·TLS / 同步）----
# ★ 补的是"最常走的那条路"没有可再校验观察的缺口（审计单 REQ-01M6JFZ73GTZE9F6967RRSH6CE）；
#   判据见 tests/shims_core.cpp 的文件头（每条至少两个断言，含宿主可见状态）。
add_executable(lift-shims-core tests/shims_core.cpp)
target_link_libraries(lift-shims-core PRIVATE amayui-runtime)
add_test(NAME shims-core COMMAND lift-shims-core)

# ---- pure：advapi32 注册表 no-op 的**参数校验**（API 合同，REQ-01M7ATN3WPB14TVZJWZXTPQW3V）----
# ★ 只锁"参数非法 ⇒ 87 / 合法路径逐字不变"；⛔ 不锁取值口径（注册表整体 no-op，SCOPE §1）。
#   依据 = 本机实测（Win11 x64 / P/Invoke），见 tests/advapi32_registry.cpp 的文件头。
add_executable(lift-advapi32-registry tests/advapi32_registry.cpp)
target_link_libraries(lift-advapi32-registry PRIVATE amayui-runtime)
add_test(NAME advapi32-registry COMMAND lift-advapi32-registry)

# =====================================================================================
# 默认档：要 **LFS 语料**（执行源 / `.lst`，不在仓库里，见 `.gitignore`）的**接口合同**
# ★ 2026-11-13 用户裁决：档位按**用途**，⛔ 不按"语料在不在" —— 下面这些都是接口合同，
#   一律**顶层无条件注册**：`loader` / `decode-crosscheck` / `corpus-mnemonics`。
# ★ 缺语料时**不缩水**：这些用例自己判（`LIFT_SKIP` 77 / 红），configure 期的盘点行会把
#   MISSING 与全路径写出来。⛔ 不要再用 `if(EXISTS …)` 决定它们注册与否（那就又回到老路）。
# ★ 语料路径（`AGE_SECTFIX_EXE` / `AGE_LST`）已在测试区开头定义一次，这里只引用。
# ★ `boot-trace` 已移进 `LIFT_STRESS`（它跑真游戏，按测试模型不属于合同档）；它是**读数档**
#   （同输入两次 trace 逐字节相同 + 稳定 hash），**变异清单不覆盖它**（2026-11-14 摘条目：
#   默认机器上它恒为占位，⛔ 留一条永远不跑的变异条目只会让清单显得"覆盖了"）。
#   `base-coverage`（导入覆盖普查）已删 —— 原由 `emulator-lift --report` 承担；该入口 2026-11-16 随解释器退役 ⇒ 今天无替代。
# =====================================================================================

# ---- 默认：执行源（拆壳件）的真实 PE 载入 ----
add_executable(lift-loader tests/loader.cpp)
target_link_libraries(lift-loader PRIVATE amayui-runtime)
add_test(NAME loader COMMAND lift-loader)
set_tests_properties(loader PROPERTIES
    ENVIRONMENT "LIFT_AGE_EXE=${AGE_SECTFIX_EXE};LIFT_AGE_LST=${AGE_LST}" SKIP_RETURN_CODE 77)

# ---- 2026-11-14：`base-coverage`（`tests/base_coverage.cpp`，A5 导入覆盖普查）已按测试模型删除 ----
# 判据是"跑到 L2 + 动态缺口为空"的业务结论；缺口**普查**原由 `emulator-lift --report` 承担，
# 该入口 2026-11-16 随解释器退役 ⇒ 今天无替代（⛔ 不新写工具）；复现命令见 `docs/03-emulator/observations.md`。

add_executable(lift-decode-crosscheck tests/decode_crosscheck.cpp)
# ★ 批次 4：装载面换成 `tests/fake_x86.h` 的 `BareFixture`（`loadImage` / `loadLst`）⇒ 只链产品运行期库。
target_link_libraries(lift-decode-crosscheck PRIVATE amayui-runtime)
add_test(NAME decode-crosscheck COMMAND lift-decode-crosscheck)
set_tests_properties(decode-crosscheck PROPERTIES
    ENVIRONMENT "LIFT_AGE_EXE=${AGE_SECTFIX_EXE};LIFT_AGE_LST=${AGE_LST}" SKIP_RETURN_CODE 77)

add_executable(lift-corpus-mnemonics tests/corpus_mnemonics.cpp)
target_link_libraries(lift-corpus-mnemonics PRIVATE amayui-runtime)
add_test(NAME corpus-mnemonics COMMAND lift-corpus-mnemonics)
set_tests_properties(corpus-mnemonics PROPERTIES
    ENVIRONMENT "LIFT_AGE_EXE=${AGE_SECTFIX_EXE};LIFT_AGE_LST=${AGE_LST}" SKIP_RETURN_CODE 77)

# ---- pure：对象表 / DC 状态 / SelectObject 旧值恢复 / GGO 格式算术 / 自洽（合成字形源）----
add_executable(lift-gdi tests/gdi.cpp)
target_link_libraries(lift-gdi PRIVATE amayui-runtime)
add_test(NAME gdi COMMAND lift-gdi)

# ---- pure：GDI `lfWidth` 的横向缩放（纯函数；不读字体）----
# 判据见 tests/font_width_scale.cpp 文件头：lfWidth==0/natural<=0 原样、真机比值表（-20⇒31、-10⇒16）、
# **四舍五入**（分母 = 未取整的 19.2）、至少 1px、正负同值、INT_MIN 不溢出、字形（advance/黑框/origin/
# 覆盖率）同一比例缩放且比例 1 时逐字节不变。
# ★ 顶层无条件注册 ⇒ pure 档；`tools/mutate-check.mjs` 的 `fontWidthScaleAdvance` 变异指向它。
add_executable(lift-font-width-scale tests/font_width_scale.cpp)
target_link_libraries(lift-font-width-scale PRIVATE amayui-runtime)
add_test(NAME font-width-scale COMMAND lift-font-width-scale)

# ---- assets：GDI `lfWidth` 的完整语义（真 Amayui CN：tmAve = OS/2 19、lfWidth=-20 ⇒ 31）----
# 判据见 tests/gdi_width.cpp 文件头：① tmAve = OS/2 平均宽（19，⛔ 不是 'M' 的 27）；
# ② lfWidth=0 = 自然宽度（advance/位图逐字节同 FT）；③ lfWidth 缩放 advance/黑框/origin/位图一起；
# ④ GGO gmCellIncX / GetTextMetricsA / extent / TextOut 同源；⑤ 纵向不动、确定性。
# ★ 缺字体文件 ⇒ SKIP 77（与 `gdi-font` / `ui-text` 同一档）。
# ★ `tools/mutate-check.mjs`：`tmAveCharWidth` 退回 'M' / `gdiGlyph` 忽略 lfWidth 两条变异的守卫。
add_executable(lift-gdi-width tests/gdi_width.cpp)
target_link_libraries(lift-gdi-width PRIVATE amayui-runtime)
add_test(NAME gdi-width COMMAND lift-gdi-width)
set_tests_properties(gdi-width PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：`FontEngine::metrics` 的度量缓存 —— **已删（2026-11-13，BUG-14）** ----
# ★ 原来整条在钉"缓存键 / 失效 / hit-miss 计数"（`tests/gdi_font_metrics_cache.cpp`），那是**内部实现
#   取舍**（键 = 字号 / bold / 字体路径；见 `docs/03-emulator/design-notes.md` 的 L3-gdi-01），
#   换一份实现就不需要成立 ⇒ 按 BUG-14 的裁决删除（含 `tools/mutate-check.mjs` 的对应变异条目）。
# ★ 它的**真 GDI 合同**（换字号后字度量必须变）已搬进上面的 `gdi-font`：用例 `metrics-size-change`。

# ---- pure：缺字形 fallback（`REQ-01M79N1ZV391BCM7MYSKK0GVV0`；用假源，不读字体文件）----
# 判据见 tests/gdi_font_fallback.cpp 文件头：①`gdiCp932Char(0xF050) == 0xE010`（⛔ 不是 U+2661）；
# ②主 face 缺字 ⇒ 交给后备提供者、返回**后备的 mask**；③缓存命中不重复记账；④主 face 有字时
# 不碰后备；⑤都缺 ⇒ 返回 true + `.notdef` 且 notdef 计数 +1；⑥重装后备来源 ⇒ 旧条目作废。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置；见 AGENTS.md §5）。
# ★ 同一个 exe 的 `--assets` 臂在下面的**默认档**块里另注册一条（`LZSS` 解压复用生产实现
#   `lift::lzssDecode`；链接 `Freetype::Freetype` 是为了直接问 FT 的断言 —— runtime 是 PRIVATE 链接）。
add_executable(lift-gdi-font-fallback tests/gdi_font_fallback.cpp)
target_link_libraries(lift-gdi-font-fallback PRIVATE amayui-runtime Freetype::Freetype)
add_test(NAME gdi-font-fallback COMMAND lift-gdi-font-fallback)

# ---- 默认档：真 Amayui CN（**宿主字体假定在场**；缺 ⇒ 测试自己 SKIP 77，⛔ 不缩水）----
# ★ 2026-11-13 用户裁决：档位按**用途**，⛔ 不按"资产在不在" —— `gdi-font` 是**接口合同**
#   （真 GDI 度量）⇒ **顶层无条件注册**，⛔ 不要再包 `if(EXISTS …)`
#   （那会让"这条用例存不存在"随机器漂、并让 README 变成假话）。
# ★ 缺字体时由测试体自己判（`fontFileAvailable()` 失败 ⇒ `LIFT_SKIP` 77，见各自文件头）。
# ★ `gdi-font` 走的是**生产** `FontEngine::metrics` 缓存（换字号 / 换 bold 都必须给出不同度量）——
#   它是这条真 GDI 合同的守卫，`tools/mutate-check.mjs` 的 `ctest:gdi-font` 指向它。
# ★ `text-baseline-lift`（宿主基线补偿 = 我方视觉策略 `baseline_lift==2`）**已按测试模型删除**
#   （2026-11-14；⛔ 业务/策略正确性不作判据）⇒ 口径留在 `docs/03-emulator/fonts.md`，
#   复现命令见 `docs/03-emulator/defects.md` BUG-08。
add_executable(lift-gdi-font tests/gdi_font.cpp)
target_link_libraries(lift-gdi-font PRIVATE amayui-runtime)
add_test(NAME gdi-font COMMAND lift-gdi-font)
set_tests_properties(gdi-font PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：字体对象的**两个正交概念**（charset = 字体属性 · code_page = 解码；P0）----
# 判据见 tests/gdi_charset_face.cpp 文件头：
#   ① legacy（charset 0x80 + codepage 932）**逐字节不变**（`uChar` 仍按 CP932 解）；
#   ② `lfCharSet` 只派生**缺省**码页（0x80/0/1/0xFF ⇒ 932；134 ⇒ 936、136 ⇒ 950、129 ⇒ 949）；
#   ③ codepage 65001 ⇒ 文本按 UTF-8、`uChar` 直接当 Unicode 码位（0x9356 ⛔ 不再解成 U+5929）；
#   ④ 其它码页（936）⇒ **明确失败**（⛔ 不静默当 932、⛔ 不悄悄当 UTF-8）；
#   ⑤ face 只由 **charset** 选：134（Sarasa Gothic SC 的字体属性）⇒ `Std`、0x80（Amayui CN）⇒ `Host`，
#      `gdiGlyph` / `gdiTextMetrics` 的 `face_out` 读数跟着 charset 走、legacy 数值逐值不变；
#   ⑥ **真 shim 形状**（guest 程序）：同一个 `uChar=0x9356` —— charset 0x80+932 ⇒ 天的 U+5929；
#      charset 134+哨兵名（⇒ codepage 65001）⇒ U+9356（face=Std）；charset 134 但无码页声明 ⇒ 936 ⇒
#      `GDI_ERROR`（证明"134 不自动 = UTF-8"，码页必须显式声明）。
# ★ 顶层无条件注册 ⇒ pure 档（`setSyntheticForTest` 的确定性字形源，不读字体文件）。
add_executable(lift-gdi-font-charset-face tests/gdi_charset_face.cpp)
target_link_libraries(lift-gdi-font-charset-face PRIVATE amayui-runtime)
add_test(NAME gdi-font-charset-face COMMAND lift-gdi-font-charset-face)

# ---- pure：D3D9 设备簇（自造 guest 代码经 vtable 调；不碰游戏 / LFS）----
add_executable(lift-d3d9 tests/d3d9.cpp)
target_link_libraries(lift-d3d9 PRIVATE amayui-runtime)
add_test(NAME d3d9 COMMAND lift-d3d9)

# ---- 真 GPU 臂：点/线与 caps 的**像素见证**（CPU 光栅已删 ⇒ 必须装隐藏窗口的 SDL_GPU 后端）----
# ★ 顶层无条件注册 ⇒ pure 档（判据是**注册位置**，见 `AGENTS.md` §5）；没有 GPU 设备 ⇒ SKIP 77
#   （`--gpu` 臂里让开 CTest 给的 `SDL_VIDEODRIVER=dummy`：dummy 视频下建不出 SDL_GPU 设备）。
add_test(NAME d3d9-gpu COMMAND lift-d3d9 --gpu)
set_tests_properties(d3d9-gpu PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)

# ---- pure：D3DX9 Sprite（对象 / 状态 / 批次协议 / 纹理上传 / trap；**不判像素**）----
# ★ 像素断言在下面的 `d3dx9-gpu` 真 GPU 臂（`REQ-01M7AAXNJY2PACYJHYVRV620Q5`：sprite 的 CPU
#   逐像素合成已删 ⇒ 缺省臂里 sprite 是"记账 + 跳过"，一个像素都不写）。
add_executable(lift-d3dx9 tests/d3dx9.cpp)
target_link_libraries(lift-d3dx9 PRIVATE amayui-runtime)
add_test(NAME d3dx9 COMMAND lift-d3dx9)

# ---- 真 GPU 臂：sprite 的**像素断言**（隐藏窗口 + SDL_GPU；无 GPU 设备 ⇒ SKIP 77）----
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置）；⛔ 不把"没跑"记成"跑绿了"。
add_test(NAME d3dx9-gpu COMMAND lift-d3dx9 --gpu)
set_tests_properties(d3dx9-gpu PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)

# ---- pure：binary `.x` 解析（`runtime/d3dx9_x.cpp`；host-only，不碰 guest）----
# ★ 判据见 `tests/d3dx9_x.cpp` 头注：合成 binary `.x` 的逐字段断言（含 fvf==0x112 / 交错顶点字节 /
#   indices / face_attrib / 材质）+ bzip 往返（测试自己用 zlib `deflateRaw` 造 `CK` 块）+
#   反例矩阵（短头 / 坏魔数 / 声明总长不符 / txt / Skin 模板 / 坏 CK / 截断 token / 空指针）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，`AGENTS.md` §12.4）。
# ★ 真实样本是**可选**的（`LIFT_D3DX_X_SAMPLE=<path>`；未设 ⇒ 用例自己 `LIFT_SKIP` 77）——
#   `.tmp/d3dx-mesh/sakura1.x` 不进仓库，也不许成为这条用例的存在前提。
add_executable(lift-d3dx9-x tests/d3dx9_x.cpp)
target_link_libraries(lift-d3dx9-x PRIVATE amayui-runtime ZLIB::ZLIB)
add_test(NAME d3dx9/x-parse COMMAND lift-d3dx9-x)
set_tests_properties(d3dx9/x-parse PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：`D3DXLoadMeshHierarchyFromXInMemory`（mesh 簇；guest 回调 + ID3DXMesh）----
# ★ 判据见 `tests/d3dx9_mesh.cpp` 头注：合成 binary `.x` 经 guest 的 4 槽 ID3DXAllocateHierarchy
#   建帧树 / container；`frame+0x04/+0x44/+0x48/+0x4C` 的归属；`ID3DXMesh` 的 FVF/计数/Lock 字节；
#   反例（坏 magic ⇒ 零回调且出参不动；fvf==0 ⇒ 负数 + log 点名）；未实现槽 ⇒ loud trap。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，`AGENTS.md` §12.4）。
# ★ 真实样本是**可选**的（`LIFT_D3DX_X_SAMPLE=<path>`；未设 ⇒ 用例自己 `LIFT_SKIP` 77）。
add_executable(lift-d3dx9-mesh tests/d3dx9_mesh.cpp)
target_link_libraries(lift-d3dx9-mesh PRIVATE amayui-runtime)
add_test(NAME d3dx9/mesh-hierarchy COMMAND lift-d3dx9-mesh)
set_tests_properties(d3dx9/mesh-hierarchy PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：fixed-function 流水线（状态机 / 变换 / 绑定生命周期 / 拒绝类合同）----
add_executable(lift-d3d9-pipeline tests/d3d9_pipeline.cpp)
target_link_libraries(lift-d3d9-pipeline PRIVATE amayui-runtime)
add_test(NAME d3d9-pipeline COMMAND lift-d3d9-pipeline)

# ---- 真 GPU 臂：保留的**像素断言**（纯色三角形 / 纹理采样 / 深度 / 混合 / 裁剪）----
# ★ 同上：顶层无条件注册 ⇒ pure 档；没有 GPU 设备 ⇒ SKIP 77（⛔ 不假绿）。
add_test(NAME d3d9-pipeline-gpu COMMAND lift-d3d9-pipeline --gpu)
set_tests_properties(d3d9-pipeline-gpu PROPERTIES
    ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)

# ---- pure：数学适配（行/列主序乘法顺序、LH 投影/视图、零向量归一化）----
add_executable(lift-math tests/math.cpp)
target_link_libraries(lift-math PRIVATE amayui-runtime)
add_test(NAME math COMMAND lift-math)

# =====================================================================================
# pure：x87 异常位的挂账必须**每线程一份**（`REQ-01M76ZHN9V2WNCYT1ACJDJ94CW`）
# ★ 判据（红了意味着什么，见 tests/fpu_thread.cpp 文件头）：两条宿主线程各 20000 轮，用
#   `std::barrier`（C++20）**逐轮强制交错** —— A 触发 ZE（1/0）、B 触发 IE（sqrt(-1)），各自
#   `x87TakeExceptionFlags()` 取到的标志里**只能有自己的那一位**（既不被对方偷走、也不串进来）；
#   另有单线程 sanity 钉住"两条臂各自真的置位"。
# ★ 变异：把 `src/runtime/fpu_bridge.cpp` 的 `thread_local std::uint8_t g_x87_flags`
#   删成普通全局（进程级共享）⇒ barrier ② 之后两家的位同时在场 ⇒
#   `tools/mutate-check.mjs` 的 `ctest:fpu-thread-flags` **每次必红**
#   （⛔ 不是"堆 2 万轮碰运气"：那有 ~10% 假绿）。
# ★ 顶层无条件注册 ⇒ **pure** 档（只调 `runtime/fpu_bridge.h`；不碰 guest / 游戏 / LFS）。
# ★ 只需 `amayui-runtime`：D49 后 x87 是 `double` 模型，vendored SoftFloat 已于
#   2026-11-27 整条删除（本用例守的是 `fpu_bridge.cpp` 自己的 `thread_local`，与那个库无关）。
# =====================================================================================
add_executable(lift-fpu-thread tests/fpu_thread.cpp)
target_link_libraries(lift-fpu-thread PRIVATE amayui-runtime)
add_test(NAME fpu-thread-flags COMMAND lift-fpu-thread)

# ---- pure：像素格式（掩码往返、16/32bpp load/store、颜色打包、min_filter 决策）----
add_executable(lift-pixel-format tests/pixel_format.cpp)
target_link_libraries(lift-pixel-format PRIVATE amayui-runtime)
add_test(NAME pixel-format COMMAND lift-pixel-format)

# =====================================================================================
# **AOT 窗口 profile**（`profile_begin` / `profile_end` 之间的分桶账；pure：纯算术夹具）
# ★ 判据见 tests/aot_window_profile.cpp 文件头：① 闭式 `wall = lift + boundary + shim +
#   partial + instrument + unaccounted`；② 采样只决定 `lift:boundary` 的**比值**，绝对量取自
#   精确包络（1/64 采样直接外推会把取时税放大 64×，实测 1.77 s vs 墙钟 1.62 s）；
#   ③ **作废看 `coverage`**（采样外推 / 包络，`∉ [0.5, 2]` ⇒ `suspect`）—— `unaccounted` 是
#   定义式残差、归一后恒 ~0，它照打但**不是**作废判据（3% 那道闸门仍在 `valid()` 里）；
#   ④ 没开窗 ⇒ 全 0、三档阈值只有一份。
# ★ 与上面那条 `profile-window` **不是一回事**：那是解释器 `WindowProfiler` 的分项（块缓存 /
#   迭代器 / 派发循环），AOT 一个都没有 ⇒ 这里重新定义桶（`interp → boundary`、无 `native`）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-aot-window-profile tests/aot_window_profile.cpp)
target_link_libraries(lift-aot-window-profile PRIVATE amayui-runtime)
add_test(NAME aot-window-profile COMMAND lift-aot-window-profile)

# =====================================================================================
# **AOT 窗口报告文本 + 状态位**（`formatWindowReportText` / `AotWindowProf::beginWindow` 的 pure 判据）
# ★ 判据见 tests/window_prof.cpp 文件头：① 文本与**旧 `endWindow()` printf 块**的金样逐字节相同
#   （= "抽函数不改 stdout"的机械证据）；② 段落闭合（wall/lift/.../verdict 每段都在）；
#   ③ Top-8 + `(rest)`；④ `sampled==0` / `coverage` 越界 ⇒ 文本含 `INVALID`；⑤ 总行数 ≤ 20；
#   ⑥ 重复 `beginWindow()` ⇒ false 且**不 reset**（⛔ 不静默重开）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）；不碰 GPU / 资产 / 真进程。
# =====================================================================================
add_executable(lift-aot-window-report tests/window_prof.cpp)
target_link_libraries(lift-aot-window-report PRIVATE amayui-runtime)
add_test(NAME aot-window-report-text COMMAND lift-aot-window-report)
add_test(NAME aot-window-state COMMAND lift-aot-window-report state)

# =====================================================================================
# **AOT 按帧 shim 分桶**（`--profile-slow-frames <ms>`；pure：纯算术夹具 + 名字表，不取时）
# ★ 判据见 tests/aot_frame_bucket.cpp 文件头：① 名字合并（同名 id 相加）+ 有界 top-N；
#   ② 阈值门（**只**存 ≥ 阈值的帧，且每帧的账不跨帧漏）；
#   ③ 上界（慢帧 ≤ 32、每帧名字 ≤ 8；超出只计数 ⇒ `frames_dropped`，⛔ 不静默）；
#   ④ 关档（阈值 0 / 没开）⇒ 一次不存、`on == false`。
# ★ 与 `aot-window-profile` **不是一回事**：那是窗口桶 + 闭式；这里是**单帧**的 shim 具名分桶
#   （wipe 剖面第二段卡的仪器缺口，见 docs/03-emulator/wipe-profile.md）。
# ★ 顶层无条件注册 ⇒ pure 档（判据 = 注册位置，AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-aot-frame-bucket tests/aot_frame_bucket.cpp)
target_link_libraries(lift-aot-frame-bucket PRIVATE amayui-runtime)
add_test(NAME aot-frame-bucket COMMAND lift-aot-frame-bucket)

# ---- pure：影片解码器（自造字节 + fake 帧源；不碰游戏 / LFS）----
# 判据见 tests/movie_decoder.cpp 文件头：坏输入不崩、时间推进单调/不重复、ended 只报一次、
# Frame 指针在下一次 decode 前稳定、seek/rewind 后重新起解。
add_executable(lift-movie-decoder tests/movie_decoder.cpp)
target_link_libraries(lift-movie-decoder PRIVATE amayui-runtime)
add_test(NAME movie-decoder COMMAND lift-movie-decoder)

# ---- pure：影片音频的同步机制（前导 / 迟到丢弃 / underrun / 音量 / 重采样）----
add_executable(lift-movie-audio tests/movie_audio.cpp)
target_link_libraries(lift-movie-audio PRIVATE amayui-runtime)
add_test(NAME movie-audio COMMAND lift-movie-audio)

# ---- MPEG-1 Layer I 解码（纯合成帧；`--assets` 臂读安装树里的 MVS125.MPG）----
# 判据见 tests/mpeg1_layer1.cpp 文件头：① 帧头解析（MPEG-1/Layer I/bitrate/samplerate/帧长）；
# ② MPEG-PS 的 0xC0 PES 抽取 + Layer I ES 拼接；③ 合成帧解码出 384×2 非零样本；
# ④ 坏帧/截断/不支持的层 ⇒ false（⛔ 不静默造声）；⑤ 真实 MVS125.MPG（ALF 里）⇒ 44100 Hz、
#    每帧 384、样本非零。缺安装树 ⇒ 测试自己 `LIFT_SKIP(77)`（⛔ 不假绿）。
add_executable(lift-mpeg1-layer1 tests/mpeg1_layer1.cpp)
target_link_libraries(lift-mpeg1-layer1 PRIVATE amayui-runtime)
add_test(NAME mpeg1-layer1 COMMAND lift-mpeg1-layer1)
# 真实资产的第二个注册（同一 exe 的 `--assets` 臂；先例 `gdi-font-fallback-assets`）。
add_test(NAME mpeg1-layer1-assets COMMAND lift-mpeg1-layer1 --assets "${LIFT_STRESS_GAME_DIR}")
set_tests_properties(mpeg1-layer1-assets PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：协议核心（假引擎 filter + 假帧源 + 假时钟；不碰游戏 / LFS）----
# 判据见 tests/dshow_graph.cpp 文件头：D1 接线（含 QI/NotifyAllocator）、媒体类型逐字段、
# 控制顺序（先 Pause 后 Run；渲染器保持 Paused）、泵的 33/66 ms 与自底向上、分配器忙不阻塞、
# 以及「会红」自检（坏接线 + 逐字段改坏都必红）。
add_executable(lift-dshow-graph tests/dshow_graph.cpp)
target_link_libraries(lift-dshow-graph PRIVATE amayui-runtime)
add_test(NAME dshow-graph COMMAND lift-dshow-graph)

# =====================================================================================
# 并发契约：**单令牌**（`src/runtime/guest_token.h`）
# ★ 判据（红了意味着什么，见 tests/guest_token.cpp 文件头）：两条宿主线程各 200000 次
#   guest 堆 alloc/free（真实 `GuestHeap` + 真实令牌）⇒ 不崩、`in_use == 0`、
#   `violations == 0`、`max-concurrent == 1`。
# ★ 把 `GuestToken::acquire/release` 短路成空操作 ⇒ 违规计数 / 并发持有者数当场红
#   （2026-11-08 实测，见任务记录的 mutation）。
# ★ 顶层无条件注册 ⇒ **pure** 档（不碰游戏 / LFS / SDL）。
# =====================================================================================
add_executable(lift-guest-token tests/guest_token.cpp)
target_link_libraries(lift-guest-token PRIVATE amayui-runtime)
add_test(NAME guest-token-stress COMMAND lift-guest-token)

# =====================================================================================
# `WindowManager` 的**主线程亲和性**（`REQ-01M76SXW0Y3R8QX1F94AB85M9H` 的 2026-11-12 裁决）
# ★ 这不是令牌：wm 按 M0 的口径是**主线程独占宿主对象**（⛔ 不进令牌容器清单）——
#   块边界的 harness tick 与 `GetMessageA` 的宿主事件泵都在合法让出令牌的窗口里写它。
# ★ 判据（红了意味着什么，见 tests/wm_token.cpp 文件头）：① 主线程正常用 ⇒ `offThread()==0`；
#   ② worker 线程调 `find` ⇒ `offThread()>=1` 且 first site 含 `window.find`（且返回值不变）；
#   ③ reset 之后两个不同入口 ⇒ `>=2`（站点粒度真的是 `window.<op>`）；④ 没有 owner 的实例
#   ⇒ 不计数（不制造假红）。
# ★ 顶层无条件注册 ⇒ **pure** 档（裸 `WindowManager` + `std::thread`；不碰游戏 / LFS / guest 内存）。
# ★ `tools/mutate-check.mjs` 的 `ctest:window-manager-token` 指向它（删掉 `find` 入口的
#   `checkMainThread("window.find")` ⇒ ② 当场红）。
# =====================================================================================
add_executable(lift-wm-token tests/wm_token.cpp)
target_link_libraries(lift-wm-token PRIVATE amayui-runtime)
add_test(NAME window-manager-token COMMAND lift-wm-token)

# =====================================================================================
# M2 · 派生 mip 链（`REQ-01M73G2724479XAVS176WBZ65Q`：缩小采样必须有 mip，否则走样）
# ★ 纯追加块：不改上面任何一行（并发编辑协议：另一个代理同时在改本文件）。
# ★ 判据见 tests/d3d9_mip.cpp 文件头：① 2×2→1×1 的 box filter 逐通道；② 奇数尺寸按覆盖范围；
#   ③ 链的级数/尺寸/行距/偏移/总字节；④ LOD 在 1:1 / 2:1 / 4:1 的级号（★ 1:1 必须 level 0）；
#   ⑤ 屏幕空间 UV 导数必须是**透视校正**的（w≠1 的三角形上与手算值一致、且不等于仿射梯度）。
# ★ 顶层无条件注册 ⇒ **pure** 档。`tools/mutate-check.mjs` 的 `ctest:d3d9-mip` 指向它
#   （把 LOD 恒取 0 ⇒ 第 ④ 条当场红）。
# =====================================================================================
add_executable(lift-d3d9-mip tests/d3d9_mip.cpp)
target_link_libraries(lift-d3d9-mip PRIVATE amayui-runtime)
add_test(NAME d3d9-mip COMMAND lift-d3d9-mip)

# =====================================================================================
# M2 · `d3dx9_43!D3DXLoadSurfaceFromSurface`（2D surface 拷贝；SC0000 首句的门）
# ★ 判据见 tests/d3dx9_load_surface.cpp 文件头：① 半开矩形 / 目标偏移 / NULL = 整幅；
#   ② 越界 / 负坐标 / 空矩形 / rect 指针不可读 ⇒ D3DERR_INVALIDCALL + 目标一字节不变（⛔ 不隐式裁剪）；
#   ③ 源/目标矩形尺寸不等 ⇒ 响亮停（只做 1:1）；④ colorKey != 0 ⇒ 响亮停；
#   ⑤ 格式：同 D3DFORMAT / 同序 32bpp ⇒ 恒等；RGBA↔BGRA ⇒ 只换 R/B；其它 ⇒ 拒绝。
# ★ 顶层无条件注册 ⇒ **pure** 档（自造 guest 字节 + 运行时建的真 surface，不碰游戏 / LFS）。
#   ⛔ 它曾是 `register_import_gaps.cpp` 里「M3 · 3D 不做」的一条；按微软文档是 2D blit ⇒ 真实现。
# =====================================================================================
add_executable(lift-d3dx9-load-surface tests/d3dx9_load_surface.cpp)
target_link_libraries(lift-d3dx9-load-surface PRIVATE amayui-runtime)
add_test(NAME d3dx9-load-surface COMMAND lift-d3dx9-load-surface)

# ---- pure：帧导出**每帧失败**不拖住 Present / 计数 / warn 只一次 / 成功路径照旧 ----
# ★ 判据见 tests/frame_dump_failure.cpp 头注释。裸 GuestMemory + SurfaceArena（⛔ 不碰游戏）。
# ★ 顶层无条件注册 ⇒ pure 档。
add_executable(lift-frame-dump-failure tests/frame_dump_failure.cpp)
target_link_libraries(lift-frame-dump-failure PRIVATE amayui-runtime)
add_test(NAME frame-dump-failure COMMAND lift-frame-dump-failure)
set_tests_properties(frame-dump-failure PROPERTIES SKIP_RETURN_CODE 77)

# ---- pure：Present 的**按需回读**（`[present-readback]` Phase A）----
# 判据见 tests/present_readback.cpp 头注释：needs 谓词的**接线**（sink / dump / frameStats / presenter / freeze）、
# dump 新鲜度（拒写旧帧 + `dumpFailures`）。逐帧整帧 hash 已删（2026-12-10）。
# ★ Mock GpuRaster + 真 D3D9 设备夹具（⛔ 不碰 SDL / GPU / 游戏）。
# ★ 顶层无条件注册 ⇒ pure 档（`AGENTS.md §12.4`）。
add_executable(lift-present-readback tests/present_readback.cpp)
target_link_libraries(lift-present-readback PRIVATE amayui-runtime)
add_test(NAME present-readback COMMAND lift-present-readback)

# =====================================================================================
# 2026-11-14：`interaction-script-e2e`（`tests/interaction_script_e2e.cpp`）已按测试模型删除
# （`REQ-01M7ATAB5A18W7XBCKFBEQS7HB`）—— 判据是"等一屏 → 点一下"这类**业务正确性**；
# ⛔ 不进测试。复现命令见 `docs/03-emulator/defects.md` BUG-16。
# =====================================================================================

# =====================================================================================
# Shape A 原型阶段 A（`.tmp/irshape/design-review.md` §6 的最小版）：
#   ① `lift-abi-probe`：**只钉 ABI**（sizeof / offsetof / 逐字段搬运 / lift_note_write → SMC），
#      ⛔ 不碰 clang / `.ll` ⇒ 没有 clang 的机器也照样绿（顶层无条件注册 = pure）。
#   ② `lift-ir-proto`：`tests/ir/lift_436D00.ll` 由 clang 编成 obj，与 runtime **链进同一个 exe**；
#      trampoline 按 resume EA 调它，冷路径把两个建表器**交给解释器**（混合模式），
#      再与解释器臂逐位差分；`--lifted-only` 子进程是"解释器不在执行路径上"的负控（exit 9）。
# ★ **缺 clang 的处置**（复审 §3.4）：`add_custom_command` 只放在 `if(LIFT_IR_CLANG)` 里，
#   否则改用 `tests/ir/lift_stub.cpp`（同名符号返回哨兵）⇒ configure / 链接**永不断**；
#   测试体自己 `LIFT_SKIP(77)`。⛔ `add_test` 在**最外层**（不嵌进任何 `if`）—— 档位 = pure。
# ★ 编译用 `clang` 驱动（不是 clang-cl）：`.ll` 输入只有 clang 认；obj 与 clang-cl 编的 TU
#   是同一份 LLVM / 同一套 COFF ABI，链接实测可行（`runtime-contract.md` §6.3）。
# ★ `-Wno-override-module`：clang 22 对"IR 没写 target triple、命令行给了 --target"会 warn；
#   这个 IR 是**目标无关**的（只做 i32 运算），triple 交给驱动。
# =====================================================================================
add_executable(lift-abi-probe tests/lift_abi_probe.cpp)
target_link_libraries(lift-abi-probe PRIVATE amayui-runtime)
add_test(NAME lift-abi-probe COMMAND lift-abi-probe)

find_program(LIFT_IR_CLANG NAMES clang clang.exe)
if(LIFT_IR_CLANG)
    set(LIFT_IR_OBJ "${CMAKE_CURRENT_BINARY_DIR}/lift_436D00.obj")
    set(LIFT_IR_TARGET_FLAGS "")
    if(WIN32)
        # 与预设 `windows-x64` 的 clang-cl 一致
        set(LIFT_IR_TARGET_FLAGS --target=x86_64-pc-windows-msvc)
    elseif(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        # ★ 测试辅助的 `.ll → .obj` 也是**直接调用 clang**（不走 CMake 的 compiler flags）：
        #   不带这个参数时产物是宿主机默认 minos（本机 26.0），与 12.0 的目标链接就会产生
        #   "was built for newer 'macOS' version (26.0)" 警告（只影响测试辅助，不影响发行二进制）。
        #   与上面的 `LIFT_AOT_TARGET_FLAGS` 同一口径（`CMakeLists.txt` 的 AOT 段）。
        set(LIFT_IR_TARGET_FLAGS "-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
    add_custom_command(OUTPUT "${LIFT_IR_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_IR_OBJ}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_436D00.ll"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_436D00.ll"
        COMMENT "lift-ir-proto: tests/ir/lift_436D00.ll -> .obj (clang -c -O2; no llc)")
    set(LIFT_IR_SRC "${LIFT_IR_OBJ}")
else()
    message(STATUS "lift-ir-proto: clang not found => link tests/ir/lift_stub.cpp (test body SKIPs 77)")
    set(LIFT_IR_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_stub.cpp")
endif()
add_executable(lift-ir-proto tests/lift_ir_proto.cpp ${LIFT_IR_SRC})
target_link_libraries(lift-ir-proto PRIVATE amayui-runtime)
if(LIFT_IR_CLANG)
    target_compile_definitions(lift-ir-proto PRIVATE LIFT_IR_CLANG=1)
endif()
target_compile_definitions(lift-ir-proto PRIVATE LIFT_IR_BUILD_TYPE="${CMAKE_BUILD_TYPE}")
# `getenv`（读 PROCESSOR_IDENTIFIER 打 CPU 读数）在 MSVC 口径里是 deprecated 警告，不是问题
target_compile_definitions(lift-ir-proto PRIVATE _CRT_SECURE_NO_WARNINGS)
add_test(NAME lift-ir-proto COMMAND lift-ir-proto $<TARGET_FILE:lift-ir-proto>)
set_tests_properties(lift-ir-proto PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# Shape A 原型阶段 B（`.tmp/irshape/impl-stage-b.md`）：**shim 的利用方式**
#   `lift-ir-shim`：`tests/ir/lift_4D4B40.ll` + `tests/ir/lift_436D00.ll` 两份 obj 与 runtime
#   链进**同一个** exe。载荷 `sub_4D4B40` 里 ③ 是 `call eax`（槽值 = 一条 lifted EA 0x436D00）、
#   ④ 是 `call ds:[0051D450]`（真 IAT 槽 → shim 桩）⇒ 两条分派路都被真 guest 代码走到。
#   探针把 `timeGetTime` 换成固定返回（⛔ 不用真虚拟时钟：那会让"比 [E+0xFC]"退化成比记账）。
# ★ 缺 clang 的处置与阶段 A 同一套（复审 §3.4）：`add_custom_command` 只放在 `if(LIFT_IR_CLANG)`
#   里；否则链 `tests/ir/lift_stub.cpp`（提供 436D00 替身），4D4B40 的替身由测试体内联提供
#   （`#ifndef LIFT_IR_CLANG`）⇒ configure / 链接**永不断**，测试体自己 `LIFT_SKIP(77)`。
# ⛔ `add_test` 在**最外层**（不嵌进任何 `if`）—— 档位 = pure。
# =====================================================================================
if(LIFT_IR_CLANG)
    set(LIFT_IR_SHIM_OBJ "${CMAKE_CURRENT_BINARY_DIR}/lift_4D4B40.obj")
    add_custom_command(OUTPUT "${LIFT_IR_SHIM_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_IR_SHIM_OBJ}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_4D4B40.ll"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_4D4B40.ll"
        COMMENT "lift-ir-shim: tests/ir/lift_4D4B40.ll -> .obj (clang -c -O2; no llc)")
    set(LIFT_IR_SHIM_SRC "${LIFT_IR_OBJ}" "${LIFT_IR_SHIM_OBJ}")
else()
    message(STATUS "lift-ir-shim: clang not found => link tests/ir/lift_stub.cpp + the in-test 4D4B40 stand-in (SKIP 77)")
    set(LIFT_IR_SHIM_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_stub.cpp")
endif()
add_executable(lift-ir-shim tests/lift_ir_shim.cpp ${LIFT_IR_SHIM_SRC})
target_link_libraries(lift-ir-shim PRIVATE amayui-runtime)
if(LIFT_IR_CLANG)
    target_compile_definitions(lift-ir-shim PRIVATE LIFT_IR_CLANG=1)
endif()
target_compile_definitions(lift-ir-shim PRIVATE LIFT_IR_BUILD_TYPE="${CMAKE_BUILD_TYPE}")
target_compile_definitions(lift-ir-shim PRIVATE _CRT_SECURE_NO_WARNINGS)
add_test(NAME lift-ir-shim COMMAND lift-ir-shim)
set_tests_properties(lift-ir-shim PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# Shape A / T1a：`emulator-lift-gen` 生成物的**语义等价**验证（只插入新 target / 新 add_test）
# ★ 判据分两层（父级要求分开报）：
#   ① 逐字节 vs `tests/ir/*.ll` —— 生成器是"内存形态"（状态留在 `%st`），手写 golden 是 SSA 形态
#      ⇒ 预期**不同**；不为了让 diff 消失去改 golden。
#   ② 语义等价 —— 用**同一份测试体**（`tests/lift_ir_proto.cpp` / `tests/lift_ir_shim.cpp`），
#      只把链接的 `.ll` 从手写 golden 换成生成物 ⇒ 既有 CTest 的逐位差分判据逐条不变。
# ★ 缺 clang / 缺执行源 ⇒ 链 `tests/ir/lift_stub.cpp`（与上面 `lift-ir-*` 同一套处置），
#   测试体自己 `LIFT_SKIP(77)`；⛔ `add_test` 仍在**最外层**（不嵌进任何 if）⇒ 档位 = pure。
# =====================================================================================
set(LIFT_GEN_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_golden.txt")
set(LIFT_GEN_AGE_EXE "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE")
set(LIFT_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    # ★ 夹具口径：这两个用例只测 `tests/ir/roots_golden.txt` 里那两个手写根 ⇒ 软根全关，
    #   回到"只按 --roots 展开"的旧口径。否则第三类（`.data` 指针表，PE 全局、不受 `--roots`
    #   约束）会把 golden_gen.ll 从 125 KB 涨到 ~162 MB、每次构建多编 ~2 分钟（G3 §11 的读数）；
    #   第五类（D26，可执行节的 dword）同理且更甚：它不受 `--roots` 约束，开着会把整个 `.text`
    #   的候选面都收成软根。⇒ 四个 `--no-close-*` 一个不能少。
    add_custom_command(OUTPUT "${LIFT_GEN_DIR}/golden_gen.ll"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_GEN_DIR}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_GEN_AGE_EXE}" --roots "${LIFT_GEN_ROOTS}"
                --out "${LIFT_GEN_DIR}/golden_gen.ll"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab --no-s7
        DEPENDS emulator-lift-gen "${LIFT_GEN_ROOTS}" "${LIFT_GEN_AGE_EXE}"
        COMMENT "lift-gen: roots + PE -> out/aot/golden_gen.ll (T1a; not committed)"
        VERBATIM)
    add_custom_command(OUTPUT "${LIFT_GEN_DIR}/golden_gen.obj"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_GEN_DIR}/golden_gen.obj" "${LIFT_GEN_DIR}/golden_gen.ll"
        DEPENDS "${LIFT_GEN_DIR}/golden_gen.ll"
        COMMENT "lift-gen: golden_gen.ll -> .obj (clang -c -O2; no llc)")
    set(LIFT_GEN_SRC "${LIFT_GEN_DIR}/golden_gen.obj")
    # ★ T1c：生成物在块边界发 `@lift_tick`（D2）⇒ lifted 臂与解释器**同一口径**记账；
    #   手写 golden（`tests/ir/lift_*.ll`）没有 tick ⇒ 两份测试体用这个宏区分"期望的 lifted 侧条数"。
    set(LIFT_GEN_DEFINE LIFT_IR_CLANG=1 LIFT_GEN_TICKS=1)
else()
    message(STATUS
        "lift-gen goldens: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => link tests/ir/lift_stub.cpp (test SKIPs 77)")
    set(LIFT_GEN_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_stub.cpp")
    set(LIFT_GEN_DEFINE "")
endif()
add_executable(lift-ir-gen-proto tests/lift_ir_proto.cpp ${LIFT_GEN_SRC})
target_link_libraries(lift-ir-gen-proto PRIVATE amayui-runtime)
target_compile_definitions(lift-ir-gen-proto PRIVATE ${LIFT_GEN_DEFINE})
# ★ 同一份测试体（`tests/lift_ir_proto.cpp`）在两条 target 下报**各自的**用例名：
#   这条定义让 `finish()` 打出 `lift-ir-gen-proto`（缺省 = `lift-ir-proto`）。
target_compile_definitions(lift-ir-gen-proto PRIVATE LIFT_IR_CASE_GEN=1)
target_compile_definitions(lift-ir-gen-proto PRIVATE LIFT_IR_BUILD_TYPE="${CMAKE_BUILD_TYPE}")
target_compile_definitions(lift-ir-gen-proto PRIVATE _CRT_SECURE_NO_WARNINGS)
add_test(NAME lift-ir-gen-proto COMMAND lift-ir-gen-proto $<TARGET_FILE:lift-ir-gen-proto>)
set_tests_properties(lift-ir-gen-proto PROPERTIES SKIP_RETURN_CODE 77)

add_executable(lift-ir-gen-shim tests/lift_ir_shim.cpp ${LIFT_GEN_SRC})
target_link_libraries(lift-ir-gen-shim PRIVATE amayui-runtime)
target_compile_definitions(lift-ir-gen-shim PRIVATE ${LIFT_GEN_DEFINE})
# ★ 同 `lift-ir-gen-proto`：共用源文件、用例名跟着 target 走（`lift-ir-gen-shim`）。
target_compile_definitions(lift-ir-gen-shim PRIVATE LIFT_IR_CASE_GEN=1)
target_compile_definitions(lift-ir-gen-shim PRIVATE LIFT_IR_BUILD_TYPE="${CMAKE_BUILD_TYPE}")
target_compile_definitions(lift-ir-gen-shim PRIVATE _CRT_SECURE_NO_WARNINGS)
add_test(NAME lift-ir-gen-shim COMMAND lift-ir-gen-shim)
set_tests_properties(lift-ir-gen-shim PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# M45-2 lifted fixture（P2b-0）：**生成物**的 `rep stosd` 之后，canonical 的 ECX/EDI/ESI
# 是否来自 `st_done_` 合并块的重载，而不是调用前的旧值。
#   · 合成 PE（`tools/make-rep-pe.mjs`）有两个 root：
#       `0x401000` = `mov eax,0AAh ; mov ecx,8 ; mov edi,402000h ; rep stosd ; ret`
#       （单 entry / 单 block / ret）；
#       `0x401100` = `ret` —— **只为**让 `--proto-dabi` 的列表 >1 ⇒ 进入 P2b closure 模式。
#     ⛔ 不要改回单 root：单 root 会走 P2a 检查，`rep string op` 被拒
#     （`lift_gen.cpp:4283` 的 `proto_dabi_closure = size > 1`；`lift_gen_emit.cpp` 的 rep 拒绝）。
#   · `lift-gen --proto-dabi 0x401000,0x401100` 生成 `@g_401000`（测试只调它）；
#     clang 编成 .obj；测试体直接调它（不是 `lift_proto_rep_bulk`）。
#   · 与 `proto_dabi` 的 M45-2（直接调 `lift_proto_rep_bulk`）互补：那条是 helper 级，这条是
#     **生成体**级（`st_done_` 9 槽重载）。
#   · 缺 clang / node 时链 `tests/ir/lift_rep_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` **之后**，
#   否则干净 configure 里 `LIFT_IR_CLANG` 未定义 ⇒ 退化成 stub/skip（2026-12-13 复审 B1）。
# =====================================================================================
find_program(NODE_EXECUTABLE node)
set(LIFT_REP_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_REP_PE "${LIFT_REP_DIR}/rep_stosd.exe")
set(LIFT_REP_LL "${LIFT_REP_DIR}/rep_stosd.ll")
set(LIFT_REP_OBJ "${LIFT_REP_DIR}/rep_stosd.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_REP_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_REP_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-rep-pe.mjs" "${LIFT_REP_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-rep-pe.mjs"
        COMMENT "lift-proto-rep-lifted: synthetic PE (rep stosd root @ 0x401000)")
    add_custom_command(OUTPUT "${LIFT_REP_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_REP_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_rep.txt"
                --out "${LIFT_REP_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_REP_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_rep.txt"
        COMMENT "lift-proto-rep-lifted: PE -> @g_401000 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_REP_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_REP_OBJ}" "${LIFT_REP_LL}"
        DEPENDS "${LIFT_REP_LL}"
        COMMENT "lift-proto-rep-lifted: @g_401000 -> .obj (clang -c -O2)")
    set(LIFT_REP_SRC "${LIFT_REP_OBJ}")
    set(LIFT_REP_DEFINE LIFT_REP_LIFTED=1)
else()
    message(STATUS "lift-proto-rep-lifted: missing clang/node => link tests/ir/lift_rep_stub.cpp (test SKIPs 77)")
    set(LIFT_REP_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_rep_stub.cpp")
    set(LIFT_REP_DEFINE "")
endif()
add_executable(lift-proto-rep-lifted tests/proto_rep_lifted.cpp ${LIFT_REP_SRC})
target_link_libraries(lift-proto-rep-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-rep-lifted PRIVATE ${LIFT_REP_DEFINE})
add_test(NAME proto-rep-lifted COMMAND lift-proto-rep-lifted)
set_tests_properties(proto-rep-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# U1 lifted fixture：**生成物**的 D 体 fs:0 读写（`%host → HostCtx.cpu → X86.fs_base`）。
#   · 合成 PE（`tools/make-fsgs-pe.mjs`）有两个 root：
#       `0x401000` = `mov eax, large fs:0 ; mov edx, eax ; mov eax, 11223344h ;
#                    mov large fs:0, eax ; ret`；
#       `0x401100` = `ret` —— **只为**让 `--proto-dabi` 的列表 >1 ⇒ 进入 P2b closure 模式。
#   · `lift-gen --proto-dabi 0x401000,0x401100` 生成 `@g_401000`；clang 编成 .obj；测试体
#     直接调它，并把 `HostCtx.state.s.fs_base` 设为另一个**已提交**地址、`X86.fs_base` 设为
#     正确地址 ⇒ 读必须来自 live X86.fs_base、写只落在正确地址（补 boot-240 不能证明语义的缺口）。
#   · 缺 clang / node 时链 `tests/ir/lift_fsgs_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 rep 夹具同一前提）。
# =====================================================================================
set(LIFT_FSGS_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_FSGS_PE "${LIFT_FSGS_DIR}/fsgs_dabi.exe")
set(LIFT_FSGS_LL "${LIFT_FSGS_DIR}/fsgs_dabi.ll")
set(LIFT_FSGS_OBJ "${LIFT_FSGS_DIR}/fsgs_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_FSGS_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_FSGS_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-fsgs-pe.mjs" "${LIFT_FSGS_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-fsgs-pe.mjs"
        COMMENT "lift-proto-fsgs-lifted: synthetic PE (fs:0 read/write root @ 0x401000)")
    add_custom_command(OUTPUT "${LIFT_FSGS_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_FSGS_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_fsgs.txt"
                --out "${LIFT_FSGS_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_FSGS_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_fsgs.txt"
        COMMENT "lift-proto-fsgs-lifted: PE -> @g_401000 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_FSGS_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_FSGS_OBJ}" "${LIFT_FSGS_LL}"
        DEPENDS "${LIFT_FSGS_LL}"
        COMMENT "lift-proto-fsgs-lifted: @g_401000 -> .obj (clang -c -O2)")
    set(LIFT_FSGS_SRC "${LIFT_FSGS_OBJ}")
    set(LIFT_FSGS_DEFINE LIFT_FSGS_LIFTED=1)
else()
    message(STATUS "lift-proto-fsgs-lifted: missing clang/node => link tests/ir/lift_fsgs_stub.cpp (test SKIPs 77)")
    set(LIFT_FSGS_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_fsgs_stub.cpp")
    set(LIFT_FSGS_DEFINE "")
endif()
add_executable(lift-proto-fsgs-lifted tests/proto_fsgs_lifted.cpp ${LIFT_FSGS_SRC})
target_link_libraries(lift-proto-fsgs-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-fsgs-lifted PRIVATE ${LIFT_FSGS_DEFINE})
add_test(NAME proto-fsgs-lifted COMMAND lift-proto-fsgs-lifted)
set_tests_properties(proto-fsgs-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-x87 lifted fixture：**生成物**的 D 体 x87（inline root + helper root）。
#   · 合成 PE（`tools/make-x87-pe.mjs`）有四个 root：
#       `0x401000` = `fld dword [0x403000] ; faddp st(1), st(0) ; fstp dword [0x403004] ;
#                    fnstsw ax ; ret`（inline x87）；
#       `0x401100` = `fsin ; ret`（helper 族 ⇒ `@lift_x87_sem(ptr %cpu, i32)`）。
#   · `0x401200` = `fld dword [..] ; test ecx, ecx ; jnz 0x401200 ; fstp dword [..] ; ret`
#     （循环 + x87 push；自环的 IR 出口落在 `x87p_cont_*`，守 proto-phi 的延迟 label）。
#   · `0x401300` = `test eax, eax ; jz 0x401340 ; movlpd xmm0,[esp+4] ; jmp 0x401340 ; ret`
#     （`movlpd` = `Op::Other` ⇒ emitStop 早退；声明的 jmp 边是幽灵，守 SSA preds_ 与发射器一致）。
#   · `lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 生成四个 `@g_*`；测试体
#     把 `HostCtx.state.f` 设成陈旧哨兵、把活值放进 `cpu.fpu` ⇒ inline 的 `fstp` 结果 /
#     `fnstsw ax` 写回 / helper 的 `fsin` 结果都必须来自活 `X86.fpu`（补 boot-240 不能
#     证明语义的缺口）。
#   · 缺 clang / node 时链 `tests/ir/lift_x87_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs 夹具同一前提）。
# =====================================================================================
set(LIFT_X87_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_X87_PE "${LIFT_X87_DIR}/x87_dabi.exe")
set(LIFT_X87_LL "${LIFT_X87_DIR}/x87_dabi.ll")
set(LIFT_X87_OBJ "${LIFT_X87_DIR}/x87_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_X87_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_X87_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-x87-pe.mjs" "${LIFT_X87_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-x87-pe.mjs"
        COMMENT "lift-proto-x87-lifted: synthetic PE (inline x87 @ 0x401000 + fsin @ 0x401100)")
    add_custom_command(OUTPUT "${LIFT_X87_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_X87_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_x87.txt"
                --out "${LIFT_X87_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_X87_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_x87.txt"
        COMMENT "lift-proto-x87-lifted: PE -> @g_401000/@g_401100 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_X87_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_X87_OBJ}" "${LIFT_X87_LL}"
        DEPENDS "${LIFT_X87_LL}"
        COMMENT "lift-proto-x87-lifted: @g_401000/@g_401100 -> .obj (clang -c -O2)")
    set(LIFT_X87_SRC "${LIFT_X87_OBJ}")
    set(LIFT_X87_DEFINE LIFT_X87_LIFTED=1)
else()
    message(STATUS "lift-proto-x87-lifted: missing clang/node => link tests/ir/lift_x87_stub.cpp (test SKIPs 77)")
    set(LIFT_X87_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_x87_stub.cpp")
    set(LIFT_X87_DEFINE "")
endif()
add_executable(lift-proto-x87-lifted tests/proto_x87_lifted.cpp ${LIFT_X87_SRC})
target_link_libraries(lift-proto-x87-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-x87-lifted PRIVATE ${LIFT_X87_DEFINE})
add_test(NAME proto-x87-lifted COMMAND lift-proto-x87-lifted)
set_tests_properties(proto-x87-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-1 lifted fixture：**生成物**的 D 体状态访问（segment 读/写 + packed XMM/MMX）。
#   · 合成 PE（`tools/make-c2-state-pe.mjs`）有四个 root：
#       `0x401000` = `mov word ptr [0x00403000], ss ; ret`（段寄存器写）；
#       `0x401100` = `mov ax, fs ; ret`（段寄存器读）；
#       `0x401200` = `movd eax, xmm0 ; movd xmm1, eax ; ret`（packed：XMM）；
#       `0x401300` = `movd eax, mm0 ; movd mm1, eax ; ret`（packed：MMX）。
#   · `lift-gen --proto-dabi 0x401000,0x401100,0x401200,0x401300` 生成四个 `@g_*`；测试体把
#     `HostCtx.state.s / .x / .f` 设成陈旧哨兵、把活值放进 `X86.seg / .xmm / .fpu` ⇒ 段读/写与
#     packed 读写都必须来自活 `X86`（补 boot-240 不能证明语义的缺口）。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_state_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_STATE_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_STATE_PE "${LIFT_C2_STATE_DIR}/c2_state_dabi.exe")
set(LIFT_C2_STATE_LL "${LIFT_C2_STATE_DIR}/c2_state_dabi.ll")
set(LIFT_C2_STATE_OBJ "${LIFT_C2_STATE_DIR}/c2_state_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_STATE_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_STATE_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-state-pe.mjs" "${LIFT_C2_STATE_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-state-pe.mjs"
        COMMENT "lift-proto-c2-state-lifted: synthetic PE (segment read/write + packed roots)")
    add_custom_command(OUTPUT "${LIFT_C2_STATE_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_STATE_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_state.txt"
                --out "${LIFT_C2_STATE_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_STATE_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_state.txt"
        COMMENT "lift-proto-c2-state-lifted: PE -> @g_401000/@g_401100/@g_401200/@g_401300 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_STATE_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_STATE_OBJ}" "${LIFT_C2_STATE_LL}"
        DEPENDS "${LIFT_C2_STATE_LL}"
        COMMENT "lift-proto-c2-state-lifted: @g_401000/@g_401100/@g_401200/@g_401300 -> .obj (clang -c -O2)")
    set(LIFT_C2_STATE_SRC "${LIFT_C2_STATE_OBJ}")
    set(LIFT_C2_STATE_DEFINE LIFT_C2_STATE_LIFTED=1)
else()
    message(STATUS "lift-proto-c2-state-lifted: missing clang/node => link tests/ir/lift_c2_state_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_STATE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_state_stub.cpp")
    set(LIFT_C2_STATE_DEFINE "")
endif()
add_executable(lift-proto-c2-state-lifted tests/proto_c2_state_lifted.cpp ${LIFT_C2_STATE_SRC})
target_link_libraries(lift-proto-c2-state-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-state-lifted PRIVATE ${LIFT_C2_STATE_DEFINE})
add_test(NAME proto-c2-state-lifted COMMAND lift-proto-c2-state-lifted)
set_tests_properties(proto-c2-state-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-2 lifted fixture：**生成物**的 D 体 mid-block canonical（cmpxchg + mem-dest shift/shld + scas/cmps）。
#   · 合成 PE（`tools/make-c2-midblock-pe.mjs`）的 13 个 D root：
#       `0x401000` = 非 lock `cmpxchg [mem], edx`（phi + invalidate + 下一块读 EBP）；
#       `0x401100` = 8 位非 lock `cmpxchg byte [mem], dl`（低字节/高位保留 + flags）；
#       `0x401200` = `shl [mem], cl`（mem-dest shift + 寄存器计数）；
#       `0x401300` = `shld/shrd [mem], edx, cl`（mem-dest + 寄存器计数，src≠count，连续两个 invalidate 站点）；
#       `0x401400` = `repne scasb`（`_strrchr` 形状：多元素 ECX/EDI 更新 + 下一块读 EBP；flags 活到出口）；
#       `0x401600` = `repne cmpsb`（cmps 侧；flags 活到出口）；
#       `0x401700` = `mov ebp,0x44332211 ; repne scasb ; mov edx,ebp ; ret`
#         （同块写 EBP → scas invalidate → 立刻读 EBP；旧 D 体的 closure register value lost 红面）；
#       `0x401800` = `repe scasb`（F3 repe 识别；多元素）；`0x401900` = `repe cmpsb`（F3 repe 识别；多元素）；
#       `0x401A00` = `cmp eax,eax ; repne scasb ; setnz al ; ret`（scas 后 flags 仍活）；
#       `0x401B00` = `cmp eax,eax ; repe cmpsb ; setnz dl ; ret`（cmps 后 flags 仍活）；
#       `0x401C00` = `shld/shrd [mem], edx, 4`（imm-count 形态）；`0x401D00` = `test eax,eax ; shld [mem], edx, 0`
#         （imm-count 0 早退且 flags 仍活）。
#     PE 里另有 `0x401500` = `lock cmpxchg [mem], edx`：只在 `tests/ir/roots_c2_midblock_probe.txt`
#     里；**不**进夹具 roots 文件与 `--proto-dabi` 列表（C2-4 起 closure atomic 已放行，单根
#     `!closure` 仍被 atomic 门拒；lock cmpxchg 的 D 化由 `proto-c2-atomic-lifted` 覆盖）。
#   · `--proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401600,0x401700,0x401800,0x401900,0x401A00,0x401B00,0x401C00,0x401D00`（root 数 > 1 ⇒ P2b closure）
#     生成 13 个 `@g_*`；测试体把入口 EBP 设成与当前/前驱值不同的哨兵，断言 invalidate 后的下一块 /
#     出口读到的都是**当前 SSA/前驱值**（P0-1 的静默入口值反证）。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_midblock_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-state 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_MIDBLOCK_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_MIDBLOCK_PE "${LIFT_C2_MIDBLOCK_DIR}/c2_midblock_dabi.exe")
set(LIFT_C2_MIDBLOCK_LL "${LIFT_C2_MIDBLOCK_DIR}/c2_midblock_dabi.ll")
set(LIFT_C2_MIDBLOCK_OBJ "${LIFT_C2_MIDBLOCK_DIR}/c2_midblock_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_MIDBLOCK_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_MIDBLOCK_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-midblock-pe.mjs" "${LIFT_C2_MIDBLOCK_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-midblock-pe.mjs"
        COMMENT "lift-proto-c2-midblock-lifted: synthetic PE (cmpxchg + shift/shld + scas/cmps roots)")
    add_custom_command(OUTPUT "${LIFT_C2_MIDBLOCK_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_MIDBLOCK_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_midblock.txt"
                --out "${LIFT_C2_MIDBLOCK_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401600,0x401700,0x401800,0x401900,0x401A00,0x401B00,0x401C00,0x401D00
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_MIDBLOCK_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_midblock.txt"
        COMMENT "lift-proto-c2-midblock-lifted: PE -> @g_401000..@g_401D00 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_MIDBLOCK_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_MIDBLOCK_OBJ}" "${LIFT_C2_MIDBLOCK_LL}"
        DEPENDS "${LIFT_C2_MIDBLOCK_LL}"
        COMMENT "lift-proto-c2-midblock-lifted: @g_401000..@g_401D00 -> .obj (clang -c -O2)")
    set(LIFT_C2_MIDBLOCK_SRC "${LIFT_C2_MIDBLOCK_OBJ}")
    set(LIFT_C2_MIDBLOCK_DEFINE LIFT_C2_MIDBLOCK_LIFTED=1)
else()
    message(STATUS "lift-proto-c2-midblock-lifted: missing clang/node => link tests/ir/lift_c2_midblock_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_MIDBLOCK_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_midblock_stub.cpp")
    set(LIFT_C2_MIDBLOCK_DEFINE "")
endif()
add_executable(lift-proto-c2-midblock-lifted tests/proto_c2_midblock_lifted.cpp ${LIFT_C2_MIDBLOCK_SRC})
target_link_libraries(lift-proto-c2-midblock-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-midblock-lifted PRIVATE ${LIFT_C2_MIDBLOCK_DEFINE})
add_test(NAME proto-c2-midblock-lifted COMMAND lift-proto-c2-midblock-lifted)
set_tests_properties(proto-c2-midblock-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-6 lifted fixture：**生成物**的 D→D call live-in（canonical 触碰之后的 9 槽当前值）。
#   · 合成 PE（`tools/make-c2-dcall-pe.mjs`）的三个 D root：
#       `0x401000` = A1：`mov ebp,0x11223344 ; rep movsd ; call 0x401100 ; ret`
#         （同块 `rep movsd` 触碰 canonical：`syncBeforeHostCall` 9 槽写 + `st_done` 9 槽 reload；
#          旧生成器在此站点命中 `D-D site in bb_401000 touches canonical before the call`）；
#       `0x401100` = B：`mov eax,[esp] ; mov ebx,esi ; mov edx,edi ; mov edi,ebp ; ret`
#         （被调 D root：读 A 的 call 压入的返回地址；把收到的 ESI/EDI/EBP 写进可观察输出槽）；
#       `0x401200` = A2：`mov ebp,0x55667788 ; shl dword ptr [0x403300],cl ; call 0x401100 ; ret`
#         （同块 C2-2 invalidate 形态之后再 call：EBP 当前值 + shl 后的 EFLAGS 必须传到 B）。
#   · `--proto-dabi 0x401000,0x401100,0x401200`（root 数 > 1 ⇒ P2b closure）生成三个 `@g_*`；
#     测试体断言 B 收到的 9 槽 live-in 是 A 触碰 canonical 之后的**当前值**（不是入口哨兵）、
#     call 返回地址压栈 / B 的 ret / A/B status/ESP/EIP 正确（P0-1 的静默入口值反证）。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_dcall_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-state / c2-midblock 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_DCALL_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_DCALL_PE "${LIFT_C2_DCALL_DIR}/c2_dcall_dabi.exe")
set(LIFT_C2_DCALL_LL "${LIFT_C2_DCALL_DIR}/c2_dcall_dabi.ll")
set(LIFT_C2_DCALL_OBJ "${LIFT_C2_DCALL_DIR}/c2_dcall_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_DCALL_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_DCALL_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-dcall-pe.mjs" "${LIFT_C2_DCALL_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-dcall-pe.mjs"
        COMMENT "lift-proto-c2-dcall-lifted: synthetic PE (rep movsd + shl invalidate then call a D root)")
    add_custom_command(OUTPUT "${LIFT_C2_DCALL_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_DCALL_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_dcall.txt"
                --out "${LIFT_C2_DCALL_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_DCALL_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_dcall.txt"
        COMMENT "lift-proto-c2-dcall-lifted: PE -> @g_401000/@g_401100/@g_401200 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_DCALL_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_DCALL_OBJ}" "${LIFT_C2_DCALL_LL}"
        DEPENDS "${LIFT_C2_DCALL_LL}"
        COMMENT "lift-proto-c2-dcall-lifted: @g_401000/@g_401100/@g_401200 -> .obj (clang -c -O2)")
    set(LIFT_C2_DCALL_SRC "${LIFT_C2_DCALL_OBJ}")
    set(LIFT_C2_DCALL_DEFINE LIFT_C2_DCALL_LIFTED=1)
else()
    message(STATUS "lift-proto-c2-dcall-lifted: missing clang/node => link tests/ir/lift_c2_dcall_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_DCALL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_dcall_stub.cpp")
    set(LIFT_C2_DCALL_DEFINE "")
endif()
add_executable(lift-proto-c2-dcall-lifted tests/proto_c2_dcall_lifted.cpp ${LIFT_C2_DCALL_SRC})
target_link_libraries(lift-proto-c2-dcall-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-dcall-lifted PRIVATE ${LIFT_C2_DCALL_DEFINE})
add_test(NAME proto-c2-dcall-lifted COMMAND lift-proto-c2-dcall-lifted)
set_tests_properties(proto-c2-dcall-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-3 lifted fixture：**生成物**的 D halt 出口（div/idiv #DE 内联冷块）+ div/idiv D 化。
#   · 合成 PE（`tools/make-c2-halt-pe.mjs`）的 6 个 D root：
#       `0x401000` = 正常 div32（商 14 / 余 2；div 后同块还有 `mov edi,ebp` / `mov ebx,eax`）；
#       `0x401100` = 正常 idiv32（-100 / 7 ⇒ 商 -14 / 余 -2；cdq 写 EDX；idiv 后同块继续）；
#       `0x401200` = 除零 #DE（EA=0x401215，kind=5）；`0x401300` = div 商溢出（EA=0x40131B，kind=6）；
#       `0x401400` = idiv MIN/-1（EA=0x401418，kind=7）；`0x401500` = idiv 商溢出（EA=0x401518，kind=7）。
#   · `--proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401500`（root 数 > 1 ⇒ P2b closure）
#     生成 6 个 `@g_*`；#DE 冷块走 `@lift_proto_stop(ptr %host, ea, kind)` + status 1，而非 U 的
#     `@lift_stop(ptr %cpu)` / `ret i32 -2`。夹具同时检查生成的 D 体 IR 形状（编译期路径
#     `LIFT_C2_HALT_LL`）与运行期语义。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_halt_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-state / c2-midblock / c2-dcall 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_HALT_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_HALT_PE "${LIFT_C2_HALT_DIR}/c2_halt_dabi.exe")
set(LIFT_C2_HALT_LL "${LIFT_C2_HALT_DIR}/c2_halt_dabi.ll")
set(LIFT_C2_HALT_OBJ "${LIFT_C2_HALT_DIR}/c2_halt_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_HALT_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_HALT_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-halt-pe.mjs" "${LIFT_C2_HALT_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-halt-pe.mjs"
        COMMENT "lift-proto-c2-halt-lifted: synthetic PE (div/idiv normal + #DE roots)")
    add_custom_command(OUTPUT "${LIFT_C2_HALT_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_HALT_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_halt.txt"
                --out "${LIFT_C2_HALT_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401500
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_HALT_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_halt.txt"
        COMMENT "lift-proto-c2-halt-lifted: PE -> @g_401000..@g_401500 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_HALT_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_HALT_OBJ}" "${LIFT_C2_HALT_LL}"
        DEPENDS "${LIFT_C2_HALT_LL}"
        COMMENT "lift-proto-c2-halt-lifted: @g_401000..@g_401500 -> .obj (clang -c -O2)")
    set(LIFT_C2_HALT_SRC "${LIFT_C2_HALT_OBJ}")
    set(LIFT_C2_HALT_DEFINE LIFT_C2_HALT_LIFTED=1 LIFT_C2_HALT_LL="${LIFT_C2_HALT_LL}")
else()
    message(STATUS "lift-proto-c2-halt-lifted: missing clang/node => link tests/ir/lift_c2_halt_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_HALT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_halt_stub.cpp")
    set(LIFT_C2_HALT_DEFINE "")
endif()
add_executable(lift-proto-c2-halt-lifted tests/proto_c2_halt_lifted.cpp ${LIFT_C2_HALT_SRC})
target_link_libraries(lift-proto-c2-halt-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-halt-lifted PRIVATE ${LIFT_C2_HALT_DEFINE})
add_test(NAME proto-c2-halt-lifted COMMAND lift-proto-c2-halt-lifted)
set_tests_properties(proto-c2-halt-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-4 lifted fixture：**生成物**的 atomic RMW D 化（gate closure-only + RMW 前 D halt）。
#   · 合成 PE（`tools/make-c2-atomic-pe.mjs`）的 4 个 D root：
#       `0x401000` = `lock xadd [0x00403000], esi`（EA=0x40100F）；
#       `0x401100` = `xchg [0x00403004], esi`（EA=0x40110F，隐式 lock）；
#       `0x401200` = `lock cmpxchg [0x00403008], esi`（EA=0x40120F，等/不等两臂）；
#       `0x401300` = `cmp ecx,ecx ; lock or [0x0040300C], esi`（EA=0x401311；gate 前 lazy flags）。
#     每个 root 在原子指令后还有 `mov edi,ebp` / `mov ebx,esi` / `ret`。
#   · `--proto-dabi 0x401000,0x401100,0x401200,0x401300`（root 数 > 1 ⇒ P2b closure）
#     生成 4 个 `@g_*`；D 体的 gate 读 `HostCtx.cpu` 的 `guest_thread_is_main`/`audio_feeder`，
#     非 main/非 feeder 在 RMW 之前走 inline `@lift_proto_stop(ptr %host, i32 EA, i32 9)`
#     （`kLiftStopAtomic`；不提交 `fault_commit`）；main / feeder 放行并继续既有 RMW。
#     夹具同时检查生成的 D 体 IR 形状（编译期路径 `LIFT_C2_ATOMIC_LL`）与运行期语义
#     （RMW 前无副作用、当前 9 槽/EFLAGS、原子后 guest 指令继续/未执行、fault_state_store 不增）。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_atomic_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-state / c2-midblock / c2-dcall /
#   c2-halt 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_ATOMIC_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_ATOMIC_PE "${LIFT_C2_ATOMIC_DIR}/c2_atomic_dabi.exe")
set(LIFT_C2_ATOMIC_LL "${LIFT_C2_ATOMIC_DIR}/c2_atomic_dabi.ll")
set(LIFT_C2_ATOMIC_OBJ "${LIFT_C2_ATOMIC_DIR}/c2_atomic_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_ATOMIC_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_ATOMIC_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-atomic-pe.mjs" "${LIFT_C2_ATOMIC_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-atomic-pe.mjs"
        COMMENT "lift-proto-c2-atomic-lifted: synthetic PE (lock xadd/xchg/lock cmpxchg/lock or roots)")
    add_custom_command(OUTPUT "${LIFT_C2_ATOMIC_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_ATOMIC_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_atomic.txt"
                --out "${LIFT_C2_ATOMIC_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_ATOMIC_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_atomic.txt"
        COMMENT "lift-proto-c2-atomic-lifted: PE -> @g_401000..@g_401300 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_ATOMIC_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_ATOMIC_OBJ}" "${LIFT_C2_ATOMIC_LL}"
        DEPENDS "${LIFT_C2_ATOMIC_LL}"
        COMMENT "lift-proto-c2-atomic-lifted: @g_401000..@g_401300 -> .obj (clang -c -O2)")
    set(LIFT_C2_ATOMIC_SRC "${LIFT_C2_ATOMIC_OBJ}")
    set(LIFT_C2_ATOMIC_DEFINE LIFT_C2_ATOMIC_LIFTED=1 LIFT_C2_ATOMIC_LL="${LIFT_C2_ATOMIC_LL}")
else()
    message(STATUS "lift-proto-c2-atomic-lifted: missing clang/node => link tests/ir/lift_c2_atomic_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_ATOMIC_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_atomic_stub.cpp")
    set(LIFT_C2_ATOMIC_DEFINE "")
endif()
add_executable(lift-proto-c2-atomic-lifted tests/proto_c2_atomic_lifted.cpp ${LIFT_C2_ATOMIC_SRC})
target_link_libraries(lift-proto-c2-atomic-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-atomic-lifted PRIVATE ${LIFT_C2_ATOMIC_DEFINE})
add_test(NAME proto-c2-atomic-lifted COMMAND lift-proto-c2-atomic-lifted)
set_tests_properties(proto-c2-atomic-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-5 lifted fixture：**生成物**的 SSE D 化（gate closure-only + 对齐失败 D halt + XMM 走活 X86）。
#   · 合成 PE（`tools/make-c2-sse-pe.mjs`）的 5 个 D root：
#       `0x401000` = `movaps xmm0,[0x403000]`（对齐 m128 源；EA=0x401005）；
#       `0x401100` = `cmp ecx,ecx ; movdqa [0x403010],xmm1`（对齐 m128 目的；EA=0x401107）；
#       `0x401200` = `cmp ecx,ecx ; movdqa xmm0,[0x403004]`（**未对齐**源；EA=0x40120C）；
#       `0x401300` = `cmp ecx,ecx ; movaps [0x403024],xmm1`（**未对齐**目的；EA=0x401307）；
#       `0x401400` = `movsd xmm2,[0x403034]`（非对齐分支，无 16B 对齐门；EA=0x401405）。
#     每个 root 在 SSE 后还有 `mov edi,ebp` / `ret`（抓 `trapped_` 误置导致后续静默跳过）。
#   · `--proto-dabi 0x401000,...,0x401400`（root 数 > 1 ⇒ P2b closure）
#     D 的 XMM 读写走 `cpuGep`（活 `X86.xmm`）；`movdqa/movaps + mem` 的失败臂走 inline
#     `emitProtoHaltExit(..., kLiftStopSseAlign)`（真 fault ⇒ `fault_commit`）；成功臂按 C2-2
#     spill → invalidate → reload。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_sse_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-state / c2-midblock / c2-dcall /
#   c2-halt / c2-atomic 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_SSE_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_SSE_PE "${LIFT_C2_SSE_DIR}/c2_sse_dabi.exe")
set(LIFT_C2_SSE_LL "${LIFT_C2_SSE_DIR}/c2_sse_dabi.ll")
set(LIFT_C2_SSE_OBJ "${LIFT_C2_SSE_DIR}/c2_sse_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_SSE_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_SSE_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-sse-pe.mjs" "${LIFT_C2_SSE_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-sse-pe.mjs"
        COMMENT "lift-proto-c2-sse-lifted: synthetic PE (movaps/movdqa aligned + misaligned + movsd roots)")
    add_custom_command(OUTPUT "${LIFT_C2_SSE_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_SSE_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_sse.txt"
                --out "${LIFT_C2_SSE_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_SSE_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_sse.txt"
        COMMENT "lift-proto-c2-sse-lifted: PE -> @g_401000..@g_401400 (--proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_SSE_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_SSE_OBJ}" "${LIFT_C2_SSE_LL}"
        DEPENDS "${LIFT_C2_SSE_LL}"
        COMMENT "lift-proto-c2-sse-lifted: @g_401000..@g_401400 -> .obj (clang -c -O2)")
    set(LIFT_C2_SSE_SRC "${LIFT_C2_SSE_OBJ}")
    set(LIFT_C2_SSE_DEFINE LIFT_C2_SSE_LIFTED=1 LIFT_C2_SSE_LL="${LIFT_C2_SSE_LL}")
else()
    message(STATUS "lift-proto-c2-sse-lifted: missing clang/node => link tests/ir/lift_c2_sse_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_SSE_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_sse_stub.cpp")
    set(LIFT_C2_SSE_DEFINE "")
endif()
add_executable(lift-proto-c2-sse-lifted tests/proto_c2_sse_lifted.cpp ${LIFT_C2_SSE_SRC})
target_link_libraries(lift-proto-c2-sse-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-sse-lifted PRIVATE ${LIFT_C2_SSE_DEFINE})
add_test(NAME proto-c2-sse-lifted COMMAND lift-proto-c2-sse-lifted)
set_tests_properties(proto-c2-sse-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-7 lifted fixture：**生成物**的 intrinsic `_memcpy` D 根入口（closure）。
#   · 合成 PE（`tools/make-c2-intrinsic-pe.mjs`）+ **专属** intrinsics 表
#     （`tests/ir/intrinsics_c2_intrinsic.txt`，`pe-sha256` 匹配合成 PE；`ea 0x00401000` 是已发射
#     单元根）。3 个 root（`--proto-dabi` 列表 >1 ⇒ P2b closure）：
#       `0x401000` = intrinsic 单元根（真实 guest 体 `xor eax,eax ; ret`，fresh entry 走
#                   `entry_pdabi` → `lintr_entry_401000` → memmove → storeReg EAX/ESP →
#                   `dabiCommitAndReturn(resume)`；guest 根块 `bb_401000` 仍照发）；
#       `0x401100` / `0x401200` = 普通 root（只为凑 closure）。
#   · 运行期覆盖：memmove 正常 / 重叠（dst > src）/ 返回地址被 dst 改写（memmove 之后才读 `[esp]`）；
#     EAX=dst、ESP+=4、resume、EFLAGS/其它槽当前、status。
#   · 缺 clang / node 时链 `tests/ir/lift_c2_intrinsic_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / c2-* 夹具同一前提）。
# =====================================================================================
set(LIFT_C2_INTRINSIC_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_C2_INTRINSIC_PE "${LIFT_C2_INTRINSIC_DIR}/c2_intrinsic_dabi.exe")
set(LIFT_C2_INTRINSIC_LL "${LIFT_C2_INTRINSIC_DIR}/c2_intrinsic_dabi.ll")
set(LIFT_C2_INTRINSIC_OBJ "${LIFT_C2_INTRINSIC_DIR}/c2_intrinsic_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_C2_INTRINSIC_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_C2_INTRINSIC_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-c2-intrinsic-pe.mjs" "${LIFT_C2_INTRINSIC_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-c2-intrinsic-pe.mjs"
        COMMENT "lift-proto-c2-intrinsic-lifted: synthetic PE (intrinsic _memcpy root + 2 closure roots)")
    add_custom_command(OUTPUT "${LIFT_C2_INTRINSIC_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_C2_INTRINSIC_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_intrinsic.txt"
                --out "${LIFT_C2_INTRINSIC_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --intrinsics "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/intrinsics_c2_intrinsic.txt"
                --proto-dabi 0x401000,0x401100,0x401200
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_C2_INTRINSIC_PE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_c2_intrinsic.txt"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/intrinsics_c2_intrinsic.txt"
        COMMENT "lift-proto-c2-intrinsic-lifted: PE -> @g_401000 (D intrinsic root, --proto-dabi, P2b closure)")
    add_custom_command(OUTPUT "${LIFT_C2_INTRINSIC_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_C2_INTRINSIC_OBJ}" "${LIFT_C2_INTRINSIC_LL}"
        DEPENDS "${LIFT_C2_INTRINSIC_LL}"
        COMMENT "lift-proto-c2-intrinsic-lifted: @g_401000 -> .obj (clang -c -O2)")
    set(LIFT_C2_INTRINSIC_SRC "${LIFT_C2_INTRINSIC_OBJ}")
    set(LIFT_C2_INTRINSIC_DEFINE LIFT_C2_INTRINSIC_LIFTED=1 LIFT_C2_INTRINSIC_LL="${LIFT_C2_INTRINSIC_LL}")
else()
    message(STATUS "lift-proto-c2-intrinsic-lifted: missing clang/node => link tests/ir/lift_c2_intrinsic_stub.cpp (test SKIPs 77)")
    set(LIFT_C2_INTRINSIC_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_c2_intrinsic_stub.cpp")
    set(LIFT_C2_INTRINSIC_DEFINE "")
endif()
add_executable(lift-proto-c2-intrinsic-lifted tests/proto_c2_intrinsic_lifted.cpp ${LIFT_C2_INTRINSIC_SRC})
target_link_libraries(lift-proto-c2-intrinsic-lifted PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-c2-intrinsic-lifted PRIVATE ${LIFT_C2_INTRINSIC_DEFINE})
add_test(NAME proto-c2-intrinsic-lifted COMMAND lift-proto-c2-intrinsic-lifted)
set_tests_properties(proto-c2-intrinsic-lifted PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-S5 B1 lifted fixture：**生成物**的 6 个真实 kernel32 import 槽 → `%ShimOut` 薄壳。
#   · 合成 PE（`tools/make-shim-pe.mjs`）有 6 个真实 import（KERNEL32.dll!GetLocaleInfoA /
#     EnterCriticalSection / LeaveCriticalSection / SetEvent / InterlockedIncrement /
#     InterlockedDecrement）+ 6 个 root（各 `call [IAT 槽] ; ret`，槽 EA 0x402080..0x402094）。
#   · `lift-gen --proto-dabi 0x401000,...,0x401500` 必须因 `shimShellMigrated` 命中 6 槽而
#     生成 6 个 `@shim_p0_*` 壳；只留任意一个未入清单 ⇒ 生成期 S5 硬红（构建该 target 失败）。
#   · 缺 clang / node 时链 `tests/ir/lift_shim_shell_stub.cpp`，测试体自己 `LIFT_SKIP(77)`；
#     `add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 夹具同一前提）。
# =====================================================================================
set(LIFT_SHIM_SHELL_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_SHIM_SHELL_PE "${LIFT_SHIM_SHELL_DIR}/shim_shell_dabi.exe")
set(LIFT_SHIM_SHELL_LL "${LIFT_SHIM_SHELL_DIR}/shim_shell_dabi.ll")
set(LIFT_SHIM_SHELL_OBJ "${LIFT_SHIM_SHELL_DIR}/shim_shell_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_SHIM_SHELL_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_SHIM_SHELL_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-shim-pe.mjs" "${LIFT_SHIM_SHELL_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-shim-pe.mjs"
        COMMENT "lift-proto-shim-shell: synthetic PE (6 KERNEL32 import slots + call-slot roots)")
    add_custom_command(OUTPUT "${LIFT_SHIM_SHELL_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_SHIM_SHELL_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_shim_shell.txt"
                --out "${LIFT_SHIM_SHELL_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401500
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_SHIM_SHELL_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_shim_shell.txt"
        COMMENT "lift-proto-shim-shell: PE -> 6 @shim_p0_* shells (B1 allowlist)")
    add_custom_command(OUTPUT "${LIFT_SHIM_SHELL_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_SHIM_SHELL_OBJ}" "${LIFT_SHIM_SHELL_LL}"
        DEPENDS "${LIFT_SHIM_SHELL_LL}"
        COMMENT "lift-proto-shim-shell: @shim_p0_* shells -> .obj (clang -c -O2)")
    set(LIFT_SHIM_SHELL_SRC "${LIFT_SHIM_SHELL_OBJ}")
    set(LIFT_SHIM_SHELL_DEFINE LIFT_SHIM_LIFTED=1)
else()
    message(STATUS "lift-proto-shim-shell: missing clang/node => link tests/ir/lift_shim_shell_stub.cpp (test SKIPs 77)")
    set(LIFT_SHIM_SHELL_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_shim_shell_stub.cpp")
    set(LIFT_SHIM_SHELL_DEFINE "")
endif()
add_executable(lift-proto-shim-shell tests/proto_shim_shell.cpp ${LIFT_SHIM_SHELL_SRC})
target_link_libraries(lift-proto-shim-shell PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-shim-shell PRIVATE ${LIFT_SHIM_SHELL_DEFINE})
add_test(NAME proto-shim-shell COMMAND lift-proto-shim-shell)
set_tests_properties(proto-shim-shell PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# C2-S5 B6 lifted fixture：**生成物**的 7 个 `fn == nullptr` SCOPE trap 槽 → `%ShimOut` 薄壳。
#   · 合成 PE（`tools/make-shim-unimplemented-pe.mjs`）有 7 个真实 import（KERNEL32.dll 的
#     CreateProcessA / ExitThread / FreeLibraryAndExitThread / CreateTimerQueue /
#     CreateTimerQueueTimer / DeleteTimerQueueTimer + d3d9.dll 的 Direct3DCreate9Ex）+
#     7 个 root（各 `call [IAT 槽] ; ret`，槽 EA 0x4020A0..0x4020B4 / 0x4020D0）。
#   · `lift-gen --proto-dabi 0x401000,...,0x401600` 必须因 `shimShellMigrated` 命中 7 槽而
#     生成 7 个 `@shim_p0_*` 壳；只留任意一个未入清单 ⇒ 生成期 S5 硬红（构建该 target 失败）。
#   · 运行期 7 个 root 都走壳的 `def == nullptr || fn == nullptr` 分支：stderr 必须点
#     `def->module!def->name`；`stop_why` 仍固定为 `"unimplemented import"`（⛔ 不改）。
#   · 缺 clang / node 时链 `tests/ir/lift_shim_unimplemented_stub.cpp`，测试体自己
#     `LIFT_SKIP(77)`；`add_test` 在**最外层**（pure 档；不依赖游戏资产 / 安装树）。
# ★ 本块必须在 `find_program(LIFT_IR_CLANG)` / `LIFT_IR_TARGET_FLAGS` 与
#   `find_program(NODE_EXECUTABLE)` **之后**（与 fsgs / x87 / shim-shell 夹具同一前提）。
# =====================================================================================
set(LIFT_SHIM_UNIMPLEMENTED_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_SHIM_UNIMPLEMENTED_PE "${LIFT_SHIM_UNIMPLEMENTED_DIR}/shim_unimplemented_dabi.exe")
set(LIFT_SHIM_UNIMPLEMENTED_LL "${LIFT_SHIM_UNIMPLEMENTED_DIR}/shim_unimplemented_dabi.ll")
set(LIFT_SHIM_UNIMPLEMENTED_OBJ "${LIFT_SHIM_UNIMPLEMENTED_DIR}/shim_unimplemented_dabi.obj")
if(LIFT_IR_CLANG AND NODE_EXECUTABLE)
    add_custom_command(OUTPUT "${LIFT_SHIM_UNIMPLEMENTED_PE}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_SHIM_UNIMPLEMENTED_DIR}"
        COMMAND ${NODE_EXECUTABLE} "${PROJECT_SOURCE_DIR}/../../tools/make-shim-unimplemented-pe.mjs" "${LIFT_SHIM_UNIMPLEMENTED_PE}"
        DEPENDS "${PROJECT_SOURCE_DIR}/../../tools/make-shim-unimplemented-pe.mjs"
        COMMENT "lift-proto-shim-unimplemented: synthetic PE (7 SCOPE-trap import slots + call-slot roots)")
    add_custom_command(OUTPUT "${LIFT_SHIM_UNIMPLEMENTED_LL}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_SHIM_UNIMPLEMENTED_PE}"
                --roots "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_shim_unimplemented.txt"
                --out "${LIFT_SHIM_UNIMPLEMENTED_LL}"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
                --proto-dabi 0x401000,0x401100,0x401200,0x401300,0x401400,0x401500,0x401600
                --gpr-ssa --gpr-ssa-join --tick-inline
        DEPENDS emulator-lift-gen "${LIFT_SHIM_UNIMPLEMENTED_PE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/roots_shim_unimplemented.txt"
        COMMENT "lift-proto-shim-unimplemented: PE -> 7 @shim_p0_* shells (B6 allowlist)")
    add_custom_command(OUTPUT "${LIFT_SHIM_UNIMPLEMENTED_OBJ}"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_SHIM_UNIMPLEMENTED_OBJ}" "${LIFT_SHIM_UNIMPLEMENTED_LL}"
        DEPENDS "${LIFT_SHIM_UNIMPLEMENTED_LL}"
        COMMENT "lift-proto-shim-unimplemented: @shim_p0_* shells -> .obj (clang -c -O2)")
    set(LIFT_SHIM_UNIMPLEMENTED_SRC "${LIFT_SHIM_UNIMPLEMENTED_OBJ}")
    set(LIFT_SHIM_UNIMPLEMENTED_DEFINE LIFT_SHIM_UNIMPLEMENTED_LIFTED=1)
else()
    message(STATUS "lift-proto-shim-unimplemented: missing clang/node => link tests/ir/lift_shim_unimplemented_stub.cpp (test SKIPs 77)")
    set(LIFT_SHIM_UNIMPLEMENTED_SRC "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/lift_shim_unimplemented_stub.cpp")
    set(LIFT_SHIM_UNIMPLEMENTED_DEFINE "")
endif()
add_executable(lift-proto-shim-unimplemented tests/proto_shim_unimplemented.cpp ${LIFT_SHIM_UNIMPLEMENTED_SRC})
target_link_libraries(lift-proto-shim-unimplemented PRIVATE amayui-runtime)
target_compile_definitions(lift-proto-shim-unimplemented PRIVATE ${LIFT_SHIM_UNIMPLEMENTED_DEFINE})
add_test(NAME proto-shim-unimplemented-loud COMMAND lift-proto-shim-unimplemented)
set_tests_properties(proto-shim-unimplemented-loud PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# guest 原子 RMW 的 **inline + C2 闸** 的纯 IR 断言（`lift-atomic-inline`）
# ★ 判据（红了意味着什么）：`tests/ir/ops_roots.txt` 里这些站点的生成 IR 里，原子 RMW
#   必须是**内联**的（不出现 `call @lift_*` 形式的外挂），且 C2 闸只在该出现的地方出现。
#   详见 `tests/atomic_inline.cpp` 头注。
# ★ 为什么单独一份生成物：根集只含这些站点 ⇒ 模块小、构建快，且每个根就是一条指令。
# ★ 缺 clang / 缺执行源 ⇒ 不定义 `LIFT_ATOMIC_INLINE_LL` ⇒ 测试体自己返回 77（SKIP），
#   与 `lift-ir-gen-*` 同一套处置。⛔ `add_test` 仍在**最外层** ⇒ 档位 = pure（§12.4）。
# =====================================================================================
set(LIFT_OPS_DIR "${CMAKE_CURRENT_BINARY_DIR}/opsdiff")
set(LIFT_OPS_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/ops_roots.txt")
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    add_custom_command(
        OUTPUT "${LIFT_OPS_DIR}/lift_aot.ll" "${LIFT_OPS_DIR}/lift_pin.h"
               "${LIFT_OPS_DIR}/lift_table.inc"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_OPS_DIR}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_GEN_AGE_EXE}" --roots "${LIFT_OPS_ROOTS}"
                --out "${LIFT_OPS_DIR}/lift_aot.ll"
                --pin "${LIFT_OPS_DIR}/lift_pin.h"
                --table "${LIFT_OPS_DIR}/lift_table.inc"
                --no-close-calls --no-close-stores --no-close-data --no-close-jmptab --no-s7
        DEPENDS emulator-lift-gen "${LIFT_OPS_ROOTS}" "${LIFT_GEN_AGE_EXE}"
        COMMENT "lift-atomic-inline: roots + PE -> opsdiff/lift_aot.ll + pin + table"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LIFT_OPS_DIR}/lift_aot.obj"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_OPS_DIR}/lift_aot.obj" "${LIFT_OPS_DIR}/lift_aot.ll"
        DEPENDS "${LIFT_OPS_DIR}/lift_aot.ll"
        COMMENT "lift-atomic-inline: lift_aot.ll -> .obj (clang -c -O2)")
    set_source_files_properties("${LIFT_OPS_DIR}/lift_aot.obj"
        PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    # ★ 2026-12-04（A 部分）：guest 原子 RMW 的 **inline + C2 闸** 的纯 IR 断言。
    #   只读同一份 `opsdiff/lift_aot.ll`（不链生成物、不依赖 opt）⇒ 构建成本≈一次 `lift-gen`。
    #   `add_custom_target` 只是把"生成 .ll"变成该 target 的显式依赖（否则 `cmake --build --target
    #   lift-atomic-inline` 不会重生成 IR，变异条目就会读到上一次的产物 = 假绿）。
    add_custom_target(lift-atomic-inline-ir DEPENDS "${LIFT_OPS_DIR}/lift_aot.ll")
    add_executable(lift-atomic-inline tests/atomic_inline.cpp)
    target_compile_definitions(lift-atomic-inline PRIVATE
        LIFT_ATOMIC_INLINE_LL="${LIFT_OPS_DIR}/lift_aot.ll")
    add_dependencies(lift-atomic-inline lift-atomic-inline-ir)
else()
    message(STATUS "lift-atomic-inline: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => generated output is not linked (test SKIPs 77)")
    add_executable(lift-atomic-inline tests/atomic_inline.cpp)
endif()
target_link_libraries(lift-atomic-inline PRIVATE amayui-runtime)
add_test(NAME lift-atomic-inline COMMAND lift-atomic-inline)
set_tests_properties(lift-atomic-inline PROPERTIES SKIP_RETURN_CODE 77)


# =====================================================================================
# S7 / D53：**宿主 `ret` / 宿主 `call` 与 guest 栈的一致性**（`lift-s7-structured`）
# ★ 判据（红了意味着什么）：`tests/ir/s7_roots.txt` 的调用者 F 在受控状态下
#   一次表查找就跑完 F → `call G` → G 返回 → F 返回；返回后 guest `esp` 回到调用前、
#   `[esp]` 仍是没被写过的栈哨兵；且与解释器臂逐位相同。详见 `tests/s7_structured.cpp` 头注。
# ★ 为什么单独一份生成物：只需要一对（F, G，都是单元根）⇒ 模块小、构建快，差分从函数入口开始。
# ★ 缺 clang / 缺执行源 ⇒ 不链生成物、不定义 `LIFT_S7_STRUCTURED` ⇒ 测试体返回 77（SKIP）；
#   ⛔ `add_test` 仍在**最外层**（档位 = pure，判据 = 注册位置 §12.4）。
# =====================================================================================
set(LIFT_S7_DIR "${CMAKE_CURRENT_BINARY_DIR}/s7diff")
set(LIFT_S7_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/s7_roots.txt")
# ★ 与 `tests/ir/s7_roots.txt` **一一对应**（测试体用它们做"这真的是一次宿主 call/ret"的自检）。
set(LIFT_S7_CALLER_EA 0x004C0980)
set(LIFT_S7_CALLEE_EA 0x004C0210)
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    add_custom_command(
        OUTPUT "${LIFT_S7_DIR}/lift_aot.ll" "${LIFT_S7_DIR}/lift_pin.h"
               "${LIFT_S7_DIR}/lift_table.inc"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_S7_DIR}"
        COMMAND $<TARGET_FILE:emulator-lift-gen>
                --exe "${LIFT_GEN_AGE_EXE}" --roots "${LIFT_S7_ROOTS}"
                --out "${LIFT_S7_DIR}/lift_aot.ll"
                --pin "${LIFT_S7_DIR}/lift_pin.h"
                --table "${LIFT_S7_DIR}/lift_table.inc"
                --no-close-stores --no-close-data --no-close-jmptab
        DEPENDS emulator-lift-gen "${LIFT_S7_ROOTS}" "${LIFT_GEN_AGE_EXE}"
        COMMENT "lift-s7-structured: roots + PE -> s7diff/lift_aot.ll + pin + table"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LIFT_S7_DIR}/lift_aot.obj"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_S7_DIR}/lift_aot.obj" "${LIFT_S7_DIR}/lift_aot.ll"
        DEPENDS "${LIFT_S7_DIR}/lift_aot.ll"
        COMMENT "lift-s7-structured: lift_aot.ll -> .obj (clang -c -O2)")
    set_source_files_properties("${LIFT_S7_DIR}/lift_aot.obj"
        PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    add_executable(lift-s7-structured tests/s7_structured.cpp src/aot/aot_dispatch.cpp
                   "${LIFT_S7_DIR}/lift_aot.obj")
    target_compile_definitions(lift-s7-structured PRIVATE LIFT_AOT_HAS_GENERATED=1
        LIFT_S7_STRUCTURED=1 LIFT_S7_PE_PATH="${LIFT_GEN_AGE_EXE}"
        LIFT_S7_CALLER_EA=${LIFT_S7_CALLER_EA} LIFT_S7_CALLEE_EA=${LIFT_S7_CALLEE_EA}
        _CRT_SECURE_NO_WARNINGS)
    target_include_directories(lift-s7-structured PRIVATE "${LIFT_S7_DIR}")
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/aot/aot_dispatch.cpp"
        PROPERTIES OBJECT_DEPENDS "${LIFT_S7_DIR}/lift_table.inc")
else()
    message(STATUS "lift-s7-structured: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => generated output is not linked (test SKIPs 77)")
    add_executable(lift-s7-structured tests/s7_structured.cpp)
    target_compile_definitions(lift-s7-structured PRIVATE LIFT_S7_CALLER_EA=0 LIFT_S7_CALLEE_EA=0)
endif()
target_link_libraries(lift-s7-structured PRIVATE amayui-runtime)
add_test(NAME lift-s7-structured COMMAND lift-s7-structured)
set_tests_properties(lift-s7-structured PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# S7 / D53：**间接 `call` 放宽（D4）的形状级差分**（`lift-s7-indirect`）
# ★ 判据（红了意味着什么）：`tests/ir/s7_indirect_roots.txt` 的 F（有间接 `call` + `mov esp,ebp`
#   帧恢复）必须在**生成期**被判为 structured（读生成那一趟的 `[S7 criteria]` / `[S7 downgrade]`，
#   由 `tests/cmake/lift_gen_capture.cmake` 落到 `s7indirect/criteria.txt`）；并且运行期
#   「F → 间接 call G（G 用 `retn 8` 多清 4 字节）→ F `mov esp,ebp` 恢复 → `retn 4`」与解释器臂逐位相同。
#   判据收紧 / 回退到"有间接 call 就判死" ⇒ ① 红。详见 `tests/s7_indirect.cpp` 头注。
# ★ 缺 clang / 缺执行源 ⇒ 不链生成物、不定义 `LIFT_S7_INDIRECT` ⇒ 测试体返回 77（SKIP）；
#   ⛔ `add_test` 仍在**最外层**（档位 = pure，判据 = 注册位置 §12.4）。
# =====================================================================================
set(LIFT_S7_INDIRECT_DIR "${CMAKE_CURRENT_BINARY_DIR}/s7indirect")
set(LIFT_S7_INDIRECT_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/s7_indirect_roots.txt")
# ★ 与 `tests/ir/s7_indirect_roots.txt` **一一对应**。
set(LIFT_S7_INDIRECT_CALLER_EA 0x00452FA0)
set(LIFT_S7_INDIRECT_CALLEE_EA 0x0047CC80)
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    # 生成 + **把 stderr 落成文件**（判据①的唯一可复核面）：由 cmake -P 脚本捕获，
    # 这样测试读到的判据与链进 exe 的 `.ll` 是**同一次**生成。
    add_custom_command(
        OUTPUT "${LIFT_S7_INDIRECT_DIR}/lift_aot.ll" "${LIFT_S7_INDIRECT_DIR}/lift_pin.h"
               "${LIFT_S7_INDIRECT_DIR}/lift_table.inc" "${LIFT_S7_INDIRECT_DIR}/criteria.txt"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_S7_INDIRECT_DIR}"
        COMMAND ${CMAKE_COMMAND}
                -DGEN=$<TARGET_FILE:emulator-lift-gen>
                -DEXE=${LIFT_GEN_AGE_EXE}
                -DROOTS=${LIFT_S7_INDIRECT_ROOTS}
                -DOUT=${LIFT_S7_INDIRECT_DIR}/lift_aot.ll
                -DPIN=${LIFT_S7_INDIRECT_DIR}/lift_pin.h
                -DTABLE=${LIFT_S7_INDIRECT_DIR}/lift_table.inc
                -DLOG=${LIFT_S7_INDIRECT_DIR}/criteria.txt
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
        DEPENDS emulator-lift-gen "${LIFT_S7_INDIRECT_ROOTS}" "${LIFT_GEN_AGE_EXE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
        COMMENT "lift-s7-indirect: roots + PE -> s7indirect/{ll,pin,table,criteria.log}"
        VERBATIM)
    add_custom_command(
        OUTPUT "${LIFT_S7_INDIRECT_DIR}/lift_aot.obj"
        COMMAND ${LIFT_IR_CLANG} -c -O2 ${LIFT_IR_TARGET_FLAGS} -Wno-override-module
                -o "${LIFT_S7_INDIRECT_DIR}/lift_aot.obj" "${LIFT_S7_INDIRECT_DIR}/lift_aot.ll"
        DEPENDS "${LIFT_S7_INDIRECT_DIR}/lift_aot.ll"
        COMMENT "lift-s7-indirect: lift_aot.ll -> .obj (clang -c -O2)")
    set_source_files_properties("${LIFT_S7_INDIRECT_DIR}/lift_aot.obj"
        PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    add_executable(lift-s7-indirect tests/s7_indirect.cpp src/aot/aot_dispatch.cpp
                   "${LIFT_S7_INDIRECT_DIR}/lift_aot.obj")
    target_compile_definitions(lift-s7-indirect PRIVATE LIFT_AOT_HAS_GENERATED=1
        LIFT_S7_INDIRECT=1 LIFT_S7_INDIRECT_PE_PATH="${LIFT_GEN_AGE_EXE}"
        LIFT_S7_INDIRECT_CRITERIA="${LIFT_S7_INDIRECT_DIR}/criteria.txt"
        LIFT_S7_INDIRECT_CALLER_EA=${LIFT_S7_INDIRECT_CALLER_EA}
        LIFT_S7_INDIRECT_CALLEE_EA=${LIFT_S7_INDIRECT_CALLEE_EA}
        _CRT_SECURE_NO_WARNINGS)
    target_include_directories(lift-s7-indirect PRIVATE "${LIFT_S7_INDIRECT_DIR}")
    # ★ 用 **APPEND**（⛔ 不用 set_source_files_properties）：同一个 `aot_dispatch.cpp` 也被
    #   `lift-s7-structured` 编译，而 `OBJECT_DEPENDS` 是**按源文件**的属性 ⇒ 覆盖式写法会把
    #   上面那份 `s7diff/lift_table.inc` 依赖顶掉（增量构建时可能留下**陈旧的派发表**）。
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/aot/aot_dispatch.cpp"
        APPEND PROPERTY OBJECT_DEPENDS "${LIFT_S7_INDIRECT_DIR}/lift_table.inc")
else()
    message(STATUS "lift-s7-indirect: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => generated output is not linked (test SKIPs 77)")
    add_executable(lift-s7-indirect tests/s7_indirect.cpp)
    target_compile_definitions(lift-s7-indirect PRIVATE LIFT_S7_INDIRECT_CALLER_EA=0
        LIFT_S7_INDIRECT_CALLEE_EA=0)
endif()
target_link_libraries(lift-s7-indirect PRIVATE amayui-runtime)
add_test(NAME lift-s7-indirect COMMAND lift-s7-indirect)
set_tests_properties(lift-s7-indirect PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# ★ 发射形状守卫 D1 / D2（2026-11-24，`.tmp/emit-edges/report.md`）：**同分量的块直连
#   `br`** + **跨分量 `jcc` 的臂与静态 `jmp` 同形态（尾巴调用）**
# 判据（红了意味着什么）：`emitModule` 吐出的 IR 文本里
#   ① 目标 EA 是**本分量里有块的 EA** ⇒ 必须是 `br label %bb_<EA>`（⛔ 不是 `ret i32 <EA>`）；
#   ② **三类必须继续派发**：钩子 EA / intrinsic 根 / `dropped`（⛔ 一处都不许改成直连）；
#   ③ 跨分量 `jcc` 的臂：目标可结构化 ⇒ 尾巴调用；不可结构化 ⇒ 仍 `ret i32`。
# ★ 为什么必须有这条（⛔ 不是风格检查）：把 ① 改回 `ret i32` 之后 **guest 可见语义一个字都不变**
#   （只是每步多跑一圈 trampoline）⇒ 五项指纹 / 差分 / 端到端 ctest **全绿**，唯一会变的是
#   "这条边发成了什么"。⇒ 判据只能落在 IR 文本上（变异实测见 `tools/mutate-check.mjs` 的
#   `emit-edges` 条目：把 `labelFor` 的直连分支删掉 ⇒ 本用例当场红并点名 `bb_exit_401010`）。
# ★ 为什么这条用例**不读任何资产**：夹具是合成的 `GenComponent`（5 分量 / 11 块 / 0 条数据指令），
#   `emitModule` 是公开 API、只消费分区结果 ⇒ 毫秒级、不需要 PE / `.lst` / clang。
#   ⇒ 谁改了发射器，`--target lift-emit-edges` 一次增量重建就能自检（`buildTarget` 就是它）。
# ★ 档位 = **pure**（`add_test` 在最外层，AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-emit-edges tests/emit_edges.cpp)
target_link_libraries(lift-emit-edges PRIVATE lift-build)
add_test(NAME lift-emit-edges COMMAND lift-emit-edges)

# =====================================================================================
# ★ C1b-1（2026-12-16）：C1 U 例外 policy 的 pure 契约守卫 `lift-entry-model`
# 判据（红了意味着什么，详见 `tests/entry_model.cpp` 头注）：
#   ① `src/gen/lift_entry_policy.h` 的 4 个 U 例外 root / kind 漂移；
#   ② 普通 D root 被误判成 U 例外（或反之）；0x4BB51C 被误当作 root；
#   ③ policy 的 root 集合与逐项分类不一致（第二份真源）；
#   ④ 目标符号面前缀 / helper 漂移（C1b-2+3 的稳定符号面）。
# ★ C1b-1 只断言 policy / 符号面；IR 形状断言留给 C1b-2+3。
# ★ 档位 = **pure**（顶层无条件 `add_test`；不读生成物 / 资产，AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-entry-model tests/entry_model.cpp)
target_link_libraries(lift-entry-model PRIVATE lift-build)
add_test(NAME lift-entry-model COMMAND lift-entry-model)

# =====================================================================================
# ★ GPR 回填活性过滤守卫（REQ-01M8RBYJ8JS54DCEJHEKD0M6E9 阶段 1，2026-12-01）
# 判据（红了意味着什么，详见 `tests/lift_gpr_live_flush.cpp` 头注）：
#   ① 8 个合成用例（A–H）的块出口 `%st` store **槽集合**必须与设计单 §5.1 的表逐条一致
#      （⛔ 不是断言总数：跳错槽 / 跳到 entry / partial 写当整写都只有槽集合抓得住）；
#      ★ H = 复审 R1 的 D21 形状：`comp.entries`（switch case）里有、`all_entries` 里没有的
#      目标 ⇒ 回填**也必须全量**（旧实现会错误地省掉 EAX）；
#   ② `gpr_live_flush=false`（缺省）与显式 false **逐字节相同**；
#   ③ ON 相对 OFF **只允许少** `store i32 …, ptr %tN, align 4` 行：删掉这些行后 OFF/ON 逐字节相同。
# ★ 为什么必须有这条（⛔ 不是风格检查）：被跳过的 store 读的是**死值** ⇒ guest 可见语义不变，
#   运行期指纹 / 差分全绿，唯一会变的就是"块出口写了哪些槽"。
# ★ 档位 = **pure**（顶层无条件 `add_test`；合成输入、毫秒级，AGENTS.md §12.4）。
# ★ 变异：`tools/mutate-check.mjs` 的 "gpr-live-flush：8/16 位 partial 写当整写" 与
#   "gpr-live-flush：入口判据退回 all_entries（漏 D21 case）"。
# =====================================================================================
add_executable(lift-gpr-live-flush tests/lift_gpr_live_flush.cpp)
target_link_libraries(lift-gpr-live-flush PRIVATE lift-build)
add_test(NAME lift-gpr-live-flush COMMAND lift-gpr-live-flush)

# =====================================================================================
# ★ region 内 SSA 第一级守卫（`--gpr-ssa`，**纯 load 侧**，2026-12-01 · 父级裁决）：
# 判据（红了意味着什么，详见 `tests/lift_gpr_ssa_edge.cpp` 头注）：
#   ① 9 个合成用例的**每个块**三组量必须与契约表一致：
#      `%st` store 槽集合 / `%st` load 槽集合 / **slot-8（EFLAGS@+32）store 条数**；
#   ② **store 一条不变**：逐块 store 槽集合 + slot-8 条数 + 全局 store 行数 OFF == ON
#      （A 只做 load 侧 ⇒ flush 照发）；缺省与显式 OFF 逐字节相同；
#   ③ 2x2 矩阵（S0A0 / S1A0 / S0A1 / S1A1）：规范化临时名之后，ON 是 OFF 的子序列，
#      删除只允许 `%st` 的 load；其余行（br / call / ret / 标签序 / store）一字不变。
# ★ 为什么必须有这条：seed 只省 load 时 guest 可见语义逐位相同（运行期指纹全绿），
#   唯一会变的就是"哪一块还从 `%st` 读"。
# ★ 档位 = **pure**（顶层无条件 `add_test`；合成输入、毫秒级，AGENTS.md §12.4）。
# ★ 变异：`tools/mutate-check.mjs` 的「region-SSA：多前驱被当单前驱」与
#   「region-SSA：入口块也 seed（漏 D21/派发入口 deny）」。
# =====================================================================================
add_executable(lift-gpr-ssa-edge tests/lift_gpr_ssa_edge.cpp)
target_link_libraries(lift-gpr-ssa-edge PRIVATE lift-build)
add_test(NAME lift-gpr-ssa-edge COMMAND lift-gpr-ssa-edge)

# =====================================================================================
# ★ region B · **Phase 1** 守卫（`--gpr-ssa-join`，单前驱 store 删除、**不落 phi**，2026-12-02）：
# 判据（红了意味着什么，详见 `tests/lift_gpr_ssa_join.cpp` 头注）：
#   ① B ON 的 diff **只许少** `store i32 …, ptr %tN, align 4` 行：把 `%st` store 行两边都摘掉
#      之后其余文本逐字节相同（⛔ 不许发 phi / 补 load / 改标签序）；
#   ② store 只减不增；slot 8（EFLAGS@+32）逐块条数不变；load 不增；
#   ③ **`S1B1 == S0B1` 逐字节相同**（S1 的删除集合是 B 的子集）；
#   ④ 8 条形状（基本链 / seed 链 / 后继中途宿主调用 / `stopped_mid` / hook+shim+intrinsic+dropped /
#      `predef`+`postdef` / 后向边 / 入口+`--no-s7`）+ 两条菱形（join 处死掉可删、join 处活着零变化）。
# ★ 为什么必须有这条：删错一条 = guest 寄存器**静默错**（指纹 / 差分全绿，只有 IR 槽集合抓得住）。
# ★ 档位 = **pure**（顶层无条件 `add_test`；合成输入、毫秒级，AGENTS.md §12.4）。
# ★ 变异：`tools/mutate-check.mjs` 的「region-B：free 的 seedable 去掉单前驱」与
#   「region-B：esc 的块内观察点不按 ALL」。
# =====================================================================================
add_executable(lift-gpr-ssa-join tests/lift_gpr_ssa_join.cpp)
target_link_libraries(lift-gpr-ssa-join PRIVATE lift-build)
add_test(NAME lift-gpr-ssa-join COMMAND lift-gpr-ssa-join)

# =====================================================================================
# ★ region B · **Phase 2** 守卫（`--gpr-ssa-join` 的 join/phi，2026-12-02）：
# 判据（红了意味着什么，详见 `tests/lift_gpr_ssa_phi.cpp` 头注）：
#   ① phi 只在真需要它的 join 块发（目标 `preds_.size() > 1`、槽真的被前驱抑制过、值在 join 处
#      还活着）—— 少发 = 前驱 store 已删、join 读旧值（静默错）；多发 = 死 phi；
#   ② incoming 逐 label 恰好等于**已发射 IR 的实际前驱**（含 `x87p_cont_*` / `sh_skip_*` 内联
#      续接 label，折回 guest 块后 == `preds_`）；退化 jcc 不得出现同一 label 两次；
#      ③ phi 必须在 `bb_<Q>:` 后连续、是块内第一条指令；
#   ④ store 只减不增 / load 只降不升；phi 发射集合 = `avail & live_true`（pass-through 中间块
#      没有 store 可抑制，窄集合会静默丢值）；⑤ 除 store/load/GEP 删除与 phi 新增外（SSA 临时名
#      匿名后）逐行相同；⑥ 反例（all-clean join / 入口或 hook / 回边 / 单前驱 / D21 入口作
#      前驱的 avail 缺口）零变化或不发 phi；⑦ B1+B2 合并夹具（内联续接 label + pass-through）；
#      `--no-gpr-ssa-phi` 一条 phi 都没有。
# ★ 档位 = **pure**（顶层无条件 `add_test`；合成输入、毫秒级，AGENTS.md §12.4）。
# ★ 变异条目：按父级 2026-12-02 裁决**不加**（`tools/mutate-check.mjs` 不动）；"夹具确实在断言
#   phi 存在"的证据 = 把 `gpr_ssa_phi` 临时置 false 跑一次（见 `.tmp/region-b-phase2/impl-report.md`）。
# =====================================================================================
add_executable(lift-gpr-ssa-phi tests/lift_gpr_ssa_phi.cpp)
target_link_libraries(lift-gpr-ssa-phi PRIVATE lift-build)
add_test(NAME lift-gpr-ssa-phi COMMAND lift-gpr-ssa-phi)

# =====================================================================================
# ★ 默认口径守卫（2026-12-04）：`LIFT_AOT_GPR_SSA` / `LIFT_AOT_GPR_SSA_JOIN` 的**声明默认值**必须是 ON。
# 判据（红了意味着什么，详见 `tests/lift_gpr_defaults.cpp` 头注）：
#   `cmake/options.cmake` 里"没有 cache 项时 option() 用的值"被改成非 ON ⇒ 默认构建形状悄悄退回
#   S0A0，所有默认档读数 / 形状判据失去前提。
# ★ 为什么断言的是**声明默认值**而不是当前 cache 值：显式 `-D...=OFF` 是合法基线档（A/B 口径）
#   ⇒ 断言当前值会让合法 opt-out 常红。默认值由 `_LIFT_AOT_GPR_*_DEFAULT` 与 option() 共用；
#   而"本次 cache 里原本没有该项"（`_LIFT_AOT_GPR_*_FROM_CACHE=OFF`）时还会断言实际值也是 ON ——
#   抓"option() 的直接默认参数被硬改成 OFF、却没同步 `_DEFAULT`"的漂移。改默认值当场红。
# ★ 档位 = **pure**（顶层无条件 `add_test`；毫秒级、零资产、不读 PE / `.lst` / clang）。
# =====================================================================================
add_executable(lift-gpr-defaults tests/lift_gpr_defaults.cpp)
target_compile_definitions(lift-gpr-defaults PRIVATE
    LIFT_TEST_GPR_SSA_DEFAULT=$<BOOL:${_LIFT_AOT_GPR_SSA_DEFAULT}>
    LIFT_TEST_GPR_SSA_JOIN_DEFAULT=$<BOOL:${_LIFT_AOT_GPR_SSA_JOIN_DEFAULT}>
    LIFT_TEST_GPR_SSA_ACTUAL=$<BOOL:${LIFT_AOT_GPR_SSA}>
    LIFT_TEST_GPR_SSA_JOIN_ACTUAL=$<BOOL:${LIFT_AOT_GPR_SSA_JOIN}>
    LIFT_TEST_GPR_SSA_FROM_CACHE=$<BOOL:${_LIFT_AOT_GPR_SSA_FROM_CACHE}>
    LIFT_TEST_GPR_SSA_JOIN_FROM_CACHE=$<BOOL:${_LIFT_AOT_GPR_SSA_JOIN_FROM_CACHE}>)
add_test(NAME lift-gpr-defaults COMMAND lift-gpr-defaults)

# =====================================================================================
# ★ 可选：LLVM `opt -passes=verify` 逐份验生成物（2026-12-04）
# 判据（红了意味着什么，详见 `tests/lift_aot_ir_verify.cpp` 头注）：`out/aot/` 里的
# `lift_aot*.ll` 在 LLVM verifier 下不合法（支配 / 类型 / 前向引用 / phi 形状）。
# ★ `opt` 由 `find_program(NAMES opt)` 找，⛔ 不硬编码 Homebrew 路径；找不到 ⇒ 测试体 LIFT_SKIP(77)，
#   配置照常成功。没有生成物 ⇒ 同样 skip。
# ★ 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / 真游戏）。
# =====================================================================================
find_program(LIFT_LLVM_OPT NAMES opt)
if(NOT LIFT_LLVM_OPT)
    set(LIFT_LLVM_OPT "")
endif()
add_executable(lift-aot-ir-verify tests/lift_aot_ir_verify.cpp)
target_compile_definitions(lift-aot-ir-verify PRIVATE
    LIFT_LLVM_OPT="${LIFT_LLVM_OPT}"
    LIFT_AOT_DIR="${LIFT_AOT_DIR}")
add_test(NAME lift-aot-ir-verify COMMAND lift-aot-ir-verify)
set_tests_properties(lift-aot-ir-verify PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# ★ B2′ + C 守卫（2026-11-29）：`call [IAT 槽]` 生成期直呼 + `timeGetTime` 全内联
# 判据（红了意味着什么，详见 `tests/lift_shim_import.cpp` 头注）：
#   ① **IR 形状**：命中 `GenStructure::import_slots` ⇒ `@lift_shim_import(i32 idx, i32 slot_ea,
#      ptr %cpu)` + `declare`，不读槽、不发 `lift_dyn`；未命中 / 表关 ⇒ 原样 `lift_dyn`；
#      `--no-s7` 与 `enable_shim_import=false` 的全文**逐字节相等**；脚本派发 EA 的
#      `lift_instr_hook` 仍在直呼**之前**。
#   ② **运行期逐位差分**：合成 `PeImage` + **真** `bind()`（顺带实测 `img.imports[i]` ⇔ 第 i 个槽），
#      新路 `lift_shim_import` 与老路（`lift_shim_id` / `lift_dyn`）在 12 组上到达同一状态
#      （8 GPR + EFLAGS + `%st` 镜像 + insns + eip + esp + guest 内存 + `call_count`）。
# 档位 = **pure**（`add_test` 在最外层；不读 PE / `.lst` / clang ⇒ 毫秒级，AGENTS.md §12.4）。
# 变异：`tools/mutate-check.mjs` 的两条（idx off-by-one / 快路径前提短路）。
# =====================================================================================
add_executable(lift-shim-import tests/lift_shim_import.cpp src/gen/lift_gen_emit.cpp)
target_link_libraries(lift-shim-import PRIVATE amayui-runtime)
add_test(NAME lift-shim-import COMMAND lift-shim-import)

# =====================================================================================
# ★ A（2026-11-30）：`mov r32,[IAT 槽]` + `call r` → `@lift_shim_reg` 的守卫
# 判据（红了意味着什么，详见 `tests/lift_shim_import_reg.cpp` 头注）：
#   ① `ir-hit` / `ir-kill` / `ir-off` 的 IR 形状 —— 尤其 `ir-kill`：中间 `xor ebx,ebx` 之后
#      必须走 `lift_dyn`。★ 这是"must 格清位"的**唯一**文本判据（运行期闸门会把语义错误兜成
#      "能跑、没收益"，差分 / 指纹都看不见）。
#   ② `runtime-gate`：合成 `PeImage` + 真 `bind()`；命中返回 stub，失败**唯一**回退
#      `lift_dyn(cpu, regv)`（槽改写 / regv 不等 / idx 越界 / 关档 各一条）。
#   ③ `analysis-meet`：循环携带事实 / 未定义前驱不参与 meet / diamond 交汇清位。
# 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / clang ⇒ 毫秒级，AGENTS.md §12.4）。
# 变异：`tools/mutate-check.mjs` 的"A：must 格不按隐式写清位"。
# =====================================================================================
add_executable(lift-shim-import-reg tests/lift_shim_import_reg.cpp src/gen/lift_struct.cpp
                                 src/gen/lift_gen_emit.cpp)
target_link_libraries(lift-shim-import-reg PRIVATE amayui-runtime)
add_test(NAME lift-shim-import-reg COMMAND lift-shim-import-reg)

# =====================================================================================
# ★ K1（REQ-01M9R2K9CKW9R92QBB0TPD9MR6）：`ShimOutcome` 四档 + `cleanup` 字段口径的守卫
# 判据（红了意味着什么，详见 `tests/lift_shim_outcome.cpp` 头注）：
#   ① `Normal`（`take_control` 的回调同步返回）的 `cleanup` = 本次调用**实际**弹掉的栈字节。
#      唯一生产者 = `finishGuestCallback`（`st.cleanup_bytes`；`EnumSystemLocalesA` argc=2 ⇒ 12）。
#      报 0 ⇒ S5 把壳扩到非 IAT 派发后，合法的回调同步返回被 esp 断言（`want = sp + cleanup`）
#      判成栈错 ⇒ `esp-bad` 静默 +1 / 取证档 abort（§10 三问全"是"）。
#   ② `Seh` / `Redirect` / `Stop` 各落唯一一档，`next` 与 `cleanup` 按 `shims.h` 的表给值。
# 档位 = **pure**（顶层无条件 `add_test`；合成 shim、不读 PE / `.lst` / clang ⇒ 毫秒级，AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-shim-outcome tests/lift_shim_outcome.cpp)
target_link_libraries(lift-shim-outcome PRIVATE amayui-runtime)
add_test(NAME lift-shim-outcome COMMAND lift-shim-outcome)

# =====================================================================================
# S7-IAT（REQ-01M86NMT0YJ9V78XS2DZZV364Q）：`call *<IAT 槽>` 的清理字节 + 尾跳壳的 ret_cleanup
# ★ 判据（红了意味着什么）：`tests/s7_iat.cpp` 的 **9 个合成 case**（公式 / `modelled=false` /
#   尾跳传递 / 发射形状）+ **生成期** 4 根集的 `[S7 criteria]` / `[S7 criteria/site accounts]` 逐字
#   与两根根的 `[S7 downgrade]`。详见该文件头注与 `.tmp/reveq/<id>/design.md` §5.2 / §5.4。
# ★ 档位 = **pure**（`add_test` 在**最外层**、只在透明的 `if(LIFT_BUILD_TESTS)` 里；AGENTS §12.4）：
#   · 9 个 case 不读 PE / 不用 clang ⇒ 永远跑（这是"机制可证"的那一半）；
#   · 生成期那一半只在"有 clang + 有 AGE.EXE"时链接进来（缺资产 ⇒ 那一半打一行、不判）。
# ★ 本 exe **强制** `LIFT_S7_IAT=1`（夹具钉的是"机制打开时"的语义，⛔ 不随缺省档变）；
#   生成期那一半的期望值由 `LIFT_S7_IAT_GEN` 选（= 生成 `s7iat/criteria.txt` 的那个 `lift-gen`
#   用过的开关值）—— 这样**两档都有判据**：ON 档钉"机制生效"，OFF 档钉"回退面"。
# =====================================================================================
set(LIFT_S7_IAT_DIR "${CMAKE_CURRENT_BINARY_DIR}/s7iat")
set(LIFT_S7_IAT_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/s7_iat_roots.txt")
add_executable(lift-s7-iat tests/s7_iat.cpp src/gen/lift_struct.cpp src/gen/lift_gen_emit.cpp)
target_link_libraries(lift-s7-iat PRIVATE amayui-runtime)
target_compile_definitions(lift-s7-iat PRIVATE LIFT_S7_IAT=1
    LIFT_S7_IAT_GEN=$<BOOL:${LIFT_S7_IAT}> _CRT_SECURE_NO_WARNINGS)
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    # 生成期读数：由 `cmake -P` 捕获（与 `lift-s7-indirect` 同一套脚本 ⇒ 判据与 `.ll` 同源）。
    add_custom_command(
        OUTPUT "${LIFT_S7_IAT_DIR}/criteria.txt"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_S7_IAT_DIR}"
        COMMAND ${CMAKE_COMMAND}
                -DGEN=$<TARGET_FILE:emulator-lift-gen>
                -DEXE=${LIFT_GEN_AGE_EXE}
                -DROOTS=${LIFT_S7_IAT_ROOTS}
                -DOUT=${LIFT_S7_IAT_DIR}/lift_aot.ll
                -DPIN=${LIFT_S7_IAT_DIR}/lift_pin.h
                -DTABLE=${LIFT_S7_IAT_DIR}/lift_table.inc
                -DLOG=${LIFT_S7_IAT_DIR}/criteria.txt
                -DEXTRA=--no-close-calls
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
        DEPENDS emulator-lift-gen "${LIFT_S7_IAT_ROOTS}" "${LIFT_GEN_AGE_EXE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
        COMMENT "lift-s7-iat: roots + PE -> s7iat/criteria.txt (generation-time criteria)"
        VERBATIM)
    add_custom_target(lift-s7-iat-capture DEPENDS "${LIFT_S7_IAT_DIR}/criteria.txt")
    add_dependencies(lift-s7-iat lift-s7-iat-capture)
    target_compile_definitions(lift-s7-iat PRIVATE
        LIFT_S7_IAT_CRITERIA="${LIFT_S7_IAT_DIR}/criteria.txt")
else()
    message(STATUS "lift-s7-iat: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => generation-time half is not linked (only the 9 synthetic cases run)")
endif()
add_test(NAME lift-s7-iat COMMAND lift-s7-iat)

# =====================================================================================
# S7 · **通用 no-ret 放宽**（REQ-01M8QYD56FME3SM4KWRCZMZV4X）：无 guest `ret` 的单元不要求 callee 全 structured
# ★ 判据（红了意味着什么，详见 `tests/s7_noret.cpp` 头注）：
#   ① **显式 OFF（`noret_relax=false`）**：合成 F（无 guest `ret`，静态 call H/G）因 G 不可结构化被
#      `调用图传染` 降级 —— F 在 `reason` 里、不在 `structured`，两个站点都 `call_sites_dispatch`
#      （= 放宽前的形状；`lift-gen --no-noret-relax` 走这一档）。
#   ② **显式 ON（`noret_relax=true`；`lift-gen` 的缺省）**：F 留在 `structured`，到 H 的站点
#      `call_sites_host`、到 G 的仍 `call_sites_dispatch`；自身不过的无-ret 单元仍不得进 `structured`；
#   ③ `analyzeStructure` 的**缺省参数 = `false`**（API 稳定性；⚠ 与 `lift-gen` 的 CLI 缺省 ON 是
#      两件事，⛔ 不要为了翻 CLI 缺省去改 API 缺省）。
#   ★ 判据被翻转 / 条件写反 ⇒ ①或②当场红（变异条目见 `tools/mutate-check.mjs` 的 `--match s7-noret`）。
# ★ 夹具 = 合成的 `GenComponent`（3 个单元 / 3 条静态 call / 1 条 `ret`）：⛔ 不读 PE / `.lst` / clang，
#   毫秒级；开关是**运行期**的（两档跑同一份 exe），所以这里不需要生成物 / 生成期读数。
# ★ 档位 = **pure**（`add_test` 在最外层；AGENTS.md §12.4）。
# =====================================================================================
add_executable(lift-s7-noret tests/s7_noret.cpp)
target_link_libraries(lift-s7-noret PRIVATE lift-build)
add_test(NAME lift-s7-noret COMMAND lift-s7-noret)

# =====================================================================================
# S7 · **传染条款放宽**（`--s7-contagion-relax`；`.tmp/aot-gpr-ssa/s7-poison/design.md` 的 `RELAX-SAFE`）
# ★ 判据（红了意味着什么，详见 `tests/s7_contagion.cpp` 头注）：
#   ① **显式 OFF（`contagion_relax=false`）**：合成 F（自身过、有 guest `ret`，`call H` + `call G`）因
#      G 自身不过被**调用图传染**降级 —— F 在 `reason` 里、不在 `structured`，两个站点都 dispatch
#      （= 今天的闭包；`lift-gen --no-contagion-relax` 走这一档，8 份 `.ll` 与 `round1/ll-off` 逐字节相同）。
#   ② **显式 ON（`contagion_relax=true`；`lift-gen` 的缺省）**：F 留在 `structured`，到 H 的站点
#      `call_sites_host`、到 G 的仍 `call_sites_dispatch`（发射器的**按站点** `structuredRoot(owner)` 在守）；
#      自身不过的单元仍不得进 `structured`；`analyzeStructure` 的**缺省参数仍是 `false`**（API 稳定性）；
#      与 no-ret 放宽**正交**（互不代偿）。
#   ⑥ **真闭包 witness**（有 clang + 执行源时）：`tests/ir/s7_contagion_roots.txt` 一个根跑**两趟**生成
#      （OFF / ON）；断言"ON 档 structured 单元宿主 call 的目标在 OFF 档降级集合里"的站点数
#      **OFF = 0 / ON > 0**（且 caller 里有 OFF 档被传染降级的单元），以及"到降级单元的 `ret i32`"站点
#      ON > OFF。⛔ 全部是**集合判据**（读两份 criteria 的 downgrade 集合 + `.ll` 站点），不按 EA 写死。
#   ★ 判据被翻转 / 条件写反 ⇒ ①② 当场红（变异条目见 `tools/mutate-check.mjs` 的 `--match s7-contagion`）。
# ★ 档位 = **pure**（`add_test` 在最外层；AGENTS.md §12.4）。缺 clang / 执行源 ⇒ 只跑合成那一半。
# =====================================================================================
set(LIFT_S7_CONTAGION_DIR "${CMAKE_CURRENT_BINARY_DIR}/s7contagion")
set(LIFT_S7_CONTAGION_ROOTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ir/s7_contagion_roots.txt")
add_executable(lift-s7-contagion tests/s7_contagion.cpp)
target_link_libraries(lift-s7-contagion PRIVATE lift-build)
if(LIFT_IR_CLANG AND EXISTS "${LIFT_GEN_AGE_EXE}")
    # ★ 两趟生成用**同一个**捕获脚本（与 `lift-s7-indirect` / `lift-s7-iat` 同一份输入形状）；
    #   OFF 趟只多一个 `--no-contagion-relax`（`EXTRA`）⇒ "判据差分"与"产物"来自同一次执行。
    foreach(_arm off on)
        set(_extra "")
        if(_arm STREQUAL "off")
            set(_extra --no-contagion-relax)
        endif()
        add_custom_command(
            OUTPUT "${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_aot.ll"
                   "${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_pin.h"
                   "${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_table.inc"
                   "${LIFT_S7_CONTAGION_DIR}/${_arm}/criteria.txt"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_S7_CONTAGION_DIR}/${_arm}"
            COMMAND ${CMAKE_COMMAND}
                    -DGEN=$<TARGET_FILE:emulator-lift-gen>
                    -DEXE=${LIFT_GEN_AGE_EXE}
                    -DROOTS=${LIFT_S7_CONTAGION_ROOTS}
                    -DOUT=${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_aot.ll
                    -DPIN=${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_pin.h
                    -DTABLE=${LIFT_S7_CONTAGION_DIR}/${_arm}/lift_table.inc
                    -DLOG=${LIFT_S7_CONTAGION_DIR}/${_arm}/criteria.txt
                    -DEXTRA=${_extra}
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
            DEPENDS emulator-lift-gen "${LIFT_S7_CONTAGION_ROOTS}" "${LIFT_GEN_AGE_EXE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/lift_gen_capture.cmake"
            COMMENT "lift-s7-contagion: roots + PE -> s7contagion/${_arm}/{ll,criteria} (${_arm})"
            VERBATIM)
    endforeach()
    add_custom_target(lift-s7-contagion-capture DEPENDS
        "${LIFT_S7_CONTAGION_DIR}/off/criteria.txt" "${LIFT_S7_CONTAGION_DIR}/on/criteria.txt")
    add_dependencies(lift-s7-contagion lift-s7-contagion-capture)
    target_compile_definitions(lift-s7-contagion PRIVATE
        LIFT_S7_CONTAGION_WITNESS=1
        LIFT_S7_CONTAGION_CRITERIA_OFF="${LIFT_S7_CONTAGION_DIR}/off/criteria.txt"
        LIFT_S7_CONTAGION_CRITERIA_ON="${LIFT_S7_CONTAGION_DIR}/on/criteria.txt"
        LIFT_S7_CONTAGION_LL_OFF="${LIFT_S7_CONTAGION_DIR}/off/lift_aot.ll"
        LIFT_S7_CONTAGION_LL_ON="${LIFT_S7_CONTAGION_DIR}/on/lift_aot.ll")
else()
    message(STATUS "lift-s7-contagion: missing clang or execution source (${LIFT_GEN_AGE_EXE}) => generation-time witness half is not linked (synthetic cases still run)")
endif()
add_test(NAME lift-s7-contagion COMMAND lift-s7-contagion)

# =====================================================================================
# I6 · **宿主 call 深度守卫**（`lift-aot-host-depth`；`.tmp/aot-gpr-ssa/s7-poison/design.md` §3.1）
# ★ 判据（红了意味着什么，详见 `tests/host_depth.cpp` 头注）：`HostCallDepth` 的三条 API 语义
#   （未安装 ⇒ 不探测；track ⇒ 只记最深；不跟踪 ⇒ 只守上限）**并且**越限时 loud stop —— 由
#   `tests/cmake/host_depth_check.cmake` 起子进程，断言退出码 = 70 且 stderr 一行点名 depth / EA / limit。
#   ⛔ 只判"退出码非 0"不够（别的崩溃也能非 0）⇒ 四个子串都要求。
# ★ 档位 = **pure**（`add_test` 在最外层）；零资产、毫秒级。
# =====================================================================================
# ★ 只在 `-DLIFT_AOT_HOST_DEPTH_GUARD=ON` 的构建里注册（这条用例要的正是那个探针）：
#   OFF（缺省）⇒ **不注册**（⛔ 不留一个永远 skip 的用例）。落在这个 `if()` 里 ⇒ 按 AGENTS.md §12.4
#   它自动是 `assets` 档（判据 = 注册位置，不是"资产在不在"）。
if(LIFT_AOT_HOST_DEPTH_GUARD)
    add_executable(lift-host-depth tests/host_depth.cpp)
    target_link_libraries(lift-host-depth PRIVATE amayui-runtime)
    target_compile_definitions(lift-host-depth PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
    add_test(NAME lift-aot-host-depth COMMAND ${CMAKE_COMMAND}
             -DFIXTURE=$<TARGET_FILE:lift-host-depth>
             -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/host_depth_check.cmake")
else()
    message(STATUS "lift-aot-host-depth: LIFT_AOT_HOST_DEPTH_GUARD=OFF (default) => I6 probe not compiled, CTest not registered")
endif()

# =====================================================================================
# BUG-24 / `REQ-01M7FS59VTS7X4TGVK6Z7MTKJG`：**跳表项必须可派发 + 表区间内不许有块首**
# （`lift-jmptab-dispatch`）
# ★ 判据（红了意味着什么）：`emulator-lift-gen --jmptab-audit` 的**退出码非 0** —— 审计模式把
#   P-1..P-4 四条**性质**逐张表当场判掉：
#     P-1 `[ea, ea+4n)` 落在同一个可执行节内；
#     P-2 `[ea, ea+4n)` 内**不存在任何已发射块的首 EA**（⇒ 表字节没有被当指令解码）；
#     P-3 每个"在可执行节内 ∧ 能解码"的表项都**可派发**（`dispatch.has(item)`）；
#     P-4 表项无自指（`items_selfref == 0` ∧ `in_section == 1`）。
#   失败时必须能**只靠日志定位到 EA**：不过的性质逐条打到 stderr
#   （`[jmptab/P-2] ea=… 表区间 […] 内有块首 0x…` / `[jmptab/P-3] ea=… 有 N 个表项…不可派发`）。
# ★ 为什么是 `pure` 档：`add_test` 在**最外层**（不嵌进 `if` / `foreach` / `function`）⇒ 默认
#   `ctest` 就跑（AGENTS.md §12.4：档位判据 = 注册位置，⛔ 不建清单文件）。
# ★ 输入只有 `--exe <AGE.EXE>` + `--roots aot/closure.txt`：⛔ 不需要 `--out` / `--pin` / `--table`
#   （审计模式跑 ①–③ + 分区 + D21 到 `dispatch_entries` 定型后**提前返回**，不发射 IR、不写 `.ll`）；
#   ⛔ **不依赖 `LIFT_AGE_LST`**（产品路径不许读 `.lst`，守卫也不许）。
# ★ `COMMAND` 用**裸 target 名**（`emulator-lift-gen`，CMake 会替换成可执行路径）而不是
#   `$<TARGET_FILE:…>`：`tools/test/cmake-test-entry.test.mjs` 的解析器要求 COMMAND 的首 token
#   能映射到 `add_executable` 的源文件（否则"每个 --flag 都在源文件里有字面量"这条守卫判不了）。
# ★ ⛔ 不断言任何当前数字（不写 `tables == 62` / `items == 663`）：判据只有性质 + 退出码。
#   BUG-24 修复前的实测（`--no-jmptab-exclude --no-close-jmptab-items`）：P-2 红在 15 张表
#   （34 个块首）、P-3 红在 5 张表（30 项）—— 这些是**读数**，不是断言（见
#   `.tmp/aot/bug24/impl-report.md`）。
# =====================================================================================
add_test(NAME lift-jmptab-dispatch
    COMMAND emulator-lift-gen --jmptab-audit
            --exe "${LIFT_AOT_AGE_EXE}" --roots "${LIFT_AOT_CLOSURE}")

# =====================================================================================
# D26 的第二条扫描：**可执行节里任意偏移的指令 imm32**（`push imm32` / `mov reg, imm32`）
#
# 判据（红了意味着什么）见 `tests/closure_imm32.cpp` 文件头：
#   ① `0x004F80E0` / `0x00513B90` / `0x0041389A` 三个"只有未对齐 imm32 引用"的入口
#      都必须出现在**候选集**里；② `push` 与 `mov` 两半的输入面计数自洽；
#   ③ `0x004F80E0` 的旧手工根已从 `aot/closure.txt` 删掉（所以派发表里有它只可能来自扫描）；
#   ④ 生成物里真有它：派发表 3 行 `LIFT_AOT_ENTRY(0x…u, …)` + `.ll` 的
#      `define i32 @lift_cc_<EA>(`。
# ★ 守卫与生成器**共用同一份**扫描实现（`src/gen/closure_scan.h`，inline）⇒ 它绿才说明
#   生成器收得到；两处各写一套的话，守卫绿只是"另一份扫描绿"。
# ★ 输入（PE / closure.txt / out/aot 生成物）假定在场；生成物不在场 ⇒ `LIFT_SKIP(77)`。
# ★ 顶层无条件注册 ⇒ **pure** 档（`AGENTS.md` §12.4：判据 = 注册位置）。
# ★ `add_dependencies(… amayui-cli)`：它读的是**产品 target 的生成物**
#   （`lift_table.inc` / `lift_aot*.ll`）。没有这一行时 `cmake --build out --target
#   lift-closure-imm32` 只编守卫 exe ⇒ 读到的可能是变异前的旧表 ⇒ 变异自检**假绿**
#   （本仓 `cli-aot-flags` / `aot-audio-wiring` 的同形坑）。
# =====================================================================================
add_executable(lift-closure-imm32 tests/closure_imm32.cpp)
target_link_libraries(lift-closure-imm32 PRIVATE amayui-runtime)
add_dependencies(lift-closure-imm32 amayui-cli)
add_test(NAME lift-closure-imm32
    COMMAND lift-closure-imm32
            "${LIFT_AOT_AGE_EXE}" "${LIFT_AOT_CLOSURE}"
            "${LIFT_AOT_DIR}/lift_table.inc" "${LIFT_AOT_DIR}")
set_tests_properties(lift-closure-imm32 PROPERTIES SKIP_RETURN_CODE 77)

# =====================================================================================
# 闭包「不切碎 guest 函数」守卫：`emulator-lift-closure --guard <closure> --exe <PE>`
# ★ 判据（红了意味着什么）：closure.txt 里存在**被其它根静态展开覆盖**的 `indirect-entry` 根
#   ⇒ 那不是最小种子，而是"整批提升"旧规则（或类似回归）把函数切碎的产物；exit 1。
#   判据是"被覆盖的 indirect-entry 根 == 0"，⛔ 不是"不得是 call 下一句 / jcc 落点"
#   （那种判据会误杀最小种子：最小种子可以是它们，只要不被其它根覆盖）。
# ★ 只读（不写文件、不依赖 out/aot 生成物），输入 = PE + 入库的 aot/closure.txt；
#   `--guard` / `--exe` 的分派在 `src/gen/closure_build.cpp` 里。
# ★ 顶层无条件注册 ⇒ pure 档（AGENTS.md §12.4：判据 = 注册位置）。
# =====================================================================================
add_test(NAME lift-closure-unsplit
    COMMAND emulator-lift-closure --guard "${LIFT_AOT_CLOSURE}" --exe "${LIFT_AOT_AGE_EXE}")

# =====================================================================================
# AOT 音频接线 S0–S2：**定档谓词 + 参数面**（pure）与**真音频设备档**（配置期 opt-in）
#
# ★ ① `aot-audio-flags`：纯头 `runtime/audio_policy.h` 的判据（S0 真值表 / S1 值域）
#   + `AudioEngine::configure` 的静音门与 dump 提升 + 缺省档 begin/end 是 no-op。
#   输入只有"自造字节的 Machine 夹具"（`tests/audio.cpp` 同一种 `initBare`/`prepareStack`），
#   ⛔ 不读 LFS / 安装树、⛔ 不碰 SDL 设备 ⇒ `add_test` 在**最外层**（§12.4 判据 = 注册位置）。
# ★ ② `audio-sdl-device`：只在"这台机器真有音频设备"时才该跑。本机可能没有（无桌面 / 远程会话 /
#   服务账号）⇒ **配置期 opt-in**（`if(DEFINED ENV{LIFT_AUDIO_SDL_DEVICE})`，档位 = assets，§12.4）
#   + 运行期 `LIFT_SKIP(77)`（CMake 侧 `SKIP_RETURN_CODE 77`）。
#   ⛔ 不要把它挪到最外层"让默认 ctest 也跑一下"：那会在没有声卡的机器上变成一条**永远 skip**
#   的用例（§14.5 的口径：缺输入的症状不该被"看起来跑了"掩盖）。
#   打开方式：`$env:LIFT_AUDIO_SDL_DEVICE=1; cmake --preset windows-x64`，之后
#   `ctest --test-dir out -R audio-sdl-device --output-on-failure`。
# =====================================================================================
add_executable(lift-aot-audio-flags tests/aot_audio_flags.cpp)
target_link_libraries(lift-aot-audio-flags PRIVATE amayui-runtime)
add_test(NAME aot-audio-flags COMMAND lift-aot-audio-flags)

# ---- `--sound` / `--audio` / `--audio-dump` 的**接线**（洞 4/5/6/7 的机械判据）-------------
# ★ 判据 = **引擎自己打的读数**（`audio     : … muted=0|1`）+ WAV 的结构，⛔ 不是 `kAotSoundNotice`
#   那句文案（旧 `cli-aot-flags` 的 `sound-accepted-with-once-notice` 只断言自己的文案 ⇒ 自证式）。
#   判据清单与"红了意味着什么"见 `tests/aot_audio_wiring.cpp` 的文件头；核心一条：
#   **删掉 `entry/main.cpp` / `AotHost::configureAudio` 里 `--sound` 的接线 ⇒ 这条用例红**。
# ★ 为什么是**真 run**（4 次 `--max-frames 5`，本机 CTest 读数 2.1 s）：那三段是接线，纯夹具只钉得住最后一段
#   （`aot-audio-flags` 的 ③ 已钉 `AudioEngine` 自己）。
# ★ 缺 GPU / 缺生成物 / 缺执行源 ⇒ `LIFT_SKIP(77)`（CMake 侧 `SKIP_RETURN_CODE 77`）；
#   ⛔ 不挪到 `if()` 里当"只在有资产时才注册"——那会让"这台机器上它从不证明任何事"变成静默事实。
add_executable(lift-aot-audio-wiring tests/aot_audio_wiring.cpp)
target_link_libraries(lift-aot-audio-wiring PRIVATE amayui-runtime lift-test-support)
# ★ 守卫**通过子进程**跑产品 exe ⇒ 必须声明这条依赖：否则 `cmake --build out --target
#   lift-aot-audio-wiring`（变异自检 `buildTarget` 的用法）只重建守卫 exe、产品 exe 停在**变异前**
#   ⇒ 变异施加了却读的是旧二进制 ⇒ 那条变异条目会**假绿**（本仓 `cli-aot-flags` 的同形坑）。
add_dependencies(lift-aot-audio-wiring amayui-cli)
add_test(NAME aot-audio-wiring
    COMMAND lift-aot-audio-wiring $<TARGET_FILE:amayui-cli> "${AGE_SECTFIX_EXE}")
set_tests_properties(aot-audio-wiring PROPERTIES SKIP_RETURN_CODE 77)

# ---- M0：AOT HUD 的端到端（真子进程 + 窗口截图 + guest 帧对照）---------------------------
# ★ `--overlay` 已于 2026-11-28 删除：判据改成 `--present window --present-hidden --plugin hud
#   --max-frames 2` ⇒ exit 0；窗口截图在**画布原点**出现 HUD 底色；同一命令不带 `--plugin hud`
#   ⇒ 那个像素是 guest 色；`--dump-frame` 两次逐字节相同（⛔ UI 不进 guest 后缓冲）；
#   stderr 里 `[overlay]` / `[ui]` 至多一条（一次性收口行允许）。
#   旧参数 `--overlay` ⇒ **未知参数 exit 2**（与其它已删 flag 同形）。
# ★ 缺 GPU / 生成物 / 执行源 / 宿主字体 ⇒ 测试体自己 `LIFT_SKIP(77)`；`add_test` 在最外层
#   ⇒ 档位 = pure（`AGENTS.md` §12.4：输入假定在场，缺了不改变档位）。
# ★ 子进程 spawn 产品 exe ⇒ 必须带 `add_dependencies`（否则 `--target lift-aot-overlay` 只重建
#   守卫 exe，产品 exe 停在变异前 ⇒ 变异自检假绿；同形坑见 `aot-audio-wiring`）。
#   ★ C2b-2 追加一条 `plugin-render-window`：`--plugin`（有 render）+ 窗口档 ⇒ 插件被接进叠层
#     host、display list 上屏。夹具路径由下面这行注入（与 `lift-plugin-runtime` 同一份目录）。
add_executable(lift-aot-overlay tests/aot_overlay.cpp)
target_link_libraries(lift-aot-overlay PRIVATE amayui-runtime)
target_compile_definitions(lift-aot-overlay PRIVATE
    LIFT_PLUGIN_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_fixtures")
add_dependencies(lift-aot-overlay amayui-cli)
add_test(NAME aot-overlay
    COMMAND lift-aot-overlay $<TARGET_FILE:amayui-cli> "${AGE_SECTFIX_EXE}" "${LIFT_STRESS_GAME_DIR}")
set_tests_properties(aot-overlay PROPERTIES SKIP_RETURN_CODE 77)

# ---- AOT 令牌摘要（`REQ-01M7JFEA7J8AWQHPXTW6GB41H0` 的判据 3）：**真 run** 的接线守卫 ----------
# ★ 判据：`--profile --max-frames 1` ⇒ stdout 恰好一行 `token     : violations=<n> max-concurrent=<m>`
#   （`first=` 只在 n != 0 时出现）；缺省档（不给 `--profile`）⇒ 那一行与 Phase-0 四行**都不出现**，
#   但 `frames    : 1` 在场。红了意味着：AOT 不再 `guestToken().arm(...)` / 摘要那条读数被删 /
#   它越过了 `phase0Enabled()` 闸门（缺省档 stdout 逐字不变被破坏）。
# ★ ⛔ 不断言 `violations==0`：2026-11-19 实测 AOT 真跑是 2（`first=GuestHeap::free`，另一个缺陷
#   `REQ-01M7SAHRTGZ760B35CQXASXT0R`）。那条进需求单，⛔ 不在这里改弱或归零。
# ★ 顶层无条件注册 ⇒ **pure** 档（§12.4 判据 = 注册位置；输入假定在场，缺了测试体 `LIFT_SKIP(77)`）。
# ★ 子进程 spawn 产品 exe ⇒ 必须 `add_dependencies`（否则 `--target lift-aot-token-summary` 只重建
#   守卫 exe，产品 exe 停在变异前 ⇒ 变异自检假绿；同形坑见 `aot-audio-wiring` / `aot-overlay`）。
add_executable(lift-aot-token-summary tests/aot_token_summary.cpp)
target_link_libraries(lift-aot-token-summary PRIVATE amayui-runtime)
add_dependencies(lift-aot-token-summary amayui-cli)
add_test(NAME aot-token-summary
    COMMAND lift-aot-token-summary $<TARGET_FILE:amayui-cli> "${LIFT_STRESS_GAME_DIR}"
            "${AGE_SECTFIX_EXE}")
set_tests_properties(aot-token-summary PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

if(DEFINED ENV{LIFT_AUDIO_SDL_DEVICE})
    add_executable(lift-audio-sdl-device tests/audio_sdl_device.cpp)
    target_link_libraries(lift-audio-sdl-device PRIVATE amayui-runtime)
    add_test(NAME audio-sdl-device COMMAND lift-audio-sdl-device)
    set_tests_properties(audio-sdl-device PROPERTIES SKIP_RETURN_CODE 77)
endif()

# =====================================================================================
# GPU 路线 P0/P1 · D3DX effect（RT_RCDATA 字节 + `D3DXCreateEffectFromResourceA` + ID3DXEffect 9 槽）
# ★ 实现 = `src/win32-shim/d3dx9_effect.cpp`（读 RT_RCDATA 走 `X86::image` 的**既有** PeResources；
#   ⛔ 不新写 PE 解析、⛔ 不从 guest 可写内存重解析）。取法与"为什么是确定的"见该文件头。
# ★ CTest 顶层无条件注册 ⇒ pure 档（§12.4 判据 = 注册位置）。语料路径由 CMake 注入；缺了由用例
#   自己判（caps 映射 / 自造 PE 的响亮停两条**不读语料**；4 份字节 / COM 面两条 SKIP 77）。
# ★ 变异清单条目见 `tools/mutate-check.mjs` 的 `--match 'd3dx9_effect'`（资源读取器 id 改坏 ⇒ 红）。
# ★ 实现已**无条件**加进 runtime（`src/CMakeLists.txt`）；这里只注册 CTest。
#   ⛔ 不要把 effect 源放回 `if(LIFT_BUILD_TESTS)`：tests OFF 的体验版会在链接
#      `amayui-cli` 时 undefined（2026-11-18 实测）。
# =====================================================================================
add_executable(lift-d3dx9-effect tests/d3dx9_effect.cpp)
target_link_libraries(lift-d3dx9-effect PRIVATE amayui-runtime)
add_test(NAME d3dx9-effect COMMAND lift-d3dx9-effect)
set_tests_properties(d3dx9-effect PROPERTIES
    ENVIRONMENT "LIFT_AGE_EXE=${AGE_SECTFIX_EXE}" SKIP_RETURN_CODE 77)

endif() # LIFT_BUILD_TESTS


# ★ `ui-script-quickjs`：语言无关脚本适配器的 pure 判据（沙箱 / 预算 / api / readings /
#   error / entry）。**顶层**注册 ⇒ pure 档（AGENTS.md §12.4：判据 = 注册位置）。
#   ★ 外面这层 `if(LIFT_BUILD_TESTS)` 只包**测试 target 本身**（`OFF` 的语义 = 不编测试 target，
#     与文件顶部的开关一致）；`cmakeTestTier()` 对"唯一条件 `if(LIFT_BUILD_TESTS)`"是**透明**的
#     （`tools/lib/ledger.mjs:718`）⇒ 档位仍是 pure，不是 assets。
#   ★ quickjs 子目录与 runtime 的 `PUBLIC lift-qjs` 在 `src/CMakeLists.txt`：
#     产品构建（tests OFF）照样编脚本内核并链进 exe。
# ★ 变异：`tools/mutate-check.mjs` 的 `ui-script-quickjs-fn-ctor` 删掉
#   `script_quickjs.cpp` 里对 `Function.prototype.constructor` 的清除 ⇒ 本用例当场红。
if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-script-quickjs tests/ui_script_quickjs.cpp)
    target_link_libraries(lift-ui-script-quickjs PRIVATE amayui-runtime)
    add_test(NAME ui-script-quickjs COMMAND lift-ui-script-quickjs)
endif()

# =====================================================================================
# B · HUD 迁到**外置脚本**（`scripts/ui/hud.js`，QuickJS 同步产出 display list）
# ★ 为什么脚本**外置**（用户 2026-11-18 裁决）：JS 是**用户可自行发挥的 feature**，
#   `scripts/ui/ui.d.ts` 随发行分发 ⇒ ⛔ 不把 `hud.js` 编进 exe（否则用户改了也不生效）。
#   解析顺序（2026-11-28 起 = 保留 id `hud` 的 `--plugin hud` 解析；`--overlay` 已删除）：
#     ① `<exe 所在目录>/scripts/ui/hud.js`（发行布局；`entry/main.cpp` 从 argv[0] 取目录来解析）
#     ② `LIFT_UI_SCRIPT_DIR/hud.js`（**开发回退**，`src/CMakeLists.txt` 注入的源码树路径；S2 起由
#        `src/plugin/plugin_search.cpp` 解析 —— `SdlWindow::loadUiScript` 那条开发回退只留给
#        直接构造 `SdlWindowOptions` 的测试）
#     ③ 都不在 ⇒ **启动硬错**（err 点名试过的两个路径，⛔ 不静默回退空 HUD）
#   ⇒ `scripts/ui/hud.js` 是**运行时读**的文件：改它**不需要重编**（只重跑）。
# ★ S3：`--ui <path>` 已从 CLI 面删除（⇒ 未知参数 exit 2）；装载点只剩 `--plugin <id|path>`。
#   2026-11-28：`--overlay` 也删除了 —— HUD 就是一个普通插件，显式 `--plugin hud` 装载。
# =====================================================================================

# ★ `ui-hud-script`：默认 HUD 脚本（`scripts/ui/hud.js`）的**内容 / 版式判据** —— 行序（mouse / script /
#   fps / worst / 状态行，D4 删掉 `frame`）、⛔ 没有 raster / present 两行、颜色精确值、
#   缺省项整行省略、面板贴左 + 垂直居中、PROFILE 默认隐藏 + F9 切换。
#   ★ **设置入口已于 2026-12-09 废弃**：本用例同时判"没有 `settings…` 行 / 没有 `key:"settings"` 的
#   透明命中区 / 没有 `settings: …` 状态行"（`hud.js` 的 `SETTINGS_ENABLED=false`）；设置页打开/关闭与
#   "打不开"文案的用例已随入口删除（`settings-page.js` 仍由 `ui-settings-page` 单独判）。
#   直接读 `LIFT_UI_SCRIPT_DIR "/hud.js"` ⇒ 改脚本就会让这条用例看见（改错 ⇒ 红）。
#   **顶层** `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ pure 档（AGENTS.md §12.4）。
#   缺宿主字体 ⇒ 用例自己 `LIFT_SKIP(77)`（`SKIP_RETURN_CODE 77`）。
# ★ 变异：`tools/mutate-check.mjs` 把 `y = round((720 - panelH) / 2)` 改成 0 ⇒ 本用例的居中几何断言当场红。
if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-hud-script tests/ui_hud_script.cpp)
    target_link_libraries(lift-ui-hud-script PRIVATE amayui-runtime)
    add_test(NAME ui-hud-script COMMAND lift-ui-hud-script)
    set_tests_properties(ui-hud-script PROPERTIES SKIP_RETURN_CODE 77)
endif()

# =====================================================================================
# E · `game.local_frames()`（帧列表 / 栈顶脚本名）
# ★ 语义真源 = `docs/03-emulator/ui-frames.md`（C1–C14 已证 / U1–U8 未证）：
#   活动 = `record+0x00 != 0` 且已提交；`top = (slot == cur)`；顺序 = top-first
#   （`cur` 若活动第一，其余按槽号降序；最小版**不走 parent 链**）。
# ★ 落点：`src/runtime/engine_frames.{h,cpp}`（`EngineFrameSource`，只读 guest）+
#   `src/ui/script.h` 的 `UiFrameInfo` / `UiFrameSource` + `script_quickjs.cpp` 的**方法**注入
#   （`game` 上唯一不用 getter 的属性）+ `PresentSink::setUiFrameSource`（非 owning 指针）。
# ★ `ui-frames`：**顶层** `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ pure 档
#   （AGENTS.md §12.4：判据 = 注册位置）。夹具 = 裸 `GuestMemory` + `MarkerSampler` 合成 Engine，
#   ⛔ 不依赖游戏安装 / LFS / 真实窗口。
# ★ 变异：`tools/mutate-check.mjs` 末尾那条把 `top = (slot == cur)` 改成 `top = false` ⇒ 本用例红。
# =====================================================================================

if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-frames tests/ui_frames.cpp)
    target_link_libraries(lift-ui-frames PRIVATE amayui-runtime)
    add_test(NAME ui-frames COMMAND lift-ui-frames)
endif()

# =====================================================================================
# G · UI 脚本层的 ES module（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 2 前半）
# ★ 判据 = `tests/ui_script_modules.cpp`：相对 import / 嵌套 / 拒绝 bare + 绝对 + `data:` +
#   `..` 逃逸 / module 顶层抛错不被吞 / classic 路径不变 / 缓存 / 混合 load（见该文件头的 ①–⑩）。
# ★ 夹具 = `tests/ui_modules/`（跟着测试走；⛔ 不是发行的 `scripts/ui/`；切片 2 后半才放发行件）。
#   绝对路径由 CMake 注入（`LIFT_UI_MODULES_DIR`），用例不依赖 ctest 的 cwd。
# ★ **顶层** `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ pure 档（AGENTS.md §12.4）。
# ★ 变异：`tools/mutate-check.mjs` 末尾那条把 module 求值的 rejection 检查改成恒 false
#   ⇒ module 顶层的异常被静默吞掉 ⇒ 本用例当场红。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-script-modules tests/ui_script_modules.cpp)
    target_link_libraries(lift-ui-script-modules PRIVATE amayui-runtime)
    target_compile_definitions(lift-ui-script-modules PRIVATE
        LIFT_UI_MODULES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_modules")
    add_test(NAME ui-script-modules COMMAND lift-ui-script-modules)
endif()

# =====================================================================================
# F · `emulator-lift-gen` 的输出字节恒为 ASCII（构建期工具 ⇒ 构建日志的编码不可知）
# ★ 不变量：`lift-gen` 在**不依赖资产**的入口路径上（`--help` / 参数错误 / skip），stdout +
#   stderr 的每个字节都 < 0x80。红了 ⇒ ninja 捕获回放 / 管道 / 重定向消费者按本地码页解码就是
#   乱码（本单的缺陷面：构建期 UTF-8 被 936 解）。
# ★ 为什么是**运行时**守卫（而不是扫 `lift_gen.cpp` 的字面量）：断言的是**字节**，不是源码形状；
#   源码里写 ASCII 但经 `%s` 带进非 ASCII 时扫描看不出来。重定向走**文件**（⛔ 不用管道：
#   本仓有 `spawn EPERM` 先例）。
# ★ 不读 AGE.EXE / LFS / 安装树 ⇒ 顶层 `if(LIFT_BUILD_TESTS)` 注册 = **pure** 档
#   （AGENTS.md §12.4：判据 = 注册位置）。
# ★ `add_dependencies(... emulator-lift-gen)` 是**变异不会假绿**的前提：本用例 spawn 的是产品
#   exe（`$<TARGET_FILE:...>`）⇒ `cmake --build --target lift-gen-ascii-output` 必须把它一起重建，
#   否则变异（改回中文）落在产品 TU 里、守卫跑的是变异前的二进制。
# ★ 变异：`tools/mutate-check.mjs` 的 `gen-ascii-output-help-cjk` 把 usage 首行改回中文 ⇒ 本用例红。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-gen-ascii-output tests/lift_gen_ascii_output.cpp)
    target_link_libraries(lift-gen-ascii-output PRIVATE amayui-runtime)
    add_dependencies(lift-gen-ascii-output emulator-lift-gen)
    add_test(NAME gen-ascii-output COMMAND lift-gen-ascii-output $<TARGET_FILE:emulator-lift-gen>)
endif()

# =====================================================================================
# G · `D3DPRESENT_PARAMETERS.PresentationInterval` 的白名单（不变量：只接受 IMMEDIATE）
#
# ★ 不变量：`0x80000000 (D3DPRESENT_INTERVAL_IMMEDIATE)` 通过；`0 / 1 / 2 / 4 / 8 / 其余任意值`
#   全拒（裁决 2026-11-19 · `REQ-01M7QVQR3ENQW3ZWNR4VFTPYJY`）。红了意味着：我们把 guest 的
#   "等 vblank" 请求静默当成 IMMEDIATE 放行了（真机会被 vblank 挡住、我们会跑得更快），
#   或者白名单本身被改成了别的值 —— 两种都是**静默的背离**，没有运行时症状。
# ★ 判据是纯函数（`runtime/d3d9.h` 的 `presentIntervalSupported`）⇒ 不读 AGE.EXE / LFS /
#   安装树 ⇒ 顶层 `if(LIFT_BUILD_TESTS)` 注册 = **pure** 档（AGENTS.md §12.4：判据 = 注册位置）。
# ★ 变异：`tools/mutate-check.mjs` 末尾那条把判定改成恒真（`return true`）⇒ 本用例当场红。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-present-interval tests/present_interval.cpp)
    target_link_libraries(lift-present-interval PRIVATE amayui-runtime)
    add_test(NAME present-interval COMMAND lift-present-interval)
endif()

# =====================================================================================
# H · script global 的 **typed 读写**（`runtime/script_globals.{h,cpp}` = AGE 引擎层）
#
# ★ 不变量：`global-get` / `global-set` 的「寻址 + ENC/DEC + 类型编码」只有**一份**实现，且它在
#   `src/runtime/` 的 **AGE 引擎层**（控制层与将来的 QJS 侧共用同一份；⚠ 是否被其它 AGE 作品复用
#   = 待证，本模块只承诺"可替换"）。⛔ 不焊在控制层、⛔ 不依赖 quickjs。
#   红了意味着：int 槽里被写成了**明文**（引擎 DEC 出来是垃圾 ⇒ "写了但没生效"）、或 id 越界被静默
#   放过、或十六进制口径退回"自动识别十进制"（`0xB1B6` 的歧义回来）。
# ★ **顶层** `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ pure 档（AGENTS.md §12.4）。
#   夹具 = 裸 `GuestMemory` + 假 Engine / 假池基址 / 假 key，⛔ 不读游戏安装 / LFS / 不起 socket。
# ★ 变异：`tools/mutate-check.mjs` 末尾两条 ——
#   ① `script-globals-int-enc-plaintext`：ENC → 明文写 ⇒ 往返用例红；
#   ② `control-global-hex-only`：十六进制解析改回自动识别十进制 ⇒ 十进制拒绝用例红。
# =====================================================================================

if(LIFT_BUILD_TESTS)
    add_executable(lift-control-globals tests/control_globals.cpp)
    target_link_libraries(lift-control-globals PRIVATE amayui-runtime)
    add_test(NAME lift-control-globals COMMAND lift-control-globals)
endif()

# =====================================================================================
# I · UI 的**命中原语 / 捕获路由**（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 2 后半）
#
# ★ 裁决：C++ 只做原语 —— `key` 挂在 `ui.rect` 上（⛔ 没有 C++ `ui.button`，⛔ 没有 JS 的
#   `ui.hit` 模块）；按钮外观 / 布局 / 状态 / 主题全在发行件 `scripts/ui/kit.js`。
#   落点 = `src/ui/hit.{h,cpp}`（纯状态机）+ `src/ui/raster.cpp` 的 `resolveRectPixels` /
#   `drawsBefore`（命中区与 `rasterize` **同一份**算术）+ `src/ui/script.h` 的三个只读读数
#   （click 一次性 / hover / active）+ `src/ui/script_quickjs.cpp` 的 getter 与 `ui.rect` 的 key。
# ★ 判据（顶层 `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ pure 档，AGENTS.md §12.4）：
#   · `ui-hit`          逆序命中 / resolved rect 边界（1 px 内/外）/ 无成功帧不命中 / key 为空不可命中；
#   · `ui-click-router` down 吞+capture / up 无条件吞 / 同 rect 抬起才发 click / 拖出取消 /
#                       motion·wheel·右键放行 / 新 down 清 capture / click 一次性；
#   · `ui-kit-script`   经**现有 module loader** 加载发行件 `scripts/ui/kit.js`，断言 Button 的
#                       idle / hover / active 三态（display list + hit list 的形状），⛔ 不靠截图。
#   ★ `ui-script-quickjs` 增 `key-on-rect`：`ui.rect({key})` → 命中表；`game.click` 一次性；
#     `game.hover` / `game.active` 只读。
# ★ 变异（`tools/mutate-check.mjs` 末尾四条，都带 `buildTarget`）：
#   ① 命中改正序 ⇒ `ui-hit` 红；② 捕获时 up 未吞 ⇒ `ui-click-router` 红；
#   ③ click 消费后不清 ⇒ `ui-click-router` 红；④ kit 的 hover 高亮分支失效 ⇒ `ui-kit-script` 红。
# =====================================================================================

if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-hit tests/ui_hit.cpp)
    target_link_libraries(lift-ui-hit PRIVATE amayui-runtime)
    add_test(NAME ui-hit COMMAND lift-ui-hit)

    add_executable(lift-ui-click-router tests/ui_click_router.cpp)
    target_link_libraries(lift-ui-click-router PRIVATE amayui-runtime)
    add_test(NAME ui-click-router COMMAND lift-ui-click-router)

    add_executable(lift-ui-kit-script tests/ui_kit_script.cpp)
    target_link_libraries(lift-ui-kit-script PRIVATE amayui-runtime)
    add_test(NAME ui-kit-script COMMAND lift-ui-kit-script)
endif()

# =====================================================================================
# J · D3DXSprite 的混合：因子来自**设备渲染状态**，且 `Begin(ALPHABLEND)` 像真 D3DX 那样设/恢复
#     （`REQ-01M7R1ABAP86QVMNBZ5S4EDKD5` + `REQ-01M7R3YPQPNPBZ327H89Q8RTEE`）
#
# ★ 不变量：
#   ① `ID3DXSprite::Begin` 的 `ALPHABLEND` 位**只决定开不开**混合；因子 / op / separate-alpha
#      一律来自 `D3DRS_SRCBLEND` / `DESTBLEND` / `BLENDOP`（与 fixed-function 同一份读法
#      `d3d9::readBlendState` + 同一份映射 `gpuBlendStateFor`）。
#   ② 真 D3DX 的 `Begin(ALPHABLEND)` **自己**把 `ALPHABLENDENABLE=1` / `SRCBLEND=SRCALPHA` /
#      `DESTBLEND=INVSRCALPHA` 写进设备、`End` 恢复（`Flush` 不恢复）。
#   红了意味着：引擎的加性（`SRCALPHA / ONE`）被当成别的混合（缺省 `SrcAlpha / InvSrcAlpha`
#   会把一颗 sprite 的（几乎全黑的）背景不透明地盖成黑块 = SAVE05 的 120×120 黑框），**或**
#   普通批次读到引擎残留的 `ONE / ZERO`（透明黑 texel 写进后缓冲 = 走廊 / 对话框底板变黑）。
#   ★ 措辞纪律：这件事**与影片没有关系**；同帧的 dshow 影片只是相关读数（强相关、未直读）。
# ★ 判据见 `tests/d3dx9_sprite_blend.cpp`：纯映射（加性 / ALPHABLEND=0 / separate alpha
#   三态 / 表达不了 ⇒ false+why）+ **Begin/End 接管与恢复**（Begin 后 1/5/6，End 逐字回原值，
#   第二次可重复）+ **像素回归**（16×16 透明黑底 + 红点 ⇒ 背景一个 texel 都不许变黑）+
#   **接线**（引擎在 Begin 之后写 5/2 ⇒ 仍是加性；表达不了时**不入队**且账本 skipped 涨）。
# ★ 夹具只建裸 `Machine` + 假 `GpuRaster`（⛔ 不要 SDL / GPU 设备）⇒ 顶层 `if(LIFT_BUILD_TESTS)`
#   注册 = pure 档（AGENTS.md §12.4：判据 = 注册位置）。
# ★ 变异：`tools/mutate-check.mjs` 末尾 `sprite-begin-alphablend-state-writes` 把 `Begin` 里那三句
#   状态写禁掉 ⇒ 本用例的"接管与恢复"与"像素回归"当场红。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-d3dx9-sprite-blend tests/d3dx9_sprite_blend.cpp)
    target_link_libraries(lift-d3dx9-sprite-blend PRIVATE amayui-runtime)
    add_test(NAME d3dx9-sprite-blend COMMAND lift-d3dx9-sprite-blend)
endif()

# =====================================================================================
# H · 系统剪贴板（`REQ-01M7QF01A00F9946DX0GPH23JQ` 切片 3）
# ★ 落点：`src/runtime/clipboard.{h,cpp}`。头是 **SDL-free** 声明（`aot_host.cpp` include 它，
#   而 AOT 臂从不直接碰 SDL 类型）；唯一 include `<SDL3/SDL_clipboard.h>` 的 TU 是 `.cpp`。
# ★ 为什么不新增依赖：`amayui-runtime` 已经 `PUBLIC SDL3::SDL3` ⇒ 所有 pure CTest
#   本来就在链 SDL；本文件不改变任何 target 的链接面。
# ★ 没有默认档守卫能红（系统剪贴板不进 CTest）⇒ `tools/mutate-check.mjs` **不**为本文件加条目
#   （做了也是假绿；理由写进 `.tmp/overlay-profile/slice3-report.md`）。
# =====================================================================================

# =====================================================================================
# I · C2a：QJS 单插件运行时（`--plugin`）的适配器 + 两条判据
#
# 合同：`docs/03-emulator/plugin-runtime.md` §4.1（分层）/ §5 C2（判据）；裁决
#       `.tmp/plugin-runtime/c2-decisions.md`（D-C2-1 / D-C2-2 / D-C2-5 / D-C2-9 / D-C2-10）。
#
# ★ 落点（全部**新增**文件；`src/plugin/**` 是适配层，⛔ 不 include `quickjs.h`、⛔ 不调
#   `input::` / `writeGlobal`）：
#   · `src/plugin/guest_read.{h,cpp}`   —— `EngineRead::globalGet` 的生产实现（`readGlobal`）
#   · `src/plugin/plugin_host.{h,cpp}`  —— `ReadPointObserver` + `PluginCallHost`
#   · `src/runtime/read_point.h`        —— 读点观察者（核心面；已进 `core-shape` 白名单）
# ★ `plugin-runtime`（**顶层** `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 透明 ⇒ **pure** 档）：
#   纯 QJS + 假 guest 内存 + 假读数源，⛔ 不需要游戏安装 / GPU / 真窗口。
# ★ `plugin-headless`（顶层 + `SKIP_RETURN_CODE 77`）：真子进程跑 `--present headless --plugin …`。
#   缺安装树 / GPU / 生成物 ⇒ 用例自己 `LIFT_SKIP(77)`（输入假定在场，缺了**不**改变档位）。
#   子进程 spawn 产品 exe ⇒ 必须 `add_dependencies`（否则 `--target lift-plugin-headless` 只重建
#   守卫 exe，产品 exe 停在变异前 ⇒ 变异自检假绿；同形坑见 `aot-overlay` / `aot-audio-wiring`）。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    # ★ C2c：`LIFT_PLUGIN_LIB_DIR` = **库**目录（`scripts/plugins/lib`）。QJS 的相对 import 按
    #   文件自身路径解析，允许边界 = **plugin 根**（settings 所在目录）⇒ `routes/` 里的入口用
    #   `../lib/…`（2026-11-28 插件布局 v2）；`tests/plugin_fixtures/*` 不在该根下 ⇒ 只能 import
    #   它自己目录里的文件（`imports-settings.js` 走的是 plugin 根里的 `settings.ts`，仍在边界内）。
    #   ★ 路由入口在 `scripts/plugins/routes/`（id = 文件名 stem）；纯库在 `lib/`。
    #   ⛔ 不复制文件、不另开 lib 子目录。
    # ★ `LIFT_SAVES_DIR`（只给 e2e）：`saves/` 是**只读**复现素材 ⇒ 测试把需要的存档**复制**进
    #   `.tmp/` 下的私有 `--appdata`（照 `apps/emulator-lift/tools/clean-appdata.sh`），⛔ 不就地写。
    add_executable(lift-plugin-runtime tests/plugin_runtime.cpp)
    target_link_libraries(lift-plugin-runtime PRIVATE amayui-runtime)
    target_compile_definitions(lift-plugin-runtime PRIVATE
        LIFT_PLUGIN_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_fixtures"
        LIFT_PLUGIN_LIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scripts/plugins/lib")
    add_test(NAME plugin-runtime COMMAND lift-plugin-runtime)

    # ---- `plugin-resolve`：`--plugin <id|path>` 的**纯解析器**（S1，pure）--------------------
    # ★ 判据（详 `tests/plugin_resolve.cpp` 文件头）：id 语法正/反例 · 路径形式（`.js` / `a\b` /
    #   绝对路径 / 空串）· 根顺序（exe 优先 / dev 回退）· 两根都命中 ⇒ Ambiguous 列全部 ·
    #   0 命中 ⇒ 列出每个候选 · 大小写（平台分支显式）· 空根跳过。
    # ★ **顶层无条件注册 ⇒ pure 档**（`AGENTS.md` §12.4 判据 = 注册位置；`cmakeTestTier()` 把外层
    #   `if(LIFT_BUILD_TESTS)` 当透明）。只碰 `temp_directory_path()` 下的注入目录，零 exe / GPU / 资产。
    add_executable(lift-plugin-resolve tests/plugin_resolve.cpp)
    target_link_libraries(lift-plugin-resolve PRIVATE amayui-runtime)
    add_test(NAME plugin-resolve COMMAND lift-plugin-resolve)

    # ---- `plugin-index`：随包清单 / 用户目录 / `plugins.disabled` 的**纯决策**（C1b，pure）--------
    # ★ 判据（详 `tests/plugin_index.cpp` 文件头）：合法 / 空清单 · 坏 schema · 重复 id · `hud` ·
    #   entry 越界（`..` / 绝对 / 反斜杠 / 不在 `resources/plugins/`）· 缺件 · sha 不符 ·
    #   **未列出的文件不出现**（清单是唯一枚举面）· `enabledBundledEntries`（全启用 / 禁一项 /
    #   未知 id / 重复）· 用户目录只列允许扩展名且不递归。
    # ★ 只碰 `temp_directory_path()` 下的注入目录，零 exe / GPU / 资产 ⇒ 顶层注册 = pure 档。
    add_executable(lift-plugin-index tests/plugin_index.cpp)
    target_link_libraries(lift-plugin-index PRIVATE amayui-runtime)
    add_test(NAME plugin-index COMMAND lift-plugin-index)

    # ---- `plugin-appdata`：`ctx.appdata.stat` 的**只读 / appdata-only** 判据（pure）----------
    # ★ 判据（详 `tests/plugin_appdata.cpp` 文件头）：文件 / 目录 / 缺失 / `..` / 绝对路径 / NUL /
    #   空串 / 无 appdata 七条 + 符号链接逃逸（能建就测，建不了在输出里说明并跳过那一条）。
    # ★ 只碰宿主临时目录（零游戏安装 / 零 GPU / 零真窗口）⇒ 顶层无条件注册 = pure 档。
    add_executable(lift-plugin-appdata tests/plugin_appdata.cpp)
    target_link_libraries(lift-plugin-appdata PRIVATE amayui-runtime)
    add_test(NAME plugin-appdata COMMAND lift-plugin-appdata)
    # 符号链接建不出来（无开发者模式 / 权限）⇒ 用例 `LIFT_SKIP`（77）⇒ CTest 记 skipped，⛔ 不静默绿。
    set_tests_properties(plugin-appdata PROPERTIES SKIP_RETURN_CODE 77)

    # ---- `plugin-config`：`ctx.config` 的**文件形状 / 值 / 持久化**判据（pure）------------------
    # ★ 判据（详 `tests/plugin_config.cpp` 文件头）：往返 / 未知键保留 / 域自动创建 / 坏 JSON ⇒
    #   装载失败（exit 2 的判据面）/ 顶层形状 / 域值形状 / 保留名 / 上限 / 无 appdata /
    #   只读回执 / 回调末 flush / 同 appdata 二次装载读到。只碰宿主临时目录 ⇒ 顶层无条件注册。
    add_executable(lift-plugin-config tests/plugin_config.cpp)
    target_link_libraries(lift-plugin-config PRIVATE amayui-runtime)
    add_test(NAME plugin-config COMMAND lift-plugin-config)
    # 只读文件探针在"文件系统不把只读位当不可写"的环境（如 root）不可判定 ⇒ LIFT_SKIP（77）。
    set_tests_properties(plugin-config PROPERTIES SKIP_RETURN_CODE 77)

    # ---- `plugin-patch-index`：`ctx.patch` 的索引加载 / 查询 / 失败口径（B 片，pure）------------
    # ★ 判据（详 `tests/plugin_patch_index.cpp` 文件头）：manifest 白名单 · 懒加载 · 有效
    #   lookup/group（含 furigana / 空页）· pos 不在 · 脚本不在 manifest · 坏 JSON / 缺文件 ⇒
    #   整份不可用 + reason 点名文件 · 坏 manifest / 缺 dir / 路径注入。
    # ★ 只用 `tests/plugin_fixtures/adv-index/` 的小索引 + 宿主临时目录 ⇒ **⛔ 不依赖 `dist/`**；
    #   顶层无条件注册 = pure 档（`AGENTS.md` §12.4）。
    add_executable(lift-plugin-patch-index tests/plugin_patch_index.cpp)
    target_link_libraries(lift-plugin-patch-index PRIVATE amayui-runtime)
    target_compile_definitions(lift-plugin-patch-index PRIVATE
        LIFT_PLUGIN_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_fixtures")
    add_test(NAME plugin-patch-index COMMAND lift-plugin-patch-index)

    add_executable(lift-plugin-headless tests/plugin_e2e.cpp)
    target_link_libraries(lift-plugin-headless PRIVATE amayui-runtime lift-test-support)
    add_dependencies(lift-plugin-headless amayui-cli)
    target_compile_definitions(lift-plugin-headless PRIVATE
        LIFT_PLUGIN_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_fixtures"
        LIFT_PLUGIN_LIB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scripts/plugins/lib"
        LIFT_SAVES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../saves")
    add_test(NAME plugin-headless
        COMMAND lift-plugin-headless $<TARGET_FILE:amayui-cli> "${AGE_SECTFIX_EXE}"
                "${LIFT_STRESS_GAME_DIR}")
    set_tests_properties(plugin-headless PROPERTIES SKIP_RETURN_CODE 77)

    # ---- `plugin-field-switch`：`field-point-visible.js` 是**开关**（⛔ 不自驱读档 / ⛔ 不点鼠标）----
    # ★ 判据（详 `tests/plugin_field_switch.cpp` 文件头）：
    #   ① 静态（剥注释后扫**代码**，零资产）：模块里没有输入写面（`ctx.input`）/ 没有读档链
    #      （`loadSave` / `bootToTitle` / `save.ts` / `boot-to-title.ts` / `chains.js`）/ 不自己收口
    #      （`ctx.finish` / `ctx.quit`）；同一条用例还断言它仍写着该写的链（`forceFieldPointsVisible`
    #      + `afterPosition` + `reenter` + `DRAWOBJ.BIN` / `DRAWOBJ_ENTRY_LO`/`HI` / `fp:draw`），
    #      且**没有** `FIELD_MAIN_LOOP` / `afterDelay` / `poll` ⇒ "禁令全过"不能靠一个空文件达成。
    #   ② 端到端（真子进程 `--present headless --plugin field-point-visible`）：
    #      Run 常驻（readout `run=waiting` + 摘要 `stop      : time-limit` + exit 0 + `calls>=1`）；
    #      stdout/stderr 没有 `boot:` / `load:` / `load-save:` / `[input-script]` 行；
    #      首行 `field-points:` 日志带 `on=0`，且没有 `field-points: draw` ⇒ "关着就什么也不做"可读。
    # ★ **档位 = pure**（`add_test` 在顶层 `if(LIFT_BUILD_TESTS)` 里 ⇒ `cmakeTestTier()` 把该 if 当透明；
    #   `AGENTS.md` §12.4 判据 = 注册位置）。静态那一段零资产、任何机器都跑；端到端要安装树 / 执行源 /
    #   GPU / 宿主字体 ⇒ 缺了用例自己 `LIFT_SKIP(77)`（与 `plugin-headless` 同一条口径：输入假定在场）。
    # ★ 子进程 spawn 产品 exe ⇒ 必须 `add_dependencies`（否则 `--target lift-plugin-field-switch` 只重建
    #   守卫 exe、产品 exe 停在变异前 ⇒ 变异自检假绿；同形坑见 `plugin-headless` / `aot-overlay`）。
    add_executable(lift-plugin-field-switch tests/plugin_field_switch.cpp)
    target_link_libraries(lift-plugin-field-switch PRIVATE amayui-runtime lift-test-support)
    add_dependencies(lift-plugin-field-switch amayui-cli)
    add_test(NAME plugin-field-switch
        COMMAND lift-plugin-field-switch $<TARGET_FILE:amayui-cli> "${AGE_SECTFIX_EXE}"
                "${LIFT_STRESS_GAME_DIR}")
    set_tests_properties(plugin-field-switch PROPERTIES SKIP_RETURN_CODE 77)

    # ---- C2b-2：`--plugin` 的 render 接进窗口叠层 host（`adoptOverlayScript`）---------------
    # ★ 判据（详 `tests/plugin_overlay.cpp` 文件头）：同一个 `PluginScript` 实例被 adopt 进已有
    #   叠层 ⇒ 插件 `ctx.draw` 的 display list 真的上屏；`ctx.draw.measure` 有宿主字体；三键电平
    #   来自 `WindowManager`（唯一输入设备面）；叠层不写 guest；release 之后恢复 guest 画面。
    # ★ **顶层无条件注册 ⇒ pure 档**（`AGENTS.md` §12.4 判据 = 注册位置；`cmakeTestTier()` 把
    #   外层 `if(LIFT_BUILD_TESTS)` 当透明）。缺宿主字体 / 建不出窗口 ⇒ 用例自己 `LIFT_SKIP(77)`。
    # ★ 不 spawn 产品 exe ⇒ **不需要** `add_dependencies`（与 `plugin-headless` 的差别）。
    # ★ `SDL_VIDEODRIVER=dummy` 与 `overlay` 同一条：software 渲染器 + 窗口/纹理/上传/回读的
    #   机械正确性，不需要真桌面。⛔ 不带 dummy 的 GPU 直出档不在本条（那条是 `overlay-gpu`）。
    add_executable(lift-plugin-overlay tests/plugin_overlay.cpp)
    target_link_libraries(lift-plugin-overlay PRIVATE amayui-runtime)
    add_test(NAME plugin-overlay COMMAND lift-plugin-overlay)
    set_tests_properties(plugin-overlay PROPERTIES
        ENVIRONMENT "SDL_VIDEODRIVER=dummy" SKIP_RETURN_CODE 77)
endif()

# =====================================================================================
# pure：SurfaceArena 的**回收 + 空闲块合并**（`runtime/image.h` 抬容量时点名的那条守卫）
# 判据见 `tests/arena_recycle.cpp` 头注释：
#   ① 一批不同尺寸 create → 逐张 release 之后 `bytesInUse()` 回到基线、`surfaceCount() == 0`；
#   ② 全部释放之后再要**一张比任何单张都大**的 surface 必须成功（区域只留小余量 ⇒ 不合并必失败）；
#   ③ 它的 `largestFreeBlock()` 回到"刚 init 时"的同一个读数（相对判据）。
# ★ 只碰宿主 `GuestMemory` + arena 的簿记（不读资产 / 不起 Machine / 不建窗口）⇒ 纯档；
#   ⛔ 不断言具体字节数 / 容量 / 地址。★ 会红的那种改法：`SurfaceArena::destroy` 漏 `heap_.free`
#   （①红）或 `GuestHeap::free` 漏 `coalesce`（②③红 —— ① 抓不到它，`in_use` 照样回 0）。
# ⛔ 这条不进 `tools/mutate-check.mjs`：清单条目由父级统一加。
if(LIFT_BUILD_TESTS)
add_executable(lift-arena-recycle tests/arena_recycle.cpp)
target_link_libraries(lift-arena-recycle PRIVATE amayui-runtime)
add_test(NAME arena-recycle COMMAND lift-arena-recycle)
endif()

# =====================================================================================
# J · C3：JS recipe driver 的 parity（旧 `--input-plan` = oracle）—— **2026-11-27 已删**
#
# ★ 用户裁决 `REQ-01M875NDRETPPNN68VCE3VMCT1`：`--input-plan` / `.plan` 整体退役 ⇒
#   `tests/recipe_driver_parity.cpp`（oracle = `InputPlan`，逐条 replay 12 份 `.plan`）、它的
#   插件入口 `tests/plugin_fixtures/recipe-driver.js`、`scripts/plugins/lib/recipe.js` 与
#   `src/runtime/recipe_json.cpp`（`Step[]` 的唯一 JSON 出口）一起退场。
# =====================================================================================

# =====================================================================================
# K · 二级设置页 `scripts/ui/settings-page.js`（父级裁决 `.tmp/settings-overlay/decision.md` D2/D4）
#
# ★ 判据（详 `tests/ui_settings_page.cpp` 文件头）：2 域 3 项的版式 / 命中 key、bool 整行点击
#   （set 恰好一次 + 同帧值变）、number 的 min/max 钳制与 `<invalid>`、`set` 抛错不冒出 render、
#   `h.config === undefined` ⇒ 不打开、13 项 ⇒ 12 行 + `… 还有 N 项`。
# ★ **顶层无条件注册 ⇒ pure 档**（`AGENTS.md` §12.4 判据 = 注册位置；`cmakeTestTier()` 把外层
#   `if(LIFT_BUILD_TESTS)` 当透明）。零字体（假 `h.measure`）/ 零窗口 / 零安装树 / 零 LFS 资产。
# ★ 变异：`tools/mutate-check.mjs` 段尾 `ui-settings-page-no-clamp` 去掉 inc/dec 的 min/max 钳
#   ⇒ 本用例的 `number-clamp-*` 当场红。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-ui-settings-page tests/ui_settings_page.cpp)
    target_link_libraries(lift-ui-settings-page PRIVATE amayui-runtime)
    add_test(NAME ui-settings-page COMMAND lift-ui-settings-page)
endif()

# =====================================================================================
# Q · quickts E1（TypeScript 纯类型擦除）的引擎级判据
# ★ 判据（详 `tests/quickts.cpp` 文件头）：① 剩下的发行 `.js`（`ui/*.js` 3 个，module）在 flags 0 与
#   `JS_EVAL_FLAG_TYPESCRIPT` 下 `JS_WriteObject(BYTECODE|STRIP_SOURCE)` **逐字节相同**；
#   ② 一组内联 GLOBAL 脚本同上（含 `a < b` / `b > c`、计算字段、static block、模板串）；
#   ⑧ 发行插件 `plugins/**` 的 14 个 `.ts`（根 2 + `routes/` 5 + `lib/` 6 + `lib/scene/` 1）用
#   `MODULE|COMPILE_ONLY|TYPESCRIPT`（同形 loader）编过；
#   ③ examples 9/9 用 `MODULE|COMPILE_ONLY|TYPESCRIPT` 编过 + `JS_ResolveModule` 成功
#   （证明 `import type` 整条擦掉、零 module request）+ 不带 flag 时 9/9 报错；
#   ④ 一个 `.ts` module 求值并调导出函数；⑤ class 夹具实跑 R1（index signature vs 计算字段）
#   与 R2（static block）；⑥ enum / 参数属性 / 含值 namespace 必须报错（E2 边界）。
# ★ **顶层无条件注册 ⇒ pure 档**（`AGENTS.md` §12.4：判据 = 注册位置；`cmakeTestTier()` 把外层
#   `if(LIFT_BUILD_TESTS)` 当透明）。零资产：只读 `scripts/**` 文本，零窗口 / 字体 / 安装树 / LFS。
# ★ 直接链 `lift-qjs`（⛔ 不链 `amayui-runtime`）：这是**引擎内部**判据，只 include
#   `quickjs.h`；宿主 TU（`src/ui/script_quickjs.cpp`）仍是唯一的**产品** QJS 边界。
# ★ 目录宏：测试自己遍历清单（`scripts/ui/*.js` 的 3 个 + `plugins/**` 的 14 个 `.ts` +
#   `plugins/examples/*.ts` 的 9 个）。
# ★ 变异：`tools/mutate-check.mjs` 的 `quickts-flag-not-read` 把
#   `quickjs.c` 的 `s->ts = (flags & JS_EVAL_FLAG_TYPESCRIPT) != 0;` 改成 `s->ts = false;`
#   ⇒ ③ 的 `TYPESCRIPT 下编译失败` 与本文件 ④⑤ 当场红（`buildTarget` = `lift-quickts`）。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-quickts tests/quickts.cpp)
    target_link_libraries(lift-quickts PRIVATE lift-qjs)
    target_compile_definitions(lift-quickts PRIVATE
        LIFT_SCRIPTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scripts"
        LIFT_EXAMPLES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scripts/plugins/examples")
    add_test(NAME quickts COMMAND lift-quickts)
endif()

# =====================================================================================
# pure：**消息泵 + UI 硬闸**（`REQ-01M8VEKNFFZZVD3T683E6Z495D` 的可分离两块）
# ★ 判据（红了意味着什么）：
#   · `message-pump`：`PeekMessageA` / `GetMessageA` 的宿主泵之后**必须**观察关窗 stop
#     （`Stopped` + `stop_why` 逐字），Peek 的泵 `wait_ms==0`、Get 的 `wait_ms==5`，
#     `DispatchMessageA` 不泵；假 sink 的 `pumpHostEvents()` 清 stop ⇒ 边界泵**结构上**满足不了断言。
#   · `winmm-host-ui-gate`：真 `Machine` + `X86` 拷贝在**非 owner、非 feeder** 的宿主线程上直接
#     `shims().invoke()` ⇒ Peek / MessageBoxA / SetCursorPos / `_ShowDialog@12` 全部 LoudStop，
#     且 fake sink 的宿主副作用 0 次、`windowOffThread()==0`；`windows==nullptr` 按类分策
#     （A / Cursor = LoudStop，Modal = Allowed）。
# ★ 顶层 `if(LIFT_BUILD_TESTS)` ⇒ `cmakeTestTier()` 把该 if 当透明 ⇒ **pure** 档
#   （`AGENTS.md` §12.4 判据 = 注册位置；不需要安装 / 窗口 / LFS）；★ 不 spawn 别的产品 exe。
# ★ 本块在下面的告警施加循环**之前** ⇒ 这两条 target 也吃 `lift_enable_warnings`（/W4 /WX）。
# =====================================================================================
if(LIFT_BUILD_TESTS)
    add_executable(lift-message-pump tests/message_pump.cpp)
    target_link_libraries(lift-message-pump PRIVATE amayui-runtime)
    add_test(NAME message-pump COMMAND lift-message-pump)

    add_executable(lift-winmm-host-ui-gate tests/winmm_gate.cpp)
    target_link_libraries(lift-winmm-host-ui-gate PRIVATE amayui-runtime)
    add_test(NAME winmm-host-ui-gate COMMAND lift-winmm-host-ui-gate)

    # ---- winmm 定时器服务（设计 v2 §1.3/§1.4/§7.2 的 P1；`REQ-01M8VEKNFFZZVD3T683E6Z495D`）----
    # ★ 判据（红了意味着什么）：
    #   · `winmm-timer-service`：oneshot 只触发一次且参数是登记那一组；periodic 在 Running 中被
    #     kill 后不续约；`TIME_KILL_SYNCHRONOUS` 的 kill 晚于回调返回、不带的可以早于；回调内
    #     **同步** self-kill 不自锁；kill 等回调超时 ⇒ 12 + `killTimeouts()`（真的有上界）；未知
    #     id ⇒ 11；回调里 setEvent/killEvent 不自锁；未 configure ⇒ 0；`stop()` / `reset()` 幂等。
    #   · `winmm-stop-bound`：**子进程**里 FakeRunner 永久阻塞 + `stop_join_ms=50` ⇒ `stop()` 必须
    #     `std::_Exit(6)`；父进程用 `runChild` 的 timeout 兜底并断言退出码 == 6。
    # ★ **在 `if(LIFT_BUILD_TESTS)` 内**（OFF 档 = 只构建产品，用户的 out-user 就是这一档）；
    #   `cmakeTestTier()` 把这个唯一条件 if 当透明 ⇒ 两条仍是 **pure** 档（`AGENTS.md` §12.4）。
    # ★ 零资产：不碰 GPU / 安装树 / LFS；`winmm-stop-bound` 只 spawn **本可执行文件自己**。
    # ★ 变异（`tools/mutate-check.mjs` 末尾三条）：
    #   ① 删掉 `kill_synchronous` 的等待 ⇒ `kill-synchronous` 的事件顺序红；
    #   ② 把 kill 的等待上界改成"立即到期" ⇒ `kill-timeout` 的 `elapsed_ms` 下界红；
    #   ③ 把 `stop()` 的有界等待改成无界 ⇒ `winmm-stop-bound` 的子进程退出码 != 6（看门狗 7）。
    add_executable(lift-winmm-timer-service tests/winmm_timer.cpp)
    target_link_libraries(lift-winmm-timer-service PRIVATE amayui-runtime)
    add_test(NAME winmm-timer-service COMMAND lift-winmm-timer-service)

    add_executable(lift-winmm-stop-bound tests/winmm_stop_bound.cpp)
    target_link_libraries(lift-winmm-stop-bound PRIVATE amayui-runtime lift-test-support)
    # ★ 把"本 exe 自己"作为 argv[1] 传进去：测试用 `runChild`（`tests/support/subprocess.h`）
    #   起子进程，⛔ 不用 `std::system`（win32 上 cmd.exe 的退出码透传 / 非 ASCII 路径都不可靠）。
    add_test(NAME winmm-stop-bound COMMAND lift-winmm-stop-bound "$<TARGET_FILE:lift-winmm-stop-bound>")

    # ---- winmm 第二 guest 上下文（设计 v2 §1.2 / §1.5 / §2.5；P3 的 C-1）----
    # ★ 判据（红了意味着什么）：
    #   · `winmm-second-context/prepare`：`fs_base` 是 winmm TEB、`esp` 在 winmm 栈内、每线程
    #     TEB 字段（链头 / 栈界 / Self / UniqueThread / TLS 数组）与主 TEB 的进程级字段（PEB /
    #     UniqueProcess）**分开又正确**；私有面（GPR / eflags / fpu / host_call_depth / cache /
    #     timers / callback / 诊断环）全清；三页的区域身份与名字逐字。
    #   · `winmm-second-context/entry`：`beginFrame` 的入口初值 + 帧（§1.5）；`endFrame` 的
    #     "esp 不齐"响亮失败、摆齐后成功。
    #   · `winmm-second-context/worker`：worker 的宿主线程 id != 主 id；经 shim 调
    #     `GetCurrentThreadId`（= winmm id != 主 id）/ `GetCurrentThread`（= 0xFFFFFFFE）；
    #     `TlsSetValue` 落进 `winmm_tls_array` 而主线程的槽不变；winmm 写的 boot 内存主线程看得到；
    #     `guestToken().violations()==0` / `maxConcurrent()<=1`。
    # ★ 顶层 `if(LIFT_BUILD_TESTS)`（`cmakeTestTier()` 把该 if 当透明 ⇒ **pure** 档；
    #   `AGENTS.md` §12.4 的判据 = 注册位置）；零资产：只 spawn 一条宿主线程，不碰 GPU / 安装树。
    add_executable(lift-winmm-second-context tests/winmm_context.cpp)
    target_link_libraries(lift-winmm-second-context PRIVATE amayui-runtime)
    add_test(NAME winmm-second-context COMMAND lift-winmm-second-context)

    # ---- winmm 第二上下文的 SEH 归属（设计 v2 §1.2 #6 / §2.5；P3 的 C-2）----
    # ★ 判据（红了意味着什么）：
    #   · `seh-second-context/prepare`：`sehOf(winmm_cpu_)` 指向 winmm 自己的 `Seh`（⛔ 不是
    #     `host->seh()`）；主 CPU 的 `seh` 仍空（回落 host）。
    #   · `seh-second-context/raise`：worker 宿主线程上经 `RaiseException` 派发后，winmm 的
    #     `raiseCount()` == 1、`step()` 返回 `CallHandler`（handler 来自 winmm TEB 的假链）、
    #     `handlerCalls()` == 1；主 `Machine::seh()` 的 `raiseCount / handlerCalls / unhandledCount`
    #     全 0。★ P3-6：断言计数前先在 winmm TEB 的 `fs:[0]` 铺合法 record 链（空链不计数）。
    # ★ 顶层 `if(LIFT_BUILD_TESTS)`（`cmakeTestTier()` 透明 ⇒ **pure** 档）；零资产。
    add_executable(lift-seh-second-context tests/seh_second_context.cpp)
    target_link_libraries(lift-seh-second-context PRIVATE amayui-runtime)
    add_test(NAME seh-second-context COMMAND lift-seh-second-context)

    # ---- 跨宿主线程的 guest CRITICAL_SECTION 真阻塞（设计 v2 §2.4 / §7.2；P3 的 C-2）----
    # ★ 判据（红了意味着什么）：主线程先 Enter，winmm 上下文的 worker 线程 Enter **必须阻塞**，
    #   主线程 Leave 后才返回；guest `OwningThread` / `RecursionCount` 跨线程正确、两个 guest
    #   `thread_id` 不同；`violations == 0`。顺序用 `condition_variable` 断言（⛔ 不用 sleep 当判据）。
    # ★ 变异（`tools/mutate-check.mjs`）：`CriticalSectionTable::enter` 的 `blocking` 分支退化成
    #   `try_lock` ⇒ worker 在主线程 Leave 之前返回 false ⇒ 红（P3-9：换 guest thread_id 不会红）。
    # ★ 顶层 `if(LIFT_BUILD_TESTS)`（透明 ⇒ **pure** 档）；零资产，只 spawn 一条宿主线程。
    add_executable(lift-winmm-cs-block tests/winmm_cs.cpp)
    target_link_libraries(lift-winmm-cs-block PRIVATE amayui-runtime)
    add_test(NAME winmm-cs-block COMMAND lift-winmm-cs-block)

    # ---- C2 guest 原子硬闸（winmm 设计 v2 §1.7；P3 的 C-3）----
    # ★ 判据（红了意味着什么）：
    #   · `winmm-no-atomic/gate`：`guestAtomicGate` 在 winmm 形态（`guest_thread_is_main=false`、
    #     `audio_feeder=false`）⇒ `running=false` / `stop_kind=Trap` / `stop_why` 含「原子」/
    #     `atomic_stop_ea` 与 `atomic_stop_api` 点名；主线程 / `audio_feeder` ⇒ 返回 true 且五个
    #     读数逐位不变。谓词：`lock xadd` ⇒ LockPrefix、`xchg [mem]` ⇒ XchgMem、裸 `xadd` /
    #     `lock bt` / 寄存器-寄存器 `xchg` ⇒ 不命中。
    #   · `winmm-no-atomic/interlocked-increment`：真实 `InterlockedIncrement` shim 在 winmm 上下文
    #     ⇒ 响亮停且 guest 内存仍是 0（闸在 RMW 之前）；主线程 ⇒ 返回 1、内存变 1。
    #   ★ P0b 2C-B 缩水：原「`lock xadd` 真 guest 指令」case 已删（它靠 `Machine::placeCode` + `run`
    #     执行合成机器码；解释器退役后没有这个执行面）。`lock` / `xchg [mem]` 的谓词仍由 gate case 断；
    #     AOT 侧由 `tests/atomic_inline.cpp`（`lift-atomic-inline`）的 IR 形状覆盖（见
    #     `tests/winmm_no_atomic.cpp` 头注的覆盖边界）。
    # ★ 顶层 `if(LIFT_BUILD_TESTS)`（`cmakeTestTier()` 透明 ⇒ **pure** 档）；零资产 / 零 GPU。
    # ★ 变异（`tools/mutate-check.mjs`）：删 `guestAtomicGate` 的 `guest_thread_is_main` 判据
    #   ⇒ 主线程正向对照全部变红。
    add_executable(lift-winmm-no-atomic tests/winmm_no_atomic.cpp)
    target_link_libraries(lift-winmm-no-atomic PRIVATE amayui-runtime)
    add_test(NAME winmm-no-atomic COMMAND lift-winmm-no-atomic)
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
