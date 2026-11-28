# adv-overlay-index — ADV 日文 / 页 / 站点反查索引（生成物）

> 生成物落 `dist/adv-overlay/**`（`dist/` 已被 `.gitignore` 覆盖 ⇒ **不入库**）。
> 字段 / 不变量 / 失败模式的唯一真源是 `pnpm tools adv-overlay-index describe`；本文只写**怎么用**，不复述 schema。

## 它是什么

运行时插件只拿得到 `(script, pos)`（`Tick.now`，pos 口径见 `apps/emulator-lift/src/runtime/instr_hook.h:21`）。
这份索引把 `(script, pos)` 反查回**这一页的日文原文 + 振假名**：

```
基线反汇编（dist/views/data/<脚本>.txt）
  + data/translations/patch.json
  ── tools/lib/patch.mjs 的 replay()（⛔ 不复制 patch 语义）
产物行序 ⇒ 按页（wait-for-input 0x72）切 ⇒ 每页 site pos ⇒ siteToGroup
```

产出的文件（一支脚本一份，宿主按脚本懒加载）：

```text
dist/adv-overlay/
  manifest.json          # {schemaVersion, generatedFrom, scripts[], mismatches[], totals}
  SN0000.BIN.json        # {script, pages:[{id,japanese,furigana,sites}], siteToGroup}
  ...
```

`pages[].id` 是 **group id**（= 数组下标），**不是物理页号**：没有文本指令的空页不建 group，所以
`id` 可能比物理页号小。宿主只需要 `siteToGroup[pos] → id`，再取 `pages[id]`。

## 字段

| 字段 | 类型 | 说明 |
|---|---|---|
| `script` | string | 脚本文件名（含 `.BIN`，与 patch 的键同形） |
| `pages[].id` | number | group id（`pages` 下标；不是物理页号） |
| `pages[].japanese` | string[] | 基线该页 `show-text` 的字符串字面量（按行序；无字面量的 `(global-string …)` 不收） |
| `pages[].furigana` | `[主词,よみ][]` | 基线该页 `display-furigana` 的两字面量对（按行序） |
| `pages[].sites` | number[] | 产物该页 `show-text` / `display-furigana` / `end-text-line` 的 pos（按行序） |
| `siteToGroup` | `{[pos]: id}` | 扁平反查表；值 = `pages[].id` |
| `manifest.schemaVersion` | number | 1；不匹配即拒读 |
| `manifest.generatedFrom` | object | `patchSha` / `baseKey` / `codecSha` / 相对路径（判"输入变没变"） |
| `manifest.scripts[]` | object | `{name,pages,groups,sites,bytes}` 逐脚本计数 |
| `manifest.mismatches[]` | object | `{script,basePages,resultPages,reason}`；页数不等 |
| `manifest.totals` | object | 全量读数（含 label 校验计数） |

字段 / 枚举的**唯一真源**是 `pnpm tools adv-overlay-index describe`（本文只列名字，不复述不变量）。

## 先决条件

`dist/views/data/` 必须在场（基线反汇编视图，生成物）。缺了就先生成一次：

```bash
pnpm tools patch view --kind data
```

本工具**不**自己反汇编全部 BIN —— 那是 `patch view` 的活。缺视图时 `gen` 会报错并给出上面这条命令
（不会静默少一支）。

## 怎么查

```bash
pnpm tools adv-overlay-index gen                    # 全量重算，dry-run：打印 scripts / groups / sites / 字节
pnpm tools adv-overlay-index gen --name SN0000.BIN  # 只看一支（partial 只能 dry-run）
pnpm tools adv-overlay-index check                  # 重算 + 与磁盘逐结构（+ 字节数）比较；红 = 忘了 gen --write
pnpm tools adv-overlay-index describe               # 字段 / 不变量 / 真源 / 失败模式（schema 唯一真源）
node tools/adv-overlay-index.mjs gen --write        # 独立跑（不经 pnpm / DSH）
```

读生成物：

```bash
node -e "const d=require('./dist/adv-overlay/SN0000.BIN.json'); console.log(d.pages[0])"
node -e "const m=require('./dist/adv-overlay/manifest.json'); console.log(m.totals, m.mismatches)"
```

