# REIGN 建筑移动 / 放置的单帧 ~1.5 s 卡顿（profile 归因）

> 目的：把用户报的「进入移动」与「放置下来」两处卡顿落成**可复跑的控制层路径 + 逐帧读数**，
> 回答"钱花在 guest 还是 shim"。
> ⚠ 下面全是**当时的**读数（命令 + 日期 + 二进制 sha + 档），⛔ 不是"现在有多快"的断言；
> profile 读数不进任何判据（`AGENTS.md` §12.5）。同类基准：`perf-fellow-switch.md`。

## 0. 快照（先冻结二进制，再谈读数）

| 项 | 值（2026-11-29） |
|---|---|
| 执行源 | `apps/emulator-lift/out/emulator-lift-aot.exe`（RelWithDebInfo / clang-cl / win32 x64）· `sha256` `8377ECED4CAB19CFC29E8A1B2A06C662EEE4E382F01EFFF4DC30D61575D3C80F` |
| 档位 | `--present window --present-hidden --skip-logo --audio off` · `--profile --profile-slow-frames 1000` · `--control-root` |
| 并发现场 | ★ 读数期间用户自己的体验实例（`out-user`，pid 35932，`--user-run`）在跑 ⇒ **墙钟非独占**；`insns` 与 shim 份额仍可用，绝对 ms 只当量级（同一轮控制层读数 1.32 s，本表 1.47 s，差 ~11%，`insns` 差 <0.1%） |
| 读数文件 | `.tmp/reign-move/run.log`（控制层驱动；gitignored） |

## 1. 路径与坐标（用户 2026-11-29，1280×720 参考系）

| # | 动作 | 坐标 | 读数 / 说明 |
|---|---|---|---|
| ① | 载入 `saves/SAVE17.DAT` | 槽 17 = 页 1 / 行 7 | 落 `REIGN.BIN`（目录 / 地图屏） |
| ② | 进入「配置&移動」模式 | **(1200,600)** | 坐标真源 = `apps/emulator-lift/scripts/plugins/lib/scene/REIGN.ts` 的 `configMove` |
| ③ | 选地图上的建筑 | (190,320) | 弹 `PLANTMENU.BIN`（移動 / 保管 / キャンセル） |
| ④ | 「移動」 | (160,210) | ★ **动态菜单位置**：跟着建筑出现，用户明确不记录 ⇒ 不进 `lib/scene/` |
| ⑤ | 放下 | (240,360) | 建筑落到该点 |

- 模式入口另有一帧 **139.6 ms / 32.6 M insns**（控制层那轮 `n=1470`；shim 只 28.5 ms ⇒ guest 计算）
  —— 比 ④⑤ 小一个量级，但同一族。
- 建筑菜单打开期间不是"一帧卡"：控制层那轮 `n=1617..1676` 约 60 帧、均值 ~41 ms（菜单自己重绘）。

## 2. 怎么跑（逐字）

★ **为什么用控制层**：插件路由能载入 SAVE17、进入配置&移动、并等到 `PLANTMENU.BIN`；但把
④⑤ 一次排队后实测**没有产生 1.3 s 帧**（run4/5/7；两条 click 被吞，具体注入原因此页未取证）。
逐步 `pause` → `click` → `resume` 的控制层 4/4 复现 ⇒ 用它当驱动面。
⚠ 这**不是**宿主 native 阻塞，也不是"guest 在轮询 AsyncKeyState"；循环本身见 §2.1。

```powershell
# 0) 私有 appdata（⛔ 不就地写 saves/；SAVE17 已入库）
$root='E:\Projects\amayui-re'; $dst="$root\.tmp\reign-move\appdata"
$game="$dst\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Path $game -Force | Out-Null
Copy-Item "$root\saves\SAVE*.DAT","$root\saves\SAVE*.STH","$root\saves\SAVE.DAT","$root\saves\RT.DAT" -Destination $game

# 1) 带控制层 + profile 的实例（cwd = apps/emulator-lift）
./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE `
  --game-dir ../../links/install --appdata ../../.tmp/reign-move/appdata `
  --present window --present-hidden --skip-logo --audio off --time-limit 120 `
  --control-root ../../.tmp/reign-move/ctl `
  --control-idle-timeout 1800 --control-orphan-timeout 1800 `
  --log-level warn --profile --profile-slow-frames 1000 > ../../.tmp/reign-move/run.log 2>&1

