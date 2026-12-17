# fp-width-audit — 47 对 `fistp` 指令宽度独立审计

> 只读审计；只写本文件 `.tmp/redesign-verify/fp-width-audit.md`。未改任何 tracked 文件/设计/归档/样例，未构建/测试/commit，未起子代理。
> 日期：2026-12-17（Asia/Shanghai）。工作树：`/Users/nekosu/Documents/Projects/amayui-re`。
> 目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（PE32 x86；`.lst` 头 Input SHA256 `1937F086…B134`）。
> 输入对表：`.tmp/redesign-verify/fp-rounding/pair-cw.out`（47 个 `PAIR`，EA 取 save/or/set/fistp/restore）。
> 判据：**PE 原始字节**（不是 `.c`、不是 `.lst` 的助记符/操作数文本）。EA → PE 节表 → 文件偏移后按 x87 编码解码。

## 0. 结论（先看）

1. **47 对指令宽度：39 qword（int64）+ 8 dword（int32）**。原报告 `41 int32 + 6 int64` 错，**33 个站点**应把 `dword` 改成 `qword`。
2. **16 个 `+0.5` 站点：14 qword + 2 dword**。原报告 `12 int32 + 4 int64` 错，**10 个站点**应把 `dword` 改成 `qword`。
3. 3 个非成对 `fistp`：**全部 dword**。2 个 collapsed：`__ftol2` `0x4E8305` **qword**、`__set_statfp` `0x505CF5` **dword**。
4. 全部 `fistp`：**52 = 展开 50（39 qword + 11 dword）+ collapsed 2（1 qword + 1 dword）= 40 qword + 12 dword**。总量对账 **`fistp(50+2)` 正确**；原报告“50/52”的总量算术正确，只有宽度拆分错。
5. 原报告 6 个 qword 的来源可复现：`.lst` 只有 **6 条** `fistp` 行带 `qword ptr` 限定符，恰好是原报告列出的 6 个函数；原 `pair_reconstruct.py:42` 用 `'qword' in fop`（读 `.lst` 操作数文本）判定宽度，所以得到 6。其余 33 个 qword 的 `.lst` 行**不打印** `qword ptr`，但字节都是 `DF /7`。
6. 原报告用“`.c` 写 `(__int64)`、但机器是 dword”作为实例的说法不成立：本审计核到的那些例子实际是 qword 站点，`.c` 的 `(__int64)` 与机器一致；原报告把机器读成了 dword。**“不能仅凭 `.c` 判宽度”这一方法论仍成立**；本审计仍不以 `.c` 为判据，只用 PE 字节。
7. **consumer 宽度与 instruction 宽度不同**：39 个 qword 站点的紧接 consumer 全是 **32 位**读（`mov r32,[slot]`），8 个 dword 站点的 consumer 全是 **8 位**读（`mov r8,byte [slot]`）。不能用 consumer 宽度反推 `fistp` 宽度。

## 1. 判据与根因

### 1.1 x87 编码（本二进制实际用到的两种）

| 机器字节判据 | 指令 | target 宽度 |
|---|---|---|
| `DF /7`（ModRM 的 reg=7） | `FISTP m64int` | **qword（int64）** |
| `DB /3`（ModRM 的 reg=3） | `FISTP m32int` | **dword（int32）** |

注意：dword 站点的实际字节形如 `DB 5D F0` / `DB 5D C8`，ModRM `5D` 的 reg 字段是 **3**，即 `DB /3`；`DB /7` 按 x87 编码是 `FSTP m80fp`（tbyte），不是 `FISTP`。本审计所有 dword 站点均实测为 `DB /3`（没有把 `DB /7` 当作 dword）。

补充：
- 本二进制 50 条展开 `fistp` 中，除 `DF /7`、`DB /3` 外没有别的宽度编码；没有 `DF /3`（word）、没有 `DB /7`。
- `fistp` 的 instruction 宽度与目标内存槽写入宽度一致（qword 写 8 字节；dword 写 4 字节）；但**后续来读该槽的 consumer 可以更窄**（见 §2）。
- `.lst` 的 `fistp [ebp+var_8]` 这类行经常不带 `qword ptr`；`qword ptr` 是否打印是 IDA 的类型显示，不是编码事实。**只凭 `.lst` 文本会漏掉 33 个 qword。**

### 1.2 根因（可复现）

```
# 展开 .lst 里的 fistp 行：50 条；带 qword ptr 的只有 6 条；带 dword 的 0 条
grep -c "fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst            # 50
grep -E "^[^:]+:[0-9A-Fa-f]{8} fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | grep -c "qword"                                                            # 6
grep -E "^[^:]+:[0-9A-Fa-f]{8} fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | grep -c "dword"                                                            # 0
```

这 6 条正是原报告列为 qword 的地址：`0x4046B5`、`0x462370`、`0x4636BE`、`0x466349`、`0x4677A4`、`0x4B5A80`（函数 `sub_404610`/`sub_462040`/`sub_4634B0`/`sub_466000`/`sub_4675A0`/`sub_4B5A30`）。

