# s1a 变更复审（独立复审；只读产品代码，临时变异已全部还原）

日期：2026-12-21。审对象：`apps/age-engine/src/codegen/emit/**`、`tests/body_emit_gen.cpp`、`tests/body_emit_guard.cpp`、CMake 末尾追加；对照 `decisions.md §7/§8/§9`、`design-review.md H1–H12`、`s1a-report.md`、`.lst`。
结论：**S1a 本身可收（账目/确定性/可编译/hash 均对得上），但 S1b 开工前必须先修下面 2 个静默类 + 1 个守卫盲区，并以修正后的 census 排 S1b。** 逐项：H1✅ H2✅ H3⚠ H4✅ H5✅ H6⚠ H7✅ H8✅ H9✅(注) H10⚠ H11✅。

## 1. 严重度表（文件:行 | 问题 | 判据/证据 | 建议处置）

| 文件:行 | 问题 | 判据/证据 | 建议处置 |
|---|---|---|---|
| `apps/age-engine/src/codegen/emit/lower.cpp:1096-1116` | **push ecx dummy 结构跳过过宽**：StandardEbp 且全函数无 `sub esp,imm` 时，只要 `push ecx` 后一条不是 call 就整条跳过；多参调用的 `push ecx` 被当栈分配静默丢弃，且仍计入 `lowered_insns`、manual.tsv 无行 | IDA 扫描：此类函数中「push ecx; 再 push; 3 条内 call」共 70 处（直接/间接调用均有）。实例 0x0040E710：`0x40E720 push ecx`（真 dummy）+ `0x40E724 push ecx`（`mov ecx,[ebp+arg_8]` 后作为实参）→`push edx; push eax; call sub_40DDD0`；manifest 16/15、manual.tsv 无 0x40E724；生成体只剩 arg 载入与 call manual。直接违反 H6“结构跳过要窄”，且 S1b 接 direct call 后实参/arity 会少 1 | dummy 判定限于 prologue 区（`mov ebp,esp` 后、任何 call/实参簇之前），或按“push 簇→call”识别并保留参数；至少对无法证明为 dummy 的 `push ecx` 记 spot/进 pending。先补一条合成守卫（`push ecx; push eax; call`） |
| `apps/age-engine/tests/body_emit_guard.cpp:198-218` + `tables.cpp:28` | **守卫对 jcc 极性失明**（假绿）：只断言 `if (`、两个 goto 与 `==0/!=` 字样，不判条件真假 | 实测变异：`Cond::Ne` 由 `negate(flags.zf)` 改成 `flags.zf`（jne 反向），`ctest -R '^age-engine-body-emit$'` 仍 **1/1 Passed**。OF/SF 公式、8/16 位、`sar` 有符号性同样无断言 | 为 jz/jnz/ja/jb/jl/jg 等写“条件 + 真/假边”精确形状断言（或生成小表达式求值）；S1b 前补 |
| `apps/age-engine/src/codegen/emit/lower.cpp:2454-2466` | **manual call 静默清 pending**：调用前已 lower 的 push 值被直接清空，push 自身无 spot、仍算 lowered；跨块 callee-saved 保存对（push 在 A/块、call 在中间、pop 在 B/块）因此只剩 pop_without_push | 实例 0x00401410：`push esi @0x401431` 在 `call CreateFileA @0x40144D` 前，manual.tsv 无该 push 行；随后 `pop esi` 记 pop_without_push。pop_without_push 共 7,223：ESI 2,057/EDI 1,546/EBX 908（>20 且大半是保存对）；`undefined_value phi` 1,750 中 EDI 460/EBX 325/ESI 295 多半同源 | S1a 至少记 `PushSurplus`/`CallArg` spot 或在 manifest 标明；S1b 将 callee-saved save 与调用实参分开处理，配对需跨块/跨 trivial call，不能只靠 pending；并 verify 上述两项回落 |
| `apps/age-engine/src/codegen/emit/tables.cpp:138-143` | **census class 误判**：`mnemonic` 前缀 `movs` 把 `movsx/movsxd` 判为 `string` | manual.tsv 中 movsx 143 spot/62 函数，全部 `class=string`（如 `movsx(r32,r8)` 56/62）；§8.3 的“Movsx 计数待测”因此被 `string` 吞掉，string 统计也被抬高 | 用精确 mnemonic 集合（movsb/movsw/movsd/movsq/stos*/lods*/scas*/cmps*）或 Op 判 string；重出 census |
| `apps/age-engine/src/codegen/emit/lower.cpp:287-301,838-840,1096-1143,1605-1626` | H3/§8.2.3 只部分落实：`is_zeroing_idiom` 复用了（:1609），但 self-mov/self-lea、or~0/and0、push-ecx dummy、同块 push-pop 配对全部在 emitter 重写；`BodyAbiFacts` 只读了 frame/`no_ret`/`ret_imm_conflict`，`ecx_push_dummy_excluded`/width/address_taken 字段未用 | 重写点与 `body_abi.cpp:327-402,767-783` 语义并行、条件各自维护；push-ecx 的过宽就是并行后放大的反例 | S1b 把 body_abi read-clear 抽成可复用 helper（或由 driver 传逐指令 facts），emitter 不再自造识别；至少加“与 body_abi 判定一致”的交叉断言 |
| `apps/age-engine/src/codegen/emit/lower.cpp:1120-1142` | 同块 callee-saved push/pop 配对**不看栈序**：只找“之后第一个同寄存器 pop 且中间无写该寄存器”，中间的 `pop 其他寄存器` 不打断 | 构造 `push ebx; pop ecx; pop ebx` 会同时跳过 push/pop ebx（语义应改变 EBX）；本仓直线流扫描 0 例，属潜在静默错 | 改成栈式配对（中间 push/pop 计数平衡）；本类补合成守卫；S1b 一起做 |
| `apps/age-engine/tests/body_emit_gen.cpp:958-959` + `CMakeLists.txt:239-240` | CTest 只跑 guard，不跑 driver；driver 自检只查原型**数量**不查“全部在定义之前”/内容 | 实测删掉 driver 的原型输出：driver exit 1（`prototype count mismatch: 0 vs 5550`），但 CTest 仍 **1/1 Passed**；把原型挪到定义后则两个检查都绿（S1a 无直接调用也不影响编译） | S1b 加 driver 级（或编译级）形状检查：原型数、签名逐条、全部先于定义；guard 至少覆盖 `render_prototype` 与 definition 同源（现有） |
| `apps/age-engine/src/codegen/emit/lower.cpp`（MANUAL 注释）+ 生成 `functions.cpp` | 注释里出现 `frame_slot_unknown`/`esp_relative`/`frame_modified` 等 reason 名与输入符号 `_UnwindNestedFrames`/`j_D3DXFrameFind`；按 H9 的“整标识符边界”不算禁词，按“注释不出现 frame 词”则算 | 实测 token 扫描：`functions.cpp`/`support.hpp` 无禁用整标识符；子串统计 reason 名 1,138/601/215/130/104 次 | 若 H9 本意是子串级禁词，需换 reason 注释编码；否则在合同/guard 注释里写死“整标识符”口径，避免复审歧义 |
| `apps/age-engine/src/codegen/emit/lower.cpp:2339` + flag 更新 | 移位 `count&31==0` 时无条件块不写 flag，但后面仍按 `op_writes_flags` 把 flags 置 Unsupported | 保守多记 manual，不产生错码；非缺陷 | 可留；S1b 完整 flags 时按 SDM 修（count 0 不改 flag） |

