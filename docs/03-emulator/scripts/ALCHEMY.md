# ALCHEMY.BIN

> ★ **本文件的数值一律按十六进制读**（AGE 脚本视图的口径）：`global-int` 的 id、立即数（行高 `0x23`、
> 行起点 `0xC0`）、`label_%08x` 地址都是 hex。物品 id「33」一律指 **`0x33` = 51 十进制**；
> 十进制 33（`0x21`）是**另一个**物品。按十进制读会整块错位。
> ★ **2026-12-05 更正两条**：① `0x703e2e` = **施設 id**（不是物品 id）；`0x546e03` = **物品 id**。
> ② 右侧是**两个**绘制：材料面板 `d0f4`（配方材料）与施設 footprint 预览 `f02c`（**不是配方树**）。

## 身份

- 清单：`dist/views/data/ALCHEMY.BIN.txt`（3,537 行；头 `signature = SYS4450`）。
  `dist/views/data/` 里同名清单**只有一份**（没有 `$N$` 变体）。
- ALF 条目 = **`0x518F`**（`SYS4INI.BIN` 的 `entries[i]` 下标；`entries[0x518F].filename = "ALCHEMY.BIN"`）。
  怎么查：`node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(0x518f,i.entries[0x518f].filename)})"`。
  ⚠ 这个下标随安装 / 补丁变；插件侧只写**脚本名** `ALCHEMY.BIN`（宿主 marker 文件名精确相等）。
- `script` 身份名怎么来的：宿主 / 插件按 **marker 文件名**匹配（`ALCHEMY.BIN`，大小写按宿主口径），
  ⛔ 不按 ALF 下标。
- 加载链（只写脚本名）：**REIGN 最下面那排固定 UI 的按钮 7（STUDIO）** ⇒ 写 `global 0 = 7` ⇒
  `SYSTEM4` 按屏号切到 `STUDIO`（ALF `0x5269`）⇒ `STUDIO.BIN.txt:60` `call-script 518F` ⇒ `ALCHEMY`。
  按钮 7 的几何 / hittest / `(1125,680)` 命中 7 的算术见 `REIGN.md`。
  ⛔ 这条**不是**"点地图上的工坊建筑"：那是 REIGN 的**另一条入口**（地图支路 `0x8B30` → `0x4194`），
  与本屏的固定 UI 按钮只共用点击入口。⛔ 也不要拿"点坐标"当进入判据：同一坐标换存档会点到别的格子。
  ⇒ 进入判据 = 当前脚本变成 `ALCHEMY.BIN`。
- 与基线视图的网格一致性：`dist/install/ALCHEMY.BIN` 的反汇编与 `dist/views/data/ALCHEMY.BIN.txt`
  **行数相同、`label_` 逐个相同、11 处差异全是字符串字面量** ⇒ 视图的 `label_%08x` 可以直接当 `pos`
  （补丁没有 `insert-after` / `delete`）。
- 结构：所有鼠标读都在 **`mouse-callback 32`（十六进制 `0x32` = 50 ms）** 的回调体里；主轮询体一个鼠标都不读。
  ⇒ 不给输入就什么都不会发生（`get-input-type` + `sleep 1` + `jmp`）。

## 位置区间

**本轮没有位置门**：「显示 / 隐藏」没有专属位置块 ⇒ 用**值门**（`0x546e03` 物品 / `0x703e2e` 施設，
见 `## 输入点`）。两份右侧绘制的**入口是静态候选**（见 `## 待核`），⛔ 未过 run 判据前不进本表。

复现：`apps/emulator-lift/scripts/plugins/routes/scenario-save17-alchemy.ts`（值门 = 两个 id 槽之一
`!= 0`；离开后轮询都回 `0`）。

## 输入点

- **第一配方 = 主列表当页第 0 行**：`(370,205)`（1280×720 参考系）。
  列表逐行画在 `y = 0xC0 + i*0x23`（行高 **`0x23`** = 35），每页 **8 行**（`b7df = b7e0*8 + i`）；
  `205 ∈ [0xC0, 0xC0+0x23)` ⇒ 页内第 0 行。页号是 `local b7e0` ⇒ 这个坐标只保证"**当页**第 1 行"，
  不保证"列表全局第 1 条"。
- **hover 只在"鼠标位置变化"时重算**（`ALCHEMY.BIN.txt:204-207`：先比较上次采样的 x / y，位置没变
  就跳过整个命中判定）⇒ 必须**持续** wiggle；⛔ 不要"停在同一坐标等 N 帧"。
  ★ 另有一条时序：进屏后 ~1 s 内命中测试会返回 `-1`（列表尚未可命中），而"位置不变就不重算"
  会让状态**永远停在 -1** ⇒ 单次 wiggle 不够（2026-12-05 实测：一次 wiggle 的 run 读不到 id；
  `scenario-save17-alchemy` 用每 200 ms 一行内 wiggle、≤25 轮 / 5 s）。
  离开同理：移到列表之外的坐标（引擎没有 leave 边沿，未命中才清选择）。
- **hover 命中后写哪个 id 槽 = 两套 id 空间**（同一张成品表 `6bab3e[row]`，`row = local b7f1`）：

  | 分支条件 | 写入的 global | 是什么 | 消费者 |
  |---|---|---|---|
  | `6ba756[row] == 2` | `global-int 703e2e` | **施設 id** | `f02c` 的**施設 footprint 预览**（`:3276` 的 `jcc` 是值门；名字走施設名表 `0x1F5BA`） |
  | `6ba756[row] != 2`（tab 0） | `global-int 546e03` | **物品 id** | `f02c` 的**物品 tooltip** 分支（`:3241`）+ tab≠0 的 `d0f4` 分支（`:3033`/`:3054`/`:3060`）。⚠ tab 0 的**材料面板 `d0f4` 读的是 `b7f1`**（`:2893`/`:2941`），不读本槽 |

  行级证据（`dist/views/data/ALCHEMY.BIN.txt`）：
  - `:3156` `eq (11add) (11ad3) 0`（只有 tab 0 走下面两条）；`:3159` 读类型表 `6ba756`；
  - `== 2` ⇒ `:3162` 读 `6bab3e` ⇒ `:3163` `mov (global-int 703e2e) (local-ptr 2)`；
  - `!= 2` ⇒ `:3167` 读同一张表 ⇒ `:3168` `mov (global-int 546e03) (local-ptr 2)`；
  - `:3174` 在 **tab != 0** 时把 `546e03` 写成**列表元素**（`b7f6`；tab 0 时本槽是 `6bab3e[b7f1]` = 物品 id）。
  - `:3276` `jcc (global-int 703e2e) ffffffff label_0000f9ec`（`== 0` ⇒ 跳过施設段）；
    `:3277` 才是那条 `draw-texture 708 …`（施設框 `(886,292) 316×165`）。
  - 隐藏（两个值回 0）没有专属块：`label_0000efb0`（`:3226`）每次进 hover 分派都先清
    `b7f1` / `546e03` / `703e2e`。⇒ 「显示 / 隐藏」只能**按值判**。

  **run 读数（2026-12-05，`scenario-save17-alchemy`，headless）**：SAVE17 → REIGN 按钮 7 → ALCHEMY
  → hover `(370,205)` ⇒ 该行 `row=6`、`6ba756[6]=1` ⇒ 走 `!= 2` 分支：**`703e2e` 保持 0、
  `546e03=0x33`**（运行期池文本 `城砦拡建圖紙Ⅰ`）。⇒ **两个槽都要读**（先物品、为 0 再施設）才能覆盖全部行。
