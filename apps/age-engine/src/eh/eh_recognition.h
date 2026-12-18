#pragma once

// Module 06 C++ EH + SEH4: first recognition/manifest slice (E1/S0-1
// precursor). This is build-time, probe-only pattern recognition.
//
// Design 06 §8.4 lists E1/S0-1 as "consume 02 EH windows/ownership + semantic
// parser + manifest + diagnostics". The 02 EH-window/ownership slice does not
// exist yet, so this file implements only the mechanical pattern-recognition
// precursor:
//  - handler-stub shape: `mov eax, <FuncInfo>; jmp <handler>` (direct target
//    or an import slot), with the FuncInfo magic as the distinguishing
//    evidence; a plain `mov eax, imm; jmp` is retained as uncertain/rejected,
//    not promoted to a stub;
//  - C++ EH standard prologue registration shape
//    (`push -1; push <handler>; fs:[0] read; ...; fs:[0] write`);
//  - `__EH_prolog3`-family call shape
//    (`push <frame_size>; mov eax, <handler>; call <fs-register helper>`);
//  - SEH4 `__SEH_prolog4` call shape
//    (`push <frame_size>; push <scope_table>; call <fs-register helper>`)
//    and the inline `push -2; push <scope_table>; push <handler>; ...` shape;
//  - fs:[0] access inventory and `fs:[0]`-restore helper-call recognition
//    (the restore helper's C++ EH vs SEH4 family is not classified).
//
// The input is the 01 parsed PE image (`PeImage`: bytes, sections, imports)
// and the 03 decoder through `codegen::decode_instruction`. It never reads
// `.c`, `.lst`, AOT closure, EA tables, known roots, names, hashes, pins, or
// any file besides the already-parsed image. It follows the 03/02 linear
// decode discipline (raw-backed executable spans, one-byte resync after a
// decode failure) but does not consume 02's EH windows, because those do not
// exist yet.
//
// This is NOT an EhFunctionPlan/FunctionPlan, FunctionEntry, ABI, FunctionTable
// entry, Stage 0 disposition, lowering plan, runtime, or product manifest. It
// does not execute guest code, decode a CFG, parse FuncInfo/TryBlockMap/
// HandlerType/UnwindMap/ThrowInfo/CTA/CT, identify try functions, prove a
// handler target symbol, or assign owner/parent/alias relations. Candidate EAs
// are pattern anchors (often the `push -1`/`mov eax,...` site), not function
// entry points. 02 EH windows/ownership plus the 06 semantic parser are still
// required before E1/S0-1 can be claimed complete.

#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "age/contracts/types.h"
#include "loader/pe_image.h"

