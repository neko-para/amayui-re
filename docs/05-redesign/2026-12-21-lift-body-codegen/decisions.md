# age-engine body codegen — 父级裁决（2026-12-21）

> 依据：`.tmp/age-codegen/context.md`、`survey-reuse.md`、`survey-old-emitter.md`、
> `docs/05-redesign/2026-12-21-lift-technical-plan-revision.md`、`corpus-shape.md`。
> 本文件是父级对 emitter 设计/实现的**硬约束与裁决**；子代理不要重新裁决，发现硬反证就停下报告。

## 0. 一句话

新增一个**逐指令 lowering**的 body emitter：输入 PE + 冻结 5,550 组 + ABI 骨架签名/manual override；
输出可编译、确定性的 C++ 函数体 + manifest/manual 清单；**所有 shim / 内存 helper 留空 stub**；
无法自动处理的点显式 manual。先做 baseline，再用全量 5,550 组统计 unsupported 种类，**同类 >20 才实现自动处理**。

## 1. 输入/输出边界

- **输入**：`decode_instruction`（逐指令）为主；extent / group ranges sidecar；`body_abi` 的 ABI resolution
  （参数/cleanup/ret_imm/manual override/命名）；函数组清单 `groups.tsv`（EA/name/kind/scope/owner）；
  直接调用目标的可解析签名。**不要求 `analyze_function` 成功**：它是封闭接受表，不能当 emitter 的 opcode gate；
  成功时可用其 liveness/definedness/cfg 事实，失败则 emitter 自己按 decode + 基本块机械处理。
- **不**拿 `AbiFacts`（ABI DTO，丢 body facts）当 body 输入。
- **输出**（调用方指定目录，不入库）：
  - `functions.cpp`（或等价名）：全部函数定义（签名来自 ABI resolution）；
  - `support.hpp`（或等价）：生成代码所需的最小 helper/shim 声明 + **空 stub 定义**（全部留空）；
  - `manifest.tsv`：每组一行（EA/symbol/kind/scope/status/insn 数/lowered 数/manual spot 数/原因）；
  - `manual.tsv`：每个 manual spot 一行（func EA、spot EA、mnemonic/种类、原因、处置）；
  - `incompatible.tsv`（可并入 manual）：无法 typed C++ 表示的结构性不兼容（调用点/ABI 等）；
  - 生成物确定性：两跑逐字节相同、LF、无绝对路径/时间戳；**不 commit**。

## 2. 生成代码硬约束

1. 不得出现 guest 寄存器文件 / `r_eax`/`r_ecx` 之类 x86 状态 / EFLAGS 变量（`f_cf`…）/ FENV/x87/SSE 控制/状态。
2. 生成期可以有「GPR → 当前 C++ 值」映射；**输出只留无寄存器语义的局部值**（`v0`、`c0`…）。
   ABI 参数名沿用骨架约定（`ecx_arg`/`edx_arg`/`eax_arg`/`ebx_arg`/`esi_arg`/`edi_arg`/`argN`）——它们是 typed 边界，不是状态。
3. 不重建高层 CFG/类型/对象/类布局；不做 points-to、通用 ESP tracking、目标 EA 解析、多 ABI 派发、trampoline、FFI。
   basic-block 标签（`L_<ea>`）、必要的局部 liveness、块内条件融合是**机械 lowering**，允许。
4. flags：不设 EFLAGS；按消费者融合出 C++ 条件/布尔值。**v1 只做同块（同 basic block）生产者→消费者**；
   跨块/跨 call/未定义位/PF/AF/DF 的消费一律 manual spot（先统计频率，>20 再实现物化）。
5. 内存/栈：guest memory 与 host stack 都走 `opaque arena + 地址` 的 helper（stub）；
   `[ebp+8+4k]` 栈参数映射到 C++ 参数（按 ABI resolution）；对参数/局部取地址（LEA 逃逸）v1 记 manual。
6. 调用：
   - 直接调用已知组入口 → `guest_fn_<target>(args...)` typed C++ 调用；参数按 callee ABI（ECX/EDX 当前值 + 栈参数）。
   - import thunk → 生成**空 shim stub**（typed 签名，由调用点推导；无法确定就记为不兼容/manual）。
   - 间接调用（`call reg` / `call [mem]`）v1 记 manual（`indirect_call`）；**这是已知 >20 的类**，后续阶段做
     typed function pointer / opaque handle 表（不查 EA、不 trampoline、无 FFI）。
   - 目标不在组集且不是 import thunk → manual/incompatible。
7. ABI 形状不支持（byval/varargs/sret/F32/F64/V128/非 EBP 栈参数等）→ 单列不兼容或 manual，不猜。
8. `ret`/`ret imm`/cleanup：按 ABI resolution；`no_ret`、conflict 等按现状报告。

## 3. manual 表达（已裁决）

- 局部点：在该指令位置出 `// MANUAL @0x<EA> <mnemonic>: <reason>`；对被它定义的值给显式占位零值初始化
  （`std::uint32_t vN = {}; // placeholder for MANUAL ...`），保证余下代码可编译；manifest/manual.tsv 记录。
- 整函数不可发射（decode 失败/无法建立签名等）：出空体占位（`return {};`）+ `// WHOLE_MANUAL: <reason>`，
  manifest status = `manual_function`；不静默丢组。
- **不静默跳过任何指令**：解码到的每条指令要么 lowered、要么 manual 记录；extent 不完整的组仍尝试发射并标 `extent_incomplete`。

## 4. v1 支持面（baseline，先窄后扩）

- 结构：标准 EBP prologue/epilogue（`push ebp`/`mov ebp,esp`/`sub esp,imm`/`leave`/`ret`/`pop ebp`）；
  push/pop（一般）；jmp/jcc/ret 直接控制流 + basic block 标签；直接 call。
- 数据：mov / lea / add / sub / and / or / xor / inc / dec / cmp / test / not / neg / shl / shr / sar / rol /
  movzx / movsx / cdq / imul(基本) / mul / div / idiv（后三者经空 helper stub，若有清晰语义）；
  8/16 位寄存器读写按掩码合并。
- flags 消费：Jcc / Setcc / Cmov / Adc / Sbb 的**同块**条件融合（由 cmp/test/算术指令提供）。
- 尚未支持的一律 manual spot，并在全量 5,550 组上给出**按类别的 spot 数量 + 影响函数数**。
- 阶段顺序：v1 baseline + 驱动 + 全量报告 → 设计评审 → 实现 → 变更复审 → 按 >20 报告扩展（x87/SSE、间接调用、
  string/atomic 等）。

## 5. 其它

- 不改 `apps/emulator-lift`、`corpus/**`、`data/**`、需求树；不 commit。
- 保留既有 skeleton driver/guard 不动；新增独立 target（例如 `age_engine_body_emit_gen` + 合成守卫），
  `CMakeLists` 只在段尾追加。
- 守卫：合成字节夹具断言具体 lowering 形状（无寄存器/flag 状态名、typed 调用、manual 标记、确定性），
  不要断言全量计数；不跑全量 CTest（AGENTS.md §18）。
- 报告给父级：改动文件、构建/具名测试命令与计数、5,550 全量生成读数（status 分布、top manual 类别计数）、
  编译检查命令与结果、两跑哈希、没做/待裁决清单。

## 6. 设计待办（由 design subagent 提议，父级裁决）

- 值/块的具体表示（跨块值物化、8/16 位合并、条件融合数据结构）。
- 帧/栈/参数的精确映射与 helper 接口（stub 形态）。
- 输出文件与 manifest 列的精确定义。
- 分阶段清单与每阶段最小验收。

## 7. 对 `design.md §9` 待裁决项的父级裁决（2026-12-21 追加）

1. **Op 表缺 `Not/Imul/Adc/Cmov`**：S1 baseline **不改 decode**，这些一律 manual（`op_unsupported`）；
   紧接着的 S2（同属本轮目标）再**追加** `Op::Not/Imul/Adc/Cmov` + `map_op`/条件映射（`cmovcc` 复用条件表），
   在 emitter 里 lowering；它们都是 >20 的类（imul 1,191；cmov/setcc 601；adc/sbb 331）。validator 对它们保持显式拒绝，
   不改既有 ABI 路径行为。⛔ 不顺手加其它 op。
2. **签名/context**：沿用骨架签名（无 context/arena 参数）；helper 在 `age::generated::rt`，全部空 stub。
   不改骨架签名与调用点。
3. **import shim**：v1 按调用点 pending push 数作 arity、全 u32、返回 u32、按 `(slot,arity)` 生成空 stub；不读 dll/name、
   不推 this/ECX；`ImportUse` 记录 slot+arity。
4. **未知指令 flags**：保守清空（后续消费→manual）。不假设未知指令保留 flags。
5. **label-only 组**：**不整函数跳过**。用其 `BodyAbiResolution`（骨架已有）走同一 lowering；走不通才 `manual_function`。
   目标集内每组的定义都要在 `functions.cpp` 里存在。
6. **跨块值**：GPR liveness + 块边 phi（不透明 `vN`，函数顶声明、边上赋值）接受；不是寄存器文件。
7. **返回形状**：v1 恒 `std::uint32_t`，EDX 返回/void 不实现（`return_unconfirmed` 进 manifest）；可行时在检查器里。
8. **range 低于 entry（22 组：19 collapsed + 3 proc）**：**不做整函数 manual**（22 > 20）。emitter 自己做最小的块/标签
   构造：按 ranges 覆盖的 hull（起点可低于 entry）解码，entry block = 含 entry_ea 的块；不可达块也照发；
   不要改 `cfg::validate_normal_ranges` 的契约。若在 S1 收尾前做不到，先整函数 manual 并如实报告，**不得静默丢前缀 chunk**。
9. **`sub/add esp,imm` 清 flags**：接受（跳过该指令必须让 flags 失效；后续 flag 消费转 manual）。
10. **fallthrough 到函数尾**：没有终止符的块末尾补 `return {};`（标 `fallthrough_return` 进 manifest），不产生无返回 UB。

**S1 交付仍按 design §8**；S2 起按全量 `manual.tsv` 的 >20 类别排序接线（先 `Not/Imul/Adc/Cmov` + setcc 已有；再 x87；
再间接调用；再其它）。每个阶段都不改坏 S1 守卫。

## 8. 设计复审后的实现合同（2026-12-21 追加；覆盖 design.md 冲突处）

`design-review.md` 的 H1–H12 全部接受为本轮实现要求；实现者先读 `design-review.md`。以下写死：

### 8.1 分阶段（串行，每阶段独立实现 subagent + 独立复审）
- **S1a（先做）**：新 emit 库（自建块、值/定义性、内存/栈参、基础整数/移位、push/pop、直接控制流、
  同块 cmp/test→jcc 基础 flags）+ 驱动 + 合成守卫 + manifest/manual（含 class/form 列）+ 全量 5,550 跑通、
  syntax-only、两跑哈希。**不含** direct call / import / Sbb/Setcc/Rol/Mul/Div/Idv / 复杂 flags 公式 / 间接目标。
- **S1b**：two-pass direct call + import shim、BodyAbiFacts frame/dummy/read-clear 全接线、完整 flags 融合
  （含 undefined 位、inc/dec 保 CF、移位 &31）、Sbb/Setcc/Rol/Mul/Div/Idv、support 去重排序、全量报告 + >20 census。
- **S2+**：按 census 的 >20 类逐类自动化（顺序见 §8.3）。每阶段不改坏前阶段守卫。

