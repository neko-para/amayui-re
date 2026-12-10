# `plugin.d.ts` / `examples`

本目录是**插件运行时**的 API 合同与参考示例；口径与切片见
[`docs/03-emulator/plugin-runtime.md`](../../../../docs/03-emulator/plugin-runtime.md)。

## 目录布局：**基建 / 业务 / 路由 / 库**（v2，2026-11-28）

```
scripts/plugins/
├── plugin.d.ts / README.md      # 合同 + 本说明
├── examples/                    # 类型示例 / 文档，不参与构建（⛔ 不是发行插件）
├── settings.ts                   # 基建插件：自注册 **且**可被 import（`export * from "./lib/settings.ts"`）
├── adv-jp-hover.ts               # 业务插件：ADV 日文原文 hover 叠层（用户面；--plugin adv-jp-hover）
├── alchemy-helper.ts             # 业务插件：ALCHEMY 配方 hover 常驻 HUD（用户面；--plugin alchemy-helper）
├── field-point-visible.ts        # 业务插件：FIELD 点位常驻开关（用户面；--plugin field-point-visible）
├── lib/                          # **只被 import**：永远不是 --plugin 的 id 目标
│   ├── chains/                   # 启动→读档的**共享流程**（不是常量、不是某插件业务）
│   │   ├── boot-to-title.ts      #   纯工具：启动到 TITLE 的门（⛔ 不是插件）
│   │   ├── gates.ts              #   门封装：`awaitPosition` / `awaitWhere` / `waitFirst`
│   │   ├── help-layer.ts         #   关闭「帮助 / 教程提示层」的共享流程（`hideHelpLayer` / `hideBattleHelp`）
│   │   └── save.ts               #   loadSave / validateLoadSave / readSavePage / SAVE_DIR_REL / 前置检查（没有 default 导出）
│   ├── drivers/                  # 只被路由消费的库（⛔ 不是插件、不是引擎常量）
│   │   ├── map-units.generated.ts #  单位 ↔ 地图（**静态候选**）生成物（`tools/map-units.mjs --write`；⛔ 别手改）
│   │   ├── map-units.ts          #   查询包装：`candidateMapsForUnit` / `unitsForMap` / `mapName`（⛔ 不复制数据）
│   │   └── load-stage-plan.ts    #   ★ `LOAD_STAGE_PLAN` = `mov b222` + `call-script SETSTAGE`（只被 save19 路由消费）
│   ├── engine/
│   │   ├── read.ts               #   ★ guest global 的**唯一读原语**（`readIntGlobal`；读失败不吞）
│   │   ├── globals/              #   guest global 的 id / 位（按子系统；数字只在这里写一次）
│   │   │   ├── help-layer.ts     #     「帮助 / 教程提示层」的 id / 位
│   │   │   ├── save.ts           #     存档界面（`SAVE.BIN`）的页号
│   │   │   ├── field.ts          #     FIELD 全套（点位 / 渦 / 相机 / 纹理 / 槽范围）
│   │   │   ├── alchemy.ts        #     ALCHEMY 的 id / 配方表
│   │   │   ├── info.ts           #     INFO / INFOIT
│   │   │   ├── fellow.ts         #     FELLOW / MENU
│   │   │   └── selstage.ts       #     SELSTAGE 过滤链（含 `GOT_FLAG_GLOBAL_ID`）
│   │   ├── script-ids.ts         #   ★ **unified file id** 的唯一真源（ALF 文件表下标；⛔ 不是 guest global）
│   │   ├── locals/
│   │   │   ├── alchemy-input.ts  #   ALCHEMY 输入面 guest local 槽号 / 按钮位（⛔ 与 global 池不是同一空间）
│   │   │   └── infoit.ts         #   ★ INFOIT 的 **guest local** 槽号唯一真源（tab / 滚动首行 / 每 tab 项数 / 列表表体；⛔ 不是 global）
│   │   └── scene/
│   │       ├── TITLE.ts          #   TITLE 按钮坐标的**唯一**真源（1280×720；未取证不编）
│   │       ├── REIGN.ts          #   REIGN 坐标的**唯一**真源（1280×720；配置&移動 + 固定 UI 底排 6/7/8）
│   │       ├── ALCHEMY.ts        #   ALCHEMY 坐标的**唯一**真源（1280×720；STUDIO 按钮 / 首配方 / 调试 layer 框）
│   │       └── INFO.ts           #   INFO / INFOIT 坐标的**唯一**真源（1280×720；FELLOW/ROOM/TITLE 入口 / 道具行 / 戻る / 8 tab）
│   ├── plugin-alchemy-helper/
│   │   └── alchemy.ts            #   hover 配方解析 + 材料读数（`AlchemyMaterial` / `readAlchemy*`；⛔ 不是插件）
│   ├── plugin-bin-poc/
│   │   └── bin-builder.ts        #   最小 AGE v4 脚本 BIN 构造器（纯算术，不碰码表；1 个消费者）
│   ├── plugin-field-point-visible/
│   │   └── apply.ts              #   `forceFieldPointsVisible` + 类型（只补 `50ff9f` 的 bit0）
│   ├── plugin-vortex-hud/
│   │   ├── vortex.ts             #   魔物の渦（FIELD 点位类型 5）的数据读取 + 三行文本（Run 侧；只被路由 import）
│   │   └── plans.ts              #   ★ 魔物の渦 HUD 的两段预编译字节（`VORTEX_HUD_*`；宿主 `tick.scriptletImage`）
│   ├── format.ts                 #   十进制 → `0x…`（日志用；⛔ 不是位置常量）
│   ├── gamedata.ts               #   游戏数据查询库：按 id 读全局字符串池（类别基址 / 上界的唯一真源；⛔ 不做字符映射）
│   ├── script-positions.ts       #   脚本内位置（**生成物**；`tools/script-positions.mjs gen --write`）
│   ├── scriptlet-image.ts        #   ★ `tick.scriptletImage` 的机制层（预编译 plan 的提交口；plan 字节在 drivers/ 与 plugin-vortex-hud/）
│   └── settings.ts               #   插件侧**唯一**的取配置入口（config > params > 默认 + settings.schema）
└── routes/                       # 单独 `--plugin` 的入口；含**测试驱动**（⛔ 不随发行）
    ├── load-save.ts              #   save 的参考入口（id = load-save）
    ├── quit-at-title.ts          #   TITLE → Quit 的 e2e 驱动器（CTest aot-quit-exit）
    ├── scenario-save07-battle.ts
    ├── scenario-save10-field.ts
    ├── scenario-save17-alchemy.ts  #   测试驱动：SAVE17 → REIGN 固定 UI 按钮 7（STUDIO）→ ALCHEMY hover 首配方 + 第 2 行刷新 + 移开锁定 + 点「戻る」回 REIGN（面板归 alchemy-helper）
    ├── scenario-save17-alchemy-material-jump.ts # 测试驱动：SAVE17 → ALCHEMY → 点第一个材料的 `[资料]` → INFO → INFOIT → 对账 tab/滚动首行（见下）
    ├── scenario-title-room-info.ts #   测试驱动：TITLE → ROOM → INFO → INFOIT → INFO → ROOM（逐步门 + 返回帧链正对照；只打 `driver:` 读数）
    ├── scenario-save19-map-unit-query.ts # 测试驱动：SAVE19 → ALLMAP → 逐张候选图 `scriptletImage(SETSTAGE)` → SELSTAGE 过滤链判该单位是否出现（详见下）
    ├── scenario-fellow-switch.ts
    └── gamedata-query.ts         #   测试驱动：读档后按 id 查询（窗口档 font:"host" 画面板；⛔ 不是发行内容）
```