原脚本 `.tmp/redesign-verify/fp-persistent/pair_reconstruct.py:40-43`：

```python
# width from fistp operand
fop = ...
width = 'qword' if 'qword' in fop else ('dword' if 'qword' not in fop else '?')
```

即 `width` 来自 `.lst` 的操作数字符串，而不是 PE 字节；因此 `Counter({'dword': 41, 'qword': 6})` 正是“50 条 fistp 文本 − 6 条文本 qword”的产物。`.tmp/redesign-verify/fp-persistent/pair-classification.tsv` 的 `width` 列同源（`pair_class.py` 内写死）。本审计未改这些 `.tmp` 产物，只在此标明它们已过期。

### 1.3 完整性与独立核对

- `.lst` 的 50 条 `fistp` 行 = 47 对（`pair-cw.out`，47 个唯一 EA）+ 3 非成对（`0x4E6B3E/0x4E6B94/0x4E6BEB`，`sub_4E6B20/70/BD0`）。
- collapsed 侧 2 条（来自 `collapsed-dis.tsv`）：`0x4E8305`（`__ftol2`）、`0x505CF5`（`__set_statfp`）。
- `instruction-census` 的 `fistp(50+2)` 与上述总数一致；`50` = 47+3，`52` = 50+2。

## 2. 逐对表（47 对，按 `pair-cw.out` 顺序）

- `instruction width` 由 PE 字节的 opcode + ModRM.reg 判定。
- `consumer` 是 `fistp` 之后、restore `fldcw` 之前的第一条读该目标槽的指令（括号内为其读取宽度）。
- `+0.5` 列：`1` = 该站点属于原报告/现有 `pair-classification.tsv` 识别的 16 个源码级 `+0.5` 站点；`0` = plain。该列是**源码层推断**，不是宽度判据；本审计逐个核对到其 `fldcw` 之前确有 `fadd/faddp`（见 §3）。

