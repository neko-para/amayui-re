# P2 · fork 字体对象怎么挂到克隆 handler 的 `lea`

> 只读逆向 / 设计（不改源文件、不构建、不 commit）。工作树 `main`，语料
> `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（sha256 `7a7ba237ac22a9eb…`）。
> 需求：`REQ-01M98EPG7NBC2Q4JPKFHKSC2WB`（P2 阻塞项 ③）。
> **锚只锚 EA**；C++ / `.c` 的行号只作落点，不作引擎语义锚。每条推断都写了**证伪条件**。
>
> ⚠ 本文第 1 版有 6 处十进制→十六进制换算错误（`0x580`/`0x584`/`0x3559C`/`0x355C8`/`0x35604`/
> `0x18ED4`、`sub_458A30` 的高度源）。**已按 `node -e` 现算的对照表全部改正**（见 §1.4 的换算表），
> 下表每个 `+0x…` 都是从 `.lst` 的 `+XXXXh` 字面逐字读到的，不是从 C 的十进制推的。

---

## 0. 结论速览

1. 类型 = `Font`，起点 `Engine+0x14D30`，**大小 `0x3967C` = 235,132 B**
   （`0x415708 lea ecx,[esi+14D30h]` / `0x41570E call sub_464FD0`，紧接 `0x415717 lea ecx,[esi+4E3ACh]`
   是下一个子对象 ⇒ `0x4E3AC − 0x14D30 = 0x3967C`）。
2. **两套字体族 × 横/竖 = 四份 `LOGFONTA`**：fam1-A `+0x4D0`(横) / fam1-B `+0x18E54`(竖) /
   fam2-A `+0x50C` / fam2-B `+0x18E90`。**`0x204` 链只用 fam1**。
3. **`lfCharSet` 现状 = 1（DEFAULT_CHARSET），不是 `0x80`**：`0x465420 mov dword ptr [ebx+4E4h],1000000h`
   ⇒ `+0x4E7`（= `0x4D0+23`）= 1 ⇒ `gdiCodePageForCharset(1) = 932`。`0x80` 只出现在
   `EnumFontFamiliesExA` 的**过滤器**里，不进 LOGFONT。
4. `+0x454` = **HDC**（唯一创建点 `0x465126 call CreateICA`，在 `sub_464FD0` 内）。
   **9 个 fam1 HFONT** = `+0x43C/+0x44C/+0x35600/+0x3963C/+0x39640/+0x39644/+0x39648/+0x3965C/+0x39660`，
   只在 `sub_459F40`（`Font::Rebuild`）里物化。
5. **`0x204` 真正画字用 `+0x3963C` / `+0x39640`**（`0x46F567`/`0x46F4AD`/`0x4716E0`/`0x4716D0`），
   不是 `+0x43C`（那份只在 `0x456770` 的 `renderer[0x48C]==2` 分支里为 `GetTextMetricsA` 而选）。
6. ★ **`+0x3963C/+0x39640` 的 `lfFaceName` 被引擎改写成 `"AGE Extend"`**
   （`0x45A2C5 push offset aAgeExtend` → `0x45A2F2 sub_408050`(sprintf_s)；
   `0x45A2E3 lea esi,[ebx+4D0h]` + `rep movsd` 整份拷）。
   ⇒ **P0 的 `lfFaceName == kUtf8CodePageFaceName` 哨兵对这两个 HFONT 不成立**
   ⇒ `code_page` 落成 `gdiCodePageForCharset(134)=936` ⇒ `gdiDecodeChar` 返回 false ⇒ `GDI_ERROR`。
   **本任务最大的坑（§5.1）。**
7. ⇒ 推荐方案**不改 guest 侧描述符**：整份 `memcpy` + 私有 HDC + **宿主侧把 9 个 HFONT 句柄换成**
   `desc{code_page=65001, charset=134}` 的新句柄（`font.h` 已写明的接缝 ①）。
   **guest 侧 fork 对象与原件逐字节相同**，差异全在宿主句柄表。
8. `+0x410`/`+0x40C` 是**外部注入的指针**（`0x4653F6`/`0x4653FC`），不归 `Font` 所有 ⇒ 必须共享。
9. ★ **`memcpy` 的真实危险不是 double-free(dtor)，而是绘制路径自己会 `operator delete[]`：
   `+0x580`/`+0x584`（`0x46F57B..0x46F599`，每个字都删一次）与 `+0x0DC4`/`+0x0DC8` 条目
   （`0x471624`/`0x471637`）**。⇒ fork 初始化必须把这些槽/数组清零（§3.3 第 2.5 步、§5.3）。
10. **`lea` 改法**：`8D 8E 30 4D 01 00`（6 B）→ `B9 <imm32>` + `90` = `mov ecx, imm32` + `nop`（6 B）。
    只写 ECX、不动 flags / 栈 / 后续 EA ⇒ 副本块图、后继、`call 0x456710` 全部逐字节不变。
11. **现 `--fork` 机制不够用**：`block ... -> shim=` 只收"块尾 = 静态 `jmp` / 非终结"的块，
    而 `sub_423390` 是**单块 + `retn` 结尾**（`0x423390`–`0x4233DE`）⇒ 必须新增**指令级**改写（§6.2）。
12. 方案 (b) **架构上不可行**（AOT 臂不能再从宿主调 guest IR）；方案 (c) **否决**
    （每帧 9×CreateFontIndirectA、重入、跨调用状态泄漏）。见 §4。

---

## 1. 对象布局：`Font` 字段表

记号：`Font+X` = `Engine+0x14D30+X`；宽度按 `.lst` 的访问宽度（`b`/`w`/`d`）。

### 1.1 任务点名要求覆盖的偏移

| 偏移 | 宽 | 含义（可证部分） | R/W | EA 证据 |
|---|---|---|---|---|
| `+0x40C` | d | **渲染器 / 设备对象指针**（不拥有）。读 `[+0x48C]`（`==2` 时先 `SelectObject` 主字体）、`[+0x488]`、`[+0x4E0]`(f32 aspect) | R | 写：`0x4653F6 mov [ebx+40Ch],ecx`（`Font::SetFaceName`，形参注入）。读：`0x456760 mov ecx,[esi+40Ch]` → `0x456770 cmp [ecx+48Ch],2`；`0x47119A mov eax,[ebx+40Ch]` → `0x4711C4 cmp [eax+488h],0` / `0x4711D0 fld [eax+4E0h]` |
| `+0x410` | d | **纹理 / 资源管理器指针**（不拥有）。`[mgr+idx*4+0xA5D8]` 取绘制项/纹理对象，再调其虚表 `+0x20` 判可用 | R | 写：`0x4653FC mov [ebx+410h],edx`。读：`0x456727 mov eax,[esi+410h]` → `0x456731 cmp [eax+edi*4+0A5D8h],0`、`0x45674A mov eax,[edx+20h]`；`0x4711E8 mov ecx,[ebx+410h]`+`0x4711EE call sub_49ED60` |
| `+0x43C` | d | **HFONT**：fam1-A（横）主字体（由 `+0x4D0` 的 LOGFONTA 物化） | R | 建：`0x45A61E mov [ebx+43Ch],eax`。读/选：`0x456779 mov edx,[esi+43Ch]`+`0x456787 SelectObject`；`0x47166A`；`0x46F413`+`0x46F421` |
| `+0x454` | d | **HDC**（整个 `Font` 只有这一个） | R | 建：`0x465126 call CreateICA`（`sub_464FD0` 内）。用：`0x45677F`、`0x46F3AB`、`0x4711…`、`0x456D8D`… |
| `+0x4D4` | d | **fam1-A 的 `LOGFONTA.lfWidth`**（`+0x4D0` 是 `lfHeight`） | R | 写：`0x418667 mov [esi+4D4h],eax`（`Font::SetSize`，= `size/(−2)`）、`0x465416`（= −12）。读：`0x4567C9 mov ecx,[esi+4D4h]` 作为 `arg_C` 传给 `sub_471180`/`sub_46F2D0` |
| `+0x55C` | d | **绘制模式**（`0x78` 写入） | R | 写：`0x41F450`（`0x78` handler）写 `this[21667]` = `Font+0x55C`。读：`0x4567B9 mov edx,[esi+55Ch]` → `0x4567C1 test` ⇒ 非 0 走 `sub_471180`(`0x4567D5`)，0 走 `sub_46F2D0`(`0x4567FE`) |
| `+0x313D0` | d | **对位模式**（`0x2db` 写入；构造函数置 0） | R | 写：`0x426526 mov [esi+313D0h],eax`（`0x2db` handler `sub_426500`）、`0x465176`（ctor=0）。读：`0x45679E cmp dword ptr [esi+313D0h],1`；`0x46F406`；`0x471362`/`0x471650`/`0x471817`/`0x4718D5`/`0x47191B`/`0x471B56`/`0x471D03` |
| `+0x313E8` | **w** | ★ **不是独立字段**：`+0x313D8` 是缓存的 `_GLYPHMETRICS`（20 B），`+0x313E8 = +0x313D8+0x10` = **`gmCellIncX`**（参考字符推进量） | R | 子结构起点：`0x459F88 lea esi,[ebx+313D8h]`（`GetGlyphOutlineA` 的 `lpgm`）。16 位读（`movsx …,word ptr [ebx+313E8h]`，全部 21 处中的 11 处）：`0x46101A`、`0x462C98`、`0x466CDB`、`0x468847`、`0x46A6C7`、`0x46B759`、`0x46BAC5`、`0x46C111`、`0x46C48E`、`0x46C87C`、`0x46E9F4`、`0x46EA48`；整 dword 拷到 `+0x355EC`：`sub_459F40` 的 `*(this+201704)→*(this+218604)`（C，`201704=0x313E8`、`218604=0x355EC`） |
| `+0x313F0` | d | ★ **不是独立字段**：`+0x313EC` 是缓存的 `TEXTMETRICA`（60 B），`+0x313F0 = +0x313EC+4` = **`tmAscent`** | R | 子结构起点：`0x459F8F lea eax,[ebx+313ECh]`（`GetTextMetricsA` 的 `lptm`）。读：`0x4567AF mov eax,[esi+313F0h]`（`对位==1` 时算 `cachedTmAscent − freshTmAscent + arg_C`）；`fild dword ptr [ebx+313F0h]`：`0x456273`、`0x466B7F`、`0x4686CE`、`0x46A594`、`0x46C6D3` |
| `+0x31478` | d | **临时状态（跨调用）**：非 0 ⇒ 跳过"逐字窄体临时字体"分支 | R | `0x46F3FE cmp [ebx+31478h],esi`；`0x471411`、`0x471647`、`0x47180E`、`0x4718C5`、`0x471…`。写：`0x4607F7 mov dword ptr [ebx+31478h],1` 等（别的文本 op） |
| `+0x3147C` | d | **临时状态（跨调用）**：`1` = 上一次留下了一个"我们自己建的"临时 HFONT 还在 DC 里；`0` = 没有；某支写指针 | R/W | 写：`0x46F434 mov [ebx+3147Ch],esi`(0)、`0x46F468 mov dword ptr [ebx+3147Ch],1`、`0x46E6FF`(0)、`0x46E73C`(1)、`0x4657BC`(指针)、`0x46BC75`(0)、`0x46CA2A`(0)、`0x46B1F6`、`0x46BF42`。读：`0x46BC51 cmp`、`0x46CA06 cmp` |
| `+0x35598` | d | **绘制分支开关**（语义**待核**）：`0x204` 入口置 0（`0x456766`）；非 0 时①选 `+0x39640`（`0x4716D0`/`0x46F4AD`）②`sub_458A30` 的高度取 `−[+0x35590]` 而非 `[+0x313D4]` | R/W | 写 0：`0x456766 mov dword ptr [esi+35598h],0`、`0x465182`(ctor，ebx=0)、`0x46325A`、`0x464E50`、`0x467354`、`0x469013`、`0x46CB4A`、`0x46CC18`。写 1：`0x460261`、`0x4620F7`、`0x46352B`、`0x4660DF`、`0x46764D`、`0x4697DE`、`0x46B1FC`、`0x46BF48`、`0x46CC09`。写寄存器：`0x46AF40 mov [ebx+35598h],edi`、`0x46BDE8 mov [ebx+35598h],eax`。读：`0x4716B8`、`0x471B4F`、`0x471D0D`、`0x46F…`（共 21 读 / 19 写） |
| `+0x3963C` | d | **HFONT**：fam1-A + 字面名 `"AGE Extend"`（横，**非**缩放），正文/PUA 绘制用 | R | 建：`0x45A64B mov [ebx+3963Ch],eax`（lplf=`[ebp-180h]`，`0x45A2C5` 改字面名）。选：`0x46F567 mov ecx,[ebx+3963Ch]`、`0x4716E0 mov edx,[ebx+3963Ch]` |
| `+0x39640` | d | **HFONT**：同上但 `lfHeight/lfWidth` 经 aspect 缩放（`v37`） | R | 建：`0x45A669 mov [ebx+39640h],eax`（lplf=`[ebp-108h]`）。选：`0x46F4AD mov edx,[ebx+39640h]`、`0x4716D0 mov eax,[ebx+39640h]` |

### 1.2 `LOGFONTA` 的四份描述符（逐字节定位）

| 描述符 | 基址 | `lfHeight` | `lfWidth` | `lfCharSet` | `lfFaceName`(32 B) | 说明 |
|---|---|---|---|---|---|---|
| fam1-A（横） | `+0x4D0` | `+0x4D0` | `+0x4D4` | **`+0x4E7`** | `+0x4EC` | `0x204` 用这一份 |
| fam1-B（竖） | `+0x18E54` | `+0x18E54` | `+0x18E58` | `+0x18E6B` | `+0x18E70` | `lfEscapement/Orientation = 0x18E5C/0x18E60 = 2700` |
| fam2-A | `+0x50C` | `+0x50C` | `+0x510` | `+0x523` | `+0x528` | `0x204` 不用 |
| fam2-B | `+0x18E90` | `+0x18E90` | `+0x18E98`* | `+0x18EA7` | `+0x18EAC` | 同上 |
| 探针 | `+0x3143C` | `+0x3143C` | `+0x31440` | **`+0x31453`** | `+0x31458` | 度量专用，字面名写死 `"ＭＳ ゴシック"`，`lfCharSet=1` |

\* `0x465546`/`0x46554C` 写的是 `+0x18E98`/`+0x18E9C`（= fam2-B 的 `lfEscapement/Orientation`）。

### 1.3 其余被 `0x204` 链用到的偏移

| 偏移 | 宽 | 含义 | R/W | EA |
|---|---|---|---|---|
| `+0x444` | d | `SelectObject` 之前那个对象（"旧的"），供恢复 | R/W | 读：`0x456D52 mov edx,[esi+444h]`。写：`0x45A6C7 mov [ebx+444h],eax`（= `SelectObject` 返回值） |
| `+0x448` | d | **HFONT**：fam2-A 主字体（`0x204` 不用） | R/W | `sub_45A6E0` 的 `*(this+1096)` |
| `+0x548` / `+0x54C` | d | 绘制分支开关（`0x471259`/`0x47189E` `cmp [ebx+548h],0`；`0x455FC8`/`0x4568E6` `cmp [esi+54Ch],3`） | R | ctor 写 0：`0x46511A mov [esi+548h],ebx`；`0x4651B7 mov [esi+54Ch],eax` |
| `+0x550` / `+0x554` | d | **主色 / 副色**（COLORREF） | R/W | `0x76`/`0x77` handler `sub_41F390`/`sub_41F3F0` 写 `this[21664]`/`this[21665]` |
| `+0x560` / `+0x564` | d | 构造期常量 `5` / `SetFaceName` 写 `6` | W | `0x465114 mov [esi+560h],edx`（`edx=5`）；`0x465402 mov dword ptr [ebx+564h],6` |
| `+0x568` / `+0x56C` | d | 绘制用坐标/行距（`0x471A19`/`0x471A61 fiadd`） | R | ctor 写 `eax`：`0x4651BD`/`0x4651C3`；读：`0x471A19 mov ecx,[ebx+56Ch]`、`0x471A22 mov edx,[ebx+568h]`、`0x471A53 fild [ebx+56Ch]`、`0x471A61 fiadd [ebx+568h]` |
| `+0x570` / `+0x574` | d | ctor 写 0（`0x465164`/`0x465158`） | R/W | — |
| `+0x580` / `+0x584` / `+0x588` | d | ★ **字形位图缓冲 / 长度**：ctor 置 0（`0x46513E`/`0x465144`）；`operator new[]` 在 `sub_459F40`；**绘制路径每字 `operator delete[]` 后重建** | R/W | `0x46F57B mov eax,[ebx+580h]` → `0x46F586 operator delete[]`；`0x46F58E`/`0x46F599`（`+0x584` 同）；`0x46F5C3 mov [ebx+588h],eax`（GGO 返回的字节数）、`0x46F5D5 mov [ebx+580h],eax`、`0x46F5E9 mov [ebx+584h],eax`；`0x471594 mov [ebx+588h],edx` |
| `+0x0DC4` … `+0x4DC4` | 0x4000 B | **字形缓存索引/指针表**（ctor `memset` 0）；条目是堆指针，绘制路径会 `operator delete[]` | R/W | ctor：`memset(this+3524=0xDC4, 0, 0x4000)`。用：`0x47156F mov ecx,[ebx+eax*4+0DC4h]`、`0x4715A5 cmp [ebx+edi*4+0DC4h],0`、`0x471624`/`0x471637` `operator delete[]`、`0x471743 mov [ebx+ecx*4+0DC4h],eax`、`0x47175B`（同 `+0x0DC8`） |
| `+0x4DC4` | d | 上面两张表的**当前索引**（ctor 写 0） | R/W | `0x47159F mov edi,[ebx+4DC4h]`、`0x47161E mov ecx,[ebx+4DC4h]` |
| `+0x4DC8` / `+0x31584` | 数组 | 20 B 步进的绘制项记录 / 另一张表（**未见 `delete[]`**，不拥有） | R/W | `0x47158D lea edi,[ebx+ecx*4+4DC8h]`、`0x471583 mov edx,[ebx+eax*4+31584h]` |
| `+0x313BC` | d | ctor 写 0（与 `+0x313C0` 相邻） | W | `0x465170` |
| `+0x313C0` | 结构 | **字体枚举上下文**（`EnumFontFamiliesExA` 的 `lpParam` = `this+0x313C0`） | R | `0x471906 lea ecx,[ebx+313C0h]`；`gdi32_font.cpp` 头注：boot 时 `EnumFontFamiliesExA(hdc,{lfCharSet=0x80},Proc,this+0x313C0,0)` |
| `+0x313D4` | d | **字号（px）** | R | 写：`0x418611 mov [esi+313D4h],eax`。读：`0x456CEB mov eax,[esi+313D4h]`、`0x458A…`、`0x4712…` |
| `+0x31424` | 20 B | `+0x313D8` 的 **GLYPHMETRICS 副本**（`sub_459F40` 拷 5 dword） | W | `0x459FB0 mov [ebx+31424h],edx`（C：`*(this+201764)=*(this+201688)`） |
| `+0x18DC8` | 容器 | **字体记录容器**（`0x1d2` 排入，`sub_45EFA0`） | R/W | `0x465435 mov ecx,[ebx+18DC8h]`；`sub_45EFA0` 唯一调用方 `0x420380`（`0x1d2`） |
| `+0x18DDC` | d | **HFONT**：fam2-B 主字体 | R/W | `*(this+101852)`；`0x4659xx` 建 |
| `+0x18DE4` | 60 B | fam2 的 `TEXTMETRICA` | W | `*(this+101860)`（`GetTextMetricsA` 的 `lptm`） |
| `+0x3558C` / `+0x35590` | d | **缩放后的宽 / 高**（`Rebuild` 写） | W | `0x45A2CA mov [ebx+3558Ch],esi`、`0x45A2D0 mov [ebx+35590h],ecx`；`sub_458A30` 读 `−[+0x35590]` |
| `+0x3559C` | d | 与 `+0x35598` 相邻的状态（写 `ebx` / 读写于别的 op） | R/W | `0x45E2C2 mov [esi+3559Ch],ebx`、`0x40CB33 mov edi,[esi+3559Ch]`、`0x45FD55 mov ecx,[edi+3559Ch]` |
| `+0x355AC` | d | ctor 写 0 | W | `*(this+218540)` |
| `+0x355C8` / `+0x355CC` / `+0x355D0` / `+0x355D4` | d | fam2 的缩放宽高 / aspect（`sub_45A6E0`） | R/W | `*(this+218568/218572/218576/218580)` |
| `+0x355D8` | d | fam1-B 参考高度/行距（`SetFaceName` 写 `8`） | R/W | `0x46551C mov dword ptr [ebx+355D8h],8`；`0x471436 fild dword ptr [ebx+355D8h]` |
| `+0x355E0` / `+0x355E4` | f32 | **aspect 比例对**（`lfWidth` 换算用；ctor 置 1.0） | R/W | `0x46515E fst [esi+355E0h]`、`0x46516A fstp [esi+355E4h]`（ctor，`fld1`）；`0x45A2A4 fdiv [ebx+355E4h]` / `0x45A2AA fmul [ebx+355E0h]` |
| `+0x355EC` … `+0x355FC` | 20 B | **fam1-B（竖）的 GLYPHMETRICS 副本** | W | `sub_459F40` 的 C：`*(this+218604..218620) = *(this+201688..201704)` |
| `+0x35600` | d | **HFONT**：fam1-B 缩放支 | R | 建：`0x45A63C mov [ebx+35600h],eax`（lplf=`[ebp-144h]`） |
| `+0x35604` | d | **HFONT**：fam2 的缩放支 | R | `*(this+218628)` |
| `+0x39644` / `+0x39648` | d | **HFONT**：fam1-B + `"@AGE Extend"`（`0x45A2F7`）；`+0x39648` 是缩放支 | R | 建：`0x45A653`（`[ebp-0CCh]`）、`0x45A671`（`[ebp-90h]`） |
| `+0x3965C` / `+0x39660` | d | **HFONT**：上两支 + `lfEscapement=lfOrientation=0x708(=180°)`（`F042/F043` 特判） | R | `0x45A677 mov eax,708h` → `0x45A683`/`0x45A68F`；建：`0x45A69D`、`0x45A6BA` |
| `+0x3961C` / `+0x3962C` / `+0x39630` | d/b | ctor 写 0 | W | `*(this+235036/235052/235056)` |
| `+0x3964C` / `+0x39650` / `+0x39654` | d | ctor 写 0、`Rebuild` 不碰（用途**待核**） | W | `*(this+235084/235088/235092)` |
| `+0x39664`…`+0x39678` | d | ctor 写 0 | W | `0x46518E`/`0x465194`/`0x46519A`/`0x4651A0`（`+0x39664/68/70/6C`） |
| `+0x31438` / `+0x3143C` / `+0x31480` | d / 60 B / d | **探针字体**：HFONT / LOGFONTA / `GetCurrentObject` 存下的旧对象 | R/W | `0x456D01 lea edi,[esi+3143Ch]`；`0x456D42 strcpy_s`；`0x456D8E mov [esi+31438h],eax`；`0x456CE5 mov [esi+31480h],eax` |
| `+0xD74` / `+0x18ED8` | 容器 | ctor `sub_415460` 构 + `sub_415530` 预留 | — | `sub_464FD0` 的 `sub_415460(this+0xD74)`/`sub_415460(this+0x18ED8)` |
| `+0x18ECC` / `+0x18ED0` / `+0x18ED4` | 堆指针 | `Font` 自己 `operator new[]` 的缓冲（只有 `Rebuild` free+alloc） | R/W | `sub_459F40` 的 C：`if (*(this+102092)) operator delete[]…` / `*(this+102092)=operator new[]…` |

### 1.4 十进制 ↔ 十六进制换算表（本轮现算；v1 的错误就出在这里）

```text
1232=4D0 1236=4D4 1260=4EC 1292=50C 1296=510 1320=528 1352=548 1356=54C 1372=55C 1376=560
1384=568 1388=56C 1392=570 1396=574 1408=580 1412=584 1416=588 1168=490 3524=DC4 19908=4DC4
1084=43C 1092=444 1096=448 1100=44C 1104=450 1108=454
101832=18DC8 101852=18DDC 101856=18DE0 101860=18DE4 101972=18E54 101976=18E58 102000=18E70
102032=18E90 102092=18ECC 102096=18ED0 102100=18ED4 102104=18ED8
201660=313BC 201680=313D0 201684=313D4 201688=313D8 201692=313DC 201696=313E0 201700=313E4
201704=313E8 201708=313EC 201764=31424 201784=31438 201788=3143C 201852=3147C 201856=31480
218500=35584 218504=35588 218508=3558C 218512=35590 218520=35598 218524=3559C 218540=355AC
218560=355C0 218568=355C8 218572=355CC 218576=355D0 218580=355D4 218584=355D8 218592=355E0
218596=355E4 218600=355E8 218604=355EC 218608=355F0 218612=355F4 218616=355F8 218620=355FC
218624=35600 218628=35604
235036=3961C 235052=3962C 235056=39630 235068=3963C 235072=39640 235076=39644 235080=39648
235084=3964C 235088=39650 235092=39654 235100=3965C 235104=39660 235108=39664 235112=39668
235116=3966C 235120=39670 235124=39674 235128=39678
```

> **分类小结**
> HFONT = `0x43C/0x44C/0x35600/0x3963C/0x39640/0x39644/0x39648/0x3965C/0x39660`（fam1）
> + `0x448/0x18DDC/0x355C8/0x35604`（fam2）+ `0x31438`（探针）。
> HDC = `0x454`（唯一）。颜色 = `0x550/0x554`。
> 模式 = `0x55C`(绘制) / `0x313D0`(对位) / `0x548`·`0x35584`·`0x35598`(分支开关)。
> 度量 = `0x313D4`(size) / `0x313D8`(GM) / `0x313EC`(TM) / `0x31424`(GM 副本) / `0x3558C·0x35590`(缩放宽高)
> / `0x355D8` / `0x355E0·0x355E4`(aspect) / `0x355EC`(竖支 GM 副本)。
> **临时状态 / 自有缓冲（memcpy 的危险面）** = `0x444` / `0x4D4`?（否）`0x31478` / `0x3147C` / `0x31480` /
> `0x35598` / `0x580` / `0x584` / `0x588` / `0x0DC4`–`0x4DC4` / `0x4DC4`。

---

## 2. `LOGFONTA` / `HFONT` 的创建与生命周期

### 2.1 构造：`sub_464FD0` = `Font::Font()`

- 调用点：`0x415708 lea ecx,[esi+14D30h]` → `0x41570E call sub_464FD0`（引擎构造器，`esi`=Engine）。
- vftable 在 `+0x0`（`??_7Font@@6B@` @ `0x526918`）⇒ 有虚函数；`memcpy` 会复制 vptr，**但那是对的**
  （同一类型、同一 vftable）。
- 唯一系统资源：`0x465126 call CreateICA` → `+0x454`（HDC）。
- 两套字体族的字面名首字节置 0（`0x46514A mov [esi+4ECh],bl`、`0x465150 mov [esi+528h],bl`）
  ⇒ "还没设字面名"哨兵；`sub_459F40` 第一条就是 `0x459F56 cmp byte ptr [ebx+4ECh],0` + `0x459F5D jz`。
- `memset(this+0xDC4, 0, 0x4000)`（`0x465220 lea eax,[esi+0DC4h]` + `memset`）。
- 全部 HFONT 槽置 0（`235068/235072/235076/235080/235084/235088/235092/235100/235104`…）。
- `+0x355E0`/`+0x355E4` 置 1.0f（`0x465156 fld1` → `0x46515E`/`0x46516A`）。

### 2.2 设字体族 / 字面名：`sub_465390` = `Font::SetFaceName(this,a2,a3,a4,name)`

| EA | 动作 |
|---|---|
| `0x4653F6 mov [ebx+40Ch],ecx` / `0x4653FC mov [ebx+410h],edx` | **两个外部指针由形参注入** |
| `0x46540C mov dword ptr [ebx+4D0h],0FFFFFFE8h` | fam1-A `lfHeight = −24` |
| `0x465416 mov dword ptr [ebx+4D4h],0FFFFFFF4h` | fam1-A `lfWidth = −12` |
| `0x465420 mov dword ptr [ebx+4E4h],01000000h` | **`lfCharSet(+0x4E7) = 1`**（`lfItalic/Underline/StrikeOut = 0`） |
| `0x46542A call _strcpy_s`（dst `+0x4EC`） | fam1-A 字面名 |
| `0x4654E6 lea edi,[ebx+18E54h]` / `0x4654F1 lea esi,[ebx+4D0h]` / `rep movsd`(15) | A → B 整份拷（60 B） |
| `0x4654FD mov eax,0A8Ch` → `0x465507 mov [ebx+18E5Ch],eax` / `0x46550D mov [ebx+18E60h],eax` | **B 的 `lfEscapement/lfOrientation = 2700`（竖排）** |
| `0x465502 push offset aS_4 ; "@%s"` → `0x465526 call sub_408050` | **B 的字面名 = `"@"+name`** |
| `0x46551C mov dword ptr [ebx+355D8h],8` | 竖支行距常量 |
| `0x465530 lea edi,[ebx+18E90h]` / `0x46553B lea esi,[ebx+50Ch]` | fam2 A → B 同套流程 |
| `0x465546`/`0x46554C` `mov [ebx+18E98h/18E9Ch],eax` | fam2-B 竖排 2700 |

### 2.3 设字号：`sub_4185F0` = `Font::SetSize(this,px)`

```text
0x4185FD cmp dword ptr [esi+313D0h],0     ; 对位模式 == 0 ?
0x418611 mov [esi+313D4h],eax             ; size
0x418617 mov [edx],ecx                    ; A.lfHeight = -size      (edx = esi+4D0)
0x418619 mov [edi],ecx                    ; B.lfHeight = -size      (edi = esi+18E54)
0x418667 mov [esi+4D4h],eax               ; A.lfWidth  = -(size/2)
0x41866D mov [esi+18E58h],eax             ; B.lfWidth  = -(size/2)
0x418673 call sub_459F40
```

### 2.4 物化：`sub_459F40` = `Font::Rebuild(this)` ← **9 个 fam1 HFONT 的唯一创建点**

| 槽位 | lplf | 字面名 | EA |
|---|---|---|---|
| `+0x43C` | `v34` = `qmemcpy(v34, this+0x4D0, 60)` | fam1-A 原名 | `0x459F7A rep movsd` → `0x45A611 push esi` → `0x45A61E mov [ebx+43Ch],eax` |
| `+0x44C` | `lf` = 同上 + 高/宽缩放 | 原名 | `0x45A61A lea edx,[ebp+lf]` → `0x45A626 mov [ebx+44Ch],eax` |
| `+0x35600` | `v36` = fam1-B 副本 + 缩放 | B 原名（`@…`） | `0x45A62C lea eax,[ebp-144h]` → `0x45A63C mov [ebx+35600h],eax` |
| `+0x3963C` | `v35` = fam1-A 副本，字面名→`"AGE Extend"` | `"AGE Extend"` | `0x45A2E3 lea esi,[ebx+4D0h]`+`0x45A2F0 rep movsd`+`0x45A2C5 push aAgeExtend`+`0x45A2F2 call sub_408050`；→ `0x45A635 lea ecx,[ebp-180h]` → `0x45A64B mov [ebx+3963Ch],eax` |
| `+0x39640` | `v37` = `v35` 再缩放 | `"AGE Extend"` | `0x45A659 lea eax,[ebp-108h]` → `0x45A669 mov [ebx+39640h],eax` |
| `+0x39644` | `v38` = fam1-B 副本，字面名→`"@AGE Extend"` | `"@AGE Extend"` | `0x45A309 lea esi,[ebx+18E54h]`+`0x45A2F7 push aAgeExtend_0`+`0x45A318 call sub_408050` → `0x45A63B push ecx` → `0x45A653 mov [ebx+39644h],eax` |
| `+0x39648` | `v39` = `v38` 再缩放 | `"@AGE Extend"` | `0x45A662 lea ecx,[ebp-90h]` → `0x45A671 mov [ebx+39648h],eax` |
| `+0x3965C` | `v38` + `0x708`(180°) | `"@AGE Extend"` | `0x45A677 mov eax,708h` / `0x45A683` / `0x45A689` → `0x45A69D` |
| `+0x39660` | `v39` + `180°` | `"@AGE Extend"` | `0x45A68F` / `0x45A695` → `0x45A6BA` |

**删除**（每次 Rebuild 先删旧 9 个）：`0x45A592`(`+0x43C`)、`0x45A5A9`(`+0x44C`)、`0x45A5B6`(`+0x35600`)、
`0x45A5C3`(`+0x3963C`)、`0x45A5D0`(`+0x39640`)、`0x45A5DD`(`+0x39644`)、`0x45A5EA`(`+0x39648`)、
`0x45A5F7`(`+0x3965C`)、`0x45A604`(`+0x39660`)。
另：`0x45A58C` 先 `SelectObject(hdc, this+0x43C)` 再 `DeleteObject(this+0x43C)`。

### 2.5 探针字体：`sub_456C90`（`Rebuild` 与 `SetSize` 都调）

- 目的：量**参考字符**的格宽/基线。字面名**写死 `"ＭＳ ゴシック"`**，`lfCharSet` **写死 1**。
- `0x456D01 lea edi,[esi+3143Ch]`；`0x456D07 mov [edi],ecx`（lfHeight=`−size`）；
  `0x456D0E mov [esi+31440h],eax`（lfWidth=`−size/2`）；`0x456D2C mov [esi+3144Ch],eax`（lfWeight）；
  `0x456D32 mov dword ptr [esi+31450h],1000000h`（⇒ `+0x31453` `lfCharSet` = **1**）；
  `0x456D42 strcpy_s`（`+0x31458`）；`0x456D4A..0x456D8E` 建/删 HFONT 存 `+0x31438`；
  `0x456D96 push lptm`+`0x456DA1 GetTextMetricsA`（→ `+0x313EC`）；
  `0x456DB8 push 8C83h`+`0x456DBE GetGlyphOutlineA`（→ `+0x313D8`）；
  `0x456DC4..0x456DD2` 恢复 `GetCurrentObject` 存下的旧对象（`+0x31480`）。
- ⇒ 探针与"绘制字体"**无关**，只是度量参照（副作用见 §5.6）。

### 2.6 对口径的两处更正

- **不是"两支 × 横/竖 = 4 份"就完了**：是**两套字体族（fam1/fam2）× 横/竖 = 4 份 `LOGFONTA`**，
  每族各自物化自己的 HFONT 组。`0x204` 只用 **fam1**。
- **"932 / SHIFTJIS"**：`lfCharSet` 实际是 **1（DEFAULT_CHARSET）**（`0x465420`）；`0x80` 只是
  `EnumFontFamiliesExA` 的过滤器。宿主 `gdiCodePageForCharset(1)=932` ⇒ 解码结果一样，
  但**别把 0x80 写进 fork 描述**（与语料冲突）。

### 2.7 `code_page` 到底落在哪

`code_page` **不是 guest 字段**：它是宿主 `GdiFontDesc::code_page`，在**唯一一处**
`shimCreateFontIndirectA`（`src/win32-shim/gdi32_font.cpp` 的 `164`/`165` 两行）里由
`gdiCodePageForCharset(lfCharSet)` 派生，`lfFaceName == kUtf8CodePageFaceName` 时被覆写成 65001。
⇒ **`0x204` 链上真正决定解码的，是"GGO 那一刻 DC 里选中的那个 HFONT 的 desc"**
（`gdiEffectiveFont(dc->state)`），而那 9 个 HFONT 都来自 `sub_459F40` 的 9 次 `CreateFontIndirectA`。

---

## 3. fork 对象：放哪 / 谁建 / 谁毁

### 3.1 必须整份拷（不能做部分副本）

`0x3967C` = 235,132 B。`0x204` 链会读写 `+0x4DC4`、`+0x0DC4`/`+0x0DC8`、`+0x31584`、`+0x4DC8` 起的
20 B 记录数组、`+0x548`/`+0x568`/`+0x56C`/`+0x580`/`+0x584`/`+0x588`、`+0x18DC8` 容器、`+0x313C0` 枚举上下文…
少拷一段 ⇒ fork 在自己块里的**未初始化内存**上跑。**整份拷 + 明确清零清单**是唯一可审计的形态。

### 3.2 落点

| 落点 | 可行性 | 说明 |
|---|---|---|
| fork 保留段 `[0x7FFEF000,0x7FFF0000)` | ❌ | 4 KiB 装不下 229.6 KiB；而且那是**副本代码 EA** 的段（无字节） |
| 引擎尾部（`Engine+0x4E3AC` 之后） | ❌ | `0x4E3AC` 已是下一个子对象（`sub_48FAF0`），后面 `0x4E824`/`0x4ED10`/`0x5D860`… 都占着 |
| **新固定段 `[0x7FF00000, +0x3967C)`** | ✅ **推荐** | `GuestLayout` 里 `0x7FF00000`–`0x7FFD0000` 无任何命名区间（TEB/PEB/TLS/argv 在 `0x7FFD0000`+，KUSER `0x7FFE0000`，桩页 `0x7FFE1000`–`0x7FFE9000`，fork 代码段 `0x7FFEF000`，ddraw `0x7FFFC000`，locale `0x7FFFD000`）⇒ 832 KiB 空档里取 232 KiB 有余 |
| 运行期 `GuestHeap` 分配 | ✅ 备选 | 但 `imm32` 就成了运行期值 ⇒ 只能走 `mov ecx,[abs32]` 间接形式（§6.1 B） |

### 3.3 推荐的创建顺序（**全宿主侧，不调 guest**）

```text
# 前置：引擎构造器已跑完、Font::SetFaceName/SetSize 已把 9 个 HFONT 物化（即 0x43C 非 0）
1)  memcpy_guest(forkEA, Engine+0x14D30, 0x3967C)

