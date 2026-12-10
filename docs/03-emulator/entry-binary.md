# 发行二进制里的配置界面：单二进制 vs 两段式 —— 评估（只读，2026-12-02）

> ★ **用户裁决（2026-12-02）改判为第三种形状：两个 target + 共享 core 静态库**（`emulator-lift-aot` 保留为 CLI，
> 发行入口是新的 GUI target，两者链接同一批核心静态库；GUI **启动时总是弹配置界面**）。见 §⑥。
> 下面 §①–⑤ 是对"**一个二进制兼两种模式**"的评估 —— 保留作对照（它证明了"两段式（外壳 + 内嵌 CLI）"更贵），
> 但 §③ 的 C1 / C5 两条约束只在"单二进制"形态下成立，§⑥ 里已改写。
>
> **判决**：单二进制**成立**（父级读法对）。但"一个二进制同时承担 dev CLI 与发行配置界面"不是白拿：
> **唯一真实代价 = 发行面（读盘 / 弹窗 / 写盘）与开发 + CI 共用同一个入口** ⇒ 不变量只能靠**门**（发行标记 +
> `--no-config`/`--no-ui`）+ 两条可执行判据（③ P1/P2）来钉，⛔ 不能靠"配置文件不在场"这种物理隔离。
> 两段式只把代价换成**重复**（第二份闭包 / 第二套路径 / 第二个 CI 从不执行的入口）。读数：exe 16,443,392 B ·
> 8 个 DLL（4,336,640 B）· mac 9 个 dylib（`release-packaging.md` 附录）。只读：未改入库件、未构建、未跑 ctest。

## ① 两方案对比

| 维度 | 单二进制（主二进制内嵌配置界面） | 两段式（外壳 + 内嵌 CLI 二进制） |
|---|---|---|
| 产物数量 | 1 exe + 8 DLL；mac 1 个 `.app`（1 主可执行 + 9 dylib） | 2 exe + 8 DLL（DLL 要么复制两份，要么放子目录）；mac 还要决定内层二进制放 `Contents/MacOS/` 还是别处 |
| 签名 | win 今天不签（zip 明文）；mac 一份 ad-hoc：先签 `MacOS/*.dylib` 再整包 `--deep`（§3:84） | 内层可执行文件也必须**单独**签（`--deep` 只覆盖 bundle 内嵌件），且改任一份都要重签整包 ⇒ 签两次 + 一处漏签就 arm64 拒跑 |
| 图标 / RC | 1 个 `.rc`：`RT_GROUP_ICON` 16…256 + `VERSIONINFO`（§2:62）——**玩家看到的图标就是它**（本仓无 `SDL_SetWindowIcon`） | 外壳拿图标与 `VERSIONINFO`；内层要么 0 份（玩家看不到、但它才是"产品二进制"）、要么 2 份（版本号两个真源） |
| argv | 一个解析器吃两种入口：玩家无 argv（双击 / Finder）、dev 有 argv（`out\emulator-lift-aot.exe --present headless …`） | 外壳必须**转发** argv：win 要 `CreateProcessW` + 命令行 quoting（仓库已有一份 `splitCommandLine` 往返判据 `tests/gpu_batch.cpp:3246-3269`，这类坑是现成的）；mac Finder **给不了 argv**，`open --args` 与终端直跑又不一致 ⇒ 两套入口语义 |
| 调试 | 崩溃 / stderr / PDB / `.map` 都只有一份；`out/` 里跑的**就是**发行那一份 | 开发者跑内层、玩家跑外壳 ⇒ **外壳的代码路径 CI 从不执行**（与 §16「用户可见不变量」口径直接冲突）；两套 PDB / 两个 map 名（`/MAP` 名是写死的，`CMakeLists.txt:381`） |
| 构建时间 | 新增载入 ~200 行 + 界面 400–700 行进**已经存在**的那一次 LTO 链接（`CMakeLists.txt:952`） | +1 个 target 链接（外壳要画界面 ⇒ 也得链 SDL3 / freetype ⇒ **闭包 ×2**；不链就得再写一套原生控件）+ 打包阶段校验两套闭包 |
| 风险 | **静默漂移**：读到一份 `amayui.json` 就改行为（开窗 / 开音频 / 换存档目录），而开发与 161 条 CTest 全在同一条路径上 | **重复**：双份 DLL / 双份版本 / 双套路径解析 + 一个从未被测的发行入口；且内层 exe 的 `exeDir` 一旦变成 temp（若用 `RT_RCDATA` 解出来跑）⇒ `resources/`、`fonts/`、`scripts/`、配置**全部错位**，必须另加 `--resource-root` 或全绝对路径 |
| 关键前提 | 门必须成立：无发行标记 ⇒ 配置/界面子系统**一行不跑**（③ C1） | 内层 exe 的 DLL 搜索用的是**子进程 exe 所在目录**：要么复制 8 个 DLL 到内层目录，要么改 PATH / `SetDllDirectory` ⇒ 违反"解压即用、不写注册表、不改 PATH"（§2:60） |

