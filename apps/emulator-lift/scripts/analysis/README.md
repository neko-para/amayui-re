# analysis/ —— 长期维护的 js 普查（**归档已于 2026-12-02 移除**）

> ★ 用户口径（2026-12-02）：CTX 时代导入的 python 工具，功能后续还要用就重写成 js；**归档 tar.gz 随下一次提交移除**。
> ⇒ 本目录现在只有 `*.mjs`（`node` 直接跑、无第三方依赖、入库）。
> ⛔ 它们**不是门禁**：不进 `pnpm test` / `pnpm verify` / CMake —— 读数是"取证"，不是"断言"（`AGENTS.md` §10）。

## 一 · 长期维护的 js 版

判据：**它读的是会反复重新取证的生成物**（`lift_aot.part0*.ll` 的形状 / region 划分）⇒ 才移植；
一次性的（S7 归因、动态日志、S1 设计复审、native 尺寸）**没有移植**，随归档一起移除（理由见 §二 处置表）。

| .mjs（入库） | 算什么 | 判据 / 读数去处 |
|---|---|---|
| [`ir_census.mjs`](ir_census.mjs) | `%st` store/load、出口分类、逐 component、边级、4 档 live_in 模型 | `docs/03-emulator/aot-gpr-ssa-evaluation.md` §2 / §7 / §8 |
| [`region_census.mjs`](region_census.mjs) | 单入口 region 划分 + store/load 可删量 + 两档 load 模型 | `docs/03-emulator/aot-region-ssa-design.md` §5 |
| [`region_b_model.mjs`](region_b_model.mjs) | region B 可实现集：b1（slot 0..7）· b2（seed / phi）· deny · S1 拆分 | `data/requirements/01M8RK24WM5Y6DS3HPT0Q3QN2X.md`「B 级 · 模型」·「落地顺序与 Gate」 |

★ `region_b_model.mjs` **import `region_census.mjs`**：B 是同一份解析 / 支配 / 流量上的一层过滤（`regionB`），
所以两份读数不会各自漂。文件仍各自 `node` 直接跑（⛔ 不需要先跑 census）。

### 跑法

```bash
node apps/emulator-lift/scripts/analysis/ir_census.mjs
node apps/emulator-lift/scripts/analysis/region_census.mjs
node apps/emulator-lift/scripts/analysis/region_b_model.mjs

# 统一 CLI：--parts / --json / --out（region_* 另有 --entry-mode）
node apps/emulator-lift/scripts/analysis/region_b_model.mjs \
  --parts apps/emulator-lift/out/aot --json --out .tmp/region-b
```

- `--parts`：8 份 `.ll` 所在目录，缺省 `apps/emulator-lift/out/aot`。**相对路径一律相对仓库根**
  （脚本自己向上找 `pnpm-workspace.yaml`）⇒ 在仓库根或任意子目录跑都一样，⛔ 不依赖 cwd。
- `--json`：只打 JSON（机器读）。缺省打人类可读报告。
- `--out`：把产物落盘（`summary.json` / `components.json` / `edges-*.csv` / `region-census-<mode>.json`）。
  ⛔ 不给就不落盘（免得覆盖别人的构建树）。
- `--entry-mode`（仅 region_*）：`all`（缺省）/ `ret` / `call` / `callpush` / `root` / `ceiling`。
- 输出**确定性**：无时间戳 / 无随机 / 并列计数保持插入序 / 该排序的地方都排序。

### 与（已移除的）python 原件的等价性

移植时在同一份输入上逐位对过账：stdout 文本与 `--json` 产物（`summary.json` / `components.json` /
`edges-*.csv` / `region-census-<mode>.json`）**逐字节相同**（win32 只需先去 `CRLF`；python 侧必须 `PYTHONUTF8=1`）。
关键读数：`%st` 188,029 / 174,378 · `st_removed` 16,327 · GPR-only 16,066 · B 可实现上界 **13,585** ·
单前驱/join 4,012 / 9,573 · deny 2,481 · S1 4,824 / 须靠 B 8,761。

★ 要改口径：**先**证明是 js 的 bug（同一输入比读数），⛔ 不要为了"对齐"去调数字。

## 二 · 历史：归档 `aot-gpr-analysis-2026-12.tar.gz`（**已移除**）

> 2026-12-01 那一轮 GPR / `%st` / S7 性能工作用过的一批只读 python 脚本（12 个）。
> 2026-12-02：需要长期用的三项已重写成上面的 `.mjs`；其余一次性脚本**不移植**，归档**整体移除**。
> ⇒ 所以现在**没有**能重跑 `native_census.py` 那一份读数的脚本：`docs/03-emulator/aot-gpr-ssa-evaluation.md` §2 的
> native 尺寸读数是**当时（2026-12-01 / mac arm64）的记录**，不是可再现命令 —— 要重测就按同节口径新写。

### 处置表（2026-12-02 判定：为什么只移植三个）

| 归档脚本 | 处置 | 理由 |
|---|---|---|
| `ir_census.py` | **移植** → `ir_census.mjs` | 读生成物 IR；Gate 0 的 `store` 分母与 live_in 模型会被反复重取 |
| `region_census.py` | **移植** → `region_census.mjs` | region 划分与 store/load 可删量是 B 级每个 Phase 的分母 |
| `region_b_model.py`（从来不在包里，只在分析者 `.tmp`） | **移植** → `region_b_model.mjs` | Gate 0 判据本身（`total` 上界 / deny 桶 / over-s1；阈值见需求单） |
| `native_census.py` | 不移植 | 读的是**外部 objdump 转储**（hardcode `/opt/homebrew/...`，win32 上不存在）；native 尺寸只是"不退化"检查，读数进文档 |
| `verify_diff.py` | 不移植 | A 级 2×2 的**一次性**验证器；它的规则（只许少 load）对 B 级是**错的**（B 允许新增 `phi i32` / 删 join 入口 load）⇒ 要等 B 的判据定稿再新写，不能照抄 |
| `analyze.py` / `livein.py` / `livein_probe.py` / `irlib.py` | 不移植 | S1 设计复审用的一次性分析（结论 = `--gpr-live-flush` 落地，已收口） |
| `parse_ir.py` / `join.py` / `run-gen.sh` | 不移植 | S7 传染的一次性归因（`--s7-contagion-relax` 已定）；`run-gen.sh` 还是 mac/`apple-m1` 专用的生成命令包装 |
| `collect.py` | 不移植 | 读某一次 A/B 的 `*.log`（不在仓里）；动态基线已收口 |

## 三 · 边界

- `*.mjs` 是仓库工具，但**不是门禁**：⛔ 不进 `pnpm test` / `pnpm verify` / CMake；读数是取证不是断言。
- 一次性的同类工作：**新写**（或按当时需要新加 `.mjs` 并在这里登记判据），⛔ 不要复活一个"日期包归档"。
- 发现口径要改：改**文档**里的口径描述，⛔ 不要为了迁就旧读数去改脚本输出。
