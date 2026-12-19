// Module 03 M1a-1 Action IR / P1 MachineToAction probe (pure synthetic tier).
//
// Synthetic bytes only: analyze_function (the single existing analyzer) builds
// the FunctionAnalysis, then P1 extraction and the P1 pass adapter are checked.
// No AGE asset, no product generate_function call, no global state, no
// aggregate count/coverage pin. The probe checks total 1:1 extraction,
// typed/Opaque mapping, effect/provenance/CFG preservation, determinism, the
// absence of 8-bit IntOp, and the reserved AbiCall rejection.
#include <cstdint>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/action_extract.h"
#include "codegen/action_ir.h"
#include "codegen/barrier_ledger.h"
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
using age::engine::codegen::CoverageDisposition;
using age::engine::codegen::CoverageItem;
using age::engine::codegen::ItemKind;
using age::engine::codegen::BarrierId;
using age::engine::codegen::Gpr32;
using age::engine::codegen::Cond;
using age::engine::codegen::CallSiteFact;
using age::engine::codegen::action::ActionKind;
using age::engine::codegen::action::ActionNode;
using age::engine::codegen::action::ActionProgram;
using age::engine::codegen::action::ActionProgramValidation;
using age::engine::codegen::action::AssignPayload;
using age::engine::codegen::action::CallSitePayload;
using age::engine::codegen::action::CallTargetForm;
using age::engine::codegen::action::ComparePayload;
using age::engine::codegen::action::IntOpKind;
using age::engine::codegen::action::IntOpPayload;
using age::engine::codegen::action::LoadPayload;
using age::engine::codegen::action::MemoryKind;
using age::engine::codegen::action::NodeId;
using age::engine::codegen::action::OpaquePayload;
using age::engine::codegen::action::OpaqueReason;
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
                block.nodes[j].value >= 1 &&
                        block.nodes[j].value <= program.nodes.size()
                    ? &program.nodes[block.nodes[j].value - 1]
                    : nullptr;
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

    if (result.coverage_items.size() != analysis.insns.size()) {
        return fail("B2 coverage item count differs from instruction count");
    }
    if (result.rule_hits.size() != analysis.insns.size()) {
        return fail("rule_hit count differs from instruction count");
    }
    for (std::size_t i = 0; i < result.coverage_items.size(); ++i) {
        const CoverageItem& item = result.coverage_items[i];
        if (item.barrier != BarrierId::B2_MachineToAction ||
            item.kind != ItemKind::MachineInstruction ||
            item.disposition != CoverageDisposition::Transformed ||
            item.disposer != "P1.MachineToAction" ||
            item.outputs.size() != 1 || item.terminal_legal ||
            item.drop.has_value() || item.known_gap.has_value() ||
            item.forward_to.has_value()) {
            return fail("B2 coverage item is not a clean Transformed entry");
        }
        if (item.item.function_ea != analysis.function_ea ||
            item.item.source_ea != item.sources.front().ea ||
            item.item.barrier != BarrierId::B2_MachineToAction ||
            item.item.kind != ItemKind::MachineInstruction) {
            return fail("B2 item key is not (function_ea, source_ea)");
        }
        if (item.outputs.front().value == 0 ||
            item.outputs.front().value > program.nodes.size()) {
            return fail("B2 output NodeId does not exist");
        }
    }
    for (std::size_t i = 0; i < result.rule_hits.size(); ++i) {
        const RuleHit& hit = result.rule_hits[i];
        if (hit.outcome != RuleOutcome::Matched || hit.rule.empty() ||
            hit.reason_code.empty()) {
            return fail("P1 rule hit is not a structured Matched hit");
        }
        if (hit.input != result.coverage_items[i].item) {
            return fail("rule hit input does not match coverage item");
        }
    }
    return true;
}

