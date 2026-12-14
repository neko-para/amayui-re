# ON 全闭包 `table lookups` 差距归因与下一批转换（只读审计）

- 日期：2026-12-14（+08:00）· 仓 `/Users/nekosu/Documents/Projects/amayui-re`
- 审计时 HEAD：`42ad1663`（`git status --porcelain` 空；`node tools/experience.mjs status` = INACTIVE）
- 测量读数来自 `.tmp/measure2/report.md`（HEAD `e692bfb3`，产品码 = `8b1723a3` D→U 真调用；macOS arm64，split=1，ON/OFF 各 10 跑中位）
- 构建树收工状态：`apps/emulator-lift/out` 为 **OFF / split=8**（`LIFT_AOT_PROTO_DABI=` / `PROTO_DABI_FILE=` / `SKIP=OFF` / `SPLIT=8`）
- ⛔ 本审计未改产品代码、未构建、未跑游戏、未 commit；只读 `.tmp/**`、`out/aot/*.ll`、`src/gen/**`、`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`

> **静态读数口径警告**：当前 ON 的 `.ll` 没有留档（构建后被 `out/` 还原成 OFF 了）。下面 ON 的静态站点数取自
> `.tmp/v13-full/split1/lift_aot.ll`（sha256 `536d7154f7cf3b23a9ef61c9a7fcb65f539b554efaada1d33e59ee595fd51ac0`，
> **D→U 之前**的旧 ON，HEAD `15c8475e`，与 `.tmp/v13-full/m2m3.md` 一致）。当前 ON 与它的差别按
> `.tmp/du-call/report.md` 校正：新增 `1,213` 处 `call %GuestOut @lift_call_guest(...)`，对应旧 ON 的 1,213 个
> D 体静态 guest-call HANDOFF 站点。**当前 ON 的精确静态 handoff 总数需要下一次留 `.ll` 复核**（见附录）。

---

## 结论摘要

- **最大来源**：**D 体的非局部出口 HANDOFF**，其中静态面上最大的是 **跨分量 `jmp`/`jcc`/fallthrough**（旧 ON 静态 1,822 处：jcc 出口臂 1,251 + 内联静态 571；目标 1,340 个是 D root、482 个是非 root/U entry），其次是 **D 体动态/间接调用**（254 处静态）。数值上：ON 的 lookups = `dispatches` 2,227,211.5（进入特化 D wrapper）+ **1,174,482.0**（进入 old/U body 的派发）；OFF 总共 2,243,809.5，因此 ON−OFF 的 1,157,884 几乎全部落在后一条 old/U entry 上（`1,174,482 − 16,598`）。**未迁 shim 槽不是来源**：D 体里未迁槽的站点为 **0**（有就会构建期 `fail`），310 个导入槽里只迁了 12 个；已迁 12 槽的 `%ShimOut` 壳在 boot-240 只执行 3,929 次，即使按最乐观的 2 lookups/次算也只有 7,858 次，占差距 0.68%。
- **下一批**：把 **D 体的静态跨分量 `jmp`/`jcc`/fallthrough** 从 HANDOFF 改成**同帧真转移**：目标为 D root 时直接 `call @g_<target>_s(host, mem, %ret_ea, in)` 并传播 status/payload；目标为非 root/U entry 时复用现有 `@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, %ret_ea)`。`mustDispatchAt` 钩子、动态目标、call-resume 在分量外的出口继续 HANDOFF（第一批不改）。D 体动态调用作为第二批。
- **预期 lookups**：每个被转换且实际执行的非局部转移至少消掉一次目标派发的 table lookup（链式转移则每个中间转移消 1 次），预测 `L_after ≈ L_now − E_tail`（`E_tail` = 被转换站点的动态执行次数）。若 `E_tail` 达到 ~1.0–1.2M（即差距的大头），`table lookups` 应回落到 **OFF 量级 ≈ 2.2–2.5M**；可复核目标写成 **10 跑中位 ≤ OFF×1.10 ≈ 2,470,000**（以及 `lookups − dispatches` 的残差必须能被新计数器的 `handoff_dyn + handoff_resume + 钩子` 解释）。达不到就说明下一来源不是跨分量 jmp/jcc，先把计数器落下来再拆。

---

## Q1 · 1.16M 额外 lookups 的来源分类

### 1.1 先给精确账（能用现有 stats 直接拆的）

| 量 | ON（10 跑中位） | OFF（10 跑中位） | 说明 |
|---|---:|---:|---|
| `table lookups` = `dispatch : lifted` | **3,401,693.5** | **2,243,809.5** | 20/20 跑逐位相等；misses 恒 0 |
| `proto-dabi: dispatches`（= `lift_proto_host` 进入） | **2,227,211.5** | 无（OFF 不发射） | 只数 **D root entry** 的 wrapper 进入 |
| 残差 `U = lookups − dispatches` | **1,174,482.0** | n/a | 派发落到 **old/U body**（非 D root 的 entry） |
| `proto-dabi: d2d-calls` | 170,622 | 无 | D→D 站点进入（动态） |
| `proto-dabi: d2d-ok` | 149,766.5 | 无 | 其中 status 0 返回 |
| `proto-dabi: shim-shell` | 3,929 | 无 | `%ShimOut` 壳真正执行次数 |
| `proto-dabi: shim-bytes` | 314,320 | 无 | = 3,929 × 80 B |
| `dispatch : shim` | 535,688.0 | 539,904.5 | 单独的 shim 派发，**不在** table lookups 里 |
| `probe : lift_dyn lookups` | 1,230,049 | 1,317,357 | **另一条计数器**（不记入 table lookups） |
| `probe : lift_dyn misses` | 473,530.5 | 498,377.5 | 同上 |
| `table entries / misses` | 35,345 / 0 | 35,345 / 0 | 表没变大、没 miss |

