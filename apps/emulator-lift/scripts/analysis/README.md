# analysis/ —— 一次性分析工具的**归档**（不是最终工具）

> ★ 这里只有**一个压缩包 + 说明**。解包后是一批 2026-12-01 那一轮 GPR / `%st` / S7 性能工作
> 用过的**只读**分析脚本，用来把 `docs/03-emulator/aot-gpr-ssa-evaluation.md` 里的读数复现出来。
> ⛔ 它们是**临时件**：没有守卫、没有 CLI 契约、路径是硬编码的（已改成仓库相对），
> ⛔ 不进 `pnpm test` / `pnpm verify` / CMake，也⛔ 不要拿它们当产品工具。

## 怎么用

```bash
cd apps/emulator-lift/scripts/analysis
mkdir -p /tmp/aot-an && tar xzf aot-gpr-analysis-2026-12.tar.gz -C /tmp/aot-an
cd /tmp/aot-an/aot-gpr-analysis
python3 ir_census.py          # 静态 IR 普查（%st 访问 / 出口分类 / 逐 component / 边级 / live_in 模型）
python3 native_census.py      # native 侧（__text / 指令 / [x19] 槽）—— 先用 llvm-objdump 生成 native.txt
python3 region_census.py      # 单入口 region 聚合（支配子树）与 region 内 SSA 上界
python3 analyze.py            # 逐入口 live_in 分布（单元根 / call-resume / 其它）
sh run-gen.sh                 # 重新生成一份去掉 --quiet 的 8 分片 IR（拿 [S7 downgrade] 归因）
python3 verify_diff.py        # 两份 8 分片 .ll 的规范化 diff（只允许少 %st 行）
python3 collect.py logs/*.log # 动态日志抓数（wall / iter / insns / frames / arena / misses）
```

输入默认指向 `apps/emulator-lift/out/aot`（构建树生成物）；输出默认落 `apps/emulator-lift/out/analysis/`。

## 它们各自支撑哪份文档

| 脚本 | 读数去处 |
|---|---|
| `ir_census.py` / `native_census.py` | `docs/03-emulator/aot-gpr-ssa-evaluation.md` §2 |
| `collect.py` | 同文档 §3/§4（动态基线、墙钟可行性） |
| `analyze.py` / `livein.py` / `irlib.py` | 同文档 §8（call/ret 边界上限） |
| `run-gen.sh` / `parse_ir.py` / `join.py` | 同文档 §7（派发构成与 S7 传染） |
| `region_census.py` | `docs/03-emulator/aot-region-ssa-design.md` §5（Gate 与桶） |
| `verify_diff.py` | 同上 §3（字节差矩阵） |

## 边界

- ⛔ 不修它们、不把它们变成门禁；发现口径要改，改**文档**里的口径描述。
- 归档是一次性的：下一次同类工作应该**新写**（或新归档一个日期包），⛔ 不要在包里打补丁。
