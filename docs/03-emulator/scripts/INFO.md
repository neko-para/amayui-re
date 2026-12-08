# INFO.BIN

> ★ **本文件的数值一律按十六进制读**（AGE 脚本视图的口径）：`global-int` 的 id、立即数、`label_%08x`
> 地址都是 hex。屏幕坐标的十进制只出现在括号 / 用户口径里（`(1239,680)` = `(0x4D7,0x2A8)`）。
> ★ `label_%08x` = 指令网格地址，**不是**字节偏移；算法见 `README.md`（首条指令 @ `0x3C`，
> `pos = 0x3C + Σ(4 + 8×操作数个数)`）。本文全部地址由 `tools/script-positions.mjs` 的 `gridOf()`
> 对 `dist/install/INFO.BIN` 现算（命令见 §身份 的「怎么复现」）。
> ★ **证据等级**：§位置区间 的**区间**仍是静态候选；但 2026-12-05 的 run（`scenario-title-room-info`）
> 已跑通 **TITLE → ROOM → INFO → INFOIT → INFO → ROOM** 整条链（每一步的读输入窗口门都命中、
> `INFOIT` 回 `INFO`、`INFO` 回**父帧 ROOM**）—— 读数见 §运行读数。⚠ 只覆盖这条链的入口 / 返回；
> §位置区间 A–D 各自的门命中 / 负对照仍未逐条跑。

## 身份

- 清单：`dist/views/data/INFO.BIN.txt`（949 行；**658 条指令**；头 `signature = SYS4450`）。
  `dist/views/data/` 里同名清单**只有一份**（没有 `$N$` 变体）；8 个 `INFOxx.BIN` 是**另外的脚本**。
- ALF 条目名 = **`INFO.BIN`**。⚠ 下标随安装 / 补丁变 ⇒ 本文与插件侧只写**脚本名**，
  ⛔ 不写 ALF 下标、⛔ 不写 `call-script` 编号。
- `script` 身份名怎么来的：宿主 / 插件按 **marker 文件名**匹配（`INFO.BIN`），⛔ 不按 ALF 下标。
- **进入：MENU 与 ROOM 走同一个脚本入口**（都只是调起 `INFO.BIN`；谁在下面一帧不同）：
  - **FELLOW 左菜单「情报」**：FELLOW 命中项下标 `0x49`（左菜单第 2 项）⇒ 写 `global f801a = 1`
    （菜单码；`FELLOW.BIN.txt:1368`）\+ `local 3f4 = 1`（`:1369`）⇒ 退出 FELLOW ⇒
    `MENU.BIN` 的 `menu-dispatch (global-int f801a)`（`MENU.BIN.txt:52`）看到 `f801a > 0` ⇒ 重分派
    ⇒ 调起 `INFO.BIN`（`MENU.BIN.txt:59`）。
  - **ROOM 的「情報」项**：ROOM 的 hittest 第 4 项直接调起 `INFO.BIN`（`ROOM.BIN.txt:456`）。
    没有 `f801a`、没有参数通道（`call-script` 只有 1 个操作数，见 `data/spec/chapters/60-ops-frame.md`）。
- **不是 `SYSTEM4` 的屏号表成员**：`SYSTEM4` 的屏号表只有 `2/3/4/6/7/8`（+`1` = ADV），
  `INFO` 不在其中（`SYSTEM4.BIN.txt:426-467`）⇒ **写 `global 0` 换不到 INFO**；进 INFO 只有脚本调用。
- **`INFOIT` 是它用 `call-script` 起的子帧**：
  - `INFO` 先写 `global 708001 = 光标行 − 1`（`:327`），再按 8 个值分派：
    行 1..8 对应 8 个 `INFOxx.BIN` 子脚本（`INFOVO` / `INFOCH` / `INFOEN` / **`INFOIT`** / `INFOOF` /
    `INFOPL` / `INFOSK` / `INFOBA`）；`708001 == 3`（第 4 行）就是 `INFOIT.BIN`（`:346-348`）。
  - `INFOIT` 用 `exit` 回父帧 `INFO`，并回填 `global 708002`（光标行）；`INFO` 回归后用
    `mov (local-int 106) (global-int 708002)` 恢复光标（`:376`）。**两边都不写 `global 0`**。
