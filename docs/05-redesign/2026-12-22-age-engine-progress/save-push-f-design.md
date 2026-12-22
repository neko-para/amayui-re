# F 类：callee-saved save `push ebx/esi/edi` 识别设计

日期：2026-12-22（只读设计，未改任何仓库跟踪文件，未运行 `cmake --build`）

输入基线：`.tmp/age-codegen/call-args-mismatch-analysis.md` §2.6、§2.7、§3。
目标代码：`apps/age-engine/src/codegen/emit/lower.cpp` 的 `structural_analysis()` /
`mark_save_pairs()`；样本：`apps/age-engine/generated/functions_13.cpp::guest_fn_004F0CE5`（`__mtinit`）。

> 快照口径：报告（21:10）的口径是 **220 条 `call_args_mismatch` / 210 函数 / 87 目标** 加
> **77 条 `indirect_target_args_mismatch`**，合计 297 个调用点。本文用当前 `generated/`
> （manual.tsv 23:18）按报告同一判据复算得到 **223 / 210 函数** 与 **78 / 75 函数**；说明
> 两次生成之间有少量漂移（±3 / +1 行）。下文估算以报告口径（220 + 77）为主，复算值并列给出。

---

## 0. 结论摘要

1. **直接原因**：`structural_analysis()` 的 prologue 识别是一个**只认 StandardEbp/EhEbp、
   只认连续白名单前缀**的扫描器。`frame_recognized()` 为假（Frameless，如 `__mtinit`）时
   完全不跑；StandardEbp/EhEbp 一旦在 `push ebx/esi/edi` 之前遇到 `mov esi,ecx`、`test`、
   `mov ebx,[ebp+0xc]` 等非白名单指令，就 `break`；prologue 之外的**分支内**保存
   （如 `sub_4AAA50` 的 `push edi @0x4AAA8D`）也永远进不了
   `saved_regs` / `prologue_saved`。随后 epilogue 的 `pop` 也只把 `reg==5 || prologue_saved.count(reg)`
   的 `pop` 看作 epilogue。
2. **`mark_save_pairs()` 没有兜住它**：
   - `save_search()` 的栈深度账只处理 `Push/Pop/Call/Leave`，**完全忽略 `add/sub esp,imm`**；
   - 它把 `call_arg_estimate()` 的**声明栈参个数**当作所有调用的栈变化加上去，不区分
     `CleanupOwner::Caller`（cdecl）和 `CleanupOwner::Callee`（stdcall/thiscall）。
     对 `call; pop ecx` 或 `call; ...; add esp,0xc` 的调用，倒退时把参数数与清理数
     **重复计一次**，depth 永远回不到 0；
   - `call_arg_estimate()` 的 `heuristic_args` 只看 block 开头连续的 save-like push 前缀，且
     取 `max(typed_args, heuristic_args)`；一旦块内中间还有未被识别的保存 push，或目标 ABI
     本身是 `callee_abi_unsupported` / `width_unconfirmed`（例如 `sub_4AAA50` 的两个 callee），
     depth 就会被毒化；
   - `register_written_before()` 是**线性指令顺序**扫描（不是 CFG 的“所有路径都写过”），
     `register_written_between()` 的 ABI-param 特判也会拒绝真实保存；
   - 它不检查 pop 之后寄存器是否还会被读（pop 后读会因结构 pop 触发 `reg = 0;` 而语义变化），
     也不检查保存槽是否被写/被调用吃掉；
   - 分支合流处要求所有前驱找到**同一个 push 索引**，某个路径多一个未计入的 pop/push
     即失败。
3. **建议**：保留现有 prologue 扫描，但在 `structural_analysis()` 末尾加一个**基于数据流/令牌栈的
   save-pair 恢复 pass**（不是再扩白名单）：
   - Step A：Entry-value 数据流（`r` 在 push 点等于函数入口值）；
   - Step B：对每个候选 push，做 **per-candidate forward token-stack 验证**：从 push 后开始，
     逐块跟踪“候选槽之上有多少未受保护的栈字 / 哪些是受保护的 Save token”，要求
     **每条可能回到 `ret` / 正常尾跳的路径**都在调用参数区之外，最终被 `pop r` 精确消费，
     且 pop 后 `r` 到下一次写/出口前不可读；
   - 调用栈效果用目标 ABI 的真实 `CleanupOwner/ret_imm_bytes`（caller-cleanup 的
     `pop ecx`/`add esp,N` 由后续普通指令自然抵消）；间接/ABI 不明的调用采用保守的
     “只消耗未受保护的 pending、不消耗 Save token”规则（见 §3.5，`__mtinit` 需要这一条）。
4. **关键确认**：把 `__mtinit` 的 `push esi @0x004F0D02` 标为 save push 后，块
   `L_004F0D02` 的 pending 由 3 变 2（`push 0x005303ec`、`push edi`），于是
   `call esi @0x004F0D0F`（resolve 到 `KERNEL32!GetProcAddress`，2 个栈槽）通过 gate，
   生成 **`rt::shim_GetProcAddress(p1, p0)`**（`p0 = 0x005303ec`，`p1 = edi`）。
   注意 `__mtinit` 仍有非 F 的 `0x4F0E04`（2 vs 1，留下一个给紧接着的 `call eax`）和
   `0x4F0E33` 等 mismatch，也有 `indirect_target_ambiguous`；**它不会整函数 auto**，只是
   该 GetProcAddress 调用点变 live。这一点必须写进验收，不要拿整函数状态当判据。
5. **估算（按报告口径）**：`call_args_mismatch` −220（当前复算 −223）；`indirect_target_args_mismatch`
   −77（当前 −78）；`pop_without_push` 当前 F 集 669 行中 **575 行是 save-reg 的 pop**，至少
   −575、连同耦合的 `pop ecx` 最多 −669；`emitted_auto` 报告上限代理 **+45、严格 +1**。
   但按“只做 save push/pop 配对”再剔除 23 个还带 `pop ecx`（caller-cleanup）残留、以及
   无正常出口的 `sub_4539B0`，**现实安全上限约为 +21（不处理 noreturn 时）/ +22（允许
   noreturn 作为终止路径时）**；不要承诺 +45。详见 §5。

---

## 1. 现状代码的精确行为

### 1.1 `structural_analysis()` 的 prologue 门为什么关着

`apps/age-engine/src/codegen/emit/lower.cpp:2565-3370`：

- `frame_recognized()` 只接受 `BodyFrameKind::StandardEbp` / `EhEbp`（`:2000` 左右）。
- `if (frame_recognized() && !seh_prolog4_shape)`（`:2598`）之后才是 StandardEbp/EhEbp 的
  prologue 循环：
  - StandardEbp：允许 `mov edi,edi`、`push ebp; mov ebp,esp`，然后在 `while` 里允许
    `push ecx`（需证据）、GS cookie 三元组、`sub/add esp,imm`、**连续的**
    `push ebx/esi/edi`（`reg==3||6||7`，`:2753-2760`）。遇到任何其它指令就 `break`（`:2762`）。
  - EhEbp：只允许 cookie 形态、`sub/add esp`、`push reg` 等；遇到其它也 `break`（`:2802-2850`）。
  - 所以 `saved_regs` 只包含**该连续白名单前缀里**的 push 寄存器；`prologue_saved`
    （`:3183`）也仅此集合。
