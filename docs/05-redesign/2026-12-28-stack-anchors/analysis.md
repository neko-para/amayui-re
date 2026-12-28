# sub_4DA000（0x004DA000）manual spot 只读分析

- 工作树：`E:\Projects\amayui-re`（main），HEAD `72ea8fd8`
- 范围：只读分析；未改任何 tracked 文件、未 build、未 commit、未跑写盘测试。
- 锚点说明：结论锚 **EA**（`0x00xxxxxx`）。本文出现的 `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 行号、`lower.cpp` 行号都只作**定位**，不是锚；换一次反汇编/重排会变。
- 数据快照：`manifest.tsv` 5550 数据行，`manual.tsv` 582 数据行（2026-12-28 读数）。

---

## 0. 结论速览

1. **用户假设的方向是对的，但机制要更正**：
   - `0x004DA6CE`、其余 6 个 `lea`、4 个 `fld` **全部都是在索引局部数组**（局部大缓冲 `v119`，位于 `ebp-0x7EE4`，长度 `0x7700`，由 `0x004DA040..0x004DA049` 的 `lea eax,[ebp+var_7EE4]; push 7700h; push 0; call _memset` 清零）。**11 个 spot 没有任何一个是在取参数地址**；该函数的参数区是 `[ebp+8]..[ebp+14h]`（`arg_0..arg_C`），而 11 个索引操作数的 disp 全部为负（`-0x7E08` / `-0x7EE4`）。
   - 但"lowerer 没有 `[ebp+index*scale+disp]` 本地数组路径"**不成立**：`Lowerer::plan_memory` / `Lowerer::plan_x87_memory` 里已有 `FrameIndexed`（`rt::frame_indexed_offset` + `frame_buf`）的完整 lowering 路径，而且 `tests/body_emit_guard.cpp` 有 H1–H4 的专门守卫（含 x87 `fld/fstp` 与 indexed LEA、scale=1 的 disp32 形态）。
   - 真正的失败点是**整函数级开关**：`Lowerer::plan_frame_usage()` 的 `clean` 判定被该函数的 **ESP 相对 x87 栈参数写**（5 处 `fstp [esp...]`）置为 `false`，于是 `frame_buffer_mode_` 永远不会被打开；LEA 路径落进 `ArgAddressTaken` 的 **兜底 reason**（"stack-relative address materialized" 只是常量文案，不是"判定它是参数地址"），x87 路径落进 `FrameIndexed`。**两类 reason 是同一根因的不同兜底桶**。
2. **根因一句话**：`sub_4DA000` 被 `plan_frame_usage` 判为 **non-clean**（forbidden ESP-relative memory operands），而 `FrameIndexed` lowering 的每个入口都要求 `frame_buffer_mode_ == true`；该函数还用 `__alloca_probe_16`（`uses_dyn_alloca_16_`），就算把它判成 clean，emitter 目前也会走 `FrameScope` 而不是 `frame_buf`，需要一并处理。
3. **该函数无其它 manifest 级阻塞点**：`manifest.tsv` 该行 `reasons=arg_address_taken=7;frame_indexed=4`，`manual_spots=11`，`decoded_insns=1031/lowered_insns=1020`，`notes=-`，`detail=-`，`extent_complete=true`，`abi_source=auto`，`stack_offsets=0,4,8,12`，`cleanup=Caller`，`ret_imm=0`。`return_kind=unknown` / `return_source=unconfirmed` 不是 blocker（`effective_return_kind()` 把 `Unknown` 当 `U32`，见 `lower.cpp:397`、`:3044`、`:20306` 附近；生成签名为 `std::uint32_t` 返回）。生成体里正好 11 个 `MANUAL @` 点，无其它 abort 点。**修复这 11 个后，下一个阻塞不是 ABI/return，而是 frame_buffer_mode_ 与 `uses_dyn_alloca_16_` 的发射衔接**（见 §4）。
4. **最小修法建议（推荐路线 A，详见 §5）**：
   - 在 `plan_frame_usage` 里**只**把"只写 ESP 栈参数（`esp_relative_pending_write_shape`，32/64-bit x87 `fstp [esp+disp]`）"从 non-clean 条件里豁免（保留 bare-EBP、ESP-base indexed、index=EBP、disp>=0、FS/GS 等 fail-closed 守卫）；
   - 让 `uses_dyn_alloca_16_` + `frame_buffer_mode_` 共用**同一份 guest frame 镜像**（`rt::FrameScope(D)` + `frame_buf = rt::frame_buf_ptr(D)`，单一 `dyn_esp` 声明），使 `frame_indexed_offset` 的 D 与实分配一致；
   - 7 个 LEA 应 lower 成 `rt::addr32(&frame_buf[rt::frame_indexed_offset(D, idx, disp, scale, 0)])`；4 个 `fld` 走现有 x87 `FrameIndexed` 分支的 `rt::frame_rd32(frame_buf, rt::frame_indexed_offset(D, idx, disp, scale, 4))`。
   - 备选路线 B（不改 clean、让非 buffer 的 `FrameScope` 模式也支持 `FrameIndexed`）也能解 sub_4DA000，但会改动现有 `guard_frame_indexed_*` 中"non-clean stays manual"的守卫期望，且要改 ~10 处 emission 分支；评估见 §5.4。
5. **影响面（口径与命令见 §6）**：
   - `arg_address_taken` 全局：20 spot / 11 函数；其中 `lea(r32,m_ebp_idx32)` 16 spot / 7 函数（**全部 16 条抽样的操作数都是负偏移本地数组索引**，不是参数地址）；真·栈地址物化另有 `lea(r32,m_esp32)` 3 spot / 3 函数（`__alloca_probe`、`__alloca_probe_16`、`__alloca_probe_8`）与 `lea(r32,m_ebp32)` 1 spot / 1 函数（`__call_reportfault`）。
   - `frame_indexed` 全局：18 spot / 7 函数；其中 `fld(m_ebp_idx32)` 只有在 `sub_4DA000`（4 spot / 1 函数）。
   - **reason 集合只含 `{arg_address_taken, frame_indexed}` 的函数 = 3 个**：`0x004B06D0`、`0x004DA000`、`0x004E3BE0`。其中 `0x004E3BE0` 的 non-clean 原因是 `call [ebp+var_440]`（不是 ESP/x87），路线 A 不解它；`0x004B06D0` 的 non-clean 来自 `fstp [esp...]`（`__alloca_probe` 静态探测，不是 `alloca_16`），路线 A 很可能直接解掉它（`[待核]` 需重生成确认）。
   - 其余 4 个带 `lea(r32,m_ebp_idx32)` 的函数（`0x00462040`、`0x004634B0`、`0x00466000`、`0x004675A0`）还各有 `flag_prev_no_produce=1`，修好 frame 后仍会留在 manual。

---

## 1. 基本读数与列含义

### 1.1 `manifest.tsv` 完整列含义

表头（`apps/age-engine/generated/manifest.tsv` 第 1 行 + `apps/age-engine/tests/body_emit_gen.cpp:1869-1874` 的 writer）：

| 列 | 含义（按 writer 代码） |
|---|---|
| `ea` / `symbol` / `kind` / `parent` / `owner` | 函数标识与归属（`proc`、`-` 等） |
| `status` | `emitted_auto` / `emitted_local_manual` / `manual_function` / `host_override` |
| `primary_reason` | 整函数 reason（有 `whole_reason` 时）或出现次数最多的 spot reason（并列取字典序最小） |
| `manual_spots` | `result.spots.size()` |
| `reasons` | 各 reason 的计数，`name=count` 以 `;` 连接；没有则 `-` |
| `decoded_insns` / `lowered_insns` | 解码指令数 / 其中 lowered 数（`lowered = decoded - primary_manual`） |
| `extent_complete` | 函数 extent 是否完整 |
| `abi_source` | `auto` / `manual` / `none`（`resolution.generated` + `resolution.manual`） |
| `ecx` / `edx` | ABI 是否认领 ecx / edx 为寄存器参数（`yes`/`no`） |
| `stack_offsets` | 栈参数的字节偏移列表（从第一个栈参数起算） |
| `cleanup` | `Caller` / `Callee` |
| `ret_imm` | `ret n` 的立即数字节数 |
| `return_unconfirmed` | 返回类型是否 `unconfirmed` |
| `static_insns` | 输入（extent 扫描）的静态指令数 |
| `notes` | `no_ret` / `ret_imm_conflict` / `extent_incomplete` / `fallthrough_return` 等（无则 `-`） |
| `detail` | 整函数 reason 的 detail（或 host override reason；否 `-`） |
| `part` | 生成文件（如 `functions_12.cpp`） |
| `return_kind` / `return_source` | 归一化后的返回类型 / 来源（`unknown`/`unconfirmed` 等） |

### 1.2 `sub_4DA000` 的 manifest 行（原样）

```
0x004DA000	sub_4DA000	proc	-	-	emitted_local_manual	arg_address_taken	11	arg_address_taken=7;frame_indexed=4	1031	1020	true	auto	yes	no	0,4,8,12	Caller	0	true	1031	-	-	functions_12.cpp	unknown	unconfirmed
```

解读：
- `status=emitted_local_manual`：已发射，但有 11 个 local manual spot；`decoded 1031 - lowered 1020 = 11`。
- `primary_reason=arg_address_taken` 只是因为 `arg_address_taken=7 > frame_indexed=4` 的计数规则，**不是**对每个 spot 的性质判定。
- `abi_source=auto`；`ecx=yes`（入口 `mov esi, ecx`，见 `0x004DA021`）、`edx=no`、`stack_offsets=0,4,8,12`（对应 `[ebp+8],[ebp+0Ch],[ebp+10h],[ebp+14h]` 四个 `arg_0..arg_C`）、`cleanup=Caller`、`ret_imm=0`。
- `return_kind=unknown`、`return_source=unconfirmed`、`return_unconfirmed=true`；这不是 spot 级理由，且 lowering 用 `effective_return_kind()` 把 Unknown 映射为 U32，生成签名是 `std::uint32_t guest_fn_004DA000(...)`，**不阻塞**。
- `notes=-`、`detail=-`，没有整函数级 abort。
- `part=functions_12.cpp`。

### 1.3 生成物（`apps/age-engine/generated/functions_12.cpp`）

- 函数从 `// 0x004DA000 sub_4DA000 kind=proc` 起（约 17084 行）；头部：
  - `status=emitted_local_manual abi=auto params=std::uint32_t ecx, std::uint32_t arg0, std::uint32_t arg1, std::uint32_t arg2, std::uint32_t arg3 cleanup=Caller ret_imm=0 return_unconfirmed=true`
  - `rt::FrameScope frame_scope(0x00007f40u);`
  - `std::uint32_t dyn_esp = 0;`
  - **没有** `frame_buf[...]` 声明（该函数属 `uses_dyn_alloca_16_`，发射走了 `FrameScope` 分支）。
