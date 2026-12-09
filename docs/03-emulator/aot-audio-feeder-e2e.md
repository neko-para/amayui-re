# AOT 音频 feeder 端到端（SAVE23 路线 · 2026-12-10 · win32）

> ★ 本文回答一个问题：**当前 AOT 产品二进制上，guest 的音频喂料函数（`sub_4B6C30`）真的被执行过吗？**
> 之前的 `aot-audio-flags` / `aot-audio-wiring` 只覆盖 CLI 接线 / 静音门 / WAV 头（`--max-frames 5`，
> boot 期无音源 ⇒ `fills=0`），**没有任何用例执行 guest 的 feeder**（`rg runAotFeederGuest apps/emulator-lift/tests` = 0）。
> 两处旁证：`tests/aot_audio_wiring.cpp:208` 断言的正是 `fills=0`；`tests/audio.cpp:14` 写明"真 feeder 目前由
> **手工 e2e** 覆盖"。本文就是那次 e2e。
> 这是 P1b（helper 去 `st`）之后、批次 4A/4B（删解释器脚手架）之后的**第一次**音频端到端 run。
>
> 日期 2026-12-10 · win32（Ryzen 7 7735H）· `RelWithDebInfo`（`windows-x64` 预设）· `LIFT_AOT_SPLIT=8` · LTO ·
> `LIFT_AOT_HOST_DEPTH_GUARD=OFF` · `--present headless` · 跑时 HEAD `2506db3f`（产品二进制 = 批次 4B 形状，
> 见 §5 第 4 条）。⛔ 本文只记观察，不改代码 / 测试 / 需求单。

## 0 结论（一屏）

- **A（首选，`--audio sdl`）成功**：3 跑全部 `exit 0` / `stop : plugin-exit @ eip=0042C895` /
  `audio     : mode=sdl device=ok` / **`fills=47 / 47 / 46`** / `underruns=0` / 日志里 `音频 feeder：…` = **0 行**。
- **B（设备无关退路，`--audio off --audio-dump`）也通**（额外 1 跑）：`mode=off device=none`、**`fills=52`**、
  `underruns=0`、WAV 落盘 2,761,232 B（48 kHz / 16 bit / 2 ch ⇒ 约 14.4 s 音频）。
- **`--audio off` 对照**（同命令、同 route）：`exit 0` / 同一个 `stop @ eip=0042C895` /
  arena 四项逐位相同 / `table misses=0` / 派发表 35224 项相同。
- **唯一不逐位相同的语义指纹项 = `frames`**：A = 387 / 388 / 407，B = 299，对照 = 289 / 291（另一次不带
  `--sound` 的对照 = 289）。这是 **`--audio sdl` 设备开关**带来的系统性节奏差，不是 guest 路线变了：
  stop EA、arena、派发表项数、table misses 全同，`insns` 只差 1.7–2.4%（见 §4）。
- **`fills > 0` 这条 gate 成立** ⇒ "AOT 的 feeder 真能跑完一刀 fill" 现在有当前树的直接证据
  （这是需求单里"删解释器 feeder 安全"那条论证缺的读数）。

## 1 命令

cwd = `E:\Projects\amayui-re\apps\emulator-lift`。每组跑前**重置私有 appdata**（⛔ 不碰 `.tmp/plugin-profile/appdata`
原件，⛔ 不写 `saves/`；实测跑完 4 个 SAVE 文件 sha256 与 pristine 逐位相同）：

```powershell
$repo = 'E:\Projects\amayui-re'
$app  = "$repo\.tmp\lift-abi-cleanup\appdata-audio"
if (Test-Path $app) { Remove-Item -Recurse -Force $app }
Copy-Item -Recurse -Force "$repo\.tmp\plugin-profile\appdata" $app
foreach ($f in '$$AGE.TMP','SAVE.BAK','RT.BAK') {
  Remove-Item "$app\Local\Eushully\天結いキャッスルマイスター\$f" -Force -ErrorAction SilentlyContinue
}
# 自检：SAVE 下必须四个都在（SAVE23.DAT / SAVE23.STH / SAVE.DAT / RT.DAT）
Get-ChildItem "$app\Local\Eushully\天結いキャッスルマイスター\SAVE" -Name |
  Where-Object { $_ -in 'SAVE23.DAT','SAVE23.STH','SAVE.DAT','RT.DAT' }
```