- **`--plugin <id>` 先查 plugin 根、再查 `routes/`**（`<exeDir>/scripts/plugins/<id>.js|.ts|.mts`
  与 `<exeDir>/scripts/plugins/routes/<id>.js|.ts|.mts`；开发侧同理走编译期 `LIFT_PLUGIN_DIR`）。
  ⇒ `--plugin load-save` / `--plugin quit-at-title` 解析到 `routes/` 里的文件；同一 id 在根与
  `routes/` 都命中 ⇒ `exit 2`（列全部候选，⛔ 不静默取第一个）。⛔ 不查 `lib/`、⛔ 不递归
  `routes/` 以下。id 语法 `^[A-Za-z0-9_-]{1,64}$`；含 `.` / `/` / `\` 的写法**一律当路径**
  （`routes/quit-at-title.ts` 是**相对 cwd 的路径**，按文件系统自然解析；在 `scripts/plugins/`
  目录下跑就指到路由文件。★ 路径形式**不补扩展名**，所以 `routes/quit-at-title` 不是合法路径 ——
  要么写全 `routes/quit-at-title.ts`，要么用 id `quit-at-title`）。两个候选根都为空 ⇒ `exit 2`
  并列搜过的根与候选。
- ★ **`hud` 是保留 id**（S2；2026-11-28 起 `--overlay` 已删除）：`--plugin hud` 解析的是
  `scripts/ui/hud.js`（`<exeDir>/scripts/ui/` → `LIFT_UI_SCRIPT_DIR`），**不是**本目录。
  ⇒ ⛔ 不要在本目录放 `hud.js`：它会**遮蔽**保留 id ⇒ 启动 `exit 2`（列路径 + "改名或给路径"），
  而不是被静默装上（⛔ 不静默被内置件遮住，也不静默换源）。保留 id 判据 **ASCII 大小写不敏感**
  （`--plugin HUD` 同样触发遮蔽 / 同样解析内置件）。
- **相对 import 的允许边界 = plugin 根**（`scripts/plugins`，即内置 settings 所在目录；
  `src/ui/script_quickjs.cpp` 的 `moduleNormalize`）：根上的插件用 `./lib/x.ts`，`routes/` 里的
  路由入口用 `../lib/x.ts`（向上，允许）；`lib/` 内部用同目录 `./x.ts`。解析仍按**导入方文件自身的
  路径**（不改语义），只是"落在哪个根之内"的判据放宽到整根；**越出 plugin 根仍拒**（外部路径 /
  测试夹具不在根下，只能 import 自己目录里的文件）。`.ts` / `.mts` 同形，且 specifier **必须带扩展名**
  （loader 不补扩展名；见下节）。★ 2026-11-28（T1）起**发行插件本身就是 `.ts`**，类型档 =
  `pnpm typecheck` 的 `plugins/tsconfig.json`（`strict` + `erasableSyntaxOnly`）。

### 目录里哪些是"发行内容"

- **用户面 / 发行插件**：`field-point-visible.ts`（FIELD 静态门；`--plugin field-point-visible`）、
  `adv-jp-hover.ts`（ADV 日文原文 hover 叠层；`--plugin adv-jp-hover` + `--std-font`；`--overlay-index`
  可选，缺省按 exe 目录自动找 `dist/adv-overlay`，见下节）与
  `alchemy-helper.ts`（ALCHEMY 配方 hover 常驻 HUD；`--plugin alchemy-helper`；**常驻 HUD，⛔ 不自驱读档** ——
  hover 到配方才出现并锁定、hover 到别的物品刷新、离开 ALCHEMY（3×200 ms 无本脚本 at 命中）才消失；
  HUD = **每个材料一行 `<材料名>` + 行尾 `[资料]` 按钮**，点按钮 ⇒ INFO → INFOIT 定位到该材料的
  tab/行并**点行选中**（`tick.edit.local.set` 持久写 tab/首行，再点行让引擎写 `local 0xB3F6`）；
  口径见 `docs/03-emulator/scripts/ALCHEMY.md` §alchemy-helper
  与 `docs/03-emulator/scripts/INFOIT.md` §材料跳转）。另有 `routes/load-save.ts` 是**载入存档的
  参考入口**（也常被测试驱动）。
- **测试驱动（⛔ 不是发行内容）**：`routes/quit-at-title.ts`（`aot-quit-exit`）、
  `routes/scenario-save07-battle.ts`、`routes/scenario-save10-field.ts`、
  `routes/scenario-fellow-switch.ts`（`aot-stress-fellow-switch`）、
  `routes/scenario-save17-alchemy.ts`（**只负责"到 ALCHEMY + 驱动输入"**：SAVE17 → REIGN 固定 UI 按钮 7
  （STUDIO）→ ALCHEMY hover 首配方 → 读 item / 配方行 / 材料并断言；然后 hover 第 2 行（刷新正对照）→
  移到列表外（锁定）→ 「戻る」`(1180,610)` 一次（本屏自己的按钮，换屏回 REIGN = 离开正对照）；**⛔ 不画面板** ——
  面板 / render / lookup / 材料名字全归 `alchemy-helper.ts`。两个插件一起跑：
  `--plugin alchemy-helper --plugin scenario-save17-alchemy`）、
  `routes/gamedata-query.ts`（运行期按 **id** 查游戏数据；读档到 FIELD 后逐条查、日志一行一条；
  窗口档用 `font: "host"` 画结果面板，4 s 后 `ctx.exit(0)` 收口）、
  `routes/scenario-save17-alchemy-scriptlet.ts`（**scriptlet POC**：SAVE17 → REIGN 按钮 7 → ALCHEMY
  主轮询体 jmp 上 `tick.scriptlet` 提交 `movGlobal` + `callScript INFOIT` ⇒ INFOIT → 点戻る → 回 ALCHEMY；
  只验证帧返回，⛔ 不保证输入恢复；详见 `docs/03-emulator/scripts/ALCHEMY.md` §scriptlet POC）、
  `routes/scenario-save17-alchemy-helper-info.ts`（**已失效 / 历史**：旧的"helper 面板下方单个「情报」按钮"
  驱动 —— SAVE17 → ALCHEMY hover → 点「情报」⇒ `callScript INFO` + `callGuest 0x283C` ⇒ INFO → 点戻る →
  回 `0xD24` → hover 再次出现（输入回调恢复）。★ 2026-12-06 HUD 改成"每个材料一行 + `[资料]` 按钮"后，
  那个「情报」按钮**不再画、也不再接受点击** ⇒ 本驱动会停在 `driver:info` 的 `gate timeout`；
  文件保留只为记录当时怎么验 INFO 往返 + 旧坐标引用，⛔ 不要拿它当现状。现状见下一条）、
  `routes/scenario-save17-alchemy-material-jump.ts`（**材料行 → INFOIT tab/行 → 选中**：SAVE17 → REIGN 按钮 7
  → ALCHEMY hover 首配方（HUD 出现）→ 点第一个材料的 `[资料]` 按钮 ⇒ helper 在 `jmp` 上
  `callScript INFO` + `callGuest 0x283C` → helper 自动 move/click INFO 第 4 行（アイテム）→ INFOIT →
  helper 用 `tick.edit.local.set` 写 tab / 滚动首行（**持久写**，不是 `movLocal`）并 `callGuest`
  重算页几何 + 三个绘制函数 → **再点目标行**（引擎写 `local 0xB3F6` + `0x753C`，helper 补 `0x7BFC`
  左详情）⇒ 驱动在 INFOIT 拍上读 local 并与**全局表判据** `6ff5ac[55a685[id]]` 对账；
  详见 `docs/03-emulator/scripts/INFOIT.md` §材料跳转）、
  `routes/scenario-save17-alchemy-modes.ts`（**ALCHEMY 三模式的 HUD gate**：SAVE17 → REIGN 按钮 7
  → ALCHEMY hover 首配方（HUD 出现）→ 点「分解」中心 ⇒ `local 11ad3 = 1`、helper 打
  `mode=0x1 ≠ 製作 ⇒ hide` → 点「製作」中心 ⇒ `11ad3 = 0` → 再 hover ⇒ 第二条 `show/lock`；
  详见 `docs/03-emulator/scripts/ALCHEMY.md` §模式按钮）、
  `routes/scenario-title-room-info.ts`（TITLE → ROOM → INFO → INFOIT → INFO → ROOM 一次跑完，
  每步 = move → 等 200 ms → click（静态屏补 frame kick），逐步打 `driver: … reached`；
  最后一跳是"INFO 的 exit 回父帧 ROOM"的 run 正对照；⛔ 不改坐标、只验证）、
  `routes/scenario-save19-map-unit-query.ts`（**单位 → 当前会出现它的地图**：SAVE19 → ALLMAP
  主轮询体的 `jmp`（`ALLMAP_SCRIPTLET_JMP_POS`）上逐张候选图提交
  `tick.scriptletImage(LOAD_STAGE_PLAN, {paramOffset, paramValue: mapNo})`（**构建期预编译的字节镜像**：
  `mov (global-int b222) <map>` + `call-script SETSTAGE`）→ 下一次同点命中 = 子 `SETSTAGE` 已返回 →
  按 `SELSTAGE label_000036D0` 的 A–G 条判该图 `visible` / `reason`（读数逐槽打日志）→ 还原 `b222`；
  候选表 = `lib/drivers/map-units.ts` 的静态索引（⛔ 不是运行期扫 STINIT）。口径见
  `docs/03-emulator/map-units.md`）。
  它们只服务 CTest / 复现；
  不要在发行说明里把它们当插件卖点。
  ★ **为什么留在 `routes/` 而不搬 `tests/`**：相对 import 的允许边界 = **plugin 根**
  （`scripts/plugins/`），这些入口用的是 `../lib/…`；搬出该根后 `moduleNormalize` 会拒，
  除非复制 `lib/` 或改 loader 的根边界 —— 那会破坏运行时的插件根语义。⇒ 位置不动，只在这里标注。
- **`examples/` 不搬**：`LIFT_EXAMPLES_DIR` 与 `quickts` 直接指本目录；它们是"只看 `plugin.d.ts`
  怎么写插件"的示例 / 文档，不参与构建，也**不是发行插件**。搬动需要同时改 CMake 注入与 CTest。
- **一次性驱动 vs 常驻**：一次性驱动（`routes/scenario-*.ts`）跑完用 **`ctx.exit(0, reason)`** 收口
  （停因 `plugin-exit`、宿主 exit 0；门超时由 `lib/chains/gates.ts` 用 `ctx.exit(5, …)` ⇒ 宿主 exit 2）。
  常驻插件（`field-point-visible.ts` / `alchemy-helper.ts`）⛔ 不调 `finish` / `quit` / `exit`（进程按
  `--time-limit` / 关窗结束）—— 用 `exit` 等于让宿主提前退出，e2e 仍可能是绿的。
- 分类靠本说明与文件头注释，**不靠目录位置**；`routes/` 只是"要单独 `--plugin` 的入口"的落点
  （v1 曾把入口放在 plugin 根 —— 那时 import 边界是入口目录，入口进子目录就会被拒；v2 把边界放宽到
  plugin 根，入口因此能住 `routes/`）。

## `.ts` 插件（E1）

宿主**直接装载** `.ts` / `.mts`，运行时不依赖 Node / tsc：`--plugin <路径>.ts`，或
`--plugin <id>`（同一 id 依次试 `<id>.js` → `<id>.ts` → `<id>.mts`）。引擎侧 = vendored
quickjs-ng 的 quickts E1 补丁（纯类型擦除），补丁口径见
[`third_party/quickjs-ng/README.md`](../../third_party/quickjs-ng/README.md)。

- **怎么判 TS**：只看来源的**扩展名**（ASCII 大小写不敏感）——`.ts` / `.mts` ⇒
  `JS_EVAL_FLAG_TYPESCRIPT`；`.js` **不加**（`.js` 行为逐字节不变）。四处 `JS_Eval` 共用同一个判定：
  插件入口 / module loader（被 import 的 `lib/**/*.ts`）/ classic 探针 / 一般 `load`。
  `.ts` 入口**强制 module**（跳过 classic / `JS_DetectModule`：ng 的公开探测 API 没有 flags）。
- **id 候选与 `.js` 优先**：`<id>.js` → `<id>.ts` → `<id>.mts`，**扩展名优先于根**；同一 id 同时有
  `.js` / `.ts` ⇒ **`.js` 优先**（`.js` 是历史行为；2026-11-28 起**发行件是 `.ts`** —— 给路径或让
  同一 id 的 `.js` 不存在即可，⛔ 不静默换源、⛔ 不报歧义）。
  保留 id `hud` 的遮蔽检查**只看 `hud.js`**（`hud.ts` 不参与；`.ts` HUD 不在本轮范围）。
- **import 扩展名策略**：loader 按 specifier 原文解析，**不补扩展名** ⇒ 多文件 `.ts` 必须写
  `import … from "./lib/x.ts"`（`import type` 整条擦除、不产生 module request）。写 `./lib/x` 会在
  `moduleNormalize` 处"读不到模块"失败（与 `.js` 的现有口径相同）。
- **支持的语法**（E1 擦除面）：`interface` / `type` 别名、注解（参数 / 变量 / 返回值 / 成员）、
  `as` / `as const` / `satisfies`、泛型（声明 / 调用 / 类型引用 / `>>` 嵌套）、联合 / 数组 / 元组 /
  字面量类型、`import type` / `export type`、class 修饰符与无体成员 / index signature、`declare`、
  可选属性 `?`、非空断言 `!`、`this` 参数、重载签名、`abstract class`。
  完整契约（`RenderCtx` / `RunCtx`）仍只看 `plugin.d.ts`。
- **不支持**（运行期必须报错，⛔ 不静默接受）：`enum` / `const enum`、构造参数属性
  `constructor(public x: T)`、含值的 `namespace`、JSX / `.tsx`、装饰器、`import =` / `export =`、
  legacy `<T>x`、`accessor` 字段、`a?.<T>()`（optional-chain 调用上的类型实参）。
  `erasableSyntaxOnly` 只查"可擦"，放行的写法仍可能运行期报错（如 `a?.<T>()`）。
- ★ **沙箱没有 `RegExp`**（宿主 `JS_NewContextRaw` 没有装它 ⇒ 用了会报 `RegExp are not supported`）：
  插件里 ⛔ 不要写**正则字面量** / `new RegExp` —— 这**只在运行期装载**时才炸，
  `quickts` 是 `COMPILE_ONLY` + 完整 context，**挡不住**这类"沙箱缺内建"。
  需要切分 / 匹配就手写 `indexOf` / `slice` / 逐字符判（先例：`lib/chains/save.ts`、`field-point-visible.ts`）。
- **门禁命令**：

  ```bash
  # 类型面（tsc 只证明"可擦"；运行期覆盖见下一条）
  pnpm typecheck     # 含 examples/tsconfig.json（已开 erasableSyntaxOnly）
  # 运行期面（宿主 loader + 引擎）
  ctest --test-dir apps/emulator-lift/out -R 'quickts|plugin-runtime|plugin-resolve' --output-on-failure
  ```

- **判据落点**：`tests/plugin_fixtures/ts-smoke/`（入口 + `lib/helper.ts`，`import type` 与运行期
  import 各一次）由 `plugin-runtime` 的 `plugin/ts-module` 判；`.js` 的 `f<a>(b)` 比较语义由
  `plugin/js-comparison-unchanged` 判；id 候选与 `.js` 优先由 `plugin-resolve` 判。

## 合同

- 模块 specifier：`@amayui/lift-plugin`（`plugin.d.ts` 是 ambient module）。
- 插件文件 = ES module：**顶层** `registerPlugin({ name, start?, render?, settings? })`（依赖 = 普通 `import`）。
  `start(ctx)` 返回 `void`（只做 `ctx.at` / `ctx.once` / `ctx.task` 注册）；返回非 `undefined` ⇒ 装载失败。
  `settings` 是**声明式设置 schema**（module 顶层；宿主装载期归一，⛔ 不调 `start`）。只声明 `settings`
  （没有 `start` / `render`）也合法。
  `onTrigger` / `initialState` 已整条删除（出现即装载失败，退出码 2）。
- 宿主 QJS 装载后只收 `registerPlugin` 的注册；⛔ **没有 default 导出入口**。内置 `settings`
  module 在入口之前预加载一次（`import "./settings.ts"` 由 JS 去重）。
- `sample` / `screenshot` 不在插件 API 里（它们是 `emu-ctl` 的控制面组合）；插件读 `scriptPos` 用 `ctx.read.scriptPos`。
- guest 写**只走 `Tick`**：`tick.edit`（立即持久写）/ `tick.input`（入队、下一读点落地）。
  `RunCtx` 没有 `edit` / `input`。合同见 `docs/03-emulator/plugin-runtime.md` §4.5 / §4.15。

## 内建插件的配置域

内建插件**不再靠 `--plugin-param` 传具体参数**（那是夹具 / 诊断口）。配置写
`<--appdata>/plugin-config.json`（appdata 根，⛔ 不在 `SAVE/`；`tools/clean-appdata.sh` 的
`rm -rf` 会把它一起删掉）：

```json
{"version":1,"domains":{"field.point-visible":{"on":1}}}
```

优先级：**`ctx.config`（appdata 文件 + `--plugin-param` 的内存覆盖）> `ctx.params` > 默认**；
"给了"的判据是 `domain.has(key)`（`slot:0` / `on:0` 这种 falsy 值也算给了）。没有 `--appdata`
⇒ `ctx.config.available=false`，插件完全回退到 `ctx.params`（它只是 `--plugin-param` 的扁平测试视图）。

### `--plugin-param <json>`：覆盖 appdata 配置的**测试 / 诊断口**（⛔ 不落盘）

- 形状：**JSON object**，外层 = domain id、内层 = 该域的 key → 任意 JSON 值。可重复；
  多个 flag 按出现顺序**浅合并**（同 domain 内同名 key 后写覆盖，其它 key 保留）。
- 语义：覆盖到 `<--appdata>/plugin-config.json` 的**内存视图**上（`ctx.config.domain(d).get/has/all`
  先看覆盖层，再看法文件）；覆盖本身**不写盘**——`flushIfDirty` 只写文件基座，插件之后写自己的 key
  也不会把覆盖值带进文件。
- 扁平视图：`ctx.params` = 覆盖值的 `key → string`（key 取域内 key，同名后写覆盖）。它**只给测试 /
  夹具用**；主业务走 `ctx.config`。
- 旧的 `--plugin-param k=v` **不再是合法形状**（exit 2）。例：

  ```bash
  # 内建插件的诊断覆盖（都落在各自配置域上）
  --plugin-param '{"adv":{"hover":1}}'
  --plugin-param '{"adv":{"x":250,"y":280,"w":800,"h":200,"ruby":1}}'
  --plugin-param '{"save":{"slot":7,"expect":["FIELD.BIN","SC0000.BIN"]}}'
  --plugin-param '{"field.point-visible":{"on":1,"types":"1f,20"}}'
  ```

★ **`null` = 没给**（与 2026-11 前逐字一致）：`{"on":null}` 等价于没写这个 key ⇒ 回退
`--plugin-param` 的扁平视图 / 默认；⛔ 不 throw、⛔ 不当"值非法"（`null` 不是一种合法的设置值）。

★ **取配置只有一条路**（2026-11-25）：`./lib/settings.ts` 的 `openConfigDomain` / `slotSetting` /
`scriptListSetting` / `textListSetting` / `textSetting` / `intSetting` / `boolSetting`。⛔ 入口里再抄一份
`configDomainOrNull` / `hasConfig` / 自己解析值 —— 四份语义分叉过一次（`precheck` 收 `"true"`、
`on` 只收数字），改一处另一处静默过期。布尔是**并集语义**：`boolean` / `0|1` /
`"0" "1" "true" "false"`；其它值（含整数 `2`）一律 throw。

| 域 id | key | owner（文件） |
|---|---|---|
| `save` | `slot` (number)、`expect` (string[] 或逗号串)、可选 `saveDir` (string，相对 appdata 根)、`timeoutMs` (number)、`precheck` (boolean，缺省 true；false = 跳过存档文件前置检查) | `routes/load-save.ts`（库 = `lib/chains/save.ts`） |
| `gamedata` | `queries`（`string[]` 或逗号串；元素 = `"<kind>:<id>"`，`kind ∈ item/building/unit/skill`，≤20 条） | `routes/gamedata-query.ts`（库 = `lib/gamedata.ts`；**测试驱动**） |
| `field.point-visible` | `on` (bool / `0|1` / `"true"|"false"`，缺省 false)、`types` (hex 串 `"1f,20"` 或数组)、`diag` (bool，缺省 false)；旧配置里的 `static` / `poll` **无害忽略** | `field-point-visible.ts`（plugin 根） |
| `adv` | `bg`/`fg`/`rubyFg`（色）、`size`/`rubySize`（字号覆盖）、`hover`（`0`/`1`）、`rect`（`{x,y,w,h}` 覆盖）、`bgPad`（0..24）、`bgInsetLeft`（0..24，缺省 15）、`wrapMargin`（0..256）、`bgWidth`（`"area"` 缺省 / `"bbox"`）、`bgLines`（1..3，缺省 3）、`pua`（`"dash"` 缺省 / `"strip"`）；细节见 `adv-jp-hover.ts` 一节 | `adv-jp-hover.ts`（plugin 根） |
| `settings.schema` | **保留域（机器写，⛔ 人不用手改）**：key = 插件域 id；值 = `{owner?, title, live, entries}`（`owner` = 插件名，可缺省） | 写 = **宿主**（`PluginHost::syncSettingsSchema`，声明来自 `registerPlugin({settings})`）；读 = `scripts/ui/settings-page.js` |

- ★ **scenario 路由**（`routes/scenario-*.ts`）**硬编码**槽位 / 落点：⛔ 不读配置域、⛔ 不吃
  `--plugin-param`（scenario 类型一般不需要参数）。要换变体就**复制路由或改常量**。
- ★ `routes/gamedata-query.ts` 是**例外**：它是"查询驱动"，查询串本来就要每次换 ⇒ 走配置域
  `save.slot` + `gamedata.queries`（`lib/settings.ts` 的 `slotSetting` / `textListSetting`）。
  它只按 **id** 查、**不做字符映射**：`name` 是池里的引擎文本，窗口档用 `font: "host"`（Amayui CN）
  画出来就是玩家看到的字形；headless 不调 `render`，所以日志是 headless 判据。
  口径 / 命令 / 局限见 `docs/03-emulator/gamedata-query.md`。
- ★ `field-point-visible.ts` 是**常驻开关**（用户裁决 2026-11-25：目标 = **无条件显示所有采集 / 挖掘点**，
  不是"在 FIELD 里无条件显示 `?`/`!`"）：它常驻 arm **一条** `afterPosition(…, { mode: "reenter" })`
  （判据 = **已知脚本位置**）：
  `DRAWOBJ_ENTRY_LO/HI` = **`DRAWOBJ.BIN` 的入口窗口** `[0x003C,0x06BC)`
  （#0 `detach-texture 3aca 32` → 点位槽循环尾；第二条循环是 `6202a` 元素对象，不含点位精灵）⇒
  **每次进 `DRAWOBJ` 一次**（`name = "fp:draw"`）。★ 为什么是 `DRAWOBJ` 入口而不是某个调用点：
  全语料 `call-script 5117` 只有 4 处（`RENDERMAP` #118 `0x0B04` · `FIELD` #2722 `0x0F034` /
  #9688 `0x0392BC` · `RESETMAPAN` #1 `0x0050`），**全部**从 `DRAWOBJ` 进 ⇒ 一条钩子覆盖所有调用者
  （含**逐帧**那条：`FIELD` #838 `call label_000392b0`）。调用点全表见
  `docs/03-emulator/scripts/FIELD.md` §⑧。
  `fp:draw` 里对类型命中（缺省 採集 1f / 発掘 20）的槽把派生渲染位 `50ff9f[slot]` **补上 bit0**
  （`flags | 0x1`；`DRAWOBJ` #7 的 bit0=1 才画）。**⛔ bit1 / bit2 一个都不写**：
  `SETOBJ` 每渲染帧 `fill-zero (global-int 50ff9f) 32` 后按"发现 / 触发状态"自己重算
  ⇒ **bit2 = 静态 ↔ 动效的选择位**、bit1 = 静态门的一半（`(flags&6)==2`）。
  ⇒ **已触发 = 动效、未触发 = 静态**由引擎决定；插件的旧写法 `|= 0x5` 把 bit2 强加上去，
  才出现"没采集过的点也在动"（真机读数 2026-11-26 / 存档 012：slot3 `0x5`、slot4/5/6 `0x3`）。
  ★ **为什么必须落在 `DRAWOBJ` 里**：同一渲染帧的 `RENDERMAP` 先 `SETOBJ` #2 `fill-zero` 再逐槽重算
  ⇒ 插件写在这张派生表上的位必被抹掉（所以**两条 `FIELD.BIN` setmap 钩子已删**：它们写在 SETOBJ
  之后但同帧就会被重算，留着只是让日志看起来"做了事"）。`fp:draw` 每进一次 `DRAWOBJ` 就 fire ⇒ ⛔ **不刷屏**：
  首帧 / `matched/patched` 变化才一行（行里带 `map=`），逐槽行只为**真的改了**的槽打，`diag=1` 时每 60 次一行。
  ⛔ 不轮询（没有 `afterDelay` / `poll` / `FIELD_MAIN_LOOP`）、⛔ 不读档（不 import `lib/chains/save.ts` /
  `lib/chains/boot-to-title.ts` / `lib/chains.ts`（已删））、
  ⛔ 不点鼠标、⛔ 不写盘、⛔ 不 `finish`（正常路径常驻；进程按 `--time-limit` / 关窗结束）。
  ⇒ 验收用法 = **玩家自己读档**：`--plugin hud --plugin field-point-visible`（`--plugin` 与
  `--input-plan` / `--control-root` 互斥 ⇒ 没有"输入计划驱动"这条验收）；FIELD 的**自动化复现**仍归
  `scenario-save10-field.ts`。守卫：CTest `plugin-field-switch`（静态契约 + headless 常驻）与
  `plugin-runtime` 的 `plugin/field-switch-apply`（`DRAWOBJ` 入口：`0x2→0x3` / `0x6→0x7` 补 bit0，
  `0x3`/`0x5`/`0x7` 不写，同窗口不重复 fire / 下一帧重新补 / 同状态不刷日志 / `on=0` 不写）。
  ★ `?` / `!` 是 **A 链格标记**（`SO030` 槽 `0x49`），不是点位；`on=1` 之后它们照旧出现。
  ★ 设置面（D1/D3）：`field-point-visible.ts` 在 module 顶层 `registerPlugin({settings})` 声明 `on`/`diag`
  （宿主装载期写进保留域 `settings.schema`，页面据此画）；这两项**每次位置触发（fire）重读**；
  `types` 不在 schema 里 ⇒ 只在 `start` 读一次。
- ★ 旧配置里残留的 `slot` / `hold` / `poll` 对本插件**无害忽略**（不读、不报错；它不再读档、
  不再一次性结束、不再轮询）。

### `adv-jp-hover.ts`：ADV 日文原文 hover 叠层（用户面）

- **干什么**：中文资源照常显示；鼠标移到 ADV 文本区时，用**半透明黑底**（缺省 `#000000CC` = 80% 黑）
  + **标准字体**（`--std-font`；dev 缺省自动用 `LIFT_STD_FONT_PATH` 指向的 Sarasa Gothic SC）画该页的
  **日文原文 + 振假名**（reading 挂在 word 上方）。文本身份 = 指令 site（`show-text` 110 /
  `display-furigana` 406 / `end-text-line` 111 的**任意脚本**订阅），⛔ 不做文本匹配。日文来自宿主
  预加载的 ADV 索引（`--overlay-index <dir>`；索引由 `pnpm tools adv-overlay-index` 生成，⛔ 不入库）。
  **不给** `--overlay-index` 时宿主按 exe 目录 / 编译期根自动找 `dist/adv-overlay`（命中打一行
  `--overlay-index ⇒ <path>`；都不在 ⇒ `ctx.patch.available=false`，插件静默不显示、不崩）。
