# 「特殊启动插件导出配置 schema」——可行性与成本（2026-12-02）

> ★ 本文件是**设计评估**：结论 = **不做"特殊启动"，改把 schema 声明式化到 `registerPlugin({ settings })`**。
> 关联：`docs/03-emulator/settings-model.md`（设置模型与三道墙）· `docs/03-emulator/release-packaging.md` §4（配置界面）。

只读评估（未构建 / 未跑 ctest / 未改进库文件）。行号 = 本次读到的那一版。
**结论先行**：设想能跑通，但「跑一次 `start` 收 schema」是把成本放在最贵的三处。真正便宜的落点是
**把 schema 从 `start` 挪到 module 顶层的 `registerPlugin({settings})`**（下称**方案 5**）：宿主在装载期
（`initFromFiles`，**不调 `start`**）就拿到，`settings-model.md` 的「三道墙」同时消失；插件侧净改动 ≈ 0 行。
「describe 模式」（方案 2）只在 **`registerPlugin` 契约不许加成员**时才是次选。

底座读数：`registerSettings` 生产调用 **1 处**（`field-point-visible.ts:393`，2 个 bool）；产物插件 **7 个**
（根 2：`field-point-visible` / `adv-jp-hover`；`routes/` 5），外加内置 `settings.ts`（`start` 空实现）；
读 `ctx.config` 的 3 个（`field-point-visible` / `adv-jp-hover` / `routes/load-save`；与 `settings-model.md:54` 一致）。
`registerPlugin` 的成员检查在 `script_quickjs.cpp:4983-5034`（`start`/`render` 之外**不拒绝未知成员**，加 `settings` 是加法）。

## ① 五方案对比

| # | 方案 | 宿主改动（估） | 插件改动（7 产物 / 内置） | 能否**不跑业务** | 陈旧风险 | 依赖 appdata | 安全面 |
|---|---|---|---|---|---|---|---|
| 1 | 静态 `plugin.json` | ~120–160 行 C++（读+枚举+坏件报错） | 每插件 1 份 JSON（`field-point-visible` ~12 行） | ✅ 零执行 | ❌ **结构性漂移**：无任何机制比对 JSON 与 `intSetting` 的 key/default，坏 = 静默假 UI | ❌ 无 | ✅ 不执行 JS |
| 2 | describe 模式（跑 `start`） | ~200–280 行（早分支 + describe 宿主 + 收集 + 超时）**+ `Impl` 里一个模式位** | +2~4 行 × 1（其余 6 个无 schema，白跑） | ⚠ 只能拒绝**能力**，不能保证**只收 schema**（见下） | ✅ 每次现算 | ✅ 可用内存态桥绕开 | ❌ 在无 guest 下执行 `start`：新执行点，需新预算 |
| 3 | 构建期提取（node 跑模块） | 新工具 ~200–300 行 + 打包钩子 + 读侧 ~60 | 0（但需同样的早退/捕获约定） | ✅ 运行期零执行（打包机上有执行） | ⚠ 快照；用户后放的插件永远无 schema（可响亮报"未描述"） | ✅ 无 | ⚠ 引入 **node≠QJS** 第二运行时（`.ts` 靠 node 24 剥类型） |
| 4 | 运行期 describe + 缓存 `<exeDir>/plugins/schema.json` | = 2 + 缓存读写/校验 ~80–120 | 同 2 | 同 2 | ❌ 需 sha/mtime 失效；只读介质写不进 | ✅ 不写 appdata | 同 2 |
| 5 | **声明式 `registerPlugin({settings})`** | ~150–220 行（收集器 + 归一 + 序列化 + `facets` 透传 + 早装载/转储；另 ~15 行宿主写 `settings.schema`） | **净 ≈0**：把 `:393-402` 的 10 行从 `start` 移到 `plugin` 对象 | ✅ **结构上不可能跑**：`start` 根本不被调用 | ✅ schema 随源码走，**没有第二份** | ✅ 不需要（值才需要） | ⚠ 只用既有 module 求值面（今天每次启动已有），但**该面今天没有预算**（见 ③） |

**为什么方案 2 的「结构化保证」做不到**（这是本评估的关键）：
- `field-point-visible` 的 `start` 顺序是「不变量检查 → 读 config → `registerSettings` → `syncGate`(`ctx.at`) → `ctx.at` → log」
  （`:386-413`）。宿主能拒的是 `at/once/task`（`runSideAllowed` 判 `impl->in_run_entry`，`script_quickjs.cpp:2066-2067`
  —— 它**不看** `host->inCallback()`），于是 `start` 在 schema 写完之后 **throw**。宿主只能二选一：
  把「写完 schema 再抛」当成功（语义浑）或整个插件报错（对一个完全正常的插件误报）。**收集是否成功取决于插件内部语句顺序**。
