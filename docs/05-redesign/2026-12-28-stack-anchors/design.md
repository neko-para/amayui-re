# 统一 ESP/EBP 帧寻址模型（只读设计，不实现）

> 归档说明（2026-12-28）：本文是设计原稿（基线 `72ea8fd8`）；`design-review.md` 指出的阻断级事实/边界问题已由父级裁决收敛为实现边界（Stage A+B+有限 C）。最终实现与三轮复审见同目录 `impl-review.md` 及提交 `415922db`、`9bca747d`、`4c73e60b`、`c14d2f7c`。原稿保留供追溯，**不直接作为实现口径**。

- 工作树：`E:\Projects\amayui-re`（main），HEAD `72ea8fd8`；读数日期 2026-12-28。
- 范围：只读设计；未改 tracked 文件、未 build、未 commit、未跑写盘测试。
- 锚点：语义/二进制结论锚 **EA**（`0x00xxxxxx`），代码结论锚 **函数/数据结构名**。本文中的 `lower.cpp` / `.lst` / `generated/` 行号都只作定位，不是锚。
- 背景：用户 2026-12-28 裁决 —— 不采纳「只豁免 `fstp [esp+disp]` / ESP 写形状」的路线 A；要求把 ESP/EBP 都当作**维护计算出来的地址**，做统一帧寻址模型。本文是下一版设计。

---

## 0. 结论摘要

1. **现在为什么退化**：`plan_frame_usage()` 用**寄存器身份**当代理判据：任何 `base_esp || index_esp`、裸 EBP 读、`index_ebp`、非 fuzzy 的 EBX、`Call/Jmp` 的 `[ebp-d]` 等一律 `clean=false`，而 `frame_buffer_mode_` 只有在 `clean == true` 时才打开。`fstp [esp+disp]` 只是因为 base 是 ESP 而恰好落进这条规则；**不是地址不可计算**。
2. **ESP 确实已经被维护**，但分散在四套互不引用的模型里：`analyze_esp_depth` 的 entry-ESP 绝对 delta（**在 `plan_frame_usage` 之后**才跑）、`analyze_esp_slot_addrs` 的 `DynState`（`ESP = dyn_esp + delta`，只在 `uses_dyn_alloca_16_` 下，且在 `plan_frame_usage` 之前）、`compute_pending_flow` 的 pending 栈槽列表（**在 `check_instruction` 之后**）、`structural_analysis` 的 reserve/EspSlot 块模式。`plan_frame_usage` 在它们能提供证据之前就做了"看 register 就退化"的决定；而 `plan_memory`/`plan_x87_memory` 又把 EBP 分支（frame image/arg）和 ESP 分支（pending/arg/fail）写成两套不同能力。
3. **不是语义不可算，是模型/分析时序/表示不统一**。对 `sub_4DA000`，`DynState` 在 `plan_frame_usage` 之前就已有 `ESP = dyn_esp + delta`；5 处 `fstp [esp+disp]` 在 lowering 阶段本来就被成功降成 pending/reserve 调用实参（生成物有 `p4`/`prw_...`/`pr_...`，无 MANUAL）。只是帧规划器不查这些证据，看到 `base_esp` 就拒绝整个函数，进而连累 7 个 `lea`/4 个 `fld` 的局部数组索引。
4. **统一模型要点**：
   - 把栈描述为一个**坐标系**：每个指令点有一个 `StackRelation`（`ESP = anchor + delta`，anchor ∈ {EBP/frame_base, ENTRY_ESP, DYN_ESP, unknown}）；对任何操作数计算 `coordinate = anchor_offset(base) + disp + index*scale`；index 保留为动态项。
   - **EBP 与 ESP 都是 anchor**：EBP anchor 指向静态帧区 `[EBP-D, EBP)` 与 arg 区 `[EBP+8,…)`；ESP anchor 指向当前栈槽区（pending 调用实参/临时槽）；两者经已知 relation 可互相折算。`fstp [esp+disp]` 只是"ESP anchor 指向 pending 栈槽"，与 `mov [ebp-d]` "EBP anchor 指向 frame 槽"同级，不按 mnemonic/写形状特判。
   - 每个栈访问解析到四类之一：**Frame(offset[,index])**→`FrameLocal`/`FrameIndexed`+`frame_buf`；**Arg(offset)**→`StackParam`/argN；**Pending(slot[,index])**→现有 pending/reserve/reuse 符号槽（C++ 局部或 materialized 栈槽）；**Dynamic(addr)**（动态 alloca 区域，可 runtime bounds-check）；其余**fail-closed**。
   - 帧镜像（frame image）与 pending 栈槽表**共存**：帧规划不再因存在 ESP-relative 访问而关 `frame_buffer_mode_`。只有"地址本身不可证明"的访问按该指令 fail-closed，不拖累其它局部访问。
   - 发射端统一为**单一 frame storage**：小帧且无动态 alloca → arena host-stack `frame_buf[D]`；`uses_dyn_alloca_16_` 或大帧 → 一次 `rt::FrameScope(D)` + `frame_buf = rt::frame_buf_ptr(D)` + `dyn_esp`；EBP 值表达式统一为 `rt::addr32(frame_buf + D)`（或等价 anchor helper），不再依赖 `rt::frame_base()` 文本替换，也不允许重复声明 `frame_buf`。
5. **对 `sub_4DA000`**：D=0x7F40；5 个 `fstp` 走 pending 槽（仍以 typed call 实参发射，语义不变）；`__alloca_probe_16` 产生 `dyn_esp`（动态 anchor）；7 个 `lea`/4 个 `fld` 按 `frame_indexed_offset(0x7f40, idx, normalized_disp, scale, width)` 走单帧镜像。预计 11 个 manual spot 消失、status 变 `emitted_auto`（实现后重生成复核，见 §5/§6）。
6. **对 `esp_relative` 25 spot 不要抱"全部顺手解决"的预期**：统一模型只去掉"base 是 ESP 就退化"的类别判断；这些 spot 中不少的真实阻塞是调用 ABI/间接调用签名/待定栈（如 0x004D6810..0x004D6A70 的 `call edx` 与未知双精度栈参数）、其它 reason（`frame_modified`/`push_surplus`/`callee_abi_unsupported`）或函数体在 `.lst` 中 collapsed。它们应保持 fail-closed 或转成更准确的 call-args/未知 anchor reason，而不是为了降行数被放行。
7. **与路线 A 的差异**：路线 A 是"在 plan_frame_usage 里对特定操作数形状开豁免"。本设计是对**地址来源、anchor、区域、分析时序**做统一，不针对 x87 或 ESP 写；新模型下普通 `mov [esp+disp],reg`、`fld [esp+disp]`、`lea [esp+disp]` 与 `fstp` 走同一条解析路径。
8. **既有"non-clean stays manual"守卫**：其不变量应保留为"**地址无法解析/区域不可证明 ⇒ manual**"。用**裸 EBP 读 / ESP base**当负例的少数守卫夹具必须更新（它们把"寄存器身份"当代理，而新模型把 EBP/ESP 变成合法 anchor），具体见 §3.8；用真正不可证明负例（未知 ESP 写、未知调用效果、ESP 作 index、段前缀/越界/跨区宽度/悬空 pending 地址）的守卫必须继续绿，且应补新的负例。

---

## 1. 现状：为什么退化

### 1.1 `plan_frame_usage()` 的现行判据（定位用：`lower.cpp:3583` 起）

循环非 structural 指令的每个操作数：

| 条件 | 现状动作 | 备注 |
|---|---|---|
| Reg 操作数 `gpr_parent(reg)==5`（裸 EBP 值读） | `clean = false` | 即便 `read_reg` 对 EBP 返回 `rt::frame_base()`，frame_buf 模式也不允许 |
| `mem.address_width_bits != 32` | `clean = false` | 真不支持 |
| `base_esp || index_esp` | `clean = false` | **本次要取消的代理判据** |
| `index_ebp` | `clean = false` | EBP 当 index |
| `index_ebx` / fuzzy 下 `base_ebx && (has_index || disp<8)` | `clean = false`；非 fuzzy 的 EBX 直接不参与/不支持 | fuzzy_sp 专用 |
| `base_ebp && mem.has_index` | 仅当 `is_indexed_frame_form()` 成立才 `has_indexed_frame_access=true`，否则 `clean=false` | 11 个 spot 的形态全部满足 `is_indexed_frame_form`；它们是被 `frame_buffer_mode_` 门拦住的 |
| 固定 `[ebp-d]` 访问 | 计 `A`/`lea_offsets`；宽度非法、`disp+bytes>0` 等 `clean=false` | 帧区间与 LEA 来源 |
| `insn.op==Call/Jmp` 的固定 `[ebp-d]` 内存操作数 | `clean = false` | 例如 `0x004E3BE0` 的 `call [ebp+var_440]`（EA 锚） |
| 帧大小 | `frame_bytes_ = round_up_16(max(P, A))`，`P` 来自 `compute_frame_depth`（结构 push/sub esp + 静态 `__alloca_probe` 的 probe bytes） | 见 `lower.cpp:3441` 附近、`3490-3501` |

然后：

```
if (clean && frame_bytes_ > 0 && (!lea_offsets.empty() || has_indexed_frame_access))
    frame_buffer_mode_ = true;
```

否则 return；`promoted_locals_` 也只允许在 `clean` 下走（`lower.cpp:3760` 起）。

### 1.2 时序与"已有证据没被用上"

`Lowerer::run()` 的调用顺序（定位用）：

1. `structural_analysis()`（约 23211）：prologue、静态 `__alloca_probe` 帧深度、`classify_arg_reserve` 的 reserve 槽、结构 push/pop、fuzzy prologue 匹配。
2. `analyze_esp_slot_addrs()`（约 23223）：**这是唯一在 `plan_frame_usage` 之前运行的 ESP 维护**；其中 `if (uses_dyn_alloca_16_)` 的 `DynState` 对 CFG 做数据流，维护 `ESP = dyn_esp + delta`，并记录 `mov reg,esp` / `mov [ebp-d],esp` 等读取到 `dyn_esp_read_insns_`（其发射映射见 `lower.cpp` 约 21508-21533）。除此之外，它只识别 `sub esp,N` 的 EspSlot 候选。
3. `plan_frame_usage()`（约 23229）：**就是在这里被 `base_esp` 判 non-clean**。此时既没有 `esp_delta_before_`（尚未计算），也没有 `pending_`（尚未计算）。
4. `plan_packed_stack_args()`，随后把 `esp_slot_allocs_` 的 `frame_neg_offset` 从 `frame_bytes_` 往下续（约 23231-23266）。
5. `analyze_esp_depth()`（约 23268）：CFG 数据流算出 `esp_delta_before_[i]`/`esp_delta_known_[]`（entry-ESP 相对），以及 `esp_depth_active_`。模型：push/pop、`sub/add esp`、`call` 的 `callee_stack_effect`（已知则加 `words*4`）、leave/ret/未知栈效果/写 ESP 变未知；**不显式包含静态 `__alloca_probe` 的 probe allocation**（`mov eax,imm; call __alloca_probe` 的结构帧分配只记录在 `compute_frame_depth` 的 `P` 里），也不表示 `dyn_esp` anchor。
6. `check_instruction()` 循环（约 23269-23272）：调用 `plan_memory`/`plan_x87_memory` 做 instruction-level 的 `manual_pre` 标记。此时 `emit_active_ == false`、`pending_` 基本为空；对 pending 候选使用 `!emit_active_` 的乐观分支（`esp_relative_pending_write_shape`/`reserve_pending_slot_info` 等形态判据）。
7. `analyze_indirect_targets()`、`analyze_flags()`。
8. `compute_pending_flow()`（约 23276）：维护 `pending_in_/out_`、`pending_` 的 `PendingRef` 栈；依赖 `states_[i].manual_pre`、`reserve_slots`、`esp_slot_by_sub_`、`esp_delta_*` 等。
9. `analyze_indirect_calls()`、`analyze_x87_heights()`、…、`emit_body()`（约 23317）；发射时 `emit_active_=true`，`pending_` 已可用，`plan_memory`/`plan_x87_memory` 再做一次真正的 PendingSlot/Frame* 判定。
10. `scan_frame_usage()` + 最终 frame 声明（约 23453-23476）：`uses_dyn_alloca_16_` 时发 `rt::FrameScope(frame_usage.frame_bytes)` 与 `dyn_esp`；非 dyn 且 body 使用 `rt::frame_base()` 时发 host `frame_buf[]` 并把 body 中的 `rt::frame_base()` 文本替换成 `rt::addr32(frame_buf + N)`；若 `frame_buffer_mode_` 且大帧则在 `emit_body` 里已经发过 `FrameScope+frame_buf_ptr`（见下 §2 第 6 条，存在两边各发一次的组合风险）。