| 函数 | `fistp` EA | 机器字节 | instruction width | guest consumer（读取宽度） | `+0.5` |
|---|---|---|---|---|---:|
| `sub_404610` | `0x004046b5` | `DF 7D F0` | **qword** | `mov eax, [ebp+var_10]`（32） | 0 |
| `sub_4081B0` | `0x00408209` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_44A630` | `0x0044a6de` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_462040` | `0x00462370` | `DF BD 3C FF FF FF` | **qword** | `mov eax, [ebp+var_C4]`（32） | 1 |
| `sub_4634B0` | `0x004636be` | `DF BD F4 FA FF FF` | **qword** | `mov ecx, [ebp+var_50C]`（32） | 1 |
| `sub_466000` | `0x00466349` | `DF BD 38 FF FF FF` | **qword** | `mov eax, [ebp+var_C8]`（32） | 1 |
| `sub_4675A0` | `0x004677a4` | `DF BD DC FA FF FF` | **qword** | `mov ecx, [ebp+var_524]`（32） | 1 |
| `sub_46F2D0` | `0x0046f725` | `DF 7D A4` | **qword** | `mov esi, dword ptr [ebp+var_5C]`（32） | 1 |
| `sub_471180` | `0x004713f8` | `DB 5D C8` | **dword** | `mov dl, byte ptr [ebp+Source]`（8） | 0 |
| `sub_471180` | `0x00471457` | `DB 5D C8` | **dword** | `mov dl, byte ptr [ebp+Source]`（8） | 1 |
| `sub_471180` | `0x004719a3` | `DF 7D B0` | **qword** | `mov esi, dword ptr [ebp+var_50]`（32） | 1 |
| `sub_4734F0` | `0x00473829` | `DB 5D 84` | **dword** | `mov cl, byte ptr [ebp+var_7C]`（8） | 0 |
| `sub_4734F0` | `0x00473894` | `DB 5D 84` | **dword** | `mov al, byte ptr [ebp+var_7C]`（8） | 1 |
| `sub_488070` | `0x004881cf` | `DB 5D F0` | **dword** | `mov al, byte ptr [ebp+var_10]`（8） | 0 |
| `sub_488070` | `0x004881ec` | `DB 5D F0` | **dword** | `mov al, byte ptr [ebp+var_10]`（8） | 0 |
| `sub_488070` | `0x004882f6` | `DB 5D EC` | **dword** | `mov al, byte ptr [ebp+var_14]`（8） | 0 |
| `sub_488070` | `0x00488313` | `DB 5D EC` | **dword** | `mov al, byte ptr [ebp+var_14]`（8） | 0 |
| `sub_499DF0` | `0x00499e41` | `DF 7D F4` | **qword** | `mov edi, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499e82` | `DF 7D F4` | **qword** | `mov esi, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499ec7` | `DF 7D F4` | **qword** | `mov edx, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499f0a` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499f6f` | `DF 7D F4` | **qword** | `mov edi, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499fb5` | `DF 7D F4` | **qword** | `mov edx, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x00499ff7` | `DF 7D F4` | **qword** | `mov ecx, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_499DF0` | `0x0049a045` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 1 |
| `sub_4B06D0` | `0x004b3f2c` | `DF BD 24 FF FF FF` | **qword** | `mov ecx, dword ptr [ebp+var_DC]`（32） | 0 |
| `sub_4B5A30` | `0x004b5a80` | `DF 7D F8` | **qword** | `mov eax, [ebp+var_8]`（32）；随后 `mov [esi+246Ch], eax`（32） | 0 |
| `sub_4C1EA0` | `0x004c2087` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c20af` | `DF 7D F4` | **qword** | `mov ecx, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c20d3` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c20f4` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c2114` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c2134` | `DF 7D F4` | **qword** | `mov eax, dword ptr [ebp+var_C]`（32） | 0 |
| `sub_4C1EA0` | `0x004c21a0` | `DF 7D EC` | **qword** | `mov eax, dword ptr [ebp+var_14]`（32） | 0 |
| `sub_4C1EA0` | `0x004c21e4` | `DF 7D EC` | **qword** | `mov edi, dword ptr [ebp+var_14]`（32） | 0 |
| `sub_4C1EA0` | `0x004c220d` | `DF 7D EC` | **qword** | `mov eax, dword ptr [ebp+var_14]`（32） | 0 |
| `sub_4C1EA0` | `0x004c2235` | `DF 7D EC` | **qword** | `mov eax, dword ptr [ebp+var_14]`（32） | 0 |
| `sub_4C3290` | `0x004c3495` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c34bd` | `DF 7D F8` | **qword** | `mov ecx, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c34e1` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c3502` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c3522` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c3542` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c35ae` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c35f2` | `DF 7D F8` | **qword** | `mov edi, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c361b` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |
| `sub_4C3290` | `0x004c3643` | `DF 7D F8` | **qword** | `mov eax, dword ptr [ebp+var_8]`（32） | 0 |

**逐函数汇总**

| 函数 | 对数 | dword | qword | `+0.5` 站点 |
|---|---:|---:|---:|---:|
| `sub_404610` | 1 | 0 | 1 | 0 |
| `sub_4081B0` | 1 | 0 | 1 | 0 |
| `sub_44A630` | 1 | 0 | 1 | 0 |
| `sub_462040` | 1 | 0 | 1 | 1 |
| `sub_4634B0` | 1 | 0 | 1 | 1 |
| `sub_466000` | 1 | 0 | 1 | 1 |
| `sub_4675A0` | 1 | 0 | 1 | 1 |
| `sub_46F2D0` | 1 | 0 | 1 | 1 |
| `sub_471180` | 3 | 2 | 1 | 2 |
| `sub_4734F0` | 2 | 2 | 0 | 1 |
| `sub_488070` | 4 | 4 | 0 | 0 |
| `sub_499DF0` | 8 | 0 | 8 | 8 |
| `sub_4B06D0` | 1 | 0 | 1 | 0 |
| `sub_4B5A30` | 1 | 0 | 1 | 0 |
| `sub_4C1EA0` | 10 | 0 | 10 | 0 |
| `sub_4C3290` | 10 | 0 | 10 | 0 |
| **合计** | **47** | **8** | **39** | **16** |

## 3. 16 个 `+0.5` 站点（源码层推断）的宽度分类

判据说明：这 16 个站点是源码层 `[推断]`（`.c` + 汇编对照）；本审计只复核“`fldcw` 之前确有 `fadd/faddp`”，**宽度仍只按 PE 字节**。`dbl_51D7F8` 的 PE 字节为 `00 00 00 00 00 00 E0 3F`，即 **0.5**；`sub_499DF0` 在 `0x499E08` 用 `fld dbl_51D7F8` 把 0.5 压入 x87 栈，随后 `fadd st,st(n)` / `faddp st(1),st`。

| 函数 | `fistp` EA | instruction width | `fldcw` 之前的加法证据 |
|---|---|---|---|
| `sub_462040` | `0x00462370` | **qword** | `fadd dbl_51D7F8` |
| `sub_4634B0` | `0x004636be` | **qword** | `fadd dbl_51D7F8` |
| `sub_466000` | `0x00466349` | **qword** | `fadd dbl_51D7F8` |
| `sub_4675A0` | `0x004677a4` | **qword** | `fadd dbl_51D7F8` |
| `sub_46F2D0` | `0x0046f725` | **qword** | `fadd dbl_51D7F8` |
| `sub_471180` | `0x00471457` | **dword** | `fadd dbl_51D7F8` |
| `sub_471180` | `0x004719a3` | **qword** | `fadd dbl_51D7F8` |
| `sub_499DF0` | `0x00499e41` | **qword** | `fadd st, st(2)`（0.5 在 x87 栈上） |
| `sub_499DF0` | `0x00499e82` | **qword** | `fadd st, st(3)` |
| `sub_499DF0` | `0x00499ec7` | **qword** | `fadd st, st(3)` |
| `sub_499DF0` | `0x00499f0a` | **qword** | `fadd st, st(4)` |
| `sub_499DF0` | `0x00499f6f` | **qword** | `fadd st, st(3)` |
| `sub_499DF0` | `0x00499fb5` | **qword** | `fadd st, st(3)` |
| `sub_499DF0` | `0x00499ff7` | **qword** | `fadd st, st(2)` |
| `sub_499DF0` | `0x0049a045` | **qword** | `faddp st(1), st` |
| `sub_4734F0` | `0x00473894` | **dword** | `fadd dbl_51D7F8` |

**汇总**：`+0.5` 站点 **14 qword + 2 dword**（不是 4 qword + 12 dword）。
- qword：`sub_462040`、`sub_4634B0`、`sub_466000`、`sub_4675A0`、`sub_46F2D0`、`sub_471180:0x4719A3`、`sub_499DF0` ×8。
- dword：`sub_471180:0x471457`、`sub_4734F0:0x473894`。
- 变化（dword→qword）的 10 个站点：`sub_46F2D0:0x46F725`、`sub_471180:0x4719A3`、`sub_499DF0` ×8。

补充：`+0.5` 仍然是在 `fldcw` **之前**做加法、窗口内只有 `fistp` 使用 RC=向零；**这一点不因宽度变化而改变**。31 个 plain 站点 = **25 qword + 6 dword**（39−14、8−2）。

## 4. 汇总与对账

### 4.1 全量 `fistp`

| 项目 | 实际宽度 | 备注 |
|---|---|---|
| 47 对 | **39 qword + 8 dword** | 47 个 EA 全在 `.text`；47/47 restore 槽 = save 槽（沿用 `pair-cw.out`，未改） |
| 3 个非成对 | **3 dword** | `0x4E6B3E`/`0x4E6B94`/`0x4E6BEB`，字节 `DB 5D 08` |
| 2 个 collapsed | **1 qword + 1 dword** | `0x4E8305` `DF 7C 24 10`（`__ftol2`）qword；`0x505CF5` `DB 5D 08`（`__set_statfp`）dword |
| **合计** | **40 qword + 12 dword = 52** | 展开 50 = 39 qword + 11 dword；collapsed 2 = 1 qword + 1 dword |

### 4.2 与旧读数逐项对账

| 项目 | 旧报告 | 实际 | 精确差异 |
|---|---|---|---|
| 47 对 | `41 int32（dword）+ 6 int64（qword）` | **`8 int32（dword）+ 39 int64（qword）`** | **33 个站点由 dword 改为 qword**：旧 dword 41 = 实际 dword 8 + 33；旧 qword 6 = 实际 qword 39 − 33 |
| 16 个 `+0.5` 站点 | `12 int32 + 4 int64`（4 qword + 12 dword） | **`2 int32 + 14 int64`（14 qword + 2 dword）** | **10 个站点由 dword 改为 qword**：旧 dword 12 = 实际 dword 2 + 10；旧 qword 4 = 实际 qword 14 − 10 |
| 3 非成对 | dword | dword | 无差异 |
| 2 collapsed | 1 qword + 1 dword | 1 qword + 1 dword | 无差异 |
| `fistp` 总计 | 展开 50 + collapsed 2 = 52 | 展开 50 + collapsed 2 = 52 | **总量无差异**；`instruction-census` 的 `fistp(50+2)` 对账成立。旧报告“原写 50 为算术笔误、应为 52”的更正仍成立 |

### 4.3 33 个需由 dword 改为 qword 的站点

| 函数 | 站点 |
|---|---|
| `sub_4081B0` | `0x408209` |
| `sub_44A630` | `0x44A6DE` |
| `sub_46F2D0` | `0x46F725` |
| `sub_471180` | `0x4719A3` |
| `sub_499DF0` | `0x499E41`、`0x499E82`、`0x499EC7`、`0x499F0A`、`0x499F6F`、`0x499FB5`、`0x499FF7`、`0x49A045` |
| `sub_4B06D0` | `0x4B3F2C` |
| `sub_4C1EA0` | `0x4C2087`、`0x4C20AF`、`0x4C20D3`、`0x4C20F4`、`0x4C2114`、`0x4C2134`、`0x4C21A0`、`0x4C21E4`、`0x4C220D`、`0x4C2235` |
| `sub_4C3290` | `0x4C3495`、`0x4C34BD`、`0x4C34E1`、`0x4C3502`、`0x4C3522`、`0x4C3542`、`0x4C35AE`、`0x4C35F2`、`0x4C361B`、`0x4C3643` |

保持 dword 的 8 个：`sub_471180` 的 `0x4713F8`/`0x471457`、`sub_4734F0` 的 `0x473829`/`0x473894`、`sub_488070` 的 4 个（`0x4881CF`/`0x4881EC`/`0x4882F6`/`0x488313`）。

## 5. 文档修正建议（旧 → 新）

> 行号按当前工作树；改完后行号可能移动。

### 5.1 `docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 13（摘要表 #1） | `41 个 dword（int32）、6 个 qword（int64）` | `39 个 qword（int64）、8 个 dword（int32）` |
| 13（同段） | `16 个站点（12 个 int32 + 4 个 int64）` | `16 个站点（14 个 int64 + 2 个 int32）` |
| 13（证据列） | `width Counter({'dword': 41, 'qword': 6})` | `width Counter({'qword': 39, 'dword': 8})` |
| 34（§1.1.1 代码块） | `total width Counter({'dword': 41, 'qword': 6})` | `total width Counter({'qword': 39, 'dword': 8})` |
| 49（§1.1.2 说明） | “本二进制里很多 dword 站点 `.c` 仍显示 `(__int64)`（如 `sub_4081B0`、`sub_499DF0`、`sub_4C1EA0`），但机器码明确是 `fistp dword`；以机器宽度为准。” | 这些例子实际是 **qword** 站点，`.c` 的 `(__int64)` 与机器一致。建议改为：“`.c` 的 `(__int64)` 与机器 qword 在相关站点一致，但宽度判定仍以 PE 字节为准；`.lst` 的 `qword ptr` 限定符只在 6 行出现，不能用来计数（本二进制实际 39 qword + 8 dword）。” |
| 53–68（§1.1.2 表“目标”列） | 见下 | 见下 |
| 71（统计） | `41× int32（dword）+ 6× int64（qword）` | `8× int32（dword）+ 39× int64（qword）` |
| 72（统计） | `16 个 +0.5 站点（4 个 qword + 12 个 dword）` | `16 个 +0.5 站点（14 个 qword + 2 个 dword）` |
| 437（§6 复现命令注释） | `# total width Counter({'dword': 41, 'qword': 6})` | `# total width Counter({'qword': 39, 'dword': 8})` |
| 447（§6 注释） | `# 分类表（基于 .c + 机器宽度；生成脚本）` | `# 分类表（基于 .c + PE 字节宽度；生成脚本）`，并同步 `pair_class.py` |
| 450（§6 复现命令注释） | `# 47 数据行；width qword 6 / dword 41；half 16 / plain 31` | `# 47 数据行；width qword 39 / dword 8；half 16 / plain 31` |
| 557（底部一句话） | `int32 41 个、int64 6 个` | `int32 8 个、int64 39 个` |