2)  ★ 把"绘制路径会 free / 会覆盖"的槽清零（见 §5.3）：
    memset(forkEA+0x0DC4, 0, 0x4000)        # 字形缓存索引/指针表（ctor 也是这么做的）
    wr32(forkEA+0x4DC4, 0)                  # 表索引
    wr32(forkEA+0x580, 0); wr32(forkEA+0x584, 0); wr32(forkEA+0x588, 0)   # 字形位图缓冲/长度
    wr32(forkEA+0x18ECC, 0); wr32(forkEA+0x18ED0, 0); wr32(forkEA+0x18ED4, 0)
    wr32(forkEA+0x444, 0); wr32(forkEA+0x31480, 0)                        # "旧对象"槽
    wr32(forkEA+0x31478, 0); wr32(forkEA+0x3147C, 0); wr32(forkEA+0x35598, 0)
    # ⛔ 不要清 +0xD74 / +0x18ED8 容器（它们是 sub_415460/sub_415530 构出来的，清 0 破坏不变量）
    # ⛔ 不要清 +0x40C / +0x410（共享的渲染器 / 纹理管理器）

3)  fork.hdc = gdiCreateDc(*cpu.handles, /*display=*/true, "DISPLAY")
    wr32(forkEA+0x454, fork.hdc)            # 换掉共享 HDC（理由 §5.5）