**结论**：`plan_frame_usage` 在 ESP 证据生产**之前**运行；它唯一能看到的 ESP 事实是 `DynState`，却没有使用；ESP 退化是设计上把"是否 frame image"与寄存器名绑定，而不是语义不可计算。

### 1.3 对 `sub_4DA000` 的具体表现（复核自上一版报告）

- 5 处 `fstp [esp+disp]`（EA：`0x004DA440`、`0x004DA47D`、`0x004DA576`、`0x004DA5B3`、`0x004DA5EF`）经 lowering 已经成功变成 typed call 实参/pending reserve 槽（生成物 `p4`/`prw_004DA47D_0`/`pr_004DA573_0..1` 等），没有 MANUAL。它们只因为 `base_esp` 把 `clean` 置 false。
- `0x004DA023 call __alloca_probe_16`（目标 `0x004EEB20`）置 `uses_dyn_alloca_16_`，生成物有 `dyn_esp = frame_scope.alloca_16(eax)` 与 `rt::FrameScope frame_scope(0x00007f40u)`，无 `frame_buf`。
- 7 个 `lea`/4 个 `fld`（EA 见上一版报告 §2）全部是 `[ebp+reg*scale+负disp]` 的局部数组（v119）索引，全部满足 `is_indexed_frame_form`，但 `frame_buffer_mode_` 为 false，于是 LEA 落 `ArgAddressTaken` 兜底、x87 落 `FrameIndexed`。
- 该函数 D=0x7F40（最深固定 qword 访问 `[ebp+var_7F34]` 使 `A>=0x7F34`，`round_up_16→0x7F40`；prologue 静态 probe 0x7F34 + 3 个保存 push 也给出 0x7F40）。

### 1.4 真正不可计算 / 不能放行的情形（必须 fail-closed）

以下不是"寄存器身份"问题，而是地址/语义确实不可证，统一模型也必须保持 fail-closed（详细清单见 §3.9）：

- ESP 的值被未知来源改写：`mov esp, [mem]`、`pop esp`、任意 `mov/lea` 给 esp、未知 `callee` 的栈清理效果、间接调用（`cleanup`/参数宽度/个数未证实）、未建模栈效果、`leave`、数据流不收敛；EhEbp 的 helper prologue 若 EBP/ESP 关系未被显式建立；`__alloca_probe_8` 等未纳入的 alloca 形式。
- **ESP 或 EBP 作为 index**（`[reg + esp*scale]` / `[reg + ebp*scale]`，除非线性归一化成 base+disp），非 32 位地址宽度，FS/GS override；`disp` 溢出/落在 32-bit 范围外；宽度跨越区域边界（如 `[ebp-2]` 读 dword）。
- 动态 alloca 之后，ESP 指向运行时大小区域：若地址不在"已符号化维护的 pending 槽"里，且没有对该动态区域做 runtime bounds 证明，则不可静态判定 → fail。
- 被取地址却未 materialize 的 pending 槽（push/reserve 槽只有 C++ 局部符号值，没有 guest 地址）；或栈槽地址逃逸到调用/内存。
- 栈参数/调用 ABI 不确认：间接调用的栈参数量、`call_args_missing/mismatch/unconsumed`、跨基本块栈槽状态合并冲突。
- frameless 函数若没有建立"entry-ESP 为 anchor"的局部存储模型（现有 frameless 只识别 entry-ESP 之上的声明参数）、fuzzy_sp/EBX 别名未推广前。
- 进入不可达 SEH funclet / 识别外 prologue 的栈访问仍需按原有 fail-closed 处理。

---

## 2. 现有 ESP 维护机制盘点

> 阶段按 `Lowerer::run()` 的调用顺序；能否在 `plan_frame_usage`/帧寻址阶段复用 = 数据/结论是否在该阶段已可用，以及是否需要改造。行号仅定位。

| # | 机制 / 字段 / 函数 | 阶段 | 维护什么 | 可否复用 / 用途 | 不一致点 |
|---|---|---|---|---|---|
| 1 | `structural_analysis()`、`compute_frame_depth()`、`classify_arg_reserve()`、`InsnState::{reserve_slots,reserve_owner,reserve_push_bytes,has_reserve_alias,reserve_alias_reg,reserve_alias_push_bytes}`、`prologue_frame_depth_` | 约 23211，**在 plan_frame_usage 之前** | 识别 prologue/epilogue；静态 `__alloca_probe` 的 probe bytes 计入 `P`；对 `sub esp,N` 的"全槽写→到 call"精确形态登记为 reserve 槽（`pr_...` C++ 局部）；保存 push/pop 配对；fuzzy prologue | reserve 槽是 pending 实参的一种；probe 深度是 ESP↔EBP 换算必需的常量；`states_` 的 reserve/结构信息可被统一关系 pass 使用 | reserve 是块内模式匹配，非通用坐标；`comp_frame_depth` 只算 P，不产出逐指令 ESP 关系；reserve 槽不是 guest 内存；`esp_slot_allocs_` 的地址基准依赖 plan 之后才确定的 `frame_bytes_` |
| 2 | `analyze_esp_slot_addrs()` 的 `DynState` / `simulate_dyn_block()`（`uses_dyn_alloca_16_` 分支）、`dyn_esp_read_insns_` | 约 23223，**在 plan_frame_usage 之前** | CFG 数据流维护 `ESP = dyn_esp + delta`（0=未访问、1=active、2=unknown）；`call __alloca_probe_16`（目标 EA `0x004EEB20`）把状态切到 active+0；处理 push/pop/`sub/add esp`/已知 call 效果；记录 `mov reg,esp`、`mov [ebp-d],esp` 的 delta | 已给出"动态 anchor + 静态 delta"结论；可推广成所有 ESP-relative 的第三 anchor 关系；`dyn_esp_read_insns_` 是 anchor 值 materialization 的先例 | 只在 `uses_dyn_alloca_16_` 时启用；不覆盖静态 `__alloca_probe`；只记录特定 mov 读，不记录所有 ESP-relative mem 操作数；与 `analyze_esp_depth` 完全分离（一个相对 entry 的 ESP，一个相对 dyn_esp） |
| 3 | `esp_slot_allocs_` / `EspSlotAlloc` / `esp_slot_by_sub_` / `esp_slot_by_mov_` / `append_esp_slot_refs()` / `materialize_esp_slots()` / `pending_ref_from_ref(EspSlot)` / `pending_entry_value_expr()` | 候选在 23223，`frame_neg_offset` 在 23231-23266，pending 引用在 pending flow/发射 | 把非 reserve 的 `sub esp,N`（以及 `mov reg,esp` 别名）当作栈槽；slot 值的 guest 地址形如 `(rt::frame_base() + frame_neg_offset) + slot*4`；`is_addr_slot=true`，读写经 `rt::rd32/wr32`；`frame_neg_offset` 从 `frame_bytes_` 依次往下追加 | 证明"ESP 分配的栈内存可以映射到 frame 镜像的 guest 地址"；可作为 frame image 的 EspSlot 区域；`materialize_esp_slots`/`pending_entry_value_expr` 是统一"符号槽 vs 内存槽"的现成胶水 | `frame_neg_offset` 基准是 `frame_bytes_`（固定 EBP 帧底），不是分配点当时的真实 ESP 坐标；与 `uses_dyn_alloca_16_` 的 dyn 区域关系不应/不能混算；`pending_ref(EspSlot)` 没有 `depth` 字段；它与 reserve 的分类边界（`classify_arg_reserve` 成功与否）是模式化的，不是统一坐标 |
| 4 | `analyze_esp_depth()` / `DepthState` / `esp_delta_before_` / `esp_delta_known_` / `esp_depth_active_` | 约 23268，**在 plan_frame_usage 之后** | 逐指令的 `ESP - ENTRY_ESP` 绝对 delta（CFG 三值格）；push/pop、`sub/add esp`、call 的已证栈效果；leave/ret/unmodeled/写 ESP 变 top；用 `esp_delta_before_` 写 pending entry 的 `depth` | 这是"静态 ESP 坐标"的核心；可移到 frame plan 之前并作为统一 `StackRelation` 的静态分支；`PendingEntry/PendingRef::depth` 可直接转成 EBP 坐标 | **过晚**；不显式计入静态 `__alloca_probe` 的 probe bytes；遇到 dynamic alloca/未知 call 效果即 unknown；`classify_esp_stack_arg/classify_esp_x87_stack_arg` 只对 `Frameless` 启用（`9311/9353`），对 framed 函数完全没用上；只存 entry-ESP 相对，不表达 anchor 类型 |
| 5 | `compute_pending_flow()` / `simulate_pending()` / `PendingEntry` / `PendingRef{Kind::Push,Phi,Reserve,Reuse,EspSlot}` / `pending_in_/out_` / `retired_*` / `cleanup_slot` | 约 23276，**在 check_instruction 之后**；发射时 `pending_` | 以当前 ESP 为基准的符号栈槽列表；Push 的 `depth = esp_delta_before[push]-4`；Reserve 用 `esp_delta_before[sub]-bytes+4*slot`；支持跨块 Phi 合并、caller-cleanup residual（Reuse）、callee-cleanup 弹栈、直接/间接 call 门控与调用参数消费 | 它已经是"pending 调用实参槽"的统一载体；把 `depth` 提升为通用坐标即可作为统一解析器的符号区；`pending_entry_value_expr`/`is_addr_slot` 已处理"符号值 vs 内存槽" | 运行在 frame plan/check 之后；`EspSlot`/`Reuse` 没有（或没有一致地有）`depth`；`depth` 依赖 §4 的 esp delta（可能缺 probe/遇 alloca 变未知）；Reserve/EspSlot 的区分是形状分类；间接调用的 `stack_args` 由 ABI/推断决定，可能与实际栈槽数不一致（见 §3.6 `0x004D6810..`） |
| 6 | `esp_relative_pending_write_shape()` / `esp_pending_relative_slot()` / `reserve_pending_slot_info()` / `esp_pending_alias_info()` / `esp_pending_alias_info` 用的 `esp_delta_*`；`esp_slot_feed` 等 | check/emission 的 `plan_memory`/`plan_x87_memory` | write-only `[esp+disp]` 的形态判据：32/64-bit、x87 64 限制、无 index、disp 4 对齐、seg/FS-GS 限制；`reserve_*` 走块内 owner/slot；`esp_pending_alias_info` 要求绝对 depth 已知 | 作为"该操作数落在 pending 区域"的**早期可判据**（check 阶段 `!emit_active_` 乐观分支已用）；统一解析器在 pending flow 之前可拿它作保守证明 | 与 `pending_` 真实状态分离；大部分只允许 **write-only**（读 pending 槽不支持，除非 frameless 参数/入口）；`EspRelative` 和 `ArgAddressTaken` 被当作多个不同失败的兜底 reason，地址不可证 vs ABI 不匹配混在一起 |
| 7 | `fuzzy_sp_aligned()` / `match_fuzzy_sp_prologue()` / `fuzzy_sp_ebp_setup_idx_` / `fuzzy_sp_arg_buf_off_` / `FuzzyArgBufSlot`、`base_ebx`/`index_ebx` 分支 | prologue 匹配在 `structural_analysis`；`plan_frame_usage` 3610-3756；`plan_memory` 9668-9673、10115-10120；arg buffer 发射约 10877-10960 | 识别一种特殊 prologue：`ebx = esp`（对齐前 ESP 别名）→ 对齐 → 从 `[ebx+4]` 重建 EBP；fuzzy 函数允许 EBX 作为栈基址/索引；把取址的栈参数拷进 `frame_buf` 的 fuzzy arg buffer | 证明"另一个寄存器可以是锚点的别名"；将来把 anchor 别名（寄存器复制传播）统一后可以吸收它 | 只在一种 prologue 形状下把 EBX 当栈基；`clean` 只在 fuzzy 下允许 `base_ebx`；与通用 anchor 关系未连接；arg buffer 是特例发射 |
| 8 | `FrameScope` / `frame_base()` / `frame_buf` / `frame_buf_ptr()` / `alloca_16()` / `dyn_esp` / `scan_frame_usage()` / `emit_body()` 与 `run()` 的 23453-23476 | 发射/运行期 | `FrameScope(frame_bytes)` 在 guest arena 的 frame stack 中划出帧；`alloca_16` 在其下分配并返回底（`dyn_esp`）；`frame_buf_ptr(D)` 返回 `frame_base - D` 并清零；host `frame_buf[D]` 位于 arena host stack（其低 32 位就是 guest EA）；`addr32` 做指针→guest EA；`frame_indexed_offset(D,idx,disp,scale,width)` 做运行时检查 | 这是统一 frame image 的运行时底座：`FrameScope+frame_buf_ptr` 可同时承载固定局部与 alloca 区域；`frame_indexed_offset` 已是统一计数接口 | 两套地址表示：`frame_base()`（FrameScope 模式）vs `addr32(frame_buf + N)`（host buffer 模式）；声明分两处（`emit_body` 与 `run()`），且 `uses_frame` 扫描 + 文本替换会把 anchor 变成隐式；`uses_dyn_alloca_16_` 与非 buffer 路径会跳过 frame_buf，导致"固定局部一个区域、alloca 另一个区域"；`frame_buf_ptr` 会 memset 帧而 FrameScope 路径不 memset；bare EBP 读只能用 `frame_base()` token，和 frame_buf 模式不能共存 |
| 9 | `plan_memory()` / `plan_x87_memory()` / `read_operand()` / `write_memory()` / `read_reg()` / `assign_gpr()` 的地址分类 | check/emission | `MemPlan::Kind`：General/Segment/Absolute/StackParam/FrameLocal/FrameIndexed/StackArg/PendingSlot/EspRelative/…；EBP 分支（固定/索引/参数）与 ESP 分支（frameless 参数/pending/Reserve/EspSlot/Shape/fail）是**完全分开的两段代码**；`read_reg(EBP)`→`rt::frame_base()`，ESP 读多数→`FrameRegisterRead`；ESP/EBP 写→`FrameModified` | 统一解析器应取代这两段；`MemPlan` 的 target kinds 可保留（对外形态从 EBP 还是 ESP 来不重要） | EBP 能进 frame/indexed/arg，ESP 只能进 pending/frameless arg（非 frameless 的 `classify_esp_stack_arg` 直接 return false）；LEA 的 ESP base 直接 `ArgAddressTaken`；`index_ebp`/`base_ebx` 等按寄存器名 fail；`PendingSlot` 读只覆盖已有 pending 值，不覆盖 ESP 读语义 |
| 10 | `frame_check()`（`lower.cpp` 8008，当前无调用点；`FrameModified`/`FrameRegisterRead` 另有 `check_instruction`/`read_reg`/`assign_gpr` 产生） | 早期/check | 曾经定义 stack-base 读/写的 whole-function 失败口径 | 其语义（对 EBP/ESP 写入/未知读）仍是统一模型的 fail-closed 参考 | 与当前 `check_instruction`/`read_reg` 的局部检查重复/不一致；不要把它当现行门 |

