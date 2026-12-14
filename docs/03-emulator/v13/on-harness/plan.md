# v13「ON（D-ABI）实验」在 macOS 上重建 —— 计划 / 差异清单 / 第一次跑怎么判

> 落点：`.tmp/v13-onmac/`（全部不跟踪）。本文件是**计划与判据**，⛔ 不含任何“预计读数”。
> 环境：macOS arm64 · 单工作树 `main` · HEAD `948ad38e` · 构建树 `apps/emulator-lift/out`（唯一）。
> 只读证据的采样日期：2026-12-14（本机）。
>
> ⛔ 本轮**没有** configure / build / 跑游戏。本文件里的每个数字都标了出处：要么是**父级 2026-12-14
> 在本机的实测**，要么是 `docs/` 里已登记的读数（并标明那是 win32 的），要么是从源码读出来的**格式串**。

---

## 0. 一句话

win32 那套 `p35/iterate.ps1` 丢了没关系：它的**输入**（`aot/closure.txt` 的 EA 升序前缀）、
**形状**（configure → build → 全新 appdata 跑 boot-240 → 抽六个字段 → 比三态）和**判据**（`docs/03-emulator/
aot-function-abi-design.md` §12 第 13/16 轮的 oracle）都还在。本目录把它重写成两条 bash + 一份 `.mjs`：

| 文件 | 作用 |
|---|---|
| `roots.sh` | 从 `closure.txt` 生成 `prefix-N` / `plus-…` 根集文件（文法与 `--proto-dabi-file` 的解析器逐字节兼容） |
| `iterate.sh` | 一次 ON 迭代：configure（4 个 cache 覆盖）→ build → 全新 appdata 跑 → 抽指纹 → 写 `<Label>-result.txt` |
| `st-abi.mjs` | `%st` ABI=0 的静态读数（计划见 `st-abi-plan.md`） |
| `roots/` | `roots.sh` 的产物（`prefix-26/28/50/64/105/3376.txt` + `plus-26-434FA0-FB2.txt`） |

---

## 1. 日志文案：设计文档 vs 源码格式串 vs 平台

### 1.1 文档里的 `stopped @ 00498AE4` 是**缩写**，不是日志原文

真正打出来的那一行来自 `apps/emulator-lift/src/aot/aot_host.cpp:604`：

```c
std::fprintf(out, "stop      : %s @ eip=%08X（%s）%s%s\n", aotStopName(r.reason), r.ea,
             r.ok() ? "正常结局" : "非正常结局", r.detail.empty() ? "" : " — ", r.detail.c_str());
```

`aotStopName()`（`src/aot/aot_run.cpp:109-126`）把 `AotStop::Stopped` 映成字符串 `stopped`。所以绿档那行是：

```
stop      : stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）
```

⇒ **抽字段必须按 `stop` + `@ eip=` 抽**（本脚本抽 `stop_reason` / `stop_ea`），⛔ 不要 `grep 'stopped @ 00498AE4'`
这种把文档缩写当原文的写法（它在真日志里**永远不命中** —— `eip=` 被省掉了）。

同理，指纹的另外五行也各有格式串（都在 `aot_host.cpp`，且**只在 `--log-level info` 才打**，
门是 `run_app.cpp:1324` 的 `readout_detail = logConfig().level >= Info`）：

| 字段 | 格式串 | 出处 |
|---|---|---|
| `frames` | `frames    : %llu（present 计数；本臂 --max-frames=%u）` | `aot_host.cpp:655` |
| `table misses` | `table     : entries=%zu lookups=%llu hits=%llu misses=%llu %s` | `aot_host.cpp:680` |
| `arena` 三元组 | `region    : arena in_use=%u peak=%u surfaces=%zu heap_blocks=%zu` | `aot_host.cpp:684` |
| `insns` | `insns     : %llu（…）` | `aot_host.cpp:636` |
| shape | `amayui-cli: AOT 形状 LIFT_AOT_SHAPE="%s"（split=%d…）` | `run_app.cpp:2114/2133` |

⚠ `region` 行还有第 4 个数 `heap_blocks=`（文档的三元组没写它）。它**不在**指纹里。

### 1.2 mac vs win32：这一行**没有**平台分支

