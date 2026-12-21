# age-engine body codegen — S1b 直译形态交付报告（§11/§12/§13）

日期：2026-12-21（Asia/Shanghai）。范围：`apps/age-engine` 的 body emitter 重写为直译形态 + S1b 调用/flags/操作。
未 commit；未改 `ir.h` / `decode.cpp` / `validator.*` / `body_abi.*` / 其它源码 / docs / data / corpus。

## 0. 结论

- 按 decisions **§11** 删除 S1a 的 `vN`/phi/块边赋值/GPR 活性/definedness/`FlagExpr` 生产者-消费者模型；
  函数体直接使用 `eax..edi`（参数名同寄存器名、栈参 `argN`）、没有 flags 状态变量。
- 按 **§12**：消费者（jcc/setcc/sbb）只从**同块紧邻前一条指令**提取它产出的 bits（不设 flags 变量、不逐指令算 flags）。
  前一条不存在→`flag_prev_not_adjacent`；前一条不是生产者/未产出所需 bit→`flag_prev_no_produce`；
  不跨块/跨 call/跨其它指令复用。条件由前一条指令的操作数/结果临时值直接生成。
- 按 **§13**：输出拆成 `functions_00.cpp`..`functions_15.cpp`（16 个连续 EA 区间，按累计 `decoded_insns` 均衡）
  + 共享原型头 `functions.hpp` + `support.hpp` + `manifest.tsv`（末尾追加 `part` 列）+ `manual.tsv`。
- S1b 本体：direct call / direct tail jmp / import shim（typed、按 callee ABI 供参）、manual/indirect call 的
  pending 记账（`call_args_unconsumed`）、`Sbb/Setcc/Rol/Mul/Div/Idv`（32-bit/imm）、callee-saved 保存对
  （函数级栈式配对，含跨块/跨 call）；`push ecx` 不再有 dummy 特判；`movsx` 分类修正为 `gp`。
- 全量 5,550 组生成成功：`emitted_auto=1269`、`emitted_local_manual=3946`、`manual_function=335`；
  局部 manual spot 54,636；decoded 343,303 / lowered 227,244。
- 16 个 part 逐个 `c++ -std=c++20 -fsyntax-only` 全部通过、0 warning；两次全量生成 20 个产物
  （16 part + functions.hpp + support.hpp + manifest.tsv + manual.tsv）逐字节相同。
- 具名守卫 `age-engine-body-emit` 1/1 通过；3 处变异实测全部变红并已还原（见 §8）。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/emit.h`：reason 集合按新形态调整（删除 flag 状态/`undefined_value` 旧类；
  新增 `flag_prev_no_produce` / `flag_prev_not_adjacent` / `call_args_unconsumed`）；参数命名注释更新。
- `apps/age-engine/src/codegen/emit/emit.cpp`：reason 名称表更新。
- `apps/age-engine/src/codegen/emit/lower.cpp`：**重写**为直译形态（见下）；删除 value/phi/活性/definedness/FlagExpr
  全部代码；新增 adjacent-only flag 抽取、调用/尾跳/import、保存对配对、pending dataflow、Sbb/Setcc/Rol/Mul/Div/Idv。
- `apps/age-engine/src/codegen/emit/tables.h/.cpp`：删除 FlagExpr；`cond_from_bits(Cond, cf,zf,sf,of,pf)`；
  支持的 op 集合加入 Sbb/Setcc/Rol/Mul/Div/Idv；string class 改为精确 mnemonic 集合（`movsx/movsxd` 归 `gp`）。
- `apps/age-engine/src/codegen/emit/render.cpp`：ABI 寄存器参数改名 `ecx/edx/eax/ebx/esi/edi`（原 `*_arg`）。
- `apps/age-engine/tests/body_emit_gen.cpp`：16 part 拆分/`functions.hpp`/manifest `part` 列/自检（详见 §2）；
  原型与定义签名同源、全部原型只在 header；每个定义恰好 1 个 part。
- `apps/age-engine/tests/body_emit_guard.cpp`：按新形态重写守卫（直译形状、jcc 精确极性、flags 相邻性、
  调用/尾调/import、pending 记账、保存对栈序、movsx class、body_abi read-clear 交叉守卫）。
- `apps/age-engine/CMakeLists.txt`：未改（S1a 末尾 emit 块原样；target/CTest 名不变）。

未改 `src/abi/body_abi.*`。§10.1.5 的 read-clear 统一选择“不做抽取、加交叉守卫”：guard 新增
`guard_body_abi_cross()` 直接调用 `scan_body_function`，断言 self-mov/self-lea/xor-self/or-~0/and-0 清除入口读、
配对保存对清除 ABI save 读、以及 body_abi 的 `ecx_push_dummy_excluded` 只作 ABI 证据而 emitter 不据此跳过 push。

## 2. 命令与读数

### 2.1 构建

```bash
cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
```

结果：两个 target 构建成功（exit 0）。

### 2.2 具名 CTest

```bash
ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure
```

`1/1 Test #7: age-engine-body-emit ... Passed`，100% tests passed out of 1。未跑全量 CTest / `pnpm test`。
未改 `body_abi`，因此未跑 `age-engine-body-abi`。

