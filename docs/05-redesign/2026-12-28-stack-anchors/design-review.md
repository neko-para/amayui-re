# 独立设计复审：统一 ESP/EBP 帧寻址模型（只读）

- 复审对象：[`design.md`](design.md)（原稿，485 行）；背景 `analysis.md`。
- 复审工作树：`E:\Projects\amayui-re`（main），HEAD `cc3b192d`。
  - `apps/age-engine/src/codegen/emit/lower.cpp` 与设计所记 `72ea8fd8` **相同**（`git log` 最后改动即 `72ea8fd8`）。
  - `apps/age-engine/tests/body_emit_guard.cpp` 在 `72ea8fd8..cc3b192d` 有 14 行无关改动（`git diff` 已核）；本复审引用的守卫行号以当前工作树为准。
  - `apps/age-engine/generated/**` 工作树干净（未重建）；本复审只读引用其既有生成物/`manifest.tsv`/`manual.tsv`。
- 方法：只读核对 `lower.cpp`、`validator.cpp`、`abi/body_abi.cpp`、`runtime/{age_engine_generated_runtime.hpp,frame_scope.cpp,arena_stack.h}`、`tests/body_emit_guard.cpp`、`generated/functions_*.cpp`、`generated/{manifest,manual}.tsv`、`corpus/disasm/files/*.lst`。
- **未改任何 tracked 文件、未 build、未 regenerate、未 commit、未动 dev**。本文不声称复审过任何实现。

---

## 0. 结论摘要

**设计方向成立**：把「是否用 frame image」从「base 寄存器是不是 ESP」改成「地址来源 / anchor 关系 / 区域可证明性」，并让 ESP、EBP、DYN_ESP 走同一套解析/发射，这个方向满足用户 2026-12-28 的裁决，不是路线 A 的形状豁免。

**但设计文本不能按现状直接进入实现**。有 4 组阻断级事实/边界问题，需先改设计或先让实现收敛到更小边界：

1. **【阻断】`compute_frame_depth` 并不含静态 `__alloca_probe` 的 probe bytes**。设计 §1.1/§3.3/§3.5/§4.2 把它当成「现行口径」并说要「保持相同（含 probe）」，自相矛盾。实际 `sub_4DA000` 的 `D=0x7F40` 来自固定访问 `A=0x7F34`；`P=0x24`（3 个保存 push=12 + 3 个结构 `sub esp,8`=24）。若真把 probe `0x7F34` 加进 `compute_frame_depth`，`P` 会变成 `0x7F58`，`D` 变成 `0x7F60`，不是设计所称的「也给出 0x7F40」。见 §1.1。
2. **【阻断】「统一后已有 emitted_auto 输出逐字节一致」不成立**。现在已经有 4 个 `frame_buffer_mode_ && uses_dyn_alloca_16_` 的函数同时发 `FrameScope`（`run()`）和 `frame_buf[]`（`emit_body()`）；其中 `0x005085DE`、`0x0050C4D0` 是 `emitted_auto`。设计 §3.4 会把它们的存储从 host `frame_buf[] = {}` 改成 `FrameScope(D)+frame_buf_ptr(D)`（并新增 `memset`），不是「只改变非 buffer 路径」。见 §1.2。
3. **【阻断】`D` 的 `A_frame` 定义过宽且与分期矛盾**。§3.3 说 `A_frame` 收「所有解析为 Frame 的访问」，会让 indexed 访问的静态 disp 扩张 `D`（现行 `A` **不**收 indexed 访问，indexed 越界由 `frame_indexed_offset` 运行时 abort 兜底）；§3.2/§3.3 又把 materialized EspSlot 纳入 `D`，但 EspSlot 的 `frame_neg_offset` 修正在 Stage 3——Stage 2 就会改 `D`/地址，自相矛盾。见 §1.3。
4. **【阻断】帧镜像启用条件与「保留标量提升」互相矛盾，且缺 anchor-only 的最小帧**。§3.3 把「有固定局部访问」算进 `frame_image_needed`，若照做，所有只有 `[ebp-d]` 直接访问的 clean 函数都会从 `local_<hex>` 变成 `frame_buf`，与同段「不会为统一模型把普通函数全改成 frame_buf」矛盾；现行条件是 `(!lea_offsets.empty() || has_indexed_frame_access)`。同时，只读 EBP 的函数需要 anchor 值，但 `D` 可为 0，现行行为靠 `scan_frame_usage` 给最小 16 字节；设计没有给 anchor-only 的最小存储规则。见 §1.4。

**推荐实施边界**（详见 §2）：Stage A 关系分析（先不喂旧字段）→ Stage B 共享 resolver + `plan_frame_usage` 去寄存器身份判据 + `plan_memory`/`plan_x87_memory` 用同一坐标 → Stage C **只**为「frame image + dyn alloca」和「anchor 值 materialization」统一存储/anchor。**Stage 3（pending 全坐标化 / EspSlot 坐标修正）与 Stage 4 对本轮 `sub_4DA000` 不需要**；若 Stage B 顺手改 ESP 值读取或 EspSlot，则会踩到现有 `guard_esp_slot_*` 的坐标一致性，必须推迟或一起做坐标修正（见 §2/§4）。

**R1–R6 结论**：R1 成立（但要显式按 `BodyFrameKind::StandardEbp` 且非 fuzzy 分流，EhEbp 也有 `frame_buffer_mode_`，不能顺带改）；R2 成立（需保留既有 pending/reserve 形状桥接，不要用新 relation 去覆盖 pending 读/EspSlot 值）；R3 前半有条件下成立（只收**非 indexed、relation 已知**的 ESP 派生固定 Frame 坐标；不改既有 clean 函数的 `D`），**EspSlot materialize 的 D 修正本轮不做**；R4 **不建议本轮统一 memset**，按来源路径分别保留零/不零语义（或加 no-zero accessor）；R5 同意授权，但 §3.8/§4.3 的守卫清单**漏了 5 组**（见 §4），`call [ebp-d]` 保持 fail-closed；R6 同意。

---

## 1. 事实核查（问题 1）

### 1.1 【阻断】`P` / 静态 probe / `D` 的口径是错的

**设计原文**：
- §1.1 表：`frame_bytes_ = round_up_16(max(P, A))`，`P` 来自 `compute_frame_depth`（结构 push/sub esp + **静态 `__alloca_probe` 的 probe bytes**）。
- §3.3：`P` 是现有 prologue/structural depth（**必须保持与 `compute_frame_depth` 相同，含 `mov eax,imm; call __alloca_probe` 的 probe bytes**）。
- §3.5：`D=0x7F40`（…**prologue 静态 probe 0x7F34 + 3 个保存 push 也给出 0x7F40**）。

**实际代码**：
- `Lowerer::compute_frame_depth()`（`lower.cpp:3441-3501`）只对 `states_[i].structural` 的 `is_sub_add_esp_imm`（`delta > 0`）与 `Op::Push` 累加；**不识别、也不累加 `call __alloca_probe`**。
- 静态 probe 的字节只在 `Lowerer::structural_analysis()` 的**局部变量 `esp_depth`** 里出现（`lower.cpp:4863-4886`、`5008+`、`5080+`）；它用于 prologue 形状识别，不进入 `prologue_frame_depth_`。
- 所有非 prologue 的 `sub/add esp` 在 `lower.cpp:5886-5891` 被继续标成 structural，因此 `compute_frame_depth` 会把它们算进 `P`。
- 另有两个 `structural_analysis` 细节：`target == kAllocaProbe8Ea` 会先 `break` 且顺手写 `dynamic_frame_probe_ea_`（`4587-4593`），若同一函数先出现 probe8 会截断 probe16 的探测；`run()` 末尾又只在 `dynamic_frame_probe_ea_ == 0` 时扫 `kAllocaProbeEa`（`23212-23220`）。这些是既有边角，不是本设计新增，但关系 pass 不能照搬「发现 8 就 break」。

**实测量化（`sub_4DA000`）**：
- 函数区间 `0x004DA000-0x004DAE22`（`sub_4DA000 endp` 在 `0x004DAE22`）。
- 结构 push：`push ebx/esi/edi`（`0x004DA01A/1B/1E`）= 12。
- 结构 `sub esp,8`：`0x004DA573`、`0x004DA5A8`、`0x004DA5E4` = 24（`sub_4DA000` 内唯一的三条；`0x4DAE33` 等属于下一个函数）。
- `P = 0x24`；最深的固定 `[ebp-d]` 访问是 `var_7F34`（`A = 0x7F34`）→ `D = round_up_16(0x7F34) = 0x7F40`。
- 生成物 `functions_12.cpp:17084-17100` 的 `rt::FrameScope frame_scope(0x00007f40u)` 与此一致。
- **若把 probe 0x7F34 加进 `P`**：`P = 0x7F34 + 0x24 = 0x7F58` → `D = 0x7F60`，不是 0x7F40。
- 另外设计 §3.5 的「`mov eax,0x7F34; call __alloca_probe → ESP = EBP-0x7F34`」对关系分析本身是对的；错的是把它当作 `compute_frame_depth`/`P` 的现行含义。

**判断**：这是设计文本的自相矛盾 + 事实错误；若实现照做会改变大量函数的 `D`/存储模式（见 §1.3 风险），并破坏「clean 函数 D/offset 不变」的回归目标。

**建议处置**：
- 在设计中把两个概念拆开命名：`frame_alloc_depth`（`D` 用；保持现行 `compute_frame_depth` 语义，**不含** probe）与 `esp_clobber/esp_probe`（关系用；必须含 probe）。绝不要让「关系里的 probe」经 `P` 回流到 `D`。
- `StackRelation` 中静态 probe 的转移必须只从 `structural_analysis` 已识别的 prologue 形状取值（`mov eax,imm` → `call kAllocaProbeEa`，中间只允许既有候选形状的 push/sub esp）；非结构/未知形状的 `call __alloca_probe` 仍按现行 `FrameModified` fail-closed（`guard_frame_buffer_layout` G7 就是这种负例，见 §4）。
- 加守卫固定「probe 不进 D」：例如 `mov eax,0x100; call __alloca_probe; lea eax,[ebp-0x10]` 的 `D` 仍应为 0x10 量级（不被 probe 推大）；再加一条正常 prologue probe 的回归。