**A（首选：真声卡，`--audio sdl`）—— 3 跑**

```powershell
$env:LIFT_AUDIO_TRACE = '1'      # 逐刀 `feeder fill` 行；只作读数，不作判据
.\out\amayui-cli.exe `
  --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install `
  --appdata ..\..\.tmp\lift-abi-cleanup\appdata-audio `
  --present headless --skip-logo --sound --audio sdl `
  --time-limit 180 --log-level info --plugin scenario-save23-field `
  *> ..\..\.tmp\lift-abi-cleanup\audio-e2e\runA-1.log   # A-2 / A-3 同命令，只换日志名
Remove-Item Env:LIFT_AUDIO_TRACE
# exit code 用 $LASTEXITCODE 收（3 跑全 0）
```

**B（退路：无声卡，`--audio off` + `--audio-dump`；同样起真 feeder 线程）—— 1 跑（附加对照）**

```powershell
.\out\amayui-cli.exe `
  --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install `
  --appdata ..\..\.tmp\lift-abi-cleanup\appdata-audio `
  --present headless --skip-logo --sound --audio off `
  --audio-dump ..\..\.tmp\lift-abi-cleanup\audio-e2e\audioB.wav `
  --time-limit 180 --log-level info --plugin scenario-save23-field `
  *> ..\..\.tmp\lift-abi-cleanup\audio-e2e\runB-dump.log
```

**对照（`--audio off`，同 route）—— 2 跑**

```powershell
# C-1：与 A 只差音频两参 → 语义指纹的主对照
.\out\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install --appdata ..\..\.tmp\lift-abi-cleanup\appdata-audio `
  --present headless --skip-logo --sound --audio off `
  --time-limit 180 --log-level info --plugin scenario-save23-field `
  *> ..\..\.tmp\lift-abi-cleanup\audio-e2e\runC-off-sound.log

# C-2：连 --sound 也不给（分解 "声卡 / 音频引擎" 两个因素）
.\out\amayui-cli.exe ...  --audio off  （其余同上）  *> ..\..\.tmp\lift-abi-cleanup\audio-e2e\runC-off-nosound.log
```

- `--plugin scenario-save23-field` 自带 `bootToTitle` → `loadSave(23)` → `FIELD.BIN` → move/click (640,550) →
  **点击后 +8000 ms 存活** → `t.exit(0)`（`scripts/plugins/routes/scenario-save23-field.ts:243-260`）。
- `--time-limit 180` 只是**上限**：插件自己先退出。A-1 / A-2 的 `tokenhold` span ≈ 13 s（12994 / 13116 ms；
  A-3 与对照档没打这一行），但那是**音频 token 记账窗口**，不等于 FIELD 之后的墙钟、也不等于音频起播时刻
  （音频在 boot / 标题期就可能开始）⇒ **不要**用 span 去换算 per-fill 间隔（§3 的解释同理）。
- 日志落点：`.tmp/lift-abi-cleanup/audio-e2e/`（6 份 `.log` + `audioB.wav`；`.tmp/` 是 gitignored 现场）。

## 2 原始读数

### 2.1 gate 项（逐跑）

