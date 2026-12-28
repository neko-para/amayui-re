# age-engine entry/ownership v2 冻结表（Stage 2）

本目录是 Stage 2 冻结的**声明数据**。它**不是** emitter 生成物，也不是 v2 最终 body extent；
`apps/age-engine/abi/` 下的 v1 表（`groups.tsv` / `group-ranges.tsv` / `host-overrides.tsv` /
`manual-overrides.tsv` / `eh-runtime.tsv`）保持不变，Stage 2 没有任何 emitter / 生成器读取本目录。
Stage 3 起 `body_emit_gen` 从 `entries-v2.tsv` 第 12 列（`fence`）读取 F；`tail_entries`
不在 Stage 3 改；`ownership-v2.tsv` 不是 body 范围，不得被 emitter 当作 extent 读取。

> 数据与 `SHA256SUMS` / `PROVENANCE.tsv` 是生成物。**不要手改**；改表必须按「怎么重建」重跑
> builder，并同步更新这两份清单。

## 文件

| 文件 | 内容 |
|---|---|
| `eh-owner-v2.tsv` | v2.1 新增：4 个 EH `not_generated` 行的 owner 归属声明，5 列：`ea owner_kind owner_ea owner_set source`。按 `ea` 数值升序。 |
| `entries-v2.tsv` | v2.1（14 列）：v1 `groups.tsv` 全映射（`origin=v1_group`，5,550 行）+ 新发现 seed（`origin=new_seed`，7 行），共 5,557 行。列：`ea role disposition owner_ea tail_target_ea evidence_class seed_class seed_strong v1_kind v1_status v1_static_insns fence origin v2_insns`。表按 `ea` 数值升序。 |
| `ownership-v2.tsv` | 逐指令的 owner 声明，3 列：`instruction_ea owner_ea kind`。是 **v1 declared partition 按 `entries-v2.owner_ea` 的重投影**，不是 v2 final extent、不是 emitter body 范围。按 `(instruction_ea, owner_ea)` 数值升序。 |
| `shared-tail-chunk-v2.tsv` | 只登记 v1 declared 双属指令，3 列：`instruction_ea owners source`（`owners` 逗号分隔升序，≥2；`source = v1-declared-insn`）。 |
| `SHA256SUMS` | 覆盖上面 4 张数据表，4 行 `<64 位小写 hex>  <filename>`，文件名升序（`eh-owner-v2.tsv`、`entries-v2.tsv`、`ownership-v2.tsv`、`shared-tail-chunk-v2.tsv`）；guard 逐字节重算校验。 |
| `PROVENANCE.tsv` | 生成来源：`kind path sha256 bytes`，`kind ∈ {input,tool,stage1,output}`。记录 Stage 1 的 11 个输入、工具、9 个输出与 v2 输出；**guard 不读它**（其中的 `.tmp` 输入也不能从 repo 复原）。 |

## schema 与枚举（公共编码）

UTF-8 ASCII、TSV、LF（无 CR）、首行表头、末行换行、无 BOM / 引号 / 转义、无空数据行。
EA = `0x` + 8 位**大写**十六进制；无值 = `-`；整数十进制；枚举小写（`.` 分隔）。

`entries-v2.tsv` 的列：

