# 变更复审：`415922db` unify ESP/EBP stack anchors in body emitter

- 复审人：独立只读复审（非实现者）；工作树 `E:\Projects\amayui-re`（main），HEAD `415922db`。
- 被审提交：`415922db feat(age-engine): unify ESP/EBP stack anchors in body emitter`（`lower.cpp` +613、`age_engine_generated_runtime.hpp` +26、`body_emit_guard.cpp` +446；无 generated 入库）。
- 复审期间未改 tracked 文件；仅做了**临时变异/临时守卫探针**，均已逐字还原（证据见 §5）；最终 `git status --porcelain` 空、`git diff --check` 空。
- 结论：**不放行（需修复后复审）**。主体方向与 5 个设计阻断项的落实基本正确，具名测试全绿；但存在 **2 个真 fail-closed/语义阻断缺陷**（间接调用栈关系；ESP 值物化暴露未 materialize 的 pending 槽），以及生成物 support stub 缺口等。

---

## 0. 阻断/建议/可选汇总

### 阻断项（必须修）

**B1. `analyze_stack_relations` 对非直接调用不做栈效果处理：`call edx` 后 ESP 关系仍为 known**
- 位置：`Lowerer::analyze_stack_relations`（`lower.cpp:9323`；`Op::Call` 分支仅 `insn.branch == BranchKind::Direct && insn.branch_target` 时处理，`9411`）；非 Direct 的 `Call` 落入 switch 默认、不是 `is_unmodeled_stack_effect`、无 Reg 写操作数 → 原样返回 state。
- 证据（临时探针，已还原）：`push ebp; mov ebp,esp; sub esp,0x20; call edx; mov eax,[esp+4]; leave; ret` → `REVIEW indirect call status=1 spots=1 esp4spot=0`；函数里唯一的 manual spot 是 `call edx` 本身，`[esp+4]` 被当作 EBP-0x1C 的 frame local 降下（没有 `EspRelative` spot），而非按「未知间接调用栈效果 → ESP 未知」fail-closed。
- 设计口径：`design-review.md` §1.5/§3.9 明确「未知 callee/间接调用 ABI 未证 ⇒ ESP 关系 Unknown，后续访问 fail-closed」；`guard_unified_stack_anchors` 的「unknown direct call effect」只覆盖了直接调用，漏掉间接调用。
- 建议处置：在 `analyze_stack_relations` 的 `Op::Call` 处理里，**任何非 Direct 或 `branch_target` 为空/未知的 Call 返回 `unknown_state()`**（`callee_stack_effect` 仍只用于 Direct）。补负例：`call edx; [esp+4]`（以及 `call [esp+...]`）必须是 `EspRelative`/未知 anchor，不得出现 frame_buf/FrameIndexed。`call [ebp-d]` 的 veto 已保留，不冲突。

**B2. ESP 值物化（`read_operand` 的 ESP anchor 分支）在存在未 materialize 的 pending 槽时仍放行 → 生成 `emitted_auto` 但语义错误**
- 位置：`Lowerer::read_operand`（`lower.cpp:12545-12572`）对 Gpr32/Gpr16 ESP **无条件**返回 `rt::frame_base() ± delta`，没有检查 `pending_`；`plan_memory` 的 ESP 归一化有 `(!emit_active_ || pending_.empty())` 门（`10159/10368/10777`），但 `read_operand` 没有对应门。
- 证据（临时探针，已还原）：`push ebp; mov ebp,esp; mov eax,0x12345678; push eax; mov ebx,esp; mov ecx,[ebx]; call callee(1 stack arg, Callee cleanup ret 4); leave; ret` → `REVIEW pending-addr status=0 spots=0`，生成：
  ```
  std::uint32_t p0 = eax;                                   // pending push 的符号值
  ebx = (rt::addr32(frame_buf + 0x10) + 0xfffffffcu);        // EBP-4 = 被 push 槽的 guest 地址
  ecx = rt::rd32(ebx);                                      // 读 frame_buf[0xC]（零初始化），不是 0x12345678
  ```
  pending `push eax` 没有 materialize 成 guest 内存（`pending.back().is_addr_slot == false`），但 ESP 值被当成普通地址物化并被解引用。真实 x86 应读回 `0x12345678`；emulator 读到 `frame_buf` 的零字节。
- 同源证据：`guard_esp_slot_mov_to_ebp_local` 原 **3b** 负例（`push eax` 后 `mov [ebp-4],esp`，说明「top 不是 addr-slot」）被改成只检查「无 FrameRegisterRead + 出现 anchor 文本」，**不再断言任何 fail-closed 状态、也不要求无 manual**（`body_emit_guard.cpp:19495-19518`）。这把「未 materialize 的 pending 槽被取址/地址逃逸」的真负例改弱了。
- 影响面：`0050C87B` 新变 auto 的 `mov [ebp-4],esp` 生成 `rt::frame_wr32(frame_buf, 0xc, (rt::addr32(frame_buf + 0x10) + 0xffffffecu))`（EBP-0x14，D=0x10，位于 frame 之外；写入的局部未被读，当前为死存，但仍是未 materialize 栈槽地址逃逸）；若按设计 fail-closed 修，它可能回到 manual（见 §3.5）。
- 建议处置：ESP 值物化与 `mov [mem],esp` 同样必须要求「没有未 materialize 的 pending 槽位于当前 ESP 或其外」：至少在 `pending_.nonempty() && !pending_.back().is_addr_slot` 时 fail-closed（或把槽 materialize 成 guest 内存后再物化地址）。同步把 3b 恢复为真负例（可更新 reason，但不能只删断言），并把上面的 `push/mov/解引用` 合成用例加入守卫。`read_operand` 与 `plan_memory` 的 pending 门应统一口径。

### 建议项（需修/应记录）

**S1. 生成支持头 `render_support_header` 没有同步 `frame_buf_ptr_uninit` stub**
- `render.cpp:221-222` 只生成 `frame_base()` 与 `frame_buf_ptr()`；`support.hpp`（无 `AGE_ENGINE_USE_RUNTIME` 分支）没有 `frame_buf_ptr_uninit`。新生成物（如 `0x4DA000`）在非 runtime stub 模式会因未声明 helper 编译失败；默认构建用了 `-DAGE_ENGINE_USE_RUNTIME=1`（ninja 命令已核），所以本次具名测试不会暴露。建议在 `render.cpp` 加 stub，并在 `guard_support_header` 断言两个 helper 都存在。

**S2. `plan_memory` 的 `(!emit_active_ || pending_.empty())` 门制造 check/emit 不一致**
- 三个归一化块（`lower.cpp:10159/10368/10777`）在 check（`emit_active_==false`）放行，但在发射阶段 `pending_` 非空时跳过 relation 归一化，随后 `EspRelative` fail。结果：plan/check 视为可 lower、发射时变 manual；guard 的 `push eax; lea ecx,[esp]` 虽仍如预期 `ArgAddressTaken`，但 plan 已为它启用 frame image（生成了不必要的 `frame_buf`）。这可能是为避免把 pending 槽读成 frame 别名（有道理），但应统一 plan 的 feasible/check/emit 判定，至少在 plan 阶段同步 `pending_` 不可知时的保守性，或加注释/测试固定该行为。

**S3. 放宽 frame image 资格后，大帧非 dyn 路径存在新的 `FrameScope` 双声明/零化变化风险**
- `emit_body` 的 `!uses_dyn_alloca_16_` 大帧仍发 `FrameScope + frame_buf_ptr`（`lower.cpp:23191+` 附近）；`run()` 的 `else if (uses_dyn_alloca_16_ && frame_buffer_mode_)` 只统一了 dyn；若一个**新获得** `frame_buffer_mode_` 的大帧非 dyn StandardEbp 函数还含任何 `rt::frame_base()`（裸 EBP / 新 ESP anchor），`run()` 第一分支因 `frame_usage.frame_bytes > kMaxFrameBytes` 走最后 `else`，会再发一个 `FrameScope frame_scope(...)` → 同名重复声明；同时 `frame_buf_ptr` 会新引入 memset（原非 buffer 的 FrameScope 不零化）。当前语料没有这种函数（已编译全部 changed after 文件通过），但这是新资格打开的组合；建议统一大帧声明并在守卫/测试中覆盖。