> 附：`plan_packed_stack_args()` / `PackedArgSlot` 只负责把声明的栈参数打包成 `packed_args[]` 里的内存镜像（用于 x87 等类型化访问），不是 ESP 关系模型；`fuzzy_sp_arg_buf_off_` 是它的 fuzzy 特例。统一模型可继续使用它们作为"arg 槽 materialization"的发射细节，不需要并进 stack relation。

---

## 3. 统一模型设计

### 3.1 两个（实际上是三个）anchor，而不是按寄存器名分支

定义每个指令点 `i` 的**栈关系**：

```
StackRelation[i] = { anchor, delta }   // 或 Unknown
  ESP_i = anchor_expr(anchor) + delta（32-bit wrap）
```

- 对 StandardEbp：`anchor = EBP` 为主；`EBP = ENTRY_ESP - 4`（`push ebp; mov ebp,esp` 后）。因此 `ESP_i - EBP = esp_delta_before[i] + 4`；`esp_delta_before` 是 `ESP_i - ENTRY_ESP`。
- 对 Frameless：`anchor = ENTRY_ESP`，`ESP_i - ENTRY_ESP = esp_delta_before[i]`；参数区从 `+4` 起（entry ESP 上是返回地址），与现有 `classify_esp_stack_arg` 的 `relative = disp + esp_delta - 4` 一致。
- 对 `uses_dyn_alloca_16_`：`call __alloca_probe_16` 之后 `anchor = DYN_ESP`（值即运行时 `dyn_esp`，`FrameScope::alloca_16` 返回的新 ESP / 区域底），`delta` 从此按 push/pop/`sub/add esp`/已知 call 效果递推；`DynState` 已实现了这个分支（只是没被共享）。
- EhEbp helper prologue：若不能显式建立 EBP 与 entry ESP 的常量关系，则 anchor 取 EBP、delta 仍相对 EBP（EBP 由 helper 设定，但源码级 `[ebp-d]` 可用），ESP 关系可保持 Unknown（ESP-relative 访问 fail-closed）；不要把未证明关系当已知。
- FUZZY：EBX 是"对齐前 ESP"的别名。第一版保留 fuzzy 现有路径；后续可在关系分析里加"寄存器 = anchor + delta"的复制传播，把 EBX 别名归一到 anchor。**第一版不把 fuzzy 当作阻断**，沿用现状。
- `dyn_esp` 值本身是真实 guest 地址（uint32），由 `frame_buf`/`FrameScope` 运行时支撑；`mov reg,esp`  emits `dyn_esp ± delta`（现有 `dyn_esp_read_insns_` 路径），统一后改为通用 anchor 值表达式。

**关键原则**：解析器不直接看"base 是 ESP 还是 EBP"做特殊判断；它接受 **任何已建立 anchor 关系的寄存器基址**（EBP 是固定的 frame anchor；ESP 是当前栈指针 anchor；`dyn_esp` 是动态 anchor；将来 EBX 别名通过复制传播也进入）。当 base 是 EBP 或 ESP 时，先把 base 的 anchor offset 合并进 disp；只有当访问需要跨越 anchor（例如 ESP-form 实际落到 EBP 帧区/arg 区）时才要求两者的 relation 已知。寄存器身份只用于选择 anchor 的语义（EBP=帧顶，ESP=当前栈指针），不用于"是否退化"。

### 3.2 坐标、区域与访存分类

**坐标**（32-bit 按 EBP 或各自 anchor 的 signed 字节偏移）：

- 对 EBP 基准：`coord = disp` + 可选 `index*scale`；负值在帧/栈内，`>=8` 是声明参数区。
- 对 ESP 基准（有 relation `ESP_i = EBP + (esp_delta_i + 4)`）：`coord_ebp = (esp_delta_i + 4) + disp + index*scale`。
- 对 ESP 基准但 relation 未知：仍可把地址视为"当前 ESP 的符号槽" `coord_esp = disp + index*scale`（只有当它能落入当前 pending/栈槽区或已 materialize 的 EspSlot 时才可 lower）。
- 对 DYN_ESP 基准：`coord_dyn = dyn_delta_i + disp + index*scale`；不换算成 EBP（运行时大小未知）；只承认与 pending 槽绑定或（可选）runtime-checked 动态区域访问。
- Frameless 基准：`coord_entry = esp_delta_i + disp + index*scale`；`coord_entry >= 4` 可映射 StackParam（`relative = coord_entry - 4`）；`<4` 只能落栈槽/失败（见 §3.4 扩展）。

**区域表（由 `StackLayout` 统一维护）**：

1. **固定帧镜像**：`[EBP - D, EBP)` 的 `D` 字节。`D` 的来源：prologue/结构栈深度 `P`（含静态 probe，与 `compute_frame_depth` 一致）、所有被解析为帧区/被 materialize 的访问区间的最大深度、以及 **被 materialize 的 ESP 栈槽分配**（例如 EspSlot 的 `sub esp,N`）的深度；`D = round_up_16(max(...))`。固定局部 LEA/索引/直接访问都落此区。
2. **声明参数区**：`[EBP + 8, ... )`（frameless 为 `[ENTRY_ESP + 4, ...)`）；用现有 `find_stack_param_covering`/`StackParam` 语义处理，宽度/跨槽规则不变。
3. **Pending/临时栈槽区（按 ESP anchor）**：由 push、`sub esp,N`（reserve 或 EspSlot）、caller-cleanup residual（Reuse）、Phi 合并等维护的符号栈槽；每个槽有 `(anchor, offset, width)` 坐标。若槽被 materialize 为 guest 内存（`is_addr_slot` / EspSlot），它的内存地址由坐标算出；未 materialize 的槽只有符号值（C++ 局部），不能取 guest 地址（取地址 → fail 或 materialize，见 §3.9）。
4. **动态 alloca 区**：`uses_dyn_alloca_16_` 时 `[dyn_esp, EBP - D)` 的运行时大小区域。第一版只允许"pending 槽绑定"的访问（例如 5 处 `fstp`）；其它动态 ESP 访问（非 pending、非静态坐标）fail-closed。可选的后续版本增加 runtime bounds-check（用 `dyn_esp` 与 EBP-D 做范围判）后下放 raw memory 访问。
5. 其它地址一律 `Unknown`。

> 坐标换算备忘：现有 `PendingEntry/PendingRef::depth` 是槽低地址相对 **ENTRY_ESP** 的字节数（push 为 `esp_delta_before[p]-4`，reserve 为 `esp_delta_before[sub]-bytes+4*slot`）。在 StandardEbp 下换成 **EBP 坐标**要加 4（`EBP = ENTRY_ESP - 4`）；Frameless 则直接是 ENTRY_ESP 坐标。`EspSlot`/`Reuse` 目前没有一致的 `depth`，这是 Stage 3 必须补齐的（且 EspSlot 的旧 `frame_neg_offset` 是按 `frame_bytes_` 基础算的，不是分配点 ESP 坐标）。

**解析结果**（新的共享 `StackAccess`，供 `plan_frame_usage`、`plan_memory`、`plan_x87_memory`、`read_operand`/`write_memory`/LEA 共用）：

