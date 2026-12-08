# 脚本字符串 / 字体渲染链：新汉字的干净解法

> 只读调研；工作树 `main @ 7e09d804`（2026-12-07）。不改文件、不 build、不 ctest。
> 锚只锚 **EA / spec 规则 id / 守卫用例 id**；C++ / TS 文件的行号只作**落点**（不是引擎语义锚）。
> 用户给的「引擎内部有一条指令会用 SHIFTJIS 做一次转换」「日文 codepoint → 中文字型」按 `<待核>` 处理；
> 本文先证伪/证实，再给结论。**每条结论都写了证据；否定式断言写了证伪条件。**

复跑命令（都可只读）：

```bash
pnpm tools opcodes handlers --opcode 0x2c6      # opcode → handler EA
pnpm tools disasm-fn show <符号|EA>              # C 体 + .lst 窗口（阅读用，不作锚）
pnpm tools disasm-at at --ea <EA> --lines N      # 有界逐字证据
```

---

## 0. 结论速览

1. **文本路径上没有「一条 SHIFTJIS 转换指令」**：引擎把脚本文本当 **CP932 字节串**，在多个 guest 点做**字节级**解释（前导字节判定、`(b0<<8)|b1` 打包、`_mbstrlen` / `_mbbtype`）。**真正的 CP932→Unicode 只有一处：shim 的 `gdiCp932Char()`**。`MultiByteToWideChar` 在 AGE.EXE 里只出现在媒体 / COM 路径，不在文本路径。
2. **运行期没有「日文 codepoint → 中文字型」表**。这张表在**构建期**被烘进字体 `cmap`：`data/translations/subs-cn-jp.json` 反转后由 `remapCmap()` 写成 `cmap[日文写法的 Unicode] = 简体字的 glyph id`。运行期只读 TTF（cmap + 字形表）。
3. **今天「映射表里没有的汉字」的真正第一故障点是文本层，不是字体层**：`toBin()` 遇到「编不进 CP932 且字典里没有」的字会写成**全角空格 `　`（0x8140）**并只在控制台报一条「字典缺口」（不阻断）。字**根本没到字体**。反例：`龘`（U+9F98）在 Amayui CN / Bold 里都有 glyph（gid 46042），但 `toBin('龘')` = `　`。
4. **方案 A（改引擎接受非 SHIFTJIS）不可做**：要么改 `AGE.EXE`（违反 §13.4「不为翻译去改 AGE.EXE」），要么在宿主重实现 guest 的文本语义（违反 §12.8 第 1 条「不许第三个语义实现」）；只改 shim 的 codepage 不够（GGO 每次只收到 16 位打包值，UTF-8 三字节会被拆开；extent / TextOut 与 GGO 会走不同的解码）。
5. **方案 B（PUA 空闲码位 + 运行时覆盖）不干净**：CP932 唯一「语义空闲」的码位是用户定义区 `U+E000–E757`，但引擎**硬编码**把整个 `0xF040–0xF9FC` 交给 **AGE Extend 的变体 HFONT**（F040–F044 用 180° 变体，F045–F9FC 用另一组变体）。中文 glyph 放进 PUA，真机由 AGE Extend 画，不是 Amayui CN；在我们的 shim 里能「碰巧」工作只是因为我们注册了「忽略字面名 + 忽略 lfEscapement」两条宿主偏差。
6. **推荐方案 C′（构建期码位分配 + 现有 cmap 重写）**：给新汉字分配一个**合法的、非 PUA 的、Unicode 映射唯一的 CP932 双字节码**，写进字典（或在等价的分配账本里），然后 `pnpm tools fonts build` 重新烘字体。**零 guest / 零 shim / 零 VFS / 零运行时覆盖**；BIN 仍是合法 CP932，原引擎至少能正确解析/度量/切片，装上我们的字体就显示正确字形。已用内存内原型验证：给 `龘` 分配 `娃`（0x88A1）后，重建字体的 `cmap[U+5A03] == cmap[U+9F98] == 46042`。

---

## 1. 「用 SHIFTJIS 做一次转换」的准确位置

### 1.1 否定：文本路径没有 CP932→Unicode 转换

**证据（EA）**

- `MultiByteToWideChar` 在 AGE.EXE 的全部直接调用点只有 2 处：
  - **0x481683**，属于 `sub_4815C0`（0x4815C0）；其调用方是 `sub_484760`（0x484760），后者在 **0x484800** 调 `MFCreateMediaSession` ⇒ **媒体会话 / 文件名**路径。
  - **0x4847F2**，属于 `sub_484760`（0x484760）；同一函数在 0x484800 调 `MFCreateMediaSession` ⇒ 同上。
- `WideCharToMultiByte` 的全部直接调用点：
  - **0x4077EB / 0x407AA7**，属于 `sub_407540`（0x407540）；C 侧可见 `pvarg.bstrVal`（OLE VARIANT → 字符串）⇒ **OLE / COM** 路径。
  - **0x49827D**，属于 `sub_497FE0`（0x497FE0）；同样处理 `pvarg.bstrVal` ⇒ OLE / COM 路径。
- 文本绘制路径（0x204 / 正文）的调用链里**没有** `MultiByteToWideChar`：`sub_46F2D0`（0x46F2D0，0x204 的请求体 `sub_456710` 调用）的外部库调用是 `strlen / strcpy_s / GetCurrentObject / SelectObject / DeleteObject / qmemcpy / GetGlyphOutlineA` 等，**没有** `MultiByteToWideChar` / `WideCharToMultiByte`（`pnpm tools disasm-fn show 0x46F3D4` 的「外部/库调用」行）。

**结论**：用户说的「一条指令用 SHIFTJIS 做一次转换」**不是一次 Unicode 转换**。如果它指的是「引擎按 Shift-JIS 解释文本字节」，那是真的（见 1.2）；如果它指的是「某条指令把文本转成 Unicode / 宽字符」，则**被上述调用点证伪**。

**证伪条件**：在文本路径（0x204 / 0x6e / 0x7d / 0x196 / 0x82 / 0x2c5–0x2c8 的调用链）里找到任何一处 `MultiByteToWideChar`、或找到文本以 UTF-16 / `wchar_t` 形式经过引擎中间的证据。

### 1.2 真正的 CP932 语义点（都在 **guest** 侧）

| 位置 | 是什么 | 证据 |
|---|---|---|
| **spec `CORE-OPS-RENDER-TEXT-204`** | 0x204 的文本字节串「按 **Shift-JIS** 解释：单字节与双字节混排，前导字节引入一个双字节字符；`0x8140` 走特例分支」 | `data/spec/chapters/60-ops-render.md:93-99` |
| **EA 0x46F3D4**（`sub_46F2D0` 内） | 前导字节 / 半角 / 空格的字节级判定：`cmp edi,20h` / `cmp edi,7Fh` / `lea ecx,[edi-0A0h]; cmp cx,3Fh` | `node tools/cli.mjs disasm-at at --ea 0x46F3D4 --lines 40` |
| **EA 0x46F4CD**（`sub_46F2D0` 内） | 把两个字节打包成 16 位字形码：`movzx ecx, byte ptr [eax+1]` → `shl edi,8` → `add di,cx` → `movzx edi,di`；并在 **0x46F4DA** 把 `[eax+1]` 清 0；随后 `cmp di,8140h`。★ 它进入打包分支的判据在 0x46F4C0–0x46F4CD：`>=0x80` 且不在 `0xA0..0xDF` 就当作 lead（**连 0x80 都算 lead**，比 0x2c7 的 `0x81..0x9F / ≥0xE0` 还宽） | 同上（0x46F4B0 起的窗口） |
| **spec `CORE-OPS-TEXT-SUBSTR-2C7`** | 0x2c7 的字节子串：双字节首字节判据是**纯算术启发式**（`0x81..0x9F` 或 `≥0xE0`；`0xA0..0xDF` 当单字节）——**不查任何码页表** | `data/spec/chapters/60-ops-text.md:258-269` |
| **opcode 0x2c5 / handler 0x430900** | `strlen`（**字节**长度），不含 CP932 语义 | `pnpm tools opcodes handlers --opcode 0x2c5`；`disasm-fn show 0x430900` |
| **opcode 0x2c6 / handler 0x430940** | `setlocale(0, "japanese")` + `_mbstrlen` ⇒ **按 CP932 字符数**计长；`0x430950` push `Locale`（字符串 = `"japanese"`，`.c:4706`），`0x430962` call `_setlocale`，`0x430974` call `__mbstrlen` | `disasm-fn show 0x430940 --lst` |
| **opcode 0x2c8 / handler 0x434260** | `setlocale(0, "japanese")` + `_mbstrlen` + 逐字节 `_mbbtype` 判前导/尾字节 ⇒ **按 CP932 字符**切片；`0x4342C5` push `Locale`，`0x4342DE` call `__mbstrlen` | `disasm-fn show 0x434260`；`disasm-at at --ea 0x4342C5 --lines 20` |
| **opcode 0x2c7 / handler 0x433FD0** | 字节子串（spec 的纯算术判据；不调 `_mbbtype`） | `pnpm tools opcodes handlers --opcode 0x2c7`；`disasm-fn show 0x433FD0` |

