#include "dataflow/unified_domain.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace age::engine::dataflow::unified {

// ---------------------------------------------------------------------------
// Overflow-safe arithmetic helpers.
// ---------------------------------------------------------------------------

std::uint64_t emod(std::int64_t x, std::uint64_t s) noexcept {
    if (s == 0) return 0;
    if (x >= 0) {
        return static_cast<std::uint64_t>(x) % s;
    }
    const std::uint64_t mag = static_cast<std::uint64_t>(-(x + 1)) + 1u;
    const std::uint64_t r = mag % s;
    return (r == 0) ? 0u : (s - r);
}

std::uint64_t abs_diff_i64(std::int64_t a, std::int64_t b) noexcept {
    if (a >= b) {
        return static_cast<std::uint64_t>(a) - static_cast<std::uint64_t>(b);
    }
    return static_cast<std::uint64_t>(b) - static_cast<std::uint64_t>(a);
}

std::int64_t add_i64_wrap(std::int64_t a, std::int64_t b) noexcept {
    return static_cast<std::int64_t>(
        static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b));
}

std::uint64_t gcd_u64(std::uint64_t a, std::uint64_t b) noexcept {
    while (b != 0) {
        const std::uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

namespace {

std::uint64_t abs_diff_u64(std::uint64_t a, std::uint64_t b) noexcept {
    return (a >= b) ? (a - b) : (b - a);
}

std::uint64_t emod_add_u64(std::uint64_t r1, std::uint64_t r2,
                           std::uint64_t s) noexcept {
    if (s == 0) return 0;
    return ((r1 % s) + (r2 % s)) % s;
}

std::uint64_t emod_add_u64_i64(std::uint64_t r, std::int64_t c,
                               std::uint64_t s) noexcept {
    if (s == 0) return 0;
    return ((r % s) + emod(c, s)) % s;
}

bool ranges_congruence_overlap(std::int64_t c1, std::uint64_t s1, bool bounded1,
                               std::int64_t max1, std::int64_t c2,
                               std::uint64_t s2, bool bounded2,
                               std::int64_t max2) noexcept {
    // Disjoint interval check.
    if (bounded1 && c2 > max1) return false;
    if (bounded2 && c1 > max2) return false;

    const std::uint64_t g = gcd_u64(s1, s2);
    const std::uint64_t diff = abs_diff_i64(c1, c2);
    if ((diff % g) != 0) return false;

    // When both are unbounded above, matching congruence always intersects.
    if (!bounded1 && !bounded2) return true;

    // Exact bounded intersection check (small loop cap for huge strides).
    if (bounded1 && bounded2) {
        const std::int64_t lo = std::max(c1, c2);
        const std::int64_t hi = std::min(max1, max2);
        if (lo > hi) return false;
        const std::uint64_t count1 =
            (s1 > 0) ? (abs_diff_i64(max1, c1) / s1 + 1u) : 1u;
        const std::uint64_t count2 =
            (s2 > 0) ? (abs_diff_i64(max2, c2) / s2 + 1u) : 1u;
        // Iterate along the sparser progression if cheap.
        if (std::min(count1, count2) <= 256u) {
            const bool iter1 = (count1 <= count2);
            const std::int64_t start = iter1 ? c1 : c2;
            const std::uint64_t step = iter1 ? s1 : s2;
            const std::int64_t end = iter1 ? max1 : max2;
            const std::int64_t other_c = iter1 ? c2 : c1;
            const std::uint64_t other_s = iter1 ? s2 : s1;
            const std::int64_t other_max = iter1 ? max2 : max1;

            std::int64_t cur = start;
            if (cur < lo) {
                const std::uint64_t delta = abs_diff_i64(lo, cur);
                const std::uint64_t k = (delta + step - 1u) / step;
                if (k > abs_diff_i64(end, cur) / step) return false;
                cur = add_i64_wrap(cur, static_cast<std::int64_t>(k * step));
            }
            for (;;) {
                if (cur > hi) break;
                if (cur >= other_c && cur <= other_max &&
                    (abs_diff_i64(cur, other_c) % other_s) == 0) {
                    return true;
                }
                if (abs_diff_i64(hi, cur) < step) break;
                cur = add_i64_wrap(cur, static_cast<std::int64_t>(step));
            }
            return false;
        }
    }

    // Sound conservative fallback for huge bounded intervals.
    return true;
}

std::string format_hex_u32(u32 v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", v);
    return buf;
}

std::string format_signed_hex(std::int64_t v) {
    char buf[32];
    if (v >= 0) {
        std::snprintf(buf, sizeof(buf), "0x%llX",
                      static_cast<unsigned long long>(v));
    } else {
        const std::uint64_t mag = static_cast<std::uint64_t>(-(v + 1)) + 1u;
        std::snprintf(buf, sizeof(buf), "-0x%llX",
                      static_cast<unsigned long long>(mag));
    }
    return buf;
}

}  // namespace

// ---------------------------------------------------------------------------
// OffsetExpr
// ---------------------------------------------------------------------------

OffsetExpr join_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept {
    if (a.kind == OffsetKind::BottomOffset) return b;
    if (b.kind == OffsetKind::BottomOffset) return a;
    if (a.kind == OffsetKind::Any || b.kind == OffsetKind::Any) {
        return OffsetExpr::make_any();
    }
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Const) {
        if (a.c == b.c) return a;
        const std::uint64_t diff = abs_diff_i64(a.c, b.c);
        if (diff <= 1) return OffsetExpr::make_any();
        OffsetExpr out;
        out.kind = OffsetKind::Congruent;
        out.s = diff;
        out.rem = emod(a.c, diff);
        return out;
    }
    if (a.kind == OffsetKind::Congruent && b.kind == OffsetKind::Const) {
        const std::uint64_t diff = abs_diff_u64(emod(b.c, a.s), a.rem);
        const std::uint64_t s_new = gcd_u64(a.s, diff);
        if (s_new <= 1) return OffsetExpr::make_any();
        OffsetExpr out;
        out.kind = OffsetKind::Congruent;
        out.s = s_new;
        out.rem = a.rem % s_new;
        return out;
    }
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Congruent) {
        return join_offset(b, a);
    }
    // Both Congruent.
    const std::uint64_t g = gcd_u64(a.s, b.s);
    const std::uint64_t diff = abs_diff_u64(a.rem, b.rem);
    const std::uint64_t s_new = gcd_u64(g, diff);
    if (s_new <= 1) return OffsetExpr::make_any();
    OffsetExpr out;
    out.kind = OffsetKind::Congruent;
    out.s = s_new;
    out.rem = a.rem % s_new;
    return out;
}