- `Frame(offset, width, index?, scale?)`：offset<0、`-D <= offset` 且 `offset+width <= 0` → `FrameLocal`（无 index）或 `FrameIndexed`（有 index，非 ESP/EBP，scale 1/2/4/8；运行时 `frame_indexed_offset` 检查 `[ -D, 0 ]`）。base 是 ESP 时用 `coord_ebp` 的 disp 代入，**同一个 helper、同一个 D**。
- `Arg(offset, width)`：`offset >= 8`（frameless >=4）且由 ABI 声明覆盖 → `StackParam`；与现在 EBP 参数路径同一套宽度/跨槽/未确认规则；ESP 路径复用同一套（**取消 Frameless 限制**，用 `coord_entry` 或 `coord_ebp`）。
- `Pending(slot, width, index?)`：地址落在当前 pending 栈槽/ Reuse/EspSlot 区，按坐标和宽度匹配 → `PendingSlot`；读支持 `pending_entry_value_expr` 的值，写支持 C++ 局部写入或 `is_addr_slot` 的 guest 内存写。若槽地址被 LEA/取址：只有 materialized（`is_addr_slot`/EspSlot）才可，否则拒绝（§3.9）。
- `Dynamic(expr, width)`（可选，第一阶段仅识别不 lower，或对仅 pending 绑定放行）：`dyn_esp + coord_dyn` 的 guest 地址；如需 raw 读写，加 runtime region check。
- `Unsupported`：见 §3.9。

**地址表达式统一**（伪代码）：

```
canonical(insn, mem):
  base_anchor, base_delta =
     EBP  -> (EBP, 0)
     ESP  -> relation(insn)  // (anchor, delta) or Unknown
     EBX(fuzzy) -> (EBX_alias, 0) // 后续阶段；第一版保留 fuzzy 专门路径
     other -> General (走现有 read_address)
  if mem.has_index:
     idx = mem.index
     if idx is ESP or EBP: -> Unsupported (unless scale=1 && !has_base -> 归一化为 base)
  off = base_delta + mem.disp
  if base_anchor == EBP/FramelessAnchor and relation known:
      map off + index*scale over frame/arg regions
  elif base_anchor == DYN_ESP:
      // 先试 pending 槽匹配（ESP相对偏移），否则 Unsupported
  elif base_anchor == ESP && relation Unknown:
      // 作为符号 ESP-anchor 槽：只接受可绑定到 pending/reserve/reuse 的操作数
  ...
```

**关键归一化**：EBP 与 ESP 的差异只体现在 `base_delta` 的来源和 anchor 区域；当 relation 已知时，`[esp+disp+index*scale]` 经 `off = (esp_delta+4)+disp` 变成和 `[ebp+off+index*scale]` 完全同形的 `FrameIndexed`/`FrameLocal`。`frame_indexed_offset(D, index, off, scale, width)` 的参数不变，只是 `off` 可能来自 ESP delta；`frame_buffer_offset` 同理。

### 3.3 帧规划（`plan_frame_usage` 的新职责）

不再把 `clean` 当"是否允许 frame image"的判据。建议拆成两个概念：

- **`frame_image_needed`**：函数 frame_recognized 且有固定局部访问/LEA/索引访问（即需要 `[ebp-d]` 镜像）。**ESP-relative 访问不再使其 false**；ESP 访问的定位分两层：`plan_frame_usage` 阶段只判断"它是否经已知 relation 落进 Frame/Arg 区域"（若是则纳入 D；若 relation 未知则**推迟**，不纳入 D、也不否决 frame image）；到 lowering（`pending_` 可用）时再决定它绑定到 Frame/Arg/Pending 还是 Unsupported，Unsupported 只让该指令 manual。这样 frame planner 不依赖 pending flow 的时序，也不会因 ESP 访问让整函数退化。
- **`promotion_eligible`**（原 `clean` 的少量保留用途）：只有没有取址/LEA/索引/裸 anchor 读、没有需要内存的跨 base 访问等时才允许把小区间提升为 `local_<hex>` 标量（现有 `promoted_locals_` 优化）。这样可保留现有 clean 函数的标量提升代码生成，不会为统一模型把普通函数全改成 frame_buf。

**D 的计算**：
- `D = round_up_16(max(P, A_frame))`，其中 `A_frame` 是所有解析为 `Frame` 的访问（含来自 ESP 的 frame 坐标访问）、固定 LEA、以及被 materialize 的 EspSlot/栈槽分配的最小坐标绝对值；`P` 是现有 prologue/structural depth（**必须保持与 `compute_frame_depth` 相同，含 `mov eax,imm; call __alloca_probe` 的 probe bytes**）。
- pending/Reserve 符号槽**不默认扩 D**（它们是 C++ 局部或符号值；除非 materialized 为 guest 内存）。`EspSlot` 若 materialize 为 guest 内存，其坐标应来自**分配点的 ESP 坐标**（`anchor + delta`），而不是盲目接在 `frame_bytes_` 之后；把它纳入 D 的下界。这是对现行 `frame_neg_offset` 的修正点（见 §4 Stage 3）。
- `uses_dyn_alloca_16_` 时：D 只覆盖静态帧；alloca 区域 `[dyn_esp, EBP-D)` 是运行时大小，**不**进 D；发射用同一个 `FrameScope(D)` 的 `frame_buf = frame_buf_ptr(D)` 同时支撑两者。

**frame image 的启用条件**：`frame_recognized() && (有固定 frame access/LEA/indexed frame access 或 frame_image_needed)`。Unknown 的 ESP 访问不再否决整个函数；它们成为局部 manual（和现有"局部 manual"语义一致）。若实现阶段想先保守，可以保留"存在 Unknown ESP 访问时暂不启用 frame image"作为过渡开关，但**设计目标是不这样做**；最终应按访问而不是按函数退化。

### 3.4 发射统一（不分 frame_buf 模式 / FrameScope 模式）

无论原来的 `frame_buffer_mode_` 与否，都统一为**一个 Frame Storage + 一个 anchor 表达式层**：

- 决定 storage：
  - 小帧（`D <= kMaxFrameBytes`）且 `!uses_dyn_alloca_16_`：`alignas(16) std::uint8_t frame_buf[D] = {};`（arena host stack；低 32 位即 guest EA；见 `arena_stack.h` 的 host stack 约束）。
  - 大帧（`D > kMaxFrameBytes`）或 `uses_dyn_alloca_16_`：**只在唯一一处**发
    ```
    rt::FrameScope frame_scope(D);
    std::uint8_t* const frame_buf = rt::frame_buf_ptr(D); // guest arena, zeroed
    std::uint32_t dyn_esp = 0;                           // if dyn alloca
    ```
    不再让 `emit_body` 与 `run()` 各发一次 `FrameScope`/`frame_buf`。
- 统一 anchor 表达式：
  - EBP 值：`rt::addr32(frame_buf + D)`（host array 与 `frame_buf_ptr` 指向 guest arena 两种都成立；语义即 EBP）。
  - ESP 值（relation 已知）：`anchor(EBP) + (uint32_t)(esp_delta_i + 4)`。
  - `dyn_esp` 值：`dyn_esp`（uint32 guest EA），加 `delta` 用 uint32 wrap。
  - 固定本地写/读：保持 `rt::frame_wr/rd*(frame_buf, D - d, ...)` / `rt::frame_rd*`；LEA：`rt::addr32(&frame_buf[off])`；indexed：`rt::frame_indexed_offset(D, idx, normalized_off, scale, width)`。
  - **不再依赖 `rt::frame_base()` 文本重写**。`read_reg(EBP)` 改为 anchor 表达式而不是 `rt::frame_base()`；EBP/ESP 值读写走 anchor 值表达式或 fail-closed（不能把 ESP/EBP 当普通 C++ 变量）。
  - 保持 `rt::frame_base()` 作为运行期 API 仍可用于 `frame_buf_ptr`/`FrameScope` 内部，但生成体不靠它来寻址。
- 对**已经是 emitted_auto 的普通函数**：目标输出在语义上等价；若现有函数走 host `frame_buf` 且无 anchor 值，输出应逐字节一致（便于回归比对）。可能不同的仅是以前使用 `rt::frame_base()` 的非 buffer 路径（bare EBP/未知栈访问）：它们会变成显式 anchor 表达式或统一 frame image；需要更新对应守卫夹具（`[待核]` 逐例比对）。
- `scan_frame_usage()`（从 body 文本反推 D）应被**规划阶段算出的 D** 取代，或至少只在后端校验用；发射不得再靠扫描字符串决定 frame 大小/是否需要 FrameScope，否则统一模型无法保证 D 与 `frame_indexed_offset` 参数一致。
- 运行时 helper 保持 `frame_indexed_offset`（uint32 包装 + OOB abort）；若引入动态区域 raw 访问，再新增带 region 检查的 helper（`dyn_esp <= addr && addr+width <= EBP-D`），第一版可不加。

### 3.5 `sub_4DA000` 在统一模型下的走查

- **栈关系**：
  - `push ebp; mov ebp,esp` → EBP anchor；`mov eax,0x7F34; call __alloca_probe` → ESP=EBP−0x7F34；`push ebx/esi/edi` → ESP=EBP−0x7F40；`call __alloca_probe_16` → anchor 切到 `DYN_ESP`，delta=0。后续 `push/sub/add esp/call` 由统一 relation 递推；未知 call 效果只影响 absolute ESP 关系，不影响 pending 槽的相对绑定。
- **5 个 `fstp [esp+disp]`**：EA `0x004DA440`、`0x004DA47D`、`0x004DA576`、`0x004DA5B3`、`0x004DA5EF`。统一 resolver 把它们解析为 ESP anchor 指向的 **Pending/Reserve 栈槽**：前两个是对 `0x004DA41F push ecx` 槽的覆写 / caller-cleanup residual reuse（现有 `esp_pending_relative_slot`/`prw_004DA47D_0`），后三个是 `sub esp,8` reserve block（`pr_004DA573_0..1`/`pr_004DA5A8_0..1`/`pr_004DA5E4_0..1`）。它们继续以 typed call 实参发射（不 materialize 成 guest 内存，因为没有被取址/未被其它指令寻址）；**不再令 `frame_buffer_mode_` 失败**。如果将来实现把 Reserve 槽也纳入 frame image，它们会变成 `frame_buf` 里带坐标的槽，发射等价但无必要。
- **`__alloca_probe_16`**：`0x004DA023 call 0x004EEB20` 使关系切到 `DYN_ESP`，发射 `dyn_esp = frame_scope.alloca_16(eax)`；`0x004DA028 mov [ebp+var_7EF4], esp` 的 ESP 读经 `dyn_esp_read_insns_` 用统一 anchor 值表达式 `dyn_esp + 0` 写入 `frame_buf` 的 `D - 0x7EF4` 处（偏移 0x4C）。
- **7 个 `lea` / 4 个 `fld`**：全部为 EBP anchor、负坐标的局部数组索引；D=0x7F40；解析为 `FrameIndexed`。LEA 发射 `rt::addr32(&frame_buf[rt::frame_indexed_offset(0x00007f40u, idx, disp, scale, 0)])`（如 `0x004DA6CE`: `idx=ecx`, `disp=0xffff81f8u(-0x7E08)`, `scale=1`; `0x004DA7D5`: `idx=edx`, `disp=0xffff811cu(-0x7EE4)`, `scale=4`）；`fld` 走 `rt::frame_rd32(frame_buf, rt::frame_indexed_offset(...width=4...))` + `bit_cast<float>`（现有 `lower_x87` 路径）。
- **发射形态**：`rt::FrameScope frame_scope(0x7F40); std::uint8_t* const frame_buf = rt::frame_buf_ptr(0x7F40); std::uint32_t dyn_esp = 0;` 只出现一次；`frame_buf` 地址范围 `[EBP-0x7F40, EBP)`，alloca 区 `[dyn_esp, EBP-0x7F40)`；固定局部与索引访问都在 frame_buf；5 个 fstp 的参数/局部槽不占 guest 内存。生成物不再有 `rt::frame_base() + offset` 的 fixed 访问。
- **状态预期**：11 个 manual spot 消失，status → `emitted_auto`（无其它 manifest blocker；实现后重生成验证）。

### 3.6 对 `esp_relative` 25 spot 及其它 `clean=false` 条件的影响

**口径/读数**：`node apps/age-engine/scripts/manual_stats.mjs --reason esp_relative --top 20`；`manual.tsv` 过滤。2026-12-28 快照：