**§1.1.2 表逐行（只列需要改的行；未列行保持）**

| 行 | 函数 | 旧“目标” | 新“目标” |
|---:|---|---|---|
| 54 | `sub_4081B0` | int32；`机器是 fistp dword` | **int64**；机器是 `fistp qword`（字节 `DF 7D F8`，consumer 读低 32） |
| 55 | `sub_44A630` | int32；`机器 dword` | **int64**；机器是 `fistp qword`（`DF 7D F4`） |
| 60 | `sub_46F2D0` | int32；`机器 dword` | **int64**；机器是 `fistp qword`（`DF 7D A4`） |
| 61 | `sub_471180` | int32 | **int32 ×2 + int64 ×1**（`0x4713F8`/`0x471457` dword；`0x4719A3` qword） |
| 64 | `sub_499DF0` | int32；`机器全部 dword` | **int64 ×8**；`机器全部 qword（DF /7）` |
| 65 | `sub_4B06D0` | int32；`机器 dword` | **int64**；机器是 `fistp qword`（`DF BD 24 FF FF FF`） |
| 67 | `sub_4C1EA0` | int32；`机器 dword` | **int64 ×10**；`机器 qword（DF /7）` |
| 68 | `sub_4C3290` | int32 | **int64 ×10** |

保持正确的行/内容：第 53 行 `sub_404610`（int64）、56–59（int64）、62 `sub_4734F0`（int32）、63 `sub_488070`（int32）、66 `sub_4B5A30`（int64）；95 行“三个非成对均为 dword”、102 行 `__ftol2 fistp qword`、106 行“总计 52”均无需改。第 13 行“43 个非整数型站点”“4 个 `sub_488070`”等结论也不变。

