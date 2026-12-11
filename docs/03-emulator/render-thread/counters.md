> ★ **入库说明（2026-12-11）**：本文件是 `.tmp/aot-efficiency/` 工作稿的入库版，服务于
> `REQ-01M9G4P5HTZKBNAWW5BD21F9HC`。原始运行日志 / 命令输出 / SDL 解包在本地 `.tmp`（gitignored）；
> 正文的读数与命令都能按文中命令重建。⛔ 不要把 `.tmp` 路径当长久引用。
>
> 状态：**窗口计数审计**：结论 = 第 2 条已满足（0 行代码）；含 `lift-profile-split` / 836 ms 的出处考。
# REQ-01M9G4P5HTZKBNAWW5BD21F9HC 第 2 条审计：window-level dispatch counters

> 审计日期 2026-12-11 · **只读审计**（未改代码、未构建、未运行二进制、未碰 `out-user/`、未 commit）。
> 代码树 = `E:\Projects\amayui-re-dev`（dev，HEAD `00997fff`，工作树干净）；
> 真相树 = `E:\Projects\amayui-re`（main，HEAD `00997fff`）。
> 下文行号都对这两个树的 `00997fff`；符号名是锚，行号只作定位辅助。

---

## 0. 结论（先给判据）

**第 2 条状态 = 已满足（计数面）。本轮不需要新增计数器，0 行代码。**

两类计数今天都已经在窗口上：

1. **派发数**
   - `AotWindowProf::dispatch_window_calls`：**窗口内精确派发数**，由 `prof_.dispatch_calls` 在
     `AotHost::beginWindow` / `endWindowText` 上快照、差分得到（`aot_host.cpp:1374`、`:1430`）；
     头文件自己写着“本窗口**精确**派发数（`dispatch_calls` 差分）”（`window_prof.h:89`）。
     闸门是 `prof_.on`（即 `--profile`）：**开 `--profile` 时精确，关档时为 0 且整块输出不调用**。
   - `AotWindowProf::iter`：**窗口内精确迭代数**，在 `AotHost::run` 的每个块边界无条件 `++`
     （`aot_run.cpp:712`），**不依赖 `--profile`**；窗口表头已经打印 `iter=`
     （`window_prof.cpp:150-157`）。`window_prof.h:93` 的字段注释就是
     “窗口内经过的派发迭代数（lift + shim）”。
2. **trampoline 区间数**
   - 本仓的 “trampoline” = `AotHost::run` 的块边界 `for(;;)` 循环（`aot_run.cpp:697-989`；
     `aot_dispatch.h:5` “trampoline 手里只有下一个 guest EA”）；一次迭代 = 一次块边界
     round-trip = 一个 trampoline 区间。所以 **区间数就是 `iter`**，已经在窗口表头里。
     ⚠ 一次迭代**通常**是一次 `lift_cc_*` / shim 派发，但合成 EA 泵的 `Handled`/`Stop`
     （`aot_run.cpp:771-780`）、dev 控制层/`--until` 的 break（`:748-750`、`:784-786`）、
     收口那次 lookup miss（`:934-958`）也会计入 `iter` 而没有派发 ⇒
     **`dispatch_window_calls ≤ iter`**，等号只在窗口内没有这些事件时成立。
   - `lift_dyn` 尾调用另有**精确**计数：`::liftDynCalls` 在 `lift_dyn` 入口 `fetch_add`
     （`lift_abi.cpp:798-801`，闸门 `liftDynCountOn`），窗口 begin/end 快照
     （`aot_host.cpp:1369` / `:1423`），表里打 `lift_dyn : N 次`（`window_prof.cpp:213-215`）。
     ⚠ 它不是“trampoline 区间数”，而是**不回 trampoline 的尾调用入口数**（S7，见
     `lift_abi.h:178-195`）。

**时间线证据（说明“约 15 行”是需求单的旧估计，不是新缺口）**：
`dispatch_window_calls` + `window-dispatch-top` 由 `005a02bd`
（*feat(profile): 窗口级 EA 派发计数（`--profile` 收尾按窗口打 top-20）*，2026-11-24）实现；
窗口桶与 `lift_dyn` 快照更早（`232bb4bc`，2026-11-17）。需求单 `55589369` 是 **2026-12-10**
才登记的。⇒ 需求单写“约 15 行”时没有核对现状（或把它当成了待做项）。

**唯一非计数缺口（表达层，不是数据层）**：不开 `--profile` 的窗口表里，`iter=` 这个数
**没有“dispatch”字样**；明确的 `N 次派发` 行只在 `--profile` 的 `window-dispatch-top` 里出现。
如果验收人要求“不开 `--profile` 也必须看到 `dispatch=` 字样”，那只是给现有 `w.iter` 加一行
标签（见 §3.2），不是新计数器。**不建议为它改代码**：会改 stdout 金样，且不增加任何信息。

