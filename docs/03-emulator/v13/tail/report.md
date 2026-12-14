# D 体静态跨分量 `jmp`/`jcc`/fallthrough → 同帧真转移（实施报告）

- 日期：2026-12-14（+08:00）· 仓 `/Users/nekosu/Documents/Projects/amayui-re` · 基线 HEAD `a12c3139`
- 实施提交（`main` 单树，已提交）：
  - `c9ba7df5` S1：HANDOFF 来源分类 + opt-in 运行期计数 + 生成期站点计数
  - `fdf31d03` S2：D-root 同帧尾转 + 静态 SCC 环闸口 + split 同 part 断言
  - `74b4b3bb` S3：非 root / U entry 走 `@lift_call_guest` 尾转 + canonical.eip 写入
- 约束遵守：未改需求树（`data/**`）、未碰 `out-user/`、未改动 U 体 ABI / canonical 布局 / D→D 直呼 / `@lift_call_guest` helper 形状 / shim 壳 / U→D gate / 根集 / `musttail`；未新增 mutation 条目；收工 `out/` = **OFF / split=8**，`git status --porcelain` 干净。
- 静态 IR 留档（`.tmp`，不入库）：`s1-lift_aot.ll` / `s2-lift_aot.ll` / `s3-lift_aot.ll`（均为当步 `--split 1` ON 生成物）。

---

## 分步改动（`文件:符号`）

### S1（`c9ba7df5`）诊断/记账

| 文件 | 符号 / 位置 | 改动 |
|---|---|---|
| `apps/emulator-lift/src/gen/lift_gen_emit.h` | `enum class HandoffKind`（:288）、`kHandoffKindCount`、`GenEmitStats::proto_dabi_handoff_sites[7]` | 7 类来源编号：`Hook` / `Dyn` / `ResumeD2d` / `ResumeShell` / `ResumeDu` / `CycleKeep` / `Other`；生成期站点计数数组 |
| `apps/emulator-lift/src/gen/lift_gen_emit.cpp` | `FnEmit::emitProtoHandoffImpl`（:5268）、`emitProtoHandoff` 两个重载 | 唯一 funnel 接收 `HandoffKind`；按 kind 自增静态站点计数；发 `call void @lift_proto_handoff(ptr %host, i32 <kind>)`（在 `ret` 之前） |
| 同上 | 调用点：`emitEdge` / `emitProtoCall`（D→D resume、S5/B 单根、S5/D dynamic）/ `emitProtoCallShell`（resume）/ `emitProtoCallGuest`（resume）/ `emitJcc`（闭包出口臂）/ `emitTerminator`（钩子 / jmp） | 按来源传 kind（`ResumeD2d` / `ResumeShell` / `ResumeDu` / `Dyn` / `Hook` / `Other`） |
| 同上 | `emitProtoSupport`（:10265）、`reportProtoDabiHandoffSites`（:12454） | support 发 `declare void @lift_proto_handoff(ptr, i32)`；生成期一次性报告 `proto-dabi-handoff-sites:`（`emitModule` / `emitModuleSplit` 都调用） |
| `apps/emulator-lift/src/aot/lift_abi.cpp` | `Ctr` 新增 7 个 `kCtrHandoff*`、`lift_proto_handoff`（:1103）、`protoDabiStats` 填充 | 运行期按 kind 走 `protoCount`（`LIFT_PROTO_DABI_STATS` opt-in，默认不写原子、不输出） |
| `apps/emulator-lift/src/aot/guest_state.h` | `ProtoDabiStats::handoff_*`（:167 起 7 项） | 动态来源计数 |
| `apps/emulator-lift/src/entry/run_app.cpp` | `proto-dabi-handoff:` 一行 | 一次性打印（在 `readout_detail && protoStatsEnabled()` 门内；与 `proto-dabi:` 同一 stats 门） |
| `tools/test/tail-handoff.test.mjs` | S1 4 条形状守卫 | `HandoffKind` 7 类 / funnel 唯一 / 调用点传 kind / 运行期 opt-in / 静态计数一次性报告；另更新 `tools/test/du-call.test.mjs` 的 `ResumeDu` 断言 |

> S1 形状选择：`@lift_proto_handoff(host, kind)` 在**每个** HANDOFF 站点都发射（与既有 `@lift_proto_d2d` 同一先例），运行期计数由 `LIFT_PROTO_DABI_STATS` 门控；**未**加"生成期开关只在诊断构建发 call"（设计方案里的零产品成本可选项）。⇒ 默认档每个 HANDOFF 多一次普通 call（不写原子、不输出），不改变 guest 语义；`table lookups` 不受影响。

