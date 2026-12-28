# age-engine 冻结 ABI 输入

本目录是 body emitter 与 group corpus guard 的**冻结输入**（此前是 `.tmp/age-abi-all/` 的本机输入，2026-12-21 随代码一起入库）。它们是数据，不是生成器状态；改代码不会自动改这些文件。

| 文件 | 内容 / 用法 |
|---|---|
| `groups.tsv` | **（遗留 v1 输入，已由 `v2/entries-v2.tsv` 替代作为入口/归属/tail-edge 真源）** 5,550 个函数组清单（`ea name kind static_insns parent owner`）；当前仅保留供 `body_emit_gen`、`age_engine_group_corpus_guard` 与 `entry_ownership_v2_guard` 的 v1↔v2 对账使用。`scripts/check_cross_fn_inline.mjs` 已于 Stage 6a 迁至 `v2/entries-v2.tsv`。 |
| `group-ranges.tsv` | **（遗留 v1 输入，同上）** 组对应的 `RANGE`/`INSN` 字节与指令 sidecar；当前仅保留供生成与 v1↔v2 对账使用。 |
| `manual-overrides.tsv` | 人工 ABI 签名覆盖（handler 组与少量人工函数）；body ABI driver 的签名来源。 |
| `import-contracts.tsv` | S2c-r2 间接调用的 import 签名契约（310 个 PE import slot，10 列，表头含 PE/`.lst` sha256）；body emitter driver 的第 8 个位置参数。 |
| `indirect-overrides.tsv` | 间接分支站点（调用 / 间接尾跳 `jmp r32`·`jmp [mem]`）的显式签名覆盖（9 列 `call_ea ecx edx eax ebx esi edi stack_args note`）；`regenerate.sh` 的第 1 个位置参数，缺省即读本文件。 |
| `eh-runtime.tsv` | SEH/EH 运行时的显式 EA 冻结表（5 列 `EH ea class disposition note`，可选表头；`disposition = host_override \| not_generated`）。body emitter driver 的第 10 个位置参数（`-` = 不启用 EH plan）；`regenerate.sh` 固定传入本文件。Stage 5 已修正 `0x004EFB42` / `0x004EFB51` 备注并统一 `eh_forbidden_reached` fatal 标签。 |
| `v2/eh-owner-v2.tsv` · `v2/entries-v2.tsv` · `v2/ownership-v2.tsv` · `v2/shared-tail-chunk-v2.tsv` | 冻结的 entry/ownership **v2.1** schema 数据（`eh-owner-v2.tsv` 4 行 / `entries-v2.tsv` 14 列 5557 行，含 `origin` 与 `v2_insns` / `ownership-v2.tsv` 逐指令声明 owner / `shared-tail-chunk-v2.tsv` declared shared registry）；schema、枚举与不变量见 `v2/README.md`。`body_emit_gen` 已消费 `entries-v2.tsv` 的 `fence`（Stage 3）、v2.1 superset（Stage 3.5a/2.5/3.5b）与 `tail_target_ea`（Stage 4）。 |
| `v2/SHA256SUMS` · `v2/PROVENANCE.tsv` · `v2/README.md` | v2 数据表的哈希清单（按文件名字母序覆盖 4 张数据表）与来源记录（生成物，别手改）；校验命令：`ctest --test-dir apps/age-engine/out -R '^age-engine-entry-ownership-v2$' --output-on-failure`；读法与重建限制见 `v2/README.md`。 |

生成/来源：

- `groups.tsv` / `group-ranges.tsv` / `manual-overrides.tsv` 由 ABI 骨架阶段的数据脚本生成（`docs/05-redesign/2026-12-21-lift-body-codegen/abi-skeleton/build_groups.py`、`build_overrides.py`；脚本依赖本机 `.tmp` 的其他原始分析输入，**不是**入库后的自包含重建路径）。
- `import-contracts.tsv` 由 `apps/age-engine/scripts/build_import_contracts.py` 从仓库语料 PE + `.lst` 生成；脚本支持 `--selftest`、`--check`、`--stats`，默认输出到本目录。`--check` 要求 `.lst` 解压视图在位（`corpus/disasm/files/`）。

更新这些输入后应按需重跑 `apps/age-engine/scripts/regenerate.sh`：`apps/age-engine/generated/` 仍是默认本地输出路径，已加入 `.gitignore`、不再入库（22 件生成物需要时由脚本重新生成）。同时更新 `CTX.md` 与 `IMPLEMENTATION_STATUS.md` 的读数。
