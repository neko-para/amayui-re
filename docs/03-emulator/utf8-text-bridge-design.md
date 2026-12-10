# 插件 HUD UTF-8 文本：指令 → 宿主 shim 桥接设计

> 日期 2026-12-08 / rev9 2026-12-10（`cmd=1 format-text` + `cmd=2 draw-text` 已实现，HUD 迁到 7 条静态
> `plugin-op`；`cmd=0` **冻结为 legacy**）· 范围：`apps/emulator-lift`（AOT 臂）· `scripts/plugin-bins` ·
> **设计合同（2026-12-08 已实现；构建/CTest/E2E 见需求单）** · 基线 `HEAD=0f20203b`；rev8 对齐 `c87f8cf5`。
> 证据：`已核` = EA / `文件:行` / 当日实测，`待核` 见 §11.2；⛔ 不引 `data/spec/**`。
> **P0（权威）**：错误用法**不定义、不诊断、不 warn、不特判**。用户 2026-12-08：不做 D3D filter；一条私有指令桥到
> 宿主实现侧；**加 `AmayuiCN` 开关让名字也走桥接**；参数按引擎操作数语义取值。
> **rev5–rev7 三条裁决**：① 没有全局参数 schema —— `0x3F2` 只固定 `cmd`，每个 `cmd` 自己定参数；
> ② 整套 fork 能力**已退役**（2026-12-08，§9），`0x3F0` POC 是独立诊断、不依赖 fork；③ 迁移序列从
> "HUD 已回 stock"的现状起步（§8），**没有"暂留 `0x3f1`"**这一步。

## 0 一句话 + 与旧设计的关系

**一条私有指令（`0x3F2`，按 `cmd` 分发自解析）→ AOT 宿主 shim → 用宿主 `FontEngine` 把文本写进引擎纹理槽 →
脚本用 `0x1FB` 提交；名字 / 标签 / 数字全部走它，`0x204` 与引擎 `Font` 完全退出 HUD。**
本稿**取代** [utf8-text-rendering-design.md](utf8-text-rendering-design.md)（996 行；旧稿把"在引擎里正确绘制 UTF-8"当目标，
于是 clone `0x204`、改解码 / 缓存 key / 字体槽、做 F1/F2/I 与 G1-a）。旧稿只作历史，⛔ 不按其分层 / 决策表 / 记号表实施。

## 1 目标与非目标

**目标**：① 一条私有指令画任意文本（名字 / 标签 / 数字 / 状态行），字号 / 颜色 / 样式 / 字体族由**该 `cmd` 自己的参数**决定；
② 文本像素落进**引擎自己的纹理槽**（`0x1F8` 建的那张）⇒ 跟随 `0x1FB` 的场景 dst 与相机 / UI 变换；
③ 引擎侧持久写 = **产品五项**（handler 表项、纹理像素、纹理内容版本、指令长度槽、本帧 local string
记录，§6 S0–S4）+ `0x3F0` POC 的诊断表项（不计入产品）；
④ 一个指令槽用 `cmd` 分发，加任务不新增 opcode 号、**不要求新旧 `cmd` 共用参数个数**、不破坏旧 BIN；
⑤ 名字行脱离 stock `0x204`（`AmayuiCN` 位），HUD 不再写 / 恢复引擎字体状态；⑥ AOT-only。

**非目标**：在引擎文本管线里支持 UTF-8；改 `0x204` / CP932 解码 / 字形缓存 / 字体槽；D3D filter / shader / 采样器；
名字翻译；非 BMP / 竖排；每字符诊断；**全局参数 ABI（所有命令共用的参数表）**；**保留任何通用 fork 能力**。

## 2 指令 ABI：`0x3F2` + `cmd` + cmd 自解析

### 2.0 固定字段只有 `cmd`
- **新 opcode `0x3F2`**（产品槽）；`0x3F0` POC 保留 argc 4 不动，汇编器夹具的 argc 5 按 §8-6 处置；助记符 `plugin-op`。
- **固定**：操作数 1 = `cmd`（操作数编号从 **1** 起、含 `cmd`；`raw_addr = pc + 8n`，n=1 即 `cmd`），**必须是 `type 0` 立即数**；派发必须在解析其它参数之前确定。
- **不固定**：没有全局 argc、没有所有命令共用的参数表、没有按位置编号的全局字段。每个 `cmd` 自己定义操作数个数、
  种类（int / str）、消费顺序；该 `cmd` 的解析器写自己的长度槽 `1+2*argc(cmd)` dwords（§6 S3）。
- **长度不是 opcode 的硬编码属性**：引擎按 handler 写出的 `[frame+0x60]` 推进任意参数个数（`0x41346D..0x413487`）；
  所谓"opcode 长度"是本脚本 / 工具的限制。**汇编器是 `cmd` schema 的唯一静态真源**：`cmd` 是静态 BIN token，汇编器按
  `cmd → argc / 参数种类` 表编码这条指令并算出正确长度；**handler 的 cmd 表必须与它逐项一致**（§2.1 / §8）。
- **有效 BIN 里不存在未知 `cmd`**（汇编器在汇编期拒绝，§2.5）；运行时遇到未知 `cmd` = 损坏 / 非法 BIN，行为不定义。

### 2.1 cmd 表：已安装的三行（argc 全 10）
`argc` **含 `cmd` 本身**；长度 = `1 + 2*argc(cmd)` dwords（4 B opcode + 8 B/操作数）。

**已安装的静态表（2026-12-10）**：

| cmd | 名字 | 解析 | argc | 参数（顺序；种类） |
|---|---|---|---|---|
| 0 | `draw-text-legacy` | 旧路径（**冻结**） | 10 | `tex:int` · `x:int` · `y:int` · `size:int` · `color:int` · `style:int` · `int0:int` · `int1:int` · `text:str` |
| 1 | `format-text` | `formatTextToRecord`（§2.3） | 10 | `dst:str`(**type 11**) · `int0:int` · `int1:int` · `r0..r4:int`(**必须 0**) · `text:str`(**type 2**) |
| 2 | `draw-text` | 与 cmd0 共用渲染（§2.6） | 10 | `tex:int` · `x:int` · `y:int` · `size:int` · `color:int` · `style:int` · `r0:int` · `r1:int`(**必须 0**) · `text:str` |
| 其它 | — | — | — | 汇编期拒绝（§2.5） |

**三个 cmd 都用满 10 个参数** ⇒ 长度都是 21 dwords，`OpcodeDef.argc` 仍是固定 10，**不需要 per-cmd argc**。
**`cmd=0` 逐字节冻结**：参数与语义都不动（含 `%d` 模板），旧 BIN 继续可用；新 BIN（HUD）不再使用它。
**同一张表**：汇编器、反汇编器/往返、handler 必须读同一张 `cmd` 表（`tools/plugin-bins.mjs` 的 per-entry
`cmdSchema` 是静态真源，C++ `kPluginScriptCommands` 是镜像）。
**一致性载体**：`tools/test/plugin-script-cmd-schema.test.mjs` 比较 `cmd → argc / 种类 / name` 与 handler 表的
`argc` / 长度（`1+2*argc`），并钉住 HUD 的 7 条静态指令；不一致即失败，⛔ 不靠散文。