## 2. 必做检查的完成情况（不单列成表）

- **H1** ✅：自建块、entry block=含 entry、ranges 可低于 entry、不可达块照发（`lower.cpp:652-820`；guard `guard_lower_range_entry`）；5550 组全有原型+定义（独立解析 5550/5550，签名 0 mismatch，全部原型位置 `<` 定义位置）。
- **H2** ✅：partial write 缺父值→`UndefinedValue`（`assign_gpr_local`）；phi 边缺值→spot+显式 `= {}`+MANUAL 注释（`assign_phis:2517-2537`），无“无 spot 的 `{}`”；入口有前驱时 entry phi 从 ABI 参数初始化（`emit_body:2716-2738`）；phi/`vF` 全函数顶声明、标签在块花括号前（`assign_phis`/`emit_body` 结构）。
- **H3** ⚠ 见上表；frame 门控/`vF`/dummy 已接线，但 read-clear 重写、facts 字段大半未用。
- **H4** ✅（S1a 范围）：移位 `&31`（`lower.cpp:2339`）；仅同块 cmp/test，其它 producer→Unsupported；`sub/add esp` 清 flags；PF/AF 单独 reason。
- **H5** ✅：栈参按 aligned slot+byte offset+width 读/写/merge（`read_operand`、`write_memory_local`、`modify_dst`；非对齐/超 32 位/未声明/取地址分别 manual）；参数写只改 C++ 局部别名，`functions.cpp` 头注释写明；`vF + 0xffff...u` 无符号位移。
- **H6** ⚠：prologue/epilogue 窄、任意 `sub/add esp` 清 pending/flags、无法配对→manual；但 push-ecx dummy 过宽（高危）与配对不看栈序（潜在）。
- **H7** ✅：`branch` 先分流（`check_instruction:1201-1214`/`handle_control:2555-2697`）；间接 jmp→`IndirectJump`、未知目标→`UnknownTarget`、直接 call/indirect call 在 S1a 显式 manual（无落空）；import 未接（S1a 明确）。
- **H8** ✅：前置原型同源、`support.hpp` 全 inline、按 `(slot,arity)` 排序去重（guard 覆盖）；`functions.cpp` 单 TU `-fsyntax-only` exit 0。**L**：driver 层无 CTest 覆盖（见上表）。
- **H9** ✅（整标识符口径）：guard 只扫生成 C++（含注释），`comment_safe` 清洗；`functions.cpp`/`support.hpp` 实测 0 禁词；ABI 摘要用 `ecx_arg=`。子串注记见上表。
- **H10** ⚠：`class`/`form`/action 三列齐，按 `(reason,class,form)`+distinct func 统计；但 movsx 误判为 string。
- **H11** ✅：`no_ret`/`fallthrough_return`/`ret_value_undefined`/`extent_incomplete`/`ret_imm_conflict` 只进 notes；`ret` 无 EAX→`return {}`；无返回函数尾补 `return {}`。
- **会计**：manifest 5,550 行 = groups 5,550（0 缺/0 余）；manual.tsv 67,824 行 = 局部 67,483 + 整函数 341；逐组 `manual_spots` 与 manual 行数 0 mismatch、`reasons` 汇总 0 mismatch、无重复行/无孤儿行；合计 decoded 343,303 / lowered 213,417 / spots 67,483 / static 359,158；deficit 123 组 16,031 条、surplus 13 组 176 条，static vs decoded 两列可见（附录 B 对应）；notes 633/87/61/41/18 与报告一致。**口径提示**：`lowered_insns` 把结构跳过与“被 manual call 吞掉的 push”也算 lowered（上表两行）。
- **确定性/可编译**：独立重跑 driver 3 次到新目录，4 产物 sha256 与报告/`s1a-out-a` 完全一致（functions `2061d1…`、support `62ebe9…`、manifest `a6e58d…`、manual `fc81e8…`）；`c++ -std=c++20 -fsyntax-only -I … functions.cpp` exit 0、stderr 空；具名 CTest `1/1 Passed`。
- **静默错抽样（对 .lst）**：0x436BD0（循环+phi+test/jns+移位+cmp/jbe+wr32/返回）✅；0x401CB0（9 栈参+24h ret）✅；0x44B290（8/16 位 merge、高字节 `cl=bl`、栈参写/读别名）✅（其余 imul/变移位为显式 manual）；0x40A1C0（Eh prologue、`dx` 8/16 merge、未定义 EDX→phi spot）✅；0x453E20（Eh 帧、frame local、栈参 merge、call 丢弃 push）✅；0x401000（cmp/jb/jnz 融合、sar、xor 清零、pop 类）✅。未发现 lowering 后的值/控制流语义错；偏差都在 manual 占位与上述 push 类。
- **spot 对 .lst 交叉核对**：67,483 条局部 spot 中 15,202 条不在 IDA 列出的指令行（绝大多数是 IDA `COLLAPSED` 或 extent surplus 区；EA 仍来自 emitter 实际解码范围）；能对上的 mnemonic 差异仅为 `jnl/jge` 同义和 `rep movsd`/标签解析噪声；未见伪造 EA。

