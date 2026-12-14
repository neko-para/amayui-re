# sync 回调内 SEH / 嵌套 sync 帧保留（S4b 遗留偏差）

- id: REQ-01M9V0ENYTWBNYF4HTQW875CNJ
- type: req
- status: open
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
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