### 2.2 `cmd = 0`：draw-text-legacy（**冻结**；HUD 不再使用）
本 cmd **逐字节冻结**（含 `%d` 模板），⛔ 不删、不改、不扩：旧 `HUD.BIN` 遇到的是同一个 handler。
新 BIN 用 `cmd=1`（§2.3）+ `cmd=2`（§2.6）替代它；`cmd=0` 的保留只为兼容（删掉它要另开裁决）。
| # | 参数 | 种类 | 取值 / 语义 |
|---|---|---|---|
| 1 | `cmd` | `type 0` | `0` |
| 2 | `tex` | int | 纹理槽（`0x1F8` 建的那张） |
| 3–4 | `x`, `y` | int | 纹理内像素列（行左沿）/ 行（行顶；baseline = `y + ascent`） |
| 5 | `size` | int | 像素字号（`FontEngine` 同界 clamp 1..512） |
| 6 | `color` | int | `color & 0xFFFFFF`；**高 8 位忽略**（不是 alpha）；墨迹 alpha 恒 `0xFF`，整体透明度走 `0x1FB` 的 `set-draw-color-alpha` |
| 7 | `style` | int | 样式位（§2.4）；`cmd=0` / `cmd=2` 有，`cmd=1` **没有** `style` |
| 8–9 | `int0`, `int1` | int | 第 1 / 第 2 个 `%d`（按出现顺序） |
| 10 | `text` | str | 文本源（§3.2），编码由 `style` bit1 决定 |

### 2.3 `cmd = 1`：format-text（**已实现**；布局冻结）
把 `text` 的 `%d` 模板展开成**一行文本**，按 **UTF-8** 写进 `dst` 指向的 **28 B local string 记录**
（`ui/guest_string.h` 的 `writeGuestStringRecord`）。**只做格式化**：⛔ 不读 `tex` / 不碰纹理 / 不碰像素 /
不碰字体（渲染是 `cmd=2`）。

| # | 参数 | 种类 | 约束 / 语义 |
|---|---|---|---|
| 1 | `cmd` | `type 0` | `1` |
| 2 | `dst` | **str** | 必须 **type 11（local-string）**；5 / 8 / 14 / 2 / 其它 ⇒ `bad_target` |
| 3–4 | `int0`, `int1` | int | 第 1 / 第 2 个 `%d`（按出现顺序） |
| 5–9 | `r0..r4` | int | 保留，**必须 0**；非 0 ⇒ `bad_op` |
| 10 | `text` | **str** | 必须 **type 2（内联 `u"…"` / `"…"`）**；记录 / 数字物化 ⇒ `bad_op` |

- **只接受 type 11**：11 = 本帧 `frame+0x28` 的插件私有池（子帧隔离、帧退出即销毁），写它不碰引擎
  global / 名字池。5/8（global string）的消费者是**引擎**、必须 CP932；14（local string-ptr）常指向
  global 名字记录；2（内联）在脚本体里、只读 ⇒ 5/8/14/2 一律 `bad_target`。将来要写"引擎可见串" ⇒
  **另一个 cmd + 显式 CP932**，⛔ 不给本 cmd 加"按参数猜编码"。
- **编码 = UTF-8（不是 CP932）**：模板是 `u"…"`、`cmd=2` 的 `style=0` 也按 UTF-8 读 ⇒ format→draw
  **逐码位无损**（含全角数字、CP932 编不出的简体字）。写读同一份 `TextEncoding::Utf8`。
- **模板**只走 `buildTextLine` / `applyTemplate`（⛔ 不新增模板引擎）；`%%` / 其它 `%` / 参数不足的行为不变；
  `%d` 仍物化成全角数字（§3.3）⇒ 像素结果与旧 `cmd=0` 一致。
- **长度门**：编码后 > **4096 B**（`kMaxPluginTextBytes`，与读侧同一上限）⇒ `too_long`；
  记录 1 MiB 上限是第二道（`bad_record`）。
- **不写一个字节**：解析 dst → 校验 11 → 读 text → 模板 → UTF-8 → 长度门 → 记录写；前六步全只读，
  第 7 步自身 all-or-nothing（先 alloc 成功才 free 旧块 / 才写字段）⇒ 任一失败时记录 24 B、`_Ptr/_Mysize/
  _Myres`、文本字节全不动（§3.4 失败码）。
- 实现落点：`plugin/plugin_script_format.{h,cpp}`（`FormatError` + `formatTextToRecord`）；
  `cpu.heap` 空 ⇒ **宿主故障一次**（`reportHostError`）、不写。

### 2.4 `cmd=0` 的 style 位
| 位 | 含义 | 说明 |
|---|---|---|
| bit0 | bold | **Std face 无粗体档**（`font.cpp:482-487` 对 `Std` 忽略 bold）⇒ 对 Std 无视觉效果；Host face 有效。HUD 恒 0 |
| bit1 | **AmayuiCN** | 置 1 ⇒ 文本按 **CP932** 解释、face = `FontFace::Host`（Amayui CN）；置 0 ⇒ UTF-8 + `FontFace::Std`（Sarasa SC）。只换解释表与 face，**不换**字号 / 颜色 / 布局公式（三者对两个 face 相同） |
| 其它 | 保留 | 必须 0；非 0 按作者错误静默 no-op |

### 2.5 扩展规则与非法 `cmd`
1. 新任务 ⇒ 在 `0x3F2` 的 cmd 表里加一个 `cmd` 值；⛔ 不新增 opcode 号、⛔ 不改已有 `cmd` 的 argc / 参数种类、⛔ 不重定义已有 `cmd` 的字段。
2. 新 `cmd` 自己声明参数个数、种类、消费顺序和自己的解析器；允许与其它 `cmd` 的 argc 不同。装不下才允许开第二个私有槽
   （显式裁决，不是默认）。
3. **汇编期拒绝**未知 `cmd`、参数个数不对、参数种类不符 ⇒ **报错、不生成 BIN**。`cmd` 是静态 token，运行时不需要
   “猜 argc”；运行时遇到未知 `cmd` 只能是**损坏 / 非法 BIN**，行为不定义（⛔ 不承诺 no-op、写长度槽或 pc 推进）。
4. 汇编器 / 反汇编器 / `plugin-bins` 的 **`cmd → argc / 参数种类` 表**是唯一静态 schema；handler 表是它的镜像（§2.1）。

### 2.6 `cmd = 2`：draw-text（**不做模板**）
形状与 `cmd=0` 逐项相同（`cmd, tex, x, y, size, color, style, r0, r1, text`），但：

- 第 8/9 操作数（`r0` / `r1`）是**保留位、必须 0**；非 0 ⇒ `bad_op`（静默 no-op）。
- **不做模板**：`line = text.text` 原样画；`text` 接受 type 2/5/8/11/14（编码由 `style` bit1 决定）。
- 与 `cmd=0` **共用同一套** `drawScriptText` / 编码 / face / 布局公式；只让 `legacy_template=false`。
  ⛔ 不新增第二套渲染、⛔ 不让 `cmd=2` 调模板引擎。
