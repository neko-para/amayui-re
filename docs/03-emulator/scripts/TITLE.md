# TITLE.BIN

## 身份

- 清单：`dist/views/data/TITLE.BIN.txt`（839 行；头 `signature = SYS4450`、`local_vars = { 412 1 3 3 1 2 }`，行 1–3）。
  该名字在 `dist/views/data/` 里**只有一份**（没有 `$1$` / `$2$` / `$3$` 副本）。
- `script` 身份名怎么来的：`await script` 是**运行期**名字匹配（ASCII 大小写不敏感、两侧剥 `.bin`），
  判定在 `apps/emulator-lift/src/runtime/recipe.cpp` 的 `scriptNameMatches`；名字表反解不属于本文。
- 被装载的机制：历史配方里用 `await script TITLE` 当第一个门（`scripts/recipes/*.plan` 的每个文件；
  ⛔ 该批 `.plan` 已于 2026-11-27 退役删除）。
  引擎侧"谁装载 TITLE"仓里没有记录 ⇒ **待核**（本文不写剧情）。
- 结构（本文三条都靠它）：主**轮询体** `0x039C`（行 55–64：`get-input-type` + 3×`eq/jcc` + `sleep 1` + `jmp 0x39C`）；
  鼠标回调登记 `mouse-callback 10 label_00000460`（行 53 与行 451 各一次）→ **回调体** `0x0460`（行 66–69：
  `call 0x3844` / `call 0x47C` / `ret`）→ **读输入段** `0x047C`（行 71–80：`i2fc`@`0x498`、`read-mouse-pos`@`0x500`、
  `read-mouse-button`@`0x514`）；命中判定 `i12e`@`0x65C`（行 100）在**读之后**；菜单分派 `menu-dispatch`@`0x1164`（行 314）。

## 位置区间

读数出处：`docs/03-emulator/observations.md` 的 `OBS-20261116-05`（2026-11-16，macos-arm64 RelWithDebInfo；
每格 3–4 次 run 逐位相同）与 `docs/03-emulator/input-plan.md` §2.6 / §2.9 的同名表。
判据读数 = 收尾 `region` 三数（`in_use` / `surfaces` / `heap_blocks`）：点击**生效** = `117490928 / 25 / 6821`，
**没生效（基线）** = `108595152 / 21 / 6674`（`heap_blocks` ±1 容差）。

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数日期 |
|---|---|---|---|
| `[0x0460,0x0520)` | **回调体的输入段** = 吃 click 的窗口（点得进去） | 见下 ① | 2026-11-16（3/3 生效，父级复跑 +1） |
| `[0x039C,0x0460)` | 轮询体（`get-input-type` + `sleep 1` + `jmp`）：**门命中但点击无效** | 见下 ② | 2026-11-16（5/5 = 基线） |
| `[0x388C,0x38A4)` | 出口段（行 835–839），轮询期**永不执行** ⇒ 负对照 | 见下 ③ | 2026-11-16（3/3 `fired=0` + 基线） |

★ **配方侧命中率**（2026-11-16，本轮把 `scripts/recipes/*.plan` 的前缀改成位置门时取的读数）：
`[0x0460,0x0520)` 在 `se-eof` / `sn0000` / `sn0000-save` / `sn0000-save-profile` / `sn0000-quit`
**各 3 次**（同一台机器、`--present headless --skip-logo --game-dir ../../links/install`、
每份一个新 `--appdata`）⇒ **15/15 命中**：这 15 次 run 的第一道门都通过，紧跟的 `click 1186 373`
都被施加（`fired` 计的是 click 数）。⚠ 其中 3 次 run 的 `pending` 不是 0 —— 那 3 次卡在**后面的**
FELLOW/SAVE 段（与本门无关，见 `_recipe-map.md` ③-4/③-5）。
⇒ 它当"TITLE 的第一道门"是可用的；读数表在 `.tmp/reql/REQ-01M7HTXBADJC7R5CHKRJ1MMADG/report.md`。
负对照（同一轮）：把这一行换成 `0x388C 0x38A4` ⇒ `fired=0` + `pending=5` + exit 5，
`input-plan: FAIL timeout` 点名那一行（见 report）。

```bash
cd apps/emulator-lift   # ① 正例
printf 'await position TITLE 0x0460 0x0520\nclick 1070 480 left\n' > /tmp/pos-cb.plan
./out/emulator-lift-aot --present headless --skip-logo --game-dir ../../links/install \
  --appdata "$(mktemp -d)" --region-log --max-frames 400 --input-plan /tmp/pos-cb.plan
# ② 轮询体（fired=1 但 region = 基线）  ③ 负对照（fired=0 + exit 5） 分别把区间换成 0x039C 0x0460 / 0x388C 0x38A4
```

## 输入点

