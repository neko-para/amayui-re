# saves/ —— 复现用存档（用户 / agent 维护；agent 仅在**显式要求**时动）

## 维护策略（2026-12-08 修订）

- `saves/` 里的存档是**复现素材**，默认由用户维护；**agent 只有在用户显式要求**（例如“把 SAVE22 复制到 `saves/`”“删掉某个存档”）时，才可以新建 / 更新 / 重命名 / 删除。⛔ 没有显式要求时不动这里的任何文件。
- 每次 agent 操作都要能在对话里指回用户的明确要求；操作后按需更新下面的存档表（用途 / 操作序列 / 读数口径）。
- 需要跑存档时，把用到的文件**复制**到本次运行私有的 `--appdata` 的 `Local/Eushully/天結いキャッスルマイスター/SAVE/`，⛔ 不就地写（见下节；复制错一层是本目录最容易踩的坑）。
- 基于存档提出的缺陷必须写清：`SAVE0N.DAT`（哪个文件）/ 哪一屏哪一槽 / 操作序列 / 读数；⛔ 不写“某个存档”。
- **新增 / 替换存档要入库**：`.gitattributes` 已把 `*.DAT` / `*.STH` 配成 LFS ⇒ `git add saves/...` 即可。
  ⛔ 只把存档留在 `.tmp/`（gitignore）等于没加 —— 下一个人只能重新造。

## ★ 用户本人的体验 appdata（固定位置）

用户自己跑游戏时用的 `--appdata` 固定在**仓库根 `.appdata/`**（不是 `.tmp/`）。
其存档目录：

```
<repo>/.appdata/Local/Eushully/天結いキャッスルマイスター/SAVE/
```

找用户提供的体验存档先看这里；⛔ 不要在全盘搜 `SAVE*`。
agent 做复现时仍按上文把需要的存档**复制**到本次私有的 `--appdata`，⛔ 不直接写 `.appdata/`。

## 存档表

| 文件 | 内容 | 备注 |
|--|--|--|
| `SAVE00.DAT` | SN0000 第一幕 | |
| `SAVE01.DAT` | SN0000 最后一幕 | 点击推进可测试大章节转场动画 |
| `SAVE02.DAT` | SC0000 第一幕 | |
| `SAVE03.DAT` | SC0000 中间幕 | 点击推进可测试 matrix 效果和条纹翻转转场效果 |
| `SAVE04.DAT` | SC0000 第一个地图前的对话 | 点击可进入战斗地图（询问是否阅读教程） |
| `SAVE05.DAT` | SC0000 第一个地图中的一个场景 | 点击 740,355 的宝藏会有一串加载逻辑；载入后落 `FIELD.BIN` |
| `SAVE06.DAT` | SC0000 第一个地图中结束时的 ADV | 等加载稳定后点击，重复两次，会回到外部 ADV 界面 |
| `SAVE07.DAT` | SC0000 第二个地图中即将战斗 | 点击右上角的回合结束按钮，敌怪会来触发战斗动画，点击战斗可触发后续 |
| `SAVE08.DAT` | **未登记** | 用途待用户补；agent ⛔ 不猜 |
| `SAVE09.DAT` | **未登记** | 同上 |
| `SAVE10.DAT` | **FIELD**（地图 `0xb`） | 2026-11-25 读数：载入后 `FIELD.BIN` 就绪、21 个 live 槽（路由 `scenario-save10-field` 硬编码 slot 10） |
| `SAVE11.DAT` | **未登记** | 同上 |
| `SAVE12.DAT` | **未登记** | 用途待用户补；agent ⛔ 不猜 |
| `SAVE13.DAT` | **FIELD**（卡片地块特效） | 2026-11-29 用户提供：载入 FIELD 后点**中心左侧一格**的卡片地块会播放特效；预期有音效但当前缺失（待排查） |
| `SAVE14.DAT` | **ADV 三行场景** | 2026-11-29 用户构造：日文本身三行，用于背景顶部 padding / 固定三行高度验证 |
| `SAVE15.DAT` | **ADV 外字（PUA）** | 2026-11-29 用户构造：`show-text 0 "「カミカミ  神だけに？」"`，PUA 应显示为破折号类效果；当前叠层忽略 PUA 导致粘连 |
| `SAVE16.DAT` | **ADV SG0012 连续两条消息** | 2026-11-29 用户构造：`SG0012` 的「グアラクーナ城砦の迷宮…」与「城砦が次のポイント…」之间无 `wait-for-input`、有 `0x71` 清屏；叠层 page 分组把两条并成一组 |
| `SAVE17.DAT` | **REIGN 建筑移动 / 放置** | 2026-11-29 用户提供：载入 REIGN；配置&移動 (1200,600) → 选建筑 (190,320) → 移動 (160,210，**动态菜单项**) → 放置 (240,360)。用于 profile 两处 ~1.5 s 卡顿（`docs/03-emulator/perf-reign-move.md`；驱动 `apps/emulator-lift/tools/reign-move-profile.mjs`） |
| `SAVE20.DAT` | **战斗 / FIELD**（地图 `0x2B` 魔叶的河畔林，已经过 `SELSTAGE`） | 2026-12-07 用户提供：用于验证「魔物の渦 → 可重复刷新单位」；静态预期：左下 p6 → `0xDC` 哈尔皮亚（cap 6）、右上 p4 → `0x154` 木精由伊奇利（cap 3）、右下 p5 → `0x132` 水精ティエネー（cap 8） |
| `SAVE21.DAT` | **FIELD / 战斗（旋涡封锁清理）** | 2026-12-07 用户提供：加载后进 FIELD；hover+click `(740,460)` 封锁中心旋涡（hint「魔物旋涡已封锁」）；镜头切人后 click `(280,680)` 选第 5 人回原位；预期中心旋涡不再显示。用于验证清理后 HUD 消失 |
| `SAVE22.DAT` | **FIELD / 战斗（旋涡到达上限）** | 2026-12-08 用户构造：SAVE20 推进到第 7 回合；点右上角结束回合到第 8 回合，右上旋涡刷新最后一个单位并进入「到达上限」状态。用于验证 cap 文本 / UTF-8 HUD（含 `已达上限`） |
| `SAVE23.DAT` | **FIELD**（地图编号待登记） | 2026-12-08 用户提供（从 `.appdata` 提取入库）：载入后进 `FIELD.BIN`；用户指定在 FIELD 点 `(640,550)` 复现「引入 hud / field-point-visible / vortex-hud 后移动过程的耗时间隔」。内容细节待补 |
| `SAVE99.DAT` | **未登记** | 用途待用户补 |
| `SAVE.DAT` | **脚本键持久化池**（含读档界面的页号） | ★ **不是槽位索引**（里面没有“哪些槽存在”的清单，见 `docs/03-emulator/save-format.md` §角色）；缺它最多让页号回 0。读档界面进屏时 `SAVE.BIN` 用 `load-int (global-int 138e)` 从这里读回页号 |
| `RT.DAT` | 引擎运行期数据 | 语义未取证；复制时原样带上 |

