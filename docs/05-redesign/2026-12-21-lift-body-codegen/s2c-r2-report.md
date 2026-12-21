# S2c-r2 实现报告：目标优先的间接调用签名

日期：2026-12-21（Asia/Shanghai）。范围：`decisions.md` §24–§30、`s2c-r2-design.md` rev2
（1,404 行）、两份设计复审。**未 commit**；未改 ABI 数据 / 解码器 / validator / CMake；未改
`.tmp/age-abi-all/` 既有三份组 ABI 输入（只新增 `build_import_contracts.py` 与
`import-contracts.tsv`）；未回退 S1a/S1b/S2a/S2b/S2c 修复轮改动。

## 0. 结论

S2c-r2 已按 rev2 实现并通过验收：

- 新增 import 契约生成/校验脚本与冻结 TSV；PE import 310 槽全部覆盖，读数与 §29.1/§30 预期一致
  （290 FP 形注释 / 20 `no_prototype` / ok 288 / varargs 1 / wide 1；B 171 槽 / 1,789 点全部有注释，
  ok 169 槽 / 1,720 点）。
- emitter 新增有限格目标解析（无 64/256 业务上限）、目标 ABI 优先、最近写者寄存器可用性、import
  契约、override 优先、后备保留、note 前缀、发射期 snapshot 降级、同槽冲突只对后备。
- driver 新增第 8 个位置参数 `[import-contracts.tsv|-]`；无契约时 `target_index=nullptr`，22 件与
  `s2c-fix2-final-hashes.txt` **逐字节一致**，且不打印新 stdout 计数。
- 守卫 `age-engine-body-emit` 1/1 Passed；M1–M14（M2/M5/M6 拆分，共 17 次变异）逐条实测红并恢复，
  源码 sha256 全部回到变异前；16 part `-fsyntax-only` 16/16；禁用词 token 扫描 0 命中。
- **实际读数与设计期预估有差异**（见 §7）：7 个 B 点在不可达 function chunk 里按 §2.3/§29.4 落
  `Unresolved` 后备；另有 2 个 F 点被本实现（跨块/前驱合并）解析为 Import。差异逐点解释，数字未手改。
- **复审后修复轮**（2026-12-21，独立复审之后）：P1-1 目标绝对写失效改为真区间重叠（含槽内偏移
  +1..+3 与 IAT，并补合成守卫）；driver TSV 严格性（单列 `slot_ea` 行不再当表头跳过、非 ok 行
  `prototype` 非空）；`regenerate.sh` 对 `outdir` 做路径归一化后再拒绝 `contracts=-` + `generated`；
  报告计数/措辞修正（总 Import、F auto/manual 方向、变异 17 次）。原读数保持不变。

## 1. 交付物

新增 / 修改（产品代码只有 emitter 与测试）：

