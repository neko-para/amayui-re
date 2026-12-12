# FIELD.BIN

## 身份

- 清单：`dist/views/data/FIELD.BIN.txt`（**13053 行**；头 `signature = SYS4450`、`local_vars = { 81b6 4 3 13 1 5 }`，行 1–3）。
  该名字在 `dist/views/data/` 里**只有一份**（没有 `$1$` / `$2$` 副本）。
- ALF 条目 **21095**：`arc=0(DATA1.ALF) fileIndex=15 offset=1085133632 length=282940`
  ```bash
  node .tmp/field-skill-hint/alf-scan.mjs links/install/SYS4INI.BIN 'FIELD' --limit 10
  # 读数：idx=21095 FIELD.BIN arc=0(DATA1.ALF) fileIndex=15 offset=1085133632 length=282940
  #       同族另有 SETFIELD.BIN(20745,380 B) · DEBUGFIELD.BIN(21102) · DEBUGFIELD2.BIN(21103)
  ```
- ★ **两份副本不同构，锚必须带副本**：松散件 `links/install/FIELD.BIN`（282940 B，引擎优先读）vs ALF 原件（idx 21095）。
  同一对绘制在松散件是 `instr#10029/#10038`、在 ALF 原件是 `instr#10002/#10011`（差 27 条）。
  本文所有 `instr#` / `0x…` 若未注明 **= 松散件**。
- `script` 身份名怎么来的：运行期 marker 文件名匹配（ASCII 大小写不敏感、两侧剥 `.bin`），判定在
  `apps/emulator-lift/src/runtime/recipe.cpp` 的 `scriptNameMatches`；★ **插件 trigger 侧是精确 `==`**（`trigger_runner.cpp`），
  所以链里必须写 `FIELD.BIN`（带后缀）。
- 进图装载链：**未取证** ⇒ `## 待核` 1（只有 `SETFIELD.BIN`(20745) 这个旁证）。
- 结构锚（本文区间都靠它，地址 = `label_%08x`）：
  - **进图初始化段** `0x000D54..0x001004`：连排 `fill-zero` 清 **50 槽**表（视图里的 `32` = **0x32 = 50**；旧文写 32 是十六进制误读）——
    `fill-zero (global-int 6202a) 32`@`0x000E30` · `fill-zero (global-int 50ff9f) 32`@`0x000FA0` ·
    `fill-zero (global-int 585ff) 32`@`0x000FB4`（完整清单见 `## 地块特效渲染模型` ③）。
  - **格属性表构建** `0x00FCE4`（`instr#2864`，见模型 ②）。
  - **50 槽点位环** `0x011354`（`instr#3074`；1..49 使用，0 号不用）。
  - **格标记绘制** `0x03A6DC`（`instr#9852`）。
  - **主轮询体** `0x579C`（唯一被用过的门，读数与失败面见 `## 位置区间`）。

## 位置区间

读数口径：判据只有 `{script, pos}` 与插件的 `fired/pending/exit`。`pos` 与清单 `label_%08x` 同一坐标系。
执行源 `apps/emulator-lift/out/emulator-lift-aot.exe`（win32，2026-11-25 构建）。
★ `--appdata` **必须让存档落在嵌套层** `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`
（`--appdata` 指 `%AppData%` 根；建法见 `saves/README.md` §`--appdata` 与目录结构）。
把 `SAVE*.DAT` 直接放到 `<appdata>/` 根目录时，引擎会新建**空的**嵌套 `SAVE/`、读档界面能开能翻页，
但**点行不弹确认框** ⇒ `load-save: gate timeout (load:sbunki)` —— 2026-11-24/25 的失败全是这一条，
⛔ 不是“点击被吞”、⛔ 不是“页基算错”、⛔ 也与 `--present headless/window` 无关
（同一嵌套 appdata 下 headless 与 window 的读数逐行相同）。

| 区间 `[lo,hi)` | 是什么 | 复现命令 | 读数日期 |
|---|---|---|---|
| `[0x579C,0x5860)` | **主轮询体**：进图完成、开始等输入。★ 目前唯一被用过的门（`await position FIELD 0x579C 0x5860`） | 见下 ①（开关的常驻读数）/ ②（读档链到 FIELD）/ ③（配方里的同一区间） | **2026-11-25 门 2/2**（headless 与 window 各一次，都命中本区间；★ 当时用的是 `--plugin field-point-visible` 的**自驱读档版本** —— 那条自驱链已删，同一区间现在用 ② 复现）；历史：2026-11-22 配方侧 4/4（出处 `apps/emulator-lift/scripts/recipes/save07-battle.plan` 的 ①–④ 头注释） |

- **`[0x579C,0x5860)` 只证明"到地图就绪"，不证明"点击被消费"**：FIELD 上没做过点击负对照 ⇒ `## 待核` 3。
- ★ **`field-point-visible` 的触发区间不是本表这一条**：它只有**一条** ——
  **点位绘制脚本的入口窗口** `DRAWOBJ.BIN` `[0x003C,0x06BC)`（`DRAWOBJ_ENTRY_*`、`name="fp:draw"`；
  §⑧ 的调用点全表 + 为什么挂这里）。★ **为什么删掉两条 setmap 钩子**（`[0x18280,0x18284)` /
  `[0x35168,0x3517C)`）：它们落在 SETOBJ 之后，但**同一渲染帧**的 `RENDERMAP` 会再跑一次 SETOBJ
  （#2 `fill-zero 50ff9f 32` 后逐槽重算）⇒ 在那里补的位必被抹掉；而 `DRAWOBJ` 入口的窗口就在
  `SETOBJ` 之后、绘制之前（§④ 的顺序铁律）⇒ 一条钩子覆盖全部 4 个调用者。
- 常量位置：`apps/emulator-lift/scripts/plugins/lib/script-positions.js` 的 `FIELD_MAIN_LOOP_LO/HI`
  （仅复现入口用）与 `DRAWOBJ_ENTRY_LO/HI`（开关用）；数值只写这一处。