- **右侧两个面板不是一回事**（静态普查，`ALCHEMY.BIN.txt`）：
  - **材料面板** = `label_0000d0f4` @ `pos 0xD0F4`（`:2877`）：tab 0 的矩形 `(830,46) 411×200`
    （`:2881`），逐行画 **3 个材料槽**（`:2891` 的 `i < 3`）——**配方材料在这里**；
  - **施設 footprint 预览** = `label_0000f02c` @ `pos 0xF02C`（`:3235`）：矩形 `(886,292) 316×165`
    （`:3277`），菱形格 = 施設占地 `W×H`（`:3278-3310`）——**不是配方树**；
  - 物品 tooltip（`f02c` 的 `546e03 != 0` 分支，`:3241-3273`）文本层 `(262,485) 492×92`。
  ⇒ 调试 layer `(840,260)~(1220,440)` 落在**施設预览**的区域里；item `0x33` 那行走 tooltip 支，
  所以该框里不会画 ALCHEMY 自己的东西（layer 是插件的覆盖层，不是它的面板）。
- **右下「戻る」= 本屏自己的按钮（⛔ 不是公共 UI / 父脚本）**：ALCHEMY 的**唯一**一条 `i12e`
  （`label_0000d70`，`:210`）的**第 4 项**（0 基下标 = **4**）：
  - 命中矩形：框表第 4 项（slot `0x15`）= `[0, 0x47, 0, 0x2d]`、基准 `bx[4]=0x479` / `by[4]=0x24c`
    ⇒ **`x ∈ [1145,1216]`、`y ∈ [588,633]`**（中心 **`(1180,610)`**）；绘制是 `label_000098e4` 的
    `draw-texture 2c8 … 0x477 0x24a 0x4b 0x31`（= `1143..1218 × 586..635`）
    ⇒ **热区 = 可见贴图向内缩 2 px**（不是"贴图外另有一块热区"）。
  - 点击分派：`label_00002534` → `label_000028a8`（`3f7 == 4`）⇒ `3f4 = 1`（主轮询体 `:183` 退出）
    ⇒ 脚本 `exit` ⇒ 回到父脚本 `STUDIO.BIN`（它 `:60` 的 `call-script` 返回）⇒ 换屏回 **`REIGN`**。
    两个全局 `a3141` / `708ad8` **不同时为 0** 才走这条（都为 0 只响一声提示音）；SAVE17 的 run 读数是
    `a3141 = 0x1`、`708ad8 = 0x0`。
  - **hover 不是可选项**：分派读的是 `3f7`（当前 hover 下标），而它只在"鼠标位置变化"的回调里重算
    （`:204-210`）⇒ 点之前必须先 move 到按钮上。**按下时长不用管**：`input.click` 由 executor 拆成
    "臂上 → ≥1 个 CursorPos 读点后按下 → ≥2 个 KeyLevel 读点（+2 个 guest 回调）后抬起"。
    ⛔ `down` / `up` 在插件层**不施加**（`intent_executor.cpp:85-89`）：实测永远停在 `queued`，还会堵住队列。
  - run 读数（2026-12-05 / SAVE17 / headless / `scenario-save17-alchemy` §输入点 d）：
    `(1180,610)` move + 200 ms 后 `local 3f7 = 0x4` ⇒ click 一次 ⇒ `driver: 换屏成功`
    （`REIGN` 有命中；4 s 内 46,370 次 ALCHEMY 命中 = `exit` 前的清理尾巴，末尾 200 ms 为 0）+
    helper `left ALCHEMY ⇒ hide`；窗口档最后一帧 = REIGN（`.tmp/alchemy/back.png`）。
    **负对照**：旧点 `(1204,650)` 在按钮**下沿之外 15–17 px** ⇒ `3f7 = 0xffffffff`（`i12e` 未命中），
    `move→click ×2` / `等 200 ms 再点` / `400 ms 后再补一下` 全不换屏（4 s 内 12,205–13,432 次命中）；
    照 INFOIT 热区猜的 `(1225,660)` 也是 `-1`、不换屏（exit 2）⇒ **本屏不复用 INFOIT 的按钮几何**。
- 坐标真源 = `apps/emulator-lift/scripts/plugins/lib/scene/ALCHEMY.ts`（1280×720；⛔ 不在消费方另抄一份；
  「戻る」= `ALCHEMY_BACK_BUTTON` `(1180,610)`，推导就在那个常量的注释里）。

## 模式按钮（製作 / 分解 / 強化）

> 目的：给 HUD（`alchemy-helper`）一条**稳的模式判据** —— 只在「製作」显示。三个按钮走同一个
> handler `0x26CC`，只改 guest local **`11ad3`**；它才是模式。

### 命中框与中心（`i12e` @ `pos 0xEBC`，`:210` 的第 0/1/2 项）

ALCHEMY 全屏只有**一条** `i12e`（`label_0000d70`）。框表 `local 5 + 4n`（`:72-114`）第 0/1/2 项 =
`[0, 0x79, 0, 0x33]`；横基准 `bx[0..2] = 0x30`、纵基准 `by = 0x1CC / 0x208 / 0x244`（`:115-124`）；
补偿四元组（`local 1..4`）无写者 ⇒ 恒 0 ⇒ **闭区间**命中框：

| 项 | 按钮 | 命中矩形（闭区间，1280×720） | 中心 | 半开写法 `w×h` |
|---|---|---|---|---|
| `0` | **製作一覧** | `x∈[0x30,0xA9]`、`y∈[0x1CC,0x1FF]` | `(0x6D,0x1E6)` = (109,486) | `0x7A×0x34` |
| `1` | **分解一覧** | 同 x、`y∈[0x208,0x23B]` | `(0x6D,0x222)` = (109,546) | `0x7A×0x34` |
| `2` | **強化一覧** | 同 x、`y∈[0x244,0x277]` | `(0x6D,0x25E)` = (109,606) | `0x7A×0x34` |
| `3` | **装備変更**（正上方，**不是模式**） | `x∈[0x29,0xB0]`、`y∈[0x16C,0x1A7]` | `(0x6D,0x18A)` = (109,394) | `0x88×0x3C` |

- 热区 = 贴图**内缩 2 px**（三个模式按钮的贴图是 `draw-texture (19A+i) … 0x2E (0x1CA+i*0x3C) 0x7D 0x36`，
  `:2263-2271`）—— 与「戻る」同一条做法。
- `3f7 = 3` 走 `0x2794` 块（写 `global 93465 = 3` → `call-script FELLOW`），**不改 `11ad3`**；
  从 FELLOW 回来仍是原模式。⛔ 不要把它混进模式表。
- 坐标真源 = `apps/emulator-lift/scripts/plugins/lib/scene/ALCHEMY.ts` 的 `ALCHEMY_MODE_BUTTONS` /
  `ALCHEMY_EQUIP_BUTTON`（消费方 `routes/scenario-save17-alchemy-modes.ts`）。

### 模式值 = guest local `11ad3`

- **唯一写点**：`0x26CC` 块的 `mov (local-int 11ad3) (local-int 3f7)`（`:642`）⇒ 取值集合恰为 `{0,1,2}`。
  `0` = **製作**（有配方表 / 成品+材料两套 id 的那一页）、`1` = 分解、`2` = 強化。
  `0` 的三条静态旁证：`0x9338` 用 `11ad3` 选标题 / 条带 / 按钮贴图（`:2243-2287`）、`0xD0F4` 在
  `11ad3 == 0` 走 3 槽配方材料、`!= 0` 走 6 槽另一套面板（`:2879-3072`）、hover 分派在
  `11ad3 == 0` 时走配方表（`:3156-3174`）。
- ⛔ **不能用 `3f7` / `3f5` / `3f6` 判模式**：它们是**鼠标 hover 下标**，每次移动都被改写
  （`:204-218`；`0x146C` 只把 `3f7` 复制进 `3f5/3f6`）。点击的同一拍 `3f7` 是刚 move 出来的按钮下标，
  下一拍鼠标一动就变 —— 拿它当模式会在鼠标移到列表时"退回製作"。