- **恒等式**：`table lookups = dispatches + U` ⇒ `U = 3,401,693.5 − 2,227,211.5 = 1,174,482.0`。
- **差距**：`3,401,693.5 − 2,243,809.5 = 1,157,884 = U − 16,598`，其中 `16,598 = OFF − dispatches`。
- ⇒ 数值上，ON 比 OFF 多出的部分**不能在“D wrapper 进入”里找原因**（ON 的 `dispatches` ≈ OFF 的全部 lookups）；它几乎全部是 **old/U entry 的额外派发**。`d2d-calls` / `shim-shell` / `lift_dyn` 都不是 1.16M 的载体。
- **为什么把来源锁定在 D 体非局部出口**：OFF 的 U 体里，静态 guest call / 跨分量 jmp/jcc 在可结构化时是**同帧** `call i32 @lift_cc_*` / `tail call i32 @lift_cc_*`；U→D 的静态调用又被 `uCallCallee` 改道 `@lift_old_<root>`（U 体），所以 OFF 的 D root 也不会因“U 调 D”而进 D wrapper。ON 的 D 体里只有 D→D、D→U、`%ShimOut` 壳三类是同帧；其余全部 `emitProtoHandoff`。因此相对 OFF，**只有“D 体把原本可同帧的转移改成 HANDOFF”这一类会新增 trampoline 边界**；非结构化/钩子/动态等 OFF 本来也派发的部分不是新增量。

### 1.2 分类表

> “静态站点数”默认指旧 ON `.ll`（D→U 前）；“当前 ON” = 旧 ON + 已确认的 1,213 处 D→U 转换（其余未变，因为当前 ON `.ll` 未留档）。
> “能否拆”= 现有 `--stats` 能否直接给出该类动态量。

| 来源 | 静态站点数 | 动态量级 | 能否从现有计数拆 |
|---|---|---|---|
| **① D 体里未迁 shim 槽**（`shimShellMigrated == false`） | **0**（D 体里）。全镜像 imports=310，已迁 12，未迁 298；136 个根因 S5 `matches no migrated shape` 被 skip（其中 92 个根含 `call [未迁 IAT 槽]`） | **0 额外 lookups**：这些根不是 D 体，退化成 U 体，shim 调用走 `@lift_shim_import`/`@lift_shim_reg` 的**同帧**路径，不回 trampoline 查表 | 能（构造即 0）。当前 ON 若真有 D 体未迁槽站点，生成会 `fail("proto-dabi v13 S5: ...")`，不会绿 |
| **② D 体 `emitProtoHandoff`：跨分量 `jmp`/`jcc`/fallthrough** | 旧 ON **1,822** = jcc 出口臂 1,251 + 内联静态 571；按目标分 1,340 个 D root + 482 个非 root（571 个内联站点里 353 root/218 nonroot） | **未知；最大候选**。每个动态转移 = 一次 HANDOFF；转换后至少省 1 次目标 lookup；链式转移每个中间转移省 1 次 | **不能**。只有总 U 和“求差”；需要按来源的计数器或逐项消融构建 |
| **③ D 体动态/间接调用**（`; S5/D dynamic-call`） | **254** 个静态站点（旧 ON 与当前 ON 同） | **未知**；与 `lift_dyn lookups` 是两条计数器（ON 的 1.23M 主要是 U 体同帧 `@lift_dyn`）。OFF→ON 的 `lift_dyn lookups` 降 87,308 可作为“D 体动态调用量级 ≤ 约 0.1M”的**粗估**，不是拆分 | **不能**；当前运行期没有 D 体动态调用计数 |
| **④ D 体静态 guest call（S5/B）** | 旧 ON **1,213**（全部在 D 体）；当前 ON 这些目标 HANDOFF 已变成 **1,213 处 `call @lift_call_guest`**。成功臂 resume 在分量外的残留 `emitProtoHandoff(ret)` 约 10–15%（参照 D→D 373/3,620、壳 7/50，估 ~120–180 处） | 已观测：D→U 这一改动让 `table lookups` 3,899,901 → 3,400,948（−498,953，−12.79%，单次代表跑） | **部分能**：改前/改后总差能测；逐来源不能 |
| **⑤ D 体 call-resume 在分量外**（D→D / 壳 / D→U） | 旧 ON：D→D 373 + 壳 7；当前 ON 另加 D→U 成功臂 ~120–180（见④） | 未知。**OFF 在 resume 出分量时也 `ret i32` 派发**（`emitCallReturnCheck`），所以这一类本身不是“ON 比 OFF 多”的来源，只是占着 U 残差 | 不能；需要计数器 |
| **⑥ D 体钩子 / `emitEdge` fallthrough** | 2 个 host hook EA（`004BA718`/`004BAA33`）；旧 ON 没看到以这两个 EA 为目标的 HANDOFF（571 内联里 grep 目标=0）；其余 fallthrough 属于 ② 的 571 | 极小；钩子必须保持 HANDOFF（`mustDispatchAt`） | 不需要单独拆；钩子静态可数 |
| **⑦ U 分量内部（U→U）** | 旧 ON（741 skipped roots + 460 个 old body）：`call i32 @lift_cc_` 19,521 · `tail call i32 @lift_cc_` 3,380 · `ret i32` 48,732；`call i32 @lift_dyn` 3,483 | U→U 静态 call/tail call **同帧**，不查表；只有 `ret i32` 出口/被派发进入 U 才进 lookups。`lift_dyn` 的 1.23M **不在** table lookups 里 | U 内部机制不贡献新 lookups；其“被进入”的 1.174M 已计入 U 残差，但来源不可拆 |
| **⑧ U→D（gate 后走 `lift_old_`）** | 旧 ON：`call i32 @lift_old_` 460（0 个 `tail call`）；当前代码对每个 D 分量都发 U 体（旧 ON 的 460 是生成时点差异，不是语义差异） | **0**：U 体静态调用 D root 由 `uCallCallee` 改道 `@lift_old_<root>`，同帧执行，不进 D wrapper、不查表 | 能（构造即同帧） |
| **⑨ D→D 直呼** | 3,620 个静态 `call %g_<t>_out @g_<t>_s` | 动态 `d2d-calls` 170,622；同帧，不查表 | 能（`d2d-calls`） |
| **⑩ 其它：`lift_proto_step` / feeder / winmm / SEH / 窗口消息 / 合成续延** | — | `proto-dabi-ctx`：role=main 2,228,114，feeder/winmm/seh **均 0**；`synthetic` 定时器 0、SEH raise 0；`sync-call=0`；`[msg] dispatch` 0 行（上一轮 m3 现场） | 能（role 位图与 synthetic 行）；对 1.16M 可忽略。`aot_winmm` 自己的 stats 与主线程 `table lookups` 不是同一条账，本轮未混入 |

