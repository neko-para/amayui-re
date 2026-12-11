> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**2026-12-11 Phase 0 读数**：`prep/run_wall` 0.101% / 0.025%；只覆盖 `prep`，不是 Present 链全貌。原始 `runN` 日志在本地 `.tmp`。
# REQ-01M9G4P5HTZKBNAWW5BD21F9HC · Phase 0 真 run 读数（render-thread b 的 go/no-go 数字）

> 测量日期 **2026-12-11 01:12:44–01:15:05（Asia/Shanghai）** · win32 · 机器 = 父级指定的独占窗口（用户已暂停体验）
> 二进制 `E:\Projects\amayui-re\.tmp\aot-efficiency\bin\phase0\amayui-cli.exe`
> （`sha256 6F7B50667D1C4A07F6B58FFC056CB8A617F8C4F5FD62914E2729A409FF489DF6` ·
> `amayui-core.dll 718B801CDB3B28608FF84481C856400022CEFAA3E598EC341ECBE88A4432E1EB`）
> 形状 `LIFT_AOT_SHAPE="split8-O2-lto-abi"` · raster `sdl-gpu/direct3d12/DXBC` · pin 的 PE `sha256=1937f086…b134`
> 环境变量（两次都设）`LIFT_RENDER_PROF=1` · `LIFT_GPU_SUBMITS=1`
> 代码树 `E:\Projects\amayui-re-dev`（dev，**只读**）· 产物树 `E:\Projects\amayui-re`（main，只写 `.tmp`）
> **没有 build / 没有改 `src|docs|data|tests` / 没有碰 `out-user/` / 没有按名字杀进程 / 没有 commit。**
> 本目录之外只新增了本报告提到的 `.tmp/aot-efficiency/measure-phase0/**`；两棵树 `git status --porcelain` 跑前跑后同形
> （dev 仍是那 4 个 Phase 0 源文件 `M`，mtime 00:49–01:05 全部早于起跑；main 干净）。

---

## 0. 结论速览（先看这 6 条）

| # | 结论 | 证据 |
|---|---|---|
| 1 | **`prep / run_wall = 0.101%`（P1 主臂）/ `0.025%`（P2）** ⇒ 按 design §1.4 的 `prep/wall < 5% ⇒ 不落地`，**判不落地**。 | §2 |
| 2 | 即使按 design 的口径取 **`median(prep)/median(frame wall)`**，也 `< 5%`：全帧中位 20.657 ms ⇒ 单帧要 ≥1.033 ms 才够 5%，而全 run `prep` 只有 26.339 ms（至多覆盖 25 帧，远不到 174 帧的一半）；只看载入后 61 帧（中位 54.159 ms）同理。 | §3.4 |
| 3 | **`tail_prep / prep = 4.70% / 7.94%`**，远低于 50% ⇒ 这一条**不**触发否决（否决来自第 1 条：`prep` 本身太小）。 | §2 |
| 4 | **窗口链里最大的一格是 `record`**：run1 **581.377 ms**（2.233% of wall；3.322 ms/帧），是 `prep` 的 **22.1×**；其后 `tb` 195.241 / `present_submit` 61.087 / `swap_wait` 50.482 ms。**在 `prep`/`record`/`tb`/`swap_wait`/`present_submit` 这五格里，唯一按设计可搬的 `prep` 是最小的一格。** | §2 |
| 5 | **尖峰帧的钱不在 `prep`、也不在 `Present`**：4 个签名尖峰（Δinsns 96.60/97.18/202.94/84.65 M）的 `shim_ms` 是 779–1919 ms，主项仍是 `GetSurfaceLevel`+`Surface9::Release` 与 GDI 字体。把**全 run** 的 `prep` 全算到**最小的**那个尖峰帧（940.373 ms）上，也只有 **2.80%**（<5%）。 | §3、§3.4 |
| 6 | `frames` 与 `[gpu-timing]` 的 `frames` **两次都一致**（175/199），`[gpu-timing]` 各出现 **1 次**（stdout；stderr 0 次）；`renderer_present=0` 是走 GPU-direct 路径的正常值。 | §1、§2 |