### 1.2 【阻断】`frame_buffer_mode_` 与 `uses_dyn_alloca_16_` 的现有发射：不是「重复声明 `frame_buf`」，是**双存储**，且已有 auto 函数受影响

**实际代码/生成物**：
- `emit_body()`（`lower.cpp:22635-22655`）：`frame_buffer_mode_` 为真时，在 body 开头发
  - `buf_size <= kMaxFrameBytes` → `alignas(16) uint8_t frame_buf[buf_size] = {};`
  - 否则 → `rt::FrameScope frame_scope(...)` + `uint8_t* const frame_buf = rt::frame_buf_ptr(...)`。
- `run()`（`23453-23476`）：`if (frame_usage.uses_frame || uses_dyn_alloca_16_)` 时
  - `!uses_dyn_alloca_16_ && frame_usage.frame_bytes <= kMaxFrameBytes` → 仅当 `!frame_buffer_mode_` 才发 host `frame_buf[]`，并做 `rt::frame_base()` 文本替换；
  - `else`（包括**任何** dyn alloca）→ 发 `rt::FrameScope frame_scope(frame_usage.frame_bytes)`，dyn 时再发 `uint32_t dyn_esp = 0;`。
- 因此 **dyn + frame_buffer_mode_ + 小帧**时：`emit_body` 发 host `frame_buf[] = {}`，`run()` 又发 `FrameScope` + `dyn_esp`；此时 body 里没有 `rt::frame_base()`（固定访问全走 `frame_buf`），`scan_frame_usage` 得 `uses_frame=false`，所以 `run()` 实际发的是 **`FrameScope(0x00000000u)`**（`FrameScope` 会取整成 16 字节，`frame_scope.cpp:50-78`），`dyn_esp = frame_base - 16 - align(size)`，与真实 `EBP - D - align(size)` 不同。
- **当前工作树已有 4 个这样的函数**（`manifest.tsv` + `functions_*.cpp`）：
  - `0x005085DE` → `emitted_auto`（`functions_15.cpp:9695-9700`：`FrameScope(0)`、`dyn_esp`、`frame_buf[0x120] = {}`；`dyn_esp = frame_scope.alloca_16(eax)`）。
  - `0x0050C4D0` → `emitted_auto`（`functions_15.cpp:21884+`：`FrameScope(0)`、`dyn_esp`、`frame_buf[0x70] = {}`）。
  - `0x004EAB30` → `emitted_local_manual`（`FrameScope(0)` + `frame_buf[0x30]`；`frame_modified` 1）。
  - `0x004EF131` → `emitted_local_manual`（`FrameScope(0)` + `frame_buf[0x40]`；`frame_modified` 1）。
- **dyn + frame_buffer_mode_ + 大帧**才会出现两个 `frame_scope` 名（`emit_body` 与 `run()` 各发一个）→ 生成物无法编译。当前工作树没有这种函数（只有 `functions_04.cpp:20882` 一处 `frame_buf_ptr`，且不在这些 dyn 函数里），但这是潜在组合。
- `frame_buf_ptr()` 在 `age_engine_generated_runtime.hpp:135-151` 确实 `std::memset(ptr, 0, frame_bytes)`；`FrameScope` 构造（`frame_scope.cpp:50-78`）不清零。
- 设计 §1.2 第 10 条说「若 `frame_buffer_mode_` 且大帧则在 `emit_body` 里已经发过 `FrameScope+frame_buf_ptr`…两边各发一次的组合风险」——这个风险描述本身没错；但 §3.4/§4.2 又写「现有 auto 函数输出应逐字节一致」，对上述 4 个函数（2 个 auto）**不成立**：统一存储会把它们的 `frame_buf[] = {}` 改成 guest frame stack 的 `FrameScope(D)+frame_buf_ptr(D)`，且 `frame_buf_ptr` 会新增 `memset`（它们原来靠 host array 零初始化，倒是一致；但`large/non-buffer` 的 FrameScope 路径原先不零，若统一则改变）。

**判断**：设计的「现有 auto 输出逐字节一致」只对「无 dyn、无 bare 读写、原本走 host frame_buf」的函数成立；需要重写这段承诺，并把 4 个 mixed 函数列入实施验收清单。另：说「重复声明 `frame_buf`」不准确——小帧组合是两种存储并存，大帧组合才是同名 `frame_scope` 冲突。

**建议处置**：
- §1.2/§3.4 明确区分三类：host-frame_buf 小帧、FrameScope 非 buffer、dyn+frame；写出各函数 list 与预期 diff。
- Stage C 的存储统一先限定到「需要新建 frame image 且 `uses_dyn_alloca_16_`」和「anchor 值 materialization」的函数；对 4 个 mixed 函数逐个确认零化/地址语义（见 §6 风险）。
- 单点声明并加编译/生成守卫：同一函数 `frame_scope`、`frame_buf`、`dyn_esp` 只声明一次；`frame_scope` 尺寸来自规划 `D`（不是 `frame_usage=0`），除非明确保留旧行为。

### 1.3 【阻断】`D` / `A_frame` / EspSlot 的自相矛盾；`A_frame` 不能收 indexed disp

**实际代码**：
- `plan_frame_usage()`（`3583-3833`）的 `A`（`frame_access_extent_`）只由固定 `[ebp-d]`、非 indexed 操作数累加（`3679-3714`）；`base_ebp && mem.has_index` 只置 `has_indexed_frame_access`（`3649-3664`），**不进入 `A`**。
- indexed 访问的越界由 `rt::frame_indexed_offset(frame_bytes_, idx, disp, scale, width)` 运行时检查（`age_engine_generated_runtime.hpp:253-267`），`D` 不变。现有 `guard_frame_indexed_buffer` H1/H3b 都依赖这个语义（`frame_buf[0x20]` + `frame_indexed_offset(0x20, ...)`）。
- `plan_frame_usage` 在 clean 判断**之前**就算 `frame_bytes_ = round_up_16(max(P, A))`；非 clean 函数也有 `frame_bytes_`。
- `run()` 在 `plan_packed_stack_args` 之后（`23231-23266`）才把 `esp_slot_allocs_` 的 `frame_neg_offset` 从 `frame_bytes_` **往下追加**，并在 `(!frame_buffer_mode_ || any_esp_slot_use)` 时把 `frame_bytes_` 再向上取整、调整 `frame_arg_base_`/`frame_total_bytes_`；这是现存 EspSlot 的「盲目接在 `frame_bytes_` 之后」。
- `PendingRef` 的 `depth`：`Push` 为 `esp_delta_before[push]-4`（`13600/13615`），`Reserve` 为 `esp_delta_before[sub]-bytes+4*slot`（`13658`）；`EspSlot`（`append_esp_slot_refs`，`13674-13693`）与 `Reuse`（`pending_ref_from_reuse`，`13650+`）**没有**设置 `depth_known/depth`——设计此点正确。`EspSlot` 的地址表达式实际是 `rt::frame_base() + (0u - alloc.frame_neg_offset) + slot*4`（`13772-13773`），设计 §2 第 3 行写成 `+ frame_neg_offset` 是符号笔误。

**矛盾/风险**：
1. §3.3 写 `A_frame` 收「所有解析为 Frame 的访问」。若包括 `[ebp+idx*scale+disp]` 的 `|disp|`，`D` 会被放大：例如 `sub esp,0x20`、`[ebp+eax*4-0x40]` 现在 `D=0x20`（运行时 abort），若把 0x40 收进 `A_frame`，`D` 变 0x40，**从 abort 变成静默能访问**——这是放宽 fail-closed，且会移动所有 `frame_buf` 偏移（`frame_buffer_offset = D-d`）。
2. §3.2/§3.3 把 materialized EspSlot/栈槽分配纳入 `D`，但 §4.2 Stage 3 才修 `EspSlot` 坐标；若 Stage 2 实施 §3.3 的 `D`，Stage 2 就已经改了现有 EspSlot 函数的 `D`/地址/`frame_neg_offset` 语义，且与「Stage 3 才做」自相矛盾。
3. §3.3 的 `A_frame` 还会收「来自 ESP 的 Frame 坐标访问」；这只应在 **relation 已知且地址是静态固定（无 index）** 时做。DYN anchor 的访问坐标相对 EBP 不可静态确定，不能收。

**建议处置**：
- 明确 `A_frame` = 现行固定 `[ebp-d]`（含固定 LEA，现状如此）+ **relation 已知的 ESP 派生固定（无 index）Frame 坐标**；**不收** indexed 的 disp、不收 probe、不收 pending/Reserve 符号槽、不收 dyn/unknown 坐标。
- `D` 的其它来源保持现状：`P=compute_frame_depth`（不改）、EspSlot 的 post-plan append 块保持现状（除非单独做 Stage 3）；`D` 的 min-16 规则（anchor-only）另写（见 §1.4）。
- `EspSlot` 的 `frame_neg_offset` 修正、`EspSlot/Reuse` 补 `depth`、pending 全坐标化都留在 Stage 3；Stage 2 不要用新 relation 去覆盖 `esp_slot_by_mov_`/`EspSlot` 的地址表达式，否则 `guard_esp_slot_mov_to_ebp_local` 这类 auto 函数的 ESP 值与 EspSlot 内存地址会分叉（当前二者都取 `frame_base - frame_neg_offset`，而 relation 给出的 `EBP + delta` 不等于它；例如 `sub esp,0x1C` 后 relation 为 `EBP-0x3C`，EspSlot 地址为 `EBP-0x5C`）。
- 对 indexed 的静态 region 检查要单独决策：若按 §3.2 对 normalized `disp` 加 `-D <= disp` 的**编译期**拒绝，会改变既有「编译通过、运行时 `frame_indexed_offset` abort」的语义（只是更保守，不是放宽，但需在设计中写明并核现有 auto 函数）。

### 1.4 【阻断/建议】`frame_image` 启用条件、标量提升、anchor-only 最小帧

