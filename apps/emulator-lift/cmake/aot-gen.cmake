# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# =====================================================================================
# Shape A · T1a：`emulator-lift-gen`（**构建期 host tool**）
# ★ 只做"入口 EA 集合 + PE 字节 → `.ll`"：⛔ 不做 census、⛔ 不建 `closure.txt`、
#   ⛔ 不把批量 IR 链进 AOT（那是 T1c）。
# ★ 位置：`if(LIFT_BUILD_TESTS)` **之前** —— 那个块会把 `CMAKE_RUNTIME_OUTPUT_DIRECTORY`
#   改成 `out/tests`，产品 / 工具 target 必须落在它之前（与 `emulator-lift` / `emulator-lift-aot`
#   同一口径）。★ 只插入，⛔ 不改上面任何一行。
# ★ 只链 `emulator-lift-core`（= 本工具的**默认档闭包**，见文件上方该 target 的注释）：
#   解码 / 语义仍然只有一份（"产品二进制里没有解释器"是 T3 的约束），但 audio / ui / d3d9 /
#   quickjs / freetype / pl-mpeg 这些**运行期**依赖不再被这个构建期工具拉进来
#   （⚠ 例外：`vfs.cpp` 用到的 SDL 仍在 core 的链接行上，见 core 的注释）。
#   `LIFT_S7_IAT=ON` 那一档需要 `registerAotShims`（整条 shim 注册链）⇒ 见下面的 `if(LIFT_S7_IAT)`。
# ★ 告警口径与上面两个 target 一致：本块**不加**任何 `-W` / `/W` 覆盖。
# =====================================================================================
add_executable(emulator-lift-gen src/aot/lift_gen.cpp src/aot/lift_gen_emit.cpp
                                src/aot/lift_struct.cpp src/aot/lift_iat.cpp)
target_link_libraries(emulator-lift-gen PRIVATE emulator-lift-core)

target_compile_definitions(emulator-lift-gen PRIVATE
    LIFT_S7_RELAX_INDIRECT=$<BOOL:${LIFT_S7_RELAX_INDIRECT}>
    LIFT_S7_IAT=$<BOOL:${LIFT_S7_IAT}>)
# ★ ON 档 = **允许 gen 多链**：`registerAotShims` 会实例化整条 shim 注册链（d3d9 → present →
#   quickjs …）⇒ 只有这一档回到全量 `emulator-lift-runtime`（core 由它 PUBLIC 带进来）。
#   OFF 档（缺省）⛔ 不链 runtime：那正是"gen 只依赖它需要的内容"的落点（见 core 的注释）。
if(LIFT_S7_IAT)
    target_link_libraries(emulator-lift-gen PRIVATE emulator-lift-runtime)
endif()
message(STATUS "LIFT_S7_RELAX_INDIRECT: ${LIFT_S7_RELAX_INDIRECT} (S7 criterion 4: indirect call relaxed; OFF = old criterion)")
message(STATUS "LIFT_S7_IAT: ${LIFT_S7_IAT} (S7 indirect-call cleanup bytes from the IAT slot; OFF = today's kUnknown)")

# =====================================================================================
# Shape A · T2b：`emulator-lift-aot` 的**执行源**（生成物 + 派发表）
#
# ★ 只插入：本块**不改上面任何一行**，也不改 `if(LIFT_BUILD_TESTS)` 里的任何一行。
# ★ 位置为什么必须在 `if(LIFT_BUILD_TESTS)` **之前**：那个块把 `CMAKE_RUNTIME_OUTPUT_DIRECTORY`
#   改成 `out/tests`（产品二进制会被塞进测试目录）；且既有 `find_program(LIFT_IR_CLANG)` 也在那块里
#   —— 产品 target 不能依赖"测试开关打开时才找到 clang"。
# ★ 顺序（D12 / T1c）：`lift-gen --check aot/closure.txt`（**构建期硬闸**，坏闭包当场红）
#   → `lift-gen --roots aot/closure.txt --out out/aot/lift_aot.ll --pin … --table …`
#   → `clang -c -O2` → `out/aot/lift_aot.obj`。
# ★ 缺 clang / 缺执行源 / 缺 closure.txt 的处置：**替身 TU**（不加 `.obj`、不定义
#   `LIFT_AOT_HAS_GENERATED`）⇒ configure / build **永不断**；AOT 启动时**响亮报告"没有生成物"**
#   并 exit 1（⛔ 不许静默跑成空壳）。与既有 `lift-ir-*` / `lift-ir-gen-*` 的处置同一套口径。
# ★ 告警口径：本块**不加**任何 `-W` / `/W` 覆盖（`/W4 /WX` 属于 `emulator-lift-runtime`）。
# =====================================================================================
set(LIFT_AOT_DIR "${CMAKE_CURRENT_BINARY_DIR}/aot")
set(LIFT_AOT_CLOSURE "${CMAKE_CURRENT_SOURCE_DIR}/aot/closure.txt")
# ★ 构建期库内建表（入库件）：`lift-gen --intrinsics` 会校验 ① PE sha256 前缀、② 每个 EA 是已发射
#   单元的根。缺文件 / 校验失败 ⇒ 构建期红（⛔ 不许"生成成功但闸门静默失效"）。
set(LIFT_AOT_INTRINSICS "${CMAKE_CURRENT_SOURCE_DIR}/aot/intrinsics.txt")
set(LIFT_AOT_AGE_EXE "${CMAKE_CURRENT_SOURCE_DIR}/../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE")
find_program(LIFT_AOT_IR_CLANG NAMES clang clang.exe)

