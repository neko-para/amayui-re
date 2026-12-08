# 单位 → 出现地图（**静态候选 + 运行期过滤**）

> 日期：2026-12-06 · 工作树 `E:\Projects\amayui-re`（main）· win32
> 落点：生成器 `tools/map-units.mjs` · 生成物 `apps/emulator-lift/scripts/plugins/lib/map-units.generated.ts` ·
> 包装 `apps/emulator-lift/scripts/plugins/lib/map-units.ts` · 守卫 `tools/test/map-units.test.mjs` ·
> 运行期查询 `apps/emulator-lift/scripts/plugins/routes/scenario-save19-map-unit-query.ts` +
> `apps/emulator-lift/scripts/plugins/lib/scriptlet-plans.ts`。
> 用途：给定单位 id（例 `0x14A` 雷精獣ギルラム），先列它在**静态数据**里会出现在哪些地图（候选），
> 再用**当前存档 / 当前安装**的过滤链判「这张图的出現ユニット列表里会不会真的出现它」（可见）。
> 本文只写口径 / 数据源 / 命令 / 读数；数字读数不写成不变量。

---

## 1. 两层口径：**静态候选** ≠ **当前会出现**

### 1.1 第一层：静态候选（构建期，不跑游戏）

`STINIT` 是**按当前地图号执行**的脚本（每个块入口 `eq (local-int 0) (global-int b222) <mapNo>`）——
运行期只能读到**当前这张图**的单位槽；把 `b222` 改成别的图再执行虽然能读到目标图，但会污染当前
stage 表（**逐图驻留表** `14Dxx` / `14DD40..` 是"上一张图的值"）。⇒ 全量清单只能**离线扫视图**。

这一层回答：**"这张图的 STINIT 初始化块会不会把该单位写进单位槽？"** = **候选超集**。

- ⛔ 它**不应用**存档进度 / 发现状态过滤（`13D7` / `14DF3E` 等）。
- ⛔ 不含概率 / 刷新时间 / 条件 / 随机性：那些不在 `STINIT` 的单位槽里。
- ⛔ 六份 `STINIT` 取**并集** ⇒ 是"语料里所有变体合起来"的索引，不是"某一份安装（缺某个加装包）"。
  例如地图 `0x24A` / `0x24B` 只由 `$3$STINIT` 写出（见 §4）。

### 1.2 第二层：运行期过滤（跑游戏，给定存档）

`SELSTAGE` 的 `label_000036D0(slot)`（`dist/views/data/SELSTAGE.BIN.txt:864-1012`）是「出現ユニット」
列表的**逐槽计入门**；它读的都是 `SETSTAGE`（+ 它调起的 `STINIT`）写出的「每图驻留」表。
判据逐条（**视图原文**；run 读数对照见 `.tmp/allmap/verify-ulgar.md` §4，入库口径见
`scripts/SELSTAGE.md` §位置区间）：

| 条 | 判据（`slot` = 单位槽 1..29，`uid = 14DD40[slot]`） | 失败 ⇒ 排除 |
|---|---|---|
| A | `14DD40[slot] > 0` | 空槽 |
| B | `529CCC[uid] != 0` **且** `54524C[uid] == 0` | 任一不满足 |
| C | `(14DCC8[slot] & (1 << A9BB)) == 1` | 该位没置 |
| D | `(14DCE6[slot] & (1 << BA08[map])) == 0` | 该位置了 |
| E | **否决**当 `(14DCE6[slot] & 4) == 4` **且** `DF364[map][slot] > 0` | 两条同时成立 |
| F | `14DE6C[slot][k] > 0`（k=0..6）⇒ `13D7[v-1] == 1` | 任一 `13D7[v-1] != 1` |
| G | `14DF3E[slot][k] > 0`（k=0..4）⇒ `13D7[v-1] != 1` | 任一 `13D7[v-1] == 1` |

