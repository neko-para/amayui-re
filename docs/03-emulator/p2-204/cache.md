# `0x204 draw-string` 的字形缓存 query/insert：是否自包含（只读复核）

- 复核对象：`.tmp/p2-204/analysis.md`、`.tmp/p2-204/font-object.md` 里关于
  「`0x204` 的 `+0xD74` 缓存 query/insert 是否完整自包含」的结论。
- 我**独立**跑了一遍，没有照抄上面两份的结论；凡与它们不一致的地方列在 §9（反证/订正）。
- 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（sha256 前缀 `7a7ba237…`）。
- 平台/日期：macOS arm64 / 2026-12-08。**只读**：没改源文件、没构建、没 commit；
  产物只有本文与 §8 的命令读数。
- 锚一律是 **EA**；`.c` / `.lst` 的行号只在"命令读数"里出现，不当锚。
- 推断与结论分开写：**已核**（`.lst` 逐字或工具权威边）/ **推断**（给证伪条件）。

---

## 0. 结论速览（14 行）

1. **rich 路径（`sub_471180`，`+0x55C != 0` 时进入）：key 的 query/insert 是自包含的。**
   lookup `0x471564` 与 insert `0x471873` 都在 `sub_471180` 体内，都用同一个**栈上** 6 字节缓冲
   `[ebp-0x64]`（`Src`），且这个缓冲全函数只有 **7 条写指令、全部在 lookup 之前**（§1.2）。
2. key = `[size][weight+1][fontdesc 2B][char 2B]`（6 B，`Src`/`var_63`/`var_62`/`var_60` 在栈上连续；
   `0x471560 mov [ebp+var_60],dx` 是最后一步）——与父级给的口径一致（§1.1）。
3. insert 把 key **按 `strlen` 复制成 `std::string`**（`sub_434D00` → `sub_40C210` = assign(size_t)），
   **没有 2 字节上限**；lookup 用同样的 `strlen` + **长度精确**的 memcmp（§1.3）。
4. ★ **bitmap 路径（`sub_46F2D0`）根本没有字形缓存**：它不碰 `+0xD74`/`+0x18ED8`/`+0xDC4`，
   不调 `sub_428E00`/`sub_434D00`/`sub_46FB90`；每字 `delete[] +0x580/+0x584` → `GetGlyphOutlineA`
   （2 次：先量后取）→ 直接画（§2）。
5. `sub_46FB90` **不在 `0x204` 链上**：唯一调用方是 `sub_4742F0`，而 `sub_4742F0` 的 5 个调用方
   没有一个是 `0x204`（`sub_423390` → `sub_456710`）的后代（§2.2）。
6. `sub_4742F0` 的分派依据是 **`Engine+0xA30D0`（`"set:DrawMode"`，全局）**，写点 `0x41789D`
   （init 在 `0x40DFEA`）；`0x204` 链**一次也不读**它（§3.1）。这与 Font 的 `+0x55C` 是**两个独立开关**。
7. 5 个外部调用方（`sub_4561E0` / `sub_466000` / `sub_4675A0` / `sub_469260` / `sub_46BE30`）
   对 `+0xD74`/`+0x18ED8` 等缓存字段的**直接引用数 = 0**（逐函数窗口 grep，§3.2）。
   它们只是"用同一个绘制函数画自己那串字"，不检查 key，也不按字体做判断。
8. 全语料 `+0xD74` 只有 **12 处**引用，三类：① 构造/清空/析构（`sub_464FD0`/`sub_4155B0`/
   `sub_465390`/`sub_465840`/`sub_45DF50` + 2 个 funclet）；② 两个 rich 绘制函数
   （`sub_471180`、`sub_46FB90`）。**没有任何函数读 key 内容或依赖 key 的布局**（§3.3）。
9. `+0x18ED8` 是**第二张同形表**（竖排缓存），与 `+0xD74` 相差 `0x18164`：
   `+0x18F28` ↔ `+0xDC4`、`+0x1CF28` ↔ `+0x4DC4`、`+0x1CF2C` ↔ `+0x4DC8`。
   使用者是 `sub_471DF0`/`sub_4734F0`（经竖排分发器 `sub_474440`）；**`0x204` 的 rich/bitmap 都不用**（§5）。
10. metrics 路径（`GetTextMetricsA`@`0x456798`、`sub_404EE0`、`GetGlyphOutlineA`）**只读 DC/HFONT 状态**，
    不碰任何 key。它们在 `0x204` 之外被大量调用（ADV/正文/UI 都有），但读的是**各自字体对象**的
    DC/HFONT ⇒ fork 的字体槽替换**不外溢**；唯一例外是"共享 DC"（§4、§7）。
11. ★ **真正的"外部依赖"不在 key，在容器**：`Font` 里嵌着两个 MSVC `Hashtable<int>`（`+0xD74`/`+0x18ED8`），
    它们的 bucket 数组（`+0x28`）与节点数组（`+0x18`，元素 28 B）都在 **guest 堆**上
    （`sub_415530(…,0x1001)` ⇒ 4097 项 ⇒ 每表 ≈ 131 KB）。memcpy 出来的 Font 副本会**共享**这堆内存，
    ⇒ rehash/清空/析构会作用到对方身上（§6.2、§7）。
12. ★ **反证：「长 key + 特殊前缀」在现有等长原语下没有落点**。key 的 4 个字段里只有 2 字节的 char 是
    解码 shim 能决定的（`0x471560` 从 `SubStr` 抄到 `var_60`）；而 `SubStr` **同时是绘制用的码**
    （15 处读，§1.4），改它就改绘制。⇒ 前缀方案要么不可行、要么要新原语。
13. ⇒ **如果 fork 用自己的字体对象（私有表），连 key 都不用改**：UTF-8 解出的 BMP 码点直接落进那
    2 字节，key 的语义自动从 CP932 变成 Unicode；**guest 侧必须改的只有解码区**（P2 本来就要改）。§6.1 给清单。
14. 唯一需要"改外部"的是 **宿主侧 fork 字体对象初始化**（两张表的堆数组私有化）。这是宿主代码，不是 guest 函数；
    除 clone 内的解码 `region` 之外一行 guest 都不动。**"不拷贝 Font、只换 HFONT"那条替代路不通**：
    表真共享 ⇒ CP932 `0x8140..0x9FFC` 与 `U+8140..U+9FFC` 的 key 会撞（§7.1 的 B 行）。

