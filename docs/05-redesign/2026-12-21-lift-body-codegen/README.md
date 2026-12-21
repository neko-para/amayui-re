# 2026-12-21 lift body-codegen — 设计与实现报告归档

> **性质**：2026-12-21 `apps/age-engine` body C++ emitter（S1a–S2c-r2）的设计、父级裁决、目标解析普查、实现与独立复审报告的**归档快照**。不是实现状态真源；当前状态、读数和怎么查以 `CTX.md`、`apps/age-engine/IMPLEMENTATION_STATUS.md` 与 git 为准。
> **日期**：2026-12-21（Asia/Shanghai）。**迁移前 HEAD**：`75e5b935`（`main`）。
> **迁移口径**：报告正文未润色、未改写；正文里的 `.tmp/...` 路径、哈希、行号与读数是迁移前现场。迁移时只把文件移到这里，并把两个脚本移到 `apps/age-engine/scripts/` 并更新其默认路径（`build_import_contracts.py`、`regenerate.sh`）；报告本身未改。本目录文件可由 `SHA256SUMS` 校验。
> **数据/产物落点**：冻结 ABI 输入在 `apps/age-engine/abi/`；import 契约与再生成脚本在 `apps/age-engine/scripts/`；22 件生成物在默认本地输出路径 `apps/age-engine/generated/`（已加入 `.gitignore`、不再入库，按需用 `scripts/regenerate.sh` 生成）。
> **行尾**：`census/indirect-census/rule.tsv`、`census/indirect-census/sites.tsv`、`census/target-resolution-census/sites.tsv` 原文件是 CRLF；入库时按 `.gitattributes` 规范为 LF，`SHA256SUMS` 以 LF 版本计算（HEAD blob 与工作区一致）。

## 1. 文件清单

### 1.1 核心设计与报告（本目录顶层）

| 归档文件 | 原 `.tmp` 路径 | 内容 |
|---|---|---|
| [decisions.md](decisions.md) | `.tmp/age-codegen/decisions.md` | 父级裁决 §1–§30：变量模型、flags、输出、call 门、x87/FS、S2c 间接调用、修复轮、目标解析边界、S2c-r2 设计与复审裁决。 |
| [design.md](design.md) | `.tmp/age-codegen/design.md` | body emitter 初始设计。 |
| [design-review.md](design-review.md) | `.tmp/age-codegen/design-review.md` | 初始设计的独立复审。 |
| [s2c-r2-design.md](s2c-r2-design.md) | `.tmp/age-codegen/s2c-r2-design.md` | 目标优先间接调用签名（S2c-r2）设计 rev2。 |
| [s2c-r2-design-review.md](s2c-r2-design-review.md) | `.tmp/age-codegen/s2c-r2-design-review.md` | 初版设计复审（需修改）。 |
| [s2c-r2-design-review2.md](s2c-r2-design-review2.md) | `.tmp/age-codegen/s2c-r2-design-review2.md` | rev2 复核（放行）。 |
| [s2c-r2-report.md](s2c-r2-report.md) | `.tmp/age-codegen/s2c-r2-report.md` | S2c-r2 实现报告 + 复审后修复轮。 |
| [s2c-r2-review.md](s2c-r2-review.md) | `.tmp/age-codegen/s2c-r2-review.md` | S2c-r2 独立实现复审（首次不放行；修复轮后放行）。 |
| [indirect-calls-census.md](indirect-calls-census.md) | `.tmp/age-codegen/indirect-calls-census.md` | 间接调用点分布普查（S2c 方向）。 |
| [indirect-target-resolution-census.md](indirect-target-resolution-census.md) | `.tmp/age-codegen/indirect-target-resolution-census.md` | 目标解析可行性普查（S2c-r2 方向）。 |
| [abi-data-followups.md](abi-data-followups.md) | `.tmp/age-codegen/abi-data-followups.md` | ABI 数据后续跟进清单。 |

### 1.2 `reports/`：分阶段实现与复审

`reports/` 收 S1a、S1b（直译/修复/fix2）、S2a/S2a-2、S2b-x87、S2c-FS、S2c-间接调用、S2c 修复轮的报告与复审，以及三份初始调查（`survey-forms.md`、`survey-old-emitter.md`、`survey-reuse.md`）。它们都是对应阶段的快照；当前实现以 `apps/age-engine` 源码与 `CTX.md` 为准。

### 1.3 `census/`

- `census/target-resolution-census/`：目标解析普查的按点数据 `sites.tsv`、汇总 `summary.txt` 与脚本 `common.py`/`resolve.py`/`summarize.py`（原 `.tmp/age-codegen/target-resolution-census/`）。
- `census/indirect-census/`：间接调用点普查的 `sites.tsv`、`rule.tsv` 与脚本 `analyze.py`/`apply_rule.py`（原 `.tmp/age-codegen/indirect-census/`）。

**未归档**：这两个目录里的快照输入（`manifest.tsv`/`functions.hpp`/`manual.tsv` 等）与 `collapsed_ndisasm.pkl` 缓存仍留在本机 `.tmp`；`resolve.py` 的 ndisasm 路径为原机器值。它们是分析快照/缓存，不是当前实现依赖。

### 1.4 `abi-skeleton/`

ABI 骨架阶段（`cf00b3e8`）的裁决与报告（原 `.tmp/age-abi-all/decisions.md`、`impl-report.md`）、数据生成脚本（`build_groups.py`、`build_overrides.py`）和 `manifest.tsv` 快照。生成脚本依赖本机 `.tmp` 的其他原始分析输入；冻结后的输入已移入 `apps/age-engine/abi/`。

### 1.5 `generated-hashes.txt`

`apps/age-engine/generated/` 22 件快照的 sha256 清单（原 `.tmp/age-codegen/s2c-r2-final-hashes.txt`）。生成后的内容与哈希见该文件与 `s2c-r2-report.md` §10。

## 2. 迁移时未入库的 `.tmp` 内容

- 各阶段旧输出目录（`s1a-out-*`、`s1b-*`、`s2a-*` 等）与变异备份（`mutation-backup-*`）：历史/临时产物，仍在 `.tmp`。
- `context.md`、`handoff.md`、`OUTPUT.md`：初始合同/过程交接/旧的 `.tmp` 输出说明；当前交接见 `CTX.md`，重生成见 `apps/age-engine/scripts/regenerate.sh` 与 `apps/age-engine/README.md`。
- PE/`.lst` 语料已由仓库 corpus 管理；ABI 冻结输入与 import 契约已移入 `apps/age-engine/`；22 件生成物位于默认本地输出路径 `apps/age-engine/generated/`，已加入 `.gitignore`、不再入库，按需用 `apps/age-engine/scripts/regenerate.sh` 生成。

## 3. 阅读注意

- 报告的读数是当时快照；当前读数用 `apps/age-engine/IMPLEMENTATION_STATUS.md` 的“怎么查”命令重取。
- 报告中的 `.tmp` 路径（包括对其它已迁报告的引用）在迁移后不保证存在；对应文件见本目录与 `apps/age-engine/`。
- S2c-r2 最终状态：实现复审首次不放行（P1-1 绝对写区间重叠），修复轮后复审**放行**（见 `s2c-r2-review.md` 的“复审后修复轮”）。
