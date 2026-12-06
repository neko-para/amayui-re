# ALLMAP.BIN

> ★ **本文件的数值一律按十六进制读**（AGE 脚本视图的口径）：`global-int` 的 id、立即数、`label_%08x`
> 与 `pos` 都是 hex（`0x1F` = 31 十进制；`pos 0x3770` ≠ 3770 行）。
> ★ **术语**：面板 / 图标上的「遺跡発掘現場」是**字符串池里的日文码点**；界面上看到的简体
> 「遗迹发掘现场」是 Amayui CN 字体对**同一条池串**的字形映射 —— 同一场景，⛔ 不是另一套译名。
> ★ **`pos` 读数口径**：`lift_instr_hook` 在**指令执行前**触发 ⇒ 读到的 `pos` 是"下一条要执行的指令"。
> 所以 `0x15AC` 表示 `0x15A8` 的 `get-input-type` 刚跑完；`0x164C` / `0x3770` / `0x48E0` 都是所在块的 `ret`。

## 身份

- 清单：`dist/views/data/ALLMAP.BIN.txt`（1,569 行；头 `signature = SYS4450`、`local_vars = { 571 1 2 8 1 2 }`）。
  `dist/views/data/` 里同名清单**只有一份**（没有 `$N$` 变体）。
- ALF 条目 = **`0x5265`**（`SYS4INI.BIN` 的 `entries[i]` 下标；`entries[0x5265].filename = "ALLMAP.BIN"`）。
  怎么查：`node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(0x5265,i.entries[0x5265].filename)})"`。
  ⚠ 下标随安装 / 补丁变；插件侧只写**脚本名** `ALLMAP.BIN`（宿主按 marker 文件名匹配，⛔ 不按 ALF 下标）。
- 加载链（只写脚本名）：**REIGN 最下面那排固定 UI 的按钮 6** ⇒ 写 `global 0 = 2` ⇒ `SYSTEM4` 按屏号切到
  `ALLMAP`。按钮 6 的框 / 基准 / 命中算术见 `REIGN.md` §9 个按钮的几何（6 号 = `1190..1269 × 651..710`）。
  ⛔ 进入判据 = **当前脚本变成 `ALLMAP.BIN`**，⛔ 不是"点了哪个坐标"（同一坐标换存档会点到别的东西）。
- 读档：从 `saves/SAVE19` 读档的**终态就是 ALLMAP**（`loadSave(19, {expect:["ALLMAP.BIN"]})` 4/4 命中：
  headless ×2 + window ×2）⇒ 本屏取证不需要先点 REIGN（`.tmp/allmap/run.md` §3）。
- **帧关系**：ALLMAP 是 `SELSTAGE.BIN` 的**父帧**（`call-script 0x515A`，`:780`）—— SELSTAGE 只画场景面板，
  世界地图留在背后；SELSTAGE `exit` 后 `call-script` 返回，ALLMAP 从 `:781`（`call 0x20DC` 重挂回调）继续。
  面板内容 / 11 项命中表 / 过滤链一律见 `SELSTAGE.md`（⛔ 不在这里重复）。
- 结构：**唯一一条 `i12e`**（opcode `0x12E` 命中查找，`:412`）+ 一个主轮询体（`:342-349`）+
  一个鼠标回调（`mouse-callback 10 label_00001634`，`:515`）⇒ 没有输入时只在轮询体里空转
  （`get-input-type` + `sleep 1`）。

## 位置区间

