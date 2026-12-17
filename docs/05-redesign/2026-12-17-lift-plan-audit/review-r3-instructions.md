# review-r3-instructions —— 目标代码指令形态 + C++ 生成可行性核实

> 注：报告中的一次性分析脚本、工作上下文与生成物是 2026-12-17 的临时验证资料，未入库；相关路径仅记录当时使用位置。
>
> **2026-12-17 FP 宽度更正（依据 `../2026-12-17-lift-verification/fp-width-audit.md`）**：`fistp` 宽度按 PE 字节为展开 50 = **39 qword + 11 dword**（旧 `fistp: qword 6 · 其他 44` 是按 `.lst` 文本限定符计数，仅 6 行带 `qword ptr`）；47 对 = 39 qword + 8 dword；3 个非成对全 dword；collapsed 2 = 1 qword + 1 dword（`__ftol2` qword、`__set_statpf` dword），合计 52 = 40 qword + 12 dword。宽度以 PE 字节 `DF /7`=qword、`DB /3`=dword 为准；结论方向不变。

- 日期：2026-12-17（win32，`E:\Projects\amayui-re`，只读）
- 目标输入：
  - 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`、`AGERC.DLL.lst`（只读）
  - 二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 与 `.lst` 头一致）、
    `corpus/assets/agerc/AGERC.DLL`（⚠ 与 `AGERC.DLL.lst` 头**不一致**，见 §1.2/§7）
- 方法：自写一次性脚本（全部在 `docs/05-redesign/2026-12-17-lift-plan-audit/tools/`），机械解析 `.lst` 的**真实指令行**；
  对 `.lst` 里 `COLLAPSED` 的函数/块，按 EA 从 PE 字节用 capstone 线性反汇编补齐（只读，不改语料）。
- 本文读数均为**静态计数**；语义归属只作线索、显式标 `[待核]`。

---

## 0. 结论（一句话 + 要点）

**一句话**：*指令集合本身很小、没有任何形态在“允许 helper / 允许 per-thread 临时状态”的口径下无法用 C++ 表达；
但方案有三处前提需要按实测修正/明确*：**(1)** `.lst` 展开视图漏掉大量指令（AGE ~17%、AGERC ~81%），SSE2/MXCSR/`cmpxchg` 等只出现在 `COLLAPSED` 里；
**(2)** x87 80 位扩展精度在**业务代码**里广泛使用（AGE 18,675 条 x87 / 482 函数，其中 18,580 条在 `sub_*`），不是“只有系统库”；
**(3)** CRT 数学/转换 helper 用 **x87 st0** 作为跨函数实参/返回值（AGE 485 个调用点），与 §1.2“跨函数只通过 host ABI 参数/返回值”直接冲突，需把该小集合列为内建/例外。

其余要点：
- 展开语料里 **SSE/SSE2/MXCSR = 0**、**3DNow = 0**、无 `cmov/bswap/bsf/bsr/bt/popcnt/lzcnt/tzcnt/fence/sysenter/syscall/in/out/hlt/cli/sti/fxsave`；
  但补齐 `COLLAPSED` 后：SSE2（含 MXCSR 读写）AGE 1,056 条 / 34 函数、AGERC 41 / 10；`lock cmpxchg` 78、`lock xadd` 109（AGE，均在 `Concurrency::details`）。
- MMX 在业务代码里 **950** 条 / 28 函数（AGE，`sub_*`；按 `mm0..mm7`/`emms` 计；其中 `emms` 28、`psrlq` 6 也算在内）；无 AGERC MMX。
- 原子/同步调用形态大量存在：`CreateThread` 3 个函数（含 DirectSound `sub_4B5CF0`）、`Interlocked*` 55 调用点 / 30 函数、
  `Enter/LeaveCriticalSection` 335 / 132 函数、`WaitForSingleObject/Event*` 67 / 47 函数；**单线程前提需另行复核**（本报告只给指令形态证据）。
- AGERC 编译带 `/RTC` 运行期检查（`__RTC_CheckEsp` 938 次、`_RTC_CheckStackVars` 37 次、`_RTC_framedesc` 64 条、RTC 栈填充 `rep stosd` 87 次）；
  这些检查依赖 guest ESP/EBP，与新模型“不存在 guest ESP/EBP”冲突，需机械识别并丢弃/映射。
- 无 `std`/`cld`/`in`/`out`/`lock` 在展开代码；`std`/`cld` 只出现在补齐的 CRT 代码（`_strrchr`、EH handler）。

---

## 1. 口径

### 1.1 `.lst` 指令行解析（`tools/lstparse.mjs` + `01-parse-check.mjs`）

- 行前缀：`段:EA <body>`（与仓库 `tools/lib/lst-format.mjs` 的 `PREFIX_RE` 同形）。
- **跳过**（不是指令）：空 body、`;` 注释（含 `[.. BYTES: COLLAPSED ...]`）、`label:`、`proc near/far`、`endp`、
  `segment/ends`、`符号 = ...` equate、`<...>` 结构体初始化、`符号 db/dd/dw/dq/dt/xmmword/tbyte 值`、无符号数据续行、
  `assume/public/extrn/align/org/end`、`.686p/.mmx/.model` 等 IDA 伪指令、多行数据的 `, > \` 续行。
- **指令行判据**：去掉可选前缀（`lock/rep/repe/repne/repnz/repz`，单独计数）后，body 首 token 必须是 `^[a-z][a-z0-9]*$`。
  （IDA 助记符列宽固定：`pcmpeqw mm5, mm7` 这类 ≥7 字符助记符后只有 1 个空格，所以**不能**用“2+ 空格”判指令；
  先用上面的 skip 规则把数据符号行全部排掉，剩余首 token 即助记符。实测 AGE 只剩 136 个助记符、0 unclassified。）
- 但 `fld tbyte ptr [x]` 会被“符号+数据指令”规则误伤，已用 `(?!ptr\b)` 排除；`xmm/yyy` 数据用 `<`/数据规则覆盖。
- **函数归属**：`proc near` 起 → 该函数；`; START OF FUNCTION CHUNK FOR <owner>` / `END ...` → 归 owner 函数；
  无 proc 的 CRT 内联 asm/import thunk 用最近 label 归组。
- 结果校验（`01b-review-mnemonics.mjs`）：AGE 136 个助记符、AGERC 57 个、并集 139 个；**没有混入 `db/dd/offset/text` 等非指令**。

### 1.2 COLLAPSED 的补齐（`tools/04b-collapsed-full.py`、`05-collapsed-inspect.py`）

- `.lst` 里 `COLLAPSED` 条目的 **函数/块体不在展开行里**。本报告用 PE 字节 + capstone 32 位线性反汇编补齐：

| 模块 | COLLAPSED 条目 | 其中 FUNCTION / CHUNK | 字节数 | 解码指令 | 未解码字节 |
|---|---|---|---|---|---|
| AGE | 1,805 | 1,683 / 122 | 175,141 | 60,859 | 1,134 |
| AGERC | 1,491 | 1,478 / 13 | 250,609 | 75,156 | 1,134 |

- ⚠ **线性反汇编的口径限制（[已核] 已看到反例）**：
  - AGE collapsed 的 `int3` 14 条恰好等于各条目末尾 0xCC 填充共 14 字节（不是真 trap）；
  - AGERC 的 `in al, 0x89`（0x1005D4B7）落在名为 `_memcpy` 的 865 字节条目内的**数据字节**上，是假阳性；
  - `aam`（AGERC 0x1005D49D 等）同样是假阳性。
  - ⇒ 下文 collapsed 的**具体代表指令**已逐条核对字节（如 `__ftol2_sse` 0x4E82D5 `cvttsd2si`、`_modf` 0x4E7DA0 `stmxcsr`），
    但**族计数是“线性扫描上界”**，标 `[待核-精确计数]`；不应把 collapsed 的 `int3`/`in`/`aam` 当真实指令。
- **AGERC 来源不一致（[已核]）**：
  - `Get-FileHash corpus/assets/agerc/AGERC.DLL` = `6241DE66…`（848,896 B）；
  - `AGERC.DLL.lst` 头 `; Input SHA256 :` = `F48D1C0FC09B486B003EBD829CF13C9970291A6EAEAB13C6D7D0E68E61A297F4`；
  - `corpus/assets.json` 明确：`AGERC.DLL.c/.lst` 来自 `binary/agerc-debug-unpacked`（f48d…，external-only）；
    磁盘上 `corpus/assets/agerc/AGERC.DLL` 是 `binary/agerc-modified-install`（6241…，文案被替换过）。
  - 交叉校验（`13-agerc-check.py`）：按 `.lst` 里的 17,340 个展开指令 EA 在 6241 上重解码，**17,328/17,340 = 99.93% 助记符一致**，
    12 条差异全是命名别名（`pushf/pushfd`、`popf/popfd`、`retn/repz ret`、`int 3/int3`）。
    ⇒ 代码段地址/字节对齐可信；AGERC collapsed 读数按此代理，但来源不同，标 `[待核-来源]`。
  - AGE 二进制 sha256 = `1937F086…`，与 `.lst` 头一致 `[已核]`。

### 1.3 复跑命令（均在仓库根执行）

```bash
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/02-family-stats.mjs          # 完整分族表 → tools/02-families.txt
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/03-quick-queries.mjs         # SSE/MMX/xmm/alloca/ftol2 查询
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/04b-collapsed-full.py      # COLLAPSED 补齐（SSE/MXCSR/lock/...）→ 04b-collapsed.json
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/05-collapsed-inspect.py    # 补齐条目中的假阳性/数据检查
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/06-collapsed-dump.py AGE __ftol2_sse 12   # 指定 collapsed 函数逐条
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/07-subsys.mjs                # 按关键词找子系统的函数
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/08-fn-profile.mjs AGE:sub_4CCFB0 AGE:sub_44AD70 ...
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/09-fenv.mjs                  # fldcw 模式 + fenv 调用
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/10-misc-queries.mjs          # Interlocked/CS/CreateThread/alloca/fs:0
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/11-summary-extra.mjs         # MMX/rep 函数数
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/12-x87-impact.mjs            # x87 影响面
node docs/05-redesign/2026-12-17-lift-plan-audit/tools/13-dump-instrs.mjs           # 展开指令 JSON
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/13-agerc-check.py          # AGERC .lst vs 6241 代码对齐
python docs/05-redesign/2026-12-17-lift-plan-audit/tools/14-collapsed-specific.py   # collapsed 长尾（bt/shrd/xlatb/f2xm1/...）
```
（另有 `00-explore-tokens.mjs`、`01-parse-check.mjs`、`01b-review-mnemonics.mjs`、`01c/01d/01e` 等校验脚本。）

---

## 2. 总览（A. 指令频次）

### 2.1 总量

| 口径 | AGE.EXE | AGERC.DLL |
|---|---:|---:|
| `.lst` 展开指令行 | **298,008** | **17,340** |
| 去重助记符（展开） | 136 | 57 |
| `proc near` 函数数 | 3,813 | 221 |
| COLLAPSED 解码指令 | 60,859 | 75,156 |
| 合计（近似） | 358,867 | 92,496 |
| collapsed 占比 | **17.0%** | **81.3%** |
| 展开助记符并集 | 139（两模块） | — |
| 含 collapsed 并集 | 221（含数据误译，见 §1.2） | — |

### 2.2 展开 top 助记符（`02-family-stats.mjs` 读数，[已核]）

- **AGE**：`mov 99886 · push 45361 · call 20489 · lea 15266 · pop 14212 · cmp 10876 · add 10635 · jz 6026 · test 5997 · jmp 5984 · sub 5808 · xor 5614 · retn 5586 · jnz 5041 · fstp 4735 · fld 4514 · inc 2059 · shl 1703 · fmul 1630 · fst 1558 · movzx 1489 · jl 1448 · and 1260 · or 1215 · jle 1198 · imul 1092 · fadd 1055 · sar 1042 · dec 971 · jge 939 · fild 934 · shr 852 · cdq 736 · fxch 707 · jb 647 · fsub 525 · jns 506 · faddp 430 · js 401 · jnb 397`
- **AGERC**：`mov 5662 · push 3676 · call 2289 · cmp 1387 · jmp 1210 · pop 567 · add 437 · lea 354 · jz 266 · retn 203 · sub 182 · jnz 167 · xor 146 · test 95 · stosd 87 · and 87 · imul 75 · jge 54 · shl 49 · cdq 46 · movzx 46 · or 35 · idiv 31 · jle 23 · sar 17 · movsx 14 · setnz 13`
- 前缀：AGE `{"rep movsd":267,"rep stosd":31,"lock xadd":20,"rep stosw":1,"rep retn":1}`；AGERC `{"rep stosd":87,"rep retn":1}`。

### 2.3 展开+补齐的 lock/rep 汇总（[已核]，collapsed 为线性扫描上界）

- AGE collapsed：`lock xadd 109`、`lock cmpxchg 78`、`lock or 2`、`lock and 1`、`rep movsd 14`、`rep stosd 4`、`repne scasb 2`（均在 `Concurrency::details` 或 CRT）。
- AGERC collapsed：`rep movsd 17`、`rep movsb 4`、`repne scasb 2`、`rep stosb 1`、`rep stosd 1`。
- 展开 `lock` 只有 AGE 的 20 条（全是 `lock xadd`）；展开 `cmpxchg*` = 0；`cmpxchg` 的 78 条全部在 collapsed。

---

## 3. 关键指令族清点（B）

> 下表 “展开” = `.lst` 展开行；“补齐” = collapsed 反汇编（上界/代理，见 §1.2）。
> 函数数 = 不同 `fnName` 分组（proc / chunk owner / label 组）。

### 3.1 x87（[已核]，展开；补齐见脚注）

| 子族 | AGE 展开 | AGE 函数数 | AGERC 展开 | AGERC 函数数 | 备注（代表 EA / 形态） |
|---|---:|---:|---:|---:|---|
| x87 全部（`f*` + `wait`） | **18,675** | 482 | 23 | 1 | AGERC 全在 `_FindClash@20_0`（0x10035D60） |
| x87 算术+超越 | 4,818 | 247 | 10 | 1 | `fadd/fmul/fsub/fdiv/...` + `fsin/fcos/fpatan/fyl2x/fprem/fscale/...` |
| x87 装载 | 5,931 | 431 | 7 | 1 | `fld/fild/fldz/fld1/fldln2/fldl2e/fldlg2` |
| x87 存储 | 6,755 | 436 | 4 | 1 | `fst/fstp/fist/fistp/fstsw/fnstsw/fstcw/fnstcw` |
| x87 比较 | 363 | 72 | 2 | 1 | `fcom/fcomp/fcompp/fucom*/ftst` |
| x87 控制字/状态 | 513 | 87 | 2 | 1 | `fldcw/fnstcw/fstcw/fnstsw/fstsw/wait` |
| `tbyte`（80 位内存操作数） | **8** | 3 | 0 | 0 | 只在 CRT `__tosnan1`/`__tosnan2`/`__nan2`（如 0x4F2662 `fstp tbyte ptr [ebp-9Eh]`、0x4F2668 `fld tbyte`） |
| `fnstsw` | 362 | 72 | 2 | 1 | 典型 0x4CE0CA `fnstsw ax` |
| `fldcw` | 94 | 16 | 0 | 0 | 全部是 `fnstcw → or ...,0C00h（截断舍入）→ fldcw → fistp` 的编译器截断序列（详见下文“控制字读写”） |
| `fnstcw` | 48 | 17 | 2 | 1 | 同上 |
| x87 超越（`fsin/fcos/fpatan/fyl2x/fprem/fscale`） | **10** | 8 | 0 | 0 | 0x4CCC80 `fsin`、0x4CCC84 `fcos`、0x4CF1A1 `fpatan`、0x4F347D `fyl2x` |
| `ftst` / `fldln2` / `fldl2e` / `fldlg2` | 1 / 2 / 1 / 1 | 1 / 1 / 1 / 1 | 0 | 0 | 分别归入比较/装载（不在上面“超越” 10 条里） |
| 整数↔浮点（`fild/fist/fistp`） | 984 | 140 | 2 | 1 | 如 0x403543 `fild [ebp+arg_20]`、0x4046B5 `fistp qword ptr [ebp-10h]` |

- 精确 x87 助记符频次（两模块合并，[已核]）：
  `fstp 4737 · fld 4519 · fmul 1630 · fst 1558 · fadd 1055 · fild 936 · fxch 707 · fsub 525 · faddp 430 · fnstsw 364 · fldz 294 · fmulp 283 · fdiv 209 · fld1 185 · fsubp 155 · fcom 147 · fcomp 130 · fldcw 94 · fsubrp 82 · fiadd 74 · fchs 65 · fidiv 59 · fsubr 59 · fcompp 57 · fimul 52 · fistp 50 · fnstcw 48 · fdivp 42 · fabs 31 · fdivr 29 · fdivrp 28 · fucompp 18 · fucomp 11 · fisub 8 · wait 7 · fyl2x 3 · fidivr 2 · fcos 2 · fpatan 2 · fstsw 2 · fldln2 2 · fucom 1 · fsin 1 · fprem 1 · fldl2e 1 · fscale 1 · ftst 1 · fldlg2 1`
- 操作数宽度（合并，[已核]）：
  - `fld`: dword 1792 · qword 6 · tbyte 4 · st(i) 543 · 其他栈/内存 1888 · symbol 286
  - `fstp`: dword 1209 · qword 40 · tbyte 4 · st(i) 630 · 其他栈/内存 2854
  - `fst`: dword 1012 · qword 4；`fild`: dword 244 · 其他 686；
  - `fistp`（按 PE 字节复核）：qword **39** · dword **11**（展开 50；旧 `qword 6 · 其他 44` 是按 `.lst` 文本限定符，仅 6 行带 `qword ptr`；见 `../2026-12-17-lift-verification/fp-width-audit.md`）。
- **80 位扩展精度依赖（静态判据，[已核] 计数 / [待核] 运行期影响）**：
  - AGE：`含 x87 算术+落 4/8 字节内存` = **200 functions**；`x87 算术≥2 且落内存（候选扩展精度中间值）` = **177 functions**；
    `x87 算术+比较` = 54 functions。
  - 说明：`fld dword/qword → 多次 fmul/fadd/... → fstp dword/qword` 在 x87 上默认以 80 位中间精度运算；
    结论只能到“**存在扩展精度依赖的结构**”，是否产生可观察差异 [待核]（需 A/B 运行）。
  - 无用户级 10 字节 `long double` 数据（`tbyte` 只 8 条/3 个 CRT NaN helper）；MSVC x86 的 `long double` 存储 8 字节，与方案 §1.7 表述一致。
  - `.c` 里出现的 `long double`（如 `sub_4C8D00` 返回 `long double`）是 Hex-Rays 对 x87 `st0` 的推断，不代表 10 字节存储；
    真正的长生命周期/内存对象是 4/8 字节（`fld/fstp` 宽度见上）。
- 控制字读写：
  - AGE 94 条 `fldcw`/16 函数**全部**是 `fnstcw; movzx; or eax,0C00h; mov; fldcw; fistp; fldcw`（或同型）的 float→int32/int64 截断序列（47 对 = 39 qword + 8 dword）
    （92 条在 12 条窗口内直接命中 `fnstcw+or 0C00h`；其余 2 条 0x4636D1 / 0x4677B7 为同型长窗口，如 0x46367C `fnstcw` → 0x4636D1 `fldcw` → `fistp qword`）。
    ⇒ 展开代码没有“用户改精度/舍入模式”的 `fldcw`，只有编译器生成的截断（RC=11）。
  - 展开 AGE 里 `call/jmp` 到 `control87/controlfp/statusfp/clearfp/fpreset` 等 fenv 例程 = **0**（`09-fenv.mjs`）。
  - AGERC 展开 `fldcw`=0；collapsed CRT 有 `__set_statfp/__control87/__statusfp/...` 等 fenv 例程，
    且 `call/jmp` 到 `___ctrlfp_sse2`、`__set_controlfp`、`__controlfp`、`__clearfp`、`__ctrlfp`、`___set_statfp_sse2`、
    `___control87_2`、`__fpreset`、`__statusfp2`、`__set_statfp`、`__statusfp` 各 1（collapsed 线性扫描，[待核-来源]）。
- collapsed x87（上界）：AGE 976 条（`__powhlp 46`、`_ldexp 40`、`__handle_exc 36`、`__modf_default 31`、
  `___libm_error_support 31`、`__ffexpm1 29`、`cintrinexit 27`、`start_1 24` 等；Concurrency 运行时也有 50+39+27）；
  AGERC 62 条（`__set_statfp 21`、`__ftol2_sse 11`、`___control87_2 5`、`__control87 5` 等）。
- **CRT helper 的 st0 跨函数约定（[已核]，关键）**：
  - 调用点形如 `fld [var]; call __CIsqrt; fstp [var]`（0x42D1CB/0x42D1CE/0x42D1D3）、
    `fld [var]; call __CIsin; fstp [var]`（0x452A5E/0x452A64/0x452A69）；
  - `__CIsqrt` 自身 prologue（0x4E7F70）：`fst qword ptr [esp]`（把 st0 参数落栈）；
  - `__ftol2_sse`（0x4E82C0）：`fstp qword ptr [esp]` → `cvttsd2si eax, qword ptr [esp]`（0x4E82D2/0x4E82D5），参数在 st0；
  - AGE 展开 call/jmp 目标：`__CIsqrt 35 · __CIsin 15 · __CIcos 11 · __CIlog 13 · __CIpow 4 · __CIatan 11 · __CIexp 7 · __CIfmod 1`
    = **97**；`__ftol2_sse 386 · __ftol2 2` = **388**（合计 **485** 个依赖 st0 的调用点）。AGERC：`__ftol2_sse_excpt 1 · __ftol2_pentium4 1 · __ftol2 1 · j___ftol2_sse 2` = 5。
  - 这些 helper 是 MSVC 编译器生成的固定小集合；可按内建处理，或保留 per-thread x87 stack。

### 3.2 SSE / SSE2 / MMX / 3DNow / MXCSR

| 族 | AGE 展开 | AGE 补齐 | AGE 函数数 | AGERC 展开 | AGERC 补齐 | AGERC 函数数 | 代表 |
|---|---:|---:|---:|---:|---:|---:|---|
| SSE/SSE2（含 MXCSR，按操作数含 xmm 或标量转换计） | **0** | **1,056** | 0 / 34 | **0** | **41** | 0 / 10 | 见下 |
| MXCSR（`stmxcsr`/`ldmxcsr`） | 0 | 22（ld 3 / st 19） | 0 / 18 | 0 | 12（ld 5 / st 7） | 0 / 7 | `_modf` 0x4E7DA0 `stmxcsr`；`___clearfp_sse2` 0x1007E95E `ldmxcsr` |
| MMX（`mm0..mm7`/`emms`） | **950** | 0 | **28** | 0 | 0 | 0 | `movq 198 · pand 102 · psrlw 94 · paddw 74 · pmullw 62 · psllw 60 · psraw 50 · pxor 40 · por 38 · psubw 36 · movd 78 · punpcklbw 42 · emms 28 · packuswb 14 · psubsw 8 · paddusw 8 · psrlq 6 · pandn 6 · pcmpeqw 6` |
| 3DNow | 0 | 0 | 0 | 0 | 0 | 0 | 无 |

- 展开里所有 `movsd` 279 条都是**字符串**（267 条 `rep movsd` + 12 条无前缀 `movsd`，操作数为空，均在 `sub_507446/sub_507997`），**不是** SSE2；
  展开里 `psrlq` 6 条是 MMX（`mm` 操作数）。所以展开 SSE=0 是准确的，不要按助记符名把 `movsd` 算成 SSE。
- collapsed 的 SSE2 主要函数（AGE，[已核] 字节代表 / [待核-精确计数]）：
  `__pow_pentium4 0x4F2929`（332；`movlpd/movsd/andpd/mulpd/psrlq/pextrw/...`）、
  `start_12 0x50637E`（211）、`start_10 0x503AEE`（101）、`start_9 0x502B0E`（74）、`start_8 0x4F9CBE`（70）、
  `start_7 0x4F9B0E`（68）、`start_11 0x5060BE`（60）、`_modf 0x4E7D90`（33）、`_floor 0x4ED080`（24）、
  `_ceil 0x4EA1E0`（23）、`_memcpy` 的 SSE2 chunk `0x4F113F`（18）、`_memset` chunk `0x4F10B5`（10）、
  `_acos 0x506378`（3）、`___set_fpsr_sse2 0x505D38`（3）、`_cos 0x4F9B08`、`_sin 0x4F9CB8`、`_log 0x502B08`、
  `_atan 0x503AE8`、`_exp 0x5060B8`、`__control87 0x510D62`（各 1–2）。
  - 典型形态（已核字节）：
    - `__ftol2_sse` @0x4E82C0：`fstp qword [esp]` / `cvttsd2si eax, qword [esp]` / `ret`（size 0x1C）；
    - `_modf` @0x4E7D90：`stmxcsr [esp+4]`、`fnstcw [esp]`、`and eax,0x7f80; cmp 0x1f80`、`movapd`/`subsd`/`psrlq`/`psllq` 等；
    - `__pow_pentium4` @0x4F2929：`movlpd`、`andpd`、`mulpd`、`psrlq`、`pextrw`、`movsd` 等。
- AGERC collapsed SSE2 函数：`_memcpy 0x100814D0`（18，`movdqa xmm…`）、`_memset 0x10055EE0`（10）、
  `___set_fpsr_sse2 0x1008C300`（3）、`___clearfp_sse2 0x1007E950`（2）、`___control87_sse2 0x1007E980`（2）、
  `___fclrf_sse2 0x1008C410`（2）、`__ftol2_sse 0x10044F00`（1）、`__statusfp 0x1007E150`、`__set_controlfp 0x1007E3F0`、
  `___get_fpsr_sse2 0x1008C2D0`（各 1）。[待核-来源：6241 代理]
- `__pow_pentium4` / `start_*` 是 CRT 数学 kernel，不是业务代码；业务代码调用的是 `__CI*`（x87）与 `__ftol2_sse` 等。
- 没有任何 `xmm` 出现在展开业务代码；AGERC 展开也没有。

### 3.3 原子 / 内存序

| 形态 | AGE 展开 | AGE 函数数 | AGERC 展开 | 备注 |
|---|---:|---:|---:|---|
| `lock` 前缀 | 20（全 `lock xadd`） | 16 | 0 | 如 0x480038 `lock xadd [eax], ecx` |
| `xadd` | 20 | 16 | 0 | 同上 |
| `lock cmpxchg`（补齐） | 78 | — | 0 | 全部在 `Concurrency::details`（如 0x4EACA0 `_TaskCollection::_SetCancelState`）[待核-精确计数] |
| `lock xadd`（补齐） | 109 | — | 0 | 同上，如 0x4E6EB6 `_Runtime_object::_Runtime_object` |
| `lock or/and`（补齐） | 2 / 1 | — | 0 | 同上 |
| `xchg`（无 lock 前缀，隐式原子） | 6 | 5 | 0 | 如 0x4EC6BB `xchg eax, [esi]` |
| `cmpxchg/cmpxchg8b`（展开） | 0 | 0 | 0 | 只存在 collapsed（78） |
| `lfence/mfence/sfence` | 0 | 0 | 0 | 无 |
| `call/jmp` 目标含 `Interlocked` | 55 调用点 | **30** | 3（import thunk） | 如 0x40505F `call edi ; InterlockedIncrement`、0x40512E `call InterlockedIncrement` |
| `Enter/LeaveCriticalSection` 等 | 335 | **132** | 4（thunk） | `CriticalSection` 相关 |
| `CreateThread` / `_beginthreadex` | 3 调用点 | 3 | 0 | `sub_4025F0` 0x40261A、`sub_47B3A0` 0x47B407、`sub_4B5CF0` 0x4B5FE4 |
| `WaitForSingleObject`/`CreateEvent`/`SetEvent` 等 | 67 | 47 | 0 | 如 `sub_402330` 等 |
| `TlsGetValue/TlsSetValue/TlsAlloc` | 3 | 3 | 4 | AGE 0x4FA951/0x4FCB13/0x4FCB5D；AGERC 4 个 thunk |

- **是否在多线程相关代码**：是——`lock xadd`/`Interlocked` 的调用点分布在 `Concurrency::details`/线程包装/引用计数包装里；
  且 `CreateThread` 出现在 `sub_4025F0`（通用线程创建 helper，caller `sub_402650`）、`sub_47B3A0`（`_beginthreadex`，文件/流）和
  `sub_4B5CF0`（DirectSound `dsCreate`，0x4B5FE4）。`sub_4B5CF0` 的 `.c` 外部调用含 `CreateThread`/`ResumeThread`/`SetThreadPriority`。
  [已核 指令/调用形态；实际是否运行时可达/是否多线程执行 [待核]（另一代理负责）]

### 3.4 字符串 / 块复制

| 形态 | AGE 展开 | AGE 函数数 | AGERC 展开 | 备注 |
|---|---:|---:|---:|---|
| `rep` 全部 | 300 | 159 | 88 | AGE: movsd 267 / stosd 31 / stosw 1 / retn 1；AGERC: stosd 87 / retn 1 |
| `rep movs*` | 267 | 142 | 0 | 如 0x40B227 `rep movsd` |
| `rep stos*` | 32 | 17 | 87（87 函数） | AGE 如 0x40C8E7 `rep stosd`；AGERC 87 个 `_DllMain`/各 export 函数的 RTC 栈填充 |
| `rep cmps/scas/lods` | 0 | 0 | 0 | collapsed 有 `repne scasb 2` 等（见 §14） |
| 无前缀 `movsd` | 12 | 2（`sub_507446`/`sub_507997`） | 0 | 字符串形态（无操作数） |
| 无前缀 `stosd` | 18 | 2 | 0 | 同上 |
| `call/jmp` 目标 `_memcpy` | 202 | — | 0 | `_memset` 185；`_strcpy_s` 91；`_memcpy_0` 43；`__alloca_probe_16` 29；`_strncpy_s` 19；`_strncmp` 16；`_strcat_s` 11；`__alloca_probe` 10 |
| collapsed 的 `_memcpy`/`_memset` | SSE2 chunk（0x4F113F / 0x4F10B5） | — | `_memcpy` 0x100814D0（SSE2） | AGE `_memcpy` 本体 0x4E74B0 是 `rep movsd` 版本；`_memcpy_0` 0x4E78E0 |
| 其他 collapsed 字符串 | — | — | — | `rep movsb 4`、`rep stosb 1`、`movsw`（`__fltout2`）等 [待核-精确计数] |

- 展开代码无 `std`/`cld`；collapsed 有 `cld`（EH handler/`_strrchr` 等）与 `std`（`_strrchr`），DF 需在翻译 CRT 时考虑（或按函数识别）。
- 无 `rep movsq`/`stosq`（32 位目标）。

### 3.5 系统 / 特权 / 特殊

| 指令 | AGE 展开 | AGERC 展开 | 代表（EA/上下文） |
|---|---:|---:|---|
| `cpuid` | 1 | 11 | AGE 0x43AC37 `sub_43AC00`；AGERC 0x10044218 `sub_100441D0` 等 |
| `rdtsc` | 0 | 4 | AGERC 0x1004421A 等；AGE collapsed 1（0x512626，Concurrency UMS） |
| `rdtscp` | 0 | 0 | 无 |
| `int 3`（显式） | 1（0x4EF312 `sub_4EF310`） | 8（`loc_1005148E` 等） | 注释 `; Trap to Debugger`；collapsed 的 `int3` 多为 padding/数据（§1.2） |
| `sysenter/syscall` | 0 | 0 | 无 |
| `in/out` | 0 | 0 | collapsed AGERC 的 1 条 `in al,0x89` 是数据误译（0x1005D4B7） |
| `hlt/cli/sti/smsw/invd/wbinvd` | 0 | 0 | 无 |
| `lfence/mfence/sfence` | 0 | 0 | 无 |
| `prefetch*` | 0 | 0 | 无 |
| `fxsave/fxrstor/xsave` | 0 | 0 | 无 |
| `pause` | 3（0x481BEA/0x481D4F/0x48291F） | 0 | collapsed 4（Concurrency `_SpinWait` 等） |
| `wait` | 7（`sub_412290`、`sub_441410` 等） | 0 | collapsed 53 |
| `pushf/popf` | 0 | 2 / 1（`sub_10044600`） | AGERC 0x100446E5/0x100446EF/0x100446F0 |
| `sahf` | 1（0x4E8CCC `remloop`） | 0 | collapsed 12（CRT x87 比较） |
| `cwde` | 1（0x47711D `sub_477100`） | 1（0x10037082） | |
| `cdq` | 736 | 46 | |
| `large fs:0`（SEH 注册） | 2,293 条 / **706 函数** | 19 条 / 10 函数 | 如 0x40110A `mov eax, large fs:0`；**非 0 的 fs 偏移 = 0，gs = 0** |
| TLS API | 3 函数 | 4 函数 | `TlsGetValue/TlsSetValue/TlsAlloc` |
| `__alloca_probe` / `__alloca_probe_16` | 10 / 29（共 22 函数） | AGERC `j___alloca_probe` 1 | 如 `sub_4B06D0` 0x4B06D8 |
| `__RTC_CheckEsp` / `_RTC_CheckStackVars` / `_RTC_framedesc` | 0 | 938 / 37 / 64 | AGERC 编译带 `/RTC` |
| `_RTC_AllocaHelper@12` / `_RTC_CheckStackVars2@12` | 0 | 1 / 1 | AGERC |

- 全语料助记符里**未见**：`rdtscp sysenter syscall in out hlt cli sti smsw invd wbinvd lfence mfence sfence prefetch* fxsave fxrstor xsave xrstor lahf xgetbv clflush rdmsr wrmsr ud2`。
- `fs:0` 是 SEH 链头（§1.6 的 strip 对象）；不是 TLS（TLS 走 API / 未见 `fs:[2C]`）。

### 3.6 整数边角

| 族 | AGE 展开 | 函数数 | AGERC 展开 | 函数数 | 代表 / 说明 |
|---|---:|---:|---:|---:|---|
| `div` | 65 | 31 | 0 | 0 | 全部 32 位操作数（reg/dword mem）；隐含被除数 `EDX:EAX`（64 位） |
| `idiv` | 267 | 69 | 31 | 5 | 全部 32 位；AGE 如 0x4122FD `idiv ecx`；AGERC `_FindClash@20_0` 等 |
| `mul`（单操作数，EDX:EAX） | 118 | 57 | 0 | 0 | 如 0x407BE5 `mul edx`；未出现 8/16 位 |
| `imul` 单操作数（双输出） | 235 | 113 | 0 | 0 | `imul ecx` 等 |
| `imul` 多操作数（2/3 操作数） | 857 | 243 | 75 | 11 | 如 0x4018A9 `imul ecx, eax`（两模块合计操作数段数：1=235 / 2=923 / 3=9） |
| `shld` | 13 | 4 | 0 | 0 | 0x4D710D `shld edx, eax, 8`；`shrd` 展开 0（collapsed 有 3） |
| `bswap` | 0 | 0 | 0 | 0 | 无 |
| `bsf/bsr` | 0 | 0 | 0 | 0 | 无 |
| `bt/bts/btr/btc` | 0 | 0 | 0 | 0 | collapsed 有 `bt 2` / `bts 2`（AGE 与 AGERC 的 `_strcspn`/`_strpbrk`，构造字符位图） |
| `popcnt/lzcnt/tzcnt` | 0 | 0 | 0 | 0 | 无 |
| `adc` | 51 | 22 | 1 | 1 | 如 0x402469 `adc edx, dword ptr [ebp+var_14+4]` |
| `sbb` | 183 | 111 | 5 | 5 | 如 0x4011D3 `sbb eax, eax` |
| `cmov*` | 0 | 0 | 0 | 0 | 无（collapsed 有 `cmove` 1，`start_9`） |
| `setcc` | 321 | 200 | 16 | 8 | 两模块合计精确：`setnz 117 · seto 102 · setz 55 · setns 23 · setle 16 · setl 7 · setnl 6 · sets 5 · setnle 4 · setb 2` |
| `lea` | 15,266 | 2,251 | 354 | 128 | 需按 §1.1 区分地址运算 vs 普通算术 |
| `xadd` | 20（均 lock） | 16 | 0 | 0 | 见 §3.3 |
| `rol` / `ror` | 144 / 131 | 40 / 29 | 0 / 0 | 0 / 0 | 如 0x40D518 `rol eax, 0Bh` |
| `cdq` / `cwde` / `sahf` | 736 / 1 / 1 | 222 / 1 / 1 | 46 / 1 / 0 | 8 / 1 / 0 | `cdq` 多伴随 `idiv` |
| `not` / `neg` | 59 / 377 | 32 / 173 | 0 / 3 | 0 / 3 | |

- 关键点：**没有 8/16 位 `div`、没有 64 位操作数除法、没有 `cmov`/位扫描/位测试/`popcnt`/`bswap`**；整数边角集合很小。
- 64 位被除数：每个 32 位 `div/idiv` 都是 `EDX:EAX` 形式（含 `cdq` 造符号），翻译时需要显式 `uint64/int64` 除法与溢出/除零处理。

### 3.7 调用 / 跳转相关（仅指令形态；函数边界由另一代理）

| 形态 | AGE 展开 | AGERC 展开 | 代表 |
|---|---:|---:|---|
| `call` direct-symbol | 17,433 | 1,365 | 0x401096 `call _memset` |
| `call` reg | 3,028 | 268 | 0x4010D5 `call edi` |
| `call` mem（`[ebp+…]` 等） | 15 | 12 | 0x4300CF `call [ebp+var_10C]` |
| `call` seg-mem（`ds:…`） | 13 | 644 | AGERC 0x10034CDE `call ds:GetModuleHandleA` |
| `jmp` short | 2,890 | 259 | |
| `jmp` direct-symbol | 3,006 | 800 | |
| `jmp` reg | 26 | 0 | 0x4034EC `jmp eax` |
| `jmp` seg-mem（switch `jpt_*`） | 56（`jmp ds:jpt_*`） | 151 | AGE 0x418BC7；AGERC 0x100383C4 |
| `jmp` mem（`dword ptr [eax+28h]`） | 6 | 0 | 0x4D6D66 |
| `retn` 带 imm | 2,968 | 65 | 如 0x401409 `retn 8`；`retf`/`ret` = 0 |
| `retn` 无操作数 | 2,618 | 138 | |
| `leave` | 33 | 0 | 0x4EC31C 等 |
| `enter` / `pushad/popad` / `push/pop fs,gs` | 0 | 0 | 无 |
| 单条 `jmp` 的 thunk 函数（proc 体 1 条 jmp） | **11** | **99** | AGE 0x4137D1 等；AGERC `sub_1003206E → sub_1003DE10` 等 |
| `jmp` 到符号（尾调用） | 1,664（646 函数） | 351（122 函数） | AGE 0x401536 `jmp sub_4010C0` |
| `jmp` 到 `ds:jpt_*` switch | 56（41 函数） | 6（4 函数） | |

- AGERC 的 99 个单 `jmp` thunk 多为 **import thunk**（`loc_10095112: jmp ds:InterlockedIncrement` 等），是 §1.5 函数地址表/COM/shim 边界的直接样本；
  AGE 的 11 个是 `jmp sub_*` 转发。`call ds:Import` 在 AGERC 有 644 条，AGE 主要用 `mov reg, Import; call reg` / 直接符号。
- 函数归属备注：`proc near` 3,813（AGE）/221（AGERC）；加上 chunk owner 与 label-only 代码，`fnName` 组数为 3,912 / 616。

---

## 4. 生成可行性判断（C. 每族 → C++ 表达/helper/状态/abort）

| 族 | 直接 C++ 表达？ | helper？ | per-thread 状态？ | abort？ | 依据 / 说明 |
|---|---|---|---|---|---|
| 整数算术/位运算/分支/比较/`setcc`/`lea` | ✅ 直接（`uint32/64` + SSA 标志；`lea` 区分地址/算术） | — | — | — | 139 个展开助记符里大头；无 `cmov` |
| `adc/sbb` | 可 SSA（carry/borrow 链） | 或 helper | — | — | 23 个 AGE 函数、188 条 `sbb` 等；量小但常在 64 位算术里 |
| `mul`/单操作数 `imul` | 可用 `uint64_t`/`int64_t` 乘积 | 可选 helper | — | — | 118 + 235 条 |
| `div/idiv` | 需 `uint64_t`/`int64_t` 除法 + 除零/溢出检查 | **建议 helper** | — | 除零/商溢出处可按 UB/abort 处理 | 363 条（AGE+AGERC）；无 8/16 位/64 位操作数 |
| `shld/shrd` | 需跨字移位 | helper | — | — | 13 展开 + 3 collapsed |
| `bt/bts` | C++ 位移位 | 可选 helper | — | — | 只 collapsed（`strcspn`/`strpbrk`） |
| x87 算术/装载/存储/比较/状态 | 不能直接写 `a+b`（有逐函数 x87 栈/状态） | **小 helper 集**（`fld/fstp/fadd/...` 或 SSA 化 double） | ✅ 允许：x87 栈/状态/控制字 | 无（`tbyte` 可由 helper/abort 边界例外） | AGE 18,675 条/482 函数；`fnstsw` 364/72 函数；`fldcw` 94/16 函数全是截断序列；`tbyte` 8/3 CRT |
| x87 超越（`fsin/fcos/fyl2x/fpatan/...`） | 用宿主 `sin/cos/atan2/log/pow` 等 helper | **需 helper** | 可选 | — | 展开 10 条/8 函数；CRT collapsed 有 `f2xm1/fsqrt/frndint/fprem1/fnsave/frstor/fxam/fldpi` 等 |
| x87 st0 跨函数 ABI（`__CI*`/`__ftol2*`） | 不能按 host ABI 直传 | **按内建/专用 helper** | 或 per-thread x87 栈 | 无 | 485 个 AGE 调用点（97 + 388）；5 个 AGERC |
| SSE2（业务/CRT） | 不能用普通 C++ 标量表达式；宿主向量内建/`immintrin` 可直接 | 或少见形态 helper | 若需精确 MXCSR 则 per-thread | 无 | 无展开；collapsed AGE 1,056 / 34 函数，AGERC 41 / 10；都集中在 CRT 数学/内存 |
| MXCSR | — | helper（读写 MXCSR） | ✅ 若保 fenv | — | AGE 22 / 18 函数；AGERC 12 / 7；`_modf` 等用 `stmxcsr & 0x7f80 == 0x1f80` 选快路径，需决定宿主初值/是否 no-op |
| MMX | ✅ 宿主编译器内建（clang 22.1.2 x64 实测 `_m_pmullw/_m_pand/_m_por/_m_paddw/_m_empty` 可编过） | 可选 | 无（`emms` 28 条→no-op） | 无 | AGE 950 / 28 函数全在 `sub_*`；无 AGERC |
| 3DNow | — | — | — | — | 0 |
| `lock`/`xadd`/`cmpxchg`/`xchg`/`Interlocked*` | `std::atomic` 或普通 helper；单线程简化仍需返回旧值 | helper | — | — | 展开 20 lock；collapsed 190 lock（ConcRT）；Interlocked 55 调用点/30 函数 |
| `rep movs/stos`、无前缀 `movsd/stosd` | 可用 `memcpy/memset` 或 helper；`rep` 计数/DF 需处理 | ✅ helper | — | — | 展开 300 + 88；无 `cld/std` 展开；collapsed CRT 有 `std/cld` |
| `cpuid`/`rdtsc` | 需 helper（或固定返回值） | ✅ | — | — | 展开 1+4/等；collapsed 有 cpuid/rdtsc |
| `int 3` | — | — | — | ✅ **abort/通知** | 展开 1（AGE）+8（AGERC）；`; Trap to Debugger` |
| `fs:0`（SEH 注册） | 丢弃（§1.6） | — | — | — | 2,293 条 / 706 函数（AGE） |
| `alloca_probe` | 需 arena 分配/动态栈识别 | ✅ helper | — | 无法识别的按 abort | 39 调用点 / 22 函数 + AGERC 2 |
| AGERC `/RTC` 检查 | 需 strip/映射到 host 检查/丢弃 | 可选 | — | — | `_RTC_CheckEsp` 938、`_RTC_CheckStackVars` 37、framedesc 64、`rep stosd` 87 |
| 间接 `call/jmp` | 函数地址表/shim | ✅ | — | 查不到目标→abort（§1.5） | AGE 非直接 call=3,056（reg 3,028 + mem 15 + seg 13）；AGERC 非直接 call=924（seg 644 + reg 268 + mem 12）；thunk 110；switch jpt 62 |

**对“浮点统一退化为 double”的评估（[已核] 计数 / [待核] 可观察影响）**：
- 受影响面不是“只有系统库”：
  - AGE 展开 `x87 18,675 / 482 函数`，其中 `sub_*` 业务 18,580 条、命名(CRT/Concurrency) 仅 95 条；
  - x87 算术 4,818 条 / 247 函数（`sub_*` 4,796 条 / 229 函数）；
  - 4/8 字节落盘的“多步算术”候选 **177 函数**；带比较的 **54 函数**。
- 主要热点（x87 算术条数，AGE）：`sub_4CCFB0(438)`、`sub_4CE040(417)`、`sub_4CBA60(193)`、`sub_4DBAE0(166)`、`sub_49AA30(163)`、
  `sub_49CC10(153)`、`sub_4A07F0(153)`、`sub_4DE700(147)`、`sub_4B06D0(117)`、`sub_49BCC0(114)`、`sub_4DDEB0(104)`、`sub_4CB570(101)`、
  `sub_4DAE30(90)`、`sub_4A5A60(74)`、`sub_469260(70)`、`sub_4CAF40(69)`、`sub_4E03E0(64)`、`sub_4E0DC0(64)`、`sub_4675A0(63)`、`sub_45FF00(61)`。
  典型子系统（用 `.c`/vtable 线索，[待核] 语义）：`sub_4CCFB0`/`sub_4CCC60` = Live2D `BDAffine` vtable 方法；
  `sub_4CE040` 的 caller `sub_4CEF60` 属 `BDBoxGrid` vtable；`sub_4C1EA0` 的 caller `sub_4C87B0` 属 `DDTexture` vtable；
  `sub_49AA30` = `D3DXMatrix*` 调用者；`sub_4B06D0` = `D3DXCreateEffectFromResourceA` + `sprintf_s`（渲染 effect）。
  ⇒ **渲染/Live2D/数学是主要受影响面**。
- x87 超越函数（会与 double 版差异更大）：`sub_4C8D00`（`fcos`，clamp 的 `cos` 包装）、`sub_4CCC60`（`fsin/fcos`，BDAffine）、
  `sub_4CF190`（`fpatan`，`atan2` 包装）；以及 CRT `__CIsin/__CIcos/__CIlog/__CIpow/__CIatan/__CIexp/__CIfmod` 的 collapsed 实现。
- 控制字：AGE 的 94 条 `fldcw` 全是编译器截断序列，**没有**用户级精度/舍入控制；因此“统一 double + 默认 fenv”在**展开 AGE** 上
  不会因 `fldcw` 产生精度策略冲突；但 x87 内部 80 位中间结果的差异仍存在（见 177 函数）。
- AGERC 业务 `_FindClash@20_0` 有 23 条 x87（含 `fild/fstp/fdiv/fcomp/fnstsw`），是 AGERC 唯一展开 x87 函数；
  其 collapsed CRT 里还有大量 fenv/MXCSR 例程（`__set_statfp` 21、`__control87` 等）。
- 结论：**C++ 生成可行**；“统一 double”是**语义裁决**（方案已声明，但按 `AGENTS.md §12.6` 需在需求单/文档显式留痕），
  影响面按静态计数为 482 函数/18,675 条 x87（AGE），叠加 CRT collapsed。无法仅凭静态断言“无可见影响”，需选代表函数做差分运行。

**“不可用 C++ 表达/成本高”的小集合判断**：
- 没有发现“完全不可表达”的指令形态。成本高的形态及规模：
  1. x87 栈/状态（18,675 条/482 函数；若不做 SSA 化则 per-thread 状态 + helper）；
  2. x87 st0 ABI helper 调用点（485）；
  3. SSE2 CRT 数学 kernel（AGE 1,056 条/34 函数；`__pow_pentium4` 332 条；AGERC 41/10）；
  4. MXCSR 快路径条件（22+12 条；依赖宿主初值/全局标志 0x55F2E4/0x55F2E8）；
  5. MMX 950 条/28 函数（渲染图像处理；内建可编过）；
  6. AGERC `/RTC` 检查（938+37+...；依赖 guest ESP/EBP）；
  7. `alloca_probe` 39 调用点/22 函数。
- 上述都按**函数/调用点**计数是小集合（相对 3,813/221 个 proc 函数 + 千级 collapsed 函数）；触发 §3.2“超出小集合”的
  只有两类**语义**问题：x87 扩展精度影响面、线程模型，而不是指令覆盖本身。

---

## 5. 原型候选函数（不同族/区域；EA 为函数起点）

> 建议覆盖点 = 该函数能一次性验证的形态。区域标注除显式证据外均为 `[待核]`（来自 `.c`/调用/字符串线索）。

| 区域 | EA / 名字 | 规模与关键读数（展开） | 代表形态 | 建议覆盖点 |
|---|---|---|---|---|
| 系统库 / 块复制 | AGE `_memcpy` **0x4E74B0**（SSE2 chunk **0x4F113F**）、`_memset` **0x4E7400**（chunk **0x4F10B5**） | 被调 202/185 次；本体的 string 路径 + SSE2 chunk（18/10 SSE2） | `rep movsd` / `movdqa xmm` [collapsed] | 翻译 vs 替换 CRT；`rep` 计数/DF；SSE2 |
| 系统库 / 浮点转换 | AGE `__ftol2_sse` **0x4E82C0**、`__ftol2_sse_excpt` **0x4E82DC**、`__ftol2` **0x4E82F6** | 调用 386/2 次；st0 入参 | 0x4E82D2 `fstp qword [esp]` → 0x4E82D5 `cvttsd2si`；fallback 有 `fnstcw/fldcw/fistp` | st0 ABI、MXCSR/x87 控制字、快速/慢速路径 |
| 系统库 / x87 数学 | AGE `__CIsqrt` **0x4E7F70**、`__CIsin` **0x4E9DA0**、`__CIpow` 等 | 97 个调用点；st0 入/出 | 0x4E7F73 `fst qword [esp]`；调用点 0x42D1CB `fld [var]` → 0x42D1CE `call __CIsqrt` | st0 约定、per-thread x87 栈/内建 |
| 系统库 / SSE2 数学 | AGE `__pow_pentium4` **0x4F2929** | collapsed 332 SSE2 | `movlpd/andpd/mulpd/psrlq/pextrw/movsd` | SSE2 内建、宿主 x64 编译 |
| 系统库 / MXCSR | AGE `_modf` **0x4E7D90** | collapsed 33 SSE2 + stmxcsr | 0x4E7DA0 `stmxcsr`、0x4E7DB5 `fnstcw`、`and eax,0x7f80; cmp 0x1f80` | MXCSR/x87 CW 快路径、fenv 决策 |
| 业务 / 渲染(Live2D) | AGE `sub_4CCFB0` **0x4CCFB0** | 1,103 条；x87 682 / 算术 438；call 11 条（8 个直接目标）；vtable `BDAffine` | `fld dword ptr [edi]`、`fsub dword ptr [eax+4]`、`fmulp` | x87 栈 SSA/helper、vtable（取址表） |
| 业务 / 渲染(Live2D) | AGE `sub_4CE040` **0x4CE040** | 1,200 条；x87 1,010 / 算术 417 / `fnstsw` 24 | `fldz`、`fmulp st(2),st`、`fnstsw ax` | x87 比较+分支、扩展精度中间值 |
| 业务 / 渲染(D3DX effect) | AGE `sub_4B06D0` **0x4B06D0** | 3,606 条；x87 492 / 119；`rep` 11；`idiv` 12；`__alloca_probe`；31 间接 | `fdiv [ebp+var_D0]`、`idiv esi`、`rep movsd`、`fnstcw` | 大函数 + alloca + 间接调用 + 多族 |
| 业务 / 渲染(D3DXMatrix) | AGE `sub_49AA30` **0x49AA30** | 1,137 条；x87 630 / 166；`rep` 12；`div/idiv` | `fld dword ptr [ebx+18h]`、`fmul st,st(4)`、`rep movsd`、`j_D3DXMatrix*` | x87 栈深、矩阵数学、字符串 |
| 业务 / 渲染(MMX) | AGE `sub_44AD70` **0x44AD70** | 167 条；MMX 31；`rep movsd` 1；`imul/cdq` | 0x44AECE `movq mm0, [ebp+var_24]`、`pcmpeqw/pand/paddw/psrlw/pmullw` | MMX 内建、`emms`、64 位打包 |
| 业务 / 渲染(MMX 热点) | AGE `sub_44C900` **0x44C900** | 288 条；MMX 123 | `__m64`/mm 运算 [c] | MMX 大量用例 |
| 业务 / 数学(x87 超越) | AGE `sub_4C8D00` **0x4C8D00**、`sub_4CF190` **0x4CF190** | 28 / 17 条；`fcos` / `fpatan` + `fnstsw` | 0x4C8D2E `fcos`；0x4CF1A1 `fpatan` | x87 超越 helper、比较 |
| 业务 / 渲染(截断控制字) | AGE `sub_4C1EA0` **0x4C1EA0** | 615 条；x87 120 / 控制 30；`fldcw` 20；caller `DDTexture` vtable | 0x4C2073 `fnstcw` → 0x4C207A `or eax,0C00h` → 0x4C2084 `fldcw` → 0x4C2087 `fistp` | `fldcw` 截断模式、重复转换 |
| 业务 / 整数边角 | AGE `sub_447810` **0x447810** | 2,949 条；`imul` 70 / `idiv` 60 / `cdq` 68 / x87 172；`jpt_*` switch | 0x4478AE `imul edx,eax`、0x4478CF `idiv [esi+2024h]`、switch | 64 位除法、imul、switch jpt |
| 业务 / 位运算+字符串 | AGE `sub_40CD10` **0x40CD10** | 1,006 条；`rep` 12；`rol/ror`；`mul`/`seto` | 0x40CFF3 `rep movsd`、0x40D518 `rol eax,0Bh`、0x40CF7F `mul edx` | 旋转/mul、字符串、数据解码 |
| 音频 / x87 截断 | AGE `sub_4B5A30` **0x4B5A30** | 34 条；x87 8 / 控制 3；`fldcw`；被 `dsPlay` 调用 | 0x4B5A5A `fild [ebp+var_4]`、`fadd dbl`、`fnstcw`/`fldcw`/`fistp qword` | 音频时间换算 + 截断 |
| 音频 / MCI 混音 | AGE `sub_404610` **0x404610** | 82 条；x87 11 / 算术 3 / 控制 3；`mciSendCommandA` | 0x4046A3 `fnstcw` → `fldcw` → 0x4046B5 `fistp qword` | 音频 + x87 控制字 / MCI shim |
| 音频 / DirectSound 初始化 | AGE `sub_4B5CF0` **0x4B5CF0** | 313 条；34 个调用；**0x4B5FE4 `CreateThread`**；加载 DSOUND.DLL | 音频 COM/函数指针 + 线程创建 | 线程模型（单线程前提反证候选）+ shim |
| 音频 / dsPlay | AGE `sub_4B6020` **0x4B6020** | 53 条；4 个调用 | 间接调用 COM/加载函数指针 | 音频控制、间接目标表 |
| IO / 文件 | AGE `sub_401410` **0x401410** | 86 条；`CreateFileA`/`SetFilePointer`/`GetFileSize` | Win32 shim 调用 | 32 位 handle/路径、IO shim |
| IO / 文本（脚本/格式化，[待核]） | AGE `sub_4017F0` **0x4017F0** | 234 条；13 个 call；`imul` 3；`wsprintfA`（07 线索） | 0x4018A9 `imul ecx,eax`、字符串格式化、`operator new` | 文本/格式化 + 分配器/异常边界 |
| 原子/引用计数 | AGE `sub_480030` **0x480030**、`sub_405050` **0x405050** | 4 / 21 条；`lock xadd` / `InterlockedIncrement/Decrement`（经寄存器） | 0x480038 `lock xadd [eax], ecx`；0x40505F `call edi ; InterlockedIncrement` | 原子语义（返回旧值）、间接 import |
| 系统/特殊 | AGE `sub_43AC00` **0x43AC00**（`cpuid`）、`sub_4EF310` **0x4EF310**（`int 3`） | 52 / 2 条 | 0x43AC37 `cpuid`、0x4EF312 `int 3` | cpuid helper；trap→abort |
| 业务 / UI/事件 | AGE `sub_4057B0` **0x4057B0**（`SendMessageA`/`Sleep` + x87） | 600 条；x87 9；74 调用 | `fldz`/`fst`/`fstp` + Windows 消息 | UI/循环 + 浮点 |
| AGERC / UI+x87+整数 | AGERC `_FindClash@20_0` **0x10035D60** | 347 条；x87 23 / 算术 10；`idiv` 3；`imul` 18；`rep stosd` | 0x1003616D `fild`、0x100361B9 `fchs`、0x100361C1 `fnstsw`、`idiv dword_10103D20[...]` | AGERC 业务 x87 + RTC + 64 位除法 |
| AGERC / UI 导出 | AGERC `_ShowDialog@12_0` **0x10034D90**、`_DllMain@12_0` **0x10034CA0** | 27 / 41 条；`rep stosd`（RTC 栈填充） | `rep stosd` + 调用 | DLL 导出/shim、RTC 初始化 |
| AGERC / 系统检测 | AGERC `sub_100441D0` **0x100441D0**、`sub_10044600` **0x10044600** | 77 / 192 条；`cpuid` 2/7、`rdtsc` 2、`pushf/popf`、`setcc` 9 | 0x10044218 `cpuid`、0x1004421A `rdtsc`、0x100446E5 `pushf` | cpuid/rdtsc/标志寄存器 helper |
| AGERC / 整数 | AGERC `sub_1003FDF0` **0x1003FDF0** | 524 条；`idiv` 16 / `cdq` 16 / 93 调用 | `cdq`+`idiv` | 64 位被除数除法 |
| AGERC / SSE2 | AGERC `_memcpy` **0x100814D0**、`_memset` **0x10055EE0** | collapsed 18 / 10 SSE2 | `movdqa xmm…` | AGERC SSE2（[待核-来源]） |

---

## 6. 方案需细化 / 明确的地方（期望不改策略）

1. **§3.1.2 的指令覆盖清点必须定义“数据源包含 COLLAPSED”**：
   - `.lst` 展开行只有 298,008 / 17,340 条；collapsed 补出 60,859 / 75,156 条。
   - 若不补：会错误得出“无 SSE/SSE2/MXCSR、无 `cmpxchg`、无 `fnsave/frstor/f2xm1/fsqrt/frndint`”等结论。
   - 建议口径写死：**展开 `.lst` + 按 EA 从 PE 字节重解码 COLLAPSED（并标线性扫描噪声）**。
2. **§1.7 的“统一 double”需把影响面写成显式裁决**：
   - 依据 `AGENTS.md §12.6`：x87/浮点精度偏离必须显式裁决；
   - 建议把“AGE 18,675 条 x87 / 482 函数；177 个多步算术+内存落地候选；0 个用户 10 字节 `tbyte`”写进需求单/文档，并选代表函数做差分运行；
   - 明确 x87 比较（`fnstsw` 364/72 函数）与 `fldcw` 截断（94/16 函数）的处理方式（直接 C++ 比较/转换 or per-thread status/CW）。
3. **§1.7/§1.8 补上 MXCSR 与 SSE2 CRT 的边界**：
   - `stmxcsr/ldmxcsr` 22+12 条；`_modf/_cos/_sin/_log/_atan/_exp/_pow/_ceil/_floor` 等用 `stmxcsr & 0x7f80 == 0x1f80`（+ x87 CW 默认掩码）选快路径；
   - 需要规定宿主初值、是否 no-op、以及全局标志 `0x55F2E4/0x55F2E8`（CRT 初始化写）如何取值；
   - SSE2 仅出现在 CRT 数学/内存（AGE 34 函数、AGERC 10 函数），建议决定“翻译为 SSE2 内建”还是“用 host 运行时替换”并记录行为取舍。
4. **§1.2 需要为 CRT 的 st0 helper 加一条显式例外**：
   - `__CI*` 97 个调用点 + `__ftol2*` 388 个调用点（AGE）以 st0 传参/返回；AGERC 5 个 `__ftol2*`；
   - 这不是 §1.2 所说的“跨函数只通过 host ABI 参数/返回值”，建议把它们定义为**编译器内建**（或 per-thread x87 栈的例外），不要当作普通 guest 函数签名。
   - 同时：guest 函数返回 `float/double` 走 `st0`（MSVC x86 约定），host 侧要映射到 host ABI 返回值。
5. **§1.8 的向量范围补 MMX 与 MXCSR**：
   - 950 条 MMX / 28 函数在 `sub_*` 业务（渲染/图像），不在 §1.8 列举的“SSE/SSE2”里；
   - 宿主 clang 22.1.2 x64 实测 `_m_*` + `__m64` 可编译（`mmx_test.cpp` exit 0），建议明确可用向量内建/helper。
6. **§1.4/§3.1.6 的线程边界**：
   - 单线程前提与 `CreateThread`（含 audio `sub_4B5CF0` 0x4B5FE4、`sub_4025F0` 0x40261A、`sub_47B3A0` 0x47B407）、
     `Interlocked*` 55/30、CS 335/132、Wait/Event 67/47、TLS API 3+4、collapsed ConcRT `lock xadd/cmpxchg` 190 并存；
     建议方案把“单线程”写成**可验证前提**并在 §3.1.6 给出验证/排除方法（本报告只给静态证据，不裁决）。
7. **§1.3 的 alloca 与 AGERC `/RTC`**：
   - `__alloca_probe(_16)` 39 调用 / 22 函数；AGERC `/RTC` 的 `__RTC_CheckEsp` 938、`_RTC_CheckStackVars` 37、
     `_RTC_framedesc` 64、`rep stosd` 87、`@_RTC_AllocaHelper@12` 1 —— 都依赖 guest ESP/EBP；
   - 请在 §1.3 明确这些是“机械识别并丢弃/映射”的对象，否则“不存在 guest ESP/EBP”与 AGERC 现实冲突。
8. **§1.5 的函数地址表要覆盖 thunk/import thunk**：
   - AGERC 99 个单 `jmp` 函数（多为 `jmp ds:Import`）+ AGE 11 个 `jmp sub_*`；`call ds:Import` AGERC 644；
   - `jmp` 到 `ds:jpt_*` switch 56/6；`jmp reg` 26、`jmp [mem]` 6；非直接 `call` AGE 3,056 / AGERC 924。
9. **§1.8 字符串的 DF 处理**：
   - 展开无 `std/cld`，但 collapsed CRT 的 `_strrchr` 有 `std`、EH handler 有 `cld`；若要翻译 CRT，需按函数建模 DF 或识别为 host `strrchr`。
10. **§3.1.2/§3.1.5 AGERC 来源**：
    - `.lst` 源自 f48d（debug-unpacked，external-only），磁盘资产是 6241（改文案 install 版）；
    - 建议明确“指令形态/EA 锚以 .lst（f48d）为准；执行/字符串数据以哪份二进制为准”，否则 AGERC 的 pin/行为验证会落到不同字节上。
    - 本报告已用 17,340 条展开指令的助记符 99.93% 对齐证明**代码段**一致，但这只覆盖代码指令，不覆盖数据/文案。

---

## 7. 硬反证候选 / 可能推翻策略的地方

> 以下只给证据与选项，不裁决；区分“必须改策略”与“只改文字/加例外”。

1. **多线程前提（§1.4 / 前提 4）—— 最强候选 [待核 运行期]**：
   - `CreateThread` 3 个函数：`sub_4025F0`（0x40261A，通用线程创建 helper，caller `sub_402650`）、
     `sub_47B3A0`（0x47B407，`_beginthreadex`，文件/流）、`sub_4B5CF0`（0x4B5FE4，DirectSound `dsCreate`；`.c` 外部调用 `CreateThread/ResumeThread/SetThreadPriority`）。
   - 同步：`Interlocked*` 55 调用点/30 函数、`Enter/LeaveCriticalSection` 335/132、`WaitForSingleObject/Event` 67/47；
     collapsed ConcRT 还有 `lock xadd 109`/`lock cmpxchg 78`（全部在 `Concurrency::details`）。
   - 结论：**只要这些路径可达，前提 4 就不成立**；需要另一代理用运行期/调用图核实“可达性”；若不可达，请把该结论写成“未使用的链接代码”。
2. **x87 st0 跨函数 ABI（§1.2 “跨函数只通过 host ABI 参数/返回值”）—— 直接反例，但可小范围修复**：
   - 485 个调用点（97 个 `__CI*` + 388 个 `__ftol2*`）用 st0 传参/返回；`__CIsqrt` prologue `fst qword ptr [esp]`（0x4E7F73），
     `__ftol2_sse` `fstp qword [esp]; cvttsd2si`（0x4E82D2/D5）；调用点 `fld [var]; call __CIsqrt; fstp [var]`（0x42D1CB/CE/D3）。
   - 选项：把 CRT helper 定成内建（非 guest 函数）、或在 per-thread x87 状态上保留 st0 通道；**不必然推翻策略，但方案文字必须加例外**。
3. **`.lst` 展开视图不完备（§3.1.2 / 语料口径）—— 方法反例**：
   - 60,859 / 75,156 条指令只在 COLLAPSED；SSE2/MXCSR/`lock cmpxchg`/`fnsave/frstor/f2xm1/fsqrt/frndint/fxam/fldpi` 等只在补齐里；
   - 如果按“只统计 `.lst` 真实指令行”执行 §3.1.2，会漏掉这些。**改口径即可（PE 字节 + capstone）**，不改策略。
4. **AGERC 二进制与 `.lst` 不同源（前提“配套模块 AGERC.DLL”）—— 来源反例**：
   - `.lst` SHA f48d…、磁盘 `corpus/assets/agerc/AGERC.DLL` SHA 6241…；`assets.json` 说明后者是改文案的 install 版；
   - 代码段 99.93% 指令对齐，但数据/字符串可能不同；执行/文本相关结论不能直接套用。建议裁决 AGERC 的“执行源”与“语料源”分别是谁。
5. **AGERC `/RTC` 与“不存在 guest ESP/EBP”（§1.3）—— 机械冲突（可丢弃）**：
   - 938 次 `__RTC_CheckEsp`、37 次 `_RTC_CheckStackVars`、64 个 `_RTC_framedesc`、87 次 `rep stosd`；这些检查要么丢弃、要么改用 host 检查；
     不是不可克服，但 §1.3 需写明“RTC 检查属于编译器插桩，按丢弃处理”否则读代码时会把它当语义。
6. **x87 扩展精度影响面（§1.7）—— 不是可行性反证，是语义取舍**：
   - 482 函数/18,675 条 x87 在 AGE 展开，177 个“多步算术+落盘”候选；主要落在 Live2D/D3DX/数学。
   - “统一 double”会改变中间精度/超越函数结果；是否可接受需显式裁决（`AGENTS §12.6`），不属于“指令无法表达”。

---

## 8. 待核（缺证据/需运行期）

- **运行期可达性**：`CreateThread`/`Interlocked*`/CS/Wait/Event/TLS 的调用路径是否真跑；`Concurrency::details`（`lock xadd/cmpxchg`）是否被使用；
  DirectSound 线程是否启用（配置 `sound:UseDirectSound`）。
- **实际数值影响**：“统一 double”对 Live2D/D3DX/数学/音频的可见差异（需选代表函数做 A/B 运行；本轮未运行）。
- **AGERC f48d 原二进制**：磁盘缺位（仅 6241 改文案版）；AGERC collapsed 读数为 6241 代理；若需严谨，应从 6241/归档取得 f48d 并复跑。
- **MXCSR/x87 CW 初值**：`0x55F2E4`/`0x55F2E8` 等 CRT 全局的初始化路径与目标语义（展开不执行其 CRT 初始化时如何取值）。
- **collapsed 线性扫描精确计数**：含数据/填充假阳性（已见 `in al,0x89`、`aam`、末尾 0xCC 的 `int3`）；上文标为“上界”的计数需按函数级 CFG 重算才可当精确值。
- **语义归属**：`sub_4CE040`/`sub_4DBAE0`/`sub_4B06D0`/`sub_49AA30` 等子系统（Live2D/D3DX/音频/数学）由 `.c`/vtable/调用线索推断，标 [待核]；
  所有“函数/族影响面”都只是静态下界（间接调用未解析）。
- **`__CIsqrt` 等是否属于“必须翻译”还是“可替换为 host libm”**：取决于 §1.7 的语义取舍与 `type_info`/行为一致性要求；本轮不裁决。
- **`std/cld` 的 DF 状态**：展开无；collapsed `std` 只在 `_strrchr`、`cld` 在 EH/`_strrchr` 等；若翻译这些 CRT 函数需建模 DF 或替换。
- **AGERC 的 `/RTC` 是否只在调试版（f48d）存在、install 版是否相同**：需核对两份二进制的 RTC 区域；本报告基于 6241 代理。

---

### 附：一句话给父级

指令形态“集合小、可生成”成立；但请把 **COLLAPSED 补齐**、**x87 st0 helper ABI**、**x87 80 位影响面**、
**AGERC 来源（f48d vs 6241）**、**多线程证据**、**AGERC `/RTC`** 这六项纳入方案细化/裁决清单，
再决定是否进入原型生成；其中“多线程”、x87 精度影响属于语义层，其余属于口径/机制层。