- 可读段：模式跨回调持久（ALCHEMY 运行期间任何一拍都在同一个 local 帧里）；插件消费方读点 =
  任意 `{script:"ALCHEMY.BIN"}` 命中（`alchemy-helper.ts` 的脚本级订阅）。
- 常量真源 = `lib/guest-input.ts` 的 `ALCHEMY_MODE_LOCAL_ID` / `ALCHEMY_MODE_CRAFT` /
  `ALCHEMY_MODE_DISMANTLE` / `ALCHEMY_MODE_ENHANCE`。

### 切换后的收尾（`0x26CC`，`:641-655`）

`11ad3 = 3f7` → `11ad4 = 11ad3` → `call 605C`（按 `11ad4` 选语音/编号）→ `b7e0 = 0`（页码回第 0 页）
→ `call 6B0C`（按 `11ad3` 重建列表）→ `call 8E20`（清 `b7f1` / `546e03` / `703e2e`、`fill-zero` 若干 local）
→ 7 个 draw（`7518 / 9338 / 98E4 / A7B0 / D0F4`）→ `jmp 6058`（= `ret`）。

- **不 call `0x146C`**（回调不需要重登记：切换发生在回调内部）、**不 call-script 任何脚本**、
  **不写 `global 93465`**。对照：装備変更（`0x2794`）才写 `93465`、`call-script FELLOW`、`call 0x146C`。
- 副作用：`0x8E20` 已把 `546e03 / 703e2e` 清 0 ⇒ **旧的 hover id 不会残留**；但也意味着
  "用 `546e03 != 0` 当显示门"在切模式这一拍会假隐藏/假显示 ⇒ 模式判据只能用 `11ad3`。

### HUD gate（`alchemy-helper`）

- 每次 `{script:"ALCHEMY.BIN"}` 命中先读 `tick.local.int(11ad3)`：
  `!== 0` ⇒ **同一拍**清 `panel` / `lastKey` / `pendingId` / `pendingKind` / `pendingInfo` / `craftMode`，
  打一行 `alchemy-helper: mode=0x… ≠ 製作 ⇒ hide`，**不再解析 hover、不再画 HUD**。
- `render` 只在 `craftMode && panel` 时画（INFO 按钮跟着面板一起消失；非製作也不接受 INFO 边沿）。
- 切回製作**不恢复旧面板**：列表 / 页码已被 `0x26CC` 重建、旧 row / 材料不再对应 ⇒ 重新 hover 一行
  才显示（`lastKey` 已清 ⇒ 同一 id 也会重新解析）。
- 离开 ALCHEMY（装備変更 / 戻る）继续走原有 3×200 ms 规则，与模式门无关。

### 复现（2026-12-06 / win32 / RelWithDebInfo / headless）

```powershell
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata --present headless `
  --skip-logo --audio off --time-limit 180 `
  --plugin alchemy-helper --plugin scenario-save17-alchemy-modes
```

读数（2026-12-06 / win32 / RelWithDebInfo / headless；本次实现后）：**exit 0**，stderr 76 行，
依次（只摘判据行）：

- `alchemy-helper: show/lock item 0x33 row=6 type=1 …`（hover 首配方）；
- `driver: mode=0x0（製作）`（进屏模式；`11ad3` 初值 = 0 的首次 run 证）；
- `driver: click 分解 @ (109,546)` → `alchemy-helper: mode=0x1 ≠ 製作 ⇒ hide`
  → `driver: mode=0x1（分解）`；
- `driver: click 製作 @ (109,486)` → `driver: mode=0x0（製作）`；
- 再 hover ⇒ **第二条** `alchemy-helper: show/lock item 0x33 row=6 …`
  → `driver: mode=0x0（製作）+ hover item=0x33` → `plugin-exit (code 0)`；
- ⛔ 无 `gate timeout`、⛔ 无 `warn`、⛔ 无 `MessageBoxA` / `Depth が不正です`。

窗口档（同命令 `--present window --present-screenshot "…\frames\f-{frame}.bmp"`）：exit 0、181 帧；
`f-0140` = 分解模式（`11ad3 = 1`，右侧 6 槽面板、**HUD 与「情报」按钮消失**）⇒
`.tmp/alchemy-modes/mode-dismantle.png`；`f-0181` = 切回製作 + 再 hover（**HUD 重新出现**）⇒
`.tmp/alchemy-modes/mode-craft.png`。

## 配方提取

> 数据层 = ALINIT 启动期灌入的一组**并列数组（SOA）**；`ALINIT.BIN` 是这些 global 的唯一写者。
> 行号 **1-based**（`ALINIT.BIN.txt:6-7` 第一行写 `6ba757 = 2` / `6bab3f = 1`，而基址是 `6ba756`）
> ⇒ **row 0 永远不写**、读 row 0 得 0；有效行 `1..986` 且**有空洞**（不是连续）。
> ⚠ 这是**六份 ALINIT 的并集**（`ALINIT.BIN` + `$1$`..`$5$`）；单份 `ALINIT.BIN.txt` 是 **346 行 / `1..913`**
> ⇒ 单存档可能只加载一部分，⛔ 不要把 458 当"游戏里能看到的配方数"。

| 表 | 基址 | 槽宽 | 语义 |
|---|---|---|---|
| 类型 | `0x6BA756` | 1/行 | `1` = 物品配方、`2` = 施設配方 |
| 成品 | `0x6BAB3E` | 1/行 | 成品 id（按 type 解释成物品 / 施設 id） |
| 材料 id | `0x6C0CE6` | **4/行** | `6C0CE6 + row*4 + k`（`k = 0..3`） |
| 材料必要数 | `0x6C1C86` | 4/行 | 与材料 id 同形、同下标；读到 id == 0 停 |

- **反查行没有反查表** ⇒ 线性扫：`for row in 1..0x3E7: if 6BA756[row]==wantType and 6BAB3E[row]==id: hit`。
  `wantType` 是 **id 空间的一部分**：同一数值可能两边都有（`0x33` 同时是物品 row 6 / type 1 与
  施設 row 110 / type 2），只按成品表扫会命中错误的行。
- **材料实际最多 3 个**（**六份 ALINIT 并集**的 458 条有效行：slot0 458 / slot1 430 / slot2 320 /
  **slot3 = 0**；单份 `ALINIT.BIN.txt` 是 346 行、slot 346/323/219/0 ⇒ 单存档可能只有一部分），
  但表宽是 4 ⇒ 上界按 4 写、读到 `0` 停（`d0f4` 是逐槽判 `0` 后跳过，`:2894`）。
- 名字：材料 / 物品 = `0x18E40 + id`（`ITEM` 名表）；施設 = `0x1F5BA + id`（`PLINIT`）。
- 该行是否"可做"：`91CDB[row]` / `6B9F86[row]`；材料是否够：`8CEBB[mat] − 10B2B[mat] >= 需要数`
  （`d0f4:2943-2950`，差 < 需要数 ⇒ 数字改 `FF3030`）。

**item `0x33` 的三条读数（本路由的验收真值）**：

| 量 | 地址 | 值 | 证据 |
|---|---|---|---|
| type | `0x6BA75C` | `1` | `ALINIT.BIN.txt:69`；`ALCHEMY.BIN.txt:3159` |
| product | `0x6BAB44` | **`0x33`**（= 51。`ITINIT.BIN.txt:267` 静态池文本 `城砦拡張図面Ⅰ`；运行期叠加汉化后池文本是 `城砦拡建圖紙Ⅰ`；`rawId = 0x18E73`） | `ALINIT.BIN.txt:70`；`ALCHEMY.BIN.txt:3162` |
| mat0 | `0x6C0CFE` / `0x6C1C9E` | **`0x26F` × 1**（植物の乾皮） | `ALINIT.BIN.txt:76-77` |
| mat1 | `0x6C0CFF` / `0x6C1C9F` | **`0x220` × 1**（茶の魔術糸） | `ALINIT.BIN.txt:78-79` |
| mat2/3 | — | 未写 ⇒ 0（读到 0 停） | — |