- **背景：水平盖引擎文本区、高度固定 3 行、顶边 = 第一行行顶（含 ruby 预留）、左沿右收 15 px**（2026-11-29 用户反馈后改）：
  - **水平**（`adv.bgWidth`，缺省 `"area"`）= 层的**引擎文本区** ∪ 本帧墨迹外包：
    左边界 = **`layer.x`**（⛔ 不是 `layer.x + originX` —— 中文补丁把行首的「」排成半角，引擎把它画到
    文本原点**以左**：SAVE02 第 0 页实测中文墨迹 **214** < 文本原点 226，日文 bbox 的 218 会漏出它）；
    右边界 = `layer.x + textRight`（`0x1c1` 的宽拷贝；缺字段 ⇒ 层宽 `w`）。居中模式（层 8）文本在层内
    居中、两边都可能被中文撑出去 ⇒ 取层矩形本身。`"bbox"` = 旧行为（只包日文墨迹 + ruby）。
  - **左沿右收**（`adv.bgInsetLeft`，0..24，缺省 **15**）：`x += 15`、`w -= 15` ⇒ 左边界向右、**右边界 /
    高度都不动**。`area` 的左沿本来是窗口左沿（`layer.x` = 190），会把 ADV 窗口自己的左边框一起盖住；
    右收 15 px 后左沿 = **205**，仍盖得住中文最左墨迹 214（余量 9 px）。`"bbox"` 模式**同样应用**（不让两种口径
    语义分叉），但背景永远不推进墨迹里（`bbox` 左沿 = `ink.x - bgPad` ⇒ `bgPad < 15` 时只吃掉余量）。
  - **高度固定 3 行**（`adv.bgLines`，1..3，缺省 **3**）：`y = 第一行行顶`（= 主文本顶 − ruby 预留；
    **有 ruby / 没有 ruby 都是同一条线** —— ⛔ 不取"首行墨迹顶"，那会在无 ruby 时低 12 px）、
    `h = bgLines × 统一行高 + bgPad`（`bgPad` 只做**底部**
    余量）。底超出层文本区底（`textBottom`：层 1 = 702，正好在窗口底框 703 之上）⇒ **压缩高度**，
    ⛔ 不整块上移（上移会重新露出顶部空隙、三行页还会盖到窗口上边框）。1 / 2 行的页也按 3 行画。
  - **落字口径**：主文本**从行顶开始**，振假名画在行顶**上方**（`rubySize + RUBY_GAP`，即 12 px）；
    行高 = `fontSize + LINE_GAP + rubySize + RUBY_GAP` = 30 + 4 + 10 + 2 = **46**，与引擎三行正文的
    行起点（SAVE14 实测 575 / 621 / 667，行距 46）逐行对齐。旧版把 ruby 画在行顶、正文压到 `+12`
    ⇒ 没有 ruby 的首行白留 12 px，整块正文比引擎低 12 px、第三行还压到底框（2026-11-29 用户反馈）。
  - 背景仍只画 `draw.rect`，**字的 x 不变**；y 按上面的落字口径与引擎对齐。`adv.rect` 显式覆盖时
    它就是文本区（背景按覆盖矩形 + `bgPad`，左沿同样右收 `bgInsetLeft`）。
