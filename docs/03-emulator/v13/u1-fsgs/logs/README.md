# U1 日志说明

- `on-*.log` / `postcap-*.log` / `off-*.log`：实现与验证趟的原始日志；`on-` 是 ON/split=8，`postcap-` 是提高固定上限后的重建/重验，`off-` 是收尾还原 OFF/split=8。
- `on-aot-split.txt`：ON 的 split 清单（`max-bytes=21376838`）；`off-aot-split.txt`：OFF 收尾清单。
- `on-save10-excerpt.txt`：SAVE10 只入关键行（完整日志 8.6 MB，未入库）。
- `fsgs_dabi.ll`：`proto-fsgs-lifted` 合成 PE 的生成 IR；`ir-45EAC0-snippet.txt`：真实 ON 产物中 `0x45EAC0` D 体的两级取址片段。
- `change-review/`：独立变更复审的基线、变异红与还原绿日志；`lift_gen_emit.cpp.orig` 是复审时的临时备份，未入库。
- 真实 ON 的 8 份 `lift_aot.part*.ll`（约 170 MB）未入库；需要时用 ON 配置重新生成。
