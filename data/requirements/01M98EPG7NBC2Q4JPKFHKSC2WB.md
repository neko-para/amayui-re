# 插件脚本文本 · 静态 zone-6 BIN + 引擎内文字（AOT-only）

- id: REQ-01M98EPG7NBC2Q4JPKFHKSC2WB
- type: req
- status: doing
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [emulator-lift, plugin, text, vfs, aot-fork]

## 一句话

给插件 HUD 一条 AOT-only 的脚本文本路径：**分发前构建的静态 zone-6 BIN** 由 `call-script` 加载；
名字行**透传**引擎文本（CP932 / Amayui CN），HUD 自己的其余文本（标签 / 数字 / 分隔符 / 状态）
全部走 **UTF-8 + Std face**；原 `0x204` / 名字 / 其它文本行为不变。

## 业务逻辑（2026-12-08 已确认）

- 面板：FIELD 里每个可见的魔物の渦（点位类型 5）一块，贴渦的场景位置、随相机、每批重注册。
- 三行：**名字**（引擎名字池，只透传；日文 / 补丁中文都行，不翻译、不判断语言）·
  `出 <已出> / 上限 <上限>` · `已达上限` / `本回合` / `次: <剩余> 回合`。
- 除名字外，HUD 自己的**全部**文本 = UTF-8 简体中文；数字 = **全角 ０-９**（引擎 `0x193` 原生输出）；
  字体 = **Std / Sarasa SC**；字号 / 字重 / 颜色沿用 HUD 现有字体状态。
- 原 `0x204` / CP932 / 名字 / ADV / UI 行为不变；AOT-only；**逐字形缓存必须保留**；
  走引擎绘制管线；非法 UTF-8 / 非 BMP ⇒ U+FFFD + 一次 warn，不崩。
- 非目标：非 BMP、竖排、其它语言、ADV / 剧情、名字翻译。

## 当前状态（2026-12-08）

**已落地并验证**
- zone-6 静态 BIN / U8HDR / `mountScriptFiles` / `call-script`；HUD 面板（键带 / 混合档 / 名字 / 数量）
  已在 SAVE20/22 窗口档验收。
- fork 机制 P1：`lift-fork-clone`（副本进派发表 / pin，块替换 shim 真执行）。
- 字体 P0：`charset` / `code_page` 正交；`65001 + uChar=0x5929 ⇒ U+5929, face=Std`。
- SAVE22 只读验证：第 8 回合右上渦 `出 3 / 上限 3`，进「已达上限」分支（stock 标签 `已達上限`）。
- 引擎侧 P2 POC：3 clone（`0x423390/0x456710/0x471180`）+ UTF-8 `region` + **13 条等长改写**
  （9 key `disp8` + 2 字体槽 `load-from` + 2 `branch`）+ 私有 opcode `0x3F1`；
  `lift-fork-ops` / `lift-fork-clone` / `region-layout` / `lift-fork-utf8` + 14 reject = **18/18**，
  `lift-fork-utf8` 194 checks。

**未闭环（当前工作树、未提交）**
- HUD 标签已迁 `0x3F1` + `u"…"`（`已达上限` 简体），BIN 往返自检绿（3236 B / 119 条）。
- **最后一次端到端 HUD 运行**（私有 DC 版本）：名字行正常、`已达上限` 正确；数量行数字乱码
  （`0x193` 产出 CP932 全角数字 `82 4F..58`，fork 解码器现映射为 U+FF10..19）。
- 之后删掉了私有 DC 一套（`var_48=1` + 2 字体槽 + per-char SelectObject / `h` 恢复），
  **尚未重跑 HUD** ⇒ 端到端未验收。
- 实现未提交：`apps/emulator-lift/{aot/fork.txt,src/{gen,aot,core/image.h},tests}`、
  `tools/plugin-bins.mjs`、`scripts/plugin-bins/HUD.asm.txt`。

## 关键裁决
- **业务逻辑是驱动，fork 只是手段**；业务口径见 §业务逻辑。
- 字体：fork 文本用 `charset=134`（Std）+ `code_page=65001`；名字 / stock 仍 Amayui CN。
- CJK 不选字体：`var_48=1` 让 `0x4716B2` 走 `0x4716D0/0x4716E0`；`h` 在入口 `GetCurrentObject`
  取、`0x471851` / 出口 `0x471D93` 恢复 ⇒ **不需要私有 DC**（已删）。
- key：7 B（6 字段 + marker）+ NUL，挪到 `[ebp-0x34]`（32 B 死区，9 条等长 `disp8`）；
  与 stock 6 B key 靠长度区分；消费者 `sub_428E00` / `sub_434D00` 不改。

## 未做 / 风险
- 端到端 HUD 重跑（当前 13 改写版）；数字在 UTF-8 路径里的**正确修改层**（改 `0x193` 的数字转换
  vs 解码端兼容）仍是开放设计问题。
- key 的 32 B 死区没有运行期守卫（未来代码改动会静默覆盖 key）。
- 独立分析（engine-flow / code-plan）被用户叫停；没有独立审核结论。

## 引用
- 取证归档：`repo:docs/03-emulator/p2-204/README.md`（业务逻辑见同目录 `business-logic.md`）
- fork 机制：`repo:docs/03-emulator/aot-fork.md`
- 插件 BIN / 键带 / 字体：`repo:docs/03-emulator/plugin-script-bins.md`
