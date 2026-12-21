# S2c-r2 独立复审（非实现者）

日期：2026-12-21（Asia/Shanghai）。对象：`impl-s2c-r2` 的 S2c-r2（目标优先的间接调用签名）。
范围：实现报告、设计 rev2、`decisions.md` §24–§30、两份设计复审、emitter/driver/guard/脚本/TSV/22 件产物与普查对账。
未 commit；未改产品代码；仅做过临时变异并全部恢复（sha256 核对）；未跑全量 CTest / `pnpm test`。

## 0. 结论

**不放行（需先修 P1-1；其余 P2 建议同轮清理）。**

- 语料 22 件、前后计数、import 契约、S2c 对照、普查对账、脚本/驱动/守卫的大部分机制**独立复现无误**。
- 但**目标解析的“本函数绝对写失效”存在区间重叠漏判**：`target_abs_slot_written()` 只查“起点 ≤ slot 的最后一个区间”，
  因此**起点落在槽内偏移 +1..+3 的写不会使 4 字节槽失效**（含 IAT）。这与设计 §2.5 / 父级 §29.7
  “4 字节槽与该区间重叠即失效”直接冲突；现有守卫只测了“写在槽起点”的部分宽度写，未覆盖此情形。
  合成用例已复现该漏判（见 §2 P1-1）。当前 22 件产物未触发（310 个 IAT 槽 + 160 个 `target_abs`
  槽、去重 314 个 EA；`.lst` 中未发现槽内偏移 1..3 的写），但机制本身不合格。
- 其余为报告数字/措辞、临时目录卫生、驱动 TSV 严格性、`regenerate.sh` 路径别名等 P2。
- 若父级把本轮验收仅限定为“语料 22 件读数”，当前产物可独立复现；但按合同机制判据
  （§29.7 的“区间重叠即失效”与 §8 #23 的写失效守卫）**必须先修 P1-1**。

## 1. 独立复核读数（我实际跑的）

### 1.1 构建 / 具名 CTest / 哈希

```text
cmake --build apps/age-engine/out --target age_engine_body_emit_guard age_engine_body_emit_gen --parallel 4
  -> ninja: no work to do.（最终干净态；变异往返期间均成功重建）
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
  -> 1/1 Passed
```

- 源码 10/10 sha256 与 `s2c-r2-src-hashes-before.txt` 一致（变异恢复后复核）。
- `generated/` 22 件 sha256 与 `s2c-r2-final-hashes.txt` 22/22 一致；目录恰好 22 件。
- `git log -1` 仍为 `75e5b935`，未 commit。
- 16 个 part `c++ -std=c++20 -fsyntax-only -I generated`：16/16 通过。
- 22 件中的 18 个 C++/hpp 用守卫同一禁词表扫描：0 命中。

### 1.2 S2c 兼容模式（`contracts=-`）

写到独立临时目录后与 `s2c-fix2-final-hashes.txt` 逐字节比较：**22/22 一致**；stdout 与
`s2c-fix2-run.stdout` **完全一致（diff 为空）**，无任何 `indirect_target_*` / `indirect_source_*`
新计数。临时目录已删。`regenerate.sh - -`（默认 `generated/`）→ exit 2，输出拒绝提示。

主模式再跑到独立临时目录：22 件与 `s2c-r2-final-hashes.txt` 一致，stdout 与 `s2c-r2-run.stdout`
一致；临时目录已删。

### 1.3 import 契约脚本 / TSV

```text
build_import_contracts.py --selftest  -> selftest ok: 49 checks
build_import_contracts.py --check     -> check ok: ... (315 lines, byte-identical)
build_import_contracts.py --stats     -> 读数见下
```

- PE 310 = 307 name + 3 ordinal（`#8 VariantInit` / `#7 SysStringLen` / `#9 VariantClear`）。
- 290 个 FP 形 import 注释 / 20 `no_prototype`；status：288 ok / 1 varargs / 1 wide / 20 no_proto。
- `()` 27 槽（12 个 B 槽 / 165 个 B 点）；`(void)` 0 槽；`__noreturn` 3 槽。
- B：171 槽 / 1,789 点，全部有原型；ok 169 槽 / 1,720 点；varargs 1 槽 / 67 点；
  wide 1 槽 / 2 点；no_prototype 0。