- `esp_relative`：**25 spot / 17 函数**；form：`fstp(m_esp32)`×2（`0x00418340`、`0x004E6C40`）、`fstp(m_esp64)`×8（`0x004734F0`、`0x004B5500`、`0x004D6810`、`0x004D68F0`、`0x004D6970`、`0x004D69F0`、`0x004D6A70`、`0x004E51F0`）、`mov(r32,m_esp32)`×7（`0x004F2795` 1 条，`0x00506016` 1 条，`0x0050607B` 1 条，`0x005068F0` 4 条）、`mov(m_esp32,r32)`×1（`0x004E7480`）、`mov(m_esp16,r16)`×1（`0x004F2795`）、`fldcw(m_esp16)`×1（`0x004F2795`，其 `.lst` 是 COLLAPSED）、`bts/bt(m_esp32,r32)`×4（`0x004F7C70`/`0x004F9AB0`）、`push(m_esp32)`×1（`0x0050607B`）。只含 `esp_relative` 一个 reason 的函数有 6 个：`0x004D6810`、`0x004D68F0`、`0x004D6970`、`0x004D69F0`、`0x004D6A70`、`0x004F2795`。
- 其余 11 个函数带 `call_arg_missing/call_args_mismatch/esp_relative`、`frame_modified`、`push_surplus`、`callee_abi_unsupported`、`push_cross_block`、`flag_prev_no_produce`、`atomic_op`、`call_args_unconsumed`、`unknown_target` 等之一或多个（见上一版报告 §6 表）。

**哪些会被统一模型顺带解决（按语义，不按行数）**：
- 若某 ESP-relative 操作数的 stack relation 已知（或为稳定的 ESP anchor 符号槽）且它绑定到合法的 **Frame/Arg/Pending** 区域，则地址部分被解决；例如：
  - 框内 `mov [esp+disp],r32` / `mov r32,[esp+disp]` / `bt/bts [esp+disp]` / `fldcw [esp+disp]` / `lea [esp+disp]`（若坐标落在 frame/arg 或已 materialize 槽）会走与 EBP 相同的 `FrameLocal/FrameIndexed/StackParam`；
  - 写入后即被调用的 pending 栈槽（若调用 ABI 能证实消费）可以通过统一 pending 槽模型 lower。
- **不会自动解决 / 仍 fail-closed**：
  - `sub_4DA000` 之外的 10 个 `fstp`：多数所属函数已有其它原因；`0x004D6810..0x004D6A70` 的 5 个只用 `fstp` 写一个 double 给 **间接调用 `call edx`**（COM vtable 推断签名），生成物里没有该 `sub esp,8` 对应的 `pr_...` reserve 局部、`fstp` 是 manual，call 只消费 `p1=esi` 一个参数；这属于 **间接调用签名/栈参数量未证实**，统一地址模型不应凭栈形状就放行，预期改为/保留在 `call_args_mismatch`/未知间接签名类 fail-closed。这 5 个函数即使地址可算也不会自动 `emitted_auto`（除非同时证实间接调用 ABI）。
  - `__load_CW`（`0x004F2795`，`.lst` collapsed）是 3 个 `esp` 相对 `mov/fldcw` 的小 helper；在缺乏其真实 prologue/collapsed 体复核、且 `abi=manual` 的情况下，第一版不应承诺修好；如果它是 frameless/无帧局部，需要单独的 frameless ESP-local 模型，否则保持 manual。
  - `_strcspn`/`_strpbrk` 的 `bt/bts`：还带 `push_cross_block=8`、`flag_prev_no_produce=1`；即使地址 lower，仍 manual。
  - SEH 类函数（`0x00506016`、`0x0050607B`、`0x005068F0`）：带 `frame_modified`、`callee_abi_unsupported`、`push_surplus`、`call_args_unconsumed` 等，仍 manual；`push(m_esp32)` 还需要 push 内存操作数的完整坐标模型（待核）。
  - 任何 "ESP 被未知改写/未知间接调用效果后" 的访问仍 fail-closed。
  - 任何 "被取地址但未 materialize 的 pending 槽" 仍 fail-closed。
- 因此：**不要把 `esp_relative` 25 spot 的消失当作目标**；统一模型只取消 "base_esp 就 non-clean" 这一类别性障碍，真实 ABI/pending/未知关系继续 fail-closed。

**其它 `clean=false` 条件（同快照读数，命令 `manual_stats.mjs --reason ...`）**：
- `arg_address_taken`：20 spot / 11 函数；16 条 `lea(r32,m_ebp_idx32)` 在 7 个函数（含本函数 7 条）；3 条 `lea(r32,m_esp32)` 在 3 个 alloca helper（真栈地址材料化）；1 条 `lea(r32,m_ebp32)` 在 `__call_reportfault`（`.lst` collapsed）。统一模型下：
  - 16 条 indexed LEA 若对应 EBP anchor frame offset，走 FrameIndexed（无论原先 clean 与否），大概率可降；
  - 3 条 alloca-probe `m_esp32` 是 helper 的真实栈地址物化：它们不是局部数组语义；即使 anchor 可算，是否 lower 需专门确认（且这些函数本身有 atomic_op/pop_without_push/frame_register_read 等其它 reason），第一版保持 fail-closed；1 条 `__call_reportfault` 同样保持。
- `frame_indexed`：18 spot / 7 函数（`fld(m_ebp_idx32)` 4/1=本函数；`cmp/inc/add/mov` 等其余）；EBP-anchor 的合法 indexed 形态可走统一 FrameIndexed；但 4 个函数带 `flag_prev_no_produce`、`0x004E3BE0` 带 `call [ebp+var_440]`（见下）等仍 manual。
- `frame_register_read`：23 spot / 14 函数（8 个单 reason）：EBP 读在 frameless 之外也会因 anchor 表达式能 materialize 而可能 lower；ESP 读在 relation 已知（或 dyn_esp 映射）时可 lower；未知 relation、frameless 缺少 anchor 模型的仍 manual。不要把 23 条都当可解。
- `frame_modified`：13 spot / 9 函数（4 个单 reason）：读 ESP/EBP 与写不同；**写 ESP/EBP**（`mov esp,ebp` 等恢复/任意修改）仍按 `FrameModified`/`FrameRegisterRead` fail-closed（除非后续专门建模识别 epilogue）；不要把 `clean` 放宽扩张到写 stack-base。
- `frame_slot_unknown`：12 spot / 9 函数（4 个单 reason）：越界/跨 EBP/未声明参数仍是真失败，保持。
- `Call/Jmp` 带 `[ebp-d]`（如 `0x004E3BE0` 的 `call [ebp+var_440]`）：现行 `plan_frame_usage` 将其 `clean=false`；统一 frame image 下 `[ebp-d]` 读取本身应是 `FrameLocal`，但 call-through-memory 的 lowering 需确认（`read_operand` 在 frame image 下能读，`Lowerer` 间接调用计划可能也支持）。第一版可保留该条件为 fail-closed，作为后续单独项；不要顺带放宽。
- fuzzy/EBX、EhEbp helper prologue、frameless：第一版保持现有专门路径/行为，不删除既有 `clean` 判断之外的保守限制。

### 3.7 为什么这不是"特判"、与路线 A 的差异

| | 路线 A（不采纳） | 本设计 |
|---|---|---|
| 判据 | 在 `plan_frame_usage` 中对 `esp_relative_pending_write_shape`/`fstp`/ESP 写形状做例外 | 以 address provenance + anchor relation + region 分类为准；形状只用于证明"进入 pending 区/消费"或"形状合法"，不是 x87/ESP 例外 |
| 对普通 `mov [esp+disp],r32` | 仍 non-clean（除非另外豁免） | 走同一 resolver；关系已知且落在 frame/arg → 与 `[ebp+disp]` 同 lower；落在 pending → PendingSlot |
| 对 bare EBP 读 / ESP base LEA | 仍保留 `clean=false`（未改） | anchor 值 materialization / 坐标归一化后按同一 region 规则 lower 或 fail-closed |
| 根因层 | 缓解症状（让 5 个 fstp 不再拖累 frame mode） | 去掉"寄存器身份"判据，统一 `StackRelation` + `StackAccess` + frame storage/emission |
| 风险面 | 看似小但把"ESP 写形状"变成永久特例，后续每个 ESP 形态都要再加一行 | 改动面大，但新增的形态（GP/x87/LEA/bitop）自动适用；风险集中在关系分析与发射统一，需用守卫钉住 fail-closed 边界 |

### 3.8 既有"non-clean stays manual"守卫：哪些保留、哪些需要更新

**必须保留的守卫原则**：无法证明地址/区域 → manual（不因"统一"而把未知 ESP、越界、ESP 作 index、段前缀、跨区宽度、间接调用签名未知、pending 被取址等放行）。这些负例继续要有守卫。

**因使用"寄存器身份"作负例而需更新/替换的夹具**（具体守卫名）：
1. `guard_frame_indexed_buffer()`（`tests/body_emit_guard.cpp`）中的 **H5 "frame indexed non-clean"**：夹具以 `mov eax, ebp`（裸 EBP 读）制造 non-clean，期望 `FrameIndexed` 保持 manual。统一模型把裸 EBP 读变成合法 anchor 值（`rt::addr32(frame_buf + D)`），该 indexed 访问应 lower。理由：裸 EBP 不是语义不可证，而是旧 emission 不能表示 anchor 值。更新方式：把该负例替换成真正不可证（例如 ESP 被未知寄存器写入/未知 call 后的 `[esp+...]`，或 index 未知 relation），并保留 `FrameIndexed`/fail-closed 断言；或反向更新为期望 lower 并加新负例。
2. `guard_frame_indexed_lea()` 中 **"frame indexed lea non-clean"** 同样用裸 EBP 读 → 应改为新负例；**"frame indexed lea esp base"**（`lea eax,[esp+ecx*4-4]`，prologue `sub esp,0x20`）在新 resolver 下会得到坐标 `EBP - 0x24`，**低于静态帧 D=0x20**，应仍 fail-closed（区域越界），但 reason 可能从 `ArgAddressTaken` 变为 `FrameSlotUnknown`/统一 region 越界 reason；若保留 `ArgAddressTaken` 作为"无法归类的栈相对 LEA"兜底，则需明确该 reason 的新语义并更新断言。不要把它作为"ESP base 永远失败"的守卫——真正失败的是"越出已建模区域"。
3. `guard_frame_scope_emission()` 与 `guard_frame_buffer_layout()` 的 **G3** 等夹具：用裸 EBP 读来强制走 `frame_base()`/FrameScope 非 buffer 路径以检查 frame 大小/声明；统一发射后 anchor 值改由 `rt::addr32(frame_buf + D)` 表示，且 frame storage 单一。**理由是测试的意图（frame 大小/声明位置/LEA 映射）仍有效，但其负例代理和输出字面量要改**；应重写为检查统一 storage/anchor 表达式的语义等价，不要保留"裸 EBP ⇒ FrameScope"的旧结论。`guard_frame_buffer_layout` G1/G2/G4/G4b/G4c/G5/G6 中不依赖 bare EBP 的数值断言（D、offset）应尽量保持不变，以证明 D/offset 未变。
4. `guard_local_promotion()` 及相关注释（约 12250、`bare EBP reads / indexed EBP / ESP-relative keep the frame_base() fallback`）：若保留 `promotion_eligible` 独立于 frame image，则它仍应成立（这些形态不走 promotion）；若统一后允许 promotion 范围变化，需只更新确实改变的期望。建议**保留这一组**作为 promotion 边界守卫，不动其语义；只更新与 frame image 无关的措辞/输出。
5. `guard_x87_helpers()` 的 **"x87 esp memory stays manual"**（无 prologue frameless `fld [esp]`）：entry ESP 的 `[esp]` 是返回地址槽，不是已声明参数/局部；应仍 `EspRelative`（或更精确的 unknown-slot reason）。保留。
6. `guard_s2c_fs_helpers()` 的 fs/gs `[esp+4]`：段覆盖 + stack slot 仍 fail-closed。保留。
7. `guard_manual_pop_keeps_pending()` 的 `pop [esp]`：POP 的目的 EA 在 ESP 自增之后计算，仍是明确 fail-closed 形态。保留。
8. 需要新增的守卫（建议名 `guard_unified_stack_anchors` / `guard_stack_anchor_negatives` / `guard_dynamic_alloca_frame_emission`）：
   - **正例 1（sub_4DA000 形）**：StandardEbp + 声明局部（或 D 足够） + `call __alloca_probe_16`（`0x004EEB20`，参考 `guard_dyn_alloca_cross_jump` 的夹具写法） + `sub esp,8; fstp [esp]; call ...`（模拟 5 个调用实参写） + `[ebp+reg*4+负disp]` 的 `fld` 与 `lea`；期望无 manual、`FrameScope`+`frame_buf_ptr`+`dyn_esp` 各只出现一次、`frame_indexed_offset` 使用正确的 D/disp/scale/width、`lea` 用 `rt::addr32(&frame_buf[...])`。
   - **正例 2（EBP/ESP 等价）**：同一函数里 `mov eax,[ebp-0x10]` 与（relation 已知的）`mov [esp+disp],...` 解析到同一 frame offset；证明 EBP/ESP 路径共享代码而非两套。
   - **正例 3（framed ESP 参数访问）**：`push ebp; mov ebp,esp; sub esp,0x20; mov eax,[esp+0x28]`（若 `0x28` 经 relation 落到 `[ebp+0xc]` 且 ABI 声明 arg）→ 期望与 `[ebp+0xc]` 同 `StackParam`/argN，而不是 `EspRelative`。
   - **负例 1（真正动态 ESP）**：ESP 由未知寄存器/内存写入后访问 `[esp+disp]`；或未知间接调用栈效果后 `[esp+disp]` 非 pending；期望 manual（`EspRelative`/未知 anchor）。
   - **负例 2（ESP 作 index / 越界 / 跨区）**：`[eax+esp*4]`、`lea eax,[esp+ecx*4-4]` 越出 D、`mov dword [esp+…]` 跨越区域边界、FS/GS、地址宽度非 32。期望 manual 且不生成 frame_buf/错误的 rt 访问。
   - **负例 3（pending 槽被取址）**：对未 materialize 的 Push/Reserve 槽做 `lea` 或作为指针传出；期望 fail-closed（或按设计 materialize 到 frame 后通过，需明确选择）。
   - **负例 4（alloca 后非 pending 动态访问）**：`call __alloca_probe_16; mov eax,[esp+4]`（无 pending/args 绑定）；第一版期望 fail-closed，若后续加 runtime 区域检查则期望带检查的 raw 访问。
   - 回归：现有 clean 函数（G1/G2/G5/G6 等）输出保持等价，`frame_buf`/offsets 不变；可加脚本 diff 生成物（只读）验证只有目标函数变化。

