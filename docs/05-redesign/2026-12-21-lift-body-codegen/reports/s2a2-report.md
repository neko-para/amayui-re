# age-engine body codegen — S2a 收口 + S2a-2 报告

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` §20；
最终主输出：`.tmp/age-codegen/generated/`（S2a-2 产物，已覆盖 21 件）。
**未 commit**；未改 ABI 数据 / manual-overrides / 组数据 / CMake；未改 validator 逻辑。

## 0. 结论

- **S2a 报告归因修正：done**。`.tmp/age-codegen/s2a-report.md:181` 已改为：多减的 1 条 local spot 是
  `0x4CF704 jns`（原 `SF=flag_prev_no_produce`）被 `adc edx, ebx @0x4CF702` 的 SF 解除阻塞；不是 imul。
  `-994` 总数不变。
- **守卫补全：done**。
  - 新增 `guard_s2a_validator_rejects`：对 Not/Imul/Adc/Movsx 合成字节 decode 后调用共享
    `validate_instruction`，断言被拒、诊断码为 `gen.op_unclassified`、文案保持
    `decoded instruction is not in the normalized op table`。
  - 新增 imul imm8 负数符号扩展（`6B C1 FF` / `6B C1 80`）。
  - 新增 Adc 的 SF/ZF/PF/OF 消费者断言（`jns` / `jz` / `jp` / `jo`，不只 CF）。
- **S2a-2 单操作数 imul：done**。实现 `imul r/m32`：隐式 `EDX:EAX = signed(EAX) * src`，
  CF/OF 按是否适合 32 位有符号积定义，ZF/SF/PF/AF undefined；读 EAX+src、写 EAX/EDX；
  内存源/EAX/EDX 别名在写回前取值；16/8 位形态保持 manual。
- **验收：done**。具名 `age-engine-body-emit`（及 ABI 相关具名）4/4 Passed；全量两次到
  `generated/` 与 `.verify/`，21 件哈希一致、`.verify` 已删除；16 part 逐个 syntax-only 16/16。
  报告本文件；guard 变异 6 项实测均红并已还原。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/lower.cpp`：
  - `check_instruction` 的 `Op::Imul` 增加 `operand_count == 1` 的 r/m32 门；16/8 位拒绝为
    `form_unsupported`（`imul source width` / `imul memory width`）。
  - `lower_instruction` 的 `Op::Imul` 增加单操作数分支：先读旧 EAX 与源（需要时物化为 flag
    temps），再计算 64-bit 有符号积，低 32 位写 EAX、高 32 位写 EDX；`store_info(FlagKind::Imul, …)`
    复用既有 CF/OF（`signed64(lhs)*signed64(rhs) != signed64(result)`）公式，ZF/SF/PF/AF 仍为
    undefined（写入但不在 defines）。
  - 单操作数分支的 temp 顺序：flag 消费者需要时 `lhs/rhs/result` 先物化，再算积；内存源/EAX/EDX
    别名都在写 EAX/EDX 之前取值。
- `apps/age-engine/src/codegen/ir.h`：更新 `Op::Imul` 注释（记录单操作数隐式形态；8/16 位仍 manual）。
- `apps/age-engine/src/codegen/decode.cpp`：更新 S2a mnemonics 注释（unsupported 示例改为 8/16 位
  imul，不再把单操作数列为不支持）。无行为变化。
- `apps/age-engine/tests/body_emit_guard.cpp`：
  - 新增 `guard_s2a_validator_rejects`（decode + `validate_instruction`）；
  - 扩展 `guard_s2a_ops`：imul imm8 负值、Adc SF/ZF/PF/OF 消费者、S2a-2 单操作数 imul 形状/
    别名/内存源/CF/OF/ZF 阻塞/16-bit+8-bit manual；
  - 增加 `codegen/decode.h`、`codegen/result.h`、`codegen/validator.h`、`age/contracts/diagnostic.h` 包含。
- `.tmp/age-codegen/s2a-report.md`：修正 §5 归因（adc 的 SF，不是 imul）。
- 未改：`validator.cpp`（逻辑保持 S2a 状态，仅守卫新增用例）、`tables.cpp`、`emit.h`、
  `body_emit_gen.cpp`、`CMakeLists.txt`、ABI 骨架 / overrides / 组数据。

## 2. S2a-2 口径

- 支持 `imul r/m32`（`F7 /5`）：
  - `EAX` 旧值 × 源（32-bit 有符号）；64-bit 有符号积写回：EAX = 低 32 位，EDX = 高 32 位。
  - CF = OF = `signed64(lhs) * signed64(rhs) != signed64(int32(result))`。
  - ZF/SF/PF/AF 为 undefined（`writes` 覆盖 5-bit 表，`defines = CF|OF`）；消费 ZF/SF/PF 走
    `flag_prev_no_produce` 阻塞（§15，不追溯）。
  - 读 EAX + 源，写 EAX/EDX；源为 EAX/EDX/内存时在写 EAX/EDX 前取值。