**结论**：单二进制的唯一真实代价是"发行面缺陷会打到开发 + CI 面"，两段式的代价是"多一份从未被测的发行入口"。
后者更贵，且 mac 上"`.app` 主可执行文件本身还得能当 dev CLI 直跑"本来就只有单二进制一种形状。

## ② 副作用清单（每行：会变什么 → 必须加什么约束 → 怎么验证）

**S1 CTest / 开发运行（★ 最危险）**
- 会变：产品 exe 只被 **9 个测试体** spawn（约 65 处：`cli_aot_flags` 37 · `aot_overlay` 9 · `plugin_e2e` 7 · `aot_token_summary` 4 · `aot_quit_exit` 3 · `gpu_batch` 2 · 其余各 1），其余约 150 条 `add_test` 不经过 `main()` ⇒ 爆炸半径有界但**不可忽略**：`out/` 里放一份 `amayui.json`，这 9 个测试体的 present / audio / appdata / game_dir 全跟着变。
- 另一个坑：`cli_aot_flags` 把**子进程 cwd 钉到 temp**（`tests/cli_aot_flags.cpp:117-119`）——这**挡不住 exeDir**：按 `<exeDir>` 找配置时 temp cwd 完全无效。
- 约束：**M1 发行标记**（`<exeDir>/resources/manifest.json` 在场才认配置；它已是 §5 的必备件，不新增文件）· **M2 `--no-config`**（测试 helper 统一注入）· M3 界面触发同样受 M1 约束。
- 验证：把 `{"schema":1,"game_dir":"C:\\definitely-not-exist"}` 放进 `out/`，用 `--present headless` 跑：exit / stdout / stderr 必须与不在场时**逐字节相同**，且该文件 mtime 不变（没被读也没被写）。§10 三问全答"是"⇒ 这条配得上守卫。

**S2 缺省 `--present headless` 与配置 `present:"window"`**
- 会变：`present_mode` 缺省 `"headless"`（`aot_main.cpp:340`）、`audio_mode` 缺省 `"off"`（`:308`）、`sound` 缺省 `false`（`:315`）——它们**都没有 `_set` 标志**（全文件只有 `vfs_cache_mb_set` / `baseline_lift*` / `std_font_set` / `profile_slow_frames_set` / `present_driver_set` / `present_vsync_set` / `ui_input_set` / `present_screenshot_set` / `control_*_set`）。若在解析循环**之前**用配置播种这些变量：① 分不清"CLI 没给"与"CLI 给了缺省值"；② **env 层被压到 config 之下**——`:1176-1178` 是 `if (game_dir.empty()) game_dir = envOr(...)`，config 先把它填满 ⇒ env 永远不生效（直接违反 §4 的 CLI > env > config）。
- 约束（C3）：**解析完再分层**，新增 `present_set / audio_set / sound_set / exe_set / game_dir_set / appdata_set`；⛔ 不在解析之前播种。没给 `--present` 时 config 的 `window` **会**赢（玩家双击要窗口，这是设计意图）；开发者缺省仍 headless，**靠 M1 成立**，不靠"配置文件里别写 present"。验证 = dev 树两条 run（无 config / 有坏 config）指纹逐位相同；发行布局两条 run（`--present headless` vs 无 `--present` + config window）证优先级；`AMAYUI_GAME_DIR=…` + config `game_dir=…` 一起给 ⇒ env 赢。

