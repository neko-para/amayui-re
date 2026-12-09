// emulator-lift · guest `std::string` 记录的写（实现；口径与 EA 锚见 `guest_string.h`）
//
// ★ 这一层**只做记录级写**：不认 global 池 / kind / id，也**不认编码**（CP932 在上层
//   `script_globals.cpp` 的 `writeGlobalString` 里做）。两条判据都来自引擎自己的 assign：
//   · 不 grow 的路径 = `0x40C2D6`（`_memcpy`）+ `0x40C2E2`（size）+ `0x40C2E9`/`0x40C2F6`（NUL）；
//   · grow 的路径 = `0x40B57F`（`alloc(cap+1)`）+ `0x40B5E2`（拷旧）+ `0x40B5F6`（delete 旧）+
//     `0x40B606`/`0x40B609`（写 cap / size）。
// ★ 与引擎路径的**显式**差异（都不影响"记录写完之后是否合法"）：
//   ① 不复制旧内容：我们写满 `[0, len)`，旧内容没有读者（引擎那份 copy 是为"源可能与旧缓冲重叠"）；
//   ② OOM 返回 `OutOfMemory`：⛔ 不抛 `bad_alloc` / ⛔ 不走 `__callnewh` / ⛔ 不设 errno；
//   ③ grow 后 `cap = len`（合法值；引擎的增长策略不复刻，后续 append 会按当前 cap 再 grow）。
#include "ui/guest_string.h"

#include <cstring>

#include "core/heap.h"
#include "core/memory.h"
#include "host/instr_hook.h"  // instrHookCancelPendingAt

namespace lift {

const char* guestStringErrorName(GuestStringError err) {
    switch (err) {
        case GuestStringError::None: return "none";
        case GuestStringError::BadRecord: return "bad_record";
        case GuestStringError::OutOfMemory: return "out_of_memory";
        case GuestStringError::TooLong: return "too_long";
    }
    return "none";
}

bool writeGuestStringRecord(GuestMemory& mem, GuestHeap& heap, std::uint32_t record_ea,
                            std::string_view bytes, GuestStringError* err) {
    auto set = [err](GuestStringError e) {
        if (err != nullptr) *err = e;
        return e == GuestStringError::None;
    };
    // 记录本体必须已提交（size / cap 都在 0x18 里）；⛔ 不按"读到 0 就当空串"猜。
    if (!mem.committed(record_ea, kGuestStringValueBytes)) return set(GuestStringError::BadRecord);
    const std::uint32_t size = mem.rd32(record_ea + kGuestStringSizeOffset);
    const std::uint32_t cap = mem.rd32(record_ea + kGuestStringCapacityOffset);
    if (size > cap || cap > kGuestStringMaxCapacity) return set(GuestStringError::BadRecord);
    std::uint32_t old_ptr = 0;
    if (cap >= kGuestStringInlineThreshold) {
        old_ptr = mem.rd32(record_ea);
        if (old_ptr == 0u) return set(GuestStringError::BadRecord);
    } else if (size > kGuestStringInlineThreshold - 1u) {
        return set(GuestStringError::BadRecord);  // 内联最多 15 字节
    }
    // ⛔ 不 clamp / 不截断：超上限的串写进去，读侧（cap > 1 MiB ⇒ BadRecord）也读不回来。
    if (bytes.size() > kGuestStringMaxCapacity) return set(GuestStringError::TooLong);
    const std::uint32_t len = static_cast<std::uint32_t>(bytes.size());

    if (len <= cap) {
        // 不缩容、不换块（`sub_40C210` 的 `capacity >= Size` 分支）。
        const std::uint32_t data = (cap >= kGuestStringInlineThreshold) ? old_ptr : record_ea;
        if (!mem.committed(data, static_cast<std::size_t>(len) + 1u)) {
            return set(GuestStringError::BadRecord);
        }
        if (len != 0u) mem.writeBytes(data, bytes.data(), len);
        const std::uint8_t nul = 0;
        mem.writeBytes(data + len, &nul, 1u);
        mem.wr32(record_ea + kGuestStringSizeOffset, len);
        // 内联模式下把 `cap` 归一到 15（ctor 的空串形态）。★ 为什么必须归一：`cap == 0`（未构造的
        // 记录）保持 0 会让下一次写入走 grow；而 grow 在 `len < 16` 时会分配一块却把 `cap` 写成
        // `< 16` ⇒ "cap<16 但 +0 是堆指针"的自相矛盾态（引擎 `sub_40B510` 的 `or 0Fh` 在真实 ctor
        // 记录上不会出现这种组合）。
        if (cap < kGuestStringInlineThreshold) {
            mem.wr32(record_ea + kGuestStringCapacityOffset, kGuestStringInlineThreshold - 1u);
        }
    } else if (len < kGuestStringInlineThreshold) {
        // 纯内联 + 不分配：`cap < len < 16`（只可能是未构造的槽；真实池元素 ctor 成 cap=15）。
        if (!mem.committed(record_ea, static_cast<std::size_t>(len) + 1u)) {
            return set(GuestStringError::BadRecord);
        }
        if (len != 0u) mem.writeBytes(record_ea, bytes.data(), len);
        const std::uint8_t nul = 0;
        mem.writeBytes(record_ea + len, &nul, 1u);
        mem.wr32(record_ea + kGuestStringSizeOffset, len);
        mem.wr32(record_ea + kGuestStringCapacityOffset, kGuestStringInlineThreshold - 1u);
    } else {
        // grow：`len > cap` 且 `len >= 16`。分配 `len + 1`（`_Myres` 不含 NUL；引擎 `0x40B57F` 同形）。
        if (old_ptr != 0u && !heap.owns(old_ptr)) return set(GuestStringError::BadRecord);
        const std::uint32_t p = heap.alloc(len + 1u);
        if (p == 0u) return set(GuestStringError::OutOfMemory);
        if (len != 0u) mem.writeBytes(p, bytes.data(), len);
        const std::uint8_t nul = 0;
        mem.writeBytes(p + len, &nul, 1u);
        if (old_ptr != 0u && !heap.free(old_ptr)) {
            heap.free(p);  // 回滚：旧块释放失败 ⇒ 新块也不留，记录保持原样
            return set(GuestStringError::BadRecord);
        }
        mem.wr32(record_ea, p);
        mem.wr32(record_ea + kGuestStringSizeOffset, len);
        mem.wr32(record_ea + kGuestStringCapacityOffset, len);
    }
    // ★ 持久写赢过 one-shot 补丁（记录头 4 字节 = 内联字符 / 堆指针，正是补丁会踩的地址）。
    instrHookCancelPendingAt(record_ea);
    // ⛔ 没有 SMC 记账可调（代码页失效记账随解释器块缓存删除，2026-12-10），字符串记录是数据。
    return set(GuestStringError::None);
}

}  // namespace lift