⇒ 反查 ⇒ **row = 6**。run 交叉验证：`b7f1=6`、`6ba756[6]=1`、`546e03=0x33`（2026-12-05 实测，
见 `## 输入点`）。**本路由已把这三项写成断言**：item / row / 材料（`0x26F`×1 + `0x220`×1）任一不符
⇒ `exit(5)`（⛔ 不是"读到什么算什么"）。

## 「必要 / 所持」的来源

材料面板 `label_0000d0f4` 每个材料槽画三样东西：**名字**（物品名表 `18E40 + matId`）、**必要**、**所持**。
后两者不是宿主算的 —— **引擎每帧都线性查这三张数组**（没有缓存、没有反查表）：

| 量 | 怎么读 | 证据（`dist/views/data/ALCHEMY.BIN.txt`） |
|---|---|---|
| 循环 | `k = 0 .. 2`（`407` = 槽号；`lt … 3`） | `:2891` `lt (local-int 11add) (local-int 407) 3` |
| 材料 id | `6C0CE6[row*4 + k]`（`row = b7f1`） | `:2893` `lookup-array-2d (local-ptr 2) (global-int 6c0ce6) (local-int b7f1) 4 (local-int 407)` |
| 必要 | `6C1C86[row*4 + k]` | `:2941` 同形读、`:2942` `i205 55 103 …` 画 |
| 所持 | `8CEBB[matId] − 10B2B[matId]` | `:2943` 读 `8cebb`、`:2944` 读 `10b2b`、`:2945` `sub`、`:2956` `i205 55 141 …` 画 |
| 不够 ⇒ 红 | `所持 < 必要` ⇒ 数字改 `FF3030` | `:2946-2948` 再读必要数 + `lt`；`:2949-2950` `i076`/`i077` `ff3030` |

- `lookup-array`（opcode `0x61`）语义 = **取址**：`地址 = base + 4×下标` ⇒ `8CEBB[matId]` 就是
  global 池下标 **`0x8CEBB + matId`**（与名字表 `18E40 + itemId` 同一口径）。
  `lookup-array-2d`（`0x12C`）= `base + 4×(row×行宽 + col)`，行宽 `4`。
- **`8CEBB` = 持有池**（item id 索引、宽 `0xFA0` = 4000 格）：`FIELD.BIN.txt:12202` 有
  `memcpy (global-int 8cebb) (global-int ab299) fa0`（同宽）。写侧 `ADDSTOCK.BIN.txt:6-8` 是
  **读 + 封顶检查**（`add` 出候选值、`gr … 63` 判上限），**真写点**在 `:57-58`
  （`mov (local-ptr 1) 63` = 封顶写回）与 `:65-67`（`add (local-ptr 1) (local-ptr 0) (global-int 546e04)`
  = 累加写回）——`lookup-array` 返回**地址** ⇒ 对指针赋值即写池。
- **`10B2B` 恒 0**：`:2160` 只有 `fill-zero (local-int 10b2b) fa0`，**全脚本没有一处写它**
  （20 处引用 = 1 处 `fill-zero` + 19 处 `lookup-array` 读）⇒ 本脚本里「所持」就等于 `8CEBB[matId]`。
  它是 **local**（不是 global）⇒ **插件读不到它**，⛔ 不要假装减过 `10B2B`。
- run 读数（2026-12-05 / SAVE17 / `scenario-save17-alchemy` / headless + window）：材料 `0x26F`
  **held = 0**、`0x220` **held = 5**，必要数都是 `1` ⇒ **`held < need` 的 `0x26F` 那格标红**
  （`0 < 1` ⇒ `FF3030`；截图里游戏面板那一格就是红的）、`0x220` 的 `5` 不红。
  ⚠ 这是**该存档**的读数：`held` 随库存变 ⇒ 路由**只打印、不硬断言**；硬断言的是 item / row / 每槽必要数。

## alchemy-helper（常驻 HUD）

- **是什么**：发行插件 `apps/emulator-lift/scripts/plugins/alchemy-helper.ts`（`--plugin alchemy-helper`）。
  hover 到 ALCHEMY 的配方时，在右侧 `(840,260) 380×180` 画一层 HUD。
  ★ **2026-12-06 起 HUD 只有"每个材料一行"**（用户口径）：标题（可选）+ 每行 `<材料名>`（空 ⇒ `(none)`，
  截到 20 字符）+ 行尾 `[资料]` 按钮。⛔ 不再画 need / held / rawId / `expect` / `item <id> row <n>`
  —— 那些读数照样进日志（`show/lock … materials=0x26f need=1 held=0, …`），只是不上屏。
  文字 `font: "host"`（Amayui CN）。
- **hover 触发**：订阅 `ctx.at({script:"ALCHEMY.BIN"})`，每次命中只读 1–2 个 global
  （`0x546e03` 物品 → 为 0 再 `0x703e2e` 施設）。真正的解析 = `lib/alchemy.ts` 的
  `resolveAlchemyHover`（反查配方行 + 读材料 + 物品名），放在 `ctx.task` 的 200 ms 轮询里
  ⇒ ⛔ handler 里不扫 999 行成品表。
- **锁定**：面板一旦显示，**hover 离开配方（`0x546e03` 回 0）不清**。只有两种情况会动它：
  ① hover 到**别的** id ⇒ 重新解析并**刷新**面板（`kind:id` 变化才扫表；同一 id 不重复扫）；
  ② **离开 ALCHEMY**：连续 3×200 ms 没有本脚本的任何 `at` 命中 ⇒ 判"已离开本屏" ⇒ 清面板并打
  `alchemy-helper: left ALCHEMY ⇒ hide`。判据是"脚本还在不在执行"，⛔ 不是"id 是否回 0"
  （id 回 0 只是离开列表行）。
- **为什么必须锁定**：真机右上角的材料面板**只在 hover 时显示**，鼠标**不能移过去操作** ——
  移过去就离开列表行、面板跟着消失。⇒ 插件面板必须**独立于游戏 hover**（自己持有读数、自己画），
  鼠标才能移开去看 / 去点；后续要做交互式 HUD（切页签、点击、对比）也才有立足点。
