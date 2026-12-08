# SETSTAGE.BIN

> 证据标签：**[静]** = 2026-12-06 只读核对 `dist/views/data/SETSTAGE.BIN.txt`（行号 / `label_` 可复现）；
> **[实]** = 2026-12-06 实跑读数（命令见 `## 复现`）；**[待核]** = 没有 run 读数 / 语义未取证。
> 视图数字一律**十六进制**（`32` = `0x32` = 50，`1e` = `0x1e` = 30，`20` = `0x20` = 32）。
> 它清/装的那批表"谁填"在 `STINIT.md`；单位→地图的静态索引在 `../map-units.md`。

## 身份

- 清单：`dist/views/data/SETSTAGE.BIN.txt`（**106 行**；头 `signature = SYS4450`、`local_vars = { 7 1 1 4 1 1 }`，行 1–3）。
  目录里**只有这一份**（没有 `$N$` 变体；同目录的 `$N$SETSTAGEFLAG.BIN.txt` 是**另一份脚本**，不是它的变体）。
- ALF：`0x510A` → **`SETSTAGE.BIN`**（`length = 2004`）
  ```bash
  node -e "import('file:///E:/Projects/amayui-re/packages/age-format/src/alf.mts').then(m=>{const i=m.readAlf('dist/install/SYS4INI.BIN');for(const k of [0x510a,0x522a])console.log('0x'+k.toString(16),i.entries[k]&&i.entries[k].filename,i.entries[k]&&i.entries[k].length)})"
  # 读数（2026-12-06）：0x510a SETSTAGE.BIN 2004 · 0x522a STINIT.BIN 613140
  ```
- `script` 身份名 = 运行期 marker 文件名匹配（`recipe.cpp` 的 `scriptNameMatches`；插件 trigger 侧精确 `==`）。
- **谁调它**（`call-script 510a` 全语料 4 处）：
  | 调用者 | 位置 | 时机 |
  |---|---|---|
  | `FIELD.BIN` | `:302-303`（`call-script 5109` SETFIELD → `call-script 510a`） | 进图 |
  | `ORGANIZE.BIN` | `:750-751` | 编成/出击路径 |
  | `SELSTAGE.BIN` | `:628`（`:627` 先 `B222 = 33BD[37A6]`） | 面板悬停/预览某张图 |
  | `INIT2.BIN` | `:167`（受 `b226` 门） | 进游戏初始化链 |
- **形状（三步 + 收尾）**：① `0x3C..0x58C` 清 2532 个 id → ② `0x58C..0x64C` 循环 `call-script 0x708A56[i]`
  （元素 0 = STINIT `0x522A`）→ ③ `0x64C..0x6B8` 写 `0x510911` → ④ `0x6B8..0x7AC` 条件写 `0x14D71B` 7 个 dword
  → `0x7AC` `exit`（**子帧返回**调用者）。
- ★ 它自己**不写任何地图数据**：只 `fill-zero` + 把 `0x708A56[]` 里的初始化脚本按序跑一遍。
  ⇒ 「每图驻留」表的真值全部来自 `STINIT`（`STINIT.md` 表 C）。

## 位置区间

