# 运行期游戏数据查询（`lib/gamedata.ts` + `routes/gamedata-query.ts`）

> 插件库 `apps/emulator-lift/scripts/plugins/lib/gamedata.ts` 提供**游戏运行中按 id 查游戏数据**
> （读全局字符串池）；`routes/gamedata-query.ts` 是一个**测试驱动**（读档到 FIELD → 逐条查 →
> 日志 + 窗口档面板 → `ctx.exit(0)`），⛔ 不是发行插件。
> 本文只写口径 / 命令 / 局限；**读数**见文末「运行读数」（跑完补，⛔ 不预填）。
> 设计口径（用户 2026-12-05）：`.tmp/gamedata-query/design-v2.md`。

## 口径

### 1. 要查的是「启动期加载的纯数据」

item / building / unit / skill 的名字由启动期的 `*INIT` 脚本（`INIT2.txt` 调 PLINIT / ITINIT / SKINIT …）
一次性写进 guest 的**全局字符串池**，之后**不覆写** ⇒ 读一次就够，不存在"中途变化"要追。
⇒ 查询库不缓存、不订阅、不轮询：每次 `lookup` 现读一次池。

### 2. 只按 **id** 查（不做名称反查）

游戏内检索几乎一定从**索引（id）**出发（插件侧也还没有输入框）⇒ 本库只有
`lookup(ctx, kind, id)`，**没有** `findByName` / `list`。名称反查、字符映射都不在本轮
（见「局限」：日 ↔ 中不是双射）。

### 3. 不做字符映射；`name` 是引擎文本，字形交给宿主主 face

- 池里存的是 **CP932 码位**（汉化安装里是"被映射成日文写法"的占位文本，例如 `青銅導鍵`）；
  **显示字形**由**字体**决定，不是另一个字符串。
- ⇒ `lookup` 返回的 `name` 就是**池里的引擎文本**；**不存在** `display` 字段，也**没有**映射表。
- 要"看到简体"就**用宿主主 face 画**：插件侧 `draw.text(..., { font: "host" })`
  （= Amayui CN，与 GDI / 游戏文本同一份）。
  - ⛔ 不要用 `font: "std"`（宿主标准 face，`--std-font`；那是 UI / 插件的另一份字体，字形不对）。
  - ⛔ 也不要在插件里自带映射表：日 ↔ 中不是双射，映射会混淆（用户口径）。
- 本仓库不再生成"简体 → BIN 文本"的派生表（v1 的 `gamedata-subs.ts` / `tools/gamedata.mjs` 已删除）。

### 4. id 公式与边界

- 每一类：**`rawId = base + id`**，id **从 1 开始**；`rawId` 就是全局字符串池下标
  （脚本里 `operand(type 5, raw)` 的那个 raw，见 `data/spec/chapters/40-pools.md`）。
- `base` / `hardMax` 的**唯一真源**是 `lib/gamedata.ts` 的 `KIND_INFO`（头注里逐数写了出处）。
  本文不复述数值 —— 复制一份就会漂。
- `lookup` 的"没命中"（⇒ `undefined`，不是 throw）：id 非整数 / 不在 `1..hardMax`、
  读到**空串**（未设置的槽）、或 **building** 的串以 `【` 开头（id 302..587 是 `【配置】…` / `【特殊】…`
  标签，不是设施名）。
- 读池失败（记录头坏 / 池下标越界）**原样向上抛** `TypeError`（消息里带 `code=bad_record` /
  `id_out_of_range` 等）—— ⛔ 不吞成空串，否则"池没装好"会伪装成"这一格没有名字"。

### 5. 读链

`ctx.read.global.get("string", rawId)`（宿主负责 28 B `std::string` 记录解包 + CP932 解码；
`EngineRead` 合同 = **同步、无暂停**）。插件侧不做字符串解析，也不写池。

## 怎么跑（测试驱动）

