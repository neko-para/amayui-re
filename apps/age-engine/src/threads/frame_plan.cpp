#include "threads/frame_plan.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace age::engine::threads {

namespace {

constexpr std::uint32_t kSupportedAlign = 16;
constexpr std::int64_t kI32Min = std::numeric_limits<std::int32_t>::min();
constexpr std::int64_t kI32Max = std::numeric_limits<std::int32_t>::max();
constexpr std::int64_t kU32Max = std::numeric_limits<std::uint32_t>::max();

bool is_power_of_two(std::uint32_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

bool fail(FramePlanErrorKind kind, guest_ea site_ea, FrameOffset ebp_disp,
          FramePlanError* error) {
    if (error != nullptr) {
        error->kind = kind;
        error->site_ea = site_ea;
        error->ebp_disp = ebp_disp;
    }
    return false;
}

std::int64_t slot_end(const FrameSlot& slot) {
    return static_cast<std::int64_t>(slot.ebp_disp) +
           static_cast<std::int64_t>(slot.size_bytes);
}

bool slot_contains(const FrameSlot& slot, std::int64_t disp) {
    return disp >= static_cast<std::int64_t>(slot.ebp_disp) &&
           disp < slot_end(slot);
}

// The envelope [begin, end) is covered by the union of the sorted,
// non-overlapping materialized slots. Adjacent slots count as covered.
bool envelope_covered(std::int64_t begin, std::int64_t end,
                      const std::vector<FrameSlot>& slots) {
    std::int64_t cursor = begin;
    for (const FrameSlot& slot : slots) {
        const std::int64_t slot_begin = static_cast<std::int64_t>(slot.ebp_disp);
        const std::int64_t slot_end_value = slot_end(slot);
        if (slot_end_value <= cursor) {
            continue;
        }
        if (slot_begin > cursor) {
            return false;  // a gap before this slot
        }
        cursor = slot_end_value;
        if (cursor >= end) {
            return true;
        }
    }
    return cursor >= end;
}

bool slot_order_less(const FrameSlot& a, const FrameSlot& b) {
    if (a.ebp_disp != b.ebp_disp) {
        return a.ebp_disp < b.ebp_disp;
    }
    if (a.size_bytes != b.size_bytes) {
        return a.size_bytes < b.size_bytes;
    }
    if (a.kind != b.kind) {
        return static_cast<unsigned>(a.kind) < static_cast<unsigned>(b.kind);
    }
    return static_cast<unsigned>(a.purpose) <
           static_cast<unsigned>(b.purpose);
}

}  // namespace

bool build_fixed_frame_plan(const FramePlanInputs& inputs, FramePlan* out,
                            FramePlanError* error) {
    if (out == nullptr) {
        return fail(FramePlanErrorKind::InvalidIdentity, 0, 0, error);
    }
    if (inputs.function_ea == 0) {
        return fail(FramePlanErrorKind::InvalidIdentity, 0, 0, error);
    }
    if (inputs.stack_mode != FrameStackMode::FixedEbpHostStackInArena) {
        return fail(FramePlanErrorKind::UnsupportedStackMode, 0, 0, error);
    }
    // Power of two required; this slice supports up to 16, so values below 16
    // are raised to the fixed 16 and larger values fail closed.
    if (!is_power_of_two(inputs.required_align) ||
        inputs.required_align > kSupportedAlign) {
        return fail(FramePlanErrorKind::InvalidAlignment, 0, 0, error);
    }

    // Fail closed on dynamic stack forms before looking at accesses.
    if (inputs.has_dynamic_alloca || inputs.has_fuzzy_sp) {
        return fail(FramePlanErrorKind::UnsupportedDynamicStack, 0, 0, error);
    }
    for (const FrameAccessFact& access : inputs.accesses) {
        if (access.kind == FrameAccessKind::EspRelative) {
            return fail(FramePlanErrorKind::EspRelativeAccessUnsupported,
                        access.site_ea, access.low_disp, error);
        }
    }

    // Initial extent: [-declared_stack_bytes, 0). The declared amount must be
    // representable as an i32 low endpoint.
    if (static_cast<std::int64_t>(inputs.declared_stack_bytes) > -kI32Min) {
        return fail(FramePlanErrorKind::InvalidDeclaredStack, 0, 0, error);
    }
    const std::int64_t align = kSupportedAlign;
    std::int64_t lo =
        -static_cast<std::int64_t>(inputs.declared_stack_bytes);
    std::int64_t hi = 0;

    // Captured ESP values per capture slot low_disp (same slot must agree).
    struct CaptureValue {
        FrameOffset slot_disp = 0;
        FrameOffset value_disp = 0;
    };
    std::vector<CaptureValue> capture_values;

    for (const FrameAccessFact& access : inputs.accesses) {
        if (access.span_bytes == 0) {
            return fail(FramePlanErrorKind::InvalidAccess, access.site_ea,
                        access.low_disp, error);
        }
        const std::int64_t end =
            static_cast<std::int64_t>(access.low_disp) +
            static_cast<std::int64_t>(access.span_bytes);
        if (end > kI32Max) {
            return fail(FramePlanErrorKind::Overflow, access.site_ea,
                        access.low_disp, error);
        }
        if (access.kind == FrameAccessKind::EspCapture) {
            if (!access.esp_value_known) {
                return fail(FramePlanErrorKind::EspValueUnknown,
                            access.site_ea, access.low_disp, error);
            }
            for (const CaptureValue& captured : capture_values) {
                if (captured.slot_disp == access.low_disp &&
                    captured.value_disp != access.esp_value_disp) {
                    return fail(FramePlanErrorKind::InvalidAccess,
                                access.site_ea, access.low_disp, error);
                }
            }
            capture_values.push_back(
                {access.low_disp, access.esp_value_disp});
        }
        lo = std::min(lo, static_cast<std::int64_t>(access.low_disp));
        hi = std::max(hi, end);
    }

    std::vector<FrameSlot> slots;
    slots.reserve(inputs.materialize.size());
    for (const FrameMaterializeRequest& request : inputs.materialize) {
        if (request.size_bytes == 0) {
            return fail(FramePlanErrorKind::InvalidAccess, 0,
                        request.ebp_disp, error);
        }
        const std::int64_t end =
            static_cast<std::int64_t>(request.ebp_disp) +
            static_cast<std::int64_t>(request.size_bytes);
        if (end > kI32Max) {
            return fail(FramePlanErrorKind::Overflow, 0, request.ebp_disp,
                        error);
        }
        lo = std::min(lo, static_cast<std::int64_t>(request.ebp_disp));
        hi = std::max(hi, end);

        FrameSlot slot;
        slot.ebp_disp = request.ebp_disp;
        slot.size_bytes = request.size_bytes;
        slot.kind = request.kind;
        slot.purpose = request.purpose;
        slots.push_back(slot);
    }

    // Deterministic order, exact-duplicate dedupe, then overlap rejection.
    std::sort(slots.begin(), slots.end(), slot_order_less);
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
    for (std::size_t i = 1; i < slots.size(); ++i) {
        if (static_cast<std::int64_t>(slots[i].ebp_disp) <
            slot_end(slots[i - 1])) {
            return fail(FramePlanErrorKind::SlotOverlap, 0, slots[i].ebp_disp,
                        error);
        }
    }

    // Align the final extent outward: floor(lo), ceil(hi).
    const auto floor_align = [align](std::int64_t value) {
        std::int64_t remainder = value % align;
        if (remainder < 0) {
            remainder += align;
        }
        return value - remainder;
    };
    const auto ceil_align = [align](std::int64_t value) {
        std::int64_t remainder = value % align;
        if (remainder > 0) {
            remainder = align - remainder;
        }
        return value + remainder;
    };
    lo = floor_align(lo);
    hi = ceil_align(hi);
    if (lo < kI32Min || lo > kI32Max || hi < kI32Min || hi > kI32Max) {
        return fail(FramePlanErrorKind::Overflow, 0, 0, error);
    }
    if (lo > 0 || hi < 0) {
        // Cannot happen (declared_stack_bytes >= 0 and the extent only
        // expands), but keep the invariant explicit.
        return fail(FramePlanErrorKind::EmptyExtent, 0, 0, error);
    }
    if (lo == hi) {
        return fail(FramePlanErrorKind::EmptyExtent, 0, 0, error);
    }
    const std::int64_t handle_offset = -lo;
    const std::int64_t host_frame_bytes = hi - lo;
    if (handle_offset < 0 || handle_offset > kI32Max ||
        host_frame_bytes > kU32Max) {
        return fail(FramePlanErrorKind::Overflow, 0, 0, error);
    }

    // Coverage checks against the final (aligned) extent.
    for (const FrameAccessFact& access : inputs.accesses) {
        const std::int64_t end =
            static_cast<std::int64_t>(access.low_disp) +
            static_cast<std::int64_t>(access.span_bytes);
        if (access.kind == FrameAccessKind::AddressFormed) {
            bool found = false;
            for (const FrameSlot& slot : slots) {
                if (slot_contains(slot, access.low_disp)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail(FramePlanErrorKind::AddressNotMaterialized,
                            access.site_ea, access.low_disp, error);
            }
        } else if (access.kind == FrameAccessKind::EspCapture) {
            bool found = false;
            for (const FrameSlot& slot : slots) {
                if (slot.purpose == FrameSlotPurpose::EspCapture &&
                    slot_contains(slot, access.low_disp)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail(FramePlanErrorKind::AddressNotMaterialized,
                            access.site_ea, access.low_disp, error);
            }
            const std::int64_t value =
                static_cast<std::int64_t>(access.esp_value_disp);
            if (value < lo || value >= hi) {
                return fail(FramePlanErrorKind::EspValueOutsideExtent,
                            access.site_ea, access.low_disp, error);
            }
        }
        if (access.span_is_envelope) {
            if (!envelope_covered(static_cast<std::int64_t>(access.low_disp),
                                  end, slots)) {
                return fail(FramePlanErrorKind::EnvelopeNotMaterialized,
                            access.site_ea, access.low_disp, error);
            }
        }
    }

    // Build the result locally so failure can never observe a partial plan.
    FramePlan plan;
    plan.function_ea = inputs.function_ea;
    plan.stack_mode = inputs.stack_mode;
    plan.extent.lo = static_cast<FrameOffset>(lo);
    plan.extent.hi = static_cast<FrameOffset>(hi);
    plan.align = kSupportedAlign;
    plan.handle_offset = static_cast<FrameOffset>(handle_offset);
    plan.host_frame_bytes = static_cast<u32>(host_frame_bytes);
    plan.materialized = std::move(slots);

    *out = std::move(plan);
    if (error != nullptr) {
        *error = FramePlanError{};
    }
    return true;
}

}  // namespace age::engine::threads