```bash
cd E:/Projects/amayui-re-dev/apps/emulator-lift
# ① `field-point-visible` = **常驻开关**（用户裁决 2026-11-25：目标 = **无条件显示所有采集/挖掘点**）：
#    ⛔ 不读档 / ⛔ 不点鼠标 / ⛔ 不写盘 / ⛔ 不 finish、⛔ **不轮询**。它常驻 arm **一条**位置触发
#    （`mode: "reenter"`）：
#      `DRAWOBJ.BIN [0x003C,0x06BC)` = **点位绘制脚本的入口窗口**（#0 `detach-texture 3aca 32` → 点位槽循环尾；
#        `fp:draw`，**每次进这个脚本一次**）。★ 为什么必须在这里：`SETOBJ` #2 每渲染帧
#        `fill-zero (global-int 50ff9f) 32` 再逐槽重算，而 4 处 `call-script 5117` 全部从 `DRAWOBJ` 进
#        ⇒ 入口是唯一"一次覆盖所有调用者、且严格晚于 SETOBJ"的位置（§⑧）。
#    每次**外→内** fire 一次；对类型命中（缺省 採集 1f / 発掘 20）的槽把派生渲染位
#    `50ff9f[slot]` **只补 bit0**（`flags | 0x1`：`DRAWOBJ` #7 的 bit0=1 才画；纹理 = `0xFA+类型` =
#    `0x119` MO031B 绿草 / `0x11A` MO032B 岩石）。
#    ★ **⛔ 不写 bit1 / bit2**：它们是引擎每渲染帧按"发现 / 触发状态"重算出来的
#      （bit2 = 静态↔动效的选择位、bit1 = 静态门 `(flags&6)==2` 的一半）⇒ 插件写它们就是替引擎
#      决定"这个点触发过没有"。旧写法 `|=0x5` 正是"没采集过的点也在动"的成因（真机读数见 §⑦）。
#    `fp:draw` 每帧 fire ⇒ ⛔ 不每帧刷日志（首帧 / `matched/patched` 变化一行；逐槽行只为真的改了的槽）。
#    Reenter 的边沿挂在**同一个 trigger 对象**上、跨 arm 保留 ⇒ 不需要 re-arm（`trigger_runner.cpp` 的
#    `exhausted()` 只耗尽 Once / `maxFires>0`）。判据 = **已知脚本位置**，不是时间 ⇒ 没有 poll 这个设置项。
#    ★ **`?` / `!` 不是点位**：它们是 A 链格标记（`SO030.AGF` 槽 `0x49`，按帧内 `65f2` 的每格 dword 画），
#      `on=0` 与 `on=1` 的同一帧上都会出现；本开关不改它们（判据是 B 链精灵）。
#    ★ 开关参数写在 **appdata 根**（与 Local/ 同级；⛔ 不在 SAVE/ 下）：
#      {"version":1,"domains":{"field.point-visible":{"on":1}}}
#      域 key：on（bool/0-1，缺省 0）/ types（hex 串或数组）/ diag（0/1）。
#      ★ 旧配置里的 static / slot / hold / poll 被**无害忽略**（不再读档、不再一次性结束、不再轮询）。
#    ★ 验收 = **玩家自己读档**：--overlay --plugin field-point-visible（`--plugin` 与 --input-plan /
#      --control-root 互斥 ⇒ 没有"输入计划驱动"这条验收）；FIELD 的自动化复现归 ②。
mkdir -p ../../.tmp/field-model/appdata
printf '{"version":1,"domains":{"field.point-visible":{"on":0}}}\n' \
  > ../../.tmp/field-model/appdata/plugin-config.json
./out/emulator-lift-aot.exe \
  --game-dir ../../links/install --appdata ../../.tmp/field-model/appdata \
  --present headless --skip-logo --audio off --time-limit 20 --log-level warn \
  --plugin field-point-visible
# 读数（2026-11-26 / win32 / dev / headless / on=0 基线；★ 没人读档 ⇒ 进程一直停在标题）：
#   [plugin] info: field-points: on=0 types=0x1f,0x20（每次进 DRAWOBJ 显示所有采集/挖掘点）
#                                                          ↑ 只这一行（关着不做事）
#   readout：file=…/field-point-visible.js entry=default render=no callbacks=yes
#            params=- calls=1 run=waiting
#   stop   ：time-limit @ eip=…（正常结局；★ 落点 eip 随墙钟时点变，不是判据）；exit=0
#   ★ calls=1 = 只有 start：`fp:draw` 只在玩家进 FIELD 后每次进 DRAWOBJ 时 fire（没人读档 ⇒ 一次都没 fire）。
#     常驻 → 由 --time-limit 收口，⛔ 不是 finish。
#   ★ on=1 时进 FIELD 的效果面判据在**纯档**：CTest `plugin-runtime` 的 `plugin/field-switch-apply`
#     （假 guest：`0x2→0x3` / `0x6→0x7` 只补 bit0；`0x3`/`0x5`/`0x7` 不写；类型不命中不动；
#     留在窗口内不再 fire / 读到有效"外"再"内" ⇒ 下一帧重新补 / `on=0` 一个 global 都不写）。
#     真机（人读档进 FIELD）的 `field-points: draw matched=… patched=…` 读数见 `## 待核` 8。
#   ★ 常驻/不自驱的守卫：CTest `plugin-field-switch`
#     （静态：代码里没有 input / loadSave / bootToTitle / chains / finish / quit，且**没有** FIELD_MAIN_LOOP /
#      afterDelay / poll；e2e：headless 真子进程无 --input-plan ⇒ 没有 boot:/load: 行、run=waiting、
#      首行 on=0）。

# ② 自动化到 FIELD 的复现（不是本开关）：读档链 + 场景入口 `scenario-save10-field.js`
#    ★ 存档必须落在**嵌套层** `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`
#      （放根目录 ⇒ 读档列表为空、点行不弹确认框 ⇒ `load-save: gate timeout (load:sbunki)`）。
#    ★ 命令形状取自该入口的文件头（域 `scenario.save10-field`，缺省 slot 10 / expect FIELD.BIN）：
#      {"version":1,"domains":{"scenario.save10-field":{"slot":10,"expect":["FIELD.BIN"]}}}
#      ⚠ 本轮**没有复跑**这条（本轮改的是开关，不是复现链）；读数口径见
#      `docs/03-emulator/plugin-runtime.md` §C2c（同一个 lib/save.js 链：page → row → SBUNKI → FIELD.BIN）。
bash tools/clean-appdata.sh ../../.tmp/field-model/appdata
./out/emulator-lift-aot.exe \
  --game-dir ../../links/install --appdata ../../.tmp/field-model/appdata \
  --present headless --skip-logo --audio off --time-limit 90 --log-level info \
  --plugin scenario-save10-field
# 本表那一行 [0x579C,0x5860) 的 2026-11-25 读数（headless / window 各 1 次）当时就是用
# 这条链读档后取到的 —— 与"谁点的鼠标"无关，区间判据只有 {script,pos}。
# ③ 配方里的同一区间（历史读数；⛔ 该 .plan 已于 2026-11-27 退役，下面命令跑不了）
rg -n "await position FIELD" apps/emulator-lift/scripts/recipes/save07-battle.plan
# 读数：51:await position FIELD 0x579C 0x5860 timeout 300000
```

## 输入点

- **未取证**：FIELD 上**没有**做过"哪一段吃 click"的读数（本文不给区间）。
- 已知形态（静态，⛔ 不是语义结论）：
  - 主轮询体 `0x579C` 与 TITLE / GAMESTART / FELLOW 同形（`get-input-type` + `sleep` + `jmp`）——
    在那三份上它有"门命中但点击不生效"的读数，**FIELD 上未做**，⛔ 不要直接搬过来（`## 待核` 3）。
  - 50 槽点位的**选中/命中**走局部表 `71f2`（列）/ `7576`（行）/ `65f2`（格属性），绘制环另见模型 ③；
    命中判定在哪一段**没有定位**（`## 待核` 3）。
- 与"地块特效"的关系：`!` / `?` / 环 / 53×53 都是**每帧按格属性重画**，与点击无关（读 `65f2`，不读输入）。

## 地块特效渲染模型

★ 本节的结论**全部落在脚本指令上**（松散件 `dist/install/FIELD.BIN`、`SETOBJ`/`DRAWOBJ`/`SETMAPTEX` 各一份），
每条都带 `instr# + 0x偏移`；语义没有读数的一律进 `## 待核`。
★ **VM 闭环**：这条链的读/写全在 VM 全局 + 帧内 local 上。引擎侧**没有**任何一处引用这些表或这两个 imgid
（`AGE.EXE` 1,007,104 B 与 `AGERC.DLL` 里按 4 字节小端搜 `14d740/50ffd1/5b7e5/6f158/56d69/4a5f0/eb5c1/513d/513e/20797/20798` ⇒ **0 命中**；
`.data:1014D740` 这类命中是**地址串**，不是常量）⇒ 不要在引擎里找这条链的判据。