- `printRunSummary` 全函数没有任何 `#ifdef _WIN32` 或平台分支（`aot_host.cpp:587-760` 逐行看过）；
  `stop` / `frames` / `table` / `region` / `insns` 五行的**字节**在两平台应当相同（都是 UTF-8 输出，
  win32 侧 `initConsoleUtf8()` 把控制台码页设成 UTF-8，`run_app.cpp:475`）。
- **真正会不同的只有两处，且都不是指纹**：
  1. **stderr 上的系统噪声**：mac 会打 `TISFileInterrogator updateSystemInputSources …`、
     `Keyboard Layouts: duplicate keyboard layout identifier -17410.`、`Metal API Validation Enabled` 等
     （实测见 `.tmp/lead-phase0-mac/run.err` 的前 10 行）。win32 没有这些。
     ⇒ **⛔ 永远不要整份 diff 两平台/两跑的日志**，只抽字段。本脚本就是这么做的（`<Label>.log` 只留档）。
  2. `present` 行：mac 是 `driver=gpu-direct video=cocoa gpu=metal window=hidden`，
     win32 是 d3d9 那条。这行是**宿主读数**，不是语义指纹。

### 1.3 平台差异清单（其余项）

| 项 | mac | win32 | 影响判据？ |
|---|---|---|---|
| configure preset | `macos-arm64` | `windows-x64` | 否 |
| 可执行 | `./out/amayui-cli` | `./out/amayui-cli.exe` | 否（脚本用前者） |
| `--game-dir` | `../../links/install`（符号链接 → `dist/install`） | 同（§14.5 口径：只读复用 main 的 `dist/`） | 否 |
| 构建树 | `out/`（**唯一**，§12.3） | 同 | 否 |
| `out-user/` | 存在与否都不碰 | 用户体感产物 | 否 |
| `timeout(1)` | 有（homebrew coreutils，`/opt/homebrew/bin/timeout`） | 有（GNU） | 否 —— `iterate.sh` **不用**它，自带 `kill $自己起的pid` 看门狗 |
| bash | `/bin/bash` 是 3.2，PATH 里可能是 5.3 | n/a | 脚本按 3.2 写（无 `mapfile` / 关联数组 / GNU awk `strtonum`） |

---

## 2. arena / `table misses` 在 mac 上是否预期相同 —— **已核相同**

### 2.1 已核（父级 2026-12-14 本机读数，直接采信）

macOS arm64 / HEAD `948ad38e` / **OFF 默认档** / RelWithDebInfo / boot-240 / `--present headless`：

- `exit=0`
- `stop      : stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）`
- `frames    : 240`
- `region    : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6665`
- `table     : entries=35345 lookups=2235318 hits=2235318 misses=0`

⇒ **arena 三元组、`misses`、停点 EA、`frames` 四项与 win32 的 oracle 逐项相同。**
所以 `plan.md` 这一节不写“可能不同”，只写**为什么它本来就该相同**（下面的判据说明留着，
因为下次换 HEAD / 换档位时要重新推）。

### 2.2 为什么“本来就该相同”的判据（可再校验）

- **arena 是 guest 内存口径**：`region : arena` 读的是 `surfaces_.bytesInUse()/peak()/surfaceCount()`
  （`aot_host.cpp:684`），而 `surfaces_` 是 guest 可见 surface 堆的账本（`docs/03-emulator/design-notes.md`
  的 256 MiB 容量段）。**guest 分配多少 ⇒ 账本就记多少**；宿主走 metal 还是 d3d9 不改变 guest 的
  `CreateTexture/DrawIndexedPrimitive` 序列 ⇒ 同一个 `--max-frames` 下应有同一组数。
  ⚠ 反例警戒（不是平台差，是**口径差**）：`.tmp/lead-phase0-mac/run.log`（2026-12-11，120 帧 +
  4 个插件）读到的是 `arena in_use=118762248 peak=118762248 surfaces=30`。**它不是反例**：
  帧数不同（120 vs 240）+ 有插件 ⇒ 轨迹不同。⇒ 判据永远是“**同帧数、无插件、同 HEAD** 的两跑比”。