- 固定局部访问是 `rt::frame_base() + 0xffff....u` 形态（如 `rt::wr32(rt::frame_base() + 0xffff811cu, ...)`），而不是 `rt::frame_wr32(frame_buf, off, ...)`。这说明在该函数的生成时刻 `frame_buffer_mode_ == false`。
- 入口有 `dyn_esp = frame_scope.alloca_16(eax);`（对应 `0x004DA023 call __alloca_probe_16`，目标 `0x004EEB20`），`0x004DA028 mov [ebp+var_7EF4], esp` 被降为 `rt::wr32(rt::frame_base() + 0xffff810cu, dyn_esp)`。
- 11 个 spot 对应 11 行 `// MANUAL @...` + 7 行 `lea` 的 placeholder（`edx/ecx/edi = 0x00000000u;`）；4 个 `fld` 只有 `// MANUAL @...` 注释，无 placeholder 行。函数区域内 `MANUAL @` 出现 18 行 = 11 comment + 7 placeholder，与 `manual_spots=11` 吻合；没有第 12 个 manual/abort 点。
- 5 处 ESP 栈参数写入被降成调用实参（不是发出真实 `[esp]` 访存），例如：
  - `0x004DA440 fstp [esp...]` / `call sub_4D9FA0` → 生成 `p4` 实参调用 `guest_fn_004D9FA0(ecx, eax, p4)`；
  - `0x004DA47D` → `prw_004DA47D_0` 实参；
  - `0x004DA576/0x004DA5B3/0x004DA5EF`（`sub esp,8; fstp qword ptr [esp]; call ...`）→ 生成 `pr_004DA573_0/1`、`pr_004DA5A8_0/1`、`pr_004DA5E4_0/1` 两个 32-bit 实参，分别传给 `_floor`（`0x004DA579`）/ `_ceil`（`0x004DA5B6`）/ `_floor`（`0x004DA5F2`）的 AOT 包装（生成物中为 `guest_fn_004ED080` / `guest_fn_004EA1E0` / `guest_fn_004ED080`）。
  这证明这 5 条 ESP 相对访存是**调用栈参数写入**，不是 "frameless 真实栈" 访问。

---

## 2. 11 个 spot 完整盘点（`.lst` 逐条复核）

`sub_4DA000` 的 `.lst` 区段未 COLLAPSED（整个函数 1296 行全部展开；`COLLAPSED` 计数 0）。下表 EA 为锚；" .lst 文本"是逐字抄的指令行（`var_7E08=-0x7E08`、`var_7EE4=-0x7EE4`、`var_7E4=-0x7E4` 等来自同一 `.lst` 的声明行）。