### 1.3 为什么“未迁 shim 槽 → 2 次 dispatch”这条假设不成立

- S5a 已删掉旧 `mode 0` 五分类路径：D 体里 `call [未迁 IAT 槽]`、`call <未迁 thunk>`、`call %reg`（`import_call_sites` 里槽不在迁移清单）都会走到
  `emitProtoCall` 末尾的 **`fail("... matches no migrated shape (shim shell / D->D / HANDOFF)")`**。
- 产品生成是绿的（`specialized=2635 skipped=741 of 3376`），所以 **D 体里不存在未迁槽站点**；有的话会直接构建失败，而不是悄悄 HANDOFF。
- 未迁槽只出现在 **被 skip 的 136 个根**（跳因就是这条 S5 fail）里；这些根整体退回 U 体，shim 调用走 `lift_shim_import` 同帧路径，**没有 2 次 table lookup**。
- 136 个 S5-skip 根的 136 个 call site 解码（PE 字节 + IAT 槽名）：92 个是 `call [IAT 未迁槽]`，30 个 `call imm`，14 个 `call reg`。所以“未迁槽”碰不到 D 体。
- 另外 `%ShimOut` 已迁 12 槽的 50 个静态站点 / 3,929 次动态执行，就算全部按 2 lookups/次也算不出 1.16M。

### 1.4 动态来源的估计式与取证建议

**现有可写出的估计式**：

- `E_cross_tail` = 被转换的跨分量 jmp/jcc/fallthrough 动态执行次数；转换后理论减少量 = `E_cross_tail`（每个中间 HANDOFF 省 1 次 target lookup；链式时链内每个中间边省 1）。
- `E_dyn_call` = D 体动态调用动态执行次数；转换后理论减少量 = 每次最多 1–2 次（target + resume 是否落回 trampoline）。目前只能从 `lift_dyn lookups` 的 OFF→ON 差（−87,308）粗估其量级。
- `E_resume_outside` = call-resume 出分量的动态次数；OFF 也在同一位置派发，**净差贡献 ≈ 0**。
- `E_hook` = 钩子目标动态次数；静态候选只有 2 个 EA，且旧 ON 没看到以它们为目标的 HANDOFF。

**最便宜的精确拆法（建议下一轮同时做）**：加 **opt-in / 诊断构建**的计数器（默认产品档零成本或仅在 `LIFT_PROTO_DABI_STATS` 下），按 HANDOFF 来源分桶：
`handoff_jmp` / `handoff_jcc` / `handoff_edge` / `handoff_hook` / `handoff_dyn_call` / `handoff_resume_d2d` / `handoff_resume_shell` / `handoff_resume_du`。
另可分“派发落点”：D root entry / old-body non-root entry / shim stub。现有 `dispatches` 与 `table lookups` 只能给“D vs 非 D”，给不了来源。
备选（不用改运行期）：逐类消融构建（每次只把一类 HANDOFF 换成真调用）读 `table lookups` 差；一次 ON 构建约 150 s（本机），比加计数器慢但不动产品热路径。

---

## Q2 · 下一批候选、改动面、风险与守卫

### 2.1 推荐（按收益/风险排序）