- 要在 `Impl` 里加「describe 时不进 run entry」＝在 6800 行的最敏感 TU 里给 `start` 造第二套语义；而 `routes/load-save`
  的 `start` 会先 `validateLoadSave` 再 `ctx.task`（`:103-104`）——describe 下照样执行真校验与真 async 头段。
- ⇒ 结论：**「只收 schema」只能是结构性的（schema 不在 `start` 里），不能靠插件作者自觉 `return`**。

方案 1/4 的取舍：1 唯一的好处是零执行（若将来支持用户插件，这点值钱），代价是两份真源且**静默**漂移，直接踩
「⛔ 不许静默显示旧 UI」。4 的前提是"describe 很贵"——它不是（装载是 ms 级，`module_load_us` 已有人读），
所以 4 = 2 的成本 + 一个缓存失效面 + 只读介质失败面，收益 ≈ 0。

## ② 推荐 + 次选 + 对 `settings-model.md` 的影响

**推荐：方案 5**（`registerPlugin({name, start, render, settings})`，`settings` 形状 = 今天 `SettingsSpec`）。
- 插件侧只改 `field-point-visible`：把 `:393-402` 那 10 行移进 `plugin` 对象（净 0 行），`start` 里删掉调用。
- 归一化**只留一份**：把 `lib/settings.ts` 的 `buildSchema:372` / `sameEntry:405` 搬成宿主 C++（~60 行，`/W4 /WX` 下逐字段白名单不变），
  JS 侧 `registerSettings` 退役。★ 今天**没有 test / mutation 条目**钉这段 JS（`rg` 0 命中）⇒ 搬运便宜，但**必须**同时删掉，
  否则就是 Q4 说的"两份判据"。
- overlay 设置页（`scripts/ui/settings-page.js` 读 `settings.schema`）**不动**：宿主在 `initFromFiles` 之后、`startAll` 之前
  把声明写进该保留域（~15 行，此时 `attachConfig` 已完成，`aot_main.cpp:1289` 早于 `:1400`）。
- 「插件管理进配置界面」的**真前置**不是 schema，而是**枚举**：`plugin_search.cpp:202-217` 只按 `id|path` 解析，没有目录枚举；
  发行包里也不存在插件清单 ⇒ 要新增"这份发行带哪些插件"的真源（打包生成的 `plugins/index.json` 优于扫目录，理由见 ④-1）。

**次选：方案 2**，仅当 `registerPlugin` 不许加成员。那就必须接受三件事：`Impl` 加模式位；**永久**的插件早退约定；
"schema 缺失"与"describe 失败"在 UI 上必须分开显示（否则又是静默空 UI）。
**方案 3 不是独立方案，而是方案 5 的可选打包层**：`--plugin-describe` 在打包机上跑一遍、把**同一份声明**写成
`resources/plugins/schema.json`，发行期零执行。只有 5 落地后它才便宜（否则它要自己实现一个假 RunCtx）。
**方案 1、4 不推荐。**

**对 v1 / v1.5 分档的影响：分档不动，动的是一条前提与两段论证。**
- v1（`amayui.json` 静态宿主 schema + 原生界面只画静态可知项）**不变**：插件段仍属 v1.5。`release-packaging.md:136` 的
  "可见项 > 12 换 ImGui" 判据也不变（v1 仍是 7 键）。
- v1.5 的**阻塞项变了**：`settings-model.md:40-44` 的三道墙 → 墙 1（时序）/墙 2（appdata 循环）**对 schema 消失**
  （装载期就有，不需要 appdata）；墙 3（install 档没有 `plugin-config.json`）**只影响"值"**。⇒ 插件设置进原生界面的
  唯一前置收敛为 **§7-8 的 appdata 缺省裁决**（没有可写落点 ⇒ 能显示、不能存）。该文档 §②Q3 与 §④ 需要按此重写一句；
  §③ v1.5 行里"读 appdata 下 plugin-config.json；缺失写一行说明"**照旧**，但要能区分「插件没声明」与「值文件不存在」两种缺失。
- schema 版本：沿用 `settings-model.md:72` 的信封（`version:1`，加字段是加法），**不**引入第二套版本号。

## ③ 关键协议草案