| # | spot EA | `.lst` 指令原文 | form（`manual.tsv`） | reason | 实际操作数 / 目标 | 索引来源（按同函数 `.lst` 邻近指令） |
|---|---|---|---|---|---|---|
| 1 | `0x004DA6CE` | `lea edx, [ebp+ecx+var_7E08]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `ebp - 0x7E08 + ecx*1`；`ebp-0x7E08` 是 `v119`（`ebp-0x7EE4`，长度 `0x7700`）内偏移 `0xDC` 处 | `0x004DA6A2..0x004DA6CB`：`ecx = eax*7*32 = eax*0xE0`（记录大小 224 字节），即 `v119[56*i+55]` 的地址（`0x004DA6D5 mov [ebp+var_7EFC], edx` 存下该指针） |
| 2 | `0x004DA7CE` | `fld [ebp+edx*4+var_7EE4]` | `fld(m_ebp_idx32)` | `frame_indexed` | `ebp - 0x7EE4 + edx*4` = 局部 float 数组 `v119[edx]` | `0x004DA7BF mov edx,[ebp+var_7F04]; 0x004DA7C8 add edx,[ebp+var_7EE8]`（两处都是循环/索引整数） |
| 3 | `0x004DA7D5` | `lea edx, [ebp+edx*4+var_7EE4]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | 同上元素的地址 `&v119[edx]` | 同 #2（复用刚算出的 `edx`） |
| 4 | `0x004DA875` | `fld [ebp+ecx*4+var_7EE4]` | `fld(m_ebp_idx32)` | `frame_indexed` | `v119[ecx]` 的 float | `0x004DA86A mov ecx,[ebp+var_7EE8]; 0x004DA873 add ecx, ebx`（`ebx` 是 `0x004DA85F` 从 `[var_7F04]` 取的索引基） |
| 5 | `0x004DA87C` | `lea ecx, [ebp+ecx*4+var_7EE4]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `&v119[ecx]` | 同 #4 |
| 6 | `0x004DAAC1` | `fld [ebp+edx*4+var_7EE4]` | `fld(m_ebp_idx32)` | `frame_indexed` | `v119[edx]` 的 float | `0x004DAA9D..0x004DAABE`：`eax=[var_7F00] + [var_7EF8]*8`，`edx = 7*eax`，`edx = [var_7EE8] + edx*8`（即 `56*v114 + ...`） |
| 7 | `0x004DAAC8` | `lea edx, [ebp+edx*4+var_7EE4]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `&v119[edx]` | 同 #6 |
| 8 | `0x004DAB82` | `fld [ebp+ecx*4+var_7EE4]` | `fld(m_ebp_idx32)` | `frame_indexed` | `v119[ecx]` 的 float | `0x004DAB64..0x004DAB7F`：同样的 `56*... + [var_7EE8]` 索引计算 |
| 9 | `0x004DAB89` | `lea ecx, [ebp+ecx*4+var_7EE4]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `&v119[ecx]` | 同 #8 |
| 10 | `0x004DAC0E` | `lea edi, [ebp+edi+var_7E08]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `ebp - 0x7E08 + edi*1`（scale 1） | `0x004DABE3..0x004DAC0A`：`edi` 先被算成 `7*eax` 再 `shl 5` = `224*eax`，即 `v119[56*eax+55]` 的地址 |
| 11 | `0x004DAC8B` | `lea ecx, [ebp+ecx+var_7E08]` | `lea(r32,m_ebp_idx32)` | `arg_address_taken` | `ebp - 0x7E08 + ecx*1`（scale 1） | `0x004DAC6D..0x004DAC88`：`ecx` = `7*eax << 5` = `224*eax`，同 #10 |

### 2.1 关键形态核对（为何两个 reason 不同）

- 所有 11 条都是 `base=ebp`、`index ∈ {ecx(1), edx(2), edi(7)}`（**不是 esp(4)/ebp(5)**）、`scale ∈ {1,4}`、`disp ∈ {-0x7E08, -0x7EE4}`（负 disp）、`address_width_bits=32`、无 FS/GS override、不是 call/jmp。按 `Lowerer::is_indexed_frame_form()`（`lower.cpp:3863` 附近）的每一条条件，这 11 条**全部满足**。
- LEA 走到 `Lowerer::plan_memory()` 的 `is_lea` 分支：
  1. `lower.cpp:9679` 先试 `if (frame_buffer_mode_ && base_ebp && mem.has_index) { if (is_indexed_frame_form(...)) plan.kind=FrameIndexed; ... }` —— 对 sub_4DA000，`frame_buffer_mode_` 为 false，整个门跳过；
  2. 落到 `lower.cpp:9693-9698`：`base_esp || index_esp || index_ebp || (base_ebp && mem.has_index) || ...` 命中 `(base_ebp && mem.has_index)` → `fail(Reason::ArgAddressTaken, "stack-relative address materialized")`。
  - 所以 **`arg_address_taken` 在这里不是"这是一个参数地址"的语义判定，而是 LEA 分支对一切未能进入 `FrameIndexed` 的"栈相对地址"的统一兜底 reason**；`detail` 也固定是同一句话。
- FLD 走到 `Lowerer::plan_x87_memory()`：
  - `lower.cpp:10263-10274`：`if (base_ebp && mem.has_index) { if (frame_buffer_mode_ && !index_ebp && is_indexed_frame_form(insn, mem, access_bits, true)) plan.kind=FrameIndexed; else return fail(Reason::FrameIndexed, "indexed stack-base memory"); }`
  - 同样因 `frame_buffer_mode_` false 而在 `10274` 失败，reason 为 `FrameIndexed`。
- 结论：**同形 `[ebp+reg*scale+negdisp]` 的 LEA 与 x87 访存，在 `frame_buffer_mode_` 关闭时分别落在两个兜底桶（`ArgAddressTaken` / `FrameIndexed`）**；这解释了 7/4 的 reason 分布，不需要更深的 offset/scale/宽度语义。

### 2.2 局部数组 / 帧布局证据（均为 EA 锚）

- 序言：`0x004DA000 push ebp`；`0x004DA001 mov ebp, esp`；`0x004DA003 mov eax, 7F34h`；`0x004DA008 call __alloca_probe`（静态帧 0x7F34）；`0x004DA012 xor eax, ebp` + `0x004DA014 mov [ebp+var_4], eax`（栈 cookie）；`0x004DA01A/1B/1E push ebx/esi/edi`；`0x004DA017 mov eax,[ebp+arg_4]`、`0x004DA01B/1C add eax,eax`、`0x004DA023 call __alloca_probe_16`、`0x004DA028 mov [ebp+var_7EF4], esp`（动态 alloca，`4*a2`）。
- 参数声明：`arg_0=[ebp+8]`、`arg_4=[ebp+0Ch]`、`arg_8=[ebp+10h]`、`arg_C=[ebp+14h]`（`.lst` 声明行；实际使用如 `0x004DA017 mov eax,[ebp+arg_4]`、`0x004DA04E fld [ebp+arg_C]`、`0x004DA051 fld [ebp+arg_8]`）。
- 局部大缓冲：`0x004DA035 push 7700h`；`0x004DA03A mov [ebp+var_7F18], eax`（另一处 malloc 结果）；`0x004DA040 lea eax,[ebp+var_7EE4]`；`0x004DA046 push 0`、`0x004DA048 push eax`、`0x004DA049 call _memset` → 从 `ebp-0x7EE4` 起 `0x7700` 字节（float[7616]，即按 224 字节记录排布的 `v119`）。
- `var_7E08 = ebp-0x7E08` 不是独立数组，而是该缓冲内偏移 `0x7EE4-0x7E08 = 0xDC = 220 = 55*4` 处的字节标签；11 个 spot 中 `var_7E08` 的地址就是 `v119` 第 `i` 条 224 字节记录的 `+0xDC` 字段。
- 帧最深固定访问：`0x004DA6F4/0x004DA706/...` 的 `[ebp+var_7F34]`（x87 qword，覆盖到 `ebp-0x7F2C`）与 `0x004DAE0C lea esp,[ebp-7F40h]`；`frame_bytes_` 取 `round_up_16(max(P, A))`，`A>=0x7F34` ⇒ **D = 0x7F40**；生成物 `rt::FrameScope frame_scope(0x00007f40u)` 与之一致。`rt::frame_indexed_offset` 会用这个 D 做边界检查。
- 其它参数位置没有索引访问；11 条索引的 disp 全负。无"取参数地址"的 LEA。