| 候选 | 静态站点 | 能省多少 lookups | 改动面 | 风险/守卫 |
|---|---|---|---|---|
| **P0：D 体静态非局部 `jmp`/`jcc`/fallthrough → 同帧真转移** | **1,822**（1,340 D-root 目标 + 482 非 root/U 目标；旧 ON；当前 ON 不变） | 每个被执行的转移省 **1 次**目标 table lookup；链式转移链内每个中间边省 1。若 `E_tail` ≈ 差距大头，ON 可回到 OFF 量级；**不承诺具体数**，用 `L_after ≈ L_now − E_tail` 复核 | `src/gen/lift_gen_emit.cpp`：新增 `FnEmit::emitProtoTailTransfer`（或拆成 `emitProtoTailToRoot` / `emitProtoTailToOld`），接到 `emitTerminator(Op::Jmp)` 的 dabi 分支、`emitJcc` 的 `dabi_closure_` 出口臂、`emitEdge` 的 `dabi_closure_ && !localBlockEdge` 分支；复用并可能按需发 `declare %GuestOut @lift_call_guest`；`lift_gen_emit.h` 可只加读数 | 见下 |
| **P1：D 体动态/间接调用 → 同帧 helper** | **254** 静态 | 每次动态调用命中省 target 与 resume 的 table lookup（上限 ~2×；实际看目标是否 D root / shim / miss）。量级预计 **O(0.1M)**，不是 1.16M 的大头 | `lift_gen_emit.cpp` 的 S5/D 分支；新 runtime helper（类似 `lift_dyn` 但返回 `%GuestOut`，`lookupUncounted` + call，保持 miss/shim 语义） | 动态目标可能是 shim 桩或 miss；不能把 `lookupUncounted` 的 miss 当“已执行”；`cpu.eip` / `kLiftHalt` / `kSehDispatchEa` / pending 标记；只做 D 体站点 |
| **P2：未迁 shim 槽 → `%ShimOut` 壳** | D 体 **0** 站点；298 个未迁槽里 92 个根有 `call [IAT]` | **对 table lookups 没有直接收益**；最多是让 92（或 136 中部分）根从 U 变 D，但会改变它们的 jmp 形状（未做 P0 前可能 *增加* lookups） | `src/gen/lift_iat.h` 的 `shimShellMigrated` 逐槽名单 / 逐槽 ABI 审计；不碰 runtime | 见 2.3；**不推荐作为 lookups 的下一批** |
| **P3：call-resume 出分量 → 轮内续跑** | D→D 373 + 壳 7 + D→U ~120–180 | 对 ON−OFF 净差 ≈ 0（OFF 同样 `ret i32` 派发）；不做 | `emitProtoCall` / `emitProtoCallShell` / `emitProtoCallGuest` 的非本地 resume 出口 | 无收益；跳过 |

### 2.2 P0 的详细风险与守卫

**改动形状（最小版）**：

1. 新增 `FnEmit::emitProtoTailTransfer(target, ret_ea_ssa)`（名字可调），只在 `dabi_closure_`、静态目标、非 `mustDispatchAt`、非 shim 页、非动态目标时进入。
2. 目标 **D root**（`ir_target_.proto_dabi_eas.count(target)`）：
   - 从当前 9 槽构造 `%g_<target>_in`；
   - `%r = call %g_<target>_out @g_<target>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<target>_in ...)`；
   - 把 `%r` 的 status/detail/9 槽重建为 `%g_<current_root>_out` 后 `ret`（status 0 时不要丢 9 槽；当前 `dabiCommitAndReturn` 的 status 0 只写 eip，slot 值靠 `%g_out` 的 payload 由 thunk 写回）。
   - 若 status 非 0，原样传播（与 `pd_d2d_esc` 同形）。
3. 目标 **非 D root / U entry**：
   - `%r = call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 %ret_ea)`；
   - status 0（helper 只在 `next == ret_ea` 时给 0）→ 9 槽落回 SSA，然后按当前帧返回（或 `dabiCommitAndReturn(%ret_ea)`）；非 0（helper 只给 HANDOFF）→ 构 `%g_<current_root>_out` 上抛；
   - 这样把“跨分量 jmp”换成“在**当前 guest 帧**里做一次真调用”：jmp 不压返回地址，调用点不再写 guest 栈；helper 的 `ret_ea` 用当前 D 体入口拿到的 `%ret_ea`。
4. **不在 P0 里改**：`mustDispatchAt(target)`（钩子必须派发）、compute/dynamic jmp（D 体根本没有该形状）、动态 call、call-resume 在分量外、单根模式（`!dabi_closure_`）。
5. 需要在非 D root 分支补 `declare %GuestOut @lift_call_guest`（若本趟还没有 D→U 站点）；split=1/8 的跨 `@lift_cc_<owner>` 可见性要按现有机制检查。

**风险**（逐项，对应题目要求）：

