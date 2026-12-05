# REIGN.BIN

> ★ **本文件的数值一律按十六进制读**（AGE 脚本视图的口径）：`global-int` 的 id、立即数、`label_%08x`
> 地址都是 hex。屏幕坐标的十进制只出现在括号 / 用户口径里（`(1125,680)` = `(0x465,0x2A8)`）。
> ★ `label_%08x` = 指令网格地址，**不是**字节偏移；算法见 `README.md`（首条指令 @ `0x3C`，
> `pos = 0x3C + Σ(4 + 8×操作数个数)`）。本文全部地址由
> `node tools/script-positions.mjs` 的 `gridOf()` 现算（命令见 §身份 的「怎么复现」）。
> ★ **证据等级**：本文的区间**全部是静态候选**（只读反汇编 + 网格算术），**没有一次 run 读数**；
> 转正判据见 `README.md`「怎么改」与本文 §待核。

## 身份

- 清单：`dist/views/data/REIGN.BIN.txt`（3,492 行；**2,601 条指令**，末条地址 `0x100B8`）。
  `dist/views/data/` 里同名清单**只有一份**（没有 `$N$` 变体）。
- ALF 条目 = **`0x5266`**（`SYS4INI.BIN` 的 `entries[i]` 下标；`entries[0x5266].filename = "REIGN.BIN"`）。
  怎么查：
  `node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');console.log(0x5266,i.entries[0x5266].filename)})"`。
  ⚠ 这个下标随安装 / 补丁变；插件侧只写**脚本名** `REIGN.BIN`（宿主 marker 文件名精确相等）。
- `script` 身份名怎么来的：宿主 / 插件按 **marker 文件名**匹配（`REIGN.BIN`），⛔ 不按 ALF 下标。
- 进入 / 退出（只写机制）：
  - 进入：载入存档 17 后当前脚本 = `REIGN.BIN`（`scenario-save17-alchemy` 的 `loadSave(17, {expect:["REIGN.BIN"]})`）。
  - 退出：脚本自己写 **`global 0`**（`SYSTEM4` 按屏号换屏），例如按钮 7 ⇒ `global 0 = 7` ⇒
    `SYSTEM4` 调 `STUDIO`（ALF `0x5269`）⇒ `STUDIO` 再 `call-script` ALCHEMY。
- 与基线视图的网格一致性：`dist/install/REIGN.BIN` 的反汇编与 `dist/views/data/REIGN.BIN.txt`
  **`label_` 逐条相同**（补丁没有 `insert-after` / `delete`）⇒ 视图的 `label_%08x` 可直接当 `pos`。
  怎么复现（一次算出全部地址；输入是**游戏实际加载的** `dist/install/REIGN.BIN`）：
  ```powershell
  node --input-type=module -e 'const fs=await import("node:fs"); const m=await import("file:///E:/Projects/amayui-re/tools/script-positions.mjs"); const p=await import("file:///E:/Projects/amayui-re/tools/lib/patch.mjs"); const buf=new Uint8Array(fs.readFileSync("E:/Projects/amayui-re/dist/install/REIGN.BIN")); const g=m.gridOf(p.disassemble(buf)); for(const w of [0x2488,0x24cc,0x28b0,0x3068,0x6f44,0x6f8c]){const i=g.addr.indexOf(w); console.log(w.toString(16).padStart(4,"0"), i>=0?("ok len="+g.len[i]+" | "+g.rows[i]):"NOT-FOUND");} console.log("instrs="+g.rows.length,"last="+g.addr[g.addr.length-1].toString(16));'
  # 读数（2026-12-05 / win32）：2488 ok len=68 | i12e … ⇒ 24cc；6f44 ok len=20 | mov (global-int 0) 7
  #   instrs=2601 last=100b8（这行是**静态网格**读数，不是 run）
  ```
- 结构：所有鼠标读都在 **`mouse-callback 10`（`REIGN.BIN.txt:757`，回调体 `label_00002048` @ `:458`）**
  的回调体里；主轮询体一个鼠标都不读 ⇒ 不给输入就什么都不会发生。

## 位置区间（候选表：未过 run，按 README §12.9 本应进 `## 待核`）

