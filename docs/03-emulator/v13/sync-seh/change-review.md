# REQ-01M9V0ENYTWBNYF4HTQW875CNJ · sync-SEH / 嵌套 sync 帧保留 · 变更复审

> 角色：独立变更复审子代理（非实现者）。未改产品代码 / 文档 / 需求 / AGENTS / CTX / corpus / saves；未 commit / merge。
> 入库后记：复审通过后实现已提交为 `62aa5dcc`；其后仅补了 `gdi32_font.cpp` 一条过期注释（见 impl.md §8）。
> 审计基线：main = dev = `29dfc2bf`（dev 现在带未提交实现）。dev `out` 收尾 = `LIFT_AOT_PROTO_DABI=` / `LIFT_AOT_PROTO_DABI_FILE=` / `SKIP=OFF` / `SPLIT=8`。
> 输入：`.tmp/v13-seh/impl/report.md`、`docs/03-emulator/v13/sync-seh/{design,design-review}.md`、需求单 `data/requirements/01M9V0ENYTWBNYF4HTQW875CNJ.md`、`git -C E:\Projects\amayui-re-dev diff`、两棵树的改动文件。
> 注：`.tmp/v13-seh/design*.md` 与 `docs/` 版仅差两行“尚未实现”状态头（`--ignore-cr-at-eol` diff）；正文逐字一致。

## 结论

**ACCEPT（无 blocker / 无需修复项）。** 实现逐项符合设计、设计复审 GO-with-fixes 的 M1–M4 与用户裁决（方案 A + 显式差异）。只列出非阻塞的注释/覆盖边界建议（见文末）。

关键判断：

- **语义正确**：sync 帧把入口 ESP（`saved_esp`）与边界槽（`frame_esp`）分开；status 3 按自身 depth retain 整条 sync 链，保留到哨兵被派发或 run reset；SEH `busy()` 转 false 只置 `seh_resolved`，不再 pop；哨兵按最内层保留帧 + 槽值 + 入口 ESP 分类为 Resolved / Pending / EspMismatch / None，匹配到保留帧时命名 Trap 并原子注销整链；无匹配保留帧才用原 generic 文案。不恢复旧 resume 续延、不补 Normal 副作用。
- **用户裁决复核**：全仓 `callGuestSync` 只有两个 producer：`user32_window.cpp:169` 与 `gdi32_font.cpp:642`；两者的 `GuestSyncKind::Seh` 分支都立即 `take_control=true; eip=kSehDispatchEa` 并返回/立刻退出（`user32_window.cpp:199-204`、`gdi32_font.cpp:660-665`），分支内没有任何 Normal 续延 / free / 销毁副作用。没有发现“正常控制流依赖 SEH 后继续”的代码证据；运行日志 `raise=0`。因此接受显式差异与用户裁决一致。
- **M1–M3**：收口/不 pop 的纯决策接缝有实质逻辑且被 mutation 证明会红（见下）；M3 列表里的全部转移都有具名用例。弱点是 `sehPumpStartsEpisode` 只是恒等函数、AotHost 两行接线仍是 code-review 面（实现报告已诚实写明），不影响本单接受。
- **验证**：独立构建并跑 4 条具名 CTest 全绿；直接运行计数与报告一致；做了 4 个代表机制的定向变异（retain 退回 top-only、去掉 `popSyncFrame` 的 retained 拒绝、收口决策改回 pop、哨兵分类恒 resolved），全部真实红、恢复原始字节并校验 sha256 后重建绿。`git diff --check` 通过；工作树只有预期的 10 个文件。

## 已核事实（file:line，dev 树）

### 1. `GuestCallStack` 数据 / 接口 / 生命周期

