# 配置界面里的插件管理：枚举真源 + 声明式 schema（registerPlugin({settings})）+ 启停

- id: REQ-01M8S9QVY22RKC7A1XG9GBW7TZ
- type: req
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/gui_config.cpp#plugin-ui-model
- tags: [emulator-lift, plugin, settings, release]

## 一句话

配置界面里要能**管插件**（列出有哪些、启停），并区分**随包插件**与**用户脚本**；设置 schema 走声明式，
启动界面只做启停，逐项设置值仍在游戏内 HUD 设置页。实现与手工 QA 配方见
`repo:docs/03-emulator/plugin-management.md`。

## 已裁决（2026-12-02 / 2026-12-03）

- **schema 声明式化**：`registerPlugin({ name, start?, render?, settings? })` —— schema 在 module 顶层声明，
  宿主在装载期（`initFromFiles`，**不调 `start`**）就拿到。
- ⛔ **不做"特殊启动插件跑 describe"**：`start` 里 `registerSettings` 与 `ctx.at` 是交错的，
  唯一的结构化保证 = **schema 不在 `start` 里**。
- **两个来源**：随包 = `resources/plugins/index.json` 显式清单（默认启用，⛔ 不扫目录）；
  用户 = `<distRoot>/plugins/*.ts|js|mts` 非递归列名（默认禁用，启用后才装载）；CLI `--plugin` 总是显式装载。
- **启动界面只做启停**，不画逐项设置表单；设置值仍由 `settings.schema` → 游戏内 HUD 设置页。
- 配置状态在 `amayui.json` 的 `plugins.disabled`（随包稀疏禁用）/ `plugins.user_enabled`（用户显式启用）；
  严格 schema，未知 id warn + 忽略。

## 进度

- ✅ **C1a（2026-12-03）**：`registerPlugin({settings})` 合同 + 宿主装载期归一/写 `settings.schema`
  + `registerSettings` / `buildSchema` 从 JS 删除 + `field-point-visible` 迁移 + 文档/类型同步。
  守卫：`plugin-runtime` 的 `plugin/settings-only` / `settings-not-object` / `settings-without-start` /
  `settings-normalize` / `settings-schema-owner-rewrite` / `settings-no-appdata`。
- ✅ **C1b（2026-12-03）**：`release/plugins.json` allowlist → `resources/plugins/index.json` + 打包；
  纯解析/核 sha/稀疏禁用/用户目录扫描；GUI 自动装载、CLI 不变；`plugins` 配置严格 schema。
  守卫：`plugin-index`、`gui-config-preflight` 的 plugins 往返 / 严格 schema、`package.test.mjs`。
- ✅ **C2（2026-12-03）**：启动摘要 → `设置…` → `插件管理` 串行问答；每项显示 id / 来源 / 状态，
  `[启用/禁用] [下一条] [返回]`；切换立即原子写 `amayui.json`，成功才前进内存态，失败不 exit；
  `--no-ui` 不弹不写。守卫：`plugin-ui-model` + 4 条 `--no-ui` 子进程用例。

## 判据

- 装载期不调 `start` 也能拿到 schema；只声明 `settings` 合法；坏声明只丢条目不打死装载。
- 随包只认清单、不扫目录；坏 index / 缺件 / sha 不符 preflight 弹错 + exit 2；开发构建不误报。
- `plugins.disabled` 稀疏禁用生效；`plugins.user_enabled` 命中才装载；未知 id warn + 忽略。
- 启动界面显示来源/状态/第 k/N 项；切换写盘并本次生效；写失败不改状态；`--no-ui` 文件字节不变。

## 未做 / 待复核

- **交互点击未自动化**：没有 `--ui-answer` 后门；mac / win 按 `docs/03-emulator/plugin-management.md` §8
  各手点一次（按钮顺序 / X 关闭 / 无父窗口焦点）。这是当前最大的人工验证缺口。
- win32 `/W4 /WX` 未验；发行包实机 QA（含 `resources/plugins/**`）未做。
- 插件很多时串行逐项（3 按钮放不下分页）；靠"第 k/N 项"+ 回绕。
- `plugin-runtime` 的 `plugin/config-host-pause` 在本机默认 QoS 下预存 flaky 红，与本单无关。
- `system` appdata 档 / 插件版本号 / 构建期 schema.json / 用户清单文件：不在本单。