### 2.3 全量 5,550 组（两次）

```bash
out/bin/age_engine_body_emit_gen \
  corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  .tmp/age-abi-all/groups.tsv \
  .tmp/age-codegen/s1b-direct-out-a \
  .tmp/age-abi-all/manual-overrides.tsv \
  .tmp/age-abi-all/group-ranges.tsv
# 同命令写 .tmp/age-codegen/s1b-direct-out-b
```

stdout（a/b 相同）：

```
input_rows=5550
status_emitted_auto=1269
status_emitted_local_manual=3946
status_manual_function=335
manual_spots_local=54636
manual_rows=54971
output_parts=16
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

### 2.4 16 个 part 分别编译

```bash
for f in .tmp/age-codegen/s1b-direct-out-a/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/s1b-direct-out-a "$f"
done
```

结果：16/16 exit 0、stderr 空（0 warning）。编译器：Apple clang 17.0.0（arm64-apple-darwin25.3.0）。

### 2.5 驱动自检（生成时）

- `functions.hpp` 原型 5,550 条，全部以 `;` 结尾，与 `render_prototype`/`BodyAbiResolution` 逐条相同；
  part 内不得出现原型行。
- 5,550 个定义恰好各在 1 个 part：逐 part 定义签名与期望逐条相同，跨 part 总数 = 5,550，
  且每个 group 的完整定义文本在该 part 中存在。
- 16 个 part 均含 `#include "functions.hpp"`、`#include "support.hpp"`、`// part NN/16 ...` 头注释。
- `part` 分配单调、覆盖 00..15、每 part 非空；`manifest.tsv` 末尾 `part` 列写 `functions_NN.cpp`。

## 3. 输出形状与 16 路拆分

- 每个 part 头：`// part NN/16 EA [0x........, 0x........] groups=K decoded_insns=N`；
  区间两端为 part 内首/末组的 entry EA（闭区间，group 按 EA 升序连续）。
- part 内容：`#include "functions.hpp"` + `#include "support.hpp"` + `namespace age::generated` 内定义；
  原型只在 `functions.hpp` 出现一次。
- 切点：按 EA 升序累计 `decoded_insns`，目标为 `total*(part+1)/16`；确定性、不重排组；
  `part_05`/`part_15` 组数差异大但 decoded_insns 仍在 21k 附近（按 decoded 均衡的必然结果）。
- `manifest.tsv` 列不变，末尾追加 `part`；`manual.tsv` 未变。

| part | EA 区间（首/末组 entry） | groups | decoded_insns |
|---|---|---:|---:|
| functions_00.cpp | 0x00401000 .. 0x00411BC0 | 321 | 21456 |
| functions_01.cpp | 0x00412290 .. 0x004258F0 | 323 | 21484 |
| functions_02.cpp | 0x00425980 .. 0x00436D50 | 344 | 21439 |
| functions_03.cpp | 0x00436DA0 .. 0x00450A10 | 172 | 21453 |
| functions_04.cpp | 0x00450B50 .. 0x0045FF00 | 231 | 21692 |
| functions_05.cpp | 0x00461A10 .. 0x00474F60 | 45 | 21387 |
| functions_06.cpp | 0x00475450 .. 0x00484670 | 525 | 21351 |
| functions_07.cpp | 0x00484740 .. 0x00495610 | 271 | 21436 |
| functions_08.cpp | 0x004957F0 .. 0x004A6EE0 | 153 | 21428 |
| functions_09.cpp | 0x004A7170 .. 0x004BA310 | 245 | 21564 |
| functions_10.cpp | 0x004BA6B0 .. 0x004C9EC0 | 423 | 21339 |
| functions_11.cpp | 0x004C9EF0 .. 0x004D81B0 | 459 | 21712 |
| functions_12.cpp | 0x004D87F0 .. 0x004E7480 | 175 | 21199 |
| functions_13.cpp | 0x004E74B0 .. 0x004F661F | 531 | 21730 |
| functions_14.cpp | 0x004F6E1E .. 0x00505939 | 406 | 21178 |
| functions_15.cpp | 0x00505966 .. 0x005C36C9 | 926 | 21455 |