★ **最大 caveat**：两次都是**单次、非 A/B**；`--profile`（+ run1 的 `--profile-slow-frames 50`）改变墙钟且**没有 no-profile 对照臂**；
`[gpu-timing]` 是 **run 级累加**，⛔ 不能直接归因到单个尖峰帧（见 §5）。

---

## 1. 运行清单

### 1.1 命令（逐字；`<bin>` = `E:\Projects\amayui-re\.tmp\aot-efficiency\bin\phase0`）

cwd = `E:\Projects\amayui-re-dev\apps\emulator-lift`；`--appdata` 用本次副本的**绝对路径**（与任务书一致）；
两次都设 `$env:LIFT_RENDER_PROF='1'` 与 `$env:LIFT_GPU_SUBMITS='1'`。
**P1 = baseline README §1.1 的 C1 逐字**（只换二进制 / appdata）：

```text
E:\Projects\amayui-re\.tmp\aot-efficiency\bin\phase0\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure-phase0\appdata --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud --profile --profile-slow-frames 50
```

**P2 = baseline README §1.1 的 C3 逐字**（同上）：

```text
E:\Projects\amayui-re\.tmp\aot-efficiency\bin\phase0\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure-phase0\appdata --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info --plugin scenario-fellow-switch --plugin hud --profile
```

两次**严格串行、一次一个实例**（执行器 `run-lib.ps1`：体验锁硬门 + 4 存档 sha256 前后核 + 超时只 kill 自己启动的 pid）。

### 1.2 清单表

| run | 臂 | 起（+08:00） | 止（+08:00） | exit | 墙钟 | frames | 总 insns | stdout B | stderr B | `stop :` |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|
| **run1** | P1 · C1（SAVE23 窗口主臂） | **01:12:43.953** | **01:13:09.994** | **0** | **26,037.4 ms** | **175** | **3,662,422,000** | 46,840 | 4,176,234 | `plugin-exit @ eip=00498AE4（正常结局）` |
| **run2** | P2 · C3（FELLOW 6 窗口） | **01:13:33.315** | **01:15:05.326** | **0** | **92,007.6 ms** | **199** | **5,240,265,984** | 38,753 | 22,488,866 | `plugin-exit @ eip=00498AE4（正常结局）` |

- 两次 `stop` 行原文（列对齐）：`stop      : plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`。
- `pid`：run1 = 20920，run2 = 32464（都在 5 分钟内自然退出，`killed=false`）。
- run2 的 stderr **22,488,866 B / 192,755 行**：其中 **192,189 条**逐次 `[shim] …` 诊断行 + **199 条** `[gpu-submits]`
  （与 baseline run3 同形；run1 是 34,613 行，其中 `[shim]` 34,174 条 + `[gpu-submits]` 175 条）。
  它们不改 guest 语义，但每条写 stderr ⇒ **跨 run 的墙钟不可比**（§5）。
- 头部两行（两次相同）：`amayui-cli: AOT 形状 LIFT_AOT_SHAPE="split8-O2-lto-abi"（split=8 · -O2 · LTO）`、
  `raster    : sdl-gpu/direct3d12/DXBC`、`present   : … window=hidden … present=direct/immediate frames=175/199 sinkFailures=0`。

### 1.3 私有 appdata 与存档完整性

- 源（**只读**，跑前跑后复核未变）：`E:\Projects\amayui-re\.tmp\plugin-profile\appdata`
- 副本（本次专用）：`E:\Projects\amayui-re\.tmp\aot-efficiency\measure-phase0\appdata`
  - 含 `SAVE23.DAT` = **7,422,632 B** · `SAVE23.STH` = **172,854 B** · `plugin-config.json`（`field.point-visible.on=1`）。
- 每次 run 前清副本里的引擎残留（`$$AGE.TMP` / `SAVE.BAK` / `RT.BAK`）；跑后残留是引擎正常产物：
  `$$AGE.TMP` 0 B + `SAVE/SAVE.BAK` 199,584 B（两次相同）。

4 个存档 sha256（**pre = post = 源目录**，两次 run 都一致；逐 run 见 `runN.meta` 的 `sha … same=True`）：

