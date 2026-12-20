// Module 03 M1a-1 Action IR / P1 MachineToAction probe (pure synthetic tier).
//
// Synthetic bytes only: analyze_function (the single existing analyzer) builds
// the FunctionAnalysis, then P1 extraction and the P1 pass adapter are checked.
// No AGE asset, no product generate_function call, no global state, no
// aggregate count pin. The probe checks total 1:1 extraction,
// typed/Opaque mapping, effect/provenance/CFG preservation, determinism, the
// absence of 8-bit IntOp, and the reserved AbiCall rejection.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_extract.h"
#include "codegen/action_ir.h"
#include "codegen/action_lowering.h"
#include "codegen/helper_catalog.h"
#include "codegen/ir.h"
#include "codegen/insn_effects.h"
#include "codegen/pass_pipeline.h"
#include "codegen/pass_types.h"
#include "codegen/validator.h"

namespace {

using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u8;
using age::engine::abi::Reg;
using age::engine::abi::RegSet;
using age::engine::Diagnostic;
using age::engine::codegen::FunctionAnalysis;
using age::engine::codegen::PassManifest;
using age::engine::codegen::PassResult;
using age::engine::codegen::PassView;
using age::engine::codegen::P1ExtractionResult;
using age::engine::codegen::P1MachineToActionPass;
using age::engine::codegen::RuleHit;
using age::engine::codegen::RuleOutcome;
using age::engine::codegen::Gpr32;
using age::engine::codegen::Cond;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::action::AbiCallArg;
using age::engine::codegen::action::AbiCallArgKind;
using age::engine::codegen::action::AbiCallPayload;
using age::engine::codegen::action::ActionIrVersion;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::ActionProgramValidation;
using age::engine::codegen::action::AssignPayload;
using age::engine::codegen::action::CallSitePayload;
using age::engine::codegen::action::CallTargetForm;
using age::engine::codegen::action::ComparePayload;
using age::engine::codegen::action::FrameStructureKind;
using age::engine::codegen::action::FrameStructurePayload;
using age::engine::codegen::action::IntOpKind;
using age::engine::codegen::action::IntOpPayload;
using age::engine::codegen::action::LoadPayload;
using age::engine::codegen::action::MemoryKind;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::OpaquePayload;
using age::engine::codegen::action::OpaqueReason;
using age::engine::codegen::action::StackOp;
using age::engine::codegen::action::StorePayload;
using age::engine::codegen::action::validate_action_program;
using age::engine::codegen::extract_actions_m1a;
using age::engine::codegen::p1_machine_to_action_manifest;

using Bytes = std::vector<u8>;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

std::span<const u8> bytes_span(const Bytes& bytes) {
    return std::span<const u8>(bytes.data(), bytes.size());
}

bool analyze_bytes(const Bytes& bytes, guest_ea ea, FunctionAnalysis* out) {
    Diagnostic diagnostic;
    if (!age::engine::codegen::analyze_function(bytes_span(bytes), ea, out,
                                                &diagnostic)) {
        std::fprintf(stderr,
                     "analyze_function failed: code=%s form=%s reason=%s\n",
                     diagnostic.code.c_str(),
                     diagnostic.form.value_or("").c_str(),
                     diagnostic.reason.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

const ActionNode* node_at(const ActionProgram& program, guest_ea ea) {
    for (const ActionNode& node : program.nodes) {
        if (!node.sources.empty() && node.sources.front().ea == ea) {
            return &node;
        }
    }
    return nullptr;
}

bool has_kind(const ActionProgram& program, ActionKind kind) {
    for (const ActionNode& node : program.nodes) {
        if (node.kind == kind) {
            return true;
        }
    }
    return false;
}

bool kind_at(const ActionProgram& program, guest_ea ea, ActionKind kind) {
    const ActionNode* node = node_at(program, ea);
    if (node == nullptr) {
        std::fprintf(stderr, "no node at EA 0x%08X\n", ea);
        return false;
    }
    if (node->kind != kind) {
        std::fprintf(stderr,
                     "EA 0x%08X: expected %s, got %s\n", ea,
                     age::engine::codegen::action::action_kind_name(kind),
                     age::engine::codegen::action::action_kind_name(node->kind));
        return false;
    }
    return true;
}

bool opaque_at(const ActionProgram& program, guest_ea ea, OpaqueReason reason) {
    const ActionNode* node = node_at(program, ea);
    if (node == nullptr || node->kind != ActionKind::Opaque) {
        std::fprintf(stderr, "EA 0x%08X: expected Opaque\n", ea);
        return false;
    }
    const auto& payload = std::get<OpaquePayload>(node->payload);
    if (payload.reason != reason) {
        std::fprintf(stderr, "EA 0x%08X: expected Opaque reason %s, got %s\n",
                     ea,
                     age::engine::codegen::action::opaque_reason_name(reason),
                     age::engine::codegen::action::opaque_reason_name(
                         payload.reason));
        return false;
    }
    return true;
}

bool check_common(const char* label, const FunctionAnalysis& analysis,
                  const P1ExtractionResult& result) {
    const auto fail = [&](const char* what) {
        std::fprintf(stderr, "%s: %s\n", label, what);
        ++g_failures;
        return false;
    };
    if (!result.ok || !result.changed) {
        return fail("extraction did not succeed with changed=true");
    }
    const ActionProgram& program = result.program;
    if (program.function_ea != analysis.function_ea) {
        return fail("program function_ea does not match analysis");
    }
    if (program.version != ActionIrVersion::M1a) {
        return fail("P1 must emit ActionIrVersion::M1a");
    }
    if (program.revision != 0) {
        return fail("P1 must fill revision=0");
    }
    if (program.blocks.size() != analysis.cfg.blocks.size()) {
        return fail("block count differs from CFG");
    }
    if (program.entry.value != analysis.cfg.entry_block) {
        return fail("entry block differs from CFG");
    }
    for (std::size_t b = 0; b < analysis.cfg.blocks.size(); ++b) {
        const auto& block = program.blocks[b];
        if (!block.label_ea.has_value() ||
            *block.label_ea != analysis.cfg.blocks[b].begin) {
            return fail("block label_ea differs from CFG begin");
        }
        if (block.successors.size() != analysis.cfg.blocks[b].successors.size()) {
            return fail("block successor count differs from CFG");
        }
        for (std::size_t s = 0; s < block.successors.size(); ++s) {
            if (block.successors[s].value !=
                analysis.cfg.blocks[b].successors[s]) {
                return fail("block successor differs from CFG");
            }
        }
        if (block.nodes.size() != analysis.cfg.blocks[b].insn_indices.size()) {
            return fail("block node count differs from CFG instruction count");
        }
        for (std::size_t j = 0; j < block.nodes.size(); ++j) {
            const ActionNode* node =
                age::engine::codegen::action::action_node_by_id(
                    program, block.nodes[j]);
            if (node == nullptr ||
                node->sources.empty() ||
                node->sources.front().ea !=
                    analysis.insns[analysis.cfg.blocks[b].insn_indices[j]]
                        .insn.ea) {
                return fail("block node order differs from CFG instruction order");
            }
        }
    }

    if (program.nodes.size() != analysis.insns.size()) {
        return fail("node count differs from instruction count (not total)");
    }
    for (std::size_t i = 0; i < program.nodes.size(); ++i) {
        const ActionNode& node = program.nodes[i];
        if (node.id.value != i + 1) {
            return fail("P1 NodeId must be 1..N in ascending order");
        }
        if (node.kind == ActionKind::AbiCall) {
            return fail("M1a P1 produced the reserved AbiCall kind");
        }
        if (node.sources.size() != 1) {
            return fail("P1 node must have exactly one source");
        }
        const guest_ea ea = node.sources.front().ea;
        const auto it = [&]() -> const age::engine::codegen::ValidatedInsn* {
            for (const auto& insn : analysis.insns) {
                if (insn.insn.ea == ea) {
                    return &insn;
                }
            }
            return nullptr;
        }();
        if (it == nullptr ||
            node.sources.front().length != it->insn.length) {
            return fail("node source EA/length does not match F1 instruction");
        }
        if (node.kind == ActionKind::Opaque && !node.effects.unknown) {
            return fail("Opaque node must keep effects.unknown=true");
        }
        if (node.kind == ActionKind::CallSite && !node.effects.unknown) {
            return fail("CallSite node must keep effects.unknown=true");
        }
        if (node.kind == ActionKind::IntOp) {
            const auto& payload = std::get<IntOpPayload>(node.payload);
            if (payload.width_bits != 32) {
                return fail("M1a IntOp must be 32-bit only");
            }
        }
    }

    if (result.rule_hits.size() != analysis.insns.size()) {
        return fail("rule_hit count differs from instruction count");
    }
    for (const RuleHit& hit : result.rule_hits) {
        if (hit.outcome != RuleOutcome::Matched || hit.rule.empty() ||
            hit.reason_code.empty()) {
            return fail("P1 rule hit is not a structured Matched hit");
        }
    }
    return true;
}

bool check_pass_adapter(const char* label, const FunctionAnalysis& analysis,
                        const P1ExtractionResult& extraction) {
    // M1a-2: run P1 through the real PassManager (the public PassView
    // constructor is manager-only; a raw view cannot bypass manifest reads).
    using age::engine::codegen::PassManager;
    using age::engine::codegen::PassManagerResult;
    using age::engine::codegen::PipelineInputs;
    std::shared_ptr<const FunctionAnalysis> machine(
        &analysis, [](const FunctionAnalysis*) {});
    PipelineInputs inputs;
    inputs.machine = std::move(machine);
    inputs.machine_revision = 0;
    PassManager manager(std::move(inputs));
    if (!manager.add_pass(std::make_unique<P1MachineToActionPass>())) {
        std::fprintf(stderr, "%s: cannot add P1 pass\n", label);
        ++g_failures;
        return false;
    }
    PassManagerResult run = manager.run();
    if (!run.ok || run.executions.size() != 1 ||
        !run.executions.front().committed || run.action == nullptr) {
        std::fprintf(stderr, "%s: P1 pipeline did not succeed\n", label);
        ++g_failures;
        return false;
    }
    ActionProgram committed = *run.action;
    committed.revision = 0;  // PassManager assigns the commit revision
    if (!(committed == extraction.program)) {
        std::fprintf(stderr, "%s: P1 pass program differs from extraction\n",
                     label);
        ++g_failures;
        return false;
    }
    if (run.executions.front().report.rule_hits != extraction.rule_hits) {
        std::fprintf(stderr,
                     "%s: P1 pass rule_hits differ from extraction\n",
                     label);
        ++g_failures;
        return false;
    }
    if (!run.executions.front().report.diagnostics.empty() ||
        !extraction.diagnostics.empty()) {
        std::fprintf(stderr, "%s: success diagnostics must be empty\n", label);
        ++g_failures;
        return false;
    }
    if (run.revision != 1) {
        std::fprintf(stderr, "%s: P1 commit must advance revision to 1\n",
                     label);
        ++g_failures;
        return false;
    }
    return true;
}

void check_manifest() {
    const PassManifest manifest = p1_machine_to_action_manifest();
    CHECK(manifest.id == "P1.MachineToAction");
    CHECK(manifest.scope == age::engine::codegen::Scope::Function);
    CHECK(manifest.kind == age::engine::codegen::PassKind::Transform);
    CHECK(manifest.iteration.kind ==
          age::engine::codegen::IterationKind::Once);
    CHECK(manifest.reads_ir.size() == 1 &&
          manifest.reads_ir[0] == age::engine::codegen::IrKind::Machine);
    CHECK(manifest.writes_ir.size() == 1 &&
          manifest.writes_ir[0] == age::engine::codegen::IrKind::Action);
    CHECK(manifest.reads_analysis.empty());
    CHECK(manifest.produces_analysis.empty());
    CHECK(manifest.owner == age::engine::codegen::Owner::Module03);
    CHECK(manifest.rule_order.size() == 26);
    CHECK(!manifest.rule_order.empty() &&
          manifest.rule_order.front() == "P1.Structural.FrameStructure");
    CHECK(!manifest.rule_order.empty() &&
          manifest.rule_order.back() == "P1.Fallback.Opaque");
    P1MachineToActionPass pass;
    const PassManifest again = pass.manifest();
    CHECK(again.id == manifest.id &&
          again.rule_order == manifest.rule_order &&
          again.reads_ir == manifest.reads_ir &&
          again.writes_ir == manifest.writes_ir);
}

void check_missing_machine_pipeline() {
    // M-2: PassView is manager-owned; a pass whose Machine input is absent
    // fails pipeline validation before running and never commits.
    using age::engine::codegen::PassManager;
    using age::engine::codegen::PassManagerResult;
    using age::engine::codegen::PipelineInputs;
    PassManager manager(PipelineInputs{});
    CHECK(manager.add_pass(std::make_unique<P1MachineToActionPass>()));
    std::vector<age::engine::codegen::PassDiagnostic> diagnostics;
    CHECK(!manager.validate_pipeline(&diagnostics));
    CHECK(!diagnostics.empty());
    PassManagerResult result = manager.run();
    CHECK(!result.ok);
    CHECK(result.executions.empty());
    CHECK(result.action == nullptr);
    CHECK(!result.diagnostics.empty());
}

// --- Fixtures --------------------------------------------------------------

void test_basic_linear() {
    const Bytes code = {
        0x55,                                            // push ebp
        0x8B, 0xEC,                                      // mov ebp,esp
        0x83, 0xEC, 0x10,                                // sub esp,0x10
        0x89, 0xC8,                                      // mov eax,ecx
        0xB8, 0x07, 0x00, 0x00, 0x00,                    // mov eax,7
        0x88, 0xC8,                                      // mov al,cl
        0xB0, 0x07,                                      // mov al,7
        0x8B, 0x45, 0xFC,                                // mov eax,[ebp-4]
        0x8B, 0x45, 0x08,                                // mov eax,[ebp+8]
        0x8B, 0x43, 0x04,                                // mov eax,[ebx+4]
        0x8B, 0x44, 0x8B, 0x08,                          // mov eax,[ebx+ecx*4+8]
        0x89, 0x45, 0xFC,                                // mov [ebp-4],eax
        0xC7, 0x45, 0xFC, 0x07, 0x00, 0x00, 0x00,        // mov dword [ebp-4],7
        0x88, 0x45, 0xFC,                                // mov byte [ebp-4],al
        0x89, 0x43, 0x04,                                // mov [ebx+4],eax
        0xC7, 0x43, 0x04, 0x07, 0x00, 0x00, 0x00,        // mov dword [ebx+4],7
        0x5D,                                            // pop ebp
        0xC3,                                            // ret
    };
    const guest_ea base = 0x401000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("basic_linear", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 0, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 1, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 3, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 6, ActionKind::Assign));
    CHECK(kind_at(p, base + 8, ActionKind::Assign));
    CHECK(kind_at(p, base + 13, ActionKind::Assign));
    CHECK(kind_at(p, base + 15, ActionKind::Assign));
    CHECK(kind_at(p, base + 17, ActionKind::Load));
    CHECK(kind_at(p, base + 20, ActionKind::Load));
    CHECK(kind_at(p, base + 23, ActionKind::Load));
    CHECK(kind_at(p, base + 26, ActionKind::Load));
    CHECK(kind_at(p, base + 30, ActionKind::Store));
    CHECK(kind_at(p, base + 33, ActionKind::Store));
    CHECK(kind_at(p, base + 40, ActionKind::Store));
    CHECK(kind_at(p, base + 43, ActionKind::Store));
    CHECK(kind_at(p, base + 46, ActionKind::Store));
    CHECK(kind_at(p, base + 53, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 54, ActionKind::Return));

    const ActionNode* assign8 = node_at(p, base + 13);
    CHECK(assign8 != nullptr);
    if (assign8 != nullptr) {
        const auto& payload = std::get<AssignPayload>(assign8->payload);
        CHECK(payload.dst_width_bits == 8);
        CHECK(payload.dst == Gpr32::Eax);
        CHECK(payload.dst_byte_offset == 0);
        CHECK(payload.src == Gpr32::Ecx);
        CHECK(payload.src_width_bits == 8);
        CHECK(!assign8->outputs.empty() &&
              assign8->outputs.front().kind ==
                  age::engine::codegen::action::ValueKind::GuestGpr &&
              assign8->outputs.front().width_bits == 8);
    }
    const ActionNode* load_general_index = node_at(p, base + 26);
    CHECK(load_general_index != nullptr);
    if (load_general_index != nullptr) {
        const auto& payload = std::get<LoadPayload>(load_general_index->payload);
        CHECK(payload.mem.kind == MemoryKind::General);
        CHECK(payload.mem.has_base);
        CHECK(payload.mem.base == Gpr32::Ebx);
        CHECK(payload.mem.has_index);
        CHECK(payload.mem.index == Gpr32::Ecx);
        CHECK(payload.mem.scale == 4);
        CHECK(payload.mem.disp == 8);
        CHECK(payload.mem.read);
        CHECK(payload.mem.width_bits == 32);
        CHECK(payload.mem.may_alias_unknown);
    }
    const ActionNode* load_stack_arg = node_at(p, base + 20);
    CHECK(load_stack_arg != nullptr);
    if (load_stack_arg != nullptr) {
        const auto& payload = std::get<LoadPayload>(load_stack_arg->payload);
        CHECK(payload.mem.kind == MemoryKind::StackArg);
        CHECK(!payload.mem.may_alias_unknown);
        CHECK(payload.mem.disp == 8);
    }
    const ActionNode* store_general = node_at(p, base + 43);
    CHECK(store_general != nullptr);
    if (store_general != nullptr) {
        const auto& payload = std::get<StorePayload>(store_general->payload);
        CHECK(payload.mem.kind == MemoryKind::General);
        CHECK(payload.mem.write);
        CHECK(!payload.mem.read);
        CHECK(!payload.source_is_imm);
        CHECK(payload.src == Gpr32::Eax);
    }
    const ActionNode* store_imm = node_at(p, base + 46);
    CHECK(store_imm != nullptr);
    if (store_imm != nullptr) {
        const auto& payload = std::get<StorePayload>(store_imm->payload);
        CHECK(payload.source_is_imm);
        CHECK(payload.imm == 7);
    }
    CHECK(check_pass_adapter("basic_linear", analysis, result));
}

void test_alu_compare() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x01, 0xC8,              // add eax,ecx
        0x29, 0xC8,              // sub eax,ecx
        0x21, 0xC8,              // and eax,ecx
        0x09, 0xC8,              // or eax,ecx
        0x31, 0xC8,              // xor eax,ecx
        0x19, 0xC8,              // sbb eax,ecx
        0x40,                    // inc eax
        0xC1, 0xF8, 0x01,        // sar eax,1
        0xC1, 0xE8, 0x01,        // shr eax,1
        0x83, 0xC0, 0x01,        // add eax,1
        0x03, 0x45, 0x08,        // add eax,[ebp+8]
        0x39, 0xC8,              // cmp eax,ecx
        0x85, 0xC0,              // test eax,eax
        0x38, 0xC8,              // cmp al,cl
        0x84, 0xC0,              // test al,al
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70001000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("alu_compare", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    for (const guest_ea offset :
         {3u, 5u, 7u, 9u, 11u, 13u, 15u, 16u, 19u, 22u, 25u}) {
        CHECK(kind_at(p, base + offset, ActionKind::IntOp));
    }
    const auto intop_op = [&](guest_ea offset) {
        const ActionNode* node = node_at(p, base + offset);
        if (node == nullptr || node->kind != ActionKind::IntOp) {
            return IntOpKind::Add;
        }
        return std::get<IntOpPayload>(node->payload).op;
    };
    CHECK(intop_op(3) == IntOpKind::Add);
    CHECK(intop_op(5) == IntOpKind::Sub);
    CHECK(intop_op(7) == IntOpKind::And);
    CHECK(intop_op(9) == IntOpKind::Or);
    CHECK(intop_op(11) == IntOpKind::Xor);
    CHECK(intop_op(13) == IntOpKind::SubBorrow);
    CHECK(intop_op(15) == IntOpKind::Inc);
    CHECK(intop_op(16) == IntOpKind::Sar);
    CHECK(intop_op(19) == IntOpKind::Shr);
    const ActionNode* inc = node_at(p, base + 15);
    CHECK(inc != nullptr);
    if (inc != nullptr) {
        CHECK(!std::get<IntOpPayload>(inc->payload).has_source);
    }
    const ActionNode* add_mem = node_at(p, base + 25);
    CHECK(add_mem != nullptr);
    if (add_mem != nullptr) {
        const auto& payload = std::get<IntOpPayload>(add_mem->payload);
        CHECK(payload.has_source &&
              payload.source.kind ==
                  age::engine::codegen::action::ValueKind::Memory);
    }
    CHECK(kind_at(p, base + 28, ActionKind::Compare));  // cmp eax,ecx
    CHECK(kind_at(p, base + 30, ActionKind::Compare));  // test eax,eax
    CHECK(kind_at(p, base + 32, ActionKind::Compare));  // cmp al,cl
    CHECK(kind_at(p, base + 34, ActionKind::Compare));  // test al,al
    for (const guest_ea offset : {32u, 34u}) {
        const ActionNode* node = node_at(p, base + offset);
        CHECK(node != nullptr);
        if (node != nullptr) {
            const auto& payload = std::get<ComparePayload>(node->payload);
            CHECK(payload.width_bits == 8);
            CHECK(payload.lhs.width_bits == 8);
        }
    }
    // Negative L-1: no 8-bit IntOp node anywhere (checked in check_common too).
    for (const ActionNode& node : p.nodes) {
        if (node.kind == ActionKind::IntOp) {
            CHECK(std::get<IntOpPayload>(node.payload).width_bits == 32);
        }
    }
    CHECK(check_pass_adapter("alu_compare", analysis, result));
}

void test_opaque_forms() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x66, 0x85, 0xC0,              // test ax,ax (16-bit)
        0x83, 0x45, 0xFC, 0x01,        // add dword [ebp-4],1 (RMW)
        0xA1, 0x00, 0x30, 0x00, 0x70,  // mov eax,[0x70003000] absolute
        0x8B, 0x44, 0x8D, 0xFC,        // mov eax,[ebp+ecx*4-4] frame-indexed
        0x8B, 0x45, 0x04,              // mov eax,[ebp+4] frame-other
        0x88, 0x43, 0x04,              // mov [ebx+4],al non-local 8-bit store
        0x8B, 0xC4,                    // mov eax,esp
        0x89, 0x65, 0xF0,              // mov [ebp-0x10],esp
        0x33, 0xC5,                    // xor eax,ebp
        0x58,                          // pop eax
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70002000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("opaque_forms", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(opaque_at(p, base + 3, OpaqueReason::UnsupportedWidth));
    CHECK(opaque_at(p, base + 6, OpaqueReason::MemoryReadModifyWrite));
    CHECK(opaque_at(p, base + 10, OpaqueReason::UnsupportedMemoryAddressForm));
    CHECK(opaque_at(p, base + 15, OpaqueReason::UnsupportedMemoryAddressForm));
    CHECK(opaque_at(p, base + 19, OpaqueReason::UnsupportedMemoryAddressForm));
    CHECK(opaque_at(p, base + 22, OpaqueReason::UnsupportedWidth));
    CHECK(opaque_at(p, base + 25, OpaqueReason::FrameRegisterValue));
    CHECK(opaque_at(p, base + 27, OpaqueReason::FrameRegisterValue));
    CHECK(opaque_at(p, base + 30, OpaqueReason::FrameRegisterValue));
    CHECK(opaque_at(p, base + 32, OpaqueReason::StackPopToValue));

    const ActionNode* rmw = node_at(p, base + 6);
    CHECK(rmw != nullptr);
    if (rmw != nullptr) {
        CHECK(rmw->effects.unknown);
        CHECK(rmw->effects.may_throw);
        CHECK(rmw->effects.mems.size() == 1 &&
              rmw->effects.mems[0].read && rmw->effects.mems[0].write);
    }
    const ActionNode* abs = node_at(p, base + 10);
    CHECK(abs != nullptr);
    if (abs != nullptr) {
        CHECK(abs->effects.mems.size() == 1 &&
              abs->effects.mems[0].kind == MemoryKind::Absolute);
    }
    const ActionNode* eight_store = node_at(p, base + 22);
    CHECK(eight_store != nullptr);
    if (eight_store != nullptr) {
        CHECK(eight_store->effects.mems.size() == 1 &&
              eight_store->effects.mems[0].width_bits == 8 &&
              eight_store->effects.mems[0].write);
    }
    const ActionNode* pop = node_at(p, base + 32);
    CHECK(pop != nullptr);
    if (pop != nullptr) {
        CHECK(pop->effects.stack.has_value() &&
              pop->effects.stack->op ==
                  age::engine::codegen::action::StackOp::Pop);
        bool pop_write = false;
        for (const auto& reg : pop->effects.regs) {
            if (reg.gpr == Gpr32::Eax && reg.write) {
                pop_write = true;
            }
        }
        CHECK(pop_write);
    }
    const ActionNode* test16 = node_at(p, base + 3);
    CHECK(test16 != nullptr);
    if (test16 != nullptr) {
        CHECK(test16->effects.flags_written != 0);
        CHECK(!test16->effects.regs.empty());
    }
    CHECK(check_pass_adapter("opaque_forms", analysis, result));
}

void test_cfg_branch_jump_nop() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x83, 0xF8, 0x00,        // cmp eax,0
        0x74, 0x02,              // je target 10
        0xEB, 0x02,              // jmp target 12
        0x90, 0x90,              // nops at 10,11
        0x5D, 0xC3,              // pop ebp; ret at 12,13
    };
    const guest_ea base = 0x70004000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    CHECK(analysis.cfg.blocks.size() == 4);
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("cfg", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 6, ActionKind::Branch));
    CHECK(kind_at(p, base + 8, ActionKind::Jump));
    CHECK(kind_at(p, base + 10, ActionKind::Nop));
    CHECK(kind_at(p, base + 11, ActionKind::Nop));
    const ActionNode* branch = node_at(p, base + 6);
    CHECK(branch != nullptr);
    if (branch != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::BranchPayload>(branch->payload);
        CHECK(payload.cond == Cond::E);
        CHECK(payload.flags_read != 0);
        CHECK(payload.target.value == 2);
        CHECK(payload.target.value < p.blocks.size());
    }
    const ActionNode* jump = node_at(p, base + 8);
    CHECK(jump != nullptr);
    if (jump != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::JumpPayload>(jump->payload);
        CHECK(payload.target.value == 3);
    }
    const ActionNode* nop = node_at(p, base + 10);
    CHECK(nop != nullptr);
    if (nop != nullptr) {
        CHECK(nop->effects.regs.empty() && nop->effects.mems.empty());
        CHECK(nop->effects.stack == std::nullopt);
        CHECK(!nop->effects.may_throw && !nop->effects.unknown);
    }
    CHECK(check_pass_adapter("cfg", analysis, result));
}

