# age-engine body codegen — S1b 修复轮 2（§17 收口）报告

日期：2026-12-21（Asia/Shanghai）。范围：`.tmp/age-codegen/decisions.md` **§17**（最高优先级）；
基于上一轮 `s1b-fix-out-a` 做前后对比。**未 commit**；未改 ABI 骨架 / manual-overrides / 组数据 / CMake；
未改 `ir.h` / `decode.cpp` / `validator.*` / `body_abi.*`；保持 16 分片与 `functions.hpp`/`support.hpp`/
`manifest.tsv`/`manual.tsv`/`incompatible.tsv` 列形状。

## 0. 结论与 §17 勾选

- **§17.1 三处旧注释：done**（`emit.h:8`、`lower.cpp:9`、`body_emit_guard.cpp:3`，全部改为 §15 口径）。
- **§17.2 call 门收窄：done**。`unknown_reasons` 按 token 拆；只 allowlist `caller_conflict_ecx` /
  `caller_conflict_edx`；未知 token fail-closed；`ret_imm_conflict` 仍阻塞。实测 allowlist 直接放行
  2,408 个调用点；净 live typed call +2,346（含 sparse gate 的 62 个新拦截）。
- **§17.3 sparse stack-offset hole：done**。live typed call 要求声明栈槽恰好 `0,4,8,…,max`；有洞时
  call/jmp 本身 gate（`call_args_mismatch`，detail 以 `sparse stack offsets` 开头）+ incompatible；
  不丢中间 push。共 137 个 call 点带 sparse detail（其中 62 个原先 live，本轮新拦）。
- **§17.4 守卫补充：done**。新增 caller_conflict 放行、显式 ECX 参数、sparse-hole、P1.7 join（相等/不等）、
  P1.9 manual Pop、PF 位；现有守卫保持绿。
- **§17.5 验收：done**。两 target 构建；具名 `age-engine-body-emit` Test Passed；全量两跑到
  `s1b-fix2-out-a|b`；21 个产物哈希一致；16 个 part 逐个 `-fsyntax-only` exit 0、0 warning。
- **§17.6 ABI 数据另记：done**。见 `.tmp/age-codegen/abi-data-followups.md`；emitter 未加任何 heuristic。

## 1. 注释（§17.1）

- `apps/age-engine/src/codegen/emit/emit.h:8`：
  > no flags variable (cf/zf/sf/of/pf/af are NOT stored; a consumer scans backward through the same
  > function's linear fallthrough order, skipping flag-pure instructions and taking each needed bit
  > from its nearest writer; labels, branch targets and non-fallthrough boundaries block)
- `apps/age-engine/src/codegen/emit/lower.cpp:9`（文件头，`§11/§12` → `§11/§15`）：
  > flags are never stored: a consumer (jcc/setcc/sbb) scans backward through the same function's
  > linear fallthrough order, skipping instructions that do not write the needed flag bits, and takes
  > each bit from its nearest writer; a label/branch target between producer and consumer (including
  > the consumer itself), function entry, a gap, or a jmp/ret non-fallthrough boundary blocks and
  > turns the consumer into a manual spot
- `apps/age-engine/tests/body_emit_guard.cpp:3`：
  > §15 linear-fallthrough flag extraction (skip flag-pure instructions; label/branch-target and
  > non-fallthrough boundaries block; no flag variables)

全仓 grep `immediately preceding|adjacent-only|same basic block` 在这三个文件已无命中。

## 2. Call 门收窄与 sparse-hole（§17.2/§17.3）

### 2.1 实现

- `unknown_reasons` 按逗号拆 token 并 trim；allowlist 仅：
  `caller_conflict_ecx`、`caller_conflict_edx`。
  - 未知 token fail-closed；`ret_imm_conflict` 不在 allowlist。
  - `width_unconfirmed`、`type_unconfirmed`、`unsupported_reason`、`generated=false` 仍 fatal。
  - 失败 detail 只列 **blocking** token（allowlisted token 不再被当成 blocker 打印）。
