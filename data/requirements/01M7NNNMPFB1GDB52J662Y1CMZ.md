# N1 · 雪景真 run 可达性：找到走到 202（Snow）的配方

- id: REQ-01M7NNNMPFB1GDB52J662Y1CMZ
- type: req
- status: open
- parent: REQ-01M7MNPGETP2CQJ3ACMCGEHKF5
- tags: [emulator-lift, d3d9, recipe]

## 一句话

找到一条能**真正走到 202（Snow）**的 run 配方（加载雪地图存档 + 推进），并用**派发块入口**的 `--until`
证明雪批已入队、位 21 0 次。

## 现状（2026-12-04 更新：**雪档已具备**）

- ★ **用户已提供雪景存档**：`SAVE18` —— 在 appdata 里
  （`<repo>/.appdata/Local/Eushully/天結いキャッスルマイスター/SAVE/SAVE18.DAT`，1,300,932 B；**不在** `saves/`）。
  载入后落在 `SC2060.BIN`（ADV 文本脚本，`show-text` 714 / `wait-for-input` 610、无 `mouse-callback`）；
  点击推进会播放/推进雪景场景。
- **无头入口已落地**：`repo:apps/emulator-lift/scripts/plugins/routes/scenario-save18-sc2060.ts`
  （`bootToTitle` → `loadSave(18)` → `SC2060` 8 拍点击 → 存活到 `SURVIVE_MS` 即 exit 0）。
  实测（2026-12-04 · win32 · `LIFT_AOT_CORE_DLL=ON`）：`plugin-exit @ 00498B60`、exit 0、frames=119、
  `table misses=0`。
- 2026-11-18 的旧结论（"当时四张存档到不了 202"）只对**当时那四张**成立；本档是新的输入面。
- ★ 2026-12-04 首次真跑到这条路径时暴露了一个 AOT 崩点（`EA 00479050`，派发表缺目标），已修：
  `REQ-01M8YJG6PJ2CQFGMPVVFP6ZXBS` —— 现在同一 route 能活过点击。
- 静态取证（2026-11-18，仍有效）：202 唯一创建点 `0x418340`（`Set3DEffectSnow`）；唯一脚本上游 = opcode
  `0x326`（handler `0x426E10`），`i326` 全库只出现一次（`SETWEATHER.BIN:39`）且被 `global-int 4fdb == 2` 门控；
  雪是**地图数据驱动**（`SETL2DMOC` 的 `i341` / `i345`），不是剧情脚本驱动。

## 下一步（雪档已在手）

1. 用现成 route 起 run（命令形态见 route 文件头 / `docs/03-emulator/scripts/` 同形配方）。
2. `--until 0x418340`（首次创建 202）；再 `--until 0x004B56D0`（`Snow::Render` / `SetMatrix("Proj")`）。
3. 记录位 21 / `skipped_draws` / 截图；落 tracked recipe。
4. 若 202 仍未创建：按 `SETL2DMOC` 的 `i341` 天气列与当前地图 id 对齐（agent 可绕的那部分）。

## 判据

- 一条 recipe 跑到 202 的 draw（停止点 / 计数证据）；位 21 `kUnGpuVertexW` **0 次**、`skipped_draws` 不增。
- 雪在截图里可见；若不可见，给具名原因（被谁拒 / 哪一帧 / 什么条件没满足），⛔ 不写"应该能看到"。
- 读数进 `repo:docs/03-emulator/gpu-perspective.md`；不进默认门禁。

## 未做

- ⛔ 不实现 202 / B 的代码；⛔ 不改 caps / 守卫。
- 若需要特定地图，写清前置；不把"需要更多点击"当失败。
- route 的 8 拍点击节奏是**实测**（前 7 拍被"跳过文字"吞掉）；换存档 / 换脚本要重新取证，⛔ 不要当通用常量。