---

## 1. Q1：`0x204` 的 rich 路径（`sub_471180`）

### 1.1 key 缓冲在哪、几个字段

`sub_471180` 的栈帧（`.lst` 声明，`disasm-fn show sub_471180 --lst`）：

| 名字 | 偏移 | 类型 | 角色 |
|---|---|---|---|
| `Src` | `[ebp-0x64]` | byte | key **起点** |
| `var_63` | `[ebp-0x63]` | byte | key byte 1 |
| `var_62` | `[ebp-0x62]` | word | key byte 2..3 |
| `var_60` | `[ebp-0x60]` | word | key byte 4..5 |
| `var_5E` | `[ebp-0x5E]` | byte | key 之外（第一个不重叠的槽） |

⇒ key 正好 6 字节（`-0x64..-0x5F`），后面紧跟 `var_5E`（不重叠）。

| # | 写点 EA | 指令 | 字段 | 语义 |
|---|---|---|---|---|
| 1 | `0x4713FE` | `mov [ebp+Src], dl` | byte0 | 字号（`fistp` 后的低字节） |
| 2 | `0x47140E` | `mov [ebp+Src], al` | byte0 | 另一支：`-lfHeight` |
| 3 | `0x47145D` | `mov [ebp+Src], dl` | byte0 | 又一支 |
| 4 | `0x47146B` | `mov [ebp+var_63], al` | byte1 | `[ebx+4E0h] + 1`（weight+1） |
| 5 | `0x471477` | `mov [ebp+var_62], cx` | byte2..3 | 常量 `0x101`（`ecx != 0` 支） |
| 6 | `0x471507` | `mov [ebp+var_62], cx` | byte2..3 | 字体记录编码（另一支） |
| 7 | `0x471560` | `mov [ebp+var_60], dx` | byte4..5 | **char**（`dx = word [ebp+SubStr]`，见 `0x471552`） |

读点（`--lst` 全窗口 grep `Src]` / `var_60]` / `var_62]` / `var_63]`）**只有**：

- `0x471556 lea eax,[ebp+Src]` + `0x471559 push eax` → `0x471564 call sub_428E00`（lookup）
- `0x471869 lea eax,[ebp+Src]` + `0x47186C push eax` → `0x471873 call sub_434D00`（insert）

★ 关键：**6 条写全部在 `loc_471552`（lookup 汇合点）之前**。`loc_471552` 的前驱只有
`0x47147B jmp` 与 `0x4714A6 jle`（`grep loc_471552` 命中 2 处），两者都在 key 组装之后；
`[ebp+var_60]` 更是在 `0x471560` 就地写（lookup 前 4 字节）。

⇒ **lookup 与 insert 用的是同一份内容**：从 `0x471564` 到 `0x471873` 之间，
`Src/var_63/var_62/var_60` **一条写指令都没有**（全窗口 grep 的读数就是上面 7 条；
其中 byte4..5 的那条在 lookup 之前）。

### 1.2 中间有没有别的函数改写 `Src` / `+0xD74`

- **`Src` 是 `sub_471180` 的栈局部**，地址只被 `0x471559` / `0x47186C` 两处 `push` 出去
  （→ `sub_428E00` / `sub_434D00`）。全函数没有第三处把 `&Src` 交出去。
  这两个被调函数只**读**它（§1.3），⇒ 没有第三方写者。
- **`+0xD74`（表对象本身）的写点**：`sub_471180` 体内只有 `0x47155A` / `0x47186D` 两条
  `lea ecx,[ebx+0D74h]`（都是把 `this` 传给上面两个助手），**没有**写表字段 / vftable / count 的指令。
- 全函数窗口里 `0D74h` 的命中数 = **2**，与上面一致（§3.3 的 12 处总表的其中 2 处）。

### 1.3 `sub_434D00` 是否把 key 复制成 `std::string`（无 2 字节上限）

**是**。逐字（`disasm-fn show sub_434D00 --lst`）：

| EA | 指令 | 说明 |
|---|---|---|
| `0x434D15`..`0x434D27` | `mov edi,eax / shl edi,5 / add edi,eax / movsx eax,cl / add eax,edi` | `h = h*33 + (signed char)`（`movsx`，byte ≥ 0x80 贡献负值 —— 与 lookup 同式） |
| `0x434D2B` | `div [esi+8]` | bucket = h mod nBuckets（无符号除） |
| `0x434D50`..`0x434D57` | `mov dl,[ecx] / inc ecx / test dl,dl / jnz` → `sub ecx,edi` | **`strlen(key)`**（`edi = key+1`） |
| `0x434D6A` / `0x434DDA` | `call sub_40C210`（`ecx`=节点串, `Src`=key, `Size`=strlen） | 复制 |
| `0x434DDF` / `0x434DE5` | `inc [esi+4]` / `cmp eax,[esi+0x10]` → `call sub_434910` | count++，超阈值 rehash |

`sub_40C210` 的参数是 `(void* Src, size_t Size)`，体里有 `_Xlength_error` 与 `memcpy`，
并在 `[this+0x14] >= 0x10` 时走堆缓冲（`sub_40C120`）—— 即 **MSVC `std::string::assign(const char*, size_t)`**。
长度语义是 `size_t`，**没有任何 2 字节 / 16 位限制**。

lookup 侧同样按 `strlen` + **长度精确**比较（`sub_428E00`）：
`0x428E77` `strlen`，`0x428E79` 取 `node[+0x10]` = 串长，`0x428E8E` 取 `min` 后 `0x428E9C call sub_401000`（memcmp），
`0x428EA8/0x428EAC/0x428EB1` 再要求 `node.size == keylen` 且 memcmp 相等。
⇒ 长 key 只要**没有内嵌 NUL**就是合法的（UTF-8 只在 U+0000 处有 NUL）。

### 1.4 ★ 只有 char 那 2 字节是"解码 shim 能决定的"

`0x471552 mov dx, word ptr [ebp+SubStr]` → `0x471560 mov [ebp+var_60], dx`：key 的最后 2 字节
**只**来自 `SubStr`。而 `SubStr` 在这个函数里还有 **15 处读**（`0x47165E`、`0x47168F`、`0x4716FA`、
`0x471825`、`0x471928`、`0x471944`、`0x4719B8`、`0x471B7C`、`0x471BBC`、`0x471BED`、`0x471C80`、
`0x471CE6`、`0x471D29`、`0x471D53` …），既有 `cmp` 也有直接当 `uChar`/参数用。