- **ABI / 返回值通道**：不新增 guest ABI；D root 直呼沿用现有 `%g_<F>_in/out`（status/detail/9 槽）与 `%ret_ea`。U 路径复用已经过 217 checks 的 `@lift_call_guest`（`{0, HANDOFF}` 闭集）。注意 status 0 的 9 槽 payload 不能省。
- **varargs / x87 / SSE / sret**：P0 不碰 shim、不碰 varargs；D 体本身已因 x87/SSE 被 skip（741 里的 232 个 x87、1 个 SSE、1 个 MMX/SSE），P0 不会引入并处理这些通道。
- **`take_control`**：不碰 shim 调用点，不新增 `take_control` 生产者；跨分量 jmp 只做 guest 内转移。
- **`%ret_ea` / guest 栈**：`jmp` 不压栈。若函数中途改过 ESP，目标最终 `ret` 的 EA 可能不等于入口 `%ret_ea`；**这一点是安全的**：helper / D body 只在 `next == ret_ea` 时给 status 0，否则给 HANDOFF/BAIL，最终仍交回 trampoline，只是少省一次 lookup。守卫：不要用 `%ret_ea` 去改写 guest 栈，也不要把 `next == ret_ea` 之外当成局部返回。
- **host 栈深度**：D root 直呼是普通 `call`（不是 `musttail`；各根 `%g_<F>_in/out` 是不同命名类型，不能直接保证 `musttail`），长 `jmp` 链会逐层加宿主帧。OFF 对 jmp 用 `tail call`（`emitTailCallTo`）才不会长栈。⇒ **P0 把“跨分量 jmp”从零栈改成了有栈**，这是最大风险。守卫/缓解：先在受控链上测最大 depth；或后续把 D 体入口归一到同一个结构等价签名 / 用 `tail`/`musttail`（设计 §13.3.5 / §4.7 已列为待核）；若无法 tail，至少保留 `LIFT_AOT_HOST_DEPTH_GUARD` 的测试面并在长链用例上红。
- **CFG / phi / dominance**：`emitJcc` 的出口臂当前是 `bb_exit_<EA>_<n>`，没有 phi incoming；改为真调用后仍是终止块，不增加局部 CFG 边；不要复用兄弟块的 `%st`/GEP（`emitProtoHandoffImpl` 已有清 GEP 缓存的前例）。
- **split=8（产品默认）**：`@g_<target>_s` 跨 part 的声明/定义可见性要检查；D→U 的 `ptr @lift_cc_<owner>` 在 split>1 本来就未实测（du-call report 风险 #6）。守卫：P0 至少验证 split=1 和 split=8 各一次构建/指纹。
- **读数口径**：如果非 D root 路径误用 `@lift_cc_<Droot>` 的 wrapper（会进 `pd_go` ⇒ `lift_proto_host`），`dispatches` 会虚增但 `table lookups` 会降；这不是正确判据。守卫：D-root 目标必须直调 `@g_<target>_s`（不经过 `lift_proto_host`）；非 D root 才走 helper。

**守卫清单（只读审计建议，未落代码）**：

1. 生成期硬判据：P0 分支只接受 `dispatchable(target)` 且非 `mustDispatchAt`、非 shim 页、目标可解析 owner；否则保持 HANDOFF / 响亮 `fail`，⛔ 不静默退回。
2. 生成物形状断言：转换站点出现 `call %g_<target>_out @g_<target>_s` 或 `call %GuestOut @lift_call_guest`，且 `i32 1073741824, 0` 的 HANDOFF 不再出现在这些 jmp/jcc 出口；钩子/动态/resume 出口仍保留 HANDOFF。
3. 运行期语义指纹：`exit` + `stop EA` + `frames` + arena 三元组 + `table misses` 逐项一致；`table lookups` 与 `dispatch : lifted` 仍逐位相等；`misses=0`。
4. 读数判据：同一根集/配置的 `table lookups` 至少 3 跑中位；用 `lookups − dispatches` 与新增按来源计数器判断残差。
5. 不把 `dispatches` 单独当收益判据；不把 `insns` / 墙钟当本批判据（本机高负载 A/B 不可用）。

### 2.3 未迁 shim 槽 / `%ShimOut` 的专门评估（为什么不是下一批）

**槽统计（本次实测 PE 解析 + `shimShellMigrated` 源码）**：

- `AGE.EXE` PE 导入条目 **310**（18 个模块；KERNEL32 145 / USER32 62 / GDI32 23 / WINMM 20 / d3dx9_43 19 / ole32 9 / …；`lift_iat.h` 注释里的“328 个导入 thunk”是 thunk EA 口径，不是 310 条导入条目，本次未复核其来源）。
- 已迁槽 **12**：`CreateFileA`、`wsprintfA`、`SetFilePointer`、`ReadFile`、`GetFileAttributesA`、`GetClientRect`、`GetFileSize`、`GetDriveTypeA`、`GetLogicalDrives`、`GetVolumeInformationA`、`MessageBoxA`、`GlobalFree`。
- 未迁槽 **298**。
- D 体里命中已迁槽的静态站点 **50**（12 个槽；对应 `[shim-shell] slots=12`，动态 `shim-shell=3,929`）。
- **D 体里未迁槽站点：0**。若强行在 D 体里留一个，S5a 会让生成直接红；产品的 136 个 S5-skip 根就是这么退回 U 体的。
- 136 个 S5-skip 根里的 92 个根各有一个 `call [IAT 未迁槽]`；按槽名 TOP：`timeGetTime`(8)、`EncodePointer`(6)、`GlobalAlloc`(5)、`LoadLibraryA`(4)、`Sleep`(4)、`CloseHandle`(4)、`EnterCriticalSection`(4)、`GetSystemMetrics`(4)、`CoCreateInstance`(3)、`LeaveCriticalSection`(3)、`GetCurrentObject`(3)、`InitializeCriticalSectionAndSpinCount`(3)…（完整 92 项见附录命令）。

**已迁 12 槽的 ABI / 通道**：

