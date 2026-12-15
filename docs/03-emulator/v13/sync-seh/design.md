# REQ-01M9V0ENYTWBNYF4HTQW875CNJ · sync 回调内 SEH / 嵌套 sync 帧保留 · 设计

> 状态（2026-12-16 入库）：设计已独立复审（`design-review.md`，GO-with-fixes），并已按用户裁决（SEH 仅用于退出路径；接受显式差异）实现（提交 `62aa5dcc`）。实现读数与 M1–M3 落实见 `impl.md`；独立变更复审见 `change-review.md`。设计正文中若干未修前的测试/时序声称以复审与实现报告为准。

## 结论 / 推荐方案

**结论（一句话）**：在现有 `status 3 = SEH-PENDING` 协议下，sync 帧不能再复现旧 resume 帧的“handler 处理完以后执行宿主续延并回原调用点”——对应宿主 C++ 帧已经在 `callGuestSync` 返回时消失；本设计把这一点**显式登记为语义差异**，并用“按 sync 调用深度保留整条链 → SEH 状态机收口只记 resolved、不提前 pop → 哨兵被派发时按保留帧识别 → 命名响亮停”替换当前“只 retain 栈顶 + 哨兵一律报栈损坏”的行为。**该差异必须由父级/用户批准；本文不把该差异当成已经裁决。**

**推荐范围**：

- 改 `src/core/guest_call.{h,cpp}`（按深度 retain / 保留帧生命周期 / 哨兵匹配 / 整链注销）、`src/aot/lift_abi.cpp`（`callGuestSync` 记录自身深度、哨兵 handler 分类）、`src/aot/aot_run.cpp`（`pumpSyntheticEas` 不再在 `seh_.busy()==false` 时 pop；改为标记 episode pending/resolved）。
- 改 `tests/sync_call.cpp` 扩具名用例；必要时扩 `tests/seh_boundary.cpp`。**不需要新 CTest，也不需要新生成器 / 合成 PE**（`sync-call` 已是顶层 pure 测试，且本文件有强 fake seam 和 user32 夹具）。
- ⛔ **不改** guest 可见 ABI：`@lift_call_guest_sync` 签名、`%GuestOut`、`GuestSyncKind`、`callGuestSync` 的 6 参数接口不变；不改 root/closure/shell 清单、FPU/XMM 或 ECX 语义、`pumpSeh` 的边界阈值。
- 若父级/用户要求“旧 resume 口径逐项一致”，则应停机另立设计：不是本单最小改动，见最后一节。

---

## 已核事实

> 核对命令：`node tools/requirements.mjs show REQ-01M9V0ENYTWBNYF4HTQW875CNJ`；两棵树 `git rev-parse --short HEAD` = `141f1382`，`git status --porcelain` 均空；本次未构建、未跑测试、未改动产品代码/文档/需求单。

### 需求与当前登记（文件行）

- 需求本身把缺口写得很具体：status 3 时 C++ 宿主帧已返回；`shimGuestSyncReturn` 响亮停；`retainSyncFrameForSeh` 只保留栈顶；WndProc 内“handler 处理完再正常返回”或嵌套 sync 抛 SEH 没有具名路由验证；不接受只“记录已知偏差”（`data/requirements/01M9V0ENYTWBNYF4HTQW875CNJ.md:11-27`）。
- S4b 已登记的同一偏差：`docs/03-emulator/v13/s4b/impl.md:164-168`、`:181`；复审登记在 `docs/03-emulator/v13/s4b/change-review.md:99` 与 `docs/03-emulator/v13/s4b/design-review.md:15,55,64,195`。
- 设计 §13.3.4：同步调用的异常族“沿宿主调用栈原样上行返回值”，status 3 之后由宿主块边界泵；它明确要求**保留 `GuestCallStack` 帧登记与边界槽**供 `pumpSeh` 证明“展开不跨宿主帧”，把判据改成找最内层登记边界槽（`docs/03-emulator/aot-function-abi-design.md:3736-3747`）；哨兵必须来自桩页发号，且正常路径没人派发它（同文件 `:3720-3721`）。§6.1 的同步 SEH 泵要求 handler 返回 disposition 后继续 state machine，且 `ContinueExecution`/`Transfer` 等有明确分支（同文件 `:2302-2336`）。
- 上一级的裁决记录里，“status 3 延后 pop + 保留帧”选的是 ⑤-1，**不是**本单的 sentinel return 裁决；该计划明确把“逃出后回调再正常 ret 到哨兵是否按异常族响亮停”列为需要一并裁决的事项（`docs/03-emulator/v13/v13-s4b/plan.md:198-207`；父裁决只记了 ⑤-1：`data/requirements/01M9R2K7WSF01NZ7FY34ZSXH1B.md:49-60`）。因此**不能引用旧裁决冒充 sentinel return 已有用户决定**。

### 当前代码路径（精确到函数）

1. **旧 resume 帧**：`GuestCallStack::start()` 建帧，边界槽写 `kContinuationEa`，帧里保存 `ret_ea`、`saved_esp`、`cleanup_bytes`、`fn`、`cont`、`caller_ecx`、`nested`；`start()` 后立即把 `cpu.eip = fn`、`cpu.esp = frame_esp`（`apps/emulator-lift/src/core/guest_call.cpp:14-68`）。
   - `resume()` 在 dispatcher 看到 `eip == kContinuationEa` 时被调用：恢复 `cpu.esp = saved_esp`、`cpu.ecx = caller_ecx`，执行 `cont`，然后 `cpu.esp = saved_esp + cleanup_bytes`、`cpu.eip = ret_ea`、`cpu.eax = shim_result`（同文件 `:70-156`）。同步帧被 `resume()` 明确拒绝（`:75-81`）。
2. **同步帧登记**：`callGuestSync` 当前只把 `frame_esp`（= `cpu.esp() - 4*(argc+1)`）和哨兵传给 `pushSyncFrame`；`Frame::saved_esp` 也被写成 `boundary_esp`，同步帧没有 `ret_ea`、`cleanup`、`cont`（`apps/emulator-lift/src/core/guest_call.cpp:162-191`；`apps/emulator-lift/src/aot/lift_abi.cpp:1607-1633`）。
   - `callGuestSync` 调 IR 前保存了边界，但**没有保存本次 shim 的入口 ESP / 自身帧深度**；status 3 时只调用 `retainSyncFrameForSeh()`，它只标 `frames_.back()`（`apps/emulator-lift/src/core/guest_call.cpp:224-239`；`lift_abi.cpp:1647-1660`）。
