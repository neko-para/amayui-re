// Module 06 C++ EH + SEH4 06-S0-1 probe: Stage 0 EhEmitPlan data contract.
//
// Synthetic cases build an in-memory PeImage (real x86-32 machine bytes, EAs
// rooted at 0x0060xxxx so they never collide with the real WinMain/startup
// chain) plus hand-built 06 manifests, then call build_eh_emit_manifest.
// Covered: C++ standard prologue/epilogue site derivation (push -1 / handler /
// fs read / saved-fs push / saved-eax push / node lea / fs write / ESP capture
// + epilogue node read / fs restore / saved pop), StateSlot Keep vs
// RegistrationNode/SavedEsp Drop, funclet classification, complete=false
// fail-closed diagnostics, hard errors (window/handler, duplicate/cross-family
// anchors, same entry in both families, invalid/out-of-window sites, covered
// state writes), idempotence and input immutability; SEH4 prolog4/epilog4
// (prologue helper call + scope table cleanup/filtered + epilog helper call),
// frame_size, scope dispositions, family separation.
//
// The optional real-AGE path runs the existing 06 chain and (PROBE-ONLY)
// converts 03 normal ranges into EhPlanCodeWindow. `src/eh` never includes or
// calls extent. EAs (0x4BA890/0x4BA893/0x54AB0C/0x4EDA71/0x54C858/0x4F1290/...)
// are probe identity locators only, never builder rules.
//
// Usage: age_engine_06_eh_emit_plan_probe [<AGE.EXE>]

#include "eh/eh_emit_plan.h"
#include "eh/eh_metadata.h"
#include "eh/eh_plans.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "eh/eh_windows.h"
#include "loader/pe_image.h"
#include "codegen/function_extent.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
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
// Compile-time type separation claims.
// ---------------------------------------------------------------------------

template <typename T>
concept HasFunctionEntry = requires(const T& v) { v.function_entry_ea; };
template <typename T>
concept HasScopeTableEa = requires(const T& v) { v.scope_table_ea; };
template <typename T>
concept HasFuncinfoEa = requires(const T& v) { v.funcinfo_ea; };
template <typename T>
concept HasFunclets = requires(const T& v) { v.funclets; };
template <typename T>
concept HasSites = requires(const T& v) { v.sites; };

static_assert(HasFunctionEntry<eh::EhEmitPlan>);
static_assert(HasFunctionEntry<eh::Seh4EmitPlan>);
static_assert(!HasScopeTableEa<eh::EhEmitPlan>);
static_assert(!HasFuncinfoEa<eh::Seh4EmitPlan>);
static_assert(HasFunclets<eh::EhEmitPlan>);
static_assert(!HasFunclets<eh::Seh4EmitPlan>);
static_assert(HasSites<eh::EhEmitPlan>);
static_assert(HasSites<eh::Seh4EmitPlan>);

// ---------------------------------------------------------------------------
// In-memory PE fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kImageBase = 0x00600000;

