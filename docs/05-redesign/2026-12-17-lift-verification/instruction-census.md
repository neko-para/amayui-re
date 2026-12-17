# instruction-census — 指令覆盖清点 / 「无法用 C++ 表达」边界核实（2026-12-17）

> **对象**：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F086…`，PE32 x86）及其只读语料
> `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`。**只读核实**；没有改 tracked 文件。
> **日期/机器**：2026-12-17（Asia/Shanghai），`/Users/nekosu/Documents/Projects/amayui-re`，`main`，commit `75ba08b72170c202ffb785e9649f5a5af0f8ee4f`。
> **标签口径**：`[已核]` = 本次机械读到/复算；`[推断]` = 从已核事实推出但未直接观测；`[待核]` = 没核到或需要别的设备/运行期。
> **复跑命令**：见 §3 的 C1–C4；本报告所有计数都由这些命令在该日期、该工作树重跑得到。
> **AGERC**：按本轮口径不展开；本报告只统计 AGE.EXE。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| 指令清点是否要补 COLLAPSED | **必须**；`.lst` 展开漏 60,859 条（AGE）；审计口径正确 | C1：1,805 个 COLLAPSED（1,683 FUNCTION + 122 CHUNK）/175,141 字节；按 PE 字节重解码 60,859 条；`disasm-fn.mjs summary` 同样报 1,805/175,141 |
| 展开总数是否 = 审计 298,008 | **不一致**：本次 `.text` 298,269 + `poly` 6 = **298,275**，比审计多 **267**；同一 136 助记符集合、同一批关键族系数的都不变 | C1+C2；审计榜单中 `mov +200 / push +52 / call +2 / cmp +3 / add +5 / retn +3`（合计 265），总差 267；见 §1.3.1 |
| 非 A 规模是否「小集合」 | **是**：非 A 合并 22,812 条 = 359,134 的 **6.35%**、1,039 个函数组；145 个完整助记符形式（含 `rep/lock` 形式）；没有发现「无法表达」的指令类型，D 类只有 `int 3` | C2；A 336,322 / B 22,791 / C 19,679 / D 15（真实 1）；x87/SSE/MMX 已占非 A 的大头 |
| 审计 §2.5 的 x87/SSE/MMX/fldcw/cpuid/rdtsc/int3/pause 读数 | **全部可复现**（按审计同口径）；另有 1 处 tbyte/xword 计数需要补全 | C1+C2：x87 18,675/482；算术+超越 4,818/247；扩展精度候选 177；SSE 1,056/34；MXCSR 22；MMX 950/28；fldcw 94/16；cpuid 1；rdtsc 0 展开/1 collapsed；int 3 1 展开（+14 个 collapsed padding）；pause 3 展开/4 collapsed |
| 审计 §2.5 还有哪些不一致/遗漏 | **`tbyte`**：仅展开 `tbyte ptr` 是 8 条/3 函数；展开全部 tbyte 操作数 **14/9**；collapsed 另有 **18 条 `fld xword` / 11 函数**；**全量 32 条/20 函数**。另审计「并集 221」含数据误译，本次 stop 口径是 209 base/214 full | C1+C2；`.data` 里 `tbyte_5304D0 dt NaN` / `tbyte_533E90 dt +Inf` / `tbyte_533E9A dt -Inf`；collapsed `xword` 在 `start_0..5`/`__set_statfp`/`__fload*`/`_acos`/`__ffexpm1`；见 §1.3.1、§1.6 |
| E 类是否也被「展开 only」口径误导 | **是**：审计的 `fs:0` 2,293/706、`__alloca_probe*` 39/22 都是**展开 only**；全量是 `E_seh` 2,332/722、`E_probe` 49/31（与 stack-forms 一致）；`E_eh` 也从 758/576（展开）变为 1,072/788（宽口径） | §1.2.2 的两种口径 E 表；C2 写 `e-classes.tsv`；E_probe = 38 `__alloca_probe_16` + 11 `__alloca_probe` |
| collapsed 的 60,859 是否精确 | **按「遇不可解码字节即停」口径精确复现**；但这是下界：允许跳 1 字节重同步后是 **61,271**（+412，全部在 `_memcpy`/`_memcpy_0`） | C1+C3；stop：未解码 1,134 字节 = 2×567；resync：未解码 4 字节；extra 只落 `_memcpy_0`(207)/`_memcpy`(205) |
| 审计未列但实际出现的助记符 | 任务点名的 `cmpxchg8b`、`enter`、`pushad/popad`、`ud2`、`bound`、`into`、`salc`、`xgetbv`、fence、`movnt*`、`prefetch*`、`fxsave/fxrstor` 均 **0**；`xadd`/`xchg`/`cmove`/`xlatb`/`leave` 以及 collapsed 的 `xchg 62 / leave 350 / rcr 10 / pushfd 2 / fnclex 2` 等确实存在 | C1+C2；逐项见 §1.4；完整表 `instruction-census/mnemonic-table.tsv` |
| 「隐式 flags 跨函数」的 `__CIsqrt` 链 | **实锤**：`0x4E7F70(__CIsqrt) → 0x4F2808(__checkTOS_withFB) → 0x4E7F8D(start_0)`；`cmp` 在 `0x4F2811`，ZF 经 `ret` 带出，`je` 在 `0x4E7F96` 消费；中间 `push/wait/fnstcw/mov` 不改 flags | C1 / `disasm.mjs --at`；逐指令见 §1.5 |
| x87→double 的影响面 | 482 个函数/18,675 条（展开）；177 个「算术≥2+落 fst/fstp 内存」候选、200 个「算术+fst/fstp」、54 个「算术+比较」；80 位内存操作数 **32 条**（展开 14 + collapsed 18）全在 CRT 数学/NaN helper，无业务级 10 字节对象；需显式偏差登记 | C2；定义与计数见 §1.6；原型实测偏差见审计/prototype |
| win x64 与 macOS arm64 | 本清点本身与宿主平台无关（x86-32 指令静态计数）；但**这些 helper/内建在 ARM64 宿主上的可用性未验证**——审计原型全是 win64，macOS arm64 仍是 `[待核]` | 见 §2；用户 2026-12-17 更正：两平台同等重要 |
| 结论 | 指令覆盖可以进入方案 §3.2 的 helper/abort 边界清单；仍需裁决/验证的是**浮点语义取舍、跨函数 flags 契约、CRT 整体替换范围、collapsed 精确解码、两平台 helper 验证**，不是「指令不可表达」 | 见 §1.7–§1.8、§2 |

---

## 1. 逐项核实

### 1.1 全量清点（展开 + COLLAPSED 重解码）

#### 1.1.1 命令与口径

- **C1** `python3 .tmp/redesign-verify/instruction-census/census.py`
  - 解析 `.lst`：只把「去掉 `lock/rep…` 前缀后、body 首 token 为 `[a-z][a-z0-9]*`」的行当指令；跳过 `;` 注释、label、`proc/endp`、`ends/segment`、 equate、`db/dd/dw/dq/dt` 数据行与数据续行；`.data`/`.seg002` 里不产生指令（本次把 `.data` 中 948 行 `offset ...`/`text "..."` 数据续行识别并排除）。
  - 对 1,805 个 `COLLAPSED` 条目，按 EA + 长度经 PE 节表取原始字节，用 `/opt/homebrew/lib/libcapstone.dylib`（5.0.9）x86-32 线性反解码；**主口径 =「一个区间从起点解码，遇第一个不可解码字节即停」**（不跳字节重同步）。该口径正好复现审计的 60,859/1,134，故下文称「审计口径」`[已核]`。
  - **collapsed 解码范围**：全部 1,805 个条目进入循环，含 **1,683 FUNCTION + 122 CHUNK**（不是只扫 FUNCTION）；60,859 = FUNCTION 59,415 条 + CHUNK 1,444 条；122 个 CHUNK 条目每个都至少解出 1 条（owner 名 108 个，因同一 owner 可有多个 CHUNK）。这与交叉复核的 collapsed `_CxxThrowException` 86 条一致。
  - 函数归属：`proc near` → proc 名；`START OF FUNCTION CHUNK FOR owner` → owner；无 proc 的 label-only CRT 代码 → 最近 label；collapsed 条目 → 声明里的 FUNCTION/CHUNK 名（chunk 取 owner）。该归属下 x87 的 482 个函数可复现。
- **C2** `python3 .tmp/redesign-verify/instruction-census/analyze.py`
  - 读 `census_raw.json`，按 §1.2 的 A/B/C/D/E 标签分类，写 `census_summary.json`、`mnemonic-table.tsv`。
- **C3** `python3 .tmp/redesign-verify/instruction-census/resync.py`
  - 只用于量化「遇坏字节即停」漏掉多少：允许跳过 1 个不可解码字节后继续，得到 collapsed 上界。
- **C4** `node tools/disasm-fn.mjs summary` / `node tools/disasm.mjs --stats` / `node tools/disasm.mjs --at --ea …`

#### 1.1.2 总量读数

| 口径 | 条数 | 说明 |
|---|---:|---|
| `.lst` 展开、`.text` | 298,269 | 与审计集合一致的 136 个助记符 |
| `.lst` 展开、`poly` | 6 | 3 个 `add esp,4` + 3 个 `jmp SwitchToThread`；审计的 `jmp 5,984` 只有算上它才能对上（见 §1.3.1） |
| **展开代码合计** | **298,275** | 本次独立读数；审计报 298,008，差 **+267** |
| `.lst` 展开全部段（含 `.data` 误认的数据行） | 299,223 | `.data` 的 948 行是数据续行，不是指令；已排除 |
| COLLAPSED、审计口径（遇坏字节即停） | **60,859** | 1,805 个区间；未解码 1,134 字节 = `_memcpy` 0x4E74B0 / `_memcpy_0` 0x4E78E0 各 567 字节 |
| **总计（展开 + collapsed，审计口径）** | **359,134** | 298,275 + 60,859 |
| COLLAPSED、resync 上界 | 61,271 | 比审计口径多 412 条；仅落在 `_memcpy_0`(207) 与 `_memcpy`(205)；未解码只剩 4 字节 |
| 总计（resync 上界） | 359,546 | 412 条 extra 里没有 x87/SSE/MMX/lock；有 `rep movsd` 8、`std` 8、`cld` 9，另有 `in` 2/`sal` 1/`pushal` 1/`int3` 1 的数据误译 |

**`disasm-fn.mjs summary` 对照**（C4，2026-12-17）：`折叠块 1805 个块 / 声明 175141 字节`，与本次 1,805 条目/175,141 字节一致；`disasm.mjs --stats` 显示 `.lst` 530,297 行、`.text` 0x401000–0x51c600、`.data` 0x51d000 起，均与解析结果一致。

#### 1.1.3 展开总数不一致的证据（见 §1.3.1 详述）

- 本报告 C1+C2 的 `.text`+`poly` = 298,275；审计 §2.5 写 298,008。
- 用审计自己给出的 top 表逐项对比（这次把 `poly` 也算进展开代码，因为审计的 `jmp 5,984` 与 `.text`+`poly` 相等）：

| 助记符 | 本次 | 审计 | 差 |
|---|---:|---:|---:|
| mov | 100,086 | 99,886 | +200 |
| push | 45,413 | 45,361 | +52 |
| call | 20,491 | 20,489 | +2 |
| cmp | 10,879 | 10,876 | +3 |
| add | 10,640 | 10,635 | +5 |
| retn | 5,589 | 5,586 | +3 |
| jmp | 5,984 | 5,984 | 0 |
| 其余 34 个已列项 | — | — | 0（逐项相等） |

合计差 +265；总条数差 +267（剩余 2 条落在未列项）。这些差额集中在**注释里含 `<`/`>` 的真实指令**（本次 `.text` 共 297 行，例如 `0x407BEA: mov dword ptr [esi], offset ??_7?$Stack@H@@6B@ ; const Stack<int>::vftable`）。`[推断]` 审计的一次性解析器把含 `<...>` 的行当成结构体初始化而过度跳过，同时覆盖了 `.text`+`poly`；其脚本未入库，不能直接复跑确认。**结论**：298,008 少算；不改动任何族系计数（x87 等均按本报告 C1 的 298,275 也精确复现）。代表 EA：`0x407BEA`。

#### 1.1.4 COLLAPSED 未解码字节与 `_memcpy`

- stop 口径未解码：`0x4E75DA..0x4E7811`（`_memcpy` 内剩余 567 字节）、`0x4E7A0A..0x4E7C41`（`_memcpy_0` 内剩余 567 字节）；起始字节为 `0x8f`，使线性解码停止。`[已核]`
- resync 口径证明这 1,134 字节后面确有可解码代码（+412 条），且 `_memcpy` 的 string/DF 路径相关指令（`rep movsd`、`std`、`cld`）就在其中。因此：**60,859 是审计口径下的下界，不是严谨 CFG 覆盖数**；对 `_memcpy`/`_memcpy_0` 需要按 CFG/数据边界单独 decode（`[待核]`）。本报告后续族系计数仍按审计 stop 口径，以便逐项对上审计；resync 额外 412 条不含 x87/SSE/MMX/lock，不影响主要结论。
- 未解码或 resync 额外出现的 `in`(2)/`sal`(1)/`pushal`(1)/`int3`(1) 均落在 `_memcpy` 的数据/填充区，是数据误译，不是真实指令（[已核] 位置在 `_memcpy`/`_memcpy_0` 内；与审计 §1.2 对 AGERC `in`/`aam` 的警告同型）。

---

### 1.2 mnemonic 分类（方案 §1.8 口径）

#### 1.2.1 分类定义

- **A**：可直接用低层 C++ 表达式/低层控制流表达（普通整数/位运算/比较/条件执行/单条访存/`lea`/分支；包括用 host ABI 直接表达的 `call/ret/jmp/push/pop` 等——这些同时带 E 标签）。
- **B**：需要 helper 或平台内建（x87、SSE/SSE2、MMX、位扫描/bswap 类、`div/idiv`、`rep`/字符串、原子/`lock`、`cpuid/rdtsc/pause`、`xlatb`、flags helper 等）。
- **C**：需要 per-thread/临时状态（x87 栈/控制字/80 位中间精度、MXCSR、DF/跨函数隐式 flags；本报告把 x87 全部标 B+C，MXCSR 标 B+C，DF 指令 `std/cld` 标 C-only）。**注意**：这是「按字面 lowering」的状态需求；若按方案把 x87 全部 SSA 化成 double，C 的大部分可消失，剩下的是控制字/状态/显式契约（见 §1.6、§1.8）。跨函数 ZF 链不在助记符层重复标 C，见 §1.5。
- **D**：不支持/abort 边界（`int 3`；collapsed 的 14 个 `int3` 是尾部 `0xCC` padding，不是真实 trap）。没有发现 `ud2`、`bound`、`into`、`salc` 等。
- **E**（正交，可与 A/B/C 交叉）：控制流/ABI/异常/栈形态：`call/jmp/ret/jcc`、`push/pop/leave`、`fs:0` SEH、`__alloca_probe`、EH helper 调用等。
- **重要**：A = 「不含 B/C/D」的补集；B/C 可重叠（x87 同时 B+C）；函数数按「不同 fn 名（proc/chunk owner/label-only 最近 label）」计，函数可同时含 A 和非 A，**各类函数数不可相加**。

#### 1.2.2 类别计数（C2，2026-12-17）

| 类 | 合并指令数 | 函数组数 | 展开（指令/函数） | collapsed（指令/函数） | 代表 EA / 说明 |
|---|---:|---:|---:|---:|---|
| A | 336,322 | 5,564 | 277,944 / 3,888 | 58,378 / 1,680 | `0x401000`；含控制流/栈形式（E 另计） |
| B | 22,791 | 1,023 | 20,330 / 688 | 2,461 / 335 | `0x403543`（fild）；x87/SSE/MMX/字符串/原子/特殊 |
| C | 19,679 | 596 | 18,675 / 482 | 1,004 / 114 | `0x403543`；x87 + MXCSR + DF |
| D | 15（真实 1） | 15 | 1 / 1 | 14 / 14（padding） | 真实 `0x4EF312`（int 3）；padding 首 `0x4E6DF2` |
| **非 A 并集（B∪C∪D）** | **22,812（6.35%）** | **1,039** | **20,331（6.82%） / 689** | **2,481（4.08%） / 350** | — |
| B∩C | 19,673 | — | 18,675 | 998 | 全部 x87（18,675 展开 + 976 collapsed）+ MXCSR 22 |
| B-only | 3,118 | — | 1,655 | 1,463 | SSE/MMX/字符串/原子/特殊/除/位测试等 |
| C-only | 6 | — | 0 | 6 | `std` 1 + `cld` 5（DF 状态） |

**E（正交；两种口径必须分开看）**。E 与 A/B/C 交叉，不参与 A 的补集计算：

| E 类 | 展开 only（指令/函数组） | 展开 + collapsed 重解码（指令/函数组） | collapsed 增量（指令/函数组） |
|---|---:|---:|---:|
| E_ctrl（`call/jmp/ret/jcc`） | 49,703 / 3,884 | 64,498 / 5,559 | 14,795 / 1,679 |
| E_stack（`push/pop/leave/pushfd` 等） | 59,658 / 3,459 | 71,884 / 4,647 | 12,226 / 1,189 |
| E_seh（`fs:0` / `fs:[0]`） | 2,293 / 706 | **2,332 / 722** | 39 / 16 |
| E_probe（**直接 `call`** 到 `__alloca_probe` / `__alloca_probe_16`） | **39 / 22** | **49 / 31** | 10 / 9 |
| E_eh（目标名匹配 `CxxFrameHandler` / `CxxThrowException` / `except_handler` / `EH_prolog` / `RtlUnwind`，含 `jmp`） | 758 / 576 | **1,072 / 788** | 314 / 212 |

- E_probe 的定义与核对：展开 29 条 `__alloca_probe_16` + 10 条 `__alloca_probe` = 39；collapsed 9 条 `__alloca_probe_16` + 1 条 `__alloca_probe`（`0x504639`，`__write_nolock`）= 10；合计 49（38 + 11），函数组 22 + 9 = 31。`__alloca_probe_16` 内部的 `0x4eeb31`/`0x4eeb47` 是 `jmp 0x4e7480`，不是 call site，不计入 E_probe。**与 `stack-forms` 的 49/31 一致。**
- E_seh 的 collapsed 39 条是 `fs:[0]`（capstone 写法）；展开是 IDA 的 `large fs:0`。审计的 2,293/706 是**展开 only**，全量是 2,332/722。
- E_eh 的 collapsed 314 条主要由 `__EH_prolog3` 91、`_CxxThrowException(x,x)` 86、`___CxxFrameHandler3` 78（jmp）、`__SEH_prolog4` 38、`__EH_prolog3_catch` 11、`___InternalCxxFrameHandler` 3、`j_RtlUnwind` 3、`__EH_prolog3_GS` 3、`__EH_prolog3_catch_GS` 1 构成；展开的 758 是 `jmp ___CxxFrameHandler3` 466 + `call __CxxThrowException@8` 288 + `call __EH_prolog3` 4。若把 `__SEH_prolog4` 与 `___InternalCxxFrameHandler` 从「C++ EH helper」里剔除，collapse+展开是 1,031/749；本表用宽口径（与上一版报告正则一致）。审计 §2.2 的 `110 个 __EH_prolog3*` 与这里的 `4 展开 + 106 collapsed` 对得上（91+11+3+1=106）。

> 跨函数 flags 链（§1.5）是**函数/EA 级**实例，未计入上表的助记符级 C；若把该契约的「返回 EFLAGS」也算 C，`__checkTOS_withFB` 等应再计入（本表 C 函数数 596 不含它）。

#### 1.2.3 非 A 的完整助记符集合（不能只报簇）

以下按「完整助记符（含 `rep/lock` 形式）」列出，`name(展开+col)`；完整计数/前缀拆分见 `instruction-census/mnemonic-table.tsv`（214 个完整形式 / 209 个 base 名，含 A 与 B/C/D）。

- **B-only（81）**：
  `rep movsd(267+14)`, `idiv(267+12)`, `movq(198+40)`, `lock xadd(20+109)`, `movlpd(0+124)`, `movd(78+41)`, `movsd(12+100)`, `div(65+42)`, `mulsd(0+104)`, `pand(102+1)`, `addsd(0+99)`, `psrlw(94+0)`, `movapd(0+81)`, `lock cmpxchg(0+78)`, `mulpd(0+76)`, `paddw(74+0)`, `subsd(0+74)`, `xchg(6+62)`, `pmullw(62+0)`, `psllw(60+0)`, `psraw(50+0)`, `pxor(40+4)`, `punpcklbw(42+0)`, `addpd(0+39)`, `andpd(0+39)`, `por(38+0)`, `psubw(36+0)`, `psrlq(6+29)`, `rep stosd(31+4)`, `pextrw(0+32)`, `movdqa(0+30)`, `emms(28+0)`, `pshufd(0+25)`, `psllq(0+24)`, `stosd(18+6)`, `xorpd(0+18)`, `orpd(0+16)`, `shld(13+2)`, `unpcklpd(0+15)`, `packuswb(14+0)`, `sahf(1+12)`, `pinsrw(0+10)`, `divsd(0+8)`, `paddusw(8+0)`, `pcmpeqd(0+8)`, `psubsw(8+0)`, `subpd(0+8)`, `comisd(0+7)`, `pandn(6+1)`, `pause(3+4)`, `pmovmskb(0+7)`, `psubd(0+7)`, `pcmpeqw(6+0)`, `unpckhpd(0+6)`, `cvtsd2si(0+3)`, `shufpd(0+3)`, `sqrtsd(0+3)`, `ucomisd(0+3)`, `xlatb(0+3)`, `bt(0+2)`, `bts(0+2)`, `cmpeqsd(0+2)`, `cmpltpd(0+2)`, `cmpnlepd(0+2)`, `lock or(0+2)`, `repne scasb(0+2)`, `shrd(0+2)`, `andnpd(0+1)`, `cmpltsd(0+1)`, `cmpneqpd(0+1)`, `cpuid(1+0)`, `cvtdq2pd(0+1)`, `cvtsi2sd(0+1)`, `cvttsd2si(0+1)`, `lock and(0+1)`, `movsw(0+1)`, `paddq(0+1)`, `pmaxsw(0+1)`, `psubq(0+1)`, `rdtsc(0+1)`, `rep stosw(1+0)`.
- **B+C（59）**（全部 x87 + 2 条 MXCSR）：
  `fstp(4735+223)`, `fld(4514+243)`, `fmul(1630+24)`, `fst(1558+25)`, `fadd(1055+38)`, `fild(934+28)`, `fxch(707+24)`, `fsub(525+9)`, `faddp(430+5)`, `fnstsw(362+62)`, `fldz(294+44)`, `fmulp(283+3)`, `fdiv(207+4)`, `fld1(185+15)`, `fcom(147+13)`, `fsubp(155+1)`, `fcomp(129+18)`, `fldcw(94+16)`, `fsubrp(82+0)`, `fnstcw(48+32)`, `fchs(61+13)`, `fiadd(72+0)`, `fsubr(59+6)`, `fidiv(59+3)`, `fcompp(56+4)`, `wait(7+53)`, `fistp(50+2)`, `fimul(50+0)`, `fdivp(42+6)`, `fabs(31+7)`, `fdivr(29+3)`, `fdivrp(28+1)`, `fucompp(18+8)`, `stmxcsr(0+19)`, `fucomp(11+2)`, `fisub(8+0)`, `frndint(0+7)`, `fscale(1+5)`, `fyl2x(3+2)`, `fcos(2+2)`, `fpatan(2+2)`, `ftst(1+3)`, `fldln2(2+1)`, `fsin(1+2)`, `fxam(0+3)`, `ldmxcsr(0+3)`, `f2xm1(0+2)`, `fidivr(2+0)`, `fldpi(0+2)`, `fnclex(0+2)`, `fnsave(0+2)`, `fprem1(0+2)`, `frstor(0+2)`, `fsqrt(0+2)`, `fstsw(2+0)`, `fldl2e(1+0)`, `fldlg2(1+0)`, `fprem(1+0)`, `fucom(1+0)`.
- **C-only（2）**：`cld(0+5)`（0x4E709D 等，EH handler/`_strrchr`）、`std(0+1)`（0x506A49 `_strrchr`）。
- **D（2）**：`int(1+0)`（0x4EF312，真实 trap）、`int3(0+14)`（全部在 collapsed 区间末尾、原始字节 `0xCC`，是 padding；不是 trap）。
- **B+E_stack（1）**：`pushfd(0+2)`（`___report_gsfailure`/`__call_reportfault`）。

> **别名说明**：展开是 IDA 名、collapsed 是 capstone 名，因此 `retn`↔`ret`、`jz`↔`je`、`jnz`↔`jne`、`jnb`↔`jae`、`setz`↔`sete`、`setnz`↔`setne`、`int`+`3`↔`int3` 在并集中是两种写法；上述「完整形式」按 decoder 名分列，语义上同类。`and/or` 只因为 `lock and/lock or` 才进入 B；裸 `and/or` 是 A。

---

### 1.3 审计 §2.5 读数逐项核对

#### 1.3.1 差异表

| 审计 §2.5 项目 | 审计读数 | 本次独立结果 | 判定 |
|---|---:|---:|---|
| 展开指令行（AGE） | 298,008 | **298,275**（`.text` 298,269 + `poly` 6） | **不一致，+267**；见 §1.1.3。族系计数不受影响 |
| collapsed 指令 | 60,859 | **60,859**（stop 口径；resync 61,271） | 一致（口径依赖；stop 是下界） |
| 未解码字节 | 1,134 | 1,134（2×567，`_memcpy`/`_memcpy_0`） | 一致 |
| x87 展开 | 18,675 / 482 函数 | **18,675 / 482** | 一致 |
| x87 算术+超越 | 4,818 / 247 | **4,818 / 247** | 一致（集合：`fadd/fmul/fsub/fdiv/.../fiadd/.../fsin/fcos/fpatan/fyl2x/fprem/fscale/fsqrt/fabs/fchs`） |
| 扩展精度候选 | 177 | **177**（算术≥2 + `fst/fstp` 落内存）；算术+落内存 200；算术+比较 54 | 一致（用 `fst/fstp` 才算 177；含 `fist/fistp` 会是 179） |
| `tbyte` | 8 / 3 funcs | **展开 8/3**（仅 `tbyte ptr`）；展开全部 tbyte **14/9**；collapsed 另 **18/11**（`fld xword`）；**全量 32/20** | 部分一致；审计只数了展开的 `tbyte ptr`，漏 6 条展开符号型与 18 条 collapsed xword |
| SSE 展开 | 0 | **0** | 一致（`movsd` 展开是字符串，不是 SSE） |
| SSE collapsed | 1,056 / 34 | **1,056 / 34**（含 MXCSR；不含 MXCSR 是 1,034 / 25） | 一致 |
| MXCSR | 22 | **22**（stmxcsr 19 / ldmxcsr 3；18 函数） | 一致 |
| MMX | 950 / 28 | **950 / 28**（全展开 `sub_*`；collapsed 0；3DNow 0） | 一致 |
| `fldcw` | 94 / 16 | **94 / 16** 展开；collapsed 16 / 14 | 一致（展开）；collapsed 是补出的 CRT 部分 |
| `cpuid` | 1 | **1**（0x43AC37 `sub_43AC00`）；collapsed 0 | 一致 |
| `rdtsc` | 0 | **0 展开 / 1 collapsed**（0x512626，Concurrency UMS） | 一致 |
| `int 3` | 1 | **1 展开**（0x4EF312）；collapsed `int3` 14 条全是 padding | 一致 |
| `pause` | 3 | **3 展开 / 4 collapsed** | 一致 |
| 无 `sysenter/syscall`、`in/out`、`hlt/cli/sti`、`fxsave/fxrstor`、fence、`bswap/bsf/popcnt/lzcnt/tzcnt`；无 8/16 位 `div` | 0 | **stop 口径全部 0**（resync 下 `in`/`sal` 只在 `_memcpy` 数据区出现 2/1 次；`div/idiv` 全部 32 位） | 一致 |
| `lock cmpxchg` 78 / `lock xadd` 109 / `lock or` 2 / `lock and` 1；展开 `lock xadd` 20 | 见 §2.3 | **全部一致**：collapsed `lock` 190 = 109+78+2+1；展开 `lock` 20 全 `lock xadd` | 一致 |
| `rep` 展开 300（AGE） | 见 review-r3 §2.3（其中 88 是 AGERC 的展开数，不属于本 slice） | 展开 300（267 movsd+31 stosd+1 stosw+1 retn）；collapsed 20 = rep movsd 14 + rep stosd 4 + repne scasb 2 | 一致 |
| `__CI*` 97 / `__ftol2*` 388 | 见 §2.5 | **97**（8 个 helper：CIsqrt 35/CIsin 15/CIlog 13/CIcos 11/CIatan 11/CIexp 7/CIpow 4/CIfmod 1）；**388**（ftol2_sse 386 + ftol2 2） | 一致 |
| `fs:0`（E_seh） | 2,293 / 706 | 展开 2,293 / 706；**+collapsed 39 / 16 = 2,332 / 722** | **审计是展开 only**；全量见 §1.2.2 |
| `__alloca_probe*`（E_probe） | 39 / 22 | 展开 39 / 22；**+collapsed 10 / 9 = 49 / 31**（38 `_16` + 11 `__alloca_probe`） | **审计 39 / 22 是展开 only；全量 49 / 31，与 stack-forms 一致** |
| 展开函数组数 | 3,912 | **3,901**（本报告归属法）；collapsed 1,680；并集 5,577 | 小差 11，函数归属法差异；不影响指令/族系读数 |
| 展开+collapsed 助记符并集 | 221（含 data 误译） | **209 base / 214 full**（stop 口径；无 `in/aam`） | 不同口径，不能直接比；审计的 221 含数据误译 |

#### 1.3.2 附加读数（审计未逐条给/需要补）

- **x87 函数数**：展开 482、算术 247；collapsed x87 976 / 109，算术 138 / 44。总 x87（展开+collapsed）19,651 / 591（按函数名并集）。[已核]
- **`fnstsw`**：展开 362 / 71 函数组（审计写 72；差 1 为归组法）；collapsed 62 / 29。**`fnstcw`**：展开 48 / 17（审计 17）、collapsed 32 / 29。**`fldcw`**：全部 94 条展开都能在同一函数前 40 条内找到 `fnstcw` + `or ...,0C00h`（92 条在 12 条窗口内）；展开中调用/跳转到 `control87/controlfp/statusfp/clearfp/fpreset/__ctrlfp` 等 fenv 例程 = **0**。所以审计「`fldcw` 全是编译器截断序列、没有用户级精度/舍入控制」在展开 AGE 上成立。[已核]
- **`tbyte`/`xword` 细节**：展开 8 条 `tbyte ptr` 操作数在 `__tosnan1`/`__tosnan2`/`__nan2`（3 个 CRT NaN helper）；额外 6 条 `fld tbyte_...` 加载 `.data` 的 10 字节常量（`tbyte_5304D0 dt NaN`、`tbyte_533E90 dt +Inf`、`tbyte_533E9A dt -Inf`），分布在 `__rtindfnpop`/`_rtfor0toneg`/`_rtforln0`/`__rtforexpinf`/`__rtinfnpopse` 等 CRT label-only 函数，展开合计 **14 条/9 函数**。collapsed 另有 **18 条 `fld xword` / 11 函数**（capstone 对 80 位内存操作数的写法）：`__set_statfp` 3、`start_1` 2、`start_2` 2、`start_3` 2、`start_4` 2、`__ffexpm1` 2、`start_0` 1、`start_5` 1、`_acos` 1、`__fload_withFB` 1、`__fload` 1，全部在 CRT 数学/NaN helper。**全量 32 条/20 函数**（展开 14/9 + collapsed 18/11；函数无重叠）；**没有 `sub_*` 业务函数里的 10 字节对象**（MSVC x86 `long double` 仍是 8 字节）。与 `fp-rounding.md` 的 32 条读数一致。[已核]
- **`xchg` / `leave` 的 collapsed 部分**：审计只给了展开 6/5 和 33；collapsed 是 **62 / 52 函数** 和 **350 / 334 函数**，主要在 Concurrency/CRT/EH。`xchg` 带隐式 lock 语义（即使无 `lock` 前缀），在真线程前提属原子 helper；单线程简化需显式声明。[已核]
- **`fnclex`/`pushfd`/`rcr` 等**见 §1.4。

---

### 1.4 审计未列但实际出现的助记符（逐类与影响）

任务点名的样例先逐项给结论（`C1+C2`，stop 口径；`0` = 未出现在 359,134 条解码指令中；对 collapsed 1,134 个未解码字节做单字节重同步后也未使下列指令出现，除注明的 `in/sal/pushal` 数据噪声）：

| 助记符 / 类 | 出现？ | 数量（展开+collapsed） | 分类与影响 |
|---|---|---:|---|
| `cmpxchg8b` | **否** | 0 | — |
| `xadd` | 是 | 20+109 | B 原子（全部 `lock xadd`）；单线程简化仍需返回旧值语义，真线程需原子 helper |
| `xchg` | 是 | 6+62 | B（隐式 lock 语义）；collapsed 62 审计未给 |
| `cmov*` | 是，仅 `cmove` | 0+1（0x502BC2，`start_9`） | A（条件移动可直接表达；collapsed 里唯一一条） |
| `xlat` / `xlatb` | 仅 `xlatb` | 0+3（0x4F25A4 等 `__trandisp1/2`） | B（表查表 helper；仅 CRT） |
| `enter` / `leave` | `enter` 否；`leave` 是 | enter 0；leave 33+350 | `leave` A+E_stack（栈形态；collapsed 350 审计未给） |
| `pushad` / `popad` | 否（resync 下有 1 条 `pushal` 数据噪声） | 0 | — |
| `ud2` | 否 | 0 | 无 D 指令边界，除 `int 3` |
| `bound` / `into` / `salc` | 否 | 0 | — |
| `xgetbv` | 否 | 0 | — |
| `lfence` / `mfence` / `sfence` | 否 | 0 | — |
| `movnt*` | 否 | 0 | — |
| `prefetch*` | 否 | 0 | — |
| `fxsave` / `fxrstor` | 否 | 0 | **注意**：x87 的 `fnsave/frstor` 有 2+2（不是 SSE `fxsave`）；见下 |
| `fnstsw` / `fnstcw` / `fldcw` | 是 | 362+62 / 48+32 / 94+16 | B+C（x87 状态/控制字；`fldcw` 全截断序列） |

**审计未列/只给簇、本次实际出现的补充**（完整表见 TSV）：

| 助记符 | 展开+col | 分类 | 代表 EA / 函数 | 影响 |
|---|---:|---|---|---|
| `rcr` | 0+10 | A | 0x4E85D9 `__alldiv` 等 | 旋转经 CF；可局部 SSA 直接表达（需 CF 表达），不是新 helper 族 |
| `pushfd` | 0+2 | B+E_stack | 0x4F0FA7 `___report_gsfailure` / `__call_reportfault` | 读 EFLAGS 到栈；需 flags 物化 helper（local；不是跨函数契约） |
| `std` / `cld` | 0+1 / 0+5 | C | 0x506A49 / 0x4E709D 等 | DF 状态跨字符串指令；只在 CRT（`_strrchr`/EH handler）；要么替换 CRT，要么显式 DF 契约；resync 下 `_memcpy` 另见 std 8/cld 9 |
| `fnclex` | 0+2 | B+C | 0x4E7F4D `__fpmath`、0x505CAD `__clrfp` | x87 状态控制；CRT fenv 例程，若保留 x87 状态需 helper |
| `fnsave` / `frstor` | 0+2 / 0+2 | B+C | 0x4E81DD / 0x4E81E9 `start_1`、`_usepowhlp` | x87 全状态保存/恢复；比单独 CW 更重的临时状态；CRT 数学内核内 |
| `fxam` | 0+3 | B+C | 0x4F257D `__trandisp1/2` | x87 状态检查；helper |
| `f2xm1` / `fsqrt` / `frndint` / `fprem1` / `fldpi` | 0+2 / 0+2 / 0+7 / 0+2 / 0+2 | B+C | 0x4F278A / 0x4E7FAC / 0x4E8294 / 0x4E9D0A / 0x4EEF5D | x87 超越/数学内核，CRT；宿主 libm helper 或内建；不属业务展开 |
| `bt` / `bts` | 0+2 / 0+2 | B | 0x4F7CA8 / 0x4F7C8D `_strcspn`/`_strpbrk` | 位测试 helper/可直接 C++ 位移；只在 CRT 字符串 |
| `shrd` | 0+2 | B | 0x4F203A `__cftoa_l`、0x506F0A `__aullshr` | 跨字移位 helper（与 `shld` 13+2 同类） |
| `movsw` / `scasb` | 0+1 / 0+2 | B | 0x506DD1 `__fltout2`、0x506A3C `_strrchr` | 字符串原语；`repne scasb` 2 条 |
| `paddq` / `pmaxsw` / `psubq` / `pcmpeqd` / `pinsrw` / `pshufd` / `shufpd` / `sqrtsd` / `ucomisd` / `divsd` / `mulsd` / `addsd` / `subpd` / `orpd` / `xorpd` / `andnpd` 等 | 0+… | B | 各自 collapsed 首个 EA（见 TSV） | SSE2/SSE 标量/向量，集中在 CRT 数学 kernel；不是展开业务指令；宿主向量内建/helper 的可用性需两平台验证 |
| `xlatb` | 0+3 | B | 0x4F25A4 | 见上 |

**未在审计/r3 文本中逐项点名的 45 个 base 名**：`addpd addsd andnpd cmpeqsd cmpltpd cmpltsd cmpneqpd cmpnlepd comisd cvtdq2pd cvtsd2si cvtsi2sd divsd fnclex ja jae jbe jg jne jnp jp mulsd nop orpd paddq pcmpeqd pinsrw pmaxsw pmovmskb pshufd psubd psubq rcr seta sete setg setge setne shufpd sqrtsd subpd ucomisd unpckhpd unpcklpd xorpd`。其中：
- `addpd...xorpd` 是 SSE2/SSE 的具体 mnemonic（审计只给 SSE 聚合数）；
- `ja/jae/jbe/jg/jne/jnp/jp` 是普通 jcc，`set*` 是 `setcc`，`nop` 是普通 nop；
- **真正需要单独提的**是 `rcr`（10 collapsed，A，经 CF 旋转）与 `fnclex`（2 collapsed，B+C，x87 控制）、`pushfd`（2 collapsed，B+E_stack）；另有 `xlatb`（3 collapsed，B）、`bt/bts`（各 2，B）、`shrd`（2，B）、`cmove`（1，A）——审计只在 collapsed 脚注或簇计数中出现或完全未列。

**影响归类**：
- 直接表达（A）：`cmove`、`rcr`、`nop`、`ja/jae/...`、`setcc` 等。
- helper/内建（B）：`xchg/xadd/cmpxchg`（原子）、`xlatb`、`bt/bts`、`shrd`、SSE2/SSE/MMX、字符串、`div/idiv`、`cpuid/rdtsc/pause`、`sahf/pushfd`。
- 临时状态（C）：`std/cld`（DF）、x87 全部（B+C）。
- abort（D）：只有 `int 3`（真实 1 条）；无其他边界指令。
- ABI/控制/栈（E）：`leave` 等。

---

### 1.5 「隐式 flags 跨函数」——`__CIsqrt` 链复核

**定位**：三处都是 collapsed（`.lst` 只有占位行），以下由 C1 的 PE 字节解码 + `node tools/disasm.mjs --at --ea 0x4E7F60 --lines 35` 交叉确认（EA 为锚；2026-12-17）：

```
0x4E7F70 __CIsqrt:
  4E7F70 sub  esp, 0xC
  4E7F73 fst  qword ptr [esp]        ; 把 st0 参数落到 double
  4E7F76 call 0x4F2808               ; __checkTOS_withFB
  4E7F7B call 0x4E7F8D               ; start_0
  4E7F80 add  esp, 0xC
  4E7F83 ret