- 典型用法：`cmd=1` 写 `local-string` 记录（UTF-8）→ `cmd=2` 的 `text` 给 **type 11**、`style=0` 把它画出来。
  ⚠ 格式化记录是 UTF-8，**必须用 `style=0` 的 `cmd=2` 画**；`style=2` 会按 CP932 解 ⇒ 乱码（schema 管不到，
  只能靠文档 + BIN 写法）。

## 3 参数取值：每个 cmd 自己声明种类

shim **自己实现**这两个解析器（⛔ 不调 `sub_41BF50` / `sub_41B640`，⛔ 不碰 scratch `0x55C8E0`）：`Engine = *(0x55E1BC)`；
`cur = *(Engine+0x5D880)`（<40）；`frame = Engine + 0x78*cur`；`body = *(frame+0x00)`、`pc = *(frame+0x04)`。
**每个 `cmd` 的每个参数在 §2 的表里声明为 int 或 str**；解析器按声明选下面的取值器、按自己的顺序消费。
第 n 个操作数（**n 从 1 起**、含 `cmd`）：**`raw_addr = pc + 8n`**（n=1 即 `cmd`，type 在 `raw_addr-4`）、**`raw = *(raw_addr)`**；
★ **type 0/1 读 `raw` 本身**（`0x41BFA0` / `0x41C089`）；**type 2 起才把 `raw` 当索引 / 偏移**。

### 3.1 int 参数——`sub_41BF50` 的取值表
| type | 名字 | 取法 | EA |
|---|---|---|---|
| 0 | 立即数 | **`raw`**（不是 `*(raw)`） | `0x41BFA0` |
| 1 | float | **`bit_cast<float>(raw)`** 截断 | `0x41C089` |
| 2 | 内联串 | `atoi(body + 4*raw)`——**引擎不对这些字节做 XOR 解码**，实际恒 0 | `0x41C097..0x41C0B0` |
| 3 | global-int | `decode(*(*(Engine+0x5D800) + 4*raw))` | `0x41BFDB..0x41C008` |
| 4 | global-float | `*(float*)(*(Engine+0x5D808) + 4*raw)` 截断 | `0x41C0C0` |
| 5 | global-string | 记录（28 B）→ `atoi` | `0x41C0D7` |
| 6 | global-ptr | `decode(**(uint32**)(*(Engine+0x5D818) + 4*raw))` | `0x41BFA9..0x41BFD4` |
| 7 | global-float-ptr | `*(float*)(*(*(Engine+0x5D820)+4*raw))` 截断 | `0x41C166` |
| 8 / 14 | string-ptr | **引擎抛 type 异常** ⇒ 作者错误 | `0x41BF93` 跳 default |
| 9 | local-int | `decode(*(*(frame+0x20) + 4*raw))` | `0x41C00B..0x41C046` |
| 10 | local-float | `*(float*)(*(frame+0x24) + 4*raw)` 截断 | `0x41C104` |
| 11 | local-string | 记录（28 B）→ `atoi` | `0x41C12B` |
| 12 | local-ptr | `decode(**(uint32**)(*(frame+0x2C) + 4*raw))` | `0x41C049..0x41C086` |
| 13 | local-float-ptr | `*(float*)(*(*(frame+0x30)+4*raw))` 截断 | `0x41C17F` |
| 0x8003 | global 数组句柄 | `p = decode(*(*(Engine+0x5D800)+4*raw))`；`p` 空或 `p[1]==p[0]` ⇒ 0，否则 `decode(*(uint32*)p[0])`（首元素） | `0x41C1A6..0x41C209` |
| 0x8009 | local 数组句柄 | 同上，池 = `*(frame+0x20)` | `0x41C241..0x41C2AE` |
| 0x8005/0x800B | — | 抛异常 ⇒ 作者错误 | `0x41C210` 起 |

★ **池里的 int 是编码过的**（本轮最关键的一条）：读 `decode(v) = ROR(key ^ ROL(v,11), 25)`、写 `ROL(key ^ ROR(v,7), 21)`，
`key = *(Engine+0x5EC8C)`（写点 `0x417359`）；读点 `0x41BFB6/0x41BFC5..0x41BFCB`、写点 `0x4103BA..0x4103EA` `已核`。
**立即数与 atoi / float 不编码**。池指针（`0x5D800` 一族、`frame+0x20..0x34`）会被换缓冲（`0x41AAD9`）⇒ 每次现读，⛔ 缓存。

地址一律 `uint64` 算并检查 ≤ `0xFFFFFFFF` 再 `committed`；`raw*4 < kScriptBodyMaxBytes`（`0x01000000`，既有常量）。
**越界是作者错误**：桥接不承诺检测全部越界（P0），只保证不会因 32 位回绕而写进无关内存。

### 3.2 str 参数——`sub_41B640` 的文本表
| type | 取法（`已核` 的跳转表 `0x41B974..0x41B9AC`） |
|---|---|
| 2 | 内联：`body + 4*raw`，逐字节 `b ^ 0xFF` 读到 `0x00`（v4 布局；`assemble.mts:431,433,435`） |
| 5 / 11 | `rec = *(Engine+0x5D810) + 28*raw` / `*(frame+0x28) + 28*raw`（`0x41B77A` / `0x41B885`） |
| 8 / 14 | `rec = *(*(Engine+0x5D828) + 4*raw)` / `*(*(frame+0x34) + 4*raw)`（`0x41B90E` / `0x41B92D`）——**14 = 名字行** |
| 0/3/6/9/12 | int 物化（§3.3） |
| 1/4/10 | float 物化（`%lf`，§3.3） |
| 7/13 | **引擎抛 type 异常** ⇒ 作者错误 |
| 0x8003/5/9/B | 不在文本表 ⇒ 作者错误 |

**记录（28 B）规则**（`0x41B78B`/`0x41B8AD`/`0x41B919`/`0x41B94F` 同一判据）：`capacity = *(uint32*)(rec+0x14)`；
`capacity >= 0x10` ⇒ 数据 = `*(char**)rec`，否则 = `rec`；均 NUL 结尾。长度上限 4096 B（224 px @15 px 远到不了；
超限 = 作者错误、静默 no-op、不截断半个字符）。**解码**：编码由该 `cmd` 的参数表指定；`cmd=0` / `cmd=2` 用 `style` bit1
（0 ⇒ UTF-8：`raster.cpp` 的 `nextCodepoint` 同规则，坏字节 U+FFFD、前进 1 B；1 ⇒ CP932：`core/cp932.h` 的 `cp932ToWide`，坏序列跳 1 B）。**都不打印**。

**写侧（`cmd=1` 的 `dst`）**：`readRecordOperand` 只取**记录地址**（`plugin/plugin_script_operands`；
5/11 = 池基址 + 28*raw，8/14 = 指针池解引用、rec==0 算失败），不解码文本；政策留在调用方 ——
**只接受 type 11**（§2.3）。文本**只接受 type 2**（内联模板），记录 / 数字物化 ⇒ `bad_op`。
编码固定 **UTF-8**（`encodeUtf8`；孤立代理 / > U+10FFFF ⇒ U+FFFD），与 `decodeText(…, Utf8)` 成对往返。

