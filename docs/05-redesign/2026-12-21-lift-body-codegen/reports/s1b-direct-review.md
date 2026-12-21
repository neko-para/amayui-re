# S1b 直译形态 body emitter — 独立变更复审

日期：2026-12-21（Asia/Shanghai）。复审：非实现者。范围：`apps/age-engine/src/codegen/emit/**`、`tests/body_emit_{gen,guard}.cpp`、`CMakeLists.txt` 末尾 emit 块、`.tmp/age-codegen/s1b-direct-out-a/`。
基准：`decisions.md` §7–§13（§11 直译、§12 flags 相邻、§13 16 分片）、`s1b-direct-report.md`、`.lst`/ABI 输入。

**结论：不放行。** 核心 lowering、flags 相邻规则、16 分片与账目基本成立；但存在 1 个静默错值缺陷（跨块 pending 的 `pN` 读到 0）和 1 个调用点合同缺口（callee ABI manual/unknown 或 pending 与声明不等时仍发 live 调用与 0 占位实参）。

## 1 严重度表

| 文件:行 | 问题 | 判据 / 证据 | 建议 |
|---|---|---|---|
| `apps/age-engine/src/codegen/emit/lower.cpp:3163`（对照 `:3215`、`:2458-2460`、`:3222-3224`、`:2526`） | **块内 `std::uint32_t pN = value;` 遮蔽函数顶 `std::uint32_t pN = 0;`**。跨块 pending 传播后，消费者块读到的仍是函数顶的 0；b 块中的 push 值丢失。 | 4 个函数 / 6 个实参：`functions_13.cpp:12232` 在 `L_004EB7D2` 声明 `std::uint32_t p1 = 0x0054c42cu;`，`:12239` 的 `L_004EB7E3` 却调用 `guest_fn_004E8A6E(p2, p1)`（此时 p1/p2 均为外层 0，0x54c42c 被丢）；同型 `0x509A8A`、`0x50C71C`、`0x512454`。这些 push 不在 manual.tsv，调用本身也无 manual 记录。 | 块内改为赋值 `pN = value;`（函数顶统一声明），或只在跨块消费时函数顶声明；补“push 在 A 块、unique-pred B 块消费”的合成守卫；修后 `std::uint32_t p0 = ...` 形状断言（`body_emit_guard.cpp:583` 等）需同步更新。 |
| `apps/age-engine/src/codegen/emit/lower.cpp:1496-1582, 2523-2544, 2569-2589` | **typed call 实参门缺失**：callee ABI 是 manual 且带 `unknown`，或 pending 栈参数数 ≠ callee 声明，仍生成 live `guest_fn_*` 调用；缺参写 0 占位实参，仅记 `call_arg_missing`/`push_surplus`，调用本身不标 manual，不产出不兼容项。 | `0x401080`（`.lst:114-124`：push 10Ch/edi/eax → `call _memset`）输出 `eax = guest_fn_004E7400();`（`functions_00.cpp:188`）；`0x4E7400` 是 manual_048，含 `control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed`（`.tmp/age-abi-all/manual-overrides.tsv:759-762`；skeleton `:36857-36864` 无参数），3 条 push 只记 `push_surplus`。`0x401610` `call _strcpy_s`（`.lst:789-794`）在 `functions_00.cpp:766` 发 `guest_fn_004E7C41(p7, p6, 0x00000000u)`；缺的 offset 8 是 `Source` 字符串指针（`push offset Source` @0x401631），仅记 `call_arg_missing`。全量：`call_arg_missing` 4,123 行 / 2,138 唯一指令点；`push_surplus` 4,710 行 / 3,051 唯一指令点；16,787 个 typed 调用点中 2,298 个指向 198 个 manual-ABI callee（manual-ABI 函数共 837 个）。action 都是 `placeholder`，生成代码无 `// MANUAL`。 | 在 `emit_direct_call`/`emit_tail_call`/`callee_arguments` 前加门：callee `manual && !unknown_reasons.empty()` 或 pending 参数数与声明栈槽不相等 → 该 call/jmp 本身 `CalleeAbiUnsupported`（或独立 incompatible 行）并 `call_skipped`，`eax` 置占位 0，⛔ 不再发 0 占位实参；若保留 typed 调用，至少把 call 标为 primary manual 并写明原因。守卫补 `CallArgMissing`/`PushSurplus`/manual-ABI 调用形状断言。 |
| `apps/age-engine/src/codegen/emit/lower.cpp:2485-2494, 2529-2544, 2649-2657` | 部分局部 spot 只在 TSV 记账，**指令位置没有 `// MANUAL @EA`**；与 §3“在该指令位置出 `// MANUAL`”及报告“不静默”不一致。 | 54,636 条局部 spot 中 18,232 条无对应生成注释：`call_arg_missing` 4,123/4,123、`push_cross_block` 1,773/1,773、`call_args_unconsumed` 7,661/7,667、`push_surplus` 4,675/4,710。`push_surplus`/`call_arg_missing` 的生成代码通常仍执行 push/call。 | 在 `callee_arguments`/`clear_pending_with_spots`/manual-call 处为这些 spot 在对应 EA 发注释；或明确把“记账型 spot”写成合同例外并修正报告/守卫措辞。 |
| `apps/age-engine/src/codegen/emit/lower.cpp:2888-3103` | 算术/移位/比较**无条件下发 `t0/t1/t2`**（即使下一条不是 flags 消费者）；违反 §11.1.2“指令直接读写寄存器、不再为每次写造新值名”与 §12.2“只在本次消费需要时…一次性临时值”。语义正确，但输出膨胀且背离直译口径。 | 全量 122,013 个 `std::uint32_t tN =` 声明，单函数最多 2,099（`0x4F8434`）；2,230 个函数完全没有 `if`/setcc/sbb 消费者仍含 4,031 个 tN。`body_emit_guard.cpp:316-319` 反而断言 `t0`/`t2` 存在，把该形状锁死。`xor edi,edi` 可直写 `edi = (edi ^ edi);`。 | 最小 lookahead 规则：`lower_instruction` 读取本块下一条（`i+1 < block.end`）若为 `Jcc/Setcc/Sbb` 才物化；按 `cond_requires` 只保存所需的旧操作数/结果（ZF/SF/PF 只需结果，CF/OF 才需 lhs/rhs）；无消费者时直接 `reg = (reg OP rhs) & mask;`，`cmp/test` 无消费者可省略；`mul` 保留 1 个 64 位中间值，`div/idv` 保留 1 个 result 结构。内存地址/别名在单表达式求值下无需 tN；8/16 位合并也无需（RHS 先求值）。同步改守卫形状断言。 |
| `apps/age-engine/src/codegen/emit/lower.cpp:3214-3216` | 函数顶 `pN` 数量膨胀，大量未用。 | 30,482 个函数顶 `pN` 声明，其中 14,260 个从未被引用（多为同块已被遮蔽的 push / 未消费 push）；单函数最多 438 个（`0x4F661F`）。 | 修掉遮蔽后仍只对“会被 pending 消费”的 push 发 `pN` 声明/赋值；未消费 push 用占位或不落值。 |
| `apps/age-engine/tests/body_emit_guard.cpp`（无跨块 pending、`CallArgMissing`、`PushSurplus` 用例） | **守卫盲区**：两处真实行为退化都能保持 CTest 绿。 | 实测：关闭 `compute_pending_flow` 的跨块传播（`lower.cpp:2458` 条件 false）→ `1/1 Passed`；把 `call_arg_missing` 的 `add_spot` 包进 `if(false)`（`lower.cpp:2529`）→ `1/1 Passed`。 | 增补：合成 push→block 边界→call 的跨块 pending 断言（含值随 pN 正确）；缺参/多余 push/manual-ABI callee 的调用形状与 spot 断言；建议驱动自检也覆盖跨块 pending。 |
| `apps/age-engine/src/codegen/emit/emit.h:6` | 公共 API 注释仍写 “flag bools (cf/zf/sf/of/pf/af)”，与 §12“无 flags 变量”矛盾。 | 生成物 token 扫描无 flag 变量（我们独立扫 20 产物：无 `cf/zf/...` 整词、无 `vN`/phi/`r_eax`/FENV/MXCSR；仅 hex 常量含 `x87` 子串）；注释却误导演进。 | 更新注释为“无 flags 变量、仅相邻提取”。 |

