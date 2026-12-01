# analysis/ —— 一次性脚本的**归档** + 长期维护的 js 普查

> ★ 这个目录有两部分：
> ① `aot-gpr-analysis-2026-12.tar.gz` —— 2026-12-01 那一轮 GPR / `%st` / S7 性能工作的**历史归档**
>    （只读；⛔ 不再维护、不再打补丁 —— 改了就失去"当时跑的到底是什么"）。
> ② `*.mjs` —— 其中**后续还要反复取证**的几项普查的**长期实现**（`node` 直接跑、无第三方依赖、入库）。

## 一 · 长期维护的 js 版

判据（2026-12-02 用户口径：CTX 时代导入的 python 工具，功能要续用就重写成 js）：
**它读的是会反复重新取证的生成物**（`lift_aot.part0*.ll` 的形状 / region 划分）⇒ 才移植；
一次性的（S7 归因、动态日志、S1 设计复审、native 尺寸）留在归档里，见 §二 的处置表。

| python 侧 | .mjs（入库） | 算什么 | 判据 / 读数去处 |
|---|---|---|---|
| `ir_census.py`（归档） | [`ir_census.mjs`](ir_census.mjs) | `%st` store/load、出口分类、逐 component、边级、4 档 live_in 模型 | `docs/03-emulator/aot-gpr-ssa-evaluation.md` §2 / §7 / §8 |
| `region_census.py`（归档） | [`region_census.mjs`](region_census.mjs) | 单入口 region 划分 + store/load 可删量 + 两档 load 模型 | `docs/03-emulator/aot-region-ssa-design.md` §5 |
| `region_b_model.py`（**不在归档里**；原先只在分析者 `.tmp`） | [`region_b_model.mjs`](region_b_model.mjs) | region B 可实现集：b1（slot 0..7）· b2（seed / phi）· deny · S1 拆分 | `data/requirements/01M8RK24WM5Y6DS3HPT0Q3QN2X.md`「B 级 · 模型」·「落地顺序与 Gate」 |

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
- `--json`：只打 JSON（机器读）。缺省打人类可读报告；`ir_census` 的缺省输出与归档 python 的 stdout 逐字相同。
- `--out`：把产物落盘（`summary.json` / `components.json` / `edges-*.csv` / `region-census-<mode>.json`）。
  ⛔ 不给就不落盘（归档 python 会写死默认目录；这里改成显式，免得覆盖别人的树）。
- `--entry-mode`（仅 region_*）：`all`（缺省）/ `ret` / `call` / `callpush` / `root` / `ceiling`。
- 输出**确定性**：无时间戳 / 无随机 / 并列计数保持插入序（与 python `Counter.most_common()` 同口径）/
  该排序的地方都排序。⛔ 不要往输出里加"跑得怎么样"这类每跑一次就变的东西。

### 与归档 python 的关系：逐位等价（怎么复核）

同一份输入上 python 与 js 的读数**逐位相同**：stdout 文本、`--json` 产物（`summary.json` /
`components.json` / `edges-*.csv` / `region-census-<mode>.json`）都并排比过。

⚠ 两个只在 win32 出现的坑（不是口径差异）：① python 文本模式写 `CRLF`、js 写 `LF` ⇒ 比之前先去掉 `\r`；
② python 侧必须 `PYTHONUTF8=1`，否则默认 gbk 读 `.ll` 会当场 `UnicodeDecodeError`。

```bash
# python 侧（归档解包到 /tmp/aot-gpr-analysis）
PYTHONUTF8=1 python3 /tmp/aot-gpr-analysis/region_census.py \
  --parts apps/emulator-lift/out/aot --out /tmp/py --json
# js 侧
node apps/emulator-lift/scripts/analysis/region_census.mjs \
  --parts apps/emulator-lift/out/aot --out /tmp/js --json
diff <(tr -d '\r' < /tmp/py/region-census-all.json) <(tr -d '\r' < /tmp/js/region-census-all.json)
```

★ 要改口径：**先**证明是 js 的 bug（同一输入比读数），⛔ 不要为了"对齐"去调 py 或 js 的数字。

## 二 · 归档：`aot-gpr-analysis-2026-12.tar.gz`（历史，不再维护）

> ★ 解包后是一批 2026-12-01 那一轮 GPR / `%st` / S7 性能工作用过的**只读**分析脚本，用来把
> `docs/03-emulator/aot-gpr-ssa-evaluation.md` 里的读数复现出来。
> ⛔ 它们是**临时件**：没有守卫、没有 CLI 契约、路径是硬编码的（已改成仓库相对），
> ⛔ 不进 `pnpm test` / `pnpm verify` / CMake，也⛔ 不要拿它们当产品工具。
> ★ 包内是 12 个脚本（`region_b_model.py` 从来不在包里，它当时只在分析者 `.tmp`）；`._*` 是 macOS 元数据，忽略。

