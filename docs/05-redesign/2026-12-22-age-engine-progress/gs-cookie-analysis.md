# GS cookie（MSVC `/GS`）只读取证报告

> 角色：只读取证（普查者）。**未修改任何仓库跟踪文件，未跑 `cmake --build`，未触碰 `apps/age-engine/out/`。**
> 本报告只写 `.tmp/age-codegen/gs-cookie-analysis.md`；辅助脚本/读数写在 `.tmp/age-codegen/gs-cookie-census.py` / `gs-cookie-census.txt` / `gs-cookie-snapshot.sha256`（均 gitignore 区）。

## 0. 快照与口径

- 生成物时间：**2026-12-22 18:18:09**（`apps/age-engine/generated/`）。
- 生成物 sha256（本报告所有"当前"数字都锚这份快照）：
  - `manifest.tsv` = `326fb71416082c8b1d53a4ac6b3cdc9fbdc8827f97566c3017a3aee6f89610b8`
  - `manual.tsv` = `b0900c5540edff83f0149add74b170df5e2dd2f34587fca149abc9db78428e9e`
  - `incompatible.tsv` = `e380add4686ddaa07c770a4f6f1f148a5cf7fef6ce03d764952ab7c22df6968d`
- 代码基线：取证时 `HEAD = 40b713bc`（atomic_op/xchg），工作树另有未提交的 `lower.cpp` / `body_emit_guard.cpp` 改动（18:16/18:17，字符串指令相关），生成物 18:18 由 18:17 的 `out/bin/age_engine_body_emit_gen` 产出；取证结束时该改动已提交为 `f25ae756`（18:27，`lower DF=0 movs/stos string_op`），生成物哈希未变。**工作区在取证期间被其他 agent 继续推进**，以下数字只对上述 sha256 快照成立。
- 当前总量：5,550 组 = `emitted_auto` **3,001** / `emitted_local_manual` **2,274** / `manual_function` **275**；`manual.tsv` **31,507** 行；`incompatible.tsv` **4,323** 行。
- 反事实对照用的"修复前"快照：`.tmp/age-codegen/s2a-out-a/`（2026-12-21 20:57；`emitted_auto` 1,158 / `emitted_local_manual` 4,057 / `manual_function` 335；`manual.tsv` 71,555 行；`incompatible.tsv` 7,728 行）。该快照早于 `75306c6c`（修 `manual_043`）与 `832bc096`（pop S2 的 GS cookie epilogue interlude）。

---

## 1. 精确统计（问题 1）

### 1.1 当前生成物（18:18 快照）

按 **`func_ea`**（即"这两个函数自身产生的行"）统计：

| 函数 | manual `call_args_mismatch` | manual `callee_abi_unsupported` | manual `call_args_unconsumed` | manual `pop_without_push` | incompatible `call_args_mismatch` | incompatible `callee_abi_unsupported` | incompatible `call_args_unconsumed` | incompatible `pop_without_push` | 涉及函数数 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `sub_4E73EB` (`0x004E73EB`) | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `___report_gsfailure` (`0x004F0F4F`) | 4 | 0 | 4 | 3 | 4 | 0 | 0 | 0 | 1 |

补充（同一快照）：