void test_direct_call() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x8B, 0x45, 0x08,
        0x8B, 0x4D, 0x0C,
        0x51, 0x50,
        0xE8, 0xF0, 0x0F, 0x00, 0x00,  // call 0x70002000
        0x83, 0xC4, 0x08,              // add esp,8
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70001000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("direct_call", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 9, ActionKind::CallArgPush));   // push ecx
    CHECK(kind_at(p, base + 10, ActionKind::CallArgPush));  // push eax
    CHECK(kind_at(p, base + 11, ActionKind::CallSite));     // call
    CHECK(kind_at(p, base + 16, ActionKind::CallCleanup));  // add esp,8
    const ActionNode* push_ecx = node_at(p, base + 9);
    const ActionNode* push_eax = node_at(p, base + 10);
    CHECK(push_ecx != nullptr && push_eax != nullptr);
    if (push_ecx != nullptr && push_eax != nullptr) {
        const auto& ecx = std::get<
            age::engine::codegen::action::CallArgPushPayload>(push_ecx->payload);
        const auto& eax = std::get<
            age::engine::codegen::action::CallArgPushPayload>(push_eax->payload);
        CHECK(ecx.is_reg && ecx.reg == Gpr32::Ecx);
        CHECK(ecx.stack_off.has_value() && *ecx.stack_off == 4);
        CHECK(eax.is_reg && eax.reg == Gpr32::Eax);
        CHECK(eax.stack_off.has_value() && *eax.stack_off == 0);
    }
    const ActionNode* call = node_at(p, base + 11);
    CHECK(call != nullptr);
    if (call != nullptr) {
        const auto& payload = std::get<CallSitePayload>(call->payload);
        CHECK(payload.target_form == CallTargetForm::Direct);
        CHECK(payload.target_ea == 0x70002000u);
        CHECK(payload.fact.call_ea == base + 11);
        CHECK(payload.has_cleanup && payload.cleanup_bytes == 8);
        CHECK(payload.arg_nodes.size() == 2);
        if (payload.arg_nodes.size() == 2) {
            CHECK(payload.arg_nodes[0].value == 6);  // push eax (stack_off 0)
            CHECK(payload.arg_nodes[1].value == 5);  // push ecx (stack_off 4)
            const ActionNode* arg0_node =
                age::engine::codegen::action::action_node_by_id(
                    p, payload.arg_nodes[0]);
            const ActionNode* arg1_node =
                age::engine::codegen::action::action_node_by_id(
                    p, payload.arg_nodes[1]);
            CHECK(arg0_node != nullptr && arg1_node != nullptr);
            if (arg0_node != nullptr && arg1_node != nullptr) {
                const auto& arg0 = std::get<
                    age::engine::codegen::action::CallArgPushPayload>(
                    arg0_node->payload);
                const auto& arg1 = std::get<
                    age::engine::codegen::action::CallArgPushPayload>(
                    arg1_node->payload);
                CHECK(arg0.reg == Gpr32::Eax);
                CHECK(arg1.reg == Gpr32::Ecx);
            }
        }
        CHECK(payload.cleanup_node.has_value() && payload.cleanup_node->value == 8);
        if (payload.cleanup_node.has_value()) {
            const ActionNode* cleanup =
                age::engine::codegen::action::action_node_by_id(
                    p, *payload.cleanup_node);
            CHECK(cleanup != nullptr &&
                  cleanup->kind == ActionKind::CallCleanup);
        }
        CHECK(payload.caller_saved_writes.contains(Reg::EAX));
        CHECK(payload.caller_saved_writes.contains(Reg::ECX));
        CHECK(payload.caller_saved_writes.contains(Reg::EDX));
        CHECK(call->effects.is_call && call->effects.unknown &&
              call->effects.may_throw);
        bool clobber_eax = false;
        for (const auto& reg : call->effects.regs) {
            if (reg.gpr == Gpr32::Eax && reg.clobber) {
                clobber_eax = true;
            }
        }
        CHECK(clobber_eax);
    }
    const ActionNode* cleanup = node_at(p, base + 16);
    CHECK(cleanup != nullptr);
    if (cleanup != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::CallCleanupPayload>(cleanup->payload);
        CHECK(payload.imm_bytes == 8);
        CHECK(cleanup->effects.stack.has_value() &&
              cleanup->effects.stack->op ==
                  age::engine::codegen::action::StackOp::AddEsp &&
              cleanup->effects.stack->imm == 8);
    }
    CHECK(check_pass_adapter("direct_call", analysis, result));
}

