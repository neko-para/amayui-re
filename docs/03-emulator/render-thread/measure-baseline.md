> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**2026-12-11 冷基线单次读数**：机器状态劣化（同帧比 click-spike 慢 2.2–2.6×），绝对值不可跨日比；只作同 run 配对。原始 `runN` 日志在本地 `.tmp`。
# REQ-01M9G4P5HTZKBNAWW5BD21F9HC · baseline profile 读数（render-thread 归因用）

> 测量日期 **2026-12-11 00:35–00:40（Asia/Shanghai）** · win32 · 机器 = 父级指定的独占窗口
> 代码树 `E:\Projects\amayui-re-dev`（dev，HEAD `00997fff`，只读）· 产物树 `E:\Projects\amayui-re`（main，只写 `.tmp`）
> 二进制 `E:\Projects\amayui-re\.tmp\aot-efficiency\bin\baseline-00997fff\amayui-cli.exe`
> （`sha256 6F2D22E38B2E9BE9E6FAF6BDFEF5915E01128CE1A0794BAF5EDD416E8A89C6D1` ·
> `amayui-core.dll 3C1DA6B69098E2283391812DF83064C59297E5C7F8E1CCB324F267C06DD0E71E`）
> 形状 `LIFT_AOT_SHAPE="split8-O2-lto-abi"` · raster `sdl-gpu/direct3d12/DXBC` · pin 的 PE `sha256=1937f086…b134`
> **没有 build / 没有改 `src|docs|data|tests` / 没有碰 `out-user` / 没有按名字杀进程 / 没有 commit。**
> 唯一例外：为了让 `vortex-hud` 能 `mountScriptFiles`，把生成出来的 `plugin-bins/` 放进基线 bin 目录（§1.3）。

---

## 0. 结论速览（先看这 8 条）

| # | 结论 | 证据 |
|---|---|---|
| 1 | **4 类尖峰帧全部复现**，`Δinsns` 与 click-spike 的签名逐类吻合（96.59 M / 97.18 M / 202.93 M / 84.65 M）。同一场景、同一二进制、同一 appdata。 | §3，run1 逐帧表 |
| 2 | **窗口呈现链相对 headless 只多 2 个 GPU 提交/帧**：稳态 `submits=3 (flush=1 upload=1 present=1)` vs `submits=1 (flush=1 upload=0 present=0)`；逐帧差恒为 `+1 upload +1 present`。这是本次唯一**干净**的"窗口链增量"读数。 | §4.2 |
| 3 | 但**尖峰帧上的 wall 差不可判**：同签名帧 Run1−Run2 = `−36.6 / +62.1 / +20.0 / +261.4 ms`（中位 `+41.0`），**符号不一致**；量级也在单帧噪声内。⛔ 不能拿它当判据。 | §4.1 |
| 4 | 尖峰帧的 `Present` shim 只有 **14.750 / 20.608 / <31.216（未展开） / 32.597 ms**（占该帧 wall 的 1.6–2.6%）。尖峰的钱**不在 Present**：`GetSurfaceLevel+Surface9::Release`（410–1014 ms/帧）+ GDI 字体 shim（`SelectObject/CreateFontIndirectA/DeleteObject/GetCurrentObject`）才是主项。 | §3.3 |
| 5 | 稳态帧（2.7 M insns）上窗口臂中位 **70.088 ms** vs headless **50.816 ms**（+19.3 ms/帧，37 vs 60 帧），其中 `Present` 行 +7.9 ms（4 帧各）。**方向一致、量级可信，但单对 run ⇒ 只作指示，不作判据。** | §4.3 |
| 6 | `--present-vsync 1`（Run4，对照）**不节流**（157 帧 vs 150，中位差 −9.9 ms，范围 −227…+339 ms）⇒ 本 run 的帧远长于刷新周期，swapchain 等待**不是**主导项。 | §4.4 |
| 7 | **窗口计数 6/6 可读且自洽**：真 run 打出 6 个 `=== profile window:`；`iter=` / `lift_dyn : N 次` / `window-dispatch-top: … / C 次派发` 都在；`C ≤ iter`（差 3–4）、`shim_calls ≤ C`、`coverage 1.08–1.17`。 | §5 |
| 8 | `sample` **不存在**（macOS 工具）；本机只有 `wpr` / `logman` / `typeperf` / `tracerpt`。**本轮不跑系统 trace。** | §6 |

★ **最大 caveat**：本轮机器状态明显劣化（同一 96.6 M 帧：`final` **245.5–260.2 ms**、click-spike R1 **366–432 ms**、本轮 **949.295 ms**
⇒ 比 click-spike 慢 **2.2–2.6×**、比 `final` 慢 **3.6–3.9×**），且后台有 Chrome / QQ / Battle.net（采样时 `LoadPercentage=25`）。
原因是 GPU/GDI 驱动停顿（`GetSurfaceLevel` 410 µs/次、`gdi32!SelectObject` 404 µs/次；正常量级 ~10 µs）。
⇒ **绝对 ms 不可与 2026-12-10 / click-spike 的数字直接比**；本报告只用同一台机器、同一次 run 内的配对与逐帧签名。

---

## 1. 运行清单

### 1.1 命令（逐字）

cwd = `E:\Projects\amayui-re-dev\apps\emulator-lift`；`--appdata` 用**绝对路径**（见 §1.3）；
`LIFT_GPU_SUBMITS=1` 表示设了该环境变量（每 Present 一行 `[gpu-submits]` 到 stderr），否则未设。

