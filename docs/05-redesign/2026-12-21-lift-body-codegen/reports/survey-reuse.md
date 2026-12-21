# survey-reuse — body C++ emitter 可复用资产盘点

日期 2026-12-21；只读调查；未改源码、未构建/跑测。范围 = `apps/age-engine/**` + `docs/05-redesign/**` + 冻结 `.tmp` 输入。

## 0. 结论
- 解码 / extent / CFG / 指令事实 / 函数表 / manual override 可直接复用；**函数体语义层完全缺失**（无值-表达式模型、无 flag 生产/消费融合、无 typed 调用解析、无内存 helper、无 emitter/writer）。
- **不要用 `AbiFacts` 作 emitter 输入**：它是 ABI DTO，明确丢弃 body facts（`src/codegen/analysis_projection.h:28-30`）。应直接消费 `FunctionAnalysis`（`validator.h:355-366`）的 `cfg` + `insns` + `facts`。
- 现有 skeleton driver 只产 signature + 空体；其 extent→hull→scan→manual→三件套流程可复用，typed 签名渲染与 FunctionTable 接线不存在。

## 1. 最短调用链（PE 字节 → 可发射）
1. import 入口：`classify_import_thunk(image, entry)` → `ThunkClassification{kind, ImportThunkFact{dll_name, key, iat_slot_ea}}`（`src/analysis/thunk_classification.h:58`）；driver 在 `tests/body_skeleton_gen.cpp:1201` 先分类。
2. 边界：`recover_function_extent(image, module, entry, {other_function_entries, non_normal_windows}, &FunctionExtent{normal_ranges, tail_targets, gaps, complete}, &error)`（`src/codegen/function_extent.h:147-161`）。非 proc 组直接用 `group-ranges.tsv` 的 RANGE/INSN 构造 ranges（`tests/body_skeleton_gen.cpp:1220-1245`）。
3. hull：`build_hull(image, entry, ranges, &bytes, &error)`（`tests/body_skeleton_gen.cpp:90`；同文件 `:151/:185` 有 PE 字节窗口真源）。
4. 统一分析：`analyze_function(span<const u8>, function_ea, FunctionAnalysisOptions{normal_ranges, non_normal_ranges}, &FunctionAnalysis{cfg, insns, facts, normal_ranges, excluded_ranges}, &Diagnostic)`（`src/codegen/validator.h:410-424`；选项 `:385-388`）。
   - `insns` 是 `vector<ValidatedInsn>`（`DecodedInsn` + `InsnEffects`，`:179-181`）；`facts` 含 definedness/liveness/flags/call_sites/frame/LEA/segment/EH 等 body 事实（`:292-353`）。
5. ABI（可选，仅调用边界）：`abi_facts_from_analysis(analysis)` → `AbiFacts`（`analysis_projection.h:31`），再 `infer_generic_abi_from_facts(facts, ea, EcxRolePolicy::AutoFromFacts, EcxRole::NotAParameter, &GuestAbi, &Diagnostic)`（`src/abi/abi_inference.h:285-288`）。`function_skeleton_gen.cpp:568-656` 是这条链。
6. 当前全量 5,550 路径（简化，不含统一分析）：extent/group ranges → `build_hull` → `scan_body_function(BodyInput{entry_ea,hull_base_ea,hull,ranges}, &BodyFunctionScan{BodyAbiFacts,direct_calls}, &error)`（`body_abi.h:127`）→ `complete_unused_registers` → `resolve_body_abi` → `render_body_skeleton_definition`（`body_abi.cpp:1579`）。driver 循环 `tests/body_skeleton_gen.cpp:1123-1467`，输出 `skeleton.cpp/manifest.tsv/unsupported.txt`。
- emitter 建议链：**extent（或 group sidecar ranges）→ hull → analyze_function → 直接读 analysis.cfg/insns/facts + FunctionEntry/GuestAbi + manual override**，dedupe 掉 body_abi 的重复分析。