- `Frame` 新增每帧 `seh_resolved`；sync 帧 `saved_esp` 存 `callGuestSync` 入口 ESP，与 `frame_esp`（边界槽）分离（`src/core/guest_call.h:156-159,177-180`；写入 `src/core/guest_call.cpp:184`）。旧帧的 `saved_esp` 仍由 `start()` 写，`resume()` 先拒绝 sync 帧，语义未变。
- `pushSyncFrame(..., boundary_esp, entry_esp, slot_value, ...)`（头 `guest_call.h:77-79`）；校验 boundary/entry/slot 非 0（`guest_call.cpp:176-183`），登记 `saved_esp=entry_esp`、`frame_esp=boundary_esp`（`:184-190`）。
- `retainSyncFramesForSeh(from_depth)`（`guest_call.cpp:244-279`）：先校验 `from_depth ∈ [1, depth]`，`base = min(已有 chain base, from_depth-1)`，对 `[base, top)` **先整段校验全 sync**（混合旧帧 ⇒ false+err，**不部分标记**；`base` 之下的旧帧合法），再统一 `seh_retained=true, seh_resolved=false`。`from_depth` 是 push 后的自身 depth（`lift_abi.cpp:1693`）。
- 链状态查询：`retainedSehCount()` 从 base 起连续数 `sync && seh_retained`，遇到新压入的未保留 sync 帧即停；`hasRetainedSehChain()` 基于它（`guest_call.cpp:287-299`）。`hasRetainedSehFrame()` 保留 **top 语义**并在注释中写明（`:281-285`）。
- episode 状态：`noteSyncSehPending/Resolved` 只作用于当前 retained 链上的 retained 帧；无链时 no-op（`guest_call.cpp:301-313`）。
- 哨兵分类 `classifySyncSentinel`：空栈 / 旧帧 / 非 retained / 槽值不符 ⇒ `None`（并清空出参）；匹配且 `esp != saved_esp` ⇒ `EspMismatch`；ESP 匹配按 `seh_resolved` 返回 `PostSehResolved/PostSehPending`（`guest_call.cpp:315-332`；枚举契约 `guest_call.h:33-45`）。
- `popRetainedSehFrame` 从 base 到栈顶**整链校验、整链原子注销**；链不完整 / base 悬垂 / 无链都 false+err 且不部分 pop（`guest_call.cpp:334-378`）。`popSyncFrame` 遇 retained 顶帧拒绝 pop 并点名 api/depth（`:220-229`）。`reset()` 清帧栈**与** `seh_chain_base_`（`:380-383`，头 `guest_call.h:130`）。

### 2. `callGuestSync`（`src/aot/lift_abi.cpp`）

- 入口先记录 `entry_esp = cpu.esp()`，再由它推出边界槽 `frame_esp = entry_esp - 4*(argc+1)`（`:1662-1668`）。
- push 后记 `own_depth = cpu.calls->depth()`（`:1693`）；status 3 调 `retainSyncFramesForSeh(own_depth, ...)`（`:1711-1724`）；其它 status 走原 `popSyncFrame`（`:1725-1741`）。
- status 0/1/3/HANDOFF/BAIL/闭集合外映射逐字未变（`:1747-1786`）；9 槽回写、`GuestSyncResult` / `GuestOut` / `@lift_call_guest_sync` 签名未变（头 `src/aot/lift_abi.h:573-600` 仅注释）。

### 3. AotHost / pump / 纯决策接缝

- `pumpSyntheticEas` 的 `seh_.busy()` 分支：进入时 `if (sehPumpStartsEpisode(seh_.busy())) calls_.noteSyncSehPending();`，`pumpSeh` 后 `sehPumpSettlement(p == Pump::Handled, seh_.busy(), p == Pump::Stop)`，按 `mark_resolved` 调 `noteSyncSehResolved()`，`pop_retained` 按合同恒 false 且**函数内没有任何 pop 调用**（`src/aot/aot_run.cpp:246-266`）。
- `pumpSeh` 本体（边界查询 `sehBoundaryOf`、`innermostBoundary`、`s.esp >= seh_guest_boundary_` 判据、停因文案）**无 diff hunk**（`aot_run.cpp:271-354`）。
- run 开头 `calls_.reset()` 现在同时清保留链状态（`aot_run.cpp:419`）。
- 纯函数：`sehPumpStartsEpisode(busy_before)` 返回 `busy_before`；`sehPumpSettlement(pump_handled, busy_after, stopped)` 的 `mark_resolved = pump_handled && !busy_after && !stopped`、`pop_retained = false`（`src/aot/seh_boundary.cpp:45-58`；头契约 `src/aot/seh_boundary.h:50-76`）。`sehBoundaryOf` 未改。
- 生成器只有一处契约注释更新（`src/gen/lift_gen_emit.cpp:10442-10448`），无发射行为改动。

### 4. 哨兵 handler（`shimGuestSyncReturn`，`src/aot/lift_abi.cpp:1491-1542`）