**实际代码**：
- 现行 frame image 门：`if (clean && frame_bytes_ > 0 && (!lea_offsets.empty() || has_indexed_frame_access)) frame_buffer_mode_ = true;`（`3700-3707`）。
  - 只有固定 `[ebp-d]` 直接访问（无固定 LEA、无 EBP indexed）的 clean 函数走**标量提升**（`3760-3831`），不建 `frame_buf`。
  - `guard_frame_buffer_layout` G4c 明确定义：大 `P` 但无 LEA/无 indexed 的 clean no-LEA 函数仍保留标量提升、不建 frame（`body_emit_guard.cpp:11912-11925`）。
- 只读 EBP（如 `mov eax,ebp`）时 `plan_frame_usage` 因 `gpr_parent==5` 置 `clean=false`（`3612`）；`run()` 的 `scan_frame_usage` 看到 `rt::frame_base()` → `uses_frame=true` → 取 `bytes=max(frame_bytes_,16)`（`23319-23328`），再发 `frame_buf[bytes]` 并把 `rt::frame_base()` 文本替换为 `rt::addr32(frame_buf + bytes)`（`23453-23467`）。即 anchor-only（`D=0`）靠**最小 16 字节**的帧存储。
- `promoted_locals_` 是 `if (clean && (!intervals.empty() || !lea_offsets.empty()))`（`3760`）；`clean` 同时 gate frame image 和 promotion。若只是「把 `base_esp` 从 `clean` 去掉」，一个只有固定 `[ebp-d]` 局部 + 一条 `[esp+disp]` 访问的函数会变成 clean → 走 promotion；但 ESP 访问在 lowering 仍按 frame 坐标/内存处理，会与 promoted C++ 标量**别名分裂**。这是具体的正确性风险。

**判断/建议**：
- §3.3 把「固定局部访问」写进 `frame_image_needed` 是错的方向：会破坏标量提升并扩大输出变化。应改为显式的三个启用条件（任一）：
  1. 有固定 `[ebp-d]` **LEA**（`lea_offsets` 非空）；
  2. 有 EBP-base 或 **relation 已知的 ESP 派生** indexed frame 访问（`has_indexed_frame_access`）；
  3. 需要 **anchor 值 materialization**（bare EBP 读/16 位 EBP 读、relation 已知的 ESP 读、cookie 之外的 EBP 读）或 **ESP 派生的固定 Frame 访问**（否则该访问无 `frame_buf` 可落）。
- `promotion_eligible` 必须写成与旧 `clean` 一样严格的独立谓词，并**额外**排除所有新合法但会破坏标量别名的形态：任何 ESP-relative 访问（除非该函数证明该访问只落 pending 且不是 frame 区域；保守第一版可一律排除）、任何 anchor 值 materialization、任何 LEA/indexed、任何 `Call/Jmp [ebp-d]`、任何非法宽度/段。不能简单复用改名后的 `clean`。
- 给 `frame_storage_needed` 增加「anchor 需要」的最小 `max(D,16)`（或单独 dummy 16 字节帧），否则 `read_reg(EBP)` 的 `rt::addr32(frame_buf + D)` 在 `D=0` 时无存储可指；只读 `mov eax,ebp`（`guard_frame_scope_emission`）就是这种情况。
- `promotion_eligible` 若因为某函数只有固定的 `[ebp-d]` 加一个 relation 未知的 ESP 访问而放弃 promotion，应走 frame image 还是保持旧 `clean=false`？第一版建议：**只要存在 relation 未知的 ESP 访问且未证明为 pending，就不 promotion，也不强行 frame image**（保持旧路径），以避免别名分裂；对 `sub_4DA000` 的 5 个 fstp 已由既有 pending/reserve 形状证明为可 lower，可额外允许 frame image。也就是「deferred」必须区分「已知可绑定 pending」与「未证明」。

### 1.5 【阻断】「relation 未知仍可当 ESP 锚符号槽」与 §3.9 的 clobbered/unknown 冲突

- 设计 §3.2：对 ESP 基准但 relation 未知，仍可把地址视为当前 ESP 的符号槽 `coord_esp = disp + index*scale`，只要落入当前 pending/栈槽区/已 materialize EspSlot。
- 设计 §3.9：ESP 被未知来源改写、未知 call 效果、数据流不收敛等必须 fail-closed。

**问题**：两者需要一个显式状态区分，否则实现会把「`mov esp, [mem]` / `pop esp` / 未知 callee 清理之后的 `[esp+disp]`」也当成符号槽候选（尤其 `esp_relative_pending_write_shape` 只查形状，不查绝对 delta；`esp_pending_relative_slot` 只看 `pending_` 列表，若某路径上 ESP 被未知改写而 pending 未清，会误放行）。设计没有写「形状回退只允许在 DynEsp 且 delta 已知（DynState active），或由既有按深度匹配的 `esp_pending_alias_info` 证明；clobbered/Unknown 一律不得回退」。

**建议**：`StackRelation` 至少五态：`FrameBase`、`EntryEsp`、`DynEsp`（delta known）、`Unknown(clobbered)`、`Unreachable`；`Unreachable/Unknown(clobbered)` 不允许 pending 形状回退；只有 `DynEsp`（DynState active）才能按当前 ESP 相对槽绑定。另：`analyze_esp_slot_addrs` 的 DynState 在 entry block 初值是 inactive(2)，只有 `call __alloca_probe_16` 才 active；`analyze_esp_depth` 的 entry 是 delta=0。两套初始态不同，合并时必须保留这个差异，不能把「普通 StandardEbp 入口」误当 `DynEsp + 0`。

### 1.6 【建议】若干事实/表述修正（非阻断，但应改设计文本）

- §0 第 1 条称「**非 fuzzy 的 EBX**」会置 `clean=false`：实际 `base_ebx/index_ebx` 只在 `fuzzy_sp_aligned()` 下定义（`3608-3620`），非 fuzzy 的 EBX base/index 既不置 `clean`，也不会命中后续 EBP 分支，只是被忽略（`3650` 旁 `if (!(base_ebp && ...)) continue`）。§1.1 表的说法才是对的。
- §2 第 6 行 `esp_relative_pending_write_shape` 的限制漏写「`disp >= 0`」「`Op::Pop` 直接 false」「write-only（`write && !read`）」（`9540-9595`）；`esp_pending_alias_info` 同样要求 write-only + `esp_delta_known`（`9460-9535`）。补全后实现者才不会把读也放进 fallback。
- §2 第 3 行的 `frame_neg_offset` 符号见 §1.3。
- §1.2 第 10 条说 `run()` 在 `uses_dyn_alloca_16_` 时「发 `FrameScope(frame_usage.frame_bytes)`」——实际 `frame_usage.frame_bytes` 在 `!uses_frame` 时为 0（`run()` 只在 `if (frame_usage.uses_frame)` 里取 `frame_bytes_`，`23319-23328`）；这就是 1.2 的 `FrameScope(0)`。设计要统一时需改为 `frame_bytes_` 或显式规划字段。
- `validator.cpp` 的 `ValidatedMemKind` 分类（`validator.cpp:638-668`）确实以 base EBP 区分 `StackLocal/FrameIndexed/StackArg/FrameOther`，base ESP 落 `General`；若统一后 ESP 派生的 frame/arg 访问被 lower，validator 仍把它们当 General。设计把它列为 `[待核]` 合理；建议 Stage B 加一个 `guard_unified_stack_anchors` 的 validator 交叉断言（或先确认生成器另跑 validator 是否把这些函数拒掉），不要直接改 validator 分类。
- `dynamic_frame_probe_ea_` 确实只写不读（`4579/4588` 与 `23212-23220`；唯一读在 `run()` 自己的重扫前判断）；设计说可清掉或复用，正确。
- 设计 `[已核]` 中 `arg_address_taken`/`frame_indexed`/`esp_relative`/`frame_register_read`/`frame_modified`/`frame_slot_unknown` 的 spot/函数计数、6 个单 reason `esp_relative` 函数、`frame_register_read` 8 个单 reason 函数、3 个只含 `{arg_address_taken, frame_indexed}` 的函数（`0x004B06D0`/`0x004DA000`/`0x004E3BE0`）、`sub_4DA000` 11 spots 与 EAs、5 个 fstp 的 EA/形态、7 lea/4 fld 的 EA 与参数（`0x4DA6CE` 为 `idx=ecx,disp=-0x7E08,scale=1`；`0x4DA7D5` 为 `idx=edx,disp=-0x7EE4,scale=4`）——我逐条核过，**均正确**。

### 1.7 【建议】一个 `[待核]` 可以现在定：静态 probe 的 `callee_stack_effect` 是「已知 0」而非 unknown

- `sub_4DA000` 的 `0x004E7480`（`__alloca_probe`）manifest：`abi_source=manual, cleanup=Caller, cleanup列=Caller, width/type unconfirmed` 无 wide 栈参（`stack_offsets=-`）。
- `body_abi.cpp:3217-3223`：manual ABI 也置 `resolution.generated = true`；`body_abi.cpp` 的 `width_unconfirmed = manual_wide && ...`、`type_unconfirmed = manual_wide && ...`，这里 `manual_wide=false`，所以 `body_abi_stack_effect()` 走 `cleanup == Caller` 分支返回 `known=true, words=0`（`lower.cpp:6315-6330`；`callee_stack_effect` 的 Caller 兜底在 `6346-6353`）。
- 因此**现行 `analyze_esp_depth` 会把 `call __alloca_probe` 当成栈效果 0**：probe 后 ESP 的 entry-ESP delta 少减 `0x7F34`。`call __alloca_probe_16` 的 ABI 是 `cleanup=Unknown`，`body_abi_stack_effect()` 返回 false → ESP 变 unknown；所以 `sub_4DA000` 在 `0x004DA023` 之后 `esp_delta_known_` 为 false。
- 影响：`esp_pending_alias_info`、Pending `depth`、tail entry 门等在这些函数上当前基于**错误的/未知的** ESP absolute delta；关系 pass 若把 probe 补进 `esp_delta_before_`，会改变这些函数的行为（多数应是修正，但必须作为行为变化对待，而不是「行为不变」）。设计 Stage 0 若把新 relation 直接填进 `esp_delta_before_/known_`，就无法声称「行为不变」；建议 Stage 0 先产出独立 `stack_rel_`，与旧字段并行，生成物 diff 为零后才决定是否替换旧字段。
- `esp_delta_before_` 的注释（`2820-2822`）说「only populated for frameless；EBP frames never consult it」也已过时（`analyze_esp_depth` 对 StandardEbp/EhEbp 也填，`esp_pending_alias_info` 等对 framed 也查），可顺手修正注释。

