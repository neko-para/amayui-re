// Synthetic guard for Stage 2 single-function CFG bidirectional type-dataflow.
#include <cstdio>
#include <initializer_list>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "analysis/cfg.h"
#include "analysis/ir.h"
#include "dataflow/fn_dataflow.h"

using namespace age::engine;
using namespace age::engine::codegen;
using namespace age::engine::dataflow;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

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

std::vector<u8> make_bytes(std::initializer_list<unsigned> raw) {
    std::vector<u8> out;
    out.reserve(raw.size());
    for (unsigned b : raw) out.push_back(static_cast<u8>(b));
    return out;
}

bool build_test_cfg(std::span<const u8> bytes, guest_ea base_ea, Cfg& cfg) {
    CfgDiagnosticForms forms;
    Diagnostic diag;
    if (!build_cfg(bytes, base_ea, &permissive_classify, forms, &cfg, &diag)) {
        std::fprintf(stderr, "build_cfg failed: %s\n", diag.reason.c_str());
        return false;
    }
    return true;
}

// 1. mov ecx, imm_table; mov eax, ecx; lea ecx, [eax+8]; ret
void test_lea_offset_propagation() {
    constexpr guest_ea kBase = 0x00401000u;
    constexpr guest_ea kTable = 0x00520000u;
    constexpr guest_ea kFn = 0x00410000u;
    // B9 00 00 52 00  mov ecx, 0x00520000
    // 89 C8           mov eax, ecx
    // 8D 48 08        lea ecx, [eax+8]
    // C3              ret
    const auto bytes = make_bytes({
        0xB9, 0x00, 0x00, 0x52, 0x00,
        0x89, 0xC8,
        0x8D, 0x48, 0x08,
        0xC3,
    });
    Cfg cfg;
    check(build_test_cfg(bytes, kBase, cfg), "lea test build_cfg");

    std::set<guest_ea> entries = {kFn};
    FnDataflowInput in;
    in.cfg = &cfg;
    in.known_entries = &entries;
    in.read_u32_at_va = [&](guest_ea va) -> std::optional<u32> {
        if (va == kTable) return kFn;
        return std::nullopt;
    };

    const FnDataflowResult res = analyze_function_dataflow(in);
    const auto it = res.insn_states.find(kBase + 7);  // after lea ecx, [eax+8]
    check(it != res.insn_states.end(), "lea post-state present");
    if (it != res.insn_states.end()) {
        const Type& ecx_t = it->second[static_cast<u8>(Gpr32::Ecx)];
        const Type& eax_t = it->second[static_cast<u8>(Gpr32::Eax)];
        check(eax_t.kind == TypeKind::Ptr && eax_t.offset == 0,
              "eax is Ptr(+0)");
        check(ecx_t.kind == TypeKind::Ptr && ecx_t.target_type == eax_t.target_type &&
                  ecx_t.offset == 8,
              "lea ecx, [eax+8] offsets Ptr by +8");
    }
}

// 2. mov [eax], imm_vtable; ret
void test_store_imm_vtable_field() {
    constexpr guest_ea kBase = 0x00402000u;
    constexpr guest_ea kVtable = 0x00520100u;
    constexpr guest_ea kFn = 0x00410100u;
    // C7 00 00 01 52 00  mov dword ptr [eax], 0x00520100
    // C3                 ret
    const auto bytes = make_bytes({
        0xC7, 0x00, 0x00, 0x01, 0x52, 0x00,
        0xC3,
    });
    Cfg cfg;
    check(build_test_cfg(bytes, kBase, cfg), "vtable store build_cfg");

    std::set<guest_ea> entries = {kFn};
    FnDataflowInput in;
    in.cfg = &cfg;
    in.entry_reg_types[static_cast<u8>(Gpr32::Eax)] = Type::make_ptr(10, 0);
    in.known_entries = &entries;
    in.read_u32_at_va = [&](guest_ea va) -> std::optional<u32> {
        if (va == kVtable) return kFn;
        return std::nullopt;
    };

    const FnDataflowResult res = analyze_function_dataflow(in);
    auto f = res.record_fields.find({10, 0});
    check(f != res.record_fields.end() && f->second.kind == TypeKind::Ptr,
          "mov [eax], imm_vtable records field (10, 0) as Ptr");
}

