# 🐞S2 alchemy-helper 可能停在引擎默认子页（三条留手分支都不写 guest；用户报「跳错子页」不可复现）

- id: REQ-01M9SM3B81NR5XQC1DGMCH3WAM
- type: bug
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- repro: apps/emulator-lift/scripts/plugins/alchemy-helper.ts#PHASE_MISS
- severity: S2
- tags: [emulator-lift, plugins, alchemy]

## 症状（2026-12-14 · 用户 `out-user` 运行，带 `alchemy-helper` + `--cursor-warp`）

用户报「`alchemy-helper` 跳转错位（跳到了错误的子页面）」，**不可复现**；同一次运行后面出现
`decode-error @ 0x00419261`（已单列 `REQ-01M9SM2SSDV0NQ6P1ATPB3M01K`）。

## 已核事实（2026-12-14 只读审计，`.tmp/alch-nav/plan.md`）

- 插件到子页**只有两条物理路径**：`scriptlet`（`callScript INFO` + 3 个 `callGuest`）与 `input.move/click`；
  **没有**"直接改脚本位置"。四道 `ctx.at` 门（ALCHEMY `0xE14`/`0xD50`、INFO `0x684`、INFOIT `0x62C`）全是**屏级门**，
  子页判别靠门内读数。
- **三条"留手"分支都不写 guest** ⇒ 停在引擎默认 tab（看起来就像"跳到了错误子页"）：
  ① `PHASE_MISS`（`alchemy-helper.ts`）；② `INFOIT` 早于 `INFO` 的点击（stray up）；③ `off ∉ [0, a446)` 时不点。
- 引擎侧一条**未证**的覆盖路径：`local 0x7DD == 2` ⇒ `label_0000033C` ⇒ `0x2288` 重打表且 `a44c = 0`，
  会把插件刚写的 tab 冲掉（`INFOIT.BIN.txt`；`docs/03-emulator/scripts/INFOIT.md` §待核 8 记"未证"）。
- **插件日志全局 100 行上限**（`plugin_host.h` 的 `kLogLineLimit`）⇒ 长会话关键行会被吃掉，
  **"没看到某跳日志"不能推断"没发生"**。
- `Intent` **不带 script/pos** ⇒ 注入 click 落在"下一个 guest 读点"；换屏后会点到新屏同一坐标，
  插件只拿到 `applied=false`，**无法知道自己落在哪**。
- 用户 argv 开着 `--cursor-warp`：真人 motion 会反写虚拟光标 ⇒ 注入 move→按下之间用户动鼠标就能换掉 hover 行。

## 与 `decode-error` 的关系

静态证据不足 ⇒ **按两条独立问题处理**：`sub_419260` 不是"切页回调"，它是脚本 VM `opcode 0x96` 的 handler，
而 941 份脚本视图里 `i96` **0 次** ⇒ 正常脚本流走不到它。唯一可能的共同根因是"内存/VM 状态被写坏"这一层，
不是同一条代码路径。**定序方法**：短会话 + `> log 2>&1` 合并流（插件日志走 stderr、`stop :` 走 stdout，
分开重定向就没有共同时钟），看"错位"与 stop 谁先。

## 复现计划（⛔ 不改插件/产品代码）

1. **关掉 `--cursor-warp`** 再跑同一路径（最便宜的负对照）；
2. 短会话 + `2>&1 | tee log`，按"缺哪一跳日志"定位到上面三条分支；
3. 若停在默认 tab ⇒ 读 `local 0x7DD` 与 `a44c`（`--until` / `emu-ctl sample`，需 instrumented `out/`）；
4. 若要钉"注入点击落在哪"，需要宿主侧落地归因或负对照（`Intent` 不带 script/pos 是已知缺口）。

## 判据（收口）

拿一次**可复现**的"错子页"读数，指向上面三条分支之一（或 `0x7DD` 覆盖路径），并且改完后同路径稳定落在
正确子页；⛔ 不接受"再跑一次对了" 当收口。

## 未做

- 没有复现（用户侧不可复现；本轮只读，未跑）。
- 三条分支的**触发条件**在什么存档/进度下成立：未取证。
- 没有守卫（插件行为的守卫面今天不存在；先要能复现）。
