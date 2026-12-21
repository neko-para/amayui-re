# 旧 age-engine body emitter 语义调查（只读）

基线：`8a5dacc7^`（重建前最后树）。抽样命令：`git show 8a5dacc7^:<path>`。
删除面：Action IR / P1–P7 / `action_lowering*` / `out_model` / `out_writer` / `call_plan_resolver` / `import_thunks` / `flags_plan` / `frame_access_bridge` / `mem_helper` / `div_helper` 等（`git diff --name-status 8a5dacc7^ 8a5dacc7 -- apps/age-engine/src/codegen apps/age-engine/src/core`）。
仍在当前树：`ir.h`、`insn_effects.h`、`validator.cpp`、`abi_facts.h`（`validator.cpp` 的指令/flags 语义表没有删，只是行号随 ABI 提交略移）。**旧 emitter 自己的 lowering 公式在删除件里**。
总体：旧实现是“窄闭世界 + 整函数首错即弃”，**不是**当前“逐指令 C++ 值/无 guest 状态”的设计。

## 1. flags

- **不是 EFLAGS 变量**，但也**不是条件融合/SSA**：只跟踪 4 位 `CF/ZF/SF/OF`（`ir.h:25-38`，`flags_plan.h:20-21`），PF/AF/DF 全程不跟踪。
- 活性：`analyze_cfg_flags` 在 CFG 上按 `FlagsFacts.read/written/undefined` 做后向不动点，得 `live_after[i]`/`entry_live`/`materialized`（`flags_plan.cpp:15-53`）。`ActionLoweringFlags` 按 F1 的 EA 投影这份计划；P7 只查 `live_after(ea)`，缺 EA/策略不匹配即失败（`action_lowering_flags.h:3-22,39-54`；`.cpp:46-83`）。
- 发射：只为 `materialized` 位在函数顶层声明 `bool f_cf/f_zf/f_sf/f_of`（`action_lowering.cpp:873-900`）；每条写 flag 的指令只为 `needed` 位发 `f_* = ...`；条件分支再读这些 bool（`flag_expr` `104-106`，`condition_expr` `679-744`）。所以是**跨指令可变 bool 局部量**，无 compare+jcc 融合。
- 失败/不可表达：未定义位被 live 消费 ⇒ `generation_validation.cpp:117-129,198-217` 在发射前报 `gen.undef_value_use`（form `flags_undefined`）；不在条件表的 `Cond` ⇒ `action_lowering.cpp:741-742` 失败；没有“读不到就 0”或保守默认。缺 `live_after` ⇒ `lower.flags_node_missing`。
- 条件表（`validator.cpp:482-514 union_condition_reads` + `action_lowering.cpp:679-744`）：

| cond | 读 flags | 新用途 |
|---|---|---|
| O/No | OF | 由条件值直接表达；不要存 OF |
| B/Ae | CF | 同上 |
| E/Ne | ZF | 同上 |
| Be/A | CF\|ZF | 同上 |
| S/Ns | SF | 同上 |
| L/Ge | SF\|OF | 同上 |
| Le/G | ZF\|SF\|OF | 同上 |
| P/Np | 不支持 | 需要 PF 时 manual/新表 |

- 可复用的 **flags 写入/未定义表**（`validator.cpp`，全部只对 4 位）：

| 指令 | written | undefined | 旧位置 |
|---|---|---|---|
| add/sub/and/or/xor/cmp/test | 4 位 | — | `1215-1401` |
| sbb | 4 位（并 read CF） | — | `1403-1442` |
| cdq | 无 | — | `1444-1456` |
| idiv（GPR） | 无 | 全 arithmetic flags | `1457-1489` |
| mul（GPR） | CF\|OF | PF/AF/ZF/SF | `1490-1517` |
| setcc | 无（read cond） | — | `1518-1543` |
| neg | 4 位 | — | `1544-1558` |
| inc/dec | ZF\|SF\|OF（**不改 CF**） | — | `1559-1589` |
| sar/shr/shl（imm8） | count≠0：CF\|ZF；为 0：无 | count≠0：SF\|OF | `1590-1615` |
| rol（imm8） | count≠0：CF；count==1 另加 OF | count>1：OF | `1616-1647` |
| jcc | 无（read cond） | — | `1672-1687` |
| call | 无 | 4 位 | `1688-1733` |
| rep stosd（仅 F3 AB） | 无 | — | `1754-1793` |

