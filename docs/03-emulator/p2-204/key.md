# `sub_471180`（rich draw）6 B key 栈缓冲：能否变长成 UTF-8 key

- 只读核实：**没改源文件、没构建、没 commit**。产物只落 `.tmp/p2-204/`。
- 锚点一律 **EA**（语料行号只在"命令读数"里出现，**不当锚**）。
- 本文回答 7 个问题 + A/B/C 裁决；结论先行，证据在后。

---

## 0. 裁决（先看这 8 行）

1. **A（入口多分配栈，key 挪到帧底）= 栈层面可行，代码层面比设想的贵**：
   `sub esp,98h` 已经是 **6 B imm32**（`81 EC 98 00 00 00`）⇒ 改值不改变长度；但帧底新 buffer 的偏移
   `-0xD8`（+64）/ `-0x118`（+128）**超出 disp8**，两处 `lea` 3 B→6 B，8 处写点 3/4 B→7/8 B。
   合计 **+38 B / 9 个块 / 10 条指令**（这是"机械重定位 6 B 布局"的上界；若让 shim 写整个 key 则只要 **+6 B / 2 个块**，见 §7.4）。⇒ 不是"只改 key 引用"。
2. **A 有一个会静默算错的点**：`0x47140E` 是块 `0x471406` 的**尾指令**，而
   `genBlockEdges()` 的非终结块落空边 = `last.ea + last.length` ⇒ 把它加长 4 B 会让边指到
   `0x471411` 之外的 **非块首 EA**。新原语必须显式禁/处理"改块尾长度"。
3. **B（复用现有局部，不增长帧）可行且最省**：`[ebp-0x34, ebp-0x14)` 共 **32 B**，是 key 活跃区间
   `[0x4712F2, 0x471873]` 内**最大的一块**完全死掉且 disp8 可达的区（另有 8 B 的 `[ebp-0x80,-0x78)`）；10 条指令**全部等长改写**
   （disp8→disp8 / 4 B store→4 B NOP）⇒ **零字节增长、零 EA 移动**。容量 31 数据字节。
4. **还有第三种、比 A/B 都省的可能**：现有缓冲**总容量就是 7 B**（`-0x64..-0x5E`）。
   若 key = `2 B 前缀 + UTF-8(单码位 ≤4) + NUL`，**7 B 恰好够，栈一格都不用动**——
   缺的是"变长写入 + 动态终止符"的代码，不是空间（见 §2）。⚠ 这只对"单码位 key"成立。
5. **C（固定 guest scratch）不比 A 省**：绝对地址仍要把两处 `lea` 变成 5/6 B（`mov eax,abs32` / `push [abs32]`），
   长度问题一模一样，还额外引入可重入 / 多实例共享 key 的风险 ⇒ **C 不是 A 的退路，B 才是**。
6. 两处消费者 `sub_428E00`（lookup）/ `sub_434D00`（insert）**完全不用改**：都按 NUL 迭代取 `strlen`，
   key 存进节点的 `std::string`（`sub_40C210` = `assign(Src,Size)`），无 6 B 假设。
7. **最大风险**：(a) A 的块尾长度规则（静默错边）；(b) B 复用的 32 B 区今天安全但**没有任何守卫**
   （未来有人把 `0x471C08` 块的那些 `var_*` 提前用，key 会静默被覆盖）；(c) 真实 P2 的 fork 清单还没写，
   `region` 吸收集一旦变化，key 组装块可能整体变成 shim 拥有（本报告按今天的 CFG + 测试夹具读）。
8. **推荐**：单码位 key 走"现有 7 B 缓冲 + 变长写/动态终止符"（不碰栈）；需要更长 key 时用 **B**；
   只有在需要"稳定 >31 B"且 B 的区被否掉时才做 **A**（届时必须连"改块尾长度"的规则一起立）。

---

## 1. key 缓冲的**全部**引用（10 条，穷尽）

函数体 `0x471180..0x471DF0`（`proc near` 到 `endp`）里，`[ebp-0x64] [ebp-0x63] [ebp-0x62] [ebp-0x60] [ebp-0x5E]`
只有下面这些访问。判据：按 IDA 符号（`Src/var_63/var_62/var_60/var_5E`）**逐行扫**，再按
`ebp[+-]64h|63h|62h|60h|5Eh` 的**裸偏移**补扫（裸偏移命中 **0** 条 ⇒ 没有漏掉的未命名访问）。