| 文件 | 内容 |
|---|---|
| `.tmp/age-abi-all/build_import_contracts.py` | PE import directory（optional header DataDirectory[1]，无硬编码 RVA；OFT==0 / ordinal / 重复 DLL 拒绝）+ `.lst` 原型解析 + TSV；`--selftest/--check/--stats/--out/--pe/--lst/--sites` |
| `.tmp/age-abi-all/import-contracts.tsv` | 冻结 10 列契约 TSV，310 行（+4 头 +1 列名行 = 315 行），按 slot_ea 严格升序唯一，LF，确定性 |
| `apps/age-engine/src/codegen/emit/emit.h` | `ImportContractState` / `TargetResolution` / `TargetAbiSource` / `EmitImportContract` / `EmitAbsSlot` / `EmitCodeRange` / `EmitTargetIndex`；`EmitInput.target_index`；`EmitOptions.target_worklist_update_limit`；`EmitResult.target_worklist_failed`；`IndirectCallRecord` 审计字段；2 个新 `Reason` |
| `apps/age-engine/src/codegen/emit/emit.cpp` | 新 reason 名称 |
| `apps/age-engine/src/codegen/emit/lower.cpp` | 有限格工作列表、目标/slot/常量解析、目标 ABI 门、最近写者谓词、extra_ignored、note 前缀、snapshot 降级、冲突只对后备 |
| `apps/age-engine/tests/body_emit_driver_support.h` | 严格契约 TSV 解析/校验（10 列、排序唯一、版本/双 sha、`ok` 跨字段、非 ok 占位、PE 身份、缺行 `NotProvided`）；冲突分组跳过 resolved/Multi |
| `apps/age-engine/tests/body_emit_gen.cpp` | `argc` 上界 7→8（`argv[7]`）；构造 `EmitTargetIndex`（imports 全 310、abs_slots 非可执行 raw 段、code_ranges 可执行段）；仅在 target index 启用时输出 §6.4 新计数；`EmitInput.target_index` |
| `apps/age-engine/tests/body_emit_guard.cpp` | §8 rev2 的 emitter + driver-support 合成用例（含 >64 块/长循环、不可达、间接 call kill、写失效、manual/structural 写、eax/hidden 写、`index==nullptr`、note 转义、snapshot 级联、TSV 排序/跨字段/ordinal、`()`/`(void)` 行） |
| `.tmp/age-codegen/regenerate.sh` | `[indirect-overrides|-] [import-contracts|-] [outdir]`；默认契约 TSV 与 `generated/`；拒绝 `contracts=-` 且 `outdir=generated` |
| `.tmp/age-codegen/OUTPUT.md` | 更新用法/契约格式/S2c 对照说明 |

`lower.h` 无需改动（实现仍由 `lower_function` 入口转发）；`render.cpp` / `tables.cpp` / CMake / ABI /
解码器 / validator 未改。

## 2. import 契约（脚本 + TSV）读数

命中读数（脚本实跑，`s2c-r2-contract-script.out`）：

```text
selftest ok: 49 checks
check ok: ... (315 lines, byte-identical)
pe_imports_total=310
pe_imports_name=307
pe_imports_ordinal=3
prototype_fp_comments=290
no_prototype=20
status_ok=288
status_varargs=1
status_non_stdcall=0
status_parse_error=0
status_wide_or_aggregate=1
status_too_many_args=0
status_label_mismatch=0
empty_parens_slots=27
void_parens_slots=0
noreturn_slots=3
ignored_non_import_fp_eas=13
ignored_non_import_fp_regex_eas=16
b_slots=171
b_points=1789
b_slots_with_prototype=171
b_points_with_prototype=1789
b_ok_slots=169
b_ok_points=1720
```

- PE sha256：`1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`
- `.lst` sha256（TSV 头）：`7a7ba237ac22a9eb8469cace945530cdbe6a8230038a284e83118505e4b48a50`
- `import-contracts.tsv` sha256：`2b09ad857731be6b1593e76e7ed46a5723c0d004936552d9ae07c1242841a3bb`
- `build_import_contracts.py` sha256：`303114ad52d89b8645ef44f36c159d7912fa2ee131dfa3c196dd1f52c4a86179`

口径要点：只认 5 个已知调用约定；其它 `__*` 属性忽略；`()` / `(void)` = 0；畸形空段
`(int,)` / `(int,,)` / `void` 混用 = `parse_error`；多 token 类型按 token 归一化并拒已知宽/聚合
token；`LPSECURITY_ATTRIBUTES`/`PLARGE_INTEGER` 不被子串误伤；返回类型不建模；未知 typedef 假设
4 字节（已知局限）。`status` 优先级按 §3.4 总序；`__noreturn` 3 槽（含 `ExitProcess`）按
`__stdcall` 接受；`wsprintfA` 记 `varargs`；`SetFilePointerEx` 记 `wide_or_aggregate`。

driver 侧：`parse_import_contracts_text` 严格校验 10 列、slot 严格升序唯一、`# age-import-contracts
v1` / `# pe_sha256` / `# lst_sha256`、`status=ok` 跨字段不变量、非 ok 占位、slot/dll/import_key
与 PE import 表一致；缺行建 `NotProvided`；结构/排序/版本/双 sha/跨字段/身份违规 → exit 2。
`label_mismatch` 是契约状态，不是 exit 2（§30.1）；`status=ok` 的声明名一致性由脚本保证。

