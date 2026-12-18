// Module 03/02 V3 CFG facts + ABI inference probe.
//
// Uses the real 0x401000 compare body as an embedded V3 closed-shape fixture
// (expected facts are derived from the x86 semantics / V3 closed table, not
// from the old emulator/AOT or an old .lst). No game/saves/corpus input is
// read here; the real generator reads the PE and verifies the bytes.
#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/function_table.h"
#include "codegen/abi_facts.h"
#include "codegen/classify.h"
#include "codegen/decode.h"
#include "codegen/ir.h"

namespace {

using age::engine::Diagnostic;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::AbiClass;
using age::engine::abi::ArgAreaMode;
using age::engine::abi::CleanupOwner;
using age::engine::abi::CodeRange;
using age::engine::abi::FunctionTable;
using age::engine::abi::GuestAbi;
using age::engine::abi::kUnknownAbi;
using age::engine::abi::Location;
using age::engine::abi::RangeRole;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::abi::RetKind;
using age::engine::codegen::AbiFacts;
using age::engine::codegen::AbiFactsScope;
using age::engine::codegen::Cond;
using age::engine::codegen::kFlagCf;
using age::engine::codegen::kFlagZf;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr guest_ea kEa = 0x00401000u;

// Valid V3 SAR-ZF fixture: cmp eax,ecx; sar eax,31; jz zero; ...; two
// returns. SAR count 31 writes CF+ZF; the following jz must see SAR's ZF.
const std::array<u8, 36> kSarBody = {
    0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x10,
    0x56, 0x57, 0x39, 0xC8, 0xC1, 0xF8, 0x1F, 0x74, 0x09, 0xB8, 0x01, 0x00,
    0x00, 0x00, 0x5F, 0x5E, 0x5D, 0xC3, 0x31, 0xC0, 0x5F, 0x5E, 0x5D, 0xC3,
};

const std::array<u8, 118> kTargetBody = {
    0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x0C, 0x8B, 0x55, 0x08, 0x56, 0x8B, 0x75,
    0x10, 0x57, 0x83, 0xFE, 0x04, 0x72, 0x14, 0x8B, 0x02, 0x3B, 0x01, 0x75,
    0x12, 0x83, 0xEE, 0x04, 0x83, 0xC1, 0x04, 0x83, 0xC2, 0x04, 0x83, 0xFE,
    0x04, 0x73, 0xEC, 0x85, 0xF6, 0x74, 0x45, 0x0F, 0xB6, 0x02, 0x0F, 0xB6,
    0x39, 0x2B, 0xC7, 0x75, 0x31, 0x83, 0xFE, 0x01, 0x76, 0x36, 0x0F, 0xB6,
    0x42, 0x01, 0x0F, 0xB6, 0x79, 0x01, 0x2B, 0xC7, 0x75, 0x20, 0x83, 0xFE,
    0x02, 0x76, 0x25, 0x0F, 0xB6, 0x42, 0x02, 0x0F, 0xB6, 0x79, 0x02, 0x2B,
    0xC7, 0x75, 0x0F, 0x83, 0xFE, 0x03, 0x76, 0x14, 0x0F, 0xB6, 0x42, 0x03,
    0x0F, 0xB6, 0x49, 0x03, 0x2B, 0xC1, 0xC1, 0xF8, 0x1F, 0x5F, 0x83, 0xC8,
    0x01, 0x5E, 0x5D, 0xC3, 0x5F, 0x33, 0xC0, 0x5E, 0x5D, 0xC3,
};

template <std::size_t N>
std::span<const u8> span_of(const std::array<u8, N>& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

std::span<const u8> span_of(const std::vector<u8>& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

bool analyze(std::span<const u8> bytes, guest_ea ea, AbiFacts* facts,
             Diagnostic* diagnostic) {
    return age::engine::codegen::analyze_v3_cfg_facts(bytes, ea, ea, facts,
                                                      diagnostic);
}

bool infer(const AbiFacts& facts, guest_ea ea, GuestAbi* abi,
           Diagnostic* diagnostic) {
    return age::engine::abi::infer_v3_cfg_abi_from_facts(facts, ea, abi,
                                                         diagnostic);
}

void expect_diag(const Diagnostic& diagnostic, const char* code,
                 const char* form) {
    CHECK(diagnostic.code == code);
    if (form != nullptr) {
        CHECK(diagnostic.form.has_value());
        CHECK(diagnostic.form.value() == form);
        if (!diagnostic.form.has_value() || diagnostic.form.value() != form) {
            std::fprintf(stderr, "  diagnostic code=%s form=%s reason=%s\n",
                         diagnostic.code.c_str(),
                         diagnostic.form.has_value()
                             ? diagnostic.form->c_str()
                             : "<none>",
                         diagnostic.reason.c_str());
        }
    }
    CHECK(diagnostic.phase == "analyze");
    CHECK(diagnostic.severity == "error");
}

}  // namespace

int main() {
    Diagnostic diagnostic;
    AbiFacts facts;

    // Positive: the real compare body satisfies the V3 closed CFG shape.
    CHECK(analyze(span_of(kTargetBody), kEa, &facts, &diagnostic));
    CHECK(facts.scope == AbiFactsScope::V3CfgLeaf);
    CHECK(facts.frame_unknown == false);
    CHECK(facts.stack_base_model ==
          age::engine::codegen::StackBaseModel::EbpFrame);
    CHECK(facts.entry_live_in.mask() == 0);
    CHECK(facts.exit_writes ==
          (RegSet::of(Reg::EAX).with(Reg::ECX).with(Reg::EDX)));
    CHECK(!facts.exit_writes.contains(Reg::ESI));
    CHECK(!facts.exit_writes.contains(Reg::EDI));
    CHECK(facts.stack_arg_reads.size() == 3);
    if (facts.stack_arg_reads.size() == 3) {
        CHECK(facts.stack_arg_reads[0].ebp_disp == 12);
        CHECK(facts.stack_arg_reads[1].ebp_disp == 8);
        CHECK(facts.stack_arg_reads[2].ebp_disp == 16);
        for (const auto& read : facts.stack_arg_reads) {
            CHECK(read.ebp_relative);
            CHECK(read.width_bits == 32);
            CHECK(!read.written_before_read);
            CHECK(!read.byval_copy);
            CHECK(!read.object_field);
        }
    }
    CHECK(facts.normal_returns.size() == 2);
    CHECK(facts.normal_returns[0].ea == 0x0040106Fu);
    CHECK(facts.normal_returns[1].ea == 0x00401075u);
    CHECK(facts.normal_returns[0].ret_imm_bytes == 0);
    CHECK(facts.normal_returns[1].ret_imm_bytes == 0);
    CHECK(facts.saved_restored.size() == 2);
    CHECK(facts.saved_restored[0].reg == Reg::ESI);
    CHECK(facts.saved_restored[0].save_ea == 0x00401009u);
    CHECK(facts.saved_restored[0].restore_eas.size() == 2);
    if (facts.saved_restored[0].restore_eas.size() == 2) {
        CHECK(facts.saved_restored[0].restore_eas[0] == 0x0040106Du);
        CHECK(facts.saved_restored[0].restore_eas[1] == 0x00401073u);
    }
    CHECK(facts.saved_restored[1].reg == Reg::EDI);
    CHECK(facts.saved_restored[1].save_ea == 0x0040100Du);
    CHECK(facts.saved_restored[1].restore_eas.size() == 2);
    if (facts.saved_restored[1].restore_eas.size() == 2) {
        CHECK(facts.saved_restored[1].restore_eas[0] == 0x00401069u);
        CHECK(facts.saved_restored[1].restore_eas[1] == 0x00401070u);
    }
    CHECK(facts.flags_read == (kFlagCf | kFlagZf));
    CHECK(facts.flags_written == (kFlagCf | kFlagZf));
    CHECK(facts.cfg_blocks.size() == 13);
    CHECK(facts.branches.size() == 10);
    bool saw_loop = false;
    for (const auto& block : facts.cfg_blocks) {
        if (block.begin == 0x00401019u) {
            for (guest_ea successor : block.successors) {
                if (successor == 0x00401013u) {
                    saw_loop = true;
                }
            }
        }
    }
    CHECK(saw_loop);
    bool saw_ae_branch = false;
    for (const auto& branch : facts.branches) {
        if (branch.ea == 0x00401025u) {
            saw_ae_branch = branch.conditional &&
                            branch.condition == Cond::Ae &&
                            branch.target == 0x00401013u;
        }
    }
    CHECK(saw_ae_branch);

    // Positive ABI inference (body-only closed scope).
    GuestAbi abi;
    CHECK(infer(facts, kEa, &abi, &diagnostic));
    CHECK(abi.params_count == 3);
    CHECK(abi.params.size() == 3);
    CHECK(abi.arg_area_mode == ArgAreaMode::Direct);
    CHECK(abi.this_unused == true);
    CHECK(abi.this_loc.kind == Location::Kind::None);
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(abi.params[i].index == i);
        CHECK(abi.params[i].cls == AbiClass::I32);
        CHECK(abi.params[i].size == 4);
        CHECK(abi.params[i].is_this == false);
        CHECK(abi.params[i].loc.kind == Location::Kind::Stack);
        CHECK(abi.params[i].loc.stack_off == i * 4);
        CHECK(abi.params[i].loc.size == 4);
    }
    CHECK(abi.ret.kind == RetKind::I32);
    CHECK(abi.ret.value_cls == AbiClass::I32);
    CHECK(abi.ret.regs == RegSet::of(Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
    CHECK(abi.cleanup.owner == CleanupOwner::Caller);
    CHECK(abi.cleanup.ret_imm_bytes == 0);
    CHECK(abi.cleanup.unique_ret == true);
    CHECK(abi.cleanup.normal_ret_count == 2);
    CHECK(abi.writes == facts.exit_writes);

    // The inferred ABI can enter the canonical FunctionTable.
    age::engine::ModuleFnDesc root{};
    root.ea = kEa;
    root.module_id = 1;
    root.owner = 1;
    root.rva = kEa - 0x00400000u;
    root.root_kind = age::engine::RootKind::OtherAddressTaken;
    FunctionTable table;
    std::string error;
    const CodeRange range{kEa, kEa + 118, 1, RangeRole::NormalBody};
    CHECK(table.insert(root, abi, range, &error));
    const age::engine::abi::FunctionEntry* entry = table.find_by_ea(kEa);
    CHECK(entry != nullptr);
    if (entry != nullptr) {
        CHECK(entry->abi_id != kUnknownAbi);
        CHECK(entry->abi.id == entry->abi_id);
        CHECK(entry->abi.params_count == 3);
        CHECK(entry->abi.cleanup.normal_ret_count == 2);
    }

    // Valid SAR-ZF fixture: SAR count 31 writes CF+ZF; jz consumes ZF.
    {
        Diagnostic d;
        AbiFacts f;
        CHECK(analyze(span_of(kSarBody), 0x70002000u, &f, &d));
        CHECK(f.scope == AbiFactsScope::V3CfgLeaf);
        CHECK(f.flags_read == kFlagZf);
        CHECK(f.flags_written == (kFlagCf | kFlagZf));
        CHECK(f.normal_returns.size() == 2);
        CHECK(f.saved_restored.size() == 2);
        CHECK(f.entry_live_in.mask() == 0);
    }

    // Negative facts: missing frame.
    {
        const std::array<u8, 5> bytes = {0x8B, 0x45, 0x08, 0x5D, 0xC3};
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeFormUnsupported,
                    "v3_frame_prologue");
    }
    // Negative facts: unknown jcc condition (jl instead of jb).
    {
        std::array<u8, 118> bytes = kTargetBody;
        bytes[0x11] = 0x7C;  // jl, outside the CF/ZF-only V3 condition set.
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeFormUnsupported, "jl");
    }
    // Negative facts: call.
    {
        const std::array<u8, 10> bytes = {
            0x55, 0x8B, 0xEC, 0xE8, 0x00, 0x00, 0x00, 0x00, 0x5D, 0xC3};
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeOpUnclassified, nullptr);
    }
    // Negative facts: memory write.
    {
        const std::array<u8, 8> bytes = {
            0x55, 0x8B, 0xEC, 0x89, 0x45, 0x08, 0x5D, 0xC3};
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeFormUnsupported, nullptr);
    }
    // Negative facts: branch target outside the function.
    {
        const std::array<u8, 7> bytes = {0x55, 0x8B, 0xEC, 0x74,
                                         0x7F, 0x5D, 0xC3};
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeFormUnsupported,
                    "v3_branch_target");
    }
    // Negative facts: unsupported form (movsx decodes as unclassified).
    {
        const std::array<u8, 8> bytes = {0x55, 0x8B, 0xEC, 0x0F,
                                         0xBE, 0xC0, 0x5D, 0xC3};
        Diagnostic d;
        AbiFacts f;
        CHECK(!analyze(span_of(bytes), kEa, &f, &d));
        expect_diag(d, age::engine::codegen::kDiagCodeOpUnclassified, nullptr);
    }

    // Negative ABI inference from facts copies.
    {
        AbiFacts f = facts;
        f.scope = AbiFactsScope::V2MemoryLeaf;
        GuestAbi out;
        out.params_count = 123;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_scope");
        CHECK(out.params_count == 123);
    }
    {
        AbiFacts f = facts;
        f.stack_arg_reads.pop_back();
        GuestAbi out;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_stack_arg_reads");
    }
    {
        AbiFacts f = facts;
        f.normal_returns.resize(1);
        GuestAbi out;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_normal_returns");
    }
    {
        AbiFacts f = facts;
        f.frame_unknown = true;
        GuestAbi out;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_frame_unknown");
    }
    {
        AbiFacts f = facts;
        f.entry_live_in.add(Reg::EBX);
        GuestAbi out;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_entry_live_in");
    }
    {
        AbiFacts f = facts;
        f.exit_writes.add(Reg::ESI);
        GuestAbi out;
        Diagnostic d;
        CHECK(!infer(f, kEa, &out, &d));
        expect_diag(d, "gen.abi_missing", "facts_saved_restored");
    }

    if (g_failures != 0) {
        return 1;
    }
    std::printf(
        "v3_cfg_facts_probe: OK (V3 CFG facts: 3 stack args, 2 normal "
        "returns, CF/ZF flags, CFG loop/blocks, ESI/EDI save/restore, "
        "writes EAX/ECX/EDX; V3 ABI inference; negatives)\n");
    return 0;
}