- 结构：所有鼠标读都在 **`mouse-callback 32`**（opcode `0xCC`；视图的 `32` 是 hex ⇒ 轮询间隔
  `0x32` = 50 ms）的回调体 `label_0000064C` @ `0x64C`（`:72`）里；主轮询体是
  `get-input-type` + `sleep 0` + `jmp`（`:80-87`），**一个鼠标都不读** ⇒ 不给输入就什么都不会发生。
- 怎么复现（静态；一次算出本文全部地址）：
  ```powershell
  node --input-type=module -e 'const fs=await import("node:fs"); const m=await import("file:///E:/Projects/amayui-re/tools/script-positions.mjs"); const p=await import("file:///E:/Projects/amayui-re/tools/lib/patch.mjs"); const b=new Uint8Array(fs.readFileSync("E:/Projects/amayui-re/dist/install/INFO.BIN")); const g=m.gridOf(p.disassemble(b)); for(const w of [0x64c,0x684,0x6ec,0x798,0x7dc,0x1168,0x11c0,0x1218,0x14dc,0x3a50,0x3cb0]){const i=g.addr.indexOf(w); console.log("0x"+w.toString(16), i>=0?("ok len="+g.len[i]+" | "+g.rows[i]):"NOT-FOUND");} console.log("instrs="+g.rows.length,"last="+g.addr[g.addr.length-1].toString(16));'
  # 读数（2026-12-05 / win32）：0x798 ok len=68 | i12e … · 0x3cb0 ok len=4 | exit
  #   0x1218 ok len=28 | sub (global-int 708001) (local-int 106) 1 · instrs=658 last=3cb0
  # （这行是**静态网格**读数，不是 run）
  ```

## 位置区间（候选表：run 只覆盖入口 / 返回，负对照未跑）

> ⚠ **本表的"区间"仍是静态候选**：2026-12-05 的 run（§运行读数）验证了读输入窗口（A）与行分派 /
> 返回（D / 退出）的**门命中 + 动作被消费**；但**负对照**（点框外 / 只 resume 不动鼠标 / 不先 move
> 直接点）仍未逐条跑 ⇒ ⛔ 不要把它写成"全部已转正"。

| 区间 `[lo,hi)` | 是什么 | 静态证据（`INFO.BIN.txt`） | 复现命令 | 状态 |
|---|---|---|---|---|
| `[0x684,0x70C)` | **回调体的读输入段**（`i2fc` @`0x684` + `read-mouse-pos` @`0x6EC` + `read-mouse-button` @`0x700`）——插件的推荐门 | `:96` / `:102` / `:103` | 见下「A. 读输入门」 | **静态候选（未过 run 判据）** |
| `[0x798,0x7DC)` | **唯一一条 `i12e`**（opcode `0x12E`，68 B）：9 项 = 1 戻る + 8 菜单行 | `:111`；下一条 `0x7DC` = `:112` `mov (local-int 10e) (local-int 101)` | 见下「B. hittest」 | **静态候选（未过 run 判据）** |
| `[0x1168,0x11E0)` | **戻る（box 0）被消费**：`eq 113 106 0` ⇒ `play-sound-effect` / `i0b5` / `mov (local-int 2) 1`（主轮询退出） | `:314-320`（`0x1168` 的 `eq`，`0x11C0` 的 `mov 2 1`） | 见下「C. 戻る正门」 | **静态候选（未过 run 判据）** |
| `[0x11E0,0x14DC)` | **8 行分派**：写 `global 708001 = 106−1`（`0x1218`）+ 8 路 `eq` / `call-script`；末尾用 `global 708002` 恢复光标（`:376`） | `:322-377`；`0x11E0` 的 `play-sound-effect`，`0x14DC` 的 `ret` | 见下「D. 行分派」 | **静态候选（未过 run 判据）** |

**⛔ 不要当门**：`0x3A50`（`eq (local-int 113) (global-int 0) 0`）只是"要不要淡出"的判据
（`:916` 起），**不是**返回目的地；`0x3CB0` 的 `exit` 是结果不是门。

**复现（逐字照抄 `apps/emulator-lift/scripts/plugins/README.md` 的私有 appdata 口径，⛔ 不写 `saves/`）**：

