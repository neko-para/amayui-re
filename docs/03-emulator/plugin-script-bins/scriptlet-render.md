# 用 `tick.scriptletImage` 在目标自己的 draw 之后追加引擎绘制（B 方案评估）

> 只读评估。基线：`main` @ `7e09d804`，macOS arm64，工作树干净；本轮**没有改任何仓库文件**，
> 只写这份 `docs/03-emulator/plugin-script-bins/scriptlet-render.md`。**不评估输入**（用户明确跳过）。
> 证据分三级：**[已证]** = 源码 / spec 规则 / 可复核字节 / 语料计数；**[推测]** = 由已证事实推出的结论；
> **[待运行态]** = 必须有截图 / 读数才能定。锚点：引擎 **EA**、脚本 **pos**；`.c` 行号只作阅读线索。
> 修订口径：按用户 2026-12-07 的补充，评估的是「**在目标自己的绘制指令之后追加**」，不是「任意位置注入」。

---

## 0. 结论（先看这里）

**B = 部分可行。**

- **可做（现有 API，不需改宿主）**：在 `DRAWOBJ.BIN` **pos `0x0C90`**（一条 `0x8C jmp`，在动画
  `draw-texture` pos `0x0BA8` **之后**、且在可见性/alpha 判定之后）用
  `tick.scriptletImage(bytes)` 注入一段**纯绘制 opcode**：`0x1F8 create-texture` + `0x20B` 填充 +
  `0x204/0x205` 文字 + `0x1FB draw-texture`。它和目标**同一个脚本帧 / 同一组 locals / 同一套绘制项消费者**
  （`0x1FB` 只入队，渲染步按绘制键升序画），因此位置、相机、缩放、z-order 都走引擎自己的路径；
  目标不可见（封锁）时 `0x0C90` 根本不执行 ⇒ HUD 自然不重建。
- **做不到（现有 API）**：**任意动态字符串**（单位名 / 自定义标签）。三条路都堵：
  ① `tick.edit.global.set("string", …)` **未实现**（`script_quickjs.cpp:3617` 直接抛，核心
  `writeGlobal` 也显式拒绝字符串，`script_globals.cpp`）；② 内联文本（type 2）的基址是**脚本代码区起点**
  （EA `0x41BF50` 的 `case 2`：`base + 4*raw`），payload 在 arena（`0x39000000`）里，**指不到**；
  ③ 没有「把字节写进字符串记录」的脚本 opcode（`0x192` 的来源只能是已有的串 / 内联 / 数值）。
  ⇒ **要文字（名字/标签），必须加宿主字符串桥**——这是真宿主改动，而且不是白名单级：要处理字符串记录的
  容量 / SSO / 扩容，核心代码注释把它列为「另一风险等级」。
- **次级阻塞**：单条 payload **≤ 500 B**（`kScriptletImageMaxBytes`）、**每拍只能提交一条**
  （入口重定向是**私有单槽** `ScriptletRedirect`：同一次 `on_hits` 的第二次 install ⇒ 回执 `no_slot`，
  ⛔ 不是"最后一次赢"）；`0x75/0x76/0x77/0x78` 是**全局字体对象**的状态，
  没有读回口 ⇒ **改了会漏到同一帧后面的游戏文字**；引擎**没有 measure**，面板只能定尺寸；
  纹理槽 / 绘制键**没有分配 API**，只能靠插件声明常量 + 语料/运行态避碰；headless 下 `0x1F8/0x204`
  这类 GPU 请求是否可用未证。
- **B 并不比 A/C 简单**：它把复杂度从「宿主 sprite join」搬到了「构建期字节 plan + 引擎内部位置/locals/
  全局表 + 键/纹理槽/字体状态」。B 唯一的硬优势是：**shim 完全不观察渲染管线**（原则最干净）；
  代价是插件侧的引擎内部耦合最深、可扩展性最差。
- **用户新增的「after X」入口（§11）**：接口/语义层**成立**，而且比「必须找一条 jmp」更干净
  （X 就是目标自己的 `0x1FB`）。它的**出口**可以完全复用现有尾条 jmp；**唯一的新东西是入口**：
  在「X 执行完、下一条之前」把执行重定向到 arena。★ 但**现有 3 个 probe 点都是 post-fetch**
  （`kScriptDispatchEas = {0x411A6F, 0x41284A, 0x41346B}`；`0x412825` 已读 pc 字段、`0x41282C` 已取 opcode、`0x41284A` 才进 handler）
  ⇒ 在现有 probe 写 `frame+0x04` **太晚**、会把当前指令的操作数读坏；必须在**取 opcode 之前**加
  pre-fetch 派发点（候选 A'，3 个新 EA），或用派发器级 trampoline（候选 B）。这是**AOT/派发点层的宿主改动**，
  比现有 jmp-patch 深一层，但仍是通用能力、不含游戏语义。
  **它不改变文字/字符串桥的结论**：after X 只解决「入口」，不解决「写」。

**最大阻塞点：文字。** 矩形/数字/图标可以用 B 成立；名字/标签要文字桥（宿主改动）。若只接受「数字 HUD」，
B 在现有 API 下就成立；after X 不改变这一点。

---

## 1. 现状：不是「在任意指令后追加」，是「劫持一条 jmp」

### 1.1 宿主判据 [已证]

`tick.scriptlet(ops)` 与 `tick.scriptletImage(bytes)` 共用同一个入口校验
`scriptletEntryRaw`（`apps/emulator-lift/src/host/instr_hook.cpp`）：

- 本拍命中的指令**必须是 `0x8C jmp`**，操作数 1 的 `type == 0`，raw 可读，`body != 0 && pc >= body`；
  否则回执 **`bad_entry`**。
- 入口改写 = 把这条 jmp 的 **raw** 写成 `(slot − body) >>> 2`，载体是**私有单槽重定向**
  `ScriptletRedirect{armed, addr, raw, written}`（`addr = pc+8`；handler 之后应用、下一拍派发前 /
  释放时按 CAS 收回）；payload 尾部由宿主追加 `8C / 0 / <入口原 raw>`（12 B）。
  **payload 执行完由尾条 jmp 回到原目标。**
- ⇒ 语义是「**在 jmp 生效的位置插入一段代码**」：payload 代替 jmp 执行，尾条再执行 jmp 原本要做的事。
  **不是**「在任意指令后面挂一段」，也**不是**只能在指令之前。

### 1.2 `DRAWOBJ` 的 `draw-texture`（pos `0x0BA8`）不能直接注入 [已证]

`dist/install/DRAWOBJ.BIN` 在 pos `0x0BA8` 的字节：

```
ba8: fb 01 00 00  09 00 00 00  09 00 00 00 ...
     = opcode 0x1FB, arg1 type 9(local-int), raw 9
```

`0x1FB ≠ 0x8C` ⇒ 在 `0x0BA8` 上调用 `tick.scriptletImage` 只会得到 **`bad_entry`**。
所以「在 draw-texture 后面追加」只能找**它之后、同帧、同 locals 的一条 jmp**。

### 1.3 追加点：`DRAWOBJ.BIN` pos `0x0C90` [已证]

`DRAWOBJ.BIN` 动画子程序 `0x089C` 的尾部（`.lst`/视图逐条对齐）：

| pos | 指令 | 说明 |
|---|---|---|
| `0x0BA8` | `draw-texture (local-int 9) (local-ptr 1) 0 (local-int 6) (local-ptr 0) (local-ptr 2) (local-int f) (local-int 16)` | **旋涡本体入队**（src/dst 全部来自当拍 locals） |
| `0x0BEC` | `lookup-array-2d (local-ptr 1) (global-int 25c00) (global-int b222) 64 (local-int 5)` | 取本图第 row 行的可见位表 |
| `0x0C18` | `check-bit (local-int 7) (local-ptr 1) (local-int 4)` | 取 (col) 位 |
| `0x0C34` | `jcc (local-int 7) ffffffff label_00000c9c` | **bit == 0 ⇒ 跳到 `0xC9C`** |
| `0x0C50` | `lookup-array (local-ptr 1) (global-int 5110e4) (local-int 1)` | 取该类型的 alpha/模式 |
| `0x0C6C` | `set-draw-color-alpha (local-int 9) (local-ptr 1) ff ffffff` | **可见分支**：把目标设成不透明 |
| **`0x0C90`** | **`jmp label_00000cc0`** | **追加点**（`0xCC0` 是 `ret`） |
| `0x0C9C` | `set-draw-color-alpha (local-int 9) 0 0 ffffff` | **不可见分支**：把目标设成全透明 |
| `0x0CC0` | `ret` | 子程序返回 |

`0x0C90` 的原始字节（实测）：

```
c90: 8c 00 00 00  00 00 00 00  21 03 00 00
     = jmp, type 0, raw 0x321         → target = body(0x3C) + 4*0x321 = 0xCC0
```