OffsetExpr add_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept {
    if (a.kind == OffsetKind::BottomOffset || b.kind == OffsetKind::BottomOffset) {
        return OffsetExpr::make_bottom();
    }
    if (a.kind == OffsetKind::Any || b.kind == OffsetKind::Any) {
        return OffsetExpr::make_any();
    }
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Const) {
        return OffsetExpr::make_const(add_i64_wrap(a.c, b.c));
    }
    if (a.kind == OffsetKind::Congruent && b.kind == OffsetKind::Const) {
        OffsetExpr out;
        out.kind = OffsetKind::Congruent;
        out.s = a.s;
        out.rem = emod_add_u64_i64(a.rem, b.c, a.s);
        return out;
    }
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Congruent) {
        return add_offset(b, a);
    }
    // Both Congruent.
    const std::uint64_t s_new = gcd_u64(a.s, b.s);
    if (s_new <= 1) return OffsetExpr::make_any();
    OffsetExpr out;
    out.kind = OffsetKind::Congruent;
    out.s = s_new;
    out.rem = emod_add_u64(a.rem, b.rem, s_new);
    return out;
}

bool leq_offset(const OffsetExpr& a, const OffsetExpr& b) noexcept {
    if (a.kind == OffsetKind::BottomOffset) return true;
    if (b.kind == OffsetKind::Any) return true;
    if (b.kind == OffsetKind::BottomOffset || a.kind == OffsetKind::Any) return false;
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Const) {
        return a.c == b.c;
    }
    if (a.kind == OffsetKind::Const && b.kind == OffsetKind::Congruent) {
        return emod(a.c, b.s) == b.rem;
    }
    if (a.kind == OffsetKind::Congruent && b.kind == OffsetKind::Const) {
        return false;
    }
    // Both Congruent.
    return (a.s % b.s) == 0 && (a.rem % b.s) == b.rem;
}

std::string format_offset(const OffsetExpr& o) {
    switch (o.kind) {
    case OffsetKind::BottomOffset: return "bot";
    case OffsetKind::Const:        return format_signed_hex(o.c);
    case OffsetKind::Congruent: {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "mod(%llu,%llu)",
                      static_cast<unsigned long long>(o.rem),
                      static_cast<unsigned long long>(o.s));
        return buf;
    }
    case OffsetKind::Any:          return "any";
    }
    return "any";
}

// ---------------------------------------------------------------------------
// AccessOffset
// ---------------------------------------------------------------------------

std::optional<AccessOffset> add_access_offset(const OffsetExpr& base_off,
                                              const AccessOffset& acc_off) noexcept {
    if (base_off.kind == OffsetKind::BottomOffset) {
        return std::nullopt;
    }
    if (base_off.kind == OffsetKind::Any || acc_off.kind == AccessOffsetKind::Any) {
        return AccessOffset::make_any();
    }
    if (base_off.kind == OffsetKind::Const) {
        const std::int64_t b = base_off.c;
        switch (acc_off.kind) {
        case AccessOffsetKind::Const:
            return AccessOffset::make_const(add_i64_wrap(b, acc_off.base_c));
        case AccessOffsetKind::StridedRange: {
            const std::int64_t new_base = add_i64_wrap(b, acc_off.base_c);
            const std::int64_t new_max =
                acc_off.has_max ? add_i64_wrap(b, acc_off.max_c) : 0;
            return AccessOffset::make_strided_range(new_base, acc_off.s,
                                                      acc_off.has_max, new_max);
        }
        case AccessOffsetKind::Congruent: {
            AccessOffset out;
            out.kind = AccessOffsetKind::Congruent;
            out.s = acc_off.s;
            out.rem = emod_add_u64_i64(acc_off.rem, b, acc_off.s);
            return out;
        }
        case AccessOffsetKind::Any:
            return AccessOffset::make_any();
        }
    }
    // base_off is Congruent(r1, s1).
    switch (acc_off.kind) {
    case AccessOffsetKind::Const: {
        AccessOffset out;
        out.kind = AccessOffsetKind::Congruent;
        out.s = base_off.s;
        out.rem = emod_add_u64_i64(base_off.rem, acc_off.base_c, base_off.s);
        return out;
    }
    case AccessOffsetKind::StridedRange: {
        const std::uint64_t s_new = gcd_u64(base_off.s, acc_off.s);
        if (s_new <= 1) return AccessOffset::make_any();
        AccessOffset out;
        out.kind = AccessOffsetKind::Congruent;
        out.s = s_new;
        out.rem = emod_add_u64_i64(base_off.rem, acc_off.base_c, s_new);
        return out;
    }
    case AccessOffsetKind::Congruent: {
        const std::uint64_t s_new = gcd_u64(base_off.s, acc_off.s);
        if (s_new <= 1) return AccessOffset::make_any();
        AccessOffset out;
        out.kind = AccessOffsetKind::Congruent;
        out.s = s_new;
        out.rem = emod_add_u64(base_off.rem, acc_off.rem, s_new);
        return out;
    }
    case AccessOffsetKind::Any:
        return AccessOffset::make_any();
    }
    return AccessOffset::make_any();
}