## 3. 输出前后计数（实跑）

命令：`bash .tmp/age-codegen/regenerate.sh`（target index 启用）；对照：
`bash .tmp/age-codegen/regenerate.sh - - <独立 outdir>`（S2c 兼容）。stdout 见
`s2c-r2-run.stdout` / `s2c-fix2-run.stdout`。

### 3.1 status

| status | before | after |
|---|---:|---:|
| `auto_inferred` | 2,377 | 3,650 |
| `auto_override` | 0 | 0（无 override 文件） |
| `manual_ambiguous` | 1,941 | 365 |
| `manual_unsupported` | 7 | 310 |
| 合计 | 4,325 | 4,325 |

### 3.2 间接 manual reason 分布

| reason | before | after |
|---|---:|---:|
| `indirect_signature_ambiguous` | 1,605 | 271 |
| `indirect_target_ambiguous` | 336 | 94 |
| `indirect_target_unsupported` | 7 | 7 |
| `indirect_target_abi_unavailable` | 0 | 70 |
| `indirect_target_args_mismatch` | 0 | 233 |
| 合计 manual | 1,948 | 675 |

`argument mismatch` 233 = B 232（161 栈数/必需寄存器类 + 71 pending lost）+ F 修复点 1；
`abi_unavailable` 70 = B 69（67 `wsprintfA` varargs + 2 `SetFilePointerEx` wide）+ A 1。

### 3.3 来源 × status（仅 target index 启用）

| 来源 (`note src=`) | auto | manual |
|---|---:|---:|
| `target` | 1,483 | 303 |
| `infer` | 2,167 | 372 |
| `override` | 0 | 0 |
| 合计 | 3,650 | 675 |

### 3.4 目标类别 × ABI 来源

| target 类别 | 点 | ABI 来源 |
|---|---:|---|
| `import` | 1,784 | `import_contract` 1,715（auto 1,482 + args mismatch 233）；`unavailable` 69 |
| `func` | 2 | `group_abi` 1（A `__fpmath`）；`unavailable` 1（A `___DestructExceptionObject`） |
| `code` | 0 | — |
| `multi` | 0 | — |
| `unresolved` | 2,285 | `infer`（R-A+ 后备） |
| `not_attempted` | 254 | `infer`（R-A+ 后备） |
| 合计 | 4,325 | |

`call(m_abs32)`：func 2 / import 1,362 / unresolved 12；`call(r32)`：import 422 / unresolved
2,273；`call(m_mem32)`：not_attempted 233；`call(m_ebp32)`：not_attempted 21。
worklist 失败 **0 函数 / 0 点**；不可达块中 B 点 7 个（落 Unresolved 后备，见 §7）。

## 4. import（B 类）

B 类总 1,789 点 / 171 槽（171 槽全部有 FP 形原型注释；ok 169 槽 / 1,720 点）。

| B | before | after |
|---|---:|---:|
| auto | 212 | 1,485 |
| manual | 1,577 | 304 |

after 的 B：目标已知 `import` 1,782 点（auto 1,481 + manual_unsupported 301）；不可达 chunk
7 点走后备（auto 4 / manual_ambiguous 3）。

B 失败明细（目标已知 301 manual）：

- 契约不可用 69：`wsprintfA`（varargs）67 点、`SetFilePointerEx`（wide_or_aggregate）2 点；
- args mismatch 232：栈数不符/必需寄存器类 161 点 + `pending lost after join` 71 点；
- `ExitProcess` 1 点（`0x004EE0E4`）转为 ok、`stack_slots=1`、无 ecx，auto（签名由旧有 ecx 纠正）。

`abs_slots` 实际构造 145,482 个 dword（非可执行 raw-backed + 4 字节对齐 + `min(vsize, raw_size)`，
排除 310 个 IAT 槽）；`code_ranges` 2 段（可执行 `.text` 与 `poly`）。

## 5. 后备、A/C/D、未解决构成

