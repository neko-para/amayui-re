# 入口二进制的配置界面：通用原生组件库选型评估（2026-12-02）

> 只读评估，不构建、不加依赖。每格 = 结论 + 依据（`文件:行` / 端口清单 / 上游条款）；无出处的数字标「估」并进 §5。
> 上游：`docs/03-emulator/release-packaging.md`（§1 依赖清单 · §3 mac · §4 配置与设置界面）；
> 同批评估 `docs/03-emulator/settings-model.md` §⑤-3 明确「原生组件库选型是另一个 agent 的活」= 本单。

## 0. 判决（先给结论）

1. **v1 不引通用组件库。** 真实设置面 = **7 个可见项**（`game_dir`/`exe`/`bundle_dir`/`font` 四条路径 + `appdata`/`present`/`audio` 三个枚举，`release-packaging.md:97-106`），
   而 4 个选择器**已经在链接的 SDL3 里**（`SDL_dialog.h:166` 开文件 / `:260` 开目录），表单自绘量级 **400–700 行**（与 `settings-model.md` §③ 的 500–700 同量级）。
2. **推荐 ①（SDL3 自绘表单 + 系统对话框）；次选 ②（SDL3 + Dear ImGui）** —— ②是跨过 §3 门槛后唯一「0 新 DLL + MIT + 静态」的升级路径。
3. **wxWidgets（③）= 用户预期的那一档，但在 7 键规模上代价与收益不成比例**：+7 个 vcpkg 端口、≥3（很可能 10+）个新 DLL、LGPL+exception 条款、
   `clang-cl /W4 /WX` 未实测（§1.1/§1.2）。它该在「必须原生控件 / 必须 a11y」变成**硬需求**时才上。
4. **对 §4 要改的不是「改成引库」**，而是把「内嵌 SDL 对话框」细化成三段：载入校验 → 自绘模态小窗 → 引库判据（§4 给了替换文本）。

## 1. 对比矩阵（候选 × 6 维）

### 1.1 依赖与构建成本（新增端口数 / 三平台 / 静态 vs 动态）

| 候选 | 结论 + 依据 |
|---|---|
| ① SDL3 自绘 | **+0 端口**。只用已链的 `SDL3.lib` + `freetype.lib`（`out/build.ninja` 的 `LINK_LIBRARIES`，两者都已在）；win/mac 同一份代码、无 `#ifdef`（`SDL_dialog.h` 两平台各有原生后端：`SDL_windowsdialog.c` / `SDL_cocoadialog.m`）。`/W4 /WX` 只作用于自写 TU ⇒ 可控 |
| ② SDL3+ImGui | **+1 端口**（`ports/imgui` 1.93.0，**`ONLY_STATIC_LIBRARY`**，`portfile.cmake:1` ⇒ 0 DLL）；特征 `sdl3-renderer-binding` 已声明依赖 sdl3（`ports/imgui/vcpkg.json`）⇒ 复用现有 SDL 渲染器。构建秒级。⚠ ImGui 头在 `/W4 /WX` 下的实测 = 待核 |
| ③ wxWidgets | **+7 端口**：`ports/wxwidgets/vcpkg.json` 的依赖减去已有（libpng/zlib）= expat · libjpeg-turbo · libwebp · nanosvg · opengl（win 上是系统 opengl32 的桩）· pcre2 · tiff。**x64-windows = 动态三联**（`CMakePresets.json` 的 `VCPKG_TARGET_TRIPLET`）⇒ wx 出 DLL；要静态得换 `x64-windows-static`＝**现有 76 个包全部重建**（`apps/vcpkg/packages/` 计数）。wx 自身构建是分钟级 ×3 平台 |
| ④ FLTK | port 存在（1.3.11），**强制 `ONLY_STATIC_LIBRARY`**（`ports/fltk/portfile.cmake:2`）= 本体 0 DLL；但依赖声明里 `fontconfig` 覆盖 `!osx`（含 Windows），本三联下 fontconfig 仍是 DLL ⇒ 至少 +`fontconfig.dll`/`expat.dll`（是否真链接 = 待核）。⚠ **1.3.11 无 HiDPI**（HiDPI 自 1.4 起，见 §5-2） |
| ⑤ Slint | **不在 ports**（`apps/vcpkg/ports/slint` 不存在）⇒ 自写端口 + **Rust 工具链**，与「单一工具链 / 零构建步骤」直接冲突 |
| ⑥ GTK3 | port 存在（3.24.52），直连依赖已 8 个（atk/cairo/gdk-pixbuf/gettext-libintl/glib/libepoxy/pango + host 工具），传递后 ≥20 端口（估）；win 上构建慢、DLL 极多 |
| ⑦ Nuklear / NANOVG | nuklear 4.13.3 是头文件库（port 存在）；**nanovg 是矢量光栅器不是控件库**（`ports/nanovg/vcpkg.json` 描述 "vector graphics rendering"）⇒ 它属于「自绘底座」，而我们已有 `SDL_Renderer`+freetype，零增量 |
| ⑧ 分平台原生 | **+0 端口**，链接行已有 `user32/gdi32/comdlg32/ole32/shell32/uuid/advapi32`（`out/build.ninja`），只差 `comctl32`（TaskDialog/属性页）。⚠ mac 侧要 AppKit：`src/` 下 **0 个 `.mm`**、`CMakeLists.txt` 无 `OBJC` 段 ⇒ 要新开 ObjC++ 编译单元 |
| ⑨ libui(-ng) | ports 里只有 **andlabs libui 2018-11-03**（`ports/libui/vcpkg.json`，停更 8 年），`libui-ng` 不在 ports ⇒ 停更 + 自写端口 |

