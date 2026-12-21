# AGENTS.md — 环境与权限须知

> ★ 本文件只保留两条工作线：**§12 一 · lift 线**（`apps/emulator-lift`：执行 `AGE.EXE` 原机器码的模拟器 ——
> 当前唯一在推进的实现）与 **§13 二 · 翻译线**（汉化；后续会用）。
>
> ★ **其余内容已剥离到 `docs/00-origin/agents-archive.md`**：spec 层（已冻结）· shape 层 · 语料与格式工具 ·
> 知识台账与 DB 口径 · TS / pnpm workspace 的实施细节 · 已废弃的模拟器实现 · 旧仓盘点。
> ⛔ 那份**不是执行指令**，只是"将来重启时不必重写"的存档。
>
> ★ **章节号冻结**：本仓有 200+ 处 `AGENTS.md §N` 的引用（`src/`、`tools/`、`docs/`、`data/requirements/`）。
> 被剥离的节**只留标题 + 指针**，所以 `§N` 仍然解析得到；新增内容一律**接在末尾**（§12、§13…），
> ⛔ **不要重排既有编号**。
>
> ★ **规则只有可执行才算规则**：每条纪律要么落在 `.gitattributes` / `.gitignore` / `pnpm` 脚本里，
> 要么落在 `tools/` 的守卫里。写成散文的 `policy: "..."` 机器执行不了、agent 也不会去读 —— 那是伪装成数据的文档。
>
> ★ **两个工作树（2026-11-17 起 · 仅 win32 设备）**：`E:\Projects\amayui-re` = `main`（控制层**真相**）·
> `E:\Projects\amayui-re-dev` = `dev`（**代码 / 工具**）。提交、合并、谁改哪条路径、执行器（`.githooks`）、
> 以及"mac 上没有 worktree 这回事" —— 全在 **§14**。

---

## 0. 三条最常被踩的

1. **旧仓 `E:\Games\Eushully\天結` 是只读来源**：不改、不删、不移动它任何东西（可读、可 `git status` 证明未变）。
2. **提交按 §14 的口径**：可以 `git add` / `git commit` / 撤回暂存，但 ⛔ 已提交的历史**不许改写**
   （`reset --hard` / `rebase` / `--force`），合并一律 `git merge`（不 squash）；
   ⛔ **真相件（需求单 / `AGENTS.md` / `corpus/**`）只在 `main` 改** —— 代码与资料**两边都能改**（§14）。
3. **不要凭记忆写游戏 / 引擎语义结论**（字段含义、函数用途、opcode 语义、脚本角色…）：那些属于**待重建的知识层**，
   必须绑可再校验的观察（锚点锚 **EA**，不锚语料行号）之后才准登记。

## 1. 五条硬纪律（存储）

1. 仓库**不得跟踪**任何 `*.sqlite` / `*.sqlite3` / `*.db`（二进制库无法合并，提交即"你覆盖我"）。
2. 需要入库的大二进制 / 只读语料**一律走 LFS**（规则已落在 `.gitattributes`）。
3. DB 永远可删（一条命令从 git 文本真源确定性重建）。
4. 台账真源是 append-only 文本日志。
5. **原始语料逐字节忠实**：任何"解析友好化"只能是派生的内存视图，**不得落回语料文件**。
   ★ 铁证（为什么）：旧仓 `sanitize_symbols.py` 把同一份语料从 `::` 4754 / `this` 36753 改成只剩 3 / 1
   ⇒ 据此得出的字符串层结论全不可信。

★ 第 1–4 条的正文与"为什么" → `docs/00-origin/agents-archive.md` §1（当前工作线只需第 1、2、5 条在场）。

## 2. 跨平台六条 —— 其中第 4/5/6 条**不是**限制

| # | 项 | 怎么做 |
|---|---|---|
| 1 | 换行 | `.gitattributes` 首行 `* text=auto eol=lf`；二进制 / LFS 加 `-text`。**不要**依赖 `core.autocrlf` |
| 2 | 生成物 | 生成视图与 DB 全部写进 `.gitignore`（两台机器各自重建时不许互相打架） |
| 3 | 大小写 | 保持**零大小写冲突**（win/mac 不敏感、Linux CI 敏感）。加文件前顺带确认路径大小写唯一 |
| 4 | 符号链接 | **可以用**：外部素材就用它引用（如旧仓 `raw/`）。只要**不 track** |
| 5 | LFS | **直接用**：大二进制走 LFS；两台机器都 `git lfs install`（**先** `git config core.hooksPath .githooks`，LFS 生成的钩子**不入库**，见 §14.7）。**不要**为"不支持 LFS"设计降级 |
| 6 | 非 ASCII 路径 | **可以用**：中 / 日文件名照旧。**不要**为了"怕出问题"改名，也不要把符号链接改造成配置索引 |

★ **开发平台优先级**（用户口径）：**win32 优先**；macOS 侧只做**兼容性验证**、不阻塞任何一轮。
⇒ 为此付出的唯一代价是"纯文本依赖"（一切结论落在文本里，而不是某个平台专属的工具状态里）。

## 3. 语言与代码口径

**两条线的落地只有两种语言**：`apps/emulator-lift` 是 **C++/CMake（CTest）**；仓库工具与守卫是 **`.mjs`**（Node 直接跑，**无构建步骤**）。
★ 跨包引用走包名 `@amayui/x`（前提：消费者 `dependencies` 里写了它 + `pnpm install`）；⛔ 不用 `../../packages/...`。
★ 包管理**只用 pnpm**（`pnpm-workspace.yaml` 是真源）；⛔ 不混用 `npm install`（会生成 `package-lock.json`）。
★ `pnpm typecheck` 是 `tsc --noEmit`（**五条链 / 五份 tsconfig**：`packages/age-format` · `apps/emulator` 两份 ·
`apps/emulator-lift/scripts` 两份）。`apps/emulator` 留在门禁里只为发现"冻结件被无意改动"；
`apps/emulator-new` 已于 2026-11-25 移出 pnpm workspace（F2：pixi / electron 只服务它）⇒ 它的三份 tsconfig
不再进 typecheck，冻结告警只剩 `pnpm test` 的冻结清单（`tools/test-frozen.json`）与 `data/spec` 的 evidence 锚。
★ 为什么 TS 只在 `apps/emulator` / `apps/emulator-new` / `apps/workbench` / `packages/age-format`、
为什么 `age-format` 的源码是 `.mts` 一份真源、为什么 `core` 是 `"types": []`、
为什么 store 落在仓库内、junction 与提权的关系 —— 全文 → `docs/00-origin/agents-archive.md` §3。

## 4. 搜索约定

* 用 `rg`（ripgrep）搜内容，用 `glob` 类工具搜路径。
* **不要** `grep -r` / `Get-ChildItem -Recurse | Select-String`：慢、会爬进 `node_modules` 与 `.staging/`。
* 搜素材时记住 `corpus/disasm/files/`（解压产物）与 `.staging/` 是**本地临时区**，不入 git、不要在其中写结论。

## 5. 怎么跑（两条线共用的命令面）

```bash
pnpm tools                      # ★ 先看这个：域地图（域 → 数据 → 读写 → 操作）
pnpm tools requirements plan    # ★ 进度真源：还要做什么、到哪一步
pnpm tools requirements validate # 需求台账守卫（红 = 退出码 1）
pnpm test                       # 合同档（默认只跑 @env pure）
pnpm verify                     # 工具链档（台账 / 写路径 / 知识层）；也必须绿
pnpm test:list                  # 看分级集合与每个文件的声明（先看这个）
pnpm test:mutation              # ★ 守卫自检：改坏一处关键常量 ⇒ 确认对应守卫当场红
pnpm typecheck                  # tsc --noEmit，五条链
```

**lift 线的构建 / 测试 / 验收命令见 §12；翻译线的工具见 §13；CTest 的档位判据（注册位置）见 §12.4。**
★ 每个工具也都能**独立跑**（脱离 DSH / 脱离 pnpm）：`node tools/requirements.mjs --validate`。

### 5.1 环境口径：**win32 不用 `workspace-write`**（会话总是 `danger-full-access`）

★ **用户口径（2026-11-23）**：`workspace-write` 在 Windows 上引入的问题（受限令牌 / Low 完整性标签 /
junction 解析不到 / 命名管道 `spawn`·`pipe` EPERM）比它挡住的更多 ⇒ **不再为它设计、实现任何兼容工具**
（不提权插件、不做 ACL 沙箱 provider、不为"沙箱拒绝的那几步"开特权 op）。DSH 会话**总是用
`danger-full-access`**，文件与子进程按用户权限直接做。