**spec 覆盖缺口（诚实项）**：0x2c5 / 0x2c6 / 0x2c8 **不在 spec 正文里**——`data/spec/audit.json` 的 `.gaps[2].ops` 明确列着它们。它们是**未成篇的 opcode**；上面给的是 handler EA + 逐字指令，不是 spec 规则 id。

**补充（locale 的来路）**：guest CRT 的 `setlocale("japanese")` 会走 `__setlocale_set_cat`，其中在 **0x4F38B0** 调 `j_GetCPInfo` 建 mbctype / lead 表；shim 对 932 返回 CP932 的 lead 范围（`kernel32_bootstrap.cpp:190-205`）。⇒ `_mbstrlen` / `_mbbtype` 的 CP932 语义是**由 guest CRT + shim 的 GetCPInfo 共同保证的**，不是宿主 `MultiByteToWideChar`。

**结论**：引擎在**脚本字符串层**就依赖 CP932 的几个字节级性质（前导字节范围、字符数、按字符切片）。这些不是「一个可切换的 codepage 参数」，而是**硬编码在 guest 指令语义里**。

### 1.3 唯一的 CP932→Unicode 在 **shim**

- **`char32_t gdiCp932Char(std::uint32_t uchar)`**：`apps/emulator-lift/src/host/font.cpp:1164`。把 A 版 API 的 `uChar` 按 `(值>>8, 值&0xFF)` 还原成 1/2 字节，再 `cp932Decode()`；**非法 CP932 序列**时「如实按 Unicode 码点兜底」（直接返回 16 位值本身）。
- **`std::vector<char32_t> gdiDecodeCp932(std::string_view)`**：`apps/emulator-lift/src/host/font.cpp:1145`。整串走 `cp932ToWide()`；**非法字节被静默跳过**（`core/cp932.cpp:83-99`：`n == 0` 时 `++i`，不产出替换字符）。
- `GetGlyphOutlineA` 的唯一转换点：`apps/emulator-lift/src/win32-shim/gdi32_font.cpp:255` `const char32_t cp = gdiCp932Char(uchar);`，然后 `gdiGlyph()`（`:273`）。
- `GetTextExtentPoint32A` / `TextOutA` 走 `gdiDecodeCp932()`（`font.cpp:1251` / `:1349`）。

**结论**：把 CP932 字节换成 Unicode 的**唯一一层是 shim**，而且 **GGO 与 extent/TextOut 的非法字节处置不同**（GGO 用原始 16 位值兜底；extent/TextOut 丢掉非法字节）。这一条是评估方案 A 的关键（见 §4）。

### 1.4 对用户说法的裁决

- ✅ **已证**：「引擎按 Shift-JIS 解释文本字节；强行 UTF-8 会坏」——坏在**多个 guest 字节级语义点**（§1.2）和 **GGO 的 16 位打包**（0x46F4CD），不是坏在「一次 Unicode 转换」。
- ❌ **未证 / 反证**：「引擎内部有一条指令会用 SHIFTJIS 做一次转换」——文本路径没有 `MultiByteToWideChar`；文本绘制路径不产生 Unicode 中间值。**不要把这条当前提**。

---

## 2. 当前字体链

### 2.1 字体从哪加载

| 环节 | 事实 | 证据 |
|---|---|---|
| 编译期缺省 | `LIFT_HOST_FONT_PATH = <repo>/corpus/assets/fonts/Amayui-CN_cnjp.ttf`；Bold 由 `-Bold.ttf` 派生 | `apps/emulator-lift/CMakeLists.txt:78`、`:351-353` |
| 运行期解析顺序 | `--font-face` > 配置 `font.face` > `<distRoot>/fonts/Amayui-CN_cnjp.ttf` > `LIFT_HOST_FONT_PATH`；显式给了但不存在 / 全都不在 ⇒ `exit 2` | `apps/emulator-lift/src/entry/run_app.cpp:1516-1543`（`resolveHostFontFace` 在 `:1520`） |
| 实际加载 | `FT_New_Face(path)`，按 host path 缓存在 `FontEngine::Impl::faces` | `src/host/font.cpp:389`（`faceFromPath`） |
| 字号 | `faceForSize()` 按像素字号 `FT_Set_Pixel_Sizes` | `src/host/font.cpp:482` |
| 内存字体 | `AddFontMemResourceEx` 字节**拷贝** → `FT_New_Memory_Face` → **只当缺字后备**（主 face 有该码位时永不使用） | `src/win32-shim/gdi32_font.cpp:643`；`src/host/font.cpp:677`（`addMemoryFont`） |
| 发行字体 | `corpus/assets/fonts/Amayui-CN_cnjp{,-Bold}.ttf`（LFS）；release 只带这两份 | `docs/03-emulator/fonts.md` §1；`tools/lib/release.mjs:68-75` |

### 2.2 字体对象 / 字形对象

- **引擎侧**：字体对象是**引擎级单例**（`Engine+0x14D30`），持 A/B 两支 × 横/竖四份描述与物化后的 HFONT、主/副色、绘制模式、对位模式（`docs/02-engine/spec-audit-2026-10.md` §十七，锚 0x423390 / 0x456710 / 0x415708）。
- **shim 侧**：没有持久「字形对象」。`GdiFontObject` 只存 `GdiFontDesc`（`font.h:311-326`）；字形是每次请求算出的 `GlyphMask`（`black_box_x/y`、`origin_x/y`、`advance`、`coverage`，`font.h:180-189`），按 `(cp, size, bold, face, provider)` 缓存在 `FontEngine::Impl::cache`（`font.cpp:311-317`）。
- **字形来源**：FreeType 从**轮廓 TTF** 现场栅格化成 `GlyphMask`（`FT_Load_Char` + `FT_Render_Glyph` 的位图 → `buildMaskFromSlot`）。**不是**预烘位图 / 图集。
- **缺字判据**：`FT_Get_Char_Index(face, cp) != 0`；**不是** `FT_Load_Char` 的返回值（缺字时它仍成功并给 glyph 0 `.notdef`）。`glyphIndexFor` 在 `font.cpp:612`；`glyph()` 在 `:769`，`:828` 判主 face，`:830-833` 按登记顺序试后备，`:858-866` 全缺 ⇒ `.notdef` + 计数 + 首次 warn。

### 2.3 shim 接管了哪些 API

**已接管（`gdi32_font.cpp:729-736`）**

`CreateFontIndirectA` · `GetTextMetricsA` · `GetGlyphOutlineA` · `GetTextExtentPoint32A` · `TextOutA` · `EnumFontFamiliesExA` · `AddFontMemResourceEx` · `RemoveFontMemResourceEx`。

**明确未实现**（`rg` 在 `src/win32-shim` / `src/host` 里只命中注释，没有登记）：