---

### 3.9 fail-closed 最终边界（统一模型的"不放行"清单）

统一模型不是"任何 ESP 运算都放行"。以下必须拒绝（按原因分类，而不是按 base 寄存器）：

1. **anchor 关系未知/被破坏**：ESP/EBP 被未知值写、未知栈清理/未知 callee、间接调用 ABI 未证、数据流不收敛、EhEbp helper 关系未显式建立、`__alloca_probe_8`/未建模 alloca、unmodeled stack effect；`leave`/`ret` 后的死代码、不可达 funclet 的帧复原。
2. **非法的 anchor 用法**：ESP/EBP 作 index（除非 scale=1 且无 base，可归一化成 base 偏移）；同时有两个 anchor 的非线性组合；地址宽度非 32；FS/GS override（仍走段路径/fail）；段前缀覆盖 LEA 的既有规则。
3. **越界/宽度/对齐**：`coord < -D` 或 `coord+width > 0`（frame 区）；`coord` 在 0..7 的 EBP 保留区；参数区未声明/跨 32-bit 槽/宽度未确认；`frame_indexed_offset` OOB（运行时 abort，或编译期拒绝）；disp 超出 int32 或 32-bit 地址语义不保；索引 scale 非 1/2/4/8。
4. **pending 模型约束**：匹配不到 pending/reserve/reuse 槽的 write shape；indirect call 的 `stack_args`/cleanup 未证实；跨块 pending 合并冲突/丢失；pending queue > 256 清空；被取地址但未 materialize 的 pending 槽。
5. **动态 alloca 区域**：`anchor = DYN_ESP` 且不是"当前 pending/reserve 槽绑定"时，第一版一律 fail-closed（除非后续实现 runtime-bounds raw access）；不能用未知运行时大小的 alloca size 去推断静态帧坐标。
6. **其它**：`frame_recognized()==false` 的 frameless 局部（第一版不新增合成帧）、不可达 SEH handler restore、call-through-memory（`call [ebp-d]`）若未证明 call target 语义、MT/MMX 64-bit 等既有宽度/格式限制。

---

## 4. 实现落点与分步计划（不实现）

### 4.1 要改的函数/数据结构（建议清单）

**数据（`lower.cpp` 内 `Lowerer`）：**
- 新增 `struct StackRelation { enum Anchor { Unknown, FrameBase, EntryEsp, DynEsp }; u8 anchor; std::int64_t delta; }` 与 `std::vector<StackRelation> stack_rel_`（逐指令，必要时 block in/out 供调试）。
- 新增 `struct StackAccess`（分类结果，供 resolver 返回）与 resolver 成员函数（如 `StackAccess classify_stack_access(std::size_t insn_index, const Operand&, bool is_lea)`）。
- `PendingEntry` / `PendingRef`：把 `depth`（entry-ESP 相对）升级为统一坐标（`anchor_kind/coord` 或保留 `depth` + anchor 派生），**所有 Kind**（Push/Phi/Reserve/Reuse/EspSlot）都填坐标；补 `EspSlot` 目前缺失的 depth（可用 `EspSlotAlloc` 的分配点 relation 计算）。
- `EspSlotAlloc`：加分配点 anchor/coord（或删除依赖 `frame_bytes_` 的 `frame_neg_offset` 语义，改为由 relation 推导）；`frame_neg_offset` 仅作发射偏移。
- 可能需要把 `frame_bytes_`/`frame_access_extent_`/`prologue_frame_depth_` 的计算合并进新的 `FrameLayout`；`frame_buffer_mode_` 改名/语义改为 `frame_image_mode_`（或保留名字但去掉 clean 条件）。
- `dyn_esp_read_insns_` 扩展为通用"ESP/EBP anchor 值读取点"（或由 resolver 在 `read_reg`/lower_instruction 处查 relation）。

**分析函数：**
- 合并/替换 `analyze_esp_depth` + `analyze_esp_slot_addrs` 的 DynState 部分为 `analyze_stack_relations()`；至少让它**在 `plan_frame_usage` 之前运行**，并把 `esp_delta_before_/known_` 改为兼容输出（由新 pass 填充）。
- `compute_frame_depth` 的静态 probe 分配记录必须进入 relation；`structural_analysis` 对 `mov eax,imm; call __alloca_probe` 的识别结果可复用；`dynamic_frame_probe_ea_`（当前只写不读）可清掉或用于此。
- `plan_frame_usage`：删除 `base_esp || index_esp -> clean=false` 的类别判据；改用 `classify_stack_access` 的结果决定 frame extent/是否需要 frame image；保留独立的 `promotion_eligible`（现 `clean` 的 promotion 用途）。
- `plan_memory` / `plan_x87_memory`：ESP base 分支改为先走共享 resolver（FrameLocal/FrameIndexed/StackParam/PendingSlot），失败才 `EspRelative`/region 错误；`classify_esp_stack_arg`/`classify_esp_x87_stack_arg` 的 `Frameless` 限制随之解除/由 anchor 统一；base_ebp indexed 的 `is_indexed_frame_form` 泛化为按归一化坐标（EBP/ESP 同形）。
- `read_reg`/`assign_gpr`：EBP 读返回统一 anchor 表达式；ESP 读在 relation 已知时返回 `anchor + delta`（否则 FrameRegisterRead）；EBP/ESP 写仍 fail（FrameModified/FrameRegisterRead），不要顺带建模任意栈基址写。
- `read_operand`/`write_memory`/`lower_instruction` 的 LEA、MMX `read_mmx64`/`write_mmx64`、`lower_x87`/`x87_memory_address`：FrameIndexed 的发射统一（不再要求 `frame_buffer_mode_` 之外另设路径；复用 `frame_indexed_offset`）。
- `emit_body` / `run` / `scan_frame_usage`：单一 frame storage 声明；anchor 表达式；`uses_dyn_alloca_16_` + frame image 的 `FrameScope + frame_buf_ptr + dyn_esp`；删除重复声明/文本重写路径；不再用 body 文本反推 D（D 来自规划）。
- `plan_packed_stack_args` / fuzzy `fuzzy_sp_arg_buf_off_`：保持现有发射，后续可接入统一 arg materialization；第一版不动 fuzzy/EhEbp 行为。
- `validator.cpp`：检查它是否需要理解新形态（当前 `ValidatedMemKind` 以 base EBP 区分 StackLocal/FrameIndexed/StackArg；base ESP 落入 General；index=ESP/EBP 直接拒绝）。如果统一模型只改变 emitter 输出（仍然通过 `rt::frame_rd/wr`、`frame_indexed_offset`），validator 可能无需改；若引入新的 IR/memory 形态或 ESP-base validated access，需同步 [待核]。
- 运行时 `age_engine_generated_runtime.hpp` / `frame_scope.cpp`：第一版复用 `FrameScope`/`frame_buf_ptr`/`frame_indexed_offset`，不需要改；若加动态区域 runtime-bounds helper，再新增并测试。

### 4.2 最小变更顺序（建议）

**Stage 0 —— 关系分析先行（行为不变）**
1. 新建 `StackRelation` 分析（可先用新函数，输出 `stack_rel_`，临时让 `esp_delta_before_/known_` 由其填充）。
2. 纳入：prologue/静态 `__alloca_probe`（probe bytes，与 `compute_frame_depth` 口径一致）、push/pop/`sub/add esp`、已知 call 栈效果（`callee_stack_effect`）、`call __alloca_probe_16` → `DynEsp` 切换、写 ESP/未知 → Unknown、`leave/ret` → Unknown。
3. 把 `plan_frame_usage` 调到该分析之后（或让该分析先跑）；先不改 clean 判据和生成输出，仅用测试确保新关系在现有 fixture 上与 `esp_delta_before_`/DynState 一致（注意先核对静态 probe 的差值）。
4. 新增纯分析/输出不变的守卫：prologue + probe、push/sub、alloca_16、未知间接调用。

**Stage 1 —— 统一发射后端与 anchor 表达式（先不改"选哪些函数用 frame image"）**
1. 抽出唯一 frame storage 声明函数/逻辑：合并 `emit_body` 的 frame_buf/FrameScope 声明与 `run()` 的 23453 块；确保任意组合只发一次、声明顺序在 labels 前、`dyn_esp` 在需要时声明。
2. 加 EBP/ESP/DynEsp anchor 值表达式；把 `read_reg(EBP)` 改成 anchor 表达式；删除对 `rt::frame_base()` 文本重写的依赖（或仅在兼容路径保留）。
3. `uses_dyn_alloca_16_` + frame image 走 `FrameScope + frame_buf_ptr + dyn_esp`；D=frame_bytes_；验证普通 clean 函数输出保持等价（可用生成物逐文件 diff 作只读回归，而不是新开测试断言当前字符串）。
4. 守卫生效：`guard_frame_scope_emission` / `guard_frame_buffer_layout` 可能需要按统一 storage 更新期望（这属于后端统一，不是语义放宽）。