- **用法**（cwd = `apps/emulator-lift`；插件**不自驱读档 / 不点鼠标**，玩家自己读档进 ALCHEMY）：

  ```bash
  ./out/amayui-cli.exe --game-dir ../../links/install --appdata <私有 appdata> \
    --present window --skip-logo --audio off --plugin alchemy-helper
  ```

  自动化复现 = 两个插件叠加（驱动到"ALCHEMY + hover 首配方"，再依次留：首行 4 s / 第 2 行 4 s /
  移开 3 s / 点「戻る」回 REIGN）：

  ```bash
  ./out/amayui-cli.exe --game-dir ../../links/install --appdata <私有 appdata> \
    --present headless --skip-logo --audio off --time-limit 180 \
    --plugin alchemy-helper --plugin scenario-save17-alchemy
  ```

  读数（2026-12-05 / win32，两插件叠加；helper 的全部 `show/lock` / `hide` 行）：
  - ① `[plugin alchemy-helper] info: alchemy-helper: show/lock item 0x33 row=6 type=1 materials=0x26f need=1 held=0, 0x220 need=1 held=5`
    （首行锁定）；② 驱动 hover 列表第 2 行 `(370,245)` 后 ⇒ 第二条
    `show/lock item 0xe7 row=502 type=1 materials=0x26f need=1 held=0, 0x1a6 need=1 held=1`
    （**换物品刷新正对照**）；③ `moved away 3s` 之后**没有** hide（锁定）；
  - ④ 右下「戻る」`(1180,610)`（**本屏自己的按钮**；命中矩形 `[1145,1216]×[588,633]`，见 `## 输入点`）
    move + 200 ms → click **一次** ⇒ `driver: 换屏成功` + `alchemy-helper: left ALCHEMY ⇒ hide`
    （**离开正对照**；窗口档最后一帧是 REIGN，`.tmp/alchemy/back.png`）。
  - ⚠ 旧读数 `(1204,650)` 是**坐标错**（在按钮下沿之外，`i12e` 返回 -1、点击只响一声），
    不是 helper / 公共 UI 的问题；A–D 的负对照与 E/F 的正读数见 `## 输入点`。
  - 窗口档 `.tmp/alchemy/helper-hover.png`（首行 hover）/ `helper-refresh.png`（第 2 行 hover）/
    `helper-locked.png`（移开 3 s 后面板仍在）/ `helper-left.png`（旧版兜底「装備変更」离开后的装备界面）。
- **面板位置的唯一真源** = `apps/emulator-lift/scripts/plugins/lib/scene/ALCHEMY.ts` 的
  `ALCHEMY_DEBUG_LAYER`；⛔ 不在插件里另抄坐标，⛔ 不读配置域。

### 材料行 `[资料]` 按钮（2026-12-06）

> 每个材料一行、行尾一个 `[资料]`；点它 = "打开情报 → アイテム 页 → 这个材料所在的 tab/行 → 选中该行"。
> 全链（INFO → INFOIT → 写 tab/首行 → 重画 → 点行选中）与判据在 `INFOIT.md` §材料跳转，这里只记 **ALCHEMY 侧**。

- **矩形**：`ALCHEMY_HELPER_MATERIAL_BUTTONS`（3 个 `72×24`，`x = 1120`、`y = 300/330/360`；面板
  `(840,260,380,180)` 内、行距 `ALCHEMY_HELPER_MATERIAL_LINE = 30`）。**下标 = 材料槽序**，
  与 `panel.materials[i]` 一一对应。★ 为什么 3 个：数据层**最多 3 个材料**（`readAlchemyMaterials`：
  6 份 `ALINIT` 并集的 458 条有效行里 slot3 **0 次**使用）⇒ 2 个会让第 3 个材料没有按钮。
- **命中**：在 `ALCHEMY_INPUT_READ_POS`（`0xE14`，见下节）读光标 x/y + 按钮位；左键 `0 → 1` 且落在
  第 `i` 个矩形 ⇒ `pendingJumpMaterial = panel.materials[i].itemId`，日志
  `alchemy-helper: material jump item=0x… material=0 <x,y>`。
  ⛔ 命中判定**不依赖 `render`**（headless 不跑 `render`；`render` 只记 `drawnMaterials` 供日志）。
- **提交闸门 = 连续 2 个输入读点都 `down==0`**（`jumpUpReads >= 2`）：材料按钮按下命中后从头数
  "左键已抬起"的输入读点，连续两个才算数，之后下一次 `0xD50` 的 `jmp` 上才发 scriptlet。
  理由（两次实测踩过）：
  ① `input.click` 的**抬起**有宿主闸门（+2 guest 回调 / 500 ms 兜底），提前换脚本会让那条待抬起
  落进 **INFO** 的回调，而 INFO 的行分派正好发生在**抬起** ⇒ INFOIT **提前**打开（tab 0）、本插件的
  click 落空；
  ② 只"见过一次 `down==0`"不够 —— `mouse-callback 32` 是**按时间闸的周期泵**（`0xcd`），读点不依赖
  `WM_LBUTTONUP` 已被 guest 派发 ⇒ 宿主已经消费 SDL up、guest 队列里那条 up 还没派发时就能读到 0；
  多等一个读点（≈ 一个 32-tick 泵周期）让它先在 ALCHEMY 里派发掉。
- **用户手测 symptom（2026-12-06）**：真实鼠标点 HUD 的 `[资料]` 后**只打开了 INFOIT、没有定位到
  tab/row**。实测同签名 = INFOIT 在 helper 的 INFO 点击**之前**出现（`diag.stderr.txt`：INFO 只走 2 个
  读点、`INFO 第 4 行 click` 从未发生，INFOIT 却是 **tab 0**）⇒ 滞留的 up 被 INFO 当成"点了第 4 行"。
  现在 `INFOIT` 若在 `jumpPhase` 还没到 `INFOIT_SCAN / SCROLL / DONE / MISS` 时出现 ⇒
  `log.warn("alchemy-helper: INFOIT 早于 INFO 点击出现（stray up?）⇒ 放弃本次跳转")`、`jumpPhase = IDLE`、
  清 pending，**不再尝试写 tab/scroll**（⛔ 不是静默卡住）。详见 `INFOIT.md` §材料跳转 的"两个坑"。
- **复现**：`--plugin alchemy-helper --plugin scenario-save17-alchemy-material-jump`
  （读数：`material jump done tab=1 row=160 first=160 setScroll=ok stepRoute=0x1b14 step=ok …`；
  `material select click @ (1000,130) row=160 off=0` → `material select=ok selected=0x26f … detail=ok`；
  `driver: material jump verified … thumbY=400` → `driver: material select verified selected=0x26f …`）。
  ★ 跳转的收尾：`a44c`（tab，`edit.local.set`）→ `a444 = first−1` + `7EA = 0`（`edit.local.set`）→
  **`callGuest 0x1B14`**（INFOIT 自己的 page-step：`a444 += 1` 夹到 `[0,a448]` → **自己重算 `3f6`** →
  重画列表 / 滚动条 / 选中条）。⛔ 插件**不抄** thumb 公式 —— 抄过一次，结果是"列表滚到 row 160、
  thumb 停在顶部"；`7EA` 的极性（`0` ⇒ +1、`1` ⇒ −1）也以实测为准。细节见 `INFOIT.md` §材料跳转 §3。
- **选中目标行（2026-12-06 末轮）**：定位完 tab/首行后，在**同一条 INFOIT 主循环尾 `jmp` 链**上
  再点一次行：`off = row − first`、`y = 116 + 28·off + 14`、`x = 1000`（`INFOIT_ROW_*` /
  `INFOIT_LIST_CLICK_X`，真源 `lib/scene/INFO.ts`）；引擎的行分派在**左键抬起**写
  `local 0xB3F6 = 该行物品 id` 并画选中条 ⇒ 插件下一拍读 `0xB3F6` 断言 == 材料 id，
  再补 `callGuest 0x7BFC` 刷新左详情（点击分派本身不调它）。读数 + 截图见 `INFOIT.md` §材料跳转 §4/§7；
  `off ∉ [0, a446)` 时只 warn、不点（⛔ 不把选中写到别的物品上）。

## alchemy-helper · INFO 按钮（**已移除，2026-12-06**）

> ⚠ **本节是历史**：HUD 改成"每个材料一行 + `[资料]`"之后，面板下方那个单个「情报」按钮
> （`ALCHEMY_HELPER_INFO_BUTTON` `(840,448,140,28)`）**不再画、也不再接受点击**；
> 它对应的驱动 `routes/scenario-save17-alchemy-helper-info.ts` 会停在 `driver:info` 的 `gate timeout`。
> 现状见 §材料行 `[资料]` 按钮 + `INFOIT.md` §材料跳转。下面的内容保留，因为它解释了
> **INSTALL/INFO 往返、`callGuest 0x283C` 栈平衡、为什么必须重登记 mouse-callback** ——
> 材料跳转的 scriptlet 用的是**同一对 ops**。