---

## 3. 根因定位（代码路径 + 为什么不是 offset/scale/索引寄存器错判）

### 3.1 `plan_frame_usage` 的 `clean` 拒因

`Lowerer::plan_frame_usage()`（`lower.cpp:3583` 起）对全函数做一次"干净帧"判定：

- 对每个非 structural 指令的 Mem 操作数：
  - `base_esp || index_esp` → **`clean = false`**（`lower.cpp:3640`）；
  - `index_ebp` → `clean = false`（`3641`）；
  - `base_ebp && mem.has_index`：若 `is_indexed_frame_form(...)` 成立则 `has_indexed_frame_access = true; continue;`，**否则** `clean=false`（`3646-3657`）；
  - 固定 `[ebp-d]`（`disp<0`）的宽度/越界等检查（`3659-3691`）；LEA 记入 `lea_offsets`；
  - `insn.op == Call/Jmp` 的固定局部内存操作数也 `clean=false`（`3676`）。
- 最后：`frame_bytes_ = round_up_16(max(P, A))`；只有 `clean && frame_bytes_ > 0 && (!lea_offsets.empty() || has_indexed_frame_access)` 才 `frame_buffer_mode_ = true`（`3695-3707`）；否则 return，且不进入 promoted-locals（promoted 也要求 `clean`，`3760`）。

**sub_4DA000 的 `clean` 由谁置 false**：函数体内存在 5 条 ESP 相对内存操作数，全部是 `fstp` 栈参数写入：

| EA | `.lst` 指令（节选） | 为什么是 base_esp |
|---|---|---|
| `0x004DA440` | `fstp [esp+7F44h+var_7F44] ; float` | mem.base=esp（有效地址 `[esp+0]`） |
| `0x004DA47D` | `fstp [esp+7F44h+var_7F44] ; float` | 同上 |
| `0x004DA576` | `fstp qword ptr [esp] ; X` | 同上（前面 `0x004DA573 sub esp, 8`） |
| `0x004DA5B3` | `fstp qword ptr [esp] ; X` | 同上（`0x004DA5A8 sub esp,8`） |
| `0x004DA5EF` | `fstp qword ptr [esp] ; X` | 同上（`0x004DA5E4 sub esp,8`） |

- 函数内另外的 ESP 指令：`0x004DA8E9 lea esp,[esp+0]` 被 `is_lea_esp_esp()` 作为堆栈无偏 NOP 跳过（`lower.cpp:3600`）；`sub/add esp, imm` 是 structural；`mov [ebp+var_7EF4], esp` 是寄存器源（不是内存 base_esp）。所以上述 5 条是唯一触发 `base_esp` 的点。
- 没有其它 `clean=false` 来源（已逐项核对）：
  - 裸 EBP 寄存器读：只有 `0x004DA012 xor eax, ebp` / `0x004DAE18 xor ecx, ebp`（GS cookie 校验，分别被 `is_gs_cookie_xor_ebp` 识别，见 `lower.cpp:3504-3580`）以及序/尾声 `push ebp; mov ebp,esp; mov esp,ebp; pop ebp`（structural），均被跳过；
  - 无 `base_esp`/`index_esp` 以外的 ESP 形态；无 `index_ebp`；无 `index_ebx/base_ebx`（`fuzzy_sp_aligned` 非 StandardEbp）；
  - 11 条 indexed form 全部通过 `is_indexed_frame_form`；
  - 没有 `Call/Jmp` 带 `[ebp-d]` 操作数的间接调用（全函数没有 `call/jmp` 是内存/寄存器形态）；
  - 固定访问宽度 8/16/32/64 且 64-bit 都是 x87（如 `0x004DA6F4 fstp [ebp+var_7F34]`（该槽为 qword）等）。
- **因此**：`clean=false` → `frame_buffer_mode_=false`。随后 lowering 在每条 `[ebp+idx*scale+negdisp]` 处都因整函数门未打开而 fail-close。offset/scale/索引寄存器/基址**都没有判错**；`is_indexed_frame_form` 本身接受这些形态。

### 3.2 第二个结构性原因：`uses_dyn_alloca_16_` 与发射路径

- `0x004DA023 call __alloca_probe_16`（目标 `0x004EEB20`）被 `Lowerer::structural_analysis()` 记录为 `uses_dyn_alloca_16_ = true`（`lower.cpp:4581-4593`）。
- `run()` 末尾（`lower.cpp:23453-23477`）：
  - 当 `uses_dyn_alloca_16_` 为真时，**无条件**走 `rt::FrameScope frame_scope(frame_usage.frame_bytes); std::uint32_t dyn_esp = 0;`，且不做 `frame_base()→frame_buf` 的替换；
  - 只有 `!uses_dyn_alloca_16_ && frame_usage.frame_bytes <= kMaxFrameBytes` 时才声明 host `frame_buf[...]` 并把 `rt::frame_base()` 替换成 `rt::addr32(frame_buf + N)`。
- `emit_body()`（`lower.cpp:22637-22663`）：若 `frame_buffer_mode_` 且 `buf_size > kMaxFrameBytes`，才发 `FrameScope(frame_bytes_) + frame_buf = rt::frame_buf_ptr(...)`；否则发 host `frame_buf[...]`。
- 所以：**即使只把 `clean` 改成能进 `frame_buffer_mode_`，sub_4DA000 仍会同时拥有 host `frame_buf`（局部访问目标）和 `FrameScope` 的 `dyn_esp` 区域（alloca 目标）**；两个帧镜像、且都可能各自分配一次 `FrameScope`（`emit_body` 大帧分支 + `run()` 的 dyn 分支），必须先统一发射形态（见 §5）。
- 这也是"修好 11 个 spot 后仍可能继续阻塞"的**下一个真实点**：不是 manifest 里的 reason，而是改变 `frame_buffer_mode_` 后必须同时把 `uses_dyn_alloca_16_` 的 frame 声明/`dyn_esp` 衔接改对，否则生成物要么编译不过（`frame_buf` 未声明/重复声明），要么局部地址和 alloca 地址落在两个不同 guest 区域（语义风险）。

