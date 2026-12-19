// Module 06 C++ EH + SEH4 06-M1c-2 probe: narrow byte analysis + explicit inputs.
//
// Synthetic cases build an in-memory PeImage (real x86-32 machine bytes, EAs
// rooted at 0x0060xxxx so they never collide with the real WinMain/startup
// chain) plus hand-built 06 manifests, then run build_eh_plan_metadata and
// apply_eh_plan_code_facts. Covered: standard-prologue state slot derivation
// (node+8, never a hardcoded [ebp-4]), helper-family decoy fail-closed, slot
// evidence/recognition failures, state Store/RMW/read classification
// (byte/word/dword immediates, sign extension, register sources unknown),
// window normalization and hard failures, handler continuation shapes
// (call clears EAX, jmp/jcc/decode/limit, UnwindAction not analyzed), explicit
// observation conflict/dedup, apply idempotence/atomic failure/metadata
// preservation and Cxx/SEH4 separation.
//
// The optional real-AGE path runs load -> recognize -> metadata -> SEH4 ->
// metadata plan, then (PROBE-ONLY) recovers WinMain's 03 normal ranges and
// converts them to EhPlanCodeWindow before calling apply. `src/eh` never
// includes/calls extent. EAs (0x4BA893/0x54AB0C/0x4BB564/0x4BB517/...) are
// probe identity locators only, never builder rules.
//
// Usage: age_engine_06_eh_plans_code_probe [<AGE.EXE>]

#include "eh/eh_plans.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "eh/eh_windows.h"
#include "loader/pe_image.h"
#include "codegen/function_extent.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace eh = age::engine::eh;
namespace loader = age::engine::loader;
namespace codegen = age::engine::codegen;
using age::engine::guest_ea;
using age::engine::u8;
using age::engine::u32;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

// ---------------------------------------------------------------------------
// Compile-time type separation / scope claims.
// ---------------------------------------------------------------------------

template <typename T>
concept HasFuncinfoEa = requires(const T& v) { v.funcinfo_ea; };
template <typename T>
concept HasScopeTableEa = requires(const T& v) { v.scope_table_ea; };
template <typename T>
concept HasTries = requires(const T& v) { v.tries; };
template <typename T>
concept HasUnwind = requires(const T& v) { v.unwind; };
template <typename T>
concept HasFunclets = requires(const T& v) { v.funclets; };
template <typename T>
concept HasStateSlot = requires(const T& v) { v.state_slot_known; };
template <typename T>
concept HasStateWrites = requires(const T& v) { v.state_writes; };
template <typename T>
concept HasCodeDiagnostics = requires(const T& v) { v.code_diagnostics; };
template <typename T>
concept HasExitFields = requires(const T& v) { v.exit_kind; };
template <typename T>
concept HasEpilog = requires(const T& v) { v.has_epilog; };
template <typename T>
concept HasInTry = requires(const T& v) { v.in_try; };
template <typename T>
concept HasNormalReturns = requires(const T& v) { v.normal_returns; };

static_assert(!HasFuncinfoEa<eh::Seh4FramePlan>);
static_assert(!HasTries<eh::Seh4FramePlan>);
static_assert(!HasUnwind<eh::Seh4FramePlan>);
static_assert(!HasFunclets<eh::Seh4FramePlan>);
static_assert(!HasStateSlot<eh::Seh4FramePlan>);
static_assert(!HasStateWrites<eh::Seh4FramePlan>);
static_assert(!HasCodeDiagnostics<eh::Seh4FramePlan>);
static_assert(!HasExitFields<eh::Seh4FramePlan>);
static_assert(!HasEpilog<eh::Seh4FramePlan>);  // 06-M1c-2 does not add epilog
static_assert(!HasScopeTableEa<eh::EhFunctionPlan>);
static_assert(HasStateSlot<eh::EhFunctionPlan>);
static_assert(HasStateWrites<eh::EhFunctionPlan>);
static_assert(HasCodeDiagnostics<eh::EhFunctionPlan>);
static_assert(HasExitFields<eh::FuncletPlan>);
static_assert(!HasInTry<eh::EhFunctionPlan>);
static_assert(!HasNormalReturns<eh::EhFunctionPlan>);

// ---------------------------------------------------------------------------
// In-memory PE image fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kImageBase = 0x00600000;

class SyntheticImage {
public:
    SyntheticImage() {
        image.path = "synthetic-06-m1c2";
        image.image_base = kImageBase;
        image.bytes.assign(0x9000, 0);
        // raw_offset == va for every section, so the file offset for an EA is
        // always (ea - image_base) for these fixtures.
        add_section(".text", 0x1000, 0x4000, 0x1000, 0x4000, 0x60000020);
        add_section(".rdata", 0x5000, 0x1000, 0x5000, 0x1000, 0x40000040);
        // vsize > raw_size: an EA in the virtual-only tail must be rejected.
        add_section(".text2", 0x7000, 0x2000, 0x7000, 0x1000, 0x60000020);
    }

    guest_ea put_bytes(guest_ea ea, const std::vector<u8>& bytes) {
        const std::size_t off = static_cast<std::size_t>(ea - kImageBase);
        if (off + bytes.size() > image.bytes.size()) {
            std::fprintf(stderr, "fixture write out of range at 0x%X\n",
                         static_cast<unsigned>(ea));
            std::abort();
        }
        std::copy(bytes.begin(), bytes.end(), image.bytes.begin() + off);
        return ea + static_cast<guest_ea>(bytes.size());
    }

    guest_ea put(guest_ea ea, std::initializer_list<u8> bytes) {
        return put_bytes(ea, std::vector<u8>(bytes));
    }

    loader::PeImage image;

private:
    void add_section(const char* name, u32 va, u32 vsize, u32 raw_offset,
                     u32 raw_size, u32 characteristics) {
        loader::PeSection section;
        section.name = name;
        section.va = va;
        section.vsize = vsize;
        section.raw_offset = raw_offset;
        section.raw_size = raw_size;
        section.characteristics = characteristics;
        image.sections.push_back(section);
    }
};

// ---------------------------------------------------------------------------
// x86-32 byte emitters (registered encodings; expected facts come from the
// Intel SDM / x86 encoding rules, not from a corpus listing).
// ---------------------------------------------------------------------------

std::vector<u8> push_imm32(u32 value) {
    return {0x68, static_cast<u8>(value & 0xFF),
            static_cast<u8>((value >> 8) & 0xFF),
            static_cast<u8>((value >> 16) & 0xFF),
            static_cast<u8>((value >> 24) & 0xFF)};
}

std::vector<u8> mov_eax_imm32(u32 value) {
    return {0xB8, static_cast<u8>(value & 0xFF),
            static_cast<u8>((value >> 8) & 0xFF),
            static_cast<u8>((value >> 16) & 0xFF),
            static_cast<u8>((value >> 24) & 0xFF)};
}

// lea r32, [ebp + disp8]
std::vector<u8> lea_ebp_reg(u8 dst_reg, u8 disp) {
    return {0x8D, static_cast<u8>(0x40 | ((dst_reg & 7u) << 3) | 5), disp};
}

// mov fs:[0], r32 (ModRM mod=00 reg=src rm=101 + disp32 0)
std::vector<u8> mov_fs0_reg(u8 src_reg) {
    return {0x64, 0x89,
            static_cast<u8>(0x05 | ((src_reg & 7u) << 3)), 0, 0, 0, 0};
}

// mov byte ptr [ebp+disp8], imm8
std::vector<u8> mov_mem8_imm8(u8 disp, u8 imm) { return {0xC6, 0x45, disp, imm}; }

// mov word ptr [ebp+disp8], imm16
std::vector<u8> mov_mem16_imm16(u8 disp, u32 imm) {
    return {0x66, 0xC7, 0x45, disp, static_cast<u8>(imm & 0xFF),
            static_cast<u8>((imm >> 8) & 0xFF)};
}

// mov dword ptr [ebp+disp8], imm32
std::vector<u8> mov_mem32_imm32(u8 disp, u32 imm) {
    return {0xC7, 0x45, disp, static_cast<u8>(imm & 0xFF),
            static_cast<u8>((imm >> 8) & 0xFF),
            static_cast<u8>((imm >> 16) & 0xFF),
            static_cast<u8>((imm >> 24) & 0xFF)};
}

