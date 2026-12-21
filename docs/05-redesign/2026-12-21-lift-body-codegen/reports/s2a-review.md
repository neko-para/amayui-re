# S2a 变更复审（decode 增 Op + lowering）

日期：2026-12-21（Asia/Shanghai）。复审：非实现者；只读产品代码，临时变异已全部还原（源哈希还原并重建）。
对象：`s2a-report.md`、`.tmp/age-codegen/generated/`（21 件）、`ir.h/decode.cpp/ir.cpp/validator.cpp/emit/{tables.cpp,lower.cpp}`、`tests/body_emit_guard.cpp`。

**结论：放行（0 阻断）。** 代码/产物可视为 S2a 完成；有 1 处报告归因错误、2 处守卫覆盖缺口、1 项 >20 残量需后续明确立项（均非本轮代码缺陷）。

## 1 发现（按严重度）

| 严重度 | 文件:行 | 问题 | 判据/证据 | 建议 |
|---|---|---|---|---|
| P2 文档 | `.tmp/age-codegen/s2a-report.md:181` | 把 local spots 多减的 1 条归因于 imul | 被移除的 spot 是 `jns @0x4CF704`（detail `SF=flag_prev_no_produce`）；其前驱是 `adc edx, ebx @0x4CF702`，再前有 `adc ecx, esi @0x4CF6F4`（`.lst:336232-336240`）。已核 `generated/functions_11.cpp:12664-12686`：`adc ecx, esi` 与 `adc` 结果 `t44` 的 SF 已被 `jns` 正确消费（`(t44 & 0x80000000u)`）。imul 只定义 CF/OF，不能解除 SF 消费者 | 报告该句改为「+1 个被 adc 解除阻塞的 SF 消费者」；数字 -994 本身正确 |
| P2 守卫 | `validator.cpp:1797-1806`；`tests/body_emit_guard.cpp:873` | §18.1「四新 Op 显式拒绝」无任何具名守卫 | 实测变异：把四 Op 分支改为 `direct(); break;`（validator 接受），4 条具名 ctest 仍 4/4 绿；只去掉 `case Op::Not`（退化到 default 的 `form_unsupported`）也 4/4 绿。现有测试无一处断言 `kDiagCodeOpUnclassified`/该组诊断 | 补一条合成 ABI/分类守卫（或扩展 `guard_s2a_ops` 走分类器）：含 Not/Imul/Adc/Movsx 的函数必须被 `gen.op_unclassified` 拒绝；否则将来此处静默变化无人红 |
| P2 守卫 | `body_emit_guard.cpp:969-973,1026-1051` | 新 Op 守卫覆盖不全：imm8 用例只用 +2，没真正测符号扩展；Adc 只断言 CF 消费，未断言 SF/ZF/PF/OF 消费者 | `6B C1 FF`/`6B C1 80` 实测分别产出 `(ecx * 0xffffffffu)`/`(ecx * 0xffffff80u)`（正确）；`jns` 真实恢复案例见上。当前守卫无法发现「imm8 被零扩展」或「Adc ZSP 写错」 | 加负 imm8 用例与 `adc; jns`/`jz`/`jo` 之一（成本低） |
| P1 后续 | `generated/manual.tsv`；`s2a-report.md:157-163` | >20 残量未给出明确下一阶段归属 | imul 残 137 = 单操作数隐式 EDX:EAX 130（`imul(r32)` 122 + `imul(m_ebp32)` 8）+ 16-bit `imul(r16,r16)` 6 + `frame_slot_unknown` 1。单操作数 130 > 用户阈值 20；§18 本轮只授权 common 32-bit 2/3-op，故非违约，但应在下一步明确处理 | 立项（S2a 跟进或 S2b）实现单操作数 imul 的 EDX:EAX + CF/OF；16-bit 6 与 movsx r16 2 ≤20 可继续 manual。报告/摘要把 137 拆成 130+6+1 更清楚 |

**非问题（已核）**：`CMakeLists.txt` 工作树差异仅为 S1a 的 emit 块（`git diff apps/age-engine/CMakeLists.txt`），S2a 未改 CMake；未 commit（HEAD 仍 `75e5b935`）；改动范围仅允许的 7 个文件。

## 2 逐项核查（关键证据）

