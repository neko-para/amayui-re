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
- ★ **世界不是 1280×720**：背景是 3 张 1280×720 竖叠 = `0x500 × 0x870`，相机只有一个纵向平移
  （`b1b9` 恒 `0`、`b1ba ∈ [0,0x5A0]`）⇒ 场景点位 / 滚动 / 可点序列全在 `## 相机与点位`。

## 位置区间

> 复现 A / B 见本节末的代码块（A = 只载入，B = 载入 + `move/click (230,535)`）；相机 / 钳制那几行的读数
> 来自同一代码块里的 `zz-allmap-scroll` 各 `mode`。读数日期均为 **2026-12-06**。

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数日期 |
|---|---|---|---|
| `[0x003C,0x00DC)` | 固定 3 项的框表 + 两个基准平面（`:6-10`），随后 `jmp 0xDC` | A：载入那一拍 `pos=0x3C` | 2026-12-06 |
| `[0x00DC,0x1008)` | **进屏初始化主体**：三张动态脚本表 `708876` / `708996` / `7089F6` 各 ≤`0x20` 条 `call-script`（`:20-23` / `:55-58` / `:92-95`）；`call-script 5158` = CHECKSTAGE（`:101`）；逐场景发现扫描 `b1bc = 1..0x3F`（`:102-235`）；`call label_00003218` **进屏一次**建场景列表（`:240`，即 `14C898` / `14C834[]` / `local 424/488/4EC`）；`call label_00003764`（块内 `call-script 515B` = SETORN，`:894`）；`b22a == 0` 时把相机对准 `b1bc`（`:250-254`，随后 `:273` 钳制） | A：1 s 后 `pos=0x3770`（= `label_00003764` 那条 `ret`，`:895`） | 2026-12-06 |
| `[0x1008,0x12B4)` | 画面初始化 + 淡入：`i1AD`/`i0AE`/`i071`/`i1D2`/`i1F6`、6 个 `call`（含 `0x4694` / `0x48E4` 绘制 / `0x3774` 相机钳制 / `0x6038`）、`create-mesh 30D40` 全屏 mesh（`:283`）、`wait`、`detach-texture 30D40 1`、`poll-input`（`:293-297`） | A：`pos=0x129C`（= `:296` 那条 `detach-texture`） | 2026-12-06 |
| `[0x12B4,0x1538)` | 自动存档检查 + 编号轮换（`708AD6` / `708AD8` / `1392` / `a9CE` / `1391`，`:300-332`）；落 `0x1538` | 静态（`:300-332`） | 2026-12-06 |
| `[0x1538,0x15A8)` | **落到轮询体之前的收尾**（每次从 `0x12B4` / 淡入段过来走一次，⛔ 不是每轮轮询都走）：`call label_00003908`（重算场景项屏幕坐标 + 命中框 —— 这是 `0x3908` 的 8 个调用点之一）、`local 281 = 0`、`local A = 0`、`local 8 = −1`、`call label_000020DC`（重挂 14 条 `joy-callback` + `mouse-callback 10 label_00001634`） | 静态（`:334-340`、`:495-515`） | 2026-12-06 |
| `[0x15A8,0x1634)` | **主轮询体**：`get-input-type`（`:343`）→ `local 281 == 1` ⇒ `0x62A8`、`== 2` ⇒ `0x1008` → `sleep 1` → `jmp 0x15A8`（`:349`）。尾条 `jmp` = `ALLMAP_SCRIPTLET_JMP_POS` = **`0x1628`**（`tools/script-positions.json`；`tick.scriptletImage` 的入口） | A：hold 8 拍里 `pos=0x15AC`（刚跑完 `get-input-type`） | 2026-12-06 |
| `[0x1634,0x1650)` | **`mouse-callback 10` 的回调体**（`:515`）：`call 0x1650`（输入读 + 命中）+ `call 0x48D0`（`0x5CE8` + `i20C`）+ `ret`（`:351-354`） | A / B：`pos=0x164C`（= 那条 `ret`） | 2026-12-06 |
| `[0x1650,0x1CC0)` | 回调体的**输入读段**：`i2fd`（`:361`，读 5 格）、鼠标位置没变就整段跳过命中（`:397-402`）、相机拖动（`:403-408`）、**唯一 `i12e` @ `pos 0x1AAC`**（`:412`）、左 / 右键边沿 ⇒ `jmp 0x2994`（`:457-458`） | 静态（`:361-458`）；`0x1AAC` 本身**没有** pos 读数（见 `## 待核` 4） | 2026-12-06 |
| `[0x2994,0x2C50)` | **固定项派发**（`local 8` = hover 项号）：`0` = 小地图（写相机 `b1b9/b1ba`）、`1` = 去城砦（`global 0 = 3` / `global 1 = 0` / `local 281 = 1`）、`2` = 菜单（`call 0x41DC` ⇒ `call-script 0x2F` = MENU.BIN，`:1055`） | 静态（`:685-730`） | 2026-12-06 |
| `[0x2CA0,0x2FC4)` | **场景项派发**：`b1bd[s] & 2 == 0` ⇒ 音效 `0x2E` + `return`（**不可进入**；非 0 = 可进入）；`14ca2b[s] == 3` ⇒ `global 0 = 3`（城砦路线，**不进** SELSTAGE）；否则 `call 0x4084`（相机移到该场景 + `b1bc = s`）→ `14ca2b[b1bc] == 1` ⇒ `b228 = 14ca8f[b1bc]`、否则 `b228 = 0` → **`call-script 0x515A`**（`:780`）+ `call 0x20DC` | B：点击后 `arm=SELSTAGE.BIN pos=0x515C`；同拍 `b1bc=0x1F`、`b228=0x50`、`14C899=0x2`（点击前 `0x0`） | 2026-12-06 |
| `[0x3764,0x3774)` | 子帧调用尾：`call-script 515B`（SETORN）+ `ret`（`:893-895`）；由 `:241` 在初始化里调用 | A：1 s 后 `pos=0x3770` | 2026-12-06 |
| `[0x3774,0x3908)` | **相机钳制**（`label_00003774`，`:897-919`）：`b1b9 ∈ [0,0x500−0x500] = [0,0]`、`b1ba ∈ [0,0x870−0x2D0] = [0,0x5A0]` | route `mode=clamp`（写 `(0x1234,0x9999)` ⇒ 读回 `(0,0x5A0)`；写 `(−5,−5)` ⇒ `(0,0)`） | 2026-12-06 |
| `[0x3908,0x4080)` | 重算场景项**屏幕基准**（local `1AD[3+k]`/`211[3+k]` = 世界 − 相机）+ **命中框**（local `1D[4·(3+k)+…]`）。⛔ **不是每帧**：调用点只有 `:336`（进屏）/ `:538`/`:565`/`:590`/`:617`（十字键四方向）/ `:672`（滚轮）/ `:822`（拖动松手）/ `:1400`（`0x6140`） | 静态（`:924-1021` + 8 个调用点） | 2026-12-06 |
| `[0x48D0,0x48E4)` | 回调体里的**绘制准备段**（每次鼠标回调泵一次，⛔ 不是"每帧"）：`call 0x5CE8` + `i20C` + `ret`（`:1141-1143`） | A / B：`pos=0x48E0`（= 那条 `ret`） | 2026-12-06 |
| `[0x6038,0x6140)` | **场景变换重设**（`label_00006038`，`:1374-1384`）：`i229 1 7CF` 作用键区间 + `i22c` 平移（= 可见的地图 / 图标位移）+ `i1ff 834 (b1b9/0xA) (b1ba/0xA) 0`（相机 ÷`0xA` 交给另一个 draw op，**疑似小地图视口框，未核**）+ 记 `local 55F/560` = 本帧相机 | 静态（`:1374-1384`） | 2026-12-06 |
| `[0x6140,0x62A0)` | **相机变化时的一次过渡 + 重算**（`label_00006140`，`:1386-1403`）：相机与 `local 55F/560` 不同才跑 → `i22f`/`i220` 平移 → `poll-input` + `wait`（等过渡）→ `0x6038` → `0x3908` | 小地图 run：`f-0040`→`f-0044` 像素差 187.54（big% 67.4） | 2026-12-06 |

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