- `sub_4E73EB`：`manual.tsv` 共 **1** 行，`reason=frame_modified`（whole_function，`detail=stack-base register write at 0x004F0F52`）；`incompatible.tsv` 共 **0** 行。manifest：`status=manual_function`、`decoded_insns=61`、`lowered_insns=0`、`abi_source=manual`、`ecx=yes`、`edx=no`、`stack_offsets=-`、`cleanup=Caller`、`ret_imm=0`、`static_insns=4`。
- `___report_gsfailure`：`manual.tsv` 共 **24** 行（`form_unsupported=6`、`call_args_unconsumed=4`、`call_args_mismatch=4`、`pop_without_push=3`、`push_surplus=3`、`frame_slot_unknown=2`、`op_unsupported=1`、`call_arg_missing=1`）；`incompatible.tsv` 共 **4** 行（全是 `call_args_mismatch`，目标分别是 `sub_506A07`×2、`j_GetCurrentProcess`、`j_TerminateProcess`）。manifest：`status=emitted_local_manual`、`primary_reason=form_unsupported`、`decoded_insns=57`、`lowered_insns=37`。
- **当前没有任何 `incompatible.tsv` 行以这两个函数为 `target_ea`**（即没有调用点因为"调用它们"而被拦下）。
- 当前 `sub_4E73EB` 的调用点：`.lst` 里 `call sub_4E73EB` 共 **1,144** 处；生成 C++ 里 `guest_fn_004E73EB(ecx)` 共 **1,053** 处（不含它自己的定义行）；含 GS 调用的函数按 `.lst` 映射 **720** 个（`emitted_auto` 33 / `emitted_local_manual` 597 / `manual_function` 90），按生成 C++ 计 **730** 个（33 auto / 697 local）。

> 注意：`sub_4E73EB` 的 group 的 `decoded_insns=61 = 4 + 57`，且 `detail` 指向 `0x004F0F52`（正在 `___report_gsfailure` 体内）——看起来它把 failure handler 的 57 条也解进来了。所以它自身是 `manual_function` 的原因是 `frame_modified`（在 failure handler 里），**不是** cookie 检查本身。

### 1.2 修复前快照（s2a-out-a，12-21 20:57）——"965" 的出处

| 函数 | manual `call_args_mismatch` | manual `call_args_unconsumed` | manual `pop_without_push` | incompatible `call_args_mismatch` | 涉及函数数 |
|---|---:|---:|---:|---:|---:|
| `sub_4E73EB` 自身 | 0 | 0 | 0 | 0 | 0 |
| `___report_gsfailure` 自身 | 4 | 6 | 3 | 4 | 1 |
| **以 `sub_4E73EB` 为 callee 的调用点** | **965** | 0 | 0 | **965** | **670** |

- 965 条 `call_args_mismatch` 的 detail：**964** 条 `pending stack args 0 != declared slots 1`，**1** 条 `pending stack args 2 != declared slots 1`（`SEH_505240` @ `0x004F12C4`）。
- 这 965 个调用点在 `manual.tsv` 里同时还有 **964** 条 `call_arg_missing`（`missing stack argument at offset 0`），即 **965 + 964 = 1,929 条 manual 行**。
- 修复前 `___report_gsfailure` 自身：`manual.tsv` 29 行（`form_unsupported=6`、`call_args_unconsumed=6`、`push_surplus=4`、`call_args_mismatch=4`、`pop_without_push=3`、`frame_slot_unknown=2`、`indirect_call=2`、`op_unsupported=1`、`arg_address_taken=1`）；`incompatible.tsv` 4 行。
- 修复前含 GS 调用的函数 720 个；这些函数里 `pop_without_push` 共 **1,157** 行（其中紧邻 GS call 的 95 行）。

### 1.3 结论（问题 1）

- **当前**：`sub_4E73EB` 与 `___report_gsfailure` 在四个 reason 上**都不再产生任何行**（`sub_4E73EB` 只剩 1 条自身 `frame_modified`；`___report_gsfailure` 的 24+4 行是它自己 failure-handler 体内的普通 manual，不是 GS cookie 三连）。
- **965 条 `call_args_mismatch` 是历史状态**：`manual_043` 当时把 `sub_4E73EB` 的 ABI 记成 `ecx=1, edx=1, stack_offsets=0`（1 个栈槽），而它实际是 `ecx` 入参、0 栈参的 `__fastcall`/`__thiscall` 形状。`75306c6c` 把 `manual_043` 改成 `ecx=1, edx=0, stack_offsets=-` 后，965 条 `incompatible` + 1,929 条 `manual` 全部消失（见 §3）。

---

