// emulator-lift · B2′/C：哪些导入允许走"全内联时钟"（**唯一一份名单**）
//
// ★ 为什么是 `runtime/` 的 `constexpr` 头，而不是 `aot/` 里的表：
//   注册期（`ShimRegistry::add()`）与运行期（`lift_shim_import`）都要读它；生成期**不读**
//   （`lift_gen` 只从 `PeImage::imports` 建 `槽 EA → 导入序号`，见 `lift_gen.cpp` 与
//   `lift_gen_emit.h` 的 `GenStructure::import_slots`）。⇒ 放 `runtime/` 让两侧都只是
//   `#include`，`shims/*.cpp` 与 `aot/*` 都不新增依赖。
//
// ★ 单一真源怎么保证：`add()` 按本函数写 `ShimDef::fast`；`bind()` 用**同一个函数**从 PE 导入名
//   重算一次并做登记期硬检查（`stdcall && argc==0 && fn!=nullptr`，违反即 `std::abort`）
//   ⇒ 漂了是**启动即红**，不会静默调错 shim。运行期只信 `ShimDef::fast`。
//
// ★ 名字归一与 `shims.cpp` 的 `normalizeModule()` **同口径**：大小写不敏感 + 去掉尾部 `.dll`
//   （PE 里写 `WINMM.dll`，host 侧登记写 `winmm`）。
#pragma once

#include <cstdint>
#include <string_view>

namespace lift {

// ★ 闭集合：本单只需要 `ClockMs`（`winmm!timeGetTime`）。其余常量留给以后（`None` 恒占 0）。
enum class FastShim : std::uint8_t {
    None = 0,
    ClockMs = 1,  // 无参 stdcall 的纯读时钟（`timeGetTime`）⇒ 直呼快路径可**完全**跳过 trampoline
};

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

// ⛔ 不要在这里按"哪些导入慢"加条目：本表的准入是"**能不能在直呼里完全执行完**"
//   （无参 stdcall + 不碰 guest 内存 + 不 take_control），不是"快不快"。
constexpr FastShim fastShimFor(std::string_view module, std::string_view name) {
    return (shim_fast_detail::iequals(shim_fast_detail::stripDll(module), "winmm") &&
            shim_fast_detail::iequals(name, "timeGetTime"))
               ? FastShim::ClockMs
               : FastShim::None;
}

}  // namespace lift