⇒ **它是"绘制用的码"，不是"只给缓存用的键"。** 想给 key 加前缀（改 `SubStr` 或改 `var_60`）就会
改绘制出的字。而 `size`/`weight`/`fontdesc` 三个字段是解码区**之后**（`0x4713FE..0x471507`）才算出来的，
`region` 的 shim 改不到它们；等长 `insn` 也没有 4→6 字节的形态可换（§6.1 的表）。

---

## 2. Q2：`0x204` 的 bitmap 路径（`sub_46F2D0`）

### 2.1 它不碰缓存（已核）

`disasm-fn callees sub_46F2D0`（权威边，12 个直接目标）：
`sub_404EE0 sub_418290 sub_41B3A0 sub_428990 sub_458A30 sub_46CF60 sub_46D9F0 sub_49ED60 sub_4A3890 sub_4A3910 sub_4A3980 sub_4E73EB`
—— **没有** `sub_428E00`（lookup）、**没有** `sub_434D00`（insert）、**没有** `sub_46FB90`。

对函数窗口（`.lst` 171332–172040）grep `0D74h|18ED8h|0DC4h|4DC4h|31584h` = **0 命中**；
命中只有 `call` 行（无一处是缓存）。

3 个"解不出目标"的调用点都是渲染器 vtable（`[ecx+0AA514h]` → `[eax+4]`，`set:BlankExtentMode`）：
`0x46F50A/0x46F515`、`0x46F945/0x46F959`、`0x46F945/0x46F9A3`。不是缓存入口。

### 2.2 它的字形数据走哪条路

**没有 key→index 缓存**，只有"每个字一次"的临时缓冲：

| EA | 指令 | 语义 |
|---|---|---|
| `0x46F57B` | `mov eax,[ebx+580h]` + `cmp eax,esi` + `0x46F586 operator delete[]` | 上一个字的位图缓冲释放 |
| `0x46F58E` / `0x46F599` | `+0x584` 同 | 第二个缓冲 |
| `0x46F5BC` / `0x46F60B` | `call GetGlyphOutlineA` ×2 | 先 `cjBuffer=0` 量尺寸，再取位图 |
| `0x46F5C3/0x46F5D5/0x46F5E9` | 写 `+0x588`/`+0x580`/`+0x584` | 本次字的缓冲/长度 |
| `0x46F567` | `mov ecx,[ebx+3963Ch]` + `SelectObject` | 用 Font 的 HFONT（`+0x3963C`） |

⇒ bitmap 路径 = **无缓存**（每字重取 outline）。它"省"的是 hash 表，不是 GDI 调用。

### 2.3 `sub_46FB90` 与 `0x204` 无关

- `sub_46FB90` 的**唯一**调用方是 `sub_4742F0`（`disasm-fn callers sub_46FB90`：1 个）。
- `0x204` 的调用链只有两级：`sub_423390` → `sub_456710` → `{sub_471180 | sub_46F2D0}`
  （`callers sub_456710` = 2：`sub_423390`/`sub_4233E0`；`callees sub_456710` = `sub_46F2D0`/`sub_471180`/`sub_4E73EB`）。
- ⇒ **不在链上**。

（附：`sub_46FB90` 的 key 是 **全局**缓冲 `byte_55D7E4`：`0x46FC93` 写 byte0、`0x46FCA1` 写 byte1、
`0x46FE0F` 写 byte2、`0x46FE5F mov ds:word_55D7E7,ax`、`0x46FE65 mov ds:byte_55D7E9,0`；
lookup `0x46FE6C`、insert `0x470043` 都 `push offset byte_55D7E4` ⇒ **5 字节 key**
`[size][weight+1][fontdesc 1B][char 2B]`。全语料只有这一个函数碰 `0x55D7E4..0x55D7E9`。）

---

## 3. Q3：外部路径

### 3.1 `sub_4742F0` 是什么、按什么分派

`disasm-fn show sub_4742F0` + `.c`：`if (*(dword_55E1BC + 0xA30D0) == 1) sub_471180(...) else { … sub_46FB90(...) }`。
`667856 = 0xA30D0`（`node -e 'console.log((667856).toString(16))'` ⇒ `a30d0`）。

- 写点：`0x41789D mov [esi+0A30D0h],eax`（紧随 `push offset aSetDrawmode` / `"set:DrawMode"` 的取址调用 `0x417895`）；
  init 清零 `0x40DFEA`。
- ⇒ 它是**全局 DrawMode**（渲染模式），不是 Font 字段，也不是"按 key 内容判断"。

`sub_474440` 是它的**竖排孪生**：同一形状，`==1` 走 `sub_4734F0`，否则 `sub_471DF0`（两者都用 `+0x18ED8`）。

### 3.2 5 个调用方的身份与行为

| 调用方 | 谁调它（opcode / EA） | 直接引用 `+0xD74`/`+0x18ED8`/`+0x18F28`/`+0x1CF28` | 它在干什么（可证部分） |
|---|---|---|---|
| `sub_4561E0` | `sub_41FB00` = **op 0x89**、`sub_41FB50` = **op 0x8A** | **0** | 取 `GetTextExtentPoint32A` 量整串，再逐字画；op 0x8A 会先把格式化结果写进 `CHAR String[32]` 再画 |
| `sub_466000` | `sub_41F720` = **op 0x82** | **0** | 5 个操作数的文本绘制（含 `SetSize`/`Rebuild` 调用） |
| `sub_4675A0` | `sub_420310` = **op 0x1D1** | **0** | op 0x1D1 的绘制入口（1207 行 C；5 个解不出目标的调用点；自己也调 `sub_459F40` ×5） |
| `sub_469260` | `sub_4155B0`（字体设置，见 §5）、`sub_413DD0` | **0** | 字体变更后的**整批重排/重画**（会调 `sub_4185F0` SetSize、`sub_459F40` Rebuild、`sub_465840`） |
| `sub_46BE30` | `sub_41EB20` = **op 0x6E `show-text`**（ADV）、`sub_41F580`、`sub_41FC20`、`sub_46CBF0` | **0** | ADV/正文的换行绘制（`strncpy_s`/`GetTextExtentPoint32A`/`GetTextMetricsA`） |

