# INFOIT.BIN

> ★ **本文件的数值一律按十六进制读**（AGE 脚本视图的口径）：`global-int` 的 id、立即数（行高 `0x1C`、
> 行起点 `0x74`）、`label_%08x` 地址都是 hex。屏幕坐标的十进制只出现在括号 / 用户口径里
> （`(850,340)` = `(0x352,0x154)`）。
> ★ `label_%08x` = 指令网格地址，**不是**字节偏移；算法见 `README.md`（首条指令 @ `0x3C`，
> `pos = 0x3C + Σ(4 + 8×操作数个数)`）。本文全部地址由 `tools/script-positions.mjs` 的 `gridOf()`
> 对 `dist/install/INFOIT.BIN` 现算（命令见 §身份 的「怎么复现」）。
> ★ **证据等级**：§位置区间 的**区间**仍是静态候选；但 2026-12-05 的 run（`scenario-title-room-info`）
> 已跑通 **INFO → INFOIT → INFO**：`INFO` 的第 4 行（道具）`call-script` 起 `INFOIT` 子帧、
> `INFOIT` 的戻る `exit` 回父帧 `INFO`、`INFO` 再 `exit` 回**父帧 ROOM** —— 读数见 §运行读数。
> ⚠ 只覆盖这条链的入口 / 返回；§位置区间 A–F 各自的门命中 / 负对照仍未逐条跑。
> ★ **2026-12-06 又一条 run**（`scenario-save17-alchemy-material-jump`）：ALCHEMY → INFO → INFOIT，
> 用 `tick.edit.local.set` 写 tab / 滚动首行 + `callGuest` 重算 / 重画 ⇒ **tab 1 / row 160 / first 160**
> 与全局表判据对账一致，窗口档截图是**完整背景 + 資材 tab**；末轮再**点目标行**（`local 0xB3F6 = 0x26F`）
> ⇒ 绿框 + 左详情，见 §材料跳转。

## 身份

- 清单：`dist/views/data/INFOIT.BIN.txt`（1,670 行；**1,255 条指令**；头 `signature = SYS4450`；
  末条地址 `0x84A8`）。`dist/views/data/` 里同名清单**只有一份**（没有 `$N$` 变体）。
- ALF 条目名 = **`INFOIT.BIN`**。⚠ 下标随安装 / 补丁变 ⇒ 只写**脚本名**，⛔ 不写下标 / `call-script` 编号。
- `script` 身份名怎么来的：宿主 / 插件按 **marker 文件名**匹配（`INFOIT.BIN`），⛔ 不按 ALF 下标。
- **它是 `INFO.BIN` 的子帧**：
  - `INFO` 先写 `global 708001 = 光标行 − 1`（`INFO.BIN.txt:327`），再按 8 个值分派；
    `708001 == 3`（INFO 的第 4 行）就是 `INFOIT.BIN`（`INFO.BIN.txt:346-348`）。
  - 子帧由 **`call-script`** 建立（子帧号 = 父帧号 + 1、局部池重建、无参数通道），
    ⛔ **不是** `load-frame`。
  - 回归后 `INFO` 用 `global 708002` 恢复光标行（`INFO.BIN.txt:376`）；`INFOIT` 退出前写它
    （`INFOIT.BIN.txt:1663-1667`）。
- 结构：所有鼠标读都在 **`mouse-callback 10`**（opcode `0xCC`；视图的 `10` 是 hex ⇒ 轮询间隔
  `0x10` = 16 ms）的回调体 `label_00000638` @ `0x638`（`:71`）里；主轮询体是
  `get-input-type` + `sleep 0` + `jmp`（`:79-86`），**一个鼠标都不读**。
- 全文件 **`call-script` / `load-script` = 0 处**、**`mov (global-int 0)` = 0 处**（`rg` 读数，见下）
  ⇒ 切 tab 只是**同脚本重画**，没有换脚本 / 换屏。
- 怎么复现（静态；一次算出本文全部地址）：
  ```powershell
  node --input-type=module -e 'const fs=await import("node:fs"); const m=await import("file:///E:/Projects/amayui-re/tools/script-positions.mjs"); const p=await import("file:///E:/Projects/amayui-re/tools/lib/patch.mjs"); const b=new Uint8Array(fs.readFileSync("E:/Projects/amayui-re/dist/install/INFOIT.BIN")); const g=m.gridOf(p.disassemble(b)); for(const w of [0x670,0x6d8,0x6ec,0x6f8,0xa78,0xabc,0x2054,0x2104,0x21e4,0x2288,0x24f4,0x6580,0x753c,0x7760,0x7bfc,0x83d0,0x84a4]){const i=g.addr.indexOf(w); console.log("0x"+w.toString(16), i>=0?("ok len="+g.len[i]+" | "+g.rows[i]):"NOT-FOUND");} console.log("instrs="+g.rows.length,"last="+g.addr[g.addr.length-1].toString(16));'
  # 读数（2026-12-05 / win32）：0xa78 ok len=68 | i12e … · 0x84a4 ok len=4 | exit
  #   0x24f4 ok len=20 | mov (local-int a444) 0 · instrs=1255 last=84a8（**静态网格**读数，不是 run）
  rg -n 'call-script|load-script' dist/views/data/INFOIT.BIN.txt   # 读数：0 命中
  rg -n 'mov \(global-int 0\)' dist/views/data/INFOIT.BIN.txt      # 读数：0 命中
  ```

## 位置区间（候选表：run 只覆盖入口 / 返回，负对照未跑）

> ⚠ **本表的"区间"仍是静态候选**：2026-12-05 的 run（§运行读数）验证了读输入窗口（A）与子帧退出
> （F）的**门命中 + 动作被消费**；但**负对照**（点框外 / 只 resume 不动鼠标 / 点当前 tab 的滚动清 0）
> 仍未逐条跑 ⇒ ⛔ 不要把它写成"全部已转正"。