| # | EA | 指令 | 长度 | 字节（`--bytes` 实读） | 所在块首 | 语义 |
|---|---|---|---|---|---|---|
| 1 | `0x4712F2` | `mov [ebp+var_5E],0` | 4 | `C6 45 A2 00` | `0x4712EB` | **写终止符**（每轮一次） |
| 2 | `0x4713FE` | `mov [ebp+Src],dl` | 3 | `88 55 9C` | `0x4713DA` | 写 byte0（float→int 截断低字节） |
| 3 | `0x47140E` | `mov [ebp+Src],al` | 3 | `88 45 9C` | `0x471406` | 写 byte0（`neg [ebx+4D0h]`）★**块尾** |
| 4 | `0x47145D` | `mov [ebp+Src],dl` | 3 | `88 55 9C` | `0x471433` | 写 byte0（另一分支） |
| 5 | `0x47146B` | `mov [ebp+var_63],al` | 3 | `88 45 9D` | `0x471463` | 写 byte1（`[ebx+4E0h]+1`） |
| 6 | `0x471477` | `mov [ebp+var_62],cx` | 4 | `66 89 4D 9E` | `0x471472` | 写 byte2-3（`0x101` 特例） |
| 7 | `0x471507` | `mov [ebp+var_62],cx` | 4 | `66 89 4D 9E` | `0x4714F2` | 写 byte2-3（码位变换） |
| 8 | `0x471560` | `mov [ebp+var_60],dx` | 4 | `66 89 55 A0` | `0x471552` | 写 byte4-5（`SubStr` = 码位） |
| 9 | `0x471556` | `lea eax,[ebp+Src]` | 3 | `8D 45 9C` | `0x471552` | **取 key 地址**（lookup） |
| 10 | `0x471869` | `lea eax,[ebp+Src]` | 3 | `8D 45 9C` | `0x471868` | **取 key 地址**（insert） |

- `0x471559 push eax` / `0x47186C push eax` 只是把 #9/#10 的结果压栈；两处消费者：
  `0x471564 call sub_428E00`（`ecx=[ebx+0D74h]`）与 `0x471873 call sub_434D00`（同表）。
- **读点只有 #9/#10 两个 `lea`**；此外**没有**任何指令读这 7 个字节。
- **key 只在这两处交给消费者**：`sub_428E00`（查）/ `sub_434D00`（插）都**按值复制**（见 §9），
  不保存调用方的指针 ⇒ 没有第三条逃逸路径。
- 顺序细节：`#8 mov [ebp+var_60],dx` 在 `#9 push` **之后**、`call` **之前**执行
  （`0x471556` → `0x471559` → `0x47155A` → `0x471560` → `0x471564`）⇒ 消费者看到的是**写完的** 6 B。

### 1.1 别名 / 相邻局部（结论：**无别名**）

IDA 声明 38 个槽（含 3 个 push 参数符号槽，如 `var_B8`/`anonymous_*`）；与 key 的 7 个字节 `-0x64..-0x5E` 都没有重叠：

| 局部 | 偏移 | 大小 | 与 key 关系 |
|---|---|---|---|
| `fuFormat` | `-0x68` | 4（占 `-0x68..-0x65`） | 紧邻 key 的下方（key 从 `-0x64` 起）⇒ **无重叠** |
| `SubStr` | `-0x40` | 4（按 dword 用） | 不相邻（中间隔着 `var_5C..var_44`） |
| `var_5C` | `-0x5C` | 4 | 最近的邻居；`-0x5D` 是**对齐填充**（无人用） |
| `v78[15]` | `-0xE8` | 60 | **不是**持久局部，见 §6.1（反证） |
| `ho` | `-0x54` | 4 | 无关 |

⇒ `SubStr` / `v78` / `ho` **都不与 key 重叠**；把 key 搬到别处**不会**连带影响它们。

---

## 2. `var_5E` 终止符：每次组装前都执行，之后没人改

- **支配关系**：`0x4712F2` 在块 `0x4712EB` 内（`cmp [ebx+35598h],0` / `mov [ebp+var_5E],0` / `jz loc_471406`）。
  所有 key 写点所在块的入口都只从这里往下走：
  `0x4712EB →{0x471406 | 0x4713D4/0x4713DA}`；`0x471406` 的入边只有 `0x4712F6 jz`、`0x471309 jnz`；
  `0x471411` 的入边只有 `0x471406` 落空与 `0x471404 jmp short`。⇒ **每个 key 写点都被 `0x4712F2` 支配**。
- **`var_5E` 的写点全函数只有 `0x4712F2` 一处**，值恒 0；没有分支会把它改成非 0。
- 但 `strlen` **不总是停在 6 B**：它停在**第一个 0 字节**，最晚是 `-0x5E`。
  `Src[0]`（`fistp` 低字节 / `neg al`）与 `var_63`（`[ebx+4E0h]+1`）**都可能为 0** ⇒ 现有 key 的长度 ∈ `[0,6]`。
  这是既有行为（不是本次改动引入），但**变长 key 设计必须记住：前缀里有 0 就会截断**。
- 既有 quirk（影响"每轮全量重建"的说法）：`0x4714A6 jle loc_471552` 会在**不写 `var_62`** 的情况下直接
  跳到 key 使用点 ⇒ `var_62` 可能是**上一轮遗留值**。`Src[0]` / `var_63` / `var_60` 则每轮必写。