**S3 mac 双击 vs 终端（同一个二进制）**
- 会变：入口两种。判据必须**只有**"关键键缺失/无效 ∧ 无 CLI/env ∧ 发行标记在场 ∧ 非 `--no-ui`"，⛔ **不看"是不是 `.app`"**（否则终端里直跑 `.app` 内二进制的人永远看不到界面，而 Finder 双击的玩家必须看到）。Finder 无 argv 但 `argv[0]` 仍是绝对路径 ⇒ `exeDirOf` 有值（`aot_main.cpp:60-64`），不受影响。
- 非交互判据（④ 问题 4）：**`--no-ui`（默认关 = 允许界面）+ 视频层不可用**。⛔ 不要用 isatty：mac Finder 没有 tty、win 双击是**控制台**子系统 exe（有 tty）⇒ 两个方向都判错。
- 验证：`SDL_VIDEODRIVER=dummy` + 发行布局 + 不给 `game_dir` ⇒ exit 2、不挂、stderr 一行指路（与今天的拒绝同形）。

**S4 RC / VERSIONINFO**
- 会变：单二进制 = 1 个 `.rc`（图标 + `VERSIONINFO`）进唯一 target，dev exe 也带同一图标与版本（纯外观）。两段式 = 外壳 1 份、内层 0–1 份，版本号变成两处。
- 约束：`FileVersion` 只能取自 `release/CHANGELOG.md` 版本节（§2:62）；`add_executable` **不加 `WIN32` 位**（控制台子系统是 `--help` 与 stderr 可见的前提）；多 target ⇒ 多一个 `/MAP` 名。验证 = 打包后 `(Get-Item AGE-CN.exe).VersionInfo.FileVersion` 与 CHANGELOG 版本节比对（§6 的不变量）。

**S5 DLL 依赖与查找顺序**
- 会变：**不变**。配置/界面不新增 DLL（SDL3 3.4.18 已链，`SDL_dialog.h`/`SDL_messagebox.h` 在场；freetype 已在；nlohmann 已作为 runtime 依赖被 8 个 TU 使用，header-only）。win 的"exe 目录优先"仍是"解压即用"的前提（§2:60）。
- 约束：⛔ 不 `SetCurrentDirectory(exeDir)`、⛔ 不 `SetDllDirectory` / 改 PATH；config 里的相对路径用**显式 `join(exeDir, ·)` 绝对化**，但 CLI 参数的相对路径**保持 cwd 语义**（`resolveExePath` 的 `corpus/assets/…` 与 `../../corpus/…` 依赖 cwd=out/，`aot_main.cpp:216-219`）。验证 = out/ 里 `--exe 相对路径` 仍命中、发行布局 config `exe:"resources/age/AGE.EXE"` 命中、`--dump-frame`/`--appdata` 相对路径仍按 cwd。

**S6 首启触发条件（zip 带空模板 ⇒ "文件缺失"永远不成立）**
- 会变：§2:49 的 zip **一定带** `amayui.json`（空模板）⇒ 若界面按"配置缺失"触发，它**永远不会弹**；玩家拿到的是 `game_dir` 空 ⇒ 第一次文件调用 `shimAbort`（`kernel32_file.cpp:747-748`），不是 exit 2。
- 约束：触发条件改成"**关键键未填/无效**"（`game_dir` 空，或目录不存在 / 不含 `AGE.EXE`，判据见 §4:121），⛔ 不是"文件不存在"。验证 = 只带模板的发行布局首启 ⇒ 弹窗（或 `--no-ui` 下 exit 2 + 指路），⛔ 不是 abort。