**调用形状**（推荐进程内，CLI 只是同一实现的壳）：
```
struct PluginDescribe {            // 语言无关，放 ui/plugin.h
  std::string name, entry, source_sha256;
  std::string settings_json;       // 归一后的 {title,live,entries}；空串 = 该插件没有设置声明
};
// 已有入口就够：initFromFiles(paths, params, host_ops, &err, exe_dir) → script->facets()
```
- 装载点：**上提到配置界面之前**（`aot_main.cpp:913-990` 的解析已在 GPU bring-up 前；`:1252` 那次装配整体前移即可）。
  `initFromFiles` 只依赖 文件+`exe_dir`+`LIFT_PLUGIN_DIR`；`attachMemory` / `attachConfig` / `startAll` 仍在原位。
  ⇒ 同一次装载既供界面读 schema、又供后面的 run 用，**不重复求值**，也没有"describe 完再装一次"的时序岔口。
- `t.*` / `ctx.*`：方案 5 下**根本不建 RunCtx**（不调 `start`）⇒「describe 期不给 `t.at`/`t.task`」从"运行期拒绝"变成"不存在"。
  沙箱仍是既有 QJS 上下文（无 fs / 网络 / `JSON`·`Date`·`RegExp` 的裁剪面）⇒ 不需要为 describe 另做沙箱。
- 边角：`registerPlugin` 今天要求 `start`/`render` 至少一个（`:5031`）⇒ 只声明 `settings` 的插件仍得带一个空 `start`；
  要么接受，要么把这条约束放宽成"三者至少一个"。
- schema 落点：**不落盘**（进程内结构体）。真要跨进程/跨版本，才写 `<exeDir>/resources/plugins/schema.json`
  （随包资源 = 只读介质也读得到；目标目录不可写时**不缓存、不降级成旧文件**，下次照旧现算）。
  ⛔ 不写 appdata（那是界面要配的东西）；⛔ `system` 档也不依赖 appdata。
- 失败 / 超时 / 版本：
  - 每插件独立 try；`settings` 缺省 = **合法**（该插件没有设置项），与"描述失败"**在 UI 上分开显示**。
  - module 求值今天**没有预算**（`evalPluginModule:6663` 只 `JS_EvalFunction`，`op_limit`/`cpu_deadline` 均为 0，
    `interruptHandler:498` 等于只有 deadline=0）⇒ 一个顶层死循环会**卡死在界面之前**。描述期必须 armed
    `op_limit` + 一个墙钟上限（~30 行，`makeQuickJsPlugin` 里装、`finally` 里清）；超时 ⇒ 该插件一行
    `describe 失败（<file>:<line>: interrupted）`，其余插件照常。
  - 版本：`source_sha256` = 该插件 entry + 它 import 到的全部 module 文本（`module_sources` 里已有全部文本）的哈希，
    只做**诊断/缓存键**；进程内现算时不存在"版本不一致"这种状态。
  - 坏声明（`entries` 里未知 `type`、`label` 非串）⇒ 该条目丢弃并**响亮**报一条（沿用 `buildSchema` 的丢法，
    但把"丢了什么"打出来；今天的静默丢弃是 Q1 的坑）。

## ④ 待核

1. **插件枚举**：发行包怎么知道"带哪些插件"？（扫 `<exeDir>/scripts/plugins/*.ts` ＝ 从用户可写目录自动执行 JS，
   与今天"`--plugin` 显式逐次 opt-in"是不同的信任模型。）打包生成 `index.json` 更稳，但要定"用户能不能加插件"。
2. §7-8 appdata 缺省仍未裁决 ⇒ 决定 v1.5 是"可显示可编辑"还是"可显示不可存"。
3. 加 `registerPlugin.settings` 是**契约加法**：`plugin.d.ts`、`scripts/plugins/README.md:112`、
   `plugin-runtime.md` §4.6 与 `tools/test/core-shape.test.mjs` 的成员表要同步；`facets()` 的聚合初始化
   （`script_quickjs.cpp:6299`）要改具名构造。
4. module 求值预算加在哪一层、以及它是否也罩正常 `--plugin` 启动（首启多一个上限；`module_load_us` 已有读数面）。
5. `settings.ts#registerSettings` 删还是留：留 = 两真源（Q4 的漂移），建议删；需确认没有外部用户插件依赖它。
6. 声明里的 `default` 与代码 `intSetting(..., fallback)` 仍是两份（`settings-model.md` Q2-③ 的老 bug）——方案 5 不修它，
   但它是"界面显示 10、实际 5"的唯一剩余来源。
