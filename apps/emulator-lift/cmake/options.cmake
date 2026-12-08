# 配置项：只有 option() / CACHE 变量。⛔ 不放 target、路径、生成命令（那些在 src/ 的 CMakeLists 里）。

# S7 判据 4（"无间接 call"）的放宽开关；OFF = 旧判据（有间接 call ⇒ 整单元判死）。
option(LIFT_S7_RELAX_INDIRECT "S7/D4: allow units with indirect call when their frame is provably restored" ON)

# `call *<IAT 槽>` 的栈清理字节按生成期表记账（PE 导入表 × ShimRegistry）。
option(LIFT_S7_IAT "S7: resolve `call *[IAT slot]` cleanup bytes from the shim registry (build-time table)" OFF)

# AOT IR 分片数：1 = 单份 `.ll`，N>1 = 按分量根 EA 升序贪心分桶（每份一条 clang -c）。
set(LIFT_AOT_SPLIT 8 CACHE STRING
    "How many pieces to split the AOT IR into: 1 = single-file path (today's shape); N>1 = greedy buckets over component-root EA ascending (N = 8 is the decided value)")

# LTO 固定开启（mac / win32 / linux 都是 `-c -O2 -flto`；不再有 `LIFT_AOT_LTO` / `LIFT_AOT_LTO_ABI`）。
# `LIFT_AOT_LTO_RUNTIME` 是唯一保留的 LTO 子开关：它只决定**整个** runtime（含 shims）是否也编 bitcode，
# 默认 OFF（实测只让产物变大、无收益）。`lift_abi.cpp` 恒编 bitcode（见 `src/CMakeLists.txt`）。
option(LIFT_AOT_LTO_RUNTIME
       "Under LTO (always on), compile the whole emulator-lift-runtime (incl. shims) as bitcode" OFF)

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
# ★ 保持 OFF：它的 dropped / doing 裁决另案，不随 SSA / JOIN 翻默认（⛔ 不要顺手打开）。
option(LIFT_AOT_GPR_LIVE_FLUSH
       "Filter internal br/jcc %st write-back by target GPR live_in (default OFF until its own ticket decision)" OFF)

# 下面两个 option 的**默认值**单独记成变量：`tests/lift_gpr_defaults.cpp` 断言的是"没有 cache 项时
# option() 用的值 = ON"（显式基线要两个都 OFF —— JOIN 硬依赖 SSA，见下面的 FATAL_ERROR）。
# `*_FROM_CACHE` 记的是"调用 option() **之前** cache 里有没有这一项"：没有 ⇒ 本次用的是默认值，
# 守卫可以进一步断言实际值也是 ON（防"默认值被硬改"）；有 ⇒ 可能是显式 opt-out，只提示不判红。
set(_LIFT_AOT_GPR_SSA_DEFAULT ON)
set(_LIFT_AOT_GPR_SSA_JOIN_DEFAULT ON)
if(DEFINED CACHE{LIFT_AOT_GPR_SSA})
    set(_LIFT_AOT_GPR_SSA_FROM_CACHE ON)
else()
    set(_LIFT_AOT_GPR_SSA_FROM_CACHE OFF)
endif()
if(DEFINED CACHE{LIFT_AOT_GPR_SSA_JOIN})
    set(_LIFT_AOT_GPR_SSA_JOIN_FROM_CACHE ON)
else()
    set(_LIFT_AOT_GPR_SSA_JOIN_FROM_CACHE OFF)
endif()

# region 内 SSA 第一级：单前驱直连边不切断（值以 SSA 直传）。
option(LIFT_AOT_GPR_SSA
       "region-SSA level 1: keep single-predecessor direct edges intact (default ON; OFF = byte-identical baseline)"
       ${_LIFT_AOT_GPR_SSA_DEFAULT})

# region B Phase 1：删单前驱块出口的 %st store；硬依赖 LIFT_AOT_GPR_SSA（下面直接拒）。
option(LIFT_AOT_GPR_SSA_JOIN
       "region-SSA Phase 1: delete single-predecessor block-exit %st stores (default ON; requires LIFT_AOT_GPR_SSA)"
       ${_LIFT_AOT_GPR_SSA_JOIN_DEFAULT})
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
