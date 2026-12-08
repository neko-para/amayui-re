# P2「fork 接 `0x204`」可执行设计（只读逆向分析）

- 需求：`REQ-01M98EPG7NBC2Q4JPKFHKSC2WB` 的 P2
- fork 口径（用户 2026-12-08）：**分配一个新脚本 opcode**，其 handler 是现有 `0x204` handler 的**纯副本**；
  只改副本里的**解码**（CP932 字节串 → UTF-8）+ **字体对象接缝**（charset 134 / code_page 65001 ⇒ `FontFace::Std`）；
  **原 `0x204` / 原 handler 一行不动**。
- 本文只做只读分析：没改任何源文件、没构建、没 commit。产物只落 `.tmp/p2-204/`。
- 锚点一律是 **EA**；`.c` / `.lst` 的行号只在"命令读数"里出现，**不当锚**。

---

## 0. 结论摘要（先看这 12 行）

1. 两处解码区都**跨 8 个基本块**、区块尾部是**多条条件跳转**、各有**两个出口**（draw / blank）。
   ⇒ P1 的"整块替换"**结构上做不到**：解码区里唯一满足 P1 形状（块尾 = 静态 `jmp` / 顺序落空）的块是
   `0x46F4F5`（`jmp`，只管 `0x8140` 特例）与 `0x46F4F7`（落空，只管 <0x80 的单字节跳过），**都不含解码**。
2. **必须扩生成器**（不是换方案）：至少要 4 条新条目类型 —— `call` 重定向、块内单指令改写（长度不变）、
   **单入口多出口的 `region` → shim（shim 返回值选后继）**、私有 opcode 常量的生成物出口。
3. 最小 clone 集（默认走"另一条路径"时）= `0x423390` + `0x456710` + `0x471180`，块首足迹 **3 506 B** ⇒ **放得进 4 KiB**。
   若只 clone `0x46F2D0` 版则 **2 260 B** ⇒ 也放得进。**四个全 clone = 5 430 B ⇒ 放不进**。
4. ★ **`[字体对象+0x55C]` 不是"量度开关"，是 spec 已登记的「绘制模式」**（`0x78` 写它，**初值 1**）。
   ⇒ 默认值下 `sub_456710` 走的是 **`sub_471180`**，不是 `sub_46F2D0`。需求单"`0x46F2D0` = 绘制路径"的说法
   只在绘制模式 = 0 时成立 ⇒ **必须先实测**（第 6 节给出读数方法），否则 clone 集会选错。
5. 把 `+0x55C` 置 0「强制走 draw」**需要整份字体对象拷贝**（不能改 stock 对象），而该对象 ≥ `0x39644` B
   且有脚本写入同步问题。**更省的等价物 = 克隆里 2 字节分支改写**：`0x4567C1 jz` → `jmp`（强制 draw）
   或 → `nop nop`（强制另一条）。**不需要对象拷贝。**
6. 字体接缝**不需要动 `lea ecx,[esi+14D30h]`**：码页/face 由 **DC 里选中的 HFONT** 决定
   （`gdiEffectiveFont(dc->state)`），所以只要克隆里的字体槽读取改成读**宿主 fork HFONT/LOGFONT**
   即可（`mov reg,[ebx+disp32]` 6 B → `mov reg,[abs32]` 6 B，**长度不变**）。
7. `0x204` 的 handler 表项 = `engine+0xA509C+0x204*4`；写点只有一处：`0x416A88`。注册新 opcode =
   在 `0x4BAA3F`（引擎单例发布之后）写 `engine+0xA509C+op*4 = 副本根`；opcode 必须 `< 0x400`
   （派发器界限 `0x412836 cmp eax,400h`）。
8. `sub_456710` **只有 2 个调用点**：`0x4233D9`（`0x204`）与 `0x423466`（`0x205`）。克隆 `0x456710` 后
   **只改 `0x4567D5` / `0x4567FE`**，`0x205` 那条边保持 stock。
9. ★ **fork 保留段的头 0x18 字节已被运行期合成 EA 占用**（`0x7FFEF000` kernel32 / `0x7FFEF004` 定时器 /
   `0x7FFEF008` 续延 / `0x7FFEF00C` audio feeder / `0x7FFEF010` SEH 派发 / `0x7FFEF014` handler 返回）。
   `lift_gen.cpp` 与 `aot-fork.md` 说"`[0x7FFEF000,0x7FFF0000)` 是唯一没用掉的空档"**不准确**
   ⇒ 副本基址必须从 `0x7FFEF018` 起（可用 4 072 B，不是 4 096）。
10. `sub_404EE0`（blank 路径的量度）**按 CP932 规则拼 1~2 字节再 `GetTextExtentPoint32A`**
    ⇒ 在 65001 下对任何 ≥ 0x80 的码都**静默算错**（U+3000 → 拼成 `30 00` → `strlen`=1 → 量的是 `'0'`）。
    ⇒ shim 的后继策略：**只有 U+0020 与 <0x20 的控制码走 blank，其余一律 draw**（U+3000 必须走 draw）。
11. 非 BMP 明确不支持（`uChar` 只有 16 位：`0x46F5B6 movzx esi,di`）；建议 U+FFFD + 一次性 warn，⛔ 不用静默截断。
12. 最大风险：**绘制模式默认为 1**（⇒ 必须改 `sub_471180`）；其次是「副本 EA 与合成 EA 组撞车」与
    「blank 路径在 65001 下的量度错」。

---

## 1. 已核事实（引用 + 我的校验）

