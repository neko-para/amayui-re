// emulator-lift · B2′/C：哪些导入允许走"全内联时钟"（**唯一一份名单**）
//
// ★ 为什么是 `runtime/` 的 `constexpr` 头，而不是 `aot/` 里的表：
//   注册期（`ShimRegistry::add()`）与运行期（`aot/shim_clock_fast.h` 的 direct 判据 /
//   `aot/shim_peek_fast.h`）都要读它；生成期（`lift-gen`）只读它做**名字 → `ClockMs`** 的
//   判定（direct-clock 的站点子集，⛔ 不做注册 / 不做执行）；`槽 EA → 导入序号` 仍只从
//   `PeImage::imports` 建 ⇒ 放 `runtime/` 让两侧都只是 `#include`。
//
// ★ 单一真源怎么保证：`add()` 按本函数写 `ShimDef::fast`；`bind()` 用**同一个函数**从 PE 导入名
//   重算一次并做登记期检查（stdcall && `argc == fastShimArity(want)` && `fn != nullptr`，不成立 ⇒
//   **降级成 `None` + warn**，⛔ 不 abort —— 复审 S2-1：`fn == nullptr` 必须仍走"stub ⇒ trap"的原路）。
//   运行期只信 `ShimDef::fast`。
//
// ★ 名字归一与 `shims.cpp` 的 `normalizeModule()` **同口径**：大小写不敏感 + 去掉尾部 `.dll`
//   （PE 里写 `WINMM.dll`，host 侧登记写 `winmm`）。
#pragma once

#include <cstdint>
#include <string_view>

// ★ `LIFT_SHIM_IMPORT`（B2′/A 导入直呼的运行期闸门，编译期开关）：直接编 .cpp 时缺省 **ON**
//   （与产品档一致）；CMake 显式传 ON/OFF 优先（目录级 `add_compile_definitions`）。
//   OFF ⇒ `lift_abi.cpp` 的 `importGate` 整段编译期当 miss（返回槽值 / `regv`），不再读任何运行期 bool。
//   ⛔ 与 `lift-gen --no-shim-import`（**生成期**参数，决定发不发 `@lift_shim_import`）不同层。
#ifndef LIFT_SHIM_IMPORT
#  define LIFT_SHIM_IMPORT 1
#endif

namespace lift {

inline constexpr bool kShimImport = (LIFT_SHIM_IMPORT != 0);

// ★ 闭集合：`ClockMs`（`winmm!timeGetTime`）+ `PeekDirect`（`user32!PeekMessageA`，M4/2026-11-30）。
//   其余常量留给以后（`None` 恒占 0）。
enum class FastShim : std::uint8_t {
    None = 0,
    ClockMs = 1,     // 无参 stdcall 的纯读时钟（`timeGetTime`）⇒ 执行叶子自己算完
    PeekDirect = 2,  // 5 参 stdcall（`PeekMessageA`）⇒ **直呼真 shim 体**（不是"空队列早退"）
};

// ★ 每个 fast 分类要求的**参数个数**（`bind()` 的登记期检查用；`fastShimFor()` 只做名字 → 分类）。
//   `None` ⇒ -1（没有 fast 前提）。⛔ 不要在两处各写一份 argc（那会让"名单"漂移）。
constexpr int fastShimArity(FastShim f) {
    switch (f) {
        case FastShim::None: return -1;
        case FastShim::ClockMs: return 0;
        case FastShim::PeekDirect: return 5;
    }
    return -1;
}

namespace shim_fast_detail {

constexpr char lowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

constexpr bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lowerAscii(a[i]) != lowerAscii(b[i])) return false;
    }
    return true;
}

// 去掉尾部 `.dll`（大小写不敏感；`size() > 4` 与 `normalizeModule` 逐字同口径）。
constexpr std::string_view stripDll(std::string_view m) {
    if (m.size() > 4 && iequals(m.substr(m.size() - 4), ".dll")) m.remove_suffix(4);
    return m;
}

}  // namespace shim_fast_detail

// ⛔ 不要在这里按"哪些导入慢"加条目：准入是"**能不能在宿主里把这次 shim 的可见效果做对**"，
//   不是"快不快"。两种准入形状不同：
//     · `ClockMs`：纯读时钟 ⇒ `shim_clock_fast.h` 的叶子**自己算完**（不建 `ShimCall`）；
//     · `PeekDirect`：消息队列语义只有一份实现 ⇒ `shim_peek_fast.h` 的叶子**直呼同一个 shim 体**
//       （`fn != nullptr` 是硬前提），⛔ 不许在这里再写一套"空队列"判据。
constexpr FastShim fastShimFor(std::string_view module, std::string_view name) {
    if (shim_fast_detail::iequals(shim_fast_detail::stripDll(module), "winmm") &&
        shim_fast_detail::iequals(name, "timeGetTime"))
        return FastShim::ClockMs;
    if (shim_fast_detail::iequals(shim_fast_detail::stripDll(module), "user32") &&
        shim_fast_detail::iequals(name, "PeekMessageA"))
        return FastShim::PeekDirect;
    return FastShim::None;
}

}  // namespace lift