void test_direct_call_stack_arg_push() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0xFF, 0x75, 0x08,              // push dword ptr [ebp+8]
        0xE8, 0x00, 0x00, 0x00, 0x00,  // call next
        0x83, 0xC4, 0x04,              // add esp,4
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70003000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(result.ok);
    CHECK(check_common("direct_call_stack_arg", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    const ActionNode* push = node_at(p, base + 3);
    const ActionNode* call = node_at(p, base + 6);
    CHECK(push != nullptr && push->kind == ActionKind::CallArgPush);
    CHECK(call != nullptr && call->kind == ActionKind::CallSite);
    if (push != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::CallArgPushPayload>(push->payload);
        CHECK(payload.is_mem && !payload.is_imm && !payload.is_reg);
        CHECK(payload.width_bits == 32);
        CHECK(payload.mem.kind == MemoryKind::StackArg);
        CHECK(payload.mem.has_base && payload.mem.base == Gpr32::Ebp);
        CHECK(!payload.mem.has_index);
        CHECK(payload.mem.disp == 8);
        CHECK(payload.mem.width_bits == 32);
        CHECK(payload.mem.read && !payload.mem.write);
        CHECK(payload.stack_off.has_value() && *payload.stack_off == 0);
        bool mem_input = false;
        for (const auto& input : push->inputs) {
            if (input.kind ==
                    age::engine::codegen::action::ValueKind::Memory &&
                input.mem.kind == MemoryKind::StackArg &&
                input.mem.disp == 8) {
                mem_input = true;
            }
        }
        CHECK(mem_input);
    }
    if (call != nullptr) {
        const auto& cp = std::get<CallSitePayload>(call->payload);
        CHECK(cp.arg_nodes.size() == 1);
        if (push != nullptr && cp.arg_nodes.size() == 1) {
            CHECK(cp.arg_nodes[0] == push->id);
        }
        bool call_mem_input = false;
        for (const auto& input : call->inputs) {
            if (input.kind ==
                    age::engine::codegen::action::ValueKind::Memory &&
                input.mem.kind == MemoryKind::StackArg &&
                input.mem.disp == 8) {
                call_mem_input = true;
            }
        }
        CHECK(call_mem_input);
    }
    CHECK(check_pass_adapter("direct_call_stack_arg", analysis, result));

    // Analyzer acceptance must be representable as valid M1a Action IR, and
    // the shape check rejects any non-StackArg / multi-source payload.
    ActionProgramValidation validation;
    CHECK(validate_action_program(p, &validation));
    if (push != nullptr) {
        const auto find_push = [](ActionProgram& program,
                                  NodeId id) -> ActionNode* {
            for (ActionNode& node : program.nodes) {
                if (node.id == id) {
                    return &node;
                }
            }
            return nullptr;
        };
        const auto expect_bad_shape = [&](ActionProgram bad,
                                          const char* label) {
            bool ok = validate_action_program(bad, &validation);
            if (ok || validation.code != "action.callarg_shape") {
                std::fprintf(stderr,
                             "%s: expected action.callarg_shape, got ok=%d "
                             "code=%s\n",
                             label, ok ? 1 : 0, validation.code.c_str());
                ++g_failures;
            }
            ++g_checks;
        };
        {
            ActionProgram bad = p;
            ActionNode* node = find_push(bad, push->id);
            CHECK(node != nullptr);
            if (node != nullptr) {
                std::get<age::engine::codegen::action::CallArgPushPayload>(
                    node->payload)
                    .is_mem = false;
                expect_bad_shape(bad, "no_source");
            }
        }
        {
            ActionProgram bad = p;
            ActionNode* node = find_push(bad, push->id);
            CHECK(node != nullptr);
            if (node != nullptr) {
                std::get<age::engine::codegen::action::CallArgPushPayload>(
                    node->payload)
                    .is_imm = true;
                expect_bad_shape(bad, "two_sources");
            }
        }
        {
            ActionProgram bad = p;
            ActionNode* node = find_push(bad, push->id);
            CHECK(node != nullptr);
            if (node != nullptr) {
                std::get<age::engine::codegen::action::CallArgPushPayload>(
                    node->payload)
                    .mem.base = Gpr32::Esp;
                expect_bad_shape(bad, "esp_base");
            }
        }
        {
            ActionProgram bad = p;
            ActionNode* node = find_push(bad, push->id);
            CHECK(node != nullptr);
            if (node != nullptr) {
                std::get<age::engine::codegen::action::CallArgPushPayload>(
                    node->payload)
                    .mem.disp = 10;
                expect_bad_shape(bad, "unaligned_disp");
            }
        }
    }
}

void test_indirect_calls() {
    const guest_ea base = 0x70005000u;
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xFF, 0xD0, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_bytes(code, base, &analysis)) {
            const P1ExtractionResult result = extract_actions_m1a(analysis);
            CHECK(check_common("indirect_register", analysis, result));
            if (result.ok) {
                const ActionNode* call =
                    node_at(result.program, base + 3);
                CHECK(call != nullptr);
                if (call != nullptr) {
                    const auto& payload =
                        std::get<CallSitePayload>(call->payload);
                    CHECK(payload.target_form == CallTargetForm::Register);
                    CHECK(payload.target_reg == Gpr32::Eax);
                    CHECK(payload.arg_nodes.empty());
                    CHECK(!payload.cleanup_node.has_value());
                    CHECK(call->effects.is_call && call->effects.unknown);
                }
                CHECK(check_pass_adapter("indirect_register", analysis,
                                         result));
            }
        }
    }
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xFF, 0x13, 0x5D, 0xC3};
        FunctionAnalysis analysis;
        if (analyze_bytes(code, base, &analysis)) {
            const P1ExtractionResult result = extract_actions_m1a(analysis);
            CHECK(check_common("indirect_memory", analysis, result));
            if (result.ok) {
                const ActionNode* call = node_at(result.program, base + 3);
                CHECK(call != nullptr);
                if (call != nullptr) {
                    const auto& payload =
                        std::get<CallSitePayload>(call->payload);
                    CHECK(payload.target_form == CallTargetForm::Memory);
                    CHECK(payload.target_mem.is_call_target);
                    CHECK(payload.target_mem.has_base);
                    CHECK(payload.target_mem.base ==
                          Gpr32::Ebx);
                    CHECK(payload.target_mem.width_bits == 32);
                    CHECK(payload.target_mem.read == false &&
                          payload.target_mem.write == false);
                    CHECK(call->effects.is_call && call->effects.unknown);
                }
                CHECK(check_pass_adapter("indirect_memory", analysis, result));
            }
        }
    }
}

