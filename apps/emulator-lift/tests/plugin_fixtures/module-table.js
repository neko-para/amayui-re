// guard：module 求值的预算**不能太紧**（REQ-01M8S9QVBJMZKH91JCPTYWWWJN）。
// 顶层 legitimately 要建表：纯 JS 循环建 ~20 万个元素的数组表（约几百万条字节码）——
// 远高于回调档（100k ≈ 2 ms），但远低于 module 档（100M）。把预算误设成回调档时
// `plugin/module-load-big-table` 会装不上 ⇒ 红。
// ★ 只存数字（不建对象）：QJS 的内存上限是 `kMemoryLimitBytes` = 16 MiB，
//   20 万个对象会在**预算之前**先撞内存上限（那是另一条失败面，不是本守卫要判的）。
const table = new Array(200000);
for (let i = 0; i < table.length; ++i) {
    table[i] = i * 7 + 1;
}
if (table.length !== 200000 || table[199999] !== 199999 * 7 + 1) {
    throw new Error("module-table: 建表结果不对");
}

registerPlugin({ name: "module-table", start() {} });