- 生成体形状：`std::uint32_t eax/ecx/edx/ebx/esi/edi = 0;`（仅非参数寄存器，参数不重复声明）；
  无 flags 变量；指令直接 `reg = ...;`；`push` 用函数级 `std::uint32_t pN` 快照（跨块 pending 传播可见）；
  算术/移位等需要旧操作数时使用一次性 `tN` 临时值；控制流只留 `L_<EA>` + `goto`；`[ebp+8+4k]`→`argN`
  （支持 slot 内 byte offset 的读写合并）；`[ebp-d]`→`rt::frame_base() + ...`；`esp/ebp` 不物化。

## 4. status 分布与汇总

| status | 组数 | 局部 spots | decoded | lowered |
|---|---:|---:|---:|---:|
| emitted_auto | 1269 | 0 | 20301 | 20301 |
| emitted_local_manual | 3946 | 54636 | 257415 | 206943 |
| manual_function | 335 | 0 | 65587 | 0 |
| 合计 | 5550 | 54636 | 343303 | 227244 |

（decoded/lowered 按 manifest 逐组汇总；manual_function 的 decoded 为检查到时的解码计数。）

notes（manifest）：`no_ret=635`、`fallthrough_return=61`、`extent_incomplete=41`、`ret_imm_conflict=18`。
（`ret_value_undefined` 随 S1a definedness 模型一起删除。）

整函数 manual：

| whole reason | 组数 |
|---|---:|
| frame_register_read | 215 |
| frame_modified | 98 |
| unsupported_control_flow | 20 |
| decode_failed | 2 |

## 5. 局部 manual spot：按 reason 汇总与 top (reason,class,form)

局部 spot 共 54,636（manual.tsv 共 54,971 行，其中整函数行 335）。

| reason | spots | distinct funcs |
|---|---:|---:|
| fp_or_vector | 15782 | 494 |
| call_args_unconsumed | 7667 | 1280 |
| arg_address_taken | 5007 | 1089 |
| push_surplus | 4710 | 1422 |
| indirect_call | 4325 | 1379 |
| call_arg_missing | 4123 | 1076 |
| pop_without_push | 3953 | 1697 |
| push_cross_block | 1773 | 602 |
| op_unsupported | 1423 | 502 |
| flag_prev_no_produce | 1289 | 728 |
| frame_slot_unknown | 1156 | 168 |
| segment_override | 739 | 608 |
| esp_relative | 613 | 505 |
| shift_variable | 462 | 87 |
| indirect_jump | 443 | 431 |
| flag_prev_not_adjacent | 251 | 150 |
| string_op | 244 | 127 |
| atomic_op | 209 | 141 |
| unknown_target | 199 | 140 |
| frame_indexed | 130 | 23 |
| form_unsupported | 95 | 32 |
| callee_abi_unsupported | 43 | 29 |

Top 25（按 spot 数；`distinct funcs` 见左列括号内）：