```powershell
# 0) 带控制层的实例（窗口档；--appdata 必须是副本）
node tools/emu-ctl.mjs list --json
node tools/emu-ctl.mjs pause
node tools/emu-ctl.mjs sample --json

# A. 读输入门：停在 INFO 的读输入段（先 move 再 resume 一拍）
node tools/emu-ctl.mjs move 850 340      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs sample --json     # 期望 script=INFO.BIN、pos ∈ [0x684,0x70C)

# B. hittest：move 到道具行 / 戻る上，各放行一拍，看 pos 是否落进 [0x798,0x7DC)
node tools/emu-ctl.mjs move 850 340      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs move 1239 680     ; node tools/emu-ctl.mjs resume --for-ms 60

# C. 戻る正门：move → click → resume；本地池 2 无法从插件读，用"回父帧"当消费判据
node tools/emu-ctl.mjs move 1239 680     ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs click 1239 680    ; node tools/emu-ctl.mjs resume --for-ms 300
node tools/emu-ctl.mjs sample --json     # 期望 script 变成父帧（MENU.BIN / ROOM.BIN）

# D. 行分派（第 4 行 = INFOIT）：点后脚本应变 INFOIT.BIN，global 708001 应 = 3
node tools/emu-ctl.mjs move 850 340      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs click 850 340     ; node tools/emu-ctl.mjs resume --for-ms 300
node tools/emu-ctl.mjs global-get --kind int --index 0x708001   # 期望 3
node tools/emu-ctl.mjs sample --json                            # 期望 script=INFOIT.BIN
```

**转正判据**：① 门命中（`sample` / `ctx.at` 计数 > 0）；② 动作被消费（`sample` 的 script 变
`INFOIT.BIN` / 父帧脚本，或 `global 708001 == 3`）；③ 负对照不命中（只 `resume` 不动鼠标 /
点 `(850,340)` 之外的空白 / 不先 move 直接点）。

## 运行读数（2026-12-05 / win32 / headless）

> ★ **第一次 run 读数**（判据 = 整条链每步命中"下一步的读输入窗口"，最后一步回 `ROOM.BIN`）。
> 命令（cwd = `apps/emulator-lift`；私有 appdata，⛔ 不写 `saves/`）：
>
> ```powershell
> .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\info\appdata `
>   --present headless --skip-logo --audio off --time-limit 180 --plugin scenario-title-room-info `
>   2> ..\..\.tmp\info\run.stderr.txt 1> ..\..\.tmp\info\run.stdout.txt
> # 读数（2026-12-05）：exit 0；stdout `stop      : plugin-exit @ …（正常结局） — plugin: exit (code 0)`
> ```
>
> 驱动 = `apps/emulator-lift/scripts/plugins/routes/scenario-title-room-info.ts`；每步 = 在**读输入窗口**
> 上 `move` → 等 200 ms → 在同一窗口上 `click`（区间真源 = `tools/script-positions.json` 的
> `ROOM_READ_INPUT_*` / `INFO_READ_INPUT_*` / `INFOIT_READ_INPUT_*`；视图行旁证见 §位置区间）。
>
> | 步 | `driver:` 读数（stderr） | `pos`（十进制 = 视图 label） |
> |---|---|---|
> | TITLE（boot） | `TITLE.BIN reached（boot:title 门）` | — |
> | TITLE → ROOM | `ROOM.BIN reached（读输入窗口；pos=2700）` | 2700 = `0xA8C`（`read-mouse-pos`） |
> | ROOM → INFO | `INFO.BIN reached（读输入窗口；pos=1668）` | 1668 = `0x684`（`i2fc`） |
> | INFO → INFOIT | `INFOIT.BIN reached（读输入窗口；pos=1648）` | 1648 = `0x670`（`i2fc`） |
> | INFOIT → INFO | `INFO.BIN reached（returned from INFOIT；pos=1668）` | 1668 = `0x684` |
> | INFO → **父帧** | `ROOM.BIN reached（returned from INFO；pos=2700）` | 2700 = `0xA8C` |
>
> ⇒ **父帧 = ROOM 的正对照成立**：同一份 `INFO.BIN` 从 ROOM 进来、`exit` 回 **ROOM**（`INFOIT` 的
> `exit` 回 INFO）。窗口档（`--present window --present-hidden` + 控制层 click / screenshot）抓帧：
> `.tmp/info/info.png`（INFO）/ `infoit.png`（INFOIT）/ `back-room.png`（返回后的 ROOM）；三张截图里
> 第 4 行「道具」与右下「戻る」的位置与 §输入点 的矩形一致（`(850,340)` / `(1240,681)`）。
>
> ★ **两条踩坑（已写进驱动，⛔ 不要重犯）**：
> ① **进屏后不能马上点**：ROOM / INFO 的 `mouse-callback` 在暗转（`i24e 10001` + `wait` + `poll-input`）
>    与建表**之后**才登记（`ROOM.BIN.txt:132`、`INFO.BIN.txt:72`）。实测在 `ROOM.BIN` 的 `pos=0x3C`
>    与 `pos=0x9C4`（= 回调登记行）上点，30 s 都等不到 `INFO.BIN`（输入落进 `poll-input` 被丢掉）。
> ② **静态屏的"按下不放开"**：宿主 click 的抬起闸门除了"2 个按键电平读点 / 500 ms"之外，还要
>    **按下之后跨过 +2 个 Present 帧**（`PointerCore::kCallbackFramesBeforeRelease`；帧线 =
>    `presenter.frameCount()`）。**ROOM** 按下不改变画面 ⇒ 不重画 ⇒ Present 帧不前进 ⇒ **抬起永不放行**。
>    实测：`local 6`（按钮电平）从按下起跨 8 个回调一直是 1；`emu-ctl sample` 的 `screen.frame` 在
>    ROOM 稳态停在 525、控制层立即队列深度从 2 涨到 5（队首 click 永不落地）。
>    驱动用 **frame kick**（移到屏外空点 `(640,400)` 再移回目标：hover 下标变化 ⇒ 重画 ×2 ⇒ 抬起在
>    移回之后落地）解决；**INFO 的行 / INFOIT 的戻る 按下就触发重画** ⇒ 松开自己落地、驱动跳过 kick；
>    TITLE 是动画屏（每帧 Present）⇒ 不需要 kick。

