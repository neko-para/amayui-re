# AGE 5,550 函数组：指令 / 形态分布与逐指令 emitter 优先级（只读）

> 2026-12-21 / 只读调查（不构建、不跑 CTest、不改语料/源码/文档）。
> 输入：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`、`.tmp/age-abi-all/groups.tsv`、`.tmp/age-abi-all/group-ranges.tsv`。
> 复现：`python3 .tmp/age-codegen/parse_lst.py && python3 .tmp/age-codegen/decode_ranges.py && python3 .tmp/age-codegen/census.py && python3 .tmp/age-codegen/forms.py && python3 .tmp/age-codegen/families.py && python3 .tmp/age-codegen/report_data.py && python3 .tmp/age-codegen/make_report.py`（脚本会在本目录生成中间 `*.pkl`）。collapsed 用 `ndisasm 3.02`（本机 `/opt/homebrew/bin/ndisasm`；无 capstone）。
> 口径：**5,550 组 = proc 3,813 + collapsed 1,676 + label 61**；指令 **359,528**（expanded 298,299 + RANGE 解码 61,229；后者含 4 个 proc 组的 57 条 chunk）。`game`=kind=proc（**297,651**，含 8,504 条 `FUNCTION CHUNK` 指令）；`library`=collapsed+label（**61,877**）。`groups.tsv` 的 `static_insns` 合计 359,158；差异见 §5。

## 1–2. Mnemonic / 归一化形态 Top 40

Distinct：mnemonic all **215** / game **129** / library **186**；形态 all **507**。`#` 左右分别按 all 排序；每侧均为 all / game(proc) / library(collapsed+label)。mnemonic 未做别名合并：`ret`(1,563) 与 `retn`(5,589) 分列（合并 7,152）；ndisasm 的 collapsed 侧用 `jz/jnz`，旧摘要的 capstone 侧用 `je/jne`。

