# x87 stack-height / native-lowering 只读取证
生成时间：2026-12-22（Asia/Shanghai）；工作区：/Users/nekosu/Documents/Projects/amayui-re。
只读取证：未修改任何被跟踪文件（`git status --porcelain` 为空），未跑 `cmake --build`。临时探针/产物都写在 `.tmp/age-codegen/`。
## 0. 先校正口径
- `apps/age-engine/generated/manual.tsv` 中 **x87 stack height not statically determined** 的 `detail` 有 3 个变体：`4867` 行/`142` 函数为字面 `x87 stack height not statically determined`，`28` 行为 `... for Double return call`，`1` 行为 `... for Double return call pending_push=0x004E6D51`。三者并集 = **4,896 行 / 142 函数**；“4,867”只是第一个变体的行数。
- 另有 **60 行 / 31 函数** `x87 instruction has no native double lowering`。两者函数集合重叠 25 个；x87 相关并集 = 142+31−25 = **148 函数 / 4,956 行**。`fp_or_vector` 合计 6,048 行中剩下的 1,092 行是 `floating-point/vector state`（SSE/MMX 等），不在本报告范围。
- manifest 的 `manual_spots` 是**所有** manual spot：Top 3 是 1,010 / 594 / 592，但它们的 x87-height 行分别是 1,010 / 565 / 564（差的是其它 reason，如 call_args 等），不能拿 `manual_spots` 当“x87 行数”。
- `apps/age-engine/generated/` 的快照（19:41）比当前 `lower.cpp`（19:48，HEAD `2e1cd1d0` 的 /GS cookie 改动）旧。用当前源重生成到 `.tmp/age-codegen/x87probe-out/` 后，全局数字不同（manual.tsv 33,263 行 vs 快照 31,254 行），但**这 142 个函数的集合、decoded_insns、status、return_kind 与快照逐行一致**，且 4,896/60 的明细计数也一致，所以本报告关于这 142 个函数的结论对快照成立。
## 1. `analyze_x87_heights()` 的所有失败路径（lower.cpp:4347-4454）
`x87_static_ok_` 只在 `analyze_x87_heights()` 里被置 false（初始化在 4348；`classify_x87`/`lower_x87` 的失败是 `manual_pre`，不是这个标志）。路径穷举（当前 lower.cpp 行号）：
| 位置 | 条件 | 后果 |
|---|---|---|
| 4357-4360 | `blocks_.empty() || entry_block_ == kNpos` | 直接 return（不置 false；空函数无 x87 spot）|
| 4374-4377 | `x87_step_valid(insn, desc, depth)` 为 false | `ok=false` → `conflict[b]=true`, `x87_static_ok_=false` |
| 4379-4391 | `desc==nullptr && op==Call` 且 `effective_return_kind(...)==Double`，`depth+1>8` | 同上 |
| 4394-4398 | 应用 delta 后 `depth<0 || depth>8` | 同上 |
| 4405-4414 | 后继已有 `in_depth` 且 `!= depth` | `conflict[succ]=true`, `x87_static_ok_=false` |
| 4417-4431 | 静态固定点结束后，再扫所有 x87 insn：`insn_block_` 越界，或所在 block `in_depth<0 || conflict[b]` | 置 false 并 return |
`x87_step_valid()`（4291-4345）会 false 的细分：
| 条件 | 备注 |
|---|---|
| `depth<0 || depth>8` | 进 switch 之前的守卫 |
| `finit/fninit/fdecstp/fincstp` | 明确不支持“重置/旋转物理栈” |
| `st_indices_ok()` | 仅 **Load/Store/Arith/Compare(pop2==false)/Exchange** 调用；任一 `St` operand 的 index ≥ depth 即 false。`Unary` 不检查 st index |
| Load：`depth+1>8` | 压栈溢出 |
| Store/Arith：`depth<1` | 栈空时读/改 ST0 |
| Compare：pop2 且 `depth<2`；`operand_count==0`；或非 pop2 且 `depth<1` | fcompp/fucompp 需要 2；无 operand 的 compare 直接 false |
| Exchange：`depth<1` | fxch 需要至少 ST0 |
| Constant：`depth+1>8` | fldz/fld1/fldpi/... |
| Unary：`depth<need`（need 默认 1；fpatan/fyl2x/fyl2xp1 为 2），或 `depth+delta` 越界 | delta 表见 x87_semantics.h:115-141 |
| ControlLoad/ControlStore/Status/Wait | 永远 true，不看深度 |
**不是**失败路径、但值得点名的结构性省略：
- **未知 mnemonic 不会失败**：`find_x87_desc()==nullptr` 且不是 call 时 `continue`（4391-4392），分析直接跳过；没有“未知 x87 mnemonic”这一路。delta 也不是“缺失”：`x87_stack_delta` 的 default 就是 0。
- **入口 ST0 深度永远是 0**：4360 无条件 `in_depth[entry_block_] = 0`；ABI 模型里没有入口 x87 栈深度参数。这是 ABW 后还要“入口深度>0”才过的 41 个函数的结构性根因（见下）。
- **非 Double call 的栈副作用一律当 0**（4379-4393）：既没有 model“消费 ST0”（如 `__ftol2_sse`，应 −1），也没有 model“callee 实际返回 double 但返回值 ABI 没标 Double”（应 +1）。
失败后的放大：一旦 `x87_static_ok_==false`，`lower_x87()` 在每个 x87 insn 都返回 `x87 stack height not statically determined`（4763-4769）；Double-return call 的 lowering 在 8476-8493 / 8709-8734 会改用 `... for Double return call`。所以 4,896 里后 29 行是**次生消息**，不是新的根因。
## 2. 142 个函数的首触发分类（精确计数）
方法：把 `lower.cpp` 复制到 `.tmp/age-codegen/x87probe/lower.cpp`，只在 `analyze_x87_heights()` 里加了 trace （dump CFG、每条 insn 的 mnemonic/operand_count/St index、call 的 effective return kind、以及每次 `x87_static_ok_=false` 的事件），用 `/usr/bin/c++` 按 compile_commands 的 flags 编出探针，重跑到独立 outdir；同一算法在 Python 里重放，142/142 的首个 trace 事件与重放一致（唯一例外是 0x4F1769 只在 post-loop 扫描里才置 false）。
| 首次触发类型（首事件） | 函数数 | 典型（EA: 指令, block/insn, depth） |
|---|---:|---|
| `STEP:store_depth0` | 51 | 0x427A00: `fstp`, b0/i13, depth 0 |
| `MERGE` | 28 | 0x42BA00: pred 13 → succ 14, succ_in=0, pred_out=1 |
| `STEP:arith_depth0` | 24 | 0x427E10: `fdiv`, b0/i13, depth 0 |
| `STEP:exchange_st_index_ge_depth` | 9 | 0x4F2643: `fxch st(1)`, b0/i1, depth 0 |
| `STEP:store_st_index_ge_depth` | 9 | 0x4F2654: `fstp st(0)`, b0/i0, depth 0 |
| `STEP:unary_depth_lt_need` | 8 | 0x505CA4: `fnclex`, b0/i5, depth 0（`fnclex` 根本不需要 ST0！） |
| `STEP:load_st_index_ge_depth` | 4 | 0x4F3601: `fld st(0)`, b0/i0, depth 0 |
| `STEP:arith_st_index_ge_depth` | 3 | 0x4F3481: `fmulp st(1),st(0)`, b0/i3, depth 1 |
| `STEP:load_overflow` | 2 | 0x4CE040: `fild`, b7/i78, depth 8（Load→9） |
| `STEP:compare_pop2_depth_lt2` | 2 | 0x4F3667: `fucompp`, b1/i21, depth 1 |
| `STEP:compare_depth0` | 1 | 0x50CC9A: `fcomp`, b2/i26, depth 0 |
| `POST:unknown_in_depth` | 1 | 0x4F1769: block 54 的 `fld`（index 154），in_depth=-1 |