### 3.3 为什么该函数的 5 个 ESP 相对写是"符号化栈参数"而不是必须保持 non-clean

- `0x004DA440/0x004DA47D` 直接跟在 `call sub_4D9FA0` 前，生成的参数是 `p4` / `prw_004DA47D_0`（不是真实 `[esp]` 内存读）；
- `0x004DA576/0x4DA5B3/0x4DA5EF` 是 `sub esp,8; fstp qword [esp]; call` 的经典浮点栈参数，生成物用 `pr_004DA573_0/1`、`pr_004DA5A8_0/1`、`pr_004DA5E4_0/1` 两个 32-bit 参数、直接调用 `guest_fn_004ED080/004EA1E0/004ECE20`；
- 这些 POS 都是 `operand.write && !operand.read`、无 index、`disp>=0`、32/64-bit x87，正好满足已有的 `Lowerer::esp_relative_pending_write_shape()`（`lower.cpp:9451-9496`）的形状判据；该判据不依赖 pending flow（只检查操作数形态），因此可以在 `plan_frame_usage` 里用来排除"只写 ESP 栈参数"。

---

## 4. 用户假设判定（逐条）

| 假设/陈述 | 判定 | 依据 |
|---|---|---|
| `0x004DA6CE` 是在索引局部变量（大负偏移本地数组 `var_7E08`），不是取参数地址 | **成立** | `0x004DA6CE lea edx,[ebp+ecx+var_7E08]`；`var_7E08=-0x7E08`；`0x004DA040 lea eax,[ebp+var_7EE4]` + `0x004DA035 push 7700h` + `0x004DA049 call _memset` 定义了 `[ebp-0x7EE4, ebp-0x7E4)` 的局部缓冲；`ecx` 由 `0x004DA6A2..0x004DA6CB` 算成 `0xE0 * i`；参数区只在 `ebp+8..+14h`。 |
| "当前 lowerer 把所有 `[ebp+index*scale+disp]` 的 lea 一律按 `arg_address_taken` 放弃" | **部分成立 / 措辞需更正** | 只要 `frame_buffer_mode_` 开启，LEA 会走 `MemPlan::Kind::FrameIndexed` 而不是失败（`lower.cpp:9679-9690`，`guard_frame_indexed_lea` H1–H3 有测试）；`arg_address_taken` 是 `frame_buffer_mode_` 关闭时的兜底 reason（`lower.cpp:9693-9698`）。**不是"所有形如 `[ebp+idx*scale+disp]` 的 LEA 都被视为取参数地址"**，而是"整函数 non-clean ⇒ FrameIndexed 门关闭 ⇒ LEA 掉进 ArgAddressTaken 桶"。 |
| "导致整个函数（及其 x87 `fld` 同类索引访问）被判 manual" | **成立**（但 11 个 spot 是独立 spot，不是整函数 `manual_function`；当前 status 是 `emitted_local_manual`） | manifest `status=emitted_local_manual`，11 spots；`clean` 拒因来自 5 个 `fstp [esp...]`，不是来自索引指令本身；xf87 `fld` 因同一 `frame_buffer_mode_` 关而在 `plan_x87_memory` 落到 `FrameIndexed`。 |
| 11 个 spot 是否同一根因 | **是（immediate root 相同）** | 全部依赖 `frame_buffer_mode_`，而该函数因 ESP 相对写 non-clean；区别只是 LEA/x87 两个兜底 reason 名不同。 |
| 哪些是"取参数地址"误判 / 哪些是"索引本地数组"未支持 | **7 个 lea = 本地数组索引，被 ArgAddressTaken 兜底桶误标/误命名；4 个 fld = 同一本地数组索引，x87 FrameIndexed 门未开；该函数内没有真取参数地址的 lea** | §2 表 + §3。全局确有真取栈地址的 lea，见 §6，不能一刀切。 |

**对照：全局 `arg_address_taken` 里确有真·栈地址物化**
- `lea(r32,m_esp32)` 3 条：`__alloca_probe`（`0x004E7480` 的 `0x004E7481`）、`__alloca_probe_16`（`0x004EEB20`/`0x004EEB21`）、`__alloca_probe_8`（`0x004EEB36`/`0x004EEB37`）——这是 probe 函数真正要物化栈地址，必须保持 fail-closed/单独 ABI 处理。
- `lea(r32,m_ebp32)` 1 条：`0x004F142E __call_reportfault` 的 `0x004F14DE`；该函数在 `.lst` 里是 **COLLAPSED**（README 视图：`[00000129 BYTES: COLLAPSED FUNCTION __call_reportfault...]`），本报告没有 `.lst` 逐字文本可核。不要把这一条和 16 条 indexed-Local-array 同类处理。

---

## 5. 最小修法建议（不实现；伪代码级）

> 目标：让 `sub_4DA000` 的 11 个 spot 按现有 `frame_indexed_offset` 口径 lowered；同时保持真·栈地址物化与其它 fail-closed 形态不放行。以下不修改代码，仅建议。

### 5.1 推荐路线 A：打开现有 `frame_buffer_mode_` 路径（窄豁免 clean + 统一 dyn-alloca 发射）

**A1. `Lowerer::plan_frame_usage` 的 clean 判定**
- 新增一个只给 `frame_buffer_mode_` 用的布尔（例如 `frame_buffer_clean`），初始 true；把现有所有 `clean=false` 分支同步为 `frame_buffer_clean=false`，**唯一例外**：`base_esp || index_esp` 分支中，若操作数正好是已有的 `esp_relative_pending_write_shape(insn, operand, &w)` 形状（`base_esp && !index_esp`、只写、无 index、`disp>=0 && disp%4==0`、宽 32/64 且 64 仅 x87），则只置 `clean=false`（保持原 promotion/回退行为），**不置** `frame_buffer_clean=false`。
- 伪代码：
  ```
  bool clean = true;               // 原语义：promotion / FrameScope 回退
  bool frame_buffer_clean = true;  // 只控制 FrameIndexed 缓冲模式
  ...
  if (base_esp || index_esp) {
      u8 w = 0;
      const bool symbolic_arg_store =
          base_esp && !index_esp &&
          esp_relative_pending_write_shape(insn, operand, &w);
      clean = false;
      if (!symbolic_arg_store) frame_buffer_clean = false;
  }
  ... // 其它所有 clean=false 处：frame_buffer_clean = false
  if (frame_buffer_clean && frame_bytes_ > 0 &&
      (!lea_offsets.empty() || has_indexed_frame_access)) {
      frame_buffer_mode_ = true; ...
  }
  ```
- 不要豁免：裸 EBP 读（`frame_indexed non-clean` 守卫依赖它）、ESP-base 的 LEA/带 index 的 ESP 访问、`index_ebp`、`base_ebx`/`index_ebx`、`disp>=0`、FS/GS、frameless、`Call/Jmp` 带 `[ebp-d]`。
- 风险：`esp_relative_pending_write_shape` 只证明"形状像 pending 栈参数"，不证明 pending flow 一定消费成功；如果某个函数最终在别处仍 manual，`frame_buffer_mode_` 会让它的固定局部换成 frame_buf 形态（函数仍是 manual，但生成的其它路径语义要接受这种口径）。建议只白名单 x87 写，或在实现里加一步在 pending flow 之后校验（保守实现）。