| 文件 | sha256（pre = post） |
|---|---|
| SAVE23.DAT | `D7F2D3E9AC671078D82E03D718F52AC71D663C463D2C983E5548F24A6460C25C` |
| SAVE23.STH | `7DBDED55B1EC21F962817CCD56A6FA39D7ECAB7671AF19BFD19F6B2549BE6728` |
| SAVE.DAT | `BD9747CB3395784FABEFAF1F6CBDB2D5F4762BC65F8FDCD8543F3D39806242FA` |
| RT.DAT | `B374C6F8FC2CB2ED12521B9250F85D53385687DDB6EB497D0A112BA3299B2C37` |

（`.meta` 里另有 `saves_unchanged=true`、`exe_sha256`、`core_sha256`、`pid`、`wall_ms`、`out_bytes`、`err_bytes`。）

---

## 2. `[gpu-timing]` 原文与比值

### 2.1 原文（stdout，每次 run **恰好 1 行**；可整行复制检索）

```text
[gpu-timing] prep=26339us tail_prep=1237us record=581377us tb=195241us swap_wait=50482us present_submit=61087us readback_wait=844us readback_copy=1786us renderer_present=0us flushes=1982 frames=175
```

```text
[gpu-timing] prep=23096us tail_prep=1834us record=378686us tb=177974us swap_wait=55907us present_submit=64662us readback_wait=404us readback_copy=1659us renderer_present=0us flushes=599 frames=199
```

字段口径（`src/host/gpu_raster.h` 的 `GpuRasterTimings` 注释，逐字）：
`prep` = `rasterFlush` 里"顶点屏幕→NDC + staging 两次 memcpy"；`tail_prep` = 其中"drain 前 1 ms 内才入队"的 draw 的**估计**份额（顶点数加权）；
`record` = CB acquire + 录 copy/render pass + submit（★ **含** acquire / submit 两处 `GuestToken::YieldGuard` 的让出/取回等待 ⇒ 是**墙钟**，不是纯 CPU 录制；`swap_wait` / `present_submit` / `readback_wait` 的 Span 在 guard 之后构造、之前析构，**不含**让出）；`tb` = transfer buffer 的 create / map / unmap；
`swap_wait` = `SDL_WaitAndAcquireGPUSwapchainTexture`；`present_submit` = 带 swapchain 的那次 submit；
`readback_wait` / `readback_copy` = `downloadInto` 的 fence 等待 / fence 后的逐行 memcpy；`renderer_present` = renderer 回退路径；
`flushes` = `rasterFlush` 调用次数（含空队列早退）；`frames` = `directPresent` 调用次数。

### 2.2 比值表（`run_wall` 取 `runN.meta` 的 `wall_ms`；其余由上面两行原值相除）

| 量 | run1（P1 / SAVE23 窗口） | run2（P2 / FELLOW） |
|---|---:|---:|
| `prep / run_wall` | **0.10116%** | **0.02510%** |
| `record / run_wall` | **2.23285%** | **0.41158%** |
| `(prep+record) / run_wall` | **2.33401%** | **0.43668%** |
| `tail_prep / prep` | **4.6965%** | **7.9408%** |
| `(prep+tb) / run_wall`（更宽的"可搬 CPU"上界） | 0.85101% | 0.21854% |
| `(prep+tb+record) / run_wall` | 3.08386% | 0.63012% |
| 每帧 `prep` = `prep / frames` | **0.1505 ms** | **0.1161 ms** |
| 每帧 `record` = `record / frames` | **3.3222 ms** | **1.9029 ms** |
| 每帧 `tb` = `tb / frames` | 1.1157 ms | 0.8943 ms |
| 每 flush/2 `prep` = `prep / (flushes/2)` | 0.02658 ms | 0.07712 ms |
| 每 flush/2 `record` = `record / (flushes/2)` | 0.58666 ms | 1.26439 ms |

- 任务书写的"每帧 = `prep / (frames 或 flushes/2)`"两个分母都给了：**本表以上面 `frames` 那两行为准**（design §1.4 的分母是 frame wall）；
  `flushes/2` 只是对照（本 run `flushes` = 1982/599，`flushes/2` 远大于 `frames`，它不是 Present 次数）。