⇒ 下面三条**退役**（保留只为解释老代码里的写法，⛔ 不要再据此加兼容层）：
① 捕获子进程输出改走文件描述符重定向（`tools/corpus.mjs` 的 `runCapture()` 仍是这个写法，但**不再必需**）；
② `--test-isolation=none`（仍可留，理由是更快；**不再是** EPERM 的处置）；
③ headless Chrome "要提权"（`tools/ui-bake.md` §5.1 的判据只对受限沙箱成立）。
★ 装依赖时 pnpm 建目录符号链接被拒、**静默降级成 junction** 是 **OS 权限**问题
（`SeCreateSymbolicLinkPrivilege` / 开发者模式），不是 DSH 沙箱问题 ⇒ 同样**不做插件去修**。

★ **历史遗留**：2026-11 之前被 DSH（≤ 0.2 的 ACL 沙箱）打过 **Low 完整性标签**的树仍在
（症状：从带标签的 exe 起的进程是 Low 完整性 ⇒ Locale Emulator 进程起来但窗口不建、游戏写存档被拒）。
一次性改回即可：`icacls <目标> /setintegritylevel Medium /T /C`；**不要**为它维护工具。
成因与实测见 `tools/release.md` §3.1。新产物不再打标签。

### 5.2 测试分级（判据写在文件首行的 pragma 里，**不建清单文件**）

每个 `*.test.mjs` 首行必须是：

```js
/** @env pure @kind gate @why 一句话说清"红了意味着什么" */                  // 省略 @suite = contract
/** @env pure @kind gate @suite toolchain @why 一句话说清"红了意味着什么" */   // 工具链档
```

`@env` ∈ `pure`（只读仓库内文本 / 纯函数，**`pnpm test` 只跑这档**）· `assets`（要 LFS 资产或游戏安装）· `external`（要旧仓 / 真机）。
`@kind` ∈ `gate` · `contract` · `safety` · `product`。`@suite` ∈ `contract`（缺省）/ `toolchain`（`pnpm verify` 跑）。
★ **两档之和 = 全量**，⛔ 不许有文件两档都不进；`pnpm verify:all` 是工具链档的 `--all`。
★ **测试卫生**：缺席时用 `t.skip(...)`，**不许** `t.diagnostic(...)` + 裸 `return`
（实测那会被 node:test 记成 **pass**）；`layering.test.mjs` 有一条守卫盯着这件事。

### 5.3 变异自检（`pnpm test:mutation`）

"写了守卫"与"守卫真的会红"是两件事 —— 恒真断言、把 `expected` 抄成 `actual` 的断言都能"一直绿"。
它按 `tools/mutate-check.mjs` 里的清单，对每个关键常量施加**一处已知破坏**，要求指定守卫**退出码非 0**。
★ **默认不加 mutation 条目**（2026-12-08 用户裁决）：只有**同时**满足 §10 三问的守卫才配一条 ——
① 改了就是用户可见的错 / 数据损坏；② 失败会静默；③ 删掉它会让某个错误静默通过。
**读数 / 诊断 / 只读统计 / 归因**（如 `--plugin-profile` 的 per-plugin 墙钟）**一律不加**：它们不改
guest 可见语义，删掉只影响"还能不能看见"，不影响"行为对不对"。
⛔ 不要"因为加了守卫就顺手补一条"；要加就在交付里点名它守的是哪一条**静默失效**，并实测红。
★ **清单有几条、是哪几条不写在这里**（写了必随下一次加守卫而变错）：`node tools/mutate-check.mjs --list`。
★ 它动的是**工作树里的文件**：施加前原文进内存、`finally` 里写回并**比对全文**；不一致就**立刻中止**。

★ **日常只跑你这轮动到的那一条**：`node tools/mutate-check.mjs --match '<该条 what 里的独特子串>'`
（`--match` 同时匹配 `file` / `what` / `guard`；先 `--list --match …` 确认命中哪条）。
**不带 `--match` 的全量是"刻意扫"**（改过清单结构 / 里程碑前），⛔ **不是"顺手跑一下"**：
CTest 条目每条要 **2 次增量构建**（变异前 + 还原后各一次）+ **3 次 ctest**（基线 / 变异 / 还原确认）
⇒ 代价**随条数线性放大、十几分钟起步**（实测 2026-11-17：一次全量跑了 10+ 分钟仍没结束）；
而且它**临时改写工作树里的文件**、抢 CPU 污染墙钟读数
⇒ 别人还在编辑、或正在测 A/B 时 ⛔ 不要开（一个 agent 就这么空等了 10+ 分钟才有人发现）。
⇒ 判据不变：**加了条目**才要实测红，但那一条用 `--match` 跑就够 —— 单条 = 1 条 CTest × 2 次构建 + 3 次 ctest +
**收尾一次全量重建**，实测 **≈110 s**，其中 **~90–100 s 就是那次全量重建**（见下，那是**安全成本**不是浪费）。
⇒ 真正的收益在批量：全量扫时**每条 CTest 条目**省 ~77 s（条数看 `--list`，别手抄）⇒ 全量从"小时级"降到"几十分钟"。

★ **条目带 `buildTarget` ⇒ 只重建守卫生效的那个 target**（`cmake --build <dir> --target <名>`；**缺省不带 = 全量，行为不变**）。
  它省掉的只是"这一轮的无关 exe"：**一轮结束时必须全量重建一次**（`finalizeBuildDirs`，⛔ 不带 `--target`），
  否则 `out/` 里会留下**变异版的 exe** —— 谁拿它测墙钟 A/B，读的就是一个被改坏过的二进制，而且**没有任何症状**。
  ⇒ **新加 CTest 条目时顺手填 `buildTarget`**：值是该用例的**可执行 target 名**，⛔ **常常不等于 CTest 名**
  （例：CTest `aot-window-profile` ⇒ target `lift-aot-window-profile`；不确定就 `ninja -t targets | rg <名>` 查）。
  唯一不走收尾的路是**还原失败**（源文件可能还是变异文 ⇒ 全量构建会把变异编进去，比 exe 陈旧更糟）：
  那条保留 journal，交给下次启动的 `recoverMutationJournal` 自愈（它走**全量**）。
  守卫：`tools/test/mutate-build-target.test.mjs`（5 条，注入假 `cmake`，不真编 C++）。

★ `buildDir` **只许** `apps/emulator-lift/out` / `apps/emulator-cxx/out`（§12.3「构建树只有一个」）。
⛔ `out-<名字>` 那种"本轮自己的树"不许再出现：**树不存在时该条只会永远记「不可判定」**
（实测 2026-11-17：清单里 3 条指向早已删掉的 `out-g2` / `out-perf1` / `out-liftone1`，
它们一次也没证明过"守卫会红"，而 `--list` 看起来完全正常）。守卫：`tools/test/mutate-static.test.mjs` d)。

## 6. 知识准入门（骨架）

1. 每条语义结论**必须绑定至少一条可再校验的观察**（二进制 EA / 语料行区间 + 内容摘要 / 可执行守卫用例 id）。
2. **锚点锚 EA，不锚语料行号**：换一次反汇编只重建 `EA → 行号` 映射，不改任何锚。
3. 观察失效 ⇒ 该条降级为 `stale`，**不得再进 accepted**，但**不删除**；
   冲突要**显式化**为产物，⛔ 不许静默改写已有结论。
★ 全文（含"闸门是每条都绑观察、不是整本必须空"、`kind=knowledge-source` 的素材限制）
→ `docs/00-origin/agents-archive.md` §6。

## 7. agent 基建怎么注册（**环境级动作**）

| | 落点 | 注册方式 |
|---|---|---|
| **技能** | **`.agents/skills/<名字>/SKILL.md`** —— 路径**固定、不可改名/移位** | DSH 按该固定路径发现，**无需注册**（落盘即进技能目录）。内容从零重写；**有哪些技能看目录本身** —— 不在这里列清单 |
| **DSH 插件** | `plugins/` 只是**源码落点**，位置自由 | **`dsh plugin --profile web install "<插件绝对路径>"`**（环境级：写 `$DSH_HOME`）。包必须声明 `dsh.bundle.patch`（否则只当普通依赖装进来、**不会**被组合）；宿主插件代码**不热重载** ⇒ 改完要重启。**有哪些插件看 `plugins/` 目录本身**（`plugins/README.md` 写各自解决什么、怎么装/撤） |