> 复现 A / B 见本节末的代码块（A = 只载入，B = 载入 + `move/click (230,535)`）。读数日期均为 **2026-12-06**。

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数日期 |
|---|---|---|---|
| `[0x003C,0x00DC)` | 固定 3 项的框表 + 两个基准平面（`:6-10`），随后 `jmp 0xDC` | A：载入那一拍 `pos=0x3C` | 2026-12-06 |
| `[0x00DC,0x1008)` | **进屏初始化主体**：三张动态脚本表 `708876` / `708996` / `7089F6` 各 ≤`0x20` 条 `call-script`（`:20-23` / `:55-58` / `:92-95`）；`call-script 5158` = CHECKSTAGE（`:101`）；逐场景发现扫描 `b1bc = 1..0x3F`（`:102-235`）；`call label_00003218` **进屏一次**建场景列表（`:240`，即 `14C898` / `14C834[]` / `local 424/488/4EC`）；`call label_00003764`（块内 `call-script 515B` = SETORN，`:894`）；相机对准 `b1bc`（`:250-254`） | A：1 s 后 `pos=0x3770`（= `label_00003764` 那条 `ret`，`:895`） | 2026-12-06 |
| `[0x1008,0x12B4)` | 画面初始化 + 淡入：`i1AD`/`i0AE`/`i071`/`i1D2`/`i1F6`、6 个 `call`（含 `0x4694` / `0x48E4` 绘制 / `0x3774` 相机钳制 / `0x6038`）、`create-mesh 30D40` 全屏 mesh（`:283`）、`wait`、`detach-texture 30D40 1`、`poll-input`（`:293-297`） | A：`pos=0x129C`（= `:296` 那条 `detach-texture`） | 2026-12-06 |
| `[0x12B4,0x1538)` | 自动存档检查 + 编号轮换（`708AD6` / `708AD8` / `1392` / `a9CE` / `1391`，`:300-332`）；落 `0x1538` | 静态（`:300-332`） | 2026-12-06 |
| `[0x1538,0x15A8)` | **落到轮询体之前的收尾**（每次从 `0x12B4` / 淡入段过来走一次，⛔ 不是每轮轮询都走）：`call label_00003908`（重算场景项屏幕坐标 + 命中框）、`local 281 = 0`、`local A = 0`、`local 8 = −1`、`call label_000020DC`（重挂 14 条 `joy-callback` + `mouse-callback 10 label_00001634`） | 静态（`:334-340`、`:495-515`） | 2026-12-06 |
| `[0x15A8,0x1634)` | **主轮询体**：`get-input-type`（`:343`）→ `local 281 == 1` ⇒ `0x62A8`、`== 2` ⇒ `0x1008` → `sleep 1` → `jmp 0x15A8`（`:349`）。尾条 `jmp` = `ALLMAP_SCRIPTLET_JMP_POS` = **`0x1628`**（`tools/script-positions.json`；`tick.scriptletImage` 的入口） | A：hold 8 拍里 `pos=0x15AC`（刚跑完 `get-input-type`） | 2026-12-06 |
| `[0x1634,0x1650)` | **`mouse-callback 10` 的回调体**（`:515`）：`call 0x1650`（输入读 + 命中）+ `call 0x48D0`（`0x5CE8` + `i20C`）+ `ret`（`:351-354`） | A / B：`pos=0x164C`（= 那条 `ret`） | 2026-12-06 |
| `[0x1650,0x1CC0)` | 回调体的**输入读段**：`i2fd`（`:361`，读 5 格）、鼠标位置没变就整段跳过命中（`:397-402`）、相机拖动（`:403-408`）、**唯一 `i12e` @ `pos 0x1AAC`**（`:412`）、左 / 右键边沿 ⇒ `jmp 0x2994`（`:457-458`） | 静态（`:361-458`）；`0x1AAC` 本身**没有** pos 读数（见 `## 待核` 4） | 2026-12-06 |
| `[0x2994,0x2C50)` | **固定项派发**（`local 8` = hover 项号）：`0` = 小地图（写相机 `b1b9/b1ba`）、`1` = 去城砦（`global 0 = 3` / `global 1 = 0` / `local 281 = 1`）、`2` = 菜单（`call 0x41DC` ⇒ `call-script 0x2F` = MENU.BIN，`:1055`） | 静态（`:685-730`） | 2026-12-06 |
| `[0x2CA0,0x2FC4)` | **场景项派发**：`b1bd[s] & 2` ⇒ 音效 `0x2E` + `return`（禁入）；`14ca2b[s] == 3` ⇒ `global 0 = 3`（城砦路线，**不进** SELSTAGE）；否则 `call 0x4084`（相机移到该场景 + `b1bc = s`）→ `14ca2b[b1bc] == 1` ⇒ `b228 = 14ca8f[b1bc]`、否则 `b228 = 0` → **`call-script 0x515A`**（`:780`）+ `call 0x20DC` | B：点击后 `arm=SELSTAGE.BIN pos=0x515C`；同拍 `b1bc=0x1F`、`b228=0x50`、`14C899=0x2`（点击前 `0x0`） | 2026-12-06 |
| `[0x3764,0x3774)` | 子帧调用尾：`call-script 515B`（SETORN）+ `ret`（`:893-895`）；由 `:241` 在初始化里调用 | A：1 s 后 `pos=0x3770` | 2026-12-06 |
| `[0x3908,0x4080)` | 每帧重算场景项：`bx = 424[k] − b1b9`、`by = 488[k] − b1ba`（`:936-941`），命中框 = 中心 ±`0x40`、超屏钳到 `0..0x500` / `0..0x2D0`（`:942-1016`） | 静态（`:924-1021`） | 2026-12-06 |
| `[0x48D0,0x48E4)` | 每帧绘制的准备段：`call 0x5CE8` + `i20C` + `ret`（`:1141-1143`） | A / B：`pos=0x48E0`（= 那条 `ret`） | 2026-12-06 |