### ① 三条**互不相干**的链路（先分清，别再互相推）

| 链路 | 图 | 槽 | 谁画 | 判据 |
|---|---|---|---|---|
| **A 格标记** | `SO030.AGF`（ALF **20786**，2000×2000） | **`0x49`**（`SETMAPTEX` instr#3 `0x000090`） | `FIELD.BIN` `instr#9852..10045`（每帧、每可见格） | 帧内 local 格属性表 `65f2` |
| **B 点位精灵** | `MO031B.AGF`（ALF **20797**，64×82）/ `MO032B.AGF`（ALF **20798**，70×88） | **`0x119` / `0x11A`**（`SETMAPTEX` instr#78 `0x0007DC` / #80 `0x000814`） | `DRAWOBJ.BIN` `instr#58` `0x00066C` | **纹理槽 = `0xFA + 点位类型`**（`instr#44` `0x0004E4`）+ `50ff9f[槽]` 的位 |
| **C 演出定点图标** | `AE202AA/AB`（ALF 11719/11740，32×64） | `0x3`（`SC4700`/`SC4900` 的 `set-texture` 立即数） | `SC4700`/`SC4900` | 剧情 flag（与技能/地块无关；见 `report.md`） |

- **B 的槽号是算出来的，不是常量**：`DRAWOBJ.BIN` `instr#44` `add (local-int 11) fa (local-int 1)`
  ⇒ `0xFA + type`。`type=0x1F`(採集) ⇒ `0x119`；`type=0x20`(発掘) ⇒ `0x11A`。
  ```bash
  node .tmp/field-skill-hint/dis-one.mjs .tmp/field-skill-hint/DRAWOBJ.BIN --all
  # 读数：#44 0x0004e4 `add (local-int 11) fa (local-int 1)` · #58 0x00066c `draw-texture (local-int a) (local-int 11) 0 0 …`
  #       ; fa(hex)=250 ⇒ 250+0x1f=0x119 · 250+0x20=0x11a
  ```
- **B 的两张图是什么（已核，像素级）**：`MO031B` = 一丛**绿草**、`MO032B` = 一块**带叉的岩石**，
  且**底对齐**（下缘贴格）。
  ```bash
  node .tmp/field-skill-hint/so030-png.mjs --idx 20797 --out mo031b-4x.png --scale 4 --bg checker
  node .tmp/field-skill-hint/so030-png.mjs --idx 20798 --out mo032b-4x.png --scale 4 --bg checker
  # 读数：MO031B.AGF 64x82 / MO032B.AGF 70x88 ⇒ 两张 4× PNG（绿草 / 岩石）
  ```
  ⇒ **A 链的 `!`/`?` 与 B 链的草/岩不是同一张图、不是同一套判据**（`report-so030` 把两者混谈过，这里按槽号与绘制点分开）。
- **C 链与地图无关**（`report.md` / `report-2.md` 已核：两个立即数各只有 1 处，且在 `show-text` 之后、由剧情 flag `2f2f` 门控）。

### ② A 链的判据：一张**帧内 local** 格属性表（`65f2`）

- **形状（纠正前几轮的口径）**：`65f2` 是 **local**（帧内）数组，不是 global；**每格 1 个 dword**、**每行 `0x20` 格**：
  ```bash
  node .tmp/field-skill-hint/dis-one.mjs dist/install/FIELD.BIN --all | Select-Object -Skip 2863 -First 8
  # 读数：#2865 0x00fcf8 `mul (local-int 819f) 20 20`（= 0x20*0x20 = 1024 格）
  #       #2866 0x00fd14 `fill-zero (local-int 65f2) (local-int 819f)`（清 1024 个 dword）
  #       #2868 0x00fd44 `fill-zero (local-int 6df2) (local-int 819f)`（第二张同形表：槽号图）
  ```
  ⛔ **不是"每格 0x20 字节"**（`report-so030` 的原话）：`lookup-array-2d` 的语义是
  `base[op3*行宽 + op5]`（`apps/emulator/src/vm/ops.ts` 的 `opLookupArray2d`，EA 锚 `sub_42EFD0`），
  元素步长按目标操作数类型取 4 ⇒ `0x20` 是**行宽（每行 32 格）**，每格 1 个 dword。
  ```bash
  node .tmp/field-skill-hint/mask-hist.mjs      # 读数：`and (local-int) (local-ptr) <mask>` 155 处 / 41 种掩码
  ```
- **位表（谁置哪一位）**：`bit-set` 的第二操作数是**位号（十六进制）**，掩码 = `1 << 位号`；
  极性按 `jcc` 口径读（`jcc` 的 op2 是 `0xffffffff` ⇒ **cond 为 0 才跳**，即"条件成立才执行后面的 `bit-set`"）。
  ```bash
  node .tmp/field-skill-hint/bit-sets.mjs --from 2864 --to 3200
  ```
  | 掩码 | 置位条件（逐条读过 `jcc` 极性） | 置位点 |
  |---|---|---|
  | `0x10000` | `510d73[格上要素] != 0` | #2886 `0x00FF1C` |
  | `0x100` | `25c00[b222*100 + 行]` 的第 `列` 位**置位** | #2891 `0x00FFC0` |
  | `0x200` | 邻格 `510d73 != 0` **且** `25c00` 那位置位 | #2920 `0x0102D4` |
  | `0x400` | `57dff[行][列]` 的第 1 位**置位** | #2927 `0x010398` |
  | `0x200000` | 两支：①`510d73[格] == 3` 且 `25c00` 那一位为 0 且（`6f158[61c72] != 1` 或 `62d72[61c72][0x0B] == 0`）②`510deb[格][0] != 0` | #2940 `0x01051C` / #2945 `0x0105B0`（复位 #2956） |
  | `0x20000` | `(6202a[槽] & 0x40001) != 1` | #2991 `0x010A40` |
  | `0x40000` | `5b7e5` 的第 `6f158[槽]` 位**置位** | #2997 `0x010AF0` |
  | `0x2000000` | `62d72[61c72][0x0C] == 1` 且 `(格 & 0x100) == 0`；另一支同形（`6202a & 4` 那一路） | #3006 `0x010C14` / #3059 `0x0111D0` |
  | `0x20` | 邻格有要素 + `56d7e` 那格非零 + `57dff` 的第 `56d69` 位**置位** | #3051 `0x0110E8` / #3137 `0x011A20` |
  | `0x1000000` | `511468[54524c[61fc6[槽]]] > 0` 且 `62d72[61c72][该 id] == 0` | #3072 `0x011334` / #3185 `0x011F78` |
  | `0x100000` | ★ **每个** `50ff9f[槽] & 2` 的槽（"该槽要参与绘制"） | #3089 `0x0114D8` |
  | `0x10` | **取反**：**不**满足（`50ffd1[槽]` ∈ {2,3,4} 且 `4a5f0[b222][槽] == 56d69`） | #3100 `0x011624` |
  | `0x200000` | `510deb[格][0] != 0`（元素组） | #3154 `0x011BDC` |
  | **`0x400000`** | `50ffd1[槽] == 0x1F`（採集）**或**（`== 0x20`（発掘）**且** `62d72[61c72][0x33] == 1`，`0x33`=51=**発掘**技能） | **#3165 `0x011D28`** |
  | `0x1000000` | 同 #3072 的第二处（另一条类型分支） | #3185 `0x011F78` |

  上面 `#3165` 那一条就是 `?` 的"类型 + 技能"半边（`report-so030` 的 `report` 口径一致：`50ffd1` = 50 槽类型表、
  `62d72[61c72][…]` = 逐地图 × 技能表）。