### 8.2 S1a 硬要求（复审 H1/H2/H3/H5/H6/H7/H8/H9/H10/H11 的落点）
1. **不自建高层 CFG，但自建最小块**：输入 `{entry_ea, hull_base_ea, hull, ranges}`；ranges 可 entry-first、
   可低于 entry；逐 range 解码；leader = entry/range 首指令/分支目标/转移后指令；entry block = 含 entry_ea 的块；
   保留不可达块并照发（只是标签/块）。⛔ 不走 `validate_normal_ranges`/`build_cfg` 的契约。proc 的 3 个低位 chunk
   与 sidecar 取 union，不丢前缀。
2. **值/定义性**：per-byte（或至少 partial write 前检查父值可用）；不可用读/phi 边一律记 manual spot（`UndefinedValue`），
   ⛔ 不许用 `{}` 静默兜底。入口 block 若有前驱：函数开头 `phi(entry,g) = 参数` 再让入口读 phi；否则整函数
   `UnsupportedControlFlow`。phi/`vF` 等全部函数顶声明，标签位置保证 goto 不跨初始化（见 H2）。
3. **frame 事实**：`EmitInput` 必须带 `BodyAbiFacts`（至少 frame kind、dummy/width/address_taken）；
   `[ebp±]` 映射只在 Standard/Eh 帧；Frameless 下 EBP 读/基址→manual。复用 `is_zeroing_idiom` 与
   `body_abi.cpp` 的 read-clear（self-mov/self-lea/xor-sub-sbb r,r/or~0/and 0/配对 push-pop/prologue save/
   `push ecx` dummy）——语义保持一致，不新造识别表。
4. **栈参宽度**：`[ebp+8+4k]` 统一按 aligned slot + byte offset + width 读/写/merge（与 GPR 同规则）；
   非对齐/跨槽/超 32 位/取地址→manual 并计数。参数写只改函数内 C++ 局部别名（写进合同，不更新 guest 栈槽）。
5. **结构跳过要窄**：只在 ABI 识别出的 prologue/epilogue 或 pending 有匹配 push 时跳过；任何 ESP 改写
   （`sub/add esp`/`leave`/`mov esp,ebp`）同步清/裁 pending 或整函数 manual；⛔ 不用"空 pending+callee-saved"当结构证据。
   `push ecx` dummy 不进 pending；callee-saved save/restore 按配对处理，否则 manual。
6. **控制流**：先判 `branch`（Direct/IndirectReg/IndirectMem）；间接 jmp → manual `IndirectJump`（v1 不实现）；
   直接目标不可生成/未知 → 统一 manual（`CalleeAbiUnsupported`/`UnknownTarget`），不得落空；直接 jmp 出界 v1 manual 或 tail（S1b 接）。
7. **输出**：全部定义的**前置原型**（同源签名）+ 定义；`support.hpp` 的 stub 全部 `inline`；shim 按 `(slot,arity)`
   排序去重；`functions.cpp` 可单独 `-fsyntax-only`。
8. **guard**：只扫 `functions.cpp`/`support.hpp` 的 C++ 代码 token（不扫 TSV）；禁词用标识符边界；
   生成注释/ABI 摘要避免裸寄存器名和 frame 词（用 `ecx_arg=` 形式）。断言具体 lowering 形状 + 无禁词 + 确定性。
9. **manifest/manual**：`manual.tsv` 加 `class`（x87/sse/mmx/string/atomic/gp/…，可由 `fp_or_vector` + 操作数 reg class 机械得出）
   与 `form`（归一化操作数形态）；统计按 `(reason,class,form)` + distinct `func_ea`。spot 归属 EA 写进 `detail`
   （phi 边/参数缺失记到当前终止符或调用 EA）。
10. **整函数/manual 口径**：label-only 组照常 lowering（§7.5）；range<entry 照常（§7.8）；import thunk 组先
    `ImportThunkBody` 并计数（>20 再处理）；`no_ret` 不发 manual，函数尾补 `return {};` 并记 manifest note；
    `ret` 时 EAX 不可用 → `return {};` + manifest note `ret_value_undefined`（不算 manual spot）；
    fallthrough 到函数尾 → `return {};` + 记 `fallthrough_return`；`ret_imm_conflict` 只记录。
11. **flags（S1a 范围）**：只支持同块 `cmp/test → jcc`（含同块 `cmp/test` 后经无 flag 指令到 jcc）；
    其它 producer（add/sub/and/or/xor/inc/dec/shift/sbb/neg/mul/div/call/结构指令/不支持指令）之后 flags 不可用，
    消费 → manual（`FlagProducerUnsupported`/`FlagUndefined`）。公式用 `std::uint32_t`/`int32_t` 显式转换，不用有符号溢出 UB。
12. **S1a 明确 manual**：`Sbb/Setcc/Rol/Mul/Div/Idv`、间接 call/jmp、x87/SSE/MMX、string、atomic、segment override、
    `[esp...]`、LEA 取 frame/参数地址、`UndefinedValue` 读、未知目标。⛔ 不要为它们写识别逻辑。

### 8.3 S2+ 顺序（依 census 实际数字；每类先出 spot/函数计数再动手）
1) 逐 op 补 decode `Op` 并 lowering：先 `Imul`(1,191) → `Adc`(331) → `Not`(待测)；`Cmov` 仅 1 条保持 manual；
   `Movsx` 计数待测；`Setcc` 已有 Op（S1b 起 lowering）。每项追加 enum/map_op/条件表，validator 保持显式拒绝（不改 ABI 路径）。
2) x87（19,609/572）→ 间接调用（4,348/1,681）→ FS（2,332/722）→ SSE/MMX（2,012/67）→ string（433/193）→
   atomic（278/181）→ LEA 局部/参数地址（8,232 条，先拆 local/param/esp 再定）→ ESP-relative（先测）。
3) 每阶段：先全量报告，再做该类，跑本阶段具名守卫；不改坏 S1 守卫。⛔ 不整函数手写绕过 >20。

## 9. S1a 交付后的父级裁决（2026-12-21 追加）

S1a 已交付（见 `.tmp/age-codegen/s1a-report.md`）：5,550 组全部有原型+定义；auto 377 / local manual 4,832 /
manual_function 341；可 syntax-only；两跑同哈希；具名 CTest 1/1。以下裁决后续阶段：

1. **ABI scan 口径保持骨架流程不变**：proc 用 extent，collapsed/label 用 sidecar；**不要**为 74 个 proc 组把 chunk
   并进 ABI scan（会改 ABI facts→abi_unsupported）。emitter 的 ranges 才 union extent+sidecar（含 proc 低位 chunk）——
   即"签名冻结、代码范围更全"。写进 manifest/报告口径。
2. **覆盖缺口（123 组 / 16,031 static insns，多为 jump-table/间接跳转后的 chunk）**：本线**不做** jump-table/间接目标恢复
   （属复杂识别/目标解析，明确不做）。manifest 用 `static_insns` vs `decoded_insns` 暴露缺口；报告单列。不静默：
   若某组 uncovered>0，在报告里列 EA/数量（S1a 报告已列）。
3. **`pop_without_push`（7,221）/ `undefined_value push(r32)`（3,108）**：这是 S1b 必须处理的真实缺陷大类
   （callee-saved push/pop 保存对 + prologue/epilogue save 未识别）。S1b 必须：对 EBX/ESI/EDI/EBP 做 push/pop
   配对（栈式配对；匹配的 push 不读值/不进 pending，匹配的 pop 结构跳过；不匹配→manual），复用 body_abi 的
   read-clear 口径；不得用"空 pending+callee-saved"当证据。目标：这两类 remove 到 ≤20 或解释残留。
4. **`push_cross_block`（2,591/1,187）**：>20。S1b 加机械扩展：pending 沿唯一前驱/唯一后继边传播（phi 风格，
   值已通过跨块 phi 存活）；多前驱 pending 不一致或分支边界→manual。不为它做通用 ESP tracking。
5. **`unknown_target jmp(rel)`（1,720/709）**：S1b 接直接 tail jmp → typed tail call（`return guest_fn_*(...)`）；
   目标不可生成/未知→manual `CalleeAbiUnsupported`/`UnknownTarget`。
6. **S1a 已知 manual 大类**（S1b/S2 排期；按 >20 处理，不整函数手写）：
   directive_call_unsupported 15,267/3,445（S1b）；arg_address_taken 4,932/1,084（S2c：先拆 local/param/esp 再定）；
   indirect_call 2,695+1,376（S2：typed handle 表）；fp_or_vector x87 15,782/494（S2 x87）；
   flag_producer_unsupported（S1b 完整 flags）；segment_override 735+（S2 FS）；esp_relative 510（S2 先测）；
   imul 563/（S2a decode Op）；shift_variable 228（S2 先测/可作简单 CL 计数支持）；frame_register_read 215 /
   frame_modified 104（S2 先按原因拆：frameless EBP 读、chunk/相邻函数 prologue、EhPartial）。
7. **S1b 范围确认**（覆盖 §8.1）：direct call/import shim/tail jmp、BodyAbiFacts 全接线、push/pop save pairing、
   pending 跨 trivial 边、完整 flags（含 undefined 位/inc-dec 保 CF/移位 &31）、Sbb/Setcc/Rol/Mul/Div/Idv、
   support 去重排序、全量报告 + >20 census。不再扩其它类。

## 10. S1a 复审结论与 S1b 合同（2026-12-21 追加）

S1a 复审（`.tmp/age-codegen/s1a-review.md`）：S1a 里程碑成立（会计/确定性/可编译/独立抽样 OK；5 处真变异）
但 **S1b 开工前必须修 3 项前提**。父级接受并裁决如下（S1b 实现者执行）：

### 10.1 S1b 前置修复（先做，单独提交给复审看）
1. **`push ecx` dummy 过度跳过**（`lower.cpp:1096-1116`，70 处、实例 0x40E710）：**删除该特判**——`push ecx`
   一律按普通 push 进 pending（若 ECX 未定义则 `undefined_value` spot，若已定义则保留值）；不再按
   "StandardEbp 且无 sub esp 且后一条不是 call"跳过。body_abi 的 `ecx_push_dummy_excluded` 只作 ABI 证据，不作 codegen 依据。
   若删除后该形态 spot >20，再按 census 裁决；不得用该特判丢实参。
2. **callee-saved 保存对（跨块/跨 call）**：EBX/ESI/EDI/EBP 的 push/pop 配对改为**函数级前扫 + 栈式匹配**
   （push 入栈、pop 匹配栈顶；中间 push/pop 计数平衡；跨块/call 有效）。匹配的 push 不读值/不进 pending；
   匹配的 pop 若该寄存器是 ABI 参数→把寄存器值恢复为参数名，否则→标为**不可用**（后续读→manual）；
   不匹配→manual。⛔ 不用 pending/空队列当保存对证据。实例 0x401410 的 `push esi` 不得再被 manual call 吞掉。
3. **manual/indirect call 的 pending 记账**：被 manual/indirect call 消费的 pending push **不得静默清空**；
   每个这样的 push 记一条 manual spot（新 reason `call_args_unconsumed`，action=`manual_call_args`），
   或等价地让 call spot 的 detail 列出 push EA 且这些 push 不计入 lowered。目标：S1a 的
   `pop_without_push`(7,221)/`undefined_value push`(3,108) 显著回落并给出残量解释；`undefined_value phi`(1,750/956)
   在 save-pair 修完后重数并记录。