★ **不要为了迎合注册方式去扭曲仓库结构**：技能必须遵守固定路径，而插件位置自由。

## 8. 只读素材消费规则

* `corpus/assets.json` 是 **lockfile 性质**的清单（记"来源与去向"），**不是**约束；唯一能把它变成约束的是
  `pnpm tools corpus validate` 必须红 —— **没有守卫的清单等于一份 Markdown**。
* 反汇编语料 `readOnly`，**锚点锚二进制 EA**；⛔ 不要在 `external-only` 的素材上"就地修改"。
* 全文（`storage` 四种去向 / `deferred` → `lfs` 的进度口径）→ `docs/00-origin/agents-archive.md` §8。

## 9. 不要做的事（反模式）

* ❌ **不要为每一轮 / 每个 agent 新建构建树**（见 §12.3 的"构建树只有一个"）；❌ 不要删别人的构建树（清理由人来做）。
* ❌ **没有用户显式要求**时，不要构造 / 修改 / 删除 `saves/` 里的存档（那是复现素材；agent 仅在显式要求时维护，见 `saves/README.md`）。要跑就复制到本次私有 `--appdata`。
* ❌ **不要用 test 记住发生过的事**（那是 `observations.md` / `defects.md`）；
  ❌ **不要用 test 断言当前取值 / 当前数字**；❌ **不要给每个常量配一条 mutation 条目**（每类挑一条代表）。
* ❌ **不要为了让守护变绿而改弱判据**（把"回到同一屏"换成"进程没了"这类）。
* ❌ **不要为提速改 guest 可见语义**：要改语义就另开语义单，走 §6 的准入门。
* ❌ **不要按"这块慢"给某个 EA 开特判**；要补就补**按 opcode 的覆盖**。
* ❌ 把旧仓的**知识文档**"顺手"复制进 `docs/`；❌ 在 `data/ledger/` 里塞旧条目。
* ❌ 手工编辑 `corpus/assets.json` 的 `sha256` / 大小（唯一写入口是 `pnpm tools corpus scan --write`）。
  ⇒ 其余与 DB / 台账 / 语料清单相关的反模式 → `docs/00-origin/agents-archive.md` §9。
* ❌ **不要为 Windows 的 `workspace-write` 写兼容工具**（提权插件 / ACL 沙箱 provider / "沙箱拒绝的那几步"的特权 op）：
  会话一律 `danger-full-access`，见 §5.1。觉得"这一步沙箱不让做"时，先确认是不是还在 `workspace-write` 下。

## 10. 文档纪律：README **不写状态**

* ✅ 只写**不变的东西**：口径 / 禁令 / 不变量 / 落点地图 / 怎么跑。
* ★ **守卫的门槛**：只有"**变了就是 bug、而且变了是静默的**"才配一条守卫。
  **观察** · **缺陷史** · **实现取舍** 一律进 `docs/03-emulator/`，**不进 test**。三问全答"是"才写守卫：
  ① 失败是否意味着**用户可见的错或数据损坏** · ② **会不会有人发现** · ③ **删掉它，会不会让某个错误静默通过**。
  判据全文见 `docs/03-emulator/README.md` §0.1。
* ★ **文档必须带命令与读数**：一条观察要写清"哪条命令 + 看到多少 + 什么口径（build 类型 / 平台 / 有无安装）+ 哪天"。
  读数本身**不是**断言 —— 它进文档，不进 test。
* ❌ **状态、进度、计数、体积、哈希、快照数字一律不手写**。自检一句话：
  **"这句话会不会因为下次干活而变错？"** 会 ⇒ 不要写进 README，改成**"怎么查"**。
* **怎么查**：进度 = `pnpm tools requirements plan` · 语料保真 = `pnpm tools disasm verify` ·
  条目与去向 = `pnpm tools corpus list` · 变更历史 = `git log` / `git log -L`。
* ❌ 不要开**内部**变更记录 / 进度表 / "已完成"清单：**`git log` 就是变更记录**。
  ★ 例外两处：① **生成物**（由脚本生成 + 文件头写明"别手改"）；② **面向用户的发行文本** `release/CHANGELOG.md`
  与 `release/安装说明.md`（它们是**产品的一部分**，规格真源是 `release/README.md` §4）。
* **结构化数据不进散文**；**JSON 是不透明数据**（字段语义只看控制脚本的 `--describe`）；
  **同名说明书**（`foo.json` ↔ `foo.md`，含 `## 怎么查` / `## 怎么改`，由 `tools/test/json-docs.test.mjs` 守）。
  ⇒ 这些规则的推导与范例 → `docs/00-origin/agents-archive.md` §10。

## 11. 项目本体：交付物是 spec，不是 emulator

★ **2026-11-10 起 spec 层短期冻结（用户口径）**：`data/spec/` **暂不维护**（不新增规则、不修订、不做审计 / 复审 / 残差收敛）。
由 spec 派生的待办一律 **drop**，重启时**整体重审**并从 git 恢复被 drop 的单。
★ **当前唯一在维护的实现是 `apps/emulator-lift`**（见 §12）。`apps/emulator-cxx` 是按 spec 重写的**对照实现**：
仍可执行、可作语义对照，但**新功能不落那里**。`apps/emulator` 与 `apps/emulator-new` **已废弃**（只读遗产）：
⛔ 不新增功能、不补守卫、不为它们改 spec。`apps/emulator` 仍留在 `pnpm typecheck` 里（只为发现"冻结件被无意改动"）；
`apps/emulator-new` 已移出 workspace ⇒ 靠 `tools/test-frozen.json` 的冻结清单与 spec evidence 锚兜底。
★ **措辞纪律**：说"与所有可获得的独立证据不矛盾、且能被独立实现"，⛔ **不说"与真机等价"**；
且 **投影一致 ≠ 与引擎一致**（多路推导只发现内部矛盾与遗漏，发现不了共同误解）。
★ 全文（两层本体 / 平台 API 是 spec 的边界 / `evidence` 挂哪个 CTest）→ `docs/00-origin/agents-archive.md` §11。

---

## 12. 一 · lift 线（`apps/emulator-lift`）

`apps/emulator-lift` 是 C++/CMake 的 x86-32 guest-state 模拟器，执行 `AGE.EXE` 的**原机器码**。
★ **唯一产品臂 = AOT 臂 `amayui-cli`**（源 target 旧名 `emulator-lift-aot`；GUI 产品是 `amayui`，共享 DLL 是 `amayui-core`。构建期把 guest 代码抬升成 LLVM IR 再链进去）；
构建期工具 `emulator-lift-gen` / `emulator-lift-closure`。
★ **解释器 `emulator-lift` 已于 2026-11-16 退役**（用户裁决）：target 与其 6 条 CLI 级 CTest 一起删除，
`amayui-runtime`（产品静态运行期库）保留；`lift-interp` / `lift-session` 已随 P0b 批次 4
（2026-12-10）删除（测试面改 `tests/fake_x86.h` 直调夹具）。退役的代价（AOT 侧没有端到端断言的几个面）
登记在需求单 `REQ-01M7HQ57XV66FZQA5ECGHWD71N` 的 `## 未做` 与派生单里，⛔ 不要把"没有断言"当成"没有缺口"。


### 12.1 落点

- `src/core/` 执行核心与对象原语（`X86` / `Insn` / `exec*` 的纯 helper / `decode*` / 内存 / 句柄 / shim 框架；`decode` 只作诊断）
- `src/interp/` **已删**（P0b 批次 4，2026-12-10；解释器语义只在 AOT 生成物与测试夹具 `tests/fake_x86.h`）
- `src/host/` 宿主平台（audio / video / present / 光标 / 字体栅格）
- `src/win32-obj/` guest 可见对象模型（D3D9 / DDraw / DShow / winmm / 窗口）
- `src/win32-shim/` guest Win32 API 接口层（判据 = **微软文档 + 公开规范**，⛔ 不靠观察）
- `src/aot/` AOT 执行（`lift_abi` / `aot_run` / `aot_host` / `aot_dispatch`）；生成器在 `src/gen/`
- `src/entry/` 产品入口 / 配置（`main` / `gui_main` / `runApp` / 配置 / preflight）；GUI 启动器在 `src/gui/`
- `src/ui/` 游戏内 UI；`src/plugin/` 插件运行时（QJS 宿主 + 注入引擎脚本派发表的 opcode 业务层）；`src/session/` **已删**（解释器 feeder，P0b 批次 4）
- `src/core/lst_index.{h,cpp}` 语料索引（只读视图）
- `aot/closure.txt` **入库件**（闭包根，3,277 行 + 为什么）；生成物（`.ll` / `.obj` / 派发表 / pin）落 `out/`，⛔ 不入库
- `docs/` 下每个 `.md` 只写**口径 / 实测 / 偏差**；引擎语义结论走 §6；结构裁决见 `docs/03-emulator/architecture.md`

