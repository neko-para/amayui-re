# ADV 日文原文 hover 叠层插件：patch 反查索引 + ctx.patch + 第二字体

- id: REQ-01M8GEBHFCA7W3S8GZG9BF2C62
- type: req
- status: doing
- parent: REQ-01M7T0VJPG2S0RZ1HNWW0HH3HY
- tags: [emulator-lift, plugin, adv, font]

## 目标

在**中文资源 + Amayui CN 字体**之上，**hover 到 ADV 区域**时用**不透明叠层显示该页的日文原文**（不是中文）。
定位按**指令 site**（`show-text 0x6e` / `display-furigana 0x196` / `end-text-line 0x6f`）反查，**不做文本匹配**
（字体映射非双射、日↔中非双射）。允许一帧延迟；hover 只用 UI 条件。

## 调研结论（`.tmp/plugin-adv-overlay/research.md`）

- ADV 正文不是 `TextOutA`；是 `GetGlyphOutlineA` + 引擎自贴层画布 ⇒ 位置不在 shim 入参。
- `0x82` draw-text 在 ADV 脚本 0 次；正文 = `0x6e` / `0x196` / `0x6f`；`ctx.at({script,opcode})` 真跑 8/8，
  `Tick.now.pos` 与离线索引逐个相同。
- `patch.json` **没有日文**且 `ops[].i` 是 diff 锚，不是语义对应 ⇒ **页级分组**：
  切页符 `wait-for-input`；453/453 支两侧页数相等（30,657 页）；SN0000 第 0 页 6 条日文 `show-text`
  → 产物 5 条中文（行数不等也能对上）；label 地址校验 436/436。
- 索引 30,539 group / 88,958 site；JSON 4.63 MB、紧凑 3.53 MB（最大 191 KB/脚本）>> 16 MiB heap，
  且沙箱无 `JSON`/`Map`/`Set` ⇒ **宿主预加载 + 窄查询**，⛔ 整份进 JS。
- 字体：`FontEngine` 单主 face + 后备链、`DrawStyle` 无 family ⇒ 需第二 face；SarasaGothicSC 已在
  `corpus/assets/fonts/SarasaGothicSC/`（临时绝对路径引用）。

## 收什么

1. **索引工具**：`tools/adv-overlay-index.mjs`（+ `tools/lib/adv-overlay.mjs` 纯函数）复用
   `tools/lib/patch.mjs` 的 `rowsOf`/`replay`：基线日文 + patch → 每脚本
   `{groups:[{id, japanese[], furigana[], sites[]}], sites:{pos→group}}`；输出 `dist/adv-overlay/`（生成物，
   ⛔ 不入库）；页数不等 ⇒ 该脚本 `mismatch` 不产索引；纯函数有单测。
2. **宿主 `ctx.patch`**：`{ available, reason?, lookup(script,pos), group(script,id) }`（只 RunCtx）；
   宿主懒加载索引（nlohmann），缺/坏 ⇒ `available=false` + lookup `undefined`（不崩）；参数错 TypeError。
3. **第二字体**：`FontEngine` 第二主 face + `DrawStyle.font:"host"|"jp"`；`--jp-font <绝对路径>`（或配置）；
   未知 font ⇒ TypeError；不提供 jp 字体时退回 host（warn 一次）。
4. **插件**：`scripts/plugins/adv-jp-hover.ts`：订阅 `0x6e/0x196/0x6f`；`groupId` 变化才取 `group()`；
   `render(rctx)` 里 `rctx.game.mouse()` 命中 ADV 矩形 ⇒ 不透明 `draw.rect` + 日文 `draw.text({font:"jp"})`；
   矩形先按配置（P1），配置项 `adv.rect` / `adv.jpFont`。
5. **装配/文档/门禁**：`--overlay-index <dir>`；`plugin.d.ts` 的 `PatchApi`/`DrawStyle.font`；
   合同 §4.17；e2e 用 SN0000 第 0 页验证（hover 前无叠层、hover 后有日文像素/readout）。