**S4. 关系不收敛时 `stack_rel_before_` 仍被填成 `n` 个 unknown，`std_stack_anchors_active()` 返回 true**
- `analyze_stack_relations` 在 `if (!converged) return;` 之前就 `assign(n, StackRelation{})`（`lower.cpp:9323+` 末尾），随后 `std_stack_anchors_active` 只查 `size()==insns_.size()`。若数据流不收敛，新的 plan/read 逻辑仍处于「active「（全 unknown）」状态，可能让 `frame_ok=feasible` 对其它 EBP 访问放宽 frame image（旧 clean 可能 false）。虽不会静默 lower ESP（relation unknown 会让 ESP 访问失败），但「不收敛 ⇒ fail-closed」的边界不够硬。建议显式加 `stack_rel_valid_` 或清空 vector 并让 active=false。

**S5. `guard_frame_indexed_lea` 的 ESP-base 负例被改写为运行时检查正例，是语义放宽，应显式记录**
- 旧：`lea eax,[esp+ecx*4-4]`（`sub esp,0x20`）→ `ArgAddressTaken` manual（`12600` 附近旧代码）；新：降为 `frame_indexed_offset(0x20, ecx, 0xffffffdc, 4, 0)`，只有运行时对具体 index 越界才 abort（`body_emit_guard.cpp:12609+`）。这与既有 EBP-indexed 行为一致（EBP-indexed 也允许静态 disp < -D 并靠 runtime 检查），所以我**不把它定为阻断**；但这是旧的「编译期 fail-closed」→「运行时 abort」的语义变化，需在设计/记录中明确接受，并确认语料中该模式的实际 index 范围不会触发新的运行时 abort。

**S6. clobbered/unknown ESP 的 write-shape 在 plan 阶段仍可能让 feasible 留 true**
- `plan_frame_usage` 的 relation-unknown 分支用 `reserve_pending_slot_info || esp_relative_pending_write_shape || esp_pending_alias_info` 判 shape（`lower.cpp:3655+`）；对「`mov esp,eax` 之后写 `[esp+disp]`」若 write-shape 成立，plan 的 feasible 仍可能 true（虽然发射通常因 pending/shape 失败而 manual）。与 B1 一起修时建议把 `Unknown(clobbered)` 与「关系 not computed」分开，clobbered 不应进入 shape 放行；补 clobbered 的 write-shape 负例。

### 可选/观察

- **S7. `0x004E70FD`、`0x0050C87B` 变 auto 的语义评估**：
  - `0x004E70FD`（`_CallSETranslator`，collapsed）：原唯一 spot `frame_register_read` 在 `0x4E715D`；新生成把关系-known 的 ESP 值（`EBP-0x3C`）写入 `[ebp-0xC]`（`rt::wr32(anchor+0xfffffff4u, (anchor+0xffffffc4u))`）。`D=0x40`，值落在 frame 内，关系与 prologue 的 `sub esp,0x3C` 相符；从生成物看**数值语义合理**（collapsed `.lst` 无法逐字节核）。若 B2 的 pending 门不会影响它（该点 pending 为空），可保留 auto。
  - `0x0050C87B`（`shared_ptr::reset`，collapsed）：新生成 `rt::frame_wr32(frame_buf,0xc, addr32(frame_buf+0x10)+0xffffffec)` = 把 `EBP-0x14` 写入 `[ebp-4]`，而 `D=0x10`，该值在 frame 外；本函数内没有再读该槽（写后无人读），但正是 B2 的「pending 栈槽地址逃逸」。在 B2 修复前，这个 auto **不应保留**（很可能回到 manual）。
- **S8. 守卫 3b**：见 B2；当前写法应恢复为显式负例（断言剩余 reason 或 `require_no_manual` 失败），并继续覆盖 `push` 非 addr-slot 的状态。

---

## 1. 逐项核查（对应任务清单）

### 1.1 五个设计阻断项是否落实

| 设计阻断项 | 核查结果 | 证据 |
|---|---|---|
| probe 只进 relation 不进 D；`compute_frame_depth` 未改 | **成立**（guard 有专门 fixture） | `lower.cpp:9455` 在 relation 中减 probe；`compute_frame_depth` 未被本提交修改；`guard_unified_stack_anchors` 两个 probe fixture：`D=0x10` 且 probe=0x100 不扩张，`[esp+4]` 得 `EBP-0xC`；本提交守卫绿。 |
| 4 个 dyn+frame 函数双存储→单存储、无重复声明 | **成立，且另有 2 个 dyn 函数改变（见 1.5）** | before/after：`005085DE`/`0050C4D0`/`004EAB30`/`004EF131` 由 `FrameScope(0)+host frame_buf[]` 改为 `FrameScope(D)+frame_buf_ptr(D)`；`004DA000`、`004E2130` 也改同路径。全部 after 函数扫描：`FrameScope`/`dyn_esp`/`frame_buf` 声明每个函数 ≤1；编译全部 changed after 文件通过（§5）。 |
| `A_frame` 不收 indexed/EspSlot/probe | **基本成立** | `plan_frame_usage` 新 base_esp 分支：indexed 仅置 `has_indexed_frame_access` 不进 `frame_access_extent_`（`lower.cpp:3690+`）；relation-known 固定 `[esp+disp]` 才计入；EspSlot 仍由原有 post-plan block 处理，未并入 `A`；probe 不计入 P/D。 |
| promotion 与 frame image 拆分，不破坏标量提升/别名 | **成立** | `frame_ok = feasible`（StandardEbp）；`promotion_ok = clean && !esp_anchor_read`（`lower.cpp:3938`）；base_esp 仍置 clean=false；`guard_local_promotion`/G4c 未改且绿。 |
| Unknown/clobbered ESP 不走 shape 回退、真负例 fail-closed | **不成立（部分失败）** | B1：间接调用后 ESP 仍 known，读访问被 normalise 成 frame；B2：pending 槽地址可经 ESP 值物化；read_operand 无 pending 门。直接 unknown-call/clobbered-read 负例通过，但间接调用与 pending 地址两条真负例漏掉。 |

### 1.2 R1–R6 遵守情况

- **R1**：`std_stack_anchors_active()` 限定 `BodyFrameKind::StandardEbp && frame_recognized && !fuzzy_sp_aligned`；relation pass 同样只 StandardEbp（`lower.cpp:9275-9340`）。EhEbp/frameless/fuzzy 旧路径保留；`guard_frame_register_saved_esp_store` 的 EhEbp/frameless 负例、`guard_fuzzy_sp_frame_lowering` 等仍绿。**注意** `run()` 的新 `else if (uses_dyn_alloca_16_ && frame_buffer_mode_)` 对任何 frame kind 生效（目前 changed 语料全是 StandardEbp；若将来 EhEbp/fuzzy 同时 dyn+frame，`frame_bytes_` 会替代 `frame_total_bytes_`/旧 FrameScope 语义，需加 frame-kind 条件或总尺寸保护）。
- **R2**：pending/reserve/EspSlot/alias 形状桥接被保留：`plan_memory` 先走既有 `classify_esp_stack_arg`/`reserve_pending_slot_info`/`esp_pending_alias_info`/`write_shape`，之后才归一化（`lower.cpp:10150-10380`）；`esp_slot_by_mov_`/`dyn_esp_read_insns_` 原路径仍在（`22064-22145`）。Stage3/4 未做（pending 结构未改、无 frameless/EhEbp 新模型、无 dynamic raw bounds）。**但 B2 是遗漏的 pending 门，不是「不动 Stage3」可解释的**。
- **R3**：D 纳入的是 relation-known、**固定非 indexed** 的 ESP 派生访问；indexed 不收；EspSlot 修正未做；probe 不进 D。`frame_buf` 声明大小对 changed 函数逐一比对：除 4 个 dyn 转 pointer 的函数（尺寸 0x30/0x40/0x120/0x70 与旧 host 一致）外无变化（脚本比较，见 §5）。
- **R4**：零化语义按来源保留：`legacy_frame_buffer_mode_`（旧 clean 门）决定 dyn+frame 用 `frame_buf_ptr`（零）还是 `frame_buf_ptr_uninit`（不零）。`005085DE`/`0050C4D0`/`004EAB30`/`004EF131` 旧 host `frame_buf[] = {}` → 使用零化 ptr；`004DA000`/`004E2130` 旧 FrameScope 未零 → uninit；**正确**。但 S1 的 support stub 未同步、S3 的大帧非 dyn 新路径仍可能改变零化。
- **R5**：`call [ebp-d]` 仍 veto（`plan_frame_usage` 中 Call/Jmp fixed local 置 feasible=false；新守卫 `unified anchors call [ebp-4]` 绿）。守卫更新实际是 **5 个旧函数**（`guard_frame_checks`/`guard_frame_register_saved_esp_store`/`guard_frame_indexed_buffer`/`guard_frame_indexed_lea`/`guard_esp_slot_mov_to_ebp_local`）+ 新增 `guard_unified_stack_anchors`（不是 12 个函数；若按断言计则约 12 处）。其中 3b 被改弱（B2），`guard_frame_indexed_lea` 的 ESP-base 从编译期 manual 改为运行时检查（S5）。
- **R6**：间接调用 ABI/stack_args 未改；`0x004D6810..` 等仍未 auto（manifest 未出现这些状态变化）；但 B1 的 relation 洞会影响其后续 ESP 访问判定，修 B1 后应复核这些函数仍 fail-closed。