### 怎么用

```bash
cd apps/emulator-lift/scripts/analysis
mkdir -p /tmp/aot-an && tar xzf aot-gpr-analysis-2026-12.tar.gz -C /tmp/aot-an
cd /tmp/aot-an/aot-gpr-analysis
PYTHONUTF8=1 python3 ir_census.py    # 静态 IR 普查（%st 访问 / 出口分类 / 逐 component / 边级 / live_in 模型）
PYTHONUTF8=1 python3 native_census.py # native 侧（__text / 指令 / [x19] 槽）—— 先用 llvm-objdump 生成 native.txt
PYTHONUTF8=1 python3 region_census.py # 单入口 region 聚合（支配子树）与 region 内 SSA 上界
PYTHONUTF8=1 python3 analyze.py       # 逐入口 live_in 分布（单元根 / call-resume / 其它）
sh run-gen.sh                         # 重新生成一份去掉 --quiet 的 8 分片 IR（拿 [S7 downgrade] 归因）
PYTHONUTF8=1 python3 verify_diff.py   # 两份 8 分片 .ll 的规范化 diff（只允许少 %st 行）
PYTHONUTF8=1 python3 collect.py logs/*.log # 动态日志抓数（wall / iter / insns / frames / arena / misses）
```

输入默认指向 `apps/emulator-lift/out/aot`（构建树生成物）；输出默认落 `apps/emulator-lift/out/analysis/`。
★ `PYTHONUTF8=1` 是 win32 必需（缺省 gbk 会在读 `.ll` 时 `UnicodeDecodeError`）。

### 它们各自支撑哪份文档

| 脚本 | 读数去处 |
|---|---|
| `ir_census.py` / `native_census.py` | `docs/03-emulator/aot-gpr-ssa-evaluation.md` §2 |
| `collect.py` | 同文档 §3/§4（动态基线、墙钟可行性） |
| `analyze.py` / `livein.py` / `irlib.py` | 同文档 §8（call/ret 边界上限） |
| `run-gen.sh` / `parse_ir.py` / `join.py` | 同文档 §7（派发构成与 S7 传染） |
| `region_census.py` | `docs/03-emulator/aot-region-ssa-design.md` §5（Gate 与桶） |
| `verify_diff.py` | 同上 §3（字节差矩阵） |
| `region_b_model.py`（不在包内） | `data/requirements/01M8RK24WM5Y6DS3HPT0Q3QN2X.md`「B 级 · 模型」 |

### 处置表（2026-12-02 判定：为什么只移植三个）

| 归档脚本 | 处置 | 理由 |
|---|---|---|
| `ir_census.py` | **移植** → `ir_census.mjs` | 读生成物 IR；Gate 0 的 `store` 分母与 live_in 模型会被反复重取 |
| `region_census.py` | **移植** → `region_census.mjs` | region 划分与 store/load 可删量是 B 级每个 Phase 的分母 |
| `region_b_model.py` | **移植** → `region_b_model.mjs` | Gate 0 判据本身（`total` 上界 / deny 桶 / over-s1；阈值见需求单） |
| `native_census.py` | 不移植 | 读的是**外部 objdump 转储**（hardcode `/opt/homebrew/...`，win32 上不存在）；native 尺寸只是"不退化"检查，读数进文档 |
| `verify_diff.py` | 不移植 | A 级 2×2 的**一次性**验证器；它的规则（只许少 load）对 B 级是**错的**（B 允许新增 `phi i32` / 删 join 入口 load）⇒ 要等 B 的判据定稿再新写，不能照抄 |
| `analyze.py` / `livein.py` / `livein_probe.py` / `irlib.py` | 不移植 | S1 设计复审用的一次性分析（结论 = `--gpr-live-flush` 落地，已收口）；`irlib.py` 是它们的库 |
| `parse_ir.py` / `join.py` / `run-gen.sh` | 不移植 | S7 传染的一次性归因（`--s7-contagion-relax` 已定）；`run-gen.sh` 还是 mac/`apple-m1` 专用的生成命令包装 |
| `collect.py` | 不移植 | 读某一次 A/B 的 `*.log`（不在仓里）；动态基线已收口 |

### 边界

- ⛔ 不修归档里的脚本、不把它们变成门禁；发现口径要改，改**文档**里的口径描述。
- 归档是一次性的：下一次同类工作应该**新写**（或新归档一个日期包），⛔ 不要在包里打补丁。
  ★ 2026-12-02 起"需要长期用"的三项已重写成上表的 `.mjs`；归档本身仍然**只读、不再维护**。
- `*.mjs` 是仓库工具（`.mjs`，node 直接跑），但仍**不是门禁**：⛔ 不进 `pnpm test` / `pnpm verify` / CMake，
  它们的读数是"取证"不是"断言"。