---

## 2. 最小性与正确性（问题 2）

### 2.1 统一模型是否解决用户指出的不一致？

原则上**是**：用户要求的是「ESP 和 EBP 都是维护计算出来的地址，不应该因为 base 是 ESP 就整函数退化」。设计的 `StackRelation + StackAccess` 把 base 寄存器身份换成「anchor 关系 + 坐标 + 区域」，能真正做到同一条 `[esp+disp]` 与 `[ebp+disp]` 在 relation 已知时走同一 `FrameLocal/FrameIndexed/StackParam` 路径。方向不应退回路线 A。

但当前设计**混合了三个可分离的维度**：
1. 地址关系（`StackRelation`）与共享解析（`StackAccess`）；
2. pending 模型的全坐标化 / EspSlot 坐标修正；
3. frame storage 与 anchor 发射的统一（含主机 buffer vs FrameScope、memset）。

对本轮目标（`sub_4DA000` 11→0、`emitted_auto`、不特判）**只需 1 + 有针对性的 3**；2 可以后置。`sub_4DA000` 的 5 个 `fstp` 已由既有 pending/reserve/reuse 路径 lower（生成物：`p4`、`prw_004DA47D_0`、`pr_004DA573_0/1`、`pr_004DA5A8_0/1`、`pr_004DA5E4_0/1`），不需要 pending 读、不需要 EspSlot。

### 2.2 能否更小但仍统一？——推荐边界

**不建议**「只把 `base_esp` 从 `clean` 删掉」：
- 它能让 `sub_4DA000` 变 auto，但没有完成用户要的统一（只是不再因 ESP 退化，对未知 ESP 的构造仍不做任何地址证明），且会撞上 §1.4 的 promotion 别名（只有固定 `[ebp-d]` 的函数现在会 promotion，而 ESP 访问若落 frame 无 `frame_buf`）、`read_reg(EBP)` anchor、dyn storage 等未定义行为。
- 它还会让「未知 ESP（被 `mov esp,[mem]` 改写后）的 `[esp+disp]`」在 plan 阶段不否决 frame image，虽然 lowering 可能 fail，但需要显式保证；不能靠删一行。

**推荐边界（比原文 Stage 0–4 更窄，但仍统一）**：

- **Stage A（关系分析，独立 pass，StandardEbp 专用）**
  - 新 `StackRelation`（至少 `FrameBase(EBP, delta=0) / EntryEsp / DynEsp(delta) / Unknown(clobbered) / Unreachable`）。
  - 纳入：prologue（push ebp; mov ebp,esp）、push/pop、sub/add esp、已知 `callee_stack_effect`、静态 `__alloca_probe`（**结构识别的 prologue 形状**，`ESP -= imm`，**只进 relation，不进 P/D**）、`call __alloca_probe_16` → DynEsp+0 并沿用 `DynState` 逻辑（包括异常写 ESP/leave/ret/push/pop 的处理与 64 次收敛上限）、`call __alloca_probe_8`/未知 call/未知栈效果/写 ESP → Unknown。
  - meet：anchor 不同或 delta 不同 → Unknown；不收敛/不可达 → Unknown。
  - **Stage A 不改旧字段**（或另存，生成物 diff 为零）。新增纯关系守卫（含 probe、dyn cross-jump、未知 via 与 y 收敛、loop）。
  - 只对 `in_.facts->frame == StandardEbp && !fuzzy_sp_aligned()` 启用新分支；EhEbp/Frameless/fuzzy 走原代码。
- **Stage B（共享 resolver + 去寄存器身份判据）**
  - 新 `StackAccess classify_stack_access(index, operand, is_lea)`，返回 `Frame / Arg / Pending / Dynamic / Unsupported`；`plan_frame_usage`、`plan_memory`、`plan_x87_memory`、LEA/`lower_x86` 共用。
  - `plan_frame_usage`：
    * 删除 `base_esp || index_esp -> clean=false` 这个**类别**判据；对 ESP base：
      - relation 为 `FrameBase/EntryEsp` 且坐标是静态固定（无 index）→ 按 Frame/Arg 收进 `A`（仅当非 indexed、可静态算）；若为 pending 形状 → 不否决 frame image（defer 到 lowering）；
      - relation 为 `DynEsp`（DynState active）→ 按 pending 形状/坐标允许（仅写槽/已绑定槽），否则 deferred；**不**否决 frame image；
      - relation 为 `Unknown(clobbered)` 或未知写 → 该访问保留 fail-closed（不得靠「当前 ESP 符号槽」放行，也不得让它在 lowering 被形状谓词放行）；对 frame image 是否否决第一版可保守否决（该函数保持旧路径）或只让该指令 manual；建议前者用于不破坏旧 auto/避免别名。
      - `index_esp`、`index_ebp`、非 32 位、跨区/宽度、FS/GS、Call/Jmp `[ebp-d]` 继续 fail-closed（不要顺手放宽）。
    * 固定 `[ebp-d]` 直接访问（无 LEA/index）仍走现行 promotion；**不要**因为 bare EBP 读就一律 promotion；增加 `anchor_value_needed`。frame image 条件按 §1.4 三条。
    * `promotion_eligible` 独立且比旧 `clean` 更挑（显式排除任何 ESP-relative、bare/anchor 读、LEA/indexed、Call/Jmp local 等）；对 `A_frame` 不扩已有 clean 函数的 `D`。
  - `plan_memory`/`plan_x87_memory`：先按 relation 归一化 ESP base 为 EBP 坐标（仅 `FrameBase/EntryEsp`），再走与 EBP 同一 `Frame/Arg` 分支；pending/reserve/reuse/EspSlot 桥接保持既有函数（`reserve_pending_slot_info`、`esp_relative_pending_write_shape`、`esp_pending_alias_info`、`esp_pending_relative_slot`、`classify_esp_stack_arg`（去 Frameless 限制前要确认宽度/对齐/`esp_delta_known` 语义）；失败返回 `EspRelative`/`FrameSlotUnknown` 等精确 reason。不要用新 relation 覆盖 `esp_slot_by_mov_` 的值（见 Stage C 注意事项）。
  - `read_reg`/`assign_gpr`：EBP 读改 anchor（仅当有 frame storage，否则保持 `rt::frame_base()` 且确保有最小 16 字节）；ESP 读当且仅当 relation 已知或既有的 dyn/EspSlot 映射；写 ESP/EBP 仍 fail。注意 `read_reg` 现在没有指令 index 参数，`read_operand` 有 insn 但 `read_reg` 没有；需要把 instruction context 传下去，或只在有 context 的地方解析。
  - 守卫改造/新增见 §4。
  - **不碰**：`compute_pending_flow` 的 `PendingEntry/PendingRef` 结构、EspSlot 的 `frame_neg_offset`/`depth`、`pending` 读支持、间接调用 `stack_args`/ABI、frameless/EhEbp/fuzzy。
- **Stage C（仅所需的存储/anchor 统一）**
  - 对「frame image + `uses_dyn_alloca_16_`」的新旧函数：单一处发 `rt::FrameScope frame_scope(D); uint8_t* const frame_buf = rt::frame_buf_ptr(D)（或 no-zero 变体）; uint32_t dyn_esp = 0;`，删 `emit_body` 与 `run()` 的重复决策；EBP anchor = `rt::addr32(frame_buf + D)`（= frame_base），dyn_esp = FrameScope alloc 区域底，`EBP - D` 与 alloca 区域真正相邻。
  - 对「host 小帧」保持 `frame_buf[D] = {}`（零化）；对「FrameScope 大帧/非 buffer」保持不零化（新增 `frame_buf_ptr_uninit` 或继续 `frame_base()+offset`），避免无谓语义变化。
  - 只在需要 anchor 值时替换文本 `rt::frame_base()`；不用 body 文本反推 `D`（规划字段输出 `frame_storage_needed`、`frame_bytes`、`anchor`）。保留 `frame_total_bytes_`（fuzzy arg buffer）语义；`D` 用 `frame_bytes_`（不是 `frame_total_bytes_`）。
  - 对 4 个已有 mixed 函数逐个 diff/确认（`0x005085DE`/`0x0050C4D0` auto，`0x004EAB30`/`0x004EF131` manual）；若不愿变动它们，Stage C 可先只对新进入 frame image 的函数生效（旧函数保持现路径），但必须让「dyn+frame 新函数」的 EBP/DYN 关系自洽（否则不要开放 EBP 值读取）。
  - **不碰**：Stage 3/4。

这个边界是「更小但仍统一」：只统一 **地址来源/解析** 与 **为统一所必需的存储/anchor**；pending 模型和间接 ABI 后置；不特判 `fstp`，`mov [esp+disp]`、`fld [esp+disp]`、`lea [esp+disp]` 与 `fstp` 走同一条 resolver。

**另一条可选的最小路径**：Stage B 先只做「把 relation 用于 `plan_frame_usage`/`plan_memory` 的 ESP base 判定」，暂不改 `read_reg(ESP)` 与 `EspSlot`，保留 `esp_slot_by_mov_`/`dyn_esp_read_insns_` 原路径；这能在不触碰 pending 与 EspSlot 的情况下让 `sub_4DA000` auto，但要注意：如果 `frame_buffer_mode_` 打开而 `uses_dyn_alloca_16_` 仍走旧 `FrameScope(0)+host frame_buf`，`EBP`/`dyn_esp` 关系不一致（见 §1.2），因此 Stage C 中「dyn+frame 的单一存储」至少要做；或者 Stage B 保守地把 frame image + dyn 限制为仅在 EBP 值不被 materialize 且函数不依赖 EBP-D 关系时启用（并记录这是过渡状态），不推荐长期保留。

---

## 3. Stage 划分验收（问题 3）