- **折行 = 原行硬换行 + 段内 greedy**：`tokens` 的 `{kind:"line"}` 是**游戏原行**（硬换行，⛔ 绝不把
  两行合成一行重排）；一个原行内按右界折：游标从文本原点起、`候选 = 游标 + 字宽`，**候选 >
  右界 − `adv.wrapMargin` 才折**（严格大于 ⇒ 候选正好等于右界不折）。右界 = 层的 `textRight`
  （`0x1c1` 的宽拷贝、层内坐标）− 文本原点 x；索引缺该字段（如层 8）⇒ 退回层宽 `w` 并 warn 一次。
  量度 = 全角 `fontSize` / 半角 `fontSize/2`（⛔ 不 measure）；ruby 主词**不可拆**（整词参与判定）。
  ⛔ 不缩字号、⛔ 不裁字、⛔ 不做行头禁则（本作禁则表恒空）。
  ★ 2026-11-29：真机截图在 SAVE02 的目标页把 L1 断在「抑」、本引擎路径断在「え」（差 1 字；右界 /
  比较符 / 字体的差异在另开的诊断里）。⇒ ⛔ 不要把任何具体字数写进断言或日志结论。
- **窗口矩形从脚本配置推导**（2026-11-28；⛔ 不按脚本名硬编码）：索引 manifest 的 `advLayout`
  来自 `SYSTEM4.BIN` 的 `0x70`（层矩形）/ `0x79`（文本原点）/ `0x303`（对齐模式 + 基准）/
  `0x1c1`（文本区宽高拷贝）与 `CALLBACK_LOAD.BIN` 的 `i080`（默认层两支）。运行期按 `layerRule`
  读 `global-int 0` 选层（实测 SN0000 = 6 ⇒ 层 8 居中旁白；普通对话 = 1 ⇒ 层 1 下方窗口），再按层几何
  算矩形。`adv.rect` 只作**显式覆盖 / 索引缺 `advLayout` 时的兜底**。