**Stage 2 —— 共享地址 resolver + 让 ESP/EBP 同权（核心行为变化）**
1. 引入 `classify_stack_access`；对 EBP base 走现有逻辑但改用统一坐标；对 ESP base：若 relation 已知且落在 Frame/Arg 区域 → FrameLocal/FrameIndexed/StackParam（并入 frame extent）；若为 pending/reserve 槽 → PendingSlot（在 lowering 阶段、`pending_` 可用时按统一坐标/既有 pending 绑定证实；这是既有 pending 机制的正式入口，不是 x87 特例）；若 plan 阶段 relation 未知则先标记为 deferred（不纳入 D、不否决 frame image），lowering 再判 Pending/Unsupported。Unsupported 只影响该指令。
2. `plan_memory`/`plan_x87_memory`/LEA/MMX/x87 全部改用 resolver；移除 `base_esp || index_esp` 类别失败；保留 `classify_esp_stack_arg` 的坐标规则但去掉 Frameless 限制（由 anchor 决定）。
3. `plan_frame_usage`：把 `frame_buffer_mode_`/frame image 选择改为基于"是否有被解析的 frame 访问/LEA/indexed"；`base_esp` 不再置 `clean=false`；裸 EBP 不再置；保留 promotion 单独的 `promotion_eligible`。`D` 纳入来自 ESP 的 frame 坐标及 materialize 的 EspSlot；修正 EspSlot 坐标基准（不要从 `frame_bytes_` 盲接）。
4. 更新受影响守卫（§3.8 列出的 1-4 组），新增正/负例（`guard_unified_stack_anchors*`）。
5. 预期结果：`sub_4DA000` 的 11 spots 归零；`arg_address_taken` 的 16 个 indexed LEA 与 `frame_indexed` 的 EBP indexed 形态 lower；`frame_register_read` 中裸 EBP 可大部分 lower；`0x004B06D0` 等可能顺带。
6. **Stage 2 不承诺**：`esp_relative` 25 spot 全消失（见 §3.6）、indirect call 栈参数问题、`call [ebp-d]`、frameless/fuzzy/EhEbp 新支持、pending 槽取址 materialization。

**Stage 3 —— Pending 槽坐标统一（后续，可独立验收）**
1. 给 `PendingEntry/PendingRef` 全 Kind 补统一坐标（Push/Phi/Reserve/Reuse/EspSlot），坐标由 `StackRelation` 在创建点算出；移除依赖 `frame_neg_offset` 的盲接。
2. 让 resolver 读取/写入 pending 槽统一按坐标匹配（含读支持、`is_addr_slot` materialization 规则）；评估把 pending flow 提前到 frame plan 之前（可能需要把 `manual_pre` 拆成"格式/ABI manual"与"栈解析 manual"两阶段，以打破与 `check_instruction` 的循环依赖）。
3. 用统一栈布局修间接调用 `stack_args`/cleanup 的不一致：能证实则正确消费（可能解 `0x004D6810..` 类），不能证实则报准确 call-args/indirect-signature reason，仍 fail-closed。
4. 决定/实现 pending 槽取地址的 materialization 策略（扩展 frame image 或拒绝）。

**Stage 4 —— 边界扩展（可选）**
- Frameless 的 entry-ESP 局部帧镜像；EhEbp helper 的 EBP/ESP 关系；fuzzy_sp 的 EBX 别名统一；动态 alloca 区域的 runtime-bounds raw access；`__alloca_probe_8`；call-through-local 支持。

### 4.3 需要新增/调整的守卫（汇总；合成用例）

测试落点：`apps/age-engine/tests/body_emit_guard.cpp`（现有 `emit_bytes`/`make_facts`/`make_abi`/`make_index` 夹具机制；alloca_16 夹具可参考 `guard_dyn_alloca_cross_jump` 对 `0x004EEB20` 的调用构造方式）。

**新增（建议名）**
- `guard_unified_stack_anchors`：
  - 正例 A（`sub_4DA000` 形）：StandardEbp，`call 0x004EEB20`（`__alloca_probe_16`）+ 若干 `sub esp,8; fstp [esp]; call ...`（写调用实参、含双精度两槽）+ `fld [ebp+reg*4+负disp]` + `lea [ebp+reg*4+负disp]`；期望 `emitted_auto`、无 `MANUAL`、只有一处 `FrameScope` + `frame_buf_ptr` + `dyn_esp` 声明、`frame_indexed_offset` 的 D/disp/scale/width 正确、`lea` 生成 `rt::addr32(&frame_buf[...])`。
  - 正例 B（EBP/ESP 等价）：同一函数内 `[ebp-d]` 与（relation 已知的）`[esp+disp]` 解析到同一 frame offset，证明共用 resolver/Framed 发射（无 `rt::frame_base()` 残留）。
  - 正例 C（framed ESP 参数）：`[esp+disp]` 经 relation 落到已声明 `[ebp+arg]` → 生成与 EBP 路径相同的 `StackParam`/argN，非 `EspRelative`。
  - 正例 D（alloca_16 + 固定局部/LEA coexists）：无 `frame_buf` 重复声明，alloca 区与 frame 区在同一个 `FrameScope(D)` 下。
- `guard_stack_anchor_negatives`（真正的动态/不可证负例）：
  - ESP 被未知寄存器/内存写后 `[esp+disp]`（或未知间接调用栈效果后、无可消费 pending 槽）→ manual，且不得靠猜测 lower。
  - `[eax+esp*4]` / `[eax+ebp*4]`（anchor 作 index）、`lea eax,[esp+ecx*4-4]` 越出已建模帧区、宽度跨区、FS/GS、地址宽度≠32 → manual。
  - 未 materialize 的 Push/Reserve 槽被 `lea`/传出地址 → fail-closed（或按最终决定 materialize，必须显式）。
  - `call __alloca_probe_16` 后非 pending 的 `[esp+disp]` 读写 → 第一版 manual（若后续加 runtime-bounds，则测试对应检查）。
- `guard_dynamic_alloca_frame_emission`：`uses_dyn_alloca_16_` + frame image 的 D=`0x7F40` 类情形，断言单一声明、`dyn_esp` 为 0 初始化、`frame_buf_ptr` 尺寸、`mov [ebp-d],esp` 发出 `dyn_esp±delta`。

**必须更新/重写的旧夹具**
- `guard_frame_scope_emission`：fixtures 以 bare EBP 读维持 `frame_base()`/非 buffer 路径；改为检查统一 storage/anchor 表达式（或换用真正不可证负例来保留旧路径测试意图）。
- `guard_frame_buffer_layout` G3（bare EBP 非 clean）及涉及 `rt::addr32(frame_buf + N)`/`frame_base` 重写字面量的断言；G1/G2/G4/G4b/G4c/G5/G6 的 D/offset 数值应尽量保持。
- `guard_frame_indexed_buffer` H5（bare EBP 非 clean）→ 换真正不可证负例。
- `guard_frame_indexed_lea` 的 "non-clean" 与 "esp base" 夹具：non-clean 换负例；ESP-base 的越界访问应按新 region 失败 reason 断言（不要保留"ESP base 永远失败"的结论）。
- `guard_local_promotion` 的注释/相关夹具：若保留独立 `promotion_eligible`，大部分不变；涉及 frame image 选择的断言按输出更新。
- 必须保持不变的负例：`guard_x87_helpers()` 的 frameless `fld [esp]`、`guard_s2c_fs_helpers()` 的 fs/gs `[esp+4]`、`guard_manual_pop_keeps_pending()` 的 `pop [esp]`、`guard_frame_indexed_buffer` 的 disp>=0/ frameless / index=EBP / FS/GS、以及 `Call/Jmp [ebp-d]` 未验证前仍 fail-closed。

**判据/纪律**：不新增 mutation 条目，除非改动触犯 §10 三问（静默产生错误生成物）；不要用"全量 ctest"替代具名用例（AGENTS §18）；实现后先跑这些具名用例 + 生成器重跑，再对比 `manifest.tsv`/`manual.tsv` 的差异。

### 4.4 预期手动 burden 变化（估计，非承诺）

- `sub_4DA000`：11 manual spots → 0；`emitted_local_manual` → `emitted_auto`（前提：Stage 1-2；该函数 manifest 其它列无 blocker）。**高置信**（实现后需重生成确认）。
- reasons 仅含 `{arg_address_taken, frame_indexed}` 的 3 个函数：`0x004B06D0`、`0x004DA000` 可能变 auto；`0x004E3BE0` 仍可能卡 `call [ebp-d]`（除非 Stage 2 同时放开并验证 call target），预计 2/3 左右（**估计/待核**）。
- `frame_register_read` 单 reason 8 个函数：其中仅裸 EBP 读或已知 ESP 读的可能变 auto；带未知栈读/框架外读的仍 manual；**最多 8，预计小于一半**（**估计**）。
- `esp_relative` 单 reason 6 个函数：`0x004D6810..0x004D6A70` 受间接调用 ABI 阻塞，`__load_CW` 是 `.lst` collapsed 的小 helper（是否 frameless 待核）；**预计 Stage 2 不会带来这 6 个的 auto**（除非另做间接 ABI/frameless）。
- `frame_modified`/`frame_slot_unknown` 单 reason（各 4）：基本保持（这些是真失败）。
- 行数上界（仅用于说明"不要按行数定目标"）：与统一模型可能相关的 reason 总行数 = `arg_address_taken 20 + frame_indexed 18 + esp_relative 25 + frame_register_read 23 + frame_modified 13 + frame_slot_unknown 12 = 111`（2026-12-28 快照）；实际可消除的是其中地址部分可证且无其它 blocker 的子集；**不预测具体数字**，实现后以生成器重跑出的 `manifest.tsv`/`manual.tsv` 为准。
- 不要为减少 `manual.tsv` 行数放松 call ABI/pending/unknown anchor 的 fail-closed。

---

## 5. 风险、未决点、需父级裁决

### 5.1 风险
1. **关系语义风险**：把静态 `__alloca_probe` 的 probe allocation 纳入 ESP relation 后，`esp_delta_before_` 的数值会变化（影响 `PendingEntry.depth`、`esp_pending_alias_info` 匹配）；必须验证所有既有 `esp`-relative pending 夹具不再错位，且 `PendingEntry.depth` 的旧消费者仍一致。
2. **D 变化风险**：把来自 ESP 坐标的 frame 访问、materialize 的 EspSlot 纳入 D，会改变帧大小（尤其原 non-clean/FrameScope 函数）；`frame_buf`/`frame_buf_ptr` 清零范围随之改变（见 3）。需要逐函数 diff 确认 D 只覆盖真实需要、未变大到触发 64KiB 阈值/溢出；当前 `kMaxFrameBytes` 行为（大帧改用 FrameScope）要复查。
3. **pending 与 ABI**：统一地址不解决调用 ABI；误把栈槽坐标一致当成"间接调用参数已证实"会引入错误调用（5 个 `call edx` 类的风险）。必须让 call-args/missing/mismatch/callee_abi_unsupported 判定保持优先或至少不被地址 lower 掩盖。
4. **pending 槽 materialization**：把符号槽提升为 guest 内存时，`frame_buf_ptr`/`frame_buf` 的分配、清零、`rt::addr32` 语义、alias 与 `retired` caller-cleanup 槽必须一致；否则出现"guest 读到未写入的零"或悬空地址。第一版应保持"未 materialize 的 pending 槽不可取址"。
5. **发射双写/重复声明**：现有 `emit_body` 与 `run()` 都有 frame storage 决策；未清理干净会导致 `frame_buf`/`FrameScope`/`dyn_esp` 重复声明或大小不一致。应单点化并用守卫钉住。
6. **`frame_buf_ptr` 清零与 FrameScope 不清零差异**：对外可观察的未初始化槽行为不同；需决定是否保持原语义（仅申请不清零）或接受统一清零；`FrameScope::alloca_16` 的动态区域本身也不清零。
7. **EhEbp/frameless/fuzzy**：不在第一版范围；若为统一而误删它们的 `clean` 限制，可能引入回归。保持这些专门路径，并把新 resolver 的适用范围写死（例如先限 `StandardEbp`）。
8. **validator / 其它分析器**：如果新发射涉及 ESP-base 的 validated memory 或新的 IR 形状，`validator.cpp` 的 `ValidatedMemKind` 分类（当前 base ESP → General，index ESP/EBP 直接拒绝）可能拒绝或误判；需要确认生成器只发生成物文本变化还是 IR 也变。先默认不改 validator，实现时验证。
9. **守卫改写风险**：§3.8 的守卫更新必须保持"真正不可证仍红"；不能把原来的 bare EBP 负例删掉而不补新负例，否则会静默放宽（§10 三问）。新守卫应至少覆盖：真正未知 ESP、越界/跨区、ESP 作 index、pending 取址、动态 alloca 非 pending、indirect call 未知栈。

