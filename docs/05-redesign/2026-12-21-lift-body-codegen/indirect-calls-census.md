# 间接调用点分布与默认推断规则（只读普查，2026-12-21）

> 快照：`.tmp/age-codegen/generated/` 2026-12-21 21:23 的 `manual.tsv` / `manifest.tsv` / `incompatible.tsv` → `.tmp/age-codegen/indirect-census/`。
> sha256：manual.tsv `e89b46160d48106f653752e27d03b9d574d80427fda62b791669a628d463c830`；manifest.tsv `a47586a9e5bd74b34a5b8f8c8703f8d5bb43a4569021f6ae0baa14103b31c28b`。
> ⚠ 分析期间 `generated/` 于 21:42 被另一实现更新：`reason=indirect_call` 行 4,325 → 4,768（manifest 亦变）。**本报告只覆盖上述快照**。
> 逐点数据：`indirect-census/sites.tsv`（4,325 行）、`indirect-census/rule.tsv`（4,325 行）；脚本 `analyze.py` / `summarize.py` / `apply_rule.py`。

## 0. 口径
1. 计数行 = `manual.tsv` 中 `reason=indirect_call`；`detail` 带 `pending_push=<EAs>`。`spot_ea` 在 4,325 行内唯一。
2. `form` 取解码器写入 `manual.tsv` 的列；`.lst` 只用于读上下文。IDA 常把 `call [__imp_...]` 渲染成 `call CreateFileA` 符号名，不能据 `.lst` 文本反推 form。
3. `pending_push`：emitter 从上一个 call / 结构指令（esp 调整、已识别 prologue/epilogue、已识别 callee-saved 保存对）/ 一致的 pending join 之后累计的 push；列表按**旧→新**，最后一条是栈顶（第一个栈参数）。它**不是**经签名核实的栈参数。
4. ECX/EDX 口径：从调用点向前扫**同一基本块**，遇上一控制转移（`j*`/`ret`/`call`/`loop`）或块首（跳转目标、函数/range 入口）即停；统计显式写与少量隐式写（`cdq/mul/div/loop`），不做完整活性/别名分析。另粗扫“自函数/range 入口以来是否写过”，区分“继承自入口”与“更早块写”。
5. 函数 kind 用 `groups.tsv`：`proc`=game，`collapsed`+`label`=library；status 用 `manifest.tsv`。
6. 4,325 个 spot 全在 `emitted_local_manual` 函数；`manual_function` 组在 `manual.tsv` 只有整函数一行，其内部间接调用不在本计数内。

## 1. 总量 / 形态
| form | spots | 函数 | proc | collapsed | label |
|---|---:|---:|---:|---:|---:|
| call(r32) | 2,695 | 853 | 2,487 | 208 | 0 |
| call(m_abs32) | 1,376 | 630 | 1,056 | 318 | 2 |
| call(m_mem32) | 233 | 160 | 8 | 225 | 0 |
| call(m_ebp32) | 21 | 12 | 3 | 18 | 0 |
| **合计** | **4,325** | **1,379** | **3,554** | **769** | **2** |

| 分区 | spots | 函数 |
|---|---:|---:|
| game（proc） | 3,554 | 1,020 |
| library（collapsed+label） | 771 | 359 |
| 所在函数 status | spots | 函数 |
|---|---:|---:|
| emitted_local_manual | 4,325 | 1,379 |
| emitted_auto / manual_function | 0 | 0 |

（分 form 的函数数有重叠，合计 distinct=1,379。）

## 2. pending 栈参分布
| pending_n | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 12 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| spots | 463 | 2,261 | 587 | 401 | 273 | 172 | 47 | 88 | 21 | 8 | 2 | 2 |

mean 1.797；median 1；max 12；无栈参 463（10.7%），>0 为 3,862（89.3%）。

| form | spots | mean | median | max | zero |
|---|---:|---:|---:|---:|---:|
| call(r32) | 2,695 | 1.84 | 1 | 12 | 208 |
| call(m_abs32) | 1,376 | 1.86 | 1 | 12 | 161 |
| call(m_mem32) | 233 | 0.92 | 1 | 6 | 92 |
| call(m_ebp32) | 21 | 2.19 | 2 | 5 | 2 |

| push 操作数类（仅 3,555 个有 .lst 上下文的 spot） | spots 中 push 数 | reg | imm | imm_symbol | mem+seg | 未知 |
|---|---:|---:|---:|---:|---:|---:|
| call(r32) | 4,615 | 2,958 | 1,212 | 420 | 25 | 0 |
| call(m_abs32) | 2,080 | 1,510 | 443 | 119 | 7 | 1 |
| call(m_mem32) | 3 | 1 | 1 | 0 | 1 | 0 |
| call(m_ebp32) | 12 | 11 | 1 | 0 | 0 | 0 |
| **合计** | **6,710** | **4,480** | **1,657** | **539** | **33** | **1** |