---

## 1. 现状盘点：窗口 begin/end 到底记了什么

### 1.1 开窗 / 收窗的落点（先纠正一处容易看错的地方）

- AOT 的窗口**不是** `src/aot/window_profile.*` 驱动的。`window_profile.h/.cpp` 里的
  `WindowProfiler` 是**已退役解释器**的区间 profiler，今天只剩 `tests/seh.cpp:45,337` 用它测影子栈
  （`rg 'WindowProfiler|window_profile\.h'` 的命中只有它自己 + `seh.h:49` 注释 + `tests/seh.cpp`）。
- AOT 的窗口账是 `src/aot/window_prof.*` 的 `AotWindowProf win_`（成员声明
  `aot_host.h:640`）；开/收窗在 `AotHost::beginWindow`（`aot_host.cpp:1351-1415`）/
  `AotHost::endWindowText`（`:1417-1463`）/ `endWindow`（`:1465-1471`）。
  未闭合的窗口由 `run()` 收口路径补收（`aot_run.cpp:1052-1061`，`endWindow()`），
  所以“只 `profile_begin` 不 `end`”也会打表（不静默丢数据）。
- 开窗的**唯一入口**是 `host.profileBegin` 桥：`AotHost::uiHostOps()`（`aot_host.cpp:1473-1478`）
  → `uiProfileBeginThunk`（`:1480-1495`）→ `beginWindow`；消费者是 `PluginHost::profileBegin`
  （`plugin_host.cpp:1129-1136`）与 QJS `host.profileBegin`（`script_quickjs.cpp:1256-1303`）。
  现成场景 = `scripts/plugins/routes/scenario-fellow-switch.ts:201/218`（6 个窗口）。
- ⚠ `InputScript::takeProfileBegin/takeProfileEnd`（`input_script.cpp:620-633`）在 AOT 侧
  **没有消费者**（`rg takeProfileBegin` 只有声明/定义）；且 `--input-plan` 已退役。
  ⇒ `measurement.md` M-12 末尾“怎么量：`--input-plan <plan>`”与 README §4.3.0 的示例是**旧口径**，
  不能拿来做本轮复现命令（见 §5）。

### 1.2 逐字段（符号 · 文件行 · 闸门 · 精确性）

闸门记法：`win` = `win_.on`（且构建是 `LIFT_INSTRUMENT=ON`，`AotHost::beginWindow` 在
`aot_host.cpp:1353-1359` 对 OFF 档**响亮拒绝**）；`prof` = 还要求 `prof_.on`（`--profile`）。

| 字段 | 写入点（符号 / 文件行） | 闸门 | 精确 / 采样 |
|---|---|---|---|
| `label` | `AotHost::beginWindow` `aot_host.cpp:1365` | win | 精确 |
| `t_open_ns` | `beginWindow` `aot_host.cpp:1366` | win | 精确（steady_clock） |
| `t_close_ns` | `AotWindowProf::closeEdges` `window_prof.cpp:191` | win | 精确 |
| `insns_open/close` | `beginWindow` `aot_host.cpp:1367` / `endWindowText` `:1421`（`cpu_.insns`） | win | 精确 |
| `frames_open/close` | `aot_host.cpp:1368` / `:1422`（`presenter_.frameCount()`） | win | 精确 |
| `liftdyn_open/close` | `aot_host.cpp:1369` / `:1423`（`::liftDynCalls`） | win | 精确；计数本身只在 `liftDynCountOn` 时 `++`（`lift_abi.cpp:800-801`） |
| `dispatch_open`（EA→样本数快照） | `beginWindow` `aot_host.cpp:1373-1380`（`prof_.dispatch_by_ea`） | **prof** | **采样**（1/4096，见 `AotProfile::kDispatchStride` `aot_host.h:247`） |
| `dispatch_open_calls` | `aot_host.cpp:1374`（`prof_.dispatch_calls`） | **prof** | 精确累计值 |
| `per_shim_ns/calls` | 分配 `aot_host.cpp:1383-1385`；每次 shim `aot_run.cpp:887` | win | 精确（每次 shim 2 次取时） |
| `iter` | `aot_run.cpp:712`（`++win_.iter`，块边界每迭代一次） | win | **精确**（不依赖 `--profile`） |
| `sampled` | `aot_run.cpp:716` | win | 精确（“取了时的迭代数”） |
| `lift_ns` | `aot_run.cpp:970` → `noteLift`（`window_prof.h:164-168`） | win | **采样** 1/64（`sampleDue`，`window_prof.h:150`；字段注 `:97`） |
| `boundary_ns` | `aot_run.cpp:892/964` → `noteBoundary`（`window_prof.h:152-163`） | win | **采样** 1/64 |
| `first_a_ns / last_c_ns / have_first` | `noteBoundary` / `noteLift`（`window_prof.h:159-167`） | win | 精确（算 `partial` 的边沿） |
| `shim_ns / shim_calls` | `noteShim`（`window_prof.h:170-180`），调用点 `aot_run.cpp:887` | win | **精确** |
| `partial_ns` | `closeEdges`（`window_prof.h:190-200`） | win | **精确** |
| `present_*` | `logPresentedFrames` 里 `win_.notePresent`（`aot_run.cpp:459`；实现 `window_prof.h:181-187`） | win | 精确（来自 `presentBreakdown()`，零额外取时） |
| `clock_read_ns / span_overhead_ns` | `beginWindow` `aot_host.cpp:1386-1412` | win | 仪器自校准（`instrument` 行） |
| `dispatch_window_calls` | `endWindowText` `aot_host.cpp:1430`（`prof_.dispatch_calls − dispatch_open_calls`） | **prof** | **精确**（派发总数差分；每派发一次 `++`，**不是**采样） |
| `dispatch_rows` / `dispatch_window_samples` | `endWindowText` `aot_host.cpp:1431-1449` | **prof** | 采样分布（1/4096）；`dispatch_rows` 的样本数 |
| `Totals`（lift/boundary/shim/partial/instrument/unaccounted/coverage） | `AotWindowProf::totals()` `window_prof.cpp:77-100` | 使用方 | `lift`/`boundary` = **est**（采样比值 × 精确包络）；`shim`/`partial` = precise；`unaccounted` = 定义式残差；`coverage` = 诊断 |

