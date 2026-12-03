# config_ui.cpp 进 pure 测试：对话框 id→行为映射与 F1 调用点回归

- id: REQ-01M8YJGF98XBZZRRRK1N4RJG39
- type: req
- status: open
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- tags: [emulator-lift, plugin, test]

## 一句话

`lift-gui-config`（`tests/gui_config.cpp`）只链 `emulator-lift-app-config`，**不编** `src/ui/config_ui.cpp`
⇒ 对话框/点击路径的「按钮 id → 行为」映射**零断言**；F1（子层取消回设置菜单）那次修复的**调用点**回归，
目前只能靠人读代码。本单把 `config_ui` 的可判模型接进 pure 测试（不引入 SDL 到 pure 档）。

## 现状

- `src/ui/config_ui.cpp` 直接用 `SDL_ShowMessageBox`，整个 TU 依赖 SDL3。
- `src/aot/app_plugin.h` 的模型（对话框 spec / 回绕 / 启停表 / `settingsDirStep`）已有 pure 断言；
  但"preflight 里怎么用这些 spec"（流程分支、写失败不前进、`--no-ui` 不写）只有 UI 侧代码。
- 既有 doc 已收窄措辞：纯 spec 只证明"按钮 spec 的模型行为"，对话框与点击路径无断言
  （`repo:docs/03-emulator/plugin-management.md` §7）。

## 判据

- `config_ui.cpp` 的对话框驱动有一个可注入 seam（假 `showAppDialog` / 或把"决策"与"弹框"拆开），
  能被 `lift-gui-config` 编进来且**不需要 SDL**（fake seam 或独立头）。
- 至少覆盖：① 设置菜单取消 / 无效目录 ⇒ 回设置菜单（不 exit、不设 err）；② 写失败 ⇒ 状态不前进、不 exit；
  ③ `--no-ui` ⇒ 不弹不写（文件字节不变）。
- 新用例在**改动前**能红（给反证读数）。

## 未做

- 不做真机点击自动化（用户 2026-12-04 裁决：暂不做界面点击）。
- 不把 SDL 拖进 pure 档；不新增 CTest 名以外的门禁仪式（`AGENTS.md` §18）。