- 后面的 epilogue 反向扫描（`:3184-3358`）只把
  `reg==5 || prologue_saved.count(reg)!=0` 的 pop 看成 epilogue pop（`:3220`）。
  漏了 push ⇒ 自然漏了对应 pop ⇒ `pop_without_push`。
- 最后才调 `mark_save_pairs()`（`:3370`），所以未识别的保存 push 只能靠它兜底。

典型“延迟”位置（全在 `while` 碰到非白名单处 `break`）：

- `sub_4FA798`：`push ebp; mov ebp,esp; test byte [ebp+8],1;` → 到 `push esi @0x4FA7A1`
  前遇到 `test`，break。
- `sub_43E550`：`push ebp; mov ebp,esp; push ebx;`（这一条收了）→ `mov ebx,[ebp+0xc]`
  处 break，后面的 `push esi @0x43E557`、`push edi @0x43E558` 漏掉。
- `sub_4AAA50/AAC00/AACA0`：GS cookie 三元组本身被现有 matcher 识别，`push ebx @0x4AAA63`、
  `push esi @0x4AAA64` 已 structural（生成物里没有对应 manual/Pending）；真正的 F 是
  `0x4AAA8B jne 0x4AAAD8` 之后、分支内的 `push edi @0x4AAA8D`（以及分支末尾的
  `pop edi @0x4AAAD7`），prologue 扫描不可能覆盖到分支里。
- `__mtinit`：Frameless，`frame_recognized()` 为假，一条 prologue 都不走；连
  `push edi @0x4F0CE7` 都是靠 `mark_save_pairs()` 已经配上的（0x4F0D00 的
  `pop edi` 使它留下 `edi = 0;`），`push esi @0x4F0D02` 则没配上。
- `0x50979F` / `0x50B313`：Frameless。`mov edi,edi; push ebx; xor ebx,ebx; push esi;
  ...`，连函数入口的第一个 save 都不在 prologue（没有 frame）。
- `0x4042C0`：StandardEbp；`push ecx; push esi; ... call ...; test eax,eax; je ...;
  push ebx @0x4042E3; push edi @0x4042E4; ...`，保存 push 在**分支里**，不在 prologue。
- `0x4539B0`（报告里 strict 唯一翻盘）：StandardEbp+GS cookie 之后
  `mov eax,[ebp+0xc]; push esi @0x4539C6; push edi @0x4539C7; push eax; call 0x453830`，
  函数以 `call _CxxThrowException` 结束、**无 `ret`/尾跳**，是唯一“没有 pop 可配”的 F 形状。

### 1.2 `mark_save_pairs()` 的具体失败（逐条对应代码）

`mark_save_pairs()` 在 `:3559-3594`；`save_search()` 在 `:3479-3557`；`call_arg_estimate()`
在 `:3422-3477`；`register_written_before()` 在 `:3403-3410`。

1. **`add/sub esp,imm` 完全不在 save_search 的状态机里**
   （`save_search` 只判 `Op::Push/Pop/Call/Leave`，`:3495-3512`）。
   `sub_43E550` 的 `call _memset @0x4E7400`（CleanupOwner::Caller，ret_imm=0）后面有
   `add esp,0xc`；倒退时这条 `add esp` 被忽略，深度差 3，永远配不上最外层的
   `push esi/push edi`。`0x50979F` 的 `call 0x4EC78B; add esp,0x18` 同理。
2. **把“声明栈参数个数”当成 call 的栈变化，且不区分 cleanup owner**
   （`call_arg_estimate` `:3422-3477`：`typed_args = max(offsets)/4+1`；
   `return max(typed_args, heuristic_args)`）。
   `sub_4FA798`：`call operator delete @0x4E6F18` 的 `ret_imm=0`（Caller），后面
   `pop ecx @0x4FA7B2` 才是清参数。save_search 在 `call` 处加 1（declared 1），又在
   `pop ecx` 处加 1（depth++），然后 `push esi @0x4FA7AC` 已把深度减到 1 而不是目标
   0，于是前面的 `push esi @0x4FA7A1` 不是 depth 0 → miss。
   `__mtinit` 的 `call __calloc_crt @0x4F4406`（Caller 2 args）+ 后续 `pop ecx`×2 同理。
   正确做法是：**caller-cleanup 的调用本体的栈变化 = 0**；参数清理由后面的
   `add esp,N` / `pop` 正常计入；只有 `CleanupOwner::Callee` 才取
   `ret_imm_bytes/4`。
3. **`call_arg_estimate` 的 heuristic 会把尚未识别的保存 push 算进参数**
   （`:3453-3476`）：它只能剥掉 block 边界起的一段连续 save-like push 前缀。
   块内延迟保存（`sub_43E550` 的 `push esi/edi` 在 `mov ebx,...` 之后、紧接着参数 push）、
   分支块内的 save（`__mtinit` 的 `push esi` 在 `L_004F0D02` 开头尚算前缀，
   但 `0x4042C0` 的 `push ebx/edi` 与 `push 0x100` 交错就不行）都会落入 heuristic 的
   “参数”计数。对 ABI 不可信的 callee（`sub_4AAA50` 的 `call 0x40C310` 声明 3 个槽但
   caller 只推 2 个、`call 0x40C910` 声明 1 个却推 2 个），`max(typed, heuristic)` 还会
   把一个错误的数字带进 depth，让本来能配的 push/pop 也配不上。
4. **仅线性 `register_written_before`，不是路径敏感**
   （`:3403-3410`）：所有 `insns_[j]`（`j < push_index`）里出现该寄存器的写就拒绝，
   无论那条写在不可达分支、或之前已被一个 save/pop 恢复过。反过来，它也不检查
   “从入口到 push 的每条路径”。
5. **ABI param 特判**
   （`:3584-3587`）：若 ABI 把 `ebx/esi/edi` 声明为参数寄存器且 push→pop 之间有写，
   就 `continue`；这恰恰会拒绝真正的保存（save 之后当然会写该寄存器）。对没有声明成
   param 的寄存器又没有这项写检查。
6. **没有“pop 之后 r 必须死”的检查**：`states_[q].save_pop` 的结构化 pop 在 emission
   时会对非 ABI-param 寄存器直接生成 `r = 0;`（`:10577-10583`）。如果 pop 之后还有
   `read r`，把 pop 结构化就会改变语义（读到的 0 而不是栈上恢复值）。
7. **分支合流只接受所有前驱给出同一个 push 索引**（`:3527-3553`）；`save_search` 的
   `active` 以 `(block, depth)` 为 key 并设 20000 budget。路径上一个未被计数的
   `pop ecx`（caller cleanup）或未计数的 `add esp` 就会让某条前驱 depth 不等；
   即使所有路径都经过同一个 push，也会在某个合流点整体失败。

### 1.3 现有快照复算（只读，不重建）

用 `generated/manual.tsv` + `scout-push-ecx-insns.pkl` 的指令，按报告判据
（`pending` 中“入口到该 push 前该寄存器未写”的 `ebx/esi/edi/ebp` push 数 k，
`pending−k == declared slots`）复算：