### 3.3 数字物化（`text` 是数字型操作数，或 `%d` 替换）
十进制；int 按 `int32`，float 按 `%lf`（6 位小数，引擎同款）。输出码位：数字 → `U+FF10..U+FF19`（全角）、负号 → `U+FF0D`、
`.` 与指数符号原样。**不声称"与 `0x193` 逐字节一致"**：`0x193` 的加宽还覆盖 `A-Z/a-z/+/#`（`0x41A71A/0x41A734/0x41A749/0x41A756`），
本桥接的数字物化只产出数字与负号。模板里**字面** ASCII 数字**不加宽**；`%d` 按出现顺序吃掉**该 `cmd` 声明的** `int0`、`int1`
（`cmd=0` / `cmd=2` 即上表两个槽），`%%` = 字面 `%`，其它 `%` 序列原样输出（作者错误，不诊断）。

★ **格式化只在 `cmd=1`**：`cmd=1` 把模板展开成 UTF-8 写进 local string 记录；`cmd=2` **不做模板**
（`line = text.text`，记录里出现 `%d` 就是字面字符）。`cmd=0` 保持旧语义（type 2 才模板）。
`%d` 物化成全角数字后经 UTF-8 往返码位不变 ⇒ `cmd=1` + `cmd=2` 的像素结果与旧 `cmd=0` 一致。

### 3.4 失败分类（P0 收口）
- **结构性作者错误 ⇒ 整条静默 no-op（仍写 S3、可计数、不打印）**：**已定义 `cmd`** 的抛异常 type、样式保留位、
  坏槽 / 非 32bpp、文本超 4096 B、`%d` 参数不足（未知 `cmd` / 参数个数 / 种类在汇编期已拒，见 §2.5）。
- **`cmd=1 format-text` 的失败码**（全部作者错误 ⇒ 静默 no-op；前六步只读 + 记录写 all-or-nothing
  ⇒ 失败时记录与堆都不动）：

  | 码 | 触发 |
  |---|---|
  | `bad_target` | `dst` 不是记录操作数 / 类型 ≠ 11 / 8·14 的 rec == 0 |
  | `bad_op` | `text` 不是 type 2 / 文本读失败 / `%d` 参数不足 / 保留位 ≠ 0 |
  | `too_long` | 编码后 > 4096 B（`kMaxPluginTextBytes`） |
  | `bad_record` | `writeGuestStringRecord` 返回 `BadRecord`（size>cap / cap>1 MiB / cap≥16 但 ptr=0 …） |
  | `out_of_memory` | grow 时 guest 堆 `alloc` 失败 |

  `cpu.heap` 空是**宿主故障**（一次性诊断），不是作者错误 ⇒ 不写。
- **运行时未知 `cmd` = 损坏 / 非法 BIN ⇒ 行为不定义**：⛔ 不承诺 no-op、S3 或 pc 推进。
- **单字级降级 ⇒ 照画、继续整行、不打印**：坏 UTF-8（U+FFFD、前进 1 B）、坏 CP932（跳 1 B）、缺字（`.notdef`）。
  **不是作者错误、不 no-op**——名字行里一个 Amayui CN 没有的字不能让整行消失（旧 stock `0x204` 也照画）。
- **宿主不变量故障 ⇒ 一次性诊断**：`cpu.mem`/`cpu.fonts` 为空、Engine 读不到、帧记录未提交、表项写失败（可打一行或停）。
- **需求单 `:23` 的冲突已裁决**：`data/requirements/01M98EPG7NBC2Q4JPKFHKSC2WB.md:23`「非法 UTF-8 / 非 BMP ⇒ U+FFFD + 一次 warn」
  与 P0（不 warn）冲突 ⇒ **按 P0**：替换字符可以照画、但**不打印**；该行属旧机制表述。

## 4 shim 实现边界（复用 `0x3F0` POC 的哪部分）

**原样保留**（`plugin/plugin_opcode.cpp` 已证）：① 桩 EA 由 `addRuntime` 发号（⛔ 字面量）；② 惰性 patch
`Engine+0xA509C+4*opcode`，被重填则重写 + 计数（§6 S0）——**`0x3F0` 的 `pluginTextOpcodeProbe` 原样保留**，
`0x3F2` **另加**一个 probe（或把状态改成 per-opcode 表）；两个表项各自独立，POC 不被新产品槽覆盖；③ 帧记录 / `cur` / `pc` 取法，**先写长度槽再解析参数**；
④ 纹理对象：`wrapper = *(Engine+0x592E8+4*slot)` → `object = *(wrapper+0x40C)`；`wrapper == 0` 时退回槽数组
`*(Engine+0x5C740+4*slot)`（都 0 才失败）；⑤ `textureInfo` → `bpp == 32` 才写、`coverage >= 128` 才落笔
（`raster.cpp:149`）、写后 `markTextureContentUnknown`；⑥ 一次性诊断改 `LIFT_PLUGIN_OPCODE_TRACE=1` 才输出。

**一般化**：`drawFixedText` → `drawText`；入口 `switch (cmd)` 到该 `cmd` 的解析器，解析器先写自己的长度槽，再按自己的
参数表取 `int` / `str`；数字物化 + 模板替换抽成**一个**函数（`cmd=1` 复用）。**`0x3F0` POC 与 fork 无关，独立保留**。
**明确不做**：⛔ 调 `0x204` 链（`sub_456710`/`sub_471180`/`sub_46F2D0`）、`sub_41BF50`/`sub_41B640`；⛔ 碰引擎 `Font`/DC/缓存/scratch/绘制项；
⛔ create/release 纹理、不 `LockRect`。

## 5 字体与样式

- `style` bit1 = 0：`FontFace::Std`（`LIFT_STD_FONT_PATH` = Sarasa SC）；bit1 = 1：`FontFace::Host`（Amayui CN）。度量 / 字形只用
  `FontEngine::metrics`/`glyph`（`font.h:257/270`）+ `raster.cpp:125-156` 的公式：`baseline = y + ascent`、
  `ink_x = pen + origin_x`、`ink_y = baseline - origin_y`、`pen += advance`、`coverage >= 128`；`origin_y` 已含宿主基线补偿。
- `Std` 不可用：只查一次 `fontFileAvailable(Std)`（`font.h:283`）；缺失 ⇒ 退回 `Host` 继续画（**不冒充成功**），启动打一行
  `[font] std face: family=… path=…`。**不做产品级硬检查**：字体缺失 / 缺字 / 坏编码都不阻断启动、不逐字符诊断。
- 需求单 `:22`「逐字形缓存必须保留」：桥接用**宿主** `FontEngine` 的每字缓存；游戏 `0x204`/ADV 仍用引擎缓存，互不影响。

## 6 副作用合同