| # | mnemonic | all | game | lib | form | all | game | lib |
|---:|---|---:|---:|---:|---|---:|---:|---:|
| 1 | `mov` | 114,843 | 99,970 | 14,873 | `push(r32)` | 39,021 | 33,480 | 5,541 |
| 2 | `push` | 54,108 | 45,338 | 8,770 | `mov(r32,m_mem)` | 28,791 | 25,630 | 3,161 |
| 3 | `call` | 25,414 | 20,433 | 4,981 | `mov(r32,r32)` | 22,813 | 18,702 | 4,111 |
| 4 | `lea` | 17,510 | 15,261 | 2,249 | `call(sym)` | 21,557 | 17,376 | 4,181 |
| 5 | `pop` | 17,439 | 14,164 | 3,275 | `mov(r32,m_frame)` | 21,525 | 19,106 | 2,419 |
| 6 | `cmp` | 14,341 | 10,848 | 3,493 | `pop(r32)` | 17,435 | 14,164 | 3,271 |
| 7 | `add` | 12,151 | 10,610 | 1,541 | `push(imm)` | 13,505 | 11,757 | 1,748 |
| 8 | `jz` | 8,611 | 6,000 | 2,611 | `mov(m_frame,r32)` | 13,411 | 11,966 | 1,445 |
| 9 | `test` | 8,276 | 5,981 | 2,295 | `mov(m_mem,r32)` | 10,848 | 9,421 | 1,427 |
| 10 | `jmp` | 8,210 | 5,969 | 2,241 | `lea(r32,m_mem)` | 9,278 | 7,979 | 1,299 |
| 11 | `xor` | 7,325 | 5,603 | 1,722 | `jz(rel_sym)` | 8,611 | 6,000 | 2,611 |
| 12 | `jnz` | 7,076 | 5,032 | 2,044 | `lea(r32,m_frame)` | 8,232 | 7,282 | 950 |
| 13 | `sub` | 6,690 | 5,803 | 887 | `jmp(rel_sym)` | 7,719 | 5,879 | 1,840 |
| 14 | `retn` | 5,589 | 5,545 | 44 | `jnz(rel_sym)` | 7,076 | 5,032 | 2,044 |
| 15 | `fstp` | 4,958 | 4,704 | 254 | `xor(r32,r32)` | 6,983 | 5,382 | 1,601 |
| 16 | `fld` | 4,757 | 4,498 | 259 | `add(r32,imm)` | 6,913 | 5,921 | 992 |
| 17 | `inc` | 2,923 | 2,054 | 869 | `test(r32,r32)` | 5,975 | 4,340 | 1,635 |
| 18 | `and` | 2,316 | 1,263 | 1,053 | `mov(m_mem,imm)` | 4,211 | 3,714 | 497 |
| 19 | `movzx` | 2,009 | 1,489 | 520 | `mov(m_frame,imm)` | 4,071 | 3,578 | 493 |
| 20 | `or` | 1,950 | 1,204 | 746 | `mov(r32,imm)` | 3,750 | 3,180 | 570 |
| 21 | `shl` | 1,823 | 1,702 | 121 | `cmp(r32,r32)` | 3,410 | 2,727 | 683 |
| 22 | `fmul` | 1,654 | 1,630 | 24 | `call(r32)` | 3,249 | 3,028 | 221 |
| 23 | `jl` | 1,594 | 1,439 | 155 | `fstp(m_frame)` | 3,144 | 2,987 | 157 |
| 24 | `fst` | 1,583 | 1,558 | 25 | `sub(r32,r32)` | 3,124 | 2,800 | 324 |
| 25 | `ret` | 1,563 | 3 | 1,560 | `retn(imm)` | 2,971 | 2,970 | 1 |
| 26 | `dec` | 1,389 | 970 | 419 | `cmp(m_mem,imm)` | 2,802 | 2,333 | 469 |
| 27 | `jle` | 1,198 | 1,191 | 7 | `add(r32,r32)` | 2,730 | 2,524 | 206 |
| 28 | `imul` | 1,191 | 1,091 | 100 | `retn()` | 2,617 | 2,574 | 43 |
| 29 | `sar` | 1,113 | 1,042 | 71 | `cmp(r32,imm)` | 2,566 | 1,916 | 650 |
| 30 | `fadd` | 1,093 | 1,052 | 41 | `inc(r32)` | 2,453 | 1,833 | 620 |
| 31 | `shr` | 976 | 852 | 124 | `sub(r32,imm)` | 2,371 | 1,940 | 431 |
| 32 | `fild` | 962 | 931 | 31 | `fld(m_frame)` | 2,087 | 1,941 | 146 |
| 33 | `jge` | 939 | 937 | 2 | `fld(m_mem)` | 1,882 | 1,795 | 87 |
| 34 | `cdq` | 759 | 736 | 23 | `mov(m_fs,r32)` | 1,609 | 1,587 | 22 |
| 35 | `fxch` | 731 | 699 | 32 | `jl(rel_sym)` | 1,594 | 1,439 | 155 |
| 36 | `jb` | 647 | 644 | 3 | `shl(r32,imm)` | 1,506 | 1,402 | 104 |
| 37 | `jns` | 553 | 506 | 47 | `movzx(r32,m_mem)` | 1,357 | 969 | 388 |
| 38 | `fsub` | 534 | 525 | 9 | `jle(rel_sym)` | 1,198 | 1,191 | 7 |
| 39 | `neg` | 520 | 377 | 143 | `cmp(r32,m_mem)` | 1,183 | 897 | 286 |
| 40 | `faddp` | 435 | 427 | 8 | `and(r32,imm)` | 1,168 | 834 | 334 |

