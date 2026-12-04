# ==== 拆分自顶层 CMakeLists.txt 的产品区（纯搬移，无语义改动；依据 .tmp/cmake/map.md §3/§4）====
# ★ D4（2026-11-24）：S7 判据 4（"无间接 `call`"）的放宽开关，**缺省 ON**。
#   理由 / 语义 / 接受条件见 `src/aot/lift_struct.cpp` 的 `LIFT_S7_RELAX_INDIRECT` 注释与
#   `docs/03-emulator/aot-s7-evaluation.md` §3。回退 = **一行**：`-DLIFT_S7_RELAX_INDIRECT=OFF`
#   （OFF ⇒ 回到"有间接 call ⇒ 整单元判死"的判据，⛔ 不改其它任何一行）。
option(LIFT_S7_RELAX_INDIRECT "S7/D4: allow units with indirect call when their frame is provably restored" ON)

# ★ S7-IAT（REQ-01M86NMT0YJ9V78XS2DZZV364Q）：`call *<IAT 槽>` 的**栈清理字节**按**生成期**的表
#   记账（`src/aot/lift_iat.{h,cpp}`：PE 导入表 × `ShimRegistry`，与运行期 `ShimCall::stdcall_bytes`
#   同一条式子 `(conv == Stdcall) ? argc*4 : 0`）⇒ `analyzeStructure` 的间接 `call` 分支不再一律
#   `kUnknown`。判据 / 停下来的门槛见 `.tmp/reveq/REQ-01M86NMT0YJ9V78XS2DZZV364Q/design.md` §8.3。
#   ★ **缺省 OFF**（回退 = 一行 flag）：OFF ⇒ 8 份 `.ll` 与不带本机制时**逐字节相同**
#   （`lift_gen.cpp` 里整段不编 —— 连模型都不建；`analyzeStructure` 也不查询它，
#   连 stderr 的 `[shim-meta]` 读数都不打）。
#   ⛔ 发射器一行不改：机制改的是"谁进 `structured`"（判据的结论），IR 的发射规则不变。
option(LIFT_S7_IAT "S7: resolve `call *[IAT slot]` cleanup bytes from the shim registry (build-time table)" OFF)

# =====================================================================================
# ★ AOT IR 的**形状**（唯一一处）：N 份 `.ll` + 每份 `clang -c -O2`。
#
#   · `LIFT_AOT_SPLIT=1` ⇒ **今天的单份路径**（`--out out/aot/lift_aot.ll`，产物路径一字不变，
#     逐字节同产物）。回退只需要 `-DLIFT_AOT_SPLIT=1`，⛔ 不用回滚源码。
#   · `LIFT_AOT_SPLIT=N>1` ⇒ `lift-gen --split N --out-dir out/aot` 一次全局分析、输出分 N 份
#     （按分量根 EA 升序贪心分桶），每份一条 `clang -c -O2`，N 个 `.obj` 全链进 AOT。
#   · **只有一份形状**：release 与 dev 都是这一个形状（⛔ 不搞两套 preset、⛔ 不搞 `-O1`/`-O0` 档）。
#     依据与读数：`.tmp/aot/irsplit/design.md` §3.3 / `.tmp/aot/irsplit/impl-report.md`。
# =====================================================================================
set(LIFT_AOT_SPLIT 8 CACHE STRING
    "How many pieces to split the AOT IR into: 1 = single-file path (today's shape); N>1 = greedy buckets over component-root EA ascending (N = 8 is the decided value)")
