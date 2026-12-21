# age-engine body C++ emitter — S1a 交付报告

日期：2026-12-21（Asia/Shanghai）。HEAD：`75e5b935`。范围：只读冻结输入 + `apps/age-engine` 的 S1a emit 库/驱动/合成守卫。

## 0. 结论

- 全量 5,550 组生成成功：`emitted_auto=377`、`emitted_local_manual=4832`、`manual_function=341`；每个组在 `functions.cpp` 里都有原型与定义（各 5,550 条，签名同源）。
- 局部 manual spot 共 67483 个（`manual.tsv` 共 67824 行，其中整函数行 341）。decoded 合计 343303，lowered 合计 213417。
- 生成物可独立语法检查：`c++ -std=c++20 -fsyntax-only -I out-a out-a/functions.cpp` 退出码 0、0 warning（Apple clang 17.0.0 / arm64-apple-darwin25.3.0）。
- 两跑逐字节相同：4 个产物 sha256 全 SAME（见 §4）。
- 具名守卫 `age-engine-body-emit`：1/1 通过（合成字节夹具，不跑全量 CTest）。
- 未 commit；`git status` 仅新增/修改本任务允许的文件（见 §1）。

## 1. 改动文件

- 新增 `apps/age-engine/src/codegen/emit/`:
  - `emit.h`（公共 API/数据模型）、`emit.cpp`（reason/status 名称与入口）
  - `lower.h`、`lower.cpp`（自建最小块、值/定义性/phi、内存/栈参、同块 cmp/test→jcc、结构跳过、control flow、manual 记录）
  - `tables.h`、`tables.cpp`（S1a op/flags 表、class/form 机械分类）
  - `render.cpp`（typed 签名/原型/support.hpp）
- 新增 `apps/age-engine/tests/body_emit_gen.cpp`（两趟驱动：ABI resolution + 全量生成）
- 新增 `apps/age-engine/tests/body_emit_guard.cpp`（合成字节守卫）
- 修改 `apps/age-engine/CMakeLists.txt`：只在文件末尾追加 `age_engine_emit` 库、`age_engine_body_emit_gen`、`age_engine_body_emit_guard` 与顶层无条件 CTest `age-engine-body-emit`（32 行）。

⛔ 未改 `ir.h` / `decode.cpp` / `validator.*` / `body_abi.*` / 既有 tests / 其它源码 / docs / data / corpus；未起 `out-*`；生成物全部在 `.tmp/`。

## 2. 构建与具名测试

构建命令（先重 configure；CMakeLists 追加后自动 reconfigure）：

```bash
cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
```

结果：两个 target 构建成功（exit 0）。

具名 CTest：

```bash
ctest --test-dir out -R age-engine-body-emit --output-on-failure
```

结果：`1/1 Test #7: age-engine-body-emit ... Passed`，`100% tests passed out of 1`。

守卫覆盖（合成字节，无资产）：标准栈帧 mov/leave/ret；同块 cmp→jz/jnz 融合与 phi 边；`cmp; sub esp; jz` 使 flags 失效；8/16 位 partial write 合并与父值未定义；直接 call 在 S1a 记 manual（typed 原型/定义签名仍输出，且不生成 guest 调用/FFI）；import thunk 整函数 manual；间接 call；x87/atomic 的 class/form；`fldcw`/`fnstcw` 等禁词 mnemonic 不进入 C++ 注释（TSV 保留）；support.hpp 去重排序/全部 inline/#pragma once；phi 边未定义；入口 block 有前驱时的 entry phi；低于 entry 的 range 与不可达块；read-clear（xor 清零、push ecx dummy）；frameless/标准帧的 frame 检查；`pop ebx` 空 pending 是 manual；非 epilogue `mov esp,ebp` 整函数 manual；间接/出界 jmp；no_ret/缺少返回值 notes；esp-relative/segment override 的 class/form；imm 移位与变量移位/&31；栈参 aligned slot、非对齐、未声明、>32 位；typed 64 位栈参；ABI notes；两跑确定性；生成文本禁词扫描（含注释）。

## 3. 全量 5,550 组生成

命令（PE 为只读 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`）：

```bash
out/bin/age_engine_body_emit_gen <PE> .tmp/age-abi-all/groups.tsv .tmp/age-codegen/s1a-out-a \
  .tmp/age-abi-all/manual-overrides.tsv .tmp/age-abi-all/group-ranges.tsv
```

stdout 读数：

```
input_rows=5550
status_emitted_auto=377
status_emitted_local_manual=4832
status_manual_function=341
manual_spots_local=67483
manual_rows=67824
prototypes=5550
definitions=5550
whole_reason_decode_failed=2
whole_reason_frame_modified=104
whole_reason_frame_register_read=215
whole_reason_unsupported_control_flow=20
```

### 3.1 status 分布

| status | 组数 | 占比 | 局部 spots | decoded | lowered |
|---|---:|---:|---:|---:|---:|
| emitted_auto | 377 | 6.79% | 0 | 3345 | 3345 |
| emitted_local_manual | 4832 | 87.06% | 67483 | 274223 | 210072 |
| manual_function | 341 | 6.14% | 0 | 65735 | 0 |
| 合计 | 5550 | 100.00% | 67483 | 343303 | 213417 |

按 kind 的 status（proc/collapsed/label）：

| kind | emitted_auto | emitted_local_manual | manual_function |
|---|---:|---:|---:|
| proc | 299 | 3274 | 240 |
| collapsed | 78 | 1499 | 99 |
| label | 0 | 59 | 2 |

其它：`abi_source` = auto 4713 / manual 837（与骨架 4713 auto_body / 837 manual group 一致）；import thunk 0 组；label-only 61 组全部走同一 lowering（59 local / 2 whole）。

### 3.2 每组 decoded / lowered / manual spot

- 每组的逐项数值在 `manifest.tsv`（列 `decoded_insns` / `lowered_insns` / `manual_spots` / `primary_reason` / `notes`），本报告附录 A 也完整列出 5,550 行。
- 汇总：decoded 合计 343303，lowered 合计 213417，局部 manual spot 合计 67483；局部 spot 中位 5.0，最大 1051。
- 0 个局部 spot 的组 718（含 emitted_auto 与 manual_function）；1 个 spot 的组 955。
- whole manual 的 `decoded_insns` 是解码到/检查到时的计数，`lowered_insns=0`；decode_failed 的 decoded 是失败前已解码数。

### 3.3 按 (reason, class, form) 的 spot 数与 distinct 函数数

局部 spot（`action != whole_function`）共 463 个 `(reason,class,form)` 三元组。Top 50（按 spot 数）：

| spots | distinct funcs | reason | class | form |
|---:|---:|---|---|---|
| 15267 | 3445 | direct_call_unsupported | gp | call(sym) |
| 7221 | 2965 | pop_without_push | gp | pop(r32) |
| 4932 | 1084 | arg_address_taken | gp | lea(r32,m_ebp32) |
| 3108 | 1860 | undefined_value | gp | push(r32) |
| 2695 | 853 | indirect_call | gp | call(r32) |
| 2591 | 1187 | push_cross_block | gp | push(r32) |
| 1750 | 956 | undefined_value | gp | phi |
| 1720 | 709 | unknown_target | gp | jmp(rel) |
| 1581 | 156 | fp_or_vector | x87 | fstp(m_ebp32) |
| 1483 | 112 | fp_or_vector | x87 | fld(m_mem32) |
| 1408 | 198 | fp_or_vector | x87 | fld(m_ebp32) |
| 1376 | 630 | indirect_call | gp | call(m_abs32) |
| 943 | 49 | fp_or_vector | x87 | fst(m_mem32) |
| 939 | 136 | fp_or_vector | x87 | fstp(m_mem32) |
| 791 | 52 | fp_or_vector | x87 | fmul(st,st) |
| 765 | 382 | flag_producer_unsupported | gp | jnz(rel) |
| 735 | 607 | segment_override | gp | mov(m_fs32,r32) |
| 702 | 234 | flag_producer_unsupported | gp | jz(rel) |
| 529 | 87 | fp_or_vector | x87 | fxch(st) |
| 510 | 463 | esp_relative | gp | mov(r32,m_esp32) |
| 510 | 119 | fp_or_vector | x87 | fstp(st) |
| 503 | 182 | push_cross_block | gp | push(imm) |
| 433 | 79 | fp_or_vector | x87 | fld(st) |
| 399 | 129 | fp_or_vector | x87 | fstp(m_esp32) |
| 393 | 153 | op_unsupported | gp | imul(r32,r32) |
| 344 | 52 | fp_or_vector | x87 | faddp(st,st) |
| 332 | 45 | fp_or_vector | x87 | fst(m_ebp32) |
| 331 | 331 | indirect_jump | gp | jmp(m_abs32) |
| 329 | 88 | fp_or_vector | x87 | fild(m_ebp32) |
| 296 | 82 | fp_or_vector | x87 | fnstsw(r16) |
| 295 | 123 | frame_slot_unknown | gp | mov(m_ebp32,r32) |
| 278 | 101 | frame_slot_unknown | gp | mov(r32,m_ebp32) |
| 271 | 30 | fp_or_vector | x87 | fadd(m_mem32) |
| 259 | 22 | fp_or_vector | x87 | fadd(m_ebp32) |
| 246 | 33 | fp_or_vector | x87 | fsub(m_mem32) |
| 233 | 160 | indirect_call | gp | call(m_mem32) |
| 228 | 59 | shift_variable | gp | shl(r32,r8) |
| 218 | 36 | fp_or_vector | x87 | fmul(m_mem32) |
| 210 | 52 | fp_or_vector | x87 | fmulp(st,st) |
| 207 | 1 | undefined_value | gp | movzx(r32,m_mem8) |
| 205 | 29 | fp_or_vector | x87 | fmul(m_ebp32) |
| 200 | 132 | fp_or_vector | x87 | fldz() |
| 182 | 104 | string_op | string | rep:movsd() |
| 170 | 69 | op_unsupported | gp | imul(r32,r32,imm) |
| 168 | 4 | undefined_value | gp | test(r32,r32) |
| 166 | 95 | flag_producer_unsupported | gp | jns(rel) |
| 164 | 130 | op_unsupported | gp | sbb(r32,r32) |
| 162 | 8 | op_unsupported | gp | setnle(r8) |
| 161 | 96 | fp_or_vector | x87 | fld1() |
| 154 | 58 | fp_or_vector | x87 | fmul(m_abs64) |

Top 25（按 distinct 函数数）：

| distinct funcs | spots | reason | class | form |
|---:|---:|---|---|---|
| 3445 | 15267 | direct_call_unsupported | gp | call(sym) |
| 2965 | 7221 | pop_without_push | gp | pop(r32) |
| 1860 | 3108 | undefined_value | gp | push(r32) |
| 1187 | 2591 | push_cross_block | gp | push(r32) |
| 1084 | 4932 | arg_address_taken | gp | lea(r32,m_ebp32) |
| 956 | 1750 | undefined_value | gp | phi |
| 853 | 2695 | indirect_call | gp | call(r32) |
| 709 | 1720 | unknown_target | gp | jmp(rel) |
| 630 | 1376 | indirect_call | gp | call(m_abs32) |
| 607 | 735 | segment_override | gp | mov(m_fs32,r32) |
| 463 | 510 | esp_relative | gp | mov(r32,m_esp32) |
| 382 | 765 | flag_producer_unsupported | gp | jnz(rel) |
| 331 | 331 | indirect_jump | gp | jmp(m_abs32) |
| 234 | 702 | flag_producer_unsupported | gp | jz(rel) |
| 198 | 1408 | fp_or_vector | x87 | fld(m_ebp32) |
| 182 | 503 | push_cross_block | gp | push(imm) |
| 160 | 233 | indirect_call | gp | call(m_mem32) |
| 156 | 1581 | fp_or_vector | x87 | fstp(m_ebp32) |
| 153 | 393 | op_unsupported | gp | imul(r32,r32) |
| 136 | 939 | fp_or_vector | x87 | fstp(m_mem32) |
| 132 | 200 | fp_or_vector | x87 | fldz() |
| 130 | 164 | op_unsupported | gp | sbb(r32,r32) |
| 129 | 399 | fp_or_vector | x87 | fstp(m_esp32) |
| 123 | 295 | frame_slot_unknown | gp | mov(m_ebp32,r32) |
| 119 | 510 | fp_or_vector | x87 | fstp(st) |

spot 数 >20 的三元组共 165 个，完整清单见附录 C。

按 reason 汇总（局部 spot）：

| reason | spots | distinct funcs |
|---|---:|---:|
| fp_or_vector | 15782 | 494 |
| direct_call_unsupported | 15267 | 3445 |
| pop_without_push | 7223 | 2965 |
| undefined_value | 6052 | 2542 |
| arg_address_taken | 5007 | 1089 |
| indirect_call | 4325 | 1379 |
| push_cross_block | 3123 | 1247 |
| op_unsupported | 2597 | 814 |
| flag_producer_unsupported | 1792 | 627 |
| unknown_target | 1750 | 718 |
| frame_slot_unknown | 1138 | 161 |
| segment_override | 739 | 608 |
| esp_relative | 601 | 505 |
| shift_variable | 461 | 86 |
| indirect_jump | 443 | 431 |
| string_op | 244 | 127 |
| flag_cross_block | 228 | 137 |
| atomic_op | 209 | 141 |
| form_unsupported | 202 | 61 |
| flag_unsupported_bit | 170 | 64 |
| frame_indexed | 130 | 23 |

### 3.4 整函数 manual 原因分布与 EA

| whole reason | 组数 |
|---|---:|
| frame_register_read | 215 |
| frame_modified | 104 |
| unsupported_control_flow | 20 |
| decode_failed | 2 |

- `decode_failed`（2）：0x004E74B0 0x004E78E0
- `frame_modified`（104）：0x00401100 0x004137D1 0x0041B640 0x0043E9F0 0x00454A20 0x00457CE0 0x0045F1B0 0x00479A80 0x0047F930 0x00484760 0x00491060 0x00499290 0x004B0360 0x004B5500 0x004D6E60 0x004D7000 0x004D9AC0 0x004DA000 0x004DB810 0x004DBAE0 0x004DC7D0 0x004DC9C0 0x004DD1B0 0x004DD310 0x004DFD20 0x004E0DC0 0x004E16D0 0x004E2130 0x004E2A30 0x004E3EE0 0x004E7007 0x004E7034 0x004E71D4 0x004E73EB 0x004E7480 0x004E7811 0x004E7D90 0x004E8030 0x004E8070 0x004E82C0 0x004E82F6 0x004E9C30 0x004E9C70 0x004E9D60 0x004E9DA0 0x004E9F5D 0x004EA1E0 0x004EAB30 0x004EC897 0x004ECDE0 0x004ECE20 0x004ED080 0x004ED410 0x004ED450 0x004EDA71 0x004EE490 0x004EE7A5 0x004EED00 0x004EED3C 0x004EEE60 0x004EF131 0x004EFA56 0x004EFA89 0x004EFABF 0x004EFAF5 0x004EFB2E 0x004EFD38 0x004EFFA7 0x004F0143 0x004F0E60 0x004F0F00 0x004F1230 0x004F1275 0x004F2910 0x004F9988 0x004F9AF0 0x004F9CA0 0x004F9E68 0x004FB999 0x004FD673 0x00502AF0 0x00503AD0 0x00505240 0x00505AF0 0x00505BBA 0x00505D38 0x00505F40 0x00506016 0x00506032 0x00506049 0x0050607B 0x005060A0 0x00506360 0x005068F0 0x00506E20 0x00506F87 0x0050841C 0x005085DE 0x00508DF3 0x00509E7E 0x0050A36E 0x0050AD11 0x0050C4D0 0x005120AB
- `frame_register_read`（215）：0x00403C50 0x004057B0 0x00406050 0x00406220 0x004065A0 0x00408790 0x0040A4C0 0x0040AAE0 0x0040B510 0x0040BC60 0x0040C910 0x0040C9F0 0x0040DDD0 0x0040E5B0 0x0040E740 0x0040E810 0x0040ED40 0x0040FCC0 0x00410160 0x00412290 0x00413DD0 0x00417800 0x0041C9E0 0x0041CB50 0x0041CC90 0x0041CED0 0x0041CFB0 0x0041D0E0 0x0041DBA0 0x0041E2D0 0x0041E420 0x0041E540 0x0041E670 0x0041E8C0 0x0041EA30 0x00420640 0x004224E0 0x00422E70 0x00423580 0x00423B20 0x00423BA0 0x00423FE0 0x00424970 0x004255E0 0x00425CA0 0x00427040 0x00427110 0x004278D0 0x00427FB0 0x00429270 0x00429460 0x00429FE0 0x0042A0B0 0x0042A2C0 0x0042A370 0x0042AB70 0x0042EE10 0x00431BA0 0x00431CF0 0x00432000 0x00432600 0x0043A4C0 0x0043AC00 0x0043C4D0 0x0043D500 0x0043D870 0x0043DD20 0x0043DF20 0x0043E680 0x0043E950 0x004404B0 0x00440FD0 0x00441060 0x00441410 0x004469A0 0x00446EC0 0x004470C0 0x00447330 0x0044E320 0x00450700 0x00450BA0 0x00450F20 0x004512C0 0x004515C0 0x004519A0 0x00451D40 0x004520E0 0x00452330 0x00452600 0x00452940 0x004531B0 0x00453280 0x00453330 0x00453410 0x00455ED0 0x004561E0 0x00456630 0x00456820 0x004580F0 0x00459410 0x004594A0 0x0045A940 0x0045AD30 0x0045B2B0 0x0045BE20 0x0045C520 0x0045CB80 0x0045CC30 0x0045D400 0x0045D4E0 0x0045D5B0 0x0045DA80 0x0045DB90 0x0045DC70 0x0045EC60 0x0045FF00 0x00461A10 0x00462040 0x004634B0 0x00465A20 0x00466000 0x004675A0 0x00469260 0x0046AF90 0x0046B100 0x0046BE30 0x0046CC60 0x0046E3E0 0x0046F190 0x0046F2D0 0x0046FA60 0x00471180 0x004734F0 0x004742F0 0x00474440 0x00476760 0x00478B30 0x00478C30 0x00478CC0 0x00478E80 0x004790E0 0x0047AAF0 0x0047C4F0 0x0047CD20 0x0047CE00 0x0047E500 0x0047ECB0 0x0047EEA0 0x00483940 0x00485BA0 0x0048A470 0x0048A520 0x0048A6B0 0x0048DB80 0x0048E2B0 0x0048E370 0x0048EB30 0x0048EDD0 0x0048EF70 0x0048F0E0 0x00494220 0x00495610 0x00495AD0 0x004963E0 0x00499CE0 0x0049A230 0x004A1D50 0x004A3F90 0x004A42C0 0x004A6C50 0x004A7990 0x004AA490 0x004AA570 0x004B06D0 0x004B5090 0x004B58C0 0x004B79A0 0x004B7B70 0x004B7CA0 0x004B7DF0 0x004B7E60 0x004B7F60 0x004B7FF0 0x004B8050 0x004B80D0 0x004B8130 0x004B8190 0x004B81D0 0x004B8230 0x004B8290 0x004B8370 0x004B8A80 0x004B9090 0x004BA890 0x004BC120 0x004BE490 0x004D2430 0x004D4C30 0x004E70FD 0x004E80CD 0x004EFB42 0x004EFB51 0x004F2929 0x004F3635 0x004FE976 0x00502B0E 0x00503AEE 0x005060BE 0x0050637E 0x00506935 0x005069E5 0x0050C87B 0x0050CA1F 0x005114B0 0x00511F6E
- `unsupported_control_flow`（20）：0x00418B90 0x00418CC0 0x004344A0 0x004C7220 0x004E6DC3 0x004E6E10 0x004E6E63 0x004E8F62 0x004E90C2 0x004E94B3 0x004EA2FD 0x004EA31C 0x004EF310 0x004EFE59 0x004F02C2 0x004F0EAC 0x004F157C 0x004F1BE8 0x00503E6B 0x00506D92

说明：`frame_register_read` 主要是把栈指针寄存器当值读（如 `mov eax, esp`）；`frame_modified` 主要是非入口处的栈帧写（函数 chunk/相邻函数的 prologue、frameless 的 `mov esp,ebp; pop ebp`、8 个 `EhPartial` 人工签名组）；`unsupported_control_flow` 是 `flow==Unsupported` 的控制转移（int3/loop/jcxz 等）；`decode_failed` 是 Zydis 在 range 内解码失败（0x4E74B0 @0x4E75DA、0x4E78E0 @0x4E7A0A）。这些组都输出了 `// WHOLE_MANUAL` 空体，不静默丢组。

### 3.5 notes（manifest）

| note | 组数 |
|---|---:|
| no_ret | 633 |
| ret_value_undefined | 87 |
| fallthrough_return | 61 |
| extent_incomplete | 41 |
| ret_imm_conflict | 18 |

### 3.6 输入 range 覆盖 / 与 static_insns 的差异（需要父级知悉）

- ABI resolution 走骨架流程（proc 用 extent，collapsed/label 用 sidecar），因此 5,550 组的 `BodyAbiResolution` 与冻结骨架一致（4713 auto / 837 manual，0 unsupported）。
- **发射 ranges** 对 proc 做 union：`extent.normal_ranges` ∪ sidecar `RANGE/INSN` 展开；其它 kind 用 sidecar。3 个低位 chunk 所在的 proc RANGE 组（以及第 4 个 RANGE 组）都已实际发射：

| EA | status | decoded | static |
|---|---|---:|---:|
| 0x004D0D00 | emitted_local_manual | 173 | 173 |
| 0x004EC292 | emitted_local_manual | 28 | 28 |
| 0x004FCEDB | emitted_local_manual | 20 | 20 |
| 0x004BC840 | emitted_local_manual | 75 | 75 |

- 与 `static_insns`（.lst 侧计数，合计 359,158）对比：本驱动 decoded 合计 343303。**123 个组（122 proc + 1 collapsed）少 16031 条**（`decoded < static`），**13 个组多 176 条**（extent 越过函数边界）。
- 少数的原因是：这些 proc 的 `FUNCTION CHUNK`/jump-table 目标既不在 `extent.normal_ranges` 也不在 `group-ranges.tsv` 的 sidecar 记录里（例：`0x447810` static 2,949 / decoded 58；`0x441E10` 1,829→69；`0x444350` 1,761→62；`0x4B06D0` 3,606→2,096）。S1a 不做间接目标解析，driver 只解码收到的 ranges，因此这些指令不在产物中；manifest 的 `static_insns` 与 `decoded_insns` 两列显式暴露差异，附录 B 列出全部 123+13 组。
- 多数 surplus 来自 extent 把相邻函数/函数的 chunk 折进来（例：`0x41B640` static 239 / decoded 243；`0x4137D1` static 1 / decoded 13）。其中部分 chunk 自带 `push ebp; mov ebp,esp` prologue，被 H6 的窄结构规则判成 `frame_modified` 整函数 manual。
- **重要**：若把 proc 的 ABI scan 也改成 union sidecar，本次实测有 74 个 proc（多 EH）会因 chunk 指令改变 ABI facts 而 `unsupported`。当前实现保留骨架 ABI scan（不改冻结签名），只把 union 用于发射。这是本交付的一个显式口径选择，需父级确认（见 §5）。

## 4. 编译检查与两跑哈希

命令：

```bash
c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/s1a-out-a \
  .tmp/age-codegen/s1a-out-a/functions.cpp
```

结果：exit 0，0 warning。编译器：Apple clang version 17.0.0 (clang-1700.6.4.2)，Target: arm64-apple-darwin25.3.0。`functions.cpp` 654,955 行 / 22 MB，`support.hpp` 为全 inline stub。

sha256（`s1a-out-a` 与 `s1a-out-b` 逐字节对比）：

| 文件 | sha256（两跑相同） |
|---|---|
| functions.cpp | `2061d14fc185bc49380efc2c55e21a46898bfd822ed2a9750f308a89599c1a2d` SAME |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` SAME |
| manifest.tsv | `a6e58d900a8d93da8ddb2854552e7aa063b4fe83819918ac675f3e24f16752bb` SAME |
| manual.tsv | `fc81e8f75670ae5e31e4a0848c5ae6085f4f0765fadbd205e5413b6d5211df1e` SAME |

`functions.cpp` 的原型/定义签名逐条比对：5,550 原型、5,550 定义，0 missing / 0 extra / 0 mismatch。

## 5. 没做 / 降级 / 待裁决

### 5.1 S1a 明确不做（已按 manual 计数，未写识别逻辑）

- 直接 call：`direct_call_unsupported`（15,267 spot / 3,445 函数），action=`call_skipped`；不生成 `guest_fn_` 调用、不解析目标 EA。
- import thunk：组级 `import_thunk_body`（冻结集 0 组）；S1a 不产生 `ImportUse`，因此本 run `support.hpp` 没有 shim 重载（渲染器已按 (slot,arity) 去重排序并内联实现）。
- `Sbb`/`Setcc`/`Rol`/`Mul`/`Div`/`Idv`/`Shld`：`op_unsupported`（Decode 的 `Op` 表里未新增 op；`Not`/`Imul`/`Adc`/`Cmov` 仍为 `Unclassified`）。
- 复杂 flags：只做同块 `cmp/test → jcc`；add/sub/and/or/xor/inc/dec/neg/移位/结构 ESP 调整/不支持指令之后的 jcc 一律 `flag_producer_unsupported` / `flag_undefined` / `flag_cross_block` / `flag_unsupported_bit`。
- x87/SSE/MMX：`fp_or_vector`（15,782 spot / 494 函数）；string：`string_op`（244 / 127）；atomic：`atomic_op`（209 / 141）；segment override：`segment_override`（739 / 608）。
- `[esp...]`：`esp_relative`（601 / 505）；`[ebp+index]`：`frame_indexed`（130 / 23）；未声明栈槽：`frame_slot_unknown`（1,138 / 161）；LEA 取栈帧/参数地址：`arg_address_taken`（5,007 / 1,089）。
- 间接 call/jmp：`indirect_call`（4,325 / 1,379）、`indirect_jump`（443 / 431）；跳转目标不在范围内的直接 jmp/jcc：`unknown_target`（1,750 / 718）。
- 变量移位：`shift_variable`（461 / 86）；未定义值读/phi 边：`undefined_value`（6,052 / 2,542，含 phi 1,750 条）；pop 无匹配 push：`pop_without_push`（7,223 / 2,965）；push 跨块/被栈调整清掉：`push_cross_block`（3,123 / 1,247）。
- 未知控制转移走整函数 `unsupported_control_flow`（20 组）；解码失败 `decode_failed`（2 组）。

### 5.2 整函数 manual（本阶段不允许整函数手写绕过）

- `frame_register_read` 215 组：把栈指针寄存器当值读（标准/Eh/frameless 均有，如 `mov eax, esp`），以及 frameless 下把 EBP 当值读（H3 不允许 frameless 映射）；S1a 不建 ESP 值模型。
- `frame_modified` 104 组：非入口 prologue/函数 chunk/相邻函数的栈帧写、frameless 的 `mov esp,ebp; pop ebp` 结尾、8 个 `EhPartial` 人工签名组。H6 要求结构跳过要窄，本阶段不把未识别 prologue 当结构证据。
- `unsupported_control_flow` 20 组、`decode_failed` 2 组（EA 见 §3.4）。
- 这些类中 `frame_register_read` / `frame_modified` 均 >20；`unsupported_control_flow` 20 组、`decode_failed` 2 组属于控制转移/解码边界。前两类适合作为 S1b/S2 的自动化候选，但 S1a 按合同逐条 manual 记录。

### 5.3 待裁决 / 输入事实

1. **proc range union 的作用域**：本实现 ABI scan 保持骨架口径（proc=extent），emit 用 extent ∪ sidecar。若要求 ABI scan 也 union，需先处理 74 个 proc EH 组的 chunk 改变 ABI facts 的问题（实测会从 0 unsupported 变成 74 unsupported）。
2. **coverage**：`group-ranges.tsv` + extent 不覆盖 123 个组（122 proc + 1 collapsed）的 16,031 条 `static_insns`（多为间接跳转/jump-table 后的 chunk），并多出 13 组 176 条相邻函数/块代码。S1a 不解析间接目标；需要父级决定是否在后续阶段把 .lst 全量指令或 jump-table 目标纳入 ranges。
3. **ESP 值读 / frameless EBP 帧**：`frame_register_read` 215 组与 `frame_modified` 104 组属于 >20 类；若要降到更低整函数 manual 率，需要 ESP 值抽象、frameless frame 结束识别或 chunk prologue 策略（当前按 H3/H6 严格 manual）。
4. **函数 chunk 的额外 prologue**：`0x41B640` 等 extent 会跨到相邻函数/代码块；若父级希望“只发射本函数 extent”，需要调整 `recover_function_extent` 契约或在 driver 侧裁剪（本任务不改 extent/inputs）。
5. **shift/inc/dec 的 flags**：S1a 按 decisions §8.2.11 在 value lowering 后把这些 flags 置为不可用；S1b 再接完整 flags 融合（含 `&31`、undefined 位、inc/dec 保 CF）。

### 5.4 本阶段的口径选择（请父级复核）

- **Standard/Eh 帧的 EBP 值读映射到 `vF`**：`xor eax, ebp`（/GS cookie）、`push ebp`（非结构）等把 frame base 当值读的点，在 H3 允许的“仅 Standard/Eh 帧做 EBP 映射”下，读成 `const std::uint32_t vF = rt::frame_base();`；不新增 guest 寄存器状态。LEA 取栈帧/参数地址仍是 `arg_address_taken`（S1a 明确 manual），ESP 值读仍是整函数 `frame_register_read`，Frameless 的 EBP 读/基址仍 manual。
- **stack argument 写合同**：`[ebp+8+4k]` 映射到 typed C++ 参数 `arg<k>`；写只更新这个 C++ 局部别名（不更新 guest 栈槽），已在生成 `functions.cpp` 的头部注释中写明（`Stack-argument parameters are typed local aliases...`）。
- **结构跳过**：prologue/epilogue 只在 ABI 识别的 Standard/Eh 帧上跳过；`sub/add esp,imm` 任意位置跳过并清 pending/flags；非 epilogue 的 `leave`/`mov esp,ebp` 或其它 ESP/EBP 写 → 整函数 `frame_modified`；空 pending + callee-saved 不当作 epilogue 证据（无配对 push 的 `pop` → `pop_without_push`）；同块且中间无写入的 callee-saved push/pop 配对按结构跳过；跨块 pending 记 `push_cross_block`。
- **flags**：只做同块 `cmp/test → jcc`；其它 producer 的消费记 `flag_producer_unsupported`；块内无生产者的跨块消费记 `flag_cross_block`（入口块 `flag_undefined`）；PF/AF 条件记 `flag_unsupported_bit`。
- **manual/notes**：局部点写 `// MANUAL @0x<ea> <mnemonic>: <reason>` 并给被写 GPR 零占位；整函数写 `// WHOLE_MANUAL: <reason>` + `return {};`；`no_ret` / `fallthrough_return` / `ret_value_undefined` / `ret_imm_conflict` / `extent_incomplete` 只进 manifest notes，不算 manual spot（`ret_value_undefined` 仅指块内 EAX 不可用；经 phi 边传回的未定义值按 H2 在边上记 `undefined_value`）。
- **manual.tsv**：`class` 由 `fp_or_vector` + 操作数寄存器类机械得出（x87/sse/mmx/string/atomic/gp/segment/whole）；`form` 为归一化 `mnemonic(operand,...)`（含 `lock:`/`rep:` 前缀与内存宽度）；整函数行 `spot_ea=func_ea, mnemonic=-, class=whole, form=whole_function`。

## 附录 A：5,550 组每组 decoded / lowered / manual spot

列：`ea | kind | status | decoded | lowered | spots | primary_reason`（`spots` 为局部 spot 数，不含整函数行；`primary_reason` 对整函数是 whole reason）。

| ea | kind | status | decoded | lowered | spots | primary_reason |
|---|---|---|---:|---:|---:|---|
| 0x00401000 | proc | emitted_local_manual | 51 | 42 | 11 | pop_without_push |
| 0x00401080 | proc | emitted_local_manual | 20 | 16 | 4 | undefined_value |
| 0x004010C0 | proc | emitted_local_manual | 19 | 13 | 8 | indirect_call |
| 0x00401100 | proc | manual_function | 243 | 0 | 0 | frame_modified |
| 0x00401410 | proc | emitted_local_manual | 86 | 80 | 7 | indirect_call |
| 0x00401500 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x00401530 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00401540 | proc | emitted_local_manual | 51 | 39 | 16 | pop_without_push |
| 0x004015B0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004015E0 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x004015F0 | proc | emitted_local_manual | 8 | 6 | 3 | direct_call_unsupported |
| 0x00401610 | proc | emitted_local_manual | 71 | 61 | 10 | pop_without_push |
| 0x004016C0 | proc | emitted_local_manual | 123 | 91 | 32 | direct_call_unsupported |
| 0x004017F0 | proc | emitted_local_manual | 234 | 204 | 30 | indirect_call |
| 0x00401A60 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00401A70 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00401AA0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00401AC0 | proc | emitted_local_manual | 12 | 9 | 4 | direct_call_unsupported |
| 0x00401AF0 | proc | emitted_local_manual | 37 | 34 | 4 | direct_call_unsupported |
| 0x00401B40 | proc | emitted_local_manual | 125 | 114 | 15 | pop_without_push |
| 0x00401C50 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00401C60 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00401CB0 | proc | emitted_auto | 24 | 24 | 0 | - |
| 0x00401D00 | proc | emitted_local_manual | 70 | 60 | 10 | indirect_call |
| 0x00401DB0 | proc | emitted_local_manual | 30 | 23 | 7 | direct_call_unsupported |
| 0x00401E00 | proc | emitted_local_manual | 64 | 54 | 10 | indirect_call |
| 0x00401E90 | proc | emitted_local_manual | 14 | 12 | 2 | indirect_call |
| 0x00401EB0 | proc | emitted_local_manual | 19 | 14 | 5 | indirect_call |
| 0x00401EF0 | proc | emitted_local_manual | 70 | 61 | 9 | direct_call_unsupported |
| 0x00401F80 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x00401FA0 | proc | emitted_local_manual | 106 | 83 | 23 | unknown_target |
| 0x00402070 | proc | emitted_local_manual | 52 | 41 | 11 | indirect_call |
| 0x004020F0 | proc | emitted_local_manual | 42 | 36 | 6 | indirect_call |
| 0x00402170 | proc | emitted_local_manual | 46 | 40 | 6 | indirect_call |
| 0x00402200 | proc | emitted_local_manual | 21 | 16 | 5 | pop_without_push |
| 0x00402240 | proc | emitted_local_manual | 84 | 63 | 21 | indirect_call |
| 0x00402330 | proc | emitted_local_manual | 36 | 30 | 6 | arg_address_taken |
| 0x00402380 | proc | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x00402390 | proc | emitted_local_manual | 130 | 109 | 21 | direct_call_unsupported |
| 0x004024E0 | proc | emitted_local_manual | 94 | 71 | 23 | indirect_call |
| 0x004025F0 | proc | emitted_local_manual | 35 | 28 | 8 | indirect_call |
| 0x00402650 | proc | emitted_local_manual | 50 | 43 | 7 | indirect_call |
| 0x004026F0 | proc | emitted_local_manual | 110 | 81 | 29 | direct_call_unsupported |
| 0x004027F0 | proc | emitted_local_manual | 75 | 66 | 11 | direct_call_unsupported |
| 0x004028A0 | proc | emitted_local_manual | 47 | 39 | 9 | flag_producer_unsupported |
| 0x00402910 | proc | emitted_local_manual | 37 | 30 | 7 | direct_call_unsupported |
| 0x00402970 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x00402990 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004029B0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004029D0 | proc | emitted_local_manual | 9 | 8 | 1 | unknown_target |
| 0x004029F0 | proc | emitted_local_manual | 2 | 0 | 2 | undefined_value |
| 0x00402A00 | proc | emitted_local_manual | 35 | 30 | 6 | direct_call_unsupported |
| 0x00402A60 | proc | emitted_local_manual | 20 | 18 | 2 | direct_call_unsupported |
| 0x00402AA0 | proc | emitted_local_manual | 79 | 64 | 15 | direct_call_unsupported |
| 0x00402B70 | proc | emitted_local_manual | 106 | 87 | 19 | pop_without_push |
| 0x00402C70 | proc | emitted_local_manual | 127 | 101 | 29 | pop_without_push |
| 0x00402DA0 | proc | emitted_local_manual | 127 | 99 | 30 | arg_address_taken |
| 0x00402EE0 | proc | emitted_local_manual | 134 | 104 | 32 | arg_address_taken |
| 0x00403030 | proc | emitted_local_manual | 37 | 30 | 7 | arg_address_taken |
| 0x00403090 | proc | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x004030C0 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004030E0 | proc | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x00403100 | proc | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x00403120 | proc | emitted_local_manual | 13 | 12 | 1 | indirect_call |
| 0x00403140 | proc | emitted_local_manual | 62 | 47 | 15 | unknown_target |
| 0x004031E0 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00403200 | proc | emitted_local_manual | 22 | 21 | 1 | indirect_call |
| 0x00403240 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00403250 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00403260 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00403270 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00403280 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00403290 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004032A0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004032B0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004032C0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004032D0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004032E0 | proc | emitted_local_manual | 57 | 50 | 7 | direct_call_unsupported |
| 0x00403380 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004033B0 | proc | emitted_local_manual | 82 | 67 | 15 | unknown_target |
| 0x00403470 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004034A0 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x004034B0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004034C0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004034D0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004034E0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004034F0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x00403500 | proc | emitted_local_manual | 98 | 55 | 47 | fp_or_vector |
| 0x00403600 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00403630 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00403660 | proc | emitted_local_manual | 10 | 7 | 4 | indirect_call |
| 0x00403680 | proc | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x004036B0 | proc | emitted_local_manual | 29 | 24 | 5 | arg_address_taken |
| 0x00403700 | proc | emitted_local_manual | 222 | 187 | 36 | direct_call_unsupported |
| 0x00403960 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00403970 | proc | emitted_local_manual | 117 | 93 | 26 | pop_without_push |
| 0x00403AA0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00403AB0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00403AE0 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x00403B30 | proc | emitted_auto | 36 | 36 | 0 | - |
| 0x00403BD0 | proc | emitted_local_manual | 32 | 31 | 1 | direct_call_unsupported |
| 0x00403C50 | proc | manual_function | 63 | 0 | 0 | frame_register_read |
| 0x00403D10 | proc | emitted_local_manual | 40 | 34 | 9 | pop_without_push |
| 0x00403D70 | proc | emitted_local_manual | 36 | 33 | 3 | pop_without_push |
| 0x00403DD0 | proc | emitted_local_manual | 47 | 44 | 7 | undefined_value |
| 0x00403E70 | proc | emitted_auto | 26 | 26 | 0 | - |
| 0x00403EF0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x00403F20 | proc | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x00403F40 | proc | emitted_local_manual | 56 | 47 | 9 | direct_call_unsupported |
| 0x00403FF0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00404020 | proc | emitted_local_manual | 36 | 31 | 5 | arg_address_taken |
| 0x004040A0 | proc | emitted_local_manual | 34 | 28 | 7 | arg_address_taken |
| 0x00404120 | proc | emitted_local_manual | 13 | 8 | 6 | pop_without_push |
| 0x00404150 | proc | emitted_local_manual | 42 | 35 | 7 | direct_call_unsupported |
| 0x004041C0 | proc | emitted_local_manual | 85 | 66 | 19 | indirect_call |
| 0x004042C0 | proc | emitted_local_manual | 44 | 36 | 10 | indirect_call |
| 0x00404340 | proc | emitted_local_manual | 92 | 67 | 28 | pop_without_push |
| 0x00404460 | proc | emitted_local_manual | 42 | 34 | 10 | indirect_call |
| 0x004044D0 | proc | emitted_local_manual | 61 | 48 | 18 | undefined_value |
| 0x00404580 | proc | emitted_local_manual | 54 | 41 | 15 | push_cross_block |
| 0x00404610 | proc | emitted_local_manual | 82 | 61 | 23 | fp_or_vector |
| 0x00404710 | proc | emitted_local_manual | 42 | 34 | 11 | indirect_call |
| 0x00404780 | proc | emitted_local_manual | 32 | 27 | 5 | direct_call_unsupported |
| 0x004047F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00404820 | proc | emitted_local_manual | 130 | 95 | 38 | arg_address_taken |
| 0x004049C0 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x00404A10 | proc | emitted_local_manual | 40 | 32 | 8 | direct_call_unsupported |
| 0x00404A70 | proc | emitted_local_manual | 54 | 47 | 9 | pop_without_push |
| 0x00404B20 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x00404B50 | proc | emitted_local_manual | 44 | 41 | 4 | flag_producer_unsupported |
| 0x00404BF0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x00404C20 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00404C40 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00404C70 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x00404CA0 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x00404CB0 | proc | emitted_local_manual | 36 | 25 | 14 | pop_without_push |
| 0x00404D10 | proc | emitted_auto | 17 | 17 | 0 | - |
| 0x00404D50 | proc | emitted_auto | 42 | 42 | 0 | - |
| 0x00404DE0 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x00404E00 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x00404E20 | proc | emitted_local_manual | 36 | 32 | 5 | pop_without_push |
| 0x00404EC0 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00404EE0 | proc | emitted_local_manual | 57 | 46 | 15 | undefined_value |
| 0x00404F80 | proc | emitted_local_manual | 31 | 29 | 4 | direct_call_unsupported |
| 0x00404FF0 | proc | emitted_local_manual | 40 | 36 | 6 | pop_without_push |
| 0x00405050 | proc | emitted_local_manual | 21 | 12 | 10 | indirect_call |
| 0x00405080 | proc | emitted_auto | 23 | 23 | 0 | - |
| 0x004050E0 | proc | emitted_local_manual | 14 | 12 | 2 | op_unsupported |
| 0x00405110 | proc | emitted_local_manual | 29 | 20 | 10 | indirect_call |
| 0x00405180 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004051A0 | proc | emitted_local_manual | 16 | 13 | 4 | direct_call_unsupported |
| 0x004051E0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x00405210 | proc | emitted_local_manual | 45 | 34 | 14 | indirect_call |
| 0x004052B0 | proc | emitted_local_manual | 33 | 24 | 12 | push_cross_block |
| 0x00405330 | proc | emitted_local_manual | 9 | 8 | 3 | undefined_value |
| 0x00405360 | proc | emitted_local_manual | 22 | 21 | 1 | undefined_value |
| 0x004053C0 | proc | emitted_local_manual | 24 | 17 | 7 | direct_call_unsupported |
| 0x00405410 | proc | emitted_local_manual | 25 | 24 | 1 | direct_call_unsupported |
| 0x00405460 | proc | emitted_local_manual | 37 | 30 | 7 | push_cross_block |
| 0x004054D0 | proc | emitted_local_manual | 30 | 29 | 1 | indirect_call |
| 0x00405530 | proc | emitted_local_manual | 23 | 17 | 8 | direct_call_unsupported |
| 0x00405580 | proc | emitted_local_manual | 39 | 29 | 10 | pop_without_push |
| 0x004055F0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x00405620 | proc | emitted_local_manual | 14 | 12 | 2 | op_unsupported |
| 0x00405640 | proc | emitted_local_manual | 43 | 42 | 1 | pop_without_push |
| 0x004056F0 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00405730 | proc | emitted_local_manual | 39 | 35 | 4 | indirect_call |
| 0x004057B0 | proc | manual_function | 600 | 0 | 0 | frame_register_read |
| 0x00406050 | proc | manual_function | 118 | 0 | 0 | frame_register_read |
| 0x00406220 | proc | manual_function | 176 | 0 | 0 | frame_register_read |
| 0x004065A0 | proc | manual_function | 24 | 0 | 0 | frame_register_read |
| 0x004065F0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x00406650 | proc | emitted_local_manual | 43 | 39 | 4 | direct_call_unsupported |
| 0x004066C0 | proc | emitted_local_manual | 28 | 26 | 2 | undefined_value |
| 0x00406730 | proc | emitted_local_manual | 365 | 308 | 57 | indirect_call |
| 0x00406C70 | proc | emitted_local_manual | 44 | 36 | 9 | direct_call_unsupported |
| 0x00406CE0 | proc | emitted_local_manual | 76 | 62 | 14 | indirect_call |
| 0x00406DF0 | proc | emitted_local_manual | 80 | 66 | 16 | push_cross_block |
| 0x00407120 | proc | emitted_local_manual | 41 | 33 | 11 | undefined_value |
| 0x004071D0 | proc | emitted_local_manual | 82 | 68 | 16 | op_unsupported |
| 0x004072F0 | proc | emitted_local_manual | 213 | 184 | 34 | op_unsupported |
| 0x00407540 | proc | emitted_local_manual | 289 | 230 | 63 | indirect_call |
| 0x004078E0 | proc | emitted_local_manual | 170 | 130 | 40 | indirect_call |
| 0x00407B20 | proc | emitted_local_manual | 64 | 53 | 12 | indirect_call |
| 0x00407BD0 | proc | emitted_local_manual | 20 | 15 | 5 | op_unsupported |
| 0x00407C10 | proc | emitted_local_manual | 26 | 26 | 2 | undefined_value |
| 0x00407C50 | proc | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x00407C90 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x00407CB0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00407CD0 | proc | emitted_local_manual | 54 | 41 | 13 | arg_address_taken |
| 0x00407D70 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x00407DD0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00407DF0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x00407E20 | proc | emitted_local_manual | 26 | 23 | 4 | flag_producer_unsupported |
| 0x00407EA0 | proc | emitted_local_manual | 7 | 7 | 1 | undefined_value |
| 0x00407ED0 | proc | emitted_local_manual | 25 | 20 | 7 | pop_without_push |
| 0x00407F20 | proc | emitted_local_manual | 17 | 16 | 1 | op_unsupported |
| 0x00407F60 | proc | emitted_local_manual | 51 | 41 | 16 | pop_without_push |
| 0x00407FD0 | proc | emitted_local_manual | 53 | 40 | 14 | pop_without_push |
| 0x00408050 | proc | emitted_local_manual | 45 | 36 | 15 | pop_without_push |
| 0x004080B0 | proc | emitted_local_manual | 41 | 27 | 14 | fp_or_vector |
| 0x00408130 | proc | emitted_local_manual | 39 | 25 | 14 | fp_or_vector |
| 0x004081B0 | proc | emitted_local_manual | 36 | 26 | 10 | fp_or_vector |
| 0x00408220 | proc | emitted_local_manual | 17 | 12 | 6 | direct_call_unsupported |
| 0x00408260 | proc | emitted_local_manual | 26 | 22 | 4 | direct_call_unsupported |
| 0x004082A0 | proc | emitted_local_manual | 27 | 21 | 6 | direct_call_unsupported |
| 0x004082F0 | proc | emitted_local_manual | 31 | 23 | 8 | pop_without_push |
| 0x00408350 | proc | emitted_local_manual | 37 | 29 | 8 | pop_without_push |
| 0x004083B0 | proc | emitted_local_manual | 42 | 37 | 5 | direct_call_unsupported |
| 0x00408440 | proc | emitted_local_manual | 57 | 46 | 11 | direct_call_unsupported |
| 0x004084E0 | proc | emitted_local_manual | 106 | 87 | 22 | direct_call_unsupported |
| 0x00408620 | proc | emitted_local_manual | 78 | 63 | 17 | indirect_call |
| 0x00408790 | proc | manual_function | 207 | 0 | 0 | frame_register_read |
| 0x00408A40 | proc | emitted_local_manual | 225 | 177 | 49 | arg_address_taken |
| 0x00408CF0 | proc | emitted_local_manual | 52 | 41 | 11 | direct_call_unsupported |
| 0x00408D90 | proc | emitted_local_manual | 49 | 38 | 13 | push_cross_block |
| 0x00408E20 | proc | emitted_local_manual | 50 | 39 | 13 | push_cross_block |
| 0x00408EB0 | proc | emitted_local_manual | 36 | 29 | 7 | pop_without_push |
| 0x00408F10 | proc | emitted_local_manual | 133 | 118 | 15 | direct_call_unsupported |
| 0x004090F0 | proc | emitted_local_manual | 110 | 90 | 24 | indirect_call |
| 0x00409290 | proc | emitted_local_manual | 16 | 14 | 2 | direct_call_unsupported |
| 0x004092C0 | proc | emitted_local_manual | 94 | 78 | 18 | direct_call_unsupported |
| 0x00409400 | proc | emitted_local_manual | 207 | 171 | 39 | pop_without_push |
| 0x00409700 | proc | emitted_local_manual | 122 | 91 | 31 | pop_without_push |
| 0x004098E0 | proc | emitted_local_manual | 97 | 78 | 19 | pop_without_push |
| 0x00409A40 | proc | emitted_local_manual | 249 | 197 | 54 | arg_address_taken |
| 0x00409D10 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x00409D40 | proc | emitted_local_manual | 45 | 40 | 6 | direct_call_unsupported |
| 0x00409DE0 | proc | emitted_local_manual | 12 | 9 | 4 | direct_call_unsupported |
| 0x00409E10 | proc | emitted_local_manual | 74 | 66 | 9 | direct_call_unsupported |
| 0x00409EE0 | proc | emitted_local_manual | 18 | 16 | 2 | direct_call_unsupported |
| 0x00409F10 | proc | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x00409F50 | proc | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x00409F90 | proc | emitted_auto | 28 | 28 | 0 | - |
| 0x00409FF0 | proc | emitted_auto | 29 | 29 | 0 | - |
| 0x0040A040 | proc | emitted_local_manual | 41 | 33 | 8 | arg_address_taken |
| 0x0040A0D0 | proc | emitted_local_manual | 42 | 34 | 8 | arg_address_taken |
| 0x0040A160 | proc | emitted_local_manual | 41 | 35 | 6 | direct_call_unsupported |
| 0x0040A1C0 | proc | emitted_local_manual | 27 | 25 | 3 | pop_without_push |
| 0x0040A220 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x0040A280 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x0040A2E0 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x0040A340 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x0040A3A0 | proc | emitted_auto | 34 | 34 | 0 | - |
| 0x0040A400 | proc | emitted_auto | 36 | 36 | 0 | - |
| 0x0040A480 | proc | emitted_local_manual | 18 | 18 | 1 | undefined_value |
| 0x0040A4C0 | proc | manual_function | 297 | 0 | 0 | frame_register_read |
| 0x0040A8A0 | proc | emitted_local_manual | 167 | 139 | 28 | indirect_call |
| 0x0040AAE0 | proc | manual_function | 263 | 0 | 0 | frame_register_read |
| 0x0040AEE0 | proc | emitted_local_manual | 320 | 238 | 82 | direct_call_unsupported |
| 0x0040B3B0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0040B3D0 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x0040B3F0 | proc | emitted_local_manual | 13 | 10 | 5 | undefined_value |
| 0x0040B420 | proc | emitted_local_manual | 59 | 53 | 10 | undefined_value |
| 0x0040B4B0 | proc | emitted_local_manual | 36 | 32 | 5 | direct_call_unsupported |
| 0x0040B510 | proc | manual_function | 93 | 0 | 0 | frame_register_read |
| 0x0040B660 | proc | emitted_local_manual | 28 | 26 | 2 | pop_without_push |
| 0x0040B6C0 | proc | emitted_local_manual | 18 | 16 | 2 | direct_call_unsupported |
| 0x0040B6F0 | proc | emitted_local_manual | 18 | 16 | 2 | direct_call_unsupported |
| 0x0040B720 | proc | emitted_local_manual | 170 | 165 | 7 | direct_call_unsupported |
| 0x0040B930 | proc | emitted_local_manual | 197 | 189 | 15 | undefined_value |
| 0x0040BB60 | proc | emitted_local_manual | 26 | 24 | 3 | direct_call_unsupported |
| 0x0040BBA0 | proc | emitted_auto | 20 | 20 | 0 | - |
| 0x0040BBE0 | proc | emitted_local_manual | 26 | 24 | 3 | direct_call_unsupported |
| 0x0040BC20 | proc | emitted_local_manual | 26 | 24 | 3 | direct_call_unsupported |
| 0x0040BC60 | proc | manual_function | 72 | 0 | 0 | frame_register_read |
| 0x0040BD30 | proc | emitted_local_manual | 91 | 71 | 23 | pop_without_push |
| 0x0040BE10 | proc | emitted_local_manual | 54 | 43 | 13 | pop_without_push |
| 0x0040BEB0 | proc | emitted_local_manual | 44 | 37 | 9 | pop_without_push |
| 0x0040BF20 | proc | emitted_local_manual | 33 | 28 | 5 | direct_call_unsupported |
| 0x0040BF80 | proc | emitted_local_manual | 31 | 23 | 11 | pop_without_push |
| 0x0040BFE0 | proc | emitted_local_manual | 31 | 23 | 11 | pop_without_push |
| 0x0040C030 | proc | emitted_local_manual | 100 | 80 | 28 | pop_without_push |
| 0x0040C120 | proc | emitted_local_manual | 104 | 87 | 21 | pop_without_push |
| 0x0040C210 | proc | emitted_local_manual | 116 | 101 | 18 | pop_without_push |
| 0x0040C310 | proc | emitted_local_manual | 91 | 71 | 23 | pop_without_push |
| 0x0040C3F0 | proc | emitted_local_manual | 155 | 133 | 23 | direct_call_unsupported |
| 0x0040C550 | proc | emitted_local_manual | 49 | 42 | 7 | direct_call_unsupported |
| 0x0040C5C0 | proc | emitted_local_manual | 35 | 32 | 3 | pop_without_push |
| 0x0040C630 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0040C660 | proc | emitted_local_manual | 128 | 105 | 29 | pop_without_push |
| 0x0040C780 | proc | emitted_local_manual | 50 | 44 | 7 | direct_call_unsupported |
| 0x0040C800 | proc | emitted_local_manual | 60 | 50 | 10 | direct_call_unsupported |
| 0x0040C880 | proc | emitted_local_manual | 60 | 50 | 12 | pop_without_push |
| 0x0040C910 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0040C9F0 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0040CAD0 | proc | emitted_local_manual | 16 | 15 | 2 | direct_call_unsupported |
| 0x0040CB00 | proc | emitted_local_manual | 193 | 164 | 29 | direct_call_unsupported |
| 0x0040CD10 | proc | emitted_local_manual | 1006 | 925 | 81 | direct_call_unsupported |
| 0x0040DB10 | proc | emitted_local_manual | 25 | 20 | 7 | pop_without_push |
| 0x0040DB50 | proc | emitted_local_manual | 42 | 39 | 3 | direct_call_unsupported |
| 0x0040DBD0 | proc | emitted_local_manual | 33 | 30 | 3 | direct_call_unsupported |
| 0x0040DC30 | proc | emitted_local_manual | 65 | 51 | 16 | arg_address_taken |
| 0x0040DCD0 | proc | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x0040DD40 | proc | emitted_local_manual | 55 | 49 | 8 | direct_call_unsupported |
| 0x0040DDD0 | proc | manual_function | 53 | 0 | 0 | frame_register_read |
| 0x0040DE80 | proc | emitted_local_manual | 53 | 44 | 12 | pop_without_push |
| 0x0040DF10 | proc | emitted_local_manual | 385 | 338 | 47 | direct_call_unsupported |
| 0x0040E520 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x0040E550 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0040E5B0 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0040E660 | proc | emitted_local_manual | 48 | 42 | 9 | pop_without_push |
| 0x0040E6D0 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x0040E710 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x0040E740 | proc | manual_function | 70 | 0 | 0 | frame_register_read |
| 0x0040E810 | proc | manual_function | 79 | 0 | 0 | frame_register_read |
| 0x0040E8F0 | proc | emitted_local_manual | 74 | 64 | 10 | direct_call_unsupported |
| 0x0040E9A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0040E9D0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0040EA00 | proc | emitted_local_manual | 246 | 216 | 33 | direct_call_unsupported |
| 0x0040ED40 | proc | manual_function | 711 | 0 | 0 | frame_register_read |
| 0x0040F750 | proc | emitted_local_manual | 237 | 195 | 44 | op_unsupported |
| 0x0040FB60 | proc | emitted_local_manual | 75 | 67 | 13 | undefined_value |
| 0x0040FC90 | proc | emitted_local_manual | 17 | 13 | 5 | direct_call_unsupported |
| 0x0040FCC0 | proc | manual_function | 95 | 0 | 0 | frame_register_read |
| 0x0040FDE0 | proc | emitted_local_manual | 288 | 256 | 32 | direct_call_unsupported |
| 0x00410160 | proc | manual_function | 1287 | 0 | 0 | frame_register_read |
| 0x00411560 | proc | emitted_local_manual | 14 | 10 | 4 | direct_call_unsupported |
| 0x00411590 | proc | emitted_local_manual | 233 | 199 | 37 | direct_call_unsupported |
| 0x00411900 | proc | emitted_local_manual | 178 | 148 | 30 | direct_call_unsupported |
| 0x00411BC0 | proc | emitted_local_manual | 449 | 385 | 64 | direct_call_unsupported |
| 0x00412290 | proc | manual_function | 1404 | 0 | 0 | frame_register_read |
| 0x0041354C | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004137D1 | proc | manual_function | 13 | 0 | 0 | frame_modified |
| 0x004138F0 | proc | emitted_local_manual | 53 | 45 | 11 | undefined_value |
| 0x00413970 | proc | emitted_local_manual | 437 | 347 | 91 | direct_call_unsupported |
| 0x00413DD0 | proc | manual_function | 811 | 0 | 0 | frame_register_read |
| 0x00414940 | proc | emitted_local_manual | 58 | 51 | 8 | direct_call_unsupported |
| 0x004149D0 | proc | emitted_local_manual | 82 | 71 | 12 | direct_call_unsupported |
| 0x00414A90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00414AC0 | proc | emitted_local_manual | 729 | 615 | 121 | direct_call_unsupported |
| 0x00415460 | proc | emitted_local_manual | 66 | 62 | 4 | direct_call_unsupported |
| 0x00415530 | proc | emitted_local_manual | 43 | 36 | 7 | direct_call_unsupported |
| 0x004155B0 | proc | emitted_local_manual | 34 | 26 | 9 | direct_call_unsupported |
| 0x00415640 | proc | emitted_local_manual | 1316 | 1205 | 111 | direct_call_unsupported |
| 0x00417800 | proc | manual_function | 733 | 0 | 0 | frame_register_read |
| 0x004181F0 | proc | emitted_local_manual | 39 | 31 | 9 | op_unsupported |
| 0x00418260 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x00418290 | proc | emitted_local_manual | 6 | 4 | 4 | fp_or_vector |
| 0x004182B0 | proc | emitted_local_manual | 6 | 4 | 4 | fp_or_vector |
| 0x004182D0 | proc | emitted_local_manual | 34 | 32 | 3 | direct_call_unsupported |
| 0x00418340 | proc | emitted_local_manual | 62 | 51 | 14 | direct_call_unsupported |
| 0x004183F0 | proc | emitted_local_manual | 43 | 32 | 12 | direct_call_unsupported |
| 0x00418470 | proc | emitted_local_manual | 64 | 45 | 22 | fp_or_vector |
| 0x00418520 | proc | emitted_local_manual | 29 | 23 | 6 | direct_call_unsupported |
| 0x00418580 | proc | emitted_local_manual | 31 | 28 | 4 | op_unsupported |
| 0x004185F0 | proc | emitted_local_manual | 50 | 40 | 12 | direct_call_unsupported |
| 0x00418680 | proc | emitted_local_manual | 62 | 59 | 3 | direct_call_unsupported |
| 0x004187B0 | proc | emitted_local_manual | 74 | 61 | 19 | shift_variable |
| 0x00418880 | proc | emitted_local_manual | 56 | 49 | 8 | direct_call_unsupported |
| 0x00418940 | proc | emitted_local_manual | 31 | 25 | 7 | op_unsupported |
| 0x00418990 | proc | emitted_local_manual | 11 | 8 | 4 | direct_call_unsupported |
| 0x004189B0 | proc | emitted_local_manual | 38 | 33 | 7 | pop_without_push |
| 0x00418A30 | proc | emitted_local_manual | 56 | 50 | 8 | pop_without_push |
| 0x00418AE0 | proc | emitted_local_manual | 56 | 50 | 8 | pop_without_push |
| 0x00418B90 | proc | manual_function | 32 | 0 | 0 | unsupported_control_flow |
| 0x00418CC0 | proc | manual_function | 42 | 0 | 0 | unsupported_control_flow |
| 0x00418E30 | proc | emitted_local_manual | 11 | 9 | 2 | arg_address_taken |
| 0x00418E60 | proc | emitted_local_manual | 8 | 6 | 2 | arg_address_taken |
| 0x00418E80 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x00418EB0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00418ED0 | proc | emitted_local_manual | 20 | 15 | 7 | pop_without_push |
| 0x00418F10 | proc | emitted_local_manual | 22 | 15 | 7 | undefined_value |
| 0x00418F50 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x00418F80 | proc | emitted_local_manual | 16 | 11 | 5 | pop_without_push |
| 0x00418FC0 | proc | emitted_local_manual | 64 | 60 | 5 | pop_without_push |
| 0x004190E0 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x00419120 | proc | emitted_local_manual | 29 | 28 | 1 | undefined_value |
| 0x004191B0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004191D0 | proc | emitted_local_manual | 18 | 14 | 4 | pop_without_push |
| 0x00419230 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00419260 | proc | emitted_local_manual | 18 | 14 | 4 | pop_without_push |
| 0x004192C0 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x004192F0 | proc | emitted_local_manual | 240 | 216 | 27 | pop_without_push |
| 0x00419690 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004196B0 | proc | emitted_local_manual | 14 | 13 | 1 | flag_producer_unsupported |
| 0x004196F0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x00419720 | proc | emitted_local_manual | 18 | 14 | 5 | direct_call_unsupported |
| 0x00419770 | proc | emitted_local_manual | 20 | 18 | 2 | indirect_call |
| 0x004197A0 | proc | emitted_local_manual | 36 | 31 | 7 | pop_without_push |
| 0x00419840 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00419880 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004198A0 | proc | emitted_local_manual | 12 | 9 | 3 | indirect_call |
| 0x004198E0 | proc | emitted_local_manual | 20 | 17 | 4 | indirect_call |
| 0x00419940 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x00419970 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x004199B0 | proc | emitted_local_manual | 53 | 43 | 10 | direct_call_unsupported |
| 0x00419A70 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00419A90 | proc | emitted_local_manual | 19 | 16 | 3 | direct_call_unsupported |
| 0x00419AF0 | proc | emitted_local_manual | 117 | 106 | 13 | pop_without_push |
| 0x00419CC0 | proc | emitted_local_manual | 19 | 15 | 4 | undefined_value |
| 0x00419D20 | proc | emitted_local_manual | 175 | 161 | 16 | pop_without_push |
| 0x0041A000 | proc | emitted_local_manual | 42 | 34 | 11 | pop_without_push |
| 0x0041A090 | proc | emitted_local_manual | 20 | 16 | 5 | pop_without_push |
| 0x0041A0E0 | proc | emitted_local_manual | 17 | 16 | 1 | unknown_target |
| 0x0041A130 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x0041A160 | proc | emitted_local_manual | 16 | 14 | 2 | arg_address_taken |
| 0x0041A1A0 | proc | emitted_local_manual | 18 | 14 | 5 | direct_call_unsupported |
| 0x0041A200 | proc | emitted_local_manual | 25 | 19 | 7 | direct_call_unsupported |
| 0x0041A260 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x0041A290 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x0041A2C0 | proc | emitted_local_manual | 13 | 10 | 3 | indirect_call |
| 0x0041A300 | proc | emitted_local_manual | 35 | 26 | 12 | pop_without_push |
| 0x0041A370 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x0041A3A0 | proc | emitted_local_manual | 17 | 16 | 1 | flag_producer_unsupported |
| 0x0041A3F0 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x0041A420 | proc | emitted_auto | 17 | 17 | 0 | - |
| 0x0041A470 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x0041A4A0 | proc | emitted_local_manual | 18 | 13 | 7 | pop_without_push |
| 0x0041A4E0 | proc | emitted_local_manual | 18 | 13 | 7 | pop_without_push |
| 0x0041A520 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x0041A550 | proc | emitted_local_manual | 25 | 23 | 2 | direct_call_unsupported |
| 0x0041A590 | proc | emitted_local_manual | 42 | 34 | 8 | arg_address_taken |
| 0x0041A620 | proc | emitted_local_manual | 67 | 60 | 10 | pop_without_push |
| 0x0041A6C0 | proc | emitted_local_manual | 75 | 70 | 8 | undefined_value |
| 0x0041A780 | proc | emitted_local_manual | 45 | 39 | 8 | direct_call_unsupported |
| 0x0041A820 | proc | emitted_local_manual | 111 | 96 | 17 | pop_without_push |
| 0x0041A9B0 | proc | emitted_local_manual | 38 | 38 | 1 | undefined_value |
| 0x0041AA50 | proc | emitted_local_manual | 65 | 56 | 9 | arg_address_taken |
| 0x0041AB80 | proc | emitted_local_manual | 85 | 77 | 9 | direct_call_unsupported |
| 0x0041ACD0 | proc | emitted_local_manual | 91 | 85 | 7 | direct_call_unsupported |
| 0x0041AE40 | proc | emitted_local_manual | 215 | 193 | 28 | direct_call_unsupported |
| 0x0041B180 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x0041B1C0 | proc | emitted_local_manual | 103 | 88 | 18 | pop_without_push |
| 0x0041B360 | proc | emitted_local_manual | 24 | 22 | 2 | direct_call_unsupported |
| 0x0041B3A0 | proc | emitted_local_manual | 15 | 14 | 2 | direct_call_unsupported |
| 0x0041B3D0 | proc | emitted_local_manual | 70 | 62 | 9 | direct_call_unsupported |
| 0x0041B490 | proc | emitted_local_manual | 42 | 34 | 8 | arg_address_taken |
| 0x0041B520 | proc | emitted_local_manual | 29 | 27 | 2 | pop_without_push |
| 0x0041B580 | proc | emitted_local_manual | 77 | 69 | 11 | push_cross_block |
| 0x0041B640 | proc | manual_function | 243 | 0 | 0 | frame_modified |
| 0x0041B9B0 | proc | emitted_local_manual | 178 | 144 | 35 | op_unsupported |
| 0x0041BF50 | proc | emitted_local_manual | 112 | 96 | 18 | op_unsupported |
| 0x0041C300 | proc | emitted_local_manual | 112 | 93 | 21 | op_unsupported |
| 0x0041C6A0 | proc | emitted_local_manual | 58 | 50 | 8 | direct_call_unsupported |
| 0x0041C770 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x0041C7C0 | proc | emitted_local_manual | 80 | 65 | 16 | direct_call_unsupported |
| 0x0041C8D0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x0041C900 | proc | emitted_local_manual | 57 | 53 | 5 | direct_call_unsupported |
| 0x0041C9E0 | proc | manual_function | 92 | 0 | 0 | frame_register_read |
| 0x0041CAF0 | proc | emitted_local_manual | 33 | 24 | 9 | direct_call_unsupported |
| 0x0041CB50 | proc | manual_function | 90 | 0 | 0 | frame_register_read |
| 0x0041CC50 | proc | emitted_local_manual | 18 | 12 | 6 | pop_without_push |
| 0x0041CC90 | proc | manual_function | 72 | 0 | 0 | frame_register_read |
| 0x0041CD60 | proc | emitted_local_manual | 18 | 12 | 6 | pop_without_push |
| 0x0041CDA0 | proc | emitted_local_manual | 53 | 43 | 10 | direct_call_unsupported |
| 0x0041CE40 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x0041CE80 | proc | emitted_local_manual | 25 | 18 | 7 | direct_call_unsupported |
| 0x0041CED0 | proc | manual_function | 79 | 0 | 0 | frame_register_read |
| 0x0041CFB0 | proc | manual_function | 107 | 0 | 0 | frame_register_read |
| 0x0041D0E0 | proc | manual_function | 59 | 0 | 0 | frame_register_read |
| 0x0041D180 | proc | emitted_local_manual | 82 | 63 | 22 | direct_call_unsupported |
| 0x0041D290 | proc | emitted_local_manual | 78 | 61 | 19 | direct_call_unsupported |
| 0x0041D390 | proc | emitted_local_manual | 80 | 62 | 20 | direct_call_unsupported |
| 0x0041D490 | proc | emitted_local_manual | 78 | 61 | 19 | direct_call_unsupported |
| 0x0041D590 | proc | emitted_local_manual | 83 | 64 | 21 | direct_call_unsupported |
| 0x0041D6A0 | proc | emitted_local_manual | 70 | 53 | 19 | direct_call_unsupported |
| 0x0041D780 | proc | emitted_local_manual | 71 | 54 | 19 | direct_call_unsupported |
| 0x0041D860 | proc | emitted_local_manual | 71 | 54 | 19 | direct_call_unsupported |
| 0x0041D940 | proc | emitted_local_manual | 66 | 48 | 20 | direct_call_unsupported |
| 0x0041DA20 | proc | emitted_local_manual | 69 | 52 | 19 | direct_call_unsupported |
| 0x0041DB00 | proc | emitted_local_manual | 44 | 32 | 13 | direct_call_unsupported |
| 0x0041DBA0 | proc | manual_function | 369 | 0 | 0 | frame_register_read |
| 0x0041DFA0 | proc | emitted_local_manual | 89 | 69 | 20 | direct_call_unsupported |
| 0x0041E0A0 | proc | emitted_local_manual | 67 | 51 | 18 | direct_call_unsupported |
| 0x0041E180 | proc | emitted_local_manual | 70 | 53 | 19 | direct_call_unsupported |
| 0x0041E260 | proc | emitted_local_manual | 39 | 29 | 10 | direct_call_unsupported |
| 0x0041E2D0 | proc | manual_function | 117 | 0 | 0 | frame_register_read |
| 0x0041E420 | proc | manual_function | 102 | 0 | 0 | frame_register_read |
| 0x0041E540 | proc | manual_function | 107 | 0 | 0 | frame_register_read |
| 0x0041E670 | proc | manual_function | 130 | 0 | 0 | frame_register_read |
| 0x0041E7E0 | proc | emitted_local_manual | 63 | 49 | 16 | direct_call_unsupported |
| 0x0041E8C0 | proc | manual_function | 133 | 0 | 0 | frame_register_read |
| 0x0041EA30 | proc | manual_function | 84 | 0 | 0 | frame_register_read |
| 0x0041EB20 | proc | emitted_local_manual | 122 | 102 | 21 | direct_call_unsupported |
| 0x0041ECE0 | proc | emitted_local_manual | 17 | 13 | 4 | direct_call_unsupported |
| 0x0041ED20 | proc | emitted_local_manual | 32 | 24 | 8 | direct_call_unsupported |
| 0x0041ED80 | proc | emitted_local_manual | 95 | 75 | 20 | pop_without_push |
| 0x0041EEF0 | proc | emitted_local_manual | 222 | 198 | 24 | direct_call_unsupported |
| 0x0041F250 | proc | emitted_local_manual | 74 | 56 | 19 | direct_call_unsupported |
| 0x0041F320 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0041F350 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x0041F390 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x0041F3F0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x0041F450 | proc | emitted_local_manual | 13 | 9 | 4 | direct_call_unsupported |
| 0x0041F490 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0041F4E0 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0041F530 | proc | emitted_local_manual | 19 | 15 | 4 | direct_call_unsupported |
| 0x0041F580 | proc | emitted_local_manual | 50 | 39 | 12 | direct_call_unsupported |
| 0x0041F630 | proc | emitted_local_manual | 28 | 22 | 6 | direct_call_unsupported |
| 0x0041F690 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0041F6C0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x0041F720 | proc | emitted_local_manual | 33 | 25 | 8 | direct_call_unsupported |
| 0x0041F790 | proc | emitted_local_manual | 184 | 148 | 39 | direct_call_unsupported |
| 0x0041FA20 | proc | emitted_local_manual | 47 | 38 | 9 | direct_call_unsupported |
| 0x0041FAB0 | proc | emitted_local_manual | 20 | 16 | 4 | pop_without_push |
| 0x0041FB00 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x0041FB50 | proc | emitted_local_manual | 56 | 42 | 14 | direct_call_unsupported |
| 0x0041FBF0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0041FC20 | proc | emitted_local_manual | 132 | 102 | 30 | direct_call_unsupported |
| 0x0041FDD0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x0041FE10 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0041FE60 | proc | emitted_local_manual | 20 | 14 | 6 | direct_call_unsupported |
| 0x0041FEA0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0041FED0 | proc | emitted_local_manual | 26 | 19 | 7 | direct_call_unsupported |
| 0x0041FF20 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x0041FF60 | proc | emitted_local_manual | 57 | 38 | 19 | pop_without_push |
| 0x00420000 | proc | emitted_local_manual | 36 | 28 | 9 | direct_call_unsupported |
| 0x00420070 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x004200C0 | proc | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x00420110 | proc | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x00420160 | proc | emitted_local_manual | 67 | 55 | 12 | direct_call_unsupported |
| 0x00420240 | proc | emitted_local_manual | 19 | 13 | 6 | pop_without_push |
| 0x00420280 | proc | emitted_local_manual | 35 | 28 | 7 | direct_call_unsupported |
| 0x00420310 | proc | emitted_local_manual | 33 | 25 | 8 | direct_call_unsupported |
| 0x00420380 | proc | emitted_local_manual | 22 | 17 | 6 | direct_call_unsupported |
| 0x004203D0 | proc | emitted_local_manual | 33 | 29 | 4 | direct_call_unsupported |
| 0x00420450 | proc | emitted_local_manual | 40 | 34 | 6 | direct_call_unsupported |
| 0x004204D0 | proc | emitted_local_manual | 32 | 27 | 6 | direct_call_unsupported |
| 0x00420560 | proc | emitted_local_manual | 54 | 49 | 5 | direct_call_unsupported |
| 0x00420640 | proc | manual_function | 85 | 0 | 0 | frame_register_read |
| 0x00420740 | proc | emitted_local_manual | 32 | 27 | 6 | direct_call_unsupported |
| 0x004207D0 | proc | emitted_local_manual | 36 | 30 | 7 | direct_call_unsupported |
| 0x00420870 | proc | emitted_local_manual | 36 | 30 | 7 | direct_call_unsupported |
| 0x00420910 | proc | emitted_local_manual | 56 | 42 | 14 | direct_call_unsupported |
| 0x004209B0 | proc | emitted_local_manual | 44 | 36 | 8 | direct_call_unsupported |
| 0x00420A50 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00420A80 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00420AB0 | proc | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x00420B00 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00420B40 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00420B80 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00420BC0 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00420C00 | proc | emitted_local_manual | 24 | 19 | 6 | direct_call_unsupported |
| 0x00420C60 | proc | emitted_local_manual | 24 | 19 | 6 | direct_call_unsupported |
| 0x00420CC0 | proc | emitted_local_manual | 53 | 39 | 17 | direct_call_unsupported |
| 0x00420D90 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00420DC0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x00420E00 | proc | emitted_local_manual | 80 | 60 | 21 | direct_call_unsupported |
| 0x00420F10 | proc | emitted_local_manual | 21 | 17 | 5 | direct_call_unsupported |
| 0x00420F70 | proc | emitted_local_manual | 67 | 57 | 12 | direct_call_unsupported |
| 0x00421070 | proc | emitted_local_manual | 141 | 95 | 46 | direct_call_unsupported |
| 0x00421200 | proc | emitted_local_manual | 69 | 49 | 21 | direct_call_unsupported |
| 0x004212C0 | proc | emitted_local_manual | 64 | 54 | 12 | direct_call_unsupported |
| 0x004213C0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x004213F0 | proc | emitted_local_manual | 28 | 20 | 8 | pop_without_push |
| 0x00421450 | proc | emitted_local_manual | 179 | 147 | 32 | direct_call_unsupported |
| 0x00421690 | proc | emitted_local_manual | 165 | 139 | 26 | direct_call_unsupported |
| 0x004218D0 | proc | emitted_local_manual | 54 | 42 | 13 | direct_call_unsupported |
| 0x00421980 | proc | emitted_local_manual | 25 | 20 | 5 | direct_call_unsupported |
| 0x004219E0 | proc | emitted_local_manual | 29 | 23 | 6 | direct_call_unsupported |
| 0x00421A50 | proc | emitted_local_manual | 18 | 14 | 5 | direct_call_unsupported |
| 0x00421AA0 | proc | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x00421AF0 | proc | emitted_local_manual | 43 | 34 | 10 | pop_without_push |
| 0x00421B80 | proc | emitted_local_manual | 48 | 40 | 8 | direct_call_unsupported |
| 0x00421C10 | proc | emitted_local_manual | 39 | 33 | 6 | direct_call_unsupported |
| 0x00421CA0 | proc | emitted_local_manual | 28 | 25 | 3 | direct_call_unsupported |
| 0x00421D00 | proc | emitted_local_manual | 73 | 60 | 13 | direct_call_unsupported |
| 0x00421DE0 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x00421E20 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00421E50 | proc | emitted_local_manual | 21 | 15 | 6 | direct_call_unsupported |
| 0x00421EA0 | proc | emitted_local_manual | 142 | 84 | 59 | fp_or_vector |
| 0x00422070 | proc | emitted_local_manual | 21 | 15 | 6 | direct_call_unsupported |
| 0x004220B0 | proc | emitted_local_manual | 35 | 29 | 6 | direct_call_unsupported |
| 0x00422120 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00422150 | proc | emitted_local_manual | 92 | 75 | 17 | direct_call_unsupported |
| 0x00422240 | proc | emitted_local_manual | 35 | 25 | 10 | direct_call_unsupported |
| 0x004222B0 | proc | emitted_local_manual | 80 | 68 | 12 | direct_call_unsupported |
| 0x004223A0 | proc | emitted_local_manual | 35 | 25 | 10 | direct_call_unsupported |
| 0x00422410 | proc | emitted_local_manual | 58 | 45 | 13 | direct_call_unsupported |
| 0x004224E0 | proc | manual_function | 327 | 0 | 0 | frame_register_read |
| 0x00422860 | proc | emitted_local_manual | 30 | 24 | 7 | direct_call_unsupported |
| 0x004228C0 | proc | emitted_local_manual | 39 | 28 | 12 | direct_call_unsupported |
| 0x00422930 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00422960 | proc | emitted_local_manual | 19 | 13 | 6 | pop_without_push |
| 0x004229A0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x004229D0 | proc | emitted_local_manual | 63 | 46 | 19 | direct_call_unsupported |
| 0x00422AB0 | proc | emitted_local_manual | 77 | 57 | 20 | direct_call_unsupported |
| 0x00422BC0 | proc | emitted_local_manual | 28 | 20 | 8 | direct_call_unsupported |
| 0x00422C20 | proc | emitted_local_manual | 45 | 33 | 12 | direct_call_unsupported |
| 0x00422CB0 | proc | emitted_local_manual | 109 | 90 | 19 | direct_call_unsupported |
| 0x00422E00 | proc | emitted_local_manual | 33 | 24 | 9 | direct_call_unsupported |
| 0x00422E70 | proc | manual_function | 93 | 0 | 0 | frame_register_read |
| 0x00422F80 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00422FD0 | proc | emitted_local_manual | 42 | 25 | 17 | fp_or_vector |
| 0x00423060 | proc | emitted_local_manual | 45 | 27 | 18 | fp_or_vector |
| 0x004230F0 | proc | emitted_local_manual | 39 | 25 | 14 | fp_or_vector |
| 0x00423170 | proc | emitted_local_manual | 41 | 30 | 11 | direct_call_unsupported |
| 0x004231F0 | proc | emitted_local_manual | 72 | 56 | 16 | direct_call_unsupported |
| 0x004232C0 | proc | emitted_local_manual | 68 | 53 | 15 | direct_call_unsupported |
| 0x00423390 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x004233E0 | proc | emitted_local_manual | 56 | 42 | 14 | direct_call_unsupported |
| 0x00423480 | proc | emitted_local_manual | 88 | 66 | 22 | direct_call_unsupported |
| 0x00423580 | proc | manual_function | 56 | 0 | 0 | frame_register_read |
| 0x00423620 | proc | emitted_local_manual | 33 | 25 | 8 | direct_call_unsupported |
| 0x00423690 | proc | emitted_local_manual | 71 | 58 | 13 | direct_call_unsupported |
| 0x00423770 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x004237B0 | proc | emitted_local_manual | 144 | 114 | 30 | direct_call_unsupported |
| 0x00423980 | proc | emitted_local_manual | 33 | 25 | 8 | direct_call_unsupported |
| 0x004239F0 | proc | emitted_local_manual | 56 | 43 | 13 | pop_without_push |
| 0x00423A30 | proc | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x00423A80 | proc | emitted_local_manual | 29 | 20 | 9 | direct_call_unsupported |
| 0x00423AE0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00423B20 | proc | manual_function | 40 | 0 | 0 | frame_register_read |
| 0x00423BA0 | proc | manual_function | 40 | 0 | 0 | frame_register_read |
| 0x00423C20 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00423C60 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00423CA0 | proc | emitted_local_manual | 50 | 31 | 19 | fp_or_vector |
| 0x00423D40 | proc | emitted_local_manual | 53 | 33 | 20 | fp_or_vector |
| 0x00423DE0 | proc | emitted_local_manual | 47 | 31 | 16 | fp_or_vector |
| 0x00423E70 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x00423EC0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00423F00 | proc | emitted_local_manual | 43 | 32 | 11 | direct_call_unsupported |
| 0x00423F80 | proc | emitted_local_manual | 28 | 20 | 8 | direct_call_unsupported |
| 0x00423FE0 | proc | manual_function | 50 | 0 | 0 | frame_register_read |
| 0x00424080 | proc | emitted_local_manual | 38 | 22 | 16 | fp_or_vector |
| 0x00424100 | proc | emitted_local_manual | 41 | 24 | 17 | fp_or_vector |
| 0x00424180 | proc | emitted_local_manual | 35 | 22 | 13 | fp_or_vector |
| 0x004241F0 | proc | emitted_local_manual | 46 | 28 | 18 | fp_or_vector |
| 0x00424290 | proc | emitted_local_manual | 49 | 30 | 19 | fp_or_vector |
| 0x00424330 | proc | emitted_local_manual | 43 | 28 | 15 | fp_or_vector |
| 0x004243B0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x004243F0 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x00424440 | proc | emitted_local_manual | 68 | 53 | 15 | direct_call_unsupported |
| 0x00424510 | proc | emitted_local_manual | 46 | 28 | 18 | fp_or_vector |
| 0x004245B0 | proc | emitted_local_manual | 43 | 28 | 15 | fp_or_vector |
| 0x00424630 | proc | emitted_local_manual | 43 | 28 | 15 | fp_or_vector |
| 0x004246B0 | proc | emitted_local_manual | 135 | 109 | 26 | direct_call_unsupported |
| 0x00424880 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x004248C0 | proc | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x00424900 | proc | emitted_local_manual | 35 | 26 | 9 | direct_call_unsupported |
| 0x00424970 | proc | manual_function | 375 | 0 | 0 | frame_register_read |
| 0x00424DA0 | proc | emitted_local_manual | 142 | 112 | 30 | direct_call_unsupported |
| 0x00424FA0 | proc | emitted_local_manual | 145 | 114 | 31 | direct_call_unsupported |
| 0x004251A0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x004251E0 | proc | emitted_local_manual | 32 | 22 | 10 | direct_call_unsupported |
| 0x00425250 | proc | emitted_local_manual | 45 | 33 | 12 | fp_or_vector |
| 0x004252E0 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x00425310 | proc | emitted_local_manual | 109 | 90 | 19 | direct_call_unsupported |
| 0x00425460 | proc | emitted_local_manual | 58 | 48 | 11 | direct_call_unsupported |
| 0x00425530 | proc | emitted_local_manual | 49 | 39 | 10 | direct_call_unsupported |
| 0x004255E0 | proc | manual_function | 233 | 0 | 0 | frame_register_read |
| 0x004258C0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x004258F0 | proc | emitted_local_manual | 51 | 38 | 13 | direct_call_unsupported |
| 0x00425980 | proc | emitted_local_manual | 51 | 38 | 13 | direct_call_unsupported |
| 0x00425A10 | proc | emitted_local_manual | 59 | 44 | 15 | direct_call_unsupported |
| 0x00425AB0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00425AE0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00425B20 | proc | emitted_local_manual | 46 | 28 | 18 | fp_or_vector |
| 0x00425BC0 | proc | emitted_local_manual | 39 | 22 | 17 | direct_call_unsupported |
| 0x00425C30 | proc | emitted_local_manual | 34 | 20 | 14 | direct_call_unsupported |
| 0x00425CA0 | proc | manual_function | 44 | 0 | 0 | frame_register_read |
| 0x00425D20 | proc | emitted_local_manual | 43 | 32 | 11 | pop_without_push |
| 0x00425DB0 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x00425E20 | proc | emitted_local_manual | 22 | 17 | 5 | direct_call_unsupported |
| 0x00425E70 | proc | emitted_local_manual | 43 | 32 | 11 | direct_call_unsupported |
| 0x00425EF0 | proc | emitted_local_manual | 29 | 20 | 9 | direct_call_unsupported |
| 0x00425F50 | proc | emitted_local_manual | 49 | 39 | 10 | direct_call_unsupported |
| 0x00425FF0 | proc | emitted_local_manual | 45 | 36 | 9 | direct_call_unsupported |
| 0x00426080 | proc | emitted_local_manual | 38 | 28 | 10 | direct_call_unsupported |
| 0x004260F0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00426120 | proc | emitted_local_manual | 78 | 59 | 20 | direct_call_unsupported |
| 0x00426200 | proc | emitted_local_manual | 23 | 17 | 6 | pop_without_push |
| 0x00426260 | proc | emitted_local_manual | 23 | 17 | 6 | pop_without_push |
| 0x004262C0 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x00426310 | proc | emitted_local_manual | 24 | 18 | 6 | direct_call_unsupported |
| 0x00426360 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00426390 | proc | emitted_local_manual | 19 | 13 | 6 | pop_without_push |
| 0x004263D0 | proc | emitted_local_manual | 25 | 19 | 6 | direct_call_unsupported |
| 0x00426420 | proc | emitted_local_manual | 63 | 48 | 15 | direct_call_unsupported |
| 0x00426500 | proc | emitted_local_manual | 13 | 9 | 4 | direct_call_unsupported |
| 0x00426540 | proc | emitted_local_manual | 57 | 38 | 19 | pop_without_push |
| 0x004265E0 | proc | emitted_local_manual | 19 | 13 | 6 | pop_without_push |
| 0x00426620 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00426650 | proc | emitted_local_manual | 26 | 19 | 7 | direct_call_unsupported |
| 0x004266A0 | proc | emitted_local_manual | 83 | 70 | 13 | direct_call_unsupported |
| 0x004267D0 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x00426820 | proc | emitted_local_manual | 28 | 22 | 6 | direct_call_unsupported |
| 0x00426890 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x004268D0 | proc | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x00426910 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00426940 | proc | emitted_local_manual | 20 | 14 | 6 | direct_call_unsupported |
| 0x00426990 | proc | emitted_local_manual | 26 | 19 | 7 | direct_call_unsupported |
| 0x004269F0 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00426A30 | proc | emitted_local_manual | 25 | 19 | 6 | direct_call_unsupported |
| 0x00426A90 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x00426AE0 | proc | emitted_local_manual | 19 | 13 | 6 | pop_without_push |
| 0x00426B20 | proc | emitted_local_manual | 17 | 13 | 4 | direct_call_unsupported |
| 0x00426B60 | proc | emitted_local_manual | 36 | 30 | 6 | direct_call_unsupported |
| 0x00426BD0 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x00426C20 | proc | emitted_local_manual | 68 | 53 | 15 | direct_call_unsupported |
| 0x00426CF0 | proc | emitted_local_manual | 72 | 56 | 16 | direct_call_unsupported |
| 0x00426DC0 | proc | emitted_local_manual | 21 | 15 | 6 | direct_call_unsupported |
| 0x00426E10 | proc | emitted_local_manual | 28 | 19 | 9 | direct_call_unsupported |
| 0x00426E70 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00426EB0 | proc | emitted_local_manual | 73 | 59 | 14 | direct_call_unsupported |
| 0x00426F80 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00426FC0 | proc | emitted_local_manual | 41 | 20 | 21 | direct_call_unsupported |
| 0x00427040 | proc | manual_function | 69 | 0 | 0 | frame_register_read |
| 0x00427110 | proc | manual_function | 140 | 0 | 0 | frame_register_read |
| 0x004272B0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x004272F0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00427330 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x00427380 | proc | emitted_local_manual | 68 | 53 | 15 | direct_call_unsupported |
| 0x00427450 | proc | emitted_local_manual | 72 | 56 | 16 | direct_call_unsupported |
| 0x00427520 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00427560 | proc | emitted_local_manual | 42 | 25 | 17 | fp_or_vector |
| 0x004275F0 | proc | emitted_local_manual | 45 | 27 | 18 | fp_or_vector |
| 0x00427680 | proc | emitted_local_manual | 39 | 25 | 14 | fp_or_vector |
| 0x00427700 | proc | emitted_local_manual | 50 | 31 | 19 | fp_or_vector |
| 0x004277A0 | proc | emitted_local_manual | 53 | 33 | 20 | fp_or_vector |
| 0x00427840 | proc | emitted_local_manual | 47 | 31 | 16 | fp_or_vector |
| 0x004278D0 | proc | manual_function | 40 | 0 | 0 | frame_register_read |
| 0x00427950 | proc | emitted_local_manual | 28 | 19 | 9 | fp_or_vector |
| 0x004279B0 | proc | emitted_local_manual | 26 | 14 | 12 | direct_call_unsupported |
| 0x00427A00 | proc | emitted_local_manual | 45 | 27 | 18 | fp_or_vector |
| 0x00427A90 | proc | emitted_local_manual | 63 | 50 | 13 | direct_call_unsupported |
| 0x00427B60 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00427BA0 | proc | emitted_local_manual | 73 | 59 | 14 | direct_call_unsupported |
| 0x00427C70 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00427CB0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00427CF0 | proc | emitted_local_manual | 77 | 62 | 15 | direct_call_unsupported |
| 0x00427DD0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00427E10 | proc | emitted_local_manual | 42 | 25 | 17 | fp_or_vector |
| 0x00427EA0 | proc | emitted_local_manual | 45 | 27 | 18 | fp_or_vector |
| 0x00427F30 | proc | emitted_local_manual | 39 | 25 | 14 | fp_or_vector |
| 0x00427FB0 | proc | manual_function | 40 | 0 | 0 | frame_register_read |
| 0x00428030 | proc | emitted_local_manual | 50 | 31 | 19 | fp_or_vector |
| 0x004280D0 | proc | emitted_local_manual | 53 | 33 | 20 | fp_or_vector |
| 0x00428170 | proc | emitted_local_manual | 47 | 31 | 16 | fp_or_vector |
| 0x00428200 | proc | emitted_local_manual | 81 | 65 | 16 | direct_call_unsupported |
| 0x004282E0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00428320 | proc | emitted_local_manual | 46 | 35 | 13 | fp_or_vector |
| 0x004283B0 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x00428400 | proc | emitted_local_manual | 69 | 44 | 25 | fp_or_vector |
| 0x004284D0 | proc | emitted_local_manual | 34 | 30 | 5 | direct_call_unsupported |
| 0x00428520 | proc | emitted_local_manual | 30 | 28 | 2 | pop_without_push |
| 0x00428580 | proc | emitted_local_manual | 34 | 32 | 2 | pop_without_push |
| 0x004285F0 | proc | emitted_local_manual | 109 | 100 | 12 | pop_without_push |
| 0x00428700 | proc | emitted_local_manual | 98 | 90 | 11 | pop_without_push |
| 0x00428810 | proc | emitted_local_manual | 33 | 31 | 2 | pop_without_push |
| 0x00428880 | proc | emitted_local_manual | 107 | 98 | 12 | flag_cross_block |
| 0x00428990 | proc | emitted_local_manual | 82 | 69 | 16 | pop_without_push |
| 0x00428A60 | proc | emitted_local_manual | 237 | 209 | 28 | direct_call_unsupported |
| 0x00428DB0 | proc | emitted_local_manual | 23 | 19 | 5 | direct_call_unsupported |
| 0x00428E00 | proc | emitted_local_manual | 109 | 100 | 9 | op_unsupported |
| 0x00428F10 | proc | emitted_local_manual | 111 | 102 | 9 | op_unsupported |
| 0x00429020 | proc | emitted_local_manual | 90 | 81 | 12 | pop_without_push |
| 0x004290F0 | proc | emitted_local_manual | 154 | 136 | 21 | direct_call_unsupported |
| 0x00429270 | proc | manual_function | 51 | 0 | 0 | frame_register_read |
| 0x00429300 | proc | emitted_local_manual | 65 | 57 | 11 | direct_call_unsupported |
| 0x00429390 | proc | emitted_local_manual | 67 | 53 | 14 | direct_call_unsupported |
| 0x00429460 | proc | manual_function | 125 | 0 | 0 | frame_register_read |
| 0x00429830 | proc | emitted_local_manual | 52 | 46 | 6 | direct_call_unsupported |
| 0x004298F0 | proc | emitted_local_manual | 76 | 62 | 17 | pop_without_push |
| 0x004299A0 | proc | emitted_local_manual | 127 | 113 | 16 | direct_call_unsupported |
| 0x00429AD0 | proc | emitted_local_manual | 355 | 339 | 16 | flag_cross_block |
| 0x00429EB0 | proc | emitted_local_manual | 53 | 47 | 8 | pop_without_push |
| 0x00429F30 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x00429F60 | proc | emitted_local_manual | 49 | 41 | 8 | direct_call_unsupported |
| 0x00429FE0 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0042A0B0 | proc | manual_function | 72 | 0 | 0 | frame_register_read |
| 0x0042A180 | proc | emitted_local_manual | 94 | 81 | 15 | direct_call_unsupported |
| 0x0042A250 | proc | emitted_local_manual | 49 | 41 | 9 | direct_call_unsupported |
| 0x0042A2C0 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0042A370 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0042A420 | proc | emitted_local_manual | 219 | 180 | 41 | direct_call_unsupported |
| 0x0042A9B0 | proc | emitted_local_manual | 26 | 20 | 7 | undefined_value |
| 0x0042AA00 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042AA30 | proc | emitted_local_manual | 39 | 33 | 10 | undefined_value |
| 0x0042AA90 | proc | emitted_local_manual | 80 | 69 | 11 | direct_call_unsupported |
| 0x0042AB40 | proc | emitted_local_manual | 25 | 20 | 7 | pop_without_push |
| 0x0042AB70 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0042AC40 | proc | emitted_local_manual | 35 | 31 | 6 | pop_without_push |
| 0x0042ACC0 | proc | emitted_local_manual | 71 | 60 | 14 | direct_call_unsupported |
| 0x0042ADD0 | proc | emitted_local_manual | 34 | 31 | 4 | direct_call_unsupported |
| 0x0042AE40 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x0042AE70 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0042AEA0 | proc | emitted_local_manual | 344 | 287 | 59 | direct_call_unsupported |
| 0x0042B4B0 | proc | emitted_local_manual | 289 | 242 | 47 | op_unsupported |
| 0x0042BA00 | proc | emitted_local_manual | 242 | 203 | 41 | op_unsupported |
| 0x0042BF60 | proc | emitted_local_manual | 314 | 270 | 46 | direct_call_unsupported |
| 0x0042C570 | proc | emitted_local_manual | 41 | 33 | 8 | direct_call_unsupported |
| 0x0042C5E0 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0042C620 | proc | emitted_local_manual | 23 | 16 | 7 | direct_call_unsupported |
| 0x0042C660 | proc | emitted_local_manual | 23 | 16 | 7 | direct_call_unsupported |
| 0x0042C6A0 | proc | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x0042C6E0 | proc | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x0042C720 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x0042C750 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0042C790 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x0042C7D0 | proc | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x0042C820 | proc | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x0042C870 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042C8C0 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042C910 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042C960 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042C9B0 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CA00 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CA50 | proc | emitted_local_manual | 51 | 43 | 8 | direct_call_unsupported |
| 0x0042CB00 | proc | emitted_local_manual | 28 | 20 | 8 | undefined_value |
| 0x0042CB50 | proc | emitted_local_manual | 29 | 21 | 8 | undefined_value |
| 0x0042CBA0 | proc | emitted_local_manual | 20 | 16 | 4 | direct_call_unsupported |
| 0x0042CBE0 | proc | emitted_local_manual | 60 | 52 | 8 | direct_call_unsupported |
| 0x0042CC90 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CCE0 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CD30 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CD80 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CDD0 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CE20 | proc | emitted_local_manual | 25 | 17 | 8 | direct_call_unsupported |
| 0x0042CE70 | proc | emitted_local_manual | 25 | 18 | 7 | direct_call_unsupported |
| 0x0042CEC0 | proc | emitted_local_manual | 27 | 17 | 10 | fp_or_vector |
| 0x0042CF10 | proc | emitted_local_manual | 102 | 78 | 24 | direct_call_unsupported |
| 0x0042D010 | proc | emitted_local_manual | 88 | 73 | 15 | direct_call_unsupported |
| 0x0042D110 | proc | emitted_local_manual | 23 | 19 | 5 | direct_call_unsupported |
| 0x0042D150 | proc | emitted_local_manual | 25 | 19 | 6 | direct_call_unsupported |
| 0x0042D1A0 | proc | emitted_local_manual | 27 | 17 | 10 | fp_or_vector |
| 0x0042D1F0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042D220 | proc | emitted_local_manual | 35 | 29 | 6 | direct_call_unsupported |
| 0x0042D290 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042D2C0 | proc | emitted_local_manual | 12 | 10 | 2 | direct_call_unsupported |
| 0x0042D2F0 | proc | emitted_local_manual | 52 | 40 | 13 | direct_call_unsupported |
| 0x0042D390 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x0042D3D0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x0042D410 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042D440 | proc | emitted_local_manual | 35 | 29 | 6 | direct_call_unsupported |
| 0x0042D4A0 | proc | emitted_local_manual | 42 | 32 | 10 | direct_call_unsupported |
| 0x0042D510 | proc | emitted_local_manual | 41 | 33 | 8 | direct_call_unsupported |
| 0x0042D580 | proc | emitted_local_manual | 65 | 50 | 16 | direct_call_unsupported |
| 0x0042D650 | proc | emitted_local_manual | 60 | 46 | 14 | direct_call_unsupported |
| 0x0042D700 | proc | emitted_local_manual | 105 | 81 | 24 | direct_call_unsupported |
| 0x0042D830 | proc | emitted_local_manual | 56 | 43 | 13 | direct_call_unsupported |
| 0x0042D8E0 | proc | emitted_local_manual | 51 | 37 | 14 | direct_call_unsupported |
| 0x0042D980 | proc | emitted_local_manual | 122 | 91 | 31 | direct_call_unsupported |
| 0x0042DB10 | proc | emitted_local_manual | 104 | 80 | 24 | direct_call_unsupported |
| 0x0042DC70 | proc | emitted_local_manual | 117 | 88 | 29 | direct_call_unsupported |
| 0x0042DDE0 | proc | emitted_local_manual | 108 | 80 | 28 | direct_call_unsupported |
| 0x0042DF40 | proc | emitted_local_manual | 43 | 34 | 9 | direct_call_unsupported |
| 0x0042DFC0 | proc | emitted_local_manual | 71 | 50 | 21 | arg_address_taken |
| 0x0042E0A0 | proc | emitted_local_manual | 101 | 70 | 31 | arg_address_taken |
| 0x0042E1F0 | proc | emitted_local_manual | 100 | 71 | 30 | direct_call_unsupported |
| 0x0042E320 | proc | emitted_local_manual | 109 | 81 | 28 | direct_call_unsupported |
| 0x0042E460 | proc | emitted_local_manual | 39 | 28 | 11 | pop_without_push |
| 0x0042E4D0 | proc | emitted_local_manual | 19 | 15 | 4 | direct_call_unsupported |
| 0x0042E510 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042E540 | proc | emitted_local_manual | 100 | 76 | 25 | direct_call_unsupported |
| 0x0042E670 | proc | emitted_local_manual | 81 | 62 | 20 | direct_call_unsupported |
| 0x0042E770 | proc | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x0042E7C0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x0042E800 | proc | emitted_local_manual | 24 | 17 | 7 | direct_call_unsupported |
| 0x0042E850 | proc | emitted_local_manual | 28 | 20 | 8 | direct_call_unsupported |
| 0x0042E8A0 | proc | emitted_local_manual | 18 | 13 | 5 | direct_call_unsupported |
| 0x0042E8E0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042E910 | proc | emitted_local_manual | 14 | 10 | 4 | direct_call_unsupported |
| 0x0042E940 | proc | emitted_local_manual | 152 | 132 | 21 | direct_call_unsupported |
| 0x0042EAE0 | proc | emitted_local_manual | 53 | 42 | 11 | direct_call_unsupported |
| 0x0042EB80 | proc | emitted_local_manual | 172 | 148 | 25 | direct_call_unsupported |
| 0x0042ED90 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042EDC0 | proc | emitted_local_manual | 24 | 19 | 5 | direct_call_unsupported |
| 0x0042EE10 | proc | manual_function | 108 | 0 | 0 | frame_register_read |
| 0x0042EF50 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0042EF90 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x0042EFD0 | proc | emitted_local_manual | 43 | 35 | 8 | direct_call_unsupported |
| 0x0042F040 | proc | emitted_local_manual | 154 | 128 | 26 | op_unsupported |
| 0x0042F230 | proc | emitted_local_manual | 236 | 200 | 36 | op_unsupported |
| 0x0042F560 | proc | emitted_local_manual | 152 | 130 | 23 | op_unsupported |
| 0x0042F7A0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042F7D0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x0042F810 | proc | emitted_local_manual | 58 | 49 | 9 | direct_call_unsupported |
| 0x0042F8B0 | proc | emitted_local_manual | 40 | 29 | 11 | direct_call_unsupported |
| 0x0042F920 | proc | emitted_local_manual | 41 | 29 | 12 | direct_call_unsupported |
| 0x0042F990 | proc | emitted_local_manual | 55 | 46 | 9 | direct_call_unsupported |
| 0x0042FA20 | proc | emitted_local_manual | 55 | 46 | 9 | direct_call_unsupported |
| 0x0042FAC0 | proc | emitted_local_manual | 44 | 35 | 10 | direct_call_unsupported |
| 0x0042FB40 | proc | emitted_local_manual | 43 | 31 | 12 | direct_call_unsupported |
| 0x0042FBC0 | proc | emitted_local_manual | 96 | 77 | 22 | direct_call_unsupported |
| 0x0042FCF0 | proc | emitted_local_manual | 34 | 24 | 10 | pop_without_push |
| 0x0042FD60 | proc | emitted_local_manual | 126 | 104 | 22 | direct_call_unsupported |
| 0x0042FEC0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0042FEF0 | proc | emitted_local_manual | 184 | 140 | 44 | direct_call_unsupported |
| 0x00430170 | proc | emitted_local_manual | 117 | 98 | 19 | direct_call_unsupported |
| 0x004302B0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004302E0 | proc | emitted_local_manual | 34 | 28 | 6 | direct_call_unsupported |
| 0x00430340 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00430380 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x004303C0 | proc | emitted_local_manual | 46 | 28 | 18 | direct_call_unsupported |
| 0x00430450 | proc | emitted_local_manual | 46 | 28 | 18 | direct_call_unsupported |
| 0x004304E0 | proc | emitted_local_manual | 67 | 40 | 28 | fp_or_vector |
| 0x004305A0 | proc | emitted_local_manual | 66 | 43 | 24 | direct_call_unsupported |
| 0x00430650 | proc | emitted_local_manual | 58 | 40 | 19 | direct_call_unsupported |
| 0x004306F0 | proc | emitted_local_manual | 32 | 24 | 8 | direct_call_unsupported |
| 0x00430750 | proc | emitted_local_manual | 28 | 19 | 9 | direct_call_unsupported |
| 0x004307B0 | proc | emitted_local_manual | 28 | 19 | 9 | direct_call_unsupported |
| 0x00430810 | proc | emitted_local_manual | 12 | 10 | 2 | direct_call_unsupported |
| 0x00430840 | proc | emitted_local_manual | 24 | 19 | 5 | direct_call_unsupported |
| 0x00430890 | proc | emitted_local_manual | 33 | 26 | 7 | direct_call_unsupported |
| 0x00430900 | proc | emitted_local_manual | 22 | 18 | 5 | direct_call_unsupported |
| 0x00430940 | proc | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x00430990 | proc | emitted_local_manual | 24 | 18 | 7 | direct_call_unsupported |
| 0x004309E0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x00430A20 | proc | emitted_local_manual | 13 | 12 | 1 | direct_call_unsupported |
| 0x00430A50 | proc | emitted_local_manual | 29 | 20 | 9 | fp_or_vector |
| 0x00430AB0 | proc | emitted_local_manual | 29 | 20 | 9 | fp_or_vector |
| 0x00430B10 | proc | emitted_local_manual | 29 | 20 | 9 | fp_or_vector |
| 0x00430B70 | proc | emitted_local_manual | 29 | 20 | 9 | fp_or_vector |
| 0x00430BD0 | proc | emitted_local_manual | 32 | 20 | 12 | fp_or_vector |
| 0x00430C30 | proc | emitted_local_manual | 17 | 11 | 6 | direct_call_unsupported |
| 0x00430C70 | proc | emitted_local_manual | 24 | 18 | 6 | direct_call_unsupported |
| 0x00430CB0 | proc | emitted_local_manual | 17 | 12 | 5 | direct_call_unsupported |
| 0x00430CF0 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x00430D60 | proc | emitted_local_manual | 28 | 20 | 8 | direct_call_unsupported |
| 0x00430DB0 | proc | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x00430DF0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00430E30 | proc | emitted_local_manual | 40 | 31 | 9 | direct_call_unsupported |
| 0x00430EA0 | proc | emitted_local_manual | 40 | 31 | 9 | direct_call_unsupported |
| 0x00430F10 | proc | emitted_local_manual | 39 | 32 | 7 | direct_call_unsupported |
| 0x00430F80 | proc | emitted_local_manual | 39 | 32 | 7 | direct_call_unsupported |
| 0x00430FF0 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x00431060 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x004310D0 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00431110 | proc | emitted_local_manual | 52 | 40 | 13 | direct_call_unsupported |
| 0x004311B0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x004311F0 | proc | emitted_local_manual | 19 | 14 | 5 | direct_call_unsupported |
| 0x00431230 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x00431270 | proc | emitted_local_manual | 171 | 134 | 38 | frame_indexed |
| 0x00431460 | proc | emitted_local_manual | 227 | 179 | 48 | direct_call_unsupported |
| 0x004316E0 | proc | emitted_local_manual | 153 | 117 | 39 | direct_call_unsupported |
| 0x004318A0 | proc | emitted_local_manual | 129 | 99 | 30 | direct_call_unsupported |
| 0x00431A10 | proc | emitted_local_manual | 49 | 39 | 10 | direct_call_unsupported |
| 0x00431AA0 | proc | emitted_local_manual | 72 | 39 | 33 | fp_or_vector |
| 0x00431B60 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00431BA0 | proc | manual_function | 120 | 0 | 0 | frame_register_read |
| 0x00431CF0 | proc | manual_function | 245 | 0 | 0 | frame_register_read |
| 0x00431FC0 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x00432000 | proc | manual_function | 120 | 0 | 0 | frame_register_read |
| 0x00432150 | proc | emitted_local_manual | 162 | 132 | 30 | direct_call_unsupported |
| 0x00432300 | proc | emitted_local_manual | 70 | 58 | 12 | direct_call_unsupported |
| 0x004323C0 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x004323F0 | proc | emitted_local_manual | 59 | 52 | 9 | pop_without_push |
| 0x00432480 | proc | emitted_local_manual | 162 | 135 | 30 | direct_call_unsupported |
| 0x00432600 | proc | manual_function | 95 | 0 | 0 | frame_register_read |
| 0x00432720 | proc | emitted_local_manual | 53 | 45 | 11 | undefined_value |
| 0x004327A0 | proc | emitted_local_manual | 82 | 71 | 12 | direct_call_unsupported |
| 0x00432860 | proc | emitted_local_manual | 58 | 51 | 8 | direct_call_unsupported |
| 0x004328F0 | proc | emitted_local_manual | 382 | 321 | 65 | direct_call_unsupported |
| 0x00432DD0 | proc | emitted_local_manual | 348 | 305 | 46 | direct_call_unsupported |
| 0x00433290 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x004332D0 | proc | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x00433310 | proc | emitted_local_manual | 262 | 220 | 44 | direct_call_unsupported |
| 0x00433660 | proc | emitted_local_manual | 62 | 47 | 15 | direct_call_unsupported |
| 0x00433710 | proc | emitted_local_manual | 107 | 80 | 27 | direct_call_unsupported |
| 0x00433820 | proc | emitted_local_manual | 87 | 65 | 23 | direct_call_unsupported |
| 0x00433930 | proc | emitted_local_manual | 100 | 73 | 27 | direct_call_unsupported |
| 0x00433A40 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x00433A70 | proc | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x00433AB0 | proc | emitted_local_manual | 180 | 139 | 43 | arg_address_taken |
| 0x00433CE0 | proc | emitted_local_manual | 82 | 61 | 22 | direct_call_unsupported |
| 0x00433DE0 | proc | emitted_local_manual | 186 | 141 | 45 | direct_call_unsupported |
| 0x00433FD0 | proc | emitted_local_manual | 236 | 195 | 44 | direct_call_unsupported |
| 0x00434260 | proc | emitted_local_manual | 177 | 141 | 44 | direct_call_unsupported |
| 0x004344A0 | proc | manual_function | 85 | 0 | 0 | unsupported_control_flow |
| 0x00434720 | proc | emitted_local_manual | 82 | 65 | 18 | direct_call_unsupported |
| 0x00434830 | proc | emitted_local_manual | 83 | 64 | 20 | direct_call_unsupported |
| 0x00434910 | proc | emitted_local_manual | 181 | 154 | 28 | direct_call_unsupported |
| 0x00434AF0 | proc | emitted_local_manual | 197 | 166 | 33 | direct_call_unsupported |
| 0x00434D00 | proc | emitted_local_manual | 100 | 87 | 15 | direct_call_unsupported |
| 0x00434E00 | proc | emitted_local_manual | 108 | 93 | 19 | direct_call_unsupported |
| 0x00434F10 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x00434F60 | proc | emitted_local_manual | 40 | 30 | 10 | direct_call_unsupported |
| 0x00434FE0 | proc | emitted_local_manual | 76 | 56 | 20 | direct_call_unsupported |
| 0x004350B0 | proc | emitted_local_manual | 10 | 8 | 2 | direct_call_unsupported |
| 0x004350E0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004350F0 | proc | emitted_local_manual | 525 | 322 | 205 | push_cross_block |
| 0x00435800 | proc | emitted_local_manual | 572 | 553 | 22 | arg_address_taken |
| 0x00436380 | proc | emitted_local_manual | 86 | 76 | 14 | direct_call_unsupported |
| 0x004364E0 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x00436500 | proc | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x00436520 | proc | emitted_local_manual | 11 | 8 | 3 | string_op |
| 0x00436550 | proc | emitted_local_manual | 80 | 75 | 5 | pop_without_push |
| 0x004366A0 | proc | emitted_local_manual | 55 | 49 | 10 | pop_without_push |
| 0x004367B0 | proc | emitted_local_manual | 237 | 202 | 39 | direct_call_unsupported |
| 0x00436A80 | proc | emitted_local_manual | 101 | 93 | 11 | pop_without_push |
| 0x00436B90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00436BC0 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00436BD0 | proc | emitted_auto | 56 | 56 | 0 | - |
| 0x00436C60 | proc | emitted_auto | 55 | 55 | 0 | - |
| 0x00436D00 | proc | emitted_local_manual | 30 | 21 | 13 | undefined_value |
| 0x00436D50 | proc | emitted_local_manual | 31 | 22 | 13 | undefined_value |
| 0x00436DA0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00436DC0 | proc | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x00436DE0 | proc | emitted_local_manual | 67 | 53 | 18 | pop_without_push |
| 0x00436E90 | proc | emitted_local_manual | 83 | 71 | 14 | pop_without_push |
| 0x00436F60 | proc | emitted_local_manual | 19 | 14 | 5 | op_unsupported |
| 0x00436F90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00436FC0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00436FD0 | proc | emitted_local_manual | 39 | 35 | 4 | direct_call_unsupported |
| 0x00437040 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00437050 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x00437070 | proc | emitted_local_manual | 32 | 30 | 2 | arg_address_taken |
| 0x004370C0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004370D0 | proc | emitted_local_manual | 51 | 35 | 18 | push_cross_block |
| 0x00437140 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00437150 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00437180 | proc | emitted_local_manual | 20 | 17 | 3 | indirect_call |
| 0x004371C0 | proc | emitted_local_manual | 50 | 43 | 7 | direct_call_unsupported |
| 0x00437250 | proc | emitted_local_manual | 54 | 42 | 12 | push_cross_block |
| 0x00437440 | proc | emitted_local_manual | 17 | 11 | 6 | pop_without_push |
| 0x00437480 | proc | emitted_local_manual | 391 | 318 | 73 | direct_call_unsupported |
| 0x00437980 | proc | emitted_local_manual | 583 | 474 | 110 | direct_call_unsupported |
| 0x004380F0 | proc | emitted_local_manual | 12 | 8 | 4 | indirect_call |
| 0x00438120 | proc | emitted_local_manual | 122 | 87 | 36 | direct_call_unsupported |
| 0x004382A0 | proc | emitted_local_manual | 43 | 37 | 9 | pop_without_push |
| 0x00438320 | proc | emitted_local_manual | 278 | 257 | 23 | direct_call_unsupported |
| 0x00438650 | proc | emitted_local_manual | 87 | 76 | 11 | direct_call_unsupported |
| 0x00438720 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00438750 | proc | emitted_local_manual | 47 | 36 | 11 | direct_call_unsupported |
| 0x004387C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004387F0 | proc | emitted_local_manual | 66 | 62 | 4 | direct_call_unsupported |
| 0x004388C0 | proc | emitted_local_manual | 35 | 29 | 6 | direct_call_unsupported |
| 0x00438940 | proc | emitted_local_manual | 272 | 228 | 49 | direct_call_unsupported |
| 0x00438C20 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x00438C30 | proc | emitted_local_manual | 7 | 6 | 2 | indirect_call |
| 0x00438C50 | proc | emitted_local_manual | 33 | 25 | 9 | arg_address_taken |
| 0x00438CC0 | proc | emitted_local_manual | 27 | 23 | 6 | undefined_value |
| 0x00438D00 | proc | emitted_local_manual | 23 | 19 | 4 | direct_call_unsupported |
| 0x00438D40 | proc | emitted_local_manual | 25 | 21 | 4 | direct_call_unsupported |
| 0x00438D90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00438DC0 | proc | emitted_local_manual | 11 | 9 | 2 | arg_address_taken |
| 0x00438DF0 | proc | emitted_local_manual | 24 | 19 | 7 | pop_without_push |
| 0x00438E40 | proc | emitted_local_manual | 24 | 19 | 7 | pop_without_push |
| 0x00438E90 | proc | emitted_local_manual | 24 | 19 | 7 | pop_without_push |
| 0x00438EE0 | proc | emitted_local_manual | 172 | 135 | 40 | fp_or_vector |
| 0x004390B0 | proc | emitted_local_manual | 131 | 111 | 23 | op_unsupported |
| 0x00439200 | proc | emitted_local_manual | 1137 | 961 | 178 | shift_variable |
| 0x0043A470 | proc | emitted_local_manual | 24 | 19 | 7 | pop_without_push |
| 0x0043A4C0 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0043A590 | proc | emitted_local_manual | 13 | 10 | 4 | direct_call_unsupported |
| 0x0043A5C0 | proc | emitted_local_manual | 48 | 40 | 8 | unknown_target |
| 0x0043A630 | proc | emitted_local_manual | 81 | 71 | 10 | direct_call_unsupported |
| 0x0043A710 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0043A740 | proc | emitted_local_manual | 275 | 249 | 26 | direct_call_unsupported |
| 0x0043AA1E | collapsed | emitted_local_manual | 2 | 1 | 1 | direct_call_unsupported |
| 0x0043AA30 | proc | emitted_local_manual | 39 | 37 | 3 | direct_call_unsupported |
| 0x0043AA80 | proc | emitted_local_manual | 82 | 78 | 4 | direct_call_unsupported |
| 0x0043AC00 | proc | manual_function | 49 | 0 | 0 | frame_register_read |
| 0x0043AC80 | proc | emitted_local_manual | 11 | 8 | 4 | direct_call_unsupported |
| 0x0043ACA0 | proc | emitted_local_manual | 46 | 35 | 14 | pop_without_push |
| 0x0043AD20 | proc | emitted_local_manual | 102 | 88 | 16 | indirect_call |
| 0x0043AE30 | proc | emitted_local_manual | 38 | 23 | 15 | indirect_call |
| 0x0043AEB0 | proc | emitted_local_manual | 43 | 35 | 8 | indirect_call |
| 0x0043AF20 | proc | emitted_local_manual | 65 | 50 | 16 | arg_address_taken |
| 0x0043AFE0 | proc | emitted_local_manual | 54 | 48 | 6 | pop_without_push |
| 0x0043B070 | proc | emitted_local_manual | 40 | 36 | 5 | direct_call_unsupported |
| 0x0043B0E0 | proc | emitted_local_manual | 69 | 53 | 19 | shift_variable |
| 0x0043B1A0 | proc | emitted_local_manual | 59 | 50 | 11 | pop_without_push |
| 0x0043B260 | proc | emitted_local_manual | 161 | 137 | 27 | direct_call_unsupported |
| 0x0043B460 | proc | emitted_local_manual | 38 | 30 | 9 | pop_without_push |
| 0x0043B4C0 | proc | emitted_local_manual | 34 | 27 | 8 | undefined_value |
| 0x0043B520 | proc | emitted_local_manual | 46 | 34 | 14 | direct_call_unsupported |
| 0x0043B5A0 | proc | emitted_local_manual | 25 | 22 | 4 | indirect_call |
| 0x0043B5F0 | proc | emitted_local_manual | 193 | 161 | 33 | shift_variable |
| 0x0043B830 | proc | emitted_local_manual | 123 | 105 | 18 | direct_call_unsupported |
| 0x0043B9D0 | proc | emitted_local_manual | 56 | 42 | 14 | push_cross_block |
| 0x0043BEA0 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x0043BEC0 | proc | emitted_local_manual | 39 | 30 | 9 | direct_call_unsupported |
| 0x0043BF20 | proc | emitted_local_manual | 341 | 287 | 54 | direct_call_unsupported |
| 0x0043C380 | proc | emitted_local_manual | 93 | 72 | 23 | direct_call_unsupported |
| 0x0043C470 | proc | emitted_local_manual | 34 | 27 | 8 | direct_call_unsupported |
| 0x0043C4D0 | proc | manual_function | 229 | 0 | 0 | frame_register_read |
| 0x0043C8D0 | proc | emitted_local_manual | 244 | 198 | 48 | direct_call_unsupported |
| 0x0043CBD0 | proc | emitted_local_manual | 559 | 469 | 93 | direct_call_unsupported |
| 0x0043D500 | proc | manual_function | 304 | 0 | 0 | frame_register_read |
| 0x0043D870 | proc | manual_function | 276 | 0 | 0 | frame_register_read |
| 0x0043DBA0 | proc | emitted_local_manual | 131 | 112 | 22 | direct_call_unsupported |
| 0x0043DD20 | proc | manual_function | 175 | 0 | 0 | frame_register_read |
| 0x0043DF20 | proc | manual_function | 283 | 0 | 0 | frame_register_read |
| 0x0043E260 | proc | emitted_local_manual | 247 | 210 | 40 | direct_call_unsupported |
| 0x0043E550 | proc | emitted_local_manual | 72 | 59 | 13 | direct_call_unsupported |
| 0x0043E620 | proc | emitted_local_manual | 34 | 28 | 7 | direct_call_unsupported |
| 0x0043E680 | proc | manual_function | 191 | 0 | 0 | frame_register_read |
| 0x0043E8C0 | proc | emitted_local_manual | 31 | 24 | 10 | pop_without_push |
| 0x0043E920 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0043E950 | proc | manual_function | 51 | 0 | 0 | frame_register_read |
| 0x0043E9F0 | proc | manual_function | 428 | 0 | 0 | frame_modified |
| 0x004404B0 | proc | manual_function | 401 | 0 | 0 | frame_register_read |
| 0x00440A20 | proc | emitted_local_manual | 183 | 151 | 32 | direct_call_unsupported |
| 0x00440C90 | proc | emitted_local_manual | 108 | 80 | 31 | direct_call_unsupported |
| 0x00440DD0 | proc | emitted_local_manual | 159 | 135 | 27 | direct_call_unsupported |
| 0x00440FD0 | proc | manual_function | 54 | 0 | 0 | frame_register_read |
| 0x00441060 | proc | manual_function | 284 | 0 | 0 | frame_register_read |
| 0x00441410 | proc | manual_function | 109 | 0 | 0 | frame_register_read |
| 0x00441E10 | proc | emitted_local_manual | 69 | 60 | 12 | pop_without_push |
| 0x00443B20 | proc | emitted_local_manual | 91 | 72 | 21 | arg_address_taken |
| 0x00444350 | proc | emitted_local_manual | 62 | 42 | 23 | pop_without_push |
| 0x00445D70 | proc | emitted_local_manual | 174 | 137 | 40 | direct_call_unsupported |
| 0x004469A0 | proc | manual_function | 209 | 0 | 0 | frame_register_read |
| 0x00446C20 | proc | emitted_local_manual | 223 | 180 | 46 | push_cross_block |
| 0x00446EC0 | proc | manual_function | 144 | 0 | 0 | frame_register_read |
| 0x004470C0 | proc | manual_function | 161 | 0 | 0 | frame_register_read |
| 0x00447330 | proc | manual_function | 343 | 0 | 0 | frame_register_read |
| 0x00447810 | proc | emitted_local_manual | 58 | 32 | 29 | fp_or_vector |
| 0x0044A3B0 | proc | emitted_local_manual | 195 | 173 | 23 | flag_producer_unsupported |
| 0x0044A630 | proc | emitted_local_manual | 143 | 99 | 45 | fp_or_vector |
| 0x0044A7F0 | proc | emitted_local_manual | 48 | 41 | 7 | direct_call_unsupported |
| 0x0044A890 | proc | emitted_local_manual | 97 | 81 | 16 | direct_call_unsupported |
| 0x0044A9A0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x0044A9C0 | proc | emitted_local_manual | 170 | 164 | 9 | pop_without_push |
| 0x0044AC00 | proc | emitted_local_manual | 121 | 105 | 19 | shift_variable |
| 0x0044AD70 | proc | emitted_local_manual | 167 | 115 | 53 | fp_or_vector |
| 0x0044AF60 | proc | emitted_local_manual | 167 | 115 | 53 | fp_or_vector |
| 0x0044B150 | proc | emitted_local_manual | 105 | 95 | 13 | pop_without_push |
| 0x0044B290 | proc | emitted_local_manual | 145 | 116 | 30 | fp_or_vector |
| 0x0044B430 | proc | emitted_local_manual | 104 | 94 | 13 | pop_without_push |
| 0x0044B570 | proc | emitted_local_manual | 128 | 99 | 30 | fp_or_vector |
| 0x0044B6E0 | proc | emitted_local_manual | 153 | 136 | 20 | shift_variable |
| 0x0044B8B0 | proc | emitted_local_manual | 144 | 94 | 51 | fp_or_vector |
| 0x0044BA60 | proc | emitted_local_manual | 144 | 94 | 51 | fp_or_vector |
| 0x0044BC10 | proc | emitted_local_manual | 123 | 112 | 14 | op_unsupported |
| 0x0044BD80 | proc | emitted_local_manual | 121 | 96 | 28 | fp_or_vector |
| 0x0044BED0 | proc | emitted_local_manual | 119 | 108 | 14 | op_unsupported |
| 0x0044C040 | proc | emitted_local_manual | 98 | 73 | 28 | fp_or_vector |
| 0x0044C150 | proc | emitted_local_manual | 177 | 163 | 15 | shift_variable |
| 0x0044C360 | proc | emitted_local_manual | 151 | 142 | 12 | op_unsupported |
| 0x0044C530 | proc | emitted_local_manual | 146 | 137 | 12 | op_unsupported |
| 0x0044C6F0 | proc | emitted_local_manual | 171 | 159 | 12 | shift_variable |
| 0x0044C900 | proc | emitted_local_manual | 288 | 152 | 139 | fp_or_vector |
| 0x0044CC70 | proc | emitted_local_manual | 287 | 151 | 139 | fp_or_vector |
| 0x0044CFE0 | proc | emitted_local_manual | 144 | 136 | 10 | op_unsupported |
| 0x0044D190 | proc | emitted_local_manual | 155 | 127 | 31 | fp_or_vector |
| 0x0044D340 | proc | emitted_local_manual | 142 | 132 | 13 | op_unsupported |
| 0x0044D4F0 | proc | emitted_local_manual | 132 | 104 | 31 | fp_or_vector |
| 0x0044D650 | proc | emitted_local_manual | 170 | 155 | 16 | shift_variable |
| 0x0044D850 | proc | emitted_local_manual | 158 | 101 | 60 | fp_or_vector |
| 0x0044DA60 | proc | emitted_local_manual | 158 | 101 | 60 | fp_or_vector |
| 0x0044DC70 | proc | emitted_local_manual | 150 | 139 | 14 | op_unsupported |
| 0x0044DE30 | proc | emitted_local_manual | 158 | 129 | 32 | fp_or_vector |
| 0x0044DFF0 | proc | emitted_local_manual | 145 | 134 | 14 | op_unsupported |
| 0x0044E1A0 | proc | emitted_local_manual | 135 | 106 | 32 | fp_or_vector |
| 0x0044E320 | proc | manual_function | 360 | 0 | 0 | frame_register_read |
| 0x0044E8C0 | proc | emitted_local_manual | 171 | 151 | 23 | shift_variable |
| 0x0044EAB0 | proc | emitted_local_manual | 146 | 93 | 54 | fp_or_vector |
| 0x0044EC70 | proc | emitted_local_manual | 146 | 93 | 54 | fp_or_vector |
| 0x0044EE30 | proc | emitted_local_manual | 119 | 108 | 14 | op_unsupported |
| 0x0044EFA0 | proc | emitted_local_manual | 119 | 95 | 27 | fp_or_vector |
| 0x0044F0F0 | proc | emitted_local_manual | 116 | 105 | 14 | op_unsupported |
| 0x0044F250 | proc | emitted_local_manual | 96 | 72 | 27 | fp_or_vector |
| 0x0044F360 | proc | emitted_local_manual | 300 | 260 | 40 | shift_variable |
| 0x0044F6B0 | proc | emitted_local_manual | 375 | 349 | 26 | op_unsupported |
| 0x0044FB10 | proc | emitted_local_manual | 109 | 92 | 17 | op_unsupported |
| 0x0044FC40 | proc | emitted_local_manual | 109 | 94 | 15 | op_unsupported |
| 0x0044FD60 | proc | emitted_local_manual | 116 | 101 | 15 | op_unsupported |
| 0x0044FEA0 | proc | emitted_local_manual | 209 | 199 | 13 | op_unsupported |
| 0x004500E0 | proc | emitted_local_manual | 151 | 102 | 52 | fp_or_vector |
| 0x00450290 | proc | emitted_local_manual | 151 | 102 | 52 | fp_or_vector |
| 0x00450440 | proc | emitted_local_manual | 128 | 94 | 37 | fp_or_vector |
| 0x004505A0 | proc | emitted_local_manual | 125 | 91 | 37 | fp_or_vector |
| 0x00450700 | proc | manual_function | 56 | 0 | 0 | frame_register_read |
| 0x00450790 | proc | emitted_local_manual | 113 | 76 | 40 | fp_or_vector |
| 0x004508D0 | proc | emitted_local_manual | 114 | 77 | 40 | fp_or_vector |
| 0x00450A10 | proc | emitted_local_manual | 115 | 78 | 40 | fp_or_vector |
| 0x00450B50 | proc | emitted_local_manual | 14 | 8 | 6 | direct_call_unsupported |
| 0x00450B70 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00450BA0 | proc | manual_function | 276 | 0 | 0 | frame_register_read |
| 0x00450F20 | proc | manual_function | 299 | 0 | 0 | frame_register_read |
| 0x004512C0 | proc | manual_function | 247 | 0 | 0 | frame_register_read |
| 0x004515C0 | proc | manual_function | 312 | 0 | 0 | frame_register_read |
| 0x004519A0 | proc | manual_function | 299 | 0 | 0 | frame_register_read |
| 0x00451D40 | proc | manual_function | 299 | 0 | 0 | frame_register_read |
| 0x004520E0 | proc | manual_function | 194 | 0 | 0 | frame_register_read |
| 0x00452330 | proc | manual_function | 243 | 0 | 0 | frame_register_read |
| 0x00452600 | proc | manual_function | 270 | 0 | 0 | frame_register_read |
| 0x00452940 | proc | manual_function | 414 | 0 | 0 | frame_register_read |
| 0x00452F10 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00452F30 | proc | emitted_local_manual | 32 | 22 | 11 | pop_without_push |
| 0x00452FA0 | proc | emitted_local_manual | 27 | 21 | 7 | indirect_call |
| 0x00452FE0 | proc | emitted_local_manual | 53 | 46 | 7 | direct_call_unsupported |
| 0x00453070 | proc | emitted_local_manual | 13 | 10 | 4 | direct_call_unsupported |
| 0x00453080 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004530B0 | proc | emitted_local_manual | 42 | 38 | 4 | direct_call_unsupported |
| 0x00453150 | proc | emitted_local_manual | 32 | 25 | 10 | indirect_call |
| 0x004531B0 | proc | manual_function | 69 | 0 | 0 | frame_register_read |
| 0x00453280 | proc | manual_function | 68 | 0 | 0 | frame_register_read |
| 0x00453330 | proc | manual_function | 75 | 0 | 0 | frame_register_read |
| 0x00453410 | proc | manual_function | 68 | 0 | 0 | frame_register_read |
| 0x004534F0 | proc | emitted_local_manual | 11 | 10 | 2 | indirect_jump |
| 0x00453510 | proc | emitted_local_manual | 7 | 6 | 2 | indirect_jump |
| 0x00453530 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x00453540 | proc | emitted_local_manual | 62 | 48 | 14 | indirect_call |
| 0x004535F0 | proc | emitted_local_manual | 145 | 126 | 19 | indirect_call |
| 0x004537A0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x00453800 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00453830 | proc | emitted_local_manual | 18 | 14 | 4 | string_op |
| 0x00453860 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00453870 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00453880 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00453890 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004538B0 | proc | emitted_local_manual | 32 | 23 | 10 | push_cross_block |
| 0x004539A0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004539B0 | proc | emitted_local_manual | 20 | 12 | 8 | arg_address_taken |
| 0x00453A00 | proc | emitted_local_manual | 8 | 6 | 2 | arg_address_taken |
| 0x00453A20 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x00453A50 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00453A60 | proc | emitted_local_manual | 15 | 14 | 1 | indirect_call |
| 0x00453A90 | proc | emitted_local_manual | 7 | 4 | 3 | indirect_call |
| 0x00453AB0 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x00453AD0 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x00453AF0 | proc | emitted_local_manual | 48 | 35 | 16 | pop_without_push |
| 0x00453B60 | proc | emitted_local_manual | 39 | 27 | 15 | pop_without_push |
| 0x00453BB0 | proc | emitted_local_manual | 6 | 3 | 3 | indirect_call |
| 0x00453BC0 | proc | emitted_local_manual | 4 | 4 | 2 | undefined_value |
| 0x00453BD0 | proc | emitted_local_manual | 17 | 15 | 3 | direct_call_unsupported |
| 0x00453C10 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00453C40 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x00453CA0 | proc | emitted_local_manual | 77 | 63 | 20 | pop_without_push |
| 0x00453D50 | proc | emitted_local_manual | 64 | 52 | 15 | pop_without_push |
| 0x00453DE0 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x00453E20 | proc | emitted_local_manual | 43 | 33 | 10 | direct_call_unsupported |
| 0x00453EA0 | proc | emitted_local_manual | 34 | 29 | 5 | direct_call_unsupported |
| 0x00453F20 | proc | emitted_local_manual | 34 | 29 | 5 | direct_call_unsupported |
| 0x00453FA0 | proc | emitted_local_manual | 661 | 547 | 115 | arg_address_taken |
| 0x00454700 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x00454710 | proc | emitted_local_manual | 10 | 7 | 4 | indirect_call |
| 0x00454730 | proc | emitted_local_manual | 22 | 18 | 4 | direct_call_unsupported |
| 0x00454770 | proc | emitted_local_manual | 22 | 18 | 4 | direct_call_unsupported |
| 0x004547B0 | proc | emitted_local_manual | 29 | 25 | 4 | indirect_call |
| 0x00454800 | proc | emitted_local_manual | 22 | 20 | 2 | arg_address_taken |
| 0x00454840 | proc | emitted_local_manual | 58 | 49 | 11 | pop_without_push |
| 0x004548C0 | proc | emitted_local_manual | 23 | 21 | 2 | arg_address_taken |
| 0x00454900 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00454910 | proc | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x00454920 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00454930 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00454960 | proc | emitted_local_manual | 59 | 50 | 11 | pop_without_push |
| 0x00454A20 | proc | manual_function | 152 | 0 | 0 | frame_modified |
| 0x00454C50 | proc | emitted_local_manual | 73 | 59 | 17 | indirect_call |
| 0x00454D30 | proc | emitted_local_manual | 191 | 169 | 25 | direct_call_unsupported |
| 0x00454FA0 | proc | emitted_local_manual | 27 | 26 | 1 | direct_call_unsupported |
| 0x00455000 | proc | emitted_local_manual | 75 | 60 | 18 | pop_without_push |
| 0x004550B0 | proc | emitted_local_manual | 64 | 49 | 15 | arg_address_taken |
| 0x00455170 | proc | emitted_local_manual | 126 | 107 | 19 | direct_call_unsupported |
| 0x00455320 | proc | emitted_local_manual | 47 | 42 | 5 | indirect_call |
| 0x004553A0 | proc | emitted_local_manual | 50 | 40 | 10 | direct_call_unsupported |
| 0x00455420 | proc | emitted_local_manual | 86 | 69 | 21 | undefined_value |
| 0x00455560 | proc | emitted_local_manual | 53 | 40 | 15 | direct_call_unsupported |
| 0x00455620 | proc | emitted_local_manual | 54 | 42 | 14 | direct_call_unsupported |
| 0x004556E0 | proc | emitted_local_manual | 40 | 33 | 11 | undefined_value |
| 0x00455750 | proc | emitted_local_manual | 174 | 121 | 54 | arg_address_taken |
| 0x00455990 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004559C0 | proc | emitted_local_manual | 181 | 141 | 44 | direct_call_unsupported |
| 0x00455C60 | proc | emitted_local_manual | 60 | 43 | 20 | direct_call_unsupported |
| 0x00455D20 | proc | emitted_local_manual | 47 | 41 | 6 | direct_call_unsupported |
| 0x00455DB0 | proc | emitted_local_manual | 28 | 23 | 7 | indirect_call |
| 0x00455E00 | proc | emitted_local_manual | 20 | 14 | 8 | pop_without_push |
| 0x00455E40 | proc | emitted_local_manual | 43 | 34 | 11 | direct_call_unsupported |
| 0x00455ED0 | proc | manual_function | 266 | 0 | 0 | frame_register_read |
| 0x004561E0 | proc | manual_function | 150 | 0 | 0 | frame_register_read |
| 0x004563A0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004563D0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00456400 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x00456430 | proc | emitted_local_manual | 37 | 35 | 6 | undefined_value |
| 0x004564A0 | proc | emitted_local_manual | 38 | 36 | 6 | undefined_value |
| 0x00456510 | proc | emitted_local_manual | 41 | 35 | 8 | pop_without_push |
| 0x00456590 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x004565D0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00456600 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00456630 | proc | manual_function | 70 | 0 | 0 | frame_register_read |
| 0x00456710 | proc | emitted_local_manual | 88 | 73 | 18 | direct_call_unsupported |
| 0x00456820 | proc | manual_function | 304 | 0 | 0 | frame_register_read |
| 0x00456B80 | proc | emitted_local_manual | 88 | 72 | 19 | indirect_call |
| 0x00456C90 | proc | emitted_local_manual | 101 | 87 | 15 | indirect_call |
| 0x00456DF0 | proc | emitted_local_manual | 102 | 86 | 16 | indirect_call |
| 0x00456F40 | proc | emitted_local_manual | 103 | 87 | 16 | indirect_call |
| 0x00457080 | proc | emitted_local_manual | 45 | 37 | 8 | arg_address_taken |
| 0x00457120 | proc | emitted_local_manual | 47 | 39 | 8 | arg_address_taken |
| 0x004571C0 | proc | emitted_local_manual | 45 | 37 | 8 | arg_address_taken |
| 0x00457260 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00457280 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004572A0 | proc | emitted_local_manual | 91 | 80 | 14 | pop_without_push |
| 0x004573A0 | proc | emitted_local_manual | 91 | 80 | 14 | pop_without_push |
| 0x004574A0 | proc | emitted_local_manual | 94 | 83 | 14 | pop_without_push |
| 0x004575B0 | proc | emitted_local_manual | 93 | 82 | 14 | pop_without_push |
| 0x004576C0 | proc | emitted_local_manual | 110 | 98 | 15 | pop_without_push |
| 0x00457800 | proc | emitted_local_manual | 110 | 98 | 15 | pop_without_push |
| 0x00457940 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x00457960 | proc | emitted_local_manual | 68 | 59 | 12 | pop_without_push |
| 0x00457A20 | proc | emitted_local_manual | 79 | 70 | 12 | pop_without_push |
| 0x00457B20 | proc | emitted_auto | 29 | 29 | 0 | - |
| 0x00457B90 | proc | emitted_local_manual | 57 | 45 | 15 | pop_without_push |
| 0x00457C10 | proc | emitted_local_manual | 42 | 34 | 8 | arg_address_taken |
| 0x00457CA0 | proc | emitted_local_manual | 27 | 25 | 3 | pop_without_push |
| 0x00457CE0 | proc | manual_function | 272 | 0 | 0 | frame_modified |
| 0x00458070 | proc | emitted_local_manual | 38 | 36 | 2 | pop_without_push |
| 0x004580F0 | proc | manual_function | 51 | 0 | 0 | frame_register_read |
| 0x00458180 | proc | emitted_local_manual | 37 | 35 | 2 | pop_without_push |
| 0x004581F0 | proc | emitted_local_manual | 421 | 316 | 108 | fp_or_vector |
| 0x004587D0 | proc | emitted_local_manual | 183 | 140 | 44 | indirect_call |
| 0x00458A30 | proc | emitted_local_manual | 57 | 37 | 23 | arg_address_taken |
| 0x00458AD0 | proc | emitted_local_manual | 423 | 312 | 114 | fp_or_vector |
| 0x004590C0 | proc | emitted_local_manual | 192 | 143 | 50 | indirect_call |
| 0x00459330 | proc | emitted_local_manual | 57 | 37 | 23 | arg_address_taken |
| 0x004593D0 | proc | emitted_auto | 20 | 20 | 0 | - |
| 0x00459410 | proc | manual_function | 54 | 0 | 0 | frame_register_read |
| 0x004594A0 | proc | manual_function | 51 | 0 | 0 | frame_register_read |
| 0x00459530 | proc | emitted_local_manual | 43 | 36 | 7 | unknown_target |
| 0x00459590 | proc | emitted_local_manual | 58 | 49 | 10 | direct_call_unsupported |
| 0x00459620 | proc | emitted_local_manual | 41 | 34 | 8 | direct_call_unsupported |
| 0x00459690 | proc | emitted_local_manual | 43 | 36 | 7 | direct_call_unsupported |
| 0x00459700 | proc | emitted_local_manual | 43 | 36 | 7 | direct_call_unsupported |
| 0x00459770 | proc | emitted_local_manual | 74 | 62 | 15 | pop_without_push |
| 0x00459860 | proc | emitted_local_manual | 142 | 127 | 18 | pop_without_push |
| 0x00459A20 | proc | emitted_local_manual | 183 | 148 | 37 | direct_call_unsupported |
| 0x00459C50 | proc | emitted_local_manual | 189 | 148 | 46 | push_cross_block |
| 0x00459EA0 | proc | emitted_local_manual | 45 | 37 | 10 | pop_without_push |
| 0x00459F10 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x00459F40 | proc | emitted_local_manual | 546 | 380 | 169 | fp_or_vector |
| 0x0045A6E0 | proc | emitted_local_manual | 157 | 110 | 50 | indirect_call |
| 0x0045A910 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x0045A940 | proc | manual_function | 345 | 0 | 0 | frame_register_read |
| 0x0045AD30 | proc | manual_function | 393 | 0 | 0 | frame_register_read |
| 0x0045B2B0 | proc | manual_function | 477 | 0 | 0 | frame_register_read |
| 0x0045B980 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0045B9B0 | proc | emitted_local_manual | 79 | 75 | 4 | direct_call_unsupported |
| 0x0045BAB0 | proc | emitted_local_manual | 56 | 53 | 3 | direct_call_unsupported |
| 0x0045BB60 | proc | emitted_local_manual | 39 | 36 | 3 | direct_call_unsupported |
| 0x0045BBF0 | proc | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x0045BC70 | proc | emitted_local_manual | 27 | 24 | 3 | direct_call_unsupported |
| 0x0045BCD0 | proc | emitted_local_manual | 118 | 98 | 21 | direct_call_unsupported |
| 0x0045BE20 | proc | manual_function | 495 | 0 | 0 | frame_register_read |
| 0x0045C520 | proc | manual_function | 85 | 0 | 0 | frame_register_read |
| 0x0045C610 | proc | emitted_local_manual | 62 | 52 | 10 | direct_call_unsupported |
| 0x0045C6E0 | proc | emitted_local_manual | 34 | 29 | 5 | direct_call_unsupported |
| 0x0045C760 | proc | emitted_local_manual | 49 | 41 | 11 | undefined_value |
| 0x0045C7E0 | proc | emitted_local_manual | 27 | 24 | 4 | direct_call_unsupported |
| 0x0045C840 | proc | emitted_local_manual | 27 | 24 | 4 | direct_call_unsupported |
| 0x0045C8A0 | proc | emitted_local_manual | 32 | 26 | 8 | pop_without_push |
| 0x0045C8E0 | proc | emitted_local_manual | 70 | 61 | 12 | pop_without_push |
| 0x0045C9A0 | proc | emitted_local_manual | 54 | 47 | 10 | pop_without_push |
| 0x0045CA30 | proc | emitted_local_manual | 56 | 47 | 10 | direct_call_unsupported |
| 0x0045CAC0 | proc | emitted_local_manual | 41 | 34 | 7 | direct_call_unsupported |
| 0x0045CB20 | proc | emitted_local_manual | 39 | 32 | 8 | direct_call_unsupported |
| 0x0045CB80 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0045CC30 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0045CCE0 | proc | emitted_local_manual | 57 | 49 | 9 | direct_call_unsupported |
| 0x0045CD60 | proc | emitted_local_manual | 149 | 121 | 28 | direct_call_unsupported |
| 0x0045CF00 | proc | emitted_local_manual | 188 | 148 | 40 | direct_call_unsupported |
| 0x0045D120 | proc | emitted_local_manual | 56 | 49 | 8 | direct_call_unsupported |
| 0x0045D1B0 | proc | emitted_local_manual | 65 | 59 | 7 | direct_call_unsupported |
| 0x0045D240 | proc | emitted_local_manual | 50 | 44 | 7 | direct_call_unsupported |
| 0x0045D2C0 | proc | emitted_local_manual | 28 | 25 | 4 | direct_call_unsupported |
| 0x0045D320 | proc | emitted_local_manual | 42 | 39 | 4 | direct_call_unsupported |
| 0x0045D3A0 | proc | emitted_local_manual | 28 | 25 | 4 | direct_call_unsupported |
| 0x0045D400 | proc | manual_function | 67 | 0 | 0 | frame_register_read |
| 0x0045D4E0 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x0045D5B0 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0045D660 | proc | emitted_local_manual | 103 | 83 | 21 | fp_or_vector |
| 0x0045D7D0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0045D800 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0045D830 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x0045D860 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x0045D890 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x0045D8C0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0045D8F0 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x0045D930 | proc | emitted_local_manual | 48 | 42 | 9 | pop_without_push |
| 0x0045D9A0 | proc | emitted_local_manual | 48 | 42 | 9 | pop_without_push |
| 0x0045DA10 | proc | emitted_local_manual | 48 | 42 | 9 | pop_without_push |
| 0x0045DA80 | proc | manual_function | 97 | 0 | 0 | frame_register_read |
| 0x0045DB90 | proc | manual_function | 78 | 0 | 0 | frame_register_read |
| 0x0045DC70 | proc | manual_function | 91 | 0 | 0 | frame_register_read |
| 0x0045DD70 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x0045DDB0 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x0045DDF0 | proc | emitted_local_manual | 53 | 45 | 11 | undefined_value |
| 0x0045DE70 | proc | emitted_local_manual | 39 | 33 | 10 | undefined_value |
| 0x0045DED0 | proc | emitted_local_manual | 49 | 41 | 11 | undefined_value |
| 0x0045DF50 | proc | emitted_local_manual | 513 | 440 | 73 | direct_call_unsupported |
| 0x0045E570 | proc | emitted_local_manual | 84 | 73 | 12 | direct_call_unsupported |
| 0x0045E630 | proc | emitted_local_manual | 59 | 52 | 8 | direct_call_unsupported |
| 0x0045E6C0 | proc | emitted_local_manual | 49 | 44 | 6 | direct_call_unsupported |
| 0x0045E730 | proc | emitted_local_manual | 77 | 66 | 12 | direct_call_unsupported |
| 0x0045E7E0 | proc | emitted_local_manual | 56 | 49 | 8 | direct_call_unsupported |
| 0x0045E870 | proc | emitted_local_manual | 178 | 137 | 41 | arg_address_taken |
| 0x0045EA70 | proc | emitted_local_manual | 23 | 18 | 5 | direct_call_unsupported |
| 0x0045EAC0 | proc | emitted_local_manual | 93 | 68 | 26 | direct_call_unsupported |
| 0x0045EBB0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0045EBE0 | proc | emitted_local_manual | 42 | 34 | 8 | direct_call_unsupported |
| 0x0045EC60 | proc | manual_function | 164 | 0 | 0 | frame_register_read |
| 0x0045EEA0 | proc | emitted_local_manual | 89 | 68 | 21 | direct_call_unsupported |
| 0x0045EFA0 | proc | emitted_local_manual | 71 | 61 | 10 | direct_call_unsupported |
| 0x0045F090 | proc | emitted_local_manual | 104 | 82 | 22 | direct_call_unsupported |
| 0x0045F1B0 | proc | manual_function | 390 | 0 | 0 | frame_modified |
| 0x0045F6C0 | proc | emitted_local_manual | 668 | 565 | 103 | arg_address_taken |
| 0x0045FF00 | proc | manual_function | 1790 | 0 | 0 | frame_register_read |
| 0x00461A10 | proc | manual_function | 435 | 0 | 0 | frame_register_read |
| 0x00462040 | proc | manual_function | 1385 | 0 | 0 | frame_register_read |
| 0x004634B0 | proc | manual_function | 1694 | 0 | 0 | frame_register_read |
| 0x00464FD0 | proc | emitted_local_manual | 249 | 211 | 38 | direct_call_unsupported |
| 0x00465390 | proc | emitted_local_manual | 286 | 237 | 52 | direct_call_unsupported |
| 0x00465840 | proc | emitted_local_manual | 146 | 64 | 87 | fp_or_vector |
| 0x00465A20 | proc | manual_function | 411 | 0 | 0 | frame_register_read |
| 0x00466000 | proc | manual_function | 1459 | 0 | 0 | frame_register_read |
| 0x004675A0 | proc | manual_function | 1767 | 0 | 0 | frame_register_read |
| 0x004691A0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x004691D0 | proc | emitted_local_manual | 50 | 44 | 10 | undefined_value |
| 0x00469260 | proc | manual_function | 1893 | 0 | 0 | frame_register_read |
| 0x0046AF90 | proc | manual_function | 128 | 0 | 0 | frame_register_read |
| 0x0046B100 | proc | manual_function | 942 | 0 | 0 | frame_register_read |
| 0x0046BE30 | proc | manual_function | 964 | 0 | 0 | frame_register_read |
| 0x0046CBF0 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x0046CC40 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x0046CC60 | proc | manual_function | 145 | 0 | 0 | frame_register_read |
| 0x0046CE20 | proc | emitted_local_manual | 44 | 38 | 8 | pop_without_push |
| 0x0046CEA0 | proc | emitted_local_manual | 69 | 52 | 19 | pop_without_push |
| 0x0046CF60 | proc | emitted_local_manual | 43 | 32 | 13 | pop_without_push |
| 0x0046CFD0 | proc | emitted_local_manual | 136 | 120 | 19 | shift_variable |
| 0x0046D180 | proc | emitted_local_manual | 141 | 84 | 60 | fp_or_vector |
| 0x0046D330 | proc | emitted_local_manual | 141 | 84 | 60 | fp_or_vector |
| 0x0046D4E0 | proc | emitted_local_manual | 109 | 99 | 13 | pop_without_push |
| 0x0046D630 | proc | emitted_local_manual | 126 | 92 | 37 | fp_or_vector |
| 0x0046D780 | proc | emitted_local_manual | 107 | 97 | 13 | pop_without_push |
| 0x0046D8D0 | proc | emitted_local_manual | 108 | 75 | 36 | fp_or_vector |
| 0x0046D9F0 | proc | emitted_local_manual | 411 | 368 | 43 | op_unsupported |
| 0x0046DED0 | proc | emitted_local_manual | 275 | 211 | 67 | push_cross_block |
| 0x0046E3E0 | proc | manual_function | 569 | 0 | 0 | frame_register_read |
| 0x0046ECC0 | proc | emitted_local_manual | 63 | 17 | 46 | fp_or_vector |
| 0x0046ED70 | proc | emitted_local_manual | 270 | 203 | 70 | push_cross_block |
| 0x0046F190 | proc | manual_function | 127 | 0 | 0 | frame_register_read |
| 0x0046F2D0 | proc | manual_function | 554 | 0 | 0 | frame_register_read |
| 0x0046FA60 | proc | manual_function | 123 | 0 | 0 | frame_register_read |
| 0x0046FB90 | proc | emitted_local_manual | 1362 | 1003 | 366 | fp_or_vector |
| 0x00471180 | proc | manual_function | 917 | 0 | 0 | frame_register_read |
| 0x00471DF0 | proc | emitted_local_manual | 1382 | 1022 | 365 | fp_or_vector |
| 0x004734F0 | proc | manual_function | 939 | 0 | 0 | frame_register_read |
| 0x004742F0 | proc | manual_function | 141 | 0 | 0 | frame_register_read |
| 0x00474440 | proc | manual_function | 138 | 0 | 0 | frame_register_read |
| 0x004745A0 | proc | emitted_local_manual | 501 | 430 | 75 | shift_variable |
| 0x00474BD0 | proc | emitted_local_manual | 244 | 218 | 29 | op_unsupported |
| 0x00474F60 | proc | emitted_local_manual | 342 | 306 | 39 | op_unsupported |
| 0x00475450 | proc | emitted_local_manual | 251 | 226 | 28 | direct_call_unsupported |
| 0x004757F0 | proc | emitted_local_manual | 347 | 312 | 38 | op_unsupported |
| 0x00475CF0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00475D20 | proc | emitted_local_manual | 73 | 62 | 11 | direct_call_unsupported |
| 0x00475E40 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x00475E80 | proc | emitted_local_manual | 55 | 46 | 9 | unknown_target |
| 0x00475F10 | proc | emitted_local_manual | 90 | 78 | 12 | direct_call_unsupported |
| 0x00476010 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00476040 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x004760D0 | proc | emitted_local_manual | 22 | 16 | 7 | pop_without_push |
| 0x00476100 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x00476160 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00476190 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004761B0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004761D0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x00476210 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476220 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00476230 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476240 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476250 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476260 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00476280 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00476290 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004762A0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004762B0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004762C0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004762D0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004762E0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004762F0 | proc | emitted_local_manual | 31 | 25 | 7 | direct_call_unsupported |
| 0x00476300 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476310 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x00476330 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476340 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476350 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476360 | proc | emitted_local_manual | 3 | 2 | 1 | unknown_target |
| 0x00476380 | proc | emitted_local_manual | 26 | 18 | 8 | pop_without_push |
| 0x004763C0 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004763D0 | proc | emitted_local_manual | 27 | 19 | 8 | pop_without_push |
| 0x00476420 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476430 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476440 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x00476460 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x00476480 | proc | emitted_local_manual | 7 | 5 | 2 | unknown_target |
| 0x004764B0 | proc | emitted_local_manual | 56 | 43 | 15 | direct_call_unsupported |
| 0x004764C0 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x004764E0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004764F0 | proc | emitted_local_manual | 55 | 48 | 10 | undefined_value |
| 0x00476500 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00476530 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00476550 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00476560 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00476580 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476590 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004765A0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004765B0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004765C0 | proc | emitted_local_manual | 5 | 4 | 1 | op_unsupported |
| 0x004765E0 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x00476600 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x00476620 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x00476640 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x00476660 | proc | emitted_local_manual | 12 | 10 | 2 | indirect_call |
| 0x00476690 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004766A0 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004766C0 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004766D0 | proc | emitted_local_manual | 74 | 60 | 16 | pop_without_push |
| 0x004766E0 | proc | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x00476710 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00476720 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x00476730 | proc | emitted_local_manual | 9 | 8 | 1 | op_unsupported |
| 0x00476750 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00476760 | proc | manual_function | 56 | 0 | 0 | frame_register_read |
| 0x00476850 | proc | emitted_local_manual | 54 | 45 | 12 | direct_call_unsupported |
| 0x00476920 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00476950 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00476960 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00476970 | proc | emitted_local_manual | 55 | 47 | 11 | pop_without_push |
| 0x004769F0 | proc | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x00476A10 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x00476A30 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x00476A60 | proc | emitted_local_manual | 23 | 17 | 6 | undefined_value |
| 0x00476AA0 | proc | emitted_auto | 97 | 97 | 0 | - |
| 0x00476E40 | proc | emitted_local_manual | 106 | 95 | 11 | indirect_call |
| 0x00477000 | proc | emitted_local_manual | 22 | 17 | 5 | pop_without_push |
| 0x00477050 | proc | emitted_local_manual | 12 | 9 | 4 | direct_call_unsupported |
| 0x00477080 | proc | emitted_local_manual | 8 | 7 | 1 | op_unsupported |
| 0x004770A0 | proc | emitted_local_manual | 31 | 23 | 13 | undefined_value |
| 0x00477100 | proc | emitted_local_manual | 14 | 12 | 2 | indirect_call |
| 0x00477130 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x00477150 | proc | emitted_local_manual | 39 | 32 | 10 | indirect_call |
| 0x004771D0 | proc | emitted_local_manual | 24 | 22 | 3 | indirect_call |
| 0x00477220 | proc | emitted_local_manual | 36 | 28 | 12 | undefined_value |
| 0x00477280 | proc | emitted_local_manual | 35 | 28 | 10 | undefined_value |
| 0x004772E0 | proc | emitted_local_manual | 106 | 95 | 13 | op_unsupported |
| 0x00477470 | proc | emitted_local_manual | 39 | 34 | 6 | indirect_call |
| 0x004774F0 | proc | emitted_local_manual | 169 | 158 | 12 | op_unsupported |
| 0x004777B0 | proc | emitted_local_manual | 133 | 94 | 41 | fp_or_vector |
| 0x00477980 | proc | emitted_local_manual | 73 | 63 | 12 | op_unsupported |
| 0x00477A60 | proc | emitted_local_manual | 91 | 82 | 11 | op_unsupported |
| 0x00477B70 | proc | emitted_local_manual | 73 | 55 | 19 | pop_without_push |
| 0x00477C30 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x00477C50 | proc | emitted_local_manual | 14 | 13 | 2 | shift_variable |
| 0x00477C80 | proc | emitted_local_manual | 25 | 22 | 3 | op_unsupported |
| 0x00477CE0 | proc | emitted_local_manual | 90 | 70 | 22 | pop_without_push |
| 0x00477DD0 | proc | emitted_local_manual | 116 | 105 | 11 | direct_call_unsupported |
| 0x00477FF0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x00478050 | proc | emitted_local_manual | 30 | 25 | 5 | direct_call_unsupported |
| 0x00478090 | proc | emitted_local_manual | 24 | 20 | 4 | direct_call_unsupported |
| 0x004780D0 | proc | emitted_local_manual | 22 | 18 | 4 | direct_call_unsupported |
| 0x00478100 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00478130 | proc | emitted_local_manual | 59 | 46 | 13 | arg_address_taken |
| 0x00478200 | proc | emitted_local_manual | 50 | 41 | 9 | arg_address_taken |
| 0x00478270 | proc | emitted_local_manual | 79 | 65 | 14 | direct_call_unsupported |
| 0x00478330 | proc | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x00478370 | proc | emitted_local_manual | 43 | 36 | 10 | direct_call_unsupported |
| 0x004783D0 | proc | emitted_local_manual | 69 | 57 | 14 | indirect_call |
| 0x00478490 | proc | emitted_local_manual | 8 | 5 | 4 | fp_or_vector |
| 0x004784B0 | proc | emitted_local_manual | 8 | 5 | 4 | fp_or_vector |
| 0x004784D0 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x00478500 | proc | emitted_local_manual | 10 | 7 | 5 | undefined_value |
| 0x00478520 | proc | emitted_local_manual | 13 | 10 | 4 | fp_or_vector |
| 0x00478540 | proc | emitted_local_manual | 9 | 9 | 1 | undefined_value |
| 0x00478560 | proc | emitted_local_manual | 9 | 9 | 1 | undefined_value |
| 0x00478580 | proc | emitted_local_manual | 14 | 10 | 6 | undefined_value |
| 0x00478590 | proc | emitted_local_manual | 31 | 20 | 15 | fp_or_vector |
| 0x004785E0 | proc | emitted_local_manual | 107 | 86 | 21 | indirect_call |
| 0x00478640 | proc | emitted_local_manual | 89 | 79 | 11 | direct_call_unsupported |
| 0x00478730 | proc | emitted_local_manual | 15 | 9 | 6 | fp_or_vector |
| 0x00478760 | proc | emitted_local_manual | 10 | 6 | 4 | fp_or_vector |
| 0x00478780 | proc | emitted_local_manual | 12 | 10 | 2 | arg_address_taken |
| 0x004787A0 | proc | emitted_local_manual | 125 | 39 | 86 | fp_or_vector |
| 0x00478920 | proc | emitted_local_manual | 39 | 5 | 34 | fp_or_vector |
| 0x00478990 | proc | emitted_local_manual | 104 | 39 | 66 | fp_or_vector |
| 0x00478B00 | proc | emitted_local_manual | 16 | 11 | 8 | undefined_value |
| 0x00478B30 | proc | manual_function | 85 | 0 | 0 | frame_register_read |
| 0x00478C30 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x00478CC0 | proc | manual_function | 82 | 0 | 0 | frame_register_read |
| 0x00478DB0 | proc | emitted_local_manual | 50 | 44 | 7 | direct_call_unsupported |
| 0x00478E30 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x00478E60 | proc | emitted_local_manual | 8 | 6 | 2 | arg_address_taken |
| 0x00478E80 | proc | manual_function | 71 | 0 | 0 | frame_register_read |
| 0x00478F50 | proc | emitted_local_manual | 76 | 44 | 32 | fp_or_vector |
| 0x00479010 | proc | emitted_local_manual | 83 | 72 | 11 | direct_call_unsupported |
| 0x004790E0 | proc | manual_function | 98 | 0 | 0 | frame_register_read |
| 0x00479200 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00479230 | proc | emitted_auto | 22 | 22 | 0 | - |
| 0x00479290 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004792C0 | proc | emitted_local_manual | 58 | 47 | 14 | direct_call_unsupported |
| 0x00479350 | proc | emitted_local_manual | 199 | 71 | 128 | fp_or_vector |
| 0x00479600 | proc | emitted_local_manual | 340 | 276 | 66 | indirect_call |
| 0x00479980 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004799A0 | proc | emitted_local_manual | 34 | 28 | 10 | undefined_value |
| 0x004799F0 | proc | emitted_local_manual | 40 | 31 | 13 | undefined_value |
| 0x00479A50 | proc | emitted_local_manual | 19 | 14 | 7 | direct_call_unsupported |
| 0x00479A80 | proc | manual_function | 305 | 0 | 0 | frame_modified |
| 0x00479E40 | proc | emitted_local_manual | 78 | 66 | 14 | direct_call_unsupported |
| 0x00479F20 | proc | emitted_local_manual | 72 | 33 | 39 | fp_or_vector |
| 0x00479FF0 | proc | emitted_local_manual | 36 | 25 | 14 | direct_call_unsupported |
| 0x0047A050 | proc | emitted_local_manual | 29 | 27 | 2 | direct_call_unsupported |
| 0x0047A0A0 | proc | emitted_local_manual | 23 | 17 | 9 | undefined_value |
| 0x0047A0E0 | proc | emitted_local_manual | 26 | 21 | 6 | pop_without_push |
| 0x0047A140 | proc | emitted_local_manual | 36 | 28 | 8 | pop_without_push |
| 0x0047A190 | proc | emitted_local_manual | 13 | 9 | 4 | direct_call_unsupported |
| 0x0047A1B0 | collapsed | emitted_local_manual | 67 | 52 | 15 | direct_call_unsupported |
| 0x0047A220 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x0047A250 | proc | emitted_local_manual | 343 | 294 | 49 | direct_call_unsupported |
| 0x0047A620 | proc | emitted_local_manual | 57 | 48 | 9 | direct_call_unsupported |
| 0x0047A6C0 | proc | emitted_local_manual | 17 | 16 | 1 | indirect_call |
| 0x0047A6F0 | proc | emitted_auto | 18 | 18 | 0 | - |
| 0x0047A730 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x0047A760 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x0047A790 | proc | emitted_local_manual | 26 | 23 | 5 | undefined_value |
| 0x0047A7D0 | proc | emitted_local_manual | 25 | 24 | 1 | flag_cross_block |
| 0x0047A810 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047A820 | proc | emitted_local_manual | 97 | 79 | 18 | indirect_call |
| 0x0047A900 | proc | emitted_local_manual | 112 | 92 | 20 | indirect_call |
| 0x0047AA20 | proc | emitted_local_manual | 56 | 50 | 6 | direct_call_unsupported |
| 0x0047AAA0 | proc | emitted_local_manual | 26 | 25 | 2 | direct_call_unsupported |
| 0x0047AAF0 | proc | manual_function | 69 | 0 | 0 | frame_register_read |
| 0x0047ABC0 | proc | emitted_local_manual | 142 | 121 | 21 | indirect_call |
| 0x0047AD40 | proc | emitted_local_manual | 140 | 107 | 33 | direct_call_unsupported |
| 0x0047AEA0 | proc | emitted_local_manual | 127 | 105 | 22 | unknown_target |
| 0x0047AFD0 | proc | emitted_local_manual | 90 | 77 | 13 | indirect_call |
| 0x0047B0B0 | proc | emitted_local_manual | 29 | 23 | 7 | undefined_value |
| 0x0047B100 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0047B130 | proc | emitted_local_manual | 86 | 69 | 17 | indirect_call |
| 0x0047B200 | proc | emitted_local_manual | 149 | 125 | 24 | direct_call_unsupported |
| 0x0047B3A0 | proc | emitted_local_manual | 62 | 57 | 6 | direct_call_unsupported |
| 0x0047B440 | proc | emitted_local_manual | 8 | 6 | 2 | arg_address_taken |
| 0x0047B460 | proc | emitted_local_manual | 17 | 12 | 5 | indirect_call |
| 0x0047B4B0 | proc | emitted_local_manual | 40 | 29 | 12 | undefined_value |
| 0x0047B500 | proc | emitted_local_manual | 41 | 33 | 8 | unknown_target |
| 0x0047B560 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x0047B570 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x0047B590 | proc | emitted_local_manual | 35 | 28 | 10 | direct_call_unsupported |
| 0x0047B600 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0047B610 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B640 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x0047B660 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B680 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B6A0 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B6D0 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B700 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B720 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B740 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B760 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B780 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B7A0 | proc | emitted_local_manual | 18 | 17 | 1 | indirect_call |
| 0x0047B7D0 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B800 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B820 | proc | emitted_local_manual | 18 | 17 | 1 | indirect_call |
| 0x0047B850 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B880 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B8B0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B8D0 | proc | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x0047B8F0 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x0047B910 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B930 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047B960 | proc | emitted_local_manual | 15 | 12 | 3 | fp_or_vector |
| 0x0047B990 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B9B0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047B9D0 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047BA00 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0047BA20 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x0047BA40 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x0047BA60 | proc | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x0047BA80 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x0047BAB0 | proc | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x0047BAD0 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x0047BAE0 | proc | emitted_local_manual | 83 | 68 | 15 | unknown_target |
| 0x0047BB80 | proc | emitted_local_manual | 38 | 30 | 8 | unknown_target |
| 0x0047BBD0 | proc | emitted_local_manual | 30 | 23 | 7 | direct_call_unsupported |
| 0x0047BC20 | proc | emitted_local_manual | 49 | 40 | 9 | unknown_target |
| 0x0047BC80 | proc | emitted_local_manual | 55 | 44 | 11 | unknown_target |
| 0x0047BD00 | proc | emitted_local_manual | 15 | 11 | 5 | direct_call_unsupported |
| 0x0047BD20 | proc | emitted_local_manual | 30 | 23 | 7 | direct_call_unsupported |
| 0x0047BD70 | proc | emitted_local_manual | 185 | 150 | 35 | unknown_target |
| 0x0047BF30 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0047BF40 | proc | emitted_local_manual | 179 | 144 | 38 | unknown_target |
| 0x0047C0B0 | proc | emitted_local_manual | 46 | 38 | 8 | direct_call_unsupported |
| 0x0047C140 | proc | emitted_auto | 17 | 17 | 0 | - |
| 0x0047C180 | proc | emitted_local_manual | 102 | 83 | 22 | pop_without_push |
| 0x0047C270 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x0047C290 | proc | emitted_local_manual | 23 | 21 | 2 | indirect_call |
| 0x0047C2D0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C2E0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C2F0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C300 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C310 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C320 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C330 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C340 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C350 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C360 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0047C370 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C380 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x0047C3A0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C3B0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C3C0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C3D0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C3E0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x0047C3F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0047C420 | proc | emitted_local_manual | 39 | 34 | 5 | direct_call_unsupported |
| 0x0047C4C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0047C4F0 | proc | manual_function | 111 | 0 | 0 | frame_register_read |
| 0x0047C630 | proc | emitted_local_manual | 161 | 113 | 48 | arg_address_taken |
| 0x0047C790 | proc | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x0047C7D0 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x0047C820 | proc | emitted_local_manual | 10 | 7 | 5 | undefined_value |
| 0x0047C840 | proc | emitted_local_manual | 84 | 68 | 16 | unknown_target |
| 0x0047C910 | proc | emitted_local_manual | 111 | 92 | 19 | indirect_call |
| 0x0047CA30 | proc | emitted_local_manual | 183 | 140 | 43 | arg_address_taken |
| 0x0047CBF0 | proc | emitted_local_manual | 6 | 5 | 1 | op_unsupported |
| 0x0047CC10 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x0047CC30 | proc | emitted_auto | 19 | 19 | 0 | - |
| 0x0047CC70 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047CC80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047CC90 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047CCA0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047CCB0 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x0047CCD0 | proc | emitted_local_manual | 27 | 21 | 6 | arg_address_taken |
| 0x0047CD20 | proc | manual_function | 70 | 0 | 0 | frame_register_read |
| 0x0047CE00 | proc | manual_function | 127 | 0 | 0 | frame_register_read |
| 0x0047CF60 | proc | emitted_local_manual | 9 | 8 | 1 | indirect_call |
| 0x0047CF80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047CF90 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x0047CFC0 | proc | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x0047D080 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0047D0B0 | proc | emitted_local_manual | 50 | 45 | 6 | indirect_call |
| 0x0047D130 | proc | emitted_local_manual | 25 | 23 | 2 | direct_call_unsupported |
| 0x0047D180 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x0047D1A0 | proc | emitted_local_manual | 20 | 19 | 1 | indirect_call |
| 0x0047D1D0 | proc | emitted_local_manual | 12 | 9 | 4 | direct_call_unsupported |
| 0x0047D200 | proc | emitted_local_manual | 14 | 13 | 2 | direct_call_unsupported |
| 0x0047D230 | proc | emitted_local_manual | 32 | 25 | 12 | undefined_value |
| 0x0047D280 | proc | emitted_local_manual | 78 | 67 | 13 | pop_without_push |
| 0x0047D330 | proc | emitted_local_manual | 50 | 40 | 13 | op_unsupported |
| 0x0047D3B0 | proc | emitted_local_manual | 79 | 67 | 12 | indirect_call |
| 0x0047D4A0 | proc | emitted_local_manual | 53 | 45 | 8 | indirect_call |
| 0x0047D550 | proc | emitted_local_manual | 52 | 44 | 8 | indirect_call |
| 0x0047D5F0 | proc | emitted_local_manual | 82 | 55 | 27 | fp_or_vector |
| 0x0047D6B0 | proc | emitted_local_manual | 92 | 70 | 22 | indirect_call |
| 0x0047D780 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047D790 | proc | emitted_local_manual | 40 | 33 | 7 | direct_call_unsupported |
| 0x0047D7F0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047D800 | proc | emitted_local_manual | 61 | 47 | 14 | arg_address_taken |
| 0x0047D8B0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047D8C0 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047D920 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047D9D0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047D9E0 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DA40 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047DAF0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047DB00 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DB60 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047DC10 | proc | emitted_local_manual | 2 | 0 | 2 | undefined_value |
| 0x0047DC20 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047DC30 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DC90 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047DD40 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047DD50 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DDB0 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047DE60 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047DE70 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DED0 | proc | emitted_local_manual | 52 | 44 | 8 | arg_address_taken |
| 0x0047DF80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047DF90 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x0047DFF0 | proc | emitted_local_manual | 50 | 42 | 8 | arg_address_taken |
| 0x0047E0A0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047E0B0 | proc | emitted_local_manual | 9 | 8 | 1 | indirect_call |
| 0x0047E0D0 | proc | emitted_local_manual | 225 | 170 | 55 | arg_address_taken |
| 0x0047E340 | proc | emitted_local_manual | 59 | 45 | 16 | undefined_value |
| 0x0047E3A0 | proc | emitted_local_manual | 32 | 26 | 6 | unknown_target |
| 0x0047E3F0 | proc | emitted_local_manual | 39 | 32 | 7 | direct_call_unsupported |
| 0x0047E440 | proc | emitted_local_manual | 57 | 48 | 9 | direct_call_unsupported |
| 0x0047E500 | proc | manual_function | 61 | 0 | 0 | frame_register_read |
| 0x0047E5B0 | proc | emitted_local_manual | 73 | 62 | 11 | unknown_target |
| 0x0047E640 | proc | emitted_local_manual | 4 | 3 | 1 | unknown_target |
| 0x0047E660 | proc | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0047E690 | proc | emitted_local_manual | 39 | 33 | 10 | undefined_value |
| 0x0047E6F0 | proc | emitted_local_manual | 73 | 57 | 18 | pop_without_push |
| 0x0047E7A0 | proc | emitted_local_manual | 24 | 23 | 1 | direct_call_unsupported |
| 0x0047E7E0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0047E7F0 | proc | emitted_local_manual | 76 | 63 | 13 | unknown_target |
| 0x0047E890 | proc | emitted_local_manual | 299 | 216 | 84 | arg_address_taken |
| 0x0047EBC0 | proc | emitted_local_manual | 42 | 30 | 12 | arg_address_taken |
| 0x0047EC20 | proc | emitted_local_manual | 39 | 29 | 13 | direct_call_unsupported |
| 0x0047ECA0 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x0047ECB0 | proc | manual_function | 163 | 0 | 0 | frame_register_read |
| 0x0047EEA0 | proc | manual_function | 195 | 0 | 0 | frame_register_read |
| 0x0047F090 | proc | emitted_local_manual | 360 | 273 | 88 | arg_address_taken |
| 0x0047F460 | proc | emitted_local_manual | 18 | 13 | 6 | direct_call_unsupported |
| 0x0047F490 | proc | emitted_local_manual | 68 | 59 | 9 | indirect_call |
| 0x0047F570 | proc | emitted_local_manual | 69 | 55 | 14 | direct_call_unsupported |
| 0x0047F630 | proc | emitted_local_manual | 13 | 9 | 5 | direct_call_unsupported |
| 0x0047F650 | proc | emitted_local_manual | 66 | 54 | 12 | direct_call_unsupported |
| 0x0047F730 | proc | emitted_local_manual | 54 | 45 | 9 | direct_call_unsupported |
| 0x0047F800 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0047F810 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0047F820 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0047F830 | proc | emitted_local_manual | 8 | 7 | 1 | unknown_target |
| 0x0047F840 | proc | emitted_local_manual | 31 | 23 | 12 | undefined_value |
| 0x0047F890 | proc | emitted_local_manual | 33 | 26 | 11 | undefined_value |
| 0x0047F8E0 | proc | emitted_local_manual | 32 | 24 | 8 | unknown_target |
| 0x0047F930 | proc | manual_function | 16 | 0 | 0 | frame_modified |
| 0x0047F940 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047F950 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x0047F980 | proc | emitted_local_manual | 30 | 24 | 6 | unknown_target |
| 0x0047F9D0 | proc | emitted_local_manual | 30 | 23 | 7 | direct_call_unsupported |
| 0x0047FA20 | proc | emitted_local_manual | 39 | 35 | 4 | direct_call_unsupported |
| 0x0047FA80 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x0047FA90 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x0047FAA0 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0047FAC0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047FAD0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047FAE0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x0047FAF0 | proc | emitted_local_manual | 30 | 23 | 7 | direct_call_unsupported |
| 0x0047FB40 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x0047FB70 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x0047FBA0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0047FBB0 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x0047FBE0 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x0047FBF0 | proc | emitted_local_manual | 28 | 24 | 5 | pop_without_push |
| 0x0047FC30 | proc | emitted_local_manual | 71 | 54 | 17 | arg_address_taken |
| 0x0047FCF0 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x0047FD50 | proc | emitted_local_manual | 89 | 67 | 22 | arg_address_taken |
| 0x0047FE40 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x0047FEA0 | proc | emitted_local_manual | 70 | 53 | 17 | arg_address_taken |
| 0x0047FF80 | proc | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x0047FFD0 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x00480030 | proc | emitted_local_manual | 4 | 2 | 2 | atomic_op |
| 0x00480040 | proc | emitted_local_manual | 11 | 8 | 3 | atomic_op |
| 0x00480060 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x00480090 | proc | emitted_local_manual | 19 | 15 | 5 | arg_address_taken |
| 0x004800D0 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x00480130 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x00480160 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00480180 | proc | emitted_local_manual | 4 | 3 | 1 | op_unsupported |
| 0x00480190 | collapsed | emitted_local_manual | 8 | 8 | 1 | undefined_value |
| 0x004801B0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004801D0 | proc | emitted_local_manual | 39 | 30 | 9 | pop_without_push |
| 0x00480290 | proc | emitted_local_manual | 30 | 26 | 4 | direct_call_unsupported |
| 0x004802F0 | proc | emitted_local_manual | 41 | 32 | 9 | direct_call_unsupported |
| 0x00480350 | proc | emitted_local_manual | 39 | 32 | 7 | direct_call_unsupported |
| 0x004803B0 | proc | emitted_local_manual | 45 | 32 | 14 | push_cross_block |
| 0x00480450 | proc | emitted_local_manual | 47 | 43 | 4 | arg_address_taken |
| 0x004804E0 | proc | emitted_local_manual | 19 | 15 | 5 | pop_without_push |
| 0x00480520 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x00480540 | proc | emitted_local_manual | 50 | 45 | 5 | indirect_call |
| 0x004805C0 | proc | emitted_local_manual | 14 | 10 | 4 | indirect_call |
| 0x004805E0 | proc | emitted_local_manual | 107 | 81 | 26 | indirect_call |
| 0x004806F0 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x00480710 | proc | emitted_local_manual | 42 | 34 | 10 | pop_without_push |
| 0x00480770 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x00480790 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x004807B0 | proc | emitted_local_manual | 69 | 57 | 12 | indirect_call |
| 0x00480850 | proc | emitted_local_manual | 105 | 86 | 21 | indirect_call |
| 0x00480960 | proc | emitted_local_manual | 80 | 56 | 24 | fp_or_vector |
| 0x00480A30 | proc | emitted_local_manual | 178 | 148 | 32 | indirect_call |
| 0x00480C30 | proc | emitted_local_manual | 36 | 29 | 7 | unknown_target |
| 0x00480C80 | proc | emitted_local_manual | 42 | 34 | 8 | unknown_target |
| 0x00480CF0 | proc | emitted_local_manual | 78 | 54 | 27 | undefined_value |
| 0x00480DB0 | proc | emitted_local_manual | 15 | 11 | 4 | pop_without_push |
| 0x00480DE0 | proc | emitted_local_manual | 90 | 69 | 21 | direct_call_unsupported |
| 0x00480EC0 | proc | emitted_local_manual | 81 | 58 | 25 | arg_address_taken |
| 0x00480F90 | proc | emitted_local_manual | 99 | 78 | 21 | indirect_call |
| 0x00481080 | proc | emitted_local_manual | 3 | 2 | 1 | direct_call_unsupported |
| 0x00481090 | proc | emitted_local_manual | 2 | 1 | 1 | direct_call_unsupported |
| 0x004810A0 | proc | emitted_local_manual | 63 | 46 | 17 | arg_address_taken |
| 0x00481140 | proc | emitted_local_manual | 16 | 12 | 5 | arg_address_taken |
| 0x00481180 | proc | emitted_local_manual | 29 | 26 | 3 | direct_call_unsupported |
| 0x004811E0 | proc | emitted_local_manual | 25 | 20 | 5 | direct_call_unsupported |
| 0x00481230 | proc | emitted_local_manual | 84 | 68 | 17 | unknown_target |
| 0x004812D0 | proc | emitted_local_manual | 136 | 117 | 19 | indirect_call |
| 0x00481460 | proc | emitted_local_manual | 37 | 31 | 6 | op_unsupported |
| 0x004814C0 | proc | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x004814E0 | proc | emitted_local_manual | 35 | 22 | 13 | fp_or_vector |
| 0x00481550 | proc | emitted_local_manual | 33 | 20 | 13 | fp_or_vector |
| 0x004815C0 | proc | emitted_local_manual | 169 | 135 | 34 | arg_address_taken |
| 0x00481780 | proc | emitted_local_manual | 158 | 120 | 38 | arg_address_taken |
| 0x00481920 | proc | emitted_local_manual | 60 | 50 | 10 | direct_call_unsupported |
| 0x004819D0 | proc | emitted_local_manual | 89 | 74 | 15 | indirect_call |
| 0x00481AC0 | proc | emitted_local_manual | 13 | 12 | 1 | flag_producer_unsupported |
| 0x00481AE0 | proc | emitted_local_manual | 88 | 66 | 23 | undefined_value |
| 0x00481BC0 | proc | emitted_local_manual | 10 | 7 | 4 | indirect_jump |
| 0x00481C40 | proc | emitted_local_manual | 20 | 17 | 4 | indirect_call |
| 0x00481C70 | proc | emitted_local_manual | 21 | 17 | 6 | pop_without_push |
| 0x00481CA0 | proc | emitted_local_manual | 33 | 27 | 8 | pop_without_push |
| 0x00481CF0 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x00481D10 | proc | emitted_local_manual | 28 | 25 | 4 | indirect_jump |
| 0x00481DF0 | proc | emitted_local_manual | 40 | 32 | 8 | direct_call_unsupported |
| 0x00481E50 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x00481E80 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x00481EA0 | proc | emitted_local_manual | 18 | 16 | 3 | pop_without_push |
| 0x00481ED0 | proc | emitted_local_manual | 71 | 57 | 18 | direct_call_unsupported |
| 0x00481F90 | proc | emitted_local_manual | 67 | 51 | 16 | direct_call_unsupported |
| 0x00482040 | proc | emitted_local_manual | 50 | 41 | 9 | unknown_target |
| 0x004820B0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004820E0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004820F0 | proc | emitted_local_manual | 40 | 33 | 7 | direct_call_unsupported |
| 0x00482150 | proc | emitted_local_manual | 61 | 47 | 14 | arg_address_taken |
| 0x00482200 | proc | emitted_local_manual | 44 | 32 | 12 | arg_address_taken |
| 0x00482270 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00482280 | proc | emitted_local_manual | 38 | 32 | 8 | indirect_call |
| 0x004822E0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004822F0 | proc | emitted_local_manual | 27 | 18 | 9 | pop_without_push |
| 0x00482330 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x00482350 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x004823B0 | proc | emitted_local_manual | 362 | 288 | 74 | direct_call_unsupported |
| 0x004827D0 | proc | emitted_local_manual | 34 | 22 | 13 | direct_call_unsupported |
| 0x00482830 | proc | emitted_local_manual | 71 | 60 | 11 | direct_call_unsupported |
| 0x004828E0 | proc | emitted_local_manual | 30 | 28 | 2 | atomic_op |
| 0x004829C0 | proc | emitted_local_manual | 61 | 54 | 7 | direct_call_unsupported |
| 0x00482A70 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x00482A90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00482AC0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00482AF0 | proc | emitted_local_manual | 58 | 46 | 12 | unknown_target |
| 0x00482B70 | proc | emitted_local_manual | 70 | 58 | 12 | unknown_target |
| 0x00482C10 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x00482C20 | proc | emitted_local_manual | 82 | 62 | 20 | arg_address_taken |
| 0x00482CF0 | proc | emitted_local_manual | 45 | 34 | 11 | arg_address_taken |
| 0x00482D70 | proc | emitted_local_manual | 8 | 4 | 4 | atomic_op |
| 0x00482D90 | collapsed | emitted_local_manual | 8 | 7 | 1 | op_unsupported |
| 0x00482DA0 | proc | emitted_local_manual | 53 | 42 | 11 | direct_call_unsupported |
| 0x00482E30 | proc | emitted_local_manual | 84 | 69 | 15 | direct_call_unsupported |
| 0x00482F10 | proc | emitted_local_manual | 79 | 65 | 14 | unknown_target |
| 0x00482FC0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x00482FE0 | proc | emitted_local_manual | 23 | 19 | 4 | indirect_call |
| 0x00483020 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x00483040 | proc | emitted_local_manual | 48 | 38 | 10 | direct_call_unsupported |
| 0x004830C0 | proc | emitted_local_manual | 30 | 26 | 4 | direct_call_unsupported |
| 0x00483120 | proc | emitted_local_manual | 66 | 52 | 14 | unknown_target |
| 0x004831C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004831F0 | proc | emitted_local_manual | 68 | 56 | 12 | unknown_target |
| 0x00483290 | proc | emitted_local_manual | 50 | 35 | 16 | arg_address_taken |
| 0x00483320 | proc | emitted_local_manual | 89 | 64 | 25 | arg_address_taken |
| 0x00483410 | proc | emitted_local_manual | 74 | 57 | 18 | arg_address_taken |
| 0x00483500 | proc | emitted_local_manual | 78 | 52 | 26 | arg_address_taken |
| 0x004835E0 | proc | emitted_local_manual | 4 | 3 | 1 | atomic_op |
| 0x00483600 | proc | emitted_local_manual | 51 | 38 | 14 | arg_address_taken |
| 0x00483680 | proc | emitted_local_manual | 7 | 6 | 2 | indirect_call |
| 0x004836A0 | proc | emitted_local_manual | 13 | 12 | 1 | indirect_call |
| 0x004836C0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004836D0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004836E0 | proc | emitted_local_manual | 76 | 53 | 23 | arg_address_taken |
| 0x004837B0 | proc | emitted_local_manual | 60 | 47 | 13 | arg_address_taken |
| 0x00483870 | proc | emitted_local_manual | 81 | 62 | 19 | indirect_call |
| 0x00483940 | proc | manual_function | 105 | 0 | 0 | frame_register_read |
| 0x00483A60 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x00483A80 | proc | emitted_local_manual | 220 | 172 | 48 | arg_address_taken |
| 0x00483CD0 | proc | emitted_local_manual | 57 | 44 | 13 | unknown_target |
| 0x00483D50 | proc | emitted_local_manual | 43 | 37 | 6 | direct_call_unsupported |
| 0x00483DF0 | proc | emitted_local_manual | 84 | 70 | 14 | unknown_target |
| 0x00483EC0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00483ED0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00483EE0 | proc | emitted_local_manual | 108 | 80 | 30 | arg_address_taken |
| 0x00484010 | proc | emitted_local_manual | 93 | 76 | 19 | arg_address_taken |
| 0x00484140 | proc | emitted_local_manual | 93 | 73 | 20 | direct_call_unsupported |
| 0x00484220 | proc | emitted_local_manual | 94 | 77 | 17 | arg_address_taken |
| 0x00484300 | proc | emitted_local_manual | 121 | 99 | 22 | arg_address_taken |
| 0x00484440 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00484450 | proc | emitted_local_manual | 51 | 43 | 8 | direct_call_unsupported |
| 0x004844D0 | proc | emitted_local_manual | 47 | 42 | 5 | direct_call_unsupported |
| 0x00484560 | proc | emitted_local_manual | 47 | 38 | 10 | direct_call_unsupported |
| 0x004845F0 | proc | emitted_local_manual | 56 | 47 | 9 | unknown_target |
| 0x00484670 | proc | emitted_local_manual | 101 | 78 | 24 | undefined_value |
| 0x00484740 | proc | emitted_local_manual | 4 | 3 | 1 | unknown_target |
| 0x00484750 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00484760 | proc | manual_function | 418 | 0 | 0 | frame_modified |
| 0x00484CD0 | proc | emitted_local_manual | 139 | 109 | 30 | unknown_target |
| 0x00484E30 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00484E60 | proc | emitted_local_manual | 109 | 83 | 26 | arg_address_taken |
| 0x00484F60 | proc | emitted_local_manual | 48 | 39 | 9 | direct_call_unsupported |
| 0x00484FE0 | proc | emitted_local_manual | 81 | 68 | 13 | indirect_call |
| 0x004850B0 | proc | emitted_local_manual | 6 | 5 | 1 | indirect_jump |
| 0x004850C0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004850D0 | proc | emitted_local_manual | 38 | 34 | 6 | indirect_call |
| 0x00485120 | proc | emitted_local_manual | 34 | 31 | 5 | indirect_call |
| 0x00485170 | proc | emitted_local_manual | 7 | 6 | 2 | indirect_call |
| 0x00485190 | proc | emitted_local_manual | 25 | 23 | 3 | indirect_call |
| 0x004851D0 | proc | emitted_local_manual | 77 | 59 | 21 | indirect_call |
| 0x00485290 | proc | emitted_auto | 24 | 24 | 0 | - |
| 0x004852E0 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x00485310 | proc | emitted_local_manual | 18 | 14 | 4 | arg_address_taken |
| 0x00485350 | proc | emitted_local_manual | 22 | 21 | 1 | direct_call_unsupported |
| 0x004853A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004853D0 | proc | emitted_local_manual | 220 | 174 | 54 | unknown_target |
| 0x004855B0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x004855D0 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004855F0 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x00485610 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00485620 | proc | emitted_local_manual | 215 | 170 | 45 | unknown_target |
| 0x00485850 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00485880 | proc | emitted_local_manual | 259 | 211 | 48 | direct_call_unsupported |
| 0x00485BA0 | proc | manual_function | 129 | 0 | 0 | frame_register_read |
| 0x00485D40 | proc | emitted_local_manual | 30 | 27 | 3 | direct_call_unsupported |
| 0x00485DB0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_call |
| 0x00485DD0 | proc | emitted_local_manual | 10 | 7 | 3 | indirect_call |
| 0x00485DF0 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x00485E20 | proc | emitted_local_manual | 30 | 26 | 4 | direct_call_unsupported |
| 0x00485E90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00485EC0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00485ED0 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x00485F00 | proc | emitted_local_manual | 40 | 36 | 4 | direct_call_unsupported |
| 0x00485F90 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00485FA0 | proc | emitted_local_manual | 49 | 46 | 3 | direct_call_unsupported |
| 0x00486080 | proc | emitted_local_manual | 48 | 39 | 11 | indirect_call |
| 0x00486110 | proc | emitted_local_manual | 30 | 24 | 6 | indirect_call |
| 0x00486180 | proc | emitted_local_manual | 27 | 21 | 7 | indirect_call |
| 0x004861D0 | proc | emitted_local_manual | 31 | 25 | 7 | indirect_call |
| 0x00486230 | proc | emitted_local_manual | 37 | 33 | 4 | indirect_call |
| 0x004862A0 | proc | emitted_local_manual | 25 | 20 | 6 | indirect_call |
| 0x004862F0 | proc | emitted_local_manual | 25 | 20 | 6 | indirect_call |
| 0x00486330 | proc | emitted_local_manual | 49 | 39 | 10 | indirect_call |
| 0x004863C0 | proc | emitted_local_manual | 31 | 18 | 16 | fp_or_vector |
| 0x00486420 | proc | emitted_local_manual | 53 | 44 | 9 | unknown_target |
| 0x004864A0 | proc | emitted_local_manual | 27 | 21 | 6 | pop_without_push |
| 0x004864E0 | proc | emitted_local_manual | 56 | 45 | 11 | indirect_call |
| 0x00486570 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x00486590 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004865A0 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004865B0 | proc | emitted_local_manual | 41 | 36 | 5 | indirect_call |
| 0x00486630 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x00486690 | proc | emitted_local_manual | 30 | 25 | 5 | direct_call_unsupported |
| 0x004866F0 | proc | emitted_local_manual | 84 | 63 | 21 | push_cross_block |
| 0x004867D0 | proc | emitted_local_manual | 137 | 122 | 16 | pop_without_push |
| 0x00486970 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x00486990 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004869C0 | proc | emitted_local_manual | 98 | 75 | 23 | direct_call_unsupported |
| 0x00486AD0 | proc | emitted_local_manual | 122 | 92 | 30 | direct_call_unsupported |
| 0x00486C20 | proc | emitted_local_manual | 303 | 241 | 62 | direct_call_unsupported |
| 0x00486F70 | proc | emitted_local_manual | 55 | 39 | 16 | direct_call_unsupported |
| 0x00487010 | proc | emitted_local_manual | 40 | 32 | 8 | indirect_call |
| 0x00487080 | proc | emitted_local_manual | 66 | 52 | 15 | indirect_call |
| 0x00487130 | proc | emitted_local_manual | 37 | 30 | 8 | indirect_call |
| 0x004871A0 | proc | emitted_local_manual | 43 | 39 | 4 | indirect_call |
| 0x00487220 | proc | emitted_local_manual | 25 | 20 | 6 | indirect_call |
| 0x00487270 | proc | emitted_local_manual | 38 | 32 | 7 | indirect_call |
| 0x004872D0 | proc | emitted_local_manual | 81 | 67 | 14 | indirect_call |
| 0x004873C0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004873D0 | proc | emitted_local_manual | 38 | 29 | 9 | direct_call_unsupported |
| 0x00487430 | proc | emitted_local_manual | 89 | 67 | 22 | push_cross_block |
| 0x00487530 | proc | emitted_local_manual | 297 | 238 | 59 | direct_call_unsupported |
| 0x00487880 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004878B0 | proc | emitted_local_manual | 50 | 42 | 9 | direct_call_unsupported |
| 0x00487930 | proc | emitted_local_manual | 35 | 28 | 7 | push_cross_block |
| 0x004879B0 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x004879E0 | proc | emitted_local_manual | 55 | 43 | 13 | fp_or_vector |
| 0x00487A80 | proc | emitted_local_manual | 24 | 22 | 2 | direct_call_unsupported |
| 0x00487AD0 | proc | emitted_local_manual | 89 | 73 | 18 | unknown_target |
| 0x00487BC0 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x00487BE0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487BF0 | label | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00487C00 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C10 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C20 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C30 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C40 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C50 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x00487C60 | proc | emitted_local_manual | 334 | 293 | 42 | indirect_call |
| 0x00488070 | proc | emitted_local_manual | 278 | 172 | 112 | fp_or_vector |
| 0x004883A0 | proc | emitted_local_manual | 40 | 38 | 2 | indirect_call |
| 0x00488420 | proc | emitted_local_manual | 39 | 30 | 10 | direct_call_unsupported |
| 0x00488550 | proc | emitted_local_manual | 20 | 19 | 1 | direct_call_unsupported |
| 0x004885A0 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004885C0 | proc | emitted_local_manual | 116 | 98 | 20 | indirect_call |
| 0x00488730 | proc | emitted_local_manual | 137 | 122 | 16 | pop_without_push |
| 0x004888D0 | proc | emitted_local_manual | 26 | 24 | 3 | indirect_call |
| 0x00488910 | proc | emitted_local_manual | 26 | 24 | 3 | indirect_call |
| 0x00488950 | proc | emitted_local_manual | 87 | 74 | 13 | unknown_target |
| 0x00488A50 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00488A80 | proc | emitted_local_manual | 180 | 142 | 38 | direct_call_unsupported |
| 0x00488CA0 | proc | emitted_local_manual | 138 | 111 | 31 | unknown_target |
| 0x00488DC0 | proc | emitted_local_manual | 168 | 136 | 32 | direct_call_unsupported |
| 0x00488FB0 | proc | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x00488FD0 | proc | emitted_local_manual | 28 | 20 | 9 | direct_call_unsupported |
| 0x00489040 | proc | emitted_local_manual | 160 | 136 | 24 | unknown_target |
| 0x00489200 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00489230 | proc | emitted_local_manual | 576 | 457 | 119 | direct_call_unsupported |
| 0x004898D0 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004898F0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00489900 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00489910 | proc | emitted_local_manual | 31 | 27 | 4 | direct_call_unsupported |
| 0x00489970 | proc | emitted_local_manual | 136 | 112 | 24 | direct_call_unsupported |
| 0x00489AF0 | proc | emitted_local_manual | 28 | 21 | 10 | undefined_value |
| 0x00489B40 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x00489B50 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_jump |
| 0x00489B80 | proc | emitted_local_manual | 27 | 24 | 3 | indirect_call |
| 0x00489BE0 | proc | emitted_local_manual | 5 | 4 | 1 | indirect_jump |
| 0x00489C00 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_jump |
| 0x00489C20 | proc | emitted_local_manual | 36 | 33 | 5 | undefined_value |
| 0x00489CE0 | proc | emitted_local_manual | 9 | 7 | 2 | indirect_jump |
| 0x00489D10 | proc | emitted_local_manual | 85 | 71 | 16 | indirect_call |
| 0x00489E50 | proc | emitted_local_manual | 60 | 45 | 20 | op_unsupported |
| 0x00489F20 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x00489F80 | proc | emitted_local_manual | 31 | 28 | 5 | undefined_value |
| 0x00489FF0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048A020 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x0048A040 | proc | emitted_auto | 22 | 22 | 0 | - |
| 0x0048A080 | proc | emitted_auto | 29 | 29 | 0 | - |
| 0x0048A0D0 | proc | emitted_local_manual | 45 | 32 | 16 | pop_without_push |
| 0x0048A140 | proc | emitted_local_manual | 15 | 12 | 3 | arg_address_taken |
| 0x0048A170 | proc | emitted_local_manual | 21 | 20 | 1 | direct_call_unsupported |
| 0x0048A1B0 | proc | emitted_local_manual | 72 | 59 | 16 | pop_without_push |
| 0x0048A280 | proc | emitted_local_manual | 69 | 64 | 6 | pop_without_push |
| 0x0048A360 | proc | emitted_local_manual | 44 | 39 | 7 | pop_without_push |
| 0x0048A3C0 | proc | emitted_local_manual | 59 | 53 | 6 | direct_call_unsupported |
| 0x0048A440 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x0048A470 | proc | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x0048A520 | proc | manual_function | 62 | 0 | 0 | frame_register_read |
| 0x0048A5E0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0048A610 | proc | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x0048A640 | proc | emitted_local_manual | 48 | 42 | 9 | pop_without_push |
| 0x0048A6B0 | proc | manual_function | 78 | 0 | 0 | frame_register_read |
| 0x0048A790 | proc | emitted_local_manual | 30 | 22 | 11 | pop_without_push |
| 0x0048A7D0 | proc | emitted_local_manual | 39 | 33 | 10 | undefined_value |
| 0x0048A830 | proc | emitted_local_manual | 56 | 47 | 9 | unknown_target |
| 0x0048A8D0 | proc | emitted_local_manual | 81 | 69 | 12 | direct_call_unsupported |
| 0x0048A9B0 | proc | emitted_local_manual | 59 | 51 | 9 | direct_call_unsupported |
| 0x0048AA30 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048AA60 | proc | emitted_local_manual | 75 | 65 | 11 | pop_without_push |
| 0x0048AB20 | proc | emitted_local_manual | 38 | 35 | 3 | direct_call_unsupported |
| 0x0048ABB0 | proc | emitted_local_manual | 9 | 8 | 1 | indirect_jump |
| 0x0048ABD0 | proc | emitted_local_manual | 39 | 33 | 9 | undefined_value |
| 0x0048AC40 | proc | emitted_local_manual | 129 | 92 | 37 | push_cross_block |
| 0x0048ADD0 | proc | emitted_local_manual | 38 | 31 | 8 | op_unsupported |
| 0x0048AE60 | proc | emitted_local_manual | 21 | 19 | 2 | indirect_call |
| 0x0048AE90 | proc | emitted_local_manual | 195 | 182 | 15 | op_unsupported |
| 0x0048B090 | proc | emitted_local_manual | 1029 | 856 | 176 | shift_variable |
| 0x0048C1B0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0048C1C0 | proc | emitted_local_manual | 173 | 136 | 42 | indirect_call |
| 0x0048C370 | proc | emitted_local_manual | 157 | 121 | 41 | indirect_call |
| 0x0048C500 | proc | emitted_auto | 4 | 4 | 0 | - |
| 0x0048C510 | proc | emitted_local_manual | 239 | 193 | 50 | indirect_call |
| 0x0048C790 | proc | emitted_local_manual | 54 | 47 | 7 | direct_call_unsupported |
| 0x0048C840 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048C870 | proc | emitted_local_manual | 42 | 35 | 7 | direct_call_unsupported |
| 0x0048C8E0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0048C8F0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0048C900 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x0048C950 | proc | emitted_local_manual | 306 | 237 | 69 | direct_call_unsupported |
| 0x0048CD80 | proc | emitted_local_manual | 23 | 16 | 7 | direct_call_unsupported |
| 0x0048CDD0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048CE00 | proc | emitted_local_manual | 64 | 46 | 18 | pop_without_push |
| 0x0048CEC0 | proc | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x0048CF10 | proc | emitted_local_manual | 30 | 26 | 4 | direct_call_unsupported |
| 0x0048CF70 | proc | emitted_local_manual | 322 | 251 | 71 | direct_call_unsupported |
| 0x0048D3E0 | proc | emitted_local_manual | 30 | 21 | 11 | direct_call_unsupported |
| 0x0048D460 | proc | emitted_local_manual | 48 | 39 | 9 | direct_call_unsupported |
| 0x0048D500 | proc | emitted_local_manual | 5 | 3 | 2 | op_unsupported |
| 0x0048D520 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0048D530 | proc | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x0048D590 | proc | emitted_local_manual | 47 | 36 | 11 | direct_call_unsupported |
| 0x0048D610 | proc | emitted_local_manual | 211 | 165 | 49 | direct_call_unsupported |
| 0x0048D940 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048D970 | proc | emitted_local_manual | 30 | 27 | 3 | direct_call_unsupported |
| 0x0048D9D0 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x0048DA20 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x0048DA40 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x0048DA60 | proc | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0048DA90 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x0048DAB0 | proc | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x0048DAE0 | proc | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x0048DB10 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x0048DB30 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x0048DB50 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048DB80 | proc | manual_function | 141 | 0 | 0 | frame_register_read |
| 0x0048DD80 | proc | emitted_local_manual | 109 | 34 | 75 | fp_or_vector |
| 0x0048DEE0 | proc | emitted_local_manual | 69 | 31 | 38 | fp_or_vector |
| 0x0048DFB0 | proc | emitted_local_manual | 187 | 113 | 77 | fp_or_vector |
| 0x0048E220 | proc | emitted_local_manual | 22 | 16 | 8 | direct_call_unsupported |
| 0x0048E260 | proc | emitted_local_manual | 12 | 10 | 2 | arg_address_taken |
| 0x0048E280 | proc | emitted_local_manual | 16 | 11 | 8 | undefined_value |
| 0x0048E2B0 | proc | manual_function | 38 | 0 | 0 | frame_register_read |
| 0x0048E310 | proc | emitted_local_manual | 34 | 13 | 21 | fp_or_vector |
| 0x0048E370 | proc | manual_function | 199 | 0 | 0 | frame_register_read |
| 0x0048E5D0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048E600 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x0048E620 | proc | emitted_local_manual | 6 | 5 | 1 | indirect_jump |
| 0x0048E630 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0048E640 | proc | emitted_local_manual | 72 | 53 | 20 | direct_call_unsupported |
| 0x0048E720 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0048E730 | proc | emitted_local_manual | 91 | 67 | 25 | indirect_call |
| 0x0048E840 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048E870 | proc | emitted_local_manual | 35 | 29 | 8 | op_unsupported |
| 0x0048E8D0 | proc | emitted_local_manual | 44 | 36 | 8 | arg_address_taken |
| 0x0048E990 | proc | emitted_local_manual | 77 | 69 | 9 | direct_call_unsupported |
| 0x0048EA60 | proc | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x0048EAA0 | proc | emitted_local_manual | 21 | 19 | 3 | pop_without_push |
| 0x0048EAD0 | proc | emitted_local_manual | 31 | 29 | 2 | pop_without_push |
| 0x0048EB30 | proc | manual_function | 18 | 0 | 0 | frame_register_read |
| 0x0048EB60 | proc | emitted_local_manual | 162 | 138 | 24 | direct_call_unsupported |
| 0x0048ED70 | proc | emitted_local_manual | 35 | 31 | 5 | direct_call_unsupported |
| 0x0048EDD0 | proc | manual_function | 51 | 0 | 0 | frame_register_read |
| 0x0048EE60 | proc | emitted_local_manual | 110 | 101 | 9 | op_unsupported |
| 0x0048EF70 | proc | manual_function | 55 | 0 | 0 | frame_register_read |
| 0x0048F000 | proc | emitted_local_manual | 47 | 35 | 14 | direct_call_unsupported |
| 0x0048F080 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x0048F0B0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x0048F0E0 | proc | manual_function | 85 | 0 | 0 | frame_register_read |
| 0x0048F1D0 | proc | emitted_local_manual | 149 | 130 | 20 | direct_call_unsupported |
| 0x0048F330 | proc | emitted_local_manual | 49 | 41 | 11 | undefined_value |
| 0x0048F3B0 | proc | emitted_local_manual | 87 | 78 | 10 | op_unsupported |
| 0x0048F480 | proc | emitted_local_manual | 61 | 56 | 5 | direct_call_unsupported |
| 0x0048F530 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048F560 | proc | emitted_local_manual | 98 | 82 | 17 | direct_call_unsupported |
| 0x0048F650 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0048F680 | proc | emitted_local_manual | 180 | 159 | 22 | direct_call_unsupported |
| 0x0048F880 | proc | emitted_local_manual | 66 | 62 | 4 | direct_call_unsupported |
| 0x0048F950 | proc | emitted_local_manual | 43 | 36 | 7 | direct_call_unsupported |
| 0x0048F9D0 | proc | emitted_local_manual | 112 | 99 | 15 | direct_call_unsupported |
| 0x0048FAF0 | proc | emitted_local_manual | 51 | 45 | 6 | direct_call_unsupported |
| 0x0048FBB0 | proc | emitted_local_manual | 108 | 85 | 26 | direct_call_unsupported |
| 0x0048FCE0 | proc | emitted_local_manual | 227 | 174 | 54 | direct_call_unsupported |
| 0x0048FFB0 | proc | emitted_local_manual | 27 | 22 | 8 | undefined_value |
| 0x00490010 | proc | emitted_local_manual | 61 | 47 | 14 | arg_address_taken |
| 0x004900F0 | proc | emitted_local_manual | 257 | 202 | 57 | arg_address_taken |
| 0x004903E0 | proc | emitted_local_manual | 104 | 94 | 10 | op_unsupported |
| 0x004904D0 | proc | emitted_local_manual | 23 | 21 | 2 | direct_call_unsupported |
| 0x00490510 | proc | emitted_local_manual | 25 | 23 | 2 | direct_call_unsupported |
| 0x00490550 | proc | emitted_local_manual | 11 | 9 | 2 | direct_call_unsupported |
| 0x00490570 | proc | emitted_local_manual | 11 | 9 | 2 | direct_call_unsupported |
| 0x00490590 | proc | emitted_local_manual | 699 | 490 | 209 | arg_address_taken |
| 0x00490F20 | proc | emitted_local_manual | 100 | 85 | 15 | direct_call_unsupported |
| 0x00491030 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00491060 | proc | manual_function | 311 | 0 | 0 | frame_modified |
| 0x00491560 | proc | emitted_local_manual | 66 | 55 | 12 | direct_call_unsupported |
| 0x00491620 | proc | emitted_local_manual | 169 | 130 | 39 | direct_call_unsupported |
| 0x00491800 | proc | emitted_local_manual | 42 | 32 | 10 | direct_call_unsupported |
| 0x00491880 | proc | emitted_local_manual | 1102 | 770 | 332 | direct_call_unsupported |
| 0x00492AB0 | proc | emitted_local_manual | 34 | 30 | 4 | direct_call_unsupported |
| 0x00492B00 | proc | emitted_local_manual | 90 | 74 | 17 | direct_call_unsupported |
| 0x00492BE0 | proc | emitted_local_manual | 12 | 10 | 2 | arg_address_taken |
| 0x00492C00 | proc | emitted_local_manual | 58 | 51 | 7 | direct_call_unsupported |
| 0x00492CB0 | proc | emitted_local_manual | 1363 | 939 | 430 | arg_address_taken |
| 0x00494220 | proc | manual_function | 1409 | 0 | 0 | frame_register_read |
| 0x00495610 | proc | manual_function | 194 | 0 | 0 | frame_register_read |
| 0x004957F0 | proc | emitted_local_manual | 135 | 109 | 28 | direct_call_unsupported |
| 0x00495950 | proc | emitted_local_manual | 138 | 121 | 19 | direct_call_unsupported |
| 0x00495AD0 | proc | manual_function | 394 | 0 | 0 | frame_register_read |
| 0x00495F50 | proc | emitted_local_manual | 67 | 57 | 10 | direct_call_unsupported |
| 0x00495FE0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00496010 | proc | emitted_local_manual | 45 | 37 | 8 | unknown_target |
| 0x00496070 | proc | emitted_local_manual | 160 | 120 | 43 | arg_address_taken |
| 0x00496290 | proc | emitted_local_manual | 119 | 98 | 24 | direct_call_unsupported |
| 0x004963E0 | proc | manual_function | 507 | 0 | 0 | frame_register_read |
| 0x00496AB0 | proc | emitted_local_manual | 196 | 132 | 64 | arg_address_taken |
| 0x00496DB0 | proc | emitted_local_manual | 83 | 67 | 16 | undefined_value |
| 0x00496EF0 | proc | emitted_local_manual | 120 | 101 | 20 | undefined_value |
| 0x00497080 | proc | emitted_local_manual | 150 | 120 | 34 | arg_address_taken |
| 0x00497250 | proc | emitted_local_manual | 200 | 130 | 70 | arg_address_taken |
| 0x00497570 | proc | emitted_local_manual | 38 | 31 | 7 | direct_call_unsupported |
| 0x004975D0 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x00497620 | proc | emitted_local_manual | 28 | 24 | 5 | direct_call_unsupported |
| 0x00497670 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004976A0 | proc | emitted_local_manual | 88 | 76 | 16 | direct_call_unsupported |
| 0x004977A0 | proc | emitted_local_manual | 36 | 29 | 7 | fp_or_vector |
| 0x00497810 | proc | emitted_local_manual | 33 | 30 | 3 | direct_call_unsupported |
| 0x00497880 | proc | emitted_local_manual | 487 | 207 | 283 | fp_or_vector |
| 0x00497EE0 | proc | emitted_local_manual | 40 | 37 | 7 | undefined_value |
| 0x00497F50 | proc | emitted_local_manual | 20 | 15 | 6 | pop_without_push |
| 0x00497F90 | proc | emitted_local_manual | 25 | 20 | 6 | pop_without_push |
| 0x00497FE0 | proc | emitted_local_manual | 257 | 200 | 60 | indirect_call |
| 0x00498310 | proc | emitted_local_manual | 20 | 16 | 5 | indirect_call |
| 0x00498350 | proc | emitted_auto | 17 | 17 | 0 | - |
| 0x00498390 | proc | emitted_local_manual | 21 | 12 | 9 | fp_or_vector |
| 0x004983E0 | proc | emitted_local_manual | 260 | 187 | 76 | fp_or_vector |
| 0x004986C0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x00498720 | proc | emitted_local_manual | 150 | 126 | 24 | direct_call_unsupported |
| 0x00498930 | proc | emitted_local_manual | 105 | 90 | 15 | direct_call_unsupported |
| 0x00498AA0 | proc | emitted_local_manual | 74 | 56 | 21 | pop_without_push |
| 0x00498B60 | proc | emitted_local_manual | 38 | 29 | 10 | direct_call_unsupported |
| 0x00498BC0 | proc | emitted_local_manual | 76 | 59 | 20 | direct_call_unsupported |
| 0x00498C90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00498CC0 | proc | emitted_local_manual | 398 | 313 | 88 | fp_or_vector |
| 0x00499220 | proc | emitted_local_manual | 4 | 3 | 1 | direct_call_unsupported |
| 0x00499230 | proc | emitted_local_manual | 30 | 23 | 7 | push_cross_block |
| 0x00499290 | proc | manual_function | 236 | 0 | 0 | frame_modified |
| 0x004995F0 | proc | emitted_local_manual | 42 | 32 | 12 | op_unsupported |
| 0x00499650 | proc | emitted_local_manual | 46 | 38 | 9 | direct_call_unsupported |
| 0x004996C0 | proc | emitted_local_manual | 42 | 34 | 8 | arg_address_taken |
| 0x00499750 | proc | emitted_local_manual | 18 | 14 | 6 | undefined_value |
| 0x00499780 | proc | emitted_local_manual | 36 | 30 | 6 | unknown_target |
| 0x004997D0 | proc | emitted_local_manual | 43 | 36 | 7 | direct_call_unsupported |
| 0x00499840 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x00499870 | proc | emitted_local_manual | 190 | 174 | 16 | direct_call_unsupported |
| 0x00499A70 | proc | emitted_local_manual | 22 | 18 | 4 | fp_or_vector |
| 0x00499AA0 | proc | emitted_local_manual | 27 | 20 | 7 | fp_or_vector |
| 0x00499AF0 | proc | emitted_local_manual | 52 | 39 | 15 | indirect_call |
| 0x00499B60 | proc | emitted_local_manual | 27 | 23 | 5 | indirect_call |
| 0x00499BA0 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x00499BC0 | proc | emitted_local_manual | 37 | 27 | 10 | pop_without_push |
| 0x00499C30 | proc | emitted_local_manual | 62 | 47 | 18 | indirect_call |
| 0x00499CE0 | proc | manual_function | 95 | 0 | 0 | frame_register_read |
| 0x00499DF0 | proc | emitted_local_manual | 245 | 119 | 129 | fp_or_vector |
| 0x0049A080 | proc | emitted_local_manual | 73 | 55 | 18 | arg_address_taken |
| 0x0049A150 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0049A180 | proc | emitted_local_manual | 47 | 14 | 33 | fp_or_vector |
| 0x0049A230 | proc | manual_function | 48 | 0 | 0 | frame_register_read |
| 0x0049A2D0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0049A300 | proc | emitted_local_manual | 202 | 90 | 112 | fp_or_vector |
| 0x0049A640 | proc | emitted_local_manual | 31 | 28 | 3 | indirect_call |
| 0x0049A690 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0049A6C0 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x0049A6F0 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x0049A720 | proc | emitted_local_manual | 19 | 10 | 10 | fp_or_vector |
| 0x0049A770 | proc | emitted_local_manual | 49 | 24 | 25 | fp_or_vector |
| 0x0049A820 | proc | emitted_local_manual | 19 | 10 | 10 | fp_or_vector |
| 0x0049A870 | proc | emitted_local_manual | 26 | 17 | 10 | fp_or_vector |
| 0x0049A8E0 | proc | emitted_local_manual | 56 | 31 | 25 | fp_or_vector |
| 0x0049A9C0 | proc | emitted_local_manual | 26 | 17 | 10 | fp_or_vector |
| 0x0049AA30 | proc | emitted_local_manual | 1137 | 420 | 720 | fp_or_vector |
| 0x0049BCC0 | proc | emitted_local_manual | 784 | 272 | 515 | fp_or_vector |
| 0x0049C9D0 | proc | emitted_auto | 22 | 22 | 0 | - |
| 0x0049CA10 | proc | emitted_local_manual | 136 | 46 | 93 | fp_or_vector |
| 0x0049CC10 | proc | emitted_local_manual | 990 | 350 | 643 | fp_or_vector |
| 0x0049DD70 | proc | emitted_local_manual | 106 | 4 | 102 | fp_or_vector |
| 0x0049DFD0 | proc | emitted_local_manual | 84 | 28 | 60 | fp_or_vector |
| 0x0049E170 | proc | emitted_local_manual | 85 | 29 | 59 | fp_or_vector |
| 0x0049E310 | proc | emitted_local_manual | 45 | 41 | 5 | indirect_call |
| 0x0049E390 | proc | emitted_local_manual | 362 | 304 | 59 | indirect_call |
| 0x0049E700 | proc | emitted_local_manual | 224 | 149 | 78 | fp_or_vector |
| 0x0049E980 | proc | emitted_local_manual | 22 | 19 | 5 | undefined_value |
| 0x0049E9D0 | proc | emitted_local_manual | 351 | 285 | 67 | direct_call_unsupported |
| 0x0049ED60 | proc | emitted_local_manual | 49 | 43 | 8 | pop_without_push |
| 0x0049EE00 | proc | emitted_local_manual | 37 | 14 | 23 | fp_or_vector |
| 0x0049EE60 | proc | emitted_local_manual | 45 | 37 | 9 | op_unsupported |
| 0x0049EEE0 | proc | emitted_local_manual | 24 | 18 | 8 | pop_without_push |
| 0x0049EF20 | proc | emitted_local_manual | 24 | 18 | 8 | pop_without_push |
| 0x0049EF60 | proc | emitted_local_manual | 82 | 65 | 17 | direct_call_unsupported |
| 0x0049F770 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x0049F790 | proc | emitted_local_manual | 298 | 278 | 20 | op_unsupported |
| 0x0049FB60 | proc | emitted_local_manual | 131 | 105 | 26 | direct_call_unsupported |
| 0x0049FCA0 | proc | emitted_local_manual | 12 | 9 | 5 | undefined_value |
| 0x0049FCD0 | proc | emitted_local_manual | 375 | 256 | 122 | fp_or_vector |
| 0x004A0120 | proc | emitted_local_manual | 282 | 214 | 68 | fp_or_vector |
| 0x004A0430 | proc | emitted_local_manual | 198 | 158 | 43 | direct_call_unsupported |
| 0x004A0640 | proc | emitted_local_manual | 101 | 82 | 19 | direct_call_unsupported |
| 0x004A0750 | proc | emitted_local_manual | 21 | 15 | 9 | undefined_value |
| 0x004A0790 | proc | emitted_local_manual | 14 | 7 | 7 | fp_or_vector |
| 0x004A07C0 | proc | emitted_local_manual | 12 | 9 | 3 | fp_or_vector |
| 0x004A07F0 | proc | emitted_local_manual | 932 | 296 | 639 | fp_or_vector |
| 0x004A1860 | proc | emitted_local_manual | 92 | 78 | 14 | direct_call_unsupported |
| 0x004A1970 | proc | emitted_local_manual | 49 | 39 | 10 | indirect_call |
| 0x004A19F0 | proc | emitted_local_manual | 47 | 40 | 7 | indirect_call |
| 0x004A1A60 | proc | emitted_local_manual | 21 | 15 | 9 | undefined_value |
| 0x004A1AA0 | proc | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x004A1AC0 | proc | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x004A1AF0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004A1B10 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004A1B30 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004A1B50 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004A1B70 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004A1BA0 | proc | emitted_auto | 28 | 28 | 0 | - |
| 0x004A1C00 | proc | emitted_auto | 29 | 29 | 0 | - |
| 0x004A1C50 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004A1C70 | proc | emitted_auto | 36 | 36 | 0 | - |
| 0x004A1CF0 | proc | emitted_auto | 34 | 34 | 0 | - |
| 0x004A1D50 | proc | manual_function | 108 | 0 | 0 | frame_register_read |
| 0x004A1E90 | proc | emitted_local_manual | 35 | 14 | 22 | fp_or_vector |
| 0x004A1F00 | proc | emitted_local_manual | 114 | 71 | 45 | fp_or_vector |
| 0x004A2050 | proc | emitted_local_manual | 190 | 141 | 52 | fp_or_vector |
| 0x004A2280 | proc | emitted_local_manual | 424 | 313 | 112 | fp_or_vector |
| 0x004A2750 | proc | emitted_local_manual | 389 | 344 | 48 | direct_call_unsupported |
| 0x004A2BA0 | proc | emitted_local_manual | 40 | 30 | 12 | direct_call_unsupported |
| 0x004A2C10 | proc | emitted_local_manual | 123 | 103 | 20 | direct_call_unsupported |
| 0x004A2D50 | proc | emitted_local_manual | 632 | 408 | 227 | fp_or_vector |
| 0x004A3590 | proc | emitted_local_manual | 231 | 143 | 91 | fp_or_vector |
| 0x004A3800 | proc | emitted_local_manual | 46 | 36 | 10 | pop_without_push |
| 0x004A3890 | proc | emitted_local_manual | 48 | 40 | 9 | direct_call_unsupported |
| 0x004A3910 | proc | emitted_local_manual | 42 | 34 | 9 | direct_call_unsupported |
| 0x004A3980 | proc | emitted_local_manual | 557 | 464 | 96 | direct_call_unsupported |
| 0x004A3F90 | proc | manual_function | 310 | 0 | 0 | frame_register_read |
| 0x004A42C0 | proc | manual_function | 543 | 0 | 0 | frame_register_read |
| 0x004A4880 | proc | emitted_local_manual | 367 | 313 | 57 | direct_call_unsupported |
| 0x004A4C70 | proc | emitted_local_manual | 110 | 90 | 23 | push_cross_block |
| 0x004A4DC0 | proc | emitted_local_manual | 225 | 169 | 56 | direct_call_unsupported |
| 0x004A50C0 | proc | emitted_local_manual | 154 | 116 | 40 | direct_call_unsupported |
| 0x004A5260 | proc | emitted_local_manual | 202 | 158 | 47 | direct_call_unsupported |
| 0x004A5470 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004A54A0 | proc | emitted_local_manual | 558 | 469 | 90 | direct_call_unsupported |
| 0x004A5A60 | proc | emitted_local_manual | 735 | 537 | 199 | fp_or_vector |
| 0x004A62A0 | proc | emitted_local_manual | 838 | 669 | 172 | fp_or_vector |
| 0x004A6C50 | proc | manual_function | 69 | 0 | 0 | frame_register_read |
| 0x004A6D00 | proc | emitted_local_manual | 39 | 29 | 13 | direct_call_unsupported |
| 0x004A6D60 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004A6DA0 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x004A6E00 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x004A6E70 | proc | emitted_local_manual | 33 | 30 | 4 | direct_call_unsupported |
| 0x004A6EE0 | proc | emitted_local_manual | 182 | 120 | 62 | fp_or_vector |
| 0x004A7170 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004A7190 | proc | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x004A71B0 | proc | emitted_local_manual | 30 | 5 | 25 | fp_or_vector |
| 0x004A7210 | proc | emitted_local_manual | 624 | 468 | 157 | direct_call_unsupported |
| 0x004A7990 | proc | manual_function | 393 | 0 | 0 | frame_register_read |
| 0x004A7DA0 | proc | emitted_local_manual | 310 | 249 | 64 | direct_call_unsupported |
| 0x004A8120 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x004A8180 | proc | emitted_local_manual | 35 | 33 | 3 | pop_without_push |
| 0x004A81E0 | proc | emitted_local_manual | 197 | 189 | 15 | undefined_value |
| 0x004A8410 | proc | emitted_local_manual | 170 | 165 | 7 | direct_call_unsupported |
| 0x004A8620 | proc | emitted_local_manual | 78 | 54 | 29 | pop_without_push |
| 0x004A8720 | proc | emitted_local_manual | 40 | 29 | 11 | direct_call_unsupported |
| 0x004A87A0 | proc | emitted_local_manual | 318 | 254 | 65 | fp_or_vector |
| 0x004A8AF0 | proc | emitted_local_manual | 215 | 197 | 22 | direct_call_unsupported |
| 0x004A8DD0 | proc | emitted_local_manual | 214 | 196 | 22 | direct_call_unsupported |
| 0x004A9020 | proc | emitted_local_manual | 214 | 196 | 22 | direct_call_unsupported |
| 0x004A9270 | proc | emitted_local_manual | 215 | 197 | 22 | direct_call_unsupported |
| 0x004A9550 | proc | emitted_auto | 20 | 20 | 0 | - |
| 0x004A9590 | proc | emitted_local_manual | 26 | 24 | 3 | direct_call_unsupported |
| 0x004A95D0 | proc | emitted_local_manual | 155 | 133 | 23 | direct_call_unsupported |
| 0x004A9730 | proc | emitted_local_manual | 91 | 71 | 23 | pop_without_push |
| 0x004A9810 | proc | emitted_local_manual | 155 | 133 | 23 | direct_call_unsupported |
| 0x004A9970 | proc | emitted_local_manual | 155 | 133 | 23 | direct_call_unsupported |
| 0x004A9AD0 | proc | emitted_local_manual | 91 | 71 | 23 | pop_without_push |
| 0x004A9BB0 | proc | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x004A9BE0 | proc | emitted_local_manual | 31 | 23 | 11 | pop_without_push |
| 0x004A9C30 | proc | emitted_local_manual | 44 | 36 | 10 | pop_without_push |
| 0x004A9CA0 | proc | emitted_local_manual | 44 | 36 | 10 | pop_without_push |
| 0x004A9D10 | proc | emitted_local_manual | 31 | 23 | 11 | pop_without_push |
| 0x004A9D70 | proc | emitted_local_manual | 45 | 37 | 10 | pop_without_push |
| 0x004A9DE0 | proc | emitted_local_manual | 35 | 32 | 3 | pop_without_push |
| 0x004A9E50 | proc | emitted_local_manual | 35 | 32 | 3 | pop_without_push |
| 0x004A9EC0 | proc | emitted_local_manual | 92 | 63 | 31 | direct_call_unsupported |
| 0x004A9FE0 | proc | emitted_local_manual | 42 | 28 | 15 | fp_or_vector |
| 0x004AA060 | proc | emitted_local_manual | 92 | 63 | 31 | direct_call_unsupported |
| 0x004AA180 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004AA190 | proc | emitted_local_manual | 25 | 16 | 9 | arg_address_taken |
| 0x004AA1D0 | proc | emitted_local_manual | 67 | 61 | 7 | direct_call_unsupported |
| 0x004AA290 | proc | emitted_local_manual | 66 | 60 | 7 | direct_call_unsupported |
| 0x004AA330 | proc | emitted_local_manual | 66 | 60 | 7 | direct_call_unsupported |
| 0x004AA3D0 | proc | emitted_local_manual | 67 | 61 | 7 | direct_call_unsupported |
| 0x004AA490 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x004AA570 | proc | manual_function | 73 | 0 | 0 | frame_register_read |
| 0x004AA650 | proc | emitted_local_manual | 49 | 42 | 9 | pop_without_push |
| 0x004AA6D0 | proc | emitted_local_manual | 50 | 39 | 11 | direct_call_unsupported |
| 0x004AA740 | proc | emitted_local_manual | 36 | 31 | 5 | direct_call_unsupported |
| 0x004AA7B0 | proc | emitted_local_manual | 36 | 31 | 5 | direct_call_unsupported |
| 0x004AA820 | proc | emitted_local_manual | 36 | 31 | 5 | direct_call_unsupported |
| 0x004AA890 | proc | emitted_local_manual | 47 | 37 | 10 | direct_call_unsupported |
| 0x004AA900 | proc | emitted_local_manual | 47 | 37 | 10 | direct_call_unsupported |
| 0x004AA970 | proc | emitted_local_manual | 47 | 37 | 10 | direct_call_unsupported |
| 0x004AA9E0 | proc | emitted_local_manual | 47 | 37 | 10 | direct_call_unsupported |
| 0x004AAA50 | proc | emitted_local_manual | 49 | 31 | 19 | arg_address_taken |
| 0x004AAAF0 | proc | emitted_local_manual | 49 | 31 | 19 | arg_address_taken |
| 0x004AAB80 | proc | emitted_local_manual | 43 | 30 | 14 | arg_address_taken |
| 0x004AAC00 | proc | emitted_local_manual | 49 | 31 | 19 | arg_address_taken |
| 0x004AACA0 | proc | emitted_local_manual | 49 | 31 | 19 | arg_address_taken |
| 0x004AAD40 | proc | emitted_local_manual | 68 | 51 | 20 | pop_without_push |
| 0x004AAE10 | proc | emitted_local_manual | 65 | 51 | 16 | arg_address_taken |
| 0x004AAEC0 | proc | emitted_local_manual | 68 | 51 | 20 | pop_without_push |
| 0x004AAF90 | proc | emitted_local_manual | 308 | 237 | 71 | unknown_target |
| 0x004AB390 | proc | emitted_local_manual | 369 | 289 | 80 | direct_call_unsupported |
| 0x004AB7A0 | proc | emitted_local_manual | 143 | 111 | 32 | direct_call_unsupported |
| 0x004AB950 | proc | emitted_local_manual | 154 | 105 | 51 | arg_address_taken |
| 0x004ABB60 | proc | emitted_local_manual | 288 | 247 | 43 | direct_call_unsupported |
| 0x004ABEF0 | proc | emitted_local_manual | 142 | 92 | 50 | arg_address_taken |
| 0x004AC0D0 | proc | emitted_local_manual | 318 | 233 | 85 | direct_call_unsupported |
| 0x004AC470 | proc | emitted_local_manual | 84 | 19 | 65 | fp_or_vector |
| 0x004AC5F0 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AC660 | proc | emitted_local_manual | 71 | 35 | 36 | fp_or_vector |
| 0x004AC750 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AC7C0 | proc | emitted_local_manual | 146 | 80 | 68 | fp_or_vector |
| 0x004ACA10 | proc | emitted_local_manual | 98 | 80 | 22 | fp_or_vector |
| 0x004ACB50 | proc | emitted_local_manual | 134 | 93 | 44 | fp_or_vector |
| 0x004ACD10 | proc | emitted_local_manual | 98 | 80 | 22 | fp_or_vector |
| 0x004ACE50 | proc | emitted_local_manual | 46 | 35 | 11 | direct_call_unsupported |
| 0x004ACEE0 | proc | emitted_local_manual | 21 | 16 | 5 | direct_call_unsupported |
| 0x004ACF20 | proc | emitted_local_manual | 21 | 16 | 5 | direct_call_unsupported |
| 0x004ACF60 | proc | emitted_local_manual | 25 | 18 | 7 | direct_call_unsupported |
| 0x004ACFB0 | proc | emitted_local_manual | 84 | 75 | 12 | pop_without_push |
| 0x004AD0C0 | proc | emitted_local_manual | 48 | 31 | 17 | direct_call_unsupported |
| 0x004AD170 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004AD250 | proc | emitted_local_manual | 100 | 52 | 48 | fp_or_vector |
| 0x004AD3C0 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004AD4A0 | proc | emitted_local_manual | 60 | 39 | 21 | direct_call_unsupported |
| 0x004AD580 | proc | emitted_local_manual | 78 | 59 | 19 | arg_address_taken |
| 0x004AD690 | proc | emitted_local_manual | 41 | 28 | 13 | direct_call_unsupported |
| 0x004AD730 | proc | emitted_local_manual | 35 | 24 | 11 | direct_call_unsupported |
| 0x004AD7B0 | proc | emitted_local_manual | 43 | 25 | 18 | direct_call_unsupported |
| 0x004AD850 | proc | emitted_local_manual | 47 | 30 | 17 | fp_or_vector |
| 0x004AD900 | proc | emitted_local_manual | 43 | 25 | 18 | direct_call_unsupported |
| 0x004AD9A0 | proc | emitted_local_manual | 27 | 17 | 10 | direct_call_unsupported |
| 0x004AD9F0 | proc | emitted_local_manual | 155 | 137 | 21 | arg_address_taken |
| 0x004ADC20 | proc | emitted_local_manual | 37 | 24 | 13 | arg_address_taken |
| 0x004ADC80 | proc | emitted_local_manual | 42 | 27 | 15 | fp_or_vector |
| 0x004ADCF0 | proc | emitted_local_manual | 42 | 27 | 15 | fp_or_vector |
| 0x004ADD60 | proc | emitted_local_manual | 31 | 20 | 11 | pop_without_push |
| 0x004ADDB0 | proc | emitted_local_manual | 86 | 62 | 26 | direct_call_unsupported |
| 0x004ADEE0 | proc | emitted_local_manual | 72 | 51 | 21 | direct_call_unsupported |
| 0x004ADFE0 | proc | emitted_local_manual | 250 | 172 | 78 | direct_call_unsupported |
| 0x004AE280 | proc | emitted_local_manual | 18 | 13 | 5 | direct_call_unsupported |
| 0x004AE2C0 | proc | emitted_local_manual | 35 | 23 | 12 | direct_call_unsupported |
| 0x004AE330 | proc | emitted_local_manual | 41 | 28 | 13 | direct_call_unsupported |
| 0x004AE3C0 | proc | emitted_local_manual | 31 | 20 | 11 | pop_without_push |
| 0x004AE410 | proc | emitted_local_manual | 24 | 17 | 7 | direct_call_unsupported |
| 0x004AE460 | proc | emitted_local_manual | 25 | 18 | 7 | direct_call_unsupported |
| 0x004AE4B0 | proc | emitted_local_manual | 48 | 31 | 17 | direct_call_unsupported |
| 0x004AE560 | proc | emitted_local_manual | 21 | 16 | 5 | direct_call_unsupported |
| 0x004AE5A0 | proc | emitted_local_manual | 106 | 21 | 85 | fp_or_vector |
| 0x004AE780 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AE7F0 | proc | emitted_local_manual | 71 | 35 | 36 | fp_or_vector |
| 0x004AE8E0 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AE950 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004AEA30 | proc | emitted_local_manual | 100 | 52 | 48 | fp_or_vector |
| 0x004AEBA0 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004AEC80 | proc | emitted_local_manual | 48 | 31 | 17 | direct_call_unsupported |
| 0x004AED30 | proc | emitted_local_manual | 49 | 31 | 18 | direct_call_unsupported |
| 0x004AEDD0 | proc | emitted_local_manual | 62 | 33 | 29 | fp_or_vector |
| 0x004AEEA0 | proc | emitted_local_manual | 212 | 122 | 91 | fp_or_vector |
| 0x004AF1C0 | proc | emitted_local_manual | 309 | 220 | 90 | fp_or_vector |
| 0x004AF560 | proc | emitted_local_manual | 90 | 51 | 40 | fp_or_vector |
| 0x004AF6A0 | proc | emitted_local_manual | 140 | 105 | 38 | direct_call_unsupported |
| 0x004AF880 | proc | emitted_local_manual | 124 | 86 | 40 | direct_call_unsupported |
| 0x004AFA30 | proc | emitted_local_manual | 126 | 88 | 40 | direct_call_unsupported |
| 0x004AFBF0 | proc | emitted_local_manual | 24 | 17 | 7 | direct_call_unsupported |
| 0x004AFC40 | proc | emitted_local_manual | 106 | 21 | 85 | fp_or_vector |
| 0x004AFE20 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AFE90 | proc | emitted_local_manual | 71 | 35 | 36 | fp_or_vector |
| 0x004AFF80 | proc | emitted_local_manual | 32 | 18 | 14 | fp_or_vector |
| 0x004AFFF0 | proc | emitted_local_manual | 21 | 16 | 5 | direct_call_unsupported |
| 0x004B0030 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004B0110 | proc | emitted_local_manual | 100 | 52 | 48 | fp_or_vector |
| 0x004B0280 | proc | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x004B0360 | proc | manual_function | 225 | 0 | 0 | frame_modified |
| 0x004B06A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B06D0 | proc | manual_function | 2096 | 0 | 0 | frame_register_read |
| 0x004B4020 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004B4040 | proc | emitted_local_manual | 302 | 243 | 64 | direct_call_unsupported |
| 0x004B4460 | proc | emitted_local_manual | 344 | 295 | 54 | direct_call_unsupported |
| 0x004B4910 | proc | emitted_local_manual | 209 | 156 | 56 | direct_call_unsupported |
| 0x004B4B90 | proc | emitted_local_manual | 269 | 223 | 50 | direct_call_unsupported |
| 0x004B4E60 | proc | emitted_local_manual | 42 | 39 | 3 | direct_call_unsupported |
| 0x004B4F10 | proc | emitted_local_manual | 22 | 19 | 3 | direct_call_unsupported |
| 0x004B4F60 | proc | emitted_local_manual | 58 | 48 | 12 | direct_call_unsupported |
| 0x004B5020 | proc | emitted_local_manual | 13 | 12 | 1 | unknown_target |
| 0x004B5050 | proc | emitted_local_manual | 18 | 17 | 2 | direct_call_unsupported |
| 0x004B5090 | proc | manual_function | 64 | 0 | 0 | frame_register_read |
| 0x004B5170 | proc | emitted_local_manual | 33 | 31 | 3 | direct_call_unsupported |
| 0x004B51E0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004B5230 | proc | emitted_local_manual | 52 | 44 | 11 | pop_without_push |
| 0x004B52C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B52F0 | proc | emitted_local_manual | 62 | 54 | 9 | op_unsupported |
| 0x004B5390 | proc | emitted_local_manual | 45 | 17 | 28 | fp_or_vector |
| 0x004B5410 | proc | emitted_local_manual | 86 | 36 | 50 | fp_or_vector |
| 0x004B5500 | proc | manual_function | 72 | 0 | 0 | frame_modified |
| 0x004B5550 | proc | emitted_local_manual | 81 | 48 | 36 | fp_or_vector |
| 0x004B5620 | proc | emitted_local_manual | 22 | 16 | 8 | direct_call_unsupported |
| 0x004B5660 | proc | emitted_local_manual | 21 | 14 | 7 | arg_address_taken |
| 0x004B56A0 | proc | emitted_local_manual | 16 | 11 | 8 | undefined_value |
| 0x004B56D0 | proc | emitted_local_manual | 89 | 75 | 15 | direct_call_unsupported |
| 0x004B57E0 | proc | emitted_local_manual | 74 | 32 | 42 | fp_or_vector |
| 0x004B58C0 | proc | manual_function | 99 | 0 | 0 | frame_register_read |
| 0x004B5A00 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B5A30 | proc | emitted_local_manual | 34 | 23 | 13 | fp_or_vector |
| 0x004B5AA0 | proc | emitted_local_manual | 57 | 44 | 14 | indirect_call |
| 0x004B5B50 | proc | emitted_local_manual | 76 | 67 | 9 | direct_call_unsupported |
| 0x004B5C50 | proc | emitted_local_manual | 51 | 37 | 16 | indirect_call |
| 0x004B5CF0 | proc | emitted_local_manual | 313 | 252 | 64 | direct_call_unsupported |
| 0x004B6020 | proc | emitted_local_manual | 53 | 40 | 15 | push_cross_block |
| 0x004B60C0 | proc | emitted_local_manual | 36 | 33 | 4 | direct_call_unsupported |
| 0x004B6130 | proc | emitted_local_manual | 32 | 30 | 3 | direct_call_unsupported |
| 0x004B6190 | proc | emitted_local_manual | 39 | 36 | 4 | direct_call_unsupported |
| 0x004B6210 | proc | emitted_local_manual | 108 | 74 | 36 | fp_or_vector |
| 0x004B6350 | proc | emitted_local_manual | 21 | 20 | 1 | direct_call_unsupported |
| 0x004B6390 | proc | emitted_local_manual | 53 | 45 | 9 | indirect_call |
| 0x004B6440 | proc | emitted_local_manual | 83 | 65 | 22 | indirect_call |
| 0x004B6550 | proc | emitted_local_manual | 11 | 8 | 4 | direct_call_unsupported |
| 0x004B6570 | proc | emitted_local_manual | 275 | 212 | 63 | direct_call_unsupported |
| 0x004B68A0 | proc | emitted_local_manual | 26 | 19 | 10 | pop_without_push |
| 0x004B68E0 | proc | emitted_local_manual | 36 | 29 | 9 | pop_without_push |
| 0x004B6940 | proc | emitted_local_manual | 37 | 34 | 4 | direct_call_unsupported |
| 0x004B69B0 | proc | emitted_local_manual | 51 | 40 | 11 | direct_call_unsupported |
| 0x004B6A30 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B6A60 | proc | emitted_local_manual | 68 | 61 | 7 | direct_call_unsupported |
| 0x004B6B60 | proc | emitted_local_manual | 62 | 46 | 18 | indirect_call |
| 0x004B6C30 | proc | emitted_local_manual | 338 | 272 | 69 | direct_call_unsupported |
| 0x004B70B0 | proc | emitted_local_manual | 37 | 30 | 8 | direct_call_unsupported |
| 0x004B7110 | proc | emitted_local_manual | 37 | 30 | 8 | direct_call_unsupported |
| 0x004B7170 | proc | emitted_local_manual | 23 | 18 | 7 | indirect_call |
| 0x004B71C0 | proc | emitted_local_manual | 179 | 151 | 29 | direct_call_unsupported |
| 0x004B73E0 | proc | emitted_local_manual | 217 | 170 | 47 | indirect_call |
| 0x004B7680 | proc | emitted_local_manual | 36 | 31 | 5 | direct_call_unsupported |
| 0x004B7700 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B7730 | proc | emitted_local_manual | 27 | 24 | 3 | direct_call_unsupported |
| 0x004B7790 | proc | emitted_local_manual | 22 | 19 | 3 | direct_call_unsupported |
| 0x004B77E0 | proc | emitted_local_manual | 53 | 41 | 12 | push_cross_block |
| 0x004B7970 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B79A0 | proc | manual_function | 152 | 0 | 0 | frame_register_read |
| 0x004B7B70 | proc | manual_function | 101 | 0 | 0 | frame_register_read |
| 0x004B7CA0 | proc | manual_function | 43 | 0 | 0 | frame_register_read |
| 0x004B7D20 | proc | emitted_local_manual | 19 | 14 | 5 | indirect_call |
| 0x004B7D60 | proc | emitted_local_manual | 50 | 42 | 8 | unknown_target |
| 0x004B7DF0 | proc | manual_function | 37 | 0 | 0 | frame_register_read |
| 0x004B7E60 | proc | manual_function | 98 | 0 | 0 | frame_register_read |
| 0x004B7F60 | proc | manual_function | 49 | 0 | 0 | frame_register_read |
| 0x004B7FF0 | proc | manual_function | 33 | 0 | 0 | frame_register_read |
| 0x004B8050 | proc | manual_function | 47 | 0 | 0 | frame_register_read |
| 0x004B80D0 | proc | manual_function | 33 | 0 | 0 | frame_register_read |
| 0x004B8130 | proc | manual_function | 35 | 0 | 0 | frame_register_read |
| 0x004B8190 | proc | manual_function | 23 | 0 | 0 | frame_register_read |
| 0x004B81D0 | proc | manual_function | 35 | 0 | 0 | frame_register_read |
| 0x004B8230 | proc | manual_function | 35 | 0 | 0 | frame_register_read |
| 0x004B8290 | proc | manual_function | 89 | 0 | 0 | frame_register_read |
| 0x004B8370 | proc | manual_function | 37 | 0 | 0 | frame_register_read |
| 0x004B83E0 | proc | emitted_local_manual | 17 | 15 | 2 | direct_call_unsupported |
| 0x004B8410 | proc | emitted_local_manual | 51 | 42 | 9 | direct_call_unsupported |
| 0x004B8490 | proc | emitted_local_manual | 35 | 32 | 3 | direct_call_unsupported |
| 0x004B8500 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B8530 | proc | emitted_local_manual | 46 | 35 | 11 | pop_without_push |
| 0x004B85D0 | proc | emitted_local_manual | 18 | 12 | 6 | direct_call_unsupported |
| 0x004B8600 | proc | emitted_local_manual | 35 | 29 | 6 | direct_call_unsupported |
| 0x004B8660 | proc | emitted_local_manual | 9 | 6 | 3 | indirect_call |
| 0x004B8680 | proc | emitted_local_manual | 14 | 10 | 5 | pop_without_push |
| 0x004B86B0 | proc | emitted_local_manual | 13 | 10 | 4 | indirect_call |
| 0x004B86E0 | proc | emitted_local_manual | 29 | 22 | 8 | indirect_call |
| 0x004B8730 | proc | emitted_local_manual | 27 | 22 | 7 | pop_without_push |
| 0x004B87B0 | proc | emitted_local_manual | 73 | 56 | 19 | op_unsupported |
| 0x004B8880 | proc | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x004B88C0 | proc | emitted_local_manual | 72 | 58 | 15 | direct_call_unsupported |
| 0x004B8980 | proc | emitted_local_manual | 79 | 59 | 20 | direct_call_unsupported |
| 0x004B8A80 | proc | manual_function | 153 | 0 | 0 | frame_register_read |
| 0x004B8C70 | proc | emitted_local_manual | 35 | 28 | 8 | direct_call_unsupported |
| 0x004B8CD0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004B8D00 | proc | emitted_local_manual | 26 | 20 | 7 | undefined_value |
| 0x004B8D50 | proc | emitted_local_manual | 35 | 27 | 11 | direct_call_unsupported |
| 0x004B8DC0 | proc | emitted_local_manual | 14 | 13 | 1 | shift_variable |
| 0x004B8DF0 | proc | emitted_local_manual | 12 | 11 | 1 | shift_variable |
| 0x004B8E20 | proc | emitted_local_manual | 71 | 54 | 19 | direct_call_unsupported |
| 0x004B8EF0 | proc | emitted_local_manual | 71 | 54 | 19 | direct_call_unsupported |
| 0x004B8FC0 | proc | emitted_local_manual | 57 | 47 | 11 | direct_call_unsupported |
| 0x004B9090 | proc | manual_function | 132 | 0 | 0 | frame_register_read |
| 0x004B9210 | proc | emitted_local_manual | 20 | 16 | 4 | indirect_call |
| 0x004B9240 | proc | emitted_local_manual | 45 | 37 | 9 | indirect_call |
| 0x004B92F0 | proc | emitted_local_manual | 231 | 188 | 46 | direct_call_unsupported |
| 0x004BA310 | proc | emitted_local_manual | 237 | 197 | 42 | indirect_call |
| 0x004BA6B0 | proc | emitted_local_manual | 137 | 97 | 40 | direct_call_unsupported |
| 0x004BA890 | proc | manual_function | 929 | 0 | 0 | frame_register_read |
| 0x004BB620 | proc | emitted_local_manual | 31 | 29 | 2 | direct_call_unsupported |
| 0x004BB670 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004BB6A0 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x004BB6C0 | proc | emitted_local_manual | 28 | 25 | 3 | indirect_call |
| 0x004BB700 | proc | emitted_local_manual | 44 | 41 | 3 | direct_call_unsupported |
| 0x004BB7C0 | proc | emitted_local_manual | 22 | 19 | 3 | direct_call_unsupported |
| 0x004BB810 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004BB840 | proc | emitted_local_manual | 114 | 97 | 19 | direct_call_unsupported |
| 0x004BB9F0 | proc | emitted_local_manual | 24 | 21 | 4 | pop_without_push |
| 0x004BBA40 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x004BBA90 | proc | emitted_auto | 5 | 5 | 0 | - |
| 0x004BBAB0 | proc | emitted_local_manual | 125 | 114 | 13 | direct_call_unsupported |
| 0x004BBC30 | proc | emitted_local_manual | 26 | 25 | 1 | direct_call_unsupported |
| 0x004BBC90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BBCC0 | proc | emitted_local_manual | 23 | 17 | 8 | pop_without_push |
| 0x004BBD10 | proc | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x004BBD80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004BBD90 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004BBDA0 | proc | emitted_local_manual | 13 | 8 | 6 | op_unsupported |
| 0x004BBDD0 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004BBDF0 | proc | emitted_local_manual | 45 | 33 | 13 | direct_call_unsupported |
| 0x004BBE80 | proc | emitted_local_manual | 32 | 27 | 5 | direct_call_unsupported |
| 0x004BBEF0 | proc | emitted_local_manual | 174 | 129 | 45 | direct_call_unsupported |
| 0x004BC120 | proc | manual_function | 86 | 0 | 0 | frame_register_read |
| 0x004BC280 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BC2A2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2A8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2AE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2B4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2BA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2C0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2C6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2CC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2D2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2D8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2DE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2E4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2EA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2F0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2F6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC2FC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC302 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC308 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC30E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC314 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC31A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC320 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC326 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC32C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC332 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004BC340 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004BC350 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004BC360 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004BC380 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004BC3A0 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004BC3B0 | proc | emitted_local_manual | 16 | 12 | 5 | direct_call_unsupported |
| 0x004BC3E0 | proc | emitted_local_manual | 65 | 52 | 13 | direct_call_unsupported |
| 0x004BC490 | proc | emitted_local_manual | 44 | 34 | 10 | direct_call_unsupported |
| 0x004BC500 | proc | emitted_local_manual | 24 | 14 | 10 | fp_or_vector |
| 0x004BC550 | proc | emitted_local_manual | 61 | 33 | 28 | fp_or_vector |
| 0x004BC6F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BC720 | proc | emitted_local_manual | 132 | 114 | 18 | direct_call_unsupported |
| 0x004BC840 | proc | emitted_local_manual | 75 | 63 | 12 | indirect_call |
| 0x004BC8F0 | proc | emitted_local_manual | 42 | 39 | 3 | pop_without_push |
| 0x004BC950 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004BC9C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BC9F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BCA20 | proc | emitted_local_manual | 127 | 113 | 16 | direct_call_unsupported |
| 0x004BCB50 | proc | emitted_local_manual | 123 | 108 | 18 | direct_call_unsupported |
| 0x004BCCA0 | proc | emitted_local_manual | 70 | 59 | 14 | pop_without_push |
| 0x004BCD40 | proc | emitted_local_manual | 56 | 48 | 11 | pop_without_push |
| 0x004BCDC0 | proc | emitted_local_manual | 38 | 28 | 10 | direct_call_unsupported |
| 0x004BCE90 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004BCEA0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004BCEB0 | proc | emitted_local_manual | 57 | 47 | 10 | direct_call_unsupported |
| 0x004BCF30 | proc | emitted_local_manual | 48 | 34 | 14 | direct_call_unsupported |
| 0x004BCFB0 | proc | emitted_local_manual | 43 | 35 | 8 | direct_call_unsupported |
| 0x004BD020 | proc | emitted_local_manual | 7 | 6 | 2 | indirect_jump |
| 0x004BD060 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x004BD070 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004BD080 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_jump |
| 0x004BD090 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004BD0A0 | proc | emitted_local_manual | 78 | 65 | 13 | direct_call_unsupported |
| 0x004BD150 | proc | emitted_local_manual | 17 | 8 | 9 | fp_or_vector |
| 0x004BD180 | proc | emitted_local_manual | 16 | 14 | 3 | arg_address_taken |
| 0x004BD1B0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BD1E0 | proc | emitted_local_manual | 72 | 60 | 12 | direct_call_unsupported |
| 0x004BD280 | proc | emitted_local_manual | 53 | 44 | 9 | direct_call_unsupported |
| 0x004BD310 | proc | emitted_local_manual | 42 | 37 | 5 | direct_call_unsupported |
| 0x004BD390 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004BD3A0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004BD3B0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004BD3C0 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004BD3E0 | proc | emitted_local_manual | 45 | 22 | 24 | fp_or_vector |
| 0x004BD460 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BD490 | proc | emitted_local_manual | 22 | 13 | 9 | fp_or_vector |
| 0x004BD4D0 | proc | emitted_local_manual | 57 | 40 | 18 | direct_call_unsupported |
| 0x004BD560 | proc | emitted_local_manual | 140 | 100 | 42 | direct_call_unsupported |
| 0x004BD6F0 | proc | emitted_local_manual | 46 | 39 | 9 | direct_call_unsupported |
| 0x004BD770 | proc | emitted_local_manual | 42 | 35 | 9 | direct_call_unsupported |
| 0x004BD7E0 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004BD7F0 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004BD860 | proc | emitted_local_manual | 29 | 25 | 4 | direct_call_unsupported |
| 0x004BD8C0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BD8F0 | proc | emitted_local_manual | 37 | 28 | 13 | undefined_value |
| 0x004BD950 | proc | emitted_local_manual | 135 | 115 | 20 | direct_call_unsupported |
| 0x004BDA80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004BDA90 | proc | emitted_local_manual | 75 | 63 | 12 | indirect_call |
| 0x004BDB40 | proc | emitted_local_manual | 328 | 208 | 125 | fp_or_vector |
| 0x004BDED0 | proc | emitted_local_manual | 56 | 45 | 11 | arg_address_taken |
| 0x004BDF50 | proc | emitted_local_manual | 47 | 41 | 6 | arg_address_taken |
| 0x004BDFD0 | proc | emitted_local_manual | 104 | 92 | 12 | direct_call_unsupported |
| 0x004BE0C0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004BE130 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004BE1A0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x004BE200 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BE230 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BE260 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BE290 | proc | emitted_local_manual | 56 | 48 | 8 | direct_call_unsupported |
| 0x004BE320 | proc | emitted_local_manual | 49 | 39 | 10 | direct_call_unsupported |
| 0x004BE390 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BE3C0 | proc | emitted_local_manual | 58 | 50 | 8 | arg_address_taken |
| 0x004BE460 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BE490 | proc | manual_function | 761 | 0 | 0 | frame_register_read |
| 0x004BECD0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004BECE0 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004BECF0 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_jump |
| 0x004BED00 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004BED30 | proc | emitted_local_manual | 20 | 18 | 2 | direct_call_unsupported |
| 0x004BED60 | proc | emitted_local_manual | 20 | 18 | 2 | direct_call_unsupported |
| 0x004BED90 | proc | emitted_local_manual | 16 | 15 | 1 | indirect_call |
| 0x004BEDC0 | proc | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x004BEDE0 | proc | emitted_local_manual | 173 | 149 | 24 | direct_call_unsupported |
| 0x004BF020 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004BF060 | proc | emitted_local_manual | 33 | 29 | 4 | direct_call_unsupported |
| 0x004BF0D0 | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004BF0F0 | proc | emitted_local_manual | 24 | 18 | 8 | pop_without_push |
| 0x004BF130 | proc | emitted_local_manual | 32 | 28 | 5 | pop_without_push |
| 0x004BF180 | proc | emitted_local_manual | 39 | 37 | 3 | pop_without_push |
| 0x004BF1D0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BF200 | proc | emitted_local_manual | 65 | 59 | 7 | direct_call_unsupported |
| 0x004BF2C0 | proc | emitted_local_manual | 55 | 50 | 5 | direct_call_unsupported |
| 0x004BF360 | proc | emitted_local_manual | 58 | 52 | 6 | direct_call_unsupported |
| 0x004BF410 | proc | emitted_local_manual | 55 | 49 | 6 | direct_call_unsupported |
| 0x004BF4B0 | proc | emitted_local_manual | 39 | 31 | 10 | direct_call_unsupported |
| 0x004BF510 | proc | emitted_local_manual | 51 | 47 | 5 | direct_call_unsupported |
| 0x004BF590 | proc | emitted_local_manual | 40 | 37 | 3 | direct_call_unsupported |
| 0x004BF600 | proc | emitted_local_manual | 39 | 35 | 4 | direct_call_unsupported |
| 0x004BF680 | proc | emitted_local_manual | 115 | 90 | 25 | direct_call_unsupported |
| 0x004BF7A0 | proc | emitted_local_manual | 121 | 96 | 25 | direct_call_unsupported |
| 0x004BF8D0 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004BF8F0 | proc | emitted_local_manual | 26 | 19 | 8 | direct_call_unsupported |
| 0x004BF940 | proc | emitted_local_manual | 31 | 28 | 3 | direct_call_unsupported |
| 0x004BF9B0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004BF9E0 | proc | emitted_local_manual | 23 | 22 | 1 | direct_call_unsupported |
| 0x004BFA20 | proc | emitted_local_manual | 80 | 71 | 9 | direct_call_unsupported |
| 0x004BFAD0 | proc | emitted_local_manual | 21 | 19 | 3 | direct_call_unsupported |
| 0x004BFB10 | proc | emitted_local_manual | 128 | 112 | 18 | op_unsupported |
| 0x004BFC50 | proc | emitted_local_manual | 37 | 29 | 10 | pop_without_push |
| 0x004BFCA0 | proc | emitted_local_manual | 11 | 7 | 4 | direct_call_unsupported |
| 0x004BFCC0 | proc | emitted_local_manual | 37 | 29 | 8 | direct_call_unsupported |
| 0x004BFD20 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BFD50 | proc | emitted_local_manual | 27 | 21 | 6 | arg_address_taken |
| 0x004BFDA0 | proc | emitted_local_manual | 31 | 22 | 9 | arg_address_taken |
| 0x004BFE00 | proc | emitted_local_manual | 40 | 30 | 10 | direct_call_unsupported |
| 0x004BFE80 | proc | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x004BFED0 | proc | emitted_local_manual | 36 | 32 | 4 | direct_call_unsupported |
| 0x004BFF40 | proc | emitted_local_manual | 26 | 22 | 4 | flag_cross_block |
| 0x004BFF80 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004BFFB0 | proc | emitted_local_manual | 13 | 8 | 5 | fp_or_vector |
| 0x004BFFE0 | proc | emitted_local_manual | 4 | 1 | 3 | fp_or_vector |
| 0x004BFFF0 | proc | emitted_local_manual | 128 | 94 | 42 | fp_or_vector |
| 0x004C0140 | proc | emitted_local_manual | 17 | 11 | 6 | direct_call_unsupported |
| 0x004C0170 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004C0180 | proc | emitted_local_manual | 21 | 15 | 6 | arg_address_taken |
| 0x004C01B0 | proc | emitted_local_manual | 5 | 4 | 1 | fp_or_vector |
| 0x004C01C0 | collapsed | emitted_local_manual | 5 | 4 | 1 | undefined_value |
| 0x004C01D0 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004C01E0 | proc | emitted_local_manual | 6 | 5 | 1 | indirect_call |
| 0x004C0200 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004C0210 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C0220 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004C0230 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C0240 | proc | emitted_local_manual | 19 | 17 | 4 | undefined_value |
| 0x004C0280 | proc | emitted_local_manual | 8 | 6 | 2 | op_unsupported |
| 0x004C02A0 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C02B0 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C02C0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C02F0 | proc | emitted_local_manual | 50 | 40 | 10 | direct_call_unsupported |
| 0x004C0360 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x004C03D0 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004C0400 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004C0410 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004C0420 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C0430 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C0460 | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004C0470 | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004C0490 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C04C0 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004C04F0 | proc | emitted_local_manual | 44 | 37 | 9 | indirect_call |
| 0x004C0570 | proc | emitted_local_manual | 31 | 23 | 11 | pop_without_push |
| 0x004C05C0 | proc | emitted_local_manual | 198 | 168 | 30 | direct_call_unsupported |
| 0x004C07A0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x004C0800 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C0830 | proc | emitted_local_manual | 62 | 54 | 10 | direct_call_unsupported |
| 0x004C08C0 | proc | emitted_local_manual | 82 | 70 | 12 | direct_call_unsupported |
| 0x004C0980 | proc | emitted_local_manual | 3 | 2 | 1 | direct_call_unsupported |
| 0x004C0990 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004C09A0 | proc | emitted_local_manual | 67 | 61 | 6 | direct_call_unsupported |
| 0x004C0A60 | proc | emitted_local_manual | 67 | 61 | 6 | direct_call_unsupported |
| 0x004C0B20 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C0B90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C0BC0 | proc | emitted_local_manual | 60 | 52 | 8 | direct_call_unsupported |
| 0x004C0C50 | proc | emitted_local_manual | 39 | 31 | 8 | direct_call_unsupported |
| 0x004C0CB0 | proc | emitted_local_manual | 58 | 40 | 18 | arg_address_taken |
| 0x004C0D50 | proc | emitted_local_manual | 33 | 25 | 8 | arg_address_taken |
| 0x004C0DC0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C0DF0 | proc | emitted_local_manual | 45 | 41 | 5 | fp_or_vector |
| 0x004C0E80 | proc | emitted_local_manual | 65 | 61 | 5 | fp_or_vector |
| 0x004C0F50 | proc | emitted_local_manual | 45 | 44 | 2 | direct_call_unsupported |
| 0x004C0FE0 | proc | emitted_local_manual | 10 | 9 | 2 | direct_call_unsupported |
| 0x004C1000 | proc | emitted_local_manual | 162 | 130 | 32 | direct_call_unsupported |
| 0x004C1190 | proc | emitted_local_manual | 16 | 12 | 5 | op_unsupported |
| 0x004C11C0 | proc | emitted_local_manual | 51 | 45 | 6 | direct_call_unsupported |
| 0x004C1270 | proc | emitted_local_manual | 111 | 91 | 20 | direct_call_unsupported |
| 0x004C13A0 | proc | emitted_local_manual | 118 | 93 | 25 | direct_call_unsupported |
| 0x004C14E0 | proc | emitted_local_manual | 154 | 130 | 24 | direct_call_unsupported |
| 0x004C1660 | proc | emitted_local_manual | 139 | 113 | 26 | direct_call_unsupported |
| 0x004C17A0 | proc | emitted_local_manual | 78 | 64 | 14 | direct_call_unsupported |
| 0x004C1870 | proc | emitted_local_manual | 7 | 4 | 3 | direct_call_unsupported |
| 0x004C1890 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004C18A0 | proc | emitted_local_manual | 82 | 69 | 13 | direct_call_unsupported |
| 0x004C1970 | proc | emitted_local_manual | 19 | 13 | 6 | direct_call_unsupported |
| 0x004C19B0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C19E0 | proc | emitted_local_manual | 190 | 162 | 28 | indirect_call |
| 0x004C1C10 | proc | emitted_local_manual | 17 | 16 | 1 | indirect_call |
| 0x004C1C30 | proc | emitted_local_manual | 17 | 16 | 1 | indirect_call |
| 0x004C1C50 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C1C80 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C1CB0 | proc | emitted_local_manual | 70 | 62 | 10 | direct_call_unsupported |
| 0x004C1D60 | proc | emitted_local_manual | 54 | 46 | 10 | direct_call_unsupported |
| 0x004C1DE0 | proc | emitted_local_manual | 37 | 28 | 13 | undefined_value |
| 0x004C1E40 | proc | emitted_local_manual | 23 | 16 | 9 | flag_producer_unsupported |
| 0x004C1E80 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x004C1EA0 | proc | emitted_local_manual | 617 | 423 | 196 | fp_or_vector |
| 0x004C25C0 | proc | emitted_local_manual | 64 | 55 | 9 | direct_call_unsupported |
| 0x004C2660 | proc | emitted_local_manual | 50 | 45 | 5 | direct_call_unsupported |
| 0x004C2700 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C2770 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x004C27D0 | proc | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x004C2830 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C28A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C28D0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C2900 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C2930 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C2960 | proc | emitted_local_manual | 122 | 104 | 18 | direct_call_unsupported |
| 0x004C2AC0 | proc | emitted_local_manual | 62 | 52 | 14 | pop_without_push |
| 0x004C2B70 | proc | emitted_local_manual | 28 | 27 | 2 | direct_call_unsupported |
| 0x004C2BB0 | proc | emitted_local_manual | 42 | 35 | 8 | pop_without_push |
| 0x004C2C10 | proc | emitted_local_manual | 42 | 35 | 8 | pop_without_push |
| 0x004C2C70 | proc | emitted_local_manual | 206 | 174 | 32 | direct_call_unsupported |
| 0x004C2EA0 | proc | emitted_local_manual | 84 | 76 | 9 | indirect_call |
| 0x004C2F90 | proc | emitted_local_manual | 84 | 74 | 10 | direct_call_unsupported |
| 0x004C3060 | proc | emitted_local_manual | 127 | 108 | 19 | direct_call_unsupported |
| 0x004C31A0 | proc | emitted_local_manual | 93 | 74 | 19 | direct_call_unsupported |
| 0x004C3290 | proc | emitted_local_manual | 633 | 431 | 204 | fp_or_vector |
| 0x004C39E0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C3A10 | proc | emitted_local_manual | 44 | 31 | 13 | arg_address_taken |
| 0x004C3A90 | proc | emitted_local_manual | 50 | 42 | 9 | direct_call_unsupported |
| 0x004C3B00 | proc | emitted_local_manual | 53 | 45 | 10 | direct_call_unsupported |
| 0x004C3B80 | proc | emitted_local_manual | 635 | 571 | 64 | direct_call_unsupported |
| 0x004C4170 | proc | emitted_local_manual | 165 | 136 | 31 | indirect_call |
| 0x004C42E0 | proc | emitted_local_manual | 26 | 19 | 10 | pop_without_push |
| 0x004C4320 | proc | emitted_local_manual | 67 | 57 | 10 | pop_without_push |
| 0x004C43D0 | proc | emitted_local_manual | 48 | 26 | 24 | fp_or_vector |
| 0x004C4440 | proc | emitted_local_manual | 14 | 12 | 3 | fp_or_vector |
| 0x004C4470 | proc | emitted_local_manual | 23 | 20 | 4 | flag_producer_unsupported |
| 0x004C44B0 | proc | emitted_local_manual | 23 | 20 | 4 | flag_producer_unsupported |
| 0x004C44F0 | proc | emitted_local_manual | 23 | 20 | 4 | flag_producer_unsupported |
| 0x004C4530 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C45A0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4610 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4680 | proc | emitted_local_manual | 88 | 73 | 15 | pop_without_push |
| 0x004C4760 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C47D0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4840 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C48B0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4920 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4990 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C4A00 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4A30 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4A60 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4A90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4AC0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4AF0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4B20 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4B50 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4B80 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C4BB0 | proc | emitted_local_manual | 49 | 42 | 7 | indirect_call |
| 0x004C4C40 | proc | emitted_local_manual | 227 | 206 | 22 | direct_call_unsupported |
| 0x004C4E90 | proc | emitted_local_manual | 116 | 100 | 16 | fp_or_vector |
| 0x004C4FD0 | proc | emitted_local_manual | 28 | 18 | 11 | fp_or_vector |
| 0x004C5020 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C5050 | proc | emitted_local_manual | 392 | 336 | 56 | direct_call_unsupported |
| 0x004C54A0 | proc | emitted_local_manual | 41 | 33 | 8 | direct_call_unsupported |
| 0x004C5510 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C5580 | proc | emitted_local_manual | 47 | 37 | 10 | direct_call_unsupported |
| 0x004C55F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C5620 | proc | emitted_local_manual | 28 | 22 | 9 | undefined_value |
| 0x004C5670 | proc | emitted_local_manual | 154 | 135 | 19 | direct_call_unsupported |
| 0x004C5800 | proc | emitted_local_manual | 175 | 158 | 17 | direct_call_unsupported |
| 0x004C59D0 | proc | emitted_local_manual | 15 | 5 | 10 | fp_or_vector |
| 0x004C5A00 | proc | emitted_local_manual | 81 | 22 | 59 | fp_or_vector |
| 0x004C5AC0 | collapsed | emitted_auto | 6 | 6 | 0 | - |
| 0x004C5AD0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004C5AE0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C5B10 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C5B80 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C5BB0 | proc | emitted_local_manual | 115 | 89 | 26 | fp_or_vector |
| 0x004C5CE0 | proc | emitted_local_manual | 29 | 25 | 4 | direct_call_unsupported |
| 0x004C5D40 | proc | emitted_local_manual | 26 | 18 | 8 | fp_or_vector |
| 0x004C5D90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C5DC0 | proc | emitted_local_manual | 131 | 113 | 18 | direct_call_unsupported |
| 0x004C5EE0 | proc | emitted_local_manual | 94 | 80 | 14 | indirect_call |
| 0x004C5FC0 | proc | emitted_local_manual | 90 | 79 | 12 | direct_call_unsupported |
| 0x004C6080 | proc | emitted_local_manual | 39 | 34 | 5 | direct_call_unsupported |
| 0x004C60F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C6120 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C6190 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C6200 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C6270 | proc | emitted_local_manual | 35 | 30 | 5 | direct_call_unsupported |
| 0x004C62E0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C6310 | proc | emitted_local_manual | 28 | 22 | 9 | undefined_value |
| 0x004C6360 | proc | emitted_local_manual | 131 | 118 | 13 | direct_call_unsupported |
| 0x004C64F0 | proc | emitted_local_manual | 131 | 118 | 13 | direct_call_unsupported |
| 0x004C6680 | proc | emitted_local_manual | 152 | 141 | 11 | direct_call_unsupported |
| 0x004C6850 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C68C0 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C6930 | proc | emitted_local_manual | 35 | 30 | 5 | direct_call_unsupported |
| 0x004C69A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C69D0 | proc | emitted_local_manual | 28 | 22 | 9 | undefined_value |
| 0x004C6A20 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C6A90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C6AC0 | proc | emitted_local_manual | 131 | 118 | 13 | direct_call_unsupported |
| 0x004C6C50 | proc | emitted_local_manual | 152 | 141 | 11 | direct_call_unsupported |
| 0x004C6E20 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004C6E30 | proc | emitted_local_manual | 31 | 24 | 8 | direct_call_unsupported |
| 0x004C6E90 | proc | emitted_local_manual | 67 | 61 | 6 | direct_call_unsupported |
| 0x004C6F50 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004C6F70 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004C6F90 | proc | emitted_local_manual | 8 | 7 | 1 | unknown_target |
| 0x004C6FB0 | proc | emitted_local_manual | 8 | 7 | 1 | unknown_target |
| 0x004C6FD0 | proc | emitted_local_manual | 8 | 7 | 1 | unknown_target |
| 0x004C6FF0 | proc | emitted_local_manual | 8 | 7 | 1 | unknown_target |
| 0x004C7010 | proc | emitted_local_manual | 16 | 14 | 4 | undefined_value |
| 0x004C7030 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C70A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C70D0 | proc | emitted_local_manual | 88 | 73 | 15 | direct_call_unsupported |
| 0x004C71B0 | proc | emitted_local_manual | 44 | 34 | 10 | direct_call_unsupported |
| 0x004C7220 | proc | manual_function | 251 | 0 | 0 | unsupported_control_flow |
| 0x004C7870 | proc | emitted_local_manual | 445 | 384 | 61 | direct_call_unsupported |
| 0x004C8190 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C81C0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004C81D0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C8200 | proc | emitted_local_manual | 18 | 15 | 3 | direct_call_unsupported |
| 0x004C8240 | proc | emitted_local_manual | 71 | 59 | 12 | direct_call_unsupported |
| 0x004C8300 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004C8320 | proc | emitted_local_manual | 238 | 161 | 81 | fp_or_vector |
| 0x004C85A0 | proc | emitted_local_manual | 53 | 42 | 11 | pop_without_push |
| 0x004C8620 | proc | emitted_local_manual | 135 | 111 | 26 | pop_without_push |
| 0x004C8770 | proc | emitted_local_manual | 23 | 21 | 2 | indirect_call |
| 0x004C87B0 | proc | emitted_local_manual | 106 | 85 | 25 | fp_or_vector |
| 0x004C88B0 | proc | emitted_local_manual | 40 | 29 | 13 | fp_or_vector |
| 0x004C8920 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004C8940 | proc | emitted_local_manual | 15 | 13 | 3 | arg_address_taken |
| 0x004C8970 | proc | emitted_local_manual | 77 | 65 | 12 | direct_call_unsupported |
| 0x004C8A30 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C8A60 | proc | emitted_local_manual | 115 | 98 | 17 | direct_call_unsupported |
| 0x004C8BC0 | proc | emitted_local_manual | 101 | 76 | 28 | direct_call_unsupported |
| 0x004C8CD0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C8D00 | proc | emitted_local_manual | 28 | 10 | 18 | fp_or_vector |
| 0x004C8D40 | proc | emitted_local_manual | 26 | 22 | 6 | undefined_value |
| 0x004C8D70 | proc | emitted_local_manual | 137 | 89 | 51 | fp_or_vector |
| 0x004C8EE0 | proc | emitted_local_manual | 142 | 109 | 33 | arg_address_taken |
| 0x004C9050 | proc | emitted_local_manual | 7 | 4 | 3 | direct_call_unsupported |
| 0x004C9070 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004C9080 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004C90B0 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004C90C0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004C90D0 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004C90F0 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004C9110 | proc | emitted_local_manual | 15 | 11 | 5 | direct_call_unsupported |
| 0x004C9140 | proc | emitted_local_manual | 54 | 50 | 4 | direct_call_unsupported |
| 0x004C91D0 | proc | emitted_local_manual | 100 | 85 | 18 | direct_call_unsupported |
| 0x004C92D0 | proc | emitted_auto | 23 | 23 | 0 | - |
| 0x004C9310 | proc | emitted_local_manual | 34 | 26 | 12 | undefined_value |
| 0x004C9370 | proc | emitted_local_manual | 85 | 70 | 15 | direct_call_unsupported |
| 0x004C9470 | proc | emitted_local_manual | 37 | 29 | 8 | direct_call_unsupported |
| 0x004C94D0 | proc | emitted_local_manual | 51 | 48 | 4 | direct_call_unsupported |
| 0x004C9550 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C9580 | proc | emitted_local_manual | 84 | 74 | 10 | direct_call_unsupported |
| 0x004C9650 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004C9680 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004C9690 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C9700 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004C9770 | proc | emitted_local_manual | 35 | 30 | 5 | direct_call_unsupported |
| 0x004C97E0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C9810 | proc | emitted_local_manual | 29 | 23 | 9 | undefined_value |
| 0x004C9870 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004C98E0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C9910 | proc | emitted_local_manual | 131 | 118 | 13 | direct_call_unsupported |
| 0x004C9AA0 | proc | emitted_local_manual | 152 | 141 | 11 | direct_call_unsupported |
| 0x004C9C70 | proc | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x004C9CA0 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004C9CB0 | proc | emitted_local_manual | 57 | 47 | 10 | indirect_call |
| 0x004C9D40 | proc | emitted_local_manual | 36 | 27 | 9 | pop_without_push |
| 0x004C9D90 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004C9DA0 | proc | emitted_local_manual | 28 | 24 | 5 | flag_producer_unsupported |
| 0x004C9DF0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004C9E20 | proc | emitted_local_manual | 56 | 45 | 11 | direct_call_unsupported |
| 0x004C9EC0 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004C9EF0 | proc | emitted_local_manual | 37 | 31 | 6 | direct_call_unsupported |
| 0x004C9F50 | proc | emitted_local_manual | 62 | 51 | 11 | direct_call_unsupported |
| 0x004C9FE0 | proc | emitted_local_manual | 82 | 73 | 9 | indirect_call |
| 0x004CA0C0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA0F0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CA120 | proc | emitted_local_manual | 7 | 4 | 3 | direct_call_unsupported |
| 0x004CA140 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004CA150 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA180 | proc | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x004CA1A0 | proc | emitted_local_manual | 59 | 53 | 6 | indirect_call |
| 0x004CA250 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CA280 | proc | emitted_local_manual | 122 | 93 | 29 | direct_call_unsupported |
| 0x004CA5A0 | proc | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x004CA5D0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA600 | proc | emitted_local_manual | 18 | 17 | 1 | direct_call_unsupported |
| 0x004CA630 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA660 | proc | emitted_local_manual | 89 | 40 | 49 | fp_or_vector |
| 0x004CA770 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA7A0 | proc | emitted_local_manual | 24 | 10 | 14 | fp_or_vector |
| 0x004CA7F0 | proc | emitted_local_manual | 14 | 9 | 5 | fp_or_vector |
| 0x004CA820 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA850 | proc | emitted_local_manual | 18 | 9 | 9 | fp_or_vector |
| 0x004CA880 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA8B0 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004CA8D0 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA900 | proc | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x004CA930 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CA960 | proc | emitted_local_manual | 15 | 12 | 3 | fp_or_vector |
| 0x004CA990 | proc | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x004CA9B0 | proc | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x004CA9D0 | proc | emitted_local_manual | 59 | 53 | 6 | indirect_call |
| 0x004CAA80 | proc | emitted_local_manual | 56 | 45 | 13 | pop_without_push |
| 0x004CAB10 | proc | emitted_local_manual | 202 | 123 | 79 | fp_or_vector |
| 0x004CAD20 | proc | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004CAD40 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004CAD50 | proc | emitted_local_manual | 133 | 106 | 27 | fp_or_vector |
| 0x004CAED0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CAF00 | proc | emitted_local_manual | 27 | 17 | 10 | fp_or_vector |
| 0x004CAF40 | proc | emitted_local_manual | 556 | 341 | 216 | fp_or_vector |
| 0x004CB570 | proc | emitted_local_manual | 493 | 229 | 265 | fp_or_vector |
| 0x004CBA60 | proc | emitted_local_manual | 836 | 413 | 424 | fp_or_vector |
| 0x004CC2D0 | proc | emitted_local_manual | 8 | 7 | 1 | op_unsupported |
| 0x004CC2E0 | proc | emitted_local_manual | 123 | 90 | 36 | pop_without_push |
| 0x004CC410 | proc | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x004CC430 | proc | emitted_local_manual | 18 | 17 | 1 | op_unsupported |
| 0x004CC460 | proc | emitted_local_manual | 47 | 41 | 6 | op_unsupported |
| 0x004CC4E0 | proc | emitted_local_manual | 44 | 37 | 9 | pop_without_push |
| 0x004CC560 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x004CC580 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x004CC5A0 | proc | emitted_local_manual | 63 | 48 | 17 | pop_without_push |
| 0x004CC650 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x004CC670 | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004CC6A0 | proc | emitted_local_manual | 31 | 25 | 6 | direct_call_unsupported |
| 0x004CC6F0 | proc | emitted_local_manual | 83 | 74 | 9 | indirect_call |
| 0x004CC7D0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CC800 | proc | emitted_local_manual | 7 | 4 | 3 | direct_call_unsupported |
| 0x004CC820 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CC850 | proc | emitted_local_manual | 38 | 28 | 11 | direct_call_unsupported |
| 0x004CC8C0 | proc | emitted_local_manual | 17 | 7 | 10 | fp_or_vector |
| 0x004CC8F0 | proc | emitted_local_manual | 19 | 8 | 11 | fp_or_vector |
| 0x004CC930 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CC960 | proc | emitted_local_manual | 57 | 42 | 16 | direct_call_unsupported |
| 0x004CCA20 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004CCA30 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CCA60 | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x004CCA80 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004CCA90 | proc | emitted_local_manual | 51 | 42 | 9 | direct_call_unsupported |
| 0x004CCB10 | proc | emitted_local_manual | 32 | 25 | 7 | direct_call_unsupported |
| 0x004CCB60 | proc | emitted_local_manual | 109 | 94 | 15 | direct_call_unsupported |
| 0x004CCC60 | proc | emitted_local_manual | 88 | 33 | 61 | fp_or_vector |
| 0x004CCD40 | proc | emitted_local_manual | 158 | 70 | 88 | fp_or_vector |
| 0x004CCEC0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CCEF0 | proc | emitted_local_manual | 75 | 64 | 11 | indirect_call |
| 0x004CCFB0 | proc | emitted_local_manual | 1103 | 392 | 712 | fp_or_vector |
| 0x004CDB40 | proc | emitted_local_manual | 168 | 115 | 55 | fp_or_vector |
| 0x004CDD00 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CDD30 | proc | emitted_local_manual | 16 | 11 | 5 | fp_or_vector |
| 0x004CDD70 | proc | emitted_local_manual | 31 | 27 | 4 | direct_call_unsupported |
| 0x004CDDD0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CDE00 | proc | emitted_local_manual | 31 | 24 | 7 | direct_call_unsupported |
| 0x004CDE50 | proc | emitted_local_manual | 35 | 30 | 5 | direct_call_unsupported |
| 0x004CDEC0 | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004CDEE0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004CDEF0 | proc | emitted_local_manual | 88 | 76 | 12 | direct_call_unsupported |
| 0x004CDFD0 | proc | emitted_local_manual | 48 | 38 | 11 | direct_call_unsupported |
| 0x004CE040 | proc | emitted_local_manual | 1200 | 152 | 1051 | fp_or_vector |
| 0x004CED10 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CED40 | proc | emitted_local_manual | 62 | 55 | 7 | direct_call_unsupported |
| 0x004CEDF0 | proc | emitted_local_manual | 44 | 35 | 9 | direct_call_unsupported |
| 0x004CEE70 | proc | emitted_local_manual | 93 | 76 | 20 | fp_or_vector |
| 0x004CEF60 | proc | emitted_local_manual | 25 | 24 | 1 | direct_call_unsupported |
| 0x004CEFA0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004CEFD0 | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004CF000 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004CF010 | proc | emitted_local_manual | 25 | 20 | 5 | direct_call_unsupported |
| 0x004CF050 | proc | emitted_local_manual | 23 | 19 | 4 | fp_or_vector |
| 0x004CF090 | proc | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x004CF0C0 | proc | emitted_local_manual | 18 | 14 | 5 | direct_call_unsupported |
| 0x004CF0F0 | proc | emitted_local_manual | 18 | 13 | 5 | fp_or_vector |
| 0x004CF130 | proc | emitted_local_manual | 41 | 13 | 28 | fp_or_vector |
| 0x004CF190 | proc | emitted_local_manual | 17 | 8 | 9 | fp_or_vector |
| 0x004CF1BC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1C2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1C8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1CE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1D4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1DA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1E0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1E6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1EC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1F2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1F8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF1FE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF204 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF20A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF210 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x004CF250 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x004CF270 | proc | emitted_local_manual | 19 | 14 | 8 | undefined_value |
| 0x004CF2B0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004CF2D0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004CF2F0 | proc | emitted_local_manual | 27 | 25 | 5 | undefined_value |
| 0x004CF330 | proc | emitted_local_manual | 50 | 42 | 10 | pop_without_push |
| 0x004CF3A0 | proc | emitted_local_manual | 40 | 39 | 1 | direct_call_unsupported |
| 0x004CF410 | proc | emitted_local_manual | 32 | 26 | 6 | direct_call_unsupported |
| 0x004CF460 | proc | emitted_local_manual | 57 | 45 | 13 | direct_call_unsupported |
| 0x004CF4D0 | proc | emitted_local_manual | 4 | 3 | 1 | direct_call_unsupported |
| 0x004CF4E0 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004CF500 | collapsed | emitted_local_manual | 12 | 8 | 4 | indirect_call |
| 0x004CF510 | proc | emitted_local_manual | 28 | 21 | 9 | pop_without_push |
| 0x004CF550 | proc | emitted_local_manual | 34 | 28 | 8 | pop_without_push |
| 0x004CF5A0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004CF5C0 | proc | emitted_local_manual | 290 | 226 | 66 | op_unsupported |
| 0x004CF860 | proc | emitted_local_manual | 38 | 33 | 7 | direct_call_unsupported |
| 0x004CF8C0 | proc | emitted_local_manual | 178 | 142 | 40 | indirect_call |
| 0x004CFAB0 | proc | emitted_local_manual | 32 | 27 | 5 | direct_call_unsupported |
| 0x004CFB20 | proc | emitted_local_manual | 23 | 21 | 2 | direct_call_unsupported |
| 0x004CFB80 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x004CFBA0 | proc | emitted_local_manual | 86 | 76 | 10 | direct_call_unsupported |
| 0x004CFC70 | proc | emitted_local_manual | 47 | 38 | 9 | direct_call_unsupported |
| 0x004CFCF0 | proc | emitted_auto | 20 | 20 | 0 | - |
| 0x004CFD30 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x004CFD60 | proc | emitted_local_manual | 47 | 41 | 6 | indirect_call |
| 0x004CFDE0 | proc | emitted_local_manual | 54 | 47 | 7 | indirect_call |
| 0x004CFE70 | proc | emitted_local_manual | 66 | 59 | 7 | indirect_call |
| 0x004CFF20 | proc | emitted_local_manual | 87 | 72 | 15 | indirect_call |
| 0x004CFFF0 | proc | emitted_local_manual | 117 | 98 | 19 | indirect_call |
| 0x004D0110 | proc | emitted_local_manual | 29 | 26 | 4 | indirect_call |
| 0x004D0150 | proc | emitted_local_manual | 102 | 84 | 18 | indirect_call |
| 0x004D0250 | proc | emitted_local_manual | 36 | 32 | 5 | direct_call_unsupported |
| 0x004D02B0 | proc | emitted_local_manual | 86 | 74 | 12 | direct_call_unsupported |
| 0x004D0390 | proc | emitted_local_manual | 26 | 24 | 3 | indirect_call |
| 0x004D03D0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D03E0 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004D03F0 | proc | emitted_local_manual | 43 | 35 | 8 | direct_call_unsupported |
| 0x004D0460 | proc | emitted_local_manual | 38 | 33 | 6 | direct_call_unsupported |
| 0x004D04C0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004D04E0 | proc | emitted_local_manual | 23 | 19 | 4 | indirect_call |
| 0x004D0510 | proc | emitted_local_manual | 30 | 29 | 1 | indirect_call |
| 0x004D0560 | proc | emitted_local_manual | 21 | 18 | 3 | indirect_call |
| 0x004D05A0 | proc | emitted_local_manual | 19 | 17 | 2 | indirect_call |
| 0x004D05D0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004D05F0 | proc | emitted_local_manual | 38 | 33 | 6 | direct_call_unsupported |
| 0x004D0650 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004D0670 | proc | emitted_local_manual | 23 | 19 | 4 | indirect_call |
| 0x004D06A0 | proc | emitted_local_manual | 120 | 95 | 25 | direct_call_unsupported |
| 0x004D07F0 | proc | emitted_local_manual | 72 | 52 | 20 | direct_call_unsupported |
| 0x004D08A0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x004D08D0 | proc | emitted_local_manual | 45 | 35 | 10 | direct_call_unsupported |
| 0x004D0940 | proc | emitted_local_manual | 63 | 56 | 7 | direct_call_unsupported |
| 0x004D09E0 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x004D0A00 | proc | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x004D0A20 | proc | emitted_local_manual | 94 | 78 | 16 | indirect_call |
| 0x004D0AF0 | proc | emitted_local_manual | 90 | 77 | 14 | arg_address_taken |
| 0x004D0BD0 | proc | emitted_local_manual | 90 | 75 | 18 | pop_without_push |
| 0x004D0CB0 | proc | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x004D0CD0 | proc | emitted_local_manual | 20 | 15 | 5 | arg_address_taken |
| 0x004D0D00 | proc | emitted_local_manual | 173 | 141 | 32 | indirect_call |
| 0x004D0EB0 | proc | emitted_local_manual | 26 | 24 | 2 | indirect_call |
| 0x004D0EF0 | proc | emitted_local_manual | 23 | 22 | 1 | indirect_call |
| 0x004D0F30 | proc | emitted_local_manual | 74 | 58 | 16 | direct_call_unsupported |
| 0x004D0FE0 | proc | emitted_local_manual | 51 | 46 | 6 | pop_without_push |
| 0x004D1060 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x004D1090 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004D10B0 | proc | emitted_local_manual | 19 | 18 | 1 | indirect_call |
| 0x004D10E0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D10F0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D1100 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x004D1110 | proc | emitted_local_manual | 17 | 14 | 3 | indirect_call |
| 0x004D1140 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D1150 | proc | emitted_local_manual | 16 | 14 | 2 | fp_or_vector |
| 0x004D1180 | proc | emitted_local_manual | 43 | 35 | 8 | direct_call_unsupported |
| 0x004D11F0 | proc | emitted_local_manual | 37 | 33 | 4 | direct_call_unsupported |
| 0x004D1250 | proc | emitted_local_manual | 72 | 61 | 11 | indirect_call |
| 0x004D1310 | proc | emitted_local_manual | 60 | 52 | 10 | indirect_call |
| 0x004D13F0 | proc | emitted_local_manual | 145 | 123 | 24 | indirect_call |
| 0x004D1560 | proc | emitted_local_manual | 36 | 29 | 10 | pop_without_push |
| 0x004D15B0 | proc | emitted_local_manual | 90 | 72 | 18 | indirect_call |
| 0x004D1670 | proc | emitted_local_manual | 16 | 13 | 3 | indirect_call |
| 0x004D16A0 | proc | emitted_local_manual | 18 | 15 | 3 | indirect_call |
| 0x004D16D0 | proc | emitted_local_manual | 9 | 8 | 1 | op_unsupported |
| 0x004D16F0 | proc | emitted_local_manual | 14 | 13 | 1 | op_unsupported |
| 0x004D1720 | proc | emitted_local_manual | 7 | 6 | 2 | direct_call_unsupported |
| 0x004D1740 | proc | emitted_local_manual | 34 | 30 | 4 | direct_call_unsupported |
| 0x004D17A0 | proc | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004D17C0 | proc | emitted_local_manual | 38 | 32 | 7 | indirect_call |
| 0x004D1820 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x004D1840 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004D1850 | proc | emitted_local_manual | 39 | 38 | 1 | op_unsupported |
| 0x004D18C0 | proc | emitted_local_manual | 38 | 38 | 1 | undefined_value |
| 0x004D1930 | proc | emitted_local_manual | 26 | 25 | 2 | op_unsupported |
| 0x004D1970 | proc | emitted_auto | 22 | 22 | 0 | - |
| 0x004D19B0 | proc | emitted_local_manual | 9 | 7 | 2 | op_unsupported |
| 0x004D19D0 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004D19F0 | proc | emitted_local_manual | 10 | 8 | 2 | op_unsupported |
| 0x004D1A10 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004D1A30 | proc | emitted_local_manual | 10 | 8 | 2 | op_unsupported |
| 0x004D1A50 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004D1A70 | proc | emitted_auto | 6 | 6 | 0 | - |
| 0x004D1A80 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x004D1AA0 | proc | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x004D1AE0 | proc | emitted_local_manual | 32 | 30 | 2 | direct_call_unsupported |
| 0x004D1B40 | proc | emitted_local_manual | 62 | 57 | 7 | pop_without_push |
| 0x004D1BF0 | proc | emitted_local_manual | 146 | 126 | 23 | pop_without_push |
| 0x004D1D80 | proc | emitted_local_manual | 53 | 42 | 11 | indirect_call |
| 0x004D1E00 | proc | emitted_local_manual | 49 | 44 | 5 | direct_call_unsupported |
| 0x004D1E70 | proc | emitted_local_manual | 37 | 32 | 7 | indirect_call |
| 0x004D1ED0 | proc | emitted_local_manual | 61 | 46 | 18 | pop_without_push |
| 0x004D1F70 | proc | emitted_local_manual | 52 | 46 | 6 | indirect_call |
| 0x004D2000 | proc | emitted_local_manual | 25 | 22 | 4 | indirect_call |
| 0x004D2040 | proc | emitted_local_manual | 14 | 11 | 4 | direct_call_unsupported |
| 0x004D2060 | proc | emitted_local_manual | 69 | 60 | 9 | indirect_call |
| 0x004D2120 | proc | emitted_local_manual | 67 | 59 | 8 | indirect_call |
| 0x004D21E0 | proc | emitted_local_manual | 12 | 11 | 1 | op_unsupported |
| 0x004D2210 | proc | emitted_local_manual | 108 | 91 | 18 | pop_without_push |
| 0x004D2330 | proc | emitted_local_manual | 24 | 20 | 5 | indirect_call |
| 0x004D2380 | proc | emitted_local_manual | 42 | 33 | 9 | direct_call_unsupported |
| 0x004D23F0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x004D2410 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004D2430 | proc | manual_function | 192 | 0 | 0 | frame_register_read |
| 0x004D2620 | proc | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x004D2680 | proc | emitted_local_manual | 42 | 32 | 10 | indirect_call |
| 0x004D26F0 | proc | emitted_local_manual | 50 | 38 | 12 | indirect_call |
| 0x004D2770 | proc | emitted_local_manual | 75 | 64 | 11 | direct_call_unsupported |
| 0x004D2840 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D2870 | proc | emitted_local_manual | 78 | 66 | 12 | direct_call_unsupported |
| 0x004D2920 | proc | emitted_local_manual | 103 | 86 | 20 | pop_without_push |
| 0x004D2A30 | proc | emitted_local_manual | 34 | 29 | 5 | indirect_call |
| 0x004D2A90 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D2AC0 | proc | emitted_local_manual | 66 | 59 | 7 | direct_call_unsupported |
| 0x004D2B70 | proc | emitted_local_manual | 92 | 76 | 16 | direct_call_unsupported |
| 0x004D2C70 | proc | emitted_local_manual | 100 | 83 | 17 | indirect_call |
| 0x004D2D80 | proc | emitted_local_manual | 57 | 44 | 13 | indirect_call |
| 0x004D2E10 | proc | emitted_local_manual | 62 | 50 | 12 | direct_call_unsupported |
| 0x004D2EA0 | proc | emitted_local_manual | 29 | 25 | 4 | direct_call_unsupported |
| 0x004D2EF0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D2F20 | proc | emitted_local_manual | 85 | 75 | 10 | indirect_call |
| 0x004D3010 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D3040 | proc | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x004D30A0 | proc | emitted_local_manual | 50 | 43 | 7 | direct_call_unsupported |
| 0x004D3130 | proc | emitted_auto | 19 | 19 | 0 | - |
| 0x004D3170 | proc | emitted_local_manual | 53 | 44 | 9 | pop_without_push |
| 0x004D3200 | proc | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x004D3240 | proc | emitted_local_manual | 156 | 128 | 28 | indirect_call |
| 0x004D33C0 | proc | emitted_local_manual | 7 | 4 | 3 | indirect_call |
| 0x004D33E0 | proc | emitted_local_manual | 12 | 10 | 2 | direct_call_unsupported |
| 0x004D3410 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_call |
| 0x004D3430 | proc | emitted_local_manual | 17 | 16 | 1 | indirect_call |
| 0x004D3460 | proc | emitted_local_manual | 20 | 15 | 5 | pop_without_push |
| 0x004D3490 | proc | emitted_local_manual | 30 | 28 | 2 | direct_call_unsupported |
| 0x004D34E0 | proc | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x004D3510 | proc | emitted_local_manual | 30 | 27 | 3 | indirect_call |
| 0x004D3550 | proc | emitted_local_manual | 12 | 10 | 2 | direct_call_unsupported |
| 0x004D3570 | proc | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x004D35B0 | proc | emitted_local_manual | 95 | 83 | 15 | direct_call_unsupported |
| 0x004D36A0 | proc | emitted_local_manual | 47 | 34 | 16 | pop_without_push |
| 0x004D3710 | proc | emitted_local_manual | 22 | 20 | 2 | indirect_call |
| 0x004D3750 | proc | emitted_local_manual | 3 | 2 | 1 | direct_call_unsupported |
| 0x004D3760 | proc | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x004D3770 | proc | emitted_local_manual | 25 | 21 | 4 | direct_call_unsupported |
| 0x004D37B0 | proc | emitted_local_manual | 13 | 11 | 3 | direct_call_unsupported |
| 0x004D37D0 | proc | emitted_local_manual | 24 | 21 | 3 | indirect_call |
| 0x004D3810 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x004D3830 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x004D3850 | proc | emitted_local_manual | 4 | 3 | 1 | unknown_target |
| 0x004D3860 | proc | emitted_local_manual | 94 | 78 | 16 | direct_call_unsupported |
| 0x004D3960 | proc | emitted_local_manual | 135 | 111 | 24 | indirect_call |
| 0x004D3AA0 | proc | emitted_local_manual | 35 | 31 | 4 | direct_call_unsupported |
| 0x004D3B00 | proc | emitted_local_manual | 16 | 14 | 2 | indirect_call |
| 0x004D3B30 | proc | emitted_local_manual | 42 | 31 | 13 | indirect_call |
| 0x004D3BA0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D3BB0 | proc | emitted_local_manual | 36 | 33 | 4 | pop_without_push |
| 0x004D3C00 | proc | emitted_local_manual | 44 | 39 | 5 | indirect_call |
| 0x004D3C80 | proc | emitted_local_manual | 49 | 45 | 4 | indirect_call |
| 0x004D3D00 | proc | emitted_local_manual | 19 | 15 | 5 | indirect_call |
| 0x004D3D40 | proc | emitted_local_manual | 25 | 18 | 8 | indirect_call |
| 0x004D3D80 | proc | emitted_local_manual | 14 | 10 | 5 | direct_call_unsupported |
| 0x004D3DA0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D3DB0 | proc | emitted_local_manual | 13 | 9 | 5 | direct_call_unsupported |
| 0x004D3DD0 | proc | emitted_local_manual | 51 | 38 | 13 | pop_without_push |
| 0x004D3E30 | collapsed | emitted_auto | 2 | 2 | 0 | - |
| 0x004D3E40 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D3E50 | proc | emitted_local_manual | 23 | 15 | 10 | indirect_call |
| 0x004D3E90 | proc | emitted_local_manual | 62 | 51 | 14 | indirect_call |
| 0x004D3F10 | proc | emitted_local_manual | 34 | 30 | 4 | indirect_call |
| 0x004D3F60 | proc | emitted_local_manual | 16 | 10 | 6 | indirect_call |
| 0x004D3F90 | proc | emitted_local_manual | 39 | 34 | 5 | indirect_call |
| 0x004D4000 | proc | emitted_local_manual | 154 | 117 | 37 | indirect_call |
| 0x004D4190 | proc | emitted_local_manual | 39 | 34 | 5 | indirect_call |
| 0x004D4200 | proc | emitted_local_manual | 38 | 33 | 5 | indirect_call |
| 0x004D4270 | proc | emitted_local_manual | 57 | 48 | 9 | indirect_call |
| 0x004D4320 | proc | emitted_local_manual | 10 | 7 | 4 | indirect_call |
| 0x004D4340 | proc | emitted_local_manual | 78 | 61 | 17 | indirect_call |
| 0x004D4400 | proc | emitted_local_manual | 42 | 36 | 6 | indirect_call |
| 0x004D4480 | proc | emitted_local_manual | 16 | 14 | 2 | indirect_call |
| 0x004D44B0 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004D44C0 | proc | emitted_local_manual | 26 | 22 | 4 | undefined_value |
| 0x004D4510 | proc | emitted_local_manual | 60 | 51 | 9 | indirect_call |
| 0x004D45D0 | proc | emitted_local_manual | 66 | 50 | 16 | indirect_call |
| 0x004D4680 | proc | emitted_local_manual | 53 | 45 | 8 | indirect_call |
| 0x004D4730 | proc | emitted_local_manual | 85 | 69 | 16 | indirect_call |
| 0x004D4810 | proc | emitted_local_manual | 33 | 25 | 8 | indirect_call |
| 0x004D4840 | proc | emitted_local_manual | 20 | 16 | 4 | direct_call_unsupported |
| 0x004D4870 | proc | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004D4890 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_jump |
| 0x004D48A0 | proc | emitted_local_manual | 5 | 4 | 1 | indirect_jump |
| 0x004D48C0 | proc | emitted_local_manual | 19 | 17 | 2 | direct_call_unsupported |
| 0x004D48F0 | proc | emitted_local_manual | 33 | 30 | 3 | indirect_call |
| 0x004D49B0 | proc | emitted_local_manual | 5 | 4 | 1 | indirect_call |
| 0x004D49C0 | proc | emitted_local_manual | 8 | 5 | 3 | indirect_call |
| 0x004D49E0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004D4A00 | proc | emitted_local_manual | 64 | 51 | 15 | op_unsupported |
| 0x004D4AD0 | proc | emitted_local_manual | 15 | 12 | 3 | indirect_call |
| 0x004D4B00 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004D4B40 | proc | emitted_local_manual | 14 | 10 | 4 | indirect_call |
| 0x004D4B70 | proc | emitted_local_manual | 26 | 21 | 5 | direct_call_unsupported |
| 0x004D4BD0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004D4BF0 | proc | emitted_local_manual | 20 | 19 | 1 | op_unsupported |
| 0x004D4C30 | proc | manual_function | 122 | 0 | 0 | frame_register_read |
| 0x004D4D90 | proc | emitted_local_manual | 340 | 305 | 37 | op_unsupported |
| 0x004D51A0 | proc | emitted_local_manual | 17 | 13 | 4 | pop_without_push |
| 0x004D51D0 | proc | emitted_local_manual | 26 | 23 | 5 | indirect_call |
| 0x004D5210 | proc | emitted_local_manual | 26 | 23 | 5 | indirect_call |
| 0x004D5250 | proc | emitted_local_manual | 47 | 40 | 9 | indirect_call |
| 0x004D52D0 | proc | emitted_local_manual | 48 | 42 | 8 | indirect_call |
| 0x004D5340 | proc | emitted_local_manual | 49 | 42 | 7 | op_unsupported |
| 0x004D53B0 | proc | emitted_local_manual | 82 | 72 | 10 | direct_call_unsupported |
| 0x004D5480 | proc | emitted_local_manual | 20 | 19 | 1 | direct_call_unsupported |
| 0x004D54B0 | proc | emitted_local_manual | 20 | 19 | 1 | direct_call_unsupported |
| 0x004D54E0 | proc | emitted_local_manual | 63 | 56 | 7 | direct_call_unsupported |
| 0x004D5580 | proc | emitted_local_manual | 37 | 31 | 7 | direct_call_unsupported |
| 0x004D55E0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004D55F0 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004D5600 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004D5610 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004D5620 | proc | emitted_local_manual | 97 | 74 | 23 | unknown_target |
| 0x004D5710 | proc | emitted_local_manual | 46 | 35 | 12 | indirect_call |
| 0x004D5780 | proc | emitted_local_manual | 76 | 63 | 13 | indirect_call |
| 0x004D5860 | proc | emitted_local_manual | 106 | 85 | 21 | indirect_call |
| 0x004D5980 | proc | emitted_local_manual | 114 | 95 | 19 | indirect_call |
| 0x004D5AC0 | proc | emitted_local_manual | 93 | 75 | 18 | direct_call_unsupported |
| 0x004D5BA0 | proc | emitted_local_manual | 22 | 15 | 7 | direct_call_unsupported |
| 0x004D5BE0 | proc | emitted_local_manual | 44 | 35 | 10 | indirect_call |
| 0x004D5C60 | proc | emitted_local_manual | 172 | 138 | 34 | indirect_call |
| 0x004D5E40 | proc | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x004D5E50 | proc | emitted_local_manual | 58 | 51 | 9 | direct_call_unsupported |
| 0x004D5EE0 | proc | emitted_local_manual | 18 | 12 | 6 | indirect_call |
| 0x004D5F20 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D5F50 | proc | emitted_local_manual | 49 | 47 | 2 | flag_producer_unsupported |
| 0x004D5FD0 | proc | emitted_local_manual | 29 | 25 | 4 | direct_call_unsupported |
| 0x004D6040 | proc | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x004D6070 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D60A0 | proc | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004D60D0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004D60F0 | proc | emitted_local_manual | 94 | 71 | 26 | pop_without_push |
| 0x004D61D0 | proc | emitted_local_manual | 37 | 32 | 7 | indirect_call |
| 0x004D6220 | proc | emitted_local_manual | 28 | 25 | 3 | direct_call_unsupported |
| 0x004D6270 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004D6290 | proc | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x004D62C0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x004D62F0 | proc | emitted_local_manual | 53 | 47 | 7 | indirect_call |
| 0x004D6370 | proc | emitted_local_manual | 36 | 31 | 6 | direct_call_unsupported |
| 0x004D63D0 | proc | emitted_local_manual | 45 | 35 | 11 | indirect_call |
| 0x004D6440 | proc | emitted_local_manual | 45 | 35 | 11 | indirect_call |
| 0x004D64B0 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D64F0 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D6530 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D6570 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D65B0 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D65F0 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D6630 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D6670 | proc | emitted_local_manual | 35 | 30 | 7 | indirect_call |
| 0x004D66C0 | proc | emitted_local_manual | 33 | 28 | 7 | indirect_call |
| 0x004D6710 | proc | emitted_local_manual | 29 | 24 | 6 | indirect_call |
| 0x004D6750 | proc | emitted_local_manual | 26 | 21 | 6 | indirect_call |
| 0x004D6790 | proc | emitted_local_manual | 29 | 24 | 6 | indirect_call |
| 0x004D67D0 | proc | emitted_local_manual | 27 | 22 | 6 | indirect_call |
| 0x004D6810 | proc | emitted_local_manual | 37 | 23 | 14 | fp_or_vector |
| 0x004D6870 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D68B0 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D68F0 | proc | emitted_local_manual | 29 | 20 | 11 | fp_or_vector |
| 0x004D6930 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D6970 | proc | emitted_local_manual | 29 | 20 | 11 | fp_or_vector |
| 0x004D69B0 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D69F0 | proc | emitted_local_manual | 29 | 20 | 11 | fp_or_vector |
| 0x004D6A30 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D6A70 | proc | emitted_local_manual | 38 | 24 | 14 | fp_or_vector |
| 0x004D6AD0 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D6B10 | proc | emitted_local_manual | 28 | 23 | 6 | indirect_call |
| 0x004D6B50 | proc | emitted_local_manual | 74 | 58 | 16 | indirect_call |
| 0x004D6C00 | proc | emitted_local_manual | 77 | 68 | 9 | indirect_call |
| 0x004D6CD0 | proc | emitted_local_manual | 18 | 13 | 5 | indirect_call |
| 0x004D6D00 | proc | emitted_local_manual | 41 | 36 | 7 | indirect_call |
| 0x004D6D60 | proc | emitted_local_manual | 3 | 1 | 2 | esp_relative |
| 0x004D6D70 | proc | emitted_local_manual | 3 | 1 | 2 | esp_relative |
| 0x004D6D80 | proc | emitted_local_manual | 3 | 1 | 2 | esp_relative |
| 0x004D6D90 | proc | emitted_local_manual | 3 | 1 | 2 | esp_relative |
| 0x004D6DA0 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004D6DD0 | proc | emitted_local_manual | 25 | 20 | 5 | pop_without_push |
| 0x004D6E20 | proc | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004D6E40 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004D6E50 | proc | emitted_local_manual | 2 | 0 | 2 | esp_relative |
| 0x004D6E60 | proc | manual_function | 51 | 0 | 0 | frame_modified |
| 0x004D6F00 | proc | emitted_local_manual | 27 | 23 | 4 | direct_call_unsupported |
| 0x004D6F40 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004D6F60 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004D6F80 | proc | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004D6FA0 | proc | emitted_local_manual | 30 | 26 | 4 | direct_call_unsupported |
| 0x004D7000 | proc | manual_function | 42 | 0 | 0 | frame_modified |
| 0x004D7090 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004D70A0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004D70C0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004D70E0 | proc | emitted_auto | 8 | 8 | 0 | - |
| 0x004D7100 | proc | emitted_local_manual | 56 | 47 | 9 | op_unsupported |
| 0x004D7190 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x004D71C0 | proc | emitted_auto | 16 | 16 | 0 | - |
| 0x004D71F0 | proc | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x004D7260 | proc | emitted_local_manual | 33 | 29 | 4 | direct_call_unsupported |
| 0x004D72B0 | proc | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x004D72E0 | proc | emitted_local_manual | 25 | 23 | 2 | direct_call_unsupported |
| 0x004D7320 | proc | emitted_local_manual | 63 | 57 | 10 | undefined_value |
| 0x004D73C0 | proc | emitted_auto | 15 | 15 | 0 | - |
| 0x004D73F0 | proc | emitted_local_manual | 19 | 17 | 2 | direct_call_unsupported |
| 0x004D7420 | proc | emitted_local_manual | 51 | 44 | 9 | direct_call_unsupported |
| 0x004D74A0 | proc | emitted_auto | 14 | 14 | 0 | - |
| 0x004D74C0 | proc | emitted_local_manual | 117 | 109 | 9 | pop_without_push |
| 0x004D75E0 | proc | emitted_local_manual | 37 | 30 | 7 | pop_without_push |
| 0x004D7630 | proc | emitted_local_manual | 211 | 190 | 21 | direct_call_unsupported |
| 0x004D78A0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x004D78C0 | proc | emitted_local_manual | 88 | 80 | 8 | op_unsupported |
| 0x004D79D0 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x004D79F0 | proc | emitted_local_manual | 10 | 8 | 2 | flag_producer_unsupported |
| 0x004D7A10 | proc | emitted_local_manual | 33 | 26 | 7 | direct_call_unsupported |
| 0x004D7A60 | proc | emitted_local_manual | 40 | 36 | 5 | direct_call_unsupported |
| 0x004D7AD0 | proc | emitted_local_manual | 44 | 41 | 3 | direct_call_unsupported |
| 0x004D7B40 | proc | emitted_local_manual | 37 | 32 | 5 | direct_call_unsupported |
| 0x004D7BA0 | proc | emitted_local_manual | 309 | 278 | 31 | direct_call_unsupported |
| 0x004D7F40 | proc | emitted_local_manual | 210 | 178 | 35 | direct_call_unsupported |
| 0x004D8180 | proc | emitted_local_manual | 19 | 16 | 3 | direct_call_unsupported |
| 0x004D81B0 | proc | emitted_local_manual | 576 | 465 | 114 | fp_or_vector |
| 0x004D87F0 | proc | emitted_local_manual | 39 | 33 | 9 | pop_without_push |
| 0x004D8850 | proc | emitted_auto | 17 | 17 | 0 | - |
| 0x004D8880 | proc | emitted_local_manual | 18 | 11 | 11 | undefined_value |
| 0x004D88B0 | proc | emitted_auto | 10 | 10 | 0 | - |
| 0x004D88D0 | proc | emitted_local_manual | 48 | 42 | 7 | direct_call_unsupported |
| 0x004D8940 | proc | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x004D8980 | proc | emitted_local_manual | 134 | 119 | 18 | direct_call_unsupported |
| 0x004D8B00 | proc | emitted_local_manual | 77 | 60 | 19 | direct_call_unsupported |
| 0x004D8BD0 | proc | emitted_local_manual | 87 | 73 | 14 | direct_call_unsupported |
| 0x004D8CB0 | proc | emitted_local_manual | 239 | 211 | 31 | direct_call_unsupported |
| 0x004D8F60 | proc | emitted_local_manual | 129 | 91 | 41 | pop_without_push |
| 0x004D90C0 | proc | emitted_local_manual | 133 | 117 | 16 | direct_call_unsupported |
| 0x004D9210 | proc | emitted_local_manual | 12 | 11 | 1 | flag_producer_unsupported |
| 0x004D9230 | proc | emitted_local_manual | 23 | 16 | 7 | fp_or_vector |
| 0x004D9270 | proc | emitted_local_manual | 140 | 115 | 28 | frame_indexed |
| 0x004D9420 | proc | emitted_local_manual | 50 | 33 | 17 | fp_or_vector |
| 0x004D94A0 | proc | emitted_local_manual | 401 | 248 | 157 | fp_or_vector |
| 0x004D98E0 | proc | emitted_local_manual | 76 | 65 | 12 | direct_call_unsupported |
| 0x004D99B0 | proc | emitted_local_manual | 14 | 12 | 3 | direct_call_unsupported |
| 0x004D99D0 | proc | emitted_local_manual | 42 | 36 | 6 | direct_call_unsupported |
| 0x004D9A40 | proc | emitted_local_manual | 36 | 33 | 3 | direct_call_unsupported |
| 0x004D9AA0 | proc | emitted_local_manual | 13 | 12 | 1 | op_unsupported |
| 0x004D9AC0 | proc | manual_function | 324 | 0 | 0 | frame_modified |
| 0x004D9E30 | proc | emitted_local_manual | 9 | 8 | 1 | fp_or_vector |
| 0x004D9E50 | proc | emitted_local_manual | 20 | 19 | 1 | direct_call_unsupported |
| 0x004D9E90 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004D9EC0 | proc | emitted_local_manual | 47 | 16 | 33 | fp_or_vector |
| 0x004D9F30 | proc | emitted_local_manual | 47 | 12 | 37 | fp_or_vector |
| 0x004D9FA0 | proc | emitted_local_manual | 35 | 7 | 28 | fp_or_vector |
| 0x004DA000 | proc | manual_function | 1031 | 0 | 0 | frame_modified |
| 0x004DAE30 | proc | emitted_local_manual | 517 | 237 | 281 | fp_or_vector |
| 0x004DB4C0 | proc | emitted_local_manual | 77 | 64 | 16 | direct_call_unsupported |
| 0x004DB590 | proc | emitted_local_manual | 154 | 82 | 72 | fp_or_vector |
| 0x004DB730 | proc | emitted_local_manual | 86 | 57 | 31 | fp_or_vector |
| 0x004DB810 | proc | manual_function | 156 | 0 | 0 | frame_modified |
| 0x004DB9B0 | proc | emitted_local_manual | 118 | 67 | 51 | fp_or_vector |
| 0x004DBAE0 | proc | manual_function | 1159 | 0 | 0 | frame_modified |
| 0x004DC6C0 | proc | emitted_local_manual | 90 | 67 | 26 | fp_or_vector |
| 0x004DC7D0 | proc | manual_function | 179 | 0 | 0 | frame_modified |
| 0x004DC9C0 | proc | manual_function | 123 | 0 | 0 | frame_modified |
| 0x004DCB10 | proc | emitted_local_manual | 217 | 107 | 113 | fp_or_vector |
| 0x004DCD50 | proc | emitted_local_manual | 88 | 31 | 58 | fp_or_vector |
| 0x004DCE20 | proc | emitted_local_manual | 42 | 27 | 15 | fp_or_vector |
| 0x004DCE90 | proc | emitted_local_manual | 85 | 21 | 64 | fp_or_vector |
| 0x004DCF60 | proc | emitted_local_manual | 77 | 21 | 56 | fp_or_vector |
| 0x004DD020 | proc | emitted_local_manual | 116 | 93 | 23 | fp_or_vector |
| 0x004DD180 | proc | emitted_local_manual | 20 | 13 | 7 | fp_or_vector |
| 0x004DD1B0 | proc | manual_function | 122 | 0 | 0 | frame_modified |
| 0x004DD310 | proc | manual_function | 75 | 0 | 0 | frame_modified |
| 0x004DD3D0 | proc | emitted_local_manual | 246 | 162 | 87 | fp_or_vector |
| 0x004DD680 | proc | emitted_local_manual | 279 | 201 | 82 | fp_or_vector |
| 0x004DD9D0 | proc | emitted_local_manual | 143 | 102 | 44 | fp_or_vector |
| 0x004DDB80 | proc | emitted_local_manual | 276 | 180 | 100 | fp_or_vector |
| 0x004DDEB0 | proc | emitted_local_manual | 726 | 371 | 359 | fp_or_vector |
| 0x004DE700 | proc | emitted_local_manual | 1725 | 1197 | 528 | fp_or_vector |
| 0x004DFB20 | proc | emitted_local_manual | 169 | 138 | 33 | fp_or_vector |
| 0x004DFCF0 | proc | emitted_local_manual | 19 | 17 | 3 | direct_call_unsupported |
| 0x004DFD20 | proc | manual_function | 36 | 0 | 0 | frame_modified |
| 0x004DFD60 | proc | emitted_local_manual | 25 | 23 | 3 | direct_call_unsupported |
| 0x004DFDA0 | proc | emitted_local_manual | 60 | 30 | 31 | fp_or_vector |
| 0x004DFE40 | proc | emitted_local_manual | 191 | 149 | 45 | fp_or_vector |
| 0x004E0030 | proc | emitted_local_manual | 171 | 107 | 64 | fp_or_vector |
| 0x004E0230 | proc | emitted_local_manual | 66 | 6 | 60 | fp_or_vector |
| 0x004E02E0 | proc | emitted_local_manual | 89 | 7 | 82 | fp_or_vector |
| 0x004E03E0 | proc | emitted_local_manual | 198 | 6 | 192 | fp_or_vector |
| 0x004E0600 | proc | emitted_local_manual | 125 | 19 | 106 | fp_or_vector |
| 0x004E0760 | proc | emitted_local_manual | 139 | 23 | 118 | fp_or_vector |
| 0x004E08D0 | proc | emitted_local_manual | 73 | 56 | 20 | undefined_value |
| 0x004E0990 | proc | emitted_local_manual | 27 | 25 | 3 | direct_call_unsupported |
| 0x004E09D0 | proc | emitted_local_manual | 144 | 38 | 109 | fp_or_vector |
| 0x004E0B40 | proc | emitted_local_manual | 228 | 86 | 145 | fp_or_vector |
| 0x004E0DC0 | proc | manual_function | 282 | 0 | 0 | frame_modified |
| 0x004E10C0 | proc | emitted_local_manual | 87 | 72 | 18 | direct_call_unsupported |
| 0x004E11A0 | proc | emitted_local_manual | 10 | 9 | 1 | op_unsupported |
| 0x004E11C0 | proc | emitted_local_manual | 39 | 30 | 9 | direct_call_unsupported |
| 0x004E1230 | proc | emitted_local_manual | 18 | 17 | 1 | direct_call_unsupported |
| 0x004E1260 | proc | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004E1280 | proc | emitted_local_manual | 218 | 180 | 38 | direct_call_unsupported |
| 0x004E14D0 | proc | emitted_local_manual | 24 | 21 | 3 | direct_call_unsupported |
| 0x004E1510 | proc | emitted_local_manual | 33 | 32 | 1 | op_unsupported |
| 0x004E1570 | proc | emitted_local_manual | 123 | 108 | 15 | direct_call_unsupported |
| 0x004E16A0 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004E16D0 | proc | manual_function | 232 | 0 | 0 | frame_modified |
| 0x004E1950 | proc | emitted_local_manual | 77 | 60 | 19 | pop_without_push |
| 0x004E1A90 | proc | emitted_local_manual | 145 | 128 | 17 | direct_call_unsupported |
| 0x004E1C00 | proc | emitted_local_manual | 166 | 141 | 28 | direct_call_unsupported |
| 0x004E1DB0 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004E1DE0 | proc | emitted_local_manual | 125 | 106 | 20 | direct_call_unsupported |
| 0x004E1F30 | proc | emitted_local_manual | 159 | 139 | 20 | direct_call_unsupported |
| 0x004E2100 | proc | emitted_local_manual | 16 | 8 | 8 | fp_or_vector |
| 0x004E2130 | proc | manual_function | 823 | 0 | 0 | frame_modified |
| 0x004E2A30 | proc | manual_function | 461 | 0 | 0 | frame_modified |
| 0x004E2F20 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004E2F50 | proc | emitted_local_manual | 50 | 42 | 10 | direct_call_unsupported |
| 0x004E2FD0 | proc | emitted_local_manual | 9 | 8 | 1 | flag_producer_unsupported |
| 0x004E2FF0 | proc | emitted_local_manual | 97 | 78 | 21 | direct_call_unsupported |
| 0x004E30E0 | proc | emitted_local_manual | 121 | 106 | 15 | direct_call_unsupported |
| 0x004E3210 | proc | emitted_local_manual | 157 | 137 | 20 | direct_call_unsupported |
| 0x004E33D0 | proc | emitted_local_manual | 305 | 185 | 123 | fp_or_vector |
| 0x004E3720 | proc | emitted_local_manual | 46 | 34 | 15 | pop_without_push |
| 0x004E3780 | proc | emitted_local_manual | 165 | 110 | 55 | fp_or_vector |
| 0x004E3940 | proc | emitted_local_manual | 258 | 160 | 98 | fp_or_vector |
| 0x004E3BE0 | proc | emitted_local_manual | 181 | 162 | 20 | arg_address_taken |
| 0x004E3EE0 | proc | manual_function | 168 | 0 | 0 | frame_modified |
| 0x004E40C0 | label | emitted_local_manual | 42 | 36 | 8 | pop_without_push |
| 0x004E4120 | proc | emitted_local_manual | 176 | 130 | 49 | fp_or_vector |
| 0x004E4310 | proc | emitted_local_manual | 40 | 34 | 8 | pop_without_push |
| 0x004E4370 | proc | emitted_local_manual | 42 | 36 | 8 | pop_without_push |
| 0x004E43D0 | proc | emitted_local_manual | 31 | 28 | 4 | direct_call_unsupported |
| 0x004E4410 | proc | emitted_local_manual | 207 | 161 | 46 | fp_or_vector |
| 0x004E4640 | proc | emitted_local_manual | 131 | 121 | 10 | direct_call_unsupported |
| 0x004E47B0 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004E47E0 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004E4810 | proc | emitted_local_manual | 7 | 6 | 1 | flag_producer_unsupported |
| 0x004E4820 | proc | emitted_local_manual | 156 | 138 | 18 | direct_call_unsupported |
| 0x004E49C0 | proc | emitted_local_manual | 181 | 157 | 24 | direct_call_unsupported |
| 0x004E4BD0 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x004E4BF0 | proc | emitted_local_manual | 166 | 156 | 10 | direct_call_unsupported |
| 0x004E4E40 | proc | emitted_local_manual | 36 | 24 | 15 | pop_without_push |
| 0x004E4E90 | proc | emitted_local_manual | 14 | 9 | 5 | fp_or_vector |
| 0x004E4EC0 | proc | emitted_local_manual | 131 | 108 | 24 | fp_or_vector |
| 0x004E5020 | proc | emitted_local_manual | 56 | 53 | 3 | op_unsupported |
| 0x004E50A0 | proc | emitted_local_manual | 121 | 97 | 24 | op_unsupported |
| 0x004E51F0 | proc | emitted_local_manual | 179 | 128 | 54 | fp_or_vector |
| 0x004E53E0 | proc | emitted_local_manual | 196 | 112 | 86 | fp_or_vector |
| 0x004E55F0 | proc | emitted_auto | 11 | 11 | 0 | - |
| 0x004E5610 | proc | emitted_local_manual | 314 | 244 | 73 | arg_address_taken |
| 0x004E5B10 | proc | emitted_local_manual | 58 | 49 | 12 | pop_without_push |
| 0x004E5BC0 | proc | emitted_local_manual | 398 | 357 | 44 | direct_call_unsupported |
| 0x004E61E0 | proc | emitted_local_manual | 213 | 194 | 19 | direct_call_unsupported |
| 0x004E6480 | proc | emitted_local_manual | 124 | 96 | 31 | fp_or_vector |
| 0x004E65E0 | proc | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004E6610 | label | emitted_local_manual | 45 | 38 | 8 | direct_call_unsupported |
| 0x004E6690 | label | emitted_local_manual | 85 | 68 | 17 | direct_call_unsupported |
| 0x004E6760 | proc | emitted_local_manual | 117 | 51 | 71 | fp_or_vector |
| 0x004E68D0 | label | emitted_local_manual | 58 | 43 | 17 | fp_or_vector |
| 0x004E6970 | label | emitted_local_manual | 118 | 87 | 31 | fp_or_vector |
| 0x004E6AA0 | label | emitted_local_manual | 58 | 45 | 13 | fp_or_vector |
| 0x004E6B20 | proc | emitted_local_manual | 23 | 8 | 15 | fp_or_vector |
| 0x004E6B70 | proc | emitted_local_manual | 24 | 8 | 16 | fp_or_vector |
| 0x004E6BC0 | proc | emitted_local_manual | 6 | 5 | 1 | fp_or_vector |
| 0x004E6BD0 | proc | emitted_local_manual | 36 | 20 | 16 | fp_or_vector |
| 0x004E6C40 | proc | emitted_local_manual | 139 | 54 | 92 | fp_or_vector |
| 0x004E6DB8 | collapsed | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004E6DC3 | collapsed | manual_function | 16 | 0 | 0 | unsupported_control_flow |
| 0x004E6DF3 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E6E10 | collapsed | manual_function | 16 | 0 | 0 | unsupported_control_flow |
| 0x004E6E40 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E6E5D | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004E6E63 | collapsed | manual_function | 12 | 0 | 0 | unsupported_control_flow |
| 0x004E6E89 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E6EA6 | collapsed | emitted_local_manual | 8 | 7 | 1 | atomic_op |
| 0x004E6EBE | proc | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004E6ED7 | proc | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x004E6F18 | collapsed | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004E6F30 | collapsed | emitted_local_manual | 66 | 46 | 24 | pop_without_push |
| 0x004E6FB6 | proc | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x004E6FC6 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004E6FE7 | collapsed | emitted_local_manual | 16 | 12 | 4 | pop_without_push |
| 0x004E7007 | collapsed | manual_function | 16 | 0 | 0 | frame_modified |
| 0x004E7034 | label | manual_function | 3 | 0 | 0 | frame_modified |
| 0x004E7039 | collapsed | emitted_local_manual | 4 | 0 | 4 | pop_without_push |
| 0x004E7040 | collapsed | emitted_local_manual | 30 | 20 | 10 | pop_without_push |
| 0x004E7094 | collapsed | emitted_local_manual | 27 | 21 | 6 | pop_without_push |
| 0x004E70CA | collapsed | emitted_local_manual | 22 | 19 | 3 | direct_call_unsupported |
| 0x004E70FD | collapsed | manual_function | 66 | 0 | 0 | frame_register_read |
| 0x004E71D4 | collapsed | manual_function | 60 | 0 | 0 | frame_modified |
| 0x004E7273 | collapsed | emitted_local_manual | 50 | 40 | 13 | pop_without_push |
| 0x004E72E6 | collapsed | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004E7312 | collapsed | emitted_local_manual | 18 | 17 | 1 | direct_call_unsupported |
| 0x004E7339 | collapsed | emitted_local_manual | 29 | 25 | 4 | direct_call_unsupported |
| 0x004E738B | collapsed | emitted_local_manual | 31 | 25 | 6 | segment_override |
| 0x004E73EB | proc | manual_function | 61 | 0 | 0 | frame_modified |
| 0x004E7400 | collapsed | emitted_local_manual | 120 | 79 | 43 | flag_producer_unsupported |
| 0x004E7480 | collapsed | manual_function | 19 | 0 | 0 | frame_modified |
| 0x004E74B0 | collapsed | manual_function | 107 | 0 | 0 | decode_failed |
| 0x004E7811 | collapsed | manual_function | 27 | 0 | 0 | frame_modified |
| 0x004E786F | collapsed | emitted_local_manual | 28 | 6 | 22 | frame_slot_unknown |
| 0x004E78E0 | collapsed | manual_function | 105 | 0 | 0 | decode_failed |
| 0x004E7C41 | collapsed | emitted_local_manual | 46 | 38 | 11 | direct_call_unsupported |
| 0x004E7CA0 | collapsed | emitted_local_manual | 53 | 44 | 12 | direct_call_unsupported |
| 0x004E7D0D | collapsed | emitted_local_manual | 40 | 28 | 12 | direct_call_unsupported |
| 0x004E7D90 | collapsed | manual_function | 81 | 0 | 0 | frame_modified |
| 0x004E7ED8 | collapsed | emitted_auto | 12 | 12 | 0 | - |
| 0x004E7F38 | collapsed | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x004E7F70 | collapsed | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x004E7F84 | collapsed | emitted_local_manual | 2 | 0 | 2 | arg_address_taken |
| 0x004E7F8D | collapsed | emitted_local_manual | 62 | 30 | 32 | fp_or_vector |
| 0x004E8030 | collapsed | manual_function | 17 | 0 | 0 | frame_modified |
| 0x004E8070 | collapsed | manual_function | 23 | 0 | 0 | frame_modified |
| 0x004E80CD | collapsed | manual_function | 123 | 0 | 0 | frame_register_read |
| 0x004E8292 | collapsed | emitted_local_manual | 21 | 5 | 16 | fp_or_vector |
| 0x004E82C0 | collapsed | manual_function | 10 | 0 | 0 | frame_modified |
| 0x004E82DC | label | emitted_local_manual | 8 | 4 | 4 | unknown_target |
| 0x004E82F6 | collapsed | manual_function | 37 | 0 | 0 | frame_modified |
| 0x004E836B | collapsed | emitted_local_manual | 46 | 41 | 6 | direct_call_unsupported |
| 0x004E83F2 | collapsed | emitted_local_manual | 81 | 62 | 22 | direct_call_unsupported |
| 0x004E84D4 | collapsed | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x004E8530 | collapsed | emitted_local_manual | 19 | 8 | 11 | esp_relative |
| 0x004E8570 | collapsed | emitted_local_manual | 70 | 28 | 45 | esp_relative |
| 0x004E861A | collapsed | emitted_local_manual | 74 | 55 | 19 | pop_without_push |
| 0x004E86D0 | collapsed | emitted_local_manual | 22 | 15 | 7 | pop_without_push |
| 0x004E8701 | collapsed | emitted_local_manual | 16 | 4 | 12 | direct_call_unsupported |
| 0x004E873D | collapsed | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x004E8754 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004E8765 | collapsed | emitted_auto | 11 | 11 | 0 | - |
| 0x004E8782 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004E878F | collapsed | emitted_local_manual | 28 | 19 | 11 | pop_without_push |
| 0x004E87CF | collapsed | emitted_local_manual | 12 | 8 | 6 | pop_without_push |
| 0x004E87ED | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004E8814 | collapsed | emitted_local_manual | 23 | 19 | 5 | direct_call_unsupported |
| 0x004E8849 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004E8867 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004E8885 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E88A2 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004E88AD | collapsed | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x004E88D2 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E88EF | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004E8916 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E8933 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E8950 | collapsed | emitted_local_manual | 64 | 47 | 19 | direct_call_unsupported |
| 0x004E89FC | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004E8A19 | collapsed | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004E8A37 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004E8A4D | collapsed | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x004E8A58 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004E8A6E | collapsed | emitted_local_manual | 30 | 24 | 6 | arg_address_taken |
| 0x004E8ABA | collapsed | emitted_local_manual | 80 | 76 | 7 | undefined_value |
| 0x004E8B7A | collapsed | emitted_local_manual | 30 | 7 | 23 | frame_slot_unknown |
| 0x004E8BDF | collapsed | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004E8BF1 | collapsed | emitted_local_manual | 9 | 7 | 2 | direct_call_unsupported |
| 0x004E8C12 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004E8C21 | collapsed | emitted_local_manual | 20 | 14 | 6 | direct_call_unsupported |
| 0x004E8C58 | collapsed | emitted_local_manual | 19 | 16 | 3 | indirect_call |
| 0x004E8C80 | collapsed | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x004E8CB0 | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004E8CBA | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004E8CC4 | label | emitted_local_manual | 8 | 1 | 7 | fp_or_vector |
| 0x004E8CD2 | collapsed | emitted_local_manual | 83 | 71 | 14 | direct_call_unsupported |
| 0x004E8D8C | collapsed | emitted_local_manual | 18 | 13 | 5 | push_cross_block |
| 0x004E8DB6 | collapsed | emitted_local_manual | 60 | 46 | 14 | direct_call_unsupported |
| 0x004E8E61 | collapsed | emitted_local_manual | 10 | 7 | 3 | pop_without_push |
| 0x004E8E74 | collapsed | emitted_local_manual | 70 | 55 | 18 | pop_without_push |
| 0x004E8F1A | collapsed | emitted_local_manual | 14 | 10 | 4 | pop_without_push |
| 0x004E8F3C | collapsed | emitted_local_manual | 21 | 15 | 10 | undefined_value |
| 0x004E8F62 | collapsed | manual_function | 34 | 0 | 0 | unsupported_control_flow |
| 0x004E8FA3 | collapsed | emitted_local_manual | 116 | 86 | 30 | push_cross_block |
| 0x004E90C2 | collapsed | manual_function | 45 | 0 | 0 | unsupported_control_flow |
| 0x004E912D | collapsed | emitted_local_manual | 133 | 109 | 25 | direct_call_unsupported |
| 0x004E9292 | collapsed | emitted_local_manual | 162 | 122 | 40 | direct_call_unsupported |
| 0x004E94B3 | collapsed | manual_function | 228 | 0 | 0 | unsupported_control_flow |
| 0x004E97ED | collapsed | emitted_local_manual | 171 | 135 | 39 | direct_call_unsupported |
| 0x004E9A09 | collapsed | emitted_local_manual | 112 | 55 | 57 | direct_call_unsupported |
| 0x004E9B50 | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004E9B7D | collapsed | emitted_local_manual | 56 | 53 | 4 | arg_address_taken |
| 0x004E9C0F | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004E9C30 | collapsed | manual_function | 16 | 0 | 0 | frame_modified |
| 0x004E9C70 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x004E9CC8 | collapsed | emitted_local_manual | 43 | 12 | 31 | fp_or_vector |
| 0x004E9D60 | collapsed | manual_function | 16 | 0 | 0 | frame_modified |
| 0x004E9DA0 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x004E9DF8 | collapsed | emitted_local_manual | 43 | 12 | 31 | fp_or_vector |
| 0x004E9E90 | collapsed | emitted_local_manual | 76 | 49 | 30 | flag_producer_unsupported |
| 0x004E9F3D | collapsed | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x004E9F5D | collapsed | manual_function | 141 | 0 | 0 | frame_modified |
| 0x004EA0D1 | collapsed | emitted_local_manual | 22 | 14 | 8 | pop_without_push |
| 0x004EA106 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004EA11D | collapsed | emitted_local_manual | 84 | 72 | 15 | direct_call_unsupported |
| 0x004EA1E0 | collapsed | manual_function | 68 | 0 | 0 | frame_modified |
| 0x004EA2FD | proc | manual_function | 13 | 0 | 0 | unsupported_control_flow |
| 0x004EA31C | collapsed | manual_function | 23 | 0 | 0 | unsupported_control_flow |
| 0x004EA35D | collapsed | emitted_local_manual | 35 | 25 | 10 | direct_call_unsupported |
| 0x004EA3C2 | collapsed | emitted_local_manual | 63 | 45 | 19 | direct_call_unsupported |
| 0x004EA462 | collapsed | emitted_local_manual | 22 | 16 | 8 | direct_call_unsupported |
| 0x004EA49C | collapsed | emitted_local_manual | 12 | 7 | 5 | direct_call_unsupported |
| 0x004EA4C6 | collapsed | emitted_local_manual | 35 | 29 | 7 | direct_call_unsupported |
| 0x004EA519 | collapsed | emitted_local_manual | 58 | 41 | 19 | direct_call_unsupported |
| 0x004EA5AD | collapsed | emitted_local_manual | 27 | 21 | 6 | direct_call_unsupported |
| 0x004EA5ED | collapsed | emitted_local_manual | 173 | 149 | 27 | direct_call_unsupported |
| 0x004EA7E4 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004EA7FB | collapsed | emitted_local_manual | 25 | 19 | 10 | undefined_value |
| 0x004EA81D | collapsed | emitted_local_manual | 24 | 17 | 7 | arg_address_taken |
| 0x004EA869 | collapsed | emitted_local_manual | 12 | 10 | 3 | direct_call_unsupported |
| 0x004EA885 | collapsed | emitted_local_manual | 40 | 36 | 4 | shift_variable |
| 0x004EA8DB | collapsed | emitted_local_manual | 23 | 19 | 4 | direct_call_unsupported |
| 0x004EA90D | collapsed | emitted_auto | 9 | 9 | 0 | - |
| 0x004EA920 | collapsed | emitted_local_manual | 15 | 15 | 1 | undefined_value |
| 0x004EA941 | collapsed | emitted_local_manual | 15 | 11 | 6 | pop_without_push |
| 0x004EA960 | collapsed | emitted_local_manual | 30 | 23 | 7 | pop_without_push |
| 0x004EA9A5 | collapsed | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x004EA9DB | collapsed | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004EA9F6 | collapsed | emitted_local_manual | 13 | 12 | 1 | unknown_target |
| 0x004EAA1A | collapsed | emitted_local_manual | 7 | 5 | 2 | direct_call_unsupported |
| 0x004EAA29 | collapsed | emitted_local_manual | 50 | 44 | 8 | direct_call_unsupported |
| 0x004EAA9E | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004EAABB | collapsed | emitted_auto | 9 | 9 | 0 | - |
| 0x004EAACD | collapsed | emitted_auto | 9 | 9 | 0 | - |
| 0x004EAADF | collapsed | emitted_local_manual | 6 | 5 | 1 | op_unsupported |
| 0x004EAAED | collapsed | emitted_local_manual | 16 | 11 | 7 | undefined_value |
| 0x004EAB13 | collapsed | emitted_local_manual | 13 | 10 | 3 | atomic_op |
| 0x004EAB30 | collapsed | manual_function | 93 | 0 | 0 | frame_modified |
| 0x004EAC18 | collapsed | emitted_local_manual | 12 | 11 | 1 | op_unsupported |
| 0x004EAC2F | collapsed | emitted_local_manual | 17 | 12 | 5 | direct_call_unsupported |
| 0x004EAC54 | collapsed | emitted_local_manual | 11 | 7 | 4 | atomic_op |
| 0x004EAC71 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004EAC75 | collapsed | emitted_local_manual | 29 | 21 | 12 | undefined_value |
| 0x004EACB7 | collapsed | emitted_auto | 18 | 18 | 0 | - |
| 0x004EACDF | collapsed | emitted_local_manual | 33 | 23 | 11 | direct_call_unsupported |
| 0x004EAD35 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x004EAD3E | collapsed | emitted_local_manual | 27 | 17 | 13 | pop_without_push |
| 0x004EAD77 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004EAD7B | collapsed | emitted_local_manual | 27 | 23 | 4 | direct_call_unsupported |
| 0x004EADD7 | collapsed | emitted_local_manual | 24 | 18 | 7 | op_unsupported |
| 0x004EAE07 | collapsed | emitted_local_manual | 33 | 15 | 18 | direct_call_unsupported |
| 0x004EAE3E | collapsed | emitted_local_manual | 59 | 37 | 22 | direct_call_unsupported |
| 0x004EAEC6 | collapsed | emitted_local_manual | 47 | 41 | 6 | direct_call_unsupported |
| 0x004EAF2A | collapsed | emitted_local_manual | 26 | 21 | 5 | pop_without_push |
| 0x004EAF62 | collapsed | emitted_local_manual | 30 | 23 | 7 | pop_without_push |
| 0x004EAFA3 | collapsed | emitted_local_manual | 38 | 32 | 7 | arg_address_taken |
| 0x004EAFFE | collapsed | emitted_local_manual | 52 | 34 | 18 | direct_call_unsupported |
| 0x004EB08A | collapsed | emitted_local_manual | 70 | 50 | 20 | direct_call_unsupported |
| 0x004EB14D | collapsed | emitted_local_manual | 79 | 60 | 22 | direct_call_unsupported |
| 0x004EB21E | collapsed | emitted_local_manual | 68 | 54 | 17 | direct_call_unsupported |
| 0x004EB2B6 | collapsed | emitted_local_manual | 15 | 14 | 2 | direct_call_unsupported |
| 0x004EB2D7 | collapsed | emitted_local_manual | 67 | 55 | 13 | direct_call_unsupported |
| 0x004EB37D | collapsed | emitted_local_manual | 22 | 18 | 4 | direct_call_unsupported |
| 0x004EB3B3 | collapsed | emitted_local_manual | 23 | 15 | 10 | direct_call_unsupported |
| 0x004EB3E4 | collapsed | emitted_local_manual | 109 | 90 | 19 | direct_call_unsupported |
| 0x004EB508 | collapsed | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x004EB516 | collapsed | emitted_local_manual | 65 | 54 | 12 | direct_call_unsupported |
| 0x004EB5C7 | collapsed | emitted_local_manual | 37 | 30 | 7 | direct_call_unsupported |
| 0x004EB61F | collapsed | emitted_local_manual | 58 | 34 | 24 | direct_call_unsupported |
| 0x004EB6AB | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004EB6C8 | collapsed | emitted_local_manual | 41 | 30 | 11 | direct_call_unsupported |
| 0x004EB723 | collapsed | emitted_local_manual | 67 | 42 | 25 | direct_call_unsupported |
| 0x004EB7BD | collapsed | emitted_local_manual | 74 | 46 | 29 | direct_call_unsupported |
| 0x004EB88B | collapsed | emitted_local_manual | 288 | 201 | 87 | frame_slot_unknown |
| 0x004EBBA9 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004EBBC6 | collapsed | emitted_local_manual | 84 | 75 | 11 | direct_call_unsupported |
| 0x004EBC90 | collapsed | emitted_local_manual | 43 | 16 | 29 | esp_relative |
| 0x004EBCF8 | collapsed | emitted_local_manual | 8 | 6 | 2 | direct_call_unsupported |
| 0x004EBD0F | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004EBD15 | collapsed | emitted_local_manual | 9 | 7 | 2 | indirect_call |
| 0x004EBD2B | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004EBD35 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004EBD3F | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004EBD49 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x004EBD59 | collapsed | emitted_local_manual | 3 | 2 | 1 | atomic_op |
| 0x004EBD61 | collapsed | emitted_local_manual | 5 | 4 | 1 | atomic_op |
| 0x004EBD72 | collapsed | emitted_local_manual | 16 | 13 | 3 | atomic_op |
| 0x004EBD93 | collapsed | emitted_local_manual | 36 | 30 | 7 | push_cross_block |
| 0x004EBDDC | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004EBDF3 | collapsed | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x004EBE0E | collapsed | emitted_auto | 8 | 8 | 0 | - |
| 0x004EBE25 | collapsed | emitted_auto | 13 | 13 | 0 | - |
| 0x004EBE4B | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x004EBE6C | collapsed | emitted_local_manual | 27 | 19 | 11 | pop_without_push |
| 0x004EBEA3 | collapsed | emitted_local_manual | 21 | 16 | 6 | atomic_op |
| 0x004EBED2 | collapsed | emitted_local_manual | 38 | 35 | 4 | indirect_call |
| 0x004EBF25 | collapsed | emitted_local_manual | 46 | 30 | 17 | flag_producer_unsupported |
| 0x004EBF92 | collapsed | emitted_local_manual | 52 | 41 | 13 | direct_call_unsupported |
| 0x004EC018 | collapsed | emitted_local_manual | 53 | 39 | 17 | direct_call_unsupported |
| 0x004EC0A0 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004EC0BD | collapsed | emitted_local_manual | 35 | 17 | 18 | frame_slot_unknown |
| 0x004EC100 | proc | emitted_local_manual | 24 | 22 | 2 | direct_call_unsupported |
| 0x004EC139 | collapsed | emitted_local_manual | 20 | 16 | 5 | arg_address_taken |
| 0x004EC16C | collapsed | emitted_local_manual | 37 | 19 | 18 | frame_slot_unknown |
| 0x004EC1AF | collapsed | emitted_local_manual | 21 | 11 | 10 | frame_slot_unknown |
| 0x004EC231 | collapsed | emitted_local_manual | 33 | 30 | 3 | atomic_op |
| 0x004EC292 | proc | emitted_local_manual | 28 | 24 | 5 | indirect_jump |
| 0x004EC299 | collapsed | emitted_local_manual | 7 | 5 | 3 | flag_producer_unsupported |
| 0x004EC2A0 | collapsed | emitted_local_manual | 22 | 15 | 7 | direct_call_unsupported |
| 0x004EC2D9 | collapsed | emitted_local_manual | 12 | 7 | 6 | pop_without_push |
| 0x004EC2F4 | proc | emitted_local_manual | 17 | 13 | 4 | arg_address_taken |
| 0x004EC320 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC344 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC368 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC38C | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC3B0 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC3D4 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC3F8 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC41C | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC440 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004EC45E | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004EC47C | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004EC481 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004EC49F | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC4C3 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC4E7 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004EC505 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC529 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC54D | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC571 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC595 | proc | emitted_local_manual | 13 | 11 | 2 | arg_address_taken |
| 0x004EC5B3 | proc | emitted_local_manual | 15 | 11 | 4 | arg_address_taken |
| 0x004EC5D7 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004EC5F8 | collapsed | emitted_local_manual | 30 | 27 | 3 | arg_address_taken |
| 0x004EC64B | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004EC663 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004EC67B | proc | emitted_local_manual | 11 | 7 | 4 | direct_call_unsupported |
| 0x004EC69A | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004EC6A5 | proc | emitted_local_manual | 20 | 13 | 8 | undefined_value |
| 0x004EC6CD | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004EC6D8 | proc | emitted_local_manual | 41 | 30 | 11 | arg_address_taken |
| 0x004EC765 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x004EC78B | collapsed | emitted_local_manual | 39 | 30 | 9 | direct_call_unsupported |
| 0x004EC7FF | proc | emitted_local_manual | 17 | 13 | 4 | direct_call_unsupported |
| 0x004EC82C | collapsed | emitted_local_manual | 29 | 24 | 5 | arg_address_taken |
| 0x004EC87A | collapsed | emitted_auto | 7 | 7 | 0 | - |
| 0x004EC889 | label | emitted_local_manual | 3 | 1 | 2 | unknown_target |
| 0x004EC897 | label | manual_function | 5 | 0 | 0 | frame_modified |
| 0x004EC898 | collapsed | emitted_local_manual | 24 | 18 | 7 | op_unsupported |
| 0x004EC8CD | collapsed | emitted_local_manual | 7 | 3 | 4 | direct_call_unsupported |
| 0x004EC8DF | collapsed | emitted_local_manual | 7 | 3 | 4 | direct_call_unsupported |
| 0x004EC8F1 | collapsed | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x004EC8FD | collapsed | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x004EC90E | collapsed | emitted_local_manual | 11 | 9 | 2 | direct_call_unsupported |
| 0x004EC927 | collapsed | emitted_local_manual | 9 | 7 | 3 | direct_call_unsupported |
| 0x004EC93F | collapsed | emitted_local_manual | 7 | 6 | 1 | undefined_value |
| 0x004EC94E | collapsed | emitted_local_manual | 11 | 10 | 2 | indirect_call |
| 0x004EC964 | collapsed | emitted_local_manual | 90 | 53 | 37 | frame_slot_unknown |
| 0x004ECA59 | collapsed | emitted_auto | 23 | 23 | 0 | - |
| 0x004ECA8D | collapsed | emitted_local_manual | 23 | 22 | 1 | undefined_value |
| 0x004ECABD | collapsed | emitted_local_manual | 27 | 20 | 7 | direct_call_unsupported |
| 0x004ECB07 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x004ECB30 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x004ECB59 | collapsed | emitted_local_manual | 183 | 96 | 87 | frame_slot_unknown |
| 0x004ECDE0 | collapsed | manual_function | 18 | 0 | 0 | frame_modified |
| 0x004ECE20 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x004ECE78 | collapsed | emitted_local_manual | 49 | 23 | 26 | fp_or_vector |
| 0x004ECF40 | collapsed | emitted_local_manual | 89 | 64 | 31 | pop_without_push |
| 0x004ED000 | collapsed | emitted_local_manual | 44 | 14 | 31 | esp_relative |
| 0x004ED080 | collapsed | manual_function | 69 | 0 | 0 | frame_modified |
| 0x004ED1A1 | collapsed | emitted_local_manual | 77 | 61 | 17 | direct_call_unsupported |
| 0x004ED26B | collapsed | emitted_local_manual | 40 | 32 | 9 | direct_call_unsupported |
| 0x004ED2E2 | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004ED2FF | collapsed | emitted_local_manual | 84 | 63 | 24 | direct_call_unsupported |
| 0x004ED3EB | collapsed | emitted_local_manual | 13 | 12 | 1 | direct_call_unsupported |
| 0x004ED410 | collapsed | manual_function | 18 | 0 | 0 | frame_modified |
| 0x004ED450 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x004ED4A8 | collapsed | emitted_local_manual | 34 | 14 | 20 | fp_or_vector |
| 0x004ED530 | collapsed | emitted_local_manual | 61 | 52 | 22 | undefined_value |
| 0x004ED5C0 | collapsed | emitted_local_manual | 259 | 220 | 50 | undefined_value |
| 0x004ED84B | collapsed | emitted_local_manual | 208 | 192 | 19 | direct_call_unsupported |
| 0x004EDA48 | collapsed | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x004EDA71 | collapsed | manual_function | 117 | 0 | 0 | frame_modified |
| 0x004EDBDE | collapsed | emitted_local_manual | 2 | 0 | 2 | direct_call_unsupported |
| 0x004EDBE8 | collapsed | emitted_local_manual | 58 | 30 | 28 | direct_call_unsupported |
| 0x004EDC8F | collapsed | emitted_local_manual | 7 | 6 | 1 | op_unsupported |
| 0x004EDCA5 | collapsed | emitted_local_manual | 47 | 41 | 7 | pop_without_push |
| 0x004EDD0D | collapsed | emitted_local_manual | 33 | 24 | 9 | direct_call_unsupported |
| 0x004EDD55 | collapsed | emitted_local_manual | 78 | 42 | 36 | frame_slot_unknown |
| 0x004EDE2F | collapsed | emitted_local_manual | 27 | 7 | 20 | frame_slot_unknown |
| 0x004EDE82 | proc | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x004EDE8B | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004EDE91 | collapsed | emitted_local_manual | 69 | 58 | 15 | pop_without_push |
| 0x004EDF42 | label | emitted_local_manual | 8 | 4 | 4 | direct_call_unsupported |
| 0x004EDF62 | collapsed | emitted_local_manual | 25 | 22 | 3 | direct_call_unsupported |
| 0x004EDFA3 | collapsed | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x004EDFD5 | collapsed | emitted_local_manual | 23 | 20 | 3 | direct_call_unsupported |
| 0x004EE011 | collapsed | emitted_local_manual | 19 | 16 | 3 | direct_call_unsupported |
| 0x004EE040 | proc | emitted_local_manual | 25 | 19 | 6 | direct_call_unsupported |
| 0x004EE07A | proc | emitted_local_manual | 21 | 16 | 5 | arg_address_taken |
| 0x004EE0A8 | collapsed | emitted_local_manual | 16 | 13 | 3 | indirect_call |
| 0x004EE0D3 | collapsed | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x004EE0EB | collapsed | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x004EE0F4 | collapsed | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x004EE0FD | collapsed | emitted_local_manual | 19 | 11 | 8 | direct_call_unsupported |
| 0x004EE130 | collapsed | emitted_local_manual | 19 | 18 | 1 | indirect_call |
| 0x004EE154 | collapsed | emitted_local_manual | 54 | 37 | 21 | pop_without_push |
| 0x004EE1EB | collapsed | emitted_local_manual | 98 | 44 | 54 | frame_slot_unknown |
| 0x004EE32B | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004EE341 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004EE357 | collapsed | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x004EE366 | collapsed | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x004EE375 | collapsed | emitted_local_manual | 9 | 5 | 4 | direct_call_unsupported |
| 0x004EE393 | collapsed | emitted_local_manual | 17 | 14 | 3 | fp_or_vector |
| 0x004EE3BB | collapsed | emitted_local_manual | 23 | 22 | 1 | form_unsupported |
| 0x004EE3F3 | collapsed | emitted_local_manual | 69 | 44 | 25 | fp_or_vector |
| 0x004EE490 | collapsed | manual_function | 38 | 0 | 0 | frame_modified |
| 0x004EE50D | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x004EE523 | collapsed | emitted_local_manual | 18 | 17 | 4 | undefined_value |
| 0x004EE547 | collapsed | emitted_local_manual | 108 | 91 | 20 | pop_without_push |
| 0x004EE64F | collapsed | emitted_local_manual | 130 | 111 | 22 | pop_without_push |
| 0x004EE7A5 | collapsed | manual_function | 116 | 0 | 0 | frame_modified |
| 0x004EE8E5 | collapsed | emitted_local_manual | 43 | 33 | 11 | direct_call_unsupported |
| 0x004EE952 | collapsed | emitted_local_manual | 37 | 18 | 19 | direct_call_unsupported |
| 0x004EE9D0 | collapsed | emitted_local_manual | 58 | 26 | 33 | esp_relative |
| 0x004EEA65 | collapsed | emitted_local_manual | 68 | 46 | 24 | direct_call_unsupported |
| 0x004EEB20 | collapsed | emitted_local_manual | 9 | 4 | 5 | undefined_value |
| 0x004EEB36 | collapsed | emitted_local_manual | 9 | 4 | 5 | undefined_value |
| 0x004EEB4C | collapsed | emitted_local_manual | 159 | 82 | 79 | fp_or_vector |
| 0x004EED00 | collapsed | manual_function | 16 | 0 | 0 | frame_modified |
| 0x004EED3C | collapsed | manual_function | 19 | 0 | 0 | frame_modified |
| 0x004EED8B | collapsed | emitted_local_manual | 81 | 47 | 37 | fp_or_vector |
| 0x004EEE60 | collapsed | manual_function | 91 | 0 | 0 | frame_modified |
| 0x004EEFA6 | collapsed | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x004EEFC8 | collapsed | emitted_local_manual | 24 | 22 | 2 | direct_call_unsupported |
| 0x004EF007 | collapsed | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x004EF031 | collapsed | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x004EF04C | collapsed | emitted_local_manual | 59 | 40 | 19 | frame_slot_unknown |
| 0x004EF0CB | collapsed | emitted_local_manual | 46 | 27 | 19 | frame_slot_unknown |
| 0x004EF131 | collapsed | manual_function | 97 | 0 | 0 | frame_modified |
| 0x004EF20E | collapsed | emitted_local_manual | 81 | 47 | 34 | frame_slot_unknown |
| 0x004EF2C2 | collapsed | emitted_local_manual | 34 | 32 | 3 | atomic_op |
| 0x004EF310 | proc | manual_function | 2 | 0 | 0 | unsupported_control_flow |
| 0x004EF313 | collapsed | emitted_local_manual | 16 | 12 | 4 | atomic_op |
| 0x004EF330 | collapsed | emitted_local_manual | 28 | 25 | 3 | atomic_op |
| 0x004EF36D | collapsed | emitted_local_manual | 19 | 17 | 2 | arg_address_taken |
| 0x004EF38F | collapsed | emitted_local_manual | 30 | 27 | 3 | atomic_op |
| 0x004EF3D0 | collapsed | emitted_local_manual | 32 | 24 | 11 | pop_without_push |
| 0x004EF412 | collapsed | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004EF42C | collapsed | emitted_local_manual | 27 | 23 | 5 | pop_without_push |
| 0x004EF45C | collapsed | emitted_local_manual | 28 | 22 | 8 | pop_without_push |
| 0x004EF493 | collapsed | emitted_local_manual | 12 | 8 | 5 | direct_call_unsupported |
| 0x004EF4AF | collapsed | emitted_local_manual | 51 | 39 | 13 | arg_address_taken |
| 0x004EF552 | collapsed | emitted_local_manual | 80 | 40 | 40 | frame_slot_unknown |
| 0x004EF629 | collapsed | emitted_local_manual | 74 | 61 | 18 | undefined_value |
| 0x004EF6E3 | collapsed | emitted_local_manual | 43 | 34 | 11 | direct_call_unsupported |
| 0x004EF74E | collapsed | emitted_local_manual | 44 | 34 | 11 | arg_address_taken |
| 0x004EF7BD | collapsed | emitted_local_manual | 232 | 109 | 123 | frame_slot_unknown |
| 0x004EFA56 | collapsed | manual_function | 17 | 0 | 0 | frame_modified |
| 0x004EFA89 | collapsed | manual_function | 18 | 0 | 0 | frame_modified |
| 0x004EFABF | collapsed | manual_function | 18 | 0 | 0 | frame_modified |
| 0x004EFAF5 | collapsed | manual_function | 19 | 0 | 0 | frame_modified |
| 0x004EFB2E | collapsed | manual_function | 11 | 0 | 0 | frame_modified |
| 0x004EFB42 | proc | manual_function | 4 | 0 | 0 | frame_register_read |
| 0x004EFB51 | proc | manual_function | 4 | 0 | 0 | frame_register_read |
| 0x004EFB60 | collapsed | emitted_local_manual | 37 | 22 | 15 | direct_call_unsupported |
| 0x004EFBD0 | collapsed | emitted_local_manual | 55 | 45 | 11 | flag_producer_unsupported |
| 0x004EFC58 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004EFC63 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004EFC8A | collapsed | emitted_local_manual | 46 | 43 | 3 | pop_without_push |
| 0x004EFCE9 | collapsed | emitted_local_manual | 23 | 19 | 4 | direct_call_unsupported |
| 0x004EFD38 | collapsed | manual_function | 63 | 0 | 0 | frame_modified |
| 0x004EFE14 | collapsed | emitted_local_manual | 22 | 20 | 2 | direct_call_unsupported |
| 0x004EFE59 | collapsed | manual_function | 28 | 0 | 0 | unsupported_control_flow |
| 0x004EFEAE | collapsed | emitted_local_manual | 19 | 17 | 3 | pop_without_push |
| 0x004EFED7 | collapsed | emitted_local_manual | 5 | 3 | 2 | direct_call_unsupported |
| 0x004EFEE8 | collapsed | emitted_local_manual | 49 | 42 | 11 | undefined_value |
| 0x004EFF5E | collapsed | emitted_local_manual | 22 | 11 | 11 | direct_call_unsupported |
| 0x004EFF86 | label | emitted_local_manual | 2 | 0 | 2 | direct_call_unsupported |
| 0x004EFFA7 | collapsed | manual_function | 125 | 0 | 0 | frame_modified |
| 0x004F0143 | collapsed | manual_function | 146 | 0 | 0 | frame_modified |
| 0x004F02C2 | collapsed | manual_function | 55 | 0 | 0 | unsupported_control_flow |
| 0x004F0354 | collapsed | emitted_local_manual | 42 | 34 | 8 | direct_call_unsupported |
| 0x004F03C2 | collapsed | emitted_local_manual | 92 | 80 | 15 | direct_call_unsupported |
| 0x004F04C9 | collapsed | emitted_local_manual | 269 | 215 | 57 | direct_call_unsupported |
| 0x004F083E | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004F085B | collapsed | emitted_local_manual | 85 | 81 | 4 | direct_call_unsupported |
| 0x004F0941 | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_call |
| 0x004F094A | collapsed | emitted_local_manual | 2 | 1 | 1 | indirect_call |
| 0x004F0953 | collapsed | emitted_local_manual | 9 | 7 | 2 | indirect_call |
| 0x004F096D | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004F0973 | collapsed | emitted_local_manual | 16 | 11 | 5 | indirect_call |
| 0x004F09A7 | collapsed | emitted_local_manual | 10 | 8 | 2 | indirect_call |
| 0x004F09C4 | collapsed | emitted_local_manual | 15 | 11 | 4 | indirect_call |
| 0x004F0A01 | collapsed | emitted_local_manual | 51 | 28 | 23 | direct_call_unsupported |
| 0x004F0AB5 | collapsed | emitted_local_manual | 46 | 28 | 18 | pop_without_push |
| 0x004F0B2E | collapsed | emitted_local_manual | 12 | 7 | 5 | direct_call_unsupported |
| 0x004F0B48 | collapsed | emitted_local_manual | 108 | 64 | 44 | direct_call_unsupported |
| 0x004F0C77 | collapsed | emitted_local_manual | 34 | 26 | 9 | indirect_call |
| 0x004F0CE5 | collapsed | emitted_local_manual | 110 | 80 | 31 | indirect_call |
| 0x004F0E60 | collapsed | manual_function | 18 | 0 | 0 | frame_modified |
| 0x004F0E99 | collapsed | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x004F0EAC | collapsed | manual_function | 17 | 0 | 0 | unsupported_control_flow |
| 0x004F0EE4 | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004F0F00 | collapsed | manual_function | 34 | 0 | 0 | frame_modified |
| 0x004F0F4F | collapsed | emitted_local_manual | 57 | 36 | 21 | form_unsupported |
| 0x004F110F | proc | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x004F1230 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x004F1275 | collapsed | manual_function | 11 | 0 | 0 | frame_modified |
| 0x004F1290 | collapsed | emitted_local_manual | 131 | 112 | 21 | direct_call_unsupported |
| 0x004F141F | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004F142E | collapsed | emitted_local_manual | 76 | 47 | 30 | form_unsupported |
| 0x004F1557 | proc | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004F157C | collapsed | manual_function | 16 | 0 | 0 | unsupported_control_flow |
| 0x004F15A9 | collapsed | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x004F15B9 | collapsed | emitted_local_manual | 29 | 28 | 1 | op_unsupported |
| 0x004F15FB | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x004F160E | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x004F1621 | collapsed | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004F1644 | proc | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x004F1654 | collapsed | emitted_local_manual | 105 | 47 | 58 | fp_or_vector |
| 0x004F1769 | collapsed | emitted_local_manual | 178 | 117 | 63 | fp_or_vector |
| 0x004F1A35 | collapsed | emitted_local_manual | 49 | 38 | 11 | direct_call_unsupported |
| 0x004F1AA9 | collapsed | emitted_local_manual | 60 | 55 | 7 | undefined_value |
| 0x004F1B2B | collapsed | emitted_local_manual | 16 | 12 | 4 | fp_or_vector |
| 0x004F1B47 | collapsed | emitted_local_manual | 27 | 21 | 6 | arg_address_taken |
| 0x004F1B89 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004F1BA3 | collapsed | emitted_local_manual | 16 | 11 | 7 | undefined_value |
| 0x004F1BC2 | collapsed | emitted_local_manual | 10 | 7 | 3 | pop_without_push |
| 0x004F1BD5 | collapsed | emitted_local_manual | 10 | 7 | 3 | pop_without_push |
| 0x004F1BE8 | collapsed | manual_function | 142 | 0 | 0 | unsupported_control_flow |
| 0x004F1D49 | collapsed | emitted_local_manual | 84 | 64 | 22 | direct_call_unsupported |
| 0x004F1E10 | collapsed | emitted_local_manual | 13 | 12 | 1 | direct_call_unsupported |
| 0x004F1E30 | collapsed | emitted_local_manual | 327 | 280 | 52 | direct_call_unsupported |
| 0x004F21A6 | collapsed | emitted_local_manual | 102 | 90 | 12 | direct_call_unsupported |
| 0x004F22A9 | collapsed | emitted_local_manual | 80 | 60 | 23 | direct_call_unsupported |
| 0x004F236A | collapsed | emitted_local_manual | 97 | 77 | 23 | direct_call_unsupported |
| 0x004F2457 | collapsed | emitted_local_manual | 49 | 45 | 4 | direct_call_unsupported |
| 0x004F24DF | collapsed | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x004F2502 | collapsed | emitted_local_manual | 13 | 8 | 7 | pop_without_push |
| 0x004F2525 | collapsed | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x004F2550 | collapsed | emitted_local_manual | 30 | 14 | 19 | fp_or_vector |
| 0x004F25B7 | collapsed | emitted_local_manual | 45 | 18 | 30 | fp_or_vector |
| 0x004F2643 | label | emitted_local_manual | 4 | 1 | 3 | fp_or_vector |
| 0x004F264D | label | emitted_local_manual | 2 | 0 | 2 | direct_call_unsupported |
| 0x004F2654 | label | emitted_local_manual | 5 | 1 | 4 | fp_or_vector |
| 0x004F2662 | label | emitted_local_manual | 6 | 1 | 6 | fp_or_vector |
| 0x004F267F | label | emitted_local_manual | 3 | 1 | 2 | fp_or_vector |
| 0x004F268D | label | emitted_local_manual | 7 | 0 | 7 | fp_or_vector |
| 0x004F26AD | label | emitted_local_manual | 3 | 1 | 2 | fp_or_vector |
| 0x004F26B7 | label | emitted_local_manual | 11 | 0 | 11 | fp_or_vector |
| 0x004F26EC | label | emitted_local_manual | 3 | 1 | 2 | fp_or_vector |
| 0x004F26F6 | label | emitted_local_manual | 8 | 0 | 8 | fp_or_vector |
| 0x004F2709 | collapsed | emitted_local_manual | 3 | 2 | 1 | frame_slot_unknown |
| 0x004F2719 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004F2720 | collapsed | emitted_local_manual | 9 | 7 | 2 | undefined_value |
| 0x004F2737 | collapsed | emitted_local_manual | 23 | 16 | 7 | fp_or_vector |
| 0x004F2780 | collapsed | emitted_local_manual | 11 | 1 | 10 | fp_or_vector |
| 0x004F2795 | collapsed | emitted_local_manual | 6 | 3 | 3 | esp_relative |
| 0x004F27AC | collapsed | emitted_local_manual | 7 | 4 | 3 | flag_producer_unsupported |
| 0x004F27C5 | collapsed | emitted_local_manual | 21 | 15 | 6 | esp_relative |
| 0x004F2808 | collapsed | emitted_local_manual | 7 | 5 | 2 | esp_relative |
| 0x004F2855 | collapsed | emitted_local_manual | 6 | 3 | 3 | esp_relative |
| 0x004F2869 | collapsed | emitted_local_manual | 57 | 19 | 38 | fp_or_vector |
| 0x004F2910 | collapsed | manual_function | 10 | 0 | 0 | frame_modified |
| 0x004F2929 | collapsed | manual_function | 645 | 0 | 0 | frame_register_read |
| 0x004F3470 | label | emitted_local_manual | 6 | 1 | 5 | fp_or_vector |
| 0x004F3481 | label | emitted_local_manual | 18 | 3 | 17 | fp_or_vector |
| 0x004F34B6 | label | emitted_local_manual | 10 | 4 | 7 | fp_or_vector |
| 0x004F34CE | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004F34D3 | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004F34D8 | label | emitted_local_manual | 5 | 1 | 4 | fp_or_vector |
| 0x004F34EA | label | emitted_local_manual | 9 | 1 | 8 | fp_or_vector |
| 0x004F3504 | label | emitted_local_manual | 4 | 1 | 3 | fp_or_vector |
| 0x004F3514 | label | emitted_local_manual | 3 | 2 | 2 | undefined_value |
| 0x004F3519 | label | emitted_local_manual | 2 | 0 | 2 | fp_or_vector |
| 0x004F351D | label | emitted_local_manual | 6 | 2 | 5 | fp_or_vector |
| 0x004F3528 | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004F352D | label | emitted_local_manual | 19 | 4 | 15 | fp_or_vector |
| 0x004F3547 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004F3562 | label | emitted_local_manual | 2 | 0 | 2 | fp_or_vector |
| 0x004F3569 | label | emitted_local_manual | 2 | 0 | 2 | fp_or_vector |
| 0x004F3592 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004F359F | label | emitted_local_manual | 5 | 1 | 4 | fp_or_vector |
| 0x004F35B1 | label | emitted_local_manual | 5 | 2 | 4 | fp_or_vector |
| 0x004F35BE | collapsed | emitted_local_manual | 41 | 4 | 38 | fp_or_vector |
| 0x004F3601 | collapsed | emitted_local_manual | 17 | 1 | 16 | fp_or_vector |
| 0x004F3626 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004F3627 | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004F362E | collapsed | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004F3635 | collapsed | manual_function | 20 | 0 | 0 | frame_register_read |
| 0x004F3667 | collapsed | emitted_local_manual | 52 | 26 | 26 | fp_or_vector |
| 0x004F36D1 | collapsed | emitted_local_manual | 114 | 43 | 72 | fp_or_vector |
| 0x004F37FC | collapsed | emitted_local_manual | 18 | 13 | 5 | flag_producer_unsupported |
| 0x004F382B | collapsed | emitted_local_manual | 42 | 31 | 12 | undefined_value |
| 0x004F388F | proc | emitted_local_manual | 129 | 106 | 23 | arg_address_taken |
| 0x004F3A1F | collapsed | emitted_local_manual | 52 | 33 | 19 | direct_call_unsupported |
| 0x004F3AC3 | collapsed | emitted_local_manual | 40 | 36 | 4 | direct_call_unsupported |
| 0x004F3B3F | collapsed | emitted_local_manual | 161 | 135 | 27 | direct_call_unsupported |
| 0x004F3D28 | collapsed | emitted_local_manual | 120 | 79 | 41 | direct_call_unsupported |
| 0x004F3E92 | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004F3EC2 | collapsed | emitted_local_manual | 8 | 6 | 2 | direct_call_unsupported |
| 0x004F3EE0 | collapsed | emitted_local_manual | 58 | 47 | 11 | indirect_call |
| 0x004F3F6F | collapsed | emitted_local_manual | 61 | 50 | 13 | indirect_call |
| 0x004F4008 | collapsed | emitted_local_manual | 111 | 82 | 30 | direct_call_unsupported |
| 0x004F4153 | collapsed | emitted_local_manual | 37 | 28 | 10 | pop_without_push |
| 0x004F41A0 | collapsed | emitted_local_manual | 39 | 21 | 18 | direct_call_unsupported |
| 0x004F4219 | collapsed | emitted_local_manual | 97 | 84 | 13 | arg_address_taken |
| 0x004F432E | collapsed | emitted_local_manual | 19 | 16 | 3 | pop_without_push |
| 0x004F4360 | collapsed | emitted_local_manual | 48 | 43 | 8 | flag_producer_unsupported |
| 0x004F43C1 | collapsed | emitted_local_manual | 28 | 25 | 3 | direct_call_unsupported |
| 0x004F4406 | collapsed | emitted_local_manual | 30 | 28 | 2 | direct_call_unsupported |
| 0x004F4452 | collapsed | emitted_local_manual | 32 | 28 | 4 | pop_without_push |
| 0x004F44A0 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x004F44D3 | collapsed | emitted_local_manual | 28 | 24 | 6 | pop_without_push |
| 0x004F450C | collapsed | emitted_local_manual | 72 | 55 | 19 | direct_call_unsupported |
| 0x004F45CC | collapsed | emitted_local_manual | 25 | 21 | 4 | direct_call_unsupported |
| 0x004F4620 | collapsed | emitted_local_manual | 46 | 41 | 6 | esp_relative |
| 0x004F46AB | collapsed | emitted_local_manual | 131 | 110 | 25 | direct_call_unsupported |
| 0x004F480F | collapsed | emitted_local_manual | 23 | 18 | 7 | pop_without_push |
| 0x004F4842 | collapsed | emitted_local_manual | 756 | 418 | 376 | undefined_value |
| 0x004F544A | collapsed | emitted_local_manual | 197 | 176 | 25 | direct_call_unsupported |
| 0x004F5675 | collapsed | emitted_local_manual | 17 | 10 | 7 | push_cross_block |
| 0x004F56A0 | collapsed | emitted_local_manual | 242 | 215 | 32 | direct_call_unsupported |
| 0x004F593D | collapsed | emitted_local_manual | 17 | 10 | 7 | push_cross_block |
| 0x004F5968 | collapsed | emitted_local_manual | 26 | 21 | 7 | pop_without_push |
| 0x004F59B2 | collapsed | emitted_local_manual | 35 | 25 | 13 | pop_without_push |
| 0x004F5A09 | collapsed | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x004F5A20 | collapsed | emitted_local_manual | 64 | 37 | 27 | direct_call_unsupported |
| 0x004F5AE2 | collapsed | emitted_local_manual | 21 | 14 | 8 | pop_without_push |
| 0x004F5B20 | collapsed | emitted_local_manual | 20 | 11 | 9 | fp_or_vector |
| 0x004F5B5E | collapsed | emitted_local_manual | 17 | 12 | 5 | fp_or_vector |
| 0x004F5B9B | collapsed | emitted_local_manual | 20 | 14 | 6 | direct_call_unsupported |
| 0x004F5BDC | collapsed | emitted_local_manual | 1 | 0 | 1 | frame_slot_unknown |
| 0x004F5BE3 | collapsed | emitted_local_manual | 99 | 32 | 70 | fp_or_vector |
| 0x004F5D2A | collapsed | emitted_local_manual | 16 | 11 | 5 | direct_call_unsupported |
| 0x004F5D5D | collapsed | emitted_local_manual | 22 | 15 | 7 | form_unsupported |
| 0x004F5D99 | collapsed | emitted_local_manual | 69 | 53 | 16 | pop_without_push |
| 0x004F5E40 | collapsed | emitted_local_manual | 70 | 60 | 10 | arg_address_taken |
| 0x004F5EF8 | collapsed | emitted_local_manual | 592 | 448 | 169 | undefined_value |
| 0x004F65D4 | collapsed | emitted_local_manual | 18 | 16 | 2 | arg_address_taken |
| 0x004F660C | collapsed | emitted_local_manual | 10 | 7 | 3 | pop_without_push |
| 0x004F661F | collapsed | emitted_local_manual | 830 | 651 | 182 | arg_address_taken |
| 0x004F6E1E | collapsed | emitted_local_manual | 188 | 102 | 87 | direct_call_unsupported |
| 0x004F7195 | collapsed | emitted_local_manual | 49 | 37 | 13 | pop_without_push |
| 0x004F7212 | collapsed | emitted_local_manual | 40 | 30 | 11 | direct_call_unsupported |
| 0x004F727B | collapsed | emitted_local_manual | 192 | 157 | 36 | direct_call_unsupported |
| 0x004F746B | collapsed | emitted_local_manual | 88 | 62 | 27 | direct_call_unsupported |
| 0x004F7569 | collapsed | emitted_local_manual | 346 | 278 | 69 | direct_call_unsupported |
| 0x004F78C9 | collapsed | emitted_local_manual | 291 | 255 | 40 | direct_call_unsupported |
| 0x004F7C70 | collapsed | emitted_local_manual | 35 | 22 | 13 | push_cross_block |
| 0x004F7CB6 | collapsed | emitted_local_manual | 49 | 38 | 14 | pop_without_push |
| 0x004F7D18 | collapsed | emitted_local_manual | 55 | 42 | 13 | pop_without_push |
| 0x004F7D9C | collapsed | emitted_auto | 17 | 17 | 0 | - |
| 0x004F7DC1 | collapsed | emitted_local_manual | 23 | 20 | 5 | undefined_value |
| 0x004F7DF2 | collapsed | emitted_local_manual | 13 | 13 | 1 | undefined_value |
| 0x004F7E0D | collapsed | emitted_local_manual | 58 | 41 | 17 | direct_call_unsupported |
| 0x004F7EB4 | collapsed | emitted_local_manual | 40 | 30 | 11 | pop_without_push |
| 0x004F7F0F | collapsed | emitted_local_manual | 179 | 129 | 51 | pop_without_push |
| 0x004F80E0 | collapsed | emitted_local_manual | 78 | 52 | 26 | pop_without_push |
| 0x004F81A0 | collapsed | emitted_local_manual | 38 | 29 | 9 | direct_call_unsupported |
| 0x004F8207 | collapsed | emitted_local_manual | 23 | 17 | 6 | direct_call_unsupported |
| 0x004F8243 | collapsed | emitted_local_manual | 176 | 154 | 23 | direct_call_unsupported |
| 0x004F8434 | collapsed | emitted_local_manual | 1786 | 980 | 807 | undefined_value |
| 0x004F9988 | collapsed | manual_function | 92 | 0 | 0 | frame_modified |
| 0x004F9A6F | collapsed | emitted_local_manual | 23 | 19 | 4 | arg_address_taken |
| 0x004F9AB0 | collapsed | emitted_local_manual | 33 | 20 | 13 | push_cross_block |
| 0x004F9AF0 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x004F9B0E | collapsed | emitted_local_manual | 90 | 17 | 73 | fp_or_vector |
| 0x004F9CA0 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x004F9CBE | collapsed | emitted_local_manual | 97 | 20 | 77 | fp_or_vector |
| 0x004F9E68 | collapsed | manual_function | 190 | 0 | 0 | frame_modified |
| 0x004FA04F | collapsed | emitted_local_manual | 25 | 21 | 4 | arg_address_taken |
| 0x004FA095 | collapsed | emitted_auto | 15 | 15 | 0 | - |
| 0x004FA0B2 | collapsed | emitted_local_manual | 91 | 40 | 51 | fp_or_vector |
| 0x004FA18A | collapsed | emitted_local_manual | 107 | 98 | 11 | pop_without_push |
| 0x004FA2D4 | collapsed | emitted_local_manual | 10 | 8 | 2 | indirect_call |
| 0x004FA2F2 | collapsed | emitted_local_manual | 15 | 10 | 5 | direct_call_unsupported |
| 0x004FA325 | collapsed | emitted_local_manual | 13 | 12 | 1 | op_unsupported |
| 0x004FA346 | collapsed | emitted_auto | 16 | 16 | 0 | - |
| 0x004FA36C | collapsed | emitted_local_manual | 150 | 108 | 43 | direct_call_unsupported |
| 0x004FA51B | collapsed | emitted_local_manual | 19 | 11 | 8 | direct_call_unsupported |
| 0x004FA554 | collapsed | emitted_local_manual | 155 | 121 | 37 | direct_call_unsupported |
| 0x004FA700 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x004FA70F | collapsed | emitted_local_manual | 52 | 44 | 10 | direct_call_unsupported |
| 0x004FA791 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FA798 | proc | emitted_local_manual | 15 | 10 | 6 | pop_without_push |
| 0x004FA7BA | collapsed | emitted_auto | 3 | 3 | 0 | - |
| 0x004FA7C3 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x004FA7CD | collapsed | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x004FA7F4 | collapsed | emitted_local_manual | 11 | 10 | 1 | atomic_op |
| 0x004FA80E | collapsed | emitted_auto | 14 | 14 | 0 | - |
| 0x004FA82C | collapsed | emitted_local_manual | 16 | 13 | 4 | op_unsupported |
| 0x004FA84C | collapsed | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x004FA871 | collapsed | emitted_local_manual | 6 | 5 | 1 | atomic_op |
| 0x004FA880 | collapsed | emitted_local_manual | 6 | 5 | 1 | atomic_op |
| 0x004FA88F | proc | emitted_local_manual | 7 | 6 | 1 | atomic_op |
| 0x004FA89F | collapsed | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x004FA8EE | collapsed | emitted_local_manual | 5 | 3 | 2 | direct_call_unsupported |
| 0x004FA907 | collapsed | emitted_local_manual | 14 | 9 | 6 | atomic_op |
| 0x004FA92F | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_call |
| 0x004FA94B | proc | emitted_local_manual | 3 | 2 | 1 | indirect_call |
| 0x004FA958 | proc | emitted_local_manual | 7 | 5 | 2 | direct_call_unsupported |
| 0x004FA96B | collapsed | emitted_local_manual | 19 | 14 | 8 | undefined_value |
| 0x004FA993 | collapsed | emitted_local_manual | 45 | 37 | 11 | pop_without_push |
| 0x004FA9F3 | collapsed | emitted_local_manual | 60 | 55 | 5 | op_unsupported |
| 0x004FAA8C | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FAAA9 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004FAAAA | proc | emitted_local_manual | 12 | 11 | 2 | direct_call_unsupported |
| 0x004FAACA | collapsed | emitted_local_manual | 8 | 7 | 1 | op_unsupported |
| 0x004FAADF | collapsed | emitted_local_manual | 6 | 4 | 2 | atomic_op |
| 0x004FAAF1 | collapsed | emitted_local_manual | 5 | 3 | 2 | atomic_op |
| 0x004FAB03 | collapsed | emitted_local_manual | 5 | 4 | 1 | atomic_op |
| 0x004FAB11 | collapsed | emitted_local_manual | 43 | 32 | 14 | op_unsupported |
| 0x004FAB7E | collapsed | emitted_local_manual | 77 | 45 | 32 | frame_slot_unknown |
| 0x004FAC2C | collapsed | emitted_auto | 15 | 15 | 0 | - |
| 0x004FAC4E | collapsed | emitted_local_manual | 20 | 17 | 4 | atomic_op |
| 0x004FAC72 | collapsed | emitted_local_manual | 33 | 28 | 6 | flag_producer_unsupported |
| 0x004FACBA | collapsed | emitted_auto | 23 | 23 | 0 | - |
| 0x004FACF1 | collapsed | emitted_local_manual | 23 | 22 | 1 | undefined_value |
| 0x004FAD25 | collapsed | emitted_auto | 25 | 25 | 0 | - |
| 0x004FAD63 | collapsed | emitted_local_manual | 24 | 23 | 1 | undefined_value |
| 0x004FAD97 | collapsed | emitted_local_manual | 29 | 23 | 6 | direct_call_unsupported |
| 0x004FADD7 | collapsed | emitted_auto | 23 | 23 | 0 | - |
| 0x004FAE09 | collapsed | emitted_local_manual | 18 | 18 | 1 | undefined_value |
| 0x004FAE2A | collapsed | emitted_local_manual | 34 | 30 | 6 | pop_without_push |
| 0x004FAE6F | proc | emitted_local_manual | 15 | 10 | 6 | pop_without_push |
| 0x004FAE91 | collapsed | emitted_local_manual | 15 | 14 | 2 | direct_call_unsupported |
| 0x004FAEBD | collapsed | emitted_local_manual | 13 | 8 | 5 | pop_without_push |
| 0x004FAEDA | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x004FAEF5 | collapsed | emitted_local_manual | 135 | 89 | 46 | direct_call_unsupported |
| 0x004FB06D | collapsed | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x004FB099 | collapsed | emitted_local_manual | 14 | 12 | 2 | atomic_op |
| 0x004FB0C3 | collapsed | emitted_local_manual | 30 | 27 | 3 | indirect_call |
| 0x004FB109 | collapsed | emitted_local_manual | 31 | 21 | 12 | direct_call_unsupported |
| 0x004FB15C | collapsed | emitted_local_manual | 31 | 27 | 4 | indirect_call |
| 0x004FB1A7 | collapsed | emitted_local_manual | 13 | 7 | 6 | pop_without_push |
| 0x004FB1C8 | collapsed | emitted_local_manual | 25 | 18 | 7 | direct_call_unsupported |
| 0x004FB200 | collapsed | emitted_local_manual | 31 | 22 | 11 | undefined_value |
| 0x004FB256 | collapsed | emitted_local_manual | 53 | 44 | 13 | undefined_value |
| 0x004FB2DA | collapsed | emitted_local_manual | 33 | 27 | 6 | direct_call_unsupported |
| 0x004FB332 | collapsed | emitted_local_manual | 55 | 42 | 13 | pop_without_push |
| 0x004FB3C5 | collapsed | emitted_local_manual | 51 | 48 | 4 | direct_call_unsupported |
| 0x004FB444 | collapsed | emitted_local_manual | 21 | 17 | 4 | pop_without_push |
| 0x004FB47C | collapsed | emitted_local_manual | 27 | 22 | 7 | pop_without_push |
| 0x004FB4C2 | collapsed | emitted_local_manual | 27 | 15 | 12 | direct_call_unsupported |
| 0x004FB50D | collapsed | emitted_local_manual | 20 | 15 | 5 | direct_call_unsupported |
| 0x004FB546 | collapsed | emitted_local_manual | 25 | 20 | 5 | direct_call_unsupported |
| 0x004FB588 | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FB5A5 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x004FB5CE | collapsed | emitted_local_manual | 16 | 9 | 7 | direct_call_unsupported |
| 0x004FB5F3 | collapsed | emitted_local_manual | 45 | 41 | 4 | direct_call_unsupported |
| 0x004FB684 | collapsed | emitted_local_manual | 41 | 29 | 12 | indirect_call |
| 0x004FB6F9 | collapsed | emitted_local_manual | 26 | 21 | 5 | direct_call_unsupported |
| 0x004FB740 | collapsed | emitted_local_manual | 60 | 38 | 24 | arg_address_taken |
| 0x004FB7EB | collapsed | emitted_local_manual | 27 | 20 | 8 | direct_call_unsupported |
| 0x004FB82F | collapsed | emitted_local_manual | 44 | 24 | 20 | direct_call_unsupported |
| 0x004FB891 | collapsed | emitted_local_manual | 17 | 16 | 1 | undefined_value |
| 0x004FB8B9 | collapsed | emitted_local_manual | 17 | 12 | 5 | direct_call_unsupported |
| 0x004FB8DB | collapsed | emitted_local_manual | 12 | 9 | 5 | undefined_value |
| 0x004FB8F3 | collapsed | emitted_local_manual | 44 | 28 | 16 | direct_call_unsupported |
| 0x004FB95C | collapsed | emitted_local_manual | 30 | 25 | 5 | direct_call_unsupported |
| 0x004FB999 | collapsed | manual_function | 24 | 0 | 0 | frame_modified |
| 0x004FB9A7 | collapsed | emitted_local_manual | 26 | 22 | 5 | arg_address_taken |
| 0x004FB9E2 | collapsed | emitted_local_manual | 22 | 18 | 5 | arg_address_taken |
| 0x004FBA15 | collapsed | emitted_local_manual | 133 | 87 | 46 | direct_call_unsupported |
| 0x004FBBE4 | collapsed | emitted_auto | 2 | 2 | 0 | - |
| 0x004FBBEB | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FBBEF | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x004FBBF2 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004FBBF5 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004FBC51 | collapsed | emitted_local_manual | 31 | 20 | 11 | direct_call_unsupported |
| 0x004FBCBB | collapsed | emitted_local_manual | 39 | 29 | 10 | direct_call_unsupported |
| 0x004FBD25 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FBD42 | collapsed | emitted_local_manual | 74 | 58 | 19 | direct_call_unsupported |
| 0x004FBE20 | collapsed | emitted_local_manual | 35 | 24 | 11 | pop_without_push |
| 0x004FBE6E | collapsed | emitted_local_manual | 39 | 28 | 12 | direct_call_unsupported |
| 0x004FBED2 | collapsed | emitted_local_manual | 103 | 85 | 21 | indirect_call |
| 0x004FBFD9 | collapsed | emitted_local_manual | 51 | 31 | 23 | pop_without_push |
| 0x004FC05C | collapsed | emitted_local_manual | 21 | 14 | 7 | direct_call_unsupported |
| 0x004FC08F | collapsed | emitted_local_manual | 54 | 26 | 28 | direct_call_unsupported |
| 0x004FC124 | collapsed | emitted_local_manual | 44 | 35 | 9 | direct_call_unsupported |
| 0x004FC193 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FC1B0 | collapsed | emitted_local_manual | 26 | 19 | 7 | direct_call_unsupported |
| 0x004FC1F7 | collapsed | emitted_local_manual | 18 | 12 | 6 | direct_call_unsupported |
| 0x004FC221 | collapsed | emitted_local_manual | 43 | 17 | 26 | frame_slot_unknown |
| 0x004FC2A4 | collapsed | emitted_local_manual | 103 | 71 | 32 | indirect_call |
| 0x004FC3B2 | collapsed | emitted_local_manual | 12 | 9 | 3 | atomic_op |
| 0x004FC3CF | collapsed | emitted_local_manual | 110 | 97 | 16 | direct_call_unsupported |
| 0x004FC4FC | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004FC51D | collapsed | emitted_local_manual | 3 | 1 | 2 | direct_call_unsupported |
| 0x004FC529 | collapsed | emitted_local_manual | 47 | 36 | 12 | direct_call_unsupported |
| 0x004FC5A8 | collapsed | emitted_local_manual | 56 | 41 | 15 | direct_call_unsupported |
| 0x004FC63D | collapsed | emitted_local_manual | 18 | 13 | 5 | direct_call_unsupported |
| 0x004FC665 | collapsed | emitted_local_manual | 50 | 37 | 15 | direct_call_unsupported |
| 0x004FC6E8 | collapsed | emitted_local_manual | 124 | 83 | 41 | frame_slot_unknown |
| 0x004FC852 | collapsed | emitted_local_manual | 14 | 10 | 4 | undefined_value |
| 0x004FC878 | collapsed | emitted_local_manual | 67 | 50 | 20 | pop_without_push |
| 0x004FC925 | collapsed | emitted_local_manual | 33 | 27 | 6 | direct_call_unsupported |
| 0x004FC981 | collapsed | emitted_local_manual | 21 | 18 | 3 | direct_call_unsupported |
| 0x004FC9B3 | collapsed | emitted_local_manual | 45 | 35 | 15 | undefined_value |
| 0x004FCA38 | collapsed | emitted_local_manual | 19 | 15 | 4 | direct_call_unsupported |
| 0x004FCA68 | collapsed | emitted_local_manual | 11 | 6 | 6 | atomic_op |
| 0x004FCA84 | collapsed | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x004FCA97 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004FCA9E | collapsed | emitted_local_manual | 16 | 14 | 2 | direct_call_unsupported |
| 0x004FCAC3 | collapsed | emitted_local_manual | 19 | 16 | 4 | direct_call_unsupported |
| 0x004FCADB | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FCADF | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004FCAF1 | collapsed | emitted_local_manual | 5 | 4 | 1 | atomic_op |
| 0x004FCAFC | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x004FCB0A | proc | emitted_local_manual | 5 | 4 | 1 | indirect_call |
| 0x004FCB1A | collapsed | emitted_local_manual | 13 | 9 | 4 | undefined_value |
| 0x004FCB39 | collapsed | emitted_local_manual | 10 | 9 | 1 | indirect_call |
| 0x004FCB55 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x004FCB64 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FCB68 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FCB6C | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FCB70 | collapsed | emitted_auto | 7 | 7 | 0 | - |
| 0x004FCB7F | collapsed | emitted_local_manual | 27 | 21 | 8 | atomic_op |
| 0x004FCBB8 | collapsed | emitted_local_manual | 18 | 14 | 4 | atomic_op |
| 0x004FCBE0 | collapsed | emitted_local_manual | 45 | 34 | 14 | op_unsupported |
| 0x004FCC53 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004FCC64 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004FCC75 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004FCC86 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x004FCC97 | collapsed | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x004FCCA8 | collapsed | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x004FCCB9 | collapsed | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x004FCCCA | collapsed | emitted_local_manual | 6 | 4 | 2 | direct_call_unsupported |
| 0x004FCCFE | collapsed | emitted_local_manual | 90 | 79 | 11 | direct_call_unsupported |
| 0x004FCDDF | collapsed | emitted_local_manual | 27 | 25 | 3 | pop_without_push |
| 0x004FCE16 | collapsed | emitted_local_manual | 39 | 31 | 8 | pop_without_push |
| 0x004FCE78 | collapsed | emitted_local_manual | 20 | 16 | 4 | direct_call_unsupported |
| 0x004FCEAC | collapsed | emitted_local_manual | 16 | 15 | 2 | direct_call_unsupported |
| 0x004FCEDB | proc | emitted_local_manual | 20 | 19 | 3 | undefined_value |
| 0x004FCEE3 | collapsed | emitted_local_manual | 26 | 22 | 6 | pop_without_push |
| 0x004FCF1B | collapsed | emitted_local_manual | 25 | 17 | 10 | pop_without_push |
| 0x004FCF4D | collapsed | emitted_local_manual | 11 | 5 | 6 | pop_without_push |
| 0x004FCF66 | collapsed | emitted_local_manual | 21 | 17 | 4 | atomic_op |
| 0x004FCF98 | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x004FCFB0 | collapsed | emitted_local_manual | 65 | 51 | 14 | direct_call_unsupported |
| 0x004FD063 | collapsed | emitted_local_manual | 29 | 27 | 3 | direct_call_unsupported |
| 0x004FD0A3 | collapsed | emitted_local_manual | 36 | 27 | 13 | pop_without_push |
| 0x004FD103 | collapsed | emitted_local_manual | 124 | 105 | 22 | atomic_op |
| 0x004FD254 | collapsed | emitted_local_manual | 68 | 46 | 22 | direct_call_unsupported |
| 0x004FD2F3 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x004FD2FB | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004FD306 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x004FD30E | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x004FD319 | collapsed | emitted_local_manual | 10 | 9 | 1 | op_unsupported |
| 0x004FD32D | collapsed | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x004FD33E | collapsed | emitted_local_manual | 44 | 31 | 13 | direct_call_unsupported |
| 0x004FD3C0 | collapsed | emitted_local_manual | 28 | 20 | 10 | direct_call_unsupported |
| 0x004FD3FE | collapsed | emitted_local_manual | 11 | 9 | 3 | direct_call_unsupported |
| 0x004FD419 | collapsed | emitted_local_manual | 93 | 46 | 47 | frame_slot_unknown |
| 0x004FD54E | label | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x004FD553 | collapsed | emitted_local_manual | 34 | 27 | 8 | direct_call_unsupported |
| 0x004FD5B0 | collapsed | emitted_local_manual | 54 | 37 | 18 | direct_call_unsupported |
| 0x004FD62B | collapsed | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x004FD673 | collapsed | manual_function | 22 | 0 | 0 | frame_modified |
| 0x004FD681 | collapsed | emitted_local_manual | 100 | 81 | 22 | indirect_call |
| 0x004FD77C | collapsed | emitted_local_manual | 38 | 28 | 12 | direct_call_unsupported |
| 0x004FD7D9 | collapsed | emitted_local_manual | 15 | 10 | 5 | direct_call_unsupported |
| 0x004FD7FC | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004FD803 | collapsed | emitted_local_manual | 17 | 12 | 6 | atomic_op |
| 0x004FD827 | collapsed | emitted_local_manual | 25 | 22 | 5 | undefined_value |
| 0x004FD85B | collapsed | emitted_local_manual | 18 | 12 | 6 | direct_call_unsupported |
| 0x004FD88A | collapsed | emitted_local_manual | 74 | 53 | 24 | direct_call_unsupported |
| 0x004FD945 | collapsed | emitted_local_manual | 71 | 53 | 18 | direct_call_unsupported |
| 0x004FDA06 | collapsed | emitted_local_manual | 50 | 37 | 14 | direct_call_unsupported |
| 0x004FDAA9 | collapsed | emitted_local_manual | 35 | 24 | 15 | direct_call_unsupported |
| 0x004FDB0E | collapsed | emitted_local_manual | 21 | 16 | 7 | direct_call_unsupported |
| 0x004FDB4D | collapsed | emitted_local_manual | 33 | 29 | 5 | atomic_op |
| 0x004FDBA9 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FDBAD | collapsed | emitted_auto | 3 | 3 | 0 | - |
| 0x004FDBB7 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x004FDBBE | collapsed | emitted_local_manual | 20 | 15 | 6 | arg_address_taken |
| 0x004FDBFF | collapsed | emitted_local_manual | 33 | 16 | 17 | direct_call_unsupported |
| 0x004FDC50 | collapsed | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x004FDC9F | collapsed | emitted_local_manual | 17 | 15 | 2 | direct_call_unsupported |
| 0x004FDCCA | collapsed | emitted_local_manual | 75 | 64 | 11 | direct_call_unsupported |
| 0x004FDD82 | collapsed | emitted_local_manual | 40 | 27 | 15 | direct_call_unsupported |
| 0x004FDDF6 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FDE13 | collapsed | emitted_local_manual | 80 | 59 | 24 | direct_call_unsupported |
| 0x004FDEF6 | collapsed | emitted_local_manual | 13 | 8 | 5 | direct_call_unsupported |
| 0x004FDF17 | collapsed | emitted_local_manual | 23 | 21 | 2 | direct_call_unsupported |
| 0x004FDF51 | collapsed | emitted_local_manual | 22 | 16 | 6 | direct_call_unsupported |
| 0x004FDF8E | collapsed | emitted_local_manual | 24 | 20 | 6 | pop_without_push |
| 0x004FDFBF | collapsed | emitted_local_manual | 105 | 84 | 22 | direct_call_unsupported |
| 0x004FE0BF | collapsed | emitted_local_manual | 62 | 48 | 14 | direct_call_unsupported |
| 0x004FE166 | collapsed | emitted_local_manual | 54 | 44 | 10 | direct_call_unsupported |
| 0x004FE1F1 | collapsed | emitted_local_manual | 69 | 53 | 16 | direct_call_unsupported |
| 0x004FE2C8 | collapsed | emitted_local_manual | 19 | 17 | 2 | arg_address_taken |
| 0x004FE2F8 | collapsed | emitted_local_manual | 19 | 17 | 2 | arg_address_taken |
| 0x004FE326 | collapsed | emitted_local_manual | 28 | 23 | 6 | direct_call_unsupported |
| 0x004FE36D | collapsed | emitted_local_manual | 11 | 7 | 4 | direct_call_unsupported |
| 0x004FE387 | collapsed | emitted_local_manual | 32 | 20 | 14 | direct_call_unsupported |
| 0x004FE3E9 | collapsed | emitted_local_manual | 13 | 9 | 4 | direct_call_unsupported |
| 0x004FE40E | collapsed | emitted_local_manual | 10 | 5 | 5 | direct_call_unsupported |
| 0x004FE426 | collapsed | emitted_local_manual | 56 | 40 | 16 | direct_call_unsupported |
| 0x004FE4B9 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FE4D6 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FE4F3 | collapsed | emitted_local_manual | 10 | 5 | 5 | direct_call_unsupported |
| 0x004FE510 | collapsed | emitted_local_manual | 22 | 17 | 7 | direct_call_unsupported |
| 0x004FE545 | proc | emitted_local_manual | 88 | 64 | 24 | direct_call_unsupported |
| 0x004FE661 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FE67E | collapsed | emitted_local_manual | 23 | 10 | 13 | direct_call_unsupported |
| 0x004FE6B2 | collapsed | emitted_local_manual | 5 | 4 | 1 | op_unsupported |
| 0x004FE6BE | collapsed | emitted_local_manual | 10 | 9 | 1 | op_unsupported |
| 0x004FE6D7 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x004FE6DF | collapsed | emitted_local_manual | 32 | 30 | 2 | direct_call_unsupported |
| 0x004FE754 | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x004FE775 | proc | emitted_local_manual | 5 | 3 | 2 | direct_call_unsupported |
| 0x004FE77F | collapsed | emitted_local_manual | 30 | 9 | 21 | frame_slot_unknown |
| 0x004FE7B9 | collapsed | emitted_local_manual | 11 | 9 | 2 | direct_call_unsupported |
| 0x004FE7D1 | collapsed | emitted_local_manual | 24 | 9 | 15 | direct_call_unsupported |
| 0x004FE7FF | collapsed | emitted_auto | 9 | 9 | 0 | - |
| 0x004FE813 | collapsed | emitted_local_manual | 62 | 43 | 19 | direct_call_unsupported |
| 0x004FE893 | collapsed | emitted_local_manual | 22 | 17 | 8 | undefined_value |
| 0x004FE8BF | collapsed | emitted_local_manual | 21 | 16 | 7 | pop_without_push |
| 0x004FE8EA | collapsed | emitted_local_manual | 26 | 20 | 7 | direct_call_unsupported |
| 0x004FE923 | collapsed | emitted_local_manual | 31 | 25 | 6 | direct_call_unsupported |
| 0x004FE976 | collapsed | manual_function | 52 | 0 | 0 | frame_register_read |
| 0x004FE9E9 | collapsed | emitted_local_manual | 82 | 67 | 18 | op_unsupported |
| 0x004FEAA2 | collapsed | emitted_local_manual | 29 | 25 | 6 | pop_without_push |
| 0x004FEAE0 | collapsed | emitted_local_manual | 34 | 30 | 6 | pop_without_push |
| 0x004FEB31 | collapsed | emitted_local_manual | 11 | 5 | 6 | pop_without_push |
| 0x004FEB4A | collapsed | emitted_auto | 7 | 7 | 0 | - |
| 0x004FEB63 | collapsed | emitted_auto | 7 | 7 | 0 | - |
| 0x004FEB7C | collapsed | emitted_local_manual | 20 | 14 | 6 | direct_call_unsupported |
| 0x004FEBAB | collapsed | emitted_local_manual | 17 | 11 | 6 | direct_call_unsupported |
| 0x004FEBD0 | proc | emitted_local_manual | 7 | 6 | 1 | atomic_op |
| 0x004FEBE0 | collapsed | emitted_local_manual | 51 | 36 | 15 | indirect_call |
| 0x004FEC6C | collapsed | emitted_local_manual | 54 | 40 | 14 | indirect_call |
| 0x004FED1E | collapsed | emitted_local_manual | 275 | 209 | 66 | indirect_call |
| 0x004FF114 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x004FF131 | collapsed | emitted_local_manual | 228 | 187 | 44 | direct_call_unsupported |
| 0x004FF3B2 | collapsed | emitted_local_manual | 6 | 5 | 1 | atomic_op |
| 0x004FF3BE | collapsed | emitted_local_manual | 19 | 14 | 8 | undefined_value |
| 0x004FF3E3 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x004FF3E6 | collapsed | emitted_local_manual | 170 | 120 | 54 | fp_or_vector |
| 0x004FF587 | collapsed | emitted_local_manual | 125 | 115 | 11 | flag_producer_unsupported |
| 0x004FF701 | collapsed | emitted_local_manual | 47 | 40 | 10 | pop_without_push |
| 0x004FF767 | collapsed | emitted_local_manual | 81 | 41 | 40 | direct_call_unsupported |
| 0x004FF818 | collapsed | emitted_local_manual | 79 | 60 | 20 | direct_call_unsupported |
| 0x004FF8E0 | collapsed | emitted_local_manual | 40 | 36 | 5 | undefined_value |
| 0x004FF94C | collapsed | emitted_local_manual | 69 | 62 | 9 | fp_or_vector |
| 0x004FF9FD | collapsed | emitted_local_manual | 93 | 83 | 13 | direct_call_unsupported |
| 0x004FFB01 | collapsed | emitted_local_manual | 108 | 99 | 9 | direct_call_unsupported |
| 0x004FFC35 | collapsed | emitted_local_manual | 67 | 56 | 15 | direct_call_unsupported |
| 0x004FFCF3 | collapsed | emitted_local_manual | 25 | 17 | 12 | undefined_value |
| 0x004FFD2B | collapsed | emitted_local_manual | 70 | 54 | 18 | fp_or_vector |
| 0x004FFDE2 | collapsed | emitted_local_manual | 200 | 194 | 8 | op_unsupported |
| 0x004FFFF6 | collapsed | emitted_local_manual | 49 | 39 | 13 | pop_without_push |
| 0x0050006A | collapsed | emitted_local_manual | 123 | 111 | 15 | direct_call_unsupported |
| 0x005001B9 | collapsed | emitted_local_manual | 108 | 102 | 6 | direct_call_unsupported |
| 0x005002EA | collapsed | emitted_local_manual | 289 | 267 | 25 | flag_producer_unsupported |
| 0x0050061F | collapsed | emitted_local_manual | 120 | 114 | 8 | arg_address_taken |
| 0x00500749 | collapsed | emitted_local_manual | 96 | 80 | 19 | form_unsupported |
| 0x00500846 | collapsed | emitted_local_manual | 136 | 132 | 5 | direct_call_unsupported |
| 0x005009B7 | collapsed | emitted_local_manual | 24 | 19 | 5 | indirect_call |
| 0x005009EE | collapsed | emitted_local_manual | 61 | 31 | 30 | direct_call_unsupported |
| 0x00500A72 | collapsed | emitted_local_manual | 80 | 48 | 32 | direct_call_unsupported |
| 0x00500B42 | collapsed | emitted_auto | 24 | 24 | 0 | - |
| 0x00500B80 | collapsed | emitted_local_manual | 24 | 23 | 1 | undefined_value |
| 0x00500BB8 | collapsed | emitted_local_manual | 103 | 68 | 35 | direct_call_unsupported |
| 0x00500CDE | collapsed | emitted_local_manual | 38 | 34 | 4 | arg_address_taken |
| 0x00500D32 | collapsed | emitted_local_manual | 24 | 18 | 6 | arg_address_taken |
| 0x00500D86 | collapsed | emitted_local_manual | 73 | 66 | 8 | direct_call_unsupported |
| 0x00500E53 | collapsed | emitted_local_manual | 121 | 113 | 11 | pop_without_push |
| 0x00500FB9 | collapsed | emitted_local_manual | 91 | 71 | 20 | direct_call_unsupported |
| 0x005010A5 | collapsed | emitted_local_manual | 100 | 84 | 20 | direct_call_unsupported |
| 0x005011B4 | collapsed | emitted_local_manual | 230 | 221 | 9 | direct_call_unsupported |
| 0x00501442 | collapsed | emitted_local_manual | 43 | 33 | 12 | undefined_value |
| 0x005014A6 | collapsed | emitted_local_manual | 147 | 140 | 9 | push_cross_block |
| 0x00501646 | collapsed | emitted_local_manual | 77 | 63 | 14 | direct_call_unsupported |
| 0x005016F7 | collapsed | emitted_local_manual | 149 | 132 | 19 | direct_call_unsupported |
| 0x005018A5 | proc | emitted_local_manual | 93 | 55 | 38 | frame_slot_unknown |
| 0x005019A4 | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x005019BF | proc | emitted_local_manual | 19 | 12 | 7 | direct_call_unsupported |
| 0x00501A05 | collapsed | emitted_local_manual | 24 | 17 | 7 | direct_call_unsupported |
| 0x00501A57 | proc | emitted_local_manual | 19 | 12 | 7 | direct_call_unsupported |
| 0x00501A9D | collapsed | emitted_local_manual | 67 | 35 | 32 | direct_call_unsupported |
| 0x00501B38 | collapsed | emitted_local_manual | 42 | 34 | 8 | direct_call_unsupported |
| 0x00501BAA | collapsed | emitted_local_manual | 43 | 25 | 18 | direct_call_unsupported |
| 0x00501C3D | collapsed | emitted_local_manual | 41 | 18 | 23 | direct_call_unsupported |
| 0x00501CB0 | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x00501CBA | proc | emitted_local_manual | 1 | 0 | 1 | unknown_target |
| 0x00501CC4 | collapsed | emitted_local_manual | 41 | 29 | 12 | direct_call_unsupported |
| 0x00501D29 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x00501D6B | collapsed | emitted_local_manual | 115 | 97 | 18 | direct_call_unsupported |
| 0x00501EAD | collapsed | emitted_local_manual | 160 | 147 | 16 | op_unsupported |
| 0x00502069 | collapsed | emitted_local_manual | 276 | 191 | 88 | fp_or_vector |
| 0x00502394 | collapsed | emitted_local_manual | 41 | 32 | 12 | undefined_value |
| 0x005023ED | collapsed | emitted_local_manual | 41 | 32 | 12 | undefined_value |
| 0x00502446 | collapsed | emitted_local_manual | 28 | 26 | 2 | direct_call_unsupported |
| 0x0050247B | collapsed | emitted_local_manual | 122 | 97 | 28 | direct_call_unsupported |
| 0x005025BD | collapsed | emitted_local_manual | 117 | 101 | 16 | direct_call_unsupported |
| 0x005026F3 | collapsed | emitted_local_manual | 90 | 48 | 42 | frame_slot_unknown |
| 0x00502806 | collapsed | emitted_local_manual | 33 | 16 | 17 | direct_call_unsupported |
| 0x00502854 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00502858 | collapsed | emitted_auto | 3 | 3 | 0 | - |
| 0x00502862 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00502866 | collapsed | emitted_local_manual | 20 | 15 | 6 | arg_address_taken |
| 0x005028A4 | collapsed | emitted_local_manual | 13 | 9 | 4 | direct_call_unsupported |
| 0x005028C2 | collapsed | emitted_local_manual | 153 | 134 | 19 | direct_call_unsupported |
| 0x00502A9F | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x00502ACC | collapsed | emitted_local_manual | 13 | 13 | 1 | undefined_value |
| 0x00502AF0 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x00502B0E | collapsed | manual_function | 131 | 0 | 0 | frame_register_read |
| 0x00502D60 | collapsed | emitted_local_manual | 91 | 40 | 51 | fp_or_vector |
| 0x00502E38 | collapsed | emitted_local_manual | 40 | 34 | 7 | direct_call_unsupported |
| 0x00502E9A | collapsed | emitted_local_manual | 767 | 445 | 363 | undefined_value |
| 0x00503AD0 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x00503AEE | collapsed | manual_function | 150 | 0 | 0 | frame_register_read |
| 0x00503DBC | collapsed | emitted_local_manual | 22 | 21 | 1 | direct_call_unsupported |
| 0x00503DFE | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x00503E0C | collapsed | emitted_local_manual | 43 | 35 | 11 | pop_without_push |
| 0x00503E6B | collapsed | manual_function | 83 | 0 | 0 | unsupported_control_flow |
| 0x00503F47 | collapsed | emitted_local_manual | 176 | 162 | 17 | pop_without_push |
| 0x005040E1 | collapsed | emitted_local_manual | 72 | 58 | 16 | direct_call_unsupported |
| 0x0050419C | collapsed | emitted_local_manual | 72 | 62 | 11 | indirect_call |
| 0x00504233 | collapsed | emitted_local_manual | 200 | 181 | 21 | direct_call_unsupported |
| 0x00504478 | proc | emitted_local_manual | 18 | 13 | 7 | pop_without_push |
| 0x0050449E | proc | emitted_local_manual | 18 | 13 | 7 | pop_without_push |
| 0x005044C4 | collapsed | emitted_local_manual | 58 | 44 | 18 | direct_call_unsupported |
| 0x0050455F | collapsed | emitted_local_manual | 63 | 51 | 14 | direct_call_unsupported |
| 0x005045FB | collapsed | emitted_local_manual | 19 | 15 | 7 | undefined_value |
| 0x0050462F | collapsed | emitted_local_manual | 502 | 424 | 95 | direct_call_unsupported |
| 0x00504D2C | collapsed | emitted_local_manual | 61 | 35 | 26 | direct_call_unsupported |
| 0x00504E00 | collapsed | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x00504E26 | collapsed | emitted_local_manual | 65 | 36 | 29 | direct_call_unsupported |
| 0x00504EFF | collapsed | emitted_local_manual | 51 | 33 | 18 | direct_call_unsupported |
| 0x00504F9B | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x00504FB9 | collapsed | emitted_local_manual | 24 | 20 | 5 | op_unsupported |
| 0x00504FF0 | proc | emitted_local_manual | 3 | 2 | 1 | indirect_call |
| 0x00504FFD | collapsed | emitted_local_manual | 140 | 85 | 55 | frame_slot_unknown |
| 0x005051A0 | proc | emitted_auto | 7 | 7 | 0 | - |
| 0x005051B0 | collapsed | emitted_local_manual | 21 | 20 | 1 | op_unsupported |
| 0x005051F0 | collapsed | emitted_local_manual | 33 | 27 | 9 | pop_without_push |
| 0x00505240 | collapsed | manual_function | 65 | 0 | 0 | frame_modified |
| 0x00505300 | collapsed | emitted_local_manual | 17 | 13 | 4 | fp_or_vector |
| 0x0050532D | collapsed | emitted_local_manual | 42 | 37 | 7 | push_cross_block |
| 0x00505393 | collapsed | emitted_local_manual | 71 | 40 | 32 | fp_or_vector |
| 0x00505456 | collapsed | emitted_local_manual | 266 | 229 | 40 | fp_or_vector |
| 0x00505732 | collapsed | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x00505755 | collapsed | emitted_local_manual | 177 | 115 | 66 | fp_or_vector |
| 0x00505939 | collapsed | emitted_local_manual | 16 | 13 | 4 | direct_call_unsupported |
| 0x00505966 | collapsed | emitted_local_manual | 29 | 24 | 5 | push_cross_block |
| 0x0050599A | collapsed | emitted_local_manual | 57 | 45 | 13 | direct_call_unsupported |
| 0x00505A3A | collapsed | emitted_local_manual | 29 | 16 | 13 | fp_or_vector |
| 0x00505A8F | collapsed | emitted_local_manual | 34 | 15 | 19 | fp_or_vector |
| 0x00505AF0 | collapsed | manual_function | 73 | 0 | 0 | frame_modified |
| 0x00505BBA | collapsed | manual_function | 78 | 0 | 0 | frame_modified |
| 0x00505C94 | collapsed | emitted_local_manual | 9 | 6 | 3 | fp_or_vector |
| 0x00505CA4 | collapsed | emitted_local_manual | 9 | 6 | 3 | fp_or_vector |
| 0x00505CB5 | collapsed | emitted_local_manual | 18 | 13 | 5 | fp_or_vector |
| 0x00505CE0 | collapsed | emitted_local_manual | 39 | 17 | 24 | fp_or_vector |
| 0x00505D38 | collapsed | manual_function | 35 | 0 | 0 | frame_modified |
| 0x00505DAA | collapsed | emitted_local_manual | 61 | 45 | 16 | pop_without_push |
| 0x00505E46 | collapsed | emitted_local_manual | 57 | 33 | 24 | direct_call_unsupported |
| 0x00505F0A | collapsed | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x00505F40 | collapsed | manual_function | 69 | 0 | 0 | frame_modified |
| 0x00506016 | collapsed | manual_function | 10 | 0 | 0 | frame_modified |
| 0x00506032 | collapsed | manual_function | 16 | 0 | 0 | frame_modified |
| 0x00506049 | collapsed | manual_function | 11 | 0 | 0 | frame_modified |
| 0x00506062 | collapsed | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x0050607B | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x005060A0 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x005060BE | collapsed | manual_function | 163 | 0 | 0 | frame_register_read |
| 0x00506360 | collapsed | manual_function | 9 | 0 | 0 | frame_modified |
| 0x0050637E | collapsed | manual_function | 294 | 0 | 0 | frame_register_read |
| 0x005068B4 | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x005068D0 | collapsed | emitted_local_manual | 18 | 17 | 1 | direct_call_unsupported |
| 0x005068F0 | collapsed | manual_function | 21 | 0 | 0 | frame_modified |
| 0x00506934 | collapsed | emitted_auto | 1 | 1 | 0 | - |
| 0x00506935 | collapsed | manual_function | 42 | 0 | 0 | frame_register_read |
| 0x005069B9 | collapsed | emitted_local_manual | 10 | 9 | 1 | segment_override |
| 0x005069DC | collapsed | emitted_local_manual | 4 | 1 | 4 | push_cross_block |
| 0x005069E5 | collapsed | manual_function | 16 | 0 | 0 | frame_register_read |
| 0x00506A04 | collapsed | emitted_local_manual | 2 | 1 | 1 | indirect_call |
| 0x00506A07 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00506A0F | collapsed | emitted_local_manual | 11 | 7 | 4 | fp_or_vector |
| 0x00506A30 | collapsed | emitted_local_manual | 23 | 19 | 4 | op_unsupported |
| 0x00506A5D | collapsed | emitted_local_manual | 27 | 23 | 4 | arg_address_taken |
| 0x00506AAE | collapsed | emitted_local_manual | 18 | 15 | 3 | pop_without_push |
| 0x00506ADC | proc | emitted_local_manual | 70 | 52 | 18 | arg_address_taken |
| 0x00506B84 | proc | emitted_local_manual | 70 | 52 | 18 | arg_address_taken |
| 0x00506C2C | collapsed | emitted_local_manual | 83 | 71 | 15 | direct_call_unsupported |
| 0x00506CDF | collapsed | emitted_local_manual | 69 | 63 | 9 | pop_without_push |
| 0x00506D92 | collapsed | manual_function | 63 | 0 | 0 | unsupported_control_flow |
| 0x00506E20 | collapsed | manual_function | 91 | 0 | 0 | frame_modified |
| 0x00506F00 | collapsed | emitted_local_manual | 15 | 12 | 3 | shift_variable |
| 0x00506F1F | collapsed | emitted_local_manual | 2 | 1 | 1 | direct_call_unsupported |
| 0x00506F26 | label | emitted_local_manual | 2 | 1 | 1 | pop_without_push |
| 0x00506F28 | collapsed | emitted_local_manual | 40 | 27 | 14 | direct_call_unsupported |
| 0x00506F87 | collapsed | manual_function | 109 | 0 | 0 | frame_modified |
| 0x005070C6 | collapsed | emitted_local_manual | 52 | 40 | 12 | pop_without_push |
| 0x0050714B | collapsed | emitted_local_manual | 68 | 35 | 33 | frame_slot_unknown |
| 0x00507235 | collapsed | emitted_local_manual | 23 | 21 | 2 | direct_call_unsupported |
| 0x0050727E | collapsed | emitted_local_manual | 28 | 24 | 4 | direct_call_unsupported |
| 0x005072D4 | collapsed | emitted_local_manual | 123 | 107 | 17 | direct_call_unsupported |
| 0x00507429 | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x00507446 | proc | emitted_local_manual | 517 | 410 | 110 | arg_address_taken |
| 0x00507997 | proc | emitted_local_manual | 517 | 410 | 110 | arg_address_taken |
| 0x00507EE8 | collapsed | emitted_local_manual | 180 | 169 | 14 | op_unsupported |
| 0x005080CC | proc | emitted_local_manual | 134 | 103 | 31 | indirect_call |
| 0x00508238 | collapsed | emitted_local_manual | 53 | 46 | 8 | direct_call_unsupported |
| 0x005082AD | collapsed | emitted_local_manual | 88 | 76 | 15 | direct_call_unsupported |
| 0x0050837A | collapsed | emitted_local_manual | 45 | 39 | 7 | direct_call_unsupported |
| 0x005083DD | collapsed | emitted_local_manual | 23 | 21 | 2 | direct_call_unsupported |
| 0x0050841C | collapsed | manual_function | 91 | 0 | 0 | frame_modified |
| 0x005084F6 | collapsed | emitted_local_manual | 21 | 17 | 4 | arg_address_taken |
| 0x00508530 | collapsed | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x00508544 | collapsed | emitted_local_manual | 28 | 25 | 4 | direct_call_unsupported |
| 0x0050857A | collapsed | emitted_local_manual | 46 | 39 | 10 | direct_call_unsupported |
| 0x005085DE | collapsed | manual_function | 84 | 0 | 0 | frame_modified |
| 0x005086C2 | collapsed | emitted_local_manual | 101 | 82 | 22 | direct_call_unsupported |
| 0x005087B3 | collapsed | emitted_local_manual | 16 | 9 | 7 | direct_call_unsupported |
| 0x005087D8 | collapsed | emitted_local_manual | 18 | 17 | 2 | indirect_call |
| 0x00508876 | collapsed | emitted_local_manual | 124 | 105 | 22 | atomic_op |
| 0x005089C7 | collapsed | emitted_local_manual | 25 | 22 | 3 | direct_call_unsupported |
| 0x00508A08 | collapsed | emitted_local_manual | 55 | 39 | 19 | direct_call_unsupported |
| 0x00508A10 | collapsed | emitted_local_manual | 109 | 89 | 20 | direct_call_unsupported |
| 0x00508B27 | collapsed | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x00508B32 | collapsed | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x00508B46 | collapsed | emitted_local_manual | 18 | 17 | 2 | indirect_call |
| 0x00508B6D | collapsed | emitted_local_manual | 16 | 14 | 3 | direct_call_unsupported |
| 0x00508BB5 | collapsed | emitted_local_manual | 53 | 35 | 19 | direct_call_unsupported |
| 0x00508C2E | collapsed | emitted_local_manual | 124 | 105 | 22 | atomic_op |
| 0x00508D7F | proc | emitted_local_manual | 50 | 31 | 20 | direct_call_unsupported |
| 0x00508DF3 | collapsed | manual_function | 22 | 0 | 0 | frame_modified |
| 0x00508E01 | collapsed | emitted_local_manual | 100 | 81 | 22 | indirect_call |
| 0x00508F00 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00508F8E | collapsed | emitted_local_manual | 59 | 39 | 22 | direct_call_unsupported |
| 0x00508FAA | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00508FAE | collapsed | emitted_local_manual | 8 | 7 | 1 | atomic_op |
| 0x00508FC0 | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x00508FE1 | collapsed | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x00509015 | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x0050902C | proc | emitted_local_manual | 16 | 9 | 7 | direct_call_unsupported |
| 0x00509051 | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00509064 | collapsed | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x00509098 | collapsed | emitted_local_manual | 26 | 13 | 13 | direct_call_unsupported |
| 0x005090D2 | collapsed | emitted_local_manual | 46 | 23 | 23 | direct_call_unsupported |
| 0x0050912E | collapsed | emitted_local_manual | 24 | 16 | 8 | direct_call_unsupported |
| 0x0050916C | collapsed | emitted_local_manual | 25 | 16 | 9 | direct_call_unsupported |
| 0x005091C0 | collapsed | emitted_local_manual | 17 | 8 | 9 | direct_call_unsupported |
| 0x005091F8 | collapsed | emitted_local_manual | 17 | 9 | 8 | direct_call_unsupported |
| 0x0050922B | collapsed | emitted_local_manual | 17 | 11 | 7 | direct_call_unsupported |
| 0x00509254 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0050926E | collapsed | emitted_local_manual | 9 | 5 | 4 | indirect_call |
| 0x0050928E | collapsed | emitted_local_manual | 56 | 39 | 19 | direct_call_unsupported |
| 0x00509313 | collapsed | emitted_local_manual | 22 | 16 | 6 | arg_address_taken |
| 0x00509358 | proc | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x0050936C | collapsed | emitted_local_manual | 43 | 34 | 12 | pop_without_push |
| 0x005093C9 | collapsed | emitted_local_manual | 17 | 15 | 2 | direct_call_unsupported |
| 0x00509404 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0050942B | collapsed | emitted_local_manual | 16 | 8 | 8 | direct_call_unsupported |
| 0x0050945E | collapsed | emitted_local_manual | 46 | 34 | 15 | push_cross_block |
| 0x005094C1 | collapsed | emitted_local_manual | 36 | 22 | 14 | indirect_call |
| 0x0050951C | collapsed | emitted_local_manual | 37 | 25 | 12 | atomic_op |
| 0x00509582 | collapsed | emitted_local_manual | 26 | 14 | 12 | direct_call_unsupported |
| 0x005095C0 | collapsed | emitted_local_manual | 48 | 33 | 16 | direct_call_unsupported |
| 0x0050962C | collapsed | emitted_local_manual | 18 | 14 | 4 | direct_call_unsupported |
| 0x00509659 | collapsed | emitted_local_manual | 34 | 24 | 13 | undefined_value |
| 0x005096A0 | collapsed | emitted_local_manual | 34 | 23 | 14 | pop_without_push |
| 0x005096FB | collapsed | emitted_local_manual | 48 | 34 | 15 | indirect_call |
| 0x00509784 | collapsed | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0050979F | collapsed | emitted_local_manual | 30 | 22 | 8 | undefined_value |
| 0x005097F6 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00509810 | collapsed | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x00509819 | collapsed | emitted_local_manual | 38 | 33 | 6 | direct_call_unsupported |
| 0x00509876 | collapsed | emitted_auto | 11 | 11 | 0 | - |
| 0x0050988F | collapsed | emitted_local_manual | 41 | 28 | 13 | undefined_value |
| 0x00509927 | collapsed | emitted_local_manual | 16 | 16 | 1 | undefined_value |
| 0x00509947 | collapsed | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0050996A | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00509981 | collapsed | emitted_local_manual | 21 | 16 | 6 | direct_call_unsupported |
| 0x005099BA | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x005099D7 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x005099F4 | collapsed | emitted_local_manual | 27 | 18 | 9 | direct_call_unsupported |
| 0x00509A3E | collapsed | emitted_local_manual | 14 | 9 | 5 | direct_call_unsupported |
| 0x00509A5F | collapsed | emitted_local_manual | 21 | 15 | 6 | direct_call_unsupported |
| 0x00509A8A | collapsed | emitted_local_manual | 94 | 45 | 53 | direct_call_unsupported |
| 0x00509B90 | proc | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x00509BAD | collapsed | emitted_local_manual | 14 | 11 | 3 | arg_address_taken |
| 0x00509BCD | collapsed | emitted_local_manual | 21 | 17 | 4 | direct_call_unsupported |
| 0x00509BFB | collapsed | emitted_auto | 3 | 3 | 0 | - |
| 0x00509C05 | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x00509C13 | collapsed | emitted_local_manual | 12 | 11 | 1 | indirect_call |
| 0x00509C2F | collapsed | emitted_local_manual | 39 | 29 | 13 | arg_address_taken |
| 0x00509C99 | collapsed | emitted_local_manual | 39 | 29 | 13 | arg_address_taken |
| 0x00509D03 | collapsed | emitted_auto | 8 | 8 | 0 | - |
| 0x00509D18 | proc | emitted_auto | 9 | 9 | 0 | - |
| 0x00509D2F | collapsed | emitted_local_manual | 12 | 8 | 5 | pop_without_push |
| 0x00509D4B | proc | emitted_local_manual | 52 | 37 | 16 | direct_call_unsupported |
| 0x00509DD0 | proc | emitted_local_manual | 25 | 19 | 6 | direct_call_unsupported |
| 0x00509E0C | collapsed | emitted_local_manual | 41 | 27 | 14 | direct_call_unsupported |
| 0x00509E7E | proc | manual_function | 29 | 0 | 0 | frame_modified |
| 0x00509EA1 | collapsed | emitted_local_manual | 14 | 10 | 4 | direct_call_unsupported |
| 0x00509EC4 | collapsed | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x00509EEB | collapsed | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x00509F0F | collapsed | emitted_local_manual | 31 | 20 | 11 | pop_without_push |
| 0x00509F6B | collapsed | emitted_local_manual | 21 | 9 | 12 | direct_call_unsupported |
| 0x00509F98 | proc | emitted_local_manual | 2 | 1 | 1 | indirect_jump |
| 0x00509F9D | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00509FA1 | collapsed | emitted_local_manual | 5 | 4 | 1 | op_unsupported |
| 0x00509FAD | collapsed | emitted_local_manual | 68 | 44 | 24 | direct_call_unsupported |
| 0x0050A072 | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x0050A093 | collapsed | emitted_local_manual | 32 | 28 | 4 | direct_call_unsupported |
| 0x0050A0EE | collapsed | emitted_local_manual | 19 | 15 | 4 | direct_call_unsupported |
| 0x0050A117 | collapsed | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x0050A137 | collapsed | emitted_local_manual | 14 | 8 | 6 | pop_without_push |
| 0x0050A15A | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x0050A16E | collapsed | emitted_auto | 13 | 13 | 0 | - |
| 0x0050A188 | proc | emitted_local_manual | 4 | 3 | 1 | op_unsupported |
| 0x0050A191 | collapsed | emitted_local_manual | 20 | 18 | 2 | direct_call_unsupported |
| 0x0050A20E | collapsed | emitted_local_manual | 22 | 17 | 7 | direct_call_unsupported |
| 0x0050A21E | collapsed | emitted_local_manual | 124 | 105 | 22 | atomic_op |
| 0x0050A36E | proc | manual_function | 22 | 0 | 0 | frame_modified |
| 0x0050A37C | collapsed | emitted_local_manual | 90 | 71 | 20 | direct_call_unsupported |
| 0x0050A47D | collapsed | emitted_local_manual | 27 | 23 | 4 | direct_call_unsupported |
| 0x0050A4BB | collapsed | emitted_local_manual | 10 | 9 | 1 | direct_call_unsupported |
| 0x0050A4D3 | collapsed | emitted_local_manual | 100 | 81 | 22 | indirect_call |
| 0x0050A5CE | collapsed | emitted_local_manual | 43 | 33 | 13 | direct_call_unsupported |
| 0x0050A629 | collapsed | emitted_local_manual | 30 | 24 | 6 | direct_call_unsupported |
| 0x0050A66C | collapsed | emitted_local_manual | 47 | 30 | 17 | direct_call_unsupported |
| 0x0050A6E4 | collapsed | emitted_local_manual | 138 | 116 | 25 | direct_call_unsupported |
| 0x0050A859 | collapsed | emitted_local_manual | 39 | 31 | 11 | pop_without_push |
| 0x0050A8AB | collapsed | emitted_local_manual | 16 | 12 | 4 | direct_call_unsupported |
| 0x0050A8D0 | collapsed | emitted_local_manual | 20 | 17 | 3 | atomic_op |
| 0x0050A908 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x0050A916 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x0050A924 | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_jump |
| 0x0050A932 | collapsed | emitted_local_manual | 23 | 20 | 3 | indirect_call |
| 0x0050A963 | collapsed | emitted_local_manual | 22 | 18 | 4 | direct_call_unsupported |
| 0x0050A99A | collapsed | emitted_local_manual | 23 | 20 | 3 | atomic_op |
| 0x0050A9D7 | collapsed | emitted_local_manual | 16 | 13 | 3 | atomic_op |
| 0x0050A9FE | collapsed | emitted_local_manual | 15 | 11 | 4 | direct_call_unsupported |
| 0x0050AA23 | collapsed | emitted_local_manual | 12 | 8 | 5 | pop_without_push |
| 0x0050AA3E | collapsed | emitted_local_manual | 44 | 40 | 4 | atomic_op |
| 0x0050AAAF | collapsed | emitted_local_manual | 45 | 34 | 14 | op_unsupported |
| 0x0050AB22 | collapsed | emitted_auto | 6 | 6 | 0 | - |
| 0x0050AB2E | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x0050AB4B | collapsed | emitted_local_manual | 9 | 8 | 1 | unknown_target |
| 0x0050AB61 | collapsed | emitted_local_manual | 16 | 15 | 2 | direct_call_unsupported |
| 0x0050AB90 | collapsed | emitted_local_manual | 21 | 17 | 4 | undefined_value |
| 0x0050ABC9 | collapsed | emitted_local_manual | 56 | 47 | 11 | push_cross_block |
| 0x0050AC5A | collapsed | emitted_local_manual | 33 | 17 | 16 | direct_call_unsupported |
| 0x0050AC96 | collapsed | emitted_local_manual | 23 | 16 | 7 | pop_without_push |
| 0x0050ACC8 | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x0050AD11 | collapsed | manual_function | 22 | 0 | 0 | frame_modified |
| 0x0050AD1F | collapsed | emitted_local_manual | 100 | 81 | 22 | indirect_call |
| 0x0050AE1E | collapsed | emitted_local_manual | 79 | 62 | 19 | direct_call_unsupported |
| 0x0050AEEA | collapsed | emitted_local_manual | 13 | 12 | 1 | direct_call_unsupported |
| 0x0050AF0E | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x0050AF12 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0050AF40 | collapsed | emitted_local_manual | 17 | 8 | 9 | direct_call_unsupported |
| 0x0050AF78 | collapsed | emitted_local_manual | 17 | 9 | 8 | direct_call_unsupported |
| 0x0050AFAB | proc | emitted_local_manual | 2 | 1 | 1 | undefined_value |
| 0x0050AFAE | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0050AFC8 | collapsed | emitted_local_manual | 9 | 5 | 4 | indirect_call |
| 0x0050AFE8 | collapsed | emitted_auto | 23 | 23 | 0 | - |
| 0x0050B037 | collapsed | emitted_local_manual | 23 | 19 | 6 | pop_without_push |
| 0x0050B071 | collapsed | emitted_local_manual | 27 | 23 | 4 | pop_without_push |
| 0x0050B0C1 | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0050B0E8 | collapsed | emitted_local_manual | 24 | 11 | 13 | direct_call_unsupported |
| 0x0050B127 | collapsed | emitted_local_manual | 16 | 8 | 8 | direct_call_unsupported |
| 0x0050B15A | collapsed | emitted_local_manual | 32 | 25 | 7 | direct_call_unsupported |
| 0x0050B1BF | collapsed | emitted_local_manual | 21 | 16 | 5 | direct_call_unsupported |
| 0x0050B1FD | collapsed | emitted_local_manual | 86 | 54 | 32 | direct_call_unsupported |
| 0x0050B2F8 | collapsed | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0050B313 | collapsed | emitted_local_manual | 29 | 21 | 8 | undefined_value |
| 0x0050B364 | collapsed | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x0050B377 | collapsed | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x0050B38A | collapsed | emitted_local_manual | 25 | 20 | 5 | direct_call_unsupported |
| 0x0050B3CF | collapsed | emitted_local_manual | 22 | 21 | 3 | undefined_value |
| 0x0050B3F8 | collapsed | emitted_local_manual | 30 | 24 | 8 | op_unsupported |
| 0x0050B43B | collapsed | emitted_local_manual | 69 | 36 | 33 | frame_slot_unknown |
| 0x0050B4D9 | collapsed | emitted_local_manual | 59 | 45 | 15 | direct_call_unsupported |
| 0x0050B56B | collapsed | emitted_local_manual | 29 | 13 | 16 | frame_slot_unknown |
| 0x0050B5CA | collapsed | emitted_local_manual | 27 | 13 | 14 | direct_call_unsupported |
| 0x0050B605 | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x0050B613 | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x0050B633 | collapsed | emitted_local_manual | 12 | 11 | 1 | direct_call_unsupported |
| 0x0050B653 | collapsed | emitted_local_manual | 22 | 18 | 4 | pop_without_push |
| 0x0050B68D | collapsed | emitted_local_manual | 40 | 22 | 18 | direct_call_unsupported |
| 0x0050B6D7 | collapsed | emitted_local_manual | 14 | 13 | 1 | op_unsupported |
| 0x0050B6F6 | collapsed | emitted_local_manual | 8 | 7 | 1 | op_unsupported |
| 0x0050B70F | collapsed | emitted_local_manual | 37 | 29 | 11 | pop_without_push |
| 0x0050B75A | collapsed | emitted_local_manual | 17 | 15 | 2 | direct_call_unsupported |
| 0x0050B782 | collapsed | emitted_local_manual | 26 | 17 | 11 | push_cross_block |
| 0x0050B7B6 | collapsed | emitted_local_manual | 24 | 16 | 9 | direct_call_unsupported |
| 0x0050B7E7 | collapsed | emitted_local_manual | 29 | 24 | 5 | direct_call_unsupported |
| 0x0050B828 | collapsed | emitted_local_manual | 26 | 18 | 10 | op_unsupported |
| 0x0050B85B | collapsed | emitted_local_manual | 26 | 18 | 10 | op_unsupported |
| 0x0050B88E | collapsed | emitted_local_manual | 43 | 34 | 12 | pop_without_push |
| 0x0050B8EB | collapsed | emitted_local_manual | 37 | 25 | 14 | direct_call_unsupported |
| 0x0050B93D | collapsed | emitted_local_manual | 31 | 24 | 8 | push_cross_block |
| 0x0050B981 | collapsed | emitted_local_manual | 30 | 21 | 13 | undefined_value |
| 0x0050B9C4 | collapsed | emitted_local_manual | 50 | 37 | 13 | op_unsupported |
| 0x0050BA30 | collapsed | emitted_local_manual | 52 | 40 | 12 | op_unsupported |
| 0x0050BAA5 | collapsed | emitted_local_manual | 52 | 40 | 12 | op_unsupported |
| 0x0050BB1A | collapsed | emitted_local_manual | 86 | 71 | 16 | direct_call_unsupported |
| 0x0050BBF1 | collapsed | emitted_local_manual | 88 | 73 | 16 | direct_call_unsupported |
| 0x0050BCD5 | collapsed | emitted_local_manual | 52 | 39 | 13 | op_unsupported |
| 0x0050BD46 | collapsed | emitted_local_manual | 73 | 55 | 21 | op_unsupported |
| 0x0050BDF1 | collapsed | emitted_local_manual | 73 | 55 | 21 | op_unsupported |
| 0x0050BE9C | collapsed | emitted_local_manual | 176 | 157 | 20 | direct_call_unsupported |
| 0x0050C098 | collapsed | emitted_local_manual | 137 | 122 | 17 | direct_call_unsupported |
| 0x0050C21B | collapsed | emitted_local_manual | 23 | 22 | 1 | flag_producer_unsupported |
| 0x0050C264 | collapsed | emitted_local_manual | 4 | 2 | 2 | indirect_call |
| 0x0050C26C | collapsed | emitted_local_manual | 20 | 15 | 8 | undefined_value |
| 0x0050C293 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050C298 | proc | emitted_local_manual | 15 | 10 | 6 | pop_without_push |
| 0x0050C2BA | collapsed | emitted_local_manual | 49 | 25 | 24 | direct_call_unsupported |
| 0x0050C332 | collapsed | emitted_local_manual | 108 | 88 | 23 | direct_call_unsupported |
| 0x0050C46C | collapsed | emitted_local_manual | 35 | 28 | 10 | direct_call_unsupported |
| 0x0050C4D0 | collapsed | manual_function | 87 | 0 | 0 | frame_modified |
| 0x0050C5C7 | collapsed | emitted_local_manual | 12 | 7 | 7 | direct_call_unsupported |
| 0x0050C5E1 | collapsed | emitted_local_manual | 6 | 5 | 2 | indirect_call |
| 0x0050C5ED | collapsed | emitted_local_manual | 16 | 14 | 2 | direct_call_unsupported |
| 0x0050C613 | collapsed | emitted_local_manual | 4 | 2 | 2 | indirect_call |
| 0x0050C61B | collapsed | emitted_local_manual | 20 | 11 | 10 | atomic_op |
| 0x0050C648 | collapsed | emitted_local_manual | 16 | 15 | 1 | direct_call_unsupported |
| 0x0050C66C | collapsed | emitted_local_manual | 7 | 5 | 2 | direct_call_unsupported |
| 0x0050C67F | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x0050C694 | collapsed | emitted_local_manual | 7 | 6 | 1 | unknown_target |
| 0x0050C6B1 | collapsed | emitted_local_manual | 42 | 22 | 20 | direct_call_unsupported |
| 0x0050C71C | collapsed | emitted_local_manual | 49 | 23 | 27 | direct_call_unsupported |
| 0x0050C79D | collapsed | emitted_local_manual | 11 | 7 | 4 | direct_call_unsupported |
| 0x0050C7B2 | collapsed | emitted_local_manual | 18 | 15 | 3 | direct_call_unsupported |
| 0x0050C7DA | collapsed | emitted_local_manual | 18 | 18 | 1 | undefined_value |
| 0x0050C800 | collapsed | emitted_local_manual | 23 | 18 | 5 | direct_call_unsupported |
| 0x0050C839 | collapsed | emitted_local_manual | 25 | 17 | 11 | pop_without_push |
| 0x0050C86A | collapsed | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x0050C87B | collapsed | manual_function | 25 | 0 | 0 | frame_register_read |
| 0x0050C8BC | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0050C8E1 | collapsed | emitted_local_manual | 16 | 8 | 8 | frame_slot_unknown |
| 0x0050C912 | collapsed | emitted_local_manual | 101 | 50 | 52 | frame_slot_unknown |
| 0x0050CA1F | collapsed | manual_function | 135 | 0 | 0 | frame_register_read |
| 0x0050CB73 | collapsed | emitted_local_manual | 28 | 12 | 16 | direct_call_unsupported |
| 0x0050CBB1 | collapsed | emitted_local_manual | 36 | 14 | 22 | frame_slot_unknown |
| 0x0050CC10 | collapsed | emitted_local_manual | 17 | 11 | 6 | fp_or_vector |
| 0x0050CC41 | collapsed | emitted_local_manual | 8 | 5 | 3 | op_unsupported |
| 0x0050CC5A | collapsed | emitted_local_manual | 15 | 8 | 7 | fp_or_vector |
| 0x0050CC7F | collapsed | emitted_local_manual | 15 | 12 | 3 | fp_or_vector |
| 0x0050CC9A | collapsed | emitted_local_manual | 38 | 18 | 20 | fp_or_vector |
| 0x0050CCEF | collapsed | emitted_local_manual | 10 | 8 | 2 | direct_call_unsupported |
| 0x0050CD05 | collapsed | emitted_local_manual | 8 | 1 | 7 | direct_call_unsupported |
| 0x0050CD17 | collapsed | emitted_local_manual | 21 | 8 | 13 | fp_or_vector |
| 0x0050CD4A | collapsed | emitted_local_manual | 12 | 11 | 1 | op_unsupported |
| 0x0050CD61 | collapsed | emitted_local_manual | 25 | 18 | 8 | fp_or_vector |
| 0x0050CDA5 | collapsed | emitted_local_manual | 18 | 15 | 3 | fp_or_vector |
| 0x0050CDD2 | collapsed | emitted_local_manual | 24 | 11 | 13 | fp_or_vector |
| 0x0050CE06 | collapsed | emitted_local_manual | 43 | 33 | 11 | fp_or_vector |
| 0x0050CE97 | collapsed | emitted_local_manual | 23 | 16 | 9 | fp_or_vector |
| 0x0050CED8 | collapsed | emitted_local_manual | 73 | 24 | 49 | fp_or_vector |
| 0x0050CF91 | collapsed | emitted_local_manual | 25 | 18 | 7 | fp_or_vector |
| 0x0050CFCE | collapsed | emitted_local_manual | 80 | 68 | 12 | direct_call_unsupported |
| 0x0050D0A5 | collapsed | emitted_local_manual | 143 | 110 | 38 | direct_call_unsupported |
| 0x0050D260 | collapsed | emitted_local_manual | 206 | 129 | 77 | indirect_call |
| 0x0050D4C9 | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D4E1 | collapsed | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x0050D4FF | collapsed | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0050D51A | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D532 | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D54A | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D562 | proc | emitted_local_manual | 4 | 1 | 3 | direct_call_unsupported |
| 0x0050D570 | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D588 | collapsed | emitted_local_manual | 14 | 11 | 3 | direct_call_unsupported |
| 0x0050D5AC | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0050D5CD | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D5E5 | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D5FD | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D615 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0050D642 | proc | emitted_local_manual | 13 | 10 | 3 | direct_call_unsupported |
| 0x0050D663 | collapsed | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0050D68D | proc | emitted_local_manual | 10 | 7 | 3 | direct_call_unsupported |
| 0x0050D6A5 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0050D6AC | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050D6B0 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050D6B4 | collapsed | emitted_local_manual | 9 | 8 | 1 | direct_call_unsupported |
| 0x0050D6C9 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0050D6D5 | collapsed | emitted_local_manual | 26 | 23 | 3 | direct_call_unsupported |
| 0x0050D719 | collapsed | emitted_local_manual | 23 | 16 | 8 | arg_address_taken |
| 0x0050D760 | collapsed | emitted_local_manual | 13 | 10 | 3 | indirect_call |
| 0x0050D77D | collapsed | emitted_local_manual | 26 | 15 | 11 | direct_call_unsupported |
| 0x0050D7C7 | proc | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x0050D7D3 | collapsed | emitted_local_manual | 25 | 13 | 12 | direct_call_unsupported |
| 0x0050D81D | collapsed | emitted_local_manual | 71 | 58 | 16 | push_cross_block |
| 0x0050D8D8 | collapsed | emitted_local_manual | 19 | 9 | 10 | direct_call_unsupported |
| 0x0050D910 | collapsed | emitted_local_manual | 18 | 17 | 1 | op_unsupported |
| 0x0050D947 | collapsed | emitted_local_manual | 36 | 30 | 6 | op_unsupported |
| 0x0050D9A2 | collapsed | emitted_local_manual | 33 | 26 | 7 | op_unsupported |
| 0x0050D9F9 | collapsed | emitted_local_manual | 44 | 35 | 11 | op_unsupported |
| 0x0050DA69 | collapsed | emitted_local_manual | 43 | 24 | 19 | direct_call_unsupported |
| 0x0050DAD4 | collapsed | emitted_auto | 24 | 24 | 0 | - |
| 0x0050DB12 | collapsed | emitted_local_manual | 24 | 23 | 1 | undefined_value |
| 0x0050DB4A | collapsed | emitted_local_manual | 167 | 121 | 46 | direct_call_unsupported |
| 0x0050DD62 | collapsed | emitted_local_manual | 60 | 48 | 13 | direct_call_unsupported |
| 0x0050DDF2 | collapsed | emitted_local_manual | 34 | 27 | 10 | undefined_value |
| 0x0050DE4F | collapsed | emitted_local_manual | 41 | 31 | 14 | undefined_value |
| 0x0050DEC2 | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x0050DED3 | collapsed | emitted_local_manual | 17 | 14 | 3 | direct_call_unsupported |
| 0x0050DEFE | collapsed | emitted_local_manual | 67 | 39 | 28 | direct_call_unsupported |
| 0x0050DFB4 | collapsed | emitted_local_manual | 40 | 19 | 21 | frame_slot_unknown |
| 0x0050E02F | collapsed | emitted_local_manual | 26 | 13 | 13 | direct_call_unsupported |
| 0x0050E084 | collapsed | emitted_local_manual | 76 | 59 | 20 | direct_call_unsupported |
| 0x0050E149 | collapsed | emitted_local_manual | 64 | 44 | 20 | frame_slot_unknown |
| 0x0050E20A | collapsed | emitted_local_manual | 80 | 49 | 31 | frame_slot_unknown |
| 0x0050E2C1 | collapsed | emitted_local_manual | 33 | 19 | 14 | direct_call_unsupported |
| 0x0050E32B | collapsed | emitted_local_manual | 50 | 38 | 12 | direct_call_unsupported |
| 0x0050E3AF | collapsed | emitted_local_manual | 67 | 57 | 13 | pop_without_push |
| 0x0050E45E | collapsed | emitted_local_manual | 11 | 6 | 7 | direct_call_unsupported |
| 0x0050E475 | collapsed | emitted_local_manual | 170 | 138 | 32 | op_unsupported |
| 0x0050E67C | collapsed | emitted_local_manual | 8 | 4 | 4 | direct_call_unsupported |
| 0x0050E68E | collapsed | emitted_local_manual | 37 | 32 | 5 | indirect_call |
| 0x0050E6F4 | collapsed | emitted_local_manual | 59 | 44 | 17 | direct_call_unsupported |
| 0x0050E78A | collapsed | emitted_local_manual | 18 | 13 | 5 | op_unsupported |
| 0x0050E7BA | collapsed | emitted_local_manual | 26 | 16 | 10 | direct_call_unsupported |
| 0x0050E803 | collapsed | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x0050E80E | collapsed | emitted_local_manual | 34 | 31 | 3 | direct_call_unsupported |
| 0x0050E864 | collapsed | emitted_local_manual | 33 | 26 | 7 | arg_address_taken |
| 0x0050E8B8 | collapsed | emitted_local_manual | 27 | 20 | 8 | arg_address_taken |
| 0x0050E908 | collapsed | emitted_local_manual | 98 | 57 | 41 | direct_call_unsupported |
| 0x0050EA3A | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x0050EA4A | collapsed | emitted_local_manual | 42 | 25 | 17 | direct_call_unsupported |
| 0x0050EAB5 | collapsed | emitted_local_manual | 19 | 10 | 11 | pop_without_push |
| 0x0050EAE0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0050EAE8 | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x0050EAF6 | collapsed | emitted_local_manual | 18 | 15 | 3 | atomic_op |
| 0x0050EB1C | collapsed | emitted_local_manual | 18 | 18 | 1 | undefined_value |
| 0x0050EB40 | proc | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x0050EB5F | collapsed | emitted_local_manual | 23 | 15 | 8 | indirect_call |
| 0x0050EB95 | collapsed | emitted_local_manual | 21 | 18 | 3 | atomic_op |
| 0x0050EBCA | collapsed | emitted_local_manual | 16 | 9 | 7 | direct_call_unsupported |
| 0x0050EBEF | collapsed | emitted_local_manual | 34 | 29 | 5 | atomic_op |
| 0x0050EC47 | collapsed | emitted_local_manual | 47 | 30 | 17 | direct_call_unsupported |
| 0x0050ECCC | collapsed | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0050ECE7 | collapsed | emitted_local_manual | 54 | 44 | 10 | direct_call_unsupported |
| 0x0050ED71 | collapsed | emitted_local_manual | 15 | 9 | 6 | indirect_call |
| 0x0050ED8E | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x0050EDA6 | collapsed | emitted_local_manual | 24 | 19 | 5 | atomic_op |
| 0x0050EDE4 | proc | emitted_local_manual | 76 | 47 | 29 | direct_call_unsupported |
| 0x0050EEAB | proc | emitted_local_manual | 11 | 8 | 3 | direct_call_unsupported |
| 0x0050EEC6 | collapsed | emitted_local_manual | 52 | 42 | 10 | direct_call_unsupported |
| 0x0050EF4B | collapsed | emitted_local_manual | 39 | 22 | 17 | direct_call_unsupported |
| 0x0050EFB0 | collapsed | emitted_local_manual | 33 | 18 | 15 | direct_call_unsupported |
| 0x0050EFF9 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050F000 | proc | emitted_local_manual | 25 | 17 | 11 | pop_without_push |
| 0x0050F035 | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0050F04F | collapsed | emitted_local_manual | 42 | 34 | 11 | indirect_call |
| 0x0050F0B9 | proc | emitted_local_manual | 25 | 17 | 11 | pop_without_push |
| 0x0050F0EE | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0050F108 | collapsed | emitted_local_manual | 46 | 38 | 12 | undefined_value |
| 0x0050F178 | collapsed | emitted_local_manual | 8 | 6 | 2 | indirect_call |
| 0x0050F18E | collapsed | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x0050F1B6 | collapsed | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0050F1D4 | collapsed | emitted_local_manual | 15 | 13 | 2 | direct_call_unsupported |
| 0x0050F1FC | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x0050F223 | collapsed | emitted_local_manual | 6 | 5 | 1 | atomic_op |
| 0x0050F22F | collapsed | emitted_local_manual | 15 | 10 | 6 | atomic_op |
| 0x0050F24E | collapsed | emitted_local_manual | 18 | 9 | 9 | direct_call_unsupported |
| 0x0050F283 | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x0050F294 | collapsed | emitted_local_manual | 66 | 53 | 15 | indirect_call |
| 0x0050F337 | collapsed | emitted_local_manual | 70 | 39 | 31 | direct_call_unsupported |
| 0x0050F3E0 | collapsed | emitted_local_manual | 18 | 16 | 2 | direct_call_unsupported |
| 0x0050F41C | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x0050F424 | collapsed | emitted_auto | 4 | 4 | 0 | - |
| 0x0050F42C | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x0050F437 | collapsed | emitted_auto | 5 | 5 | 0 | - |
| 0x0050F442 | collapsed | emitted_local_manual | 10 | 9 | 1 | op_unsupported |
| 0x0050F456 | collapsed | emitted_local_manual | 10 | 8 | 2 | flag_producer_unsupported |
| 0x0050F46B | collapsed | emitted_local_manual | 4 | 3 | 1 | unknown_target |
| 0x0050F484 | collapsed | emitted_auto | 2 | 2 | 0 | - |
| 0x0050F48B | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x0050F4AC | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050F4AF | collapsed | emitted_local_manual | 85 | 45 | 40 | frame_slot_unknown |
| 0x0050F58F | collapsed | emitted_local_manual | 13 | 11 | 2 | direct_call_unsupported |
| 0x0050F5AF | collapsed | emitted_local_manual | 16 | 13 | 4 | direct_call_unsupported |
| 0x0050F5D5 | proc | emitted_local_manual | 15 | 10 | 6 | pop_without_push |
| 0x0050F5F7 | collapsed | emitted_local_manual | 8 | 6 | 2 | indirect_call |
| 0x0050F60D | collapsed | emitted_local_manual | 49 | 38 | 14 | indirect_call |
| 0x0050F681 | collapsed | emitted_local_manual | 40 | 27 | 16 | flag_producer_unsupported |
| 0x0050F6DC | collapsed | emitted_local_manual | 21 | 17 | 4 | direct_call_unsupported |
| 0x0050F713 | collapsed | emitted_local_manual | 50 | 41 | 12 | pop_without_push |
| 0x0050F788 | collapsed | emitted_local_manual | 37 | 26 | 14 | pop_without_push |
| 0x0050F7E2 | collapsed | emitted_local_manual | 22 | 13 | 9 | direct_call_unsupported |
| 0x0050F82B | collapsed | emitted_local_manual | 9 | 5 | 4 | direct_call_unsupported |
| 0x0050F841 | collapsed | emitted_local_manual | 18 | 11 | 7 | direct_call_unsupported |
| 0x0050F86C | collapsed | emitted_local_manual | 23 | 13 | 10 | direct_call_unsupported |
| 0x0050F8B1 | collapsed | emitted_local_manual | 23 | 13 | 10 | direct_call_unsupported |
| 0x0050F8FA | collapsed | emitted_local_manual | 18 | 17 | 1 | direct_call_unsupported |
| 0x0050F923 | collapsed | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0050F949 | collapsed | emitted_local_manual | 32 | 27 | 5 | indirect_call |
| 0x0050F9A0 | collapsed | emitted_local_manual | 38 | 27 | 11 | direct_call_unsupported |
| 0x0050FA0D | collapsed | emitted_local_manual | 16 | 12 | 4 | indirect_call |
| 0x0050FA31 | collapsed | emitted_local_manual | 11 | 8 | 3 | indirect_call |
| 0x0050FA4E | collapsed | emitted_local_manual | 67 | 47 | 23 | direct_call_unsupported |
| 0x0050FB02 | collapsed | emitted_local_manual | 41 | 27 | 16 | direct_call_unsupported |
| 0x0050FB6F | collapsed | emitted_local_manual | 7 | 6 | 1 | direct_call_unsupported |
| 0x0050FB83 | collapsed | emitted_local_manual | 34 | 30 | 4 | direct_call_unsupported |
| 0x0050FBDE | collapsed | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x0050FC0C | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x0050FC10 | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_jump |
| 0x0050FC18 | collapsed | emitted_auto | 11 | 11 | 0 | - |
| 0x0050FC2E | collapsed | emitted_local_manual | 4 | 3 | 1 | direct_call_unsupported |
| 0x0050FC3D | proc | emitted_local_manual | 3 | 2 | 1 | unknown_target |
| 0x0050FC4F | collapsed | emitted_local_manual | 12 | 11 | 1 | op_unsupported |
| 0x0050FC78 | collapsed | emitted_local_manual | 12 | 10 | 2 | op_unsupported |
| 0x0050FC9C | collapsed | emitted_local_manual | 57 | 41 | 16 | atomic_op |
| 0x0050FD27 | proc | emitted_local_manual | 5 | 4 | 1 | unknown_target |
| 0x0050FD32 | collapsed | emitted_local_manual | 22 | 17 | 6 | indirect_call |
| 0x0050FD6E | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_jump |
| 0x0050FD79 | collapsed | emitted_local_manual | 23 | 18 | 6 | indirect_call |
| 0x0050FDB8 | collapsed | emitted_local_manual | 5 | 4 | 1 | indirect_jump |
| 0x0050FDC6 | collapsed | emitted_local_manual | 21 | 17 | 6 | arg_address_taken |
| 0x0050FDFE | proc | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x0050FE1F | collapsed | emitted_local_manual | 20 | 18 | 2 | arg_address_taken |
| 0x0050FE59 | collapsed | emitted_local_manual | 45 | 26 | 19 | direct_call_unsupported |
| 0x0050FECD | collapsed | emitted_local_manual | 18 | 16 | 2 | direct_call_unsupported |
| 0x0050FEFE | collapsed | emitted_local_manual | 10 | 9 | 2 | undefined_value |
| 0x0050FF31 | collapsed | emitted_local_manual | 3 | 2 | 1 | unknown_target |
| 0x0050FF3F | collapsed | emitted_local_manual | 6 | 5 | 1 | op_unsupported |
| 0x0050FF4E | collapsed | emitted_local_manual | 10 | 9 | 1 | op_unsupported |
| 0x0050FF67 | collapsed | emitted_local_manual | 6 | 5 | 1 | direct_call_unsupported |
| 0x0050FF75 | collapsed | emitted_local_manual | 25 | 11 | 14 | direct_call_unsupported |
| 0x0050FFB3 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0050FFBA | collapsed | emitted_local_manual | 14 | 8 | 7 | pop_without_push |
| 0x0050FFE4 | collapsed | emitted_local_manual | 16 | 12 | 5 | direct_call_unsupported |
| 0x0050FFF4 | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x00510015 | collapsed | emitted_local_manual | 26 | 22 | 4 | arg_address_taken |
| 0x00510057 | collapsed | emitted_local_manual | 103 | 92 | 11 | direct_call_unsupported |
| 0x0051016D | collapsed | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x00510187 | collapsed | emitted_local_manual | 55 | 37 | 21 | push_cross_block |
| 0x0051020D | collapsed | emitted_local_manual | 33 | 28 | 5 | direct_call_unsupported |
| 0x00510276 | collapsed | emitted_local_manual | 49 | 31 | 18 | frame_slot_unknown |
| 0x00510315 | collapsed | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x0051033C | collapsed | emitted_local_manual | 761 | 709 | 56 | op_unsupported |
| 0x00510C34 | collapsed | emitted_local_manual | 49 | 45 | 6 | flag_producer_unsupported |
| 0x00510CC2 | collapsed | emitted_local_manual | 56 | 49 | 13 | undefined_value |
| 0x00510D62 | collapsed | emitted_local_manual | 253 | 227 | 26 | flag_producer_unsupported |
| 0x00511074 | collapsed | emitted_local_manual | 20 | 18 | 2 | direct_call_unsupported |
| 0x005110A7 | collapsed | emitted_local_manual | 6 | 5 | 1 | unknown_target |
| 0x005110B8 | collapsed | emitted_local_manual | 15 | 6 | 9 | direct_call_unsupported |
| 0x005110EF | proc | emitted_local_manual | 16 | 13 | 3 | direct_call_unsupported |
| 0x00511116 | collapsed | emitted_local_manual | 79 | 41 | 38 | fp_or_vector |
| 0x005111D1 | collapsed | emitted_local_manual | 62 | 44 | 20 | direct_call_unsupported |
| 0x0051126C | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00511275 | collapsed | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x0051128C | collapsed | emitted_local_manual | 7 | 6 | 1 | indirect_call |
| 0x0051129C | collapsed | emitted_local_manual | 42 | 33 | 10 | indirect_call |
| 0x00511304 | collapsed | emitted_local_manual | 16 | 15 | 1 | undefined_value |
| 0x00511327 | proc | emitted_auto | 3 | 3 | 0 | - |
| 0x00511335 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00511339 | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_jump |
| 0x00511340 | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_jump |
| 0x00511348 | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_jump |
| 0x00511350 | collapsed | emitted_local_manual | 6 | 5 | 2 | indirect_call |
| 0x0051135C | collapsed | emitted_local_manual | 23 | 19 | 4 | arg_address_taken |
| 0x00511394 | collapsed | emitted_local_manual | 15 | 14 | 1 | direct_call_unsupported |
| 0x005113BB | collapsed | emitted_local_manual | 49 | 34 | 18 | direct_call_unsupported |
| 0x00511447 | collapsed | emitted_local_manual | 35 | 24 | 12 | arg_address_taken |
| 0x005114B0 | collapsed | manual_function | 43 | 0 | 0 | frame_register_read |
| 0x00511518 | collapsed | emitted_local_manual | 16 | 11 | 6 | pop_without_push |
| 0x00511541 | collapsed | emitted_local_manual | 62 | 46 | 18 | direct_call_unsupported |
| 0x005115E2 | collapsed | emitted_local_manual | 8 | 7 | 1 | direct_call_unsupported |
| 0x005115F7 | collapsed | emitted_local_manual | 34 | 22 | 13 | direct_call_unsupported |
| 0x0051165D | collapsed | emitted_local_manual | 27 | 24 | 3 | atomic_op |
| 0x005116A1 | collapsed | emitted_local_manual | 27 | 19 | 10 | pop_without_push |
| 0x005116E6 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x005116EA | collapsed | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x00511707 | collapsed | emitted_local_manual | 46 | 37 | 9 | arg_address_taken |
| 0x0051177B | collapsed | emitted_local_manual | 43 | 30 | 13 | direct_call_unsupported |
| 0x005117FC | collapsed | emitted_local_manual | 21 | 12 | 9 | pop_without_push |
| 0x00511834 | collapsed | emitted_local_manual | 24 | 16 | 8 | indirect_call |
| 0x00511870 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x005118BB | collapsed | emitted_auto | 2 | 2 | 0 | - |
| 0x005118C3 | collapsed | emitted_local_manual | 18 | 15 | 3 | arg_address_taken |
| 0x005118EC | collapsed | emitted_local_manual | 18 | 15 | 3 | arg_address_taken |
| 0x00511915 | collapsed | emitted_auto | 9 | 9 | 0 | - |
| 0x0051192E | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x0051194F | collapsed | emitted_local_manual | 14 | 12 | 2 | direct_call_unsupported |
| 0x0051196D | collapsed | emitted_local_manual | 17 | 12 | 5 | direct_call_unsupported |
| 0x00511999 | collapsed | emitted_local_manual | 20 | 15 | 5 | pop_without_push |
| 0x005119D1 | collapsed | emitted_local_manual | 197 | 139 | 58 | direct_call_unsupported |
| 0x00511C20 | collapsed | emitted_local_manual | 19 | 17 | 2 | arg_address_taken |
| 0x00511C4F | collapsed | emitted_local_manual | 20 | 18 | 2 | arg_address_taken |
| 0x00511C80 | collapsed | emitted_local_manual | 23 | 19 | 4 | arg_address_taken |
| 0x00511CC1 | collapsed | emitted_local_manual | 32 | 24 | 8 | arg_address_taken |
| 0x00511D26 | collapsed | emitted_local_manual | 19 | 12 | 7 | indirect_call |
| 0x00511D66 | collapsed | emitted_local_manual | 36 | 24 | 12 | indirect_call |
| 0x00511DC1 | collapsed | emitted_local_manual | 37 | 32 | 6 | indirect_call |
| 0x00511E24 | proc | emitted_local_manual | 72 | 55 | 17 | direct_call_unsupported |
| 0x00511EE3 | collapsed | emitted_local_manual | 54 | 48 | 7 | arg_address_taken |
| 0x00511F6E | collapsed | manual_function | 53 | 0 | 0 | frame_register_read |
| 0x00511FF0 | collapsed | emitted_local_manual | 48 | 41 | 8 | direct_call_unsupported |
| 0x00512063 | collapsed | emitted_local_manual | 16 | 14 | 2 | arg_address_taken |
| 0x0051208B | proc | emitted_local_manual | 10 | 8 | 2 | direct_call_unsupported |
| 0x00512091 | collapsed | emitted_auto | 8 | 8 | 0 | - |
| 0x005120A3 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x005120AB | proc | manual_function | 17 | 0 | 0 | frame_modified |
| 0x005120B3 | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x005120D4 | proc | emitted_local_manual | 97 | 75 | 22 | direct_call_unsupported |
| 0x005121E3 | collapsed | emitted_local_manual | 37 | 32 | 5 | direct_call_unsupported |
| 0x00512243 | collapsed | emitted_local_manual | 63 | 48 | 17 | direct_call_unsupported |
| 0x005122DA | collapsed | emitted_local_manual | 130 | 100 | 31 | direct_call_unsupported |
| 0x00512428 | collapsed | emitted_local_manual | 21 | 19 | 2 | direct_call_unsupported |
| 0x00512454 | collapsed | emitted_local_manual | 193 | 117 | 80 | frame_slot_unknown |
| 0x00512686 | collapsed | emitted_local_manual | 54 | 40 | 15 | direct_call_unsupported |
| 0x00512722 | collapsed | emitted_local_manual | 79 | 52 | 27 | direct_call_unsupported |
| 0x005127DB | collapsed | emitted_local_manual | 82 | 58 | 24 | direct_call_unsupported |
| 0x005128BA | collapsed | emitted_local_manual | 65 | 55 | 10 | indirect_call |
| 0x00512958 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00512960 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x00512968 | collapsed | emitted_local_manual | 39 | 32 | 8 | indirect_call |
| 0x005129CB | collapsed | emitted_local_manual | 14 | 13 | 1 | indirect_call |
| 0x005129EC | collapsed | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x00512A0B | collapsed | emitted_local_manual | 24 | 15 | 9 | indirect_call |
| 0x00512A42 | collapsed | emitted_local_manual | 12 | 9 | 3 | direct_call_unsupported |
| 0x00512A61 | collapsed | emitted_local_manual | 5 | 4 | 1 | direct_call_unsupported |
| 0x00512A6D | collapsed | emitted_auto | 10 | 10 | 0 | - |
| 0x00512A81 | collapsed | emitted_local_manual | 19 | 18 | 1 | direct_call_unsupported |
| 0x00512AB0 | collapsed | emitted_local_manual | 12 | 8 | 4 | direct_call_unsupported |
| 0x00512ACF | collapsed | emitted_local_manual | 41 | 32 | 9 | direct_call_unsupported |
| 0x00512B33 | collapsed | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x00512B45 | proc | emitted_local_manual | 29 | 21 | 9 | direct_call_unsupported |
| 0x00512B8A | collapsed | emitted_local_manual | 49 | 33 | 16 | direct_call_unsupported |
| 0x00512C0D | collapsed | emitted_local_manual | 18 | 13 | 6 | indirect_call |
| 0x00512C44 | collapsed | emitted_local_manual | 74 | 56 | 18 | direct_call_unsupported |
| 0x00512D0C | collapsed | emitted_local_manual | 41 | 28 | 13 | direct_call_unsupported |
| 0x00512D85 | collapsed | emitted_local_manual | 52 | 41 | 11 | direct_call_unsupported |
| 0x00512E05 | collapsed | emitted_local_manual | 44 | 35 | 9 | direct_call_unsupported |
| 0x00512E7B | collapsed | emitted_local_manual | 13 | 12 | 1 | direct_call_unsupported |
| 0x00512E9B | collapsed | emitted_local_manual | 15 | 8 | 7 | indirect_call |
| 0x00512EC1 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x00512EC5 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x00512F10 | proc | emitted_local_manual | 15 | 10 | 5 | op_unsupported |
| 0x00512F2E | collapsed | emitted_local_manual | 3 | 2 | 1 | indirect_call |
| 0x00512F38 | collapsed | emitted_local_manual | 4 | 3 | 1 | indirect_call |
| 0x00512F49 | proc | emitted_local_manual | 26 | 20 | 6 | direct_call_unsupported |
| 0x00512F83 | collapsed | emitted_local_manual | 65 | 52 | 13 | direct_call_unsupported |
| 0x0051302F | collapsed | emitted_local_manual | 15 | 12 | 3 | direct_call_unsupported |
| 0x00513050 | collapsed | emitted_local_manual | 19 | 17 | 2 | arg_address_taken |
| 0x0051307E | collapsed | emitted_local_manual | 11 | 10 | 1 | indirect_call |
| 0x0051309D | label | emitted_local_manual | 8 | 7 | 1 | indirect_call |
| 0x005130B4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005130C0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x005130F0 | proc | emitted_local_manual | 17 | 16 | 1 | direct_call_unsupported |
| 0x00513120 | proc | emitted_auto | 13 | 13 | 0 | - |
| 0x00513140 | proc | emitted_local_manual | 80 | 72 | 11 | shift_variable |
| 0x00513220 | proc | emitted_local_manual | 68 | 54 | 17 | pop_without_push |
| 0x005132D0 | proc | emitted_local_manual | 18 | 17 | 1 | undefined_value |
| 0x00513300 | proc | emitted_local_manual | 77 | 68 | 11 | shift_variable |
| 0x005133C0 | proc | emitted_auto | 12 | 12 | 0 | - |
| 0x005133E0 | proc | emitted_local_manual | 14 | 13 | 1 | direct_call_unsupported |
| 0x0051C140 | label | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x0051C160 | label | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x0051C180 | label | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x0051C1A0 | label | emitted_local_manual | 8 | 5 | 3 | direct_call_unsupported |
| 0x0051C1C0 | proc | emitted_local_manual | 34 | 26 | 8 | direct_call_unsupported |
| 0x0051C220 | label | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x0051C236 | label | emitted_local_manual | 6 | 3 | 3 | direct_call_unsupported |
| 0x0051C24C | label | emitted_local_manual | 4 | 3 | 1 | direct_call_unsupported |
| 0x0051C25A | label | emitted_local_manual | 3 | 2 | 1 | direct_call_unsupported |
| 0x0051C265 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0051C270 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0051C27B | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0051C286 | proc | emitted_auto | 2 | 2 | 0 | - |
| 0x0051C291 | label | emitted_local_manual | 3 | 2 | 1 | indirect_call |
| 0x0051C29D | label | emitted_local_manual | 4 | 2 | 2 | direct_call_unsupported |
| 0x0051C2A9 | label | emitted_local_manual | 6 | 2 | 4 | direct_call_unsupported |
| 0x0051C2D0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0051C2E0 | proc | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0051C310 | label | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0051C340 | label | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0051C370 | label | emitted_local_manual | 11 | 10 | 1 | direct_call_unsupported |
| 0x0051C3A0 | proc | emitted_local_manual | 20 | 17 | 3 | direct_call_unsupported |
| 0x0051C3F0 | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0051C3FA | proc | emitted_local_manual | 2 | 1 | 1 | unknown_target |
| 0x0051C404 | proc | emitted_local_manual | 3 | 2 | 1 | unknown_target |
| 0x0051C418 | proc | emitted_local_manual | 5 | 4 | 1 | op_unsupported |
| 0x0051C423 | collapsed | emitted_local_manual | 5 | 4 | 2 | undefined_value |
| 0x005C3000 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3006 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C300C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3012 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3018 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C301E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3024 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C302A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3030 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3036 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C303C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3042 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3048 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C304E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3054 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C305A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3060 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3066 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C306C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3072 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3078 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C307E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3084 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C308A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3090 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3096 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C309C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30A2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30A8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30AE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30B4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30BA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30C0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30C6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30CC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30D2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30D8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30DE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30E4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30EA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30F0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30F6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C30FC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3102 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3108 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C310E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3114 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C311A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3120 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3126 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C312C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3132 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3138 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C313E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3144 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C314A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3150 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3156 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C315C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3162 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3168 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C316E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3174 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C317A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3180 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3186 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C318C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3192 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3198 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C319E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31A4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31AA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31B0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31B6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31BC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31C2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31C8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31CE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31D4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31DA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31E0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31E6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31EC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31F2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31F8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C31FE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3204 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C320A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3210 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3216 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C321C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3222 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3228 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C322E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3234 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C323A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3240 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3246 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C324C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3252 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3258 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C325E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3264 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C326A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3270 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3276 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C327C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3282 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3288 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C328E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3294 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C329A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32A0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32A6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32AC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32B2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32B8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32BE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32C4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32CA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32D0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32D6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32DC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32E2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32E8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32EE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32F4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C32FA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3300 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3306 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C330C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3312 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3318 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C331E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3324 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C332A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3330 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3336 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C333C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3342 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3348 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C334E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3354 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C335A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3360 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3366 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C336C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3372 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3378 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C337E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3384 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C338A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3390 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3396 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C339C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33A2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33A8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33AE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33B4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33BA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33C0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33C6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33CC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33D2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33D8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33DE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33E4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33EA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33F0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33F6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C33FC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3402 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3408 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C340E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3414 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C341A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3420 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3426 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C342C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3432 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3438 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C343E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3444 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C344A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3450 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3456 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C345C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3462 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3468 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C346E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3474 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C347A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3480 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3486 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C348C | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3492 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3498 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C349E | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34A4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34AA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34B0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34B6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34BC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34C2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34C8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34CE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34D4 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34DA | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34E0 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34E6 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34EC | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34F2 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34F8 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C34FE | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3504 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C350A | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3510 | proc | emitted_local_manual | 2 | 1 | 1 | indirect_jump |
| 0x005C3519 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C351F | proc | emitted_local_manual | 2 | 1 | 1 | indirect_jump |
| 0x005C3528 | proc | emitted_local_manual | 2 | 1 | 1 | indirect_jump |
| 0x005C3531 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3537 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C353D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3543 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3549 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C354F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3555 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C355B | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3561 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3567 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C356D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3573 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3579 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C357F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3585 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C358B | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3591 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3597 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C359D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35A3 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35A9 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35AF | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35B5 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35BB | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35C1 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35C7 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35CD | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35D3 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35D9 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35DF | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35E5 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35EB | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35F1 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35F7 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C35FD | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3603 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3609 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C360F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3615 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C361B | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3621 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3627 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C362D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3633 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3639 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C363F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3645 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C364B | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3651 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3657 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C365D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3663 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3669 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C366F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3675 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C367B | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3681 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3687 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C368D | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3693 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C3699 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C369F | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36A5 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36AB | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36B1 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36B7 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36BD | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36C3 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |
| 0x005C36C9 | collapsed | emitted_local_manual | 1 | 0 | 1 | indirect_jump |

## 附录 B：coverage 差异组（decoded vs static_insns）

### B.1 decoded < static_insns（123 组）

| ea | kind | status | static | decoded | deficit |
|---|---|---|---:|---:|---:|
| 0x00447810 | proc | emitted_local_manual | 2949 | 58 | 2891 |
| 0x00441E10 | proc | emitted_local_manual | 1829 | 69 | 1760 |
| 0x00444350 | proc | emitted_local_manual | 1761 | 62 | 1699 |
| 0x004B06D0 | proc | manual_function | 3606 | 2096 | 1510 |
| 0x0043E9F0 | proc | manual_function | 1808 | 428 | 1380 |
| 0x004B92F0 | proc | emitted_local_manual | 929 | 231 | 698 |
| 0x00445D70 | proc | emitted_local_manual | 861 | 174 | 687 |
| 0x00441410 | proc | manual_function | 734 | 109 | 625 |
| 0x0049EF60 | proc | emitted_local_manual | 591 | 82 | 509 |
| 0x00443B20 | proc | emitted_local_manual | 573 | 91 | 482 |
| 0x004C7870 | proc | emitted_local_manual | 778 | 445 | 333 |
| 0x004C7220 | proc | manual_function | 523 | 251 | 272 |
| 0x0041B9B0 | proc | emitted_local_manual | 403 | 178 | 225 |
| 0x004CA280 | proc | emitted_local_manual | 309 | 122 | 187 |
| 0x0041C300 | proc | emitted_local_manual | 289 | 112 | 177 |
| 0x0042A420 | proc | emitted_local_manual | 396 | 219 | 177 |
| 0x0041BF50 | proc | emitted_local_manual | 288 | 112 | 176 |
| 0x0042BA00 | proc | emitted_local_manual | 415 | 242 | 173 |
| 0x0042B4B0 | proc | emitted_local_manual | 439 | 289 | 150 |
| 0x00429460 | proc | manual_function | 263 | 125 | 138 |
| 0x004344A0 | proc | manual_function | 204 | 85 | 119 |
| 0x004E74B0 | collapsed | manual_function | 199 | 107 | 92 |
| 0x0043B9D0 | proc | emitted_local_manual | 138 | 56 | 82 |
| 0x0042AEA0 | proc | emitted_local_manual | 421 | 344 | 77 |
| 0x0042BF60 | proc | emitted_local_manual | 391 | 314 | 77 |
| 0x004BC550 | proc | emitted_local_manual | 136 | 61 | 75 |
| 0x00418CC0 | proc | manual_function | 107 | 42 | 65 |
| 0x0043C4D0 | proc | manual_function | 287 | 229 | 58 |
| 0x00418B90 | proc | manual_function | 84 | 32 | 52 |
| 0x0046DED0 | proc | emitted_local_manual | 322 | 275 | 47 |
| 0x00471DF0 | proc | emitted_local_manual | 1425 | 1382 | 43 |
| 0x004E1950 | proc | emitted_local_manual | 116 | 77 | 39 |
| 0x00437250 | proc | emitted_local_manual | 89 | 54 | 35 |
| 0x00481D10 | proc | emitted_local_manual | 63 | 28 | 35 |
| 0x004828E0 | proc | emitted_local_manual | 65 | 30 | 35 |
| 0x004734F0 | proc | manual_function | 973 | 939 | 34 |
| 0x00481BC0 | proc | emitted_local_manual | 44 | 10 | 34 |
| 0x00485BA0 | proc | manual_function | 161 | 129 | 32 |
| 0x0040B510 | proc | manual_function | 122 | 93 | 29 |
| 0x00410160 | proc | manual_function | 1311 | 1287 | 24 |
| 0x0046E3E0 | proc | manual_function | 593 | 569 | 24 |
| 0x004538B0 | proc | emitted_local_manual | 54 | 32 | 22 |
| 0x0047E500 | proc | manual_function | 83 | 61 | 22 |
| 0x0047ECB0 | proc | manual_function | 184 | 163 | 21 |
| 0x004BC120 | proc | manual_function | 106 | 86 | 20 |
| 0x0040ED40 | proc | manual_function | 729 | 711 | 18 |
| 0x0044D850 | proc | emitted_local_manual | 176 | 158 | 18 |
| 0x0044DA60 | proc | emitted_local_manual | 176 | 158 | 18 |
| 0x0040E740 | proc | manual_function | 87 | 70 | 17 |
| 0x0048A520 | proc | manual_function | 79 | 62 | 17 |
| 0x0040DDD0 | proc | manual_function | 69 | 53 | 16 |
| 0x0042AB70 | proc | manual_function | 89 | 73 | 16 |
| 0x0045D4E0 | proc | manual_function | 89 | 73 | 16 |
| 0x0047CD20 | proc | manual_function | 86 | 70 | 16 |
| 0x0047CE00 | proc | manual_function | 143 | 127 | 16 |
| 0x0040E5B0 | proc | manual_function | 67 | 52 | 15 |
| 0x0042A2C0 | proc | manual_function | 67 | 52 | 15 |
| 0x0042A370 | proc | manual_function | 67 | 52 | 15 |
| 0x0045CB80 | proc | manual_function | 67 | 52 | 15 |
| 0x0045CC30 | proc | manual_function | 67 | 52 | 15 |
| 0x0045D400 | proc | manual_function | 82 | 67 | 15 |
| 0x0045D5B0 | proc | manual_function | 67 | 52 | 15 |
| 0x0048A470 | proc | manual_function | 67 | 52 | 15 |
| 0x0048DB80 | proc | manual_function | 155 | 141 | 14 |
| 0x004E5BC0 | proc | emitted_local_manual | 411 | 398 | 13 |
| 0x0040A4C0 | proc | manual_function | 309 | 297 | 12 |
| 0x004B77E0 | proc | emitted_local_manual | 65 | 53 | 12 |
| 0x0047EEA0 | proc | manual_function | 205 | 195 | 10 |
| 0x004A4DC0 | proc | emitted_local_manual | 235 | 225 | 10 |
| 0x004B5090 | proc | manual_function | 73 | 64 | 9 |
| 0x004BA890 | proc | manual_function | 938 | 929 | 9 |
| 0x0040C910 | proc | manual_function | 81 | 73 | 8 |
| 0x0040C9F0 | proc | manual_function | 81 | 73 | 8 |
| 0x004AA490 | proc | manual_function | 81 | 73 | 8 |
| 0x004AA570 | proc | manual_function | 81 | 73 | 8 |
| 0x0040BC60 | proc | manual_function | 79 | 72 | 7 |
| 0x0040FCC0 | proc | manual_function | 102 | 95 | 7 |
| 0x00429FE0 | proc | manual_function | 80 | 73 | 7 |
| 0x0042A0B0 | proc | manual_function | 79 | 72 | 7 |
| 0x00432600 | proc | manual_function | 102 | 95 | 7 |
| 0x0043A4C0 | proc | manual_function | 80 | 73 | 7 |
| 0x0045C520 | proc | manual_function | 92 | 85 | 7 |
| 0x0045DA80 | proc | manual_function | 104 | 97 | 7 |
| 0x0045DB90 | proc | manual_function | 85 | 78 | 7 |
| 0x0045DC70 | proc | manual_function | 98 | 91 | 7 |
| 0x0047AAF0 | proc | manual_function | 76 | 69 | 7 |
| 0x0048A6B0 | proc | manual_function | 85 | 78 | 7 |
| 0x0048F0E0 | proc | manual_function | 92 | 85 | 7 |
| 0x004E4BF0 | proc | emitted_local_manual | 173 | 166 | 7 |
| 0x0040AAE0 | proc | manual_function | 269 | 263 | 6 |
| 0x0040E810 | proc | manual_function | 84 | 79 | 5 |
| 0x00478E80 | proc | manual_function | 76 | 71 | 5 |
| 0x0047C4F0 | proc | manual_function | 116 | 111 | 5 |
| 0x00483940 | proc | manual_function | 110 | 105 | 5 |
| 0x0047CFC0 | proc | emitted_local_manual | 25 | 21 | 4 |
| 0x004D6E60 | proc | manual_function | 55 | 51 | 4 |
| 0x00429270 | proc | manual_function | 54 | 51 | 3 |
| 0x0043AC00 | proc | manual_function | 52 | 49 | 3 |
| 0x004580F0 | proc | manual_function | 54 | 51 | 3 |
| 0x00459410 | proc | manual_function | 57 | 54 | 3 |
| 0x004594A0 | proc | manual_function | 54 | 51 | 3 |
| 0x00478C30 | proc | manual_function | 55 | 52 | 3 |
| 0x0048EDD0 | proc | manual_function | 54 | 51 | 3 |
| 0x0048EF70 | proc | manual_function | 58 | 55 | 3 |
| 0x004E5610 | proc | emitted_local_manual | 317 | 314 | 3 |
| 0x00439200 | proc | emitted_local_manual | 1139 | 1137 | 2 |
| 0x00461A10 | proc | manual_function | 437 | 435 | 2 |
| 0x004DE700 | proc | emitted_local_manual | 1727 | 1725 | 2 |
| 0x00401100 | proc | manual_function | 244 | 243 | 1 |
| 0x0040AEE0 | proc | emitted_local_manual | 321 | 320 | 1 |
| 0x00424970 | proc | manual_function | 376 | 375 | 1 |
| 0x0044C360 | proc | emitted_local_manual | 152 | 151 | 1 |
| 0x0044E320 | proc | manual_function | 361 | 360 | 1 |
| 0x0045B2B0 | proc | manual_function | 478 | 477 | 1 |
| 0x0045FF00 | proc | manual_function | 1791 | 1790 | 1 |
| 0x00462040 | proc | manual_function | 1386 | 1385 | 1 |
| 0x004634B0 | proc | manual_function | 1695 | 1694 | 1 |
| 0x00478B30 | proc | manual_function | 86 | 85 | 1 |
| 0x00496EF0 | proc | emitted_local_manual | 121 | 120 | 1 |
| 0x004A0120 | proc | emitted_local_manual | 283 | 282 | 1 |
| 0x004D78C0 | proc | emitted_local_manual | 89 | 88 | 1 |
| 0x004D9270 | proc | emitted_local_manual | 141 | 140 | 1 |
| 0x004DD020 | proc | emitted_local_manual | 117 | 116 | 1 |

### B.2 decoded > static_insns（13 组）

| ea | kind | status | static | decoded | surplus |
|---|---|---|---:|---:|---:|
| 0x004E73EB | proc | manual_function | 4 | 61 | 57 |
| 0x004B5500 | proc | manual_function | 25 | 72 | 47 |
| 0x005120AB | proc | manual_function | 2 | 17 | 15 |
| 0x00509E7E | proc | manual_function | 15 | 29 | 14 |
| 0x004137D1 | proc | manual_function | 1 | 13 | 12 |
| 0x0047F930 | proc | manual_function | 4 | 16 | 12 |
| 0x0051208B | proc | emitted_local_manual | 2 | 10 | 8 |
| 0x0041B640 | proc | manual_function | 239 | 243 | 4 |
| 0x0043A740 | proc | emitted_local_manual | 273 | 275 | 2 |
| 0x004EA2FD | proc | manual_function | 11 | 13 | 2 |
| 0x00412290 | proc | manual_function | 1403 | 1404 | 1 |
| 0x0045F6C0 | proc | emitted_local_manual | 667 | 668 | 1 |
| 0x004EC7FF | proc | emitted_local_manual | 16 | 17 | 1 |

## 附录 C：spot 数 >20 的 (reason, class, form) 完整清单

| spots | distinct funcs | reason | class | form |
|---:|---:|---|---|---|
| 15267 | 3445 | direct_call_unsupported | gp | call(sym) |
| 7221 | 2965 | pop_without_push | gp | pop(r32) |
| 4932 | 1084 | arg_address_taken | gp | lea(r32,m_ebp32) |
| 3108 | 1860 | undefined_value | gp | push(r32) |
| 2695 | 853 | indirect_call | gp | call(r32) |
| 2591 | 1187 | push_cross_block | gp | push(r32) |
| 1750 | 956 | undefined_value | gp | phi |
| 1720 | 709 | unknown_target | gp | jmp(rel) |
| 1581 | 156 | fp_or_vector | x87 | fstp(m_ebp32) |
| 1483 | 112 | fp_or_vector | x87 | fld(m_mem32) |
| 1408 | 198 | fp_or_vector | x87 | fld(m_ebp32) |
| 1376 | 630 | indirect_call | gp | call(m_abs32) |
| 943 | 49 | fp_or_vector | x87 | fst(m_mem32) |
| 939 | 136 | fp_or_vector | x87 | fstp(m_mem32) |
| 791 | 52 | fp_or_vector | x87 | fmul(st,st) |
| 765 | 382 | flag_producer_unsupported | gp | jnz(rel) |
| 735 | 607 | segment_override | gp | mov(m_fs32,r32) |
| 702 | 234 | flag_producer_unsupported | gp | jz(rel) |
| 529 | 87 | fp_or_vector | x87 | fxch(st) |
| 510 | 463 | esp_relative | gp | mov(r32,m_esp32) |
| 510 | 119 | fp_or_vector | x87 | fstp(st) |
| 503 | 182 | push_cross_block | gp | push(imm) |
| 433 | 79 | fp_or_vector | x87 | fld(st) |
| 399 | 129 | fp_or_vector | x87 | fstp(m_esp32) |
| 393 | 153 | op_unsupported | gp | imul(r32,r32) |
| 344 | 52 | fp_or_vector | x87 | faddp(st,st) |
| 332 | 45 | fp_or_vector | x87 | fst(m_ebp32) |
| 331 | 331 | indirect_jump | gp | jmp(m_abs32) |
| 329 | 88 | fp_or_vector | x87 | fild(m_ebp32) |
| 296 | 82 | fp_or_vector | x87 | fnstsw(r16) |
| 295 | 123 | frame_slot_unknown | gp | mov(m_ebp32,r32) |
| 278 | 101 | frame_slot_unknown | gp | mov(r32,m_ebp32) |
| 271 | 30 | fp_or_vector | x87 | fadd(m_mem32) |
| 259 | 22 | fp_or_vector | x87 | fadd(m_ebp32) |
| 246 | 33 | fp_or_vector | x87 | fsub(m_mem32) |
| 233 | 160 | indirect_call | gp | call(m_mem32) |
| 228 | 59 | shift_variable | gp | shl(r32,r8) |
| 218 | 36 | fp_or_vector | x87 | fmul(m_mem32) |
| 210 | 52 | fp_or_vector | x87 | fmulp(st,st) |
| 207 | 1 | undefined_value | gp | movzx(r32,m_mem8) |
| 205 | 29 | fp_or_vector | x87 | fmul(m_ebp32) |
| 200 | 132 | fp_or_vector | x87 | fldz() |
| 182 | 104 | string_op | string | rep:movsd() |
| 170 | 69 | op_unsupported | gp | imul(r32,r32,imm) |
| 168 | 4 | undefined_value | gp | test(r32,r32) |
| 166 | 95 | flag_producer_unsupported | gp | jns(rel) |
| 164 | 130 | op_unsupported | gp | sbb(r32,r32) |
| 162 | 8 | op_unsupported | gp | setnle(r8) |
| 161 | 96 | fp_or_vector | x87 | fld1() |
| 154 | 58 | fp_or_vector | x87 | fmul(m_abs64) |
| 154 | 21 | fp_or_vector | x87 | fsub(st,st) |
| 148 | 28 | shift_variable | gp | shr(r32,r8) |
| 145 | 55 | fp_or_vector | x87 | fld(m_ebp64) |
| 144 | 101 | undefined_value | gp | mov(r32,m_mem32) |
| 138 | 116 | undefined_value | gp | mov(r32,r32) |
| 129 | 53 | flag_unsupported_bit | gp | jp(rel) |
| 128 | 106 | atomic_op | atomic | lock:xadd(m_mem32,r32) |
| 128 | 29 | fp_or_vector | x87 | fadd(st,st) |
| 128 | 65 | frame_slot_unknown | gp | push(m_ebp32) |
| 122 | 71 | op_unsupported | gp | imul(r32) |
| 118 | 53 | fp_or_vector | x87 | fstp(m_esp64) |
| 115 | 74 | op_unsupported | gp | mul(r32) |
| 114 | 46 | fp_or_vector | x87 | fstp(m_ebp64) |
| 110 | 89 | op_unsupported | gp | setnz(r8) |
| 106 | 34 | op_unsupported | gp | rol(r32,imm) |
| 104 | 18 | fp_or_vector | mmx | movq(mm,mm) |
| 102 | 16 | fp_or_vector | mmx | pand(mm,mm) |
| 102 | 49 | op_unsupported | gp | idiv(r32) |
| 100 | 51 | op_unsupported | gp | imul(r32,m_ebp32) |
| 96 | 78 | frame_slot_unknown | gp | and(m_ebp32,imm) |
| 95 | 25 | op_unsupported | gp | ror(r32,imm) |
| 93 | 60 | op_unsupported | gp | seto(r8) |
| 90 | 25 | fp_or_vector | x87 | fcom(st) |
| 85 | 74 | indirect_jump | gp | jmp(m_mem32) |
| 85 | 26 | shift_variable | gp | sar(r32,r8) |
| 84 | 26 | fp_or_vector | mmx | psrlw(mm,imm) |
| 82 | 25 | fp_or_vector | x87 | fld(m_abs32) |
| 82 | 59 | op_unsupported | gp | setz(r8) |
| 78 | 49 | atomic_op | atomic | lock:cmpxchg(m_mem32,r32) |
| 78 | 14 | fp_or_vector | x87 | fldcw(m_ebp16) |
| 76 | 19 | op_unsupported | string | movsd() |
| 75 | 39 | fp_or_vector | x87 | fld(m_abs64) |
| 75 | 33 | op_unsupported | gp | div(r32) |
| 74 | 24 | fp_or_vector | mmx | paddw(mm,mm) |
| 71 | 44 | frame_slot_unknown | gp | mov(m_ebp32,imm) |
| 70 | 14 | arg_address_taken | gp | lea(r32,m_ebp_idx32) |
| 70 | 58 | frame_slot_unknown | gp | or(m_ebp32,imm) |
| 67 | 17 | fp_or_vector | x87 | fsubp(st,st) |
| 65 | 15 | fp_or_vector | x87 | fcomp(st) |
| 65 | 26 | fp_or_vector | x87 | fild(m_mem32) |
| 63 | 39 | fp_or_vector | x87 | fdiv(m_abs64) |
| 62 | 24 | fp_or_vector | mmx | pmullw(mm,mm) |
| 62 | 35 | fp_or_vector | x87 | fadd(m_abs64) |
| 62 | 29 | fp_or_vector | x87 | fchs() |
| 62 | 35 | frame_slot_unknown | gp | mov(m_ebp8,imm) |
| 61 | 22 | fp_or_vector | x87 | fsubrp(st,st) |
| 60 | 24 | fp_or_vector | mmx | psllw(mm,imm) |
| 59 | 15 | undefined_value | gp | mov(m_ebp32,r32) |
| 58 | 47 | op_unsupported | atomic | xchg(m_mem32,r32) |
| 58 | 32 | op_unsupported | gp | not(r32) |
| 56 | 43 | flag_cross_block | gp | jz(rel) |
| 56 | 29 | op_unsupported | string | movsx(r32,r8) |
| 54 | 35 | flag_cross_block | gp | jnz(rel) |
| 52 | 22 | fp_or_vector | x87 | fwait() |
| 50 | 10 | fp_or_vector | mmx | psraw(mm,imm) |
| 50 | 34 | op_unsupported | gp | imul(r32,m_mem32) |
| 47 | 13 | frame_indexed | gp | mov(r32,m_ebp_idx32) |
| 45 | 22 | op_unsupported | string | movsx(r32,m_mem8) |
| 43 | 14 | fp_or_vector | x87 | fnstcw(m_ebp16) |
| 42 | 20 | fp_or_vector | mmx | punpcklbw(mm,mm) |
| 41 | 20 | flag_cross_block | gp | jnle(rel) |
| 41 | 19 | flag_unsupported_bit | gp | jnp(rel) |
| 41 | 16 | form_unsupported | gp | movzx(r32,m_ebp16) |
| 41 | 11 | frame_indexed | gp | mov(m_ebp_idx32,r32) |
| 40 | 22 | fp_or_vector | mmx | pxor(mm,mm) |
| 40 | 24 | fp_or_vector | x87 | fidiv(m_ebp32) |
| 38 | 22 | fp_or_vector | mmx | movq(mm,m_ebp64) |
| 38 | 14 | fp_or_vector | mmx | por(mm,mm) |
| 38 | 12 | fp_or_vector | x87 | fabs() |
| 38 | 3 | undefined_value | gp | cmp(r8,imm) |
| 36 | 36 | esp_relative | gp | sub(m_esp32,imm) |
| 36 | 34 | flag_producer_unsupported | gp | js(rel) |
| 36 | 10 | form_unsupported | gp | shl(r16,r8) |
| 36 | 8 | fp_or_vector | mmx | psubw(mm,mm) |
| 36 | 19 | fp_or_vector | x87 | fdivp(st,st) |
| 34 | 17 | fp_or_vector | x87 | fcompp() |
| 34 | 4 | undefined_value | gp | dec(r32) |
| 34 | 21 | undefined_value | gp | mov(r8,m_mem8) |
| 32 | 16 | fp_or_vector | x87 | fimul(m_ebp32) |
| 32 | 7 | fp_or_vector | x87 | fistp(m_ebp64) |
| 32 | 12 | fp_or_vector | x87 | fld(m_mem64) |
| 32 | 18 | fp_or_vector | x87 | fstp(m_mem64) |
| 31 | 5 | fp_or_vector | x87 | fiadd(m_ebp32) |
| 31 | 15 | frame_slot_unknown | gp | cmp(m_ebp32,imm) |
| 31 | 17 | string_op | string | rep:stosd() |
| 30 | 14 | fp_or_vector | mmx | movq(mm,m_mem64) |
| 30 | 21 | op_unsupported | gp | sbb(r32,imm) |
| 28 | 21 | flag_producer_unsupported | gp | jl(rel) |
| 28 | 28 | fp_or_vector | sse | emms() |
| 28 | 12 | fp_or_vector | x87 | fadd(m_ebp64) |
| 28 | 5 | undefined_value | gp | add(r32,imm) |
| 28 | 1 | undefined_value | gp | cmp(r32,m_mem32) |
| 27 | 26 | indirect_jump | gp | jmp(r32) |
| 27 | 24 | undefined_value | gp | xor(r8,r8) |
| 26 | 13 | fp_or_vector | mmx | movd(mm,r32) |
| 26 | 17 | fp_or_vector | x87 | fdivrp(st,st) |
| 25 | 3 | undefined_value | gp | movzx(r32,r8) |
| 24 | 12 | fp_or_vector | mmx | movd(mm,m_mem32) |
| 24 | 5 | fp_or_vector | x87 | fadd(m_abs32) |
| 24 | 4 | fp_or_vector | x87 | fsubr(st,st) |
| 24 | 20 | fp_or_vector | x87 | fucompp() |
| 24 | 14 | push_cross_block | gp | push(m_ebp32) |
| 24 | 4 | string_op | string | stosd() |
| 23 | 16 | flag_producer_unsupported | gp | jnl(rel) |
| 23 | 12 | fp_or_vector | x87 | fmul(m_ebp64) |
| 22 | 2 | fp_or_vector | sse | repne:subsd(xmm,xmm) |
| 22 | 15 | fp_or_vector | x87 | fst(m_ebp64) |
| 22 | 12 | frame_slot_unknown | gp | cmp(m_ebp32,r32) |
| 22 | 10 | op_unsupported | gp | adc(r32,r32) |
| 22 | 22 | op_unsupported | gp | setns(r8) |
| 22 | 10 | op_unsupported | string | movsx(r32,m_ebp16) |
| 21 | 14 | fp_or_vector | x87 | fsub(m_abs64) |
| 21 | 12 | indirect_call | gp | call(m_ebp32) |
| 21 | 2 | op_unsupported | gp | imul(r32,m_abs32) |
| 21 | 4 | undefined_value | gp | inc(r32) |