## 2. `DecodedInsn` 已给 / 缺什么
已有、可直接用（`src/codegen/ir.h`）：
- 身份/字节：`ea/length/raw`、`op`（归一化枚举 `:178-267`）、`mnemonic`（仅诊断）。
- 操作数：`Operand{kind, visibility, reg, width_bits, imm, imm_width_bits, imm_signed, imm_relative, mem{base,index,scale,disp,segment,address_width_bits}, pointer, read, write}`（`:145-176`）、`operand_count`、`operand_width_bits/address_width_bits/stack_width_bits`。
- 控制流：`cond`、`branch`（None/Direct/IndirectReg/IndirectMem）、`branch_target`、`flow`（`FlowClass`，`:277-284`、`:313-319`）。
- 寄存器事实：`gpr_read_mask/gpr_write_mask`（含隐藏操作数）+ `visible_gpr_*`（`:326-332`）；`fp_or_vector`（`:336`）。
- 前缀/编码：`rep/lock/seg_override/operand_size_override/address_size_override/has_other_prefix/encoding`（`:304-311`）。

必须靠 `Op` 分类 / `InsnEffects` / validator 或新增 helper 才有：
- **flags**：`read/written/undefined`（`insn_effects.h:76`），`DecodedInsn` 没有。
- **寄存器效果粒度**：每个寄存器的 `width_bits`/`byte_offset`/read/write（`ValidatedRegEffect`，`insn_effects.h:27-33`）；`DecodedInsn` mask 只到 32-bit GPR，无法表达 AL/AH 字节写。
- **内存语义**：`ValidatedMemAccess{kind(StackArg/StackLocal/General/FrameIndexed/FrameOther/Absolute), width, base/index/scale/disp, read/write(RMW 二者), segment, is_lea_address, is_call_target}`（`insn_effects.h:35-68`）；`DecodedInsn` 只有原始操作数和 Zydis 的 read/write。
- **调用/栈形状**：`is_call/call_kind/call_target_ea/call_target_reg/call_target_mem`、`is_push/push_*`、`is_pop/pop_reg_index`（`insn_effects.h:80-95`）。
- **结构/角色**：`InsnRole`、`StructuralKind`（`ir.h:345-374`）、`is_lea/is_fs0/is_mov_ebp_esp/is_sub_esp_imm/is_hotpatch_nop/...`（`insn_effects.h:97-124`），由 validator/structure pass 赋。
- **零化/自移动惯用法**：`DecodedInsn` 的 operand.read 来自 Zydis actions（`ir.h:169-175`），`xor r,r` 仍带 read；需 `emit_util.h` 的 `is_zeroing_idiom`（约 `:66-88`）或 `body_abi.cpp:327-407` 的 read-clear 逻辑。validator 未把它暴露成事实字段。
- **未分类/拒绝**：`Op::Unclassified` 只是拒绝标记（`ir.h:180-181`）；局部形式（shld/div/大多数 x87/SSE 等）根本进不了 union 表。