| 区间 `[lo,hi)` | 是什么 | 静态证据（`INFOIT.BIN.txt`） | 复现命令 | 状态 |
|---|---|---|---|---|
| `[0x670,0x6F8)` | **回调体的读输入段**（`i2fc` @`0x670` + `read-mouse-pos` @`0x6D8` + `read-mouse-button` @`0x6EC`）——插件的推荐门 | `:95` / `:101` / `:102` | 见下「A. 读输入门」 | **静态候选（未过 run 判据）** |
| `[0xA78,0xABC)` | **唯一一条 `i12e`**（opcode `0x12E`，68 B）：**29 项** = 1 戻る + 8 tab + 2 滚动条 + 18 行 | `:151`；下一条 `0xABC` = `:153` `mov (local-int 7d7) (local-int 7d5)` | 见下「B. hittest」 | **静态候选（未过 run 判据）** |
| `[0x1DA0,0x21E4)` | **点击分派体**：tab ⇒ `a44c = 7e0−1` + 4 个重画调用；行 ⇒ 读 `273C` 写 `b3f6`；戻る ⇒ `7dd=1` | `:510-577`；`0x1DA0` 的 `lt b3f7 7e0 0`，`0x21E4` 的 `mov a449` | 见下「C. 点 tab / 行」 | **静态候选（未过 run 判据）** |
| `[0x2288,0x24CC)` | **进屏建表**：`fill-zero a43c 8` + `i12f` 排序 + 按 tab 切片写 `273C` | `:592-621`；`0x24CC` = `mov (local-int a44e) 0` | 见下「D. 建表」 | **静态候选（未过 run 判据）** |
| `[0x24F4,0x2CFC)` | **页几何 + 热区重排**：`a444=0`、页行数 / 最大首行 / thumb 长、行热区开/关、选中 tab 拔高 | `:627-732`；`0x2CFC` = `add b3f7 1d4c0 3e8` | 见下「E. 页几何」 | **静态候选（未过 run 判据）** |
| `[0x83D0,0x84A8)` | **退出段**：`708002 = 0`（命中项 0）/ `708002 = −1`（否则）+ `exit` | `:1654-1670` | 见下「F. 退出」 | **静态候选（未过 run 判据）** |

**复现（逐字照抄 `apps/emulator-lift/scripts/plugins/README.md` 的私有 appdata 口径，⛔ 不写 `saves/`）**：

```powershell
# 0) 带控制层的实例（窗口档；--appdata 必须是副本）
node tools/emu-ctl.mjs list --json
node tools/emu-ctl.mjs pause

# A. 读输入门：停在 INFOIT 的读输入段（先 move 再 resume 一拍）
node tools/emu-ctl.mjs move 850 340      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs sample --json     # 期望 script=INFOIT.BIN、pos ∈ [0x670,0x6F8)

# B. hittest：move 到 tab / 行 / 戻る，各放行一拍，看 pos 是否落进 [0xA78,0xABC)
node tools/emu-ctl.mjs move 762 71       ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs move 850 340      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs move 1239 680     ; node tools/emu-ctl.mjs resume --for-ms 60

# C. 切 tab（只能点）：点前后读 local a44c / a444（插件 tick.local.int；控制层可 sample 看 pos）
node tools/emu-ctl.mjs move 821 71       ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs click 821 71      ; node tools/emu-ctl.mjs resume --for-ms 300
node tools/emu-ctl.mjs sample --json     # 期望仍 script=INFOIT.BIN（同脚本重画）

# F. 退出：点戻る ⇒ script 回 INFO.BIN、global 708002 = 0
node tools/emu-ctl.mjs move 1239 680     ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs click 1239 680    ; node tools/emu-ctl.mjs resume --for-ms 300
node tools/emu-ctl.mjs global-get --kind int --index 0x708002
node tools/emu-ctl.mjs sample --json     # 期望 script=INFO.BIN
```

**转正判据**：① 门命中；② 动作被消费（切 tab 后 `local 0xA44C` 变化**且** `local 0xA444 == 0`；
点行后 `local 0xB3F6` 变化；点戻る后 `script` 变 `INFO.BIN`）；③ 负对照不命中（点框外
`(640,700)` ⇒ `a44c` 不变；只 `resume` 不动鼠标 ⇒ 什么都不发生）。

## 运行读数（2026-12-05 / win32 / headless）