bool matches(const AccessOffset& a, const AccessOffset& b) noexcept {
    if (a.kind == AccessOffsetKind::Any || b.kind == AccessOffsetKind::Any) {
        return true;
    }
    if (a.kind == AccessOffsetKind::Const && b.kind == AccessOffsetKind::Const) {
        return a.base_c == b.base_c;
    }
    if (a.kind == AccessOffsetKind::StridedRange && b.kind == AccessOffsetKind::Const) {
        if (b.base_c < a.base_c) return false;
        if (a.has_max && b.base_c > a.max_c) return false;
        return (abs_diff_i64(b.base_c, a.base_c) % a.s) == 0;
    }
    if (a.kind == AccessOffsetKind::Const && b.kind == AccessOffsetKind::StridedRange) {
        return matches(b, a);
    }
    if (a.kind == AccessOffsetKind::Congruent && b.kind == AccessOffsetKind::Const) {
        return emod(b.base_c, a.s) == a.rem;
    }
    if (a.kind == AccessOffsetKind::Const && b.kind == AccessOffsetKind::Congruent) {
        return matches(b, a);
    }
    if (a.kind == AccessOffsetKind::StridedRange &&
        b.kind == AccessOffsetKind::StridedRange) {
        return ranges_congruence_overlap(a.base_c, a.s, a.has_max, a.max_c,
                                         b.base_c, b.s, b.has_max, b.max_c);
    }
    if (a.kind == AccessOffsetKind::Congruent &&
        b.kind == AccessOffsetKind::StridedRange) {
        const std::uint64_t g = gcd_u64(a.s, b.s);
        return (abs_diff_u64(a.rem, emod(b.base_c, g)) % g) == 0;
    }
    if (a.kind == AccessOffsetKind::StridedRange &&
        b.kind == AccessOffsetKind::Congruent) {
        return matches(b, a);
    }
    // Both Congruent.
    const std::uint64_t g = gcd_u64(a.s, b.s);
    return (abs_diff_u64(a.rem, b.rem) % g) == 0;
}

std::string format_access_offset(const AccessOffset& o) {
    switch (o.kind) {
    case AccessOffsetKind::Const:
        return format_signed_hex(o.base_c);
    case AccessOffsetKind::StridedRange: {
        std::string s = "range(" + format_signed_hex(o.base_c) + ",+" +
                        std::to_string(o.s) + ",";
        s += o.has_max ? format_signed_hex(o.max_c) : "+inf";
        s += ")";
        return s;
    }
    case AccessOffsetKind::Congruent: {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "mod(%llu,%llu)",
                      static_cast<unsigned long long>(o.rem),
                      static_cast<unsigned long long>(o.s));
        return buf;
    }
    case AccessOffsetKind::Any:
        return "any";
    }
    return "any";
}

// ---------------------------------------------------------------------------
// RegionId
// ---------------------------------------------------------------------------

const char* region_kind_name(RegionKind kind) noexcept {
    switch (kind) {
    case RegionKind::GlobalData:  return "global";
    case RegionKind::FuncStack:   return "stack";
    case RegionKind::HeapOrParam: return "heap_or_param";
    }
    return "unknown";
}

std::string format_region(const RegionId& r) {
    char buf[48];
    switch (r.kind) {
    case RegionKind::GlobalData:
        return "global";
    case RegionKind::FuncStack:
        std::snprintf(buf, sizeof(buf), "stack:0x%08llX",
                      static_cast<unsigned long long>(r.id));
        return buf;
    case RegionKind::HeapOrParam:
        std::snprintf(buf, sizeof(buf), "heap:%llu",
                      static_cast<unsigned long long>(r.id));
        return buf;
    }
    return "unknown";
}

// ---------------------------------------------------------------------------
// RegArgMask interop & AbiSummary
// ---------------------------------------------------------------------------

emit::RegArgMask reg_arg_bit(Gpr32 gpr) noexcept {
    switch (gpr) {
    case Gpr32::Eax: return emit::RegArgMask::Eax;
    case Gpr32::Ecx: return emit::RegArgMask::Ecx;
    case Gpr32::Edx: return emit::RegArgMask::Edx;
    case Gpr32::Ebx: return emit::RegArgMask::Ebx;
    case Gpr32::Esi: return emit::RegArgMask::Esi;
    case Gpr32::Edi: return emit::RegArgMask::Edi;
    case Gpr32::Esp:
    case Gpr32::Ebp:
        return emit::RegArgMask::None;
    }
    return emit::RegArgMask::None;
}

std::optional<Gpr32> gpr32_from_reg_arg_bit(emit::RegArgMask bit) noexcept {
    switch (bit) {
    case emit::RegArgMask::Eax: return Gpr32::Eax;
    case emit::RegArgMask::Ecx: return Gpr32::Ecx;
    case emit::RegArgMask::Edx: return Gpr32::Edx;
    case emit::RegArgMask::Ebx: return Gpr32::Ebx;
    case emit::RegArgMask::Esi: return Gpr32::Esi;
    case emit::RegArgMask::Edi: return Gpr32::Edi;
    default:                    return std::nullopt;
    }
}