Top-40 形态覆盖 **306,746 / 359,528 = 85.32%**；Top-20 72.80%、Top-80 93.37%、Top-160 98.29%。Top-40 mnemonic 覆盖 **96.72%**（347,753 条）。形态规则：寄存器 r8/r16/r32/mm/xmm/st；内存 `m_frame`（ebp/esp 基址，含 index）、`m_mem`、`m_fs`/`m_gs`（段内存，**不区分访问宽度**）；direct `call`→`sym`、direct jcc/jmp→`rel_sym`、其余立即数→`imm`；`rep`/`lock` 前缀保留。见 §5 的形态局限。

## 3. 特殊语义族（指令数与“至少含 1 条”的函数数；各类重叠，函数数不可相加）

| family | instr | game | lib | funcs | funcs game | funcs lib |
|---|---:|---:|---:|---:|---:|---:|
| x87 (f*, wait) | 19,609 | 18,580 | 1,029 | 572 | 436 | 136 |
| SSE/MMX | 2,012 | 953 | 1,059 | 67 | 31 | 36 |
| — MMX | 922 | 922 | 0 | 28 | 28 | 0 |
| — SSE | 1,090 | 31 | 1,059 | 67 | 31 | 36 |
| string (rep/repne/movs/stos/...) | 433 | 329 | 104 | 193 | 158 | 35 |
| div/idiv/mul | 556 | 450 | 106 | 198 | 144 | 54 |
| atomic/lock | 278 | 28 | 250 | 181 | 23 | 158 |
| FS segment (`fs:` memory) | 2,332 | 2,293 | 39 | 722 | 706 | 16 |
| GS segment (`gs:` memory) | 0 | 0 | 0 | 0 | 0 | 0 |
| GS-cookie helper call (`call sub_4E73EB`) | 1,144 | 1,144 | 0 | 720 | 720 | 0 |
| call/jmp indirect | 4,348 | 3,147 | 1,201 | 1,681 | 947 | 734 |
| — indirect reg | 3,280 | 3,054 | 226 | 987 | 901 | 86 |
| — indirect mem | 1,068 | 93 | 975 | 760 | 66 | 694 |
| int3/trap | 16 | 1 | 15 | 16 | 1 | 15 |
| system (cpuid/rdtsc/pause/in) | 11 | 4 | 7 | 10 | 4 | 6 |
| cmov/setcc | 601 | 321 | 280 | 285 | 200 | 85 |
| adc/sbb | 331 | 234 | 97 | 193 | 125 | 68 |

- **FS/GS**：`fs:` 段内存 **2,332 条 / 722 函数**（与旧摘要 2,332 一致）；`gs:` 段内存 **0**（本 corpus 没有 `gs:` 操作数）。旧摘要的“GS cookie”很可能是辅助函数调用：直接 `call sub_4E73EB` **1,144 条 / 720 函数**，已单列；旧摘要的 1,276 条 / 491 函数未按此定义复现（口径待核）。
- **SSE/MMX** 2,012 / 67 函数，其中 **MMX 922 全在 game**、**SSE 1,090**（game 31 / lib 1,059）；观测到 **0 条 AVX/ymm**。**indirect** = 3,280 reg + 1,068 mem。
- **trap** = `int3` 15（全部来自 collapsed padding）+ `int` 1（真陷阱 `0x4EF312`）；**system** = `cpuid` 1 + `rdtsc` 1 + `pause` 7 + `in` 2。**atomic** = lock 前缀 210 + `xchg` 68（`lock xadd` 129、`lock cmpxchg` 78、`lock or/and` 3）。**cmov** 仅 1，**setcc** 600；**x87** 含 `wait` 18。

## 4. 建议的优先级（按“指令数 + 函数覆盖”）