### S2（`fdf31d03`）D-root 目标 + 环闸口

| 文件 | 符号 / 位置 | 改动 |
|---|---|---|
| `apps/emulator-lift/src/gen/lift_gen_emit.cpp` | `protoTailKindOf`（:2080） | 目标资格唯一判定：`none / droot / uref`（先排钩子 / shim 页 / dropped / intrinsic / 导入 thunk；D root 优先；非 root 须在 `gpr_entries_` 且有 owner） |
| 同上 | `FnEmit::protoTailTargetKind` / `protoTailIsCycleSite` / `protoTailConvertible` / `tryProtoTailTransfer`（:5337） | 站点键 `(源块 EA << 32) \| target`；环闸口内 D-root 站点发 `HandoffKind::CycleKeep`；其余 D-root 走同帧尾转；S2 里 URef 仍 `return false` → HANDOFF |
| 同上 | `FnEmit::emitProtoTailTransferDroot`（:5365） | 9 槽 SSA → `%g_<t>_in`；`call %g_<t>_out @g_<t>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<t>_in ...)`；11 字段 extractvalue → 重装 caller `%g_<C>_out` → `ret`；不压栈 / 不发 HANDOFF |
| 同上 | `emitEdge`（:5104）、`emitJcc` 闭包出口（:6198-6223）、`emitTerminator` `Op::Jmp`（:6373） | 三处静态出口都先 `tryProtoTailTransfer`；jcc 可转臂用 `bb_tail_<EA>_<n>`，保留 HANDOFF 的臂仍用 `bb_exit_<EA>_<n>` |
| 同上 | `computeProtoTailCycleSites`（:11408） | 按当前 IR 重算"跨分量 jmp/jcc/fallthrough 的 D-root 目标边"转移图，Tarjan SCC；非平凡 SCC / 自环内站点进闸口；写候选 / SCC 读数 |
| 同上 | `emitBodies`（:11698 起）、后置条件（:11821-11840） | 发射前写 `eff_proto.proto_tail_cycle_sites`；后置条件：`skipped_cycle == gate_sites`、`transferred_droot + skipped_cycle == candidates_droot`（不闭合 ⇒ 硬错） |
| 同上 | `reportProtoDabiTailSites`（:12474） | 一次性 `proto-dabi-tail:` 读数（候选 / 转化 / 环保留 / SCC） |
| 同上 | `emitModuleSplit`（:12628 起） | 生成期断言：每个 `@g_<EA>_s` 引用必须在同一 part 定义（`part_roots_hex`）；否则点名红 |
| `apps/emulator-lift/src/gen/lift_gen_emit.h` | `GenIrTarget::proto_tail_cycle_sites`、`GenEmitStats::proto_tail_*` | 环闸口站点集合 + 静态读数字段 |
| `tools/test/tail-handoff.test.mjs` | S2 3 条形状守卫 | D-root 直呼 / out 重装 / 无 `pushValue` / 无 Handoff；环判断先于真转移 + SCC Tarjan + 站点账后置条件；split `@g_*_s` 同 part 断言 |

### S3（`74b4b3bb`）非 root / U entry 目标

| 文件 | 符号 / 位置 | 改动 |
|---|---|---|
| `apps/emulator-lift/src/gen/lift_gen_emit.cpp` | `protoTailConvertible`（:5333 附近） | URef 返回 true（不再留 HANDOFF） |
| 同上 | `tryProtoTailTransfer`（:5357） | URef 分支：`emitProtoTailTransferUref(target)` + `proto_tail_uref_*` 计数 |
| 同上 | `FnEmit::emitProtoTailTransferUref`（:5426） | `syncBeforeHostCall()`（9 槽物化）→ `call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 %ret_ea)` → 写 `canonical.eip = %nx`（`protoGep("%st", 36)` + `store i32 %nx`）→ status 0 detail=0 / 非 0 detail=`%nx` → 9 槽 + status/detail 重装 caller out → `ret`；既有 `emitProtoCallGuest` 的 esc 臂**未改** |
| 同上 | 后置条件（:11840 起） | 增加 `transferred_uref == candidates_uref` |
| `apps/emulator-lift/src/gen/lift_gen.cpp` | `checkExitTargetsDispatchable`（:3735）、`describeExitTargets`（:3767） | `--verify-split` 的可派发检查同时扫 `bb_exit_` 与新增的 `bb_tail_` 标签（不绕开既有判据） |
| `tools/test/tail-handoff.test.mjs` | S3 1 条形状守卫 | `syncBeforeHostCall` 先于 helper / `@lift_call_guest` 形状 / `canonical.eip = %nx` 写入 / status 映射 / 9 槽 / caller out 重装 / `emitProtoCallGuest` 不写 eip / `bb_tail_` verify-split |