### 表 A · 脚本内位置

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数（日期 / 证据） |
|---|---|---|---|
| `[0x00003C,0x00058C)` | ① **清空段**（行 6–67）+ 循环变量初始化：5 个单值 `mov`（`0x14D711=0` / `0x14D714=0xC0` / `0x14D715=0xFFFFFF` / `0x14E0F6=0` / `0x14E0F7=0`）+ **46 条** `fill-zero`（其中 11 条长度由前一条 `mul` 算出）⇒ **2532 个不同 id**；块尾 `mov local1 0` @`0x56C` + `jmp 0x5A8` @`0x580` | `node .tmp\stinit-exec\residue.mjs`（`SETSTAGE cleared ids: 2532`）· `rg -n -e '^fill-zero' -e '^mul' dist/views/data/SETSTAGE.BIN.txt` | 2026-12-06 / [静] |
| `[0x00058C,0x00064C)` | ② **`0x708A56[]` 循环**（`label_0000058C` 增量 → `label_000005A8` 测试）：`lt local0 local1 0x20` → `jcc` 出口 `label_0000064C`；**元素非 0 才** `call-script (local-ptr 0)` @`0x634`；零元素跳到 `label_00000640`（继续） | `rg -n -e 708a56 -e 'label_00000(58c|5a8|640|64c)' dist/views/data/SETSTAGE.BIN.txt` | 2026-12-06 / [静] |
| `[0x00064C,0x0006B8)` | ③ **`0x510911` 选择**：`1565C8[b222] != 0` ⇒ `0x28`（@`0x684`）否则 `0x31`（@`0x6A4`） | `rg -n -e 1565c8 -e 510911 dist/views/data/SETSTAGE.BIN.txt`（SETSTAGE 3 行） | 2026-12-06 / [静] |
| `[0x0006B8,0x0007AC)` | ④ 条件写 `0x14D71B..0x14D721` 7 个 dword = `[0 0 0 0 0 1 0]`；门 = `(BA08[b222]==1 \|\| 155DF8[b222]==1) && 14D71A==0` | `rg -n 'copy-local-array' dist/views/data/SETSTAGE.BIN.txt`（行 103） | 2026-12-06 / [静] |
| `0x0007AC` | `exit`（`label_000007AC`，行 105–106）—— 唯一出口，返回 `call-script` 的父帧 | `rg -n '^exit' dist/views/data/SETSTAGE.BIN.txt` | 2026-12-06 / [静]；[实] 子帧返回 = 同一 scriptlet 点**下一次命中**（`../map-units.md` §5.1 的"活口判据"） |

### 表 B · 清空组（`fill-zero` / `mul`；按视图原文，长度都是 hex）

| 组 | 基址与长度 | 合计 |
|---|---|---|
| 单值 | `0x14D711` `0x14D714` `0x14D715` `0x14E0F6` `0x14E0F7`（`mov`） | 5 |
| 头部零碎 | `0x14D71B`×`7` · `0x14D716`×`2` · `0x14D718`×`2` · `0x14D722`×`5` · `0x14D728`×`0x14` | 36 |
| 9 组逐槽表（步长 `0x32`） | `0x14D73C` / `0x14D76E` / `0x14D7A0` / `0x14D7D2` / `0x14D804` / `0x14D836` / `0x14D868` / `0x14D89A` / `0x14D8CC`，各清 `0x32` | 9×`0x32` = 450 |
| G3 大表 | `0x14DB56`×`0xFA` · `0x14D8FE`×`0x15E` · `0x14DA5C`×`0xFA`（`mul 32 5` / `32 7` / `32 5`） | 850 |
| 12 组逐单位槽 | `0x14DC50` / `0x14DC6E` / `0x14DC8C` / `0x14DCAA` / `0x14DCC8` / `0x14DCE6` / `0x14DD04` / `0x14DD22` / `0x14DD40` / `0x14DD5E` / `0x14DD7C` / `0x14DD9A`，各清 `0x1E` | 12×`0x1E` = 360 |
| G5 | `0x14DDB8`×`0x5A` · `0x14DE12`×`0x5A` · `0x14DE6C`×`0xD2`（`mul 1e 3` / `1e 3` / `1e 7`） | 390 |
| G6 | `0x14DF3E`×`0x96`（`mul 1e 5`）· `0x14DFD4`/`0x14DFDE`/`0x14DFE8`/`0x14DFF2` 各 `0xA` · `0x14DFFC`×`0x32` · `0x14E02E`×`0x32` · `0x14E060`/`0x14E06A`/`0x14E074`/`0x14E07E`/`0x14E088` 各 `0xA` · `0x14E092`×`0x32` · `0x14E0C4`×`0x32`（`mul a 5` ×4） | 440 |
| `0x510911` | 每次调用**只走一支**：`0x28` 或 `0x31` | 1 |

- **2532 = 上述 `mov` + `fill-zero` 的**去重并集**（`residue.mjs` 用 Set 口径）。按**写次**相加是 2533，
  差的 1 = `0x510911` 的两支 `mov`（`0x28` / `0x31`）只算一个 id。