// mov byte ptr [ebp+disp8], r8
std::vector<u8> mov_mem8_reg(u8 disp, u8 reg) {
    return {0x88, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

// mov dword ptr [ebp+disp8], r32
std::vector<u8> mov_mem32_reg(u8 disp, u8 reg) {
    return {0x89, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

// cmp byte ptr [ebp+disp8], imm8 (opcode 80 /7)
std::vector<u8> cmp_mem8_imm8(u8 disp, u8 imm) {
    return {0x80, 0x7D, disp, imm};
}

// mov r32, [ebp+disp8]
std::vector<u8> mov_reg_mem32(u8 reg, u8 disp) {
    return {0x8B, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

// lea r32, [ebp+disp8] (read/address form)
std::vector<u8> lea_reg_mem(u8 reg, u8 disp) {
    return {0x8D, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

// push dword ptr [ebp+disp8] (FF /6)
std::vector<u8> push_mem(u8 disp) { return {0xFF, 0x75, disp}; }

// fld dword ptr [ebp+disp8] (D9 /0)
std::vector<u8> fld_mem32(u8 disp) { return {0xD9, 0x45, disp}; }

// movzx eax, byte ptr [ebp+disp8] (0F B6 /r)
std::vector<u8> movzx_eax_mem8(u8 disp) { return {0x0F, 0xB6, 0x45, disp}; }

// add dword ptr [ebp+disp8], imm8 (83 /0)
std::vector<u8> add_mem32_imm8(u8 disp, u8 imm) {
    return {0x83, 0x45, disp, imm};
}

// inc byte ptr [ebp+disp8] (FE /0)
std::vector<u8> inc_mem8(u8 disp) { return {0xFE, 0x45, disp}; }

// neg byte ptr [ebp+disp8] (F6 /3)
std::vector<u8> neg_mem8(u8 disp) { return {0xF6, 0x5D, disp}; }

// shl dword ptr [ebp+disp8], imm8 (C1 /4)
std::vector<u8> shl_mem32_imm8(u8 disp, u8 imm) {
    return {0xC1, 0x65, disp, imm};
}

// pop dword ptr [ebp+disp8] (8F /0)
std::vector<u8> pop_mem(u8 disp) { return {0x8F, 0x45, disp}; }

// xchg dword ptr [ebp+disp8], r32 (87 /r) -> Op::Unclassified
std::vector<u8> xchg_mem32_reg(u8 disp, u8 reg) {
    return {0x87, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

std::vector<u8> call_rel32_zero() { return {0xE8, 0x00, 0x00, 0x00, 0x00}; }
std::vector<u8> jmp_rel32_zero() { return {0xE9, 0x00, 0x00, 0x00, 0x00}; }
std::vector<u8> jcc_rel32_zero() {
    return {0x0F, 0x84, 0x00, 0x00, 0x00, 0x00};
}

// ---------------------------------------------------------------------------
// Hand-built manifests.
// ---------------------------------------------------------------------------

constexpr u32 kFuncInfoMagic = 0x19930522u;

eh::EhInstructionEvidence make_evidence(guest_ea ea, const char* role,
                                        u8 length) {
    eh::EhInstructionEvidence ev;
    ev.ea = ea;
    ev.role = role;
    ev.length = length;
    return ev;
}

eh::EhCandidate make_candidate(guest_ea anchor, eh::EhPatternKind kind,
                               eh::EhCandidateStatus status) {
    eh::EhCandidate candidate;
    candidate.ea = anchor;
    candidate.kind = kind;
    candidate.status = status;
    return candidate;
}

eh::EhCandidate standard_candidate(guest_ea anchor, guest_ea fs_write_ea,
                                   u8 fs_write_len) {
    eh::EhCandidate candidate =
        make_candidate(anchor, eh::EhPatternKind::CppEhStandardPrologue,
                       eh::EhCandidateStatus::PatternCandidate);
    candidate.evidence.push_back(make_evidence(anchor, "push_minus_one", 2));
    candidate.evidence.push_back(make_evidence(anchor + 2, "push_handler", 5));
    candidate.evidence.push_back(make_evidence(anchor + 7, "fs0_read", 6));
    candidate.evidence.push_back(
        make_evidence(fs_write_ea, "fs0_write", fs_write_len));
    return candidate;
}

eh::EhOwnerCandidate make_owner(guest_ea anchor, guest_ea fi,
                                eh::EhPatternKind kind) {
    eh::EhOwnerCandidate owner;
    owner.funcinfo_ea = fi;
    owner.registration_anchor_ea = anchor;
    owner.registered_handler_ea = anchor + 0x700;
    owner.handler_stub_ea = anchor + 0x800;
    owner.registration_kind = kind;
    owner.resolved = true;
    return owner;
}

eh::EhFuncInfoManifest make_single_owner(
    guest_ea anchor, guest_ea fi, eh::EhPatternKind kind,
    const std::vector<guest_ea>& handler_eas, guest_ea unwind_action = 0,
    u32 try_low = 4, u32 try_high = 4, u32 catch_high = 5) {
    eh::EhFuncInfoManifest manifest;
    eh::EhFuncInfoRecord record;
    record.funcinfo_ea = fi;
    record.magic = kFuncInfoMagic;
    record.magic_number = kFuncInfoMagic;
    record.max_state = 6;
    record.n_try_blocks = handler_eas.empty() ? 0 : 1;
    record.parsed = true;
    manifest.func_infos.push_back(record);
    manifest.owner_candidates.push_back(make_owner(anchor, fi, kind));
    if (!handler_eas.empty()) {
        eh::EhTryBlockRecord try_block;
        try_block.funcinfo_ea = fi;
        try_block.index = 0;
        try_block.try_low = try_low;
        try_block.try_high = try_high;
        try_block.catch_high = catch_high;
        try_block.n_catches = static_cast<u32>(handler_eas.size());
        manifest.try_blocks.push_back(try_block);
        for (std::size_t i = 0; i < handler_eas.size(); ++i) {
            eh::EhHandlerRecord handler;
            handler.funcinfo_ea = fi;
            handler.try_block_index = 0;
            handler.handler_index = static_cast<u32>(i);
            handler.address_of_handler_ea = handler_eas[i];
            handler.catch_all = false;
            manifest.handlers.push_back(handler);
        }
    }
    if (unwind_action != 0) {
        eh::EhUnwindMapEntry entry;
        entry.funcinfo_ea = fi;
        entry.index = 0;
        entry.to_state = -1;
        entry.action_ea = unwind_action;
        entry.action_executable = true;
        manifest.unwind_entries.push_back(entry);
    }
    return manifest;
}

struct PrologueInfo {
    guest_ea anchor = 0;
    guest_ea lea_ea = 0;
    guest_ea fs_write_ea = 0;
};

PrologueInfo emit_standard_prologue(SyntheticImage* img, guest_ea anchor,
                                    u8 node_disp, u8 reg) {
    guest_ea cur = anchor;
    cur = img->put(cur, {0x6A, 0xFF});
    cur = img->put_bytes(cur, push_imm32(0x12345678));
    cur = img->put(cur, {0x64, 0xA1, 0x00, 0x00, 0x00, 0x00});
    cur = img->put(cur, {0x50});
    const guest_ea lea_ea = cur;
    cur = img->put_bytes(cur, lea_ebp_reg(reg, node_disp));
    const guest_ea fs_write_ea = cur;
    cur = img->put_bytes(cur, mov_fs0_reg(reg));
    (void)cur;
    return {anchor, lea_ea, fs_write_ea};
}

bool build_plans(const eh::EhFuncInfoManifest& metadata,
                 const eh::EhRecognitionManifest& recognition,
                 const eh::Seh4ScopeManifest& seh4, eh::EhPlanManifest* out) {
    std::string error;
    eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
    const bool ok = eh::build_eh_plan_metadata(inputs, out, &error);
    CHECK(ok);
    CHECK(error.empty());
    return ok;
}

// ---------------------------------------------------------------------------
// Lookup / equality helpers.
// ---------------------------------------------------------------------------

const eh::EhFunctionPlan* find_function(const eh::EhPlanManifest& plans,
                                        guest_ea anchor) {
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        if (plan.owner_candidate_anchor_ea == anchor) {
            return &plan;
        }
    }
    return nullptr;
}

const eh::FuncletPlan* find_funclet(const eh::EhFunctionPlan& plan,
                                    eh::FuncletKind kind, guest_ea ea) {
    for (const eh::FuncletPlan& funclet : plan.funclets) {
        if (funclet.kind == kind && funclet.ea == ea) {
            return &funclet;
        }
    }
    return nullptr;
}

const eh::StateWrite* find_write(const eh::EhFunctionPlan& plan, guest_ea ea) {
    for (const eh::StateWrite& write : plan.state_writes) {
        if (write.ea == ea) {
            return &write;
        }
    }
    return nullptr;
}

const eh::StateObservation* find_observation(const eh::EhFunctionPlan& plan,
                                             guest_ea site_ea) {
    for (const eh::StateObservation& observation : plan.state_observations) {
        if (observation.site_ea == site_ea) {
            return &observation;
        }
    }
    return nullptr;
}

bool has_diagnostic_with_prefix(const std::vector<std::string>& diagnostics,
                                const std::string& prefix) {
    for (const std::string& diagnostic : diagnostics) {
        if (diagnostic.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

template <typename T>
bool sorted_unique(const std::vector<T>& values) {
    for (std::size_t i = 1; i < values.size(); ++i) {
        if (!(values[i - 1] < values[i])) {
            return false;
        }
    }
    return true;
}

std::string serialize_full(const eh::EhPlanManifest& manifest) {
    std::ostringstream os;
    os << "F=" << manifest.functions.size() << "\n";
    for (const eh::EhFunctionPlan& f : manifest.functions) {
        os << "f " << f.owner_candidate_anchor_ea << " " << f.owner_resolved
           << " [" << f.owner_reason << "] " << f.funcinfo_ea << " "
           << f.funcinfo_record_found << " " << f.funcinfo_parsed << " "
           << static_cast<int>(f.role) << " "
           << static_cast<int>(f.registration_kind) << " "
           << f.registered_handler_ea << " " << f.handler_stub_ea << "\n";
        os << "w " << f.window.has_window << " "
           << static_cast<int>(f.window.window_kind) << " "
           << static_cast<int>(f.window.window_status) << " "
           << static_cast<int>(f.window.mapping_rule) << " "
           << f.window.window_anchor_ea << " " << f.window.candidate_start_ea
           << " " << f.window.preceding_start_count;
        for (eh::EhStartSource source : f.window.candidate_start_sources) {
            os << " " << static_cast<int>(source);
        }
        os << "\n";
        os << "fi " << f.magic_number << " " << f.bbt_flags << " "
           << f.max_state << " " << f.eh_flags << " "
           << static_cast<int>(f.metadata_rejection) << " ["
           << f.metadata_reason << "]\n";
        os << "u" << f.unwind.size();
        for (const eh::EhUnwindPlan& u : f.unwind) {
            os << " (" << u.index << "," << u.to_state << "," << u.action_ea
               << "," << u.has_action << "," << u.action_executable << ")";
        }
        os << "\n";
        os << "t" << f.tries.size();
        for (const eh::EhTryPlan& t : f.tries) {
            os << " {" << t.index << "," << t.try_low << "," << t.try_high
               << "," << t.catch_high;
            for (const eh::EhHandlerPlan& h : t.handlers) {
                os << " h" << h.adjectives << "," << h.handler_type_ea << ","
                   << h.type_descriptor_ea << "," << h.disp_catch_obj << ","
                   << h.address_of_handler_ea << "," << h.catch_all << ","
                   << h.is_std_dotdot;
            }
            os << "}";
        }
        os << "\n";
        os << "c" << f.funclets.size();
        for (const eh::FuncletPlan& c : f.funclets) {
            os << " {" << static_cast<int>(c.kind) << "," << c.ea << ","
               << c.owner_candidate_anchor_ea << " s";
            for (guest_ea shared : c.shared_owner_candidate_anchors) {
                os << "," << shared;
            }
            os << " e" << static_cast<int>(c.exit_kind) << ","
               << c.exit_analyzed << "," << c.continuation_ea << "," << c.ret_ea
               << "}";
        }
        os << "\n";
        os << "d" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
        os << "slot " << f.state_slot_analyzed << " " << f.state_slot_known
           << " " << f.state_slot_ebp_disp << " " << f.state_slot_lea_ea << " "
           << f.state_slot_fs_write_ea << " " << f.state_writes_analyzed
           << "\n";
        os << "sw" << f.state_writes.size();
        for (const eh::StateWrite& w : f.state_writes) {
            os << " (" << w.ea << "," << static_cast<int>(w.width) << ","
               << w.value_known << "," << w.value << ","
               << static_cast<int>(w.kind) << ")";
        }
        os << "\n";
        os << "so" << f.state_observations.size();
        for (const eh::StateObservation& o : f.state_observations) {
            os << " (" << o.site_ea << "," << o.known << "," << o.state << ","
               << static_cast<int>(o.source) << ")";
        }
        os << "\n";
        os << "cd" << f.code_diagnostics.size();
        for (const std::string& d : f.code_diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    os << "S=" << manifest.seh4_frames.size() << "\n";
    for (const eh::Seh4FramePlan& f : manifest.seh4_frames) {
        os << "s " << f.frame_anchor_ea << " "
           << static_cast<int>(f.frame_kind) << " " << f.scope_table_ea << " "
           << f.has_table << " " << f.shared_handler_ea << " "
           << f.has_prolog_helper << " " << f.prolog_helper_ea << "\n";
        os << "w " << f.window.has_window << " "
           << static_cast<int>(f.window.window_kind) << " "
           << static_cast<int>(f.window.window_status) << " "
           << static_cast<int>(f.window.mapping_rule) << " "
           << f.window.window_anchor_ea << " " << f.window.candidate_start_ea
           << " " << f.window.preceding_start_count;
        for (eh::EhStartSource source : f.window.candidate_start_sources) {
            os << " " << static_cast<int>(source);
        }
        os << "\n";
        os << "st " << static_cast<int>(f.frame_status) << " "
           << static_cast<int>(f.frame_rejection) << " [" << f.frame_reason
           << "] " << f.table_found << " " << static_cast<int>(f.table_status)
           << " " << static_cast<int>(f.table_rejection) << " ["
           << f.table_reason << "] " << static_cast<int>(f.scope_count_basis)
           << "\n";
        os << "sc" << f.scopes.size();
        for (const eh::Seh4ScopePlan& s : f.scopes) {
            os << " (" << s.index << "," << s.record_ea << ","
               << s.enclosing_level << "," << s.enclosing_terminal << ","
               << s.filter_ea << "," << s.handler_ea << "," << s.filter_present
               << "," << static_cast<int>(s.kind) << ")";
        }
        os << "\n";
        os << "d" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    return os.str();
}

// Metadata-only view: zero every 06-M1c-2 field, then serialize.
eh::EhPlanManifest strip_code_facts(eh::EhPlanManifest manifest) {
    for (eh::EhFunctionPlan& f : manifest.functions) {
        f.state_slot_analyzed = false;
        f.state_slot_known = false;
        f.state_slot_ebp_disp = 0;
        f.state_slot_lea_ea = 0;
        f.state_slot_fs_write_ea = 0;
        f.state_writes_analyzed = false;
        f.state_writes.clear();
        f.state_observations.clear();
        f.code_diagnostics.clear();
        for (eh::FuncletPlan& c : f.funclets) {
            c.exit_kind = eh::FuncletExit::Unknown;
            c.exit_analyzed = false;
            c.continuation_ea = 0;
            c.ret_ea = 0;
        }
    }
    return manifest;
}

std::string serialize_metadata(const eh::EhPlanManifest& manifest) {
    return serialize_full(strip_code_facts(manifest));
}

// ---------------------------------------------------------------------------
// Basic reusable fixture (standard prologue + small normal block + SEH4 frame).
// ---------------------------------------------------------------------------

struct BasicFixture {
    SyntheticImage img;
    eh::EhFuncInfoManifest metadata;
    eh::EhRecognitionManifest recognition;
    eh::Seh4ScopeManifest seh4;
    eh::EhPlanManifest plans;

    guest_ea anchor = 0x601000;
    guest_ea fi = 0x601800;
    guest_ea lea_ea = 0;
    guest_ea fs_write_ea = 0;
    guest_ea window_begin = 0x601100;
    guest_ea window_end = 0;
    guest_ea write1_ea = 0;
    guest_ea call_site = 0;
    guest_ea write2_ea = 0;
    guest_ea seh4_frame_anchor = 0x601A00;
    bool ok = false;
};

void build_basic_fixture(BasicFixture* f) {
    const PrologueInfo prologue =
        emit_standard_prologue(&f->img, f->anchor, 0xE8, 1);
    f->lea_ea = prologue.lea_ea;
    f->fs_write_ea = prologue.fs_write_ea;
    f->recognition.candidates.push_back(
        standard_candidate(f->anchor, prologue.fs_write_ea, 7));
    f->metadata = make_single_owner(f->anchor, f->fi,
                                    eh::EhPatternKind::CppEhStandardPrologue,
                                    {});
    eh::Seh4ScopeFrame frame;
    frame.anchor_ea = f->seh4_frame_anchor;
    frame.kind = eh::Seh4ScopeFrameKind::Inline;
    frame.inline_frame = true;
    frame.has_recognition_evidence = true;
    frame.has_metadata_evidence = false;
    frame.status = eh::Seh4ScopeStatus::Uncertain;
    frame.rejection = eh::Seh4ScopeRejection::FrameScopeTableMissing;
    frame.reason = "synthetic seh4 frame";
    frame.has_table = false;
    f->seh4.frames.push_back(frame);

    guest_ea cur = f->window_begin;
    f->write1_ea = cur;
    cur = f->img.put_bytes(cur, mov_mem8_imm8(0xF0, 1));
    f->call_site = cur;
    cur = f->img.put_bytes(cur, call_rel32_zero());
    f->write2_ea = cur;
    cur = f->img.put_bytes(cur, mov_mem8_imm8(0xF0, 2));
    f->window_end = cur;
    f->ok = build_plans(f->metadata, f->recognition, f->seh4, &f->plans);
}

struct ApplyResult {
    bool ok = false;
    std::string error;
};

ApplyResult apply_owner_windows(
    eh::EhPlanManifest* plans, const loader::PeImage& image,
    const eh::EhRecognitionManifest* recognition, guest_ea anchor,
    const std::vector<eh::EhPlanCodeWindow>& windows,
    const std::vector<eh::StateObservation>& observations) {
    eh::EhOwnerCodeInput owner;
    owner.owner_candidate_anchor_ea = anchor;
    owner.normal_windows = windows;
    eh::EhStateInput state;
    state.owner_candidate_anchor_ea = anchor;
    state.observations = observations;
    eh::EhOwnerCodeInput owners[1] = {owner};
    eh::EhStateInput states[1] = {state};
    eh::EhPlanCodeInputs inputs;
    inputs.recognition = recognition;
    inputs.owners = owners;
    inputs.state_inputs = states;
    ApplyResult result;
    result.ok =
        eh::apply_eh_plan_code_facts(image, inputs, plans, &result.error);
    return result;
}

// ---------------------------------------------------------------------------
// 1. State slot + state writes + observations + try relation (main positive).
// ---------------------------------------------------------------------------

void test_state_slot_and_writes() {
    SyntheticImage img;
    constexpr guest_ea kAnchor = 0x601000;
    constexpr guest_ea kFi = 0x601800;
    constexpr guest_ea kHandler = 0x601400;
    constexpr guest_ea kContinuation = 0x601500;

    const PrologueInfo prologue =
        emit_standard_prologue(&img, kAnchor, 0xE8, 1);  // node -0x18, ecx
    const guest_ea fs_write_ea = prologue.fs_write_ea;

    eh::EhRecognitionManifest recognition;
    recognition.candidates.push_back(
        standard_candidate(kAnchor, fs_write_ea, 7));

    // Handler: push; call; mov dword [ebp-4], 3; mov eax, cont; ret.
    guest_ea hcur = kHandler;
    hcur = img.put_bytes(hcur, push_imm32(0x52DE38));
    hcur = img.put_bytes(hcur, call_rel32_zero());
    const guest_ea handler_state_write_ea = hcur;
    hcur = img.put_bytes(hcur, mov_mem32_imm32(0xF0, 3));
    hcur = img.put_bytes(hcur, mov_eax_imm32(kContinuation));
    const guest_ea handler_ret_ea = hcur;
    img.put(hcur, {0xC3});

    eh::EhFuncInfoManifest metadata = make_single_owner(
        kAnchor, kFi, eh::EhPatternKind::CppEhStandardPrologue, {kHandler},
        0, 4, 4, 5);

    eh::Seh4ScopeManifest seh4;
    eh::EhPlanManifest plans;
    CHECK(build_plans(metadata, recognition, seh4, &plans));
    const eh::EhPlanManifest before_apply = plans;

    // Normal block (state slot [ebp-0x10], i.e. disp8 0xF0).
    constexpr guest_ea kWindowBegin = 0x601100;
    guest_ea cur = kWindowBegin;
    std::vector<guest_ea> starts;
    auto emit = [&](const std::vector<u8>& bytes) -> guest_ea {
        starts.push_back(cur);
        const guest_ea at = cur;
        cur = img.put_bytes(cur, bytes);
        return at;
    };
    const guest_ea e_u1 = emit(mov_mem8_reg(0xF0, 3));       // [slot],bl
    const guest_ea e_call = emit(call_rel32_zero());         // call site
    const guest_ea e_w4 = emit(mov_mem8_imm8(0xF0, 4));      // [slot],4
    const guest_ea e_ff = emit(mov_mem8_imm8(0xF0, 0xFF));   // [slot],-1
    const guest_ea e_word = emit(mov_mem16_imm16(0xF0, 0x1234));
    const guest_ea e_dword = emit(mov_mem32_imm32(0xF0, 0x12345678));
    const guest_ea e_edi = emit(mov_mem32_reg(0xF0, 7));     // [slot],edi
    const guest_ea e_plus4 = emit(mov_mem8_imm8(0xF4, 9));   // +4, not slot
    const guest_ea e_cmp = emit(cmp_mem8_imm8(0xF0, 0));     // read
    const guest_ea e_movread = emit(mov_reg_mem32(0, 0xF0)); // read
    const guest_ea e_lea = emit(lea_reg_mem(0, 0xF0));       // address
    const guest_ea e_pushmem = emit(push_mem(0xF0));         // read
    const guest_ea e_fld = emit(fld_mem32(0xF0));            // read
    const guest_ea e_movzx = emit(movzx_eax_mem8(0xF0));     // read
    const guest_ea e_add = emit(add_mem32_imm8(0xF0, 1));    // RMW
    const guest_ea e_inc = emit(inc_mem8(0xF0));             // RMW
    const guest_ea e_neg = emit(neg_mem8(0xF0));             // RMW
    const guest_ea e_shl = emit(shl_mem32_imm8(0xF0, 2));    // RMW
    const guest_ea e_pop = emit(pop_mem(0xF0));              // pop store
    const guest_ea e_xchg = emit(xchg_mem32_reg(0xF0, 0));   // Unclassified
    const guest_ea e_other = emit(mov_mem32_reg(0xF4, 0));   // [slot+4],eax
    const guest_ea window_end = cur;
    CHECK(starts.size() >= 8);

    // Unsorted, overlapping, duplicate windows. Every original begin must be a
    // decoded instruction boundary; all are `starts[...]`.
    const eh::EhPlanCodeWindow windows[4] = {
        {starts[7], window_end},
        {starts[0], starts[4]},
        {starts[0], starts[4]},
        {starts[2], starts[7]},
    };
    eh::StateObservation obs[3] = {
        {e_call, true, 0, eh::StateObservationSource::CallerInput},
        {e_call, true, 0, eh::StateObservationSource::CallerInput},
        {0x6010F0, false, 0, eh::StateObservationSource::CallerInput},
    };
    eh::EhOwnerCodeInput owners[1];
    owners[0].owner_candidate_anchor_ea = kAnchor;
    owners[0].normal_windows = windows;
    eh::EhStateInput states[1];
    states[0].owner_candidate_anchor_ea = kAnchor;
    states[0].observations = obs;
    eh::EhPlanCodeInputs inputs;
    inputs.recognition = &recognition;
    inputs.owners = owners;
    inputs.state_inputs = states;

    std::string error = "stale";
    const bool ok = eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error);
    CHECK(ok);
    CHECK(error.empty());

    // Success never changes the 06-M1c-1 metadata fields/order.
    CHECK(serialize_metadata(before_apply) == serialize_metadata(plans));

    const eh::EhFunctionPlan* plan = find_function(plans, kAnchor);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }

    // ---- state slot: node -0x18 + 8 = -0x10, NOT -4 ----------------------
    CHECK(plan->state_slot_analyzed);
    CHECK(plan->state_slot_known);
    CHECK(plan->state_slot_ebp_disp == -0x10);
    CHECK(plan->state_slot_ebp_disp != -4);
    CHECK(plan->state_slot_lea_ea == prologue.lea_ea);
    CHECK(plan->state_slot_fs_write_ea == fs_write_ea);
    for (const std::string& d : plan->code_diagnostics) {
        CHECK(d.rfind("state_slot_", 0) != 0);
    }

    // ---- state writes -----------------------------------------------------
    CHECK(plan->state_writes_analyzed);
    for (std::size_t i = 1; i < plan->state_writes.size(); ++i) {
        CHECK(plan->state_writes[i - 1].ea < plan->state_writes[i].ea);
    }
    for (const eh::StateWrite& w : plan->state_writes) {
        CHECK(w.ea >= kWindowBegin && w.ea < window_end);
    }
    auto check_write = [&](guest_ea ea, u8 width, bool known,
                           std::int32_t value, eh::StateWriteKind kind) {
        const eh::StateWrite* w = find_write(*plan, ea);
        CHECK(w != nullptr);
        if (w != nullptr) {
            CHECK(w->width == width);
            CHECK(w->value_known == known);
            if (known) {
                CHECK(w->value == value);
            }
            CHECK(w->kind == kind);
        }
    };
    check_write(e_u1, 1, false, 0, eh::StateWriteKind::Store);
    check_write(e_w4, 1, true, 4, eh::StateWriteKind::Store);
    check_write(e_ff, 1, true, -1, eh::StateWriteKind::Store);
    check_write(e_word, 2, true, 0x1234, eh::StateWriteKind::Store);
    check_write(e_dword, 4, true, 0x12345678, eh::StateWriteKind::Store);
    check_write(e_edi, 4, false, 0, eh::StateWriteKind::Store);
    check_write(e_add, 4, false, 0, eh::StateWriteKind::ReadModifyWrite);
    check_write(e_inc, 1, false, 0, eh::StateWriteKind::ReadModifyWrite);
    check_write(e_neg, 1, false, 0, eh::StateWriteKind::ReadModifyWrite);
    check_write(e_shl, 4, false, 0, eh::StateWriteKind::ReadModifyWrite);
    check_write(e_pop, 4, false, 0, eh::StateWriteKind::Store);

    CHECK(find_write(*plan, e_plus4) == nullptr);
    CHECK(find_write(*plan, e_cmp) == nullptr);
    CHECK(find_write(*plan, e_movread) == nullptr);
    CHECK(find_write(*plan, e_lea) == nullptr);
    CHECK(find_write(*plan, e_pushmem) == nullptr);
    CHECK(find_write(*plan, e_fld) == nullptr);
    CHECK(find_write(*plan, e_movzx) == nullptr);
    CHECK(find_write(*plan, e_xchg) == nullptr);
    CHECK(find_write(*plan, e_other) == nullptr);
    CHECK(find_write(*plan, handler_state_write_ea) == nullptr);
    CHECK(has_diagnostic_with_prefix(
        plan->code_diagnostics,
        "state_write_op_unclassified_at_0x" +
            [&]() {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%X",
                              static_cast<unsigned>(e_xchg));
                return std::string(buf);
            }()));

    // ---- handler continuation --------------------------------------------
    const eh::FuncletPlan* handler =
        find_funclet(*plan, eh::FuncletKind::Handler, kHandler);
    CHECK(handler != nullptr);
    if (handler != nullptr) {
        CHECK(handler->exit_analyzed);
        CHECK(handler->exit_kind == eh::FuncletExit::Continuation);
        CHECK(handler->exit_kind != eh::FuncletExit::FunctionReturn);
        CHECK(handler->ret_ea == handler_ret_ea);
        CHECK(handler->continuation_ea == kContinuation);
    }
    for (const eh::FuncletPlan& c : plan->funclets) {
        CHECK(c.exit_kind != eh::FuncletExit::FunctionReturn);
        CHECK(c.exit_kind != eh::FuncletExit::NewThrow);
        CHECK(c.exit_kind != eh::FuncletExit::Rethrow);
    }

    // ---- explicit observations -------------------------------------------
    CHECK(plan->state_observations.size() == 2);
    const eh::StateObservation* call_obs = find_observation(*plan, e_call);
    CHECK(call_obs != nullptr);
    if (call_obs != nullptr) {
        CHECK(call_obs->source == eh::StateObservationSource::CallerInput);
        CHECK(call_obs->known);
        CHECK(call_obs->state == 0);
    }
    const eh::StateObservation* unknown_obs =
        find_observation(*plan, 0x6010F0);
    CHECK(unknown_obs != nullptr);
    if (unknown_obs != nullptr) {
        CHECK(unknown_obs->source == eh::StateObservationSource::CallerInput);
        CHECK(!unknown_obs->known);
    }
    for (std::size_t i = 1; i < plan->state_observations.size(); ++i) {
        const eh::StateObservation& a = plan->state_observations[i - 1];
        const eh::StateObservation& b = plan->state_observations[i];
        CHECK(a.site_ea <= b.site_ea);
        CHECK(!(a.site_ea == b.site_ea && a.known == b.known &&
                a.state == b.state));
    }
    for (const eh::StateObservation& o : plan->state_observations) {
        CHECK(o.source == eh::StateObservationSource::CallerInput);
    }

    // ---- try relation (NOT a dataflow proof) ------------------------------
    // The plan carries plan.tries (state ranges), explicit observations and
    // raw write-point EAs. It does NOT compute in_try / call state.
    CHECK(!plan->tries.empty());
    for (const eh::EhTryPlan& t : plan->tries) {
        if (call_obs != nullptr) {
            CHECK(!(static_cast<std::int64_t>(call_obs->state) >=
                        static_cast<std::int64_t>(t.try_low) &&
                    static_cast<std::int64_t>(call_obs->state) <=
                        static_cast<std::int64_t>(t.try_high)));
        }
        bool found_enter_write = false;
        for (const eh::StateWrite& w : plan->state_writes) {
            if (w.value_known &&
                static_cast<std::int64_t>(w.value) ==
                    static_cast<std::int64_t>(t.try_low)) {
                CHECK(w.ea > e_call);  // state -> try_low write is after call
                found_enter_write = true;
            }
        }
        CHECK(found_enter_write);
    }
    const eh::StateWrite* nearest_before_call = nullptr;
    for (const eh::StateWrite& w : plan->state_writes) {
        if (w.ea < e_call &&
            (nearest_before_call == nullptr ||
             w.ea > nearest_before_call->ea)) {
            nearest_before_call = &w;
        }
    }
    CHECK(nearest_before_call != nullptr);
    if (nearest_before_call != nullptr) {
        CHECK(!nearest_before_call->value_known);  // call state is NOT proven
    }

    // ---- idempotence ------------------------------------------------------
    const std::string full_first = serialize_full(plans);
    {
        std::string err2 = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &err2));
        CHECK(err2.empty());
        CHECK(serialize_full(plans) == full_first);
    }

    // ---- whole recompute: empty inputs clear code-only fields -------------
    {
        eh::EhPlanCodeInputs empty;
        empty.recognition = &recognition;
        std::string err3 = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, empty, &plans, &err3));
        CHECK(err3.empty());
        const eh::EhFunctionPlan* p = find_function(plans, kAnchor);
        CHECK(p != nullptr);
        if (p != nullptr) {
            CHECK(p->state_slot_analyzed);
            CHECK(p->state_slot_known);  // recognition still derives the slot
            CHECK(p->state_slot_ebp_disp == -0x10);
            CHECK(!p->state_writes_analyzed);
            CHECK(p->state_writes.empty());
            CHECK(p->state_observations.empty());
            CHECK(has_diagnostic_with_prefix(p->code_diagnostics,
                                             "state_write_windows_missing"));
            // Handler exit analysis is recomputed too (independent of inputs).
            const eh::FuncletPlan* h2 =
                find_funclet(*p, eh::FuncletKind::Handler, kHandler);
            CHECK(h2 != nullptr);
            if (h2 != nullptr) {
                CHECK(h2->exit_analyzed);
                CHECK(h2->exit_kind == eh::FuncletExit::Continuation);
                CHECK(h2->ret_ea == handler_ret_ea);
                CHECK(h2->continuation_ea == kContinuation);
            }
        }
        CHECK(serialize_metadata(before_apply) == serialize_metadata(plans));
    }
    {
        std::string err4 = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &err4));
        CHECK(err4.empty());
        CHECK(serialize_full(plans) == full_first);
    }
    {
        // error may be null on success.
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, nullptr));
    }
}

// ---------------------------------------------------------------------------
// 2. State slot negative cases (evidence / recognition / decode / helper).
// ---------------------------------------------------------------------------

void test_state_slot_cases() {
    // Positive: a second non-default slot (node -0x8 -> state 0) with another
    // register to show the rule is not tied to EAX/ECX or -4.
    {
        SyntheticImage img;
        constexpr guest_ea kAnchor = 0x601000;
        constexpr guest_ea kFi = 0x601800;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kAnchor, 0xF8, 2);  // edx, node -0x8
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(
            standard_candidate(kAnchor, prologue.fs_write_ea, 7));
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kAnchor, kFi, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kAnchor);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(plan->state_slot_known);
            CHECK(plan->state_slot_ebp_disp == 0);
            CHECK(plan->state_slot_lea_ea == prologue.lea_ea);
            CHECK(plan->state_slot_fs_write_ea == prologue.fs_write_ea);
        }
    }

    // Helper-family owner with a decoy standard-shaped body + fs0_write
    // evidence: must stay unknown and must not scan bytes.
    {
        SyntheticImage img;
        constexpr guest_ea kAnchor = 0x601000;
        constexpr guest_ea kFi = 0x601800;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kAnchor, 0xE8, 1);
        eh::EhRecognitionManifest recognition;
        eh::EhCandidate candidate =
            make_candidate(kAnchor, eh::EhPatternKind::CppEhPrologueHelperCall,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(
            make_evidence(kAnchor, "push_minus_one", 2));
        candidate.evidence.push_back(
            make_evidence(prologue.fs_write_ea, "fs0_write", 7));
        candidate.evidence.push_back(
            make_evidence(prologue.lea_ea, "helper_fs0_write", 3));
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kAnchor, kFi, eh::EhPatternKind::CppEhPrologueHelperCall, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kAnchor);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(plan->state_slot_ebp_disp == 0);
            CHECK(plan->state_slot_lea_ea == 0);
            CHECK(plan->state_slot_fs_write_ea == 0);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_prologue_helper_call_unsupported"));
            CHECK(!plan->state_writes_analyzed);
        }
    }

    // Reg mismatch: lea ecx, fs write source edx.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        guest_ea cur = kA;
        cur = img.put(cur, {0x6A, 0xFF});
        cur = img.put_bytes(cur, push_imm32(0x12345678));
        cur = img.put(cur, {0x64, 0xA1, 0, 0, 0, 0});
        cur = img.put(cur, {0x50});
        cur = img.put_bytes(cur, lea_ebp_reg(1, 0xE8));  // ecx
        const guest_ea w = cur;
        img.put_bytes(cur, mov_fs0_reg(2));               // edx
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        candidate.evidence.push_back(make_evidence(w, "fs0_write", 7));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_slot_reg_mismatch"));
        }
    }

    // Missing fs0_write evidence.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_slot_evidence_missing"));
        }
        (void)prologue;
    }

    // Multiple distinct fs0_write EAs.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        candidate.evidence.push_back(
            make_evidence(prologue.fs_write_ea, "fs0_write", 7));
        candidate.evidence.push_back(
            make_evidence(prologue.fs_write_ea + 1, "fs0_write", 7));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_slot_evidence_multiple"));
        }
    }

    // Missing push_minus_one evidence.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(
            make_evidence(prologue.fs_write_ea, "fs0_write", 7));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_slot_evidence_missing"));
        }
    }

    // Candidate not accepted (Uncertain).
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate = standard_candidate(kA, prologue.fs_write_ea, 7);
        candidate.status = eh::EhCandidateStatus::Uncertain;
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_recognition_not_accepted"));
        }
    }

    // Recognition candidate missing.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhRecognitionManifest recognition;
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_recognition_candidate_missing"));
        }
    }

    // Kind mismatch: standard plan, only a helper candidate at the anchor.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhPrologueHelperCall,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(
            make_evidence(prologue.fs_write_ea, "fs0_write", 7));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_recognition_kind_mismatch"));
        }
    }

    // Recognition null: analyzed=false, known=false, handler analysis still
    // runs (handler case with no funclets here just checks the slot).
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(
            standard_candidate(kA, prologue.fs_write_ea, 7));
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = nullptr;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(!plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics, "state_slot_recognition_missing"));
        }
    }

    // fs0_write not after anchor (W <= A).
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        candidate.evidence.push_back(make_evidence(kA, "fs0_write", 2));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_slot_"));
        }
    }

    // fs0_write length mismatch with the decoded instruction.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        const PrologueInfo prologue =
            emit_standard_prologue(&img, kA, 0xE8, 1);
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(
            standard_candidate(kA, prologue.fs_write_ea, 6));  // decoded is 7
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_fs_write_length_mismatch"));
        }
    }

    // W decodes to a non-fs0-mov (nop).
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601000;
        guest_ea cur = kA;
        cur = img.put(cur, {0x6A, 0xFF});
        cur = img.put_bytes(cur, push_imm32(0x12345678));
        cur = img.put(cur, {0x64, 0xA1, 0, 0, 0, 0});
        cur = img.put(cur, {0x50});
        cur = img.put_bytes(cur, lea_ebp_reg(1, 0xE8));
        const guest_ea w = cur;
        img.put(cur, {0x90});
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(standard_candidate(kA, w, 1));
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics,
                "state_slot_fs_write_decoded_mismatch"));
        }
    }

    // Prologue decode failure: anchor near .text end, truncated 0x0F.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x604FFD;
        img.put(kA, {0x6A, 0xFF});
        img.put(0x604FFF, {0x0F});
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        candidate.evidence.push_back(
            make_evidence(0x605000, "fs0_write", 6));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics, "state_slot_"));
        }
    }

    // Prologue scan limit: more than 64 instructions before the fs write.
    {
        SyntheticImage img;
        constexpr guest_ea kA = 0x601500;
        guest_ea cur = kA;
        cur = img.put(cur, {0x6A, 0xFF});
        const std::vector<u8> nops(64, 0x90);
        cur = img.put_bytes(cur, nops);
        const guest_ea w = cur;
        img.put_bytes(w, mov_fs0_reg(0));  // 64 A3 00 00 00 00, length 6
        eh::EhCandidate candidate =
            make_candidate(kA, eh::EhPatternKind::CppEhStandardPrologue,
                           eh::EhCandidateStatus::PatternCandidate);
        candidate.evidence.push_back(make_evidence(kA, "push_minus_one", 2));
        candidate.evidence.push_back(make_evidence(w, "fs0_write", 6));
        eh::EhRecognitionManifest recognition;
        recognition.candidates.push_back(candidate);
        eh::EhFuncInfoManifest metadata = make_single_owner(
            kA, 0x601800, eh::EhPatternKind::CppEhStandardPrologue, {});
        eh::Seh4ScopeManifest seh4;
        eh::EhPlanManifest plans;
        CHECK(build_plans(metadata, recognition, seh4, &plans));
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(plans, kA);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_analyzed);
            CHECK(!plan->state_slot_known);
            CHECK(has_diagnostic_with_prefix(
                plan->code_diagnostics, "state_slot_prologue_scan_limit"));
        }
    }
}