---

## 3. 栈帧事实（prologue / epilogue / `esp` 用法）

| 项 | EA | 读数 |
|---|---|---|
| `push ebp` / `mov ebp,esp` | `0x471180` / `0x471181` | `55` / `8B EC`（bp-based frame） |
| `sub esp, 98h` | `0x471183` | `81 EC 98 00 00 00` ⇒ **6 B（imm32）**，N = **0x98 = 152** |
| GS cookie 写入 | `0x471189`–`0x471193` | `mov eax,ds:dword_559A68; xor eax,ebp; mov [ebp-4],eax` |
| `push ebx/esi/edi` | `0x471193`/`0x471194`/`0x4711A0` | 3 个 push |
| `add esp,10h` | `0x471256` | caller-cleanup（`_strcpy_s`/`operator new[]`） |
| `sub esp,3Ch` + `mov edi,esp` | `0x471697`/`0x47169A` | **唯一**的动态 `esp` 下移（LOGFONT 60 B 栈参） |
| `add esp,8` ×2 | `0x471644` / `0x47177B` | caller-cleanup |
| `add esp,4` | `0x471DC5` | caller-cleanup |
| `fstp [esp+0B8h+var_B8]` | `0x471AAE` | 编码是 **`[esp]`**（长度 3 B），`0B8h+(-0B8h)=0` ⇒ **不依赖帧大小** |
| `lea esp,[esp+0]` ×2 | `0x4714AC` / `0x4715BC` | 4 B NOP 填充（非语义） |
| epilogue | `0x471DD4..0x471DE4` | `mov esp,ebp`(`8B E5`) / `pop ebp` / `retn 1Ch`(`C2 1C 00`) |

- **无 SEH**：prologue 没有 `push offset <handler>` / `mov fs:[0]` 之类；C 体里也没有 `__try/__except`。
- **无栈探测**：帧 0x98（+64/+128 后 0xD8/0x118）≪ 4 KiB ⇒ 不需要 `__chkstk`。
- **无 alloca**：`sub esp,3Ch` 是**固定**的、且是 `sub_458A30` 的栈参数块（见 §6.1）。
- **无"按帧大小算地址"**：全函数 `esp` 相关的只有上表；除 `[esp]` 那一处外没有 `[esp+imm]` 数据访问，
  也没有 `mov eax,ebp; sub eax,imm` 这类"帧内偏移"写法。
- **GS cookie 在 `[ebp-4]`**：只要不移动现有局部就不受影响（`__security_check_cookie` = `sub_4E73EB`，
  `cmp ecx,ds:dword_559A68` / `jmp ___report_gsfailure`）。

---

## 4. A 的算术：N、新 offset、编码长度

| 项 | 值 |
|---|---|
| 现帧 N | `0x98` = 152 B（`81 EC 98 00 00 00`，6 B） |
| 现 key 偏移 | `[ebp-0x64]`，`lea` = `8D 45 9C`，**disp8，3 B** |
| disp8 可达范围 | `[ebp-0x80, ebp+0x7F]`（-128..+127） |
| +64（G=0x40）→ N' | `0xD8` = 216；新 buffer 基址 **`ebp-0xD8` = -216** ⇒ **超 disp8** ⇒ `lea` = `8D 85 28 FF FF FF`，**6 B**（+3） |
| +128（G=0x80）→ N' | `0x118` = 280；新 buffer 基址 **`ebp-0x118` = -280** ⇒ `8D 85 E8 FE FF FF`，**6 B**（+3） |
| `sub esp` 改值 | 仍是 6 B（`81 EC D8 00 00 00` / `81 EC 18 01 00 00`）⇒ **+0 B** |
| 空闲区 | `[ebp-(0x98+G), ebp-0x98)`：G=0x40 时 64 B；G=0x80 时 128 B（**在 push 下来的 ebx/esi/edi 之上**，见 §5） |

若写点只是"机械重定位到新 buffer"（**保留现有 6 B 布局**）：

| 站点 | 现长度 | disp32 后 | 增量 |
|---|---|---|---|
| 2 × `lea eax,[ebp+Src]` | 3 | 6（`8D 85 disp32`） | +3 ×2 = **+6** |
| 4 × `mov [ebp+Src],r8` / `[ebp+var_63],r8` | 3 | 7（`88 85 disp32`） | +4 ×4 = **+16** |
| 2 × `mov [ebp+var_62],r16` | 4 | 8（`66 89 8D disp32`） | +4 ×2 = **+8** |
| 1 × `mov [ebp+var_60],r16` | 4 | 8 | **+4** |
| 1 × `mov byte [ebp+var_5E],0` | 4 | 8（`C6 85 disp32 00`） | **+4** |
| **合计** | | | **+38 B / 10 条指令 / 9 个块** |