# 相机 / 滚动 / 点位（route 副本 `.tmp/allmap/route-scroll.ts`；mode = read|write|click|minimap|force|clamp|deny）
Copy-Item .tmp\allmap\route-scroll.ts apps\emulator-lift\scripts\plugins\routes\zz-allmap-scroll.ts
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\allmap\appdata `
  --present headless --skip-logo --audio off --time-limit 120 --log-level info `
  --plugin zz-allmap-scroll --plugin-param '{"allmap":{"mode":"minimap","scene":"0x26"}}'
# 钳制另给 cx/cy（hex）：--plugin-param '{"allmap":{"mode":"clamp","scene":"0x23","cx":"1234","cy":"9999"}}'
```

## 相机与点位（区域滚动）

> 来源 = `.tmp/allmap/scroll.md`（2026-12-06，同一份 `SAVE19` 的实跑：`mode=read|write|click|minimap|force|clamp|deny`）。
> 本节回答"**怎么把某个场景滚进屏、再点它**"；⛔ 它不是"场景列表滚动条"。

### 世界与相机

- **世界 = `0x500 × 0x870`（1280×2160）**：背景就是 3 张 1280×720 竖着叠（`draw-texture` 的 y = `0` / `0x2D0` /
  `0x5A0`，`:1146-1148`）。⇒ 地图是**一条竖条**，不是 1280×720。
- 相机 = 两个 global：`b1b9`（x）/ `b1ba`（y）；钳制 = `label_00003774`（`:897-919`）⇒
  **`b1b9 ∈ [0,0]`**（`0x500−0x500`）、**`b1ba ∈ [0,0x5A0]`**（`0x870−0x2D0`）。
- ⇒ **只有纵向滚动、没有缩放**（图标固定 `0x12C`/`0xA0`，全脚本无 scale op）；`b1b9` 永远是 `0`。
- 钳制 run 读数（写进去 → `callGuest 0x3774` → 读回）：

  | 写入 `(b1b9,b1ba)` | 读回 |
  |---|---|
  | `(0x1234,0x9999)` | `(0x0,0x5A0)` |
  | `(−5,−5)` | `(0x0,0x0)` |

### 谁在改相机（5 条，只有前 2 条插件能驱动）

| 输入 | 代码 | 行为 |
|---|---|---|
| **小地图**（命中项 `0`） | `:693-704` → `0x3774` → `0x6140` | `b1b9=(mx−0x14)·0xA−0x280`、`b1ba=(my−0x1A4)·0xA−0x168` ⇒ 相机 = **10 px 量化值**，随后过渡 + 重画 + 重算命中框 |
| **写 global + scriptlet** | `pos 0x1628` 的 tick | `edit.global.set` 两个 global + `scriptlet([callGuest 0x6038, callGuest 0x3908])` ⇒ 精确相机，之后点 `(world−cam)` 有效 |
| **鼠标拖动** | `:393-408`（`local B & 1` = 左键按住） | `b1b9 += (prevX−x)`、`b1ba += (prevY−y)` ⇒ **拖整张地图**（鼠标右移地图右移）；`0x3774` + `0x6038`；**松手**再 `0x31E4`（`:819-822`）`call 0x3908` |
| **滚轮** | `:484-486` → `:654-672` | 拖动中直接 `ret`；否则 `b1ba ∓ 0x80`（滚轮 >0 减、否则加）→ `0x3774`；**变了才** `0x6038` + `0x3908` |
| **十字键 / 手柄** | `joy-callback 0..3` → `:522-620` | 先把**虚拟光标** `local 0/1` 移 `±6`，光标已在屏幕边才把相机 `±6`，再 `0x3774` + `0x6038` + `0x3908` |

⚠ 插件**不能**驱动"按住拖动"（`tick.input.down/up` 不施加）⇒ 拖动 / 滚轮 / 十字键只有静态代码 + 人类鼠标路径
（无 run 读数，见 `## 待核`）。