- 非 import FP 注释忽略：13（FP 形）/16（旧正则）——与脚本的 stats 口径一致。
- TSV 310 行、slot 严格升序唯一；所有 name import 的 `listing_name == PE name`（307/307）；
  all `ok` 行声明名 == `listing_name`；无身份/跨字段违规；sha256 与报告一致
  （TSV `2b09ad85…`、脚本 `303114ad…`；PE `1937f086…`、`.lst` `7a7ba237…`）。
- 驱动端到端坏 TSV：
  - 改 `pe_sha256` → exit 2，`pe_sha256 header does not match the loaded PE`；
  - 重复/乱序 slot → exit 2，`not strictly ascending`；
  - 9 列 → exit 2，`expected 10 tab-separated fields … got 9`；均未创建输出目录。
  - 删一行（`0x0051D140`）→ exit 0，该槽以 `contract=not_provided` 落 `indirect_target_abi_unavailable`
    （观测到 28 条受影响记录），即缺行 `NotProvided` 生效。

### 1.4 前后计数（独立复算，非抄报告）

数据行均为 4,325（表头之外），15 列；`status` / `reason`：

| status | before | after |
|---|---:|---:|
| auto_inferred | 2,377 | 3,650 |
| auto_override | 0 | 0 |
| manual_ambiguous | 1,941 | 365 |
| manual_unsupported | 7 | 310 |

after reason：`indirect_signature_ambiguous` 271、`indirect_target_ambiguous` 94、
`indirect_target_unsupported` 7、`indirect_target_abi_unavailable` 70、
`indirect_target_args_mismatch` 233（before 为 1,605 / 336 / 7）。

目标类别（note `target=`）：Import 1,784 / func 2 / code 0 / multi 0 / unresolved 2,285 /
not_attempted 254。来源×status：target 1,483 auto / 303 manual；infer 2,167 / 372；override 0。

其他：
- `manual_rows` 50,165 → 46,844（本地 spots 49,830 → 46,509，差 3,321 = 移除 3,664 − 新增 343）。
- `incompatible_calls` 9,676 → 8,403；两者差值 1,273 正好等于间接 manual（1,948 → 675）。
- `indirect_slot_conflicts` 77 → 1；唯一槽 `0x0055E1B4`，恰 4 个 F 后备点。
- `indirect_target_worklist_failed_functions/sites` = 0 / 0。
- 全部 675 个 after-manual 间接点都有对应 `call_skipped` spot（缺失 0）；全部 3,650 个 after-auto
  点都没有 `call_skipped` spot。pending 消费 spot 与 manual 清栈规则一致；15 个 before-auto →
  after-manual 点新增 pending spot（5 个 `wsprintfA` + 9 个 B args-mismatch + 1 个 A target ABI
  unavailable），不是丢记。
- before-manual → after-auto 共 1,288 个点，其旧 call_skipped 随自动化消失；before-auto →
  after-manual 15 个点新增 pending spot；其余仍 manual 的点 call_skipped 均在（reason 可能改写，
  属正常）。

### 1.5 与普查 `sites.tsv` 对账

4,325 行一一对应，无缺行/多行。`target_class` × note 目标：

| 普查类 | note 目标 |
|---|---|
| A (2) | func 2 |
| B (1,789) | import 1,782 / unresolved 7 |
| C / D (0) | — |
| E (2,427) | unresolved 2,194 / not_attempted 233 |
| F (107) | import 2 / unresolved 84 / not_attempted 21 |

- **B 的 7 个非 import 点**：`0x00401C91`、`0x0047A6A6`、`0x0047A6B6`、`0x0047B49B`、
  `0x00480273`、`0x00511D1F`、`0x00401CA3`；全部 `call(m_abs32)`，槽
  `0x51D140`/`0x51D148`/`0x51D158` 的契约均为 ok、`stack_slots=1`，census `pending_n=1`。
  若可达本应全部 Import；实际按不可达规则落 Unresolved（4 auto + 3 manual_ambiguous）。
  我用生成的函数 CFG（label/goto 图，从 `func_ea` 入口做可达性）验证：这 7 个调用所在块
  **均从入口不可达**（例如 `0x401FA0` 只有入口块可达，cleanup 块 0x401C90 仅被不可达的
  0x5134E0/0x5134E8 引用）——不是可达性判错。