⇒ `0x0C90` 满足入口判据；宿主会把 raw 改成 scratch 槽，payload 执行完尾条 jmp 回 `0xCC0`（`ret`）。
**原来的 `draw-texture` 已经在 `0x0BA8` 执行过，完全不需要在 payload 里重编码它。**

★ 一个有用的边界：如果 payload 是**空数组**，宿主写的就是 `8C/0/0x321`——**逐字节等于原指令**。
所以「`scriptletImage([])` 在这里 = 无操作」是验证注入机制本身的最小实验（见 §9 E0）。

### 1.4 时序：handler 先跑，重定向后应用 [已证]

`instrHookProbe` 在**执行本拍指令之前**调用；`tick.scriptlet*` 只**武装**那一个私有单槽重定向
（`instr_hook.cpp` 的 `ScriptletRedirect{armed, addr, raw, written}`），它在 handler 返回之后、
本条指令执行之前应用（probe 的 ⑥），下一拍派发前 / 释放时按 CAS 收回（probe 的 ① /
`scriptletReleaseAll()`）。
⇒ 在 `ctx.at({script:"DRAWOBJ.BIN", pos:0x0C90})` 的 handler 里拿到的是**这条 jmp 执行前**的现场；
handler 里读 `tick.local` 得到的正是 `0x0BA8` 刚算完的那组值。

### 1.5 `0x0C90` 只在「可见」分支到达 [已证，取自静态控制流]

- `0xC34` 的 `jcc` 极性是「**cond == 0 才跳**」（本仓已核过的极性，见 `draw-path.md` §3.2）：
  `local7 == 0` ⇒ 跳到 `0xC9C`（设 alpha 0）⇒ `0xCC0 ret`，**不经过 `0x0C90`**；
  `local7 != 0` ⇒ 落到 `0xC6C`（设不透明）⇒ `0x0C90`。
- `25c00` 是「地图 × 行」的 64 位可见表（`lookup-array-2d 25c00[b222] 64 row` + `check-bit col`），
  旋涡封锁后这条位被清掉 ⇒ 引擎继续提交同一条 sprite、但 `set-draw-color-alpha … 0 0 ffffff`
  （也就是 HUD 现状报告里抓到的 `fact.color=0xffffff` / alpha=0 的来源）。
- ⇒ **在 `0x0C90` 注入的 HUD 只在目标「可见」时重建**；封锁时这条 jmp 不执行，HUD 下一帧不再出现。
  这是 B 相对 A 的一个真实优势：**可见性直接复用引擎的判定，不需要宿主去 join `fact.color/visible`**。
  [待运行态] 用 SAVE21 封锁序列截图确认（见 §9 E4）。

### 1.6 `0x0C90` 当拍的现场 [已证 / 需核 local]

| 数据 | 取法 | 说明 |
|---|---|---|
| 类型 | `tick.local.int(1)` | 旋涡 = 5；也是 `510439[type]` 的下标 |
| 槽号 | `tick.local.int(2)` | 主循环的 50 槽下标（`0x32` 项；`0x70` 循环用的就是它，子程序没写它） |
| 列 / 行 | `tick.local.int(4)` / `int(5)` | 格坐标（`0x0A74` / `0x0B00` 用的就是它们） |
| 句柄 | `tick.local.int(9)` | `0x3A98 + slot`（`0x280` 的 `add`） |
| **dstX / dstY** | `tick.local.int(0x0F)` / `int(0x16)` | **就是 `0x0BA8` 要用的那个屏幕/场景 dst**（`0x0AE4` / `0x0B70`） |
| 纹理槽 | ⚠ `local-ptr 1` 在 `0xC50` 被 `5110e4[type]` **覆盖**了 | 要原纹理槽就重新 `lookup 510439[type]`（或宿主 `ctx.read.global`） |
| 可用的空闲 local | `0x18` / `0x19` | `0x18` 只在 `0x89C` 内用过、之后 dead；`0x19` 全脚本未用；DRAWOBJ `int_count = 0x1A` ⇒ 0..25 |

⇒ **payload 可以直接用 `(local-int 0x0F/0x16)` 作为 HUD 的 dst**，不需要宿主算屏幕坐标，
也不需要读引擎的保留绘制表。这是 B 的第二个真实优势。

### 1.7 但 `tick.scriptlet(ops)` 发不出绘制指令 [已证]

`instrHookScriptletBuild` 的 `switch` 只有四支：`0x55 mov`（global/local）、`0x03 call-script`、
`0x8F call`。没有 `0x1FB` / `0x20B` / `0x204` / `0x1F8`。⇒ 要画东西，**只能用
`tick.scriptletImage(bytes)`**（构建期字节；宿主只校验长度/对齐/落槽/入口/param，**不解析指令流**，
`instr_hook.cpp` 的 `instrHookScriptletImage`）。这是**信任边界**：字节错了宿主不会拦。

---

## 2. 纯色矩形：正确的引擎原语是「纹理填充 + 画纹理」，不是一条全屏矩形指令

### 2.1 `0x1FB draw-texture` [已证 spec]

`data/spec/chapters/60-ops-texture.md`（`CORE-OPS-TEXTURE-DRAW`）：

- 8 个操作数：**1 绘制键、2 纹理 id、3/4 源 left/top、5/6 源宽/高、7/8 两个 int→float 的 dst x/y**。
- 只**入队**；渲染步按绘制键升序消费。
- **源矩形同时是采样区与画出来的跨度（1 : 1 像素对应）**。⇒ **不能用 1×1 白纹理拉成一个大矩形**；
  要多大就得多大的纹理（或走变换，见 §4.2）。

### 2.2 `0x20B` 是「往纹理里填色」，不是「在屏幕上画矩形」 [已证 spec]

`CORE-OPS-FILLTEXTURE`：`纹理编号, x, y, 宽, 高, 透明度, 颜色`；
- 颜色高 8 位被强制置 1（`颜色 ← (颜色 & 0xFFFFFF) | 0xFF000000`），透明度是**另一个操作数**（>255 夹到 255）；
- 夹到**目标纹理自己的逻辑矩形**；对屏幕后缓冲**没有**直接入口。
⇒ 它只能用来给「我们自己的纹理」刷底色，不能当屏幕矩形用。

### 2.3 可用的组合 [已证 spec + 语料]

1. `0x1F8 create-texture`（4 个操作数：纹理 id / 宽 / 高 / 种类）建一张**空白纹理**；
   ★ 空白 = 没有来源文件，**像素内容未定义** ⇒ 必须马上 `0x20B` 刷满，不能依赖初值。
2. `0x20B` 把整张纹理刷成面板底色（例如 `颜色=0x000000, 透明度=0xFF` ⇒ 不透明黑）。
3. `0x204/0x205` 把文字画进这张纹理（§3）。
4. `0x1FB` 把这张纹理按 `(dstX, dstY)` 入队。
5. 想要半透明：`0x203`（绘制项：直接设当前颜色；4 个操作数 `编号, 整数, 透明度, 颜色`）把该项的
   **当前颜色**设成 `alpha=0xB0, RGB=0xFFFFFF`（绘制入口按 D3D9 惯例把本步颜色当调制色；alpha 至少参与调制——
   封锁时 `set-draw-color-alpha … 0` 能让 sprite 消失就是旁证；RGB 是否逐通道调制属平台边界），再 `0x1FB`。
   ⚠ 这条路径是**整张**面板（含文字）一起半透明。
   ★ **底色 alpha 走 `0x20B` 的透明度操作数**（`i20b … 99 101820` ⇒ 底色请求 = `alpha 0x99`）：文字墨迹由宿主
   写成 `0xFF`（`utf8-text-bridge-design.md` §2.2 的 `color` 高 8 位被忽略、墨迹 alpha 恒 `0xFF`）⇒ **同一张纹理上**
   就是"半透明底 + 不透明字"。**HUD 面板现在就是这条路**；⚠ 上面那条限制只针对"用 `0x203` 调整个绘制项"的写法。
   ⚠ `0x20B` 的**像素结果**在 spec 里是**残差**（`CORE-OPS-FILLTEXTURE` 只说"把矩形 + 颜色 + 透明度交给填充入口"）
   ⇒ 这半透明是**请求**，不是逐像素合同；最终观感由视觉验收判。
   ⛔ 不要用 `set-draw-color-alpha` 的整项透明度去调底色的浓淡：那会把文字一起变淡。

**游戏自己就是这么干的**（[已证 语料] `dist/views/data/$1$SC0330.BIN.txt` 附近）：

```
create-texture 48 500 2d0 0      ; 0x1F8：槽 0x48，1280×720，种类 0
i20b 48 0 0 500 2d0 ff 808080    ; 0x20B：整张刷灰（alpha=0xFF）
draw-texture 186a0 48 0 0 500 2d0 0 0   ; 0x1FB：整张画到 (0,0)
```

⇒ 「实心矩形」在引擎里的正确形态 = **自建纹理 + 0x20B 刷 + 0x1FB 画**。这条路径的游戏语料存在
（`create-texture` 1305 处、`i20b` 204 处、`draw-texture` 7084 处），不是我们发明的。