0x4F2808 __checkTOS_withFB:
  4F2808 mov  eax, dword ptr [esp+8]
  4F280C and  eax, 0x7FF00000
  4F2811 cmp  eax, 0x7FF00000        ; 置 ZF
  4F2816 je   0x4F2819
  4F2818 ret                          ; ZF=0，带 ZF 返回
  4F2819 mov  eax, dword ptr [esp+8]
  4F281D ret                          ; ZF=1，带 ZF 返回（mov 不改 ZF）

0x4E7F8D start_0:
  4E7F8D push edx
  4E7F8E wait
  4E7F8F fnstcw word ptr [esp]
  4E7F92 mov  eax, dword ptr [esp+0xC]
  4E7F96 je   0x4E7FE9               ; ★ 消费上一条 call 路径带出的 ZF
```

- `[已核]` ZF 产生在 `0x4F2811` 的 `cmp`，由 `0x4F2818` 或 `0x4F281D` 的 `ret` 返回；从 `cmp` 到这两条 `ret` 之间没有改 flags 的指令（`0x4F2819` 是 `mov`）。注意：`0x4F280C` 的 `and` 也会改 flags，但随后 `0x4F2811` 的 `cmp` 重新定义 flags，所以链的起点是 `cmp`。调用方在 `0x4E7F8D` 的第一个 flag 使用点是 `0x4E7F96` 的 `je`；其前 `push/wait/fnstcw/mov` 不改 flags。**审计的 ZF chain 属实**（与 `prototype/system-lib/REPORT.md` §3.2 的结论一致）。
- 链跨 **3 个函数、2 次 call**：`__CIsqrt` → `__checkTOS_withFB` → `start_0`；不是同一函数内的 SSA。
- 这是 **CRT 数学 helper** 的跨函数 flags 传递；与 st0 传参/返回（`fst`/`fld`）同时存在，正是方案 §1.2「跨函数只通过 host ABI 参数/返回值」的反例。审计建议把它归入 CRT helper 内建/替换。
- **选项（不裁决）**：
  1. **按 CRT 数学 helper 整体替换/内建**：`__CI*` 97 个调用点 + `__ftol2*` 388 个调用点按 host libm/内建；ZF chain、st0 ABI 一起消失（需保证替换函数的行为/类型匹配；`__CIsqrt` 35 个调用点）。
  2. **按字面翻译**：需要为这组 helper 定义显式契约（例如 helper 返回 flags 值，或小范围 per-thread EFLAGS 状态），而不是假设 host ABI 自动传 EFLAGS；`ret` 返回 ZF 在 host ABI 下不会发生。
  3. **其他 CRT 是否还有同类链**：本次只复核了审计点名的链；没有做全函数 CFG 的 flags 跨调用数据流扫描（[待核]）。若保留逐函数翻译，应补一个"函数返回 EFLAGS 且调用点立即 jcc"的机械扫描。
- **影响**：只落在 CRT 数学 helper 小集合的可能性高；但若方案声称「跨函数只走 host ABI」，文字上必须把 st0 helper（485 个调用点）和此类 flags 链列为例外/内建。`__CIsqrt` 是否在正常路径可达、以及替换后的数值差异，属运行期/数值 A/B（[待核]）。

---

### 1.6 x87→double 相关指令簇

**规模**（C2，2026-12-17；展开为 `.text`+`poly`）：

| 口径 | 读数 |
|---|---:|
| x87 全部（`f*` + `wait`） | **18,675 条 / 482 函数**（算术 4,818 / 247；其中 `sub_*` 业务 18,580 条） |
| x87 collapsed | 976 条 / 109 函数（算术 138 / 44） |
| 算术+落 4/8 字节内存（`fst`/`fstp` 带内存操作数） | **200 函数** |
| 其中算术≥2 且落内存（扩展精度中间值候选） | **177 函数** |
| 算术+比较（`fcom/fcomp/fcompp/fucom*/ftst`） | **54 函数** |
| 80 位显式 `tbyte ptr`（展开） | **8 条 / 3 函数**（`__tosnan1`/`__tosnan2`/`__nan2`） |
| 展开全部 tbyte 操作数（含 `fld tbyte_...`） | **14 条 / 9 函数**（CRT NaN/Inf 常量） |
| collapsed `fld xword` | **18 条 / 11 函数**（CRT 数学/NaN helper；`start_0..5`/`__set_statfp`/`__ffexpm1`/`_acos`/`__fload*`） |
| **全量 80 位内存操作数** | **32 条 / 20 函数**（展开 14/9 + collapsed 18/11；函数无重叠；无业务 `sub_*` 对象） |
| x87 控制字 `fldcw` | 展开 **94 / 16**；collapsed 16 / 14 |
| `fnstsw` / `fnstcw` | 362 / 71、48 / 17（展开）；collapsed 62 / 29、32 / 29 |
| x87 超越（展开） | `fsin` 1、`fcos` 2、`fpatan` 2、`fyl2x` 3、`fprem` 1、`fscale` 1（另有 collapsed `f2xm1` 2、`fsqrt` 2、`frndint` 7、`fprem1` 2、`fldpi` 2 等） |

- **定义说明**：[已核] 177/200 只有在「落内存 = `fst/fstp`（浮点存储）」时复现；若把 `fist/fistp` 整数存储也算，是 179/202。审计口径隐含前者。54 与比较集合无关。
- **`fldcw`**：94 条展开全部是 `fnstcw`/`or ...,0C00h`/`fldcw`/`fistp` 截断序列（92 条在 12 条窗口内，94 条在 40 条窗口内）；展开中对 fenv 例程（control87/controlfp/statusfp/clearfp/fpreset/`__ctrlfp` 等）的 call/jmp = 0。即**展开 AGE 没有用户改精度/舍入的 `fldcw`**；这不消除 80 位中间精度带来的差异。
- **原型/审计已给的可观察偏差**（引用，不是本次重跑）：`sub_4B5A30` 低 32 位差 1；`sub_4C8D00` 最大绝对误差 8.3e-17、抵消区约 15.9 ULP（审计 §2.5 / render-math-audio REPORT）。原型是 win64 函数级 harness，**不是游戏路径 A/B**；[待核] 运行期可见性。
- **方案含意（事实/选项/影响，不裁决）**：
  - 用户 2026-12-17 已确认 x87→double 是预期；按 `AGENTS.md §12.6` 需作为显式偏差登记。
  - 若按字面 x87 状态 lowering，C 类是真实需求（x87 栈/CW/80 位）；若按原型把 x87 全 SSA double，则 per-thread x87 栈可去掉，但 **CW/SW 指令、`fldcw` 截断、`fnsave/frstor/fnclex`、跨函数 ZF** 仍需 helper/内建/显式契约。
  - `tbyte`/`xword` 的 80 位内存操作数全在 CRT（展开 14 + collapsed 18；NaN/+Inf/-Inf 常量与 CRT 数学 get/put）；业务没有 10 字节 `long double` 对象，但「CRT 替换」需要完整覆盖这些 helper，否则 `fld tbyte_...`/`fld xword` 需要 80 位 load 语义。
  - SSE2 1,056 条/34 函数与 MMX 950/28 条在业务/CRT 的位置不同：SSE2 全在 collapsed（CRT 数学/内存）；MMX 950 条在展开的 28 个 `sub_*`（渲染/图像）。宿主向量内建/`__m64` 的可用性在 win64 原型验证过，macOS arm64 [待核]。

---

### 1.7 需要写进方案 §3.2 的 helper/abort 边界候选（只列事实/选项/影响）

**B（helper/内建）候选**：
- x87 全套（展开 18,675 + collapsed 976）：`fld/fstp/...`、超越、控制/状态；若不做 x87 SSA，需要小 helper 集或 per-thread x87 状态；若做 SSA double，算术可内联成 double，但 `fnstsw/fnstcw/fldcw/fnclex/fnsave/frstor/fxam/f2xm1/...` 仍需 helper/状态。
- CRT st0 helper：`__CI*` 97 调用点 + `__ftol2*` 388；建议按内建/整体替换（审计建议）；`__CIsqrt` 链的 ZF 契约另列（§1.5）。
- SSE/SSE2（collapsed 1,056 / 34 函数；MXCSR 22）：CRT 数学/内存 kernel；宿主向量内建或 helper；MXCSR 读写 helper/初值需决定。
- MMX（展开 950 / 28 业务函数；`emms` 28）：宿主 `__m64`/向量内建或 helper；`emms` 可 no-op（若用宿主向量寄存器）。
- `div/idiv`（386 条）、`shld/shrd`、`bt/bts`、字符串 `rep`/`xlatb`、原子 `lock/xadd/cmpxchg/xchg`、`cpuid/rdtsc/pause`、`sahf/pushfd`：小 helper 或内建。
- `fldcw` 截断序列（94 条/16 函数）：按编译器截断 helper 或等价整数转换；不模拟用户精度/舍入（但 80 位中间值仍需处理）。
- `std/cld`（6 条 stop；resync 更多）：DF 状态 helper/替换 CRT；若替换 `_strrchr`/EH handler 则不需要。

**C（per-thread/临时状态）候选**：
- x87 栈/控制字/80 位中间值（if literal）；MXCSR；DF；跨函数 ZF（`__CIsqrt` 链，3 函数）。x87 extended precision candidate 177 函数（`fst/fstp` 口径；200/54 辅助读数）。
- 这不是「指令不可表达」，而是「按哪种 lowering 口径」的选择；方案 §1.7 已给 per-thread 临时状态的许可。

**D（abort/不支持）候选**：
- `int 3`（真实 1 条，0x4EF312 `sub_4EF310`）；其余 `int3` 是 padding，不应作为 trap。
- 未解码/无法解码的 collapsed 字节（2 个 `_memcpy` 区间共 1,134 字节；stop 口径）→ 需要 CFG-aware decode 或把该段列为单独责任；`_memcpy`/`_memcpy_0` 是 CRT 字符串函数，若整体替换则消失。
- 没有 `ud2/bound/into/salc` 等指令级 abort 边界；若发现外部/未来模块有，需再评估。
- 不属于本 slice 的其他 abort 边界（EH/SEH、栈、函数地址表 miss、fuzzy-sp）由各 slice 负责，本报告不重复裁决。

**E/ABI/栈/异常候选**（本 slice 只给指令形态）：
- `fs:0` SEH **展开 2,293/706，+collapsed 2,332/722**；`__alloca_probe*` **展开 39/22，+collapsed 49/31**；EH helper 调用 **展开 758/576，+collapsed 1,072/788**（宽口径；窄口径 1,031/749）；`push/pop/leave` 等栈形态；`call/jmp/ret/jcc` **展开 49,703，+collapsed 64,498** 控制流。按新方案 host ABI/宿主 unwinder 承担，但要机械识别/剥离（尤其 `fs:0`、alloca probe、`fuzzy-sp` 见其他 slice）。

**明确不存在（本 AGE 解码流）**：
`cmpxchg8b`、`enter/pushad/popad/popfd`、`ud2/bound/into/salc`、`xgetbv`、`lfence/mfence/sfence`、`movnt*`、`prefetch*`、`fxsave/fxrstor`、`bswap/bsf/bsr/popcnt/lzcnt/tzcnt`、`sysenter/syscall`、`in/out`、`hlt/cli/sti`、`rdtscp`、8/16 位 `div/idiv`。因此这些不需要为 AGE 写专门 helper/abort 条目（AGERC 另论；本轮不展开）。

---

### 1.8 「非 A 是小集合」与结论

- **作为指令种类**：非 A = B∪C∪D 合并 **22,812 / 359,134 = 6.35%**，**1,039 / 5,577 = 18.6%** 的函数组（展开 20,331/298,275 = 6.82%，689 函数组；collapsed 2,481/60,859 = 4.08%，350 函数组）。完整非 A 形式 145 个（B-only 81、B+C 59、C-only 2、D 2、B+E_stack 1），没有发现不在 B/C/D 里的「无法表达」指令；D 只有 `int 3`（真实 1 条）。**结论：小集合成立**——但「小」是相对指令种类；x87 语义影响面（482 函数/177 候选）和 CRT 数学/SSE2 的替换范围是语义/工作量问题，不是指令不可表达问题。
- **非 A 的构成**：x87（B∩C 19,673 条，占非 A 的大头）> SSE/MMX/字符串/原子/其他（B-only 3,118）> 浮点控制状态（C-only 6）> trap（D 1 真实）。`[已核]`
- **仍需裁决/验证**（不自行裁决）：① x87→double 的偏差登记与验收 oracle；② st0/ZF 链的 helper/内建/显式契约；③ CRT（`__CI*`/`__ftol2*`/SSE2 数学/`_memcpy`/`_strrchr` 等）是「翻译」还是「替换」；④ MXCSR/`fldcw` 初值与 fenv 语义；⑤ collapsed 的 `_memcpy` 精确 CFG decode；⑥ 两平台（win x64 / macOS arm64）上向量/`__m64`/x87 helper 的可用性与验证；⑦ 运行期可达性（SSE2/MMX/CRT 数学/跨函数 flags 是否在游戏正常路径被执行）。

---

## 2. 仍未核 / 需要别的设备或运行期验证的

1. **跨函数 flags 的全量扫描**：本次只复核了审计点名的 `__CIsqrt` 链（3 函数/2 call）；未做全函数「返回 EFLAGS + 调用点 jcc」的机械数据流扫描。若保留逐函数翻译，需补扫描；可能还有其他 CRT helper 链 `[待核]`。
2. **collapsed 的精确 CFG 解码**：stop 口径 60,859 条、未解码 1,134 字节；resync 61,271 条、未解码 4 字节，extra 412 条在 `_memcpy`/`_memcpy_0`。真正的函数级 CFG/数据边界划分（区分 string 路径、数据表、padding）未做 `[待核]`；本报告族系计数按 stop 口径匹配审计。
3. **x87→double 的运行期影响**：177/200/54 是静态候选；审计原型只在 win64 函数级 harness 上验证了少量函数（`sub_4B5A30`、`sub_4C8D00` 等），没有游戏路径/完整业务 A/B；macOS arm64 未跑 `[待核]`。
4. **双平台 helper 可用性**：审计原型是 win64（clang x86_64-pc-windows-msvc）；macOS arm64 上 SSE/SSE2 intrinsics、MMX `__m64`/`_m_*`、x87 helper、`thread_local` 等能否用同样方式生成/编译/运行，未验证 `[待核]`。按用户 2026-12-17 更正，win x64 与 macOS arm64 同等重要，不能拿 win64 原型结果当 arm64 结论。
5. **运行期可达性**：MMX 在 28 个业务 `sub_*`（渲染）**静态出现**（不等于运行期可达）；SSE2 1,056 条在 CRT 数学/内存；跨函数 ZF 在 `__CIsqrt` 链；这些是否在正常游戏路径实际执行、替换 CRT 后是否仍有差异，`[待核]`（非本 slice 的可达性调查）。
6. **`__CIsqrt` 替换后的数值与类型行为**：st0 入/出（`fst` double）与 80→double 的偏差；是否可接受取决于用户已确认的 x87→double 取向和验收 oracle `[待核]`。
7. **`tbyte`/`xword` 替换**：CRT 的 80 位内存操作数 **32 条**（展开 14 + collapsed 18；含 6 条展开符号型常量加载与 18 条 collapsed `fld xword`）在替换 CRT 后是否仍需还原；业务没有 10 字节对象 `[待核]`。
8. **`cpuid/rdtsc/pause` 的 guest 可见值**：是 helper/固定值/翻译，需按 guest 可见语义定义；本次只确认出现位置与数量，不决定返回值 `[待核]`。
9. **shim 口径**：按用户 2026-12-17 补充，所有 guest 可见 Win32 接口必须由 shim 实现，不透传宿主系统；本报告没有也不建议「宿主 Windows 复用系统 XXX」。`cpuid/rdtsc/pause` 是 guest x86 指令语义，需由宿主内建/小 helper 实现，不是复用宿主 OS API。

---

## 3. 复跑命令与读数清单

均在仓库根 `/Users/nekosu/Documents/Projects/amayui-re`，2026-12-17（Asia/Shanghai）：

```bash
# C1 展开解析 + PE 字节/capstone 重解码（写 instruction-census/ 下 census_raw.json）
python3 .tmp/redesign-verify/instruction-census/census.py
# 关键读数：expanded 299,223（全段；.text=298,269, poly=6, .data 数据行 948）；collapsed 60,859；undecoded 1,134（2×567）
# 1,805 collapsed 条目 = 1,683 FUNCTION + 122 CHUNK；总字节 175,141