- **页数校验**：`gen` 打印 `N/N 页数相等 · mismatch 0`；不等的脚本进 `manifest.mismatches`、**不产索引**。
- **label 校验**：`gen` 打印 `label 地址 == 累加 pos`；任一不符 ⇒ 直接失败、不写盘（pos 公式不成立）。
- **哪些脚本没索引**：`manifest.mismatches`；**哪些脚本没有 ADV 文本**：`manifest.scripts[].groups === 0`。

## 怎么改

| 改了什么 | 做什么 |
|---|---|
| `patch.json`（译文） | `pnpm tools adv-overlay-index gen --write` |
| 基线安装树 / 视图 | `pnpm tools patch view --kind data` 后 `gen --write`（`check` 会先报 `baseKey` 变了） |
| 分组语义（切页符 / site 集合 / 日文取哪侧） | 改 `tools/lib/adv-overlay.mjs` + `tools/test/adv-overlay.test.mjs` + 同步 `--describe` |
| 索引字段 / manifest 字段 | 改 `tools/adv-overlay-index.mjs` 的 `describe()` 与写盘处；**同一处**改 `describe` 才算数 |

⛔ **不要手改 `dist/adv-overlay/**`**：`check` 会红（它按当前 patch + 视图重算）。
⛔ **不要为"让 check 绿"去改测试或改弱判据**。`check` 红只有三种正解：重跑 `gen --write`、
重新生成视图、或改分组语义（并补测试）。

## 宿主要怎么用它（B 片接口）

索引的消费面很窄，宿主只需两个查询：

```text
lookup(script, pos) -> groupId | undefined     // 读 <script>.json 的 siteToGroup[String(pos)]
group(script, groupId) -> {id, japanese, furigana, sites}
```

- **按脚本懒加载**：中位 / 最大文件字节看 `manifest.totals.medianBytes` / `maxBytes`；一次 `parse` 毫秒级。
- **`lookup` 的 pos 是十进制整数**（JSON 对象的键是字符串，宿主侧用 `std::to_string(pos)` /
  `std::stoul` 这一层转换）；`pos` 与 `Tick.now.pos` 同一坐标系。
- **group id 不是页号**：不要拿它去算"第几页"；要页号请从 `pages` 的下标反推（空页已被跳过）。
- **`japanese` 只含字面量**：`show-text … (global-string id)`（如 `show-text 2 (global-string d5d)`）不贡献条目，
  但它的 site 仍在 `sites` / `siteToGroup` 里 ⇒ 命中它时能拿到本页其余字面量。
- **不可用时的语义**：索引目录不存在 / 脚本没有文件 / pos 没命中 ⇒ `ctx.patch.available=false` 或
  `lookup` 返回"无"；宿主不要把它当成"这一页没有日文"（`japanese: []` 也可能是真的没有字面量）。

## 失败模式

| 症状 | 原因 / 处置 |
|---|---|
| `缺基线视图：dist/views/data/…` | 没生成视图 ⇒ `pnpm tools patch view --kind data` |
| `基线视图与 patch 不是同一份基线` | patch 的 `baseSha` 与 `dist/index/base.json` 不符 ⇒ 重新生成视图，或确认 patch 锚的是当前安装树 |
| `页数校验 N/N` 里出现 mismatch | 译文改了**页数**（插入 / 删除了 `wait-for-input` 或整页）⇒ 该脚本不产索引；先确认 patch 是否该动页边界 |
| `label 校验失败` | 指令表 / 反汇编器变了，`0x3C + 4*(1+2*argc)` 不再成立 ⇒ 修格式层，不要改索引 |
| `check` 报 `patchSha / baseKey` | 输入变了 ⇒ `gen --write` 或重建视图 |
| `check` 报 `多余文件` / `缺逐脚本 JSON` | 生成物目录被手改 / 上次 gen 中断 ⇒ 重跑全量 `gen --write`（会清掉不再产出的 `*.json`） |
| `--name --write` exit 2 | partial 不写 manifest（全量的账不能被部分重写）⇒ 跑全量 |