- E 类 2,427 点：全部 R-A+ 后备（auto 2,134 / manual_ambiguous 293），与设计一致。
- F 类 107 点：after auto 30 / manual 77。其中本实现把 2 个 F `call(r32)` 点解析为 Import
  （`0x00405265` args mismatch、`0x00405278` auto；跨块/前驱传播 `mov ebx, symbol` +
  `lea ebx,[ebx+0]`）；其余 F 点仍后备（auto 29 / manual 76：69 ambiguous + 7 unsupported）。
- A 类 2 点：`0x004EE174` → `func 0x004E7F38`（`group_abi`，stack 1，auto）；
  `0x004F139A` → `func 0x004EFE59`（`unavailable`，`indirect_target_abi_unavailable`）。
- C / D：0 / 0。
- Unresolved 2,285 = `call(r32)` 2,273 + `call(m_abs32)` 12；NotAttempted 254 = `m_mem32` 233
  + `m_ebp32` 21。不可达块不落 NotAttempted。
- 7 个 B 不可达点（全部后续回落到 R-A+）：

| call_ea | func_ea | slot | after status |
|---|---|---:|---|
| `0x00401C91` | `0x00401FA0` | `0x51D140` | manual_ambiguous |
| `0x0047A6A6` | `0x0047A820` | `0x0051D148` | auto_inferred |
| `0x0047A6B6` | `0x0047B130` | `0x0051D148` | auto_inferred |
| `0x0047B49B` | `0x0047B4B0` | `0x51D140` | manual_ambiguous |
| `0x00480273` | `0x00480CF0` | `0x51D140` | auto_inferred |
| `0x00511D1F` | `0x004CF500` | `0x51D158` | manual_ambiguous |
| `0x00401CA3` | `0x004D0D00` | `0x0051D148` | auto_inferred |

这些是 SEH cleanup / collapsed function chunk，入口块（group entry）静态不可达；按 §2.3/§29.4
“不可达块可解析形态 → Unresolved（后备）”，因此不是 Import。

## 6. 同槽冲突、manual/incompatible 变化

- `indirect_slot_conflicts`：77 → 1（仅 `0x0055E1B4` 的 4 个 F 后备点；IAT 76 槽均由目标 ABI 接管）。
- `incompatible_calls`：9,676 → 8,403（间接 manual 1,948 → 675）。
- `manual_rows`：50,165 → 46,844（本地 spots 49,830 → 46,509）。
- emitting status：auto 1,435 → 1,548；local_manual 3,780 → 3,667；manual_function 335 不变。
- 目标自动化的点不再产生原先的 `call_skipped` / `call_args_unconsumed` / 因旧 block-head / save-like
  阻塞的 pending spot；目标 manual 点仍按 manual 清栈并记 spot，所以 manual 行数下降与间接 manual
  下降同向但不等量。

## 7. 与设计期预估 / 普查的差异（逐点解释）

1. **B 7 点落 Unresolved**：即 §5 表中的 7 个不可达 chunk。设计 §4.6 预估 B Import 1,789 / B auto
   1,488 / B manual 301；本实现按 §2.3/§29.4 处理不可达块，实际总 Import 1,784、B auto 1,485、
   B manual 304。若这 7 点被当作可达目标，B 回到 1,789、B auto/manual 回到 1,488/301；总 Import
   是 1,791（1,789 B + 2 F）。实际总 Import 1,784 = 1,789 − 7 + 2（−5）。这是规则冲突下的
   实际读数，不是漏解析；实现未另立口径。
2. **F 2 点升级为 Import**：`0x00405265` / `0x00405278`（func `0x00405210`）在普查中被归 F
   （target register inherited-block），本实现通过前驱合并解析出 `mov ebx, InterlockedIncrement` 的
   AbsSlot；目标规则允许该解析。因此 Import 实际 +2，F auto +1 / manual −1，且 F 107 点的
   auto/manual 从预估 29/78 变为实际 30/77。
3. 合计：auto 3,650（预估 3,652）、manual 675（预估 673）、args mismatch 233（预估 232）、
   old reasons 271/94（预估 268/96）；`abi_unavailable` 70、form failure 7、冲突 1、worklist 0
   与预估一致。