- **`table misses=0` 是语义判据**：green run 里一次 miss 都不该有 —— miss 意味着派发到一个
  `lift_table.inc` 里没有的 EA（`aot_dispatch.h:92` 的口径），那会当场变成 `decode-error`。
  ⇒ 只要 `exit 0` 且停在 `max-frames`，`misses` 必然是 0；它是**交叉核对**项，不是独立观测量。
- **`entries=` 不是指纹**：它是派发表项数，随闭包/生成形状变（2026-12-11 的 mac 日志是 `35224`，
  2026-12-14 的 mac 读数是 `35345` —— 同一台机器、不同 HEAD）。⛔ 不要拿它当平台差或回归。

### 2.3 仍未核的项（本轮**没有**读数，也不许写成结论）

| 项 | 为什么未核 | 怎么核 |
|---|---|---|
| ON 档的 `proto-dabi: specialized=… skipped=… of …` | 生成器**构建期**输出，只在 ON build 里存在（`lift_gen_emit.cpp:11846`） | `iterate.sh` 的 `dabi_*` 字段 |
| ON 档的构建耗时（8 分片 `-O2 -flto`） | 见 §3 | `build_seconds` |
| ON 档能不能在 mac 上跑绿 | 这正是本轮要问的 | 三态 oracle |
| ON 档的 `heap_blocks` / `insns` | 不在指纹里（`insns` 有 ~0.2% 抖动，§12.6） | 只记录，不判 |

---

## 3. ON 构建的时间预期（怎么观测，而不是“预计几分钟”）

**形状**（读源码钉死，不是猜）：

- `LIFT_AOT_CLANG_FLAGS = -c -O2 -flto` 是**唯一**形状（`src/gen/CMakeLists.txt:79`），configure 期
  有 `FATAL_ERROR` 钉着（`:105-111`：必须恰好这四个 token，且拒 `-O0/-O1/-Os/-Oz/-flto=thin/llc`）。
- `LIFT_AOT_SPLIT=8` ⇒ 8 份 `lift_aot.partNN.ll`，每份一条 `clang -c -O2 -flto`（`:320-323`），
  互不依赖 ⇒ ninja 天然并行。
- 生成那一步是一条 `add_custom_command`：`emulator-lift-gen --closure-gate --split 8 …`（`:307-314`）。
- **改 cache 必然让生成那一步重跑**：`--proto-dabi-file <path>` 是**拼进 COMMAND** 的
  （`src/gen/CMakeLists.txt:229-231`），路径一变 ⇒ build.ninja 里的命令行变 ⇒ 该 custom command 变脏
  ⇒ 8 份 `.ll` 全部重生成 ⇒ 8 次 `clang` 全跑 + core 重链。（这也是为什么发射器注释里特意说
  “⛔ 不用 C++ 宏：COMMAND 变了 ninja 才会重新生成”，`:182-184`。）

**观测方式**（全部落在 `<Label>-result.txt`，不靠记忆）：

- `configure_seconds` / `build_seconds`：`iterate.sh` 用 `date +%s` 卡的两段墙钟。
- 分段归属看 `<Label>.build.log`：`lift-aot: closure-gate + roots/PE -> …` 的 COMMENT 行、8 条
  `lift-aot: … .ll -> .obj (clang -c -O2 -flto …)`、以及链接行。
- **对照口径**（都是 win32 的已登记读数，⛔ 不是 mac 的预期值）：`docs/03-emulator/aot-function-abi-design.md`
  §12 第 10 轮记过 split=1（全闭包单文件）`278 s`；§3.8 的 P2b 记录里 `clang` 段从 `120.7 s → 21.6 s`
  是拆 8 份的收益。父级 2026-12-14 的口径：**cache 从 OFF 翻到 ON 时 `lift-aot` 那几步会全跑，
  ~10 分钟量级**；纯增量（不改 cache）会很短。
- `iterate.sh` 顺带记 `ir_parts`（`.ll` 份数）、`ll_newest_mtime`（最新一份 `.ll` 的 mtime）
  ⇒ 能直接看出“这一趟到底重生成没重生成”。

⚠ **两个会让人把时间花错的地方**：