// ---------------------------------------------------------------------------
// 3. Window normalization and hard failures.
// ---------------------------------------------------------------------------

void test_window_normalization_and_failures() {
    BasicFixture f;
    build_basic_fixture(&f);
    CHECK(f.ok);
    if (!f.ok) {
        return;
    }

    const std::vector<eh::EhPlanCodeWindow> single = {
        {f.window_begin, f.window_end}};
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, single, {});
        CHECK(r.ok);
        CHECK(r.error.empty());
    }
    const std::string single_full = serialize_full(f.plans);

    // Unsorted, duplicate and overlapping windows normalize to the same facts.
    const std::vector<eh::EhPlanCodeWindow> multi = {
        {f.write2_ea, f.window_end},
        {f.window_begin, f.call_site},
        {f.window_begin, f.call_site},
        {f.call_site, f.write2_ea},
    };
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, multi, {});
        CHECK(r.ok);
        CHECK(r.error.empty());
        CHECK(serialize_full(f.plans) == single_full);
    }
    {
        std::vector<eh::EhPlanCodeWindow> reversed = multi;
        std::reverse(reversed.begin(), reversed.end());
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, reversed, {});
        CHECK(r.ok);
        CHECK(serialize_full(f.plans) == single_full);
    }
    {
        // Adjacent/overlapping windows that cross instruction boundaries but
        // merge into the same instruction-boundary range.
        const std::vector<eh::EhPlanCodeWindow> merged = {
            {f.window_begin, f.window_begin + 6},
            {f.call_site, f.write2_ea},
            {f.write2_ea, f.window_end},
        };
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, merged, {});
        CHECK(r.ok);
        CHECK(serialize_full(f.plans) == single_full);
    }

    // Hard failures leave the whole manifest untouched.
    const std::string sentinel = serialize_full(f.plans);
    auto expect_window_failure = [&](const char* name,
                                     const std::vector<eh::EhPlanCodeWindow>& windows) {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, windows, {});
        if (r.ok) {
            std::fprintf(stderr, "window failure '%s' unexpectedly succeeded\n",
                         name);
        }
        CHECK(!r.ok);
        CHECK(!r.error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    };
    expect_window_failure("begin_eq_end",
                          {{f.window_begin, f.window_begin}});
    expect_window_failure("begin_gt_end",
                          {{f.window_begin + 4, f.window_begin}});
    expect_window_failure("not_executable", {{0x605000, 0x605010}});
    expect_window_failure("cross_section", {{0x604FFC, 0x605004}});
    expect_window_failure("virtual_not_raw_backed",
                          {{0x608000, 0x608010}});
    expect_window_failure("decode_failure", {{0x601280, 0x601281}});
    expect_window_failure("crosses_window_end",
                          {{f.window_begin, f.window_begin + 2}});
    expect_window_failure("begin_not_on_boundary",
                          {{f.window_begin, f.window_begin + 2},
                           {f.window_begin + 1, f.window_end}});

    // No owner input: window facts are not analyzed (slot still derived).
    {
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &f.recognition;
        std::string error = "x";
        CHECK(eh::apply_eh_plan_code_facts(f.img.image, inputs, &f.plans,
                                           &error));
        CHECK(error.empty());
        const eh::EhFunctionPlan* plan = find_function(f.plans, f.anchor);
        CHECK(plan != nullptr);
        if (plan != nullptr) {
            CHECK(plan->state_slot_known);
            CHECK(!plan->state_writes_analyzed);
            CHECK(plan->state_writes.empty());
            CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                             "state_write_windows_missing"));
        }
    }

    // error null is allowed on failure; plans null is a hard error.
    {
        std::string error = "x";
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor,
            {{f.window_begin, f.window_begin}}, {});
        CHECK(!r.ok);
        CHECK(!r.error.empty());
        eh::EhPlanCodeInputs null_plans_inputs;
        null_plans_inputs.recognition = &f.recognition;
        CHECK(!eh::apply_eh_plan_code_facts(f.img.image, null_plans_inputs,
                                            nullptr, &error));
        CHECK(!error.empty());
        CHECK(!eh::apply_eh_plan_code_facts(f.img.image, null_plans_inputs,
                                            nullptr, nullptr));
    }
}