> ★ **第一次 run 读数**（判据 = 子帧的读输入窗口门 + `exit` 回父帧）。命令（cwd = `apps/emulator-lift`；
> 私有 appdata，⛔ 不写 `saves/`）：
>
> ```powershell
> .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\info\appdata `
>   --present headless --skip-logo --audio off --time-limit 180 --plugin scenario-title-room-info `
>   2> ..\..\.tmp\info\run.stderr.txt 1> ..\..\.tmp\info\run.stdout.txt
> # 读数（2026-12-05）：exit 0；stdout `stop      : plugin-exit @ …（正常结局） — plugin: exit (code 0)`
> ```
>
> 驱动 = `routes/scenario-title-room-info.ts`；`INFOIT` 的读输入窗口 = `[0x670,0x6F8)`（`i2fc` →
> `read-mouse-button`，视图 `:95-102`；常量 = `INFOIT_READ_INPUT_LO/HI`）。
>
> | 步 | `driver:` 读数（stderr） | `pos`（十进制 = 视图 label） |
> |---|---|---|
> | INFO → INFOIT | `INFOIT.BIN reached（读输入窗口；pos=1648）` | 1648 = `0x670`（`i2fc`） |
> | INFOIT → INFO | `INFO.BIN reached（returned from INFOIT；pos=1668）` | 1668 = `0x684`（`i2fc`） |
> | INFO → ROOM（父帧） | `ROOM.BIN reached（returned from INFO；pos=2700）` | 2700 = `0xA8C` |
>
> ⇒ **`INFOIT` 的 `exit` 回父帧 `INFO`**（`INFO` 用 `708002` 恢复光标）；`INFO` 的 `exit` 回它自己的
> 父帧 **ROOM** —— 与 §身份 / `INFO.md` §返回语义 的帧链口径一致。窗口档抓帧：`.tmp/info/infoit.png`
> （8 tab + 18 行列表；右下「戻る」在 `(1240,681)`）。
>
> ★ **frame kick（宿主侧静态屏问题）**：click 的抬起闸门还要"按下后 +2 个 Present 帧"；**ROOM** 的
> 按下不改变画面 ⇒ 帧不前进 ⇒ 抬起不放行（症状 = `local 6` 一直是 1、脚本停在 ROOM），需要移出 /
> 移回制造两次重画。**INFO 的第 4 行与 INFOIT 的戻る在本次 run 里按下就触发重画** ⇒ 松开自己落地
> （stderr 有 `松开已自己落地（已换到 …）⇒ 跳过 frame kick`），驱动自动跳过 kick。机制属**宿主侧**，
> 不是本脚本的门错；读数见 `.tmp/info/info-run.md`。

## 输入点

### 顶部 8 个 tab：`i = 1..8`，`T = i−1`

- 框 `[0,0x3B,0,0x1C]`、`bx = 0x2DD + 0x3B·T`、`by = 0x35`
  ⇒ 屏上 **x ∈ [0x2DD+0x3B·T, 0x2DD+0x3B·(T+1)]**、**y ∈ 0x35..0x51**（53..81）。
- 用户给的 8 个点逐点落位（x 中心 = `0x2FA + 0x3B·T`）：

| `T` | hittest `i` | x 闭区间（十进制） | 用户点 | 点击中心（1280×720） |
|---|---|---|---|---|
| 0 | 1 | 733..792 | 760 | 762 |
| 1 | 2 | 792..851 | 820 | 821 |
| 2 | 3 | 851..910 | 880 | 880 |
| 3 | 4 | 910..969 | 940 | 939 |
| 4 | 5 | 969..1028 | 1000 | 998 |
| 5 | 6 | 1028..1087 | 1060 | 1057 |
| 6 | 7 | 1087..1146 | 1120 | 1116 |
| 7 | 8 | 1146..1205 | 1170 | 1175 |

- **选中项的热区会被加高**：`0x24F4` 每次进屏 / 切 tab 都把 `i == a44c+1` 那一项的
  `by` 从 `0x35` 改成 **`0x2B`**、框底从 `0x1C` 改成 **`0x26`**（`:706-726`）
  ⇒ 选中 tab 的命中带变成 **y 0x2B..0x51**（43..81）；其余 tab 回 `0x35` / `0x1C`。
- **点 tab 会把滚动清 0**：分派 `0x2054` 写 `a44c = 7e0−1`（`:558`）后调 `0x24F4`（`:559`），
  而 `0x24F4` 的**第一条**就是 `mov (local-int a444) 0`（`:628`）
  ⇒ 点"当前已选中的 tab"也会把列表滚回顶部（`a44c` 不变，但 `0x24F4` 照跑）。
- **切换 tab = 同脚本重画**：`0x24F4` / `0x6580` / `0x7760` / `0x7BFC` 四个 `call`（`:559-562`）；
  没有 `call-script`、没有 `global 0`（见 §身份 的两条 0 命中）。
- **只写 global 切不了 tab**：当前 tab `local 0xA44C` 与滚动 `local 0xA444` 都是 **guest local**
  ⇒ 插件只能用 **`tick.local.int`** 读（`plugin.d.ts` 的 Tick 读口）；**写**它们要走
  `tick.edit.local.set`（§2 的持久写口）。★ `tick.patch` / `InstrPatchKind` 已于 2026-12-10 整条删除
  ⇒ "本拍临时改一个 local"也只能用 `tick.edit.local.set`，scriptlet 只剩单槽入口重定向
  （`ScriptletRedirect`）。**点击仍是引擎自己的入口**（它顺手把 `a444` 清 0 并重画，见下面两条）：
  `move` 到 tab 中心 → 下一拍 `click`（同一个 tab 框内两个不同点，保证 hover 重算 + 命中）。

### 下方是**可切换面板 + 可滚动列表**（不是"子 tab"层级）

| 量 | 位置（都是 **local**） | 语义 |
|---|---|---|
| 当前 tab | **`0xA44C`**（0..7） | 写：`:558`（点击）、`:625`（初始化 0）；读：多处（含 `:1363` 画 tab、`:1411` 画列表） |
| 每 tab 项数 | `0xA43C[tab]` | 建表时 `fill-zero a43c 8`（`:593`）后逐项 `+= 1`（`:613-618`） |
| 列表表体 | `0x273C`，行宽 **`0xFA0`**（4000 槽/行） | 读：`lookup-array-2d base=273C row=a44c 行宽=FA0 col=行号`（`:572`/`:1411`/`:1485`） |
| 列表首行 | **`0xA444`** | 滚动位置（0-based，行级）；`0x24F4` 重置 0（`:628`） |
| 本页行数 | `0xA446` | ≤ `0x12`（18）；单页时 = count（`:633` / `:645`） |
| 最大首行 | `0xA448` | `max(count−0x12, 0)`（`:634` / `:647`） |
| thumb 长 | `0xA447` | `max(8928/count, 0x2F)`（仅多页时算；`:651-654`） |
| thumb 顶 y | `0x3F6` | 初值 `0x7A`，切 tab 后按 `a444` 重算（`:671`） |