| # | 写什么 | 具体 | 何时 / 生命周期 | 谁能观察 |
|---|---|---|---|---|
| S0 | **handler 表项** | `Engine+0xA509C+4*0x3F2 = 桩 EA`（**`0x3F0` POC 的表项是诊断项，不计入产品四项**，两表项各自独立） | 安装时写；**每块边界读+比较，被重填即重写并计数**（用正确性换成本：每块一次 guest 读；若将来有读数证明重填只发生在脚本装载点，可降为"装载点比较 + 平时只读 bool"）；幂等 | 派发器 `0x412843`（guest 只经派发可见） |
| S1 | 纹理像素 | 每个字形 ink 矩形 ∩ 纹理矩形；`coverage >= 128` 的像素写 `(color & 0xFFFFFF) \| 0xFF000000`；**不擦除、不填底、无混合、无 AA** | 每次成功 draw；直到纹理被 `0x1F8` 重建 / `0x20B` 覆盖 / 释放 | GPU 上传、guest `LockRect` 回读、`0x1FB` blit |
| S2 | 纹理内容版本 | `markTextureContentUnknown(tex.state)`：`version` / `write_version` / `prev_write_version` 置 0 + 该 serial 的 mip 链 `valid=false`（`d3d9.cpp:2586-2606`）；后端退回**内容哈希**，**不承诺立即重传** | 本次 draw **写过 ≥1 像素**就写（即使随后某个字形失败） | 纹理上传缓存、`TextureInfo::version` 读者 |
| S3 | **指令长度槽** | **由当前 `cmd` 的解析器写 `1+2*argc(cmd)`**：三个 cmd 的 `argc` 都是 10 ⇒ `*(frame+0x60) = 21`（`frame+0x60` = `Engine+0x5D8F4+0x78*cur`） | **定位到帧记录、读完 `pc`、进入该 `cmd` 解析器后立刻写**，早于参数解析 / 绘制失败 | 派发器 `0x41346D..0x413487`（`pc += size*4`） |
| S4 | **本帧 local string 记录**（仅 `cmd=1`） | `dst`（type 11）的 `_Ptr/_Mysize/_Myres` + 文本字节 + NUL；grow 时同一 guest 堆 `alloc`/`free`（`ui/guest_string.h`，EA `0x40C2D6`·`0x40B57F` 一族） | 每次成功 format；记录属于本帧（子帧隔离、帧退出由引擎析构） | 同一帧里后续 `cmd=2`（type 11）读到它；`ui/guest_string.h` 的读侧 |

**调用方不变量**：S1 不擦除 ⇒ 文本可能变短时，调用方须先在同一矩形 `0x20B` 填满（HUD 在 `HUD.asm.txt:160` 每批都填）。

**⛔ 不写**（`已核` 写点；旧 `0x204` 链的持久副作用，本桥接一项都不碰）：

| 字段 | 写点 | 说明 |
|---|---|---|
| `Font+0x35598` | `0x456766` | 永不恢复；影响同帧后续文本的字体 / blank / 高度源 |
| DC 当前字体 ← `Font+0x43C` | `0x456787`（`SelectObject`） | 不恢复；`+0x444` 保存槽同样不碰 |
| 字形缓存 `+0x588`/`+0x4DC4`/`+0x4DC8`/`+0x0DC4`/`+0x31584`；bitmap 支 `+0x3147C`/`+0x580`/`+0x584` | `0x471594`/`0x471782`/`0x46F5C3`/`0x471878`/`0x471892`/`0x4717A8`/`0x46F434`/`0x46F468` | 环 / 计数 / 度量数组 |
| 全局 scratch `0x55C8E0` / `0x55C8D4` / `0x55C8D8` | `0x41B6E0` 等 | `sub_41B640` 的单缓冲，不可重入 |
| 绘制项表 / 纹理 create·release | 只由 `0x1FB` 写 | |
| 纹理锁 `mgr+0xB648` / `[mgr+0x758+slot*20]` | `0x4A38F0` / `0x4A3966` / `0x4A39A4` | 不 Lock / 不 Unlock |
| `+0x55C` / `+0x313D0` / `+0x313D8` | — | 本链**连读都不读** |

> 逐字段工作笔记在 `.tmp/utf8-text-design/02b-204-side-effects.md`（gitignored）；**上表的 EA 才是可入库的锚**。

**失败路径**：**已定义 `cmd`** 的作者错误一律静默 no-op（§3.4）且**仍写 S3**；已写过像素的失败路径**必须 mark**；
`cmd=1` 的作者错误**不改 S4**（前六步只读 + 记录写 all-or-nothing），`cpu.heap` 空是宿主故障（一次诊断、不写）；
帧记录 / Engine 不可读 ⇒ 宿主故障（S3 也不写，VM 无法推进——不是可 no-op 的作者错误）。运行时未知 `cmd`
（= 损坏 BIN）行为不定义（§2.5-3），不承诺 S3。

## 7 变换、`0x1FB` 与 HUD 作者合同

```
脚本算 y（bandY + 4 + line*18）
  → 带 %d 的整行：plugin-op cmd=1 写进 local-string 0（UTF-8，不碰纹理）
  → plugin-op cmd=2 写进槽 41 的纹理（纹理内像素；不做模板）
  → set-draw-color-alpha → 0x1FB 键=0x10C00+slot、dst = 场景坐标 700601/700602
  → FIELD 相机键窗（< 0x10D88）→ UI（0x11170 之上）
```

文本**在纹理里**，所以"跟随目标 UI 元素的变换"由 `0x1FB` + 相机键带完成；⛔ 不做 D3D filter、⛔ 不改采样器。
每批重注册（不是每帧重建）。

**HUD 的全部文本调用点（7 条静态指令：`cmd=1` ×2 + `cmd=2` ×5；`plugin-op` 后第一个操作数恒为 `cmd`；
`f` = 15 px，`ffffff` = 白，`local-string 0` = 格式化缓冲）**

★ **行序（2026-12-10 用户口径）**：**line 0 = 回合信息行**（`1 / 10, 1 回合后`），line 1..n = 候选单位名（≤ 3）。
`y = bandY + 4`（信息行）/ `bandY + 4 + line*18`（名字行，line 从 **1** 起）。

| # | 行 | 指令 |
|---|---|---|
| 1 | 名字（CP932 → Amayui CN，`style=2`，x = 8，line 1..n） | `plugin-op 2 29 8 (local-int f) f ffffff 2 0 0 (local-string-ptr 0)` |
| 2 | 信息行 第一段 format（`spawned / cap`） | `plugin-op 1 (local-string 0) (local-int 8) (local-int 9) 0 0 0 0 0 u"%d / %d"` |
| 3 | 信息行 第一段 draw（x = 8，y = bandY+4） | `plugin-op 2 29 8 (local-int f) f ffffff 0 0 0 (local-string 0)` |
| 4 | 信息行 第二段 · B（本回合，x = x2） | `plugin-op 2 29 (local-int 11) (local-int f) f ffffff 0 0 0 u", 本回合"` |
| 5 | 信息行 第二段 · C format（n 回合后） | `plugin-op 1 (local-string 0) (local-int d) 0 0 0 0 0 0 u", %d 回合后"` |
| 6 | 信息行 第二段 · C draw（x = x2） | `plugin-op 2 29 (local-int 11) (local-int f) f ffffff 0 0 0 (local-string 0)` |
| 7 | 信息行 第二段 · A（已达上限，x = x2） | `plugin-op 2 29 (local-int 11) (local-int f) f ffffff 0 0 0 u", 已达上限"` |

