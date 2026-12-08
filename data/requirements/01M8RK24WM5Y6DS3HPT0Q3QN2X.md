# AOT · region 内 SSA：单入口 region 内部按 SSA/phi 传递，%st 访问收到 region 边界（load 侧 26.8%）

- id: REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X
- type: req
- status: done
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_gpr_ssa_phi.cpp#lift-gpr-ssa-phi
- tags: [emulator-lift, aot, perf, codegen, region]

## 一句话

把 component 内部**单入口 region** 的 `%st` 访问收进 region 边界：内部用 SSA/phi 传递，只在边界物化。
**A 级** = 单前驱边按 SSA 传值（只省 load，已落地）；**B 级** = join 用 phi（store 侧收益在这里，**已落地**）。

## A 级（已落地，2026-12-01）

`--gpr-ssa` / `LIFT_AOT_GPR_SSA`（2026-12-04 起 CMake 默认 ON；CLI 裸跑仍 false）。判据 `cacheFree(P→Q)`：Q 的**归一化后 guest 级**前驱恰好一个 P
+ 不是派发入口 + 11 条 deny + 发射序 + 可达 ⇒ Q 入口不读 `%st`（用 P 出口快照的 SSA 值）；**P 的块出口 flush 照发** ⇒ store 一条不变。
`%st` load 174,378 → **146,459（−16.01%）**；store 0；`__text` −0.451%；指纹六项逐位同。
守卫：CTest `lift-gpr-ssa-edge`（11 夹具）。

## B 级 · 影子档（HEAD 2026-12-02，`e213a17` 之后）

`--gpr-ssa-join-stats`（只统计、不发射），分母 `exit-gpr-stores` = **137,072**：

`would-skip 14,307`（over-s1 10,298）· `single 2,769` / `join 11,538` · `deny reload 4,843`（avail 4,843 / order 0）·
`deny esc 117,912`（exit 86,718 / prop 31,196）· `boundary 8` · `already-s1 4,011`。

- ⚠ 旧表（14,517 / 10,506 / 2,831 / 11,686）是 `e213a17`（Phase 1 的观察面重构）**之前**的快照；Phase 1 正文里的
  `single=2,769` 才是 HEAD 值。`e213a17` 把观察面做成一张表，影子档读同一份 `esc/def`，计数随之变化。
- `already-s1` 与 deny 桶有 **2 槽**重叠（只记 `already-s1`）⇒ 四桶和 = 137,070，不是通用 137,072 等式。
- Gate 0（`over-s1 ≥ 6,500`）通过；`total ≤ 13,585` 已退役（模型与实现的池不嵌套）。

## Phase 1（单前驱 store 删除）· 已落地

`--gpr-ssa-join`（2026-12-04 起 CMake 默认 ON；CLI 裸跑仍 false，硬依赖 A）。净删除 **1,745**（`removed 1745 / added 0`）；`deny-join 12,700` ·
`deny-carry 1,159`；`__text`（无 LTO 代理）−0.1329%。
- ⚠ 影子档 `single`（2,769）≠ 净删除：差额是"目标侧仍 live、出口缓存留不住"的槽。⛔ 不要拿 `single` 当 Gate。
- 三轮复审的静默错（div/`invalidateRegs` ⇒ `free` 链含 `exit_cache` · `cmpxchg`/`shl [mem],cl` ⇒ `needs_mem` ·
  SSE 的"invalidate 之后重算 EA" ⇒ 观察面从 emitter 派生），均已修 + 夹具。
- 守卫：CTest `lift-gpr-ssa-join`（34 夹具 / 502 checks）。
- `--no-gpr-ssa-phi` 可复现 Phase 1 的 8/8 `.ll` 逐字节 + `deleted=1,745 / deny-join=12,700 / deny-carry=1,159`。

## Phase 2（join / phi）· 已落地（2026-12-02，`71c674b`）

- `--gpr-ssa-join` 从此 = **Phase 1 + Phase 2**；join 块入口按**实际 IR 源 label**（`edge_src_label_`，含
  `x87p_cont_*` / `sh_skip_*` / `st_done_*` / `dv_done_*` / `cx*` 内联续接）发逐槽 `phi i32`，值取前驱出口快照；
  `avail` 改为**保证下近似** `entry_g/exit_g`；`free` 的 `phiable` 只在 phi 开启时放宽。