## 2. GS cookie 的完整指令模式（问题 2）

### 2.1 辅助函数本体（`.lst` 锚）

`sub_4E73EB`（`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:381832-381843`）：

```asm
.text:004E73EB sub_4E73EB proc near
.text:004E73EB cmp     ecx, ds:dword_559A68
.text:004E73F1 jnz     short loc_4E73F5
.text:004E73F3 rep retn
.text:004E73F5 loc_4E73F5:
.text:004E73F5 jmp     ___report_gsfailure
.text:004E73F5 sub_4E73EB endp
```

- 形状：`cmp ecx, [cookie_global]` → 相等 `rep retn`，不等 `jmp ___report_gsfailure`。
- **入参只有 `ecx`，0 个栈参，`ret` 无立即数**（`__fastcall`/`__thiscall` 形状）。`dword_559A68` 就是 `___security_cookie` 全局（`___security_init_cookie` 在 `0x0050454C` 写它：`rt::wr32(0x00559a68u, esi)`）。
- `___report_gsfailure`（`0x004F0F4F`，collapsed，106 字节）只被 `sub_4E73EB` 的 `jmp` 引用一次（`.lst` 里除定义外只有这一处 `report_gsfailure` 引用）；没有别的调用点。

### 2.2 Prologue 侧

形状（`.lst` 实证，例如 `sub_401100` @ `0x0040111B`）：

```asm
mov     eax, ds:dword_559A68
xor     eax, ebp
mov     [ebp+var_10], eax      ; 或 push eax
```

- `.lst` 里 `mov reg, ds:dword_559A68` 共 **953** 处；其中满足 `mov r32,[abs]; xor r32,ebp; mov [ebp+neg],r32` 或 `push r32` 的 **952** 个三连，分布在 **952 个不同函数**（每个函数 1 个）。
- 末条指令两种形态：**363** 个 `mov [ebp+neg], reg`（`StandardEbp` 246 + `EhEbp` 117），**589** 个 `push reg`（`StandardEbp` 2 + `EhEbp` 587）。
- 位置都在函数前 20 条指令内（0–9 位 723 个，10–19 位 229 个）。
- 当前生成器对 prologue 三连的识别**只在 `EhEbp` 分支**做（`lower.cpp` 的 `structural_analysis()`，`abs_read` 三连 → `candidate` → `mark`，**structural 跳过**）；`StandardEbp` 分支的 prologue 循环只认 `sub/add esp` 和 `push ebx/esi/edi`，遇到 GS 三连就 `break`，所以 **`StandardEbp` 的 GS 三连目前是正常 lowering（不 structural）**，且它后面的 `push ebx/esi/edi` 不会被记入 `prologue_saved`。

### 2.3 Epilogue 侧

形状（例如 `sub_4041C0` @ `0x00404246`）：

```asm
mov     ecx, [ebp+var_4]
xor     ecx, ebp
call    sub_4E73EB
```

- `.lst` 里 `call sub_4E73EB` 共 **1,144** 处：
  - **342** 处是**紧邻三连**（`mov r32,[ebp+neg]; xor r32,ebp; call`，r32 相同）；
  - **187** 处是"三连被 pop/eax 写打断"（`mov`/`xor` 之间夹 `pop ebx/esi/edi`、`xor eax,eax`、`mov eax,1` 等）；
  - **615** 处是"更宽的打断"（夹 `mov [edx],esi`、`add esp,30h`、`or eax,-1`、`mov eax,esi` 等 epilogue 指令）。
