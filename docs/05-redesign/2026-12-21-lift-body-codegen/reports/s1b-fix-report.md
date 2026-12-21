# age-engine body codegen — S1b 直译版修复轮报告（§14 + §15）

日期：2026-12-21（Asia/Shanghai）。范围：`apps/age-engine` 的 body emitter 直译版修复（P0/P1）+
§15 flags 扫描放宽。**未 commit**；未改 ABI 骨架 / manual-overrides / 组数据；未改
`ir.h` / `decode.cpp` / `validator.*` / `body_abi.*`；未改 CMakeLists 既有部分；保持 16 分片。

## 0. 结论与 P0/P1 勾选

- **P0.1 pN 作用域：done**。块内不再重声明 `std::uint32_t pN = value;` 遮蔽函数顶；只有跨块被消费的
  push 才在函数顶声明并 `pN = value;`，同块消费用块内快照，不消费则不落值。复审 4 个函数的实参复查见 §7。
- **P0.2 typed call/tail 门：done**。live typed call 仅当 callee 签名确认且 pending 栈参恰好等于 callee
  声明栈槽；否则 call/jmp 本身记 manual/incompatible（`call_skipped`，`eax=0` 占位 / tail `return 0;`），
  被消费 push 全部记 `call_args_unconsumed`。新增 `incompatible.tsv`。import thunk→shim 保持原逻辑。
- **P0.3 MANUAL 注释：done**。manual.tsv 的 **78,841 行**（78,506 local + 335 whole）逐行都有
  `// MANUAL @<spot_ea>`（独立脚本复核 0 漏）；驱动在生成时硬检查（缺失即退出码 1）。
- **P0.4 守卫补洞：done**。跨块 pending（值/实参）、CallArgMissing/PushSurplus/unknown-ABI 门、
  manual 注释覆盖均已加入；复审的两个盲区（关跨块 pending 传播、去掉 CallArgMissing spot）实测红。
- **P1.5 tN 最小化：done**。普通指令直接 `reg = ...;`；只有紧邻（或 fallthrough 链）flag 消费者需要时
  才物化所需值（ZF/SF/PF 用结果，CF/OF 才需 lhs/rhs）；mul 的 64 位积、div/idv result 等语义必需临时保留；
  cmp/test 无消费者时不落代码。tN 声明 122,128→26,955，tN token 260,504→71,713。
- **P1.6 pN 死声明：done**。函数顶 pN 声明 30,426→53（被块内同名遮蔽 30,298→0）；块内 pN 快照 30,354→6,478。
- **P1.7 join pending：done**。多前驱 `pending_out` 完全一致时机械传播，不一致不传播；不引入寄存器 phi/活性。
  `push_cross_block` 1,773/602→1,470/404。
- **P1.8 `emit.h` 旧注释：done**（顶层注释已改为“无 flags 变量、消费者只从生产者取所需 bit”的 §12/§15 口径）。
- **P1.9 manual 非 call Pop：done**。不再静默 `pending_.pop_back()`；pending 保持到块尾/调用处显式记账。
- **§15 flags 扫描放宽：done**。消费者向后扫描同函数线性 fallthrough 序，跳过不写所需 bit 的纯指令，
  按 bit 取最近写入者；label/branch-target/入口/gap/jmp/ret 边界阻塞。`flag_prev_*` 合计 1,540→357。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/emit.h`：新增 `Reason::CallArgsMismatch`、`Reason::FlagLabelBetween`；
  `IncompatibleCall` 结构；`EmitResult::incompatible`；更新 flags/直译注释；删除旧 flags 变量口径文字。
- `apps/age-engine/src/codegen/emit/emit.cpp`：新增 reason 名称 `call_args_mismatch`、`flag_label_between`。
- `apps/age-engine/src/codegen/emit/lower.cpp`：P0/P1 重写（详见 §2–§7）；§15 flag 源分析/扫描/临时值规划；
  调用门 + incompatible；MANUAL 注释；pN 作用域；join pending；tN 最小化。
- `apps/age-engine/tests/body_emit_gen.cpp`：写 `incompatible.tsv`（含 target_symbol/排序）；
  manual 注释 0 漏检查；incompatible 行必须有 `call_skipped` spot；输出 `incompatible_calls=`。
- `apps/age-engine/tests/body_emit_guard.cpp`：重写/扩展守卫（见 §9）。
- `apps/age-engine/CMakeLists.txt`：未改（仅保留 S1a 末尾 emit 块；target/CTest 名不变）。

## 2. 构建、具名测试、全量两次、语法检查

```bash
cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure
ctest --test-dir out -R '^age-engine-body-abi$' --output-on-failure
```

- 两个 target 构建成功（exit 0）。
- `age-engine-body-emit`：1/1 Passed；`age-engine-body-abi`：1/1 Passed（未改 body_abi；顺手复核）。
  未跑全量 CTest / `pnpm test`。

全量 5,550 两次：

```bash
out/bin/age_engine_body_emit_gen corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  .tmp/age-abi-all/groups.tsv .tmp/age-codegen/s1b-fix-out-a \
  .tmp/age-abi-all/manual-overrides.tsv .tmp/age-abi-all/group-ranges.tsv