1. **`DEPENDS` 里没有根集文件**（`src/gen/CMakeLists.txt:310`：只列 `emulator-lift-gen` /
   `closure.txt` / AGE.EXE / `intrinsics.txt`）⇒ **原地改根集内容不会触发重生成**。
   `iterate.sh` 因此：① 每个 N 用**不同路径**；② 构建后检查每份 `.ll` 的 mtime 不早于根集文件，
   早于就**不跑**（`oracle=stale`）——这是把 CTX §6.2 的 mtime 坑变成机器判据。
2. 换根集会让 **core 重链**（8 个 `.obj` 全变）⇒ 每档都接近一次“准全量”。所以 **26 → 50 → 64** 这种
   递增不要指望增量便宜；一次跑完再决定下一档。

---

## 4. 资产是否齐（本机实测，2026-12-14）

| 资产 | 检查命令 | 读数 |
|---|---|---|
| 游戏安装树 | `du -sh dist/install` | **7.5G**；顶层 492 个 `*.BIN`；`AGE.EXE` 在（1,007,104 B） |
| `links/install` | `ls -l links/install` | `-> ../dist/install` ✓ |
| AOT 执行源（pin 的对象） | `ls -l corpus/assets/age/` | `AGE.EXE__dumped.sectfix.EXE`（1,746,944 B，`sha256=1937f086…b3b134`，与 `.tmp/lead-phase0-mac/run.log` 的 `image` 行一致） |
| 反汇编语料 | `ls corpus/disasm/files/` | 4 件：`AGE.EXE__dumped.sectfix.EXE.{c,lst}` + `AGERC.DLL.{c,lst}` ✓ |
| 两份宿主字体 | `ls -l corpus/assets/fonts/` | `Amayui-CN_cnjp.ttf`（24,133,900 B）+ `Amayui-CN_cnjp-Bold.ttf`（23,978,368 B） ✓ |
| 字体路径是否编进二进制 | `apps/emulator-lift/CMakeLists.txt:149` | `LIFT_HOST_FONT_PATH = <repo>/corpus/assets/fonts/Amayui-CN_cnjp.ttf`（**绝对路径**，configure 时定死） |
| 构建产物 | `ls -l apps/emulator-lift/out/amayui-cli` | 在（35,400 B 的 CLI 入口；`out/amayui-core.map` 4.4 MB 在），`out/aot/lift_aot.part00..07.ll` 8 份都在 |
| 生成器/派发表/pin | `ls out/aot/{lift_table.inc,lift_pin.h,lift_aot.split.txt}` | 都在（`split.txt` 头注：8 分片 + 每片 sha256） |

⚠ **`dist/install` 里没有 `data/` 和 `fonts/` 子目录** —— 这不是缺资产：安装树是 AGE 的**平铺**布局
（492 个 `*.BIN` 在根），宿主字体走的是 `corpus/assets/fonts/`（编进二进制），不是安装树。
⛔ 别照 `docs/03-emulator/scripts/*.md` 里的 `dist/views/data/…` 去找运行期素材 —— 那是**脚本分析**
的语料路径（`dist/views`，85 MB），不是 boot 的输入。

`iterate.sh` 在跑之前把这四条硬检查一遍（`links/install` / `dist/install` / 字体目录 / 可执行），
缺任一条就 `die`（exit 2），⛔ 不会“跑到一半才发现”。

---

## 5. 命名：`prefix-N` 与 `plus-…` **必须分开**

| 名字 | 内容 | 用途 |
|---|---|---|
| `prefix-26` | `closure.txt` 的 EA 升序**前 26** 个（末位 `0x004034C0`） | 设计 §12 第 13 轮的**最小复现集**：25 根绿 + 第 26 根 `0x004034C0` 立刻红 |
| `prefix-28` | 前 28（末位 `0x00403630`，含 `0x00403500` / `0x00403630`） | 纯机械前缀档；**不是** S0 的 28 根 |
| `prefix-50` | 前 50（第 50 个 = `0x00405730`） | 第 16 轮的边界：48/49 绿、**50 立刻红**（当时停 `0x00407D19`） |
| `prefix-64` | 前 64（末位 `0x00407FD0`） | 64 档（与 50 停同一 EA，但派发数 63,594 ≫ 325 ⇒ **不单调**） |
| `prefix-105` | 前 105（末位 `0x0040CAD0`） | 105 档（第 17 轮：穿过 `0x407D19` 后**新的红**，host WRITE fault `0x08800000`；S5b 的 done_reason 说 105 在 HEAD 上已绿） |
| `prefix-3376` | 全闭包 | 全量 rollout（`specialized=1942 skipped=1434 of 3376`，**未跑绿**；split=8 全闭包还有生成器空指针的已知缺口） |
| `plus-26-434FA0-FB2` | 26 前缀 + **特挑** `0x00434FA0` / `0x00434FB2`（都在 `closure.txt` 的 845/846 行，`why: indirect-entry`） | **S0 的 28 根集**（`r-g26-plus-434FA0-FB2.txt`）：`specialized=26 skipped=2 of 28`。用 `prefix-28` 会得到 `20/8` ⇒ **假红**（CTX §6.1） |