4. **pending 跨 trivial 边**：唯一前驱/唯一后继边且列表一致的 pending 可传播（phi 风格）；多前驱不一致→manual。
5. **read-clear 统一**：把 `body_abi.cpp` 的 read-clear 谓词（self-mov/self-lea/or~0/and0/xor-sub-sbb r,r/
   paired push-pop/prologue save）抽成共享 helper（`body_abi.cpp` 与 emitter 共用，语义不变），
   或至少加"与 body_abi 判定一致"的交叉守卫；`BodyAbiFacts` 的 frame/width/address_taken/ecx_push_dummy 等**真正接线**使用。
6. **movsx/movsxd 分类修正**：`tables.cpp` 的 `string` class 用精确 mnemonic 集合，不用 `movs` 前缀
   （当前 143 spot/62 函数被误记 string）。重出 census；`Movsx` 归 S2a（需 decode 增 op）。
7. **守卫补洞**：
   - jcc **极性/公式**精确断言（jz/jnz/ja/jb/jl/jg 的条件+真/假边；OF/SF、8/16 位、sar 有符号性）；
   - driver 自检补"**全部原型在定义之前、逐条签名与定义同源**"；guard 覆盖 render 顺序（现有 driver 自检只有计数）；
   - 变异自测中 `Cond::Ne` 反转必须能让守卫红。
8. **结构跳过补栈序检查**：同块 callee-saved 配对必须栈式（`push ebx; pop ecx; pop ebx` 不得都跳过）。

### 10.2 S1b 本体（前置修复后）
- 直接调用/尾跳/import shim：two-pass index（组 ABI + import thunk）、typed `guest_fn_*`/空 shim、参数序、返回 EAX、
  cleanup、`CalleeAbiUnsupported`/`UnknownTarget` 统一 manual；import shim 空 stub 去重排序。
- 完整 flags（同块）：add/sub/and/or/xor/inc/dec/neg/shift/rol/sbb/mul/div 的 CF/ZF/SF/OF 公式 + **undefined 位**
  跟踪；`count & 31`；count==0 不改 flags；inc/dec 保留 CF；支持 **PF**（jp/jnp）。`flag_unsupported_bit` 残量
  按 AF/DF 记录。**跨块 flags（`flag_cross_block` 228/137）→ S1c**（>20，必须做，不在 S1b）。
- 操作：Sbb、Setcc、Rol、Mul、Div、Idv 的 lowering（32-bit/imm 范围）；变量移位（CL）→ S1c/测后定。
- `form_unsupported`（16 位 mov/movzx/cmp 等，202/61）能机械扩就扩；否则列入 S1c。
- 全量报告：所有 status 分布、`(reason,class,form)` top、残量整函数原因；两跑哈希；syntax-only；守卫计数。

### 10.3 S1c / S2 归属（>20 类必须有去处）
- **S1c**：`flag_cross_block`（228/137）跨块 flags 物化；LEA 局部/参数地址（4,932/1,084，先拆 local/param/esp）；
  ESP-relative（先测）；`frame_slot_unknown`（1,138/161，BodyAbiFacts 接线后重测）；`form_unsupported` 残量。
- **S2a（decode 增 Op + lowering）**：Imul(1,191)、Adc(331)、Movsx(143)、Not(待测)；Cmov(1) 保持 manual。
- **S2b**：x87(19,609/572) → 间接调用(4,348/1,681, typed handle 表) → FS(2,332/722) → SSE/MMX(2,012/67) →
  string(433/193) → atomic(278/181) → 变量移位(228) 等。
- **S2c**：`frame_register_read`(215)/`frame_modified`(104) 按原因拆分后处理；已确认的 123 组/16,031 uncovered
  static insns **不做目标恢复**（manifest 可见）。

## 11. 用户新指令（2026-12-21 之后）：直译形态，覆盖 §2/§8 的变量模型（本文件 §11 优先）

用户原话（2026-12-21 会话）：
> 不要重新设计变量名. 直接用寄存器名称. ecx_arg就是ecx, 所有动作就原样使用. 不要做任何重建动作

用户对两个澄清问题的选择：
- **flags 也直接用局部变量**（`cf/zf/sf/of/pf/af`），逐指令更新/读取；不做条件融合。
- **栈/prologue 保留现有**：识别标准 prologue/epilogue（不逐条执行）；`[ebp+8+4k]`→`argN`；`[ebp-d]`→frame helper；`esp/ebp` 不物化。

### 11.1 生成体形态（已裁决）
1. **寄存器变量**：函数体内直接使用 C++ 局部/参数名 `eax, ecx, edx, ebx, esi, edi`（以及 `argN` 栈参数）。
   ABI 寄存器参数改名：`ecx_arg`→`ecx`、`edx_arg`→`edx`、`eax_arg`→`eax`、`ebx_arg`→`ebx`、`esi_arg`→`esi`、`edi_arg`→`edi`；
   参数顺序沿用骨架（ecx,edx,eax,ebx,esi,edi,arg0,arg1,…）。栈参数名仍 `argN`。
   非参数的寄存器在函数顶声明为 `std::uint32_t <reg> = 0;`（参数不重复声明）；`esp/ebp` 不声明（按上一条结构处理）。
2. **删掉 S1a 的重建物**：`vN` 值名、phi、块边赋值、GPR liveness/definedness、`undefined_value` 占位、
   `FlagExpr` 生产者/消费者融合、跨块 flags 物化、`flag_cross_block`/`flag_unsupported_bit`/`flag_producer_unsupported`。
   指令直接读写寄存器变量（`eax = ...;`），不再为每次写造新值名。⛔ 不引入新的分析/重建 pass。
3. **flags**：函数顶声明 `bool cf = false, zf = false, sf = false, of = false, pf = false, af = false;`。
   每条指令按 x86 语义**立即更新**它定义的 flag，消费者（jcc/setcc/adc/sbb/…）直接读这些变量。
   未定义位的口径：该指令未定义的 flag **保持不变**（不做 undefined 追踪）；未定义位在真实 CPU 上不可依赖。
4. **控制流**：保留最小标签（`L_<EA>`）/`goto`；不重建 CFG、不做 SSA/phi/活性分析。分支目标按解码出的 branch_target。
5. **栈/调用**：沿用 §8/§9/§10 的结构处理（prologue/epilogue 跳过、`[ebp+8]`→`argN`、`[ebp-d]`→frame helper、
   pending push 供 typed 调用、callee-saved 保存对、manual call 记账、direct call/import/tail 等）。
   `push` 的快照值仍需普通临时变量（寄存器可变；用 `pN` 命名，别用 vN/寄存器名）。
   配对 pop 恢复：若该寄存器是 ABI 参数→赋回参数名；否则→`= 0`（等价于入口 0）。不匹配→manual。
6. **保留 manual**：无法处理的指令仍显式 `// MANUAL @0x...` + 占位（对被写的寄存器赋 0 占位）+ manual.tsv；
   不再有 `undefined_value`/`flag_*` 类 manual。整函数 manual 仍只用于结构性问题（无 ABI、decode/CFG 失败等）。
7. **守卫**：禁词扫描改为**允许**寄存器名/flag 名（`eax`…`edi`, `cf`…`af`, `argN`, `pN`），仍禁止
   `r_eax`、`f_cf` 式状态模型、FENV/MXCSR/x87/SSE 状态词、`vN`/phi 变量、guest 状态结构体；断言直译形状
   （如 `eax = ecx;`、`if (cf) goto`、flag 更新、参数改名）。不再断言旧的 vN/phi 形状。
8. **"不要做任何重建动作"**：S1a/S1b 的 phi/liveness/definedness/flags 融合/跨块 phi 代码**删除**（不是留着不用）。
   可保留机械部分：解码、范围/标签、ABI 签名、栈/参数映射、保存对配对、pending 调用参数、typed 调用、输出。
9. **语义取舍口径**（写进报告）：非参数寄存器入口按 0；flags 入口按 false；调用后 ECX/EDX/flags 按"不改写"
   处理（guest 合法代码不应依赖 caller-saved 跨调用值）。这些是直译形态的明文约定，不再做未定义追踪。
10. 旧 §10 的 S1b/S1c 清单按新形态重排：flag_cross_block/flag_* 类消失；direct call/import/tail、完整 flags 公式、
    Sbb/Setcc/Rol/Mul/Div/Idv 仍做；x87/SSE/string/atomic/segment/间接调用等后置类不变。

## 12. 用户 flags 口径（2026-12-21 后续指令；覆盖 §11.1.3 / 问题 1 的"flags 局部变量"选择）

用户原话：
> 这里之前我记得有评估过, 绝大部分的EFLAGS变更消费都紧挨消费点(jmp系列), 不用在每个指令计算所有flags, 只在读取flags时提取前一个指令的值. 如果发现前一个指令没有产出eflags(有个别场景被复用了), 直接阻塞交给人工处理

已裁决：
1. **不设 `cf/zf/sf/of/pf/af` 状态变量，不在每条指令计算 flags**。生成体里没有跨指令存活的 EFLAGS 变量。
2. **消费者（jcc/setcc/adc/sbb/cmov 等）只从紧邻的前一条指令提取 flags**：
   - 必须是同一 basic block 内、执行顺序紧邻的前一条指令；消费者在块首（label 后、可能有其它前驱）→ 无前一条 → manual。
   - 前一条指令必须**产出该消费者需要的 flags**（由它的语义表决定；只产出部分 bit 而需要未产出的 bit，如 inc 后消费 CF、mul 后消费 ZF → 视为未产出）→ 否则该消费者 **manual spot**（阻塞交给人工，不往前追溯、不设 flag 状态）。
   - 条件从该前一条指令的语义/操作数/结果直接生成（`cmp; jne` → `if (!(a == b)) goto ...` 之类）；只在本次消费需要时取前一条的旧操作数/结果，允许为此产生**一次性**临时值，但不产生 flags 变量。
   - 不跨 call、跨块、跨其它指令复用 flags（包括 `test; jz; mov; jnz` 的复用场景 → 后面的 jnz manual）。
3. 这一条覆盖 §11.1.3（"flags 局部变量逐指令更新/读取"）；§11 其它条款（寄存器直译名、不重建 vN/phi/活性、栈/prologue 保留现有）不变。
4. 报告/manual.tsv 用单独 reason（如 `flag_prev_no_produce` / `flag_prev_not_adjacent`）统计该阻塞类的 spot 与函数数；若 >20 再按用户阈值讨论，但**不自动往前追溯**。

## 13. 输出拆分：按地址拆成 16 个文件（2026-12-21 用户新要求）

用户原话：`请安排根据地址, 拆分成16个文件. 目前单个文件过于巨大了`

已裁决（实现者执行，不改已有 API/语义）：
1. 生成物从单个 `functions.cpp` 改为 `functions_00.cpp` … `functions_15.cpp` 共 **16 个**（程序化 `%02d` 命名），
   外加一个共享原型头 `functions.hpp`。每个 part 文件 `#include "functions.hpp"`（内含所有 5,550 个原型）和 `support.hpp`；
   原型**不再**在每个 part 里重复 5,550 条。
2. 拆分口径：按 **EA 升序**把 5,550 组切成 16 个 **连续地址区间**（相邻 chunk），按累计 `decoded_insns` 均衡切点
   （总量/16 的目标，保留 EA 序；确定性、可复现）。每个 part 文件头部注释写：
   `// part NN/16 EA [0x........, 0x........] groups=K decoded_insns=N`。
3. `manifest.tsv` 末尾追加 `part` 列（如 `functions_07.cpp`）；其余列不变。`manual.tsv` 不变（`func_ea` 可定位到 part）。
4. 驱动自检：全部 5,550 个定义恰好出现在一个 part；`functions.hpp` 原型数=5,550 且与定义签名逐条一致；
   每个 part 可单独 `-fsyntax-only`。可编译验证改为对 16 个 part 逐个 `c++ -std=c++20 -fsyntax-only -I <outdir>`。