- 关键坑：`sub/add esp,imm` 被当**结构标记**且 flags 记 undefined（`validator.cpp:1249-1263`）；`v5_shared_semantics_probe.cpp:1-11,125-152` 证明 `cmp; sub esp,8; jl` 会被拒绝。新方案若把栈调整折叠/交给 ABI 骨架，**绝不能让它前面的 `cmp` flags 流到后面**——真实 x86 该指令写 flags；这是“局部 manual 判定”必须注意的点。

## 2. 内存/栈/frame

- `mem_helper.h:4-42` 契约：生成代码只持 32-bit guest EA，不把 host pointer 放进 guest 值域；arena base 作为**每个生成函数和每个 helper 的第一实参**，无全局 `g_base`；`host(base,ea)=base+zero-extend(u32 ea)`（`55-63`）；只有 unchecked `rd8/rd32/wr32`，无 bounds/fault/页检查，无 8/16-bit 写、无 16/64-bit 读、无 atomic/volatile（`65-95`）；用 `memcpy` 规避 unaligned/aliasing UB，guest 小端。
- `div_helper.h` 另算：只 probe 级 `div m32`（EDX=0），u64 算 q/r，除零显式 `abort`（`30-62`）；不在产品 pipeline 主路径。
- Action 侧的 frame：`MemoryRef` 分 `StackArg/StackLocal/General/FrameIndexed/FrameOther/Absolute/EspRelative`（`action_ir.h:102-131`；`validator.cpp:554-668` 的分类）。UB 栈参数 `[ebp+8]` 起 4 对齐；`[ebp-]` 为 local；EBP+index=FrameIndexed；EBP 其它=FrameOther；ESP 相对直接拒绝（`validator.cpp:580-584`，“no 05 FramePlan”）。
- `frame_access_bridge.cpp:27-50,54-87`：只把 Fixed/ProvenEnvelope 转为 05 的 `FrameAccessFact`；dynamic/index 无 envelope/fail_closed/EspRelative 一律进 `unresolved` 并返回 false，不静默过滤。**但 P7 不消费 FramePlan**：`emit_node` 明确拒绝 `FrameStructure/CallArgPush/CallCleanup`（`action_lowering.cpp:979-984`）；`emit_load` 用 ABI 绑定 `stack_arg_expr`/`local_slot_exists` 映射参数或顶层 host local（`1011-1071`），`emit_store` 同理（`1074-1119`）；`saved_*` 是 host 顶层变量（`1888-1916`）。
- 值得重写（不是照搬）：`mem_helper` 的“u32 EA 回绕 + 无 host 指针入 guest 值 + unaligned 小端 memcpy”语义，可改成 **arena/handle** 版：`read8/16/32/64`、`write*`、显式宽度/对齐/越界策略、base-first 或 arena 对象；对象用 `handle = arena 内地址/偏移`，不引入 `r_ebp`/`r_esp`/`local_mN`/`saved_*`。`MemoryRef` 的宽度/符号/比例/disp 规则可保留为分类器。
- 不值得照搬：guest EBP/ESP frame 模型、`local_mN`/`saved_*` 顶层局部、`FramePlan` 的 ESP capture/envelope、把 `StackArg` 映射到 cdecl host 参数的整套绑定（`action_lowering_binding.h:8-21`）、EH/stack 结构 plan。prologue/epilogue/callee-saved 应由 ABI 骨架负责。
- 坑：`emit_load` 的 8-bit 读和 `emit_store` 的 8-bit local 写都要手工合并父寄存器（`action_lowering.cpp:503-551,474-501,1015-1024`）；新值模型必须显式支持 partial write/zero-extend，不能依赖 C++ 隐式提升。

## 3. 调用（直接/间接/vtable/import）