# 同命令写 .tmp/age-codegen/s1b-fix-out-b
```

stdout（a/b 相同）：

```
input_rows=5550
status_emitted_auto=1030
status_emitted_local_manual=4185
status_manual_function=335
manual_spots_local=78506
manual_rows=78841
output_parts=16
incompatible_calls=10074
part_00_groups=321  part_00_decoded=21456
part_01_groups=323  part_01_decoded=21484
part_02_groups=344  part_02_decoded=21439
part_03_groups=172  part_03_decoded=21453
part_04_groups=231  part_04_decoded=21692
part_05_groups=45   part_05_decoded=21387
part_06_groups=525  part_06_decoded=21351
part_07_groups=271  part_07_decoded=21436
part_08_groups=153  part_08_decoded=21428
part_09_groups=245  part_09_decoded=21564
part_10_groups=423  part_10_decoded=21339
part_11_groups=459  part_11_decoded=21712
part_12_groups=175  part_12_decoded=21199
part_13_groups=531  part_13_decoded=21730
part_14_groups=406  part_14_decoded=21178
part_15_groups=926  part_15_decoded=21455
whole_reason_decode_failed=2
whole_reason_frame_modified=98
whole_reason_frame_register_read=215
whole_reason_unsupported_control_flow=20
```

16 个 part 逐个：

```bash
for f in .tmp/age-codegen/s1b-fix-out-a/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/s1b-fix-out-a "$f"
done
```

结果：16/16 exit 0、stderr 空（0 warning）。编译器 Apple clang 17.0.0（arm64-apple-darwin25.3.0）。

## 3. 新 status / spot 分布

| status | 组数 | 局部 spots | decoded | lowered |
|---|---:|---:|---:|---:|
| emitted_auto | 1030 | 0 | 14757 | 14757 |
| emitted_local_manual | 4185 | 78506 | 262959 | 194028 |
| manual_function | 335 | 0 | 65587 | 0 |
| 合计 | 5550 | 78506 | 343303 | 208785 |

整函数 manual：`frame_register_read=215`、`frame_modified=98`、`unsupported_control_flow=20`、
`decode_failed=2`。

局部 reason 汇总（按 spot 数；括号为 distinct funcs）：

| reason | spots | funcs |
|---|---:|---:|
| call_args_unconsumed | 22966 | 2919 |
| fp_or_vector | 15782 | 494 |
| callee_abi_unsupported | 7217 | 2237 |
| push_surplus | 5109 | 1495 |
| arg_address_taken | 5007 | 1089 |
| indirect_call | 4325 | 1379 |
| pop_without_push | 3949 | 1696 |
| call_arg_missing | 3923 | 1051 |
| call_args_mismatch | 2688 | 1242 |
| push_cross_block | 1470 | 404 |
| op_unsupported | 1423 | 502 |
| frame_slot_unknown | 1156 | 168 |
| segment_override | 739 | 608 |
| esp_relative | 613 | 505 |
| shift_variable | 462 | 87 |
| indirect_jump | 443 | 431 |
| string_op | 244 | 127 |
| atomic_op | 209 | 141 |
| unknown_target | 199 | 140 |
| flag_prev_no_produce | 162 | 76 |
| frame_indexed | 130 | 23 |
| flag_label_between | 127 | 88 |
| form_unsupported | 95 | 32 |
| flag_prev_not_adjacent | 68 | 35 |

Top (reason,class,form) 按 spots（括号为 distinct funcs）：

| spots | funcs | reason | class | form |
|---:|---:|---|---|---|
| 14699 | 2525 | call_args_unconsumed | gp | push(r32) |
| 7308 | 1759 | call_args_unconsumed | gp | push(imm) |
| 7161 | 2214 | callee_abi_unsupported | gp | call(sym) |
| 4932 | 1084 | arg_address_taken | gp | lea(r32,m_ebp32) |
| 4040 | 1321 | push_surplus | gp | push(r32) |
| 3947 | 1696 | pop_without_push | gp | pop(r32) |
| 3923 | 1051 | call_arg_missing | gp | call |
| 2695 | 853 | indirect_call | gp | call(r32) |
| 2166 | 1162 | call_args_mismatch | gp | call(sym) |
| 1581 | 156 | fp_or_vector | x87 | fstp(m_ebp32) |
| 1483 | 112 | fp_or_vector | x87 | fld(m_mem32) |
| 1408 | 198 | fp_or_vector | x87 | fld(m_ebp32) |
| 1376 | 630 | indirect_call | gp | call(m_abs32) |
| 973 | 338 | push_cross_block | gp | push(r32) |
| 943 | 49 | fp_or_vector | x87 | fst(m_mem32) |
| 939 | 136 | fp_or_vector | x87 | fstp(m_mem32) |
| 909 | 469 | push_surplus | gp | push(imm) |
| 791 | 52 | fp_or_vector | x87 | fmul(st,st) |
| 735 | 607 | segment_override | gp | mov(m_fs32,r32) |
| 529 | 87 | fp_or_vector | x87 | fxch(st) |
| 522 | 522 | call_args_mismatch | gp | jmp(rel) |
| 510 | 463 | esp_relative | gp | mov(r32,m_esp32) |
| 510 | 119 | fp_or_vector | x87 | fstp(st) |
| 491 | 220 | call_args_unconsumed | gp | push(m_ebp32) |
| 469 | 153 | push_cross_block | gp | push(imm) |

`form_unsupported` 仍是 95/32（shift width 68、register class 12、stack_arg_width_gt32 11、movzx
destination 4）——本轮未扩，归 S1c/S2a。

## 4. Call 门（P0.2）

### 4.1 谓词（写死在报告里）

`resolve_target` 先要求目标在 abis 索引中、非 `label_only`、`generated`、且没有 >32 位栈参
（否则 `CalleeAbiUnsupported`）；然后 `call_gate_reliable(abi)` 要求：

```
abi.generated && abi.unknown_reasons.empty() &&
!abi.width_unconfirmed && !abi.type_unconfirmed &&
abi.unsupported_reason.empty()
```

（`unsupported_reason.empty()` 是 §14.1.2 所列四项之外的显式补充；`manual` 签名不自动视为不可靠，
只要上述字段为空即可 live。）栈参匹配要求 `pending_.size() == callee_stack_slots(abi)`，其中
`callee_stack_slots = max(stack_off/4)+1`（`stack_params` 优先，否则 `stack_offsets`；空=0），
不缺不多。寄存器实参始终可得：六个值寄存器在函数内要么是 ABI 参数、要么函数顶 `=0`，
不存在“不可得”的寄存器实参。import 目标仍按调用点 pending 数做空 shim（arity>255 才 gate）。

**gate 失败处理**：call/jmp 本身记 `CallArgsMismatch` 或 `CalleeAbiUnsupported`/`UnknownTarget`
（`action=call_skipped`）；`eax=0` 占位（tail `return 0x00000000u;`）；所有 pending push 记
`call_args_unconsumed` 并写注释；另按 callee 声明的栈槽补记 `call_arg_missing`（缺槽）或
`push_surplus`（多余 push）。不再 live 发 0 占位实参，也不丢弃 surplus 后继续 live。

### 4.2 拦下的调用点与目标

`incompatible.tsv` 共 **10,074** 行：

- kind：`call` 9,362；`tail_jmp` 712。
- distinct call sites：10,074；distinct caller funcs：2,689；distinct target EA：1,256；
  distinct target symbol：1,180。
- reason：`callee_abi_unsupported` 7,217；`call_args_mismatch` 2,688；`unknown_target` 169。

Top target symbols：

| rows | target_symbol |
|---:|---|
| 982 | sub_41BF50 |
| 965 | sub_4E73EB |
| 568 | operator delete(void *) |
| 442 | ___CxxFrameHandler3 |
| 282 | _free |
| 267 | sub_4034C0 |
| 244 | _CxxThrowException(x,x) |
| 235 | _sprintf_s |
| 204 | sub_42B4B0 |
| 178 | _memset |
| 175 | operator new(uint) |
| 174 | _memcpy |

Top `callee_abi_unsupported` detail：

| rows | detail |
|---:|---|
| 3940 | callee signature unreliable unknown_reasons=caller_conflict_ecx |
| 1456 | callee signature unreliable unknown_reasons=extent_incomplete |
| 710 | callee signature unreliable unknown_reasons=control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed |
| 244 | callee signature unreliable width_unconfirmed |
| 179 | callee signature unreliable unknown_reasons=control_flow_unknown,decode_failed,esp_stack_unconfirmed,regs_unconfirmed |
| 173 | callee signature unreliable type_unconfirmed |
| 83 | callee signature unreliable unknown_reasons=esp_stack_unconfirmed,regs_unconfirmed |
| 72 | callee signature unreliable unknown_reasons=control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed,ret_imm_conflict |
| 41 | callee signature unreliable unknown_reasons=decode_failed,regs_unconfirmed |
| 37 | callee signature unreliable unknown_reasons=regs_unconfirmed |

Top `call_args_mismatch` detail：

| rows | detail |
|---:|---|
| 1033 | pending stack args 0 != declared slots 1 |
| 474 | pending stack args 1 != declared slots 0 |
| 445 | pending stack args 0 != declared slots 4 |
| 151 | pending stack args 2 != declared slots 1 |
| 84 | pending stack args 2 != declared slots 0 |
| 63 | pending stack args 1 != declared slots 2 |
| 60 | pending stack args 4 != declared slots 0 |
| 45 | pending stack args 3 != declared slots 1 |
| 30 | pending stack args 1 != declared slots 4 |
| 26 | pending stack args 5 != declared slots 0 |

`incompatible.tsv` 列（按 §14.1.2）：
`func_ea,symbol,site_ea,kind,target_ea,target_symbol,form,reason,detail`；
按 `func_ea, site_ea, kind, target_ea, form, reason, detail` 排序（即 EA 序优先）。
`target_symbol` 不在组表时为 `-`。

样例（含复审点名的 0x401410/0x4EB7BD）：

```
0x00401410  sub_401410  0x004014D6  call  0x005C30AE  j_GetFileSize_0  call(sym)  call_args_mismatch  pending stack args 2 != declared slots 0
0x004EB7BD  ...         0x004EB7C4  call  0x004EC54D  ...              call(sym)  callee_abi_unsupported  callee signature unreliable ...
0x004EB7BD  ...         0x004EB7E3  call  0x004E8A6E  ...              call(sym)  callee_abi_unsupported  callee signature unreliable ...
```

（完整行在 `s1b-fix-out-a/incompatible.tsv`。）

## 5. MANUAL 注释覆盖（P0.3）

- 驱动在生成时逐函数检查；`manual.tsv` 的 **78,841** 行（78,506 local + 335 whole）全部有
  `// MANUAL @<spot_ea>`；缺失即退出码 1。