- 3,555 个有 `.lst` 上下文的 spot 共 6,710 条 pending push；770 个无上下文 spot 的 1,062 条 push 全部 `<待核>`。
- 可读 push 宽度：6,709 条=4 字节，1 条未知（`0x45f767` 的 `0x45f75a` 不在 `.lst`）；未见 2 字节 push。
- reg 操作数：eax 1,667 / edx 743 / edi 575 / ecx 572 / esi 533 / ebx 390；其中 ebx+esi+edi=1,498 条（形态可能是参数，也可能是未识别的保存）。

## 3. ECX / EDX 用法（同一基本块口径）
| (ecx 写, edx 写) | spots | 占 3,555 |
|---|---:|---:|
| (是, 是) | 1,839 | 51.7% |
| (否, 否) | 910 | 25.6% |
| (否, 是) | 497 | 14.0% |
| (是, 否) | 309 | 8.7% |

- ecx 写 2,148（60.4%），未写 1,407（39.6%）；edx 写 2,336（65.7%），未写 1,219（34.3%）；恰写一个的混合点 806。
- 按 form：(ecx,edx) 组合——`call(r32)` TT 1,740/FF 202/FT 391/TF 154；`call(m_abs32)` TT 98/FF 708/FT 106/TF 145；`call(m_mem32)` TF 8；`call(m_ebp32)` TT 1/TF 2。
- 最后一个写者 mnemonic：**ecx** mov 1,647 / lea 407 / add 58 / pop 12 / xor 8 / sub 7 / imul 3 / movzx 3 / neg 2 / adc 1；**edx** mov 2,014 / lea 288 / add 11 / shl 6 / movzx 5 / imul 2 / neg 2 / xor 2 / cdq 1 / and 1。

| reg | 块内写 | 块内未写 | 未写且更早块写过 | 函数内从未写 | 其中函数 ABI 有该参数 |
|---|---:|---:|---:|---:|---:|
| ecx | 2,148 | 1,407 | 1,069 | 338 | 237 |
| edx | 2,336 | 1,219 | 680 | 539 | 0 |

- 函数自身 ABI（3,555 点）：ecx yes 3,027 / no 528；edx yes 1 / no 3,554。⇒ “未写”的 ecx 多半是继承入口参数；edx 的继承歧义几乎为 0。

## 4. 目标来源形态
| call(r32) 目标寄存器 | edx | eax | edi | ecx | esi | ebx | 无上下文 |
|---|---:|---:|---:|---:|---:|---:|---:|
| spots | 1,142 | 963 | 118 | 115 | 81 | 68 | 208 |

| call(r32) 目标最后写者（同块） | spots |
|---|---:|
| `mov reg,[base+disp]` | 1,915 |
| `mov reg,[base]`（无 disp） | 256 |
| `mov reg,非内存` | 73 |
| inherited（块内无写，来自更早块/入口） | 243 |
| 无 `.lst` 上下文 | 208 |

- 2,171 个内存装载的 base：ecx 852 / edx 711 / eax 543 / ebx 31 / edi 19 / esi 15；index 仅 1；**紧邻前一条**为装载的 459。
- 形似 vtable 槽 `[reg+disp]`：r32 1,915 + m_mem32 8 = **1,923**；另有 `[reg]` 无 disp 256（未计入 vtable-like）。
- `call(m_abs32)`：1,376 点；`.lst` 可读 1,057 = **1,053 个不同符号名（126 个 distinct，形似 Win32 导入，如 LeaveCriticalSection 156 / EnterCriticalSection 106 / wsprintfA 60 / SelectObject 46 / ReadFile 39 / timeGetTime 35 / GetLastError 33 / CloseHandle 30）** + 4 个 `ds:dword_55E1B4`；319 无上下文。<待核>这些符号是否由 import 表给出签名。
- `call(m_mem32)`：233 点；可读 8 点全是 `dword ptr [eax+disp]`（disp 4/8/10h/14h），index 0；225 无上下文。
- `call(m_ebp32)`：21 点；可读 3 点 `[ebp+var_10C]` / `[ebp+arg_0]` / `[ebp+var_440]`；18 无上下文。

