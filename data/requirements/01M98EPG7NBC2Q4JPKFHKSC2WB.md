# 插件脚本文本 · 虚拟 APPEND6 BIN 装载 + UTF-8 新 opcode 渲染（AOT-only）

- id: REQ-01M98EPG7NBC2Q4JPKFHKSC2WB
- type: req
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [emulator-lift, plugin, text, vfs]

## 一句话

为 AOT 插件 HUD 提供一条只属于插件的脚本文本路径：**虚拟扩展索引（zone 6）装载 BIN** +
**插件专用新 opcode（宿主 shim + 宿主字体）渲染 UTF-8 文本**；原引擎 `0x204` / 字体 / 字符串路径不改，真机不受影响。

## 目标

- 插件 BIN 可被 `call-script <id>` 加载：自定义名字、zone 6、子帧运行、`0x2 exit` 回到父帧。
- 插件 BIN / scriptlet payload 可用 UTF-8 文本；不依赖 `subs-cn-jp` 占位码、不做运行期字符串改写。
- 文本用宿主字体（CJK / measure）画进引擎纹理，再由 `0x1FB` blit；位置 / z-order 仍走引擎绘制项表。
- AOT-only：新 opcode 与 zone 6 BIN 都不进原引擎/真机；原资源保持 CP932。

## 方案

1. **装载**：启动前合成 `S4AI` 扩展索引（标题 = `SYS4INI.BIN+8` 的 26 B、区号 6）+ 裸 TOC + ALF；
   通过 VFS 虚拟文件入口（或预启动写 shadow/bundle）让引擎的 `*.AAI` 枚举看到它。
   插件在 `ctx.at` 命中时用 `tick.scriptletImage(CALL_SCRIPT_PLAN, {paramOffset: 8, paramValue: id})`
   安装 12 B `call-script <id>`；子 BIN 末尾 `0x2 exit` 回到父帧，现有 `scriptletSettle` 已处理子帧保留。
2. **文本**：选一个 corpus 未使用的私有 opcode；setup 把 `engine + 0xA509C + opcode*4` patch 成
   `addRuntime` / `ShimRegistry` 的 stub EA（⛔ 不写字面量）。stub 是宿主 shim：读操作数 / UTF-8 文本，
   用 `FontEngine::glyph` 画进 `0x1F8` 纹理槽，之后照常 `0x1FB` blit。
   新 opcode 帧无关，scriptlet payload 与 zone 6 BIN 都能直接用；不需要按 BIN/zone 改 `0x204`。
3. **字体**：宿主 Amayui CN/Bold；UTF-8 → Unicode → FreeType；缺 glyph 走现有 `.notdef` + warn；
   不使用 PUA / AGE Extend / `GetGlyphOutlineW` / `subs-cn-jp` carrier。
4. **游戏文本**：仍走原 CP932 路径；若翻译文本出现新汉字，用 `font-glyph.md` 的 C′（构建期占位码 +
   cmap 重烘）单独解决，与本单的插件 UTF-8 路径互不依赖。

## 判据（实现后补 `verify`）

- zone 6 AAI 可被枚举，`call-script <id>` 取到自定义 BIN，`exit` 后父帧尾条 jmp 回到原目标。
- 新 opcode 只在插件 BIN / scriptlet 使用；游戏 `0x204` 文本输出逐字节不变（对照 zone 0 用例）。
- 含 `龘`（U+9F98）的 UTF-8 文本在纹理中可见；不崩、不产生 `.notdef` 增量；headless 行为明确。
- 私有 opcode 未与 corpus 冲突；handler 表 patch 在脚本执行前生效；stub EA 来自 stub page；AAI 标题/区号正确。
- 失败模式：opcode 冲突 / 表被重填 / 纹理槽 DC 不可达 / AAI 标题不符 必须响亮失败，不静默降级。

## 未做 / 风险

- **主验证点**：宿主 shim 能否拿到 `0x1F8` 纹理槽的 DC/表面并绘制；不可行则改用“新 opcode + 合成 AOT 函数
  （`sub_46F2D0` 克隆 + UTF-8）”，仍不回退到 `zone==6` 改 `0x204`。
- 私有 opcode 号与游戏补丁的碰撞；私有段登记。
- 非 BMP、ADV `0x82`/`0x213`、存档、`0x2c5-8` 字符级语义不在本单。
- 新 opcode / zone 6 是 AOT-only 插件扩展；原引擎遇到会 default 异常；原资源/真机不受影响。需要在 scope 文档
  （`docs/03-emulator/plugin-script-bins.md`）保留这条口径。

## 引用

- 方案与裁决：`repo:docs/03-emulator/plugin-script-bins.md`
- APPEND/AAI 命名与装载：`repo:docs/03-emulator/plugin-script-bins/append-names.md`
- 文本/字体链、C′：`repo:docs/03-emulator/plugin-script-bins/font-glyph.md`
- `0x204`/scriptlet 渲染评估：`repo:docs/03-emulator/plugin-script-bins/scriptlet-render.md`