- **§1.1.3（第 75–89 行）不需要改宽度**：没有宽度计数；plain 与 `+0.5` 的 nearest/trunc 对比例子、`sub_488070` 4 个正常范围同值都不变（“plain int32/64”仍是存在两类；整体 39 qword / 8 dword，其中 plain 为 25 qword + 6 dword）。
- **§1.1.4（第 91–106 行）不需要改**：3 个非成对仍是 dword（`DB /3`）；`__ftol2` 仍是 qword（`DF /7`）；`__set_statfp` 仍是 dword；总计 52 不变。

### 5.2 `docs/05-redesign/2026-12-17-lift-module-design/09-fp.md`

| 行 | 旧 | 新 |
|---:|---|---|
| 16（摘要 2） | `16 函数 / 41×int32 + 6×int64` | `16 函数 / 8×int32 + 39×int64` |
| 63（§1.3 事实表） | `41×int32 + 6×int64` | `8×int32 + 39×int64` |
| 63（同格） | `16 个 +0.5 站在 fldcw 之前（4 个 int64 + 12 个 int32）` | `16 个 +0.5 站在 fldcw 之前（14 个 int64 + 2 个 int32）` |
| 167（§2.3 末） | “机器宽度即目标宽度（`.c` 的 `(__int64)` 对 41 个 dword 站点不可信，…）” | 改为：“机器宽度即目标宽度（本二进制 39 qword + 8 dword；在核查的 qword 站点 `.c` 的 `(__int64)` 与机器一致。不要用 `.lst` 的 `qword ptr` 限定符计数——只有 6 行有——也不要用 consumer 的 32/8 位读取判宽度；以 PE 字节 `DF /7`=qword、`DB /3`=dword 为准）” |
| 176 | `sub_4081B0` / `int32` | **int64** |
| 177 | `sub_44A630` / `int32` | **int64** |
| 182 | `sub_46F2D0` / `int32` | **int64** |
| 183 | `sub_471180` / `int32` | **int32 ×2 + int64 ×1** |
| 186 | `sub_499DF0` / `int32` | **int64 ×8** |
| 187 | `sub_4B06D0` / `int32` | **int64** |
| 189 | `sub_4C1EA0` / `int32` | **int64 ×10** |
| 190 | `sub_4C3290` / `int32` | **int64 ×10** |
| 191（合计） | `41 int32 + 6 int64` | `8 int32 + 39 int64` |
| 191（合计） | `16（12 int32 + 4 int64）` | `16（2 int32 + 14 int64）` |
| 285（对账） | `41+6` | `8+39` |
| 1038（§8.5 完成判据 #2） | `47 窗口（16 函数/41 int32+6 int64）` | `47 窗口（16 函数/8 int32+39 int64）` |
| 1048（底部“一句话给父级”） | `窗口内唯一 fistp、41 int32+6 int64` | `窗口内唯一 fistp、8 int32+39 int64` |