namespace age::engine::eh {

// Mechanical pattern family. `HandlerStub` is the only one that can be a
// candidate handler stub; `CppEhStandardPrologue` and `Seh4InlinePrologue`
// carry the fs:[0] registration evidence at the pattern site.
enum class EhPatternKind : u8 {
    HandlerStub,
    CppEhStandardPrologue,
    CppEhPrologueHelperCall,
    Seh4PrologueHelperCall,
    Seh4InlinePrologue,
    // Call to a helper whose body restores fs:[0] and returns. This slice does
    // not classify the helper as C++ EH (`__EH_epilog3`) or SEH4
    // (`__SEH_epilog4`), so the candidate is always Uncertain.
    EpilogueHelperCall,
};

const char* eh_pattern_kind_name(EhPatternKind kind) noexcept;

enum class EhCandidateStatus : u8 {
    // Signature matched and all mechanical evidence requirements held.
    // Still a pattern candidate, not a 02/06 semantic-plan entry.
    PatternCandidate,
    // Signature matched but the distinguishing evidence is absent (for example
    // a mov eax,imm;jmp whose immediate is not a FuncInfo magic).
    Uncertain,
    // Signature candidate rejected by a mechanical check (target outside the
    // image/not executable, non-helper call target, missing fs:[0] write, ...).
    Rejected,
};

const char* eh_candidate_status_name(EhCandidateStatus status) noexcept;

enum class EhRejectionReason : u8 {
    None,
    FuncInfoOutsideImage,
    FuncInfoNotInRawBackedSection,
    FuncInfoMagicMissing,
    JmpTargetOutsideImage,
    JmpTargetNotInSection,
    JmpTargetNotExecutable,
    ImportNotHandlerSymbol,
    HandlerTargetOutsideImage,
    HandlerTargetNotInSection,
    HandlerTargetNotExecutable,
    ScopeTableOutsideImage,
    ScopeTableNotInRawBackedSection,
    HelperTargetOutsideImage,
    HelperTargetNotInSection,
    HelperTargetNotExecutable,
    HelperBodyNotFsPrologue,
    HelperBodyNotFsEpilogue,
    MissingFs0Read,
    MissingFs0Write,
};

const char* eh_rejection_reason_name(EhRejectionReason reason) noexcept;

enum class EhFsAccessKind : u8 {
    Read,
    Write,
    Other,
};

const char* eh_fs_access_kind_name(EhFsAccessKind kind) noexcept;

// One decoded instruction kept as evidence. EAs/bytes are guest facts; `role`
// is a recognition label, never an ABI/semantic conclusion.
struct EhInstructionEvidence {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    std::string role;
    std::string mnemonic;
    u8 length = 0;
    std::array<u8, 15> bytes{};
    u8 byte_count = 0;
    bool has_target = false;
    guest_ea target_ea = 0;
    bool has_immediate = false;
    u64 immediate = 0;
};

// One fs:[0] access seen by the linear sweep. `consumed` is set only when the
// access is evidence of a standard/inline registration candidate; helper-body
// accesses stay unconsumed and are described by EhHelperFact.
struct EhFs0Access {
    EhInstructionEvidence insn;
    EhFsAccessKind kind = EhFsAccessKind::Other;
    bool consumed = false;
    guest_ea consumed_by_ea = 0;
};

// A call target classified as an fs:[0] registration/epilogue helper:
//  - prologue helper: body has fs read+write+return and starts with `push eax`
//    (C++ EH handler-in-EAX family) or `push <imm32 executable handler>`
//    (SEH4 hard-coded-handler family);
//  - epilogue helper: body has fs write+return and no fs read.
// Body recognition stops at the first `ret` and is not a function extent.
struct EhHelperFact {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    bool returns = false;
    bool has_fs0_read = false;
    bool has_fs0_write = false;
    bool starts_with_push_imm32 = false;
    bool starts_with_push_reg32 = false;
    bool starts_with_push_eax = false;
    // The pushed immediate when starts_with_push_imm32 is true. This is the
    // hard-coded handler value of an fs-register helper (a guest EA fact).
    u32 first_push_imm32 = 0;
    std::size_t instructions_decoded = 0;
    std::vector<EhInstructionEvidence> evidence;
};

// An import slot whose public symbol name is EH-runtime related. `handler` is
// true for names carrying CxxFrameHandler. Import facts are read-only 01 data;
// no ordinal/name/EA is assumed to exist.
struct EhImportFact {
    u32 slot_ea = 0;
    std::string dll_name;
    std::string symbol;
    u16 hint = 0;
    bool by_ordinal = false;
    bool handler = false;
};

// A recognition candidate, deduplicated by anchor EA. Multiple pattern kinds at
// the same EA are merged into one candidate with all evidence. The fields are
// optional facts about the referenced guest values, not plans/owners:
//  - `transfer_target_ea`: direct jmp/call target (HandlerStub, helper calls);
//  - `handler_ea`: handler chunk/address pushed or loaded by the prologue shape;
//  - `scope_table_ea`: scope table pushed by an SEH4 shape;
//  - `funcinfo_ea`: FuncInfo immediate of a handler stub.
// `resolved_via_import` is true only when a 01 import slot (or a direct-target
// thunk that jumps through such a slot) resolves the handler branch to an
// imported CxxFrameHandler-family symbol. The symbol string is diagnostic; this
// slice never assumes the symbol exists.
struct EhCandidate {
    guest_ea ea = 0;
    u32 rva = 0;
    u32 section_index = 0;
    std::string section_name;
    EhPatternKind kind = EhPatternKind::HandlerStub;
    EhCandidateStatus status = EhCandidateStatus::Uncertain;
    std::vector<EhInstructionEvidence> evidence;