| 项 | 报告口径 | 当前快照复算 |
|---|---:|---:|
| F `call_args_mismatch` 行 | 220（210 函数） | 223（210 函数） |
| F `indirect_target_args_mismatch` 行（pending>slots 且含 save push） | 77 | 78（75 函数） |
| F 函数并集 | — | 280 函数 |
| F 函数内 `pop_without_push` | 报告只说 209/210 direct 函数有 | 669 行 / 279 函数；其中 `esi 272, edi 195, ebx 108`（575）与 `ecx 94` |
| direct F 函数内 `pop_without_push` | 209/210 函数有 | 467 行 / 209 函数 |
| indirect F 函数内 `pop_without_push` | — | 223 行 / 75 函数 |

（`ecx` 的 94 个 pop 是 caller cleanup 的 `pop ecx` 一类，不是 save-reg pop；
见 §5 对实际翻盘的修正。）

---

## 2. 代表函数（10 个，全部只读反汇编）

下面 `A` 指入口到 push 前未写该寄存器（report 的 F 判据）；`*` 表示当前快照仍 manual。

| # | 函数 / EA | 形态 | 关键指令（EA + 内容） | 为什么漏 | F 修复后 |
|---|---|---|---|---|---|
| 1 | `__mtinit` `0x004F0CE5`* | Frameless，多 ret | `0x4F0CE7 push edi`（已配）; `0x4F0CF7 jne 0x4F0D02`; `0x4F0D02 push esi`; `0x4F0D03 mov esi,[0x51d2c8]`; `0x4F0D09 push 0x5303ec`; `0x4F0D0E push edi`; `0x4F0D0F call esi`; `0x4F0E04 call edi`; `0x4F0E06 call eax`; `0x4F0E33 call edi`; `0x4F0E5D pop esi`; `0x4F0E5E pop edi`; `0x4F0E5F ret`; 早退 `0x4F0CF9-0x4F0D01` 有 `pop edi; ret` | frameless ⇒ prologue 0 步；`push esi` 在分支后；caller-cleanup `call __calloc_crt`+`pop ecx`×2 使 save_search 深度误差；indirect 目标在 structural 阶段未解析 | push esi/pop esi 配对；**0x4F0D0F 的 pending 3→2，live `rt::shim_GetProcAddress(p1,p0)`**；仍因非 F 的 0x4F0E04/0x4F0E33 等 manual，不会整函数 auto |
| 2 | `sub_4FA798` `0x004FA798`* | StandardEbp，cdecl cleanup | `test [ebp+8],1`; `push esi 0x4FA7A1`; `mov esi,ecx`; `je`; `push esi 0x4FA7AC`（实参）; `call 0x4E6F18`（operator delete，Caller，ret=0）; `pop ecx 0x4FA7B2`; `pop esi 0x4FA7B5` | prologue 在 `test` break；save_search 在 call 处加 1、pop ecx 再加 1，深度差 | 只有 `0x4FA7A1` 是 A；`0x4FA7AC` 因为 `mov esi,ecx` 之前已写 esi，绝不能当 save。修复后 `push esi` 结构、`pop esi` 结构；`pop ecx` 残留仍属另一个 call-cleanup 问题 |
| 3 | `sub_43E550` `0x0043E550`* | StandardEbp，两个 ret | `push ebx 0x43E553`; `mov ebx,[ebp+0xc]`; `push esi 0x43E557`; `push edi 0x43E558`; `push 0x6c; push 0; push ebx`; `call _memset 0x4E7400`; `add esp,0xc`; `0x43E600 pop edi; pop esi; ... pop ebx` / `0x43E609 pop edi; pop esi; ... pop ebx` | `mov ebx,[ebp+0xc]` 处 prologue break，esi/edi 漏；save_search 不认 `add esp,0xc`；两个 ret 出口的 pop 必须分别覆盖 | 三条 push 都能通过 token 验证（esi/edi 作为受保护 token，_memset 的 Caller 清理由 add esp 抵消）；pop 配对成为 epilogue pop |
| 4 | `sub_4AAA50` `0x004AAA50`* | StandardEbp + GS cookie | `sub esp,0x5d8`; GS cookie 三元组（被现有 matcher 识别）；`push ebx 0x4AAA63`; `push esi 0x4AAA64`（均已 structural）；`jne 0x4AAAD8` 分支里 `push edi 0x4AAA8D`; `0x4AAAD7 pop edi`; `0x4AAADB pop esi`; `0x4AAADE pop ebx`; ... `call __security_check_cookie`; `mov esp,ebp; pop ebp; ret 4` | **分支内**的 `push edi`/`pop edi` 不在 prologue；`call 0x40C310` 的 ret_imm=12 但只推 2 个（`call_arg_missing`/`callee_abi_unsupported`）会把 save_search 的 depth 毒化；分支里的 `pop edi`/`pop esi` 需路径合流 | token 验证接受 `push edi`（ebx/esi 已是 structural）；函数仍有 callee ABI 等其它 manual，不 auto；它说明**不能只靠 `call_arg_estimate` 的 max(typed,heuristic)** |
| 5 | `sub_4AAC00` `0x004AAC00`* | 同 4，sibling | 同形状，`0x4AAC63/64/8D`、`pop` 0x4AAC87/8B/8E | 同上 | 同上 |
| 6 | `sub_4AACA0` `0x004AACA0`* | 同 4，sibling | 同上 | 同上 | 同上 |
| 7 | `sub_50979F` `0x0050979F`* | Frameless，尾跳 | `mov edi,edi; push ebx 0x5097A1; xor ebx,ebx; push esi 0x5097A4`; `push ebx; push ebx; mov esi,ecx; push ebx`; `call [0x51d2c4]`; ... `call 0x4EC78B`; `add esp,0x18`; `call [0x51d158]`; `mov ecx,esi; pop esi 0x5097EF; pop ebx 0x5097F0; jmp 0x4FAAA9` | 无 frame ⇒ prologue 不跑；`xor ebx,ebx` 之后的 `push ebx` 是实参（写过的 ebx 不能再当 save）；`call; add esp,0x18` 不被 save_search 计；尾跳不是 ret，但 pop 在尾跳前 | `0x5097A1/0x5097A4` 通过（ebx 在 xor 前是入口值）；后续 `push ebx` 不被误判；pop 配对；`add esp,0x18` 必须被计入 token depth |
| 8 | `sub_50B313` `0x0050B313`* | 同 7 | `push ebx 0x50B315; push esi 0x50B316; ... add esp,0x18; pop esi 0x50B35D; pop ebx 0x50B35E; jmp` | 同上 | 同上 |
| 9 | `sub_4042C0` `0x004042C0`* | StandardEbp，分支内 save，import 间接调用 | `push esi 0x4042C4`（已 structural）; ... `test eax,eax; je 0x40431C`; `push ebx 0x4042E3; push edi 0x4042E4`; `push 0x100; lea edi,[esi+0x410]; push edi; push eax; call [0x51d43c]`; ... `call [0x51d378]`（wsprintfA，cdecl varargs）; `add esp,0xc`; ... `pop edi 0x404313; pop ebx 0x404314; ... pop esi 0x404317` | prologue 白名单不收分支内 push **ebx/edi**（esi 已在 prologue 里）；`call mciGetErrorStringA`/`wsprintfA` 的 slot 计数和 varargs 清理让 `call_arg_estimate` 乱；`pop` 在分支汇合处 | token 验证接受 `ebx/edi`；`wsprintfA` 的 Caller/varargs 清理应取 0 效应（后续 `add esp,0xc` 才消费），不能拿 contract 的 3 当 callee 弹出 |
| 10 | `sub_4539B0` `0x004539B0` | StandardEbp + GS cookie，**无正常出口** | `push esi 0x4539C6; push edi 0x4539C7; push eax; call 0x453830`（pending 3 vs slots 1）; 最后 `call _CxxThrowException 0x4E8A6E`，无 `ret`/尾跳 | 唯一 strict flip；无 pop 可配，save 只对 unwind 上下文有意义；`call 0x453830` 是已知直接调用，但后续是 noreturn | **建议 fail-closed 不标**（除非另做“到达 noreturn 调用的路径无需 pop”规则，并证明目标 `no_ret`）。若不做，报告 strict 1 不应被当成保证 |

