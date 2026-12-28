# CTX — 交接快照（2026-12-28 晚 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`6a3d4089`（`feat(age-engine): switch body extent fence to entries-v2`）；CTX 最新提交（本文件所在 commit）见 `git log`，未 push。
> 工作树干净；`apps/age-engine/generated/` 已按当前 HEAD 重生成。
> 当前主线：**入口/归属 + SEH 联合模型重构**（用户要求暂停其它修复，先解决入口识别）。
> **2026-12-28 22:27 用户指令：停止现有任务。** 无活动 subagent / 后台任务；goal 为 paused / disarmed；不再自动续轮，恢复须用户显式指示。
> 尚未完成的内容主列表在 §2，暂停前下一步在 §4。

## 1. 自上一快照（`c14d2f7c`）起已入库

### 1.1 manual 清零 / SEH 基础设施（已暂停，等入口识别完成后恢复）

- SEH/EH：`6ab0f8a6`（`abi/eh-runtime.tsv` 52 行、host stubs、`EmitStatus::NotGenerated`、触发点 noreturn abort）。
- Batch A–J：`ad62eb9d`、`ccd64d2b`、`e78ce7d6`、`7857c838`、`1f00e9de`、`10b28548`、`876f273d`、
  `9e1bcd03`、`b7269c9e`、`285bad72`、`b1d84b2a`、`69951928`。
  - `69951928` = SignatureTag 2×uint64 / 60 参数，0x4531B0 4→0；v3 见 `.tmp/manual-4c/sigtag-review.md`。
  - Batch A–I 的逐批 report/contract/review 在 `.tmp/manual-4c/`；逐函数台账 `.tmp/manual-4c/ledger.md`。
- 读数：`manual.tsv` 数据行 619→330；`<0x4C0000` manual 57 函数/190 行 → 23/82（Batch J 后）→
  **24/84**（Stage 3 后，见下；47F930 的 2 spot 是已登记的 Stage 3 中间态）。
- 当前 manifest：5550 = emitted_auto 5277 + emitted_local_manual 103 + host_override 164 +
  manual_function 1 + not_generated 5；`manual.tsv` 330、`incompatible.tsv` 66、`indirect_calls.tsv` 5661；
  Σdecoded 348982、Σlowered 348680。

### 1.2 入口/归属 + SEH 联合模型（当前主线）

- **设计 v3**（`.tmp/manual-4c/analysis/entry-ownership-model.md`，1015 行）经 opencode-go / **glm-5.3**
  三轮复审通过；关键裁决：N1 = 5120B3 是 5120AB 的 continuation；A8 保留为 frame 分析；
  R1 取 narrow（`seed_strong` 4657）；旧 shape/coverage 数字按 Stage 1 修正。
- **Stage 1 只读 census**（`.tmp/manual-4c/stage1/`，被 glm-5.3 accept）：5550 v1 EA 全映射、run1==run2
  byte-identical；`entry-evidence` / `v1-to-v2-map` / `anomaly` / `shared-tail-chunk-census` /
  `demoted-previously-emitted` / `override-reconcile` / `a8-hits` / `merge-pair-adjudication` 等 TSV。
- **Stage 2**（已提交）：`55807bf6` `apps/age-engine/abi/v2/{entries-v2.tsv,ownership-v2.tsv,shared-tail-chunk-v2.tsv,...}`
  + `ed1c4ea7` `entry_ownership_v2_guard.cpp` / CMake target `age_engine_entry_ownership_v2_guard` /
  CTest `age-engine-entry-ownership-v2`（顶层无条件）。`entries-v2` 5550、`ownership-v2` 359156、
  `shared-tail-chunk-v2` 11；fence 5459 yes / 91 no。
- **Stage 3**（已提交 `6a3d4089`）：`body_emit_gen.cpp` 加第 12 参数 `entries-v2.tsv`，两处 extent fence
  改 `fence_entries`；`tail_entries` 未动；`regenerate.sh` 内部追加参数（用户接口不变）；3 个 README 同步。
  实际 diff：47F930 16→4 / auto→local_manual（spots 2）；509E7E 29→15 / extent true→false / spots 8→2；
  51208B 10→**manual_function / decoded 0 / extent=false**（allowed-3 内）；5120AB 17→17；
  另有唯一 16-way `part` 派生变化 4D21E0 functions_11→12；无第 4 个 semantic 变化。
  - 5120AB→5120B3、A8 存活锚（4D6E60 51/55、4D7000 42/42、5120AB 17）、host 4F34CE/4F3528、
  not_generated 4137D1 均保持不变。
  - 复审：Stage 2 设计/变更、Stage 3 设计/变更均经 glm-5.3 review；`entry_ownership_v2_guard` 1/1 Passed，
  `age-engine-body-emit` 1/1 Passed；全量未跑（AGENTS §18）。

## 2. 尚未完成 / 阻塞（按优先级）

### 2.1 entry 集完整性（用户停止前的下一优先；Stage 3.5 前不可宣称重识别完成）

用户要求核“重新识别后变化的 entry 是否真的 should”。审计：`entry-delta-audit.md` / `entry-appear-audit.md` /
`entry-appear-candidates.tsv`；设计修订：`entry-completeness-amendment.md`（547 行，**尚未经 glm-5.3 复审**；
本次复审已启动，但在用户 22:27 下达停止指令时中断，未写出报告/无 verdict）。

