# 插件脚本文本：虚拟 APPEND6 BIN 装载 + UTF-8 文本渲染（AOT-only）

> 日期：2026-12-07 · 范围：`apps/emulator-lift` 的插件（AOT 臂）专用能力。
> 本文是**方案/裁决**，不是进度表；进度真源是需求单 `REQ-01M7PE0D9MJA4REXQ1YJFVPHGF` 的子单。
> 证据与逐条推测见同目录三份调研：
> [append-names.md](plugin-script-bins/append-names.md)（AAI/APPEND 命名与装载）、
> [font-glyph.md](plugin-script-bins/font-glyph.md)（文本/字体链与新汉字）、
> [scriptlet-render.md](plugin-script-bins/scriptlet-render.md)（`0x204`/scriptlet 渲染评估）。

## 0. 一句话

给插件 HUD 提供一条 **AOT-only** 的脚本文本路径：**虚拟扩展索引（zone 6）装载 BIN**，
BIN 里用 **UTF-8 文本**；渲染由**插件专用新 opcode + 宿主 shim** 用宿主字体画进引擎纹理，
再由 `0x1FB` blit。**原引擎的 `0x204` / 字体 / 字符串路径一行不改**，真机不受影响。

## 1. 目标与非目标

### 目标

- 插件 BIN 能像普通脚本一样被 `call-script <id>` 加载：自定义名字、zone 6、子帧运行、`0x2 exit` 回到父帧。
- 插件 BIN / scriptlet payload 可以使用 UTF-8 文本，不依赖 `subs-cn-jp` 占位码、不做运行期字符串改写。
- 文本用宿主字体（CJK / measure）绘制；位置、z-order、纹理生命周期仍走引擎自己的绘制项表。
- AOT-only：新 opcode、zone 6 BIN 都不进原引擎/真机；原引擎资源保持 CP932。

### 非目标

- 不实现“引擎通用支持 UTF-8”；`0x82`/ADV 文本层/存档/`0x2c5-8` 字符级语义不在本方案内。
- 不做运行期 codepoint 分配、PUA 覆盖、VFS 字符串重写。
- 不评估输入；不改变 `scriptlet` 的 arena / active 栈语义。

## 2. 方案

### 2.1 BIN 装载：虚拟扩展索引（zone 6）

已证事实（详见 [append-names.md](plugin-script-bins/append-names.md)）：

- “加载所有 APPEND”不是指令：基础索引装载成功后，引擎在当前目录枚举 `*.AAI`
  （`sub_455750`，由 `0x415433` 调用；唯一 `FindFirstFileA` 在 `0x455838`）。
- 文件表名字自由；`$N$` 是游戏数据约定，不是引擎要求；id = `(区号 << 24) | 文件表下标`。
- `call-script` 的操作数是 id，不是名字；名字只用于松散文件打开 / 名字反查 / 诊断。
- 安装根现有 `APPEND01..05.AAI`，区号 1..5；**zone 6 空闲**；`SYS4INI.BIN+8` 与
  `APPEND01.AAI+8` 的 26 字节标题逐字节相同（CP932）。

方案：

1. 插件系统在启动前（引擎装载基础索引之前）合成一份 `S4AI` 扩展索引：
   268 B 头（标题复制 `SYS4INI.BIN+8`、区号 6）+ 裸 TOC（一个归档名 + 每个 BIN 一条 80 B 记录）
   + `ALF` 数据体（BIN 字节原样拼接）；或把 BIN 作为同名松散文件。
2. 通过 **VFS 虚拟文件入口**（`find()` 与 `resolve()` 都要查）或预启动写 shadow/bundle，
   让引擎的 `*.AAI` 枚举能看到它。插件 JS 运行期 `ctx.appdata` 只有 `stat`，不能自己写游戏目录；
   这是唯一需要新增的宿主能力。
   ★ **落地（2026-12-08）**：虚拟文件层与"外挂文件"两条后端**都已实现**，同一个 JS API：
   - **宿主**：`Vfs::mountVirtualFile` / `virtualFile` / `hasVirtualFile`（键 = `absoluteGuest` 折叠、
     大小写不敏感；`find()` 合并、`isFile` 认；`CreateFileA` 的纯读 + `OPEN_EXISTING` 命中复用 C7
     内存后备 `FileState`；写/删/改名 ⇒ `ERROR_ACCESS_DENIED`，⛔ 不落盘）。
   - **合成**：`plugin::synthesizeAppend6` 读 `SYS4INI.BIN[+8..NUL)` 标题、拼 `zone 6` 的 `S4AI`
     头 + TOC + 裸 ALF；id = `0x06000000 + i`。
   - **JS**：`ctx.mountScriptBins(bins, {backend})`（只 `start()`；`virtual` / `shadow` / `auto`）。
     `shadow` = 写 `<appdata>/Game/`，走既有写影子读层；`virtual` = 挂 VFS 内存层。
   - **时机**：`run_app` 的 `startAll` 早于 `host.run` ⇒ 插件能在引擎 boot / `*.AAI` 枚举之前挂载。
   - **已验证**：headless 用 `call-script 0x06000000` 装载 BIN 并执行（BIN 写 magic global、插件读回），
     `0x2 exit` 回到父帧；两后端读数一致。