- **信息行**：旧"数量行 + 下次行"合成**同一 y 的一行** —— `1 / 10, 1 回合后`（且在最上面）。
  第一段 = `cmd=1` 写 `local-string 0` + `cmd=2` 画它；第二段（同一 y、x = x2）三选一，
  只有带 `%d` 的 `, %d 回合后` 需要 `cmd=1`，`, 本回合` / `, 已达上限` 直接 `cmd=2`。
  两段都在 x 方向上各自画一次（宿主 S1 只写墨迹、不擦除 ⇒ 同一条纹理上两段互不干扰）。
  第二段自带 `", "` ⇒ 不额外留空格。⚠ 格式化记录是 **UTF-8** ⇒ 必须用 `style=0` 的 `cmd=2` 画。
- **x2（第二段的 x）按位数估算**：`x2 = 0x27 + 9 * (digits(spawned) + digits(cap))`（= `39 + 9n`）。
  `0x27`（39）= 左沿 8 + 第一段里 `" / "` 三个 ASCII 的 27（3 × 9）+ **4 px 间隙**。
  `size = 15` 下 ASCII 的**实测**平均宽 ≈ **9.4 px/字**（2026-12-10 SAVE24 帧 `frame-0139`：面板左沿 490、
  文字 x = 8 ⇒ `"1 / 10"` 的墨迹 502..552 ≈ 56 px / 6 字；同一行 CJK 步进 15 px = 1 em）。
  位数由 BIN 里的 `label_0000e000` 子程序数（`0x8F call` / `0x05 ret`，同帧）。⛔ 不用固定 x：`cap` 的位数会变。
  ⚠ 4 px 间隙是必须的：数字墨迹几乎顶满 advance，`x2` 正好等于宽度时逗号会压到最后一位数字上。
- **面板高**：`h = (n + 1) * 18 + 8`（n = 名字行数；1 行信息 + n 行名字）。
- **底色 alpha**：`i20b … 99 101820`（0x99/255 ≈ 60% 不透明 = **请求**）。alpha 是 `0x20B` 的**独立操作数**
  （颜色高 8 位置 1），文字墨迹由宿主写成 `0xFF` ⇒ 同一张纹理上是"半透明底 + 不透明字"。
  ★ 2026-12-10 SAVE24 帧实测：面板内避开文字处 ≈(75,32,38)、紧邻外侧地形 ≈(140,35,47)、文字 `(255,255,255)`
  ⇒ 按 `a*src+(1-a)*terrain` 反解 a ≈ 0.52(R)/0.60(B)（≈ 60%），字**不透明白**。
  ⚠ `0x20B` 的**像素结果**在 spec 里属残差（只规定"交给填充入口"）⇒ 这半透明不是逐像素合同，观感由视觉验收判。
  ⛔ 不用 `set-draw-color-alpha` 的整项透明度（那会连文字一起变淡）。
- **存在门**：槽号护栏之后读 `50ff9f[slot]`，**`(flags & 6) == 6` 才画**，否则 `exit`（`and 6` / `eq 6` / `jcc`）。
  · **bit1 = 0** ⇒ 该点位**已消耗**（`3e2a0[b222][slot] >= 5111ac[type]` ⇒ `SETOBJ` 不置 bit1）——实测 `flags=0x1`；
  · **bit2 = 0** ⇒ 引擎此刻**画不出**它（动效 alpha 被清零）——**封鎖（ブロック）走这一位**：SAVE24 点 (545,460)
    后 hint 段 `flags 0x7→0x3`（bit1 仍 1、`mapState` 仍 0），关掉 hint（确认）才 `0x7→0x1` + `mapState 0→1`。
  ⇒ `0x7` = 还存在；`0x3` / `0x1` 都 `exit`。依据 `../03-emulator/scripts/FIELD.md` §④/§⑦；⛔ 不写 `50ff9f`。
- 名字行保留 `lookup-array (local-string-ptr 0) (global-string 17ab6) (local-int 7)` 取记录地址——**type 14 直接可用**（`cmd=2` 不做模板）。
- **删**：`i075/76/77`、`draw-string` 名字行、`set-string`/`concat` 与它们依赖的 `0x193` 数字转文本；`local-int f/8/9/d` 原样传。
- **HUD 用 type 2 / type 14 / type 11**：type 2 = 内联标签 / `%d` 模板（`cmd=1` 的 `text`、`cmd=2` 的静态标签）；
  type 14 = 名字记录；type 11 = `local-string 0`（`cmd=1` 的 `dst`、`cmd=2` 的 `text`）。
  §3.2 的 int / float 物化是**通用解析器能力**，不是 HUD 合同（`u""` 占位留 1 B + U8HDR）。
- 验收（用户 2026-12-08 裁决）：**文字能出现**、名字字形来自 Amayui CN、字号 / 颜色用 HUD 参数（`size=15`、`color=0xFFFFFF`）。
  ⛔ 不与 stock `0x204` 做像素对比、⛔ 不要求 SAVE20/22 截图对比；副色 `i077` / AA 无等价物属**可接受**（HUD 是额外页面）。

证据：`HUD.asm.txt:92-97,112-115,155-160,186-193,200-229,231-251,256-260` `已核`；键带 / dst 见
[plugin-script-bins.md](plugin-script-bins.md) §2.5。

## 8 AOT-only 与迁移序列

- **号 / 挂点**：`0x3F2`（当日实测 941 视图 `i3f2` 命中 **0**；`instruction-set.json` 无此号；`<0x400`，`0x412836`）；
  `Engine+0xA509C+4*0x3F2`（`0x412843`）`已核`。**登记**：`addRuntime("plugin-script","PluginOp",…)` 发桩 EA（**追加**在既有
  shim 之后 ⇒ 既有 trace 顺序不变）；`pluginOpcodeProbe`（`aot_run.cpp:861` 块边界）安装 / 重写表项。
- **AOT-only**：模块只被 AOT 臂引用；真机没有这条 handler ⇒ 遇到 `0x3F2` 走 default（异常）。
- **长度 / schema 的判定面**：长度不是 opcode 的硬编码属性，是 handler 按 `cmd` 写出的；**汇编器是 `cmd` schema 的唯一
  静态真源**，handler 表必须与它一致（§2.1）。不一致是缺陷（不是兼容性差异），由 §2.1 的构建期脚本 / CTest 逐项比对兜住。

**迁移序列（顺序即安全；⛔ 不要跳步）** —— **状态（2026-12-10）：步骤 1–6 + `cmd=1` / `cmd=2` 迁移全部实现**；
HUD = §7 的 7 条静态 `plugin-op`（`cmd=1` ×2 + `cmd=2` ×5），`cmd=0` 冻结。起点是**fork 已退役的现状**
（HUD 曾还原成 stock `0x204`/CP932、无 `draw-utf8`，`0x3f1` 条目已删），所以**没有"暂留 `0x3f1`"**这一步：

1. `tools/plugin-bins.mjs`：HUD 条目**已追加** `0x3f2` 与一张 **`cmd → argc / 参数种类` 表**（3 行：`0/1/2`，argc 全 10；
   汇编器读到 `cmd` 后按表校验参数，**未知 `cmd` / 个数或种类不符在汇编期报错、不生成 BIN**）。
   走 per-entry `cmdSchema`（`OpcodeDef.argc` 仍是固定值，`asm/opcodes.mts:42-49`）；三个 cmd 都用满 10 ⇒
   不需要 per-cmd argc（per-cmd 不同 argc 仍是将来能力）。