### 1.3 代码正确性细项

- `analyze_stack_relations`：三值格（0 bottom/1 known/2 unknown）、meet 同 anchor+delta、entry `{anchor=2,delta=0}`、`push/pop/sub/add esp/call/leave/ret/写 ESP/EBP→Unknown`、已知 call effect（`callee_stack_effect`）均与旧 `analyze_esp_depth` 口径一致；静态 probe 的 backward scan 只接受 structural mov/在 push/sub 间向前找，probe 非结构/8-bit probe → Unknown；dyn probe16 → anchor3+0，probe8 → Unknown。上限 `nb*8+64`。
  - **漏洞**：非 Direct Call（B1）；非收敛时仍 active（S4）。
  - `mov esp,ebp` 无条件 anchor1+0（若 EBP 已被写则状态已 unknown，安全）；`mov ebp,esp` 在 anchor3 时 unknown（正确）。
- `std_esp_relation_known`：只接受 anchor==1（EBP），delta 为 `ESP-EBP`；`std_esp_mem_to_ebp` 的 `coord = delta + disp` 64-bit 计算后检查 int32 范围，无 `+4` 重复；`+4` 语义已在旧 `esp_delta_before`→EBP 的换算之外独立正确（guard 的 `EBP-0x10/0x0C` 断言与 `sub esp,0x20` 相符）。
- `plan_frame_usage`：`clean` 保留给 promotion/legacy，`feasible` 成为 StandardEbp 的 frame 门；base_esp relation-known 固定访问进入 `A`/intervals，indexed 只设 `has_indexed`，probe 不进 P；relation 未知时只接受现有 pending shape（但 clobbered write-shape 见 S6）；`legacy_frame_buffer_mode_` 准确复现旧 clean 门；`esp_anchor_read` 排除 promotion。**问题**：plan/emit 的 `pending_.empty()` 口径不一致（S2）；大帧新资格 latent duplicate/zero（S3）。
- `plan_memory`/`plan_x87_memory`/LEA：归一化块在所有 pending/reserve/alias/shape 之后、General/EspRelative fail 之前；递归 EBP 会走原有 frame 路径；segment/非 32 位/index=ESP/EBP 仍拒绝。`plan_x87_memory` 顶部已拒绝任何 segment override，故其归一化块无需重复 segment 检查（合理）。LEA 的 `!esp_relative_pending_write_shape` 对 LEA 通常恒真但无害。
- `read_operand`：ESP 新路径在 Reg 分支块最前；对 16-bit 加 mask；**缺 pending 检查（B2）**；对 `mov [mem],esp` 的 pending is_addr_slot 特例仍在 `lower_instruction` 中先于 read_operand（`lower.cpp:22096+`），与 `esp_slot_by_mov_` 路径可保持一致的 addr-slot 场景。
- 发射：`emit_body` 在 dyn 时不发 frame 存储；`run()` 新分支 `FrameScope(frame_bytes_)+frame_buf_ptr[_uninit]+dyn_esp`（`lower.cpp:24033+`）只发一次；`dyn_esp` 唯一；`frame_buf` 只由该分支或 emit_body 一处声明（全 after 函数扫描通过）；`frame_buf_ptr_uninit` 与 `frame_buf_ptr` 仅差 memset，检查相同（`runtime.hpp:160-188`）——语义正确，但 support stub 缺（S1），且无 runtime 新测试。
- `frame_buf_ptr_uninit` 的 runtime 代码未被 `age-engine-runtime-l0` 实测到（见 §5 说明），但 after generated 文件已用真实 runtime header 编译通过。

### 1.4 守卫审计

- 旧守卫更新（`git show 415922db -- tests/body_emit_guard.cpp`）：实际 5 个旧函数、1 个新函数。
  - `guard_frame_checks`：StandardEbp `mov eax,esp` 从 `FrameRegisterRead` 改为 `rt::addr32(frame_buf+0x10)` 正例——符合新模型（frameless EBP 负例保留）。
  - `guard_frame_register_saved_esp_store`：StandardEbp 负例改正例；EhEbp/frameless 负例保留。
  - `guard_frame_indexed_buffer`：bare EBP 负例改正例；disp>=0/frameless/index=EBP/FS-GS 负例保留。
  - `guard_frame_indexed_lea`：bare EBP / ESP-base 改正例；disp>=0/index=EBP/FS-GS/frameless 仍保留。ESP-base 从编译期 fail 变运行时检查（S5）。
  - `guard_esp_slot_mov_to_ebp_local` 3a/3c 改正例；**3b 改弱（B2）**；原 `no active EspSlot` 负例消失，不是被等价的新负例替代（新负例没有覆盖「pending 未 materialize 时取 ESP 值」）。
- 新 `guard_unified_stack_anchors`（`12706-13015`）：覆盖 sub_4DA000 形、EBP/ESP 同坐标、framed ESP arg、probe-in-D/关系、clobbered read、未知**直接** call、index、cross-EBP、FS/GS、pending LEA、dyn 非 pending、空帧 indexed LEA、`call [ebp-d]`。没有恒真/不可达断言；`check(!has(r, "esp"))` 较弱但当前成立。**缺**：间接调用未知栈效果（B1）、ESP 值物化 + pending 未 materialize（B2）、大帧非 dyn 双声明、probe/大帧/非收敛组合。
- `guard_local_promotion`、`guard_frame_buffer_layout` G1/G2/G4/G4b/G4c/G5/G6/G6b/G6c/G6d/G7、`guard_frame_scope_emission` 等未改且通过；`guard_x87_helpers`/`guard_s2c_fs_helpers`/`guard_manual_pop_keeps_pending` 仍绿。

### 1.5 生成物语义核对（本地临时快照 `before → after`，未入库）

- **总览（命令：PowerShell 解析 `manifest.tsv`/按 `// 0xEA` 比较函数块）**：
  - manifest：`emitted_auto 5227→5231`、`emitted_local_manual 196→192`、`manual rows 631→614`、**auto→non-auto=0**。
  - 函数块变化 **52** 个；`manifest` 变化 6 行：4 个 manual→auto（`004B06D0`、`004DA000`、`004E70FD`、`0050C87B`）、2 个 reason 重分类（`004F7C70`、`004F9AB0` 的 `esp_relative→form_unsupported`，spot 数/状态不变）。
  - 11 个 `functions_*.cpp` 文件有变化；全部 11 个 changed after 文件用真实 runtime header 编译到临时 obj 均 exit 0（见 §5）。
  - 除存储变化 6 个函数外，其余 changed 函数的 `frame_buf[...]` 声明大小不变（脚本比较）；4 个 dyn 转 pointer 函数声明大小与旧 host buffer 一致（0x30/0x40/0x120/0x70）。