- **SCRIPT 限定**：`render` 只在 `rctx.game.script === groupScript` 时画；读数缺失（`undefined` / 空串）
  或已切到别的脚本（读档界面 / FIELD / TITLE）⇒ 立即不画。
- **用法**（cwd = `apps/emulator-lift`；玩家自己读档进 ADV，插件不读档 / 不点鼠标 / 不写盘）：

  ```bash
  ./out/emulator-lift-aot.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
    --game-dir ../../links/install --appdata <私有 appdata> --present window \
    --plugin adv-jp-hover \
    --overlay-index ../../dist/adv-overlay \
    --std-font 'E:\Projects\amayui-re\corpus\assets\fonts\SarasaGothicSC\SarasaGothicSC-Regular.ttf'
  ```

  ★ dev 构建通常**可以省掉** `--std-font`：`LIFT_STD_FONT_PATH` 已指向同一份 Sarasa；
  `--jp-font` 仍是这个参数的别名（旧脚本 / 旧命令行不坏）。

- **配置域 `adv`**（`<--appdata>/plugin-config.json`；颜色 / 字号 / 折行 / 背景 + 显式矩形覆盖）：
  `{"version":1,"domains":{"adv":{"bg":"#000000CC","fg":"#F0F0F0","rubyFg":"#F0F0F0","rubySize":12,"hover":0,"bgPad":8,"bgInsetLeft":15,"wrapMargin":0,"bgWidth":"area","bgLines":3,"pua":"dash"}}}`。
  `bg` / `fg` / `rubyFg` 收 `#RRGGBB` 或 `#RRGGBBAA`（alpha 由 renderer 合成）；非法值 ⇒ warn + 缺省。
  `rubySize` = 振假名字号（4..64；缺省 12）。`hover`：`0`（缺省）= 鼠标命中才画，`1` = 跳过命中检查、
  每帧都画（诊断 / 截图口）。`bgPad` = 背景**左右 / 底部**余量（0..24；缺省 8；⛔ 不用于顶部）。
  `bgInsetLeft` = 背景**左沿右移**（0..24；缺省 15；`0` = 贴回层左沿）。
  `bgWidth` = 背景水平口径（`"area"` 缺省 = 引擎文本区；`"bbox"` = 旧行为：只包日文墨迹）；
  `bgLines` = 背景**固定**几行（1..3；缺省 3；1/2 行的页也按它画）。
  `pua` = `U+E000`–`U+E003` 的显示档：`"dash"`（缺省）= 每个画一个 `―`（U+2015）；
  `"strip"` = 旧行为（全部滤掉）。⛔ 不做上下文 / 位置判断。
  `wrapMargin` = 折行右界的额外收缩（0..256；缺省 0；设 16 会让右边多留一段、更早折）。越界 ⇒ warn
  一次 + 缺省（⛔ 不静默 clamp）。显式覆盖：`{"adv":{"rect":{"x":250,"y":280,"w":800,"h":200}}}`。
  ★ 测试 / 诊断用 `--plugin-param` 覆盖**同一个域**：
  `--plugin-param '{"adv":{"hover":1}}'`、`--plugin-param '{"adv":{"bg":"#000000CC"}}'`。