- 独立脚本复核（读 16 个 part + manual.tsv）：**missing markers = 0**，markers total = 78,841。
- 重点补的类：
  - `call_arg_missing`：在 call 的 EA 写 `// MANUAL @<call_ea> <mnemonic>: call_arg_missing`；
  - `push_surplus`：在被判 surplus 的 push EA 处点名（写在调用点）；
  - `push_cross_block`：在清除点（块尾 / 结构性 stack update）逐 push EA 点名；
  - `call_args_unconsumed`：在 manual/gated call 处逐 pending push EA 点名；
  - whole-function：`make_whole` 额外写 `// MANUAL @<entry_ea> -: <reason>`（保留 `WHOLE_MANUAL`）。

## 6. pN / tN 前后读数与 join pending

按旧产物 `s1b-direct-out-a` 与新产物 `s1b-fix-out-a` 逐函数统计：

| 指标 | 旧（S1b 直译版） | 新（修复轮） |
|---|---:|---:|
| 函数顶 `std::uint32_t pN = 0;` 声明 | 30,426 | 53 |
| 其中被块内同名 `std::uint32_t pN = ...;` 遮蔽 | 30,298 | 0 |
| 块内 pN 快照声明 | 30,354 | 6,478 |
| tN 声明（`std::uint32_t/64_t tN =`） | 122,128 | 26,955 |
| tN token 引用 | 260,504 | 71,713 |
| 函数顶 tN 声明（跨 fallthrough consumer） | 0 | 332 |

