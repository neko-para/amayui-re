# flush-dist：rasterFlush 相对 Present 的时间/位置分布（HEAD 临时插桩）

- 日期/平台：2026-12-11 · macOS arm64 · HEAD `ea0107a2` · RelWithDebInfo（`cmake --build --preset macos-arm64`）
- 读法：`LIFT_FLUSH_DIST=1` 门控（只改 `src/win32-obj/d3d9_gpu.cpp`，测完 `git restore`）。
  `present_t` = `directPresent` 入口；`frame_start` = 上一次 `directPresent` 入口；
  `pos = (flush_t-frame_start)/(present_t-frame_start)`；`flush_end_pos = pos + flush_dur/frame_ms`。
- 命令（cwd = `apps/emulator-lift`；appdata 每次从 `.tmp/ab/appdata-pristine` 复制；**无** `--profile` / `LIFT_RENDER_PROF`）：
  `LIFT_FLUSH_DIST=1 ./out/amayui-cli --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE --game-dir ../../links/install --appdata <priv> --present window --present-hidden --skip-logo --audio off --time-limit 60 --max-frames 400 --log-level warn --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud`
- 原始 stderr：`flush-dist/run1.err`（503 KB）· `run2.err`（505 KB）；解析 `flush-dist/analyze.py` → `analysis.json`。

## 样本

| | run1 | run2 |
|---|---|---|
| 帧数 / 停因 | 397 / 跑满 8 s 窗口（plugin `survived`，exit 0） | 400 / `--max-frames` 截断 |
| 到 FIELD / click 帧 | 216 / 216 | 219 / 219 |
| frame_ms 中位 / p90 / max | 16.8 / 50.6 / 817.7 | 16.7 / 50.6 / 794.3 |
| 每帧 flush 总数 | 3（392/397 帧；2 空 + 1 非空） | 3（395/400 帧） |
| 每帧非空 flush 数 中位 / mean / max | 1 / 1.01 / 2 | 1 / 1.01 / 2 |
| 非空 flush 记录（全 run / field） | 399 / 182 | 402 / 182 |

尖峰口径：`frame_ms > 100 ms` 的 3 帧/run（frame 0、loader 尖峰 ~216–220、过渡 ~249–251）不进 “steady”；
`field` = click 帧及之后（含 loader 尖峰那一帧；它 1-draw 的 flush 是全场唯一 `end_pos < 0.9` 的点）。
field 的大 flush：`uploads=0`、`clear=1`（颜色 clear 由它落地），即它就是 Present 前那一次真正的绘制提交。

## field 窗口（click 之后，两次 run 一致）

| 指标 | run1 | run2 |
|---|---|---|
| 非空 flush 数 | 182 | 182 |
| entry pos p10/p25/中位/p75/p90/max | .475/.563/.735/.740/.746/.979 | .478/.524/.732/.740/.745/.977 |
| entry pos ≥0.9 的记录占比 | 0.5% | 0.5% |
| delta_ms（flush 入口→present）中位 / p90 | 13.08 / 13.88 | 13.04 / 13.88 |
| flush 自身耗时中位 / p90 / max | 11.59 / 12.08 / 15.38 | 11.56 / 12.08 / 15.91 |
| **flush_end_pos p10 / 中位 / p90** | .935 / **.970** / .973 | .938 / **.969** / .972 |
| **flush_end_pos ≥0.9 占比** | **98.9%** | **99.5%** |
| draws 加权 entry pos（wq50 / wq90） | .680（.735 / .746） | .678（.732 / .745） |
| draws ≥0.7/0.8/0.9（按 entry pos） | 75.8 / 2.6 / 0.5% | 75.3 / 2.6 / 0.5% |
| 每帧 “draws 最多 flush” 占该帧 draws 中位 | 1.000（100%） | 1.000 |
| 该 flush 的 entry pos p25 / 中位 / p75 | .614 / .735 / .741 | .527 / .732 / .740 |

bucket（field，0–10%…90–100%）记录数：run1 `[0,0,0,1,38,7,2,129,4,1]` · run2 `[0,0,0,1,38,10,0,128,4,1]`；
draws：run1 `[0,0,0,1,21063,3777,842,77855,2231,532]` · run2 `[0,0,0,1,21104,5117,0,77253,2231,532]`。
两簇 = 快帧（~24 ms，entry 中位 .48）与慢帧（~50 ms，entry 中位 .74）；两者 flush 自身都 ~10.7–11.7 ms
⇒ **end_pos 都 ~0.94–0.97**（快帧的 entry pos 低只是分母短，不是提交更早）。

## rasterPrepare / 换 target（两次 run 一致）

- 全 run：`rasterPrepare` 146,347 / 146,542 次；`same_target` early-return **99.997%**；
  `target_changed` 仅 **4 次**（frame 0 两次 + loader 尖峰帧两次）。field 每帧 prep 中位 **604**（= 每批一次，全同 target）。
- steady field：**0 次** target_changed。非空 flush 的“下一次 target_changed”：全 run 只有 **2 条（0.5%）**，
  都在启动/loader；field 无。⇒ HEAD 路径上队列**不会**在每批之后被换 target 排空；它累积到 Present 的那一次 flush。

## 结论（明确）

**集中，不散布**。field 每帧只有 **1 个非空 `rasterFlush`**，它包含该帧 **100% 的 draws**；另外 2 个 flush 是空的（零提交）。
该 flush 入口在帧的中后段（entry pos 中位 .73），但它自身耗时中位 **11.6 ms**（≈帧的 23%），
所以**提交（flush 末尾）落在 pos 中位 .97、≥0.9 占 99%**——即最后 3–4%。
⇒ 若新模式只“在每个非空 rasterFlush 组边界 commit”，它每帧仍只有 **1 个**提交点；即使把交接点从 flush **末尾**前移到 flush **入口**，入口到 Present 的中位窗口 13.08 ms 里 flush 自身占 11.59 ms，**可重叠余量中位只有 ≈1.5 ms（≈6% 帧，快帧更小）**，且这 11.6 ms 含 acquire/submit/GPU 等待、worker 未必能全接走（旧 pipeline A/B 实测只收回 0.3 ms / 1.19%）。
⇒ **帧内增量提交没有可预见的 ≥5% 稳定重叠空间**。`rasterPrepare` 的 604 次/帧也帮不上（99.997% 同 target early-return，
steady field 0 次换 target），旧 H4 的“每批 Commit+Wait”在 HEAD 上不成立。

读数不是断言。`flush_dur` = flush 自身墙钟（入口→队列清空/返回前，含 encode + submit + 清理）；
`present_t` 取 `directPresent` 入口（其后的 swapchain acquire/submit 不在 delta 里，真实提交只会更靠近帧尾）。