## 3. validator / abi_facts / 统一分析
- 对外：`ValidatedInsn`（`validator.h:179`）、`InsnEffects`（`insn_effects.h:73-125`）、`FunctionFacts`（`validator.h:292-353`）、`FunctionAnalysis`（`:355-366`）、`AbiFacts` + `abi_facts_from_analysis`（`analysis_projection.h`）、`validate_instruction/validate_whole_function/validate_abi_shape`。
- 性质：它是**机器事实/分析**（dataflow、definedness、liveness、call_sites、frame/LEA/segment/EH），**不是 ABI 推断**；ABI 推断在 `abi_inference.*`。注释明确 `InsnEffects` 是给 analyzer/dataflow/structure 的事实记录，**不是输出 IR**（`insn_effects.h:5-7`）。
- 能直接用：`analysis.cfg`（块/边）、`analysis.insns[i].insn`（op/操作数）、`analysis.insns[i].flags/regs/mem`、`facts.insn_liveness/insn_definedness`。
- 坑/缺口：
  - 它是**封闭接受表**：不接受的形式会以 `gen.op_unclassified/gen.form_unsupported` 失败（`validator.h:373-379`）；不要把它当 emitter 唯一的 opcode gate，否则等于限制新 emitter 的指令面。
  - **opaque call 模型**把每处 call 固定视为返回 EAX、clobber ECX/EDX（`validator.h:197-217`）；emitter **不能**把它当 ABI 返回证据，必须按目标 `FunctionEntry` 另行 typed 化。
  - `AbiFacts` 只留 interface 子集，明确不投影 `return_defs/frame_accesses/lea_facts/segment_accesses/prologue_setup_writes/insn_liveness/entry_flags_live_in`（`analysis_projection.h:28-30`）；`abi_facts.h:7-20` 还列明 tail_targets/address_taken/function_pointer_uses 等缺失。
  - flags 相关分析只覆盖被跟踪的 CF/ZF/SF/OF（`validator.h:261-262`、`:283-289`）；PF/AF/DF 没有跨指令事实。无 flag 生产表达式/跨块融合。
  - 无值模型、无 per-instruction lowering 计划、无 typed call 解析、无内存 helper。

## 4. FunctionTable / abi_model 的调用边界信息
- `FunctionEntry{id, ea, module, rva, guest_fn32(=ea), kind, exported, is_root, callable, ranges, abi, abi_id, this_unused}`（`abi_model.h:232-251`）；`FnKind` 含 GuestFunction/ImportThunk/...（`:178-192`）但目前只构造 GuestFunction。
- `GuestAbi{arg_area_mode, this_loc, this_unused, params, ret, cleanup, writes}`（`:163-173`）。`GuestParam{index, cls(I32/I64/F32/F64/V128/ByvalAggregate/VarargBlock/VaListPtr/SretPtr/Unknown), size, Location{kind, reg, reg_hi, reg_width, stack_off, size}, is_this}`（`:129-136`）；`ReturnDesc{kind, value_cls, regs, width_bits}`（`:140-145`）；`Cleanup{owner, ret_imm_bytes, unique_ret, normal_ret_count}`（`:151-156`）。
- 查询：`find_by_ea/find_by_fn32`、`lookup_fn32`（Found/Miss/MidEntry/UnknownAbi/NotGenerated；`function_table.h:247-260`、`:413-414`、`:493`）、`entries()`（`:419`）；写路径：`insert/register_module_functions/attach_*_abi`（`:404-473`）。AbiId 由 shape key 分配、表是唯一分配者（`:47-56`、`:61-75`）。
- 现在能给的边界信息：EA/guest_fn32 → FunctionEntry（含 GuestAbi、ranges、callable）；但没有"调用点→目标"的表。
- 缺（typed 直接/间接调用）：
  - **没有接线**：三个 driver 都不建 FunctionTable（grep 无使用）；body 路径只按 `entry_set` EA 收集 direct call（`tests/body_skeleton_gen.cpp:1315-1326`）。
  - `CallSiteFact` 有 target EA/reg/mem、push-cluster 候选 args、cleanup/fallthrough/return_consumed（`abi_facts.h:260-299`），但**没有解析出的 FnId/目标 ABI**，需新解析 pass。
  - **无 host C++ 签名渲染**：`render_body_skeleton_definition` 只给固定 `std::uint32_t`（wide stack 才 `uint64_t`）（`body_abi.cpp:1709-1725`）；`AbiClass` 到 C++ 类型无映射。
  - **无 typed 间接调用机制**：`guest_fn32` 只是 32-bit guest 值；没有按签名分桶的函数指针/句柄表，也没有 vtable 槽→签名映射。契约允许 typed 函数指针/vtable 或 opaque handle 表，树内均无。
  - import thunk 身份只在 `ThunkClassification`（dll/key），不在 FunctionTable；指向 import thunk 的调用没有可用的 typed 签名（shim 空 stub 的策略待定）。