std::string format_reg_mask_hex(emit::RegArgMask mask) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(mask));
    return buf;
}

u8 stack_arg_bytes_to_slots(const StackArgBytes& sab) noexcept {
    if (sab.kind != StackArgKind::Known) return 0;
    const u32 slots = (sab.bytes + 3u) / 4u;
    return static_cast<u8>(std::min<u32>(slots, 255u));
}

u32 stack_slots_to_bytes(u8 slots) noexcept {
    return static_cast<u32>(slots) * 4u;
}

abi::CleanupOwner to_abi_cleanup(CleanupLat c) noexcept {
    switch (c) {
    case CleanupLat::Caller:   return abi::CleanupOwner::Caller;
    case CleanupLat::Callee:   return abi::CleanupOwner::Callee;
    case CleanupLat::Unset:
    case CleanupLat::Conflict: return abi::CleanupOwner::Unknown;
    }
    return abi::CleanupOwner::Unknown;
}

CleanupLat from_abi_cleanup(abi::CleanupOwner c) noexcept {
    switch (c) {
    case abi::CleanupOwner::Caller:  return CleanupLat::Caller;
    case abi::CleanupOwner::Callee:  return CleanupLat::Callee;
    case abi::CleanupOwner::Unknown: return CleanupLat::Unset;
    }
    return CleanupLat::Unset;
}

const char* cleanup_lat_name(CleanupLat c) noexcept {
    switch (c) {
    case CleanupLat::Unset:    return "unset";
    case CleanupLat::Caller:   return "caller";
    case CleanupLat::Callee:   return "callee";
    case CleanupLat::Conflict: return "conflict";
    }
    return "unset";
}

abi::ReturnKind to_abi_return_kind(ReturnKindLat rk) noexcept {
    switch (rk) {
    case ReturnKindLat::Void:     return abi::ReturnKind::Void;
    case ReturnKindLat::U32:      return abi::ReturnKind::U32;
    case ReturnKindLat::U64:      return abi::ReturnKind::U64;
    case ReturnKindLat::Double:   return abi::ReturnKind::Double;
    case ReturnKindLat::Unset:
    case ReturnKindLat::Conflict: return abi::ReturnKind::Unknown;
    }
    return abi::ReturnKind::Unknown;
}

ReturnKindLat from_abi_return_kind(abi::ReturnKind rk) noexcept {
    switch (rk) {
    case abi::ReturnKind::Void:    return ReturnKindLat::Void;
    case abi::ReturnKind::U32:     return ReturnKindLat::U32;
    case abi::ReturnKind::U64:     return ReturnKindLat::U64;
    case abi::ReturnKind::Double:  return ReturnKindLat::Double;
    case abi::ReturnKind::Unknown: return ReturnKindLat::Unset;
    }
    return ReturnKindLat::Unset;
}

const char* return_kind_lat_name(ReturnKindLat rk) noexcept {
    switch (rk) {
    case ReturnKindLat::Unset:    return "unset";
    case ReturnKindLat::Void:     return "void";
    case ReturnKindLat::U32:      return "u32";
    case ReturnKindLat::U64:      return "u64";
    case ReturnKindLat::Double:   return "double";
    case ReturnKindLat::Conflict: return "conflict";
    }
    return "unset";
}

const char* noreturn_lat_name(NoReturnLat nr) noexcept {
    switch (nr) {
    case NoReturnLat::Unset:    return "unset";
    case NoReturnLat::Returns:  return "returns";
    case NoReturnLat::NoReturn: return "noreturn";
    case NoReturnLat::Conflict: return "conflict";
    }
    return "unset";
}

namespace {

template <typename T>
bool join_height2_enum(T& dst, T src, T unset_val, T conflict_val,
                       bool locked, bool& locked_conflict) noexcept {
    if (src == unset_val) return false;
    if (locked) {
        if (dst != src) locked_conflict = true;
        return false;
    }
    if (dst == conflict_val) return false;
    if (dst == unset_val) {
        dst = src;
        return true;
    }
    if (dst == src) return false;
    dst = conflict_val;
    return true;
}

}  // namespace