- live typed call 判定仍要求：callee 签名可靠 + pending 栈参数数与 callee 声明栈槽一致；
  另外新增 **连续槽检查**：
  1. 取 callee 的 `stack_params`（非空时）否则 `stack_offsets`，排序去重得 `offsets`；
  2. `slots = offsets.empty() ? 0 : offsets.back()/4 + 1`；
  3. 必须 `offsets.size() == slots` 且每个 `offsets[k] == 4*k`；否则 gate
     `call_args_mismatch`，detail：
     `sparse stack offsets [0,8] (declared slots 3, pending 3)`（call 与 tail 同一路径）；
  4. 通过后才比较 `pending == slots`。
- gate 时 call/jmp 本身记 `call_skipped`（`eax=0` / tail `return 0`），被消费 push 全部记
  `call_args_unconsumed`，incompatible 行照写；不 live 发 0 占位、不丢 surplus、不丢中间 push。
- 该检查放在 pending 数比较之前：既 sparse 又 pending 不等时 detail 为 sparse。

### 2.2 前后总读数

| 指标 | 旧 `s1b-fix-out-a` | 新 `s1b-fix2-out-a` | 变化 |
|---|---:|---:|---:|
| live typed call（`= guest_fn_`） | 5,917 | 8,245 | +2,328 |
| live typed tail（`return guest_fn_`） | 1,008 | 1,026 | +18 |
| **live typed 合计** | **6,925** | **9,271** | **+2,346** |
| incompatible 行 | 10,074 | 7,728 | -2,346 |
| — `callee_abi_unsupported` | 7,217 | 3,277 | -3,940 |
| — `call_args_mismatch` | 2,688 | 4,282 | +1,594 |
| — `unknown_target` | 169 | 169 | 0 |
| incompatible call / tail_jmp | 9,362 / 712 | 7,034 / 694 | -2,328 / -18 |
| distinct callers | 2,689 | 2,398 | -291 |
| distinct target EA / symbol | 1,256 / 1,180 | 1,220 / 1,144 | -36 / -36 |
| status auto / local / manual | 1,030 / 4,185 / 335 | 1,107 / 4,108 / 335 | +77 / -77 / 0 |
| local spots | 78,506 | 72,214 | -6,292 |
| manual rows (含 whole 335) | 78,841 | 72,549 | -6,292 |
| lowered insns | 208,785 | 215,056 | +6,271 |

新 `call_args_mismatch` 4,282 = pending-count detail **4,145** + sparse detail **137**。

### 2.3 与复审预测 2,463 / 7,611 的对账

复审预测建立在“未应用 §17.3 sparse-hole gate”上。实测：

- 旧 incompatible 中 **仅** `caller_conflict_ecx`（无其它 blocker、无 width/type/unsupported）的
  `callee_abi_unsupported` 行：**3,940**。
- 其中 pending 数等于声明槽数：**2,466**（复审估计 2,463，差 3）；但其中 **58** 个声明槽有洞，
  按 §17.3 仍须 gate。因此 allowlist 实际放行 **2,408**。
- 另有 **62** 个在旧 runs 里是 live 的调用，本轮因 sparse-hole 新被 gate。
- 净结果：live +2,408−62 = **+2,346**；incompatible 10,074−2,408+62 = **7,728**。
  与复审 2,463 / 7,611 的差异拆开：复审按“pending 数相等”预测 2,463；实测 pending 数相等
  **2,466**（差 3）。其中 58 个是 sparse-hole，不能 live，所以 allowlist 实际放行 **2,408**
  （比 2,463 少 55 = 58 − 3）。另有 62 个原先 live 的 sparse 调用被新 gate。若不含 sparse gate，
  incompatible 会是 10,074−2,466 = **7,608**；应用 sparse gate 后为
  7,608 + 58（candidate 不再放行）+ 62（原先 live 新拦）= **7,728**（比 7,611 多 117）。
- 其余旧 blocker token（`extent_incomplete`、`regs_unconfirmed`、`esp_stack_unconfirmed`、
  `control_flow_unknown`、`decode_failed` 等）仍阻塞；`ret_imm_conflict` 仍阻塞。