- **F 的 2 个 Import 点**：`0x00405265`（args mismatch，pending lost）与 `0x00405278`（auto），
  均 `KERNEL32.dll!InterlockedIncrement`、槽 `0x0051D180`。反汇编/生成代码均证实
  `mov ebx, InterlockedIncrement` 后紧跟 `lea ebx,[ebx+0]`；后者为 `structural_noop`，
  不 kill、不算写者，故目标保持 AbsSlot(0x51D180) → Import。两个调用都位于可达块（CFG 可达性=真）。
- **设计期 vs 实际逐点复现**：
  - Import：1,789 → 1,784 = **−7（7 个不可达 B）+2（2 个 F）**。报告 §7.1 写的
    “若这 7 点可达正好回到 1,789”对 **总 Import** 不成立（应回到 1,791 = 1,789 + 2F）；
    对 **B** 成立（B 1,782+7=1,789）。见 P2-1。
  - B auto：1,485 → 若 7 点可达为 1,488（现 fallback 下 4 个 auto、3 个 ambiguous；
    1,481 目标 auto + 4 = 1,485；target import manual 301 + 3 = 304）。
  - B manual：304 → 301。
  - F：before 29 auto / 78 manual；after 30 auto / 77 manual（auto +1、manual −1）。见 P2-2。
  - 其余：auto 3,650（预估 3,652）、manual 675（预估 673）、args mismatch 233（预估 232）、
    旧 reason 271/94（预估 268/96）、`abi_unavailable` 70、form failure 7、冲突 1、worklist 0。
- E 完全不变（2,134 auto / 293 ambiguous）；F 除 2 个升级为 Import 外，其余 105 个点的 fallback
  行为与 S2c 一致（84 unresolved + 21 not_attempted；F 合计 after 30 auto / 77 manual）。
- A：`0x004EE174` → `func 0x004E7F38`（group_abi，auto）；`0x004F139A` →
  `func 0x004EFE59`（unavailable，`target ABI unavailable: unreliable …`）；C/D 0。

### 1.6 目标解析健全性（代码复核）

- 格：`Bottom < Const/AbsSlot < Multi < Unknown`，join 单调；每寄存器高度 3、块状态 18；
  `Multi` 仅合并具体值分歧，`Unknown` 优先。入口全 `Unknown`，不可达块不参与传播。
- worklist：入队/相等停止；防御上界 `18 × blocks_.size()`（`target_worklist_update_limit`
  仅守卫注入，驱动不设置）；超限置 `target_worklist_failed`，可解析形态保持默认
  `Unresolved`、`m_mem32/m_ebp32` 保持 `NotAttempted`；目标解析内**无 64/256 业务上限**。
- 不可达块：可解析形态默认 `Unresolved`（后备），只有 m_mem32/m_ebp32 是 `NotAttempted`
  （守卫与代码一致；对 7 个 B 点验证为实际不可达）。
- 传输：mov imm / 寄存器复制 / mov [abs] / lea [abs]；所有 `Op::Call`（direct+indirect）
  记录后 kill eax/ecx/edx、保留 ebx/esi/edi；structural/manual 按 `gpr_write_mask`
  （含隐藏写）保守 kill；`structural_noop` 自 mov/自 lea 不 kill；`gpr_write_mask` 来自
  Zydis 全部操作数（含隐藏写）。
- 槽/常量：IAT 身份只按 `EmitTargetIndex.imports`（PE import 表）；`abs_slots` 查表；
  本函数绝对写整函数扫描（含调用之后、部分宽度、IAT）；IAT PE 初值不用于身份；
  `EmitIndex == nullptr` + target index 非空不崩、import 仍解析、组/thunk 常量走 Unresolved。
- 目标 ABI：组 ABI 复用 `call_gate_reliable` + 连续栈 + 宽≤32 + ≤16 + generated，且不要求
  `abi_source=auto`；import 只接受 `Usable` + `slots≤16`；栈数精确相等、pending lost、
  push 宽、最近写者谓词（同块 visible 非 manual/structural；ecx..edi call 不算 writer；
  eax 的先前 call 算 writer；隐藏/manual/structural 阻断继承；更早块不作证据；自 noop
  不算 writer）；target 寄存器不作形参；extra_ignored 顺序 ecx,edx,eax,ebx,esi,edi；
  Multi→manual_ambiguous；F=A 后备；override 优先；同槽冲突只对后备；snapshot 降级回写
  plan + 补 incompatible；driver 冲突分组跳过 resolved/Multi。
