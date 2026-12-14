# 全闭包 rollout（M1–M6 绿；闭包不切碎到 1,332 根；D-ABI 墙钟收益未证、结构已不高于 OFF）

- id: REQ-01M9SFTCFTD7TTQQNJTBSMFPAT
- type: req
- status: done
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- done_reason: M1–M6 全绿；闭包随后不切碎到 1,332 根（REQ-01M9TDEF…）；结构上 table lookups 已低于 OFF；墙钟 A/B 因高负载无结论 ⇒ 收益问题转入父单/后续单，不在本单继续。
- tags: [emulator-lift, aot, closure]

## 收什么

把「全闭包」在 v13 之后重测（M1–M6，三态读数），并回答"D-ABI 到底有没有收益"。⛔ 不按 EA 前缀二分（第 11 轮已判"非单调"）。

## 里程碑（全部 ✅，2026-12-14）

| 步 | 判据 | 现状 |
|---|---|---|
| M1 生成 | `--split 1` + `--proto-dabi-file` + skip 探测 | ✅（旧 3,376 根；后不切碎 → 1,332 根） |
| M2 编译 | `clang -c -O2 -flto` | ✅ |
| M3 跑 | boot-240 三态 oracle（ON 与 OFF） | ✅ |
| M4 归因 | 两条根因修掉 | ✅ `320ea479`（rep 快路径 9 槽）/ `ad3934f7`（根块 phi） |
| M5 具名 route | SAVE10（⛔ 只作指纹） | ✅ 旧 3,376 根时期：并集 `0x4B92F0` ⇒ `sync-call=42 ok=42 stop=0` |
| M6 形状 | 三个旧符号 0/0/0 · seam define 1 | ✅ |

## 读数（macOS arm64 · RelWithDebInfo · boot-240 · 全新 appdata）

- 旧 3,376 根：`specialized=2635 skipped=741`；ON `.ll` 189,558,913 B（+35.8%）/ dylib 27,040,728 B（+16.3%）/ build 116 s；
  OFF `.ll` 139,590,820 B / dylib 23,247,832 B / build 78 s。
- 不切碎之后（1,332 根）：`specialized=714 skipped=618`；ON `table lookups` 1,749,554；OFF 单跑 1,832,237。
- 当前（`c337331a` A + `bb8de21a` B 之后）：`specialized=797 skipped=535 of 1332`；`table lookups` ≈1,750,948（高负载下 ±~1k）。
- 每轮指纹：`stop_ea=00498AE4` / frames 240 / arena `108595152/108595152/21` / `table misses=0`。
- ⚠ `split=8` 全闭包不可用（`REQ-01M9SCS8AKZ550C33N1R0FNG90`）⇒ 里程碑用 `split=1`。

## 收益（A/B 10 对交错，boot-240；⚠ 本机 <5% 不可分辨）

- 旧 3,376 根：OFF 2.456 s vs ON 2.5285 s（+2.95%，逐对 6/10 ON 更慢）⇒ 不可分辨。
- **D→U 真调用**（`8b1723a3`）之后：OFF 3.9365 s vs ON 3.6630 s（中位 ON 快 6.95%；逐对差中位 2.73%；7/10 OFF 更慢），
  但测时 load 105–136 ⇒ **无结论**（`.tmp/measure2/report.md`）。
- 结构：`table lookups` 3.89M（D→U 前）→ 3.40M（D→U）→ 2.45M（尾转 S3）→ **1.75M**（不切碎）vs OFF 2.24M（旧）/1.83M（新）。
- ⇒ **墙钟收益未证**（须静默窗口重测）；结构上已不高于 OFF。⛔ `insns` 不作判据。

## 收尾（2026-12-14）

- 后续单：`REQ-01M9TDEF4TFXSVFTRVEMNKVMTM`（闭包不切碎，done）· `REQ-01M9TFPYF0ES3MT2QVAFP43GHA`（回调 EA 的 D-ABI 入口面，open）·
  `REQ-01M9SD822EK0PFE2X08YWET57S`（12 处回调迁移，blocked）。
- 未决：D-ABI 默认开 / gate `9edc7aef` 去留；A/B 静默重测。
- 工作稿入库：`docs/03-emulator/v13/`（设计 / 审计 / 读数 / 守卫变异红）。