4)  对 14 个 HFONT 槽（fam1 9 + fam2 4 + 探针 1）：
      h = rd32(forkEA+slot)
      if (h && (obj = gdiAsFont(*cpu.handles, h))) {
          GdiFontDesc d = obj->desc;          # ★ 值拷贝（font.h 的接缝 ①）
          d.code_page = kCodePageUtf8;        # 65001
          d.charset   = kCharsetGb2312;       # 134 ⇒ gdiFontFaceForCharset ⇒ Std
          wr32(forkEA+slot, gdiCreateFont(*cpu.handles, d));
      }
5)  wr32(forkEA+0x31438, 0)                # 探针 HFONT 不复用（fork 不跑 Rebuild，用不到它）
```

- **谁初始化**：`AotHost`（AOT 唯一产品臂），在引擎构造完成之后、脚本开跑之前一次。
  位置判据：`0x41570E` 之后 `Font` 才存在；`Font::SetFaceName`(`sub_465390`)/`SetSize`(`sub_4185F0`)
  在启动期已把 9 个 HFONT 建好（`0x43C` 非 0 是**可判前置条件**）。
  ⛔ **不要**在 `CreateICA` 那一刻做（字号还没配，`0x43C` 还是 0）。
- **谁销毁**：**没有人**。9 个句柄 + 1 个 DC + 232 KiB 与进程同寿。
  引擎没有"销毁 `Font`"的入口（`Font` 是引擎子对象，随进程 `_Exit`）；主动 `DeleteObject`
  会踩 §5.3 的共享面。**登记为有界泄漏**（10 个句柄 + 232 KiB），比猜一个析构顺序安全。
- **`AddRef` / 句柄表**：`HandleTable` 是**整数令牌表**（`gdiCreateFont` 发号），**没有引用计数**
  ⇒ 不需要 AddRef，但也**没有**"共享计数"这层保护。⇒ **同一个 `GdiFontObject` 绝不能被两个
  guest 字体对象共用**（`DeleteObject` 会回收令牌）⇒ 第 4 步必须**新建句柄**。

### 3.4 失效检查（避免 fork 字体永久冻结在初始化那一刻的字号）

`sub_459F40` 只被 `Engine+0x14D30` 调（`0x41F390`/`0x41F3F0`/`0x41F450`/`0x426500`/`0x4185F0` 各一条
`call sub_459F40`）⇒ **fork 对象不会跟随字号 / 字面名变化**。
⇒ 在 fork handler 入口做一次廉价对账：比较原件的 `+0x313D4`(size)、`+0x4D0`(lfHeight)、
`+0x4EC`(字面名前 4 B) 与快照，不等就重跑 §3.3 第 3–4 步（旧句柄可先 `DeleteObject`，因为那时它们只被
fork 对象引用）。代价 = 3 次 4 B 比较。

---

## 4. 三种方案比较

### 4.1 (a) `memcpy` + 换句柄 —— **推荐（形态 a′）**

- **a′（本文推荐）**：§3.3。memcpy 后**不改任何 guest 描述符**，只把 14 个 HFONT 槽换成
  "同几何 + `code_page=65001` + `charset=134`"的新句柄。
  ⇒ guest 侧 fork 对象与原件**逐字节相同** ⇒ 差异全在宿主句柄表 ⇒ **可审计、可 diff、可回滚**。
- **a（原始形态，⛔ 不走）**：memcpy 后把 `+0x4E7` 改 134、`+0x4EC` 写成 `kUtf8CodePageFaceName`，
  再让引擎重建。**坏在两处**：
  1. `Font::Rebuild` 会把 6 个槽的字面名改写成 `"AGE Extend"`/`"@AGE Extend"`（§2.4）
     ⇒ 哨兵名**不成立** ⇒ `code_page=936` ⇒ GDI_ERROR（§5.1）。
  2. 重建得**调 guest `sub_459F40`**，而宿主调不到 guest IR（§4.2）。
- 代价：232 KiB guest 常驻 + 10 个句柄 + 一次 232 KiB memcpy。
- 代价（每帧）：**零**（除了 §3.4 的 3 次 4 B 比较）。

### 4.2 (b) 用引擎构造器 / 初始化函数新建 —— **架构上不可行**

- 需要的函数：`sub_464FD0`(`Font::Font()`)、`sub_465390`(`SetFaceName`)、`sub_459F40`(`Rebuild`)。
- **宿主不能调 guest IR**：`AGENTS.md` §12.8 第 1 条（AOT 臂只有 IR + shim；"某 EA 用宿主 C++ 重实现"
  就是第三个语义实现）+"嵌套 guest 执行器已删除"。§12.8 第 2 条只给"**shim 回调的续延**"这一种
  宿主↔guest 交界，且 EA 必须来自桩页分配 ⇒ 从 `ShimCall` 里 `call` 任意 guest 函数**没有合法形态**。
- "让 guest 自己建"也不行：**没有任何现存 guest 单元会建第二个 `Font`**（`sub_464FD0` 的唯一调用点是
  引擎构造器 `0x41570E`），而 `--fork` 只能复制**已有**单元，不能新写。
- ⇒ **(b) 否决**，且这不是"实现麻烦"，是**架构不允许**。这反过来锁定了 a′ 的
  "宿主侧 `gdiCreateFont`"路径 —— 它正好落在 `font.h` 写明的接缝 ① 里。

### 4.3 (c) 调用期临时 patch 原对象再恢复 —— **否决**

- **每帧 9 次 `CreateFontIndirectA` + 9 次 `DeleteObject`**（描述符变了就必须重物化）：
  `0x204` 是每帧多次的绘制 op ⇒ 代价直接进帧时间。
- **重入**：`0x204` 可由 `call-script` 的子 BIN 在同一帧内再次触发；而 `+0x444`/`+0x31480`（"旧对象"槽）
  是**单值**的 ⇒ 后一次 restore 会把第一次的字体重装回去。
- **跨调用状态泄漏**：`+0x31478`/`+0x3147C`/`+0x35598` 是**跨调用**状态（§1.1）⇒ patch/restore 必须连它们
  一起保存，否则原件的下一帧行为会变。
- **对原件可观察**：`0x1d2`/`0x78`/`0x2db` 的 handler 都对 `Engine+0x14D30` 调 `sub_459F40`
  ⇒ 同一个 tick 里既有"0x78 设绘制模式"又有 fork 的 `0x204` 时，restore 顺序错就把模式改了。
- **隔离性**：改的是**引擎级单例**；winmm 的第二 guest 上下文 / 音频 feeder 虽不画字，但没有任何隔离。
- ⇒ **(c) 否决**（除非将来做一次性 debug 模式，不进产品）。

### 4.4 一句话

**fork 对象 = 原件的整份字节副本 + 原件 HFONT 的"UTF-8 变体"句柄 + 一个私有 HDC；
guest 侧只有 `lea` 那一条 6 字节指令不同。**

---

## 5. 风险 / 证伪

### 5.1 ★ 最大风险：P0 的哨兵名**撑不到**绘制用的那两个 HFONT

- **事实链**：`0x204` 画字用 `+0x3963C`/`+0x39640`（`0x46F567`/`0x46F4AD`/`0x4716E0`/`0x4716D0`）；
  这两份由 `0x45A2C5`/`0x45A2F7` 的 `sub_408050(faceName,32,"AGE Extend")` 建
  ⇒ `lfFaceName != kUtf8CodePageFaceName` ⇒ `code_page = gdiCodePageForCharset(134) = 936`
  ⇒ `gdiDecodeChar` 返回 false ⇒ `GDI_ERROR`。
  `font.cpp` 的注释已经把这条失败写死："那些码页在本模拟器里**未实现** ⇒ 解码明确失败
  （⛔ 不静默当 932、也⛔ 不悄悄当 UTF-8）"。
- **证伪条件**：把 fork 对象的 `+0x4E7` 改 134、`+0x4EC` 改成哨兵名，跑一次 HUD 文本；
  若 `码页 936 未实现` 一次都不出现、且 textTrace 打出 `codepage=65001 … face=Std`，则本条不成立。
- **处置（推荐）**：**不依赖哨兵名**，用 §3.3 的宿主侧 `gdiCreateFont(desc{code_page=65001,charset=134})`。
- **备选处置**：新增一个"能穿过 `Rebuild` 拷贝"的哨兵字段 —— 候选 `lfQuality`(`+0x4EA`) 或
  `lfPitchAndFamily`(`+0x4EB`)（`sub_459F40` 用 `rep movsd` 整份拷 60 B，只改
  `lfHeight/lfWidth/lfFaceName/lfEscapement/lfOrientation` ⇒ 这两字节会原样传下去）。
  ⛔ **但 `lfQuality` 有 guest 写入点**：`0x4653E4 mov [ebx+4E8h],eax`（`eax` 由调用方给）
  ⇒ 它**不是**"guest 永不写的字节"，用魔法值有被覆盖的风险。**故仍推荐宿主侧句柄。**

### 5.2 `charset=134` 会不会被 `sub_456710` 的其他分支覆盖？

- **不会**：`sub_456710`（`0x456710`–`0x456813`）**不写**任何 `lfCharSet`/`lfFaceName`/HFONT 槽；
  它只写 `+0x35598 = 0`（`0x456766`）。`sub_46F2D0`/`sub_471180` 也不写描述符
  （只读 `+0x4D0`/`+0x4EC` 做**值传参**给 `sub_458A30`）。
- **但**：`sub_458A30`（逐字窄体临时字体，`0x46F45E`/`0x4716AB` 传入 `A` 的 60 B 值）会
  `qmemcpy(&lf,&a2,60)` 后 `CreateFontIndirectA(&lf)` ⇒ **继承 A 的 `lfCharSet`**。
  a′ 不改 guest 描述符 ⇒ 这份临时字体的 `charset` 仍是 **1** ⇒ `code_page=932`。
  - 影响面：只对 `<0x100` 的单字节字符生效（`0x46F43F`/`0x471662` 的 `ch < 0x100` 判据），
    且要 `+0x313D0 != 0` 且 `+0x31478 == 0`。
  - **ASCII（<0x80）在 UTF-8 与 CP932 里逐字节一致** ⇒ 碰巧不坏；**U+0080–U+00FF 会错**。
  - **证伪条件**：fork 的 BIN 里出现裸的 0x80–0xFF 单字节（即 U+0080–U+00FF），且触发该分支
    ⇒ textTrace 的 `cp=` 与预期不符。
  - **处置（低风险）**：a′ 里**同时**把 `+0x4E7` 改成 134（不必改字面名）⇒ 临时字体自动继承 134；
    它的 `code_page` 会落 936 ⇒ 变成"响亮失败"而不是"静默错字"。
    ⛔ 不要为了这个去改 `+0x313D0`（那是 guest 可观察行为）。
    **实际取舍**：HUD 标签是"中文 + ASCII"，中文 3 字节走 `>=0x100` 分支 ⇒ 今天不需要动。

### 5.3 ★ `memcpy` 的真实危险：**绘制路径自己会 `operator delete[]`**

| 字段 | 谁 free | EA | 浅拷后果 | 处置 |
|---|---|---|---|---|
| `+0x580` / `+0x584` | **`sub_46F2D0` 每个字都删一次** | `0x46F57B`→`0x46F586`、`0x46F58E`→`0x46F599` | fork 画第一个字就 `delete[]` 掉**原件的**两块缓冲区 ⇒ 原件下一帧 use-after-free / double free | 初始化时置 0 |
| `+0x0DC4`/`+0x0DC8` 的条目 | `sub_471180` 的收尾段 | `0x471624`、`0x471637` | 同上（按 `[+0x4DC4]` 索引） | `memset(fork+0xDC4,0,0x4000)` + `+0x4DC4` 置 0 |
| `+0x18ECC`/`+0x18ED0` | 只有 `sub_459F40` | `sub_459F40` 的 C | fork 不跑 Rebuild ⇒ 不会被 free；但仍是共享缓冲 | 置 0（保险） |
| `+0x40C` / `+0x410` | 不在 `Font` 里 free | `0x4653F6`/`0x4653FC` | **必须共享**（fork 要看同一渲染器/纹理管理器） | 保留 |
| `+0xD74` / `+0x18ED8` 容器 | 有堆缓冲 | ctor `sub_415460`/`sub_415530` | 复制内部指针 ⇒ 共享；fork 只读（`0x1d2` 记录只排进原件） | 保留，**不清零** |
| 14 个 HFONT + HDC | `DeleteObject`/`DeleteDC` | `0x45A58C`–`0x45A604` | 共用令牌 ⇒ 任一方删掉，另一方用到已回收令牌 | §3.3 第 4 步**新建**；fork 侧永不删 |

- **double-free 判据**：fork 对象只要**不跑 `Rebuild`、不跑 `Font` 析构**，且 §3.3 第 2 步做了，
  就没有任何路径对共享堆块调 `operator delete[]`（`Font` 的 4 处 free 全在 `sub_459F40` 里，
  加上 `sub_46F2D0`/`sub_471180` 那两处"每字都删"的 —— 后者正是**不清零就会出事**的地方）。
- **证伪条件**：fork 初始化**不**清零 `+0x580`/`+0x584`，跑两帧 HUD ⇒ 应当看到堆崩 / 原件字形消失。
  这就是"清零是必需的"的实测判据（建议做成一次手动对照，不必进 CTest）。
- **另一个未定量**：`+0x4DC8` 起的 20 B 记录数组与 `+0x31584` 表**未见 `delete[]`**（`rg` 只找到
  读写）⇒ 判为"不拥有"，可以原样共享；但若它们在别的 op 里被 free，就要同样清零。**待核 §8-3**。

### 5.4 `+0x35598` 既是"字体选择开关"又是"高度源"

- 读点：`0x4716B8`/`0x471B4F`/`0x471D0D`（`sub_471180`）、`0x46F…`（`sub_46F2D0`）、
  `sub_458A30` 的 `cmp dword ptr [ebx+35598h],0`（决定高度取 `+0x313D4` 还是 `−+0x35590`）。
- `0x204` 入口 `0x456766` 置 0 ⇒ 整个请求内恒 0 ⇒ **走 `+0x3963C`（非缩放）+ `+0x313D4` 高度**。
  fork 对象初始化时清零只是保险。
- **证伪条件**：在 `0x456766` 之后到 `0x46F4A1` 之间找到任何对 `[font+35598]` 的写 ⇒ 本段不成立。

### 5.5 共享 HDC 的隐患（为什么 §3.3 第 3 步要私有 DC）

- `+0x444`（`SelectObject` 返回的旧对象）与 `+0x31480`（探针存下的旧对象）是**每对象一份**；
  共用 HDC 时它们的"旧对象"会互相覆盖，`0x456D52`/`0x456DC4` 与 `0x456779`/`0x456787` 的对称性被打破。
- `+0x3147C` 是**跨调用**状态（"上次留下了一个我们建的临时字体"）⇒ 共用 DC 时两对象的标记会与实际
  选中字体不符 ⇒ `DeleteObject` 删错 / 漏删。
- `GetTextMetricsA`（`0x456798`）与 `gdiEffectiveFont(dc->state)` 都读 DC 状态 ⇒ 私 DC 让 fork 的
  度量与解码完全自洽。
- **证伪条件**：fork 用共享 DC 跑 200 帧 HUD；若 `SelectObject`/`DeleteObject` 日志里出现
  "删掉了一个还被别人选中的字体"，或 `GetTextMetricsA` 的 `tmAscent` 在两对象间跳变 ⇒ 本条成立。

### 5.6 复用原件度量（`+0x313D8`/`+0x313EC`/`+0x31424`/`+0x355EC`）的副作用

- fork 的 `+0x313D8`（参考 GLYPHMETRICS，`uChar=0x8C83`）与 `+0x313EC`（TEXTMETRICA）
  是从**原件**（`charset=1` ⇒ Host face = Amayui CN）拷来的；fork 绘制时 `GetTextMetricsA`
  拿到的是 **Std face（Sarasa SC）** 的 `tmAscent` ⇒ `0x4567AF` 的
  `cachedTmAscent − freshTmAscent + arg_C` 变成"两个 face 的 ascent 差"修正项。
- **这是期望行为**（引擎本意就是"用参照字体修正实际字体"），但基线会平移 ⇒ HUD 文本 y 可能差 1–3 px。
  已知、可接受（P2 验收要的是"汉字正确 + Std face"）。
- **证伪条件**：y 偏移 > 4 px，或 `对位模式==0` 时完全不对齐 ⇒ 则 `+0x313EC` 也必须按 Std face 重量
  （等于要在宿主侧重算 `GetTextMetricsA`，代价上升、且更接近"宿主重实现 guest 语义"）。

### 5.7 GDI 句柄 vs 引擎对象

- HFONT 是**宿主 `HandleTable` 的整数令牌**（`gdiCreateFont` 发号，`GdiFontObject{desc}` 只有 desc），
  **不是引擎对象**，**没有引用计数** ⇒ 没有"共享计数"这层保护，只能靠"谁拥有谁删"。
- 引擎侧的"字体对象" = `Font`；HFONT 只是它持有的句柄 ⇒ fork 的独立性**必须在句柄层**建立。
- **证伪条件**：`GdiFontObject` 里将来若加了"共享计数"，则"新建句柄"就不再是唯一手段。

---

## 6. `lea` 改法与 AOT IR

### 6.1 三条可用的 6 字节替换

原指令（`0x4233D3`）：`8D 8E 30 4D 01 00` = `lea ecx, [esi+14D30h]`。

| 形式 | 字节 | 需要什么 | 评价 |
|---|---|---|---|
| **A（推荐）** `mov ecx,imm32` + `nop` | `B9 <ea32> 90` | fork 对象在**构建期已知的固定 EA** | 确定、可 diff、无依赖 load；要求 §3.2 的固定段 |
| B `mov ecx,[abs32]` | `8B 0D <slot32>` | 一个固定的 4 B guest 槽（宿主运行期写 fork EA） | 槽地址也要进 `GuestLayout`；多一次 load；槽未写 ⇒ `ecx=0` ⇒ guest 在 `sub_456710` 里读 `[ecx+…]` **响亮崩**（不是静默） |
| C 改 `disp32` | `8D 8E <disp32>` | fork 对象必须在 `Engine+disp32` | ❌ 引擎是运行期分配的，`+0x14D30` 之后 229 KiB 不归我们 |

- **选 A**：`fork.txt` 写 `mov ecx, 0x7FF00000`；`GuestLayout` 加 `fork_font_ea = 0x7FF00000u`。
  两者必须一致 ⇒ 加一条 CTest 对账（§6.4）。
- **对后续指令的影响：零**
  - `lea` / `mov` / `nop` 都**不写 flags**。
  - 只写 `ECX`（正是 `0x4233D9 call sub_456710` 的 `__thiscall` this）。
  - 长度 6 = 原长 ⇒ `0x4233D9` 起**所有 EA 不变** ⇒ 副本的块首映射（`dst + (blockEA − src)`）不变，
    `call` 目标仍是 `0x456710`。
  - 栈：`0x4233CB..0x4233D2` 已 `push eax`（第 4 个实参）⇒ 栈帧与 `retn` 前的 `pop esi` 不受影响。

### 6.2 现 `--fork` 机制不够用：需要**指令级**改写

- `aot/fork.txt` 现只有 `clone` 与 `block ... at=... -> shim=<name>`。
- `block` 的硬约束（`docs/03-emulator/aot-fork.md` §4）：**只能替换"块尾 = 静态 `jmp` 或非终结"的块**。
  `sub_423390` 是**单块**，`0x423390` → `0x4233DE retn` ⇒ 块尾是 `retn` ⇒ **`block` 会被生成器
  以 "ends in a non-static-jmp control transfer" exit 2 拒掉**。
- ⇒ **新增指令**（P2 的最小机制增量）：

```text
# 副本里把 `at` 那条指令换成给定字节（必须与原件**等长**、**单条**、**非控制流**）
insn dst=0x7FFEF100 at=0x004233D3 -> bytes=B9 00 00 F0 7F 90
```

  生成器侧（`src/gen/lift_gen.cpp` 的 `applyForks`）只多四件事：
  ① 解析 `bytes=`；② 在副本块的指令表里找到 `at` 那条，校验 `len(new)==len(old)`；
  ③ 用同一套解码器把新字节解成 1 条 `Insn` 换进去；④ 拒绝含 `jcc/jmp/call/ret/loop` 的新指令。
- **为什么安全**：块图（块首集合 / 后继边 / 块尾）**完全不变**，只是块里一条指令的操作码变了。
  `--verify-split` / `--verify-ir-target` 仍适用；P1 那套"把副本 EA 平移回源 EA 后逐行 diff"
  仍然适用（预期 diff **恰好 1 行**）。
- **AOT IR 里怎么表达**：**不新增任何 IR 形态**。`mov ecx,imm32` 与 `lea ecx,[esi+disp]` 都落在
  "块内一条指令 → 一次 `%st` 寄存器写"的既有形状里（`--gpr-ssa` 下就是一条 `store`）。
  ⇒ 派发表 / pin / 闭包**零变化**（副本根 P1 已进表）。

### 6.3 最小改动点清单（EA）

| # | 位置 | 改什么 |
|---|---|---|
| 1 | `0x4233D3`（**副本里的这一条**；源 EA 不变） | `lea ecx,[esi+14D30h]` → `mov ecx,0x7FF00000` + `nop` |
| 2 | `apps/emulator-lift/aot/fork.txt` | `clone dst=… src=0x00423390` + `insn … at=0x004233D3 -> bytes=…`（外加 P2 需要的 decode 块替换） |
| 3 | `src/core/image.h` 的 `GuestLayout` | 加 `fork_font_ea = 0x7FF00000u` / `fork_font_size = 0x3967Cu` |
| 4 | `AotHost` 启动期（引擎构造后） | §3.3 的 memcpy + 清零 + 私 DC + 14 个句柄重物化 + §3.4 对账 |
| 5 | `tests/region_layout.cpp` | 断言 `[fork_font_ea, +0x3967C)` 与所有命名区间不相交 |
| 6 | 新 CTest | `fork.txt` 的 imm32 == `GuestLayout::fork_font_ea`；fork 句柄的 desc 除 `code_page`/`charset` 外与原件**逐字段相同** |

### 6.4 为什么 `imm32` 形式必须配一条守卫

`imm32` 是**两个真源**（`fork.txt` 里的字面量 + `GuestLayout` 的字段）。两个真源一定会漂 ⇒
必须机械对账。漂了的症状是"fork 把 `ecx` 指向一块没提交的内存 / 指向别的对象"，
而**派发表、pin、IR 全都正常**（静默）。

---

## 7. 复跑命令与读数（2026-12-08 / macOS arm64 / 只读）

```bash
# ① Font 的构造点与下一个子对象（⇒ 大小 0x3967C）
node tools/disasm.mjs --at --ea 0x415700 --lines 90
#   0x415708 lea ecx,[esi+14D30h] / 0x41570E call sub_464FD0
#   0x415717 lea ecx,[esi+4E3ACh] / 0x41571D call sub_48FAF0   ⇒ 0x4E3AC-0x14D30 = 0x3967C