**S7 写配置的两个硬边界（mac 封条）**
- 会变：首次运行要**写** `<exeDir>/amayui.json`。win：只读介质 / `Program Files` ⇒ 写失败（§4:93 已定"明确报错"）。mac：文件在 `.app` **内部**（`Contents/MacOS/`）⇒ 写入改变 bundle 内容，`codesign --verify` 的封条失效（Apple 论坛：改 bundle 资源后 `spctl` 报 "a sealed resource is missing or invalid"；且"把非可执行文件放进 `Contents/MacOS`"本身就是签名问题的常见来源），重新评估时可能被判"已损坏"⇒ Finder 打不开。
- 约束（择一，必须在 §4 写死）：(a) mac 也写 exeDir，明确接受"封条失效"；(b) **推荐**：bundle 内只放**只读模板**，可写档落 `~/Library/Application Support/AmayuiCN/amayui.json`（`SDL_GetPrefPath`），优先级 CLI > env > 用户档 > bundle 模板 > 内置缺省——仍然只有**一个可写位置**，不构成第二真源。验证 = mac 上写入前后各跑一次 `codesign --verify --deep --strict AmayuiCN.app` 并记录（"封条会不会坏"的唯一判据，别靠推断）。
- ★ **2026-12-02 用户口径后此条作废**：mac 的**分发形态也是 zip（一个目录）**，`.app` 只装最小静态件，`amayui.json` 与 `fonts/` `resources/` 都放在 **`.app` 旁边的分发根** ⇒ 配置**永远在 bundle 外**，(a)/(b) 两个变体都不需要；封条自然不被玩家改动影响。
  唯一新风险：玩家把 `.app` 单独拖进 `/Applications`（丢了兄弟目录）⇒ 必须响亮报错"包不完整"，⛔ 不许静默用空资源跑。资源根规则见 `release-packaging.md` §3 的 `distRoot()`。

**S8 启动期 QJS（插件 schema）**
- 会变：若要"预执行 JS 拿 schema"，QJS 在 guest init 之前跑。`lift-qjs` 已是 STATIC 且 PUBLIC 链进 exe（`third_party/quickjs-ng/CMakeLists.txt:11`、`CMakeLists.txt:3226`）⇒ **不需要新库、也不需要第二个二进制**——这反过来支持单二进制。但 `plugin-config.json` 在 `<--appdata>/`，而 appdata 档正是界面要配的东西（`settings-model.md` Q3-2）⇒ **循环**。
- 约束：v1 界面只画静态宿主 schema（`settings-model.md` §Q3 结论）；预执行只允许在"配置已有效"之后，且 ⛔ 不让插件错误影响启动 / 退出码。验证 = 无 appdata / 无 `--plugin` 时界面写"无插件设置"且 exit 0；坏插件不让启动失败。

**S9 退出码与顺序（新失败类与旧失败类抢位）**
- 会变：坏配置 = exit 2，与"未知参数 exit 2""pin 不符 exit 2"同码。若配置在读 CLI 之前加载，坏配置会**遮住**未知参数错误，甚至遮住 `--help`（`--help` 在解析后立刻 `return 0`，`aot_main.cpp:822`）。
- 约束：顺序 = 解析 CLI → `--help` 返回 → 载入配置 → 分层解析 → 参数校验。`--no-config` 必须在**读文件之前**生效（就连"它坏了"也不报）。验证 = `out/amayui.json` 坏掉时 `--help` 仍 exit 0 且不读该文件；`--overlay`（已删 flag）仍报"未知参数：--overlay"（`tests/cli_aot_flags.cpp:379-386` 不许被配置错误文案顶掉）。

## ③ 判决 + 必备约束 + parity 判据

**单二进制成立**。必备约束（缺一条这个判决就不成立）：