### 12.2 构建 / 测试 / 验收

```bash
cd apps/emulator-lift
cmake --preset windows-x64      # 或 linux-x64 / macos-arm64
cmake --build --preset windows-x64
ctest --test-dir out --output-on-failure
```

★ **性能 / 音频验收固定用 RelWithDebInfo**（`windows-x64` 预设的缺省）：Debug 下解释器慢到 boot skip-logo > 30 s，
音频 fill 会必然 underrun。⛔ 不要用 Debug 的墙钟 / 音频结论做判据。

### 12.3 构建树只有一个

★ **`apps/emulator-lift/out`**（一棵树 ≈ 2 GB，磁盘有限）。
⛔ **不要为每一轮 / 每个 agent 新建 `out-<名字>`** —— 同一份改动就在这棵树里**增量重建**。
唯一例外是"真要两套 config 同时存在"，那种情况下也**复用同一个固定名字**。
⚠ 收工时**不要删别人的树**（清理由人来做）；也不要把 `out/` 里的产物当结论 —— 它是 gitignored 的生成物。
★ **`apps/emulator-lift/out-user/` 是用户本人的体验产物树**（手工构建、用来跑游戏体感）——
⛔ 任何 agent / 脚本 / 门禁都**不得**把它当开发构建目标，⛔ 不在它里面 configure / build / 重建；
它也不进"构建树只有一个"的适用范围（那是给开发/验收用的 `out/`）。

### 12.4 CTest 档位：**判据 = 注册位置，⛔ 不按"资产在不在"**

**顶层无条件 `add_test` ⇒ `pure` 档**（默认 `ctest` 就跑）；落在 `if` / `foreach` / `function` / `macro` / `while` / `block` 里 ⇒ `assets` 档。
解析在 `tools/lib/ledger.mjs` 的 `cmakeTestTier()`（判据不建清单），两侧守卫见 `tools/test/ledger.test.mjs` 与 `tools/test/spec.test.mjs`。
⇒ **想让一条 CTest 成为 reviewed 级证据，就把它注册在最外层。**

★ **按「用途」分档**：默认（顶层无条件）= **按 shim 接口设计的合同**（判据 = 微软文档 / 公开规范）·
`LIFT_STRESS` = **压力 / 效率档**（判据 = 读数 + 阈值；**唯一**允许跑真游戏的一档）· `repro` 档**已取消**
（缺陷复现件只作复现命令留在 `defects.md` / `observations.md`）。
判据：新增一条用例先回答"这是**按 shim 接口的合同**还是**压力 / 效率**"；⛔ **业务正确性不作判据**
（"到达某界面 / 存档链走通 / 播完了"是游戏的事），⛔ 也不许把"再回归一遍历史缺陷"的用例放进默认门禁。
输入（`links/install`、LFS 语料、两份宿主字体）**假定在场**：缺了不改变档位；显式开档而缺 ⇒ `FATAL_ERROR`。

★ **删 / 改任何 CTest 名或 `g_current_case` 之前**：先 `rg '<名字>' data/requirements`；命中任一 `verify:` / `repro:`
⇒ **不删**，报告裁决（删了等于让一个已收口的结论失去凭据，而 `requirements validate` 会因为锚点解析不了而红）。
同理：删 / 改 `add_test` 的 `--flag` 之前先确认目标源文件里有对应分派（空壳用例 `ctest` 照样绿）。

### 12.5 AOT 口径

- **执行源被 pin**：`lift-gen` 把所读 PE 的 `sha256` + `entry` 写进生成物；AOT 启动前核对，不一致 `exit 2`。
  `--exe` / 环境变量只是诊断口径，⛔ 不能换成另一份 PE。
- ⛔ **native override 整套机制已从本仓删除**（2026-12-04；AOT 臂 2026-11-16 先删，解释器侧同批清掉）：
  `--native-overrides` / `--lst` 是**未知参数**（`exit 2`）。理由与边界见 §12.8 第 1 条。
  ⇒ 判据永远在"只有 IR / 解释器与 shim"的形状上取，没有"两档"可选。
- **profile 只是归因**，⛔ 不进任何判据；它的读数（`dispatch-top:` 的 `ms` 列等）是"派发份额"，**不是**该 EA 的实测成本。
- 生成物与解释器**共用同一个 `X86` 语义真源**；⛔ 不许为某个 EA 开特判路径。
- `out/` 里的 `lift_aot.ll` 是生成物（可重生成）；`aot/closure.txt` 是入库件（坏闭包会在构建期硬闸红）。

### 12.6 性能与语义验收口径

- **优先用静态计数**（`llvm-objdump -d` 的指令行数）当效率判据；⚠ `.ll` 行数**不是**效率指标。
- 墙钟只在 **release、同一台机器、交错 A/B（≥3 对）、取中位数**时可比；这台机器分辨不了 <5% 的差异。
- 语义指纹 = `exit` + `frames` + `stop @ <EA>` + arena 三元组 + `table misses` **逐位相同**。
  ⚠ `insns` 有 ~0.2% 的墙钟抖动，**不作判据**；逐帧整帧 hash 已删（2026-12-10），其余判据见 §12.6。
- 任何"x87 / 浮点精度"类偏离必须在需求单或 `docs/` 里**写成显式裁决**，⛔ 不许当"实现细节"。

### 12.7 变异自检

见 §5.3。**默认不加** mutation 条目；只有满足 §10 三问（改了就是静默的用户可见错 / 数据损坏）的守卫
才加一条并实测红 —— **用 `--match <该条>` 跑那一条**；全量（无 `--match`）是刻意扫，代价与禁令见 §5.3。
读数 / 诊断 / 只读统计 / 归因类守卫**不加**。
★ **变异必须能点名机制**（2026-11-16 的教训，见 `defects.md#BUG-24`）：设计单给的"把 `ja` 反转"、
"去掉某个过滤器"两条**在默认档都不红**（被兜底策略吸收了）。能红的那两条是"项数取错 ⇒ 收敛硬红并点名 EA"
与"不做注入 ⇒ 某个具体性质红在具体几张表上"。⇒ 只"整体退出码非 0"的变异可能**假绿**。

### 12.8 三条落地口径（2026-11 定，都有实测出处）

1. **AOT 臂的执行来源只有两个：IR 与 shim。** ⛔ 不许有第三个语义实现（宿主的"某 EA 用 C++ 重实现"就是第三个）。
   那套 native override（函数级 + 段级）已在 **2026-12-04 从本仓整套删除**（AOT 臂 2026-11-16 先删，
   解释器侧的 `Machine` / `X86` / 测试同批清掉）；`tools/test/aot-arm-shape.test.mjs` 把它的 33 个标识符
   列为**禁用词**（要装回去必须显式改那张表）。要换某个 EA 的实现 ⇒ 那是**构建期**决定（改闭包 / 改发射的 IR），
   产物可以重新 pin、可以 diff、可以审。
   ★ 解释器侧也没有 native override 了；看到"某 EA 需嵌套 guest 执行器 / 需段级入口"这类旧结论，
   先查它在不在派发表里，⛔ 不要再按"加一条宿主重实现"处理。
2. **shim 回调的续延 = 一次普通 shim 调用。** 它的 EA **必须来自桩页分配**（`addRuntime` / `ShimRegistry::bind` 发号），
   ⛔ **不许写字面量**。判据不是"这条臂能跑"，而是"**每一条臂的识别集合里都有它**"——
   解释器多一条 `BlockCache` 路径（能装**任意** EA），所以"只有解释器认得"的字面量会静默地只在 AOT 上炸。
   出处：`defects.md#BUG-25`（1 处，字面量在桩页外）；对照：合成 EA `0x7FFEF004/008/010/014` 也是字面量，
   但**两臂各有一段 pump** 才没出事。