### 2.4 `0x320 create-mesh` 不推荐 [已证 spec + 语料]

`0x320` 能用逐顶点颜色画四边形，但它的 2..8 操作数都是**地址**（9 段逐顶点数组），
需要 8 个指针指向 guest 内存里的数组；payload 在 arena 里，**拿不到「当前槽的绝对地址」**
（slot 是运行期分配的 0x39000000 + i*0x200，插件不知道 i）。而且网格记录自己的纹理绑定在 spec 里
没有落成可用的合同（`RES-32B-MESH-RESOURCE-RELEASE` 等）。⇒ 实现 HUD 不划算。

### 2.5 纹理槽的选择 [已证 语料 + spec]

- `0x23D`（重建批里的释放）**每帧释放纹理槽 42..999**（0..41 不动；`60-ops-texture.md` 的
  `0x216` 条与 `60-ops-wait.md` 的退出清理条都写了）。⇒ HUD 纹理应放在 **0..41**，否则每帧被释放
  （虽然我们本来也会每帧重建，但会多一次释放/重建）。
- 引擎自建/保留：36/37/38（`38` 是引擎离屏目标）；文本层画布 20..29（`0x70` 的 `20 + 层号`）。
- 语料里**字面**用过的低槽：`1, 2, e, 12, 13, 2a, 2b, 3e, 48, 4c..56`。
  ⇒ **0x27/0x28/0x29（39/40/41）在字面语料里未出现**，是候选；`0x2A`（42）已被用，且会被 `0x23D` 释放。
- ⚠ 这只是**字面**扫描；动态槽（`(local-int)` / `(global-int)`）无法静态排除。插件应把槽号作为
  **自己的声明常量**（例如 `0x28`），并在运行态用 A 现成的 element probe 枚举一次确认。

---

## 3. 文字：`0x204` / `0x205` 可用；`0x82` / `0x213` / `0x23B` 不适合

### 3.1 `0x204 draw-string`（离屏文字）[已证 spec]

`60-ops-render.md`（`CORE-OPS-RENDER-TEXT-204`）：

- 4 个操作数：**纹理槽号 / 横坐标 / 纵坐标 / 文本**；把文本**画进纹理槽**（不是屏幕）。
- 字体 / 颜色 / 绘制模式**不是操作数**：来自**引擎唯一的字体对象**（A 支横排；主色/副色；绘制模式默认 1 =
  先画 (1,1) 副色再画主色）；文本按 **Shift-JIS** 解释；进入条件：槽里有纹理对象、只读询问非空、文本非空。
- **单行**，没有自动换行；**没有 measure 接口**；文本要自己排版（多行 = 多次 `0x204` + y 偏移）。
- 文本操作数：字符串族（type 5/8/11/14）给字节串；**数值**给十进制文本；内联文本（type 2）按 body 解码。

### 3.2 `0x205`（数值文本）[已证 spec]

6 个操作数：纹理槽 / x / y / 值 / 格数 / 格式位；把值格式化成十进制画进纹理。
格式位：`0x1` 前导零、`0x2` 居中、`0x4` 左对齐、`0x8` 正号、`0x10/0x20` 零的正负号、
`0x10000` 半角。**这是数字 HUD 的最佳原语**：值可以是 `(local-int …)` / `(global-int …)` /
`(local-ptr …)`（解引用后的 int），不需要宿主把数字拼成字符串。

### 3.3 游戏自己的文字面板 [已证 语料]

`dist/views/data/ALCHEMY.BIN.txt`（附近，`draw-string` / `i205` / `draw-texture` 连用）：

```
create-texture 53 5a 18 0        ; 90×24 的离屏文字纹理
i075 12                          ; 字体字号 12
i076 ffffff                      ; 主色白
i077 ffffff                      ; 副色白
i205 53 e 3 (值) 3 10000         ; 数值：3 格、半角
draw-string 53 29 3 "/"          ; 内联字面 "/"（在脚本 body 里）
i205 53 32 3 (值) 3 10004        ; 第二个数值
draw-texture 3fd 53 0 0 5a 18 1ee 25e   ; 整张 blit 到 (0x1EE,0x25E)
```

⇒ 「创建小纹理 → 设字体 → 数值/文字 → blit」是**游戏 UI 自己每帧/每次更新都在用的模式**。
B 的 HUD 与它同构，这是 B 最有力的可行性证据。

### 3.4 其他文字路径为什么不适合

| opcode | 语料计数 | 结论 |
|---|---|---|
| `0x82`（画已排版的文本记录） | **0 处** | 它读「文本记录向量」，记录由正文追加/排版层产生；HUD 没有现成的记录，且语料里根本没用过 ⇒ 不适合 |
| `0x213` + `0x70/0x71/0x79`（文本层） | `i213` 10 处 | 是 ADV 文本层（10 个全局层槽 0..9）；会改全局 UI 状态、和游戏 ADV 抢层；但它是**唯一**能拿到「`20+层号` 纹理 + 逐字绘制项」的路径。风险高，不建议 HUD 用 |
| `0x23B`（CG 数字条） | 167 处 | 只会画**数字**，且要先 `0x2DA` 登记一条「数字条纹理 + 单字宽/字高/空隙/字距」；需要一张数字图集。**不能画名字/标签** |
| `0x320` mesh | 1691 处 | 见 §2.4：指针数组 + 纹理绑定未定，不适合 |

### 3.5 字体状态的坑（B 的硬伤之一）[已证 spec + 代码]

- `0x75`（字号）、`0x76/0x77`（主/副色）、`0x78`（绘制模式）、`0x2BD`（粗细）、`0x2DB`（对位模式）
  写的是**引擎唯一的字体对象**；`0x204/0x205` 直接读它。**没有读回这些格的插件 API**（`ctx.read` 只有
  global 池；`tick.local` 只有本帧 local）。
- ⇒ payload 一旦设了字号/颜色，就会**漏到同一帧后面的游戏文字**。游戏自己的 UI 是「用之前先设」
  （ALCHEMY 的 `i075/076/077`），所以多数情况下没事；但「多数」不是合同。
- ⇒ 最保守的 HUD 只能**不改**字体状态，用「当前字体」画；字号/颜色不可控。

---

## 4. 定位 / 变换 / z-order

### 4.1 直接用目标的 dst local [已证]

`0x0BA8` 的 dst 就是 `(local-int 0x0F, local-int 0x16)`；`0x0C90` 时这两个 local 仍然有效
（`0x0C50..0x0C6C` 只写 local-ptr 1 和 local 9）。⇒ HUD 的 `0x1FB` 直接用
`(local-int 0x0F)` / `(local-int 0x16)`，再加一个偏移（见下），**不需要** `present.screen`，
也不需要读引擎保留表。

### 4.2 需要的偏移 / 面板尺寸 [已证 spec]

- `0x1FB` 的 dst 是**左上角**（和旋涡的 dst 同一语义）。旋涡是 100×100（`510f59/510fbd[5]=0x64`）。
- 要把面板放到旋涡右侧：`add (local-int 0x18) (local-int 0x0F) 104`（`0x18` 在 `0x0C90` 已 dead），
  然后 `0x1FB` 用 `(local-int 0x18)`。放到上方/下方同理。
- **没有缩放**：`0x1FB` 的源矩形 = 屏幕跨度 1:1 ⇒ 面板纹理必须 ≥ 要显示的尺寸（不做 1×1 拉伸）。

### 4.3 相机会不会跟着？[推测，待运行态]

- `DRAWOBJ` 的 dst 计算（`0x0A74..0x0B8C`）**只用了 col/row 和宽高，没有读 `b22c/b22d`**；
  而 FIELD 拖动写的是 `b22c/b22d`（`scenario-save20-vortex-pan.ts` 的测试写）。
  ⇒ 相机/卷屏一定是在 **`0x1FB` 之后**（消费路径 / 渲染步 / DrawTexture 包装）加的。
- HUD 的 `0x1FB` 与旋涡的 `0x1FB` 走**同一个消费者**（同一个绘制项表、同一个渲染步、同一张场景变换），
  ⇒ **如果相机是在消费者里加的，HUD 会和旋涡一起动**；如果相机是按「对象 key / handle」在别处加的，
  HUD 的 key（`0x3B00+slot`）不在对象 handle 区间，可能不动。
- 取证：用 SAVE20 + `scenario-save20-vortex-pan`（写 `b22c/b22d`）截一张图，HUD 面板必须**仍贴在
  旋涡右上角**；若整体错位 ⇒ 相机不是全局加的，B 需要自己补 `b22c/b22d`（那就退化成「插件算坐标」）。

### 4.4 屏幕固定 / 不旋转？[已证 spec]

`60-ops-texture.md` 的「绘制项的消费者」5.1 + 「显示适配」：

- 纹理编号 **∉ [20,30)** ⇒ 位置**不乘场景缩放、不取整**，并**乘场景视图矩阵**（只缩放、不平移）；
- 纹理编号 **∈ [20,30)** ⇒ 位置 × 场景缩放 + 半上取整，并乘**逆缩放矩阵**（= 屏幕空间那一档）。