**C1 / C1′（Run1；C1′ 是第一次失败的那次，参数与 C1 完全相同）**

```text
<bin>\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud --profile --profile-slow-frames 50
```

**C2（Run2：C1 只把 `--present window --present-hidden` 换成 `--present headless`，其余逐字相同）**

```text
<bin>\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata --present headless --skip-logo --audio off --time-limit 180 --log-level info --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud --profile --profile-slow-frames 50
```

**C3（Run3：FELLOW 6 窗口）**

```text
<bin>\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info --plugin scenario-fellow-switch --plugin hud --profile
```

**C4（Run4：可选对照 = C1 加 `--present-vsync 1`；⛔ 不是判据）**

```text
<bin>\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --game-dir ..\..\links\install --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata --present window --present-hidden --present-vsync 1 --skip-logo --audio off --time-limit 180 --log-level info --plugin-profile --plugin scenario-save23-field --plugin hud --plugin field-point-visible --plugin vortex-hud --profile --profile-slow-frames 50
```

`<bin>` = `E:\Projects\amayui-re\.tmp\aot-efficiency\bin\baseline-00997fff`。
每一条都是**一次一个实例、严格串行**（执行器 `measure/run-lib.ps1`：体验锁硬门 + 跑前/跑后 4 存档 sha256 + 只 kill 自己启动的 pid）。

### 1.2 清单表

| run | 命令（逐字见 §1.1） | exe sha256 | 起（+08:00） | 止（+08:00） | exit | 墙钟 | stdout B | stderr B | frames | 总 insns | 备注 |
|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| run1-fail0 | C1′ | `6F2D22E3…C6D1` | 2026-12-11T00:35:01.005 | 00:35:02.773 | **2** | 1.764 s | 0 | 2,453 | — | — | 缺 `plugin-bins/HUD.BIN`，未起跑（§1.3） |
| **run1** | **C1** | `6F2D22E3…C6D1` | **00:35:47.670** | **00:36:12.840** | **0** | **25.166 s** | **45,438** | 4,169,382 | 150 | 3,604,555,368 | SAVE23 尖峰主跑（window） |
| **run2** | **C2** | `6F2D22E3…C6D1` | **00:36:30.980** | **00:36:56.427** | **0** | **25.443 s** | **48,901** | 4,193,328 | 223 | 3,687,300,261 | 同场景 headless 对照 |
| **run3** | **C3** | `6F2D22E3…C6D1` | **00:37:23.046** | **00:38:59.398** | **0** | **96.347 s** | **37,430** | 22,460,249 | 177 | 5,236,967,051 | FELLOW 6 窗口（--profile） |
| **run4** | **C4** | `6F2D22E3…C6D1` | **00:39:24.186** | **00:39:50.654** | **0** | **26.463 s** | **45,768** | 4,171,726 | 157 | 3,611,863,659 | vsync=1 对照（§4.4） |

- 5 次调用的二进制完全同一份：`exe_sha256=6F2D…C6D1` / `core_sha256=3C1D…E71E`（逐 run 见 `baseline/runN.meta`）。
- 4 次成功 run 都是 `exit 0`，收口行都是 `stop : plugin-exit @ eip=00498AE4（正常结局）`。
- `--profile` 块头：`=== profile (sampling: dispatch 1/4096, shim 1/64-per-shim) ===`；run1 的 `freq: 取时开销 31.4 ns/次`。
- run3 的 stderr 22 MB / 192,543 行：绝大多数是 `[shim] …` **逐次诊断行**（run3 192,175 条；run1/2/4 各 ~34.1 k 条；
  run1 的 34,142 条里 25,786 条互不相同——很多带对象地址，属逐次打印，**不是**一次性提示）。
  它们不改变 guest 语义，但每条都写 stderr ⇒ 会拖慢墙钟——这也是本报告不拿墙钟比跨 run 的原因之一。

### 1.3 两处必须披露的偏差（以及为什么不是"瞎试参数"）

1. **`--appdata` 写成绝对路径**：任务书的相对写法 `..\..\.tmp\aot-efficiency\measure\appdata` 从 dev 的
   `apps\emulator-lift` 解析会落到 **dev 树** `.tmp`；而本轮的私有 appdata 按任务书第 1 步建在 **main 树**
   `E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata`。用绝对路径是同一份数据的唯一无歧义写法；
   命令其余部分与任务书逐字一致。
2. **`vortex-hud` 需要分发文件 `HUD.BIN`**，而父级缓存的 baseline bin 目录里没有 `plugin-bins/`。
   第一次 Run1 因此在 `--plugin start` 阶段 exit 2（`fail0`，stderr 原文见下），**一行 guest 都没跑**。
   处置（不改参数、不重建二进制）：`node tools/plugin-bins.mjs --out-dir <measure>\plugin-bins` 从当前
   `scripts/plugin-bins/HUD.asm.txt` 生成 `HUD.BIN`（3,668 B，`sha256 0DCF1A9B9421141DCB44B5403CD0383363B6FBEB3D45A92907599E3DE73B4978`；与 main `dist/plugin-bins/HUD.BIN`
   的 3,100 B **不同**——dist 那份是 2026-12-08 的旧产物），再放进 `<bin>\plugin-bins\HUD.BIN` + `manifest.json`。
   ⇒ 这是**唯一**写在 `measure/**` 之外的路径（`.tmp/aot-efficiency/bin/baseline-00997fff/plugin-bins/`，3.7 KB 数据文件；
   `amayui-cli.exe` / `amayui-core.dll` 字节未动，sha256 见表头）。若不接受这处写入，把该目录删掉即可回到 `fail0` 状态。