### ③ A 链的绘制段：`instr#9852..10045`（每帧，按 `78fa` 个可见格循环）

```
9855 0x03A708  循环头  for (2fcf < 78fa)                ; 78fa = 本帧"要画的格数"（由 50 槽点位反推，见 ② 的 0x100000 位）
9858 0x03A75C  格坐标  (71F2[i], 7576[i]) → 屏幕 = 格 * 0x64（100）
9864 0x03A7F4  jcc (global-int b22b) → 0x3A9F8          ; ★ b22b = 0 ⇒ 走"b224 分档"那半（见下）
      0x03A810  格 & 0x80      → 画槽 a5 的 112×64 + 槽 49 的 (0x237,0x459,0x3C,0x30)
      0x03A91C  格 & 0x20000   → 槽 49 的 (0x69C,0x176,0x64,0x19)
9879 0x03A9F8  and (b224) 100 → 五档（0x100/0x200/0x400/0x800/0x1000），每档: 环槽 a2..a5 + 槽 49 标签
9941 0x03B250  ★ 从这一条起**没有 b224 门**，逐位判：
      0x03B27C  格 & 8        → 槽 a4 + 49 的 (0x702,0x15B,0x64,0x19)
      0x03B3C8  格 & 4        → 槽 a3 + 49 的 (0x636,0x140,0x64,0x19)
      0x03B508  格 & 1        → 槽 a5 + 49 的 (0x636,0x176,0x64,0x19)
      0x03B9E0  格 & 0x70102 == 0x70102 → 槽 a3 + 49 的 (0x636,0x191,0x64,0x19)
      0x03BB48  格 & 2        → 槽 a2 + 49 的 (0x636,0x1AC,0x64,0x19)
      0x03BC88  格 & 0x2000000 → 槽 49 源矩形 (0x3E2,0x232,0x35,0x35)      ; ★ 第三块 = (994,562,53,53)
      0x03BD90  格 & 0x300 == 0        → 槽 49 源矩形 (0x4A4,0x643,0x1C,0x37)   ; ★「!」=(1188,1603,28,55)
      0x03BEB4  格 & 0x400100 == 0x400100 → 槽 49 源矩形 (0x4A4,0x67C,0x1C,0x37) ; ★「?」=(1188,1660,28,55)
      0x03BFCC  格 & 0x1000102 == 0x1000102 → 继续后面的块
```
- 复现（源矩形按**数值**扫全语料，各 1 处）：
  ```bash
  node .tmp/field-skill-hint/draw-scan.mjs --src 4a4 643 1c 37 --all
  # 读数：# 扫 492 个脚本 · draw-texture 共 6493 处 ⇒ 命中 1 处
  #       FIELD.BIN instr#10029 0x03be38 slot=49 src=(4a4,643,1c,37)
  node .tmp/field-skill-hint/draw-scan.mjs --src 4a4 67c 1c 37 --all
  # 读数：命中 1 处 FIELD.BIN instr#10038 0x03bf5c slot=49 src=(4a4,67c,1c,37)
  ```
- **`!` 与 `?` 的分工（按掩码，不按剧情）**：
  - `!` = `(格 & 0x300) == 0` ⇒ **这一格既没有 `0x100`（`25c00` 地形位）也没有 `0x200`（邻格链）**。
  - `?` = `(格 & 0x400100) == 0x400100` ⇒ **有"类型+技能"位（`0x400000`）**并且**有 `0x100`**。
  - ⇒ 两者**互斥**（`!` 要求 `0x100` 为 0，`?` 要求它为 1）；`?` 才是挂在"採集/発掘 + 技能"上的那一个。
  - ⛔ 这两块**不是**"采集点 / 发掘点"这一对：它们是 A 链的**格标记**（同一张图集 `SO030.AGF` 的槽 `0x49`），
    判据是帧内 `65f2` 的每格 dword；**采集/发掘点的本体是 B 链精灵**（`MO031B.AGF` / `MO032B.AGF`，
    见 ④）。⇒ `field-point-visible` 改的是 B 链的派生渲染位，`?` / `!` 照旧按格属性出现在 `on=0` 与 `on=1` 的帧上。

### ④ B 链（真正的"点位精灵"）：`DRAWOBJ.BIN` 全文 119 条

> ★ **2026-12-12 订正（SAVE25 p48 实测）**：点位环是 **0x32 = 50 槽（1..49 使用）**，不是 32 槽。
> 视图里的立即数一律是十六进制（`FIELD.md` 的“读数口径”/`field.ts` 头注）：`lt … 32` = 0x32 = 50、
> `fill-zero … 32` = 50 项。旧文按十进制读成“1..31”，HUD 的槽护栏 `1f`（31）因此漏掉 p48；
> 修法见 `HUD.asm.txt` 的 2026-12-12 注释与 `field.ts` 的 `FIELD_OBJECT_SLOT_LAST = 49`。
> 下面每条的 `instr#` 不变，只把“1..31”读成“1..49”。

```bash
node .tmp/field-skill-hint/dis-one.mjs .tmp/field-skill-hint/DRAWOBJ.BIN --all   # 该文件从 ALF idx 20759 取出
```
- 槽循环 `2 = 1..49`（`instr#1/#4`，`lt … 32` = 0x32 = 50）；每槽：
  - `instr#7` `and 50ff9f[槽] 1` → `jcc`（**cond==0 才跳**）⇒ **bit0=1 = 画；bit0=0 才整段跳过**；
  - `instr#9/#11/#14` 取 `类型 = 50ffd1[槽]`、列 `14d73c[槽]`、行 `14d76e[槽]`；
  - `instr#15` `511080[类型] == 1` ⇒ `缩放 = 4a5f0[b222][槽] * 510fb8[类型]`（否则 0）；
  - `instr#23` `add 9 = 0x3A98 + 槽`：**动效句柄**（每槽一个；静态句柄是 `0x3ACA + 槽`，`instr#43`/`#58`）；
  - `instr#25` 先 `call 0x89C` 画**动效**（`510439[类型]`，7 帧），`instr#26` `and 50ff9f[槽] 4` **为 0**
    → `instr#29` `set-draw-color-alpha(0x3A98+槽, 0)` ⇒ **bit2=0 ⇒ 动效全透明**；bit2=1 ⇒ 不动（动效可见）。
    ⛔ bit2 不是"静态的 alpha"：静态走 `0x3ACA+槽`，全脚本从不设它的 alpha（恒不透明）。
  - `instr#30..#39` **静态门 ①**：`511080[类型]==3` **且** `eb5c1[b222*50 + 槽]==1` **且** `(50ff9f&6)==2`
    ⇒ 成立才继续（不成立 ⇒ 跳到循环尾，**不画静态**）。`(…&6)==2` = **bit1=1 且 bit2=0**。
  - `instr#40/#41` **静态门 ②**：`check-bit` 读 `25c00[b222][行]` 的第 `列` 位 → `jcc`
    ⇒ **位=1 ⇒ 画静态（`instr#44..#58` 的 `0xFA+类型` = `MO031B/MO032B`）；位=0 ⇒ 跳过**。
    ★ 2026-11-26 订正：本节早先把这一条读反了（写成"置位⇒跳过"）。`jcc` 极性 = cond==0 才跳、
    `check-bit` = 位值 0/1（`apps/emulator/src/vm/ops.ts` 的两条 handler），`DRAWOBJ.BIN.txt:56-58` 的
    `jcc` 目标是循环尾 ⇒ 位=0 才跳。同一个位在 `DRAWOBJ.BIN.txt:148-156`（动效那段）是
    **位=0 ⇒ alpha 0、位=1 ⇒ alpha `5110e4[类型]`** ⇒ `25c00` 是"这一格有地块要素"的**共同门**
    （`SETLAND.BIN.txt:47-49` 置 / `DELLAND` 清 / 进图由 `510d73` 重建），**不是**静态/动效的选择位。
    ⇒ **清 `25c00` 的位会让静态与动效同时不画（点直接消失）**；两态的选择位是 `50ff9f` 的 bit2。
  - `instr#44` `槽 = 0xFA + 类型`；`instr#47..#57` 目标 = `列*0x64 + 0x32 - w/2` / `行*0x64 + 0x32 - h/2 - 0x14`（**底对齐**；0x64=100、0x32=50、0x14=20）；
  - `instr#58` `draw-texture (0x3ACA+槽) (0xFA+类型) 0 0 w h dstx dsty`。
  - ★ **施加（2026-11-26 实测；2026-12-10 改写法）**：视图里的立即数是**十六进制** ⇒ `eb5c1` 的槽索引 = `b222*50 + 槽`
    （`50` = 0x32；按 32 读/写全是错位，之前"写了静态门也不过"就是这个原因）。
    `ctx.at({ script: "DRAWOBJ.BIN", pos: DRAWOBJ_GATE_WRITE }, …)`（= 门 `eq` 的**下一条** `and`，`0x03BC`；
    `lift_instr_hook` 在指令执行前跑 ⇒ `eq` 已执行完、`and` 还没读 `c`）里 `tick.edit.local.set(12, 1)`
    把 **frame-local 的 `c`** 写成 1 ⇒ 未触发点位画出静态纹理（`0x119`/`0x11A`）、右上照旧动；
    `eb5c1` 一个字节都不写（净变化 0）。⛔ 不能在 `0x03A0`（`eq` 本身）上写 `c`：紧接的 `eq` 会覆盖成
    真实比较结果。API 见 `../plugin-runtime.md` 的 `ctx.at` / `tick.edit`。