- **日文按 `tokens` 渲染**（索引 schema v3）：`text` 直接追加、`ruby` = 主词 + よみ（reading 以主词
  屏幕宽度居中、画在主词上方）、`line` = **硬换行**——⛔ 不再 `japanese.join("")`（那会丢 `融合` /
  `ディル＝リフィーナ` / `三神戦争` 这类主词）。`japanese` / `furigana` 仍留在 group 里（兼容 / deprecated）。
  ★ **逐原子定位**：每个字 / 每个 ruby 主词一次 `draw.text`（⛔ 不拼 run）：run 内的推进由字体 advance
  决定，而折行与 bbox 用固定量度算 ⇒ 半角混排时"算出来的 x"会与"画出来的 x"漂开。逐字画 = 两边同一份坐标。
- **缺 / 坏索引**（`ctx.patch.available === false`）：`log.warn` 一次、**不装订阅**、不画、不崩。
  空 `tokens`（该页只有 site、没有字面量）⇒ 不画，不是索引坏。
- **未做**：backlog / 读档重放兜底、人名/说话人（不在三条指令里）、系统日文字体 fallback；
  行距不追引擎（真机实测 46 px、来源未证；行高用叠层自己的 `fontSize + LINE_GAP + rubySize + RUBY_GAP`）。