- 用 `call.def->stub_ea` 作哨兵值，`cpu.calls != nullptr && sentinel != 0` 时调 `classifySyncSentinel(sentinel, cpu.esp(), &api, &entry_esp, &depth)`（`:1494-1500`）。
- 四种文案：Resolved 说明“SEH 已处理 / 状态机收口后派发；宿主 C++ 续延帧已退出，旧 resume 续延无法恢复（显式差异）⇒ 响亮停”；Pending 说明“SEH 尚未收口（保留帧仍在，depth=%zu）”；EspMismatch 给出期望/实际 ESP（`%08X`）与 depth；None 才使用原 “callee 没有 `ret` 回哨兵 / guest 栈被动过”（`:1502-1531`）。缓冲为函数内 `static thread_local char why[384]`（`:1501`）。
- 匹配到保留帧（`cls != None`）时调 `popRetainedSehFrame`，失败仍打印 stderr（`:1534-1539`）；`cpu.running=false / stop_kind=Trap / stop_why=why / call.result=0` 与原 handler 同形，不恢复 Normal 返回（`:1532-1541`）。`Pending` 也统一注销链 —— 按设计复审 S6 的建议，运行已停且下轮 run 会 reset；报告已披露。

### 5. ABI / roots / closure / shell / FPU / ECX

- diff 只触及 10 个预期文件；未改 `aot/closure.txt`、root/closure/shell 清单、`GuestSyncKind` 值、`@lift_call_guest_sync` 参数、`GuestOut` 布局、`kTakeControlImports`、`shimShellMigrated`、FPU/XMM 或 caller-ECX 语义。`lift_abi.{h,cpp}` 对上述位置只有注释变化；捕获的 `entry_esp` / `own_depth` 都是 host-only，不写 guest 可见结构。

### 6. 用户裁决 / “正常流是否依赖 SEH 后继续”

- 全仓 `callGuestSync(` 调用点只有 `gdi32_font.cpp:642` 与 `user32_window.cpp:169`；`GuestSyncKind::Seh` 处理点只有这两个 producer 与 `lift_abi.cpp:1760-1765`。
- WndProc `Seh` 分支（`user32_window.cpp:199-204`）只设 `take_control=true; cpu.eip=kSehDispatchEa; call.result=0` 后返回；font `Seh` 分支（`gdi32_font.cpp:660-665`）同样立刻 `return`，不 free、不继续枚举。**没有发现正常控制流依赖 SEH 后继续的证据**。
- 运行日志 `raise=0`（见下），真实游戏路由未触发该路径；因此接受“命名响亮停、不恢复旧 resume 续延 / 不伪造 Normal 副作用”是符合裁决的。

## 独立验证（本次实际执行）

工作目录 `E:\Projects\amayui-re-dev\apps\emulator-lift`，全部构建都带 `--parallel 4` / `CMAKE_BUILD_PARALLEL_LEVEL=4`：

```
cmake --build out --target lift-sync-call lift-seh-boundary lift-seh lift-guest-call --parallel 4   # exit 0
ctest --test-dir out -R '^(sync-call|seh-boundary|seh|guest-call)$' --output-on-failure            # 4/4 Passed
& out\tests\lift-sync-call.exe     -> lift-sync-call: 489 checks, 0 failures   (exit 0)
& out\tests\lift-seh-boundary.exe  -> seh-boundary: 206 checks, 0 failures     (exit 0)
& out\tests\lift-guest-call.exe    -> guest-call: 22 checks, 0 failures        (exit 0)
& out\tests\lift-seh.exe           -> seh: 104 checks, 0 failures              (exit 0)
```

- 只重建/运行了改动面的具名目标与用例（未跑全量 ctest / pnpm / 全量构建），理由见 AGENTS §18 与父级约束。
- 行为红证据核对：读实现方 `impl/red-head-sync-call-direct.log`，确认为 product 回退到 HEAD、测试保留旧 API 用例时的真实行为红：`lift-sync-call: 420 checks, 25 failures`，失败含 `sync-seh/nested-retain-chain`（depth 期望 0 实际 1）、`handler-continue` / `wndproc` / `post-seh-pending` / `esp-mismatch`（旧 generic 文案、depth 1）、`pop-sync-frame-refuses-retained`（HEAD 成功 pop）。这是行为红（非编译红）；新 API 相关断言在 HEAD 为编译红，报告未冒充。该日志来自中间测试版本，最终版新增断言由本次 4 个 mutation 独立证明会红。
- 最终恢复后再次跑具名 CTest：`4/4 Passed`。

