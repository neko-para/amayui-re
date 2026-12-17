# fp-width-correction — FP 宽度更正报告

> 日期：2026-12-17（Asia/Shanghai）。工作树：`/Users/nekosu/Documents/Projects/amayui-re`。
> 依据：`fp-width-audit.md`（只认 PE 字节）。
> 范围：只改指令指定的归档文本（`docs/05-redesign/**`）与本报告；未改代码、未改 `.tmp` 产物、未构建/测试/commit、未起子代理。
> 结论方向不变。

## 0. 更正常用数值

- 47 对 `fistp`：**39 qword + 8 dword**（旧 41 int32 + 6 int64）。
- 16 个 `+0.5` 站点：**14 qword + 2 dword**（旧 12 int32 + 4 int64）。
- 全部 `fistp`：**52 = 40 qword + 12 dword**（展开 50 = 39 qword + 11 dword；collapsed 2 = 1 qword + 1 dword）。
- 3 个非成对全 dword；`__ftol2` qword（`0x4E8305`）、`__set_statpf` dword（`0x505CF5`）。
- 根因：旧脚本按 `.lst` 操作数文本 `'qword'` 判宽（仅 6 行带 `qword ptr`），不是 PE 字节（`DF /7`=qword、`DB /3`=dword）；consumer 的 32 位/8 位读取不能反推指令宽度。

## 1. 修改的文件（5 个）

| 文件 | 改动摘要 |
|---|---|
| `docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md` | 顶部加更正行；摘要/计数/逐函数表/复现输出/底部一句全部按 PE 字节改正；修正 `.c (__int64)` 与“机器 dword”矛盾的说法 |
| `docs/05-redesign/2026-12-17-lift-verification/decisions.md` | 顶部加更正行；事实行 `41×int32 + 6×int64` → `8×int32 + 39×int64`（D9 未改） |
| `docs/05-redesign/2026-12-17-lift-verification/fp-rounding.md` | 顶部加更正行；OBS/ADR 转述、宽度表、复现命令注释按 PE 字节改正 |
| `docs/05-redesign/2026-12-17-lift-verification/cross-review.md` | 顶部加更正行；L250 的 `fistp qword 6` 转述改为 PE 字节口径（39 qword / 8 dword） |
| `docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md` | 顶部加更正行；`fistp: qword 6 · 其他 44` → qword 39 · dword 11；`float→int64` 改为 `float→int32/int64` |

## 2. 逐项旧 → 新（行号为修正后）

### 2.1 `fp-persistent.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 9（新增） | — | `> **2026-12-17 FP 宽度更正（依据 fp-width-audit.md）**：…` 一行摘要（含四组计数、根因与 consumer 不可反推） |
| 15 | `41 个 dword（int32）、6 个 qword（int64）`；`16 个站点（12 个 int32 + 4 个 int64）`；`width Counter({'dword': 41, 'qword': 6})` | `39 个 qword（int64）、8 个 dword（int32）`；`16 个站点（14 个 int64 + 2 个 int32）`；`width Counter({'qword': 39, 'dword': 8})`（并注明旧 `pair-reconstruct.out` 已过期） |
| 36 | `total width Counter({'dword': 41, 'qword': 6})` | `total width Counter({'qword': 39, 'dword': 8})` + 注释（旧脚本按 `.lst` 文本为 41/6） |
| 51 | “很多 dword 站点 `.c` 仍显示 `(__int64)`（如 …），但机器码明确是 `fistp dword`；以机器宽度为准” | 改为：这些例子实际是 **qword** 站点（`DF /7`），`.c` 的 `(__int64)` 与机器一致；仍只以 PE 字节为准；`.lst` 的 `qword ptr` 只在 6 行出现、不能计数；实际 39 qword + 8 dword（保留“不凭 `.c` 判宽”的方法论） |
| 56 | `sub_4081B0`：int32，“机器是 `fistp dword`” | **int64**，`fistp qword`（`DF 7D F8`，consumer 读低 32 位） |
| 57 | `sub_44A630`：int32，“机器 dword” | **int64**，`fistp qword`（`DF 7D F4`） |
| 62 | `sub_46F2D0`：int32，“机器 dword” | **int64**，`fistp qword`（`DF 7D A4`） |
| 63 | `sub_471180`：int32 | **int32 ×2 + int64 ×1**（`0x4713F8`/`0x471457` dword；`0x4719A3` qword） |
| 66 | `sub_499DF0`：int32，“机器全部 dword” | **int64 ×8**，机器全部 `fistp qword`（`DF /7`） |
| 67 | `sub_4B06D0`：int32，“机器 dword” | **int64**，`fistp qword`（`DF BD 24 FF FF FF`） |
| 69 | `sub_4C1EA0`：int32，“机器 dword” | **int64 ×10**，机器 `fistp qword`（`DF /7`） |
| 70 | `sub_4C3290`：int32 | **int64 ×10** |
| 73 | `41× int32（dword）+ 6× int64（qword）` | `8× int32（dword）+ 39× int64（qword）`（按 PE 字节） |
| 74 | `16 个 +0.5 站点（4 个 qword + 12 个 dword）` | `16 个 +0.5 站点（14 个 qword + 2 个 dword）`；31 plain 注明 25 qword + 6 dword |
| 91（新增） | — | `宽度（PE 字节复核）：plain 31 = 25 qword + 6 dword…`（§1.1.3 只补事实，不改结论） |
| 109 | `fistp` 总计 52 = 47 pair + 3 非成对 + 2 collapsed | 保留 52 对账，补 **52 = 40 qword + 12 dword（展开 50=39+11；collapsed 2=1+1）= 47 pair（39+8）+ 3 非成对（全 dword）+ 2 collapsed（`__ftol2` qword、`__set_statpf` dword）** |
| 440 | `# total width Counter({'dword': 41, 'qword': 6})` | `# total width Counter({'qword': 39, 'dword': 8})` + 旧脚本过期注释 |
| 450 | `# 分类表（基于 .c + 机器宽度；生成脚本）` | `# 分类表（基于 .c + PE 字节宽度；生成脚本）` |
| 453 | `# 47 数据行；width qword 6 / dword 41；half 16 / plain 31` | `# 47 数据行；width qword 39 / dword 8；half 16 / plain 31` + `pair_class.py` width 列过期注释 |
| 538 | `pair_reconstruct.py` 条目未标注 | 补注：`width` 读 `.lst` 操作数文本，2026-12-17 已证过期；宽度以 `fp-width-audit.md` 为准 |
| 561 | `int32 41 个、int64 6 个` | `int32 8 个、int64 39 个` |

