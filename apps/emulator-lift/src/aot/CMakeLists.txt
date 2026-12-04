# AOT 臂的产品 target：构建期工具（gen / closure）+ app 库 + 生成物 + core DLL + 两个薄壳 + GUI。

# =====================================================================================
# `emulator-lift-gen`：构建期 host tool（入口 EA 集 + PE 字节 -> `.ll`）。
# 只链 core（它的默认档闭包）；LIFT_S7_IAT=ON 那档需要 registerAotShims ⇒ 才多链 runtime。
# =====================================================================================
add_executable(emulator-lift-gen lift_gen.cpp lift_gen_emit.cpp lift_struct.cpp lift_iat.cpp)
target_link_libraries(emulator-lift-gen PRIVATE emulator-lift-core)
target_compile_definitions(emulator-lift-gen PRIVATE
    LIFT_S7_RELAX_INDIRECT=$<BOOL:${LIFT_S7_RELAX_INDIRECT}>
    LIFT_S7_IAT=$<BOOL:${LIFT_S7_IAT}>)
if(LIFT_S7_IAT)
    target_link_libraries(emulator-lift-gen PRIVATE emulator-lift-runtime)
endif()
message(STATUS "LIFT_S7_RELAX_INDIRECT: ${LIFT_S7_RELAX_INDIRECT} (S7 criterion 4: indirect call relaxed; OFF = old criterion)")
message(STATUS "LIFT_S7_IAT: ${LIFT_S7_IAT} (S7 indirect-call cleanup bytes from the IAT slot; OFF = today's kUnknown)")
lift_enable_warnings(emulator-lift-gen)

# =====================================================================================
# `emulator-lift-closure`：构建期 host tool（census + PE -> 入库件 `aot/closure.txt`）。
# 与 gen 分开：closure 是改入库件的写路径，gen 是每次构建都跑的读路径。
# 带 lift_gen_emit.cpp 是因为 genBranchTarget 只有一份实现。
# =====================================================================================
add_executable(emulator-lift-closure closure_build.cpp lift_gen_emit.cpp)
target_link_libraries(emulator-lift-closure PRIVATE emulator-lift-runtime)
lift_enable_warnings(emulator-lift-closure)

# =====================================================================================
# `emulator-lift-app`：CLI / GUI 同一份 AOT 装配库（runApp + AOT 运行时装配）。
# 生成物 `.obj` ⛔ 不进静态库（避免归档 bitcode / EXTERNAL_OBJECT 的边角）。
# =====================================================================================
add_library(emulator-lift-app STATIC aot_app.cpp aot_host.cpp)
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

# =====================================================================================
# 薄壳 `emulator-lift-aot`：只导入 core DLL 的 runApp（链接边在 core DLL 建立之后）。
# =====================================================================================
add_executable(emulator-lift-aot aot_main.cpp)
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
# AOT 生成：`lift-gen --closure-gate`（构建期硬闸）-> 分片 `.ll` + pin + 派发表
# -> 每份 `clang -c -O2 -flto` -> part obj。缺 clang / 执行源 / closure.txt 时走替身 TU：
# configure / build 永不断，AOT 启动时响亮报告"没有生成物"并 exit 1。
# =====================================================================================
set(LIFT_AOT_DIR "${PROJECT_BINARY_DIR}/aot")
set(LIFT_AOT_CLOSURE "${PROJECT_SOURCE_DIR}/aot/closure.txt")
# 入库的库内建表：`--intrinsics` 会校验 PE sha256 前缀与每个 EA 是已发射单元的根。
set(LIFT_AOT_INTRINSICS "${PROJECT_SOURCE_DIR}/aot/intrinsics.txt")
set(LIFT_AOT_AGE_EXE "${PROJECT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE")
find_program(LIFT_AOT_IR_CLANG NAMES clang clang.exe)

