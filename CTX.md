# CTX — 交接快照（2026-12-01 23:40，macOS arm64 · 单树 main）

> 本文件只在"换设备 / 看交接"时重建；平时不维护。真源仍是 git + `docs/` + 需求树
> （`pnpm tools requirements plan`）。
> ★ 本版与 2026-11-21 那版不同：那一版记的是 SAVE05/Present 那条线；本版是 **AOT codegen（GPR / `%st` / 派发）**
> 这一轮的结果，且插件宿主多了一条"显式退出"。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | macOS arm64（Darwin 25.3，Apple clang；**只有 `main` 一棵树**，没有 `dev`） |
| HEAD | `abba75f`（+ 本 CTX 提交） |
| 构建树 | `apps/emulator-lift/out`（**唯一**；RelWithDebInfo；`--preset macos-arm64`；shape `split8-O2-lto-abi`） |
| 默认档 | `LIFT_AOT_S7_CONTAGION_RELAX=ON` · `LIFT_AOT_GPR_LIVE_FLUSH=OFF` · `LIFT_AOT_GPR_SSA=OFF` · `LIFT_AOT_HOST_DEPTH_GUARD=OFF` |
| 正在跑 | 无 |

## 1. 门禁现状

- `pnpm test`：**202/202 pass**（默认只跑 `@env pure`）
- `pnpm typecheck`：五条链绿
- `node tools/requirements.mjs --validate`：**6/6**
- `ctest --test-dir apps/emulator-lift/out`：本轮相关子集 **20/20**（`-R 'gpr|aot|ir-gen|s7'`）；
  `plugin-headless` **Passed 154.56 s**（含新 case `plugin/exit-stops`）
- **mac 上 4 条既有红**（与本轮无关，别当回归）：`input-injection` · `gpu-batch-barrier` · `plugin-runtime` ·
  `plugin-appdata`（macOS `\file.txt` 绝对路径断言）；2 skip：`gpu-raster`、`frame-dump-failure`

## 2. 本轮提交（全部）

| 提交 | 内容 |
|---|---|
| `abba75f` | docs：region A 落地读数（load −16.01% / store 0）+ region 单更新 |
| `ccf6a71` | **region A**：`--gpr-ssa`（单前驱直连边按 SSA 传值，只省 load） |
| `e3ac56f` `5941454` | 开 🐞S3 插件"无法显式停机"并补设计裁决 |
| `db92a98` | region A 收敛为只做 load 侧（Gate 0 改判） |
| `5f88cfd` | docs：S7 评估 §9（传染解除）+ 单收口 |
| `c8217aa` | **S7 传染解除**：删 `∀callee structured` 闭包（缺省 ON） |
| `9d5eb21` | docs：region 内 SSA 实施契约 |
| `4905783` `efa86c5` | call 边界收紧改判为阶段 1b；评估文档补派发构成/S7 传染 |
| `746a17c` `6b96611` | **阶段 1**：`--gpr-live-flush`（GPR 块出口按 live_in 过滤）+ 基线读数入库 |
| `27cadc2` | 阶段 1 实现提交 |

## 3. 线状态

### 3.1 AOT codegen（GPR `%st` / 派发）—— 三件已落地

| 件 | 开关（缺省） | 读数（实测） |
|---|---|---|
| 阶段 1 selective flush | `--gpr-live-flush` / `LIFT_AOT_GPR_LIVE_FLUSH`（OFF） | `%st` store 188,029 → 184,018（**−4,011**）；`__text` −0.134% |
| S7 传染解除 | `--s7-contagion-relax`（**ON**）/ `--no-contagion-relax` | 回派发器 22,207 → **7,672**；宿主 call 4,017 → **14,850**；`iter` **−36%**（3/3 同向）；`__text` **+3.73%** |
| region A（load 侧） | `--gpr-ssa` / `LIFT_AOT_GPR_SSA`（OFF） | `%st` load 174,378 → **146,459（−27,919，−16.0%）**；store **0 变化**；`__text` −0.451% |

