# CTX — 交接快照（2026-12-14 · macOS arm64 · `main` 单工作树）

> 本文件只在"换设备 / 看交接"时重建（用户 2026-12-14 要求）。真源 = git + `docs/` + 需求树（`pnpm tools requirements plan`）。
> 上一版（2026-12-14 · win32 · v13 S0–S5）已被本版整体替换；本版记录 **v13 之后（D→U 真调用 / 尾转 / 闭包不切碎 / computed jump）** 的收尾状态。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **macOS arm64**（clang · Ninja · CMake preset `macos-arm64`；RelWithDebInfo） |
| 工作树 | `/Users/nekosu/Documents/Projects/amayui-re` = `main`（**单树**）；`out-user/` 是用户体感产物，⛔ agent 不碰 |
| HEAD（写盘前） | `7a8195ac`（之后若又提交，以 `git log -1` 为准） |
| 构建树 | `apps/emulator-lift/out`（**唯一**；dev 配置：`LIFT_INSTRUMENT=ON` / `LIFT_DEV_CONTROL=ON` / `LIFT_WATCH_BUILD=ON`） |
| 收尾档位 | `LIFT_AOT_PROTO_DABI=` 空 · `_FILE=` 空 · `_SKIP=OFF` · `LIFT_AOT_SPLIT=8`（**OFF 产品档**；`--restore-off` 已跑） |
| 体验锁 | **2026-12-14 23:0x = ACTIVE（pid 49389）** —— 用户正在跑游戏；⛔ 不 kill（先 `node tools/experience.mjs status`） |
| 机器负载 | 本段长期高（load 5–45，别人的构建）⇒ **墙钟 A/B 不可用**；只做正确性 / 结构计数 |

## 1. 这一阶段做了什么（v13 之后的提交）

| 提交 | 内容 |
|---|---|
| `320ea479` | rep 快路径寄存器往返：`syncBeforeHostCall` 的 `dabi_` 分支物化整份 9 槽 + 守卫 `verifyProtoRepStoresCoverReload` |
| `ad3934f7` | D 体根块自环/回边也发 proto phi（+ `entry_pdabi` 边 + `ROOT-PHI` 硬守卫） |
| `e61e65ba` | 记录"全闭包无收益"的复查：D→U 仍 HANDOFF、lookups +75% |
| `e692bfb3` | §13.9 第 1 条补裁：D 体静态 D→U 调用改 `@lift_call_guest`；§13.3.3 签名更新 |
| `8b1723a3` | **D→U 真调用**：`@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea) -> %GuestOut`（1,213 处 call；守卫 G1/G2） |
| `c9ba7df5` | **S1**：D 体 HANDOFF 来源分类（7 类）+ opt-in 计数 + 生成期静态站点计数 |
| `fdf31d03` | **S2**：D-root 跨分量 `jmp`/`jcc`/fallthrough 尾转 + **SCC 环闸口**（19 SCC/69 节点/81 站点） |
| `74b4b3bb` | **S3**：非 root/U 尾转复用 `@lift_call_guest` + 写 `canonical.eip` |
| `d34466ea` | `closure_build` 规则 ④ = 单种子提升 + 重展开 + 最小性回收；`--prune` / `--guard` |
| `ca712329` | **`aot/closure.txt` 不切碎**（3,376 → **1,332** 根）+ CTest `lift-closure-unsplit` |
| `c337331a` | **A**：D 体间接 `jmp` → 动态 HANDOFF（不再 fail/computed-jump skip）；守卫 `tools/test/dabi-jmp-handoff.test.mjs` |
| `bb8de21a` | **B**：D 体跳表 devirt（`jmptab_devirt` 全 local ⇒ 函数内 `switch`，default 动态 HANDOFF） |
| `52891013` | `cmake-test-entry` 例外表：5 条加 `expectCase`/`why`、删 3 条过期 conformance 例外 |
| `556409eb` | `lift-abi-shape`：`::kLiftHalt` 只数出口；`lift_abi.cpp` 纯指针判空 → 前置 `assert`（8 个函数） |
| `7a8195ac` | `.tmp` 工作稿入库 `docs/03-emulator/v13/`；§12 第 24 轮；rollout 节点收尾 |