受影响的块：`0x4712EB`、`0x4713DA`、`0x471406`、`0x471433`、`0x471463`、`0x471472`、`0x4714F2`、
`0x471552`、`0x471868`。（块 `0x471552` 一处同时含 #8 与 #9。）

⚠ 真实的"变长 UTF-8 写入"不会长这样（`var_62/var_60` 的两条 word store 会被编码器/NOP 替代）⇒
**+38 B 只是"机械重定位"的下界**，不是最终增量。

---

## 5. 栈安全判据（A 的每一条都过）

| 判据 | 结论 | 依据 |
|---|---|---|
| 新 buffer 是否在 `esp` 之上（调用期稳定） | **稳定** | 帧加大后 prologue 结束 `esp = ebp-(0x98+G)`，三个 push 落在 `ebp-(0x98+G)-12`，而 buffer 在 `[ebp-(0x98+G), ebp-0x98)` ⇒ 恒在 `esp` 之上；`call` 的压栈/被调帧一律在 `esp` 之下 |
| 三次 push 会不会踩到 buffer | **不会** | buffer 的下界正好是 `esp`（prologue 后），push 从 `esp` 往下写 |
| `sub esp,3Ch` 的 60 B 临时块（LOGFONT）会不会踩到 buffer | **不会**（它本身就是 `v78`，见 §6.1） | 该块从 `esp` 再往下 60 B；整体随帧平移，永远在 buffer 之下 |
| 对齐 | **不变** | G=64/128 都是 16 的倍数 ⇒ `esp mod 16` 逐点保持；本函数没有需要 16 B 对齐的栈局部（无 SSE spill；`mat2` 只是 4 B 对齐的数据），`__ftol2_sse`/`__CIsqrt` 自带对齐 |
| GS cookie | **不受影响** | cookie 在 `[ebp-4]`；只加帧不移动局部 |
| SEH / 异常帧 / unwind | **无** | §3 |
| 栈探测 | **不需要** | 帧仍 < 4 KiB |
| 栈上"帧大小假设" | **无** | §3（`[esp]` 那处编码与帧大小无关） |
| 副本 IR 的"块字节长度" | **需新判据** | `genBlockEdges()` 的非终结落空 = `last.ea+last.length` ⇒ **改块尾长度会算错边**（见 §7.3） |

---

## 6. 更省的做法：复用现有局部

### 6.1 先否掉 `v78[15]`（60 B）——**它是调用参数块，不是持久局部**

`v78` 的 C 注释是 `int v78[15] // [ebp-E8h] BYREF`，但实际是：

`0x47168F` 取参数 → `0x471695 push eax` → `0x471696 push ecx` → **`0x471697 sub esp,3Ch`** →
`0x47169A mov edi,esp` → `0x47169C lea esi,[ebx+4D0h]` → `0x4716A2 mov ecx,0Fh` →
**`0x4716A7 rep movsd`**（60 B）→ `0x4716AB call sub_458A30`。

⇒ 它占 `[ebp-0xE8, ebp-0xAC)`，**在稳态 `esp`（`ebp-0xA4`）之下**，是 `sub_458A30` 的**栈参数块**：

- 只在 `0x471697..0x4716AB` 之间有效；**任何 `call` 的压栈/被调帧都能覆盖它**（它不在本帧保护范围内）。
- `0x4716A7` 的写**正好落在 key 的存活区间 `[0x4712F2, 0x471873]` 内** ⇒ 把 key 放这里，会在 insert
  （`0x471873`）**之前**被自己的 LOGFONT 拷贝覆盖。**硬反证。**
- 同理，父级提到的 `Destination` **不在** `sub_471180` 里（那是另一条绘制路径的局部）。

### 6.2 可用的 disp8 空闲区：`[ebp-0x34, ebp-0x14)` = 32 B（另有 8 B 备选）