// ---------------------------------------------------------------------------
// 4. Explicit observations and input-contract hard failures.
// ---------------------------------------------------------------------------

void test_observations_and_input_failures() {
    BasicFixture f;
    build_basic_fixture(&f);
    CHECK(f.ok);
    if (!f.ok) {
        return;
    }

    const std::vector<eh::EhPlanCodeWindow> windows = {
        {f.window_begin, f.window_end}};
    const std::vector<eh::StateObservation> observations = {
        {0x6010F0, false, 0, eh::StateObservationSource::CallerInput},
        {f.call_site, true, 0, eh::StateObservationSource::CallerInput},
        {f.call_site, true, 0, eh::StateObservationSource::CallerInput},
    };
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, windows,
            observations);
        CHECK(r.ok);
        CHECK(r.error.empty());
    }
    const eh::EhFunctionPlan* plan = find_function(f.plans, f.anchor);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    CHECK(plan->state_observations.size() == 2);
    const eh::StateObservation* call_obs =
        find_observation(*plan, f.call_site);
    CHECK(call_obs != nullptr);
    if (call_obs != nullptr) {
        CHECK(call_obs->known);
        CHECK(call_obs->state == 0);
        CHECK(call_obs->source == eh::StateObservationSource::CallerInput);
    }
    const eh::StateObservation* unknown_obs =
        find_observation(*plan, 0x6010F0);
    CHECK(unknown_obs != nullptr);
    if (unknown_obs != nullptr) {
        CHECK(!unknown_obs->known);
        CHECK(unknown_obs->source == eh::StateObservationSource::CallerInput);
    }
    const std::string sentinel = serialize_full(f.plans);

    // Same-site observation conflict (state differs).
    {
        const std::vector<eh::StateObservation> bad = {
            {f.call_site, true, 0, eh::StateObservationSource::CallerInput},
            {f.call_site, true, 5, eh::StateObservationSource::CallerInput},
        };
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, windows, bad);
        CHECK(!r.ok);
        CHECK(!r.error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // Same-site observation conflict (known differs).
    {
        const std::vector<eh::StateObservation> bad = {
            {f.call_site, true, 0, eh::StateObservationSource::CallerInput},
            {f.call_site, false, 0, eh::StateObservationSource::CallerInput},
        };
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, windows, bad);
        CHECK(!r.ok);
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // Duplicate owner input (code windows) -> hard failure.
    {
        eh::EhOwnerCodeInput owner;
        owner.owner_candidate_anchor_ea = f.anchor;
        owner.normal_windows = windows;
        eh::EhOwnerCodeInput owners[2] = {owner, owner};
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &f.recognition;
        inputs.owners = owners;
        std::string error = "x";
        CHECK(!eh::apply_eh_plan_code_facts(f.img.image, inputs, &f.plans,
                                            &error));
        CHECK(!error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // Duplicate state input owner -> hard failure.
    {
        const eh::StateObservation one = {
            f.call_site, true, 0, eh::StateObservationSource::CallerInput};
        eh::EhStateInput state;
        state.owner_candidate_anchor_ea = f.anchor;
        state.observations = std::span<const eh::StateObservation>(&one, 1);
        eh::EhStateInput states[2] = {state, state};
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &f.recognition;
        inputs.state_inputs = states;
        std::string error = "x";
        CHECK(!eh::apply_eh_plan_code_facts(f.img.image, inputs, &f.plans,
                                            &error));
        CHECK(!error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // Owner input not found -> hard failure.
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, 0x601B00, windows, {});
        CHECK(!r.ok);
        CHECK(!r.error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // State input owner not found -> hard failure.
    {
        eh::EhStateInput state;
        state.owner_candidate_anchor_ea = 0x601B00;
        eh::EhPlanCodeInputs inputs;
        inputs.recognition = &f.recognition;
        inputs.state_inputs = std::span<const eh::EhStateInput>(&state, 1);
        std::string error = "x";
        CHECK(!eh::apply_eh_plan_code_facts(f.img.image, inputs, &f.plans,
                                            &error));
        CHECK(!error.empty());
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // A SEH4 frame anchor does not count as an owner plan -> hard failure.
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.seh4_frame_anchor,
            windows, {});
        CHECK(!r.ok);
        CHECK(serialize_full(f.plans) == sentinel);
    }
    // Empty observations are a valid explicit input.
    {
        const ApplyResult r = apply_owner_windows(
            &f.plans, f.img.image, &f.recognition, f.anchor, windows, {});
        CHECK(r.ok);
        const eh::EhFunctionPlan* p = find_function(f.plans, f.anchor);
        CHECK(p != nullptr);
        if (p != nullptr) {
            CHECK(p->state_observations.empty());
        }
    }
}

// ---------------------------------------------------------------------------
// 5. Handler exit shapes.
// ---------------------------------------------------------------------------

void test_handler_exit_cases() {
    SyntheticImage img;
    constexpr guest_ea kAnchor = 0x601000;
    constexpr guest_ea kFi = 0x601800;

    constexpr guest_ea h_cont = 0x602000;
    constexpr guest_ea h_call_after_mov = 0x602040;
    constexpr guest_ea h_jmp = 0x602080;
    constexpr guest_ea h_jcc = 0x6020C0;
    constexpr guest_ea h_ret_no_mov = 0x602100;
    constexpr guest_ea h_ret_imm = 0x602140;
    constexpr guest_ea h_multi_mov = 0x602180;
    constexpr guest_ea h_nop_between = 0x6021C0;
    constexpr guest_ea h_xor_clears = 0x602200;
    constexpr guest_ea h_pop_clears = 0x602240;
    constexpr guest_ea h_cont_inside = 0x602280;
    constexpr guest_ea h_cont_nonexec = 0x6022C0;
    constexpr guest_ea h_unwind_action = 0x602300;
    constexpr guest_ea h_scan_limit = 0x603000;
    constexpr guest_ea h_decode_fail = 0x604FFF;
    constexpr guest_ea h_not_exec = 0x605000;

    // h_cont: push; call; mov [ebp-4],3; mov eax,0x601F00; ret
    {
        guest_ea cur = h_cont;
        cur = img.put_bytes(cur, push_imm32(0x52DE38));
        cur = img.put_bytes(cur, call_rel32_zero());
        cur = img.put_bytes(cur, mov_mem32_imm32(0xF0, 3));
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F00));
        img.put(cur, {0xC3});
    }
    // h_call_after_mov: mov eax,imm; call; ret -> call clears candidate.
    {
        guest_ea cur = h_call_after_mov;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F04));
        cur = img.put_bytes(cur, call_rel32_zero());
        img.put(cur, {0xC3});
    }
    // h_jmp: mov eax,imm; jmp
    {
        guest_ea cur = h_jmp;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F08));
        img.put_bytes(cur, jmp_rel32_zero());
    }
    // h_jcc: mov eax,imm; jcc
    {
        guest_ea cur = h_jcc;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F0C));
        img.put_bytes(cur, jcc_rel32_zero());
    }
    // h_ret_no_mov: ret
    img.put(h_ret_no_mov, {0xC3});
    // h_ret_imm: mov eax,imm; ret 0x10
    {
        guest_ea cur = h_ret_imm;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F10));
        img.put(cur, {0xC2, 0x10, 0x00});
    }
    // h_multi_mov: mov eax,A; mov eax,B; ret
    {
        guest_ea cur = h_multi_mov;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F14));
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F18));
        img.put(cur, {0xC3});
    }
    // h_nop_between: mov eax,imm; nop; ret
    {
        guest_ea cur = h_nop_between;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F1C));
        cur = img.put(cur, {0x90});
        img.put(cur, {0xC3});
    }
    // h_xor_clears: mov eax,imm; xor eax,eax; ret
    {
        guest_ea cur = h_xor_clears;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F20));
        cur = img.put(cur, {0x31, 0xC0});
        img.put(cur, {0xC3});
    }
    // h_pop_clears: mov eax,imm; pop eax; ret
    {
        guest_ea cur = h_pop_clears;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F24));
        cur = img.put(cur, {0x58});
        img.put(cur, {0xC3});
    }
    // h_cont_inside: mov eax, <self>; ret
    {
        guest_ea cur = h_cont_inside;
        cur = img.put_bytes(cur, mov_eax_imm32(h_cont_inside));
        img.put(cur, {0xC3});
    }
    // h_cont_nonexec: mov eax, .rdata EA; ret
    {
        guest_ea cur = h_cont_nonexec;
        cur = img.put_bytes(cur, mov_eax_imm32(0x605000));
        img.put(cur, {0xC3});
    }
    // h_unwind_action looks like a continuation but is an UnwindAction.
    {
        guest_ea cur = h_unwind_action;
        cur = img.put_bytes(cur, mov_eax_imm32(0x601F28));
        img.put(cur, {0xC3});
    }
    // h_scan_limit: 1024 nops then ret.
    {
        const std::vector<u8> nops(1024, 0x90);
        img.put_bytes(h_scan_limit, nops);
        img.put(h_scan_limit + 1024, {0xC3});
    }
    // h_decode_fail: last byte of .text is a truncated 0x0F escape.
    img.put(h_decode_fail, {0x0F});

    const std::vector<guest_ea> handlers = {
        h_cont, h_call_after_mov, h_jmp, h_jcc, h_ret_no_mov,
        h_ret_imm, h_multi_mov, h_nop_between, h_xor_clears, h_pop_clears,
        h_cont_inside, h_cont_nonexec, h_scan_limit, h_decode_fail,
        h_not_exec};

    eh::EhRecognitionManifest recognition;  // empty; apply gets nullptr
    eh::EhFuncInfoManifest metadata = make_single_owner(
        kAnchor, kFi, eh::EhPatternKind::CppEhStandardPrologue, handlers,
        h_unwind_action);
    eh::Seh4ScopeManifest seh4;
    eh::EhPlanManifest plans;
    CHECK(build_plans(metadata, recognition, seh4, &plans));

    eh::EhPlanCodeInputs inputs;  // recognition == nullptr, no owners/state
    std::string error = "x";
    CHECK(eh::apply_eh_plan_code_facts(img.image, inputs, &plans, &error));
    CHECK(error.empty());

    const eh::EhFunctionPlan* plan = find_function(plans, kAnchor);
    CHECK(plan != nullptr);
    if (plan == nullptr) {
        return;
    }
    // Slot: recognition missing -> not analyzed, Unknown; handler exit runs.
    CHECK(!plan->state_slot_analyzed);
    CHECK(!plan->state_slot_known);
    CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                     "state_slot_recognition_missing"));

    auto check_handler = [&](guest_ea ea, eh::FuncletExit expected_exit,
                             guest_ea expected_ret, guest_ea expected_cont) {
        const eh::FuncletPlan* funclet =
            find_funclet(*plan, eh::FuncletKind::Handler, ea);
        CHECK(funclet != nullptr);
        if (funclet == nullptr) {
            std::fprintf(stderr, "handler 0x%X not found\n",
                         static_cast<unsigned>(ea));
            return;
        }
        CHECK(funclet->exit_analyzed);
        CHECK(funclet->exit_kind == expected_exit);
        CHECK(funclet->exit_kind != eh::FuncletExit::FunctionReturn);
        CHECK(funclet->exit_kind != eh::FuncletExit::NewThrow);
        CHECK(funclet->exit_kind != eh::FuncletExit::Rethrow);
        CHECK(funclet->ret_ea == expected_ret);
        if (expected_exit == eh::FuncletExit::Continuation) {
            CHECK(funclet->continuation_ea == expected_cont);
        }
    };

    check_handler(h_cont, eh::FuncletExit::Continuation, h_cont + 22, 0x601F00);
    // call after mov clears the EAX candidate -> Unknown, ret still recorded.
    check_handler(h_call_after_mov, eh::FuncletExit::Unknown,
                  h_call_after_mov + 10, 0);
    check_handler(h_jmp, eh::FuncletExit::Unknown, 0, 0);
    check_handler(h_jcc, eh::FuncletExit::Unknown, 0, 0);
    // Direct ret with no mov: Unknown but ret_ea recorded.
    check_handler(h_ret_no_mov, eh::FuncletExit::Unknown, h_ret_no_mov, 0);
    // ret imm is a near ret.
    check_handler(h_ret_imm, eh::FuncletExit::Continuation, h_ret_imm + 5,
                  0x601F10);
    // Last mov eax,imm wins.
    check_handler(h_multi_mov, eh::FuncletExit::Continuation,
                  h_multi_mov + 10, 0x601F18);
    // Nop does not write EAX.
    check_handler(h_nop_between, eh::FuncletExit::Continuation,
                  h_nop_between + 6, 0x601F1C);
    // xor eax,eax / pop eax clear the candidate.
    check_handler(h_xor_clears, eh::FuncletExit::Unknown,
                  h_xor_clears + 7, 0);
    check_handler(h_pop_clears, eh::FuncletExit::Unknown,
                  h_pop_clears + 6, 0);
    // Continuation inside the scanned handler: still Continuation by shape.
    check_handler(h_cont_inside, eh::FuncletExit::Continuation,
                  h_cont_inside + 5, h_cont_inside);
    // Non-executable continuation: still Continuation by shape.
    check_handler(h_cont_nonexec, eh::FuncletExit::Continuation,
                  h_cont_nonexec + 5, 0x605000);
    // Not executable handler: analyzed, Unknown.
    check_handler(h_not_exec, eh::FuncletExit::Unknown, 0, 0);
    // Decode failure: analyzed, Unknown, no ret.
    check_handler(h_decode_fail, eh::FuncletExit::Unknown, 0, 0);
    // Scan limit: analyzed, Unknown, no ret.
    check_handler(h_scan_limit, eh::FuncletExit::Unknown, 0, 0);

    // UnwindAction is never analyzed as a handler exit.
    const eh::FuncletPlan* action =
        find_funclet(*plan, eh::FuncletKind::UnwindAction, h_unwind_action);
    CHECK(action != nullptr);
    if (action != nullptr) {
        CHECK(!action->exit_analyzed);
        CHECK(action->exit_kind == eh::FuncletExit::Unknown);
        CHECK(action->ret_ea == 0);
        CHECK(action->continuation_ea == 0);
    }

    // Required diagnostics (prefix-level; diagnostics are shared per plan).
    CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                     "handler_exit_unknown_shape"));
    CHECK(has_diagnostic_with_prefix(
        plan->code_diagnostics, "handler_exit_continuation_inside_handler"));
    CHECK(has_diagnostic_with_prefix(
        plan->code_diagnostics, "handler_exit_continuation_not_executable"));
    CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                     "handler_exit_not_executable"));
    CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                     "handler_exit_decode_failed"));
    CHECK(has_diagnostic_with_prefix(plan->code_diagnostics,
                                     "handler_exit_scan_limit"));
    CHECK(std::is_sorted(plan->code_diagnostics.begin(),
                         plan->code_diagnostics.end()));
    CHECK(sorted_unique(plan->code_diagnostics));

    // Handler ret is never a normal return: no funclets emit FunctionReturn.
    for (const eh::FuncletPlan& c : plan->funclets) {
        if (c.kind == eh::FuncletKind::Handler) {
            CHECK(c.exit_analyzed);
        }
        CHECK(c.exit_kind != eh::FuncletExit::FunctionReturn);
    }
}