读数的完整前因后果在 `docs/03-emulator/aot-function-abi-design.md` §12 第 22–24 轮；工作稿/读数/守卫变异红在 `docs/03-emulator/v13/`。

## 2. 当前形状（可复现读数）

- **闭包**：`aot/closure.txt` = **1,332 根**（pe-entry 1 · call-target 956 · ida-fn-start 99 · indirect-entry 276；旧 3,376/2,320）。
  生成：`emulator-lift-closure --prune <旧 closure> --exe AGE.EXE --keep-manual`（原 census 输入不在仓库；`--keep-manual` 缺了会 exit 2）。
- **D-ABI 全闭包**（`--split 1` + `--proto-dabi-file aot/closure.txt` + SKIP 探测）：**`specialized=797 skipped=535 of 1332`**。
  skip 直方图：fs/gs 234 · x87 152 · S5 call site 101 · div/idiv 29 · D-D canonical 9 · atomic 4 · S5/B resume 1 · 其余 5 类各 1（computed jump 已 0）。
- **boot-240 oracle**（ON 与 OFF 同）：`exit 0` / `stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `table misses=0`。
- **结构计数**（单次 run，机器高负载）：ON `table lookups` 1,749,554（不切碎）→ 1,749,827（A）→ 1,750,948（B；同二进制重跑 1,750,616）；
  OFF 单跑 1,832,237。跨分量尾转候选 1,822 → **92**；环闸口 **0 SCC**；运行期 handoff total 520,996 → 22,678（不切碎后）。
- **A/B**：旧 3,376 根 OFF 2.456 s vs ON 2.5285 s（+2.95%，不可分辨）；D→U 后 OFF 3.9365 s vs ON 3.6630 s（中位 ON 快 6.95%；
  逐对 2.73%；7/10 OFF 更慢）但 load 105–136 ⇒ **无结论**。新闭包下**还没测**。
- **守卫/回归**：`cmake-test-entry` 3/3 · `lift-abi-shape` 3/3 · `dabi-jmp-handoff` 5/5；具名 CTest
  `proto-dabi` / `sync-call` / `seh-boundary` / `lift-proto-rep-lifted` / `lift-closure-unsplit` / `lift-shim-outcome` 6/6；
  `node tools/requirements.mjs --validate` 6/6；`out/` 已还原 OFF/split=8；工作树干净。

## 3. 需求树位置（`node tools/requirements.mjs plan`）

- **v13 父单** `REQ-01M9R2K0TRR800XA2K0HMDYM10`「AOT · 调用点 v13」**doing**（12 子，1 个未收口 = 下面的 blocked 单）。
- **rollout** `REQ-01M9SFTCFTD7TTQQNJTBSMFPAT` **done**（收尾：M1–M6 绿、闭包不切碎、收益未证）· **不切碎** `REQ-01M9TDEF4TFXSVFTRVEMNKVMTM` **done**。
- **阻塞链**：`REQ-01M9SD822EK0PFE2X08YWET57S`（12 处回调迁移）**blocked** ← `REQ-01M9TFPYF0ES3MT2QVAFP43GHA`（回调 EA 的 D-ABI 入口面，**open**）。
- 其它 open（未动）：`REQ-01M9SCS8AKZ550C33N1R0FNG90`（split=8 生成器空指针）· `REQ-01M9SM32AQCZFMQ8GX2E3V1ETH`（6 个 ret 常量）·
  `REQ-01M9SM2SSDV0NQ6P1ATPB3M01K`（0x419261）· `REQ-01M9SM3B81NR5XQC1DGMCH3WAM`（alchemy）。
- 活节点约 91 / 100（预算）。

## 4. 没做完 / 需要人的决定

1. **12 处回调旧路生产者迁移（0/12 可迁）**：回调 EA 都不是 D-ABI specialized 入口。
   `0x4B92F0`（WndProc，S4a 的 `DispatchMessageA→WndProc` 同步路径）现被 `S5: call site 0x4B9373`（`call PostMessageA`）skip；
   之后还有 `DefWindowProcA` / `KillTimer` / `GetForegroundWindow` / `timeGetTime`。**C = 把这些 S5 站点迁到 `%ShimOut` 壳**
   （`shimShellMigrated` 显式清单 + 逐槽证据）；其中 **`timeGetTime` 在"快速路径排除"清单里** ⇒ 政策裁决。
   `0x418CC0` 被 `S5/B resume`（`call __CxxThrowException@8`）skip；`0x45EAC0`（字体）`fs:/gs` skip。
2. **D-ABI 是否默认开 / gate `9edc7aef` 去留**：gate 带不带都绿、不是正确性必需；无收益读数支持默认开。
3. **墙钟 A/B 静默重测**（新闭包：OFF 1.83M vs ON 1.75M lookups；load < ~8 时做 10 对交错）。
4. **严格 function-only / entry-only**（移出 161 个 imm/jpt 种子等）：用户已裁决**不引入多入口 D 体** ⇒ 未做，记账。
5. `split=8` 全闭包在 1,332 根下**未重测**（旧 3,376 根下有 `REQ-01M9SCS8AKZ550C33N1R0FNG90`）。

## 5. 跑法（macOS，照抄可用）

```bash
cd apps/emulator-lift
cmake --preset macos-arm64 && cmake --build out          # dev 构建（≈2 min 增量）
./out/amayui-cli --game-dir ../../links/install --appdata <fresh> --present headless \
  --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