- 绝对值换算：`prep` run1 = **26.339 ms** / run2 = **23.096 ms**；`record` = **581.377 / 378.686 ms**；
  `tb` = 195.241 / 177.974 ms；`swap_wait` = 50.482 / 55.907 ms；`present_submit` = 61.087 / 64.662 ms；
  `readback_wait` = 0.844 / 0.404 ms；`readback_copy` = 1.786 / 1.659 ms；`renderer_present` = 0 / 0 ms。
- **run1 的 `record` 是 `prep` 的 22.07×**；`tb` 是 `prep` 的 7.41×。
- **非零/自洽检查**（任务书"若计时全 0 要解释"的反面）：`frames` 两次都非 0（175 / 199），九格中 **8 格非零**
  （只有 `renderer_present` 恒 0，因为走的是 GPU-direct 路径，见 §5 第 6 条）。`prep` 摊到 flush 上是 **13.3 µs/flush**（26.339 ms / 1982），量级合理；
  九格合计 run1 = **917.2 ms = 3.52% of run_wall**、run2 = **702.4 ms = 0.76%**（各格按 `gpu_raster.h` 的界定互不重叠，没有把整段 Present 重复计入）；
  **其余墙钟不在本仪器覆盖范围内**（guest 执行、其它 shim、启动/载入），所以不要拿这九格的合计反推"剩下的都是某一块"。

---

## 3. 帧统计与 4 个签名尖峰（run1）

### 3.1 帧统计（`frame-ms` 行）

`frame-ms` **数据行** = **175**（`n=1..175`，与 `frames=175` 一致）；**174 个帧间隔墙钟**（`n=2..175`，逐帧 `Δ t_ms`）。
⚠ 文件里还有 1 行同前缀的**图例**（`frame-ms: 175 行（每帧一行…）`）⇒ 用 `^frame-ms: ` 检索得 **176** 行、用 `^frame-ms: n=` 才是 **175** 行。

| 项 | 值 |
|---|---:|
| 帧间隔数 | 174 |
| 中位帧墙钟 | **20.657 ms** |
| p90 帧墙钟 | **61.122 ms** |
| max 帧墙钟 | **5591.565 ms**（`n=39`，见下注） |
| min 帧墙钟 | 13.248 ms |
| 帧间隔墙钟之和 | 21,957.2 ms |
| 慢帧（≥50 ms） | **61**（`slow=61 listed=32 dropped=29`，表上限 32） |
| 总 insns（run 收口行） | **3,662,422,000** |

- `n=1` 的 `t_ms=3882.404` 是**从进程启动到第一次 Present**（含 boot / 载入），不是帧间隔 ⇒ 不进上表；
  它与帧间隔 insns 之和的差额正好对上：`675,229,984 + 2,987,192,016 = 3,662,422,000`。
- `n=39` 的 5.59 s / 131.2 M insns 是**非签名大帧**（具体成因本轮未取证；不是 4 个尖峰之一），
  只影响 `max`，不影响尖峰表。
- 载入帧 `n=114`：`Δinsns=2,156,314,110`、墙钟 3884.76 ms、`submits=9`（与 baseline 的"载入帧"同签名）⇒ 从尖峰表排除。

### 3.2 四个签名尖峰（定位表）

`Δinsns` = 相邻两条 `frame-ms` 的累计 `insns` 差；`t_ms` / 累计 `insns` 取自 `frame-ms` 行；
`wall_ms` / `shim_ms` / `shim_calls` 取自**同一 n** 的 `slow-frame:` 行（`--profile-slow-frames 50`，4 个尖峰都在 `listed=32` 内）。

| 类 | Δinsns（本 run） | baseline Δinsns | 差 | n | t_ms | 累计 insns | wall_ms | shim_ms | shim_calls |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| A | **96,596,898** | 96,592,846 | +4,052 | **117** | 18478.582 | 3,121,376,147 | **940.373** | 779.174 | 77,446 |
| B | **97,179,420** | 97,176,531 | +2,889 | **124** | 19885.488 | 3,234,853,672 | **1044.507** | 855.922 | 77,012 |
| C | **202,943,290** | 202,934,623 | +8,667 | **131** | 22377.129 | 3,454,078,195 | **2188.532** | 1918.648 | 85,724 |
| D | **84,645,111** | 84,645,007 | +104 | **139** | 23811.810 | 3,557,822,562 | **1059.982** | 872.295 | 72,674 |