### 为什么"直接写 `b1b9/b1ba`"不够

- `0x3908`（`:924-1021`）重算 **local `1AD[3+k]`/`211[3+k]`（图标屏幕基准）** 与**命中框 `1D[4·(3+k)+…]`**；
  `0x6038`（`:1374-1384`）重设**场景变换**（`i229`/`i22c`）+ 把相机 ÷`0xA` 交给 `i1ff 834`（疑似小地图视口框，
  未核）+ 记 `local 55F/560`。两者**都不是每帧跑**（`0x3908` 只有 8 个调用点，见 `## 位置区间`）。
- ⇒ 只 `edit.global.set` 写相机：**既不重算命中框、也不重画**（local 保持旧值）。
  run 读数（`mode=write`，写 `(0,0x410)` 后 600 ms）：`k=9 scene=0x26 screenLocal=(0x190,0xFFFFFFD8)`
  仍是旧相机 `0x5A0` 的值、`box` 同旧；窗口档 `f-0070` vs `f-0119` 平均像素差 **0.75**（big% 0.1）。
  对照：同一次相机变化走**小地图** = **187.54**（big% 67.4）⇒ 直写没重画。
- 直写后再点"新位置"（`mode=click`）：`preclick hover local8=-1`、`arm=ALLMAP.BIN`、`b1bc` 不变 ⇒ **不换屏**。
  ⇒ **"写全局 → 等 1 帧 → 点 `(world−cam)`" 不成立**。