- v2 entry 集 = `role∈{func,thunk.import,thunk.tail,thunk.adjustor}` = **4655**；旧 5550→4655 减少 895。
  895 中 890 `legacy_provisional`（887 unresolved + 3 continuation，仍保留 v1 body/prototype/dispatch；
  不是“已证明非 entry”）；5 `not_generated`（1 continuation + 2 label_chunk + 2 epilog_fragment）。
- **漏了 7 个应新增 entry**（全在现有 owner body 内；Stage 1 只映射了旧 5550，没有扫外部候选）：
  `4EC909`、`4FBBF8`、`501CB5`、`501CBF`（cross-owner S2）；`4D6E70`、`4EF427`、`509167`（S3 narrow）。
  - 修订提案：`entries-v2` 扩 v2.1（加 `origin`、`v2_insns`，5557 行；7 行 `origin=new_seed`），
    新 evidence 来自 `.tmp/manual-4c/stage1b/`；34 个同 owner 的 S2 call target 需落 R1-X
    （机械的 intra-owner continuation 例外）；2 个 S3 false positive（4F0043、4F268F）已排除。
  - 迁移顺序不可乱：**Stage 3 已提交 → Stage 3.5a（driver 接受 superset，当前数据 no-op）→
    Stage 2.5（data+guard）→ Stage 3.5b（regen/重签 gate）→ Stage 4**。不能先单独提交 5557 数据
    （旧 driver 会 exit 2）。
- **EH epilog 真冲突**：4EFB42/4EFB51 有 S2 direct calls（4EAC10/4EF208/5127D5 与 4ECDD7），
  `seed_strong=yes`，但 EH override 判 epilog_fragment/not_generated；`4ECB59` emitted_auto 生成体里
  `call 4EFB51` 被静默省掉（fail-open）。修订提案：保留 not_generated，Stage 5 加 full-body
  `eh_forbidden_reached` fatal；`eh-runtime.tsv` 两条 note 修正；不在 Stage3/3.5 修。
- **owner 缺**：4E7034/4EFF86 可按 RANGE 得 owner 4E7007/4EFF5E；4EFB42/4EFB51 是 shared epilog，
  无唯一 owner；修订提议新增 `apps/age-engine/abi/v2/eh-owner-v2.tsv`（4 行 owner_kind/owner_ea/owner_set）。
- 其它待核：S5 未实现（±4 之外的新 entry 无上限保证）；4137D1 归属仍推定；
  45F6C0 +1 未钉死；445 broad/narrow 敏感性；890 legacy 的实际审计/回收；61 label 逐条。

### 2.2 入口迁移后续（尚未开始）

- Stage 4：TailEdge + ABI 合成；删 `entry_stack_tail_ok` / `complete_tail_stack_abi` /
  `inherit_tail_abi` / `entry_stack_prefix_neutral`；**A8 保留**（N2）。
- Stage 5：`eh-runtime.tsv` override 域校验；EH 元数据重接另立单；eh-owner/eh_forbidden_reached。
- Stage 6：删旧 `groups.tsv`/`group-ranges.tsv`/`build_groups.py` 与 proc 专属 fence 等（Stage 3 仍保留
  804 个 fence=yes 非 entry 的 C3 中间态，不可当 entry 集）。
- 入口重建完成后恢复 manual 清零（当前 `<0x4C` 24 函数/84 行待解决；其中 47F930 等 Stage 4）。
- 上一快照其它未复核遗留：`flag_prev_no_produce` 7 条、CLI 停点重跑、stack model 后续、emulator-lift
  shim 未列槽、cross-fn inline 债务（本轮未动/未复核）。

## 3. 关键文件 / scratch（`.tmp` gitignored，需保留本 checkout）

- 设计：`.tmp/manual-4c/analysis/entry-ownership-model.md`（v3）、`entry-completeness-amendment.md`
- 复审：`.tmp/manual-4c/analysis/entry-ownership-{review,rereview,v3}.md`；
  `.tmp/manual-4c/stage1/stage1-review.md`；`.tmp/manual-4c/stage2/{design,design-review,change-review}.md`；
  `.tmp/manual-4c/stage3/{design,design-review,change-review,report}.md`
- 审计：`.tmp/manual-4c/analysis/entry-delta-audit.md`、`entry-appear-audit.md`、`entry-appear-candidates.tsv`
- 数据：`apps/age-engine/abi/v2/README.md`（tracked）；Stage 1 9 TSV `.tmp/manual-4c/stage1/`；
  Stage 3 gen-before/gen-after `.tmp/manual-4c/stage3/`
- 台账：`.tmp/manual-4c/ledger.md`
- v1 真源仍为 `apps/age-engine/abi/{groups,group-ranges,eh-runtime,host-overrides,manual-overrides}.tsv`。

## 4. 暂停前的下一动作（**当前暂停；恢复须用户显式指示**）

1. **当前无活动任务**。唯一在跑的 `entrymodel-review`（entry-completeness amendment 复审）已在收到用户
   停止指令后结束，没有 review 报告/verdict；goal 已 pause/disarmed。不要自动重启。
2. 恢复后第一步：重新把 entry-completeness-amendment 交 **opencode-go / glm-5.3** 复审（前一次被中断，
   不算已审）；通过后按 §2.1 的顺序实现 Stage 3.5a / 2.5 / 3.5b（别先动 5557 数据），
   重签 Stage 3 gate 后再进 Stage 4。
3. 保持 N1（5120B3 continuation）与 N2（A8 保留）裁决；Stage 4 之前不得删 A8 / 不得改 `tail_entries`。
4. 入口识别完成后，回到原 goal（`<0x4C0000` manual 清零）。