3. **status 3 的出口**：`callGuestSync` 把 status 3 映射成 `GuestSyncKind::Seh`、`next = kSehDispatchEa`，并回写 9 槽（`lift_abi.cpp:1679-1701`）；WndProc / font 生产者随即 `call.take_control = true; cpu.eip = kSehDispatchEa`（`apps/emulator-lift/src/win32-shim/user32_window.cpp:199-204`；`gdi32_font.cpp:660-665`）。此时同步调用的 C++ 宿主帧已经离开，但 `GuestCallStack` 里仍留着 sync 帧。
4. **`pumpSeh` 看哪里**：主循环只在 `cpu.eip == kContinuationEa || seh_.busy()` 时进 `pumpSyntheticEas`（`apps/emulator-lift/src/aot/aot_run.cpp:985-987`）。`pumpSeh` 在 `eip == kSehDispatchEa` 时把 `seh_guest_boundary_` 清 0，若 `calls_.active()` 则调用 `sehBoundaryOf()`；后者通过 `innermostBoundary()` 取**最内层登记帧**的槽和兜底值，再校验槽值，三态 Found / SlotMismatch / NoBoundary（`aot_run.cpp:271-311`；`apps/emulator-lift/src/aot/seh_boundary.cpp:19-31`）。`seh_.step` 返回 Transfer 时用 `seh_guest_boundary_` 阻止 `s.esp >= 边界槽` 的跨越运行（`aot_run.cpp:315-340`）。因此它依赖的是**登记帧**，不再扫 `kContinuationEa`。
5. **当前 SEH 收口时 pop**：`pumpSyntheticEas` 在 `seh_.busy()` 转 false 时，若 `calls_.hasRetainedSehFrame()` 就调用 `popRetainedSehFrame()`（`aot_run.cpp:246-260`）。注意 `Seh::busy()` 只表示状态机层/待办是否清空；**handler 返回 ContinueExecution 时，`Seh::step` 会装载 CONTEXT、弹出 layer、返回 Transfer，`busy()` 已经是 false**（`apps/emulator-lift/src/core/seh.cpp:482-551`）。也就是说：此时 guest 回调可能还在继续执行，但帧已经被 pop。
6. **handler disposition**（当前 `seh.cpp` 行为，不由本设计改动）：
   - Raise+`ContinueExecution(1)`：非连续异常（`EXCEPTION_NONCONTINUABLE`）→ 独立停因 `noncontinuable_violation`；可继续 → 装载 CONTEXT、`pop_back` layer、返回 Transfer（`seh.cpp:482-551`）。
   - `NestedException(2)`：当前只记一行日志，**按 ContinueSearch 往下走**（`:553-557`），不是嵌套异常语义。
   - `ContinueSearch(0)`：推进 `pRN` 到下一条 record；走到链尾 → Stop（`:558-571`）。
   - Unwind 相位 handler 的返回值被忽略，由 `TargetFrame` 收口；到目标后 `finishUnwind()` 写 `fs:[0]` 并 Transfer（`:573-579`、`:582-...`）。
7. **哨兵为什么响亮停**：`guestSyncSentinel()` 懒登记 `lift!__guest_sync_return`（`addRuntime`，Stdcall、0 参数），handler 是 `shimGuestSyncReturn`（`lift_abi.cpp:1508-1523`）。该 handler **无条件**置 `running=false`、`stop_kind=Trap`、`stop_why="... callee 没有 ret 回哨兵 / guest 栈被动过"`，并打 `[sync-call] ⛔`（`:1479-1487`）。正常 sync 返回时，guest 的 `ret` 会把哨兵弹进 EIP，IR 的 `@lift_call_guest_sync` 仍活着并收到 status 0，哨兵从未被“派发”；只有 status 3 后宿主 C++ 帧已经消失，guest 再 `ret` 到哨兵时才会被 dispatcher 当作桩 shim 调用，于是进 `shimGuestSyncReturn`。当前 handler **没有查看任何 sync 帧**，所以会把“SEH 处理后正常回哨兵”误报成“callee 没 ret / 栈被动过”。
8. **嵌套当前缺口**：内层 status 3 时 `retainSyncFrameForSeh` 标内层；外层 status 3 时，栈顶仍然是内层 sync 帧，于是又标内层，**外层从未被标**。收口时 `popRetainedSehFrame` 只弹内层一次，外层留在 `frames_` 里；`hasRetainedSehFrame()` 只检查栈顶，之后返回 false（`guest_call.cpp:242-266`）。这是“只 retain 栈顶”的准确机制，不只是描述性风险。
9. **现有测试**：`tests/sync_call.cpp:186-244` 只断言 status 3 后“边界还在”并手工 `popRetainedSehFrame()`；`tests/sync_call.cpp:517-544` 的 WndProc Seh 用例也只断言 retain / 手工 pop。`tests/seh_boundary.cpp:88-132` 测的是旧帧 + sync 帧嵌套时的 LIFO 最内层边界，**不执行 SEH，也不验证多层 sync 帧同时 retain**。`tests/seh.cpp` 驱动 `Seh` 状态机，但不含 `GuestCallStack`。**没有任何现有夹具把 `GuestCallStack` 的 SEH 保留、`shimGuestSyncReturn` 和 handler disposition 串起来。**
10. **读数**：最新 U2 日志显示 boot-240 `SEH 派发(raise=0 handler=0 unhandled=0)`、`sync-call=18/18/0`（`docs/03-emulator/v13/u2-font/logs/on-boot240.log:3267-3268`），SAVE10 同样 `raise=0 ...`、`sync-call=60/60/0`（`docs/03-emulator/v13/u2-font/logs/on-save10-excerpt.txt:14-15`）。**真实游戏路由没有触发本路径**；不能用它们证明修复。`docs/03-emulator/v13/s4b/logs/boot240.log:3240` 也是 raise=0。

### 明确假设（不是已核事实）