5. 确定性：两跑对 16 个 part + `functions.hpp` + `support.hpp` + `manifest.tsv` + `manual.tsv` 全部字节一致。
6. 若 5,550 组的 EA 有序切点在某些区间非常不均，仍保持连续 EA 区间；只按 decoded_insns 目标调切点，不重排组。

## 14. S1b 复审后的修复合同（2026-12-21）

S1b 复审结论 **不放行**（`.tmp/age-codegen/s1b-direct-review.md`）：pN 块内重声明遮蔽（4 函数/6 实参静默错值）、
typed call 缺实参门（manual/unknown ABI 或 pending≠声明仍发 live call/0 占位）、18,232 个 spot 无 MANUAL 注释、
tN 无条件物化/`pN` 死声明、守卫缺跨块 pending 与 CallArgMissing 断言。父级裁决：**全部必修**，顺序如下：

### 14.1 P0（阻断，必须修）
1. **pN 作用域**：⛔ 不再块内重声明。`pN` 只在“其快照会被别的块消费”时函数顶声明，push 处赋值为 `pN = value;`；
   只在本块消费/不消费的 push 用块内快照或不落值。修后验证 review 点名的 4 个函数（`0x4EB7BD`、`0x509A8A`、
   `0x50C71C`、`0x512454`）实参正确；补“push 在 A 块、call 在 B 块”的合成守卫。
2. **typed call/tail 门**：live typed call 仅当 callee 签名确认（`BodyAbiResolution` generated、非 label、无
   `unknown_reasons`、`width_unconfirmed/type_unconfirmed` 为 false；具体谓词写进报告）且 **pending 栈参数与 callee
   声明的栈槽恰好一致**（不缺不多、宽度可表示）且寄存器实参可得。否则 **call/jmp 指令本身**记 manual/incompatible
   （`call_skipped`，`eax=0` 占位 / tail `return 0;`），被它消费的 push 全部记 spot（不静默清），⛔ 不再发 0 占位实参 /
   丢 surplus 后仍 live。新增 `incompatible.tsv`（`func_ea, symbol, site_ea, kind, target_ea, target_symbol, form, reason, detail`，
   按 EA 排序）报告这些调用点；import thunk→空 shim 仍按调用点 arity 走原逻辑。manual/indirect call 的 pending 同样逐条记账并注释。
3. **MANUAL 注释**：`manual.tsv` 每条 spot 必须在生成函数文本里有对应 `// MANUAL @<spot_ea>`（可在消费点/块尾注释里点名该 EA）；
   重点补 `call_arg_missing`、`push_surplus`、`push_cross_block`、`call_args_unconsumed`。驱动/守卫加检查：
   manual.tsv 的 spot EA 能在对应函数文本里找到 MANUAL 标记（0 漏）。特别地，缺参/live call 一旦被门拦住，其调用点与相关 push 都要有注释。
4. **守卫补洞**：加跨块 pending（值与最终实参）、CallArgMissing/PushSurplus/unknown-ABI callee 门、manual 注释覆盖；
   review 实测的两个盲区（关跨块 pending 传播、去掉 CallArgMissing spot）必须能让 CTest 红；修 tN/pN 时同步更新旧形状断言
   （`body_emit_guard.cpp:316-319/583`）。

### 14.2 P1（同轮完成；与 P0 冲突时保 P0）
5. **tN 最小化**：普通指令直接 `reg = ...;`（如 `edi = (edi ^ edi);`），不再无条件 t0/t1/t2；只在**同块紧邻下一条消费者**
   需要旧操作数/结果时物化（ZF/SF/PF 用结果，CF/OF 才需 lhs/rhs；必要时只保存所需值），保留 `mul` 的 64 位积、
   `div/idv` result 结构等语义必需临时；`cmp/test` 无消费者可省。更新守卫断言（不再锁 t0/t2；断言直译形状与精确 flag 条件）。
6. **pN 死声明**：函数顶只为“会被其它块 pending 消费”的 push 声明，去掉 30,482 里大量未引用项。
7. **pending join**：多前驱 `pending_out` 列表**完全一致**时机械传播；不一致→不传播（消费处仍 manual）。不引入寄存器 phi/活性。
8. `emit.h` 里“flag bools”旧注释改为 §12 口径（无 flags 变量、仅相邻提取）。
9. `handle_manual_instruction` 里非 call 失败的 `Pop` 不得静默 `pending_.pop_back()`；要么记消费侧 spot，要么保持 pending。

### 14.3 明确不做（本修复轮）
- ⛔ 不改 ABI 骨架/manual-overrides/组数据；callee 签名不可靠就 gate 成 incompatible/manual（后续若要修 ABI 数据另立单）。
- ⛔ 不给 flag 加变量、不往前追溯 `flag_prev_*`（保持 manual，§12）。
- ⛔ 不做间接调用/x87 等 S2 类。
- 保持 16 分片与 §13 输出形状；`functions.hpp`/`support.hpp`/manifest（含 `part`）/manual 不变列；新增 incompatible.tsv。

### 14.4 验收
- 构建 `age_engine_body_emit_gen`/`age_engine_body_emit_guard`；具名 CTest 绿；前述 4 个 pN 函数实参复查；
- 全量 5,550 两次到新目录（建议 `.tmp/age-codegen/s1b-fix-out-a|b`），16 part + header/support/manifest/manual/incompatible 全哈希一致；
  16 part 逐个 `-fsyntax-only`；
- 报告 `.tmp/age-codegen/s1b-fix-report.md`：新 status/spot 分布、**call 门拦下的调用点数/目标数/原因分布**、
  MANUAL 注释覆盖率（应为 0 漏）、pN 死声明数（前→后）、tN 数（前→后）、join pending 传播效果、守卫变异（≥4 处红）、
  4 个 pN 函数前后实参、没做/待裁决。

## 15. 用户放宽 flags 扫描（覆盖 §12 的严格邻接；2026-12-21 追加）

用户原话：
> 这里只要不涉及到label, 纯指令跳过是可以做的安全操作. 除非存在后面有跳转到比较指令和jmp中间的, 才需要阻塞

已裁决（覆盖 §12 的"只看紧邻前一条"）：
1. 消费者（jcc/setcc/adc/sbb/cmov 等）向前扫描**同一函数线性指令序**，跳过**不写所需 flag bit 的纯指令**
   （mov/lea/push/pop/nop/x87 fld/fstp 等已知不写 flags 的；manual 但已知不改 flags 的指令也可跳过），
   直到每个所需 bit 的**最近写入者**；每个 bit 可以来自不同指令（如 inc 写 ZF 但保留 CF：ZF 来自 inc，CF 来自更早的生产者）。
2. **阻塞条件**：生产者与消费者之间（含消费者自身位置）出现 **label / 分支目标**（即存在跳到两者中间的可能）、
   或跨越非连续 gap、入口、`jmp/ret` 等非 fallthrough 边界 → 阻塞（`flag_prev_not_adjacent` / 新 `flag_label_between`）。
   仅允许沿**无 label 的 fallthrough** 跨块（例如 `cmp; jz L; jnz M` 的 fallthrough 路径，若 L/M 不指向中间；需核对无分支目标落在中间）。
3. 最近写入者必须**定义该 bit**；若它是 call、未知/无法确定 flag 影响的 manual 指令、结构性的 `sub/add esp` 等不 lowering 的
   flag 写入者、或指令本身不定义该 bit → 阻塞（`flag_prev_no_produce`）。不会追溯穿过这些写入者。
4. **不设 flags 变量**。生产者只为本轮消费者需要的 bit 计算一次性值（临时变量；消费者在后继 fallthrough 块时函数顶声明），
   没有未来消费者的生产者不生成 flag 代码。⛔ 不做每指令全 flags 计算、不做跨任意分支/块的 flags 状态。
5. 守卫随之更新：`cmp; mov; jz` → auto（条件由 cmp 生成）；无 label 的 fallthrough `cmp; jz; jnz` → auto（如无中间 label）；
   有 label/分支目标落在中间 → 阻塞；`call; jz`、`inc; jc`（CF 来自更早）、`shl/手册指令 writer` 等按上表判定；
   `flag_prev_*` 计数重出，报告阻塞原因拆分（label_between vs no_produce）。
6. 本 §15 覆盖 §12 的严格邻接规则；§11 直译变量模型、§13 分片、§14 修复合同其余条款仍有效。

## 16. 用户澄清后的 call 门收窄（2026-12-21 追加）

用户原话：
> 我没明白发生了什么. 如果一个函数的ABI明确自己需要ecx, 那其参数列表就有一个叫做ecx的参数, 而外面就应该在调用的时候传入它, 即使实际上没有mov ecx, xxx指令(比如, 继承ecx)

已核语义：
- 生成函数签名里若 ABI 有 `ecx` 参数（body 读到 ECX / ABI 判定需要），调用点就传**当前 C++ 变量 `ecx`**；不需要在调用前有 `mov ecx, ...`（继承/沿用当前值）。
  例：产物 `functions_00.cpp` 的 `guest_fn_00401530(std::uint32_t ecx)` 尾调用 `return guest_fn_004010C0(ecx);`；`guest_fn_00401CB0(ecx, arg0…arg8)` 的调用点是 `guest_fn_00401CB0(ecx, p8, …, p0)`。
- `caller_conflict_ecx` 不是"callee 需要 ECX 但 caller 没写"；它是 ABI 骨架的**无参数标记**：callee body 未在写前读 ECX（不需要 ECX 入参），
  而 caller 侧写入证据混合（有些 caller 写、有些不写），所以没有加 ECX 参数、只留下该 marker。签名（无 ECX 参数）本身仍确定。
- 父级裁决：**把 call 门的"签名不可靠"集合收窄**——`caller_conflict_ecx`/`caller_conflict_edx` 与仅影响 cleanup 的
  `ret_imm_conflict` **不阻塞** live typed call；`extent_incomplete`/`regs_unconfirmed`/`esp_stack_unconfirmed`/
  `control_flow_unknown`/`width_unconfirmed`/`type_unconfirmed`/`decode_failed`/`abi_evidence_missing`/`frame_unconfirmed`/
  `unsupported_reason` 仍阻塞。call 门仍要求 pending 栈参数与 callee 声明栈槽**恰好一致**。
- 预期：`callee_abi_unsupported` 里约 3,940 个 `caller_conflict_ecx` 调用点恢复 live typed call（报告前后计数与样例），
  其余 gate 行为不变；守卫加用例：callee ABI 明确有 `ecx` 参数 → 调用点传当前 `ecx`（即使没有 mov ecx）；
  callee 仅 `caller_conflict_ecx` → live call 且**不传** ecx。

## 17. 修复轮复审后的收口裁决（2026-12-21 追加）

复审 `.tmp/age-codegen/s1b-fix-review.md`：**有条件放行** — P0/§15/账目/守卫全通过；唯一未完 P1 是 3 处旧注释
（`emit.h:8`、`lower.cpp:9`、`body_emit_guard.cpp:3` 仍写"紧邻同一基本块/adjacent-only"）。父级裁决（最后一轮小修）：

1. **只在 `emit.h`/`lower.cpp`/`body_emit_guard.cpp` 改注释**为 §15 口径（扫描同函数线性 fallthrough、跳纯指令、
   label/branch-target 阻塞、无 flag 变量）。不重跑生成物也可，但以下 2/3 要一起做。
