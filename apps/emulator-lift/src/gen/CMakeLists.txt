# AOT 生成层：构建期库（lift-build）+ 构建期工具（gen / closure）+ 闭包/IR 生成 + part obj。
# ⛔ 这里不定义产品 target（core / DLL / 两个壳 / GUI）；那些在 src/CMakeLists.txt。
# `aot/` 目录只保留 AOT 运行时源（aot_run / aot_dispatch / aot_feeder / aot_winmm）；生成器在本目录。

# =====================================================================================
# `lift-build`：**构建期自己的**一份 core + gen TU（S1a）。
# ★ 与产品 `core` 是**两份源码编进两个不同二进制**（故意的）：gen / closure 不链产品 target。
#   同一个 exe 里仍只许一份（ODR）⇒ 生成器类测试只链 `lift-build`，⛔ 不同时链 `amayui-runtime`。
# ★ 不含两个 `main`（`lift_gen.cpp` / `closure_build.cpp` 由各自的 exe 加）。
# ★ `lift_struct` / `lift_s7_iat` 的开关由 configure 决定（与 gen 的语义面一致）：
#   `LIFT_S7_RELAX_INDIRECT` / `LIFT_S7_IAT`。`lift-s7-iat` 测试要"机制打开"的档 ⇒ 它仍自己编
#   这两份源码（见顶层 CMakeLists 的说明），因为它要的宏值与 configure 值不同。
# =====================================================================================
# `LIFT_CORE_SOURCES` 是 `src/` 下的相对路径；在子目录里 `add_library` 会相对**本目录**
# 解析 ⇒ 先转成绝对路径（否则找不到 `core/memory.cpp`）。
set(_LIFT_BUILD_CORE_SOURCES "")
foreach(_s IN LISTS LIFT_CORE_SOURCES)
    list(APPEND _LIFT_BUILD_CORE_SOURCES "${PROJECT_SOURCE_DIR}/src/${_s}")
endforeach()
add_library(lift-build STATIC
    ${_LIFT_BUILD_CORE_SOURCES}
    lift_gen_emit.cpp
    lift_struct.cpp
    lift_iat.cpp)