| 槽 | 约定（按 `ShimDef` / `shimShellMigrated` 注释） | 返回通道 | take_control / 快速路径 / 浮点 / `__m128` / sret |
|---|---|---|---|
| `kernel32!CreateFileA` | stdcall，7 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `user32!wsprintfA` | varargs（cdecl 栈口径，caller 清栈） | EAX | 否 / 否 / 无 / 无 / 无（写 `lpOut`） |
| `kernel32!SetFilePointer` | stdcall，4 参 | EAX | 否 / 否 / 无 / 无 / 无（可写 `lpDistanceToMoveHigh`） |
| `kernel32!ReadFile` | stdcall，5 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GetFileAttributesA` | stdcall，1 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `user32!GetClientRect` | stdcall，2 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GetFileSize` | stdcall，2 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GetDriveTypeA` | stdcall，1 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GetLogicalDrives` | stdcall，0 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GetVolumeInformationA` | stdcall，8 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `user32!MessageBoxA` | stdcall，4 参 | EAX | 否 / 否 / 无 / 无 / 无 |
| `kernel32!GlobalFree` | stdcall，1 参 | EAX | 否 / 否 / 无 / 无 / 无 |

- `%ShimOut` 虽带 `st0`/`xmm0` 字段，但 D 体**在生成期就拒绝 x87/SSE 指令**，调用点也**不消费**这两个字段；S3b 已 dropped（0 个可测站点）。本批没有任何浮点 / `__m128` / sret 通道要过壳。
- 已迁槽里 `wsprintfA` 是 varargs、`SetFilePointer`/`ReadFile` 等写 guest 内存——这些在 `%ShimOut` 先例里已成立；**不**把“写 guest 内存”当阻塞，也不把 `wsprintfA` 的 cdecl 当新问题。
- 未迁的 298 个里有 **10 个 take_control 生产者**（`EnumSystemLocalesA`/`RaiseException`/`RtlUnwind`/`EnumFontFamiliesExA`/`CreateWindowExA`/`DestroyWindow`/`ShowWindow`/`UpdateWindow`/`DispatchMessageA`/`SendMessageA`，均在导入表里）与 **2 个快速路径**（`timeGetTime`、`PeekMessageA`）——这两类按 `lift_iat.h` 的清单判据**不能**迁。其余槽需要逐槽 ABI 审计（stdcall/cdecl/varargs 参数、返回是否 EAX、浮点/sret、take_control、快速路径、是否已实现）；本次没有逐槽审 298。
- **结论**：对 `table lookups`，P2 的直接收益是 **0**（D 体无站点，U 体里 shim 调用本来同帧）；它可能把 92 个（最多 136 个）根从 U 变 D，但会改变这些根的 jmp/调用形状，**在 P0 之前甚至可能让 lookups 上升**。⛔ 不应把“未迁 shim 槽 → `%ShimOut`”当作本轮 lookups 的优先项；若目标是提高 `specialized` 覆盖率，应单独立单并先做 P0。

---

## Q3 · 收口判据与目标

### 3.1 这一批做完后的目标（可复核，不是断言）

设 `L = table lookups`（= `dispatch : lifted`）、`D = proto-dabi: dispatches`、`U = L − D`。

**当前基线（2026-12-14，10 跑中位）**：

- `L = 3,401,693.5`；`D = 2,227,211.5`；`U = 1,174,482.0`；OFF `L = 2,243,809.5`；差距 `+1,157,884`。

**P0（跨分量 jmp/jcc 真转移）后的复核目标**：

1. **主判据**：同一根集、同一配置（split=1 至少；产品 split=8 另跑一次），`table lookups` 的 **≥3 跑中位 ≤ 2,470,000**（= OFF 中位 2,243,809.5 × 1.10），且 `table lookups = dispatch : lifted`、`misses=0` 仍成立。
2. **残差判据**：`L − OFF` 应 ≤ ~0.23M；若目标场达到而 `L − OFF` 仍 >0.23M，把 `U` 的剩余来源按新计数器拆开，**至少**确认 `handoff_jmp`/`handoff_jcc` 的动态量已经 ≤ 一个可解释的小量；否则 P0 没覆盖到主因（先别开 P1/P2）。
3. **不成立的判据**：只看 `dispatches` 下降、或只看 `insns`/墙钟。`dispatches` 变化只说明 D wrapper 进入次数变了；本机的 A/B 墙钟在高负载下被污染（load 105–136），不能作为本批验收。
4. **关系式**：`L_after ≈ L_now − E_tail`；其中 `E_tail` 是转换后执行的跨分量 jmp/jcc/fallthrough 次数（需新计数器或消融构建）。如果 `E_tail` 约等于 1.0–1.2M，`L_after` 应约 2.2–2.4M；如果 `E_tail` 只有 0.1–0.2M，剩下的 0.9M 必须由 `handoff_dyn + handoff_resume + 钩子 + U 内部返回` 解释。

**P1（D 体动态调用）后的期望**：在 P0 达到 OFF 量级后，P1 再消掉 D 体动态调用的每次 ~1–2 次 lookup（静态 254 站点；量级预计 O(0.1M)）。P1 不应被当作“把 3.4M 降到 2.2M”的主手段。

### 3.2 “ON 的 lookups 应接近 OFF”这条是否合理

**合理，但要带两个限定**：

- 合理的一面：`table lookups` 是**同一张表、同一条主线程 dispatch 环**的计数；OFF 在真正的宿主边界（shim 交回、回调、非结构化出口等）同样要查表。D-ABI 不应该因为把更多函数变成 D 体就多出数量级相同的额外查表；ON 比 OFF 多出的 1.16M 是 D 体非局部出口把原本可同帧的转移拆成了 trampoline 边界，属于**应该被消除**的开销。P0 后 ON 回落到 OFF 量级是设计上的应有结果。
- 不保证相等的一面：ON 仍有 D-ABI 结构性必须保留的 HANDOFF（动态调用、钩子、callback/SEH/停机、未覆盖形状、`take_control`）；OFF 也有一些 U-ABI 自己的路径差异。所以正确说法是 **“ON 应接近 OFF（同一量级，差距由可点名的合法边界解释）”**，⛔ 不是“ON 必须逐数等于 OFF”，也不要把“ON 略低”当成语义证明（语义指纹另算：`exit` / `stop EA` / `frames` / arena 三元组 / `table misses`）。
- 另有 741 个 skipped 根（x87 232、fs/gs 245、S5 136、computed jump 79、div #DE 31、guest atomic 4、其它 14）一直是 U 体；它们与 OFF 同形，不构成 ON 的额外 lookups。把它们变成 D 体是“覆盖率”单，不是本轮“lookups”单。

---

## 命令与读数附录

### A. 审计边界与现场

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
git rev-parse HEAD                    # 42ad1663ae235be3c72e2bbdbfe72afa2a976e2a
git status --porcelain                # 空
node tools/experience.mjs status      # INACTIVE（未 kill 任何进程）
grep -E '^LIFT_AOT_(PROTO_DABI|PROTO_DABI_FILE|PROTO_DABI_SKIP|SPLIT)' \
  apps/emulator-lift/out/CMakeCache.txt
# LIFT_AOT_PROTO_DABI:STRING=
# LIFT_AOT_PROTO_DABI_FILE:FILEPATH=
# LIFT_AOT_PROTO_DABI_SKIP:BOOL=OFF
# LIFT_AOT_SPLIT:STRING=8
```