⚠ `closure.txt` 现在有 **3,376** 个 EA（`roots.sh` 自检：第 26 个 `0x004034C0`、第 50 个 `0x00405730`，
与设计 §12 第 13/16 轮逐字吻合）。`roots.sh` 断言严格升序 —— 哪天它不再升序，`prefix-N` 就失去定义，
脚本会当场停下（⛔ 不静默照抄）。

---

## 6. `iterate.sh` 的形状与**一处必须偏离任务书的地方**

### 6.1 形状（与任务书一致）

```bash
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-26.txt --label x26
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-50.txt --label x50 --stats
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore     # 收工：把 out/ 放回 OFF 产品档
bash .tmp/v13-onmac/iterate.sh --parse-only <log> --label reparse    # 只从留档 log 重出 result（不构建）
```

内部顺序：`configure`（4 个 cache 覆盖）→ `cmake --build out` → **全新 appdata**
（`.tmp/v13-onmac/appdata-<Label>-<pid>`）→ 跑 → 抽字段 → 写 `<Label>-result.txt`。
跑的命令就是设计 §11 / 父级实测那条：

```bash
./out/amayui-cli --game-dir ../../links/install --appdata <私有> --present headless \
  --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
```

（`--present headless` 父级已在 mac 二进制的 `--help` 里确认；本机 `--help` 也复核过：
`--present headless|window|auto`、`--skip-logo`、`--audio off|sdl`、`--max-frames`、`--time-limit`、
`--log-level` 全在。）

### 6.2 ⚠ 偏离：`LIFT_AOT_PROTO_DABI_SKIP` 默认取 **ON**，不是任务书里的 `OFF`

任务书给的 configure 行是 `… "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" …`。**那一条会让 ON 构建直接红**，
而且与设计里登记的五档读数**互相矛盾**：

1. `LIFT_AOT_PROTO_DABI_SKIP=OFF` 时，**被选中但形状不支持**的 root（x87 / SSE / fs-gs / shim 桩页 /
   host hook / 多 entry …）会让整趟生成 `fail()` ⇒ 生成器非 0 ⇒ **build 红**
   （`cmake/options.cmake:117-125` 的注释原文：“缺省 **OFF** ⇒ 那些形状仍然硬失败”；
   设计 §12 第 7 条 2026-12-13 那条实测就是 `proto-dabi: … [x87 @ insn 0x4C1FF2] @ 0x004C1EA0` 硬错）。
2. `proto-dabi: specialized=N skipped=K of M` 这行**只在 skip 开时**才打：
   `reportProtoDabiCoverage()` 第一句就是 `if (!ir_target.proto_dabi_skip_unsupported) return;`
   （`src/gen/lift_gen_emit.cpp:11840-11846`）。
3. 而设计里 26 / 28 / 50 五档的读数全都是 `specialized=… skipped=… of …` 的形状
   ⇒ **那些读数只可能来自 `_SKIP=ON` 的构建**。

⇒ `iterate.sh` 的默认是 `--skip=on`（= `-DLIFT_AOT_PROTO_DABI_SKIP=ON`），
想复现“SKIP=OFF 的硬失败面”用 `--skip=off`（那条**必然** build 红，`verdict=build-failed`，属预期）。
🔎 这条是“任务书与代码/读数不符”的唯一一处，已在交付里点名；其余 `--proto-dabi` 相关口径全部与源码一致。

### 6.3 结果文件长什么样

`<Label>-result.txt` 一行一个 `key=value`（顺序固定 ⇒ 可 `diff` 两份）。关键键：