| 列 | 取值 / 含义 |
|---|---|
| `ea` | `0x%08X`；恰等于 `groups.tsv` 的 EA 集（双射）。 |
| `role` | 8 值冻结全集：`func \| thunk.import \| thunk.tail \| thunk.adjustor \| continuation \| label_chunk \| epilog_fragment \| unresolved`。不把未来 role（`thunk.dispatchIndirect`、`eh.runtime_helper`、`eh.funclet.*`、`switch_case`、`legacy_provisional`、`shared_tail_chunk` 等）加进来。 |
| `disposition` | `emit_guest \| host_override \| not_generated \| legacy_provisional \| manual_deny`。 |
| `owner_ea` | `0x%08X` 或 `-`。entry role 与 `unresolved` 为自身；`continuation` 为 owner（非 `-` 的 entry role）；`label_chunk` / `epilog_fragment` 可为 `-` 或 entry role；`owner_ea='-'` 只允许 `disposition=not_generated`。 |
| `tail_target_ea` | Stage 1 `tail_target` 或 `-`；非 `-` 必须在本表存在。`role ∈ {thunk.tail, thunk.adjustor}` 必须有 tail target，**唯一例外**是 `disposition=host_override`：`0x004F34CE` / `0x004F3528` 是 v1 label、HOST `crt_math_dead`（host body 优先）、Stage 1 `role_candidate=thunk.tail` 且 `tail_target='-'`（真实 jmp target 0x4F265B 不在 entry 集）——它们保持 role=thunk.tail，不改 func、不猜 target。 |
| `evidence_class` | 9 值：`s1_pe \| s1_export \| s2_call \| s3_data_ptr_table \| host \| deny \| eh_override \| weak \| none`。 |
| `seed_class` | 11 值：`s1_pe \| s1_export \| s2_call \| s3_data_ptr_table \| s3_data_ptr_isolated \| s3_code_imm \| s2_direct_jmp \| s2_direct_jcc \| none \| host \| deny`。 |
| `seed_strong` | `yes \| no`。 |
| `v1_kind` | `proc \| collapsed \| label`，必须等于 `groups.tsv`。 |
| `v1_status` | `emitted_auto \| emitted_local_manual \| host_override \| not_generated`（读自 Stage 1 evidence 的 v1 manifest status；guard 不能从 tracked 文件复算）。 |
| `v1_static_insns` | 十进制，必须等于 `groups.tsv` 的 `static_insns`。 |
| `fence` | `yes \| no`，**Stage 3 的 F 唯一来源**。 |
| `origin` | v2.1 新增：`v1_group \| new_seed`。`v1_group` 对应 v1 `groups.tsv` 双射行；`new_seed` 为新增种子行（`v1_kind='-'`, `v1_status='-'`, `v1_static_insns=0`, `fence='yes'`）。 |
| `v2_insns` | v2.1 新增：十进制。`v1_group` 行初值等于 `v1_static_insns`，`new_seed` 行初值为 `0`。 |

`fence` 公式（Stage 2 冻结，Stage 3 照用，不得按 role 重算）：

```
fence = (v1_kind == proc) OR (ea ∈ host-overrides.tsv HOST) OR (ea ∈ manual DENY)
        OR (role ∈ {func, thunk.import, thunk.tail, thunk.adjustor})
```

Stage 3 的 fence 集合 `F = {ea | entries-v2.fence == yes}`。`fence=no` **不是** demoted 全集：
当前数据里 `fence=no` 91 = 89 个 demoted 的非 proc 行（`unresolved` 86 + `continuation` 3）
+ 2 个非 demoted 行 `0x004E7034` / `0x004EFF86`（EH `label_chunk` `not_generated`，v1 label；
它们 v1 本来就不在 fence，无行为影响）。890 个 demoted 里 801 个 proc 仍是 `fence=yes`。
这些是**数据读数**，guard 不把它们当常量断言；换数据后重查表。

`entries-v2.tsv` 的主要关系（guard 机检）：

- `seed_strong=yes` ⇒ `evidence_class ∈ {s1_pe,s1_export,s2_call,s3_data_ptr_table,host,deny}` 且 `role != unresolved`；
  `seed_strong=no` ⇒ `evidence_class ∈ {eh_override,weak,none}`（其中 `eh_override ⇔ v1_status=not_generated`，
  `weak|none ⇔ disposition=legacy_provisional`）。
- `disposition=host_override ⇔ v1_status=host_override ⇔ ea∈HOST`；`disposition=not_generated ⇔
  v1_status=not_generated ⇔ ea∈EH not_generated`；`disposition=legacy_provisional ⇔
  (seed_strong=no ∧ v1_status∈{emitted_auto,emitted_local_manual})`；其余 emitted → `emit_guest`。
  `disposition=manual_deny ⇔ ea∈DENY`（DENY 行 evidence/seed_class=deny、seed_strong=yes、fence=yes；DENY∩HOST=∅）。