| spots | funcs | reason | class | form |
|---:|---:|---|---|---|
| 5025 | 1043 | call_args_unconsumed | gp | push(r32) |
| 4932 | 1084 | arg_address_taken | gp | lea(r32,m_ebp32) |
| 4123 | 1076 | call_arg_missing | gp | call |
| 3951 | 1697 | pop_without_push | gp | pop(r32) |
| 3649 | 1245 | push_surplus | gp | push(r32) |
| 2695 | 853 | indirect_call | gp | call(r32) |
| 2347 | 607 | call_args_unconsumed | gp | push(imm) |
| 1581 | 156 | fp_or_vector | x87 | fstp(m_ebp32) |
| 1483 | 112 | fp_or_vector | x87 | fld(m_mem32) |
| 1408 | 198 | fp_or_vector | x87 | fld(m_ebp32) |
| 1376 | 630 | indirect_call | gp | call(m_abs32) |
| 1250 | 529 | push_cross_block | gp | push(r32) |
| 943 | 49 | fp_or_vector | x87 | fst(m_mem32) |
| 939 | 136 | fp_or_vector | x87 | fstp(m_mem32) |
| 904 | 469 | push_surplus | gp | push(imm) |
| 791 | 52 | fp_or_vector | x87 | fmul(st,st) |
| 735 | 607 | segment_override | gp | mov(m_fs32,r32) |
| 529 | 87 | fp_or_vector | x87 | fxch(st) |
| 510 | 463 | esp_relative | gp | mov(r32,m_esp32) |
| 510 | 119 | fp_or_vector | x87 | fstp(st) |
| 494 | 176 | push_cross_block | gp | push(imm) |
| 441 | 323 | flag_prev_no_produce | gp | jz(rel) |
| 438 | 307 | flag_prev_no_produce | gp | jnz(rel) |
| 433 | 79 | fp_or_vector | x87 | fld(st) |
| 399 | 129 | fp_or_vector | x87 | fstp(m_esp32) |

`form_unsupported`（95）明细：`shift width` 68（非 32 位移位，S1c）、`register class` 12、`stack_arg_width_gt32` 11、
`movzx destination` 4（movzx 到 Gpr16，S1c）。S1a 的 `stack_arg_unaligned` 已通过 slot+byte-offset 读写合并消除。

## 6. 关键类前后对比（S1a → 本次）

| 类 | S1a spots/funcs | 本次 spots/funcs | 说明 |
|---|---:|---:|---|
| direct_call_unsupported | 15267 / 3445 | 0 / 0 | 改为 typed direct call（生成 15,202 条 `eax = guest_fn_*`，另有 1,585 条 `return guest_fn_*` 尾调用） |
| unknown_target | 1750 / 718 | 199 / 140 | 直接尾跳已接；剩余为不在组索引/未生成 ABI 的直接目标 |
| callee_abi_unsupported | —（S1a 无） | 43 / 29 | 目标在索引但 ABI 不可用（label/非 generated/>32 位栈参） |
| undefined_value（全部） | 6052 / 2542 | 0 / 0 | reason 删除；见 `flag_prev_*` |
| undefined_value push | 3108 / 1860 | 0 / 0 | 无 definedness 模型；push 一律快照 `pN` |
| undefined_value phi | 1750 / 956 | 0 / 0 | phi 整体删除 |
| pop_without_push | 7223 / 2965 | 3953 / 1697 | 保存对（跨块/跨 call）已免掉大部分；残量解释见 §10 |
| push_cross_block | 3123 / 1247 | 1773 / 602 | pending 跨 trivial 边传播后回落；join 处仍显式 manual |
| indirect_call | 4325 / 1379 | 4325 / 1379 | S2b，本轮不做 |
| flag_producer_unsupported | 1792 / 627 | 0 / 0 | reason 删除；见下两行 |
| flag_prev_no_produce | — | 1289 / 728 | 前一条不是生产者/未产出所需 bit |
| flag_prev_not_adjacent | — | 251 / 150 | 消费者在块首，无同块紧邻前一条 |
| form_unsupported | 202 / 61 | 95 / 32 | 16 位 `movzx(r32,m_ebp16)`/非对齐栈参已扩；剩余见 §5 |
| call_args_unconsumed | — | 7667 / 1280 | 新增：manual/indirect call 消费的 pending push 记账（不静默清） |
| push_surplus | —（S1a 无该类统计） | 4710 / 1422 | typed call 的 pending 多于 callee 栈参（多为冻结 ABI 少报栈参） |
| call_arg_missing | — | 4123 / 1076 | typed call 的 pending 不足（join 处 pending 不传播/ABI 差异） |

整函数 manual：S1a `frame_modified=104` → 本次 `98`；其余不变（215/20/2）。
status：auto 377→1269，local manual 4832→3946，manual_function 341→335。

## 7. 生成样例（全文来自 s1b-direct-out-a）

### 7.1 带 jcc 与紧邻 flag 提取（0x00409D10，functions_00.cpp）