前置：私有 `--appdata`，按 `saves/README.md` 把存档复制进它下面的
`Local/Eushully/天結いキャッスルマイスター/SAVE/`（⛔ 不要直接用 `saves/` 当 appdata）。

```bash
cd apps/emulator-lift
# ★ 可执行名以构建树为准（当前产品臂是 `amayui-cli`；旧构建里可能还是 `emulator-lift-aot.exe`）。
./out/amayui-cli --game-dir ../../links/install --appdata <私有 appdata> \
  --present headless --skip-logo --audio off --time-limit 180 --log-level info \
  --plugin gamedata-query \
  --plugin-param '{"save":{"slot":10},"gamedata":{"queries":["item:1","item:2","item:10","building:1","unit:1","skill:1","skill:2","skill:10"]}}'
```

- `--plugin gamedata-query` 按 id 解析到 `routes/gamedata-query.ts`；也可以写成相对路径
  `--plugin scripts/plugins/routes/gamedata-query.ts`。
- 配置域：`save.slot`（number）+ `gamedata.queries`（`string[]` 或逗号串；≤20 条，宿主日志 100 行上限）。
  `--plugin-param` 的外层必须是**域**（直接写 `{"queries":[…]}` ⇒ 解析期 exit 2）。
- 查询语法只有一种：**`"<kind>:<id>"`**（`kind ∈ item | building | unit | skill`；按 kind 前缀之后的
  第一个 `:` 切）。`"<kind>@<name>"` 已删除（v1 的名称反查不再支持）。
- 判据（headless）：stderr 有 `load-save: reached FIELD.BIN (slot …)`；stdout **每条查询一行**
  `gamedata: <kind> id=<id> raw=0x<raw> name="<引擎文本>"`（未命中 `=> (none)`）；
  出现 `gamedata: done queries=N misses=M` 即可（其后还有一行"面板只画在窗口档…"的 render 说明，
  **不是末行**）；停因 `plugin-exit`、宿主 exit 0。
- **headless 不会调 `render`**（宿主 headless 分支：`src/entry/run_app.cpp`，搜 `headless`；
  行号随编辑漂）⇒ **日志是 headless 判据**。视觉验收要么 `--present window`（人看面板），
  要么以既有 `plugin-overlay` 用例 + 代码审阅为准（本路由不新增 CTest）。

## 渲染（窗口档的完备性）

- `render(rctx)` 把查询结果画成一个面板：半透明黑底 + `rctx.draw.text(..., { font: "host" })`
  逐行画 `kind id  引擎文本`；标题 `gamedata-query · slot N`。
- 为什么**必须** `font: "host"`：引擎文本是码位（日文写法），只有 Amayui CN 这份 face 的 cmap
  会把它们落成简体字形 —— 这就是"玩家看到的字"。用 `"std"` 会画成另一套字（字形不对）。
- 任务侧在查完之后**先存模块状态再等**：`await t.delay(PANEL_HOLD_MS)` 期间窗口档能看见面板，
  然后 `ctx.exit(0)`；headless 也走这段墙钟（不影响日志判据）。
- 面板状态是**模块级**的：没查完（`null`）⇒ render 直接返回，不画空面板。

## 局限

- **只按 id**：没有名称反查 / 输入框 / 模糊匹配；名称不参与搜索。
- **不做字符映射 / 没有 `display`**：`name` 就是引擎码位文本。将来若要"日/中对照 + 宿主接线"，
  那是另一条数据通道（本轮明确不做）。
- **只覆盖 4 类**：item / building / unit / skill。地图 / 地点名、skill 的简述 / 题头 / 详述、
  unit 副标题、配方 / 掉落 / 训练 / 地图内单位**都不在本库**（它们的 raw 公式与 id 区间见
  `.tmp/gamedata-query/survey-old.md` §2 / §3；那些需要额外的行切分与"驻留性"前提）。