2. AOT 侧**已实装** `0x3F2` shim + 桩 + 表项 patch；handler 的 cmd 表**镜像**步骤 1 的表（0 = legacy 冻结 /
   1 = format-text / 2 = draw-text）；**`0x3F0` 的 `pluginTextOpcodeProbe` 保留**（POC 继续 patch 自己的表项，
   `plugin-text-probe.ts` 不动）——两个 probe 并存或改成 per-opcode 表，⛔ 不要让新产品槽的 probe 替换它。
3. `HUD.asm.txt` **已改成** §7 的七条指令（2026-12-08 五条 → 2026-12-10 七条）；删 `i075/76/77`、`concat`/`set-string`、名字的 `draw-string`。
4. `node tools/plugin-bins.mjs HUD`（往返自检）**已通过** → 端到端三行验收**已通过**（2026-12-08，SAVE20/22；⚠ 只判文字出现，⛔ 不做像素对比）。
5. **已完成（2026-12-08 退役轮，§9）**：`0x3f1` 条目与 HUD 的 `draw-utf8` / fork 调用点已删、`HUD.asm.txt` 已还原成 stock；整套 fork 退役按 §9 独立执行，**不是本桥接的实现步骤**。
6. 汇编器夹具 `packages/age-format/test/asm-utf8.test.mjs:39-43` 的 `0x3F0 argc 5` 是**夹具不是产品 ABI**：**已换成 `0x3FE`**（2026-12-08；保留 `0x3F0` 在夹具里"非产品 ABI"的语义，避免第三个 argc），并改注释与期望偏移 / 哈希。

## 9 整套 fork 能力退役（**已执行** · 2026-12-08）

用户 2026-12-08 裁决：**拆除原有的 fork 能力，功能过于危险和复杂**。⇒ 退役的是**整套 fork**（P1 原型也删），
**不是"只删 P2 文本 fork"**；不保留 `clone/block/call/insn/region/opcode` 通用机制，也不保留任何 fork 夹具。
**执行读数**（`.tmp/fork-removal/exec-report.md`；独立复核 `review.md`）：**29 删 / 12 改 / 2 还原**；具名 pattern
（`--fork` / `lift_fork` / `fork.txt` / `draw-utf8` / `0x3F1` / `aot-fork`）在代码 / 构建 / 测试 / 脚本 / 两份当前 README 上**零命中**；`git diff --stat` = 15 路径（6 D + 9 M）、+26/−964。

| 面 | 已执行 |
|---|---|
| 清单 | `apps/emulator-lift/aot/fork.txt`（P1 原型 `clone dst=0x7FFEF100 src=0x00409FF0` + P2 的 clone / block / call / insn / region / opcode 条目，整份）**已删** |
| 执行 | `src/aot/lift_fork.{h,cpp}`、`lift_fork_font.{h,cpp}`、`lift_fork_text.cpp` **已删**；`aot_host.cpp` / `aot_run.cpp` / `core/image.h` 的 fork 钩子 / 字段 / include **已删**（三者终态与 HEAD 逐字节相同） |
| 生成器 | `src/gen/lift_gen.cpp` / `lift_gen_emit.{h,cpp}` 的 fork 清单解析、派生副本、块替换、`region` / 私有 opcode 发射与 fork 统计、`lift-gen` 的 `--fork` **已删**；普通块发射 / GPR-SSA / CFG / `--pin` / `--table` 原样 |
| 构建 | 顶层 / `src` / `src/gen` 三个 `CMakeLists.txt` 的 fork 源文件、target、CTest 与 `LIFT_AOT_FORK` **已删**；`region-layout` target / CTest 保留 |
| 测试 / 夹具 | `tests/fork_clone.cpp`、`fork_ops.cpp`、`fork_utf8.cpp`、`cmake/fork_reject.cmake`、`ir/fork_*`（含 14 个 reject 夹具）**已删**。⛔ **`tests/region_layout.cpp` 不是整份删除**：HEAD 已有通用 winmm ⑦/⑧ 布局守卫与 `region-layout` CTest（需求单 `data/requirements/01M7WTVBD26FT8G2B14BR19CQN.md` 锚），本次**只删 fork 子用例、保留文件与 CTest**（连同 `HUD.asm.txt` 一起**还原到 HEAD**，不是删除） |
| 工具 / 脚本 | `tools/plugin-bins.mjs` 的 HUD `extraOpcodes` 里的 `0x3f1` 条目（及其 `aot/fork.txt` 注释）**已删**；`HUD.asm.txt` 已还原到 HEAD（stock `0x204`/CP932） |
| 文档 | `docs/03-emulator/aot-fork.md`（整篇）**已删**；`docs/03-emulator/README.md` 的地图行**已删**；`docs/03-emulator/p2-204/**` 只作历史，⛔ 不再作为实现依据 |

**执行顺序（已完成）**：先删测试 / 夹具与 CMake 条目（每步保持可配置），再删生成器与执行侧，最后删 `aot/fork.txt` 与文档；⛔ 不要先删清单却留着生成器入口（会变成"读不到文件但代码还在"的假能力）。

**保留（不属于 fork）**：`0x3F0` POC（`plugin/plugin_opcode.cpp`、`pluginTextOpcodeProbe`、`plugin-text-probe.ts`）——它是宿主 shim 的**独立诊断**，不依赖 fork；`0x1F8` / `0x1FB` / `0x20B` / `set-draw-color-alpha`；U8HDR / `u"…"` / `0x1A7`（工具层自描述，handler 只写长度 3，无运行期副作用）。
**`extraOpcodes` 机制保留；`0x3F2` 已按 per-entry `cmdSchema` 落地（3 行：0/1/2，`OpcodeDef.argc` 仍是固定值 10）**：
汇编侧静态表与 handler 表互为镜像（§2.1）；per-cmd 不同 argc 仍是**增量能力**（§8-1），本轮不需要。

**为什么整套退役**：`0x3F2` 桥接由宿主直接出像素，不再需要"派生副本 + 改写"；通用 fork 的清单 / 生成器 / 私有 opcode / 测试面维护成本高、失效面大，且没有剩余产品路径依赖它。退役后 `0x3F2` 的失败路径只有 §3.4 两类，不再有"fork 是否接对"这一维。

## 10 需求单受影响条款（**已由独立步骤 `req-update` 更新**：fork 退役 + 桥接设计；下表按更新后的行号记对应关系）