⇒ **HUD 的纹理用 `0x28`（∉[20,30)）就是「场景坐标」**：跟着地图缩放/平移，不能保证 1:1 屏幕像素。
要「屏幕固定尺寸/不旋转」只有两条：
1. 用 **20..29** 的槽（文本层画布档）——但那会和 ADV 文本层抢槽，风险高；
2. 用宿主 overlay（A/C）。
⇒ 对「贴在旋涡旁边」的 HUD，场景坐标是**正确**的；对「屏幕左上角固定面板」，B 不是合适的工具。

### 4.5 z-order：绘制键 [已证 spec + 语料]

- 绘制顺序：**按条目键严格升序**；同键平键序 `辅助表 B → 辅助表 A → 网格 → 绘制项`（绘制项最上）。
  ⇒ 键越大越靠后 = 越在上面。
- 语料里的**字面**绘制键：`0x3A98`（对象句柄基址）、`0x3ACA`（地图 chip 句柄基址）、
  再往上最近的是 `0x4E20`；`0x3B00..0x4E1F` 在字面语料里**空**。
- ⇒ 候选键带 **`0x3B00 + slot`（slot 0..49）**：**高于**旋涡的 `0x3A98+slot` / chip 的 `0x3ACA+slot`，
  **低于**下一档 UI（`0x4E20`）⇒ 天然在旋涡之上、在菜单/UI 之下。这正好是 FIELD HUD 想要的层。
- ⚠ 这是**字面**扫描；动态键无法静态排除。碰撞后果很重：`0x1FB` 写的是**和场景对象共用的同一张记录表**，
  键撞上游戏对象就会改它的纹理/矩形/dst/有效位。⇒ 键必须插件声明 + 运行态确认（§9 E6）。

---

## 5. 动态字符串：B 的最大阻塞（必须改宿主）

### 5.1 三条路都堵 [已证 代码 / spec / EA]

1. **`tick.edit.global.set("string", …)` 未实现**：`script_quickjs.cpp:3617` 直接
   `JS_ThrowTypeError("'string' 型 global 本实现未实现")`；核心 `writeGlobal`（`script_globals.cpp`）
   对 `GlobalKind::String` 直接返回 `TypeMismatch`，注释写明「记录级写要容量管理（assign / 扩容 / SSO 两态），
   是另一风险等级；本层不开」。⇒ **插件不能把动态字符串写进 global 串池。**
2. **payload 里放内联字符串（type 2）指不到**：内联文本的基址是**当前帧脚本代码区起点**。
   EA `0x41BF50` 的 `case 2`：`atoi((const char *)(this[30*this[95776]+95781] + 4 * *(_DWORD *)v2))`。
   payload 在 arena（`0x39000000`），不在 DRAWOBJ 的 body 里 ⇒ `body + 4*raw` 到不了。
   ★ 理论上可以用 32 位回绕的 raw 指到 arena，但 raw 需要 `(arena − body)/4`，**body 是运行期才知道的**，
   插件拿不到；而且 payload 里的文本数据会被执行流走到，必须再跳过去——同样需要运行期地址。
   ⇒ 不可行（除非宿主加「把字符串放进 arena 并回填 type-2 raw」的专门支持）。
3. **没有「写字符串记录」的脚本 opcode**：`0x192 set-string` 的来源只能是**已有的串 / 内联文本 / 数值**；
   `0x193` 拼接也只能拼已有的串和数值。它们能把**数字**变成字符串（`"3"`、`"/"`），
   但**生不出标签文字**（"出"、"上限"、"次"、"回合"、"出 3/6" 的静态部分）。

### 5.2 现有条件下能做什么

- **数字 HUD**：`0x205`（值来自 `(local-ptr …)` / `(global-int …)`）+ `0x193/0x192`（数字转串/拼接）
  + 已有的游戏字符串。这是**不需要改宿主**的上限。
- **单位名字 / 标签**：只能：
  1. 找到一个**游戏自己写过的 global string 槽**，内容正好是需要的标签/名字（运行态扫描
     `ctx.read.global.get("string", i)`；池上限未知，扫描成本高、且不保证有）；
  2. 或加宿主字符串桥。

### 5.3 宿主桥的两个选项（都算宿主改动）

| 方案 | 内容 | 风险 / 成本 |
|---|---|---|
| **(a) 实现 `edit.global.set("string")`** | 在 `writeGlobal` 里走「记录级写入原语」：容量够原地写、不够扩容、SSO/堆两态、末尾 NUL | **真实内存安全风险**（写坏记录头 = 内联串前 4 字节/堆指针，静默损坏）；核心注释已经点名；要单独立项 + 守卫 |
| **(b) `scriptletImage` 增加「字符串参数」** | 宿主把 CP932 文本写进 arena 的一段数据区，回填某个 type-2 raw / 或回填一个 global-string 槽 | 更专门；需要定 arena 内的数据布局、和 payload 的执行流隔开（代码后/前的跳转）；仍是宿主改动 |

⇒ **「B 可行」的完整版必须包含 (a) 或 (b)**；只做矩形/数字则可以不含。

### 5.4 编码 / 字体 / CJK [已证 spec + 代码]

- `0x204` 的文本按 **Shift-JIS（CP932）** 解释；宿主侧有 `cp932ToWide`（读）和 `wideToCp932`（写）可用。
- 字体是**游戏自己的字体对象**（不是插件 `font:"host"` 的 Amayui CN）；⇒ 汉字/假名能否显示取决于
  **游戏字体有没有这些字形**。日文名/常用汉字（出、上限、次、回合）大概率有；**简体专用字/翻译后的
  中文名不保证**。这会让「中文 HUD」和现在的宿主 overlay 字形不一致。
- **没有 measure**：面板尺寸只能定死；字符串过长会超出纹理逻辑矩形（`0x204` 的写入范围），
  可能被裁掉或写坏（spec 不规定逐像素边界）。⇒ 必须限制字符串长度 / 面板留余量。

### 5.5 500 B 预算 [已证 代码 + 算术]

- `kScriptletImageMaxBytes = 0x1F4 = 500`（payload 本体；尾条 12 B 由宿主追加，不占 500）。
- 单条指令字节数 = `4 + 8 × argc`：
  `0x1F8` 36 · `0x20B` 60 · `0x204` 36 · `0x205` 52 · `0x1FB` 68 · `0x203` 36 · `0x75/76/77` 各 12 ·
  `add`（argc 3）20 · `0x1F7` 20。
- 一个「3 行、3 条拼好的字符串」的面板：
  `0x1F8(36) + 0x20B(60) + 0x203(36) + 0x75/76/77(36) + 3×0x204(108) + 0x1FB(68) + 2×add(40) = 384 B` ⇒ **放得下**。
- 同样 3 行但用 `0x205` 画 3 个数字 + 3 个标签：`3×(36+52)=264` 替 108 ⇒ **+156**，
  再加字体/创建/填充/blit ⇒ **>500**，放不下。⇒ **字符串桥不仅解决文字，也解决 500 B 预算**。
- ★ **每拍只能提交一条 scriptlet**：入口重定向是**私有单槽**（`ScriptletRedirect`）⇒ 同一次
  `on_hits` 里的**第二次** `install` 回执 `no_slot`（零副作用：不占槽、不写 payload、不压 active），
  `ctx.at` 的 handler 一次只能装一条。⇒ 一个 target 一拍一条 plan，不能「先画底、再画字」分两次。
- ⇒ 3 行 HUD 的 plan 必须在 500 B 内**一次画完**；`0x1F8` 每帧重建 + `0x20B` + 3 行 + blit 刚好。

---

## 6. 生命周期 / 清理

### 6.1 绘制项表每帧被清 [已证 spec + 静态控制流]

- `FIELD` 的正常帧路径（`label_00004E48`，pos `0x4E48`）：
  `jcc → 0x4EF4` 不成立时，**`0x4EB8` `call 0x3928C`（重建批）** 紧接
  **`0x4EC4` `call 0x392B0`（绘制批 DRAWMAP→DRAWOBJ→DRAWMINIMAP）**。
- `0x3928C` = `i1f6`（清场景对象表 = 绘制项表）+ `i23d`（释放纹理槽 42..999）+ `call-script 5128`（SETMAPTEX）+
  `call-script 5124`；`0x392B0` = `call-script 510F` / `5117` / `510C`。
- `0x1F6` **不碰场景命令表**（`CORE-OPS-SCENE-CLEAR`：「第五张场景命令表不被清空」）⇒ 它不会重置
  `i231` 的动画记录；所以「重建批每帧跑」与「动画在动」并不矛盾（`draw-path.md` §3.4 的矛盾在这里解开：
  `i1f6` 清的是绘制项表，不是渲染记录表）。