4. 普查对账：A 2 点均 `target=func`；C/D 0；B 1,782/1,789 为 `target=import`（其余 7 点见上）；
   2 个 F 点额外为 `target=import`。差异均逐点列出，非“目标解析错”。

## 8. 样例（最终 `generated/indirect_calls.tsv`）

```text
B auto (extra ignored):
0x0040144D  call(m_abs32)  auto_inferred  -
src=target; target=import KERNEL32.dll!CreateFileA; abi=import_contract;
extra_ignored=eax,edi | target_abs=0x0051D11C

ExitProcess (no ecx, stack 1):
0x004EE0E4  call(m_abs32)  auto_inferred  -
src=target; target=import KERNEL32.dll!ExitProcess; abi=import_contract;
extra_ignored=ecx | target_abs=0x0051D224

B varargs manual:
0x004016AF  call(m_abs32)  manual_unsupported  indirect_target_abi_unavailable
src=target; target=import USER32.dll!wsprintfA; abi=unavailable |
target_abs=0x0051D378; contract=varargs

B wide manual:
0x0047A979  call(m_abs32)  manual_unsupported  indirect_target_abi_unavailable
src=target; target=import KERNEL32.dll!SetFilePointerEx; abi=unavailable |
target_abs=0x0051D1D0; contract=wide_or_aggregate

B args mismatch (pending lost):
0x004025C3  call(m_abs32)  manual_unsupported  indirect_target_args_mismatch
src=target; target=import KERNEL32.dll!SetEvent; abi=import_contract |
target_abs=0x0051D14C; target stack slots=1 pending=0; pending lost after join

A auto / unavailable:
0x004EE174  call(m_abs32)  auto_inferred  -
src=target; target=func 0x004E7F38; abi=group_abi | target_abs=0x0052FDA0
0x004F139A  call(m_abs32)  manual_unsupported  indirect_target_abi_unavailable
src=target; target=func 0x004EFE59; abi=unavailable | target_abs=0x00530390;
target ABI unavailable: unreliable
unknown_reasons=control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed
width_unconfirmed

后备 unresolved (remaining conflict slot):
0x00408620  call(m_abs32)  manual_ambiguous  indirect_signature_ambiguous
src=infer; target=unresolved; abi=infer | target_abs=0x0055E1B4;
signature conflict at target slot 0x0055E1B4

后备 not_attempted:
0x004300CF  call(m_ebp32)  auto_inferred  -
src=infer; target=not_attempted; abi=infer

form/read-plan failure:
0x004E789A  call(m_ebp32)  manual_unsupported  indirect_target_unsupported
src=infer; target=not_attempted; abi=infer | target memory read plan failed:
frame_slot_unknown (...)
```

`multi` 点 0、override 点 0（无 override 文件）；合成守卫已覆盖二者。

## 9. 守卫与变异

具名 CTest `age-engine-body-emit` 1/1 Passed（`s2c-r2-ctest.out`）。守卫覆盖 §8 rev2 的 1–28 类
（emitter 与 driver-support），标签前缀 `s2c r2 ...`。

变异实测（每次改源 → 重建 guard/驱动 → 运行 → 恢复 → 核对 sha；M12/M14 用脚本/对照命令，
不是 CTest）。完整输出在 `s2c-r2-mut-M*.out`。