### 两条可行序列

**① 纯输入（推荐；⛔ 不写 guest）**

```text
读 14C898 / 14C834[k] / 14CAF3[scene] / 14CB57[scene]
camY = clamp(worldY − 0x168, 0, 0x5A0)              camX = 0
小地图点 = (0x14 + (camX+0x280)/0xA, 0x1A4 + (camY+0x168)/0xA)   ; x 恒 0x54 = 84
move(小地图点) → 等 1 拍（local 8 = 0）→ click 同点 → 等过渡（0x6140 里的 wait）
读回 b1b9/b1ba（= 量化后的相机）
move(worldX − b1b9, worldY − b1ba) → 等 1 拍（local 8 = 3+k）→ click 同点 ⇒ SELSTAGE
```

run 读数（`mode=minimap`，目标 `0x26`）：`minimap click at (0x54,0x230)` ⇒ `cam=(0x0,0x410)`、
`k=9 scene=0x26 screenLocal=(0x190,0x168)`；`preclick hover local8=12`（= `3+9`）⇒ `arm=SELSTAGE.BIN`、
`b1bc=0x26`（`b1bc` 从 `0x1F` 变过来）。窗口档 `f-0040`→`f-0044`（相机 `0x5A0`→`0x410`，紅緋火口移到 `(400,360)`）
→ `f-0051` 面板。

**② 精确相机（写 global + 一次 scriptlet；给插件 / API 用）**

```text
在 { script:"ALLMAP.BIN", pos:0x1628 } 的 tick 里：
  edit.global.set("int", 0xB1B9, camX);  edit.global.set("int", 0xB1BA, camY);
  scriptlet([{op:"callGuest", pos:0x6038}, {op:"callGuest", pos:0x3908}])
等 1 拍（0x3908 已把 local 1AD/211 写成 world − cam）
move/click (worldX − camX, worldY − camY) ⇒ SELSTAGE
```

run 读数（`mode=force`）：`applied=true accepted=true`、`after-force screenLocal=(0x190,0x168)`、
`preclick local8=12`、`arm=SELSTAGE.BIN`；`0x23` 同形（`local8=9`、`b1bc=0x23`）⇒ `callGuest` 从 scriptlet 里
调这两个 label 可行（尾条 `jmp` 正常回 `0x15A8`，没跑飞）。

★ 两条路的**点击都必须落在"点击前那一拍已算好的命中框"里**；⛔ 不要在写全局之后跳过重算就直接点。
★ 从面板回 ALLMAP（SELSTAGE 的返回支 `exit`）：ALLMAP 从 `:781` 继续，相机**保持** `0x4084` 设的居中值
（该场景已居中 / 钳制）⇒ 不需要重新 pan（静态依据，本轮未单独跑）。

### 本存档的点位表（`SAVE19` 读数，**不是不变量**）

进屏相机 `(b1b9,b1ba) = (0, 0x5A0)`、`b1bc = 0x1F`。换存档要重读 `14C898` / `14C834[k]` / `14CAF3` / `14CB57`。

