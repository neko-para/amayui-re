// emulator-lift · AOT v13 / S4b：`pumpSeh` 的"展开不许跨宿主 guest 回调帧"判据（**可测的自由函数**）
//
// ★ 为什么单独提出来（S4b ①②）：判据本体原来内联在 `AotHost::pumpSeh` 里，而**没有任何游戏路由
//   能执行到它**（只有 `GuestCallStack` 里有帧时 raise 才走；本镜像唯一真 raise 的 `quit-at-title`
//   在主循环里抛，那时没有帧 —— 取证见 `.tmp/radical-aot/p35/seh-route.md`）。要给它一条会红的守卫，
//   只能把"求最内层边界槽 + 校验槽值"提成不依赖 `AotHost` / 生成物的纯函数，由 CTest `seh-boundary`
//   直驱（`tests/seh_boundary.cpp`）。
// ★ 三态合同（**行为逐字不变**；`pumpSeh` 只做"三态 ⇒ 两条响亮停"的映射）：
//   · `Found`        = 最内层登记帧给出边界槽，且槽里的值 == 登记时应有的值；
//   · `NoBoundary`   = 拿不到可用的边界槽：没有帧 / 帧的 `frame_esp == 0` / 槽不是栈里的一整个字；
//   · `SlotMismatch` = 拿到槽，但槽里的值被改写（≠ 登记值）。
//   ⇒ `pumpSeh` 把 `SlotMismatch` 与（**有帧时**的）`NoBoundary` 映射成两条 `UnhandledException`
//     响亮停；只有 `Found` 才写 `seh_guest_boundary_`。⛔ 两个 detail 文案与成功赋值都仍在
//     `pumpSeh` 里，逐字未动；**没有帧**（`calls.active() == false`）仍是"不在回调里"的正常态，
//     ⛔ 不在这里被当成错误（Quit 路由正是无帧 raise）。
// ★ `stack_top` = 主 guest 栈顶（**排他**上界）：边界槽必须是一整个 4 字节字落在栈内
//   （`boundary < stack_top && stack_top - boundary >= 4`）。越界 ⇒ `NoBoundary`，且**先判越界、
//   后读内存** ⇒ 空登记 / 越界登记都**不会**发生越界读。`stack_top == 0` = 调用方没有栈上界
//   （纯夹具的退化档）⇒ 只保留 `boundary == 0` 的判定，仍不读 0 地址。
#pragma once

#include <cstdint>

namespace lift {

class GuestCallStack;
class GuestMemory;

namespace aot {

// `pumpSeh` 边界判据的三态（见上面头注；⛔ 顺序不是"严重程度"，只是枚举）。
enum class SehBoundaryKind : std::uint8_t {
    Found = 0,       // 找到且槽值校验通过（*out_boundary = 槽 EA）
    NoBoundary = 1,  // 找不到可用的边界槽（*out_boundary = 0；⛔ 没有读内存）
    SlotMismatch = 2 // 槽被改写（*out_boundary = 槽 EA；*out_slot_value = 登记值）
};

// 求最内层已登记帧的边界槽，并校验槽里的值 == 登记值。
// `out_boundary` / `out_slot_value` 可为 nullptr；两者在 `NoBoundary` 时都被写成 0
// （槽 EA 不可用 ⇒ 两个输出都**没有意义**，⛔ 不要拿它打印）。
// ★ 只在 `calls` 有帧时才有意义；没有帧 ⇒ `NoBoundary` + 两个输出 0（正常态，见头注）。
SehBoundaryKind sehBoundaryOf(const GuestMemory& mem, const GuestCallStack& calls,
                              std::uint32_t stack_top, std::uint32_t* out_boundary,
                              std::uint32_t* out_slot_value = nullptr);

}  // namespace aot
}  // namespace lift