- 每个 `SAVE<NN>.DAT` 都要配一份同名 `.STH`（缩略图）；**成对复制**，⛔ 只拷 `.DAT`。
- 文件大小**不是**判据（同一场景的存档大小会随内容变）；⛔ 不要按大小推“空槽 / 有内容”。
- **缺 `SAVE<NN>.DAT` 现在会在点 LoadData 之前报**：`loadSave` 的 `start` 先查这一槽的文件，
  缺了就 `ctx.finish(5, "load-save: save file missing: … (slot N)")`、一个 click 都不发
  （不再等 30 s 的 `load:sbunki` 门超时）。**存档目录不存在也算缺**（全新 / 空 appdata）；
  只有 stat 报 `escape` / `invalid_path` / `denied` / `io`（无法证明）才跳过并 warn。
  ★ `set:UseAppDataFolder != 1`（存档在安装树）时固定路径必然 `not_found` ⇒ 会 fail：用
  `loadSave(..., { saveDir })` / 配置 `save.saveDir` 指到实际目录，或 `precheck:false` 逃生。
- **插件配置不是存档**：`<--appdata>/plugin-config.json` 在 appdata **根**（与 `Local/` 同级），
  ⛔ 不在 `SAVE/` 下、也不随 `saves/` 入库；`apps/emulator-lift/tools/clean-appdata.sh` 会把它一起删掉。

## `--appdata` 与目录结构（★ 复制错一层 = 读档界面点行没反应）

`--appdata` 指的是 **`%AppData%` 这一层**（不是存档目录本身）。VFS 把 guest 的
`CSIDL_LOCAL_APPDATA` 映射到 `<--appdata>/Local`，引擎再自己拼 `Eushully\<标题>\SAVE`
（`docs/03-emulator/save-format.md` §外部组装）：

```
<--appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/
    SAVE.DAT  RT.DAT  SAVE00.DAT  SAVE00.STH  SAVE01.DAT  SAVE01.STH  …
```

- **推荐**：用 `apps/emulator-lift/tools/clean-appdata.sh <appdata-根>`（bash）一次建好并复制；
  它把 `saves/` 的 `SAVE*.DAT` / `SAVE*.STH` / `SAVE.DAT` / `RT.DAT` 放进上面那个 `SAVE/`，并删掉 `$$AGE.TMP` / `SAVE.BAK`。
- Windows `pwsh` 等价：

  ```powershell
  $root='E:\Projects\amayui-re'; $dst="$root\.tmp\my-run\appdata"
  $game="$dst\Local\Eushully\天結いキャッスルマイスター\SAVE"
  New-Item -ItemType Directory -Path $game -Force | Out-Null
  Copy-Item "$root\saves\SAVE*.DAT","$root\saves\SAVE*.STH","$root\saves\SAVE.DAT","$root\saves\RT.DAT" -Destination $game
  ```