- **旧 resume 帧在“回调内 SEH 处理完再正常返回”这条完整路径上，只有代码证据，没有具名夹具**：`tests/guest_call.cpp` 只测正常 resume；`tests/seh.cpp` 不碰 `GuestCallStack`；`tests/seh_boundary.cpp` 只测登记与边界三态。因此“旧 resume 口径”的具体行为（尤其 host continuation 的副作用与返回点）仍是 `<待核>`，需要新增一个旧帧+SEH+resume 的基线夹具，或真实路由读数。
- 本设计假设 `post-SEH` 回哨兵时 `cpu.esp()` 回到 `callGuestSync` 进入时的 shim 入口 ESP（`ret n` 弹完参数和哨兵之后）。这一点由 x86 stdcall 布局推出，现有测试没有真实执行该路径；需要 WndProc/嵌套夹具确认。
- 本设计假设 `GuestCallStack` 的 sync 帧在 `callGuestSync` 返回后仍能通过 `cpu.calls` 被哨兵 handler 看到（当前 `initGuestCalls()` 的装配确实是同一 `GuestCallStack`；见 `tests/fake_x86.h` 的 `initGuestCalls()` 与 `tests/sync_call.cpp:136-156`）。

---

## 现路径 vs 目标语义

### A. 旧 resume 帧（现状，作为对照）

1. shim 铺旧帧：`[esp] = kContinuationEa`，帧保存 `ret_ea / saved_esp / cleanup_bytes / cont / caller_ecx`（`guest_call.cpp:37-67`）。
2. guest 回调抛 SEH。shim 把 `eip` 交给 `kSehDispatchEa`，`Seh` 状态机 busy；主循环在块边界进 `pumpSyntheticEas`。
3. `pumpSeh` 看到 `calls_.active()`，用 `sehBoundaryOf` 找到该旧帧的槽（登记值 `kContinuationEa`）；handler 被调用，`seh_.step` 按 disposition 推进。展开落点若跨过该槽，`s.esp >= boundary` 直接 Stop（`aot_run.cpp:324-338`）。
4. 若 handler 在回调内部处理异常，控制仍留在回调内；回调最后 `ret` 回到 `kContinuationEa`，主循环在 `aot_run.cpp:223-241` 调 `calls_.resume()`，执行宿主续延并恢复 `saved_esp + cleanup`、`ret_ea`。
5. 若异常最终无人处理、或展开跨过边界，`pumpSeh` / `resume` 会响亮停。
6. **证据边界**：步骤 4 的“SEH 处理完仍能回到 kContinuationEa 并 resume”是代码可推导行为，但没有直接夹具；<待核>。

### B. 同步帧（现状，缺口所在）

1. host shim 调 `callGuestSync`：`pushSyncFrame` 登记 sync 帧（槽值 = 桩页哨兵）；`callGuestSync` 调 `@lift_call_guest_sync`，后者在当前 guest 栈压参数 + 哨兵，真调 `@g_<callee>`。正常返回 status 0 时，`callGuestSync` 立即 `popSyncFrame`。
2. 若回调内抛 SEH，IR 返回 status 3（或 HANDOFF 续接里 `kSehDispatchEa` 被 `cs_seh_cur` 收成 status 3，`lift_gen_emit.cpp:10591-10658`）。此时 `callGuestSync` 已经返回，**执行 producer 续延的那一段 C++ 代码也已经返回**；`wndProcSyncCall` 只能把 `cpu.eip = kSehDispatchEa`、`take_control = true`（`user32_window.cpp:199-204`）。
3. 主循环 `pumpSeh` 使用该 sync 帧作为边界；handler 返回后 `Seh::step` 可能已经 `busy() == false`，但 guest 回调仍可能继续运行。
4. 当前 `pumpSyntheticEas` 在 `!seh_.busy()` 后立刻 `popRetainedSehFrame()`（`aot_run.cpp:254-260`）。于是“SEH 状态机收口”与“sync 回调结束”被混为一件事；但回调可能之后才 `ret`。
5. 回调最终 `ret` 到哨兵 → 桩 shim 被派发 → `shimGuestSyncReturn` 无条件报“callee 没有 ret / 栈被动过”并 Trap。**没有 C++ 帧、没有 `cont`、没有 producer 续延，也没有用于恢复 D 调用点的状态。**
6. 嵌套时，只有内层被标 retained；外层未标、收口后残留（见“已核事实”8）。

### C. handler 返回值与嵌套在当前路径上的落点

| 情况 | `seh.cpp` 当前行为 | sync 路径当前后果 | 目标后果（本设计） |
|---|---|---|---|
| `ContinueExecution(1)`，可继续 | 装载 CONTEXT、弹 level、Transfer、`busy()` 变 false | 帧立刻被 `pumpSyntheticEas` pop；回调继续后若再抛 SEH，边界可能已经丢失；最终回哨兵报“栈被动过” | **不 pop**；只标 `seh_resolved`；帧继续作为最内层边界。回哨兵时按已 resolved 的 sync 帧识别并命名停。 |
| `ContinueExecution(1)`，非连续 | `noncontinuable_violation` + Stop | 运行停止；帧留在表里/不走到哨兵 | 运行停止；保留帧不用于继续执行，不做静默续跑。 |
| `NestedException(2)` | 记日志后按 ContinueSearch | 后续由下一 record 处理；若处理/未处理见下 | 不改 `seh.cpp`；现行为不变，帧一直保留到哨兵或 Stop。 |
| `ContinueSearch(0)` | 推进 record；链尾 Stop | 若最后无人接 → Stop；若下次 handler 接到，帧仍在 | 同上；接到则按当前 disposition 继续，帧仍保留。 |
| 展开相位返回非 0 / 0 | 忽略返回值，按 TargetFrame 收口 | 若落点跨过 sync 边界 → 既有 `UnhandledException` Stop | 不改；仍由 `s.esp >= 边界` 响亮停。 |
| 回调内处理完，回调正常返回 | 不涉及；旧 resume 在 `kContinuationEa` 调 `resume()` | **当前必响**（`shimGuestSyncReturn`），且消息不准确 | **仍响亮停**，但明确“SEH 后回哨兵 / 宿主续延已在 status 3 退出，无法恢复”；不执行 producer Normal 副作用，不伪报“callee 没 ret”。这是显式差异。 |

### D. 四种目标场景