`run1-fail0.err` 的关键两行（第一条原样；第二条在日志里是同一串的重复，这里缩略——全文见 `run1-fail0.err`，2,453 B；
程序自己的错误串在 `scripts/plugin…` 处被截断）：

```text
[plugin scenario-save23-field] start failed: plugin 'vortex-hud' 的 start 失败：E:/Projects/amayui-re-dev/apps/emulator-lift/scripts/plugins/routes/scenario-save23-field.ts: ctx.mountScriptFiles 失败（读脚本文件失败（HUD.BIN）：找不到脚本文件 "HUD.BIN"（试过：E:\Projects\amayui-re\.tmp\aot-efficiency\bin\baseline-00997fff\plugin-bins\HUD.BIN、E:/Projects/amayui-re-dev/apps/emulator-lift/scripts/plugin     at mountScriptFiles (native)     at start (E:/Projects/amayui-re-dev/apps/emulator-lift/scripts/plugins/vortex-hud.ts:58:71) 
amayui-cli: --plugin start 失败（exit 2）：plugin 'vortex-hud' 的 start 失败：…（同上）
```

> 这不是字体/存档/驱动缺失，也不是参数错；是**分发资产**没跟着 baseline bin 一起缓存。补上后 C1 一次通过。

---

## 2. 私有 appdata 与存档完整性

- 源：`E:\Projects\amayui-re\.tmp\plugin-profile\appdata`（**只读**；跑完复核：4 个 sha256 与跑前相同、`SAVE.BAK` 与 `$$AGE.TMP` 原样还在）。
- 目标（副本，4 次 run 共用）：`E:\Projects\amayui-re\.tmp\aot-efficiency\measure\appdata`
  - `Local\Eushully\天結いキャッスルマイスター\SAVE\SAVE23.DAT` = **7,422,632 B** · `SAVE23.STH` = **172,854 B**（在场）
  - `plugin-config.json`（531 B，`field.point-visible.on=1`）随副本带过来。
- 每次 run 前清副本里的引擎残留（`$$AGE.TMP` / `SAVE.BAK` / `RT.BAK`），跑后残留：根 `$$AGE.TMP` 0 B + `SAVE/SAVE.BAK` 199,584 B（**引擎正常产物**）。

4 个存档 sha256（**跑前 = 跑后 = 源目录**，4 次 run 全部一致；逐 run 见 `runN.meta`）：

| 文件 | sha256（pre = post） |
|---|---|
| SAVE23.DAT | `D7F2D3E9AC671078D82E03D718F52AC71D663C463D2C983E5548F24A6460C25C` |
| SAVE23.STH | `7DBDED55B1EC21F962817CCD56A6FA39D7ECAB7671AF19BFD19F6B2549BE6728` |
| SAVE.DAT | `BD9747CB3395784FABEFAF1F6CBDB2D5F4762BC65F8FDCD8543F3D39806242FA` |
| RT.DAT | `B374C6F8FC2CB2ED12521B9250F85D53385687DDB6EB497D0A112BA3299B2C37` |

（`run1-fail0` 那次也 pre=post；`saves_unchanged=true` 5/5。）

---

## 3. 尖峰帧定位（按 `Δinsns` 签名）

`t_ms` / 累计 `insns` 取自 `frame-ms:` 行；`wall_ms` / `shim_ms` / `shim_calls` 取自**同一 n** 的 `slow-frame:` 行；
`Present` 取自该帧 `slow-frame:` 的 top-8 具名行。阈值 `--profile-slow-frames 50`，所以 `slow=49 listed=32 dropped=17`（run1）——
**本轮的 4 个尖峰都在列**，被丢的 17 帧是窗口尾部的稳态帧。

### 3.1 Run1（window）· 4 类尖峰 + 载入帧

| 类 | Δinsns（签名） | n | t_ms | wall_ms | shim_ms | shim_calls | Present（top-8 内） | `[gpu-submits]` |
|---|---|---:|---:|---:|---:|---:|---|---|
| A | **96,592,846** | 110 | 17699.204 | **949.295** | 787.596 | 77,446 | 14.750 | `submits=3 (flush=1 readback=0 upload=1 present=1)` |
| B | **97,176,531** | 116 | 19154.915 | **1152.779** | 976.446 | 77,012 | 20.608 | `submits=3 (flush=1 readback=0 upload=1 present=1)` |
| C | **202,934,623** | 122 | 21632.445 | **2208.905** | 1926.756 | 85,724 | 未进 top-8（第 8 行 = 31.216） | `submits=3 (flush=1 readback=0 upload=1 present=1)` |
| D | **84,645,007** | 130 | 23364.852 | **1262.258** | 1059.039 | 72,682 | 32.597 | `submits=3 (flush=1 readback=0 upload=1 present=1)` |
| 载入（排除） | 2,156,271,629 | 107 | 16630.010 | 3850.164 | 2389.260 | 262,547 | —（top-8 无 Present） | `submits=9 (flush=3 readback=2 upload=3 present=1) targets=2` |

- 4 个尖峰的 wall 合计 **5573.237 ms ≈ click 后 8 s 采样窗的 70%**；它们就是 render-thread b 要打的目标帧。
- `presents=1`（每帧一次 Present），`frames` 总 150。