### `settings.schema`：插件自报的设置表（D1，2026-11-25；C1a 起声明式）

- **谁写**：插件在 **module 顶层** `registerPlugin({ settings })` 声明
  `{ domain, owner?, title, live: "frame"|"run"|"restart", entries }`；宿主 `PluginHost::syncSettingsSchema()`
  在 `initFromFiles`（装载）**之后**、`startAll` 之前归一并写进**保留域** `settings.schema` 的 key = `domain`
  （`owner` = 插件名，可选；缺省 = 设置页只画旧 `<title>`）。⛔ **不调 `start`** —— schema 与插件业务是否
  成功启动无关。旧 JS 写侧 `registerSettings` 已删除（C1a，2026-12-03）。形状：
  `{"version":1,"domains":{"settings.schema":{"field.point-visible":{"owner":"field-point-visible","title":"FIELD points","live":"run","entries":{...}}}}}`
  每项 = `{type:"bool"|"number", label, default?, min?, max?, step?}`。
- **谁读**：`scripts/ui/settings-page.js`（经典回退 HUD 的 `host.config`；`h.config === undefined`
  ⇒ 页面不打开）。它每帧**只读 schema 域**，每个可见项用 `get(key, default)`；⛔ 不缓存值。
- ★ **归一只有宿主机一份**：spec 级 required（`domain` 非空 string / `title` string / `entries` 对象且非数组）
  失败 ⇒ 丢**整条声明**；entry 级 required（`type ∈ bool|number`、`label` string）失败 ⇒ 丢**该条目**；
  optional（`owner` / `live` / `default` / `min` / `max` / `step`）失败 ⇒ 丢**该字段**。一律只加一行
  warning、**不**让装载失败；唯一失败面 = `settings` 本身不是对象（点名插件与 `settings`）。
