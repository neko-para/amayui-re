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

// =====================================================================================
// ★ sync-SEH（REQ-01M9V0ENYTWBNYF4HTQW875CNJ）/ M1：`AotHost::pumpSyntheticEas` 的
//   "episode pending/resolved 与**不在 SEH 收口时 pop**"决策（**可测纯函数**；⛔ 不依赖 AotHost）。
//
// ★ 为什么单独提出来：`pumpSyntheticEas` 的旧代码在 `seh_.busy()` 转 false 时 pop 保留帧；
//   而 `Seh::busy()==false` 只表示状态机层收口（`ContinueExecution` 后 guest 回调可能继续执行 /
//   再抛第二次 SEH）⇒ 保留帧必须活到哨兵被派发或 run reset。这段决策以前**只**存在于 AotHost
//   里，任何 pure 夹具都看不到（复审 M1）。这里把它变成两个可直驱的纯函数；AotHost 只做
//   "按返回的布尔值调 `GuestCallStack` 的 note*/不 pop"。
//   ⚠ 诚实边界：**调用点本身**（AotHost 里那两行接线）仍只有 code review 覆盖 —— 纯夹具证明
//     的是"决策逻辑会红"，不是"调用点不会被删"。
// =====================================================================================

// 进入 `pumpSyntheticEas` 的 `seh_.busy()` 分支时：是否要把保留链标记为 "episode 在飞"。
// `busy_before` = `seh_.busy()`（进入分支时）。true ⇒ 调用 `calls.noteSyncSehPending()`。
// （没有保留链时 note* 是 no-op；这里不读 GuestCallStack，保持纯。）
bool sehPumpStartsEpisode(bool busy_before);

// `pumpSeh` 返回后的处置：
//   `pump_handled` = `pumpSeh` 返回 `Pump::Handled`；`busy_after` = `seh_.busy()`；
//   `stopped` = `pumpSeh` 返回 `Pump::Stop`（运行结束）。
//   · mark_resolved 只在 `pump_handled && !busy_after && !stopped` 时为 true ⇒ 调
//     `calls.noteSyncSehResolved()`。Stop / 仍在 busy / NotHandled ⇒ false（保持 pending）。
//   · **pop_retained 恒为 false**：⛔ 不在 SEH 收口时注销保留链；生命周期只到哨兵被派发
//     （`shimGuestSyncReturn`）或 run reset。若有人把这里改回旧行为（busy 转 false 就 pop），
//     直接驱动本函数的守卫会红。
struct SehPumpSettlement {
    bool mark_resolved = false;
    bool pop_retained = false;
};
SehPumpSettlement sehPumpSettlement(bool pump_handled, bool busy_after, bool stopped);

}  // namespace aot
}  // namespace lift