⇒ 任一槽全过 ⇒ `406 = 1` ⇒ 该单位进 `local 7A19`（出现在「出現ユニット」列里）= **可见**。
⚠ F 是 `== 1`、G 是 `!= 1`（方向相反）；D 与 E 读**同一张** `14DCE6[slot]`。
⚠ `13D7` 是**按 `id − 1` 索引**的旗数组（`v > 0` 才查；`v == 0` = 该格没有条件）。

**运行期查询的形状**（`routes/scenario-save19-map-unit-query.ts`）：
`SAVE19 → ALLMAP` → 在 ALLMAP 主轮询体尾的 `jmp`（`ALLMAP_SCRIPTLET_JMP_POS`）上，对每张候选图用
**构建期预编译的 scriptlet 字节镜像** `LOAD_STAGE_PLAN` 提交 `mov (global-int b222) <map>` +
`call-script SETSTAGE`（宿主 `tick.scriptletImage`；⛔ 不是运行期 `tick.scriptlet(ops)`）→
**下一次同点命中** = 子 `SETSTAGE` 已返回 → 读上表 → 最后把 `b222` 还原。

★ **另一条路 = 手动交互**（不需要 scriptlet 镜像，但**一次只摆一张图**）：`SAVE19 → ALLMAP` 点世界地图上的
`(885,405)`（场景 `0x23` = ウラガル双山，`b228 = 0x6`）⇒ `SELSTAGE`（右栏 = loc `0x6` 的图）⇒
hover `(1000,340)`（右栏第 3 行 = 嵐燐回廊，`map 0x67`）。hover 那一拍 `label_0000256C` 自己会
`b222 = 33BD[37A6]` + `call-script 0x510A`（`SETSTAGE`）（`SELSTAGE.BIN.txt:624-629`）⇒ 上表就是这张图的，
可直接读。坐标 / 门 / 读数见 `scripts/ALLMAP.md` §输入点 + §相机与点位 与 `scripts/SELSTAGE.md` §位置区间。
⚠ `(885,405)` 是"**当时相机下**的图标位置"（`SAVE19` 进屏相机 `(0,0x5A0)` 时场景 `0x23` 的中心 =
`(0x370,0x186)` = (880,390)，`(885,405)` 在 ±`0x40` 框内），⛔ 不是固定按钮；换存档 / 换相机要按
`ALLMAP.md` §相机与点位 重算。⚠ 场景 `0x1F`（= `(230,535)` 那个）是**另一个**地点（loc `0x50`），与 loc `0x6` 无关。
⚠ 它**不是查询接口**（要真跑、要目标图出现在右栏里、一次一图）⇒ 多图仍走上面那条 scriptlet 路径。

★ 为什么必须"先 SETSTAGE 再判"：`14D7A0` / `14DD40..` / `14DCC8` / `14DCE6` / `14DE6C` / `14DF3E` /
`DF364` 都是 `SETSTAGE` 先 `fill-zero` 再由 `STINIT` 逐图块填的**每图驻留**表；直接读 = 上一张图的残值。

---

## 2. 数据源

### 2.1 地图块 + 单位槽：`dist/views/data/*STINIT.BIN.txt`

六份变体（base + `$1$..$5$`，`$N$` = 加装包）**全部**扫，按**并集**收：

| 读什么 | 视图里的形态 | 怎么解释 |
|---|---|---|
| 地图块入口 | `eq (local-int 0) (global-int b222) <mapNo>` | `<mapNo>` 是**十六进制**（视图的立即数一律按 hex 读） |
| 单位槽 | `mov (global-int 14DD41..14DD5D) <unitId>` | 槽号 = 地址 − `0x14DD40`，**1..29**；`<unitId>` 为 `0` ⇒ 空槽，跳过 |
| 块边界 | 块尾 `jmp` 之后的 `label_…` / `exit` | 见到就清空当前 mapNo，⛔ 不让跨块的行算到上一张图 |

同一张图、同一个单位可能在块里写多次（多个槽）⇒ 按 `mapNo` / `unitId` **去重、排序**。

### 2.2 地图名：`dist/views/data/*STINIT2.BIN.txt`