### 1.3 ★ `dispatch_window_calls` 是不是“窗口内精确派发数”？——是

链路：

1. `profileDispatchSample`（`aot_run.cpp:591-609`）：
   ```
   if constexpr (!kInstrument) return;
   if (!prof_.on) return;
   ++prof_.dispatch_calls;                 // 每一次派发都 +1（shim 与 lift 两个分支都调）
   if (++prof_.dispatch_seen < kDispatchStride) return;   // stride 只在这里才拦“采样”
   ...
   ```
   ⇒ `dispatch_calls` 的**计数**不采样；`kDispatchStride = 4096`（`aot_host.h:247`）只决定
   `dispatch_by_ea` 的**分布样本**，不影响总数。
2. 调用点：shim 分支 `aot_run.cpp:827`；lift 分支 `aot_run.cpp:963`。两者都在窗口打开后的每次
   派发上执行。
3. `beginWindow` 快照 `dispatch_calls`（`aot_host.cpp:1374`）；`endWindowText` 做差
   （`aot_host.cpp:1430`）；`formatWindowDispatchText` 头部直接把它当“次派发”打印
   （`window_prof.cpp:244-254`）。

所以：**`dispatch_window_calls` 就是窗口内精确派发数**，前提只是 `--profile` 开着。
`--profile` 关着时为 0，但 `endWindowText` 不会追加 `window-dispatch-top`（`aot_host.cpp:1459-1460`），
不会输出一个假 0。

### 1.4 精度汇总（一句话版）

- **精确**：`insns`、`frames`、`iter`（窗口迭代数）、`lift_dyn` 次数、`shim` 次数/时间、
  `per_shim`、`present` 子桶、`partial`、`dispatch_window_calls`（仅 `--profile`）。
- **采样/外推**：`lift`、`boundary`（1/64 采样，`totals()` 只用来定两者比值，绝对量走精确包络）。
- **采样分布**：`dispatch_rows` 的每 EA 样本与 `派发=` 还原（1/4096）；**窗口总派发数 `C` 本身是精确的**。

---

## 2. “trampoline 区间数”到底指什么（逐候选 + `rg` 证据）

| 候选 | 它是什么 | 证据 | 窗口里能不能直接读出 |
|---|---|---|---|
| **AOT trampoline（块边界循环）** | `AotHost::run` 的 `for(;;)`；一次迭代 = 一次块边界 round-trip（通常是 `EA→lift_cc_*` 或 shim 派发；合成 EA 泵 / 停 / 收口迭代也计入） | `aot_dispatch.h:5`；`aot_run.cpp:86-89`（`lift_dyn` 不记 trampoline 的派发账）；`aot_run.cpp:697-989`；`aot-instruction-budget.md:423-426`（trampoline 时间 = `boundary` 桶） | ✅ **`win_.iter`**（`aot_run.cpp:712`，表头 `iter=`）；**不依赖 `--profile`** |
| **`lift_dyn`（S7 尾调用蹦床）** | 间接 `jmp`/`call` 在运行期查表并**尾调用**进目标，⛔ 不回宿主主循环 | `lift_abi.h:178-195`；`lift_abi.cpp:767-831`；`aot_dispatch.h:95-101`（不计 trampoline 派发账） | ✅ `liftdyn_close − liftdyn_open`（`aot_host.cpp:1369/1423`，表里 `lift_dyn : N 次`，`window_prof.cpp:213-215`）。**这是尾调用入口数，不是 trampoline 区间数** |
| **`comTrampoline`** | COM vtable 方法槽共用的 **shim 入口**（运行期按 `def->stub_ea` 路由） | `core/com.h:64-67`；`core/com.cpp:602-619`；注册点 `com.h:90`（`addRuntime("com", …)`） | ❌ 它不是 AOT trampoline；它跑在一个 shim 里面 ⇒ 它的调用属于 `shim` 桶 / `per_shim_*`（窗口里是精确的 `shim_calls` / 具名行），没有独立的“com 蹦床计数” |
| **shim 调用数** | 桩 EA → `lift_shim_id` → `invokeById` | `aot_run.cpp:823-901` | ✅ `win_.shim_calls`，表里 `shim : … exact(N=…)`（`window_prof.cpp:160-161`） |