# =====================================================================================
# ★ LTO 档：**APPLE + WIN32 默认 ON**（2026-11-17 用户裁决：只要有可见优化就接受默认开；2026-11-18 win32 验证通过），
#   Linux 默认 OFF（未验证）。
#
#   为什么 mac 可以默认开：253cbe0 让生成物带上 `target-cpu` / `target-features` **函数属性**，
#   LLVM 的 `areInlineCompatible()` 那道闸被解开 ⇒ `lift_tick` / `lift_note_write` 真被内联。
#   实测（2026-11-17 / mac arm64 / Apple clang 17 + ld64）：FELLOW 进入窗口墙钟中位 **−12.61%**
#   （10 次交错 run，5/5 对全负）、`_lift_tick` 站点 **−86.4%**、`_lift_note_write` **−100%**、
#   语义指纹 10/10 逐位相同。代价：AOT 链接 **37.42 s / 3.03 GB**（OFF 0.16 s / 250 MB）、
#   `__text` **+3.14%**。读数与复现配方：`docs/03-emulator/aot-lto-evaluation.md` §10。
#
#   ★ win32 也已实测（2026-11-18 / clang-cl + lld-link 22.1.2）：窗口墙钟中位 **−9.25%**（5/5 对同向）、
#   `lift_tick` 调用 **104,750 → 0**、`lift_note_write` **39,075 → 0**（两者的函数体在反汇编里已不存在）、
#   `lift_dyn` +0.17%（不内联，与 mac 同向）、`__text` **−3.70%**、语义指纹 10/10 相同、
#   ctest 全绿。代价：AOT 链接 **100.1 s / 927 MB**（OFF 0.71 s）。读数：同文档 §12。
#   ⚠ **win32 有一个结构性障碍**：RelWithDebInfo 的 MSVC 默认 flags 带 `/Ob1`（"只内联标了 inline 的函数"），
#     clang-cl 把它落成函数级 **`noinline`** ⇒ `lift_tick` / `lift_note_write` / `lift_dyn` 的 IR 定义带
#     `noinline`，LTO **结构上**内联不了它们（实测：不解这一档时调用 104,750 → 105,617，一条没少、窗口 +2.75%）。
#     ⇒ `LIFT_AOT_LTO_ABI` 那条单点给 `lift_abi.cpp` 追加 `/Ob2`（**只在 WIN32**：clang 不认 `/Ob` 系列）。
#     这一段是"为什么 win32 上 LTO 真的有效"的唯一原因，⛔ 不要删。
#
#   ⛔ Linux 默认 OFF：LTO 只在 mac（Apple clang 17 + ld64）与 win32（clang-cl + lld-link 22.1.2）实测过，
#   Linux（ld.lld）未验证。要在 Linux 上试：`-DLIFT_AOT_LTO=ON`（未验证）。
#   回退（任一平台遇到问题）：`-DLIFT_AOT_LTO=OFF`（一行，⛔ 不用回滚源码）。
#
#   OFF ⇒ 逐字节 = 旧形状：`-c -O2` · `-flto` 被 configure 期硬闸拒绝 · shape = `splitN-O2`。
#   ON  ⇒ `LIFT_AOT_CLANG_FLAGS` 变 `-c -O2 -flto`；`-flto` 不再被硬闸拒绝（仍拒
#         `-O0/-O1/-Os/-Oz/-flto=thin/llc`）；`emulator-lift-aot` 的**链接行**也带 `-flto`
#         （lld-link 会打一条 `ignoring unknown argument '-flto'` 的 **warning** 并忽略它 —— 它
#         **自动**识别 bitcode 跑 LTO；ld64 / ld.lld 则需要这个参数才跑 LTO 后端）。
#   `LIFT_AOT_LTO_ABI`（仅 ON 时有效）= `src/runtime/lift_abi.cpp` 也编成 bitcode ⇒
#     `lift_tick` / `lift_note_write` / `lift_dyn` 才有机会被内联进 AOT（WIN32 再加 `/Ob2`，见上）。
#   `LIFT_AOT_LTO_RUNTIME`（仅 ON 时有效）= 整个 `emulator-lift-runtime`（含 shim）都编 bitcode。
#     ⛔ 默认 OFF：B2 那轮实测整库 LTO 只让 runtime 变大、无收益。
#
#   ⚠ 这是**默认形状**（不是实验档）：改默认值 / 改形状前先读 §10（mac）与 §12（win32）的读数与代价。
# =====================================================================================
if(APPLE OR WIN32)
    set(_LIFT_AOT_LTO_DEFAULT ON)
