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

# 落地（2026-12-11，用户裁决）：宿主 call / `lift_dyn` 正常返回（`%r == resume`）但 resume 块不在
# 本分量时，把 `ret i32 resume`（回 trampoline 查表派发）换成对已知 owner 的 `tail call` + `ret i32 %r`。
# 默认 **ON**；`-DLIFT_AOT_RESUME_TAIL=OFF` 回退到**逐字节相同**的旧形状。
# 保守判据与 skip 分项见 `src/gen/lift_gen_emit.h`。
option(LIFT_AOT_RESUME_TAIL
       "Tail-call the known owner for cross-component host-call resume EAs (default ON; OFF = old byte-identical shape)" ON)

# 落地（2026-12-11，用户裁决）：`emitEdge` 的跨分量出口（`ret i32 <EA>` 回 trampoline 查表派发）
# 在目标 owner 已知且可结构化时，换成对 `lift_cc_<owner>` 的 `tail call` + `ret i32 %r`。
# 默认 **ON**；`-DLIFT_AOT_EDGE_TAIL=OFF` 回退到**逐字节相同**的旧形状。
# 判据（= `tailCallEdge` 同一套）与 skip 分项见 `src/gen/lift_gen_emit.h`。
option(LIFT_AOT_EDGE_TAIL
       "Tail-call the known owner for cross-component block-edge exits (default ON; OFF = old byte-identical shape)" ON)

# 落地（2026-12-11，用户裁决）：`emitCall` 的静态目标分支把 caller 侧判据从 `selfStructured()` 放宽成
# `selfStructured() || LIFT_AOT_HOST_CALL_NONSTRUCT` ⇒ 非结构化 caller 对可结构化 callee 的静态
# `call` 也发宿主 `call`。callee 侧结构证明 / shim / 钩子判据**不动**；
# 默认 **ON**；`-DLIFT_AOT_HOST_CALL_NONSTRUCT=OFF` 回退到**逐字节相同**的旧形状。
# 转化站点数见 `.ll` 头行 `; host-call-nonstruct sites=N`。
option(LIFT_AOT_HOST_CALL_NONSTRUCT
       "Emit the host call for non-structured callers whose static callee is structurable (default ON; OFF = old byte-identical shape)" ON)

# I6 宿主 call 深度探针；默认 OFF（探针从不触发，却会把 __text 抬高约 17%）。
option(LIFT_AOT_HOST_DEPTH_GUARD
       "Emit the I6 host-call-depth probe in lift_tick (+_Exit(70)); default OFF = no probe (no __text cost)" OFF)

# P0（2026-12-13）：函数边界恢复 + 跳表 devirt。ON ⇒ 产品 AOT 生成命令带 `--devirt-jmptab`：
# 分区收敛后把"跳表项自己的分量"并回 site 的 owner 函数，并把 `jmp ds:jpt_*` 发成函数内 `switch`
# （默认边仍是 `@lift_dyn`，语义不变）。
# ⚠ OFF 只关**这一条 flag**（生成命令除它之外一字不变），⛔ **不是"回到改前形状"**：
#   `aot/closure.txt` 里 +99 行 `# why: ida-fn-start`（P0 的手工 overlay，见该文件头注）是**无条件的输入**
#   ⇒ OFF 档仍是 11,078 个 `define`（3,376 根、不 devirt = gen99），不是改动前的 10,979 个。
#   要回到真正改前的形状必须**同时**回退 closure.txt 的那 99 行。
option(LIFT_AOT_DEVIRT_JMPTAB
       "P0: fold jump-table case roots back into the owner function and emit an in-function switch (default ON; OFF = old shape)" ON)

# P2a（2026-12-13，原型，**缺省空 = OFF**）：只把**一个** component root 的 body 切成
#   `%GuestRet @g_<EA>(ptr %host, ptr %mem, i32 %ret_ea)` + 一个**同名旧 ABI wrapper**
#   （wrapper 仍 `i32(ptr %cpu, ptr %mem, i32 %ea)` ⇒ 派发表 / `lift_dyn` / 其它函数零改动）。
#   空 ⇒ 生成命令一字不变、产物逐字节不变。
#   非空 = `0x<hex EA>`：CMake 追加 `--proto-dabi <EA>`；生成器**硬拒绝**不是
#   "单 entry / 单块 / `ret` 收尾"的 root（那种 root 需要 D↔old 桥 = 全量 P2，不是本原型）。
#   ⛔ 这是**临时原型开关**，不是生产 ABI；正式 P2 见 `docs/03-emulator/aot-function-abi-design.md` v10/v11（v12 起为 P2b 基线）。
set(LIFT_AOT_PROTO_DABI "" CACHE STRING
    "P2a prototype: cut exactly one component root (hex EA) to D-ABI; empty = off (byte-identical output)")
# ★ P3.5（2026-12-13）：选中但**形状不支持**的 root 退回普通 thunk，并打一次性覆盖报告
#   （`specialized / skipped` + 每根原因），⛔ 不再让整趟生成失败。
#   不支持的形状 = x87 / SSE / fs-gs / shim 桩页块入口 / host hook 入口 / plugin-init 入口 /
#   （非闭包时）多 entry / 多 block / 非 `ret` 收尾 / intrinsic root。
#   缺省 **OFF** ⇒ 那些形状仍然硬失败（P2a / P2b 的既有语义与读数逐字不变）。
#   为什么需要它：P3.5 的"全热函数"第一步就撞上热集第 2 名含 x87（§12 item 7）；
#   把"整构建失败"变成"可量的覆盖缺口"正是 P3.5 的交付物。
option(LIFT_AOT_PROTO_DABI_SKIP
       "proto-dabi: unsupported selected roots fall back to the plain thunk + coverage report (instead of failing)" OFF)
# ★ P3.5（2026-12-13）：`LIFT_AOT_PROTO_DABI` 的**文件**形态 —— 全闭包 3,376 根 ≈37 KB，
#   超 Windows 32 KB 命令行上限 ⇒ 从文件读（文法同 `--proto-dabi`：逗号/空白分隔的 hex EA，
#   `#` 起注释，可一行一个）。缺省空 = 不追加 flag ⇒ 生成命令逐字节不变。
set(LIFT_AOT_PROTO_DABI_FILE "" CACHE FILEPATH
    "proto-dabi: read the selected root EAs from this file (same grammar as --proto-dabi); empty = off")
# ★ P3.5（2026-12-13）：HANDOFF 的**真续接**（`emitProtoHandoff` 的 `pd_cont_*` 嵌套循环）。
#   ⛔ 缺省 **OFF**：实测开着它会让 26 根的最小 D-ABI 复现集崩（`decode-error`），关掉后同一集
#   **跑满 240 帧** ⇒ 正确性优先，修好前不参与默认发射。
option(LIFT_AOT_PROTO_DABI_CONT
       "proto-dabi: re-enable the HANDOFF true-continuation loop (currently breaks a 26-root set)" OFF)