AbiJoinResult join_abi_into(AbiSummary& dst, const AbiSummary& src,
                            u32 max_stack_arg_bytes) noexcept {
    AbiJoinResult res;

    // reg_arg_mask
    if (src.reg_arg_mask != emit::RegArgMask::None) {
        const emit::RegArgMask merged = dst.reg_arg_mask | src.reg_arg_mask;
        if (dst.locks.reg_arg_mask) {
            if (merged != dst.reg_arg_mask) res.locked_conflict = true;
        } else if (merged != dst.reg_arg_mask) {
            dst.reg_arg_mask = merged;
            res.changed = true;
        }
    }

    // stack_arg_bytes
    if (src.stack_arg_bytes.kind != StackArgKind::Unset) {
        if (dst.locks.stack_arg_bytes) {
            if (src.stack_arg_bytes.kind == StackArgKind::Unknown ||
                (dst.stack_arg_bytes.kind == StackArgKind::Known &&
                 src.stack_arg_bytes.bytes > dst.stack_arg_bytes.bytes)) {
                res.locked_conflict = true;
            }
        } else if (dst.stack_arg_bytes.kind != StackArgKind::Unknown) {
            if (src.stack_arg_bytes.kind == StackArgKind::Unknown) {
                dst.stack_arg_bytes = StackArgBytes::unknown();
                res.changed = true;
            } else if (dst.stack_arg_bytes.kind == StackArgKind::Unset) {
                if (src.stack_arg_bytes.bytes > max_stack_arg_bytes) {
                    dst.stack_arg_bytes = StackArgBytes::unknown();
                } else {
                    dst.stack_arg_bytes = src.stack_arg_bytes;
                }
                res.changed = true;
            } else if (src.stack_arg_bytes.bytes > dst.stack_arg_bytes.bytes) {
                if (src.stack_arg_bytes.bytes > max_stack_arg_bytes) {
                    dst.stack_arg_bytes = StackArgBytes::unknown();
                } else {
                    dst.stack_arg_bytes.bytes = src.stack_arg_bytes.bytes;
                }
                res.changed = true;
            }
        }
    }

    // ret_bytes
    if (src.ret_bytes.kind != RetBytesKind::Unset) {
        if (dst.locks.ret_bytes) {
            if (src.ret_bytes != dst.ret_bytes) res.locked_conflict = true;
        } else if (dst.ret_bytes.kind != RetBytesKind::Conflict) {
            if (src.ret_bytes.kind == RetBytesKind::Conflict) {
                dst.ret_bytes = RetBytesLat::conflict();
                res.changed = true;
            } else if (dst.ret_bytes.kind == RetBytesKind::Unset) {
                dst.ret_bytes = src.ret_bytes;
                res.changed = true;
            } else if (dst.ret_bytes.bytes != src.ret_bytes.bytes) {
                dst.ret_bytes = RetBytesLat::conflict();
                res.changed = true;
            }
        }
    }

    // cleanup, return_kind, noreturn
    if (join_height2_enum(dst.cleanup, src.cleanup, CleanupLat::Unset,
                          CleanupLat::Conflict, dst.locks.cleanup,
                          res.locked_conflict)) {
        res.changed = true;
    }
    if (join_height2_enum(dst.return_kind, src.return_kind, ReturnKindLat::Unset,
                          ReturnKindLat::Conflict, dst.locks.return_kind,
                          res.locked_conflict)) {
        res.changed = true;
    }
    if (join_height2_enum(dst.noreturn, src.noreturn, NoReturnLat::Unset,
                          NoReturnLat::Conflict, dst.locks.noreturn,
                          res.locked_conflict)) {
        res.changed = true;
    }

    return res;
}

AbiSummary join_abi(const AbiSummary& a, const AbiSummary& b,
                    u32 max_stack_arg_bytes) noexcept {
    AbiSummary out = a;
    join_abi_into(out, b, max_stack_arg_bytes);
    return out;
}

// ---------------------------------------------------------------------------
// AbstractValue
// ---------------------------------------------------------------------------

ValueKind AbstractValue::kind() const noexcept {
    if (is_top) return ValueKind::Top;
    const bool c_sc = has_scalar || !consts.empty();
    const bool c_pt = !ptrs.empty();
    const bool c_fn = !fn_targets.empty();
    const int n = static_cast<int>(c_sc) + static_cast<int>(c_pt) + static_cast<int>(c_fn);
    if (n == 0) return ValueKind::Bottom;
    if (n > 1) return ValueKind::Union;
    if (has_scalar) return ValueKind::Scalar;
    if (!consts.empty()) return ValueKind::ConstVal;
    if (c_pt) return ValueKind::PtrSet;
    return ValueKind::FnPtr;
}

bool join_value_into(AbstractValue& dst, const AbstractValue& src,
                     const SolverConfig& cfg) {
    if (src.is_bottom()) return false;
    if (dst.is_top) {
        bool flag_changed = false;
        if (src.ptrset_overflow && !dst.ptrset_overflow) {
            dst.ptrset_overflow = true;
            flag_changed = true;
        }
        if (src.targets_overflow && !dst.targets_overflow) {
            dst.targets_overflow = true;
            flag_changed = true;
        }
        return flag_changed;
    }
    if (src.is_top) {
        const bool p_ov = dst.ptrset_overflow || src.ptrset_overflow;
        const bool t_ov = dst.targets_overflow || src.targets_overflow;
        dst = AbstractValue::make_top();
        dst.ptrset_overflow = p_ov;
        dst.targets_overflow = t_ov;
        return true;
    }

    bool changed = false;

    // Component 1: scalar_or_const.
    if (src.has_scalar) {
        if (!dst.has_scalar) {
            dst.has_scalar = true;
            dst.consts.clear();
            changed = true;
        }
    } else if (!src.consts.empty() && !dst.has_scalar) {
        const std::size_t old_sz = dst.consts.size();
        for (u32 c : src.consts) {
            dst.consts.insert(c);
        }
        if (dst.consts.size() > cfg.max_const_vals) {
            dst.has_scalar = true;
            dst.consts.clear();
            changed = true;
        } else if (dst.consts.size() != old_sz) {
            changed = true;
        }
    }

    // Component 2: ptr_set.
    if (!src.ptrs.empty()) {
        for (const auto& [r, off] : src.ptrs) {
            auto it = dst.ptrs.find(r);
            if (it == dst.ptrs.end()) {
                dst.ptrs.emplace(r, off);
                changed = true;
            } else {
                const OffsetExpr merged = join_offset(it->second, off);
                if (merged != it->second) {
                    it->second = merged;
                    changed = true;
                }
            }
        }
        if (dst.ptrs.size() > cfg.max_ptr_set) {
            const bool t_ov = dst.targets_overflow || src.targets_overflow;
            dst = AbstractValue::make_top();
            dst.ptrset_overflow = true;
            dst.targets_overflow = t_ov;
            return true;
        }
    }

    // Component 3: fn_ptr.
    if (!src.fn_targets.empty()) {
        const std::size_t old_sz = dst.fn_targets.size();
        for (guest_ea ea : src.fn_targets) {
            dst.fn_targets.insert(ea);
        }
        if (dst.fn_targets.size() > cfg.max_fn_targets) {
            const bool p_ov = dst.ptrset_overflow || src.ptrset_overflow;
            dst = AbstractValue::make_top();
            dst.ptrset_overflow = p_ov;
            dst.targets_overflow = true;
            return true;
        }
        if (dst.fn_targets.size() != old_sz) {
            changed = true;
        }
        const AbiJoinResult abi_res =
            join_abi_into(dst.fn_abi, src.fn_abi, cfg.max_stack_arg_bytes);
        if (abi_res.changed) changed = true;
    }

    return changed;
}