**结论**：本仓语境下的 “trampoline 区间数” = **`win_.iter`**（窗口内块边界迭代数）。
`liftdyn_close − liftdyn_open` **不是**它（那是“没回 trampoline 的尾调用”次数）。
如果需求单作者当时把 `lift_dyn` 叫成 trampoline，那么那个数也已经精确存在（`lift_dyn` 行）。

⚠ 一个措辞精度：`iter` 在 `M-12` 里的定义是“窗口内迭代数（含未分派的迭代）”
（`docs/03-emulator/measurement.md:227`）。窗口内“计入了 `iter` 但没有派发”的迭代有：
① 合成 EA 泵 `Handled`（`aot_run.cpp:775-780`，续延 / SEH 派发）；
② 泵 `Stop`（`:774`）或 dev 控制层 / `--until` / `--max-insns` 的 break（`:748-750`、`:784-786`）；
③ 收口那一次 lookup miss（`:934-958` 的 `decode-error` 分支）。所以
`iter` = trampoline 区间数；`dispatch_window_calls` = 成功派发数；**`C ≤ iter`**，
差 = 上述事件数（通常很小；SEH/续延密集的窗口会大一些）。要“只数派发”，用
`dispatch_window_calls`；要“每次块边界（trampoline round-trip）的平均成本”，分母用 `iter`
（除以 `C` 则是“每次成功派发”的口径，二者会在有合成 EA 事件时不同）。

---

## 3. 缺口 / 状态 / 最小改动

### 3.1 状态：已满足（0 行代码）

**第 2 条已由既有实现满足**：

- 派发数：`AotWindowProf::dispatch_window_calls`（`window_prof.h:89`，`aot_host.cpp:1374/1430`，
  `window_prof.cpp:244-254`）；另有不依赖 `--profile` 的 `iter`。
- trampoline 区间数：`AotWindowProf::iter`（`aot_run.cpp:712`，`window_prof.cpp:150-157`）。
- 尾调用（若需求原本指它）：`liftdyn_open/close`（`aot_host.cpp:1369/1423`，
  `window_prof.cpp:213-215`）。
- 以上都在 `endWindow` / `endWindowText` 路径上打一次（`aot_host.cpp:1455-1461`），
  `--profile` 时追加 `window-dispatch-top`（`:1460`）。

本轮只需：

- **(a) 真 run 复现**：见 §5（一次 `scenario-fellow-switch` + `--profile`，读 6 个窗口的
  `iter=` / `lift_dyn` / `window-dispatch-top`）。
- **(b) 文档对账**：把需求单/`docs/03-emulator/` 里的“200–400 ms 派发/蹦床估计”换成
  **`boundary` 行**（及其 `boundary / iter` 每区间成本，见 §4.3）；把 M-12 里 `--input-plan`
  的旧“怎么量”改成 `--plugin` 窗口（§5）。

### 3.2 若验收人坚持要“不开 `--profile` 也看得见 dispatch 字样”（可选，不推荐）

这不是计数缺口：数已经在 `w.iter` 里，只是表头标签叫 `iter`。最小正确改法**不新增字段**，
只在 `formatWindowReportText` 里把已有的 `w.iter` 再打一行（约 3 行）：

```cpp
// src/aot/window_prof.cpp · formatWindowReportText()，wall 行之后
// fixed_lines: 11 -> 12（仍在 kMaxReportLines = 20 预算内）
out += formatLine("dispatch    : %llu 次（窗口内精确 = iter；trampoline 区间；含 shim + lift）\n",
                  static_cast<unsigned long long>(w.iter));
```

代价/为什么不该更省：