| run | 音频参数 | exit | `stop` | `audio :` 摘要 | `fills` | `音频 feeder：` 错误 |
|---|---|---:|---|---|---:|---:|
| A-1 | `--audio sdl` | 0 | `plugin-exit @ eip=0042C895（正常结局）` | `mode=sdl device=ok muted=0` | **47** | 0 |
| A-2 | `--audio sdl` | 0 | 同上 | `mode=sdl device=ok muted=0` | **47** | 0 |
| A-3 | `--audio sdl` | 0 | 同上 | `mode=sdl device=ok muted=0` | **46** | 0 |
| B | `--audio off --audio-dump` | 0 | 同上 | `mode=off device=none … dump=…audioB.wav` | **52** | 0 |
| C-1 | `--audio off` | 0 | 同上 | 无 `audio :` 摘要行（引擎未 begin；`services` 行是 `audio=off`） | —（无 feeder） | 0 |
| C-2 | `--audio off`（无 `--sound`） | 未捕获 | 同上 | 同上 | —（无 feeder） | 0 |

6/6 都有前置行 `load-save: reached FIELD.BIN (slot 23)`（route 本身是活的）。

### 2.2 读数（⛔ 不作 gate）

| run | `fill_bytes` | `mixed` | `played` | `notify` | `underruns` | `fill_max_ms` | `fill_slow` | `fill_overlapped` | `fill_witnessed` | `guest_silence_fills` | `gen_overflow` |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| A-1 | 3,458,400 | 2,511,360 | 2,492,160 | 47 | 0 | 36.32 | 0 | 5 | 42 | 5 | 0 |
| A-2 | 3,458,400 | 2,536,320 | 2,517,120 | 47 | 0 | 31.50 | 0 | 5 | 42 | 5 | 0 |
| A-3 | 3,362,400 | 2,474,880 | 2,455,680 | 46 | 0 | 26.05 | 0 | 5 | 41 | 5 | 0 |
| B | 3,848,850 | 2,761,188 | 2,761,190 | 52 | 0 | 40.69 | 0 | 7 | 45 | 6 | 0 |

- 不变式成立：`fill_witnessed (42 / 42 / 41 / 45) <= fills (47 / 47 / 46 / 52)`；
  `fills − fill_witnessed = guest_silence_fills`（5 / 5 / 5 / 6）—— 与 `host/audio.h` 的记账一致。
- A 档逐刀 `total`（`LIFT_AUDIO_TRACE`，A-1 / A-2 有 trace；A-3 没开 trace）：
  A-1 `n=47 median=15.79 p90=25.46 max=36.32 ms`；A-2 `n=47 median=15.52 p90=21.00 max=31.50 ms`
  —— 与摘要行的 `fill_max_ms` 一致，`total > 100 ms` **0 刀**。
- B 的 dump：`audioB.wav` = 2,761,232 B；RIFF/WAVE、`fmt` 16、2 ch、48,000 Hz、16 bit
  ⇒ 数据段 ≈ `played`（2,761,190）+ 42 B 头。⇒ **文件 sink 收到的是真音频数据，不是 0 字节**。

### 2.3 语义指纹（与 `--audio off` 对照）

| 项 | A-1 | A-2 | A-3 | B | C-1 | C-2 |
|---|---:|---:|---:|---:|---:|---:|
| `stop` EA | 0042C895 | 0042C895 | 0042C895 | 0042C895 | 0042C895 | 0042C895 |
| arena `in_use` | 108,905,472 | 108,905,472 | 108,905,472 | 108,905,472 | 108,905,472 | 108,905,472 |
| arena `peak` | 118,762,248 | 118,762,248 | 118,762,248 | 118,762,248 | 118,762,248 | 118,762,248 |
| `surfaces` | 283 | 283 | 283 | 283 | 283 | 283 |
| `heap_blocks` | 19,843 | 19,843 | 19,843 | 19,843 | 19,843 | 19,843 |
| `table entries` / `misses` | 35,224 / 0 | 35,224 / 0 | 35,224 / 0 | 35,224 / 0 | 35,224 / 0 | 35,224 / 0 |
| `dispatch total` | 64,350,424 | 64,492,619 | 65,391,955 | 61,548,067 | 61,439,095 | 61,250,585 |
| `insns` | 4.0017e9 | 4.0036e9 | 4.0239e9 | 3.9403e9 | 3.9338e9 | 3.9293e9 |
| `frames` | **387** | **388** | **407** | **299** | **291** | **289** |