// 3. mov eax, [edi+0xAA514]; mov edx, [eax+0x04]; call edx; ret
void test_backward_indirect_call_constraint() {
    constexpr guest_ea kBase = 0x00403000u;
    // 8B 87 14 A5 0A 00  mov eax, [edi+0x000AA514]
    // 8B 50 04           mov edx, [eax+0x04]
    // FF D2              call edx
    // C3                 ret
    const auto bytes = make_bytes({
        0x8B, 0x87, 0x14, 0xA5, 0x0A, 0x00,
        0x8B, 0x50, 0x04,
        0xFF, 0xD2,
        0xC3,
    });
    Cfg cfg;
    check(build_test_cfg(bytes, kBase, cfg), "backward call build_cfg");

    FnDataflowInput in;
    in.cfg = &cfg;
    const FnDataflowResult res = analyze_function_dataflow(in);

    check(res.indirect_calls.size() == 1, "one indirect call recorded");
    if (!res.indirect_calls.empty()) {
        check(res.indirect_calls[0].target_type.kind == TypeKind::FnPtr,
              "indirect call edx inferred as FnPtr");
        check(res.indirect_calls[0].base_reg == static_cast<std::int8_t>(Gpr32::Eax) &&
                  res.indirect_calls[0].base_offset == 0x04,
              "indirect call tracks provenance [eax+0x04]");
    }
    const auto st_eax = res.insn_states.find(kBase + 6);  // after mov edx, [eax+4]
    check(st_eax != res.insn_states.end() &&
              st_eax->second[static_cast<u8>(Gpr32::Eax)].kind == TypeKind::Ptr,
          "eax inferred as Ptr from backward constraint");
    check(st_eax != res.insn_states.end() &&
              st_eax->second[static_cast<u8>(Gpr32::Edx)].kind == TypeKind::FnPtr,
          "edx inferred as FnPtr from backward constraint");
    const Type& edi_entry = res.inferred_entry_regs[static_cast<u8>(Gpr32::Edi)];
    check(edi_entry.kind == TypeKind::Ptr,
          "edi entry register inferred as Ptr via backward propagation");
}

// 4. mov edx, imm_fn; add edx, 4; ret -> fn_ptr_arithmetic warning & Unknown
void test_fn_ptr_arithmetic_degrades() {
    constexpr guest_ea kBase = 0x00404000u;
    constexpr guest_ea kFn = 0x00410200u;
    // BA 00 02 41 00  mov edx, 0x00410200
    // 83 C2 04        add edx, 4
    // C3              ret
    const auto bytes = make_bytes({
        0xBA, 0x00, 0x02, 0x41, 0x00,
        0x83, 0xC2, 0x04,
        0xC3,
    });
    Cfg cfg;
    check(build_test_cfg(bytes, kBase, cfg), "fn_ptr_arith build_cfg");

    std::set<guest_ea> entries = {kFn};
    FnDataflowInput in;
    in.cfg = &cfg;
    in.known_entries = &entries;
    const FnDataflowResult res = analyze_function_dataflow(in);

    bool saw_warn = false;
    for (const auto& w : res.warnings) {
        if (w.kind == WarningKind::FnPtrArithmetic) saw_warn = true;
    }
    check(saw_warn, "add on FnPtr emits fn_ptr_arithmetic warning");
    const auto st = res.insn_states.find(kBase + 5);  // after add edx, 4
    check(st != res.insn_states.end() &&
              st->second[static_cast<u8>(Gpr32::Edx)].kind == TypeKind::Unknown,
          "add on FnPtr degrades edx to Unknown");
}

// 5. mov edx, [eax+ecx*4]; ret -> indexed_access_unknown & Unknown
void test_indexed_access_unknown() {
    constexpr guest_ea kBase = 0x00405000u;
    // 8B 14 88  mov edx, [eax+ecx*4]
    // C3        ret
    const auto bytes = make_bytes({
        0x8B, 0x14, 0x88,
        0xC3,
    });
    Cfg cfg;
    check(build_test_cfg(bytes, kBase, cfg), "indexed access build_cfg");

    FnDataflowInput in;
    in.cfg = &cfg;
    in.entry_reg_types[static_cast<u8>(Gpr32::Eax)] = Type::make_ptr(20, 0);
    const FnDataflowResult res = analyze_function_dataflow(in);

    bool saw_warn = false;
    for (const auto& w : res.warnings) {
        if (w.kind == WarningKind::IndexedAccessUnknown) saw_warn = true;
    }
    check(saw_warn, "indexed mem read emits indexed_access_unknown warning");
    const auto st = res.insn_states.find(kBase);
    check(st != res.insn_states.end() &&
              st->second[static_cast<u8>(Gpr32::Edx)].kind == TypeKind::Unknown,
          "indexed mem read yields Unknown");
}

}  // namespace

int main() {
    test_lea_offset_propagation();
    test_store_imm_vtable_field();
    test_backward_indirect_call_constraint();
    test_fn_ptr_arithmetic_degrades();
    test_indexed_access_unknown();
    if (g_failures != 0) {
        std::fprintf(stderr, "dataflow_cfg_guard: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("dataflow_cfg_guard: all tests passed\n");
    return 0;
}
