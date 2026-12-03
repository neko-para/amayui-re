# `release/amayui.json` —— 随包分发的本地配置模板

> 这是**产品文本**（会随发行包逐字节复制成分发根下的 `amayui.json`），不是仓库的内部数据。
> 字段语义写在 JSON 自身的 `_readme` 里；打包侧**镜像运行期严格载入器**校验键表与值域
> （`schema` / `game_dir` / `exe` / `bundle_dir` / `appdata` / `present` / `audio` / `font`，`_` 前缀忽略；
> `schema=1`、`appdata.mode=custom`、未知键 / 未知值 ⇒ 红），并要求 `exe` / `font.face` 指向包内真实文件。
> 具体规则见 `pnpm tools package describe`。

## 怎么查

- 看模板：`release/amayui.json`（严格 JSON，UTF-8；`_` 前缀键会被载入器忽略）。
- 看打包侧对它的校验与包形状：`pnpm tools package describe`。
- 看某一版包里实际复制出的那份：`dist/release/<版本>/<平台>/<分发根>/amayui.json`（生成物，不入库）。

## 怎么改

- 改字段：直接编辑 `release/amayui.json`（保持严格 JSON，不加注释；说明写进 `_readme`）。
- 改完重新打包：`pnpm tools package build --platform <平台> --write`。
- ⛔ 不要在发行包解压出来的 `amayui.json` 上手改后当作新模板；玩家侧的修改只属于玩家自己的目录。