- **C1 门**：`discoverConfig()` 在 `<exeDir>/resources/manifest.json` 不在场时返回 none，且**不读任何文件、不打印、不弹窗**（= dev 树今天的行为）。`argv[0]` 无分隔符 ⇒ `exeDir` 空 ⇒ 同样 none（先例：`--plugin` 的空 exe 根，`aot_main.cpp:926-930`）。
- **C2 开关**：`--no-config`（跳过发现，配置值全不参与）· `--no-ui`（不弹界面，缺键直接 exit 2 指路）· `--config <path>`（显式给一份，仍是 CLI 之下；这是唯一能在**不碰 `out/`** 的前提下测载入器的入口）。三者都必须进 `--help`（`cli-aot-flags` 会判）。
  > ★ **防混（2026-12-10）**：本节这些 `--config` / `--no-config` / `--no-ui` **都没有实现**，`--config` 更是已随 S1b-2 从产品面删除 ⇒ 今天给它们 = `未知参数` + exit 2。CLI 侧新增的是 **`--cli-config [path]`**：它预置的是 **CLI 启动参数**（JSON 里的 `args` 数组），⛔ 与 `amayui.json` / 配置载入器没有任何关系（见 `apps/emulator-lift/README.md` §4.6）。看到 `--config` 一律按"不存在"处理，⛔ 不要把它接回来。
- **C3 分层**：CLI > env > config > 内置，且 env 只对 `game_dir`/`exe` 存在（`:1176-1178`、`:210`），其余键没有 env 层；为此补 6 个 `_set`（见 S2）。⛔ 不在解析循环之前播种。
- **C4 坏配置**：exit 2 + 点名"哪个文件 / 哪个键 / 期望什么"，⛔ 不回落、⛔ 不换目录试（§4:121）。但 `--no-config` 下**完全无视**该文件。
- **C5 界面判据**：关键键缺失/无效 ∧ 无 CLI/env ∧ C1 成立 ∧ 非 `--no-ui` ∧ 视频层可用；关窗销毁必须在 `loadImage`（`aot_main.cpp:1218`）之前；无视频 ⇒ 不弹 + 一行指路 + 今天的 exit 2（⛔ 不做 stdin 交互提示：CI 上会挂）。
- **C6 写盘**：只写一个位置；失败 = 明确报错（win 只读介质 / mac 见 S7 的 (b)）。

**parity 判据（可执行，不是口号）**
- **P1**：dev 树（无标记）+ `out/` 里放一份**坏** `amayui.json` ⇒ 同一命令的 exit / stdout / stderr 与文件不在场时**逐字节相同**，文件 mtime 不变。这一条直接证明 C1。
- **P2**：发行布局 + `--no-config` + 显式 `--exe`/`--game-dir` ⇒ 语义指纹（exit + frames + `stop @ <EA>` + arena 三元组 + table misses，§12.6）与 dev 树同 argv **逐位相同** ⇒ 配置/界面是唯一 delta。
- **P3**：发行布局 + `--no-ui` + 缺 `game_dir` ⇒ exit 2 + 指路文案，**0 窗口、不挂**。

## ④ 对 `docs/03-emulator/release-packaging.md` §4 的具体改动建议

> ⚠ 本节 1–7 是**针对"单二进制"形态**给的；§⑥ 改判为两个 target 后，只有与 target 无关的条目仍适用 ——
> "位置 / 发现条件 / `--no-config`"三项已被 §⑥ 与 `release-packaging.md` §3·§4 取代（配置放 bundle 外的分发根）。

1. **替换 §4 第 1 段（`:93`）**：
   > **位置**：`<exeDir>/amayui.json`（win `<root>\amayui.json`；mac `Contents/MacOS/amayui.json`，**v1 只作只读模板**；
   > 可写档落 `~/Library/Application Support/AmayuiCN/amayui.json`，理由 = `.app` 封条与 `/Applications` 权限）。
   > **发现条件**：只有 `<exeDir>/resources/manifest.json` 也在场时才认这个文件（发行包必然两件都有；开发树 `out/` 没有 manifest
   > ⇒ **配置与界面一行都不跑**，行为与今天逐位相同）。`argv[0]` 不含分隔符（PATH 搜索）⇒ 同样不认。写不进去（只读介质）⇒ 明确报错，不静默降级。
