# `release/amayui.json` —— 随包分发的本地配置模板

> 这是**产品文本**（会随发行包逐字节复制成分发根下的 `amayui.json`），不是仓库的内部数据。
> 字段语义写在 JSON 自身的 `_readme` 里；打包侧**镜像运行期严格载入器**校验键表与值域
> （`schema` / `game_dir` / `exe` / `bundle_dir` / `appdata` / `present` / `audio` / `font` / `plugins`，
> `_` 前缀忽略；`schema=1`、`appdata.mode=custom`、未知键 / 未知值 ⇒ 红），并要求 `exe` / `font.face`
> 指向包内真实文件。
> 具体规则见 `pnpm tools package describe`。

## 插件开关（`plugins`）

`plugins` 只放两个字符串数组，元素形状 `^[A-Za-z0-9._-]{1,64}$`；**只写非空表**（空表不写键）：

| 键 | 缺省 | 语义 |
|---|---|---|
| `plugins.disabled` | 空 = 全启用 | **随包**插件的稀疏禁用表（清单 = `resources/plugins/index.json`）。新增随包插件在旧配置下自动启用。 |
| `plugins.user_enabled` | 空 = 全禁用 | **用户**脚本（`<本文件目录>/plugins/*.ts|js|mts`，非递归）的显式启用表；只有命中的才装载。 |

- 只影响 **GUI target 的自动装载**；CLI target（`--plugin`）不读这两个表（显式项总是装载）。
- **GUI 启动界面可开关**：一个窗口的「设置」tab 里列插件，勾选切换并立即写回本文件；**本次启动即生效**
  （设置项本身仍在游戏内 HUD 设置页）。`--no-ui` 不建窗口、不写，但配置里的启停仍影响本次自动装载。
- **用户脚本放 `<本文件目录>/plugins/`**（`.ts` / `.js` / `.mts`，非递归），**默认禁用**；只有
  `plugins.user_enabled` 命中的才装载，未启用时⛔ 不执行顶层代码。
- 随包插件⛔ 不扫目录（清单是唯一枚举面）；用户脚本未启用⛔ 不执行。
- 未知 id（清单里没有 / 用户目录里没有）⇒ 一行 warn + 忽略；坏形状 ⇒ 载入硬错并点名 `plugins.<子键>`。

## 怎么查

- 看模板：`release/amayui.json`（严格 JSON，UTF-8；`_` 前缀键会被载入器忽略）。
- 看打包侧对它的校验与包形状：`pnpm tools package describe`。
- 看某一版包里实际复制出的那份：`dist/release/<版本>/<平台>/<分发根>/amayui.json`（生成物，不入库）。

## 怎么改

- 改字段：直接编辑 `release/amayui.json`（保持严格 JSON，不加注释；说明写进 `_readme`）。
- 改完重新打包：`pnpm tools package build --platform <平台> --write`。
- ⛔ 不要在发行包解压出来的 `amayui.json` 上手改后当作新模板；玩家侧的修改只属于玩家自己的目录。
