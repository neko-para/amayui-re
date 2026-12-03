// guard：module 求值必须有预算（REQ-01M8S9QVBJMZKH91JCPTYWWWJN）。
// 顶层 `for(;;)` ⇒ 修复前会永远卡在装载期（interruptHandler 的三个预算都是 0）。
// ★ 循环必须在 `registerPlugin` **之前**：修复后求值被打断，永远走不到下一行，
//   于是 `plugin/module-load-budget` 能区分"超预算"与"装完了但没有注册"。
for (;;) {}
registerPlugin({ name: "module-spin", start() {} });