读数命令：对每个函数窗口 `awk 'NR>=a&&NR<=b' … | grep -c "0D74h\|18ED8h\|18F28h\|1CF28h"` ⇒ 全 0
（窗口来自 `disasm-fn show <f>` 的 `.lst` 行区间：`4561E0:134063-134245`、`466000:158776-160539`、
`4675A0:160547-162633`、`469260:162748-165051`、`46BE30:166342-167487`、`4742F0:177778-177943`）。

⇒ **它们只是"也调用同一个 draw 函数"**：各自带自己的字符串指针/位置/颜色，不检查 key，
也不按字体做分支（字体相关的分支都在它们**调用**的绘制函数里，见 §4）。

### 3.3 全语料 `+0xD74` 只被 12 处引用（完整清单）

`grep -n "0D74h" …lst` ⇒ 12 行；按所属函数归类：

| 类别 | EA | 所属函数 | 在干什么 |
|---|---|---|---|
| 构造 | `0x465039`（`call sub_415460`）、`0x46520A`（`lea ecx` + `0x465216 call sub_415530`） | `sub_464FD0`=`Font::Font()` | 构表 + `reserve(0x1001)` + `+0x4DC4=0` + `memset(+0xDC4,0,0x4000)` |
| 设置字体族 | `0x4657AA` | `sub_465390`=`SetFaceName` | `call sub_415530(0x1001)`（清表） |
| 另一字体设置 | `0x4658DD` | `sub_465840` | `call sub_415530(0x1001)`（清表）+ `Rebuild` |
| 清表 + 重排 | `0x4155D1` | `sub_4155B0` | 见 §5 |
| 析构 | `0x45E450`（写 `Hashtable<int>` vftable） | `sub_45DF50`=`Font` 析构 | 销毁 |
| 析构 funclet | `0x515427`、`0x5158D7`（`add ecx,0D74h; jmp sub_40E8F0`） | 不在函数里（cleanup funclets） | 销毁 |
| **rich 绘制 ①** | `0x47155A`、`0x47186D` | `sub_471180` | lookup / insert |
| **rich 绘制 ②** | `0x46FE59`、`0x47003D` | `sub_46FB90` | lookup / insert |

**没有任何一处是"读 key"**（没有遍历、没有比较、没有按字体/内容判分支）。

---

## 4. Q4：metrics 路径

| 站点 | 读什么 | 碰 key 吗 | 在 `0x204` 之外被调吗 |
|---|---|---|---|
| `0x456798 call GetTextMetricsA`（`sub_456710`） | `[esi+454h]`=Font 的 **HDC** 的 `TEXTMETRICA` | **否**（`sub_456710` 全窗口 `0D74h` = 0） | 否（`sub_456710` 只有 2 个调用方 = 0x204/0x205） |
| `sub_404EE0`（blank 量度） | ① 按 CP932 拼 1~2 字节（`0x404EF7 cmp ax,0x100`；`0x404EFC`/`0x404F06`/`0x404F09`）；② `+0x313D0 != 0` 时 `SelectObject([+0x454], [+0x31438])`（`0x404F0C`/`0x404F1B`/`0x404F29`，旧对象存 `+0x444`：`0x404F2B`）再 `GetTextExtentPoint32A([+0x454],…)`（`0x404F50`）并恢复（`0x404F56`） | **否**（函数体里 0 个缓存字段；13 个调用方） | **是**：13 个调用方（`sub_4072F0`、`sub_46DED0`、`sub_46E3E0`、`sub_46ED70`、`sub_46F2D0`、`sub_46FB90`、`sub_471180`、`sub_471DF0`、…） |
| `GetTextExtentPoint32A` / `GetTextMetricsA` **在 `sub_471180` 里** | — | — | ★ **纠正**：`sub_471180` 的 `.lst` 体里**没有**这两个调用（只有 `GetGlyphOutlineA`×2、`SelectObject`×4、`DeleteObject`×2、`GetCurrentObject`×1）；量度是经 **`sub_404EE0`**（`0x471396`、`0x471CF3` 两次 `call`） |
| `GetGlyphOutlineA`（`sub_471180` 的 `0x471723`/`0x4717A8`；`sub_46F2D0` 的 `0x46F5BC`/`0x46F60B`） | DC 里当前 HFONT 的码页/face（宿主 `gdiEffectiveFont(dc->state)`） | **否** | 是（很多绘制函数；32 个调用点） |

全语料读数：`call GetTextMetricsA` = **45** 处，`call GetTextExtentPoint32A` = **31** 处，
`call GetGlyphOutlineA` = **32** 处 —— 它们全是"读某个 DC 的度量"，没有一处带字形缓存 key。

⇒ **不会**因为"metrics 在 `0x204` 之外被调"而让 fork 的字体槽替换出现外部依赖：
这些调用读的是**被传入的那个 Font 对象**的 `+0x454`（HDC）与 `+0x31438`/`+0x3963C`（HFONT）/
DC 当前选中字体。反过来说，**共享同一个 HDC 才会**产生耦合（`SelectObject` 的"旧对象"槽
`+0x444`/`+0x31480` 是每对象单值）—— 这是 `font-object.md` §5.5 的结论，我独立复核同意，
但它属于"DC 共享"风险，不是"key 共享"风险。

---

## 5. Q5：`+0x18ED8` 是第二张表

### 5.1 它是同形表，不是"另一字体分支"

`sub_4155B0`（`.lst` 33480–33520）逐字：

```text
0x4155B9 cmp [esi+548h],eax ; 0x4155BF jz  → 早退（值没变就不干活）
0x4155C1 mov [esi+548h],eax
0x4155C7 call sub_459F40                     ; Font::Rebuild（重建 9 个 HFONT）
0x4155CC push 1001h
0x4155D1 lea ecx,[esi+0D74h]                 ; 表 ①
0x4155D7 mov [esi+4DC4h],0                   ; ① 的当前索引
0x4155E1 call sub_415530                     ; ① reserve/clear
0x4155E6..0x4155F4 memset([esi+0DC4h],0,4000h)   ; ① 的 16 KiB 区
0x4155FC push 1001h
0x415601 lea ecx,[esi+18ED8h]                ; 表 ②
0x415607 mov [esi+1CF28h],0                  ; ② 的当前索引
0x415611 call sub_415530                     ; ② reserve/clear
0x415616..0x415624 memset([esi+18F28h],0,4000h)   ; ② 的 16 KiB 区
0x41562C mov ecx,esi ; 0x41562E call sub_469260   ; 整批重排/重画
```