保持：第 175、178–181、184、185、188 行（其余函数宽度不变）；第 140 行 `CastTruncI32`/`CastTruncI64` 的机器形态规则（`fistp dword`/`fistp qword`）本身不变；第 159 行“恰好 1 条 `fistp`，目标宽度 dword 或 qword”不变；第 169 行 `+0.5` 在窗口前不变。按当前文档编号，§1.1（L37–42）、§1.2（L44–57）、§4.3（L727–741）没有宽度计数；§1.3 事实表才是 L63 那条。其余出现 `int32`/`int64` 的地方是 ABI/helper/UB 合同（如 `fp_to_i32_trunc`/`fp_to_i64_trunc`），不涉及 47 对计数。

### 5.3 `docs/05-redesign/2026-12-17-lift-verification/decisions.md`

- **D9（第 19 行）不需要改**：它只说“47 个 `fldcw`/`fistp` 序列按标准 C++ 强制转换样板核实（无持久 CW 状态）”，没有写 int32/int64 宽度拆分，也没有因此改变结论。
- **事实行第 40 行需要改**：`41×int32 + 6×int64` → **`8×int32 + 39×int64`**（“均向零”“不是持久 fenv”不变）。
- 第 45 行“47 pair + 3 个 nearest + `__ftol2*`”不变。

### 5.4 相邻同源错误：`docs/05-redesign/2026-12-17-lift-verification/fp-rounding.md`

虽然本次只要求上述三份，但同一错误还出现在：
- 第 88 行：`fistp 宽度：qword 6 … 其余 41 个为 dword` → **qword 39 / dword 8**（且 6 个函数名单只应作为“带 `qword ptr` 文本的 6 条”说明）。
- 第 159 行：`fistp qword：展开 6（47 对中 6 对）` → **展开 39（47 对中 39 对）**；`collapsed 1`（`__ftol2`）正确。
- 第 331 行复现命令注释：`expanded fistp qword 6 / collapsed 1` → **`expanded fistp qword 39 / collapsed 1`**。
- 第 35、46 行转述的 OBS/ADR“`fistp qword` 6 站”同样与 PE 字节不符，应标注为已更正/降级并指向本审计；否则引用链会把错误继续传播。
- `.tmp/redesign-verify/fp-persistent/pair-classification.tsv` 的 `width` 列、`.tmp/redesign-verify/fp-persistent/pair-reconstruct.out` 的 `Counter` 以及 `pair_reconstruct.py` 的文本判宽逻辑都需重生成（本次未改 `.tmp` 产物）。

### 5.5 其他同源提及（只登记；本审计没有改这些文件）