- **`0x004DA000`**：after 有 `rt::FrameScope frame_scope(0x00007f40u);`、`std::uint8_t* const frame_buf = rt::frame_buf_ptr_uninit(0x00007f40u);`、唯一 `dyn_esp`；无 `alignas frame_buf`、无 `MANUAL`；11 处 `rt::frame_indexed_offset(0x00007f40u, ...)`（7 lea + 4 fld；disps `-0x7E08`/`-0x7EE4` 均在 `[-0x7F40,0)`）；固定访问改用 `frame_wr32/frame_rd32`，`dyn_esp` 写入偏移 0x4C（对应 `EBP-0x7EF4`）；与 listing `0x4DA000-0x4DAE22` 的指令/D 相符。语义正确。
- **dyn+frame 存储变化**：`005085DE`(0x120)、`0050C4D0`(0x70)、`004EAB30`(0x30)、`004EF131`(0x40) body 除声明块外无变化，改用零化 `frame_buf_ptr`；旧 host `frame_buf[]={}` 换成 guest frame stack，零化保持；`004DA000`/`004E2130` 旧 FrameScope 未零 → 用 `frame_buf_ptr_uninit`，地址布局一致（`004E2130` FrameScope 0x80 不变）。无重复声明/未初始化顺序问题。
- **抽样其余 46 个**：`0046FB90`（646→0 行变换；frame_buf 偏移 = D-d 一致，64-bit 旧两段 `wr32` 合成 `frame_wr64`，字节序等价）、`004B06D0`（4→0；1 个 LEA + 3 个 indexed 全走 `frame_indexed_offset(0x1680,...)`，D 不变）、`004E2130`（FrameScope/offset 不变）、`004E6C40`（固定访问改 typed，D=0x40 不变）、`004E71D4`/`0050D260`（文本替换 → typed，等价）、`004F7C70`/`004F9AB0`（仅 reason 文案，仍 MANUAL）。
- **`0x004E70FD` / `0x0050C87B`**：见 S7；`4E70FD` 从 `frame_buf[0x40]` + `wr32(anchor+0xfffffff4u, anchor+0xffffffc4u)` 合理；`50C87B` 是 B2 的 pending 地址物化实例，修复 B2 后应重新评估其 auto。
- **未覆盖**：未接 `--optimistic-indirect-pending` 再生成（未确认 CLI 可单独生成到另一目录，避免覆盖他人产物）；`generated/` 在 HEAD 仍是旧基线（ignored），`runtime-l0` 编译的是旧 generated，不能验证 after 生成物；本复审以临时 obj 编译 changed after 文件替代验证（全部通过）。validator/整机运行未做。

---

## 2. 实测记录（命令与结果）

工作目录 `apps/age-engine`，构建树 `out`（RelWithDebInfo，clang-cl）。

**构建**：
```
cmake --build out --target age_engine_body_emit_guard age_engine_body_abi_guard age_engine_group_corpus_guard age_engine_runtime_l0_guard
```
成功（24 步；runtime-l0 目标重新编译了 16 个 generated 文件——注意生成目录是旧基线）。

**具名测试（clean 状态，最终初测与还原后复测）**：
```
ctest --test-dir out --output-on-failure -R "^age-engine-body-emit$|^age-engine-body-abi$|^age-engine-group-corpus$|^age-engine-runtime-l0$"
```
结果：4/4 Passed（body-emit 0.12–0.23s，body-abi 0.02s，group-corpus 0.04s，runtime-l0 16.6–18.0s）。`runtime-l0` 用的是旧 `generated/`（HEAD 未重新生成）——这是**覆盖限制**，不是新生成物实测。

**变异实测（每处单独：改 lower.cpp → 重建 guard → body-emit 必须红 → `git checkout` 还原 → 哈希确认 → 重建并复跑绿）**：

1. **probe 从 relation 消失**（`lower.cpp:9455`，`state.delta -= probe_bytes;` → `state.delta -= 0;`，临时注释 `MUTATION REVIEW`）：
   - 重建后 `ctest -R age-engine-body-emit` → **Failed**：3 条 red
     ```
     FAIL unified anchors static probe esp coordinate: auto status (emitted_local_manual)
     FAIL unified anchors static probe esp coordinate: no manual spots
     FAIL unified anchors static probe esp coordinate: [esp+4] == EBP-0xC
     ```
   - 还原 `git checkout -- apps/age-engine/src/codegen/emit/lower.cpp`；`git hash-object` = `fb47a6835b0614aaa208f7255e32d0ceb552a9c9`（与改前一致），`git diff --check` 空；重建并复跑 body-emit **Passed**。
2. **把 clobbered/unknown ESP 当成 EBP**（`lower.cpp:9288`，`if (rel.anchor != 1) return false;` 前加 `if (rel.anchor == 0) { *ebp_delta = 0; return true; }`）：
   - body-emit → **Failed**：
     ```
     FAIL unified anchors clobbered esp: [esp+8] stays EspRelative
     FAIL unified anchors clobbered esp indexed: [esp+ecx*4-0x10] stays EspRelative
     FAIL unified anchors unknown call effect: [esp+8] stays EspRelative
     ```
   - 还原后哈希 `fb47a683...`、status/diff 干净；重建并复跑 **Passed**。
3. **去掉 promotion 的 ESP-anchor 排除**（`lower.cpp:3938`，`std_anchors ? (clean && !esp_anchor_read) : clean` → `std_anchors ? clean : clean`）：
   - body-emit → **Failed**：
     ```
     FAIL frame reg saved-esp store: StandardEbp ESP value store emitted
     FAIL esp_slot mov [ebp-4], esp StandardEbp 3a: ESP anchor value written to the local
     FAIL esp_slot mov [ebp-4], esp StandardEbp 3b: push-adjusted ESP anchor written to the local
     ```
   - 还原后哈希 `fb47a683...`、status/diff 干净；重建并复跑 **Passed**。

**临时守卫探针（非产品变异，已 `git checkout -- apps/age-engine/tests/body_emit_guard.cpp` 还原，hash `72903041a078c23615da981d40c58357f209ecf8` 与改前一致）**：
- 加入 `call edx; [esp+4]` 与 `push eax; mov [ebp-4],esp; ...` 探针：`REVIEW indirect call status=1 spots=1 esp4spot=0`（B1）；`push eax; mov ebx,esp; mov ecx,[ebx]` → `status=0 spots=0`，生成 `ebx = (addr32(frame_buf+0x10)+0xfffffffcu); ecx = rt::rd32(ebx);`（B2）。
- 最终恢复：`git status --porcelain` 空、`git diff --check` 空、`git diff --stat` 空。

**after 生成物编译核验**：对 11 个 changed after 文件用 ninja 记录的真实 `clang-cl` 参数（`-DAGE_ENGINE_USE_RUNTIME=1`，`-I .tmp/esp-impl-out/after` 优先）逐个 `-c` 到 `.tmp` 临时 obj，全部 `exit=0`（02/04/05/06/07/08/09/12/13/14/15）。未验证未变化 5 个文件；未做链接/运行。

---

## 3. 风险与未覆盖