- 两表的**镜像偏移**（现算）：`0x18ED8 − 0xD74 = 0x18164`；`0xDC4 + 0x18164 = 0x18F28` ✔；
  `0x4DC4 + 0x18164 = 0x1CF28` ✔；`0x4DC8 + 0x18164 = 0x1CF2C` ✔（`grep 1CF2Ch` 命中
  `0x472110/0x472224/0x472275/0x4739EC/0x473B81/0x473C09`，全在竖排绘制里）。
- 表 ② 的**唯一使用者**：`sub_471DF0`（`0x4720DB` lookup、`0x4722CB` insert）与
  `sub_4734F0`（`0x4739B0`/`0x473CD5`），入口是竖排分发器 `sub_474440`
  （`sub_474440` 的 4 个调用方：`sub_45FF00`（ADV）、`sub_462040`、`sub_4634B0`、`sub_46B100`）。
- **推断（待核）**：表 ① = 横排字形缓存、表 ② = 竖排字形缓存。
  依据：分发器成对（`sub_4742F0`/`sub_474440`）、表结构镜像、竖排版把 `a5*strlen(Source)` 换成 `12*size/10`
  （`sub_474440` 的阴影绘制参数）。**证伪条件**：`sub_4734F0` 的绘制若不含竖直步进（无 `0x12`/`12*size/10`），
  则"竖排"这个标签错。

### 5.2 `0x204` 的 rich / bitmap 用它吗

| 函数 | `+0xD74` | `+0x18ED8` |
|---|---|---|
| `sub_471180`（rich） | 2 处（lookup/insert） | **0** |
| `sub_46F2D0`（bitmap） | **0** | **0** |
| `sub_471DF0` / `sub_4734F0` | 0 | 各 2 处 |

⇒ **`0x204` 两条路径都不用表 ②。**

### 5.3 "`sub_4155B0` 清两张表"是否意味着 fork 必须处理第二张

- **功能上**：不需要（`0x204` 永不查表 ②）。
- **对象安全上**：需要 —— 因为 fork 的 Font 是 memcpy 副本，两张表的**堆数组是共享的**（§6.2）。
  但你不需要为表 ② 写任何"竖排 key 逻辑"；只需要在 fork 初始化时把两张表的数组换成 fork 私有的
  （或者干脆不要 Font 副本，见 §7 的选项 B）。

---

## 6. Q6：结论 —— 自包含吗？必须改哪些站点？

### 6.1 分界线（一句话）

> **`0x204` 的 key query/insert 在 guest 代码里是完整自包含的**：生产 key 的只有解码区
> （`SubStr`）与 draw 路径自己的 5 条字段写；消费 key 的只有 `sub_471180` 体内的两处调用；
> 没有任何外部函数读 key 或按 key/字体分支。
>
> **唯一的外耦合在"容器"**：`Font` 里嵌的两个 `Hashtable<int>` 的堆数组会被 Font 副本共享。

### 6.2 必须改（按"改哪一层"分）

| # | 层 | 站点 | 改什么 | 为什么必须 |
|---|---|---|---|---|
| 1 | **guest（clone 内）** | `0x4712A0`（`region` 入口） | 用 `region` 把 8 个解码块换成 `lift_fork_utf8_step`；shim 写 `[ebp+SubStr]`=**未加偏移的 Unicode 码点**、`[ebp+var_5C]`=推进后的指针、`[ebp+var_48]`=0，`esi`=码点、`ecx`=0、`eax`=指针，返回 exit EA（`0x4712D3` draw / `0x471362` blank） | P2 的 UTF-8 解码（复用 P1 的 `region`） |
| 2 | **guest（clone 内）** | `0x4567C1`（`jz`，clone 内） | 若只想保留一条渲染路径：`insn … -> branch=never/always`（2 B 等长） | 与 key 无关；是"走 rich 还是 bitmap"的选择（§2.3） |
| 3 | **宿主 / fork 字体对象初始化** | `+0xD74` / `+0x18ED8` 两个表对象 | **memcpy 之后必须把两个表的数组私有化**：bucket 数组（`+0x28`，`nBuckets*4` B）与节点数组（`+0x18`，`nBuckets*28` B，`+0x1C`=end、`+0x20`=cap），并置 `+4` count=0、`+8`/`+0x14`=nBuckets、`+0xC`=75、`+0x10`=nBuckets*75/100 | 见 §7.1：浅拷贝共享堆 ⇒ rehash 会把对方 free 掉 |
| 3′ | 同上（看起来更省事，但**不推荐**） | — | **或**：不拷贝 Font 对象，继续用 `Engine+0x14D30`，只把 clone 里"选字体"的几条改成 fork HFONT（`insn … -> load-from=` 6 B 等长） | 这样表只有一张，真的共享；但**必须**有前缀区分 key 空间（§6.4），而前缀不可行 ⇒ **不推荐** |

★ **`0x471556` 的 `lea eax,[ebp+Src]` 与 `0x471869` 的同名指令都不必改**：key 缓冲仍是那 6 字节，
两处 `push` 指针也不变。UTF-8 的 BMP 码点直接落进 `var_60`，key 语义从 CP932 字节变成 Unicode 码位。

### 6.3 明确**不需要**改的站点

| 站点 | 理由 |
|---|---|
| `sub_428E00`（lookup）/ `sub_434D00`（insert）/ `sub_40C210`（string assign）/ `sub_434910`（rehash）/ `sub_429020` | 通用 `Hashtable<int>` 助手：`sub_428E00` 9 个调用方、`sub_434D00` 12 个、`sub_40C210` 53 个。它们只按 `strlen`/memcmp 工作，长 key 天然支持 |
| `sub_456710`（请求体） | 只 `GetTextMetricsA` + 写 `+0x35598=0` + 按 `+0x55C` 选路；不碰 key |
| `sub_46F2D0`（bitmap） | 无缓存；若 P2 选它，key 问题直接消失 |
| `sub_46FB90` | **不在 `0x204` 链上**；只有 `sub_4742F0` 一个调用方 |
| `sub_4155B0` / `sub_465390` / `sub_465840` / `sub_45DF50`（+2 个 funclet） | 只做"清空/重建/销毁"，不读 key 内容。**但**它们的副作用是 §6.2 #3 的理由 |
| `sub_4742F0` / `sub_474440` 与 5+4 个外部调用方 | 只是别的绘制入口；不引用缓存字段（§3.2 的 0 命中） |
| metrics：`0x456798`、`sub_404EE0`、`0x471723/0x4717A8`、`0x46F5BC/0x46F60B` | 只读 DC/HFONT；不碰 key |
| `+0x18ED8` 的全部使用者（`sub_471DF0`/`sub_4734F0`/`sub_474440` 与厂商 4 个调用方） | `0x204` 不用表 ②；fork 也不需要竖排 |
| key 的两个字段（`size`/`weight`）与 `fontdesc` 编码 | 与 stock 完全同构；fork 无需改（`var_62` 的来源是字体记录容器/常量，见 §1.1） |