```
label / mode / when / host / git_head / git_dirty
roots_file / roots_sha256 / roots_count / max_frames / cmake_args / skip
configure_exit / configure_seconds / build_exit / build_seconds
dabi_line / dabi_specialized / dabi_skipped / dabi_of / dabi_skip_reason_lines
ir_d_bodies / ir_thunks / ir_seam / ir_parts / stale_artifacts / ll_newest_mtime
appdata / run_cmd / run_exit / run_seconds / run_hard_timeout / run_hard_killed
shape / stop_line / stop_reason / stop_ea / frames
arena_in_use / arena_peak / arena_surfaces / heap_blocks
table_entries / table_lookups / table_hits / table_misses / insns / proto_dabi_stats
oracle / verdict / log
```

`oracle` = 三态（`green` / `wrong` / `crash`，设计 §12 第 13 轮的 oracle）+ 三个非三态的显式档
（`build-fail` / `stale` / `n/a`）。`verdict` 是更细的那一层（`ok` / `wrong-stop` / `time-limit` /
`decode-error` / `crash-exit-N` / `unimplemented-stop` / `trap-slot` / `resource-exhausted` / `hard-timeout` …）。
判据优先级：`build-fail` > `stale` > `hard-timeout` > `crash` > `green/wrong`。

**三条内部不变量**（脚本自己核，红了就是“别信这次读数”）：
1. `dabi_specialized + dabi_skipped == dabi_of`（生成器自己也断言这条，`lift_gen_emit.cpp:11849-11856`）；
2. `ir_d_bodies == dabi_specialized`（`@g_<EA>_s` 的 define 数应等于“发射器认为切了几个”）；
3. `ir_seam >= 1`（ON 档 `runApp` 靠 `@lift_call_guest_sync` 的接缝判“不是静默退回旧路”，
   缺了就是启动 `exit 2`，`run_app.cpp:446-459`）。

---

## 7. 第一次跑该怎么判

### 7.1 先看四条“根本不该跑”的红（不是回归）

| 症状（在 `<Label>-result.txt` / `.build.log` 里） | 归因 | 处置 |
|---|---|---|
| `build_exit≠0` + `error:` 里带 `clang` / `-flto` / `link` | 工具链 / 平台 | 看 `.build.log` 尾部；这是**平台差**，⛔ 不要动根集 |
| `build_exit≠0` + `proto-dabi: … [x87 …] / segment register access / …` | `--skip=off` 或该根真的不支持 | 用 `--skip=on`（默认）重跑；跳过的是**覆盖缺口**，不是回归 |
| `verdict=stale-artifacts` | 根集原地改过（ninja 不跟踪它的 DEPENDS） | 换文件名 / 重生成根集；⛔ 这次读数作废 |
| `run_exit=2` + 启动就停 / `[sync-call] … 接缝缺失` / `没有生成物` | ON 生成物缺接缝 / AOT stub 档 | 查 `ir_seam`；`shape=stub` 说明 configure 没找到 clang 或 AGE.EXE |
| 跑起来就 `exit 2` + `--game-dir` 打不开 / preflight 报缺 | 资产 | 见 §4 的四条硬检查 |

### 7.2 再看三态（这一档才是“实验”）

| oracle / verdict | 含义 | 下一步 |
|---|---|---|
| `green` / `ok` | `exit 0` + `stopped @ eip=00498AE4` + `frames=240` | 与父级 OFF-240 基线**逐字段相同**（arena / misses / stop EA / frames）⇒ 26 根在 mac 上绿 |
| `wrong` / `wrong-stop` | 停在**别的** EA（`stop_ea≠00498AE4`） | 先看 `stop_ea` 是不是已知的边界（`00407D19` / `004947CA` / `0040C8D5`）；是 ⇒ 真回归（§12 里那些已知红）；不是 ⇒ 新的平台相关点 |
| `wrong` / `time-limit` | 180 s 内没到 240 帧（`stop_reason=time-limit`，exit 仍是 0） | **不是绿也不是回归**：先量 OFF 同参数是不是也 time-limit（是 ⇒ 平台慢；不是 ⇒ ON 侧慢到卡住） |
| `crash` / `decode-error` / `crash-exit-3` | 崩（`decode-error` 或 guest fault `_Exit(3)`） | 与设计 §12 第 13–16 轮同形（`decode-error @ 0x……` 随机 EA）；**先排除** `ir_seam=0` / `stale=1` |
| `build-fail` / `crash-exit-4` / `crash-exit-6` | 构建红 / host 深度 / 收口超时 | 前两条归工具链，第 3 条是 `LIFT_AOT_HOST_DEPTH_GUARD`（本档 OFF，不该出现） |

