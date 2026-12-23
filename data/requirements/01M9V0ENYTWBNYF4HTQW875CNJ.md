# sync 回调内 SEH / 嵌套 sync 帧保留（S4b 遗留偏差）

- id: REQ-01M9V0ENYTWBNYF4HTQW875CNJ
- type: req
- status: done
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- verify: apps/emulator-lift/tests/CMakeLists.txt#sync-call
- tags: [emulator-lift, aot, sync, seh]

## 收什么

把 S4b 同步回调的 SEH / 嵌套语义做成可验证的落点（设计 §13.3.4 的异常族 + `pumpSeh` 边界）：
旧 resume 帧的边界槽是 `kContinuationEa`；同步调用在 status 3（SEH-PENDING）返回时 C++ 宿主帧已返回，
之后 guest 回到哨兵由 `shimGuestSyncReturn` 响亮停；`retainSyncFrameForSeh` 目前只保留**栈顶**，
嵌套同步调用的外层帧不 retain。WndProc 在 SEH 处理器里继续执行并正常返回、或嵌套 sync 回调抛 SEH 的路径**没有路由验证**。

## 现状（2026-12-15 · S4b change-review 登记）

- `429cd2ca` 后 boot-240 / SAVE10 的 `raise=0`、`sync-call-stop=0`（未触发）；偏差只在
  `docs/03-emulator/v13/s4b/impl.md` 与 `change-review.md` 登记。
- `lift_abi.cpp` 的 `callGuestSync` 未改 SEH retain 语义；`guest_call.cpp` 的 `retainSyncFrameForSeh` 只 retain 栈顶。
- 设计 §13.3.4 要求：同步帧登记进 `GuestCallStack`、`pumpSeh` 判据找最内层登记边界槽；⛔ 不得删 `GuestCallStack`/`pumpSeh`。

## 判据（待设计）

- 设计 + 一个具名夹具：WndProc 内 SEH 处理并正常返回 / 嵌套 sync 回调抛 SEH ⇒ 与旧 resume 口径一致
  （或显式裁决差异），`[sync-call] ⛔` 不误报，指纹不变。
- ⛔ 不接受"记录已知偏差"替代判据；先设计再实现（可能需嵌套 retain / `shimGuestSyncReturn` 处理返回哨兵）。

## 未做

- 逐条设计（嵌套 retain / sentinel return handler / `pumpSeh` 边界）；具名夹具与路由。

## 进展（2026-12-16）

- 设计 / 设计复审 / 实现 / 变更复审已入库：`docs/03-emulator/v13/sync-seh/`（GO-with-fixes；实现提交 `62aa5dcc`）。
- **用户裁决（2026-12-16）**：SEH 仅用于退出路径；若方案 A 满足用例则接受。⇒ 接受显式差异——SEH 处理后回 sync 哨兵时命名响亮停，不恢复旧 resume 的宿主续延 / 不补执行 producer Normal 副作用；按方案 A 的“按 sync 调用深度保留整链、保留到哨兵 / run 停止、按保留帧 + 入口 ESP 分类哨兵”实现；若后续实证发现正常控制流依赖 SEH 后继续，停下重审。
- 复审 M1–M3 已落实：`aot::sehPumpStartsEpisode` / `aot::sehPumpSettlement` 纯决策接缝、HEAD 行为红（`lift-sync-call` 420 checks / 25 failures）、嵌套/第二次 episode/PostSehPending/EspMismatch/混合帧/reset/popSyncFrame 拒弹 retained 等用例。

## 实现（2026-12-16，`62aa5dcc`）

- sync 帧按 depth 保留整链（`retainSyncFramesForSeh`），保留到哨兵被派发或 run reset；`pumpSyntheticEas` 不在 `seh_.busy()` 转 false 时 pop；`shimGuestSyncReturn` 按最内层保留帧 + 哨兵槽 + 入口 ESP 分类并命名 Trap，保留帧整链注销；无保留帧仍用原 generic 文案。不改 guest ABI / roots / closure / shell 清单。
- 具名测试：`sync-call` 489 checks / 0 fail、`seh-boundary` 206 / 0；CTest `sync-call`/`seh-boundary`/`seh`/`guest-call` 4/4；变更复审 4 类变异实测红后还原。ON split=8 生成不变（1003/329）；boot-240 / SAVE10 指纹不变（`raise=0`、`sync-call=18/18/0`、`60/60/0`）。
- 残余：AotHost 两行接线点只能 code review（纯夹具覆盖决策逻辑与栈语义）；真实 SEH 路由仍 `raise=0` 未触发；入口 ESP / 共享哨兵归因 / 混合旧帧等按报告 §7 登记；若以后实证显示正常控制流依赖 SEH 后继续，停下重审。