else()
    set(_LIFT_AOT_LTO_DEFAULT OFF)
endif()
option(LIFT_AOT_LTO "AOT IR + final link use -flto (APPLE / WIN32 default ON; Linux default OFF = unverified)"
       ${_LIFT_AOT_LTO_DEFAULT})
option(LIFT_AOT_LTO_ABI "Under LTO, also compile src/runtime/lift_abi.cpp as bitcode (tick/note/dyn can be inlined)" ON)
option(LIFT_AOT_LTO_RUNTIME "Under LTO, compile the whole emulator-lift-runtime (incl. shims) as bitcode" OFF)
if(NOT APPLE AND NOT WIN32 AND NOT LIFT_AOT_LTO)
    message(STATUS
        "emulator-lift-aot: LTO defaults to OFF on Linux (unverified); enable it with -DLIFT_AOT_LTO=ON (unverified)")
endif()
# =====================================================================================
# ★ `LIFT_AOT_NOTE_WRITE`（本单）：AOT 的 guest store 前是否发 `lift_note_write`（SMC 失效记账）。
#
#   为什么默认 **OFF**：AOT 臂的 `cpu.cache = nullptr`（`aot_host.cpp:88`）⇒ `lift_note_write →
#   noteGuestWrite(nullptr, …)` 是 **no-op**；只有 `LIFT_WATCH`（opt-in 诊断）还会去读它。
#   而它每个 guest store 之前**都要** `syncBeforeHostCall()`（= `flushTick() + flushRegs()`）——
#   默认关时那是一笔**纯税**（实测读数见 `src/aot/lift_gen_emit.h` 的 `GenIrTarget::note_write` 头注）。
#   ⇒ Release / RelWithDebInfo 默认**完全不发射**（call / `declare` / `used_note_write` 都不出现）；
#     要在 debug / 诊断构建里观测 SMC（配合 `LIFT_WATCH`）才 `-DLIFT_AOT_NOTE_WRITE=ON`。
#   ★ ON ⇒ 生成物与开这项之前**逐字节一致**（既有行为原样保留）。
#   ⛔ 只 gate **发射**：运行时的 `lift_note_write` / `noteGuestWrite` 仍被 `X86::writeMem`、
#     `exec_string` 与若干测试直接调用 ⇒ 一行都不删。
# =====================================================================================
option(LIFT_AOT_NOTE_WRITE
       "Emit lift_note_write for AOT guest stores (debug/diagnostic only; OFF in release)" OFF)

# =====================================================================================
# ★ `LIFT_CLOCK_DIRECT`（direct-clock，2026-11-30）：A 站点表里 `def->fast == ClockMs` 的子集是否
#   发 `@lift_clock_ms_direct`（缺省 **ON**）。
#   · OFF ⇒ 给 `lift-gen` 传 `--no-clock-direct`：站点仍发 `@lift_shim_reg`（= **A-only** 的
#     逐字节生成物）⇒ A/B 的**控制臂**（运行时 `--no-clock-direct` 仍会付一次 helper 调用 + 闸门）。
#   · ⛔ 不是新的 build target；与 `LIFT_AOT_NOTE_WRITE` 同一种"只 gate 发射"的小选项。
# =====================================================================================
option(LIFT_CLOCK_DIRECT "Emit @lift_clock_ms_direct for ClockMs A-sites (default ON; OFF = A-only IR)"
       ON)

# =====================================================================================
# ★ `LIFT_SHIM_DIRECT`（Peek direct，2026-11-30）：**绝对 IAT 槽**站点里 `PeekDirect` 的导入是否
#   发 `@lift_peek_direct`（缺省 **ON**）。
#   · OFF ⇒ 给 `lift-gen` 传 `--no-shim-direct`：站点仍发 `@lift_shim_import`（= **今天**的逐字节
#     生成物）⇒ A/B 的**控制臂**（运行时 `--no-shim-direct` 仍会付一次 helper 调用 + 闸门）。
#   · ⛔ 不是新的 build target；与 `LIFT_CLOCK_DIRECT` 同一种"只 gate 发射"的小选项。
# =====================================================================================
option(LIFT_SHIM_DIRECT "Emit @lift_peek_direct for PeekDirect absolute IAT slots (default ON; OFF = today's IR)"
       ON)