- ⇒ **HUD 绘制项的生命周期 = 一帧**：每帧重建，不需要长期保留，也不会累积。
- 若某条分支只调 `0x392B0` 不调 `0x3928C`（例如 `0x4EF4` 的菜单/过渡分支），表不会被清；
  但 HUD 的键固定，`0x1FB` 会**覆盖同键**，不会堆叠；只有「目标不可见且不重建」时可能留下上一帧的项
  （见 §6.3）。

### 6.2 显式清理可用 `0x1F7` [已证 spec]

- `0x1F7`（`detach-texture`）：`(键, 个数)`；个数 ≤ 1 ⇒ 删单键；> 1 ⇒ 删 `[键, 键+个数)`；
  删的是**四张同键表**（绘制项 / 网格 / 辅助 A / 辅助 B），不碰场景命令表、不碰纹理。
- ⇒ 插件可以在「最后一个目标消失」的那一拍，用同一个 plan 发一条 `0x1F7(0x3B00, 32)`（0x32 = 50 个键，覆盖 `0x3B00..0x3B31`）清掉整个键带；
  也可以完全不发，依赖每帧 `0x1F6`。

### 6.3 封锁 / 换图 / 暂停 / 离开 FIELD

| 场景 | 行为 | 证据 |
|---|---|---|
| **封锁**（SAVE21） | `25c00` 位清 0 ⇒ `0x0C90` 不执行 ⇒ 不重建；下一帧 `0x1F6` 清表 ⇒ **HUD 自然消失** | [已证 静态] + [待运行态 截图] |
| **换图 / SETMAPTEX** | 重建批 `i1f6 + i23d + SETMAPTEX` 清表/释放槽；HUD 槽 0x28 <42 不被 `i23d` 释放，但每帧 `0x1F8` 重建；类型/槽号变化由插件当拍判断 | [已证 spec] |
| **离开 FIELD** | FIELD `0x43DCC` 的退出路径 `i229 0 0 0 0 0; i1f6; i23d` ⇒ 清表 | [已证 视图] |
| **暂停 / 菜单** | 若走 `0x4EF4` 分支（只 `call-script 510c`，不 `0x392B0`、不 `0x1F6`）⇒ HUD 不重建也不清；上一帧的项可能仍在表里。渲染步若还画，会看到「暂停时 HUD 还在」——这未必是错，但**不是** `0x0C90` 能保证的 | [待运行态] |

### 6.4 与游戏自己的 `SETOBJ` / `DRAWOBJ` 表清理的冲突 [已证 + 风险]

- 键带 `0x3B00+slot` 与对象句柄 `0x3A98+slot`、chip 句柄 `0x3ACA+slot` **不相交** ⇒ 不覆盖游戏对象。
- `0x1F6` 清整表（含我们的键）：正常。
- `0x1F7` 只删我们的键：正常。
- ⚠ 但绘制项表和**场景对象表是同一张表**（spec 明说）；键带如果撞上任何**动态**对象键，后果是改坏那条
  对象的记录。⇒ 键带必须运行态确认（§9 E6）。

---

## 7. 架构对比：A（现状）vs B（注入）vs C（插件声明 / 宿主通用采集）

| 维度 | A：宿主 sprite 快照 + overlay | B：目标 draw 后注入引擎绘制 | C：插件声明 tag/interest，宿主通用采集 |
|---|---|---|---|
| 目标识别 | 宿主观察 `D3DXSprite` 最终 draw + 影子表 join；「目标是一个 sprite」 | 插件声明 `{DRAWOBJ.BIN, 0x0C90}` + `local 1==5`；shim 不观察渲染 | 插件声明 tag/interest（`key` / `script,pos` / `kind`）；宿主通用采集 |
| shim 是否特化游戏语义 | 否（但特化「sprite 管线」） | **否（完全不碰渲染管线）** | 否（但特化「通用绘制事实」模型） |
| 引擎内部耦合 | 中（`D3DXSprite` join / 纹理 serial） | **高**（pos / locals / 全局表 / 字体 / 键 / 纹理槽 / opcode 字节） | 低-中（保留表 + 通用 facts） |
| 文字 | 宿主字体 `font:"host"`（Amayui CN）+ `draw.measure` | 引擎字体（CP932）；**动态串要宿主桥**；无 measure | 宿主字体 + measure |
| z-order / 菜单 / 缩放 | overlay 在 Present 后，**永远最上**、盖菜单/黑幕、不吃虚拟全屏 | 引擎绘制项：在旋涡上、UI 下、随场景缩放、被淡出/后处理影响 | 同 A（overlay） |
| 可见性（封锁） | 宿主 `alpha != 0` 判据（已修）| 引擎自己的 `0x0C90` 可见分支，**免费** | 宿主 facts 的 visible |
| 扩展性（特定地块/任意对象） | 好：任何 sprite 都进同一 join | **差**：每条 draw 路径（动画 `0x0C90` / 静态 `0x66C` / chip `0x6DC` / 单位 / UI）都要单独找 jmp + locals + 写 plan | 好：声明 tag，宿主采集 |
| 复杂度 | 现状 | **最高**：字节 plan、无编译器、键/槽/字体/500B/桥 | 中（已删除） |
| 需要宿主改动 | 无（已实现） | **文字必须**（字符串桥）；矩形/数字不需要 | 按 design 的 Phase 落地 |
| 对「shim 不特化」原则 | 较好 | **最好**（shim 只有通用 scriptlet） | 较好 |
| 对「插件侧指出」原则 | 否（宿主自己 join） | 是（插件指 pos/key） | 是（插件指 tag） |

**结论**：
- 如果最高优先级是「**shim 完全不观察渲染管线**」，B 是唯一解，而且原则最干净；
- 如果最高优先级是「**插件声明、宿主通用采集、可扩展**」，C 最好（该方向已于 2026-12-09 删除）；
- 如果「**文字/中文/measure/overlay 永远最上**」重要，A/C 好于 B；
- B **不是**「更简单一致」：它把 A 的 join 复杂度换成了 plan + 引擎内部耦合 + 文字桥；对「任意对象」的扩展性最差。

---

## 8. 判断：B 可行 / 部分可行 / 不可行

**部分可行。** 拆成两句话：

1. **矩形 + 数字（+ 图标）**：**可行**，现有 API 就够：
   `DRAWOBJ.BIN 0x0C90` 注入 `0x1F8 + 0x20B + 0x205 + 0x1FB`，dst 用 `(local-int 0x0F/0x16)`，
   键 `0x3B00+slot`，纹理槽 `0x28`；封锁时 `0x0C90` 不执行；z-order 在旋涡上、UI 下。
   若接受 §11 的 after X 宿主能力，入口可改成 `0x0BA8`（目标自己的 `0x1FB`），语义更直接；
   但 `0x0BA8` 在可见性判定**之前**，要自动隐藏仍需选 `0xC6C` 或插件读 `25c00`。
2. **名字/标签（任意动态字符串）**：**不可行（现状）**，必须加**宿主字符串桥**；这是真宿主改动，
   不是「放开白名单」那种小改：要么实现 `edit.global.set("string")`（记录级写，SSO/容量/扩容，
   内存安全风险），要么给 `scriptletImage` 加「把 CP932 文本放进 arena 并回填 type-2 raw」的专门参数。
   如果只做数字 HUD，则不需要。

**不是「完全不可行」的理由**：注入点、绘制原语、z-order、可见性门、生命周期、与旋涡同帧同 locals，
这些都已经在静态层成立，且游戏自己的脚本就在用同一组 opcode（`create-texture`/`i20b`/`draw-string`/
`i205`/`draw-texture`）。**不是「完全可行」的理由**：文字桥、字体状态泄漏、500 B、无 measure、
键/槽无分配 API、headless 未知。

---

## 9. 最小实验 / 字节形状 / 运行态清单

### 9.1 注入点（已证字节）

```
入口（jmp 版）：DRAWOBJ.BIN pos 0x0C90
原字节：8c 00 00 00 | 00 00 00 00 | 21 03 00 00   (jmp type0 raw 0x321 → 0xCC0)
宿主：把 raw 改成 (slot − body)>>2；payload 尾条 = 8c 00 00 00 | 00 00 00 00 | 21 03 00 00

入口（after X 版，§11，需宿主能力）：DRAWOBJ.BIN pos 0x0BA8 (0x1FB)
宿主：在 next pc = 0x0BEC 的派发前，把执行重定向到 slot；resume_raw = (0x0BEC − body)>>2；
      payload 尾条同样是 8c 00 00 00 | 00 00 00 00 | <resume_raw>。
```

### 9.2 最小 plan 形状（3 行面板，字符串已由宿主桥写好；示意）