### 3.2 Run2（headless）· 同签名帧

| 类 | Δinsns | n | t_ms | wall_ms | shim_ms | shim_calls | Present | `[gpu-submits]` |
|---|---|---:|---:|---:|---:|---:|---|---|
| A | 96,592,868 | 161 | 17866.253 | **985.854** | 819.384 | 77,446 | 未进 top-8 | `submits=1 (flush=1 readback=0 upload=0 present=0)` |
| B | 97,176,498 | 168 | 19247.566 | **1090.718** | 916.750 | 77,012 | 11.986 | `submits=1 (flush=1 readback=0 upload=0 present=0)` |
| C | 202,934,642 | 174 | 21726.772 | **2188.907** | 1914.035 | 85,724 | 未进 top-8 | `submits=1 (flush=1 readback=0 upload=0 present=0)` |
| D | 84,644,235 | 183 | 23109.824 | **1000.817** | 851.396 | 72,674 | 未进 top-8 | `submits=1 (flush=1 readback=0 upload=0 present=0)` |
| 载入（排除） | 2,156,270,612 | 158 | 16750.801 | 3901.224 | 2532.365 | 262,545 | — | `submits=1 (…)` |

- **签名一致性**：A/B/C/D 的 `Δinsns` 相对差 = 22 / 33 / 19 / 772 条（≤ 0.0009%）⇒ 两臂的 guest 工作量相同。
- run2 比 run1 多 73 帧（223 vs 150）：采样窗按**墙钟 8 s** 固定，headless 每帧更快 ⇒ 窗内帧数更多。

### 3.3 尖峰帧的 shim 构成：钱不在 `Present`

run1 四个尖峰帧的 top-8（逐字见 `analysis.txt` / `run1.out`）：

| 类 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | present | 另有 |
|---|---|---|---|---|---|---|---|---|---|---|
| A | GetSurfaceLevel **205.774**/502 | Surface9::Release **204.650**/502 | SelectObject 104.619/259 | CreateFontIndirectA 56.874/137 | DeleteObject 56.269/137 | ID3DXSprite::End 40.269/2327 | GetCurrentObject 34.183/82 | **Present 14.750/1** | 1.55% | 62 |
| B | GetSurfaceLevel **286.960**/602 | Release **279.815**/602 | SelectObject 112.978/259 | DeleteObject 61.873/137 | CreateFontIndirectA 61.679/137 | Sprite::End 40.291/2321 | GetCurrentObject 35.928/82 | **Present 20.608/1** | 1.79% | 66 |
| C | GetSurfaceLevel **514.074**/1204 | Release **499.868**/1204 | SelectObject 306.060/777 | CreateFontIndirectA 164.586/411 | DeleteObject 164.264/411 | GetCurrentObject 99.231/246 | Sprite::End 33.301/2342 | Texture9::Release 31.216/72 | **< 31.216**（未展开） | 68 |
| D | GetSurfaceLevel **310.288**/602 | Release **307.854**/602 | SelectObject 122.872/259 | CreateFontIndirectA 64.382/137 | DeleteObject 62.086/137 | Sprite::End 40.265/2375 | GetCurrentObject 39.509/82 | **Present 32.597/1** | 2.58% | 43 |

- 共同形状（两臂都一样）：**guest 自己的 D3D9 读回/表面锁**（`ID3DTexture9::GetSurfaceLevel` + `IDirect3DSurface9::Release`，502–1204 次/帧）
  \+ **GDI 字体**（`gdi32!SelectObject` 259–777 次、`CreateFontIndirectA`/`DeleteObject` 137–411 次、`GetCurrentObject` 82–246 次）。
- 单次成本是**病态的**：`GetSurfaceLevel` 205.8 ms / 502 ≈ **410 µs/次**（正常 ~10 µs）、`SelectObject` 104.6 ms / 259 ≈ **404 µs/次**。
  这正是 click-spike 报告 §5.1 记过的"GPU 驱动停顿"（其中一帧 `GetSurfaceLevel 170.8 ms / 502` = 340 µs/次）。
  ⇒ **本轮尖峰是驱动停顿型，不是 Present / 不是 host 渲染线程能搬走的那部分。**

### 3.4 `DRAWCHP:585` / `DRAWMINIMAP:519`：**本次输出里没有**（不是漏抄）

- `rg 'DRAWCHP|DRAWMINIMAP' run1.out run1.err`（同样查 run2/3/4）= **0 命中**。
- 原因：那两个名字是 **AGE 脚本函数名**（LST 索引的符号名），而 `--profile` 的逐 EA 表只印 `ea=0048B4FC`
  这种**地址**（`dispatch-top:`），逐帧表只印 **shim 名**（`com!IDirect3DDevice9::Present` 之类）。
  逐帧的 AGE 口径只有 `--age-profile <csv>`（`src/host/age_insn_profile.cpp`，列 = `script,script_id,opcode,…`，
  **不带符号名**）——本命令没开它，而且它也给不出 `DRAWCHP:585` 这种名字。
- ⇒ 需求单起点读数里的 `DRAWCHP:585 19.52 ms / 3 次`、`DRAWMINIMAP:519 14.58 ms / 602 次` **不能在本次 run 里复现**；
  要做这种"帧内逐 guest 函数点名"，得另配一次带 LST 名字解析的逐 opcode 采集（或把 `--age-profile` CSV 与 `.lst` 索引 join）。
  本报告能给的替代是 §3.3 的 **shim 级**拆分（`Present` 有值、其余按 shim 名）与 `analysis.txt` 的 top-8。

