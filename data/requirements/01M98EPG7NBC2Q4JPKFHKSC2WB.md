# 插件脚本文本 · 静态 zone-6 BIN + 引擎内文字（AOT-only）

- id: REQ-01M98EPG7NBC2Q4JPKFHKSC2WB
- type: req
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [emulator-lift, plugin, text, vfs, aot-fork]

## 一句话

给插件 HUD 一条 AOT-only 的脚本文本路径：**分发前构建的静态 zone-6 BIN**（逻辑写在 BIN 里）由
`call-script` 加载；文字走**引擎自己的 `0x204`**（CP932 / Amayui CN），UTF-8 文本用**克隆的
`0x204` handler**（只改解码 + code page 65001 / Std face）。原 `0x204` / 字体 / 字符串路径不改。

## 目标

- **静态 BIN**：构建期由 `tools/plugin-bins.mjs`（`age-format` 汇编器，支持 `u"…"` / U8HDR）生成，
  作为分发文件；运行期**不构造 BIN**。
- BIN 逻辑自足：读 guest 全局（点位类型 / 数量 / 回合 / 单位 id / 名字池），分支 / 循环 / 拼行；
  一个对象一个面板。
- **装载**：`ctx.mountScriptFiles`（宿主合成 zone-6 `APPEND06.AAI/.ALF`；virtual / shadow 双后端）。
- **触发**：scriptlet payload 在**父帧**把当拍 local（槽号 / scene dst / 类型）搬进 scratch global，
  再 `call-script`；⛔ 不重算投影。
- AOT-only：fork 的 handler 副本与 zone-6 BIN 都不进原引擎 / 真机。

## 方案（已裁定）

1. **装载/注册**：见 `docs/03-emulator/plugin-script-bins.md` §2.1；AAI 标题 = `SYS4INI.BIN+8`、
   区号 6、id = `0x06000000+i`。
2. **静态 BIN**：汇编源入库（`apps/emulator-lift/scripts/plugin-bins/HUD.asm.txt`），构建工具
   `tools/plugin-bins.mjs` 出 `dist/plugin-bins/HUD.BIN`（⛔ 生成物不入库）。
3. **文字**：名字 `0x204`（字符串 type 5/14；`0x61` + `(global-string 0x17ab6)` + 28 步长，已实测）；
   UTF-8 标签用 fork 的 `0x204` 副本（P2）。
4. **字体**：`charset` = 字体属性（Amayui CN = SHIFTJIS、Sarasa SC = GB2312）；`code_page` = 解码权威
   （932 = 现状、65001 = CP_UTF8）；两者正交（P0 已落地）。
5. **fork**：`lift-gen --fork`（`aot/fork.txt`：`clone` + `block→shim`），副本进派发表 / pin；
   **AOT 是唯一产品臂**（⛔ 不再为"另一条臂"做裁决）。

## 当前状态（2026-12-08）

- **已落地并验证**：
  - VFS 虚拟只读文件 + shadow 后端；`mountScriptBins` / `mountScriptFiles`；`call-script` 执行 +
    `0x2 exit` 回父帧（BIN 写 magic global、插件读回）。
  - U8HDR：`u"…"` + 首条 `0x1A7 comment` 元数据；941 视图 / 既有 BIN 逐字节不变。
  - fork 机制 P1：`lift-fork-clone` 通过（副本进派发表 / pin，块替换 shim 真执行）。
  - 字体 P0：默认路径 398/398 行 trace 逐行一致；`65001 + uChar=0x5929 ⇒ U+5929, face=Std`。
  - HUD：静态 BIN 118 条 / 3100 B；键带 `0x10C00`（越过 FIELD 装饰批次、在 UI `0x11170` 之下）；
    混合档修正；窗口截图显示名字 / `出-上限` / `次`；`0x204` 吃 type 14、`0x61` 基址与步长实测通过。
- **未闭环**：fork 接 `0x204`（P2）——① 两处解码区是整块还是块内一段；② callsite 重定向
  （`0x423390 → 0x456710 → {0x46F2D0, 0x471180}`）；③ fork 字体对象（charset 134 + code_page 65001）
  怎么挂到 handler 的 `lea`；④ 解码 shim 的寄存器契约（16 位码 / 指针推进 / 消费字节写 0）。
  HUD 标签目前仍是 stock `0x204`（`已達上限` 用 JIS 形），fork 后换 UTF-8 / Std。

## 判据

- zone 6 AAI 可被枚举；`call-script <id>` 取到自定义 BIN；`0x2 exit` 后父帧继续（magic global 读回）。
- 静态 BIN 往返自检逐字节相同；`mountScriptFiles` 读分发文件、失败响亮（缺文件 / 超上限 / 头不对）。
- HUD 面板可见（键段 / 混合档），名字与数量文本正确；`0x204` 接受 type 14，名字池基址 / 步长对得上。
- fork 版：`65001` 解码 + `Std` face；默认 `932` 路径逐字节不变（对照 zone 0 用例）。
- 失败模式：AAI 标题 / 区号 / BIN 头 / 纹理槽 / 名字记录缺失必须响亮或一次性 warn，不静默降级。

## 未做 / 风险

- **P2（fork 接 `0x204`）**：解码区边界、callsite、fork 字体对象、shim 寄存器契约（见上）。
- HUD 的相机 pan 跟随尚未实测（`vortexPan` 参数未写进相机）；面板贴边裁剪 / 多面板 band 峰值未验。
- 非 BMP、ADV `0x82` / `0x213`、存档、`0x2c5-8` 字符级语义不在本单。
- 原引擎遇到私有 fork opcode 会按原表走（AOT-only；真机不受影响）。

## 引用

- 方案与裁决：`repo:docs/03-emulator/plugin-script-bins.md`（VFS / 挂载 / U8HDR / 键带 / 绘制批）
- APPEND/AAI 命名与装载：`repo:docs/03-emulator/plugin-script-bins/append-names.md`
- 文本/字体链、C′：`repo:docs/03-emulator/plugin-script-bins/font-glyph.md`
- `0x204` / scriptlet 渲染评估：`repo:docs/03-emulator/plugin-script-bins/scriptlet-render.md`
- fork 机制：`repo:docs/03-emulator/aot-fork.md`