| # | 事实 | 锚（EA） | 我怎么核的 |
|---|---|---|---|
| 1 | `0x204` handler 读 4 个操作数、`lea ecx,[esi+14D30h]`、`call sub_456710` | `0x4233D3` / `0x4233D9` | `disasm-fn show sub_423390 --lst`（29 行） |
| 2 | 表项写点：`mov [esi+0A58ACh], offset sub_423390`（0xA58AC−0xA509C = 0x810 = 0x204×4） | `0x416A88` | `disasm.mjs --search --match 423390`（8 处，其中唯一写点） |
| 3 | `0x205` handler 同形，也 `lea ecx,[esi+14D30h]` + `call sub_456710` | `0x423460` / `0x423466` | `disasm-fn show sub_4233E0 --lst` |
| 4 | `sub_456710` 两个分支调用：`call sub_471180`（`[esi+55Ch]!=0`）/ `call sub_46F2D0`（`==0`） | `0x4567D5` / `0x4567FE` | `disasm-fn show sub_456710 --lst`（106 行） |
| 5 | `sub_456710` 调用方**只有** 2 个：`sub_423390` / `sub_4233E0` | — | `disasm-fn callers sub_456710` |
| 6 | `sub_46F2D0` 调用方 3 个：`sub_455ED0` / `sub_456710` / `sub_46FA60` | — | `disasm-fn callers sub_46F2D0` |
| 7 | `sub_471180` 调用方 3 个：`sub_455ED0` / `sub_456710` / `sub_4742F0` | — | `disasm-fn callers sub_471180` |
| 8 | 派发器：`cmp eax,400h` / `mov edx,[esi+eax*4+0A509Ch]` / `call edx` | `0x412836` / `0x412843` / `0x41284A` | `disasm.mjs --at --ea 0x412820 --lines 25` |
| 9 | 引擎单例发布：`0x4BAA2E call sub_415640` → `0x4BAA3A mov ds:dword_55E1BC, eax` | `0x4BAA2E` / `0x4BAA3A` | `disasm.mjs --at --ea 0x4BAA20 --lines 20`；`disasm.mjs --search --match "call    sub_415640"`（1 处） |
| 10 | 两处解码循环的形状（lead 判定 / 16 位打包 / 清字节 / 0x8140 特例） | 见 §2 表 | `disasm.mjs --at --ea 0x46F3C6 --lines 200`、`disasm-fn show sub_471180 --lst --lines 1200` |
| 11 | 基本块边界（**生成器口径**，不是我的肉眼切分） | 见 §2 表 | `emulator-lift-gen --dump-blocks`（§8 命令 3） |
| 12 | 绘制模式 = `0x78` 写的字段、**初值 1** | 写点 `0x41F476`（`mov [esi+55Ch], eax`），表项 `0xA527C` ⇒ opcode 0x78 | `disasm.mjs --at --ea 0x41F400 --lines 45`；spec 规则 `CORE-OPS-LIST-SUBSYSTEM-SET-TAIL`（`data/spec/chapters/60-ops-list.md` 的「写一个字体对象字段并尾跳：opcode 0x78 / 0x2db」节） |
| 13 | `sub_404EE0` 按 CP932 规则拼字节再量度 | `0x404EF7`（`cmp ax,cx`，0x100 分界）/ `0x404F09`（`[ebp+var_3] = al`）/ `0x404F50 call GetTextExtentPoint32A` | `disasm-fn show sub_404EE0 --lst` |
| 14 | `GetGlyphOutlineA` 的码页/face 来自 **DC 当前字体** | `gdi32_font.cpp` 的 `gdiEffectiveFont(dc->state)` | 读 `src/win32-shim/gdi32_font.cpp` 的 `shimGetGlyphOutlineA` |

---

## 2. 基本块与指令区间（生成器口径）

### 2.1 `sub_46F2D0`（0x204 请求体的 bitmap 路径；`[+0x55C]==0` 时进入）

整函数（**组件口径**）：146 块 / 554 条指令 / 1929 B / 块首跨度 `0x46F2D0..0x46FA53`。

解码区（8 块 / 35 条指令 / 115 B）：

| 块首 EA | 字节数 | 指令数 | 块内容（摘要） | 块尾 | 后继 |
|---|---|---|---|---|---|
| `0x46F3C6` | 19 | 7 | `mov eax,[ebp+var_64]` / `movzx edi,[eax]` / `xor esi,esi` / `mov var_4C,esi` / `mov var_54,edi` / `cmp edi,20h` | `jb` | `0x46F3DE`(t) / `0x46F3D9`(f) |
| `0x46F3D9` | 5 | 2 | `cmp edi,7Fh` | `jb` | `0x46F3EE`(t) / `0x46F3DE`(f) |
| `0x46F3DE` | 16 | 3 | `lea ecx,[edi-0A0h]` / `cmp cx,3Fh` | `ja` | `0x46F4C0`(t) / `0x46F3EE`(f) |
| `0x46F3EE` | 16 | 5 | `mov byte [eax],0` / `inc eax` / `mov var_64,eax` / `cmp edi,20h` | `jz` | `0x46F4FB`(t) / `0x46F3FE`(f) |
| `0x46F4C0` | 13 | 4 | `mov edx,80h` / `mov byte [eax],0` / `cmp di,dx` | `jb` | `0x46F4F7`(t) / `0x46F4CD`(f) |
| `0x46F4CD` | 40 | 11 | 2 字节打包（`movzx ecx,[eax+1]` / `shl edi,8` / `add di,cx` / `mov byte [eax+1],0` / `add eax,2` / `var_54/var_64` 回写 / `cmp di,8140h`） | `jnz` | `0x46F3FE`(t) / `0x46F4F5`(f) |
| `0x46F4F5` | 2 | 1 | `jmp short loc_46F4FB` | **静态 `jmp`** | `0x46F4FB` |
| `0x46F4F7` | 4 | 2 | `inc eax` / `mov var_64,eax` | **落空** | `0x46F4FB` |

- 出口（唯一两条）：**`0x46F3FE`（draw）** 与 **`0x46F4FB`（blank/跳过）**。离开解码区的边恰好 5 条：
  `0x46F3EE jz→0x46F4FB`、`0x46F3EE 落空→0x46F3FE`、`0x46F4CD jnz→0x46F3FE`、
  `0x46F4F5 jmp→0x46F4FB`、`0x46F4F7 落空→0x46F4FB`。
- 入口（唯一）：`0x46F3C0 jz` 之后的落空（`0x46F3BA→0x46F3C6`）与回边 `0x46F9FF jnz→0x46F3C6`
  （`disasm.mjs --search --match "loc_46F3C6"` 只命中 `0x46F9FF` 与块首本身）。
- **区里没有 `call`** ⇒ 这 8 个块都不是 `entries`（派发入口）⇒ 从 CFG 里摘掉它们不影响 trampoline。
- **P1 可替换的块**：只有 `0x46F4F5`（静态 `jmp`）与 `0x46F4F7`（落空）。两者都在**跳过支**上，
  **不含任何解码逻辑** ⇒ **P1 换不出 UTF-8**。

### 2.2 `sub_471180`（`[+0x55C] != 0` 的路径；**默认 1 ⇒ 现实中走这条**）

整函数：209 块 / 917 条指令 / 3164 B（块首跨度 `0x471180..0x471DE1`，3170 B）。

解码区（8 块 / 35 条指令 / 108 B）：

| 块首 EA | 字节数 | 指令数 | 块内容（摘要） | 块尾 | 后继 |
|---|---|---|---|---|---|
| `0x4712A0` | 19 | 7 | `mov eax,[ebp+var_5C]` / `movzx esi,[eax]` / `xor ecx,ecx` / `mov var_48,ecx` / `mov [ebp+SubStr],esi` / `cmp esi,20h` | `jb` | `0x4712B8`(t) / `0x4712B3`(f) |
| `0x4712B3` | 5 | 2 | `cmp esi,7Fh` | `jb` | `0x4712C4`(t) / `0x4712B8`(f) |
| `0x4712B8` | 12 | 3 | `lea edx,[esi-0A0h]` / `cmp dx,3Fh` | `ja` | `0x471329`(t) / `0x4712C4`(f) |
| `0x4712C4` | 15 | 5 | `mov [eax],cl` / `inc eax` / `mov var_5C,eax` / `cmp esi,20h` | `jz` | `0x471362`(t) / `0x4712D3`(f) |
| `0x471329` | 12 | 4 | `mov edx,80h` / `mov [eax],cl` / `cmp si,dx` | `jb` | `0x47135E`(t) / `0x471335`(f) |
| `0x471335` | 39 | 11 | 2 字节打包（`movzx edx,[eax+1]` / `shl esi,8` / `add si,dx` / `mov [eax+1],cl` / `add eax,2` / `movzx esi,si` / `var_5C` / `SubStr` 回写 / `cmp si,8140h`） | `jnz` | `0x4712D3`(t) / `0x47135C`(f) |
| `0x47135C` | 2 | 1 | `jmp short loc_471362` | **静态 `jmp`** | `0x471362` |
| `0x47135E` | 4 | 2 | `inc eax` / `mov var_5C,eax` | **落空** | `0x471362` |