### 3.1 能否让 `sub_4DA000` 变 `emitted_auto`？

**结论：Stage 0 +（有针对性的）Stage 1 + Stage 2 可以；不需要 Stage 3，不需要 Stage 4。**

- **Stage 3 不需要**：`sub_4DA000` 的 5 个 `fstp` 全部是写-only 的栈参数写，现有路径已 lower 成 `p4`/`prw_004DA47D_0`/`pr_004DA573_0..1` 等（生成物 17705、17780-17800 附近）；不是 pending 读、不是 EspSlot、不是被取地址槽。没有需要「pending 全坐标化」的访问。`{arg_address_taken=7, frame_indexed=4}` 的 11 spot 只需要 `frame_buffer_mode_` 打开后走 `FrameIndexed`（`is_indexed_frame_form` 已满足；disps 均在 `[-0x7F40, 0)` 内：`-0x7EE4`、`-0x7E08`）。
- **Stage 4 不需要**：`sub_4DA000` 是 StandardEbp；无 frameless；动态 alloca 后只有 pending 槽写和 `mov [ebp-var],esp`（dyn_esp 值），没有 needs-runtime-bounds 的 raw 动态访问。
- **必要条件**（缺一不可）：
  1. 关系 pass 认出 `0x4DA003 mov eax,0x7F34; 0x4DA008 call __alloca_probe`（prologue 形状），以及 `0x4DA023 call __alloca_probe_16` → DYN anchor；`0x4DA028 mov [ebp-var_7EF4],esp` 走 dyn_esp 值。
  2. `plan_frame_usage` 不再因为 5 个 `base_esp` fstp 把 `clean` 置 false；且能识别它们是 pending/reserve 写（延迟到 lowering 也可），不否决 frame image。
  3. frame image 在 dyn+frame 下可用：`frame_buffer_mode_` 打开（`D=0x7F40` 已有），且发射单一/可编译的存储。**若 Stage 1 未做，现状会得到 host `frame_buf[0x7F40] + FrameScope(0)`**（见 §1.2），虽然可能能跑过（EBP 值未 materialize、无EspSlot），但 `FrameScope` 尺寸错、`dyn_esp` 相对 EBP 错、零化从无到有；所以建议 Stage 1 至少处理「frame image + dyn：FrameScope(D)+frame_buf_ptr」。
  4. 11 个 lea/fld 的 `FrameIndexed` 发射路径已有（`lower.cpp:21675+` LEA、x87）；打开 frame mode 后即可。
- 预期：5 个 fstp 仍走既有 pending 路径（不 materialize 成 guest 内存）；7 lea + 4 fld 走 `rt::frame_indexed_offset(0x7F40,...)`；`D` 仍 0x7F40；`manifest` 11 spots → 0、`emitted_local_manual → emitted_auto`；其它 manifest 列无 blocker（manifest 当前即如此）。实现后必须 regenerate 复核。

### 3.2 逐 stage 依赖/可切分点与验证

| Stage | 依赖 | 对 `sub_4DA000` 是否必需 | 切分/验证口径 |
|---|---|---|---|
| Stage A 关系分析（StandardEbp） | `structural_analysis` 已做（408/结构 sub esp/probe 形状）；`in_.index` 可用（`resolve_target`）；尚未用 `target_resolutions_`（`analyze_indirect_targets` 在 `23274` 才初始化，`16915` assign；当前 `analyze_esp_depth` 也在此前，indirect 未知） | **必需**（否则没法知道 probe 后 EBP/ESP 关系；但 `sub_4DA000` 的 5 fstp 其实不依赖绝对 delta，只依赖 pending 形状；不过为统一/可证明性仍需） | 新 pass 独立运行；**先不覆盖** `esp_delta_before_/known_`；用现有 fixture 与 `analyze_esp_depth`/DynState 交叉比对（允许的差异只在静态 probe、dyn anchor 表达）；生成物 diff 必须为零（否则就不是 Stage 0）。不收敛/未知要 fail-closed 并有上限（沿用 `limit=nb*8+64`/64 次）。 |
| Stage 1 发射/存储 | 依赖 `plan_frame_usage` 的 D/存储字段（可先输出新字段）；依赖 `FrameScope/frame_buf_ptr/frame_buf` 运行时（已存在） | **条件必需**：若不给 dyn+frame 单一存储，Stage 2 打开 frame mode 后是 host `frame_buf`+`FrameScope(0)` 混合态；可编译但非统一，且 `EBP` 与 `dyn_esp` 关系错 | 先只改「dyn+frame」与「anchor materialization」两类；对干净 host 小帧若无 anchor 值保持原样（输出应一致）。验证：对 `generated/functions_*.cpp` 做 before/after diff：无 dyn 的 clean 函数应逐字节一致；4 个 mixed 函数单独列出并复核；检查 `frame_buf_ptr` memset 是否改变未初始化行为（见 R4）。加守卫：单一 `frame_scope`/`frame_buf`/`dyn_esp` 声明、`D` 一致、无重复名（大帧组合）。 |
| Stage 2 共享 resolver / 去寄存器身份 | 依赖 Stage A 的关系；`plan_frame_usage` 在 `analyze_esp_slot_addrs` 之后（`23223/23229`）；`check_instruction` 在 `analyze_esp_depth`（`23268`）之后——若 relation pass 提前到 plan 前即可用；`pending_` 仍只在 lowering 可用，必须保留既有 shapes/`reserve_*` | **必需**（核心） | 只改 `StandardEbp && !fuzzy`；不碰 EhEbp/frameless/fuzzy 的 `clean`/代码路径；`promotion_eligible` 独立；index ESP/EBP、段、宽度、跨区、Call/Jmp `[ebp-d]` 仍 fail-closed；新 resolver 失败只让该指令 `manual`（精确 reason），不能让 `frame_buf` 缺失时 fallback 到错误的 `frame_base`/`local_`。验证：生成物 diff + `manifest.tsv`/`manual.tsv` 前后对比；对所有当前 `emitted_auto` 做「不降级」清单；对当前 `emitted_local_manual` 的 `manual_spots` 只降不升需逐项解释；具名守卫按 §4。 |
| Stage 3 pending 全坐标化/EspSlot | 需改 `PendingEntry/PendingRef`、`compute_pending_flow`、`EspSlot` 坐标、`materialize_esp_slots`、`pending_entry_value_expr`、`frame_neg_offset`，并处理 `esp_pending_alias_info`/`Pending.depth` 与 `esp_delta_*` 的消费者；可能需把 pending flow 提前/拆分 `manual_pre` | **不需要** | 独立验收；不要与 Stage B 混做；特别要先保证 `guard_esp_slot_*` auto 函数不变（或同步修正其坐标）。 |
| Stage 4 frameless/EhEbp/fuzzy/runtime bounds | 新 anchor 模型、协议/ABI、EhEbp helper 关系、`__alloca_probe_8` 等 | **不需要** | 单独立项。 |

### 3.3 「半成品状态」如何每步可验证、不破坏现有 auto

- **每步的可验证产物**：`generated/functions_*.cpp`、`manifest.tsv`、`manual.tsv` 的 diff（生成器重跑，不是手写断言）；`manifest` 中当前 `emitted_auto` 的集合不变（或只增不减），`manual.tsv` 每个 spot 的 `reason`/`form` 变化必须解释；对每个改动的守卫跑具名 CTest/二进制（遵从 AGENTS §18，不跑全量当保险）。
- **半成品语义**：解析不到（`Unknown`/越界/未证实 ABI/非 pending）→ **只把该指令降成 manual**，用最准确的 reason（`EspRelative`/`FrameSlotUnknown`/`CallArgs*`/…）；绝不生成「假设成功」的 `frame_buf`/`frame_base` 访问。`plan_frame_usage` 可因其它访问启用 frame image，不能因为某个 ESP 访问解析不了而整函数退化（除显式保守策略：clobbered/unknown 函数保持旧路径）。
- **不破坏现有 auto 的硬清单**：`0x005085DE`、`0x0050C4D0`（dyn+frame auto）；所有 `guard_esp_slot_*`/`guard_dyn_alloca_cross_jump`/`guard_alloca_probe_lowering` 正例；`guard_frame_buffer_layout` G1/G2/G4b/G4c/G5/G6/G6b/G6c/G6d/G7；`guard_local_promotion` 全组；`guard_frame_indexed_*` 正例。实现后先跑这些具名用例，再看 manifest 全量 diff。
- **canary 脚本建议**（只读）：保存改动前 `manifest.tsv`/`manual.tsv`/`functions_*.cpp` 快照（或 git diff 生成物），脚本输出 (a) status 变化表，(b) 每个函数 spot 数变化，(c) 新增/删除的 reason，(d) 生成物中 `frame_scope`/`frame_buf`/`dyn_esp` 声明数。**不要**把这些读数写成测试断言「当前数字」（AGENTS §9/§10）；它们是实现过程对比。

---

## 4. 守卫与不变量（问题 4）

### 4.1 §3.8/§4.3 已列出的守卫更新——核对

设计列出的 1–4 组（`guard_frame_indexed_buffer` H5、`guard_frame_indexed_lea` non-clean/esp-base、`guard_frame_scope_emission`、`guard_frame_buffer_layout` G3、`guard_local_promotion`）确实都会受影响，但**描述有几处要修正**：