class SyntheticImage {
public:
    SyntheticImage() {
        image.path = "synthetic-06-s0-1";
        image.image_base = kImageBase;
        image.bytes.assign(0x10000, 0);
        add_section(".text", 0x1000, 0x8000, 0x1000, 0x8000, 0x60000020);
        add_section(".rdata", 0x9000, 0x1000, 0x9000, 0x1000, 0x40000040);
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

    void put_nops(guest_ea ea, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            put(ea + static_cast<guest_ea>(i), {0x90});
        }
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
// x86-32 byte emitters (encoding rules only; no corpus).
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

// mov fs:[0], r32
std::vector<u8> mov_fs0_reg(u8 src_reg) {
    return {0x64, 0x89,
            static_cast<u8>(0x05 | ((src_reg & 7u) << 3)), 0, 0, 0, 0};
}

// mov eax, fs:[0]
std::vector<u8> mov_eax_fs0() { return {0x64, 0xA1, 0, 0, 0, 0}; }

// mov byte ptr [ebp+disp8], imm8
std::vector<u8> mov_mem8_imm8(u8 disp, u8 imm) { return {0xC6, 0x45, disp, imm}; }

// mov dword ptr [ebp+disp8], r32
std::vector<u8> mov_mem32_reg(u8 disp, u8 reg) {
    return {0x89, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

// mov r32, [ebp+disp8]
std::vector<u8> mov_reg_mem32(u8 reg, u8 disp) {
    return {0x8B, static_cast<u8>(0x40 | ((reg & 7u) << 3) | 5), disp};
}

std::vector<u8> pop_reg(u8 reg) { return {static_cast<u8>(0x58 + (reg & 7u))}; }
std::vector<u8> push_reg(u8 reg) { return {static_cast<u8>(0x50 + (reg & 7u))}; }

std::vector<u8> call_rel32(guest_ea from, guest_ea target) {
    const std::int64_t disp =
        static_cast<std::int64_t>(target) -
        static_cast<std::int64_t>(from + 5);
    const u32 value = static_cast<u32>(static_cast<std::int32_t>(disp));
    return {0xE8, static_cast<u8>(value & 0xFF),
            static_cast<u8>((value >> 8) & 0xFF),
            static_cast<u8>((value >> 16) & 0xFF),
            static_cast<u8>((value >> 24) & 0xFF)};
}

// ---------------------------------------------------------------------------
// Manifest helpers.
// ---------------------------------------------------------------------------

eh::EhInstructionEvidence make_evidence(guest_ea ea, const char* role,
                                        u8 length) {
    eh::EhInstructionEvidence ev;
    ev.ea = ea;
    ev.role = role;
    ev.length = length;
    return ev;
}

eh::EhFs0Access make_fs0_access(guest_ea ea, eh::EhFsAccessKind kind) {
    eh::EhFs0Access access;
    access.insn.ea = ea;
    access.kind = kind;
    return access;
}

void add_standard_candidate(eh::EhRecognitionManifest* recognition,
                            guest_ea anchor, guest_ea fs_write_ea,
                            guest_ea registered_handler_ea) {
    eh::EhCandidate candidate;
    candidate.ea = anchor;
    candidate.kind = eh::EhPatternKind::CppEhStandardPrologue;
    candidate.status = eh::EhCandidateStatus::PatternCandidate;
    candidate.evidence.push_back(make_evidence(anchor, "push_minus_one", 2));
    candidate.evidence.push_back(
        make_evidence(anchor + 2, "push_handler", 5));
    candidate.evidence.push_back(make_evidence(anchor + 7, "fs0_read", 6));
    candidate.evidence.push_back(
        make_evidence(fs_write_ea, "fs0_write", 7));
    candidate.has_handler_ea = true;
    candidate.handler_ea = registered_handler_ea;
    recognition->candidates.push_back(candidate);
}

void add_seh4_prolog4_candidate(eh::EhRecognitionManifest* recognition,
                                guest_ea anchor, u32 frame_size,
                                guest_ea scope_table_ea,
                                guest_ea prolog_helper_ea,
                                guest_ea shared_handler_ea) {
    eh::EhCandidate candidate;
    candidate.ea = anchor;
    candidate.kind = eh::EhPatternKind::Seh4PrologueHelperCall;
    candidate.status = eh::EhCandidateStatus::PatternCandidate;
    candidate.evidence.push_back(
        make_evidence(anchor, "prologue_frame_size_push", 5));
    candidate.evidence.push_back(
        make_evidence(anchor + 5, "scope_table_push", 5));
    candidate.evidence.push_back(
        make_evidence(anchor + 10, "prologue_helper_call", 5));
    candidate.has_scope_table_ea = true;
    candidate.scope_table_ea = scope_table_ea;
    candidate.has_handler_ea = true;
    candidate.handler_ea = shared_handler_ea;
    candidate.has_transfer_target = true;
    candidate.transfer_target_ea = prolog_helper_ea;
    (void)frame_size;
    recognition->candidates.push_back(candidate);
}

// ---------------------------------------------------------------------------
// Synthetic C++ standard EH fixture (distinct EAs, never WinMain's).
// ---------------------------------------------------------------------------

constexpr guest_ea kCxxEntry = 0x602000;
constexpr guest_ea kCxxAnchor = 0x602003;
constexpr guest_ea kCxxFi = 0x602900;
constexpr guest_ea kCxxRegisteredHandler = 0x602700;
constexpr guest_ea kCxxHandlerStub = 0x602720;
constexpr guest_ea kCxxAction = 0x602400;
constexpr guest_ea kCxxHandler = 0x602060;
constexpr guest_ea kCxxHandlerRet = 0x602065;
constexpr guest_ea kCxxHandlerCont = 0x602066;
constexpr guest_ea kCxxCallSite = 0x60202B;
constexpr guest_ea kCxxCallTarget = 0x602600;
constexpr guest_ea kCxxStateWrite = 0x602027;
constexpr guest_ea kCxxNodeLea = 0x60201A;
constexpr guest_ea kCxxFsWrite = 0x60201D;
constexpr guest_ea kCxxEspCapture = 0x602024;
constexpr guest_ea kCxxSavedFsPush = 0x602010;
constexpr guest_ea kCxxSavedRegPush = 0x602019;
constexpr std::int32_t kCxxNodeDisp = -0x10;
constexpr std::int32_t kCxxStateDisp = -0x8;
constexpr std::int32_t kCxxSavedEspDisp = -0x14;
constexpr guest_ea kCxxEpNodeRead = 0x602080;
constexpr guest_ea kCxxEpFsRestore = 0x602083;
constexpr guest_ea kCxxEpPop = 0x60208A;

void emit_cxx_code(SyntheticImage* img) {
    guest_ea cur = kCxxEntry;
    cur = img->put(cur, {0x55});          // push ebp
    cur = img->put(cur, {0x89, 0xE5});    // mov ebp, esp
    cur = img->put(cur, {0x6A, 0xFF});    // push -1
    cur = img->put_bytes(cur, push_imm32(kCxxRegisteredHandler));
    cur = img->put_bytes(cur, mov_eax_fs0());  // mov eax, fs:[0]
    cur = img->put_bytes(cur, push_reg(0));    // push eax (saved fs chain)
    cur = img->put(cur, {0x83, 0xEC, 0x40});   // sub esp, 0x40
    cur = img->put_bytes(cur, mov_eax_imm32(0x12345678));  // clobber eax
    cur = img->put_bytes(cur, push_reg(0));    // push eax (saved reg)
    cur = img->put_bytes(cur, lea_ebp_reg(0, static_cast<u8>(kCxxNodeDisp)));
    cur = img->put_bytes(cur, mov_fs0_reg(0));  // mov fs:[0], eax
    cur = img->put_bytes(cur, mov_mem32_reg(static_cast<u8>(kCxxSavedEspDisp),
                                            4));  // mov [ebp-0x14], esp
    cur = img->put_bytes(
        cur, mov_mem8_imm8(static_cast<u8>(kCxxStateDisp), 1));
    cur = img->put_bytes(cur, call_rel32(cur, kCxxCallTarget));
    // Fill the body up to the first window end.
    while (cur < 0x602050) {
        cur = img->put(cur, {0x90});
    }
    // Gap [0x602050, 0x602070) contains the handler; fill then overwrite.
    img->put_nops(0x602050, 0x20);
    guest_ea h = kCxxHandler;
    h = img->put_bytes(h, mov_eax_imm32(0x12345678));
    h = img->put(h, {0xC3});  // handler ret
    CHECK(h == kCxxHandlerRet + 1);
    img->put_nops(0x602070, 0x10);
    cur = kCxxEpNodeRead;
    cur = img->put_bytes(cur, mov_reg_mem32(1, static_cast<u8>(kCxxNodeDisp)));
    cur = img->put_bytes(cur, mov_fs0_reg(1));  // mov fs:[0], ecx
    cur = img->put_bytes(cur, pop_reg(1));      // pop ecx
    cur = img->put(cur, {0xC3});                // ret
    CHECK(cur == kCxxEntry + 0x8C);
}

std::vector<eh::EhPlanCodeWindow> cxx_windows() {
    return {{kCxxEntry, 0x602050}, {0x602070, 0x60208C}};
}

eh::EhFunctionPlan make_cxx_plan() {
    eh::EhFunctionPlan plan;
    plan.owner_candidate_anchor_ea = kCxxAnchor;
    plan.owner_resolved = true;
    plan.funcinfo_ea = kCxxFi;
    plan.funcinfo_record_found = true;
    plan.funcinfo_parsed = true;
    plan.role = eh::EhPlanFunctionRole::CxxTryCatch;
    plan.registration_kind = eh::EhPatternKind::CppEhStandardPrologue;
    plan.registered_handler_ea = kCxxRegisteredHandler;
    plan.handler_stub_ea = kCxxHandlerStub;

    eh::EhTryPlan try_plan;
    try_plan.index = 0;
    try_plan.try_low = 0;
    try_plan.try_high = 1;
    try_plan.catch_high = 2;
    eh::EhHandlerPlan handler;
    handler.handler_type_ea = kCxxFi + 0x100;
    handler.address_of_handler_ea = kCxxHandler;
    try_plan.handlers.push_back(handler);
    plan.tries.push_back(try_plan);

    eh::FuncletPlan action;
    action.ea = kCxxAction;
    action.owner_candidate_anchor_ea = kCxxAnchor;
    action.kind = eh::FuncletKind::UnwindAction;
    plan.funclets.push_back(action);

    eh::FuncletPlan handler_funclet;
    handler_funclet.ea = kCxxHandler;
    handler_funclet.owner_candidate_anchor_ea = kCxxAnchor;
    handler_funclet.kind = eh::FuncletKind::Handler;
    handler_funclet.exit_kind = eh::FuncletExit::Continuation;
    handler_funclet.exit_analyzed = true;
    handler_funclet.continuation_ea = kCxxHandlerCont;
    handler_funclet.ret_ea = kCxxHandlerRet;
    plan.funclets.push_back(handler_funclet);

    plan.state_slot_analyzed = true;
    plan.state_slot_known = true;
    plan.state_slot_ebp_disp = kCxxStateDisp;
    plan.state_slot_lea_ea = kCxxNodeLea;
    plan.state_slot_fs_write_ea = kCxxFsWrite;
    plan.state_writes_analyzed = true;
    eh::StateWrite write;
    write.ea = kCxxStateWrite;
    write.width = 1;
    write.value_known = true;
    write.value = 1;
    write.kind = eh::StateWriteKind::Store;
    plan.state_writes.push_back(write);
    return plan;
}

void add_cxx_recognition(eh::EhRecognitionManifest* recognition) {
    add_standard_candidate(recognition, kCxxAnchor, kCxxFsWrite,
                           kCxxRegisteredHandler);
    recognition->fs0_accesses.push_back(
        make_fs0_access(kCxxAnchor + 7, eh::EhFsAccessKind::Read));
    recognition->fs0_accesses.push_back(
        make_fs0_access(kCxxFsWrite, eh::EhFsAccessKind::Write));
    recognition->fs0_accesses.push_back(
        make_fs0_access(kCxxEpFsRestore, eh::EhFsAccessKind::Write));
}

// ---------------------------------------------------------------------------
// Synthetic SEH4 prolog4/epilog4 fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kSeh4Entry = 0x603000;
constexpr guest_ea kSeh4ScopeTable = 0x603500;
constexpr u32 kSeh4FrameSize = 0x58;
constexpr guest_ea kSeh4PrologHelper = 0x604000;
constexpr guest_ea kSeh4EpilogHelper = 0x604020;
constexpr guest_ea kSeh4SharedHandler = 0x603900;
constexpr guest_ea kSeh4Filter = 0x603050;
constexpr guest_ea kSeh4Handler = 0x603060;
constexpr guest_ea kSeh4CleanupHandler = 0x603070;
constexpr guest_ea kSeh4EpCall = 0x603090;

void emit_seh4_code(SyntheticImage* img) {
    guest_ea cur = kSeh4Entry;
    cur = img->put_bytes(cur, push_imm32(kSeh4FrameSize));  // push 0x58
    cur = img->put_bytes(cur, push_imm32(kSeh4ScopeTable));
    cur = img->put_bytes(cur, call_rel32(cur, kSeh4PrologHelper));
    CHECK(cur == kSeh4Entry + 15);
    while (cur < 0x603050) {
        cur = img->put(cur, {0x90});
    }
    img->put_nops(0x603050, 0x30);  // gap: filter/handler/cleanup EAs
    img->put_nops(0x603080, 0x10);
    cur = kSeh4EpCall;
    cur = img->put_bytes(cur, call_rel32(cur, kSeh4EpilogHelper));
    cur = img->put(cur, {0xC3});  // ret
    while (cur < 0x6030A0) {
        cur = img->put(cur, {0x90});
    }
}

std::vector<eh::EhPlanCodeWindow> seh4_windows() {
    return {{kSeh4Entry, 0x603050}, {0x603080, 0x6030A0}};
}

eh::Seh4FramePlan make_seh4_plan() {
    eh::Seh4FramePlan plan;
    plan.frame_anchor_ea = kSeh4Entry;
    plan.frame_kind = eh::Seh4ScopeFrameKind::PrologueHelper;
    plan.scope_table_ea = kSeh4ScopeTable;
    plan.has_table = true;
    plan.shared_handler_ea = kSeh4SharedHandler;
    plan.has_prolog_helper = true;
    plan.prolog_helper_ea = kSeh4PrologHelper;
    plan.frame_status = eh::Seh4ScopeStatus::Parsed;
    plan.table_found = true;

    eh::Seh4ScopePlan filtered;
    filtered.index = 0;
    filtered.record_ea = kSeh4ScopeTable + 0x10;
    filtered.enclosing_level = -2;
    filtered.enclosing_terminal = true;
    filtered.filter_ea = kSeh4Filter;
    filtered.handler_ea = kSeh4Handler;
    filtered.filter_present = true;
    filtered.kind = eh::Seh4ScopeKind::Filtered;
    plan.scopes.push_back(filtered);

    eh::Seh4ScopePlan cleanup;
    cleanup.index = 1;
    cleanup.record_ea = kSeh4ScopeTable + 0x18;
    cleanup.enclosing_level = -2;
    cleanup.enclosing_terminal = true;
    cleanup.filter_ea = 0;
    cleanup.handler_ea = kSeh4CleanupHandler;
    cleanup.filter_present = false;
    cleanup.kind = eh::Seh4ScopeKind::Cleanup;
    plan.scopes.push_back(cleanup);
    return plan;
}

void add_seh4_recognition(eh::EhRecognitionManifest* recognition) {
    add_seh4_prolog4_candidate(recognition, kSeh4Entry, kSeh4FrameSize,
                               kSeh4ScopeTable, kSeh4PrologHelper,
                               kSeh4SharedHandler);
    eh::EhHelperFact prolog_helper;
    prolog_helper.ea = kSeh4PrologHelper;
    prolog_helper.returns = true;
    prolog_helper.has_fs0_read = true;
    prolog_helper.has_fs0_write = true;
    recognition->fs_helpers.push_back(prolog_helper);

    eh::EhHelperFact epilog_helper;
    epilog_helper.ea = kSeh4EpilogHelper;
    epilog_helper.returns = true;
    epilog_helper.has_fs0_read = false;
    epilog_helper.has_fs0_write = true;
    recognition->fs_helpers.push_back(epilog_helper);
}

// ---------------------------------------------------------------------------
// Build helper + serialization for idempotence/immutability checks.
// ---------------------------------------------------------------------------

struct EmitOutcome {
    bool ok = false;
    std::string error = "unset";
    eh::EhEmitManifest manifest;
};

EmitOutcome build_emit(const loader::PeImage& image,
                       const eh::EhPlanManifest& plans,
                       const eh::EhEmitInputs& inputs) {
    EmitOutcome outcome;
    outcome.error = "unset";
    outcome.ok = eh::build_eh_emit_manifest(image, plans, inputs,
                                            &outcome.manifest, &outcome.error);
    return outcome;
}

bool has_diagnostic_prefix(const std::vector<std::string>& diagnostics,
                           const std::string& prefix) {
    for (const std::string& diagnostic : diagnostics) {
        if (diagnostic.rfind(prefix, 0) == 0) {
            return true;
        }
    }
    return false;
}

// Every plan's diagnostics must be in strict lexicographic order with no
// adjacent duplicates (design §2.6: sorted and deduplicated).
bool diagnostics_sorted_unique(const std::vector<std::string>& diagnostics) {
    for (std::size_t i = 1; i < diagnostics.size(); ++i) {
        if (!(diagnostics[i - 1] < diagnostics[i])) {
            return false;
        }
    }
    return true;
}

const eh::EhEmitPlan* find_emit_function(const eh::EhEmitManifest& manifest,
                                         guest_ea anchor) {
    for (const eh::EhEmitPlan& plan : manifest.functions) {
        if (plan.owner_candidate_anchor_ea == anchor) {
            return &plan;
        }
    }
    return nullptr;
}

const eh::Seh4EmitPlan* find_emit_seh4(const eh::EhEmitManifest& manifest,
                                       guest_ea anchor) {
    for (const eh::Seh4EmitPlan& plan : manifest.seh4_frames) {
        if (plan.frame_anchor_ea == anchor) {
            return &plan;
        }
    }
    return nullptr;
}

const eh::EhEmitSite* find_site(const std::vector<eh::EhEmitSite>& sites,
                                guest_ea ea) {
    for (const eh::EhEmitSite& site : sites) {
        if (site.ea == ea) {
            return &site;
        }
    }
    return nullptr;
}

const eh::EhEmitSlot* find_slot(const std::vector<eh::EhEmitSlot>& slots,
                                eh::EhEmitSlot::Kind kind) {
    for (const eh::EhEmitSlot& slot : slots) {
        if (slot.kind == kind) {
            return &slot;
        }
    }
    return nullptr;
}

const eh::EhEmitFunclet* find_emit_funclet(const eh::EhEmitPlan& plan,
                                           eh::FuncletKind kind,
                                           guest_ea ea) {
    for (const eh::EhEmitFunclet& funclet : plan.funclets) {
        if (funclet.kind == kind && funclet.ea == ea) {
            return &funclet;
        }
    }
    return nullptr;
}

std::string serialize_plans(const eh::EhPlanManifest& manifest) {
    std::ostringstream os;
    os << "F=" << manifest.functions.size() << "\n";
    for (const eh::EhFunctionPlan& f : manifest.functions) {
        os << "f " << f.owner_candidate_anchor_ea << " " << f.owner_resolved
           << " " << f.funcinfo_ea << " " << f.funcinfo_record_found << " "
           << f.funcinfo_parsed << " " << static_cast<int>(f.role) << " "
           << static_cast<int>(f.registration_kind) << " "
           << f.registered_handler_ea << " " << f.handler_stub_ea << "\n";
        os << "u" << f.unwind.size() << " t" << f.tries.size() << "\n";
        for (const eh::EhTryPlan& t : f.tries) {
            os << "try " << t.index << " " << t.try_low << " " << t.try_high
               << " " << t.catch_high;
            for (const eh::EhHandlerPlan& h : t.handlers) {
                os << " h" << h.handler_type_ea << ","
                   << h.address_of_handler_ea << "," << h.catch_all;
            }
            os << "\n";
        }
        os << "c" << f.funclets.size();
        for (const eh::FuncletPlan& c : f.funclets) {
            os << " (" << static_cast<int>(c.kind) << "," << c.ea << ","
               << c.owner_candidate_anchor_ea << "," << static_cast<int>(c.exit_kind)
               << "," << c.exit_analyzed << "," << c.ret_ea << ","
               << c.continuation_ea << ")";
        }
        os << "\n";
        os << "d" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
        os << "slot " << f.state_slot_analyzed << " " << f.state_slot_known
           << " " << f.state_slot_ebp_disp << " " << f.state_slot_lea_ea
           << " " << f.state_slot_fs_write_ea << " "
           << f.state_writes_analyzed << "\n";
        os << "sw" << f.state_writes.size();
        for (const eh::StateWrite& w : f.state_writes) {
            os << " (" << w.ea << "," << static_cast<int>(w.width) << ","
               << w.value_known << "," << w.value << ","
               << static_cast<int>(w.kind) << ")";
        }
        os << "\n";
        os << "so" << f.state_observations.size() << "\n";
        os << "cd" << f.code_diagnostics.size() << "\n";
    }
    os << "S=" << manifest.seh4_frames.size() << "\n";
    for (const eh::Seh4FramePlan& s : manifest.seh4_frames) {
        os << "s " << s.frame_anchor_ea << " "
           << static_cast<int>(s.frame_kind) << " " << s.scope_table_ea << " "
           << s.has_table << " " << s.shared_handler_ea << " "
           << s.has_prolog_helper << " " << s.prolog_helper_ea << "\n";
        os << "sc" << s.scopes.size();
        for (const eh::Seh4ScopePlan& r : s.scopes) {
            os << " (" << r.index << "," << r.record_ea << ","
               << r.enclosing_level << "," << r.enclosing_terminal << ","
               << r.filter_ea << "," << r.handler_ea << "," << r.filter_present
               << "," << static_cast<int>(r.kind) << ")";
        }
        os << "\n";
        os << "d" << s.diagnostics.size();
        for (const std::string& d : s.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    return os.str();
}

std::string serialize_emit(const eh::EhEmitManifest& manifest) {
    std::ostringstream os;
    os << "F=" << manifest.functions.size() << "\n";
    for (const eh::EhEmitPlan& f : manifest.functions) {
        os << "f " << f.owner_candidate_anchor_ea << " " << f.funcinfo_ea
           << " " << static_cast<int>(f.registration_kind) << " "
           << static_cast<int>(f.role) << " " << f.entry_bound << " "
           << f.function_entry_ea << " " << f.complete << " "
           << f.has_epilogue << " " << f.epilogue_ea << " "
           << f.epilogue_helper_ea << " " << f.state_slot_known << " "
           << f.state_slot_ebp_disp << " " << f.registered_handler_ea << " "
           << f.handler_stub_ea << " " << f.handler_stub_not_generated << " "
           << f.handler_stub_terminate_if_entry << "\n";
        os << "s" << f.sites.size();
        for (const eh::EhEmitSite& site : f.sites) {
            os << " (" << site.ea << "," << static_cast<int>(site.kind) << ","
               << static_cast<int>(site.action) << ")";
        }
        os << "\n";
        os << "sl" << f.slots.size();
        for (const eh::EhEmitSlot& slot : f.slots) {
            os << " (" << slot.ebp_disp << ","
               << static_cast<int>(slot.kind) << ","
               << static_cast<int>(slot.action) << ")";
        }
        os << "\n";
        os << "c" << f.funclets.size();
        for (const eh::EhEmitFunclet& c : f.funclets) {
            os << " (" << c.ea << "," << static_cast<int>(c.kind) << ","
               << static_cast<int>(c.exit_kind) << "," << c.ret_ea << ","
               << c.continuation_ea << "," << c.omit_in_owner << ","
               << c.terminate_if_entry << ")";
        }
        os << "\n";
        os << "d" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    os << "S=" << manifest.seh4_frames.size() << "\n";
    for (const eh::Seh4EmitPlan& s : manifest.seh4_frames) {
        os << "s " << s.frame_anchor_ea << " "
           << static_cast<int>(s.frame_kind) << " " << s.scope_table_ea << " "
           << s.shared_handler_ea << " " << s.prolog_helper_ea << " "
           << s.entry_bound << " " << s.function_entry_ea << " "
           << s.complete << " " << s.frame_size_known << " " << s.frame_size
           << " " << s.drop_scope_table << " "
           << s.shared_handler_terminate_if_entry << " " << s.has_epilogue
           << " " << s.epilogue_ea << " " << s.epilogue_helper_ea << "\n";
        os << "sites" << s.sites.size();
        for (const eh::EhEmitSite& site : s.sites) {
            os << " (" << site.ea << "," << static_cast<int>(site.kind) << ","
               << static_cast<int>(site.action) << ")";
        }
        os << "\n";
        os << "sc" << s.scopes.size();
        for (const eh::Seh4EmitScope& r : s.scopes) {
            os << " (" << r.index << "," << r.record_ea << ","
               << static_cast<int>(r.kind) << "," << r.filter_ea << ","
               << r.handler_ea << "," << static_cast<int>(r.disposition) << ")";
        }
        os << "\n";
        os << "d" << s.diagnostics.size();
        for (const std::string& d : s.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    return os.str();
}

std::string serialize_recognition(const eh::EhRecognitionManifest& manifest) {
    std::ostringstream os;
    os << "C=" << manifest.candidates.size() << "\n";
    for (const eh::EhCandidate& c : manifest.candidates) {
        os << "c " << c.ea << " " << static_cast<int>(c.kind) << " "
           << static_cast<int>(c.status) << " " << c.has_handler_ea << " "
           << c.handler_ea << " " << c.has_scope_table_ea << " "
           << c.scope_table_ea << " " << c.has_transfer_target << " "
           << c.transfer_target_ea << " ev" << c.evidence.size();
        for (const eh::EhInstructionEvidence& ev : c.evidence) {
            os << " (" << ev.ea << "," << ev.role << "," << int(ev.length) << ")";
        }
        os << "\n";
    }
    os << "fs0=" << manifest.fs0_accesses.size() << "\n";
    for (const eh::EhFs0Access& a : manifest.fs0_accesses) {
        os << "a " << a.insn.ea << " " << static_cast<int>(a.kind) << "\n";
    }
    os << "h=" << manifest.fs_helpers.size() << "\n";
    for (const eh::EhHelperFact& h : manifest.fs_helpers) {
        os << "h " << h.ea << " " << h.returns << " " << h.has_fs0_read << " "
           << h.has_fs0_write << "\n";
    }
    return os.str();
}

const eh::EhFunctionPlan* find_input_function(const eh::EhPlanManifest& plans,
                                              guest_ea anchor) {
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        if (plan.owner_candidate_anchor_ea == anchor) {
            return &plan;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Synthetic positive cases.
// ---------------------------------------------------------------------------

void test_cxx_positive() {
    SyntheticImage img;
    emit_cxx_code(&img);
    eh::EhPlanManifest plans;
    plans.functions.push_back(make_cxx_plan());
    eh::EhRecognitionManifest recognition;
    add_cxx_recognition(&recognition);
    std::vector<eh::EhPlanCodeWindow> windows = cxx_windows();

    eh::EhEmitOwnerInput owner;
    owner.owner_candidate_anchor_ea = kCxxAnchor;
    owner.function_entry_ea = kCxxEntry;
    owner.normal_windows =
        std::span<const eh::EhPlanCodeWindow>(windows.data(), windows.size());
    eh::EhEmitInputs inputs;
    inputs.recognition = &recognition;
    inputs.cxx_inputs =
        std::span<const eh::EhEmitOwnerInput>(&owner, 1);

    const std::string plans_before = serialize_plans(plans);
    const std::string recognition_before = serialize_recognition(recognition);
    const std::vector<u8> image_before = img.image.bytes;
    const std::vector<eh::EhPlanCodeWindow> windows_before = windows;

    EmitOutcome first = build_emit(img.image, plans, inputs);
    CHECK(first.ok);
    CHECK(first.error.empty());
    CHECK(first.manifest.functions.size() == 1);
    CHECK(first.manifest.seh4_frames.empty());
    const eh::EhEmitPlan* emit = find_emit_function(first.manifest, kCxxAnchor);
    CHECK(emit != nullptr);
    if (emit != nullptr) {
        CHECK(emit->funcinfo_ea == kCxxFi);
        CHECK(emit->entry_bound);
        CHECK(emit->function_entry_ea == kCxxEntry);
        CHECK(emit->complete);
        CHECK(emit->diagnostics.empty());
        CHECK(emit->has_epilogue);
        CHECK(emit->epilogue_ea == kCxxEpFsRestore);
        CHECK(emit->epilogue_helper_ea == 0);
        CHECK(emit->state_slot_known);
        CHECK(emit->state_slot_ebp_disp == kCxxStateDisp);
        CHECK(emit->registered_handler_ea == kCxxRegisteredHandler);
        CHECK(emit->handler_stub_ea == kCxxHandlerStub);
        CHECK(emit->handler_stub_not_generated);
        CHECK(emit->handler_stub_terminate_if_entry);

        const auto check_site = [&emit](guest_ea ea, eh::EhEmitSiteKind kind,
                                        eh::EhEmitAction action) {
            const eh::EhEmitSite* site = find_site(emit->sites, ea);
            CHECK(site != nullptr);
            if (site != nullptr) {
                CHECK(site->kind == kind);
                CHECK(site->action == action);
            }
        };
        check_site(kCxxAnchor, eh::EhEmitSiteKind::ProloguePushMinusOne,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxAnchor + 2, eh::EhEmitSiteKind::ProloguePushHandler,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxAnchor + 7, eh::EhEmitSiteKind::PrologueFs0Read,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxSavedFsPush,
                   eh::EhEmitSiteKind::ProloguePushSavedFsChain,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxSavedRegPush,
                   eh::EhEmitSiteKind::PrologueSavedRegPush,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxNodeLea, eh::EhEmitSiteKind::PrologueNodeLea,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxFsWrite, eh::EhEmitSiteKind::PrologueFs0Write,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxEspCapture, eh::EhEmitSiteKind::PrologueEspCapture,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxEpNodeRead, eh::EhEmitSiteKind::EpilogueNodeRead,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxEpFsRestore, eh::EhEmitSiteKind::EpilogueFs0Restore,
                   eh::EhEmitAction::DropStructure);
        check_site(kCxxEpPop, eh::EhEmitSiteKind::EpilogueSavedRegPop,
                   eh::EhEmitAction::DropStructure);
        CHECK(emit->sites.size() == 11);
        CHECK(find_site(emit->sites, kCxxStateWrite) == nullptr);

        const eh::EhEmitSlot* state_slot =
            find_slot(emit->slots, eh::EhEmitSlot::Kind::StateSlot);
        CHECK(state_slot != nullptr);
        if (state_slot != nullptr) {
            CHECK(state_slot->ebp_disp == kCxxStateDisp);
            CHECK(state_slot->action == eh::EhEmitAction::KeepNormal);
        }
        const eh::EhEmitSlot* node_slot =
            find_slot(emit->slots, eh::EhEmitSlot::Kind::RegistrationNode);
        CHECK(node_slot != nullptr);
        if (node_slot != nullptr) {
            CHECK(node_slot->ebp_disp == kCxxNodeDisp);
            CHECK(node_slot->action == eh::EhEmitAction::DropStructure);
        }
        const eh::EhEmitSlot* esp_slot =
            find_slot(emit->slots, eh::EhEmitSlot::Kind::SavedEsp);
        CHECK(esp_slot != nullptr);
        if (esp_slot != nullptr) {
            CHECK(esp_slot->ebp_disp == kCxxSavedEspDisp);
            CHECK(esp_slot->action == eh::EhEmitAction::DropStructure);
        }
        CHECK(emit->slots.size() == 3);

        CHECK(emit->funclets.size() == 2);
        const eh::EhEmitFunclet* action =
            find_emit_funclet(*emit, eh::FuncletKind::UnwindAction, kCxxAction);
        CHECK(action != nullptr);
        if (action != nullptr) {
            CHECK(action->omit_in_owner);
            CHECK(action->terminate_if_entry);
            CHECK(action->exit_kind == eh::FuncletExit::Unknown);
        }
        const eh::EhEmitFunclet* handler =
            find_emit_funclet(*emit, eh::FuncletKind::Handler, kCxxHandler);
        CHECK(handler != nullptr);
        if (handler != nullptr) {
            CHECK(handler->omit_in_owner);
            CHECK(handler->terminate_if_entry);
            CHECK(handler->exit_kind == eh::FuncletExit::Continuation);
            CHECK(handler->ret_ea == kCxxHandlerRet);
            CHECK(handler->continuation_ea == kCxxHandlerCont);
        }
    }

    // Idempotence + input immutability.
    EmitOutcome second = build_emit(img.image, plans, inputs);
    CHECK(second.ok);
    CHECK(serialize_emit(first.manifest) == serialize_emit(second.manifest));
    CHECK(serialize_plans(plans) == plans_before);
    CHECK(serialize_recognition(recognition) == recognition_before);
    CHECK(img.image.bytes == image_before);
    bool windows_same = windows.size() == windows_before.size();
    for (std::size_t i = 0;
         windows_same && i < windows.size(); ++i) {
        windows_same = windows[i].begin == windows_before[i].begin &&
                       windows[i].end == windows_before[i].end;
    }
    CHECK(windows_same);
}

void test_seh4_positive() {
    SyntheticImage img;
    emit_seh4_code(&img);
    eh::EhPlanManifest plans;
    plans.seh4_frames.push_back(make_seh4_plan());
    eh::EhRecognitionManifest recognition;
    add_seh4_recognition(&recognition);
    std::vector<eh::EhPlanCodeWindow> windows = seh4_windows();

    eh::EhEmitSeh4Input input;
    input.frame_anchor_ea = kSeh4Entry;
    input.function_entry_ea = kSeh4Entry;
    input.normal_windows =
        std::span<const eh::EhPlanCodeWindow>(windows.data(), windows.size());
    eh::EhEmitInputs inputs;
    inputs.recognition = &recognition;
    inputs.seh4_inputs =
        std::span<const eh::EhEmitSeh4Input>(&input, 1);

    const std::string plans_before = serialize_plans(plans);
    const std::string recognition_before = serialize_recognition(recognition);
    const std::vector<u8> image_before = img.image.bytes;

    EmitOutcome first = build_emit(img.image, plans, inputs);
    CHECK(first.ok);
    CHECK(first.error.empty());
    CHECK(first.manifest.seh4_frames.size() == 1);
    CHECK(first.manifest.functions.empty());
    const eh::Seh4EmitPlan* emit =
        find_emit_seh4(first.manifest, kSeh4Entry);
    CHECK(emit != nullptr);
    if (emit != nullptr) {
        CHECK(emit->frame_kind == eh::Seh4ScopeFrameKind::PrologueHelper);
        CHECK(emit->scope_table_ea == kSeh4ScopeTable);
        CHECK(emit->shared_handler_ea == kSeh4SharedHandler);
        CHECK(emit->prolog_helper_ea == kSeh4PrologHelper);
        CHECK(emit->entry_bound);
        CHECK(emit->function_entry_ea == kSeh4Entry);
        CHECK(emit->complete);
        CHECK(emit->diagnostics.empty());
        CHECK(emit->frame_size_known);
        CHECK(emit->frame_size == kSeh4FrameSize);
        CHECK(emit->drop_scope_table);
        CHECK(emit->shared_handler_terminate_if_entry);
        CHECK(emit->has_epilogue);
        CHECK(emit->epilogue_ea == kSeh4EpCall);
        CHECK(emit->epilogue_helper_ea == kSeh4EpilogHelper);

        const eh::EhEmitSite* frame_size_site =
            find_site(emit->sites, kSeh4Entry);
        CHECK(frame_size_site != nullptr);
        if (frame_size_site != nullptr) {
            CHECK(frame_size_site->kind ==
                  eh::EhEmitSiteKind::PrologueFrameSizePush);
            CHECK(frame_size_site->action == eh::EhEmitAction::DropStructure);
        }
        const eh::EhEmitSite* table_site =
            find_site(emit->sites, kSeh4Entry + 5);
        CHECK(table_site != nullptr);
        if (table_site != nullptr) {
            CHECK(table_site->kind ==
                  eh::EhEmitSiteKind::PrologueScopeTablePush);
            CHECK(table_site->action == eh::EhEmitAction::DropStructure);
        }
        const eh::EhEmitSite* helper_site =
            find_site(emit->sites, kSeh4Entry + 10);
        CHECK(helper_site != nullptr);
        if (helper_site != nullptr) {
            CHECK(helper_site->kind ==
                  eh::EhEmitSiteKind::PrologueHelperCall);
            CHECK(helper_site->action == eh::EhEmitAction::ExpandFrame);
        }
        const eh::EhEmitSite* ep_site = find_site(emit->sites, kSeh4EpCall);
        CHECK(ep_site != nullptr);
        if (ep_site != nullptr) {
            CHECK(ep_site->kind == eh::EhEmitSiteKind::EpilogueHelperCall);
            CHECK(ep_site->action == eh::EhEmitAction::ExpandFrame);
        }
        CHECK(emit->sites.size() == 4);

        CHECK(emit->scopes.size() == 2);
        if (emit->scopes.size() == 2) {
            CHECK(emit->scopes[0].kind == eh::Seh4ScopeKind::Filtered);
            CHECK(emit->scopes[0].filter_ea == kSeh4Filter);
            CHECK(emit->scopes[0].handler_ea == kSeh4Handler);
            CHECK(emit->scopes[0].disposition ==
                  eh::EhEmitScopeDisposition::FilteredTerminate);
            CHECK(emit->scopes[1].kind == eh::Seh4ScopeKind::Cleanup);
            CHECK(emit->scopes[1].handler_ea == kSeh4CleanupHandler);
            CHECK(emit->scopes[1].disposition ==
                  eh::EhEmitScopeDisposition::CleanupCodeKeepIfNormalReachable);
        }
    }

    EmitOutcome second = build_emit(img.image, plans, inputs);
    CHECK(second.ok);
    CHECK(serialize_emit(first.manifest) == serialize_emit(second.manifest));
    CHECK(serialize_plans(plans) == plans_before);
    CHECK(serialize_recognition(recognition) == recognition_before);
    CHECK(img.image.bytes == image_before);
}

void test_families_coexist_and_entry_collision() {
    SyntheticImage img;
    emit_cxx_code(&img);
    emit_seh4_code(&img);
    eh::EhPlanManifest plans;
    plans.functions.push_back(make_cxx_plan());
    plans.seh4_frames.push_back(make_seh4_plan());
    eh::EhRecognitionManifest recognition;
    add_cxx_recognition(&recognition);
    add_seh4_recognition(&recognition);
    std::vector<eh::EhPlanCodeWindow> cxx_win = cxx_windows();
    std::vector<eh::EhPlanCodeWindow> seh4_win = seh4_windows();
    eh::EhEmitOwnerInput owner;
    owner.owner_candidate_anchor_ea = kCxxAnchor;
    owner.function_entry_ea = kCxxEntry;
    owner.normal_windows =
        std::span<const eh::EhPlanCodeWindow>(cxx_win.data(), cxx_win.size());
    eh::EhEmitSeh4Input seh4_in;
    seh4_in.frame_anchor_ea = kSeh4Entry;
    seh4_in.function_entry_ea = kSeh4Entry;
    seh4_in.normal_windows =
        std::span<const eh::EhPlanCodeWindow>(seh4_win.data(), seh4_win.size());
    eh::EhEmitOwnerInput owners[1] = {owner};
    eh::EhEmitSeh4Input frames[1] = {seh4_in};
    eh::EhEmitInputs inputs;
    inputs.recognition = &recognition;
    inputs.cxx_inputs = std::span<const eh::EhEmitOwnerInput>(owners, 1);
    inputs.seh4_inputs = std::span<const eh::EhEmitSeh4Input>(frames, 1);

    const std::string plans_before = serialize_plans(plans);
    EmitOutcome outcome = build_emit(img.image, plans, inputs);
    CHECK(outcome.ok);
    CHECK(outcome.error.empty());
    CHECK(outcome.manifest.functions.size() == 1);
    CHECK(outcome.manifest.seh4_frames.size() == 1);
    CHECK(outcome.manifest.functions[0].complete);
    CHECK(outcome.manifest.seh4_frames[0].complete);
    CHECK(serialize_plans(plans) == plans_before);

    // Same function entry bound to both families is a hard error.
    eh::EhEmitSeh4Input colliding = seh4_in;
    colliding.function_entry_ea = kCxxEntry;
    eh::EhEmitSeh4Input colliding_frames[1] = {colliding};
    eh::EhEmitInputs collision_inputs = inputs;
    collision_inputs.seh4_inputs =
        std::span<const eh::EhEmitSeh4Input>(colliding_frames, 1);
    EmitOutcome collision = build_emit(img.image, plans, collision_inputs);
    CHECK(!collision.ok);
    CHECK(!collision.error.empty());
    CHECK(collision.manifest.functions.empty());
    CHECK(collision.manifest.seh4_frames.empty());
}

// ---------------------------------------------------------------------------
// Per-plan incomplete cases (return true, complete=false + diagnostics).
// ---------------------------------------------------------------------------

struct CxxCase {
    SyntheticImage img;
    eh::EhPlanManifest plans;
    eh::EhRecognitionManifest recognition;
    std::vector<eh::EhPlanCodeWindow> windows;
    eh::EhEmitOwnerInput owner;
    eh::EhEmitInputs inputs;

    CxxCase() {
        emit_cxx_code(&img);
        plans.functions.push_back(make_cxx_plan());
        add_cxx_recognition(&recognition);
        windows = cxx_windows();
        owner.owner_candidate_anchor_ea = kCxxAnchor;
        owner.function_entry_ea = kCxxEntry;
        owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            windows.data(), windows.size());
        inputs.recognition = &recognition;
        inputs.cxx_inputs =
            std::span<const eh::EhEmitOwnerInput>(&owner, 1);
    }
};

struct Seh4Case {
    SyntheticImage img;
    eh::EhPlanManifest plans;
    eh::EhRecognitionManifest recognition;
    std::vector<eh::EhPlanCodeWindow> windows;
    eh::EhEmitSeh4Input input;
    eh::EhEmitInputs inputs;

    Seh4Case() {
        emit_seh4_code(&img);
        plans.seh4_frames.push_back(make_seh4_plan());
        add_seh4_recognition(&recognition);
        windows = seh4_windows();
        input.frame_anchor_ea = kSeh4Entry;
        input.function_entry_ea = kSeh4Entry;
        input.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            windows.data(), windows.size());
        inputs.recognition = &recognition;
        inputs.seh4_inputs =
            std::span<const eh::EhEmitSeh4Input>(&input, 1);
    }
};

void test_incomplete_cases() {
    // 1. Entry missing.
    {
        CxxCase c;
        c.owner.function_entry_ea = 0;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.error.empty());
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(!emit.entry_bound);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_entry_unbound"));
    }
    {
        CxxCase c;
        c.inputs.cxx_inputs = {};
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_entry_unbound"));
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_windows_missing"));
    }

    // 2. State slot unavailable.
    {
        CxxCase c;
        c.plans.functions[0].state_slot_analyzed = false;
        c.plans.functions[0].state_slot_known = false;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_state_slot_unavailable"));
    }

    // 3. Normal window contains handler/funclet EA -> hard error.
    {
        CxxCase c;
        c.windows = {{kCxxEntry, 0x60208C}};
        c.owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
        CHECK(out.manifest.functions.empty());
        CHECK(out.manifest.seh4_frames.empty());
    }

    // 4. Normal window contains an unclassified fs:[0] access.
    {
        CxxCase c;
        c.img.put_bytes(0x602070, mov_eax_fs0());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_unclassified_fs0_access"));
    }

    // 6. Unsupported prologue/frame kind.
    {
        CxxCase c;
        c.plans.functions[0].registration_kind =
            eh::EhPatternKind::CppEhPrologueHelperCall;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_unsupported_prologue_kind"));
    }
    {
        Seh4Case c;
        c.plans.seh4_frames[0].frame_kind = eh::Seh4ScopeFrameKind::Inline;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.seh4_frames.size() == 1);
        const eh::Seh4EmitPlan& emit = out.manifest.seh4_frames[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_unsupported_frame_kind"));
        CHECK(emit.scopes.size() == 2);
    }

    // SEH4 scope table mismatch.
    {
        Seh4Case c;
        c.plans.seh4_frames[0].scope_table_ea = kSeh4ScopeTable + 4;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(!out.manifest.seh4_frames[0].complete);
        CHECK(has_diagnostic_prefix(out.manifest.seh4_frames[0].diagnostics,
                                    "eh_emit_scope_table_mismatch"));
    }

    // Early incomplete returns (evidence missing) must still finish with
    // sorted/deduplicated diagnostics, not the role iteration order.
    {
        CxxCase c;
        auto& evidence = c.recognition.candidates[0].evidence;
        evidence.erase(
            std::remove_if(evidence.begin(), evidence.end(),
                           [](const eh::EhInstructionEvidence& ev) {
                               return ev.role == "push_minus_one" ||
                                      ev.role == "push_handler";
                           }),
            evidence.end());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(emit.diagnostics.size() == 2);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_recognition_evidence_missing"));
        CHECK(diagnostics_sorted_unique(emit.diagnostics));
    }
    {
        Seh4Case c;
        auto& evidence = c.recognition.candidates[0].evidence;
        evidence.erase(
            std::remove_if(evidence.begin(), evidence.end(),
                           [](const eh::EhInstructionEvidence& ev) {
                               return ev.role == "prologue_frame_size_push" ||
                                      ev.role == "scope_table_push" ||
                                      ev.role == "prologue_helper_call";
                           }),
            evidence.end());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.seh4_frames.size() == 1);
        const eh::Seh4EmitPlan& emit = out.manifest.seh4_frames[0];
        CHECK(!emit.complete);
        CHECK(emit.diagnostics.size() == 3);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_recognition_evidence_missing"));
        CHECK(diagnostics_sorted_unique(emit.diagnostics));
    }
}

// ---------------------------------------------------------------------------
// C++ epilogue shape cases.
// ---------------------------------------------------------------------------

void test_cxx_epilogue_cases() {
    // Epilogue unresolved (no window covers the restore).
    {
        CxxCase c;
        c.windows = {{kCxxEntry, 0x602050}};
        c.owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(!emit.has_epilogue);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_epilogue_unresolved"));
    }
    // Epilogue ambiguous (two fs:[0] writes in windows).
    {
        CxxCase c;
        c.img.put_bytes(0x602075, mov_fs0_reg(1));
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_epilogue_ambiguous"));
    }
    // No saved-reg push before lea, but a pop after fs restore -> unexpected.
    {
        CxxCase c;
        c.img.put(0x602019, {0x90});  // replace push eax with nop
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_unexpected_epilogue_pop"));
    }
    // Saved-reg push exists but the paired pop is gone.
    {
        CxxCase c;
        c.img.put(0x60208A, {0x90});  // replace pop ecx with nop
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_epilogue_saved_pop_missing"));
    }
    // Epilogue node read source register/disp mismatch.
    {
        CxxCase c;
        c.img.put_bytes(0x602080, mov_reg_mem32(2, static_cast<u8>(-0xC)));
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.functions.size() == 1);
        const eh::EhEmitPlan& emit = out.manifest.functions[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(
            emit.diagnostics, "eh_emit_epilogue_node_read_unresolved"));
    }
}

// ---------------------------------------------------------------------------
// Hard errors.
// ---------------------------------------------------------------------------

void test_hard_errors() {
    // Invalid windows and window contents.
    {
        CxxCase c;
        c.windows = {{0x602020, 0x602020}};
        c.owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
        CHECK(out.manifest.functions.empty());
    }
    {
        CxxCase c;
        c.windows = {{0x609000, 0x609010}};  // .rdata, not executable
        c.owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    {
        CxxCase c;
        c.windows = {{0x602030, 0x602050}};  // body only, prologue outside
        c.owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
        CHECK(out.manifest.functions.empty());
    }
    {
        CxxCase c;
        c.plans.functions[0].state_writes.push_back(
            eh::StateWrite{kCxxAnchor + 7, 4, false, 0,
                           eh::StateWriteKind::Store});
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    {
        CxxCase c;
        c.owner.owner_candidate_anchor_ea = kCxxAnchor + 4;
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    // Null out.
    {
        CxxCase c;
        std::string error = "x";
        CHECK(!eh::build_eh_emit_manifest(c.img.image, c.plans, c.inputs,
                                          nullptr, &error));
        CHECK(!error.empty());
    }
    // Duplicate plan anchor.
    {
        CxxCase c;
        c.plans.functions.push_back(make_cxx_plan());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    // Duplicate input anchor.
    {
        CxxCase c;
        eh::EhEmitOwnerInput two[2] = {c.owner, c.owner};
        c.inputs.cxx_inputs =
            std::span<const eh::EhEmitOwnerInput>(two, 2);
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    // Cross-family anchor passed to the wrong input vector.
    {
        SyntheticImage img;
        emit_cxx_code(&img);
        emit_seh4_code(&img);
        eh::EhPlanManifest plans;
        plans.functions.push_back(make_cxx_plan());
        plans.seh4_frames.push_back(make_seh4_plan());
        eh::EhRecognitionManifest recognition;
        add_cxx_recognition(&recognition);
        add_seh4_recognition(&recognition);
        std::vector<eh::EhPlanCodeWindow> cxx_win = cxx_windows();
        eh::EhEmitOwnerInput wrong;
        wrong.owner_candidate_anchor_ea = kSeh4Entry;
        wrong.function_entry_ea = 0;
        wrong.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            cxx_win.data(), cxx_win.size());
        eh::EhEmitOwnerInput owners[1] = {wrong};
        eh::EhEmitInputs inputs;
        inputs.recognition = &recognition;
        inputs.cxx_inputs =
            std::span<const eh::EhEmitOwnerInput>(owners, 1);
        EmitOutcome out = build_emit(img.image, plans, inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
    }
    // SEH4 filter/handler inside a normal window -> hard error.
    {
        Seh4Case c;
        c.windows = {{kSeh4Entry, 0x6030A0}};
        c.input.normal_windows = std::span<const eh::EhPlanCodeWindow>(
            c.windows.data(), c.windows.size());
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(!out.ok);
        CHECK(!out.error.empty());
        CHECK(out.manifest.seh4_frames.empty());
    }
    // SEH4 epilogue ambiguous.
    {
        Seh4Case c;
        c.img.put_bytes(0x603080, call_rel32(0x603080, kSeh4EpilogHelper));
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.seh4_frames.size() == 1);
        const eh::Seh4EmitPlan& emit = out.manifest.seh4_frames[0];
        CHECK(!emit.complete);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_epilogue_ambiguous"));
    }
    // SEH4 epilogue unresolved.
    {
        Seh4Case c;
        c.img.put(0x603090, {0x90});  // remove epilogue helper call
        c.img.put(0x603091, {0x90});
        c.img.put(0x603092, {0x90});
        c.img.put(0x603093, {0x90});
        c.img.put(0x603094, {0x90});
        EmitOutcome out = build_emit(c.img.image, c.plans, c.inputs);
        CHECK(out.ok);
        CHECK(out.manifest.seh4_frames.size() == 1);
        const eh::Seh4EmitPlan& emit = out.manifest.seh4_frames[0];
        CHECK(!emit.complete);
        CHECK(!emit.has_epilogue);
        CHECK(has_diagnostic_prefix(emit.diagnostics,
                                    "eh_emit_epilogue_unresolved"));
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

    // Probe-only normal-range recovery; 06 product code never includes extent.
    constexpr guest_ea kWinMainEntry = 0x4BA890;
    constexpr guest_ea kTmainEntry = 0x4EDA71;
    constexpr guest_ea kWinMainAnchor = 0x4BA893;
    constexpr guest_ea kWinMainFuncInfo = 0x54AB0C;
    constexpr guest_ea kTmainScopeTable = 0x54C858;
    constexpr guest_ea kWinMainHandler = 0x4BB564;
    constexpr guest_ea kWinMainHandlerRet = 0x4BB57B;
    constexpr guest_ea kWinMainContinuation = 0x4BB57C;
    constexpr guest_ea kWinMainStateWrite = 0x4BB51C;
    constexpr guest_ea kWinMainCallSite = 0x4BB517;
    constexpr guest_ea kTmainFilter = 0x4EDBA0;
    constexpr guest_ea kTmainHandler = 0x4EDBB4;
    constexpr guest_ea kTmainEpCall = 0x4EDBD8;
    constexpr guest_ea kTmainEpHelper = 0x4F1275;
    constexpr guest_ea kTmainSharedHandler = 0x4F1290;
    constexpr guest_ea kTmainPrologHelper = 0x4F1230;
    constexpr age::engine::ModuleId kProbeModule = 7;

    const guest_ea entry_ea = image.image_base + image.entry_rva;
    const std::vector<codegen::FunctionExtentWindow> no_non_normal;

    codegen::FunctionExtent win_extent;
    {
        codegen::FunctionExtentInputs extent_inputs;
        const std::vector<guest_ea> others = {entry_ea, kTmainEntry};
        extent_inputs.other_function_entries =
            std::span<const guest_ea>(others.data(), others.size());
        extent_inputs.non_normal_windows = no_non_normal;
        std::string extent_error;
        if (!codegen::recover_function_extent(image, kProbeModule,
                                              kWinMainEntry, extent_inputs,
                                              &win_extent, &extent_error)) {
            std::fprintf(stderr, "FAIL: WinMain extent recovery: %s\n",
                         extent_error.c_str());
            ++g_failures;
            return;
        }
    }
    codegen::FunctionExtent tmain_extent;
    {
        codegen::FunctionExtentInputs extent_inputs;
        const std::vector<guest_ea> others = {entry_ea, kWinMainEntry};
        extent_inputs.other_function_entries =
            std::span<const guest_ea>(others.data(), others.size());
        extent_inputs.non_normal_windows = no_non_normal;
        std::string extent_error;
        if (!codegen::recover_function_extent(image, kProbeModule, kTmainEntry,
                                              extent_inputs, &tmain_extent,
                                              &extent_error)) {
            std::fprintf(stderr, "FAIL: tmain extent recovery: %s\n",
                         extent_error.c_str());
            ++g_failures;
            return;
        }
    }
    std::vector<eh::EhPlanCodeWindow> win_windows;
    for (const age::engine::abi::CodeRange& range : win_extent.normal_ranges) {
        win_windows.push_back({range.begin, range.end});
    }
    std::vector<eh::EhPlanCodeWindow> tmain_windows;
    for (const age::engine::abi::CodeRange& range :
         tmain_extent.normal_ranges) {
        tmain_windows.push_back({range.begin, range.end});
    }

    const std::vector<eh::StateObservation> observations = {
        {kWinMainCallSite, true, 0, eh::StateObservationSource::CallerInput},
    };
    eh::EhOwnerCodeInput owner;
    owner.owner_candidate_anchor_ea = kWinMainAnchor;
    owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
        win_windows.data(), win_windows.size());
    eh::EhStateInput state;
    state.owner_candidate_anchor_ea = kWinMainAnchor;
    state.observations = std::span<const eh::StateObservation>(
        observations.data(), observations.size());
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

    eh::EhEmitOwnerInput emit_owner;
    emit_owner.owner_candidate_anchor_ea = kWinMainAnchor;
    emit_owner.function_entry_ea = kWinMainEntry;
    emit_owner.normal_windows = std::span<const eh::EhPlanCodeWindow>(
        win_windows.data(), win_windows.size());
    eh::EhEmitSeh4Input emit_seh4;
    emit_seh4.frame_anchor_ea = kTmainEntry;
    emit_seh4.function_entry_ea = kTmainEntry;
    emit_seh4.normal_windows = std::span<const eh::EhPlanCodeWindow>(
        tmain_windows.data(), tmain_windows.size());
    eh::EhEmitInputs emit_inputs;
    emit_inputs.recognition = &recognition;
    emit_inputs.cxx_inputs =
        std::span<const eh::EhEmitOwnerInput>(&emit_owner, 1);
    emit_inputs.seh4_inputs =
        std::span<const eh::EhEmitSeh4Input>(&emit_seh4, 1);
    eh::EhEmitManifest manifest;
    error = "x";
    if (!eh::build_eh_emit_manifest(image, plans, emit_inputs, &manifest,
                                    &error)) {
        std::fprintf(stderr, "FAIL: build_eh_emit_manifest failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    CHECK(error.empty());
    CHECK(manifest.functions.size() == plans.functions.size());
    CHECK(manifest.seh4_frames.size() == plans.seh4_frames.size());

    // --- WinMain (C++ standard EH) ---
    const eh::EhFunctionPlan* winmain_in =
        find_input_function(plans, kWinMainAnchor);
    CHECK(winmain_in != nullptr);
    const eh::EhEmitPlan* winmain =
        find_emit_function(manifest, kWinMainAnchor);
    CHECK(winmain != nullptr);
    if (winmain != nullptr && winmain_in != nullptr) {
        CHECK(winmain->funcinfo_ea == kWinMainFuncInfo);
        CHECK(winmain->registration_kind ==
              eh::EhPatternKind::CppEhStandardPrologue);
        CHECK(winmain->entry_bound);
        CHECK(winmain->function_entry_ea == kWinMainEntry);
        CHECK(winmain->complete);
        CHECK(winmain->diagnostics.empty());
        CHECK(winmain->state_slot_known);
        CHECK(winmain->state_slot_ebp_disp == -4);
        CHECK(winmain->has_epilogue);
        CHECK(winmain->epilogue_ea == 0x4BB5FB);
        CHECK(winmain->epilogue_helper_ea == 0);
        CHECK(winmain->registered_handler_ea ==
              winmain_in->registered_handler_ea);
        CHECK(winmain->handler_stub_ea == winmain_in->handler_stub_ea);
        CHECK(winmain->handler_stub_not_generated);
        CHECK(winmain->handler_stub_terminate_if_entry);

        const struct ExpectedSite {
            guest_ea ea;
            eh::EhEmitSiteKind kind;
        } expected_sites[] = {
            {0x4BA893, eh::EhEmitSiteKind::ProloguePushMinusOne},
            {0x4BA895, eh::EhEmitSiteKind::ProloguePushHandler},
            {0x4BA89A, eh::EhEmitSiteKind::PrologueFs0Read},
            {0x4BA8A0, eh::EhEmitSiteKind::ProloguePushSavedFsChain},
            {0x4BA8B4, eh::EhEmitSiteKind::PrologueSavedRegPush},
            {0x4BA8B5, eh::EhEmitSiteKind::PrologueNodeLea},
            {0x4BA8B8, eh::EhEmitSiteKind::PrologueFs0Write},
            {0x4BA8BE, eh::EhEmitSiteKind::PrologueEspCapture},
            {0x4BB5F8, eh::EhEmitSiteKind::EpilogueNodeRead},
            {0x4BB5FB, eh::EhEmitSiteKind::EpilogueFs0Restore},
            {0x4BB602, eh::EhEmitSiteKind::EpilogueSavedRegPop},
        };
        for (const ExpectedSite& expected : expected_sites) {
            const eh::EhEmitSite* site =
                find_site(winmain->sites, expected.ea);
            CHECK(site != nullptr);
            if (site != nullptr) {
                CHECK(site->kind == expected.kind);
                CHECK(site->action == eh::EhEmitAction::DropStructure);
            }
        }
        CHECK(find_site(winmain->sites, kWinMainStateWrite) == nullptr);
        for (const eh::StateWrite& write : winmain_in->state_writes) {
            CHECK(find_site(winmain->sites, write.ea) == nullptr);
        }

        const eh::EhEmitSlot* state_slot =
            find_slot(winmain->slots, eh::EhEmitSlot::Kind::StateSlot);
        CHECK(state_slot != nullptr);
        if (state_slot != nullptr) {
            CHECK(state_slot->ebp_disp == -4);
            CHECK(state_slot->action == eh::EhEmitAction::KeepNormal);
        }
        const eh::EhEmitSlot* node_slot =
            find_slot(winmain->slots, eh::EhEmitSlot::Kind::RegistrationNode);
        CHECK(node_slot != nullptr);
        if (node_slot != nullptr) {
            CHECK(node_slot->ebp_disp == -0xC);
            CHECK(node_slot->action == eh::EhEmitAction::DropStructure);
        }
        const eh::EhEmitSlot* esp_slot =
            find_slot(winmain->slots, eh::EhEmitSlot::Kind::SavedEsp);
        CHECK(esp_slot != nullptr);
        if (esp_slot != nullptr) {
            CHECK(esp_slot->ebp_disp == -0x10);
            CHECK(esp_slot->action == eh::EhEmitAction::DropStructure);
        }

        const eh::EhEmitFunclet* handler = find_emit_funclet(
            *winmain, eh::FuncletKind::Handler, kWinMainHandler);
        CHECK(handler != nullptr);
        if (handler != nullptr) {
            CHECK(handler->omit_in_owner);
            CHECK(handler->terminate_if_entry);
            CHECK(handler->exit_kind == eh::FuncletExit::Continuation);
            CHECK(handler->ret_ea == kWinMainHandlerRet);
            CHECK(handler->continuation_ea == kWinMainContinuation);
        }
        for (const eh::FuncletPlan& in_funclet : winmain_in->funclets) {
            const eh::EhEmitFunclet* out_funclet = find_emit_funclet(
                *winmain, in_funclet.kind, in_funclet.ea);
            CHECK(out_funclet != nullptr);
            if (out_funclet != nullptr) {
                CHECK(out_funclet->exit_kind == in_funclet.exit_kind);
                CHECK(out_funclet->ret_ea == in_funclet.ret_ea);
                CHECK(out_funclet->continuation_ea ==
                      in_funclet.continuation_ea);
                CHECK(out_funclet->omit_in_owner);
                CHECK(out_funclet->terminate_if_entry);
            }
        }
        for (guest_ea action_ea : {0x5198D0u, 0x5198DBu, 0x5198E9u,
                                   0x5198F7u}) {
            const eh::EhEmitFunclet* action = find_emit_funclet(
                *winmain, eh::FuncletKind::UnwindAction, action_ea);
            CHECK(action != nullptr);
            if (action != nullptr) {
                CHECK(action->omit_in_owner);
                CHECK(action->terminate_if_entry);
            }
        }
        CHECK(!ea_in_ranges(win_extent.normal_ranges, kWinMainHandler));
        CHECK(!ea_in_ranges(win_extent.normal_ranges, kWinMainHandlerRet));
        CHECK(!ea_in_ranges(win_extent.normal_ranges, kWinMainContinuation));
    }

    // --- tmain (SEH4 prolog4/epilog4) ---
    const eh::Seh4FramePlan* tmain_in = nullptr;
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        if (frame.frame_anchor_ea == kTmainEntry &&
            frame.scope_table_ea == kTmainScopeTable) {
            tmain_in = &frame;
            break;
        }
    }
    CHECK(tmain_in != nullptr);
    const eh::Seh4EmitPlan* tmain = find_emit_seh4(manifest, kTmainEntry);
    CHECK(tmain != nullptr);
    if (tmain != nullptr && tmain_in != nullptr) {
        CHECK(tmain->frame_kind == eh::Seh4ScopeFrameKind::PrologueHelper);
        CHECK(tmain->scope_table_ea == kTmainScopeTable);
        CHECK(tmain->shared_handler_ea == kTmainSharedHandler);
        CHECK(tmain->prolog_helper_ea == kTmainPrologHelper);
        CHECK(tmain->entry_bound);
        CHECK(tmain->function_entry_ea == kTmainEntry);
        CHECK(tmain->complete);
        CHECK(tmain->diagnostics.empty());
        CHECK(tmain->frame_size_known);
        CHECK(tmain->frame_size == 0x58);
        CHECK(tmain->drop_scope_table);
        CHECK(tmain->shared_handler_terminate_if_entry);
        CHECK(tmain->has_epilogue);
        CHECK(tmain->epilogue_ea == kTmainEpCall);
        CHECK(tmain->epilogue_helper_ea == kTmainEpHelper);

        const struct ExpectedSite {
            guest_ea ea;
            eh::EhEmitSiteKind kind;
            eh::EhEmitAction action;
        } expected_sites[] = {
            {0x4EDA71, eh::EhEmitSiteKind::PrologueFrameSizePush,
             eh::EhEmitAction::DropStructure},
            {0x4EDA73, eh::EhEmitSiteKind::PrologueScopeTablePush,
             eh::EhEmitAction::DropStructure},
            {0x4EDA78, eh::EhEmitSiteKind::PrologueHelperCall,
             eh::EhEmitAction::ExpandFrame},
            {0x4EDBD8, eh::EhEmitSiteKind::EpilogueHelperCall,
             eh::EhEmitAction::ExpandFrame},
        };
        for (const ExpectedSite& expected : expected_sites) {
            const eh::EhEmitSite* site =
                find_site(tmain->sites, expected.ea);
            CHECK(site != nullptr);
            if (site != nullptr) {
                CHECK(site->kind == expected.kind);
                CHECK(site->action == expected.action);
            }
        }

        CHECK(tmain->scopes.size() == tmain_in->scopes.size());
        bool found_filtered = false;
        for (std::size_t i = 0;
             i < tmain->scopes.size() && i < tmain_in->scopes.size(); ++i) {
            const eh::Seh4EmitScope& emit_scope = tmain->scopes[i];
            const eh::Seh4ScopePlan& in_scope = tmain_in->scopes[i];
            CHECK(emit_scope.index == in_scope.index);
            CHECK(emit_scope.record_ea == in_scope.record_ea);
            CHECK(emit_scope.filter_ea == in_scope.filter_ea);
            CHECK(emit_scope.handler_ea == in_scope.handler_ea);
            CHECK(emit_scope.kind == in_scope.kind);
            if (in_scope.filter_ea != 0) {
                CHECK(emit_scope.disposition ==
                      eh::EhEmitScopeDisposition::FilteredTerminate);
            } else {
                CHECK(emit_scope.disposition ==
                      eh::EhEmitScopeDisposition::
                          CleanupCodeKeepIfNormalReachable);
            }
            if (emit_scope.filter_ea == kTmainFilter &&
                emit_scope.handler_ea == kTmainHandler) {
                found_filtered = true;
                CHECK(emit_scope.disposition ==
                      eh::EhEmitScopeDisposition::FilteredTerminate);
            }
        }
        CHECK(found_filtered);
        CHECK(!ea_in_ranges(tmain_extent.normal_ranges, kTmainFilter));
        CHECK(!ea_in_ranges(tmain_extent.normal_ranges, kTmainHandler));
    }

    // Family separation: WinMain is not a SEH4 frame and tmain is not C++ EH.
    CHECK(find_emit_seh4(manifest, kWinMainAnchor) == nullptr);
    CHECK(find_emit_function(manifest, kTmainEntry) == nullptr);
    CHECK(find_input_function(plans, kTmainEntry) == nullptr);
    bool winmain_seh4_input = false;
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        if (frame.frame_anchor_ea == kWinMainAnchor) {
            winmain_seh4_input = true;
        }
    }
    CHECK(!winmain_seh4_input);

    std::printf(
        "[eh-emit-plan-real] functions=%zu seh4_frames=%zu "
        "winmain_complete=%d winmain_sites=%zu winmain_epilogue=0x%X "
        "tmain_complete=%d tmain_sites=%zu tmain_scopes=%zu "
        "tmain_frame_size=0x%X\n",
        manifest.functions.size(), manifest.seh4_frames.size(),
        winmain != nullptr && winmain->complete ? 1 : 0,
        winmain != nullptr ? winmain->sites.size() : 0u,
        winmain != nullptr ? static_cast<unsigned>(winmain->epilogue_ea) : 0u,
        tmain != nullptr && tmain->complete ? 1 : 0,
        tmain != nullptr ? tmain->sites.size() : 0u,
        tmain != nullptr ? tmain->scopes.size() : 0u,
        tmain != nullptr ? tmain->frame_size : 0u);
    std::printf(
        "[eh-emit-plan-real] winmain_windows=%zu winmain_extent_ranges=%zu "
        "tmain_windows=%zu tmain_extent_ranges=%zu "
        "winmain_extent_complete=%d tmain_extent_complete=%d\n",
        win_windows.size(), win_extent.normal_ranges.size(),
        tmain_windows.size(), tmain_extent.normal_ranges.size(),
        win_extent.complete ? 1 : 0, tmain_extent.complete ? 1 : 0);
}

}  // namespace

int main(int argc, char** argv) {
    test_cxx_positive();
    test_seh4_positive();
    test_families_coexist_and_entry_collision();
    test_incomplete_cases();
    test_cxx_epilogue_cases();
    test_hard_errors();

    std::string asset_path;
    if (argc > 1) {
        asset_path = argv[1];
    }
    if (!asset_path.empty()) {
        test_real(asset_path);
    } else {
        std::printf("[eh-emit-plan] no asset path; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_06_eh_emit_plan_probe: ok\n");
    return 0;
}