| k | sceneId | 语料名（`AMINIT2`） | world x | world y | `B1BD` | `14CA2B` | loc | 进屏屏幕（x,y） | 居中小地图 `my` |
|---|---|---|---|---|---|---|---|---|---|
| `0` | `0x3D` | （无语料写点，见待核） | `0x35C` | `0x7F8` | `0x3` | `0x1` | `0x11` | (0x35C,0x258) | `600` |
| `1` | `0x04` | グアラクーナ城砦 | `0x1B8` | `0x640` | `0x3` | **`0x3`** | `0x0` | (0x1B8,0x0A0) | `580` |
| `2` | `0x1F` | 遺跡発掘現場 | `0x0E6` | `0x7B2` | `0x3` | `0x1` | `0x50` | (0x0E6,0x212) | `600` |
| `3` | `0x20` | クミル村 | `0x1EA` | `0x7D0` | `0x3` | `0x2` | `0x0` | (0x1EA,0x230) | `600` |
| `4` | `0x21` | センシィの湿地森 | `0x2BC` | `0x7AD` | `0x3` | `0x1` | `0x3` | (0x2BC,0x20D) | `600` |
| `5` | `0x22` | 天枯断層 | `0x0AA` | `0x6B8` | `0x3` | `0x1` | `0x5` | (0x0AA,0x118) | `592` |
| `6` | `0x23` | ウラガル双山 | `0x370` | `0x726` | `0x3` | `0x1` | `0x6` | (0x370,0x186) | `600` |
| `7` | `0x24` | リックベルの街 | `0x262` | `0x686` | `0x3` | `0x2` | `0x0` | (0x262,0x0E6) | `587` |
| `8` | `0x25` | ラウロソの街 | `0x0E6` | `0x5D2` | `0x3` | `0x1` | `0x8` | (0x0E6,0x032) | `569` |
| `9` | `0x26` | 紅緋火口 | `0x190` | `0x578` | `0x3` | `0x1` | `0x9` | (0x190,−0x028) | `560` |
| `0xA` | `0x27` | 凍河秘境 | `0x44C` | `0x7D0` | `0x3` | `0x1` | `0x13` | (0x44C,0x230) | `600` |

- 小地图点：`mx = 0x14 + (camX+0x280)/0xA`（`camX` 恒 0 ⇒ 恒 `0x54`=84）、
  `my = 0x1A4 + (camY+0x168)/0xA`，其中 `camY = clamp(worldY − 0x168, 0, 0x5A0)`。
- 本存档 11 个场景的"居中相机"全是 `0xA` 的倍数、或正好是钳上界 `0x5A0` ⇒ 小地图点击能**精确**命中；
  换存档后世界坐标若不在 `0xA` 网格上，小地图只能到最近的 10 px（误差 ≤5，命中框 ±`0x40` 仍够）。
- ⚠ 运行时池读数与语料字面量**不一致**（`0x1F` 的池串被读成「遺迹髪掘刕場」）⇒ 名字只作展示，
  **定位一律用 sceneId / 世界坐标**（见 `## 待核`）。
- ⚠ 「嵐燐回廊」**不是** ALLMAP 点位：它是场景 `0x23`（ウラガル双山，loc `0x6`）下的**地图** `0x67`，
  要在 SELSTAGE 右栏第 3 行进（`SELSTAGE.md` / `.tmp/allmap/verify-ulgar.md`）⇒ `b1bc = 0x23` 与
  `b222 = 0x67` 是**两个不同的量**。
- 场景列表本身（`14C898`/`14C834`）只在**进屏**建一次（`label_00003218` @`:240`）；改 `B1BD`/`14CA2B`/
  `14CAF3` 不会让它自动进出列表（要重进 ALLMAP）。相机与 `b1bc` **都不重建**这张表。

## 输入点

### 固定 3 项（框表 + 基准平面，`:6-10`；单位 px，1280×720）

`i12e` 的判据（`data/spec/chapters/60-ops-input.md`）：`dx = x − bx[i]`、`dy = y − by[i]`，
4 个闭区间同时成立 ⇒ 命中第 `i` 项；`local 19..1C` 的**补偿四元组全脚本无写点**（`rg 'local-int 1[9abc]\)'`
唯一命中 `:412` 的 `i12e` 自身）⇒ 恒 0。

| 项 | 基准 `(bx,by)` | 框 `[l,r,t,b]` | 闭区间命中矩形 | 点击写什么 |
|---|---|---|---|---|
| `0` | `(0x14,0x1A4)` = (20,420) | `[0,0x80,0,0xD8]` | `x∈[20,148]`、`y∈[420,636]` | **小地图**：`b1b9 = (mx−0x14)×0xA − 0x280`、`b1ba = (my−0x1A4)×0xA − 0x168`（`:695-703`）→ `0x3774` → `0x6140`。⚠ x 分量被 `0x3774` 钳回 `0`（世界只有一屏宽）⇒ 小地图**只滚纵向** |
| `1` | `(0x4A6,0x28B)` = (1190,651) | `[0,0x4F,0,0x3B]` | `x∈[1190,1269]`、`y∈[651,710]` | **去城砦**：`global 0 = 3`、`global 1 = 0`、`local 281 = 1`（`:709-723`） |
| `2` | `(0x22,0xE)` = (34,14) | `[0,0x8E,0,0x28]` | `x∈[34,176]`、`y∈[14,54]` | **菜单**：`call 0x41DC` ⇒ `call-script 0x2F` = MENU.BIN（`:1055`） |