## 3. 实测变异（全部还原；源 sha256 与备份一致；收工 CTest 绿；`git diff --check` 干净）

1. `lower.cpp:126` `if (forbidden_identifier(token))` → `if (false && …)`：**红** `comment sanitize: no fldcw token…` / `no fnstcw token…` / `forbidden token in comment sanitize: fldcw`。已还原。
2. `render.cpp:116` 去掉 `rd8` 前的 `inline `：**红** `support: inline helper rd8(`。已还原。
3. `lower.cpp:2529` `assign_phis` 的 `add_spot(...)` 包进 `if (false)`（phi 边静默 `{}`）：**红** `phi edge: local manual status` / `records undefined_value` / `spot is a phi edge`。已还原。
4. `lower.cpp:2022-2030` 去掉 StackParam 8/16 位 merge（整体赋值）：**红** `stack arg merge: byte write merges into arg0`。已还原。
5. `lower.cpp:2612-2616` 删掉 `emit_fallthrough` 的 `goto`：**红** `cmp/jne: fallthrough edge jumps explicitly`。已还原。
6. **（守卫盲区）** `tables.cpp:28` `Cond::Ne`: `negate(flags.zf)` → `flags.zf`：CTest **绿**（见上表）。已还原。
7. **（覆盖盲区）** `tests/body_emit_gen.cpp:958-959` 删掉原型输出：driver exit 1 `prototype count mismatch: 0 vs 5550`，CTest **绿**。已还原。