## 2 必查项结论（逐条）

1. **pN 快照作用域**：❌ 见上表第 1 行。`pending_from_index`（`:2407-2417`）与 `pending_in_` 传播（`:2458-2460`）语义正确，但 `:3163` 的重声明使跨块消费读外层 0；实测 4 函数/6 实参。**严重度 High，必修。**
2. **直译样式**：寄存器直译/参数改名/非参数初始 0/无 flags 变量 ✅；但 tN 无条件物化 ⚠️（上表第 4 行）。语义必需的临时：相邻 flags 消费者所需旧操作数/结果、`sbb` 的前一条 CF、`mul` 的 64 位积、`div/idv` 的 result 结构；8/16 位合并、单表达式内存读写不需要临时。函数顶 pN 膨胀见上表第 5 行。
3. **typed call 实参与 ABI 门**：❌ 见上表第 2 行。`0x401080` 的 3 条 push 被标 `push_surplus`，call 仍 auto/live 且 0 实参；`0x401610` 的 `_strcpy_s` 缺 `Source` 实参被 0 占位。call 本身未标 manual/incompatible，违反“无法 typed C++ 表示作为单独不兼容项报告”的合同。
4. **flags 相邻规则**：✅。`prev_flags_valid_` 在函数/块/结构指令/manual/call/branch 后清零（`:3225`、`:3242`、`:3253-3272`）；`flag_prev_not_adjacent` 块首（`:2333-2343`）与 `flag_prev_no_produce` 位检查（`:2345-2378`）正确；`inc/dec` 不产 CF、`mul` 只产 CF/OF、移位 `count&31`/count0 不改 flags、`sar` 有符号（`:2285-2311`）；8/16 位 mask/sign 与 CF/OF/ZF/SF/PF 公式逐项对 Intel 未见错；`cond_from_bits`（`tables.cpp:33-56`）全表极性正确；生成物无任何 flag 变量；不跨 call/块（guard `guard_flag_adjacency` 覆盖 mov 复用、块首、inc CF、mul ZF、call 后）。✅（guard 只精确断言 6 个 cond，但公式表本身正确）。
5. **保存对/pending/pop**：✅（残量仍大）。`push ecx` 无 dummy 特判（`lower.cpp` 无 dummy 分支；`guard_push_ecx_not_dummy` 覆盖）；`mark_save_pairs`（`:1441-1475`）+ `save_search`（`:1361-1439`）做函数级栈式配对、跨块/跨 call；ABI 参数寄存器 pop 跳过赋值前已验证 push 前/间无写（`:1460-1469`），非参数 pop 赋 0（`:3235-3240`）符合入口 0 口径，未发现静默改值。`push_surplus`/`call_args_unconsumed` 行与代码一致（push 不计 lowered）；但 `call_arg_missing` 不 `mark_primary`，被计入 lowered（见第 2 行）。`pop_without_push` 残 3,953/1,697，仍 >20，需 S1c 归属。潜在风险（当前 0 实例）：`handle_manual_instruction` 对非 call 的失败 `Pop` 直接 `pending_.pop_back()` 而不记消费侧 spot（`:2701-2703`）。
6. **输出分片**：✅。独立解析：`functions.hpp` 5,550 原型/5,550 唯一、与 16 part 定义签名逐条一致；每个定义恰 1 个 part、无重复；EA 递增且 16 段连续；头注释含 part/EA/groups/decoded；每 part 含两个 include；manifest `part` 逐组一致（0 mismatch）；part decoded 合计 343,303；独立重跑 20 个产物与 `s1b-direct-out-a` 逐字节相同；`functions_00/07` `-fsyntax-only` exit 0、无 warning。
7. **守卫真实会红**：✅ 3 处红 + ⚠️ 2 处盲区（见 §3）。3 处必须红的变异均实测红并已还原；跨块 pending 与 `call_arg_missing` 退化不红，已列入必修。
8. **会计/禁词**：✅（除第 3 行）。manifest 5,550 行、status `auto 1269 / local 3946 / manual_function 335`、local spots 54,636、manual.tsv 54,971 = 54,636 + 335；逐组 `manual_spots` 0 mismatch；notes `no_ret=635, fallthrough_return=61, extent_incomplete=41, ret_imm_conflict=18`；无丢组、无重复定义；生成物整词扫描无禁词（`x87` 仅出现在 hex 常量 `0x87912345u`）。
9. **范围/纪律**：✅。`git status` 仅 `M CMakeLists.txt`（只追加 S1a emit 块）与 `?? src/codegen/emit/`、`?? tests/body_emit_{gen,guard}.cpp`；`src/abi/body_abi.*`、`ir.h`/`decode`/`validator` 未改；无 commit；产物只在 `.tmp`。
10. **下一步排序**：见 §5。