### 6.4 为什么"长 key + 特殊前缀"在本轮原语下**做不到**（反证）

| 方案 | 需要的改动 | 为什么不行 |
|---|---|---|
| 把 `Src` 缓冲扩大 | 改 `0x471556` 的 `lea eax,[ebp+Src]`（3 B）+ `push eax`（1 B）为 `push imm32`（5 B） | 4 B → 5 B **不等长**；`insn` 只收"6 B load/lea"或"2 B jcc"；`region` 会连 lookup 一起吸进去（shim 不能调 guest） |
| 把 key 放全局（像 `sub_46FB90` 那样） | 同上一行 | 同上 |
| 给 `var_62`（fontdesc）OR 一个标记 | 改 `0x471477`/`0x471507` 的 `mov [ebp+var_62],cx`（4 B） | 等价的 `mov word ptr [ebp+var_62],imm16` 是 **6 B**；`or word ptr […],imm16` 也是 **6 B** ⇒ 没有 4 B 形态 |
| 给 `Src[0]` / `var_63` 加标记 | 改 `0x4713FE/0x47140E/0x47145D` 的 `mov [ebp+Src],dl/al`（3 B）、`0x47146B` 的 `mov [ebp+var_63],al`（3 B）、`0x471469 inc al`（2 B） | 3 B 的 `or byte ptr […],imm8` 是 **4 B**；`add al,imm8` 是 2 B 但 `weight+1` 的字节本来就 ≥0x80（0x191 截断成 0x91），**标记位不唯一** |
| 改 `SubStr` 的值做前缀 | shim 写 `[ebp+SubStr]` | `SubStr` 是**绘制用码**（15 处读，含 `uChar` 参数）⇒ 会画错字 |

⇒ 结论：**要么"私有表 + 无前缀"（推荐，零 key 改动），要么先扩生成器**。
不建议为了"前缀"去扩原语 —— 私有表已经把 CP932/Unicode 两个 key 空间彻底隔开。

### 6.5 私有表为什么能隔开

- fork 的 Font 对象与 stock 是**两个对象**（`lea ecx,[esi+14D30h]` 在 clone 里被换成 `mov ecx,imm32`），
  `sub_471180` 的 `ebx = this`（`0x471198 mov ebx,ecx`），两处 `lea ecx,[ebx+0D74h]` 因此走**各自的表**。
- 两张表的 key 空间里，stock 是 `(size, weight, fontdesc, CP932 2B)`，fork 是
  `(size, weight, fontdesc, Unicode BMP)`。即使两张表**内容**相同也不会互相查（对象不同）。
- ⇒ 连"前缀"这个需求本身都消失了。

---

## 7. Q7：如果存在外部依赖，是哪条链、会怎么破坏

我复核后认为**不存在"按 key 内容/字体读同一张缓存"的外部依赖**，但存在**一条容器级的外部依赖**，
它比 key 依赖更容易被漏掉：

### 7.1 容器级外部依赖（已核，会真的坏）

**事实链**：

1. `Font` 在 `+0xD74` / `+0x18ED8` 处**内嵌**两个 `Hashtable<int>` 对象（`0x45E450` 的
   `mov [edi], offset ??_7?$Hashtable@H@@6B@` 给出类型名；`0x465039 call sub_415460` 是它的 ctor）。
2. 表对象里放的是**指针**，数组在 guest 堆上：
   - `+0x18`/`+0x1C`/`+0x20` = 节点数组 begin/end/cap，元素 **28 B**（`lea edx,ds:0[ebx*8]; sub edx,ebx` = 7·b，再 `*4`）
   - `+0x28`/`+0x2C`/`+0x30` = bucket/值 数组（`dword`）
   - `sub_415530(this,0x1001)`：`+8=0x1001`、`+0x14=0x1001`、`+0x10 = 0x1001*[+0xC]/100`，
     然后 `sub_40C880(this+0x28, 0x1001)` + `sub_4149D0(this+0x18, 0x1001)` + 逐节点 `assign("")` + `+4=0`。
   - ⇒ 每表 **4097×28 = 114,716 B**（节点）+ **4097×4 = 16,388 B**（bucket）**≈ 131 KB**；两张表 ≈ **262 KB**。
3. `sub_4149D0` 是"按 28 B 元素扩容/缩容"（`sub_4138F0` 增长、`sub_40E660` 收缩），
   `sub_434910`（rehash）也调 `sub_40C880`/`sub_4149D0`/`sub_40CAD0`（delete）。
   ⇒ **数组会 realloc / free**。
4. 触发条件：`sub_434D00` 的 `inc [esi+4]; cmp eax,[esi+0x10]; jle` ⇒ `sub_434910`。
   `[+0xC] = 0x4B(75)`（`0x4154D0`），`[+0x10] = 0x4B*0x1001/100 = 3072`。
   ⇒ **第 3073 个不同的 key 触发 rehash**。

**破坏方式（对 fork 的三种形态）**：