2. **替换 §4 优先级那句（`:119`）**：
   > **与 CLI 的优先级**：`--flag`（最高）> 环境变量 > `amayui.json` > 内置缺省。环境变量只有 `AMAYUI_GAME_DIR` / `AMAYUI_INSTALL`
   > （`:1177-1178`）与 `LIFT_AGE_EXE` / `AMAYUI_AGE_EXE`（`:210`）两组，其余键**没有** env 层。实现必须先解析 CLI（给
   > `present`/`audio`/`sound`/`exe`/`game_dir`/`appdata` 各加一个 `_set` 标志）再分层，⛔ 不许用"变量是不是空"当"给没给"——
   > 那会让 config 把 env 压下去。
3. **新增（放在 `:121`"坏配置怎么报"之前）**：
   > **界面触发**：只在"`game_dir` 未填或无效（不存在 / 不含 `AGE.EXE`）∧ 无 CLI/env 提供 ∧ 发行标记在场 ∧ 未给 `--no-ui`
   > ∧ 视频层可用"时弹。⛔ **不是**"配置文件不存在才弹"——§2 的 zip 一定带空模板，按"文件缺失"判 ⇒ 界面永远是死代码。
   > 非交互环境（CTest / 脚本 / 无桌面）：`--no-ui`（默认关 = 允许界面）+ `SDL_Init(VIDEO)` 失败或 `SDL_VIDEODRIVER=dummy`
   > ⇒ 不弹、一行指路、走今天的 exit 2。⛔ 不用 isatty 判定（mac Finder 无 tty、win 双击是控制台 exe）。
4. **新增三个 CLI 入口（写进 §4 与 `usage()`）**：
   > `--no-config`：不读任何配置文件（诊断 / 发行布局里的自动化 / `dist/emulator` 冒烟）；`--config <path>`：显式给一份
   > （仍是 CLI 之下的缺省来源）；`--no-ui`：不弹设置界面。三者都在 `--help` 里。
5. **替换 §4 的 `amayui.json` 格式那句（`:95`）**：
   > **格式**：严格 JSON（**JSON 不支持注释**；模板里用 `"_readme": [...]` 写说明，载入器忽略一切 `_` 前缀键）。nlohmann 已在
   > 依赖里（header-only；runtime 里 `plugin_config.cpp:3` / `plugin_patch_index.cpp:3` / `control_ws.cpp:3` 已在用），但
   > `aot_main.cpp` 今天**没有** include 它——新 TU 要自己 include（"零新依赖"仍成立，依据换成这一条）。
6. **替换 §4 "设置界面"结论的第 4 条（`:143` 失败回退）**：
   > **失败回退**：任何时刻 `--game-dir` 都还能直接起（跳过界面）；⛔ 不许"猜一个目录先跑起来"。无视频层 / `--no-ui` /
   > 关键键缺失 ⇒ exit 2 + 一行指路（"用 `--game-dir`，或按 `安装说明.md` 填 `<exeDir>/amayui.json`"），⛔ 不等待输入。
7. **新增一段"开发/测试不变量"（放在 §4 末尾）**：
   > ① 开发树（无发行标记）永不读配置、永不弹窗；② CTest 里所有 spawn 产品 exe 的用例统一带 `--no-config`（helper 注入，
   > 不是逐条手写）；③ 两条判据：`out/` 里放坏 `amayui.json` ⇒ 行为逐字节不变（P1）；发行布局 `--no-config` ⇒ 指纹与 dev
   > 逐位相同（P2）。④ `--help` 与未知参数的 exit 2 必须在配置载入**之前**判（`aot_main.cpp:822` / 未知参数分支）。

## ⑤ 待核