## 3 实测变异（全部还原；源哈希与备份一致）

构建/判定：`cmake --build out --target age_engine_body_emit_guard --parallel 4`；`ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure`。

1. `tables.cpp:38` `Cond::Ne: return negate(zf)` → `return zf`：**红** `FAIL jcc jnz: exact condition + true edge`。
2. `lower.cpp:2586` typed call 名 `guest_fn_` → `mutated_fn_`：**红** `FAIL direct call: typed call with register then stack arguments`。
3. `lower.cpp:3225` 块首 `prev_flags_valid_ = false` → `true`：**红** `FAIL flag start: jcc at block start -> flag_prev_not_adjacent`。
4. `lower.cpp:2458-2460` 关闭跨块 pending 传播：**绿**（1/1 Passed）— 守卫盲区。
5. `lower.cpp:2529` `CallArgMissing` 的 `add_spot` 包进 `if (false)`：**绿**（1/1 Passed）— 守卫盲区。

还原后：`tables.cpp` sha256 `1266a2bd…f3b44`、`lower.cpp` `f44af2bc…1e56e` 与变异前/实现报告一致；重建后 `ctest -R '^age-engine-body-emit$'` **1/1 Passed**；`git diff --check` 干净。

## 4 我认为对了的 3 件事

1. **flags 相邻语义与公式**：不设 flags 变量、只从同块紧邻前一条取所需 bit；inc/dec 保 CF、mul 只产 CF/OF、移位 `&31`、8/16 位 mask/sign、sar 有符号性、条件极性表均正确；guard 对 jcc 极性/真假边/OF/SF 有精确断言。
2. **16 分片与账目**：5,550 组全有原型+定义且同源；16 个连续 EA 段按 decoded 均衡；manifest/manual 逐组完全对账；独立重跑 20 产物逐字节一致；两 part 编译 0 warning。
3. **保存对与结构处理**：`push ecx` dummy 特判已删除；callee-saved 配对跨块/跨 call 且栈式；push/pop 残量显式 manual；`body_abi` 未改但新增 read-clear 交叉守卫；范围纪律与确定性成立。