- 派发表 / arena / stop 的键**逐位相同**；`table misses` 全 0。
- `frames` 的 A vs B/C 差异**不是**噪声：A 内部 387/388/407（同一档内也抖 ±5%），B/C 289–299。
  两个对照（带 / 不带 `--sound`）都在 289–291 ⇒ 差异跟随 **`--audio sdl` 设备开关**，不跟随 `--sound`、
  也不跟随 feeder 是否在跑（B 起了 feeder，frames 仍 ≈ C）。

## 3 与 2026-11-18 历史读数的关系（`audio.md` §5）

2026-11-18（同机 win32 / `--audio sdl --sound` / `.tmp/sc0000/load01.plan` 的 SC0000 配方 / 240 s）：
`fills=387 / 413 / 391`、`underruns=0`、`fill_slow=0`、`fill_max_ms=52.66–72.63`、`device=ok`。

| 量 | 2026-11-18（§5） | 本次（A-1..3） | 能不能比 |
|---|---|---|---|
| `fills` | 387 / 413 / 391（240 s 窗口） | 46 / 47 / 47（插件退出前的短窗口） | ⛔ 不能按比例算；窗口/场景都不同 |
| `underruns` / `fill_slow` | 0 / 0 | 0 / 0 | ✅ 同向 |
| `fill_max_ms` | 52.66–72.63 | 26.05–36.32 | ⛔ 场景 / 构建（§5 是 `split8-O2` LTO OFF，本次 LTO）不同，不是平台差 |
| `device` | ok | ok | ✅ |
| `fill_overlapped` | 6 | 5 | 读数，不好比 |
| `stop` | `time-limit`（跑到 240 s） | `plugin-exit`（插件 8 s 存活后自己退） | 口径不同，正常 |

⇒ **两条读数是同一个仪表、同一类结论**（AOT feeder 在真声卡上跑过、零 underrun），**不是**同一个场景的复测；
⛔ 不要把 §5 的 240 s 数字与本次的短窗口数字相减当回归。§5 的配方（`.plan`）已随 `--input-plan` 于 2026-11-27 退役，
本次改用 JS 插件 route（等价于"到 FIELD 后继续跑一段"）。

## 4 判据：哪些是 gate、哪些只是读数

**gate**

1. `stop : plugin-exit` + `exit (code 0)`（6/6；其中 5 跑另有进程退出码捕获 = 0 —— C-2 的退出码没接住，
   但同一行 `plugin: exit (code 0)` 在）。
2. 日志里 `audio     : mode=…` 摘要行（A = `mode=sdl device=ok`；B = `mode=off device=none`）。
3. **`fills > 0`** —— "guest 真的执行了 feeder"的唯一直接证据；A 46–47、B 52。
4. 日志无 `音频 feeder：…` 行（`aot_feeder.cpp:58/76/80` 的三种停机文案）；6/6 = 0 行。
5. 语义指纹与 `--audio off` 对照一致 —— **部分成立**：`stop` EA / arena 四项 / `table misses` / 派发表项数
   逐位相同；**`frames` 不逐位相同**（§2.3）。⇒ 本 route 上 `frames` 不能当 gate（墙钟驱动的 plugin 窗口，
   且 `--audio sdl` 设备本身会改宿主侧节奏）；能当 gate 的是"到达同一个终止点 + 同一份 arena / 表状态"。
   ⚠ 若要 `frames` 逐位可比，需要一条**定帧**（`--max-frames`）或定量的 route —— 本次没做，见 §5 第 3 条。