- 列表行 `i = 11..28`（`R = i−11`，0..17）：框 `[0,0x197,0,0x1C]`、`bx = 0x324`、
  `by = 0x74 + 0x1C·R` ⇒ 屏上 x `0x324..0x4BB`、y `[0x74+0x1C·R, 0x90+0x1C·R)`；
  `(850,340)` = `(0x352,0x154)`：`0x154 = 0x74 + 0x1C·8` ⇒ 落在 **R = 8**。
- 点行的消费：`0x2104` 段（`:565-574`）`a444 + (7e0−0xB)` 算行号 → `lookup-array-2d` 读 `273C`
  → 写 `local 0xB3F6`（已选物品 id）。**只改选中，不改滚动**。
- 戻る `i = 0`：框 `[0,0x3B,0,0x3B]`、`bx = 0x4BA`、`by = 0x28B` ⇒ 半开区间
  **x ∈ [0x4BA,0x4F6)、y ∈ [0x28B,0x2C7)**（与 `INFO` 的戻る同一矩形）。
- 滚动条 `i = 9 / 10`：静态框都是 `[0,0x1B,0,0x1F0]`、基准都是 `(0x4C4,0x7A)`
  ⇒ **两项静态矩形完全相同**（见 §待核 4：`i=9` 会先命中，thumb 分支静态不可达）。
- ⚠ **hover 只在鼠标位置变化时重算**（`:105-108`：位置没变就跳过整个命中段）⇒ 单次"停在同一坐标"
  的 click 不保证 `7e0` 被更新；复现要 `move` → `click` **两个不同点**。

## 内容消费（谁按这两个索引查表 / 画）

| 消费函数（`pos`） | 吃什么 | 干什么 | 证据 |
|---|---|---|---|
| `label_00002288` @`0x2288` | 5 张 global（`558745` / `55B625` / `E7852` / `55A685` / `6FF5AC`） | **建**每 tab 列表 `273C` + `a43c[8]` 计数 | `:592-621` |
| `label_000024F4` @`0x24F4` | `a44c` / `a43c`；写 `a444` / `a446` / `a447` / `a448` / `3f6` | 页几何 + 热区重排（含 tab 拔高、行开/关、滚动条禁用） | `:627-732` |
| `label_00006580` @`0x6580` | `a44c`（画 tab 条 `:1360-1384`）、`a444` / `a446`（画行）、`a44e`（详情） | 右侧总绘（tab 条 + 列表行 + 详情） | `:1302-1471` |
| `label_0000753C` @`0x753C` | `a44c` / `a444` / `a446` / `b3f6` | 选中条 | `:1473-1506` |
| `label_00007760` @`0x7760` | `a448`（画不画）、`a447` / `3f6`（thumb 长 / y） | 滚动条 | `:1508-1551` |
| `label_00007BFC` @`0x7BFC` | `b3f6` / `a44c` / `a444` | 高亮 + 详情刷新 + 清"新"标志 | `:1553-1630` |

- **tab 条是贴图，不是文本**：绘制循环 `label_00006AF0`（`:1360-1384`）只 `draw-texture`；
  选中用 atlas `srcY = 0x33A`（`:1371`）、未选中 `srcY = 0x362`（`:1381`），每格 `0x38` 宽
  ⇒ **tab 标题文本静态取不到**（见 §待核 1）。
- 列表内容也能直读：`itemId = local 0x273C + 0xFA0 * tab + row`（`row < local 0xA43C[tab]`）；
  ⚠ `0xFA0` 是**行宽**，不是元素大小。

## 材料跳转：`alchemy-helper` 的「每材料一行 + `[资料]`」

> 目的：ALCHEMY 的 HUD 每个材料一行（`<材料名>` + 行尾 `[资料]`），点它 ⇒ 打开 **INFO**（背景 / 纹理 /
> 计数都由 INFO 装好）→ 自动点 INFO 第 4 行（アイテム）→ **INFOIT** → 定位到该材料的 **tab / 行** →
> **点目标行选中**（右侧绿框 + 左侧该物品详情）。
> ★ 为什么**不能**直接 `callScript INFOIT`：INFOIT 自己**不画**全屏背景 / 顶条 / 常态戻る，
> 它的 60 个 `c0` 贴图依赖 INFO 的 `set-texture`，两张 `create-texture` 画布**未初始化**（宿主里呈黑）
> ⇒ 直接跳只有"黑底 + 文字列表"（`.tmp/infoit/render.md` §1.4 / §2、`.tmp/scriptlet/infoit.png` 与
> `.tmp/info/infoit.png` 两张截图对照）。**必须走 INFO。**
>
> 实现 = `apps/emulator-lift/scripts/plugins/alchemy-helper.ts` 的六相状态机（不用 `ctx.task` 的相位）；
> 驱动 = `routes/scenario-save17-alchemy-material-jump.ts`。

### 1. tab / 行的定位（都是 guest **local**）

| 量 | 槽 | 常量真源 | 读 / 写 |
|---|---|---|---|
| 每 tab 项数 | `0xA43C[T]` | `INFOIT_TAB_COUNT_LOCAL_BASE` | `tick.local.int(BASE + T)` |
| 列表表体（元素 = **物品 id**） | `0x273C + 0xFA0*T + R` | `INFOIT_LIST_LOCAL_BASE` / `INFOIT_LIST_STRIDE` | `tick.local.int(…)` |
| 当前 tab | `0xA44C` | `INFOIT_TAB_LOCAL_ID` | 读 `tick.local.int`；写 **`tick.edit.local.set`** |
| 滚动首行 | `0xA444` | `INFOIT_SCROLL_LOCAL_ID` | 同上 |
| 每页行数上界 | `0x12` | `INFOIT_PAGE_ROWS` | 只用于算首行 |