AbstractValue join_value(const AbstractValue& a, const AbstractValue& b,
                         const SolverConfig& cfg) {
    AbstractValue out = a;
    join_value_into(out, b, cfg);
    return out;
}

AbstractValue apply_offset(const AbstractValue& base, const OffsetExpr& off,
                           const SolverConfig& cfg) {
    if (base.is_bottom()) return AbstractValue::make_bottom();
    if (base.is_top) return base;
    if (off.kind == OffsetKind::BottomOffset) return AbstractValue::make_bottom();

    AbstractValue out;

    // Component 1: scalar_or_const.
    if (base.has_scalar) {
        out.has_scalar = true;
    } else if (!base.consts.empty()) {
        if (off.kind == OffsetKind::Const) {
            for (u32 v : base.consts) {
                const std::uint64_t r =
                    static_cast<std::uint64_t>(v) + static_cast<std::uint64_t>(off.c);
                out.consts.insert(static_cast<u32>(r));
            }
            if (out.consts.size() > cfg.max_const_vals) {
                out.has_scalar = true;
                out.consts.clear();
            }
        } else {
            out.has_scalar = true;
        }
    }

    // Component 2: ptr_set.
    for (const auto& [r, b_off] : base.ptrs) {
        const OffsetExpr res_off = add_offset(b_off, off);
        if (res_off.kind != OffsetKind::BottomOffset) {
            out.ptrs.emplace(r, res_off);
        }
    }

    // Component 3: fn_ptr arithmetic degrades to Top (design.md §2.3).
    if (!base.fn_targets.empty()) {
        return AbstractValue::make_top();
    }

    return out;
}

AbstractValue apply_offset_dual(const AbstractValue& r1, const AbstractValue& r2,
                                std::int64_t disp, const SolverConfig& cfg) {
    if (r1.is_bottom() || r2.is_bottom()) {
        return AbstractValue::make_bottom();
    }
    if (r1.is_top || r2.is_top) {
        return AbstractValue::make_top();
    }
    if (r1.has_fn() || r2.has_fn()) {
        return AbstractValue::make_top();
    }

    const bool p1 = r1.has_ptr();
    const bool p2 = r2.has_ptr();

    // Two PtrSets added together have no valid base semantics -> Top.
    if (p1 && p2) {
        return AbstractValue::make_top();
    }

    auto ptr_plus_index = [&](const AbstractValue& ptr_v,
                              const AbstractValue& idx_v) -> AbstractValue {
        AbstractValue out;
        OffsetExpr idx_off = OffsetExpr::make_any();
        if (!idx_v.has_scalar && idx_v.consts.size() == 1) {
            const std::int64_t c = static_cast<std::int64_t>(*idx_v.consts.begin());
            idx_off = OffsetExpr::make_const(add_i64_wrap(disp, c));
        } else {
            idx_off = OffsetExpr::make_any();
        }
        for (const auto& [r, b_off] : ptr_v.ptrs) {
            const OffsetExpr res_off = add_offset(b_off, idx_off);
            if (res_off.kind != OffsetKind::BottomOffset) {
                out.ptrs.emplace(r, res_off);
            }
        }
        // If ptr_v also had scalar/const component (Union), keep scalar result too.
        if (ptr_v.has_scalar || !ptr_v.consts.empty()) {
            out.has_scalar = true;
        }
        return out;
    };

    if (p1) return ptr_plus_index(r1, r2);
    if (p2) return ptr_plus_index(r2, r1);

    // Both scalar/const.
    if (!r1.has_scalar && !r2.has_scalar && !r1.consts.empty() && !r2.consts.empty()) {
        if (r1.consts.size() * r2.consts.size() <= cfg.max_const_vals) {
            std::set<u32> vals;
            for (u32 a : r1.consts) {
                for (u32 b : r2.consts) {
                    const std::uint64_t sum =
                        static_cast<std::uint64_t>(a) +
                        static_cast<std::uint64_t>(b) +
                        static_cast<std::uint64_t>(disp);
                    vals.insert(static_cast<u32>(sum));
                }
            }
            return AbstractValue::make_consts(std::move(vals), cfg.max_const_vals);
        }
    }
    return AbstractValue::make_scalar();
}