## 5. 默认推断规则（建议，父级裁决）与 auto/manual
**R-A（默认，建议）**：
1. 栈参数 = `pending_push` 全量（arg0=最后一条 push），宽度必须可读且=4，N≤16。
2. ecx/edx 参数 = **同块内调用前有写**；未写则默认不纳入，但若“函数内从未写”且函数自身 ABI 有该寄存器参数（继承自入口）→ 判 manual。
3. 以下判 manual：调用点是跳转目标（join）；pending 宽度未知；N>16；`call(m_ebp32)`；`call(m_mem32)` 非简单 `[reg+disp]`；`call(r32)` 目标寄存器同块无写（inherited）；无 `.lst` 上下文。
4. 其余 auto。**R-B（保守）** 额外把“块内未写但函数 ABI 有该参数”全部判 manual；**R-A+** 再加“同目标符号签名冲突”与“save-like pending”（见下）。
（规则只在编译期决定签名并生成 typed call；运行时不额外检查。）

| 规则 | auto spots | manual spots | auto 函数 | manual 函数 | all-auto / mixed / all-manual |
|---|---:|---:|---:|---:|---:|
| R-A | 3,071（71.0%） | 1,254（29.0%） | 912 | 640 | 739 / 173 / 467 |
| R-B（保守） | 2,287（52.9%） | 2,038（47.1%） | 790 | 843 | 536 / 254 / 589 |
| R-A+ | 2,235 | 2,090 | 755 | 905 | 474 / 281 / 624 |

R-A 的 auto 按 form：r32 2,197 / m_abs32 866 / m_mem32 8 / m_ebp32 0；按 kind：proc 3,069 / label 2 / collapsed 0（collapsed 全无 `.lst` 上下文）。

| manual 原因（非互斥） | spots | 函数 | 样例 spot EA |
|---|---:|---:|---|
| 无 `.lst` 上下文（769 collapsed + 1 proc chunk） | 770 | 358 | 0x4cf507, 0x511d1f, 0x401ca3 |
| call(r32) 目标 inherited | 243 | 112 | 0x402371, 0x4027d1, 0x4039ec |
| ecx 入口继承且从未写 | 237 | 184 | 0x40144d, 0x40148c, 0x401eb7 |
| 调用点为 CFG join（跳转目标） | 31 | 27 | 0x4025c3, 0x4045c2, 0x405312 |
| call(m_ebp32) 栈内目标 | 3 | 3 | 0x4300cf, 0x4d676b, 0x4e3e43 |
| push 宽度未知 | 1 | 1 | 0x45f767 |
| push 数 >16 / edx 入口继承 | 0 | 0 | — |

组合重叠：target_inherited+ecx_inherited 22；join+target 7；join+ecx 2。另有 11 点 pending=0 且 r32 目标 inherited（如 0x405312）。

**同目标符号签名冲突**（仅 m_abs32 可读符号；签名=(pending_n, ecx写, edx写)）：**51/126 个符号出现 >1 种推断签名，涉及 874 个 spot / 362 个函数**。Top：LeaveCriticalSection 156 点(非众数 26，众数 (1,0,0))、EnterCriticalSection 106(17，(1,0,0))、wsprintfA 60(30，(3,0,0))、SelectObject 46(32，(2,0,1))、ReadFile 39(20，(5,1,1))、CreateFileA 21(13，(7,0,0))、timeGetTime 35(7，(0,0,0))。这些符号更可能应由 import 表给签名；若逐个调用点硬推会冲突。
**save-like pending**：180 个 spot / 166 函数的 pending 含 ebx/esi/edi 且该 reg 在函数内此前未写。样例：0x4042f2（mciGetErrorStringA，pending 含 0x4042e3 push ebx、0x4042e4 push edi）、0x4d3f6b（EnterCriticalSection，pending 含入口 push esi/edi）、0x47751d（timeGetTime，pending 仅由 0x47751c push ebx 构成）、0x401d0f（call edx，pending 含 push ecx local slot + push esi）。R-A 未把这些当 manual，R-A+ 已计入。

**投影（非规则结果）**：若全部 m_abs32 的签名改由静态目标/import 表给出（可读 1,053 符号 + 4 绝对地址；319 无上下文仍待解），R-A 变 auto 3,581 / manual 744（函数 1,180 / 378；all-auto/mixed/all-manual = 1,001/179/199）。这是乐观上限，需目标身份可用。