`GetCharABCWidths*` · `ScriptGetCMap` · `GetFontData` · `ExtTextOutA/W` · `DrawTextA/W` · `TextOutW` · `GetTextExtentPoint32W` · `GetGlyphOutlineW` · `GetTextMetricsW`。

⇒ 引擎（A 版 API）的取字/推进/绘制只经过上面 8 个入口；**没有 `GetGlyphObject` 这个接口**（用户方案 B 里提到的名字在本仓不存在）。

**三个文本 API 的唯一收敛点**：

- `GetGlyphOutlineA` 的 `gmCellIncX` → `gdiGlyph()`（`font.cpp:1185`）→ `FontEngine::glyph()`。
- `GetTextExtentPoint32A` 的宽 = Σ `gdiGlyph().advance`（`font.cpp:1247-1258`）。
- `TextOutA` 的推进 = 同一个 `gdiGlyph()`（`font.cpp:1312` 起 `gdiDrawText`）。
- UI / 插件绘制也走 `FontEngine::glyph()`（`ui/raster.cpp:138` / `:186`），所以 `FontEngine::glyph` 是**整个宿主**的唯一收口。

### 2.4 「日文 codepoint → 中文字型」的映射表在哪

**运行期没有这张表。** 它在**构建期**被烘进字体 `cmap`：

1. 真源：`data/translations/subs-cn-jp.json`（**简体 → 日文写法**，3000 条；本次只读统计：3000 个键 / 3000 个唯一值 / 全部单字符 / 无 PUA 值）。它只解决「文本层写哪个码位」。
2. 字体构建：`tools/lib/fonts.mjs` 的 `remapCmap()`（`:396-409`）把字典**反转**（日写法 → 简体），对除平台 1（Mac）外的每个 cmap 子表做 `cmap[日写法.codePoint] = cmap[简体.codePoint]`；`buildCnjp()`（`:597`）只重写 cmap / name / OS/2，`glyf` 等 18 张表逐字节搬运。
3. 结果：字体 cmap 的**键 = 日文写法的 Unicode 码点**，**值 = 简体字的 glyph id**。**不是** CP932 字节，**不是**字形索引当键。
4. 运行期：BIN 里是 CP932 字节 → shim `cp932Decode` → Unicode → FreeType `FT_Get_Char_Index(cmap)` → glyph。字体里**没有** Shift-JIS（platform 3 / encoding 2）cmap（实测子表只有 `0/3`、`0/4`、`0/5`、`3/1`、`3/10`；`0/5` 是 f14 变体序列）。所以 `CP932 字节 → Unicode` 必须由 `core/cp932.cpp` 完成。

**读数（2026-12-07 / 本机）**

```text
字典条目 3000 · 唯一值 3000 · 多字符值 0 · PUA 值 0
Amayui CN cmap: 0/3 f4 43676 · 0/4 f12 46272 · 0/5 f14 0 · 3/1 f4 43676 · 3/10 f12 46272
汉(U+6C49)=33068 · 漢(U+6F22)=33068      ← 字典 `汉→漢` + cmap 重写的直接证据
你(U+4F60)=25760 · 凜(U+51DC)=25760
龘(U+9F98)=46042（有 glyph）· U+E010=0 · U+E700=0（PUA 整段无映射）
```

---

## 3. 今天「映射表里没有的汉字」会怎样

### 3.1 第一故障在**文本层**：`toBin()` 落成全角空格

**证据**

- `tools/lib/cn-jp.mjs:34`：`export const FALLBACK = '　'`（全角空格）。
- `tools/lib/cn-jp.mjs:59-73`（`toBin`）：`canEncodeCp932(ch) ? ch : (dict[ch] ?? FALLBACK)`；字典缺 ⇒ `stats.fallback += 1`、`stats.unmappable.set(ch, …)`，**写进 BIN 的是 `　`**。
- 控制台报告：`tools/patch.mjs:396-400`（`patch build`/`apply` 的「字典缺口」）与 `:887-891`（`patch set`/`edit` 的警告）——**都是 `process.stdout.write` 警告，不改变退出码**。
- `patch verify` 的判据口径：`tools/lib/patch.mjs:196-197` 明写「`subsSha` 与当前字典一致 … `--verify` 报出（**不阻断**：换字典的后果要显式看见）」；`patch verify` 不会因为「字典缺口」红。
- 实测（本机，真实字典）：

```text
toBin('龘') = "　"      ← 字典无、CP932 编不进 ⇒ 全角空格
toBin('汉') = "漢"      ← 字典有 ⇒ 写日文写法
toBin('与') = "与"      ← CP932 编得进 ⇒ 原样写
```

**结论**：新汉字若「编不进 CP932 且字典里没有」，它在 **BIN 里就是一个空格**；引擎画的是空格，**根本不进字体查找**。这不是 `.notdef`，不是 `?`，也不是崩溃；是**静默空白 + 一条控制台警告**。

### 3.2 第二故障在**字形层**：只有「有码位但字形不对」或 `.notdef`

分三种情况：

1. **字本身 CP932 可编（不进字典）**：`toBin` 原样写该码位；字体 cmap 在**该 Unicode** 上有 Sarasa SC 字形 ⇒ 画的是**简体字形**（基底是 SC）——通常是正确的。没有警告。
2. **字典有新条目，但发行字体没重新烘**：BIN 里是新条目的日文写法；旧字体 cmap 仍把这个码位指向**日文字形**（不是新条目对应的简体字形）⇒ **静默错字**。`pnpm tools fonts verify` 会在「按当前字典重建 vs corpus 基准」不等时报红（`tools/test/fonts.test.mjs` 第 1 条），**前提是它被跑**；`patch` 侧不会检查字体覆盖。
3. **字形的 Unicode 在字体里不存在**（PUA / 非 BMP / 极少数基底缺字）：`glyphIndexFor` 返回 0；主 face + 全部后备都缺 ⇒ `FontEngine::glyph` **诚实画 `.notdef`**：`++notdef_glyphs`、首次一行 `[font] 缺字形：U+…`、`--profile` 的 `font!glyph-fallback notdef=…` 计数 +1；GGO 仍然返回一块位图（`.notdef`），**不失败、不崩、不换成 `?`**（`TEXTMETRICA.tmDefaultChar = '?'` 只是度量字段，不参与绘制）。证据：`font.cpp:858-866`；`docs/03-emulator/fonts.md` §3.2 / §4.3；`tests/gdi_font_fallback.cpp` 的 ②③⑤。
   - PUA（`U+E000–E757`）的补充：Amayui CN **整段无映射**（实测 `U+E010=0`、`U+E700=0`）；游戏自带 `AGE Extend` 作为后备有 `U+E010`（docs §4.2 / §7）。

### 3.3 一句话

**「字体没有它的映射」在今天的代码里不是第一因**：第一因是**字典没有它的码位** ⇒ 文本被写成空格。字体的 cmap 只决定「已经到达字体的那个码位画谁的字形」。这也解释了为什么「给未出现过的汉字分配空闲 codepoint」这个方向本身是对的——但它应当发生在**文本/构建层**，不是运行时覆盖。

---

## 4. 方案 A：改引擎接受非 SHIFTJIS

### 4.1 具体要改哪一层

| 层 | 要改什么 | 能不能只改这一层 |
|---|---|---|
| **guest 代码** | 0x204 的前导字节判定 / 16 位打包（EA 0x46F3D4、0x46F4CD）；0x2c5/0x2c6/0x2c7/0x2c8 的长度/切片语义（handler 0x430900 / 0x430940 / 0x433FD0 / 0x434260）；以及所有按字节走文本的地方 | 要改 `AGE.EXE` 的机器码 ⇒ **违反 §13.4「不为翻译去改 AGE.EXE」**；且 AOT 执行源被 pin（§12.5），改 PE 不是「改数据」 |
| **BIN 格式** | type 2 内联字符串是「脚本缓冲第 raw 个 32 位字起、NUL 结尾、逐字节 XOR 0xFF」（spec `CORE-POOL-TAG-IMMEDIATE`，`40-pools.md:121-140`）；没有长度前缀 ⇒ 换成 UTF-8（3 字节/字）会**改变缓冲长度和所有后续 offset**，必须由汇编器整体重排 | 可以重排，但产物已不是原引擎能按 CP932 读的 BIN |
| **shim** | 在 `gdiDecodeCp932` 里改 UTF-8 解码；在 GGO 里把跨调用的 UTF-8 字节「拼回来」 | **不够**（见 4.2） |
| **宿主重实现** | 把 guest 的字符串/排版语义用 C++ 重写一遍 | **违反 §12.8 第 1 条**（AOT 臂只有 IR + shim；native override 已于 2026-12-04 整套删除） |