> 目的：在 **ALCHEMY 内部**点 helper 面板下方的「情报」按钮加载 `INFO.BIN`，**不退出 ALCHEMY**；
> INFO 的 `exit` 回到 scriptlet 的下一条 op `callGuest 0x283C`（= ALCHEMY 自己的
> `call label_0000146c` + 7 个 draw + `jmp 0x6058`），再回主轮询体 `0xD24` ⇒ **输入回调已恢复**。
> ★ 本步的判据 = "INFO 往返 + 输入恢复"：`call 0x146C` 重登记 joy / mouse callback，
> 返回后 hover 能再次读到物品 id（helper 再打一条 `show/lock`），且**不弹**
> `Depth が不正です`（那条只在 callback 没恢复时由 `get-input-type` 触发）。

- **输入读点锚 = `ALCHEMY_INPUT_READ_POS`（`pos 0xE14`）**（真源 = `tools/script-positions.json`，
  经 `gen --write` 生成；消费方 `alchemy-helper.ts`）。窗口 = `ALCHEMY.BIN.txt:204-206` 的
  `ne / ne / or`（3 条，`at=0`、`to=start`）。
  - ⛔ **不能锚 `read-mouse-button` 那条（`0xE08`）**：`lift_instr_hook` 在**指令执行前**触发 ⇒
    锚在读指令本身上，`3f1` 还是**上一次**的值。`0xE14` 是 `read-mouse-pos`（`0xDF4`）/
    `read-mouse-button`（`0xE08`）之后的第一条 ⇒ 这一拍读到的 `3ed/3ee/3f1` 才是当前值。
  - 回调的两条分支（`3fd != 0` 的 `mov 3f1=1` + `jmp 0xE14`，与 `3fd == 0` 的读段）都汇到 `0xE14`
    ⇒ 一个点覆盖整段输入读。
- **三格 guest local**（真源 = `lib/guest-input.ts`，⛔ 与 global 池不是同一地址空间）：
  `3ed` = 光标 x、`3ee` = 光标 y、`3f1` = 按钮位图。位义 = `60-ops-input.md` 的 0x108：
  **引擎位 0 = 逻辑左键、置位 = 按下**（`3fd != 0` 的支直接把 `3f1` 写 1，也落在"按下"位）。
- **按钮矩形 = `ALCHEMY_HELPER_INFO_BUTTON` `(840,448,140,28)`**（中心 `(910,462)`；真源 =
  `lib/scene/ALCHEMY.ts`，⛔ 插件里不抄坐标）。它在调试面板 `(840,260,380,180)` **下方 8 px**、
  不压面板文字 / ALCHEMY 自己的列表与右侧两个块。`render` 只在**窗口档 + 面板非空**时画
  `draw.rect` 底 + `draw.text("情报", {font:"host"})`；`pendingInfo` 为真时换成黄底（点中高亮）。
- **边沿检测 / 提交**（两个同步 `ctx.at`，都在 `alchemy-helper.ts`）：
  1. 在读点 `0xE14` 读三格 local；**左键由 `0` 变 `1`**（`buttons & 1`）且 `(x,y)` 落在按钮矩形内
     ⇒ `pendingInfo = true`（`lastInfoDown` 记上一拍，模块级，`start` 清空）。
  2. 主轮询体尾的 `jmp`（`ALCHEMY_SCRIPTLET_JMP_POS = 0xD50`，每轮都走）上，若 `pendingInfo`
     ⇒ `tick.scriptlet([{op:"callScript", id: INFO_SCRIPT_ID}, {op:"callGuest", pos: ALCHEMY_REGISTER_POS}])`，
     日志 `alchemy-helper: INFO button ⇒ accepted=… applied=… code=…`，然后清 `pendingInfo`。
     `applied=false` 只 warn（发行插件 ⛔ 不 exit）。
- **scriptlet ops = 两条**：`callScript INFO`（INFO 自包含，⛔ 不需要预置 global；见 §返回语义）
  + `callGuest 0x283C`（`ALCHEMY_REGISTER_POS`；真源 = `tools/script-positions.json`，经 `gen --write`
  生成）。`callGuest` = AGE 的 `call`（opcode `0x8F`），把"下一条指令的位置"压进当前帧的返回栈、
  跳到当前脚本体内的目标；`op` 形状 = `{op:"callGuest", pos}`（`pos` 与 `ctx.at` 同坐标）。
  - ⛔ **不调 `sub (local-int 3f7) 0 1`**：它是 FELLOW 支的专用语义（把当前 tab 减一），
    本按钮从任意 tab 都能点 ⇒ 调了会把 tab 改错。
  - `INFO_SCRIPT_ID = 0x00000035`（`lib/script-ids.ts`；本安装 `SYS4INI` 的 ALF 文件表下标）。
    核对命令（应打印 `INFO.BIN`）：
    `node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(i.entries[0x35]?.filename)})"`
  - ⚠ 它是 **unified file id、随安装变**，⛔ 不是 guest global。
- **返回 = `callGuest` → `0xD24`**：宿主把 ops 写进 scratch `0x39000000`，patch 这条 `jmp`，
  末尾自动 `jmp` 回它的**原目标**（`label_00000d24`）。`callScript INFO` 的返回位置 = 下一条 op
  （`callGuest`）；`callGuest` 的返回位置 = 下一条（尾条 jmp）⇒ 执行链是
  `INFO` → `callGuest 0x283C`（`call 0x146C` + 7 draw）→ `jmp 0x6058`（`ret`）→ 尾条 jmp → `0xD24`。
- **★ 为什么必须 `callGuest` 0x283C（INFO 覆盖 `mouse-callback`）**：`mouse-callback`（0xCC）是
  **引擎级一格**，INFO 入口把它登记成自己的；INFO `exit` 后若直接回主轮询体，`get-input-type`（0xCD）
  会检查"当前帧脚本名 == callback 登记时的脚本名" ⇒ 不相等时引擎弹
  `Depth が不正です ALCHEMY.BIN != INFO.BIN`（`MessageBoxA`；窗口档是**系统模态**，会挂住整局）。
  `call 0x146C` 重登记 joy / mouse callback（`0x0CC8`）⇒ 回到 `0xD24` 时 `get-input-type` 看到的是
  ALCHEMY 自己的 callback。
  - **对照读数（旧版，不调 `callGuest`）**：驱动在 `0xD24` 当场 `exit` ⇒ headless 0 条 MessageBox，
    但输入**没恢复**（hover / 点击不再更新，helper 面板 3×200 ms 后隐藏）。
  - **本版**：不在 `0xD24` exit，让 `get-input-type` 真的执行；返回后再等 1 s、移回首配方 wiggle，
    读到非 0 物品 id（= ALCHEMY 的 mouse callback 在跑）才 `exit(0)`。外部判据 = stderr 里
    **0 条** `Depth が不正です` / `MessageBoxA`，且有**第二条** `show/lock`。