- 出口：**`0x4712D3`（draw，第一块是 `add esi,0FC0h` 的 PUA 判定）** 与 **`0x471362`（blank）**。
  离区边 5 条：`0x4712C4 jz→0x471362`、`0x4712C4 落空→0x4712D3`、`0x471335 jnz→0x4712D3`、
  `0x47135C jmp→0x471362`、`0x47135E 落空→0x471362`。
- 入口：回边 `0x471D8A jnz loc_4712A0` + `0x471291 jz` 之后的落空（经 `0x47129D lea ecx,[ecx+0]`）。
- 注意与 `0x46F2D0` 的**寄存器角色不同**：字符在 **`esi`**（不是 `edi`），码槽是 **`[ebp+SubStr]`(-0x40)**、
  指针槽是 **`[ebp+var_5C]`(-0x5C)**、清零槽是 **`[ebp+var_48]`(-0x48)**。
- 同样：区里没有 `call` ⇒ 8 个块都不是 `entries`；同样只有 `0x47135C` / `0x47135E` 是 P1 形状（都在跳过支）。

### 2.3 最小可替换区间（判据）

| 函数 | 最小可替换区间 | 是否在一个基本块内 | 是否跨块 | 尾部是否条件跳转 |
|---|---|---|---|---|
| `sub_46F2D0` | `0x46F3C6..0x46F4F8`（块 `0x46F3C6/3D9/3DE/3EE/4C0/4CD/4F5/4F7`，115 B / 35 insn） | **否** | **是，8 块** | **是**（6 条 `jcc`） |
| `sub_471180` | `0x4712A0..0x47135F`（块 `0x4712A0/2B3/2B8/2C4/329/335/35C/35E`，108 B / 35 insn） | **否** | **是，8 块** | **是**（6 条 `jcc`） |

⇒ 结论：**解码不是"块内一段"**，也不是"尾部一条静态 jmp"。P1 的 `block → shim`（整块替换 + 原块尾定后继）
在结构上无法表达"替换解码并选择后继"。

---

## 3. UTF-8 方案

### 3.1 要替换哪段、为什么必须"一次 shim + 选后继"

- 解码的**判定**（`0x46F3D4`/`0x46F3D9`/`0x46F3DE` 的 lead 分类）与**指针推进**（`0x46F3F1`/`0x46F4DE`/`0x46F4F7`）
  与**第一次读字节**（`0x46F3C9`）**交错在三个不同块里** ⇒ 不存在"只换一条指令"的解：
  - 换 `0x46F3C9`（`movzx edi,[eax]`）不行：后面的 `cmp edi,20h`/`cmp edi,7Fh`/`lea ecx,[edi-0A0h]`
    会把**码点**当**字节**再分类一遍，而 `0x46F3EE`/`0x46F4C0` 又会**第二次**推进指针。
  - 换 `0x46F3EE` 或 `0x46F4CD` 不行：前缀已经把 `var_54/var_64` 写成字节语义。
- ⇒ 只能**整段接管**：把 8 个块换成一个 shim 块（原块首 `0x46F3C6` 保留为 shim 块的 EA ⇒
  `0x46F3BA` 的落空与 `0x46F9FF` 的回边**天然指向新块**，CFG 不用改边）。

### 3.2 shim 契约（寄存器 / 局部 / guest 内存）

`lift_fork_utf8_step(ptr %st, ptr %mem, i32 <块首 EA>)`（**P1 的 shim 签名已经够用**，不需要新参数）。

**`sub_46F2D0` 版（bitmap 路径）**

| 项 | 具体 | 证据 EA |
|---|---|---|
| 读：当前字节指针 | `[ebp+var_64]` = `[ebp-0x64]` | `0x46F3C6` |
| 读 / 清：消费的字节 | `byte [p]`（读）、`[p]`、`[p+1]` 写 0 | `0x46F3C9` / `0x46F3EE` / `0x46F4C5` / `0x46F4DA` |
| 写：码槽 | `[ebp+var_54]` = `[ebp-0x54]` = **16 位码** | `0x46F3D1` / `0x46F4E6` |
| 写：推进后的指针 | `[ebp+var_64]` | `0x46F3F2` / `0x46F4E9` / `0x46F4F8` |
| 写：清零槽 | `[ebp+var_4C]` = 0 | `0x46F3CE` |
| GPR：码 | **`edi`**（下游用 `di`；`0x46F5B6 movzx esi,di` 才取低 16 位） | `0x46F3C9` / `0x46F4D7` |
| GPR：`esi` 必须 = 0 | 下游 `0x46F3FE`/`0x46F406`/`0x46F40E` 拿 `esi` 当 0 比较 | `0x46F3CC` |
| GPR：`eax` = 推进后的指针 | 下游会覆盖，但保持与 stock 同形 | `0x46F3C6` / `0x46F3F1` |
| 返回 | 后继下标：`0 → 0x46F3FE`(draw)，`1 → 0x46F4FB`(blank) | — |

**`sub_471180` 版（默认路径）**：同形，但 **`esi` 才是码**（`0x4712A3` / `0x471345`）、码槽 = `[ebp+SubStr]`(-0x40)
（`0x4712AB` / `0x471350`）、指针槽 = `[ebp+var_5C]`(-0x5C)、清零槽 = `[ebp+var_48]`(-0x48)（`0x4712A8`）、
`ecx` = 0（`0x4712A6`）、`eax` = 指针（`0x4712A0`）；出口 `0` → `0x4712D3`，`1` → `0x471362`。
★ 注意 `0x4712D3` 自己会 `add esi,0FC0h`（`0x4712D3`）⇒ shim 必须写**未加偏移**的码。

**返回后原块哪条指令继续**：不是"继续某条指令"，而是**进 draw 首块 / blank 首块**
（`0x46F3FE` 或 `0x46F4FB`；`0x4712D3` 或 `0x471362`）。⇒ **是，需要 shim 选择后继**；
若生成器只支持单后继，就必须先放弃 blank 支（见 §3.4 的代价）。

### 3.3 1/2/3/4 字节与特例