（复审记录的函数顶 pN 数为 30,482；本表按旧产物同口径实测为 30,426，量级一致，差异为扫描口径。）

join pending（P1.7）：多前驱 `pending_out` 列表完全一致才传播。综合读数：

| 指标 | 旧 | 新 |
|---|---:|---:|
| push_cross_block | 1773 / 602 funcs | 1470 / 404 funcs |
| call_arg_missing | 4123 / 1076 | 3923 / 1051 |
| call_args_unconsumed | 7667 / 1280 | 22966 / 2919（含新 gate） |
| push_surplus | 4710 / 1422 | 5109 / 1495（含新 gate） |

## 7. 复审的 4 个 pN 函数：前后实参

（old = `s1b-direct-out-a`，new = `s1b-fix-out-a`；只列 live `guest_fn_*` 调用与 pN/关键点。）

- **0x004EB7BD**
  - old：`guest_fn_004E8A6E(p2, p1)`（review 指出的 0x4EB7E3），p1 在更早块声明后跨块被消费；
  - new：0x4EB7E3 不再 live，改为 `MANUAL ... call: callee_abi_unsupported`，push 0x4EB7DA /
    0x4EB7E2 各记 `call_args_unconsumed`；live 调用为
    `guest_fn_004FD553(ecx, p0)` / `guest_fn_004EAA29(ecx, p1)` / `guest_fn_004FD553(ecx, p2)`，
    其 p0/p1/p2 都是**同块** `std::uint32_t pN = ...`（p0=ebx, p1=eax, p2=ebx），无遮蔽。
