# U2 日志说明

- `red-*`：先在旧生产者上跑新增 `sync-call` 用例的预期红；`green-*`：实现后绿（`322 checks, 0 failures`）。
- `off-build-gdi.log` / `off-ctest-sync-call-gdi.log`：OFF/弱 seam 的旧 `GuestCallStack` fallback 回归（`sync-call` + `gdi` 2/2）。
- `on-configure.log` / `on-build-aot-generated-cli.log` / `on-boot240.log` / `on-save10-excerpt.txt`：ON/split=8 的生成与运行期读数（boot `sync-call=18/18/0`、SAVE10 `60/60/0`）。
- `off-configure.log` / `off-cli.log` / `off-verify-split.log` / `off-aot-split.txt`：收尾恢复 OFF/split=8。
- `change-review/`：独立复审的基线/变异红/还原绿日志与 `mutation-proofs.txt`；`gdi32_font.cpp.orig` 是复审时的临时备份，未入库。
- 完整 SAVE10 日志（约 8.6 MB）与 ON 的 8 份 `lift_aot.part*.ll` 未入库。