- 定位算法（INFOIT 在屏时，一次 O(0x2E3)）：`for T in 0..7 for R < A43C[T]: 若 273C+FA0*T+R == id ⇒ (T,R)`。
  ⚠ 列表由 `0x2288` 建**一次**（进屏时）⇒ **切 tab 不需要重打表**，只是换 `0x273C + 0xFA0*T` 那一行。
- **独立判据**（不复用上面那次扫描）：引擎自己的分类链
  `tabOf(id) = 6ff5ac[55a685[id]]`（先判 `55b625[id] != 0`；`INFOIT.BIN.txt:602-618`，
  三张 global 在运行期可读，见 `lib/guest-globals.ts` 的 `INFOIT_*_GLOBAL_ID`）。
  **两者对得上**才说明扫到的 tab 是引擎认定的那个 tab（run 读数：`0x26F` → 两条路都给 tab 1）。
- 首行：`first = max(0, min(R, count − page))`、`page = count ≤ 0x12 ? count : 0x12`。
  ⚠ `0x12` 是**十六进制 = 18**（`:630-634` / `:645-647` 的立即数；`0x24F4` 自己算
  `a448 = count − 0x12`）⇒ 写 `count − 12` 会超出引擎的最大首行（thumb y / 页内行数错位）。

### 2. 写 tab / 首行 = `tick.edit.local.set`（**持久**），⛔ 不是 `movLocal`

| 手段 | 语义 | 能不能用来跳 tab/行 |
|---|---|---|
| `tick.edit.local.set(index, value)` | 立即写**这一拍当前帧**的 int local，**不登记恢复**；下一拍读到的仍是新值（`plugin.d.ts` 的 `EditApi.local`、`instr_hook.h` 的 `instrHookEditLocal`） | ✅ **用这个**（写一次就够） |
| scriptlet `{op:"movLocal", id, value}` | 一次 scriptlet 里的**一条 `mov` 指令**；宿主在下一拍按 CAS **恢复**（one-shot） | ❌ 要让 tab/首行对**后续**绘制 / 点击分派继续生效，就得**每帧重写**，既慢又会和引擎自己的 `a444` 写点打架 |
| `tick.patch({localInt:id}, v)` | **已删除**（2026-12-10，`REQ-01M9EBPVAG7P4F0CYE9ANNH5GY`）：曾是"只对本条指令的 handler 生效"的瞬时覆盖，现在**不存在** | ❌ 不可用 —— 本拍临时改 local 用 `tick.edit.local.set`；scriptlet 只剩单槽 redirect |
| 点击 tab / 拖滚动条 | 引擎自己的分派（`:558` 写 `a44c`、`:628` 清 `a444`） | ⚠ 点 tab 会**把滚动清 0**，行只在前 18 行可点 ⇒ "精确到行"做不到 |

- 回执：`{accepted, applied, code?}`；失败码 `bad_target`（下标 ≥ 本帧 `int_count`）/ `no_key` /
  `not_hit`（不在 `instrHookProbe` 的窗口里）。插件把 `applied` / `code` 打进日志（`setTab=ok` / `setScroll=ok`）。
- **顺序**：先 `edit.local.set`（立即生效）→ 再 `tick.scriptlet`（handler 返回后才执行）⇒ 被调的
  函数看到的一定是新值。

### 3. 写完之后：**复用引擎自己的 page-step `0x1B14`**（⛔ 不在 JS 里抄 thumb 公式）

| 顺序 | `pos` | 常量 | 干什么 |
|---|---|---|---|
| ① 写 tab 之后 | `0x24F4` | `INFOIT_GEOMETRY_POS` | 页几何：**第一条就 `a444 = 0`**，再按 `a43c[a44c]` 重算 `a446`（本页行数）/ `a448`（最大首行）/ `a447`（thumb 长）/ `3f6`（thumb y）与 29 项热区（含选中 tab 拔高）。以 `ret` 结束（`:732`） |
| ② 滚到第 `first` 行 | `0x1B14` | `INFOIT_SCROLL_STEP_POS` | **INFOIT 自己的 page-step 例程**（`:467-502`，调用者 = 滚轮 `:214` / 摇杆 `:452`/`:464`）：读 `7EA` 方向 ⇒ `a444 += 方向`（夹在 `[0, a448]`）⇒ **自己重算 `3f6`**（`:494-497`，与 `0x24F4` 同一公式）⇒ `call 0x6580` / `0x7760` / `0x7BFC` 重画（`:498-500`）⇒ `i0b5 2` ⇒ `ret` |

- ★ **② 是 2026-12-06 的最终形态**：`3f6`（thumb 顶 y）只由引擎写（`0x24F4` 与 `0x1B14` 各一处），
  **⛔ 插件不抄那个公式**（抄了迟早和引擎分叉；实测确实分叉过：只写 `a444` 不重算 `3f6` 时列表滚到
  row 160 而 thumb 停在轨道顶部）。⇒ 插件只用 `edit.local.set` 写**两个**量：
  `a444 = first − 1` 与 `7EA = 0`，然后 `callGuest 0x1B14` 让引擎自己走一步。
  - ⚠ **`7EA` 的极性反直觉**（实测两次 run）：`7EA <= 0` ⇒ `a444 += 1`；`7EA > 0` ⇒ `a444 −= 1`
    （`:475-481` 用 `gr` 取 `7ea > 0`、`jcc` 在条件为 **0** 时跳到 `7eb = 1` 那支）。
    读数：写 `1` ⇒ `a444` 159→**158**；写 `0` ⇒ 159→**160**。⇒ 要"进一行"写 **0**。
  - `first = 0` 时写 `a444 = −1` 也成立（`+1` 后落到 0；`:484-490` 的越界闸门放行）。
  - **单页**（`a448 == 0`）该例程会**提前返回**（`:468-472`）⇒ 那时 `0x24F4` 已经设好 `a444 = 0`、
    `3f6 = 0x7A`，插件**不要**走 step（写 `−1` 会留下负的首行）。
  - 回执：`edit.local.set` 的 `applied`/`code` + `scriptlet` 的 `applied`/`code` 都进日志
    （`setScroll=ok stepRoute=0x1b14 step=ok setStep=ok`）。