- 旧 allow-only 3,940 中仍 gate 的 **1,532**：pending 不等 1,474 + sparse 58。
- 旧 allow-only 被放行的 **2,408** 的 top targets（按点数）：
  `_free` 276、`_CxxThrowException(x,x)` 225、`operator new(uint)` 173、
  `___getlocaleinfo` 112、`__errno` 111、`__EH_epilog3` 103、`_sprintf_s` 102、
  `sub_513300` 90、`sub_49F770` 76、`sub_408050` 75。

样例（旧 `callee_abi_unsupported` → 新 live）：

```
0x00401540 / 0x00401584 call sub_401000      caller_conflict_ecx -> live
0x004016C0 / 0x00401754 call operator new(uint) caller_conflict_ecx -> live
0x00401AF0 / 0x00401B2D call _strcpy_s      caller_conflict_ecx -> live
0x004029D0 / 0x004029DD tail_jmp sub_485F90 caller_conflict_ecx -> live
```

仍 fail-closed 的 allowlist-adjacent 样例：

- `unknown_reasons=caller_conflict_ecx,extent_incomplete`：`extent_incomplete` 继续 gate；
  detail 只写 `unknown_reasons=extent_incomplete`。
- `unknown_reasons=caller_conflict_ecx,ret_imm_conflict`：继续 gate，detail 写
  `unknown_reasons=ret_imm_conflict`。

### 2.4 sparse-hole 分布（§17.3）

带 `sparse stack offsets` detail 的 137 行：

- 62 行：旧 runs 里是 live，本轮新被 sparse gate；
- 58 行：旧 `callee_abi_unsupported` 且仅 `caller_conflict_ecx`，本轮即使 allowlist 也因 sparse 仍 gate；
- 17 行：旧 `call_args_mismatch`，本轮 detail 改为 sparse（旧 pending 不等仍然不会 live）。

top sparse targets：

| target_symbol | 行 | 主要 detail | 样例 |
|---|---:|---|---|
| sub_40CAD0 | 24 | `[4] (slots 2, pending 2)` | `0x0040E520 / 0x0040E535` |
| sub_45CB20 | 13 | `[4] (slots 2, pending 2)` | `0x004323C0 / 0x004323D5` |
| sub_40A160 | 6 | `[4,8] (slots 3, pending 3)` | `0x0040C780 / 0x0040C7B8` |
| sub_47A6C0 | 6 | `[4,8] (slots 3, pending 3)` | `0x0047AA20 / 0x0047AA49` |
| operator new(uint,void *) | 6 | `[4] (slots 2, pending 2)` | `0x004BDFD0 / 0x004BE080` |
| sub_438120 | 4 | `[0,8,12] (slots 4, pending 4)` | `0x0042D700 / 0x0042D79B` |

其他样例：`sub_4D2B70` `[0,4,8,16,20] (slots 6, pending 6)`；
`___crtGetStringTypeA` `[0,4,8,12,16,20,28] (slots 8, pending 8)`。

## 3. 新 status / spot 分布

| status | 组数 | local spots | decoded | lowered |
|---|---:|---:|---:|---:|
| emitted_auto | 1107 | 0 | 17671 | 17671 |
| emitted_local_manual | 4108 | 72214 | 260045 | 197385 |
| manual_function | 335 | 0 | 65587 | 0 |
| 合计 | 5550 | 72214 | 343303 | 215056 |

局部 reason 变化（其余未列 reason 与旧相同）：`call_args_unconsumed` 22,966→19,020；
`callee_abi_unsupported` 7,217→3,277；`call_args_mismatch` 2,688→4,282。
`manual.tsv` = 72,214 local + 335 whole = 72,549 行；MANUAL 标记覆盖率仍 0 漏（守卫/驱动内置检查）。

新 top target symbols（incompatible，所有 reason）：
`sub_41BF50` 982、`sub_4E73EB` 965、`operator delete(void *)` 563、
`___CxxFrameHandler3` 442、`sub_4034C0` 267、`sub_42B4B0` 204、`_memset` 178、
`_memcpy` 174、`operator delete[](void *)` 169、`-` 169、`operator new[](uint)` 131、
`_sprintf_s` 133。

## 4. 守卫补充（§17.4）

新增（均为合成 fixture，无 corpus 资产）：