3. **构建形状与输出默认档都是判据面，都要被断言。**
   - IR 分片（当前默认 16 份；8 份时实测 clang 段 120.7 s → 21.6 s）**默认形状 = `split16 -c -O2 -flto`**。
     ★ **2026-12-04 起 LTO 是唯一形状**：mac / win32 / linux 都是 `-c -O2 -flto`，不再有
     `LIFT_AOT_LTO` / `LIFT_AOT_LTO_ABI` 两个 option，`lift_abi.cpp` 恒编 bitcode；shape 恒带
     `-lto-abi`（= `split16-O2-lto-abi`），启动打一行。`LIFT_AOT_LTO_RUNTIME` 是**唯一保留的
     LTO 子开关**、默认 **OFF**（整个 runtime 含 shims 编 bitcode；实测只变大、无收益）。
     Linux 与 mac / win32 同形状，⛔ 不再有"未验证默认 OFF"分支 / 告警。
     configure 期 `FATAL_ERROR` 钉住：`LIFT_AOT_CLANG_FLAGS` 必须恰好 `-c -O2 -flto`，且拒
     `-O0/-O1/-Os/-Oz/-flto=thin/llc`。分片清单自洽由 CTest `lift-aot-split-manifest` 判。
     ★ **win32 有一个结构性障碍**：RelWithDebInfo 的 MSVC 默认 flags 带 `/Ob1`（"只内联标了 `inline` 的函数"），
     clang-cl 把它落成函数级 **`noinline`** ⇒ `lift_tick` / `lift_note_write` / `lift_dyn` 的 IR 定义带 `noinline`，
     LTO **结构上**内联不了它们（实测：不解这一档时 `lift_tick` 调用 104,750 → 105,617，一条没少、窗口反而 +2.75%）。
     ⇒ 原 `LIFT_AOT_LTO_ABI` 那条**只对 `lift_abi.cpp`** 追加 `/Ob2`（仅 WIN32；clang 不认 `/Ob` 系列）。
     **该行为现在恒开、不再是 option**；⛔ 不要改成全局去 `/Ob1`，也不要按平台收窄链接行的 `-flto`
     （lld-link 自动 LTO，只打一条 unknown-argument warning）。
     依据（2026-11-17 / mac arm64）：属性对齐后 `_lift_tick` 站点 **−86.4%**、`_lift_note_write`
     **−100%**、FELLOW init 墙钟 **−12.61%**（5/5 对全负）——`docs/03-emulator/aot-lto-evaluation.md` §10。
     依据（2026-11-18 / win32）：`/Ob2` 后 `lift_tick` 调用 **104,750 → 0**、`lift_note_write` **39,075 → 0**、
     `__text` **−3.70%**、窗口墙钟 **−9.25%**（逐对中位，5/5 同向）、ctest 107/107 —— 同文档 §12。
     回退 = **回滚到前一提交**（LTO 已无开关，⛔ 不要假装 "关一个 option" 就是回退）；回退拆分 = `-DLIFT_AOT_SPLIT=1`。
   - 闭包五条判据在**生成那一趟**里做（`--closure-gate`），⛔ 不再单独跑一次 `--check`（那是同一份分析的重复）。
   - **默认档不许有周期性输出**（每帧 / 每 N 次派发 / 每次 shim）。周期性输出一律 opt-in（如 `--frame-log`）；
     ★ **一次性**输出（停机原因 / 启动 readout / pin 核对 / 缺口清单）⛔ **不许**收——出问题时那是唯一的消息面。
     判据不是"看着吵就删"，而是"这条会在一次 run 里出现几次"。

### 12.9 脚本级分析落点（2026-11-16 定）

**一份脚本一份 `.md`，落 `docs/03-emulator/scripts/<NAME>.md`**（`<NAME>` 与 `<NAME>.BIN` 同名，全大写）。

- ★ **为什么有这条**：配方要按**脚本内位置**下门（`await position <SCRIPT> <lo> <hi>`），而"哪段区间是哪个屏、
  哪段吃点击、哪段是轮询"这类结论**会被反复重新取证**。留在 `.tmp/` 里等于每次重做；写进需求单正文会挤爆 80 行预算；
  写进 README 就是"状态"（§10 禁止）。
- **每份必含四节**：`## 身份`（`dist/views/data/` 下的清单路径 + 行数、加载后 `script` 身份名怎么来的）·
  `## 位置区间`（表格：`[lo,hi)` / 它是什么 / **复现命令** / 读数日期）· `## 输入点`（哪段吃 click、哪段是轮询）· `## 待核`。
- **每条区间必须带"怎么复现"**（控制层 `emu-ctl` 的 `pause`+`sample`，或 `--plugin` 场景（`scripts/plugins/scenario-*.js`）的一次 run），
  且 ⛔ **没有读数的区间只能进 `## 待核`**，不许进区间表（§10「文档必须带命令与读数」）。
- ⛔ 不写剧情 / 进度 / 当前状态；⛔ 不把"我读了清单推出来的"写成结论（§6 准入门照样管语义结论：锚 EA 或守卫用例 id）。
- 目录里有哪些脚本已有分析 = **看目录本身**（⛔ 不在 README 里列清单，那会过期）。

## 13. 二 · 翻译线（后续会用）

汉化：把 AGE 脚本的日文译文做成变更叠加层。**这一部分现在不推进，但资产与口径要保持可用。**

### 13.1 真源

- **`data/translations/patch.json` 是唯一入库的变更叠加层**（日文原文 ↔ 当前中文）。
  ⛔ 不要另开一份"翻译表"；⛔ 不要把译文写回原始语料。
- 字段语义与操作看 `node tools/patch.mjs --describe`（⛔ 文档里不复述 schema）。
- 判据：`pnpm tools patch verify`（或 `node tools/patch.mjs --verify`）必须绿。

### 13.2 参考资产的迁移口径（唯一一处"可以整棵搬进来"的例外）

**翻译参考资产**（术语表 / 角色语气 / 剧情联动）按 **只读快照 + 显式"未复核"口径**迁进 `docs/01-translation/ref/`，
并由守卫钉住**字节保真**。理由与边界见 `docs/01-translation/README.md` §5。
★ 这与"⛔ 不把旧仓知识文档顺手复制进 `docs/`"**不矛盾**：翻译资产的失效方式是与**当前译文**比对（机械可判活/死），
而引擎知识必须绑 EA / 语料行区间等可再校验观察（§6）。

### 13.3 发行文本

- **`release/CHANGELOG.md` 与 `release/安装说明.md` 是产品的一部分**（随补丁包发给玩家），
  不是内部沿革 —— 它们是 §10 的第二处例外。规格真源是 `release/README.md` §4（技能只引用、不复述）。
- 发行目录叫 `release/`，⛔ 不叫 `patch/`（"patch" 已被变更叠加层占用）。

### 13.4 边界

- ⛔ 翻译线**不产出**引擎语义结论：那些要走 §6（锚 EA + 可再校验观察）。
- ⛔ 不为翻译去改 `AGE.EXE`（汉化项目与修改 `AGE.EXE` 无关）。
- 整篇重译与局部更新走同一个闭环（检索 → 改中文 → 生成编辑清单 → 逐条应用 → 过判据），细节见 `amayui-translate` 技能。

## 14. 双工作树：两条可写的**并行车道**（2026-11-17 起）

★ 同一个仓挂**两个可写工作树**（`git worktree`）。★ **它存在的意义就是代码编辑能并行两路**
（用户 2026-11-17 口径：否则不如都写在 main）。
⇒ **按子系统 / 路径分活**，⛔ 不按"main 只做真相、dev 只做代码"那种单车道分法。

| 树 | 额外职责（只有它有） | 也能当 |
|---|---|---|
| `E:\Projects\amayui-re` | **真相**：需求单 · `AGENTS.md` / `CTX.md` · `data/**` · `corpus/**` | 代码车道（**dev 不需要它**的活就放这儿） |
| `E:\Projects\amayui-re-dev` | 无（它不承担任何真相职责） | 代码车道（**dev 将来要用的代码必须在这**；长链任务默认也在这） |

- ★ **硬约束只有一条**：两条活跃车道**不许同时改同一批文件**。两个子系统最容易撞的公共面是
  `apps/emulator-lift/CMakeLists.txt` 与 `tools/mutate-check.mjs` ⇒ 各自**追加在自己的段尾**，撞了由父级手工解。
  开新车道前先看另一棵树：`git -C <另一棵> status --porcelain` + `git -C <另一棵> diff --name-only`。