1. **语义风险（已发现）**：B1 间接调用未知栈效果被当作无效果；B2 ESP 值物化出未 materialize pending 槽；这是本轮必须修的。
2. **范围**：52 个函数 body 变化；其中 46 个是「bare EBP/ESP 不再 veto frame image」带来的 `frame_base` 文本替换→typed `frame_buf` 等价改写，属预期；另外 6 个函数存储变化（含 4 个旧双存储 + `004DA000`/`004E2130`）。没有出现 auto→manual；`manual` 减少。
3. **性能/体积**：46 个函数的 frame 访问从 `rt::wr/rd32(addr32(frame_buf+D)+off)` 变成 `rt::frame_wr/rd32(frame_buf, D-off)`，多一层 `frame_*` helper 内联，理论上等价或更优；64-bit 合并减少指令；4 个函数由 host stack 移到 guest frame stack（默认 1 MiB frame stack，D=0x30..0x120，量小）；`004DA000`/`004E2130` 原已用 FrameScope，D 不变；`frame_buf_ptr_uninit` 去 memset 反而节省。新增的 `frame_indexed_offset` 运行时调用 15 处（`004DA000` 11、`004B06D0` 4）是既有 EBP-indexed 的同一路径；无额外新 helper 除 `frame_buf_ptr_uninit`。
4. **与 SEH/fuzzy/EhEbp/frameless/MMX/x87 的交互**：R1 之外；passed guards include those；`guard_frame_register_saved_esp_store`/`guard_x87_helpers`/`guard_s2c_fs_helpers`/`guard_manual_pop_keeps_pending`/`guard_fuzzy_sp_frame_lowering`/`guard_dyn_alloca_cross_jump`/`guard_alloca_probe_lowering` 全绿。尚未验证 after 生成物中的 EhEbp/fuzzy 函数（changed 函数中未见 EhEbp/fuzzy 存储变化，`run()` 新 else-if 对任意 frame kind 生效是潜在风险，见 S3/R1）。
5. **`frame_buf` 表达式统一**：`frame_wr64` 合并等价；`frame_buf_ptr_uninit` 零化差异按 `legacy_frame_buffer_mode_` 正确区分；无重复 `frame_scope`/`dyn_esp` 声明（扫描完全部 after 函数；编译 11 个 changed 文件通过）。
6. **未覆盖**：未运行 generator 本身（只比较已生成 before/after）；未运行 validator；未做整机/真实游戏行为验证；未做 `--optimistic-indirect-pending` 再生成；`runtime-l0` 编译的是旧 generated（见 §2）；未编译 unchanged after 的 5 个文件；未验证非 runtime stub 模式（S1 已知会红）。
7. **生成物断言**：本复审引用的 all changed after 编译用真实 runtime header；`support.hpp` stub 的缺口是静态检查发现的。

---

## 4. 建议处置顺序

1. 修 B1（非 Direct / `branch_target` 空 Call → Unknown），补间接调用负例（`call edx; [esp+4]`，及 `call [esp+...]`）。
2. 修 B2（ESP 值物化/地址逃逸检查 pending materialization；`pending_.nonempty() && !top.is_addr_slot` fail-closed 或 materialize），恢复 3b 真负例，补 `push/mov/deref` 与 `mov [mem],esp` 负例；复核 `0050C87B`/`004E70FD` 的 auto 结论。
3. 补 `render_support_header` 的 `frame_buf_ptr_uninit` stub 与 `guard_support_header` 断言（S1）。
4. 修 S4（relation 非收敛显式禁用新的 std-anchor 行为）、S3（大帧非 dyn 的单一声明/零化策略；R1 的 frame-kind 门）、S2（check/emit `pending_.empty()` 口径一致）。
5. 决策/记录 S5（ESP-base indexed 从编译期 manual→运行时 abort）；补 clobbered-write-shape 负例（S6）；补大帧/非收敛/`frame_buf_ptr_uninit` guard。
6. 修复后重跑具名 4 项 + 重新生成并 diff `manifest.tsv`/`manual.tsv`；建议用一段真实生成物编译（或临时替换 generated）验证 after 输出，而非只跑旧 generated 的 runtime-l0。

---

# 第二轮复审（`9bca747d` + `4c73e60b`，HEAD `4c73e60b`）

- 复审对象：`9bca747d fix(age-engine): fail closed on indirect calls and pending ESP materialization`（lower.cpp +54、render.cpp +1、guard +141）与 `4c73e60b test(age-engine): tighten clobbered-ESP write-shape guard`（guard +11/-5）；baseline 为第一轮基线 `before/`（`415922db` 相对父提交的未改生成物）。
- 工作树仍只读；做了临时守卫探针与 3 处 lower.cpp 变异，均已逐字还原（哈希核对见 §R2-5）；最终 `git status --porcelain` 空、`git diff --check` 空。
- **结论：不放行（剩 1 项阻断：B2 的 EspSlot/addr-slot pending 残留）**。B1 与 S1–S7 的处置、守卫与生成物复核总体通过；但 `read_operand` 的 pending 门只拦 `!top.is_addr_slot`，在 EspSlot（`is_addr_slot=true`）路径下仍把 relation 值当 ESP 值物化，与既有 `esp_slot_by_mov_`/pending bridge 的 EspSlot 地址不一致；**3c 正例本身就生成了同一指令点上两个不同的 ESP 值**（证据见 R2-1）。若父级明确把该项接受为 Stage3（EspSlot 坐标修正）遗留，则其余可放行。

## R2-1 阻断项

### R2-B1b（新发现，残留 B2）ESP 值在 addr-slot/EspSlot pending 下与 EspSlot bridge 不一致；3c 正例自证

- 代码：`Lowerer::read_operand` 的门（`lower.cpp:12583-12586`）是
  `const bool pending_blocks = !pending_.empty() && !pending_.back().is_addr_slot;`
  即 pending 顶为 EspSlot（`is_addr_slot=true`）时仍走 relation 值；而 `lower_instruction` 中 `mov reg,esp`/`mov [ebp-d],esp` 的既有 bridge（`22096-22126`）用的是 `pending_.back().value`（EspSlot 地址，`frame_base - frame_neg_offset`）。
- 证据（临时在 `3c` 后打印生成物，已还原）：guard `esp_slot mov [ebp+0Ch], esp StandardEbp 3c`（`body_emit_guard.cpp:19661+`）现在 `require_no_manual` 通过，生成：
  ```
  alignas(16) std::uint8_t frame_buf[0x60] = {};
  eax = ecx;
  ecx  = (rt::addr32(frame_buf + 0x60) + 0xffffffa4u) + 0x00000000u;  // EBP-0x5C = EspSlot bridge
  arg1 = (rt::addr32(frame_buf + 0x60) + 0xffffffc4u);                 // EBP-0x3C = relation 值
  ```
  该 fixture 为 `push ebp; mov ebp,esp; sub esp,0x20; ... sub esp,0x1C; mov ecx,esp; mov [ebp+0Ch],esp`；真实 `ESP = EBP-0x3C`，两条连续的 ESP 读却得到 `EBP-0x5C` 与 `EBP-0x3C`。`mov ecx,esp` 由 `esp_slot_by_mov_` 给 EspSlot 值（旧 `frame_neg_offset` 盲接），`mov [ebp+0Ch],esp` 由新 relation 给真实 ESP 值；同一寄存器值分裂。
- 性质：这不是「pending 未 materialize」问题（EspSlot 已 materialize），而是新 relation 值与既有 EspSlot 坐标（`frame_neg_offset` 从 `frame_bytes_` 盲接：`run()` `23231-23266` 的旧语义）在**同一函数内混用**。第一轮设计复审已指出：Stage2 不应让 relation ESP 值与 EspSlot 地址并存；Stage3 才修 EspSlot 坐标。第一轮 415922db 把 3c 从负例改成正例时已引入该分歧，本轮 B2 只用 `!is_addr_slot` 门未解决它。守卫 3c 只断言 `arg1` 文本，没有断言 `ecx` 与 `arg1` 相等，因此没有抓住。
- 建议处置（三选一，必须有明确选择）：
  1. **最小安全**：`pending_blocks = !pending_.empty()`（或至少对 top 为 addr-slot 也不允许 relation 值），使 3c 回到 fail-closed/manual；同时把 3c 改成负例（或断言 fail-closed）。这样不放松未 materialize/EspSlot 边界。
  2. 当 top 为 addr-slot 时，`read_operand` 返回 `pending_.back().value`（与 bridge 一致，ESP 值统一为 EspSlot 地址），但仍保留旧 EspSlot 坐标近似；需同步调整 3c 期望值（`arg1` 也应得到 `EBP-0x5C`），并在 Stage3 再修绝对坐标。
  3. 直接在本轮修 EspSlot 坐标（把 `frame_neg_offset`/pending 地址改为分配点 relation 坐标，即原 Stage3 的一部分）；这是最正确但改动大、需重审 `guard_esp_slot_*` 全部正例。