- **P0（必须先自动）**：Top-40 形态（85.32% 指令；**1,247 / 5,550 函数**可仅靠它全覆盖；Top-80 为 93.37% / 2,668 函数）。核心就是 `push/mov/pop/lea` 的 r32、m_mem、m_frame 组合，direct `call(sym)`，`jcc(rel_sym)`，`jmp(rel_sym)`，`push(imm)`，`movzx` 等；不做这些，几乎所有函数都要手补。
- **P1（helper/intrinsic 优先，按本表）**：① **x87** 19,609 / 572；② **indirect call/jmp** 4,348 / 1,681（函数覆盖最高）；③ **FS/SEH** 2,332 / 722；④ **SSE/MMX** 2,012 / 67（函数覆盖低，可后置）；⑤ **GS-cookie helper call** 1,144 / 720（若直调已自动，形态增量很小）；⑥ **setcc/cmov** 601 / 285；⑦ **div/idiv/mul** 556 / 198；⑧ **string** 433 / 193；⑨ **adc/sbb** 331 / 193；⑩ **atomic/lock** 278 / 181。
- **P2（可先 manual）**：**trap/system 27 条 / 25 函数**；`cmov` 1 条 / 1 函数；以及下面的形态长尾。旧摘要的“局部手补”若只覆盖这些，代价为个位数函数到两百多函数。
- **长尾规模**：出现 ≤2 次的形态 **96 个 / 133 条 / 83 函数**；≤5 次 **149 / 329 / 160 函数**（0.09% 指令）；≤10 次 **203 / 735 / 281 函数**（0.20%）；≤20 次 **246 / 1,392 / 412 函数**（0.39%）；只出现 1 次 **59 / 59 / 45 函数**。只做 Top-40 时剩余 **467 形态 / 52,782 条（14.68%）**；做到 Top-80/Top-160 分别剩 **6.63% / 1.71%**。

## 5. 口径与局限

- **覆盖/归属**：3,813 proc + 61 label 由 `.lst` 解析（含 `FUNCTION CHUNK` 的 `INSN` 侧车）；`RANGE` 侧车（1,805 段 / 175,141 字节）覆盖 **1,680 组 = 1,676 collapsed + 4 个带 collapsed chunk 的 proc 组**（后者 57 条）并由 ndisasm 解码；无未归属指令。expanded 298,299 比旧摘要 298,301 少 2（解析口径差）。
- **总数差**：本文 359,528 vs `groups.tsv` static_insns 359,158（+370）。collapsed 组 61,172 vs static 60,802（+370）：**`_memcpy`/`_memcpy_0` 各多 205/207 条（合计 +412；ndisasm 把 capstone 认为不可解码的字节也解了）**；24 个 x87 CRT 组合计 **-42**（其余组逐组相等）。旧摘要的 capstone collapsed 为 60,859，并称 `_memcpy` 区域约 1,134 字节不可解码、重同步上界 61,271（+412）；本文 61,172 落在两者之间。本文 collapsed 计数偏上界；Top-40 排序稳定，长尾条数可能混入这些伪指令。
- **旧摘要的 game/library**：旧摘要 game=289,147（仅 proc 主体），本文 game=297,651（把 8,504 条 `FUNCTION CHUNK` 归回 proc）。按旧口径本文为 game 289,147 / 其余 70,381，旧为 289,147 / 70,013；差 368 全部来自上述 collapsed 解码差。
- **mnemonic/形态**：ndisasm 与 IDA 拼写不同（`ret`/`retn`、`jz/jnz` vs capstone 的 `je/jne`），未做别名合并；形态不区分内存宽度，`m_frame` 为 ebp/esp 基址（含 index）；前缀算入形态。形态分类是启发式（0 个未分类操作数），不是语义证明。
- **GS**：本 corpus 无 `gs:` 内存操作数；GS cookie 只以 `call sub_4E73EB` 出现。旧摘要 GS 1,276/491 的复现口径待核，可能与 helper 集合/函数归属有关。
- **trap**：15 条 `int3` 全在 collapsed 尾部 padding，1 条真 `int 3`；旧摘要记 14+1，本文多 1 条来自解码。**未测**：未构建、未跑 CTest、未验证 emitter；所有数字是静态读数。