（合计 142；`DBLPUSH` 溢出、`depth<0`、reset、constant overflow 等路径在 142 的首触发里没有出现。）

`MERGE` 的 28 个是 fixpoint 的汇合冲突（同一 block 被两条路径喂了不同深度），不是另一类指令 bug；它们几乎都由前面的 call 副作用缺失引起（A+B+W 后只剩 7 个 MERGE）。
## 3. 语义根因归属（逐一函数的可复验 counterfactual）
在 Python 重放里对 3 组 call 修复逐一测试：
- **A** = 把 5 个“IDA 原型写 `double` 但 manifest `return_kind` 是 unknown/u32”的直接调用目标当 Double（+1）：`0x41C300`(121 calls/43 funcs)、`0x478760`(14/5)、`0x499B60`(4/2)、`0x4CAF00`(1/1)、`0x4D9230`(2/1)；合 142 个 call site / 52 个调用者。
- **B** = 把 `0x4E82C0 __ftol2_sse` 当“消费 ST0”（delta −1）：27 个调用者 / 123 个 call site。
- **W** = 修 `resolve_target()` 的 “stack argument wider than 32 bits” 早退（3490-3542 的 3532-3538）后仍然能读到 `return_kind==Double` 的 3 个目标：`0x505300 __set_exp`、`0x506A0F __frnd`、`0x50CD17 sign<double>(double)`，共 7 个函数 / 11 个 call site。manifest 已写 `double`，但 `resolve_target()` 因 stack_param 宽度>32 返回 Unsupported → `call_return_kind()` 拿不到 → `effective_return_kind()` 退化成 U32。
**A/B/W 三修后的剩余**：在 ABW 下 66 个函数仍 false；其中 41 个只要把 `in_depth[entryBlock]` 从 0 改成 1..8 就能通过（233 行）；这 41 个里 33 个（167 行）的首次失败点前、同 basic block 内**没有 call**（像真正的入口 ST0 live-in，比如 `fstp st(0)`/`fxch st(1)`/`fsin` 直接吃入口 ST0），另 8 个（66 行）之前有 call（入口深度只是“补回缺失的 callee push”，不是真入口参数）。
按“最小可过规则”分组（A/B/W 优先，其次 entry-depth，否则 residual）：
| 组 | 函数 | x87-height 行 | 新 emitted_auto（函数/行） | 说明 |
|---|---:|---:|---:|---|
| A only | 49 | 626 | 11/263 | |
| B only | 22 | 1838 | 9/1180 | |
| A+B | 3 | 1272 | 0/0 | |
| W only | 2 | 23 | 0/0 | |
| entry-depth (after ABW) | 41 | 233 | 5/12 | |
| residual | 25 | 904 | 0/0 | |
| **合计** | **142** | **4896** | **25/1455** | |