- ⇒ **B 的可见性判据 = `50ff9f[槽]` 的 bit0（画）/ bit2（动效 alpha = 两态选择位）+ 静态门 ①/②**；
  `50ff9f` 是 VM 在**每次进图 / 每渲染帧**重建的派生表：
  `FIELD.BIN` #187 `0x000FA0` `fill-zero (global-int 50ff9f) 32` · `SETOBJ.BIN` #2 `0x00005C` 再清一次 ·
  然后 `SETOBJ` #34 `bit-set …0`（= 画）/ #78 / #84 `bit-set …2`（= 动效 alpha 正常）/ #86 `bit-set …1` 逐槽写。
  ★ **2026-11-25 订正**：本节早先把 `jcc` 极性读反了（写成"置位=不画 / 置位=alpha 0"）。以
  `apps/emulator/src/vm/ops.ts` 的 `jcc`（cond 为 0 才跳）+ 这两支的极性为准：**bit0=1 画、bit2=1 动效可见**。
  **bit1 不清**：A 链格表（`0x100000` 位）与 `FIELD` `label_00030E54` 的按 `flags & 2` 抽取战利品都消费它。
  ★★ **渲染帧内的顺序（2026-11-26 第二次订正）**：`RENDERMAP.BIN` 那一趟 =
  `RENDERMAP.BIN` #117 `call-script 511a`(**SETOBJ**) @`0x0AF8` → #118 `call-script 5117`(**DRAWOBJ**)
  @`0x0B04` → #119 `i20c` @`0x0B10` → #120 `mov (global-int 56940) 0` @`0x0B14` → #121 `i1f5` → #122 `exit`。
  而 `SETOBJ` 的 #2 是 `fill-zero (global-int 50ff9f) 32` @`0x00005C`，随后逐槽重算
  ⇒ **插件写进 `50ff9f` 的值，在同一次渲染的 SETOBJ 里必被抹掉**。
  ★ 但 **`RENDERMAP` 不是唯一（也不是逐帧）那条 DRAWOBJ**：逐帧的绘制批是 `FIELD` #837-#839
  （`0x04EB8`/`0x04EC4`/`0x04ED0` → 叶 `label_0003928c` / `label_000392b0` / `label_000392d8`），
  其中 `label_000392b0` = `DRAWMAP(0x510F) → DRAWOBJ(0x5117) → DRAWMINIMAP(0x510C) → ret`，
  **不跑 SETOBJ**。⇒ 施加点只能选**`DRAWOBJ` 自己的入口**（§⑧ 的全表 + 为什么）。
  ★★ **这一节就是最终模型的机制面**（2026-11-26）：bit1 / bit2 **由引擎每渲染帧重算** ⇒
  已触发 = 动效、未采集 = 静态；插件只在入口补 **bit0**（§⑦）。
  ```bash
  node .tmp/field-skill-hint/dis-one.mjs .tmp/field-skill-hint/SETOBJ.BIN --all | Select-Object -First 8
  # 读数：#1 memcpy (50ff9f)… · #2 fill-zero (50ff9f) 32 · #3 memcpy (14d7a0) (50ffd1) 32
  ```
- `SETOBJ` 的输入（**这些才是"该不该显示"的上游**）：`14d8cc[槽]` 的第 `a9bb` 位（`a9bb` 取值 0/1/2：
  `GAMESTART`/`$1$SC1820`/`DEBUG*` 写）、`14d8fe[槽][0..6]` / `14da5c[槽][0..4]` 两组 id × `13d7[id-1] == 1`、
  `3e2a0[b222][槽]` 与 `5111ac[类型]` 的大小、`511080[类型]`。
  ⛔ 它们的**语义**（尤其 `13d7` 那 10000 项是什么）没有读数 ⇒ `## 待核` 5；本节只说"B 的可见性最终由这些算出来"。

### ⑤ 纹理绑定（`SETMAPTEX.BIN`，ALF 20776，115 条）与本模型相关的四个槽

```bash
node .tmp/field-skill-hint/dis-one.mjs .tmp/field-skill-hint/SETMAPTEX.BIN --all
```
| instr# | 偏移 | 指令 | 含义 |
|---|---|---|---|
| 3 | `0x000090` | `set-texture 5132 49 (local-int 7)` | `SO030.AGF`（ALF 20786）→ 槽 **`0x49`**（A 链的图集） |
| 29..43 | — | 循环：`14d728[i]` / `510edb[i]` → 槽 `0x52+i`（i<20） | 逐槽绑定 |
| 46 | `0x0004F4` | `fill-zero (global-int 510439) 64` | 类型→槽 登记表清零 |
| 52..63 | — | 循环 50 槽：`14d7a0[i]` 当类型 → `call 0x9EC` | 类型→图（`510ef0` / `54524c`）绑定到 `0x66+` |
| **78** | **`0x0007DC`** | `set-texture 513D 119 (local-int 7)` | `MO031B.AGF`（ALF 20797）→ 槽 **`0x119`** = `0xFA+0x1F` |
| **80** | **`0x000814`** | `set-texture 513E 11A (local-int 7)` | `MO032B.AGF`（ALF 20798）→ 槽 **`0x11A`** = `0xFA+0x20` |
- 复现读数：`node .tmp/field-skill-hint/img-usage.mjs --prefix MO031` ⇒ 全语料 **1 个 `set-texture` 站点**、**0 个 draw 站点**。
  ⇒ 这两个槽**不是**任何脚本用立即数 draw 的（`rg "draw-texture .* (119|11a) "` 在 492 份清单里 0 命中）；
  **唯一消费者是 `DRAWOBJ` 的"槽 = `0xFA+类型`"**（④）——那条指令的槽操作数是变量，所以按立即数扫不到。