**(a) sync 回调抛 SEH，handler 处理，然后回调正常返回**

- **旧 resume**：如果 handler 在回调内解决，回调能回到 `kContinuationEa`，`resume()` 执行宿主续延（例如 WndProc 的返回值/后续副作用），回到原调用点；这是旧路径的预期口径（但现有夹具未直接覆盖，<待核>）。
- **sync 目标**：status 3 时该次 shim 的 C++ 续延已经返回，**不可恢复**。本设计不伪装成功：保留整条 sync 链，SEH 收口只标记 `seh_resolved`；回调回哨兵时识别为“SEH 后回哨兵”，**命名响亮停**；不执行 `Normal` 分支的宿主副作用（例如 `DestroyWindow` 不销毁窗口、`CreateWindowExA` 不处理 -1、font 不 free），不把 WndProc 的返回 EAX 当结果继续。**差异：旧 resume 能继续宿主续延；sync 只能停。**
- 这是本单需要父级/用户明确签字的差异；不能只写进文档。

**(b) sync 回调抛 SEH，控制最终回到 sync 哨兵**

- 哨兵是 `lift!__guest_sync_return` 桩 EA，所有 sync 调用**共享**同一个哨兵（`guestSyncSentinel` 懒登记并复用 addRuntime，`lift_abi.cpp:1508-1523`）。
- **区分依据不是“EA 是不是哨兵”**（所有调用都一样），而是：
  1. 正常 sync 返回时，哨兵被 guest `ret` 弹入 EIP，`@lift_call_guest_sync` 还活着，返回 status 0；**哨兵不会被派发**。
  2. SEH 后 C++ 帧不在了；guest `ret` 到哨兵时，`cpu.eip == 哨兵` 会被 dispatcher 当成桩 shim 派发——**只有派发才进 `shimGuestSyncReturn`**。
  3. 在派发时，最内层 sync 帧的 `seh_retained`、`frame_value == sentinel`、`saved_esp == cpu.esp()`（入口 ESP 已恢复）以及 `seh_resolved` 可以进一步区分“SEH 已处理后正常回哨兵”“SEH 仍 pending/异常回哨兵”和“没有任何保留帧的非法派发”。
- **目标行为**：
  - 有匹配的、已 resolved 的保留帧：命名响亮停，说明 SEH 已处理、宿主续延不可恢复；随后注销整条链。
  - 有匹配的保留帧但未 resolved：命名响亮停（“SEH 尚未收口/状态不符时哨兵被派发”），不静默继续。
  - 栈顶不是保留帧，或没有 sync 帧 / ESP 不匹配：保留现有的 generic 响亮停（这才是“callee 没 ret / 栈被动过”适用的情形），不把所有哨兵派发都误标为 SEH。
- **为什么不能“按 status 0 续跑”**：`@lift_call_guest_sync` 已经返回；即使从哨兵处把 `eip` 写回某个 `ret_ea`，也丢掉了 producer 的 Normal 续延、shim 的调用结果和 D 体调用点恢复状态。这不是最小改动，且会比现状更糟（静默做一半）。

**(c) 嵌套 sync 调用，内层回调抛 SEH**

- 两个 `callGuestSync` 的 C++ 帧会依次随 status 3 离开；外层也会看到 status 3 并调用 retain。
- **目标**：每个 `callGuestSync` 记录**自身帧深度**（push 后），status 3 时从自身 depth 到栈顶标记保留；外层补标时链 base 取最小 depth。这样内层和外层都 retained，`innermostBoundary` 仍指向内层（最内层）边界。
- 若内层 SEH 在内层回调内解决：内层先回哨兵 → 识别为已处理回哨兵 → **停**，不恢复外层；外层 syn 帧和 WndProc 的 Normal 续延也不执行。若异常展开要跨过内层边界去外层 → `pumpSeh` 既有的 `s.esp >= 边界` 判据响亮停（不会把外层当“接管者”）。
- 若只有外层 status 3、内层没有：外层按自身 depth retain，仍保持已有的边界语义。
- 若嵌套中夹了旧 resume 帧：本设计只允许从自身 depth 起全为 sync 帧；遇到非 sync 帧时报错并响亮停（不误以为可以跨类型“保留”）。<待核>（该混合路径无现有路由）。

**(d) 外层 WndProc sync 帧下的回调再次 SEH**

- 外层 WndProc sync 帧本身：场景同 (a)；status 3 时 WndProc 的 Normal 续延已经离开（`wndProcSyncCall` 的 `Seh` 分支只设 `eip=kSehDispatchEa`、`take_control=true`，不做任何 Normal 副作用，`user32_window.cpp:199-204`）。回哨兵时命名停，`DestroyWindow`/`ShowWindow`/`CreateWindowExA`/`UpdateWindow` 等不会执行 Normal 副作用。
- WndProc 调用嵌套 sync（如 `SendMessageA` → 另一个 proc）：场景同 (c)。内层是当前最内层边界；外层 WndProc 帧在链里但不在栈顶。内层 SEH 处理后回哨兵，停，不恢复外层。
- 外层 WndProc 的异常若想被**外层** handler 接住但需要展开越过内层 sync 边界：现有 `pumpSeh` 的“跨宿主帧”判据会 Stop；不引入新的跨层续跑。

---

## 最小设计

### 1. 状态 / 数据结构

在 `GuestCallStack` 内（全部 host-only，不进入 guest 可见布局）：

- `Frame` 已有 `sync`、`frame_esp`、`frame_value`、`seh_retained`。增加：
  - `seh_resolved`：本 episode 的 SEH 状态机是否已收口（`note...Resolved` 置位，新的 pending 清零）。
  - `saved_esp`：**对 sync 帧改为保存 `callGuestSync` 入口时的 `cpu.esp()`（shim 入口 ESP）**，不是边界槽地址。旧帧的 `saved_esp` 语义不变。
  - 保留 `frame_value` = 哨兵；不要求每个调用唯一哨兵（共享桩 EA 仍成立）。
- `GuestCallStack` 增加链基址 `seh_chain_base_`（`frames_` 的下标，0 起）和一个 `std::size_t` 的 retained 集合语义（可用 base + 每帧 bool 表达，不必额外分配）。
  - 不变量：所有从 base 到栈顶的帧都是 sync 且 `seh_retained`；否则 loud fail。

