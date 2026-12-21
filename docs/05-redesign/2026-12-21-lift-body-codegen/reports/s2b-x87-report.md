# age-engine body codegen — S2b-x87 报告

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` §21。
主输出：`.tmp/age-codegen/generated/`（21 件）；确定性第二跑 `.tmp/age-codegen/.verify/`，比对后已删除。
**未 commit**；未改 ABI 骨架 / overrides / 组数据 / CMake；未改 `validator.cpp`；未改 decode/IR。

## 0. 结论

- **x87 识别口径：emitter 侧表**（`lower.cpp` 的 `X87Desc` 表：mnemonic + 已解码操作数/宽度）。
  **没有**在 `DecodedInsn` 追加字段，也没有改 `decode.cpp` / `ir.*` / `validator.*`。
- x87 指令降为 `age::generated::rt::x87_*` 空 inline stub 调用；生成 C++ 内没有 x87/FPU/FENV/EFLAGS 状态变量。
- 全量 5,550 组：x87 `fp_or_vector` spot **14,690 → 0**（所有支持的 x87 形态均已 lowering），
  x87 残量 571 条 / 198 函数全部落在既有 manual 类别（esp-relative / frame_slot_unknown / frame_indexed），
  没有猜、没有静默跳过。`fp_or_vector` 总 spot 15,782 → 1,092（残量全是 MMX 914 + SSE 178）。
- local spots 71,090 → 56,971（−14,119）；`emitted_auto` 1,171 → 1,251；`lowered` 216,180 → 230,299。
- 具名 CTest `age-engine-body-emit` 1/1 Passed；21 件两次生成同哈希；16 part 逐个 `-fsyntax-only` 16/16；
  生成 C++ 全文禁词扫描 0 命中；初始 3 个守卫变异与复审要求补覆盖后的 3 个原绿变异均实测红并已还原。
- **复审收口（§22）已补**：`guard_x87_helpers` 增加 m16int/m80、fst/fist/fistp、算术内存/整数算术、
  fsubr/fdivr 反向等形状断言；kSafe 补 `fbld/fbstp/ficom/ficomp/fldl2t`；
  补覆盖后原 3 个绿变异全部变红，生成物 21 件哈希不变。

## 1. 改动文件

- `apps/age-engine/src/codegen/emit/lower.cpp`
  - 新增 x87 mnemonic 表（`X87Kind` / `X87Desc` / `find_x87_desc`）。
  - 新增 `plan_x87_memory`：x87 专属内存规则（支持 16/32/64/80 位访问；栈参按覆盖它的 ABI 参数
    取 `argN` 的 u32/u64 值位，支持 64 位参数内部的 ±位移；`[ebp-d]`/`[reg+...]` 传地址；
    `[esp...]`/frame-indexed/segment/frame-unknown 保持既有 manual 类别）。
  - `check_instruction` 在 `fp_or_vector` 拒绝之前先识别支持的 x87 表项并做形态校验；
    非表内 x87（如 fcomi/fldenv）仍走原 `fp_or_vector` manual。
  - `lower_instruction` 顶部对表内 x87 调用 `lower_x87`。
  - `is_known_no_flag_mnemonic` 的 x87 pure 名单是**显式枚举**，本次补齐了涉及/常用助记符，
    并按复审加入 `fbld/fbstp/ficom/ficomp/fldl2t`（当前语料 0 条）。`fcomi/fucomi/fcomip/fucomip`
    不在名单中（写 EFLAGS，仍按未知 flag 写入者保守阻塞）。不声称覆盖 x87 全集；未列出的助记符保守阻塞。
  - 复审收口另加：`guard_x87_helpers` 的宽度/非 pop store/算术内存/整数算术/反向名断言。
- `apps/age-engine/src/codegen/emit/render.cpp`
  - `support.hpp` 增加固定全集的 x87 空 inline stub（宽度/pop/ST 索引/地址或值位/控制/状态）。
- `apps/age-engine/tests/body_emit_guard.cpp`
  - 新增 `guard_x87_helpers`；更新旧用例（fld 不再 manual；x87 不支持形态改用 `fldenv`；
    comment sanitize 改用 `[esp]` 的 fldcw/fnstcw 触发既有 manual 类别并验证 TSV 保留真实 mnemonic）；
    support header 增加 x87 stub inline 断言。
- 未改：`emit.h`、`tables.*`、`body_emit_gen.cpp`、`CMakeLists.txt`、ABI 数据、`validator.cpp`、decode/IR。

## 2. x87 识别与 helper 表口径

表在 emitter 侧按 **mnemonic** 选类，再校验 **已解码的可见操作数**（数量、ST 索引、内存宽度）。
没有引入额外的识别启发式；遇到表内 mnemonic 但形态不匹配 → `FpOrVector` manual；表外 x87 → 原 `FpOrVector` manual。

| 类别 | 指令（当前表） | helper 调用形状 |
|---|---|---|
| load | fld / fild | `x87_load_st(index)`；内存：`x87_load_<m32|m64|m80|m16int|m32int|m64int>(address)` 或栈参 `..._bits(bits)` |
| store | fst/fstp/fist/fistp | `x87_store_st[_pop](index)`；内存：`x87_store_<width>[_pop](address)` 或栈参 `x87_store_<width>[_pop]_bits()` 返回值位并合并进 `argN` |
| arith | fadd/faddp/fmul/fmulp/fsub/fsubp/fsubr/fsubrp/fdiv/fdivp/fdivr/fdivrp | 寄存器：`x87_<add|multiply|subtract|subtract_reversed|divide|divide_reversed>_st[_pop](dst, src)`；内存：`x87_<op>_<m32|m64>(address)` / `..._bits(bits)` |
| int arith | fiadd/fimul/fisub/fisubr/fidiv/fidivr | `x87_<op>_int_<m16int|m32int|m64int>(address)` / `..._bits(bits)` |
| compare | fcom/fcomp/fcompp/fucom/fucomp/fucompp | `x87_compare[_pop]_st(index)`、`x87_compare[_pop]_<m32|m64>(address)`、`x87_compare_pop2()`；unordered 用 `x87_compare_unordered_*` |
| exchange | fxch | `x87_exchange_st(index)` |
| control | fldcw / fnstcw / fstcw | `x87_load_control(address)` / `x87_load_control_bits(bits)`；`x87_store_control(address)` / `x87_store_control_bits()` |
| status | fnstsw / fstsw | `ax → eax = (eax & 0xffff0000u) \| (x87_status_word() & 0x0000ffffu)`；内存 → `x87_store_status(address)` / `x87_store_status_bits()` |
| wait | fwait / wait | `x87_wait()` |
| constant | fldz/fld1/fldpi/fldl2e/fldlg2/fldln2 | `x87_push_zero/one/pi/log2_e/log10_2/log_e_2()` |
| unary | fchs/fabs/fsqrt/frndint/fscale/fsin/fcos/fsincos/fptan/fpatan/fprem/fprem1/f2xm1/fyl2x/fyl2xp1/ftst/fxam/fnclex/fclex/fninit/finit/fnop/fdecstp/fincstp | `x87_negate/abs/sqrt/round_integral/...` |

- **表内常量完整清单**：`fldz/fld1/fldpi/fldl2e/fldlg2/fldln2`（`fldl2t` **不**在表内）。
- **表外/未支持清单**（当前 5,550 输出 0 条；出现则保持 `FpOrVector` manual）：
  `fbld/fbstp/ficom/ficomp/fldl2t`、`fldenv/fstenv/fnstenv/fnsave/frstor/ffree/ffreep/fisttp/fxtract/fsetpm/feni/fdisi` 等，
  以及 `fcomi/fucomi/fcomip/fucomip`。前五者已进 kSafe（不写 EFLAGS；其中 `fldl2t` 是未支持常量），
  后四者写 EFLAGS，不进 pure 名单、保持 manual 并阻塞 flag 扫描。
- **地址/值位**：`[ebp+8+4k]` 栈参是 C++ 参数（不是 guest memory）→ 读时传 `argN` 的 u32/u64 位，
  写时用 `..._bits()` 返回值位合并回 `argN`（高位保留；32 位参数/64 位参数内部偏移都按位掩码处理）。
  `[ebp-d]` 与 `[reg+...]`/绝对地址 → 传 `rt::frame_base()+...` 或既有 `read_address` 地址。
  `[esp...]`、frame-indexed、segment override、无帧的 ebp 访问保持既有 manual 类别。
- **fnstsw ax**：生成 `eax = (eax & 0xffff0000u) | (rt::x87_status_word() & 0x0000ffffu);`，保留高 16 位。
- **禁词**：helper 名只用 `x87_*`（load/store/status/compare/...），不带 `fldcw`/`fnstcw`/`st0..st7`/`fenv` 等；
  生成 C++ 的 token 扫描通过（注释同样经过既有 `comment_safe`）。
- **空 stub**：`support.hpp` 固定输出全部 x87 stub，全部 `inline`，参数 `(void)` 吸收，非 void 返回 `{}`；确定性不变。

## 3. 计数前后

基线：S2a-2（`s2a2-report.md`）；x87 逐 mnemonic 的基线取 `s2a-out-a/manual.tsv`（S2a-2 只改了 imul，x87 计数不变）。

| 指标 | S2a-2 前 | 本次后 | 变化 |
|---|---:|---:|---:|
| status emitted_auto | 1,171 | 1,251 | +80 |
| status emitted_local_manual | 4,044 | 3,964 | −80 |
| status manual_function | 335 | 335 | 0 |
| local spots | 71,090 | 56,971 | −14,119 |
| manual rows（含 whole） | 71,425 | 57,306 | −14,119 |
| decoded insns | 343,303 | 343,303 | 0 |
| lowered insns | 216,180 | 230,299 | +14,119 |
| x87 class spot rows | 14,690 | 571 | −14,119 |
| x87 class 函数数 | 465 | 198 | −267 |
| reason `fp_or_vector` rows | 15,782 | 1,092 | −14,690 |
| reason `fp_or_vector` 函数数 | 494 | 32 | −462 |

`fp_or_vector` 后残量按 class：`mmx` 914、`sse` 178（x87 0）。

### 逐 mnemonic（前 → 后，lowered）

| mnemonic | 前 | 后 | lowered |
|---|---:|---:|---:|
| fstp | 3699 | 524 | 3175 |
| fld | 3688 | 11 | 3677 |
| fmul | 1409 | 0 | 1409 |
| fst | 1323 | 16 | 1307 |
| fadd | 773 | 0 | 773 |
| fxch | 529 | 0 | 529 |
| fsub | 446 | 0 | 446 |
| fild | 413 | 0 | 413 |
| faddp | 344 | 0 | 344 |
| fnstsw | 305 | 7 | 298 |
| fmulp | 210 | 0 | 210 |
| fldz | 200 | 0 | 200 |
| fld1 | 161 | 0 | 161 |
| fcom | 113 | 0 | 113 |
| fdiv | 112 | 0 | 112 |
| fcomp | 104 | 0 | 104 |
| fldcw | 86 | 7 | 79 |
| fsubp | 67 | 0 | 67 |
| fsubr | 63 | 0 | 63 |
| fchs | 62 | 0 | 62 |
| fsubrp | 61 | 0 | 61 |
| fwait | 52 | 0 | 52 |
| fnstcw | 49 | 6 | 43 |
| fiadd | 45 | 0 | 45 |
| fidiv | 43 | 0 | 43 |
| fistp | 40 | 0 | 40 |
| fabs | 38 | 0 | 38 |
| fdivp | 36 | 0 | 36 |
| fimul | 35 | 0 | 35 |
| fcompp | 34 | 0 | 34 |
| fdivr | 29 | 0 | 29 |
| fdivrp | 26 | 0 | 26 |
| fucompp | 24 | 0 | 24 |
| fucomp | 12 | 0 | 12 |
| fisub | 8 | 0 | 8 |
| frndint | 7 | 0 | 7 |
| fscale | 6 | 0 | 6 |
| fcos | 4 | 0 | 4 |
| ftst | 4 | 0 | 4 |
| fyl2x | 4 | 0 | 4 |
| fldln2 | 3 | 0 | 3 |
| fpatan | 3 | 0 | 3 |
| fsin | 3 | 0 | 3 |
| fxam | 3 | 0 | 3 |
| f2xm1 | 2 | 0 | 2 |
| fidivr | 2 | 0 | 2 |
| fnclex | 2 | 0 | 2 |
| fprem1 | 2 | 0 | 2 |
| fldl2e | 1 | 0 | 1 |
| fldlg2 | 1 | 0 | 1 |
| fldpi | 1 | 0 | 1 |
| fprem | 1 | 0 | 1 |
| fsqrt | 1 | 0 | 1 |
| fucom | 1 | 0 | 1 |
| **合计** | **14,690** | **571** | **14,119** |

## 4. 剩余 manual 形态（x87）

全部是既有 manual 类别（非 `fp_or_vector`），共 571 条 / 198 函数：

| reason | mnemonic | form | 计数 |
|---|---|---|---:|
| esp_relative | fstp | fstp(m_esp32) | 399 |
| esp_relative | fstp | fstp(m_esp64) | 118 |
| esp_relative | fst | fst(m_esp32) | 12 |
| frame_slot_unknown | fnstsw | fnstsw(m_ebp16) | 7 |
| esp_relative | fnstcw | fnstcw(m_esp16) | 6 |
| esp_relative | fld | fld(m_esp64) | 5 |
| esp_relative | fldcw | fldcw(m_esp16) | 4 |
| frame_slot_unknown | fstp | fstp(m_ebp80) | 4 |
| frame_slot_unknown | fld | fld(m_ebp80) | 4 |
| esp_relative | fst | fst(m_esp64) | 3 |
| frame_slot_unknown | fldcw | fldcw(m_ebp16) | 3 |
| frame_indexed | fstp | fstp(m_ebp_idx32) | 2 |
| esp_relative | fld | fld(m_esp80) | 1 |
| frame_slot_unknown | fst | fst(m_ebp64) | 1 |
| frame_slot_unknown | fstp | fstp(m_ebp64) | 1 |
| frame_slot_unknown | fld | fld(m_ebp64) | 1 |

合计：`esp_relative` 548、`frame_slot_unknown` 21、`frame_indexed` 2。无 x87 `fp_or_vector` 残留。

## 5. 生成样例

- **栈参值位（64 位参数内部偏移）** — `functions_00.cpp`，`guest_fn_004081B0(std::uint32_t ecx, std::uint64_t arg0)`：

  ```cpp
  rt::x87_load_m64_bits(arg0);
  arg0 = (arg0 & 0x0000ffffffffffffull) | (static_cast<std::uint64_t>(rt::x87_store_control_bits() & 0x0000ffffu) << 0x00000030u);
  rt::x87_load_control_bits(static_cast<std::uint32_t>(((arg0 >> 0x00000030u) & 0x0000ffffu)));
  ```

  同一个函数里的 frame local / general memory 仍传地址：

  ```cpp
  rt::x87_load_control(rt::frame_base() + 0xfffffffcu);
  rt::x87_store_m64int_pop(rt::frame_base() + 0xfffffff8u);
  ```

- **寄存器/比较/状态混合** — `functions_00.cpp`，`guest_fn_00403500`：

  ```cpp
  rt::x87_load_m32_bits(arg8);
  rt::x87_load_st(0x00000000u);
  rt::x87_push_one();
  rt::x87_compare_unordered_pop_st(0x00000002u);
  eax = (eax & 0xffff0000u) | (rt::x87_status_word() & 0x0000ffffu);
  rt::x87_store_st_pop(0x00000001u);
  ```

- **整数算术/存储** — `functions_00.cpp`，`guest_fn_00403500`：

  ```cpp
  arg8 = ecx;
  rt::x87_divide_int_m32int_bits(arg8);
  arg8 = rt::x87_store_m32_pop_bits();
  ```

- **esp/frame-indexed 保持 manual** — `functions_00.cpp`，`guest_fn_004081B0`：

  ```cpp
  // MANUAL @0x004081D2 fstp: esp_relative
  ```

## 6. 守卫与变异

`body_emit_guard.cpp` 的 `guard_x87_helpers()` **实际断言**的 lowering 形状（复审后补齐）：

- 宽度：`fld` m32/m64/m80；`fild` m16int/m32int/m64int；`fst` m32/m64；`fstp` m32/m64/m80；
  `fist`/`fistp` m16int/m32int；`fistp` m64int；
- 非 pop store：`fst`/`fist`；pop store：`fstp`/`fistp`；
- ST 索引/pop：`fld st(2)`、`fstp st(1)`、`fxch st(1)`、`fadd st,st(1)`、`faddp st(1),st`、
  `fsubrp st(1),st`、`fsubr st,st(1)`、`fdivr st,st(1)`、`fcom st(1)`、`fcomp st(1)`、`fucom st(1)`、
  `fucomp st(2)`、`fcompp`、`fucompp`；
- 算术内存/整数算术：`fadd m32/m64`、`fsub m32`、`fsubr m32`、`fdiv m32`、`fdivr m32`、
  `fiadd m32int`、`fisub m32int`、`fisubr m32int`、`fidiv m32int`、`fidivr m32int`
  （反向名分别断言 `subtract_reversed` / `divide_reversed`；整数算术断言 `_int`）；
- compare/control/status、`fldcw`/`fnstcw` 地址、`fnstsw ax` 高位保留/内存、wait/常量/一元、
  栈参值位（32/64 位参数、内部偏移、写合并）、既有 manual 类别（esp/segment/frame）、
  不支持形态（fcomi/fldenv）、flag 扫描（`cmp; fcom; jz` 中 fcom 被跳过）、support 空 stub inline。

**未逐形态断言**：表外项（fbld/fbstp/ficom/ficomp/fldl2t 等，语料 0 条）；表内其它未列入上面的组合
（例如整数算术 m16int/m64int 有 stub，但守卫以 m32int 代表）；m80 栈参按设计拒绝。守卫不声称覆盖 x87 全集。

变异实测（每次改源 → 重建 guard → 运行 → 用对应 `mutation-backup-s2b-x87*` 目录还原并校验哈希）：

| 变异 | 结果 | 失败读数 |
|---|---|---|
| 初始：`fstp` 表的 `pop` 由 true 改 false | exit 1 | 5 failed（fstp m32/st(1)/stack64/stack32 形状） |
| 初始：`lower_x87` 宽度 token `m32`→`m64` | exit 1 | 6 failed（fld/fstp/fcomp/stack 等 m32 形状） |
| 初始：`fnstsw ax` 改成 `eax = rt::x87_status_word();` | exit 1 | 1 failed（高位保留形状） |
| 复审：`fsubr` 表 helper `subtract_reversed`→`subtract` | exit 1 | 2 failed（fsubr m32 / fsubr st,st(1) 形状） |
| 复审：算术内存 helper 去掉 `_int` | exit 1 | 5 failed（fiadd/fisub/fisubr/fidiv/fidivr m32int 形状） |
| 复审：`fld` load 宽度检查去掉 m80 | exit 1 | 3 failed（fld m80 变 manual） |

还原后源哈希与变异前一致：
`lower.cpp=401fbe9495b0f465508e4f8a0fcb03a58c0c5edc4c2a1ec09930101d8da01598`、
`render.cpp=e0714e7d62c45656d206a10f7009d012fe2b467b34e4ff125c36c64b29463614`、
`body_emit_guard.cpp=5e3b188a5ce9aa4021d90036aa08ab49d312cba349faa6ed79258e022a8da8b0`。
最终重建后 `age_engine_body_emit_guard` 输出 `all checks passed`。

## 7. 验收命令与结果

```bash
cmake --build apps/age-engine/out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
# 1/1 Passed