void test_callee_saved_body_push_cleanup() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x53, 0x56,              // push ebx; push esi (callee-saved saves)
        0x50,                    // push eax (unclaimed body push)
        0x83, 0xC4, 0x04,        // add esp,4 (unclaimed cleanup)
        0x5E, 0x5B,              // pop esi; pop ebx (LIFO restore order)
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70006000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("callee_saved", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 3, ActionKind::CalleeSavedSave));
    CHECK(kind_at(p, base + 4, ActionKind::CalleeSavedSave));
    CHECK(kind_at(p, base + 5, ActionKind::CallArgPush));
    CHECK(kind_at(p, base + 6, ActionKind::CallCleanup));
    CHECK(kind_at(p, base + 9, ActionKind::CalleeSavedRestore));
    CHECK(kind_at(p, base + 10, ActionKind::CalleeSavedRestore));
    const ActionNode* push = node_at(p, base + 5);
    CHECK(push != nullptr);
    if (push != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::CallArgPushPayload>(push->payload);
        CHECK(payload.is_reg && payload.reg == Gpr32::Eax);
        CHECK(!payload.stack_off.has_value());
    }
    const ActionNode* cleanup = node_at(p, base + 6);
    CHECK(cleanup != nullptr);
    if (cleanup != nullptr) {
        CHECK(std::get<age::engine::codegen::action::CallCleanupPayload>(
                  cleanup->payload)
                  .imm_bytes == 4);
    }
    CHECK(check_pass_adapter("callee_saved", analysis, result));
}

void test_eh_lea_fs0() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x6A, 0xFF,                                      // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,                    // push handler imm32
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,        // mov eax,fs:[0]
        0x50,                                            // push eax
        0x83, 0xEC, 0x10,                                // sub esp,0x10
        0x8B, 0x05, 0x00, 0x30, 0x00, 0x70,              // mov eax,[0x70003000]
        0x33, 0xC5,                                      // xor eax,ebp
        0x89, 0x45, 0xEC,                                // mov [ebp-0x14],eax
        0x8D, 0x45, 0xF4,                                // lea eax,[ebp-0xC]
        0x64, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00,        // mov fs:[0],eax
        0x8B, 0x4D, 0xF4,                                // mov ecx,[ebp-0xC]
        0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,        // mov fs:[0],ecx
        0x8B, 0xE5,                                      // mov esp,ebp
        0x5D, 0xC3,
    };
    const guest_ea base = 0x70007000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("eh_lea_fs0", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 0, ActionKind::FrameStructure));  // push ebp
    CHECK(kind_at(p, base + 1, ActionKind::FrameStructure));  // mov ebp,esp
    CHECK(opaque_at(p, base + 3, OpaqueReason::EhStructuralForm));
    CHECK(opaque_at(p, base + 5, OpaqueReason::EhStructuralForm));
    CHECK(opaque_at(p, base + 10, OpaqueReason::SegmentAccessForm));
    CHECK(opaque_at(p, base + 17, OpaqueReason::EhStructuralForm));
    CHECK(kind_at(p, base + 18, ActionKind::FrameStructure));  // sub esp
    CHECK(opaque_at(p, base + 21,
                    OpaqueReason::UnsupportedMemoryAddressForm));
    CHECK(opaque_at(p, base + 27, OpaqueReason::FrameRegisterValue));
    CHECK(kind_at(p, base + 29, ActionKind::Store));
    CHECK(kind_at(p, base + 32, ActionKind::AddressOf));
    CHECK(opaque_at(p, base + 35, OpaqueReason::SegmentAccessForm));
    CHECK(kind_at(p, base + 42, ActionKind::Load));
    CHECK(opaque_at(p, base + 45, OpaqueReason::SegmentAccessForm));
    CHECK(kind_at(p, base + 52, ActionKind::FrameStructure));  // mov esp,ebp
    CHECK(kind_at(p, base + 54, ActionKind::FrameStructure));  // pop ebp
    CHECK(kind_at(p, base + 55, ActionKind::Return));
    CHECK(has_kind(p, ActionKind::AddressOf));
    const ActionNode* lea = node_at(p, base + 32);
    CHECK(lea != nullptr);
    if (lea != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::AddressOfPayload>(lea->payload);
        CHECK(payload.address.is_lea_address);
        CHECK(payload.address.kind == MemoryKind::StackLocal);
        CHECK(payload.dst == Gpr32::Eax);
    }
    const ActionNode* push_minus_one = node_at(p, base + 3);
    CHECK(push_minus_one != nullptr);
    if (push_minus_one != nullptr) {
        CHECK(push_minus_one->effects.stack.has_value() &&
              push_minus_one->effects.stack->op ==
                  age::engine::codegen::action::StackOp::Push &&
              push_minus_one->effects.stack->imm == 0xFFFFFFFFu);
        CHECK(push_minus_one->effects.unknown &&
              push_minus_one->effects.may_throw);
    }
    CHECK(check_pass_adapter("eh_lea_fs0", analysis, result));
}

void test_eh_push_cookie_structural_push() {
    // Same EH shape as test_eh_lea_fs0, but the GS triple ends in push eax
    // instead of mov [ebp-0x14],eax. P1 must keep the GS push as the existing
    // EH prologue Structural/None opaque push, never a CallArgPush.
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x6A, 0xFF,                                      // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,                    // push handler imm32
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,        // mov eax,fs:[0]
        0x50,                                            // push eax
        0x83, 0xEC, 0x10,                                // sub esp,0x10
        0x8B, 0x05, 0x00, 0x30, 0x00, 0x70,              // mov eax,[0x70003000]
        0x33, 0xC5,                                      // xor eax,ebp
        0x50,                                            // push eax (GS cookie)
        0x8D, 0x45, 0xF4,                                // lea eax,[ebp-0xC]
        0x64, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00,        // mov fs:[0],eax
        0x8B, 0x4D, 0xF4,                                // mov ecx,[ebp-0xC]
        0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,        // mov fs:[0],ecx
        0x59,                                            // pop ecx (GS temp)
        0x8B, 0xE5,                                      // mov esp,ebp
        0x5D, 0xC3,
    };
    const guest_ea base = 0x7000D000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("eh_push_cookie", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    CHECK(kind_at(p, base + 0, ActionKind::FrameStructure));  // push ebp
    CHECK(kind_at(p, base + 1, ActionKind::FrameStructure));  // mov ebp,esp
    CHECK(opaque_at(p, base + 3, OpaqueReason::EhStructuralForm));
    CHECK(opaque_at(p, base + 5, OpaqueReason::EhStructuralForm));
    CHECK(opaque_at(p, base + 10, OpaqueReason::SegmentAccessForm));
    CHECK(opaque_at(p, base + 17, OpaqueReason::EhStructuralForm));
    CHECK(kind_at(p, base + 18, ActionKind::FrameStructure));  // sub esp
    CHECK(opaque_at(p, base + 21,
                    OpaqueReason::UnsupportedMemoryAddressForm));
    CHECK(opaque_at(p, base + 27, OpaqueReason::FrameRegisterValue));
    CHECK(opaque_at(p, base + 29, OpaqueReason::EhStructuralForm));
    const ActionNode* gs_push = node_at(p, base + 29);
    CHECK(gs_push != nullptr);
    if (gs_push != nullptr) {
        CHECK(gs_push->kind == ActionKind::Opaque);
        CHECK(gs_push->kind != ActionKind::CallArgPush);
        CHECK(gs_push->effects.stack.has_value() &&
              gs_push->effects.stack->op ==
                  age::engine::codegen::action::StackOp::Push &&
              gs_push->effects.stack->width_bits == 32 &&
              gs_push->effects.stack->imm == 0);
        CHECK(gs_push->effects.unknown && gs_push->effects.may_throw);
    }
    CHECK(kind_at(p, base + 30, ActionKind::AddressOf));
    CHECK(opaque_at(p, base + 33, OpaqueReason::SegmentAccessForm));
    CHECK(kind_at(p, base + 40, ActionKind::Load));
    CHECK(opaque_at(p, base + 43, OpaqueReason::SegmentAccessForm));
    CHECK(kind_at(p, base + 51, ActionKind::FrameStructure));  // mov esp,ebp
    CHECK(kind_at(p, base + 53, ActionKind::FrameStructure));  // pop ebp
    CHECK(kind_at(p, base + 54, ActionKind::Return));
    CHECK(check_pass_adapter("eh_push_cookie", analysis, result));
}