- 我在代码中确认目标解析没有 points-to/vtable/对象/类型/SSA/跨函数/表索引/运行时检查。

### 1.7 守卫覆盖抽查

`body_emit_guard.cpp` 的 §8 rev2 标签基本齐全：>64 块、>64 块长循环、worklist 注入失败、
不可达 r32/m_abs32/m_mem32/m_ebp32、indirect call kill、eax/ecx 隐藏写、manual/structural
写、self-mov/self-lea、entry 继承、eax call writer、目标寄存器不作形参、Extra ignored、
block-head/save-like、ABI 不可用、override 优先/非法/快照、note 转义、`index==nullptr`、
`()`/`(void)`、TSV 排序/跨字段/ordinal/占位、snapshot 级联、冲突分组、S2c 旧 note 等。

**缺口**：写入失效的守卫只覆盖“写在槽起点”的 8/16 位写（`abs partial byte/word write`），
未覆盖“写起点在槽内偏移 +1..+3”的重叠情形——即 P1-1。

### 1.8 实测变异（我自己改源→重建→运行→恢复→核 sha）

均使用 `.tmp/age-codegen/mutation-backup-s2c-r2/`（先核对与当前源一致），每次从备份还原并核对
sha256；最终源码 10/10 与 `s2c-r2-src-hashes-before.txt` 一致。

| 变异 | 结果 | 首个/机制命名失败标签 |
|---|---|---|
| M2b（去掉 indirect call kill） | exit 1，2 fails | `s2c r2 indirect call kill: ecx killed`、`eax killed` |
| M5b（忽略 ordinal 身份比较） | exit 1，1 fail | `s2c r2 tsv: ordinal identity mismatch rejected` |
| M8（worklist 上界 18×B → 64） | exit 1，2 fails | `s2c r2 worklist >64 blocks: converges without failure`、`long loop` |
| M10（去掉 manual_pre 排除） | exit 1，1 fail | `s2c r2 manual write: not usable evidence` |
| M11（自移动当写者 kill） | exit 1，3 fails | `s2c r2 self-mov no-op: does not kill target`、`self-lea`、`self-mov inherits entry parameter` |
| M13（snapshot 降级不回写 plan） | exit 1，1 fail | `s2c r2 snapshot degradation: record downgraded consistently` |
| M12（`__noreturn` 当约定，脚本） | exit 1 | `AssertionError: selftest parse failed for proto: void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)` |
| M14（target 禁用仍打印新计数，驱动） | S2c stdout 新增 | 改 `if (target_enabled)` → `if (true)` 后 S2c stdout 出现 15 行新计数（10 `indirect_target_*` + 5 `indirect_source_*`）；基线为 0 行 |

未重跑 M1/M2a/M3/M4/M5a/M6a/M6b/M7/M9（按任务至少 6 条抽查；其 `.out` 文件存在且脚本锚点存在，
但我没有独立重放）。M12/M14 按父级裁决用脚本/对照执行。

### 1.9 卫生 / 未改面

- `git status` 仅：`CMakeLists.txt`、`decode.cpp`、`ir.cpp`、`ir.h`、`validator.cpp` 的既有
  uncommitted 修改，以及 untracked `src/codegen/emit/` 与三份 `tests/body_emit_*`。HEAD 未变。
- 这些既有修改的 mtime 为 19:14–21:13（早于本轮 23:20+ 的 S2c-r2 工作），内容为先前
  S1/S2a/S2b 阶段；本轮源码哈希基线只含 emitter/tests/script/TSV，未发现本轮触碰
  5,550 ABI / decoder / validator / CMake。
- 既有 ABI 输入（`groups.tsv` / `group-ranges.tsv` / `manual-overrides.tsv` 等）mtime 18:15，
  未改；PE / `.lst` sha 与 TSV 头一致，未改。
- `.verify` / `.s2c-compat` 不存在；但 `.tmp/age-codegen/.probe/` 与 `.s2c-probe/`（各 22 件）
  以及 `.probe.stdout/.stderr`、`.s2c-probe.stdout/.stderr` 仍在（见 P2-4）。

## 2. 问题表

### P0

无。

### P1

