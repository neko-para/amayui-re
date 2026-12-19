#include "threads/stack_desc.h"

#include <limits>

namespace age::engine::threads {

bool makeStackDesc(const mem::StackRegion& region, StackDesc* out) noexcept {
    if (out == nullptr) return false;
    if (region.base == 0 || region.guard_base != region.base) return false;
    if (region.guard_bytes == 0 || region.usable_bytes == 0) return false;
    if (region.guard_bytes > std::numeric_limits<std::uint32_t>::max() ||
        region.usable_bytes > std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    if (region.usable_low <= region.base ||
        region.top <= region.usable_low) {
        return false;
    }
    const std::uint64_t usable_low =
        static_cast<std::uint64_t>(region.base) + region.guard_bytes;
    const std::uint64_t top = usable_low + region.usable_bytes;
    if (usable_low != region.usable_low || top != region.top) return false;
    if ((region.top % 16u) != 0) return false;
    if (region.host_base == 0 || region.host_top <= region.host_base) {
        return false;
    }
    if (region.host_top - region.host_base !=
        region.guard_bytes + region.usable_bytes) {
        return false;
    }

    StackDesc desc;
    desc.region_low = region.base;
    desc.guard_bytes = static_cast<std::uint32_t>(region.guard_bytes);
    desc.usable_low = region.usable_low;  // not region.base
    desc.top = region.top;
    desc.usable_bytes = static_cast<std::uint32_t>(region.usable_bytes);
    desc.guarantee_bytes = 0;
    desc.host_base = region.host_base;
    desc.host_top = region.host_top;
    desc.region_kind = mem::RegionKind::Stack;
    desc.owner = nullptr;
    *out = desc;
    return true;
}

bool isValidStackDesc(const StackDesc& stack) noexcept {
    if (stack.region_kind != mem::RegionKind::Stack) return false;
    if (stack.region_low == 0 || stack.guard_bytes == 0 ||
        stack.usable_bytes == 0) {
        return false;
    }
    const std::uint64_t region_low = stack.region_low;
    const std::uint64_t guard_bytes = stack.guard_bytes;
    const std::uint64_t usable_bytes = stack.usable_bytes;
    if (static_cast<std::uint64_t>(stack.usable_low) !=
        region_low + guard_bytes) {
        return false;
    }
    if (static_cast<std::uint64_t>(stack.top) !=
        static_cast<std::uint64_t>(stack.usable_low) + usable_bytes) {
        return false;
    }
    if (stack.host_base == 0 || stack.host_top <= stack.host_base) return false;
    if (stack.host_top - stack.host_base != guard_bytes + usable_bytes) {
        return false;
    }
    if ((stack.top & 15u) != 0) return false;
    if ((stack.host_top & 15u) != 0) return false;
    return true;
}

GuestTebStackFields makeGuestTebStackFields(const StackDesc& desc) noexcept {
    GuestTebStackFields fields;
    fields.stack_base = desc.top;
    fields.stack_limit = desc.usable_low;
    return fields;
}

}  // namespace age::engine::threads