2. **call 门收窄（§16 细化）**：`unknown_reasons` 按 token 拆；allowlist 只有 `caller_conflict_ecx`（及将来
   `caller_conflict_edx`）不阻塞；**未知 token fail-closed**；`ret_imm_conflict` **保持阻塞**（§16 允许它放行的
   说法以此为准）。其余不变。预期 live typed call 恢复约 2,463 条，incompatible 10,074→约 7,611；给出实测。
3. **sparse stack-offset hole 口径**：live typed call 要求 callee 的栈槽偏移**恰好连续** `0,4,8,…,max`
   （无洞）；有洞 → 该 call/jmp 本身 gate（`call_args_mismatch`，detail 写 sparse stack offsets），记 incompatible，
   ⛔ 不再用"max 槽数"比较后只传声明 offset、静默丢中间 push。补合成守卫（目标 offsets [0,8]、pending 3 槽 → 不 live）。
4. 守卫补：caller_conflict 放行（callee 仅 `caller_conflict_ecx` → live 且不传 ecx；callee 有 ecx 参数 → 调用点传当前 ecx，即使无 mov）、
   sparse-hole、P1.7 join pending、P1.9 非 call Pop 不静默 pop、PF 位。现有守卫保持绿。
5. 验收：构建两 target；具名 `ctest -R '^age-engine-body-emit$'` 绿；全量两次到 `.tmp/age-codegen/s1b-fix2-out-a|b`；
   16 part + header/support/manifest/manual/incompatible 全同哈希；16 part 逐个 syntax-only；报告
   `.tmp/age-codegen/s1b-fix2-report.md`（前后：live typed call 数、incompatible 行数、caller_conflict 放行数、
   sparse-hole gate 数、status 分布、守卫变异实测）。不改 ABI 骨架/overrides/组数据，不改 CMake。
6. **ABI 数据问题另记**（不在本轮修，不写 heuristic）：`sub_4E73EB`(manual_043 多报 1 槽) 965、
   `___CxxFrameHandler3` 442、`sub_4034C0/D0` 315、operator delete/new[]、`_sprintf_s` 等是冻结 ABI 对
   no_ret/尾跳包装函数/异常处理少报或多报栈参；请把原因+样例+计数写进 `.tmp/age-codegen/abi-data-followups.md`
   供后续 ABI 数据/尾跳继承单使用，不在 emitter 加猜测。

## 18. S2a：decode 增 Op + lowering（2026-12-21 追加；S1b 已收口后下一阶段）

S1b 收口：`s1b-fix2-review.md` 判定可宣布 S1b 完成；最新产物 `.tmp/age-codegen/s1b-fix2-out-a/`（21 件）。
S2a 范围（按 §8.3 顺序；⛔ 不加复杂识别，不支持的形态 manual）：

1. **decode 增 Op**：`ir.h` 末尾追加 `Op::Not`、`Op::Imul`、`Op::Adc`、`Op::Movsx`（不动既有枚举值）；
   `decode.cpp` 的 `map_op` 加对应 mnemonic；`ir.cpp` 的 `op_name` 补齐；`validator.cpp` 对这四个新 Op
   **显式保持拒绝**（与 Unclassified 同等失败，不改既有 ABI 行为；如 enum switch 需显式处理则只加拒绝分支）。
   `movsxd`/`cmov` 不加（计数 ≤20/形态复杂，保持 manual）。
2. **lowering**（emitter）：Imul（common 32-bit 2/3-operand 形式）、Adc（32-bit，读 CF）、Not（32-bit，8/16 位可）
   、Movsx（8/16→32）；不支持形态走 `form_unsupported`/`op_unsupported` manual。
   flags：Imul 写 CF/OF、ZF/SF/PF/AF undefined；Adc 读并写 CF、写算术 flags；Not/Movsx 不写 flags。
   flags 扫描表/最近写入者语义同步；Adc 的 CF 取最近 CF 写入者（同 §15 规则）。
3. 计数（expanded .lst 粗计，collapsed 另计）：Imul ~1,091 expanded（survey 全量 1,191）、Adc 51、Movsx 143、Not 59；
   全量自测以新 census 为准，>20 才做；其余保持 manual。
4. 守卫：每个新 op 的 lowering 形状 + flags 判定 + 不支持形态 manual；现有守卫保持绿；因为改了共享 decode/validator，
   同时跑与它们相关的具名守卫（`age-engine-body-emit`、`age-engine-abi-liveness`、`age-engine-body-abi`，必要时
   `age-engine-abi-prototype`；⛔ 不跑全量 CTest）。
5. 产物：重跑 5,550 两次到 `.tmp/age-codegen/s2a-out-a|b`，16 分片 + functions.hpp + support.hpp + manifest.tsv +
   manual.tsv + incompatible.tsv 同哈希；16 part 逐个 syntax-only；报告 `.tmp/age-codegen/s2a-report.md`
   （op 前后 spot 对比、status、generated 样例、守卫变异实测、没做/待裁决）。
6. 不改 ABI 骨架/overrides/组数据/CMake；不 commit；`incompatible.tsv`/manifest/manual 列不变。

## 19. 输出统一目录（2026-12-21 用户要求）

用户原话：`请在一个统一的目录里面输出生成的代码. 目前每次我都得看到底当前的subagent在用哪个目录测试`

已定：
- **唯一主输出目录：`.tmp/age-codegen/generated/`**（当前已放入 s2a-out-a 的 21 件，哈希一致）。
  每次生成覆盖这 21 件（16 part + functions.hpp + support.hpp + manifest.tsv + manual.tsv + incompatible.tsv）。
- 所有 subagent 的主输出都写 `generated/`；不再把 `<stage>-out-a|b` 当主目录。
  确定性第二跑写 `.tmp/age-codegen/.verify/`（比对后删除）；阶段报告仍在 `.tmp/age-codegen/<stage>-report.md`。
- 旧 `s1a-*` / `s1b-*` / `s2a-*` out 目录为历史，保留不动（除非用户要求清理）。
- 重生成脚本：`.tmp/age-codegen/regenerate.sh`；说明：`.tmp/age-codegen/OUTPUT.md`。
- 从本轮起 S2a 及以后：报告/回执里引用 `generated/` 为产物路径；不再要求用户去猜目录。

## 20. S2a 复审收口 + S2a-2（2026-12-21 追加）

S2a 复审（`s2a-review.md`）：**放行，0 阻断**；21 件哈希/ABI 列不变/样本正确/变异红。非阻断发现：
报告归因错（spots 多减的 1 条是 `0x4CF704 jns` 被 adc 的 SF 解除阻塞，不是 imul）；
validator 四 Op 显式拒绝无守卫（接受变异不红）；imm8 负值时符号扩展与 Adc SF/ZF/PF/OF 消费者未断言；
单操作数 imul 130（>20，按用户阈值应自动化）。父级裁决：

1. **报告更正**：改 `.tmp/age-codegen/s2a-report.md` 中 `0x4CF704` 的归因（adc 的 SF，不是 imul）。数字 -994 保持。
2. **守卫补**：validator 对 Not/Imul/Adc/Movsx 的显式拒绝必须有用例（合成字节断言诊断/被拒；把 validator 改成接受必须红）；
   imul imm8 负数符号扩展；Adc 的 SF/ZF/PF/OF 消费者断言（不只 CF）。
3. **S2a-2 单操作数 imul（130 个）**：实现 `imul r/m32`（隐式 EDX:EAX = signed EAX * src；CF/OF 定义按是否适合 32 位有符号；
   ZF/SF/PF/AF undefined；读 EAX+src、写 EAX/EDX）；内存源/别名按直译规则；16 位/8 位形态保持 manual。
   守卫补形状+CF/OF/ZF 阻塞用例；报告前后 spot（imul 137→?）。
4. 验收：具名 `age-engine-body-emit`（+ 因改 validator 守卫涉及的命令）；全量两跑到 `generated/` 与 `.verify/`（§19），
   21 件哈希一致；16 part syntax-only；报告 `.tmp/age-codegen/s2a2-report.md`（含 guard 变异实测、status/spot 前后）。
   不改 ABI 数据/CMake；不 commit。S2a-2 通过后进入 S2b（x87 15,782/494 → 间接调用 4,325/1,379 → FS → SSE/MMX → string/atomic）。

## 21. S2b-x87：x87 指令降为 soft helper 调用（2026-12-21 追加）

S2a-2 复审放行（`s2a2-review.md`，0 阻断）后可进入。范围 = **x87 一族**（`fp_or_vector` 的 x87 部分，当前约
15,782 spot / 494 函数）；SSE/MMX、间接调用、FS、string/atomic 不在本阶段。

1. **形态**：x87 指令降为 `age::generated::rt::x87_*` helper 调用；helper 在 `support.hpp` 中为**空 inline stub**
   （可运行语义后置）。**生成 C++ 里不得出现 x87/FPU/FENV 状态变量**；x87 值栈/控制字/状态字放在 runtime helper
   内部（host runtime state，不在生成函数里）。⛔ helper 名/注释不得含 guard 禁词（`cf/zf/sf/of/pf/af/eflags/fenv/
   fldcw/fnstcw/mxcsr/st0..st7` 等；例如 fnstcw/fldcw 用 `x87_store_control/x87_load_control`，fnstsw 用 `x87_status_word`）。
   生成代码必须过 `forbidden_token` 扫描。
2. **识别/解码**：允许两种实现方式（实现者选一并写进报告）：
   - 在 `DecodedInsn` **末尾追加**一个归一化 x87 分类字段（由 decode 从 Zydis mnemonic + 可见/隐式操作数填），
     不改既有 `Op`/validator/ABI 行为；或
   - 在 emitter 侧按已解码的 `mnemonic` + 操作数/宽度做 x87 表格（必须覆盖实际形态，不能靠猜）。
   x87 指令不写 EFLAGS 的加入 flag 扫描的 pure 跳过名单；`fcomi/fucomi/fcomip/fucomip`（若语料存在）写 EFLAGS——
   语料展开列表未见，若 collapsed 有且 ≤20 可保持 manual，>20 再处理。
3. **覆盖**（按 expanded 计数）：fstp 4,735、fld 4,514、fmul 1,630、fst 1,558、fadd 1,055、fild 934、fxch 707、
   fsub 525、faddp 430、fnstsw 362、fldz 294、fmulp 283、fdiv 207、fld1 185、fsubp 155、fcom 147、fcomp 129、
   fldcw 94、fsubrp 82、fiadd 72、fchs 61、fsubr 59、fidiv 59、fcompp 56、fistp 50、fimul 50、fnstcw 48、fdivp 42、
   fabs 31、fdivr 29、fdivrp 28、fucompp 18、fucomp 11、fisub 8、wait 7 等；collapsed 侧另计。
   - 数据/算术：fld/fst/fstp/fild/fist/fistp/fldz/fld1/fldpi/fxch/fadd/fmul/fsub/fsubr/fdiv/fdivr + pop 变体 +
     整数变体 + fchs/fabs/fsqrt 等；每形态 helper 编码宽度（m32/m64/m80/m16int/m32int/m64int）、pop 与否、ST(i) 索引。
   - 控制/状态：fldcw/fnstcw（helper 读/写 control，经 guest 地址）、fnstsw/fstsw（ax 则写 EAX 低 16 位并保留高 16 位；
     内存则 helper 写）、wait/fwait（helper 或 no-op）。
   - x87 compare（fcom/fcomp/fcompp/fucomp/fucompp）结果写 x87 状态字：helper 完成，不改 EFLAGS。
   - 内存地址按既有 `[ebp+...]`/`[reg+...]` 规则计算（`frame_base`/argN/`rt::` 地址）；`[esp...]`/frame-indexed/
     segment 等既有 manual 类别保持 manual。不支持的 x87 形态显式 manual（`fp_or_vector`），不猜。