- 签名一致性：4 类的 `Δinsns` 相对 baseline 差 **≤0.0009%** ⇒ 同一场景、同一 guest 工作量（`insns` 有 ~0.2% 抖动，不作判据）。
- 每帧 `presents=1`；`[gpu-submits]` 4/4 都是 `submits=3 (flush=1 readback=0 upload=1 present=1)`（逐字见 §7 的检索命令）。
- 尖峰帧的 `Present` shim：A 未进 top-8（第 8 行 = `kernel32!CreateFileA 21.370`）、B **18.879**、C 未进 top-8（第 8 行 = `IDirect3DTexture9::Release 33.737`）、D **21.622**。
  ⇒ 与 baseline 的结论同向：**尖峰的钱不在 `Present`**，在 `GetSurfaceLevel` + `Surface9::Release`（本 run 单帧 201–497 ms / 194–492 ms）
  与 GDI 字体（`SelectObject` 100–306 ms、`CreateFontIndirectA`/`DeleteObject` 52–163 ms、`GetCurrentObject` 31–102 ms）。

### 3.3 `[gpu-timing]` 与尖峰的关系（**先看这一条再引用任何 per-frame 数**）

`[gpu-timing]` 是**整个 run 的累加**（`g_timings` 是进程级一份，run 收口打一行），**不是逐帧、不是中位数**。
⇒ 它**不能**回答"某个尖峰帧的 `prep` 是多少"。本报告**没有**做逐帧 prep 采样（instrumentation 只有一处 run 级累加）。

### 3.4 上界式论证（为什么仍然能判 `< 5%`）

1. **单尖峰上界（最强、最保守）**：一个尖峰帧的 `prep` 不可能超过**全 run** 的 `prep`。
   `26.339 ms / 940.373 ms`（最小的那个尖峰帧 A）= **2.80%** < 5%
   ⇒ **即使把全 run 的 prep 100% 算到一个尖峰帧上，也不到 5%。**
2. **"总量 ÷ 尖峰帧数"（任务书要的那个式子）**：`26.339 / 4 = 6.585 ms`/尖峰帧；
   占各自 wall 的 **0.70% / 0.63% / 0.30% / 0.62%**（A/B/C/D）；占 4 帧 wall 之和 5233.394 ms 的 **0.50%**。
   ⚠ 这是**荒谬的上界**（把全 run 的 prep 平摊到 4 帧），真实值只会更小（prep 摊在 1982 次 flush / 175 帧上）。
3. **median 口径（design §1.4 的原式）**：若 `median(prep) ≥ 5% × median(frame wall) = 1.0329 ms`，
   则至少一半帧（87 帧）各 ≥1.0329 ms ⇒ 总和 ≥ 89.9 ms ≫ 26.339 ms，矛盾。
   26.339 / 1.0329 = 25.5 ⇒ **至多 25 帧**能过这个门槛（< 87）⇒ `median(prep) < 1.0329 ms` ⇒ **`median(prep)/median(wall) < 5%`**。
   只看载入后 61 帧（`n≥115`，中位 54.159 ms）也一样：门槛 2.708 ms、至多 9 帧，中位序号 31 ⇒ 同样 `<5%`。
4. `record` 的同类上界**不成立**（`record ≈ 581 ms`，可覆盖 174 帧的大半），所以本报告**不用** run 级 `record` 往下推任何单帧结论；
   它只在 §2 作为"窗口链里最大的一格"报告。

---

## 4. P2 的 6 个窗口（FELLOW，`--profile`）

`=== profile window:` **6/6 全部打出**（`INVALID` 0 次）；标签与 baseline 相同。