### 4.2 为什么「只改 shim 的 codepage 转换」不够

- **GGO 每次只收到 16 位**：0x46F4CD 一次读 2 字节并 `(b0<<8)|b1`；UTF-8 的 3 字节汉字会被拆成「2 字节 + 1 字节」，第二次调用的 16 位值是「剩下的 1 字节 + 下一个字符的第 1 字节」。shim 没有「字符边界」信息，除非做跨调用的状态机——而引擎在两次调用之间还会改文本缓冲（`mov byte ptr [eax+1], 0`，0x46F4DA），状态机不可靠。
- **extent / TextOut 与 GGO 解码不一致**：extent/TextOut 走整串 `gdiDecodeCp932`（非法字节**静默丢弃**，`core/cp932.cpp:83-99`）；GGO 走 `gdiCp932Char`（非法序列**返回原始 16 位值**，`font.cpp:1181`）。UTF-8 文本会让「`extent == Σ GGO.gmCellIncX`」这条合同直接不成立（`gdi32_font.cpp` 文件头第 11/19 行）。
- **guest 的长度/切片仍然按 CP932**：`0x2c6` 用 `_mbstrlen`（`setlocale("japanese")`），`0x2c8` 用 `_mbbtype`，`0x2c7` 用纯算术前导字节；UTF-8 在 CP932 眼里是「2 字节 1 个字符、3 字节 2 个字符」（`E4 B8 AD` → `E4B8` + `AD`），自动消息时长、substring、`strlen` 全部错。
- **文本记录 / 排版**：`0x204` 的 spec 明确「字节串按 Shift-JIS 解释」；`0x82` 的文本记录「编码是游戏码页的单字节串」（`60-ops-text.md:107`）。

**结论**：A 的最小可行形态是**改 guest 或重写 guest 语义**，两者都被本仓纪律挡死；「只改 shim」只会得到「能画一部分、度量/切片/排版不一致」的半成品。

### 4.3 对原引擎消费中文资源的影响

- UTF-8 BIN 对原引擎**不是「显示成错字」，而是「字节语义错了」**：原引擎按 CP932 前导字节切字符、按 `_mbstrlen` 计数、按 `(b0<<8)|b1` 取字形 ⇒ 长度、切片、字形码、甚至字符串比较都可能错。
- ⇒ 必须为 AOT 单独分发一套 BIN；原引擎那套 BIN 不能复用。**这是真正的「资源分裂」代价**。
- 注意：**任何**中文译文本来就需要我们的 Amayui CN 字体（原版字体没有简体字形）。所以「独立分发字体」不是 A 独有的代价；A 独有的是「**BIN 字节不再是原引擎可解析的 CP932**」。

### 4.4 有没有更小的改法

有，但不是 A：**不改编码，改「新字分配哪个 CP932 码位」**（见 §5 的 C′）。`MultiByteToWideChar` 的 shim 已经支持 932 / 65001（`kernel32_bootstrap.cpp:259-320`）；问题是**文本路径根本不调它**，所以「把 codepage 改成 65001」没有落点。

---

## 5. 方案 B：注册时分配空闲 codepoint + 运行时覆盖

### 5.1 可用 codepoint 范围

| 空间 | 可用性 | 证据 / 结论 |
|---|---|---|
| **CP932 用户定义区** `0xF040–0xF9FC` → `U+E000–U+E757` | **语义上唯一「空闲」**：`cp932Decode` 解出 PUA；`canEncodeCp932(U+E010)` = true，`encodeCp932` = `F0 50`；但 **Amayui CN 无 PUA cmap** | `core/cp932_table.h`；实测 `cp932Pair(0xF0,0x50)=U+E010`；`docs/03-emulator/fonts.md` §4.2 |
| 同上，但**引擎侧** | ❌ **不干净**：整个 `0xF040–0xF9FC` 被硬编码给 **AGE Extend 的变体 HFONT** | EA **0x46E548**（`mov ecx,0F040h`；0x46E54D `cmp si,cx`）、**0x46E556**（`mov edx,0F044h`；0x46E55B `cmp si,dx`）、**0x46E66B**（`mov edx,0F9FCh`；0x46E670 `cmp si,dx`）；F040–F044 选 `[ebx+3965Ch]/[ebx+39660h]`（180° 变体，0x46E590 / 0x46E663），F045–F9FC 选 `[ebx+39644h]/[ebx+39648h]`（0x46E697 / 0x46E6A7）。这些 HFONT 由 `sub_459F40` 用字面名 `AGE Extend` / `@AGE Extend` 创建：**0x45A2C5** push `aAgeExtend`（0x5208D8）、**0x45A2F7** push `aAgeExtend_0`、**0x45A653 / 0x45A671 / 0x45A69D / 0x45A6BA** 存四份 HFONT；`0x45A677 mov eax,708h`（= 1800 = 180°）设 `lfEscapement`/`lfOrientation` |
| **非 PUA 的合法 CP932 双字节码** | ✅ 可用：引擎**没有**对它们做特殊分支（在 `.lst` 里搜 `0F040h` / `0F9FCh` / `0FA40h`，只命中 0x46E548/0x46E556/0x46E66B）；`_mbstrlen` / `_mbbtype` 只按 lead/trail 字节范围判 | 见 §5.2 的唯一性约束 |
| 未分配 / 非法 CP932 字节对 | ❌ 不可用：`cp932Decode` 返回 0 ⇒ GGO 走「原始 16 位值」兜底、extent/TextOut 丢掉 ⇒ 两条路径不一致；且改 `cp932_table` 会破坏「三平台同一张表」口径（`docs/03-emulator/encoding-backend.md`） |  |

**关键新证据（本轮）**：`sub_459F40` 给 PUA 用的四份 HFONT 的 `lfFaceName` 是 **`AGE Extend` / `@AGE Extend`**。所以「PUA 码位 + 我们往 Amayui CN 里加 cmap」在**真机**上不会画中文：引擎在量度/排版时已经把 PUA 字符切到 AGE Extend 的变体字体上。它在我们 lift 里能「工作」，只因为 `CreateFontIndirectA` 忽略字面名（`gdi32_font.cpp:160`）且 `lfEscapement` 只存不用（`font.h:312-313`、`gdi32_font.cpp:140-141`、`gdiGlyph` 不读它）——这两条都是登记在 `SCOPE.md` §5 的**宿主偏差**，不是引擎语义。

### 5.2 非 PUA 码位的分配约束（如果走 B/C′）

CP932 的 9,553 个已定义双字节码里，**786 个码位属于重复映射组**（同一个 Unicode 有两个以上码位，例如 `U+222A` = `81BE/879C`）。因为字体 cmap 的键是 **Unicode**，重写一个重复码位的 Unicode 会**连带改掉另一个码位的字形**。所以分配必须满足：

1. 合法双字节（不是单字节 / 控制 / 未分配）；
2. **不是 PUA**（`0xF040–0xF9FC`）；
3. **Unicode 映射唯一**（该 Unicode 没有第二个 CP932 码位）；
4. **不是当前字典的任一 key 或 value**（value 冲突会让两个条目共用一个 cmap 键，后写覆盖前写；key 冲突会改掉某个简体字自己的 cmap 源字形）；
5. **不出现在基线文本 / exe 字符串里**（否则未翻译的原文会被画成我们分配的字）；
6. 目标简体字在基底字体 cmap 里有 glyph（`cmap[cn] != 0`）。

