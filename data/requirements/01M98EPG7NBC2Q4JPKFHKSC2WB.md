# 插件脚本文本 · 静态 zone-6 BIN + 宿主 shim 文字（AOT-only）

- id: REQ-01M98EPG7NBC2Q4JPKFHKSC2WB
- type: req
- status: doing
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [emulator-lift, plugin, text, vfs, aot-bridge]

## 一句话

给插件 HUD 一条 AOT-only 的脚本文本路径：**分发前构建的静态 zone-6 BIN** 由 `call-script` 加载；
名字行**透传**引擎文本（CP932 / Amayui CN），HUD 自己的其余文本（标签 / 数字 / 分隔符 / 状态）
全部走 **UTF-8 + Std face**；原 `0x204` / 名字 / 其它文本行为不变。

## 业务逻辑（2026-12-08 已确认）

- 面板：FIELD 里每个可见的魔物の渦（点位类型 5）一块，贴渦的场景位置、随相机、每批重注册。
- 三行：**名字**（引擎名字池，只透传；日文 / 补丁中文都行，不翻译、不判断语言）·
  `出 <已出> / 上限 <上限>` · `已达上限` / `本回合` / `次: <剩余> 回合`。
- 除名字外，HUD 自己的**全部**文本 = UTF-8 简体中文；数字 = **全角 ０-９**；
  字体 = **Std / Sarasa SC**；字号 / 字重 / 颜色沿用 HUD 现有字体状态。
- 原 `0x204` / CP932 / 名字 / ADV / UI 行为不变；AOT-only；**逐字形缓存必须保留**；
  走引擎绘制管线；错误用法按 P0（不定义、不诊断）：
  单字级坏编码 / 缺字照画 U+FFFD / .notdef 且不打印；非 BMP 是范围外。
- 非目标：非 BMP、竖排、其它语言、ADV / 剧情、名字翻译。

## 当前状态（2026-12-08）

- `0x3F2` shim + HUD 五条 `plugin-op` **已实现**；构建 `lift-plugin-script-text/aot/amayui-cli` exit 0；
  相关 CTest 5/5（`plugin-script-text` 103 checks）；`plugin-bins --check` HUD 3260 B / 109 条；cmdSchema 3/3；`asm-utf8` 13/13。
- **中文资源 E2E 通过**（`--game-dir links/install`）：
  - SAVE20 初始：`木精由伊奇利` / `出 1 / 上限 3` / `次: 3 回合`；
  - SAVE22 cap（第 8 回合 b236=8）：`木精由伊奇利` / `出 3 / 上限 3` / `已达上限`。
- fork 能力**已整体退役**（P1+P2；29 删 / 12 改 / 2 还原；静态 pattern 零命中）。
- `0x3F0` 宿主 POC 保留为诊断。
- SAVE22 是**正式 cap 夹具**（解决 SAVE20 到不了第 8 回合）。

## 关键裁决（桥接）

- 一条通用 `0x3F2` + `cmd` 分发；`cmd=0 draw-text` 自有参数：纹理槽 / x / y / 字号 / 颜色 / style / int0 / int1 / text。
- **style** 是 `cmd=0` 自己的参数（bit1 = AmayuiCN + CP932 名字），不是全局字段。
- 文本像素写入目标纹理槽，`0x1FB` 提交并沿用变换。
- shim 只写纹理像素 / `markTextureContentUnknown` / 长度槽，不碰引擎 Font / DC / 缓存 / scratch / 绘制项。
- 作者错误静默 no-op；单字级坏编码 / 缺字照画。
- fork 不是设计来源。

## 未做 / 风险

- 全量 107 条 CTest **未跑**（按 §18 只跑相关 5 条 + 具名测试）。
- `cmd=1` format 留作未来。
- SAVE20 `turns:8` 的测试驱动在第 5 回合卡住（MES / 输入，不是 HUD）⇒ cap 用 SAVE22 验证。
- 分发 / Std 字体随包 / 名字像素一致性：**后续分发 / 可接受，不在本设计验收**（用户 2026-12-08 裁决）。
- 旧的 32 B key / 13 改写 / `0x3F1` / `aot-fork.md` 都已退役，不要再写。

## 引用

- 取证归档：`repo:docs/03-emulator/p2-204/README.md`（业务逻辑见同目录 `business-logic.md`）
- 桥接设计：`repo:docs/03-emulator/utf8-text-bridge-design.md`
- 插件 BIN / 键带 / 字体：`repo:docs/03-emulator/plugin-script-bins.md`