- 四个函数在视图里都是 `call label_XXXX` 的目标（各自以 `ret` 结束）⇒ scriptlet 用
  `{op:"callGuest", pos}` 直接 `call` 它们（`CallGuest` = 指令 `0x8F`，返回位置 = payload 里的下一条）。
- **入口 = `INFOIT_SCRIPTLET_JMP_POS`（`0x62C`）**：主轮询体尾的 `jmp label_000005ac`（`0x8C` + type 0）
  ⇒ 只有这种指令能被宿主改写成"跳到 scratch 页"；尾条 `jmp` 回原目标 ⇒ 主循环照旧。
- 实测顺序 = phase 3（扫表 + 写 tab + `0x24F4`）→ phase 4（写首行 + 三个绘制），两拍分开：
  `0x24F4` 会把 `a444` 清 0，**必须**在它**之后**才写首行。

### 4. 选中目标行：点行（引擎写 `local 0xB3F6`）+ 补画左详情

> 2026-12-06 末轮：定位完 tab/首行之后，再**点目标行**，让引擎自己的行分派选中它 ——
> 右侧出现选中条（绿框，`0x753C`）、左侧出现该物品的详情（`0x2CFC`）。

| 量 | 值 | 真源 | 说明 |
|---|---|---|---|
| 目标行 y | `0x74 + 0x1C·off + 0x0E` | `INFOIT_ROW_Y0` / `INFOIT_ROW_H`（`lib/scene/INFO.ts`，十进制 116 / 28） | `off = R − first`（页内 0-based）；+`0x0E` = 半个行高（行中心） |
| 点击 x | **1000** | `INFOIT_LIST_CLICK_X` | 行热区 x ∈ `[0x324, 0x4BB)` = **[804, 1211)**（框 `[0,0x197,…]` + 基准 `0x324`，`:18` / `:167-169`） |
| 选中物品 id | **`0xB3F6`** | `INFOIT_SELECTED_LOCAL_ID`（`lib/infoit-locals.ts`） | 进屏清 0（`:50`）；**唯一写点 = 点行**（`:570-573`） |
| 可见页行数 | `0xA446` | `INFOIT_PAGE_ROWS_LOCAL_ID` | `off ∉ [0, a446)` ⇒ **不点**（点错行会把选中写到别的物品上） |

- **行分派在左键抬起**：`0x2104` 段（`:565-574`）是 `7d9 & 1 == 0`（键已抬起）那一支 ⇒
  `input.click` 的按下 / 抬起跨两个 guest 回调，**不能**在 click 的同一拍读 `0xB3F6`。
  实现里 phase 5 点、phase 6 每个 `jmp` 读，并用 `ctx.task` 的 200 ms 轮询计数做 1 s 超时（只 warn）。
- **点击自带 move**（宿主 `PointerCore::armClickAt` 先 `armMoveAt`）⇒ 不需要额外 `input.move`；
  `i12e` 的 hover 下标在按下前重算，行分派用的是它。
- **点击只画选中条**：行分派写 `b3f6` 后只 `call 0x753C`（`:574`）；`0x7BFC` 只在 hover 变化 /
  键转移时被调（`:158-172`）⇒ **左详情不会自己刷新**。实现里验证 `b3f6` 之后补一次
  `scriptlet([callGuest 0x7BFC])`：它 `a44e = b3f6`（`:1555`），末尾 `a44e != a44f` ⇒ `call 0x2CFC`
  画左面板（`:1624-1627`）。`0x753C` **不重复调**（点击已经画过；它的绘制结果由 `b3f6` 决定）。
- **hover 不改选中**：点击后鼠标停在该行，后续 hover 只改 `7E0` / 高亮 / `e7852` 的"New"标志，
  `b3f6` 只有点击分派会写；滚动条拖动也不写它（`:579-584` 只动 `a449`/`a44b`）。
- 常量落点：`INFOIT_SELECTED_LOCAL_ID`（hex，`lib/engine/locals/infoit.ts`）；`INFOIT_ROW_Y0` /
  `INFOIT_ROW_H` / `INFOIT_LIST_CLICK_X`（十进制坐标，`lib/engine/scene/INFO.ts`）。
  ⛔ 不在插件里写 `0x74/0x1C/0xB3F6` 字面量（`tools/test/script-map.test.mjs` 的 no-bare-hex）。

### 5. INFO 第 4 行那一步的两个坑（2026-12-06 实测踩过）

1. **⛔ 不能在"INFO 进场"就排队 move/click**：那时 INFO 的 `mouse-callback` 还没登记，注入的
   move/click 会被引擎自己的读点提前消费完 ⇒ INFOIT 永远不出现（实测症状：`INFO.BIN reached`
   之后什么都没有）。**门 = `INFO_READ_INPUT_LO`（`0x684`，回调体读输入段的第一条 `i2fc`）**。