- 当前 `is_gs_cookie_check()`（`lower.cpp:584` 起）**只认 342 处紧邻三连**，且**不校验 call 目标**（只要求 `Op::Call + Direct + branch_target`）；本二进制里 342 处紧邻三连的目标恰好全是 `sub_4E73EB`（无其它目标），所以当前没有误识别，但形状本身没有"目标必须是已核验 helper"的约束。
- 紧邻三连在 epilogue 反向 walk 里被当作 **interlude**（`is_epilogue_interlude` 之外单独识别），**照常 lowering**（`guest_fn_004E73EB(ecx)` 仍在生成代码里），不是 structural。
- 被 pop/eax 写打断的 187 处**不被识别**：反向 walk 在 `call` 处 `break`，于是 `call` 前面的 `pop` 落成 `pop_without_push`。当前 **101** 条 `pop_without_push` 正好是"紧挨在 GS call 前一条"的 pop（全部在 `StandardEbp` 函数里）。

### 2.4 ABI 事实（`manual_043`）

- 修复前：`GROUP manual_043 1 1 0 Caller 0 true` + `REGS manual_043 ebx,esi,edi` → `ecx=1, edx=1, stack_offsets=0`（**1 个栈槽**）。
- 修复后（`75306c6c`）：`GROUP manual_043 1 0 - Caller 0 true`（`REGS` 行删除）→ `ecx=1, edx=0, stack_offsets=-`（**0 栈槽**）。
- 与 `.lst` 的 `cmp ecx, [cookie]; rep retn; jmp report_gsfailure` 一致：`sub_4E73EB` 只读 `ecx`，不读栈参。
- 当前 manifest：`sub_4E73EB` 的 `ecx=yes, edx=no, stack_offsets=-, cleanup=Caller, ret_imm=0`。

### 2.5 当前识别逻辑的两个"不一致"（风险点）

1. **`StandardEbp` 的 prologue GS 三连不识别**：prologue 循环在 `mov eax, ds:dword_559A68` 处 `break`，`saved_regs` 为空 → epilogue 反向 walk 里 `pop ebx/esi/edi` 因 `prologue_saved.count(reg)==0` 不被认成 structural → `pop_without_push`。这是 **101 条紧邻 GS call 的 pop** 的直接原因（`StandardEbp` 246 个 GS 函数里 167 个 local_manual）。
2. **`EhEbp` 的 prologue GS 三连被 structural 跳过，但 epilogue 检查仍 lowering**：`EhEbp` 分支把 `mov r,[abs]; xor r,ebp; mov [ebp+neg],r`（或 `push r`）标成 structural（跳过，**cookie 槽不写**），但 epilogue 的 `mov ecx,[ebp+neg]; xor ecx,ebp; call sub_4E73EB` 仍照常 lowering（读那个**从未写过**的槽）。当前 `sub_4E73EB` 是 `manual_function` stub（`return {};`，不执行 `cmp`），所以**现在不会真的失败**；一旦 helper 被 emit，这 434 个 `EhEbp` 函数（90 个 `mov` 形态 + 344 个 `push` 形态）会读到未初始化槽 → 检查失败 → `report_gsfailure`。这是"structural 只做一半"的语义风险，必须成对处理。

---

## 3. 反事实：structural 忽略 vs 修 ABI（问题 2 后半）

### 3.1 修 ABI（**已经发生**，`75306c6c`）

在修复前快照 `s2a-out-a` 上：

| 指标 | 数值 |
|---|---:|
| 消失的 `incompatible.tsv` 行 | **965**（全是 `call_args_mismatch`，target=`sub_4E73EB`） |
| 消失的 `manual.tsv` 行 | **1,929**（965 `call_args_mismatch` + 964 `call_arg_missing`） |
| 受影响函数 | **670** |
| 直接翻盘为 `emitted_auto` 的函数 | **0**（670 个函数都还有其它 manual 行；没有一个是"只被这 965 条卡住"） |

- 当前快照里这 965 条已经为 0；670 个函数里现在有 **33** 个是 `emitted_auto`（是后续其它修复共同作用的结果）。**若把 `manual_043` 退回 1 栈槽**，这 33 个 auto 函数会因 52 个 GS 调用点（`pending stack args 0 != declared slots 1`）被重新打回 `emitted_local_manual`。
- 结论：**ABI 修复是"消 965 incompatible + 1,929 manual"的那一步，但单独它不翻任何函数**；它现在是 33 个 auto 函数的前置条件。