- 旧 Action 调用模型：`CallSitePayload` 的 `Direct/Register/Memory` 三形态（`action_ir.h:264-287`）+ P4 转成 `AbiCallPayload`（`293-320`），只覆盖 direct、IAT memory、IAT 来源 register 调用；其它间接调用留给 P6 失败（`action_call_resolution.cpp:151-183`）。`jmp reg` 只被 ABI 分析当尾返，P1 不降低（`action_ir.h:264` 附近/`insn_effects.h:99-103`）。
- `call_plan_resolver.cpp`：以精确 `FunctionTable::find_by_ea` 查目标，验证目标 `GuestAbi` 形态（`validate_target_params`：纯 Stack I32，或 index0 Reg ECX thiscall/单 ECX，`69-154`）；要求 ret 含 EAX、`writes` 只许 EAX/ECX/EDX（`786-805`）；要求实际推送覆盖目标栈布局 L（`815-835`）；目标签名先 lower 成 host signature。`call_plan.h:25-65`：host callee 是 `age::engine::generated::lift_fn_<module>_<ea8>` 或 `lift_import_<slot_ea8>`；参数按目标 `GuestAbi.params`（不是 push 顺序）；**guest push/cleanup 只是元数据不出 host 代码**；host call 只返回 U32/EAX，ECX/EDX 是 clobber 不传播。
- `import_thunks.cpp:41-130`：扫描可执行 PE 节里原始字节 `FF 25 <imm32>`，且目标须是 parsed import slot，生成 `thunk_ea → slot_ea/lift_import_<slot>` 表；不带 import ABI。resolver 对 import 路径用 `WORKAROUND`：参数个数/顺序从观测到的 push 集群推、cleanup 必须等于 push 数×4（`call_plan_resolver.cpp:613-719`），不验证目标 ABI。
- 输出：`emit_abicall` 把 host call 结果写回 `r_eax`，参数从 `r_*`/imm/stack-arg 拼（`action_lowering.cpp:1918-1977`）。`out_model` 的 `HostSymbol/HostCallStmt` 是保留节点，builder 不构造，writer 明确 fail-closed（`out_model.h:216-220`；`out_writer.cpp:369-376`）——**没有 FFI**。
- 对新约束直接相关：
  1. 新调用点是**一个 C++ 签名**（typed direct/typed 函数指针/vtable 槽）；旧 resolver 需要静态目标 EA + 精确 FunctionTable/ABI，新方向禁止调用点解析 EA 和 trampoline。旧 `CallEmitPlan` 不可照搬；**目标 ABI 校验**应留在 ABI 骨架/类型层。
  2. 旧 import 无签名、靠 push 猜测——新 shim 为空也必须给每类目标一个**显式签名**；无签名 ⇒ 单独 incompatible/manual，不猜栈参数。
  3. host call 丢失 ECX/EDX 返回是旧硬伤；新 typed 返回应表达真实结果/出参，不沿用“只回 EAX”。
  4. 旧 push-cluster、holes/surplus、跨调用 deferred push、cleanup/ret-imm 一致性（`call_plan_resolver.h:13-39`）复杂且容易错；新 typed call 不应保留 guest 栈参数物化。
  5. 可保留：**参数顺序按 callee 签名而非 push 顺序**；调用点签名不兼容要显式报告；间接目标不能用 FFI 绕；不通过 trampoline。
  6. vtable/函数指针在旧实现中**完全缺失**，不可从旧代码找经验；新需 typed handle/槽签名解析。

## 4. x86 特殊语义

| 族 | 旧实现 | 可复用/坑 |
|---|---|---|
| x87 | 仅 `Op::Fld` 解码（`decode.cpp:197`）；classifier 无 Fld case → default 失败（`validator.cpp:1808-1810`）；无 x87 栈/CW/状态 | 无可用语义；新 x87 值级 + soft/intrinsic，不暴露 ST/FENV；舍入模式 manual |
| SSE/MMX/MXCSR | 解码为 `Unclassified` → `gen.op_unclassified`（`validator.cpp:1795-1798`）；无任何 helper | 无可用语义；新标量 `float/double` 或平台无关 helper；禁止 host MXCSR 可见 |
| 取整 | 旧产品无；`div_helper` 不涉及 | 新用显式 trunc/nearest helper/intrinsic，并在 manifest 记策略 |
| div/idiv | classifier 仅收 `Idv` GPR；`Div` 在 switch 无 case→默认失败；P1 两者都不提取；`div_helper` 只做 EDX=0 的 32-bit unsigned，除零 abort，无商溢出/#DE | 新需完整 64-bit 被除数/无 host UB/#DE trap；旧只可参考“u64 商余 + 显式 trap”形状（`div_helper.h:4-16,30-62`） |
| mul | classifier 收 GPR；P1 不提取；flags CF/OF 定义、ZF/SF 未定义，EDX:EAX | 新需 64-bit 结果与 flags 定义；不要把未定义位置 0 |
| string | 仅 `rep stosd` 接受（`validator.cpp:1754-1793`）：合成一次 `[edi]` 32-bit 写、读 EAX/ECX/EDI、写 ECX/EDI；**DF 不跟踪、count 不建模（WORKAROUND DF=0）**；P1 Opaque、P6 失败 | 新需 count/DF/方向/重叠规则；DF 不是旧 4 flags 之一，要么 helper 参数化要么 manual |
| atomic | validator 直接拒绝 `lock` 前缀（`validator.cpp:708-717`）；`xchg [mem]` 隐式 lock 未处理；无原子 helper | 新必须走 helper/intrinsic，不能静默丢 lock；旧无表可抄 |
| setcc/cmov | setcc 分类读条件，P1 不提取；cmov 不在 Op 表（Unclassified） | 条件读表可复用；新直接表达式 select；cmov 需新分类 |
| cdq/rol/shl/neg/dec | 多数 classifier 收（`validator.cpp:1444-1646`）但 P1 不提取，最终 Opaque/P6 失败；`shld`/`bt` 等不在表 | 语义表可复用；P1 的覆盖缺口正是旧实现“支持面窄”的根因 |
| movzx/lea | movzx 枚举有但 classifier 未接受（`ir.h:190-194`）；LEA 提取为 AddressOf 但 support gate 拒绝（`function_validation.cpp:246-250`），P7 无 lowering | 新应把零/符号扩展与 LEA 地址算术纳入 baseline；LEA 只做 u32 地址算术，不造 host 指针 |
| memory width | 仅 8/32；`stosd` 的 DF/count 未建模；16-bit test 仅作为 form 接受但 support gate 拒绝（`validator.cpp:1226-1239`；`function_validation.cpp:256-262`）；ESP-relative 直接拒绝 | 新宽度规则需独立于 validator 的窄白名单；否则会重演“整函数失败” |