| 区 | 大小 | disp8 起点 | key 活跃区间内是否被碰 | 判据（EA） |
|---|---|---|---|---|
| **`[ebp-0x34, ebp-0x14)`** | **32 B** | `-0x34` ✅（`8D 45 CC`） | **否** | 8 个槽 `var_34/30/2C/28/24/20/1C/18` 的全部访问都在 `0x471C35..0x471CA8`（`0x471C08` 块；它的执行点晚于**本轮 key 的最后一次使用**——找不到时是 insert `0x471873`，命中时是 lookup `0x471556`）；该块是"写后读"（`0x471C35..0x471C52` 先写，`0x471C55+` 才取地址）⇒ 复用不破坏它 |
| `[ebp-0x98, ebp-0x88)` | 16 B | `-0x98` ❌ | **是** | `psizl` 在 `0x471396`（`call sub_404EE0`）被**写**，位置在**第一次 key 使用 `0x471556` 之前** ⇒ "shim 在循环头预写 key" 会被它打掉（若 key 由 guest 在 `0x47139B` 之后写才安全）；`var_90` 用在 `0x471CEA/0x471CF8`（insert 之后）。**且起点 `-0x98` 本身就不是 disp8 ⇒ 无论如何都不能当 `lea` 目标** |
| `[ebp-0x80, ebp-0x78)` | 8 B | `-0x80` ✅（`8D 45 80`） | 否 | `var_80` 最后使用 `0x4711FF`；`var_7C` 只在 `0x471A5E/0x471AA3/0x471ABC`（**都在 insert 之后**）⇒ 也够 8 B（但 8 < 31，只能当备选） |
| `[ebp-0x84]` 单槽 | 4 B | `-0x84` ❌ | 否 | `var_84` 最后使用 `0x4711F3`；disp8 不可达 |
| `-0x5D` | 1 B | 填充 | 否 | `var_5E`(byte,-0x5E) 与 `var_5C`(dword,-0x5C) 之间的**对齐填充**，无任何引用 |

⇒ **B 的候选 = `[ebp-0x34]`，容量 32 B（31 数据字节 + NUL）**。
把它当 key 段用，10 条指令全部可以**等长**改写：

| 站点 | 改法 | 长度 |
|---|---|---|
| #1 `0x4712F2` | → 4 B NOP（终止符改由写 key 的一方写） | 4 → 4 |
| #2 `0x4713FE` | `[ebp-0x34]`（`88 55 CC`） | 3 → 3 |
| #3 `0x47140E` | `[ebp-0x34]`（`88 45 CC`） | 3 → 3 |
| #4 `0x47145D` | `[ebp-0x34]`（`88 55 CC`） | 3 → 3 |
| #5 `0x47146B` | `[ebp-0x33]`（`88 45 CD`） | 3 → 3 |
| #6 `0x471477` | 4 B NOP（或留给 UTF-8 字节） | 4 → 4 |
| #7 `0x471507` | 4 B NOP | 4 → 4 |
| #8 `0x471560` | 4 B NOP | 4 → 4 |
| #9 `0x471556` | `lea eax,[ebp-0x34]`（`8D 45 CC`） | 3 → 3 |
| #10 `0x471869` | `lea eax,[ebp-0x34]`（`8D 45 CC`） | 3 → 3 |

⇒ **B 的成本 = 0 字节增长、0 EA 移动、0 帧变化**；需要的新原语只是"等长 disp8 重定位 / 等长 NOP"。

---

## 7. 生成器现状与所需原语

### 7.1 今天的形状（三条硬事实）

| 事实 | 证据 |
|---|---|
| 副本块 EA = 源 EA + **固定** shift | `lift_gen.cpp`：`nb.ea = shifted(kv.first)`；`region_exits.push_back(shifted(e))`；shift = `dst - src` |
| 块首撞车是**硬错** | `fork clone dst ...: block ... maps to ..., which is already a block start`（`used_block_eas`） |
| `insn` 是**封闭的等长集合** | `docs/03-emulator/aot-fork.md` §4.3 + `aot/fork.txt` 守卫 7；代码里 `si.length != 6`（load-from）/ `si.length != 2`（branch）直接拒 |

### 7.2 关键（也是反直觉的）一点：**副本的 EA 只是标签，不是字节偏移**

`genBlockEdges()` 只在**块尾**用 `last.ea + last.length` 算落空/续延；块内指令的 `ea` 不参与物理布局
（IR 里只有 `bb_<EA>` 标签 + 相对位移按 `target - (ea+length)` 在 shift 空间重算）。
⇒ **把块内非尾指令加长，不会破坏别的指令的 EA**（`call` 的续延 EA 也只看 `call.ea+call.length`，
而 `call` 都是块尾）。这与"等长策略"是**策略**而非物理必然 —— 但一旦加长，必须重核下面这条。

### 7.3 A 的静默陷阱：**改"块尾长度"会算错边**

`genBlockEdges()`：
```
if (!block.terminated) { out.push_back({last.ea + last.length, ...}); }
... Jcc: {genBranchTarget(last)} + {last.ea + last.length}
```
`#3 0x47140E` 正是块 `0x471406`（非终结，`0x471406 + 11 = 0x471411`）的**最后一条** ⇒ 3 B→7 B 会让
落空边变成 `0x471415`（**不是块首**）⇒ 生成期硬错，或（更糟）运行期跳到非块首。
其余 9 条都**不是**块尾（`0x471552`/`0x471868` 的尾是 `call`，`0x471472` 的尾是 `jmp`，`0x471463` 的尾是 `jcc`）。
⇒ A 的新原语必须写明："**不许改块尾长度**；若必须改，要同时重算该块的边"。

### 7.4 所需原语（按代价从小到大）