| 输入 | 处理 | 落点 / 说明 |
|---|---|---|
| `0x00` | **不进 shim**：`0x46F9F9` / `0x471D8A` 的 `cmp byte [..],0` 先终止循环 | `0x46F9F9` / `0x471D8A` |
| `0x01..0x1F` | 1 字节，`cp` = 该字节；后继 = **blank**（与 stock 的 `<0x20` 同落点） | stock 落点：`0x46F4C0`→`0x46F4F7`→`0x46F4FB` |
| `0x20`（空格） | 1 字节；后继 = **blank**（stock 在 `0x46F3F5 cmp edi,20h` / `0x4712CA cmp esi,20h` 就这么做，且 blank 里的 `sub_404EE0` 对 0x20 是**合法单字节 UTF-8**） | `0x46F3F5` / `0x4712CA` |
| `0x21..0x7E` | 1 字节；后继 = draw | — |
| `0x7F`、`0x80..0xC1` 作 lead | **非法 UTF-8** ⇒ 一次性 warn + U+FFFD（消费 1 字节）+ draw（⛔ 不能死循环） | — |
| `0xC2..0xDF` + 1 trail | 2 字节 ⇒ `cp` = `0x80..0x7FF` | — |
| `0xE0..0xEF` + 2 trail | 3 字节 ⇒ `cp` = `0x800..0xFFFF`；**`0xD800..0xDFFF` 拒绝**（U+FFFD） | — |
| `0xF0..0xF4` + 3 trail | 4 字节 ⇒ `cp` ≥ 0x10000 ⇒ **非 BMP，明确不支持**（`uChar` 只有 16 位：`0x46F5B6 movzx esi,di`；`gdiDecodeChar` 收 `uint32` 但 GDI 的 `uChar` 是 WORD）。处置 = **U+FFFD + 一次性 warn**，⛔ 不静默截断、⛔ 不崩 | — |
| 截断（`E0 80` 后遇 `00`）/ 过长编码 | 非法 ⇒ U+FFFD，消费已读字节 | — |
| **U+3000（全角空格）** | **走 draw**（stock 的对应物是 CP932 `0x8140`，走 blank）。**⛔ 不能走 blank**：`sub_404EE0` 会把 0x3000 按 CP932 拼成 `30 00`，`strlen`=1 ⇒ **量到 `'0'` 的宽度**（`0x404EF7`/`0x404F09`/`0x404F3E`） | — |
| `0x8140` 特例 | **必须消失**：它是 CP932 里 U+3000 的编码（`0x46F4E1`/`0x47134B` 的字面量）。UTF-8 下没有任何字节串会解出 0x8140 这个"特例码"；⛔ 不要把它翻译成"码点 == 0x8140 ⇒ blank" | — |
| 半角片假名区（stock `0xA0..0xDF` 单字节） | UTF-8 下 U+FF61..U+FF9F 是 3 字节；不要保留"单字节 0xA0..0xDF"分支 | — |

补充：字符串缓冲仍是 `strlen(utf8)+1`（`0x46F35D`..`0x46F374`），**UTF-8 字节数 ≤ 缓冲字节数**（我们不解码成数组、
不扩容）⇒ 不存在越界。`strlen` 对 UTF-8 无 NUL 问题。

### 3.4 后继策略的两个选项（给用户/父级裁决）

| 选项 | shim 返回 | 保留 stock 行为 | 代价 |
|---|---|---|---|
| **A（推荐）2 出口**：`0x20`/`<0x20` → blank，其余 → draw | 需要 `switch`（0/1） | 空格与控制码的落点、宽度与 stock 一致 | 生成器必须支持"shim 选后继"（多出口 `region`） |
| B 单出口：一律 → draw（空格当字形画，靠 `GetGlyphOutlineA` 的 `gmCellIncX` 推进） | 只要 `br` | 空格改由字形的 advance 决定（stock 是 BlankExtentMode 量度）⇒ **宽度可能与 stock 不同**（fork 独有文本，风险可控） | 生成器只需"单出口 region" |

★ 两者都**不能**把 U+3000 / 任何 ≥0x80 的码丢进 blank（§3.3）。若选 B，则"控制码"建议在 shim 里**内部吞掉**
（循环读下一个字节）后仍返回 draw，避免给 `GetGlyphOutlineA` 送控制码。

---

## 4. callsite 链与注册路径

### 4.1 最小 clone 集（两套，二选一，见 §6.1）

| 方案 | clone 集 | 足迹（块首跨度之和） | 4 KiB 可用 4 072 B |
|---|---|---|---|
| **D（draw/bitmap）** | `0x423390` + `0x456710` + `0x46F2D0` | 79 + 257 + 1924 = **2 260 B** | ✅ 余 1 812 B |
| **R（rich/默认）** | `0x423390` + `0x456710` + `0x471180` | 79 + 257 + 3170 = **3 506 B** | ✅ 余 566 B |
| 全 clone | 四个 | 5 430 B | ❌ 差 ~1 358 B |

（足迹 = `last_block_start − first_block_start + 1`，因为生成器要求**每个块首**都落在保留段里，
而不是要求字节跨度：`lift_gen.cpp` 的 `applyForks` 守卫 2。数字来自 §8 命令 3 的 `--dump-blocks`。）

### 4.2 必须重定向的 `call rel32`（站点 → 当前目标 → 期望目标）

| # | 站点 EA | 指令 | 当前目标 | 期望目标 | 备注 |
|---|---|---|---|---|---|
| 1 | `0x004233D9` | `call sub_456710`（E8 rel32） | `0x00456710` | clone(0x456710) `0x7FFEF070` | 在 clone(0x423390) 里；**不改** stock 的同一字节 |
| 2 | `0x004567D5` | `call sub_471180` | `0x00471180` | clone(0x471180) `0x7FFEF180` | 方案 R 必改；方案 D 不必（该边被 §4.4 的分支改写置为不可达） |
| 3 | `0x004567FE` | `call sub_46F2D0` | `0x0046F2D0` | clone(0x46F2D0) `0x7FFEF180`（方案 D 与方案 R 共用同一个槽位，二者互斥） | 方案 D 必改；方案 R 不必（不可达） |
| — | `0x00423466` | `call sub_456710`（`0x205` handler） | `0x00456710` | **保持 stock** | `0x205` 不在本单范围 |
| — | `0x00455ED0` / `0x0046FA60` / `0x004742F0` | 其它调用方 | stock | **保持 stock** | 它们用原解码（CP932） |

★ 现状为什么不够：`applyForks` 的 EA 平移只对"目标也在同一源单元块集里"的转移重算位移
（`if (src.blocks.count(old_target))`）。跨单元的 `call`（上表 1/2/3）**原地不动** ⇒ 不改就还是 stock 函数。
这就是"必须有 `call` 重定向原语"的硬理由。

### 4.3 handler 表注册路径（新 opcode）

| 项 | 值 / EA | 证据 |
|---|---|---|
| 表基址 | `engine + 0xA509C`，1024 项（0x400），步长 4 | `0x412843 mov edx,[esi+eax*4+0A509Ch]`；`0x412836 cmp eax,400h` |
| `0x204` 槽 | `0xA509C + 0x810 = 0xA58AC` | `0x416A88`（唯一写点，`--search` 命中 1 处） |
| 表填充者 | `sub_415640`（`_WinMain@16` 里 `0x4BAA2E` 调一次） | `0x4BAA2E` |
| 引擎单例发布点 | `0x4BAA3A mov ds:dword_55E1BC, eax` | `0x4BAA3A`；`sub_46F2D0`/`sub_471180` 也读 `ds:dword_55E1BC`（`0x46F4FB`/`0x46F936`） |
| **建议 patch 点** | 指令钩子挂在 `0x4BAA3F`（单例已写、任何脚本还没跑），写 `mem32(engine+0xA509C+op*4, 副本根)` | 0x4BAA2E 之后的下一条非跳转指令 |
| opcode 取值 | `< 0x400`；建议私有段 `0x3F0..0x3FF`（先扫 941 视图 + `opcode-table.json` 确认游戏不用） | 派发器上界判据 |