### 2. 接口变化（host API，不是 guest ABI）

建议（名字可随实现微调，语义固定）：

```cpp
// 记录 sync 帧。entry_esp = 本次 callGuestSync 进入时 cpu.esp()（shim 入口，指向 guest ret_ea）
bool pushSyncFrame(X86& cpu, const char* api, std::uint32_t boundary_esp,
                   std::uint32_t entry_esp, std::uint32_t slot_value, std::string* err);

// 从 from_depth（1 起，= 本次 callGuestSync push 后的 depth）到栈顶全部标 retained。
// 外层随后 status 3 时会以更小 depth 再标一次；base = min。非 sync 帧 ⇒ false+err。
bool retainSyncFramesForSeh(std::size_t from_depth, std::string* err);

// AotHost 在 pumpSeh 开始/成功收口时调用（仅影响 retained 帧的 episode 状态）
void noteSyncSehPending();     // resolved=false
void noteSyncSehResolved();    // resolved=true

// 哨兵 handler 用：只看最内层帧；匹配 sentinel + saved_esp/entry，
// 返回 None / PostSehResolved / PostSehPending / EspMismatch（并带回 api/depth）。
SyncSentinelClass classifySyncSentinel(std::uint32_t sentinel, std::uint32_t esp,
                                       const char** api, std::size_t* depth) const;

// 停止时注销整条 retained 链（base..top），无参可弹 / 无隐式重建。
bool popRetainedSehFrame(std::string* err);
```

说明：

- `pushSyncFrame` 当前把 `saved_esp` 取成 `boundary_esp`（`guest_call.cpp:179`）；这是**为什么要改**：旧赋值无法判断最终回哨兵的入口 ESP。sync 帧不可 `resume()`，因此改 `saved_esp` 不影响旧帧语义。
- `retainSyncFrameForSeh()` 的单帧形状应改为上述按 depth 的版本；旧测试可改调新接口。不得保留“只标栈顶”的旧实现作为默认路径。
- `popRetainedSehFrame()` 语义改为“从 chain base 到栈顶一起注销”；单帧时与旧行为相同。先校验全部为 `sync && seh_retained`，否则 false+err，不部分 pop。
- `hasRetainedSehFrame()` 可以保留（建议改为“存在任意 retained”或保持 top 语义并写清；AotHost 不再依赖它做 pop）。

### 3. `callGuestSync` 改动（最小）

```text
entry_esp = cpu.esp()                       // 在 push 之前
pushSyncFrame(cpu, api, frame_esp, entry_esp, ret_sentinel, &err)
own_depth = cpu.calls->depth()              // push 后；内层嵌套时后续会变多
...
r = lift_call_guest_sync(...)
if (r.status == 3) {
    if (!cpu.calls->retainSyncFramesForSeh(own_depth, &err)) { loud Trap; return Stop; }
    // 不 pop；9 槽照旧回写；返回 kind=Seh / next=kSehDispatchEa
}
else {
    popSyncFrame(&err)                      // 其他状态保持现状
}
```

关键点：

- `own_depth` 必须是**本次 call 的帧深度**，不能用返回时的 `depth()`（嵌套内层 status 3 后会留下内层帧）。
- 外层 status 3 时 `own_depth` 仍是外层帧深度；从该 depth 标到栈顶会把内层也纳入同一链。这样不需要扫描栈，也不需要知道“哪个帧是调用者”。
- 不改变 status 0/1/HANDOFF/BAIL 的映射；不改变 `GuestSyncResult` / `GuestOut` / `GuestSyncKind`。
- retain 失败仍然是现有的命名 Trap（保持现有 `stop_kind=Trap` / `stop_why` 路径），不得静默。

### 4. `AotHost` / `pumpSeh` / `pumpSyntheticEas` 改动

- `pumpSeh` 的边界查找和 `s.esp >= seh_guest_boundary_` 判据**不改**：它继续使用 `innermostBoundary()`，现在最内层是尚未弹出的 retained sync 帧。保留帧跨多个 SEH episode 存续时，这个判据依然代表该回调的边界。
- `pumpSyntheticEas`：
  - 在调用 `pumpSeh` 前（`seh_.busy()` 分支）调用 `calls_.noteSyncSehPending()`；
  - `pumpSeh` 返回 `Pump::Handled` 且 `!seh_.busy()` 时调用 `calls_.noteSyncSehResolved()`；
  - **删除**现有的 `if (!seh_.busy() && calls_.hasRetainedSehFrame()) popRetainedSehFrame()`（`aot_run.cpp:254-260`）。
- 理由（关键设计判断）：`seh_.busy()==false` 只是 SEH 状态机的派发层收口；它在 `ContinueExecution` 装载 CONTEXT 后就为真，而 guest 回调仍可能继续执行（`seh.cpp:544-551`）。此时 pop 会把边界和“回哨兵时如何识别”的证据一起扔掉。**只有哨兵被派发（或 run 停止）才证明该 sync 回调的 guest 控制终点**。因此本设计选“保留到哨兵”，而不是继续在 `busy` 转 false 时 pop。
- `pumpSeh` 本身无需新增控制流；如果实现中发现非 `kSehDispatchEa` 入口的 sync 异常（见风险），应在 episode 起始统一定位边界，而不是靠旧 `seh_guest_boundary_` 残留。
- `AotHost::run` 开头 `seh_.reset(); calls_.reset();`（`aot_run.cpp:414-415`）保留：run 边界清空所有保留帧。

### 5. 哨兵 handler 改动（`shimGuestSyncReturn`）

```text
sentinel = call.def ? call.def->stub_ea : 0
cls = (cpu.calls ? cpu.calls->classifySyncSentinel(sentinel, cpu.esp(), &api, &depth) : None)

if (cls == PostSehResolved) {
    why = "proto-dabi: 同步调用 <api> 的哨兵在 SEH 已处理后被派发；"
          "status 3 返回时宿主 C++ 帧已退出，旧 resume 续延无法恢复（显式差异）⇒ 响亮停"
}
else if (cls == PostSehPending) {
    why = "proto-dabi: 同步调用 <api> 的 SEH 尚未收口时哨兵被派发（保留帧仍在）⇒ 响亮停"
}
else if (cls == EspMismatch) {
    why = "proto-dabi: 同步调用 <api> 的 SEH 回哨兵 ESP 不等于入口 ESP（期望 ... 实际 ...）⇒ 响亮停"
}
else {
    why = 现有 "callee 没有 ret / guest 栈被动过"       // 无保留帧时才成立
}

set running=false, stop_kind=Trap, stop_why=why, call.result=0
if (cls == PostSehResolved || cls == EspMismatch) {
    std::string err;
    if (!cpu.calls->popRetainedSehFrame(&err)) {
        std::fprintf(stderr, "[sync-call] ⛔ %s\n", err.c_str());  // 不静默
    }
}
fprintf(stderr, "[sync-call] ⛔ %s\n", why)
```