**A2. `uses_dyn_alloca_16_` 的帧发射必须与 `frame_buffer_mode_` 统一**
- 原则：**整函数只发一个 guest frame 镜像**，让 `frame_bytes_`（=D，亦是 `frame_indexed_offset`/`frame_buffer_offset` 的参数）与实际分配字节数一致。
- 伪代码（在 `emit_body` / `run()` 的 `frame_buffer_mode_` 与 `uses_dyn_alloca_16_` 组合路径）：
  ```
  if (frame_buffer_mode_ && (uses_dyn_alloca_16_ || buf_size > kMaxFrameBytes)) {
      // 唯一一次 FrameScope；frame_buf 指向它的底部（guest arena）
      emit "rt::FrameScope frame_scope(D);"
      emit "std::uint8_t* const frame_buf = rt::frame_buf_ptr(D);"
      if (uses_dyn_alloca_16_) emit "std::uint32_t dyn_esp = 0;"
      // 不要再让 run() 的 tail 发第二份 FrameScope / 再声明 dyn_esp
  } else if (frame_buffer_mode_) {
      emit "alignas(16) std::uint8_t frame_buf[D] = {};"   // 现行为
  }
  ```
- 现有 `rt::FrameScope` 的 `alloca_16` 从 frame 之下继续向下分配；`frame_buf_ptr(D)` 返回 `frame_base - D`，于是「固定局部 `[frame_base-D, frame_base)`、动态 alloca 在其下」与真实 x86 布局一致。`dyn_esp` 只声明一次；`emit_body` 已为 `D > kMaxFrameBytes` 的 frame_buf 模式发过 `FrameScope+frame_buf_ptr`，本修法把同一形状扩展到 `uses_dyn_alloca_16_`。
- 备选：若不想让被豁免的非 `alloca_16` 函数也换宿主 frame_buf，A2 可以只针对 `uses_dyn_alloca_16_` 分支；目标函数 `D=0x7F40`，`buf_size=0x7F40`。
- 若只做 A1 不做 A2：sub_4DA000 会同时得到 host `frame_buf[0x7f40]` 与 `FrameScope(0x7f40)`，两套帧分别存固定局部和 alloca，不能被实现所接受（guest 指针关系错乱 + 可能重复 FrameScope）。

**A3. 预期 lowered 形态（与现有口径对齐）**
- 7 个 LEA（`is_lea` 路径，width 参数 0 = pointer-only）：
  - `0x004DA6CE`：`edx = rt::addr32(&frame_buf[rt::frame_indexed_offset(0x00007f40u, ecx, static_cast<std::int32_t>(0xffff81f8u), 0x00000001u, 0x00000000u)]);`（disp = -0x7E08、scale=1）
  - `0x004DA7D5`、`0x004DA87C`、`0x004DAAC8`、`0x004DAB89`：同型，`disp = 0xffff811cu`（-0x7EE4）、`scale=4`、width=0，index 分别为 edx/ecx/edx/ecx。
  - `0x004DAC0E`/`0x004DAC8B`：`disp = 0xffff81f8u`（-0x7E08）、`scale=1`、index 分别 edi/ecx。
- 4 个 `fld`（x87 `FrameIndexed` 分支；现有 `lower_x87`/`x87_memory_address` 即生成该形态）：
  - `0x004DA7CE` 等：`std::bit_cast<float>(rt::frame_rd32(frame_buf, rt::frame_indexed_offset(0x00007f40u, <idx>, static_cast<std::int32_t>(0xffff811cu), 0x00000004u, 0x00000004u)))`，即宽度 4 字节（x87 fld dword），走 `rt::frame_rd32` 后 `bit_cast<float>`。
  - 现有 H4 守卫已覆盖 `fld(m_ebp_idx32)`/`fstp` 的 frame_buf 形态（`body_emit_guard.cpp:12147-12173`），不需要新 write 路径。
- **不要**走 `local_<hex>`：`v119` 是 0x7700 字节、224 字节步长的大数组，提升门槛（相邻区间 ≤8 字节）不适用；现有口径是 `frame_buf` + `frame_indexed_offset`（读/写经 `frame_rd*/wr*`，地址经 `rt::addr32(&frame_buf[...])`）。

### 5.2 备选路线 B：不改 clean，在非 buffer/FrameScope 模式下新增 per-access `FrameIndexed` lowering

- 思路：`FrameScope`/host `frame_buf` 的"非 buffer"模式本来就持有 `rt::frame_base()` 与 D=frame_bytes_；`plan_memory`/`plan_x87_memory` 在 `!frame_buffer_mode_` 时也接受 `frame_recognized() && frame_bytes_>0 && is_indexed_frame_form(...)` 的 `[ebp+idx*scale+negdisp]`；发射时用一个带检查的地址表达式（可加运行时 helper，或写 `rt::frame_base() + static_cast<std::uint32_t>(rt::frame_indexed_offset(D, idx, disp, scale, w) - D)`）再用 `rt::rd32/wr32` 访问；x87 走 `lower_x87` 的通用 `rt::rd32(addr)` 分支。
- 需改的发射点（都是目前 `if (!frame_buffer_mode_) return empty/fail` 的位置；行号仅定位）：
  - `plan_memory`（LEA 9679-9698、非 LEA 9869-9885）
  - `plan_x87_memory`（10263-10275）
  - `x87_memory_address`（10998）与 `lower_x87` 的 `FrameIndexed` 分支（11047、11063、11077/11092、11129、11139、11504/11553 附近）
  - MMX `read_mmx64` / `write_mmx64`（11704/11759 附近的 11731/11789）
  - GP `read_operand` / `write_memory` / `lower_instruction` 的 LEA（12006/12181/21181 附近的 12061、12233、21680）
- 优点：不改变 `clean` 策略、不动 frame 分配、能覆盖所有 non-clean 原因（包括 `sub_4E3BE0` 这种 `call [ebp-d]` 导致的 non-clean）；不要求统一 alloca frame。
- 代价/风险：动 ~10 处 emission；**会改变现有守卫期望**——`guard_frame_indexed_buffer` 的 “frame indexed non-clean: stays FrameIndexed” 与 `guard_frame_indexed_lea` 的 “frame indexed lea non-clean: stays ArgAddressTaken”（`body_emit_guard.cpp:12208-12218`、`:12642-12653`）都断言 bare-EBP non-clean 时 indexed 仍 manual；需要明确重新裁决该策略并改守卫。若只对"仅由 ESP 符号参数导致 non-clean"的函数放行，则又回到路线 A 的窄豁免，并仍要处理 alloca_16 的发射（FrameScope 已有 `/frame_base()`，与 B 的地址表达式天然兼容）。

### 5.3 其它相关但非本函数阻塞的点