### 7.3 红的时候怎么分三类（顺序很重要）

1. **资产缺**（症状：跑不起来 / 0 帧 / 打不开 `.lst` / 缺字体）。
   判据：`run_exit=2` 且 `.log` 里有 preflight / `--game-dir` / 字体 / `no generated artifacts` 字样；
   或 `shape=stub`。⇒ **与 ON 无关**，修资产再来。
2. **平台差**（症状：**构建**就红，或 `dabi_specialized` 与 win32 的登记读数不同，
   或 `ir_seam=0`）。
   判据：**先看构建期再看运行期**。`specialized` 是生成期确定性计数，与负载无关
   ⇒ 它与 win32 的 `24/2`（26 根）/ `45/5`（50 根）不一致，就说明**生成器在 mac 上选了不同的集合**
   （`--target` 属性 / clang 版本 / x87·SSE 判定），那时**还没轮到语义**。
   同理 `Trap` 类停机（`unimplemented-slot`）在 mac 上更容易出现在“已注册槽的形态没实现”这条——
   那是 shim 面，不是 D-ABI 面。
3. **真回归**（症状：构建绿、`specialized` 与 win32 一致、OFF-240 基线在本机绿，**只有 ON 档**
   停在别的 EA / 崩）。
   判据：**同一台机器、同一个二进制形状、同一个负载**下 OFF 绿 / ON 不绿 ⇒ 差额只能来自 D-ABI。
   这时才有资格说“D-ABI 在 mac 上有语义问题”，并且应当把 `stop_ea` + `dabi_line` + `verdict`
   一起登记（不要只登记“红了”）。

⚠ **判别顺序的硬理由**：`specialized` 是**构建期**的（与负载无关），停点是**运行期**的（与负载有关）。
先钉构建期，才能把“集合没切对”和“切对了但语义错”分开；否则你会拿一个“其实没切到目标根”的
构建去解释一个停点。

### 7.4 第一次跑的**必做**对照（缺了它，任何红都归不了因）

- **OFF-240 基线**：父级 2026-12-14 已在本机跑过（§2.1），**直接引用**即可，不必重跑。
  ⚠ 但它的 `entries=35345` / `heap_blocks=6665` 只对**那个二进制**成立；如果之后 `out/` 被重建过
  （换 HEAD / 换 cache），先重跑一次 OFF-240 拿新基线，再比 ON。
- **`--stats` 只在你需要计数时开**（`LIFT_PROTO_DABI_STATS=1`）：它多打一行 `proto-dabi: dispatches=…`
  + 4 行 `proto-dabi-ctx:`。这行的**绝对值不是判据**（设计 §11 记过 boot-240 的 dispatch 在
  77,388–77,430 之间抖）。默认不开，让日志小一点。
- **不要用 `insns` 当判据**（~0.2% 墙钟抖动，§12.6）；**不要整份 diff 日志**（mac 的 stderr 噪声）。

---

## 8. 收工纪律

1. `iterate.sh` 跑完 `out/` 是 **ON 档**（cache 里 `LIFT_AOT_PROTO_DABI_FILE` 非空）。
   ⇒ 收工前必须 `bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore`，
   并核对 `grep '^LIFT_AOT_PROTO_DABI' apps/emulator-lift/out/CMakeCache.txt` 两个值为空。
   （`out/` 是**唯一**构建树，§12.3；留着 ON 会让别人以为产品档坏了。）
2. ⛔ 全程不碰 `apps/emulator-lift/out-user/`。
3. ⛔ 不 `pkill` / 不按名字杀进程；脚本唯一的 kill 是它自己起的 pid，且杀之前
   `node tools/experience.mjs status` + `ps -p` 复核命令行（AGENTS §17）。