| fork 形态 | 会发生什么 |
|---|---|
| **A. memcpy 整个 Font（`font-object.md` 的推荐）** | 两张表的数组被两个对象共享。① fork/stock 的 insert 写同一批节点与 bucket（key 互相覆盖 ⇒ 只是缓存 miss）；② 任一方到 3072 个 key ⇒ rehash 把共享数组 realloc/free ⇒ **另一方的 `+0x18`/`+0x28` 悬垂** ⇒ 下一次 lookup 读已释放内存（崩溃或读到垃圾 key）；③ stock 的 `sub_4155B0`/`sub_465390`/`sub_465840` 清表（`sub_415530`）会把 **fork 已插入的 key 全部清空**、把 count 归 0（`0x415596`），而 fork 的 `+0x4DC4`/`+0xDC4` 区不受影响 ⇒ fork 重插（性能，不崩） |
| **B. 不拷贝 Font，只换 HFONT** | 表只有一张、真共享。**功能上**安全（同一张表、两种 key），但 **CP932 2 字节码 `0x8140..0x9FFC` 与 Unicode `U+8140..U+9FFC` 区间重叠** ⇒ 若 size/weight/fontdesc 三者相同，fork 的 key 会**命中 stock 的条目**，取回 stock 的 glyph index ⇒ **画错字**。要避免必须有前缀（§6.4 判定不可行） |
| **C. Font 副本 + 表私有化（§6.2 #3）** | 无共享 ⇒ 外部函数（清表/析构/别的绘制入口）**碰不到** fork 的缓存；`+0xD74` 的 query/insert 就完全自包含了 |

**结论**：如果 POC 采用 A 且不做 #3，前缀 key 方案会以两种方式坏掉：
① 前缀让 key 变长 → 更容易冲到 3072（每字 1 条）⇒ 提前触发共享数组的 rehash；
② 一旦 rehash，`+0x18` 被换掉，**前缀 key 与其他 key 一起消失**（表现为"缓存不生效"，不是崩溃）。
若采用 C，则前缀与否都无所谓 —— 但前缀本身不可行（§6.4），所以 C 的结论是"**不加前缀**"。

### 7.2 会不会有"按字体读 key"的外部函数

**没有**。判据：要碰 key 必须先拿到表地址；全语料只有 12 处 `0D74h` 引用（§3.3），
其中能进 key 逻辑的只有 `sub_471180`/`sub_46FB90`（都只做"查/插"，不做判断），
其余 10 处是 ctor/清表/析构。（表 ② 同理：11 处 `18ED8h`。）

---

## 8. 剩余风险 / 待核（每条给证伪条件）

| # | 项 | 现状 | 证伪条件 |
|---|---|---|---|
| 1 | `+0xDC4` 区的**每索引宽度**没有完全解出（`memset 0x4000` + `+0x4DC4` 索引 + `+0xDC4`/`+0xDC8` 两个 4 B 步长基址 + `+0x4DC8` 20 B 记录） | **未解**（不影响 key 结论：key 只到 `+0xD74` 的表对象） | 若将来要在 fork 里自建 glyph 存储，必须解出；届时用 `0x47156F..0x471594` 的 5 个 load 反推 |
| 2 | 表 ② = 竖排 | **推断** | 见 §5.1 的证伪条件 |
| 3 | `+0x4714A6 jle loc_471552` 这一支在"字体记录容器 ≤1 项"时**不写 `var_62`** ⇒ key 的 fontdesc 2 B 可能是**上一轮 char 的残余**（栈槽跨字符复用） | 观测（stock 行为）；对 lookup/insert **无影响**（同一轮里两处用同一份值） | 若某轮 lookup 命中/未命中在**同一 char** 上出现"查的是 A 插的是 B"，则本条的"无影响"错（判据：在 `0x471564`/`0x471873` 各 dump 6 B 比较） |
| 4 | `sub_404EE0` 在 `+0x313D0 != 0` 时会 `SelectObject(dc, [this+0x31438])`；若 fork 初始化把 `+0x31438` 清零（`font-object.md` §3.3 第 5 步）而 `+0x313D0` 非 0 ⇒ 会 `SelectObject(dc, NULL)` | **风险**（blank 支只量空格/控制码，影响面小） | 在 fork 里把 `+0x313D0` 置 1 跑一次空白文本，看 `SelectObject` 是否收到 0 / 是否 `GDI_ERROR` |
| 5 | 宿主能否为 fork 的表**分配 guest 堆数组** | 可行（`src/core/heap.h` 的 `GuestHeap` 是**唯一**底层分配器；`HeapAlloc/LocalAlloc/GlobalAlloc/CoTaskMemAlloc/VirtualAlloc` 全落它） | 若 guest CRT 的 `operator new[]` 不走这个堆，则宿主分配的数组不能被 guest `operator delete` 释放 ⇒ 先加一条 `heap.owns(ptr)` 断言（一次性） |
| 6 | `sub_434910` 的 rehash 阈值算术（3072） | 已核（`0x4154D0 mov [esi+0Ch],4Bh` + `sub_415530` 的 `/100`） | 若 `+0xC` 在运行期被改（`grep "+0Ch]"` 只命中 ctor/415530），则阈值变化 |
| 7 | 0x204 绘制时刻 `+0x55C` 的真实值（决定 rich/bitmap） | **未实测**（analysis.md §6.0-Q3 已列为必经读数） | 读 `[engine+0x14D30+0x55C]`：0 ⇒ bitmap，非 0 ⇒ rich |

---

## 9. 反证 / 对既有结论的订正

| # | 旧说法 | 复核结果 |
|---|---|---|
| 1 | "`sub_471180` 里的 `GetTextExtentPoint32A` / `GetTextMetricsA`" | **`sub_471180` 体内一个都没有**。量度经 `sub_404EE0`（2 次 `call`；它内部才 `GetTextExtentPoint32A`）。`GetTextMetricsA` 在 `0x456798`（`sub_456710`），`sub_471180` 无 |
| 2 | "`sub_46F2D0` 的字形缓存走哪条路" | **没有缓存**（不碰 `+0xD74`/`+0xDC4`/`+0x31584`，不调 `sub_428E00`/`sub_434D00`）。只有每字的 `+0x580`/`+0x584` 临时缓冲 |
| 3 | "`sub_46FB90` 的调用方 `sub_4742F0` 在 `0x204` 链上" | **不在**。`sub_4742F0` 的 5 个调用方都不是 `sub_456710`/`sub_423390` 的后代 |
| 4 | "`sub_4742F0` 按 `Engine+667856` 选 `sub_471180`/`sub_46FB90`" | 对；但 `667856 = 0xA30D0` = **全局 `"set:DrawMode"`**（写点 `0x41789D`，init `0x40DFEA`），**不是** Font 的 `+0x55C`。`0x204` 链不读它 |
| 5 | "bitmap 路径 key 是 5 字节" | 对，但它是**全局** `ds:0x55D7E4`（+E5/+E6 + `word_55D7E7`），不是栈；且与 `0x204` 无关 |
| 6 | "`sub_4155B0` 清 `+0xD74` / `+0x18ED8`" | 对；且它同时清 `+0x4DC4`/memset(`+0xDC4`,0x4000) 与 `+0x1CF28`/memset(`+0x18F28`,0x4000)，末尾 `call sub_469260`（整批重排）。早退条件是 `[+0x548]` 未变 |
| 7 | "`sub_434D00` 的 key 复制成 `std::string`（无 2 字节上限）" | **对**（`strlen` + `sub_40C210`=assign(size_t)） |
| 8 | "两处都用 `[ebp+Src]`，同一 key buffer" | **对**，并补一条更强的：**全函数只有 7 条 key 写、全部在 lookup 之前**（§1.1） |
| 9 | "fork 要加 UTF-8 + 特殊前缀的长 key" | **不需要**（私有表）；**做不到**（§6.4）；且**有害**（§7.1） |