## 5 是否放行 + 必修清单 + 下一步

**不放行（P0/P1 修完可放行）。**

**必修（P0，评审阻断）**
1. **pN 遮蔽**：`lower.cpp:3163` 改 `pN = value;`（或只在函数顶声明并赋值），修 4 函数/6 实参静默错值；补跨块 pending 合成守卫。
2. **call 实参门**：callee `manual` 且 `unknown_reasons` 非空，或 pending 栈参数数 ≠ 声明栈槽 → call/jmp 本身标 `CalleeAbiUnsupported`/manual（`call_skipped` + eax 占位），⛔ 不得发 0 占位实参或丢弃 surplus 后仍 live；补 `CallArgMissing`/`PushSurplus` 守卫。
3. **manual 注释**：为 `call_arg_missing`/`push_surplus`/`push_cross_block`/`call_args_unconsumed` 在指令 EA 补 `// MANUAL`，或把“记账型 spot”写成合同例外并同步 §3/报告；至少 `call_arg_missing` 的 live call 必须有显式 MANUAL 标记。
4. **守卫补洞**：加跨块 pending（值）用例；加 call 实参门用例；现有 `body_emit_guard.cpp:316-319`、`:583` 等 t0/p0 形状断言在修 tN/pN 时同步更新。

**S1c 优先级（按 >20 类）**
1. tN 最小化（上表第 4 行规则）与函数顶 pN 去死声明（30,482→按消费者发）。
2. pending 跨块/join：`push_cross_block` 1,773/602 与块边界导致的 `call_arg_missing`；多前驱 pending 列表一致时机械传播（不是寄存器 phi），不一致仍 manual。
3. 保存对残量 `pop_without_push` 3,953/1,697（先拆 ECX 与 EBX/ESI/EDI/EBP 残因）；`call_args_unconsumed` 7,667/1,280、`indirect_call` 4,325/1,379 归 S2b typed handle 表。
4. `frame_slot_unknown` 1,156/168、`form_unsupported` 95、`shift_variable` 462/87、`arg_address_taken` 5,007/1,089 按 §10.3/§11.10 排 S1c/S2；`flag_prev_*` 1,540 按 §12 保持 manual（不自动追溯）。
5. manual-ABI 调用 2,298 点 / 198 目标（manual-ABI 函数共 837）：先裁决“manual signature 是否可信”，再决定加 gate 还是继续 typed；与本轮 call 门一起收口。