| # | opcode | argc | 操作数（type, raw） | 字节 |
|---|---|---|---|---|
| 1 | `0x1F8` create-texture | 4 | `(0,0x28) (0,0x100) (0,0x60) (0,0)` | 36 |
| 2 | `0x20B` 填充 | 7 | `(0,0x28) (0,0) (0,0) (0,0x100) (0,0x60) (0,0xFF) (0,0x000000)` | 60 |
| 3 | `0x203` 设色/alpha | 4 | `(9,0x19 key) (0,0) (0,0xB0) (0,0xFFFFFF)` | 36 |
| 4 | `0x75/0x76/0x77` | 1/1/1 | 字号/主色/副色 | 36 |
| 5 | `0x204` 第 1 行 | 4 | `(0,0x28) (0,8) (0,2) (5,SID1)` | 36 |
| 6 | `0x204` 第 2 行 | 4 | `(0,0x28) (0,8) (0,0x16) (5,SID2)` | 36 |
| 7 | `0x204` 第 3 行 | 4 | `(0,0x28) (0,8) (0,0x2A) (5,SID3)` | 36 |
| 8 | `add` key | 3 | `(9,0x19) (0,0x3B00) (9,2)` | 20 |
| 9 | `add` dstX | 3 | `(9,0x18) (9,0x0F) (0,0x68)` | 20 |
| 10 | `0x1FB` blit | 8 | `(9,0x19) (0,0x28) (0,0) (0,0) (0,0x100) (0,0x60) (9,0x18) (9,0x16)` | 68 |

合计 **384 B**（≤ 500；宿主再加 12 B 尾条）。若不做半透明，可省 `0x203`；若不确定字体，可省 `0x75/76/77`。
`0x205` 版本（数字）把某几行换成 `0x205`（52 B/条），3 行数字 + 标签会超 500（§5.5）。

**编码口径**：`[u32 opcode][u32 type][u32 raw] × argc`，全部小端；type 0 = 立即值，type 9 = local-int，
type 5 = global-string，type 0x0C = local-ptr（解引用后的 int）。`0x1FB` 的 7/8 操作数按 int 读再转 float。

### 9.3 运行态实验（按顺序）

| # | 实验 | 判据 |
|---|---|---|
| **E0** | `tick.scriptletImage([], …)` at `0x0C90`（空 payload = 原 jmp） | 游戏行为**逐字节不变**；回执 `accepted/applied=true`；证明注入机器不破坏原流程 |
| **E1** | 固定 dst 的矩形 plan（`0x1F8+0x20B+0x1FB`，dst `(0x400,0x40)`，key 固定 `0x3B00`） | 窗口截图在 `(0x400,0x40)` 看到实心面板 ⇒ `0x1F8/0x20B/0x1FB` 在 `0xC90` 当拍可用、绘制项活到渲染步 |
| **E2** | 追加到旋涡：key `0x3B00+slot`，dst `(local 0x0F+0x68, local 0x16)`；SAVE20 窗口 | 面板贴在旋涡右上；再跑 `scenario-save20-vortex-pan`（写 b22c/b22d）⇒ 面板**仍贴住**（相机跟随） |
| **E3** | 文字：先 `0x205` 画一个数字；再 `0x204` 画一个**已知的游戏字符串**；最后才上字符串桥 | 数字/文字出现在面板纹理里；字体/字号/颜色可读；CJK 字形覆盖 |
| **E4** | SAVE21 封锁序列（`scenario-save21-vortex-seal`） | 封锁后 HUD 面板消失（`0x0C90` 不执行 + 0x1F6 清表）；换图同理 |
| **E5** | headless（`--present headless`） | 进程不崩、`0x1F8/0x204` 不报错（或明确报错）；无窗口时 HUD 不可见但 tick 仍跑 |
| **E6** | 键/槽确认：用 A 的 element probe（或临时日志）枚举 FIELD 内所有 `draw-texture` 键与纹理槽 | `0x3B00..0x3B31`（50 个键）未被游戏使用；`0x28/0x29` 未被使用；否则换带 |
| **E7** | 暂停/菜单 | 面板是否残留、是否盖在菜单上（决定要不要 `0x1F7` 清理） |

### 9.4 这些必须运行态，不能从静态下结论

- `0xC90` 是否**每帧**都到达（依赖 FIELD 的 `0x4E48` 分支每帧走）；
- 相机是否在消费路径里（HUD 是否跟随平移）；
- 封锁后是否真的不残留（依赖 `0x1F6` 每帧清）；
- 字体设置是否漏到后续游戏文字；
- headless 下 GPU 请求的行为；
- 键/纹理槽是否真的没被动态使用。

---

## 10. 已证 / 推测 / 待运行态 一览

| 结论 | 级别 | 锚 |
|---|---|---|
| scriptlet 入口必须是 `0x8C jmp` / type 0 | 已证 | `instr_hook.cpp` `scriptletEntryRaw`；`scriptlet.md` §1.2 |
| `tick.scriptlet(ops)` 只有 4 种 op，发不出绘制 | 已证 | `instrHookScriptletBuild`（0x55/0x03/0x8F） |
| `scriptletImage` 不解析指令流（任意 opcode 可执行） | 已证 | `instrHookScriptletImage`；`scriptlet.md` §2.5 |
| `0x0BA8` 是 `0x1FB`，不能直接注入 | 已证 | 字节 `fb 01 00 00 09 …` |
| `0x0C90` 是 `0x8C` jmp，raw `0x321` → `0xCC0` | 已证 | 字节 `8c 00 00 00 00 00 00 00 21 03 00 00` |
| `0x0C90` 只在 `local7 != 0`（可见）分支到达 | 已证 | `0xC34` 的 `jcc` 极性 + `0xC9C` 的 alpha 0 分支 |
| `0x0C90` 时 `local 0x0F/0x16` 是旋涡 dst | 已证 | `0x0BA8` 的 `(local-int f)/(local-int 16)`；`0x0C50..0x0C6C` 不写它们 |
| `0x0C90` 时 `local-ptr 1` 已被 `5110e4[type]` 覆盖 | 已证 | `0x0C50` 的 `lookup-array` |
| `0x1FB` 源矩形 = 绘制跨度 1:1，不能 1×1 拉伸 | 已证 | `60-ops-texture.md` `CORE-OPS-TEXTURE-DRAW` |
| `0x20B` 只填纹理，不直接画屏幕 | 已证 | `CORE-OPS-FILLTEXTURE` |
| 游戏自己用 `create-texture + i20b + draw-texture` 画实心矩形 | 已证 | `$1$SC0330.BIN` 附近 |
| 游戏自己用 `create-texture + i204/i205 + draw-texture` 画文字面板 | 已证 | `ALCHEMY.BIN` 附近 |
| `0x1F6` 清绘制项表、不清场景命令表 | 已证 | `CORE-OPS-SCENE-CLEAR`；`draw-path.md` §3.4 |
| FIELD 正常帧 `0x4EB8` 重建批 → `0x4EC4` 绘制批 | 已证 | FIELD 视图 `0x4E48` 分支 |
| 绘制顺序按键升序；同键绘制项最上 | 已证 | `CORE-SCENE-DRAW-ORDER` |
| `0x23D` 释放纹理槽 42..999 | 已证 | `0x216` 条 / `60-ops-wait.md` 退出清理条 |
| `edit.global.set("string")` 未实现 | 已证 | `script_quickjs.cpp:3617`；`script_globals.cpp` `writeGlobal` |
| 内联文本 type 2 的基址是 body | 已证 | EA `0x41BF50` `case 2` |
| `0x82` 全语料 0 处 | 已证 | 语料计数（941 份视图） |
| 字面绘制键 `0x3B00..0x4E1F` 为空；字面纹理槽 0x28/0x29 未用 | 已证（仅字面） | 语料扫描 |
| 相机在消费路径 / HUD 跟随平移 | **推测** | dst 不含相机 + 同一 `0x1FB` 消费者 |
| 封锁后 HUD 自动消失 | **推测**（静态成立） | `0x0C90` 不可见分支 + `0x1F6` 每帧 |
| 暂停/菜单残留 | **待运行态** | `0x4EF4` 分支不调 `0x392B0`/`0x3928C` |
| 「after X」的接口/语义可定义、出口可复用现有尾条 jmp | 已证（设计层） | §11；`scriptletInstall` 的 `resume_raw` 机制 |
| 「after X」的入口必须在**取 opcode 之前**（现有 3 个 probe 点都是 post-fetch） | 已证 | `kScriptDispatchEas={0x411A6F,0x41284A,0x41346B}`；`0x412825` 读 pc、`0x41282C` 取 opcode、`0x41284A` call handler |
| 「after X」的 pre-fetch 写 `frame+0x04` 是否被采纳 | **待宿主原型** | 候选 A'（新增 pre-fetch 派发点） |
| 「after X」不解决文字/字符串桥 | 已证（§5 的结论不受影响） | `writeGlobal` 拒绝 string；type 2 = body 基址 |
| headless 下 GPU 请求行为 | **待运行态** | — |
| 字体设置是否漏 | **待运行态** | `0x75/0x76/0x77` 是全局、无读回口 |
| 键/槽是否被动态使用 | **待运行态** | 字面扫描不覆盖动态 |

---

## 11. 「after X」入口（用户新增约束）：在任意指令执行完之后进入 scriptlet

