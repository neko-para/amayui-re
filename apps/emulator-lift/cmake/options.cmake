# 配置项：只有 option() / CACHE 变量。⛔ 不放 target、路径、生成命令（那些在 src/ 的 CMakeLists 里）。

# S7 判据 4（"无间接 call"）的放宽开关；OFF = 旧判据（有间接 call ⇒ 整单元判死）。
option(LIFT_S7_RELAX_INDIRECT "S7/D4: allow units with indirect call when their frame is provably restored" ON)

# `call *<IAT 槽>` 的栈清理字节按生成期表记账（PE 导入表 × ShimRegistry）。
option(LIFT_S7_IAT "S7: resolve `call *[IAT slot]` cleanup bytes from the shim registry (build-time table)" OFF)

# AOT IR 分片数：1 = 单份 `.ll`，N>1 = 按分量根 EA 升序贪心分桶（每份一条 clang -c）。
set(LIFT_AOT_SPLIT 8 CACHE STRING
    "How many pieces to split the AOT IR into: 1 = single-file path (today's shape); N>1 = greedy buckets over component-root EA ascending (N = 8 is the decided value)")

# LTO 只在 mac（Apple clang + ld64）与 win32（clang-cl + lld-link）实测过；Linux 默认 OFF。
if(APPLE OR WIN32)
    set(_LIFT_AOT_LTO_DEFAULT ON)
else()
    set(_LIFT_AOT_LTO_DEFAULT OFF)
endif()
option(LIFT_AOT_LTO "AOT IR + final link use -flto (APPLE / WIN32 default ON; Linux default OFF = unverified)"
       ${_LIFT_AOT_LTO_DEFAULT})
# `lift_abi.cpp` 也编 bitcode ⇒ lift_tick / lift_note_write / lift_dyn 才有机会被内联进 lifted 代码。
option(LIFT_AOT_LTO_ABI "Under LTO, also compile src/runtime/lift_abi.cpp as bitcode (tick/note/dyn can be inlined)" ON)
# 整个 runtime 编 bitcode；实测只让 runtime 变大、无收益 ⇒ 默认 OFF。
option(LIFT_AOT_LTO_RUNTIME "Under LTO, compile the whole emulator-lift-runtime (incl. shims) as bitcode" OFF)
if(NOT APPLE AND NOT WIN32 AND NOT LIFT_AOT_LTO)
    message(STATUS
        "emulator-lift-aot: LTO defaults to OFF on Linux (unverified); enable it with -DLIFT_AOT_LTO=ON (unverified)")
endif()

# AOT guest store 前是否发 lift_note_write：AOT 的 cpu.cache 为空 ⇒ 默认档那是纯税，只有诊断才开。
option(LIFT_AOT_NOTE_WRITE
       "Emit lift_note_write for AOT guest stores (debug/diagnostic only; OFF in release)" OFF)

# ClockMs A 站点是否发 @lift_clock_ms_direct；OFF 给 lift-gen 传 --no-clock-direct（A-only IR）。
option(LIFT_CLOCK_DIRECT "Emit @lift_clock_ms_direct for ClockMs A-sites (default ON; OFF = A-only IR)"
       ON)

# PeekDirect 绝对 IAT 槽是否发 @lift_peek_direct；OFF 给 lift-gen 传 --no-shim-direct。
option(LIFT_SHIM_DIRECT "Emit @lift_peek_direct for PeekDirect absolute IAT slots (default ON; OFF = today's IR)"
       ON)

# 块出口 %st 回填按目标块 GPR live_in 过滤；OFF = 逐字节不变的 IR。
option(LIFT_AOT_GPR_LIVE_FLUSH
       "Filter internal br/jcc %st write-back by target GPR live_in (default OFF = byte-identical IR)" OFF)

# region 内 SSA 第一级：单前驱直连边不切断（值以 SSA 直传）。
option(LIFT_AOT_GPR_SSA
       "region-SSA level 1: keep single-predecessor direct edges intact (default OFF = byte-identical IR)" OFF)

# region B Phase 1：删单前驱块出口的 %st store；硬依赖 LIFT_AOT_GPR_SSA（下面直接拒）。
option(LIFT_AOT_GPR_SSA_JOIN
       "region-SSA Phase 1: delete single-predecessor block-exit %st stores (default OFF; requires LIFT_AOT_GPR_SSA)"
       OFF)
if(LIFT_AOT_GPR_SSA_JOIN AND NOT LIFT_AOT_GPR_SSA)
    message(FATAL_ERROR
            "LIFT_AOT_GPR_SSA_JOIN=ON requires LIFT_AOT_GPR_SSA=ON (region B Phase 1 seeds target blocks "
            "from region A exit snapshots)")
endif()

# 传染条款放宽：ON = structured(F) = selfOk(F)；OFF = 旧的 ∀callee structured 传递闭包。
option(LIFT_AOT_S7_CONTAGION_RELAX
       "Drop the all-callee structured closure (default ON; OFF = byte-identical to round1/ll-off)" ON)

# I6 宿主 call 深度探针；默认 OFF（探针从不触发，却会把 __text 抬高约 17%）。
option(LIFT_AOT_HOST_DEPTH_GUARD
       "Emit the I6 host-call-depth probe in lift_tick (+_Exit(70)); default OFF = no probe (no __text cost)" OFF)