- **吃 click**：`[0x0460,0x0520)` —— 只到 `read-mouse-button` 的末尾（`0x514` + 3 字 = `0x520`）。
  区间取到回调后端（`[0x05D0,0x06C8)` / `[0x0778,0x083C)`）或轮询体端点都**不成立**（§2.6 读数 3）。
- **点不动**：`[0x039C,0x0460)`（轮询体）。这是"假阳性"来源：`fired=1` 但什么都没发生。
- 回调**登记点**有两处（行 53 在 `0x184` 块里、行 451 在 `0x153C` 调试菜单块里）⇒ 第 451 行那次登记之后回调仍在，
  与 `[0x0460,0x0520)` 不冲突（同一个 label）。
- 配方用的三个坐标（1280×720）与它触发的转移：
  - `1186,373` = 「はじめから」⇒ GAMESTART（`scripts/recipes/se-eof.plan:2`，用户给的坐标）。
  - `1070,480` = LoadData ⇒ 加载存档界面（`scripts/recipes/title-loaddata.plan:1`；承载脚本见 `_recipe-map.md` ③-6）。
  - `1180,640` = Quit（`scripts/recipes/sn0000-quit.plan:36`；该文件第 1 行的路径描述是"…→ 回 TITLE → Quit"）。
- 命中区候选（**形状推断，⛔ 不是语义结论**）：行 11–17 的 `cd=[0,9C,0,9C]` / `5=[44E,3E0,365,2D9,453]` /
  `69=[126,192,1E5,21F,22A]` + 行 100 的 `i12e`，若读作"5 个 156×156 的矩形，左上角 = (5[i],69[i])"，
  则上面三个坐标分别落在第 0 / 1 / 4 个矩形（**3/3 相合**）。这只是自洽，**i12e 的操作数语义未取证**。

### 5 个命中矩形 ↔ 菜单语义（下标 3 = **OPTION / Config**，2026-12-13 跑通）

框表 = 5 份 `[0, 0x9C, 0, 0x9C]`（**0x9C = 156**，闭区间）；横基准 `5=[44E,3E0,365,2D9,453]`、
纵基准 `69=[126,192,1E5,21F,22A]`；补偿四元组（`local 1`）未写 ⇒ 0。`i12e` 的 8 操作数语义见
`data/spec/chapters/60-ops-input.md` §命中查找。中心 = 左上角 + 78,+78（1280×720 参考系）：

| 0 基下标 | 左上角 | 中心 | 点它 ⇒ `call-script`（ALF 条目 = 文件名，机械读） | 证据 |
|---|---|---|---|---|
| 0 | 1102,294 | 1180,372 | `0x526b` = **GAMESTART.BIN** | 旧配方读数 `1186,373` |
| 1 | 992,402 | 1070,480 | `0x33` = **SAVE.BIN**（LoadData） | 旧配方读数 `1070,480` |
| 2 | 869,485 | 947,563 | `0x526c` = **ROOM.BIN** | `scene/INFO.ts` 的 `TITLE_ROOM` + `routes/scenario-title-room-info.ts` |
| **3** | **729,543** | **807,621** | **`0x34` = CONFIG.BIN（OPTION / 設定）** | **2026-12-13 run**（下表复现命令） |
| 4 | 1107,554 | 1185,632 | `0x37` = **QUIT.BIN** | 旧配方读数 `1180,640` + `routes/quit-at-title.ts` |

- **下标 3 = OPTION**：`menu-dispatch` 下标 3 → `label_000014f0` → `call-script 34`；ALF 条目
  `0x34` = `CONFIG.BIN`（`node -e "import('file:///…/packages/age-format/src/alf.mts').then(m=>console.log(m.readAlf('dist/install/SYS4INI.BIN').entries[0x34]?.filename))"` ⇒ `CONFIG.BIN`）。
  `CONFIG.BIN` 自己的标签循环第一支是 `call-script 0x51cc` = `CONFIG1.BIN`（默认 tab 0）⇒ 设定页；
  `CONFIG1.BIN` 的初绘里 `draw-string`（`0x204`）有 `(local-string-ptr …)` 操作数（**type 14**）
  ⇒ 走文本读原语 `sub_41B640` 的 case 14（EA `0x41B92D`，见 `defects.md#BUG-24`）。
- **下标 4 = QUIT**：`label_0000153c` 先 `call-script 37`（`0x37` = `QUIT.BIN`）；同段后面造
  「デバッグメニュー」串的代码在它之后 ⇒ 与"下标 4 = Quit"**不矛盾**（下面待核 2 降级为
  "`0x153c` 后半段是否可达"的待核）。