★ 需要生成器把"副本根 ↔ 私有 opcode"写成**生成物常量**（§5 的 `opcode` 条目），否则宿主侧会出现第二个
手写 EA 字面量（`AGENTS.md` §12.8 第 2 条的口径虽然针对 shim 续延，但"字面量只留一份"同理）。
★ 钩子语义待核：`InstrHook` 是**执行前**还是**执行后**触发。若是执行前，patch 点应挂 `0x4BAA3F`
（此时 `dword_55E1BC` 已经是引擎）；若执行后，可挂 `0x4BAA3A`。

### 4.4 强制分支（替代"置 `+0x55C`=0"）

| 目标 | 改动 | 字节 | 语义 |
|---|---|---|---|
| 只走 bitmap（`sub_46F2D0`） | `0x4567C1 jz rel8` → `jmp rel8`（`74 2A` → `EB 2A`） | 2 → 2 | 无条件跳到 `0x4567ED`（draw 支） |
| 只走 rich（`sub_471180`） | `0x4567C1 jz rel8` → `nop nop`（`74 2A` → `90 90`） | 2 → 2 | 永不跳 ⇒ 落进 `0x4567C3`（rich 支） |

- `0x4567BF test edx,edx` / `0x4567C1 jz short loc_4567ED` / `0x4567C3 push edx`（`disasm-fn show sub_456710 --lst`）。
- 改 `jz`→`nop` 后**块尾不再是控制流** ⇒ 块模型要把 `terminated` 重算成 false，落空后继 = `0x4567C3`
  （它本来就是块首）。生成器必须做这件事，否则会发出一条"jcc 到不存在的边"。
- 与"置 `+0x55C`=0"相比：**不需要**字体对象拷贝、**不依赖**该字段当前值、**不改** stock 对象。

---

## 5. 生成器原语（最小集）

### 5.1 `aot/fork.txt` 草案（伪语法）

```text
# ---- 1. 三个副本（方案 R：fork 默认走的 rich 路径；4 KiB 内 3 506 B）----
#   落位（块首跨度：79 / 257 / 3170；末块首 0x7FFEF066 / 0x7FFEF170 / 0x7FFEFDE1 < 0x7FFF0000）
clone  dst=0x7FFEF018 src=0x00423390
clone  dst=0x7FFEF070 src=0x00456710
clone  dst=0x7FFEF180 src=0x00471180

# ---- 2. 私有 opcode 注册（生成物里出一条 常量，宿主 patch 表项时只读它）----
opcode dst=0x7FFEF018 op=0x3F0

# ---- 3. clone 内部的 call 重定向 ----
call   dst=0x7FFEF018 at=0x004233D9 -> target=0x7FFEF070   # call sub_456710 → clone
call   dst=0x7FFEF070 at=0x004567D5 -> target=0x7FFEF180   # call sub_471180 → clone
# （方案 R 下 0x4567FE 保持 stock 即可；若同时 clone 0x46F2D0 则再加一行 —— 但那会超 4 KiB）
# call dst=0x7FFEF070 at=0x004567FE -> target=0x7FFEF????

# ---- 4. 强制分支（只保留一条渲染路径；2 字节、长度不变）----
insn   dst=0x7FFEF070 at=0x004567C1 -> branch never     # jz rel8 → nop nop（总是 rich 支）
#   方案 D 则是：  insn dst=0x7FFEF070 at=0x004567C1 -> branch always   # 74→EB（总是 draw 支）

# ---- 5. 解码区：单入口 / 双出口 → 宿主 shim（shim 返回 0/1 选后继）----
region dst=0x7FFEF180 at=0x004712A0 \
       absorbs=0x004712B3,0x004712B8,0x004712C4,0x00471329,0x00471335,0x0047135C,0x0047135E \
       exit=0x004712D3,0x00471362 -> shim=lift_fork_utf8_step
#   方案 D（3 506 → 2 260 B）：
# region dst=0x7FFEF180 at=0x0046F3C6 \
#        absorbs=0x0046F3D9,0x0046F3DE,0x0046F3EE,0x0046F4C0,0x0046F4CD,0x0046F4F5,0x0046F4F7 \
#        exit=0x0046F3FE,0x0046F4FB -> shim=lift_fork_utf8_step

# ---- 6. 字体接缝：把 clone 里"读受管字体槽"改成"读宿主 fork 槽"（长度不变）----
insn   dst=0x7FFEF180 at=0x?????? -> load-from=[abs32 槽]   # HFONT / LOGFONT 指针，见 §6.2
```

### 5.2 四条新条目类型的契约 / 校验 / 失败模式

| 条目 | 语义 | 校验（全部 exit 2，点名 EA / 行） |
|---|---|---|
| `call dst=.. at=.. -> target=..` | 把 clone 内 `at` 处那条 `call rel32` 的目标改成 `target`，按 `target − (ea+len)` 重编码 | ① `at` 必须是该 clone 的**指令 EA**（块内任意位置）；② 该指令 op ∈ {`Call`,`Jmp`} 且 `op0.kind == Imm`；③ `target` 必须是**已发射单元根**或**同一 clone 的块首**（`⛔` 不许是任意地址）；④ 新位移必须装得进 int32；⑤ 同一 `at` 不许改两次 |
| `insn dst=.. at=.. -> <封闭形态>` | 把 clone 内**一条**指令换成等长形态；形态是**闭集合**：`load-from=<绝对地址>`（`mov reg,[abs32]`，6 B）、`branch always`（`jcc rel8`→`jmp rel8`，2 B）、`branch never`（`jcc rel8`→`nop nop`，2 B） | ① `at` 必须是**指令首**且属于该 clone；② 新形态的**编码长度必须等于原 `in.length`**（否则 exit 2，点名 EA 与两边的长度）；③ 寄存器宽度 / 操作数类必须匹配（`load-from` 只能替换"目标为 32 位 GPR 的 6 字节 load/lea"）；④ 改到控制流时**重算** `GenBlock::terminated` 与后继（`jz→nop` ⇒ 落空后继 = 原 `at+len`，而它必须已是块首）；⑤ ⛔ 不许出现"任意字节"形态（那会让"同一份 PE 字节"的口径失效） |
| `region dst=.. at=.. absorbs=.. exit=.. -> shim=..` | 副本里把 `at` 块 + `absorbs` 块**合并成一个 shim 块**（保留 `at` 的 EA ⇒ 前驱边不变），块体 = 一次宿主调用 + `switch` 到 `exit[i]` | ① `at` / `absorbs` 必须是**源单元的块首**；② `at` 不许已在 `block` 替换里出现过；③ **单入口**：`absorbs` 每块的静态前驱必须 ⊆ `{at} ∪ absorbs`（有区外前驱 ⇒ exit 2 点名那条边）；④ **出口完备且精确**：`region ∪ absorbs` 的**所有**离区边目标集合必须**等于** `exit=` 集合（多/少都 exit 2，点名边 EA）；⑤ 区里不许有 `call` / `ret` / 间接 `jmp` 块尾（返回地址所有权），也不许与 `entries`（resume EA）相交；⑥ `shim` 名合法 C 标识符；⑦ 生成的 `switch` 的 default 走 `bad:`（⛔ 不许 fallthrough） |
| `opcode dst=.. op=0x..` | 让生成物里出现一条 `私有 opcode → 副本根` 常量（进 `lift_table.inc` 或新的 `lift_private_ops.h`） | ① `op` < 0x400；② `dst` 必须是本清单里的 clone 根；③ 同一 `op` 不许出现两次；④ 该 `op` 必须不在游戏的 `opcode-table.json` 里（生成器读语料 → 冲突即 exit 2） |