void test_leave_frame_structure() {
    // Standard EBP leave epilogue: the analyzer accepts it and P1 must map the
    // single source instruction to FrameStructure/Leave, not the fallback
    // Opaque. This is the guard that fails if only the analyzer is changed.
    const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xC9, 0xC3};
    const guest_ea base = 0x7000C000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("leave_frame_structure", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    const ActionNode* leave = node_at(p, base + 6u);
    CHECK(leave != nullptr);
    if (leave != nullptr) {
        CHECK(leave->kind == ActionKind::FrameStructure);
        CHECK(leave->kind != ActionKind::Opaque);
        if (leave->kind == ActionKind::FrameStructure) {
            const auto& payload = std::get<FrameStructurePayload>(leave->payload);
            CHECK(payload.kind == FrameStructureKind::Leave);
        }
        CHECK(leave->effects.stack.has_value());
        if (leave->effects.stack.has_value()) {
            CHECK(leave->effects.stack->op == StackOp::Leave);
            CHECK(leave->effects.stack->width_bits == 32);
        }
        CHECK(!leave->effects.unknown);
    }
    // P1 still has the existing 26-rule order (the existing FrameStructure
    // rule is reused; no dedicated leave rule is added).
    CHECK(p1_machine_to_action_manifest().rule_order.size() == 26);
    CHECK(result.rule_hits.size() == analysis.insns.size());
    if (result.rule_hits.size() == analysis.insns.size()) {
        CHECK(result.rule_hits[3].rule == "P1.Structural.FrameStructure");
    }
    ActionProgramValidation validation;
    CHECK(validate_action_program(p, &validation));
    NodeId first;
    NodeId second;
    CHECK(age::engine::codegen::action::action_sources_unique(p, nullptr,
                                                              &first, &second));
    // FrameStructureKind::Leave requires StackOp::Leave.
    ActionProgram mismatched = p;
    bool mutated = false;
    for (ActionNode& node : mismatched.nodes) {
        if (node.sources.size() == 1 && node.sources[0].ea == base + 6u &&
            node.effects.stack.has_value()) {
            node.effects.stack->op = StackOp::RestoreStack;
            mutated = true;
        }
    }
    CHECK(mutated);
    ActionProgramValidation bad;
    CHECK(!validate_action_program(mismatched, &bad));
    CHECK(bad.code == "action.frame_shape");
    CHECK(check_pass_adapter("leave_frame_structure", analysis, result));
}

void test_hotpatch_entry_nop() {
    // Function-entry MSVC hotpatch nop: the analyzer accepts it and P1 must
    // map the entry source instruction to Nop via the existing P1.Value.Nop
    // rule, not the generic Assign fallback. This fails if only the analyzer
    // is changed.
    const Bytes code = {0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                        0xC9, 0xC3};
    const guest_ea base = 0x7000C100u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("hotpatch_entry_nop", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionProgram& p = result.program;
    const ActionNode* prefix = node_at(p, base);
    CHECK(prefix != nullptr);
    if (prefix != nullptr) {
        CHECK(prefix->kind == ActionKind::Nop);
        CHECK(prefix->kind != ActionKind::Assign);
        CHECK(prefix->kind != ActionKind::Opaque);
        CHECK(prefix->effects.regs.empty());
        CHECK(prefix->effects.mems.empty());
        CHECK(!prefix->effects.stack.has_value());
        CHECK(prefix->effects.flags_read == 0);
        CHECK(prefix->effects.flags_written == 0);
        CHECK(prefix->effects.flags_undefined == 0);
        CHECK(!prefix->effects.is_call);
        CHECK(!prefix->effects.unknown);
    }
    // The existing Nop rule is reused; rule_order still has 26 entries.
    CHECK(p1_machine_to_action_manifest().rule_order.size() == 26);
    CHECK(result.rule_hits.size() == analysis.insns.size());
    if (result.rule_hits.size() == analysis.insns.size()) {
        CHECK(result.rule_hits[0].rule == "P1.Value.Nop");
    }
    // push ebp / mov ebp,esp / leave stay FrameStructure.
    CHECK(kind_at(p, base + 2u, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 3u, ActionKind::FrameStructure));
    CHECK(kind_at(p, base + 8u, ActionKind::FrameStructure));
    ActionProgramValidation validation;
    CHECK(validate_action_program(p, &validation));
    NodeId first;
    NodeId second;
    CHECK(age::engine::codegen::action::action_sources_unique(p, nullptr,
                                                              &first, &second));
    CHECK(check_pass_adapter("hotpatch_entry_nop", analysis, result));
}

void test_ret_imm() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x5D, 0xC2, 0x08, 0x00};
    const guest_ea base = 0x70008000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult result = extract_actions_m1a(analysis);
    CHECK(check_common("ret_imm", analysis, result));
    if (!result.ok) {
        return;
    }
    const ActionNode* ret = node_at(result.program, base + 4);
    CHECK(ret != nullptr);
    if (ret != nullptr) {
        const auto& payload = std::get<
            age::engine::codegen::action::ReturnPayload>(ret->payload);
        CHECK(payload.ret_imm_bytes == 8);
    }
    CHECK(check_pass_adapter("ret_imm", analysis, result));
}

void test_determinism_and_no_ea_special_case() {
    const Bytes code = {
        0x55, 0x8B, 0xEC,
        0x83, 0xEC, 0x10,
        0x8B, 0x45, 0x08,
        0x01, 0xC8,
        0x39, 0xC8,
        0x5D, 0xC3,
    };
    FunctionAnalysis a;
    FunctionAnalysis b;
    if (!analyze_bytes(code, 0x401000u, &a) ||
        !analyze_bytes(code, 0x70009000u, &b)) {
        return;
    }
    const P1ExtractionResult first = extract_actions_m1a(a);
    const P1ExtractionResult second = extract_actions_m1a(a);
    CHECK(check_common("determinism", a, first));
    CHECK(first.ok && second.ok);
    if (!first.ok || !second.ok) {
        return;
    }
    CHECK(first.program == second.program);
    CHECK(first.rule_hits == second.rule_hits);

    const P1ExtractionResult other = extract_actions_m1a(b);
    CHECK(check_common("different_ea", b, other));
    if (!other.ok) {
        return;
    }
    CHECK(first.program.nodes.size() == other.program.nodes.size());
    if (first.program.nodes.size() == other.program.nodes.size()) {
        for (std::size_t i = 0; i < first.program.nodes.size(); ++i) {
            const ActionNode& x = first.program.nodes[i];
            const ActionNode& y = other.program.nodes[i];
            CHECK(x.kind == y.kind);
            CHECK(x.effects == y.effects);
            CHECK(x.payload == y.payload);
            CHECK(x.sources.size() == 1 && y.sources.size() == 1);
            if (x.sources.size() == 1 && y.sources.size() == 1) {
                CHECK(x.sources[0].length == y.sources[0].length);
                CHECK(x.sources[0].ea != y.sources[0].ea);
            }
        }
        for (std::size_t i = 0; i < first.rule_hits.size(); ++i) {
            CHECK(first.rule_hits[i].rule == other.rule_hits[i].rule);
            CHECK(first.rule_hits[i].reason_code ==
                  other.rule_hits[i].reason_code);
            CHECK(first.rule_hits[i].outcome == other.rule_hits[i].outcome);
        }
    }
    CHECK(first.program.function_ea != other.program.function_ea);
}