- **反例（2026-11-24/25 实测，代价六次 run）**：把 `SAVE*.DAT` 直接放在 `<--appdata>/` 根目录
  ⇒ 引擎会新建**空的**嵌套 `SAVE/`、读档界面能开能翻页（读不到 `SAVE.DAT` 的持久页号 ⇒ 从默认页 0 开始），
  但**点行不弹“要读取吗？”确认框** ⇒ 插件停在 `load-save: gate timeout (load:sbunki)`（或 `load:save`）。
  ★ 这**不是**点击被吞、也**不是**页基算错；先查这一层目录。
  （同一份 `saves/` 换成上面的嵌套落点后，2026-11-25 的 `slot=10` run 直接到 `FIELD.BIN`；
  headless 与 `--present window` 的读数逐行相同 ⇒ 与 present 模式无关。）

## 槽位 ↔ 页 / 行

- 读档界面每页 **10 行**：`page = floor(slot/10)`、`row = slot % 10`。
  页号是**可读的 guest int global `0x138e`**（0 基，环形 0..89）；页 1 = `010..019`。
- `loadSave` 库允许 **0..899**（90 页 × 10，`save.js` 的 `MAX_SLOT`）；本目录样本只到 `99`，
  ≥100 的 `SAVE%2.2d` 三字形**未取证**（`docs/03-emulator/save-format.md` 的 `<待核>`）⇒ 现阶段只用 0..99。
- 进屏页由 `SAVE.DAT` **持久化**（`SAVE.BIN` 第 11 行 `load-int (global-int 138e)` 读回）
  ⇒ 同一份 `saves/` 在不同 appdata 里可能从不同页开始；插件必须按读到的页号翻页（`loadSave` 已这么做）。
- 行中心的 y（页内）：`{0:91, 1:150, 2:209, 3:269, 4:328, 5:388, 6:447, 7:507, 8:567, 9:626}`，
  x = 300（列表行）。读数与出处：`apps/emulator-lift/scripts/plugins/lib/save.js` 头注释。

## 同步工具（`pnpm tools saves …`）

**方向必须显式给一个**，方向本身就是写意图（没有单独的 `--write`）：

```bash
node tools/saves-sync.mjs --to-appdata --dry-run --verbose   # saves/ → <repo>/.appdata 的 SAVE/
node tools/saves-sync.mjs --to-saves   --dry-run              # .appdata 的 SAVE/ → saves/
```

- `--appdata <dir>`（缺省 `<repo>/.appdata`）指的是 **`%AppData%` 这一层**，**不是** `SAVE/` 本身；
  `--saves <dir>`（缺省 `<repo>/saves`）。每次都会打印**解析后的绝对路径**。
- **白名单一条**（整名、大小写敏感）：`/^(?:SAVE\.DAT|RT\.DAT|SAVE[0-9]{2}\.(?:DAT|STH))$/`
  ⇒ `SAVE980*` 这类三位自动 / 快速档、`SAVE.BAK`、`RT.BAK`、`README.md`、`$$SAVE.DAT`、小写名一律不同步。
  目标侧多出的文件**永不删**（不 prune）：`saves/` 是复现素材，appdata 侧还混着自动档。
- **mtime 守卫**（逐同名文件、容差 2 s）：字节相同 ⇒ 不写、不碰 mtime；源新 > 2 s ⇒ 复制并回写源 mtime；
  `|Δt| ≤ 2 s` 且内容不同 / 源旧 > 2 s ⇒ **跳过 + 警告 + exit 1**，确认后才用 `--force` 覆盖。
  已知退化：clone / LFS 检出会把 mtime 变成检出时刻 ⇒ 那一侧的 mtime 判据**无信息**，先 `--dry-run` 看内容差异。
- **成对**：槽入选 = 源侧有 `SAVE<NN>.DAT`；源缺 `.STH` 默认整槽跳过（`--force` 才只拷 `.DAT`）；
  源只有 `.STH` 没有 `.DAT` ⇒ 永不拷（`--force` 也不）；目标缺 `.STH` 不阻止补齐。
- `--dry-run` **零写入**，决策类退出码与真跑一致 ⇒ 动真实目录前先看它；目标 `SAVE/` 缺失要显式 `--mkdir`。
- `--to-saves` 写的是**工作树**：拷完要**用户显式** `git add saves/…`（工具不会 add、也不会 commit）。
- LFS 指针（未 smudge，内容以 `version https://git-lfs` 开头且很小）⇒ 警告 + exit 1，**不把它当存档拷**。
- 退出码：`0` 全部到位 / 已是同一份；`1` 有跳过或警告；`2` 拒绝开始（用法错 / 层级错 / 目标目录缺 / 在途名 / 游戏在跑且未 `--force`）。

## 怎么查

- 存档二进制结构（头 / 字段 / 与引擎的交互）：`docs/03-emulator/save-format.md`。
- 载入链（点 LoadData / 翻页 / 点行 / 确认框的门与坐标）：`apps/emulator-lift/scripts/plugins/lib/save.js` 头注释。
- 一次可复跑的端到端（headless，`slot=15`，`run=done` 且点名 `FIELD`）：CTest `plugin/load-save-e2e`
  （`apps/emulator-lift/tests/plugin_e2e.cpp` ⑥）。
