# fp-rounding — 核实报告（2026-12-17）

> 只读核实。工作树 `/Users/nekosu/Documents/Projects/amayui-re`（main，`75ba08b7`，macOS arm64）。
> 本报告只写 `.tmp/redesign-verify/fp-rounding.md`；一次性脚本/反汇编产物在 `.tmp/redesign-verify/fp-rounding/`。
> 目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937f086…b134`，与 `.lst` 头一致）。
> 时间：2026-12-17（Asia/Shanghai）。平台口径：**win x64 与 macOS arm64 同等重要**。
>
> **2026-12-17 FP 宽度更正（依据 `fp-width-audit.md`）**：47 对 `fistp` = **39 qword + 8 dword**（原写 qword 6 / dword 41 错）；16 个 `+0.5` 站点 = **14 qword + 2 dword**；展开 `fistp` 50 = **39 qword + 11 dword**，collapsed 2 = 1 qword + 1 dword，合计 52 = 40 qword + 12 dword；3 个非成对全 dword。宽度只按 PE 字节（`DF /7`=qword、`DB /3`=dword）；旧读数 6 来自 `.lst` 文本限定符（仅 6 行带 `qword ptr`）。OBS/ADR 的 `fistp qword 6` 是已更正旧值；consumer 的 32/8 位读取不能反推宽度。以下计数已按此更正，结论方向不变。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 1. `OBS-20261114-14` 到底说什么、47 的口径 | **[已核]** OBS 说该二进制把 x87 CW 的 PC 固定为 53 且“此后从不改”，全 `.text` CW 站点 142/17（`fldcw` 94 + `fnstcw`/`fstcw` 48），其中 **47 站** `or reg,0C00h`（只改 RC=向零）+ **47 站**原样还原；但“全 `.text` / 从不改 PC”只覆盖 **`.lst` 展开行**，未覆盖 COLLAPSED；OBS 自己的口径里已经出现过 `__setdefaultprecision`（PC=53）这条路径。47 = 47 个 `or 0C00h`/设置站，94 = 47 设置 + 47 还原，**不是**另一组 47。 | `observations.md:884-930`；复跑 `.lst`：`fldcw` 94/16、`fnstcw` 48/17、`or eax,0C00h` 47；`pair-cw.out` 47 对全部配对。 |
| 2. 独立清点 x87 CW（展开 + collapsed） | **[已核]** 展开：94 `fldcw`/16 函数、48 `fnstcw`/17 函数（47 对 + 1 个只读 `fnstcw` 0x4E82E8）；47 对全是 `fnstcw; …or 0C00h; fldcw; fistp; fldcw(还原)`，设置→还原窗口内**只有 `fistp`**，无其他 x87/SSE/调用。**collapsed 另有 16 `fldcw`、32 `fnstcw`、2 `fnsave`/2 `frstor`/2 `fnclex`**（38 个函数，全在 CRT/数学 helper，不在 `sub_*` 业务函数）。合计 `fldcw` **110/30 函数**、`fnstcw` **80**、CW 相关指令 **196/55 函数**。审计“94/16、全部是截断序列（无用户改精度/舍入）”只对**展开 `.lst` 的 94 条**成立；对整二进制不成立。 | §1.2；`lst-cw.py`、`pair_cw.py`、`capranges` + `collapsed-dis.tsv`（本报告脚本）。**审计口径不一致**：审计 §2.5 声明必须补 collapsed，却只报展开计数。 |
| 3. 47 与 fldcw 的关系、为什么“要复现” | **[已核]** 同一个 47/94 集合。47 个 `or 0C00h` 站点 = 47 对截断序列的“设置”半；94 个 `fldcw` = 设置 + 还原。`0x0C00` 位 10-11 = RC=11（向零），不碰 PC（位 8-9）与异常掩码（位 0-5）；窗口内只有 `fistp`，故 RC=向零只作用于该 `fistp`。**[已核]** 但另有 **3 个非成对 `fistp`**（0x4E6B3E/0x4E6B94/0x4E6BEB）与 collapsed `__ftol2` 的 `fistp qword`（0x4E8305）**依赖默认 RC=nearest**；把所有 `fistp` 一律降成 C++ 截断 cast 会错这 4 处。 | §1.3；`pair-cw.out`；`sub_4E6B20`/`sub_4E6B70`/`sub_4E6BD0` 反汇编；`__ftol2` 反汇编 0x4E8305。 |
| 4. MXCSR / SSE 舍入 | **[已核]** AGE 展开 SSE=0；collapsed **1,056 条/34 函数**（本报告独立复算一致）。`ldmxcsr` **3**（全在 `___set_fpsr_sse2` 0x505D5F/8F/A0）、`stmxcsr` **19**（17 个 CRT 快速路径检查 + `__control87` 2）；合计 22。直接调用链：`ldmxcsr`←`___set_fpsr_sse2`←`__control87`←`__controlfp_s`←`__setdefaultprecision`（启动时），没有业务直接调用；快速路径要求 `(MXCSR & 0x7F80)==0x1F80`（掩码全 1 + RC=nearest）与 `(CW & 0x7F)==0x7F`。SSE 里 `cvtsd2si` 3 处（0x4F2B46/0x4F9B39/0x4F9CE9）用 MXCSR RC，`cvttsd2si` 1 处（0x4E82D5）固定截断；默认 MXCSR 下均为 nearest。 | §1.4；`collapsed-dis.tsv`；`stmxcsr`/`ldmxcsr` EAs 列表；SSE/34 函数统计。 |
| 5. x87 精度控制（PC=24/53/64）与 tbyte | **[已核]** 启动 `__cinit`→`__fpmath`→`__setdefaultprecision`→`__controlfp_s`→`__control87` 设 **PC=53**（默认 CW 0x027F）。展开 47 对不碰 PC；但 **collapsed CRT 有多处改 PC=64**：`start_11` 的 `or dx,0x300` + `fldcw`（0x5061D0→0x5061D9，恢复 0x506237）；`__trandisp1/2` 写 0x133F（PC=64）；`_ldexp`/`_frexp`/`_fabs` 调 `__ctrlfp(0x133F,0xFFFF)`；`__ceil_default`/`__floor_default` 写 0x1B3F/0x173F（均 PC=64，RC 上/下）；没有静态站点写 PC=24。**tbyte/xword 合计 32 条**（展开 14 + collapsed 18），全在 CRT 数学/NaN helper，业务 `sub_*` 无 10 字节对象。审计（review-r3）的“tbyte 8 条/3 helper”是**展开口径**；OBS 的“fild qword 0”正确，但“fistp qword 6”是按 `.lst` 文本限定符计数的旧值（仅 6 行带 `qword ptr`），按 PE 字节展开实为 **fistp qword 39**（2026-12-17 更正，见 `fp-width-audit.md`）；collapsed `__ftol2` 有 `fild qword` 0x4E8309 与 `fistp qword` 0x4E8305。 | §1.5；`collapsed-dis.tsv`；`__trandisp1/2`、`start_11`、`_ldexp` 反汇编；`expanded` tbyte 列表。 |
| 6. 原型怎么 lower、覆盖什么 | **[已核]** render-math-audio 把 `sub_4B5A30` 这一对降成 `q=d/1000; x87_fistp_qword_trunc(q)`（丢弃 fnstcw/fldcw/恢复，无 CW 状态；`fdiv` 在 set 前、按默认 RC）；覆盖 **1/47 对** 与 1 个 `fistp`；明确未做 `sub_4C1EA0`（10 对）。system-lib 把 `__ftol2_sse` 降成 `cvttsd2si` 内建（30 值含 2.5→2、-2.5→-2、越界/NaN→0x80000000），未做 x87 回退 `__ftol2` 的完整语义。两者都等价于“无 CW 状态、显式截断 helper”，**与 §1.7 的“默认 fenv”只有在把 47 个截断站点说成显式截断转换时才相容**；原型不覆盖 3 个非成对 `fistp`、collapsed PC=64、`__ftol2` 回退。 | §1.6；两份 REPORT.md；原型读数（100/0、135/0）。 |
| 7. 对方案 §1.7 的影响 | **[已核 facts / 需裁决]** “默认 fenv（不模拟舍入）”能覆盖：默认 CW=0x027F / MXCSR=0x1F80 下的四则、SSE 默认 nearest、47 个截断站点的“设置/还原”不需保留状态（改用截断 helper）、业务默认比较。**不能直接覆盖**：(a) 47 处 `fistp` 的截断（需显式截断转换/helper）；(b) 3 个非成对 `fistp` + `__ftol2` 初始转换依赖默认 nearest；(c) collapsed CRT 把 PC 改成 64 的窗口；(d) 若 shim 把 `IsProcessorFeaturePresent(10)` 报 0，guest 走 x87 fallback，多处 `fnstcw`/`stmxcsr` 快速路径检查会选到不同路径；(e) 转换的 x86 不定值/NaN 边界。win x64 与 mac arm64 的宿主都无 x87；但 arm64 host cast 饱和/NaN→0（本机实测），x86 `cvtt*`/`fistp` 是不定值；SSE/MMX intrinsics 在 arm64 不可用（本机实测）；clang arm64 默认会生成 FMA（本机实测 2 条），必须 `-ffp-contract=off`。 | §1.7；`hostfp.cpp`/`fma.cpp`/`sse.cpp`/`mmx.cpp` 本机读数。 |
| 8. 其他浮点待确认 | **[已核]** 3 个非成对 `fistp`（0x4E6B3E/0x4E6B94/0x4E6BEB）依赖默认 nearest（`y-0.5` 后 `fistp` 做查表索引）；`fstp dword` 展开 1,209 处（REAL4 必须按 float 落盘）；`fnstsw` 展开 362 + `fstsw` 2 = 364/72 函数（业务 362 处），`fcomi*`/`fucomi*` = **0**；掩码 **41h×168 / 5×119 / 44h×46 / 1×39**（不是 OBS 的“只有 41h×161 / 44h×46”）；业务 `fnstsw` 只读 AH 条件码，不读状态字低字节；collapsed 有 3 处读 PE（0x20）但默认 CW 下提前退出（0x4F283C/0x4F2895/0x4F5C24）。 | §1.8；`grep`/parser 读数；`collapsed-dis.tsv`。 |

---

## 1. 逐项核实

### 1.1 `OBS-20261114-14` 逐字读、证据与 47 口径

**出处**：`docs/03-emulator/observations.md` §`OBS-20261114-14`（行 884 起）。

OBS 的原文要点（引号内为原句）：

- 口径：“Windows x64 · 2026-11-14 · 只读语料 … + 二进制 … · 数值实验 = 本机 MSVC 19.51 编的 **x86（32 位）** 小 harness（真 x87 指令 + 真 `fldcw`；`double` 参照走 SSE2），**不链接模拟器**。产物 `.tmp/irshape/x87/`。”
- 决定项：“**这个二进制把 x87 的 precision control 固定成 53 位，此后从不改。**” 唯一路径：`_cinit(1)` @`0x4EE154`（唯一调用点 `0x4EDB59`）→ 间接 `call ds:[0x52FDA0]`（= `0x4E7F38` = `__fpmath`）→ `__setdefaultprecision`(`0x4F2525`) 压 `0x30000`/`0x10000` → `__controlfp_s`(`0x506F28`) → `__control87`(`0x510D62`)。
- 站点计数：“全 `.text` 的 CW 站点 = **142 站 / 17 个函数**（`fldcw` 94 + `fnstcw`/`fstcw` 48），其中 47 站是 `or reg,0C00h`（**只改 RC=向零**）+ 47 站原样还原；`or …,300h` / `and …,0F3FFh` / `fldcw 立即数` / `fldenv`/`frstor`/`finit` 全 **0 站** ⇒ **没有任何站点碰 PC 位**。同族 MSVC x86 CRT 的入口 CW 实测 = `0x027F`（PC=53 / RC=就近）。”
- 47 口径在 OBS 自身：“其中 47 站是 `or reg,0C00h`（**只改 RC=向零**）+ 47 站原样还原”。所以 **47 = 设置站数；94 = 47 设置 + 47 还原**；142 = 94 `fldcw` + 48 `fnstcw`/`fstcw`。
- 数值实验（OBS 表）：链式 `(a*b+c*d)/(e-f)` PC=53 差异 0 / PC=64 73,640/200,000 / PC=24 200,000；`(a/b+0.5)` 再截断成整数 PC=64 构造反例；128 项点积 PC=64 173/200；`fstp qword` 再运算 PC=53 0；`fild qword` 0 站、`fistp qword` 6 站（`fistp qword 6` 是按 `.lst` 文本限定符的旧计数；PE 字节实为展开 39，见 `fp-width-audit.md`）。
- 三条“可能可见”边界：超越函数站点、80 位指数值域带（随机 `(x*y)/z` 16,344/200,000 不同）、NaN payload。
- 给 lift 的四条硬约束：47 个 RC=向零必须复现（`fptosi`/`(int)` 天然满足）；⛔ 绝不能把 PC 当 64；内存 `REAL4` 按 `float`；超越函数站点单列。
- 未测：arm64、真实场景 A/B；重开条件：消费者读 `fistp` 前 80 位中间值靠 64 位指数区分。

**本报告的独立核对**：

- `[已核]` 展开 `.lst` 读数与 OBS 完全一致：`fldcw` 94/16、`fnstcw`/`fstcw` 48/17、`or eax,0C00h` 47、还原 `fldcw` 47。见 §1.2。
- `[已核]` OBS 的“全 `.text`”不是全 `.text`：它只扫了 `.lst` 的**展开行**；按 EA 从 PE 字节重解码 COLLAPSED 后，另外得到 16 `fldcw`、32 `fnstcw`、2 `fnsave`/2 `frstor`/2 `fnclex`，并且**有 PC=64 的站点**（`start_11` 的 `or dx,0x300`；`__trandisp1/2` 写 0x133F；`_ldexp`/`_frexp`/`_fabs` 通过 `__ctrlfp(0x133F,0xFFFF)`；`__ceil_default`/`__floor_default` 写 0x1B3F/0x173F）。因此“没有任何站点碰 PC 位 / 此后从不改”在**整二进制**上不成立；在**展开 94 条**里成立。
- `[已核]` OBS 自己给出的 `_cinit` 链：本报告用 `collapsed-dis.tsv` 复核：`__cinit` @0x4EE154（`__cinit` 是 IDA 名，OBS 写 `_cinit`）在 0x4EE159 检查 `[0x52FDA0]`，0x4EE174 间接 `call dword ptr [0x52FDA0]`；PE 原始字节 0x52FDA0 = `0x004E7F38`（`__fpmath`）；0x4EDB59 的 `E8 F6 05 00 00` 目标 = 0x4EE154；`__fpmath` 0x4E7F48 调 0x4F2525；`__setdefaultprecision` 0x4F2525 压 `0x30000`/`0x10000`/0 调 0x506F28（`__controlfp_s`）；`__controlfp_s` 调 `__control87` 0x510D62。`[已核]` 同样复核到 `__setdefaultprecision` 后 `fnclex`（0x4E7F4D）。
- `[已核]` 引用 OBS-20261114-14 的**需求单**只有 3 个：`REQ-01M7CHE9T4NKHGKY2TQGVX6WK3`（done ADR）、`REQ-01M7JN387A7GYMHTW20JF190FN`（open）、`REQ-01M7CHE8HBPVEYTNSD05SJSW47`（done ADR）；`data/requirements/*` 里没有缺陷单引用它（`grep -rln OBS-20261114-14 data/requirements` = 这 3 个文件；`docs/03-emulator/defects*.md` 无命中）。
- `[已核]` 相关需求：`REQ-01M7CHE9T4NKHGKY2TQGVX6WK3`（ADR，`status: done`）把 OBS 作为“零代价”的依据，并把“47 处 RC=向零必须复现（`fptosi`/`(int)` 天然满足）”“fild qword 0 站、fistp qword 6 站”“`fnstsw` 掩码只有 41h/44h”写进正文；`REQ-01M7FRY0M1RH5XCT8XD2MTFTSC`（M-lift-5，open）的判据仍引用已删的 `lift-x87-diff`（见 `.tmp/redesign-verify/oracle.md`）；`REQ-01M7JN387A7GYMHTW20JF190FN`（open）称 80 位“不是待办”；`REQ-01M7CHE8HBPVEYTNSD05SJSW47`（ADR，done）以“PC=53 的 fldcw 链在 `_cinit` 里”说明必须以 PE entry 起跑。（其中 ADR 的“`fistp qword` 6 站”与 PE 字节不符，按字节展开为 39；见 `fp-width-audit.md`。）以上均只读，未改。
- `[已核]` OBS 的证据是**历史一次性 x86-32 原生探针**（`.tmp/irshape/x87/`）；当前树**没有**该目录/脚本（`ls .tmp/irshape/x87` 不存在），本报告不能重跑它的数值实验；本报告只重跑了静态指令清点与 PE 解码。
- `[推断]` OBS 的“47 处必须复现”与 ADR 的“`fptosi`/`(int)` 天然满足”在**范围内**可共存：47 处是 `fistp` 前设置 RC=向零，C++ 截断转换在语义上相同；但“天然满足”没有覆盖 NaN/越界的 x86 不定值与宿主 ABI 差异（见 §1.3/§1.7），也没有覆盖默认 RC=nearest 的 3 个非成对 `fistp`。

### 1.2 独立清点 AGE.EXE 的 x87 控制字（展开 + COLLAPSED）

**方法**（全部只读）：

1. 解析 `.lst` 展开行（自己写 `lst-cw.py` / `pair_cw.py`，按行前缀 `段:EA`、`proc near`/`endp`、`START/END OF FUNCTION CHUNK` 归属函数）。
2. 从 `.lst` 抽取 `COLLAPSED FUNCTION/CHUNK` 条目（`extract_collapsed.py` → `collapsed.tsv`，1,805 条，其中落在 `.text` 的 1,519 条），按 EA 从 PE 字节用 capstone 5 线性重解码（`capranges`，CS_ARCH_X86/CS_MODE_32；输出 `collapsed-dis.tsv`，60,573 条、未解码 1,134 字节；与 review-r3 的 60,859/1,134 量级一致，差异来自 `.text` 外条目/线性扫描口径）。
3. 统计要求：`fldcw`（D9 /5）、`fnstcw`（D9 /7）、`fstcw`（9B D9 /7）、`fldenv/frstor/fnsave/finit/fclex`、`ldmxcsr/stmxcsr`（0F AE /2,/3）；并对 47 对做逐窗口检查（窗口内是否还有 x87/SSE/调用）。

**1.2.1 展开 `.lst`：94 条 `fldcw`/16 函数，全部是 47 对截断序列**

- 汇总（`lst-cw.py`）：`fnstcw` 48、`fldcw` 94、`fstcw` 0；CW 相关 **142/17 函数**；`or eax,0C00h` **47**（全部 `eax`，没有 `or word ptr` 形态）；`fldenv`/`fstenv`/`frstor`/`fnsave`/`finit`/`fldcw 立即数`/`or …,300h`/`and …,0F3FFh` 均 0。
- **17 函数里 16 个含 `fldcw`**；第 17 个是 `__ftol2_sse_excpt` 的 `fnstcw [esp]` @0x4E82E8（只读 CW 掩码：`and ax,7Fh; cmp ax,7Fh`，0x4E82EC/0x4E82F0，选 `__ftol2_pentium4`/`__ftol2`），不配对。
- **47 对完整配对**（`pair_cw.py`：47 个 PAIR，全部 `OK=True`；47 个设置站、47 个还原站、0 个非成对 `fldcw`）；每对结构为：
  `fnstcw [old] → movzx eax,[old] → or eax,0C00h → mov [tmp],eax → fldcw [tmp] → fistp [dst] → fldcw [old]`（个别站点中间夹 `fmul/fadd/fdiv/整数指令/表寻址`，但都在 `fldcw [tmp]` **之前**）。
- `[已核]` 47 个“设置→还原”窗口内**除 `fistp` 外的 x87 指令 = 0**、SSE/MMX/向量指令 = 0、`call/jmp` = 0（对 47 个窗口逐条检查）；因此 RC=向零只作用于该 `fistp`，之后立即恢复旧 CW。
- `[已核]` 设置站前保存的旧 CW 由同一个函数内的 `fnstcw` 得到；还原站读的槽与保存槽相同（47/47 `restore_slot == save_slot`），即**成对恢复**。

**逐站点/函数 EA（47 对；save/or/set/fistp/restore 均按 EA 列）**：

| 函数 | 对数 | save(fnstcw) | or 0C00 | set(fldcw) | fistp | restore(fldcw) |
|---|---:|---|---|---|---|---|
| `sub_404610` | 1 | 004046a3 | 004046aa | 004046b2 | 004046b5 | 004046bb |
| `sub_4081B0` | 1 | 004081f4 | 004081fe | 00408206 | 00408209 | 00408210 |
| `sub_44A630` | 1 | 0044a6cc | 0044a6d3 | 0044a6db | 0044a6de | 0044a6e9 |
| `sub_462040` | 1 | 00462352 | 00462359 | 0046236a | 00462370 | 00462383 |
| `sub_4634B0` | 1 | 0046367c | 004636a1 | 004636b8 | 004636be | 004636d1 |
| `sub_466000` | 1 | 00466331 | 00466338 | 00466346 | 00466349 | 0046635c |
| `sub_4675A0` | 1 | 00467762 | 00467787 | 0046779e | 004677a4 | 004677b7 |
| `sub_46F2D0` | 1 | 0046f70b | 0046f714 | 0046f722 | 0046f725 | 0046f72e |
| `sub_471180` | 3 | 004713da, 0047143c, 0047198b | 004713ea, 00471446, 00471998 | 004713f5, 00471454, 004719a0 | 004713f8, 00471457, 004719a3 | 00471401, 00471460, 004719ac |
| `sub_4734F0` | 2 | 00473805, 00473876 | 00473818, 00473883 | 00473826, 00473891 | 00473829, 00473894 | 00473835, 004738a0 |
| `sub_488070` | 4 | 004881bd, 004881da, 004882e4, 00488301 | 004881c4, 004881e1, 004882eb, 00488308 | 004881cc, 004881e9, 004882f3, 00488310 | 004881cf, 004881ec, 004882f6, 00488313 | 004881d5, 004881f4, 004882fc, 0048831b |
| `sub_499DF0` | 8 | 00499e29, 00499e6a, 00499eaf, 00499ef2, 00499f59, 00499f9d, 00499fe1, 0049a02f | 00499e34, 00499e75, 00499eba, 00499efd, 00499f62, 00499fa8, 00499fea, 0049a038 | 00499e3e, 00499e7f, 00499ec4, 00499f07, 00499f6c, 00499fb2, 00499ff4, 0049a042 | 00499e41, 00499e82, 00499ec7, 00499f0a, 00499f6f, 00499fb5, 00499ff7, 0049a045 | 00499e47, 00499e88, 00499ecd, 00499f10, 00499f75, 00499fbb, 00499ffd, 0049a04b |
| `sub_4B06D0` | 1 | 004b3f0b | 004b3f18 | 004b3f26 | 004b3f2c | 004b3f42 |
| `sub_4B5A30` | 1 | 004b5a68 | 004b5a6f | 004b5a7d | 004b5a80 | 004b5a8c |
| `sub_4C1EA0` | 10 | 004c2073, 004c2098, 004c20bf, 004c20de, 004c2102, 004c2122, 004c2188, 004c21ce, 004c21f9, 004c2223 | 004c207a, 004c20a1, 004c20c8, 004c20e5, 004c2109, 004c2129, 004c2195, 004c21d7, 004c2202, 004c222a | 004c2084, 004c20ac, 004c20d0, 004c20f1, 004c2111, 004c2131, 004c219d, 004c21e1, 004c220a, 004c2232 | 004c2087, 004c20af, 004c20d3, 004c20f4, 004c2114, 004c2134, 004c21a0, 004c21e4, 004c220d, 004c2235 | 004c2092, 004c20ba, 004c20d9, 004c20ff, 004c211f, 004c213a, 004c21ae, 004c21f3, 004c221a, 004c2242 |
| `sub_4C3290` | 10 | 004c3481, 004c34a6, 004c34cd, 004c34ec, 004c3510, 004c3530, 004c3596, 004c35dc, 004c3607, 004c3631 | 004c3488, 004c34af, 004c34d6, 004c34f3, 004c3517, 004c3537, 004c35a3, 004c35e5, 004c3610, 004c3638 | 004c3492, 004c34ba, 004c34de, 004c34ff, 004c351f, 004c353f, 004c35ab, 004c35ef, 004c3618, 004c3640 | 004c3495, 004c34bd, 004c34e1, 004c3502, 004c3522, 004c3542, 004c35ae, 004c35f2, 004c361b, 004c3643 | 004c34a0, 004c34c8, 004c34e7, 004c350d, 004c352d, 004c3548, 004c35bc, 004c3601, 004c3628, 004c3650 |

> 共 47 对、16 函数。窗口内唯一的 x87 指令是 `fistp`；`fistp` 宽度（PE 字节复核，见 `fp-width-audit.md`）：qword **39**、dword **8**。旧稿的“qword 6（`sub_404610`/`sub_462040`/`sub_4634B0`/`sub_466000`/`sub_4675A0`/`sub_4B5A30`）”只是 `.lst` 打印了 `qword ptr` 限定符的 6 条（其余 33 个 qword 站点的 `.lst` 行不打印限定符），不是全部 qword。算术（`fdiv/fmul/fadd/fild` 等）在 `fldcw [tmp]` 之前，按入口默认 CW=0x027F 执行 `[推断]`（入口默认值见 §1.1/§1.5）。

**`0x0C00` 位义**：x87 CW 位 0-5 = 异常掩码（IM/DM/ZM/OM/UM/PM），位 8-9 = PC，位 10-11 = RC。`0x0C00 = 位 10|11` → **RC=11（向零截断）**；`or eax,0C00h` 不改变 PC 与掩码。所有 47 对在 `fistp` 后立即用保存的旧 CW 还原；故 **RC=向零只作用于该 `fistp`**。`[已核]`

**1.2.2 COLLAPSED（PE 字节重解码）：另有 16 `fldcw` / 32 `fnstcw` / 2 `fnsave`+2 `frstor` / 2 `fnclex`**

`collapsed-dis.tsv` 的 CW 相关读数（函数名来自 `.lst` 的 collapsed 符号/owner）：

- `fldcw` **16 条 / 14 函数**：
  - `start_2` 0x4E9CD7、`start_3` 0x4E9E07、`start_4` 0x4ECE8B、`start_5` 0x4ED4B7：`fldcw word ptr [0x530508]`（0x530508 处字节 = **0x027F**，默认 CW）；前面是 `cmp word ptr [esp],0x27F; je …`，即**仅在当前 CW 非默认时装载默认**。
  - `__trandisp1` 0x4F2572、`__trandisp2` 0x4F25D9：`fldcw [ebp-0xA2]`；值由 `bx` 构造：若 `[edx+0xE]==5` → 保存 CW 强制 PC=53；否则 `bx=0x133F`（**PC=64、RC=0**、掩码全 1）。`edx` 在本二进制的两个表（exp 0x533ECA、fmod 0x52FE10）下 `[edx+0xE]` 分别为 0x14/0x16 ≠ 5 → 走 0x133F。`start_2/3/4/5` 是 x87 fallback；`_fmod`/`__CIfmod` 直接 tail-jump 到 `__ctrandisp*`/`__cintrindisp*` → `__trandisp*`。
  - `__startOneArgErrorHandling` 0x4F276E：`fldcw [ebp+8]`（仅当参数 != 0x27F）；数学错误路径。
  - `__load_CW` 0x4F27A7：`edx = (arg & 0x300) | 0x7F` → 保留 PC、强制 RC=0、掩码全 1；调用者 `start_0` 0x4E7FA0、`start_1` 0x4E80DC、`_acos` 0x4EEF07（仅在 CW != 0x27F 时）。
  - `start_0` 0x4F2826 / 0x4F2850、`__check_range_exit` 0x4F28B5、`cintrinexit` 0x4F5C3B：从栈上保存的 CW 还原（0x4F2826/0x4F2850 是 start_0 的异常/正常退出分支）。
  - `__ctrlfp` 0x505CD7：`new = (old & ~arg2) | (arg1 & arg2)` 写 CW（通用 fenv）。
  - `start_11` 0x5061D9 / 0x506237：见 §1.5（`or dx,0x300` → PC=64，后还原）。
  - `__control87` 0x510E33：从 API 参数构造新 CW；启动时由 `__setdefaultprecision`→`__controlfp_s` 调用。
- `fnstcw` **32 条 / 29 函数**：其中约 20 条是**快速路径读**（`_modf` 0x4E7DB5、`_pow` 0x4E8055、`__CIpow` 0x4E8091、`start_1` 0x4E80D1、`_cos` 0x4E9C55、`__CIcos` 0x4E9C91、`start_2` 0x4E9CCA、`_sin` 0x4E9D85、`__CIsin` 0x4E9DC1、`start_3` 0x4E9DFA、`_ceil` 0x4EA205、`_log` 0x4ECE05、`__CIlog` 0x4ECE41、`start_4` 0x4ECE7A、`_floor` 0x4ED0A5、`_atan` 0x4ED435、`__CIatan` 0x4ED471、`start_5` 0x4ED4AA、`_exp` 0x4EED21、`__CIexp` 0x4EED5D、`_acos` 0x4EEE85/0x4EEEC1/0x4EEEFA）；另 1 条在 `start_0` 0x4E7F8F（保存 CW）；其余是 `__cintrindisp1/2`/`__ctrandisp1/2`、`__ctrlfp`、`__control87`、`start_11` 的保存。
- `fnsave`/`frstor`：`start_1` 0x4E81DD/0x4E81E9、`_usepowhlp` 0x4F3649/0x4F3654（保存/恢复整段 x87 状态）；`fnclex`：`__fpmath` 0x4E7F4D、`__clrfp` 0x505CAD。
- **与审计/OBS 的差异**：
  - 审计 §2.5：“`fldcw`：AGE 94 条/16 函数，全部是 `fnstcw; or 0C00h; fldcw; fistp` 的编译器截断序列（无用户改精度/舍入）”。**对展开 94 条成立；对整二进制不成立**（collapsed 的 16 条里只有 `start_2/3/4/5` 是“装载默认 CW”，其余是数学 helper 保存/恢复、`__trandisp` 的 0x133F、`__load_CW`、`__ctrlfp`、`__control87`、`start_11` 的 PC=64）。
  - OBS “142/17 全 `.text`”：**展开口径**；展开+collapsed 合计 `fldcw` 110/30 函数、`fnstcw` 80、CW 相关指令 196/55 函数（含 6 条 fnsave/frstor/fnclex）。`[已核]`
  - **审计口径内部不一致**：§2.5 正文要求“`.lst` 展开 + 按 EA 从 PE 字节重解码 COLLAPSED”，但 `fldcw` 一行只给了展开 94/16。`[已核]`

**1.2.3 有没有“不在截断模式、持续生效”的 `fldcw`？**

- **展开业务代码**：没有。所有 94 条 `fldcw` 都是 47 对的设置/还原；47 对都还原旧 CW；没有 `fldcw` 立即数、没有 `fldenv/frstor/finit`、没有 `or 300h`/`and 0F3FFh`（`grep`/parser）。所以**业务函数范围内没有用户改舍入/精度的持续站点**。`[已核]`
- **collapsed CRT**：有非截断/持续含义的写：
  - `__trandisp1/2`（0x4F2572/0x4F25D9）写 **PC=64**；`start_11`（0x5061D9）写 **PC=64**；`_ldexp`/`_frexp`/`_fabs` 通过 `__ctrlfp` 写 **PC=64**；`__ceil_default`/`__floor_default` 写 0x1B3F/0x173F（**PC=64 + RC=上/下**）；`__ctrlfp`/`__control87` 是通用 fenv API 的实现，可按参数改 PC/RC；`__load_CW` 保留 PC 但强制 RC=0/掩码全 1。这些都在 CRT 内，且有保存/恢复或只在非默认 fenv/错误路径执行；不是业务“持续设置”。`[已核]`
  - 启动时会执行 `__setdefaultprecision`→`__controlfp_s`→`__control87`（PC=53），但展开业务代码中 `call/jmp control87/controlfp/statusfp/clearfp/fpreset = 0`（review-r3 的 `09-fenv.mjs` 读数；本报告 `grep` 同结果）。`[已核]`

### 1.3 OBS 的“47 处 RC=向零”与 fldcw：同一集合；以及为什么/是否“必须复现”

- **同一集合** `[已核]`：47 = 47 个 `or eax,0C00h` 站点 = 47 个“设置”`fldcw`（`pair-cw.out` 的 set 列与 `or` 列同数同序）；94 = 47 设置 + 47 还原。不是另有 47 个独立站点。
- **为什么“要复现”**：`fistp` 的舍入由当前 RC 决定；这 47 个站点把 RC 临时设为向零，随后 `fistp` 才得到“截断”结果（例如 `2.9→2`、`-2.9→-2`）。若按默认 RC=nearest 直接执行 `fistp`，会得到四舍五入结果。`[已核]`
- **是否必须保留控制字状态**：不是；可以把每个“设置→`fistp`→还原”识别为**显式截断转换**。C++ 的整数转换（向零）或 `std::trunc` 在范围内与之相同；但：
  - 47 处窗口内的“默认 RC”只在窗口外；C++ 转换不考虑 fenv，正好实现向零。`[推断]`
  - **不能把同样规则套到所有 `fistp`**：展开另有 3 个非成对 `fistp`：
    - `sub_4E6B20` @0x4E6B3E、`sub_4E6B70` @0x4E6B94、`sub_4E6BD0` @0x4E6BEB：`fld [arg] → fmul const → fsub 0.5 → 存栈 → fld → fistp [arg]`；它们**不设 CW**，按默认 RC=nearest 取整（`dbl_51D7F8` = 0.5，字节 `00 00 00 00 00 00 E0 3F`）。后两个只用于查表索引；这是“先减 0.5 再就近取整”的 floor-like 模式，不是 C 的截断 cast。若翻译器把所有 `fistp` 都降成 C++ 截断 cast，这 3 处会取错索引。`[已核]`（指令）；`[推断]`（floor-like 精确语义；源码级等价不重开）。
    - collapsed `__ftol2` @0x4E8305 `fistp qword`：`__ftol2` 用默认 RC 做初次取整，再用 `fld`/`fsubp` 做修正，它是 `__ftol2_sse` 在无 SSE2 时的回退；按一个**整体内建**替换为截断 helper 是另一回事，但逐指令语义不能当作普通 cast。`[已核]`（指令序列）。
  - **NaN/越界边界**：x87 `fistp`（掩码异常）对 NaN/超范围写**整数不定值**（32 位 0x80000000 / 64 位 0x8000000000000000）；C++ cast 对越界是 UB，且在 arm64 host 上实测为饱和（见 §1.7），不等于 x86 不定值。因此“复现 47 处”需要**显式 helper 的 x86 不定值合同**（或证明输入必在范围），不能只写裸 cast。`[已核]`（x86 语义 + 本机 cast 读数）。
- **`__ftol2_sse`**（0x4E82C0）与这 47 无关：它用 `cvttsd2si`（固定截断，不受 RC 影响）；`__ftol2_sse_excpt`（0x4E82DC）的 `fnstcw` 只是检查掩码。`__ftol2*` 调用点 386+2=388；`__CI*` 97（本报告 `grep` 复核与审计一致）。`[已核]`

### 1.4 MXCSR / SSE 舍入

- **清点**（`collapsed-dis.tsv`；展开 SSE=0）：
  - `ldmxcsr` **3 条**，全在 `___set_fpsr_sse2`：0x505D5F、0x505D8F、0x505DA0（`[ebp+8]`，先是 `test [ebp+8],0x40`/`[0x55B080]` 分支，最终 `and [ebp+8],0xFFFFFFBF` 后 `ldmxcsr`）。
  - `stmxcsr` **19 条**：17 个 CRT 快速路径检查（`_modf` 0x4E7DA0、`_pow` 0x4E8040、`__CIpow` 0x4E807C、`_cos` 0x4E9C40、`__CIcos` 0x4E9C7C、`_sin` 0x4E9D70、`__CIsin` 0x4E9DAC、`_ceil` 0x4EA1F0、`_log` 0x4ECDF0、`__CIlog` 0x4ECE2C、`_floor` 0x4ED090、`_atan` 0x4ED420、`__CIatan` 0x4ED45C、`_exp` 0x4EED0C、`__CIexp` 0x4EED48、`_acos` 0x4EEE70/0x4EEEAC） + `__control87` 2 条（0x510EEB、0x510FB9）。合计 22（与审计“22 条”一致）。
  - 快速路径选择：`[0x55F2E4]!=0`、`(MXCSR & 0x7F80)==0x1F80`、`(CW & 0x7F)==0x7F`；`0x7F80` 掩位 7-14（异常掩码 7-12 + RC 13-14），`0x1F80` 要求掩码全 1、RC=00=nearest；`0x7F` 要求 x87 异常掩码全 1。默认 MXCSR=0x1F80、默认 CW=0x027F 时走 SSE2 快速路径。`[已核]`
  - `ldmxcsr` 的**直接**调用链：`___set_fpsr_sse2` 只被 `__control87` 的 0x510FB3 调用；`__control87` 只被 `__controlfp_s` 调用（3 个直接调用点 0x506F4E/0x506F72/0x506F7B）；`__controlfp_s` 只被 `__setdefaultprecision` 0x4F2535 调用。即正常路径上 `ldmxcsr` 只在启动/控制字 API 里执行；业务代码中没有 `call/jmp control87/controlfp/statusfp/clearfp/fpreset`。`[已核]`（直接调用；间接/取址下界见 §2）。
  - 是否改 MXCSR 的 RC/异常掩码：`___set_fpsr_sse2` 从参数装载整个 MXCSR（并清 bit6）；`__control87` 由 CW/内部表示转换后调用它；启动时 `__setdefaultprecision` 经这条链把控制字设为 PC=53/默认。正常默认路径不改变默认 MXCSR。`[已核]`（控制流）；启动时实际写入值需要运行期/更完整反汇编确认 `[待核]`（本报告未执行）。
- **SSE/SSE2 清点**：本报告独立复算 **1,033 条含 xmm 操作数 + 22 条 MXCSR + 1 条 `cvttsd2si`（无 xmm 操作数）= 1,056 条 / 34 函数**（与审计一致）。函数：`__pow_pentium4` 332、`start_12` 211、`start_10` 101、`start_9` 74、`start_8` 70、`start_7` 68、`start_11` 60、`_modf` 33、`_floor` 24、`_ceil` 23、`_memcpy` 18、`_memset` 10、`_acos` 3、`___set_fpsr_sse2` 3、`_cos`/`_sin`/`_log`/`_atan`/`_exp`/`__control87` 各 2、`_pow`/`__CIpow`/`__ftol2_sse`/`__CIcos`/`__CIsin`/`__CIlog`/`__CIatan`/`__CIexp`/`__CIcos_pentium4`/`__CIsin_pentium4`/`__CIlog_pentium4`/`__CIatan_pentium4`/`__CIexp_pentium4`/`__CIacos_pentium4` 各 1。`[已核]`
- **依赖舍入模式的 SSE 指令**：`cvtsd2si` 3 条（0x4F2B46 `__pow_pentium4`、0x4F9B39 `start_7`、0x4F9CE9 `start_8`）用 MXCSR RC（默认 nearest）；`cvttsd2si` 1 条（0x4E82D5 `__ftol2_sse`）固定向零；`cvtsi2sd` 1、`cvtdq2pd` 1；无 `cvtss2si`。SSE 算术（`addsd/mulsd/...`）在默认 MXCSR=nearest 下与宿主默认 nearest 一致。`[已核]`
- **是否影响可见结果**：默认路径下，MXCSR=0x1F80 的 RC=nearest，SSE 算术/`cvtsd2si` 与宿主 default 一致；`stmxcsr` 只读不写；`ldmxcsr` 只在启动/API 路径。**若** shim 把 `IsProcessorFeaturePresent(10)` 报 0（见 §1.7），guest 会走 x87 helper（并出现 `__trandisp`/`_ldexp` 的 PC=64）；若报 1，走 SSE2 快速路径。`[已核]`（静态）/`[待核]`（运行期是否调用）。

### 1.5 x87 精度控制（PC=24/53/64）、tbyte/扩展精度

- **PC=53 的设定**：`__cinit` 0x4EE154 → `[0x52FDA0]=0x4E7F38(__fpmath)` 间接调用（0x4EE174）→ `__fpmath` 0x4E7F48 `call 0x4F2525(__setdefaultprecision)` → `__controlfp_s` 0x506F28 → `__control87` 0x510D62。`__setdefaultprecision` 压 `0x30000`（`_MCW_PC`）/`0x10000`（`_PC_53`）/0；`__control87` 的 PC 位解码见 0x510D9F 附近（bit8-9）。启动后默认 CW=0x027F。`[已核]`（静态链 + OBS 的入口实测 0x027F）。
- **展开 47 对**：只改 RC（`0x0C00`），不碰 PC；0 条 `or …,300h`/`and …,0F3FFh`；0 条 `fldenv/finit/frstor/fnsave`。`[已核]`
- **collapsed 改 PC 的站点**：
  - `start_11` @0x5061D0 `or dx,0x300` → 0x5061D9 `fldcw [esp]`；0x506237 `fldcw [esp+0x10]` 还原。0x300 = PC 位 8-9 = 11 → **PC=64**；该块做的正是 `_exp` 的指数缩放 x87 计算。`[已核]`
  - `__trandisp1/2` @0x4F2572/0x4F25D9：`bx=0x133F`（PC=64、RC=0）或保存 CW 强制 PC=53（当 `[edx+0xE]==5`）；本二进制两个表 +0xE = 0x14/0x16 → 均走 0x133F。`[已核]`
  - `_ldexp` 0x4EEB5F、`_frexp` 0x4EEDBE/0x4EEE49、`_fabs` 0x51112F：`push 0xFFFF; push 0x133F; call __ctrlfp` → 新 CW = 0x133F（**PC=64**）。`_ldexp` 有一个 `sub_4D9230` 业务调用点 @0x4D925F；`_frexp` 的调用点是 `sub_4E6C40`（CRT）；`_fabs` 无直接调用点。`[已核]`（静态调用点）。
  - `__ceil_default` 0x4FA0C1 用 `[0x55AD10]`=0x1B3F（PC=64、RC=上）；`__floor_default` 0x502D6F 用 `[0x55AF00]`=0x173F（PC=64、RC=下）；只在 `_ceil`/`_floor` 快速路径失败时走。`[已核]`
  - `__load_CW` 0x4F27A7 `(arg & 0x300)|0x7F`：保留 PC、强制 RC=nearest/掩码全 1；`__ctrlfp`/`__control87` 可写任意 PC/RC（参数来自调用者）。`[已核]`
  - **PC=24 的静态写法**：未发现（没有常量掩码把 PC 位清成 00；唯一可能来自 `__ctrlfp`/`__control87` 的任意参数，但本二进制的直接调用参数为 0x133F/0x1B3F/0x173F 或保存值）。`[已核]`（静态；任意 API 调用下界见 §2）。
  - **注意**：`__trandisp*`/`_ldexp`/`start_11` 的 PC=64 发生在 **collapsed CRT**；`__setdefaultprecision` 的 PC=53 只设置一次。故 OBS“此后从不改 PC”、“没有任何站点碰 PC 位”**不成立**（整二进制口径）；ADR 作为“四则保真”前提需要修正/限定。`[已核]`
- **tbyte / `long double`**：
  - 展开：`tbyte` 内存操作数 **14 条**：8 条 `fstp/fld tbyte ptr [ebp-9Eh]`（CRT NaN/转换 helper，0x4F2662、0x4F2668、0x4F268F、0x4F2695、0x4F26B7、0x4F26BD、0x4F26CE、0x4F26D4）；6 条 `fld tbyte_5304D0/533E90/533E9A/…`（CRT 数学 helper 的 10 字节常量，0x4F26FA、0x4F34DC、0x4F350D、0x4F354F、0x4F35A3、0x4F35B7）。`fstp tbyte` 总计 4、`fld tbyte` 10。`[已核]`
  - collapsed：`xword`（capstone 对 80-bit 内存操作数的写法）**18 条**，全在 CRT：`__set_statfp` 3、`start_1` 2、`start_2` 2、`start_3` 2、`start_4` 2、`__ffexpm1` 2、`start_0` 1、`start_5` 1、`_acos` 1、`__fload_withFB` 1、`__fload` 1。均为 `fld xword`（读取 CRT 常量/参数）。`[已核]`
  - 合计 80-bit 内存操作数 **32 条**，**没有 `sub_*` 业务函数**；业务里没有 10 字节 `long double` 对象（MSVC x86 `long double` 8 字节）。审计（review-r3）“`tbyte` 仅 8 条/3 个 CRT NaN helper”是**只数 `tbyte ptr` 的展开口径**（漏掉 `fld tbyte_*` 与 18 条 collapsed `fld xword`）。`[已核]`
  - `fild qword`：展开 0，collapsed 1（`__ftol2` 0x4E8309）；`fistp qword`：展开 **39**（47 对中 39 对；按 PE 字节 `DF /7`，见 `fp-width-audit.md`），collapsed 1（`__ftol2` 0x4E8305）。故 OBS/ADR 的“fild qword 0”是展开口径，“fistp qword 6”则是 `.lst` 文本限定符口径（旧值，已更正为展开 39）。`[已核]`
- **x87 80→double 受什么影响**：在 PC=53 的路径上，四则的尾数舍入到 53 位与 double 一致，但 **80 位指数范围**仍在（OBS 的 `1e200*1e200` 值域带）；`fstp dword/qword` 的落盘舍入（`REAL4` 必须按 float）、`fstp tbyte`/`fld xword` 的 10 字节常量，以及 PC=64 窗口（`start_11`/`__trandisp`/`_ldexp`/`_frexp`/`_fabs`/`__ceil_default`/`__floor_default`）都属于可能可见的差异面。`[已核]`（静态）/`[待核]`（运行期可见性）。

### 1.6 原型对 `fldcw` / `__ftol2*` / `fistp` 的验证

**render-math-audio**（`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/render-math-audio/REPORT.md`）：

- `sub_4B5A30`（0x4B5A30；本报告 47 对中的 1 对，save 0x4B5A68/set 0x4B5A7D/fistp 0x4B5A80/restore 0x4B5A8C）：报告明确 `fdiv` 在 `fldcw` 之前（除法按默认舍入），只有 `fistp` 用 RC=11；lowering 为 `q=d/1000.0; r=x87_fistp_qword_trunc(q)`；`fnstcw`/`fldcw`/恢复三条都消失；**没有 per-thread x87/控制字状态、没有 fenv/MXCSR**。
- `x87_fistp_qword_trunc` 合同：默认 masked、RC=11；NaN/越界返回 **0x8000000000000000**；报告测试 2.9→2、-2.9→-2、-0.999→0、1e30→0x8000…、NaN→0x8000…。
- 覆盖限制：只覆盖 **1 个** 47 对、1 个 `fistp`；`sub_4C1EA0`（本报告 10 对/20 fldcw）**未做**；3 个非成对 `fistp`、collapsed CRT 的 PC=64 窗口、`__trandisp`/`_ldexp`/`__ftol2` 都未覆盖。
- 结果：`100 checks, 0 failures`；`-ffp-contract=off`、无 fast-math、无 host `long double`；x87 全 SSA double。

**system-lib**（`.../prototype/system-lib/REPORT.md`）：

- `__ftol2_sse` 0x4E82C0：观察 `fstp qword [esp]; cvttsd2si eax,[esp]`（0x4E82D2/0x4E82D5）；host lowering 为 `int32_t lifted_ftol2_sse(double)`，用 `_mm_cvttsd_si32(_mm_set_sd(x))`，保留 32 位越界→0x80000000/NaN→0x80000000；30 值对照（2.5→2、-2.5→-2、2147483648.0→0x80000000）。
- 回退 `__ftol2`（0x4E82F6，x87，117 B）只按 32 位截断 stub；报告自述其真实返回 EDX:EAX 64 位、x87 语义未完整建模；越出 int32 属 C++ UB。本报告核对 `__ftol2` 实际有 `fistp qword` 0x4E8305 + `fild qword` 0x4E8309，依赖默认 RC=nearest 后修正，不是普通截断 cast（审查发现的“回退有 fnstcw/fldcw/fistp”在 fldcw 这一点上**不准确**：`__ftol2` 自身没有 fldcw/fnstcw；`fnstcw` 在 `__ftol2_sse_excpt` 0x4E82E8，且是掩码检查）。
- `__CIsqrt` / `_memset` / `operator new` 等按内建/宿主 helper；`__CIsqrt` 链跨调用 ZF 等已登记。
- 结果：`135 checks, 0 failures`；`__ftol2_sse` 的 30 值包含截断/越界/NaN 边界。未覆盖 47 对、collapsed PC=64、`__ftol2` 完整语义。

**与 §1.7 相容性**：两份报告的 lower 共同表明“**不保留 CW 状态，但把 47 个截断站点（以及 `__ftol2_sse` 的 cvttsd2si）降成显式截断转换/helper**”可行。这与 §1.7 的“默认 fenv（不模拟舍入模式）”**只有在把“不模拟舍入模式”理解为“不保留 per-thread CW/MXCSR 状态、但 47 个编译器截断序列显式实现为截断”时才相容**；原型没有验证 3 个非成对 `fistp`（依赖默认 nearest）、collapsed PC=64 窗口、非 SSE2 的 x87 fallback；因此不能把原型 100/0、135/0 当作“§1.7 文字已足够”的证据。

### 1.7 对方案 §1.7 的影响（只给事实/选项/影响，不裁决）

**1.7.1 “默认 fenv / 不模拟舍入模式/FP 异常标志”能覆盖什么、不能覆盖什么**

能覆盖（在默认路径、默认 CW/MXCSR 下）：

- 四则与 x87 主算术：PC=53 使 53 位尾数结果与 host double 一致（指数范围仍 80 位，见边界）；
- SSE/SSE2 算术与 `cvtsd2si` 在默认 MXCSR=0x1F80（RC=nearest、掩码全 1）下与 host 默认一致；
- 47 对截断序列的“设置/还原”**不需要保留状态**：识别设置→`fistp`→还原，把 `fistp` 降为截断转换即可；RC=向零只在 `fistp` 生效；
- 业务 `fnstsw` 的比较条件（C0/C2/C3）可由 C++ 比较/helper 生成，不需要真实状态字；
- 业务不读状态字低字节（异常标志），因此忽略 FP 异常标志在展开业务范围内没有消费者；
- CRT 数学快速路径的 `stmxcsr`/`fnstcw` 检查：若给 `stmxcsr`/`fnstcw` 固定返回默认（0x1F80/0x027F），或直接按默认路径 lower，就能进入与默认 fenv 相同的 SSE2 快速路径。

不能直接覆盖（必须在方案文字/合同里显式说明或另裁决）：

1. **47 个 `fistp` 的向零**：默认 RC=nearest 不能覆盖；需要显式截断转换/helper（`C++ cast` 或 `std::trunc` 的范围内等价性 + 越界/NaN 的 x86 不定值 helper）。
2. **3 个非成对 `fistp`（0x4E6B3E/0x4E6B94/0x4E6BEB）与 `__ftol2` 的初次取整**：依赖**默认 RC=nearest**；若“统一改成截断 cast”，这三处会错。它们说明“全部 `fistp` 一律截断”不是可用的通用规则。
3. **collapsed CRT 的 PC=64 窗口**：`start_11`（0x5061D0/0x5061D9）、`__trandisp1/2`（0x4F2572/0x4F25D9）、`_ldexp`/`_frexp`/`_fabs`（通过 `__ctrlfp`）、`__ceil_default`/`__floor_default`（0x4FA0C1/0x502D6F）都把 PC 改成 64（或 PC=64+RC 上/下）。默认 fenv 的 double 模型与这些窗口的 64 位尾数不等价；静态可达（`_ldexp` 有 `sub_4D9230` 调用点、`__CIfmod` 有 `sub_430BD0` 调用点；`start_11` 是 `__CIexp` 的 fast path 极端指数分支）。是否在游戏正常路径触发、是否产生可见差异，本报告未做 A/B `[待核]`。
4. **x87 80 位指数范围**：PC=53 只收窄尾数，不收窄指数；`1e200*1e200` 类中间值在 x87 有限、double 溢出；OBS 已列为边界。默认 fenv 模型不覆盖。
5. **`REAL4` 存储宽度**：`fstp dword` 1,209 处（展开）必须模型为 float 落盘；如果生成代码把内存中的 float 槽用 double 表示/比较会偏大；方案 §1.7 已说对象宽度，但实现合同需写死。
6. **`fstp tbyte`/`fld xword`**：32 条 80-bit 内存操作数（全 CRT）；若把这些 CRT helper 翻译而不是整体替换，需 80 位常量/NaN helper 语义；默认 fenv 不覆盖。
7. **FP 异常标志**：业务展开代码不读低字节；但 collapsed CRT 有 3 处 `fnstsw ax; and ax,0x20`（0x4F283C、0x4F2895、0x4F5C24，`__check_range_exit`/`cintrinexit`/`start_0`）和 fenv 例程 `__statfp`/`__clrfp` 读整个状态字；这些路径在默认 CW（掩码全 1）下提前退出/不进入（`cmp CW,0x27F` / `and ax,0x20` 于保存 CW），所以忽略异常标志在默认路径是安全的 `[推断]`；一旦模型进入非默认 CW 路径（PC=64 或 API 改了掩码），这些读就会成为可见行为。
8. **`IsProcessorFeaturePresent(10)` 的 guest 可见值**：展开启动代码 `sub_4F110F` 0x4F110F 与 `sub_4F1644` 0x4F1644 分别把 `[0x55F2E8]`/`[0x55F2E4]` 设为 `IsProcessorFeaturePresent(10)` 的返回值（PE 数据 0x51D578/0x51D57C 有这两个函数指针；它们没有直接 call，经 CRT init 表调用）；这两个全局决定走 SSE2 快速路径（=1）还是 x87 fallback（=0）。新 shim 必须自己决定返回值（不能依赖宿主：win x64 宿主 API 会返回 1，mac arm64 宿主会返回 0；且按本 session 的 shim 口径，所有 guest 可见 Win32 接口都由 shim 实现）。若报 0，guest 会走 `start_N`/`__trandisp` 等 PC=64 路径。`[已核]`（静态）；具体取值是方案/shim 的裁决项。
9. **NaN payload/符号/异常时序**：host SSE/NEON 与 x87 不同；默认 fenv 不覆盖；需显式裁决是否接受。

**1.7.2 为保留 `fistp`/`fldcw` 截断语义的机制选项**（不裁决）

| 机制 | 能保留什么 | 代价/风险 | win x64（MSVC ABI） | macOS arm64（AAPCS64） |
|---|---|---|---|---|
| A. 识别 47 个编译器截断序列，`fistp` 降为显式截断 helper；默认 `fistp` 降为就近取整 helper | 47 的向零 + 3 个非成对 `fistp` 的默认 nearest；无 per-thread CW | 需模式识别；47 的窗口内不能再出现别的 x87 指令（本二进制 47/47 满足）；helper 要含 x86 不定值/NaN 合同 | 可行；与原型采用方向一致 | 可行；但必须用 helper（host `(int64_t)` cast 在本机 arm64 饱和/NaN→0，不是 x86 不定值） |
| B. 逐站点 helper，按静态分析给 `fistp` 传 RC（47=trunc，3+`__ftol2`=nearest） | 同上；实现简单 | 需把 RC 归属到站点；不处理未识别的新序列 | 可行 | 可行 |
| C. per-thread x87 CW 状态 + 通用 `fldcw`/`fnstcw`/`fistp` 语义 | 全部 CW/RC/PC 行为（含 CRT PC=64；前提是实现其他状态语义） | 与 §1.7“默认 fenv”/§1.4“per-thread 临时状态”需要明确裁决；要维护 CW/状态字/top/tag，且跨函数/CRT helper 交互；工作量最大 | 可行（宿主无 x87，需要自己状态） | 可行（同样自己状态）；但 SSE/MMX 的 MXCSR 需另映射到宿主或另建状态 |
| D. host `fesetround`（在 47 站点切向零，再恢复） | 范围内四则/转换看起来与 RC 一致 | C++ 标准/编译器通常不保证 `fesetround` 与 FP 指令的顺序；`#pragma STDC FENV_ACCESS` 不被 clang 稳健支持；常量折叠/重排会吞掉；本机 arm64 小测出现一个表达式随 mode 变、另一个表达式不变；影响进程/线程全局；与“不模拟舍入状态”本意冲突 | 同样有 MSVC 重排/常量折叠风险 `[待核]` | 本机 `a*3` 随 mode 变、`1.0/three` 不变（O2，volatile 输入）；不宜作逐站点机制 |
| E. `std::trunc`/`nearbyint`/`lrint` 等标准函数 + 显式范围判断 | 语义清晰、可移植 | `(int)` 的越界/NaN 仍要自己判；`std::trunc` 本身返回 double，不是 x86 不定值 | 可用 | 可用；需自己保证 x86 不定值 |
| F. 用 `ldmxcsr` 改 MXCSR RC（对 SSE） | 只解决 SSE 的 RC，不解决 x87 `fistp` | x87 `fistp` 不受 MXCSR 影响；不是本 47 问题的机制 | 不适用（x87 无 host 实现） | 不适用 |
| G. 模拟 `IsProcessorFeaturePresent(10)` 为 1/A/B 方案 vs 0/C 方案 | 决定走 SSE2 还是 x87 fallback | 若报 0，会暴露 `start_N`/`__trandisp` 的 PC=64 与 `__load_CW`；若报 1，要保证 SSE2 内核（scalar/NEON/helper）数值一致 | 报 1 与 win x64 真机一致；报 0 也需实现 x87 路径 | 报 0 会把 mac 带入 x87 路径；报 1 需用 NEON/scalar 实现 SSE2 语义（本机 `<emmintrin.h>` 不可用） |

**1.7.3 两端的差别（事实）**

- **宿主没有 x87**：win x64 与 mac arm64 都没有 x87；guest x87 全部是 guest 侧 SSA/helper。`ldmxcsr`/`fldcw` 不能直接对宿主 x87 执行。
- **SSE/MMX intrinsics**：本机 Apple clang 17 / arm64 编译 `<emmintrin.h>`、`<mmintrin.h>` 直接 `#error "This header is only meant to be used on x86 and x64 architecture"`；win x64（clang-cl/MSVC）可用；mac 端 SSE2/MMX 必须用 NEON/scalar/中性 helper。SSE2 的算术/转换大多数是标量 double 语义，可逐指令 helper；但 NaN/异常标志/payload 可能不同。
- **整数转换**：本机 arm64：`(int)NaN=0`、`(int)1e30=0x7FFFFFFF`、`(int)-1e30=0x80000000`、`(long long)NaN=0`、`(long long)1e30=0x7FFFFFFFFFFFFFFF`（饱和）；x86 `cvttsd2si`/x87 `fistp`（掩码）对 NaN/越界为 0x80000000 / 0x8000000000000000（原型 system-lib 实测 `_mm_cvttsd_si32` 30 值；render 的 `fistp qword` helper 实测 1e30/NaN→0x8000…）。所以**不能**用宿主 C++ cast 代替 guest 的 `cvtt*`/`fistp`（尤其 mac arm64；win x64 也不应依赖 UB）。
- **FMA 收缩**：本机 clang 17 arm64 `-std=c++17 -O2` 默认对 `a*b+c` 生成 `fmadd/fmsub`（`fma.cpp` 测试 2 条）；加 `-ffp-contract=off` 后 0 条。必须显式给 `-ffp-contract=off`（clang/clang-cl）；MSVC 侧 `/fp:precise`/`/fp:fast` 的收缩行为需按工具链验证 `[待核]`，并建议检查生成汇编（不能只靠默认）。不要用 `-ffast-math`/`/fp:fast`。
- **`long double`**：本机 macOS arm64 `sizeof(long double)=8, LDBL_MANT_DIG=53, LDBL_MAX_EXP=1024`（与 double 相同）；MSVC x64 的 `long double` 也是 8 字节（文档口径；本报告未在 win x64 实测）。两端都不提供 80 位 host 类型；不要用 host `long double` 表示 guest 扩展值（Linux x86-64 会是 80 位，跨平台会分叉；且方案已说不用）。
- **`fesetround`/`fenv` 访问**：两端都有；但 host 编译器的优化/常量折叠风险相同；本机 arm64 的 `hostfp.cpp`（O2、`#pragma STDC FENV_ACCESS ON`）出现 `a*3` 随 mode 变而 `1.0/three` 不变的结果，说明不能假设编译器严格尊重 fenv。`[已核]`（本机 arm64；win x64 未测 `[待核]`）。
- **MXCSR vs FPCR**：win x64 宿主的 SSE 舍入在 MXCSR，mac arm64 在 FPCR；若未来要模拟 guest MXCSR（RC/掩码），需要两端不同的宿主接口；本报告建议（不裁决）默认路径不要触碰宿主 fenv，guest `stmxcsr`/`fnstcw` 用确定性默认值/helper，避免宿主状态（尤其 arm64 没有 MXCSR）成为隐变量。
- **shim 口径提醒**（lead 2026-12-17）：所有 guest 可见 Win32 接口都由 shim 实现，不透传宿主系统；因此 `IsProcessorFeaturePresent(10)` 的 guest 返回值和 CRT 的 fenv 例程（`__control87`/`__controlfp_s`/`__load_CW` 等）都应被视为 guest 代码/我们的模拟，而不是“宿主 Windows API 的行为”。本报告没有使用“宿主 Windows 复用系统 XXX”作为方案依据。

### 1.8 其它与浮点相关的「待确认」

- **`fldcw` 之后的 `fistp`**：47 对（见 §1.2/§1.3）；另有非成对 `fistp` 5 个（展开 3 + collapsed 2：0x4E8305 `__ftol2` qword、0x505CF5 `__set_statfp` dword）；这些**不受 47 对保护**。`[已核]`
- **`fstp` 精度**：展开 `fstp` 宽度：dword 1,209 / qword 40 / tbyte 4 / st(i) 221 / 无显式宽度 3,261；collapsed：dword 7 / qword 170 / xword 0 / st 46 / 其余 0（本报告 parse 口径）。`REAL4` 槽必须按 `float` 建模；`fstp qword` 的 80→64 舍入在“统一 double”下与 host double 一致（默认 PC=53 下），但 `fstp dword` 必须真的舍入到 float（不能把 float 槽升成 double 再比较）。`[已核]`
- **x87 比较写 EFLAGS**：`fnstsw`/`fstsw` 展开 362+2=364 / 72 函数；业务 `sub_*` 内 362 条 `fnstsw`；**`fcomi`/`fcomip`/`fucomi`/`fucomip` = 0**（展开与 collapsed 均 0）。比较结果通过 `fnstsw ax` → `test ah, imm` 或 `sahf` 写 EFLAGS；`fstsw` 1 条 `ax`（`fFMOD` 0x4E8CC8）与 1 条 `word ptr [ebp-0A0h]`（`__ffexpm1` 0x4F34F0）。业务函数中还使用 `fnstsw ax` 后 `fstp st(1)` 再 `test ah` 的形态（`fstp` 不改 EFLAGS）。`[已核]`
  - 掩码分布（展开，所有 `test ah` 指令）：`ah,41h` 168、`ah,5` 119、`ah,44h` 46、`ah,1` 39（合 372，部分函数有多个测试；`fnstsw` 总数 364）；collapsed：`ah,5` 14、`ah,0x41` 12、`ah,0x44` 10、`ah,ah` 4。**OBS 的“只有 41h×161 / 44h×46”不完整**；`5` 与 `1` 是存在且数量不小的条件码掩码。`[已核]`
  - “0 处相等比较”：本报告未能用掩码单独证明/推翻；`test ah,0x40`/`0x45` 不存在，且没有发现同一 `fnstsw` 后同时用 `41h`+`5`/`44h` 来隔离“C3=1,C0=0,C2=0”的序列（多掩码窗口扫描只命中一处 `test cl,1` 的假阳性，非 AH）。因此 OBS 的结论“可能成立”，但其静态证据（掩码只有 41/44）不成立；应逐函数按分支条件复核。`[已核]`（掩码）/`[待核]`（无相等比较的完整证明）。
- **FP 异常标志/状态字**：
  - 展开业务：`fnstsw` 全部在 `sub_*`，消费方式为 `test ah,...` 或 `sahf`；**没有**业务读取状态字低字节（异常标志）的证据（`test ah` 只触及 AH = 条件码/TOP 位；`sahf` 只用 AH）。`[已核]`
  - collapsed CRT：`__statfp` 0x505C9B `fnstsw word ptr [ebp-4]` 读完整状态字返回；`__clrfp` 0x505CAA 读后 `fnclex`；`__check_range_exit` 0x4F2895、`cintrinexit` 0x4F5C24、start_0 0x4F283C 用 `fnstsw ax; and ax,0x20` 读 PE（精度异常），但它们在读之前检查保存 CW 的掩码位（`cmp CW,0x27F` / `and ax,0x20` on CW），默认 CW（掩码全 1）下提前退出；`__raise_exc_ex` 0x5056C8 等还操作 [esi] 的 RC/PC 位（数学错误支持）。`[已核]`
  - 结论：**业务不读 FP 异常标志**；CRT 错误处理会读，但默认 fenv 下不触发（除非进入非默认 CW/PC=64 路径或 `__control87` 改了掩码）。忽略 FP 异常标志的方案在默认路径有依据，但需在方案中写清“异常标志不模拟”的可见边界（尤其 CRT 错误路径和 `fnstsw` 存状态的函数）。`[推断]`
- **fnsave/frstor**：collapsed `start_1` 0x4E81DD/0x4E81E9、`_usepowhlp` 0x4F3649/0x4F3654；这是保存/恢复整段 x87 状态（含 CW/栈/tag）的 CRT helper；若不做 per-thread x87 状态，需要把它们降成“保存/恢复局部 SSA 值”或按错误路径处理。`[已核]`（指令）
- **`__ftol2_sse_excpt`**：0x4E82DC 的 `fnstcw [esp]`（0x4E82E8）后 `and ax,7Fh; cmp ax,7Fh` 判断异常掩码是否全 1，分支到 `__ftol2_pentium4`/`__ftol2`（同一入口 0x4E82F6）；这解释了 48 个 `fnstcw` 中多出的 1 个。`[已核]`
- **`__ftol2_sse` 的 `[0x55F2E8]`**：`__sse2_available`；为 0 时跳 `__ftol2`（x87，0x4E82F6）。`[已核]`
- **CPU 特征 flag**：`sub_4F110F`/`sub_4F1644` 都写 `IsProcessorFeaturePresent(10)` 的返回值到 `[0x55F2E8]`/`[0x55F2E4]`；这两个函数无直接 call，PE 数据 0x51D578/0x51D57C 有函数指针（CRT init 表）；详见 §1.7 第 8 条。`[已核]`

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. `[待核]` **PC=64 窗口的运行期可见性**：`start_11`（`_exp` 极端指数）、`__trandisp1/2`（exp/fmod 的 x87 fallback）、`_ldexp`/`_frexp`/`_fabs`（`__ctrlfp` 0x133F）、`__ceil_default`/`__floor_default`（0x1B3F/0x173F）；哪些在正常游戏路径触发、结果与 double 模型差多少，需在 win x64 与 mac arm64 上运行同一函数级 harness 或游戏路径 A/B。静态可达性只到调用点（例：`sub_4D9230` → `_ldexp` 0x4D925F；`sub_430BD0` → `__CIfmod` 0x430C0F；`__CIexp` 7 个调用点走 fast path 还是 x87 需运行期 MXCSR/CW 值）。
2. `[待核]` **crash/异常路径的 fenv**：`__raise_exc_ex`/`__handle_exc`/`__except1/2`/`__87except`（数学错误支持）在默认 CW/默认 MXCSR 下是否完全不进；`__set_statfp`/`__statfp`/`__clrfp` 等 fenv API 是否被业务调用；需要运行期或控制流动态确认（本报告只做静态调用图/下界）。
3. `[待核]` **`IsProcessorFeaturePresent(10)` 在新 shim 里的返回值**（win x64 与 mac arm64 都要同一 guest 语义；不能依赖宿主）。该值选 1（SSE2 路径）还是 0（x87 fallback）会改变 FP 路径和是否需要模拟 PC=64；这是方案/shim 裁决项。
4. `[待核]` **win x64 的 MSVC 工具链 FMA/转换行为**：本报告 FMA/`fesetround`/cast 实测只有 macOS arm64（Apple clang 17）；win x64 需分别验证 clang-cl 的 `-ffp-contract=off` 与 MSVC `/fp:precise` 的收缩、MSVC 的 `(int64_t)`/`(int)` 越界/NaN 结果（不能假定与 x86 `cvtt*`/x87 `fistp` 相同）。
5. `[待核]` **x87 80 位指数值域/NaN payload/超越函数的真实可见差异**：本报告没有运行游戏 A/B；OBS 的离线数值实验也不能替代真实路径。`fsin/fcos/fpatan` 站点单列（ADR 边界）。
6. `[待核]` **`fctiw`-like?** 本二进制没有，但若新生成器复用通用 x87 lowering，`fldcw` 的所有值语义（含 `__control87` 任意参数）需要完整模型；本报告没有执行 `__control87`/`__ctrlfp` 的每个调用参数去证明它们不在运行期被业务触发（只静态看到直接调用/默认路径）。
7. `[待核]` **AGERC**：本报告按 context 不展开 AGERC；review-r3 记 AGERC collapsed 有 `__set_statfp`/`__control87`/`__statusfp` 等 fenv 例程；如新方案把 AGERC 纳入，需按同样口径再清点（本报告未做）。
8. `[待核]` **OBS 数值实验复跑**：`.tmp/irshape/x87/` 不在当前树；47 个 RC=向零的 x86 真机行为、PC=53/64/24 的差异、入口 CW=0x027F 都来自历史 OBS；本报告只重跑了静态站点/二进制解码，没有 x86 真机 harness。

---

## 3. 复跑命令与读数清单

> 以下命令均在 `/Users/nekosu/Documents/Projects/amayui-re` 执行，时间 2026-12-17（Asia/Shanghai）；均为只读（除 `.tmp/redesign-verify/fp-rounding/` 下的一次性脚本/产物）。

### 3.1 OBS / 需求

```bash
sed -n '884,930p' docs/03-emulator/observations.md
# OBS-20261114-14：PC=53 固定、142/17、47 or 0C00h、47 还原、47 个数值实验表

grep -n 'OBS-20261114-14\|PC=53\|0C00h\|47 处' data/requirements/*.md | head
# 01M7CHE9...（done ADR）、01M7FRY...（open M-lift-5）、01M7JN387...（open）、01M7CHE8...（done）

node tools/disasm.mjs --at --ea 0x4EE154 --lines 20
# __cinit：0x4EE159 检查 [0x52FDA0]，0x4EE174 间接 call；0x4EDB59 -> 0x4EE154

node tools/disasm.mjs --at --ea 0x52fda0 --bytes 8
# 0x52FDA0 = 0x004E7F38 (__fpmath)

node tools/disasm.mjs --at --ea 0x4F2525 --bytes 40
# __setdefaultprecision: push 0x30000 / push 0x10000 / call 0x506F28
```

### 3.2 本报告的一次性脚本（`.tmp/redesign-verify/fp-rounding/`）

```bash
# 1) 解析展开 .lst 的 CW 站点
python3 .tmp/redesign-verify/fp-rounding/lst-cw.py > .tmp/redesign-verify/fp-rounding/lst-cw.out
# 读数：fldcw 94 / fnstcw 48 / fstcw 0；17 函数；or eax,0C00h 47

# 2) 47 对配对 + 窗口检查
python3 .tmp/redesign-verify/fp-rounding/pair_cw.py > .tmp/redesign-verify/fp-rounding/pair-cw.out
# 读数：PAIR 47，OK=True 47，OK=False 0；unpaired fnstcw 0x4E82E8（__ftol2_sse_excpt）；
#       fldcw not part of pair 0；展开 or/fldenv/finit 0
#       （本报告另用脚本确认 47 个窗口内 call/jmp=0、非 fistp 的 x87/SSE=0）

# 3) COLLAPSED 按 PE 字节重解码
python3 .tmp/redesign-verify/fp-rounding/extract_collapsed.py
# collapsed.tsv：1,805 条（.text 内 1,519 条）

cd .tmp/redesign-verify/fp-rounding
clang -O2 -I/opt/homebrew/include capdis.c -L/opt/homebrew/lib -lcapstone -o capdis
clang -O2 -I/opt/homebrew/include capranges.c -L/opt/homebrew/lib -lcapstone -o capranges
./capranges ../../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE collapsed.tsv collapsed-dis.tsv
# 读数：entries 1805，instructions 60573，undecoded_bytes 1134，skipped_outside_text 286
```

### 3.3 关键读数

```bash
# collapsed CW/MXCSR
awk -F'\t' '$2=="fldcw"{n++} $2=="fnstcw"{m++} $2=="fnsave"{a++} $2=="frstor"{b++} $2=="fnclex"{c++} END{print n,m,a,b,c}' \
  .tmp/redesign-verify/fp-rounding/collapsed-dis.tsv
# 16 32 2 2 2
awk -F'\t' '$2=="ldmxcsr"{n++} $2=="stmxcsr"{m++} END{print n,m}' \
  .tmp/redesign-verify/fp-rounding/collapsed-dis.tsv
# 3 19

# 0x530508 / 默认 CW / PC=64 常量
node tools/disasm.mjs --at --ea 0x530508 --bytes 2        # 7F 02 -> 0x027F
node tools/disasm.mjs --at --ea 0x55ad10 --bytes 4        # 3F 1B 00 00 -> 0x1B3F
node tools/disasm.mjs --at --ea 0x55af00 --bytes 4        # 3F 17 00 00 -> 0x173F

# x87 比较掩码
grep -oE "test +ah, *[0-9A-Fa-f]+h?" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst | sort | uniq -c
# 168 test ah,41h / 119 test ah,5 / 46 test ah,44h / 39 test ah,1
grep -c "fnstsw" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 362
grep -c "fstsw"  corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst   # 2

# tbyte / fild qword / fistp qword（本报告 parser 结果）
# expanded tbyte 14（8 tbyte ptr + 6 fld tbyte_*）；collapsed xword 18（全 fld xword）
# expanded fild qword 0 / collapsed 1（0x4E8309 __ftol2）
# expanded fistp qword 39 / collapsed 1（0x4E8305 __ftol2）   ← PE 字节口径；旧 parser 按 .lst 文本会得 6（已过期）

# 非成对 fistp
grep -nE "fistp" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst | \
  grep -E "4E6B3E|4E6B94|4E6BEB"   # sub_4E6B20/4E6B70/4E6BD0 的 3 处
node tools/disasm.mjs --at --ea 0x4E6B20 --lines 30   # fld/fmul/fsub 0.5/fistp（无 fldcw）

# SSE/SSE2 统计（本报告脚本）
python3 - <<'PY'
rows=[]
for ln in open('.tmp/redesign-verify/fp-rounding/collapsed-dis.tsv'):
    p=ln.rstrip('\n').split('\t')
    if len(p)>=7 and ('xmm' in p[2] or p[1] in ('ldmxcsr','stmxcsr') or p[1]=='cvttsd2si'):
        rows.append((p[1],p[2],p[5]))
print(len(rows), len(set(r[2] for r in rows)))   # 1056 34
PY

# 原型结论（只读）
grep -n 'fldcw\|fistp\|__ftol2\|默认 fenv\|per-thread' \
  docs/05-redesign/2026-12-17-lift-plan-audit/prototype/render-math-audio/REPORT.md \
  docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/REPORT.md
```

### 3.4 本机（macOS arm64）宿主实验（不是产品构建）

```bash
cd .tmp/redesign-verify/fp-rounding
clang++ -std=c++17 -O2 -ffp-contract=off hostfp.cpp -o hostfp && ./hostfp
# sizeof(long double)=8 LDBL_MANT_DIG=53 LDBL_MAX_EXP=1024
# (int)NaN=0 / (int)1e30=0x7fffffff / (int)-1e30=0x80000000 / (ll)1e30=0x7fffffffffffffff
# a*3 nearest=1 towardzero=0.99999999999999988898；1/3 两者相同（O2 重排） 
clang++ -std=c++17 -O2 -S fma.cpp -o fma-default.s && grep -c 'fmadd\|fmsub' fma-default.s  # 2
clang++ -std=c++17 -O2 -ffp-contract=off -S fma.cpp -o fma-off.s && grep -c 'fmadd\|fmsub' fma-off.s  # 0
clang++ -std=c++17 -c sse.cpp -o /dev/null   # error: emmintrin.h only x86/x64
clang++ -std=c++17 -c mmx.cpp -o /dev/null   # error: mmintrin.h only x86/x64
```

---

## 4. 边界与未做

- **没有改任何 tracked 文件**；`git status --porcelain` 结束时应与开始一致（除 `.tmp/` 被 `.gitignore` 忽略）。本次只读 `docs/03-emulator/observations.md`、`docs/05-redesign/*`、两份原型 REPORT、`data/requirements/{01M7CHE9...,01M7FRY...,01M7JN387...,01M7CHE8...}.md`、`.lst`/PE 字节；没有改 corpus/data/docs/apps/tools，没有构建产品、没有跑全量测试/ctest、没有 commit、没有起子代理。
- 一次性脚本/产物都在 `.tmp/redesign-verify/fp-rounding/`：`lst-cw.py`、`pair_cw.py`、`analyze_cw.py`、`extract_collapsed.py`、`capdis.c`/`capranges.c`、`capdis`/`capranges`、`collapsed.tsv`、`collapsed-dis.tsv`、`all-text.tsv`、`pair-cw.out`、`lst-cw.out`、`hostfp.cpp`/`fma.cpp`/`sse.cpp`/`mmx.cpp` 及编译物。均不入库。
- **没有在 win x64 或 macOS arm64 上运行游戏/新翻译器**；没有 A/B 数值；没有复跑 OBS 的 x86-32 原生探针；没有研究 AGERC（按 context 延后）。本报告中的 `[推断]` 均已在各段标明；任何“可见/不可见”的数值结论只到静态/本机宿主实验层。
- 对方案的建议（只列需写进方案/需裁决，不替用户选）：
  1. 把 §1.7 的“不模拟舍入模式”写清为“不保留 per-thread CW/MXCSR 状态；47 个编译器截断站点按显式截断转换/helper lower；3 个非成对 `fistp` 与 `__ftol2` 的初次取整保持默认 nearest”；或明确选择“保留 CW 状态”的另一方案。
  2. 处理“PC=53 固定”的事实修正：collapsed CRT 在 `start_11`/`__trandisp`/`_ldexp`/`_frexp`/`_fabs`/`__ceil_default`/`__floor_default` 使用 PC=64；要么登记为显式偏差，要么把它们纳入精度模型；这对 ADR“四则保真”的前提很重要。
  3. 定义 guest 可见的 `IsProcessorFeaturePresent(10)`（及对应 CPU 特征 flag）和 fenv 例程的 shim 语义；两端一致、不依赖宿主。
  4. 定义 `fistp`/`cvttsd2si` 的 x86 不定值/NaN 边界 helper，并避免使用 host `(int)`/`(int64_t)` cast 直接替代（arm64 实测饱和）。
  5. 固定宿主 FP 编译合同（至少 `-ffp-contract=off`；禁止 fast-math；不用 host long double；两端 inspect asm）；并明确 `#pragma STDC FENV_ACCESS`/`fesetround` 不作为逐站点机制。
  6. 把 `.lst` 展开 + COLLAPSED 的 `fldcw`/`fnstcw` 计数（110/30、80、196/55）以及 32 条 tbyte/xword、3 个非成对 `fistp`、`fild qword`/`fistp qword` 的 collapsed 项补进审计/需求文字的“全量口径”，否则后续会重蹈“只数展开行”的遗漏。

---

**一句话给父级**：OBS 的 47 = 47 个 `or 0C00h` 设置站，94 `fldcw` = 47 设置 + 47 还原；在展开 `.lst` 里“全是编译器截断序列”成立，但按 PE 重解码 COLLAPSED 后还有 16 `fldcw`/32 `fnstcw` 及 **PC=64** 站点（`start_11`/`__trandisp`/`_ldexp` 等），所以“全 `.text`、PC 固定 53”不成立；§1.7 的“默认 fenv”只有在明确“无 per-thread CW 状态、47 站点显式截断、3 个非成对 `fistp` 保留默认 nearest、collapsed PC=64 窗口另裁决”后才与证据相容。