## 5. CFG / extent 与控制流降低
- `Cfg{insns, blocks, entry_block}`、`CfgInsn{DecodedInsn, InsnFacts, optional<InsnEffects>}`、`CfgBlock{begin,end,insn_indices,successors}`（`cfg.h:29-51`）。`build_cfg` 做目标验证/leader/块/边/可达性，只调闭世界 classifier（`:92-112`）。已支持多 return。
- 细节：函数外 direct tail jmp → 终止块、无后继（`cfg.cpp:238-246`、`:361-374`）；jcc 必须目标在函数内且 fallthrough 连续（`cfg.cpp:389-415`）；间接 jmp 的尾返在 extent 注释里是 terminal（`function_extent.h:53-55`）。
- extent：`normal_ranges` 半开、`complete iff gaps.empty()`、`tail_targets`、`gaps` 分类（`function_extent.h:116-161`）。
- 直接降低为 C++ 标签/分支，最小新增：
  1. 每个 `CfgBlock.begin` 一个确定性标签（建议 `L_<ea>`，加函数前缀）；块内顺序按 `insn_indices`。
  2. 块尾 fallthrough：末条指令的 `ea+length`（`DecodedInsn` 有），或 cfg 顺序；jcc 的 target 已在 `branch_target`，`if (cond) goto L_target;` 后顺序落下一块/显式 `goto`。
  3. 尾跳：`Cfg` 不给 successor，但末条 `DecodedInsn.branch_target` 与 `extent.tail_targets` 有证据；按"跨函数尾调用/尾返回"处理（typed），不静默。
  4. 间接跳转：`jmp reg` 是 terminal；`jmp [mem]`/Unsupported CF 是 extent gap（complete=false）→ 不静默降低（manual/unsupported）。**没有跳转表恢复**，不做。
  5. 不需要重建高层 CFG；但需要"跨块需要存活的 flags 用局部 bool 物化"的政策（见 §7）。

## 6. body_abi 的可用性与坑
可复用：
- manual override TSV 格式与解析（`body_abi.h:164-203`；实现 `body_abi.cpp:1069`）：GROUP 的 ecx/edx/REGS/stack_offsets/cleanup/ret_imm/return_unconfirmed/unknown；MEMBER/DENY；`find_manual_signature`。
- `resolve_body_abi`（`body_abi.h:207-242`）产出 `ecx/edx/eax/ebx/esi/edi`、`stack_params`（含 width/read/write/address_taken）、`cleanup/ret_imm/ret_imm_unique/no_ret/return_unconfirmed/width_unconfirmed/type_unconfirmed/inherited` 等 —— 作为**签名/参数/cleanup 输入**可用。
- `complete_unused_registers`（`:155-162`）、`choose_tail_target`/`inherit_tail_abi`（`:244-259`）、`BodyStackArg`（`:40-48`）。
- 参数命名约定 `ecx_arg/edx_arg/eax_arg/.../argN`、`ebp_disp=8+off`（`body_abi.cpp:1700-1725`）。
坑（为骨架定制的简化假设）：
- **不是统一分析**：自己解码/自己的惯用法扫描与局部 CFG/活跃性（`body_abi.cpp:145-453`、`:692-1000`）；call 只记 direct（`:994-1011`），clobber 固定 EAX/ECX/EDX（`:783-785`）；不记 flags、不记 per-byte 寄存器、不记局部/ESP 访问。
- `other_reg_param`（EBX/ESI/EDI live-in）直接判 unsupported（`body_abi.cpp:1491-1492`）；只接受 EBP 栈参数布局（`[ebp+8]` 起）。
- stack 参数宽度是"观察到的最大操作数宽度"，默认 32；仅 u32/u64 类型（`body_abi.cpp:1709-1725`）；FP/wide 只是 `fp_stack_arg/wide_stack_arg` 标记 → `type_unconfirmed`（`:1525`）；**返回类型从不推断**（`:1523`）。
- `BodyAbiResolution` 的 manual 覆盖一切、即使和实际指令结构矛盾（`body_abi.cpp:1387-1440`）；emitter 需校验或报告冲突。
- `scan_body_function` 只产 `BodyCallSiteFact`（caller/site/target + 同块/上游写 ECX/EDX 证据），**没有 push 参数值**（`body_abi.h:97-105`）。emitter 要做 args，必须用统一分析的 `CallSiteFact.args` 或自建 push-cluster 归因。