- `guard_call_gate_conflicts`：仅 `caller_conflict_ecx` → live 且不传 ecx；`caller_conflict_ecx,
  caller_conflict_edx`（含空格 trim）→ live；`caller_conflict_ecx,extent_incomplete` → gate 且 detail
  只点名 blocking token；`caller_conflict_ecx,ret_imm_conflict` → gate；callee `ecx=true`、caller
  `ecx=true`、无 `mov ecx` → live `guest_fn_...(ecx)`。
- `guard_sparse_stack_offsets`：callee offsets `[0,8]`、pending 3 槽 → 不 live、`call_args_mismatch`
  spot、incompatible detail `sparse stack offsets [0,8]`、3 个 push 全 `call_args_unconsumed`。
- `guard_join_pending`：多前驱 `pending_out` 完全相等 → live 且 p0 函数顶 + push 赋值；
  pending 列表不等 → 不传播、call gate、各路径 push `push_cross_block`。
- `guard_manual_pop_keeps_pending`：`push 2; pop [esp]; call` → 手动 Pop 不改 pending，后续 call 仍
  live 并收到 p0。
- `guard_pf_bit`：`test eax,eax; jp/jnp` → 低字节偶校验式；`jp` 极性为正、`jnp` negated；无 sign
  bit 计算。
- 所有 guard 用例继续由 `emit_bytes` 自动检查每个 spot EA 的 `// MANUAL @<ea>` 标记。

本轮 5 个变异实测（全部红、已还原；还原后 guard 绿）：

| 变异 | 结果 | 失败读数 |
|---|---|---|
| `is_allowed_unknown_reason` 恒 false | exit 1 | 10 guard checks failed（caller_conflict live/edx + detail） |
| sparse 检查 `if (false && !contiguous)` | exit 1 | 4 failed（sparse fixture） |
| join 传播改为仅 1 个 reachable pred | exit 1 | 6 failed（join pending equal） |
| manual Pop 恢复 `pending_.pop_back()` | exit 1 | 3 failed（manual pop fixture） |
| `Cond::P` 改为 `negate(pf)` | exit 1 | 1 failed（pf jp polarity） |

注：PF 变异第一次未红（守卫只查公式、不查极性），已补
`jp.definition.find("if (!") == npos` 后重测红。源文件还原校验：
`lower.cpp c4977459...`、`tables.cpp 1266a2bd...`、`emit.h 3e4dd8a9...`、
`body_emit_guard.cpp 67aced57...`。

## 5. 验收

- 构建：`cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4`。
- CTest：`ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure` → 1/1 Passed。
- 全量两次（a/b 同命令）：
  ```bash
  out/bin/age_engine_body_emit_gen corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
    .tmp/age-abi-all/groups.tsv .tmp/age-codegen/s1b-fix2-out-a \
    .tmp/age-abi-all/manual-overrides.tsv .tmp/age-abi-all/group-ranges.tsv
  ```
  a/b stdout 相同：`input_rows=5550`、`status_emitted_auto=1107`、
  `status_emitted_local_manual=4108`、`status_manual_function=335`、
  `manual_spots_local=72214`、`manual_rows=72549`、`output_parts=16`、
  `incompatible_calls=7728`。
- 21 个产物（16 part + `functions.hpp`/`support.hpp`/`manifest.tsv`/`manual.tsv`/
  `incompatible.tsv`）两跑 sha256 全部相同。
- 16 个 part 逐个 `c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/s1b-fix2-out-a`：
  16/16 exit 0，stderr 空。

哈希（a/b 相同）：