## 5. unsupported / manual / whole-function fail

- 旧实现**无 manual 机制、无局部点 C++ 占位、无 body manifest**。失败链：P1 产 `Opaque` 节点（`OpaqueReason` 见 `action_ir.h:65-77`，规则名见 `action_extract.cpp:28-80`）→ P6 以共享 support predicate（`function_validation.cpp:203-348`）给每个节点 `Unsupported` decision 并记首个 `support_failure`（`action_helper_selection.cpp:449-500`）→ P7 遇首个 `Unsupported` 立即失败（`action_lowering.cpp:943-955`）→ `generate_function` 返回 false，`*out` 不动（`function_codegen.cpp:240-263`；`result.h:30-41` 只有成功的 `LeafCodegenResult`）。
- 状态表达：`PassResult.ok/changed/diagnostics`、`PassDiagnostic`（code/form/reason/fn_ea/insn_ea/mnemonic/pass），`action_cpp_lowering.cpp:97-167` 把 lowering 错误映射成 `function_emit/function_call_plan/function_structure/function_stack_arg/...`；`collect_emitter_support_failures` 能枚举全部失败（`function_validation.h:101-115`），但产品路径只用首错。清单化的可用素材是 `OpaqueReason` + `EmitterSupportFailureKind`（`function_validation.h:76-99`）。
- 对局部 manual 的教训：
  - 旧“首错即弃整函数”会把一个局部形态放大成整函数缺失，且看不到同函数其它失败点；新应**在局部点写 manual 占位/stub 并登记（EA/种类/原因），保证函数仍可产出/编译**，并扫描全部点而非只报第一个。
  - 旧规则“只有 proven-no-effect 的 Nop 才能删”（`action_helper_selection.cpp:463-476`）应保留为原则：**不静默跳过**任何东西。
  - 旧 support gate/ABI/resolver 的窄白名单是阻碍；新应按类别统计 5,550 组，>20 的类别才值得做自动处理（父级口径）。旧 `EmitterSupportFailureKind` 可直接用作首轮分类桶（IndirectCall/Lea/Fs0/MemoryRMW/NonLocalMemoryWrite/AbsoluteOrFrameRead/...）。
  - 诊断字段（fn_ea/insn_ea/mnemonic/reason + 分类）值得沿用；但不要把“首个诊断”当完整清单。

## 6. 为什么旧实现把 x86 状态写进 C++