- `disposition=legacy_provisional ⇒ role ∈ {unresolved, continuation}`；`role=unresolved ⇒ disposition=legacy_provisional`。
- `seed_strong=yes` / (`seed_strong=no` ∧ `evidence_class=eh_override`) / `disposition=legacy_provisional`
  三桶恰好划分全表。

**不要把 `mapped` 当行数**：Stage 1 的 `mapped=4,660` 是 `seed_strong=yes`（4,657）∪
`evidence_class=eh_override`（3）的派生读法；`entries-v2.tsv` 永远是 `groups.tsv` 全 EA 的一行一行
（本批 5,550 行）。`890`（`seed_strong=no` ∧ v1 emitted → `legacy_provisional`）与 role 修正后的
`unresolved=887` 也不是同一个数（3 个变成 `continuation`、仍是 `legacy_provisional`）——不要混写。

`ownership-v2.tsv`：

- `kind ∈ {normal,satellite,switch}`（Stage 2 数据只写 `normal`，预留后两值）；
  排序 `(instruction_ea asc, owner_ea asc)`，`(instruction_ea, owner_ea)` 唯一。
- 粒度是**一条 owned instruction 一行**（不是字节区间）：guard 只读 tracked 文本，无需 PE/.lst
  instruction universe 即可判定 overlap / owner 唯一 / shared 例外。Stage 4 有真实 v2 walk 后再
  换区间表示。
- 生成：对每个 v1 group `g`，取 Stage 1 census 的 `declared[g]`（proc = sidecar ∪ census fn body，
  collapsed/label = sidecar；断言 `|declared[g]| == groups.tsv.static_insns`），按
  `entries-v2[g].owner_ea` 重投影并写 `(instruction_ea, owner, normal)`；`owner_ea='-'` 的 group 不入表。
- 不变量：每个 instruction 恰 1 个 owner（唯一例外 = `shared-tail-chunk-v2` 登记的 EA 恰有登记 owners）；
  owner 必须是 `entries-v2` 的 self-owner（`owner_ea == 自己`，entry role 或 unresolved）；
  每个 owner 的 ownership 行数 == `Σ entries-v2[owner_ea=owner].v1_static_insns`；
  entry / self-owner 的 EA 必有 `(ea, ea, normal)` 行，且不得被归给别的 owner。
- **不是 emitter body extent**；Stage 3 不读它。

`shared-tail-chunk-v2.tsv`：

- 登记集**等于** `group-ranges.tsv` 的 `INSN` 多 owner EA 集（owners 也相等），也等于
  `ownership-v2` 的多 owner EA 集（guard 双向）。
- 只登记 v1 **declared** 双属指令（`source = v1-declared-insn`；当前 11 条，owners
  `{0x00453070, 0x0048E720}`）。Stage 1 `shared-tail-chunk-census.tsv` 的 `owners_reachable ≥ 2`
  是 plain-CFG 上界（不是 declared ownership），**不登记**；其余 reachable 候选要等 Stage 4 真正
  overlap 时按 R12 另裁 / 报 `unregistered_overlap` fail-closed。
- `shared_tail_chunk` 不是 entry，不出现在 `entries-v2.tsv` 的 role 里；registry 的 instruction EA
  不得是 `entries-v2` 的 EA。

EH（`eh-artifacts-v2` 不做）：

- `abi/eh-runtime.tsv` 仍是唯一 override 表；guard 对它做 EA 存在 / disposition 对账（`host_override`
  集 == 本表 `disposition=host_override` ∩ EH；EH host 行必有 HOST 行；`not_generated` 集相等）。