实施注意：

- `why` 必须放在线程局部静态缓冲（现有做法），不能指向 `std::string` 局部；`api` 是帧中的稳定字符串字面量，但在 pop 前先拼/复制。
- `call.def` 在 `invokePrepared` 中始终设置；若为 null 则退回 generic，不 deref。
- 处理后**不**执行 `call.take_control` / 不重建帧 / 不写回 `ret_ea` 作为成功返回；继续使用现有 shim 返回值 / stop 路径。`invokePrepared` 在 `running=false` 后仍可能按非 take_control 弹 4 字节并写 `ret_ea`，与当前 handler 行为一致（停点语义不因本改动而恢复成功）。
- 该 handler 是 `ShimFn`，签名不变；不需要改变 `addRuntime` 的参数/参数个数。
- `classify` 检查最内层帧是否 `sync && seh_retained` 且 `frame_value == sentinel`；`esp` 等于 `saved_esp` 才判 post-SEH 正常回哨兵。共享哨兵下，这比“看 sentinel 值”可靠。嵌套时最内层就是当前返回者；外层仍在链中但不应是当前栈顶。

### 6. 不变量

1. **retain 完整性**：任何 `callGuestSync` 从 status 3 返回，自身帧及其上所有同步帧都属于同一 retained 链；外层不能只留内层。
2. **生命周期**：retained 帧在 SEH 状态机 `busy()` 转 false 时**不 pop**；只置 `resolved`。只有哨兵被派发（停）或 run reset 才清除。
3. **边界**：`pumpSeh` 的最内层边界始终是当前活动 sync 回调的槽；回调尚未结束前不消失。
4. **不静默**：没有保留帧的哨兵派发、保留帧但未 resolved、ESP 不匹配、retain/pop 失败，全部命名 Trap；不把 SEH 后回哨兵当 Normal，不把 `Normal` 副作用补做一半。
5. **不误报**：只有无匹配 retained 帧时才使用“callee 没 ret / 栈被动过”；有 retained 帧时消息必须说明 SEH/宿主续延已退出。
6. **ABI 不变**：guest 可见函数签名、`%GuestOut`、`GuestSyncKind`、`kSehDispatchEa`、`kContinuationEa`、root/closure/shell 清单均不变；不做 FPU/XMM 或 ECX 恢复。

### 7. 为什么这是最小安全行为 / 为什么无法复现旧 resume

- 旧 resume 的续延是 `Frame::cont` 这个可调用宿主对象，加上 `ret_ea` / `cleanup_bytes` / `caller_ecx`；`resume()` 可以在回调回 `kContinuationEa` 时执行它。sync 帧的 producer 续延是 `callGuestSync` 返回之后位于 shim 函数里的普通 C++ 代码（`user32_window.cpp:188-212` / `gdi32_font.cpp:643-695`）；status 3 已让该函数返回，**没有对象可供调用**。
- 即使给 sync 帧补 `ret_ea` 并直接写 `cpu.eip`，也会跳过：producer 的 Normal 副作用、shim `ShimCall` 的结果处理、D 体调用点的恢复，以及外层 `callGuestSync` 的结果链。那不是“等价”，而是伪造一个未执行完的返回。
- 要在不停止的情况下保持旧口径，必须改变控制流之一：
  - **⑤-3 类**：在 `@lift_call_guest_sync` / host C++ 帧仍活着时内联跑 SEH 泵（并递归进 guest handler）；控制流和 host 栈复杂度显著更大。
  - **延迟续延协议**：让 producer 把 Normal 续延和 D 调用点恢复信息登记在帧上，之后由哨兵 handler 执行；需要每个 producer 改造、处理嵌套与 shim 结果，且要定义与 `GuestSyncResult` 的关系。比本单大得多。
- 因此本单主张：**采用显式差异 + 无静默的命名停**。这不是“记录已知偏差”：它改变了嵌套 retain、保留帧生命周期、哨兵分类和具名夹具；但差异本身仍需用户/父级签字。

---

## 守卫 / 夹具计划

### 位置与 CTest

- 扩 `apps/emulator-lift/tests/sync_call.cpp`（已有强 `lift_call_guest_sync` / `lift_call_guest_sync_present` 假接缝、`SyncFixture`、`setupUser32`、WndProc 生产者用例；见 `tests/sync_call.cpp:56-120,392-430`）。
- 可选：把纯 `GuestCallStack` 的“按深度 retain / 整链注销”用例加到 `tests/seh_boundary.cpp`（该文件已测嵌套 LIFO 和同步帧不 resume，但不测 SEH retain）。
- `sync-call` 已在顶层无条件注册（`apps/emulator-lift/CMakeLists.txt:688-690`），是 pure 档；**无新 CTest、无新 target、无生成器/合成 PE**。新用例名用 `sync-seh/...`，不复用/改动已有 `sync-call/*` 期望；现有 `sync-call` 322 checks 不需改写既有断言。

### 精确用例（建议）

#### 1. `sync-seh/nested-retain-chain`（直接抓“只 retain 栈顶”）

- 构造外层 + 内层两个 `callGuestSync` 帧（可用强 fake seam 在第一次 `lift_call_guest_sync` 调用里重入调用一次 `callGuestSync`；外层 fake 让 cpu.esp 先下移一段以形成不同入口 ESP；两层都返回 status 3）。或退一步直接 `pushSyncFrame` 外层 + `callGuestSync` 内层。
- 断言（修后）：
  - 外层 `callGuestSync` 返回 `Seh`；
  - `depth()==2`；
  - 新 accessor / 语义证明链：**内层和外层都是 retained**（例如 `retainedSehCount()==2`，或 `retain` 从 depth 1 生效后对外层 `pop` 的校验）；
  - `innermostBoundary(&slot)` == 内层槽，`sehBoundaryOf()==Found`；
  - 调一次 `popRetainedSehFrame()` ⇒ `depth()==0`、`!active()`、`!hasRetainedSehFrame()`；再调一次必须 false+err。
