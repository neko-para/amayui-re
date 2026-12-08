# AOT · gprSiteOf 把非 rep 的 movs/stos/scas/cmps 标成 invalidate（emitter 非 rep 路径并不 flush）⇒ 过度保守

- id: REQ-01M8SBEWXECJHP43G0CF32MZ4S
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, aot, codegen]

## 一句话

`gprSiteOf` 把**非 rep** 的 `movs`/`stos`/`scas`/`cmps` 也标成 `invalidate`（寄存器作废），但 emitter 的**非 rep 单元素路径并不 flush / invalidate**
⇒ 对 `avail`/`esc` 是**过度保守**（安全，只会少拿收益）。这是 region B 影子档报告 §7.4 记下的剩余保守面之一。

## 依据（2026-12-02）

- 报告：`.tmp/reveq/REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X/phase0-report.md` §7.4（"过度保守（安全，只会少收益）；不在本次必修行内，未改"）。
- 同节的另外两条**不**在本单：`esc` 的"第一个观察点"与 `invalidateRegs` 合并点 kill 都是**故意**的保守（复审要求），⛔ 不要动。
- 与 `REQ-01M8SA66SSZ2CJN5Y695D89ZCE`（def 加严）不同：那条改 `def`，这条改**边界/作废**的判定。

## 要回答的（未做）

1. 非 rep 的单元素串操作在 emitter 里到底做了什么（读 `emitString` 的非 rep 分支）——有没有任何 `%st` 的读写？
2. 若确实不 flush / 不 invalidate，把 `gprSiteOf` 的对应分类改成"普通指令"能多删多少 store（用影子档量）。
3. 收益量级：若 < 500 条，登记为"不做"（⛔ 不为 0.3% 冒一次静默错的风险）。

## 未做

- 不改 `gprSiteOf` 的现分类；不重跑发射。