target_include_directories(lift-build PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(lift-build PRIVATE Zydis::Zydis SDL3::SDL3)
if(WIN32)
    target_link_libraries(lift-build PRIVATE shell32)
endif()
target_compile_features(lift-build PUBLIC cxx_std_20)
target_compile_definitions(lift-build PRIVATE
    LIFT_S7_RELAX_INDIRECT=$<BOOL:${LIFT_S7_RELAX_INDIRECT}>
    LIFT_S7_IAT=$<BOOL:${LIFT_S7_IAT}>)
lift_enable_warnings(lift-build)

# =====================================================================================
# `emulator-lift-gen`：构建期 host tool（入口 EA 集 + PE 字节 -> `.ll`）。
# 默认档只链 `lift-build`；`LIFT_S7_IAT=ON` 那档需要 `registerAotShims` ⇒ 才多链 `win32-shim`
# （架构 §2 末的**已知例外**：该档闭包扩大是显式的）。
# =====================================================================================
add_executable(emulator-lift-gen lift_gen.cpp)
target_link_libraries(emulator-lift-gen PRIVATE lift-build)
target_compile_definitions(emulator-lift-gen PRIVATE
    LIFT_S7_RELAX_INDIRECT=$<BOOL:${LIFT_S7_RELAX_INDIRECT}>
    LIFT_S7_IAT=$<BOOL:${LIFT_S7_IAT}>)
if(LIFT_S7_IAT)
    target_link_libraries(emulator-lift-gen PRIVATE win32-shim)
endif()
message(STATUS "LIFT_S7_RELAX_INDIRECT: ${LIFT_S7_RELAX_INDIRECT} (S7 criterion 4: indirect call relaxed; OFF = old criterion)")
message(STATUS "LIFT_S7_IAT: ${LIFT_S7_IAT} (S7 indirect-call cleanup bytes from the IAT slot; OFF = today's kUnknown)")
lift_enable_warnings(emulator-lift-gen)

# =====================================================================================
# `emulator-lift-closure`：构建期 host tool（census + PE -> 入库件 `aot/closure.txt`）。
# 与 gen 分开：closure 是改入库件的写路径，gen 是每次构建都跑的读路径。
# `lift_gen_emit.cpp` 在 `lift-build` 里（`genBranchTarget` 只有一份实现）。
# =====================================================================================
add_executable(emulator-lift-closure closure_build.cpp)
target_link_libraries(emulator-lift-closure PRIVATE lift-build)
target_compile_definitions(emulator-lift-closure PRIVATE
    LIFT_S7_RELAX_INDIRECT=$<BOOL:${LIFT_S7_RELAX_INDIRECT}>
    LIFT_S7_IAT=$<BOOL:${LIFT_S7_IAT}>)
lift_enable_warnings(emulator-lift-closure)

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
set(LIFT_AOT_SPLIT_ACTUAL 1)
set(LIFT_AOT_SHAPE "stub")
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
    message(STATUS "amayui-core: IR target attributes = cpu `${LIFT_AOT_IR_TARGET_CPU}` / features `${LIFT_AOT_IR_TARGET_FEATURES}` (configure-time probe)")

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
        # ★ P2a：guard OFF 时把 tick 内联成 load/add/store `%cpu.insns`；guard ON 不传 ⇒ 生成物仍
        #   走 `call void @lift_tick`（探针挂在那个入口里）。⛔ 不用 C++ 宏：COMMAND 变了 ninja 才会
        #   重新生成 `.ll`（改宏只 reconfigure，可能留下 split-brain 的旧 `.ll`）。
        if(NOT LIFT_AOT_HOST_DEPTH_GUARD)
            list(APPEND LIFT_AOT_GEN_STEP2 --tick-inline)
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
        # ★ `LIFT_AOT_RESUME_TAIL`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_RESUME_TAIL)
            list(APPEND LIFT_AOT_GEN_STEP2 --resume-tail)
        endif()
        # ★ `LIFT_AOT_EDGE_TAIL`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_EDGE_TAIL)
            list(APPEND LIFT_AOT_GEN_STEP2 --edge-tail)
        endif()
        # ★ `LIFT_AOT_HOST_CALL_NONSTRUCT`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_HOST_CALL_NONSTRUCT)
            list(APPEND LIFT_AOT_GEN_STEP2 --host-call-nonstruct)
        endif()
        # ★ P0 `LIFT_AOT_DEVIRT_JMPTAB`（缺省 ON）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_DEVIRT_JMPTAB)
            list(APPEND LIFT_AOT_GEN_STEP2 --devirt-jmptab)
        endif()
        # ★ P2a 原型 `LIFT_AOT_PROTO_DABI`（缺省空 = OFF）：非空才追加 `--proto-dabi <EA>`
        #   ⇒ 缺省生成命令 / 产物逐字节不变。
        if(NOT LIFT_AOT_PROTO_DABI STREQUAL "")
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi ${LIFT_AOT_PROTO_DABI})
        endif()
        # ★ P3.5：`LIFT_AOT_PROTO_DABI_FILE`（缺省空 = OFF）= 同一份 root 集合的文件形态
        #   （全闭包 3,376 根 ≈37 KB，超 Windows 32 KB 命令行上限）。两者可并用。
        if(NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL "")
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-file "${LIFT_AOT_PROTO_DABI_FILE}")
        endif()
        # ★ P3.5：skip 只跟"真的选了 root"一起加；⛔ 缺省（两个都空）时生成命令一字不变。
        if(LIFT_AOT_PROTO_DABI_CONT AND (NOT LIFT_AOT_PROTO_DABI STREQUAL "" OR
                                             NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL ""))
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-cont)
        endif()
        if(LIFT_AOT_PROTO_DABI_SKIP AND (NOT LIFT_AOT_PROTO_DABI STREQUAL "" OR
                                         NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL ""))
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-skip-unsupported)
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
        # ★ P2a：guard OFF 时把 tick 内联成 load/add/store `%cpu.insns`；guard ON 不传 ⇒ 生成物仍
        #   走 `call void @lift_tick`（探针挂在那个入口里）。⛔ 不用 C++ 宏：COMMAND 变了 ninja 才会
        #   重新生成 `.ll`（改宏只 reconfigure，可能留下 split-brain 的旧 `.ll`）。
        if(NOT LIFT_AOT_HOST_DEPTH_GUARD)
            list(APPEND LIFT_AOT_GEN_STEP2 --tick-inline)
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
        # ★ `LIFT_AOT_RESUME_TAIL`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_RESUME_TAIL)
            list(APPEND LIFT_AOT_GEN_STEP2 --resume-tail)
        endif()
        # ★ `LIFT_AOT_EDGE_TAIL`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_EDGE_TAIL)
            list(APPEND LIFT_AOT_GEN_STEP2 --edge-tail)
        endif()
        # ★ `LIFT_AOT_HOST_CALL_NONSTRUCT`（缺省 OFF）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_HOST_CALL_NONSTRUCT)
            list(APPEND LIFT_AOT_GEN_STEP2 --host-call-nonstruct)
        endif()
        # ★ P0 `LIFT_AOT_DEVIRT_JMPTAB`（缺省 ON）：ON 才追加 flag ⇒ OFF 的生成命令一字不变。
        if(LIFT_AOT_DEVIRT_JMPTAB)
            list(APPEND LIFT_AOT_GEN_STEP2 --devirt-jmptab)
        endif()
        # ★ P2a 原型 `LIFT_AOT_PROTO_DABI`（缺省空 = OFF）：非空才追加 `--proto-dabi <EA>`。
        if(NOT LIFT_AOT_PROTO_DABI STREQUAL "")
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi ${LIFT_AOT_PROTO_DABI})
        endif()
        if(NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL "")
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-file "${LIFT_AOT_PROTO_DABI_FILE}")
        endif()
        if(LIFT_AOT_PROTO_DABI_CONT AND (NOT LIFT_AOT_PROTO_DABI STREQUAL "" OR
                                             NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL ""))
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-cont)
        endif()
        if(LIFT_AOT_PROTO_DABI_SKIP AND (NOT LIFT_AOT_PROTO_DABI STREQUAL "" OR
                                         NOT LIFT_AOT_PROTO_DABI_FILE STREQUAL ""))
            list(APPEND LIFT_AOT_GEN_STEP2 --proto-dabi-skip-unsupported)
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
    # ★ 2026-12-04（A 部分实测）：`EXTERNAL_OBJECT TRUE` 让 CMake 把这些 `.obj` 当"预编译外部
    #   对象"⇒ Ninja 图里**没有** clang 规则（`ninja -t query aot/lift_aot.partNN.obj` 只看到链接
    #   边）。后果：`.ll` 重新生成后 core 仍然链**旧** `.obj` ⇒ `undefined symbol lift_cc_*`
    #   （或更糟：链进旧语义）。⇒ 用一个显式 custom target 把 8 条 clang 规则挂进图，
    #   `amayui-core` 依赖它（见 `src/CMakeLists.txt` 的 core 定义处）。
    add_custom_target(emulator-lift-aot-objs DEPENDS ${LIFT_AOT_OBJS})
    list(LENGTH LIFT_AOT_OBJS LIFT_AOT_OBJ_COUNT)
    if(LIFT_AOT_SPLIT GREATER 1 AND NOT LIFT_AOT_OBJ_COUNT EQUAL LIFT_AOT_SPLIT)
        # obj 数 != 份数 ⇒ 链接期缺符号 / 多一份孤儿（⛔ 不许静默）。
        message(FATAL_ERROR
            "AOT shape is self-contradictory: LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} but obj count=${LIFT_AOT_OBJ_COUNT}")
    endif()
    # 生成物 `.obj` 只在 DLL（DLL 由 src/CMakeLists.txt 定义；这里只提供 order-only 目标）。
    add_custom_target(emulator-lift-aot-generated
        DEPENDS ${LIFT_AOT_GEN_OUTS} "${LIFT_AOT_DIR}/lift_pin.h" "${LIFT_AOT_DIR}/lift_table.inc")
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
    set(LIFT_AOT_SPLIT_ACTUAL ${LIFT_AOT_SPLIT})
    message(STATUS "amayui-core: execution sources = ${LIFT_AOT_OBJS} (shape=${LIFT_AOT_SHAPE}; clang = ${LIFT_AOT_IR_CLANG})")