```cpp
// 0x00409D10 sub_409D10 kind=proc
// status=emitted_auto abi=auto params=std::uint32_t ecx cleanup=Caller ret_imm=0 return_unconfirmed=true
std::uint32_t guest_fn_00409D10(std::uint32_t ecx)
{
    std::uint32_t eax = 0;
    std::uint32_t edx = 0;
    std::uint32_t ebx = 0;
    std::uint32_t esi = 0;
    std::uint32_t edi = 0;
L_00409D10: {
    eax = ecx;
    std::uint32_t t0 = rt::rd32(eax + 0x00000014u);
    std::uint32_t t1 = 0x00000010u;
    std::uint32_t t2 = ((t0 - t1) & 0xffffffffu);
    if (t0 < t1) {
        goto L_00409D1A;
    }
    goto L_00409D18;
}
L_00409D18: {
    eax = rt::rd32(eax);
    goto L_00409D1A;
}
L_00409D1A: {
    return eax;
}
}
```

（`cmp; jb`→ `if (t0 < t1)`；没有 `cf`/`zf` 变量；`jb` 需要的 CF 直接由前一条 cmp 的 `t0 < t1` 生成。）

### 7.2 带 direct call / tail call（0x004EDBDE，functions_13.cpp）

```cpp
// 0x004EDBDE start kind=collapsed
// status=emitted_auto abi=auto params=none cleanup=Caller ret_imm=0 return_unconfirmed=true
std::uint32_t guest_fn_004EDBDE()
{
    std::uint32_t eax = 0;
    std::uint32_t ecx = 0;
    std::uint32_t edx = 0;
    std::uint32_t ebx = 0;
    std::uint32_t esi = 0;
    std::uint32_t edi = 0;
L_004EDBDE: {
    eax = guest_fn_005044C4();
    return guest_fn_004EDA71();
}
}
```

### 7.3 带 manual（0x004BC2A8，functions_10.cpp）

```cpp
// 0x004BC2A8 j_VerQueryValueA kind=collapsed
// status=emitted_local_manual abi=auto params=std::uint32_t ecx cleanup=Caller ret_imm=0 return_unconfirmed=true
std::uint32_t guest_fn_004BC2A8(std::uint32_t ecx)
{
    std::uint32_t eax = 0;
    std::uint32_t edx = 0;
    std::uint32_t ebx = 0;
    std::uint32_t esi = 0;
    std::uint32_t edi = 0;
L_004BC2A8: {
    // MANUAL @0x004BC2A8 jmp: indirect_jump
    return eax;
}
}
```

manual call 的 pending 记账样例（0x00401610 片段）：`// MANUAL @0x00401627 call: indirect_call` 的 manual.tsv detail 含
`pending_push=0x00401617,...,0x00401626`，这些 push 在 manual.tsv 中各自有 `call_args_unconsumed`/`manual_call_args` 行，
且不计入 lowered；同一函数 0x00401636 的直接调用生成 `eax = guest_fn_004E7C41(p7, p6, 0x00000000u);`
（第三个栈参在冻结 ABI 中缺失，记 `call_arg_missing`，显式 0 占位）。

## 8. 守卫与变异实测

守卫（`age-engine-body-emit`）覆盖：直译寄存器名/参数改名/非参数初始化；jz/jnz/ja/jb/jl/jg 的**精确条件与真/假边**；
OF/SF 公式、8/16 位 sign bit、sar 有符号性；`flag_prev_no_produce`/`flag_prev_not_adjacent`（cmp;mov;jz、块首 jcc、
inc 缺 CF、mul 缺 ZF、call 后 jcc）；direct call/tail call 参数顺序与 EAX 返回；import shim 逆序参数与 ImportUse；
manual call 的 pending 记账与保存 push 不被吞；`push ecx` 非 dummy；保存对栈序（`push ebx; pop ecx; pop ebx`）；
Sbb/Setcc/Rol/Mul/Div/Idv；movsx class=gp；stack byte offset 读写；body_abi read-clear 交叉守卫；determinism；
以及全部生成文本的禁词扫描（禁 `r_eax`/`f_cf`、FENV/MXCSR/x87/SSE 状态词、`vN`/`phi`、`cf..af` 变量名）。

变异实测（全部改动已还原；还原后源文件 sha256 与备份一致；收工重新构建 + 守卫绿）：

1. `tables.cpp` `Cond::Ne: negate(zf)` → `zf`：守卫 exit 1，
   `FAIL jcc jnz: exact condition + true edge`（jne 反向被抓住）。已还原。
2. `lower.cpp` typed direct call 生成 `eax = guest_fn_...` → `eax = mutated_fn_...`：守卫 exit 1，
   `FAIL direct call: typed call with register then stack arguments`。已还原。