**本机读数（2026-12-07；扫描范围 = 941 个 `dist/views/data/*.BIN.txt` + `AGE.EXE.lst` 的 3,053 条 `db '...'` + `patch.json` 的 203,583 个字符串值按 `toBin` 映射后的码位）**：

```text
已定义双字节码 9553
当前文本/字符串用到的双字节码 3865
满足 1–5 的 CJK 汉字候选（U+4E00–9FFF） 1163
样例：88A1=U+5A03 娃、88AE=U+65ED 旭、88B2=U+6893 梓、EA83=U+9EF9 …
```

> 这是**下界**：扫描只覆盖脚本视图 + exe 的 `db` 字符串 + 当前 patch；没有覆盖全部 UI 数据 / 配置文本。分配工具必须用同一套扫描（并在未来文本变化时复核）。

### 5.3 覆盖点：哪个接口是唯一收口

- **本仓没有 `GetGlyphObject`**。唯一的取字收口是 **`FontEngine::glyph(cp, size, bold, out, face)`**（`src/host/font.cpp:769`）：
  - GDI：`GetGlyphOutlineA` → `gdiGlyph()`（`:1185`）→ `fonts.glyph()`；
  - 度量 / 推进：`gdiTextExtent` / `gdiDrawText` 也走 `gdiGlyph()`；
  - UI / 插件：`ui/raster.cpp:138` / `:186` 直接 `font.glyph()`。
- 若要「运行时覆盖」，最小改动是在 `glyphIndexFor()` / `glyph()` 前面加一层 `cp → provider/cp` 映射；但**必须**同时：
  - 参与 `Impl::cache` 的键（现有键已含 `cp`，改映射后要 `clearCache()`）；
  - 处理 `provider`（覆盖不能只改主 face 的 `FT_Get_Char_Index` 结果，否则缓存键会串）；
  - 主字体是**文件路径**加载的（`faces` 按 path 缓存，`font.cpp:389`）：**运行期换主字体 / 改文件内容不会自动重载**；要换只能 `fontSetConfig` 换 path（换代清缓存）或加新的加载路径。
- ⇒ 运行时覆盖**不是「一个钩子」**，它要动缓存 / 字体生命周期 / provider 语义。构建期 cmap 重写则完全绕开这些。

### 5.4 文本字节改写：注册 BIN 时 VFS 后处理可行吗

**结论：不可行 / 不干净。**

- **inline type 2 字符串没有长度前缀**：`raw` 是「脚本缓冲第 raw 个 32 位字」的偏移，字节以 NUL 结尾、逐字节 XOR 0xFF（`CORE-POOL-TAG-IMMEDIATE`，`40-pools.md:121-140`）。把 3 字节 UTF-8 改成 2 字节 CP932 会**改变缓冲长度和后续所有 offset**；VFS 是字节层，不做 BIN 重排。
- **只有 2 字节 → 2 字节的同长替换是安全的**：`0x8140` / 任意双字节码 → 另一个双字节码，长度、offset、NUL 位置都不变。⇒ **作者/构建期就应该写占位码**；注册时的「后处理」是多余的。
- **全局字符串记录**：28 字节记录 + 容量/长度（`40-pools.md:348-377`）；同长替换安全；改长度会触发内联/间接切换和容量问题。
- **`strcat`（0x193）的结果不在 BIN 里**：它是运行期把左右两串拼起来（`CORE-OPS-TEXT-CONCAT-193`，`60-ops-text.md:494`）。VFS 看不到、也改不了运行期结果；只有「按字符分配」才能让每个片段各自可渲染（按词分配会在拼接处失效）。
- **VFS 没有 BIN 解析器**：`apps/emulator-lift/src/core/vfs.cpp` 只做路径映射（`overlay > 写影子 > bundle > 安装树`），没有任何 BIN / 脚本格式解析。要加「注册时改字符串」= 在宿主重写一份格式层（TS 的 `packages/age-format` 才是真源），**blast radius 很大且与单一真源冲突**。
- **范围 / 冲突 / 回滚**：码位分配必须是**全局**（一份字体、一张 cmap），不能 per-BIN；per-BIN 分配会在同码位不同字时冲突。运行时全局表要并发/缓存/失效/回滚，构建期只需重建。

### 5.5 方案 B 的裁决

- 若「空闲 codepoint」= **PUA**：不可作为干净方案（引擎硬编码 AGE Extend；真机不画我们的字；依赖两条宿主偏差）。
- 若「空闲 codepoint」= **非 PUA 的合法 CP932 码**：机制上可行，但**不需要运行时覆盖**——构建期分配 + 现有 cmap 重写就够了（这就是 C′）。运行期覆盖只增加缓存 / 生命周期 / VFS 解析的复杂度。
- **性能**：一次 cmap 查表（构建期）vs 每次取字查覆盖表（运行期，需处理缓存失效）；构建期更优。
- **需要的守卫**：见 §7.4。

---

## 6. 方案 C：字体层 fallback（未知 codepoint 直接用宿主字体 / 宿主字形）

### 6.1 引擎字体是位图还是轮廓

**轮廓 TTF**：`corpus/assets/fonts/Amayui-CN_cnjp.ttf`（Sarasa Gothic SC 基底 + cmap 重写），FreeType 在运行期按字号栅格化成 `GlyphMask.coverage`；GGO 再把覆盖率量化成 1bpp / 17 级 / 65 级位图（`gdiPackGlyph`）。**没有**预烘字形图集 / 位图字体。`glyf` / `hmtx` / `GPOS` 等表逐字节来自基底（`tools/lib/fonts.mjs` 文件头三步变换）。

### 6.2 「未知 codepoint 直接用宿主字形」需要什么信息

- 取字链的输入是 **16 位 CP932 码**（GGO 的 `uChar`）或 **CP932 字节串**（extent / TextOut）。
- shim 能拿到的中间量只有：CP932 字节对 → `cp932Decode` → Unicode 码点。**没有**「原始 UTF-8 码点」这回事——引擎不会把它交出来。
- ⇒ 宿主 fallback 只能救「CP932 能表达的码位」（含 PUA）在 Amayui CN 缺字形的情况；**救不了「UTF-8 新汉字」**，因为引擎根本没把那个 Unicode 码点交到字体层。
- 需要的额外信息只有两样：**(a) 一个 CP932 可表达的码位**（作者/构建期分配）；**(b) 该码位到目标 Unicode 的映射**（cmap 重写即可）。不需要字形索引、不需要 CP932 原始字节传给 FreeType。

### 6.3 能否在 shim 里加字形而不改引擎

**能，但不是解决本题的层**：

- `AddFontMemResourceEx` 已经能在 shim 里加 face（`gdi32_font.cpp:643`；`FontEngine::addMemoryFont`），但它是**后备**：主 face 有该码位时永不使用（`font.cpp:828-833`）；PUA 还会被 AGE Extend 抢在前面。
- 也可以给 `FontEngine` 加一张「Unicode → 备用 face」的覆盖表；但**码位仍必须是 CP932 可表达的**，而且运行期换主字体 / 清缓存 / provider 语义都要处理。**不值得**：同样的事情在构建期写 cmap 更简单、可复现、可逐字节校验。

### 6.4 方案 C 的裁决

**方案 C（宿主字形 fallback）本身不能解决「新汉字没有字体映射」**：它解决的是「字体里缺某个已有码位的字形」，而今天的问题是「文本层没有把新汉字变成任何可达码位」。**C 只能作为 C′ 的补充**：如果分配到的码位对应基底也缺字形（非 BMP / 极少数），再考虑从宿主字体借 glyph 或换基底——但那是另一件事，不是主路径。

---

## 7. 对比与推荐

### 7.1 对比表

