// emulator-lift · `amayui-runtime` 的 anchor TU（只有注释，没有语义）
//
// ★ 为什么存在：`amayui-runtime` 是**产品聚合**（只 `target_link_libraries` 消费 aot / ui / plugin /
//   下层），本身没有源码；CMake 不允许"无源 STATIC"⇒ 这里放一个空的编译单元。
//   ⛔ 不要往这里加实现：任何真实代码都属于某一层（架构 §2），聚合层只做组装。
namespace lift {
namespace runtime_anchor {
// 一个内部链接常量：保证 TU 非空、不导出任何符号、不参与任何判定。
constexpr int kAnchor = 0;
}  // namespace runtime_anchor
}  // namespace lift