---

## 4. Present 归因（Run1 vs Run2）

### 4.1 同一尖峰帧上的 wall / shim / insns 差（Δ = Run1 − Run2）

| 类 | Run1 n/wall/shim | Run2 n/wall/shim | **Δwall** | **Δshim** | Δinsns |
|---|---|---|---|---:|---:|---:|
| A（96.59 M） | 110 / 949.295 / 787.596 | 161 / 985.854 / 819.384 | **−36.559** | −31.788 | +22 |
| B（97.18 M） | 116 / 1152.779 / 976.446 | 168 / 1090.718 / 916.750 | **+62.061** | +59.696 | +33 |
| C（202.93 M） | 122 / 2208.905 / 1926.756 | 174 / 2188.907 / 1914.035 | **+19.998** | +12.721 | +19 |
| D（84.65 M） | 130 / 1262.258 / 1059.039 | 183 / 1000.817 / 851.396 | **+261.441** | +207.643 | +772 |

- 四个 Δwall：中位 **+41.029**，全距 **−36.559 … +261.441**，**符号 3 正 1 负**。
- Δwall 几乎全在 Δshim 里（A/B/C/D 的 Δwall−Δshim = −4.8 / +2.4 / +7.3 / +53.8 ms）⇒ 差落在**宿主 shim 侧**，
  但这**不能**说明是窗口链：两臂的 shim 构成是同一套 `GetSurfaceLevel/Release + GDI`，逐次成本随驱动停顿漂（见 §3.3、§7）。
- **判据**：单对 run、尖峰帧 ±（数十至数百）ms 的噪声 ⇒ ⛔ 不能拿这 4 个数说"窗口链贵/便宜"。

### 4.2 `[gpu-submits]`：窗口链的**干净**增量 = 每帧 2 个提交

逐字（`run1.err` / `run2.err`，同签名帧）：

```text
[gpu-submits] frame=110 submits=3 (flush=1 readback=0 upload=1 present=1) cuts=0 uploads=893 full=105 rb_clear=0 rb_present=0 targets=0
[gpu-submits] frame=161 submits=1 (flush=1 readback=0 upload=0 present=0) cuts=0 uploads=893 full=105 rb_clear=0 rb_present=0 targets=0
[gpu-submits] frame=122 submits=3 (flush=1 readback=0 upload=1 present=1) cuts=0 uploads=1545 full=187 rb_clear=0 rb_present=0 targets=0
[gpu-submits] frame=174 submits=1 (flush=1 readback=0 upload=0 present=0) cuts=0 uploads=1576 full=191 rb_clear=0 rb_present=0 targets=0
```

- 两臂**共有的**：`flush=1`（这一帧的 raster 合批提交；headless 也走 `sdl-gpu/direct3d12/DXBC`，见 §1 的 `raster:` 行）。
- 窗口臂**多出来的**：`upload=1` + `present=1`（= 把最终画面交给 swapchain 的 upload + present 提交）。
- 全 run 一致：run1 的 150 帧里 **148 帧** `submits=3`，例外只有 `frame=1`（`submits=7`）与载入帧 `107`（`submits=9`，
  `flush=3 readback=2 upload=3 present=1 targets=2`）；run2 的 223 帧里 **221 帧** `submits=1`，例外 `frame=1`（5）与载入帧 `158`（7）。
  **逐帧差恒为 +2（upload +1 / present +1）**，例外帧也一样（7 vs 5、9 vs 7）⇒ **窗口呈现链的额外 GPU 提交 = 2/帧，计数精确、可复现。**
- 其余分量两臂相同：`readback=0`、`rb_clear=0`、`rb_present=0`、`targets=0`（尖峰帧）；`uploads=`/`full=` 的累计值也基本同步
  （A 帧两臂都是 `uploads=893 full=105`）⇒ **host 侧的 raster / 读回 / 上传路径没有因为换 sink 而变。**

★ **归因边界（必须原样记住）**：这里能说的是"窗口臂比 headless 每帧多 2 个 GPU 提交（upload + present）"。
⛔ **不能**把这点增量拆成 "swapchain 等待 / 命令录制 / submit 本身"——`[gpu-submits]` 只给提交个数，
`Present` shim 行给的是**整段 `present()`**（含 raster/readback/sink），三者在这份输出里没有分开的计时。
所以本报告只用它做"窗口呈现链（含 swapchain 等 + 录制 + submit）"的**整体**增量；要把三者拆开需要新的分点计时（未做）。

### 4.3 稳态帧（2.6–2.95 M insns）的旁证（**指示性，不是判据**）

同一场景、click 之后（`n>108`）且 `Δinsns ∈ [2.6, 2.95] M` 的稳态帧（`frame-ms` 的 `Δt`，不要求 slow-frame 列出）：

| | 帧数 | wall 中位 | shim 中位 | Present（4 帧各） | wall−shim |
|---|---:|---:|---:|---|---:|
| Run1（window） | 37 | **70.088 ms** | 48.961 ms | 16.337 / 12.727 / 16.358 / 15.863（中位 16.100） | ~21.1 ms |
| Run2（headless） | 60 | **50.816 ms** | 43.591 ms | 7.749 / 18.784 / 7.908 / 8.454（中位 8.181） | ~7.2 ms |