| 维度 | A：改引擎接受非 SHIFTJIS | B：运行时分配 + 覆盖 | C：宿主字形 fallback | **C′：构建期分配 + cmap 重写** |
|---|---|---|---|---|
| 改 guest | 要（EA 0x46F3D4 / 0x46F4CD / 0x430940 / 0x434260 …） | 不改 | 不改 | **不改** |
| 改 shim | 要（且不够） | 要（glyph 覆盖 + 缓存/生命周期） | 要（新 face / 映射） | **不改** |
| 改 BIN 数据 | 要（UTF-8 重排；原引擎不可读） | 要（VFS 后处理，或不必要） | 不改 | **不改**（作者写占位码） |
| 改字体 | 不要（但字体仍需覆盖新字） | 要（加 cmap / face） | 要（加 face / 借 glyph） | **要（重新烘 cmap）** |
| 原引擎 + 我们的字体 | ❌ BIN 字节语义已坏 | ⚠ PUA：被 AGE Extend 抢；非 PUA 等价于 C′ | ⚠ 只救已有码位 | ✅ **BIN 仍是合法 CP932；装我们的字体即正确**（推测 2，未真机） |
| 原引擎 + 原版字体 | ❌ | ⚠ 显示占位字 | ⚠ | ⚠ 显示占位字（不是乱码）（推测 2） |
| 违反 §13.4 / §12.8 | **是** | 否（但引入宿主语义） | 否 | **否** |
| 测试面 | 要改多条 guest 语义测试 | 缓存/生命周期/并发 | 字体 fallback | **字体 cmap + GGO + extent，现有面** |
| 复杂度 / blast radius | **高** | **中高** | 中 | **低（数据 + 工具 + 守卫）** |
| 可回滚 | 难 | 中 | 易 | **易（删字典条目 + 重烘）** |

### 7.2 推荐：C′（构建期码位分配 + 现有 cmap 重写）

**为什么最干净**

1. **不碰引擎、不碰 shim、不碰 VFS**：只动 `data/translations/subs-cn-jp.json`、字体构建、守卫。没有 §12.8 的「第三语义实现」问题。
2. **BIN 仍是合法 CP932**：原引擎能正确解析 / 度量 / 切片；装上 Amayui CN 就显示正确简体字形。这是 A 做不到、B 的 PUA 变体也做不到的。
3. **复用现有机制**：`remapCmap()` 已经就是「码位 → 简体字形」；新字只是多一条 `cmap[占位码] = cmap[cn]`。**零新运行期代码**。
4. **可复现、可逐字节校验**：字体构建仍是「基底 + 字典 → TTF」，`fonts verify` 归一化后逐字节比；新增分配是确定性的数据。
5. **失败可见**：分配冲突 / 基线里已存在 / 目标 glyph 缺失 都能在构建期用守卫报红；运行期不会静默错字。

**已做的内存内原型（2026-12-07，本机；不写盘）**

```text
取 龘(U+9F98)（不在任何文本视图 / patch 里；基底 cmap gid=46042；CP932 编不进）
分配 娃(U+5A03)（0x88A1，合法双字节、非 PUA、Unicode 映射唯一、不在文本 / 字典 value 里）
在内存字典加 "龘":"娃"
buildCnjp(base, 新字典) ⇒
  cmap[U+5A03] = 46042
  cmap[U+9F98] = 46042      ← 两者同一个 glyph
  fontProblems(built, 旧 corpus 基准) = 1（非 0 = 字典/基准已不同步，符合预期）
toBin('龘') = "娃" (CP932 88 A1) ; toCn('娃') = "龘"   ← 往返成立
```

**与「现有字典」的关系**：字典的 value 本来就不要求与简体字形等价（例如 `你 → 凜`）；C′ 只是把「选一个日文写法」放宽成「选一个合法 CP932 占位码」。建议在 `data/translations/subs-cn-jp.md` 的「非显然的口径」里补一句：**value 可以是保留码位（不与简体字形等价，仅作占位；字形由 cmap 负责）**。

### 7.3 最小原型步骤（不改代码，或只加工具/守卫）

1. **分配工具**（可先手工，再落成 `tools/fonts.mjs alloc` 或 `tools/lib/alloc.mjs`）：
   - 输入：简体字 `c`；
   - 算 used 集：941 个 `dist/views/data/*.BIN.txt` + `AGE.EXE.lst` 的 `db` 字符串 + 当前字典 values + 当前 patch 输出；
   - 候选：合法双字节、非 PUA、**Unicode 唯一**、不在 used、不在字典 key/value；
   - 检查 `cmap[c] != 0`（基底/当前字体）；
   - 输出建议 `c -> 占位字`（只打印，`--write` 才写）。
2. **写字典**：把 `c -> 占位字` 加进 `subs-cn-jp.json`（或单独的分配账本；见 7.5）。
3. **重烘字体**：
   ```bash
   pnpm tools fonts build --write          # dist/fonts/，先看 dry-run
   pnpm tools fonts build --bold --write
   pnpm tools fonts verify                 # 与 corpus 基准比；会红（字典变了）
   # 显式再烘 corpus 基准（docs §6.2 第 4 步）+ corpus scan --write
   pnpm tools fonts verify                 # 再跑，应绿
   ```
4. **重建 patch**：`pnpm tools patch` / `patch verify`；确认「字典缺口」里不再出现 `c`。
5. **加守卫**（见 7.4）。

### 7.4 验证点（包括「新汉字从未出现在文本数据中」）

**A. 纯字体映射守卫（`tools/test/fonts.test.mjs`，`@env pure` / toolchain）**

- 对**发行字体**（`corpus/assets/fonts/Amayui-CN_cnjp{,-Bold}.ttf`）逐条断言：
  - `cmap[jp] == cmap[cn]` 且 `cmap[cn] != 0`（对全部字典条目；当前 3000 条全过，新分配也要过）；
  - 若删除新分配条目再构建，则 `cmap[alloc] != cmap[cn]`（证明这条守卫**真会红**，不是恒真）。
- 对分配码位断言：`alloc` 合法、非 PUA、Unicode 唯一、不在基线文本 / exe 字符串 / 字典 values 里。
- **Bold 同样跑一遍**（`-Bold.ttf` 的 cmap 也要有 `cmap[alloc]`）。

**B. 文本层往返守卫（`tools/test/patch.test.mjs` 的 mapper 用例 / 新用例）**

- `toBin('龘') == '娃'`（CP932 bytes `88 A1`）；`toCn('娃') == '龘'`；
- `patch verify` 对含 `龘` 的条目不报「字典缺口」；
- 空字典 + `龘` 的负控：`toBin('龘') == '　'`（证明没有分配时确实是空白，守卫不是空转）。

**C. 运行期 GDI 守卫（`apps/emulator-lift/tests/gdi_font.cpp`，assets；或 `gdi-font-fallback` 的 assets 臂）**

- 用分配码的 CP932 字节 `{0x88,0xA1}`：
  - `gdiDecodeCp932(bytes)` == `U+5A03`（CP932 表口径）；
  - `gdiGlyph(fonts, desc, U+5A03)` 返回 true，`black_box_x/y > 0`、`coverage` 非全 0；
  - 与 `gdiGlyph(..., U+9F98)` 的 `advance` / `black_box` / coverage **逐项相同**（同一个 glyph 46042）；
  - `GetGlyphOutlineA` 返回的 `gmCellIncX` == `GetTextExtentPoint32A` 的宽 == `TextOutA` 的推进（现有 `extent-advance` 合同）；
  - `.notdef` 计数**不增加**（`notdefs == 0`），`font!glyph-fallback` 的 `notdef` 不变。
- **负控放在纯字体测试里**（运行期字体已经是分配后的，不能现场回到「未分配」）：`buildCnjp(base, dict_without_alloc)` 的 `cmap[U+5A03]` 必须 **≠** `cmap[U+9F98]`（基底里 娃 的 gid 是另一个值；本机实测 base gid 28452 vs 龘 46042），而 `dict_with_alloc` 的 `cmap[U+5A03] == cmap[U+9F98]`。这样守卫在「忘了写分配」时真会红。
- **测试字符选择**：`龘`（U+9F98）已实测：941 个文本视图 + `patch.json` + exe `db` 字符串里**都不出现**；`canEncodeCp932('龘') = false`；Amayui CN / Bold 的 `gid = 46042`。这正是「从未出现在我们的文本数据中」的用例。
- 负控（不改字典）：`toBin('龘') = '　'`，且 BIN 里那个位置是 `0x8140`（全角空格），GGO 不会报缺字（它画空格）——证明「第一故障在文本层」。