- 真闭包（macOS arm64 / `split8-O2-lto-abi`）：store **188,029 → 178,467（−9,562）** · load **146,459 → 142,898
  （−3,561）** · phi **6,389 条 / 4,300 块** · `__text` **14,708,972 → 14,660,684（−48,288，−0.328%）** ·
  `opt -passes=verify` **全量 0 错**。`--no-gpr-ssa-phi`：8/8 `.ll` 与 Phase 1 逐字节同；OFF 档 8/8 对冻结基线同。
- 守卫：CTest `lift-gpr-ssa-phi`（9 夹具 / 137 checks）。无 mutation 条目（用户 2026-12-02 裁决：不加）。
- 独立复审两轮：第一轮 **B1**（phi incoming 用了 guest label，实际是内联 label ⇒ 非法 IR，70 块 / 58 函数）+
  **B2**（`free` 链与发射集合不自洽），均已修并复验。`opt -passes=verify` 目前是**手工门**（未注册 CTest）。

### 语义指纹（2026-12-02，3 臂 × 3 轮交错；`df57732` + 新布局 `0b2b9ec`）

- **六项逐位相同**（OFF / P1 / P2 各 3 跑；每臂 3 跑也各自相同）：`exit=0`（9/9）· `frames` = 220 / 100 / 85
  （REIGN cap 220 · FELLOW cap 100 / 85）· `stop` 逐字 `stopped @ eip=00498AE4（正常结局） — max-frames`
  （shim `com!IDirect3DDevice9::Present`）· arena in_use/peak/surfaces = `61,992,536/119,683,880/38`（REIGN）·
  `76,091,504/120,144,696/33`（FELLOW 100）· `58,525,664/120,144,696/23`（FELLOW 85）· **table misses=0**。
- T 臂：REIGN 9/9 `move`/`place` 两窗；FELLOW 9/9 六窗齐全；**REIGN ④ slow-frame `insns` 极差 705 / 0.000251%**
  （280,854,846–280,855,551；每臂 ≤0.000182%）——硬指纹成立；⑤ 1.005% 只作同帧确认。F 臂窗口 `insns`：
  REIGN `place` 0.000089%、FELLOW 六窗 0.0012–0.0013%。⛔ T 臂 `insns`/`iter` 的 0.6–3.7% 抖动是 warn 档分帧，
  不作 Gate；`insns` 绝对值受新布局与引擎随机基址影响，**只比 arm 间**。
- ⚠ FELLOW F 臂用固定 `--max-frames 100/85`：插件（`aa33c2e`）完成处 `t.exit(0)` ⇒ host 先 `plugin-exit`，
  run-card 的 `END+30` 到不了；六项在固定帧点比，不是差异（报告 §4.1）。
- 墙钟**不可判定**：3 对交错逐对符号不一致（−15.5%…+17.4%），批内 1-min load 5.7–12.3 ⇒ 噪声远大于效应；
  只作附注，⛔ 不据此判快慢。报告：`.tmp/region-b-phase2/fingerprint.md`。

## 未做 / 待裁

- **win32 `/W4 /WX` 未验**（本单代码在 macOS 上实现/验证；win32 侧还没编过）。全量 `pnpm test` / ctest / mutation
  按用户口径不跑（测试默认不跑）。
- `seedPredOf` 是 `cacheFreeCore` 的手写镜像（复审 S1，可维护性）；`_SetNameLenMax` 的 stub 仍保留（AGERC 已回
  `0x10000000`，改回真实代码另单）。
- 跨 component 状态传递；call/ret 边界（→ `REQ-01M8RBYJ…` 阶段 1b）；`div/idiv` 的 `#DE` 与串操作的 `postdef`。
- 非 rep 串操作的过度保守（安全、只少收益）→ `REQ-01M8SBEWX…`（已移到 AOT 子树，不阻塞本单收口）。
- ⛔ 按 EA 特判；⛔ 用墙钟当 Gate（本机 load 不足）。
