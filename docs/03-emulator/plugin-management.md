# 插件管理：随包 / 用户脚本 / 启停 / 启动配置界面

> 需求：`REQ-01M8S9QVY22RKC7A1XG9GBW7TZ`（C1a 声明式 schema · C1b 枚举与启停 · C2 启动配置界面）。
> 本文是**产品行为与落点**的现行口径；设置 schema 的协议细节仍以
> [`plugin-runtime.md`](plugin-runtime.md) §4.6 与 [`plugin-schema.md`](plugin-schema.md) 为准，
> 发行布局以 [`release-packaging.md`](release-packaging.md) 为准。

## 0. 一句话

插件有两个来源：**随发行包携带、由清单审计的「随包」插件**，和**用户放进发行目录的「用户脚本」**。
启动配置界面把两者列出来，显示来源与启用状态，允许逐项开关；开关写回 `amayui.json`，**本次启动即生效**。
命令行 `--plugin` 仍是显式装载面，不受界面开关影响。

## 1. 来源与默认值

| 来源 | 位置 | 发现方式 | 默认 | 信任边界 |
|---|---|---|---|---|
| 随包 | `<distRoot>/resources/plugins/` | `resources/plugins/index.json` 显式清单 | **启用** | 清单是唯一枚举面；⛔ 不扫目录 |
| 用户 | `<distRoot>/plugins/` | 非递归列 `*.ts` / `*.js` / `*.mts`（只列名，不执行） | **禁用** | 用户显式启用后才装载；文件必须满足 id 形状 |
| CLI 显式 | `--plugin <id|path>` | 现有解析器 | 总是装载 | 现有语义不变；显式项优先 |

- 随包插件在清单之外的 `resources/plugins/` 文件**不会**被装载；用户脚本在 `plugins.user_enabled`
  命中之前**不会**被求值（顶层代码也不执行）。
- 用户脚本目录不存在是正常状态（没放脚本），不报错。
- 用户脚本可以自行声明 `registerPlugin({ settings })`，不需要 import 内置 `settings.ts`；
  读值走 `ctx.config`（helper 不是协议的一部分）。

## 2. `amayui.json` 的 `plugins`

```json
"plugins": {
  "disabled": ["field-point-visible"],
  "user_enabled": ["my-plugin"]
}
```

- `disabled`：随包插件的**稀疏禁用表**；缺键 / 空数组 = 全启用。新增随包插件在旧配置下自动启用。
- `user_enabled`：用户脚本的**显式启用表**；缺键 / 空数组 = 全禁用。
- 严格 schema：`plugins` 必须是对象，只允许这两个子键；值必须是字符串数组；元素形状
  `^[A-Za-z0-9._-]{1,64}$`；坏形状 ⇒ `AppError` 点名 `plugins.<子键>`。重复元素去重。
- 未知 id（清单 / 用户目录里没有）⇒ 一行 warn + 忽略（降级发行 / 文件被删 / 前向兼容）。
- 空表**不写**键；写回走"同目录临时文件 + rename"的原子路径（实现见 `app_config.cpp`）。
- 降级到不支持 `plugins` 键的旧二进制时，旧版严格 schema 会硬错；换回旧版前删掉该键
  （发行说明里已提示）。

## 3. 随包清单与打包

清单形状（`resources/plugins/index.json`，由打包器生成，⛔ 不手改）：

```json
{ "schema": 1, "plugins": [
  { "id": "field-point-visible", "name": "FIELD points",
    "entry": "resources/plugins/field-point-visible.ts", "sha256": "<64 hex>" }
] }
```

- `id` 形如 `^[A-Za-z0-9_-]{1,64}$`、全局唯一、不等于保留 id `hud`、且等于 entry 的文件 stem。
- `entry` 相对 distRoot，必须在 `resources/plugins/` 下；sha256 只核**入口字节**；
  模块图（`settings.ts` / `lib/**`）的完整性由 `resources/manifest.json` 覆盖。
- 仓库侧的发行 allowlist 是 `release/plugins.json`（当前只列 `field-point-visible`）；
  打包器把入口、`scripts/plugins/settings.ts`、`scripts/plugins/lib/**` 复制到
  `resources/plugins/**`，并生成 index + manifest 条目。allowlist 缺件 / 坏 id / 越界 entry
  ⇒ 打包失败（exit 1），一个文件都不落。
- 开发构建（`out/` 下既没有 index 也没有 `resources/manifest.json`）⇒ 不自动装载随包插件；
  用户脚本仍按 `plugins/` 目录工作。

## 4. 运行期装配

- GUI target：`aot_app` 在 **preflight 之前**读清单 / 解析 / 核 sha（`loadPluginCatalog`），
  同时列用户目录；preflight 里配置界面只渲染 / 切换；preflight 之后按**最终**两张表
  `collectPluginPaths`，把随包启用项 + 用户启用项追加到 `plugin_paths`（CLI 显式项排最前）。
- CLI target：**不读清单、不扫用户目录**；行为与加插件管理之前一致，只用 `--plugin`。
- 内置 `settings` module 的查找顺序：显式 `resources/plugins` → 旧 `<exeDir>/scripts/plugins`
  → 开发回退 `LIFT_PLUGIN_DIR`；发行包在玩家机上只靠第一条。