4. **守卫**：x87 helper 调用形状（宽度/地址/ST 索引/pop）、fnstsw ax 的半字合并、fldcw/fnstcw 的地址参数、
   禁词扫描（helper 名/注释）、空 stub inline、unsupported manual；变异 ≥2（如把 fstp 当 fst、宽度写错、fnstsw 覆盖高 16 位）
   必须红。既有守卫保持绿。若改了 decoder/IR，跑相关具名 ABI 守卫（body-emit/abi-liveness/body-abi/abi-prototype）。
5. **验收**：构建；具名 ctest；全量两次到 `.tmp/age-codegen/generated/` 与 `.tmp/age-codegen/.verify/`（§19）21 件哈希一致；
   16 part 逐个 syntax-only；报告 `.tmp/age-codegen/s2b-x87-report.md`（x87 helper 表、前后 fp_or_vector 计数、样例、
   守卫变异、剩余 manual 形态清单、没做/待裁决）。不改 ABI 数据/CMake；不 commit；manifest/manual/incompatible 列不变。
6. 通过后顺序：S2c 间接调用（typed handle 表）→ FS → SSE/MMX → string/atomic；S1c 的 arg_address_taken/pop_without_push/
   push_cross_block/frame_slot_unknown 与 ABI 数据 followups 另行排期。

## 22. S2b-x87 复审收口（2026-12-21 追加）

S2b-x87 复审 `s2b-x87-review.md`：**放行，0 阻断**；读数/真实样本/flags/support/范围均通过；3 个新变异红。
非阻断但 **S2c 前必修**（父级裁决）：
1. **守卫补**：`guard_x87_helpers` 未覆盖 m16int/m80、fst/fist/fistp、算术内存/整数算术、fsubr/fdivr 反向；
   补齐后，review 的 3 个绿变异必须变红：`fsubr subtract_reversed→subtract`、算术内存去掉 `_int`、`fld` 宽度去掉 m80 支持。
   同时把报告的“守卫覆盖”描述改准确。
2. **kSafe 补五项**（语料 0 条但表要完整）：fbld/fbstp/ficom/ficomp/fldl2t；若因此语料产物不再变化则保持 21 件哈希。
3. 报告 `.tmp/age-codegen/s2b-x87-report.md` 修正：守卫覆盖范围、表外项/常量清单；不得再声称未覆盖的形态“已覆盖”。
4. 验收：构建 guard；`ctest -R '^age-engine-body-emit$'` 绿；3 个绿变异红并还原；生成产物若未变化则确认 21 件哈希不变
   （不然重跑全量并更新报告）。不 commit、不改其它。
5. 间接调用契约（S2c）等用户裁决（问题已发给用户：按调用点实参签名 / 全部作为不兼容报告先做机械类 / 用户给规则）。
   ⛔ 在用户回答前不启动 S2c 间接调用的实现。

## 23. S2c-FS：FS/GS 段内存降为 soft helper（2026-12-21 追加；间接调用契约待用户裁决期间先做机械类）

S2b-x87 收口复核（`s2b-x87-review2.md`）：**放行，0 阻断**；S2b 全部完成。间接调用（S2c）等用户裁决，
先做不依赖该契约的机械类：**FS/GS 段内存**（当前 `segment_override` 739 spot / 608 函数：`mov(m_fs32,r32)` 735、
`mov(r32,m_fs32)` 4；GS 在语料 0 条但一并支持）。

1. **形态**：FS/GS 内存操作数降为 `age::generated::rt::fs_read8/16/32`、`fs_write8/16/32`、`gs_read8/16/32`、
   `gs_write8/16/32` 空 inline stub（可运行语义后置；helper 内部用 runtime FS/GS base，生成 C++ 无段寄存器/段基址状态）。
   偏移 = base + index*scale + disp（按当前寄存器值）；地址宽度 32；宽度 8/16/32；RMW（add/sub/and/... 的段内存）
   读→算→写（flags 按既有 op 语义）。`lea` 的段前缀按 x86 语义**忽略段**（只算偏移）；`[ebp...]/[esp...]`
   作为 base/index 的段内存仍按既有规则 manual（不新增 ESP/EBP 追踪）。段寄存器 `mov ax, fs` 等非内存形式保持 manual。
2. **识别**：用 `DecodedInsn.seg_override`/`MemOperand.segment`（已有）；不改 decode/IR/validator/ABI 数据。
3. **helper/禁词**：`fs_read/fs_write/gs_read/gs_write` 名称不含 guard 禁词；support.hpp 固定全集 inline 空 stub。
4. **守卫**：FS/GS 读/写各宽度、偏移/基址/索引、RMW、LEA 忽略段、stack-base 段内存 manual、段寄存器 mov manual、
   禁词扫描、空 stub；≥2 变异必须红（如 fs 宽度写错、RMW 只读不写、把 LEA 段基加上）。既有守卫保持绿。
5. **验收**：具名 `age-engine-body-emit`；全量两次到 `.tmp/age-codegen/generated/` 与 `.tmp/age-codegen/.verify/`
   （§19）21 件同哈希；16 part 逐个 syntax-only；报告 `.tmp/age-codegen/s2c-fs-report.md`（前后 segment_override 计数、
   FS/GS 各形态、样例、守卫变异、没做/待裁决）。不改 CMake/ABI/数据；不 commit；manifest/manual/incompatible 列不变。
6. 之后：SSE/MMX（`fp_or_vector` 1,092）→ 栈/帧类（`arg_address_taken` 5,007、`pop_without_push`、`push_cross_block`、
   `frame_slot_unknown`、`esp_relative`）→ 间接调用（按用户裁决）→ string/atomic/shift_variable；ABI followups 另排期。

## 24. S2c 间接调用（用户方向：先统计分布 → 默认按调用点用法推测签名 → 运行时不额外检查 → 混淆则手动定义；2026-12-21）

S2c-FS 已收口（`s2c-fs-review.md` 放行）。用户已给间接调用方向；census（`indirect-calls-census.md`）已出：
4,325 个 `indirect_call` / 1,379 函数；形态 r32 2,695、m_abs32 1,376、m_mem32 233、m_ebp32 21；
pending 0..12（中位 1）；ECX/EDX 同块写 60.4%/65.7%；R-A auto 3,071/manual 1,254，R-A+ auto 2,235/manual 2,090。
用户未在 R-A/R-A+ 间二选一；父级按建议采用 **R-A+ 保守规则 + 以下修正**先开工（要换 R-A 只需放宽规则，不返工结构）。

### 24.1 默认推断（父级裁决）
1. 范围：`call r32`、`call(m_abs32)`、以及目标内存读能由现有内存 read 计划给出值的 `call [mem]`
   （`call(m_ebp32)` 若 read 计划可用也可做，否则 manual）。**间接 jmp 本轮不做**（保持 manual）。
2. **栈参数**：取调用点的 pending push；arg0 = 最后一条 push（栈顶），arg1 = 倒数第二条……；签名顺序按
   generated 函数 ABI：`ecx, edx, (eax, ebx, esi, edi), arg0, arg1, …`。要求每 push 宽度=32、N≤16、pending
   未因 join 丢失；否则 manual。
3. **ECX/EDX 参数**：仅当同基本块内调用前有**显式可见写**（DecodedInsn visible 写；`cdq/mul/div/loop` 等隐式写不算）；
   排除 `call r32` 的目标寄存器（它是函数指针，不是实参）；同块未写→不作参数，但若“函数 ABI 有该入口参数且函数内从未写该寄存器”
   → manual（入口继承歧义）。
4. **call r32 目标寄存器**：若同块内无写（继承）→ manual。
5. **join/不完整 pending**：调用点是分支目标/块首（或多前驱且 pending 不确定）→ manual。
6. **绝对目标槽一致性**：`call(m_abs32)` 按目标内存绝对地址分组；同一槽出现不同推断签名 →
   未 override 的点全部 manual（override 点按人定义）；**含 override 的签名集**参与冲突判断，override 点信任。
7. **save-like pending（R-A+）**：pending push 源是 EBX/ESI/EDI 且该寄存器在函数内此前未被显式写过 → manual。
8. 其它：宽度未知/非 32、N>16、目标内存 read 计划失败、override 无效 → manual（或 driver 报错，见 24.2）。
9. **运行时不额外检查**；推断的签名直接生成 typed 间接调用。无 FFI/trampoline/目标 EA 静态解析（target 值就是运行时值）。

### 24.2 手动定义（override）
- 驱动新增**可选第 6 位置参数** `[indirect-overrides]`（`-` 或省略=无）；TSV：
  `call_ea	ecx	edx	eax	ebx	esi	edi	stack_args	note`（0/1；stack_args=4 字节栈参数个数；`#` 注释）。
  **数据行严格 9 列**：末尾 `note` 可为空但列不能少；表头行仍接受；8 列数据行拒绝（§26 P1 裁决）。
- 语义：override 点用定义签名生成 live typed call；`stack_args` 必须 ≤ 该点 pending 数（多出的 pending 留在
  编译期栈里，不记 spot）；> pending 数或 call_ea 不存在 → driver exit 非 0（fail-closed）。
- override 可覆盖自动/歧义点；签名顺序同上；可含 eax/ebx/esi/edi 参数（人可定义非 ECX/EDX 形参）。
- 输出 `indirect_calls.tsv`：每个间接调用点一行（func_ea, symbol, call_ea, form, target_kind, ecx, edx,
  eax, ebx, esi, edi, stack_args, status(auto_inferred/auto_override/manual_ambiguous/manual_unsupported),
  reason, note）；按 (func_ea, call_ea) 排序。歧义/不支持点同时进 `manual.tsv`（call_skipped 或 placeholder）
  和 `incompatible.tsv`（kind=indirect_call，reason 写清，如 indirect_signature_ambiguous / indirect_target_unsupported）。
- 输出变成 22 件（原 21 + indirect_calls.tsv）；主输出仍 `generated/`，第二跑 `.verify/`（§19）。

### 24.3 代码形态
- `support.hpp` 增加空 template stub（typed handle 表/runtime 语义后置）：
  `template <class Fn, class... Args> std::uint32_t call_indirect(std::uint32_t target, Args... args)`（空体返回 {}；
  Fn=函数类型，含推断/override 的参数表）；生成点：
  `eax = rt::call_indirect<std::uint32_t(std::uint32_t /*ecx*/, ...)>(target, ecx, arg0…);`
  可调用的 `target` 表达式：r32→当前寄存器变量；m_abs32→`rt::rd32(abs_addr)`；一般内存→按现有 read 计划得到的值
  （或地址读）；不查 EA 静态目标。
- 只消费签名中 `stack_args` 个 pending（pop top N），其余 pending 保留；call 后 EAX=返回值；ECX/EDX/flags 按直译
  口径不额外改写（与 direct call 一致）。
- 无额外 runtime 校验；无 x87/SSE/FENV/flag 状态；helper 名/注释不得含 guard 禁词；生成文本过 forbidden_token。

### 24.4 守卫/验收
- 合成用例：r32 + 栈参 + ecx/edx；目标寄存器排除（call edx 不把 edx 当实参）；隐式写不计（cdq/mul）；
  继承 target → manual；join/块首 → manual；m_abs32 同槽不同签名 → manual；override 定义 → live；
  override 缺失/非法 → 报错；save-like → manual；stack arg 顺序/宽度；额外 pending 保留；空 template 0 参/多参可编译。