- `set-string (global-string <raw>) "<name>"`，`raw = 0x121E2 + mapNo`（`mapName` = 池里的**引擎文本**）。
- base + `$1$..$5$` 共用同一池空间（`gamedata-query.md`）；带 `$N$` 的按 **overlay 优先**：
  同 `mapNo` 出现不同名字时取更高 `$N$`，并把冲突打印到 stderr（⛔ 不静默取第一个）。
  当前语料**没有冲突**（`--write` 不打印冲突行）。
- `name` 不是界面字形：字形由宿主主 face 决定，本库**不做字符映射**（与 `lib/gamedata.ts` 同口径）。

### 2.3 生成物（入库件，⛔ 别手改）

`lib/map-units.generated.ts` 只有两张表，**全部十进制**（`lib/*.ts` 出现裸 `0x…` 字面量会被
`tools/test/script-map.test.mjs` 判红；它先剥注释再扫，所以头注释里印池基址是允许的）：

| 导出 | 形状 | 排序 |
|---|---|---|
| `MAP_NAMES` | `{ id, name }[]` | 按 `id` |
| `UNIT_MAPS` | `{ unitId, mapIds }[]` | 按 `unitId`；每个 `mapIds` 升序 |

消费方只走 `lib/map-units.ts` 的三个函数（⛔ 不要在路由 / 场景代码里复制数据）：

```ts
candidateMapsForUnit(unitId): readonly { id: number; name: string }[]   // 静态候选（不应用进度过滤）
unitsForMap(mapId): readonly number[]                                   // 反查
mapName(mapId): string | undefined                                      // 池里的引擎文本
```

---

## 3. 生成 / 校验命令（读数 = 2026-12-06 / win32 / main）

```powershell
cd E:\Projects\amayui-re

node tools/map-units.mjs --write     # 重生成 lib/map-units.generated.ts（唯一写入口）
node tools/map-units.mjs --check     # 生成结果 vs 磁盘逐字比较（不写盘；红 = 忘了 --write）
node tools/map-units.mjs --unit 0x14a
node --test tools/test/map-units.test.mjs
node --test tools/test/script-map.test.mjs
node --test tools/test/scriptlet-plans.test.mjs   # 镜像字节 / u32 小端 / paramOffset
node tools/script-positions.mjs check     # ALLMAP_SCRIPTLET_JMP_POS 的锚 + 生成物
pnpm typecheck
```

读数：

- `--write` ⇒ `MAP_NAMES=145 / UNIT_MAPS=324（860 对）`（六份 `STINIT` 共 655 个地图块 → 145 个不同 mapNo、
  126 个地图有单位槽；名字 145 条）。
- `--check` ⇒ `check 绿：MAP_NAMES=145 / UNIT_MAPS=324（860 对）与磁盘逐字一致`。
- `--unit 0x14a` ⇒ `10 张地图（静态候选；不应用进度过滤）`（表见 §4）。
- `node --test tools/test/map-units.test.mjs` ⇒ **3/3 pass**（文件头 + 0x14A id 集合 + 0x14A 名字）。
- `node --test tools/test/script-map.test.mjs` ⇒ **4/4 pass**（生成物剥注释后无裸 hex）。
- `node --test tools/test/scriptlet-plans.test.mjs` ⇒ **3/3 pass**；把 `22 b2` 改回 `b2 22` ⇒ **2 条红**
  （§5.1 的坑）。
- `node tools/script-positions.mjs check` ⇒ `67 个常量（15 支脚本）… 各命中 1 次`。
- `pnpm typecheck` ⇒ exit 0（生成物 / 包装 / 新 route / `scriptlet-plans.ts` 都在 `plugins/tsconfig.json` 的 include 内）。

依赖前提：`dist/views/data/` 已生成（六份 `*STINIT.BIN.txt` + 六份 `*STINIT2.BIN.txt`）。
目录缺失时 `--write` / `--check` 会**响亮报错**，⛔ 不会生成空表冒充"没有单位"。

---

## 4. 0x14A 静态候选表（旧 toolkit 的 10 张图）