| 文件 | sha256 |
|---|---|
| functions.hpp | `12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b` |
| support.hpp | `62ebe95709e3af2da758565f6e9d26ffdf5ded8fab00cc0ce8989558aed14881` |
| manifest.tsv | `eaaeca2ce33f1fd1fee683d791d737be4c16ec0c3b91b0e5eae44dfb4a000978` |
| manual.tsv | `4f0c670d7eaa22aa1261386f617e8ab1db24a11f3377fb557581cf8fd0d727f8` |
| incompatible.tsv | `d38b844b7a5274ee37e2828903951f83b644a6cd35c2fae1af515f216a6d5042` |
| functions_00.cpp | `32ca26286e58c1812e98ff5c1ce198c1a9f2414948ae97e54e631c208ea521a4` |
| functions_01.cpp | `55b21cfc9f15763522551408cc0489c13ee5c29953a0c4ddfad55fa505edcb68` |
| functions_02.cpp | `35e0e173b09e9551bdecdbc080fed7e5ccfe617b7a2085488f3f42b2e711ceaa` |
| functions_03.cpp | `fc27b47a4c448b2c08470ccca07ab39fe7588a0c276285305bc6e8e147091d38` |
| functions_04.cpp | `11108644f32e2f77ad41658764f69e7ca33c2e5a378f15d64974a574524e27d2` |
| functions_05.cpp | `fd778ff9fb439c57a775db2ae0215c3d8c7a71f88d44ebf053bc9210b118fa42` |
| functions_06.cpp | `990edef9aa68b113a9ca4036ad49fb66e6b3c6250b19a1e2e2d7c24b83a78216` |
| functions_07.cpp | `0d62032657d4093cb998bad55e6a749990495752f8ff0e618e9bce632331cf0e` |
| functions_08.cpp | `10028dca11e73c9acb781a5ea022cb77acfe75637e0e6efafde9666263110d76` |
| functions_09.cpp | `7a4bbdfc050746828f598474757109dd2061650ac5316b6de6ed43801ee1e30d` |
| functions_10.cpp | `9419b8dca25c506128aea95f199e193ba13f8046a5c118f1776619b90344c329` |
| functions_11.cpp | `ed6b1b442c70ba7afe0cdf664cd4f3ddfff6899f8894e5a16e37ebd2decbc89f` |
| functions_12.cpp | `316215204fa84e6da9145be539c9d7811570eba6d744af239f1e8e51803a8d4b` |
| functions_13.cpp | `12e84141512b0764ec26806cab21ad242eaa87639cf2f5cc2019d53c255ea31a` |
| functions_14.cpp | `4596c96df02aeb410212049fcd3fc2d1c2b7d8c11a70aeda7bb2227e2e861dc5` |
| functions_15.cpp | `04c2068370ab8f1b9dc11c258a9ff0b51fceccf4ce14409e9ffab63d0da928f6` |

## 6. ABI 数据跟进（§17.6）

已另写 `.tmp/age-codegen/abi-data-followups.md`，从本轮 `call_args_mismatch` 4,282 行聚合：

- `sub_4E73EB` 965（964 条 `0 != 1`，1 条 `2 != 1`；与 manual_043 多报 1 槽线索一致）；
- `___CxxFrameHandler3` 442（全部 tail_jmp `0 != 4`）；
- `sub_4034C0` 267 + `sub_4034D0` 48（全部 `1 != 0`，合计 315）；
- `operator delete(void *)` 563、`operator delete[](void *)` 169、`operator new[](uint)` 131、
  `_sprintf_s` 133（2–12 槽 vs 固定 4）、`operator new(uint)` 2、`operator new(uint,void *)` 6（sparse）；
- sparse 类 137 行（top：sub_40CAD0 24、sub_45CB20 13、sub_40A160 6、sub_47A6C0 6 等）；
- 其他高频目标（sub_408050 83、sub_4BC360 81、sub_4BC380 77、j_D3DXMatrixMultiply 50 等）也列出。
- **不在 emitter 加 heuristic**；这些都保持 gate/manual，等 ABI 数据/尾跳继承单处理。

## 7. 没做 / 待裁决

- 不改 ABI 骨架 / manual-overrides / 组数据；不在 emitter 对 `call_args_mismatch` 或 caller_conflict
  做猜测性推断。
- `unknown_reasons` 的 token 集合由 `body_abi` 产生；本轮只按逗号拆分并 allowlist 两个 token。
  将来新增 token 默认 fail-closed（需显式更新 allowlist）。
- incompatible 剩余 7,728 行（涉及 2,398 个 caller / 1,144 个 target symbol），其中
  `callee_abi_unsupported` 3,277 行仍需 ABI 数据/签名确认；不在本轮修。
- 未 commit；未动 CMake；未跑全量 CTest（本轮只跑具名 `age-engine-body-emit`）。