- 4 个 `not_generated` 行的 `owner_ea='-'`（`0x004E7034` / `0x004EFF86` = `label_chunk`；
  `0x004EFB42` / `0x004EFB51` = `epilog_fragment`）是显式 **`owner_unresolved`**：不猜 owner、
  不建 `eh-artifacts-v2`，它们 group 的 declared 指令暂不入 `ownership-v2`。Stage 5 的 owner
  覆盖检查只对 `owner_ea != '-'` 的行做，这 4 行必须显式列为 `owner_unresolved`（不算通过），
  直到 EH metadata 单接上 owner。`0x004137D1`（continuation）有 owner `0x00412290`。

## 怎么校验

```bash
ctest --test-dir apps/age-engine/out -R '^age-engine-entry-ownership-v2$' --output-on-failure
```

等价的直接调用（6 个参数）：

```bash
apps/age-engine/out/bin/age_engine_entry_ownership_v2_guard \
  apps/age-engine/abi/v2 \
  apps/age-engine/abi/groups.tsv \
  apps/age-engine/abi/group-ranges.tsv \
  apps/age-engine/abi/eh-runtime.tsv \
  apps/age-engine/abi/host-overrides.tsv \
  apps/age-engine/abi/manual-overrides.tsv
```

guard 只读** tracked** 文件（三张 v2 表 + `SHA256SUMS` + v1 groups/ranges/EH/host/manual），
不读 `.tmp`、`generated/manifest`、generator；缺文件 = 失败（exit 2，不 skip）。它机检：
I7 格式/排序/末行换行/无 CR/无空行/表头逐字/SHA256SUMS；I1 v1↔v2 EA 双射与 role/disposition
关系；I6 HOST/DENY/EH 域与 disposition 对账；I2/I3 声明部分（owner 唯一、per-owner 计数、
self-owner 行、entry 不被别的 owner 占）；I10 shared registry 与 `group-ranges.tsv` INSN /
`ownership-v2` 多 owner 双向一致。它**不检**：真实 CFG 可达性（v2 walk）、I4 的全部 direct edge /
TailEdge、I5 TailEdge ABI、I9 运行期引用审计、`v1_status`/`seed_class` 能否从 v1 文件复算——这些是
Stage 4/5 或 Stage 1 复跑的事。`ownership-v2` 的 declared 集与 Stage 1 证据一致也不由 guard 复算
（需要 `.tmp`），靠 builder 的 `|declared[g]|==static_insns` 断言 + review。

## 怎么重建

**权威** = 本目录 tracked 的三张数据表 + guard（只读 tracked 文件，永不读 `.tmp`）。
**来源** = `.tmp/manual-4c/stage1/` 的 9 个 TSV（Stage 1 accept）与 `.tmp/manual-4c/stage2/`
里一次性 builder（都 gitignored、不入库）；`PROVENANCE.tsv` 记录了它们的 sha256/bytes。

重建依赖**仓库外的输入**（诚实提示）：Stage 1 census 需要 `.tmp/age-abi-all/inputs/census_raw.json`
（IDA 导出，无法从本仓重建）、`corpus/disasm/files/*.lst`（18 MB 只读解压视图，gitignored）、
`apps/age-engine/generated/manifest.tsv` / `indirect_calls.tsv` 等生成物。**没有这些外物 / 没有 `.tmp`：
不能重新推导**，但 frozen v2 表仍是权威、仍可校验。

按 `PROVENANCE.tsv` 的 Stage 1 命令（同 `.tmp/manual-4c/stage1/run-command.txt`）重跑 census，
比对 `PROVENANCE.tsv` 的 input / stage1 sha；在 Stage 1 工具副本上加 `--dump-declared` 把
`declared[g]` 的 `(group_ea, instruction_ea)` 对 dump 成 TSV；再跑 Stage 2 builder（按 §4.1 规则
A→B 修正、按 `owner_ea` 重投影，并断言 dry-run 计数与 `|declared[g]|==static_insns`）。
builder 连跑两次必须让三张表 byte-identical；改表后必须重生成 `SHA256SUMS` 与 `PROVENANCE.tsv`。
builder 本身是 `.tmp` 一次性脚本（Stage 2 不收编 Stage 1 census 工具）；reader 不需要它。