- `docs/05-redesign/2026-12-17-lift-module-design/11-crt-stl-runtime.md:138`：`47 对 cast 样板在 16 个业务函数（41×int32 + 6×int64）` → **`8×int32 + 39×int64`**。
- `docs/05-redesign/2026-12-17-lift-verification/cross-review.md:248`：转述 OBS 的“fild qword 0 / fistp qword 6”，应按 PE 字节更正为“fild qword 0 / **fistp qword 39**（展开；collapsed 另有 1 个）”。
- `docs/05-redesign/2026-12-17-lift-plan-audit/review-r3-instructions.md:156`：`fistp: qword 6 · 其他 44`（展开 50）→ 按字节应为 **qword 39 · dword 11**；该行同样来自 `.lst` 文本限定符。
- `data/requirements/01M7CHE9T4NKHGKY2TQGVX6WK3.md:36` 与 `docs/03-emulator/observations.md:908`：OBS/ADR 的“`fild qword` 0 站、`fistp qword` 6 站”与 PE 字节不符（展开 `fistp qword` **39**）。这是已登记知识/需求正文，建议按知识准入/追加更正流程处理，不要在本审计中静默改写历史。

## 6. 语义影响

### 6.1 对 `CastTruncI32` / `CastTruncI64` 与 `fp_to_i32/i64_trunc`

- **33 个站点必须从 `CastTruncI32` 改成 `CastTruncI64`**；全量 **39 个 qword 站点用 `fp_to_i64_trunc`**（含原报告的 6 个 qword），仅 `sub_471180` 两个、`sub_4734F0` 两个、`sub_488070` 四个共 **8 站用 `fp_to_i32_trunc`**。
- 影响不只在“写多 4 字节”：x86 `fistp qword` 对数值的**可表示范围是 int64**；如果错误地用 int32 版，输入在 `[2^31, 2^63)` 或负端超出 int32 时，结果/不定值策略会完全不同。`FpUbPolicy` 的越界/NaN 常量也必须按 8 字节（`0x8000000000000000`）与 4 字节（`0x80000000`）区分。
- 内存目标必须按 instruction 宽度写：qword 写 8 字节，dword 写 4 字节。虽然本表 39 个 qword 站点的紧接 consumer 都只读低 32 位，但栈槽/内存别名/后续重用仍属于机器可见状态；不能用“consumer 只看低 32”推出“只写 4 字节”。
- 这些 consumer 的 8 位（`sub_471180`/`sub_4734F0`/`sub_488070`）或 32 位读取是**消费宽度**，不是转换目标宽度；report 中原来的 `int32` 很可能是被消费宽度/源码外观带偏。

### 6.2 对 16 个 `+0.5` 站点

- **“源码先加 0.5”这一层推断不变**：16 个站点在 `fldcw` 之前都有 `fadd/faddp`（`dbl_51D7F8 = 0.5`，或 `sub_499DF0` 在 `0x499E08` 压入的 0.5）；`+0.5` 仍不在截断窗口内。
- 但其中 **14 个是 qword 转换、2 个是 dword 转换**；因此 `+0.5` 后截断的 helper 选择多数应为 `fp_to_i64_trunc`。这不改变“`+0.5` 不得并入窗口”的结论，只改变 10 个站点的宽度/范围语义。
- `p=0.2` 的颜色例子（51 vs 52）仍成立；`sub_499DF0` 虽然按 C++ 是颜色/字节语义，机器指令是 qword，其低 32 位被读取后继续打包。

### 6.3 对 M1 / M2、数学入口与 `__ftol2*`/`__set_statpf`

- **M1/M2 的决策与工作量不变**：M1 仍把 47 窗口、3 nearest、`__ftol2*` 识别并替换为 helper；只是 manifest/对账计数、`CastTruncI64` 的站点数、helper 调用分布要改。M2 仍保留 guest x87/SSE 数学代码与 per-thread CW/MXCSR。`x87→double`、启动 PC=53、无业务持久 CW/MXCSR、数学入口替换策略、`IsProcessorFeaturePresent(10)` 取值均不受此宽度修正影响。
- **`__ftol2*` 不受影响**：`__ftol2` 的 `fistp qword` `0x4E8305` 本来就是 qword（`DF /7`）；`__ftol2_sse` 的 `cvttsd2si` 不是 `fistp`；`__ftol2_sse_excpt` 的 `fnstcw` 仍只是掩码检查。
- **`__set_statpf` 不受影响**：`0x505CF5` 是 dword（`DB /3`），与报告一致。
- **3 个非成对 `fistp` 不受影响**：`0x4E6B3E/0x4E6B94/0x4E6BEB` 都是 dword（`DB /3`），依赖默认 nearest 的结论不变。
- **总量/指令规模不受影响**：`fistp` 仍为 52（展开 50 + collapsed 2）；`instruction-census` 的 `fistp(50+2)` 无需改；`fldcw` 94、`fnstcw` 48、`FISTP` 窗口形态等计数不变。

### 6.4 哪些结论不变

- 47 对仍全部是标准 C++ 浮点→整数截断样板，全部**向零**、全部**有符号**；47/47 restore 槽 = save 槽；每个窗口恰好 1 条 `fistp`，无其它 x87/SSE/MMX/call/branch；窗口内整数指令不影响结论。
- 16 个 `+0.5` 仍在 `fldcw` **之前**按默认 nearest/PC=53 求值；31 个 plain；43 个非整数型站点按 nearest 会偏；`sub_488070` 4 个 `modf` 整数部分在正常有限值下同值。
- 3 个非成对 `fistp` 必须保留 nearest；`__ftol2` 内部 qword 初次取整不能孤立当普通 cast；`__set_statfp` 的 dword 是 fenv 状态模拟，不是 cast。
- 启动 PC=53、业务无持久 CW/MXCSR、无业务 fenv API、数学入口替换、8 字节/10 字节对象统计、`__except1/2`/`__XcptFilter` 归属等结论全部不变。