```powershell
# 私有 appdata（⛔ 不写 saves/；只复制 SAVE19）
$dst='.tmp\allmap\appdata'; $game="$dst\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Path $game -Force | Out-Null
Copy-Item saves\SAVE19.DAT,saves\SAVE19.STH -Destination $game

# route（`.tmp/allmap/route-save19.ts` 是**副本**；`--plugin` 按名字解析到 routes/ 目录）
Copy-Item .tmp\allmap\route-save19.ts apps\emulator-lift\scripts\plugins\routes\zz-allmap-save19.ts

cd apps\emulator-lift
# A. 只载入（1 s 静置 + 逐秒 8 拍采样）
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\allmap\appdata `
  --present headless --skip-logo --audio off --time-limit 180 --log-level info `
  --plugin zz-allmap-save19 --plugin-param '{"allmap":{"mode":"load"}}'
# B. 载入 + move/click (230,535)（把 mode 换成 click）
#    窗口档再加 --present window --present-hidden --present-screenshot "..\..\.tmp\allmap\frames\f-{frame}.bmp"
#    ⚠ 必须带 {frame}：省略 = 每帧覆盖同一张 ⇒ 取到的是 exit 前的黑帧。
```

## 输入点

### 固定 3 项（框表 + 基准平面，`:6-10`；单位 px，1280×720）

`i12e` 的判据（`data/spec/chapters/60-ops-input.md`）：`dx = x − bx[i]`、`dy = y − by[i]`，
4 个闭区间同时成立 ⇒ 命中第 `i` 项；`local 19..1C` 的**补偿四元组全脚本无写点**（`rg 'local-int 1[9abc]\)'`
唯一命中 `:412` 的 `i12e` 自身）⇒ 恒 0。

| 项 | 基准 `(bx,by)` | 框 `[l,r,t,b]` | 闭区间命中矩形 | 点击写什么 |
|---|---|---|---|---|
| `0` | `(0x14,0x1A4)` = (20,420) | `[0,0x80,0,0xD8]` | `x∈[20,148]`、`y∈[420,636]` | **小地图**：`b1b9 = (mx−0x14)×0xA − 0x280`、`b1ba = (my−0x1A4)×0xA − 0x168`（`:695-703`） |
| `1` | `(0x4A6,0x28B)` = (1190,651) | `[0,0x4F,0,0x3B]` | `x∈[1190,1269]`、`y∈[651,710]` | **去城砦**：`global 0 = 3`、`global 1 = 0`、`local 281 = 1`（`:709-723`） |
| `2` | `(0x22,0xE)` = (34,14) | `[0,0x8E,0,0x28]` | `x∈[34,176]`、`y∈[14,54]` | **菜单**：`call 0x41DC` ⇒ `call-script 0x2F` = MENU.BIN（`:1055`） |

- **负对照（`(230,535)`）**：项 `0` 的 `x` 上界 `148 < 230`；项 `1` / `2` 的 `y` 区间不含 `535`
  ⇒ `(230,535)` **只能**命中场景项（项 `3+k`）。静态即可判，不需要 run。

### 场景项（项 `3+k`，`k` = 场景列表下标）

- 项数 = `local 28D = 3 + 14C898`（可见场景数，`:890`）。列表由 `label_00003218`（`:826-891`，进屏一次）
  建：`14C898`（数）/ `14C834[k]`（sceneId）/ `local 424/488`（世界 x/y）/ `local 4EC[sceneId]`（序号）。
- 命中框（每帧 `label_00003908` 重算，`:936-1016`）：屏幕坐标 = **世界坐标 − 相机**
  （`bx = 424[k] − b1b9`、`by = 488[k] − b1ba`）；矩形 =
  `[max(0,bx−0x40), min(0x500,bx+0x40)] × [max(0,by−0x40), min(0x2D0,by+0x40)]`
  ⇒ **图标中心 ±`0x40`（128×128）**，超屏钳到屏幕边。
  ⇒ ⛔ `(230,535)` **不是**"场景按钮的固定坐标"：它命中的是"这一拍相机下落在框里的那个场景"。
