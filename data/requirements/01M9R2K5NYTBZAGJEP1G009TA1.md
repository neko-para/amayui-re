# AOT v13 S1 · invokeById 返回 ShimOutcome + 一个无快速路径的 stdcall 槽改真调用

- id: REQ-01M9R2K5NYTBZAGJEP1G009TA1
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: S1 的能力已在默认构建里生效（不是靠开关）：kernel32!CreateFileA 的 2 个 call [IAT 槽] 站点走 §13.3.2 的真调用形状（%ShimOut 薄壳）。证据：26 根 exit 0 / stopped @ 00498AE4 / frames 240 / arena 108595152/108595152/21，shim-shell=354；对抗实验：迁移清单置 false ⇒ shim-shell=0 且 shim-post 223→577（证明 354 次真的从旧路径搬过来了）、esp 断言改错 ⇒ esp-bad=354（证明断言在跑）、把先副作用后分类的顺序反向 ⇒ 指纹变 7FFE16AC；OFF 默认档 out/aot 对 p2a/offgen2 12/12 SHA-256；具名用例 4/4。无常驻守卫（ON 构建的 26 根不在默认门禁）⇒ 以本记录 + 提交 81f1a01d 作收口凭据。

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