> `新 emitted_auto` 的判据：`manifest.reasons` 里除 `fp_or_vector` 外没有其它 reason（共 26 个“纯 x87”函数/1,459 行，其中 25 个可被上面的规则修好；只剩 `0x4F2654 __rtzeropop` 4 行）。142 全部当前是 `emitted_local_manual`，其中 116 个还有别的 reason，即使 x87 修好也仍是 local manual。
### Top 3（具体指令/基本块形态）
| EA / symbol | x87-height 行（manifest manual_spots） | 首触发 | 直接根因 |
|---|---:|---|---|
| `0x4CE040 sub_4CE040` | 1,010（1,010） | block 7, insn 78, `fild` at depth 8 → Load `depth+1>8` | 6 个 call 全是 `0x4E82C0 __ftol2_sse`；manifest 的 `return_kind=unknown`→effective U32→delta 0，实际它消费 ST0（应 −1）。只修 B，全函数就通过（1,010 行归零）|
| `0x49CC10 sub_49CC10` | 565（594） | block 3, insn 68, `fdiv` at depth 0 → Arith `depth<1` | 2 个 call `0x499B60`（IDA 原型 `double __thiscall`，manifest unknown）+ 1 个 `__ftol2_sse`；**A+B 都修**才过。余下 29 行是别的 reason（不会自动升 emitted_auto）|
| `0x4A07F0 sub_4A07F0` | 564（592） | 同 block 3, insn 68, `fdiv` depth 0 | 同 `0x49CC10`（2×`0x499B60` + 1×`__ftol2_sse`），A+B 都修才过；29 行是别的 reason |

Top3 的证据细节：
- 0x4CE040：1,200 decoded insn / 62 blocks；6 个 call 全部 `0x4E82C0`；B 修复后 sim 全过。6 个 call site：0x4CE10E、0x4CE11C、0x4CE527、0x4CE8B7、0x4CEA14、0x4CEB5E。
- 0x49CC10/0x4A07F0：990/932 decoded、59/45 blocks；都各 2 个 `0x499B60`；都各 1 个 `__ftol2_sse`；A 单独、B 单独都不够，AB 才通过（3 个 A+B 函数 = 这两个 + 0x4CAF40）。
### 几个容易误判的点
- `__ftol2_sse` 本身是 `manual_function/frame_modified`（0x4E82C0，`return_kind=unknown`）。所以它走 `resolve_target`→Typed，但返回 kind 是 unknown→U32；`analyze_x87_heights` 只认 `effective_return_kind(...)==Double` 才 +1，于是把它的 −1 当 0。
- 五个 A 目标里 `0x4CAF00` 的 manifest `return_kind` 甚至是 **u32**（不是 unknown），但 IDA 原型明确写 `double __cdecl`；`0x41C300/0x478760/0x499B60/0x4D9230` 是 unknown。它们在 `.lst` 的原型行分别是 `double __thiscall sub_41C300(...)` / `double sub_478760()` / `double __thiscall sub_499B60(...)` / `double __cdecl sub_4CAF00(...)` / `double __cdecl sub_4D9230(...)`。
- 0x505CA4 的 `fnclex` 在 depth 0 被 `x87_step_valid` 的 Unary `need=1` 拒绝：`fnclex`/`fclex`/`fnop` 不消费 ST0，这是 `x87_semantics.h` 把“纯控制”也列入 `Unary` 的误判（1 函数 / 1 行；也解释了它为何能在 entry_depth=1 的 counterfactual 里“过”）。
## 4. `x87 instruction has no native double lowering`（60 行 / 31 函数）
分布（mnemonic × form）：