- ★ **先比、相同不写**：比较按"已知字段 + 存在性"（`owner` 参与；`default` 缺失 ≠ `null`；entries 顺序无关；
  未知字段忽略）⇒ 第二次 sync 不产生写盘。`set` 失败（超上限 / 只读）**只落一行 stderr warn**；
  **没有 appdata ⇒ 静默**（install 档是常态）—— ⛔ 不许把 sync 写成启动失败面。
- ★ `settings.schema` 是**机器写的**：用户可以不管它，⛔ 不要手写进配置当"开关"（真值仍在各插件
  自己的域里）。**陈旧 schema**（上一个进程写的）无法从 JS 侧区分 ⇒ 页面标题下固定写
  `live: 正在运行的插件当拍生效；其余为预配置`；`live` 只是插件自报，⛔ 不当判据。
- ★ **live = 读点**：`live:"frame"|"run"` 只在消费者**自己的读点重读**时才成立（`field.point-visible`
  的 `on`/`diag` 每次 fire 重读；`types` 不在 schema 里 ⇒ 只读一次）。`live:"restart"` = 预配置。
- ★ 与页面**同进程**才有热改：`--plugin hud --plugin field-point-visible`（HUD 与 Run 插件
  同进程、同一份 store）。跨进程（hud 写、另一个 run 进程读）改完要重启。
- 新增一条可配置项：**先**在 owner 的 `SETTINGS_SPEC.entries` 里登记（= `registerPlugin({ settings })`
  的声明，页面据此画控件），**再**在消费者读点用 `lib/settings.ts` 的
  `settingDefault(SETTINGS_SPEC, key, …)` 取缺省 —— 只登记不读 = 假开关，只读不登记 = 页面上改不到。
  ⛔ **不要手抄 `default` 字面量**（读点再写一份 fallback 就是第二份真源，会静默漂：页面显示 10、
  插件按 5 跑）。

- 域自动创建、不注册、可共享；域 id = `^[A-Za-z0-9._-]{1,64}$`；域 id 与 key 都拒
  `__proto__` / `prototype` / `constructor`。未知顶层键 / 未知域内键**保留**（前向兼容）。
- 新增内建插件要在这里登记它的域（域 id / key / owner）——**消费者只有配置里的域名字符串**，
  没有这张表就只能靠读源码。

## 示例

`examples/` 下的 `.ts` 是 **v2 API 的参考插件**（一个文件一个教学点）。它们**不参与构建**，
但在 `pnpm typecheck` 的最后一档（`tsc -p …/plugins/examples/tsconfig.json`，flags 比 base 更严：
`noUncheckedIndexedAccess` / `exactOptionalPropertyTypes` / `erasableSyntaxOnly`），并且由 CTest
`quickts` 的 `ts-examples-compile` 逐个编译（要求 `import type` 整条擦掉、零 module request）。
改动 API 时单独跑这几条：

```bash
pnpm typecheck
node_modules/.bin/tsc -p apps/emulator-lift/scripts/plugins/examples/tsconfig.json
ctest --test-dir apps/emulator-lift/out -R 'quickts' --output-on-failure
```

| 文件 | 演示什么（v2） |
|---|---|
| `concurrent.ts` | 一个 Run 里多个 `ctx.once` + `Promise.race` / `Promise.all`（不新开 Run） |
| `dispatch.ts` | **没有 dispatch**：dispatch 属控制层；子流程用 `ctx.task` 组合、停用 `ctx.off` |
| `global-edit.ts` | `ctx.at` + `tick.edit.global.set`（立即持久写；读旧值走 `ctx.read`） |
| `hud-at-pos.ts` | tick 只改模块数据；`render(rctx)` 读数据 + `rctx.ui` / `rctx.draw`（tick 不碰 UI） |
| `keep-others.ts` | 多条 `ctx.at` 订阅 + 选择性 `ctx.off`（没有 armed 集合替换） |
| `load-save.ts` | `ctx.task` + 顺序 `await ctx.once(...)` + `tick.input.click` + task settle 收口 |
| `maxfires.ts` | `ctx.at` + 自己计数 + 到量 `ctx.off`（没有 maxFires） |
| `rearm.ts` | `ctx.off` + 新 `ctx.at`（新订阅）；v2 没有 Once / Reenter mode |
| `timeout.ts` | `ctx.once(where, { timeoutMs })` + `try/catch`；timeout = 失败截止（catch 里只能 log） |

- ★ **`start` 返回 Trigger 集合 / `onTrigger` 那一层已删除**：`start(ctx)` 返回 `void`，只做
  `ctx.at` / `ctx.once` / `ctx.task` 的注册；组合用 task、切换 Run 由控制层做。返回非 `undefined`
  或出现 `onTrigger` / `initialState` ⇒ 装载失败（⛔ 不静默忽略）。
- 示例只依赖 `plugin.d.ts` 的类型，不需要运行时 shim。
- ★ `script` 名是 **marker 文件名（含 `.BIN`）**、宿主**精确相等** ⇒ 示例里的 `"TITLE.BIN"` 等仍是
  **占位**，照抄进真插件要换成真实脚本名；`pos` 真实值从 1 开始、区间必须 `lo < hi`。
- 示例里的 0 坐标 / 0 区间 / 空颜色串同样是占位：运行期会被形状校验拒（`pos_zero` / `lo >= hi`），
  这是有意的 —— 示例只证明「只看 `plugin.d.ts` 能写出 v2 插件」。