- 清单 / 缺件 / sha 的错误在 preflight 里报（GUI 错误窗口；`--no-ui` 只 stderr），然后 exit 2；
  `manifest.json` 在场而 index 缺失 / 坏 = 包不完整，⛔ 不静默降级。

## 5. 启动配置界面（C2）

**一个 SDL 窗口 + 两个 tab**（Dear ImGui；⛔ 不再用摘要 / 设置 / 插件管理一串原生消息框）：

```text
AmayuiCN
├─ [启动] 游戏目录 / AppData / 插件计数
│          [开始游戏] [退出]
└─ [设置] 游戏目录（显示 + [修改…] → 系统目录选择器）
           AppData（只读）
           插件列表（随包 / 用户分组 + 启用复选框）
```

- 「启动」tab 只读展示生效值；`game_dir` 无效时「开始游戏」禁用，并给「选择游戏目录…」。
- 「设置」tab 的插件列表：每个插件一行复选框；切换**立即**原子写 `amayui.json`，成功才前进内存态；
  写失败只在窗口内 banner 报错，**不退出窗口**、不显示未保存的状态。
- **跨来源同 id = 两个对象**：随包项与用户脚本同 stem 时**各列一条、各自启停**（表分别是 `plugins.disabled` /
  `plugins.user_enabled`）；**同来源内**同 id 只留第一条。理由：`collectPluginPaths` / `scanUserPlugins` 按来源
  独立匹配 ⇒ 合并显示会让脚本"装载却看不见、关不掉"。
- 界面只负责**启停**；逐项设置值仍在游戏内 HUD 设置页（`settings.schema`）。
- 「修改游戏目录」：系统目录选择器返回有效目录 ⇒ 更新窗口里的值（启动时写回）；取消 / 无效目录 ⇒
  **留在同一窗口**显示原因。只有**启动前那次**（还没有有效 `game_dir`）取消才 `exit 2`。
- **关闭窗口 /「退出」** = 取消启动、`exit 2`，不写 `amayui.json`；**「开始游戏」** = 写回配置（成功才继续）。
- 致命错误（配置坏 / AppData 建不了 / 插件清单坏 / mac 包不完整）⇒ 一个**只读错误窗口**（正文 +「退出」）；
  ⛔ 不再按层弹 message box。
- `--no-ui`：不建窗口、不等待输入、不写；配置里的启停仍参与本次自动装载。
- 字体：config `font.face` > `<distRoot>/fonts/Amayui-CN_cnjp.ttf` > 开发构建的仓库主字体 > ImGui 内置字体
  （缺中文时窗口内黄色提示）。

## 6. 失败面

| 失败 | 行为 |
|---|---|
| index 语法 / schema / id / entry 形状错 | preflight 错误窗口（`--no-ui` stderr）+ exit 2 |
| index 缺件 / 不是常规文件 / sha 不符 | 同上；错误点名文件 + 期望/实际前缀 |
| `resources/plugins/index.json` 缺失但 manifest 在场 | 包不完整 ⇒ 同上 |
| 用户目录不可读 / 是文件 | 当空目录；不 exit；一行 warn（点名路径 + 原因；目录不存在仍静默） |
| 用户脚本名非法（中文 / 超长 / 正则外） | 不进列表；不做成"启用后写出坏配置"的项 |
| 写 `amayui.json` 失败（只读介质等） | 窗口内 banner + 状态不前进 + 继续；`--no-ui` 不写 |
| `--plugin` 指向被禁用的随包项 | 显式项仍装载（CLI 语义优先） |

## 7. 守卫（改这些地方时跑）

- `ctest --test-dir apps/emulator-lift/out -R '^plugin-index$'`：清单解析 / 越界 / 缺件 / sha /
  稀疏禁用 / 用户目录非递归 / 开发构建 + 用户脚本。
- `ctest --test-dir apps/emulator-lift/out -R '^gui-config-preflight$'`：`plugin-ui-model`（纯模型）、
  `plugins` 配置往返 / 严格 schema、坏清单 / 缺件 / 开发构建 / `--no-ui` 不写。
- `node --test tools/test/package.test.mjs`：`resources/plugins/**` 与 index 进 products/manifest；
  allowlist 缺件 ⇒ exit 1。
- 变异代表：`node tools/mutate-check.mjs --match 'plugin-index'`（把禁用决策改坏 ⇒ `plugin-index` 红）。
- 交互点击没有 CTest 注入点。`app_plugin.h` / `ui/config_window.h` 的纯模型证明启停 / 写回决策；
  `lift-gui-config` **不编 `config_window.cpp`**（ImGui / SDL 窗口）⇒ 真窗口点击仍只能按 §8 手点。

## 8. 手工 QA 配方（临时 distRoot）

