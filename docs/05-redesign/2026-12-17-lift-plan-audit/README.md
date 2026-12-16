# 2026-12-17 lift 方案审计附件（仅文档）

本目录是 [2026-12-17-lift-plan-audit.md](../2026-12-17-lift-plan-audit.md) 的详细报告附件，只保留**审计/验证文档**：

- `review-r1-plan.md`：方案设计评审（A/B 类清单）。
- `review-r2-eh-threads.md`：EH/SEH、线程/TLS、CRT/分配器核实。
- `review-r3-instructions.md`：指令形态清点（x87/SSE/MMX/COLLAPSED）。
- `review-r4-calls.md`：函数边界、调用/取址、shim/COM、跨模块。
- `prototype/<area>/REPORT.md`：5 个区域（system-lib、render-math-audio、io-control、eh-seh、threads-dynamic）的验证报告。

**没有入库**：原型的临时代码（`.cpp`/`.h`/构建脚本/一次性分析脚本）、编译产物（`*.exe`/`*.pdb`/`*.obj`）、
反汇编提取、运行日志、生成的 JSON/文本、宿主汇编（`*.s`）等产物。它们只是 2026-12-17 验证时的临时材料，
不属于需要长期保存的文档；报告中的脚本/输出路径与“复跑命令”是当时工作过程的记录，当前目录不承诺可直接复跑。

审计结论、已核读数、用户裁决与仍待确认项以审计正文为准；本目录只保存详细报告。