1. 输出模型直接以 guest 机器状态为变量身份：`VarKind::{GuestReg,SavedSlot,LocalSlot,Flag}` + `VarId::{gpr,flag,ebp_disp}`（`out_model.h:83-101`）；writer 写成 `r_eax`、`saved_ebx`、`local_m16`、`f_cf/f_zf/f_sf/f_of`（`out_writer.cpp:154-204`）。`GuestReg` 还包含 `r_ebp/r_esp` 名称（虽驱动不启用 EBP/ESP 的 local_registers）。
2. `ActionLowerer::run` 在函数顶层为每个 guest GPR 声明 `u32 r_*` 并做入参/零初始化（`action_lowering.cpp:836-858`），再声明 saved/local/flag 局部（`859-900`）；后续 `emit_assign/emit_load/emit_store/emit_binary` 都通过 `guest_reg_var` 读写这些局部；调用结果写 `r_eax`（`emit_abicall` `1975-1976`），`return` 读 `r_eax`/`r_edx`（`1848-1886`）。
3. 根因是 Action IR 本身机器态化：`ValueKind::GuestGpr`（`action_ir.h:153-169`）、`RegEffect/EffectSet`（`92-100,140-151`）、`FunctionLoweringBindingConfig.local_registers/saved_slot_registers/local_slots`（`action_lowering_binding.h:37-44`；driver 填充见 `function_codegen.cpp:168-202`）。flags 同理是 `FlagsMask` 活性 + `f_*` bool 状态。
4. 新 emitter 应避免的具体命名/模型：`VarKind::GuestReg/Flag/SavedSlot`、`guest_reg_var()/flag_var()/saved_slot_var()/local_slot_var()`；生成的 `r_eax/r_ecx/...`、`f_cf/...`、`saved_*`、`local_mN`；顶层 guest 寄存器/flag 声明；把调用结果写回 `result_gpr`；`ValueKind::GuestGpr`/`EffectSet`/`ActionLoweringFlags`；`CallEmitPlan.host_symbol` 的 EA 派生名。需要保留的只是 **typed 值表达式、局部临时、base/arena 首参**，不要以“寄存器槽”作为值模型。

## 7. 值得完整重写保留的语义规则

| # | 规则 | 旧位置 | 新用途建议 |
|---|---|---|---|
| 1 | 条件码→flags 读集 + 条件表达式 | `validator.cpp:482-514`；`action_lowering.cpp:679-744` | 内联为 C++ 条件/select，不存 flag；`jcc/cmov/setcc` 共用语义 |
| 2 | 每指令 flags 写/未定义表 | `validator.cpp:1215-1647` | 判断是否需局部重算/是否 undefined 需 manual；不要默认 0 |
| 3 | 移位计数 `&0x1F`、count==0 不改 flags、CF/ZF/SF/OF | `validator.cpp:1590-1615`；`action_lowering.cpp:1420-1487` | 新 shl/shr/sar 的基线；变量计数走 helper；0 计数无 side effect |
| 4 | 进位/借位/溢出公式（`of_mask_expr`、CMP/SBB） | `action_lowering.cpp:108-122,1241-1257,1301-1418` | 重写为通用 `add/sub` 表达式/helper；供 adc/sbb/cmov/溢出判断 |
| 5 | inc/dec 保留 CF | `validator.cpp:1559-1589`；`action_lowering.cpp:1489-1568` | 新局部表达式计算 ZF/SF/OF，CF 不重定义；需要旧 CF 才传递表达式 |
| 6 | xor/sub 同 GPR 清零 | `action_ir.h:430-433`；`action_lowering.cpp:1166-1198` | 识别并发出 0 + 常数 flags；不要当普通读-改-写 |
| 7 | 整数宽度/部分写/零扩展 | `ir.h:72-80`；`action_lowering.cpp:474-551` | 新值模型显式 8/32/64 位并 merge 父值；避免 C++ 提升/溢出 UB |
| 8 | 访存地址/比例/位移/宽度 | `operand_shape.cpp:20-105`；`action_lowering.cpp:554-580`；`validator.cpp:554-668` | 新 EA 计算保持 u32 回绕 + signed disp 归一；作为 shape 分类/失败分类 |
| 9 | guest 内存 helper 契约（base+EA、memcpy、小端、无 global base） | `mem_helper.h:4-42,55-95` | 按新约束重写为 arena/handle + 全宽度 helper；保留 unaligned/无 host 指针入 guest 值 |
| 10 | div 商余与除零 trap | `div_helper.h:4-16,30-62` | 新 helper 加完整被除数、#DE/商溢出；显式 trap，不用 host `/` 的 UB |
| 11 | prologue/epilogue、callee-saved、ret imm 一致性 | `action_extract.cpp:628-690`；`action_lowering.cpp:1848-1886,1888-1916` | 交给 ABI 骨架；body 只跳过它们，但记得栈调整会写 flags（见 §1 坑） |
| 12 | 调用 ABI 的参数顺序/返回检查（不搬栈物化） | `call_plan_resolver.cpp:69-154,786-805`；`action_lowering.cpp:1918-1977` | 只保留“签名来自 callee ABI、返回类型/参数类型检查”；typed 调用直接传值 |
| 13 | undefined 读禁止兜底 | `generation_validation.cpp:117-129,198-217` | 驱动 manual 的判据来源：无值可算/未定义位被用 ⇒ 明确 manual，不猜 0 |
| 14 | no-effect 才能删 Nop | `action_helper_selection.cpp:463-476` | 新 manual/跳过必须记录证据与原因，不静默丢 |
| 15 | 失败分类词表 | `action_ir.h:65-77`；`function_validation.h:76-99` | 直接作为 body manual manifest 的 kind 初稿；>20 再自动化的统计桶 |