## 输入点

### FELLOW `(100,110)`：菜单「情报」（要 `global f8075 ≠ 0` 才在命中表里）

- FELLOW 的 hittest 只有一个 `i12e`（`FELLOW.BIN.txt:330`）；**项数是条件值**：
  - `global f8075 == 0`（菜单关）⇒ 项数 `0x42` = 66（`:192` 的 `mov (local-int 0) 42` + `:193` 的
    `jcc f8075`）⇒ `(100,110)` **不命中任何框**；
  - `global f8075 ≠ 0`（菜单开）⇒ 项数 `0x50` = 80（`:194` / `:200-201`）⇒ `(100,110)` 命中
    **index `0x49`**：框 `[0,0x9A,0,0x20]`、`bx = 0x1A`、`by = 0x5D` ⇒ 屏上闭区间
    `26..180 × 93..125`（`(100,110)` 在带内）。
- 命中后 FELLOW **只写菜单码**：`mov (global-int f801a) (local-int 51a)`（`:1368`）⇒ `f801a = 1`；
  再 `mov (local-int 3f4) 1`（`:1369`）退出 FELLOW。**不写 `global 0`**。
- `MENU.BIN` 打开时写 `f8075 = 1`（`MENU.BIN.txt:26`），关闭时清 0（`MENU.BIN.txt:199`）
  ⇒ 菜单开着时 FELLOW 的命中表才有这 8 项。
- 菜单 8 项的几何（`FELLOW.BIN.txt:166-173` 的框表 + `:190`/`:191` 的两条基准平面：
  `bx = 0x1A`、`by = [0x3C, 0x5D, 0x7E, 0x9F, 0xC0, 0xE1, 0x102, 0x123]`）：`x ∈ [0x1A,0xB4]`、
  `y ∈ [0x3C+0x21k, 0x5D+0x21k]`（k = 0..7）；`(100,110)` 是 k = 1（「情报」）。
- ⚠ 这条链依赖 `f8075 ≠ 0` 的**当时值**；本文没有 run 读数（见 §待核 1）。

### ROOM `(950,560)`：同一个脚本入口，但不是同一条链

- ROOM 的 hittest 第 **4** 项：框 `[0,0x10F,0,0x4C]`、`bx = 0x36B`、`by = 0x20B`
  ⇒ 屏上 x `0x36B..0x47A`（875..1146）、y `0x20B..0x257`（523..599）；
  `(950,560)` = `(0x3B6,0x230)`：`dx = 0x4B ∈ [0,0x10F]`、`dy = 0x25 ∈ [0,0x4C]` ⇒ 命中 4。
- 动作 = 闪白后调起 `INFO.BIN`（`ROOM.BIN.txt:456`）；**没有 `f801a`、没有 `global 0`**。

### INFO `(850,340)`：道具行第 4 行 ⇒ 写 `global 708001 = 3` ⇒ `INFOIT`