| 窗口 | wall (ms) | lift (ms) | boundary (ms) | shim (ms) | `present` (ms) | dispatch C | iter | iter−C | lift_dyn | coverage | **boundary/iter** |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| s1-to-avaro | 8063.650 | 452.350 | 55.604 | 7539.516 | 34.627 | 2,550,634 | 2,550,638 | 4 | 1,904,210 | 1.07× | **21.80 ns** |
| s1-to-fia | 7110.085 | 453.266 | 61.632 | 6590.613 | 32.756 | 2,535,899 | 2,535,903 | 4 | 1,894,483 | 1.12× | **24.30 ns** |
| s2-to-avaro | 7116.014 | 450.310 | 62.988 | 6587.489 | 28.035 | 2,550,196 | 2,550,199 | 3 | 1,904,230 | 1.12× | **24.70 ns** |
| s2-to-fia | 7164.173 | 463.033 | 63.213 | 6632.822 | 28.534 | 2,535,899 | 2,535,903 | 4 | 1,894,483 | 1.12× | **24.93 ns** |
| s3-to-avaro | 7157.660 | 516.112 | 52.043 | 6582.243 | 31.062 | 2,550,185 | 2,550,189 | 4 | 1,904,221 | 1.15× | **20.41 ns** |
| s3-to-fia | 7089.381 | 445.403 | 52.717 | 6573.716 | 28.491 | 2,535,891 | 2,535,894 | 3 | 1,894,482 | 1.06× | **20.79 ns** |

- `dispatch C` 取自 `window-dispatch-top: <标签>：N 个 EA / M 次派发` 的 `M`；`iter` 取自 `wall … iter=`；`boundary/iter = boundary×1e6/iter`（本报告算的，其余是日志原值）。
- **闭式自洽**：`wall = lift + boundary + shim + partial + instrument + unaccounted`，6/6 成立，偏差 ≤0.001 ms
  （例：s1-to-avaro `452.350+55.604+7539.516+11.245+4.936+0.000 = 8063.651` vs `8063.650`）。
  ⚠ 口径：`lift`/`boundary` 是归一后的值（`unaccounted` 是定义式残差）⇒ 闭式是账本自洽，不是独立证据；
  独立的数是 `coverage` 1.06–1.15×（在 `[0.5,2]` 里 ⇒ 不作废）。
- `C ≤ iter`：6/6，差 3–4（合成 EA 泵/停/收口，与 baseline 同）。
- **窗口链（`[gpu-timing]`）**：P2 的 `record` = 378.686 ms 是最大格；`tb` 177.974、`present_submit` 64.662、`swap_wait` 55.907、`prep` 23.096 ms。
- **窗口内 92.0–93.5% 是 `shim`**，且其中 GDI 字体占大头（`SelectObject` 38.0–38.5%、`CreateFontIndirectA` 19.9–20.4%、
  `DeleteObject` 20.1–21.7%、`GetCurrentObject` 11.8–12.1%；单次 ~400 µs）⇒ 与 baseline 同：**这是驱动/字体栈的病态成本，不是派发、也不是 Present**。
- ⚠ 这些是**转场窗口**（每个 ~7.1–8.1 s），不是 `counters.md` 的 836 ms / 10.4% 那个 8 s 窗口；6 个窗口 wall 之和 43,700.96 ms（run 总 92,007.6 ms）。

---

## 5. 口径与限制（引用任何数字前先读）

1. **单次、非 A/B**：每个臂只跑**一次**，没有交错 ≥3 对、没有中位数。本报告所有比值都是**同一次 run 内**的分子/分母；
   ⛔ 不构成"渲染线程能省多少"的判据，只能回答 design §1.4 的 Phase 0 读数问题。
2. **机器状态**：两次串行、独占（跑后 `amayui-cli` 无残留进程，体验锁 INACTIVE）；但**没有在 run 中采系统负载**。
   可对照的量级：4 个尖峰 wall = 940 / 1044 / 2189 / 1060 ms vs baseline 的 949 / 1153 / 2209 / 1262 ms（−0.9% / −9.3% / −0.9% / −16.0%）
   ⇒ 与 baseline 那次（已注明"机器劣化"）同一量级；跨 run 的绝对 ms **不可**当 5% 判据（§12.6）。
3. **`--profile` 膨胀**：两臂都带 `--profile`（1/4096 派发采样 + 1/64 每 shim 采样）；run1 另带 `--profile-slow-frames 50`（每次 shim 一次取时，
   取时开销实测 **30.3 / 33.1 ns/次**（run1 / run2））。窗口 profiler 自己的 `instrument` 只有 **3.3–5.1 ms / 7.1–8.1 s（0.04–0.07%）**；
   **整轮 `--profile` 的税没有单独量**（没有 no-profile 臂）⇒ **本报告所有 ms 都带这层税**，`prep/record` 的绝对值还可能被取时税略微抬高、被拖慢的墙钟略微摊薄。
