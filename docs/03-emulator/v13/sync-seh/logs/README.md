# sync-SEH 日志说明

- `impl/`：实现趟日志。`red-head-*` 为真实 HEAD 行为红；`green-*` 为修复后绿；`mut*` 为定向变异红与恢复；`on-*` 为 ON/split=8（boot-240 / SAVE10 指纹，`raise=0`）；`off-*` 为 OFF/split=8 收尾与复测；`followup-comment-*` 为过期注释修复后的快速复测。
- `change-review/`：独立变更复审日志、变异计划/还原哈希、补丁副本与聚焦测试读数。
- `on-save10-excerpt.txt` 是 SAVE10 关键行摘录；完整 8.6 MB 日志未入库。
- `wip-product.patch`（实现者临时反向补丁）未入库。