# ② Font::Font()
node tools/disasm-fn.mjs show 0x464FD0       # vftable / CreateICA(0x465126)→+0x454 / memset(0xDC4,0x4000) / 全部槽置 0

# ③ Font::SetFaceName（lfCharSet=1、B 竖排 2700、B 字面名 "@%s"、两个外部指针）
node tools/disasm.mjs --at --ea 0x4653E0 --lines 14
node tools/disasm.mjs --at --ea 0x4654E0 --lines 45

# ④ Font::SetSize
node tools/disasm.mjs --at --ea 0x418600 --lines 45

# ⑤ Font::Rebuild：9 个 HFONT 的 lplf ↔ 槽位、AGE Extend 改写、9 个 DeleteObject
node tools/disasm-fn.mjs show 0x459F40 --lines 260
node tools/disasm.mjs --at --ea 0x45A2A0 --lines 40     # 0x45A2C5 "AGE Extend" / 0x45A2F7 "@AGE Extend"
node tools/disasm.mjs --at --ea 0x45A5A9 --lines 80     # 9 删 + 9 建

# ⑥ 0x204 请求本体（唯一入口 / 唯一退出 / 唯一写 +0x35598）
node tools/disasm.mjs --at --ea 0x456710 --lines 110
#   0x456766 +0x35598=0；0x456770 renderer[0x48C]==2；0x456798 GetTextMetricsA；
#   0x45679E 对位==1；0x4567B9 绘制模式；0x4567D5 sub_471180 / 0x4567FE sub_46F2D0