- **`$N$` 加装包不做覆盖顺序**：base 与 `$1$..$5$`（AP01–05）共用同一池空间；本库按 id 读池，
  同一个 `raw` 谁最后写入就读到谁 —— 当前语料实测同址冲突为 0，但**没有规则保证**。
  另外加装包的名字只在**该包已激活**（`AUTORUN` 跑过）时才在池里。
- **读的是"当前池"**：`*INIT` 没执行 / 包没激活的条目就没有（不是"离线全量表"）。
- **headless 无渲染**：见上；视觉验收要窗口档或既有 overlay 用例。
- **只读**：`string` 池的写（记录级 assign / 扩容）不在本库，也不在插件 API 里；控制面 `string` 同样不支持。
- 一次 run 最多 20 条查询（日志 100 行上限）。

## 怎么查（判据 / 自描述）

```bash
# 类别基址 / 上界（唯一真源；含逐数出处）
rg -n 'KIND_INFO' -A 8 apps/emulator-lift/scripts/plugins/lib/gamedata.ts

# 查询库 / 路由的现状（类型面）
pnpm typecheck

# 插件布局 / 域表 / 测试驱动清单
rg -n 'gamedata' apps/emulator-lift/scripts/plugins/README.md
```

守卫：`tools/test/script-map.test.mjs` 只放行 `lib/gamedata.ts` 里的类别基址（`HEX_ALLOWED`），
别处再写裸 `0x…` ⇒ 红。

## 运行读数

> 读数不是断言（进文档不进 test）；换安装 / 换存档 / 换加装包都会变。

### 2026-12-05 · win32 · RelWithDebInfo · headless

- 构建：`cmake --preset windows-x64 && cmake --build --preset windows-x64` ⇒ 493/493、412 s（`out/` 因改名 stale）。
- 存档：`saves/SAVE10.DAT` 复制进私有 `--appdata` 的嵌套 SAVE 目录（`saves/README.md`）。
- 命令：`amayui-cli --game-dir links/install --appdata <私有> --present headless --skip-logo --audio off
  --time-limit 180 --plugin gamedata-query --plugin-param '{"save":{"slot":10},"gamedata":{"queries":[…14 条…]}}'`
- 读数：exit 0；stderr `load-save: reached FIELD.BIN (slot 10)`；stdout `stop      : plugin-exit`；
  `gamedata: done queries=14 misses=3`（`skill:10` 空槽 / `building:302` 是 `【` 标签 / `item:5000` 越界）。
- 14 条 `name` 与 `dist/install` 反汇编**逐字**一致，例：
  `item id=1 raw=0x18e41 name="青銅導鍵"` · `building id=1 raw=0x1f5bb name="阿瓦羅的工房"` ·
  `unit id=2 raw=0x17ab8 name="菲丞"` · `skill id=2 raw=0x1d4f6 name="鉄壁"`。
- 同一批查询的窗口档（`--present window`）抓屏见 `.tmp/gamedata-query/run2/panel.png`：
  `青銅導鍵` 显示为 `青铜导键`、`阿瓦羅`→`阿瓦罗`、`菲丞`→`菲亚`、`鉄壁`→`铁壁` ⇒ `font:"host"` 生效。
- 具名回归：`lift-control-globals`（215 checks）· `plugin-runtime` · `quickts`（172 checks / 16 个 `.ts`）全绿。

### 一条装载期坑（2026-12-05 实测）

- 宿主沙箱用 `JS_NewContextRaw`，**没有 `RegExp`**：插件里写正则字面量会在**装载期** `exit 2`
  （`RegExp are not supported`）。`quickts` 用完整 context + `COMPILE_ONLY` ⇒ 绿着漏掉这条
  （已在 `scripts/plugins/README.md` 的"不支持"清单写明）。
- 排查顺序：先看进程 exit code 与 `--plugin 装载失败` 行；`gamedata:` 一行都没有 ⇒ 先怀疑装载期，而不是读链。