- `guard_frame_scope_emission`（`11688-11790`）：不是「frame_base()/FrameScope 非 buffer 路径」；小帧实际是 `run()` 用 `scan_frame_usage` 后发 **`frame_buf[buf_bytes] = {}`** 并做 `rt::frame_base()` 文本替换（测试断言 `frame_buf[0x10]`/`rt::addr32(frame_buf + 0x10)`）。统一 anchor 后这些 fixture 可能变成 **promotion（只有 fixed access + bare EBP → 需要 anchor，不能 promotion）或 frame_buf + 显式 anchor**；测试意图（帧大小/声明位置/LEA 映射）要保留，但期望输出/路径要重新定义。特别地，只读 EBP（`mov eax,ebp`）必须保留最小 16 字节存储，否则 anchor 无存储；设计未写。
- `guard_frame_buffer_layout` G3（`11851-11865`）：字节 `55 89 E5 83 EC 40 89 E8 8B 4D F0 C9 C3` = `sub esp,0x40; mov eax,ebp; mov ecx,[ebp-0x10]`。`clean` 恢复后若 `bare EBP` 不再 non-clean，但仍是 anchor materialization（且无 LEA/index）→ 需要显式 frame image 或 promotion 被禁；当前断言 `frame_buf[0x40]` 与 `rt::addr32(frame_buf+0x40)` 会变化。设计说「改为检查统一 storage/anchor」可以，但要先决定 G3 在统一模型下的目标（suggest：`frame_buf[0x40]` + `rt::addr32(frame_buf+0x40)` anchored read，或 `local_10` + anchor 值——二者语义等价但测试不同；建议保留原 intent：验证 `P=0x40` 决定存储）。
- `guard_frame_indexed_buffer` H5（`12212-12220`）与 `guard_frame_indexed_lea` non-clean（`12647-12654`）：用 `mov eax,ebp` 制造 non-clean；统一后 bare EBP 合法，**预期应改为正例（indexed access lowers）** 或把负例改为真正的未知（例如 `mov esp` 被未知写/`[esp+...]` clobbered）。设计说「反向更新为期望 lower 并加新负例」或「换真正不可证负例」——二选一都可，但不能删了负例不补。
- `guard_frame_indexed_lea` esp-base（`12600-12608`）：`55 89 E5 83 EC 20 8D 44 8C FC C9 C3` = `lea eax,[esp+ecx*4-4]`，`ESP=EBP-0x20` → normalized `-0x24`，低于 `D=0x20`。设计判断应 fail-closed 正确；但**reason**可能从 `ArgAddressTaken` 变 `FrameSlotUnknown`/统一 region 越界；必须明确选择并更新断言，不能保留「ESP base 永远失败」为负例。另注意若实现把 `disp < -D` 的 indexed 编译期拒绝，这会改变现行 EBP-indexed 的「运行时 abort」语义（见 §1.3），要做一次 manifest 影响检查。
- `guard_local_promotion`（`12252+`）：其 fixture 本身没有 bare EBP/ESP；但注释/防线依赖 `clean`。统一后必须保住：只有固定 `[ebp-d]` 的函数仍 promotion、`local_` 不消失；bare EBP/ESP/LEA/indexed 不走 promotion。若实现把 §3.3 的固定访问纳入 frame image，这里会大面积改动，应拒绝该写法。

### 4.2 **遗漏的关键守卫**（设计 §3.8/§4.3 未列出，但会被「ESP/EBP 同权」改变）

| 守卫/行 | 现状断言 | 统一模型下应如何 | 处置 |
|---|---|---|---|
| `guard_esp_slot_mov_to_ebp_local` 3a/3b/3c（`19128-19186`） | StandardEbp `mov [ebp-4],esp`（无 active EspSlot）/pending top 非 addr-slot/`mov [ebp+0Ch],esp` 期望 `FrameRegisterRead` | relation 已知时 `esp` 是合法 anchor 值：3a/3b 应变成 frame local 写；3c 应变成 `StackParam` 写（argN）；不能再以「没有 EspSlot/不是 addr-slot」拒绝 | 必须更新为正向（或显式设计保留的保守负例，但要说明为何不是寄存器身份）。同时**保留/新增**真正的负例：ESP 被未知写/未知 call 后 `mov [ebp-d],esp` 仍 fail；并确认推进后 `esp_slot_by_mov_` 的旧值路径不与 relation 值分叉。 |
| `guard_frame_register_saved_esp_store` 的 StandardEbp Negative 1a（`10826-10840`） | `push ebp; mov ebp,esp; sub esp,0x10; mov [ebp-0x10],esp; leave; ret` 期望 `FrameRegisterRead` | relation: `ESP = EBP-0x10`；写固定 local；应能 lower（EhEbp/frameless 负例保留） | 更新为正向或重新定性；EhEbp/frameless 的 1b/2a-3b 等仍保留。 |
| `guard_frame_checks`（`3486-3504`） | Frameless `mov eax,ebp` → FrameSlotUnknown/FrameRegisterRead；**StandardEbp `mov eax,esp` → FrameRegisterRead** | StandardEbp `mov eax,esp`（relation 已知）应变成 anchor 值读取；frameless 保留 | 更新 StandardEbp 断言为正向/新理由；frameless 负例保留。 |
| `guard_mmx_ops` 的 `mmx movq frame_base fallback`（`15970-15990`） | `mov eax,ebp`（bare EBP）+ `[ebp-8]` MMX 期望 `rt::rd32(rt::addr32(frame_buf+0x10)+offset)` 文本替换形态 | bare EBP 变为合法 anchor；需要决定 frame image（anchor materialization）后的输出（typed `frame_buf`/`frame_rd64` 或 anchor 表达式） | 更新/重写期望；若保留旧输出形态，需保证 anchor 与 `frame_buf` 一致（不能只是文本替换）。 |
| `guard_frame_lea_lowering` 的 `frame lea esp`（`12466-12470`） | `lea eax,[esp+4]`（StandardEbp，`ESP=EBP`）期望 `ArgAddressTaken` | 坐标 `EBP+4` 在 `[EBP+0,8)` 保留 gap → 仍 fail-closed；但 reason/判定要由统一 region 规则给出（不是「ESP base」） | 保留断言或更新 reason；补 `lea eax,[esp+ecx*4-...]` 的越界负例。 |
| `guard_dyn_alloca_cross_jump`（`18574`）/`guard_alloca_probe_lowering`（`18374`）/`guard_frame_buffer_layout` G7（`12030-12050`） | dyn auto；静态 probe structural 正例 auto；**非结构 `call 0x4E7480`** 期望 manual | 前两者保持 auto；G7 必须继续 manual（新 relation 不得把非 prologue 形状的 probe call 当结构） | 保留 G7 为负例；加「probe 不进 D」测试。 |
| `guard_frame_scope_emission` 的 `frame scope EBP read`（`11752`） | `mov eax,ebp; leave; ret` 期望 `frame_buf[0x10]`、`rt::addr32(frame_buf+0x10)` | relation/anchor 合法但需要最小 16 字节存储；不能因 `D=0` 不发 storage 而生成悬空 anchor | 更新期望但保留最小 16 语义；或明确改为 `addr32(frame_buf + 16)` 等。 |
| `guard_esp_slot_*` 其它 auto（`18430-19290`） | 依赖 `frame_neg_offset` 地址和 `esp_slot_by_mov_` 值与内存一致 | Stage B 若改 `read_reg(ESP)`/frame mode 可能改变这些；若 Stage 3 未做，须保证完全不变（例如对这些函数不启用新 ESP 值路径） | 作为 Stage B 的「不破坏」清单；必要时加负例/回归。 |
| `guard_frame_register_saved_esp_store` EhEbp 正例、`guard_seh_prolog4_frame`、`guard_eh_prolog3_frame`、`guard_fuzzy_sp_frame_lowering`（`19190`） | EhEbp/fuzzy 现行为 | R1 范围外，应保持不变 | 必须跑并确认未变；新 resolver 的分流必须以 `BodyFrameKind`/fuzzy 为条件，不能按「有 EBP」误伤。 |

### 4.3 必须保留的真负例（不要改弱）

- `guard_x87_helpers` 的 frameless `fld [esp]`（`4927` 附近）：entry ESP 上是返回地址，不是局部/参数；保持 `EspRelative` 或更精确 reason。
- `guard_s2c_fs_helpers` 的 FS/GS `[esp+4]`（`5170+`）：段覆盖 + 栈槽仍 fail-closed。
- `guard_manual_pop_keeps_pending` 的 `pop [esp]`（`4526+`）：目的 EA 在 ESP 自增后计算。
- `guard_frame_indexed_buffer` H5 的 `disp>=0`、frameless、index=EBP、FS/GS；`guard_frame_indexed_lea` 的 `disp>=0`、index=EBP、FS/GS、frameless、空帧（D=0）；`guard_frame_buffer_layout` G4（`[ebp-2]` 跨 EBP）、G4b/G4c、G7（非结构 probe call）。
- `guard_frame_lea_lowering` 的 `[ebp+4]` gap、空帧 indexed LEA、frameless。
- `guard_lea_esp_ebp_epilogue` / `guard_esp_slot_*` 中 **写 ESP/EBP**（`FrameModified`）的负例：设计明确保留，不应因统一读而放宽写。
- `guard_tail_entry_stack_forward` 中 StandardEbp `has_esp_memory_access` 的 tail 门（`16979`）：即使内存访问现在可 lower，tail 入口 ABI 证明仍未建立，`no typed forward` 必须保留（事实 gate 与发射 gate 分离）。
- EhEbp/frameless/fuzzy 全部既有正负例（R1 范围外）。

### 4.4 `non-clean stays manual` 在新模型下的重新表达

**不要把不变量写成「non-clean 函数保持 manual」**（因为 clean 定义已被移除），而应写成两层：

1. **访问级不变量**：`resolve_stack_access(insn, operand) -> Frame | Arg | Pending | Dynamic | Unsupported`；只有 `Frame/Arg/Pending`（或后续显式 runtime-check 的 Dynamic）可 lower；`Unsupported` ⇒ 该指令 primary manual，reason 精确；**不得**在 `frame_buffer_mode_` 未建立/区域未知时输出 `rt::frame_rd/wr` 或 `rt::addr32(frame_buf...)`。clobbered/Unknown anchor 不得走 pending shape 回退（§1.5）。
2. **函数级不变量（保留旧 fail-closed 的保守部分）**：`frame_recognized()` false（frameless 等）不新增合成帧；未识别帧函数保持旧路径；EhEbp/frameless/fuzzy 走旧路径；**标量提升**只在 `promotion_eligible`（显式列出的旧 clean 条件 + 新排除项）成立时进行；任何 `index ESP/EBP`、非 32 位地址、跨区/宽度、FS/GS、`Call/Jmp [ebp-d]`、未知/未证实间接 ABI 继续 fail-closed；未知 anchor 的整函数行为按设计选择（建议保守保持旧路径）。

