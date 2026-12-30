// Probe driver for Stage 2 CFG bidirectional type-dataflow on real AGE.EXE
// sample functions (0x00402910 and 0x00405730).
#include <cstdio>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "analysis/cfg.h"
#include "analysis/emit_util.h"
#include "core/text_util.h"
#include "dataflow/fn_dataflow.h"
#include "loader/pe_image.h"

using namespace age::engine;
using namespace age::engine::codegen;
using namespace age::engine::dataflow;
using namespace age::engine::loader;

namespace {

ClassifyResult permissive_classify(const DecodedInsn& insn, std::string,
                                   std::optional<guest_ea>) {
    ClassifyResult r;
    InsnFacts f;
    f.role = InsnRole::Direct;
    if (insn.op == Op::Ret) {
        f.role = InsnRole::Structural;
        f.structure = StructuralKind::Ret;
    }
    r.facts = f;
    return r;
}

bool read_bytes_at_va(const PeImage& pe, guest_ea va, std::size_t size,
                      std::vector<u8>& out) {
    if (va < pe.image_base) return false;
    const u32 rva = va - pe.image_base;
    u32 foff = 0;
    if (!pe.rva_to_file_offset(rva, &foff)) return false;
    if (static_cast<std::size_t>(foff) + size > pe.bytes.size()) return false;
    out.assign(pe.bytes.begin() + foff, pe.bytes.begin() + foff + size);
    return true;
}

std::optional<u32> read_u32_pe(const PeImage& pe, guest_ea va) {
    if (va < pe.image_base) return std::nullopt;
    const u32 rva = va - pe.image_base;
    u32 foff = 0;
    if (!pe.rva_to_file_offset(rva, &foff)) return std::nullopt;
    if (static_cast<std::size_t>(foff) + 4 > pe.bytes.size()) return std::nullopt;
    return util::read_u32_le(pe.bytes.data() + foff);
}

std::set<guest_ea> load_known_entries(const char* tsv_path) {
    std::set<guest_ea> entries;
    std::string text;
    std::string err;
    if (!util::read_file_text(tsv_path, text, err)) {
        std::fprintf(stderr, "WARN: failed to read %s: %s\n", tsv_path,
                     err.c_str());
        return entries;
    }
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string_view line(text.data() + pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) continue;
        const auto cols = util::split_tabs(line);
        if (cols.empty()) continue;
        u32 ea = 0;
        if (util::parse_hex_u32(cols[0], ea)) {
            entries.insert(ea);
        }
    }
    return entries;
}

void probe_function(const PeImage& pe, const std::set<guest_ea>& known_entries,
                    const char* label, guest_ea begin_ea, guest_ea end_ea,
                    const RegState& entry_regs) {
    std::printf("=== %s (0x%08X..0x%08X) ===\n", label, begin_ea, end_ea);
    std::vector<u8> code;
    if (!read_bytes_at_va(pe, begin_ea, end_ea - begin_ea, code)) {
        std::printf("  ERROR: failed to read bytes from PE\n");
        return;
    }

    Cfg cfg;
    CfgDiagnosticForms forms;
    Diagnostic diag;
    if (!build_cfg(code, begin_ea, &permissive_classify, forms, &cfg, &diag)) {
        std::printf("  ERROR: build_cfg failed at 0x%08X: %s\n",
                    diag.insn_ea.value_or(0), diag.reason.c_str());
        return;
    }
    std::printf("  blocks=%zu insns=%zu\n", cfg.blocks.size(), cfg.insns.size());

    FnDataflowInput in;
    in.cfg = &cfg;
    in.func_ea = begin_ea;
    in.entry_reg_types = entry_regs;
    in.known_entries = &known_entries;
    in.read_u32_at_va = [&pe](guest_ea va) { return read_u32_pe(pe, va); };

    const FnDataflowResult res = analyze_function_dataflow(in);

    std::printf("  inferred_entry_regs:\n");
    for (u8 r = 0; r < 8; ++r) {
        if (res.inferred_entry_regs[r].kind != TypeKind::Bottom) {
            std::printf("    %s: %s\n", detail::gpr32_name_lower(r),
                        format_type_summary(res.inferred_entry_regs[r]).c_str());
        }
    }

    std::printf("  insn_states:\n");
    for (const auto& [ea, st] : res.insn_states) {
        std::string line;
        for (u8 r = 0; r < 8; ++r) {
            if (st[r].kind == TypeKind::Bottom ||
                st[r].kind == TypeKind::Unknown) {
                continue;
            }
            if (!line.empty()) line += " ";
            line += detail::gpr32_name_lower(r);
            line += "=";
            line += format_type_summary(st[r]);
        }
        if (!line.empty()) {
            std::printf("    0x%08X: %s\n", ea, line.c_str());
        }
    }

    std::printf("  record_fields (%zu):\n", res.record_fields.size());
    for (const auto& [key, t] : res.record_fields) {
        std::printf("    T%u+0x%X: %s\n", static_cast<unsigned>(key.first),
                    static_cast<unsigned>(key.second),
                    format_type_summary(t).c_str());
    }

    std::printf("  indirect_calls (%zu):\n", res.indirect_calls.size());
    for (const auto& c : res.indirect_calls) {
        const char* base =
            c.base_reg >= 0
                ? detail::gpr32_name_lower(static_cast<u8>(c.base_reg))
                : "-";
        std::printf("    0x%08X: target=%s base=%s+0x%X warns=%zu\n", c.call_ea,
                    format_type_summary(c.target_type).c_str(), base,
                    static_cast<unsigned>(c.base_offset), c.warnings.size());
    }

    std::printf("  warnings (%zu):\n", res.warnings.size());
    for (const auto& w : res.warnings) {
        std::printf("    0x%08X [%s] %s\n", w.site_ea,
                    warning_kind_name(w.kind), w.detail.c_str());
    }
    std::printf("\n");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <AGE.EXE path>\n", argv[0]);
        return 1;
    }
    PeImage pe;
    std::string err;
    if (!load_pe_file(argv[1], pe, &err)) {
        std::fprintf(stderr, "Failed to load PE: %s\n", err.c_str());
        return 1;
    }

    const std::set<guest_ea> known_entries =
        load_known_entries("apps/age-engine/abi/entries-v2.tsv");
    std::printf("Loaded %zu known entries from apps/age-engine/abi/entries-v2.tsv\n\n",
                known_entries.size());

    RegState empty{};
    for (Type& t : empty) t = Type::make_bottom();

    RegState ecx_this = empty;
    ecx_this[static_cast<u8>(Gpr32::Ecx)] = Type::make_ptr(1, 0);

    probe_function(pe, known_entries, "fn_00402910", 0x00402910u, 0x00402970u,
                   ecx_this);
    probe_function(pe, known_entries, "fn_00405730", 0x00405730u, 0x004057B0u,
                   empty);
    return 0;
}