```bash
# 先由 CMake 产出 install tree（mac 是未签名的 AmayuiCN.app；package 最终签名）
cmake --build apps/emulator-lift/out --target emulator-lift-gui-stage
ROOT=$(mktemp -d /tmp/amayui-plugin-qa.XXXXXX)
mkdir -p "$ROOT/resources/plugins" "$ROOT/plugins" "$ROOT/game" "$ROOT/fonts"
# 入口 + settings.ts + lib/**：从打包产物或 scripts/plugins 复制；index 的 sha 按入口字节算
# 造一个最小 amayui.json（game_dir/exe/appdata）与 plugins/index.json
printf 'export {};\n' > "$ROOT/plugins/my-plugin.js"
# mac（win 则用 out/gui-stage/AGE-CN.exe + 同目录 DLL）
cp -R apps/emulator-lift/out/gui-stage/AmayuiCN.app "$ROOT/"
cd "$ROOT" && ./AmayuiCN.app/Contents/MacOS/AGE-CN --game-dir "$ROOT/game"
```

- 窗口应显示「启动」「设置」两个 tab；「启动」里计数为"随包 1 项（启用 1）· 用户 1 项（启用 0）"。
- 切到「设置」：随包项取消勾选 ⇒ `amayui.json` 出现 `plugins.disabled`，窗口内出现"已保存…本次启动即生效"；
  用户项勾选 ⇒ `plugins.user_enabled` 出现该 stem。
- 把 `$ROOT` 置只读再切换 ⇒ 窗口内红色 banner、状态不变、窗口不退出；`--no-ui` 不写。
- 本机无 GPU / `SDL_VIDEODRIVER=dummy` 时，配置窗口之后的 GPU bring-up 会失败；这不影响窗口 QA。

## 9. 未做 / 待复核

- **交互点击 QA：用户 2026-12-04 裁决暂不做真机界面点击自动化**；没有 `--ui-answer` 后门，
  按钮点击 / X 关闭 / 长正文换行 / 无父窗口焦点仍只能按 §8 手点。
- **win32 `/W4 /WX`（2026-12-04 已验）**：`windows-x64` 预设（clang-cl，RelWithDebInfo）下
  `/W4 /WX /permissive-` 真的在编译行上（`ninja -C apps/emulator-lift/out -t commands <obj>` 可逐条查），
  `cmake --build --preset windows-x64` 构建 0 warning。
- **发行包实机 QA**：用打包产物（含 `resources/plugins/**`）跑一次"启用随包插件"，确认内置
  `settings` 查找与 manifest 校验在玩家布局下成立。
- **已知偏离 ①（写回无 fsync）**：`amayui.json` 写回只有 `fflush` + 同目录临时文件 `rename`，
  **没有 fsync** ⇒ 断电窗口里 rename 可能先落盘、内容未落盘，留下 **0 字节 `amayui.json`**；
  载入对空文件是硬错、**无自愈**（win32 的 `MoveFileExW(MOVEFILE_WRITE_THROUGH)` 只覆盖 rename 一步）。
- **已知偏离 ②（用户目录不可读 / 不是目录）**：语义是**当空目录**、不 exit；warn 只到 stderr
  （`emulator-lift-gui: [plugin] …`，点名路径 + 原因），窗口正文不体现 —— 玩家看到的仍只是"没有插件"；
  `plugins/` 本身是文件时，无插件框还显示"（不存在）"。
- 逐项设置表单 / schema 摘要**不在**启动窗口（按设计只做启停）；设置值仍在游戏内 HUD 设置页。
- 插件很多时在「设置」tab 内滚动列表；不再有"插件 k/N"分页。
- 已知既有 flake：`plugin-runtime` 的 `plugin/config-host-pause` 在本机默认 QoS 下会因
  `host_pause_ns < 500µs` 红（与本链无关，HEAD 也红）；换机器/后台 QoS 可复现差异。
- 用户脚本的 settings schema 只在它被启用并装载后写入 `settings.schema`；禁用时旧域保留是既有行为。

## 10. 文件地图

| 面 | 文件 |
|---|---|
| 配置字段 / 严格 JSON | `apps/emulator-lift/src/aot/app_config.h`、`app_config_json.cpp` |
| 清单解析 / 路径 / sha / 用户扫描 | `apps/emulator-lift/src/plugin/plugin_index.h`、`plugin_index.cpp` |
| 内置 settings 根 / 装载 | `apps/emulator-lift/src/plugin/plugin_host.h`、`plugin_host.cpp` |
| preflight 装配 / 自动装载 | `apps/emulator-lift/src/aot/aot_app.h`、`aot_app.cpp` |
| 插件模型（启停 / 计数 / 去重） | `apps/emulator-lift/src/aot/app_plugin.h` |
| 窗口纯模型（tab / 写回决策） | `apps/emulator-lift/src/ui/config_window.h` |
| 启动配置窗口（ImGui + SDL） | `apps/emulator-lift/src/ui/config_window.cpp` |
| preflight 钩子 / 写盘 | `apps/emulator-lift/src/ui/config_ui.cpp` |
| 发行 allowlist / 打包 | `release/plugins.json`、`tools/lib/package.mjs`、`tools/package.mjs` |
| 守卫 | `apps/emulator-lift/tests/plugin_index.cpp`、`tests/gui_config.cpp`、`tools/test/package.test.mjs` |