- 单操作数 16-bit（`66 F7 /5`）和 8-bit（`F6 /5`）保持 `form_unsupported` manual。
- 与 S2a 的 shared flag 扫描表一致：Adc 仍写 5 位跟踪 flags（AF 不在既有 5-bit 表内；无 AF 消费者）。

## 3. 构建与具名测试

```bash
cmake --build apps/age-engine/out --target \
  age_engine_body_emit_gen age_engine_body_emit_guard \
  age_engine_abi_liveness_guard age_engine_body_abi_guard age_engine_abi_prototype --parallel 4
ctest --test-dir apps/age-engine/out -R '^age-engine-(body-emit|abi-liveness|body-abi|abi-prototype)$' --output-on-failure
```

结果：**4/4 Passed**：`age-engine-abi-liveness`、`age-engine-body-abi`、`age-engine-abi-prototype`、
`age-engine-body-emit`。未跑全量 CTest / `pnpm test`。

## 4. 全量 5,550 产物（`generated/`）

```bash
.tmp/age-codegen/regenerate.sh
# 同参数第二跑到 .tmp/age-codegen/.verify/，逐件 cmp 后 rm -rf .verify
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
status_emitted_auto=1171
status_emitted_local_manual=4044
status_manual_function=335
manual_spots_local=71090
manual_rows=71425
output_parts=16
incompatible_calls=7728
whole_reason_decode_failed=2
whole_reason_frame_modified=98
whole_reason_frame_register_read=215
whole_reason_unsupported_control_flow=20
```

- 21 件 `generated/` 与 `.verify/` 逐字节相同；`.verify` 已删除。
- 16 个 part 逐个 `-fsyntax-only`：16/16 exit 0、stderr 0 字节。
- 注：`generated/` 现在是 S2a-2 产物；S2a 阶段的哈希表仍对应历史 `s2a-out-a|b`，见 `s2a-report.md`。

哈希（S2a-2，`generated` 与 `.verify` 相同）：