.tmp/age-codegen/regenerate.sh
# 第二跑到 .tmp/age-codegen/.verify/，逐件 shasum 比对后 rm -rf .verify
# 21 件 SHA-256 一致

for f in .tmp/age-codegen/generated/functions_*.cpp; do
  c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/generated "$f"
done
# 16/16 exit 0，stderr 0 字节
```

stdout（`generated` 与 `.verify` 相同）：

```
input_rows=5550
status_emitted_auto=1251
status_emitted_local_manual=3964
status_manual_function=335
manual_spots_local=56971
manual_rows=57306
output_parts=16
incompatible_calls=7728
```

复审收口修复（kSafe 补 5 项 + guard 补覆盖）后重建 `age_engine_body_emit_gen` 并重跑到 `.verify`：
与 `generated/` 21 件逐字节一致（生成物未变），`.verify` 已删除；具名 `age-engine-body-emit` 仍 1/1 Passed。

全 21 件中 C++/头文件禁词扫描（`cf/zf/sf/of/pf/af/eflags/fenv/fldcw/fnstcw/mxcsr/st0..st7/trampoline/asm/vN/r_e*/f_*`）0 命中；
`rt::x87_*` 实际调用的 103 个 helper 名在 `support.hpp` 全部有定义。

21 件哈希（`generated` 与 `.verify` 相同）：

| 文件 | sha256 |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `55a140e3c9517eff7dc1d7b2c25402f0b47bb44eaa058951858b1f01f5098154` |
| manifest.tsv | `a47586a9e5bd74b34a5b8f8c8703f8d5bb43a4569021f6ae0baa14103b31c28b` |
| manual.tsv | `e89b46160d48106f653752e27d03b9d574d80427fda62b791669a628d463c830` |
| incompatible.tsv | `d38b844b7a5274ee37e2828903951f83b644a6cd35c2fae1af515f216a6d5042` |
| functions_00.cpp | `93cd0bffbc976f6f1022be9033e2bdd799222546ffd021cbdb9984e5c6e95f5e` |
| functions_01.cpp | `5fabca938279127fe8fb98044b0049502918cc2024ada774082e9ffffc3d0821` |
| functions_02.cpp | `62f563a82756dcc4261b38792708e49b313d2248147e4d77f7796021bc85570a` |
| functions_03.cpp | `6a13c8bd05f827231df1eaa2be12f7b7b1c7ef8461f68c08ecca668e8931b99e` |
| functions_04.cpp | `7c32dcb5438b09ce907d9470f2e73b882175a5a849f52cd18000761cd82cd00f` |
| functions_05.cpp | `1a8a6f4aa844e9d534dfc764e94895cd8c9317079e7eb1c78e96530c3528d626` |
| functions_06.cpp | `9bf3c245724fdaff27309130fd32235bb9d61c5a8a61abc8a85f152f56364290` |
| functions_07.cpp | `0f9173c137344c6a172c3eb658b79b8aa679d81725c5334c0172d552e65bb436` |
| functions_08.cpp | `6a619d2d97a87929ec66d047dcd63b881b824787af11f8d346b401b786f0dd3d` |
| functions_09.cpp | `85b9d913e202d6d8cb563c58a57e5eaa74bc72c37168fdc93ed2d1769c8aec4a` |
| functions_10.cpp | `fb02c4a4dd8a2fdd8ae527e979957c0d819831f936b83d6f2e6701767b923ac9` |
| functions_11.cpp | `4d402118877183adf41d8857a7d2fe153e7465279e581127528feaa6166f3f97` |
| functions_12.cpp | `a0630b96f7284e04abf3fc9e850a54958b392db4390fb8ac883f0e941c058be8` |
| functions_13.cpp | `480f5dfbb79b55dee392cfc144dc9477f49374bacff5f99c510fc13d020c6c55` |
| functions_14.cpp | `81199eec3436db3fbb816fb78deec971594dce96bcdec5a84e1063ed16d3a6c8` |
| functions_15.cpp | `cad09af8484fe54acb6c2c5e272b297d5760bae23ba4ada8a8e1aa9f05e90236` |

注：`functions.hpp` / `incompatible.tsv` 与 S2a-2 同哈希（未改函数签名、未改调用门）。

## 8. 没做 / 待裁决

- **没做**：x87 运行时语义本体（空 stub，按合同后置）；`fcomi/fucomi/fcomip/fucomip`
  不写进表（如果将来出现在语料，仍为 `FpOrVector` manual；当前 5,550 输出基线 **0 条**，未触发 >20 处理）。
- **没做**：表外 x87 指令（`fbld`/`fbstp`/`ficom`/`ficomp`/`fldl2t`/`fldenv`/`fstenv`/`fnsave`/`frstor`/
  `ffree`/`ffreep`/`fisttp`/`fxtract`/`fsetpm`/`feni`/`fdisi` 等；含未支持常量 `fldl2t`）
  保持 manual；当前全量输出里没有这类 spot。`fbld/fbstp/ficom/ficomp/fldl2t` 已进 kSafe（0 条、不写 EFLAGS）。
- **保留的既有 manual**：x87 的 esp-relative 548、frame_slot_unknown 21、frame_indexed 2；
  按 §21.3 不猜、不新增 stack/segment/frame 识别逻辑。
- **没改**：decode/IR/validator/ABI 数据/CMake；因此未追加 ABI 守卫运行（仅构建并跑
  `age-engine-body-emit`）。未 commit。
- 计数口径为 **全量 5,550 输出**（含 collapsed 组）；与合同里按 expanded 粗计的 4,735/4,514 等数字不同，
  这里的前后/逐 mnemonic 都取同一 `manual.tsv` 口径。