// ---------------------------------------------------------------------------
// Real AGE asset path.
// ---------------------------------------------------------------------------

bool ea_in_ranges(const std::vector<age::engine::abi::CodeRange>& ranges,
                  guest_ea ea) {
    for (const age::engine::abi::CodeRange& range : ranges) {
        if (ea >= range.begin && ea < range.end) {
            return true;
        }
    }
    return false;
}

void test_real(const std::string& asset_path) {
    loader::PeImage image;
    std::string error;
    if (!loader::load_pe_file(asset_path, image, &error)) {
        std::fprintf(stderr, "FAIL: cannot load real AGE asset: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    eh::EhRecognitionManifest recognition;
    if (!eh::recognize_eh_patterns(image, &recognition, &error)) {
        std::fprintf(stderr, "FAIL: recognition failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }
    eh::EhFuncInfoManifest metadata;
    if (!eh::parse_eh_metadata(image, recognition, &metadata, &error)) {
        std::fprintf(stderr, "FAIL: metadata parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    eh::Seh4ScopeManifest seh4;
    if (!eh::parse_seh4_scopes(image, recognition, &metadata, &seh4, &error)) {
        std::fprintf(stderr, "FAIL: SEH4 scope parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    eh::EhPlanManifest plans;
    eh::EhPlanMetadataInputs metadata_inputs{&recognition, &metadata, &seh4,
                                             nullptr};
    if (!eh::build_eh_plan_metadata(metadata_inputs, &plans, &error)) {
        std::fprintf(stderr, "FAIL: metadata plan build failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    // Probe-only WinMain normal-range recovery; 06 product code never includes
    // extent. The EAs here are probe identity locators only.
    constexpr guest_ea kWinMainEntry = 0x4BA890;
    constexpr guest_ea kTmainEntry = 0x4EDA71;
    constexpr guest_ea kWinMainAnchor = 0x4BA893;
    constexpr guest_ea kWinMainFuncInfo = 0x54AB0C;
    constexpr guest_ea kWinMainHandler = 0x4BB564;
    constexpr guest_ea kWinMainCallSite = 0x4BB517;
    constexpr guest_ea kWinMainStateWrite = 0x4BB51C;
    constexpr guest_ea kWinMainUnknownWrite = 0x4BB0A8;
    constexpr guest_ea kWinMainUnknownWrite2 = 0x4BB5E8;
    constexpr guest_ea kWinMainHandlerWrite = 0x4BB56F;
    constexpr guest_ea kWinMainHandlerRet = 0x4BB57B;
    constexpr guest_ea kWinMainContinuation = 0x4BB57C;
    constexpr guest_ea kSeh4FrameAnchor = 0x4EDA71;
    constexpr guest_ea kSeh4ScopeTable = 0x54C858;
    constexpr age::engine::ModuleId kProbeModule = 7;

    const guest_ea entry_ea = image.image_base + image.entry_rva;
    const std::vector<guest_ea> others = {entry_ea, kTmainEntry};
    const std::vector<codegen::FunctionExtentWindow> no_non_normal;
    codegen::FunctionExtentInputs extent_inputs;
    extent_inputs.other_function_entries = others;
    extent_inputs.non_normal_windows = no_non_normal;
    codegen::FunctionExtent extent;
    std::string extent_error;
    const bool extent_ok = codegen::recover_function_extent(
        image, kProbeModule, kWinMainEntry, extent_inputs, &extent,
        &extent_error);
    CHECK(extent_ok);
    CHECK(extent_error.empty());
    CHECK(extent.complete);
    CHECK(!extent.normal_ranges.empty());
    if (!extent_ok) {
        std::fprintf(stderr, "FAIL: WinMain extent recovery: %s\n",
                     extent_error.c_str());
        return;
    }
    std::vector<eh::EhPlanCodeWindow> windows;
    for (const age::engine::abi::CodeRange& range : extent.normal_ranges) {
        windows.push_back({range.begin, range.end});
    }

    const std::vector<eh::StateObservation> observations = {
        {kWinMainCallSite, true, 0, eh::StateObservationSource::CallerInput},
    };
    eh::EhOwnerCodeInput owner;
    owner.owner_candidate_anchor_ea = kWinMainAnchor;
    owner.normal_windows = windows;
    eh::EhStateInput state;
    state.owner_candidate_anchor_ea = kWinMainAnchor;
    state.observations = observations;
    eh::EhPlanCodeInputs code_inputs;
    code_inputs.recognition = &recognition;
    code_inputs.owners = std::span<const eh::EhOwnerCodeInput>(&owner, 1);
    code_inputs.state_inputs = std::span<const eh::EhStateInput>(&state, 1);
    error = "x";
    if (!eh::apply_eh_plan_code_facts(image, code_inputs, &plans, &error)) {
        std::fprintf(stderr, "FAIL: apply_eh_plan_code_facts failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    CHECK(error.empty());

    const eh::EhFunctionPlan* winmain = nullptr;
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        if (plan.owner_candidate_anchor_ea == kWinMainAnchor &&
            plan.funcinfo_ea == kWinMainFuncInfo) {
            winmain = &plan;
            break;
        }
    }
    CHECK(winmain != nullptr);
    if (winmain == nullptr) {
        return;
    }

    // Metadata relation to the input owner/FuncInfo records.
    const eh::EhOwnerCandidate* owner_in = nullptr;
    for (const eh::EhOwnerCandidate& candidate : metadata.owner_candidates) {
        if (candidate.registration_anchor_ea == kWinMainAnchor &&
            candidate.funcinfo_ea == kWinMainFuncInfo) {
            owner_in = &candidate;
            break;
        }
    }
    CHECK(owner_in != nullptr);
    if (owner_in != nullptr) {
        CHECK(winmain->owner_resolved == owner_in->resolved);
        CHECK(winmain->registration_kind == owner_in->registration_kind);
        CHECK(winmain->registered_handler_ea ==
              owner_in->registered_handler_ea);
        CHECK(winmain->handler_stub_ea == owner_in->handler_stub_ea);
        CHECK(owner_in->registration_kind ==
              eh::EhPatternKind::CppEhStandardPrologue);
    }
    CHECK(winmain->registration_kind ==
          eh::EhPatternKind::CppEhStandardPrologue);

    // State slot: byte fact from the standard prologue (node -0xC + 8 = -4).
    CHECK(winmain->state_slot_analyzed);
    CHECK(winmain->state_slot_known);
    CHECK(winmain->state_slot_ebp_disp == -4);
    CHECK(winmain->state_slot_lea_ea != 0);
    CHECK(winmain->state_slot_fs_write_ea != 0);
    CHECK(winmain->state_writes_analyzed);
    for (const eh::StateWrite& w : winmain->state_writes) {
        bool in_window = false;
        for (const eh::EhPlanCodeWindow& window : windows) {
            if (w.ea >= window.begin && w.ea < window.end) {
                in_window = true;
                break;
            }
        }
        CHECK(in_window);
    }

    // 0x4BB51C writes a known value inside a try state range.
    const eh::StateWrite* try_write = find_write(*winmain, kWinMainStateWrite);
    CHECK(try_write != nullptr);
    if (try_write != nullptr) {
        CHECK(try_write->value_known);
        bool in_try_range = false;
        for (const eh::EhTryPlan& t : winmain->tries) {
            if (static_cast<std::int64_t>(try_write->value) >=
                    static_cast<std::int64_t>(t.try_low) &&
                static_cast<std::int64_t>(try_write->value) <=
                    static_cast<std::int64_t>(t.try_high)) {
                in_try_range = true;
            }
        }
        CHECK(in_try_range);
    }
    // Register-source writes are unknown.
    const eh::StateWrite* unknown1 =
        find_write(*winmain, kWinMainUnknownWrite);
    const eh::StateWrite* unknown2 =
        find_write(*winmain, kWinMainUnknownWrite2);
    CHECK(unknown1 != nullptr);
    CHECK(unknown2 != nullptr);
    if (unknown1 != nullptr) {
        CHECK(!unknown1->value_known);
    }
    if (unknown2 != nullptr) {
        CHECK(!unknown2->value_known);
    }
    // The handler's state write is in the non-normal hole, not in state_writes.
    CHECK(find_write(*winmain, kWinMainHandlerWrite) == nullptr);

    // Handler continuation: ret is the handler exit, not a normal return.
    const eh::FuncletPlan* handler =
        find_funclet(*winmain, eh::FuncletKind::Handler, kWinMainHandler);
    CHECK(handler != nullptr);
    if (handler != nullptr) {
        CHECK(handler->exit_analyzed);
        CHECK(handler->exit_kind == eh::FuncletExit::Continuation);
        CHECK(handler->exit_kind != eh::FuncletExit::FunctionReturn);
        CHECK(handler->ret_ea == kWinMainHandlerRet);
        CHECK(handler->continuation_ea == kWinMainContinuation);
    }
    CHECK(!ea_in_ranges(extent.normal_ranges, kWinMainHandlerRet));
    CHECK(!ea_in_ranges(extent.normal_ranges, kWinMainContinuation));

    // Explicit observation 0x4BB517 state=0 and the try-range relation.
    const eh::StateObservation* call_obs =
        find_observation(*winmain, kWinMainCallSite);
    CHECK(call_obs != nullptr);
    if (call_obs != nullptr) {
        CHECK(call_obs->source == eh::StateObservationSource::CallerInput);
        CHECK(call_obs->known);
        CHECK(call_obs->state == 0);
    }
    CHECK(!winmain->tries.empty());
    for (const eh::EhTryPlan& t : winmain->tries) {
        if (call_obs != nullptr) {
            CHECK(!(static_cast<std::int64_t>(call_obs->state) >=
                        static_cast<std::int64_t>(t.try_low) &&
                    static_cast<std::int64_t>(call_obs->state) <=
                        static_cast<std::int64_t>(t.try_high)));
        }
        bool found_enter_write = false;
        for (const eh::StateWrite& w : winmain->state_writes) {
            if (w.value_known &&
                static_cast<std::int64_t>(w.value) >=
                    static_cast<std::int64_t>(t.try_low) &&
                static_cast<std::int64_t>(w.value) <=
                    static_cast<std::int64_t>(t.try_high) &&
                w.ea > kWinMainCallSite) {
                found_enter_write = true;
            }
        }
        CHECK(found_enter_write);
    }

    // Linear EA-order nearest state write before the call (NOT a path/dataflow
    // proof): in the actual bytes this is 0x4BB0B6 (`mov dword [ebp-4],-1`),
    // which sits in another branch block ending with jmp 0x4BB5EB. The
    // separately asserted 0x4BB0A8 (`mov [ebp-4],bl`) is unknown. This pins the
    // byte fact; the narrow scan still does not prove call state=0.
    const eh::StateWrite* nearest_before_call = nullptr;
    for (const eh::StateWrite& w : winmain->state_writes) {
        if (w.ea < kWinMainCallSite &&
            (nearest_before_call == nullptr ||
             w.ea > nearest_before_call->ea)) {
            nearest_before_call = &w;
        }
    }
    CHECK(nearest_before_call != nullptr);
    if (nearest_before_call != nullptr) {
        CHECK(nearest_before_call->ea == 0x4BB0B6);
        CHECK(nearest_before_call->value_known);
        CHECK(nearest_before_call->value == -1);
    }

    // SEH4: no code facts; confirm family separation only.
    const eh::Seh4FramePlan* seh4_plan = nullptr;
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        if (frame.frame_anchor_ea == kSeh4FrameAnchor &&
            frame.scope_table_ea == kSeh4ScopeTable) {
            seh4_plan = &frame;
            break;
        }
    }
    CHECK(seh4_plan != nullptr);
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        CHECK(plan.owner_candidate_anchor_ea != kSeh4FrameAnchor);
    }

    // Diagnostic read-out only (never asserted as fixed counts).
    std::printf(
        "[eh-plans-code-real] functions=%zu seh4_frames=%zu "
        "winmain_state_writes=%zu state_slot_disp=%d "
        "handler_exit=%d ret=0x%X cont=0x%X nearest_before_call=0x%X "
        "nearest_known=%d nearest_value=%d\n",
        plans.functions.size(), plans.seh4_frames.size(),
        winmain->state_writes.size(), winmain->state_slot_ebp_disp,
        handler != nullptr ? static_cast<int>(handler->exit_kind) : -1,
        handler != nullptr ? static_cast<unsigned>(handler->ret_ea) : 0u,
        handler != nullptr ? static_cast<unsigned>(handler->continuation_ea)
                           : 0u,
        nearest_before_call != nullptr
            ? static_cast<unsigned>(nearest_before_call->ea)
            : 0u,
        nearest_before_call != nullptr && nearest_before_call->value_known ? 1
                                                                           : 0,
        nearest_before_call != nullptr ? nearest_before_call->value : 0);
    std::printf(
        "[eh-plans-code-real] winmain_windows=%zu extent_ranges=%zu "
        "extent_complete=%d\n",
        windows.size(), extent.normal_ranges.size(), extent.complete ? 1 : 0);
}

}  // namespace

int main(int argc, char** argv) {
    test_state_slot_and_writes();
    test_state_slot_cases();
    test_window_normalization_and_failures();
    test_observations_and_input_failures();
    test_handler_exit_cases();

    std::string asset_path;
    if (argc > 1) {
        asset_path = argv[1];
    }
    if (!asset_path.empty()) {
        test_real(asset_path);
    } else {
        std::printf("[eh-plans-code] no asset path; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_06_eh_plans_code_probe: ok\n");
    return 0;
}