bool check_pass_adapter(const char* label, const FunctionAnalysis& analysis,
                        const P1ExtractionResult& extraction) {
    P1MachineToActionPass pass;
    const PassManifest manifest = pass.manifest();
    (void)manifest;
    PassView view(&analysis);
    const PassResult result = pass.run(view);
    if (!result.ok || !result.changed || !result.next_action.has_value()) {
        std::fprintf(stderr, "%s: P1 pass did not succeed\n", label);
        ++g_failures;
        return false;
    }
    if (!(*result.next_action == extraction.program)) {
        std::fprintf(stderr, "%s: P1 pass program differs from extraction\n",
                     label);
        ++g_failures;
        return false;
    }
    if (result.coverage_items != extraction.coverage_items ||
        result.rule_hits != extraction.rule_hits) {
        std::fprintf(stderr,
                     "%s: P1 pass coverage/rule_hits differ from extraction\n",
                     label);
        ++g_failures;
        return false;
    }
    if (!result.diagnostics.empty() || !extraction.diagnostics.empty()) {
        std::fprintf(stderr, "%s: success diagnostics must be empty\n", label);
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
    CHECK(manifest.barrier == BarrierId::B2_MachineToAction);
    CHECK(manifest.coverage.barrier == BarrierId::B2_MachineToAction);
    CHECK(manifest.coverage.input_domains.size() == 1);
    CHECK(manifest.coverage.input_domains.size() == 1 &&
          manifest.coverage.input_domains[0] ==
              age::engine::codegen::InputDomainId::
                  B2_FunctionMachineInstructions);
    CHECK(manifest.coverage.obligations.size() == 1);
    CHECK(manifest.coverage.obligations.size() == 1 &&
          manifest.coverage.obligations[0].domain ==
              age::engine::codegen::InputDomainId::
                  B2_FunctionMachineInstructions &&
          manifest.coverage.obligations[0].kinds.size() == 1 &&
          manifest.coverage.obligations[0].kinds[0] ==
              ItemKind::MachineInstruction);
    CHECK(manifest.coverage.drop_policy ==
          age::engine::codegen::DropPolicy::NoDrop);
    CHECK(manifest.coverage.allowed_drop_reasons.empty());
    CHECK(manifest.coverage.allowed_gap_reasons.empty());
    CHECK(manifest.coverage.terminal_legal.empty());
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

void check_null_view() {
    P1MachineToActionPass pass;
    PassView view;
    const PassResult result = pass.run(view);
    CHECK(!result.ok);
    CHECK(!result.changed);
    CHECK(!result.next_action.has_value());
    CHECK(result.coverage_items.empty());
    CHECK(result.rule_hits.empty());
    CHECK(!result.diagnostics.empty());
    if (!result.diagnostics.empty()) {
        CHECK(result.diagnostics[0].code == "p1.machine_missing");
    }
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
            const auto& arg0 = std::get<
                age::engine::codegen::action::CallArgPushPayload>(
                p.nodes[payload.arg_nodes[0].value - 1].payload);
            const auto& arg1 = std::get<
                age::engine::codegen::action::CallArgPushPayload>(
                p.nodes[payload.arg_nodes[1].value - 1].payload);
            CHECK(arg0.reg == Gpr32::Eax);
            CHECK(arg1.reg == Gpr32::Ecx);
        }
        CHECK(payload.cleanup_node.has_value() && payload.cleanup_node->value == 8);
        if (payload.cleanup_node.has_value()) {
            CHECK(p.nodes[payload.cleanup_node->value - 1].kind ==
                  ActionKind::CallCleanup);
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
    CHECK(first.coverage_items == second.coverage_items);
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
            !result.program.nodes.empty() || !result.coverage_items.empty() ||
            !result.rule_hits.empty() || result.diagnostics.empty()) {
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

}  // namespace

int main() {
    check_manifest();
    check_null_view();
    test_basic_linear();
    test_alu_compare();
    test_opaque_forms();
    test_cfg_branch_jump_nop();
    test_direct_call();
    test_indirect_calls();
    test_callee_saved_body_push_cleanup();
    test_eh_lea_fs0();
    test_ret_imm();
    test_determinism_and_no_ea_special_case();
    test_failure_atomicity_and_validation();
    if (g_failures != 0) {
        std::fprintf(stderr, "action_ir_probe: %d/%d checks failed\n",
                     g_failures, g_checks);
        return 1;
    }
    std::printf("action_ir_probe: %d checks passed\n", g_checks);
    return 0;
}