### ⑥ 否定（这几条能省掉重复取证）

1. **"第三个 `32×64` 特效"不存在**：全 AGF 目录里 `32×64` 只有 `AE202AA`/`AE202AB` 两条（`small-agf.mjs --wh 32x64`）。
2. **`SO030` 的两块不是 `25×50`**：引擎用的源矩形是 **`(1188,1603,28,55)`** 与 **`(1188,1660,28,55)`**（宽高 `0x1C=28` / `0x37=55`）；
   紧 bbox 分别 `26×53` / `28×55`（`report-so030` 的像素统计）。
3. **`MO031B/32B` 不在 `SO030` 里**：它们是各自独立的 AGF（`64×82` / `70×88`），`SO030` 是 2000×2000 的图集。
4. **引擎里没有这条链**（见本节开头那 11 个常量的 0 命中）。
5. **`AE202A*` 与地块无关**（C 链）。

### ⑦ 两态（静态 / 动效）由**引擎**决定；`field-point-visible` 只补 bit0（2026-11-26 最终模型）

| | 静态（无工具图标） | 动效（锄头 / 镐 + 7 帧） |
|---|---|---|
| 採集 `0x1F` | **`MO031B`** ALF 20797，槽 `0x119` | **`MO031A`** ALF 19848，运行期槽 `510439[0x1F]` |
| 発掘 `0x20` | **`MO032B`** ALF 20798，槽 `0x11A` | **`MO032A`** ALF 19850，运行期槽 `510439[0x20]` |

- **选择位 = `50ff9f[槽]` 的 bit2**（④ 的 `instr#26`）：bit2=1 ⇒ 动效可见、静态门 ① 的 `(flags&6)==2` 不成立
  ⇒ 静态**不画**；bit2=0 ⇒ 动效 `alpha=0` ⇒ 静态门 ① 成立时画静态。两者互斥。
- **静态还要求**（缺一不画）：`511080[类型]==3`（`OBINIT` 把 31/32 写成 3）· `eb5c1[b222*50 + 槽]==1`
  （**这个点位触发过**：`FIELD` instr#6242-6245 在"打开交互菜单"那一拍写 `bit-set 50ff9f[槽] 2` + `eb5c1=1`）·
  `50ff9f` bit1=1（还没用完，`SETOBJ` 只在未耗尽支置它）· `25c00[b222][行]` 的第 `列` 位 = 1（该格有地块要素）。
- **进图默认态 = 静态**（`SETOBJ` 对 `511080==3` 从不置 bit2）：`SETOBJ.BIN.txt:111-130`。
  触发点位 ⇒ 动效（`FIELD` #6242-6245）；交互结束 / 取消 ⇒ `bit-reset 50ff9f[槽] 2`（`FIELD` #6237 / #6383）
  ⇒ 回到静态。**刷新过的点**（`3e2a0[b222][槽] >= 5111ac[类型]`，採集/発掘 = 1）⇒ bit1=0 ⇒ 两态都不画（点消失）。

**★ 最终模型（三条，按这个顺序读）：**

1. **引擎每渲染帧自己重算**：`SETOBJ` #2 `fill-zero (global-int 50ff9f) 32` @`0x00005C` 之后逐槽重算
   （#34 bit0 = 画 · #84 bit2 = 动效 alpha 正常 · #86 bit1 = 还没用完）⇒
   **bit1（静态门的一半）/ bit2（静态↔动效的选择位）由引擎按"发现 / 触发状态"决定**。
2. **插件只在 `DRAWOBJ.BIN` 入口补 bit0**（`flags | 0x1`）：那是"画不画"的总闸（`DRAWOBJ` #7），
   补它才能让"未发现但本应存在"的点也画出来。**⛔ 不写 bit1 / bit2** —— 写了就是替引擎决定
   "这个点位触发过没有"，而那是持久输入（`eb5c1` / `13d7` / `3e2a0`）的事。
3. **真机探针读数（2026-11-26 / win32 / 存档 012 / FIELD 就绪、没有 field 插件参与 / 逐槽
   `node tools/emu-ctl.mjs global-get --kind int --index 0x50ff9f+slot`）**：

   | 槽 | `type`（`50ffd1+槽`） | `flags`（`50ff9f+槽`） | 读法 |
   |---|---|---|---|
   | slot3 | `0x1f`（採集） | **`0x5`** | 已触发 / 已采集 ⇒ bit2=1 ⇒ **动效**（用户说的"右上角唯一在动"） |
   | slot4 | `0x1f` | **`0x3`** | 未采集 ⇒ bit1=1 / bit2=0 ⇒ **静态** |
   | slot5 | `0x20`（発掘） | **`0x3`** | 同上 |
   | slot6 | `0x20` | **`0x3`** | 同上 |

   ⇒ **引擎自己就是对的**：已触发 = 动效、未采集 = 静态。用户早先看到的"没采集过也在动"是**旧插件的错**：
   它 `flags |= 0x5`，把 bit2 强加上去（于是每个命中的槽都变成动效）。本修就是**只补 bit0**。
- **为什么每渲染帧都要补**：`SETOBJ` #2 的 `fill-zero` 在同一次渲染里必把上一次补的位抹掉（④ 的顺序铁律）；
  而 `DRAWOBJ` 入口的窗口 `[0x003C,0x06BC)` 严格晚于 `SETOBJ`、早于第一条 `draw-texture`（#58 @`0x66C`）
  ⇒ 每次进 `DRAWOBJ` 补一次（4 处 `call-script 5117` 全覆盖，§⑧）。
- **代价**：每次 49 次类型读 + 命中槽的 flags 读；写只在 `flags` 缺 bit0 时发生（`after === before` 连写回执都不发）。
  `on=0` ⇒ 0 读 / 0 写。
- ★ **日志不刷屏**：`fp:draw` 每进一次 `DRAWOBJ` 就 fire，但只在**首帧**或 `matched/patched` 变化时打一行
  `field-points: draw frame=… matched=… patched=… map=…`（首帧另带逐槽
  `slot=… type=… flags before→after`，只为真的改了的槽打）；`diag=1` 时每 60 次一行。
- **复跑（窗口，人读档）**：
  ```bash
  cd apps/emulator-lift
  printf '{"version":1,"domains":{"field.point-visible":{"on":1,"diag":1}}}\n' > ../../.tmp/field-idle/appdata/plugin-config.json
  ./out/emulator-lift-aot.exe --game-dir ../../links/install --appdata ../../.tmp/field-idle/appdata \
    --present window --overlay --skip-logo --audio off --time-limit 300 --log-level info --plugin field-point-visible
  ```
  期望（**存档 012**，进图静置）：**右侧 / 右上那个点位放动效、左侧三个是静态植株 / 岩石**
  （`MO031B/MO032B`，无工具图标）；走到左侧点位触发后，那个也从静态变成动效。
  日志首帧一行 `field-points: draw matched=N patched=M map=0x…`；稳态 0 行/帧。