日志：`E:\Projects\amayui-re\.tmp\v13-seh\change-review\` 下 `review-build-tests.log`、`review-ctest-focused.log`、`review-ctest-focused-final.log`、`review-*-direct.log`。

## M1–M3 复审

### M1（AotHost wiring seam）

- **有实质逻辑且被测试**：`sehPumpSettlement` 编码 `Handled && !busy_after && !stopped` 与 `pop_retained=false`；`seh-boundary/pump-retention-decision`（`tests/seh_boundary.cpp:558-613`）覆盖 `(true,false,false)`、`(true,true,false)`、`(false,false,true)`、`(false,true,false)`、`(false,false,false)`、矛盾 `(true,false,true)`，并把决策应用到 `GuestCallStack` 断言收口后 depth 仍 1、分类为 Resolved；`sync-seh/handler-continue-return-sentinel`（`tests/sync_call.cpp:1173-...`）也驱动同一纯函数。Mut3 证明改回 pop 会红。
- **弱处（接受为残余）**：`sehPumpStartsEpisode` 是 `return busy_before;` 的恒等函数，调用点又在 `if (seh_.busy())` 内，因此“pending 门”的接缝很薄；其测试主要是恒等断言。pending/resolved 的状态迁移本身在 `noteSyncSehPending/Resolved`、`sync-seh/second-episode-boundary-survival`、`post-seh-pending-sentinel` 与 `seh-boundary/sentinel-classification` 中被真实断言（Mut4 会红）。
- **诚实边界**：AotHost 里 `noteSyncSehPending()` / `noteSyncSehResolved()` 两行调用点没有 pure 夹具直驱，仍是 code-review 面；实现报告 §7 已如实登记，不把纯函数测试冒充成“调用点有守卫”。这是本单接受的残余风险。

### M2（行为红证据）

- 真实：实现方 HEAD 回退日志是行为红（见上）；本次独立 mutation 也全部为行为红（见下）。没有用编译红冒充行为红。
- 无循环/恒真断言问题：`seh-boundary/pump-retention-decision` 把纯决策结果接回栈后断言 depth/分类，Mut3 会红；`handler-continue` 里由 `settle` 决定是否调 `noteResolved` 再断言分类，不是测试自证。原设计里“手调 noteResolved 后 depth 不变”的循环论证已不存在。

### M3（缺失转移覆盖）

| 转移 | 具名用例 | 位置 |
|---|---|---|
| 第二次 SEH episode、busy 后边界存活 | `sync-seh/second-episode-boundary-survival` | `tests/sync_call.cpp:1274` |
| `PostSehPending` 分类 / 命名停 | `sync-seh/post-seh-pending-sentinel`、`seh-boundary/sentinel-classification` | `tests/sync_call.cpp:1412`、`tests/seh_boundary.cpp:488` |
| `EspMismatch` 分类 / 命名停（含期望/实际 ESP） | `sync-seh/esp-mismatch-sentinel` | `tests/sync_call.cpp:1458` |
| 混合旧帧 / sync 帧拒绝且不部分标记；旧帧在 base 之下合法 | `seh-boundary/retain-chain-mixed-reject` | `tests/seh_boundary.cpp:336` |
| `reset()` 清链状态（旧 base 不污染新 run） | `seh-boundary/reset-clears-chain` | `tests/seh_boundary.cpp:444` |
| `popSyncFrame` 拒绝弹 retained 顶帧 | `sync-seh/pop-sync-frame-refuses-retained`、mixed-reject | `tests/sync_call.cpp:1554`、`tests/seh_boundary.cpp:375` |
| 无保留帧仍 generic（反误报守卫） | `sync-seh/sentinel-without-retained-is-generic` | `tests/sync_call.cpp:1517` |
| 嵌套两帧整链 retain / 一次整链注销 | `sync-seh/nested-retain-chain` | `tests/sync_call.cpp:1117` |
| handler `ContinueExecution` 后保留帧仍在、哨兵命名停 | `sync-seh/handler-continue-return-sentinel` | `tests/sync_call.cpp:1173` |
| WndProc 生产者的 SEH 路由（不执行 Normal 销毁） | `sync-seh/wndproc-seh-return-sentinel` | `tests/sync_call.cpp:1352` |

以上均实际运行通过；没有发现空的/恒真断言导致的假覆盖。`sehPumpStartsEpisode` 的恒等断言是唯一偏弱处，已单列。

## Mutation proofs（独立执行；每次均恢复原字节并校验 sha256）

备份/恢复在树外；`mutation-restore-hashes.txt` 记录原始/最终 hash：`guest_call.cpp` = `cbac70843ded4fd8ffb1fda8e0d9ff427399e6dec912cd58322fedb5306fd938`，`seh_boundary.cpp` = `22070066fac0052ae7e02026c0747831a8c05e9c855c781f235d944fdd015e4a`（最终读数与原始一致）。

| # | 机制（真实源码改动） | 构建（`--parallel 4`） | 红证据 | 恢复后 |
|---|---|---|---|---|
| 1 | `guest_call.cpp` `retainSyncFramesForSeh` 的 base 改回 `frames_.size()-1`（**top-only retain**，忽略 `from_depth`） | `lift-sync-call lift-seh-boundary` exit 0 | `lift-sync-call: 489 checks, 3 failures`（nested 链 `retainedSehCount` 2→1、depth 0→1、`!active()`；`sync_call.cpp:1144,1161,1162`）；`seh-boundary: 206 checks, 9 failures`（mixed-reject 被部分标记、reset 链、count；`seh_boundary.cpp:359-364,414,424,437,460`） | hash 一致；重建后 sync-call 489/0、seh-boundary 206/0 |
| 2 | `guest_call.cpp` `popSyncFrame` 的 `if (frames_.back().seh_retained)` 改 `if (false && ...)`（**允许 pop retained 顶帧**） | 同上 exit 0 | `lift-sync-call: 489/4 failures`（`pop-sync-frame-refuses-retained`：pop 成功、err 空、depth 1→0、hasRetained false；`sync_call.cpp:1570-1573`）；`seh-boundary: 206/5 failures`（mixed-reject：`popSyncFrame` 成功、depth、后续 `popRetainedSehFrame` 失败；`seh_boundary.cpp:375-382`） | hash 一致；重建后 489/0、206/0 |
| 3 | `seh_boundary.cpp` `s.pop_retained = false` 改 `true`（**pump 收口改回 pop**） | `lift-seh-boundary lift-sync-call` exit 0 | `seh-boundary: 206/8 failures`（6×`!s.pop_retained`、应用决策后 depth 1→0、分类失败；`seh_boundary.cpp:571-612`）；`lift-sync-call: 489/1 failure`（handler-continue `!settle.pop_retained`；`sync_call.cpp:1242`） | hash 一致；重建后 206/0、489/0 |
| 4 | `guest_call.cpp` `classifySyncSentinel` 恒返回 `PostSehResolved`（**破坏 pending 分类**） | 同上 exit 0 | `lift-sync-call: 489/7 failures`（handler/second-episode/wndproc 的 pending 分类、`post-seh-pending-sentinel` 分类与“尚未收口”文案；`sync_call.cpp:1206,1235,1330,1341,1376,1433,1451`）；`seh-boundary: 206/2 failures`（pending 分类；`seh_boundary.cpp:520,539`） | hash 一致；重建后 489/0、206/0 |

收尾：`git grep MUTATION -- apps/emulator-lift` 无命中；dev 树无 `*.orig` / `*.rej`；`.tmp/.../mutation-backup/` 已删除。日志：`mut{1..4}-*.log` 与 `mut{1..4}-restore-*.log` 均在 `change-review/`。

## 运行期证据（读日志；本次未重跑 ON CLI）

实现方 2026-12-16 02:02 产生的 ON / split=8 日志（shape 行 `split8-O2-lto-abi`）：

| 项 | `impl/on-boot240.log` | `impl/on-save10.log` |
|---|---|---|
| 正常退出 / stop | `stop : stopped @ eip=00498AE4（正常结局） — max-frames`（:3242） | `[plugin scenario-save10-field] exit: scenario-save10: survived`（:72291）；`stop : plugin-exit @ eip=00498AE4（正常结局） — plugin: exit (code 0)`（:72296） |
| frames | 240（:3244） | 300（`--max-frames=0`，:72298） |
| arena in_use/peak/surfaces | 108595152 / 108595152 / 21（:3247） | 95741880 / 120144696 / 258（:72301，与 boot 不同属正常） |
| table misses | 0（:3246） | 0（:72300） |
| sync-call | 18 / 18 / 0（:3253） | 60 / 60 / 0（:72307） |
| SEH 派发 | `raise=0 handler=0 unhandled=0`（:3252） | `raise=0 handler=0 unhandled=0`（:72306） |
| `[sync-call] ⛔` | 0 次 | 0 次 |

- 与报告/设计基线指纹一致（boot 240、stop 00498AE4、arena 三元组、misses 0、sync-call 18/18/0；SAVE10 survived、60/60/0、raise=0、无 `[sync-call] ⛔`）。
- **诚实边界**：日志本身不含进程数字 exit code，`exit 0` 来自实现报告；日志显示正常 stop 摘要且无 Trap。两次运行 `raise=0`，**未触达** sync-SEH 路径；这些读数只证明默认路径指纹未变，不能证明真实游戏 WndProc/font SEH 路由或 AotHost 接线。真实 SEH 路由仍无端到端证据（设计已登记 `<待核>`）。

## 残余风险 / 非阻塞建议

1. **AotHost 两行接线无 pure 夹具**（`aot_run.cpp:259,263`）：决策逻辑和栈语义被测试，调用点本身只能 code review；报告 §7 已写明。接受为本单残余。
2. **真实 SEH 路由未触发**：boot-240 / SAVE10 `raise=0`；协议夹具不执行真实 guest handler / WndProc 指令。旧 resume 帧 + SEH + resume 的组合仍无基线夹具（沿用设计 `<待核>`）。
3. **`sehPumpStartsEpisode` 是恒等函数**：pending 门的接缝价值有限；实质守卫在 `sehPumpSettlement` 与 `noteSyncSehPending/Resolved` 测试。
4. **`PostSehPending` 文案说“保留帧仍在，depth=N”随后整链注销**（按复审 S6 统一注销）：运行已停，属措辞上的快照时刻差异，无功能影响；可在后续把文案改成“派发时仍有保留帧”。
5. **generic 回退条件**：`None` 覆盖“无匹配 retained 帧”（含 top 是旧帧 / 非 retained sync 帧 / 槽值不符），不严格等于“全栈没有任何 retained 帧”；与设计“无匹配保留帧才用 generic”一致；若将来要更精确可采纳设计复审 S4 的措辞建议。
6. **陈旧注释**：`src/win32-shim/gdi32_font.cpp:661` 仍写“同步帧已 retain，等 pumpSyntheticEas 在 SEH 收口后 pop”，已与新生命周期（保留到哨兵 / run reset）不符。纯注释、非行为问题；建议后续顺手修正（本复审未改产品代码）。
7. **新用例名尚未作为 main 侧需求锚**：dev 不改 `data/requirements/**`；收口时由父级决定是否补 `verify:` 锚。`docs/03-emulator/v13/sync-seh/*` 的状态头仍写“尚未实现”，收口后按流程更新即可（非本实现范围）。
8. **第二上下文**：`AotWinmmRunner::pumpSeh` 的旧 `kContinuationEa` 扫描与 `AudioEngine::audio_calls_` 未动；当前无 sync 调用，沿用设计不在本单保证内。

## 最终树状态

- `git -C E:\Projects\amayui-re-dev status --porcelain=v1 --untracked-files=all`：恰为预期的 10 个 modified 文件（`src/core/guest_call.{h,cpp}`、`src/aot/lift_abi.{h,cpp}`、`src/aot/aot_run.cpp`、`src/aot/seh_boundary.{h,cpp}`、`src/gen/lift_gen_emit.cpp`、`tests/seh_boundary.cpp`、`tests/sync_call.cpp`）；无 untracked 文件。
- `git -C E:\Projects\amayui-re status --porcelain` 为空：main 只写 gitignored 的 `.tmp`；`data/requirements/**`、`docs/**`、`AGENTS.md`、`CTX.md`、`corpus/**`、`saves/**` 未改。
- dev `out` cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`（OFF / split=8）。
- `git -C E:\Projects\amayui-re-dev diff --check`：exit 0。`git grep MUTATION -- apps/emulator-lift`：无命中。dev 树无 `*.orig` / `*.rej`。
- 恢复后最终具名 CTest：`sync-call`、`seh-boundary`、`seh`、`guest-call` 4/4 Passed（exit 0）；直接运行 489/0、206/0、22/0、104/0。
- 复审日志/补丁/证据目录：`E:\Projects\amayui-re\.tmp\v13-seh\change-review\`（含 `review-*.log`、`mut*.log`、`mutation-*.txt`、`runtime-log-facts.txt`、两份 diff 存档）。