- 补充：`pending_blocks` 只检查栈顶；若 top 是 addr-slot、其下还有非 addr-slot 的 pending（例如先 push 再 EspSlot），ESP 值虽指 top，但通过 ESP±disp 访问下方未 materialize 槽仍可能错误；改成 `!pending_.empty()` 亦可一并规避。请至少确认这一组合。

## R2-2 B1 / B2 / S1–S7 逐项核验

| 项 | 结论 | 证据/复核 |
|---|---|---|
| **B1** 非 Direct/无目标 Call → Unknown | **落实** | `analyze_stack_relations` 中 `Op::Call` 先检查 `branch != Direct || !branch_target` → `unknown_state()`（`lower.cpp:9426-9434`）；新守卫 `unified anchors indirect call` 断言 `call edx` manual、`[esp+4]` `EspRelative`、无 `frame_buf/frame_indexed_offset`（guard `13024+`），通过。我临时把该分支改成 `return state`（旧行为）→ body-emit 红 2 条（`[esp+4]` 非 EspRelative、出现 frame_buf/helper），还原绿。已知直接 call 栈效果未知仍走 `callee_stack_effect` unknown → Unknown。 |
| **B2** `read_operand` pending 门 | **部分落实（残留见 R2-1）** | 非 addr-slot 门已加（`12583-12586`）；新守卫 `unified anchors pending ESP value`（`push eax;mov ebx,esp;mov ecx,[ebx];call`）断言 `FrameRegisterRead`@`kEntry+9`、无 anchor/frame_buf；undo gate（`pending_blocks=false` 变异）→ body-emit 红 4 条（B2 两条 + 3b 两条），还原绿。`esp_slot_mov_to_ebp_local` 3b 已恢复真负例（断言 `EmittedLocalManual`+`FrameRegisterRead`@`kEntry+12`+无 anchor）；3a 正例保留；3c 正例保留但产生 R2-1 分歧。`mov [mem],esp` 非负 disp/非 EBP 负 disp 走同一 `read_operand` 门；[ebp-d] 负 disp + addr-slot 仍走既有 bridge，未见变化。 |
| **S1** support stub | **落实** | `render.cpp:223` 加 `frame_buf_ptr_uninit` stub；`guard_support_header` 断言两个 stub 均在 non-runtime 分支（`body_emit_guard.cpp:3901+`）；用 `-DAGE_ENGINE_USE_RUNTIME` **去掉**编译 `after/functions_12.cpp` → exit 0。`after/support.hpp` 已含该 stub。 |
| **S2** plan/emit 门 | **只记录未统一（可接受但仍是已知不一致）** | 代码只在 LEA 归一化前补注释（`10174+`），行为未改；新增负例 `push eax; mov ecx,[esp]` 断言 `EspRelative`、无 frame_buf，body-emit 绿。check（`!emit_active_` 为空）与 emit 的 `pending_.empty()` 差异仍存在；最终产物 fail-closed，但 plan/check 可能给不必要 frame image。详见残余建议。 |
| **S3** 大帧非 dyn 单一声明 | **落实并有守卫** | `emit_body` 条件改为 `!(uses_dyn_alloca_16_ && std_stack_anchors_active())`，大帧 ptr 选择 `legacy_frame_buffer_mode_ ? frame_buf_ptr : frame_buf_ptr_uninit`；`run()` 新增 `!uses_dyn && frame_buffer_mode_` 空分支避免重复 FrameScope；新守卫 `unified anchors large non-dyn frame image` 断言 `FrameScope`/`frame_buf_ptr_uninit` 各 1、`D=0x10010`、`rt::frame_base()` 保留、无 host frame_buf（guard `13118+`）绿。残余 fuzz/`frame_usage` 与 `buf_size` 取值边界见 R2-6。 |
| **S4** 非收敛 fail-closed | **落实（代码）** | 新增 `stack_rel_valid_`，初始 false，只有 `converged` 后才 `stack_rel_before_.assign` 并置 true；`std_stack_anchors_active()` 要求 `stack_rel_valid_`（`lower.cpp:9289+`）。无非收敛夹具（按要求无夹具可说明），以代码审查确认；不收敛时新的 plan/read/emit 分支不会激活。 |
| **S5** ESP-base indexed 语义变化 | **未改代码（视为已接受）** | `guard_frame_indexed_lea` 仍为运行时 `frame_indexed_offset` 检查正例（sp 风险记录不变）。本轮提交没有修改/注释这一决策；如要留痕需另补文档。 |
| **S6** clobbered write-shape | **落实并有守卫** | `plan_frame_usage` relation-unknown 分支新增：`rel.anchor != 3` → `feasible=false; continue`（`lower.cpp:3716-3730`），只有 DynEsp 保留 pending shape；新守卫 `unified anchors clobbered write shape`（`mov esp,eax; fstp [esp+4]` + indexed read）断言 `FrameIndexed`@6、`EspRelative`@14、无 frame_buf/helper。我把该条件改成永假（`rel.anchor == 99`）→ body-emit 红 2 条，还原绿。 |
| **S7** 复核 | **合理** | `004E70FD` 仍 `emitted_auto`（值 EBP-0x3C 在 D=0x40 内；该点 pending 为空，无 B2 泄漏）；`0050C87B` 回 `emitted_local_manual frame_register_read`，与 `before` manifest/body 一致；`004B06D0` 回 baseline（manifest/body 均等于 `before`，不再 auto）；`0050C87B`/`004B06D0` 当前与改前完全一致，符合“相对基线不变”。 |
| **R1** emission 路径门 | **落实** | `emit_body` 与 `run()` 的 dyn+frame 统一路径都追加 `std_stack_anchors_active()`；EhEbp/fuzzy 的 dyn+frame 回旧双存储：`0x004EAB30`、`0x004EF131` 的 after 函数块与 before **逐字相等**（脚本比较 equal=True，不在 36 个 changed 中）；`005085DE`/`0050C4D0`（StandardEbp）统一为 `FrameScope(D)+frame_buf_ptr(D)`；`004DA000`/`004E2130` 用 uninit（旧 FrameScope 不零化）。 |

## R2-3 守卫强度

- 新守卫断言均对应可观测输出/状态：B1（status + spot EA + reason + 无 frame_buf/helper）、B2（status/reason@EA + 无 anchor/frame_buf）、S2（EspRelative + 无 frame_buf）、S6（两个 spot EA/reason + 无 frame_buf/helper）、S3（`count==1`、D、无 host buffer、`frame_base()` 保留）。无恒真/不可达断言发现；`check(!has(r,"esp"))` 仍是较弱断言但当前成立。
- 实测 3 处新变异全部红（见 §R2-5），说明这些断言不是纸面；未独立重建旧 lower 来核对实现者“9–11 项 red”的具体条数（只做了当前守卫的红/绿验证）。
- 守卫 3c 是弱点：只断言 `arg1` 文本，未断言同一函数 `ecx`/`arg1` 的 ESP 值一致（见 R2-1）。
- 3b 已恢复真负例（status manual + reason + 无 anchor），本轮 B2 变异也证明它会红。

## R2-4 生成物复核（`before → after`，after 时间戳 03:28）