---

## 环闸口（按当前 IR 重算）

生成期 `proto-dabi-tail:` 行（S2/S3 相同，来自 `tail-s2.build.log` / `tail-s3.build.log`）：

```
proto-dabi-tail: candidates-droot=1340 (jcc=987 inline=353) transferred-droot=1259 (jcc=922 inline=337) skipped-cycle=81 (jcc=65 inline=16) candidates-uref=482 (jcc=264 inline=218) transferred-uref=482 (jcc=264 inline=218) cycle-sccs=19 cycle-nodes=69 cycle-gate-sites=81
```

- **当前 IR 的 D-root 转移图**：**19 个非平凡 SCC / 69 个环节点 / 81 个闸口站点**（65 个 jcc + 16 个 inline），全部是 D-root 目标；与旧 ON（`.tmp/v13-full/split1/lift_aot.ll`）的 19 / 69 / 81 **逐项一致**。
- **静态转化 / 保留**：
  - D-root 候选 `1,340`（jcc 987 + inline 353）：S2 转化 `1,259`（jcc 922 + inline 337），环保留 `81`（jcc 65 + inline 16）。
  - 非 root 候选 `482`（jcc 264 + inline 218）：S2 仍 HANDOFF（`other=482`），S3 全部转化 `482`。
  - S3 合计转化 `1,259 + 482 = 1,741` 个站点；保留 HANDOFF `81` 个（全部在环上）。
- **生成期 HANDOFF 静态站点数**（`proto-dabi-handoff-sites:`）：
  - S1：`hook=0 dyn=254 resume-d2d=373 resume-shell=7 resume-du=438 cycle-keep=0 other=1822 total=2894`
  - S2：`hook=0 dyn=254 resume-d2d=373 resume-shell=7 resume-du=438 cycle-keep=81 other=482 total=1635`
  - S3：`hook=0 dyn=254 resume-d2d=373 resume-shell=7 resume-du=438 cycle-keep=81 other=0 total=1153`
- **S3 `.ll` 独立复核**（`s3-lift_aot.ll`）：`bb_tail_` 标签 1,186（= 转化 jcc 臂 922+264）；`bb_exit_` 标签 65（= 环上 jcc 臂）；`call void @lift_proto_handoff(ptr %host, i32 5)` 81 处、`kind 6` 0 处、全部 handoff call 1,153 处；`call %GuestOut @lift_call_guest(... i32 %ret_ea)` 482 处；`@g_*_s` 调用 4,879 = 2,635 thunk 自调 + 1,259 D-root 尾转 + 985 既有 D→D 直呼。

---

## 每步 ON 全闭包（`--roots prefix-3376.txt --split 1 --stats`，`oracle=green`）

| 步 | label | lookups | dispatches | U=lookups−dispatches | d2d-calls | d2d-ok | shim-shell | oracle / stop / frames / arena / misses |
|---|---|---:|---:|---:|---:|---:|---:|---|
| 改前（用户给的基线） | — | 3,400,948 | — | — | — | — | — | — |
| S1 | `tail-s1` | **3,384,597** | 2,216,884 | 1,167,713 | 170,543 | 149,727 | 3,929 | green / `00498AE4` / 240 / `108595152/108595152/21` / 0 |
| S2 | `tail-s2` | **2,709,219** | 1,522,132 | 1,187,087 | 170,515 | 150,233 | 3,929 | green / `00498AE4` / 240 / `108595152/108595152/21` / 0 |
| S3 | `tail-s3` | **2,452,255** | 1,524,130 | 928,125 | 170,558 | 152,200 | 3,929 | green / `00498AE4` / 240 / `108595152/108595152/21` / 0 |