# 2) 另一终端（仓根）：驱动 ①–⑤，打印 timeline，最后 quit
node apps/emulator-lift/scripts/reign-move-profile.mjs --control-root .tmp/reign-move/ctl
```

- `--profile-slow-frames 1000` 是**刻意抬高**的阈值：默认 32 帧上限会被启动 / 读档帧占满，
  1.3 s 的动作帧根本进不了表（实测 `--profile-slow-frames 100` 时表尾只剩 `n=1` 和读档帧）。
- 工具会读 `lib/scene/REIGN.ts` 的 `configMove`（⛔ 不在工具里复写一份 1200,600）；
  ④ 的 (160,210) 是本次建筑的实际菜单项位置，**不是**场景常量。
- 判据 = `TIMELINE ... "done":true` + 日志里出现 `slow-frame: n=… wall_ms≈1.4 s`（见 §3）。
  `control: quit` 是工具收尾，不是失败。

### 2.1 这个"循环"到底是什么（不是宿主 native，也不是 AsyncKeyState 轮询）

- **是 guest x86 代码，而且不是"忙等"**（2026-11-30 更正）：这一帧是 `COUNTLINK.BIN` 的一整段嵌套循环——
  主循环 `sub_412290` 跑了 **954,209 回合 = 954,209 条脚本 opcode**（每回合 1 条，`[engine+0xAAB44]==0` 路径），
  280,855,910 insns / 954,209 = **294.33 insns/回合**。每回合 1 次取时（`0x412496`）、
  每 3 回合 1 次 `PeekMessageA`（掩码 4 ⇒ 318,068 次）、13.4 次派发。
  ⇒ 这是**确定性工作循环**，不是等时间：两次独立运行 `insns` 逐位相同，墙钟差 11% 也不变。
- **出口是确定性的**：`COUNTLINK.BIN` 的 `exit`（pos `0x14BC`），上界全是常量（38×38 格、`0x1e`=30 槽等），
  唯一变量是脚本全局 `0x70154A`；**没有墙钟 deadline**，60 s 看门狗 `0x41241F` 未触发。
- `presents=1`：COUNTLINK 窗口 `frames=0`、无 `Present`/`Sleep`；回到 REIGN 的 yield 才 Present 一次。
- **不是 `GetAsyncKeyState` 轮询**：`GetAsyncKeyState` 的调用点在输入采样器
  `poll-input (0x101) → sub_419CC0 → sub_478090 → sub_477130 / sub_477280`（EA 见
  `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`）。本帧 shim 总调用 1,274,537，其中
  `timeGetTime` 954,209 + `PeekMessageA` 318,068；余下 ~2,260 次才轮到 `GetAsyncKeyState` /
  `Present` / `Clear` 等 ⇒ 它不是热路径，也不是"AsyncKeyState 被轮询 95 万次"。
- **不是宿主 native 循环**：宿主没有阻塞；是 guest 主循环一直占着执行器。上一版文档写的
  "阻塞式 native 循环"是措辞错误，已改。
- **插件泵并没有被"冻住"**：`PeekMessageA` 会走 `input::deliverQueue` →
  `PluginHost::onReadPoint`（`shims/user32_window.cpp:572`），所以这一帧有 31.8 万次泵回合；
  run4/5/7 失败的是**排队的两条 click 没落地**（注入时序 / 菜单命中未取证），不是泵死锁。

## 3. 读数

timeline（本表这一轮；帧号是 `present` 计数）：

| 标记 | 帧 | 脚本 | pos |
|---|---:|---|---|
| reign | 1388 | `REIGN.BIN` | `0xEF04` |
| config-move-clicked | 1540 | `REIGN.BIN` | `0xEF04` |
| building-clicked | 1600 | `PLANTMENU.BIN` | `0x022C` |
| move-clicked | 1723 | `REIGN.BIN` | `0x1FF8` |
| place-clicked | 1874 | `REIGN.BIN` | `0x2030` |

★ 标记帧是"click + 等待"**之后**的采样 ⇒ 实际 click 在**上一个标记帧**：move 点 1600、place 点 1723；
卡顿帧是紧随其后的 1604 / 1726。

### 3.1 两个卡顿帧

| 动作 | 帧 | `wall_ms` | `insns` | `shim_ms`（占比） | `timeGetTime` | `PeekMessageA` | guest（wall−shim） |
|---|---:|---:|---:|---:|---|---|---:|
| ④ 進入移動 | **1604** | 1470.3 | **280.86 M** | 358.2（24.4%） | 243.2 ms / 954,209 | 105.1 ms / 318,068 | 1112.2 ms（75.6%） |
| ⑤ 放置 | **1726** | 1466.9 | **310.50 M** | 350.3（23.9%） | 236.7 ms / 952,786 | 101.0 ms / 317,261 | 1116.6 ms（76.1%） |

- 两帧的 insns 在两次独立运行里几乎逐位相同（控制层那轮 280.86 M / 310.52 M；本工具 280.86 M / 310.50 M）
  ⇒ 这是**确定性的 guest 计算量**，不是墙钟抖动。
- 每帧 `timeGetTime` ≈ 95 万次、`PeekMessageA` ≈ 31.8 万次 ⇒ 一帧里 guest 在跑一个
  **~95 万回合的忙等循环**（每次取时 ≈0.25 µs、每次 Peek ≈0.32 µs）；这一族开销 = 24% 墙钟。
- 其余 shim 全 < 1.5 ms（`Present` 6.5 / 6.6 ms 已含在 shim 内）⇒ **不是某个慢 API**。
- 75% 是 guest 指令（`lift + boundary`）：`insns / wall` ≈ 191 M/s / 212 M/s，与 FELLOW 切换帧
  （433 M / ~1.0 s）同量级但少 ~1/3。

### 3.2 与 FELLOW 切换的关系

| | FELLOW 切立绘（`perf-fellow-switch.md`） | 本页（REIGN 移动 / 放置） |
|---|---|---|
| 形状 | 单帧 ~1.0 s | 单帧 ~1.47 s |
| `insns` | 433–437 M | 281 M / 311 M |
| `lift + boundary` | 56–61% | ~75%（反推） |
| 忙等 shim | 26 点（`PeekMessageA` 0.9 µs/次 + `timeGetTime` 0.26 µs/次） | 24 点（0.32 / 0.25 µs/次） |
| 结论 | 真机也卡、不修 | 真机也卡（用户口述）⇒ 只归因，未修 |

⇒ 同族：**不是 shim 缺陷、也不是我们造出来的卡顿**；可省的是模拟器税（shim 入口/出口 + 派发边界）。

### 3.3 修后读数（2026-11-30，AOT 边界税）

判据与复现见 `call-sites-iat.md`；墙钟都是同二进制 A/B、非独占机器，只作量级：

| 步 | 改动 | 读数 |
|---|---|---|
| M1 `5e92fb3` | `call [IAT槽]` 生成期直呼 | 静态站点 1,783；本帧热站点是 `call ebx` ⇒ 覆盖 0 |
| M2′ `aca7cf4` | `timeGetTime` 的 trampoline 内快路径 | 同档 **1314.4 → 1202.7 ms（−8.5%）**；`clock_fast` 整跑 14,822,508 == `timeGetTime` 调用数 |
| M4 `06f6733` | `PeekMessageA` 直呼快路径 | 每帧 **−13~22 ms**（不是设计单估的 66–76） |

⇒ 单帧 1.40 s → **~1.20 s**。剩余大头是 guest call/ret 的回派发税（E2，估 144–165 ms）与
`timeGetTime` 的 `call reg` 识别（估 25 ms）。

★ 2026-12-01 更正：上面两条都已落地或**证伪** —— `call reg` 的 ClockMs 直呼已入树（`f202ffb`）；
E2 的字面做法（`lift_dyn` 改非尾调用）**收益为 0**，重定义版 X（运行期 ESP 守卫）实测只降 0.081%
并已回滚（`19bb8f4` / `dca7cc3`）。链尾归因与后续见 `REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z`。

### 3.4 复测（2026-12-01，call-reg 直呼 + PeekDirect 之后）

`f202ffb`（`call reg` 的 ClockMs 三站直呼）与 `6d3374d`（PeekMessageA 绝对槽直呼）入树后，
本机（win32 / RelWithDebInfo / `out/` / `EB5D81C190871997C1A9BCE10F5B2454E02A9C7E6D812BE656FEC55B4C0689AF`）
两轮独立 run（同一脚本、同一 appdata，`--profile --profile-slow-frames 1000`）：

| 动作 | 帧 | `wall_ms` | `insns` | `shim_ms` | `shim_calls` |
|---|---:|---:|---:|---:|---:|
| ④ 移動 | 1611 / 2370 | **1026.4 / 1036.8** | 280,855,891 / 280,855,779 | 11.2 / 9.0 | 2,263 / 2,263 |
| ⑤ 放置 | 1762 / 2518 | **1151.1 / 1078.5** | 310,134,615 / 310,231,681 | 17.4 / 13.1 | 4,960 / 5,212 |

- `insns` 与 11-29 基线（280.86 M / 310.50 M）逐位同量级 ⇒ **guest 计算量没变**，变的是边界税。
- `shim_calls` 1,274,537 → **~2.3–5.2 千**（Clock 954,209 + Peek 318,068 已不进 trampoline）；
  `shim_ms` 358/350 → **9–17 ms**（其中含 `frame-ms` 口径的仪器位移：直呼段不再计入该帧的 shim 分桶，
  ⛔ 不要把它当成"省了 340 ms"）。
- 每 guest 指令：④ 3.66–3.69 ns、⑤ 3.48–3.71 ns（native 同一动作 ≈250 ms ⇒ 0.8 ns/指令）。
- ⚠ 读数期间用户自己的 `--user-run` 实例在跑 ⇒ 墙钟非独占（同一帧两轮差 6.7%）；`insns` 稳定。

## 4. 归因口径（三条容易读错的）

1. **`frame-ms` 的 `t_ms` 是"自进程启动"的墙钟**（Windows `GetProcessTimes`）；`Pause/Resume`
   会让相邻两帧的差变大 ⇒ 控制层每步的**第一帧**是暂停缝，⛔ 不要把它当卡顿帧
   （本表已按"click 之后的下一帧"取，`n=1617/1677/1809` 那类 ~450 ms 是暂停缝）。
2. **`slow-frame` 的 `shim_ms` 只含主线程 shim**；音频 feeder 不计。这里的 `timeGetTime` /
   `PeekMessageA` 是 guest 自己调的忙等，不是宿主在等。
3. **`insns` 才是稳定指纹**；墙钟受用户同时跑 `out-user` 影响 ~10%（1.32 s vs 1.47 s），
   ⛔ 不要拿本表绝对值与另一轮比"快了/慢了"。

## 5. 未做 / 待核

1. ~~**guest 那 281 M / 311 M 条指令花在哪个 EA**~~：2026-11-30 已答到"循环级"——
   整帧 = `COUNTLINK.BIN` 的 954,209 条 opcode（294.33 insns/回合，出口 pos `0x14BC`）；
   **逐 block 的 insns 拆分**仍未取（需要窗口级 `dispatch-top` + 每入口 `insns/派发`）。
2. **真机读数**：用户口述"有卡顿"（定性）；没有截图 / 帧时间。⛔ 不据此算倍数。
3. **④⑤ 是否可以合并成一次重算**：从 insns 看两次各 ~300 M，若引擎在 ④ 已经算过、⑤ 又重算，
   那是 guest 语义层面的优化机会；但改它就是改语义（§6 准入门），先取证再谈。
4. **模式入口的 139 ms / 32.6 M insns** 是另一条（较小）的 stall；与 ④⑤ 是否同一段代码未定。

## 6. 结论

- 两处卡顿 = **各一帧、guest 计算主导**：281 M / 311 M 条指令（`COUNTLINK.BIN` 的 954,209 条 opcode）；
  2026-11-29 首次归因时 shim 入口/chrome 占 24%，两单入树后只剩 ~1%。
- 2026-11-30 起两处 shim 已折薄：M2′ 同档 **−8.5%**、M4 每帧 −13~22 ms ⇒ **1.40 → ~1.20 s**。
- 2026-12-01 复测（§3.4）：④ **~1.03 s** / ⑤ **~1.08–1.15 s**；shim 只剩 **1%**。
- 不是单个慢 API，也不是 present / 纹理加载（`Present` 6.5 ms，`CreateFileA` ≤1.3 ms）。
- 真机同动作 ≈250 ms（用户口述，2026-12-01）⇒ 当前 **≈4.1–4.6×**；能再动的只剩派发税与块合并，
  E2 的估计已于同日证伪（见 §7 第 1 条）。

## 7. 余量粗算（2026-12-01）

⑤ 放置帧 1.08–1.15 s 的构成（按 §3.4 的 `insns` / `shim_ms` + `aot-dispatch-density.md` 的派发成本）：

| 项 | 量 | 折算 | 占比 |
|---|---:|---:|---:|
| shim（Clock/Peek 已直呼） | 13–17 ms | — | ~1% |
| trampoline 派发（13.4 次/回合 × 954,209） | 12.8 M 次 | 100–145 ms | 10–13% |
| lifted guest body（310 M 指令） | — | ~950 ms | ~85% |

按这个分解，还能动的三处（⛔ 都还没做，数量级是估算）：

1. **E2** —— **2026-12-01 已证伪，单 `REQ-01M8N2437D0YK0S3YMR0PCQCSP` 已 dropped**。字面做法
   （`lift_dyn` 改非尾调用）收益 0；重定义版 X（运行期 ESP 守卫）实测 60 帧 dispatch 只降
   **0.081%** 并已回滚（`19bb8f4` / `dca7cc3`）。真正挡住 `00412290` / `004122E0` 的是两条链尾：
   `__SEH_prolog` 的可变长栈、`004AC750` 的 ret esp≠0；后者是否可解见
   `REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z`（若成立约 −50~70 ms）。
2. **派发密度**：`lift` 的宿主指令里约 **18 条/派发**是入口包装（`aot-dispatch-density.md` §0）。
   相邻块合并（fallthrough / 无条件 jmp 链）把密度从 ~22 抬到 ~40 ⇒ 派发税再减半，**~50 ms** 量级。
3. **`%mem` 的别名许可** —— **2026-12-01 已验，负结果，不做**。
   小函数 A/B（6 个：3 个 <400 行 + 3 个 800–3000 行，`clang 22.1.2 -O2 --target=x86_64-pc-windows-msvc`，
   `lift_tick` 用 `alwaysinline` 模拟 LTO 后形态）：A 4,911 → B 4,963 条宿主指令（**+1.06%**），
   0 个变小、2 个持平、3 个变大（最大 +13%）。原因两条：
   ① 生成器是"每块先 load 输入、再 store 结果" —— 全 1,748 个组件、30,996 次 `%st` load 里，
   **块内同槽 load 两次 = 0**，块内 `store %st+off` 后再 load 同一槽 = 0 ⇒ 没有可省的块内重载；
   ② 跨块本来可转发，但内联后的 `lift_tick` 写 `%cpu+2048` 挡住 —— `%st` 与 `%cpu` 在 callee 里是两个
   MayAlias 参数（真相是 `%st == &cpu.r[0]`），`noalias %mem` 撬不动它。
   合成 IR 对照证实：不带 tick 时 `noalias %mem` 确实消除重载；插一处 tick 就失效；把 `%st` 写成
   `gep(%cpu, 0)` 才翻回来（常量偏移 0..36 vs 2048 不重叠）。⇒ 真要动，前提是 IR 形状改成
   `%st = gep(%cpu,0)`（只对 AOT 臂成立；夹具/feeder 用独立 `LiftRegs`），而按"拿掉 tick"诊断
   的上界只有 **−1.37%** 指令 ⇒ 不值。`!alias.scope` 路线本机未证出来，不算结论。

⇒ 现实目标：**块合并 +（004AC750 归因若成立）≈ 3.6–3.9×**；再往下要靠每指令 codegen
（先验过的别名路线已排除），那是另一个量级的工程，不是 shim/派发能救的。