# LTO 是**唯一形状**（2026-12-04 起）：IR 的编译参数固定 `-c -O2 -flto`。这是唯一落点，
# configure 期的断言盯着它（⛔ 不再有 OFF 档 / `-c -O2` 的 if/else）。
set(LIFT_AOT_CLANG_FLAGS -c -O2 -flto)
# IR 的 target 函数属性：缺省空 = 不发属性（产物逐字节不变）；由下面的探针填，⛔ 不写死 CPU 名。
set(LIFT_AOT_IR_TARGET_CPU "")
set(LIFT_AOT_IR_TARGET_FEATURES "")
if(LIFT_AOT_IR_CLANG AND EXISTS "${LIFT_AOT_AGE_EXE}" AND EXISTS "${LIFT_AOT_CLOSURE}")
    set(LIFT_AOT_TARGET_FLAGS "")
    if(WIN32)
        # 与 windows-x64 预设的 clang-cl 一致（-c 产出 COFF）。
        set(LIFT_AOT_TARGET_FLAGS --target=x86_64-pc-windows-msvc)
    elseif(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        # `.ll` 的 clang 是直接调用的，不走 CMake 的 -mmacosx-version-min 注入。
        set(LIFT_AOT_TARGET_FLAGS "-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()

    # ---- configure 期断言：只断言"不相容"，不断言墙钟 / 字节数 ----------------------------
    # LTO 是唯一形状 ⇒ 降 -O2 / 去掉 -flto / 换 thin LTO 都会让"唯一形状"名不副实 ⇒ 必须当场失败。
    if(LIFT_AOT_SINGLE_TU AND LIFT_AOT_SPLIT GREATER 1)
        message(FATAL_ERROR "LIFT_AOT_SINGLE_TU is mutually exclusive with LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT}")
    endif()
    if(LIFT_AOT_SPLIT GREATER 100)
        message(FATAL_ERROR "LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} is out of range (<= 100)")
    endif()
    set(_LIFT_AOT_EXPECT "-c;-O2;-flto")
    set(_LIFT_AOT_BAD -O0 -O1 -Os -Oz -flto=thin llc)
    if(NOT "${LIFT_AOT_CLANG_FLAGS}" STREQUAL "${_LIFT_AOT_EXPECT}")
        message(FATAL_ERROR
            "the AOT IR flags must be exactly `${_LIFT_AOT_EXPECT}`, actual = `${LIFT_AOT_CLANG_FLAGS}`"
            " (LTO is the only shape: no -O0/-O1/-Os/-Oz, no -flto=thin, no llc)")
    endif()
    foreach(_bad IN ITEMS ${_LIFT_AOT_BAD})
        if("${LIFT_AOT_CLANG_FLAGS}" MATCHES "(^|;)${_bad}(;|$)")
            message(FATAL_ERROR "the AOT IR flags contain `${_bad}` (forbidden)")
        endif()
    endforeach()

    # ---- configure 期探针：IR 的 target 函数属性 ------------------------------------------
    # 用同一份 clang / 同一组 target flags 编一个极小 C 文件，读前端写进函数属性的那串。
    # 为什么必须与运行库一致：LTO 内联判据 areInlineCompatible() 比的是函数属性，一侧缺属性
    # ⇒ lift_tick / lift_note_write 一条都不内联，而构建照绿、运行结果一样（没有任何症状）。
    file(MAKE_DIRECTORY "${LIFT_AOT_DIR}")
    file(WRITE "${LIFT_AOT_DIR}/ir_target_probe.c" "int f(void) { return 0; }\n")
    execute_process(
        COMMAND ${LIFT_AOT_IR_CLANG} ${LIFT_AOT_TARGET_FLAGS} -S -emit-llvm -O2
                -o "${LIFT_AOT_DIR}/ir_target_probe.ll" "${LIFT_AOT_DIR}/ir_target_probe.c"
        RESULT_VARIABLE LIFT_AOT_PROBE_RC
        OUTPUT_VARIABLE _LIFT_AOT_PROBE_OUT   # 只为不把 clang 的输出混进 configure 日志
        ERROR_VARIABLE LIFT_AOT_PROBE_ERR)
    if(NOT LIFT_AOT_PROBE_RC EQUAL 0)
        message(FATAL_ERROR
            "IR target probe failed to compile (clang=${LIFT_AOT_IR_CLANG} rc=${LIFT_AOT_PROBE_RC}):"
            "`${LIFT_AOT_PROBE_ERR}`")
    endif()
    file(READ "${LIFT_AOT_DIR}/ir_target_probe.ll" _LIFT_AOT_PROBE_LL)
    # 两段正则各自只留一个捕获组 ⇒ 取 CMAKE_MATCH_1。
    string(REGEX MATCH "\"target-cpu\"=\"([^\"]*)\"" _LIFT_AOT_PROBE_CPU
           "${_LIFT_AOT_PROBE_LL}")
    set(LIFT_AOT_IR_TARGET_CPU "${CMAKE_MATCH_1}")
    string(REGEX MATCH "\"target-features\"=\"([^\"]*)\"" _LIFT_AOT_PROBE_FEAT
           "${_LIFT_AOT_PROBE_LL}")
    set(LIFT_AOT_IR_TARGET_FEATURES "${CMAKE_MATCH_1}")
    if(NOT LIFT_AOT_IR_TARGET_CPU OR NOT LIFT_AOT_IR_TARGET_FEATURES)
        # 必须当场失败：探针拿不到属性 ⇒ 生成物与运行库的 LTO 属性对不上 ⇒ 静默不内联。
        message(FATAL_ERROR
            "IR target probe got no target attributes (cpu=`${LIFT_AOT_IR_TARGET_CPU}`;"
            "features=`${LIFT_AOT_IR_TARGET_FEATURES}`) => generated IR and runtime LTO attributes would mismatch =>"
            "areInlineCompatible reports incompatibility and lift_tick / lift_note_write silently never inline."
            "probe output: `${LIFT_AOT_DIR}/ir_target_probe.ll` (clang=${LIFT_AOT_IR_CLANG})")
    endif()
    message(STATUS "emulator-lift-aot: IR target attributes = cpu `${LIFT_AOT_IR_TARGET_CPU}` / features `${LIFT_AOT_IR_TARGET_FEATURES}` (configure-time probe)")

    # ---- 生成物：一条 custom command 写全部 .ll（N=1 一份）+ 分片清单 + pin + 派发表 --------
    set(LIFT_AOT_IR_OUTPUTS "")
    set(LIFT_AOT_OBJS "")
    set(LIFT_AOT_OBJ_INPUTS "")
    if(LIFT_AOT_SPLIT GREATER 1)
        set(LIFT_AOT_GEN_OUTS "")
        foreach(_i RANGE 0 99)
            if(_i LESS ${LIFT_AOT_SPLIT})
                if(_i LESS 10)
                    set(_idx "0${_i}")
                else()
                    set(_idx "${_i}")
                endif()
                list(APPEND LIFT_AOT_GEN_OUTS "${LIFT_AOT_DIR}/lift_aot.part${_idx}.ll")
                list(APPEND LIFT_AOT_OBJS "${LIFT_AOT_DIR}/lift_aot.part${_idx}.obj")
            endif()
        endforeach()
        list(APPEND LIFT_AOT_GEN_OUTS "${LIFT_AOT_DIR}/lift_aot.split.txt")
        set(LIFT_AOT_SPLIT_MANIFEST "${LIFT_AOT_DIR}/lift_aot.split.txt")
        set(LIFT_AOT_GEN_STEP2
            --exe "${LIFT_AOT_AGE_EXE}" --roots "${LIFT_AOT_CLOSURE}"
            --closure-gate --split ${LIFT_AOT_SPLIT} --split-prefix lift_aot
            --out-dir "${LIFT_AOT_DIR}"
            --ir-target-cpu "${LIFT_AOT_IR_TARGET_CPU}"
            --ir-target-features "${LIFT_AOT_IR_TARGET_FEATURES}"
            --intrinsics "${LIFT_AOT_INTRINSICS}"
            --pin "${LIFT_AOT_DIR}/lift_pin.h"
            --table "${LIFT_AOT_DIR}/lift_table.inc")
        if(LIFT_AOT_NOTE_WRITE)
            list(APPEND LIFT_AOT_GEN_STEP2 --note-write)
        endif()
        if(LIFT_AOT_GPR_LIVE_FLUSH)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-live-flush)
        endif()
        if(LIFT_AOT_GPR_SSA)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-ssa)
        endif()
        if(LIFT_AOT_GPR_SSA_JOIN)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-ssa-join)
        endif()
        if(NOT LIFT_AOT_S7_CONTAGION_RELAX)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-contagion-relax)
        endif()
        if(NOT LIFT_CLOCK_DIRECT)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-clock-direct)
        endif()
        if(NOT LIFT_SHIM_DIRECT)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-shim-direct)
        endif()
    else()
        set(LIFT_AOT_GEN_OUTS "${LIFT_AOT_DIR}/lift_aot.ll")
        set(LIFT_AOT_OBJS "${LIFT_AOT_DIR}/lift_aot.obj")
        set(LIFT_AOT_SPLIT_MANIFEST "")
        set(LIFT_AOT_GEN_STEP2
            --exe "${LIFT_AOT_AGE_EXE}" --roots "${LIFT_AOT_CLOSURE}"
            --closure-gate
            --out "${LIFT_AOT_DIR}/lift_aot.ll"
            --ir-target-cpu "${LIFT_AOT_IR_TARGET_CPU}"
            --ir-target-features "${LIFT_AOT_IR_TARGET_FEATURES}"
            --intrinsics "${LIFT_AOT_INTRINSICS}"
            --pin "${LIFT_AOT_DIR}/lift_pin.h"
            --table "${LIFT_AOT_DIR}/lift_table.inc")
        if(LIFT_AOT_NOTE_WRITE)
            list(APPEND LIFT_AOT_GEN_STEP2 --note-write)
        endif()
        if(LIFT_AOT_GPR_LIVE_FLUSH)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-live-flush)
        endif()
        if(LIFT_AOT_GPR_SSA)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-ssa)
        endif()
        if(LIFT_AOT_GPR_SSA_JOIN)
            list(APPEND LIFT_AOT_GEN_STEP2 --gpr-ssa-join)
        endif()
        if(NOT LIFT_AOT_S7_CONTAGION_RELAX)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-contagion-relax)
        endif()
        if(NOT LIFT_CLOCK_DIRECT)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-clock-direct)
        endif()
        if(NOT LIFT_SHIM_DIRECT)
            list(APPEND LIFT_AOT_GEN_STEP2 --no-shim-direct)
        endif()
    endif()
    # `--quiet` 只加在这一条生成命令上（静音进度读数；错误 / 守卫失败照打）。
    list(APPEND LIFT_AOT_GEN_STEP2 --quiet)
    add_custom_command(
        OUTPUT ${LIFT_AOT_GEN_OUTS} "${LIFT_AOT_DIR}/lift_pin.h"
               "${LIFT_AOT_DIR}/lift_table.inc"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_AOT_DIR}"
        COMMAND $<TARGET_FILE:emulator-lift-gen> ${LIFT_AOT_GEN_STEP2}
        DEPENDS emulator-lift-gen "${LIFT_AOT_CLOSURE}" "${LIFT_AOT_AGE_EXE}" "${LIFT_AOT_INTRINSICS}"
        COMMENT "lift-aot: closure-gate + roots/PE -> out/aot/lift_aot*.ll (split=${LIFT_AOT_SPLIT}) + lift_pin.h + lift_table.inc"
        VERBATIM)
    # 每份 `.ll` 一条 `clang -c`（互不依赖 ⇒ ninja 天然并行；-Wno-override-module = triple 交给驱动）。
    foreach(_obj ${LIFT_AOT_OBJS})
        string(REGEX REPLACE "\\.obj$" ".ll" _ll "${_obj}")
        add_custom_command(
            OUTPUT "${_obj}"
            COMMAND ${LIFT_AOT_IR_CLANG} ${LIFT_AOT_CLANG_FLAGS} ${LIFT_AOT_TARGET_FLAGS}
                    -Wno-override-module -o "${_obj}" "${_ll}"
            DEPENDS "${_ll}"
            COMMENT "lift-aot: ${_ll} -> ${_obj} (clang ${LIFT_AOT_CLANG_FLAGS}; no llc)")
        set_source_files_properties("${_obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    endforeach()
    list(LENGTH LIFT_AOT_OBJS LIFT_AOT_OBJ_COUNT)
    if(LIFT_AOT_SPLIT GREATER 1 AND NOT LIFT_AOT_OBJ_COUNT EQUAL LIFT_AOT_SPLIT)
        # obj 数 != 份数 ⇒ 链接期缺符号 / 多一份孤儿（⛔ 不许静默）。
        message(FATAL_ERROR
            "AOT shape is self-contradictory: LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} but obj count=${LIFT_AOT_OBJ_COUNT}")
    endif()
    target_sources(emulator-lift-app PRIVATE
        aot_dispatch.cpp
        aot_feeder.cpp
        aot_run.cpp
        # winmm 定时器的 AOT runner（只做 IR / shim 路由）；只属于 AOT app 库。
        aot_winmm.cpp
        call_diag.cpp
        memcpy_diag.cpp)
    # 生成物 `.obj` 只在 core DLL。app 库的所有对象都必须等生成物完成（clean build 的并行坑），
    # 但逐文件 OBJECT_DEPENDS 会与 CMake 补的"自定义命令 -> 静态库"顺序边成环 ⇒ 用 order-only 边。
    add_custom_target(emulator-lift-aot-generated
        DEPENDS ${LIFT_AOT_GEN_OUTS} "${LIFT_AOT_DIR}/lift_pin.h" "${LIFT_AOT_DIR}/lift_table.inc")
    add_dependencies(emulator-lift-app emulator-lift-aot-generated)
    target_include_directories(emulator-lift-app PRIVATE "${LIFT_AOT_DIR}")
    # LIFT_AOT_HAS_GENERATED = "生成物在场"的唯一判据；LIFT_AOT_SHAPE 进二进制 + 启动横幅。
    # LTO 是唯一形状 ⇒ shape 恒带 `-lto-abi`（`-abi` = lift_abi.cpp 恒编 bitcode）；
    # `LIFT_AOT_LTO_RUNTIME=ON` 再带 `-rt`。⛔ 不再有 `-parts` / 无 LTO 的档位。
    if(LIFT_AOT_SPLIT GREATER 1)
        set(LIFT_AOT_SHAPE "split${LIFT_AOT_SPLIT}-O2-lto-abi")
    else()
        set(LIFT_AOT_SHAPE "single-O2-lto-abi")
    endif()
    if(LIFT_AOT_LTO_RUNTIME)
        set(LIFT_AOT_SHAPE "${LIFT_AOT_SHAPE}-rt")
    endif()
    target_compile_definitions(emulator-lift-app PRIVATE
        LIFT_AOT_HAS_GENERATED=1
        LIFT_AOT_SHAPE="${LIFT_AOT_SHAPE}"
        LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT})
    message(STATUS "emulator-lift-aot: execution sources = ${LIFT_AOT_OBJS} (shape=${LIFT_AOT_SHAPE}; clang = ${LIFT_AOT_IR_CLANG})")