`node tools/map-units.mjs --unit 0x14a` 的输出（单位 id 用池下标式的 1-based id；括号是十进制 mapNo）：

| mapNo | 十进制 | 名字（`0x121E2 + mapNo`） | 来源变体 |
|---|---|---|---|
| `0x67` | 103 | 嵐燐回廊 | base `STINIT` |
| `0x68` | 104 | 遺却の旧鉱山 | base `STINIT` |
| `0xA1` | 161 | 溶け落ちる集落 | base `STINIT` |
| `0xDD` | 221 | グレーベル大堤防 | base `STINIT` |
| `0x119` | 281 | 天土の竜石橋 | base `STINIT` |
| `0x11E` | 286 | 荒んだ北山峡 | base `STINIT` |
| `0x169` | 361 | 凍てつく湖畔 | base `STINIT` |
| `0x24A` | 586 | 荒原を臨む狩場 | `$3$STINIT`（base 无此块） |
| `0x24B` | 587 | 狂飆荒む空洞 | `$3$STINIT`（base 无此块） |
| `0x394` | 916 | 神殿係留地 | base `STINIT` |

合计 **10 张**，与旧 toolkit 的图一致（2 可重复 + 8 固定/出击，分类口径见
`.tmp/map-units/context.md`）。生成物里对应 `{ unitId: 330, mapIds: [103, 104, 161, 221, 281, 286, 361, 586, 587, 916] }`。

> ★ 这张表是本文档的**判据样本**，不是"当前存档状态"；守卫只钉这一组
> （`tools/test/map-units.test.mjs`）。别的单位 / 别的总数会随视图更新变，⛔ 不写进测试。

---

## 5. 0x14A 运行期结果（候选 → 可见）

**候选 = 10 张（§4）；可见 = 9 张**，唯一被过滤的是 **0x24B 狂飆荒む空洞**（原因 = D 条）。

读数（2026-12-06 / win32 / main / `--present headless`）：**exit 0**、9.6 s、无 `gate timeout`；
日志 = `.tmp/map-unit/run-headless.stderr.txt`。交付路径 = **构建期字节镜像**
`tick.scriptletImage(LOAD_STAGE_PLAN, {paramOffset:16, paramValue: mapNo})`：
逐图提交 → **下一次同点命中** = 子 `SETSTAGE` 已返回 → 读表 → A–G。

| mapNo | 名字 | visible | reason | 持有该单位的槽 |
|---|---|---|---|---|
| `0x67` / 103 | 嵐燐回廊 | **true** | all | 2,3,4,5,6 |
| `0x68` / 104 | 遺却の旧鉱山 | **true** | all | 4（该块 `14DD23=0x1` 是 **slot 1** 的 `0x145` 的 spawn 旗，不是 slot 4 的） |
| `0xA1` / 161 | 溶け落ちる集落 | **true** | all | 5,6 |
| `0xDD` / 221 | グレーベル大堤防 | **true** | all | 4,5 |
| `0x119` / 281 | 天土の竜石橋 | **true** | all | 4,5,6 |
| `0x11E` / 286 | 荒んだ北山峡 | **true** | all | 8 |
| `0x169` / 361 | 凍てつく湖畔 | **true** | all | 5,6,7,8 |
| `0x24A` / 586 | 荒原を臨む狩場 | **true** | all | 1,2,3,4,5,6（`14DD23=0x1` 是 slot 1） |
| `0x24B` / 587 | 狂飆荒む空洞 | **false** | **D** | 10 |
| `0x394` / 916 | 神殿係留地 | **true** | all | 26 |

⇒ **静态 10 张 ≠ 当前可见 9 张**：差额 = `0x24B`，被 D 条排除
（`14DCE6[10] = 0x1`、`BA08[587] = 0` ⇒ `(mask & (1 << 0)) == 1` ⇒ 该位置了）。
这正是"静态候选是超集、进度 / 发现过滤在运行期"的那条口径的实例；⛔ 不要把它当成"少扫了一张图"。

**与 `.tmp/allmap/verify-ulgar.md` 的逐值交叉核对（map 0x67，同一存档）**：