| mnemonic | form | 行数 |
|---|---|---:|
| `fld` | `fld(m_abs80)` | 19 |
| `frndint` | `frndint()` | 7 |
| `fscale` | `fscale()` | 6 |
| `ftst` | `ftst()` | 4 |
| `fyl2x` | `fyl2x()` | 4 |
| `fldln2` | `fldln2()` | 3 |
| `fpatan` | `fpatan()` | 3 |
| `fxam` | `fxam()` | 3 |
| `f2xm1` | `f2xm1()` | 2 |
| `fnclex` | `fnclex()` | 2 |
| `fprem1` | `fprem1()` | 2 |
| `fld` | `fld(m_ebp80)` | 1 |
| `fldl2e` | `fldl2e()` | 1 |
| `fldlg2` | `fldlg2()` | 1 |
| `fldpi` | `fldpi()` | 1 |
| `fprem` | `fprem()` | 1 |

共 16 个 (mnemonic,form) 组合。其中 **20 行是 `fld` 的 80-bit memory operand**（`fld(m_abs80)` 19 + `fld(m_ebp80)` 1），其余 40 行都是 `X87Kind::Unary` / `Constant` 的 Simple 指令。`x87_native_supported()`（1224-1264）的 MemLoad 对 `width==80` 直接 false（1237）；Simple 只白名单了 `fwait/wait/fldz/fld1/fchs/fabs/fsqrt/fsin/fcos`，其它全部 false。同时 `lower_x87()` 的 Simple 分支（5074-5101）也只写了这 9 个，所以“加白名单”不够，必须在 `lower_x87` 里真的实现。
这 60 行集中在 MSVC CRT 的 x87 数学 helper（见附录 B）。其中 25 个函数同时也在 142 里；只在 no-native 的 6 个是：`0x4CF190 sub_4CF190`、`0x4E7F38 __fpmath`、`0x4F3519 fFLOGm`、`0x4F5D5D __fload`、`0x505CE0 __set_statfp`、`0x506A0F __frnd`。
### 可否直接用 `<cmath>` 机械 lowering
| mnemonic | 行数 | 评估 |
|---|---:|---|
| `fld m_abs80/m_ebp80` | 20 | **不建议**机械 double 化。它是 10 字节 80-bit x87 值；现有 `fpN` 是 `double`。要保精度得引入 80-bit 类型/位重建（host `long double` 在 arm64 是 64-bit），且是 §12.6 的浮点精度显式裁决面 |
| `frndint` | 7 | 基本可机降：`std::nearbyint`/`std::rint`（需按当前 x87 CW 选舍入；注意双精度 vs x87 扩展精度）|
| `fscale` | 6 | 可：`std::ldexp(fp0, (int)fp1)`（fscale 只取 ST1 的整数部分；边界/标志行为需显式注）|
| `fyl2x` | 4 | 可近似：`st1 * std::log2(st0)`（x87 在 x<=0/NaN/Inf 的 flags/结果与 libm 有差异）|
| `ftst` | 4 | 不能直接 cmath：要填 status word（C0/C2/C3）比较 ST0 与 0；可用 `isnan/signbit/==0` 判类 |
| `fxam` | 3 | 不能直接 cmath：按位分 NaN/Inf/zero/denormal/empty 写 status word |
| `fpatan` | 3 | 可：`std::atan2(st1, st0)`（x87 是 ST1←atan(ST1/ST0) 并 pop）|
| `fldln2` | 3 | 可：常数（`std::numbers::ln2` 等）；注意 x87 10-byte 常数比 double 多 11 bit |
| `fprem1`/`fprem` | 3 | **不能机械一拍**：partial remainder 要按 C2 位循环；语义接近 `std::remainder`/`std::fmod` 但 x87 是部分余数 |
| `fnclex` | 2 | 可但需写 runtime：`fp_sw` 清 exception bits（不是 cmath）|
| `f2xm1` | 2 | 可：`std::expm1(st0 * ln2)`（|x|<1 的 x87 定义域；domain 外另处理）|
| `fldpi`/`fldlg2`/`fldl2e` | 3 | 可：常数（`std::numbers::pi` 等，或 ln2/ln10 组合）；同上 80-bit 精度差 |