| # | 文件:行 | 判据 | 建议 |
|---|---|---|---|
| P1-1 | `apps/age-engine/src/codegen/emit/lower.cpp:4912-4927`（`target_abs_slot_written`；区间构造在 `:4866-4909`） | 设计 §2.5 / 父级 §29.7：本函数绝对写“记录区间 `[ea, ea+width)`；若 4 字节槽与该区间重叠即失效”，含 8/16 位部分宽度与 IAT。现实现只做 `begin <= slot` 的二分并查 `slot < end`，**漏掉 `begin` 落在 `(slot, slot+4)` 的区间**（如字节写 `[slot+2, slot+3)`、4 字节写 `[slot+1, slot+5)`）。这会让静态值/IAT 身份在“被部分覆盖”后仍被当作目标 ABI 自动使用。 | 查询改为真正的区间重叠：找 `begin < slot+4` 的最后一个区间并检查 `end > slot`（注意 32 位地址加法的溢出；或按 `end` 做 lower_bound 后检查 `begin < slot+4`）。补守卫：对非 IAT 槽与 IAT 槽各写 `slot+1/+2/+3` 的 1/2/4 字节写，断言目标 `Unresolved`；现有 `abs partial byte/word write` 只测了槽起点。 |

**P1-1 的实测复现**（临时在 guard 增加一条用例，恢复后 guard 仍绿）：

```text
构造：abs_slots {0x00601050 -> 组函数 0x00402250}；
      mov byte ptr [0x00601052], 0;  call [0x00601050];  ret
断言：call.target_resolution == Unresolved
结果：guard exit 1
      FAIL review s2c r2 abs write inside slot (offset 2) invalidates
恢复：guard.cpp sha256 回到备份值（源哈希核对通过）
```

当前语料初步未触发：310 个 IAT 槽 + 160 个 `target_abs` 槽（共 314 个不同 EA）在 `.lst` 中
都有符号标签；`.text` 里没有 `label+1/2/3` 引用，槽偏移 +1..+3 处没有独立标签，也没有裸地址
落在这些槽内偏移 1..3。因此它是“机制不合格、当前 22 件产物未受影响”的 P1，不是本轮读数错误；
修好后应补合成守卫防止将来回归。

### P2

| # | 文件:行 | 判据 | 建议 |
|---|---|---|---|
| P2-1 | `.tmp/age-codegen/s2c-r2-report.md:207-209` | 报告说“若这 7 点被当作可达目标，正好回到设计期的 Import 1,789”。实际 7 个 B 可达后 **总 Import 应为 1,791**（1,789 B + 2 F）；1,789 只是 B 数。总 Import 的真实差是 **−7（不可达 B）+2（F 升级）= −5**。 | 改为“若 7 点可达：B 回到 1,789、B auto/manual 回到 1,488/301；总 Import 为 1,791；实际总 Import 1,784 = 1,789 − 7 + 2”。 |
| P2-2 | `.tmp/age-codegen/s2c-r2-report.md:213-214` | “F auto/manual 各 +1” 与同句的“实际 30/77（预估 29/78）”矛盾：实际是 auto +1、manual −1。 | 改为“F auto +1 / manual −1”，与 29/78 → 30/77 对齐。 |
| P2-3 | `.tmp/age-codegen/s2c-r2-report.md:19` | 报告写“M1–M14（M2/M5/M6 拆分，共 18 次变异）”；实际 `s2c-r2-mut-M*.out` 只有 17 个（M1, M2a/b, M3, M4, M5a/b, M6a/b, M7, M8, M9, M10, M11, M12, M13, M14），与 §9 表 17 行一致。 | 改为 17 次，或补做漏掉的变异并给输出。 |
| P2-4 | `.tmp/age-codegen/.probe/`、`.s2c-probe/`、`.probe.stdout/.stderr`、`.s2c-probe.stdout/.stderr` | 父级验收要求临时目录/对照目录已删；`.verify`/`.s2c-compat` 确实没了，但这两个 22 件产物目录（各约 50 MB）及 stdout/stderr 仍在，报告未提。 | 交付前删除这些临时目录/文件，或明确登记为保留证据。 |
| P2-5 | `apps/age-engine/tests/body_emit_driver_support.h:349` | 严格 10 列/可选表头的合同下，单独一行 `slot_ea` 被当作表头跳过（不是 10 列）；坏 TSV 多一个这种行不会 exit 2。 | 删除该单列特例（只接受 10 列 `slot_ea ...` 表头），并补“1 列 `slot_ea` 行 → exit 2”的守卫。 |
| P2-6 | `apps/age-engine/tests/body_emit_driver_support.h:491-497,498-514` | 设计 §3.3 非 ok 占位规则写 `prototype` 为原文；`parse_error` 与 `varargs/non_stdcall/wide/too_many/label_mismatch` 分支未要求 `prototype` 非空。空 prototype 的 `parse_error`/`varargs` 行会被接受（仍落 unavailable，不改变正确性，但不符合“占位规则写死”）。 | 对除 `no_prototype` 外的非 ok 行要求 `prototype` 非空（或明确将其降为允许），并补守卫。 |
| P2-7 | `.tmp/age-codegen/regenerate.sh:22` | 只做字符串相等判断；`outdir=.tmp/age-codegen/generated/`（尾斜杠）、`./.tmp/age-codegen/generated` 等路径别名会绕过“S2c 不得覆盖 generated”的拒绝。 | 对 `outdir` 做路径归一化/绝对化后再与 `$repo/.tmp/age-codegen/generated` 比较；或至少去尾斜杠并拒绝规范化后同一路径。 |
| P2-8 | `s2c-r2-design.md:440-449` vs `decisions.md:691`（§30.1） | rev2 §3.3 step 5 写“驱动对 `status=ok` 的声明名/listing 与 PE 名不符 exit 2”；§30.1 把驱动 exit 2 收窄为结构/排序/版本/双 sha/跨字段/slot-dll-import_key，声明名一致性“由脚本保证”。实现按 §30.1（driver 不查 listing/声明名，脚本查，实测 0 不符）。 | 这是文本口径残留，不是代码缺陷；建议后续修订设计时把 §3.3 step 5 与 §30.1 统一，避免下一轮实现者按 rev2 字面回加 driver 检查。 |