### 5.3 发射形状（`region`）

```llvm
bb_<原 at EA>:                      ; ★ EA 不变 ⇒ 前驱边（落空 / jnz）不用改
  ; GPR 无条件写回 %st（与 P1 同口径；shim 是完整观察点）
  %sel = call i32 @<shim>(ptr %st, ptr %mem, i32 <原 at EA>)
  ; 之后 invalidateRegs() + flags 回 FromBase（shim 拥有本区的副作用）
  switch i32 %sel, label %bad [
    i32 0, label %bb_<exit0>
    i32 1, label %bb_<exit1>
  ]
```

- 被 `absorbs` 的块**不再发射**（从 clone 的 block map 移除；它们不是 `entries`，已核）。
- 单出口时退化成 `br label %bb_<exit0>`（一个条目类型覆盖两种用法）。
- 实现成本：`switch i32 ..., label %bad [` 已经有现成先例（`lift_gen_emit.cpp` 的入口派发处，
  也就是 `bad:` = `llvm.trap` 那条路径）⇒ `region` 的发射只是复用同一个形状，不是新造一种控制流。

---

## 6. 硬阻塞 / 未知

### 6.0 父级追加的三问（2026-12-08）

**Q1：只 clone `0x423390` + `0x456710` + `0x46F2D0` 能否放进 4 KiB？**
✅ **能**。块首跨度 79 + 257 + 1924 = **2 260 B**（不是估算：`--dump-blocks` 的逐块首清单算出来的，
见 §8 命令 3）。`4096` 里还要扣掉 `0x7FFEF000..0x7FFEF018`（24 B，被运行期合成 EA 组占用，见 §6.3）
⇒ 可用 **4 072 B**，余 **1 812 B**。示例落位：`0x7FFEF018` / `0x7FFEF070` / `0x7FFEF180`
（末块首 = `0x7FFEF180 + 1923 = 0x7FFEF903` < `0x7FFF0000`）。
★ 但这条路线有**语义代价**：默认绘制模式 = 1 时 stock 走的是 `sub_471180`（§6.1），
强制走 bitmap 会丢掉模式 1..3 的偏移/描边效果。

**Q2：必须 clone `sub_471180` 时，4 KiB 是否结构上不够？还有什么空档？**
- 只 clone `0x471180` 版：79 + 257 + 3170 = **3 506 B** ⇒ **够**（余 566 B）。
- **四个全 clone：5 430 B > 4 072 B ⇒ 结构上不够**（不是"边缘"，是差 ~1.36 KiB）。
- `GuestLayout`（`src/core/image.h`）里可用的空档：

| 区间 | 大小 | 证据 / 状态 |
|---|---|---|
| `[0x7FFE9000, 0x7FFEF000)` | **24 KiB** | 桩页 = `shim_page=0x7FFE1000` + `shim_slots=0x2000`×4 = 到 `0x7FFE9000` 为止（`image.h`）；**全仓 `src` / `tests` 没有任何 EA 落在这 24 KiB**（`grep -rn "7FFE9\|7FFEA\|...\|7FFEE"` 只命中注释）⇒ 与现有 fork 段**连续** |
| `[0x7FFFD000+0x1000, 0x7FFE0000)` | 8 KiB | 空闲，但被 `0x7FFFD000`（kernel32_string 的 locale 暂存页）与 `0x7FFE0000`（KUSER，必须留空）夹住，**不连续** |
| `[0x7FFD9000, 0x7FFFC000)` | 12 KiB | 空闲但被 `0x7FFFC000`（ddraw 设备页）与桩页隔开 ⇒ 不连续 |
| `0x7FFF0000` 及以上 | — | **已占用**：`kernel32_version.cpp` 的 `kAnsiScratchEa = 0x7FFF0000`（1 页），且 `0x7FFF0000+` 是模型里的不可访问区 ⇒ **不能向上扩** |

⇒ 结论：**扩 fork 保留段 = 改两个常量**（`kForkReservedBegin` `0x7FFEF000` → `0x7FFE9000`，
`kForkReservedEnd` 不变），总容量 4 KiB → **28 KiB**，且仍然连续。
这是**生成器的一处小改动 + 一条 `region-layout` 断言 + 文档订正**，不是"换方案"。
顺带必须写清：`0x7FFEF000..0x7FFEF018` 是**运行期合成 EA 组**，副本基址必须避开（§6.3）。

**Q3：`+0x55C` 到底是什么？**
- **它是 spec 已登记的「绘制模式」**（不是"量度开关"）：`opcode 0x78` 的 handler `sub_41F450` 就是
  `mov [esi+55Ch], eax`（`0x41F476`，`eax` = `sub_41BF50` 取的操作数）；表项 `0xA527C` = 基址 + 0x1E0 ⇒ **opcode 0x78**。
  spec 规则 `CORE-OPS-LIST-SUBSYSTEM-SET-TAIL` 明写「`0x78` 写的那一格是**绘制模式**」。
- **初值 = 1**（同一条 spec 规则的「初值不同」一条：0x78 那格初值 1、0x2db 那格初值 0）。
- 其它写点：`0x461737`（ADV 文本系统，`sub_45FF00`，从记录里拷一格）、`0x462AF8`、`0x462D9A`（写 0）。
- 其它读点：`0x45AEBF` / `0x45AFD0` / `0x45B00B` / `0x45B3F9` / `0x45B51B`（与 0、3 比较）、
  `0x471B25`（`cmp [ebp+arg_18],2`，而 `arg_18` 就是 `sub_456710` 传进来的 `[+0x55C]`）。
- **在 `0x204` 路径下的值：未实测** ⇒ **不能假设它 = 0**。
  - 由 `0x4567B9 test edx,edx` / `0x4567C1 jz` / `0x4567FE call sub_46F2D0` 可知：**= 0 才走 `sub_46F2D0`**；
    ≠ 0 走 `sub_471180`。**结合"初值 1" ⇒ 默认走 `sub_471180`**。
  - 且 `sub_46F2D0` 体内**一次也没读 `+0x55C`**（`grep 55Ch` = 0 次），`sub_471180` 也没读（只读参数）。
- **"置 0 强制走 draw" 不是免费午餐**：`+0x55C` 在**引擎唯一的字体对象**里（`Engine+0x14D30`），
  stock `0x204` 也读同一份 ⇒ 要"fork 一份值为 0 的"，必须**整对象拷贝**（该对象被访问到 `+0x39640`，
  即 ≥ `0x39644` B），而且 `0x78`/`0x461737` 会继续往 **stock** 那份写 ⇒ **fork 那份要不要同步**是个新问题。
  ⇒ 推荐用 §4.4 的 2 字节分支改写代替（不改对象、不看值）。
- **证伪条件（必须先跑）**：在 `0x204` 派发（`0x41284A` 前后）或 `0x4567B9` 处读
  `[engine+0x14D30+0x55C]`：
  - 读到 **0** ⇒ 默认走 `sub_46F2D0` ⇒ 方案 D（2 260 B）成立，需求单的措辞正确；
  - 读到 **1（或 2/3）** ⇒ 默认走 `sub_471180` ⇒ **必须**方案 R（3 506 B），需求单的
    "`0x46F2D0`（绘制路径）"要订正为"绘制模式 = 0 的路径"。