- ★ `0x14D73C` 等 9 组的**步长是 `0x32`、清的长度也是 `0x32`**（不是 `0x20`）：视图里的 `32` 是十六进制
  ⇒ 与 `STINIT.md` 表 C 的「`0x32` = 50 个 dword 一组」一致。`0x14DD40..0x14DD5D`（`0x1D` 个槽）在 `0x14DD40`×`0x1E` 里。
- 这些组与 `STINIT` 写的 7 组一一对应（`STINIT.md` 表 C）：`SETSTAGE` 清、`STINIT` 填。

### 表 C · `0x708A56[]`（被循环调起的初始化脚本）

| 元素 | 写者 | 值 | 说明 |
|---|---|---|---|
| `0x708A56`（= 元素 0） | `INIT2.BIN.txt:112` | `0x522A` | **STINIT** —— 唯一在 base 语料里被写的元素 |
| `0x708A57..0x708A5B`（元素 1..5） | `$1$..$5$AUTORUN.BIN.txt:51` | `0x10001A1` / `0x200002E` / `0x30003A2` / `0x40000FC` / `0x5000232` | 加装包各自的 AUTORUN（`$N$` 变体才写） |
| 其余元素 | **无语料写点** | 0（`jcc` 跳过） | 循环上界 `0x20`（`lt … 20`）；元素步长 4 B（由 `0x708A57` 起逐字写 1..5 证实） |

## 输入点

- **无输入**：0 条 `get-input-type` / `read-mouse-pos` / `mouse` / `callback` / `wait` / `sleep`；`jmp` 只有 3 条
  （`:69` / `:83` / `:89`，都是循环与分支）。
- 它唯一的**输入是 global `0x0B222`**：`:86` `1565C8[b222]`、`:95` `BA08[b222]`、`:97` `155DF8[b222]`；
  **不读** `b228` / `b229`。
  ⇒ 调用者必须**先**把 `b222` 置好：`SELSTAGE` 在 `:627` 写、route 在 scriptlet 镜像里写、引擎进图路径由 `FIELD` 的上级写。
- 没有出口参数：全部效果落在 global。

## 输出 / 副作用（+ 安全边界）

- 净效果 = **清 2532 个 stage 表 id + 由 `0x708A56[]`（含 STINIT）重填 + 写 `0x510911` + 条件写 7 个头部值**。
  最终值见 `STINIT.md` 表 C。
- ★ **在 FIELD 内主动调它 = 把当前 stage 的初始化表整体重置到"刚进图"**（清 → 重填）。
  对**已 spawn 的 live 单位**是否重排未取证（`## 待核` 6）。⚠ 与"单独跑 STINIT"不同：它**先清**，
  单位槽 `0x14DD40..0x14DD5D` 因此在清空段里（`STINIT.md` §3 的 s7..s11 残留不会出现）；
  但 `STINIT` 写的 5 个 id **不被它清**（`0x14D710/0x14D712/0x14D713/0x14D71A/0x14D727`，见 `residue.mjs`）。
- ★ `SELSTAGE` 的**悬停**路径（`:627-628`）每换一行就 `B222 = 33BD[37A6]` + `call-script 510A`
  ⇒ 面板里划过 N 行 = 跑 N 次 `SETSTAGE`（含 N 次 STINIT）。这是**已经发生的事实**（[实] hover 0x67 后
  `0x14DCC9=0x7` / `0x14DD41=0x16A` 与块内写点吻合，`.tmp/allmap/verify-ulgar.md` §5），不是建议用法。
- 安全用法：在**没有 FIELD 的屏**（`ALLMAP` / `SELSTAGE` / `TITLE` / `ALCHEMY`）上提交 ——
  这批表在那几屏不被读，下一次进图会再清再装。现成先例 = `scenario-save19-map-unit-query`（ALLMAP 上逐图提交）。

## 复现

口径：win32 / main / `apps/emulator-lift/out/amayui-cli.exe`（2026-12-06）/ headless / `--game-dir links/install` /
私有 appdata（`saves/` 的副本，⛔ 不写原档）。⛔ 不 build、不 commit。