- **0x00509A8A**
  - old：`guest_fn_0050988F(p10, p9)` 等跨块 pN 实参；
  - new：`guest_fn_0050988F(p2, p1)`，p1/p2 在同块声明 `p1 = edi; p2 = esi;`；
    0x509AFC 改为 `MANUAL ... call: callee_abi_unsupported`（含 `call_arg_missing` +
    0x509AFB `call_args_unconsumed`）。
- **0x0050C71C**
  - old：`guest_fn_0050C648(ecx, p7, p6)`；
  - new：`guest_fn_0050C648(ecx, p1, p0)`，同块 `p0 = eax; p1 = ecx;`（无遮蔽）。
- **0x00512454**
  - old：`guest_fn_0050D5AC(p4, p3, p2, p1)` 等跨块 pN；
  - new：`guest_fn_0050D5AC(p3, p2, p1, p0)`，同块 `p0=0x00000004u; p1=ecx; p2=0x1; p3=eax;`；
    原先跨块用 pN 的调用均已被 call 门拦下并逐 push 记账。

`pN` 规则最终为：**同一块消费**→块内 `std::uint32_t pN = value;`；**跨块消费/循环携带**→函数顶声明
`std::uint32_t pN = 0;` + push 处 `pN = value;`；**不消费**（gated/manual/块尾清理）→不落值，
只按 EA 记 MANUAL 注释。