- `return_kind=unknown/return_unconfirmed`：`lower.cpp:397 effective_return_kind()` 把 Unknown→U32；`:3044`/`:20306` 等调用点也用 effective 值；当前生成的返回是 `std::uint32_t`。这不会在本函数产生 spot；若后续 ABI 需要真实返回类型，是另一个议题。
- `frame`/`stack_offsets`/`cleanup`/`ret_imm` 都已解析（`auto`）：`0,4,8,12`、`Caller`、`0`；不是 blocker。
- `ecx=yes`：生成的签名把 `ecx` 作为寄存器参数传入，与 `arg0..arg3` 四个栈参数并存；这是 `abi_source=auto` 的推断结果，本报告不展开。
- `fld` 宽度：`fld [ebp+reg*4+var_7EE4]` 推断为 dword（x87 `fld m32fp`），`is_indexed_frame_form` 同时接受 32/64，无宽度原因阻止；4 个 `fld` 的 reason 只来自 `frame_buffer_mode_` 门。

### 5.4 建议给父级裁决的点

1. 选 **A（放宽 clean 的窄 ESP-x87 豁免 + 统一 dyn-alloca 发射）** 还是 **B（非 buffer per-access FrameIndexed）**？A 动 clean 策略和 emitter，但保留现有 non-clean 守卫；B 动 ~10 处 emission 并需改 "non-clean stays manual" 守卫口径。
2. A 的豁免范围是否只限 x87 写（`fstp [esp+disp]`，覆盖本函数 5 条；也可覆盖 `0x00462040/0x004634B0/0x00466000/0x004675A0/0x004B06D0` 的同型 `fstp`），还是把 32-bit 一般 `mov [esp+disp], reg` 也纳入（`esp_relative_pending_write_shape` 会一并匹配，但影响面更大）。
3. 是否接受 `uses_dyn_alloca_16_` 下 `frame_buf` 改走 `FrameScope + frame_buf_ptr`（guest frame 栈；`frame_buf_ptr` 会 memset 整个帧，与当前 FrameScope 非零初始化路径不同——需确认这是语义可接受的）。
4. 是否顺手修 `sub_4E3BE0` 的 `call [ebp+var_440]`（它因此 non-clean；属于另一个 clean 条件），或在本次只记录为后续单。
5. 如需守卫（按 §10 三问判断）：本函数形态（`fstp [esp]` 栈参数 + `[ebp+idx*4-neg]` fld/lea + `__alloca_probe_16`）与 `uses_dyn_alloca_16_` + `frame_buf` 发射目前无专门测试；建议由实现者补最小回归用例（不是本只读 subagent）。

---

## 6. 影响面估计（只读脚本 + 命令口径）

### 6.1 命令

```powershell
# 1) 分布（只读脚本，自带口径说明）
node apps/age-engine/scripts/manual_stats.mjs --reason arg_address_taken --top 20
node apps/age-engine/scripts/manual_stats.mjs --reason frame_indexed --top 20

# 2) 逐 spot 过滤（只读 TSV）
$rows = Import-Csv apps/age-engine/generated/manual.tsv -Delimiter "`t"
$rows | Where-Object { $_.reason -eq 'arg_address_taken' } | ForEach-Object { "$($_.func_ea) $($_.spot_ea) $($_.mnemonic) $($_.form)" }
$rows | Where-Object { $_.reason -eq 'frame_indexed' } | ForEach-Object { "$($_.func_ea) $($_.spot_ea) $($_.mnemonic) $($_.form)" }