# ⑦ 真正选中的绘制字体
node tools/disasm.mjs --at --ea 0x46F4A0 --lines 45     # 0x46F4AD → +0x39640；0x46F567 → +0x3963C
node tools/disasm.mjs --at --ea 0x471640 --lines 70     # 0x4716D0 → +0x39640；0x4716E0 → +0x3963C

# ⑧ ★ 绘制路径自己 free 的两处
node tools/disasm.mjs --at --ea 0x46F56B --lines 50     # 0x46F57B..0x46F599 → delete[] +0x580/+0x584
awk 'NR>=173762 && NR<=174902' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | rg '+0DC4h|+0DC8h|+4DC4h'                            # 0x471624/0x471637 delete[]；0x471743/0x47175B 写

# ⑨ 字段命中普查（`+XXXXh` 形态在 lst 里几乎唯一）
for o in 313E8h 313F0h 31478h 3147Ch 35598h 3963Ch 39640h 580h 588h; do
  printf '%-8s %s\n' "$o" "$(rg -c "$o" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst)"; done
node tools/disasm.mjs --search --match "313D0h" --limit 20    # 71 处（对位模式是热点）

# ⑩ 证明 `0x204` 链只用 fam1（fam2 的 0x50C / 0x18E90 / 0x448 一次都不出现）
awk 'NR>=173762 && NR<=174902' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | rg -c '\+50Ch\]|\+18E90h\]|\+448h\]'                   # sub_471180 ⇒ 0
awk 'NR>=171332 && NR<=172040' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | rg -c '\+50Ch\]|\+18E90h\]|\+448h\]'                   # sub_46F2D0 ⇒ 0
```

**读数摘要**
- `0x313E8` 的读全部是 `movsx …, word ptr`（16 位 ⇒ 只能是 `gmCellIncX`）；`0x313D8` 的 5 dword
  拷贝目的地是 `+0x31424` / `+0x355EC`。
- `0x313F0` 的读有 5 处 `fild dword ptr`（参与浮点度量）+ 1 处 `0x4567AF` 的基线修正。
- `0x31478` 全部是 `cmp` / `mov …,1|0`（布尔）；`0x3147C` 有 3 种写值（0 / 1 / 指针）⇒ 复合状态。
- `0x35598` 在 `0x204` 入口被清 0，非 0 时选 `+0x39640`。
- `+0x580`/`+0x584` 在 `sub_46F2D0` 里 **每字 `delete[]` 一次再 `new[]`**（`0x46F57B`–`0x46F5E9`）。
- **fam2 在 `0x204` 链上一次都没出现**（`rg -c '\+50Ch\]|\+18E90h\]|\+448h\]'` 在 `sub_471180`
  与 `sub_46F2D0` 的窗口里都是 **0**）⇒ 只需重物化 fam1 的 9 个；fam2 那 4 个可以原样留着
  （但它们的句柄会和原件共享 —— 只要 `0x204` 不用它们就无害）。

---

## 8. 待核（每条都写了"缺什么证据"）

1. **`+0x0DC4`/`+0x0DC8` 的条目在 `0x204` 链上是否真的会被 `delete[]`**（`0x471624`/`0x471637`）。
   缺：`loc_47159F`（`0x47159F`）那个分支的入口条件——它是"某条绘制项已存在"的清理段，
   要确认 `0x204`（`sub_471180`，绘制模式 != 0）会不会走到。
   **处置不变**：清零即可，与是否可达无关。
2. **`+0x35598` 的语义**（縦書き？等宽？UI 字体？）。缺：写 1 的那 5 个函数的 opcode 归属
   （`0x460261`/`0x4620F7`/`0x46352B`/`0x4660DF`/`0x46764D` 各在 2000+ 行的宿主函数里）。
3. **`+0x4DC8` 的 20 B 记录数组 / `+0x31584` 表是否含堆指针、是否被 free**。
   缺：`rg` 只找到读写，需逐字读 `0x47158D`/`0x471583` 两处的写入值来源。
4. **fam2（`+0x50C`/`+0x18E90`/`+0x448`/`+0x18DDC`/`+0x355C8`/`+0x35604`）由谁用**。
   缺：`sub_45A6E0` 的调用方；若与 `0x204` 无关，§3.3 第 4 步只需重物化 fam1 的 9 个。
5. **`+0x31424` 与 `+0x313EC` 的 4 字节重叠**（`+0x31424 < +0x313EC + 60`）。
   `sub_456C90` 先写 60 B 的 TEXTMETRICA，`sub_459F40` 再往 `+0x31424` 拷 20 B 的 GLYPHMETRICS
   ⇒ 覆盖 `tmCharSet`+padding。缺：确认宿主 `GetTextMetricsA` 写多少字节（60 则确实重叠；
  重叠本身无害，因为 `tmCharSet` 不参与这条链）。
6. **`0x7FF00000` 能否 commit**。缺：`GuestMemory` 的 commit 语义 + 实际 configure 后跑
   `ctest -R region-layout` 一次。
7. **`+0x3964C`/`+0x39650`/`+0x39654` 是什么**（ctor 写 0、`Rebuild` 不碰）。缺：写点普查
   （`rg '3964Ch|39650h|39654h'` 目前只有 ctor 的 3 处）。
8. **`+0x560`(=5) / `+0x564`(=6) / `+0x548` / `+0x54C`** 的语义。缺：读点普查（`0x471259`
   只是 `cmp [ebx+548h],0`）。

---

## 9. 一页版

**推荐：`a′`** ——
fork 对象 = `memcpy(Engine+0x14D30, 0x3967C)` 到固定 EA `0x7FF00000`；
清零 `+0x0DC4..+0x4DC4`(16 KiB)、`+0x4DC4`、`+0x580/0x584/0x588`、`+0x18ECC/0x18ED0/0x18ED4`、
`+0x444`、`+0x31480`、`+0x31478/0x3147C/0x35598`；
换一个私有 HDC；把那 14 个 HFONT 槽换成
`gdiCreateFont(desc{code_page=65001, charset=134, 其余=原件同值})` 的**新句柄**；
**guest 侧一字不改**。
`lea` 用 `mov ecx,imm32` + `nop`（6 B 等长）指向 fork 对象；`fork.txt` 新增 `insn` 指令级改写
（`--fork` 的块替换改不了这条，`sub_423390` 是单块 + `retn` 结尾）。

**最小改动点**：`0x4233D3`（副本里那一条）×1 + `aot/fork.txt` 1 条 `insn` + `GuestLayout` 1 个字段
+ `AotHost` 一段初始化 + `region-layout` 1 条断言 + 1 条新 CTest（imm32 与布局对账）。

**最大风险**：
① P0 的 `kUtf8CodePageFaceName` 哨兵**撑不到** `0x3963C/0x39640`（`0x45A2C5` 把它们改成
`"AGE Extend"`）⇒ "改 guest LOGFONT 再让引擎重建"这条路会**响亮失败**（码页 936 未实现），
而且重建本身宿主调不到（§4.2）；
② `memcpy` 后 **`+0x580/+0x584` 与 `+0x0DC4/+0x0DC8` 是共享堆指针，而绘制路径自己会 `delete[]`
它们**（`0x46F586`/`0x46F599`/`0x471624`/`0x471637`）⇒ 不清零就在**第一帧**释放原件的缓冲。

---

## 追加：槽替换方案复核（2026-12-08）

> 复核对象：`.tmp/p2-204/analysis.md` §6.2 的"只换字体槽、不拷贝 235 KB 对象"。
> 结论先说：**采纳（A1 方向对）**，但 A1 的清单**缺一条关键站点**（`0x456779`，在 `sub_456710` 里），
> 且它建议把哨兵名写进 fork LOGFONT 这一步**是多余的**（`gdiCreateFont` 直建句柄不需要哨兵）。
> 同时本文 v1 的 `a′`（整份拷贝）**被我撤回**：它的收益远小于代价，理由在 A4 有 EA 证据。

### A0. 裁决

| | A1 槽替换 | v1 a′ 整份拷贝 |
|---|---|---|
| guest 侧改动 | **4 条 insn**（6 B→6 B，全在已 clone 的函数里） | 1 条 insn（`lea`）+ 232 KiB commit + 初始化块 |
| 宿主侧 | 3 个 `gdiCreateFont` + 3 个 guest 槽（12 B）+ 失效重检 | memcpy + 清零清单 + 私有 DC + 14 个句柄 |
| 字体状态是否真独立 | ❌ 不独立（对象与 DC 都共享） | ⚠ **也不独立**（见 A4：字符表 / 数组 / 容器仍共享） |
| 失败形态 | 漏站点 ⇒ **静默**用错字体（必须配守卫，A7-3） | 清零错 ⇒ 崩或静默空字 |
| 4 KiB clone 预算 | 与 a′ 相同（decode 必须 clone 一个 draw 函数） | 同 |
| 额外内存 | **0** | 232 KiB |
| **裁决** | ✅ **采纳** | ❌ 撤回 |

### A1. 必须改的精确站点（两条路径二选一，因为 decode 只 clone 一条）

字节已用 `node tools/disasm.mjs --at --ea <EA> --lines 1 --bytes 6` 逐条核过（PE 原始字节）。
新形态 `mov reg,[abs32]` 的编码：`8B 15`(edx) / `8B 05`(eax) / `8B 0D`(ecx) / `8B 35`(esi)。
三条 `mov` 都是 **6 B**，`lea esi,[ebx+disp32]` 换成 `mov esi,[abs32]` 也是 **6 B** ⇒ **不需要 nop、不动 CFG**。

**方案 R（`sub_471180` 路径；`+0x55C != 0`）**

| # | 站点 EA | 现字节 / 现指令 | 新字节 / 新指令 | 作用 |
|---|---|---|---|---|
| 1 | `0x00456779` | `8B 96 3C 04 00 00` `mov edx,[esi+43Ch]` | `8B 15 <S_MAIN>` | `0x456787 SelectObject(hdc, 主字体)`，**紧接着 `0x456798 GetTextMetricsA`** ⇒ 量到的是 fork 主字体。★ **A1 的清单漏了这一条**（它在 `sub_456710` 里，不在两个 draw 函数里） |
| 2 | `0x0047166A` | `8B 83 3C 04 00 00` `mov eax,[ebx+43Ch]` | `8B 05 <S_MAIN>` | 窄体临时字体清理支：`0x471678 DeleteObject(ho)` 之后把主字体选回去 |
| 3 | `0x004716D0` | `8B 83 40 96 03 00` `mov eax,[ebx+39640h]` | `8B 05 <S_F40>` | 绘制字体（缩放支）。进这一支的条件：`0x4716B8 cmp [ebx+35598h],0` 为 0 **且** `0x4716C7 cmp [edx+0B654h],0` 为 0 |
| 4 | `0x004716E0` | `8B 93 3C 96 03 00` `mov edx,[ebx+3963Ch]` | `8B 15 <S_F3C>` | 绘制字体（非缩放支）。条件：`0x4716C7 cmp [edx+0B654h],0` 非 0 |
| — | `0x0047169C` | `8D B3 D0 04 00 00` `lea esi,[ebx+4D0h]` | `8B 35 <S_LF>`（可选，二期） | 逐字窄体临时字体取的 LOGFONT；见 A6-3 |

**方案 D（`sub_46F2D0` 路径；`+0x55C == 0`）**

| # | 站点 EA | 现字节 / 现指令 | 新字节 / 新指令 |
|---|---|---|---|
| 1 | `0x00456779` | `8B 96 3C 04 00 00` | `8B 15 <S_MAIN>` |
| 2 | `0x0046F413` | `8B 93 3C 04 00 00` `mov edx,[ebx+43Ch]` | `8B 15 <S_MAIN>` |
| 3 | `0x0046F4AD` | `8B 93 40 96 03 00` `mov edx,[ebx+39640h]` | `8B 15 <S_F40>` |
| 4 | `0x0046F567` | `8B 8B 3C 96 03 00` `mov ecx,[ebx+3963Ch]` | `8B 0D <S_F3C>` |
| — | `0x0046F451` | `8D B3 D0 04 00 00` | `8B 35 <S_LF>`（可选，二期） |

★ **两条路径各 4 条必需**（不是 A1 列的 3 条）：多了 `0x456779`。
  它的作用是**度量保真**（让 `0x456798 GetTextMetricsA` 量 fork 主字体而不是 stock 主字体），
  **不是**字形身份 —— 字形身份由站点 2/3/4 决定。所以它是"精度"项，不是"能不能解码"项；
  但它同样必须进清单，否则 fork 的 `tmAscent` 基线修正会用 stock face 的 ascent（差几 px）。
★ 站点 3/4 是**两条不同的绘制字体**（几何不同：`v37` 缩放 vs `v35` 非缩放），**不能合并成一个槽** ——
槽要按角色一一对应（`S_F40` / `S_F3C` 两份 fork HFONT）。

### A2. 仍然会把 stock HFONT 选回去的地方（逐个排除过）

| 位置 | 选的是什么 | 结论 |
|---|---|---|
| `0x456787` `SelectObject(hdc,[esi+43C])` | 主字体 | ✅ 由站点 1 覆盖 |
| `0x456787` 的前置 `0x456777 jnz short +0x14` | `renderer[0x48C] != 2` ⇒ **整段跳过** | ⚠ **不覆盖**（stock 行为就是"跳过"）。后果：`0x456798 GetTextMetricsA` 量到的是"上一次留在 DC 里的字体"。**推荐接受**（stock 也这样）；⛔ 不要把它改成无条件（`75 14`→`90 90`）—— 那会让 fork 的字体**永久留在共享 DC 里**，泄漏给 ensuite 的 stock 绘制 |
| `0x46F421` / `0x471678` 的"先选回主字体再删 ho" | 主字体 | ✅ 由站点 2 覆盖 |
| `sub_458A30` 内部 `0x458A30` 的 `CreateFontIndirectA`+`SelectObject` | 从 LOGFONT 新建 | ⚠ 见 A6-3（一期不管） |
| `sub_456C90` 的探针字体（`0x456D8D`/`0x456DC4`） | 写死 `"ＭＳ ゴシック"` / `charset=1` | ✅ 不在 `0x204` 路径上（只被 `Rebuild`/`SetSize` 调） |
| `sub_459F40` 的 9 个 `CreateFontIndirectA` / `0x45A6C0` 的最终 `SelectObject` | 原件句柄 | ✅ 不在 `0x204` 路径上 |

### A3. `gdiCreateFont` / 时机构造 / 生命周期

```text
// 时机：与 P2 的 handler 表 patch 同一个宿主钩子（analysis.md §4.3 的 0x4BAA3F 之后）
//   —— 那时 dword_55E1BC 已发布、Font::SetFaceName + SetSize + Rebuild 都跑过 ⇒ 9 个 HFONT 非 0
for (role, orig_off) in {MAIN:0x43C, F40:0x39640, F3C:0x3963C}:
    h = mem->rd32(engine + 0x14D30 + orig_off)          // 原句柄
    obj = gdiAsFont(*cpu.handles, h)                    // nullptr ⇒ 响亮失败（此时还是 0 就是时机错）
    GdiFontDesc d = obj->desc;                          // ★ 值拷贝：几何/字重/escapement 全都现成
    d.code_page = kCodePageUtf8;                        // 65001
    d.charset   = kCharsetGb2312;                       // 134 ⇒ gdiFontFaceForCharset ⇒ FontFace::Std
    mem->wr32(slot_ea[role], gdiCreateFont(*cpu.handles, d));