- 本次读数（`SAVE19`）：`b1bc = 0x1F`（场景 31）；图标中心 ≈ `(240,585)`、框 ≈ `x∈[176,304] × y∈[521,649]`
  （截图读数 ±4 px，`.tmp/allmap/allmap.png`）⇒ `(230,535)` 在框内。面板标题 = 该场景名（池 `0x1210A + sceneId`，
  日文码点「遺跡発掘現場」）。
- 点击后的三条分支（`label_00002994` → `label_00002CA0`）：

  | 条件 | 结果 |
  |---|---|
  | `b1bd[scene] & 2` | 音效 `0x2E` + `return`（**禁入**，`:737-744`） |
  | `14ca2b[scene] == 3` | `global 0 = 3` / `global 1 = 0` / `local 281 = 1` ⇒ 走城砦路线，**不进 SELSTAGE**（`:747-765`） |
  | 其它 | `call 0x4084`（相机移到该场景 + `b1bc = scene`，`:768`/`:1040`）；`14ca2b[b1bc] == 1` ⇒ `b228 = 14ca8f[b1bc]`，否则 `b228 = 0`（`:769-777`）⇒ **`call-script 0x515A`**（`:780`） |

- 换屏读数（B）：`click(230,535)` 提交时 `script=ALLMAP.BIN pos=0x164C`；+700 ms 仍在 ALLMAP
  （`pos=0x48E0`）；+1.2 s `arm=SELSTAGE.BIN pos=0x515C`。headless 复跑同形（`pos=0x444`）。
  场景 id 的落点 = `b1bc = 0x1F`，目标地点 = `b228 = 0x50`（ALLMAP 在 `call-script` **之前**写）。
- 坐标真源：本屏**没有** `lib/scene/ALLMAP.ts`（模块未建）；框表数字目前只有本文与 `dist/views/data` 视图。
  ⛔ 不要在插件里另抄一份 `(230,535)` 当"场景按钮"——它是"当时那个图标"的坐标（见上面那条）。

## 待核

1. **`b1bd[scene]` 的位义**：静态只到「bit0 → 进场景列表（`:851-855`，`(b1bd & 1) == 1`）」「bit1 → 点击时禁入
   （`:738-742`）」「bit2 → `14ca2b >= 3` 时的入场券（`:856-862`，`(b1bd & 2) == 2`）」。bit1 到底是「已通关」
   还是「已访问」**未取证**（要拿同场景的 `1561E0` / `37AD` 与画面状态对照）。
2. **`14ca2b[scene]` 的 `1/2/3/4` 语义**：只知分支（`3` → 城砦路线；`1` → `b228 = 14ca8f[scene]` 进 SELSTAGE；
   `2` 由 SELSTAGE 的 `:1176-1177` 另判；其它 ⇒ `b228 = 0` 走设施路径）。四个值分别代表"城砦 / 遺跡 / 集落…"
   **未取证**，写者 = `AMINIT2`（`14ca2c..14ca63`）但"为什么是这个值"未读。
3. **`(230,535)` 的"列表上下移动"**：用户口述该处的场景列表会上下移动；本轮**没有**取证它是
   （a）独立滚动条 / 拖动，还是（b）相机平移（`bx/by` 全减 `b1b9/b1ba` ⇒ 全部图标一起动）。
   ⇒ 既⛔ 不写"能滚"，也⛔ 不写"不能滚"；定案要三组负对照：拖动 / 滚轮 / 点小地图。
4. **`i12e` 命中点 `0x1AAC` 没有 pos 读数**：B 只能证明"某一下点击被场景支消费"，**不能**证明那一拍
   真的落在 `0x1AAC`。补法：`node tools/emu-ctl.mjs pause && node tools/emu-ctl.mjs sample --json`
   找 `pos=0x1AAC`，或在 route 里对该 pos 起订阅。
5. **菜单支 `0x41DC` 内部**（`f801B` 开关 + `call-script 0x2F` + 8 行菜单绘制，`:1045-1107`）：只读了入口，
   8 行菜单的行矩形 / 每项去向**未读** ⇒ 本文不给菜单项坐标。
6. **运行期池字符串 vs 语料视图字面量**：本屏只用 id 读（`0x1210A + sceneId`），两边的字面量是否逐字相同
   **未核**（同一问题在 `SELSTAGE.md` 待核 1 有更具体的读数）。