- **复现（2026-12-05 / win32 / RelWithDebInfo / headless）**（cwd = `apps/emulator-lift`；
  `--appdata` 必须是副本，⛔ 不写 `saves/`）：

  ```powershell
  .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata --present headless `
    --skip-logo --audio off --time-limit 180 --plugin alchemy-helper --plugin scenario-save17-alchemy-helper-info
  ```

  读数（2026-12-05 / win32 / RelWithDebInfo / 本次实现后）：**exit 0**，17 s；stderr 79 行，依次
  `alchemy-helper: show/lock item 0x33 row=6 …` →
  `alchemy-helper: INFO button down @ (910,462)` →
  `alchemy-helper: INFO button ⇒ accepted=true applied=true code=none` →
  `driver: INFO.BIN reached (pos=0x684)` →
  `alchemy-helper: left ALCHEMY ⇒ hide`（INFO 静态屏 3 s 无 ALCHEMY 命中）→
  `driver: click INFO 戻る @ (1240,681)` →
  `driver: INFO 退出 ⇒ callGuest 命中 ALCHEMY register 块（pos=0x283C，已跳过 sub 3f7 1）` →
  `alchemy-helper: show/lock item 0x33 row=6 …`（**第二条**：返回后 hover 重算）→
  `driver: ALCHEMY hover 已恢复（item=0x33）⇒ 输入回调重登记生效` → `plugin-exit (code 0)`；
  ⛔ 无 `gate timeout`、⛔ 无 `MessageBoxA` / `Depth が不正です`、⛔ 无 `warn`。
  - ⚠ 对照读数（**旧版**：ops 只有 `callScript`、且不在 `0xD24` 提前 exit）：窗口档会在
    `get-input-type` 里弹 depth 模态框并挂住；headless 一次 run 打 **4 条**
    `user32!MessageBoxA … Depth が不正です ALCHEMY.BIN != INFO.BIN`。本版靠 `call 0x146C`
    重登记 ⇒ **0 条**。
  - 窗口档（同命令 + `--present window --present-screenshot "…\shots-callguest\f-{frame}.bmp"`）：
    exit 0、244 帧。INFO 段 = `f-0139..f-0197`（59 帧同一画面）；返回后的 ALCHEMY =
    `f-0231..f-0244`（helper 面板 +「情报」按钮 + 右侧材料面板**重新出现**），且与点击前的
    `f-0120..f-0133` **逐像素相同**（BMP MD5 同为 `D52545B1…`）⇒ 跳过 `sub 3f7 1` 后屏状态没变。
    抓屏 `.tmp/scriptlet/after-info.png`（取自 `f-0242`；⛔ 无 `Depth` 模态）。
- **实现落点**：`alchemy-helper.ts`（两个 `at` + `render` 按钮）、`lib/guest-input.ts`（3 个 local +
  左键位）、`lib/script-ids.ts`（INFO id）、`lib/scene/ALCHEMY.ts`（按钮矩形）、
  `tools/script-positions.json`（读点锚 + `ALCHEMY_REGISTER_POS`）、
  `routes/scenario-save17-alchemy-helper-info.ts`（驱动）、
  宿主 `src/host/instr_hook.{h,cpp}`（`ScriptletOpKind::CallGuest` / 编码 / 校验）、
  `src/ui/script_quickjs.cpp`（`callGuest` 解析）、`scripts/plugins/plugin.d.ts`（类型）、
  `tests/instr_hook.cpp`（两个单测）。

### FELLOW 清理块与 `callGuest` 栈平衡

`label_00002794` 是 ALCHEMY 列表的 `3f7 == 3` 支（`ALCHEMY.BIN.txt:657-674`）。helper 的 INFO 按钮
`callGuest` 直接落在 `sub (local-int 3f7) 0 1` 的**下一条** `call label_0000146c`（`pos 0x283C`）。

| pos | 指令 | 作用 |
|---|---|---|
| 0x2794 | `eq (local-int 11add) (local-int 3f7) 3` | 块入口 |
| 0x27B0 | `jcc (local-int 11add) ffffffff label_000028a8` | 不是 tab 3 ⇒ 跳走 |
| 0x27CC | `play-sound-effect 39a5 1` | — |
| 0x27E0 | `i0b5 1` | — |
| 0x27EC | `detach-texture 190 640` | — |
| 0x2800 | `mov (global-int 93465) 3` | — |
| 0x2814 | `call-script 5111` | ⚠ **不是** `call 0x146C`（任务书字面量 `0x2814` 实测是这条） |
| 0x2820 | `sub (local-int 3f7) 0 1` | FELLOW 专用：tab 3 → 2；**跳过** |
| **0x283C** | `call label_0000146c` | 重登记 joy / mouse callback（`0x0CC8`） |
| 0x2848..0x2890 | 7 × `call`（`0x8e20 / 7518 / 9338 / 98e4 / a7b0 / d0f4 / 9f28`） | 重绘 |
| 0x289C | `jmp label_00006058` | `0x6058` = `ret`（块尾） |

- **为什么跳过 `sub 3f7 1`**：`3f7` 是当前 hover / tab 下标；这条只在 FELLOW（tab 3）支里把 3 减成 2
  （离开 FELLOW 页）。helper 的 INFO 按钮从任意 tab 都能点 ⇒ 调它会改错当前 tab（save17 进屏是 tab 0）
  ⇒ 从 `0x283C` 起执行，tab 不动，只做"重登记 + 重绘"。
- **`callGuest` 栈平衡**：`call`（`0x8F`）只压**一个**"下一条指令的位置"（= 本 op 位置 + 3 个 dword：
  1 个操作数 ⇒ 4 + 8 = 12 B）。payload 布局 = `[callScript 12 B][callGuest 12 B][尾条 jmp 12 B]`
  ⇒ 被调块最后那条 `ret`（`0x6058`）弹回的位置**正好是 payload +12 的尾条 jmp**；尾条再 `jmp`
  回 `0xD24`。⇒ **净栈深 0**（本块内自己的 `call` / `ret` 也成对）。
- **宿主校验 / 编码**（`instrHookScriptletBuild` + `instrHookScriptlet`）：`pos ≥ 0x3C`、
  `pos − 0x3C < 16 MiB`、4 字节对齐；目标 `body + (pos − 0x3C)` 必须在**当前脚本体**
  `[body, body+0x01000000)` 内、且**不落** scriptlet arena（`0x39000000..0x39002000`）。
  编码 = `8F 00 00 00 · 00 00 00 00 · ((pos − 0x3C) >>> 2)`（与 `jmp` 的 raw 同坐标，type 0）。
  越界 / 未对齐 ⇒ `bad_target`（⛔ 不写半条、⛔ 不静默截断）。
  单测：`instr-hook/scriptlet-call-guest`（12 B 字节 / 越界 / 栈平衡）+
  `instr-hook/scriptlet-call-guest-target`（目标落 arena ⇒ `bad_target`、入口一字节不写）。

## scriptlet POC（jmp）

> 目的：验证宿主的 `tick.scriptlet(ops)` 能**在一条 `jmp` 上换出子帧、再原帧返回**。
> 本 POC **只验证帧返回**，⛔ 不保证 ALCHEMY 的输入恢复（理由见本节末两条）。

- **入口 pos = `0xD50`**（`ALCHEMY.BIN.txt:185`，**主轮询体**尾的 `jmp label_00000d24`）。
  它每轮轮询都执行（`get-input-type` / `sleep 1` 之后）⇒ `ctx.at` 在进屏后任何一拍注册都能命中；
  尾部 `jmp` 回 `0xD24` ⇒ INFOIT 退出后 ALCHEMY 继续轮询。
  真源 = `tools/script-positions.json` 的 `ALCHEMY_SCRIPTLET_JMP_POS`（消费方
  `routes/scenario-save17-alchemy-scriptlet.ts`；经 `gen --write` 生成）。
  ⚠ **入口初始化段的 `pos 0x0F0`（`jmp label_00000188`，raw `0x53`）不能用**：它是
  `jcc (global-int 16dc) …` 的**条件支** —— `16dc == 0` 时走 `0x0FC`、**跳过 `0x0F0`**。
  2026-12-05 诊断 run 读数：`ALCHEMY first pos=0x3C global16dc=0x0`，随后
  `0x48 → 0xFC → 0x110 → … → 0x188`，整段**没有** `0x0F0` ⇒ 挂在那里会静默空等。
- **ops**（固定 API，≤16 条）：
  `[{op:"movGlobal", id: INFO_INFOIT_ROW_GLOBAL_ID, value: 3}, {op:"callScript", id: INFOIT_SCRIPT_ID}]`
  - `INFO_INFOIT_ROW_GLOBAL_ID` = guest global `0x708001`（`lib/guest-globals.ts`；`3` = INFO 第 4 行「道具」）；
  - `INFOIT_SCRIPT_ID` = **unified file id** `0x51F1`（`lib/script-ids.ts`；本安装 `SYS4INI` 文件表下标）。
    ⚠ 它是**文件表下标、随安装变**，⛔ 不是 guest global。
- **宿主行为**（固定合同）：当前命中指令必须是 `jmp`（`0x8C`）；宿主把 ops 写进 **scratch
  `0x39000000`**，patch 当前 `jmp`，并在末尾自动 `jmp` 回该 `jmp` 的**原目标**（这里是 `0xD24`）。
  回执 = `{accepted, applied, code?}`；驱动在 `applied=false` 时**响亮收口**（`exit(5)`）。
- **返回路径**：`callScript INFOIT` ⇒ `INFOIT.BIN` 子帧；点 INFOIT 的戻る ⇒ `exit` 回
  **ALCHEMY** 的 scriptlet 原帧，再从 `0xD24` 继续轮询。
  ⚠ **返回后仍需 `call 0x146C`**（登记 `joy-callback` / `mouse-callback 32`，位置 `0x0CC8`）：
  入口 jmp `0xD50` 在它之后，所以正常路径上回调**已经登记过**；但 POC 在"回到 ALCHEMY"当拍就
  `exit 0`，**没有复验** hover / 点击 ⇒ **不把"帧返回"当成"输入恢复"**。
- **最终判据 = 回 `0xD24`（⛔ 不是"脚本名还是 ALCHEMY"）**：真源 = `tools/script-positions.json`
  的 `ALCHEMY_SCRIPTLET_RESUME_POS`（`label_00000d24` 起 3 条，`pos 0xD24`）。驱动**先**取
  INFOIT 退出后的**第一条** ALCHEMY 指令 pos 并断言 `== 0xD24`（重跑的第一条是脚本头 ⇒ 当场
  `exit(5)`），**再**用 `awaitPosition(…, [0xD24, 0xD28), "driver:scriptlet-resume", …)` 过窗口门；
  超时 ⇒ `exit(5)`。
  为什么不能只等 `{script:"ALCHEMY.BIN"}`：尾条 `resume_raw` 坏了（变异 M1：改成 0）会从脚本头
  **重跑整本**、脚本名照样是 ALCHEMY ⇒ 那种门会**假绿**（2026-12-05 复审实测：M1 下旧驱动仍 exit 0，
  日志 `回到 ALCHEMY (pos=0x3c)`）。⚠ 只等 `[0xD24,0xD28)` 窗口也不够——重跑结束后**仍会再走到
  `0xD24`** ⇒ 所以"第一条指令"的断言是必须的那一半。
- **`pos` 在 scratch 期间无效 ⇒ `ctx.at` 不命中**：scriptlet 执行时当前指令已被 patch 到 scratch，
  已经离开脚本体的 `pos` 空间；同一条 `0xD50` 在那一趟**不会**再命中（INFOIT 是子帧、ALCHEMY 帧
  挂起）⇒ ⛔ 不要在 scriptlet 的同一点上叠订阅、也不要用它等"下一拍"。
- 复现（2026-12-05 / win32 / RelWithDebInfo / `out/amayui-core.dll` 21:09 / `--present headless`；
  cwd = `apps/emulator-lift`；`--appdata` 必须是副本）：
  ```powershell
  .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata --present headless `
    --skip-logo --audio off --time-limit 180 --plugin scenario-save17-alchemy-scriptlet
  ```
  读数：exit 0；stderr `driver: scriptlet accepted=true applied=true code=none`、
  `driver: INFOIT.BIN reached (pos=0x3c)`、`driver: 回到 ALCHEMY（resume pos=0xD24）`；
  ⛔ 无 `gate timeout`。
  窗口档（同命令 `--present window --present-screenshot "…\shots\f-{frame}.bmp"`）：exit 0、102 帧；
  INFOIT 段 = `f-0096..f-0102`，抓屏 `.tmp/scriptlet/infoit.png`。
  ⚠ 该帧只有 INFOIT 自己的文字层（黑底、戻る 未画）：直接 `callScript INFOIT` **没有经过 INFO 的
  背景 / 按钮初始化**，所以**画面不完整**；能点的只是 `(1240,681)` 的命中框（点后确实回到 ALCHEMY）。
  这正是"POC 只验证帧返回"的边界，⛔ 不要拿它当"INFOIT 单独调用可正常显示"的证据。

