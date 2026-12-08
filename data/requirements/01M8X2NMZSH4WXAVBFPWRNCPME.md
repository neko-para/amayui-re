# 动态 GetProcAddress 的 7 个未登记名：补显式 shim（不再静默 127）

- id: REQ-01M8X2NMZSH4WXAVBFPWRNCPME
- type: req
- status: done
- parent: REQ-01M7JHSDWT13XEZJHEET2BDH1C
- verify: apps/emulator-lift/tests/user32_window.cpp#dyn-getprocaddress

## 一句话

把 7 个**动态 `GetProcAddress` 未登记**的名字补成显式 shim：`oleaut32!LoadTypeLib` / `LoadRegTypeLib`、
`user32!MessageBoxW` / `GetActiveWindow` / `GetLastActivePopup` / `GetUserObjectInformationW` /
`GetProcessWindowStation`。今天 `GetProcAddress` 返回 NULL + `ERROR_PROC_NOT_FOUND(127)`，调用方静默回落；
真机会成功。目标不是“假成功”，而是**显式语义**（能实现的最小实现 / 明确的失败码 + 日志）。

## 判据

- 每个名字在 `GetProcAddress` 下返回**非 NULL** 的 stub 地址（不再 127），且调用时行为有明确日志/返回值。
- 一个 pure 夹具（或 `kernel32!GetProcAddress` 的现有用例）逐个断言：`module` + `name` ⇒ 非 0；未登记名 ⇒ 0 + 127 不变。
- 负控：`dwmapi` 两名字仍返回 0（模块不在 `kLoadableModules`，XP 自洽）——不把它们误补进来。
- **改前红**：今天 `GetProcAddress` 对这 7 个名返回 0 / 127（`imports.md` §4 的 EA）。

## 实现

- `user32!MessageBoxW`：按 UTF-16 → CP932/UTF-8 转文本，复用 `MessageBoxA` 的 headless/模态语义（或最小：
  日志 + 返回 IDOK）；不新开窗口路径。
- `user32!GetActiveWindow` / `GetLastActivePopup`：本线只有主窗口 / 无 popup ⇒ 返回主窗口 HWND（或 0，按
  Win32 语义与现有窗口状态；写死并测）。
- `user32!GetProcessWindowStation` / `GetUserObjectInformationW`：headless 没有真 window station ⇒
  返回 0/NULL + `ERROR_INVALID_HANDLE` 或最小假句柄（**必须显式**，不再 127）；用于异常报告路径。
- `oleaut32!LoadTypeLib` / `LoadRegTypeLib`：本线不建 OLE 类型库 ⇒ 明确失败码
  （`TYPE_E_LIBNOTREGISTERED` / `E_FAIL`）+ 空输出 + 日志；⛔ 不返回假成功。
- `GetProcAddress` 的模块加载表 / 名字分派在 `kernel32_process.cpp` 或对应模块的 `GetProcAddress` 实现里；
  不手改 `data/lift/overrides.json`（由 `pnpm tools lift sync --write` 生成）。

## 依据

`docs/03-emulator/residual-api/imports.md` §4（31 站 / 25 个可解名；9 个 XP 缺席表有意；7 个静默回落）；
`docs/03-emulator/residual-api/report.md` §4。

## 未做

- `dwmapi` 两名字（模块不可装载）不补；`user32!GetTouchInputInfo` 等 7 个“XP 缺席表”名字不补。
- 不实现真正的 OLE 类型库加载 / window station 对象；只把“未登记 ⇒ 127”变成“显式失败/最小返回”。