补充：报告还列出 `operator delete`（`sub_4FA798`）、`operator new[]`、`_memset`、`__ftol2_sse`、
`std::_Xout_of_range`、`__errno`、`__calloc_crt` 等；当前快照里部分函数已因之后的其它修复改变状态
（生成物未跟踪，见 §1.3），但形状和规则不变。

---

## 3. 精确、零误杀的新识别规则

### 3.1 数据模型与定义

- 只处理 **32-bit GPR 栈 push**：`Op::Push`，单操作数，`OperandKind::Reg`，`RegClass::Gpr32`，
  `width_bits == 32`，无 lock/rep/segment override；`r ∈ {ebx(3), esi(6), edi(7)}`。
  **ebp(5) 不在新 pass 里**：它在 StandardEbp/EhEbp 中是 frame；现有 prologue/epilogue 已处理；
  不要为 `push ebp` 重开一条路（会与 `frame_check` 的 FrameModified 竞争）。
- `Entry(r)`：从函数入口沿该路径，`r` 没有被写过。实现为 per-instruction forward dataflow：
  - 入口全部 `Entry`；
  - 任意 `gpr_write_mask & gpr_bit(r)`（含 pop 目标、隐式写） → `Other`；
  - join：所有前驱都 `Entry` 才是 `Entry`，否则 `Other`/`Unknown`；
  - `structural_noop`（`mov edi,edi`）不算写；`states_[j].save_pop && save_pop_reg==r`
    可以把状态恢复为 `Entry`（可选第二轮；本轮可保守不做）。
- 候选 save push `p`：`p` 非 structural（已经是 structural 的 prologue save 直接算受保护 token）、
  `state_in[p].Entry(r)==true`。这比 `register_written_before` 严格（路径敏感），也比它
  宽容（不因别的分支/不可达代码写过而拒绝）。
- **Save token**：若 `push r` 的 `state_in.Entry(r)` 为真（无论它已是 structural 还是本轮候选），
  栈模型给它一个 `Save(r)` token；否则 `Other` token。本轮只验证尚未 structural 的候选。
- **受保护 token**：凡 `state_in.Entry(r)` 为真的 `push r`，在模拟里都先作为 Save token。
  但“先当作 Save”不能直接成为结论：候选在模拟里依赖到的每一个其它 Save token 必须
  要么本来已经 structural，要么也在同一轮通过（并递归满足）；任何依赖候选没通过就撤回
  依赖它的候选。实现可对全函数所有 Entry 候选跑一遍、再反复剔除未通过者直到不动点
  （或保守地只用已 structural/已接受 token 重验；结果更少但同样安全）。
  `toks` 里的 token 不会被任何 call 当成参数字吃掉。

### 3.2 单候选 `p` 的 forward token-stack 验证

状态（按块入口 join；同块内顺序处理）：

```
(phase, d, toks, clobbered)
phase ∈ {Live, Restored}
d     = 候选槽之上、未被保护的其他 4-byte 栈字数量
toks  = 候选槽之上、按压栈顺序的受保护 token 寄存器列表（Save(r)）
clobbered = p 之后是否发生过对 r 的写（用于 §3.5 的 unknown-call 守卫）
```

初值（在 `p` **之后**）：`phase=Live, d=0, toks=[], clobbered=false`。
从 `p` 的下一指令开始沿 CFG 传播，块内按顺序；`p` 所在块的入口状态只从 `p` 后开始算。
`p` 之前的区域不参与（不需要知道 caller 栈）。

转移表：

| 指令 | `phase==Live` 时 |
|---|---|
| `push r`，`r∈CS` 且 `Entry(r)` | `toks.push_back(r)`（受保护；**不**加 `d`） |
| `push` 其它（含已写过的寄存器、imm/mem） | `d += 1` |
| `pop reg` | `d>0` → `d -= 1`（消费普通 pending；`reg` 不参与匹配）；`d==0` 且 `toks` 非空 → 必须 `toks.back()==reg`，然后 `toks.pop_back()`；`d==0` 且 `toks` 空 → 仅当 `reg==r` 时 `phase=Restored` 并记录本 pop 索引 q，否则 reject |
| `add esp, 4k` | 若 `k>d` → reject（会剥到受保护 token/候选）；否则 `d-=k` |
| `sub esp, 4k` | `d += k` |
| `call` 且 **cleanup 已知** | `k=callee_popped_words`（见 §3.4）；若 `k>d` → reject；否则 `d-=k` |
| `call` 且 **cleanup 未知** | 见 §3.5：要求 `d>0` 且 `clobbered`，然后 `d=0`；否则 reject |
| `leave` / `mov esp,ebp` / 其它写 ESP 的指令 | reject（除非已是 Restored） |
| `ret` / `ret imm` | 必须 `phase==Restored`；否则 reject；是路径终点 |
| 直接 `jmp` 到函数内 | 正常走 CFG 后继 |
| `jmp` 到函数外（尾跳） | 视为出口；必须 `phase==Restored` |
| 其它栈效应指令（`pushad/popad`、`enter`、`pushfd/popfd` 等） | 不建模，直接 reject 候选 |
| `phase==Restored` 之后遇到读 `r`（`gpr_read_mask & bit(r)`）且在读到之前没有写 `r` | reject（save_pop 会被生成 `r=0;`，不能丢失被读的恢复值） |
| `phase==Restored` 之后遇到写 `r` | `clobbered=true`，读依赖被杀死，正常继续 |
| 任意内存写，其地址可能覆盖候选槽 `[esp+4d, esp+4d+4)` | reject（栈槽被就地写坏）；见 §3.6 |

Toks/d 的任何变化都按状态传递；**块 join 时 `(phase,d,toks,clobbered)` 必须完全一致**，否则该
候选 reject（不做 union/最优近似）。每个候选维护自己的 visited `(block,state)`，设
`budget`（建议 `64*blocks + 4096`），超预算 reject，不 panic。

候选接受的条件：

1. 从 `p` 可达的每一个出口（`ret`、尾跳、noreturn 终止，若允许）都处于 `Restored`
   或（仅当 §3.6 的 noreturn 规则有证据）noreturn 终止。**不能把“块没有后继”自动当成功**；
   无后继且 `phase==Live` 必须 reject。