> ⚠ **本表全部是静态候选（未过 run 判据）**：只证明"这一段代码做这件事"，**没有**"门命中 / 动作被消费 /
> 负对照不命中"三条 run 读数。⛔ 转正前不要把它写成"已验证的门"。

| 区间 `[lo,hi)` | 是什么 | 静态证据（`REIGN.BIN.txt`） | 复现命令 | 状态 |
|---|---|---|---|---|
| `[0x6F44,0x6F8C)` | **按钮 7（STUDIO）被消费**：`mov (global-int 0) 7` + `global 1 = 0` + `local 2cb = 1` | `:1583-1587`；唯一前驱是 `0x6EA0` 的 `eq 2ce 7`（`:1575`）⇒ `:1580` 落进本区间 | 见下「A. 按钮 7 正门」 | **静态候选（未过 run 判据）** |
| `[0x2488,0x24CC)` | **固定 UI 的 hittest 单条指令** `i12e`（opcode `0x12E`，8 个操作数） | `:516-517`（`label_00002488`）；下一条指令 `0x24CC` = `:518` 的 `lt` | 见下「B. hittest」 | **静态候选（未过 run 判据）** |
| `[0x28B0,0x3068)` | **反门**：没命中任何按钮 **且** 地图没格子时的「世界光标」段 | `:560`（`label_00002878` 的 `lt/jcc`：UI 命中 ⇒ 跳 `0x3068`）；`:654`（`label_00003068` 是上界） | 见下「C. 反门」 | **静态候选（未过 run 判据）** |

**⛔ 不要当门**：`0x6EA0`（`2ce == 7` 的**测试本身**，`2ce = 8` 也会执行到）、`0x3068`（UI / 地图共用）、
`[0x28B0,0x3068)` 当**正门**（它是"两个都没命中"，只能当反门）。

**复现（逐字照抄 `apps/emulator-lift/scripts/plugins/README.md` 的私有 appdata 口径，⛔ 不写 `saves/`）**：

```powershell
# 0) 带控制层的实例（窗口档；--appdata 必须是副本）
node tools/emu-ctl.mjs list --json
node tools/emu-ctl.mjs pause
node tools/emu-ctl.mjs screenshot .tmp/reign-hittest/reign.png   # 先确认底排 6/7/8 可见（= 25c==9）

# A. 按钮 7 正门：先移开 → 放行一拍 → 移到目标 → 放行一拍 → 点
node tools/emu-ctl.mjs move 640 360      ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs move 1125 680     ; node tools/emu-ctl.mjs resume --for-ms 60
node tools/emu-ctl.mjs sample --json     # 期望 script=REIGN.BIN、pos ∈ [0x2488,0x24CC)（B）或 [0x3068,0x3104)
node tools/emu-ctl.mjs click 1125 680    ; node tools/emu-ctl.mjs resume --for-ms 300
node tools/emu-ctl.mjs global-get --kind int --index 0x0    # 期望 0x00000007
node tools/emu-ctl.mjs sample --json                        # 期望 script=STUDIO.BIN 或 ALCHEMY.BIN

# C. 反门：鼠标停在按钮之外（三块都 miss）⇒ pos 落在 [0x28B0,0x3068)；停在按钮 7 上 ⇒ 不进
```

★ 目标只写"要观察到什么"，⛔ 没跑之前不要在本表写读数（§10：读数进文档、但读数必须真跑）。
**转正判据**：① 门命中（`sample` / `ctx.at` 计数 > 0）；② 动作被消费（`global 0 == 7` 且脚本变
STUDIO / ALCHEMY）；③ 负对照不命中（只 `resume` 不动鼠标 / 点 `(990,680)` = 按钮 8 / 不先 move 直接点）。

## 输入点

### 固定 UI 的 hittest = `i12e`（唯一一处）

- opcode **`0x12E`**（指令表 `argc = 8`，`name` 为空 ⇒ 视图印成 `i12e`）；语义真源 =
  `data/spec/chapters/60-ops-input.md:399`（规则 `CORE-INPUT-HIT-TEST-12E`）。