## 8. §15 flags 扫描放宽：前后读数与样例

### 8.1 计数

| reason | 旧（§12 严格紧邻） | 新（§15 扫描） |
|---|---:|---:|
| flag_prev_no_produce | 1289 / 728 | 162 / 76 |
| flag_prev_not_adjacent | 251 / 150 | 68 / 35 |
| flag_label_between | — | 127 / 88 |
| 合计 | 1540 / — | 357 / — |

（`flag_label_between` 为本轮新增，用于生产者/消费者之间出现 branch target/label；
`flag_prev_not_adjacent` 用于入口/非 fallthrough 边界/找不到写入者；`flag_prev_no_produce` 用于最近写入者
不定义该 bit（call、未知/manual flag writer、结构性 sub/add esp、mul ZF、div、shift count>1 的 OF 等）。
一个消费者多 bit 同时失败时，按 **no_produce > label_between > not_adjacent** 取 reason，
detail 逐 bit 列出。）

### 8.2 守卫合成样例（实测输出）

`cmp; mov; jz`（旧严格邻接会阻塞，新扫描跳过纯 mov，auto）：

```cpp
std::uint32_t t0 = (eax - 0x00000001u);
ecx = 0x00000002u;
if (t0 == 0x00000000u) {
    goto L_0040100A;
}
```

`cmp; inc; jb`（CF 来自更早 cmp，inc 只写寄存器，不物化 CF）：

```cpp
std::uint32_t t0 = eax;
std::uint32_t t1 = 0x00000001u;
eax = (eax + 0x00000001u);
if (t0 < t1) {
    goto L_00401007;
}
```

`cmp; jz L; jnz M`（无 label 的 fallthrough，跨块且 temp 在函数顶声明）：

```cpp
std::uint32_t t0 = 0;            // function scope
L_00401000: {
    t0 = (eax - 0x00000001u);
    if (t0 == 0x00000000u) { goto L_0040100A; }
    goto L_00401005;
}
L_00401005: {
    if (!((t0 == 0x00000000u))) { goto L_0040100A; }
    goto L_00401007;
}
```

`cmp; fld; jz`（x87 fld 已知不改 flags，跳过，jz 仍 auto；fld 本身仍是 manual）：

```cpp
std::uint32_t t0 = (eax - 0x00000001u);
// MANUAL @0x00401003 fld: fp_or_vector
if (t0 == 0x00000000u) { ... }
```

阻塞样例：

- label/branch target 落在中间：`// MANUAL @0x00401006 jz: flag_label_between`；
- 消费者自身是跳转目标：`// MANUAL @0x00401006 jz: flag_label_between`；
- `cmp; sub esp,8; jz`：`// MANUAL @0x00401009 jz: flag_prev_no_produce`；
- `mul ecx; jz`（mul 写 ZF 但 undefined）：`// MANUAL @0x00401002 jz: flag_prev_no_produce`；
- `inc; jb`（无更早 CF 写入者，扫到入口）：`// MANUAL @0x00401002 jb: flag_prev_not_adjacent`；
- `cmp; call; jz`（call 写 flags）：`// MANUAL @0x00401008 jz: flag_prev_no_produce`。

### 8.3 扫描规则口径

- 消费者（Jcc/Setcc/Sbb 的 CF）按 bit 需求向前扫描；skip 已知不写任何 tracked flag 的指令：
  已 lowering 的 pure op、manual 但 op 为 Mov/Movzx/Lea/Push/Pop/Nop/Cdq/Leave/Setcc/Jmp/Jcc/Ret/Fld/Stosd，
  以及 `movsx/movsxd`、`not`、`xchg`、`bswap`、`cmov*`、x87 非 EFLAGS 数据指令（`fld/fst/fstp/...`；
  `fcomi/fcomi*` 族不在白名单）和 string move（`movs*/stos*/lods*`；`cmps*/scas*` 不在白名单）。
  其余 manual 指令、SSE/MMX/AVX 未列入白名单者保守当作未知 flag writer（阻塞）。