2. **⛔ 不能在材料按钮的"按下"那一拍就 `callScript INFO`**：`input.click` 的**抬起**有宿主闸门
   （按下后 +2 个 guest 回调 / 500 ms 兜底）；提前换脚本 ⇒ 那条待抬起落进 **INFO 的回调**，
   而 INFO 的行分派恰好发生在**抬起**（`0x9F4` → `0x10F4` → `sub 708001 = 106−1` → `call-script`）
   ⇒ INFOIT 会**提前**打开（tab 0），本插件自己的 click 反而落空。
   **闸门 = 连续 2 个输入读点都 `down==0`**（`jumpUpReads >= 2`）：只等一次不够 ——
   `mouse-callback 32` 是按时间闸的周期泵（`0xcd`），读点不依赖 `WM_LBUTTONUP` 已被 guest 派发。
   若 `INFOIT` 仍在 `jumpPhase` 没到定位阶段（`INFOIT_SCAN/SCROLL/DONE/MISS`）时出现 ⇒ helper 打
   `warn("INFOIT 早于 INFO 点击出现（stray up?）⇒ 放弃本次跳转")` 并清 pending，**不写 tab/scroll**。
3. move 与 click 要隔 **4 个 INFO 回调**（`mouse-callback 32` = 50 ms ⇒ ≈200 ms）：guest 看到的坐标
   要等引擎下一次 `GetCursorPos`，INFO 的 hover 只在**位置变化**那一拍算（`i12e` 的命中下标 `103/104/106`）。

### 6. 锚（`tools/script-positions.json` → `lib/script-positions.ts`）

| 常量 | `pos` | 锚（基线指令窗口） |
|---|---|---|
| `INFOIT_SCRIPTLET_JMP_POS` | `0x062c` | `:86` 的 `jmp label_000005ac`（窗口 `jcc / eq / jcc / sleep 0 / jmp`） |
| `INFOIT_GEOMETRY_POS` | `0x24f4` | `:627` `mov (local-int a444) 0` 起（含 `a43c[a44c]` 与 `lte … 12`） |
| `INFOIT_SCROLL_STEP_POS` | `0x1b14` | `:467` `eq (local-int b3f7) (local-int a448) 0` 起（6 条：含 `gre a449` / `or` / `jcc` / `ret` / `gr 7ea`） |
| `INFOIT_DRAW_TAB_POS` | `0x6580` | `:1302` `add (local-int b3f7) 1d4c0 7d0` 起（★ 现在由 `0x1B14` 在 `:498` 内部调，插件不再直接 `callGuest`） |
| `INFOIT_DRAW_SCROLL_POS` | `0x7760` | `:1508` `add (local-int b3f7) 1d4c0 b54` 起（同上，`:499`） |
| `INFOIT_DRAW_HILITE_POS` | `0x7bfc` | `:1553` `call label_000082c8` 起（同上，`:500`） |

- 复现（静态，一次算出全部 `pos`）：
  ```powershell
  node tools/script-positions.mjs explain INFOIT_GEOMETRY_POS
  node tools/script-positions.mjs check     # 读数：66 个常量 / 66 个锚各命中 1 次
  ```
- ⚠ 这些锚是**静态网格**读数（视图行号 + 唯一窗口），**不是** run 读数；run 只证明"调它们之后
  画面 / local 对上了"（§7）。

### 7. 运行读数（2026-12-06 / win32 / RelWithDebInfo / `out/`）

```powershell
cd apps/emulator-lift
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\alchemy\appdata `
  --present headless --skip-logo --audio off --time-limit 240 `
  --plugin alchemy-helper --plugin scenario-save17-alchemy-material-jump `
  2> ..\..\.tmp\infoit\select-headless.err.txt 1> ..\..\.tmp\infoit\select-headless.out.txt