- ⚠ **唯一硬前提**：若 IDLE 期间**一次 `DRAWOBJ` 都不跑**，`fp:draw` 不会 fire ⇒ 那一屏保留上一次绘制的
  flag 状态（见 `## 待核` 12）。

### ⑧ 施加点：`DRAWOBJ` 的**全部**调用点 + 为什么选入口（2026-11-26）

**穷举口径**：`call-script`（opcode `0x03`）是进入脚本的**唯一**方式（`instruction-set.json:4`；
`0x02 exit-script` 是出口）。扫全部 941 份清单（`dist/views/data/*.BIN.txt`）里字面量 `call-script 5117`：

```bash
rg -n 'call-script 5117' E:/Projects/amayui-re/dist/views/data   # 4 处（见下表）
rg -n 'call-script \((global-int|local-ptr)' E:/Projects/amayui-re/dist/views/data | wc -l   # 44 处动态目标
node tools/disasm.mjs --search --match "5117h" --limit 20        # 引擎侧 0 命中（AGE.EXE 里没有 0x5117 立即数）
```

| # | 脚本 · instr# · `pos` | 前面有没有 `call-script 511a`(SETOBJ) | 谁走到它 | 旧钩子（RENDERMAP 调用点，已删） | 现钩子（`DRAWOBJ` 入口） |
|---|---|---|---|---|---|
| ① | `RENDERMAP.BIN` #118 `0x000B04` | **有**：#117 `0x000AF8`（同一段） | `FIELD` #881 `0x005288`（`56940 != 0`）/ #8223 `0x0303B0`（无条件） | ✅ 只有这条被施加 | ✅ |
| ② | `FIELD.BIN` #2722 `0x00F034` | **没有**（#2721 是 `call-script 50F2`=DRAWCH） | `label_0000F028`（`0x0F028` 那块：画一帧 → 音效/淡出/`wait`/`poll-input`；旧文档叫"退图 / STAGE COMPLETE"） | ❌ | ✅ |
| ③ | `FIELD.BIN` #9688 `0x0392BC` | **没有**（叶 `label_000392B0` = `DRAWMAP(0x510F) → DRAWOBJ → DRAWMINIMAP(0x510C)`） | **逐帧**：`FIELD` #838 `0x004EC4` `call label_000392B0`；另有 #2386/#2416/#4264/#4591/#4889/#5688 与 #9037（setmap B 那条，前面 #9034 是 SETOBJ） | ❌ | ✅ |
| ④ | `RESETMAPAN.BIN` #1 `0x000050` | **没有**（#0 `0x00003C` 是 `detach-texture 3a98 32`） | `CONFIG.BIN` / `INIT2.BIN`（进游戏 / 配置那一段的一次性绘制） | ❌ | ✅ |

**动态目标里没有 `5117`**：44 处 `call-script (global-int …)` / `(local-ptr …)` 的脚本号来自数据表
（`INIT2` #106/#110/#120 把 `708996`/`708a16`/`7088b6` 写成 `0x5224..`；`$N$AUTORUN` 写 `0x100019B` 一类；
`NOVEL`/`SYSTEM4` 的 `global-int 1394` 只有 `0x74`/`0x73`/`0x4F97`/`0x4F98` 这些值），**没有一处写 `0x5117`**
（全语料字面量 `5117` 只出现在上表 4 行）⇒ 4 处就是全集。

**策略 = A（在 `DRAWOBJ.BIN` 入口补 `50ff9f` 的 bit0 / `[0x003C,0x06BC)`）**。判据：

1. **覆盖**：4 处调用点、8+ 个调用者全部经过 `DRAWOBJ` ⇒ 一条钩子，B 方案要挂 4 条且"漏一条就静默失效"。
2. **时序**：`DRAWOBJ` 第一条指令是 `detach-texture 3aca 32`（`#0 @0x3C`）；**第一条读 `50ff9f` 的是 #6/#7
   `@0x00C4/0x00E0`**，第一条 `draw-texture` 是 #58 `@0x066C`。窗口上界 `0x06BC` = 点位槽循环尾
   （#60 `mov (local-int 3) 1` 起是 `6202a` 元素对象那条循环，与点位精灵无关）。⇒ 补位大大早于绘制。
3. **读点**：`TriggerRunner` 只在 guest 读点 poll（`docs/03-emulator/plugin-runtime.md` §4.2）。
   实测 `DRAWOBJ` 体内有 `peekMsg` 读点，`pos = 0x64`（`#2`）/ `0x2C4`（`#26`），都在上面那条
   `draw-texture` 之前 ⇒ 窗口会 fire（probe 读数：`probe: drawobj-pos #1 script=DRAWOBJ.BIN pos=100 point=peekMsg`）。
4. **旧窗口为什么"漏"**：`RENDERMAP [0x0B04,0x0B10)` 那 12 字节里**没有任何会调 Win32 输入 API 的指令**
   ⇒ 三次真机跑（probe3/probe4/fpv）**一次都没 fire**；而同一帧里 ③（逐帧那条）本来就会画一次，
   flag 状态与 ① 不同 ⇒ **同一格先画动效、再画静态**（或反之）⇒ 用户看到的"纹理交替出现 / 消失"。
5. **不选 B 的理由**：B = 在 4 条 `call-script 5117` 指令上各挂一条。它们的 pc 只在这一条指令上停一瞬，
   同样没有输入调用；而且"以后新增一处调用点就静默失效"（`DRAWOBJ` 是共享叶，调用者已经 8+ 个）。
6. **不选 C（挂 SETOBJ 每个调用点之后）**：`SETOBJ` 只有 2 个调用点（`FIELD` #4168 / #9034），
   而 ②③④ 三条 `call-script 5117` 前面**没有** SETOBJ ⇒ 挂在 SETOBJ 上覆盖不到它们，正是旧钩子的病。

## 待核

1. **进图装载链**：`FIELD.BIN`(21095) 由谁 `call-script` / 由 `SETFIELD.BIN`(20745) 还是引擎的换图路径拉起来 —— 没有读数。
2. **`!`（`0x300 == 0` 那支）到底是什么**：它的两个位都来自 `25c00[b222]` 那张**每图一块 32×32 的格位图**
   （`25c00[b222*100 + 行]` 的第 `列` 位；**注意视图里的行宽字面量是十六进制**：`64` = 0x64 = 100 dword；格网几何未定）；
   那一格位的语义没有定位（脚本侧 `--write` 只有 7 处写 `25c00`，都不是"点位发现"）。
3. **FIELD 的点击窗口**：没有任何读数（`## 输入点`）。要取证须按 `FELLOW.md` / `SAVE.md` 的形状做“门 + 门后 click”的 A/B。
   ⚠ 2026-11-24 记的“六次都停在选行后的确认框”**已归因，不是 FIELD 的门**：那几次把 `SAVE*.DAT`
   复制到了 `<--appdata>` **根目录**（引擎实际读 `<--appdata>/Local/Eushully/<标题>/SAVE/`）⇒ 读档列表为空
   ⇒ 点行不弹确认框（`load-save: gate timeout (load:sbunki)`）。2026-11-25 换成嵌套落点后，
   同一份存档（当时是 `SAVE10`）的 headless 与 window 各一次都走完 `page 1 → row → SBUNKI → FIELD.BIN`
   （用 ② 的读档链；★ 那条链当时被 `field-point-visible` 自己带着，现在只归 `scenario-save10-field`）。
   ⇒ 剩下的未知仍只是“FIELD 上哪一段吃 click”，与读档链无关。