# 3) manifest reason 集合只用这两个 reason 的函数
$mf = Import-Csv apps/age-engine/generated/manifest.tsv -Delimiter "`t"
foreach ($r in $mf) {
  if ($r.reasons -eq '-' -or $r.reasons -eq '') { continue }
  $bad = $false
  foreach ($p in ($r.reasons -split ';')) {
    $n = ($p -split '=')[0]
    if ($n -ne 'arg_address_taken' -and $n -ne 'frame_indexed') { $bad = $true }
  }
  if (-not $bad) { "$($r.ea)`t$($r.symbol)`t$($r.reasons)" }
}
```

（`manual_stats.mjs` 顶部注明只读、零依赖；口径：`single_reason_to_auto` 只统计 reasons 集合**恰好只有一个** reason 的函数，所以对这两个 reason 都是 0，不能据此说“没有函数会被解掉”。）

### 6.2 读数（2026-12-28 / main `72ea8fd8` / 生成物 s/n 见 §1）

- 全局：`manual.tsv` 582 rows / 180 funcs；`manifest.tsv` 5550 rows（`emitted_auto=5243`、`emitted_local_manual=180`、`host_override=127`）。
- `arg_address_taken`：**20 spot / 11 函数**；form 分布：
  - `lea(r32,m_ebp_idx32)` **16 spot / 7 函数**：`0x00462040`(1)、`0x004634B0`(2)、`0x00466000`(1)、`0x004675A0`(2)、`0x004B06D0`(1)、`0x004DA000`(7)、`0x004E3BE0`(2)。
  - `lea(r32,m_esp32)` 3 spot / 3 函数：`0x004E7480`、`0x004EEB20`、`0x004EEB36`（真栈地址材料化）。
  - `lea(r32,m_ebp32)` 1 spot / 1 函数：`0x004F142E`（`.lst` collapsed；真栈相关/其它）。
  - 抽查 16 条 indexed LEA 的 `.lst` 上下文：全部是 `[ebp+reg*scale+负 disp]` 的本地数组/局部结构、`disp` 明显为负；**没有**参数区（`disp>=0`）的 indexed LEA。
- `frame_indexed`：**18 spot / 7 函数**；form 分布：
  - `cmp(m_ebp_idx32,imm)` 4 / 4；`fld(m_ebp_idx32)` **4 / 1（仅 `0x004DA000`）**；`inc(m_ebp_idx32)` 4 / 4；`mov(r32,m_ebp_idx32)` 3 / 1（`0x004B06D0`）；`mov(m_ebp_idx8,imm)` 2 / 2（`0x004634B0`、`0x004675A0`）；`add(m_ebp_idx32,r32)` 1 / 1（`0x004E3BE0`）。
- `reasons` 集合 ⊆ `{arg_address_taken, frame_indexed}` 的函数：**3 个**：
  - `0x004B06D0`：`arg_address_taken=1;frame_indexed=3`，spots=4
  - `0x004DA000`：`arg_address_taken=7;frame_indexed=4`，spots=11
  - `0x004E3BE0`：`arg_address_taken=2;frame_indexed=1`，spots=3
- 带这两个 reason 的 11 个函数（完整）：
  - `0x00462040`：`arg_address_taken=1;flag_prev_no_produce=1;frame_indexed=2`（spots=4）
  - `0x004634B0`：`arg_address_taken=2;flag_prev_no_produce=1;frame_indexed=3`（6）
  - `0x00466000`：`arg_address_taken=1;flag_prev_no_produce=1;frame_indexed=2`（4）
  - `0x004675A0`：`arg_address_taken=2;flag_prev_no_produce=1;frame_indexed=3`（6）
  - `0x004B06D0`：`arg_address_taken=1;frame_indexed=3`（4）
  - `0x004DA000`：`arg_address_taken=7;frame_indexed=4`（11）
  - `0x004E3BE0`：`arg_address_taken=2;frame_indexed=1`（3）
  - `0x004E7480 __alloca_probe`：`arg_address_taken=1;atomic_op=1;esp_relative=1;frame_register_read=1;pop_without_push=1;push_cross_block=1`（6）
  - `0x004EEB20 __alloca_probe_16`：`arg_address_taken=1;callee_abi_unsupported=1`（2）
  - `0x004EEB36 __alloca_probe_8`：`arg_address_taken=1;callee_abi_unsupported=1`（2）
  - `0x004F142E __call_reportfault`：`arg_address_taken=1;form_unsupported=6;frame_slot_unknown=1;op_unsupported=1;pop_without_push=1`（10）
- 对 6 个带 indexed LEA 的函数（全部除 `0x4E3BE0`）做了 `.lst` 快速扫描：
  - 它们的 ESP 相对内存操作全部是只写 x87 `fstp [esp+disp]`（另有已被忽略的 `lea esp,[esp+0]`）；`bare ebp` 计数（6）与 `push ebp`/`mov ebp,esp`/两条 cookie `xor`/`mov esp,ebp`/`pop ebp` 吻合；
  - `0x004B06D0` 还有一次 `__alloca_probe`（静态探测，非 `alloca_16`）；`0x4E3BE0` 无 ESP 相对内存，但有一条 `call [ebp+var_440]`（`0x004E3E43`，触发 `plan_frame_usage` 的 Call/Jmp 分支 `clean=false`）；
  - 这说明若按路线 A 的窄豁免，`0x4B06D0` 很可能变为 `emitted_auto`，4 个带 `flag_prev_no_produce` 的函数仍 manual，`0x4E3BE0` 不在本修法覆盖范围。**均为静态推断，需实现后重生成复核**。

---

## 7. `[已核]` / `[待核]`

### `[已核]`（有命令读数或逐字 .lst 证据）
- `manifest.tsv` 该行全部列与列义（writer：`body_emit_gen.cpp:1869-1964`；表头行）。
- 11 个 spot 的 EA、指令文本、form、reason、detail；`sub_4DA000` 的 `.lst` 区段无 COLLAPSED。
- 11 个操作数均满足 `is_indexed_frame_form` 的形态条件（base EBP、index 非 ESP/EBP、scale 1/4、disp<0、无 FS/GS、非 call/jmp、width 32），失败只发生在 `frame_buffer_mode_` 门。
- 根因条件：`plan_frame_usage` 对 `base_esp || index_esp` 置 `clean=false`（`lower.cpp` 3640，定位用）；5 处 ESP 相对内存操作数是 `fstp` 栈参数写（EA 表见 §3.1）；无其它 clean=false 来源（按 .lst 逐项核对）。
- 局部缓冲证据：`0x004DA040` 的 `lea eax,[ebp+var_7EE4]` + `memset(0x7700)`；`arg_0..arg_C` 位于 `ebp+8..+14h`；`var_7E08` 相对 `ebp` 位置 `-0x7E08`；D=0x7f40（`A>=0x7F34` 且生成物 `FrameScope(0x7f40)`）。
- `uses_dyn_alloca_16_`：`0x004DA023 call __alloca_probe_16`（目标 `0x004EEB20`）；生成物 `dyn_esp = frame_scope.alloca_16(eax)`、`FrameScope(0x7f40)`、无 `frame_buf`。
- 生成物 11 个 `MANUAL @`（18 行含 placeholder）；`return_unconfirmed=true` 不阻塞（`effective_return_kind` Unknown→U32）。
- 影响面数字与函数清单（§6）。
- 全局 `arg_address_taken` 的 3 条 `m_esp32` 是真栈地址材料化（alloca probe 助手）；`__call_reportfault` 的 `lea` 在 `.lst` 中 collapsed（只能标注，不可逐字核）。

### `[待核]`（本次只读无法闭环）
- 若按路线 A 修改后，重生成的 manifest 该行是否变为 `emitted_auto`、生成物是否编译通过并保持 `FrameScope(0x7f40)`；本次未 build/未重生成，不能声称已验证。
- decoder 对 4 个 `fld`/5 个 `fstp` 的精确 `width_bits` 与 `operand.write/read` 标志（本报告按 `.lst` 槽位/IDA 类型与生成物 `pr_*` 形状推断；`is_indexed_frame_form` 接受 32/64，故不改变结论方向）。
- `uses_dyn_alloca_16_` 函数在 `frame_buffer_mode_` 下的 `frame_buf_ptr` 语义（memset 帧 vs 原 FrameScope 不 memset）是否与既有行为约定完全一致；以及是否有递归/嵌套 frame stack 溢出边界需检查。
- 6 个同型函数（ESP `fstp` 写）是否还存在本次快速扫描未覆盖的 clean 违规（如宽度/访存形态），需逐函数 `.lst` 复核后才能确认 `0x4B06D0` 会变 auto。
- `0x4E3BE0` 的 `call [ebp+var_440]` 是否应作为同一 clean 策略单处理，还是另开单。

---

## 8. 复现/定位清单（只读）

- manifest 表头与目标行：`apps/age-engine/generated/manifest.tsv`（第 1 行表头；检索 `0x004DA000`）。
- manual 11 行：`apps/age-engine/generated/manual.tsv`（过滤 `func_ea == 0x004DA000`）。
- 生成函数：`apps/age-engine/generated/functions_12.cpp`（`// 0x004DA000` 起；约 17084 行；11 个 `MANUAL @` 分布在约 17916..18889 行）。
- `.lst`：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`（`sub_4DA000` 约 358746..360041 行；spot 行号见 §2 表；行号仅定位）。
- 代码定位（行号仅定位）：
  - `Lowerer::plan_frame_usage`：`lower.cpp:3583`（clean：`3640`、frame_buffer_mode_：`3700-3707`、promoted：`3760`）。
  - `Lowerer::plan_memory`：`lower.cpp:9624`（LEA gate：`9675-9698`；非 LEA indexed：`9869-9885`）。
  - `Lowerer::plan_x87_memory`：`lower.cpp:10085`（indexed：`10263-10274`）。
  - `is_indexed_frame_form`：`lower.cpp:3863`；`frame_indexed_offset_expr`：`:3898`；运行时 `age_engine_generated_runtime.hpp:253`。
  - `uses_dyn_alloca_16_` 置位：`structural_analysis` `lower.cpp:4581-4593`；发射：`emit_body` `22635-22664`、`run` `23453-23476`。
  - 守卫契约：`tests/body_emit_guard.cpp` 的 `guard_frame_indexed_buffer`（`12051`）、`guard_frame_indexed_lea`（`12500`）；`x87` indexed H4 在 `12147-12173`。
  - `.lst` collapsed 证据：`__call_reportfault` 约 383665 行（定位用）。
- 统计：`node apps/age-engine/scripts/manual_stats.mjs --reason arg_address_taken --top 20`、`--reason frame_indexed --top 20`（2026-12-28 读数）。