# C2 分类/审计核对（写 census_summary.json, mnemonic-table.tsv, e-classes.tsv）
python3 .tmp/redesign-verify/instruction-census/analyze.py
# 关键读数：A 336,322 / B 22,791 / C 19,679 / D 15；非 A 22,812（6.35%）；x87 18,675/482；SSE 1,056/34；MMX 950/28；扩展精度候选 177

# C3 resync 上界
python3 .tmp/redesign-verify/instruction-census/resync.py
# 关键读数：collapsed 61,271；extra 412（_memcpy_0 207 / _memcpy 205）；undecoded 4

# C4 语料/函数/链交叉核对
node tools/disasm-fn.mjs summary
# 折叠块 1805 个块 / 声明 175141 字节；函数 3813；调用点 21016 等
node tools/disasm.mjs --stats
# .lst 530297 行；.text 0x401000-0x51c600；.data 0x51d000 起
node tools/disasm.mjs --at --ea 0x4E7F60 --lines 35
# __CIsqrt 占位在 381863；start_0 在 381865；链的指令用 census.py 的 PE 字节解码（见 §1.5）
```

产物：

- `.tmp/redesign-verify/instruction-census/census.py`（C1）
- `.tmp/redesign-verify/instruction-census/analyze.py`（C2）
- `.tmp/redesign-verify/instruction-census/resync.py`（C3）
- `.tmp/redesign-verify/instruction-census/census_raw.json`（逐条指令：EA/前缀/助记符/操作数/函数/段/行）
- `.tmp/redesign-verify/instruction-census/census_summary.json`（类别/函数/核对项）
- `.tmp/redesign-verify/instruction-census/mnemonic-table.tsv`（**完整 mnemonic 表**：214 个完整形式，含 exp/col 计数、前缀、类别）
- `.tmp/redesign-verify/instruction-census/e-classes.tsv`（E 类两种口径：expanded / collapsed / combined）
- `.tmp/redesign-verify/instruction-census/nonA_list.txt`（非 A 的 145 个完整形式）
- `.tmp/redesign-verify/instruction-census/resync.json`（412 条 extra）

---

## 4. 边界与未做

- **只读**：没有修改任何 tracked 文件；`git status --porcelain` 结束时除 `.tmp/redesign-verify/instruction-census.md` 与本 slice 子目录（gitignored `.tmp/`）外无变化。没有改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`。
- **没有构建产品、没有跑全量测试、没有 commit、没有起子代理**；只在 `.tmp/redesign-verify/instruction-census/` 写了临时脚本/JSON/TSV。
- **没有**：AGERC 语义研究（按本轮口径延后）；没有运行期执行/EH 展开/线程可达性实验；没有做全函数 flags 数据流扫描；没有做 macOS arm64 原型/编译验证；没有对 x87 数值差异做游戏路径 A/B。
- **平台**：本报告是 x86-32 guest 指令的静态清点，宿主是 win x64 还是 macOS arm64 不改变指令集合；但「用什么 C++ 内建/helper 实现这些指令」在两个宿主上的可用性和行为可能不同，见 §2。审计 prototype 仅 win64；本报告不把它的结果当作 arm64 结论。
- **shim 口径**：按用户 2026-12-17 补充（已写入 `context.md`「shim 口径」），所有 guest 可见 Win32 接口必须由 shim 实现，不透传宿主系统（win x64 与 macOS arm64 都是）；本报告没有建议任何「宿主 Windows 复用系统 XXX」的路径。