- ★ **真相件始终只在 main**（需求单 / `AGENTS.md` / `CTX.md` / `corpus/**`）：这是"真相只有一份"，与并行无关。
- ★ **合并方向：`dev → main` 收口，`main → dev` 只允许 fast-forward**（用户 2026-11-19 口径）。
  ⇒ 收口：`git -C <main 树> merge dev` 把 dev 车道的成果收口进真相仓。
  ⇒ 同步：**main → dev 只允许 fast-forward**：`git -C <dev> merge --ff-only main`。
  ⛔ `--no-ff` 与任何在 dev 上造出的 merge commit 都不许（`.githooks/pre-merge-commit` 会拒）——
  整合点只有一个（`main`），dev 的历史必须**线性**（= main 的历史 + dev 独有的提交）。
- ⇒ 真相件（需求单 / `AGENTS.md` / `docs`）**天然只能在 main 产出** ⇒ dev 仍要拿它们；
  但 **dev 与 main 分叉时**（dev 有 main 没有的提交，**且** main 又往前走了）`--ff-only` 会失败 ——
  这不是异常，是策略（⚠ 精确口径：dev 只是**领先**、main 没动 ⇒ `Already up to date` / exit 0，**不是**失败）：
  先把 dev 的成果在 main 收口（上面那条 `git merge dev`），再在 dev `git merge --ff-only main`。
  ⛔ 不要为了"现在就想同步"去 `rebase`（改写历史）或造 merge commit。
  而 `--ff-only` 不是"代码合并"，是**同步真相**；为了把冲突面压到最小，真相件改动集中在 main 并尽快 sync。
- ★ 由上面那条派生出**分派规则**（判据是**依赖**，⛔ 不是任务长度）：
  - **dev 将来会需要的代码 ⇒ 必须放 dev**（否则它永远到不了 dev）；
  - **dev 不需要的代码 ⇒ 放哪都行 —— 优先放当前空闲的那棵树**，让两路真并行；
    ⛔ 不要把"长任务"整个堆到 dev：那会把两条车道退化成一条（用户 2026-11-17 口径）。
  - 若 dev 的新任务依赖 main 上还没做完的代码 ⇒ **阻塞等待**（用户已接受这种等待），
    ⛔ 不要为此把 main 的代码搬到 dev（ff-only 只移动指针，不会产生内容合并）—— 阻塞等待即可。
  - ⚠ **两条车道都要墙钟 A/B 时会互相污染**（§12.6）：要么错开测，要么先把实现做完、把 A/B 留到独占窗口。
- ★ **要墙钟读数的车道独占机器**：两条车道同时 `cmake --build` 会互相污染时序读数（§12.6）。
  功能类验收（红/绿、停点名字、`insns`）不受影响 ⇒ 并行时把"性能结论"让给独占用例。
- ★ main 的 `out/` 会因 main 的代码改动变 **stale**：在 main 跑代码就得在 main 重建（10 min 级）。
  这是并行的代价，⛔ 别为此把代码推回 dev。

★ **设备范围**（2026-11-17 实况）：两棵工作树**只在 win32（当前设备）**成立；**macOS 上仍是一仓一树**（没有 `dev` 的 checkout）。
⇒ §14.2 / §14.5 / §14.7 的"两棵树"口径 **mac 上不适用**；但 **§14.1 的"可以 `add` / `commit`"两边都生效**（换设备**不撤销**）。
⇒ 下文凡是只在 win32 成立的地方标 **【win】**。

### 14.1 提交

- ✅ `git add` · `git commit` · `git restore --staged`（撤回暂存）· `git reset`（**默认 `--mixed`**）。
- ⛔ **已提交的东西不许回退 / 改写**：已合进 `main` 或已推送的提交 ⛔ `reset --hard` · ⛔ `commit --amend` ·
  ⛔ `rebase` · ⛔ `push --force` / `--force-with-lease`。提交坏了 ⇒ **往前修**（再来一条修复提交；`git revert` 也生成新提交）。
  **历史只追加。**
- ⛔ `--amend` 一律不许（**含 dev 上尚未合入的最后一条**）：历史只追加，提交坏了就再来一条修复提交。
- 提交说明沿用现有风格（`feat:` / `fix:` / `chore:` / `docs:` / `test:`），一条提交一件事。
- 推送默认**不做**，要用户点头。
- ★ 两棵树**各自的 index 是分开的**（`git worktree` 自带）⇒ 两个会话同时 `git add` / `commit` 不互踩；
  ⛔ 但同一个分支不能在两棵树里同时 checkout（git 自己会拒，别去 `--force` 它）。

### 14.2 合并：只 `merge`，不 `rebase`、不 `squash`

```bash
cd E:\Projects\amayui-re && git merge dev      # ★ 收口（唯一方向）：把 dev 车道的成果收口进真相仓

# ★ 同步（只许 ff）：git -C <dev> merge --ff-only main
git -C E:\Projects\amayui-re-dev merge --ff-only main
```

- ⛔ 不要 `rebase` 把 dev 挪到 main 顶上（那会改写已提交历史，撞 14.1 红线）。
- 合并后在 **main** 上跑门禁：`pnpm test` / `pnpm verify` / `node tools/requirements.mjs --validate`。
- **集成问题（冲突 / 门禁红）一律回 dev 修**，再 `git merge dev`。
  ⛔ 不要走"在 main 上改一行再想办法搬回 dev"那条路 —— ff-only 只移动指针、不搬运内容；集成问题就在 dev 修，收口后再 `git merge --ff-only main`。
  （"提交坏了往前修"= 再来一条**修复提交**，不是 amend / rebase，也不是把 main 的代码搬进 dev。）

### 14.3 `data/**` 只在 main 改

- ⛔ dev 上不建 / 不改需求单（`data/requirements/**`），也不动 `data/spec|shape|ledger|routes|translations/**`、`corpus/**`。
- ⇒ **dev 上的 `requirements --validate` 不是门**：它读的是分叉时的旧快照 —— 红可能是"main 后来加了锚点"，
  绿可能是"dev 还没删那个 test"。**只有 main 上的 validate 算数。**
- dev 上发现"该登记的事"（新缺陷 / 该拆的单 / 前提被推翻）⇒ 写进**main 工作树**的 `.tmp/`
  （如 `E:\Projects\amayui-re\.tmp\dev-findings.md`）。⛔ 不写 dev 的 `.tmp/`：`/.tmp` 每棵树各一份且 gitignore，main 侧看不见。

### 14.4 锚点跨工作树

- 需求单的 `verify:` / `repro:` 锚的是 dev 会改的测试名。改名 / 删用例前 `rg '<名字>' data/requirements`（§12.4），
  在 dev 上只看得到旧快照 ⇒ 交付里必须带**锚点变更清单**（增 / 删 / 改名 / 新增 CTest），
  合回 main 后由 main 侧 `tools/requirements.mjs --set` 补锚并 `--validate`。锚点解析不了 ⇒ 红（设计如此，不是误报）。

### 14.5 生成物与本地资产：各树各一份（【win】）

- `apps/emulator-lift/out` 与 `node_modules` **各树各一份**：CMake 缓存里是绝对路径、pnpm 链接同理 ⇒ 树不能共用。
  §12.3「构建树只有一个」管的是"同一棵树里别再开 `out-<名字>`"，⛔ 不是"全仓只许一棵 `out`"。
- ★ **缺什么就在本树重建**（2026-11-17 口径）：`corpus/disasm/files/`（解压视图）· `corpus/assets` 的字体解压 ·
  `corpus/fixtures/**` · `links/install` / `links/raw` 两个符号链接 —— 这些**体积有限、可确定性重建**，
  ⇒ ⛔ **不要为了省几个 GB 跨树指路径**（那会让"这一跑读的是谁的文件"变成隐变量，读数也就没意义了）。
- **唯一例外：`dist/`（含 `dist/install`，main 上 ≈ 7.8 GB 的真安装树）**。它是生成物且很大
  ⇒ 需要 `--install` 时**只读复用 main 的绝对路径**（`--install E:\Projects\amayui-re\dist\install`），
  ⛔ 不在 dev 再产一份，⛔ 也别让 dev 的产物写进 main 的树。
  ★ **实测代价（2026-11-17）**：把 `links/install` 建成 → main `dist/install` 的 junction 之后，
  **任何没带 `--appdata` 的运行都会往 main 的树里写**（实测生成过 0 字节 `$$AGE.TMP`）
  ⇒ 在 dev 跑真游戏**一律显式给 `--appdata <本树 .tmp 下>`**；跑完 `git -C E:\Projects\amayui-re status` 必须干净。
  ★ **缺资产的症状是红，不是 skip**：dev 首轮全量 `ctest` = **96/99**（3 条报"打不开 `.lst`"）+ 1 skip（无 `SYS4INI.BIN`）；
  补齐 `corpus/disasm/files/`（解压）与 `links/install` 后 **99/99 · 0 skip**。
  ⇒ 看到 96/99 先查资产，⛔ 别当回归，也⛔ 别把它归因成"平台 skip"。
