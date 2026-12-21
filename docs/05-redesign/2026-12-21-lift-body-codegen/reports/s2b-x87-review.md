# S2b-x87 复审（非实现者）

日期：2026-12-21（Asia/Shanghai）。对象：`s2b-x87-report.md`、`generated/`（21 件）、`lower.cpp`/`render.cpp`/`body_emit_guard.cpp`；基线 S2a-2。
**结论：放行（0 阻断）。** 生成结果、栈参值位/写回、表映射、账目、产物、范围均通过；发现 1 个守卫覆盖缺口（非阻断，S2c 前补）与 1 个报告/pure 名单口径小项。

## 核对通过（摘要）
- **表/语义**：抽检 `0x4A3590` 的 `fsubr [ebp+arg_1C]`→`rt::x87_subtract_reversed_m32_bits(arg7)`（`functions_08.cpp:22902`），`fsub st,st(1)`→`x87_subtract_st(0,1)`；`0x4CCD40` 的 `fsubr [esi+4]`→`subtract_reversed_m32`（`functions_11.cpp:6906`）；`0x404610` 的 fild→`load_m32int_bits(arg0)`、fdiv abs→`divide_m64`、fnstcw/fldcw 走 `frame_base`、fistp→`store_m64int_pop`（`functions_00.cpp:8004-8090`），均与 `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 一致。
- **栈参值位/写回**：`0x4805E0(ecx, uint64 arg0)` 的 `fld [ebp+8]`→`x87_load_m64_bits(arg0)`；`fstp dword [ebp+arg0+4]` 保留低 32 写高 32（`functions_06.cpp:24599-24600`）；后文两次 `fld [ebp+arg0+4]` 通过 `arg0>>0x20` 读到新值（`:24646`、`:24688`）。`0x4081B0` 的 `fnstcw [arg0+6]` 保留低 6 字节、后 `fldcw` 读新半字（`functions_00.cpp:14461-14498`）。
- **fnstsw ax**：`eax = (eax & 0xffff0000u) | (x87_status_word() & 0xffff)`，`fstsw`/`fnstsw` 共用（`functions_01.cpp:20062`）；内存形式走 `store_status`（`0x505C94`，`functions_15.cpp:329`）。
- **flags**：`lower.cpp:420-446` 含全部实际出现的 x87 数据/控制助记符；`fcomi/fucomi/fcomip/fucomip` 未列入（`lower.cpp:426-428`）；`cmp;fld;jz`（guard `:524-540`）与 `cmp;fcom;jz`（`:2343-2351`）仍 auto；`flag_prev_no_produce/not_adjacent/label_between` 161/68/127 与 S2a-2 持平。
- **产物/账目**：14,690 = 14,119 个 `rt::x87_*` 调用 + 571 残量（esp 548 / frame_slot 21 / frame_indexed 2），x87 `fp_or_vector` 0；auto/local/whole=1,251/3,964/335，local spots 56,971，lowered 230,299；21 件哈希与报告表 21/21 一致；第二跑（`.verify`，已删）逐字节一致；16 part `-fsyntax-only` 16/16、stderr 0。
- **support/stub**：159 个 x87 stub 全 `inline`、顺序确定、0 重复；生成调用的 103 个名字全有定义；签名（u8 索引 / u32 地址 / u32|u64 bits / void|u32|u64 返回）匹配；`functions.hpp`/`incompatible.tsv` 哈希仍与 S2a-2 相同。
- **禁词/范围**：21 件中的 C++/头文件（不含 TSV）`cf/zf/.../fenv/mxcsr/st0..st7/vN/r_e*/f_*` 0 命中；无 x87 值栈/控制字/状态字变量；`decode.*`/`ir.*`/`validator.cpp` 哈希=S2a-2，`CMakeLists` 仅既有 S1a 段，ABI 输入 mtime 18:15；未 commit。

## 发现（按严重度）
| 文件:行 | 问题 | 判据/证据 | 建议 |
|---|---|---|---|
| **P1** `apps/age-engine/tests/body_emit_guard.cpp:2193-2246`；对照 `s2b-x87-report.md:217` | 守卫声称覆盖 m16int/m80 宽度，但 lowering 断言没有 m80/m16int，也没有 `fst/fist/fistp`、算术内存/整数算术内存、`fsubr/fdivr/fisubr/fidivr` 反向形态 | 三个新变异全绿（见下表）：删 `lower.cpp:2597-2599` 的 80 宽接受；`lower.cpp:489` 的 `subtract_reversed`→`subtract`；`lower.cpp:2931` 去 `_int`。表/产物本身正确，但错误 helper 名仍存在时会被静默放过 | 扩 `guard_x87_helpers`：m80 load、m16int load/store、fst/fist/fistp、`x87_add_m32`/`_int_m32int`/`_bits`、fsubr/fdivr/fisubr/fidivr st+mem；复跑三个绿变异必须红 |
| **P2** `apps/age-engine/src/codegen/emit/lower.cpp:420-446`；`s2b-x87-report.md:29` | pure 名单仍漏 `fbld/fbstp/ficom/ficomp/fldl2t`；报告“补齐所有不写 EFLAGS 的 x87 mnemonic”不准确 | 代码集合差；语料 0 条（`s2a-out-a/manual.tsv` 无这些 mnemonic）；只会让后续消费者保守阻塞 | 补入名单（或改正报告措辞）；无需改表/产物 |
| **P2** `s2b-x87-report.md:55,301` | constant 行/表外清单未列 `fldl2t`（以及 fbld/fbstp/ficom/ficomp 等）；当前 0 条 | 同上；按“不支持直接 manual”政策合理 | 只在报告注明“0 条、保持 manual”；出现时按同型处理 |

## 实测变异（已全部还原）
| 变异 | 结果 | 读数 |
|---|---|---|
| 实现者1：`fstp` 表 pop `true`→`false`（`lower.cpp:480`） | 红 | exit 1，5 failed |
| 实现者2：`lower_x87` 宽度 token `m32`→`m64`（`:2869`） | 红 | exit 1，6 failed |
| 实现者3：fnstsw ax 改 `eax = x87_status_word()`（`:3003-3006`） | 红 | exit 1，1 failed |
| 新1：栈参 `plan.kind StackParam`→`General`（`:2547`，值位改地址） | 红 | exit 1，9 failed |
| 新2：`kSafe` 去 `"fcom"`（`:438`，比较误标 EFLAGS） | 红 | exit 1，2 failed |
| 新3：`{"fsubr",…,"subtract_reversed"}`→`"subtract"`（`:489`） | **绿** | exit 0，all checks passed |
| 新4：算术内存 helper 去 `_int`（`:2930-2932`） | **绿** | exit 0，all checks passed |
| 新5：`fld` 宽度检查去掉 `80`（`:2597-2599`） | **绿** | exit 0，all checks passed |

还原后：`lower.cpp=55e45cda4d8ee1b3489d63dcde5fe79b6099b3d2b8f9ecceaf88e0db3c66ac3f`、`render.cpp=e0714e7d62c45656d206a10f7009d012fe2b467b34e4ff125c36c64b29463614`、`body_emit_guard.cpp=05fe974dcac2c90764a815a814ca0e03ca787584d543834b48134c8f42320a74`；重建后 `age_engine_body_emit_guard`=all checks passed，`ctest -R '^age-engine-body-emit$'` 1/1 Passed。

## 我认为对了的 3 件事
1. **反向算术/内存映射正确**：真实函数 `0x4A3590`/`0x4CCD40` 的 `fsubr` 与 `0x404610` 的 fild/fdiv/fnstcw/fldcw/fistp 均与 `.lst` 对应，表把 `fsubr` 映射到 `subtract_reversed` 而非 `subtract`；不是靠猜。
2. **栈参=值位、不是地址，且写回可见**：`0x4805E0` 的 64 位 `arg0` 半字读写保留高位，后文读看到新值；`[esp]`/frame-indexed/无帧仍落既有 manual 类别（571 条全部）。
3. **账目与形状闭合**：14,690 个基准 x87 spot 恰好 = 14,119 helper 调用 + 571 残量；21 件双跑同哈希、16 part 语法全过、159 stub 无重复、禁词/状态变量 0 命中。

## 是否放行 + 必修 + 下一步
- **放行：是（0 阻断）**。未发现生成结果错误、静默跳过或范围越界。
- **S2c 前必修（本轮不阻断）**：① 按 P1 扩 `guard_x87_helpers`，并让上述 3 个绿变异变红；② 修正 `s2b-x87-report.md:217` 的守卫覆盖描述。
- **建议（可延后）**：P2 的 pure 名单补 `fbld/fbstp/ficom/ficomp/fldl2t`（0 条）并更正报告 line 29。
- **下一步**：S2c 间接调用（4,325/1,379）→ FS（`segment_override` 739/608）→ SSE/MMX（1,092：914+178）→ string/atomic；S1c 的 `arg_address_taken` 5,007 / `pop_without_push` 3,949 / `push_cross_block` 1,470 / `frame_slot_unknown` 1,178 与 ABI followups 另排期。`fcomi` 族仍 0 条，保持表外 manual + 阻塞 flags。