**D. 端到端（可选）**

- 合成一个含 `龘` 的 `show-text` BIN fixture（用占位码 `88 A1`），在 lift 里跑一帧并采样墨水 / 字符格；断言不是空白、且 `--profile` 的 `notdef` 不增。代价较高，C 已覆盖字形链，D 只用于验收。

### 7.5 分配账本：写进字典还是单独文件

- **写进 `subs-cn-jp.json`**（推荐，最小改动）：一条 `"龘": "娃"`；`remapCmap` / `toBin` / `toCn` 全部现成。缺点：value 是「保留码位」而不是「日文写法」，需要在 `subs-cn-jp.md` 补一句口径。
- **单独 `data/translations/subs-cn-jp-allocs.json`**：审计更清楚（码位、理由、分配时间），但会多一份「翻译相关表」，与 `AGENTS.md` §13.1「不要另开一份翻译表」的精神有张力；需要控制脚本 + 守卫。
- **固定保留块**（折中）：在 `subs-cn-jp.md` 里声明一段保留码位（例如 JIS 第二水准末段的若干码），分配只能落在块内；字典 value 仍是单字符，守卫检查「在块内 + 未出现在基线」。块满时显式扩块（一次文档改动）。
- 三种都要有的守卫：**唯一 / 非 PUA / 不在基线 / 目标 glyph 存在 / Bold 也有**。

### 7.6 如果将来必须「运行期」分配

只有当 BIN 是**运行期新生成**且汉字集合在构建期未知时才需要。那时的最小正确形态仍然是：
- 分配表在**宿主/插件侧**生成（不是 VFS 字节改写）；
- BIN 由**格式层**（assembler）整体生成，字符串在生成时就写成占位码；
- `FontEngine` 暴露「注册 cmap 覆盖 / 重载字体」的能力，并在注册后 `clearCache()`；
- 不碰主字体文件路径缓存（否则换内容不重载）；用 `addMemoryFont` 或新的 `fontSetConfig` path。

但这会引入宿主新 API + 缓存生命周期 + 并发问题；**不建议**为「少量新字」走到这一步。

---

## 8. 与「虚拟 APPEND6 注册 BIN」的衔接

> APPEND/AAI 的机制不在本文范围；结论引用同目录的 `append-names.md`（只读报告），并只回答「字体/字符串该怎么接」。

**已证（引用）**

- 「加载所有 APPEND」= 启动期枚举当前目录 `*.AAI`，不是脚本指令；全二进制唯一 `FindFirstFileA` 在 **0x455838**，模式 `*.AAI` 在 0x45580C；枚举函数 `sub_455750`，被基础索引装载器在 **0x415433** 调用（规则 `CORE-FS-INDEX-STACK`）。
- 扩展索引的区号来自头 `+264`（0x45593C），不从文件名解析（`CORE-FS-EXT-INDEX-KEY`）；文件表名字自由，`$N$` 是数据约定不是引擎要求。
- 取件：先松散文件（0x455B31 / 0x40144C），失败再走该索引自己的归档表（0x455B4C / 0x401460）。
- lift 的 VFS 读侧三层：**exe overlay > 写影子（`<appdata>/Game`）> bundle > 安装树**（`vfs.h:253-265`；`vfs.cpp:1452-1464`）。
- 插件 `ctx.appdata` **只有 `stat`**，不能读/写/列游戏目录（`plugin_appdata.h:1-12`）⇒ 纯 JS 插件运行期**不能**自己注册 BIN；要么宿主侧在启动前把 `APPEND06.AAI` / `.ALF` 写进写影子，要么放 bundle，要么新增 VFS 虚拟文件层。

**对本题的结论**

1. **BIN 的文本必须在「写 AAI/ALF 之前」就是最终 CP932 字节**：因为 `inline type 2` 没有长度前缀（§5.4），注册时的字符串改写会改 offset；VFS 也没有 BIN 解析器。
2. **不要让插件/VFS 做「分配 codepoint + 改写字符串」**：
   - 分配必须是**全局**的（一份字体一张 cmap），而 APPEND6 只是「一个 BIN」；按 BIN 分配会冲突。
   - 改写字符串需要格式层（`packages/age-format`）和重排 offset；宿主 VFS 不是这个层。
   - `strcat`（0x193）的结果在运行期才出现，VFS 改不到。
3. **应由 BIN 作者 / 构建工具编码**：
   - 作者在 `patch.json` 里继续写**中文**（真源）；
   - 构建工具（`toBin` + 分配表）把它变成 CP932 占位码；
   - 字体构建用**同一份字典**重新烘（`fonts build`），保证 `cmap[占位码] = cmap[中文]`；
   - 然后由 AAI/ALF 打包（或宿主写影子 / bundle）注册 BIN。
   - 需要的工具/约定：一个**分配表**（§7.5）+ **同一个 `subsSha`**（patch 和字体都从这里派生）+ 一个**发布前检查**：`cmap` 覆盖当前字典全部条目（Bold 也要），且分配码不在基线文本里。
4. **虚拟 APPEND6 的运行时形态**（若插件生成）：插件必须生成**完整 BIN**（含正确 offset），而不是「把 UTF-8 字符串塞进一个模板」；它需要宿主提供「CN → CP932 占位码」的映射（或把分配表作为插件资产），以及 AAI/ALF 的合成。当前 `ctx.appdata` 只有 `stat` ⇒ 要么宿主侧预写影子 / bundle，要么新增宿主能力。**这与字体链无关**：字体只需要在构建期就知道所有占位码。

---

## 已证 / 推测 / 待核

### 已证（有 EA / spec 规则 id / 可直接复跑的读数）

1. 文本路径的 Shift-JIS 语义在 **guest**：`CORE-OPS-RENDER-TEXT-204`（`60-ops-render.md:93-99`）；EA 0x46F3D4（前导字节判定）、0x46F4CD（`(b0<<8)|b1` 打包）；0x2c7 的纯算术判据（`CORE-OPS-TEXT-SUBSTR-2C7`，handler 0x433FD0）。
2. 0x2c5 / 0x2c6 / 0x2c8 是**未成篇** opcode（`data/spec/audit.json` 的 `.gaps[2].ops`）；0x2c6 handler 0x430940 调 `setlocale(0,"japanese")` + `_mbstrlen`（0x430950 / 0x430962 / 0x430974）；0x2c8 handler 0x434260 用 `_mbbtype`。
3. AGE.EXE 的 `MultiByteToWideChar` 只在媒体 / COM 路径（0x481683 / 0x4847F2 / 0x4077EB / 0x49827D）；文本路径没有。⇒ 「一条指令做 SHIFTJIS 转换」如果是 Unicode 转换，则不成立。
4. 唯一的 CP932→Unicode 在 shim：`gdiCp932Char`（`font.cpp:1164`）/ `gdiDecodeCp932`（`:1145`）；GGO 与 extent/TextOut 的非法字节处置不同。
5. 字体链：`LIFT_HOST_FONT_PATH`（CMake:78）→ `resolveHostFontFace`（run_app.cpp:1516-1543）→ `FT_New_Face`（font.cpp:389）；`AddFontMemResourceEx` 只当后备（gdi32_font.cpp:643 / font.cpp:677）。
6. 映射表在构建期烘进 cmap：`remapCmap`（`tools/lib/fonts.mjs:396-409`）/ `buildCnjp`（`:597`）；运行期不读字典；字体无 Shift-JIS cmap。
7. 缺字判据是 `FT_Get_Char_Index != 0`（font.cpp:612/828）；全缺 ⇒ `.notdef` + notdef 计数 + 首次 warn（:858-866）；GGO 不失败、不崩、不换成 `?`。
8. 文本层缺口：`toBin` 用 `　`（0x8140）兜底（`tools/lib/cn-jp.mjs:34/59-73`）；`patch build/apply` 只警告不阻断（`tools/patch.mjs:396-400/887-891`）；`patch verify` 明确「不阻断」（`tools/lib/patch.mjs:196-197`）。
9. 实测：`toBin('龘')='　'`；`龘` 在两个字体里 gid=46042；Amayui CN 的 PUA 无映射；字典 3000 条全单字符 / 唯一 / 无 PUA，且两个字体对 3000 个键 / 值 / 3380 个 patch 字符全部有 glyph。
10. PUA 的引擎分支：EA 0x46E548 / 0x46E556 / 0x46E66B 把 `0xF040–0xF9FC` 切到 `[ebx+39644h..39660h]`；这些 HFONT 由 `sub_459F40` 用 `AGE Extend` / `@AGE Extend` 字面名创建（0x45A2C5 / 0x45A2F7 / 0x45A653 / 0x45A671 / 0x45A69D / 0x45A6BA；0x45A677 `0x708` = 1800 = 180°）。
11. 内存内原型：给 `龘` 分配 `娃`（0x88A1）后，`buildCnjp` 产出的 `cmap[U+5A03] == cmap[U+9F98] == 46042`；`toBin('龘')='娃'`、`toCn('娃')='龘'`。
12. 分配池读数：9,553 个已定义双字节码；当前文本用 3,865；满足「合法 / 非 PUA / Unicode 唯一 / 不在字典 values / 不在文本」的 CJK 候选 1,163（扫描范围见 §5.2，是下界）。