## 8. 明确不搬

- **Action IR / pass 流水线**：`action_ir.h`、`action_extract/action_analysis/action_call_resolution/action_plan_binding/action_effect_validation/action_helper_selection/action_cpp_lowering`、`pass_pipeline.*`、`pass_types.h`、`analysis_store.*`、Policy/TerminalSet/CacheStamp 机制。只取语义表与分类词，不做 P1→P7 架构。
- **guest 状态模型**：`RegEffect/EffectSet/ValueKind::GuestGpr`、`flags_plan`/`ActionLoweringFlags`/`f_*`、`VarKind::GuestReg/Flag/SavedSlot`、`r_*`/`saved_*`/`local_mN` 顶层变量、guest GPR 文件；`FunctionValidationInputs` 的整函数 per-byte definedness 作为运行时门也不搬。
- **静态目标解析 / 调用规划**：`call_plan_resolver`、`call_plan.h` 的 `lift_fn_<ea8>`/`lift_import_<slot>`、`import_thunks` 的 FF25 字节扫描、目标 FunctionTable 查表、目标 ABI 在调用点验证；**不解析调用点 EA**。
- **FFI / trampoline**：`HostSymbol`/`HostCallStmt`/`CallExpr::Callee::HostSymbol`（旧保留且 fail-closed）、host call 只有 EAX 返回的模型；新走 typed C++ 调用/typed 间接句柄。
- **frame/EH/stack 机器**：`frame_access_bridge`、FramePlan/EhEmitPlan/ESP tracking、guest EBP/ESP frame、push/pop 参数物化、`local_slots/saved_slot_registers`、EH/SEH plan。
- **x86 特殊状态**：x87/SSE/FENV/MXCSR/guest flag file；旧实现本来也没有，不能据此“恢复”。`div_helper` 只取 `abort/trap` 原则，不取它的 probe 范围。
- **ABI 原型里的 liveness/失败模型**：`abi_lowering`/旧 `generate_function` 的整函数入口校验顺序、`gen.undef_value_use` 作为整函数拦截（新应服务局部 manual，而不是整函数拒绝）。

## 未查清 / 需要父级裁决

- 旧产品 CLI（`entry/main.cpp`）只支持 `--version/--help`，没有接线 body 生成；因此“旧实现的外部 manifest/状态文件”**无产品读数**，只能从 pass 的 `PassResult/PassDiagnostic` 推断。新 manifest 字段需父级定。
- 旧设计文档（`docs/05-redesign/2026-12-17-lift-module-design/03-instruction-codegen.md`）写的是 flags SSA、无 guest 寄存器等更先进目标，与旧实现（`r_*`/`f_*` bool）不一致；报告以后者代码为准，没把文档目标当实现事实。
- `sub/add esp,imm` 的 flags 在真实 x86 是写入的；旧实现按结构标记标 undefined 并通过测试固化了“不得复用 cmp flags”。新方案在折叠栈调整时如何表达其 flags 副作用，需要父级设计裁决（至少不能保留旧 flags）。
- x87/SSE/MMX/atomic/string/div 的语义旧树没有可运行实现；本次只能给出 SDM/注释级结论，具体 helper/intrinsic 合同需另查 09/04 或新一轮设计。
- `collect_emitter_support_failures` 可枚举全部失败，但旧产品只用首错；没有旧的全量分类计数可用于验证“>20”阈值，需新 emitter 对 5,550 组做 census 后决定。
- 当前树保留的 `validator.cpp` 表是否就是新 emitter 想用的唯一事实源（vs 直接按 `DecodedInsn` 新建更宽的表）需父级裁决；本调查只证明两张表（条件读、flags 写）在旧/当前 `validator.cpp` 中可复核。