## 7. 最小 emitter 数据模型与模块边界（建议）
**可复用**：`decode.[h,cpp]`、`function_extent`、`cfg`、`analyze_function` 的 `FunctionAnalysis/InsnEffects/FunctionFacts`、`thunk_classification`、`abi_model`/`FunctionTable`（作签名存储）、`body_abi` 的 manual override + 栈参数/cleanup/tail 继承/命名约定。

**必须新增**（建议 `apps/age-engine/src/codegen/emit/`，不改现有头；输出 writer 独立）：
- `emit.h` - `EmitInput{ea, symbol, const FunctionAnalysis*, const abi::FunctionEntry* entry, const BodyAbiResolution*, tail_targets, span<const abi::FunctionEntry> all_entries}`（供直接调用解析）；`EmitOptions`；`EmitResult{status, definition, manual_spots, reason}`；`emit_function(const EmitInput&, const EmitOptions&)`。
- `FunctionEmitter`（内部、生成期）：`RegValue` = Gpr→C++ 表达式（含 8/16 位视图）；`FlagState`（每 bit 一个惰性 C++ 表达式 + defined/undefined 标记）；`BlockLabels`（来自 `cfg.blocks`，不重建）；`ValueNames`（每个 C++ 值一个无寄存器语义词，生成期分配，输出只留局部变量）。
- `emit_flags`（新增）：按 op 产生 cf/of/zf/sf/pf/af 公式；不生成 EFLAGS 变量；未定义位被消费 ⇒ 诊断/拒绝。
- `emit_operand`（新增）：操作数 → C++ 读/写表达式（宽度/字节偏移）；内存走 arena helper。
- `emit_memory.h`（新增，仅声明/stub）：`rd8/16/32`、`wr8/16/32`、trap/site；不 deref host 指针；不含 guest 状态。
- `emit_call`（新增）：direct target EA → `FunctionEntry` → typed C++ 调用；args 来自 `CallSiteFact.args`/manual；间接调用走 typed function-pointer/handle 表（新表，暂缺）；import thunk 无 typed 签名 ⇒ 单列不兼容项。
- `host_signature`（新增）：`GuestAbi` → C++ 参数/返回类型拼写（先 I32/void；I64/F32/F64/V128/Byreg/Sret 明确 unsupported/manual）。
- `emit_manifest`（新增）：status/manual spot（EA/种类/原因）/unsupported 行列；驱动沿用 `body_skeleton_gen` 的输入输出约定。
- 需要一处 **call-target index**：从 groups.tsv + ABI 解析结果构造 `EA→FunctionEntry`（或 FunctionTable 接线）；当前不存在。
- **不要重建/恢复**：guest 寄存器文件（`r_eax`/`X86`）、EFLAGS 变量（`f_cf/f_zf/...`）、FENV/x87/SSE 控制/状态、**Action IR / 旧 `GInsn/GBlock/GFunction` / 已删除的 codegen/emitter 头**（`src/codegen/result.h:1-4` 记录已删）、StateThunk/GuestStateSnapshot、FramePlan、trampoline/派发/恢复 EA、native override、高层 CFG/SSA/反编译器、类型/对象/类布局恢复、points-to/通用 ESP tracking、按 EA 特判。
- 约束提醒：生成期可以用"寄存器→当前 C++ 表达式"的映射，但该映射不得落入产物；产物只允许普通局部变量/表达式。是否允许局部变量仍以 guest 寄存器名命名（旧设计 `v_eax` 风格），需父级明确（见 §8）。