```

- **参数从哪取**：**不**从 `Font` 的字段重算，而是从**原句柄的 `GdiFontDesc`** 值拷贝。
  理由：`sub_459F40` 已经把 aspect 缩放（`+0x355E0`/`+0x355E4`）、`/2` 半宽、`180°` escapement
  全部烘进了 9 个 desc。从 `+0x4D0`/`+0x4D4`/`+0x313D4` 重算 = 在宿主里重实现 guest 算术（§12.8-1）。
- **只覆写 2 个字段**（`code_page` / `charset`）；`face_name` **保持原值**（`"AGE Extend"`）。
  ⛔ **不要**写 `kUtf8CodePageFaceName`：哨兵只在 `shimCreateFontIndirectA` 里生效，
  `gdiCreateFont` 直接落 desc ⇒ 写了**不产生任何码页效果**，只会在 `reportedFamilyName` 的 A/B 档里
  打印一个假族名。
- **生命周期**：建一次、**不销毁**（3 个句柄，与进程同寿）；或登记到进程退出清理（可选）。
  `HandleTable` 是整数令牌表、**无引用计数** ⇒ 句柄只能有一个属主，**绝不要**把原件的句柄写进 fork 槽。
- **失效重检**（廉价）：fork 字体不跟随字号 / 字面名变化（`sub_459F40` 只被 `Engine+0x14D30` 调）。
  在 fork handler 入口比 `+0x313D4`(size) / `+0x4D0`(lfHeight) / `+0x4EC` 前 4 B 与快照，不等就重建 3 个句柄
  （旧的可先 `DeleteObject`，因为槽是唯一属主）。代价 3 次 4 B 比较。
- **槽放哪**：`[0x7FFE9000, 0x7FFEF000)` 在 `GuestLayout` 里**无命名区间**（桩页到 `0x7FFE9000`、
  fork 代码段从 `0x7FFEF000`、KUSER `0x7FFE0000`）⇒ 取 `0x7FFE9000` 起的 4 个 dword。
  **必须 `commitZeroed(0x7FFE9000, 0x1000, RegionKind::Other, "fork-font-slots")`**，见 A5。

### A4. 为什么我撤回 `a′`（整份拷贝）——**具体哪一条让"拷贝"失去意义**

不是"槽替换不可行"，而是**拷贝换不来独立性**。`Font` 里被 `0x204` 写的东西，绝大部分是
**inline 结构 + 堆指针**，`memcpy` 只复制指针 ⇒ fork 与原件**仍然共用**：

| 结构 | 证据 | `memcpy` 后果 |
|---|---|---|
| `+0xD74` = **`Hashtable<int>`**（按字符哈希 → 槽号） | `sub_415460` 把 vftable 写成 `Hashtable<int>::vftable`、`this[2]=256`、`this[5]=256`、`this[6]=bucket 指针`、`this+24` 记录 vector；`sub_415530(+0xD74,0x1001)` 调 `sub_4149D0` 分配 | 共享 bucket + 记录 vector |
| `+0x0DC4`…`+0x4DC4`（16 KiB 内联指针表）+ `+0x0DC8` + `+0x31584` + `+0x4DC8` 的 20 B 记录 | ctor `memset(this+0xDC4,0,0x4000)`（`0x465220`）；用：`0x47156F`/`0x471576`/`0x471583`/`0x47158D` | 共享同一批堆块 |
| `+0x580`/`+0x584`/`+0x588` | 每字 `delete[]`+`new[]`（`0x46F57B`–`0x46F5E9`） | 共享 |
| 驱逐支 | `0x471624` / `0x471637` 对 `[+0x0DC4]`/`[+0x0DC8]` 的条目 `operator delete[]` | 若两个对象各自持一份**拷贝过的指针**，就会对同一块 `delete[]` 两次 |

而 **fork 没有合法手段把这几张表换成自己的**：换表需要 guest 的容器构造器
`sub_415460` / `sub_415530` / `sub_4149D0`，宿主调不到 —— 与 §4.2 否决方案 (b) 是**同一条理由**
（§12.8 第 1 条 + 嵌套 guest 执行器已删）。

⇒ 两条推论：
1. **`a′` 只买到 `+0x454`(HDC)/`+0x444`/`+0x31480` 这几个"单值槽"的独立**，而真正被 `0x204` 写的
   字符表 / 位图缓冲 / 驱逐账本**仍然共享** ⇒ 花 232 KiB 买不到它声称的东西。
2. 本文 v1 的 §3.3 第 2 步（把 `+0x0DC4..` 清零）**反而是错的**：清零之后 **共享的 hashtable 仍说"槽 N 存在"**，
   `0x47156D` 会读到全 0 的数组 ⇒ `[ebx+588h] = 0` ⇒ **静默画不出字**。
   ⇒ v1 的"必须清零"清单作废（`+0x580/+0x584` 清零无害但无必要；`+0x0DC4..` **绝不能**清）。

**⇒ A1（共享一个对象、只换句柄）在语义上比 `a′` 更自洽**：所有缓存 / 驱逐账本 / DC 状态
只有一个属主，`0x471624` 的 `delete[]` 永远只释放"当前活着的"指针。

### A5. `0x7FF00000`（以及任何新 guest 段）到底映不映射 —— **v1 的表述不严谨，订正**

- `GuestMemory::reserve()`（`src/core/memory.cpp:1170`）构造时一次性把 **整个 4 GiB**
  按 `PROT_NONE`（POSIX）/ `MEM_RESERVE`（Win32）**预留**；`commit_bits_` 定长全 0。
- 只有 `commit(ea,size,kind,name)` → `commitPages()` 才逐页 `platformCommit`（`memory.cpp:1235`/`1263`）；
  `commitZeroed` 再 `memset`。
- ⇒ `0x7FF00000` 现在是 **"reserved but not committed"**：**访问即 fault**（`g_access` 钩子 / 平台 fault），
  在 `LIFT_SAFE_MEMORY=1` 下 `committed()` 断言会先报。**它不是"空着所以能用"**。
  v1 §3.2 的"空档"只是"没有命名区间"，不等于"可写"。
- 要用必须：`GuestLayout` 加字段 + `commitZeroed(...)` + `tests/region_layout.cpp` 加一行
  （那条用例只钉"命名区间两两不相交"，所以加字段本身就会被它检查）。
- **A1 只用 4 个 dword（`0x7FFE9000` 一页）**，同样是"必须 commit"，代价小 4 个数量级。

### A6. 两方案共同的残留（A1 也躲不掉，必须写进风险）

1. **字符表跨码页共用**：`+0xD74` 是 `Hashtable<int>`，**键是"这个字符的原始字节串"**
   （`sub_428E00` 体内 `v4 = v4*33 + byte` 的串哈希 + `strlen`；键缓冲是 `[ebp+Src]`(=-0x64) 起的
   4 B，由解码段写：`0x4713FE`/`0x47140E` 单字节支、`0x47145D`/`0x47146B`/`0x471477` 双字节支；
   `0x471560 mov [ebp+var_60],dx` 写的是**另一个**变量（GGO 的 `uChar`），不是键）。
   stock 写进表的是 **CP932 字节对**（首字节 ≥0x81），fork 写进表的是**另一套字节**
   （P2 的解码 shim 决定它长什么样）⇒ 两类键**共用一张表**：
   - **ASCII 必然同键**（单字节，两边都是 `0x41`）⇒ fork 画的 ASCII 与 stock 画的 ASCII 是
     **不同 face**（Std / Host），后画的会复用先画的位图 ⇒ 肉眼几乎看不出，但严格说是错的；
   - **CJK 可能同键**：某个 Unicode 码点的两字节形态（如 U+8449 → `84 49`）落在 CP932
     lead/trail 合法区间时，与某个 CP932 字符的字节对完全相同 ⇒ **画成另一个字**。
   **证伪条件**：一帧里同时画 stock CP932 与 fork UTF-8 文本，dump `+0xD74` 的键与
   `+0x0DC4[idx]`/`+0x4DC8+idx*20` 的来源；若没有任何键被另一条路径复用，则本条不成立。
   ⚠ 这一条**不是 A1 引入的**：`a′` 因为共享同一批指针（A4），风险**完全相同**。
2. **每请求状态**：`+0x35598`（`0x456766` 置 0）、`+0x3147C`、`+0x444`、`+0x4DC4` 在 A1 下是原件那一份。
   因为 **DC 也共享**，这些记账是**自洽**的（stock 也这么写）⇒ 判为**可接受**；
   ⛔ 反过来说：**不要**给 A1 配私有 DC（那会让 `+0x444`/`+0x3147C` 与 DC 实际状态脱节，见 v1 §5.5）。
3. **逐字窄体临时字体（`sub_458A30`）**：它 `qmemcpy(&lf, A的 60 B, 60)` 后
   `CreateFontIndirectA(&lf)`（`0x458A30` 的 C，`0x458A30` 的 `CreateFontIndirectA`）。
   一期**不 patch** `0x47169C`/`0x46F451` ⇒ 这份字体 `charset=1` ⇒ **CP932**。
   - 触发条件：`+0x313D0 != 0`（对位模式非 0；`SetFaceName` 置 0，`0x2db` 才会改）**且** `+0x31478 == 0`
     **且** 字符 `< 0x100`（`0x471650`/`0x46F406`/`0x46F43F`）。
   - 影响：ASCII(<0x80) 在两种码页下逐字节一致 ⇒ **正确**；只有 U+0080–U+00FF 会错。
   - 二期若要修：给 `S_LF` 槽放一块宿主准备的 60 B LOGFONTA（`charset=134` + 哨兵名）→
     `sub_458A30` 的 `CreateFontIndirectA` 就得到 65001。**可行**：
     `sub_4581F0` 只**比较**字面名（`0x458364 mov ecx,offset aIpaP` + `0x45836C` 起的 `strcmp` 循环），
     **不改写**它 ⇒ 哨兵名能活到 `CreateFontIndirectA`。（`sub_4587D0` 未逐字读，**待核**。）
4. **`+0x4EC` 是字体记录表的 key**：`0x4714BF`/`0x4714DA` 用 `lea eax,[ebx+4ECh]` 去
   `[ebx+18DC8]` 的 28 B 记录里做 `sub_401540` 串查找 ⇒ ⛔ **不要**把 fork 的名字写进 guest `+0x4EC`
   （会让查找 miss）。A1 不碰它 ⇒ ✓。

### A7. 最终推荐 + 最小改动清单

**推荐 A1（槽替换）**，理由按重要性：
1. `Font` 的字符表/位图缓冲/驱逐账本**本来就无法通过 `memcpy` 独立**（A4）⇒ 拷贝买不到独立性；
2. A1 与 stock **共享同一个对象和同一个 DC** ⇒ `+0x444`/`+0x3147C`/`+0x0DC4` 的记账自洽（A6-2）；
3. 额外内存 0；失败面小且可守卫（A7-3）。

**最小改动清单**

| # | 位置 | 改什么 |
|---|---|---|
| 1 | 副本里 `0x00456779` + `0x0047166A/6D0/6E0`（R）或 `0x0046F413/4AD/567`（D） | 4 条 `mov reg,[abs32]`（6 B，见 A1 表） |
| 2 | `GuestLayout` + `region_layout.cpp` | 加 `fork_font_slots = 0x7FFE9000u`（4 dword，一页）并 commit |
| 3 | 宿主（与 handler 表 patch 同一钩子） | 3×（`gdiAsFont` → 改 2 字段 → `gdiCreateFont`）→ 写 3 个槽；+ 失效重检 |
| 4 | **新守卫**（把"静默"变"响亮"） | 生成器侧：对**被 clone 的** `sub_456710`/draw 函数机械枚举"所有读 9 个 HFONT 槽 + `+0x4D0` 的 `[reg+disp]` 站点"，断言 fork 清单的 `insn` 集合**恰好覆盖**它们（漏一条 ⇒ exit 2）。数据源可用 `--dump-blocks`（A1 §8） |
| 5 | 观测（一次性，不进 CTest） | 第一次 fork 绘制时打一行：3 个 fork 句柄的 desc（`code_page=65001/charset=134`）+ 被替换的 4 个站点 EA |

**⛔ 不要再做的三件事**：① 不要整份 `memcpy`（A4）；② 不要写 `kUtf8CodePageFaceName` 到
`gdiCreateFont` 的 desc 里（A3，不产生效果还污染日志）；③ 不要把 `0x456777` 的 `jnz` 改成无条件
（A2，会把 fork 字体永久留在共享 DC 里）。

### A8. 待核

1. **`sub_4587D0`（对位模式 == 2 的窄体变体）是否改写 `lfFaceName`**（`sub_4581F0` 只比较，已核）。
   缺：读 `0x4587D0` 体内对 `lf+0x1C` 的写。
2. **驱逐支的重填索引是否等于释放索引**（`0x47161E` 释放 `[+0x4DC4]`，`0x471743`/`0x47175B` 写到哪个索引）。
   缺：逐字读 `0x47161E`–`0x471770`。这条决定 A6-1 的"同键复用"是否还会**跨对象**错。
3. **`mgr[0xB654]` 是什么**（决定 `+0x39640` vs `+0x3963C`）。缺：`[+0x410]` 那个管理器的类型与 `0xB654` 字段。
4. **`+0x18DC8` 的 28 B 字体记录表**的 key 语义（`sub_401540` 串查找）：确认 key 是 `+0x4EC` 的
   **字面名**而不是记录 id（A6-4 的结论依赖它）。