```

- **exit 0**；stdout `stop: plugin-exit @ … （正常结局） — plugin: exit (code 0)`；stderr **81 行**、
  **0 条** `gate timeout` / `warn:` / `error:`。
- helper 的读数（stderr，逐字；2026-12-06 加选中之后重跑）：
  `alchemy-helper: material jump item=0x26f material=0 @ (1156,312) drawn=0（等连续 2 个 down==0 读点后再提交脚本）` →
  `alchemy-helper: material jump item=0x26f jumpUpReads=2 ⇒ callScript INFO accepted=true applied=true code=none` →
  `INFO 第 4 行 move @ (850,340)` → `INFO 第 4 行 click @ (850,340)（第 5 个回调）` →
  `material jump item=0x26f tab=1 row=160 count=276 setTab=ok geometry=ok` →
  `material jump done tab=1 row=160 first=160 setScroll=ok stepRoute=0x1b14 step=ok setStep=ok max=258 len=47 thumbYBefore=122` →
  `material select click @ (1000,130) row=160 off=0 queued=true applied=false` →
  `material select=ok selected=0x26f row=160 off=0 y=130 detail=ok`。
- 驱动的对账读数：
  `driver: material jump verified tab=1 row=160 first=160 visible=1 count=276 item=0x26f thumbY=400`；
  `driver: material select verified selected=0x26f row=160 first=160 item=0x26f`
  （**全局表判据** `6ff5ac[55a685[0x26f]]` 也 = 1；`count=276` = `0x114`，与 `.tmp/infoit/locate.md` §3.3 的 H1 一致；
  `thumbY=0x190` = 引擎自己在 `0x1B14` 里算出来的那个值；`selected` 是**独立采样**的 `local 0xB3F6`）。
- **thumb 位置的三种形态**（同一窗口档，只差"谁写 `3f6`"）：
  - 只写 `a444`（最早那一版）：列表在 row 160，**thumb 贴在轨道顶部**（`.tmp/infoit/thumb-crop-old.png`，`3f6 = 0x7A`）；
  - JS 里抄公式写 `3f6 = 400`：thumb 到 62%（`.tmp/infoit/thumb-crop.png`），但与引擎分叉的风险；
  - **本版**：写 `a444 = 159` + `7EA = 0` → `callGuest 0x1B14` ⇒ 引擎自己算出 `3f6 = 400` 并重画
    （`jump.png` / `thumb-crop.png` 与"抄公式"那版**逐像素相同**，sha256 一致）。
- 窗口档（同命令 `--present window --present-screenshot ..\..\.tmp\infoit\jump.bmp`）：exit 0、
  同一组读数；抓屏 `.tmp/infoit/jump.png`（1280×720）里可见 **完整背景**（木纹 + "Information" 顶条
  + 笔记本框 + 左面板）+ **資材 tab 高亮** + 列表从 **161 植物的干皮** 起（ROW 160）+ 右下戻る
  + 底 `達成率 191/739 25%` ⇒ **不是黑底**；右侧 thumb 在轨道 **y≈400**（≈62%，与 `160/258` 一致；
  `.tmp/infoit/thumb-crop.png` 是同一列的 3× 放大裁剪）。
- **选中之后（2026-12-06 末轮）**：同一条命令加 `--present-screenshot ..\..\.tmp\infoit\select.bmp`
  ⇒ exit 0、读数多出 `material select click @ (1000,130) … off=0` + `material select=ok selected=0x26f …
  detail=ok`；`.tmp/infoit/select.png`（1280×720，由 BMP 转 PNG）里可见：
  **ROW 160「161 植物的干皮」整行有绿色选中框** + **左面板顶部标题「植物的干皮」**、
  `情報` 的 `分類 素材`、`説明 【素材: 植物的干皮】` ⇒ 点击选中与 `0x7BFC` 左详情都生效。
  ⚠ 旧 `.tmp/infoit/jump.png` 是**选中之前**的同一条链（左面板不是该物品的详情）——
  两张图对照即"选中前 / 后"。
- **2026-12-06 闸门修正后重跑**（headless + window 各一次；window 档真实光标停在 HUD 按钮
  ref `(1156,312)` ⇒ screen `(1197,477)`、全程不动）：两次 `exit 0`、读数与上面逐字相同
  （`jumpUpReads=2`）、**0 条** `warn:` / `gate timeout`；window 抓屏
  `.tmp/infoit/fix-race-window.bmp` 转 PNG 后与 `jump.png` **sha256 相同**（`093F41B1…5C50E1`）。
  驱动同时断言 thumb 不贴顶：`first > 0 ⇒ local 0x3F6 > 0x7A`（不重抄公式，只判"引擎重算过"）。

## 待核

1. **tab 标题文本**：脚本内 0 个 `draw-string` 落在 tab 循环里；标题是 atlas 图
   （`srcX = 0x49B+0x3A·i`、`srcY = 0x33A` 选中 / `0x362` 未选中）⇒ 文本取不到，
   要真机截图 / 字体池另证。
2. **5 张 global 的语义**：`558745`（排序键）/ `55B625`（过滤）/ `55A685`（id→记录号）/
   `6FF5AC`（记录号→tab）在语料里**没有 `mov` 写入者**（`6ff5ac` 全语料 0 个写点）⇒ 现在是
   "按读法命名的候选"，未过 run。`179C` 是 **local**（本脚本无写点 ⇒ 全 0，键只看 `558745`）。
3. **跳列表位置的精确映射**（点 thumb / 拖槽的静态推导）**未跑**；`InputApi` **没有 wheel**
   （只有 `click/move/down/up`）⇒ 滚轮不是可选路径；要跳页只能点 thumb / 拖槽
   （`0x1DDC` 的 `:519-535`，含 `a447` 整除的截断 ⇒ 未实测）。
   ★ **2026-12-06 补**：`alchemy-helper` 的材料跳转**不走**这条路 —— 它用 `tick.edit.local.set`
   直接写 `a444`（持久），所以"拖动映射 / thumb 命中"仍未验证，也**不再需要**验证。
   仍未验证的：点 tab 之后 `a444` 被清 0 这件事在**同一屏**里的可观察读数（没有单独的负对照 run）。
4. **滚动条第 9 / 10 项的静态框完全相同**：`i=9` 与 `i=10` 的框表都是 `[0,0x1B,0,0x1F0]`、
   基准都是 `(0x4C4,0x7A)`（`:16`/`:17`、`:36`/`:37` 的第 9/10 项）⇒ `i12e` 先命中 9，
   而"点 thumb"分支判的是 `7e0 == 0xA`（`:516-517`）⇒ **thumb 分支静态不可达**；
   是运行期改框 / 还是死代码，**无 run 读数**。
   （⚠ 本仓普查稿 §1.2 把第 9 项写成 `by = 0x35`、y `0x35..0x225`，与视图 `:37` 的
   `[28b 35×8 7a 7a]` 不符 —— 以 `:37` 为准，待 run 复核。）
5. **`a447` 的取整**：`8928/count` 是整除（`div`）⇒ thumb 长有截断；`max(…,0x2F)` 的钳位是静态读出来的
   （`:651-654`），未实测。
6. **`0x6FF5AC` 的值域**：是否 0..7 全覆盖、空 tab 是否显示（tab 条是贴图 ⇒ 空 tab 仍画出来，但列表为空）。
7. **`global 0xf800c`**（"要不要整体重画"标志）：在 `INFOIT` 内**没有置 1 的写点** ⇒ 谁置位待核。
8. **`7dd == 2` 的重入分支**（`:83-84` ⇒ `label_0000033C`，其中 `0x2288` 会把 `a44c` 清 0）：
   本文件内**没有写 `7dd = 2` 的点** ⇒ 死代码还是引擎侧写入，待核。
9. **本文区间仍是静态候选**：2026-12-05 的 run（§运行读数）只验证了**子帧进入 / 返回**（读输入窗口门
   + `exit` 回 `INFO`）；§位置区间 A–F 各自的**负对照**（点框外 / 只 resume 不动鼠标 / 点当前 tab
   的滚动清 0）仍未逐条跑。