    bool has_transfer_target = false;
    guest_ea transfer_target_ea = 0;
    bool has_handler_ea = false;
    guest_ea handler_ea = 0;
    bool has_scope_table_ea = false;
    guest_ea scope_table_ea = 0;
    bool has_funcinfo_ea = false;
    guest_ea funcinfo_ea = 0;

    bool resolved_via_import = false;
    bool has_import_slot = false;
    u32 import_slot_ea = 0;
    std::string import_dll;
    std::string import_symbol;

    // Number of PatternCandidate candidates of the same kind sharing this
    // candidate's direct transfer target (0 when the candidate has no direct
    // target or no accepted peer). For the real handler stubs this exposes the
    // shared-target evidence without naming the target.
    std::size_t target_reference_count = 0;

    EhRejectionReason rejection = EhRejectionReason::None;
    std::string reason;
    std::string description;
};

// Result of the recognition scan. Counters are read-only readings; they are
// not identities and are not consulted by recognition.
struct EhRecognitionManifest {
    // Ascending EA, one entry per anchor EA.
    std::vector<EhCandidate> candidates;
    // Ascending EA.
    std::vector<EhFs0Access> fs0_accesses;
    // Ascending helper EA; only call targets classified as registration or
    // epilogue helpers (see EhHelperFact).
    std::vector<EhHelperFact> fs_helpers;
    // Ascending slot EA; only EH-runtime-related import names.
    std::vector<EhImportFact> eh_imports;
    // Direct handler-stub jmp target -> accepted stub count.
    std::map<guest_ea, std::size_t> handler_stub_target_counts;

    std::size_t executable_sections_scanned = 0;
    std::size_t instructions_decoded = 0;
    std::size_t decode_failures = 0;
    std::size_t resync_bytes = 0;

    // mov eax,<imm32> immediately followed by a usable direct jmp / import jmp.
    std::size_t handler_stub_signature_sites = 0;
    std::size_t handler_stub_candidates = 0;
    std::size_t handler_stub_uncertain = 0;
    std::size_t handler_stub_rejected = 0;

    // push -1; push <handler>; fs read; ...; fs write.
    std::size_t standard_prologue_candidates = 0;
    std::size_t standard_prologue_uncertain = 0;
    std::size_t standard_prologue_rejected = 0;

    // push <frame>; mov eax,<handler>; call <helper>.
    std::size_t prolog3_shape_sites = 0;
    std::size_t prolog3_helper_calls = 0;
    std::size_t prolog3_rejected = 0;

    // push <frame>; push <scope_table>; call <helper>.
    std::size_t seh4_prologue_shape_sites = 0;
    std::size_t seh4_prologue_candidates = 0;
    std::size_t seh4_prologue_rejected = 0;

    // push -2; push <scope_table>; push <handler>; fs registration shape.
    std::size_t seh4_inline_candidates = 0;

    // Call to a helper whose body restores fs:[0] and returns.
    std::size_t epilogue_helper_calls = 0;

    std::size_t fs0_reads = 0;
    std::size_t fs0_writes = 0;
    std::size_t fs0_other = 0;

    std::size_t direct_call_targets_analyzed = 0;
    // Call targets whose bodies had an fs:[0] read/write and a ret, before
    // the helper-family first-instruction classification.
    std::size_t fs_body_call_targets = 0;
    // Classified helper targets (see EhHelperFact).
    std::size_t fs_prologue_helpers = 0;
    std::size_t fs_epilogue_helpers = 0;

    std::size_t import_slots_scanned = 0;
    bool handler_import_symbol_present = false;
    std::string handler_import_dll;
    std::string handler_import_symbol;
};

// Recognize the mechanical EH/SEH patterns in an already parsed PE32 image.
//
// Null `out` is an error. On an error `*out` is cleared and `*error` (if
// non-null) explains why; there is no partial result. `*error` is cleared on
// success. The image is only read; no code is generated, lowered, or executed.
bool recognize_eh_patterns(const loader::PeImage& image,
                           EhRecognitionManifest* out, std::string* error);

}  // namespace age::engine::eh
