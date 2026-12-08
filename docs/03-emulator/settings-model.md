# 插件设置模型（schema 化）与配置界面的衔接 —— 设计评估（2026-12-02）

> ★ 本文件是**设计评估**：结论与三档方案已定，待裁决项在 §⑤ 与 `release-packaging.md` §7。
> ★ **2026-12-03 更新（C1a 已落地）**：schema 改为 module 顶层 `registerPlugin({ settings })`，宿主在装载期
>   归一、`initFromFiles` 之后写 `settings.schema`；本文 Q1 / Q2 / Q3 / Q5 里"`registerSettings` 在 `start` 里"
>   的描述是 **2026-12-02 的历史现状**，勿据此实现（现行见 ① 与 Q3 的 2026-12-03 落地段）。
> 关联单 `REQ-01M8S8DVJKQJ788FXRYWHKJY2S`（发行产物）与其子单。
> 口径：v1 = 宿主配置（`amayui.json`，schema 编进二进制）+ 原生界面只画**静态可知**的配置；
> 插件标准配置是 v1.5 的**附加段**（可发现才显示）。⛔ 不把宿主静态 schema 与插件动态 schema 合并成一套。

只读评估，不含实现。所有行号是**本次读到的那一版**。

## ① 现状模型一句话

插件在 **module 顶层** `registerPlugin({ settings })` 声明自报 schema；宿主在装载期（`initFromFiles`，⛔ **不调 `start`**）归一，并在 `initFromFiles` 之后、`startAll` 之前写进**保留配置域** `settings.schema`（`PluginHost::syncSettingsSchema`；C1a，2026-12-03）。经典回退 HUD 的二级页（`scripts/ui/settings-page.js:158` `drawPage`）每帧 `all()` 读它、只按 `type ∈ {bool,number}` 画控件；宿主只提供**值类型无关**的 KV 桥（`src/runtime/config.h:114` `ConfigBridge` ← `src/plugin/plugin_config.cpp:700` `set`），文件 = `<--appdata>/plugin-config.json`。★ 旧口径（2026-11-25—2026-12-02）= 插件在 `start(ctx)` 调 `registerSettings(ctx, spec)`；那个 JS 写侧已**删除**（C1a，归一只剩宿主一份）。

## ② 六个问题

### Q1 表达力：schema 侧便宜，渲染器侧是唯二大头

| 要动的地方 | 现状 | 加 string/enum/int/path 的改动 | 量级 |
|---|---|---|---|
| `settings.ts` 类型与白名单 | union `:308`；`buildSchema:372` 的 type 过滤 + 字段白名单；`sameEntry:405` 的 fields 数组 | 三处都要改 | ~40 行 |
| 宿主 `ConfigBridge` | **没有 schema 语义校验**（`validateValue:157` 只查形状/大小/UTF-8） | 类型无关 ⇒ **0 行**；做成强校验是新代码 | 0 或 +200 |
| `settings-page.js` | 读侧 type 过滤 `:361`、命中 `:421`、绘制分支 `:254`；D6 禁输入框/下拉 | string/enum 只能**显示不能编辑** ⇒ 只读显示 + enum ◀▶ | ~60–100 |
| 新原生渲染器 | 空 | 每类型 +80–150，另加布局/焦点 | 400–800 |

★ 最大陷阱：只改 union 不改 `buildSchema`/`sameEntry` ⇒ 新字段在写盘时**被静默丢弃**，且 `sameEntry` 判"相同" ⇒ 盘上 schema **永不更新**、两个渲染器都显示旧 UI，且 `registerSettings` 设计上**永不抛错** ⇒ 无症状。
★ `int` 不需新存储（double；`min/max` 已有），只需渲染器整数校验；读侧 `intSetting:114` 已有。
★ `enum` 需新字段 `values: string[]`，存储是 string，**不需要新值类型**。
★ `path` 的**存在性校验 JS 侧做不了**（沙箱无 fs；`ctx.appdata.stat` 仅 appdata 相对路径，`plugin.d.ts:145`）⇒ 要么只由原生侧校验，要么新增宿主 API（+50 行）。

### Q2 「标准配置 vs 内部变量」这条切

- **已经有一条，但是"声明"不是"约束"**：`settings.schema` 只影响画什么；未登记的 key 照旧持久化（`set` 不看 schema），页面只是不画。
- 缺三样：① 强制"未登记不许持久化"——宿主 `set` 期不知道 schema（schema 本身是一个 JS 写的域）⇒ 要么靠约定（0 行），要么把 schema 引到宿主（Q1 的 +200 且破坏前向兼容）。② 域归属：`domain` 是插件手写字符串，宿主不校验"这域属于谁" ⇒ 约定，非约束（0 行）。③ **默认值两份真源**：schema 的 `default` 与代码里的 `intSetting(..., fallback)` 可漂（UI 显示 10、插件实际 5）——这是**现存的隐患**，修它 ~20 行（让 `registerSettings` 把归一后的 spec 回给读点）。
- 建议：保持"schema = 声明、不强制"；只把 ③ 当 bug 修。⛔ 不引入宿主侧 declare-or-throw。