| 原语 | 用途 | 代价 | 覆盖 |
|---|---|---|---|
| **(P1) `insn -> disp8=<new>` + `insn -> nop`**（等长） | B：10 条等长改写；也可用于"A 里不涉及扩展的部分" | 小（只改 `Insn` 模型的一个 disp / op，长度不变；不碰 EA/边/region） | **B** |
| (P2) `stack esp-frame=<new N>`（等长 imm32） | A：把 `sub esp,98h` 改成 `0xD8`/`0x118` | 很小（6 B→6 B） | A 的帧 |
| (P3) `insn -> disp32=<new off>`（**改长度**，禁用于块尾） | A：2 条 `lea` + 7 条非尾写点 | 中（要放宽"等长"策略 + 上面 §7.3 的规则 + 文档/守卫） | A 的引用 |
| (P4) 块内任意重编码 / 块 repack | 只有"要写新的 UTF-8 编码器 / shim 调用"时才需要 | **大**（块 EA 不再 = shift，`region` exit / 分支目标 / `bb_` 标签都要改用映射表） | 三个方案都可能需要（如果 key 编码在 guest 里做） |

⚠ 真正的"变长 UTF-8 字节"从哪来，**决定要不要 P4**：

- **方案 A'（最省）**：`region` shim（`lift_fork_utf8_step`，`at=0x4712A0`）在自己的宿主代码里
  **直接写 guest 栈**（shim 拿到 `%st`=`liftRegsView(cpu)`=`&r[0]`，`X86::r[8] = {EAX ECX EDX EBX ESP EBP ESI EDI}`
  ⇒ `ebp` 在 `r[5]`/`X86::ebp()`；`%mem` = `GuestMemory::host(0)`，直接映射无影子）
  ⇒ 只要把两处 `lea` 指到新 buffer、把终止符交给 shim，**8 个旧写点保持原样（写旧 buffer，成为死写）**。
  这样 A 只需 **+6 B / 2 个块**（若接受 P3 的长度变化），**不需要 P4**。
  - 死写的**边界已核**：`#1..#8` 只覆盖 `-0x64..-0x5E`（key 的 7 个字节），不碰 `var_5C`(-0x5C) / `ho`(-0x54)
    等相邻局部 ⇒ 保留它们不会污染别的东西。
  - 前提：shim 每个字符迭代都跑一次（`at=0x4712A0` 是每字符循环头 ✔）。
  - 代价①：buffer 偏移（`-0xD8`）会变成**宿主与副本的耦合常数**（shim 写、`lea` 读，两处必须同一个数）⇒
    应写成生成物里的常量（像 `LIFT_AOT_FORK_OPCODE_*` 那样），⛔ 不要在两处各手写一遍。
  - 代价②：key 的**前缀**（`Src[0]`/`var_63`）语义仍是 guest 算的（x87 截断 + `neg` + `+1`）；
    若 shim 写整个 key，就得**复刻**这段（x87 舍入模式 = `fnstcw/or 0C00h/fldcw` 截断，**容易出错**）。
  - 折中（推荐）：**前缀仍由 guest 写**（把这 4 条 byte store 重定位到新 buffer），**shim 只写 UTF-8 尾巴 + NUL**，
    并把两条 word store（`#6/#7/#8`）NOP 掉（否则会覆盖尾巴）⇒ 总增量 **+22 B**（§12）。
- **方案 B'**：guest 里内联 UTF-8 编码 ⇒ 需要 P4（重写块体）。

---

## 8. 引用改写清单（若采用 A / B）

### A（增长帧 + 新 buffer）
1. `0x471183` `sub esp,98h` → `0xD8`（或 `0x118`）：6 B，**同长**（P2）。
2. `0x471556` `lea eax,[ebp+Src]` → `lea eax,[ebp-0xD8]`：3 → **6 B**（P3）。
3. `0x471869` `lea eax,[ebp+Src]` → 同上：3 → **6 B**（P3）。
4. 若**不**采用"shim 写整个 key"：`#1..#8` 全部要重定位（3→7 / 4→8），共 **+32 B**；
   其中 `#3 0x47140E` 是块尾，必须走 §7.3 的规则。
5. 变长终止符：`#1` 的固定 `-0x5E` 写**不再成立**，必须由写最后字节的一方写 NUL（shim 或编码器）。

### B（复用 `[ebp-0x34]`）
1. `#9 0x471556` / `#10 0x471869`：`8D 45 9C` → `8D 45 CC`（同长）。
2. `#2/#3/#4/#5`：`88 55/45 9C/9D` → `88 55/45 CC/CD`（同长）。
3. `#1/#6/#7/#8`：4 B → 4 B NOP（终止符/尾巴交给 shim）。
4. **`sub esp` 不动**；**`var_5E`/`var_60` 的写点就是上面 #1/#8**，没有别的跟随改动。

### 消费者
`sub_428E00` / `sub_434D00` **完全不用改**（§9）；`sub_40C210`（`std::string::assign(Src,Size)`）也不用改。