### 6.1 最大风险：路径选错 = 整个 P2 白做

> ⚠ **跨 agent 口径不一致（需要父级裁决）**：同目录的 `font-object.md`（字体侧分析）与需求单都按
> "`0x204` 真正画字走 `sub_46F2D0`"（其字体槽证据是 `0x46F4A1/0x46F4AD`）来铺，而本节按
> **spec 的"绘制模式初值 1"** 推出默认走 `sub_471180`。两者不是谁写错 —— 是**同一个未测量的事实**
> （`+0x55C` 在 `0x204` 绘制时刻的值）。⇒ **这个读数应该先做掉**，再决定 clone 集与字体接缝站点。
> `+0x55C` 的语义（绘制模式）两侧一致，不冲突。

| 风险 | 现在能说什么 | 怎么判死 |
|---|---|---|
| **默认绘制模式 = 1 ⇒ 真跑的是 `sub_471180`** | spec 明写初值 1（`CORE-OPS-LIST-SUBSYSTEM-SET-TAIL`）；`sub_46F2D0` 从不读该格 | 读 `[Engine+0x14D30+0x55C]` 的实测值（上面 Q3 的证伪条件） |
| 强制单路径会**丢效果**：模式 1..3 的偏移/描边只存在于 rich 支 | `0x471A0E cmp arg_18,1` / `0x471B25 cmp arg_18,2` 是 rich 支自己的模式分支 | 截同一段文本（模式 1 / 3）比对像素 |
| 强制 rich 支（`jz`→`nop`）会**让模式 0 也进 rich 支**（stock 从不会这样调） | rich 支对 `arg_18` 只做 `==1` / `==2` 判定 | 把绘制模式设 0 跑一遍 fork 文本，看是否只是一遍绘制、无异常 |

### 6.2 字体接缝（留给字体 agent 的接口，不在本单）

- **不需要**动 `0x4233D3 lea ecx,[esi+14D30h]`：码页/face 由 **DC 里当前选中的 HFONT** 决定
  （`gdi32_font.cpp` 的 `shimGetGlyphOutlineA` → `gdiEffectiveFont(dc->state)`；
  `desc.charset = rd8(lf+23)` 来自那个 LOGFONT）。
- 所以最小接缝 = 把 clone 里**取字体槽**的那几条改成取**宿主 fork 槽**（长度不变）：

| 站点 EA | 原指令 | 建议形态 | 作用 |
|---|---|---|---|
| `0x46F413`（方案 D） | `mov edx,[ebx+43Ch]`（6 B） | `mov edx,[abs32]`（6 B） | 主 HFONT：默认 GGO 用的字体 |
| `0x46F451` | `lea esi,[ebx+4D0h]`（6 B） | `mov esi,[abs32]`（6 B） | LOGFONT（0x3C B）→ 半角支 `sub_458A30` 建字体的来源（`0x46F44C..0x46F460`） |
| `0x46F4AD` / `0x46F567` | `mov edx,[ebx+39640h]` / `mov ecx,[ebx+3963Ch]` | 同上 | PUA/AGE Extend 字体（UTF-8 文本不用，但改了更安全） |
| 方案 R 的对应站点 | 由字体 agent 在 `sub_471180` 的 `SelectObject` 段定位 | 同上 | — |

- 宿主侧要点：fork HFONT 的 `lfCharSet = 134`（`kCharsetGb2312` ⇒ `FontFace::Std`）、
  `lfFaceName = "Amayui UTF-8"`（`kUtf8CodePageFaceName` 哨兵 ⇒ `code_page = 65001`）；
  两个 fork 槽（HFONT / LOGFONT 指针）放在宿主可写的 guest dword 里，**用 `abs32` 读**，
  ⛔ 不要改引擎对象本身（stock `0x204` 共用它）。
- **未证**：`sub_458A30` 是否会把 LOGFONT 拿去 `CreateFontIndirectA`（我只看到 `0x46F451` 拷 0x3C B、
  `0x46F460 call sub_458A30`）。**证伪条件**：读 `sub_458A30` 体内是否出现 `CreateFontIndirectA`
  与 `[lf+0x17]`(lfCharSet) 的读取。

### 6.3 副本 EA 与运行期合成 EA 组撞车（真实地雷）

`fork.txt` 的保留段是 `[0x7FFEF000, 0x7FFF0000)`，但头 0x18 字节**已被占用**：

| EA | 用途 | 出处 |
|---|---|---|
| `0x7FFEF000` | `kernel32_string` 的回调续延 | `src/win32-shim/kernel32_string.cpp:705` |
| `0x7FFEF004` | winmm 定时器回调返回 | `src/core/x86.h:120` |
| `0x7FFEF008` | `GuestCallStack` 续延桩 | `src/core/guest_call.h:37` |
| `0x7FFEF00C` | audio feeder 返回 | `src/host/audio.cpp:69` |
| `0x7FFEF010` | SEH 派发 | `src/core/seh.h:73` |
| `0x7FFEF014` | SEH handler 返回 | `src/core/seh.h:75` |

⇒ 副本基址**必须 ≥ `0x7FFEF018`**（"这组的下两个空位"就是 0x7FFEF018 / 0x7FFEF01C）。
`lift_gen.cpp` 的头注与 `docs/03-emulator/aot-fork.md` §2 说"`[0x7FFEF000,0x7FFF0000)` 是唯一没用掉的空档"
**不准确**，**必须订正**（否则 P2 会照着把第一个副本放在 `0x7FFEF000`，与 kernel32 的续延 EA 撞成
"派表命中"与"合成 EA 识别"互相遮蔽 —— 正是 `aot-fork.md` 自己警告的那类混用）。
另：AOT 臂的合成 EA 识别（`aot_host.h:513` / `aot_run.cpp:746`）**在桩页判据之前**认这几个 EA，
所以撞车时症状可能是"某个 `EnumSystemLocalesA` 之后的回调莫名跳进 fork 副本"（静默、难查）。

### 6.4 其它已知硬点

1. **`sub_404EE0` 在 65001 下对 ≥0x80 的码静默算错**（§3.3 的 U+3000 行）⇒ blank 支的判据必须
   "只有 <0x80 的码才许进"；⛔ 不要"顺手把 U+3000 也给 blank"。
2. **`0x204` 的文本操作数路径不改**：type 5/14 的 28 B 记录、`0x61` 基址/步长都不动（fork 只换绘制）。
   但注意：**字符串长度语义**在别处可能按 CP932 字节数算（`0x2c5-8` 不在本单）。
3. **`0x1A7` U8HDR / `u"…"` 已落地**（P1 之外），本单不需要再碰 BIN 格式。
4. **CTest 夹具**：`lift-fork-clone` 现在用 `tests/ir/fork_roots.txt`（1 个源）。P2 的清单要能生成，
   夹具 roots 必须含这 3~4 个 EA（或直接吃 `aot/closure.txt`）⇒ 测试面改动，不是"顺手加一行"。

---

## 7. 推测 / 待核（明确标注）