void test_m3_extra_forms() {
    // M-3 (review-impl-03-m1a-1): 8-bit Load, memory-source cmp/test, sbb
    // imm/mem subforms. Rule 17/19/20 already implement these; this fixture
    // pins the characterization evidence.
    {
        const Bytes code = {
            0x55, 0x8B, 0xEC,
            0x8A, 0x45, 0xFC,        // mov al,[ebp-4]   (8-bit local Load)
            0x8A, 0x43, 0x04,        // mov al,[ebx+4]   (8-bit general Load)
            0x3B, 0x45, 0x08,        // cmp eax,[ebp+8]  (memory-source cmp)
            0x85, 0x43, 0x04,        // test [ebx+4],eax (memory-destination test)
            0x83, 0xD8, 0x01,        // sbb eax,1        (sbb imm)
            0x1B, 0x45, 0x08,        // sbb eax,[ebp+8]  (sbb mem source)
            0x5D, 0xC3,
        };
        const guest_ea base = 0x7000B000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("m3_extra_forms", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        CHECK(kind_at(p, base + 3, ActionKind::Load));
        CHECK(kind_at(p, base + 6, ActionKind::Load));
        const ActionNode* load_local = node_at(p, base + 3);
        const ActionNode* load_general = node_at(p, base + 6);
        CHECK(load_local != nullptr && load_general != nullptr);
        if (load_local != nullptr) {
            const auto& payload = std::get<LoadPayload>(load_local->payload);
            CHECK(payload.dst_width_bits == 8);
            CHECK(payload.mem.width_bits == 8);
            CHECK(payload.mem.kind == MemoryKind::StackLocal);
        }
        if (load_general != nullptr) {
            const auto& payload = std::get<LoadPayload>(load_general->payload);
            CHECK(payload.dst_width_bits == 8);
            CHECK(payload.mem.width_bits == 8);
            CHECK(payload.mem.kind == MemoryKind::General);
            CHECK(payload.mem.has_base && payload.mem.base == Gpr32::Ebx);
        }
        CHECK(kind_at(p, base + 9, ActionKind::Compare));
        const ActionNode* cmp_mem = node_at(p, base + 9);
        CHECK(cmp_mem != nullptr);
        if (cmp_mem != nullptr) {
            const auto& payload = std::get<ComparePayload>(cmp_mem->payload);
            CHECK(payload.kind == age::engine::codegen::action::CompareKind::Cmp);
            CHECK(payload.width_bits == 32);
            CHECK(payload.rhs.kind ==
                  age::engine::codegen::action::ValueKind::Memory);
        }
        // test with a memory operand has the memory as operand[0] (dst); F1
        // accepts it as compare_only, and the frozen P1 boundary classifies
        // memory-dst Cmp/Test as Opaque{UnsupportedMemoryAddressForm} (rule 23)
        // while still keeping the memory/flags effects. Typed Compare memory
        // sources are covered by `cmp eax,[ebp+8]` above and the 32/8
        // reg/imm forms in test_alu_compare.
        CHECK(opaque_at(p, base + 12,
                        OpaqueReason::UnsupportedMemoryAddressForm));
        const ActionNode* test_mem = node_at(p, base + 12);
        CHECK(test_mem != nullptr);
        if (test_mem != nullptr) {
            CHECK(test_mem->effects.mems.size() == 1 &&
                  test_mem->effects.mems[0].read &&
                  !test_mem->effects.mems[0].write);
            CHECK(test_mem->effects.flags_written != 0);
        }
        CHECK(kind_at(p, base + 15, ActionKind::IntOp));
        CHECK(kind_at(p, base + 18, ActionKind::IntOp));
        const ActionNode* sbb_imm = node_at(p, base + 15);
        const ActionNode* sbb_mem = node_at(p, base + 18);
        CHECK(sbb_imm != nullptr && sbb_mem != nullptr);
        if (sbb_imm != nullptr) {
            const auto& payload = std::get<IntOpPayload>(sbb_imm->payload);
            CHECK(payload.op == IntOpKind::SubBorrow);
            CHECK(payload.has_source);
            CHECK(payload.source.kind ==
                  age::engine::codegen::action::ValueKind::Immediate);
        }
        if (sbb_mem != nullptr) {
            const auto& payload = std::get<IntOpPayload>(sbb_mem->payload);
            CHECK(payload.op == IntOpKind::SubBorrow);
            CHECK(payload.has_source);
            CHECK(payload.source.kind ==
                  age::engine::codegen::action::ValueKind::Memory);
        }
        CHECK(check_pass_adapter("m3_extra_forms", analysis, result));
    }
    // Typed memory-source Cmp forms with a general base (32-bit and 8-bit).
    {
        const Bytes code = {
            0x55, 0x8B, 0xEC,
            0x3B, 0x4B, 0x04,  // cmp ecx,[ebx+4]   (32-bit general memory source)
            0x3A, 0x43, 0x04,  // cmp al,[ebx+4]    (8-bit general memory source)
            0x5D, 0xC3,
        };
        const guest_ea base = 0x7000E000u;
        FunctionAnalysis analysis;
        if (analyze_bytes(code, base, &analysis)) {
            const P1ExtractionResult result = extract_actions_m1a(analysis);
            CHECK(check_common("m3_cmp_mem", analysis, result));
            if (result.ok) {
                CHECK(kind_at(result.program, base + 3, ActionKind::Compare));
                CHECK(kind_at(result.program, base + 6, ActionKind::Compare));
                const ActionNode* cmp32 = node_at(result.program, base + 3);
                const ActionNode* cmp8 = node_at(result.program, base + 6);
                CHECK(cmp32 != nullptr && cmp8 != nullptr);
                if (cmp32 != nullptr) {
                    const auto& payload =
                        std::get<ComparePayload>(cmp32->payload);
                    CHECK(payload.kind ==
                          age::engine::codegen::action::CompareKind::Cmp);
                    CHECK(payload.width_bits == 32);
                    CHECK(payload.rhs.kind ==
                          age::engine::codegen::action::ValueKind::Memory);
                    CHECK(payload.rhs.mem.kind == MemoryKind::General);
                }
                if (cmp8 != nullptr) {
                    const auto& payload =
                        std::get<ComparePayload>(cmp8->payload);
                    CHECK(payload.width_bits == 8);
                    CHECK(payload.rhs.kind ==
                          age::engine::codegen::action::ValueKind::Memory);
                    CHECK(payload.rhs.mem.width_bits == 8);
                }
                CHECK(check_pass_adapter("m3_cmp_mem", analysis, result));
            }
        }
    }
    // Loop back-edge (jne to cmp) and multiple returns.
    {
        const Bytes loop = {
            0x55, 0x8B, 0xEC,
            0x39, 0xC8,        // cmp eax,ecx
            0x75, 0xFC,        // jne -> cmp (back edge)
            0x5D, 0xC3,
        };
        const guest_ea base = 0x7000C000u;
        FunctionAnalysis analysis;
        if (analyze_bytes(loop, base, &analysis)) {
            const P1ExtractionResult result = extract_actions_m1a(analysis);
            CHECK(check_common("loop_cfg", analysis, result));
            if (result.ok) {
                const ActionProgram& p = result.program;
                CHECK(p.blocks.size() >= 2);
                CHECK(kind_at(p, base + 5, ActionKind::Branch));
                const ActionNode* branch = node_at(p, base + 5);
                CHECK(branch != nullptr);
                if (branch != nullptr) {
                    const auto& payload = std::get<
                        age::engine::codegen::action::BranchPayload>(
                        branch->payload);
                    CHECK(payload.target.value < p.blocks.size());
                    if (payload.target.value < p.blocks.size()) {
                        const auto& target_block = p.blocks[payload.target.value];
                        CHECK(target_block.label_ea.has_value() &&
                              *target_block.label_ea == base + 3);
                        bool back_edge = false;
                        for (const auto& successor : target_block.successors) {
                            if (successor.value == payload.target.value) {
                                back_edge = true;
                            }
                        }
                        CHECK(back_edge);
                    }
                }
                CHECK(check_pass_adapter("loop_cfg", analysis, result));
            }
        }
    }
    {
        const Bytes multi_return = {
            0x55, 0x8B, 0xEC,
            0x39, 0xC8,        // cmp eax,ecx
            0x74, 0x02,        // je -> second return
            0x5D, 0xC3,        // pop ebp; ret (first return)
            0x5D, 0xC3,        // pop ebp; ret (second return)
        };
        const guest_ea base = 0x7000D000u;
        FunctionAnalysis analysis;
        if (analyze_bytes(multi_return, base, &analysis)) {
            const P1ExtractionResult result = extract_actions_m1a(analysis);
            CHECK(check_common("multi_return_cfg", analysis, result));
            if (result.ok) {
                const ActionProgram& p = result.program;
                CHECK(p.blocks.size() == 3);
                int returns = 0;
                for (const ActionNode& node : p.nodes) {
                    if (node.kind == ActionKind::Return) {
                        ++returns;
                    }
                }
                CHECK(returns == 2);
                CHECK(kind_at(p, base + 8, ActionKind::Return));
                CHECK(kind_at(p, base + 10, ActionKind::Return));
                CHECK(p.blocks.size() == 3 &&
                      p.blocks[0].successors.size() == 2);
                CHECK(check_pass_adapter("multi_return_cfg", analysis, result));
            }
        }
    }
}

void test_terminal_set_abicall_reserved() {
    // M-1/L-2 closure: AbiCall is reserved, never legal/accepted in M1a;
    // legal actions accept; non-legal (Nop/AddressOf/...) reject.
    const age::engine::codegen::HelperCatalog catalog =
        age::engine::codegen::make_m1a_helper_catalog();
    const age::engine::codegen::P7TerminalSet terminal =
        age::engine::codegen::make_m1a_terminal_set();
    ActionNode node;
    node.id = NodeId{1};
    node.kind = ActionKind::AbiCall;
    node.sources.push_back(age::engine::codegen::SourceRef{0x401000u, 1});
    CHECK(!terminal.is_legal_action(ActionKind::AbiCall));
    CHECK(terminal.is_reserved_action(ActionKind::AbiCall));
    CHECK(!terminal.accepts(node, catalog));
    for (const ActionKind kind :
         {ActionKind::Assign, ActionKind::Load, ActionKind::Store,
          ActionKind::IntOp, ActionKind::Compare, ActionKind::Branch,
          ActionKind::Jump, ActionKind::Return, ActionKind::CalleeSavedSave,
          ActionKind::CalleeSavedRestore}) {
        CHECK(terminal.is_legal_action(kind));
        ActionNode legal = node;
        legal.kind = kind;
        CHECK(terminal.accepts(legal, catalog));
    }
    for (const ActionKind kind :
         {ActionKind::AddressOf, ActionKind::FrameStructure,
          ActionKind::CallArgPush, ActionKind::CallCleanup, ActionKind::Nop,
          ActionKind::CallSite, ActionKind::Opaque}) {
        CHECK(!terminal.is_legal_action(kind));
        CHECK(!terminal.is_reserved_action(kind));
        ActionNode non_legal = node;
        non_legal.kind = kind;
        CHECK(!terminal.accepts(non_legal, catalog));
    }
    ActionNode assign = node;
    assign.kind = ActionKind::Assign;
    age::engine::codegen::HelperCatalog drifted = catalog;
    drifted.version = catalog.version + 1;
    CHECK(!terminal.accepts(assign, drifted));
    age::engine::codegen::action::Requirement helper_requirement;
    helper_requirement.kind =
        age::engine::codegen::action::Requirement::Kind::Helper;
    helper_requirement.id =
        static_cast<u32>(age::engine::codegen::HelperId::MemRd32);
    helper_requirement.owner = age::engine::codegen::Owner::Module03;
    ActionNode with_helper = assign;
    with_helper.requirements.push_back(helper_requirement);
    CHECK(terminal.accepts(with_helper, catalog));
    age::engine::codegen::HelperCatalog unimplemented = catalog;
    for (auto& capability : unimplemented.capabilities) {
        if (capability.id == age::engine::codegen::HelperId::MemRd32) {
            capability.implemented = false;
        }
    }
    CHECK(!terminal.accepts(with_helper, unimplemented));
    CHECK(terminal.version == age::engine::codegen::kM1aTerminalSetVersion);

    // M1b frozen terminal set v2 moves AbiCall from reserved into legal (data
    // only; M1b helper selection/P7 are not implemented in this slice).
    const age::engine::codegen::P7TerminalSet m1b =
        age::engine::codegen::make_m1b_terminal_set();
    CHECK(m1b.version == age::engine::codegen::kM1bTerminalSetVersion);
    CHECK(m1b.is_legal_action(ActionKind::AbiCall));
    CHECK(!m1b.is_reserved_action(ActionKind::AbiCall));
    CHECK(m1b.reserved_actions.empty());
    CHECK(m1b.accepts(node, catalog));
    CHECK(m1b.legal_actions.size() == terminal.legal_actions.size() + 1);
    // M1b-1b enables the AnalysisId=5 ActionLoweringPlan type mapping (P6
    // publishes it); the value type lives in action_lowering.h.
    CHECK(age::engine::codegen::analysis_value_type_matches(
        age::engine::codegen::AnalysisId::ActionLoweringPlan,
        typeid(std::shared_ptr<
               const age::engine::codegen::ActionLoweringPlan>)));
}

void test_m1b_abicall_validation() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea base = 0x7000A800u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult good = extract_actions_m1a(analysis);
    CHECK(good.ok);
    if (!good.ok) {
        return;
    }
    ActionProgram program = good.program;
    program.version = ActionIrVersion::M1b;
    ActionNode* target = nullptr;
    for (ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::Assign) {
            target = &node;
            break;
        }
    }
    CHECK(target != nullptr);
    if (target == nullptr) {
        return;
    }
    target->kind = ActionKind::AbiCall;
    target->inputs.clear();
    target->outputs.clear();
    target->effects = age::engine::codegen::action::EffectSet{};
    target->effects.is_call = true;
    target->effects.unknown = true;
    AbiCallPayload payload;
    payload.call_ea = target->sources.front().ea;
    payload.target_ea = 0x7000A900u;
    payload.host_symbol = "age::engine::generated::lift_fn_1_7000A900";
    AbiCallArg arg;
    arg.kind = AbiCallArgKind::Gpr;
    arg.gpr = Gpr32::Ecx;
    arg.push_ea = base + 1;
    payload.args.push_back(arg);
    target->payload = payload;
    ActionProgramValidation validation;
    CHECK(validate_action_program(program, &validation));

    ActionProgram m1a = program;
    m1a.version = ActionIrVersion::M1a;
    CHECK(!validate_action_program(m1a, &validation));
    CHECK(validation.code == "action.abicall_unimplemented");

    ActionProgram bad_target = program;
    for (ActionNode& node : bad_target.nodes) {
        if (node.kind == ActionKind::AbiCall) {
            std::get<AbiCallPayload>(node.payload).target_ea = 0;
        }
    }
    CHECK(!validate_action_program(bad_target, &validation));
    CHECK(validation.code == "action.abicall_target");

    ActionProgram bad_arg = program;
    for (ActionNode& node : bad_arg.nodes) {
        if (node.kind == ActionKind::AbiCall) {
            std::get<AbiCallPayload>(node.payload).args[0].gpr = Gpr32::Esp;
        }
    }
    CHECK(!validate_action_program(bad_arg, &validation));
    CHECK(validation.code == "action.abicall_arg");

    ActionProgram bad_version = program;
    bad_version.version = static_cast<ActionIrVersion>(3);
    CHECK(!validate_action_program(bad_version, &validation));
    CHECK(validation.code == "action.version");

    // StackArg AbiCall argument: valid shape preserves the push source, while
    // a zero push EA or a misaligned stack displacement fails closed.
    {
        ActionProgram stack_program = program;
        for (ActionNode& node : stack_program.nodes) {
            if (node.kind != ActionKind::AbiCall) {
                continue;
            }
            auto& p = std::get<AbiCallPayload>(node.payload);
            p.args.clear();
            AbiCallArg arg;
            arg.kind = AbiCallArgKind::StackArg;
            arg.stack_disp = 8;
            arg.push_ea = base + 1;
            p.args.push_back(arg);
        }
        CHECK(validate_action_program(stack_program, &validation));
        ActionProgram bad_push_ea = stack_program;
        for (ActionNode& node : bad_push_ea.nodes) {
            if (node.kind == ActionKind::AbiCall) {
                std::get<AbiCallPayload>(node.payload).args[0].push_ea = 0;
            }
        }
        CHECK(!validate_action_program(bad_push_ea, &validation));
        CHECK(validation.code == "action.abicall_arg");
        ActionProgram bad_disp = stack_program;
        for (ActionNode& node : bad_disp.nodes) {
            if (node.kind == ActionKind::AbiCall) {
                std::get<AbiCallPayload>(node.payload).args[0].stack_disp = 10;
            }
        }
        CHECK(!validate_action_program(bad_disp, &validation));
        CHECK(validation.code == "action.abicall_arg");
    }
}

