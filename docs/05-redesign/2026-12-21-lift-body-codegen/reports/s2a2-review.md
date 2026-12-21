# S2a 收口 + S2a-2 定向复审

日期：2026-12-21（Asia/Shanghai）。复审：非实现者；临时变异已全部还原并重建校验。
对象：`s2a2-report.md`、§20、`.tmp/age-codegen/generated/`（21 件）、`lower.cpp`/`body_emit_guard.cpp` 变更。

**结论：放行（0 阻断）。** 未发现新的静默错；S2a 收口项与 S2a-2 单操作数 imul 均可进入下一阶段。

## 1 核对结果

| 项 | 结论 | 证据 |
|---|---|---|
| 报告归因已改 | ✅ | `s2a-report.md:180-181` 已改为被 `adc edx, ebx @0x4CF702` 的 SF 解除阻塞的 `0x4CF704 jns`；`-994` 不变。复核该 jns 的生成体 `functions_11.cpp:12664-12686` 为 `adc` 结果 `t44` 的符号位判断，正确 |
| validator 拒绝守卫真能红 | ✅ | `guard_s2a_validator_rejects`（`body_emit_guard.cpp:1233`）对四 Op decode 后调 `validate_instruction`，断言 `gen.op_unclassified` + 原文案。实测：四 Op 改接受 → exit 1、12 failed；只去 `case Op::Not` → exit 1、2 failed（`gen.form_unsupported`） |
| imul 负 imm8 | ✅ | 守卫含 `6B C1 FF`→`0xffffffffu`、`6B C1 80`→`0xffffff80u`（`body_emit_guard.cpp:981-1000`）；实跑通过 |
| Adc SF/ZF/PF/OF 消费者 | ✅ | 守卫含 `jns`/`jz`/`jp`/`jo` 四例（`:1179-1218`），分别断言符号位、零、奇偶、溢出表达式；实跑通过 |
| 单操作数 imul | ✅ | `check_instruction` 放行 1-op r/m32（`lower.cpp:2028-2044`），16/8 位拒绝为 `form_unsupported`。`lower_instruction` 1-op 分支（`:4350-4391`）：先读旧 EAX + 源并用 `std::int64_t` 有符号积，低 32 写 EAX、高 32 写 EDX，flag temps 在写回前取值。守卫覆盖形状、CF/OF、ZF 阻塞、EAX/EDX/内存源别名、16/8 位 manual（`:1030-1137`） |
| 单操作数真实样本 | ✅ | `0x407219 imul ecx`（`functions_00.cpp:12019-12025`）与 `0x415545 imul edx`（`functions_01.cpp:4700-4710`）均按旧 EAX/EDX 求积后写 EAX/EDX；`0x4779F2 imul [ebp+var_38]`（`functions_06.cpp:5394-5396`）内存源正确 |
| 读数 | ✅ | 独立重算：单操作数 imul 130→0、imul 合计 137→7（6 × `imul(r16,r16)` + 1 × `frame_slot_unknown`）；auto 1158→1171、local 4057→4044、whole 335；local spots 71,220→71,090（S2a→S2a-2）、manual 行 71,425；全部与报告一致 |
| 产物/哈希 | ✅ | 21 件与报告哈希表 21/21 一致；独立第二跑 `.verify` 与 `generated` 21/21 逐字节相同（已删 `.verify`）；16 part syntax-only 16/16 exit 0、0 warning |
| 会计/API 面 | ✅ | manual 仅移除 130 行（one-op imul 122+8），新增 0、无理由/动作变更；manifest 仅 13 组 local→auto 与计数变化，ABI 列（ecx/edx/stack/cleanup/ret_imm/abi_source）全不变；`functions.hpp`/`support.hpp`/`incompatible.tsv` 与 S1b-fix2 同哈希 |
| 范围/纪律 | ✅ | `git status` 仅原有 S1a CMake 块 + S2a/S2a-2 允许文件；`validator.cpp` 哈希仍 `f80b7ac4…`（逻辑未改）；ABI 输入 `groups.tsv`/`manual-overrides.tsv` mtime 仍在 18:15；未 commit（HEAD `75e5b935`） |
| 禁词/直译 | ✅ | 全 21 件扫描 `cf/zf/sf/of/pf/af`、`eflags/fenv/mxcsr`、`trampoline`、`vN`、`r_e*`、`f_*` 均 0 命中 |

## 2 实测变异（全部还原）

- validator 四 Op 改 `direct(); break;`：**红**，12 failed（4 Op × 拒绝/码/文案）。
- validator 只去 `case Op::Not`：**红**，2 failed（code=form_unsupported、text）。
- 单操作数 imul 高半移位 `0x20`→`0x10`（`lower.cpp:4385`）：**红**，1 failed（`s2a2 imul1: low half to EAX, high half to EDX`）。
- 还原后源哈希：`lower.cpp=78de12a1…a64eef3`、`validator.cpp=f80b7ac4…619db594`、`body_emit_guard.cpp=0e90133d…a82b6590`；重建后具名 4/4 Passed（最终 `ctest -R '^age-engine-body-emit$'` 亦 Passed）。

## 3 剩余与下一步

- 残余：16-bit imul 6（`imul(r16,r16)`）、既有 2-op `frame_slot_unknown` 1、movsx r16 2、adc/not 0；均 ≤20 或既有残量，保持 manual 合理。8/16 位单操作数 imul 未在库中出现，守卫已验证显式 manual。
- 无新的静默错；AF/DF 仍不在 5-bit 表（无 AF 消费者，DF 仅 string 类 manual），沿用既有口径。
- **下一步**：可进入 S2b（x87 15,782/494 → 间接调用 4,325/1,379 → FS → SSE/MMX → string/atomic）；ABI 数据/尾跳继承单继续按 `abi-data-followups.md` 独立处理。