if(LIFT_AOT_HOST_DEPTH_GUARD)
    # 探针的**代码**在 `emulator-lift-runtime` 的 `lift_abi.cpp`（`lift_tick`）；
    # 安装点 / 读数在 AOT 臂（`aot_run.cpp` / `aot_host.cpp`）。
    target_compile_definitions(emulator-lift-runtime PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
    target_compile_definitions(emulator-lift-app PRIVATE LIFT_AOT_HOST_DEPTH_GUARD=1)
endif()

# ★ IR 的编译参数**唯一落点**（configure 期断言盯的就是这一行；OFF 档一字不动）。
set(LIFT_AOT_CLANG_FLAGS -c -O2)
if(LIFT_AOT_LTO)
    set(LIFT_AOT_CLANG_FLAGS -c -O2 -flto)
endif()
# ★ 本单：IR 的 target 函数属性（唯一的两个值）。**缺省空** = 不发属性（产物与今天逐字节相同）；
#   有 clang 的那条路上由下面的**探针**填（⛔ 不在这里写死任何 CPU 名）。
set(LIFT_AOT_IR_TARGET_CPU "")
set(LIFT_AOT_IR_TARGET_FEATURES "")
if(LIFT_AOT_IR_CLANG AND EXISTS "${LIFT_AOT_AGE_EXE}" AND EXISTS "${LIFT_AOT_CLOSURE}")
    set(LIFT_AOT_TARGET_FLAGS "")
    if(WIN32)
        # 与预设 `windows-x64` 的 clang-cl 一致（`-c` 产出 COFF，链接器与 clang-cl 编的 TU 同源）
        set(LIFT_AOT_TARGET_FLAGS --target=x86_64-pc-windows-msvc)
    elseif(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
        # ★ 发行最低版本（macOS 12.0）：`.ll` 的 clang 是**直接调用**的（不走 CMake 的
        #   `-mmacosx-version-min` 注入）⇒ 不显式给就会产出"为 26.0 构建"的 bitcode/obj，
        #   链接器会警告 `object file ... was built for newer 'macOS' version (26.0)`。
        set(LIFT_AOT_TARGET_FLAGS "-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()

    # =================================================================================
    # ★ configure 期断言（守卫 3，⛔ 只断言**不相容**，不断言任何墙钟 / 字节数）：
    #   ① `LIFT_AOT_SPLIT > 1` 时 IR 的参数必须**恰好**是档位值：OFF 档 `-c -O2`；ON 档 `-c -O2 -flto`；
    #   ② 出现 `-O1` / `-O0` / `-Os` / `-Oz` / `llc` / `-flto=thin` ⇒ 直接失败；
    #      `-flto` 只在 OFF 档失败（ON 档它是期望值的一部分）；
    #   ③ `.obj` 的个数必须 == `LIFT_AOT_SPLIT`（下面 `target_sources` 之前复核）；
    #   ④ `LIFT_AOT_SINGLE_TU`（如将来有人加）与 `LIFT_AOT_SPLIT > 1` 互斥。
    #   为什么是 configure 期：把 `-O2` 降级 / 换 LTO 是**唯一**能让"拆分构建"在墙钟上
    #   好看却在运行期变慢的自欺路径；这类改动必须**当场**失败，而不是构建出来再比读数。
    # =================================================================================
    if(LIFT_AOT_SINGLE_TU AND LIFT_AOT_SPLIT GREATER 1)
        message(FATAL_ERROR "LIFT_AOT_SINGLE_TU is mutually exclusive with LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT}")
    endif()
    if(LIFT_AOT_SPLIT GREATER 100)
        message(FATAL_ERROR "LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} is out of range (<= 100)")
    endif()
    if(LIFT_AOT_SPLIT GREATER 1)
        # ★ 硬闸按档位分叉（两档都要断言）：OFF ⇒ `-c -O2` 且 `-flto/-flto=thin` 一律失败；
        #   ON ⇒ 必须恰好 `-c -O2 -flto`，仍拒 -O0/-O1/-Os/-Oz/-flto=thin/llc。
        if(LIFT_AOT_LTO)
            set(_LIFT_AOT_EXPECT "-c;-O2;-flto")
            set(_LIFT_AOT_BAD -O0 -O1 -Os -Oz -flto=thin llc)
        else()
            set(_LIFT_AOT_EXPECT "-c;-O2")
            set(_LIFT_AOT_BAD -O0 -O1 -Os -Oz -flto -flto=thin llc)
        endif()
        if(NOT "${LIFT_AOT_CLANG_FLAGS}" STREQUAL "${_LIFT_AOT_EXPECT}")
            message(FATAL_ERROR
                "with LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} the AOT IR flags must still be `${_LIFT_AOT_EXPECT}`,"
                "actual = `${LIFT_AOT_CLANG_FLAGS}` (no -O1/-O0 downgrades; no LTO in the OFF profile)")
        endif()
        foreach(_bad IN ITEMS ${_LIFT_AOT_BAD})
            if("${LIFT_AOT_CLANG_FLAGS}" MATCHES "(^|;)${_bad}(;|$)")
                message(FATAL_ERROR
                    "with LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} the AOT IR flags contain `${_bad}` (forbidden)")
            endif()
        endforeach()
    endif()

    # =================================================================================
    # ★ configure 期**探针**：IR 的 target 函数属性（`"target-cpu"` / `"target-features"`）。
    #   这是这两个值的**唯一来源** —— 用**同一份** clang（同一个 `LIFT_AOT_TARGET_FLAGS`）编一个
    #   极小的 C 文件，把前端写进函数属性的那一串读出来。⛔ 不写死 `apple-m1`：win 上是
    #   `x86-64` + 空 feature 集（`.tmp/codegen/report.md` §1.3 的实测），写死就等于把 mac 的裁决
    #   带进别的平台。
    #
    #   为什么需要"和运行库同一份"（本单的判据，⛔ 不是"让 codegen 用上更多指令"）：
    #   · `clang -###` 摊开看，AOT `.ll` 与 C++ TU 的 **codegen 参数逐项相同**（同一 `-target-cpu`
    #     + 同一串 feature）⇒ codegen 早就一致；差异只在**函数属性**这一层（C++ 前端会写，
    #     生成物过去一条都不写）。
    #   · LLVM 的 LTO 内联判据 `areInlineCompatible()` 比的是**函数属性**（callee 的 feature 必须是
    #     caller 的子集）⇒ 一侧缺属性 = 不相容 ⇒ `lift_tick` / `lift_note_write` 一条都内联不进 AOT
    #     （`.tmp/lto/report.md` §5.2/§5.3）。
    #   · 给 `.ll` 的 driver 加 `-mcpu=...` **无效**：实测产物逐字节相同（`-mcpu` 只影响 codegen，
    #     ⛔ 不给函数补属性）。
    #   · 补属性是 **codegen 中性** 的：手工把 C++ TU 的属性串注进 part00 后 `.obj` 与默认逐字节
    #     相同（`.tmp/codegen/report.md`）⇒ 于是"8 个 obj 的 sha256 逐一不变"能当本单的判据。
    #   ★ mac 的期望读数（与 `.tmp/codegen/attrs-min.txt` **逐字**相同）：
    #       target-cpu      = apple-m1
    #       target-features = +aes,+altnzcv,+bti,+ccdp,+ccidx,+complxnum,+crc,+dit,+dotprod,+flagm,
    #                         +fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,
    #                         +perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,
    #                         +ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8.5a,+v8a,+zcm,+zcz（36 个）
    #     ⚠ 读数会随 clang / 机器变（这正是"不能写死"的理由）⇒ 本块只断言"非空"，不断言具体值。
    # =================================================================================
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
    #   两段正则各自只留一个捕获组 ⇒ 取 `CMAKE_MATCH_1`（探针 .ll 里的属性组形如
    #   `attributes #0 = { … "target-cpu"="<cpu>" "target-features"="<feat>" }`）。
    string(REGEX MATCH "\"target-cpu\"=\"([^\"]*)\"" _LIFT_AOT_PROBE_CPU
           "${_LIFT_AOT_PROBE_LL}")
    set(LIFT_AOT_IR_TARGET_CPU "${CMAKE_MATCH_1}")
    string(REGEX MATCH "\"target-features\"=\"([^\"]*)\"" _LIFT_AOT_PROBE_FEAT
           "${_LIFT_AOT_PROBE_LL}")
    set(LIFT_AOT_IR_TARGET_FEATURES "${CMAKE_MATCH_1}")
    if(NOT LIFT_AOT_IR_TARGET_CPU OR NOT LIFT_AOT_IR_TARGET_FEATURES)
        # ★ 这里必须**当场**失败：探针没拿到 target 属性 ⇒ 生成物与运行库的 LTO 属性会对不上 ⇒
        #   LTO 静默不内联（构建照绿、产物照跑，只是没有收益）。那是**没有任何症状**的失效。
        message(FATAL_ERROR
            "IR target probe got no target attributes (cpu=`${LIFT_AOT_IR_TARGET_CPU}`;"
            "features=`${LIFT_AOT_IR_TARGET_FEATURES}`) => generated IR and runtime LTO attributes would mismatch =>"
            "areInlineCompatible reports incompatibility and lift_tick / lift_note_write silently never inline."
            "probe output: `${LIFT_AOT_DIR}/ir_target_probe.ll` (clang=${LIFT_AOT_IR_CLANG})")
    endif()
    message(STATUS "emulator-lift-aot: IR target attributes = cpu `${LIFT_AOT_IR_TARGET_CPU}` / features `${LIFT_AOT_IR_TARGET_FEATURES}` (configure-time probe)")

    # ① 生成物：一次 custom command 写全部 `.ll`（N=1 = 一份）+ 分片清单（N>1）+ pin + 派发表。
    #    ★ `--closure-gate` = **构建期硬闸**（`--check` 的五条校验、同一行汇总）在**生成这一趟**
    #      里做 —— 不再有第二条独立的 `--check` 命令（那会把同一个 `buildAll` 跑两遍，省 48.6 s）。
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
    # ★ `--quiet` 只加在**这一条** AOT 生成命令上：静音非错误的进度 / 对账打印（`lift-gen: …` 读数、
    #   `[S7 downgrade]` 每单元一行、提升进度、样例…），错误 / 守卫失败（stderr）与 `--closure-gate`
    #   的汇总行照打。⛔ `--jmptab-audit` 的 CTest（`lift-jmptab-dispatch`）与 golden 生成命令**不加**：
    #   它们要的就是完整输出。
    list(APPEND LIFT_AOT_GEN_STEP2 --quiet)
    add_custom_command(
        OUTPUT ${LIFT_AOT_GEN_OUTS} "${LIFT_AOT_DIR}/lift_pin.h"
               "${LIFT_AOT_DIR}/lift_table.inc"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${LIFT_AOT_DIR}"
        # ★ 一条命令做完"硬闸 + 生成"：`--closure-gate` 与 `--check` 共用同一份五条校验实现。
        COMMAND $<TARGET_FILE:emulator-lift-gen> ${LIFT_AOT_GEN_STEP2}
        DEPENDS emulator-lift-gen "${LIFT_AOT_CLOSURE}" "${LIFT_AOT_AGE_EXE}" "${LIFT_AOT_INTRINSICS}"
        COMMENT "lift-aot: closure-gate + roots/PE -> out/aot/lift_aot*.ll (split=${LIFT_AOT_SPLIT}) + lift_pin.h + lift_table.inc"
        VERBATIM)
    # ② `clang -c -O2` 每份一条（无 llc；`-Wno-override-module` = 这份 IR 是目标无关的，triple 交给驱动）
    #    ★ 这些 custom command **互不依赖**（只依赖自己的 `.ll`）⇒ ninja 天然并行、没有假串行。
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
        # 守卫 3-③：obj 数 != 份数 ⇒ 链接期缺符号 / 多一份孤儿（⛔ 不许静默）。
        message(FATAL_ERROR
            "AOT shape is self-contradictory: LIFT_AOT_SPLIT=${LIFT_AOT_SPLIT} but obj count=${LIFT_AOT_OBJ_COUNT}")
    endif()
    target_sources(emulator-lift-app PRIVATE
        src/aot/aot_dispatch.cpp
        src/aot/aot_feeder.cpp
        src/aot/aot_run.cpp
        # ★ P4 · C-1：winmm 定时器的 AOT runner（只做 IR / shim 路由，⛔ 不写 guest 语义）。
        #   它只属于 AOT app 库（测试 target 只链 runtime ⇒ 不能把 AOT 源拖进所有 pure 测试）。
        src/aot/aot_winmm.cpp
        src/aot/call_diag.cpp
        src/aot/memcpy_diag.cpp)
    # 生成物 `.obj` 的落点：**只在** core DLL（见下面的 AOT core DLL 块；两个壳一份都不带）。
    # ★ `aot_dispatch.cpp` `#include "lift_table.inc"` / `lift_pin.h`（生成物）⇒ app 库的**所有**对象
    #   都必须等"生成物"这一步完成，否则并行构建可能在生成之前就编译它（clean build 才显形的那种红）。
    #   ⚠ 不能再用逐文件的 `OBJECT_DEPENDS`：`aot_dispatch.cpp` 现在属于静态库，CMake 会给
    #   自定义命令补上"|| libemulator-lift-app.a"的顺序依赖 ⇒ 与 OBJECT_DEPENDS 构成**依赖环**
    #   （实测：`libemulator-lift-app.a -> aot_dispatch.cpp.o -> lift_pin.h -> libemulator-lift-app.a`）。
    #   改成一个只含生成物的 custom target + `add_dependencies`（Ninja 的 order-only 边，无环）。
    add_custom_target(emulator-lift-aot-generated
        DEPENDS ${LIFT_AOT_GEN_OUTS} "${LIFT_AOT_DIR}/lift_pin.h" "${LIFT_AOT_DIR}/lift_table.inc")
    add_dependencies(emulator-lift-app emulator-lift-aot-generated)
    target_include_directories(emulator-lift-app PRIVATE "${LIFT_AOT_DIR}")
    # ★ 这个宏是"生成物在场"的唯一判据（`aot_dispatch.cpp` 用它决定表有没有内容；
    #   `aot_main.cpp` 用它决定"没有生成物"的响亮报告）。
    # ★ `LIFT_AOT_SHAPE` = 形状进二进制 + 启动横幅一行（OFF 档 = `single-O2` / `splitN-O2`；
    #   LTO 档必须可辨识：后缀 `-lto`，再按档位加 `-parts`（只有 8 份 IR 是 bitcode）/
    #   `-abi`（+ lift_abi.cpp）/ `-rt`（+ 整个 runtime）⇒ 默认 mac 形状 = `split8-O2-lto-abi`）。
    if(LIFT_AOT_SPLIT GREATER 1)
        set(LIFT_AOT_SHAPE "split${LIFT_AOT_SPLIT}-O2")
    else()
        set(LIFT_AOT_SHAPE "single-O2")
    endif()
    if(LIFT_AOT_LTO)
        set(LIFT_AOT_SHAPE "${LIFT_AOT_SHAPE}-lto")
        if(LIFT_AOT_LTO_ABI)
            set(LIFT_AOT_SHAPE "${LIFT_AOT_SHAPE}-abi")
        else()
            set(LIFT_AOT_SHAPE "${LIFT_AOT_SHAPE}-parts")
        endif()
        if(LIFT_AOT_LTO_RUNTIME)
            set(LIFT_AOT_SHAPE "${LIFT_AOT_SHAPE}-rt")
        endif()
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
    target_sources(emulator-lift-app PRIVATE src/aot/aot_dispatch.cpp src/aot/aot_feeder.cpp src/aot/aot_run.cpp
        src/aot/aot_winmm.cpp
        src/aot/call_diag.cpp src/aot/memcpy_diag.cpp)
    # ★ 修既有缺陷：`aot_app.cpp` 无条件引用 `LIFT_AOT_SHAPE` / `LIFT_AOT_SPLIT`，而 stub 分支
    #   过去不定义它们 ⇒ 缺 clang / 执行源的树**编译失败**。stub = 没有生成物（运行期响亮 exit 1），
    #   形状值只需要可读、不需要可判：`single-O2` / `1`。
    target_compile_definitions(emulator-lift-app PRIVATE
        LIFT_AOT_SHAPE="single-O2"
        LIFT_AOT_SPLIT=1)
endif()