- 方向一致：窗口臂每帧 **+19.3 ms（+37.9%）**，其中 `Present` 行 **+7.9 ms**；剩余 ~11 ms 在 `wall−shim` 里（guest + 驱动回压，未拆）。
- ⛔ 仍**不作 5% 判据**：这是单对 run；`Present` 行的 4 个样本里 run2 还有一个 18.784 ms 的离群（驱动停顿）。

### 4.4 Run4（`--present-vsync 1`，**对照，不是判据**）

- 头部 `present   : … present=direct/vsync`（vs run1 的 `present=direct/immediate`）⇒ 开关确实生效。
- 帧数 **157 vs 150**（vsync 没有把帧率压到 60 Hz）⇒ 本 run 的帧长（50 ms–2 s）远大于 16.7 ms，swapchain 等待**结构上不可能主导**。
- 同签名帧 Δ(Run4−Run1) = **+338.852 / −101.373 / +81.599 / −227.086 ms**（中位 −9.887）⇒ 与"vsync 无关"一致，但同样是噪声。
- 载入帧 `112`：`submits=9 (flush=3 readback=2 upload=3 present=1) targets=2` —— 与 **run1 的载入帧 107 完全相同**
  （run1 同帧也是 `submits=9`）⇒ 这点额外回读/换 target **不是 vsync 引入的**，是载入期资产上传的形状；不展开。

---

## 5. 窗口计数（Run3 · `scenario-fellow-switch` + `--profile`）

6 个 `=== profile window: … ===` 全部打出（`INVALID` 0 次）。字段口径按 `counters.md` §1.2：
`iter` = 窗口内 trampoline 块边界迭代数（精确）；`C` = `dispatch_window_calls`（`--profile` 下精确）；
`lift_dyn` = 尾调用入口数（精确，⛔ 不进闭式）；`shim exact(N=…)` = 精确 shim 调用数；`present` = `presentBreakdown()` 子桶。

| 窗口 | wall (ms) | `iter=` | `C`（次派发） | `iter−C` | `shim exact N` | `lift_dyn` | `boundary` (ms / %) | `boundary/iter` | `present` (ms, n=3) | coverage |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| s1-to-avaro | 7913.458 | 2,550,638 | 2,550,634 | 4 | 40,535 | 1,904,210 | 58.371 / 0.7% | 22.88 ns | 37.233 | 1.08× |
| s1-to-fia | 7374.445 | 2,535,903 | 2,535,899 | 4 | 40,357 | 1,894,483 | 64.214 / 0.9% | 25.32 ns | 28.748 | 1.12× |
| s2-to-avaro | 7608.734 | 2,550,189 | 2,550,185 | 4 | 40,440 | 1,904,221 | 50.699 / 0.7% | 19.88 ns | 28.178 | 1.17× |
| s2-to-fia | 7794.063 | 2,535,894 | 2,535,891 | 3 | 40,354 | 1,894,482 | 61.571 / 0.8% | 24.28 ns | 32.017 | 1.12× |
| s3-to-avaro | 7443.395 | 2,550,189 | 2,550,185 | 4 | 40,440 | 1,904,221 | 52.000 / 0.7% | 20.39 ns | 33.100 | 1.16× |
| s3-to-fia | 7821.231 | 2,535,903 | 2,535,899 | 4 | 40,357 | 1,894,483 | 65.227 / 0.8% | 25.72 ns | 37.070 | 1.08× |

（`boundary/iter` = `boundary×1e6 / iter`，是本报告**算**的；其余都是日志里的原值。）

### 5.1 闭式 / 自洽

- **闭式 `wall = lift + boundary + shim + partial + instrument + unaccounted`**：6/6 成立，偏差 **≤0.001 ms**
  （例：s1-to-avaro `493.815+58.371+7340.073+16.473+4.727+0.000 = 7913.459` vs `wall 7913.458`）。
  ⚠ 口径：`lift`/`boundary` 是**归一后**的值（`window_prof.cpp` 的 `totals()`：先按 `coverage` 把采样外推缩放到
  `wall − shim − partial − instrument` 的包络里，`unaccounted` 是定义式残差）⇒ 闭式**结构上**成立，它是账本自洽，不是独立证据。
  独立的那个数是 **`coverage` = 归一前的 `(lift_est+boundary_est)/(wall−shim−partial−instrument)`**：本 run **1.08–1.17×**，在 `[0.5, 2]` 里 ⇒ 不作废。
- `C ≤ iter`：6/6 成立，差 **3–4**（= 合成 EA 泵 / 停 / 收口迭代，`counters.md` §2 的既有口径）。
- `shim_calls ≤ C`：6/6 成立（40,354–40,535 ≪ 2.53–2.55 M）。
- `lift_dyn` 独立于 `iter`（1,894,482–1,904,221 次，逐窗口稳定在同两档）。

### 5.2 对照 `counters.md` §5.4 的验证点

