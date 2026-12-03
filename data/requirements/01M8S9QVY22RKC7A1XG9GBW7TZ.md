# 配置界面里的插件管理：枚举真源 + 声明式 schema（registerPlugin({settings})）+ 启停

- id: REQ-01M8S9QVY22RKC7A1XG9GBW7TZ
- type: req
- status: doing
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- tags: [emulator-lift, plugin, settings, release]

## 一句话

配置界面里要能**管插件**（列出有哪些、启停、每个插件的标准配置），而这条链的前置不是 schema 而是**插件枚举**：
今天 `--plugin <id|path>` 只按显式 id/path 解析（`src/plugin/plugin_search.cpp`，id 只查两个白名单根），
**发行包里没有插件清单**；扫目录自动装载 = 从用户可写目录执行 JS，与今天 `--plugin` 显式 opt-in 是**两种信任模型**。

## 已裁决（2026-12-02）

- **schema 声明式化**：`registerPlugin({ name, start?, render?, settings? })` —— schema 在 module 顶层声明，
  宿主在 **装载期**（`initFromFiles`，**不调 `start`**）就拿到。
- ⛔ **不做"特殊启动插件跑 describe"**：`start` 里 `registerSettings` 与 `ctx.at` 是**交错**的，
  唯一的结构化保证 = **schema 不在 `start` 里**。
- 构建期提取（打包时生成 `resources/plugins/schema.json`）退化为可选打包层。

## 进度

- ✅ **C1a（2026-12-03）**：`registerPlugin({settings})` 合同 + 宿主装载期归一/写 `settings.schema`
  + `registerSettings` / `buildSchema` 从 JS 删除 + `field-point-visible` 迁移 + 文档/类型同步。
  守卫：`plugin-runtime` 的 `plugin/settings-only` / `settings-not-object` / `settings-without-start` /
  `settings-normalize` / `settings-schema-owner-rewrite` / `settings-no-appdata`。
  同轮收口 `REQ-01M8S98VP1CK29T9GTG56X5EWY`（缺省只留一份）。
- ⬜ **C1b**：`plugins/index.json` 枚举真源 + 打包随包 + `amayui.json` 的 `plugins.disabled`（稀疏禁用）
  + GUI 按清单自动装载（CLI 仍只认 `--plugin`）。⛔ 不扫用户可写目录；用户自加插件另开子单。
- ⬜ **C2**：配置界面"插件…"段（SDL 消息框串行问答：启停 + 只读 schema 摘要），并把插件装载
  上提到 `preflight` 之前。前置（module 求值预算）已落地；UI 形态见
  `.tmp/reveq/01M8S9QVY22RKC7A1XG9GBW7TZ/analysis.md`。

## 要做的（剩余）

1. **C1b**：写 `release/plugins.json`（发行 allowlist，只列根上的用户面插件）→ 打包复制入口 +
   `settings.ts` + `lib/`，生成 `resources/plugins/index.json`（`{schema:1, plugins:[{id,name?,entry,sha256}]}`）；
   运行期纯解析器校验 id/entry/sha/越界；GUI 在 `--plugin` 之外并入清单项，按 `plugins.disabled` 过滤；
   坏 index / 缺件 / sha 不符 ⇒ exit 2；缺 index 且缺 manifest（开发构建）⇒ 一行说明、不自动装载。
2. **C2**：摘要框加"插件…"；逐插件框显示 id / 启用状态 / schema 摘要；切换启停原子写 `amayui.json`；
   `--no-ui` 不弹不写；插件装载上提后 `ctx.config` / `ctx.appdata` 仍在 `start` 前就绪。

## 判据

- C1a（已满足）：装载期不调 `start` 也能拿到 schema；只声明 `settings` 合法；坏声明只丢条目不打死装载；
  旧盘缺 `owner` 会被重写一次；无 appdata 静默不写、不失败。
- C1b：只认清单、不扫目录；坏 index / 缺件 / sha 不符 exit 2；`plugins.disabled` 往返；禁用项不装载。
- C2：GUI 非交互 CTest 能在 `--no-ui` 下看到 schema 摘要；启停写盘；禁用项不 start / 不 render。

## 未做 / 待裁

- 用户能否自行加插件（保守默认：只认发行清单，`--plugin <path>` 是逃生门）；发行哪些插件。
- `registerSettings` 旧入口已删（⛔ 不留兼容壳）；外部插件会在类型档/运行期 import 响亮报错。
- `schema default` 双真源已由 `REQ-01M8S98VP1CK29T9GTG56X5EWY` 收口，本单不再修。
- `system` appdata 档 / 原生 UI 选型 / 版本迁移：不在本单。
