# AOT v13 S1 · invokeById 返回 ShimOutcome + 一个无快速路径的 stdcall 槽改真调用

- id: REQ-01M9R2K5NYTBZAGJEP1G009TA1
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 做什么

1. `ShimRegistry::invokeById` 增加旁路返回值 `ShimOutcome{kind, next}`（⛔ 不改 `ShimFn = void(*)(X86&, ShimCall&)`）；
2. 生成期加 `%ShimOut`（含 `status / next / eax / edx / esp / st0 / xmm0`）与每槽薄壳
   `@shim_<ctx>_<slot>`；
3. **只迁一个槽**：无快速路径、无回调、无浮点、无写 guest 内存的 stdcall 槽
   （候选 `GetCurrentThreadId`；若它在 boot-240 里调用次数为 0 就换下一个，⛔ 不许选 `timeGetTime`）。

## 判据

- **新路径真的被走到**：薄壳计数器 `≥1`（否则"绿"是空的——壳没跑也绿，这是复审点名的坑）；
- `esp` 逐调用断言：`= before + 4 + stdcall_bytes`（`timeGetTime` 类为 +4、`GetSystemTime` 类为 +8 的量级口径）；
- 26 根指纹 + OFF 12/12；
- `%ShimOut` 的 sret 开销量一次（`__text` 增量；墙钟只作归因，⛔ 不当判据）。