3. 插件在 `ctx.at` 命中时用 `tick.scriptletImage(CALL_SCRIPT_PLAN, {paramOffset: 8, paramValue: id})`
   安装 12 B 的 `call-script <id>`；宿主照常追加尾条 `jmp <原 raw>`。子 BIN 末尾 `0x2 exit`
   回到父帧，父帧长度槽 = 3，派发器前进到尾条 jmp；现有 `scriptletSettle` 已处理子帧保留。

### 2.2 文本：插件专用新 opcode + 宿主 shim

**裁决**：不按 BIN/zone 修改 `0x204` 的行为，而是注册一个**新的私有 opcode**。

原因（与 [scriptlet-render.md](plugin-script-bins/scriptlet-render.md) 的结论一致）：

- scriptlet payload 在**父帧**（zone 0）执行；`scriptletSettle` 只抑制插件 hook 派发，不改 `frame.id`。
  按 `zone == 6` 给 `0x204` 分支，scriptlet 里的文本不会走 UTF-8 分支；改用全局 flag 又有状态泄漏。
- 新 opcode 只看 opcode，**帧无关**，scriptlet payload / zone 6 BIN 都能直接用；原 `0x204` 完全不动。

实现形状：

1. 选一个 corpus 未使用的 opcode（私有段，例如 `0x3F0..0x3FF` 内），先用 941 视图 +
   `opcode-table.json` 扫一遍确认游戏不用；在插件系统登记为私有 opcode。
2. 插件 setup（游戏执行任何脚本之前）把 `engine + 0xA509C + opcode*4` patch 成
   **运行时 stub EA**（必须来自 `addRuntime` / `ShimRegistry::bind`，⛔ 不写字面量，§12.8-2）。
3. stub 是宿主 shim：读取新 opcode 的操作数（纹理槽、x、y、文本指针/长度或 type 2），
   用宿主 `FontEngine::glyph` 解码 UTF-8 并绘制到 `0x1F8` 创建的纹理槽；
   之后照常用 `0x1FB` blit。宿主 shim 不调用 `sub_46F2D0`，也不实现游戏 `0x204` 的语义。
4. 新 opcode 的操作数 ABI 由插件系统定义：
   - type 2（BIN body 相对，按 BIN 规则 XOR 0xFF）——给 zone 6 BIN 用；
   - 绝对指针 + 长度（arena / 宿主可读区）——给 scriptlet payload 用；
   - 长度必须显式给出，避免依赖 CP932 的 NUL/字符数语义。
5. `scriptletImage` 接受任意字节，payload 直接编码新 opcode；`scriptletSettle` 只抑制 hook 派发，
   不拦 opcode 派发 ⇒ 新指令在 arena 里正常执行。

### 2.3 字体：宿主字体，不走游戏字体/CP932

- 新 opcode 的宿主 shim 直接用 `FontEngine::glyph`（Amayui CN/Bold），UTF-8 → Unicode → FreeType；
  不需要 `gdiCp932Char`、`GetGlyphOutlineW`、`subs-cn-jp` carrier、PUA 或 AGE Extend。
- `FontEngine` 已有 CJK 覆盖与 measure；`龘`（U+9F98）在 Amayui CN/Bold 中 gid = 46042（见
  [font-glyph.md](plugin-script-bins/font-glyph.md)）。
- 缺 glyph 时走现有 `.notdef` + 一次性 warn + `--profile` 计数，不崩、不换 `?`。
- 游戏自身的 CP932 文本仍走原字体链；若翻译文本出现新汉字，仍用
  [font-glyph.md](plugin-script-bins/font-glyph.md) 的 C′（构建期占位码 + cmap 重烘）解决，
  与本节的插件文本路径互不依赖。
- ★ **字体口径（用户 2026-12-07）**：UTF-8 文本用**标准 face**（`FontFace::Std` = Sarasa Gothic SC
  = Amayui CN 的基字体），⛔ 不用 Amayui CN；**单位名等需要 Amayui CN 的文本**（游戏数据里的日文名）
  在 BIN 里用**引擎自己的 `0x204`**，⛔ 不用私有 opcode。

### 2.4 BIN 文本的 UTF-8 标记与元数据（U8HDR）

- 文本语法：`u"…"` = UTF-8 串（唯一真源）；普通 `"…"` 仍按 CP932。
- 汇编器自动生成**首条指令 = 真正的 `0x1A7 comment`**，载荷是 ASCII 元数据
  `@amayui-utf8;1;<insn>/<op>/<len>/<fnv1a32>;…`（`insn` 0 基、含 comment；`len` = UTF-8 字节数；
  hash = FNV-1a32(UTF-8 字节)）。
- 反汇编器读它决定哪些 type 2 串按 UTF-8 解码，并逐条校验；失配 / 非 canonical / 非法 UTF-8 ⇒
  **响亮失败**（⛔ 不静默按 CP932）。