3. `lower.cpp` `read_reg` 32 位结果 `result.expr = name` → `"v0"`：守卫 exit 1，11 条失败，含
   `FAIL register direct: eax = ecx`、`FAIL forbidden token ...: v0`。已还原。

源文件备份/还原校验：
`tables.cpp 1266a2bd63a19c6a4cd6e2e1f333286e56f989f14d511812fa697fe7e17f3b44`、
`lower.cpp f44af2bce9535b4d7126f5d4b7680249ebb04636f87463db085a0250d831e56e`（前后一致）。

## 9. 编译与哈希

- `c++ -std=c++20 -fsyntax-only` 对 16 个 part 全部 exit 0、0 warning。
- 两跑（s1b-direct-out-a / -b）20 个产物全部 `sha256 SAME`：

| 文件 | sha256（a/b 相同） |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` |
| manifest.tsv | `a95af3d8f0468dc4d9033f3954ba895308dcc9fe1573d84c398f4dbd38dc1ae5` |
| manual.tsv | `c489212594f28def3fb768587b58756c82827a300dbefdca835411fbf8a498c1` |
| functions_00.cpp | `8eef083866d11a1c840320dcd3f407d89d6f727aebb21a9fa1efa9627cecca36` |
| functions_01.cpp | `e7cc21cae3061734547d79719851199616ad5c529c87eb931c3edf658a2e6dcd` |
| functions_02.cpp | `c25bb5b8eef285650bbe9589f3300b9f1cc70a3c9d24553c8cafcda12abfe534` |
| functions_03.cpp | `25c9cd33396ed98ab80cdd736b25f60086431f3bf5c49e49197d7a7b1e7e3f9c` |
| functions_04.cpp | `b1af637d299dbb5c97215a43ae3aef4ea3574bec1a4ae51d6780ff4f774bf656` |
| functions_05.cpp | `28e56b4fec843e157a606bf191bb1ac59dd13aed9f78fe2a77c6360e5a5297c8` |
| functions_06.cpp | `b75357a31626198f59124e837e1b482d4027368b283e50f1c031516b1ba79da2` |
| functions_07.cpp | `ae865b10b0bb021bf2a609cfeaf6192b655f4965cd16461f2c5f06988d684570` |
| functions_08.cpp | `2f9365a1b9c1d9bedeb74038934019f75e761302d2ad2a9cf636b16cb1a41f39` |
| functions_09.cpp | `062778c7626a22039eceaf00fd15db77829790e473dedabf90674fb89f4c6ffb` |
| functions_10.cpp | `037de1a77cd5d2b3d259a3d8bc68c3529cdbdd3e388cc9cad3aadb8a9ba748d9` |
| functions_11.cpp | `d47228381b50825d602196bb17b7081dca1995b1fb6f6088d4b8a9f4c40c981a` |
| functions_12.cpp | `4ceb4ed97119113471dbcdf8e583dcc3307b6331bd9bf8075e71ddf3761e6c8a` |
| functions_13.cpp | `cd77ec5f6b243515aafd921fdefbc4eabdd5c523c9878a7828364fb47e92cb3f` |
| functions_14.cpp | `2ec4f56e3d3921c923a8f81784a8735b86e5476c4fc594299750dfd746a997b6` |
| functions_15.cpp | `415e979e230c918b845b537fffa5589cb3471292b53c52b2c3acc9d318db56ae` |

（`support.hpp` 与 S1a 相同：本轮 0 个 import thunk 组，shim 重载数为 0。）

## 10. 没做 / 残量解释 / 待裁决

### 10.1 仍按合同不做（manual 已计数）

- 间接 call/jmp（`indirect_call` 4325/1379、`indirect_jump` 443/431）→ S2b（typed handle 表）。
- `Imul/Adc/Movsx/Not`（需 decode 增 Op）→ S2a；本轮 `op_unsupported` 1423/502 中 `imul*` 合计 870/298（各 form 见 manual.tsv）等。
- x87/SSE/MMX（`fp_or_vector` 15782/494）、string、atomic、segment override、`[esp...]`、
  LEA 取 frame/参数地址（`arg_address_taken` 5007/1089）、变量移位（`shift_variable` 462/87）。
- `flag_cross_block` / flag 局部变量模型：按 §12 不实现（跨块/复用一律 manual）。

### 10.2 残量解释

- **`pop_without_push` 3953/1697**（S1a 7223/2965）：已做函数级栈式配对（覆盖跨块/跨 call、循环中性处理），
  残量组成（按 .lst 反查目标寄存器）：`ECX 865`、`EAX 3`、已知 callee-saved `EBX 363 / ESI 710 / EDI 660`，
  其余 1352 条 spot 地址不在 IDA 列出的指令行（COLLAPSED/overlay chunk）。原因：
  1. `push ecx` dummy 特判已删除（§10.1.1），`pop ecx` 在 pending 被调用清空后自然无匹配，保留显式 manual；
  2. 保存对采用“push 之前该寄存器未被写、且 ABI 参数寄存器在 push/pop 间未被写”的安全条件；
     不满足时保守不跳过（避免把非入口值错误恢复成 0），这类 pop 转入 manual；
  3. 冻结 ABI 少报栈参的调用使参数 push 未在 save 扫描中被跳过（见下 `push_surplus` / `call_arg_missing`）；
     本轮已用 `max(callee ABI 栈槽数, 当前调用区段 push 数 - 前导 callee-saved prefix)` 缓解，仍有残量；
  4. loop/join 处多路径栈不一致时保守不配对。
- **`call_arg_missing` 4123/1076 与 `push_surplus` 4710/1422**：typed call 的 pending 在基本块 join 处不传播
  （§10.1.4 仅唯一前驱/唯一后继传播）以及冻结 ABI 的栈参与调用点 push 数量不一致。均已显式记账
  （缺参 0 占位 + `call_arg_missing`；多余 push `push_surplus` + `manual_call_args` 记账），不静默。
- **`call_args_unconsumed` 7667/1280**：manual/indirect call 消费的 pending push 全部逐条记账，
  并列入 call spot 的 `pending_push=` detail；这些 push 不计入 lowered。
- **`unknown_target` 199/140、`callee_abi_unsupported` 43/29**：直接目标不在索引 / ABI 不可用；统一 manual。
- **`flag_prev_no_produce` 1289/728、`flag_prev_not_adjacent` 251/150**：按 §12 的相邻规则阻塞；
  旧 `flag_*`/`undefined_value` reason 已从 enum/TSV 消失。

### 10.3 待裁决 / 下一步建议

1. 折叠 ABI 少报栈参导致的 `call_arg_missing`/`push_surplus`：是否需要把 sidecar 的 `INSN` 并进 ABI scan、
   或对未识别调用点做更宽的参数簇推断（当前按冻结签名与 §11/§12 口径保守）。
2. 保存对是否放宽“push 前无写”条件（会提高命中，但需要为保存值建副本或改变“pop = 0”的语义）；
   当前选择保守不配对并显式 manual。
3. `pop_without_push` 与 pending 在 join 处的残量：若 >20 需要自动化，下一步应做 CFG 相关 pending/保存对
   dataflow（仍不引入寄存器 phi/活性），而不是逐点特判。
4. `form_unsupported` 剩余：非 32 位移位 68（需确定是否扩到 8/16 位）、segment 寄存器 mov 12、>32 位栈参 11、
   movzx→Gpr16 4；建议归 S1c/S2a 先出 census 再决定。
5. import thunk 组在冻结 5,550 中为 0；空 shim 代码路径已实现并由 guard 覆盖（ImportUse/arity/去重），
   但本轮全量未产生 shim 实例。

## 11. 结论性口径（写进合同的取舍）

- 非参数寄存器入口 = 0；ABI 参数名 = 寄存器名（不重复声明）；`esp/ebp` 不物化。
- flags 不存储；消费者只看同块紧邻前一条指令产出的 bits；未产出所需 bit → manual（`flag_prev_no_produce`）；
  块首 → `flag_prev_not_adjacent`；不跨 call/块/指令追溯。
- call 后 ECX/EDX/flags 不改写（typed call 只 `eax = callee(...)`）；guest 合法代码不应依赖 caller-saved 跨调用值。
- 结构跳过（prologue/epilogue/sub esp 等）与普通指令一样会“占据前一条指令”位置：
  其后的 flags 消费者按相邻规则得到 manual，不会误用更早的 flags。
- 保存对：配对 push 不读值/不进 pending；配对 pop 对非 ABI 参数赋 0、对 ABI 参数寄存器按“参数即寄存器变量”
  不再重复赋值（安全条件已在配对时验证）；不匹配 → 普通 pending pop 或 manual。