## 6. 手动甄别机制建议（不要求本轮实现）
建议新增 per-call-site override（键=`spot_ea`；4,325 内唯一），不要改产品代码，仅定义输入面：
```tsv
call_ea	ecx	edx	stack_args	sig_id	note
0x0042D5C4	0	0	7	api_CreateFileA	6 个 push 在中间 call 之前，pending=1（需人工确认）
0x004D3F6B	0	0	1	api_EnterCriticalSection	pending 含入口 push esi/edi
0x0047751D	0	0	0	api_timeGetTime	pending 仅含 save-like push ebx
0x00401D0F	?	?	?	vtbl_<tab>_14h	call edx from [eax+14h]；pending 含 local-slot push
```
- 列语义：`ecx/edx`=该调用点是否把 ECX/EDX 作为参数（1/0/?）；`stack_args`=栈参数个数（或 offsets/宽度串）；`sig_id`=同一函数指针/vtable 槽共享签名的分组键；`note`=理由。
（override 是编译期输入；运行时不做检查、无 trampoline、无 FFI。）
- 数量级：R-A 需人工 1,254 spot / 640 函数；R-A+ 需 2,090 / 905。优先把 126 个 import 符号对应的 1,053 个可读点交给 import 表，可把 R-A 人工降到约 744 spot / 378 函数（见 §5 投影）。
- 样例优先级：同目标签名冲突（如 LeaveCriticalSection/SelectObject/ReadFile）、save-like pending（0x4042f2、0x4d3f6b、0x47751d、0x401d0f）、join（0x4025c3）、目标 inherited（0x402371）、入口继承 ecx（0x40144d）。

## 7. 风险 / 局限
- **pending 不是栈参数真值**：(a) save-like push（R-A+ 180 点，例 0x4042f2 / 0x4d3f6b / 0x47751d）会被计入栈参数；(b) `push ecx` 可能是局部槽分配而非参数（例 0x401d0f 的 0x401d03）；(c) **中间 call 会清掉 pending**：0x42d5c4 / 0x42d694 / 0x42d757 / 0x42d874 的 CreateFileA 点 pending=1，而其前 6 个 push 在调用 sub_41BF50 / sub_454FA0 之前（见 `.lst`），这些参数在当前 pending 里丢失。
- **join 传播**：emitter 仅在可达前驱的 pending 完全一致时传播，否则清空（P1.7）；`.lst` 只能看“调用点是否跳转目标”（31 点），看不到 join 之前被清掉的 push，可能造成更多低估。
- **save pair 匹配是结构性的**：prologue 只识别 Standard/EH 帧的有限模式；`push ecx` 后的 `push esi`、跨块/多返回路径或交错 call 参数都可能使保存对不被识别（例 0x4d3f60 的 push esi/edi 进入 pending，末尾 pop 却成 `pop_without_push`）。
- **ECX/EDX 语法判定**：不做活性/别名；只看显式写；`mov ecx,[..]` 是写，写内存 `[ecx]` 不算；隐式写只覆盖 cdq/mul/div/loop。未写不等于没用到（可能继承），故 R-A 把“入口继承”单独判 manual。
- **`.lst` 文本限制**：import 显示为符号名（不能读 base/index）；`call(m_abs32)` 的槽位形态看不到；4 个 `ds:dword_55E1B4` 是绝对数据地址。`.lst` 的 expanded 视图不含 collapsed 函数（769 点）和 1 个 proc chunk（0x4d0d00→0x401ca3 在 `group-ranges.tsv` 的 RANGE 0x401CA0..0x401CAA 内但不在 `.lst` 展开）。
- **多 range/chunk**：813 个 spot 所在函数有 RANGE/INSN chunk；33 个 spot 的 EA 落在 `[func_ea, 下一 group EA)` 之外（25 个在 IDA function-chunk `INSN` 内、8 个在 `RANGE` 内，例 0x4D0D00→0x401CA3）。分析时按 RANGE/chunk 起点重设扫描下界；函数归属/边界不能只按 EA 区间。
- **快照漂移**：生成目录在分析期间被另一实现更新（4,325→4,768），本报告数字只对应 21:23 快照；需在父级收口时重跑同一脚本。
- `<待核>`：无 `.lst` 上下文的 770 点、import 表的真实签名、`.lst` 中未展开的 1 条 push（0x45f767）、以及 pending 语义在大范围上的真实误差（本报告只给形态与样例）。

## 8. 复现命令（只读）
```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 快照（本报告输入已固化）
cp -p .tmp/age-codegen/generated/{manual.tsv,manifest.tsv,incompatible.tsv} .tmp/age-codegen/indirect-census/
python3 .tmp/age-codegen/indirect-census/analyze.py      # → sites.tsv（4,325 行）
python3 .tmp/age-codegen/indirect-census/summarize.py    # → §1–§5 读数（按 form/kind/status/pending/ECX-EDX/规则）
python3 .tmp/age-codegen/indirect-census/apply_rule.py   # → rule.tsv（R-A / R-A+ / 冲突/save-like/outlier 列）
```
