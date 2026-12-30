#include "dataflow/fn_dataflow.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <set>
#include <string>

#include "analysis/emit_util.h"
#include "analysis/ir.h"

namespace age::engine::dataflow {

namespace {

using codegen::BranchKind;
using codegen::Cfg;
using codegen::CfgBlock;
using codegen::DecodedInsn;
using codegen::Gpr32;
using codegen::MemOperand;
using codegen::Op;
using codegen::Operand;
using codegen::OperandKind;
using codegen::RegClass;

constexpr std::size_t kRegCount = 8;

bool is_gpr32(const Operand& op, u8* out = nullptr) noexcept {
    if (op.kind != OperandKind::Reg || op.reg.cls != RegClass::Gpr32 ||
        op.reg.index >= kRegCount) {
        return false;
    }
    if (out != nullptr) {
        *out = op.reg.index;
    }
    return true;
}

bool is_mem(const Operand& op) noexcept {
    return op.kind == OperandKind::Mem;
}

bool is_imm(const Operand& op, u32* out = nullptr) noexcept {
    if (op.kind != OperandKind::Imm) {
        return false;
    }
    if (out != nullptr) {
        *out = static_cast<u32>(op.imm & 0xFFFFFFFFu);
    }
    return true;
}

bool is_indexed_mem(const MemOperand& mem) noexcept {
    return mem.has_index && mem.index.cls == RegClass::Gpr32;
}

bool is_unsupported_seg_mem(const MemOperand& mem) noexcept {
    return mem.segment == codegen::SegOverride::Fs ||
           mem.segment == codegen::SegOverride::Gs;
}

bool is_unsupported_base_mem(const MemOperand& mem) noexcept {
    return mem.has_base && mem.base.cls != RegClass::Gpr32;
}

bool is_stack_slot(const MemOperand& mem) noexcept {
    return mem.has_base && mem.base.cls == RegClass::Gpr32 &&
           mem.base.index == static_cast<u8>(Gpr32::Ebp) && !mem.has_index &&
           mem.has_disp;
}

std::int32_t mem_disp(const MemOperand& mem) noexcept {
    return mem.has_disp ? static_cast<std::int32_t>(mem.disp) : 0;
}

bool reg_states_equal(const RegState& a, const RegState& b) noexcept {
    for (std::size_t i = 0; i < kRegCount; ++i) {
        if (!a[i].structural_equals(b[i]) || a[i].locked != b[i].locked) {
            return false;
        }
    }
    return true;
}

RegState join_reg_states(const RegState& a, const RegState& b,
                         std::vector<DataflowWarning>* warnings,
                         guest_ea site_ea, guest_ea func_ea) {
    RegState out;
    for (std::size_t i = 0; i < kRegCount; ++i) {
        out[i] = join_types(a[i], b[i], warnings, site_ea, func_ea);
    }
    return out;
}

TypeId alloc_record_id(TypeId& next_id) noexcept {
    const TypeId id = next_id++;
    return id;
}

void record_field(FnDataflowResult& result, TypeId record_id,
                  std::int32_t offset, const Type& field_type,
                  guest_ea site_ea, guest_ea func_ea) {
    if (record_id == 0) {
        return;
    }
    const auto key = std::make_pair(record_id, offset);
    auto it = result.record_fields.find(key);
    if (it == result.record_fields.end()) {
        result.record_fields[key] = field_type;
    } else {
        it->second = join_types(it->second, field_type, &result.warnings,
                                site_ea, func_ea);
    }
}

void add_warning_unique(std::vector<DataflowWarning>& warnings,
                        const DataflowWarning& w) {
    for (const auto& existing : warnings) {
        if (existing == w) {
            return;
        }
    }
    warnings.push_back(w);
}

Type classify_imm32(u32 imm, const FnDataflowInput& input,
                    FnDataflowResult& result, TypeId& next_id) {
    if (input.known_entries != nullptr &&
        input.known_entries->count(imm) != 0) {
        BoundedEaSet targets;
        targets.insert(imm);
        return Type::make_fn_ptr(AbiSummary{}, targets);
    }
    if (input.read_u32_at_va) {
        if (auto first_word = input.read_u32_at_va(imm)) {
            if (input.known_entries != nullptr &&
                input.known_entries->count(*first_word) != 0) {
                auto it = result.data_table_types.find(imm);
                TypeId tid = 0;
                if (it != result.data_table_types.end()) {
                    tid = it->second;
                } else {
                    tid = alloc_record_id(next_id);
                    result.data_table_types[imm] = tid;
                }
                BoundedEaSet targets;
                targets.insert(*first_word);
                record_field(result, tid, 0,
                             Type::make_fn_ptr(AbiSummary{}, targets), imm,
                             input.func_ea);
                return Type::make_ptr(tid, 0);
            }
        }
    }
    return Type::make_scalar();
}

// Lookup a field type in result.record_fields if present.
Type lookup_field(const FnDataflowResult& result, TypeId record_id,
                  std::int32_t offset) {
    if (record_id == 0) {
        return Type::make_unknown();
    }
    auto it = result.record_fields.find({record_id, offset});
    if (it != result.record_fields.end()) {
        return it->second;
    }
    return Type::make_unknown();
}

TypeId find_root(std::map<TypeId, TypeId>& parent, TypeId id) {
    if (id == 0) {
        return 0;
    }
    auto it = parent.find(id);
    if (it == parent.end() || it->second == id) {
        return id;
    }
    const TypeId root = find_root(parent, it->second);
    it->second = root;
    return root;
}

TypeId unify_records(FnDataflowResult& result,
                     std::map<TypeId, TypeId>& parent, TypeId a, TypeId b,
                     std::set<std::pair<TypeId, TypeId>>& visited,
                     guest_ea site_ea, guest_ea func_ea) {
    TypeId ra = find_root(parent, a);
    TypeId rb = find_root(parent, b);
    if (ra == 0) {
        return rb;
    }
    if (rb == 0) {
        return ra;
    }
    if (ra == rb) {
        return ra;
    }
    if (rb < ra) {
        std::swap(ra, rb);
    }
    if (!visited.insert({ra, rb}).second) {
        return ra;
    }
    parent[rb] = ra;

    std::vector<std::pair<std::int32_t, Type>> rb_fields;
    for (auto it = result.record_fields.begin();
         it != result.record_fields.end();) {
        if (it->first.first == rb) {
            rb_fields.emplace_back(it->first.second, it->second);
            it = result.record_fields.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [off, ft] : rb_fields) {
        const auto key = std::make_pair(ra, off);
        auto it = result.record_fields.find(key);
        if (it == result.record_fields.end()) {
            result.record_fields[key] = ft;
        } else if (it->second.kind == TypeKind::Ptr &&
                   ft.kind == TypeKind::Ptr &&
                   it->second.offset == ft.offset) {
            const TypeId merged = unify_records(
                result, parent, it->second.target_type, ft.target_type,
                visited, site_ea, func_ea);
            it->second.target_type = merged;
        } else {
            it->second = join_types(it->second, ft, &result.warnings, site_ea,
                                    func_ea);
        }
    }
    return ra;
}

void canonicalize_type(Type& t, std::map<TypeId, TypeId>& parent) {
    if (t.kind == TypeKind::Ptr) {
        t.target_type = find_root(parent, t.target_type);
    }
}

// Record a provenance edge for backward constraint propagation.
struct LoadSource {
    bool valid = false;
    u8 base_reg = 0;
    std::int32_t disp = 0;
    guest_ea insn_ea = 0;
};

struct RegConstraintState {
    RegState regs{};
    RegConstraintState() {
        for (Type& t : regs) {
            t = Type::make_bottom();
        }
    }
};

}  // namespace

FnDataflowResult analyze_function_dataflow(const FnDataflowInput& input) {
    FnDataflowResult result;
    if (input.cfg == nullptr || input.cfg->blocks.empty()) {
        result.inferred_entry_regs = input.entry_reg_types;
        return result;
    }

    const Cfg& cfg = *input.cfg;
    const guest_ea func_ea =
        input.func_ea != 0 ? input.func_ea : cfg.blocks[cfg.entry_block].begin;
    TypeId next_record_id =
        input.initial_record_id != 0 ? input.initial_record_id : 1;

    // Track per-block entry states and reachability.
    std::vector<RegState> block_in(cfg.blocks.size());
    std::vector<bool> block_seen(cfg.blocks.size(), false);
    for (std::size_t b = 0; b < cfg.blocks.size(); ++b) {
        for (Type& t : block_in[b]) {
            t = Type::make_bottom();
        }
    }

    block_in[cfg.entry_block] = input.entry_reg_types;
    block_seen[cfg.entry_block] = true;

    std::deque<std::size_t> worklist;
    worklist.push_back(cfg.entry_block);

    std::map<std::int32_t, Type> stack_slots;
    // Map indirect call_ea -> index in result.indirect_calls for idempotent update.
    std::map<guest_ea, std::size_t> call_index;
    // Track last load provenance per register for backward pass: insn_ea -> LoadSource.
    std::map<guest_ea, std::array<LoadSource, kRegCount>> reg_load_prov;
    std::array<LoadSource, kRegCount> entry_prov{};

    auto record_indirect_call = [&](guest_ea call_ea, const Type& target_type,
                                    std::int8_t base_reg,
                                    std::int32_t base_offset,
                                    const std::vector<DataflowWarning>& warns) {
        auto it = call_index.find(call_ea);
        if (it == call_index.end()) {
            IndirectCallSite site;
            site.call_ea = call_ea;
            site.target_type = target_type;
            site.base_reg = base_reg;
            site.base_offset = base_offset;
            site.warnings = warns;
            call_index[call_ea] = result.indirect_calls.size();
            result.indirect_calls.push_back(std::move(site));
        } else {
            IndirectCallSite& site = result.indirect_calls[it->second];
            site.target_type = join_types(site.target_type, target_type,
                                          &result.warnings, call_ea, func_ea);
            if (site.base_reg < 0 && base_reg >= 0) {
                site.base_reg = base_reg;
                site.base_offset = base_offset;
            }
            for (const auto& w : warns) {
                add_warning_unique(site.warnings, w);
            }
        }
    };

    std::size_t iterations = 0;
    while (!worklist.empty() && iterations < input.max_iterations) {
        ++iterations;
        const std::size_t b_idx = worklist.front();
        worklist.pop_front();
        const CfgBlock& block = cfg.blocks[b_idx];

        RegState state = block_in[b_idx];
        std::array<LoadSource, kRegCount> prov = entry_prov;

        for (const std::size_t insn_idx : block.insn_indices) {
            const DecodedInsn& insn = cfg.insns[insn_idx].insn;
            const u8 n = insn.operand_count;
            std::vector<DataflowWarning> insn_warnings;

            if (insn.op == Op::Mov && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                u8 src_reg = 0;
                u32 imm = 0;

                if (is_gpr32(dst, &dst_reg) && is_imm(src, &imm)) {
                    if (!state[dst_reg].locked) {
                        state[dst_reg] =
                            classify_imm32(imm, input, result, next_record_id);
                        prov[dst_reg] = LoadSource{};
                    }
                } else if (is_gpr32(dst, &dst_reg) && is_gpr32(src, &src_reg)) {
                    if (!state[dst_reg].locked) {
                        state[dst_reg] = state[src_reg];
                        prov[dst_reg] = prov[src_reg];
                    }
                } else if (is_gpr32(dst, &dst_reg) && is_mem(src)) {
                    const MemOperand& m = src.mem;
                    if (!state[dst_reg].locked) {
                        if (is_indexed_mem(m)) {
                            DataflowWarning w{
                                insn.ea,
                                func_ea,
                                WarningKind::IndexedAccessUnknown,
                                "indexed memory read in mov",
                            };
                            add_warning_unique(result.warnings, w);
                            insn_warnings.push_back(w);
                            state[dst_reg] = Type::make_unknown();
                            prov[dst_reg] = LoadSource{};
                        } else if (is_unsupported_seg_mem(m)) {
                            DataflowWarning w{
                                insn.ea,
                                func_ea,
                                WarningKind::UnsupportedMemForm,
                                "segment-override (fs/gs) memory read in mov",
                            };
                            add_warning_unique(result.warnings, w);
                            insn_warnings.push_back(w);
                            state[dst_reg] = Type::make_unknown();
                            prov[dst_reg] = LoadSource{};
                        } else if (is_unsupported_base_mem(m)) {
                            DataflowWarning w{
                                insn.ea,
                                func_ea,
                                WarningKind::UnsupportedMemForm,
                                "non-gpr32 base memory read in mov",
                            };
                            add_warning_unique(result.warnings, w);
                            insn_warnings.push_back(w);
                            state[dst_reg] = Type::make_unknown();
                            prov[dst_reg] = LoadSource{};
                        } else if (is_stack_slot(m)) {
                            const std::int32_t d = mem_disp(m);
                            auto it = stack_slots.find(d);
                            state[dst_reg] = (it != stack_slots.end())
                                                 ? it->second
                                                 : Type::make_unknown();
                            prov[dst_reg] = LoadSource{};
                        } else if (m.has_base &&
                                   m.base.cls == RegClass::Gpr32 &&
                                   m.base.index < kRegCount) {
                            const u8 base = m.base.index;
                            const std::int32_t d = mem_disp(m);
                            if (state[base].kind == TypeKind::Ptr) {
                                if (state[base].offset == kOffsetAny) {
                                    state[dst_reg] = Type::make_unknown();
                                } else {
                                    const std::int32_t off =
                                        state[base].offset + d;
                                    state[dst_reg] = lookup_field(
                                        result, state[base].target_type, off);
                                }
                            } else if (base != static_cast<u8>(Gpr32::Esp) &&
                                       base != static_cast<u8>(Gpr32::Ebp) &&
                                       (state[base].kind == TypeKind::Unknown ||
                                        state[base].kind == TypeKind::Bottom)) {
                                const TypeId rec_id =
                                    alloc_record_id(next_record_id);
                                state[base] = Type::make_ptr(rec_id, 0);
                                state[dst_reg] = Type::make_unknown();
                            } else {
                                state[dst_reg] = Type::make_unknown();
                            }
                            prov[dst_reg] = LoadSource{true, base, d, insn.ea};
                        } else {
                            state[dst_reg] = Type::make_unknown();
                            prov[dst_reg] = LoadSource{};
                        }
                    }
                } else if (is_mem(dst) && is_gpr32(src, &src_reg)) {
                    const MemOperand& m = dst.mem;
                    if (is_indexed_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::IndexedAccessUnknown,
                            "indexed memory write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_unsupported_seg_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "segment-override (fs/gs) memory write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_unsupported_base_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "non-gpr32 base memory write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_stack_slot(m)) {
                        const std::int32_t d = mem_disp(m);
                        auto it = stack_slots.find(d);
                        if (it == stack_slots.end()) {
                            stack_slots[d] = state[src_reg];
                        } else {
                            it->second = join_types(it->second, state[src_reg],
                                                    &result.warnings, insn.ea,
                                                    func_ea);
                        }
                    } else if (m.has_base && m.base.cls == RegClass::Gpr32 &&
                               m.base.index < kRegCount) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        if (state[base].kind == TypeKind::Ptr) {
                            if (state[base].offset != kOffsetAny) {
                                record_field(result, state[base].target_type,
                                             state[base].offset + d,
                                             state[src_reg], insn.ea, func_ea);
                            }
                        } else if (base != static_cast<u8>(Gpr32::Esp) &&
                                   base != static_cast<u8>(Gpr32::Ebp) &&
                                   (state[base].kind == TypeKind::Unknown ||
                                    state[base].kind == TypeKind::Bottom)) {
                            const TypeId rec_id =
                                alloc_record_id(next_record_id);
                            state[base] = Type::make_ptr(rec_id, 0);
                            record_field(result, rec_id, d, state[src_reg],
                                         insn.ea, func_ea);
                        }
                    }
                } else if (is_mem(dst) && is_imm(src, &imm)) {
                    const MemOperand& m = dst.mem;
                    const Type val_t =
                        classify_imm32(imm, input, result, next_record_id);
                    if (is_indexed_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::IndexedAccessUnknown,
                            "indexed memory imm write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_unsupported_seg_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "segment-override (fs/gs) memory imm write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_unsupported_base_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "non-gpr32 base memory imm write in mov",
                        };
                        add_warning_unique(result.warnings, w);
                    } else if (is_stack_slot(m)) {
                        const std::int32_t d = mem_disp(m);
                        auto it = stack_slots.find(d);
                        if (it == stack_slots.end()) {
                            stack_slots[d] = val_t;
                        } else {
                            it->second = join_types(it->second, val_t,
                                                    &result.warnings, insn.ea,
                                                    func_ea);
                        }
                    } else if (m.has_base && m.base.cls == RegClass::Gpr32 &&
                               m.base.index < kRegCount) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        if (state[base].kind == TypeKind::Ptr) {
                            if (state[base].offset != kOffsetAny) {
                                record_field(result, state[base].target_type,
                                             state[base].offset + d, val_t,
                                             insn.ea, func_ea);
                            }
                        } else if (base != static_cast<u8>(Gpr32::Esp) &&
                                   base != static_cast<u8>(Gpr32::Ebp) &&
                                   (state[base].kind == TypeKind::Unknown ||
                                    state[base].kind == TypeKind::Bottom)) {
                            const TypeId rec_id =
                                alloc_record_id(next_record_id);
                            state[base] = Type::make_ptr(rec_id, 0);
                            record_field(result, rec_id, d, val_t, insn.ea,
                                         func_ea);
                        }
                    }
                }
            } else if (insn.op == Op::Lea && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                if (is_gpr32(dst, &dst_reg) && is_mem(src) &&
                    !state[dst_reg].locked) {
                    const MemOperand& m = src.mem;
                    if (is_indexed_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::IndexedAccessUnknown,
                            "indexed address calculation in lea",
                        };
                        add_warning_unique(result.warnings, w);
                        state[dst_reg] = Type::make_unknown();
                    } else if (is_unsupported_seg_mem(m) ||
                               is_unsupported_base_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "unsupported address calculation in lea",
                        };
                        add_warning_unique(result.warnings, w);
                        state[dst_reg] = Type::make_unknown();
                    } else if (m.has_base && m.base.cls == RegClass::Gpr32 &&
                               m.base.index < kRegCount) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        if (state[base].kind == TypeKind::Ptr) {
                            const std::int32_t new_off =
                                (state[base].offset == kOffsetAny)
                                    ? kOffsetAny
                                    : (state[base].offset + d);
                            state[dst_reg] =
                                Type::make_ptr(state[base].target_type, new_off);
                        } else {
                            state[dst_reg] = Type::make_unknown();
                        }
                    } else {
                        state[dst_reg] = Type::make_unknown();
                    }
                    prov[dst_reg] = LoadSource{};
                }
            } else if ((insn.op == Op::Add || insn.op == Op::Sub) && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                u32 imm = 0;
                if (is_gpr32(dst, &dst_reg) && is_imm(src, &imm)) {
                    const std::int32_t signed_imm =
                        static_cast<std::int32_t>(imm);
                    const std::int32_t delta =
                        (insn.op == Op::Add) ? signed_imm : -signed_imm;
                    const char* op_name = (insn.op == Op::Add) ? "add" : "sub";
                    if (state[dst_reg].kind == TypeKind::FnPtr ||
                        state[dst_reg].kind == TypeKind::BoundedUnion) {
                        state[dst_reg] = apply_arithmetic(
                            state[dst_reg], insn.ea, op_name, result.warnings,
                            func_ea);
                    } else if (state[dst_reg].kind == TypeKind::Ptr &&
                               !state[dst_reg].locked) {
                        if (state[dst_reg].offset == kOffsetAny) {
                            DataflowWarning w{
                                insn.ea,
                                func_ea,
                                WarningKind::StridedPtrLoop,
                                std::string("op=") + op_name +
                                    " on strided ptr(T" +
                                    std::to_string(state[dst_reg].target_type) +
                                    "+any)",
                            };
                            add_warning_unique(result.warnings, w);
                        } else {
                            state[dst_reg].offset += delta;
                        }
                    }
                } else if (is_gpr32(dst, &dst_reg) &&
                           codegen::detail::is_zeroing_idiom(insn, dst, src)) {
                    if (!state[dst_reg].locked) {
                        state[dst_reg] = Type::make_scalar();
                        prov[dst_reg] = LoadSource{};
                    }
                }
            } else if (insn.op == Op::Xor && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                if (is_gpr32(dst, &dst_reg) &&
                    codegen::detail::is_zeroing_idiom(insn, dst, src)) {
                    if (!state[dst_reg].locked) {
                        state[dst_reg] = Type::make_scalar();
                        prov[dst_reg] = LoadSource{};
                    }
                }
            } else if (insn.op == Op::Call) {
                if (insn.branch == BranchKind::IndirectReg && n >= 1) {
                    u8 target_reg = 0;
                    if (is_gpr32(insn.operands[0], &target_reg)) {
                        const LoadSource& src_prov = prov[target_reg];
                        record_indirect_call(
                            insn.ea, state[target_reg],
                            src_prov.valid ? static_cast<std::int8_t>(
                                                 src_prov.base_reg)
                                           : static_cast<std::int8_t>(-1),
                            src_prov.valid ? src_prov.disp : 0, insn_warnings);
                    }
                } else if (insn.branch == BranchKind::IndirectMem && n >= 1 &&
                           is_mem(insn.operands[0])) {
                    const MemOperand& m = insn.operands[0].mem;
                    Type target_t = Type::make_unknown();
                    std::int8_t base_reg = -1;
                    std::int32_t disp = mem_disp(m);
                    if (is_indexed_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::IndexedAccessUnknown,
                            "indexed indirect call",
                        };
                        add_warning_unique(result.warnings, w);
                        insn_warnings.push_back(w);
                    } else if (is_unsupported_seg_mem(m) ||
                               is_unsupported_base_mem(m)) {
                        DataflowWarning w{
                            insn.ea,
                            func_ea,
                            WarningKind::UnsupportedMemForm,
                            "unsupported memory form in indirect call",
                        };
                        add_warning_unique(result.warnings, w);
                        insn_warnings.push_back(w);
                    } else if (m.has_base && m.base.cls == RegClass::Gpr32 &&
                               m.base.index < kRegCount) {
                        base_reg = static_cast<std::int8_t>(m.base.index);
                        if (state[m.base.index].kind == TypeKind::Ptr &&
                            state[m.base.index].offset != kOffsetAny) {
                            target_t = lookup_field(
                                result, state[m.base.index].target_type,
                                state[m.base.index].offset + disp);
                        }
                    }
                    record_indirect_call(insn.ea, target_t, base_reg, disp,
                                         insn_warnings);
                }

                // Clear unlocked caller-saved registers (eax, ecx, edx).
                clear_if_unlocked(state[static_cast<u8>(Gpr32::Eax)]);
                clear_if_unlocked(state[static_cast<u8>(Gpr32::Ecx)]);
                clear_if_unlocked(state[static_cast<u8>(Gpr32::Edx)]);
                prov[static_cast<u8>(Gpr32::Eax)] = LoadSource{};
                prov[static_cast<u8>(Gpr32::Ecx)] = LoadSource{};
                prov[static_cast<u8>(Gpr32::Edx)] = LoadSource{};
            }

            // Record per-instruction post-state (monotone join if revisited).
            auto st_it = result.insn_states.find(insn.ea);
            if (st_it == result.insn_states.end()) {
                result.insn_states[insn.ea] = state;
            } else {
                st_it->second = join_reg_states(st_it->second, state,
                                                &result.warnings, insn.ea,
                                                func_ea);
            }
            reg_load_prov[insn.ea] = prov;
        }

        for (const std::size_t succ : block.successors) {
            if (!block_seen[succ]) {
                block_seen[succ] = true;
                block_in[succ] = state;
                worklist.push_back(succ);
            } else {
                RegState joined = join_reg_states(block_in[succ], state,
                                                  &result.warnings, block.end,
                                                  func_ea);
                if (!reg_states_equal(joined, block_in[succ])) {
                    block_in[succ] = std::move(joined);
                    worklist.push_back(succ);
                }
            }
        }
    }

    if (!worklist.empty()) {
        result.converged = false;
        result.warnings.push_back(DataflowWarning{
            func_ea,
            func_ea,
            WarningKind::RoundLimitReached,
            "forward worklist hit iteration limit",
        });
    }

    // -----------------------------------------------------------------------
    // Simple monotone backward constraint pass.
    // Seeds from indirect call sites and propagates FnPtr / Ptr constraints
    // backward through mov/lea inside each block back toward entry registers.
    // -----------------------------------------------------------------------
    result.inferred_entry_regs = input.entry_reg_types;
    std::vector<RegConstraintState> block_req(cfg.blocks.size());
    std::map<TypeId, TypeId> uf_parent;

    // Process blocks in reverse index order for a quick monotone pass.
    for (std::size_t rev = cfg.blocks.size(); rev > 0; --rev) {
        const std::size_t b_idx = rev - 1;
        if (!block_seen[b_idx]) {
            continue;
        }
        const CfgBlock& block = cfg.blocks[b_idx];
        RegState req = block_req[b_idx].regs;

        // Join requirements from successors.
        for (const std::size_t succ : block.successors) {
            req = join_reg_states(req, block_req[succ].regs, &result.warnings,
                                  block.end, func_ea);
        }

        for (std::size_t i = block.insn_indices.size(); i > 0; --i) {
            const std::size_t insn_idx = block.insn_indices[i - 1];
            const DecodedInsn& insn = cfg.insns[insn_idx].insn;
            const u8 n = insn.operand_count;

            if (insn.op == Op::Call) {
                if (insn.branch == BranchKind::IndirectReg && n >= 1) {
                    u8 target_reg = 0;
                    if (is_gpr32(insn.operands[0], &target_reg)) {
                        req[target_reg] = join_types(
                            req[target_reg], Type::make_fn_ptr(AbiSummary{}),
                            &result.warnings, insn.ea, func_ea);
                        auto ci = call_index.find(insn.ea);
                        if (ci != call_index.end()) {
                            Type& t =
                                result.indirect_calls[ci->second].target_type;
                            if (!t.locked && (t.kind == TypeKind::Bottom ||
                                              t.kind == TypeKind::Unknown)) {
                                t = Type::make_fn_ptr(AbiSummary{});
                            } else {
                                t = join_types(t,
                                               Type::make_fn_ptr(AbiSummary{}),
                                               &result.warnings, insn.ea,
                                               func_ea);
                            }
                        }
                    }
                } else if (insn.branch == BranchKind::IndirectMem && n >= 1 &&
                           is_mem(insn.operands[0])) {
                    const MemOperand& m = insn.operands[0].mem;
                    if (!is_indexed_mem(m) && m.has_base &&
                        m.base.cls == RegClass::Gpr32 &&
                        m.base.index < kRegCount) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        TypeId rec_id = 0;
                        if (req[base].kind == TypeKind::Ptr) {
                            rec_id = req[base].target_type;
                        } else {
                            rec_id = alloc_record_id(next_record_id);
                            req[base] = join_types(req[base],
                                                   Type::make_ptr(rec_id, 0),
                                                   &result.warnings, insn.ea,
                                                   func_ea);
                        }
                        record_field(result, rec_id, d,
                                     Type::make_fn_ptr(AbiSummary{}), insn.ea,
                                     func_ea);
                    }
                }
            } else if (insn.op == Op::Mov && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                u8 src_reg = 0;
                if (is_gpr32(dst, &dst_reg) && is_gpr32(src, &src_reg)) {
                    if (req[dst_reg].kind != TypeKind::Bottom) {
                        req[src_reg] = join_types(req[src_reg], req[dst_reg],
                                                  &result.warnings, insn.ea,
                                                  func_ea);
                        req[dst_reg] = Type::make_bottom();
                    }
                } else if (is_gpr32(dst, &dst_reg) && is_mem(src)) {
                    const MemOperand& m = src.mem;
                    if (!is_indexed_mem(m) && !is_stack_slot(m) && m.has_base &&
                        m.base.cls == RegClass::Gpr32 &&
                        m.base.index < kRegCount &&
                        req[dst_reg].kind != TypeKind::Bottom &&
                        req[dst_reg].kind != TypeKind::Unknown) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        TypeId rec_id = 0;
                        if (req[base].kind == TypeKind::Ptr) {
                            rec_id = req[base].target_type;
                        } else {
                            rec_id = alloc_record_id(next_record_id);
                            req[base] = Type::make_ptr(rec_id, 0);
                        }
                        const Type existing = lookup_field(result, rec_id, d);
                        if (existing.kind == TypeKind::Ptr &&
                            req[dst_reg].kind == TypeKind::Ptr &&
                            existing.offset == req[dst_reg].offset) {
                            std::set<std::pair<TypeId, TypeId>> visited;
                            const TypeId merged = unify_records(
                                result, uf_parent, existing.target_type,
                                req[dst_reg].target_type, visited, insn.ea,
                                func_ea);
                            req[dst_reg].target_type = merged;
                            result.record_fields[{rec_id, d}] = req[dst_reg];
                        } else {
                            record_field(result, rec_id, d, req[dst_reg],
                                         insn.ea, func_ea);
                        }
                        // Also update the forward post-state for dst_reg if it
                        // was Unknown so callers inspecting insn_states see the
                        // inferred FnPtr/Ptr.
                        auto st_it = result.insn_states.find(insn.ea);
                        if (st_it != result.insn_states.end() &&
                            st_it->second[dst_reg].kind == TypeKind::Unknown) {
                            st_it->second[dst_reg] = req[dst_reg];
                        }
                        if (st_it != result.insn_states.end() &&
                            st_it->second[base].kind == TypeKind::Unknown) {
                            st_it->second[base] = req[base];
                        }
                        req[dst_reg] = Type::make_bottom();
                    }
                } else if (is_mem(dst)) {
                    const MemOperand& m = dst.mem;
                    if (!is_indexed_mem(m) && !is_stack_slot(m) && m.has_base &&
                        m.base.cls == RegClass::Gpr32 &&
                        m.base.index < kRegCount &&
                        m.base.index != static_cast<u8>(Gpr32::Esp) &&
                        m.base.index != static_cast<u8>(Gpr32::Ebp)) {
                        const u8 base = m.base.index;
                        auto st_it = result.insn_states.find(insn.ea);
                        if (st_it != result.insn_states.end() &&
                            st_it->second[base].kind == TypeKind::Ptr &&
                            req[base].kind != TypeKind::Ptr) {
                            req[base] = join_types(req[base],
                                                   st_it->second[base],
                                                   &result.warnings, insn.ea,
                                                   func_ea);
                        }
                    }
                }
            } else if (insn.op == Op::Lea && n >= 2) {
                const Operand& dst = insn.operands[0];
                const Operand& src = insn.operands[1];
                u8 dst_reg = 0;
                if (is_gpr32(dst, &dst_reg) && is_mem(src)) {
                    const MemOperand& m = src.mem;
                    if (!is_indexed_mem(m) && m.has_base &&
                        m.base.cls == RegClass::Gpr32 &&
                        m.base.index < kRegCount &&
                        req[dst_reg].kind == TypeKind::Ptr) {
                        const u8 base = m.base.index;
                        const std::int32_t d = mem_disp(m);
                        const std::int32_t base_off =
                            (req[dst_reg].offset == kOffsetAny)
                                ? kOffsetAny
                                : (req[dst_reg].offset - d);
                        req[base] = join_types(
                            req[base],
                            Type::make_ptr(req[dst_reg].target_type, base_off),
                            &result.warnings, insn.ea, func_ea);
                        req[dst_reg] = Type::make_bottom();
                    }
                }
            }
        }

        block_req[b_idx].regs = req;
    }

    // Merge backward entry constraints into inferred_entry_regs.
    const RegState& entry_req = block_req[cfg.entry_block].regs;
    for (std::size_t i = 0; i < kRegCount; ++i) {
        if (entry_req[i].kind != TypeKind::Bottom) {
            result.inferred_entry_regs[i] = join_types(
                result.inferred_entry_regs[i], entry_req[i], &result.warnings,
                func_ea, func_ea);
        }
    }

    // Canonicalize all record IDs through Union-Find roots.
    if (!uf_parent.empty()) {
        for (Type& t : result.inferred_entry_regs) {
            canonicalize_type(t, uf_parent);
        }
        for (auto& [ea, st] : result.insn_states) {
            for (Type& t : st) {
                canonicalize_type(t, uf_parent);
            }
        }
        for (auto& [key, ft] : result.record_fields) {
            canonicalize_type(ft, uf_parent);
        }
        for (IndirectCallSite& site : result.indirect_calls) {
            canonicalize_type(site.target_type, uf_parent);
        }
    }

    return result;
}

}  // namespace age::engine::dataflow