| # | 内容 | 类型 | 证伪条件 |
|---|---|---|---|
| 1 | `0x204` 在 HUD 绘制时刻的绘制模式 = 1 | **推测**（spec 说初值 1，但 `0x461737` 会从 ADV 记录改它） | 读 `[engine+0x14D30+0x55C]`；读到 0 ⇒ 推测错 |
| 2 | `sub_458A30` 会按 LOGFONT 建平台字体 | **推测**（只看到 0x3C B 拷贝 + 调用） | 读 `sub_458A30` 体内有无 `CreateFontIndirectA` |
| 3 | 强制 rich 支后，模式 0 的文本仍正确（只画一遍） | **推测**（`0x471A0E`/`0x471B25` 的判据看着覆盖 0） | 绘制模式 0 + fork 文本跑一遍，比对像素/绘制项数 |
| 4 | `0xA58AC` 只有 `0x416A88` 一个写点 | **推测下界**（文本搜索 `A58ACh` 只命中 1 处；索引写形态 `mov [reg+reg*4+..]` 搜不到） | 运行期在 patch 后回读该槽若干帧，确认不被重填 |
| 5 | `InstrHook` 语义 = 执行前 | **未核** | 读 `src/host/instr_hook.h` 的合同 |
| 6 | 保留段扩到 `0x7FFE9000` 不会踩别的东西 | **推测**（`src`/`tests` 无引用，但真机上 0x7FFE9xxx 属 KUSER 邻域） | `region-layout` 加一条断言 + 跑一遍 `lift-aot` 全量；看 `0x7FFE0000..0x7FFE9000` 的桩页判据是否受影响 |

**"必须扩生成器"还是"换方案"？**
⇒ **必须扩生成器**（不是换方案），理由已在 §5：解码区跨 8 块、两出口、尾部条件跳转，
P1 的"块尾必须静态 jmp / 落空"在任何穷举下都换不出解码；而"运行期改字符串/转码"这条路
（把 UTF-8 预转成 CP932 字节）**在数学上不成立**：stock 解码器能产出的码点只有
`[0x20,0x7E] ∪ [0xA0,0xDF] ∪ [0x8000,0xFFFF]`（2 字节支是 `(b1<<8)|b2`，`b1 ≥ 0x80`），
而 65001 下 GDI 要的是 **Unicode 码位**（P0 读数：`uChar=0x5929 ⇒ U+5929`），
CJK 的 `0x4E00..0x7FFF` 这一段**根本产不出来** ⇒ 必须真的替换解码。

---

## 8. 命令与关键读数（复现用）

```bash
# 1) 两个 handler + 请求体
node tools/disasm-fn.mjs show sub_423390 --lst            # 29 行；0x4233D3 lea / 0x4233D9 call
node tools/disasm-fn.mjs show sub_4233E0 --lst            # 0x423460 lea / 0x423466 call（0x205）
node tools/disasm-fn.mjs show sub_456710 --lst            # 106 行；0x4567B9 test / 0x4567C1 jz / 0x4567D5 / 0x4567FE
node tools/disasm-fn.mjs callers sub_456710               # 2 个：sub_423390 / sub_4233E0
node tools/disasm-fn.mjs callers sub_46F2D0               # 3 个：sub_455ED0 / sub_456710 / sub_46FA60
node tools/disasm-fn.mjs callers sub_471180               # 3 个：sub_455ED0 / sub_456710 / sub_4742F0

# 2) 解码区逐字
node tools/disasm.mjs --at --ea 0x46F3C6 --lines 200      # 0x46F3C6..0x46F4F8（含 0x46F4C0/0x46F4CD/0x46F4F5/0x46F4F7）
node tools/disasm-fn.mjs show sub_471180 --lst --lines 1200   # 0x4712A0..0x47135F
node tools/disasm.mjs --search --match "loc_46F3C6"       # 只有回边 0x46F9FF
node tools/disasm.mjs --search --match "loc_4712A0"       # 只有回边 0x471D8A

# 3) ★ 基本块（生成器口径，权威）
printf '0x423390\n0x4233E0\n0x456710\n0x46F2D0\n0x471180\n0x455ED0\n0x46FA60\n0x4742F0\n' > .tmp/p2-204/roots.txt
apps/emulator-lift/out/emulator-lift-gen \
  --exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots .tmp/p2-204/roots.txt --out .tmp/p2-204/probe.ll \
  --dump-blocks .tmp/p2-204/blocks.txt \
  --no-close-calls --no-close-stores --no-close-data --no-close-jmptab
#   读数：blocks=474 bytes=6998 insns=2172（8 个根）
#   sub_423390  6 块/27 insn/80 B   块首跨度 79
#   sub_456710 16 块/88 insn/262 B  块首跨度 257
#   sub_46F2D0 146 块/554 insn/1929 B 块首跨度 1924
#   sub_471180 209 块/917 insn/3164 B 块首跨度 3170
#   解码区：46F2D0 = 8 块/35 insn/115 B；471180 = 8 块/35 insn/108 B

# 4) 派发器 / handler 表
node tools/disasm.mjs --at --ea 0x412820 --lines 25       # 0x412836 cmp 400h / 0x412843 索引读 / 0x41284A call edx
node tools/disasm.mjs --search --match "423390"           # 0x416A88 唯一写点（0xA58AC = base+0x810 = 0x204*4）
node tools/disasm.mjs --search --match "call    sub_415640"   # 0x4BAA2E；其后 0x4BAA3A 发布 dword_55E1BC

# 5) 绘制模式（+0x55C）
node tools/disasm.mjs --search --match "offset sub_41F450"    # 0xA527C ⇒ opcode 0x78
node tools/disasm.mjs --at --ea 0x41F400 --lines 45           # 0x41F476 mov [esi+55Ch], eax
node tools/disasm.mjs --at --ea 0x45AEA8 --lines 22           # 0x45AEBF/0x45AFD0 与 0/3 比较
node tools/disasm.mjs --at --ea 0x471B18 --lines 18           # 0x471B25 cmp [ebp+arg_18],2
grep -c 55Ch  <sub_46F2D0 的 --lst 输出>                       # 0（函数体不读该格）

# 6) blank 量度的 CP932 拼字节
node tools/disasm-fn.mjs show sub_404EE0 --lst            # 0x404EF7 cmp ax,100h / 0x404F09 / 0x404F50 GetTextExtentPoint32A
```

---

## 9. 给父级的最短裁决清单

1. **先跑 §6.0-Q3 的读数**（`[engine+0x14D30+0x55C]` 在 `0x204` 绘制时刻的值）。它是**唯一**决定
   "clone `0x46F2D0` 还是 `0x471180`"的事实，两个方案的字节预算都够，但**语义不同**。
2. 认下 4 条新生成器原语（§5.2）：`call` 重定向、`insn`（封闭等长改写）、`region → shim`（选后继）、
   `opcode`（常量出口）。**P1 的 `clone` + `block → shim` 一条都不够用。**
3. 认下 **保留段扩到 `0x7FFE9000`（28 KiB）+ 副本基址避开 `0x7FFEF000..0x7FFEF018`**，
   并把 `lift_gen.cpp` / `aot-fork.md` 的"唯一空档"说法订正。
4. 字体接缝走"fork HFONT / LOGFONT 槽 + 等长指令改写"，**不做整份字体对象拷贝**（避开 `+0x55C` 同步问题）。
5. blank 支判据钉死为"只有 <0x80 的码"，U+3000 走 draw（否则 `sub_404EE0` 静默量错）。