| # | 验证点（counters.md） | 本轮读数 | 结论 |
|---|---|---|---|
| 1 | 每个窗口都有 `wall … iter=<N>`、`lift_dyn : <K> 次`，`--profile` 时紧接 `window-dispatch-top: … / <C> 次派发` | 6/6 都有三样 | ✅ |
| 2 | `C ≤ iter`（差 = 合成 EA 泵/停/收口，应小且可解释） | 差 3–4 | ✅ |
| 3 | `shim_calls ≤ C`（无 `--profile` 时 `shim_calls ≤ iter`） | 40,354–40,535 ≤ C | ✅ |
| 4 | `lift_dyn` 独立（不受 `iter` 约束） | 有值、不参与闭式 | ✅ |
| 5 | `sampled != 0` 且 `coverage ∈ [0.5, 2]` | sampled 39,622–39,852；coverage 1.08–1.17 | ✅ |
| 6 | 窗口标签集合相同（本场景 6 个：`s1-to-avaro … s3-to-fia`） | 6/6 同名 | ✅（单 run 内） |
| 7 | 跨 run 的计数一致性（同一二进制/脚本/appdata） | **未做第二臂** | ⚠ 未验证（本轮只要一次） |
| 8 | 两臂对照（不带 `--profile`） | **未跑** | ⚠ 未验证（不在任务书范围） |

★ **`counters.md` §5.2 的警告照旧**：这 6 个是**转场窗口**（每个 ~7.4–7.9 s），**不是** 836 ms / 10.4% 那个 8 s 窗口。
⛔ 不能拿这里的 `boundary 50.7–65.2 ms` 去冒充 836 ms 的分母；能说的是"这些窗口里 `boundary` 只占 0.7–0.9%"。

### 5.3 这一节对设计最有用的两条（附环境 caveat）

1. **`boundary`（派发/蹦床税）= 50.7–65.2 ms / 2.54 M 次迭代 = 19.9–25.7 ns/次**（`est`，1/64 采样外推）。
   它**不是** 200–400 ms 那个量级；在这 6 个窗口里它只占 0.7–0.9%。这直接支持"把 `200–400 ms` 换成 `boundary` 读数"。
2. **但这些窗口的 92–93% 是 `shim`，且其中 80%+ 是 GDI 字体**（`SelectObject` 38%，`CreateFontIndirectA` 20%，
   `DeleteObject` 20%，`GetCurrentObject` 12%；单次 ~420 µs）。这是**驱动/字体栈的病态成本**，不是派发、也不是 Present。
   ⇒ 用这些窗口算"渲染线程能赚多少"会得出错的结论；它们能证明的是**计数器可读、精确、闭式自洽**。

---

## 6. `sample` 可用性（只查，未跑任何系统级 trace）

`Get-Command <name>` 结果（2026-12-11，win32）：

| 名字 | 结果 | 说明 |
|---|---|---|
| `sample` | **MISSING** | 这是 macOS 的 `sample(1)`；本机没有（Windows 无此工具）。 |
| `wpr` | **FOUND** `C:\WINDOWS\system32\wpr.exe` [Application] | Windows Performance Recorder（ETW）。 |
| `xperf` | **MISSING** | 未装 Windows Performance Toolkit（WPT）。 |
| `dotnet-trace` | **MISSING** | 未装；且目标是原生 C++，与它无关。 |

本机替代方案（**只列命令，不执行**；`wpr`/`logman` 需管理员，且都要求机器独占）：

```powershell
# 系统级 CPU 采样（ETW，wpr 自带 profile）
wpr -start CPU -filemode
# …复现 run…
wpr -stop E:\Projects\amayui-re\.tmp\aot-efficiency\measure\baseline\cpu.etl
# 若装了 WPT：xperf -i cpu.etl -o cpu.csv  /  wpa cpu.etl

# 不落 ETL 的轻量计数（按进程）
typeperf "\Process(amayui-cli)\% Processor Time" -sc 120
Get-Counter '\Process(amayui-cli)\% Processor Time' -SampleInterval 1 -MaxSamples 120

# 会话/计数器日志
logman start amayui-cpu -p "\Processor(_Total)\% Processor Time" -si 1 -o cpu.blg
logman stop amayui-cpu
tracerpt cpu.blg -o cpu.csv -of CSV
```

- 结论：**本机没有 `sample`**；要做需求单第 3 条的 "lift/guest 拆分" 只能用 `wpr`/ETW 或仓内的
  `--profile` / `--profile-slow-frames` / `--age-profile` 仪器。本轮**没有**跑任何系统 trace（按任务书）。

---

## 7. 口径与限制（读数字前先读这一节）

1. **单次运行、非 A/B**：Run1/Run2 是**一对**（同一场景、同一二进制、同一 appdata、同一机器状态窗口），不是交错 ≥3 对、不是中位数。
   ⇒ 两者之差**不能**当 5% 判据；本报告只把它当"同一尖峰帧上的配对读数"。
2. **`--profile` 会膨胀**：`--profile`（1/4096 派发采样 + 1/64 每 shim 采样）与 `--profile-slow-frames`（每次 shim 一次取时）
   都改变墙钟。run3 的窗口 `instrument` 行给出窗口内自计时税 **3.3–5.2 ms / 7.4–7.9 s（0.04–0.07%）**——那**只是窗口 profiler 自己**的税，
   `--profile` 的整轮税没有单独量（没有 no-profile 臂）。**本报告所有 ms 都带这层税。**
3. **不同 run 之间不可作 5% 判据**：本轮机器状态明显劣化（同一帧 245–260 ms `final` → 366–432 ms click-spike → **949 ms** 本轮），
   且后台 Chrome / QQ / Battle.net 在跑（`LoadPercentage=25`）。跨 run 只能看**方向**，不能看百分点。
4. **尖峰帧的绝对 ms 是驱动停顿的函数**：`GetSurfaceLevel`/`Surface9::Release` 410–1014 ms/帧、GDI 字体 200–500 ms/帧，单次 400+ µs
   （正常 ~10 µs）。同一签名帧在不同 run 的 wall 可以差 2.4×。⇒ 本报告**没有**用尖峰 wall 推"渲染线程能省多少"。