| # | 机制 | 首个失败标签 |
|---|---|---|
| M1 | 目标寄存器当可用形参 | `s2c r2 target register not a formal` |
| M2a | 去掉 direct call kill | `s2c r2 direct call kills ecx` |
| M2b | 去掉 indirect call kill | `s2c r2 indirect call kill: ecx killed` |
| M3 | 合并取第一个而非 Multi | `s2c r2 predecessor different: MultipleCandidates manual` |
| M4 | 目标 ABI 已知仍把 extra 当冲突 | `s2c r2 extra ignored: auto status (emitted_local_manual)` |
| M5a | varargs/no_prototype 当可用 | `s2c r2 import contract state contract=varargs` |
| M5b | 忽略 ordinal 身份 | `s2c r2 tsv: ordinal identity mismatch rejected` |
| M6a | driver 冲突分组不跳过 resolved/Multi | `s2c r2 conflict grouping: Import records skipped` |
| M6b | emitter 对 resolved 仍查冲突 | `s2c r2 conflict scope: resolved import skips conflict` |
| M7 | 目标优先仍执行旧 blocker | `s2c r2 predecessor same: auto status (emitted_local_manual)`（另含 known ABI block-head/save-like 等） |
| M8 | worklist 改回 64 硬上限 | `s2c r2 worklist >64 blocks: converges without failure` |
| M9 | 去掉绝对槽写失效 | `s2c r2 abs write before call: Unresolved` |
| M10 | 去掉 manual 写排除 | `s2c r2 manual write: not usable evidence` |
| M11 | 自移动当写者 kill | `s2c r2 self-mov no-op: does not kill target` |
| M12 | `__noreturn` 当约定（脚本） | `selftest parse failed for proto: void (__stdcall __noreturn *ExitProcess)...` |
| M13 | snapshot 降级不回写 plan | `s2c r2 snapshot degradation: record downgraded consistently` |
| M14 | target index 禁用仍打印新计数（驱动） | S2c stdout 出现 10 行 `indirect_target_*` |

所有变异在恢复后重新构建并对 `s2c-r2-src-hashes-before.txt` 逐文件 sha256 校验通过（无残留）。

## 10. 重生成 / 哈希 / 语法 / 对照

- 22 件最终哈希（`s2c-r2-final-hashes.txt`）：

```text
12b790950dbecf4aa562349ce5ae556e06888bff84ac3bd46785046705223c9b  functions.hpp
ebb3676ac559c956fc3f287893312b6a39c14cd0b4c4fc8bbf65ec19acb71928  functions_00.cpp
28cafb868ce09895350db4809a0bcbed7695a757593c32c76d1a3daf48e2954e  functions_01.cpp
01aa5647c01b4df415bf418f0fed45150d72bac5635d4bd78878d609483bab2f  functions_02.cpp
234a964671f36a9b9e29a88aa6ed38bc46db9232791c3824fdbe68bda2281191  functions_03.cpp
d3ae52c4ce94fbbd2e0c133339f7e05d8461c1de43a746fced8eddc7309f32f8  functions_04.cpp
060b497887020ecbe4ddad6ea589e7cce18acc72eb3d8eba46b4809f45297df5  functions_05.cpp
b1926c7ecf816bbabf1bf0752ad9c6e788c909bc6ad51fa52992ac4ec7dc7939  functions_06.cpp
875d3385e72040d2b1889d41a1d4c7c2e8a58db24a53727ac415e743227803de  functions_07.cpp
0cd7316449bee8d3a534f4bc526d3ebd173e4fdc165f5f81762aeb32db3329d9  functions_08.cpp
8cb73e753b5b3f502d70170f181a34a96f360ba865e2973824f5ca564633f535  functions_09.cpp
1b4c6c3f2aa1c95b89e3caccd8c3a61e1409de710e4eeaf20ced138996c63d62  functions_10.cpp
6b8a59678c91ad869bd5d4bdc8e6fa3a6718814b58b174bfee636b02fe7ea56a  functions_11.cpp
15c56a3ca6727f891c3e3ea7d0a39098e99c50eac2cd121e8448609a19496bb8  functions_12.cpp
1e3bd187fa3db91484f606bf41d56e5ebec5abd3217a11cfcc7f1a02ceb05129  functions_13.cpp
8a258979c23e5c1730154e07ffcab6b23872c1e4571aa5de55e51167a4e0b183  functions_14.cpp
d7ec747af1738174d158ed57298a2b8962a6806c7cc082b0231a18bca164bbf2  functions_15.cpp
8e62e2679b6db9fae1a7a6469765df7d117cea70642b56a2134406a00d045b52  incompatible.tsv
8d0a9b8cb8c64cc3afca564b82b26e5262e4d514d7f55bdbc6c2ed94c55fee27  indirect_calls.tsv
f94d557892c32022bc5ca2e896a1f3bf86b1e349757502b473ba6aa7cc4d98a1  manifest.tsv
20fa1c1107e6bb43d84a9a85c32df1f08e390b1726350d7df1353f920fc60a0e  manual.tsv
918e701d773c9e27daa4535c15e66e81c98d11ea61518dbf1f54fe7cd65f18e1  support.hpp
```

