// emulator-lift · S4b：`pumpSeh` 边界判据的可测实现（头注 / 合同见 `aot/seh_boundary.h`）。
//
// ★ 行为口径：把 `AotHost::pumpSeh` 原来内联的那几步**原样**搬出来 ——
//   ① `innermostBoundary(&expect)`（⛔ 不再从 esp 往上扫栈：旧帧的槽是 `kContinuationEa`，
//      同步帧的槽是桩页发号的哨兵，只有登记能让两类帧走同一条判据）；
//   ② 槽值必须 == 登记值（被改写 ⇒ `SlotMismatch`，由 `pumpSeh` 响亮停）；
//   ③ 新增的唯一一道**防御**是 `stack_top` 上界：槽必须是一整个落在栈里的 4 字节字。
//      真实路径上它恒真（登记时 `pushSyncFrame` / `start` 已要求槽在已提交栈里，且
//      `frame_esp < esp <= stack_top - 4`）⇒ 对产品行为零影响；它存在的理由是让**纯夹具**
//      能证明"越界 / 空登记**不读内存**"（`tests/seh_boundary.cpp` 用退提交页做证据）。
#include "aot/seh_boundary.h"

#include "core/guest_call.h"
#include "core/memory.h"

namespace lift {
namespace aot {

SehBoundaryKind sehBoundaryOf(const GuestMemory& mem, const GuestCallStack& calls,
                              std::uint32_t stack_top, std::uint32_t* out_boundary,
                              std::uint32_t* out_slot_value) {
    if (out_boundary != nullptr) *out_boundary = 0;
    if (out_slot_value != nullptr) *out_slot_value = 0;

    std::uint32_t expect = 0;
    const std::uint32_t boundary = calls.innermostBoundary(&expect);
    // ① 没有可用的边界槽（没有帧 / 帧的 frame_esp == 0）⇒ 找不到。⛔ 不读任何内存。
    if (boundary == 0) return SehBoundaryKind::NoBoundary;
    // ② 边界槽必须是一整个落在 [0, stack_top) 里的字。越界 ⇒ 同样找不到，⛔ 仍不读。
    //    `stack_top == 0` = 调用方没有栈上界（纯夹具的退化档）⇒ 跳过这道防御。
    if (stack_top != 0 && (boundary >= stack_top || stack_top - boundary < 4u))
        return SehBoundaryKind::NoBoundary;

    if (out_boundary != nullptr) *out_boundary = boundary;
    if (out_slot_value != nullptr) *out_slot_value = expect;
    // ③ 槽值校验：登记时槽里该有的值（旧帧 = `kContinuationEa`，同步帧 = 哨兵）被改写
    //    ⇒ 无法证明展开不跨宿主帧。⛔ 不许静默当成"找到了"。
    if (mem.rd32(boundary) != expect) return SehBoundaryKind::SlotMismatch;
    return SehBoundaryKind::Found;
}

}  // namespace aot
}  // namespace lift