结论：**能“机械 cmath”的是单输入数学 `frndint/fscale/fyl2x/fpatan/f2xm1`（22 行）+ 常数 `fldln2/fldpi/fldlg2/fldl2e`（6 行），共 28 行**；但 `fld 80-bit`(20)、`ftst/fxam`(7)、`fprem*`(3)、`fnclex`(2) 共 32 行不能只靠 `<cmath>`；其中 `fld m80` 是最大的单项（20 行）。所有 no-native 都在 CRT math helper 里，不在普通业务函数里——这是“运行时库自带的低阶数学”，不是任意编译器样板。
## 5. 高杠杆修法（按杠杆排序）与收益
下面的数字都是对 142 个 height-failure 函数的离线 counterfactual（同一 C++ 算法重放）；“行”= `x87 stack height not statically determined` 的 manual.tsv 行。`新 auto` = 该修复后该函数 `manifest.reasons` 只剩 fp_or_vector（原 26 个纯 x87 函数中可升 emitted_auto 的数量/行）。
### 1) B：补 `__ftol2_sse` 的 ST0 消费（−1）— 最大单笔，先做
- 位置：`analyze_x87_heights()` 4379-4393 的 “只有 Double 才 +1、其余 call delta 0”。不是 Double 且 callee 是 `__ftol2_sse`（0x4E82C0）→ delta −1；更稳妥是建 `ST0 消费 helper` 表（x87 CRT 约定）。
- 单独 B：**22 函数 / 1,838 行**消失，新增 **9 个 emitted_auto / 1,180 行**；最大单函数 0x4CE040（1,010 行）。27 个 ftol2 caller 里 B 只解决 22；剩下 5 个也需 A/其它（0x49CC10、0x4A07F0、0x4DAE30、0x4E3780、0x4CAF40）。
- 与 A 合并：**74 函数 / 3,736 行**，20 个新 emitted_auto / 1,443 行；再加 W = 76 / 3,759。
### 2) A/W：修“callee 明明返回 double 却按 U32”的两个 ABI 缺口
- A：5 个 IDA `double` 原型但 manifest return_kind unknown/u32 的目标（0x41C300/0x478760/0x499B60/0x4CAF00/0x4D9230），142 call site / 52 调用者。单独 A：**49 函数 / 626 行**，11 auto / 263 行。
- W：`resolve_target()` 3532-3538 的 “stack argument wider than 32 bits” 早退让 3 个 manifest 已 `double` 的目标（`__set_exp`、`__frnd`、`sign<double>`）拿不到返回 kind。不要做“假 return kind”：让 `call_return_kind` 的 return-kind 查询不依赖“所有 stack param ≤32 bits”，或把返回 kind 放到 TargetInfo 里独立传递。单独 W 只 2 函数 / 23 行（因为 11 个 call site 大多被其它缺口挡住），但它和 A 一起是 __frnd 等 helper 的必需前提。
- A+B 是 74 函数 / 3,736 行；**先 A+B，收益最大**。A 的 52 个调用者都是“callee 返回 double 未标”，属于可机械修的 ABI 表。
### 3) E：给 `analyze_x87_heights()` 一个“入口 x87 栈深度”输入（x87-ABI）
- 现状 4360 硬写 0；CRT 的 `__usercall @<st0>` 风格 helper（`__trandisp1/2`、`__fFLN`、`fFLOGm`、`fFYTOX`、`__rtinfpop` 等）入口就吃 1–2 个 ST0。
- ABW 后 41 函数 / 233 行可被“入口深度 1..8”救活；其中 33 函数 / 167 行首个失败点前同块 **没有 call**（可信的真 live-in）；8 函数 / 66 行是伪补偿（前有 call，其实是缺 callee return kind）。
- 收益：ABW+入口深度 = **117 函数 / 3,992 行**，新增 **25 个 emitted_auto / 1,455 行**（即纯 x87 的 25/26）；剩余 **25 函数 / 904 行**。
### 4) 修完上面之后的 tail（不是前 3 条杠杆）
- 残余 25 / 904：主要是 CRT x87 helper 继续缺 return kind / ST0 输入（`_floor` 5 函数 520 行、`__decomp`、`_frexp`、`_ldexp`、`_fabs`、`__modf_default`、`__ceil_default`、`__floor_default`、Concurrency 的 `Variance`/`VarianceMean`/`StandardDeviation` 等）以及 `__handle_exc/___libm_error_support` 等状态 helper。
- 离线再把“最后一个 call 目标是上述 double helper”的 +1 补上，可到 **129/142 函数、4,706/4,896 行**（比 ABW+E 再少 12 函数/714 行），但这一轮的 target 集合是贪心试出来的，**未逐个验证其 ABI 语义**，不应直接当补丁；它是“继续按同一模式补 ABI 表”的收益上界提示。
### 5) 单独的小 bug（顺手可修）
- `fnclex/fclex/fnop` 被 `Unary` 的 `need=1` 检查卡住（x87_step_valid 4333-4342）；`fnclex` 不读 ST0。修后 `0x505CA4 __clrfp`（1 函数/1 行，纯 x87）可过。
- 不是 x87 高度但相关：`x87_native_supported` 的 Simple 白名单与 `lower_x87` 的 Simple 实现必须成对扩；只补白名单不会降低任何行。

