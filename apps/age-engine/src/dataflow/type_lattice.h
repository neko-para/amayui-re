// Pure x86 bidirectional type-dataflow abstract type lattice (Stage 1 MVP).
//
// Zero pattern matching, zero C++ vtable/COM heuristics: only structural types
// (Bottom, Unknown, Scalar, FnPtr, Ptr, Record, BoundedUnion), monotone join
// with cycle/depth guards, locked manual overrides, fn_ptr_arithmetic warning
// degradation, and monotone ABI reg_arg_mask promotion.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::dataflow {

inline constexpr std::size_t kMaxFnPtrTargets = 8;
inline constexpr std::size_t kMaxUnionMembers = 8;
inline constexpr std::size_t kMaxJoinDepth = 16;
inline constexpr std::int32_t kOffsetAny = std::numeric_limits<std::int32_t>::min();

using TypeId = u32;

// Bounded set of guest EAs for FnPtr target tracking.
struct BoundedEaSet {
    std::set<guest_ea> eas;
    bool overflow = false;

    bool insert(guest_ea ea) {
        if (overflow) {
            return false;
        }
        if (eas.count(ea) != 0) {
            return false;
        }
        if (eas.size() >= kMaxFnPtrTargets) {
            eas.clear();
            overflow = true;
            return true;
        }
        eas.insert(ea);
        return true;
    }

    static BoundedEaSet merge(const BoundedEaSet& a, const BoundedEaSet& b) {
        if (a.overflow || b.overflow) {
            BoundedEaSet out;
            out.overflow = true;
            return out;
        }
        BoundedEaSet out;
        for (const guest_ea ea : a.eas) {
            out.insert(ea);
        }
        for (const guest_ea ea : b.eas) {
            out.insert(ea);
        }
        return out;
    }

    bool operator==(const BoundedEaSet& other) const noexcept {
        return overflow == other.overflow && eas == other.eas;
    }
    bool operator!=(const BoundedEaSet& other) const noexcept {
        return !(*this == other);
    }
    bool operator<(const BoundedEaSet& other) const noexcept {
        if (overflow != other.overflow) return overflow < other.overflow;
        return eas < other.eas;
    }
};

enum class RetKind : u8 {
    Unknown = 0,
    Void,
    Scalar,
    Ptr,
    FnPtr,
};

enum class CleanupKind : u8 {
    Unknown = 0,
    Caller,
    Callee,
};

struct AbiSummary {
    u8 reg_arg_mask = 0;          // bitmask of GPR32 argument registers
    std::int32_t stack_bytes = -1; // -1 = unknown
    RetKind ret_kind = RetKind::Unknown;
    CleanupKind cleanup = CleanupKind::Unknown;
    bool noreturn = false;

    bool is_empty() const noexcept {
        return reg_arg_mask == 0 && stack_bytes < 0 &&
               ret_kind == RetKind::Unknown &&
               cleanup == CleanupKind::Unknown && !noreturn;
    }

    bool operator==(const AbiSummary& other) const noexcept {
        return reg_arg_mask == other.reg_arg_mask &&
               stack_bytes == other.stack_bytes &&
               ret_kind == other.ret_kind &&
               cleanup == other.cleanup && noreturn == other.noreturn;
    }
    bool operator!=(const AbiSummary& other) const noexcept {
        return !(*this == other);
    }
    bool operator<(const AbiSummary& other) const noexcept {
        if (reg_arg_mask != other.reg_arg_mask) {
            return reg_arg_mask < other.reg_arg_mask;
        }
        if (stack_bytes != other.stack_bytes) {
            return stack_bytes < other.stack_bytes;
        }
        if (ret_kind != other.ret_kind) return ret_kind < other.ret_kind;
        if (cleanup != other.cleanup) return cleanup < other.cleanup;
        return noreturn < other.noreturn;
    }
};

enum class WarningKind : u8 {
    FnPtrArithmetic = 0,
    IndexedAccessUnknown,
    UnsupportedMemForm,
    MissingPromotedRegArg,
    AbiConflict,
    UnionOverflow,
    RoundLimitReached,
    StridedPtrLoop,
};

const char* warning_kind_name(WarningKind kind) noexcept;

struct DataflowWarning {
    guest_ea site_ea = 0;
    guest_ea func_ea = 0;
    WarningKind kind = WarningKind::FnPtrArithmetic;
    std::string detail;