说明：`fp-persistent.md` §1.5（FP 异常/状态字/SEH）本身没有宽度计数，无需改接口；对应的宽度事实在 §1.1、§1.1.4、§1.6 与 §3.1 已改。§1.1.4 的 52 对账与结论（3 非成对仍 nearest、`__ftol2` 初次取整、`__set_statpf` 非 cast）全部保留。

### 2.2 `decisions.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 7（新增） | — | 顶部加 `2026-12-17 FP 宽度更正` 行（依据 `fp-width-audit.md`；D9 口径/裁决不变） |
| 42 | `41×int32 + 6×int64` | `8×int32 + 39×int64` |

D9（口径/裁决）正文未改。

### 2.3 `fp-rounding.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 8（新增） | — | 顶部加更正行（39 qword + 8 dword、+0.5 14+2、52=40+12 等） |
| 18 | OBS 的“fild qword 0、fistp qword 6”都是展开口径 | “fild qword 0”正确；“fistp qword 6”是按 `.lst` 文本限定符的旧值，PE 字节展开实为 **39** |
| 37 | `fild qword` 0 站、`fistp qword` 6 站 | 保留引文并加括号更正：6 为 `.lst` 文本旧计数，PE 字节实为展开 39 |
| 48 | 转述 ADR 的 `fistp qword 6 站` | 保留引文并注明与 PE 字节不符、按字节展开为 39 |
| 90 | `fistp` 宽度：qword 6（6 函数名单），其余 41 个为 dword | qword **39**、dword **8**；6 函数名单只是 `.lst` 打印 `qword ptr` 的 6 条（其余 33 个 qword 不打印限定符） |
| 161 | `fistp qword`：展开 6（47 对中 6 对）；“OBS/ADR … 也是展开口径” | 展开 **39**（47 对中 39 对）；OBS/ADR 的 `fild qword 0` 是展开口径，`fistp qword 6` 是 `.lst` 文本限定符口径（旧值，已更正为 39） |
| 333 | `# expanded fistp qword 6 / collapsed 1` | `# expanded fistp qword 39 / collapsed 1` + 旧 parser 过期的注释 |

### 2.4 `cross-review.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 8（新增） | — | 顶部加更正行（依据 `fp-width-audit.md`） |
| 250 | `OBS` 的“fild qword 0 / fistp qword 6”也是展开 only | “fild qword 0”是展开 only；“fistp qword 6”与 PE 字节不符（`.lst` 只打印 6 行 `qword ptr`）；PE 字节审计为 47 对 39 qword + 8 dword、展开 50 = 39 qword + 11 dword |

### 2.5 `review-r3-instructions.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 5（新增） | — | 顶部加更正行（依据 `fp-width-audit.md`） |
| 158 | `fistp`: qword 6 · 其他 44 | `fistp`（按 PE 字节复核）：qword **39** · dword **11**（展开 50；旧 `qword 6 · 其他 44` 是 `.lst` 文本限定符） |
| 168 | `…的 float→int64 截断序列` | `…的 float→int32/int64 截断序列（47 对 = 39 qword + 8 dword）` |