else()
    message(STATUS
        "emulator-lift-aot: missing clang / execution source (${LIFT_AOT_AGE_EXE}) / closure.txt => stub TU:"
        "the build continues, but the AOT exe will loudly report 'no generated artifacts' at startup and exit 1")
    target_sources(emulator-lift-app PRIVATE aot_dispatch.cpp aot_feeder.cpp aot_run.cpp
        aot_winmm.cpp
        call_diag.cpp memcpy_diag.cpp)
    # 没有生成物 ⇒ shape 不能声称 `-O2/-lto`（那是"有产物"的形状）⇒ 用 `stub`，
    # 启动 readout 原样打印；`LIFT_AOT_HAS_GENERATED` 不定义 ⇒ 运行期走"没有生成物"的响亮 exit 1。
    target_compile_definitions(emulator-lift-app PRIVATE
        LIFT_AOT_SHAPE="stub"
        LIFT_AOT_SPLIT=1)
endif()

# =====================================================================================
# `emulator-lift-aot-core`（SHARED）：唯一一份 AOT LTO 的落点。
# 组成 = part obj（IR）+ app + runtime；lift_abi.cpp 必须和它们在同一个链接里才会被内联。
# 导出面只有 `lift::aot::runApp`；两个壳从 import lib 只导入这一个符号。
# =====================================================================================
if(LIFT_AOT_OBJS)
    add_library(emulator-lift-aot-core SHARED ${LIFT_AOT_OBJS})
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
add_library(emulator-lift-app-config STATIC app_config.cpp app_config_json.cpp)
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
add_executable(emulator-lift-gui gui_main.cpp ../ui/config_ui.cpp ../ui/config_window.cpp)
# 只导入 runApp。SDL 显式给壳：配置窗口直接用 SDL3 + SDL_Renderer3。
target_link_libraries(emulator-lift-gui PRIVATE
    emulator-lift-aot-core emulator-lift-app-config SDL3::SDL3 imgui::imgui)