> 用户提出：不要求「恰好有一条 jmp 可劫持」，而是允许插件指定「**执行完特定指令 X 之后**」，
> 由宿主在引擎内部直接切到 scriptlet，执行完再回到原流程；可以接受更复杂的侵入修改。
> 本节只到「需要宿主提供什么能力 / 接口合同」这一层，**不下潜 AOT 的 flushRegs / 寄存器分配 / 生成器注入**。

### 11.1 结论

- **接口与语义层：成立。** 它可以把「入口必须是 `0x8C jmp`」这条约束去掉，让 `X = DRAWOBJ 0x0BA8
  (0x1FB)` 这种「目标自己的绘制指令」成为入口——这是比 §1.3 的 `0x0C90` 更贴合用户意图的入口。
- **实现层：需要宿主在「取 opcode 之前」加一个 pre-fetch 重定向点**（或派发器 trampoline）。
  现有 scriptlet 的 redirect 靠**patch jmp 的 raw 操作数**（guest 自己读那条指令），不是靠改 pc。
  after X 的下一条指令**不保证是 jmp** ⇒ 必须换一种 redirect。**关键约束（已证）**：
  当前宿主只在 **3 个 post-fetch 派发点**注入 probe（`kScriptDispatchEas = {0x411A6F, 0x41284A, 0x41346B}`，
  `core/aot_hook_ea.h`）；以主派发为例，`0x412818` 取 cur、`0x412825` 读 pc 字段、`0x41282C` 取 opcode、
  `0x41284A` 才 `call edx` 进 handler。⇒ **在 `0x41284A` 写 `frame+0x04` 已经太晚**：opcode 已经取到
  `eax`、handler 已经查表，写 pc 只会让**当前**的 handler 去 arena 读操作数（把当前这条指令弄坏）。
  ⇒ 候选：
  - **候选 A'（推荐，最轻）**：在**每个派发变体的取 opcode 之前**加一个 pre-fetch 钩子
    （主变体 ≈ `0x412818` 之前；另两个 ≈ `0x41343F` / `0x411A45` 之前），若「上一条 == X」且
    「同帧 / 同 body」，把 `frame+0x04`（`kFramePcOffset`）写成 arena 槽地址；派发器随后在
    `0x41282C` 读到的就是 payload 的第一条。⇒ 这是一次**普通 guest 内存写**；**出口完全复用现有尾条 jmp**
    （`resume_raw = (next_pc − body) >>> 2`，运行期由宿主算）。代价 = **生成器/派发点清单的新 EA**
    （`kScriptDispatchEas` 加 3 个 pre-fetch 站点）——这是 AOT 层改动，但**通用**、不含游戏语义。
  - **候选 B（更重）**：不改派发点清单，而是在派发器入口做一次「**post-instruction trampoline**」：
    保存 next pc、把控制交给 arena、payload 尾条跳回 next pc。这是**派发器级**改动
    （不是 shim 级），但仍不需要改 guest 脚本、不需要复制/重定位指令。
  - **不可行**：只靠现有 post-fetch probe 写 pc（会把当前 handler 的操作数读坏）；或只 patch 下一条
    指令的 operand（下一条不保证是 jmp）。
- **它解决什么**：不再依赖 jmp 容器；不再需要「在目标 draw 附近找一条 jmp」；X 可以直接是 `0x1FB`，
  语义是「这条 draw 执行完之后」，而不是「循环尾 / 某条尾跳」。
- **它不解决什么**：① 仍然要**插件声明 X**（脚本 pos）并**过滤目标**（如 `local 1 == 5`）——这不是
  shim 特化，但也不是「零引擎知识」；② **不解决文字/字符串桥**（§5）；③ 不解决 500 B、字体全局状态、
  键/纹理槽、measure；④ 若 X = `0x0BA8`，它发生在**可见性/alpha 判定之前**（§1.5 的 `25c00` 门在
  `0x0C50..0x0C6C`），所以「封锁后 HUD 自动消失」不会白来——要么把 X 选在可见分支的最后一条
  （`0xC6C`），要么插件自己读 `25c00` 位（游戏语义，插件侧）。

### 11.2 语义边界（合同候选）

**定义**：`after X` = 在 **X 的 handler 已经返回、下一条指令尚未执行**的那一拍，运行 payload；
payload 在**当前帧**（= 即将执行下一条指令的那一帧）里执行，locals/ptr 就是那一帧的；
payload 结束由宿主追加的尾条 `jmp <next_raw>` 回到**下一条指令**，控制流与没有注入时逐字节等价。

| 边界 | 规则（候选） |
|---|---|
| **“执行完”** | probe 在**下一条指令**派发前触发；X 的副作用（`0x1FB` 已入队、`0x1F8` 已建纹理…）都已发生 |
| **同帧** | 要求 `prev.cur == cur && prev.body == body`；否则 `after_cross_frame`（不 fire） |
| **换帧 X** | `0x03 call-script` / `0x05 ret` / `0x06` 装帧 / `0x08` 切帧 / `0x09` 重置 / `0x02 exit` / `0x8F call` ⇒ **`after_unsupported`**（下一条不在同帧/同 body；语义会被“在 callee 里 after”搞乱） |
| **控制转移 X** | `0x8C jmp` / `0xA0 jcc` **可以**：after = 转移之后（next = 实际目标）；X = `0x0C90` 这种 jmp 也能用 |
| **最后一条 X** | 同 body 内没有下一条 ⇒ `after_no_next`（不 fire） |
| **X 在 arena 里** | probe 对 `pc ∈ arena` 直接 return（`scriptletSettle`）⇒ after hook 不触发；payload 内不递归 |
| **嵌套 / 重入** | payload 运行期间所有插件派发被抑制（现有 `scriptletSettle`）⇒ 不会重入；payload **禁止** `call-script` / `exit` / `ret` / 换帧（与 v1 口径一致），只允许直线绘制/算术 |
| **返回** | 不引入返回栈改动：尾条仍是 12 B `8C/0/next_raw`（next_raw 由宿主按当前 pc 算）；**不需要** push/pop 返回栈，也不碰 256 槽的容量问题 |
| **pre-fetch 时机** | 必须在**取 opcode 之前**写 `frame+0x04`。现有 3 个 probe 点（`0x411A6F` / `0x41284A` / `0x41346B`）都在 `mov eax,[pc]` **之后**，太晚；候选 A' 需要新增 pre-fetch 派发点（主变体 ≈ `0x412818` 之前），候选 B 需要派发器 trampoline |
| **确定性** | 与现有 scriptlet 相同：命中点 / locals / 尾条都是确定的；没有时间/随机输入 |

**失败码（候选）**：`after_unsupported`（X 是换帧类）、`after_cross_frame`、`after_no_next`、
`after_bad_target`（next pc 不在 body / 不可写）、`after_stack_full`（只有候选 B 的 synthetic-call 形态才需要；
尾条 jmp 形态不需要）、外加现有 `not_hit` / `once_tick` / `no_slot` / `bad_bytes` / `bad_param`。

### 11.3 接口形状（候选）

**推荐：扩 `ctx.at` 的 phase + 新增 after 版提交方法**，而不是另起一套订阅：

```ts
// AtWhere：加一个可选 phase（缺省 "before" = 现有语义）
ctx.at({ script: "DRAWOBJ.BIN", pos: 0x0BA8, phase: "after" }, (tick) => {
    // tick.now = { script, pos: 0x0BA8, phase: "after", nextPos: 0x0BEC, opcode? }
    if (tick.local.int(1) !== 5) return;          // 插件侧目标过滤（type 5）
    tick.scriptletImageAfter(HUD_PLAN);           // 或 tick.scriptletImage(HUD_PLAN, { entry: "after" })
});

// 两个提交面：一个跑期 ops、一个构建期镜像；与现有 tick.scriptlet / scriptletImage 同形
scriptletAfter(ops: readonly ScriptletOp[]): Receipt;
scriptletImageAfter(bytes: readonly number[], opts?: ScriptletImageOptions): Receipt;
```

替代形状（也可接受）：
- `ctx.after(where, handler)` 独立订阅：语义更显式，但要复制 `at` 的链 / `once` / 句柄 / 撤销机制，
  且同一 `{script,pos}` 的 before/after 两条链要各自排序——不推荐。
- 在现有 `scriptlet(ops, { entry: "after" })` 上加字段：API 更少，但 `Tick` 的签名变化会波及全部
  `plugin.d.ts` 消费者；两个显式方法更容易做“旧代码不动”的兼容。

**与现有 API 的关系**：
- `tick.scriptlet` / `scriptletImage`（jmp 容器版）**保留**：有 jmp 可用时它更便宜（只 patch 一个 dword），
  且已经实现、有守卫；after 版是**加法**，不是替换。
- 两个版本共用 arena / active 栈 / `scriptletSettle` / **单槽入口重定向**；差别只在「入口 redirect」和
  「resume_raw 怎么来」：jmp 版从被劫持 jmp 的 raw 来，after 版从 `next_pc` 来。
- `Tick.now`：after tick 必须带 `phase:"after"` 与 `nextPos`，否则插件无法区分「X 之前 / 之后」；
  `pos` 仍报 X 的 pos（插件用它过滤）。