std::string format_value(const AbstractValue& v) {
    if (v.is_top) {
        if (v.ptrset_overflow) return "top(ptrset_overflow)";
        if (v.targets_overflow) return "top(targets_overflow)";
        return "top";
    }
    if (v.is_bottom()) return "bot";

    std::vector<std::string> parts;
    if (v.has_scalar) {
        parts.emplace_back("scalar");
    } else if (!v.consts.empty()) {
        std::string s = "const{";
        std::size_t i = 0;
        for (u32 c : v.consts) {
            if (i > 0) s += ",";
            if (i >= 4) {
                s += "...(" + std::to_string(v.consts.size()) + ")";
                break;
            }
            s += format_hex_u32(c);
            ++i;
        }
        s += "}";
        parts.push_back(std::move(s));
    }

    if (!v.ptrs.empty()) {
        std::string s = "ptr{";
        bool first = true;
        for (const auto& [r, off] : v.ptrs) {
            if (!first) s += ",";
            first = false;
            s += format_region(r) + "+" + format_offset(off);
        }
        s += "}";
        parts.push_back(std::move(s));
    }

    if (!v.fn_targets.empty()) {
        std::string s = "fn{";
        std::size_t i = 0;
        for (guest_ea ea : v.fn_targets) {
            if (i > 0) s += ",";
            if (i >= 4) {
                s += "...(" + std::to_string(v.fn_targets.size()) + ")";
                break;
            }
            s += format_hex_u32(ea);
            ++i;
        }
        s += "}";
        parts.push_back(std::move(s));
    }

    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += "|";
        out += parts[i];
    }
    return out;
}

// ---------------------------------------------------------------------------
// Demand & zero-pollution promotion
// ---------------------------------------------------------------------------

bool join_demand_into(Demand& dst, const Demand& src,
                      u32 max_stack_arg_bytes) noexcept {
    bool changed = false;
    if (src.as_ptr && !dst.as_ptr) {
        dst.as_ptr = true;
        changed = true;
    }
    if (src.as_fn_ptr) {
        if (!dst.as_fn_ptr) {
            dst.as_fn_ptr = true;
            changed = true;
        }
        const AbiJoinResult r =
            join_abi_into(dst.abi_req, src.abi_req, max_stack_arg_bytes);
        if (r.changed) changed = true;
    }
    return changed;
}