### Q3 单一真源 + 关键冲突（比预想更糟：三道墙）

今天真相链：插件代码（唯一真源）→ `settings.schema`（快照）→ 页面（严格读、坏形状跳过）。写侧宽松（永不抛）、读侧是**唯一语义权威**，宿主只保证形状/大小。

1. **时序**：原生界面在插件求值之前 ⇒ 首启没有 schema。
2. **循环**：`plugin-config.json` 在 `<--appdata>/`（`plugin_config.cpp:321`），而 **appdata 档正是界面要配的东西**（`release-packaging.md` §4 三档）⇒ 想读 schema 先得知道 appdata 根。
3. **缺省档直接没有这个文件**：不给 `--appdata` ⇒ `attach("")` ⇒ `available=false`（`plugin_config.cpp:320`、`plugin_appdata.cpp:114`）⇒ `ctx.config` 不可用、`registerSettings` 静默返回 ⇒ **install 档（§4 现状缺省）下插件标准配置完全不存在**；`system` 档未实现。

★ **2026-12-02 追加**：若采纳 `plugin-schema.md` 的**声明式 schema**（schema 写进 module 顶层的 `registerPlugin({ settings })`，
宿主在装载期就拿到、不调 `start`），则**墙 1 与墙 2 对 schema 消失**（schema 不再依赖 appdata，也不再等 `start`）；
**墙 3 只影响"值"**（`plugin-config.json` 仍可能不存在）⇒ 唯一剩下的前置是 appdata 缺省档的裁决。

★ **2026-12-03 落地（C1a）**：以上追加已实现 —— `registerPlugin({ settings })` 在 module 顶层收集 / 归一，
`PluginHost::syncSettingsSchema()` 在 `initFromFiles` 之后、`startAll` 之前写 `settings.schema`；旧 JS 写侧
`registerSettings` / `buildSchema` / `sameSchema` / `sameEntry` 已删除。⇒ **墙 1 / 墙 2 对 schema 已消失**；
墙 3（install 档没有 appdata）仍只影响"值"，且 sync 在 `no_appdata` 时**静默**（不刷 warn、不失败）。

⇒ 结论：**v1 原生界面只能显示"静态可知的宿主配置"**（`amayui.json`，schema 编译进二进制，无循环）；插件 schema 只能是"可发现才显示的附加段"（读 appdata 下的 plugin-config.json，缺 → 显式写"无 appdata / 插件未运行 ⇒ 无插件设置"）。⛔ 不要为拿 schema 在启动期**调 `start`**（那要 RunCtx）。
★ 若采纳声明式 schema（`plugin-schema.md`），本条改成：**装载期 module 求值收 schema**（仍⛔ 不调 `start`），schema 不再读 appdata。

### Q4 两渲染器漂移

- 漂的不是 schema，是**值语义**：`settings-page.js:500` `readBool` 与 `settings.ts:179` `normalizeBool` 已经有两份"什么算合法 bool"（页面给 `<invalid>`，插件 throw）——加原生就是第三份。
- 三选：① schema 版本号（不解决语义）② 构建期快照（插件是 JS 动态注册，做不了）③ **按类型分工（推荐）**：overlay 只画 bool/number（现状不动），string/enum/path **只有原生**。重叠面 = 0 ⇒ 漂移面 = 0；再加一条统一规则"非法值只显示、不修"。
- 12 行上限：**保留**（版式约束，不是能力约束）。⛔ 不要为富类型扩 overlay：输入框/IME/滚动会把 550 行的纯绘制文件变成输入子系统。

### Q5 插件接入成本

- 实测：`registerSettings` 全仓 **1 处生产调用**（`field-point-visible.ts:393`，2 个 bool 项）；另有 1 个薄壳内置 module（`plugins/settings.ts`）。产物插件约 7 个（`routes/` 5 + `field-point-visible` + `adv-jp-hover`），其中读 `ctx.config` 的 3 个（field-point-visible / routes/load-save / adv-jp-hover）。
- 迁移：现有 2 个 bool 项**零改动**。`routes/load-save.ts` 的 5 个 key（`expect`/`saveDir`/`timeoutMs`/`precheck`/`slot`）未登记，要变标准配置需 +1 次调用（~15 行）；但 `expect: string[]` **没有对应类型**（用户列的 4 类里没有数组）⇒ 要么加 `string[]`，要么它继续留在"内部变量"。
- 接入新区块 = 一次调用 + `entries` 一段（~10 行），与今天相同；唯一新增成本 = **default 与代码 fallback 两处要对齐**（Q2-③）。