2. 至少记录到一个 `pop r` 站点 q（其实是每个出口路径一个或共用一个）。
3. `clobbered` 在到达 q 前为真（`r` 在 push→pop 之间被写过）——排除
   `push r; call f(cdecl); ...; pop r`（pop 只是清理实参，r 根本没当 scratch）这种假保存。
4. 所有满足条件 1-3 的路径都一致通过。

成功后提交：
`states_[p].structural=true; states_[p].save_push=true;`（**不要**设 `clears_pending`），
并对记录到的每个 q：`states_[q].structural=true; states_[q].save_pop=true;
states_[q].save_pop_reg=r;`。
如果某个 q 已经 structural 但不是同 r 的 save_pop（例如已在某条 epilogue interlude 中），
reject 候选而不是覆盖。

### 3.3 为什么必须做“token/受保护”而不是给 `save_search` 打补丁

只用 `save_search` 修 `add esp` 和 cleanup 数字，仍会在有**其它未识别 save push**时把两个
save 当一个参数区（`sub_43E550` / `0x4042C0` 的 `push esi/edi` 在 `push ebx` 之上）。
Token 模型把已确认/待确认的 save 与真正的 pending 分开：call 只消费 `d`（未保护），
受保护的 Save token 只能被“同寄存器的 pop”按 LIFO 消费，消失的只能是调用参数或已恢复的
save。这样 `43E550` 的 `push esi/edi` 不会被 `_memset` 的 3 个参数吃掉，`50979F` 的
`push ebx` 也不会被后面的 `push ebx` 实参顶替。

### 3.4 call effect 从哪里取

对每个 `call`：

- 直接调用：`resolve_target(target)` 得到 `TargetInfo`；用 target 的
  `abi->cleanup` 和 `abi->ret_imm_bytes`（`BodyAbiResolution` 有这两个字段）：
  - `CleanupOwner::Callee`：`k = ret_imm_bytes / 4`。
  - `CleanupOwner::Caller`：`k = 0`（参数由后面的 `add esp`/`pop` 正常计入）。
  - 没有可用 ABI / `width_unconfirmed` / `type_unconfirmed` / `CleanupOwner::Unknown`
    → 走 §3.5 unknown。
- 间接调用 / import：
  - 若已有结构化的 target 信息（import contract 可用、`proto_conv` 为 stdcall 一类）：
    Win32 `Usable` API 是 callee-cleanup，`k = import_contract.stack_slots`；
    **`state==VarArgs`（如 `wsprintfA`）是 cdecl，`k=0`**；非 stdcall contract → unknown。
  - 目标已解析到内部函数：用该函数的 `BodyAbiResolution` 同上。
  - 其它（target 未解析/ambiguous/继承寄存器）：unknown，走 §3.5。
- 实现建议：在 `structural_analysis()` 的新 pass 里用 `resolve_target` / target ABI 取；
  `analyze_indirect_targets()` 当前在 structural 之后，若想用它的解析结果，可把它移到
  structural 之后、新 pass 之前（它只读 `states_.structural` 来跳过指令；对 push/pop 的
  target 数据流没有写寄存器差别）。若不想改 pass 顺序，可先只用“直接 call 的 ABI +
  间接 call 全走 unknown”实现；**本次代表函数验证中这样也成立**（§3.5 的规则能覆盖
  `__mtinit` 的 `call esi`）。但更精确的实现应使用可得的间接目标契约。

### 3.5 unknown call 的唯一乐观规则（必须显式记在代码注释/守卫里）

`call` 的 cleanup 未知时：

```
if phase == Live:
    if d == 0: reject candidate          # 候选槽在栈顶，无法证明调用不消费它
    if not clobbered: reject candidate   # r 仍是入口值，可能是作为实参被 push
    d = 0                                # 认为候选槽之上的未保护字正是本次调用的参数区
```

- **为什么不是“随便消费”**：`toks` 里的受保护 save 永远不能被未知 call 吃掉；这条只消费
  `d`（非保护 pending）。因此 `43E550` 的 esi/edi、`__mtinit` 的 esi、`50979F` 的
  ebx/esi 不会被当参数。
- **为什么需要 `d>0`**：如果候选在栈顶（`d==0`），任何未知调用都可能把它当第一个实参，
  不能证明它是 save（例：`push ebx; call unknown; ...`）。要求 `clobbered` 是因为合法的
  save 通常在 push 后会被当作 scratch 重写；若 r 从未写过，更可能是把入口值当参数传。
- **残余假设**：若某个未知 target 的调用实际上消耗了 `d+1` 个槽（包括候选），或消耗了
  少于 `d` 个而留下旧 pending，这条规则会错误地让候选通过。对 ABI 合法、编译器生成的
  栈帧，call 不会越过 save 槽去消费更低字，且调用完成后参数区会清干净；本仓的 F 样本
  均满足。若要把这部分也“机械可证”，只能把未知调用全部 fail-closed，代价是
  `__mtinit` 的 `call eax` 路径无法证明、进而 `push esi` 也不能标；本任务要求的
  `0x4F0D0F` 变 live 就丢了。建议保留该规则并把 `clobbered/d>0` 写成守卫测试；
  对 `callee_abi_unsupported` 的函数整函数仍 manual，不会被当成 auto 放行。

### 3.6 noreturn / 异常路径

- `ret` / 尾跳是正常出口，必须 `Restored`。
- 到 `call` 目标的路径若是**已知 noreturn**（证据优先用目标 `BodyAbiFacts::no_ret` /
  `ret_count==0` + `no_ret` 的显式事实，而不是按符号名猜），则可以把 `phase==Live` 的
  该调用当作终止路径（不要求 pop）；仅当所有出口都这样终止或已 Restored 才接受。
  用它可覆盖 `sub_4539B0` 的 `call _CxxThrowException`，但需要先确认 `no_ret` 证据；
  否则按 §3.2 条件 1 直接放弃 `sub_4539B0`（建议第一版这么做）。
- SEH funclets / 异常 unwind 出口：不作为普通 CFG 出口（它们不是 `ret`）；只要普通
  返回路径满足条件即可。`is_unreachable_frame_reset` 之类的现有过滤保持原样。
- 有 `SEH_prolog4/EhEbp` 的函数已由现有逻辑给出 `prologue_saved`；新 pass 只需处理
  `states_[p].structural==false` 的剩余候选。

### 3.7 槽 clobber 与栈指针边界

- 由 `d` 可知候选槽在当前 ESP 之上的字偏移：地址区间 `[esp + 4d, esp + 4d + 4)`。
  对任何 `operand.write && kind==Mem`：
  - 若地址是 `esp + const` 且常位移已知：与上述区间相交 → reject；
  - 若基址为 `ebp` 且帧已识别（StandardEbp/EhEbp）：在候选点记录当时的 ESP 相对 EBP
    偏移，把候选槽换算成固定 `ebp + off`，再与 EBP-relative 写比较；不能换算时，任何
    可能改栈的写 → reject；
  - 其它 `esp`/`ebp` 不明的写（含 `mov [esp],...` 的常见局部 scratch）一律 reject 候选；
    绝不说“大概不覆盖”。
- 任何未建模的 ESP 写（`and esp, -8`、`mov esp, [ebp-d]`、`popad` 等）在 `phase==Live`
  时 reject。`0x4F0CE5` 这类 frameless 分支里若出现 `and esp` 就先放弃，不能猜。