# =====================================================================================
# ★ `LIFT_AOT_GPR_LIVE_FLUSH`（REQ-01M8RBYJ8JS54DCEJHEKD0M6E9 阶段 1，2026-12-01）：
#   内部 `br` / `jcc` / 单元内 `jmp` 的块出口 `%st` 回填是否按**目标块的 GPR live_in** 过滤
#   （缺省 **OFF**）。
#   · OFF ⇒ 不给 `lift-gen` 传 `--gpr-live-flush` ⇒ 生成命令与今天**一字不差**、产物逐字节相同。
#   · ON  ⇒ 只少 `store i32 …, ptr %tN, align 4` 行；GEP / 临时编号 / 属性 / 头注释一律不动
#            （守卫 `tests/lift_gpr_live_flush.cpp` 断言"删掉这些行后 OFF/ON 逐字节相同"）。
#   ⛔ **不用环境变量**：OFF 的逐字节不变必须由构建命令决定（见设计单 §6.1）。
#   ⛔ 不是新的 build target；与 `LIFT_AOT_NOTE_WRITE` 同一种"只 gate 发射"的小选项。
# =====================================================================================
option(LIFT_AOT_GPR_LIVE_FLUSH
       "Filter internal br/jcc %st write-back by target GPR live_in (default OFF = byte-identical IR)" OFF)

# =====================================================================================
# ★ `LIFT_AOT_GPR_SSA`（region 内 SSA 第一级：单前驱直连边不切断，2026-12-01）：
#   边 P→Q 满足判据时 P 出口不写 `%st` 的 GPR 槽、Q 入口不读 `%st`，值以 SSA 直传（缺省 **OFF**）。
#   实施契约 = `docs/03-emulator/aot-region-ssa-design.md`（判据 / 快照 / 解耦 / 守卫唯一真源）。
#   · OFF ⇒ 不给 `lift-gen` 传 `--gpr-ssa` ⇒ 生成命令与今天**一字不差**、产物逐字节相同
#           （preds/succs 段整段不跑 ⇒ 结构性）。
#   · ON  ⇒ **只少 `%st` load 行**：目标块入口不读 `%st`（用前驱出口快照的 SSA 值），
#           P 的块出口 flush **照发** ⇒ `%st` store 一条不变（父级裁决：A 级 = 纯 load 侧）。
#   ⛔ **不用环境变量**（与 `LIFT_AOT_GPR_LIVE_FLUSH` 同一条理由：OFF 的逐字节不变必须由构建命令决定）。
#   ⛔ 不是新的 build target；与 `LIFT_AOT_NOTE_WRITE` 同一种"只 gate 发射"的小选项。
# =====================================================================================
option(LIFT_AOT_GPR_SSA
       "region-SSA level 1: keep single-predecessor direct edges intact (default OFF = byte-identical IR)" OFF)

# =====================================================================================
# ★ `LIFT_AOT_GPR_SSA_JOIN`（region B · **Phase 1 = 单前驱 store 删除**，2026-12-02）：
#   块出口 flush 时，若某 dirty 槽的目标块**都只有一个归一化 guest 级前驱**（= 本块）、`esc` 证明
#   这个值在下游没有观察点、且读它的目标拿得到 seed ⇒ **抑制这条 `%st` store**（Phase 1 不落 phi）。
#   实施契约 = `docs/03-emulator/aot-region-ssa-design.md` + `.tmp/regionb-review/review.md`。
#   · OFF ⇒ 不给 `lift-gen` 传 `--gpr-ssa-join` ⇒ 生成命令与今天**一字不差**、产物逐字节相同。
#   · ON  ⇒ 只少 `store i32 …, ptr %tN, align 4` 行；⛔ 不新增任何行（不发 phi / 不补 load）。
#   · **硬依赖 `LIFT_AOT_GPR_SSA`**：B 的 seed 复用 A 的 `cacheFree` / 出口快照 / 归一化 ⇒ configure
#     期直接拒（与 `lift-gen` 的 exit 2 同一口径，⛔ 不留"构建能过、产物丢值"的路）。
#   ⛔ 不用环境变量（与 `LIFT_AOT_GPR_LIVE_FLUSH` 同一条理由：OFF 的逐字节不变必须由构建命令决定）。
# =====================================================================================
option(LIFT_AOT_GPR_SSA_JOIN
       "region-SSA Phase 1: delete single-predecessor block-exit %st stores (default OFF; requires LIFT_AOT_GPR_SSA)"
       OFF)