void test_failure_atomicity_and_validation() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea base = 0x7000A000u;
    FunctionAnalysis valid;
    if (!analyze_bytes(code, base, &valid)) {
        return;
    }
    const P1ExtractionResult good = extract_actions_m1a(valid);
    CHECK(good.ok);
    if (!good.ok) {
        return;
    }
    ActionProgramValidation validation;
    CHECK(validate_action_program(good.program, &validation));

    const auto expect_failure = [&](const FunctionAnalysis& bad,
                                    const char* label) {
        const P1ExtractionResult result = extract_actions_m1a(bad);
        if (result.ok || result.changed || !result.program.blocks.empty() ||
            !result.program.nodes.empty() || !result.rule_hits.empty() ||
            result.diagnostics.empty()) {
            std::fprintf(stderr,
                         "%s: expected failed extraction without a partial "
                         "program\n",
                         label);
            ++g_failures;
            return;
        }
        ++g_checks;
    };

    expect_failure(FunctionAnalysis{}, "empty_analysis");
    {
        FunctionAnalysis bad = valid;
        bad.insns[0].insn.ea = bad.insns[0].insn.ea + 1;
        expect_failure(bad, "ea_mismatch");
    }
    {
        FunctionAnalysis bad = valid;
        bad.normal_ranges.clear();
        expect_failure(bad, "empty_normal_ranges");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.entry_block = 999;
        expect_failure(bad, "entry_out_of_range");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.blocks[0].successors.push_back(999);
        expect_failure(bad, "successor_out_of_range");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.blocks[0].insn_indices.push_back(
            bad.cfg.blocks[0].insn_indices.front());
        expect_failure(bad, "duplicate_block_instruction");
    }
    {
        FunctionAnalysis bad = valid;
        bad.facts.call_sites.push_back(age::engine::codegen::CallSiteFact{});
        bad.facts.call_sites.back().ea = bad.insns[0].insn.ea;
        bad.facts.call_sites.push_back(bad.facts.call_sites.back());
        expect_failure(bad, "duplicate_call_fact");
    }

    // Validation rejects empty programs and the reserved AbiCall kind.
    ActionProgram empty;
    ActionProgramValidation empty_error;
    CHECK(!validate_action_program(empty, &empty_error));
    CHECK(!empty_error.code.empty());

    ActionProgram abi = good.program;
    abi.nodes[0].kind = ActionKind::AbiCall;
    ActionProgramValidation abi_error;
    CHECK(!validate_action_program(abi, &abi_error));
    CHECK(abi_error.code == "action.abicall_unimplemented");

    ActionProgram mismatch = good.program;
    mismatch.nodes[0].kind = ActionKind::Load;  // payload stays Assign
    ActionProgramValidation mismatch_error;
    CHECK(!validate_action_program(mismatch, &mismatch_error));
    CHECK(mismatch_error.code == "action.payload_mismatch");

    ActionProgram unattached = good.program;
    unattached.blocks[0].nodes.pop_back();
    ActionProgramValidation unattached_error;
    CHECK(!validate_action_program(unattached, &unattached_error));
    CHECK(unattached_error.code == "action.node_unattached");
}

void test_p1_alignment_negatives() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08,
                        0x89, 0xC8, 0x5D, 0xC3};
    const guest_ea base = 0x7000B000u;
    FunctionAnalysis valid;
    if (!analyze_bytes(code, base, &valid)) {
        return;
    }
    const P1ExtractionResult good = extract_actions_m1a(valid);
    CHECK(good.ok);
    if (!good.ok) {
        return;
    }
    const auto expect_reject = [&](const FunctionAnalysis& bad,
                                   const char* label) {
        const P1ExtractionResult result = extract_actions_m1a(bad);
        const bool rejected =
            !result.ok && !result.changed && result.program.blocks.empty() &&
            result.program.nodes.empty() &&
            result.rule_hits.empty() &&
            !result.diagnostics.empty() &&
            result.diagnostics.front().code == "p1.input_invariant" &&
            result.diagnostics.front().form == "p1_input";
        if (!rejected) {
            std::fprintf(stderr, "%s: expected p1.input_invariant rejection\n",
                         label);
            ++g_failures;
        }
        ++g_checks;
    };
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[2].insn.operands[1].mem.disp += 4;  // operand memory shape
        expect_reject(bad, "operand_mem_disp");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[3].insn.operand_width_bits = 16;  // width
        expect_reject(bad, "operand_width");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[1].insn.encoding =
            age::engine::codegen::InstructionEncoding::Vex;  // encoding
        expect_reject(bad, "encoding");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[2].facts.flags.read ^= age::engine::codegen::kFlagCf;
        expect_reject(bad, "facts_flags");
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[2].effects->flags.read ^=
            age::engine::codegen::kFlagCf;  // effects flags
        expect_reject(bad, "effects_flags");
    }
    {
        FunctionAnalysis bad = valid;
        CHECK(!bad.cfg.insns[3].effects->regs.empty());
        if (!bad.cfg.insns[3].effects->regs.empty()) {
            bad.cfg.insns[3].effects->regs.front().byte_offset ^= 1;
            expect_reject(bad, "effects_regs");
        }
    }
    {
        FunctionAnalysis bad = valid;
        CHECK(bad.cfg.insns[2].effects->mem.has_value());
        if (bad.cfg.insns[2].effects->mem.has_value()) {
            bad.cfg.insns[2].effects->mem->disp += 4;
            expect_reject(bad, "effects_mem");
        }
    }
    {
        FunctionAnalysis bad = valid;
        bad.cfg.insns[2].effects.reset();
        expect_reject(bad, "effects_missing");
    }
}

void test_sparse_node_lookup_and_source_uniqueness() {
    const Bytes code = {0x55, 0x8B, 0xEC, 0x90, 0x5D, 0xC3};
    const guest_ea base = 0x7000C000u;
    FunctionAnalysis analysis;
    if (!analyze_bytes(code, base, &analysis)) {
        return;
    }
    const P1ExtractionResult good = extract_actions_m1a(analysis);
    CHECK(good.ok);
    if (!good.ok) {
        return;
    }
    const ActionProgram& program = good.program;
    ActionProgramValidation validation;
    CHECK(validate_action_program(program, &validation));
    for (const ActionNode& node : program.nodes) {
        CHECK(age::engine::codegen::action::action_node_by_id(program,
                                                              node.id) ==
              &node);
    }
    CHECK(age::engine::codegen::action::action_node_by_id(program,
                                                          NodeId{0}) ==
          nullptr);
    CHECK(age::engine::codegen::action::action_node_by_id(program,
                                                          NodeId{999}) ==
          nullptr);
    const ActionNode* nop = nullptr;
    for (const ActionNode& node : program.nodes) {
        if (node.kind == ActionKind::Nop) {
            nop = &node;
        }
    }
    CHECK(nop != nullptr);
    if (nop == nullptr) {
        return;
    }
    const NodeId removed = nop->id;
    ActionProgram sparse = program;
    sparse.nodes.erase(
        std::remove_if(sparse.nodes.begin(), sparse.nodes.end(),
                       [removed](const ActionNode& node) {
                           return node.id == removed;
                       }),
        sparse.nodes.end());
    for (age::engine::codegen::action::ActionBlock& block : sparse.blocks) {
        block.nodes.erase(
            std::remove(block.nodes.begin(), block.nodes.end(), removed),
            block.nodes.end());
    }
    CHECK(validate_action_program(sparse, &validation));
    CHECK(sparse.nodes.size() == program.nodes.size() - 1);
    CHECK(age::engine::codegen::action::action_node_by_id(sparse, removed) ==
          nullptr);
    for (const ActionNode& node : sparse.nodes) {
        CHECK(age::engine::codegen::action::action_node_by_id(sparse,
                                                              node.id) ==
              &node);
    }
    // Sparse IDs are not compressed or renumbered.
    CHECK(sparse.nodes.front().id == program.nodes.front().id);
    CHECK(sparse.nodes.back().id == program.nodes.back().id);
    // Global source-EA uniqueness helper: positive and two duplicate forms.
    guest_ea duplicate_ea = 0;
    NodeId first{};
    NodeId second{};
    CHECK(age::engine::codegen::action::action_sources_unique(
        program, &duplicate_ea, &first, &second));
    ActionProgram cross_node_duplicate = program;
    cross_node_duplicate.nodes[1].sources.front().ea =
        cross_node_duplicate.nodes[0].sources.front().ea;
    CHECK(validate_action_program(cross_node_duplicate, &validation));
    CHECK(!age::engine::codegen::action::action_sources_unique(
        cross_node_duplicate, &duplicate_ea, &first, &second));
    CHECK(duplicate_ea ==
          cross_node_duplicate.nodes[0].sources.front().ea);
    CHECK(first.value == cross_node_duplicate.nodes[0].id.value);
    CHECK(second.value == cross_node_duplicate.nodes[1].id.value);
    ActionProgram same_node_duplicate = program;
    same_node_duplicate.nodes[0].sources.push_back(
        same_node_duplicate.nodes[0].sources.front());
    CHECK(validate_action_program(same_node_duplicate, &validation));
    CHECK(!age::engine::codegen::action::action_sources_unique(
        same_node_duplicate, &duplicate_ea, &first, &second));
    CHECK(first.value == same_node_duplicate.nodes[0].id.value);
    CHECK(second.value == same_node_duplicate.nodes[0].id.value);
}