else()
    message(STATUS
        "amayui-core: missing clang / execution source (${LIFT_AOT_AGE_EXE}) / closure.txt => stub TU:"
        "the build continues, but the AOT exe will loudly report 'no generated artifacts' at startup and exit 1")
    # 没有生成物 ⇒ shape 不能声称 `-O2/-lto`（那是"有产物"的形状）⇒ 用 `stub`，
    # 启动 readout 原样打印；`LIFT_AOT_HAS_GENERATED` 不定义 ⇒ 运行期走"没有生成物"的响亮 exit 1。
    set(LIFT_AOT_SHAPE "stub")
    set(LIFT_AOT_SPLIT_ACTUAL 1)
endif()

# 顶层两条形状 CTest 与 AOT 测试要读这些值；目录局部变量只在子目录作用域可见 ⇒ 回传给 src/。
foreach(_lift_v IN ITEMS LIFT_AOT_DIR LIFT_AOT_CLOSURE LIFT_AOT_INTRINSICS LIFT_AOT_AGE_EXE
                           LIFT_AOT_IR_TARGET_CPU LIFT_AOT_IR_TARGET_FEATURES LIFT_AOT_OBJS
                           LIFT_AOT_SHAPE LIFT_AOT_SPLIT_ACTUAL)
    set(${_lift_v} "${${_lift_v}}" PARENT_SCOPE)
endforeach()