---

## 9. 消费者：任意长度，无 6 B 假设

| 函数 | 证据 | 结论 |
|---|---|---|
| `sub_428E00`（lookup） | 先对 key 迭代到 NUL 算 hash（`0x428E20` 循环：`mov cl,[edx+1]` / `test cl,cl`），再取"查询串长度 `strlen`"与节点 `std::string` 比（`[ecx+14h]` 容量 / `[ecx+10h]` 长度 / `cap≥16` 时 `[ecx]` 是数据指针；`min(len)` + `sub_401000`(memcmp) + 长度相等） | **任意长度**；不保存调用方指针 |
| `sub_434D00`（insert） | 同样按 NUL 算 hash（`0x434D15` 循环）+ 第二次 `strlen`（`0x434DC0` 循环）后 `push Size; push Src; call sub_40C210` | **任意长度**（复制进节点） |
| `sub_429020`（查槽） | 同样 `strlen` + 比 `std::string` | 任意长度 |
| `sub_40C210` | `(this=std::string*, Src, Size)`：`_Xlength_error` + `memcpy` ⇒ `std::string::assign(Src,Size)` | 任意长度 |

细节：hash 用 `movsx eax,cl`（**有符号**字节）⇒ UTF-8 的 ≥0x80 字节按负值参与 hash；lookup/insert 用同一套，
**一致**，不用改（但"换 key 布局会改变 hash"⇒ 缓存条目会重新分配，不是正确性问题）。

---

## 10. 反证 / 未知

1. **`v78`（60 B）不能当 key buffer**：它是 `sub_458A30` 的栈参数块，`0x4716A7 rep movsd` 的写**落在 key 存活区间内**，
   且整体在稳态 `esp` 之下（不受帧保护）⇒ 会把 key 在 insert 前覆盖掉。**硬反证（§6.1）**。
2. **A 的块尾陷阱**（`0x47140E`）——不处理就是静默错边（§7.3）。
3. **B 的 32 B 区没有任何守卫**：今天安全只因为 `0x471C08` 块是唯一使用者、且晚于本轮 key 的最后一次使用。
   未来若有人把 `var_18..var_34` 的用途前移，key 会被**静默**覆盖。至少要在 fork 清单/代码注释里钉住
   "`[ebp-0x34,-0x14)` 被 key 复用" 这条；是否值得一条守卫由父级裁决（AGENTS.md §10 三问：静默 → 是）。
4. **真实 P2 清单未写**：今天 `aot/fork.txt` 仍是 P1 原型（`sub_409FF0`）；`0x471180` 的 `region` 只出现在
   **测试夹具** `tests/ir/fork_ops_ok.txt`：`region at=0x004712A0 absorbs=0x004712B3,0x004712B8,0x004712C4,
   0x00471329,0x00471335,0x0047135C,0x0047135E exit=0x004712D3,0x00471362`。
   该夹具**不吸收任何 key 组装块**（`0x4712EB/0x4713DA/0x471406/0x471433/0x471463/0x471472/0x4714F2/0x471552/0x471868`），
   所以本报告的 10 个站点在"region 只到 `0x4712A0..0x47135E`"的口径下**仍然是被发射的 guest 代码**。
   ⚠ 若真实 P2 把 region 扩到吸收 `0x4712EB`（含终止符）或 `0x471552`/`0x471868`（含 `lea`），
   这些站点就不再是 emitted insn ⇒ 原语要改成"改 shim 行为"，本文的站点表要重做。
5. **`sub esp`/`esp` 的隐藏依赖**：`0x471AAE` 的 `fstp [esp]` 编码与帧大小无关；但**别**在 A 里改成
   `[esp+disp]` 形态（那会引入 `esp` 精确值依赖）。全函数的 `esp` 平衡已核（§3），**没有**不可能平衡的路径。
6. **shim 直接写 guest 栈**（A' 方案）：AOT 的内存是直接映射（无影子），写栈不需要 SMC 通知
   （`lift_note_write` 只服务代码自修改）；但这是**新代码的契约**，实现时要显式走宿主内存 API，
   并确认 `%st` 里的 `ebp` 在 shim 调用点是函数帧 `ebp`（`0x471181` 设定，epilogue 才恢复 ⇒ ✔）。
7. **缓存身份变化**：key 从 6 B 变长后会与 stock 路径写入同一张表（`[ebx+0D74h]`）的短 key **共存但不相等**
   ⇒ 只是缓存条目重复，不是正确性问题。
8. **未测**：`[Engine+0x14D30+0x55C]` 在绘制时刻的值（决定真跑 rich 还是 bitmap）；与本文无关，但它是
   "要不要改 `sub_471180`" 的前提（`.tmp/p2-204/analysis.md` §0 第 4 条）。

---

## 11. 命令与读数（可复跑）