**建议落地顺序**：B（1838 行、9 auto）→ A+W（合起来把 74/3736 行、20 auto 解锁）→ E（+41/233 行、+5 auto）→ tail 的 CRT 返回 kind 表。前两步只需改 call 栈效应/ABI 判定，不需要新修饰指令语义，是“规则化样板”里杠杆最高的一档。
## 6. 复现与方法（只读边界）
```
# 产物（都在 .tmp/age-codegen，未改 tracked 文件；git status --porcelain 为空）
x87trace.tsv                  # 探针 trace（676,256 行；含每个 CFG block/insn 和失败事件）
x87probe/lower.cpp            # 只在 analyze_x87_heights() 加 trace 的副本
x87probe/x87gen               # 用 /usr/bin/c++ 按 compile_commands flags 编译的探针（非 cmake --build）
x87probe-out/                 # 用当前 lower.cpp 重生成的独立 outdir
x87_read_trace.py, x87_sim.py, make_x87_report.py  # trace 解析 / 算法重放 / 本报告
```
复现：`python3 .tmp/age-codegen/make_x87_report.py`。探针的输出目录与 `apps/age-engine/generated` 不是同一个 revision（见 §0）；本报告的 142 个函数行数/明细取 `generated/`，块/指令/路径形态取对其集合与 manifest 行完全一致的探针 trace。
## 附录 A：142 个 height-failure 函数逐函数分类
列：EA / symbol / x87-height 行 / 首事件类 / 最小修复归属（A=double-ABI，B=ftol2−1，W=wide-arg，E=entry depth，R=residual；A+B 表示两者都要）。`首事件类` 是第 2 节定义的精确路径。
```text
0x00403500	sub_403500	33	MERGE	B
0x00421ea0	sub_421EA0	38	MERGE	B
0x00422fd0	sub_422FD0	9	STEP:arith_depth0	A
0x00423060	sub_423060	8	STEP:store_depth0	A
0x004230f0	sub_4230F0	6	STEP:store_depth0	A
0x00423ca0	sub_423CA0	9	STEP:arith_depth0	A
0x00423d40	sub_423D40	8	STEP:store_depth0	A
0x00423de0	sub_423DE0	6	STEP:store_depth0	A
0x00424080	sub_424080	9	STEP:arith_depth0	A
0x00424100	sub_424100	8	STEP:store_depth0	A
0x00424180	sub_424180	6	STEP:store_depth0	A
0x004241f0	sub_4241F0	9	STEP:arith_depth0	A
0x00424290	sub_424290	8	STEP:store_depth0	A
0x00424330	sub_424330	6	STEP:store_depth0	A
0x00424510	sub_424510	9	STEP:arith_depth0	A
0x004245b0	sub_4245B0	6	STEP:store_depth0	A
0x00424630	sub_424630	6	STEP:store_depth0	A
0x00425b20	sub_425B20	9	STEP:arith_depth0	A
0x00427560	sub_427560	9	STEP:arith_depth0	A
0x004275f0	sub_4275F0	8	STEP:store_depth0	A
0x00427680	sub_427680	6	STEP:store_depth0	A
0x00427700	sub_427700	9	STEP:arith_depth0	A
0x004277a0	sub_4277A0	8	STEP:store_depth0	A
0x00427840	sub_427840	6	STEP:store_depth0	A
0x00427950	sub_427950	3	STEP:arith_depth0	A
0x00427a00	sub_427A00	8	STEP:store_depth0	A
0x00427e10	sub_427E10	9	STEP:arith_depth0	A
0x00427ea0	sub_427EA0	8	STEP:store_depth0	A
0x00427f30	sub_427F30	6	STEP:store_depth0	A
0x00428030	sub_428030	9	STEP:arith_depth0	A
0x004280d0	sub_4280D0	8	STEP:store_depth0	A
0x00428170	sub_428170	6	STEP:store_depth0	A
0x0042ba00	sub_42BA00	2	MERGE	B
0x0042cec0	sub_42CEC0	5	STEP:store_depth0	A
0x0042d1a0	sub_42D1A0	4	STEP:store_depth0	A
0x00430a50	sub_430A50	4	STEP:store_depth0	A
0x00430ab0	sub_430AB0	4	STEP:store_depth0	A
0x00430b10	sub_430B10	4	STEP:store_depth0	A
0x00430b70	sub_430B70	4	STEP:store_depth0	A
0x00430bd0	sub_430BD0	6	STEP:store_depth0	A
0x00430e30	sub_430E30	4	STEP:store_depth0	A
0x00430ea0	sub_430EA0	4	STEP:store_depth0	A
0x00430f10	sub_430F10	3	STEP:store_depth0	A
0x00430f80	sub_430F80	3	STEP:store_depth0	A
0x00430ff0	sub_430FF0	3	STEP:store_depth0	A
0x00431060	sub_431060	3	STEP:store_depth0	A
0x0044a630	sub_44A630	12	MERGE	B
0x00450790	sub_450790	25	MERGE	B
0x004508d0	sub_4508D0	25	MERGE	B
0x00450a10	sub_450A10	25	MERGE	B
0x004581f0	sub_4581F0	36	MERGE	B
0x00458ad0	sub_458AD0	36	MERGE	B
0x00459f40	sub_459F40	50	MERGE	B
0x0045a6e0	sub_45A6E0	13	MERGE	B
0x0045d660	sub_45D660	8	MERGE	B
0x004787a0	sub_4787A0	76	STEP:arith_depth0	A
0x00478920	sub_478920	29	STEP:arith_depth0	A
0x0048d610	sub_48D610	4	MERGE	B
0x0048dd80	sub_48DD80	73	STEP:arith_depth0	A
0x00497880	sub_497880	219	MERGE	B
0x00499af0	sub_499AF0	1	STEP:store_depth0	E
0x0049cc10	sub_49CC10	565	STEP:arith_depth0	A+B
0x004a0120	sub_4A0120	32	MERGE	B
0x004a07f0	sub_4A07F0	564	STEP:arith_depth0	A+B
0x004a2050	sub_4A2050	23	MERGE	B
0x004a2d50	sub_4A2D50	130	STEP:store_depth0	R
0x004a4dc0	sub_4A4DC0	11	MERGE	B
0x004a5a60	sub_4A5A60	136	MERGE	B
0x004a62a0	sub_4A62A0	57	MERGE	B
0x004a87a0	sub_4A87A0	32	MERGE	B
0x004b4910	sub_4B4910	11	MERGE	B
0x004b5390	sub_4B5390	26	STEP:arith_depth0	A
0x004b57e0	sub_4B57E0	39	STEP:arith_depth0	A
0x004bd3e0	sub_4BD3E0	16	MERGE	R
0x004cab10	sub_4CAB10	56	MERGE	R
0x004caf40	sub_4CAF40	143	STEP:load_overflow	A+B
0x004cdb40	sub_4CDB40	32	STEP:store_depth0	E
0x004ce040	sub_4CE040	1010	STEP:load_overflow	B
0x004d9230	sub_4D9230	4	STEP:store_depth0	E
0x004d94a0	sub_4D94A0	107	STEP:store_depth0	A
0x004dae30	sub_4DAE30	230	STEP:arith_depth0	R
0x004dd3d0	sub_4DD3D0	64	STEP:store_depth0	R
0x004dd680	sub_4DD680	56	STEP:compare_pop2_depth_lt2	R
0x004e3780	sub_4E3780	40	STEP:unary_depth_lt_need	R
0x004e6c40	sub_4E6C40	64	STEP:store_depth0	R
0x004e7f8d	start_0	5	STEP:unary_depth_lt_need	E
0x004e8292	_test_whether_TOS_is_int	10	STEP:load_st_index_ge_depth	E
0x004e8cc4	fFMOD	4	STEP:exchange_st_index_ge_depth	R
0x004e9cc8	start_2	11	STEP:unary_depth_lt_need	E
0x004e9df8	start_3	11	STEP:unary_depth_lt_need	E
0x004ece78	start_4	5	STEP:exchange_st_index_ge_depth	E
0x004ed4a8	start_5	5	STEP:unary_depth_lt_need	E
0x004eeb4c	_ldexp	20	STEP:store_depth0	R
0x004eed8b	_frexp	9	STEP:store_depth0	R
0x004f1654	__modf_default	24	STEP:store_depth0	R
0x004f1769	___libm_error_support	31	POST:unknown_in_depth	R
0x004f2550	__trandisp1	2	STEP:unary_depth_lt_need	E
0x004f25b7	__trandisp2	4	STEP:unary_depth_lt_need	E
0x004f2643	__rttospopde	2	STEP:exchange_st_index_ge_depth	E
0x004f2654	__rtzeropop	4	STEP:store_st_index_ge_depth	R
0x004f267f	_tossnan1	1	STEP:arith_depth0	E
0x004f268d	__nosnan2	1	STEP:exchange_st_index_ge_depth	E
0x004f26ad	_tossnan2	1	STEP:arith_st_index_ge_depth	E
0x004f26b7	__nan2	1	STEP:store_depth0	E
0x004f26ec	_snan2	1	STEP:arith_st_index_ge_depth	E
0x004f26f6	__rtindfpop	3	STEP:store_st_index_ge_depth	R
0x004f2737	__startOneArgErrorHandling	3	STEP:store_depth0	E
0x004f2780	__twoToTOS	7	STEP:load_st_index_ge_depth	E
0x004f27ac	__convertTOStoQNaN	1	STEP:arith_depth0	E
0x004f2869	__check_range_exit	20	STEP:store_depth0	E
0x004f3470	fFYTOX	1	STEP:exchange_st_index_ge_depth	E
0x004f3481	__fFEXP	6	STEP:arith_st_index_ge_depth	E
0x004f34b6	negYTOX	2	STEP:exchange_st_index_ge_depth	E
0x004f34d8	__rtinfpopse	2	STEP:store_st_index_ge_depth	E
0x004f34ea	__fFLN	3	STEP:exchange_st_index_ge_depth	R
0x004f3504	_rtforln0	1	STEP:store_st_index_ge_depth	E
0x004f351d	fFLNm	1	STEP:exchange_st_index_ge_depth	E
0x004f352d	_rtfor0tox	5	STEP:store_st_index_ge_depth	E
0x004f3562	tranzeropop	1	STEP:store_st_index_ge_depth	E
0x004f3569	tranindfpop	1	STEP:store_st_index_ge_depth	E
0x004f359f	__rtinfpop	2	STEP:store_st_index_ge_depth	E
0x004f35b1	_rtforexpinf	1	STEP:store_st_index_ge_depth	E
0x004f35be	__ffexpm1	18	STEP:load_st_index_ge_depth	E
0x004f3601	_isintTOS	10	STEP:load_st_index_ge_depth	E
0x004f3667	__d_inttype	12	STEP:compare_pop2_depth_lt2	W
0x004f5b20	__cintrindisp2	7	STEP:exchange_st_index_ge_depth	E
0x004f5b5e	__cintrindisp1	3	STEP:store_depth0	E
0x004f5be3	cintrinexit	21	STEP:store_depth0	E
0x004fa0b2	__ceil_default	14	MERGE	R
0x004ff3e6	Concurrency::details::ResourceManager::RoundUpScaledAllocations(Concurrency::details::AllocationData * *,uint,uint)	39	MERGE	R
0x00502d60	__floor_default	14	MERGE	R
0x00505393	__decomp	11	MERGE	W
0x00505755	__handle_exc	35	STEP:store_depth0	R
0x00505ca4	__clrfp	1	STEP:unary_depth_lt_need	E
0x0050cc9a	Concurrency::details::HillClimbing::MeasuredHistory::Variance(void)	15	STEP:compare_depth0	E
0x0050ccef	Concurrency::details::HillClimbing::MeasuredHistory::VarianceMean(void)	1	STEP:arith_depth0	E
0x0050cdd2	Concurrency::details::HillClimbing::MeasuredHistory::CoefficientOfVariationMean(void)	6	STEP:store_depth0	E
0x0050ced8	Concurrency::details::HillClimbing::CalculateThroughputSlope(int,int)	25	STEP:store_depth0	R
0x0050cf91	Concurrency::details::HillClimbing::IsStableHistory(Concurrency::details::HillClimbing::MeasuredHistory *)	2	STEP:store_depth0	R
0x0050cfce	Concurrency::details::HillClimbing::RecommendControlSetting(uint)	3	STEP:arith_depth0	R
0x0050d0a5	Concurrency::details::HillClimbing::Update(uint,uint,uint,uint)	8	STEP:arith_depth0	R
0x00511116	_fabs	10	MERGE	R
```
## 附录 B：31 个 no-native 函数（60 行）
```text
0x004F35BE	__ffexpm1	7	ftst=3 fld=2 frndint=1 f2xm1=1
0x004ECE78	start_4	4	fld=2 fldln2=1 fyl2x=1
0x00505CE0	__set_statfp	4	fld=3 fldpi=1
0x004E9CC8	start_2	3	fld=2 fprem1=1
0x004E9DF8	start_3	3	fld=2 fprem1=1
0x004F2780	__twoToTOS	3	frndint=1 f2xm1=1 fscale=1
0x004F34EA	__fFLN	3	fldln2=1 ftst=1 fyl2x=1
0x004CF190	sub_4CF190	2	fpatan=2
0x004E8292	_test_whether_TOS_is_int	2	frndint=2
0x004ED4A8	start_5	2	fpatan=1 fld=1
0x004F25B7	__trandisp2	2	fxam=2
0x004F2869	__check_range_exit	2	fscale=2
0x004F3481	__fFEXP	2	fldl2e=1 fscale=1
0x004F351D	fFLNm	2	fldln2=1 fyl2x=1
0x004F3601	_isintTOS	2	frndint=2
0x004F5BE3	cintrinexit	2	fscale=2
0x004E7F38	__fpmath	1	fnclex=1
0x004E7F8D	start_0	1	fld=1
0x004E8CC4	fFMOD	1	fprem=1
0x004F2550	__trandisp1	1	fxam=1
0x004F26F6	__rtindfpop	1	fld=1
0x004F3470	fFYTOX	1	fyl2x=1
0x004F34D8	__rtinfpopse	1	fld=1
0x004F3504	_rtforln0	1	fld=1
0x004F3519	fFLOGm	1	fldlg2=1
0x004F352D	_rtfor0tox	1	fld=1
0x004F359F	__rtinfpop	1	fld=1
0x004F35B1	_rtforexpinf	1	fld=1
0x004F5D5D	__fload	1	fld=1
0x00505CA4	__clrfp	1	fnclex=1
0x00506A0F	__frnd	1	frndint=1
```

## 参考行号
- `analyze_x87_heights()`：lower.cpp:4347-4454；`x87_step_valid()` 4291-4345；`x87_stack_delta()` x87_semantics.h:115-141；`x87_consumes_st0()` x87_semantics.h:145-162。
- `x87_native_supported()` lower.cpp:1224-1264；`check_instruction()` x87 路径 3555-3572；`lower_x87()` Simple 5074-5101；`lower_x87()` 开头 static 检查 4763-4769。
- `resolve_target()` 3490-3542（3532-3538 wide stack arg 早退）；`call_return_kind()` 1809-1824；`effective_return_kind()` 166-168；`x87_declared_depth_` 10147-10193。
- “Double return call” 的次生消息：8473-8494、8708-8734；`handle_manual_call()` 8875-8911。