一个可验收的「不放宽」判据：**所有原 negative fixture 的「触发条件」必须在某种新负例里仍存在**，且新增负例至少覆盖：未知 ESP 改写、未知 call cleanup、`[eax+esp*4]`/`index=EBP`、越界/跨区/FS-GS/非 32 位、未 materialize pending 槽被 LEA 取址、dyn alloca 后非 pending 访问、非结构 probe call、D 不被 indexed/probe 推大、静态 probe 后 ESP 坐标正确、EBP 值在 dyn+frame 下与 `frame_buf` 一致（或 fail-closed）。

---

## 5. 对父级 R1–R6 的意见（问题 5）

| 裁决 | 复审意见 | 条件/补充 |
|---|---|---|
| **R1**：第一版只做 StandardEbp；EhEbp/frameless/fuzzy/`alloca_8` 保持现状 | **成立** | 必须**显式分流**：`frame_recognized()` 也包含 EhEbp（`lower.cpp:3155-3160`），且 EhEbp 已用 `frame_buffer_mode_`（G6d `guard_frame_buffer_layout` 断言 `frame_buf[0x130]`）；新的 plan/read/resolver 必须只在 `BodyFrameKind::StandardEbp && !fuzzy_sp_aligned()` 生效，否则会改 EhEbp/fuzzy。`alloca_probe_8` 的 `structural_analysis` 先 break 的边角要保留 fail-closed。 |
| **R2**：先统一地址、pending 全坐标化/间接调用 ABI 后置 | **成立** | 保留既有 pending/reserve/reuse/EspSlot 桥接；新 relation 只用于地址分类，**不覆盖** pending 读、`EspSlot` 值/地址、`esp_slot_by_mov_` 现有路径；DYN anchor 的 pending 绑定沿用 `DynState`/形状判据。不要为了「待办清零」把 pending flow 提前；Stage 2 只在 lowering 需要 `pending_` 时按既有机制绑定。 |
| **R3**：本轮把 `D` 纳入 ESP 派生的 Frame 访问；EspSlot materialize 的 D 修正是否本轮做？ | **前半成立（有条件），后半：本轮不做** | 只收「relation 已知 + 静态固定（非 indexed）」的 ESP 派生 Frame 坐标进 `A`；**不得**收 indexed disp（§1.3）、不得收 probe（§1.1）、不得收 DYN/Unknown；不得改变既有 clean 函数的 `D`。EspSlot 的 `frame_neg_offset`/D 修正需要 pending/EspSlot 坐标模型（Stage 3），且会改变现有 `guard_esp_slot_*` auto 函数输出；本轮推迟，并在 Stage 2 避免触发它们的 `read_reg(ESP)`/frame mode 新路径（或把它们排除在首版范围外）。 |
| **R4**：`frame_buf_ptr` 的 memset 是否本轮统一？未初始化局部语义 | **不建议统一；按来源路径保守保留** | 现状：host `frame_buf[] = {}` 零初始化；FrameScope 路径不零初始化；`frame_buf_ptr`（`runtime:135-151`）会 `memset`。统一会改变 `sub_4DA000`（当前 fixed locals 位于未清零的 FrameScope）以及大帧非 buffer FrameScope 函数的未初始化局部语义。保守方案：保留两条语义——原来 host `frame_buf = {}` 的走 `frame_buf_ptr`（零，保持等价）；原来 FrameScope 不零的走新 `frame_buf_ptr_uninit`（不改 `frame_buf_ptr` 语义）或继续 `frame_base()+offset`。若决定全零，要把「未初始化栈槽从旧值变零」作为显式语义裁决记录并检查部分初始化缓冲/复用的函数。`alloca_16` 区域本身仍不零（不改）。 |
| **R5**：授权更新 §3.8 过时守卫 + 新增 `sub_4DA000` 形/真动态 ESP 负例；`call [ebp-d]` 不在本轮放宽 | **成立，但清单需补 §4.2 的 5 组** | 更新时必须保留 §4.3 的真负例；`call [ebp-d]`（`0x004E3BE0` 类）继续 fail-closed，且不要把 `is_indexed_frame_form`/间接 call 的放宽混进来；新增负例/正例见 §4.4 与 §6.3。 |
| **R6**：不同步做间接调用 `stack_args`/ABI（5 个 `call edx` 函数只换 reason 不 auto） | **成立** | 地址解析不得把「栈槽坐标一致」当成「间接调用参数已证实」；`call_args_mismatch`/`callee_abi_unsupported`/`unknown_target` 优先级保持；`0x004D6810..` 仍 fail-closed，reason 可变但不得 auto。 |

---

## 6. 风险清单与必须补的测试（问题 6）

### 6.1 风险

1. **关系/CFG 收敛**：新 pass 的 meet 必须同时比较 anchor 与 delta；不同 anchor（EBP vs DynEsp/EntryEsp）不能合并成「可折算」；循环/back-edge、alloca 在循环内、不可达块、未知 call 的栈效果、写 ESP 都必须快速收敛到 Unknown 并有上限（沿用 `analyze_esp_depth` 的 `nb*8+64` / DynState 的 64）。不可达 funclet/SEH restore 仍 Unknown。
2. **静态 probe + 旧 delta 消费者**：如 §1.7，现行 `esp_delta_before_` 对 probe 是「已知但少减 0x7F34」；新 relation 若填入旧字段会改变 `PendingEntry.depth`、`esp_pending_alias_info`、tail entry 门（`16979`）、frameless 参数分类等的行为。生产前需用 diff/新测试证明是修正还是回归，不能只跑 `sub_4DA000`。
3. **`D` 变化/偏移整体平移**：`frame_buffer_offset = D - d`；任何 `D` 放大（probe、indexed disp、EspSlot）都会平移所有 frame_buf 偏移并可能把 host `frame_buf` 推过 `kMaxFrameBytes` 切到 FrameScope；`frame_total_bytes_`（fuzzy arg buffer）与 `D` 的区别要保持；`frame_type`/大小影响清零成本和 frame stack 压力（`kDefaultFrameStackBytes = 1 MiB`）。
4. **存储/发射语义变化**：4 个 mixed 函数（§1.2）；EBP 值从 `rt::frame_base()` 变 `addr32(frame_buf + D)`；大帧非 buffer 的 FrameScope→frame_buf_ptr 新增 memset；host 局部地址从 host stack 移到 guest frame stack（若地址逃逸/比较，绝对地址变）；FrameScope 尺寸从 0/scan 变 D（`dyn_esp` 相对 EBP 变正确，但 `frame_scope.alloca_16` 的内存位置也变）。validator 仍把 base ESP 当 `General`（`validator.cpp:638-668`），需实跑确认它不会拒/误判新形态。
5. **alloc 后未知访问**：`call __alloca_probe_16` 之后若不是 pending/Reserve/已绑定 EspSlot/已证明的 Dyn 槽，必须 fail；不能因「当前 ESP 符号槽」放行。`esp_delta_known_` 在旧路径下对 probe16 后为 false，与新 DynEsp 状态要分开。
6. **`esp_slot_by_sub_`/`by_mov_` 交互**：`run()` 的 `frame_bytes_` 扩展条件依赖 `frame_buffer_mode_`（`23255`）；新打开 frame mode 可能改变扩展路径；`EspSlot` 值/地址表达式是 `frame_base – frame_neg_offset`，与 relation 的 `EBP + delta` 不是同一数值（§1.3），Stage B 不能混用。`EspSlot/Reuse` 无 `depth`（现状），统一坐标必须先做 Stage 3。
7. **SEH/funclet/fuzzy**：EhEbp helper prologue 的 EBP/ESP 关系未建立时保持 Unknown；SEH saved-ESP slot 的 write-only 结构（`guard_frame_register_saved_esp_store` 正例）不要被新规则破坏；`frame_recognized()` 含 EhEbp，故必须按 frame kind 分流。fuzzy 的 `base_ebx`/`fuzzy_sp_arg_buf_off_` 不进入新 resolver。
8. **`esp_relative` 25 spot 不要当目标**：只取消「base ESP」类别；5 个 `call edx` 类仍因间接 ABI 阻塞；`__load_CW` collapsed、`bt/bts` flag 等仍 manual。
9. **并发/可重入**：本轮不涉及；`FrameScope` 每线程/LIFO（`frame_scope.cpp:80-108`），不要把 `frame_buf` 提升为全局。memset 只影响当前调用栈。
10. **性能/代码体积**：多一次 CFG pass/每操作数分类；`D` 增大→更多 memset/更大 frame_buf/frame stack 压力；`frame_indexed_offset` 运行时检查已存在；生成物 C++ 文本可能变长；不要用 `.ll` 行数作效率判据（AGENTS §12.6）。若在函数级频繁 `frame_buf` 零化，热路径可能有可测成本，需按需要做 A/B。
11. **`frame_buf` 清零/未初始化**：见 R4；对 `sub_4DA000` 当前 fixed locals 在 FrameScope 不零；使用 `frame_buf_ptr` 会改变读未写局部的结果。**必须做决定**，不要顺手统一。
12. **`dynamic_frame_probe_ea_`/probe8 先 break**：关系 pass 不要依赖这两个有边角的字段；直接从 prologue 形状识别，且 probe8/未知 alloca 保持 fail-closed。
13. **`validator`/其它分析器**：设计已列为 `[待核]`；新 lowering 只改生成物文本时它可能仍把 base ESP 访问当 `General`；若 validator 有全函数约束（`analyze_function`）对 ESP memory 处理不同，实现时可能直接拒掉新函数或改变 ABI facts。必须用一个 `guard_unified_stack_anchors` 正例同时跑生成 + validator，并在 diff 中观察 `manifest` 的 `abi_source`/reasons 没有意外变化。

### 6.2 必须补的负例测试