```bash
# 1) 函数边界 / 帧声明 / 参数
pnpm tools disasm-fn show sub_471180 --lst          # .lst 173762-174902（1141 行）；38 个局部槽
# 2) prologue 原始字节（唯一 6 B imm32 证据）
pnpm tools disasm-at at --ea 0x471183 --lines 2 --bytes 12
#   00471183  81 EC 98 00 00 00 A1 68 9A 55 00 33      -> sub esp,98h = 81 EC id (6 B)
# 3) 10 个站点的原始字节
pnpm tools disasm-at at --ea 0x4712F2 --bytes 12     # C6 45 A2 00 0F 84 ...  (NUL, 4 B)
pnpm tools disasm-at at --ea 0x4713FE --bytes 12     # 88 55 9C ...
pnpm tools disasm-at at --ea 0x47140E --bytes 12     # 88 45 9C ...
pnpm tools disasm-at at --ea 0x47145D --bytes 12     # 88 55 9C ...
pnpm tools disasm-at at --ea 0x47146B --bytes 12     # 88 45 9D ...
pnpm tools disasm-at at --ea 0x471477 --bytes 12     # 66 89 4D 9E ...
pnpm tools disasm-at at --ea 0x471507 --bytes 12     # 66 89 4D 9E ...
pnpm tools disasm-at at --ea 0x471552 --bytes 16     # 66 8B 55 C0 8D 45 9C 50 8D 8B 74 0D 00 00 66 89
pnpm tools disasm-at at --ea 0x471560 --bytes 16     # 66 89 55 A0 E8 97 78 FB FF ...
pnpm tools disasm-at at --ea 0x471868 --bytes 16     # 56 8D 45 9C 50 8D 8B 74 0D 00 00 E8 ...
# 4) epilogue 原始字节
pnpm tools disasm-at at --ea 0x471DE1 --bytes 6      # 8B E5 5D C2 1C 00 (mov esp,ebp; pop ebp; retn 1Ch)
# 5) 消费者
pnpm tools disasm-fn show sub_428E00 --lst           # hash 循环 0x428E20；std::string 比较
pnpm tools disasm-fn show sub_434D00 --lst           # strlen 0x434D50/0x434DC0 + sub_40C210
pnpm tools disasm-fn show sub_40C210 --lst           # _Xlength_error + memcpy = std::string::assign
# 6) GS cookie
pnpm tools disasm-fn show sub_4E73EB --lst           # cmp ecx,ds:dword_559A68 / ___report_gsfailure
```

块边界读数（`.tmp/p2-204/blocks.txt`，来自 `emulator-lift-gen --dump-blocks`，可复跑）：

```
0x004712EB 17 3     0x004713DA 44 13    0x00471406 11 3    0x00471433 48 13
0x00471463 15 5     0x00471472 14 3     0x004714F2 56 16    0x00471552 23 6
0x00471868 16 5
```

---

## 12. 最小改动清单（按裁决分支）

| 分支 | 站点数 | 字节增量 | 帧变化 | 生成器 | 备注 |
|---|---|---|---|---|---|
| **0（推荐，若 key = 2 前缀 + 单码位 UTF-8 ≤4 + NUL）** | 只改 **写 key 的那一小段逻辑**（编码器 + 动态 NUL），**两处 `lea` 不动**（缓冲 7 B 恰够） | 取决于编码器 | 无 | P1（等长 NOP/disp8）+ 可能 P4（块内重编码） | **不碰栈**；但需要"在哪里写变长字节"的设计（shim 写尾巴最省） |
| **B** | 10（§8-B） | **0** | 无 | **P1**（`insn -> disp8=` + `insn -> nop`） | 容量 31 B（备选 8 B 区在 `[ebp-0x80,-0x78)`）；32 B 区需要一条"这是 key 复用区"的钉住（守卫或注释） |
| **A** | 10（§8-A） | **+6**（shim 写整个 key：2 条 lea）/ **+22**（guest 写前缀 + shim 写尾巴：2 lea +6、4 byte store +16、3 条 4 B store 同长 NOP）/ **+38**（机械重定位 6 B 布局，上界） | `0x98→0xD8`/`0x118`（6 B 同长） | P2（frame）+ **P3**（长度变化，禁块尾）；若 guest 内联编码则再加 P4 | 栈层面全绿（§5）；成本全在生成器策略 |
| **C** | — | ≥ +6（2 lea 变 5/6 B） | 无 | P3 | **不比 A 省**，且引入可重入/多实例共享 ⇒ 不推荐 |

**A 若要做，必须同时立的两条规则**（否则是静默 bug）：
1. `insn` 的长度变化**不许落在块尾**（判据：该指令是 `sb->insns.back()`），或改完重算该块落空/续延边。
2. 新原语要能"一次原子地"表达 key 段（避免 10 条各自为政，漏一条就静默截断 key）。