if(LIFT_AOT_GPR_SSA_JOIN AND NOT LIFT_AOT_GPR_SSA)
    message(FATAL_ERROR
            "LIFT_AOT_GPR_SSA_JOIN=ON requires LIFT_AOT_GPR_SSA=ON (region B Phase 1 seeds target blocks "
            "from region A exit snapshots)")
endif()

# ★ `LIFT_AOT_S7_CONTAGION_RELAX`（传染条款放宽，`.tmp/aot-gpr-ssa/s7-poison/design.md` 的 `RELAX-SAFE`）：
#   ③ 的 `∀callee structured` 传递闭包是否**整条不跑**（缺省 **ON** = `structured(F) = selfOk(F)`）。
#   · ON  ⇒ 不给 `lift-gen` 传开关（CLI 缺省就是 ON）⇒ 生成命令与今天一字不差。
#   · OFF ⇒ 传 `--no-contagion-relax` ⇒ 8 份 `.ll` 与 `round1/ll-off` **逐字节相同**（回退面）。
#   ⛔ 不用环境变量（与 `LIFT_AOT_GPR_LIVE_FLUSH` 同一条理由：回退面必须由构建命令决定）；
#   ⛔ 不是新的 build target；⛔ 不改任何发射形状（只决定谁进 `structured`）。
option(LIFT_AOT_S7_CONTAGION_RELAX
       "Drop the all-callee structured closure (default ON; OFF = byte-identical to round1/ll-off)" ON)

# ★ `LIFT_AOT_HOST_DEPTH_GUARD`（I6 宿主 call 深度守卫，缺省 **OFF**）：
#   ON  ⇒ `lift_tick` 里带深度探针（`runtime/host_depth.h`：宿主栈深度 / 上限 / 越限 `_Exit(70)`），
#          CTest `lift-aot-host-depth` 才注册；
#   OFF ⇒ 探针**整段不编**（`lift_tick` 逐字回到"只加 insns"）⇒ 默认档的 `__text` / 指令数与
#          "只有传染解除、没有探针"的那一档**逐字节相同**，且 `lift-aot-host-depth` **不注册**
#          （⛔ 不留一个永远 skip 的用例）。
#   ★ 为什么缺省 OFF（2026-12-01 父级裁决）：这个守卫在真场景里**从不触发**（实测最大深度 1,984 B
#     vs 8/32 MiB 的宿主栈），而 `lift_tick` 会被 LTO 内联进 74,691 个站点 ⇒ 探针把 `__text` 从
#     14,251,240 抬到 16,739,868（**+2,488,628 B / +17.46%**）。一个从不触发的诊断守卫不该占默认档
#     17.5% 的代码体积：它会污染 I-cache，也会让以后每一次 A/B 都先付掉自己仪器的一部分。
#   ★ ⛔ 不用环境变量（与 `LIFT_AOT_GPR_LIVE_FLUSH` 同一条理由）："探针在不在"必须是**构建期**决定，
#     否则"默认档没有仪器"这句话没法由产物证明。
option(LIFT_AOT_HOST_DEPTH_GUARD
       "Emit the I6 host-call-depth probe in lift_tick (+_Exit(70)); default OFF = no probe (no __text cost)" OFF)