5. **`slow-frame` 表有 32 条上限**：run1 `slow=49 listed=32 dropped=17`、run2 `slow=44 listed=32 dropped=12`、run4 `slow=50 listed=32 dropped=18`。
   本轮的 4 个尖峰**都在列**（`analysis.txt` 可核）；被丢的是尾部稳态帧。换阈值/换机器时先看 `dropped=`，别把"没列"当"不慢"。
6. **`DRAWCHP:585` / `DRAWMINIMAP:519` 不可复现**（§3.4）：本命令没有能给出这两个名字的仪器；需求单那两个数是另一套采集的，**不要**把它们当本 report 的读数。
7. **Run3 的 6 个窗口不是 836 ms/10.4% 的 8 s 窗口**（§5.2）；也不要把"窗口 `shim` 92%"当成渲染成本——那是 GDI 字体停顿。
8. **一处写入在 `measure/**` 之外**：`<bin>\plugin-bins\{HUD.BIN,manifest.json}`（3.7 KB，§1.3）；二进制字节未动。
9. 语义面：4 次成功 run 全部 `exit 0` + `stop : plugin-exit @ eip=00498AE4`；4 个存档 sha256 跑前=跑后；`insns` 与 click-spike 签名一致
   （但 `insns` 有 ~0.2% 墙钟抖动，**不作**跨 run 判据）。

---

## 8. 怎么逐字复核（命令都可直接粘）

```powershell
$b = 'E:\Projects\amayui-re\.tmp\aot-efficiency\measure\baseline'

# 运行清单 / 起止 / exit / 字节数 / sha
Get-Content "$b\run1.meta"   # run2 / run3 / run4 / run1-fail0 同形

# 4 类尖峰的 frame-ms（t_ms / 累计 insns）与 slow-frame（wall / shim / calls）
Select-String -Path "$b\run1.out" -Pattern '^frame-ms: n=(110|116|122|130) '
Select-String -Path "$b\run1.out" -Pattern '^slow-frame: n=(110|116|122|130) '
Select-String -Path "$b\run2.out" -Pattern '^frame-ms: n=(161|168|174|183) '
Select-String -Path "$b\run2.out" -Pattern '^slow-frame: n=(161|168|174|183) '

# 窗口呈现链的 submits 分量（stderr）
Select-String -Path "$b\run1.err" -Pattern '^\[gpu-submits\] frame=(110|116|122|130) '
Select-String -Path "$b\run2.err" -Pattern '^\[gpu-submits\] frame=(161|168|174|183) '

# 尖峰帧的 top-8（含 Present）：带上下文打印
Select-String -Path "$b\run1.out" -Pattern '^slow-frame: n=110 ' -Context 0,9

# Run3 的 6 个窗口（iter / lift_dyn / boundary / present / coverage / C）
Select-String -Path "$b\run3.out" -Pattern '^(=== profile window:|wall        :|lift        :|boundary    :|shim        :|  present   :|partial     :|instrument  :|unaccounted :|coverage    :|lift_dyn    :|verdict)'
Select-String -Path "$b\run3.out" -Pattern '^window-dispatch-top: s\d-'
# 只要窗口头的 "N 次派发"：
Select-String -Path "$b\run3.out" -Pattern '^window-dispatch-top: s\d-.*次派发'

# 收口行
Select-String -Path "$b\run1.out","$b\run2.out","$b\run3.out","$b\run4.out" -Pattern '^(stop|insns|frames|dispatch  :)'

# 汇总表（本报告 §3/§5 的数字都从这里抄）
Get-Content "$b\analysis.txt"
```

> `analysis.txt` = 由 `run1..4.{out}` 抽出的逐帧 / 逐窗口原行（不含任何计算），**本报告所有表格数字都能在它与 `runN.{out,err}` 里逐字查到**；
> 只有 `Δ`、`%/ns`、`中位`、`sum` 是算出来的（公式在各表下注明）。

---

## 9. 产物

| 路径（相对 `.tmp\aot-efficiency\measure\`） | 内容 |
|---|---|
| `run-lib.ps1` | 执行器（体验锁硬门 + 4 存档 sha256 前后核 + 超时只 kill 自己 pid） |
| `appdata\` | 私有 appdata（从 `.tmp/plugin-profile/appdata` 复制；源目录未改） |
| `plugin-bins\HUD.BIN` / `manifest.json` | `vortex-hud` 的分发文件（生成物，3,668 B） |
| `baseline\run1.{out,err,meta}` | SAVE23 尖峰主跑（window + `[gpu-submits]` + `--profile` + slow-frames） |
| `baseline\run1-fail0.{out,err,meta}` | 第一次 Run1（缺 HUD.BIN，exit 2；见 §1.3） |
| `baseline\run2.{out,err,meta}` | 同场景 headless 对照 |
| `baseline\run3.{out,err,meta}` | FELLOW 6 窗口（`--profile`，无 `[gpu-submits]`） |
| `baseline\run4.{out,err,meta}` | `--present-vsync 1` 对照（**不是判据**） |
| `baseline\sha-pre.txt` | 跑前 4 存档 sha256 |
| `baseline\analysis.txt` | 从 4 个 run 抽出的逐帧 / 逐窗口原行（复核用） |
| `baseline\README.md` | 本文件 |