- 未改产品代码 / `out/` `out-user/` / `data/**` / `docs/**` / `corpus/**`；除本文件外未写盘。
- 本审计唯一读写落盘：`.tmp/lookup-gap/plan.md`。

### B. 读数来源

- `.tmp/measure2/report.md`：ON/OFF 10 对中位（`table lookups`、`dispatch : lifted`、`proto-dabi:`、`probe : lift_dyn`、`dispatch : shim`、role）。
- `.tmp/measure2/m2-abon-1.log` / `m2-aboff-1.log`：代表跑逐行原文（`synthetic`、`proto-dabi-ctx`、`probe`）。
- `.tmp/du-call/report.md`：D→U 改动前后 `table lookups` 3,899,901 → 3,400,948；`1,213` 处 `@lift_call_guest`；风险与未做项。
- `.tmp/v13-onmac/measure2-on-result.txt` / `measure2-on.build.log`：ON 全闭包 `specialized=2635 skipped=741 of 3376`、`table_lookups=3414981`、`proto_dabi_stats=...`。
- `.tmp/v13-onmac/du-full-result.txt` / `du-full.build.log`：D→U 后 ON 单跑（3,400,948）。
- `.tmp/v13-onmac/measure2-on.build.log` 的 741 条 skip 明细（S5 136 / fs:gs 245 / x87 232 / computed jump 79 / div #DE 31 / guest atomic 4 / 其它 14）。
- `.tmp/v13-full/split1/lift_aot.ll`（旧 ON、D→U 前、sha256 `536d7154…`）：静态站点计数。
- `apps/emulator-lift/out/aot/lift_aot.part*.ll`（OFF、split=8）：OFF 对照静态计数。

### C. 关键静态计数命令（可复现）

```bash
# ON 旧 .ll（D→U 前）的静态形状
F=.tmp/v13-full/split1/lift_aot.ll
grep -c 'call %g_.*_out @g_.*_s(' "$F"                    # 3,620  D→D 直呼
grep -c 'call i32 @lift_cc_' "$F"                        # 19,521 U 体静态 call
grep -c 'tail call i32 @lift_cc_' "$F"                   # 3,380
grep -c 'ret i32 ' "$F"                                  # 48,732
grep -c 'call i32 @lift_dyn' "$F"                        # 3,483
grep -c 'call %ShimOut @shim_p0_' "$F"                   # 50（12 槽）
grep -c 'define internal %ShimOut @shim_p0_' "$F"        # 12
grep -c 'call i32 @lift_old_' "$F"                       # 460（旧生成时点）
grep -c '; S5/D dynamic-call @' "$F"                     # 254 D 体动态调用
grep -c 'call %GuestOut @lift_call_guest(' "$F"          # 0（D→U 前）/ 当前 ON 报告 1,213
# 当前 ON 的 .ll 未留档；`1,213` 来自 .tmp/du-call/report.md 与 du-full-result.txt

# 741 条 skip 原因汇总（产品生成段，从 measure2-on.build.log）
python3 - <<'PY'
import re,collections
lines=open('.tmp/v13-onmac/measure2-on.build.log',errors='replace').read().splitlines()
s=next(i for i,l in enumerate(lines) if l.startswith('[7/12]'))
c=collections.Counter()
for l in lines[s:]:
    if re.match(r'proto-dabi:\s+skip ',l):
        if 'v13 S5' in l: c['S5 no migrated shape']+=1
        elif 'fs:/gs' in l: c['fs:/gs']+=1
        elif 'x87' in l: c['x87']+=1
        elif 'computed jump' in l: c['computed jump']+=1
        elif 'div/idiv' in l: c['div #DE']+=1
        elif 'guest atomic' in l: c['guest atomic']+=1
        else: c['other']+=1
print(c)
PY
```