4. **`[gpu-timing]` 是 run 级累加**：`g_timings` 是进程级一份、run 收口打一次（`flushes`/`frames` 也是全程计数）。
   ⇒ 它**不能**定位到单帧；本报告 §3.4 只给上界，不给"某尖峰帧的 prep = X"。
   `tail_prep` 是**估计**（按顶点数给"drain 前 1 ms 内入队"的份额加权），不是逐 draw 计时。
5. **`flushes` / `frames` 的定义**：`flushes` = `rasterFlush` 调用数（**含空队列早退**，1982 / 599）；`frames` = `directPresent` 调用数（175 / 199）。
   每帧量用 `frames` 做分母（design 的分母是 frame wall）；`flushes/2` 只是任务书要求的对照分母，**不是** Present 数。
6. **`renderer_present=0` 不是异常**：两次都是 `present=direct/immediate`（GPU-direct 路径），renderer 回退路径没被走到。
7. **`tb` 与"可搬 CPU"**：`tb` 含 transfer buffer 的 **create**（按 design §3.4 create 留在主线程、只有 map/unmap+memcpy 搬走）
   ⇒ `(prep+tb)/wall` 是**更宽**的上界（0.851% / 0.219%），仍然 ≪5%。**判据用 `prep` 单独那一格**（design §1.4）。
8. **4 个尖峰的 `Δinsns` 用相邻 `frame-ms` 的累计 `insns` 差**（累计值本身可以被 ~0.2% 抖动扰动一个帧边界，`insns` 不作跨 run 判据）；
   但 4 类签名与 baseline 的差 ≤0.0009%，足以确认"同一场景、同一工作量"。
9. **不是 8 s 窗口**：P1 是 SAVE23 的 click-spike 场景（尖峰帧 A–D），P2 是 6 个 ~7 s 转场窗口；两者都不是 `counters.md` 的 836 ms/10.4% 窗口。
10. **两份代码树的形状**：dev 工作树有 4 个 Phase 0 源文件 `M`（`aot_host.cpp` / `gpu_raster.h` / `d3d9_gpu.cpp` / `present_sdl.cpp`，
    mtime 00:49–01:05，**全部早于本次起跑**）；本次**没有 build、没有改源文件**，两棵树 `git status --porcelain` 跑前跑后同形（dev 同 4 个 `M`，main 干净）。
    `out-user/` 存在（main 树）但**没有被本次任何命令触碰**。

---

## 6. 结论给父级（3–5 条）

1. **`prep / run_wall = 0.101%`（P1，SAVE23 窗口主臂）· `0.025%`（P2，FELLOW）**；按 design §1.4 的
   `prep/wall < 5% ⇒ 不落地`，**Phase 0 判：不落地**。即：可搬的"顶点 NDC + staging memcpy"只占墙钟 **1‰** 量级，
   离 5% 差 **50×**（P1）/ **200×**（P2）。median 口径同样 `<5%`（§3.4）。
2. **`tail_prep / prep = 4.70%（P1）/ 7.94%（P2）`**，远低于 50% ⇒ "帧尾集中"这一条**不**构成第二道否决
   （prep 本身已经太小；它确实不是集中在帧尾的）。**唯一触发否决的是第 1 条。**
3. **窗口链里最大的一格是 `record`**：581.377 ms（P1，2.233% of wall、3.322 ms/帧、`prep` 的 22.1×）；
   其余依次 `tb` 195.241 → `present_submit` 61.087 → `swap_wait` 50.482 → `prep` 26.339 ms。
   若只看"窗口呈现"子链（换 sink 才有的那几格），**`present_submit` > `swap_wait`**（61.1 vs 50.5 ms，1.21×）；`readback_*` 都 <2 ms。
4. **尖峰帧不归因于 `prep`/`Present`**：4 个签名尖峰复现（96.60 / 97.18 / 202.94 / 84.65 M），其 `shim_ms` 779–1919 ms 的主项是
   `GetSurfaceLevel`+`Surface9::Release` 与 GDI 字体（与 baseline 同）；即便把全 run `prep` 全压到最小的尖峰帧上也只 2.80%。