void test_analyzer_accepted_lowering_gap_forms() {
    // mul edx / seto cl: the analyzer accepts both; P1 has no typed rule and
    // must keep them as Opaque{NoExtractionRule} with the new concrete Op
    // (not Unclassified), or validate_action_program fails action.opaque_shape.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xBA, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xE2, 0x0F,
                            0x90, 0xC1, 0x5D, 0xC3};
        const guest_ea base = 0x7000D000u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("mul_setcc_opaque", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        const ActionNode* mul = node_at(p, base + 13u);
        CHECK(mul != nullptr);
        if (mul != nullptr) {
            CHECK(mul->kind == ActionKind::Opaque);
            const auto& payload = std::get<OpaquePayload>(mul->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == age::engine::codegen::Op::Mul);
            CHECK(mul->effects.unknown);
            CHECK(mul->effects.flags_written ==
                  (age::engine::codegen::kFlagCf |
                   age::engine::codegen::kFlagOf));
            CHECK((mul->effects.flags_undefined &
                   (age::engine::codegen::kFlagZf |
                    age::engine::codegen::kFlagSf)) ==
                  (age::engine::codegen::kFlagZf |
                   age::engine::codegen::kFlagSf));
            bool saw_eax_write = false;
            bool saw_edx_write = false;
            bool saw_eax_read = false;
            bool saw_edx_read = false;
            for (const auto& effect : mul->effects.regs) {
                if (effect.gpr != Gpr32::Eax || effect.width_bits != 32) {
                    if (effect.gpr == Gpr32::Edx && effect.width_bits == 32) {
                        saw_edx_write |= effect.write;
                        saw_edx_read |= effect.read;
                    }
                    continue;
                }
                saw_eax_write |= effect.write;
                saw_eax_read |= effect.read;
            }
            CHECK(saw_eax_read);
            CHECK(saw_eax_write);
            CHECK(saw_edx_read);
            CHECK(saw_edx_write);
        }
        const ActionNode* seto = node_at(p, base + 15u);
        CHECK(seto != nullptr);
        if (seto != nullptr) {
            CHECK(seto->kind == ActionKind::Opaque);
            const auto& payload = std::get<OpaquePayload>(seto->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == age::engine::codegen::Op::Setcc);
            CHECK(seto->effects.unknown);
            CHECK(seto->effects.flags_read == age::engine::codegen::kFlagOf);
            CHECK(seto->effects.flags_written == 0);
            bool saw_cl_write = false;
            for (const auto& effect : seto->effects.regs) {
                if (effect.gpr == Gpr32::Ecx && effect.width_bits == 8 &&
                    effect.byte_offset == 0 && !effect.read && effect.write) {
                    saw_cl_write = true;
                }
            }
            CHECK(saw_cl_write);
        }
        ActionProgramValidation validation;
        CHECK(validate_action_program(p, &validation));
        CHECK(check_pass_adapter("mul_setcc_opaque", analysis, result));
    }
    // neg / shl / rep stosd: same Opaque fallback and effect preservation.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB9, 0x03, 0x00, 0x00, 0x00,
                            0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00,
                            0x00, 0x00, 0xF7, 0xE2, 0x0F, 0x90, 0xC1, 0xF7,
                            0xD9, 0xC1, 0xE0, 0x10, 0xBF, 0x00, 0x01, 0x00,
                            0x00, 0xB9, 0x04, 0x00, 0x00, 0x00, 0xF3, 0xAB,
                            0x5D, 0xC3};
        const guest_ea base = 0x7000D100u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("neg_shl_stosd_opaque", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        const auto expect_opaque = [&](guest_ea ea,
                                       age::engine::codegen::Op op) {
            const ActionNode* node = node_at(p, ea);
            if (node == nullptr || node->kind != ActionKind::Opaque) {
                std::fprintf(stderr, "EA 0x%08X: expected Opaque\n",
                             static_cast<unsigned>(ea));
                ++g_failures;
                return static_cast<const ActionNode*>(nullptr);
            }
            const auto& payload = std::get<OpaquePayload>(node->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == op);
            CHECK(node->effects.unknown);
            return node;
        };
        const ActionNode* neg =
            expect_opaque(base + 23u, age::engine::codegen::Op::Neg);
        if (neg != nullptr) {
            CHECK(neg->effects.flags_written ==
                  (age::engine::codegen::kFlagCf |
                   age::engine::codegen::kFlagZf |
                   age::engine::codegen::kFlagSf |
                   age::engine::codegen::kFlagOf));
            bool saw_ecx_rw = false;
            for (const auto& effect : neg->effects.regs) {
                if (effect.gpr == Gpr32::Ecx && effect.width_bits == 32 &&
                    effect.read && effect.write) {
                    saw_ecx_rw = true;
                }
            }
            CHECK(saw_ecx_rw);
        }
        const ActionNode* shl =
            expect_opaque(base + 25u, age::engine::codegen::Op::Shl);
        if (shl != nullptr) {
            CHECK(shl->effects.flags_written ==
                  (age::engine::codegen::kFlagCf |
                   age::engine::codegen::kFlagZf));
            CHECK(shl->effects.flags_undefined ==
                  (age::engine::codegen::kFlagSf |
                   age::engine::codegen::kFlagOf));
        }
        const ActionNode* stosd =
            expect_opaque(base + 38u, age::engine::codegen::Op::Stosd);
        if (stosd != nullptr) {
            CHECK(stosd->effects.flags_read == 0);
            CHECK(stosd->effects.flags_written == 0);
            CHECK(stosd->effects.mems.size() == 1);
            if (stosd->effects.mems.size() == 1) {
                const auto& mem = stosd->effects.mems[0];
                CHECK(mem.kind == MemoryKind::General);
                CHECK(mem.width_bits == 32);
                CHECK(mem.has_base);
                CHECK(mem.base == Gpr32::Edi);
                CHECK(mem.write);
                CHECK(!mem.read);
            }
        }
        ActionProgramValidation validation;
        CHECK(validate_action_program(p, &validation));
    }
    // cdq / idiv ecx: the analyzer accepts both; P1 has no typed rule and must
    // keep them Opaque{NoExtractionRule} with the concrete Ops and effects.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0x99, 0xB9, 0x02, 0x00, 0x00, 0x00, 0xF7, 0xF9,
                            0x5D, 0xC3};
        const guest_ea base = 0x7000D200u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("cdq_idiv_opaque", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        const ActionNode* cdq = node_at(p, base + 8u);
        CHECK(cdq != nullptr);
        if (cdq != nullptr) {
            CHECK(cdq->kind == ActionKind::Opaque);
            const auto& payload = std::get<OpaquePayload>(cdq->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == age::engine::codegen::Op::Cdq);
            CHECK(cdq->effects.unknown);
            CHECK(cdq->effects.flags_read == 0);
            CHECK(cdq->effects.flags_written == 0);
            CHECK(cdq->effects.flags_undefined == 0);
            bool saw_eax_read = false;
            bool saw_edx_write = false;
            for (const auto& effect : cdq->effects.regs) {
                if (effect.gpr == Gpr32::Eax && effect.width_bits == 32 &&
                    effect.read && !effect.write) {
                    saw_eax_read = true;
                }
                if (effect.gpr == Gpr32::Edx && effect.width_bits == 32 &&
                    effect.write && !effect.read) {
                    saw_edx_write = true;
                }
            }
            CHECK(saw_eax_read);
            CHECK(saw_edx_write);
        }
        const ActionNode* idiv = node_at(p, base + 14u);
        CHECK(idiv != nullptr);
        if (idiv != nullptr) {
            CHECK(idiv->kind == ActionKind::Opaque);
            const auto& payload = std::get<OpaquePayload>(idiv->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == age::engine::codegen::Op::Idv);
            CHECK(idiv->effects.unknown);
            CHECK(idiv->effects.flags_read == 0);
            CHECK(idiv->effects.flags_written == 0);
            CHECK(idiv->effects.flags_undefined ==
                  age::engine::codegen::kArithmeticFlags);
            CHECK(idiv->effects.regs.size() == 5);
            bool saw_eax_read = false;
            bool saw_edx_read = false;
            bool saw_ecx_read = false;
            bool saw_eax_write = false;
            bool saw_edx_write = false;
            for (const auto& effect : idiv->effects.regs) {
                if (effect.gpr != Gpr32::Eax && effect.gpr != Gpr32::Edx &&
                    effect.gpr != Gpr32::Ecx) {
                    continue;
                }
                if (effect.width_bits != 32 || effect.byte_offset != 0) {
                    continue;
                }
                if (effect.gpr == Gpr32::Eax) {
                    saw_eax_read |= effect.read;
                    saw_eax_write |= effect.write;
                } else if (effect.gpr == Gpr32::Edx) {
                    saw_edx_read |= effect.read;
                    saw_edx_write |= effect.write;
                } else {
                    saw_ecx_read |= effect.read;
                }
            }
            CHECK(saw_eax_read);
            CHECK(saw_edx_read);
            CHECK(saw_ecx_read);
            CHECK(saw_eax_write);
            CHECK(saw_edx_write);
        }
        ActionProgramValidation validation;
        CHECK(validate_action_program(p, &validation));
        CHECK(check_pass_adapter("cdq_idiv_opaque", analysis, result));
    }
    // rol eax,0Bh: the analyzer accepts it; P1 has no typed rule and must keep
    // it Opaque{NoExtractionRule} with the concrete Op and RMW/flag effects.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0xC1, 0xC0, 0x0B, 0x5D, 0xC3};
        const guest_ea base = 0x7000D280u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("rol_opaque", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        const ActionNode* rol = node_at(p, base + 8u);
        CHECK(rol != nullptr);
        if (rol != nullptr) {
            CHECK(rol->kind == ActionKind::Opaque);
            const auto& payload = std::get<OpaquePayload>(rol->payload);
            CHECK(payload.reason == OpaqueReason::NoExtractionRule);
            CHECK(payload.op == age::engine::codegen::Op::Rol);
            CHECK(rol->effects.unknown);
            CHECK(rol->effects.flags_read == 0);
            CHECK(rol->effects.flags_written == age::engine::codegen::kFlagCf);
            CHECK(rol->effects.flags_undefined ==
                  age::engine::codegen::kFlagOf);
            bool saw_eax_rmw = false;
            for (const auto& effect : rol->effects.regs) {
                if (effect.gpr == Gpr32::Eax && effect.width_bits == 32 &&
                    effect.byte_offset == 0 && effect.read && effect.write) {
                    saw_eax_rmw = true;
                }
            }
            CHECK(saw_eax_rmw);
        }
        ActionProgramValidation validation;
        CHECK(validate_action_program(p, &validation));
        CHECK(check_pass_adapter("rol_opaque", analysis, result));
    }
    // LEA with a base-less indexed address keeps the existing P1 AddressOf
    // representation and the address fields.
    {
        const Bytes code = {0x55, 0x8B, 0xEC, 0xB8, 0x01, 0x00, 0x00, 0x00,
                            0x8D, 0x0C, 0x85, 0x04, 0x00, 0x00, 0x00, 0x5D,
                            0xC3};
        const guest_ea base = 0x7000D300u;
        FunctionAnalysis analysis;
        if (!analyze_bytes(code, base, &analysis)) {
            return;
        }
        const P1ExtractionResult result = extract_actions_m1a(analysis);
        CHECK(check_common("lea_base_less_indexed", analysis, result));
        if (!result.ok) {
            return;
        }
        const ActionProgram& p = result.program;
        const ActionNode* lea = node_at(p, base + 8u);
        CHECK(lea != nullptr);
        if (lea != nullptr) {
            CHECK(lea->kind == ActionKind::AddressOf);
            const auto& payload = std::get<
                age::engine::codegen::action::AddressOfPayload>(lea->payload);
            CHECK(payload.dst == Gpr32::Ecx);
            CHECK(payload.width_bits == 32);
            CHECK(payload.address.is_lea_address);
            CHECK(payload.address.width_bits == 32);
            CHECK(!payload.address.has_base);
            CHECK(payload.address.has_index);
            CHECK(payload.address.index == Gpr32::Eax);
            CHECK(payload.address.scale == 4);
            CHECK(payload.address.disp == 4);
            CHECK(payload.address.kind == MemoryKind::General);
            CHECK(!payload.address.read);
            CHECK(!payload.address.write);
        }
        ActionProgramValidation validation;
        CHECK(validate_action_program(p, &validation));
        CHECK(check_pass_adapter("lea_base_less_indexed", analysis, result));
    }
}

}  // namespace

int main() {
    check_manifest();
    check_missing_machine_pipeline();
    test_basic_linear();
    test_alu_compare();
    test_opaque_forms();
    test_cfg_branch_jump_nop();
    test_direct_call();
    test_direct_call_stack_arg_push();
    test_indirect_calls();
    test_callee_saved_body_push_cleanup();
    test_eh_lea_fs0();
    test_eh_push_cookie_structural_push();
    test_leave_frame_structure();
    test_hotpatch_entry_nop();
    test_ret_imm();
    test_determinism_and_no_ea_special_case();
    test_m3_extra_forms();
    test_terminal_set_abicall_reserved();
    test_m1b_abicall_validation();
    test_failure_atomicity_and_validation();
    test_p1_alignment_negatives();
    test_sparse_node_lookup_and_source_uniqueness();
    test_analyzer_accepted_lowering_gap_forms();
    if (g_failures != 0) {
        std::fprintf(stderr, "action_ir_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("action_ir_probe: %d checks passed\n", g_checks);
    return 0;
}