- 0 行当然更省，也是本审计的建议；上面这 3 行只买“标签可读性”。
- 若改成“真正全新的、不依赖 `--profile` 的 dispatch-only 计数”，就要在 `aot_run.cpp:825-827`
  与 `:961-963` 两个分支各加一次 `++win_.dispatch_calls`（或用 `iter` 代替）——**多余**：
  `iter` 已经是同一个数，且 `dispatch_window_calls` 已经在 `--profile` 下精确。
- 改这 3 行会改 stdout 金样：`tests/window_prof.cpp` 的 `kGolden`（`:92-108`）逐字节比较、
  `countLines(text) == 15`（`:141`）和 `sections`（`:148-154`）都要同步。
  ★ 还会动 20 行预算：`fixed_lines` 11→12 后，`makeManyShims()`（12 个具名、无 present）在
  `top=8` 时只能留 7 条具名行（12+8+1=21 > 20），`top-n-rest` 的
  `countNamedShimRows(top8) == 8`（`:165`）与 `line-budget-present` 的 `== 7`（`:224`）
  都会红 ⇒ 不是“只改金样”那么小。见 §6.2。

### 3.3 “若只做最小正确改动，diff 会长什么样”

- **推荐 diff：空**（0 行）。只做 (a) run + (b) 文档对账。
- 可选表达层 diff：上面 §3.2 的 3 行（`formatWindowReportText`，复用 `w.iter`），
  加上 `tests/window_prof.cpp` 的金样/行数更新；**不是**本轮必需。

---

## 4. `lift-profile-split` 的 200–400 ms 与 `836 ms / 10.4% wall` 出处

### 4.1 检索结果（只读 git）

```bash
git -C E:\Projects\amayui-re log --oneline -S'lift-profile-split' --all
# 55589369 docs(requirements): 登记 AOT 效率收尾单

git -C E:\Projects\amayui-re log --oneline -S'836.0' --all
# 55589369（同上）

git -C E:\Projects\amayui-re log --oneline -S'222.264' --all -- data docs
# 55589369（同上）
git -C E:\Projects\amayui-re log --oneline -S'575.710' --all -- data docs
# 55589369（同上）

git -C E:\Projects\amayui-re log --oneline -S'profile_split' --all
# （空）
git -C E:\Projects\amayui-re log --oneline --all -S'10.4% wall'
# 55589369（同上）
```

- `lift-profile-split` **在本仓任何 ref 的历史里都只出现在需求单**
  `data/requirements/01M9G4P5HTZKBNAWW5BD21F9HC.md:33,45`；它不是 CTest、不是 target、
  不是测试文件、不是文档。**它只是需求单给“lift/profile 拆分”这件事起的标签**。
- 唯一名字相近的已删件是 **`lift-profile-window`**（解释器 `tests/profile_window.cpp`，
  P0b 批次 1 删除；见 `docs/03-emulator/p0b-retired-tests.md:19`）。名字、层、口径都不同，
  不是 `lift-profile-split`。
- `836 ms / 10.4% wall` **同样只出现在需求单**（`01M9…:34,45`）。它不是某条已提交的 run 读数：
  仓库里没有对应的 `observations.md` / `docs` 记录、没有命令、没有构建哈希。

### 4.2 836.0 的口径：是同一段“2026-12-10 起点读数”的算术和

需求单上一行（`01M9…:41-42`）自己给的 8 s window 读数：

- `--profile` 档：`boundary 200.208 ms / lift 575.710 ms`（share 25.8%）；
- `no-profile` 档：`boundary 222.264 / lift 613.684`（26.6%）。

所以：

```
836.0 ms = 222.264 + 613.684        （no-profile 档的 boundary + lift；835.948 四舍五入）
10.4%    = 836.0 / wall             ⇒ wall ≈ 8.04 s（需求单称“8 s window”）
```

对照：`--profile` 档的 `boundary + lift = 775.918 ms`。⇒ “upper bound”是 **no-profile 档的
`lift + boundary` 之和**，不是独立的第三次测量。

`dispatch/trampoline 200–400 ms` 与 `helpers 95–120 ms`：**仓库里没有任何推导/命令/文档**，
只在需求单 `01M9…:46` 这一句里出现（`rg '95[–-]120|dispatch/trampoline'` 只命中它）。
它们属于“估计”，正是第 2 条要替换的对象。

### 4.3 第 2 条落地后，哪个数字替换这个估计

在同一个 8 s 窗口（同样的 `--profile`/no-profile 两臂）的一张窗口表里：