- **真动态/未知 ESP**：`mov esp, [mem]` / `mov esp, reg` / `pop esp` 之后 `[esp+disp]`（非 pending）→ manual（含 `esp_relative`/新 reason），**不得**因形状是 write-only 就放行。
- **未知 call 栈效果**：间接 call/未知 cleanup 之后 `[esp+disp]` 非 pending → manual；不能因为 `esp_delta` 未知就走 ESP-anchor 符号槽。
- **anchor 作 index**：`[eax+esp*4]`、`[eax+ebp*4]`、`lea eax,[esp+ecx*4-4]` 越出 D、`index=EBP` → manual；**新增** relation 已知的 ESP base indexed 正例（在 D 内）与越界负例（理由变化要显式）。
- **宽度/段/越界**：非 32 位地址、FS/GS、跨 `[EBP-2]`、coord `<-D` 或 `coord+width>0`、`[ebp+0..7]` gap、未声明参数/跨槽、scale 非 1/2/4/8。
- **pending 取址**：未 materialize 的 Push/Reserve 槽 LEA/作为指针传出 → fail；若决定 materialize 需专门正例。
- **dyn alloca 后非 pending**：`call __alloca_probe_16` 后 `mov eax,[esp+4]`（无 pending 绑定）→ manual；第一版不要 runtime-bounds raw。
- **静态 probe**：prologue 形状 `mov eax,imm; call __alloca_probe` 后 `[esp+disp]` 经 relation 得到正确 EBP 坐标（正例）；非结构 `call 0x4E7480` 仍 manual（G7）；probe 不进 `D`（正例：`D` 不因 probe 变大）。
- **EBP/ESP 同权正例**：同一函数 `[ebp-d]` 与 relation 已知的 `[esp+disp]` 解析到同一 offset（同一 `FrameLocal/FrameIndexed` 路径）；framed ESP 参数 `[esp+disp]` → `StackParam/argN`；`mov eax,esp`（relation 已知）anchor 值。
- **dyn+frame 单一存储**：`uses_dyn_alloca_16_` + frame image；`frame_scope`/`frame_buf`/`dyn_esp` 各只出现一次、`FrameScope` 大小 = `D`、`dyn_esp` 初始化 0、`EBP = addr32(frame_buf+D)` 与 `frame_base` 一致；大帧（>64KiB）+ dyn 不出现重复 `frame_scope`。
- **EspSlot/ESP 值一致性**（若本轮不动 Stage 3）：现有 `guard_esp_slot_*` 全部保持；新增「`sub esp,N; mov reg,esp` 与 `[esp+disp]` 经 relation 不得分叉」的反例/守卫（或把这些函数显式排除）。
- **scope 回归**：EhEbp（G6d/SEH）、frameless（`guard_x87_helpers` 的 fld [esp]、`guard_s2c_fs_helpers` fs/gs、`guard_manual_pop_keeps_pending`）、fuzzy（`guard_fuzzy_sp_frame_lowering`）全部必须保持原期望。
- **现有 clean 不退化**：`guard_frame_buffer_layout` G1/G2/G4/G4b/G4c/G5/G6/G6b/G6c/G6d、`guard_frame_indexed_buffer` H1-H4、`guard_frame_indexed_lea` 正例、`guard_local_promotion` 全组；最好用生成物 diff 检查（不是手写新数字断言）。

---

## 7. 证据索引（便于复核）

- **检查代码**：
  - `Lowerer::plan_frame_usage`（`lower.cpp:3583-3833`）：`3612` bare EBP `clean=false`；`3640` `base_esp||index_esp`；`3676` Call/Jmp local；`3700-3707` frame_buffer 门；`3760-3831` promotion。
  - `Lowerer::compute_frame_depth`（`3441-3501`）；`structural_analysis` 中 probe `esp_depth`（`4863-4886`、`5008+`、`5080+`）；结构 sub esp（`5886-5891`）；probe 识别/`uses_dyn_alloca_16_`（`4580-4593`）。
  - `Lowerer::run`（`23212-23220` dynamic_frame_probe_ea_；`23223` analyze_esp_slot_addrs；`23229` plan_frame_usage；`23231-23266` EspSlot append；`23268` analyze_esp_depth；`23271` check_instruction；`23276` compute_pending_flow；`23317` emit_body；`23318` scan_frame_usage；`23453-23476` frame 声明）。
  - `Lowerer::emit_body`（`22635-22655`）；`scan_frame_usage`（`335-370`）；运行时 `frame_buf_ptr`（`age_engine_generated_runtime.hpp:135-151`）、`frame_indexed_offset`（`253-267`）、`FrameScope`（`frame_scope.cpp:50-108`）。
  - `Lowerer::analyze_esp_slot_addrs`（`7663-8005`）；`DynState`（`7668-7792`）；`analyze_esp_depth`（`8893-9060`）；`classify_esp_stack_arg`/`classify_esp_x87_stack_arg`（`9311/9353`）；`esp_pending_alias_info`/`esp_relative_pending_write_shape`/`reserve_pending_slot_info`（`9460-9620`）；`plan_memory`（`9624-10080`）；`plan_x87_memory`（`10085-10380`）。
  - `read_reg`（`11966`）、`assign_gpr`（`12146-12160`）、`read_address`（`11915-11940`）、`write_memory`（`12180-12320`）；`is_indexed_frame_form`（`3863-3900`）；`frame_buffer_offset`（`3840-3858`）。
  - `PendingEntry/PendingRef`（`1706-1750`）；depth 赋值（`13595-13660`）；`append_esp_slot_refs`（`13674-13693`）；`pending_from_ref` EspSlot 地址（`13766-13783`）；`esp_slot_by_mov_` 发射（`21572-21585`）。
  - `validator.cpp` memory kind（`638-668`）；`body_abi.cpp` manual resolution（`3217-3233`、`3265-3287`）。
- **生成物/读数**：
  - `manifest.tsv:3543`：`0x004DA000 ... emitted_local_manual ... 11 ... arg_address_taken=7;frame_indexed=4 ... functions_12.cpp`。
  - `functions_12.cpp:17084-17100`：`rt::FrameScope frame_scope(0x00007f40u)`、`dyn_esp`、fixed locals 走 `rt::frame_base() + 0xffff...`、无 `frame_buf`；`17705/17780-17800`：5 个 fstp 的 `p4`/`prw_004DA47D_0`/`pr_004DA573_0..1` 等已 lower。
  - `functions_15.cpp:9694-9700`（`0x005085DE`：`FrameScope(0)`+`dyn_esp`+`frame_buf[0x120] = {}`，manifest `emitted_auto`）；`functions_15.cpp:21881-21888`（`0x0050C4D0`：`frame_buf[0x70]`，auto）；`functions_13.cpp:18645+`（`0x004EAB30`：`frame_buf[0x30]`，manual）；`functions_13.cpp:30826+`（`0x004EF131`：`frame_buf[0x40]`，manual）。
  - `functions_12.cpp` `0x4DA023` 的 `dyn_esp = frame_scope.alloca_16(eax)`（17103）；listing：`0x004DA003/008` 静态 probe、`0x004DA023` probe16、`004DA01A/1B/1E` pushes、`004DA573/5A8/5E4` sub esp 8、`004DAE22` endp。
  - `manual.tsv` 计数：`esp_relative` 25/17（单 reason 6 个，含 `0x004D6810/68F0/6970/69F0/6A70/4F2795`）、`arg_address_taken` 20/11、`frame_indexed` 18/7、`frame_register_read` 23/14、其余按设计 §3.6 核对一致。
- **守卫 fixture**：`guard_frame_indexed_buffer` H5 `12212`；`guard_frame_indexed_lea` non-clean `12647`、esp-base `12600`；`guard_frame_scope_emission` EBP read `11752`；`guard_frame_buffer_layout` G3 `11851`、G7 `12030`；`guard_local_promotion` `12252`；`guard_frame_lea_lowering` esp `12466`；`guard_esp_slot_mov_to_ebp_local` 3a/3b/3c `19128-19186`；`guard_frame_register_saved_esp_store` `10826`；`guard_frame_checks` `3486-3504`；`guard_mmx_ops` `15970-15990`；`guard_dyn_alloca_cross_jump` `18574`；`guard_alloca_probe_lowering` `18374`；`guard_x87_helpers` `4602-4965`；`guard_s2c_fs_helpers` `5170+`；`guard_manual_pop_keeps_pending` `4526+`。
- **运行期**：`FrameScope::FrameScope` 取整/不清零、`alloca_16`（`frame_scope.cpp:50-120+`）；`kDefaultFrameStackBytes=1 MiB`（`frame_scope.cpp:12`）；`frame_buf_ptr` memset（`age_engine_generated_runtime.hpp:148`）。

---

## 8. 阻断/建议/可选汇总

**阻断项（进入实现前必须改设计或收敛前提）**
1. `P`/probe/`D` 口径矛盾（§1.1）。
2. 「现有 emitted_auto 逐字节一致」不成立；4 个 dyn+frame 混合存储函数（2 个 auto）先列清楚并处理（§1.2）。
3. `A_frame` 收 indexed disp / EspSlot D 的 Stage2 矛盾（§1.3）。
4. `frame_image_needed` 破坏标量提升；缺 anchor-only 最小 16 帧；`promotion_eligible` 未显式排除新合法形态（§1.4）。
5. Unknown（clobbered）与 DynEsp 混用导致形状回退可能放行（§1.5）。

**建议项**
- Stage B 不覆盖 `esp_slot_by_mov_`/EspSlot 值；若必须改 ESP 值读取，先把 EspSlot 坐标修正一起做或把这些函数排除（§2.2）。
- `A_frame` 只收静态固定 ESP Frame 坐标；`D` 不变式写入设计（§1.3）。
- `read_reg` 需要 instruction context；EBP/ESP 16 位读、min-16 anchor 要写清（§3.2/§6）。
- 修正 `[已核]`/正文中的非 fuzzy EBX、EspSlot 符号、shape 限制、`frame_usage=0` 等表述（§1.6）。
- 把 5 组遗漏守卫纳入 §3.8/§4.3（§4.2）。

**可选项**
- 是否把 `EspSlot` 坐标修正提前到本轮：若产品优先解 `guard_esp_slot_*` 相关函数可另立；对 `sub_4DA000` 无收益且风险大（§5 R3）。
- 是否为 indexed Frame 加静态 `-D <= disp` 检查（会从运行期 abort 变编译期 manual；先做影响面统计再定）（§1.3）。
- 是否全零化（R4）——不推荐本轮做（§5）。