### 其它观察（不列必修）

- **snapshot 级联守卫的触发方式**：guard 的自动降级用例依赖“无效 override 使 `analyze_indirect_calls`
  与 `compute_push_usage` 的 pending 记账分歧”来制造“选中的 push 未物化”。正常无 override 错误时
  `auto` 计划不会走到 snapshot 失败，所以这是对防御路径的合成覆盖，而不是生产可达路径的证明；
  机制本身（回写 plan + IncompatibleCall + 二次调用仍检查）已被覆盖。可保留，但建议在用例注释中
  写明这一点，避免被误读为生产路径。
- **既有 pending flow 的 64/256**：`lower.cpp:4387/4408/4414`（`compute_pending_flow`）与本轮
  目标 worklist 无关，早于本轮；其失败路径清空 pending + 全部 join conflict（fail-closed），
  目标解析没有使用 64/256。父级 §29.7 的“不得用 64/256”在本轮 target 分析内满足。
- **脚本解析边界**（P2 级 hardening，不影响语料）：`find_fp_shape` 对“未闭合括号的候选注释”
  返回 `None`，该注释会被当“无原型”而非 `parse_error`；单个注释含多个 FP 形时取第一个而非
  `parse_error`。当前 310 槽 0 parse_error/0 label_mismatch，未触发；如需按 §3.4“任何解析不确定
  → parse_error”的严格口径，可补。

## 3. 必修清单（放行前）

1. **P1-1**：修正 `target_abs_slot_written` 的区间重叠判定（含 IAT 与部分宽度），并在 guard 增加
   “写起点在槽内 +1/+2/+3”的用例；重跑具名 CTest 与重生成/哈希。
2. **P2-1 / P2-2 / P2-3**：修正 `s2c-r2-report.md` 的对账措辞/计数（总 Import −7+2、F auto/manual
   方向、变异次数 17）。
3. **P2-4**：删除 `.probe` / `.s2c-probe` 及其 stdout/stderr 后重新核对 `generated/` 与源码哈希。

建议同轮（不阻塞语料读数，但属合同严格性）：
4. **P2-5 / P2-6**：driver TSV 的单列 `slot_ea` 表头与非 ok `prototype` 非空校验。
5. **P2-7**：`regenerate.sh` 对 `outdir` 归一化后再拒绝 `generated`。
6. **P2-8**：统一 rev2 §3.3 与 §30.1 的文档口径（不改代码）。

## 4. 最终干净重建读数