| 输出行（逐字前缀） | 含义 | 替换什么 |
|---|---|---|
| `boundary    : <ms>  <pct>%  est` | 块顶 → 分派前的 trampoline/派发税（M-12 定义，`measurement.md:214-215`） | **直接替换“dispatch/trampoline 200–400 ms”**。已知读数里它就是 200.208 / 222.264 ms |
| `wall        : … iter=<N> …` | 窗口内 trampoline 区间数（精确） | 提供**精确分母**：`boundary(ms) × 1e6 / iter` = **每次 trampoline round-trip 的 ns** |
| `lift        : <ms>  <pct>%  est` | 被派发目标的函数体时间 | `lift(ms) × 1e6 / iter` = 每次块边界的 lifted 体成本；与 `boundary/iter` 相加 = 每区间成本（除 `C` 则是每次成功派发） |
| `lift_dyn    : <K> 次` | 不回到 trampoline 的尾调用入口数（精确） | 说明有多少执行“绕过”了 `iter` 的 round-trip；⛔ 不是时间、不进闭式 |
| `window-dispatch-top: <label>：<k> 个 EA / <C> 次派发` | **窗口内精确派发总数**（`C = dispatch_window_calls`） | 交叉核对 **`C ≤ iter`**（差 = 合成 EA 泵 / 停 / 收口迭代，见 §2）；`派发=` 的每 EA 数仍是采样还原 |
| `shim        : <ms>  <pct>%  exact(N=<S>)` | 精确 shim 调用数/时间（⊂ 派发） | 从派发里再分出 shim 部分 |

⇒ 文档里应写：“**`boundary` = X ms（Y% wall），`boundary/iter` = Z ns/round-trip；
`lift_dyn` = K 次**”，而不是“200–400 ms 估计”。`helpers 95–120 ms` 不属于第 2 条
（那是 shim / 宿主 helper 的拆分，归第 3 条 `sample`）。

---

## 5. 验证方案（⛔ 本轮未执行；命令按当前源码写）

### 5.1 前置

- 构建：`apps/emulator-lift/out`，**RelWithDebInfo**，`LIFT_INSTRUMENT=ON`（窗口 profile 与
  `--profile` 都要求；OFF 档 `beginWindow` 会 `stderr` 拒绝，`aot_host.cpp:1353-1359`）。
- 二进制：`out/amayui-cli.exe`（当前产品 target；场景文件头里的 `emulator-lift-aot.exe` 是旧名）。
- 游戏安装：只读复用 main 的 `E:\Projects\amayui-re\dist\install`（**不要**在 dev 再产一份；
  也⛔ 不用 `out-user`）。若 dev 的 `links/install` junction 在场，用 `../../links/install` 等价。
- `--appdata` 指向 `.tmp`：`E:\Projects\amayui-re\.tmp\aot-efficiency\appdata-counters`
  （每个 run 前清空/换名；⛔ 不写 `out-user`、不写安装树）。
- 运行前 `node tools/experience.mjs status`（若 ACTIVE，先别抢机器；本轮不跑）。

### 5.2 完整命令行

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
.\out\amayui-cli.exe `
  --game-dir E:\Projects\amayui-re\dist\install `
  --appdata E:\Projects\amayui-re\.tmp\aot-efficiency\appdata-counters `
  --present headless --skip-logo --audio off --time-limit 240 --no-clipboard `
  --profile --log-level info `
  --plugin scripts/plugins/routes/scenario-fellow-switch.ts
```

说明：

- `--plugin` 用现成的 `scenario-fellow-switch.ts`（唯一在树内调 `host.profileBegin/End` 的场景，
  6 个窗口）。`--profile` 才能让 `endWindowText` 追加 `window-dispatch-top`。
- `--no-clipboard`：保护用户剪贴板（测试 / A/B 的硬口径）。
- `--log-level info`：让 `printRunSummary` 打全量收口（含 `dispatch  : total=…`），
  便于与窗口 `iter=` 交叉核对。窗口表本身不受 `--log-level` 影响。
- ⚠ **8 s 窗口不在树内**：`scenario-fellow-switch` 的窗口是转场窗口（~百 ms 级），
  不是 836 ms 那个 8 s 窗口。要复现 836/10.4% 必须用**当初那一个**窗口配方（未入库）；
  ⛔ 不要拿 6 个转场窗口的数去冒充 8 s 窗口。树内 run 只证明“计数器精确且可复现”，
  不证明“836 的绝对值”。

### 5.3 stdout 应看到什么（逐字前缀）

1. 每个窗口收口一次（6 次）：
   ```
   === profile window: s1-to-avaro ===
   wall        : <ms> ms   iter=<N> sampled=<M>（stride 64…）insns=<...> frames=<...>
   lift        : <ms> ms  <pct>%  est
   boundary    : <ms> ms  <pct>%  est
   shim        : <ms> ms  <pct>%  exact(N=<S>)
   …
   lift_dyn    : <K> 次（计数精确；⛔ 不进闭式：尾调用 ⇒ 区间含目标体）
   verdict     : …
   ```