```

- harness（**未入库**，在这台机器的 `.tmp/v13-onmac/`；**入库副本**在 `docs/03-emulator/v13/on-harness/`）：
  `bash .tmp/v13-onmac/roots.sh all` 从 `aot/closure.txt` 生成根集（`roots/prefix-1332.txt`）；
  `bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-1332.txt --label <L> --split 1 --stats`（ON 迭代）；
  `bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore`（还原 OFF）。
- 根集：`prefix-1332.txt`（新，当前）· `prefix-3376.txt`（旧，历史）· 还有 26/50/105 前缀。
- 计数：`LIFT_PROTO_DABI_STATS=1`（`table lookups` / `dispatches` / `d2d-calls` / `shim-shell` / handoff 来源）；`insns` 不作判据。
- SAVE10（⛔ 只作指纹 / 计数）：需要把 SAVE 文件复制进 `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`（`tools/clean-appdata.sh`），
  插件 `scripts/plugins/routes/scenario-save10-field.ts`；`--dabi-union 0x004B92F0` 在**新闭包下已无效**（skip 先于选择）。
- 指纹：`exit 0` + `stopped @ 00498AE4` + frames 240 + arena `108595152/108595152/21` + `misses=0`。

## 6. 陷阱（这一阶段踩过的）

1. 机器 load 高时 `table lookups` / `insns` / `heap_blocks` 会**逐 run 抖动**（±~1k / 几万）⇒ 不拿它们归因单次改动；正确性看指纹。
2. 跨轮墙钟**不可比**（load 不同）；A/B 必须同窗口、交替、取中位，且机器安静（<5% 分辨不了）。
3. `--dabi-union 0x4B92F0` 不再让 WndProc 特化：`0x4B92F0` 因 `S5: call PostMessageA @0x4B9373` 被 skip（skip 判据先于选择集）。
4. `closure_build --prune` 必须带 `--keep-manual`（否则 exit 2 拒绝写入，99 个 `ida-fn-start` 是手工 overlay）。
5. 不切碎的代价：带 computed jump / 跳表的函数若整函数被 skip，旧模型里"前缀片段"的 D 体也没了（`0x4B92F0` 即此例）。
6. `.tmp` 是 gitignored：需要长期保存的工作稿已入库 `docs/03-emulator/v13/`；**不要**把 `.tmp` 里的读数当唯一证据。
7. `out/` 的 12 个产物与旧绝对路径无关；OFF 档已 `--restore-off`；`out-user/` 未动。
8. `git index.lock` 偶发竞态（本段出现 1 次）⇒ 文件消失后重试即可，别删别人的锁。

## 7. 第一条命令

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
git status --porcelain                                  # 应为空
git log --oneline -5
node tools/experience.mjs status                        # 用户是否在体验（ACTIVE ⇒ 别 kill）
node tools/requirements.mjs show 01M9TFPYF0ES3MT2QVAFP43GHA   # 回调 EA 的 D-ABI 入口面（open；下一段入口）
node tools/requirements.mjs show 01M9SD822EK0PFE2X08YWET57S   # 12 处回调迁移（blocked）
```
