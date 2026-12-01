# 配置界面里的插件管理：枚举真源 + 声明式 schema（registerPlugin({settings})）+ 启停

- id: REQ-01M8S9QVY22RKC7A1XG9GBW7TZ
- type: req
- status: open
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- tags: [emulator-lift, plugin, settings, release]

## 一句话

配置界面里要能**管插件**（列出有哪些、启停、每个插件的标准配置），而这条链的前置不是 schema 而是**插件枚举**：
今天 `--plugin <id|path>` 只按显式 id/path 解析（`src/plugin/plugin_search.cpp:202-217`，id 只查两个白名单根），
**发行包里没有插件清单**（`rg -n plugin tools/release.mjs` = 0 命中）；扫目录自动装载 = 从用户可写目录执行 JS，
与今天 `--plugin` 显式 opt-in 是**两种信任模型**。

## 已裁决（2026-12-02，见 `docs/03-emulator/plugin-schema.md`）

- **schema 声明式化**：`registerPlugin({ name, start?, render?, settings? })` —— schema 在 module 顶层声明，
  宿主在 **装载期**（`initFromFiles`，**不调 `start`**）就拿到。⇒ `settings-model.md` 的三道墙里
  **墙 1（时序）/ 墙 2（appdata 循环）对 schema 消失**，墙 3 只影响"值"。
- ⛔ **不做"特殊启动插件跑 describe"**：`start` 里 `registerSettings` 与 `ctx.at` 是**交错**的
  （`scripts/plugins/field-point-visible.ts:386-413`），"跑完 schema 就抛"能否成功取决于插件内部语句顺序；
  `routes/load-save.ts:103-104` 的 `start` 还会先做校验。唯一的结构化保证 = **schema 不在 `start` 里**。
- 构建期提取（打包时生成 `resources/plugins/schema.json`）退化为本方案的**可选打包层**（发行期零执行）。

## 要做的（未做）

1. 契约加法：`registerPlugin` 增 `settings` 成员；同步 `scripts/plugins/plugin.d.ts`、`scripts/plugins/README.md`、
  `docs/03-emulator/plugin-runtime.md` §4.6、`core-shape` 的成员表与 `facets()` 具名构造。
2. 宿主：装载期收集 / 归一（`settings.ts` 的归一逻辑要搬成 C++ 一份，⛔ 不留两处）/ 序列化 / `facets` 透传。约 +150~220 行。
3. **插件枚举真源**：打包出一份 `plugins/index.json`（显式列表 + 版本 + sha），⛔ 不靠扫目录
   （扫目录 = 用户可写目录自动执行，信任模型不同）；要不要允许用户加插件、加了怎么纳入枚举 —— 待裁。
4. 迁移：`field-point-visible.ts` 的 `registerSettings` 搬到 `registerPlugin({ settings })`（~10 行、净 0 行）。
5. 配置界面里的"插件"段：列出枚举项 + 启用状态 + 各自的标准配置（值仍走 `plugin-config.json`；没有 appdata 时**只读显示**）。

## 判据

- schema 在**不调 `start`** 的情况下可被宿主读到（夹具：一个 `start` 里 `throw` 的插件，装载期仍能拿到 schema）。
- ⛔ 不许"扫目录自动装载"：发行包里必须有一份可审计的清单。
- 与 `REQ-01M8S8T6FHX1Y0GRP1DD8SP3J8`（缺 game-dir 时的可见失败面）不同：本单是"配置界面之前不要卡住/不要乱执行"。

## 未做 / 待裁

- 用户能否自行加插件（信任模型）；`registerSettings`（旧入口）留还是删（留 = 两真源）。
- `schema default` 与代码 fallback 的两份真源是既有 bug（`REQ-01M8S98VP1CK29T9GTG56X5EWY`），本单不修。