未改该文件 L155 的 `fld: dword 1792 · qword 6`：它不是 `fistp`，不在本次审计（`fp-width-audit.md`）范围；如需同一口径复核应另开审计。

## 3. 未改的位置（传播点 / 边界）

| 位置 | 当前状态 |
|---|---|
| `docs/03-emulator/observations.md:908` | 仍为 `fistp qword 6 站`（OBS 原文）；按指令未改。审计 §5.5 已指出应按知识准入/追加更正流程处理 |
| `data/requirements/01M7CHE9T4NKHGKY2TQGVX6WK3.md:36` | 仍为 `fistp qword 6 站`（ADR 正文）；按指令未改，建议另派走需求/ADR 更正 |
| `docs/05-redesign/2026-12-17-lift-module-design/09-fp.md` | **本 subagent 未改**；当前工作树已有并行更正（如 L63/L191/L285/L1038/L1048 及 L1095–L1100 更正记录）。审计 §5.2 列出的位置现已按 39+8 / 14+2 呈现 |
| `docs/05-redesign/2026-12-17-lift-module-design/11-crt-stl-runtime.md:138` | **本 subagent 未改**；当前工作树已显示 `8×int32 + 39×int64` 并引用 `fp-width-audit.md`（并行更正） |
| `.tmp/redesign-verify/fp-persistent/pair_reconstruct.py` / `pair-reconstruct.out` / `pair-classification.tsv` / `pair_class.py` | 仍是旧 `.lst` 文本口径（41/6）；按指令未改 `.tmp` 产物。归档文本中已把这些读数标注为过期，宽度以 PE 字节审计为准 |
| `fp-persistent.md` §1.5 | 无宽度计数，无需改；未动 |
| `09-fp.md` L140/L159/L167 等机器形态/识别规则 | 本 subagent 未改（设计文件禁改）；并行修订后的当前内容与审计方向一致 |

## 4. 复核命令与结果

### 4.1 残留旧宽度计数检查

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
grep -rn -E "41×int32|6×int64|qword 6|qword 6 / dword 41|qword 6 · 其他 44|12 int32 \+ 4 int64|4 个 qword \+ 12" \
  docs/05-redesign/2026-12-17-lift-verification/ \
  docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md
```

结果：剩余命中均为**带更正标注的旧值引用**（`fp-rounding.md:18/37/48`、`cross-review.md:250`、`review-r3-instructions.md:158` 的括号说明），另 `review-r3-instructions.md:155` 的 `fld: qword 6` 非 `fistp`、未在审计范围。未出现未标注的 `41 × int32` / `6 × int64` 计数。

### 4.2 新宽度出现检查

```bash
grep -rn -E "39 qword|39×int64|8×int32|8 int32 \+ 39 int64|qword 39" \
  docs/05-redesign/2026-12-17-lift-verification/ \
  docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md | wc -l
# 14
```

### 4.3 未改传播点仍在（预期）

```bash
grep -n "fistp qword\` 6 站" \
  data/requirements/01M7CHE9T4NKHGKY2TQGVX6WK3.md docs/03-emulator/observations.md
# requirements:36  fistp qword 6 站（输入已是 53 位）
# observations:908  fistp qword 6 站（输入已是 53 位 ⇒ 空类）
```

这两处按要求**未改**；需由父级另派（需求/ADR 走追加更正流程，observations 走观察更正流程）。

### 4.4 PE 字节抽查（独立于 `.lst` 文本）

```bash
node tools/disasm.mjs --at --ea 0x408209 --bytes 4   # 00408209  DF 7D F8 8B   → qword（DF /7）
node tools/disasm.mjs --at --ea 0x4713f8 --bytes 4   # 004713f8  DB 5D C8 8A   → dword（DB /3）
node tools/disasm.mjs --at --ea 0x4e8305 --bytes 4   # 004e8305  DF 7C 24 10   → qword（__ftol2）
node tools/disasm.mjs --at --ea 0x505cf5 --bytes 4   # 00505cf5  DB 5D 08 9B   → dword（__set_statpf）
```

输出中可见 `sub_4081B0` 的 `0x408209` 在 `.lst` 里不打印 `qword ptr`，但 PE 字节为 `DF /7`；`sub_471180` 的 `0x4713F8` 字节为 `DB /3`。这与审计 §0/§7 一致。

### 4.5 本次确认未触碰的文件

```bash
git status --porcelain
# 本 subagent 改动的 5 个文件：
#   docs/05-redesign/2026-12-17-lift-verification/{fp-persistent,decisions,fp-rounding,cross-review}.md
#   docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md
# 未改 .tmp 产物、09-fp.md、11-crt-stl-runtime.md、data/requirements/**、docs/03-emulator/observations.md
```

> 注：`git status` 中 09/11 等文件的修改来自本次会话开始前/并行工作，不是本 subagent 所为；本 subagent 只写了上面 5 个归档文件与本报告。