- 只把 `Entry(r)` 的 `push r` 当 token；`push dword ptr [mem]`、`push imm8/imm32`、
  16-bit operand、`push cs/ds/...` 都是普通 pending。

### 3.8 反例与为什么不会误杀

| 反例 | 形状 | 新规则如何拒绝 |
|---|---|---|
| 入口值当实参 | `push ebx; call f(ret 4 或 caller cleanup); ...`（无 pop ebx save） | 在已知 call 处 `k>d=0` reject；若 call 未知则 `d==0` reject。无 pop 则不满足条件 2 |
| 入口值实参 + 后续 pop 清理 | `push ebx; call f(cdecl,1); pop ebx; ret`（实质是参数压栈+清理，不是 save） | `clobbered==false`（没有写 ebx）→ 条件 3 reject；即使把它当 token，也没有“r 被写过”的证据 |
| push 后已写，之后同寄存器 push 实参 | `push esi; mov esi,ecx; push esi; call ...; pop esi; ret`（`sub_4FA798` 形状） | 只有第一个 push 是 Entry(esi)，第二条 state=Other → 进 d；call 用 `k=1` 消费它，Save(esi) token 不消费；结果正确 |
| 交叉 pop | `push ebx; pop ecx; pop ebx; ret` | `d=0,toks empty`，pop ecx（dst!=ebx）reject；现有 `guard_save_pairs` 已覆盖 |
| 分支内仅部分路径写 r | `test ...; jz L; mov esi,eax; L: push esi; ...` | Entry 数据流在 join 变成 Other/Unknown → 该 push 不是候选 |
| pop 之后读 | `pop ebx; mov eax,ebx; ret` | 进入 Restored 后按 §3.2 的读检查 reject；pop 保持 manual，不会生成 `ebx=0` |
| 候选槽被写 | `push ebx; mov [esp], eax; ... pop ebx; ret` | `[esp]` 与 `[esp+4d]` 相交 → reject |
| 候选在栈顶遇未知调用 | `push ebx; call reg; pop ebx; ret` | `d==0` reject；不把未知 call 当无参 |
| 有 caller-cleanup 调用 | `push ebx; call f(cdecl,1); pop ecx; pop ebx; ret` | call 的 k=0；`pop ecx` 使 d 1→0；pop ebx 匹配候选（若 ebx 被写过）；`pop ecx` 不在 save-reg 上 |
| callee ABI 不可靠 | `call 0x40C310`（ret_imm=12 但只见 2 个实参） | 不能把 `call_arg_estimate`/typed 乱数当 call effect；用 target.abi 的 cleanup/ret_imm 或 unknown；若因额外 pending 导致 d 不匹配就 reject，不会误标 |

**“零误杀”口径的边界**：以上规则不改变任何已有 `emitted_auto` 函数的输出（只在原本
`emitted_local_manual` 状态上减少 push/pop）；每个标 structural 的点必须同时满足
“不丢实参（token 不被 call 吃） + 不丢恢复值（pop 后 dead） + 不炸栈（路径平衡）”。
不能确定的 call/ESP/内存写一律拒绝。唯一带假设的是 §3.5 的 unknown-call 规则，已单列。

---

## 4. 合成守卫（建议加在 `apps/age-engine/tests/body_emit_guard.cpp` 的 `guard_save_pairs()` 附近；并可加新的 `guard_save_push_recovery()`）

现有 `guard_save_pairs()`（`:1216`）已经覆盖 `push ebx; nop; pop ebx; ret` 与
`push ebx; pop ecx; pop ebx; ret`。新增：

### 正例（必须无 MANUAL、push 不产生 pending，且结构 pop 不再 pop_without_push）

1. **延迟保存（StandardEbp）**
   字节形状：`push ebp; mov ebp,esp; mov esi,ecx; push ebx; mov ebx,eax; ...; pop ebx;
   pop esi; leave; ret`（配合 `BodyFrameKind::StandardEbp` + `make_abi` ecx）。
   - 期望：`push ebx`/`pop ebx`、`push esi`/`pop esi` 均配对；`ebx` 不再进 pending；
     `push ebx` 之后 `push` 作为 call 参数时 `call_args_unconsumed`/`push_surplus` 消失。
2. **分支内保存 + 多个 ret**
   `push edi; test ...; je L1; ... ret; L1: push esi; mov esi,ecx; push ...; call ...; jmp L2;
   L2: pop esi; pop edi; ret`。
   - 期望 `push esi`/`pop esi` 结构；早退路径的 `pop edi` 与入口 push edi 配对。
3. **Frameless `mov edi,edi; push edi; ...`**
   `mov edi,edi; push edi; test edi,edi; je early; ... push esi; mov esi,ecx; push imm;
   push edi; call <GetProcAddress-like typed>; ...; pop esi; pop edi; ret; early: pop edi; ret`
   - 期望：`push esi` 结构；call pending 由 N+1 变 N；call 变 live（若目标 import 合同可用）；
     早退只要求 pop edi。
4. **save + 同寄存器实参**（`sub_4FA798` 形状）
   `push esi; mov esi,ecx; push esi; call f(cdecl,1); pop ecx; pop esi; ret`
   - 期望：第一个 push save，第二个仍为 pending 并进 call 参数；`pop ecx` 是 caller cleanup，
     不得被当 save pop；`call` 后 pending 正确。
5. **caller-cleanup `add esp`**（`_memset` 形状）
   `push ebx; ...; push arg0; push arg1; push arg2; call _memset(Caller,3); add esp,0xc;
   ...; pop ebx; ret`
   - 期望：`push ebx` 结构；`add esp,0xc` 抵消三个 arg；`pop ebx` 结构。
6. **caller-cleanup `pop ecx`**
   `push ebx; push arg; call f(Caller,1); pop ecx; pop ebx; ret`
   - 期望：pair 成立；`pop ecx` 不是 save pop。
7. **多个保存寄存器 + 分支（`sub_43E550` 形状）**
   同时 `push ebx/push esi/push edi`，两个出口的 pop 顺序不同；期望都配成 save pop。
8. **尾跳出口**
   `push ebx; ...; pop ebx; jmp tail`（`tail` 在函数外）→ `push` 结构、无 manual。
9. **unknown call + d>0 且已重写**
   `push esi; mov esi,ecx; push arg; call reg; ...; pop esi; ret`（`reg` 无目标，`d>0`、
   `clobbered`）→ 期望 save 通过（这是保留给 `__mtinit` 的规则）。

### 反例（必须保持原 manual 或明确不是 save）

1. `push ebx; call reg; pop ebx; ret`（candidate 在栈顶、未知 call）→ 不得标 save。
2. `push ebx; call f(cdecl,1); pop ebx; ret`（未写 ebx，纯参数清理）→ 不得标 save。
3. `test ...; jz L; mov esi,eax; L: push esi; ...` → 不得 Entry 候选。
4. `pop ebx; mov eax,ebx; ret` → pop 后读，不能结构 pop。
5. `push ebx; mov [esp], eax; pop ebx; ret` → 候选槽被写，不能标。
6. `push ebx; call f(Callee,3)`（caller 只推 0 个但 callee ret 12）→ 已知 k=3>d=0 →
   不标（这正是现存的 ABI mismatch，不能因为“save”假象把它抹平）。