- 8 个菜单行：框 `[0,0x197,0,0x38]`、`bx = 0x324`、`by = 0x90 + 0x38·k`（k = 0..7）
  ⇒ x `0x324..0x4BB`（804..1211）、y `[0x90+0x38k, 0xC8+0x38k)`；
  `0x90` = 144、`0xC8` = 200，行高 `0x38` = 56。
- `(850,340)` = `(0x352,0x154)`：`0x154 = 0x138 + 0x1C` ⇒ 落在 **k = 3**（第 4 行，y 312..367）。
- 分派：`:327` 先 `sub (global-int 708001) (local-int 106) 1`（`106` = 命中行号，0 = 戻る）
  ⇒ `708001 = 3`；再由 `:346-348` 的 `eq … 3` 调起 `INFOIT.BIN`。
- ⛔ **不是** `call-script` 编号驱动：`708001` 是"第几行 − 1"，脚本名由这条全局决定。

### 右下「戻る」`(1239,680)`：命中 box 0 ⇒ 回**父帧**

- 框 `[0,0x3B,0,0x3B]`、`bx = 0x4BA`、`by = 0x28B` ⇒ 半开区间
  **x ∈ [0x4BA,0x4F6)、y ∈ [0x28B,0x2C7)**（闭区间 0x4BA..0x4F5 × 0x28B..0x2C6 = 1210..1269 × 651..710）。
- 绘制同矩形：`draw-texture … 49 49 4b3 284`（`:736`）⇒ dst `(0x4B3,0x284)`、尺寸 `0x49×0x49`；
  命中框 = 贴图每边内缩 7 px（0x4B3+7 = 0x4BA、0x4B3+0x49−7 = 0x4F5）。
- 点击分派：`:314-320` 的 `eq (local-int 113) (local-int 106) 0` 为真（停在戻る）⇒
  `mov (local-int 2) 1`（`:319` / 地址 `0x11C0`）⇒ 主轮询 `:82` 的 `2 == 1` 分支 ⇒ 淡出段
  `0x3A50` ⇒ `exit`（`0x3CB0`）。
- **返回目的地 = 父帧**：ROOM 路径下是 `ROOM.BIN`；FELLOW 路径下是"调起 INFO 的那一帧"。
  ⚠ 静态链上 FELLOW **已在进 INFO 前退出**，调起 INFO 的是 `MENU.BIN` ⇒ 父帧是 `MENU.BIN`，
  不是 FELLOW（见 §返回语义 与 §待核 2）。
- **hover 不是可选项**：`106`（当前光标行）只在"鼠标位置变化"时重算（`:106-119`：
  `ne 113 10e 101` / `ne 114 10f 102` / `jcc` 跳过整段）⇒ 点之前必须先 `move` 到按钮上，
  且 `move` 与 `click` 用**两个不同点**（都落在框内），保证重算 + 命中。
- 坐标真源 = `apps/emulator-lift/scripts/plugins/lib/scene/INFO.ts`（1280×720；⛔ 不在消费方另抄一份）。

## 返回语义：**帧链**，不是整型目的地

| 问题 | 结论 | 证据 |
|---|---|---|
| `INFO` 回哪 | `exit`（opcode `0x2`）⇒ **当前帧记的「父帧号」**（不是"弹栈顶"） | `INFO.BIN.txt:949`；`data/spec/chapters/60-ops-frame.md:115-132` |
| 父帧是谁写的 | `call-script`（`0x3`）装帧时写"父帧候选 ← 调用时的帧号"；子帧号 = 父帧号 + 1，子帧「返回栈」顶**清 0** | `60-ops-frame.md:88-98` |
| 有没有 push/pop 第二槽 | **没有**：每帧**只有一个**「父帧号」槽；父帧上那个"调用点位置"格只写不读 | `60-ops-frame.md:95`、`:98`、`:111` |
| `INFOIT` 回哪 | 同一机制：`exit` ⇒ 父帧 = `INFO.BIN`；唯一带出的信息是 `global 708002` | `INFOIT.BIN.txt:1670`；`INFO.BIN.txt:376` |
| `ROOM` 的「戻る」呢 | **不是**帧 pop：ROOM 的戻る是 `exit-script`（opcode `0x9`）⇒ 释放全部 40 帧、帧号回 0、重装根脚本（`SYSTEM4`）⇒ 玩家看到回到 `TITLE` | `ROOM.BIN.txt:640`；`60-ops-frame.md:212-239` |
| 能不能读"返回目的地" | **只能读父帧**（帧链）；脚本侧**没有**任何 push/pop 的第二槽可读 | 帧 API：`plugins/plugin.d.ts` 的 `localFrames()`；`src/ui/engine_frames.cpp` |