```text
cmake --build apps/age-engine/out --target age_engine_body_emit_guard age_engine_body_emit_gen --parallel 4
  -> ninja: no work to do.
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
  -> 1/1 Passed (0.01 s)
generated/ 22/22 sha256 OK；source 10/10 sha256 OK
```

（所有本次复审核对/变异产生的临时目录与 `/tmp` 文件已清理；仅保留本报告。未 commit。）

---

## 5. 复审后修复轮（`impl-s2c-r2-fix`，2026-12-21 23:49 后）

### 5.1 结论

**放行。** P1-1 与 P2-1..P2-8 均已关闭；未发现新 P0/P1/P2 级别问题。
剩余必修项：**无**。

### 5.2 逐项复核

- **P1-1（已修）**：`lower.cpp:4912-4936` 的 `target_abs_slot_written` 现在用 u64 判断
  `interval.begin < slot+4` 并检查 `interval.end > slot`，为真正的区间相交；合并区间有序且互不相交，
  取最后一个 `begin < slot+4` 的区间即可覆盖全部重叠情形（含 `slot+1..3` 与 `slot` 起点写）。
  `body_emit_guard.cpp` 新增非 IAT 9 条 + IAT 9 条（offset 1/2/3 × width 1/2/4）共 18 条。
  我独立做了临时变异（把查询改回旧的 `begin <= slot` / `slot < end`）：
  guard **18 fails（9 abs + 9 IAT）**，随后恢复、sha256 核对、重建、CTest 1/1 Passed。
- **P2-5 / P2-6（已修）**：`body_emit_driver_support.h` 删除了单列 `slot_ea` 表头特例；`parse_error`
  与其余非 ok（除 `no_prototype`）要求 `prototype` 非空。守卫有对应拒绝用例；我又用驱动端到端
  构造了“单列 slot_ea”“varargs 空 prototype”“parse_error 空 prototype”三种坏 TSV，均 **exit 2**
  （分别报 expected 10 / non-ok row requires a non-empty prototype / parse_error placeholder rules）。
- **P2-7（已修）**：`regenerate.sh` 用 `canonical_path`（去尾斜杠 + 相对仓根 + realpath 消 symlink）
  后拒绝 generated 别名；我实测 5 种写法（`generated/`、`./.../generated`、`..././generated`、
  绝对路径、`generated` 简写）均 **exit 2**。
- **P2-1/2/3/8（已修）**：`s2c-r2-report.md` 现写“总 Import 1,791（1,789 B + 2 F）”“实际 1,784 =
  1,789 − 7 + 2”“F auto +1 / manual −1”“共 17 次变异”；`s2c-r2-design.md` §3.3 step 5 已改为
  “声明名/标签一致性由脚本保证（与 §30.1 一致），驱动不比较 listing/声明名”，与 decisions §30.1
  对齐。
- **P2-4（已修）**：`.probe/`、`.s2c-probe/` 及 4 个 stdout/stderr 均已删除；`.verify/`、
  `.s2c-compat/` 不存在；本轮核对用的临时目录已由我清理。

### 5.3 独立读数（修复轮）

```text
cmake --build apps/age-engine/out --target age_engine_body_emit_guard age_engine_body_emit_gen --parallel 4
  -> ninja: no work to do.
ctest --test-dir apps/age-engine/out -R '^age-engine-body-emit$' --output-on-failure
  -> 1/1 Passed
s2c-r2-fix-src-hashes.txt -> 12/12 OK（10 源码/输入 + design/report）
generated/ 22/22 sha256 OK（s2c-r2-final-hashes.txt）
S2c 对照（contracts=-，独立临时目录）-> 22/22 与 s2c-fix2-final-hashes.txt 一致；
  stdout 与 s2c-r2-fix-s2c.stdout / s2c-fix2-run.stdout 完全一致；临时目录已删
16 part -fsyntax-only -> 16/16 OK；禁词 token 扫描 -> 0 命中
git log -1 -> 75e5b935（未 commit）；无新增 tracked 改动
```

备注（非必修）：`.tmp/age-codegen/mutation-backup-s2c-r2-fix/` 仍保留（本轮 P1-1/P2-5-6 变异用的
源备份目录，与既有 `mutation-backup-*` 同口径）；它不是输出/对照临时目录。若要求严格零临时目录，
可在交接前删除。