- **负对照（`(230,535)`）**：项 `0` 的 `x` 上界 `148 < 230`；项 `1` / `2` 的 `y` 区间不含 `535`
  ⇒ `(230,535)` **只能**命中场景项（项 `3+k`）。静态即可判，不需要 run。
- **固定项先于场景项**：`i12e` 从 `start+1` 扫**第一个**命中项，而脚本把 `start`（`local 6`）设成 `−1`（`:397`）
  ⇒ 从 `0` 起扫 ⇒ 重叠处点到的是固定项。本存档实例：场景 `0x25` 的框 `x∈[166,294] y∈[0,64]` 与「菜单」框
  `x∈[34,176] y∈[14,54]` 在 `x 166..176 / y 14..54` 重叠 ⇒ 那一条被「菜单」吃掉（静态）。

### 场景项（项 `3+k`，`k` = 场景列表下标）

- 项数 = `local 28D = 3 + 14C898`（可见场景数，`:890`）。列表由 `label_00003218`（`:826-891`，进屏一次）
  建：`14C898`（数）/ `14C834[k]`（sceneId）/ `local 424/488`（世界 x/y）/ `local 4EC[sceneId]`（序号）。
- 命中框（`label_00003908` 重算，`:936-1016`；⛔ **不是每帧** —— 只有进屏 / 拖动松手 / 滚轮 / 十字键 /
  小地图 / `0x6140` 这 8 个调用点，见 §相机与点位）：屏幕坐标 = **世界坐标 − 相机**
  （`bx = 424[k] − b1b9`、`by = 488[k] − b1ba`）；矩形 =
  `[max(0,bx−0x40), min(0x500,bx+0x40)] × [max(0,by−0x40), min(0x2D0,by+0x40)]`
  ⇒ **图标中心 ±`0x40`（128×128）**，超屏时**框表本身被裁**（例：`0x26` 在相机 `0x5A0` 时
  `box=[−0x40,0x40,0x28,0x40]` ⇒ 可点区只剩屏幕顶边 `y∈[0,24]` 的一条窄带）；图标整个在屏外时框**退化**成空 /
  反向区间 ⇒ `i12e` 不命中 ⇒ **必须先把图标滚进屏**。
  ⇒ ⛔ `(230,535)` **不是**"场景按钮的固定坐标"：它命中的是"这一拍相机下落在框里的那个场景"。
- 本次读数（`SAVE19`，进屏相机 `(0,0x5A0)`）：`b1bc = 0x1F`（场景 31）；它的世界坐标 `(0x0E6,0x7B2)`
  − 相机 ⇒ 屏幕中心 `(0x0E6,0x212)` = **(230,530)**，所以 `(230,535)` 落在它的 ±`0x40` 框内
  （截图读数 ±4 px，`.tmp/allmap/allmap.png`）。换相机后同一个坐标就**不是**它了。
  面板标题 = 该场景名（池 `0x1210A + sceneId`，日文码点「遺跡発掘現場」）。
- 点击后的三条分支（`label_00002994` → `label_00002CA0`）：

  | 条件 | 结果 |
  |---|---|
  | **`b1bd[scene] & 2 == 0`** | 音效 `0x2E` + `return`（**不可进入**，`:737-744`）—— ★ 极性：**非 0 = 可进入** |
  | `14ca2b[scene] == 3` | `global 0 = 3` / `global 1 = 0` / `local 281 = 1` ⇒ 走城砦路线，**不进 SELSTAGE**（`:747-765`） |
  | 其它 | `call 0x4084`（相机移到该场景 + `b1bc = scene`，`:768`/`:1030-1040`）；`14ca2b[b1bc] == 1` ⇒ `b228 = 14ca8f[b1bc]`，否则 `b228 = 0`（`:769-777`）⇒ **`call-script 0x515A`**（`:780`） |

  ★ `b1bd & 2` 的极性是 **run 定案**（`.tmp/allmap/scroll.md` §3.F，`mode=deny`）：把 `B1BD[0x26]` 从
  `0x3` 改写成 `0x1` 后点它的图标 ⇒ `preclick local8=12`（确实点中 `0x26`）、`arm=ALLMAP.BIN`、`b1bc` 不变
  ⇒ **bit1 置位 = 可进入**；清 0 才走 `0x2E` + `ret`。⚠ 本文件 2026-12-06 早前一版把它写反了，已改。