- `manifest`：before `emitted_auto=5227 / emitted_local_manual=196 / host_override=127`，manual rows 631/196；after `5229 / 194 / 127`，manual rows **619/194**；**auto→non-auto=0**。变化行 4 行：`0x004DA000` manual→auto（11→0）、`0x004E70FD` manual→auto（1→0）、`0x004F7C70`/`0x004F9AB0` `esp_relative→form_unsupported`（11→11，仅 reason）；`0x004B06D0`、`0x0050C87B` 与 before 相同（未净变化）。
- body 变化 36 个函数（脚本按 `// 0xEA` 块比较）：其中 4 个 dyn 变化 `004DA000`、`004E2130`、`0050C4D0`、`005085DE`（storage 变化同 R1 表）；其余为 `frame_base` 文本/offset→typed `frame_buf` 等价改写（抽样：`004E6C40`、`004E71D4`、`00497880`、`004AC660`、`004AEEA0`、`004303C0` 仍只是 frame 访问形态/64-bit 合并；无声明大小变化）。`004F7C70/004F9AB0` 仅 trap reason 文案。
- `0x004DA000`：after `FrameScope(0x7f40)+frame_buf_ptr_uninit(0x7f40)+dyn_esp` 各 1、无 `alignas frame_buf`、无 MANUAL；`frame_indexed_offset` 11 处（7 lea + 4 fld，均 `0x7f40` 的合法 offset）；`dyn_esp` 写入 frame offset 0x4C（EBP-0x7EF4）；与 listing `0x4DA000-0x4DAE22`/D 一致。
- 4 个 dyn+frame：`005085DE`(0x120)、`0050C4D0`(0x70) 旧 host `frame_buf[]={}` → 零化 `frame_buf_ptr`；`004DA000`/`004E2130` 旧 FrameScope 未零 → `frame_buf_ptr_uninit`（`004E2130` FrameScope 0x80 不变）；`004EAB30`/`004EF131` 已回旧双存储（与 before 块相等）。
- 编译核验：全部 11 个 changed after `functions_*.cpp`（02/04/05/06/07/08/09/12/13/14/15）用真实 runtime header（`-DAGE_ENGINE_USE_RUNTIME=1`）编译到 `.tmp` 临时 obj，全部 exit 0；stub 模式（去掉该宏）编译 `functions_12.cpp` exit 0（S1 验证）。
- 仍未覆盖：`generated/`（ignored）在 HEAD 仍是旧基线，`runtime-l0` 不编译 after 生成物；未做整机/validator/最优 indirect 再生成。

## R2-5 本轮实测与还原

- 构建：`cmake --build out --target age_engine_body_emit_guard age_engine_body_abi_guard age_engine_group_corpus_guard age_engine_runtime_l0_guard` → `ninja: no work to do`（构建树已是 HEAD）。
- 具名测试（clean）：`ctest --test-dir out --output-on-failure -R "^age-engine-body-emit$|^age-engine-body-abi$|^age-engine-group-corpus$|^age-engine-runtime-l0$"` → **4/4 Passed**（body-emit 0.15s、body-abi 0.02s、group-corpus 0.04s、runtime-l0 16.33s）。同第一轮声明：runtime-l0 编译的是旧 generated。
- 变异（每处单独改→重建 guard→body-emit 红→`git checkout` 还原→哈希确认→重建复跑绿）：
  1. **B1** `lower.cpp:9431` 的 `return unknown_state()` → `return state`（非 Direct/无目标保持旧行为）：FAIL `unified anchors indirect call: [esp+4] stays EspRelative`、`... no frame_buf / helper`；还原后 lower hash `a831873b984bdf2896d2d6d96987ef2393d9959e`、status clean、绿。
  2. **B2** `lower.cpp:12583-12584` `pending_blocks = ...` → `false`（去掉 pending 门）：FAIL `unified anchors pending ESP value: mov ebx,esp fails closed`、`... no ESP anchor materialized / frame_buf`、`esp_slot ... 3b: unmaterialized pending slot stays fail-closed`、`... 3b: no ESP anchor materialized`（4 红）；还原后 hash 一致、绿。
  3. **S6** `lower.cpp:3727` `if (rel.anchor != 3)` → `if (rel.anchor == 99)`（clobbered write-shape 放行）：FAIL `unified anchors clobbered write shape: indexed read stays FrameIndexed`、`... no frame_buf / helper`（2 红）；还原后 hash 一致、绿。
- 临时守卫探针（打印 3c 输出，已 `git checkout -- tests/body_emit_guard.cpp` 还原，guard hash `affbee7bdc1ce2842eaebcf972b31a26642011eb`）→ 发现 R2-1；还原后 guard 复跑 Passed。
- 收尾：`git status --porcelain` 空、`git diff --check` 空、`git diff --stat` 空。

## R2-6 残余风险/建议（非本轮阻断或需拍板）

1. **R2-1 的变体**：`pending_blocks` 只看栈顶 addr-slot；若 top 是 addr-slot 而其下有非 addr-slot pending，ESP 值虽指向已 materialize 槽，但 ESP±disp 仍可能触及未 materialize 槽；改 `pending_.empty()` 最稳。
2. **S2 实际未统一**：check（`!emit_active_`）乐观与 emit 的 `pending_.empty()` 差异仍在；plan/check 可能启用不必要的 frame image（guard pending LEA 即例）。最终 fail-closed；若要彻底一致，统一两者的 pending 判定或把 plan 也做 pending 不可知保守处理。
3. **S3 的取值边界**：`emit_body` 按 `max(frame_total_bytes_, frame_bytes_)` 决定 host vs FrameScope，而 `run()` 第一分支按 `frame_usage.frame_bytes`（含 scan）决定；若 scan 超过 64KiB 而 `frame_bytes_` 不超（例如大静态 probe 不计入 D，但 ESP anchor/`frame_base()` 的 scan 偏移大于 cap），`run()` 会进空分支而不做 `frame_base()` 文本替换，emit_body 只有 host `frame_buf[]` → 运行时 `frame_base()` 可能无 FrameScope。当前 after 语料未出现（36 个 changed 中无 host frame_buf + 残留 frame_base 的函数）；建议统一两处尺寸判定并加守卫。
4. **`pending_blocks` 与 `read_operand` 的其他 ESP 源**：除 `mov` 外，`push esp`/`cmp`/算术读 ESP 等也走该门；本轮守卫只覆盖 `mov ebx,esp` 与 `mov [ebp-4],esp`。建议补 `push esp`/`add eax,esp` 在 pending 下的负例。
5. **S5 留痕**：代码未标注 ESP-base indexed 从编译期 manual 到运行时 abort 的裁决；建议在需求/文档或代码注释记录。
6. **未覆盖**：未重建旧 lower 复核“9–11 项红”的完整清单；未跑 generator 重新生成；未跑 validator、整机；`runtime-l0` 非 after 生成物；未做 `--optimistic-indirect-pending`。建议修复 R2-1 后由实现者最终重新生成并做一次 after 生成物的实际构建/运行。

---

# 第三轮复审（targeted；`c14d2f7c`，HEAD `c14d2f7c`）

- 范围：只核 R2-B1b、守卫强度、S3 边界守卫、生成物复核、回归与 S2 残余。baseline 仍为 `before/`；`after/` 已更新（03:49 时间戳）。
- 状态：只读；临时守卫打印与 2 处 lower.cpp 变异均逐字还原；最终 `git status --porcelain` 空、`git diff --check` 空、`git diff --stat` 空。
- **结论：放行（无阻断）**。R2-B1b、S3 边界守卫落实；生成物/回归无新增回退。仅列建议项（见 R3-3）。

## R3-1 R2-B1b 核验：**已修**

- 代码：`Lowerer::read_operand` 的 ESP relation 分支改为 `const bool pending_blocks = !pending_.empty();`（`lower.cpp:12584`），任何 live pending（含 addr-slot/EspSlot）都不再用 relation 值；注释明确「Only a completely empty pending stack may use the relation anchor value」。
- 3c 探针（临时打印，已还原）当前输出：
  ```
  status=emitted_local_manual
  ecx  = (rt::addr32(frame_buf + 0x60) + 0xffffffa4u) + 0x00000000u;  // 只有 legacy EspSlot 值 EBP-0x5C
  // MANUAL @0x0040100D mov: frame_register_read
  ```
  `mov [ebp+0Ch],esp` 为 `frame_register_read` manual（`spot@kEntry+13`），不再出现 `arg1 = ...` 或 `0xffffffc4u`（relation 值 EBP-0x3C）；`mov ecx,esp` 仍保留 EspSlot bridge 值 `0xffffffa4u`。3c 已从正例改成**真负例**（断言 status/manual spot/无 relation 值/保留 legacy 值，不是只改文案）。