- 当前 HEAD 会红：外层从未被标，第一次 pop 只掉内层，`depth()==1`；若只标栈顶并保留外层，`retainedSehCount()`（或链校验）也不满足。
- 额外：调 `noteSyncSehResolved()` 后 `depth()` 仍为 2（证明不在 SEH 收口时 pop）。若当前 HEAD 无此 API，可在实现时以固定行为断言；回归条件是“把 `pumpSyntheticEas` 的自动 pop 改回来”必须导致该期望失败。

#### 2. `sync-seh/handler-continue-execution-return-sentinel`（正常 handler 返回 / 显式差异）

- 使用 `tests/seh.cpp` 的裸 `Seh` 驱动方式（TEB + 异常链 + `RaiseException`/`RtlUnwind` bootstrap shims；必要时让 fake seam 走真实 `RaiseException`），让 handler 返回 `ContinueExecution(1)`（可继续；必要时设置 CONTEXT 到回调内 catch）；在测试中模拟 `pumpSyntheticEas` 的 episode 边界调用 `noteSyncSehPending()` / `noteSyncSehResolved()`。
- 断言：
  - handler 返回后 `seh().busy()==false`（至少状态机层松开），但 `GuestCallStack` 帧**仍在**、`depth()==1`、`seh_retained && seh_resolved`；
  - 模拟回调正常 `ret` 到哨兵（设 `cpu.esp` 为该 sync 帧入口、`cpu.eip=sentinel`），通过 `shims.invokeByIdOutcome` 调 `lift!__guest_sync_return`：
    - `outcome.kind == Stop`，`!cpu.running`，`stop_kind == Trap`；
    - `stop_why` 包含 `SEH`、`宿主` / `续延` / `无法恢复`、对应 `api`；
    - `stop_why` **不含**现在这句“callee 没有 ret 回哨兵 / guest 栈被动过”（避免误报）；
    - `depth()==0`（整链注销）；
    - 不产生 Normal 副作用（按 producer 场景选中 DestroyWindow 则窗口仍在等）。
  - `ContinueExecution` 的非连续分支仍由现有 `tests/seh.cpp` 的 `caseE` 证明；本用例不重复。
- 当前 HEAD 红：`shimGuestSyncReturn` 无条件 generic，且不检查/不注销帧；预期消息/深度都失败。
- 如果实现选了“不记 resolved”的简化版，此用例仍应断言“有 retained 帧即命名停”，但 `resolved` 相关断言删除；本设计推荐保留 resolved 以区分 pending/handled。

#### 3. `sync-seh/sentinel-without-retained-is-generic`（防误报扩大化）

- 不建 sync 帧（或只建普通帧），直接派发哨兵 stub。
- 断言：仍然是现有 generic 响亮停（`stop_why` 含“没有 `ret` 回哨兵 / guest 栈被动过”），不是“SEH 已处理”；`depth` 按原状态不变。当前 HEAD 与修后都应绿；防止把任何哨兵派发都误标 SEH。

#### 4. `sync-seh/wndproc-seh-return-sentinel`（WndProc 路由）

- 复用 `caseWndProcDestroy()` 的 `DestroyWindow` / `WM_DESTROY` 夹具：`beginFake(..., status=3, next=kSehDispatchEa)`，`invokeByIdOutcome` ⇒ `oc.kind==Seh`；current sync 帧 retained，窗口未被销毁。
- 调 `noteSyncSehPending()` 再 `noteSyncSehResolved()`（模拟 SEH handler 完成）；模拟 WndProc 正常 `ret 16` 回到哨兵（`cpu.esp=entry`，入口处写 `kWndRetEa`），调哨兵 shim。
- 断言：Stop/Trap；`stop_why` 点名 `DestroyWindow/WM_DESTROY` 并说明 SEH 后回哨兵/宿主续延不可恢复；`windows_.find(hwnd) != nullptr`（Normal 的 destroy 未执行）；`depth()==0`。
- 当前 HEAD 红（generic 消息 / 不注销）。这是 WndProc producer 的 Seh 分支 + 哨兵 handler 的协议夹具；它不执行真实 guest handler 指令，见“覆盖边界”。

### 直接执行的命令（实现后；本次不跑）

```powershell
# 从仓库根（两棵树各自的 out 独立；按当前树路径使用）
cmake --build apps/emulator-lift/out --target lift-sync-call
ctest --test-dir apps/emulator-lift/out -R '^sync-call$' --output-on-failure

# 若同时改 tests/seh_boundary.cpp
cmake --build apps/emulator-lift/out --target lift-seh-boundary
ctest --test-dir apps/emulator-lift/out -R '^(sync-call|seh-boundary)$' --output-on-failure
```

- 该 CTest 是 pure；不需要 ON AOT 生成物、游戏安装或 `links/install`。当前 dev out 为 OFF/split=8 不影响该强 seam 夹具。
- 判据：上述新用例在 HEAD（或把修复回退成“只标栈顶 / 哨兵 generic / SEH 收口就 pop”）时红；修复后绿。现有 `sync-call` 既有用例与 `seh-boundary` 既有用例不应变红。
- 不新增 mutation 条目（本仓默认不加；若父级认为要加，需按 §5.3 三问另行决定，并 `--match` 单跑）。

### 覆盖边界（必须说清）

- 直接夹具只执行 C++ 状态机 / 哨兵 shim，不执行真实 guest handler 或真实 `WndProc` 指令；因此它证明“帧/哨兵协议”而非“某个游戏路由真的发生”。
- `AotHost::pumpSyntheticEas` 的“不提前 pop / 调 note pending-resolved”接线，pure 夹具无法直接调用 `AotHost`（现有 tests 没有 AotHost 夹具）。这属于实现接线；现有 S4b 也承认该接线没有守卫（`data/requirements/01M9R2K7WSF01NZ7FY34ZSXH1B.md:57-60`）。若要守到这一层，需要一条 ON 的合成 PE / 真实 raise 路由（新生成器工作）或为 AotHost 增加最小测试入口；本单不默认扩大。**建议至少做源码复核 + 在交付里写明该覆盖缺口。**
- 真正“WndProc handler 内继续执行并正常返回”的完整路径仍无游戏路由（raise=0）；要把它变成端到端证据，需要合成回调/PE 或游戏内触发，属于 <待核>。