## 7. 复核命令与证据

### 7.1 直接取字节（工具路径，独立 PE 解析）

```bash
# 本审计举例：qword 站点（DF /7）、dword 站点（DB /3）、collapsed、非成对
node tools/disasm.mjs --at --ea 0x408209 --bytes 4   # 00408209  DF 7D F8 8B
node tools/disasm.mjs --at --ea 0x4713f8 --bytes 4   # 004713f8  DB 5D C8 8A
node tools/disasm.mjs --at --ea 0x4E8305 --bytes 4   # 004e8305  DF 7C 24 10  (__ftol2 qword)
node tools/disasm.mjs --at --ea 0x505cf5 --bytes 4   # 00505cf5  DB 5D 08 9B  (__set_statpf dword)
node tools/disasm.mjs --at --ea 0x4E6B3E --bytes 4   # 004e6b3e  DB 5D 08 8B  (unpaired dword)
```

### 7.2 `.lst` 文本限定符的复现（证明 6 的来源）

```bash
grep -c "fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst        # 50
grep -E "^[^:]+:[0-9A-Fa-f]{8} fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst \
  | grep -c "qword"                                                        # 6
# 这 6 条：0x4046B5, 0x462370, 0x4636BE, 0x466349, 0x4677A4, 0x4B5A80
```

### 7.3 独立 PE 解码（本次使用的只读脚本逻辑；写成 inline，未落盘）

```python
# 只读：PE 头 -> 节表 -> EA 映射到文件偏移 -> 取 fistp 字节并解码
import re, struct, collections
b = open('corpus/assets/age/AGE.EXE__dumped.sectfix.EXE', 'rb').read()
e = struct.unpack_from('<I', b, 0x3c)[0]
assert b[e:e+4] == b'PE\0\0'
n, opt = struct.unpack_from('<H', b, e+6)[0], struct.unpack_from('<H', b, e+20)[0]
img = struct.unpack_from('<I', b, e+24+28)[0]
secs = []
off = e + 24 + opt
for _ in range(n):
    vs, va, rs, ro = struct.unpack_from('<IIII', b, off+8)
    secs.append((va, vs, ro, rs)); off += 40
def bytes_at(ea, nb=8):
    rva = ea - img
    for va, vs, ro, rs in secs:
        if va <= rva < va + vs:
            if rva - va >= rs: raise ValueError('virtual tail')
            o = ro + rva - va
            return b[o:o+nb]
    raise ValueError('unmapped')
def width(ea):
    d = bytes_at(ea)
    op, modrm = d[0], d[1]; reg = (modrm >> 3) & 7
    if op == 0xDF and reg == 7: return 'qword'   # FISTP m64int
    if op == 0xDB and reg == 3: return 'dword'   # FISTP m32int
    raise ValueError(f'not a fistp: {op:02x} /{reg}')
pairs = []
for ln in open('.tmp/redesign-verify/fp-rounding/pair-cw.out'):
    m = re.match(r'^PAIR fn=(\S+).*?fistp=(0x[0-9a-fA-F]+)', ln)
    if m: pairs.append((m.group(1), int(m.group(2), 16)))
assert len(pairs) == 47 and len({ea for _, ea in pairs}) == 47
print(collections.Counter(width(ea) for _, ea in pairs))
# Counter({'qword': 39, 'dword': 8})
```

同一脚本对另外 5 个站点（3 非成对 + 2 collapsed）解码结果：`dword, dword, dword, qword, dword`（顺序 `0x4E6B3E, 0x4E6B94, 0x4E6BEB, 0x4E8305, 0x505CF5`）。

### 7.4 collapsed / 非成对证据

```text
0x4E6B3E  db 5d 08       dword   unpaired
0x4E6B94  db 5d 08       dword   unpaired
0x4E6BEB  db 5d 08       dword   unpaired
0x4E8305  df 7c 24 10    qword   collapsed __ftol2
0x505CF5  db 5d 08       dword   collapsed __set_statpf
```

### 7.5 本审计未改动

- 未改 `pair-cw.out`、`pair-classification.tsv`、`pair-reconstruct.out`、`fp-rounding.md`、`fp-persistent.md`、`09-fp.md`、`decisions.md` 或任何 tracked 文件；只写本报告。
- 审计期间 `git status --porcelain` 已可见其他并行工作对 `02/03/10/11/12/RESOLUTIONS` 等 tracked 文件的修改；本审计没有触碰这些文件（本会话只读语料/设计并写本报告）。
- 未构建、未跑测试/ctest、未 commit、未起子代理。