- 每个 bit 的最近写入者必须定义该 bit；`inc/dec` 不写 CF（继续找更早的 CF），`rol` 不写 ZF/SF/PF
  （继续找更早的写入者），`mul`/`div` 的未定义位按“写了但 undefined”阻塞。
- 边界：连续 gap、函数入口、jmp/ret/indirect-jmp 非 fallthrough、或 branch target 位于消费者自身/
  生产者与消费者之间 → 阻塞；无 label 的 fallthrough 跨块允许。
- 跨 fallthrough 块的 flag 临时值在函数顶声明；同块临时值在生产者处块内声明。没有未来消费者的生产者
  不生成 flag 计算；`cmp/test` 无消费者时不落任何代码。

## 9. 守卫与变异实测

守卫新增/更新：

- 跨块 pending（push 在 entry 块、call 在 jump 目标块）：断言 `p0` 函数顶声明、push 处 `p0 = ...;`、
  call 实参 `guest_fn_00401100(p0)`、无 shadow。
- Call 门：缺参（2 声明槽 vs 1 pending）、surplus（0 槽 vs 1 pending）、unknown_reasons、
  可靠零参调用；断言 `call_args_mismatch`/`callee_abi_unsupported` spot、`call_skipped`、
  `CallArgMissing`/`PushSurplus`、`call_args_unconsumed`、incompatible 记录、无 live call。
- §15：`cmp; mov; jz` auto、`cmp; inc; jb` 用更早 CF、`inc; jb` 无 CF 写者、
  `cmp; call; jz`、`cmp; fld; jz`、`cmp; sub esp,8; jz`、`mul; jz`、入口 jcc、
  label-between、consumer-target、`cmp; jz; jnz` fallthrough + 函数顶 temp。
- 所有 guard 用例的每次 `emit_bytes` 都自动检查每个 spot EA 的 `// MANUAL @<ea>` 覆盖率。
- tN 形状断言更新（Jcc 的 `t0/t1/t2` 只按所需 bit 物化、`sar/shr` 无临时、mul/div 语义临时、
  `exp`/`rex` 形状等）。

变异实测（全部红并已还原；还原后源文件 sha256 与备份一致，guard 绿）：

1. 关闭跨块 pending 传播（`if (any && same)` → `if (false && any && same)`）：
   guard exit 1，6 条失败（`cross-block pending: auto status ...` / `p0 is declared at function scope` ...）。
2. 去掉 `CallArgMissing` 的 `add_spot`：guard exit 1，`FAIL gate missing: missing stack arg spot retained`。
3. `tables.cpp` `Cond::Ne: negate(zf)` → `zf`：guard exit 1，
   `FAIL jcc jnz: exact condition + true edge` + `flag fallthrough` 断言失败。
4. typed direct call `eax = guest_fn_...` → `eax = mutated_fn_...`：guard exit 1，3 条失败
   （`direct call: typed call...` / `cross-block pending...` / `gate reliable empty...`）。
5. `lower.cpp read_reg` 32 位结果 `result.expr = name` → `"v0"`：guard exit 1，10 条失败（含
   `FAIL register direct: eax = ecx` 和 `sar/shr: ...`）。

源文件备份/还原校验：`tables.cpp 1266a2bd...`、`lower.cpp a54c28e3...`（变异前/还原后一致）。

## 10. 编译与哈希

- 16 个 part 逐个 `c++ -std=c++20 -fsyntax-only` 全部 exit 0、0 warning。
- 两跑 21 个产物（16 part + functions.hpp + support.hpp + manifest.tsv + manual.tsv + incompatible.tsv）
  **全部 sha256 SAME**：

