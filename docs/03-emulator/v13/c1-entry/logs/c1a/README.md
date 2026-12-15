# C1a 日志说明

- `audit-1332.log`：control audit（当前 1,332 closure roots / 1,003 D roots 口径）；`audit-all.log`：全分量（8,331 components）audit。
- `analysis-tables.md` / `analyze-c1a.mjs`：从 audit 日志提取的表格与分析脚本（脚本包含已知回调 EA 清单，**不入产品代码**）。
- `baseline-out-aot.json`：改动前 `out/aot` 文件哈希清单；`golden-new.log` / `build-gen-final2.log`：默认输出与生成器构建读数。
- `probe-all.log` / `probe-sanity-1332.log` 与 T0 已入库日志字节相同，未重复入库；`golden_new.ll` / `unsupported.txt` 未入库。
- `../c1a-change-review/`：独立变更复审的最终状态、golden 与构建读数；`review-audit-1332.log` 与 `audit-1332.log` 字节相同，未重复入库。
