# age-engine body codegen — S2a 报告（decode 增 Op + lowering）

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` §18（S2a）；
按 §19 最终主输出为 `.tmp/age-codegen/generated/`。**未 commit**；未改 ABI 骨架 / manual-overrides /
组数据 / CMake（`CMakeLists.txt` 仍只有 S1a 的 emit 块）；未改 `emit.h` / `body_emit_gen.cpp`。

## 0. 结论

- **decode 增 4 个 Op：done**。`ir.h` 末尾追加 `Not / Imul / Adc / Movsx`（既有值不动）；`map_op` 映射
  Zydis `NOT / IMUL / ADC / MOVSX`；`op_name` 返回对应名。`MOVSXD / CMOV*` 未加，保持 Unclassified/manual。
- **validator 显式拒绝：done**。四个新 Op 与 `Op::Unclassified` 共用同一拒绝分支（同 `kDiagCodeOpUnclassified`、
  同一文案）；统一分类器 / ABI 路径的既有分类不变。与 decode/validator 相关的具名守卫全绿（见 §3）。
- **emitter lowering：done**。Not（r/m8/16/32）、Movsx（8/16→32）、Imul（32-bit 2/3-operand，imm8/imm32）、
  Adc（32-bit r/m,reg 与 r/m,imm，读 CF）。不支持的形态显式 manual（`form_unsupported` 或具体 form reason）。
- **flags：done**。Imul 写 CF/OF、ZF/SF/PF/AF undefined（未定义位阻塞）；Adc 读并写 CF（按 §15 最近写入者扫描）、
  写 5 个被跟踪的算术 flags；Not/Movsx 不写 flags，可被扫描跳过。
- **全量：done**。5,550 组输出到 `generated/`；确定性第二跑写 `.tmp/age-codegen/.verify/` 比对后删除；
  21 件两跑同哈希；16 个 part 逐个 `-fsyntax-only` 16/16 exit 0、0 warning。
- **守卫：done**。新增 S2a 合成用例；3 个变异实测均红、已还原（§7）。

## 1. 改动文件

- `apps/age-engine/src/codegen/ir.h`：`Op` 末尾追加 `Not / Imul / Adc / Movsx`（注释说明语义边界）。
- `apps/age-engine/src/codegen/decode.cpp`：`map_op` 增加 `ZYDIS_MNEMONIC_NOT / IMUL / ADC / MOVSX`。
- `apps/age-engine/src/codegen/ir.cpp`：`op_name` 增加 `not / imul / adc / movsx`。
- `apps/age-engine/src/codegen/validator.cpp`：`classify_union_instruction_impl` 中四个新 Op 与
  `Op::Unclassified` 同分支显式拒绝（`kDiagCodeOpUnclassified`，原文案
  `"decoded instruction is not in the normalized op table"`）。未改其它 Op 分支。
- `apps/age-engine/src/codegen/emit/tables.cpp`：`op_supported` 加入四个新 Op。
- `apps/age-engine/src/codegen/emit/lower.cpp`：
  - `FlagKind` 增加 `Imul / Adc`；`bits_for` 增加 Imul（有符号 64-bit 积比较）与 Adc（带 CF 的 CF/OF/ZSP）；
    `bit_components` / `meta_for_insn` / `flag_effect_for` / `analyze_flags` 同步；
  - `check_instruction` 增加 Not / Movsx / Imul / Adc 形态门；
  - `lower_instruction` 增加 Not / Movsx / Imul，Adc 并入 Add/Sub/... 的二元组（与 Sbb 共用 CF 计划）；
  - Sbb/Adc 的 CF 计划改为同一 `if (op == Sbb || op == Adc)` 消费者分支；`sbb_cf_from_plan` 更名
    `cf_from_plan`；
  - flag 扫描的无作用力指令名单显式加入 `Not / Movsx`。
- `apps/age-engine/tests/body_emit_guard.cpp`：更新旧 `guard_movsx_class`（旧期望是 `op_unsupported`，现改为
  lowering 形状 + r16 目的形态仍 manual）；新增 `guard_s2a_ops`（见 §7）。
- 未改：`CMakeLists.txt`（保持 S1a 的 emit 块）、`tests/body_emit_gen.cpp`、`emit/emit.h`、`abi/*`、
  `.tmp/age-abi-all/*`。

## 2. 实现口径

### 2.1 Op / validator

- 新枚举值追加在 `Rol` 之后，既有枚举数值不变。
- 旧 `Unclassified` 的四个 mnemonic 之前先走同一组前缀/编码检查；映射后仍走同一组前缀检查，
  到达 switch 时与新 case 共用 `kDiagCodeOpUnclassified`，因此对含这些指令函数的分类结果/诊断码/文案不变。
- `MOVSXD` / `CMOV*` 不在 `map_op`，保持 Unclassified（`op_unsupported`）。

### 2.2 支持形态（其余一律显式 manual）

| Op | 支持形态 | flags |
|---|---|---|
| `Not` | r/m8、r/m16、r/m32 | 不写 |
| `Movsx` | `r32, r/m8`、`r32, r/m16` | 不写 |
| `Imul` | `r32, r/m32`；`r32, r/m32, imm8/imm32` | 写 CF/OF；ZF/SF/PF/AF undefined |
| `Adc` | `r/m32, reg32`；`r/m32, imm8/imm32` | 读 CF；写 5 个被跟踪算术 flags |

- `Imul` 的 CF/OF = `static_cast<int64_t>(int32(lhs)) * static_cast<int64_t>(int32(rhs)) !=
  static_cast<int64_t>(int32(result))`，用 64-bit 有符号积比较，不产生有符号溢出 UB。
- `Adc` 的 CF 通过 §15 扫描从前一个 CF 写入者取表达式（与 Sbb 同一路径）；无 CF 写入者/被
  label 或非 fallthrough 边界打断 → `flag_prev_*` manual。
- `Adc` 的 CF 输出公式 `((result < lhs) || (cf_in && (result == lhs)))`，OF 用
  `(((lhs ^ result) & (rhs ^ result)) & sign)`，与 Add/Sbb 风格一致；ZSP 用结果。
- 未定义位：`Imul` 的 `writes = kFlagAll`（5-bit 跟踪表）但 `defines = CF|OF`；消费 ZF/SF/PF 时走
  `flag_prev_no_produce`（§15 不往前追溯）。
- 既有 emitter 的 flag 扫描只建模 5 位 `CF/ZF/SF/OF/PF`（无 AF/DF 位）；`Adc` 的 AF 因此不在扫描表内，
  与既有 add/sub 等指令一致，本轮不新增 AF bit。
- 不支持形态示例：`imul` 单操作数隐式 EDX:EAX、16-bit `imul`/`adc`、`movsx` 到 r16、锁前缀
  `not`（atomic manual）等，均出 `// MANUAL @<ea>` 与 manual.tsv 行。

## 3. 构建与具名测试

```bash
cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard \
  age_engine_abi_liveness_guard age_engine_body_abi_guard age_engine_abi_prototype --parallel 4
ctest --test-dir out -R '^age-engine-(body-emit|abi-liveness|body-abi|abi-prototype)$' --output-on-failure
```

结果（最后一次，最终源）：**4/4 Passed**：
`age-engine-abi-liveness`、`age-engine-body-abi`、`age-engine-abi-prototype`、`age-engine-body-emit`。
⛔ 未跑全量 CTest / `pnpm test`（AGENTS.md §18）。

## 4. 全量 5,550 产物（`generated/`）

> 本节是 **S2a 阶段**产物；S2a-2 后 `generated/` 已被 `s2a2-report.md` 的产物覆盖，
> 本节哈希对应历史对照 `s2a-out-a|b`。

```bash
.tmp/age-codegen/regenerate.sh
# 确定性第二跑到 .tmp/age-codegen/.verify/（同参数），逐件 cmp 后 rm -rf .verify
apps/age-engine/out/bin/age_engine_body_emit_gen \
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE .tmp/age-abi-all/groups.tsv \
  .tmp/age-codegen/.verify .tmp/age-abi-all/manual-overrides.tsv \
  .tmp/age-abi-all/group-ranges.tsv
for f in .tmp/age-codegen/generated/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/generated "$f"
done
```

stdout（`generated` 与 `.verify` 相同）：

```
input_rows=5550
status_emitted_auto=1158
status_emitted_local_manual=4057
status_manual_function=335
manual_spots_local=71220
manual_rows=71555
output_parts=16
incompatible_calls=7728
whole_reason_decode_failed=2
whole_reason_frame_modified=98
whole_reason_frame_register_read=215
whole_reason_unsupported_control_flow=20
```

- 21 件两跑逐字节相同；`.verify` 已删除。
- `generated/` 与历史 `s2a-out-a/` 逐件相同（`s2a-out-a|b` 保留为历史对照，不作为主输出）。
- 16 个 part `-fsyntax-only` 16/16 exit 0、stderr 0 字节（Apple clang，arm64）。

哈希（`generated` 与 `.verify` 相同）：

| 文件 | sha256 |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` |
| manifest.tsv | `020501938d8a4b79e48267aab1d77790898d7bdc80e7dbc98ceb780cf9b05110` |
| manual.tsv | `763a0e329c4b157affe74dc3c09ed01f4b4d1ccc7d22dc722d68eb3f1ec7857c` |
| incompatible.tsv | `d38b844b7a5274ee37e2828903951f83b644a6cd35c2fae1af515f216a6d5042` |
| functions_00.cpp | `8f33d64c1c24fdec94ac8c96228bf0d628c647770ace68381f40e4c30a702dd0` |
| functions_01.cpp | `eb2f78a46cd2fe670c5bc89d266f488d4f33d680d88f52a3de3e85ee41126542` |
| functions_02.cpp | `f8252e07fe1f239377b849b84bb5bbb3e09265391abead7a42ae32b6751bdf0a` |
| functions_03.cpp | `4e859afaf2c9538c93ff228a357c740aee6c6c0d620e2e159b67d233e6675e13` |
| functions_04.cpp | `801b28b849abebc3262b84188a1614393ecc492a34b0b25b6c6da18ac6ab7233` |
| functions_05.cpp | `e0d54f3e0f0b84ec2006b887806fce787ea216848ae5707202e2bdfced87672c` |
| functions_06.cpp | `2dab131819baa596efc0f78d3f971d240906ede5b9e5c3e534921d475336e6a6` |
| functions_07.cpp | `194e88d1fec3ac95c71ebb3504ae49c112a95525c39c45579d9ac13c5d004e47` |
| functions_08.cpp | `166160f5a9ef3b93a8d03dbff5fb6eb839f7651d5b65dee3c490300e642161fc` |
| functions_09.cpp | `21813484720257baba7e29dc78f615501c1f9b7b3d105d96eaf0b959a3672fc4` |
| functions_10.cpp | `2bc0677f099307cc3f0c7e7355c3432ae62c32c343ed3631ebd7d357a9c552fc` |
| functions_11.cpp | `77f663463f5ee7dda226ec794a20f4f8a623f1f9ddf97bdd27219575f6685e03` |
| functions_12.cpp | `7afb74b41695a301bb4cceba9f9cce1fca124eba422fca7290c7e6d03e25c9f9` |
| functions_13.cpp | `02a965083ab760af1ed880791a79eba502d9c2ba9fefbfa6bb8851d5cfa6ada5` |
| functions_14.cpp | `34b8a9bea70106639a99a2bc3fb0e41f592f4efcea3e92ab994c36638efc1939` |
| functions_15.cpp | `d0067315ba3c43e865335911db0941cc660dcccdf79a61698d6bfb3c2c9c7b3b` |

## 5. 新 Op 前后 spot 对比

对比基线：S1b 收口产物 `.tmp/age-codegen/s1b-fix2-out-a/`（未变）；新产物 `.tmp/age-codegen/generated/`。

| mnemonic | 前（`op_unsupported`） | 后（仍为 manual） | 说明 |
|---|---:|---:|---|
| adc | 55 | 0 | 全部本地 lowering；无 CF 写入者的形态会按 §15 manual（本轮实测 0 残留） |
| not | 64 | 0 | 全部 lowering |
| movsx | 143 | 2 | 2 条 `form_unsupported`，形态 `movsx(r16,m_ebp8)`（目的 r16，不支持） |
| imul | 870 | 137 | 136 `form_unsupported` + 1 `frame_slot_unknown` |
| 合计 | 1,132 | 139 | 本地新 op spot 净减 993 |

`imul` 剩余 137 条拆分：

- `form_unsupported` 136：`imul(r32)` 122（单操作数、隐式 EDX:EAX）、`imul(m_ebp32)` 8（单操作数、
  隐式 EDX:EAX）、`imul(r16,r16)` 6（16-bit 目的形态）。
- `frame_slot_unknown` 1：`imul(r32,m_ebp32)`，无标准帧下的 EBP 内存源（与既有栈内存口径一致）。

全量 spot / reason 变化（local）：

| 指标 / reason | 前 | 后 | 变化 |
|---|---:|---:|---:|
| total local spots | 72,214 | 71,220 | -994 |
| manual rows（含 whole 335） | 72,549 | 71,555 | -994 |
| op_unsupported | 1,423 | 291 | -1,132 |
| form_unsupported | 95 | 233 | +138 |
| frame_slot_unknown | 1,156 | 1,157 | +1 |
| flag_prev_no_produce | 162 | 161 | -1 |
| flag_prev_not_adjacent | 68 | 68 | 0 |
| flag_label_between | 127 | 127 | 0 |

- 剩余 `op_unsupported` 291 = 其它未纳入本轮的 mnemonic（如 ror 95、movsd 76、xchg 65、shld 15 等），
  不在 S2a 范围。
- total local spots -994 = 新 op 净减 993 + 1 个被 `adc edx, ebx @0x4CF702` 的 SF 解除阻塞的 `0x4CF704 jns`
  （detail 原为 `SF=flag_prev_no_produce`；不是 imul 造成的）。
- `incompatible.tsv` 仍为 7,728 行且哈希不变（S2a 不改 call 门）。

### status 分布（前后）

| status | 前组数 | 后组数 |
|---|---:|---:|
| emitted_auto | 1,107 | 1,158 |
| emitted_local_manual | 4,108 | 4,057 |
| manual_function | 335 | 335 |
| 合计 | 5,550 | 5,550 |

decoded insns 总数 343,303 不变；lowered insns 215,056 → 216,050（+994）。

## 6. 生成样例（`generated/`）

- **Imul** — `functions_00.cpp:1032`（`guest_fn_004017F0`）：
  `ecx = (ecx * eax);`（2-operand 32-bit 直接 lowering）
- **Adc** — `functions_00.cpp:2913`（`guest_fn_00402390`）：
  上一行 `std::uint32_t t7 = (t6 + rt::rd32(rt::frame_base() + 0xffffffecu));` 产出 CF；
  `edx = (edx + rt::rd32(rt::frame_base() + 0xfffffff0u) + ((t7 < t6) ? 0x00000001u : 0x00000000u));`
- **Movsx** — `functions_02.cpp:6573`（`guest_fn_00428E00`）：
  `eax = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(((ecx & 0x000000ffu) & 0x000000ffu))));`
- **Not** — `functions_00.cpp:4470`（`guest_fn_00402DA0`）：
  `eax = (~eax);`

注：全量语料里没有走到「Imul CF/OF 被消费者使用」的本地 lowering 路径，因此产物中没有
`static_cast<std::int64_t>`；该路径由合成守卫 `guard_s2a_ops` 的 jb/jo 用例覆盖（§7）。

## 7. 守卫与变异实测

- `body_emit_guard.cpp`：
  - `guard_movsx_class` 更新：合法 `movsx eax, cl` 现在 auto 且有 `int8_t` 形态；`movsx ax, cl` 仍
    `form_unsupported` 且 class=gp（不是 string）。
  - 新增 `guard_s2a_ops`：Not r32/r8、Not flag-pure（`cmp; not; jz`）、lock not manual；
    Movsx 8/16 形状、Movsx flag-pure、r16 目的 manual；Imul 2-op、3-op imm8/imm32、CF（jb）与
    OF（jo）消费者、ZF undefined 阻塞、单操作数 manual；Adc 读 CF（sub→adc，含 imm 形式）、
    Adc CF 输出被 jb 消费、无 CF 写入者 manual、16-bit manual。
  - 所有用例继续走 forbidden-token 扫描与 MANUAL 注释覆盖检查。
- 变异（每次改源→构建 guard→运行→还原；**全部还原并校验哈希**；还原后 guard 绿）：

| 变异 | 结果 | 失败读数 |
|---|---|---|
| Splitting Imul case 使 `defines = kFlagAll`（把 Imul ZF 当已定义） | exit 1 | 1 failed：`s2a imul zf undefined: detail names ZF` |
| 删去 Adc 的 CF 消费者计划（`analyze_flags` 中 `op==Sbb||Adc` 改回只 Sbb） | exit 1 | 10 failed（adc reads cf / imm / writes cf / no cf） |
| Splitting Imul case 使 `defines = kFlagCf`（把 Imul OF 当未定义） | exit 1 | 3 failed（`s2a imul of` auto/no manual/jo condition） |

变异前/还原后 `lower.cpp` sha256 均为
`da201f1f0cc82695876d4dda5b50c9d0c16fd3e1083a6545a0d5cf8eb2034069`；还原后
`age_engine_body_emit_guard` 重新构建并输出 `all checks passed`。

## 8. 没做 / 待裁决

- `MOVSXD` / `CMOV*` 未加入（按 §18；仍 Unclassified/manual）。
- `imul` 单操作数隐式 EDX:EAX、16-bit `imul`；`adc` 8/16-bit；`movsx` r16 目的形态：本轮均保持显式 manual
  （数量见 §5），不做猜测性 lowering。
- 既有 `AF/DF` 不在 §15 5-bit 扫描表内；本轮未新增 AF 位/消费者（与既有 add/sub 口径一致）。
- 未改 ABI 骨架 / manual-overrides / 组数据 / CMake；未跑全量 CTest；未 commit。
- 按 §19，最终主产物只在 `.tmp/age-codegen/generated/`；`.tmp/age-codegen/.verify/` 比对后已删除；
  `s2a-out-a|b` 仅作历史对照保留。