| 文件 | sha256（a/b 相同） |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` |
| manifest.tsv | `1b8859ca622d07fd3220872a974ecd842e4445d0d1206605e449f600817bea9c` |
| manual.tsv | `107c71d7d61cb73c441259c3dd13851ab9e60051e8be7bcf18714f0e901ea04a` |
| incompatible.tsv | `d63a256abc8fe11c09df9b8a09fb6a2dbf7e5deda17a74362daf9b1e4a6ac0ee` |
| functions_00.cpp | `4a2cf897fe9e4aec97218727a8153ee0eb45896dd2e4fb66d2c3a52ddd37db72` |
| functions_01.cpp | `b72ed64659e4d8ac82876fd6e4fa954daa469c51bddf2fd74c65755495c99ca3` |
| functions_02.cpp | `918f55d7a458e138003c08c5c2ac5858c93c39cefdc84202182511b6c4c06b4a` |
| functions_03.cpp | `bdfc12d70a397c216209523bfe34054e9334905cb53e32cef3cc187c75051ac0` |
| functions_04.cpp | `c18ee7f46e2e74b9dadff0e7797ea5ca777c8d43c0ae53162d60a9c4bace8f26` |
| functions_05.cpp | `2fd6070dfb85b43ec4ad02264338d4f7824f23c82a94aa1c562ef01ccacceecf` |
| functions_06.cpp | `bedfe74a5c051c8bca81503625edebde49ee7dff27c284786e041127d85b869b` |
| functions_07.cpp | `5176c466342ed5f3833cbd4cb6f583c632ce922235f971dd1ce23eabd497bb0a` |
| functions_08.cpp | `09ef7ee75baa549db4590b032d139ba75cb75a73713a160a66b5eaad62789a44` |
| functions_09.cpp | `350ff8d39f3492a3c3feab15a34d6e7128cf72c8345ac350285898cec5d1bdba` |
| functions_10.cpp | `68db21c0461c7dd769d5782009332ba46a361b6d9fcfc752d97527bf750d84be` |
| functions_11.cpp | `caf8695d387412bf4ff5a463be4bfc705d51bd017cd4f9844f5104eaff0508dc` |
| functions_12.cpp | `e576ca62c22c7d24d4df080a9a2a25e706eb8785032c50995cf64c42d836e3aa` |
| functions_13.cpp | `838c95755ef2a98b2ee2a608e73473612c1840066060460fe5ed29c618806202` |
| functions_14.cpp | `fdf258f8a7721720ce2b745f3e4093a9b0029841b61c7e3ed65cf02ba5c7d5d1` |
| functions_15.cpp | `3a199d54b6da0c2289c9dea07ec0a98f988410c22ddbddd9e849ad9b1d42ddfb` |

（`functions.hpp`/`support.hpp` 与上一轮相同；import thunk 组在冻结 5,550 中仍为 0，shim 实例数 0。）

## 11. 没做 / 待裁决

- **没做（按合同不做）**：间接调用/jmp（`indirect_call` 4,325/1,379 不变）、
  `Imul/Adc/Movsx/Not`、x87/SSE/string/atomic/segment、`[esp...]`、LEA 取地址、变量移位、跨块 flags。
- **待裁决**：
  1. 冻结 ABI 的 `unknown_reasons`（`caller_conflict_ecx` 3,940、`extent_incomplete` 1,456 等）导致
     7,217 个 `callee_abi_unsupported`；是否另立 ABI 数据修复单，或接受这些 call 保持 manual。
  2. `call_args_mismatch` 2,688（pending 与声明栈槽不等）；其中可能一部分是调用点参数簇/ABI 数据问题，
     需 ABI 数据裁决，本修复轮按 §14 只做 gate，不改数据。
  3. 跨 fallthrough 的 flag 临时值放函数顶（332 个）；若要求进一步压缩声明/作用域，可再做函数内
     最小作用域分析（当前按 §15 允许的“函数顶声明”实现）。
  4. 非白名单的 manual SSE/MMX/x87-EFLAGS 指令仍保守视为未知 flag writer；若后续要放宽需逐类
     mnemonic 语义表（当前只对 x87 非 EFLAGS 数据指令、string move、movsx/not/xchg/bswap/cmov 跳过）。
  5. `pop_without_push` 3,949/1,696、`push_cross_block` 1,470/404、`frame_slot_unknown` 1,156/168、
     `arg_address_taken` 5,007/1,089 仍留 S1c；本轮只改善 join pN/注释/调用门。
- 未 commit；未动 ABI 骨架/manual-overrides/组数据/需求树；工作树保留 S1a/S1b 既有未提交新文件。