AbstractValue promote_value_by_demand(const AbstractValue& val,
                                      const Demand& dem,
                                      const GlobalMemoryOracle& oracle,
                                      const FunctionAbiLookup& abi_lookup,
                                      const SolverConfig& cfg) {
    if (val.is_top || val.is_bottom() || val.has_scalar || val.consts.empty()) {
        return val;
    }
    if (!dem.as_ptr && !dem.as_fn_ptr) {
        return val;
    }

    AbstractValue out = val;
    for (u32 c : val.consts) {
        if (dem.as_fn_ptr && oracle.in_code_entries(c)) {
            AbiSummary fn_abi = abi_lookup ? abi_lookup(c) : AbiSummary{};
            join_abi_into(fn_abi, dem.abi_req, cfg.max_stack_arg_bytes);
            AbstractValue fp =
                AbstractValue::make_fn_ptr({c}, std::move(fn_abi), cfg.max_fn_targets);
            join_value_into(out, fp, cfg);
        }
        if (dem.as_ptr && oracle.in_pe_data_range(c)) {
            AbstractValue p = AbstractValue::make_ptr(
                RegionId::global_data(), OffsetExpr::make_const(static_cast<std::int64_t>(c)));
            join_value_into(out, p, cfg);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// RegionStorage helpers
// ---------------------------------------------------------------------------

AbstractValue effective_slot_value(const FieldSlot& slot,
                                   const SolverConfig& cfg) {
    (void)cfg;
    if (!slot.locked && slot.has_partial_write) {
        if (slot.val.is_top) return slot.val;
        if (slot.val.has_ptr_or_fn()) {
            return AbstractValue::make_top();
        }
        if (slot.val.has_const() || slot.val.has_scalar) {
            return AbstractValue::make_scalar();
        }
    }
    return slot.val;
}

std::vector<std::int64_t> mark_partial_write_overlapping(
    RegionStorage& rs, std::int64_t off, u8 width, const SolverConfig& cfg) {
    std::vector<std::int64_t> changed;
    if (width == 0) return changed;

    // Align down to 4-byte boundary using Euclidean floor div.
    auto floor_align4 = [](std::int64_t x) noexcept -> std::int64_t {
        const std::uint64_t r = emod(x, 4u);
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(x) - r);
    };

    const std::int64_t start_slot = floor_align4(off);
    const std::int64_t end_byte_incl =
        add_i64_wrap(off, static_cast<std::int64_t>(width) - 1);
    const std::int64_t end_slot = floor_align4(end_byte_incl);

    for (std::int64_t c = start_slot; c <= end_slot;
         c = add_i64_wrap(c, 4)) {
        FieldSlot& slot = rs.fields[c];
        bool slot_changed = false;
        if (!slot.has_partial_write) {
            slot.has_partial_write = true;
            slot_changed = true;
        }
        if (!slot.locked) {
            if (join_value_into(slot.val, AbstractValue::make_scalar(), cfg)) {
                slot_changed = true;
            }
            if (slot.val.has_ptr_or_fn() && !slot.val.is_top) {
                slot.val = AbstractValue::make_top();
                slot_changed = true;
            }
        }
        if (slot_changed) {
            changed.push_back(c);
        }
        if (c == end_slot) break;
    }
    return changed;
}

void update_size_hint(RegionStorage& rs, std::int64_t c, u8 width) noexcept {
    if (c < 0) return;
    const u64 end = static_cast<u64>(c) + static_cast<u64>(width);
    if (end > rs.size_hint) {
        rs.size_hint = end;
    }
}

// ---------------------------------------------------------------------------
// ReturnSummary lattice operators
// ---------------------------------------------------------------------------

namespace {

const char* gpr32_short_name(Gpr32 r) noexcept {
    switch (r) {
    case Gpr32::Eax: return "eax";
    case Gpr32::Ecx: return "ecx";
    case Gpr32::Edx: return "edx";
    case Gpr32::Ebx: return "ebx";
    case Gpr32::Esi: return "esi";
    case Gpr32::Edi: return "edi";
    case Gpr32::Esp: return "esp";
    case Gpr32::Ebp: return "ebp";
    }
    return "gpr";
}

std::string format_const_set_summary(const std::set<u32>& cs) {
    std::string out = "{";
    std::size_t i = 0;
    for (u32 v : cs) {
        if (i > 0) out += ",";
        if (i >= 4) {
            out += "...(" + std::to_string(cs.size()) + ")";
            break;
        }
        out += format_hex_u32(v);
        ++i;
    }
    out += "}";
    return out;
}

}  // namespace

ReturnSummary join_summary(const ReturnSummary& a, const ReturnSummary& b,
                           std::size_t max_summary_consts) {
    if (a.kind == ReturnSummaryKind::Unset) return b;
    if (b.kind == ReturnSummaryKind::Unset) return a;
    if (a.kind == ReturnSummaryKind::General || b.kind == ReturnSummaryKind::General) {
        return ReturnSummary::make_general();
    }

    auto union_consts = [&](const std::set<u32>& c1, const std::set<u32>& c2) {
        std::set<u32> u = c1;
        u.insert(c2.begin(), c2.end());
        return u;
    };

    if (a.kind == ReturnSummaryKind::ConstOnly && b.kind == ReturnSummaryKind::ConstOnly) {
        return ReturnSummary::make_const_only(union_consts(a.consts, b.consts),
                                              max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::ConstOnly && b.kind == ReturnSummaryKind::Param) {
        return ReturnSummary::make_param(b.param_src, b.param_offset,
                                         union_consts(a.consts, b.consts),
                                         max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::Param && b.kind == ReturnSummaryKind::ConstOnly) {
        return ReturnSummary::make_param(a.param_src, a.param_offset,
                                         union_consts(a.consts, b.consts),
                                         max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::ConstOnly && b.kind == ReturnSummaryKind::FreshAlloc) {
        return ReturnSummary::make_fresh_alloc(union_consts(a.consts, b.consts),
                                               max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::FreshAlloc && b.kind == ReturnSummaryKind::ConstOnly) {
        return ReturnSummary::make_fresh_alloc(union_consts(a.consts, b.consts),
                                               max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::FreshAlloc && b.kind == ReturnSummaryKind::FreshAlloc) {
        return ReturnSummary::make_fresh_alloc(union_consts(a.consts, b.consts),
                                               max_summary_consts);
    }
    if (a.kind == ReturnSummaryKind::Param && b.kind == ReturnSummaryKind::Param) {
        if (a.param_src == b.param_src && a.param_offset == b.param_offset) {
            return ReturnSummary::make_param(a.param_src, a.param_offset,
                                             union_consts(a.consts, b.consts),
                                             max_summary_consts);
        }
        return ReturnSummary::make_general();
    }
    // Param ⊔ FreshAlloc -> General.
    return ReturnSummary::make_general();
}

bool join_summary_into(ReturnSummary& dst, const ReturnSummary& src,
                       std::size_t max_summary_consts) {
    if (src.kind == ReturnSummaryKind::Unset) return false;
    if (dst.kind == ReturnSummaryKind::General) return false;
    const ReturnSummary merged = join_summary(dst, src, max_summary_consts);
    if (merged == dst) return false;
    dst = merged;
    return true;
}

ReturnSummary shift_summary(const ReturnSummary& s, std::int64_t delta,
                            std::size_t max_summary_consts) {
    switch (s.kind) {
    case ReturnSummaryKind::Unset:
        return ReturnSummary::make_unset();
    case ReturnSummaryKind::General:
        return ReturnSummary::make_general();
    case ReturnSummaryKind::ConstOnly: {
        std::set<u32> shifted;
        for (u32 v : s.consts) {
            shifted.insert(static_cast<u32>(
                add_i64_wrap(static_cast<std::int64_t>(v), delta)));
        }
        return ReturnSummary::make_const_only(std::move(shifted), max_summary_consts);
    }
    case ReturnSummaryKind::Param: {
        std::set<u32> shifted;
        for (u32 v : s.consts) {
            shifted.insert(static_cast<u32>(
                add_i64_wrap(static_cast<std::int64_t>(v), delta)));
        }
        return ReturnSummary::make_param(s.param_src,
                                         add_i64_wrap(s.param_offset, delta),
                                         std::move(shifted), max_summary_consts);
    }
    case ReturnSummaryKind::FreshAlloc:
        return (delta == 0) ? s : ReturnSummary::make_general();
    }
    return ReturnSummary::make_general();
}

std::string format_return_summary(const ReturnSummary& s) {
    switch (s.kind) {
    case ReturnSummaryKind::Unset:
        return "unset";
    case ReturnSummaryKind::General:
        return "general";
    case ReturnSummaryKind::ConstOnly:
        return "const" + format_const_set_summary(s.consts);
    case ReturnSummaryKind::FreshAlloc:
        if (s.consts.empty()) return "fresh_alloc";
        return "fresh_alloc" + format_const_set_summary(s.consts);
    case ReturnSummaryKind::Param: {
        std::string out = "param(";
        if (s.param_src.kind == ParamSourceKind::Reg) {
            out += gpr32_short_name(s.param_src.gpr);
        } else {
            out += "stack+" + format_signed_hex(s.param_src.stack_off);
        }
        if (s.param_offset != 0) {
            out += (s.param_offset >= 0 ? "+" : "");
            out += format_signed_hex(s.param_offset);
        }
        out += ")";
        if (!s.consts.empty()) {
            out += format_const_set_summary(s.consts);
        }
        return out;
    }
    }
    return "general";
}

}  // namespace age::engine::dataflow::unified