- **decode/IR 兼容**：`ir.h:271,275,278,281` 只在 `Rol` 后追加 `Not/Imul/Adc/Movsx`，旧枚举值未动；`decode.cpp:262-265` 只加 4 个 mnemonic（`MOVSXD`/`CMOV` 未加，`map_condition` 仍仅 Jcc、`map_setcc_condition` 仅 Setcc）；`ir.cpp:42-45` op_name 齐。四 Op 经 `map_flow` 均落默认 `FlowClass::None`（其 Zydis category 非控制流）；合成函数均 `emitted_auto` 亦印证。`DecodedInsn` gpr masks 由 Zydis operand actions 通用生成，fp_or_vector=false（gp），合理。
- **validator 行为不变**：四 Op 与 `Op::Unclassified` 共用同一 `kDiagCodeOpUnclassified` 分支与原文案（`validator.cpp:1797-1806`）；switch 前的公共前缀/宽度门（`:690-743`）不因 Op 改变，16-bit adc/movsx、lock not 等仍先在公共门拒绝。独立复核 `generated/functions.hpp` sha256=`12b790…3c9b` 与 `s1b-fix2-out-a` 相同；`support.hpp`、`incompatible.tsv` 亦逐字节相同；manifest 5,550 行的 ecx/edx/stack_offsets/cleanup/ret_imm/abi_source 列与基线全同（仅 status/reasons/lowered_insns 等局部计数变化）。具名 `abi-liveness`、`body-abi`、`abi-prototype` 在最终源上均 Passed。
- **lowering 语义**：`Not`（`lower.cpp:1835`）、`Movsx`（`:1898`）、`Adc`（`:1943`，宽 32 门 `:1955-1961`）、`Imul`（`:2027`，2/3-op + imm8/32 门 `:2049-2056`）。`bits_for` Imul 64-bit 有符号积比较 `:2552`、Adc CF/OF `:2464`；`bit_components` `:2705,:2745`；`flag_effect_for` Imul `writes=kFlagAll,defines=CF|OF` `:2815`；Adc 读 CF 扫描与 Sbb 共用 `:3020`、写 flags `:2791`；Not/Movsx 无 flags `:2824`。真实样本独立核对：`0x4018A9 imul ecx,eax`→`functions_00.cpp:1032 ecx=(ecx*eax);`；`0x402466 add; 0x402469 adc edx,[ebp-14+4]`→`functions_00.cpp:2911-2913`（CF 为 `(t7<t6)`，地址偏移正确）；`0x402E3E add; 0x402E48 adc esi`→同文件 `4459-4464`；`0x40B105 movsx edx,word ptr [eax+esi*4]`→`functions_00.cpp:19653`（`int16_t`）；`0x402E52 not eax`→`eax=(~eax);`（`functions_00.cpp:4470`）；r16 目的 `0x40CC21/26`→`MANUAL … movsx: form_unsupported`（`functions_00.cpp:23701-23704`）。单操作数 imul、16-bit imul、adc 8/16、movsx r16 均落在 `form_unsupported`，未猜测。
- **产物/范围/禁词**：21 件与 `s2a-out-a|b` 逐字节一致、与报告哈希表 21/21 一致；16 part 逐个 `c++ -std=c++20 -fsyntax-only` 全 exit 0、0 warning；`functions_*.cpp/support.hpp/functions.hpp` 独立扫描 `cf/zf/sf/of/pf/af`、`eflags/fenv/…`、`vN`、`r_e*`、`f_*` 均 0 命中。manual.tsv 基线→新：移除 994（imul 733、movsx 141、not 64、adc 55、jns 1）、新增 0、139 行仅 reason/detail 变化（op_unsupported→form_unsupported/frame_slot_unknown）；manual/incompatible/manifest 表头未变，incompatible 仍 7,728 行且哈希不变。新 Op spot 前后：adc 55→0、not 64→0、movsx 143→2、imul 870→137（合计 1,132→139），全部与报告一致。

## 3 实测变异（构建 `age_engine_body_emit_guard`，跑 `ctest -R '^age-engine-body-emit$'` / 直跑 guard）

1. Imul `defines=kFlagAll`（`lower.cpp:2815`）：**红**，1 failed（`s2a imul zf undefined: detail names ZF`），与报告一致。
2. 删 Adc CF 计划（`lower.cpp:3020` 改仅 Sbb）：**红**，10 failed（adc reads cf/imm/writes cf/no cf），与报告一致。
3. Imul `defines=kFlagCf`（`lower.cpp:2816`）：**红**，3 failed（`s2a imul of`），与报告一致。
4. **新** Movsx `int8_t`→`uint8_t`（`lower.cpp:1903`）：**红**，3 failed（movsx class / s2a movsx8 / flag pure）。
5. **新** validator 四 Op 改为接受（`validator.cpp:1801-1806`）：**未红**，4/4 具名 ctest 全绿（见 P2 守卫缺口）。

全部还原：`lower.cpp` sha256=`da201f1f…2034069`、`validator.cpp`=`f80b7ac4…619db594`，重建后具名 4 条再次 4/4 Passed；`git diff --check` 无异常（仅原有未提交变更）。

## 4 我认为对了的 3 件事

1. **decode/IR 的边界控制对了**：只在末尾加 4 个 Op、只加 4 个 mnemonic、validator 同分支拒绝；`functions.hpp`/`incompatible.tsv` 与基线同哈希，说明没有顺带改 ABI/分类路径。
2. **lowering 的核心语义对了**：Imul 用 int64 有符号积判 CF/OF 且 ZF/SF/PF 未定义会阻塞；Adc 的 CF 最近写入者扫描、CF/OF 公式及 SF 消费者（真实 `jns`）都正确；Not/Movsx 无 flags 副作用、位宽/部分写合并正确；不支持的形态全部显式 manual。
3. **产物与账目对了**：新 Op 前后 spot 数、status 分布、994 条移除、21 件哈希、16 part syntax-only、禁词/无 vN/无 flag 变量均经独立复核通过；工作范围未越界、未 commit。

## 5 是否放行 + 必修清单 + 下一步

- **放行：是（可宣布 S2a 完成）。** 代码与 `generated/` 无阻断项。
- **必修（阻断）：无。**
- **同轮建议（非阻断，文档/守卫）**：① 修正 `s2a-report.md:181` 的 imul 归因（改 adc，1 句）；② 补 validator 四 Op 显式拒绝的诊断守卫（当前接受变异不红）；③ 补负 imm8 与 `adc; jns/jz` 等 ZSP/OF 消费者用例（行为已实测正确，仅补护栏）。
- **下一步**：单操作数 imul（130 条 >20）应明确安排实现或书面降级理由（§18 本轮只授权 2/3-op，所以不阻断本轮）；16-bit imul 6、movsx r16 2 保持 manual 即可。AF/DF 不在 5-bit 表内目前安全（无消费者读 AF，DF 仅 string 类且该类 manual）；若将来 op 读取 AF 再扩表。后续按计划推进 S2b（x87 / 间接调用）与 S1c；ABI 数据/尾跳继承单沿用 `abi-data-followups.md`。