---

## 风险 / <待核> / 需要父级裁决的点

### 风险 / 未决事实

| 项 | 内容 | 需要的证据 / 处置 |
|---|---|---|
| **显式差异未获裁决** | 旧 resume 能继续宿主续延；本设计在 SEH 后回哨兵必停，且不执行 producer Normal 副作用。 | **父级/用户裁决**：接受该差异，还是另立 ⑤-3/延迟续延设计。本文按“不假设已裁决”写。 |
| 旧 resume 基线未夹具化 | 步骤 A.4 的“handler 返回后回 kContinuationEa 仍能 resume”只有代码推导；`tests/guest_call.cpp`、`tests/seh.cpp`、`tests/seh_boundary.cpp` 都不组合它。 | 新增旧帧+SEH+resume 基线夹具，或真实路由；在此之前不要声称“与旧 resume 完全一致”。 |
| pop 时机变更 | 本设计不在 `seh_.busy()==false` 时 pop，而保留到哨兵；若实现只改 sentinel handler 不改此点，`ContinueExecution` 后第二次 SEH 仍会丢边界。 | 实现 + 代码复核；最好有 AOT 层路由/测试入口。 |
| AotHost 接线无 pure 夹具 | `pumpSyntheticEas` 的 pending/resolved 调用与不再 pop 只有静态复核。 | 接受覆盖缺口，或增加 AOT 合成路由；交付写明。 |
| 共享哨兵归因 | 所有 sync 调用复用同一 `lift!__guest_sync_return` 哨兵；本设计靠最内层帧 + `saved_esp` 匹配，不靠哨兵值唯一。真实 handler catch 后的栈布局尚未实测。 | 用真实 handler 夹具验证入口 ESP；若发现 `ret` 路径的 ESP 不等于入口，修正 `saved_esp` 口径并补断言。 |
| 非 `kSehDispatchEa` 进入 SEH | `pumpSeh` 只在 `eip==kSehDispatchEa` 时重算边界；若某 producer 的 status 3 不经过该 eip，`seh_guest_boundary_` 可能沿用旧值。 | 检查所有 sync producer 的 Seh 出口（当前 WndProc/font 都显式写 `kSehDispatchEa`，`user32_window.cpp:199-204`、`gdi32_font.cpp:660-665`）；明确新 producer 契约。 |
| 混合旧帧 / sync 帧 | 本设计在 retain 范围内遇到非 sync 帧就响亮失败；旧 resume 帧与 sync 嵌套的真实路径未验证。 | 若未来出现，另立设计/夹具；本单不声称支持。 |
| winmm 第二上下文 | `AotWinmmRunner::pumpSeh` 仍以扫描 `kContinuationEa` 为边界，`AotWinmmRunner` 有自己的 `Seh`/`calls` 语义；今天没有 sync 调用（`docs/03-emulator/v13/cb-migration/plan.md:235-249`）。 | 保持不动；将来 winmm 迁 sync 时同步改用登记边界。 |
| FPU / ECX / Stop 差异 | 本设计不恢复 caller ECX、不碰 x87/XMM、不把 Seh 的 `call.result=0` 改成 Normal 语义；这些是已登记的 S4a/S4b/U2 差异。 | 继续按既有口径登记；⛔ 不要为求“和旧 resume 一致”顺手改 ECX/FPU 或 `GuestSyncKind`。 |
| 指纹 | 路径改动只在 status 3/retained 分支；boot-240 / SAVE10 raise=0。预期现有指纹不变。 | 实现后以 ON/split=8 跑 boot-240 + SAVE10 读数确认 `raise=0`、`sync-call-stop=0`、`stop @ 00498AE4`、arena 等既有指纹；本次未跑。 |
| 2 个 CTest 名称/锚 | 建议只扩 `sync-call`，不动 CTest 名；新用例名不与需求 `verify:` 冲突。 | 若父级要把新用例设为需求锚，需在 main 侧 `requirements --set` 补锚（dev 不改 data）。 |

### 需要父级 / 用户裁决的点（按优先级）

1. **是否接受“sync-SEH 后回哨兵不能恢复旧 resume 续延，必须命名响亮停”的显式差异**。推荐接受；若拒绝，应停止本单最小实现，另立 ⑤-3 或延迟续延设计。**不能默认用户已同意。**
2. **是否接受保留帧生命周期从“`seh_.busy()` 转 false 就 pop”改为“保留到哨兵被派发/run 停止”**。推荐接受（否则 `ContinueExecution` 后继续执行的回调会在第二次 SEH 时丢失边界；且哨兵 handler 没有可信的保留帧可判）。
3. **覆盖到什么程度**：仅 C++ 协议夹具（推荐、最小）还是必须增加 ON AOT 合成 PE / 真实路由来验证 AotHost 接线与真实 handler 执行。后者是新生成器/新 CTest 工作，超出本单最小范围。
4. **是否需要新需求锚点**：新用例是否作为 `REQ-01M9V0...` 的 `verify:` 锚，或沿用 `sync-call` 既有锚；以及差异要落在需求单/docs 的哪一行（dev 不能改 data/docs，需 main 侧收口）。

### 明确不做

- 不把 `kContinuationEa` 语义或 `resume()` 加到 sync 帧；不把 `GuestContinuation` 塞进 sync 帧来实现“半恢复”。
- 不改 `@lift_call_guest_sync` / `%GuestOut` / `GuestSyncKind` / `kTakeControlImports` / `shimShellMigrated` / root/closure。
- 不在本单增加新的 `callGuestSync` 参数或新 guest-visible API。
- 不删除 `GuestCallStack` / `pumpSeh` / `sehBoundaryOf`（需求明确要求保留）。
- 不声称修复了“真实游戏 WndProc 内 raise”路由；当前 boot/SAVE 的 raise=0，需要用合成夹具或新路由另行取证。