- 换屏读数（B）：`click(230,535)` 提交时 `script=ALLMAP.BIN pos=0x164C`；+700 ms 仍在 ALLMAP
  （`pos=0x48E0`）；+1.2 s `arm=SELSTAGE.BIN pos=0x515C`。headless 复跑同形（`pos=0x444`）。
  场景 id 的落点 = `b1bc = 0x1F`，目标地点 = `b228 = 0x50`（ALLMAP 在 `call-script` **之前**写）。
- 坐标真源：本屏**没有** `lib/scene/ALLMAP.ts`（模块未建）；框表数字目前只有本文与 `dist/views/data` 视图。
  ⛔ 不要在插件里另抄一份 `(230,535)` 当"场景按钮"——它是"当时那个图标"的坐标（见上面那条）。

## 待核

1. **`b1bd[scene]` 的位义**：**bit1 = 可进入（非 0）已 run 定案**（改 `0x3`→`0x1` ⇒ 点图标只响音效、不换屏）。
   bit0（进场景列表，`:851-855`）与 bit2（`14ca2b >= 3` 时的入场券，`:856-862`）**仍只有静态**，没有正负对照。
2. **`14ca2b[scene]` 的 `1/2/3/4` 语义**：只知分支（`3` → 城砦路线；`1` → `b228 = 14ca8f[scene]` 进 SELSTAGE；
   `2` 由 SELSTAGE 的 `:1176-1177` 另判；其它 ⇒ `b228 = 0` 走设施路径）。本存档只出现 `1`/`2`/`3`；
   四个值分别代表"城砦 / 遺跡 / 集落…"**未取证**，写者 = `AMINIT2`（`14ca2c..14ca63`）但"为什么是这个值"未读。
3. **`(230,535)` 的"上下移动"= 相机纵向平移，⛔ 不是列表滚动**（`.tmp/allmap/scroll.md` §2）：`label_00003908`
   的 `bx/by` 全减 `b1b9/b1ba` ⇒ 全部图标一起动；世界只有 `0x500 × 0x870`、`b1ba ∈ [0,0x5A0]`。
   仍缺读数的是**拖动 / 滚轮 / 十字键**这三条：插件不能施加 `input.down/up`（`intent_executor.cpp:85-88`）⇒
   只有静态代码 + 人类鼠标路径，本轮无 run。
4. **`i12e` 命中点 `0x1AAC` 仍无 pos 读数**：现在有更强的替代读数 —— `local 8`（命中项号）在 run 里读到了
   `−1`（未命中）/ `12`（= `3+9`，场景 `0x26`）/ `9`（场景 `0x23`）。要 pos 级证据仍得在
   `node tools/emu-ctl.mjs pause && node tools/emu-ctl.mjs sample --json` 里抓 `pos=0x1AAC`，或对该 pos 起订阅。
5. **菜单支 `0x41DC` 内部**（`f801B` 开关 + `call-script 0x2F` + 8 行菜单绘制，`:1045-1107`）：只读了入口，
   8 行菜单的行矩形 / 每项去向**未读** ⇒ 本文不给菜单项坐标。
6. **运行期池字符串 vs 语料视图字面量**：本屏只用 id 读（`0x1210A + sceneId`）。两个已知不对齐的读数：
   `0x1F` 的池串读成「遺迹髪掘刕場」（语料 `遺跡発掘現場`）、`0x3D` 读成「弱者的遺迹」但语料里**没有**
   `0x12147` 的 `set-string`。成因（CN 补丁池 / 字体映射 / 松散 BIN 与 ALF 不同构）仍按 `static.md` §6-1 处理，
   ⛔ 定案前名字只作展示。
7. **载入后相机 `(0,0x5A0)` 的来源未分开**：是"存档里的 `b1b9/b1ba`"还是"入口对准 `b1bc` 后被 `0x3774` 钳"？
   `b22a = 1` 说明没走 `:250-254`，但要分开得把 `b22a` 改 0 再重进 ALLMAP。
8. **`14CA2B == 3` 的场景点了走"城砦路线"**（`global 0 = 3`）这条只在静态 + 本存档 `0x04` 上成立；
   "去了哪个屏"本轮没有跑（`global 0 = 3` 之后由 `SYSTEM4` 派发）。