1. **mac 封条**：~~写入 `Contents/MacOS/amayui.json` 后 `codesign --verify --deep --strict` 与 Finder 双击各是什么结果~~ **已由 §⑥ 的"配置放 `.app` 外（分发根）"解决**；仍需实测的是"玩家把 `.app` 拖进 `/Applications`、兄弟目录没跟过去"时的报错是否响亮。
2. **发行标记选谁**：`resources/manifest.json`（§5 已要求，零新增文件）vs 专用标记文件；若玩家删了 manifest，配置会"静默失效 ⇒ 永远首启"——必须有一条明确报错（"包不完整：缺 resources/manifest.json"）。
3. **appdata 缺省档**（§7-8 未裁决）⇒ 决定界面首启写什么档，也决定插件标准配置在 `install` 档下是否为空功能（`settings-model.md` §④）。
4. **插件 schema 预执行的归属**（另一个 agent）：若它坚持启动期跑 QJS，S8 的"appdata 循环"要先解；本节只保证"不需要第二个二进制"。
5. **`--config <path>` 是否进 v1**：我建议要（载入器唯一的可测入口，不碰 `out/`）；代价 = +1 flag + help 一行 + `cli-aot-flags` 的 help 判据。

---

## ⑥ 用户裁决（2026-12-02）：两个 target + 共享 core（**取代 §③ 的 C1/C5**）

> 原文：「我说是单二进制，但是是可以是两个 target。即，我们有 cli 和 gui 两个模式的构建产物，共同链接核心的静态库。
> 没有必要强行将两个发行模式拼在一起。另外，可以先按照 gui 模式下启动总是弹配置界面的形式来做，不然用户后续没有位置打开了。」

**形状**：`emulator-lift-aot`（CLI，开发 / CTest 用）· 新 GUI target（发行包入口，带配置界面）——
两者都链接现有的 `emulator-lift-core` / `emulator-lift-runtime` 静态库（`CMakeLists.txt:89` / `:132`）。
发行包里那个 exe / `.app` 的主可执行文件是 **GUI target**。

**相比"单二进制兼两模式"，问题消失的那部分**（这也是选它的理由）：

- ⛔ 不再需要**发行标记门**（§③ C1）：CLI target 天然不读配置、不弹窗；`out/` 里放什么都影响不到测试。
- ⛔ 不再需要 **`--no-config`**：CTest 与 dev 全部打 CLI target，一个字节都不变（§③ P1 自动成立）。
- GUI 可以**启动时总是弹配置界面**（用户给了这条口径）：这同时解决了 §③ C5 那个"空模板 ⇒ 界面永远死代码"的坑 ——
  不用再按"关键键是否缺失"拐弯，也顺带给玩家一个**事后改设置**的入口（之前没有）。

**必须新扛的三条**：

1. **core 抽口**：把 `aot_main.cpp` 的"解析 → 装配 → run"抽成**可复用入口**（例如 `int lift::aot::runApp(int argc, char** argv)` 或 options 结构），
   CLI main 只做 `return runApp(argc, argv)`。⚠ 抽口时要检查：全局/静态状态、`std::atexit`、signal/SEH handler、退出码、`--user-run` 锁的建立与释放
   （`aot_main.cpp:440` 一带）是否**可重复调用**（GUI 里"改设置 → 再跑一次"会调两次）。
2. **GUI target 自己要有 CI 覆盖**：否则就变成 §① 里"外壳的代码路径 CI 从不执行"的同款问题（只是规模小）。
   最低限度：一条 CTest 跑 GUI target 的**非交互**分支（`--no-ui` 或等价），断言 exit 码与 stdout 一行；⛔ 不要靠"人工点一下"。
3. **两套入口的共享不变量**：`--help` / 未知参数 / `--user-run` 锁 / 退出码映射必须走**同一份 core**（⛔ 不许 GUI 里再抄一遍）；
   `--present` / `--audio` 等 dev 参数**只在 CLI 有意义**，GUI 从配置读（但 core 的 options 结构要对两者都没歧义）。

**对 `release-packaging.md` 的连带改动**：§4 的"发现条件（`resources/manifest.json` 在场才认配置）"降级为**可选的防误用**（GUI target 不需要它）；
`--no-config` 从"必备"降级为"可选诊断"；`--no-ui` 仍建议保留（CI / 无视频层 / 玩家脚本化）；RC 图标与 VERSIONINFO 要挂在 **GUI target** 上。