- 8 个操作数（`REIGN.BIN.txt:517`，单条指令长 68 B）：

  | # | 操作数 | 本脚本的值 | 语义 |
  |---|---|---|---|
  | 1 | `(local-int 2cc)` | 起始下标兼结果 | 命中 ⇒ 该框下标（0..count−1）；扫完没命中 ⇒ −1 |
  | 2 | `(local-int 0)` | `[0,0,0,0]` | 补偿四元组 `m0..m3` |
  | 3 / 4 | `(local-int 2c1)` / `(2c2)` | `read-mouse-pos` 的落点 | 鼠标 x / y（**裸屏幕坐标**，无相机偏移） |
  | 5 | `(local-int cc)` | 框表基址 | 9 项 × `[left,right,top,bottom]`（步长 16 B） |
  | 6 / 7 | `(local-int 4)` / `(68)` | 横 / 纵基准平面 | 每项 1 个整数 |
  | 8 | `(local-int 25c)` | `0 / 4 / 9` | 项数 |

- 判据（spec 同节）：`dx = x − bx[i]`、`dy = y − by[i]`，四个闭区间同时成立 ⇒ 命中第 `i` 项；
  零补偿时就是 `dx ∈ [S0,S1]`、`dy ∈ [S2,S3]`。
- 结果去向：`2cc` → `2ce`（**只在 hover 下标变化时**，`:654-660` 的 `ne` + `jcc`）→ 左键释放
  `0x3288` → `0x3E04` → `0x3E40`（`2ce ≤ 9` ⇒ UI 分派 `0x6AF0`）。

### 9 个按钮的几何（框表 + 两个基准平面）

初始化点 = **`label_000004D8`（`0x4D8`）**，每次进 REIGN 都跑一遍（`REIGN.BIN.txt:78-96`）：
框表 `local cc/d0/d4/…/ec`（`:80-88`）、横基准 `local 4`（`:89`）、纵基准 `local 68`（`:90`）、
禁用覆盖 `3321`/`3322`（`:91-96`，把 `e4`/`e8` 的首槽改成 `0x7D0` ⇒ 命中区间空）。

| i | 框槽 | `[left,right,top,bottom]` | 横基准 `bx` | 纵基准 `by` | 屏幕覆盖（闭区间） | 点击去向 |
|---|---|---|---|---|---|---|
| 0 | `cc` | `0,0x8E,0,0x28` | `0x22`=34 | `0xE`=14 | 34..176 × 14..54 | `0x6B28` → `call 0x91BC` |
| 1 | `d0` | `0,0x2D,0,0x1D` | `0xC7`=199 | `0xB`=11 | 199..244 × 11..40 | 位翻转 `9346C` 的 bit(2ce−1) |
| 2 | `d4` | 同上 | `0xF9`=249 | 11 | 249..294 × 11..40 | 同上 |
| 3 | `d8` | 同上 | `0x12B`=299 | 11 | 299..344 × 11..40 | 同上 |
| 4 | `dc` | `0,0x71,0,0x39` | `0x479`=1145 | `0x1E2`=482 | 1145..1258 × 482..539 | `9346B = 2ce−4` |
| 5 | `e0` | `0,0x71,0,0x36` | `0x479`=1145 | `0x234`=564 | 1145..1258 × 564..618 | 同上 |
| 6 | `e4` | `0,0x4F,0,0x3B` | `0x4A6`=**1190** | `0x28B`=**651** | **1190..1269 × 651..710** | `0x6DA8` → `global 0 = 2`（SYSTEM4⇒ALLMAP） |
| **7** | `e8` | `0,0x4F,0,0x3B` | `0x442`=**1090** | `0x28B`=**651** | **1090..1169 × 651..710** | `0x6ED8` → **`0x6F44`：`global 0 = 7`** ⇒ STUDIO ⇒ ALCHEMY |
| 8 | `ec` | `0,0x4F,0,0x3B` | `0x3DE`=990 | `0x28B`=651 | 990..1069 × 651..710 | `0x6FC4` → `call-script 5184`（SELFORT） |

★ 最后三个（6/7/8，`y` 651..710）就是**最下面那排固定 UI**：贴图 `draw-texture` 的 dst 是**立即数**
`(0x49F,0x284)` / `(0x43B,0x284)` / `(0x3D7,0x284)`、尺寸 `0x5D×0x49 = 93×73`（`:2889-2891`），
正好是命中框每边外扩 7 px ⇒ **框表就是按钮几何**。⇒ hittest 与绘制都**不含相机量**（对照：地图格子
才 `+0x424 + (global a2052)` / `+0x9B + (global a2053)`，`:522-525`）。