## 4. S1b 建议（§9 清单需补）

1. **先修 push-ecx dummy + manual call 的 pending 语义**，再开 direct call/import（否则 0x40E710 这类调用会少实参；这是 S1b 的直接前提）。
2. **callee-saved save 配对要跨块/跨 call**：`pop_without_push` 中 ESI/EDI/EBX 共 4,511 条、`undefined_value phi` 中三者 1,080 条；§9.3 的“栈式配对”若只做同块或只靠 pending（§9.4 的 trivial 边），不够；请把“跨块保存对”列进 S1b 验收。
3. **把 `undefined_value phi`（1,750/956）单列进 S1b census**：save-pair 修完后重数；剩余 EAX/ECX/EDX（670）多为 partial-write 父值缺失（H2 合法），若 >20 再决定是否做子寄存器 liveness 或初始化策略。
4. **明确 `flag_cross_block`（228/137）与 `flag_unsupported_bit`（PF/AF，170/64）是否属“完整 flags”**；若不属，补进 §9.6 的 S1b/S2 清单，避免 >20 类无归属。
5. **`form_unsupported`（202/61，含 16 位 movzx/mov/cmp）与 `frame_slot_unknown`（1,138/161）**：前者 S1b 可顺手扩宽；后者在 BodyAbiFacts 全接线后重测再定，别让它以 >20 静默留到 S2。
6. `movsx` 重归类后重出 census（当前 143/62 被藏进 string）；`setcc/imul/not/rol` 按 §8.3 排，不塞进 S1b。
7. guard 补“jcc 极性/公式”断言；driver 层补“原型全在定义前且签名逐条一致”的检查（S1b 有直接调用后，顺序错会直接编译失败）。

## 5. 我认为对了的 3 件事

1. **账目可对**：5,550 组/原型/定义一一对应，manifest 与 manual 逐组、逐 reason 完全对得上；decoded/lowered/spots 与 static 缺口（123 组/16,031）全部显式可见；独立三跑 sha256 一致、syntax-only 0 warning。
2. **核心 lowering 的语义抽样正确**：循环 phi/边赋值、入口 phi、栈参顺序与宽度 merge、8/16 位/高字节合并、Eh 帧 prologue/epilogue、cmp/test→jcc 的 CF/ZF/SF/OF 公式与条件映射、`ret` 返回值，均与 .lst 一致；不可用值与 phi 边一律 manual+占位，没有无记录的 `{}` 兜底；生成文本无 guest 寄存器/EFLAGS/FENV/x87/SSE 状态与禁词。
3. **守卫大部分是真守卫**：5 个不同机制变异都实测红（注释清洗、support inline、phi 边 spot、栈参 merge、fallthrough goto）；CMake 只追加、未改 ir/decode/validator/body_abi/既有 tests；结构跳过/可编译/确定性这些 S1a 硬要求有独立复核证据。

## 6. S1a 是否可进入 S1b

**可进入 S1b（有条件）**：S1a 作为里程碑本身成立；但 S1b 的共同前提是先修 `push ecx` dummy 的误跳过（70 处、其中直接调用实参已在输出中丢失）与 manual call 的 pending 丢弃（或至少记账），并在 census 里补上 `undefined_value phi`/`flag_cross_block`/`flag_unsupported_bit`/`frame_slot_unknown` 的归属；否则 S1b 在接 direct call 时会把这些“S1a 的静默”固化成错误实参与错误统计。守卫补 jcc 极性断言后再进 S1b。