### 推测（合理但未直接观测；都写了证伪条件）

1. **PUA 中文 glyph 在真机上画不出来**：引擎把 PUA 切到 `AGE Extend` 变体 HFONT，而 AGE Extend 没有我们分配的 PUA 字形。**证伪条件**：在真机（或一个不忽略字面名的 GDI 桩）上把 Amayui CN 的 `cmap[U+E7xx]` 指向某个中文字形，观察 PUA 字符是否仍由 AGE Extend 渲染。**未证的部分**：AGE Extend 对每个 PUA 码位的具体覆盖（只知道 E010 有）。
2. **原引擎 + 我们的字体能正确显示 C′ 的占位码**：因为占位码是合法 CP932、走普通文本路径、字体 cmap 指向中文字形。**证伪条件**：原引擎对非 PUA 的 JIS 第二水准 / IBM 扩展码有额外的字体/字符集过滤（目前 `.lst` 里没找到 0xFA40 / 0xED40 之类的特判，但没做真机）。
3. **非 BMP 汉字不可达**：CP932 只解出 BMP 码位；`gdiCp932Char` 只返回 `char16_t`。`𠀀`（U+20000）在字体里 gid=0。**证伪条件**：找到一条 CP932 字节对能解出增补面码位的路径（当前表里没有）。
4. **`dist/views/data` 的 941 个视图覆盖了脚本文本的绝大部分**，但不是「所有 UI 数据 / 配置文本」；分配器的 used 集是**下界**。**证伪条件**：在未扫描的数据里找到分配码位。
5. **`docs/03-emulator/fonts.md` 的落点路径已过期**：文中写 `src/runtime/font.{h,cpp}`、`src/shims/gdi32_font.cpp`，当前树是 `src/host/font.{h,cpp}`、`src/win32-shim/gdi32_font.cpp`（`ls apps/emulator-lift/src` 没有 `runtime/` / `shims/`）。内容仍准确，但按文改代码会改错路径。**证伪条件**：确认 `runtime/` / `shims/` 是别名或生成目录（当前没有）。
6. **`sub_46E3E0` 的 PUA 分支至少覆盖量度/排版**；`sub_46F2D0`（0x204 绘制）只看到 F042/F043 的矩形特判（C 侧 85970 / 85986），没有看到 F040–F9FC 的字体切换。**未证**：绘制路径是否复用排版时选中的 AGE Extend 字体。**证伪条件**：逐字读 `sub_46F2D0` 的字体选择段，确认它是否也 SelectObject 了 0x39644–0x39660。

### 待核（缺证据 + 需要什么）

1. **AGE Extend 对 PUA 全段的覆盖**：需要从 `SYS4INI.BIN` 的 ALF 里取出 `AGE-EXTEND.TTF`，枚举 `U+E000–E757` 的 cmap。决定 PUA 方案在真机上「画 notdef / 画别的符号」的具体形态。
2. **真机对非 PUA 占位码的渲染**：需要一次原引擎 + Amayui CN（或在真实 GDI 上跑同一组字体）的截图/探针；目前只有静态推理。
3. **`sub_46F2D0` 绘制路径的 PUA 字体选择**：逐字读该函数的 SelectObject 段（EA 0x46F2D0 起），确认排版/绘制是否用同一份 AGE Extend HFONT。
4. **分配池的完整 used 集**：除 941 个脚本视图 + exe `db` 字符串外，还应扫 UI 数据（AGF / uimap / 配置）与未来新增文本；需要一个可复跑的扫描工具（当前是临时 node 脚本）。
5. **`subs-cn-jp.json` 的 value 语义是否允许「保留码位」**：目前 `subs-cn-jp.md` 写的是「日文写法」；C′ 需要显式改这句口径（或改用单独的分配账本）。
6. **虚拟 APPEND6 的宿主能力**：`ctx.appdata` 只有 `stat`（`plugin_appdata.h:1-12`）；VFS 没有虚拟文件 API。若插件运行期生成 BIN，需要宿主新能力（预写影子 / bundle / 新 VFS 层）——与字体链正交，但决定 Q8 的最终形态。

---

## 推荐方案 + 最小原型 + 验证点（一页版）

**推荐：C′（构建期分配 + 现有 cmap 重写）。**

**最小原型**

1. 选一个「从未出现在文本里」的汉字：`龘` U+9F98（已实测 941 视图 + patch + exe `db` 都不出现；CP932 编不进；两个字体都有 gid 46042）。
2. 分配一个合法、非 PUA、Unicode 唯一、未用的双字节码：`0x88A1` = `娃` U+5A03（已实测不在文本 / 字典 values）；字典加 `"龘": "娃"`。
3. `pnpm tools fonts build --write`（+ `--bold`）→ 显式再烘 corpus 基准 → `corpus scan --write` → `pnpm tools fonts verify` 绿。
4. `pnpm tools patch` 重建 + `patch verify`；确认「字典缺口」不含 `龘`。
5. 加三条守卫：字体 cmap 覆盖（`cmap[jp]==cmap[cn]!=0`）、`toBin/toCn` 往返、`gdi-font` 的 GGO/extent 自洽 + 非 `.notdef`。

**验证点（必须真能红）**

- 删掉 `"龘":"娃"` 再重建 ⇒ `cmap[U+5A03] != cmap[U+9F98]`（字体守卫红）。
- 空字典 + `龘` ⇒ `toBin('龘') == '　'`（文本层负控红，证明第一故障在文本层）。
- `gdi-font`：`GetGlyphOutlineA(0x88A1)` 的 mask 与 `U+9F98` 的 mask 逐项相同、`notdefs` 不增、`extent == Σ GGO.gmCellIncX`（运行期红）。
- Bold 同样跑一遍。
- 分配码位出现在基线文本里 ⇒ 分配工具的守卫拒绝（分配期红）。

**最后一句**：本题的干净解法不是「让引擎接受 UTF-8」，也不是「运行时给字体打补丁」，而是**把「新汉字」在构建期就变成一个原引擎本就认识的合法 CP932 码位**，让现有的 `字典 + cmap` 机制把它画成简体字形。**A 最贵且违反纪律；B 的 PUA 变体会被 AGE Extend 抢；C 救不了文本层；C′ 最小、可回滚、装上我们的字体后原引擎也能消费。**