---

## 10. 复现命令（读数出自这些）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

# Q1：rich 路径的 key / 两处调用 / 有无第三方写者
node tools/disasm-fn.mjs show sub_471180 --lst                       # 7 条 key 写 + 2 条 lea
node tools/disasm.mjs --at --ea 0x471540 --lines 60                  # 0x471552/0x471560/0x471564
node tools/disasm.mjs --at --ea 0x471820 --lines 60                  # 0x471868/0x471873
awk 'NR>=173762 && NR<=174902' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | grep -n "Src\]\|var_60\]\|var_62\]\|var_63\]\|0D74h"             # 11 行 = 7 写 + 2×lea Src + 2×lea 0D74h
for l in loc_471552 loc_471868 loc_471851; do grep -n "$l" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst; done

# Q1.3：insert 复制 + lookup 比较
node tools/disasm-fn.mjs show sub_434D00 --lst                       # strlen → sub_40C210；+4/+0x10 阈值
node tools/disasm-fn.mjs show sub_428E00 --lst                       # movsx 哈希 / strlen / memcmp / 长度精确
node tools/disasm-fn.mjs show sub_40C210 --lst                       # _Xlength_error + memcpy = assign

# Q2：bitmap 无缓存
node tools/disasm-fn.mjs callees sub_46F2D0                          # 12 个，无 428E00/434D00/46FB90
node tools/disasm-fn.mjs callees sub_46FB90                          # 有 428E00/434D00
for f in sub_423390 sub_456710; do node tools/disasm-fn.mjs callees $f; done

# Q3：外部路径
node tools/disasm-fn.mjs callers sub_4742F0                          # 5 个
node tools/disasm-fn.mjs impact sub_4742F0 --up --depth 2            # 15 节点
for f in sub_4561E0 sub_466000 sub_4675A0 sub_469260 sub_46BE30; do node tools/disasm-fn.mjs show $f; done
grep -n "offset sub_41FB00\|offset sub_41FB50\|offset sub_41F720\|offset sub_420310\|offset sub_41EB20" \
  corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst                # 表项 ⇒ (off-0xA509C)/4 = 0x89/0x8A/0x82/0x1D1/0x6E
node tools/opcodes.mjs --handlers | grep -E "^  0x(006e|0204) "       # show-text / draw-string
node tools/disasm.mjs --at --ea 0x417880 --lines 16                  # set:DrawMode → 0xA30D0

# Q3.3 / Q5：全语料 +0xD74 / +0x18ED8 的引用（12 / 11 处）
grep -n "0D74h" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
grep -n "18ED8h\|18F28h\|1CF28h\|1CF2Ch" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
node tools/disasm-fn.mjs show 0x4652E4 | head -3                     # 归属函数

# Q4：metrics
node tools/disasm.mjs --at --ea 0x456760 --lines 55                  # 0x456798 GetTextMetricsA
node tools/disasm-fn.mjs show sub_404EE0 --lst                       # SelectObject + GetTextExtentPoint32A
echo "GetTextMetricsA: $(grep -c 'call    GetTextMetricsA' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst)"

# Q5：清两张表
node tools/disasm-fn.mjs show sub_4155B0 --lst                       # 0x4155D1 / 0x415601 / 0x41562E
node tools/disasm-fn.mjs show sub_464FD0 --lst                       # ctor 两表 + memset 0xDC4/0x18F28

# 容器（§7）：Hashtable 的数组在堆上
node tools/disasm-fn.mjs show sub_415460 --lst                       # vftable +0 / 0x4B / 0xC0
node tools/disasm-fn.mjs show sub_415530 --lst                       # +8/+0x10/+0x14 + 0x415596 count=0
node tools/disasm-fn.mjs show sub_4149D0 --lst                       # 28 B 元素 resize
node tools/disasm-fn.mjs show sub_434910 --lst                       # rehash: 40C880/4149D0/40CAD0
```

---

## 11. 给父级的四句话

1. **rich 路径的 query/insert 完全自包含**：同函数、同 6 字节栈缓冲、7 条写全在 lookup 之前、
   insert 用 `strlen`+`std::string::assign`（无 2 字节上限）。**两处 key 指针不必改。**
2. **bitmap 路径没有缓存**（`sub_46F2D0` 不碰 `+0xD74`，也不调 `sub_46FB90`）；`sub_46FB90` 与
   `sub_4742F0` 都不在 `0x204` 链上（它们由全局 `DrawMode` `Engine+0xA30D0` 分派）。
3. **外部 5 个调用方 + metrics + 表 ② 都不读 key、不按字体判 key**；`+0x18ED8` 是竖排表，
   `0x204` 不用它。POC 最小改动 = **解码 `region`（`0x4712A0`）一处**；若非要前缀，
   现有原语**没有等长落点**，而私有表让它失去必要。
4. **唯一外部依赖是容器**：`Font` 内嵌的两个 `Hashtable<int>` 的数组在 guest 堆上
   （每表 ≈131 KB），Font 的 memcpy 副本会共享 ⇒ **fork 初始化必须把两张表的数组私有化**
   （`+0x18`/`+0x1C`/`+0x20` 28 B 节点数组；`+0x28`/`+0x2C`/`+0x30` dword 值数组；`+8`/`+0xC=75`/`+0x10`/`+0x14`/`+4`），
   否则第 3073 个 key 的 rehash（`sub_434910`）会把另一方的数组 free 掉。
