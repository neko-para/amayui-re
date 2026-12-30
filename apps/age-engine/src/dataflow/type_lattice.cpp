#include "dataflow/type_lattice.h"

#include <algorithm>
#include <cstdio>

#include "analysis/emit_util.h"
#include "core/text_util.h"

namespace age::engine::dataflow {

namespace {

Type make_bounded_union(std::vector<Type> candidates, JoinContext& ctx) {
    // Flatten any nested BoundedUnion and discard Bottom elements.
    std::vector<Type> flat;
    for (const Type& c : candidates) {
        if (c.kind == TypeKind::Bottom) {
            continue;
        }
        if (c.kind == TypeKind::Unknown) {
            return Type::make_unknown();
        }
        if (c.kind == TypeKind::BoundedUnion) {
            for (const Type& m : c.union_members) {
                if (m.kind == TypeKind::Unknown) {
                    return Type::make_unknown();
                }
                if (m.kind != TypeKind::Bottom) {
                    flat.push_back(m);
                }
            }
        } else {
            flat.push_back(c);
        }
    }

    if (flat.empty()) {
        return Type::make_bottom();
    }

    // Deterministic sort + deduplicate.
    std::sort(flat.begin(), flat.end(), [](const Type& a, const Type& b) {
        return a.structural_less(b);
    });
    flat.erase(std::unique(flat.begin(), flat.end(),
                           [](const Type& a, const Type& b) {
                               return a.structural_equals(b);
                           }),
               flat.end());

    if (flat.size() == 1) {
        return flat.front();
    }
    if (flat.size() > kMaxUnionMembers) {
        if (ctx.warnings != nullptr) {
            ctx.warnings->push_back(DataflowWarning{
                ctx.site_ea,
                ctx.func_ea,
                WarningKind::UnionOverflow,
                "union size " + std::to_string(flat.size()) +
                    " exceeds limit " + std::to_string(kMaxUnionMembers),
            });
        }
        return Type::make_unknown();
    }

    Type out;
    out.kind = TypeKind::BoundedUnion;
    out.union_members = std::move(flat);
    return out;
}

bool abi_compatible(const AbiSummary& a, const AbiSummary& b) noexcept {
    return a.is_empty() || b.is_empty() || a == b;
}

bool contains_fn_ptr(const Type& t) noexcept {
    if (t.kind == TypeKind::FnPtr) {
        return true;
    }
    if (t.kind == TypeKind::BoundedUnion) {
        for (const Type& m : t.union_members) {
            if (m.kind == TypeKind::FnPtr) {
                return true;
            }
        }
    }
    return false;
}

}  // namespace

const char* warning_kind_name(WarningKind kind) noexcept {
    switch (kind) {
        case WarningKind::FnPtrArithmetic:
            return "fn_ptr_arithmetic";
        case WarningKind::IndexedAccessUnknown:
            return "indexed_access_unknown";
        case WarningKind::UnsupportedMemForm:
            return "unsupported_mem_form";
        case WarningKind::MissingPromotedRegArg:
            return "missing_promoted_reg_arg";
        case WarningKind::AbiConflict:
            return "abi_conflict";
        case WarningKind::UnionOverflow:
            return "union_overflow";
        case WarningKind::RoundLimitReached:
            return "round_limit_reached";
        case WarningKind::StridedPtrLoop:
            return "strided_ptr_loop";
    }
    return "unknown";
}

const char* type_kind_name(TypeKind kind) noexcept {
    switch (kind) {
        case TypeKind::Bottom:
            return "bottom";
        case TypeKind::Unknown:
            return "unknown";
        case TypeKind::Scalar:
            return "scalar";
        case TypeKind::FnPtr:
            return "fn_ptr";
        case TypeKind::Ptr:
            return "ptr";
        case TypeKind::Record:
            return "record";
        case TypeKind::BoundedUnion:
            return "union";
    }
    return "unknown";
}

const Type& FieldEntry::type() const noexcept {
    return type_box.front();
}

Type& FieldEntry::type() noexcept {
    return type_box.front();
}

void Type::set_field(std::int32_t off, std::int32_t end_off, Type field_type) {
    FieldEntry entry;
    entry.end_offset = end_off;
    entry.type_box.push_back(std::move(field_type));
    fields[off] = std::move(entry);
}

bool Type::structural_equals(const Type& other) const noexcept {
    if (kind != other.kind) {
        return false;
    }
    switch (kind) {
        case TypeKind::Bottom:
        case TypeKind::Unknown:
        case TypeKind::Scalar:
            return true;
        case TypeKind::FnPtr:
            return abi == other.abi && targets == other.targets;
        case TypeKind::Ptr:
            return target_type == other.target_type && offset == other.offset;
        case TypeKind::Record:
            if (record_id != other.record_id ||
                fields.size() != other.fields.size()) {
                return false;
            }
            for (const auto& [off, fe] : fields) {
                auto it = other.fields.find(off);
                if (it == other.fields.end() ||
                    fe.end_offset != it->second.end_offset ||
                    fe.has_type() != it->second.has_type()) {
                    return false;
                }
                if (fe.has_type() &&
                    !fe.type().structural_equals(it->second.type())) {
                    return false;
                }
            }
            return true;
        case TypeKind::BoundedUnion:
            if (union_members.size() != other.union_members.size()) {
                return false;
            }
            for (std::size_t i = 0; i < union_members.size(); ++i) {
                if (!union_members[i].structural_equals(
                        other.union_members[i])) {
                    return false;
                }
            }
            return true;
    }
    return false;
}

bool Type::structural_less(const Type& other) const noexcept {
    if (kind != other.kind) {
        return static_cast<u8>(kind) < static_cast<u8>(other.kind);
    }
    switch (kind) {
        case TypeKind::Bottom:
        case TypeKind::Unknown:
        case TypeKind::Scalar:
            return false;
        case TypeKind::FnPtr:
            if (abi != other.abi) return abi < other.abi;
            return targets < other.targets;
        case TypeKind::Ptr:
            if (target_type != other.target_type) {
                return target_type < other.target_type;
            }
            return offset < other.offset;
        case TypeKind::Record:
            if (record_id != other.record_id) {
                return record_id < other.record_id;
            }
            return fields.size() < other.fields.size();
        case TypeKind::BoundedUnion:
            if (union_members.size() != other.union_members.size()) {
                return union_members.size() < other.union_members.size();
            }
            for (std::size_t i = 0; i < union_members.size(); ++i) {
                if (union_members[i].structural_less(other.union_members[i])) {
                    return true;
                }
                if (other.union_members[i].structural_less(union_members[i])) {
                    return false;
                }
            }
            return false;
    }
    return false;
}

Type join_types(const Type& a, const Type& b, JoinContext& ctx) {
    // Manual locked overrides always win.
    if (a.locked) {
        return a;
    }
    if (b.locked) {
        return b;
    }

    if (a.kind == TypeKind::Bottom) {
        return b;
    }
    if (b.kind == TypeKind::Bottom) {
        return a;
    }
    if (a.kind == TypeKind::Unknown || b.kind == TypeKind::Unknown) {
        return Type::make_unknown();
    }

    if (ctx.depth >= ctx.max_depth) {
        return Type::make_unknown();
    }

    if (a.kind == TypeKind::Scalar && b.kind == TypeKind::Scalar) {
        return Type::make_scalar();
    }

    if (a.kind == TypeKind::FnPtr && b.kind == TypeKind::FnPtr) {
        const BoundedEaSet merged_targets = BoundedEaSet::merge(a.targets, b.targets);
        if (abi_compatible(a.abi, b.abi)) {
            AbiSummary chosen = a.abi.is_empty() ? b.abi : a.abi;
            return Type::make_fn_ptr(chosen, merged_targets);
        }
        if (ctx.warnings != nullptr) {
            ctx.warnings->push_back(DataflowWarning{
                ctx.site_ea,
                ctx.func_ea,
                WarningKind::AbiConflict,
                "incompatible FnPtr ABIs joined",
            });
        }
        return make_bounded_union({a, b}, ctx);
    }

    if (a.kind == TypeKind::Ptr && b.kind == TypeKind::Ptr) {
        if (a.target_type == b.target_type) {
            if (a.offset == b.offset) {
                return a;
            }
            if (ctx.warnings != nullptr) {
                ctx.warnings->push_back(DataflowWarning{
                    ctx.site_ea,
                    ctx.func_ea,
                    WarningKind::StridedPtrLoop,
                    "widened ptr(T" + std::to_string(a.target_type) +
                        ") offset to any",
                });
            }
            return Type::make_ptr(a.target_type, kOffsetAny);
        }
        return make_bounded_union({a, b}, ctx);
    }

    if (a.kind == TypeKind::Record && b.kind == TypeKind::Record) {
        if (a.record_id != b.record_id) {
            return make_bounded_union({a, b}, ctx);
        }
        const auto pair_key = std::make_pair(a.record_id, b.record_id);
        if (ctx.visited_records.count(pair_key) != 0) {
            return Type::make_record(a.record_id);
        }
        ctx.visited_records.insert(pair_key);
        ++ctx.depth;

        Type out = Type::make_record(a.record_id);
        std::set<std::int32_t> offsets;
        for (const auto& [off, _] : a.fields) {
            offsets.insert(off);
        }
        for (const auto& [off, _] : b.fields) {
            offsets.insert(off);
        }
        for (const std::int32_t off : offsets) {
            const auto ita = a.fields.find(off);
            const auto itb = b.fields.find(off);
            if (ita != a.fields.end() && itb == b.fields.end()) {
                out.fields[off] = ita->second;
            } else if (ita == a.fields.end() && itb != b.fields.end()) {
                out.fields[off] = itb->second;
            } else {
                const Type fa = ita->second.has_type() ? ita->second.type()
                                                       : Type::make_bottom();
                const Type fb = itb->second.has_type() ? itb->second.type()
                                                       : Type::make_bottom();
                const std::int32_t end_off =
                    std::max(ita->second.end_offset, itb->second.end_offset);
                out.set_field(off, end_off, join_types(fa, fb, ctx));
            }
        }

        --ctx.depth;
        ctx.visited_records.erase(pair_key);
        return out;
    }

    return make_bounded_union({a, b}, ctx);
}

Type join_types(const Type& a, const Type& b,
                std::vector<DataflowWarning>* warnings, guest_ea site_ea,
                guest_ea func_ea) {
    JoinContext ctx;
    ctx.site_ea = site_ea;
    ctx.func_ea = func_ea;
    ctx.warnings = warnings;
    return join_types(a, b, ctx);
}

Type apply_arithmetic(const Type& t, guest_ea site_ea,
                      std::string_view op_name,
                      std::vector<DataflowWarning>& warnings,
                      guest_ea func_ea) {
    if (t.locked) {
        return t;
    }
    if (contains_fn_ptr(t)) {
        warnings.push_back(DataflowWarning{
            site_ea,
            func_ea,
            WarningKind::FnPtrArithmetic,
            std::string("op=") + util::sanitize_tsv_field(op_name) +
                " applied to " + format_type_summary(t),
        });
        return Type::make_unknown();
    }
    return t;
}

bool promote_abi_mask(u8& caller_mask, u8 callee_mask) noexcept {
    const u8 next = static_cast<u8>(caller_mask | callee_mask);
    if (next == caller_mask) {
        return false;
    }
    caller_mask = next;
    return true;
}

void clear_if_unlocked(Type& slot) noexcept {
    if (!slot.locked) {
        slot = Type::make_unknown();
    }
}

std::string format_type_summary(const Type& t) {
    switch (t.kind) {
        case TypeKind::Bottom:
            return "bottom";
        case TypeKind::Unknown:
            return "unknown";
        case TypeKind::Scalar:
            return "scalar";
        case TypeKind::FnPtr: {
            if (t.targets.overflow) {
                return "fn_ptr(overflow)";
            }
            if (t.targets.eas.empty()) {
                return "fn_ptr()";
            }
            std::vector<guest_ea> list(t.targets.eas.begin(),
                                       t.targets.eas.end());
            return "fn_ptr(" + codegen::detail::format_ea_list(list) + ")";
        }
        case TypeKind::Ptr: {
            char buf[64];
            if (t.offset == kOffsetAny) {
                std::snprintf(buf, sizeof(buf), "ptr(T%u+any)",
                              static_cast<unsigned>(t.target_type));
            } else {
                std::snprintf(buf, sizeof(buf), "ptr(T%u+%d)",
                              static_cast<unsigned>(t.target_type),
                              static_cast<int>(t.offset));
            }
            return buf;
        }
        case TypeKind::Record: {
            char buf[48];
            std::snprintf(buf, sizeof(buf), "record(T%u)",
                          static_cast<unsigned>(t.record_id));
            return buf;
        }
        case TypeKind::BoundedUnion: {
            std::string out = "union(";
            for (std::size_t i = 0; i < t.union_members.size(); ++i) {
                if (i != 0) out.push_back('|');
                out += format_type_summary(t.union_members[i]);
            }
            out.push_back(')');
            return out;
        }
    }
    return "unknown";
}

}  // namespace age::engine::dataflow
