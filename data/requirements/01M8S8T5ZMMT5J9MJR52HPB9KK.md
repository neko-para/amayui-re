# 发行阻塞 · 主字体路径是编译期绝对路径（LIFT_HOST_FONT_PATH）⇒ 分发后 UI 文本栅格化全失败

- id: REQ-01M8S8T5ZMMT5J9MJR52HPB9KK
- type: req
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/gui_config.cpp#explicit-font-missing
- tags: [emulator-lift, release, font]

## 一句话

主字体（宿主 Amayui CN）的路径是**编译期绝对路径**：`CMakeLists.txt:984-986` 把
`LIFT_HOST_FONT_PATH = <repo>/corpus/assets/fonts/Amayui-CN_cnjp.ttf` 注入二进制，运行期**没有**任何覆盖主 face 的开关
（`--std-font` 只写 guest 的 `cfg.std_path`，与栅格化用的主 face 不是同一个）。
⇒ 分发包换到玩家机器后该路径必然不存在 ⇒ `raster.cpp:129/139` 报「宿主字体不可用（LIFT_HOST_FONT_PATH）⇒ 无法栅格化 UI 文本」，
**游戏能跑起来，但一个字都看不见**（只有一条 stderr warn）。

## 复现（win32，2026-12-02）

- 证据：`apps/emulator-lift/CMakeLists.txt:984-986`（`LIFT_HOST_FONT_PATH`）· `:1409`（粗体按 `-Bold.ttf` 规则派生）·
  `apps/emulator-lift/src/ui/raster.cpp:129/139`（错误串）· `apps/emulator-lift/src/aot/aot_main.cpp:259-275`（`defaultStdFontPath` 是**另一条链**）。
- 判据：把 exe 拷到别的目录（或改 `LIFT_HOST_FONT_PATH` 指向不存在的文件）⇒ UI 文本全空、无退出码。

## 修法（2026-12-03 已实施）

- 落点：`src/aot/app_paths.h::resolveHostFontFace` + `src/aot/aot_app.cpp`（GPU bring-up 之前校验）；顺序 `--font-face`（绝对）> config `font.face`（相对 distRoot）> `<distRoot>/fonts/Amayui-CN_cnjp.ttf` > `LIFT_HOST_FONT_PATH`；显式给了但不在 / 全都不在 ⇒ exit 2（列出试过的路径）。`bold_path.clear()` 让 `-Bold.ttf` 重新派生。守卫：`gui-config-preflight` 的 `explicit-font-missing`。

1. 新增运行期指定：配置键 `font.face`（见 `docs/03-emulator/release-packaging.md` §4）+ 可选 CLI 覆盖；缺省按 **exe 相对路径** `fonts/Amayui-CN_cnjp.ttf`（粗体同规则派生）。
2. `LIFT_HOST_FONT_PATH` 保留为**开发构建的编译期缺省**（⛔ 不要删，`SCOPE.md` 的平台偏差表与多条 assets 用例按它判定"在场/缺件"）。
3. 找不到主字体 ⇒ **exit 2 + 指出试过哪些路径**（⛔ 不要只 warn；分发版静默无字是最坏的失败面）。
4. 与 `tests/gdi_font.cpp` 之类按 `if(EXISTS "${LIFT_HOST_FONT_PATH}")` 分档的用例共存：改的是**运行期查找顺序**，不是它们的在场判据。

## 判据

- 缺字体 ⇒ exit 2（不是 warn）；给了 `font.face` / CLI ⇒ 用它；都不给 ⇒ exe 相对 `fonts/`。
- 🚧 守卫待定：本单还没有 CTest；落地时要能在"临时把主字体路径指向不存在"时红（⛔ 不写"当前字体有几个"这类会过期的断言）。