- 变异 ≥3 必须红：目标寄存器误当实参、忽略同槽冲突、override 不生效、栈参顺序反、missing override 不报错等。
- 具名 `age-engine-body-emit`（不改 decode/IR/validator，ABI 守卫非必需）；全量两次 `generated/` + `.verify/`
  22 件同哈希；16 part syntax-only；报告 `.tmp/age-codegen/s2c-indirect-report.md`（推断/override/manual 计数、
  前后 `indirect_call` spot/status、override 清单、冲突类、样例、守卫变异、没做/待裁决）。
- ⛔ 不改 ABI/数据/CMake/解码器；不 commit。

## 25. 用户对目标解析的边界（2026-12-21 追加）

用户原话：
> 预期不引入复杂分析. 本身依然是, 自动化分析解决绝大部分, 手动分析来补充剩余内容. 以及, 对于像IAT这种存在显著特征的, 设计专用的局限算法进行探测即可, 本来就不需要完全精确完善的算法

已裁决：
1. **不做复杂分析**：不引入 points-to、对象/类布局、vtable 类型/槽解析、完整数据流 SSA 等；保持简单值传播/常量/寄存器复制/
   常量全局槽/函数地址/绝对槽读取这类**有限**传播。自动化目标是覆盖尽可能多（用户预期“绝大部分”），不要求完备/精确。
2. **显著特征用专用有限算法探测**：IAT/`__imp_` 槽、import thunk 等先做专门探测（不必完全精确）；识别出目标的身份/形态即可，
   剩余不可解析/矛盾点交人工。对 vtable-like 的对象内槽（`mov eax,[ecx]; call [eax+disp]`）不引入对象类型/points-to；
   除非存在可机械探测的显著特征，否则保持 manual。
3. **目标优先**：先解决“动态 call 目标是什么”（有限解析/专用探测）；目标唯一落在 5,550 组内函数时，**从目标 ABI 表取签名**；
   再用调用点实参布设做一致性检查，不一致/多候选 ABI 不同/未知 → manual（或 override）。
4. **IAT/import**：目标 ABI 不在 5,550 组表；专用探测识别为 import（DLL/符号/槽）后，按有限策略处理——优先用调用点实参
   分组得到该 import 的边界签名（同 import 多签名冲突→manual），或由人工 import 签名表/override 定义；**不要求导入原型完备**。
5. 当前 S2c 的“按调用点推断签名”实现是过渡/后备；typed helper、override、indirect_calls.tsv、incompatible/manual、守卫复用；
   签名来源改为“目标 ABI”（group 函数）或“import 目标+有限策略”。
6. 先看目标解析可行性普查（`indirect-target-resolution-census.md`）数据，再定 S2c-r2 实现范围；不引入复杂分析。

## 26. S2c 间接调用复审（不放行）与修复轮合同（2026-12-21 追加）

独立复审 `s2c-indirect-review.md`：**不放行**。
- **P0（阻断）**：`pending_join_conflict_` 只标当前块，join 的后继块不继承“pending 已丢失”，后继块里的间接调用仍按截断后的 pending 自动推断。评审实测：把丢失标记传播到后继（遇结构性 `clears_pending` 解除）后，最终 2,433 个 `auto_inferred` 中有 **317** 个应 manual；不解除则 447。
- **P1**：override TSV 解析接受 8 或 9 列，但合同/报告/错误文案写 9 列。
- **P2**：`simulate_pending` 的 override 分支无守卫覆盖；driver 冲突分组/TSV/exit 2 不在 CTest；`emit.h` 的 `indirect_conflict_slots` 未注明必须有序（emitter 用 `binary_search`）；报告对两个入口点归因不准确。

父级裁决：
1. **P0 修**：lost taint 传播到后继块；遇到结构性清栈（`clears_pending` / 会清 pending 的 call / `ret`）解除；lost 点上的间接调用记 `manual_ambiguous`（detail 写清 `pending lost after join` 之类）。补“join 后继块”合成守卫，重生成并更新计数。
2. **P1**：统一为**严格 9 列**（允许末尾空 note；表头行仍接受）；同步 decisions §24.2 / 报告 / OUTPUT.md / 用法与错误文案。
3. **P2 守卫**：补“跨块 override 只消费自己的 `stack_args`、剩余 pending 在后继块仍可见”的守卫；`indirect_conflict_slots` 在 `emit.h` 注明有序并在 `run()` 内防御性排序；driver 的 override TSV 解析与冲突分组若有低成本共享头可拆出，就加守卫覆盖（8 列拒绝、9 列接受、重复/非法拒绝、冲突分组含 manual 候选与 override）。
4. **裁决点 1（冲突签名集）**：**保留当前保守口径**（某绝对槽所有 `call(m_abs32)` 候选签名 + override 定义都参与）。只算 auto+override 的收益（+42 auto）不抵“manual 候选可能才是真签名”的风险。
5. **裁决点 2（入口块首）**：**接受入口不按 join**（入口无前驱、pending 确定）。仅修正报告措辞：0x4F094A 是签名冲突 0x51D0D0、0x506A04 是 target eax inherited；若严格按块首 detail/note 会变（计数不变）；不得再说“产物不变”。
6. 当前 S2c 仍按 §25 作为过渡实现；修复轮通过后再做 S2c-r2 目标优先。

## 27. S2c-r2 目标优先的范围（2026-12-21，基于目标解析普查 + §25）

普查 `indirect-target-resolution-census.md`（4,325 点）：A（唯一组内 EA）**2 点**、B（唯一 import/IAT）**1,789 点/673 函数/171 import**、C/D 0、E（对象/vtable/points-to）**2,427 点**、F **107 点**。IAT 槽 156 个覆盖 1,369 个 `call(m_abs32)`；r32 最终 IAT 420 点（113 同块 `mov [abs]` + 307 跨块/继承）。`.lst` 原型覆盖 B 的 1,788/1,789（1,721 `__stdcall`、67 `wsprintfA` 变参、1 `ExitProcess` 无原型）。仅用 5,550 ABI 的 A 类只有 2 点（1 一致 / 1 不一致且目标 ABI 为 manual 来源）。E 按 PE 初值继续沿指针链 0 个能解析。

父级裁决（S2c-r2 范围）：
1. **不投静态对象/vtable/points-to**；E 保持现有调用点推断（R-A+），F 保持 manual。间接 jmp / SSE / 栈帧类仍不做。
2. **目标解析只做有限传播**：常量/函数 EA、寄存器复制、`[abs]` 全局槽（IAT 或 PE 初始化值）、同一函数内前向数据流 + 前驱合并；**不做**对象布局/表索引/跨函数传播。目标解析的抽象解释把直接 call 视为 kill eax/ecx/edx、保留 ebx/esi/edi（标准 ABI，和普查一致）。
3. **Import 身份 + import 签名契约是 S2c-r2 的主体**（最大收益）：IAT/import 身份由 PE import 表（`PeImage::imports` 的 slot_ea/dll/key）+ 专用 IAT 探测确定。签名来源 = 语料 `.lst` 的 IAT 槽原型注释（随语料，不手写），由可复现脚本/输入提供、记录覆盖清单；先只接受 **`__stdcall` 且无变参**（1,721 点）；`wsprintfA` 变参、`ExitProcess` 无原型、非 `__stdcall`、解析失败 → manual/override。**不要求导入原型完备**（§25.4）。
4. **目标 ABI 优先**：目标解析为组内函数且 ABI generated → 用 5,550 ABI；解析为 import 且有契约 → 用 import 契约；解析到但 ABI 不可用（非 generated / 变参 / 无原型 / 宽栈参 / 稀疏栈偏移）→ manual。**调用点实参只做一致性检查**：栈参个数 = 可靠 pending 数；目标要求的寄存器形参必须可用（同块显式写，或当前函数 ABI 含该入口参数时的继承规则）；目标不取的寄存器多余写**忽略**（不当作形参，不算冲突，这正是 target 优先要纠正的过推断）。不一致 → manual（或 override）。
5. **已知目标 ABI 时不再因块首/save-like 单独阻塞**：块首（非入口）在 pending 确定时可用；save-like 在“已知栈参数个数且 pending 数与之一致”时按调用约定就是栈参。`pending lost`（P0 修复）仍阻塞；pending 不可靠（join lost）→ manual。
6. **不改变现有调用点推断的寄存器口径**：普查指出的“call 前写 ECX/EDX 仍计入”与直译模型（生成代码中 call 不改写调用者的 ecx/edx，§24.3）一致，**不引入** call-boundary 重扫；只有目标解析本身使用 kill。此差异写入报告/设计。
7. **后备**：目标未解析（E/F）→ 沿用现有 R-A+ 调用点推断（含 P0 修复后的 lost 传播）；override 仍可覆盖任意点且优先；outputs（`indirect_calls.tsv`、manual/incompatible、support helper、incompatible 记录）复用；新增 import 身份/目标解析信息写入 `note` 或新增列由设计定（尽量不破坏 15 列合同）。
8. 交付：设计（`s2c-r2-design.md`）→ 独立复审 → 实现 → 守卫/变异 → 重生成 22 件 + 二跑哈希 + 报告 `s2c-r2-report.md`（前后计数、目标类别、import 覆盖、样例、没做/待裁决）。不 commit；不改 ABI/数据/解码器（新增 import 契约输入/脚本除外，需在交付里点名并说明来源）。

## 28. S2c-r2 设计的父级裁决（2026-12-21）

设计 `s2c-r2-design.md` 已读。父级裁决（实现/复审按此，设计文本冲突处以本节为准）：
1. **F 的处理：按 §27.7 的 A**。目标解析的 `Unresolved` / `NotAttempted` 全部沿用现有 R-A+ 调用点推断（F 现有 29 个 auto 保留）；**不**新增 F 子类检测器（复刻普查根因分类 = 复杂分析）。§27.1 的“F 保持 manual”作废：F 只是“不因目标解析取得目标 ABI”，其 manual/auto 仍由既有后备规则决定。
2. **call kill**：目标解析内**所有** `Op::Call`（direct 与 indirect）都 kill eax/ecx/edx、保留 ebx/esi/edi（标准 ABI）。只在目标解析内部使用，不改生成代码/调用点证据口径（§27.6）。
3. **组内目标 ABI 门** = 现有 direct-call 可靠性口径（`call_gate_reliable` + 连续栈偏移 + 宽≤32 + ≤16 + `generated`）；不额外要求 `abi_source=auto`。`___DestructExceptionObject` 因此是“目标 ABI 不可用”（与 direct call 同因），不是 extra edx 冲突。
4. **状态/输出**：保持 4 个 `IndirectStatus` 与 `indirect_calls.tsv` 15 列；目标来源/身份/ABI/extra 用 note 结构化前缀；新 reason 只追加。`target_kind` 仍是指令形态。
5. **import 契约**：来源 = 语料 `.lst` 的 IAT 槽原型注释；冻结 TSV + 生成脚本（`.tmp/age-abi-all/import-contracts.tsv`、`build_import_contracts.py`）；严格 10 列 + `# pe_sha256` / `# lst_sha256` + PE 身份逐槽核对，`status=ok` 只接受 `__stdcall`、无变参、宽≤32、参数≤16；覆盖口径以设计的更正为准（310 PE import slots，`.lst` 有原型 287，16 个非 import 注释忽略；B 用 171 槽/1,789 点，ok 168 槽/1,719 点；`wsprintfA`/`ExitProcess`/`SetFilePointerEx` 走 manual/override）。驱动新增第 8 个位置参数 `[import-contracts.tsv|-]`；省略/`-` = S2c 兼容；`regenerate.sh` 默认传冻结 TSV。
6. **目标解析收敛**：必须用有限格上的 worklist 单调固定点，**不得**用任意 64/256 硬上限静默放弃；防御性上界按格高×块数推导，超限则把全部目标状态置为 Unknown（→ unresolved/后备）并计数/报告；补 >64 块长链/长循环守卫。此条覆盖设计 §2.3 的“建议上限 64/256”。
7. **多候选**：`Multi` 直接 `manual_ambiguous` / `indirect_target_ambiguous`（note `target=multi`），**不**走 R-A+ 后备；不保留候选集、不折叠同身份。
8. 其余设计接受：目标表达式/`call_indirect<Fn>`/support/5,550 组 ABI 不变；同槽冲突只对后备保留（resolved 跳过）；`abs_slots` 用 PE 初值并对本函数绝对写失效；契约 TSV 错误 exit 2；发射期 snapshot 降级必须回写 plan 保持 record/manual/incompatible 一致；override 优先且不检查目标一致性。
9. 设计需经独立复审（非设计者）后才进入实现；实现后再独立复审。