- 控制层发现：`emu-ctl` 缺省读 `<本仓>/.tmp/emu-ctl` ⇒ 两棵树各扫自己那份，**并行跑实例不互抢**；
  ⛔ 不要把 A 树的 `--control-root` 指到 B 树的 `.tmp/emu-ctl`（"多个 alive ⇒ 退出码 4"）。

### 14.6 活政策 vs 快照：`AGENTS.md` 要维护，`CTX.md` **不**维护

- `AGENTS.md` 是**活政策**，只在 main 改；dev 要新政策 ⇒ 先在 main 改，再 `git merge --ff-only main` 进 dev。
- `CTX.md` **不是需要维护的文档**：它是"准备切换设备"那一刻的**交接快照**。
  ⇒ ⛔ 平时不要顺手更新它、不要跟着代码补数字（那会变成一份永远过期的状态表）；
  只有用户说"要换设备 / 看交接"时才重建。
- 两者共同的硬线：**同一句话不许在两个工作树里各有一份**（副本一分叉就是两条规则）。

### 14.7 执行器：`.githooks/pre-commit` + `.githooks/pre-merge-commit`（【win】已在跑）

★ 本节的口径不靠自觉，**两个执行器**都是入库件：

- **`.githooks/pre-commit`**：非 `main` 分支上**提交控制层文件即拒**（`data/**` · `corpus/**` · `AGENTS.md` · `CTX.md`），
  **补完 merge commit 也拒**（堵 `pre-merge-commit` 拒绝后 `git commit --no-edit` 那条路 —— 两道闸）；
  `cherry-pick` / `revert` 产生的提交放行（它们在做**同步**，不是新建真相）。
- **`.githooks/pre-merge-commit`**：**非 `main` 分支上造 merge commit 即拒** —— §14.2 的"main → dev 只允许 `--ff-only`"由此落地。
  它只在 git **将要创建 merge commit** 时才跑 ⇒ `--ff-only` 成功 / 已经最新（不造 commit）⇒ 不跑 ⇒ 天然放行；
  `main` 上的 merge commit（`git merge dev`）照旧放行。

```bash
git config core.hooksPath .githooks                 # 每个 clone / 每台机器一次（worktree 共用同一份 config）
git lfs install                                     # ★ 必须在上一条之后：lfs 钩子装进 core.hooksPath
git config --get core.hooksPath                     # 应打印 .githooks ——打印不出来就是**没生效**
```

- ★ **LFS 的 4 个钩子不入库**（`post-checkout` / `post-commit` / `post-merge` / `pre-push`）：它们是 `git lfs install`
  的**生成物**，报错文案随 lfs 版本变（3.4 之前写 `.git/hooks/...`，3.8 改写为 `core.hooksPath`）⇒ 入库就会变成
  "谁 install 谁改 4 个文件"的 diff；且入库时留下的 `100644` 在 mac / Linux 上会被 git **忽略**
  （只打一条 `hint: ... hook was ignored because it's not set as executable`，不报错）。⇒ `.gitignore` 已忽略这 4 个路径，
  换机 / 新 clone 各按上面的顺序装一次即可。
- ⛔ 反向（main 上别长代码）**故意不做执行器**：14.2 留了"集成问题可在 main 直接修"的口子，硬拦会把它堵死。
- ⛔ `git commit --no-verify` 是后门：绕过它就等于明知故犯让真相分两份；真绕了要在提交说明里写明原因。
  `git merge --no-verify` 对 `pre-merge-commit` 同理（绕过 = 明知故犯违反 §14.2 的 ff-only 口径）。
- ★ **注册了不等于生效**：2026-11-17 实测 —— 先在 main 建了 hook 文件、dev 还没拿到它，dev 上提交 `data/.hooktest`
  **照样成功**（hook 文件不在那棵树的 cwd 下）。⇒ 判定口径是"每棵树各实测**一次真提交被拒**"，不是看 `git config` 有值。
- 读数（2026-11-17 / win32 / git 2.x）：dev 上 `git add data/.zz-hooktest` + `commit` ⇒ **exit 1** 并列名该文件、
  索引保持不变；dev 上 `git merge --no-ff main` ⇒ **放行**（当时该 hook 尚未存在）；dev 上改 `tools/**` 提交 ⇒ **放行**。
- 读数（2026-11-19 / win32 / git 2.41.0 / **一次性 scratch 仓** —— ⛔ 不在真树里造 merge commit 做试验）：
  dev 上 `git merge --no-ff main` ⇒ **exit 1**（三行提示都在，且**不产生** merge commit）；
  dev 上 `git merge --ff-only main` ⇒ **exit 0**，`git log --oneline` 线性（无 merge commit）；
  main 上 `git merge --no-ff dev` ⇒ **exit 0**（放行，真 merge commit 产生）。
  ⇒ **真树读数（2026-11-19 补齐）**：dev `1345345` 落后 main `7071e0e` 时跑
  `git -C E:\Projects\amayui-re-dev merge --no-ff main` ⇒ **exit 1**（三行提示都在、HEAD 不变、
  `merge --abort` 后 `status` 干净）—— 与 scratch 一致 ⇒ **执行器在真树上生效**。
  ⚠ 前提不变：**dev == main 时该命令是 `Already up to date` ⇒ exit 0、hook 根本不跑** —— 那是"无事可做"，不是放行。
  ⚠ 另注：dev 要先 FF 到"包含这个 hook 文件"的提交，hook 才在它那棵树里存在（"注册了不等于生效"，见上一条）。

---

## 15. 派活：默认**干净 subagent**，`fork` 只给 meta 任务（2026-11-17 起）

★ 用户口径：**总是安排新 subagent**。`subagent_fork`（继承本会话历史）多数情况收益有限，还会被本会话
前面的**无关诉求 / 插话**带偏 ⇒ 它⛔ 不是默认手段，⛔ 也不是"接着干"的续命手段。

| | 什么时候用 | 代价 |
|---|---|---|
| **`subagent`（干净）** | **默认**。任务能用一份自包含 prompt 说清：改哪些文件 / 判据是什么 / 哪里不许动 | 父级得把 prompt 写全 —— 那本来就是合同（§6 骨架） |
| **`subagent_fork`** | **只有 meta 任务**：调整需求单结构 / 复核父级刚下的裁决 / 把**本轮对话**的结论落成文本 | 上下文混着无关轮次；父级的中间猜测会被当成已核事实；fork 只看到**已完成轮**，当前轮仍要在 prompt 里重述 |

★ **判据**（fork 之前先答这一句）：**"这个任务是否必须看到本会话的历史才做得成？"**
- 答"否" ⇒ 一律 `subagent`（哪怕它跟刚才的讨论有关 —— 把结论写进 prompt 或 `.tmp/<主题>/context.md`）。
- 答"是"、且属于 **meta**（需求单 / 裁决 / 对话→文本）⇒ 可以 `fork`。
- 答"是"、但属于**实现**（读完刚才的分析去改代码）⇒ **不 fork**：先把"要它知道的那几条"写进
  `.tmp/<主题>/context.md`，再派干净 subagent 读那个文件。判据要**指名道姓**，⛔ 不能是"它看过我们聊什么"。

★ **瞬时失败 / 网络中断 ⇒ 先续跑原 agent**（用 `send_message` 给**同一个** subagent），⛔ 不要默认新开：
它已经读过本任务的输入、知道做到哪一步；新会话要重读一遍，还会丢掉进度。只有三种情况才换会话：
① 原 agent 明确失效 / 上下文已丢；② 任务换了面；③ 需要独立复审（复审必须是非实现者，本来就该新开）。
—— 这与上面“总是安排新 subagent”不冲突：那句指**新任务**默认用干净会话；**同一任务被瞬时中断**用续跑。

★ **会话该换就换**：任务已经换了一个面、或中间夹了无关插话 ⇒ 收尾 → 写
`.tmp/<主题>/handoff.md`（现状 / 已改文件 / 读数 / 剩余项 / 坑 / 第一条命令）→ **新 subagent 以读它开头**。
⛔ 不要让一个会话靠 fork 背着前面所有轮次一直干下去；也⛔ 不要把“续跑被瞬时中断的同一任务”当成“换面”。

