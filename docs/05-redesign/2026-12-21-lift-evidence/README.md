# 2026-12-21 lift redesign — 证据报告归档

> **性质**：2026-12-21 `age-engine` ABI-only 原型、清理、反汇编/数据流调研、语料形态评估、方案 adversarial review 与 addendum 的**报告归档**。不是实现报告；不改方案/审计正文，不实现新 lift，不改产品代码。
> **日期**：2026-12-21（Asia/Shanghai）。**迁移基线**：`HEAD 930bb6f1`（`main`，win32）。各报告正文自记的基线（多为 `6a889a40`，并含当时未提交工作树读数）是报告写作时的快照。
> **口径**：本目录只保存 **6 份 markdown 报告**，报告正文逐字节保留；它们是**归档快照，不是稳定 truth**。报告中的 `.tmp/...` 路径、相对链接、HEAD、读数与判断都是当时现场；当前状态/读数/路径以 git、`docs/` 与 `apps/age-engine` 为准。

## 1. 文件清单

| 归档文件 | 原 `.tmp` 路径 | 内容 | 为什么保留 |
|---|---|---|---|
| [abi-only-prototype.md](abi-only-prototype.md) | `.tmp/lift-abi-prototype/report.md` | ABI-only 原型（seed `WinMain@16`、深度 1 直接调用闭包）的流程、读数、body-only ABI 结果、显式失败集与局限。 | 原型首次实测与失败形态的原始记录；后续 ABI 前端增强要对照的基线快照。 |
| [cleanup.md](cleanup.md) | `.tmp/lift-cleanup/report.md` | `age-engine` 清理的保留/删除清单与原因、依赖关系、构建/具名测试读数、可复用面与 follow-ups。 | 清理边界（删了什么、保留什么、为什么）的原始记录；也是清理报告读数的出处。 |
| [disasm-research.md](disasm-research.md) | `.tmp/lift-disasm-research/report.md` | ABI 探测与后续函数体生成的数据流/算法调研：工具与许可证矩阵、算法清单、建议、最小 ABI 探测路径与风险。 | 方案 §7 结论的调研底稿与依据；避免重复调研。 |
| [corpus-shape.md](corpus-shape.md) | `.tmp/lift-corpus-shape/report.md` | P0 语料形态与候选分母（whole-game 5,550 函数 / 359,160 指令、A–G 分类、helper/局部手动场景、P0 测量口径建议）。 | 目标集合/分母与语料形态的唯一详细快照；报告中的建议不等于用户裁决。 |
| [plan-review.md](plan-review.md) | `.tmp/lift-plan-review/report.md` | 对 2026-12-21 方案/范围的 adversarial review（F1–F13、开放问题、建议编辑）。 | 评审依据与发现来源；其中部分结论已被 addendum 修订，须与 addendum 一起读。 |
| [plan-review-addendum.md](plan-review-addendum.md) | `.tmp/lift-plan-review/addendum.md` | 用户澄清后的 addendum：撤回 F4/AGENTS 冲突、改为函数内**局部手动**、修订 F2/F5 与 P0 口径；其余 F1/F3/F6–F13 仍成立。 | 它改写了主评审的结论，必须与主报告一起读。 |

## 2. sha256（迁移时核对）

迁移方式：复制到本目录 → 核对源/目标 sha256 一致 → 删除 `.tmp` 原文件。下表为归档文件的字节数与 sha256（与迁移前原文件逐字节一致）。

| 文件 | 字节 | sha256 |
|---|---:|---|
| `abi-only-prototype.md` | 18261 | `BD2FAE2EEB5C4BE8DE78BC9E0EC0FA4F53DB12EC7CD0EE8A05072ED80EA3E9AE` |
| `cleanup.md` | 23583 | `0B31377B25318B76D9E6F82B037DBEC21C186FFA8907090FAAE09FDA0D91104B` |
| `disasm-research.md` | 63973 | `CC1E99398DFBE1ABE0AA998AD248E0D77B1F9190D3F5EE467378393358E90E59` |
| `corpus-shape.md` | 50561 | `C726435C8C4DD3A4C2BCE93FB13D6AB02934F752BBD61BEF365EFDEDC7B6ADC4` |
| `plan-review.md` | 65405 | `9A5C52E8F59AD29C695682399DE03B44BD54D021D3D1B823AC68E9A1C86A2EFB` |
| `plan-review-addendum.md` | 18456 | `ED25C6B552E5020F4C107BB8FB71948479ADB2721A94182AA09A47BB32D586C2` |

## 3. 仍留 `.tmp/` 的相关原始产物

以下均为 gitignored 本地产物，**不在入库范围**；路径/大小/是否仍在只代表迁移当日，不保证长期存在。本目录的 6 份报告是唯一入库快照。

- `.tmp/lift-abi-prototype/`：`abi-report.json`、`prototype-stdout.txt`、`prototype-stderr.txt`（原型运行输出）。
- `.tmp/lift-cleanup/`：`inventory-before.txt`、`inventory-after.txt`、`inventory-deleted.txt`、`inventory-remaining.txt`、`baseline-head.txt`、`build-*.log`、`ctest-targeted.log`。
- `.tmp/lift-corpus-shape/`：`census.py`、`analyze.py`、`candidates.py`、`extra.py`、`special_forms.py`、`tiers.py`、`*_stdout.txt`、`census_summary.json`、`targets_summary.json`、`functions.tsv`、`insns.tsv`、`manual_candidates.tsv`。
- `.tmp/lift-disasm-research/`：无其他文件（报告已迁出，目录本身保留）。
- `.tmp/lift-plan-review/`：无其他文件（report 与 addendum 均已迁出，目录本身保留）。
- `.tmp/` 下其它目录（如 `lift-redesign`、`lift-win-verify`）不属于本轮归档，未改动。

## 4. 阅读注意

- 报告正文未润色、未改写。正文里的 `.tmp/...` 路径（包括对其它已迁报告的引用）与相对链接都是原 `.tmp` 位置的快照，迁移后可能失效；需要对照原始产物时见 §3。
- `plan-review.md` 与 `plan-review-addendum.md` 必须一起读：addendum 已撤回主报告的 F4（AGENTS 冲突），并修订 F2/F5 与手动代码/清单相关建议；其余发现保持原样。
- 报告里的数字、失败集与清单是当时读数，不是当前代码状态；当前“怎么查”见 `CTX.md` 与 `apps/age-engine/IMPLEMENTATION_STATUS.md`。