if(APPLE)
    # ★ macOS 走 CMake 原生 bundle：Contents/MacOS/AGE-CN + Info.plist + Resources/AppIcon.icns
    #   都由 CMake 生成 / 打包，不再由 package 脚本手工拼 .app。
    # 版本真源 = release/CHANGELOG.md 第一节（与 package 的 zip 名同源）；CMake 只取
    # CFBundleShortVersionString 的数字段，纯数字版进 CFBundleVersion。
    file(READ "${PROJECT_SOURCE_DIR}/../../release/CHANGELOG.md" _lift_changelog)
    set(_lift_bundle_match "")
    string(REGEX MATCH "## v([0-9]+\\.[0-9]+)" _lift_bundle_match "${_lift_changelog}")
    if(CMAKE_MATCH_1)
        set(LIFT_BUNDLE_SHORT_VERSION "${CMAKE_MATCH_1}")
    else()
        set(LIFT_BUNDLE_SHORT_VERSION "${PROJECT_VERSION}")
    endif()
    string(REGEX REPLACE "[^0-9]" "" LIFT_BUNDLE_VERSION "${LIFT_BUNDLE_SHORT_VERSION}")
    if(NOT LIFT_BUNDLE_VERSION)
        set(LIFT_BUNDLE_VERSION "0")
    endif()
    set(LIFT_MAC_INFO_PLIST "${PROJECT_BINARY_DIR}/assets/mac/Info.plist")
    configure_file("${PROJECT_SOURCE_DIR}/assets/mac/Info.plist.in"
                   "${LIFT_MAC_INFO_PLIST}" @ONLY)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${PROJECT_SOURCE_DIR}/assets/mac/Info.plist.in"
        "${PROJECT_SOURCE_DIR}/../../release/CHANGELOG.md")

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
    # 构建树里的 .app 也立即 ad-hoc 签名（install 会改 rpath，之后仍由 install(CODE) 重签）。
    add_custom_command(TARGET emulator-lift-gui POST_BUILD
        COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:emulator-lift-gui>"
        COMMENT "ad-hoc codesign $<TARGET_BUNDLE_DIR:emulator-lift-gui>"
        VERBATIM)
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
# GUI install tree：CMake 负责“二进制 + core dylib/DLL + install rpath + ad-hoc 签名”。
# package / gui-config-preflight 只认这个确定路径，⛔ 不再在构建树里找 GUI 入口。
#   mac:  <prefix>/AmayuiCN.app/Contents/MacOS/{AGE-CN,libemulator-lift-aot-core.dylib}
#   win:  <prefix>/{AGE-CN.exe,emulator-lift-aot-core.dll}
#   linux:<prefix>/{AGE-CN,libemulator-lift-aot-core.so}
# =====================================================================================
if(APPLE)
    # CMake 的 MACOSX_BUNDLE 产物是完整的 AGE-CN.app（Info.plist / 图标 /
    # Contents/MacOS/AGE-CN 都由 CMake 放好）；install 只负责整包落 prefix，
    # 之后 `install(CODE)` 把目录名改成发行名 AmayuiCN.app 并 ad-hoc 签名。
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
    # ★ CMake 是签名的唯一 owner：install 已经改好 rpath，之后再 ad-hoc 签。
    #   先签嵌套 dylib，再签 .app；不公证、不需要额外 flag。
    install(CODE [[
        # CMake 的 bundle 名由 target OUTPUT_NAME 决定（AGE-CN.app）；发行目录名固定
        # AmayuiCN.app，因此在 install 阶段做一次纯 rename（不重写 bundle 内容）。
        if(EXISTS "${CMAKE_INSTALL_PREFIX}/AGE-CN.app")
            # 重复 install 到同一 prefix 时，先删旧发行目录，避免 rename 撞已存在目录。
            if(EXISTS "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
                file(REMOVE_RECURSE "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
            endif()
            file(RENAME "${CMAKE_INSTALL_PREFIX}/AGE-CN.app" "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
        endif()
        set(_app "${CMAKE_INSTALL_PREFIX}/AmayuiCN.app")
        set(_dylib "${_app}/Contents/MacOS/libemulator-lift-aot-core.dylib")
        if(EXISTS "${_dylib}")
            execute_process(COMMAND /usr/bin/codesign --force --sign - "${_dylib}"
                            RESULT_VARIABLE _dylib_sign_rc)
            if(NOT _dylib_sign_rc EQUAL 0)
                message(FATAL_ERROR "ad-hoc codesign failed for ${_dylib} (rc=${_dylib_sign_rc})")
            endif()
        endif()
        execute_process(COMMAND /usr/bin/codesign --force --sign - "${_app}"
                        RESULT_VARIABLE _app_sign_rc)
        if(NOT _app_sign_rc EQUAL 0)
            message(FATAL_ERROR "ad-hoc codesign failed for ${_app} (rc=${_app_sign_rc})")
        endif()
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
    COMMENT "stage GUI install tree (AGE-CN + core dylib/DLL, ad-hoc signed on mac) -> out/gui-stage"
    VERBATIM)
add_custom_target(emulator-lift-gui-stage DEPENDS "${LIFT_GUI_STAGE}/.stamp")

# 顶层两条形状 CTest 与 AOT 测试要读这些值；目录局部变量只在子目录作用域可见 ⇒ 回传给 src/。
foreach(_lift_v IN ITEMS LIFT_AOT_DIR LIFT_AOT_CLOSURE LIFT_AOT_INTRINSICS LIFT_AOT_AGE_EXE
                           LIFT_AOT_IR_TARGET_CPU LIFT_AOT_IR_TARGET_FEATURES)
    set(${_lift_v} "${${_lift_v}}" PARENT_SCOPE)
endforeach()