2. `--profile` 时紧接窗口表之后的窗口派发块（`aot_host.cpp:1459-1460` →
   `window_prof.cpp:244-279`）：
   ```
   window-dispatch-top: s1-to-avaro：<E> 个 EA / <C> 次派发（窗口内采样 <S> 个，stride 1/4096；`派发=` 按样本比例还原）
   window-dispatch-top:  1. ea=<EA> 派发=<n> 占窗口派发=<pct>% 样本=<s>
   …
   window-dispatch-top: distinct=<D>  top1 占窗口指令=<pct>%（窗口 insns=<...>；按 top1 派发份额 × insns 估）
   ```
   其中 **`<C>` 是精确的 `dispatch_window_calls`**；每行 `派发=` 是采样还原。
3. run 收口（`aot_host.cpp:602,656-663`）：
   ```
   stop      : plugin-exit @ eip=…（…）
   dispatch  : total=<R>（lifted=<L> shim=<S>）
   ```
   `total` 是**整轮**的精确派发数（`AotResult::dispatches`），用来与窗口 `C` / `iter` 做量级校对。

### 5.4 读数怎样才算“可复现”

“可复现”分两层，⛔ 不要把墙钟读数的波动混进计数判据：

- **① 单次 run 的结构不变量（每次都必须成立）**
  - 每个窗口都有 `wall … iter=<N>`、`lift_dyn : <K> 次`，且 `--profile` 时紧接
    `window-dispatch-top: … / <C> 次派发`；
  - **`C <= iter`**（`--profile` 档；差 = 合成 EA 泵 `Handled`/`Stop` + dev 控制停 + 收口
    lookup miss，见 §2；差值应小且可解释，⛔ 不是“计数器坏了”）；
  - `shim_calls <= C`（`--profile` 档；无 `--profile` ⇒ 无 `C`，只看 `shim_calls <= iter`）；
    `lift_dyn` 独立（不受 `iter` 约束）。
- **② 跨 run 的计数一致性（同一二进制 / 同一脚本 / 同一 `--appdata` 清空后重跑）**
  - 窗口标签集合必须相同（本场景 6 个：`s1-to-avaro` … `s3-to-fia`）；
  - 计数面（`iter` / `dispatch_window_calls` / `shim_calls` / `lift_dyn`）应相同 —— 这些是
    **精确计数**，不是采样；本场景的门是 guest 位置门，不是时间门。
  - ⚠ 若两趟的计数有差，先查“guest 是否读了宿主时钟/时间”以及是否换了 `--appdata` 存档状态，
    ⛔ 不要先怀疑计数器：`iter` 与 `dispatch_calls` 各只在一个点 `++`
    （`aot_run.cpp:712`、`:594`），`shim_calls` / `lift_dyn` 也各只有一个递增点。
  - `insns` 只作**同一 run 内**的读数（AGENTS §12.6 明确 `insns` 有 ~0.2% 墙钟抖动、
    不作跨 run 判据）；不要拿它当“复现/不复现”的主判据。
- **允许波动**（⛔ 不作判据）：`wall` / `lift` / `boundary` / 百分比 / `coverage` / `verdict`。
- **有效性**：`sampled == 0` 或 `coverage ∉ [0.5, 2]` ⇒ 该窗口的**成本表**作废（`INVALID`），
  但 **计数仍然精确**；要成本拆分就换更长窗口，不要拿短窗口硬读。
- **两臂对照**：同一脚本再跑一次**不带 `--profile`**；应看到同样的窗口标签与
  `iter` / `lift_dyn` / `shim_calls`，只是没有 `window-dispatch-top` 块
  （`aot_host.cpp:1459-1460`）。`--profile` 会加采样税（`instrument` 行），但**不改派发计数**。

---

## 6. 测试面：现有 CTest 覆盖了什么；加行该动哪条

### 6.1 三条具名 pure 用例

| CTest / target | 源文件 / 注册 | 覆盖 | 不覆盖 |
|---|---|---|---|
| `aot-window-profile` / `lift-aot-window-profile` | `tests/aot_window_profile.cpp`；`CMakeLists.txt:1239-1241` | 闭式 `wall = lift+boundary+shim+partial+instrument+unaccounted`；采样外推 `iter/sampled`；`coverage` 作废；未开窗全 0 / `rankOf` 三档 / 乘性散列采样；边沿 clamp；`present` 子桶累加 | **没有**覆盖 `dispatch_window_calls` / `dispatch_rows` / `liftdyn_*` 的计数（只有 `iter`/`sampled` 被当夹具赋值） |
| `aot-window-report-text` / `lift-aot-window-report` | `tests/window_prof.cpp`；`CMakeLists.txt:1251-1253` | **金样逐字节**（`kGolden`，`:92-108`；15 行，含 `iter=640` 与 `lift_dyn : 2 次`）；各段出现（`:148-154`）；Top-N + `(rest)`；INVALID 三形态；20 行预算 | 只比文本；不校验计数从哪来；**不覆盖** `formatWindowDispatchText`（`rg formatWindowDispatchText tests` 无命中） |
| `aot-window-state` / 同一 exe 的 `state` 参数 | `tests/window_prof.cpp:236-267`；`CMakeLists.txt:1254` | `beginWindow` 开/重复开拒绝且不 reset/`closeWindow` 幂等/已关重开清账（含 `iter`、`sampled` 保持） | 不碰报告文本、不碰 dispatch 计数 |