- ⚠ `scene/TITLE.ts` 的 `TITLE_ROOM` 在 `scene/INFO.ts`（TITLE 的 ROOM 入口），
  **OPTION 在 `scene/TITLE.ts` 的 `TITLE_BUTTONS.option`**；⛔ 两个矩形不是同一个（下标 2 vs 3）。

**复现（TITLE → OPTION → CONFIG.BIN → CONFIG1.BIN 输入环；2026-12-13 / win32 / `out/` RelWithDebInfo）**

```powershell
cd apps/emulator-lift
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\e2-option\appdata `
  --present headless --skip-logo --audio off --time-limit 180 --log-level info `
  --plugin scenario-title-option
# 判据（stderr）：driver: TITLE.BIN reached → driver: click TITLE OPTION @ (807,621)
#   → driver: CONFIG.BIN reached（pos=60）→ driver: CONFIG1.BIN reached（pos=60）
#   → driver: CONFIG1.BIN input loop reached（get-input-type；pos=936）
# 判据（stdout）：stop : plugin-exit @ eip=00498AE4（正常结局）；table misses=0；⛔ 无 decode-error
# 负对照（点 TITLE 空点 (640,400)）：driver: gate timeout (driver:config) + exit code 5（宿主 exit 2）
#   ⇒ CONFIG 门不是恒真；(807,621) 是"点中下标 3"的那一下。
# ★ 加 --age-profile <csv> 可读 `total-opcode … CONFIG1.BIN,20940,516,<count>`（516 = draw-string）。

## 待核

1. ~~**回调体的执行频次**~~ ⇒ **已由采样回答（2026-11-16）**：
   - **回调体是周期性执行的**。机制证据：`0x3844`（`i20c` + `ret`）在整份清单里**只有一处** `call`
     （行 67 = 回调体 `0x460` 的第一句）⇒ 采样落在 `0x3844` 就等于"回调体被进入过"。读数：
     `pause`+`sample` 共 40 次（run A：8×200 ms + 20×50 ms；run B：12×200 ms）里 **23 次落在 `0x3844`**，
     相邻两次采样的帧数增量 +3（50 ms 间隔）～ +12–13（200 ms 间隔，TITLE 稳态 ≈60 fps）
     ⇒ 回调体**每帧至少一次**（⛔ 不由此推 `i20c` 的语义）。
   - 但 **`[0x0460,0x0520)` 在采样里 0/40**：另外 17 次全落在轮询体 `[0x039C,0x0460)`
     （`0x39C/0x3A0/0x3BC/0x3F4/0x42C/0x448/0x454`）。⇒ **"隔 200 ms 采两次 pos 仍在区间内"这条老判据不可达**：
     `sample` 取的是**暂停点**（块边界 / Present），而 `await position` 在**读点**上判；
     TITLE 的墙钟主要花在 `0x3844`（每帧阻塞）与轮询体上，读输入段只占一帧里的极短一段。
   - 这个区间的可当门性另有读数：`await position TITLE 0x0460 0x0520` 在 2026-11-16 的 8 次 run 里
     **8/8 命中且点击被消费**（`GAMESTART.md` ① 的读数链就是从这里起步的）。
   - ⚠ 由此得到的通用口径：**判"区间能不能当门"只能跑 `--input-plan`，⛔ 不能用采样命中率否门**
     （反方向的反例在 `SN0000.md`：粗区间采样 59/95、却点不动）。
2. **5 个命中区 ↔ 菜单语义**（2026-12-13 更新）：下标 0/1/2/3/4 分别对应
   `call-script` 的 `0x526b`/`0x33`/`0x526c`/`0x34`/`0x37` = `GAMESTART`/`SAVE`/`ROOM`/`CONFIG`/`QUIT`
   （ALF 条目机械读；0/1/2/4 有旧读数，3 = 上表的 run）。⇒ 旧说法"与 `0x153C` 造「デバッグメニュー」串
   互相矛盾"**降级**：`label_0000153c` 的第一句是 `call-script 37` = **`QUIT.BIN`**（退出路径，
   `routes/quit-at-title.ts` 的判据 = guest 自己的 `ExitProcess`），造串代码在它之后。
   **待核（收窄）**：`0x153c` 后半段（造串 + `call-script 38` = `BUNKI.BIN` + `menu-dispatch global f8c52`）
   在真机上是否可达 —— QUIT 若真的退出则**不可达**，但这需要 `0x37` 的退出语义读数（本文件未取）。
3. **换屏后门何时变红**：离开 TITLE 后 `script` 身份切换的确切时刻没取过证（配方今天靠 `wait` 跨过去）。
4. **`script_sha`**：`REQ-01M7HTXBADJC7R5CHKRJ1MMADG` 判据 4 要求位置谓词带脚本字节哈希
   （汉化 `insert-after` 会移偏移），而 `await position` 今天**没有**这个参数 ⇒ 属另一单，本文不假设它存在。