### `(1125,680)` 命中按钮 7 的算术（按钮 7 = STUDIO）

```
dx = 0x465 − 0x442 = 0x23 = 35 ∈ [0, 0x4F=79]
dy = 0x2A8 − 0x28B = 0x1D = 29 ∈ [0, 0x3B=59]
⇒ i = 7
```

它不在 6 号（`x ≥ 1190`）也不在 8 号（`x ≤ 1069`）。按钮 7 的框是 `e8 = [0,0x4F,0,0x3B]`（宽 79 / 高 59），
⛔ **不是** `cc = [0,0x8E,0,0x28]`（宽 142 / 高 40）—— 那个是 0 号。

### 按钮 7 → ALCHEMY 的逐跳（UI 支路，⚠ 静态）

`i12e`（`0x2488`）⇒ `2cc = 7` ⇒ `0x2520` 的 `jcc` 跳过地图扫描 ⇒ `0x2894` 的 `jcc` 跳过世界光标
⇒ `0x3068` 落地 `2ce = 7` ⇒ 左键释放 `0x3288` → `0x3E04` → `0x3E40`（`2ce ≤ 9`）⇒ `0x6AF0`
⇒ `0x6EA0` `eq 2ce 7` ⇒ **`0x6F44`** `mov (global-int 0) 7` ⇒ 主循环 `2cb == 1` 退出 ⇒
`SYSTEM4` 按 `global 0 == 7` 调 `STUDIO`（ALF `0x5269`）⇒ `STUDIO.BIN.txt:60` `call-script 518F`
⇒ `ALCHEMY.BIN`。

⚠ **地图支路是另一条入口**（点地图上的工房建筑）：`0x3E40` 的 `2ce > 9` 分支 → `0x8B30`
（`:936`）→ `0x4194`（`:945-948`）也写 `global 0 = 7`。两条在 `0x6AF0` / `0x8B30` 分岔，
**只共用点击入口**；⛔ 不要把按钮 7 说成"地图格"。

## 待核

1. **`25c` 在 SAVE17 现场的实值**（`0` / `4` / `9`）：`25c` 决定哪些按钮可命中、底排画不画
   （`REIGN.BIN.txt:1971-1986`：`9346B == 2` ⇒ `0`；`a3141 > 0` 或 `708AD8 == 1` ⇒ `9`；否则 `4`）。
   插件 API 没有 local 读口（只有 global / `scriptPos`）⇒ 只能用"底排是否可见（screenshot）"或
   "点 7 号是否换屏"间接判。要直读需先加 local 读口。
2. **`3321` / `3322` 的语义**：机制已核 = 禁用对应按钮（`e4` / `e8` 首槽 ← `0x7D0`）+ 画覆盖图
   （`9DA8` / `9DA9`，83×63，比命中框每边大 2 px，`:2892-2894`）；`3322` 还额外掐死地图工房支路
   （`0x8B30` 的 `1a75`）。"为什么禁用"（剧情 / 模式）**未取证** —— 进门前先 `global-get 0x3321 / 0x3322`。
3. **按钮 6 / 8 的语义**：6 号写 `global 0 = 2`（后接 ALLMAP）、8 号 `call-script 5184`（SELFORT）；
   两者各自的屏内行为**未读**。`0x6AF0` 的 `2ce == 0` 分支（`0x6B28 call 0x91BC`）同样未读。
4. **`jcc` 是三分支**（★ 读脚本时必须先定死）：`jcc cond A B` = `cond≠0` ⇒ 跳 `A`、`cond==0` ⇒ 跳 `B`、
   任一支是 `-1` ⇒ 不跳（原地落下）。⇒ 视图里绝大多数 `jcc X ffffffff L` 是**"X 为 0 才跳 L"**；
   `jcc X L ffffffff` 才是"X 非 0 才跳 L"。两种写法在同一个操作数位序上只差 `-1` 落在第 2 还是第 3 位。
5. **本文区间全部只有静态证据**：§位置区间（候选表）的 A–C 都还没跑过该节的复现序列 ⇒ 转正前只能是候选。