### 3.2 把 GS cookie 三连标为 structural（当前快照）

**先分清"标 structural"指什么**：

- **只把 epilogue 的紧邻三连标 structural**：当前它已经是 interlude（照常 lowering、不产生 manual 行），标 structural 只会少生成 3 条语句，**manual 行 0 减少、incompatible 0 减少、auto 翻盘 0**。
- **把 prologue 三连也标 structural（`StandardEbp` 补识别）+ 允许 epilogue 三连被 pop/eax 写打断**：这是唯一有收益的"structural"扩展。按当前快照的静态模拟（`gs-cookie-census.py` 的 generous walk：允许 prologue 三连跳过并继续记 `saved_regs`；epilogue 允许 `pop ebx/esi/edi`、`mov/xor eax` 夹在 `mov/xor/call` 之间）：

| 指标 | 数值 |
|---|---:|
| 可消减的 `manual.tsv` 行（全是 `pop_without_push`） | **244** |
| 涉及函数 | **116** |
| 可消减的 `incompatible.tsv` 行 | **0** |
| 直接翻盘为 `emitted_auto` 的函数 | **1**（`sub_4041C0`，3 条 pop） |

- 这 244 条 = **143** 条"generous walk 能到达的 pop"（40 个函数；prologue 三连跳过、`saved_regs` 补齐后，epilogue 反向 walk 越过紧邻三连能到达的 pop）+ **101** 条"紧挨在 GS call 前一条的 pop"（101 个函数，全部 `StandardEbp`；它们位于被 pop/eax 写打断的 GS 三连**内部**，所以 generous walk 直接跳过整个序列时不计入 `reached`，但把整段标 structural 时同样会被跳过）。两者并集 244 条 / 116 个函数（25 个函数两种都有）。
- 当前含 GS 调用的 720 个函数里 `pop_without_push` 共 **523** 条（占全部 2,646 条的 19.8%）；其中只有这 244 条是"GS 三连形状"能解释的，其余 279 条被别的 epilogue 指令（store、`add esp`、`or eax` 等）或 `save_search` 深度膨胀挡住，**不是 GS cookie 三连本身**。
- 若只做"紧邻三连 structural"（不补 prologue、不允许打断）：**0 条**收益（当前已经如此）。
- 修复前快照上做同样的 structural 忽略：近似等价于 ABI 修复的 965 + 1,929 条，**0 个 auto 翻盘**（因为 670 个函数都还有别的 manual 行）。⚠ 近似点：965 个点里有 1 个点 `pending stack args 2`（`SEH_505240` @ `0x004F12C4`），跳过 call 后 pending 不再被清，可能留下 `push_surplus`/`call_args_unconsumed`；其余 964 个点 pending=0，无此问题。

### 3.3 一句话结论

- **965 条 `call_args_mismatch` 的根因是 `manual_043` 多报 1 个栈槽，不是"GS cookie 三连需要 structural"**；修 ABI 已经把它消掉（965 incompatible + 1,929 manual，670 函数，0 翻盘）。
- **当前**再谈"把 GS cookie 三连标 structural"：紧邻三连已经是 interlude，标 structural 收益为 0；真正还有收益的是"`StandardEbp` prologue 三连补识别 + epilogue 允许 pop/eax 写打断"，静态上限 **244 条 pop_without_push / 116 函数 / 1 个 auto 翻盘**。
- **不要**把 `___report_gsfailure` 的 24+4 行算进 GS cookie 收益：那是 failure handler 自己的普通 manual（`form_unsupported` / `call_args_*` / `pop_without_push`），与三连无关。

---

## 4. 最小安全识别方案（问题 3）

### 4.1 先核验 helper（不写死 EA）

不要按 `0x004E73EB` / `0x00559A68` 写死。按**形状**核验：