- 无 pending 的正例仍可用：3a、`guard_frame_checks`（`mov eax,esp` 正例）、`guard_frame_indexed_lea` 的 ESP-base 正例、`unified anchors sub_4DA000 shape` 等全部经 `age-engine-body-emit` 绿（构建后 4 项具名测试全绿）。

## R3-2 守卫强度与变异

- 新守卫（`body_emit_guard.cpp:13083+`）：
  - addr-slot pending 下 `mov ecx,esp`：断言 `require_no_manual`、输出含 `0xffffffa4u`、不含 `0xffffffc4u`；这是**一致性/legacy bridge** 断言（注记见 R3-3）。
  - `push esp` 负例：断言 `EmittedLocalManual`、spots 非空、无 `0xffffffc4u`。
  - `add eax,esp`（非 addr-slot top）与 `mov ecx,esp; add eax,esp`（addr-slot top）：断言 manual + `FrameRegisterRead` spot + 无 relation 值。
  - 3c 已改为真负例（见 R3-1）。
  - S3 边界：`host frame image large anchor` 断言 host `frame_buf[0x10]`、`(addr32(frame_buf+0x10)+0xfffefff0u)`、`!rt::frame_base()`、`!FrameScope`。
- **针对 R2-B1b 的变异**：把 `pending_blocks` 改回旧写法 `!pending_.empty() && !pending_.back().is_addr_slot` → `age-engine-body-emit` **红 4 条**：
  ```
  FAIL unified anchors addr-slot pending add eax,esp: fail-closed
  FAIL unified anchors addr-slot pending add eax,esp: no relation ESP value
  FAIL esp_slot mov [ebp+0Ch], esp StandardEbp 3c: addr-slot pending ESP store fails closed
  FAIL esp_slot mov [ebp+0Ch], esp StandardEbp 3c: no relation ESP value / arg1 materialize
  ```
  （实际条目名为 `esp_slot mov ... 3c`，4 条如上；说明 3c 与 add-slot 确实能红。）
  **观察**：`unified anchors addr-slot pending mov reg esp` 与 `addr-slot pending push esp` 在该变异下**没有红**（前者因 `mov reg,esp` 先走 lower_instruction 既有 pending bridge，根本不到 read_operand；后者 `push esp` 因其它 fail-closed 原因已 manual，也未产生 relation 值）。因此这两个用例不能区分 R2-B1b 门；真正守门的是 3c 与 add-slot。未发现恒真/不可达断言；`mov reg,esp` 的断言仍是有效输出检查（只是非该门敏感），建议注释改名/补能区分门的用例（非阻断）。
- **S3 旧行为变异**：把 `run()` 的 `host_frame_image` 改回旧 `frame_usage.frame_bytes <= kMaxFrameBytes`（模拟 9bca747d）→ body-emit **红 2 条**：
  `FAIL unified anchors host frame image large anchor: frame_base replaced`、
  `FAIL ...: no residual frame_base / FrameScope`。说明该守卫确实能抓旧行为，非恒真。
- 3b 已恢复真负例（上一轮验证）；3a/3c 现为 3a 正例 + 3c 负例，正向/负向边界清楚。

## R3-3 S3 边界、生成物与回归

- **run/emit_body 同源大小判定**（`lower.cpp:24055-24061`）：`frame_image_bytes = max(frame_total_bytes_, frame_bytes_)`，frame mode 时按它判 host/FrameScope（非 frame mode 仍按 scan）。这修复了上一轮 R2-6 第 3 条的「host frame_buf + 残留 frame_base」隐患；guard `host frame image large anchor` 绿且对旧判定红（见 R3-2）。残余边界：非 frame mode 仍按 `frame_usage.frame_bytes`，与该守卫无关（旧行为保持）；未发现新问题。
- **S2 残余**：本轮未改 `plan_memory` 的 `(!emit_active_ || pending_.empty())` 逻辑，也没有改注释/新负例以外的内容；check/emit 的 pending 门差异仍是已记录已知残余（代码注释 `lower.cpp:10174+`、上一轮报告、`unified anchors pending read` 负例）；按指示**不阻断**。建议后续把 plan/check/emit 口径统一或在需求/文档留一行「已知残余」。
- **生成物（before → after，03:49 快照）**：
  - `emitted_auto 5227→5229`、`emitted_local_manual 196→194`、manual rows `631→619`、**auto→non-auto=0**；变化行 4 行（`0x004DA000` 11→0 auto、`0x004E70FD` 1→0 auto、`0x004F7C70`/`0x004F9AB0` 仅 reason `esp_relative→form_unsupported`，11→11）。
  - body 变化 **36** 个函数（与第二轮相同集合；脚本按 `// 0xEA` 块比较）；dyn 变化仍为 `0x004DA000`、`0x004E2130`、`0x0050C4D0`、`0x005085DE`；无新增函数变化/回退。
  - `0x004DA000`：`FrameScope=1`、`frame_buf_ptr_uninit=1`、`dyn_esp=1`、`frame_indexed_offset=11`、`MANUAL=0`；与 `manifest` `emitted_auto` 0 spots 一致。
  - 4 个 dyn+frame 存储/零化语义同上一轮（StandardEbp 2 个统一 + 4DA000/4E2130 uninit；EhEbp 2 个已回旧）；`0x004E70FD` 仍 auto（无 pending 泄漏），`0x0050C87B`/`0x004B06D0` 与 before 块相等。
  - 未再逐文件重编译 after：上轮已用真实 runtime header 编译全部 11 个 changed after 文件 + stub 模式 `functions_12`；本轮生成物仅 `read_operand` gate 改动，未新增 helper/声明形式。
- **回归**：
  - `cmake --build out --target age_engine_body_emit_guard age_engine_body_abi_guard age_engine_group_corpus_guard age_engine_runtime_l0_guard` → `ninja: no work to do`（构建树已是 HEAD）。
  - `ctest --test-dir out --output-on-failure -R "^age-engine-body-emit$|^age-engine-body-abi$|^age-engine-group-corpus$|^age-engine-runtime-l0$"` → **4/4 Passed**（body-emit 0.15s、body-abi 0.02s、group-corpus 0.03s、runtime-l0 16.46s）。注：`runtime-l0` 仍编译旧 `generated/`（HEAD 未 regenerate），不能替代 after 生成物实测，同前两轮。

## R3-4 本轮变异/还原记录

1. **R2-B1b gate 回退**：`lower.cpp:12584` `pending_blocks = !pending_.empty()` → `!pending_.empty() && !pending_.back().is_addr_slot`；重建 guard → body-emit 红 4 条（见 R3-2）；`git checkout -- lower.cpp` 还原，hash `59a1dd1d4e6442a0d710466a9acbf4223ab7c1f0`；重建并复跑 body-emit **Passed**。
2. **S3 旧判定**：`lower.cpp:24058-24059` `host_frame_image` 改回 `frame_usage.frame_bytes <= kMaxFrameBytes`；重建 guard → body-emit 红 2 条（见 R3-2）；`git checkout` 还原（hash 同 `59a1dd1d...`）；重建并复跑四项 **4/4 Passed**。
3. 临时守卫探针（3c 输出打印，仅用于取证）已还原；guard hash `c4133a46df130549654dbe96a51250f2667b401c`。最终 `git status --porcelain` 空、`git diff --check` 空、`git diff --stat` 空。

## R3-5 残余建议（非阻断）

- `unified anchors addr-slot pending mov reg esp` 实际走 lower_instruction bridge，不经过 `read_operand` 门；`push esp` 负例也不对该门敏感。建议把前者注释改为「bridge 一致性」，或增加一个经过 read_operand 且能区分旧门的 fixture（3c/add-slot 已能红，当前覆盖足够）。
- S2 的 check/emit `pending_.empty()` 差异仍为已知残余；建议后续统一或写入需求/文档。
- S5（ESP-base indexed 运行时 abort）仍未留痕；未改代码。
- 未覆盖：未重新 generator/validator/整机；`runtime-l0` 非 after 生成物；未做 `--optimistic-indirect-pending`；上轮已编译的 11 个 changed after 文件未在本轮重新编译（本轮无新增 helper/声明形式，风险低）。