| 需求单行 | 旧表述 | 现状（req-update 后） |
|---|---|---|
| `:11-13` | 名字行"透传引擎文本（CP932 / Amayui CN）" | 机制改为桥接 `style` bit1（face 仍是 Amayui CN），可见行为不变 |
| `:20-23` | 数字全角；`:21` 字号/字重/颜色沿用 HUD 状态；`:22` 逐字形缓存；`:23` U+FFFD + 一次 warn | `:20` 由宿主物化；`:21` 机制改为 `cmd=0` 参数（`size=15`/`color=0xFFFFFF`/`style=0`），**可见值不变**；`:22` 改为"宿主缓存 + 引擎缓存并存"；`:23` 按 P0（不 warn） |
| `:26-31`（原 `:28-37`） | 0x3F1 + fork "已落地并验证"（18/18、194 checks） | **fork 已退役（§9）；桥接已实现（2026-12-08，`c87f8cf5`；设计见本稿）**（`:28` 退役读数 · `:30` 的旧状态表述已过时） |
| `:33-40` | 新增的桥接裁决（`0x3F2` + `cmd` 分发、`p5` 只属 `cmd=0`、shim 只写像素 / mark / 长度槽、作者错误静默、fork 不是设计来源） | 与本稿 §2 / §3.4 / §6 一致；无需再改 |
| `:42-47` | 未闭环：数字乱码 / 端到端 / 旧 32 B key、13 改写、`0x3F1`、`aot-fork.md` | 数字乱码由宿主 `%d` 消解；端到端 = 新桥接"文字能出现"验收（⛔ 不做像素对比）；旧路径见 §9 已退役 |
| `:49-53`（原 `:64`） | `repo:docs/03-emulator/aot-fork.md`（文件已删） | 已改指 `repo:docs/03-emulator/utf8-text-bridge-design.md`（现 `:52`） |

**字体随包 / 名字像素一致性**：用户裁决＝**后续分发验证 / 不在本设计**（不是本设计的验收条款）。

**已做**：旧稿第 2 行已加 `SUPERSEDED` banner（真正相反的是**产品路径**：旧稿把引擎文本管线当产品、`0x3F0` 只作诊断；新稿把宿主直绘 `0x3F2` 当产品——`0x3F0` 在两稿里都是诊断）。**仍未做（不在本文授权范围）**：`docs/03-emulator/README.md` 的 §0 地图加入本文；`02b` 工作笔记移进 `docs/03-emulator/p2-204/`（本文 §6 已内联 EA 锚，不依赖它）。

## 11 开放问题与待核

### 11.1 开放问题
（无。`cmd=1 format-text` 已于 2026-12-10 实现：可写的 guest 缓冲来源 = **本帧 type 11 local string 记录**
（`frame+0x28` 的插件私有池），布局按 §2.3 冻结。）
**运行时未知 `cmd`**：有效 BIN 里不存在（汇编期已拒）；设计上明确**不定义**损坏 BIN 的行为，不是待补的开放项。

**范围外（用户 2026-12-08 裁决，不在本设计）**：分发时的 Std 字体随包 / 许可——后续分发时验证，上位插件 UI 已在用它；
名字行的 FreeType vs GDI/GGO 像素差异——**不要求一致**，只要文字出现。

### 11.2 待核（实现期验证，不影响 ABI）
- **文字已上屏（已验证，2026-12-08）**：`--game-dir links/install`（中文资源）下，SAVE20 初始 = `木精由伊奇利` /
  `出 1 / 上限 3` / `次: 3 回合`；SAVE22 cap（第 8 回合 b236=8）= `木精由伊奇利` / `出 3 / 上限 3` / `已达上限`；
  截图在 `.tmp/vortex-hud-e2e-cn/frames-cn/`（过程产物，不入库）；为 SAVE22 建的临时路由已删除。
- handler 表是否会被引擎重填（S0 每块比较是兜底；若长跑计数恒 0，可降为"装载点比较 + 平时只读 bool"）。
- 4096 B 文本上限对"一行 224 px @15 px"之外的新用法是否够。

## 12 证据

**已核**

- 派发：`0x412836 cmp eax,400h` / `0x412841 mov ecx,esi` / `0x412843 mov edx,[esi+eax*4+0A509Ch]; call edx; jmp 0x41346D`。
- 指令长：`0x41346D..0x413487`（`size=[frame+0x60]`）；`0x1F8` 写 9（`0x422C31`）、`0x1FB` 写 `0x11`（`0x422E91`）、`0x1A7` 写 3（`0x4191BD`）。
- int 取值表（type→EA）：0 `0x41BFA0` · 1 `0x41C089` · 2 `0x41C097..0x41C0B0` · 3 `0x41BFDB` · 4 `0x41C0C0` ·
  5 `0x41C0D7` · 6 `0x41BFA9` · 7 `0x41C166` · 9 `0x41C00B` · 10 `0x41C104` · 11 `0x41C12B` · 12 `0x41C049` ·
  13 `0x41C17F`；default 抛异常 `0x41BF93`。
- int 编码：读 `0x41BFB6` + `0x41BFC5..0x41BFCB`（rol 11 / xor key / ror 25）；写 `0x4103BA..0x4103EA`（ror 7 / xor / rol 21）；key 初始化 `0x417359`；池指针换缓冲 `0x41AAD9`。
- 文本表：跳转表 `0x41B974..0x41B9AC`；case 2 `0x41B6AB..0x41B6F4`、5 `0x41B77A`、8 `0x41B90E`、11 `0x41B885`、
  14 `0x41B92D..0x41B959`；记录判据 `[rec+0x14] >= 0x10`（同四处）。数字加宽：`0x41A708`(`-`)、`0x41A71A/0x41A721`
  (`0-9`,`A-Z`)、`0x41A734/0x41A73B`(`a-z`)、`0x41A749`(`+`)、`0x41A756`(`#`)；int 物化 `0x41B682..0x41B697`。
- 纹理：wrapper `Engine+0x4ED10+0xA5D8` → `+0x40C`；`d3d9.h:623-666`；`markTextureContentUnknown` 写集 `d3d9.cpp:2586-2606`、
  `d3d9.h:886`。字体：`font.h:257/270/283`；`raster.cpp:125-156`；`font.cpp:482-487`。
- **记录写（`cmd=1` 的唯一写落点）**：`ui/guest_string.h` 的 EA 锚 —— 不 grow 的 assign `0x40C2D6`
  （`_memcpy`）/`0x40C2E2`（size）/`0x40C2E9`·`0x40C2F6`（NUL）；grow `0x40B57F`（`alloc(cap+1)`）/`0x40B5E2`
  （拷旧）/`0x40B5F6`（`delete` 旧）/`0x40B606`·`0x40B609`（cap / size）；SSO 判据 `0x41C0D7`
  （`cmp [+0x14],10h / jb`）；元素步长 28 `0x415256`/`0x4152A9`；分配器 = 同一 guest 堆（`0x4E7D0D`→`0x4EA519`
  / `0x4EA462`）。
- **实现 / 守卫**：`plugin/plugin_script_format.{h,cpp}`（`FormatError` + `formatTextToRecord`；
  `tests/plugin_script_format.cpp` = CTest `plugin-script-format`）；`plugin/plugin_script_operands.cpp` 的
  `readRecordOperand` / `encodeUtf8`（`tests/plugin_script_text.cpp` = CTest `plugin-script-text`）。
- 工具链：`assemble.mts:262-263`（unknown instruction）、`:431,433,435`（v4 type 2 的 raw / XOR / 填充）、
  `opcodes.mts:135-136`（`4+argc*8`）、`types.mts`（type 名表）、`plugin-bins.mjs` 的 HUD `cmdSchema`（3 行，**已无 `0x3f1`**）；当日实测
  941 视图 `i3f0`/`i3f1`/`i3f2` 命中均 0，`instruction-set.json` 均无这三个号。

**待核**：见 §11.2。