- 三步均 `specialized=2635 skipped=741 of 3376`、IR `@g_*_s=2635` / thunk 2635 / seam 1；`exit=0`、`stop=stopped @ eip=00498AE4`、frames 240、arena `108595152/108595152/21`、`table misses=0`。
- S3 单跑 `table lookups = 2,452,255`，达到设计目标 `≤ OFF×1.10 ≈ 2,468,190.5`（OFF 中位 `2,243,809.5` 来自 `.tmp/lookup-gap/plan.md`，本机本次未重跑 OFF 10 跑中位；⛔ 墙钟 A/B 未做）。
- S1 与历史基线 3,400,948 差 16,351（同一形状但单次运行；insns/S2-S3 动态计数也有小幅运行间抖动，故下面的动态差按单次读数给出，不作精确恒等式）。
- **动态 handoff 来源计数**（`proto-dabi-handoff:`，`LIFT_PROTO_DABI_STATS=1` 才出现）：
  - S1：`hook=0 dyn=80775 resume-d2d=84500 resume-shell=3076 resume-du=300559 cycle-keep=0 other=973070 total=1441980`
  - S2：`hook=0 dyn=80685 resume-d2d=85006 resume-shell=3076 resume-du=297994 cycle-keep=39451 other=262799 total=769011`
  - S3：`hook=0 dyn=80829 resume-d2d=86921 resume-shell=3076 resume-du=310719 cycle-keep=39451 other=0 total=520996`
- **动态量级**（单次运行，仅作量级/趋势，⛔ 不是恒等式）：
  - S1→S2：`other` 动态 `973,070 → 262,799`（差 `710,271` ≈ 已转化 D-root 站点的动态执行量级）；其中环上保留站点动态执行 `cycle-keep=39,451`；`lookups` 降 `675,378`。
  - S2→S3：`other` 动态 `262,799 → 0`（482 个非 root 站点转化）；`U=lookups−dispatches` 降 `1,187,087 → 928,125`（差 `258,962`，量级与 `other` 差 `262,799` 接近，受运行间抖动影响）。

---

## 守卫与变异（实测红原文）

新增守卫：`tools/test/tail-handoff.test.mjs`（S1 4 条 + S2 3 条 + S3 1 条）。**未加** `tools/mutate-check.mjs` 条目（按裁决）。

1. **S1 变异**：把 `emitProtoHandoff(ret, HandoffKind::ResumeD2d)` 改回 `Other`：
```
✖ S1：每个 HANDOFF 调用点按来源传 kind（hook / dyn / resume-*），不许全落 Other
  AssertionError: The input did not match the regular expression /emitProtoHandoff\(\s*ret\s*,\s*HandoffKind::ResumeD2d\s*\)/. Input: ...
exit=1
```
2. **S2 变异 A（环判断去掉）**：把 `if (protoTailIsCycleSite(target))` 两处改为 `if (false && protoTailIsCycleSite(target))`：
```
✖ S2：D-root 尾转 = ...（正则 if (protoTailIsCycleSite(target)) ... fail("proto-dabi tail: target 不匹配）
✖ S2：环闸口——SCC 集合内站点仍 HANDOFF(CycleKeep)；SCC 图 + 站点账后置条件
  AssertionError: tryProtoTailTransfer 必须先判环闸口
exit=1
```
3. **S2 变异 B（返回 callee out 而不重装 caller out）**：把 D-root 尾转的 `ret %g_<comp_root>_out %out` 改成 `ret %g_<target>_out %r`：
```
✖ S2：D-root 尾转 = 直呼 @g_<t>_s(host, mem, %ret_ea, in) + callee out 重装成 caller out 后 ret
  AssertionError: The input did not match the regular expression /ret %g_" \+ hexEa\(comp_\.root\) \+ "_out " \+ out\)/. Input: ...
exit=1
```
4. **S3 变异（删 canonical.eip = %nx 的 store）**：保留 `protoGep("%st", 36)`、删 `add("store i32 " + nx, ...)`：
```
✖ S3：非 root / U entry 尾转复用 @lift_call_guest，且必须写 canonical.eip = %nx
  AssertionError: 必须写 canonical.eip = %nx
exit=1
```
变异全部在临时改写后由备份原文还原；`git diff` 确认工作树恢复后才提交。

---

## 具名回归（每步都跑）