    bool operator==(const DataflowWarning& other) const noexcept {
        return site_ea == other.site_ea && func_ea == other.func_ea &&
               kind == other.kind && detail == other.detail;
    }
};

enum class TypeKind : u8 {
    Bottom = 0,
    Unknown,
    Scalar,
    FnPtr,
    Ptr,
    Record,
    BoundedUnion,
};

const char* type_kind_name(TypeKind kind) noexcept;

struct Type;

struct FieldEntry {
    std::int32_t end_offset = 0;
    std::vector<Type> type_box;  // 0 or 1 element (avoids incomplete-type map)

    bool has_type() const noexcept { return !type_box.empty(); }
    const Type& type() const noexcept;
    Type& type() noexcept;
};

struct Type {
    TypeKind kind = TypeKind::Bottom;
    bool locked = false;

    // FnPtr payload
    AbiSummary abi;
    BoundedEaSet targets;

    // Ptr payload
    TypeId target_type = 0;
    std::int32_t offset = 0;

    // Record payload
    TypeId record_id = 0;
    std::map<std::int32_t, FieldEntry> fields;

    // BoundedUnion payload (flattened, deduplicated, size <= kMaxUnionMembers)
    std::vector<Type> union_members;

    static Type make_bottom(bool is_locked = false) {
        Type t;
        t.kind = TypeKind::Bottom;
        t.locked = is_locked;
        return t;
    }

    static Type make_unknown(bool is_locked = false) {
        Type t;
        t.kind = TypeKind::Unknown;
        t.locked = is_locked;
        return t;
    }

    static Type make_scalar(bool is_locked = false) {
        Type t;
        t.kind = TypeKind::Scalar;
        t.locked = is_locked;
        return t;
    }

    static Type make_fn_ptr(AbiSummary abi_in, BoundedEaSet targets_in = {},
                            bool is_locked = false) {
        Type t;
        t.kind = TypeKind::FnPtr;
        t.abi = abi_in;
        t.targets = std::move(targets_in);
        t.locked = is_locked;
        return t;
    }

    static Type make_ptr(TypeId target, std::int32_t off = 0,
                         bool is_locked = false) {
        Type t;
        t.kind = TypeKind::Ptr;
        t.target_type = target;
        t.offset = off;
        t.locked = is_locked;
        return t;
    }

    static Type make_record(TypeId id, bool is_locked = false) {
        Type t;
        t.kind = TypeKind::Record;
        t.record_id = id;
        t.locked = is_locked;
        return t;
    }

    void set_field(std::int32_t off, std::int32_t end_off, Type field_type);

    bool structural_equals(const Type& other) const noexcept;
    bool structural_less(const Type& other) const noexcept;
};

struct JoinContext {
    std::set<std::pair<TypeId, TypeId>> visited_records;
    std::size_t depth = 0;
    std::size_t max_depth = kMaxJoinDepth;
    guest_ea site_ea = 0;
    guest_ea func_ea = 0;
    std::vector<DataflowWarning>* warnings = nullptr;
};

// Monotone lattice join respecting locked overrides, cycle guard, and depth cap.
Type join_types(const Type& a, const Type& b, JoinContext& ctx);
Type join_types(const Type& a, const Type& b,
                std::vector<DataflowWarning>* warnings = nullptr,
                guest_ea site_ea = 0, guest_ea func_ea = 0);

// Applies an arithmetic/bitwise op to a value of type `t`.
// - FnPtr (or BoundedUnion containing FnPtr): emits fn_ptr_arithmetic and
//   conservatively degrades to Unknown (unless locked).
// - Ptr: preserves Ptr (offset tracking happens at transfer level).
// - Scalar / Bottom / Unknown: unchanged.
Type apply_arithmetic(const Type& t, guest_ea site_ea,
                      std::string_view op_name,
                      std::vector<DataflowWarning>& warnings,
                      guest_ea func_ea = 0);

// Monotone upward ABI register-argument mask promotion: caller_mask |= callee_mask.
// Returns true if caller_mask changed.
bool promote_abi_mask(u8& caller_mask, u8 callee_mask) noexcept;

// Clears a caller-saved register state unless it is marked locked.
void clear_if_unlocked(Type& slot) noexcept;

// Formats a single Type into a concise deterministic string for TSV output.
std::string format_type_summary(const Type& t);

}  // namespace age::engine::dataflow