1. 候选 helper 的函数体（`.lst` 或 decode 后）满足：
   - `cmp ecx, [abs32]`（`abs32` 是某个全局；`ecx` 是唯一入参寄存器）；
   - 相等分支 `ret`（`rep retn` 或 `ret`），不等分支 `jmp <failure>`；
   - 无栈参读取、`ret` 无立即数。
2. 从 `cmp` 的操作数取出 `cookie_global`（本二进制是 `0x00559A68`），**不要**把地址写死。
3. 可选：要求 `<failure>` 的函数体是 `___report_gsfailure` 形状（`pushfd` / `pop` / `call GetCurrentProcess` / `call TerminateProcess` 等），或至少是"只被该 helper 的 jmp 引用"的 collapsed 函数。
4. 只有通过上述核验的 helper，才允许它的调用点参与 GS cookie 识别。

### 4.2 Prologue 识别（最小形状）

在**已识别 EBP frame**（`StandardEbp` / `EhEbp`）的 prologue 窗口内（例如前 20 条指令、遇到分支即停）：

```
mov r32, [cookie_global]      ; r32 ∈ {eax,ecx,edx,ebx,esi,edi}，32 位，无 index，无段覆盖
xor r32, ebp                  ; 同一 r32
mov [ebp+neg], r32            ; 或 push r32；disp < 0，base=ebp，无 index
```

边界条件（全部满足才认，否则 fail-closed 保持 manual）：

- `mov` 的源是**无 base/index 的绝对内存**，地址 == 已核验的 `cookie_global`；
- 三条指令同一 `r32`、32 位、`flow == None`、无 `lock`/`rep`/段覆盖；
- 末条 `mov` 的 `[ebp+disp]` 必须 `disp < 0`、`base=ebp`、无 index；或 `push r32`；
- 只在 prologue（`push ebp; mov ebp,esp` 之后、第一个分支/非 prologue 指令之前）；
- **必须与 epilogue 成对**：如果 prologue 三连标 structural（跳过写槽），epilogue 的检查也必须标 structural（跳过读槽+call），或者 helper 必须是 no-op stub。**当前 `EhEbp` 只做了 prologue 一半，是反例**（434 个函数）。

### 4.3 Epilogue 识别（最小形状）

在 `Ret` 结尾的 epilogue 尾部、同一基本块内、有界窗口（例如 ≤32 条指令）：

```
mov r32, [ebp+neg]            ; r32 == helper 的入参寄存器（本二进制是 ecx）
xor r32, ebp
call direct <verified_helper>
```

允许在三条之间夹：

- `pop ebx/esi/edi`（callee-saved 恢复；pop 目标必须在 prologue 保存集里，或 `ebp`）；
- `mov eax, imm` / `xor eax, eax`（返回值写，当前 `is_epilogue_interlude` 已允许）；
- `nop` / 自 mov / 自 lea。

必须拒绝（fail-closed，立即停）：

- 任何**其它**对 `r32` 的读/写（`r32` 是 cookie 寄存器；本二进制是 `ecx`）；
- 任何分支、`push`、`add/sub esp`、写 `esp`/`ebp`、其它 `call`；
- 跨基本块、超过窗口、`Ret` 不是当前 tail（tail jmp 不认）；
- call 目标不是已核验 helper（**当前 `is_gs_cookie_check` 没有这条**，应补）。

### 4.4 风险与边界