4. **`bit 0x800` / `0x20000` / `0x1000000` / `0x40000`（`5b7e5`）/ `0x10`（`4a5f0` vs `56d69`）的语义**：
   置位条件已核（②表），**含义**没定位。`5b7e5` 只有 5 位（`FIELD.BIN` #2842 处 `lt … 5` 的循环 + #2827 清）⇒
   更像"当前这一组 5 个候选中同一 `14d722` 值的掩码"，不是点位状态。
5. **B 链上游的语义**：`13d7`（10000 项，`FIELD.BIN` #9129/#9304 用 `memcpy` 与 `a8b89` 互拷）、
   `14d8cc` 的第 `a9bb` 位、`3e2a0[b222][槽]`、`14d8fe`/`14da5c` 两组 id —— 谁写、写什么、是否落存档，全部未取证。
6. **`i086 5119`**（`FIELD.BIN` 清单行 3770）：**已归因（2026-11-26，见 `.tmp/field-idle/design.md` §0）** ——
   `opcode 0x86` = **按 ALF 条目号换鼠标光标**（派发项 `.lst:34192` `sub_41FA20` → `sub_4559C0`（ALF 取条目）→
   `sub_455560` → `sub_4B8C70` = `SetCursor` 包装，失败串 `aSetcursor`），而 `0x5119` = `CURSOR09.CUR`
   （ALF idx **20761**）⇒ 与绘制无关。★ 早先写的 "`20761` = `DRAWOBJ.BIN` / 像登记绘制脚本" **是错的**：
   `DRAWOBJ.BIN` = ALF idx **20759**（`0x5117`），`SETOBJ.BIN` = 20762（`0x511A`）。
7. **`MO031A`/`MO032A`**（ALF 19848/19850）与 B 用到的 `B` 版是什么关系（分辨率档？）——未取证。
8. **`field-point-visible` 在真机（人读档进 FIELD）上的 `on=1` 施加读数**：目前只有
   ①（`on=0` 常驻基线）与**纯档** `plugin-runtime` 的 `plugin/field-switch-apply`（假 guest 上
   `DRAWOBJ` 入口：`0x2→0x3` / `0x6→0x7` 补 bit0、`0x3`/`0x5`/`0x7` 不写、同窗口不重复 fire、
   下一帧重新补、同状态不刷日志、`on=0` ⇒ 不写）。
   ★ **引擎侧的读数已经有了**（§⑦ 的探针表：存档 012 的 slot3 `0x5` / slot4-6 `0x3`）；**缺的是插件在场时**
   首帧 `field-points: draw matched=N patched=M` 与逐槽 `draw slot= … flags …→…` 的读数。
   注意：**存档 012 的 4 个点位槽 bit0 本来就都是 1** ⇒ 插件在这份存档上 `patched=0`（它是 no-op）；
   要看 `patched>0` 得找一个"类型命中但 bit0=0"的点位（引擎未发现时不置 bit0）。
   要取证须**人**（或带窗 + 手点）读一次档 —— ⛔ 不要为了这条把 `--input-plan` / 控制层塞进 `--plugin`
   （三者互斥）。复跑命令与期望见 ⑦。
9. **钩子区间的 run 读数**：两条 `FIELD.BIN` setmap 钩子（`[0x18280,0x18284)` / `[0x35168,0x3517C)`）
   **已删**（写在 SETOBJ 之后、但同帧 `RENDERMAP` 的 SETOBJ 会重算 ⇒ 那一写必被抹掉；见 §⑦）。
   现在只剩 `DRAWOBJ [0x003C,0x06BC)`（`fp:draw`）**仍缺一次 `field-points: draw …` 的真 run 读数**
   （见 12）；要进 `## 位置区间` 表须补一条 run 读数（判据只有 `{script,pos}`）。
10. **触发后 `50ff9f` bit2 的写点（引擎侧，插件不写）**：静态证据 = `FIELD` instr#6242-6245 在打开
    交互菜单那一拍 `bit-set … 2` + `eb5c1=1`；#6237/#6383 清。★ **§⑦ 的探针读数给了旁证**：存档 012 里
    "已触发 / 已采集"的 slot3 正是 `0x5`（bit2=1）、其余三个是 `0x3`（bit2=0）⇒ 引擎在进图时按
    `eb5c1` 重算 bit2。仍缺一条**时间序列**读数：走到点位、触发、再走开之后 `50ff9f+槽` 是否 0→1→0、
    `eb5c1[b222][槽]` 是否 0→1。取证形状（窗口 + 人）：
    `emu-ctl global-get --kind int --index <0x50ff9f+槽>` / `--index <0xeb5c1 + b222*32 + 槽>`
    在"进图 / 站到点上 / 交互完 / 走开"四个时刻各读一次。
11. **`25c00` 的触发路径**：`SETLAND`（`0x2FD8`）/ `DELLAND` 是仅有的两个运行期写点，调用者是
    `STAGEREADY` / `STAGEROUND` / 剧情（`rg "call-script 2fd8|2fac"` 30+ 处）—— 没有一条是"走到采集点"。
    待核 = 采集点所在格的 `25c00` 位是否在任何触发路径上变化（若变，静态门 ② 会跟着变）。
12. **IDLE（静置）期间到底跑不跑 `DRAWOBJ`**（H2，**唯一硬前提**，2026-11-26 第二轮）：静态链证明
    `FIELD` 的渲染请求位 `56940==0` 时主轮询体**不**调 `RENDERMAP`（`FIELD` #880 的 `jcc`）；
    而逐帧那条 `DRAWOBJ` 在 `FIELD` #838（`0x04EC4`，`label_000392B0`），它属于
    `0x04EB8..0x052C4` 那段**帧体**（末尾 #877 `wait` / #879 `poll-input`）⇒ 帧体不跑就没有 `DRAWOBJ`。
    ⚠ **`--plugin __probe-fpv`（`load-save 10`）静置 3 min 的读数：`setmap` 行有、`draw` 行一条都没有**
    ⇒ 要么静置时 `DRAWOBJ` 真的不跑（画面保留上一帧），要么体内读点在静置时不被采样。
    判据（用户窗口）：`diag=1` 下 IDLE 有没有 `field-points: diag draw frame=`；有 ⇒ 修好了；
    没有 ⇒ 这一屏只有"上一次绘制时写下的 flag"在生效。⛔ 不要靠写 `56940` 来"造"渲染（主轮询体不读它）。
    ★ 交替现象的解释（现在的机制）：同一帧里可能有**两次** `DRAWOBJ` —— 先 ③（`FIELD` #838，不跑 SETOBJ，
    用的是**上一次**写下的 flag）再 ①（`RENDERMAP` #117 SETOBJ → #118 DRAWOBJ，用重算值）。旧钩子只
    覆盖 ①，于是两次绘制用的 flag **不同**（`0x7` 动效 / `0x3` 静态）⇒ 同一格先画一种再画另一种。
    现钩子在 `DRAWOBJ` 入口补 bit0 ⇒ 两次都从**同一份**判据出发生成 flag（`matched/patched` 相同）。
13. **（已消失）`static` 与"触发后 7 帧动效"是否互斥**：那是"插件按静态门清 bit2"时代的问题
    （`fp:draw` 每帧清 bit2 ⇒ 可能把 7 帧动效压成 1 帧）。**2026-11-26 最终模型下插件⛔ 不写 bit2**
    ⇒ 动效完全由引擎控制，这条压制风险不存在。留在这里只为说明旧实现为什么必须删。