```powershell
# A. 静态：清空集合 vs STINIT 写集（只读；读的是视图文本）
node .tmp\stinit-exec\residue.mjs
# 读数（2026-12-06）：SETSTAGE cleared ids: 2532 / STINIT all write ids: 1002 blocks: 102
#   STINIT writes NOT cleared by SETSTAGE: 5  → 0x14d710 0x14d712 0x14d713 0x14d71a 0x14d727
#   only map2 writes: 45 / only map b writes: 120 / unit slots map2: 10, map b: 6

# B. 实跑：在 ALLMAP 上逐图 set b222 + call-script SETSTAGE（入库 route；构建期镜像）
#    私有 appdata = saves/SAVE19.* 的副本（⛔ 不写 saves/；存档必须落嵌套层）
$dst='.tmp\map-unit\appdata'
$game="$dst\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Path $game -Force | Out-Null
Copy-Item saves\SAVE19.DAT,saves\SAVE19.STH -Destination $game

apps\emulator-lift\out\amayui-cli.exe --game-dir links\install --appdata $dst `
  --present headless --skip-logo --audio off --time-limit 240 `
  --plugin scenario-save19-map-unit-query
# 读数（2026-12-06）：exit 0 / 9.6 s；每张候选一行 `driver: map 0x… visible=… reason=…`；
#   10 张候选、0 条 `gate timeout`；`driver: b222 restored`；日志 `.tmp/map-unit/run-headless.stderr.txt`。
```

- 判"SETSTAGE 真的跑完并返回"的判据（route 的**活口**）：同一 scriptlet 点的**下一次命中** = 子帧已返回；
  且下一拍 `b222` 必须仍等于提交的 map（`SETSTAGE` 只读它）⇒ 不等就 `exit(5)`（`../map-units.md` §5.1）。
- 静态侧辅助：`rg -n -e '^fill-zero' -e '^mul' -e '^mov \(global-int' dist/views/data/SETSTAGE.BIN.txt`（清空清单原文）。

## 待核

1. **`0x708A56[0]` 与 STINIT 的对应**：静态 = 元素 0（`INIT2:112` 写 `0x522A`；loop 首轮 `local1=0`），
   但**没有运行期读数**（没人读回 `0x708A56`）；其余元素除 `$N$AUTORUN` 外**是否有引擎写点**未取证。
2. **`0x510911` 的语义**：`SETSTAGE` 写 `0x28`（`1565C8[b222] != 0`）或 `0x31`（否则）；
   消费者把它当**循环上界**：`FIELD.BIN.txt:798/807/812/816/10897/10927/11209`（`lt … 510911` 配 `0x62156` 表）
   与 `:7548/7552/9875/9879`（`eq 61C73/61C72 510911`）、`ADDEN.BIN.txt:19`。
   **40 / 49 是什么计数未取证**（`0x31`=49 与 `0x32`=50 的张数关系也不明）。
3. **返回后 stage 表的寿命**：`exit` 回父帧后表继续被父帧读；除"下一次 `SETSTAGE`/`STINIT`"外
   **谁在什么时候改这批表**未取证（`b22a` 那类标记只影响 SETFIELD 分支）。
4. **`0x1565C8[b222]` 无写点**（语料里只有 `SETSTAGE:86` 与 `FIELD:352/989` 三处读）⇒ 谁装它（引擎/数据）未取证。
5. **`0x14D71B..0x14D721` 那 7 个 dword 的语义**：第 6 项 `0x14D720` 被 FIELD 当"分档门"读
   （`FIELD.BIN.txt:11760/11791/11796/11802`），其余未取证。
6. **在 FIELD 内主动调 `SETSTAGE` 的后果未测**：清 + 重填会不会让已 spawn 的 live 单位重排 / 掉落表变化。
7. **`SELSTAGE` 悬停反复跑 `SETSTAGE` 的代价**：每次含一次 `STINIT`（102 块里跑 1 块）+ 2532 次清；
   单次耗时 / 是否可观察到卡顿未测。