| 风险 | 说明 | 缓解 |
|---|---|---|
| 误识别非 cookie 三连 | 任意 `mov r,[ebp-x]; xor r,ebp; call foo` 形状都可能被当 cookie | 必须核验 helper 体（`cmp ecx,[cookie]; jnz; ret; jmp failure`）与 `cookie_global`；当前 342 个紧邻三连恰好全指向 `sub_4E73EB`，但代码没校验目标 |
| prologue/epilogue 不一致 | 只跳 prologue 写槽、epilogue 仍读 → 读未初始化槽 → 检查失败 | 成对处理；当前 `EhEbp` 434 个函数就是反例（helper 是 stub 才没炸） |
| 跳过检查的语义 | 跳过 `cmp` 等于不校验 cookie | 模拟器里 cookie 由 `___security_init_cookie` 初始化且不会被破坏，跳过等价；但若 helper 被 emit 且 prologue 被跳，就会失败 |
| 打断的 pop 被误标 | 把 `pop` 当 interlude 跳过，若 pop 的寄存器被检查读用 | 检查只用 `ecx`；要求 pop 目标 ∈ prologue_saved∪{ebp}，且 `interlude_live` 不含该寄存器 |
| pending 栈状态 | `call` 会清 pending；标 structural 后不清 | 当前 GS 调用点 pending=0；若未来有 pending，需显式清或拒绝 |
| 窗口/分支 | 无界 walk 可能跨块误吞 | 同基本块 + 32 条上限 + 分支/写 esp 即停 |

### 4.5 建议顺序

1. **先确认 ABI**（已完成：`manual_043` = `ecx=1, edx=0, stack_offsets=-`；`sub_4E73EB` 的 `cmp ecx,[cookie]` 形状与之一致）。
2. **再补 `StandardEbp` prologue 三连识别**（跳过并继续记 `saved_regs`）——这是 101 条紧邻 pop 的直接原因。
3. **再放宽 epilogue 三连**：允许 `pop ebx/esi/edi` 与 `mov/xor eax` 夹在 `mov/xor/call` 之间（同一基本块、有界窗口、目标必须是已核验 helper）。
4. **同时修 `EhEbp` 的"prologue structural / epilogue lowered"不一致**：要么两边都 structural（推荐，若 helper 是 no-op），要么两边都 lowering（保留检查）。
5. 每一步都 fail-closed：形状不满足就保持 manual，不要泛化成"任意 mov/xor/call"。

---

## 5. 复现命令（只读）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

# 本报告的全部数字（当前快照）
python3 .tmp/age-codegen/gs-cookie-census.py

# 两个函数的行数（当前）
python3 - <<'EOF'
import csv,collections
M=list(csv.DictReader(open('apps/age-engine/generated/manual.tsv'),delimiter='\t'))
I=list(csv.DictReader(open('apps/age-engine/generated/incompatible.tsv'),delimiter='\t'))
for ea in ('0x004E73EB','0x004F0F4F'):
    print(ea, collections.Counter(r['reason'] for r in M if r['func_ea']==ea),
          collections.Counter(r['reason'] for r in I if r['func_ea']==ea))
EOF

# 965 的出处（修复前快照）
python3 - <<'EOF'
import csv,collections
I=list(csv.DictReader(open('.tmp/age-codegen/s2a-out-a/incompatible.tsv'),delimiter='\t'))
h=[r for r in I if r['target_ea']=='0x004E73EB']
print(len(h), len({r['func_ea'] for r in h}), collections.Counter(r['detail'] for r in h))
EOF

# ABI 修复的提交
git show 75306c6c -- apps/age-engine/abi/manual-overrides.tsv | sed -n '1,40p'

# helper 本体
sed -n '381832,381845p' corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst

# 当前识别逻辑
grep -n 'is_gs_cookie_check\|is_epilogue_interlude\|GS cookie' apps/age-engine/src/codegen/emit/lower.cpp | head -20
```

---

## 6. 附：本报告用到的快照文件

- `.tmp/age-codegen/gs-cookie-census.py` — 普查脚本（只读；读 `generated/`、`abi/`、`corpus/disasm/`）。
- `.tmp/age-codegen/gs-cookie-census.txt` — 脚本输出（本报告 §1–§3 的原始读数）。
- `.tmp/age-codegen/gs-cookie-snapshot.sha256` — 本报告锚定的生成物哈希。
- `.tmp/age-codegen/s2a-out-a/` — 修复前对照快照（965 条 `call_args_mismatch` 的出处）。