- 关掉任一开关 ⇒ 8 份 `.ll` 与该档冻结基线**逐字节相同**；三个开关两两正交（2×2 矩阵见评估文档 §10）。
- 语义指纹：REIGN slow-frame ④ `insns` 极差 0.000091%、FELLOW 6 窗 0.0013–0.0014%；六项逐位同（`exit`/`frames`/`stop`/arena/`table misses`）。
- **未做（按价值排序）**：
  1. **region B（join/phi）** —— store 侧收益全在这里（`[模型]` 上界 11,693 条）；A 的 pred/归一化/快照机器已就位。
  2. **阶段 1b**：call 边界按 `dirty ∩ (live_in(callee 入口) ∪ live_in(resume))` 收紧（实测上界 **3,200 条 = 1.70%**，
     ⛔ 不能用 ABI 假设：本二进制 `__thiscall` 2,910 个、ecx 读率 74.8%，ABI 版会静默毁 `this`）。
  3. S7 self 侧（间接 call / 动态返回）：只剩 IAT-only 238 单元（`LIFT_S7_IAT=ON` 救 195，但那档是产品取舍）+
     vtable 255（要 `C==M` 证明，需 vtable 解析）+ `.lst` COLLAPSED 109。
- 需求单：`REQ-01M8RBYJ8JS54DCEJHEKD0M6E9`（阶段 1 + 1b）· `REQ-01M8RKV2A5ETS4W6896WPGK2E0`（传染解除，done）·
  `REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X`（region A done / B 待）· `REQ-01M8N2437D0YK0S3YMR0PCQCSP`（E2 残留分类）

### 3.2 插件宿主：显式退出（本轮修的缺陷）

- `t.exit(code, reason?)`（`RunCtx` + QuickJS + `plugin.d.ts`）；停因 `AotStop::PluginExit` / `plugin-exit`；
  `exit(0)` ⇒ 正常结局 / 宿主 exit 0，`exit(n≠0)` ⇒ 非正常结局 / 宿主 exit 2。
- `finish` 保持"只记录不置停"（R3），`quit` 原样。
- 收益：FELLOW 6 窗 **180 s → 16.31 s**、save07 **100 s+ → 16.36 s**（此前空转到 `--time-limit`）。
- ⚠ **本地件** `.tmp/aot-412290/reign-place.ts` 的 `t.finish` → `t.exit` 需**用户手改**（不入库）。

### 3.3 读数口径：这台机器能测什么

- 能：静态 IR / native（`llvm-objdump`）、`insns` / `iter` / `frames` / arena / `table misses`（都是计数器，逐次稳定）。
- **不能**：墙钟 A/B（loadavg 1 m 中位 6.5、`≤3` 采样 0/56，配对差符号不稳 ⇒ 只作护栏）；
  cycles / IPC / retired instructions（无 `perf`；`xctrace` SIGABRT；arm64 无 TSC）。
- 硬指纹：**REIGN slow-frame ④ `insns`**（基线极差 0.00024%）；FELLOW 只有 6 窗 `insns`（极差 ≤1%），没有 slow-frame。

## 4. 未验 / 坑（下一台机器先看这里）

1. **win32 `/W4 /WX` 全部未验**（本机 macOS）：本轮新增的 S7 传染/`host_depth`/region A/plugin-exit 都只在 clang 下编过。
   换到 win32 先 `cmake --preset windows-x64 && cmake --build --preset windows-x64`。
2. **`mutate-check` 全量一次 4 分钟起**（每条 CTest 要 2 次构建 + 3 次 ctest）⇒ 日常只用 `--match '<一条>'`。
3. **场景脚本不调 `exit` 就会空转到 `--time-limit`**（`finish` 不置停）；跑场景一律带 `--max-frames` 收口。
4. `host_depth` 探针是 **opt-in**（`LIFT_AOT_HOST_DEPTH_GUARD=OFF`）：它的 CTest 只在 guard ON 档注册；
   实测最大宿主栈深 1,984 B vs 缺省上限 1 MiB（**只由实现者量过一次**，未第二人复算）。
5. `LIFT_S7_IAT`（缺省 OFF）能再救 195 个间接 call 单元，但它是**产品取舍**（A/B 不可判定），不是缺陷修复。

## 5. 交接后的第一条命令

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
pnpm tools requirements plan          # 进度真源
cd apps/emulator-lift && cmake --build --preset macos-arm64 && ctest --test-dir out -R 's7|gpr|aot|ir-gen'
```

下一件该做的事：**region B（join/phi）** —— 机器已就位，契约见 `docs/03-emulator/aot-region-ssa-design.md`
（A 级的 pred/归一化/快照三件都必须复用，不要重写）。