补充：`formatWindowDispatchText` 与 `AotHost::beginWindow/endWindowText` **没有 pure 守卫**；
端到端只有 `aot-stress-fellow-switch`（`LIFT_STRESS` 档，`CMakeLists.txt:576-599`），它只断言
6 个 `=== profile window:` 标签 / `stop: plugin-exit` / 无剪贴板 / 无响亮错
（`tests/aot_stress_fellow_switch.cpp:170-189`），**不断言任何计数**。

### 6.2 若真要加行 / 改字段，动哪条（不要跑全量）

- 只加 §3.2 那一行文本 ⇒ **`aot-window-report-text`**：
  ```powershell
  ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out `
        -R '^aot-window-report-text$' --output-on-failure
  ```
  必须同步 `tests/window_prof.cpp` 的 `kGolden`（15 → 16 行）、
  `LIFT_CHECK(countLines(text) == 15)`（`:141`）和 `sections`（`:148-154`，加
  `"\ndispatch    :"`）；**并且**因为 `fixed_lines` 11→12，`top-n-rest` 的
  `countNamedShimRows(top8) == 8`（`:165`）与 `line-budget-present` 的 `== 7`（`:224`）
  要按新的 20 行预算改成 7 / 6（具名行上限被预算压掉一条）。这是“加一行文本”的真实代价，
  也是不推荐它的原因。`aot-window-state` 不受影响。
- 若加的是**算术/字段**（例如把 dispatch 差分抽成 pure 函数）⇒ **`aot-window-profile`**：
  ```powershell
  ctest --test-dir E:\Projects\amayui-re-dev\apps\emulator-lift\out `
        -R '^aot-window-profile$' --output-on-failure
  ```
- 只有改状态机才动 `aot-window-state`。
- ⛔ 不跑全量 `ctest`；本轮不改代码 ⇒ **一条测试都不用跑**（只做 §5 的真 run + 文档对账）。

---

## 7. 一页速查（符号 → 文件行）

- `AotWindowProf::iter`：`src/aot/window_prof.h:93`；写入 `src/aot/aot_run.cpp:712`；
  打印 `src/aot/window_prof.cpp:150-157`。
- `AotWindowProf::dispatch_window_calls`：`src/aot/window_prof.h:89`；写入
  `src/aot/aot_host.cpp:1430`；打印 `src/aot/window_prof.cpp:244-254`。
- `AotProfile::dispatch_calls`：`src/aot/aot_host.h:270`；`++` 在 `src/aot/aot_run.cpp:594`
  （`prof_.on` 才进）。

- `::liftDynCalls` / `::liftDynCountOn`：`src/aot/lift_abi.h:206-207`；
  定义/递增 `src/aot/lift_abi.cpp:792-801`；窗口快照 `src/aot/aot_host.cpp:1369/1423`；
  打印 `src/aot/window_prof.cpp:213-215`。
- `AotHost::beginWindow` / `endWindowText` / `endWindow`：`src/aot/aot_host.cpp:1351-1471`。
- `formatWindowReportText` / `formatWindowDispatchText`：`src/aot/window_prof.cpp:102-279`。
- `AotHost::run` 的 trampoline 循环：`src/aot/aot_run.cpp:697-989`；`iter` 起点 `:710-719`。
- `comTrampoline`：`src/core/com.h:64-67`，`src/core/com.cpp:602-619`（COM shim 入口）。
- 已退役的解释器 `WindowProfiler`：`src/aot/window_profile.*`（**不是** AOT 窗口；
  只剩 `tests/seh.cpp` 用）。
- 需求单原文：`data/requirements/01M9G4P5HTZKBNAWW5BD21F9HC.md:15-16,32-35,45-46`。
- 历史提交：`005a02bd`（窗口级 EA 派发计数，2026-11-24）、`232bb4bc`（AOT 窗口 profile，
  2026-11-17）、`dc7c4f6f`（报告文本化）、`55589369`（需求单，2026-12-10）。

**最终一句**：第 2 条**已满足**（`dispatch_window_calls` + `iter` + `lift_dyn` 都已精确可读）；
缺口只在**证据/文档**（没有已提交的真 run 读数、`lift-profile-split` 不是任何真实产物、
200–400 ms 无推导）；最小正确改动 = **0 行代码**，本轮只做一次 `--plugin` + `--profile` 真 run
与文档对账。