### D. HANDOFF 静态站点分类（旧 ON `.ll`）

用只读 Python 扫 `define %g_<EA>_out @g_<EA>_s` 函数内部、以 `insertvalue %g_<F>_out ..., i32 1073741824, 0`（status = `0x40000000`）为锚：

| 类别 | 站点数 | 说明 |
|---|---:|---|
| `bb_exit_*` 出口臂 | 1,251 | jcc 非局部臂（`emitJcc` 的 `dabi_closure_` 分支） |
| 内联静态 detail（非 SSA） | 1,784 | 其中 1,213 是 S5/B 静态 guest call（当前已变 D→U）；余 571 是跨分量 jmp / fallthrough（旧 ON 中未见以 2 个 host hook EA 为目标的 HANDOFF） |
| 内联 SSA detail | 254 | `; S5/D dynamic-call` 动态目标 |
| `pd_d2d_ok_*` 里的 `emitProtoHandoff(ret)` | 373 | D→D 调用 resume 在分量外 |
| `pd_sh_ok_*` 里的 `emitProtoHandoff(ret)` | 7 | `%ShimOut` 壳 resume 在分量外 |
| **合计** | **3,669** | 旧 ON；当前 ON 需减去 1,213 个已转 D→U 的目标 handoff，加上 D→U 非本地 resume（估 ~120–180） |

按目标是否是 D root（旧 ON，detail 常量与 `@g_<EA>_s` 定义集合比对）：

- 跨分量 jmp/jcc/fallthrough（1,822）：**1,340 个 D root 目标 + 482 个非 root/U entry 目标**。
- 1,213 个 S5/B 静态 guest call 的目标全部是非 D root（否则会走 D→D 分支）。
- D→D resume 373 里 356 个目标是 D root（怪但静态事实；说明这些 call 的下一条 EA 落在某个 D root 上；以 `.ll` 为准）；壳 resume 7 个也全是 root。
- ⚠ 这是旧 ON；当前 ON 的精确数字需要留一份新 `.ll` 复核（本审计禁止构建）。

### E. 槽 / 导入统计命令与结果

- 只读解析 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` 的 PE 导入表（ImageBase 0x400000；导入目录 RVA `0x1c1000`）：

```text
imports=310  modules=18
KERNEL32.dll 145, USER32.dll 62, GDI32.dll 23, WINMM.dll 20,
d3dx9_43.dll 19, ole32.dll 9, MF.dll 7, MFPlat.DLL 6,
ADVAPI32.dll 5, VERSION.dll 3, OLEAUT32.dll 3, d3d9.dll 2,
IMM32.dll 1, dxva2.dll 1, EVR.dll 1, SHELL32.dll 1,
SHLWAPI.dll 1, imagehlp.dll 1
```

- `shimShellMigrated()` 命中 12 条（槽 EA 列表来自 `[shim-shell] slots=12`）：`0051D10C, 0051D110, 0051D118, 0051D11C, 0051D130, 0051D16C, 0051D170, 0051D174, 0051D178, 0051D378, 0051D3A4, 0051D3A8`。
- 10 个 take_control 导入全部在该 PE 的导入表里；快速路径 `timeGetTime`、`PeekMessageA` 也在。
- 136 个 S5-skip call site 解码（`FF 15 disp32` 的 disp32 是绝对槽 EA，**不是** rel32）：

```text
mem_slot 92（这 92 个根各 1 个 call [未迁 IAT 槽]）
call_imm 30
call_reg 14
```

- 92 个 `call [未迁槽]` 的槽名 TOP：`timeGetTime` 8、`EncodePointer` 6、`GlobalAlloc` 5、`LoadLibraryA` 4、`Sleep` 4、`CloseHandle` 4、`EnterCriticalSection` 4、`GetSystemMetrics` 4、`CoCreateInstance` 3、`LeaveCriticalSection` 3、`GetCurrentObject` 3、`InitializeCriticalSectionAndSpinCount` 3、`GetLastError` 2、`DeleteObject` 2、`RegEnumValueA` 2、`DecodePointer` 2、`GetStartupInfoW` 2、`GetModuleHandleW` 2、……（完整列表可用上述 PE 解析脚本重放）。

### F. 还缺的证据（下一轮补）

1. **当前 ON `.ll` 未留档**：需要保留一份 `lift_aot.ll`（或生成器统计直接打 `[shim-shell] sites=` / handoff 分类计数）来复核当前 ON 的静态 2,596 级 HANDOFF 分布。
2. **按来源的动态计数**：现有 stats 只能给 `D = dispatches` 与 `U = lookups − dispatches`；`handoff_jmp/jcc/dyn/resume/hook` 的动态量都没有。建议诊断构建计数或逐项消融。
3. **当前 ON 的 `lift_dyn` 与 D 体动态调用关系**：`lift_dyn lookups` 是 U-ABI in-frame 的计数器；D 体 S5/D 已不走它，不能把 1.23M 直接算到 D 体动态调用头上。OFF→ON 的 −87,308 只能粗估 D 体动态调用的量级。
4. **墙钟**：本轮 A/B 在高负载机器（load 105–136）上 3/10 对反向，不能作为验收；本计划只把 `table lookups`、`dispatches`、`U` 和语义指纹作为判据。若要墙钟，需独占窗口、RelWithDebInfo、≥3 对交错中位（§12.6）。