**读数（⛔ 不作 gate）**：`underruns` / `fill_max_ms` / `fill_bytes` / `mixed` / `played` / `notify` /
`fill_overlapped` / `fill_witnessed` / `guest_silence_fills` / `insns` / `dispatch total` / `tokenhold`。
理由：这些量随墙钟、调度、场景窗口变；`insns` 在 AGENTS §12.6 已写明有 ~0.2% 抖动（本次 A vs C 差 1.7–2.4%，
比抖动大，但它不是"guest 路线变了"的证据 —— stop/arena/表全同）。

## 5 限制

1. **只跑了 A（有声卡）**。本机声卡正常（`device=ok`），B 是**附加**的设备无关对照（1 跑），不是为了绕开故障。
2. **时长**：`--time-limit 180` 没有生效为"跑满 180 s" —— 插件在 FIELD 后 8 s 自己 `exit`。
   `fills` 因此是**短窗口**的数（窗口 = 音频起播 → 插件退出，总长未单独计时），
   ⛔ **不能**与 §5 的 240 s 配方按比例比较。想拿满窗口读数要改 route（不是改代码）。
3. **`frames` 的系统性差异**（A ≈ 387–407 vs B/C ≈ 289–299）**原因未查**。已排除：`--sound`（C-1/C-2 都 ≈ 290）、
   feeder 是否运行（B 起了 feeder，仍 ≈ 299）。相关性只指向 **SDL 音频设备被打开**（`--audio sdl`）。
   这可能只是宿主侧帧节奏 / 计时精度差异，也可能是 guest 侧看到 `Play` 状态后的循环节奏 —— **本次没有取证，
   不写结论**。要定性：拿同一条 route 加 `--max-frames` 定帧重跑，比 `frames / insns` 的定帧读数。
4. **构建产物不是 HEAD 的逐位产物**（跑前已查明，按纪律**不重建**）：
   - `out/amayui-core.dll` = 2026-12-10 03:34:58；`out/aot/lift_aot.part*.ll` = 03:33:23。
   - HEAD 在其后多了 **4C**（`ae7aa28f`，产品侧 = 注释清理 + 一条 `fault_diag` 诊断字符串；另有测试 / 夹具的
     措辞与注释改动）与 docs 提交 `2506db3f`。
     证据：DLL 含 4B 引入的 `owner     : cpu.host=this` 字面量、不含 4B 前的 `cpu.machine=nullptr`；
     DLL 含 4C 前的 `解不出来 / 没有宿主服务`、不含 4C 后的 `没有宿主服务 / 解码器不可用`
     ⇒ **二进制 = 批次 4B 语义**，缺的只是注释与一条诊断文案。
   - `ninja -n` 报 342 步 dirty（4C 的注释改动触发重编）⇒ 下一次构建会重编；**本次没有重建**。
   - ⇒ 本文读数对"4B 的产品语义"成立；4C 不含行为改动（除 fault 报告的一句话），但严格说**不是 HEAD 位对位**。
5. `LIFT_AUDIO_TRACE` 只对 A-1 / A-2 开了（逐刀行让日志涨到 ~3.5 万行 / 4.2 MB）；A-3 没开，所以 A-3 只有摘要行读数。
6. 本次没有跑 `aot-audio-flags` / `aot-audio-wiring` / 任何 CTest（AGENTS §18：只跑改动面；本次没有改代码）。

## 6 怎么查 / 怎么复现

- 原始日志：`.tmp/lift-abi-cleanup/audio-e2e/runA-{1,2,3}.log` · `runB-dump.log` ·
  `runC-off-{sound,nosound}.log` · `audioB.wav`。
- 摘要行一眼看：`Select-String -Path <log> -Pattern '^(stop|frames|region|table|audio)\s*:'`。
- 逐刀：`Select-String -Path <log> -SimpleMatch '[audio] feeder fill'`（⚠ PowerShell 的 `-Pattern` 把 `\a` 当
  响铃字符，必须用 `-SimpleMatch`）。
- 重跑：§1 的命令；每组跑前重置 `appdata-audio`（§1 第一段）。`fills > 0` + 无 `音频 feeder：` 是唯一硬判据。