5. **若父级仍想继续**：design 里唯一对着"更大一格"的切片是 **Phase 1c（录制也前移，对着 `record`）**，但设计**明确默认不做**
   （`record` 含必须由取 CB 线程做的 submit，且会改 pass 数）⇒ **本报告不把 `record` 当可搬收益，建议按 design §1.4 停在 Phase 0、报"不落地"。**

---

## 7. 怎么逐字复核（命令都可直接粘；cwd 任意）

```powershell
$d = 'E:\Projects\amayui-re\.tmp\aot-efficiency\measure-phase0'

# 运行清单 / 起止 / exit / 墙钟 / sha256 / 残留
Get-Content "$d\run1.meta"; Get-Content "$d\run2.meta"

# [gpu-timing] 原文（每次 1 行；stderr 应为 0）
Select-String -Path "$d\run1.out","$d\run2.out" -Pattern '^\[gpu-timing\]'
Select-String -Path "$d\run1.err","$d\run2.err" -Pattern '\[gpu-timing\]'

# 4 个签名尖峰：frame-ms（n / t_ms / 累计 insns）与 slow-frame（wall / shim / calls / Present）
Select-String -Path "$d\run1.out" -Pattern '^frame-ms: n=(117|124|131|139) '
Select-String -Path "$d\run1.out" -Pattern '^slow-frame: n=(117|124|131|139) ' -Context 0,9

# 4 个尖峰的 [gpu-submits]（stderr）
Select-String -Path "$d\run1.err" -Pattern '^\[gpu-submits\] frame=(117|124|131|139) '

# 帧统计原料（175 行；注意 `^frame-ms: ` 会多命中 1 行图例）
(Select-String -Path "$d\run1.out" -Pattern '^frame-ms: n=').Count
Select-String -Path "$d\run1.out" -Pattern '^(stop|insns|frames)\s*:'
Select-String -Path "$d\run1.out" -Pattern '^slow-frames: frames='

# P2 的 6 个窗口（wall / lift / boundary / shim / present / coverage / lift_dyn / 派发数）
(Select-String -Path "$d\run2.out" -Pattern '^=== profile window:').Count
Select-String -Path "$d\run2.out" -Pattern '^(=== profile window:|wall\s*:|lift\s*:|boundary\s*:|shim\s*:|  present   :|partial\s*:|instrument\s*:|unaccounted\s*:|coverage\s*:|lift_dyn\s*:|verdict\s*:)'
Select-String -Path "$d\run2.out" -Pattern '^window-dispatch-top: s\d-.*次派发'

# 汇总（本报告 §3/§4 的原行都在这里；只有 Δ/中位/ns/% 是算出来的）
Get-Content "$d\analysis.txt"
```

> `analysis.txt` = 从 `run1/run2.{out,err}` 抽出的原行（`[gpu-timing]` / `stop` / 尖峰 `frame-ms`+`slow-frame`+`gpu-submits` / 6 个窗口块），
> **§3 与 §4 的每个原值都能在它与 `runN.{out,err}` 里逐字查到**；`Δinsns`、`median/p90`、`%`、`ns`、比值是算出来的（公式在各表下注明）。

---

## 8. 产物

| 路径（相对 `.tmp\aot-efficiency\measure-phase0\`） | 内容 |
|---|---|
| `run-lib.ps1` | 执行器（体验锁硬门 + 4 存档 sha256 前后核 + 超时只 kill 自己 pid；额外设 `LIFT_RENDER_PROF=1`） |
| `appdata\` | 本次私有 appdata（从 `.tmp/plugin-profile/appdata` 复制；源目录未改） |
| `run1.{out,err,meta}` | P1 · C1（SAVE23 窗口主臂；`--profile` + slow-frames + `[gpu-submits]` + `[gpu-timing]`） |
| `run2.{out,err,meta}` | P2 · C3（FELLOW 6 窗口；`--profile` + `[gpu-timing]`） |
| `analysis.txt` | 从两个 run 抽出的原行（复核用，不含计算） |
| `README.md` | 本文件 |