## 29. S2c-r2 设计复审后的父级裁决（2026-12-21）

设计复审 `s2c-r2-design-review.md` 结论**需修改**（P0-1 worklist 硬上限、P0-2 `__noreturn`/import 覆盖事实、P1-1..P1-9）。父级裁决（设计 rev2 + 实现按此；与 §28 同向）：
1. **`__noreturn` 等非调用约定属性忽略**：调用约定只认 `__stdcall`/`__cdecl`/`__fastcall`/`__thiscall`/`__vectorcall`；其它 `__*` 视为属性（如 `__noreturn`），不参与约定判定；无已知约定 → `non_stdcall`；多个不同已知约定 → `parse_error`。据此覆盖口径更正（覆盖设计 §3.5/§28.5）：PE import 310；`.lst` FP 形原型注释 **290**（不是 287）、`no_prototype` **20**；B 用 **171 槽/1,789 点全部有注释**；`ok` **169 槽/1,720 点**（`ExitProcess` 1 点转为 auto，签名无 ecx）；B auto 1,488；全量 auto ≈ 3,652、manual ≈ 673；`indirect_target_abi_unavailable` ≈ 70；`incompatible` ≈ 8,401（均为设计期预估，最终以重生成读数为准）。`wsprintfA`(67)/`SetFilePointerEx`(2) 仍不可用。
2. **`()` = 0 个固定参数**；畸形空段（如 `(int,,)`、尾逗号）→ `parse_error`；`(void)` = 0。selftest 含 `()`、`(void)`、`(int,)`、`(int,,)`。
3. **目标寄存器形参可用性**改为“最近写者”谓词（不再只用 `visible_reg_written_in_block/before`）：
   - “可用写”= 同块、`visible` 写、非 `manual_pre`、非 `structural`（`structural_noop` 自移动不写）。
   - 对 `ecx/edx/ebx/esi/edi`：最近写者 = 可见/隐藏（`gpr_write_mask`）/structural 非 noop/manual 写；**call 不算写者**（直译模型，§27.6）。
   - 对 `eax`：**任何先前的 direct/indirect call 都算写者**（生成代码 `eax = ...`），并加隐藏写 fail。
   - 若最近写者是同块可用写 → 可用；若**从无写者**且当前函数 ABI 含该入口参数 → 入口继承（eax 还须无先前 call）；否则不可用（更早块的写不作为证据）。补 manual 写不可用、`eax` 被 call 覆盖、`cdq/mul/div` 隐藏写阻断继承的守卫。
4. **不可达块/不收敛映射**：目标索引启用时，不可达块的可解析形态 → `Unresolved`（走 R-A+ 后备）；只有 `call(m_mem32)`/`call(m_ebp32)`/目标索引禁用才是 `NotAttempted`。worklist 防御上界超限 → 所有可解析形态置 `Unresolved` 并计数/报告；`NotAttempted` 保持。守卫覆盖“不可达 + worklist 失败含 m_mem32/m_ebp32”。
5. **发射期 snapshot 降级一致性**：auto 计划（目标优先或后备）都消费全部 pending，所以发射期 snapshot 失败 → 把 plan 回写为 manual（reason/detail 记 `pending snapshot not materialized`），同步 record/manual/incompatible；pending 记账不变（都清空）。**override 计划**可能保留多余 pending：其选中的 push 不能物化 → 记 `override_errors`，驱动 exit 2（fail-closed），不静默降级。补“两个间接调用、第一个降级、第二个仍被检查”的守卫。
6. **契约 TSV 校验**：`slot_ea` 严格升序且唯一；必须有 `# age-import-contracts v1`、`# pe_sha256`、`# lst_sha256`；严格 10 列；`status=ok` 时 `proto_conv=__stdcall`、`varargs=0`、`stack_slots` 0..16、`proto_nargs==stack_slots`；非 ok 行占位规则写死；name import 的原型声明名 = listing label = PE name，ordinal 声明名 = listing label（身份仍按 ordinal）；缺行 → `NotProvided`；违规 exit 2。`label_mismatch` 优先级最高（身份类）。
7. **`abs_slots` 只取非可执行 raw-backed section**（排除 `.text`/`poly` 等可执行段；可执行段里的槽 → Unresolved）；校验 raw 边界与 4 字节对齐；IAT 排除；整函数绝对写失效（含调用之后、部分宽度重叠）。补“代码区 dword 恰好像函数 EA → Unresolved”守卫。
8. **`structural_noop` 自移动不做 kill**；补守卫。
9. **note 前缀写死**：字段顺序 `src; target; abi[; extra_ignored]` + ` | ` 旧 detail；`extra_ignored` 顺序 `ecx,edx,eax,ebx,esi,edi`；args mismatch 时 `abi=` 写目标 ABI 来源（`import_contract`/`group_abi`）；form/read-plan 失败的 `target=` 取值写清；dll/name 含 `;`/`|` 的转义/拒绝规则写死；target 已知分支只用新 reason，旧 ambiguous 文本只出现在后备。
10. **stdout 新计数只在 target index 启用时输出**（S2c 对照不改变可见输出）；`regenerate.sh` 定义双模式（override 参数 + contract 参数/`-`）且 S2c 对照必须写独立输出目录，不覆盖 `generated/`。
11. **`EmitInput.index == nullptr`** 且 target index 非空时必须 fail-closed（不解引用、不崩）；补守卫。
12. **原型宽度归一化**：多 token 类型（`const LARGE_INTEGER`、`unsigned __int64`、`long long`、`long double` 等）按 token 序列归一化；已知宽/聚合 token 任意出现即拒；未知 typedef 按 4 字节并作为已知局限写报告；返回类型本轮不建模（报告写明）。
13. **脚本**从 PE optional header 解析 import directory（禁止硬编码 RVA），与 `PeImage` 语义一致；`--selftest` 覆盖 `OriginalFirstThunk==0`、ordinal、重复 DLL。
14. 其他 P2 文本项：A 表 `stack_offsets=[0]` 是 1 槽；307 个 name import 标签全等（3 个 ordinal 不比较）；IAT PE 初值是 hint/name RVA 不是 thunk 入口（thunk 来自 `EmitIndex.imports`）；`EmitImportThunk` 329 个组入口；TSV 非 ok 行占位；`--stats` 计数。
15. 设计 rev2 必须把 §28 已裁事项（F=A、两种 call kill、组 ABI 门不要求 auto、4 status、Multi、冲突只对后备、override 优先）的“待父级确认”文本删除/改为已裁定；P1-8 的守卫/变异缺项（间接 call kill、写后/部分宽度、manual 写、不可达、TSV 排序/跨字段/名称、snapshot 级联、worklist 防御上限、ordinal）补齐，M2/M5 拆分。
16. 设计 rev2 后由原设计复审者快速复核 P0/P1 是否关闭；再进实现。

## 30. 设计 rev2 复核放行与 S2c-r2 实现合同（2026-12-21）

`review-s2c-r2-design` 复核 rev2：P0/P1 全关闭、无新 P0/P1、**放行**（报告 `s2c-r2-design-review2.md`）。剩余 P2 文本项父级裁决：
1. `label_mismatch` 优先级按设计 §3.4 总序：`no_prototype > parse_error > label_mismatch > varargs > non_stdcall > wide_or_aggregate > too_many_args > ok`。`label_mismatch` 是契约状态（不可用），不是驱动 exit 2；驱动 exit 2 只针对 TSV 结构/排序/版本/双 sha/跨字段不变量/与 PE 的 slot/dll/import_key 身份不符。`status=ok` 的声明名一致性由脚本保证（name import：声明名=listing label=PE name；ordinal：声明名=listing label，身份按 ordinal）。
2. §9 的 M12/M14 用脚本/对照命令验证（非 CTest），报告写清；其余变异用守卫/CTest。
3. `argc` 上限 7→8（新参数 `argv[7]`）。
4. `regenerate.sh` 必须显式拒绝 `contracts=-` 且 `outdir` 为 `generated` 的组合（S2c 对照必须独立 outdir）。
5. note 字段中的 `;`/`|`/`%` 用 `%` 转义；`!` 可选不转义。

实现合同（一个实现 subagent，按设计 rev2 + §28/§29/§30）：
- 新增 `.tmp/age-abi-all/build_import_contracts.py` 与 `import-contracts.tsv`（--selftest/--check/--stats；310 槽；290 FP 形注释/20 no_prototype；ok 288/varargs 1/wide 1；B 171 槽/1,789 点全有注释；ok 169/1,720）。
- `emit.h`/`emit.cpp`：`EmitTargetIndex` 等类型、`EmitInput.target_index`、`EmitResult.target_worklist_failed`、`IndirectCallRecord` 审计字段、`EmitOptions.target_worklist_update_limit`、新 reason；不改 5,550 组 ABI / `call_indirect` / support / 15 列 / 4 status。
- `lower.cpp`：有限格 target 分析（worklist、18×块数防御上界、超限→Unresolved+计数）、IAT/PE 初值/组函数解析、目标 ABI 优先（组门/import 契约）、一致性（栈数相等、pending lost、push 宽、最近写者寄存器可用性、extra ignored）、Multi manual、F=A 后备、override 优先、冲突只对后备、note 前缀、snapshot 降级一致、`target_index=nullptr` 逐字节兼容。
- `tests/body_emit_driver_support.h` + `tests/body_emit_gen.cpp`：严格契约 TSV 解析/校验、PE 身份核对、abs_slots（非可执行 raw 段）/code_ranges、第 8 参数、新 stdout 计数（仅启用时）、冲突分组跳过 resolved。
- `tests/body_emit_guard.cpp`：§8 rev2 的 emitter + driver-support 用例、§9 变异（M1–M14，含拆分）。
- `regenerate.sh`（双模式/独立 outdir）、`OUTPUT.md`；重生成 22 件、二跑、16 part syntax、禁词；S2c 对照跑（contracts=`-`、独立 outdir）必须与 `s2c-fix2-final-hashes.txt` 22 件逐字节一致。
- 报告 `s2c-r2-report.md`（前后 status/reason、目标类别 × 来源、import 覆盖、B 失败明细、E/F 后备、同槽冲突、incompatible/manual 变化、样例、守卫/变异、哈希/语法/CTest、与普查对账、未做/局限）。
- 不 commit；不改 ABI/解码器/validator/CMake（设计不需要）；只跑具名 CTest；变异往返核 sha256。
