# 插件脚本文本 draw-text：style bit1 未选 face（HUD 名字行用 Sarasa 而非 Amayui CN）

- id: REQ-01M9F5HPNNE91Z0TB4TX77WR8G
- type: bug
- status: done
- parent: REQ-01M98EPG7NBC2Q4JPKFHKSC2WB
- verify: apps/emulator-lift/tests/CMakeLists.txt#plugin-script-text
- repro: apps/emulator-lift/tests/CMakeLists.txt#plugin-script-text
- severity: S2
- tags: [plugin, font, text, hud]

## 现象

`HUD.asm.txt:162` 的名字行是 `style=2`（CP932 + Amayui CN）。当标准字体可用时，它实际仍用
`FontFace::Std`（Sarasa Gothic SC）渲染，简体字形没有生效。

`哈爾皮丞` **不是**数据错误：它是 `哈尔皮亚` 的 CP932 可编码写法（`尔` / `亚` 编不进 CP932，
`subs-cn-jp.json` 的 `尔→爾` / `亚→丞` 在构建期换字）；Amayui CN 再把 `爾` / `丞` 的码位映射到
`尔` / `亚` 的字形。所以修法不能改字符串，也不能改 `readTextOperand` 的 CP932 解码。

## 根因

`src/plugin/plugin_script_opcode.cpp` 的 `cmd=0` 段用 `style` bit1 选了解码
（`TextEncoding::Cp932` / `Utf8`），但 face 选择是：

`const FontFace face = g.std_available ? FontFace::Std : FontFace::Host;`

它没有消费 `kStyleAmayuiCn` ⇒ `std_available == true` 时 `style=2` 也走 Std。源码 `:41` /
`:329` 的注释与设计 `utf8-text-bridge-design.md` §2.4 都写“bit1 决定 face”，代码未做。

## 修法（已落）

`src/plugin/plugin_script_opcode.h` 加纯函数：

`fontFaceForStyle(style, std_available)`：bit1=1 ⇒ `Host`；bit1=0 ⇒ `std_available ? Std : Host`。

shim 改用它；Std 探测只对 bit1=0 的首次调用生效。`HUD.asm.txt` / 字符串 / CP932 解码未改。

## 判据

`apps/emulator-lift/tests/CMakeLists.txt#plugin-script-text`：`font-face` case 的 6 条断言
（`(2,true)/(2,false)/(0,true)/(0,false)/(1,true)/(3,true)`），修前 `(2,true)` 红、修后绿。

## 边界 / 未做

- 没有运行期“这一次 draw 选了哪个 face”的 seam；只有纯函数 + 静态接线。
- 未跑名字行 E2E 字形（`哈爾皮丞` → `哈尔皮亚`）；像素级差异只证到 gid。
- `g.checked_std` 的探测时机从“首次任意 draw”收窄到“首次 bit1=0 draw”，不影响 `style=0` 语义。