| slot | verify-ulgar（hover 读数） | 本查询（先 SETSTAGE 再判） |
|---|---|---|
| 2,3,4 | 表：`0x14A`、**G ✗**（"同一 `0x168B`"；该表没列这三槽的逐值） | `C=0x7&bit1` · `D=0x0&bit1` · `G=[0x168b→1]` ⇒ **fail=G** |
| 5,6 | 表：`0x14A`、**全过** | `F=[0x168b→1]` · `G=[0,0,0,0,0]` ⇒ **pass** |
| 1 | 那是 **`0x16A`（不是 0x14A）** 的槽；`14dd41=0x16A` / `14de73..79` / `14df43..47` 是**它**的读数 | 本查询跳过（`uid != 0x14A`）—— 与静态块 `STINIT.BIN.txt:5813` 一致 |

⇒ "可见 = 任一槽全过"（0x67 的 2/3/4 被 G 排除、5/6 过 ⇒ 整张图可见）—— 与引擎把同 uid 的槽
合并进 `7A19` 的形状一致。⚠ 不要把 verify-ulgar 为 **slot 1（0x16A）** 印的逐值当成 0x14A 的槽值
（slot 1 的逐条判定见 §5.2）。

### 5.1 本轮踩过的坑：镜像 **u32 小端** 写反（已修 + 有守卫）

第一次跑时 10 张图全部 `visible=false reason=not-slotted`：根因是 `LOAD_STAGE_PLAN` 里
`0xB222` 的 u32 小端写成了 `b2 22 00 00`（= **0x22B2**，另一个 global），正确是
**`22 b2 00 00`**（0x0000B222 的**最低有效字节在前**）。⇒ `mov` 写错了目标、`b222` 一直是 0、
`SETSTAGE` 装的是 0 号图，空表被误报成"进度过滤"。

两道守卫（都已实测红/绿）：
- `tools/test/scriptlet-plans.test.mjs`（**pure**，3 条）：8 个 u32 逐值 + 每个 u32 的**字节**小端
  （`bytes[8..12] === [0x22,0xb2,0,0]`）+ `paramOffset=16` 指向 `mov` 的 value 字。把 `22 b2` 改回
  `b2 22` ⇒ **2 条当场红**。
- route 里的**活口判据**：下一拍 `b222` 必须还等于提交的 map（`SETSTAGE` 只读它）⇒ 不等就
  `exit(5)`（`driver: scriptletImage 没有执行`），⛔ 不把"镜像写错"静默降级成 `not-slotted`。

命令（cwd = `apps/emulator-lift`；私有 appdata = `../../.tmp/map-unit/appdata`，从 `saves/SAVE19.*` 复制）：

```powershell
.\out\amayui-cli.exe --game-dir ..\..\links\install --appdata ..\..\.tmp\map-unit\appdata `
  --present headless --skip-logo --audio off --time-limit 240 --plugin scenario-save19-map-unit-query
