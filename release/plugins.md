# `release/plugins.json` —— 随包插件 allowlist

> 这是**打包输入**（人不手改运行期清单）：`tools/lib/package.mjs` 读它、逐条校验，把入口 +
> 共享 `settings.ts` + `lib/**` 复制成 `resources/plugins/**`，并生成
> `resources/plugins/index.json`（`sha256` = 入口字节）。生成物⛔ 不手改。
> 字段语义以 `node tools/package.mjs --describe` / `--plan` 为准（本文件不复述 schema）。

## 怎么查

- 看 allowlist：`release/plugins.json`（严格 JSON；`schema` 必须是 1）。
- 看打包器怎么校验它、包内落点与生成的 index：`node tools/package.mjs --describe`。
- 看某一版计划的插件条数与每条 sha：`node tools/package.mjs --plan --platform <平台> --json`。
- 看运行期怎么读 index / 用户目录 / 启停：`docs/03-emulator/plugin-runtime.md` §4.18。

## 怎么改

- 加 / 删随包插件：编辑 `release/plugins.json` 的 `plugins[]`（`id` / 可选 `name` /
  `entry`，`entry` 相对 `apps/emulator-lift/`），然后 `node tools/package.mjs --plan --platform <平台>`。
- ⛔ 不要手改 `resources/plugins/index.json`：它是打包产物；改源 allowlist 后重新打包。
- 运行期的启停（玩家侧）写 `amayui.json` 的 `plugins.disabled` / `plugins.user_enabled`，
  不写本文件；说明见 `release/amayui.md`。
