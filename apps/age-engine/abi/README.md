# age-engine 冻结 ABI 输入

本目录是 body emitter 与 group corpus guard 的**冻结输入**（此前是 `.tmp/age-abi-all/` 的本机输入，2026-12-21 随代码一起入库）。它们是数据，不是生成器状态；改代码不会自动改这些文件。

| 文件 | 内容 / 用法 |
|---|---|
| `groups.tsv` | 5,550 个函数组清单（`ea name kind static_insns parent owner`）；body emitter driver、`age_engine_group_corpus_guard`、`age_engine_body_skeleton_gen` 的组表输入。 |
| `group-ranges.tsv` | 组对应的 `RANGE`/`INSN` 字节与指令 sidecar；同上。 |
| `manual-overrides.tsv` | 人工 ABI 签名覆盖（handler 组与少量人工函数）；body ABI driver 的签名来源。 |
| `import-contracts.tsv` | S2c-r2 间接调用的 import 签名契约（310 个 PE import slot，10 列，表头含 PE/`.lst` sha256）；body emitter driver 的第 8 个位置参数。 |
| `indirect-overrides.tsv` | 间接分支站点（调用 / 间接尾跳 `jmp r32`·`jmp [mem]`）的显式签名覆盖（9 列 `call_ea ecx edx eax ebx esi edi stack_args note`）；`regenerate.sh` 的第 1 个位置参数，缺省即读本文件。 |
| `eh-runtime.tsv` | SEH/EH 运行时的显式 EA 冻结表（5 列 `EH ea class disposition note`，可选表头；`disposition = host_override \| not_generated`）。body emitter driver 的第 10 个位置参数（`-` = 不启用 EH plan）；`regenerate.sh` 固定传入本文件。 |
| `v2/entries-v2.tsv` · `v2/ownership-v2.tsv` · `v2/shared-tail-chunk-v2.tsv` | Stage 2 冻结的 entry/ownership v2 schema 数据（v1 全映射 12 列 / 逐指令声明的 owner / declared shared registry）；schema、枚举与不变量见 `v2/README.md`。**Stage 3 的 `body_emit_gen` 只消费 `entries-v2.fence`**（`entries-v2.tsv` 是 driver 的最后一个位置参数，必需）；`ownership-v2` 仍不是 body extent。 |
| `v2/SHA256SUMS` · `v2/PROVENANCE.tsv` · `v2/README.md` | v2 数据表的哈希清单（guard 只对 3 张数据表逐字节校验）与来源记录（生成物，别手改）；校验命令：`ctest --test-dir apps/age-engine/out -R '^age-engine-entry-ownership-v2$' --output-on-failure`；读法与重建限制见 `v2/README.md`。 |

生成/来源：

- `groups.tsv` / `group-ranges.tsv` / `manual-overrides.tsv` 由 ABI 骨架阶段的数据脚本生成（`docs/05-redesign/2026-12-21-lift-body-codegen/abi-skeleton/build_groups.py`、`build_overrides.py`；脚本依赖本机 `.tmp` 的其他原始分析输入，**不是**入库后的自包含重建路径）。
- `import-contracts.tsv` 由 `apps/age-engine/scripts/build_import_contracts.py` 从仓库语料 PE + `.lst` 生成；脚本支持 `--selftest`、`--check`、`--stats`，默认输出到本目录。`--check` 要求 `.lst` 解压视图在位（`corpus/disasm/files/`）。

更新这些输入后应按需重跑 `apps/age-engine/scripts/regenerate.sh`：`apps/age-engine/generated/` 仍是默认本地输出路径，已加入 `.gitignore`、不再入库（22 件生成物需要时由脚本重新生成）。同时更新 `CTX.md` 与 `IMPLEMENTATION_STATUS.md` 的读数。