- **`INFOIT` → `INFO`**：`INFO` 先写 `global 708001`（第几行），再 `call-script` 起 `INFOIT`；
  `INFOIT` 退出前写 `global 708002`（命中项 == 0 ⇒ 0，否则 −1；`INFOIT.BIN.txt:1663-1667`），
  然后 `exit` 回 `INFO`；`INFO` 用 `708002` 恢复光标（`:376`）。
- **"取决于来路"的机制**：不是 global，而是**谁 `call-script` 了 INFO，`exit` 就回谁**。
  ⇒ 能读的"去哪"只有：父帧（帧表）、`global f801a`（菜单码，只被 `MENU` 的 `menu-dispatch` 读）、
  `global 708001`（第几行）、`global 708002`（光标行）。
- **`global 0` 在 INFO 里只决定要不要淡出**：`:917` 的 `eq (local-int 113) (global-int 0) 0` 是它
  唯一的读点（`:918` 的 `jcc`：`global 0 == 0` ⇒ 直接 `exit`，不淡出）⇒ 写 `global 0 = 1..8`
  **不会**改变返回目的地。
- **⛔ 没有"返回目的地"这个 global**：`INFO` / `INFOIT` 全文没有 `mov (global-int 0)`；
  写 `708002` 只改"回 INFO 后光标停哪一行"，写 `f801a` 只改 `MENU` 的分派。

## 待核

1. **`(100,110)` 的菜单绘制 / 重分派**：几何与命中都在 FELLOW 的 80 项表里，但 `menu-*` 三个 opcode
   （`0xa1`/`0xa2`/`0xa3`）在 `data/spec/chapters/` 里**没有条目** ⇒ 引擎侧菜单控件的几何 / 绘制没有合同可引。
   也**没有 run 读数**验证点击时 `f8075 ≠ 0`。FELLOW 退出后到 `MENU` 的那一跳还有第二条静态候选
   （FIELD 的菜单路径），见 `FELLOW.md` / `.tmp/info/info-nav.md` 的待核 2。
2. **FELLOW 路径的父帧 = `MENU.BIN`，不是 FELLOW**：静态链是 FELLOW 先退出、MENU 再调 INFO
   ⇒ `INFO` 的 `exit` 回 MENU；之后是否重新出现 FELLOW（MENU 关闭后宿主/上位脚本重开）**没有静态证据**
   ⇒ 用户口径"回 FELLOW"需要用 run 验证：点 `(100,110)` 前后与点戻る之后各 `sample` 一次，
   看 `script` 序列是 `FELLOW → MENU → INFO → MENU → ?`。
3. **`ROOM.BIN` / `TITLE.BIN` 的 BIN 不在 `dist/install/`**（492 个 BIN 里没有这两份）⇒ 它们的 `pos`
   只能来自视图自带 `label_%08x`（同一坐标系 + 字计数规则）；本文的 ROOM 地址属这一类。
4. **补偿四元组没有初始化指令**：`FELLOW` 的 `(local-int 1)`、`TITLE` 的 `(local-int 1)` 静态只能按
   `[0,0,0,0]` 读；**INFO / INFOIT / ROOM 不受影响**（它们的补偿四元组是显式的 `[0 0 0 0]`：
   `INFO.BIN.txt:6`、`INFOIT.BIN.txt:6`、`ROOM.BIN.txt:58`）。
5. **`708002` 的 0 / −1 语义**：码里可证"命中项 == 0 ⇒ 0，否则 −1"，但"0 / −1 对应用户看到的哪个落点"
   没有 run 读数，也没找到其它读者（除 `INFO.BIN:376`）。
6. **本文区间仍是静态候选**：2026-12-05 的 run（§运行读数）只验证了**整条链的读输入窗口门**、
   INFO 第 4 行的行分派（`INFOIT` 子帧）与**返回帧链**（`INFOIT`→`INFO`→`ROOM`）；§位置区间 的
   A（读输入门）/ B（hittest）/ C（戻る正门）/ D（行分派）各自的**负对照**（只 resume 不动鼠标 /
   点框外 / 不先 move 直接点）仍未逐条跑。