★ **subagent 模型选择（2026-12-22 起）**：
- **默认模型**：不传 `provider`/`model` 时默认使用 `deepseek-account/deepseek-flash`（DeepSeek-V4.1-Flash），适合具体评估、采样、常规实现与单点复审任务。
- **高层次分析 / 复杂设计 / 深度复审**：需要更强推理与全局判断时，可显式指定 `provider: "opencode"`, `model: "gemini-4-hydrogen"`（Gemini 4 Hydrogen）。
- 可用路由随时以 `list_subagent_models` 返回为准。

★ 本节与 §14 的分派判据**正交**：§14 判"放哪棵树"，本节判"交给哪种会话与模型"。

---

## 16. 测试冻结 / 可信子系统（2026-11-25）

★ 本仓是**单人维护、重体验**的项目：**接受回归与隐藏 bug**，不靠"提前发现"来写测试。
★ 判据只守**用户可见的不变量**；⛔ 不要为每一处实现配一条 test，⛔ 不要把"改坏一处再证明它会红"当成果。
★ 三种处置（新增测试的默认答案是"不写"）：
  - **冻结**：`tools/test-frozen.json` 里的文件**永久不跑**（文件保留 —— `data/spec/bindings.json` 的
    evidence 锚还指着它们）；`pnpm test --include-frozen` 才跑。
  - **禁用**：`tools/trusted.json` 的子系统（`at` = 最后可信提交）**未改动**时，CMake configure 给对应
    CTest 设 `DISABLED TRUE`；`-D LIFT_ALL_TESTS=ON` 强制全跑；`node tools/trusted.mjs status|mark` 是唯一入口。
  - **删除**：低价值用例直接删（`tools/mutate-check.mjs` 的对应条目一起删）。删 / 禁 CTest 后**必须
    reconfigure**，否则 `mutate-check --list` 会报"守卫不存在"（它读 `out/CTestTestfile.cmake`）。
★ 只有"变了就是静默 bug"才配守卫（§10 三问）；守卫的门槛不因为"删了很多测试"而放宽。
★ **mutation 条目默认不加**：只有满足 §5.3 门槛的守卫才加；读数 / 诊断 / 只读统计 / 归因类**不加**
（它们不改 guest 可见语义，删掉只影响"还能不能看见"）。

---

## 17. 用户体验标记（--user-run）—— **只防误杀，不拦构建**

★ 起因（2026-11-27）：用户本人在跑游戏体验时，agent 的 `kill` / `ctest` 把他打断了。
★ **用户口径（2026-11-27 修订）**：体验产物**永远**用 `out-user/` 构建（两台设备都是）⇒ agent 在 `out/`
  构建 / 跑测 / 变异自检**不会影响体验** ⇒ ⛔ **不要**拿"用户正在体验"去阻塞构建或测试。
  锁的唯一用途 = **agent 动手杀进程之前先认人**。

- **用户侧**：跑游戏时加 `--user-run`（`apps/emulator-lift/src/entry/main.cpp`，纯开关）。
  它写一个**机器级**锁 `<os temp>/amayui-re-experience.json`（`{"pid","started_at","exe","cwd","game_dir","appdata","argv"}`），
  并打一行 `[experience] 用户正在体验（pid=…，lock=…）⇒ 杀进程前先看这里（--user-run）`；
  进程退出（正常 / 异常）由 RAII + `std::atexit` 删锁（删之前核对 pid，被别的实例覆盖时不删别人的）。
  锁**不改任何模拟语义**；已有别的活锁只 warn + 覆盖，不拒绝启动；flag 在进程命令行里可见。
- **kill 纪律（硬线，比锁本身重要）**：
  - ⛔ **永远不要** `pkill` / `killall` / 按名字或命令行**宽匹配**杀进程（`pkill -f emulator-lift` 会连用户正在玩的实例一起杀）；
    ⛔ 不要"先过滤出候选再杀"——进程名 / 命令行都会撞。
  - 只允许 kill **本会话自己启动的、pid 明确的**子进程；杀之前先跑
    ```bash
    node tools/experience.mjs status
    ```
    ACTIVE 且目标 pid 在锁或 `--user-run` 命令行里 ⇒ **不杀**，报给用户。
  - 超时 / 挂住的子进程：先 kill 你**自己启动的那个 pid**，⛔ 不要连带进程组 / 树。
- `node tools/experience.mjs status|guard|clear` 保留：`status` 是动手前的人机读数；`guard` 是同一判据的退出码版
  （ACTIVE ⇒ 2），**不再**前置到 `pnpm test` / `verify` / `test:mutation`，也**不再**挡 `mutate-check`。
- **判活口径**：`process.kill(pid, 0)` —— `ESRCH` = 死（锁是残留，`clear` 可清）、`EPERM` = 活。
  用户 `std::_Exit(3)`（guest fault）会留下锁，但 pid 已死 ⇒ `status` 判 **INACTIVE**，不是误报 ACTIVE。
- **锁缺失也认**：`status` 兜底扫命令行里含 `--user-run` 的进程（POSIX `pgrep -fl -- '--user-run'`；
  win32 `Get-CimInstance Win32_Process`）—— 用旧二进制跑游戏时 flag 仍在。⛔ 兜底只**读**，不 kill。
- **机器级、两个工作树共用**（§14.5）：锁在 `<os temp>`，不随工作树走（mac 上只有一棵树，口径相同）。

---

## 18. 测试不是开发期的常驻门禁（2026-12-02 用户口径）

★ **业务实现的正确性由开发阶段保证**（设计 / 实现 / 针对性复核 / 抽检），⛔ 不是靠"每轮都跑全量测试"保证。
★ **可以给业务系统加测试**；但**正常开发流程中不应有任何场景自动执行到测试**。只有**显式决定修改某个系统**时，
  才需要把**该系统的**测试找出来做回归 —— 改什么、跑什么，⛔ 不是顺手跑全量。
★ 因此，下面这些"仪式"在本仓**是错误行为**（2026-12-02 之前 agent 经常这么干）：

- 开发 / 审核 / 收尾时跑全量 `ctest --test-dir apps/emulator-lift/out`（107 条）；
- 每轮跑 `pnpm test` / `pnpm verify` / `pnpm test:mutation` 当作"已经验证过"；
- 用"全绿"替代"我改的那条判据在改动前红、改动后绿"。

**替代口径**（默认动作）：

1. **不跑测试**是常态；先靠设计 / 实现 / 读 diff / 抽检把正确性做出来。
2. 只有**改动面**需要回归时，才跑**具名**用例：`ctest -R '<该用例>'`、`node --test <该文件>`、
   `node tools/mutate-check.mjs --match '<该条>'`。⛔ 不把"跑全量"当保险。
3. 全量只在**显式场合**跑：里程碑 / 发布 / 用户明确要求 / 改的是门禁或测试设施本身。
4. 新增或修改**满足 §5.3 门槛**的守卫时，判据才是"**它会红**"（用 `--match` 跑那一条）；
   读数 / 诊断 / 只读统计 / 归因类守卫**不需要** mutation，⛔ 不用全量替代。
5. 报告里必须写清"跑了哪几条、为什么是这几条"；⛔ 不许用"N/N 全绿"掩盖"没跑该跑的那条"。

★ 这条与 §16「测试冻结 / 可信子系统」同向：本仓接受回归与隐藏 bug，测试是**改动某系统时的回归工具**，
  不是开发期的自动正确性证明。与 §12.2 / §12.4 的 CTest 档位口径不冲突（那些说"档位与注册位置"，
  不是说"每轮都跑"）。

---

## 19. 用户显式提问时：先回答，⛔ 不要 wait subagent（2026-12-10 用户口径）

★ 用户发来一条**显式问题**（问原因 / 要读数 / 问设计取舍 / 质疑某条结论）时，父级**必须立即用当前已有证据回答**。
⛔ **禁止**在这一步调用 `wait_agent` / `wait_job` 去阻塞等 subagent，也⛔ 不许把回答推迟到"等它跑完"。

- 正在跑的子代理照常跑；回答基于**已有**读数，缺证据就写"现在有什么 / 还缺什么 / 下一步怎么取证"。
- 只有用户**明确说**"等它跑完再说"时才可以等。
- 回答之后可以继续推进工作；"先回答"不等于"放弃正在跑的子代理"。
- 典型踩坑（2026-12-10）：用户连问"测试纪律是哪份文档 / G2 的每指令成本是多少"，父级却先 `wait_agent`
  等变更复审，回答被推迟了十几分钟 —— 那是错误行为。