- 二跑到 `.tmp/age-codegen/.verify/`：22 件逐件一致，已删除。
- S2c 对照 `bash .tmp/age-codegen/regenerate.sh - - .tmp/age-codegen/.s2c-compat`：22 件与
  `s2c-fix2-final-hashes.txt` 逐字节一致；stdout 中 §6.4 新计数 **0 行**；临时目录已删除。
- `bash .tmp/age-codegen/regenerate.sh - -`（拒绝组合）exit 2，提示必须传独立 outdir。
- 16 part：`c++ -std=c++20 -fsyntax-only -I .tmp/age-codegen/generated` 16/16 通过。
- 禁止词 token 扫描（22 件中的 C++/hpp）：0 命中。
- `import-contracts.tsv` 不变（输入不进 22 件）。

## 11. 局限 / 未做（承接设计 §11）

- 不做 points-to / 对象 / vtable / 类型 / SSA / 跨函数 / 表索引 / 运行时目标校验；E 仍靠 R-A+
  后备（2,427 点，仍是多数）；间接 jmp 443 条仍 manual。
- 返回类型不建模；未知 typedef 按 4 字节（语料目标唯一命中按值宽类型为 `SetFilePointerEx` 的
  `LARGE_INTEGER`，2 点；未知按值聚合 typedef 的 fail-open 是已知局限）。
- `abs_slots` 只用镜像初值；本函数显式绝对写（含调用之后、8/16 位部分宽度重叠）失效；其他函数 /
  指针写 / loader / ASLR 不跟踪；IAT 身份只来自 PE import 表，IAT 的 PE 初值不当作 thunk/可调用 EA。
- `.lst` 原型未按微软文档逐条核验；`build_import_contracts.py` 只做语法/约定/属性/变参/宽度/
  身份一致性检查。
- import 级 override 后置（本轮只有按调用点 `indirect-overrides.tsv`）；同槽冲突只对后备保留；
  `multi` 不保留候选集、不折叠同身份。
- 组内 A 类语料样本只有 2 点，目标 ABI 一致性主要由合成守卫覆盖；B 目标寄存器形参/最近写者同理。
- 7 个不可达 B 点按不可达规则走后备，未做“按 chunk 入口展开”的额外解析；F 2 点升级为 Import
  属跨块传播的正常结果，与普查分类不同但符合目标规则。
- 本轮未新增 CMake target、未改 ABI/解码器/validator、未 commit。

## 12. 复现命令

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

python3 .tmp/age-abi-all/build_import_contracts.py --selftest
python3 .tmp/age-abi-all/build_import_contracts.py --check
python3 .tmp/age-abi-all/build_import_contracts.py --stats

cd apps/age-engine
cmake --build out --target age_engine_body_emit_gen age_engine_body_emit_guard --parallel 4
ctest --test-dir out -R '^age-engine-body-emit$' --output-on-failure

cd ../..
bash .tmp/age-codegen/regenerate.sh
bash .tmp/age-codegen/regenerate.sh - - .tmp/age-codegen/.s2c-compat   # 独立 outdir
```

## 13. SHA 记录

- 变异前源码/输入哈希：`.tmp/age-codegen/s2c-r2-src-hashes-before.txt`
- 变异后恢复核验：全部 `OK`（同上文件 `shasum -c`）
- 最终 22 件哈希：`.tmp/age-codegen/s2c-r2-final-hashes.txt`
- 契约脚本 / TSV / OUTPUT.md / regenerate.sh 哈希见 §2 与 `s2c-r2-src-hashes-before.txt`
- 复审后修复轮源码/输入/文档哈希：`.tmp/age-codegen/s2c-r2-fix-src-hashes.txt`
  （`shasum -a 256 -c` 全 OK）；修复轮变异输出 `s2c-r2-fix-mut-P1-1.out` /
  `s2c-r2-fix-mut-P2-5-6.out`（改回旧查询/旧严格性时守卫均红，恢复后绿）