- `ctx.once({... phase:"after"})` 应可用；`once_tick` 回执保留。

**宿主需要提供的能力（合同层）**：
1. **per-frame 的「上一条派发」记录**：`{cur, id, body, pos, pc}`；帧切/重置时清（不能把上一帧的
   X 当成这一帧的 prev）。
2. **在 X 的下一条派发前（且取 opcode 之前），把执行重定向到 arena 槽**（候选 A'：新增 pre-fetch 派发点并写 `frame+0x04`；候选 B：派发器 trampoline）。
3. **知道 next pc / body**，用它算 `resume_raw` 并追加现有 12 B 尾条。
4. **安全性**：重定向失败（pc 不可写 / next 不在 body / X 是换帧类）⇒ 必须**响亮失败**、不写槽、
   不改变 guest 状态（与现有 `scriptletInstall` 的“先判后写”同序）。
5. **清理**：hook 撤销 / 帧重置 / 进程退出时释放 active 层与 arena（现有 `scriptletReleaseAll` 可复用）。

### 11.4 对 HUD 各部分的影响

| 面 | 影响 |
|---|---|
| **入口 / 不必依赖 jmp** | ✅ 解决。可以直接把 X 定为 `0x0BA8`（`0x1FB`），不用找 `0x0C90` |
| **不必识别 sprite** | ✅ 对 **shim** 成立：shim 只提供“after X”这一通用能力；❌ 对插件不成立：插件仍要声明 X 并过滤 `local 1 == 5` |
| **纯色矩形** | 不变（§2：`0x1F8 + 0x20B + 0x1FB`） |
| **文字** | 不变（§5：动态字符串仍要宿主字符串桥；`0x204/0x205` 仍是唯一可用的引擎文字路径） |
| **key / z-order** | 不变（§4.5：`0x3B00+slot` 在旋涡上、UI 下；同一套绘制项表） |
| **定位 / 变换** | 不变（§4.1：仍用 `local 0x0F/0x16`；同一 `0x1FB` 消费者） |
| **可见性（封锁）** | ⚠ **有变化**：X = `0x0BA8` 在 `25c00` 判定**之前**，HUD 会在“不可见”时也被重建；要自动隐藏，X 选 `0xC6C`（可见分支的最后一条非控制指令）或插件自己读 `25c00` 位。X = `0xC6C` 的 after 点 = `0xC90`，仍只在可见分支。 |
| **生命周期 / 清理** | 不变（§6：`0x1F6` 每帧清表；`0x1F7` 可选；退出清理 `0x43DCC`） |
| **500 B / 每拍一条** | 不变（§5.5） |
| **字体全局状态** | 不变（§3.5） |

### 11.5 与 A（宿主 sprite 快照 + overlay）的对比

| 维度 | A（现状） | jmp 版 B（§1–§6） | after X 版 B（本节） |
|---|---|---|---|
| 入口 | 无需入口；宿主观察最终 sprite | 必须有一条 `0x8C jmp`（如 `0x0C90`） | 任意非换帧指令 X（如 `0x0BA8`） |
| shim 是否观察渲染管线 | **是**（D3DXSprite / 纹理 join） | 否 | 否 |
| shim 新增能力 | —（已实现） | 复用现有 scriptlet（operand patch） | **“after X” redirect**（候选 A' = 3 个 pre-fetch 派发点 + 一次 pc 写；候选 B = 派发器 trampoline） |
| 插件侧知识 | 低（声明 tag / 读 facts） | 高（X 的 pos / locals / 全局表 / 字节 plan） | **一样高**（X 的 pos / locals / 全局表 / 字节 plan） |
| 文字 | 宿主字体（Amayui CN）+ measure | 引擎字体；动态串要桥 | 同左 |
| z-order / 菜单 / 缩放 | overlay 永远最上 | 引擎绘制项（自然层） | 同左 |
| 可见性自动 | 宿主 alpha 判据 | `0x0C90` 分支免费 | 取决于 X（`0x0BA8` 不免费；`0xC6C` 免费） |
| 改动量 | 0（已实现） | 小（复用） | **中**（新 redirect；若 pc 缓存则派发器级） |
| 可扩展性 | 任何 sprite | 每条 draw 路径一个 jmp + plan | **每条 draw 路径一个 X + plan**（比 jmp 版好找，但仍按路径） |

**判断**：after X 是**比 jmp 版更好的入口**（语义直接、不依赖编译器生成的尾跳、对每条 draw 路径都可用），
但它**没有改变 B 的本质**：仍然是“插件用引擎字节 plan 画”，仍然要文字桥、500 B、字体/键/槽。
它把「入口」这一层从“找 jmp”降成“声明 X”，这是实质改进；但对「不依赖引擎内部」没有帮助，
对「任意对象」也只是从“找 jmp”变成“找 X”，仍然一条 draw 路径一份 plan。

### 11.6 after X 的最小实验（如果要做原型）

| # | 实验 | 判据 |
|---|---|---|
| **E8a** | 先加 **pre-fetch 钩子**（主变体在 `0x412818` 取 cur / `0x412825` 读 pc / `0x41282C` 取 opcode **之前**）；当 `prev==0x0BA8` 且 `pc==0xBEC` 时写 `frame+0x04 = slot`，payload = 空（槽里只有尾条 `jmp 0x0BEC`） | 游戏行为不变、不崩 ⇒ **pre-fetch 写 pc 被派发器采纳**（候选 A' 成立）；若在**现有** `0x41284A` 写 → 应看到当前指令被弄坏（反证） |
| **E8b** | 同 E8a，但 payload = 固定 dst 的矩形 plan | 截图看到矩形 ⇒ after 入口 + 绘制 plan 都成立 |
| **E8c** | X = `0x0C6C`（可见分支的 alpha 设置） | 只在可见时画；封锁后不画 ⇒ 可见性门仍生效 |
| **E8d** | X = `0x0BA8` + 插件读 `25c00` 位 | 封锁后插件不提交 / 提交 0 alpha ⇒ 与 E8c 等价（但需要游戏语义） |
| **E8e** | X 是 `0x03 call-script` / `0x05 ret` / `0x8C jmp` | 前两者必须 `after_unsupported`；jmp 必须成功（after = 目标） |

若 E8a 失败（pre-fetch 钩子加不上 / 写 pc 不生效）：after 入口就**必须**走候选 B（派发器 trampoline），
那是比现有 scriptlet 深一层的宿主改动；但仍然不需要复制/重定位 guest 指令（出口仍是尾条 jmp）。

---

## 12. 关键引用

- 宿主：`apps/emulator-lift/src/host/instr_hook.cpp`（`scriptletEntryRaw` / `scriptletInstall` /
  `instrHookScriptletBuild` / `instrHookScriptletImage` / `restoreRedirect`（单槽 `ScriptletRedirect`））
- JS 面：`apps/emulator-lift/src/ui/script_quickjs.cpp`（`jsTickScriptlet` / `jsTickScriptletImage`；
  `edit.global.set` 的 string 拒绝在 3617 附近）
- 字符串写：`apps/emulator-lift/src/ui/script_globals.cpp`（`writeGlobal` 拒绝 `GlobalKind::String`）
- 合同：`docs/03-emulator/scriptlet.md` §1–§2、§5；`docs/03-emulator/plugin-runtime.md` §4.15a
- spec：`data/spec/chapters/60-ops-texture.md`（0x1F7/0x1F8/0x1FB/0x20B/消费者）、
  `60-ops-scene.md`（绘制顺序 / 0x203 / 0x1F6 / 0x23B / 0x229 / 显示适配）、
  `60-ops-render.md`（0x204/0x205）、`62-adv-text.md`（文本层）、`60-ops-text.md`（0x192/0x193/0x82）
- 引擎语料：EA `0x41BF50`（操作数取，`case 2`）
- 脚本：`DRAWOBJ.BIN` pos `0x0BA8` / `0x0C90` / `0x0CC0` / `0x06B0`；`FIELD.BIN` pos `0x4E48` /
  `0x4EB8` / `0x4EC4` / `0x43DCC`；`SC0330` / `ALCHEMY` 的 `create-texture` / `i20b` / `draw-string` /
  `i205` / `draw-texture` 组合
- 背景：`docs/03-emulator/map-units.md`、`docs/03-emulator/scriptlet.md`、
  `docs/03-emulator/scripts/FIELD.md`

---

## 13. 一句话给上层

**B 的「画」这一半成立且很漂亮（用引擎自己的 `0x1F8/0x20B/0x204/0x205/0x1FB`，在 `DRAWOBJ 0x0C90`
这个可见性门后的 jmp 上追加，同帧同 locals，封锁自动收），但「写」这一半卡在字符串：
`edit.global.set("string")` 未实现、内联文本够不到 arena ⇒ 名字/标签必须加宿主字符串桥（真宿主改动，
SSO/容量风险）。只做矩形+数字，B 现在就能跑；要做完整 HUD，B 不是「零宿主改动」的方案。**