### Q6 结论

**在现有模型上小步快跑**：schema 侧 ~100 行、宿主 0 行，不动值类型、不动持久化。真正的大头只有"新原生渲染器"（那是**新 consumer**，不是新模型）。**大幅增加复杂度的不是扩类型，而是把两套 schema（宿主 `amayui.json` 静态 / 插件 `settings.schema` 动态）合并成一套**——那一步不要走。

## ③ 三档方案 + 复杂度增量

| 档 | 动哪些文件 / 改什么 | 插件侧 | 原生侧（新写/改） | 复杂度增量 | ⛔ 不做 |
|---|---|---|---|---|---|
| **最小可用（v1 推荐）** | `amayui.json` 载入器 + §4 的 SDL 对话框 + C++ 静态宿主 schema 常量表（7 键：string/enum/path/int/bool） | 无 | ~200–300 行（含 §4 的 4 条启动校验） | +1 个小模块；`settings.ts` / `settings-page.js` / `plugin_config.cpp` **0 行** | 插件标准配置进原生界面 · 数组类型 · schema 版本升级 |
| **推荐（v1.5）** | 上面 + `settings.schema` 加 string/enum/int（`values` 字段）+ 修 `buildSchema`/`sameEntry` 白名单 + 原生"插件设置"段（读 appdata 下 plugin-config.json；缺失写一行说明） | 可选：load-save +15 行 | 新 `src/ui/config_form.{h,cpp}` ~500–700（4 类控件+校验+错误行）、宿主配置载入 ~200 | 总计 ~800–1000 行；两个 consumer，但**不重叠**（Q4-③） | 宿主 set 期 schema 校验 · declare-or-throw · overlay 输入框 · 嵌套 group（`audio`/`font` 展平成 `audio.mode`，key 字符集允许 `.`，0 行代价） |
| **过度设计（明确不做）** | plugin-config.json 变权威注册表（每次 `set` 都对 schema）+ 版本迁移 + 删 overlay 只留原生 + 构建期快照 | **每个插件必须登记，否则失去持久化** | +400 起（含迁移） | `plugin_config.cpp` +300–500、新 C++ schema 模块 ~300 | 与 `--plugin-param` 覆盖、未知 key 前向兼容（`config.h:6`）、"非法一律 throw 不钳制"（`settings.ts:22`）直接冲突 |

## ④ 与 `release-packaging.md` §4 的衔接

- **schema 版本**：`amayui.json` 已有 `schema:1`（未知 ⇒ 硬错），保留；插件侧沿用信封 `version:1`，**加字段是加法**（两读侧都忽略不认识的字段）⇒ v1 不引入第二套版本号。真要断代，加在 `settings.schema` 的域上；★ 旧口径"必须同时改 `sameEntry` 的 fields，否则旧盘永不重写"只作历史 —— C1a 起写侧比较器在宿主（`PluginHost` 的专用比较器），`sameEntry` / `buildSchema` 已删除。
- **缺省档**：**§7-8 的 appdata 缺省必须先裁决**——install 档下 plugin-config.json 不存在（Q3-3）。缺省走 install ⇒ "插件标准配置 + 原生界面"在缺省配置下是**空功能**。建议：缺省 `custom`（包内便携），或明确"插件配置只在 custom/system 可用"并写在界面上。
- **校验错误怎么给玩家**（分两类，别混）：启动关键键（`game_dir`/`exe`/`appdata`）⇒ 阻塞，逐字段"哪个键 + 期望什么"（§4 已有）；**插件标准配置 ⇒ 不阻塞启动**：坏值只显示 `<invalid>`、写失败显示"只读/无 appdata"、原生**不得静默改值或钳制**（与 `settings.ts:22` 同一口径）。玩家文案只讲"这一项无效 + 期望什么"，不暴露 domain/key 形状。

## ⑤ 待核

1. `system` 档下 `plugin-config.json` 落哪（真 `%LOCALAPPDATA%` / exe 目录 / 安装树）？未定 ⇒ 决定原生界面能不能读到 schema。
2. §7-8 的 appdata 缺省档未裁决（见 ④）。
3. 原生组件库选型是另一个 agent 的活；上面行数按"无现成表单控件"估。
4. ⛔ 前提更正：`normalizeEntry` **不存在**（现名 `buildSchema:372` / `sameEntry:405`），本评估以现名为准。
5. `string[]`（load-save 的 `expect`）不在用户列的 4 类里；要不要作为标准类型？
6. `amayui.json` 的 `audio`/`font` 是嵌套对象；本文建议展平，需确认不影响 §4 的文件格式（玩家手改友好度）。
7. `RenderCtx` 无 `config`（D2 收窄）；原生界面不经过 JS ⇒ 不冲突，但"插件在 render 里读配置"这轮仍不可用，别混进来。