## 待核

- **材料面板入口候选 `pos 0xD0F4`**（`label_0000d0f4`，`:2877`）：静态唯一入口（`:3220` 的主路径 +
  切 tab / 点击后刷新共 6 处调用），但**未过 run 判据**（门命中 + 动作被消费 + 负对照）。
- **施設预览入口候选 `pos 0xF02C`**（`label_0000f02c`，`:3235`）：三个调用点（`:3221` 主路径、
  `:1324`、`:1461`），值门是 `703e2e != 0`；同样 **未过 run 判据**。
- **隐藏不可定位**：hover 离开与进入共用同一个回调 / 分派入口（`0xEFB0` 每次都先清
  `b7f1` / `546e03` / `703e2e`）⇒ 只能按值判（两个槽都 `== 0`），⛔ 不编位置区间。
- **`6ba756==2` 的行在哪**：探针读数（2026-12-05，**另起诊断路由**，不是
  `scenario-save17-alchemy` 的复现内容）：翻到第 2 页后 row 2..5 的 `6ba756` 是 2、会把
  它们的 id 写进 `703e2e`（实测 0x1 / 0x2 / 0x4 / 0x1f）。本路由不翻页，故这一条**不可由本路由复现**。
  ⚠ 与静态表的关系：静态表里 `0x1/0x2/0x4` 是 **row 1/2/3**、`0x1F` 的 type-2 行是 **row 101** ⇒
  那次诊断读的可能是**列表位置**而不是 `b7f1`（列表顺序 ≠ 行 id，见 `1B84` 的排序键重建）。要复核。
- **`3f5` / `3f7`**（本次命中 / 当前 hover 下标）与 **`b7f1` / `b7f6`**（配方行 id）的语义细节：
  三步取行（绘制 / 高亮 / 点击分派）同式互证；`i12e`（opcode `0x12E`）的语义真源在
  `data/spec/chapters/60-ops-input.md:399`。**已过 run 判据的下标**：`3f7 = 4` = 右下「戻る」
  （move 后 `3f7` 由 `-1` 变 `4`，点击 ⇒ 换屏，见 `## 输入点`）；`3f7 ∈ [0x13, count)` = 主列表
  （页内第 0 行）。其余下标（0–3 的 tab / 5–6 / 7–8 翻页 / 9–0x12 图标条）只有静态高亮位置，**未经点击验证**。
- **`704665` / `704539`（施設占地 W / H）没有 run 读数**：两者**没有任何脚本写**（引擎侧算），
  本屏只证它们是 `f02c` 的菱形格行列数（`:3278-3310` 的三条旁证：`DRAWPLANT` / `SELPLANT` / `INFOPL`）。
- **`546e03` 在 tab≠0 时是列表元素**：`:3174` 写的是 `b7f6`（列表元素；tab 0 的那条分支写
  `6bab3e[b7f1]` = 物品 id）。⛔ 不要把 `b7f6` 叫"行 id"。