## 判据

- 索引：SN0000 的 page/site 与调研读数一致；全量 453 支页数相等；mismatch 不产索引。
- `ctx.patch`：纯 C++ 用例（lookup/group/缺失/坏索引/参数错）。
- 字体：jp 文本用 Sarasa 面渲染（像素/字形可判）；host 文本不受影响。
- 插件 e2e：hover 矩形内出现不透明层 + 日文；非 hover 不画；一帧延迟可接受。
- 全量 `ctest` / `pnpm test` / `pnpm verify` / `requirements validate` 绿。

## 未做 / 边界

P3 逐行精确框；backlog/读档重放兜底（`0x20a`/`0x1ce` 未证）；人名/说话人（不在 0x6e 系）；
系统日文字体 fallback；索引是否 LFS/随包分发（含日文原文，需许可）；多场景矩形（层 3–7 是 800×720@250）。

## 进展（2026-11-28）

- **索引**：`tools/adv-overlay-index`（schema v2，页级 + `tokens` 基线行序）；全量 453 支 / 30,539 groups / 88,958 sites / 10.8 MB，0 mismatch；`dist/adv-overlay` 生成（不入库）。
- **宿主**：`ctx.patch`（RunCtx，manifest 白名单懒加载）+ `--overlay-index`；`plugin-patch-index` / `plugin/patch-api` 绿。
- **字体**：`FontFace{Host,Jp}` + `--jp-font <绝对路径>` + `DrawStyle.font:"jp"`；Sarasa SC e2e：jp 行 999 px 差异、host 行 0 px。
- **插件**：`adv-jp-hover.ts` 订阅 0x6e/0x196/0x6f，site→`ctx.patch` 反查，hover 不透明叠层 + 日文 tokens（`advRuby` 可选）；SN0000 第 0 页截图完整（含 融合/ディル＝リフィーナ/三神戦争）。
- 门禁：全量 `ctest` 144/144、`pnpm test` 187、`pnpm verify` 448、`typecheck` 0；真 exe 截图在 `.tmp/plugin-adv-overlay/`。
- **待体验后调**：hover 矩形（P1 配置 / 后续 P3 逐行）、backlog/读档刷新、人名/说话人、ruby 真排版、索引分发/许可。

## 最终形态补记（2026-11-28）

- **单 context**：全部 `--plugin` 一个 QJS context；模块顶层 `registerPlugin({name,start,render?})`；依赖 = 普通 ESM import；`settings` 自动预加载；`--plugin` 重复 warn；任一加载/start 失败 exit 2；运行期异常 log+ignore；readout 只名字。
- **字体**：插件 UI 默认 Std（`--std-font`，`--jp-font` 别名；dev 自动 Sarasa），Amayui CN 只给游戏文本（`font:"host"` 显式）。
- **参数**：`--plugin-param` = JSON domain/key 覆盖 appdata config（测试用，不落盘）；`ctx.params` 只是扁平测试视图；adv 诊断键 = `adv.hover/ruby/x/y/w/h`。
- **布局**：`routes/`（load-save/quit-at-title/scenario-*）、`lib/scene/TITLE.ts`、`lib/` 纯库、顶层业务/基建；相对 import 语义不变，边界=plugin 根；id 搜索含 routes。
- **adv 修复**：折行缓存（无逐字 measure）、hover 移出清叠层、换页继续、默认索引按 exe 路径找；两页 A/B 截图在 `.tmp/plugin-adv-overlay/shot-fix-*`。
- 门禁：全量 ctest 144/144；`plugin-runtime` 1408；`plugin-config` 4871；`pnpm test` 187；`verify` 448/2。
- **待你体验**：hover 矩形/叠层位置/是否要注音/backlog；之后再决定 P3 逐行框与索引分发。