- OFF（`out/` = OFF / split=8）：
  - `cmake --build apps/emulator-lift/out --target emulator-lift-gen lift-proto-rep-lifted` ✅
  - `ctest --test-dir apps/emulator-lift/out -R '^(proto-rep-lifted|proto-dabi|seh-boundary|sync-call|lift-shim-outcome)$'`：**5/5 passed**
  - `node --test tools/test/lift-ud-gate.test.mjs tools/test/root-proto-phi.test.mjs tools/test/du-call.test.mjs tools/test/tail-handoff.test.mjs`：**16/16 passed**
- ON 全闭包（每步一次，均带 `--stats`）：
  - `bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt --label tail-<step> --split 1 --hard-timeout 3600 --stats`
  - `tail-s1` / `tail-s2` / `tail-s3` 均 `oracle=green`（见上表）。
- 收工：`bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore-final` 完成；`out/CMakeCache.txt` 回到 `PROTO_DABI=` / `PROTO_DABI_FILE=` / `SKIP=OFF` / `SPLIT=8`；`git status --porcelain` 空。

---

## 没做

- **10 跑中位 / 墙钟 A/B**：未做（机器负载高、另派；S3 的 `2,452,255` 是单跑读数，不是 10 跑中位）。
- **split=8 全闭包**：未验（仍被既有缺陷 `REQ-01M9SCS8AKZ550C33N1R0FNG90` 挡着）；只做了 split=1，代码里加了 `@g_*_s` 同 part 断言（未在 split=8 上实际触发）。
- **host-depth（`LIFT_AOT_HOST_DEPTH_GUARD=ON` / `lift_tick_host` 探针）**：未构建、未读 `host-depth: max=`；本轮没有新的深度读数。
- **统一 D 类型 + `musttail`**：明确不在本轮（per-root 名义类型不可达；环上 81 个站点仍保留 HANDOFF）。
- **D 体动态调用（P1）/ call-resume（P3）**：未动；仍 HANDOFF（动态 kind 静态 254 / 运行期 80k 量级）。
- **默认档（未设 `LIFT_PROTO_DABI_STATS`）ON 运行**：未单独跑；opt-in 由源码守卫（`protoCount` 的 `stats` 门 + 打印在 `protoStatsEnabled()` 门内）保证，运行期见 `--stats` 读数。
- **既有 `emitProtoCallGuest` 的 esc 臂 / U→D gate / shim 壳 / D→D 直呼**：有意未改。
- **生成期 HANDOFF 计数开关**：未加（见上面 S1 的说明；默认档仍发 `@lift_proto_handoff` call）。

---

## 风险

- **宿主栈深度**：S2/S3 把原本 HANDOFF（零宿主帧、回 trampoline）的 **1,741 个站点**改成普通 `call`（每跳一个宿主帧），⛔ 不是 `musttail`。D-root 图的环已由静态 SCC 闸口挡住（81 站点仍 HANDOFF），旧 ON 图上最长无环凝聚链为 17；但**本轮未用 guard-ON 构建量 `host-depth: max=`**，这条风险只有静态闸口 + 旧分析支撑。动态上环上站点在 S2/S3 命中 `cycle-keep=39,451` 次（仍 HANDOFF，安全但仍是 lookups 来源）。
- **非 root 的 eip**：S3 在 `@lift_call_guest` 返回后写 `canonical.eip = %nx`，覆盖 helper 从 cpu 拷回的陈旧 eip；status 0 与 HANDOFF 都写 `%nx`，status 0 的 detail 用 0、非 0 用 `%nx`。依赖 `@lift_call_guest` 当前闭集（只返 0 / `kProtoHandoff`，不返 3）；若未来 helper 契约变化需同步改 `select`/写 eip 语义。既有 D→U 调用点（`emitProtoCallGuest` esc 臂）**没有**写 eip，未改。
- **split=8**：新增 `bb_tail_` 目标也纳入 `--verify-split` 可派发检查；新增 `@g_<EA>_s` 同 part 生成期断言；但只在 split=1 实测，split=8 全闭包的既有缺陷仍在。
- **环闸口静态性**：SCC 图只含"跨分量 jmp/jcc/fallthrough 的 D-root 目标边"（按裁决只挡新边）；S3 的非 root 目标边不在该图里（旧 union 分析未发现额外新环，但本轮未重算 union 图）。若未来新增别的跨分量转移形状，需把它们接进 `computeProtoTailCycleSites` 的同一资格判定；站点账后置条件会抓住"候选集与发射不一致"，但抓不住"新形状根本没进图"。