### 1.2 分发成本（新 DLL/dylib、体积、@rpath、License 静态/再分发条款）

| 候选 | 结论 + 依据 |
|---|---|
| ① | **0 新 DLL**（`SDL3.dll` 2,497,536 B 已在 8 个里）。mac 无新 dylib ⇒ §3 的 `@executable_path` 改写清单不变。License：SDL=zlib、freetype=FTL/GPLv2 双许（都可闭源再分发） |
| ② | **0 新 DLL**；增量只在 exe（估 +1–2 MB，待核）。License **MIT**（`ports/imgui/vcpkg.json`）⇒ 只需保留版权声明 |
| ③ | **≥3 个新 DLL**（wxbase / wxmsw_core / wxmsw_gl，portfile 开了 `wxUSE_GLCANVAS=ON`），若按组件库默认拆包（portfile 全文**没有** `wxBUILD_MONOLITHIC`）则 **10+**；再加 expat/jpeg/webp/tiff/pcre2 各 1 ⇒ **约 15 个、15–25 MB（估，待核）**。当前基线：8 个 DLL 合计 4,336,640 B ⇒ 分发体积约 ×4。mac：每个 dylib 都要 `install_name_tool` 改写（`release-packaging.md:83` 已有该流程，成本线性）。License：**LGPL-2.0-or-later WITH WxWindows-exception-3.1 AND HPND**（`ports/wxwidgets/vcpkg.json`）⇒ 动态链接满足 LGPL；静态链接靠 exception（允许闭源静态链接，无需开源） |
| ④ | 本体静态（port 强制）⇒ 0 DLL；fontconfig/expat 若被链则 +2。License：**LGPL-2.0 + FLTK-exception**——SPDX 原文「静态链接到 FLTK 不构成衍生作品、不要求提供源码」⇒ 条款上可行 |
| ⑤ | GPLv3 或 Slint Royalty-free 或商业（[slint.dev/terms-and-conditions](https://slint.dev/terms-and-conditions)）⇒ 闭源分发只能走 royalty-free（带归属/条款约束）或吃 GPLv3 传染 ⇒ **直接排除** |
| ⑥ | **30+ DLL / 数十 MB（估）**；mac 上是 GTK 外观非原生。License **LGPL-2.1-or-later**（[docs.gtk.org/gtk3](https://docs.gtk.org/gtk3/)）⇒ 动态链接可，但要能替换库（同目录 DLL 满足） |
| ⑦ | Nuklear：MIT/Unlicense（`ports/nuklear/vcpkg.json`）——条款最松、0 DLL；但全是自绘 |
| ⑧ | **0 新 DLL、0 新 dylib**（系统库）；mac 侧 `.mm` 编进主二进制，不加共享库 |
| ⑨ libui | MIT；1 个 `libui.dll`（估 <1 MB） |

### 1.3 文本与 i18n（CJK / HiDPI / 字体授权 / 是否第二套文本栈）

| 候选 | 结论 + 依据 |
|---|---|
| ① | **单一文本栈**：直接复用 `runtime/font.cpp:282` 的 FreeType face 管（`docs/03-emulator/fonts.md` 渲染链）+ Amayui CN 两份随包字体 ⇒ 与游戏内文字**同字形**。HiDPI 已有 `ensureProcessDpiAware()`（`present_sdl.cpp:51`，必须在 `SDL_Init` 前调）+ `--scale auto`。字体授权不新增（已随包）。CJK **输入**需自己接：`SDL_StartTextInput`（`SDL_keyboard.h:378`）+ `SDL_EVENT_TEXT_EDITING`（`SDL_events.h:172`）+ `SDL_SetTextInputArea` |
| ② | **第二套文本栈**：ImGui 自建 atlas（stb_truetype，或 `freetype` 特征）；同一份 TTF 但独立栅格化/命中测试 ⇒ 与游戏内 HUD 字形观感不一致；CJK 要手工给 glyph 范围（atlas 会明显变大）。HiDPI 靠 ImGui 的 framebuffer scale，可行 |
| ③ | **第三套文本栈**：系统字体（Win = GDI/Uniscribe、mac = CoreText）⇒ CJK 靠 OS 字体回退（英文版 Windows 也有链接字体），HiDPI 由 OS/框架管；字体授权 = OS，不随包 |
| ④ | 系统 GDI 字体，CJK 可；⚠ **1.3.11 无 HiDPI**（1.4 才加，见 §5-2）⇒ 4K/200% 下界面偏小 |
| ⑥ | Pango/HarfBuzz ⇒ 自有文本栈，CJK 最好，但代价见 1.2 |
| ⑦ | Nuklear 用烘焙字体图集（CJK 要预烘大图集），IME 基本没有 |
| ⑧ | 完全系统原生：CJK + IME + a11y 全免费（Win 的 EDIT 控件 / AppKit 的 NSTextField） |
| ⑨ libui | 系统原生文本栈；但停更 |

### 1.4 能力覆盖（文件夹选择 / 表单 bool·int·enum·string·path / 校验 / 模态 / 多标签 / 未来 1–2 年）

| 候选 | 结论 + 依据 |
|---|---|
| ① | 目录选择✅（`SDL_ShowOpenFolderDialog`）、文件选择✅（3.4.18 还支持 `title/accept/cancel` 属性，见 `SDL_windowsdialog.c:1281-1283`）、消息框✅、**表单要全自写**：bool 勾选、enum 用 ◀▶/radio、string 要自写编辑框（含光标/选区/剪贴板/IME）、校验行、Tab 焦点 ⇒ 估 400–700 行。多标签 v1 不需要 |
| ② | 全都有现成：`InputText`/`Combo`/`Checkbox`/`TabBar`/`Table`/滚动/模态 popup ⇒ 估 100–200 行。**未来 1–2 年增长最省**（项数无上界也只需滚动） |
| ③ | 全都有 + **原生控件语义**（`wxTextCtrl`/`wxChoice`/`wxDirPickerCtrl`/`wxNotebook`），估 100–200 行；`wxDirPickerCtrl` 一个控件就把 4 条路径搞定 |
| ④ | 基本齐全（`Fl_Input`/`Fl_Choice`/`Fl_Check_Button`/`Fl_Tabs`），无 HiDPI |
| ⑥ | 齐全；但 tab/滚动/表单一应俱全的代价是 1.2 的体积 |
| ⑦ | Nuklear 有基本控件；nanovg **无控件**（要自己写全部 widget） |
| ⑧ | 齐全且最原生；win 手写 `DLGTEMPLATE` 表单 250–350 行 + mac AppKit 表单 300–400 行 ⇒ 600–800 行 ×2 套维护 |
| ⑨ libui | 控件齐全（`uiEntry`/`uiCombobox`/`uiCheckbox`/`uiTab`），但停更 |

### 1.5 与现有架构的贴合（guest 前跑 / SDL 事件泵 / 两套窗口与事件循环）

现状（判据）：`aot_main.cpp` **完全不读** `amayui.json`（`rg 'amayui\.json' apps/emulator-lift/src` 0 命中，§4 全未实现）；
`SDL_Init(VIDEO)` 只在 presenter bring-up 里（`present_sdl.cpp:1078`，同处 `:1077` 先 `ensureProcessDpiAware()`）；teardown 有 `SDL_Quit()`（`:1278`）。

| 候选 | 结论 + 依据 |
|---|---|
| ① | **最贴合**：先 `ensureProcessDpiAware` + `SDL_Init(VIDEO)` → 自绘小窗（或只弹系统对话框）→ 关窗；presenter 之后再 `SDL_Init(VIDEO)` 是**幂等引用计数**，无第二套框架。★ 精确化：`SDL_ShowOpenFolderDialog` 在 Win 上只 `SDL_CreateThread` 跑系统对话框（`SDL_windowsdialog.c:1237-1270`）、**不碰视频层**；需要视频的是消息框与自绘窗口 —— 所以「必须把 SDL_Init(VIDEO) 提前」这句只对一半 |
| ② | 需要**一个临时 SDL 窗口 + 自己的 per-frame 循环**（ImGui 是立即模式），事件泵必须交给 `SDL_PollEvent`；跑完销毁再让 presenter 建自己的窗口 ⇒ 可行，但多一层「第二个窗口/循环」的时序 |
| ③ | 需要 **wx 自己的事件循环**（`wxEntryStart`/`wxApp::OnInit` → `wxEntryCleanup`）嵌进 `int main`；先 wx 后 SDL 不冲突，但两套框架都持有平台对象（mac 上两个 `NSApplication` 使用者 = 待核） |
| ④ | 同 ③（`Fl::run()`） |
| ⑤ / ⑥ | 同 ③（各自的 `run()`/主循环），且 ⑥ 还要 `gtk_init` 与 SDL 的 X11/Quartz 共存 |
| ⑦ Nuklear | 复用 SDL 事件泵（有现成 SDL_Renderer 后端）⇒ 与 ① 同构，但仍要自写 widget |
| ⑧ | Win：`DialogBoxIndirect` 自带**模态消息泵**，最省事；mac：`NSApplication` + `runModal`，需 ObjC++ 且与 SDL 的 Cocoa 初始化先后有关（待核） |
| ⑨ libui | `uiMain()` 自带循环，同 ③ |

### 1.6 风险（无障碍 / IME / 签名 / 维护 / 与「零构建步骤·单一工具链」的冲突）

| 候选 | 结论 + 依据 |
|---|---|
| ① | **a11y = 0**（SDL3 头里 `accessib` 只有 5 处、全是 hint/storage 文案，无 a11y API）⇒ 自绘＝读屏软件完全看不到；IME 要自己接（1.3）。其余风险最低：无新依赖、无新条款、代码全在自己手里 |
| ② | a11y = 0；**外观是「游戏工具」而非系统原生** ⇒ 与用户「要 wx 那种原生控件」的预期相左（这是选它当次选而非首选的唯一原因）。维护活跃（1.93.0），MIT |
| ③ | ⚠ `clang-cl /W4 /WX` 下 wx 头警告未实测（可缓解：`SYSTEM` include / `/external:W0`，CMake ≥3.24 支持，但未在本仓验证）；mac 上 ad-hoc 签名要逐 dylib 签（`release-packaging.md:84` 流程已有）；LGPL 需随包 license + 可替换库（同目录 DLL 满足）；维护活跃（3.3.3 + port-version 1） |
| ④ | ⚠ **无 HiDPI（1.3.11）** + 老分支维护；静态 exception 已解决条款问题；FLTK 自有事件循环 |
| ⑤ | GPLv3/Rust/新端口 ⇒ 排除 |
| ⑥ | 体积 + win 上不原生 + 3.x 末代维护 |
| ⑦ | Nuklear 维护低频、无 a11y、CJK 图集麻烦；nanovg 不是控件库 |
| ⑧ | **两套实现 = 两套 bug**，而 mac 侧按 `AGENTS.md` §2 只做兼容性验证、没有 CI ⇒ 风险集中在最难验证的一侧；win 侧则是最低风险（系统原生、0 依赖） |
| ⑨ libui | 停更 8 年 = 长期风险最大 |

## 2. 推荐与次选

**推荐 ①：v1 用「SDL3 自绘表单 + 系统对话框」，不引库。**
- 代码量：`src/ui/config_ui.{h,cpp}` 约 **400–700 行**（键表 + 4 类控件 + 校验行 + 焦点/IME 最小实现），配置载入另 ~200 行（`settings-model.md` §③ 同量级）。
- 新增依赖 **0**、新增 DLL **0**、新增端口 **0**、新增条款 **0**、三平台风险 = 与现在同一份代码（mac 走 `SDL_cocoadialog.m` 的 NSOpenPanel，win 走 IFileDialog）。
- 代价：CJK 输入（IME 组合串）与 a11y 要自己写/自己认。

**次选 ②：跨过 §3 门槛时切「SDL3 + Dear ImGui（`sdl3-renderer-binding`）」。**
- 代价：+1 端口（静态、**0 DLL**、MIT）、~100–200 行接入（一个临时 SDL 窗口 + 一帧循环）、外观变成自绘工具风、CJK 需给 atlas 喂 glyph 范围；三平台风险低（SDL3 后端在 port 里已是官方 feature）。
- **什么情况下选它**：见 §3 的任一门槛成立，且**能接受非原生外观**（即用户那句「不需要 Qt 那种一致性」被解释为「不要求，但也不禁止」）。

**为什么现在不选 ③ wx**（哪怕它正是用户预期的那一档）：把上面 1.1/1.2 的数字并起来 = 7 个新端口 + 约 15 个新 DLL + 分发体积 ×4 + `/W4 /WX` 未实测，
换回来的是「7 行表单的原生外观 + 免费 a11y/IME」。**收益是体验性的，成本是分发性/构建性的**，在 v1 的 7 键规模上不划算；等 §3 门槛成立（项数无上界、或 a11y 变成需求）时，③ 会重新变成首选 —— 那时更省的形态是**整体换 `x64-windows-static` 三联**（0 DLL、连现有 8 个都不用发），但那要先吃「76 个包重建 + §1 #12 口径改写」这一次全局变更。

## 3. 明确回答：为了一个配置界面引通用组件库，值不值？

**不值（v1）。** 依据是规模而不是偏好：设置面 **7 项**、4 条路径靠系统选择器、无滚动、无多标签、无嵌套分组（`release-packaging.md:97-106`）。

先把它逐键摊开（这是判断的地基，不是印象）：

| `amayui.json` 键（`release-packaging.md:97-106`） | 控件 | ① 要自写什么 | ③ wx 现成什么 |
|---|---|---|---|
| `game_dir` · `bundle_dir` · `font` | 路径（只读显示 + 选择） | 复用 `SDL_ShowOpenFolderDialog`/`…OpenFileDialog` | `wxDirPickerCtrl`/`wxFilePickerCtrl` |
| `exe` | 文件选择 | 同上 | 同上 |
| `appdata.mode` + `appdata.path` | 三选一 + 条件路径 | ◀▶/radio + 选择器 | `wxChoice` + picker |
| `present` | 三选一（headless/window/auto） | ◀▶/radio | `wxChoice` |
| `audio.mode` + `audio.sound` | 二选一 + bool | ◀▶ + 勾选框 | `wxChoice` + `wxCheckBox` |
| `schema` | 非 UI（硬校验） | — | — |

⇒ **需要「自由文本输入」的项 = 0**（路径全走选择器）、需要滚动 = 0、需要多标签 = 0。
自绘缺的只有四样：勾选框、N 选一、焦点环/Tab 顺序、错误行 —— 这就是 §2 那 400–700 行里的「控件与焦点那一层」。

而「自绘」这一侧我们已经**付过费**了 —— freetype + 两套 CJK 字体 + 字体度量/绘制 + SDL 窗口/事件/渲染器全在盘上（`font.cpp`、`present_sdl.cpp`），
所以 ① 的边际成本只是「控件与焦点那一层」，不是「文本与渲染那一层」。真正贵的两样（CJK 字形、HiDPI）恰恰是引库**解决不了**或**我们已解决**的。

**引库门槛（任一成立 ⇒ 改选 ②，再往后才是 ③）**：
1. **可见设置项 > 12** —— 沿用既有页面的「一屏」判据（`scripts/ui/settings-page.js:50` `MAX_ROWS = 12`）；v1 是 7。
2. 需要**滚动 / 折叠分组 / 多标签**（项数或分组数无上界）。
3. 需要 **≥3 个自由文本输入框**（含 CJK IME 组合、选区、撤销）或需要 **a11y（读屏）**。
4. **v1.5 的「插件动态 schema」段要进原生界面**（`settings-model.md` §③）：项数由插件决定 ⇒ 无上界 ⇒ 直接触发 1 与 2。

**反向门槛（无论项数多少都必须引库/走原生的两条）**：a11y 与「系统级输入法候选窗定位」。自绘在这两条上不是「不够用」，是**做不到**。

## 4. 对 `release-packaging.md` §4 的影响（要不要改、改成什么）

**要改**，但不是改成「引入组件库」。建议把 §4 的「设置界面」表下那段结论（`:130`）替换为：

> **结论：v1 = ①「载入校验 + 自绘模态小窗」，⛔ 不引入通用组件库。** 三段：
> ① `amayui.json` 载入 + 校验（坏值 ⇒ exit 2 + 键名/期望，`:121` 已有口径）；
> ② 缺配置或无 CLI/env 时弹**自绘模态小窗**（`SDL_Init(VIDEO)` + 现有 FontEngine/Amayui CN，4 条路径用 `SDL_ShowOpenFolderDialog`/`SDL_ShowOpenFileDialog`，enum 用 ◀▶，保存后立刻重走 ①）；
> ③ 写清引库判据与升级路径（本单 §3）。
> **新增两条硬口径**：(a) 配置界面必须在 guest 启动**之前**关窗销毁，且 presenter 的 `SDL_Init(VIDEO)` 幂等（`:1078`），⛔ 不许两套窗口并存；
> (b) `ensureProcessDpiAware()`（`present_sdl.cpp:51`）必须在任何 `SDL_Init` 之前调一次，两处调用点共用。

**另改一处事实性措辞**（`release-packaging.md:128` 的「要把 `SDL_Init(VIDEO)` 提到目录解析之前」）：精确化 =「`SDL_ShowOpenFolderDialog` 在 Win 上只起线程跑系统对话框、不需要视频层；
需要视频的是消息框与自绘窗口」。这不改变做法（统一在一个 `initHostUi()` 里做 DPI + `SDL_Init` 更简单），但别把「选择器需要视频」当既成事实写进设计。

**对 §3（mac）**：走 ① 则 `MacOS/*.dylib` 清单**不变**（仍 9 个，`release-packaging.md:75-76`），`@rpath` 改写条目不变；若将来改走 ③，那份清单要按 wx 的 dylib 数重算。

## 5. 待核（我没能证明的）

1. **`clang-cl /W4 /WX` 对 wx / ImGui 头文件的实测**：本单只读，未 configure/build。缓解手段（`SYSTEM` include、`/external:W0`）也未在本仓验证。
2. **wx 在 `x64-windows` 下实际的 DLL 名单与体积**：portfile 未设 `wxBUILD_MONOLITHIC`，我按「组件库默认拆包」估 10–15 个 DLL / 15–25 MB。可测：装完看 `out/vcpkg_installed/x64-windows/bin/*.dll`。
3. **FLTK 在 Windows 是否真的链接 fontconfig**（vcpkg 声明 `!osx` 全覆盖，但 FLTK 的 Win32 字体走 GDI）—— 决定它是 +0 还是 +2 个 DLL。
4. **`SDL_ShowMessageBox` 在未 `SDL_Init(VIDEO)` 时能否工作**：实现路径会碰键盘/光标状态（`SDL_video.c` 里 `SDL_ShowMessageBox` 调 `SDL_GetKeyboardFocus`/`SDL_CursorVisible`/`SDL_ResetKeyboard`，而 `SDL_keyboard.c` 的取焦点不判 `_this`），但本仓两处用法都在窗口起来之后（`kernel32_agerc.cpp:323`、`user32_menu.cpp:252`）。
5. **自绘文本框的 CJK IME 候选窗定位**（`SDL_SetTextInputArea`）在 win/mac 的实际表现 —— 这是 ① 唯一「可能不够用」的技术点。
6. **wx 与 SDL 在 arm64-osx 上共用 Cocoa/NSApplication** 的先后顺序（先 wx 后 SDL）—— 未实测，且本仓 mac 无 CI。
7. **libui-ng 不在 ports**（ports 里是 2018 的 libui）；要真评估得先加端口，本单按「停更」排除。