```

### 5.2 map `0x67` 的 slot 1 = `0x16A`：唯一排除点 = **G**（精确定位）

同一次 hover（`SAVE19 → ALLMAP → (230,535) → (885,405) → hover(1000,340)`）里，`0x16A` 落在 **slot 1**，
逐条读数如下（`ctx.read.global.get("int", id)`）：

| 条 | 量 | 读数 | 依据 |
|---|---|---|---|
| — | 槽 | `14DD41 = 0x16A`（`14DD40[1..0x1D]` 里 `0x16A` 只在这一槽） | `STINIT.BIN.txt:5813` `mov (global-int 14dd41) 16a`；块入口 `:5688` `eq (local-int 0) (global-int b222) 67` ⇒ `0x67` 块（视图数字 = hex） |
| B | `529CCC[0x16A]` / `54524C[0x16A]` | `0x1` / `0x0` | 实测 |
| C | `14DCC9`（slot 1 的 `14DCC8`） | `0x7`（`A9BB = 0x1` ⇒ bit1 置位） | `STINIT.BIN.txt:5812` + 实测 |
| D | `14DCE7`（slot 1 的 `14DCE6`） | `0x0`（`BA08[0x67] = 0x1` ⇒ bit1 = 0） | 实测 |
| F | `14DE6C[1][0..6]` | `0` | 实测 |
| **G** | **`14DF3E[1][0]` = 地址 `0x14DF43`** | **`0x168B`（`> 0`）⇒ 要求 `13D7[0x168B − 1] != 1`；实测 `13D7[0x168A] = 1`** | `STINIT.BIN.txt:5818` `mov (global-int 14df43) 168b` + 实测 |

⇒ `406 = 0` ⇒ `0x16A` **不进** `local 7A19`（「出現ユニット」里看不到它）。A–E 全过，所以**唯一排除点 = G**；
同一条 G（同一个 `0x168B`）也排掉 slot 2/3/4（那三槽装的是 `0x14A`）。

复现：上面那条交互路径 + 读 `14DF43` / `13D7[0x168A]`。⚠ `.tmp/allmap/verify-ulgar.md` 是这组读数的**原始
记录**（`.tmp` 不入库）；数字已抄进本表，判据链原文 = `SELSTAGE.BIN.txt:864-1012`（G 在 `:938-949`）。

---

## 6. 局限 / 待核

1. **`13D7` 的旗语义**（"已取得 / 已达成"？`v` 的 id 空间）未取证：本查询只复刻 `== 1` / `!= 1`
   的比较，不解释"为什么这个旗置了"。
2. **单位槽号有空洞**（例如地图 `2` 的块只写 `s0..s4` + `s7..s11`，实测见 `.tmp/stinit-exec/eval.md` §3.2）⇒
   索引只关心 `unitId`，槽号不进生成物；要槽号得另读视图 / 运行期 global。
3. **跨变体并集**可能包含当前安装未带的加装包地图（见 §1）。按安装过滤不在本工具范围；
   运行期查询会如实报 `reason=not-slotted`（SETSTAGE 没摆这个单位）。
4. **单位名**不在本索引里（只存 id）；运行期名字用 `lib/gamedata.ts` 的 `lookup(ctx, "unit", id)`
   （池 `0x17AB6 + id`）。
5. **`b222` 还原只还原 id**：`SETSTAGE` 对「每图驻留」表的改动**不可完全恢复**（裁决见
   `.tmp/stinit-exec/eval.md` §3 / §5）⇒ 本查询只把 `b222` 写回旧值，不声称 stage 表回到原状；
   跑完以 `ctx.exit(0)` 结束进程。

---

## 7. 实现落点（改哪里）

| 想改什么 | 改哪里 |
|---|---|
| 解析规则 / 输出格式 / 名字冲突策略 | `tools/map-units.mjs`，然后 `--write` + `--check` |
| 数据本身 | **不改生成物**；视图变了就重跑 `--write`（生成物入库，`--check` 会红 = 过期） |
| 查询 API（静态候选） | `apps/emulator-lift/scripts/plugins/lib/map-units.ts`（⛔ 不复制数据） |
| 运行期过滤 / 查询单位 | `apps/emulator-lift/scripts/plugins/routes/scenario-save19-map-unit-query.ts`（改 `UNIT_ID`；scenario 路由硬编码） |
| 预编译 scriptlet 字节 | `apps/emulator-lift/scripts/plugins/lib/scriptlet-plans.ts`（`LOAD_STAGE_PLAN`；改完跑 `node --test tools/test/scriptlet-plans.test.mjs`） |
| 过滤链用到的 global id | `apps/emulator-lift/scripts/plugins/lib/guest-globals.ts`（`SELSTAGE_UNIT_*`） |
| ALLMAP 主轮询体 jmp 锚 | `tools/script-positions.json` → `node tools/script-positions.mjs gen --write` |
| 0x14A 对照表 / 文件头 | `tools/test/map-units.test.mjs` |
| 镜像字节 / u32 小端 / paramOffset | `tools/test/scriptlet-plans.test.mjs` |
| 文档 | 本文件 |
