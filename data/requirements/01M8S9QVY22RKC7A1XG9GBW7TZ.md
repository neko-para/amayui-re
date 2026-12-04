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

## 已裁决（2026-12-02 / 2026-12-03 / 2026-12-04）

- **schema 声明式化**：`registerPlugin({ name, start?, render?, settings? })` —— schema 在 module 顶层声明，
  宿主在装载期（`initFromFiles`，**不调 `start`**）就拿到。
- ⛔ **不做"特殊启动插件跑 describe"**：`start` 里 `registerSettings` 与 `ctx.at` 是交错的，
  唯一的结构化保证 = **schema 不在 `start` 里**。
- **两个来源**：随包 = `resources/plugins/index.json` 显式清单（默认启用，⛔ 不扫目录）；
  用户 = `<distRoot>/plugins/*.ts|js|mts` 非递归列名（默认禁用，启用后才装载）；CLI `--plugin` 总是显式装载。
- **启动窗口只做启停**，不画逐项设置表单；设置值仍由 `settings.schema` → 游戏内 HUD 设置页。
- 配置状态在 `amayui.json` 的 `plugins.disabled`（随包稀疏禁用）/ `plugins.user_enabled`（用户显式启用）；
  严格 schema，未知 id warn + 忽略。
- **跨来源同 id = 两个对象**（2026-12-04）：随包项与用户脚本同 stem 时**各列一条、各自启停**；
  同来源内同 id 只留第一条（合并显示会让脚本"装载却看不见、关不掉"）。
- **界面形状（2026-12-04 v2）**：一个 SDL 窗口 + 「启动」「设置」两个 tab；插件开关在设置页的列表里，
  ⛔ 不再逐项弹 message box。「修改游戏目录」仍走系统目录选择器；致命错误用只读错误窗口。
- **交互点击 QA 暂不做**（用户 2026-12-04 裁决）：不自动化真机界面点击；doc §8 的手点配方保留。

## 进度

- ✅ **C1a（2026-12-03）**：`registerPlugin({settings})` 合同 + 宿主装载期归一/写 `settings.schema`
  + `registerSettings` / `buildSchema` 从 JS 删除 + `field-point-visible` 迁移 + 文档/类型同步。
  守卫：`plugin-runtime` 的 `plugin/settings-only` / `settings-not-object` / `settings-without-start` /
  `settings-normalize` / `settings-schema-owner-rewrite` / `settings-no-appdata`。
- ✅ **C1b（2026-12-03）**：`release/plugins.json` allowlist → `resources/plugins/index.json` + 打包；
  纯解析/核 sha/稀疏禁用/用户目录扫描；GUI 自动装载、CLI 不变；`plugins` 配置严格 schema。
  守卫：`plugin-index`、`gui-config-preflight` 的 plugins 往返 / 严格 schema、`package.test.mjs`。
- ✅ **C2（2026-12-03，2026-12-04 改为单窗口多 tab）**：一个 SDL 窗口 +「启动」「设置」两个 tab；
  「启动」显示目录 / AppData / 插件计数 + [开始游戏] [退出]；「设置」显示目录 / AppData / 插件复选框列表。
  切换复选框**立即**原子写 `amayui.json`，成功才前进内存态，失败只在窗口内 banner；关闭窗口 = exit 2；
  `--no-ui` 不建窗口、不写。守卫：`plugin-ui-model` / `writeback-decision` / `window-model-initial` +
  4 条 `--no-ui` 子进程用例。
- ✅ **C2 独立复审与修复（2026-12-04 · win32 · 非实现者复审）**：阻塞 0；落地 4 条该修 ——
  ① 设置里「修改游戏目录」取消 / 选到无效目录 ⇒ **留在窗口**（不 exit、不设致命 `err`；启动前那次仍 exit 2）；
  ② 跨来源同 id 不再合并；③ 用户脚本目录「存在但不是目录 / 打不开」补一行 warn（目录不存在仍静默）；
  ④ **win32 夹具缺口**：`gui-config-preflight` 的子进程把 exe 单独复制到 temp ⇒ 缺宿主 DLL（`0xC0000135`，23 条红）⇒ 复制 DLL。
  计数：`gui-config-preflight` 211/0 · `plugin-index` 156/0 · `plugin-runtime` 1554/0 · `plugin-field-switch` 53/0。

## 判据

- 装载期不调 `start` 也能拿到 schema；只声明 `settings` 合法；坏声明只丢条目不打死装载。
- 随包只认清单、不扫目录；坏 index / 缺件 / sha 不符 preflight 错误窗口 + exit 2；开发构建不误报。
- `plugins.disabled` 稀疏禁用生效；`plugins.user_enabled` 命中才装载；未知 id warn + 忽略。
- 启动窗口显示来源 / 状态；复选框切换写盘并本次生效；写失败不改状态；`--no-ui` 文件字节不变。
- 跨来源同 stem ⇒ 两行、各由自己的表控制；用户目录不可读 ⇒ 当空目录 + 一行 warn + 不 exit。
- 窗口在 guest init 之前销毁；关闭窗口 = 取消启动（exit 2）。

## 未做 / 待复核

- **win32 构建口径已验（2026-12-04）**：`windows-x64` 预设下 `/W4 /WX /permissive-` 真在编译行上，构建 0 warning。
- **`config_window.cpp` 不在 pure 测试里** ⇒ 真窗口点击 / 关闭 / 长正文换行没有自动化守卫：
  `REQ-01M8YJGF98XBZZRRRK1N4RJG39`；纯模型（`config_window.h`）已进 `gui-config-preflight`。
- **发行包实机 QA**：由父单 `REQ-01M8S8DVJKQJ788FXRYWHKJY2S` 子树负责。
- 插件很多时在「设置」tab 内滚动列表；不再有"插件 k/N"分页。
- `plugin-runtime` 的 `plugin/config-host-pause` 在本机默认 QoS 下偶发红（既有 flake；win32 实测 1554/0，不据此改判据）。
- 写回只有 `fflush` + 同目录 `rename`、无 fsync（断电窗口可留 0 字节配置）—— 见 doc §9 已知偏离。
- `system` appdata 档 / 插件版本号 / 构建期 schema.json / 用户清单文件：不在本单。