### 5.2 未决点/需父级拍板
1. **范围**：第一版是否只做 **StandardEbp**（`frame == StandardEbp`）+ `frame_image_needed` + 统一 resolver + 统一 storage？EhEbp/frameless/fuzzy/`__alloca_probe_8` 是否保持现状？建议是。
2. **是否需要把 pending flow 提前/拆两阶段**：Stage 2 仅靠"ESP anchor 符号槽 + 现有 pending shape 候选"能否接受 `sub_4DA000` 的 5 个 fstp 而不需要在 frame plan 前算 pending？本文认为可（写槽候选按相对栈槽区域处理；失败者只影响该指令），但若要支持**读** pending 槽或消除 shape 候选（完全按坐标），需要 Stage 3 的时序重构。请裁决是否接受"地址关系先统一、pending 全坐标化后置"的分期。
3. **D 是否包含来自 ESP 的 frame 坐标访问**：若不扩 D，则此类访问必须保证落在既有 D 内；若扩 D，可支持更多但改变帧大小/清零范围。建议按"resolved Frame 访问纳入 D，但不得改变既有 clean 函数的 D"实施。
4. **`frame_buf_ptr` 清零语义**：是否接受 `uses_dyn_alloca_16_` + frame image 后固定帧被 memset（与当前 FrameScope 路径不同）；或保留不清零语义（需要新的 guest frame 分配 helper）。
5. **间接调用参数**：是否同步做 `indirect_plans_.stack_args`/ABI 与 pending 坐标的对账（否则 `esp_relative` 那 5 个函数只是换 reason）；还是只做地址统一、保持这些函数 fail-closed。
6. **守卫更新授权**：§3.8 列的 `guard_frame_indexed_buffer`/`guard_frame_indexed_lea`/`guard_frame_scope_emission`/`guard_frame_buffer_layout` 夹具必须改写；请确认可以更新这些测试断言（按"不变量保留、负例换成真正不可证 + 新增正例"的方式），而不是要求旧字面量全绿。
7. **`call [ebp-d]`**（`0x004E3BE0` 类）是否同轮支持，或留下一个 `clean=false` 例外（如果是，需说明它和"寄存器身份判据"的关系：它实际是 call-through-memory 的语义/发射问题，不是 ESP 问题）。
8. **validator 是否同步**：需要第一轮实现时读/测试确认；默认不改但列入验收。

---

## 6. `[已核]` 与 `[待核]`

### `[已核]`（按代码读数/命令可复查）
- `plan_frame_usage` 的 `clean` 条件表与 `frame_buffer_mode_` 条件（`Lowerer::plan_frame_usage`，定位 `lower.cpp:3583` 起；`3640` base_esp/index_esp、`3610-3613` bare EBP、`3676` Call/Jmp local、`3700-3707` 门）。
- `Lowerer::run()` 阶段顺序：`structural_analysis` → `analyze_esp_slot_addrs` → `plan_frame_usage` → … → `analyze_esp_depth` → `check_instruction` → `compute_pending_flow` → … → `emit_body` → frame 声明（定位约 23211/23223/23229/23268/23269/23276/23317/23453）。
- `analyze_esp_depth` 的转移/输出字段（push/pop/call/esp imm/leave/ret/未知栈/写 ESP；`esp_delta_before_`/`known_`）；`callee_stack_effect` 的已知/未知口径与 `body_abi_stack_effect`。
- `analyze_esp_slot_addrs` 的 `DynState` 数据流（只在 `uses_dyn_alloca_16_`；`call __alloca_probe_16` 切 active+0；记录 `dyn_esp_read_insns_`；其它操作变 unknown）与 EspSlot 候选；`frame_neg_offset` 在 plan 之后按 `frame_bytes_` 追加。
- `PendingEntry/PendingRef` 结构、`Kind` 五种、`depth` 计算方式（Push/Reserve；EspSlot缺少 depth）、`esp_relative_pending_write_shape`/`esp_pending_relative_slot`/`reserve_pending_slot_info`/`esp_pending_alias_info` 的限制。
- `sub_4DA000`：D=0x7F40；`0x004DA023 call __alloca_probe_16`（目标 EA 0x004EEB20）；5 处 `fstp [esp...]` 的 EA；生成物已有 `FrameScope(0x7f40)`、`dyn_esp`、无 `frame_buf`、5 个 fstp 实参分别为 p4/prw_/pr_ 局部；7 lea/4 fld 的 EA 与 `is_indexed_frame_form` 形态（上一版报告 §2）。
- 快照读数（2026-12-28, main 72ea8fd8）：`manual.tsv` 582 rows/180 funcs；`arg_address_taken` 20/11；`frame_indexed` 18/7；`esp_relative` 25/17（6 个单 reason 函数：0x004D6810、0x004D68F0、0x004D6970、0x004D69F0、0x004D6A70、0x004F2795）；`frame_register_read` 23/14（8 单 reason）；`frame_modified` 13/9（4 单）；`frame_slot_unknown` 12/9（4 单）。
- 5 个 `0x004D6810..0x004D6A70` 的形态：`sub esp,8; fstp [esp+10h+var_10]; push esi; call edx`；生成物仅 `call edx` 用 `p1=esi`，无 double 实参；其 `esp_relative` 与间接调用签名未知的关联（代码/生成物读数）。
- 守卫夹具与名称：`guard_frame_indexed_buffer` H5（bare EBP 非 clean）、`guard_frame_indexed_lea`（bare EBP 非 clean / ESP-base LEA）、`guard_frame_scope_emission`（bare EBP 让 frame_base 保留）、`guard_frame_buffer_layout` G3（bare EBP 读 non-clean）、`guard_x87_helpers`/`guard_s2c_fs_helpers`/`guard_manual_pop_keeps_pending` 的真实 ESP 负例。
- `sub_4DA000` 等函数的 `.lst` 是否 collapsed：本函数无 collapsed；`__load_CW`（0x004F2795）与 `__call_reportfault`（0x004F142E）在 `.lst` collapsed（不可逐字核）。

### `[待核]`
- `analyze_esp_depth` 对 `mov eax,imm; call __alloca_probe` 的实际 `callee_stack_effect` 返回值（若被当已知 0，则现行 entry-ESP 坐标就漏算 probe；若未知，则之后 ESP 全未知）；以及 `__alloca_probe_16` 之后的 relation 在现有代码中的具体值。实现 Stage 0 时须实测/读表确认。
- `classify_arg_reserve` 在 5 个 `0x4D6810..` 函数上返回 0 的确切失败点（推断与 indirect plan/reserve_block_consumed 对栈参数不一致有关；本报告未跑生成器调试，只看到生成物无 reserve 槽）；`invalidate_reserve_candidates` 与 indirect plan `stack_args` 的具体值。
- 若实现统一模型，各函数生成的 D 与 `FrameScope/frame_buf` 输出 diff；需要 build/重生成/生成物 diff 才能给出准确的新增/消除 manual 数（本报告未 build）。
- `__load_CW` 等 collapsed 小 helper 的真实指令与 frame 类别（需要展开/其它只读工具）；`__call_reportfault` 同理。
- EhEbp helper prologue 的 EBP/ESP 关系是否可静态化；frameless 是否纳入合成帧镜像；fuzzy_sp 的 EBX anchor 别名统一收益/风险。
- validator/ABI facts 是否需同步识别新的栈访问形态（当前只读确认 `validator.cpp` 以 base EBP 区分 StackLocal/FrameIndexed/StackArg，base ESP 落 General；index=ESP/EBP 拒绝）。
- 在 Stage 2 中是否接受 `esp_relative` 的 5 个间接调用函数只改 reason 而不 auto；需要父级按产品/进度取舍拍板。

---

## 7. 复现/定位命令（只读）

```powershell
# 相关 reason 分布与单 reason 函数
node apps/age-engine/scripts/manual_stats.mjs --reason esp_relative --top 20
node apps/age-engine/scripts/manual_stats.mjs --reason frame_indexed --top 20
node apps/age-engine/scripts/manual_stats.mjs --reason arg_address_taken --top 20
node apps/age-engine/scripts/manual_stats.mjs --reason frame_register_read --top 1
node apps/age-engine/scripts/manual_stats.mjs --reason frame_modified --top 1
node apps/age-engine/scripts/manual_stats.mjs --reason frame_slot_unknown --top 1

# 逐 spot 过滤
$rows = Import-Csv apps/age-engine/generated/manual.tsv -Delimiter "`t"
$rows | Where-Object { $_.reason -eq 'esp_relative' } | ForEach-Object { "$($_.func_ea) $($_.spot_ea) $($_.mnemonic) $($_.form)" }

# 代码定位（函数名/字段）
rg -n "plan_frame_usage|frame_buffer_mode_|classify_esp_stack_arg|classify_esp_x87_stack_arg|esp_relative_pending_write_shape|analyze_esp_depth|analyze_esp_slot_addrs|dyn_esp_read_insns_|uses_dyn_alloca_16_|compute_pending_flow|reserve_pending_slot_info|PendingEntry|PendingRef" apps/age-engine/src/codegen/emit/lower.cpp
rg -n "guard_frame_buffer_layout|guard_frame_indexed_buffer|guard_frame_indexed_lea|guard_frame_scope_emission|guard_local_promotion" apps/age-engine/tests/body_emit_guard.cpp

# 目标函数与 5 个 fstp / 11 索引 spot（EA 锚）
$lst='corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst'
Select-String -Path $lst -Pattern '004DA440|004DA47D|004DA576|004DA5B3|004DA5EF|004DA6CE|004DA7CE|004DA7D5|004DA875|004DA87C|004DAAC1|004DAAC8|004DAB82|004DAB89|004DAC0E|004DAC8B' | ForEach-Object { "$($_.LineNumber): $($_.Line)" }

# 运行期 frame 语义
rg -n "frame_base|frame_buf_ptr|frame_indexed_offset|class FrameScope|alloca_16" apps/age-engine/src/runtime/age_engine_generated_runtime.hpp apps/age-engine/src/runtime/frame_scope.cpp apps/age-engine/src/runtime/arena_stack.h
```

---

## 8. 一句给父级的总结

`base_esp` 不是语义不可算，而是 `plan_frame_usage` 在 ESP 关系/ pending 证据出现之前，用寄存器名替代了"地址来源"判据；`fstp [esp+disp]` 与 `lea/fld [ebp+...]` 的差别只是 anchor 与区域，不是贵贱。统一模型把 **anchor（EBP / ENTRY_ESP / DYN_ESP）+ StackRelation + 区域解析（Frame/Arg/Pending/Dynamic/Unknown）+ 单一 frame storage** 作为唯一口径：能证的按同一套 `frame_indexed_offset`/pending 槽 lower，证不出来的按该指令 fail-closed；不为减少 `esp_relative` 行数牺牲 ABI/pending/未知 anchor 的安全性。