- 引擎安全：`0x1A7` 的 handler 只写操作数个数槽（3）、**不读载荷**；派发器按 12 B 步进。
- 无 `u"…"` 的文本**不产生元数据** ⇒ 既有 BIN / 视图逐字节不变。
- 局限：BIN 里"少一条 entry"不可检测（无 entry 的 UTF-8 串与 CP932 串不可区分）；v5 不在本方案内。

### 2.5 渲染侧：键带、坐标与绘制批（2026-12-08 研究）

- **可画集合不按对象键筛**：任意整数键都能画；`0x1FB` 按键取记录（缺则新建）。
- **死键带 `[0x3B00, 0x3B40)`**：这一带的绘制项不被消费（`AGE.EXE` 里没有 `3B00h/3B40h` 字面常量
  ⇒ 数据驱动，载体未定位）。`0x3B40` 起可画；它在旋涡 `0x3A98+slot` 之上、UI `0x4E20` 之下。
- **dst = 场景坐标**：FIELD 的 `i229 0 0x10D88 b22c b22d 0` 把相机作为额外变换乘给
  `[0,0x10D88)` 内的**所有**键 ⇒ 面板用场景坐标即自动跟随地图。
- **同键 = 覆盖**（一键一条记录）；`0x1F7` 只删键（单键 / 区间；四张表都删，不碰纹理）。
- **绘制批不是每帧跑**：FIELD 静止时 30 s / 313 个 Present 帧里 `DRAWOBJ.BIN` 只执行 2 次；
  相机 pan 时引擎用已有绘制表重绘 ⇒ 面板应"每批重注册"而不是"每帧重建"。


## 3. 为什么不是其他方案

| 方案 | 问题 |
|---|---|
| 按 `zone==6` / 全局 flag 改 `0x204` | scriptlet 在父帧执行，zone 不生效；flag 有状态泄漏；原路径有回归风险 |
| fork `sub_46F2D0` + `GetGlyphOutlineW` | 需 AOT IR/closure 级改动；`0x204` 的原分支要与 UTF-8 分支共存；仍受帧/脚本判据影响 |
| 运行期 codepoint 分配 + 字体覆盖 | 需要全局分配表、缓存/生命周期/并发；PUA 被 AGE Extend 抢；VFS 不能改 inline type 2 offset |
| 构建期 C′ 占位码（`龘→娃`） | 适合**游戏 CP932 文本**；对插件 UTF-8 文本不需要，且引入 carrier 冲突/字体 cmap 依赖 |
| 动态注册 / 运行期字符串改写 | 需要 VFS 解析 BIN、改 offset、处理 `strcat` 结果；失败面远大于静态新 opcode |

新 opcode 的“语义成本”是显式的：它是**插件专用扩展**，原引擎没有；原引擎遇到它会走 default（异常）。
这正好符合“目标指令只被插件消费、AOT-only”的定位，也比修改现有指令更容易在 scope 文档里说清。

## 4. 风险与验证点

| # | 风险 | 验证 |
|---|---|---|
| 1 | opcode 冲突 | 扫 941 视图 + `opcode-table.json`；私有段登记；确认游戏脚本不出现 |
| 2 | handler 表 patch 时机 | setup 在引擎构造之后、任何脚本执行之前；patch 后回读；确认不被引擎重填 |
| 3 | stub EA | 必须来自 `addRuntime` / `ShimRegistry`；`aot-arm-shape` 的禁用/允许表按 §12.8-2 处理 |
| 4 | 宿主 shim 拿不到纹理槽 DC/表面 | **主验证点**：`0x1F8` 纹理槽 → 宿主绘制 → `0x1FB` 可见；失败则改用合成 AOT 函数（`sub_46F2D0` 克隆 + UTF-8），仍用新 opcode，不回退到 zone 门控 |
| 5 | scriptlet payload 里的新 opcode | `scriptletImage` 按字节写；`scriptletSettle` 不拦 opcode；arena 文本用绝对指针 + 长度 |
| 6 | AAI 标题/区号 | 复制 `SYS4INI.BIN+8` 的 26 B；zone 6；VFS `find()` 能看到 `*.AAI` |
| 7 | 字体覆盖/非 BMP | 宿主字体有 CJK 覆盖；非 BMP 不在本单；缺字走 `.notdef` |
| 8 | AOT-only scope | 原引擎/原资源不受影响；zone 6 / 新 opcode 不进真机；在需求单和本文写清 |

## 5. 落地顺序

1. 最小闭环：选私有 opcode → patch handler 表 → 宿主 shim 画一行 UTF-8（含 `龘`）到 `0x1F8` 纹理 →
   `scriptletImage` 安装 → `0x1FB` blit → 截图。
2. 再验证 scriptlet payload（arena 文本）与 zone 6 BIN（type 2 文本）两条入口。
3. 最后接虚拟 AAI/ALF（zone 6）+ `call-script` 子 BIN + `exit` 回程，形成完整 HUD 路径。