7. `push ebx; pop ecx; pop ebx; ret` → 既有反例仍不得配对。
8. `push ebx; push ecx; pop ebx; ret` 等栈顺序错配 → 不存在 depth 0 的同寄存器 pop，
   不标。
9. `push ebx; push edi; ...; pop edi; pop ebx; ret`：顺序匹配可接受；若将 pop 顺序颠倒
   `pop ebx; pop edi` → 不标（token LIFO 检验失败）。

建议守卫断言用具体 `has_spot_at(..., Reason::PopWithoutPush)` / `require_no_manual` /
`definition.find("rt::shim_GetProcAddress")`，不要只断言 `status`。变异测试可只选
“把 Entry 数据流 join 改成非路径敏感（会误标实参）”或“unknown call 的 d==0 守卫删除
（会误标 `push ebx; call reg; pop ebx`）”这两条（是否加 mutation 遵 §5.3 门槛；我只给
候选，不擅自加）。

---

## 5. 收益估算

### 5.1 基线

- 报告：F direct **220** `call_args_mismatch` 行 / 210 函数 / 87 目标；indirect F 型
  **77** 行（§3 的 pending>slots 含 save push）。当前复算：223 / 210，78 / 75
  （快照漂移 ±3/+1）。
- 当前 F 函数集合 280 个（并集）。
- 当前 F 函数内 `pop_without_push`：**669 行/279 函数**；其中按 pop 目标分：
  `esi 272, edi 195, ebx 108` = **575 行** 是 save-reg 的候选恢复 pop；
  `ecx 94` 是 caller-cleanup / 其它 pop，不应算作本修复必清。

### 5.2 直接消减

| 指标 | 报告口径 | 当前复算 | 说明 |
|---|---:|---:|---|
| `call_args_mismatch` | **−220** | −223 | F 主行；D/B/E 里的 save 因子（报告 §2.7：带 save push 的行共 290，F 220、D 61、B 8、E 1）另行也会改善，但不计入“F 主因” |
| `indirect_target_args_mismatch` | **−77** | −78 | 报告 §3 “pending>slots 含保存 push”；0x4F0D0F 是其中之一 |
| `pop_without_push` | 至少 −575 / 最多 −669（当前） | 同 | 575 是 3 个 save reg 的直接 pop；94 个 pop ecx 可能因 pending 变化连带消失，但不能当保证（见下） |

报告 §5.1 还给出口径为 “F 主行 + 归因伴生行 = 1,120 行”的 direct-F 总量估算；
主行 220 之外约 900 行主要来自 `call_args_unconsumed` 与 `push_surplus`（同一
manual call 被解决后，它的参数 push 行也一起消失）。当前快照下这些伴生行的精确
可清量必须由重生成复核，不能把当前 F 函数里的全部 5,609 行都算给 F（那里面混着
D/B/E 等独立 blocker）。

### 5.3 `emitted_auto`

报告 §5.1 的代理统计：**strict 1 / upper 45**（我按同判据复算，二者精确复现）。
但这两个数不能直接当承诺：

- 45 个 upper 中，**23 个函数的 `pop_without_push` 还包含 `pop ecx` 等 caller-cleanup**
  （例如 `sub_4FA798` 的 0x4FA7B2）。save push/pop 修好后，调用变 live 仍会
  `pending_.clear()`（`emit_direct_call`: `LiveTyped` 结尾），后面 `pop ecx` 仍会
  `pop_without_push` → 它们**不会**因本修复变 auto。只有 `pop_without_push` 目标寄存器
  全在 {ebx,esi,edi,ebp} 的 **22 个** upper 函数才可能；其中 `sub_4539B0` 是
  no-ret/no-pop fail-closed（除非单独做 noreturn 规则）→ **现实安全上限约 +21**
  （若允许 noreturn 路径 +22）。
- 报告 strict 唯一的 `sub_4539B0` 正是无正常出口，对“restore 配对”规则不可证；
  第一版若 fail-closed 就 **strict +0**，应如实写，不要报 +1 作为已实现。
- 要逼近报告 upper 45，必须另修 **caller-cleanup `pop ecx` 的结构化识别**（调用变 live
  后仍得清掉，例如把 `call f(Caller); pop ecx` 的 `pop ecx` 在知道调用实际消费后当结构
  cleanup）——那是独立于本 F 的另一项改动，不能混在一起承诺。

**建议录入估算表**（可标注“按报告上限，实现后回填”）：
`call_args_mismatch −220（current −223）`、
`indirect_target_args_mismatch −77（−78）`、
`pop_without_push −575（上限 −669）`、
`emitted_auto +1 strict / +45 upper`（另注：现实 save-only 期望约 +21）。

### 5.4 私有验证（建议实现后复核）

- 重生成到**非跟踪目录**（不要在当前树改写 generated/ 若它被 tracking；本仓 generated 现在是
  untracked，但仍建议用临时输出目录），用
  `manual.tsv` 的 `(func_ea,site_ea,reason)` 对齐：
  - F 的 `call_args_mismatch` 行数应为 0；`indirect_target_args_mismatch` 中 F 行 0；
  - F 函数 `pop_without_push` 应覆盖 575 个 save-reg pop；
  - 对所有新标 structural 的 push/pop，检查未新增任何 `call_arg_missing`（避免把实参吃掉）
    或 `pop_without_push` 从别处转移；
  - diff `emitted_auto` 函数集合：只有“原 local manual → auto”增加，不允许出现
    `emitted_auto → manual`。
- 代表函数断言：`__mtinit` 生成块中应看到
  `std::uint32_t p0 = 0x005303ecu;`、`std::uint32_t p1 = edi;`（编号可能因其它 structural
  变化微调，但语义为 `rt::shim_GetProcAddress(p1,p0)`）；`manual.tsv` 不再有
  `0x004F0D0F ... indirect_target_args_mismatch`；仍然保留 `0x004F0E04/0x004F0E33`
  的 mismatch 和 `0x004F0E06/0x004F0E35` 的 ambiguous（它们不是 F）。
- 快照规模会变：不要写死函数总数；报告 §1.3 的数字只作对照。

---

## 6. `__mtinit` 逐条确认（要写进验收）

反汇编（来自 `scout-push-ecx-insns.pkl`，EA 顺序）：

```
0x4F0CE5 mov  edi,edi
0x4F0CE7 push edi                 ; 已是 save（当前已配，pop edi 0x4F0D00）
0x4F0CE8 push 0x5303b0
0x4F0CED call [0x51d228]          ; GetModuleHandleW (1 slot)
0x4F0CF3 mov  edi,eax
0x4F0CF5 test edi,edi
0x4F0CF7 jne  0x4F0D02
0x4F0CF9 call 0x4F09C4
0x4F0CFE xor  eax,eax
0x4F0D00 pop  edi                 ; 早退出口
0x4F0D01 ret
0x4F0D02 push esi                 ; ★ F 候选（esi 入口后未写）
0x4F0D03 mov  esi,[0x51d2c8]
0x4F0D09 push 0x5303ec
0x4F0D0E push edi
0x4F0D0F call esi                 ; GetProcAddress: 2 slots, 当前 pending=3 -> mismatch
...
0x4F0E5D pop  esi                 ; 主 epilogue
0x4F0E5E pop  edi
0x4F0E5F ret
```