## 8. 没查清的事（待父级裁决 / 后续补查）
1. **命名口径**：生成 C++ 是否允许 `eax/edx` 命名的普通局部（不是状态文件）？还是要匿名值名（`v0`）？契约同时禁"guest 寄存器文件"和旧设计里允许 SSA 局部，字面边界需裁决。
2. **flags 策略**：跨块/跨 call 的 flags 存活怎么物化（局部 bool 组 vs 只允许同块 cmp→jcc）；PF/AF/DF 目前没有 liveness 事实，是否必须支持或一律 manual？
3. **manual spot 的 C++ 表达**：空 stub、函数体手工替换、还是只有 manifest 记录？（本轮只说"显式 manual 标记 + manifest"，未定生成物形态。）
4. **typed 间接调用**：函数指针/vtable 槽的签名表与句柄形态未设计；`guest_fn32` 是否直接作 typed handle？跨签名转型怎么处理？
5. **import thunk / shim 调用**：shim 一律空 stub，但 typed 调用需要一个签名；是否由父级/后续 shim 契约提供，还是本轮全列为不兼容？
6. **函数组语义**：5,550 组含 collapsed(1,676)/label(61)；成员 EA 是否只出一份 owner 定义、label 是否只是标签而非函数、符号命名用 `guest_fn_<ea>` 还是组名 — 现有 skeleton 只用 `guest_fn_<ea>`，body 生成目标集需父级确认。
7. **extent 不完整（gaps）的函数**：是否仍要求发射（带 manual 标），还是要求 complete？driver 现在不因 incomplete 阻止。
8. **分析器拒绝但 emitter 本可降低的形式**（如 movzx 已在 `Op` 但 union 表未接受、shld/div、SSE/x87）：是等父级扩表，还是 emitter 自带规范；本调查未读 validator 全表逐条确认接受面。
9. **值表示**：8/16 位寄存器读写、部分写合并、imm 的符号扩展（`DecodedInsn` 已有 imm_signed/width）怎样落成 C++ 无 UB 表达式（u32 回绕/无符号转换）需实现期定。
10. **未读**：`tests/function_skeleton_gen.cpp` 全量（仅查调用链）、`validator.cpp` 全部接受表、`tests/body_abi_guard.cpp`、`body_abi.cpp` 的 `detect_frame` 细节、设计文档中 05/06/07 相关接口（本报告只按父级合同列为不恢复/后置）。

## 附录 A — 关键文件/行（速查）
| 资产 | 位置 | 对 emitter |
|---|---|---|
| DecodedInsn/Op/Cond/Flow | `src/codegen/ir.h:145-337` | 直接复用（需自补语义/惯用法） |
| decode_instruction | `src/codegen/decode.h:29` | 独有真源 |
| ValidatedInsn/InsnEffects/FunctionFacts | `validator.h:179-366`、`insn_effects.h:27-125` | 事实输入；非输出 IR |
| analyze_function | `validator.h:410-424` | emitter 的分析输入 |
| Cfg/build_cfg | `cfg.h:29-112`、`cfg.cpp:238-415` | 标签/边来源；尾跳见 extent |
| FunctionExtent | `function_extent.h:147-161` | ranges/tail/gaps |
| AbiFacts/projection | `abi_facts.h:442-495`、`analysis_projection.h:28-31` | **不作 body 输入** |
| GuestAbi/FunctionEntry | `abi_model.h:129-251` | 签名/参数/返回/cleanup |
| FunctionTable | `function_table.h:413-493` | EA/guest_fn32→ABI；无 call-site 解析 |
| thunk | `analysis/thunk_classification.h:58` | import 身份；无签名 |
| body_abi | `body_abi.h:40-267`、`body_abi.cpp:1387-1731` | manual/参数/cleanup/命名；勿当语义 |
| skeleton driver | `tests/body_skeleton_gen.cpp:1123-1467` | 输入循环/输出三件套可沿用 |