| 文件 | sha256 |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` |
| manifest.tsv | `f1d8db85022d8d600fdc14bdc8ef0cca278ed69fc26d950696a511a045cf3bbc` |
| manual.tsv | `2b240713df510f98b1985d6db35c596c6ade8dac4b9138daf684dab30afe1df6` |
| incompatible.tsv | `d38b844b7a5274ee37e2828903951f83b644a6cd35c2fae1af515f216a6d5042` |
| functions_00.cpp | `9285c48880b65a4a3a68685bfd86f55d37f1e086f2ea70ae284feaf2cd78b6c9` |
| functions_01.cpp | `172150b85c31caca1fdecde8f8be590e0ddb13ada6a7338d0c54e4b7bc1cc560` |
| functions_02.cpp | `5c5433adfda41cae97010ddeb5af1383ae3941c6f5e30edbe6596f873dbc58c0` |
| functions_03.cpp | `4e859afaf2c9538c93ff228a357c740aee6c6c0d620e2e159b67d233e6675e13` |
| functions_04.cpp | `ea00cdbd46687b78c27f0a17fbd4cc16516b955cdd33df4b68f9c97ac7ed46d5` |
| functions_05.cpp | `2c4c2e9091f750c5cbf05b53e6322c659c5f6af3d3fb5aa41dc3d973917f33c5` |
| functions_06.cpp | `358569b97e711e4d2dbcdafea95afad94712d66eddabd93122ad18fb036cfa6e` |
| functions_07.cpp | `e298b91719fa3496c359934b0974eb024a779d5cf305d55f3d85a2c384efeef1` |
| functions_08.cpp | `b83c0f23f36bb10200517dd1c5b2d508fd96515e7c9452a0c84a06428f60193c` |
| functions_09.cpp | `0e2e4985f48d74604d2123d5cee4efda8db0515d12bbb781aeb35cef606744c1` |
| functions_10.cpp | `40f14c91e56469fe8f9c1117ea22bb21af0f01e057c2106ed7bd70f40602f8eb` |
| functions_11.cpp | `7431b1db63445d759361afe96dabc87b08a42c5d973ec760fbb679004406c603` |
| functions_12.cpp | `7afb74b41695a301bb4cceba9f9cce1fca124eba422fca7290c7e6d03e25c9f9` |
| functions_13.cpp | `02a965083ab760af1ed880791a79eba502d9c2ba9fefbfa6bb8851d5cfa6ada5` |
| functions_14.cpp | `34b8a9bea70106639a99a2bc3fb0e41f592f4efcea3e92ab994c36638efc1939` |
| functions_15.cpp | `d0067315ba3c43e865335911db0941cc660dcccdf79a61698d6bfb3c2c9c7b3b` |

## 5. status / spot 前后（S2a → S2a-2）

基线：`.tmp/age-codegen/s2a-out-a/`（S2a 产物）；新：`.tmp/age-codegen/generated/`。

| 指标 / reason | S2a | S2a-2 | 变化 |
|---|---:|---:|---:|
| status emitted_auto | 1,158 | 1,171 | +13 |
| status emitted_local_manual | 4,057 | 4,044 | -13 |
| status manual_function | 335 | 335 | 0 |
| total local spots | 71,220 | 71,090 | -130 |
| manual rows（含 whole 335） | 71,555 | 71,425 | -130 |
| op_unsupported | 291 | 291 | 0 |
| form_unsupported | 233 | 103 | -130 |
| frame_slot_unknown | 1,157 | 1,157 | 0 |
| flag_prev_no_produce | 161 | 161 | 0 |
| flag_prev_not_adjacent | 68 | 68 | 0 |
| decoded insns | 343,303 | 343,303 | 0 |
| lowered insns | 216,050 | 216,180 | +130 |

### 单操作数 imul 前后

| imul 残留（local spots） | S2a | S2a-2 |
|---|---:|---:|
| 单操作数 `imul(r32)` | 122 | 0 |
| 单操作数 `imul(m_ebp32)` | 8 | 0 |
| 16-bit `imul(r16,r16)` | 6 | 6 |
| `frame_slot_unknown`（2-op `imul(r32,m_ebp32)`） | 1 | 1 |
| **imul 合计** | **137** | **7** |

单操作数 imul 130 → 0；imul 合计 137 → 7（剩余 6 条 16-bit + 1 条既有 frame_slot_unknown）。
local spots 净减 130、lowered 净增 130。

## 6. 生成样例

- **单操作数 imul** — `.tmp/age-codegen/generated/functions_00.cpp:12020-12025`
  （`guest_fn_004071D0`）：
  `ecx = rt::rd32(...); ecx = (ecx * ebx); eax = 0x68db8badu;`
  `std::int64_t t11 = static_cast<std::int64_t>(static_cast<std::int32_t>(eax)) * static_cast<std::int64_t>(static_cast<std::int32_t>(ecx));`
  `eax = static_cast<std::uint32_t>(static_cast<std::uint64_t>(t11) & 0xffffffffu);`
  `edx = static_cast<std::uint32_t>(static_cast<std::uint64_t>(t11) >> 0x00000020u);`
- **imul imm8 负值**（守卫合成例）：`6B C1 FF` → `eax = (ecx * 0xffffffffu);`；
  `6B C1 80` → `eax = (ecx * 0xffffff80u);`
- **Adc SF/ZF/PF/OF 消费者**（守卫合成例，`sub; adc; jcc`）：
  `if (!(((t2 & 0x80000000u) != 0x00000000u))) {`（jns）、
  `if (t2 == 0x00000000u) {`（jz）、
  `if (... parity of t2 ...) {`（jp）、
  `if ((((t2 ^ t4) & (t3 ^ t4)) & 0x80000000u) != 0x00000000u) {`（jo）。
- **validator 显式拒绝**（守卫合成例）：`decode_instruction` 产出 Op::Not/Imul/Adc/Movsx 后，
  `validate_instruction` 返回 false，诊断 `gen.op_unclassified`，文案
  `[0x00401000] decoded instruction is not in the normalized op table`。

## 7. 守卫变异实测（6 项，全部红、已还原）

每次改源→构建 `age_engine_body_emit_guard`→运行→用 `.tmp/age-codegen/mutation-backup-s2a2/`
备份还原并校验哈希；最后重建并 `all checks passed`。

| 变异 | 结果 | 失败读数 |
|---|---|---|
| validator 四 Op 改为 `direct(); break;`（接受） | exit 1 | 12 failed（四 Op 的 must reject/code/text） |
| validator 只去掉 `case Op::Not`（退化 default） | exit 1 | 2 failed（not code=gen.form_unsupported、text） |
| 单操作数 imul 高 32 位移位 `0x20`→`0x10` | exit 1 | 1 failed（low/high half shape） |
| Imul `defines=kFlagAll`（把 ZF 当已定义） | exit 1 | 2 failed（2-op `s2a imul zf` + 1-op `s2a2 imul1 zf`） |
| 3-op imul imm 掩码 `& 0xff`（负 imm8 变零扩展） | exit 1 | 3 failed（imm8 -1 / 0x80 / imm32） |
| Adc 去掉 `set_zsp()`（不写 SF/ZF/PF） | exit 1 | 9 failed（adc sf/zf/pf 的 auto/spot/condition） |

还原后源哈希：`lower.cpp = 78de12a1…a64eef3`、`validator.cpp = f80b7ac4…619db594`；
`body_emit_guard.cpp = 0e90133d…a82b6590`。

## 8. 没做 / 待裁决

- 8/16-bit 单操作数 imul、16-bit `imul(r16,r16)`、2-op `frame_slot_unknown` 保持 manual（数量见 §5）；
  `movsx` r16 目的形态仍保持 manual。
- `MOVSXD` / `CMOV*` 未加入（沿用 S2a）。
- AF/DF 不在既有 5-bit 扫描表内；未新增（Adc 的 AF 无消费者）。
- 未改 validator 逻辑 / ABI 数据 / cmake / overrides / 组数据；未跑全量 CTest；未 commit。
- 按 §19：主输出 `generated/`（S2a-2）；`.verify/` 已删除；`s2a-out-a|b` 为历史对照。