- `push esi @0x4F0D02` 的 `Entry(esi)`：入口到 0x4F0D02 只有 `mov edi,edi`、
  `push edi`、`push 0x5303b0`、`call GetModuleHandleW`、`mov edi,eax`、`test`、`jne`，
  没有任何写 esi；分支的早退路径不经过它，但它是分支目标（`0x4F0D02`），
  一旦到达则所有继续路径都受它支配，主出口 `0x4F0E5D` 的 `pop esi` 可配。
- 当前 `mark_save_pairs` 把它漏掉的两个机制：
  1. 该 Frameless 函数不走 prologue；
  2. `save_search` 从 pop esi 倒走，在 `call 0x4F4406`（__calloc_crt，Caller，2 个参数）
     后面遇到两个 `pop ecx`，同时在 call 处又加 2 个“参数”，深度多 2；
     不识别 `add esp`；`call eax` 等 indirect cleanup 不清；因此到不了 0。
- 按 §3 规则：`push esi` 是 Layer-1 候选；per-candidate token 检查会遇到 `call esi`
  (GetProcAddress stdcall 2 → d 回到 0)、`call edi` (DecodePointer 1；其后的 `call eax`
  是 unknown，在 `d>0` 且 `clobbered` 时把 d 归 0，保护 Save(esi))；到
  `pop esi @0x4F0E5D` 时 `d==0,toks==[]` → `phase=Restored`；`pop edi` 由入口 save 配；
  `ret` 为 Restored。`push esi` 通过。
- **出码确认**：`push esi` 结构后，`L_004F0D02` 的 pending 只剩
  `0x4F0D09` 的 `push 0x5303ec`（p0）与 `0x4F0D0E` 的 `push edi`（p1）：
  ```cpp
  std::uint32_t p0 = 0x005303ecu;
  std::uint32_t p1 = edi;
  eax = rt::shim_GetProcAddress(p1, p0);
  ```
  （即 `rt::shim_GetProcAddress(module=edi, procName=0x5303ec)`）。这和当前
  `0x4F0D1C` 之后的自动调用 `rt::shim_GetProcAddress(p2,p1)` 的调参顺序一致：
  栈上先 push 的 `0x5303ec` 是 procName（第二参数），后 push 的 `edi` 是 hModule（第一参数）。
- **不要**期望整函数变 `emitted_auto`：`0x4F0E04`（2 vs 1）与 `0x4F0E33`（3 vs 1）的
  mismatch 其中 `push edi @0x4F0E04` 之前 esi 已写（`push esi` 在那里是实参）不属于 F；
  `0x4F0E06` 与 `0x4F0E35` 是 `indirect_target_ambiguous`（继承 eax/ecx）。修 F 后
  `__mtinit` 预计仍 `emitted_local_manual`，但 manual 行会减少（约去掉
  `0x4F0D02 push`、`0x4F0D09/0x4F0D0E push` 的 consumed、`0x4F0D0F call`、
  `0x4F0E5D/0x4F0E5E pop` 等 F 相关行；具体行数随 `pop ecx` 是否连带变 live 而定）。

---

## 7. 落点与实施顺序（只给方向，不改代码）

1. **不重写现有 prologue 扫描**；保留它对 StandardEbp/EhEbp 的已有识别与 `prologue_saved`
   传递。避免影响已通过的 guard（`guard_save_pairs`、`guard_save_push`、
   `guard_eh_epilogue_pop_ecx` 等）。
2. 在 `Lowerer` 增加：
   - `bool entry_value_gpr_state(...)`：per-block Entry/Other 数据流（可按需只算
     ebx/esi/edi）；
   - `void recover_save_pairs_by_token()`：§3.2 的 per-candidate forward 验证 + fixed point；
   - `u16 callee_stack_effect(std::size_t call_index, bool* known)`：§3.4 的
     cleanup/ret_imm/import-contract 查询（不要用 `call_arg_estimate` 的 max(typed,
     heuristic)）。
   - 调用点：`structural_analysis()` 末尾，现有 `mark_save_pairs()` 之后。
3. 选择是否把 `analyze_indirect_targets()` 提前，以给 `callee_stack_effect` 解析间接目标；
   第一版可以只对直接 call 使用 ABI、间接 call 走 §3.5。**不要**为了拿 ABI 把
   `analyze_indirect_calls()` 里的 pending 判定提前——它依赖当前 structural 状态。
4. 新 pass 只处理 `!states_[i].structural` 的 push/pop；对已 structural 的 save push/pop
   保持原样，不重复改。不要给 `push ebp` 走新路径。
5. 守卫：添加到 `tests/body_emit_guard.cpp` 的 `guard_save_pairs` 或新
   `guard_save_push_recovery()`（调用点与现有 guard 同步注册，避免只加不跑）。
   如果验收依赖 `__mtinit` 的 `rt::shim_GetProcAddress`，应加一个包含该 shape 的合成断言
   （不需要把 `0x4F0CE5` 作为特例写进生产代码——禁止按 EA 特判）。
6. 只读验证步骤（实现时）：生成到临时目录 + 对比 `manual.tsv` / `incompatible.tsv` /
   `manifest.tsv`；只用具名针对的 ctest 验证，不跑全量（AGENTS §18）。

---

## 8. 残余 / 待决

- **`pop ecx` caller-cleanup**：F 修复使 call 变 live 后，`emit_direct_call` 的
  `pending_.clear()` 会让紧随其后的 `pop ecx` 仍然 `pop_without_push`。这是 23/45 upper
  flip 不能实现的原因；若要拿满 45，需另做“caller cleanup pop”的结构化规则，建议单独评测，
  不混进本 F 设计。
- **未知 callee ABI**：`sub_4AAA50` 等函数里 `call 0x40C310` 的 `ret_imm=12`/声明 3 槽与
  实际 2 push 不一致；token 规则只按真实 cleanup 算，不把 mismatch 抹掉。这类函数的
  `callee_abi_unsupported` / `call_arg_missing` 会继续 manual。
- **noreturn**：`sub_4539B0` 无 `ret`/尾跳，只有 `call ...noreturn`；不引入 `no_ret`
  证据就只能放弃（strict 1 不实现）。如果引入，则要确认 `BodyAbiFacts::no_ret` 的
  可用性与“异常从调用返回”的语义，不要按函数名硬编码。
- **循环/多入口**：新 pass 的 visited/budget 对循环要 fail-closed（状态不一致就 reject）；
  `CFG` 中 unreachable 块不计入“所有出口”。
- 本文所有反汇编口径来自
  `.tmp/age-codegen/scout-push-ecx-insns.pkl`（capstone 解码的
  `apps/age-engine/generated/*` 对应函数），地址锚 EA；没有改任何跟踪文件，也没有跑构建。
  复现：把 `manual.tsv` 中 F 主行按 `pending_push=` 内含
  `push∈{ebx,esi,edi,ebp} 且入口到 push 前未写` 的条件筛出，并用该 pkl 的指令跑
  §3 的 token 检查；当前只读原型对 `__mtinit`、`sub_4FA798`、`sub_43E550`、`sub_4AAA50`、
  `sub_50979F`、`sub_50B313` 六个样本的全部对应 save push 均通过（原型未作为实现，
  全套数字仍需实现后重新生成确认）。
