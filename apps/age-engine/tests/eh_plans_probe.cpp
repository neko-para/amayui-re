// Module 06 C++ EH + SEH4 06-M1c-1 pure metadata-derived plan probe.
//
// Synthetic cases construct EhRecognitionManifest / EhFuncInfoManifest /
// Seh4ScopeManifest / EhWindowManifest by hand (no synthetic PE): multi-owner
// shared FuncInfo, rejected/unresolved/missing FuncInfo records, unwind and
// handler funclets, shared actions/handlers, glue vs funclet separation, window
// candidate association, duplicate/out-of-order input normalization, conflict
// hard failures, SEH4 shared tables, prologue-helper evidence, frame/table
// status and count basis, scope Cleanup/Filtered classification, invalid/missing
// tables and Cxx/SEH4 separation. The optional real-AGE path runs the existing
// 06 loader/parser chain (load -> recognize -> metadata -> SEH4 scopes) and then
// builds the plan with windows=nullptr; EAs are used only to locate the WinMain
// C++ plan (0x4BA893 / 0x54AB0C) and startup SEH4 plan (0x4EDA71 / 0x54C858)
// and assert relationships to the input manifests. No counts are hardcoded and
// no M1c-2 byte-analysis facts (state slot/writes, handler continuation, try
// coverage of a call, normal-return classification) are asserted here.
//
// Usage: age_engine_06_eh_plans_probe [<AGE.EXE>]

#include "eh/eh_plans.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "eh/eh_windows.h"
#include "loader/pe_image.h"

#include <algorithm>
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
using age::engine::guest_ea;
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

// Compile-time family separation: a Cxx plan has no SEH4 fields and an SEH4
// frame plan has no FuncInfo/try/unwind fields.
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
static_assert(!HasFuncinfoEa<eh::Seh4FramePlan>);
static_assert(!HasTries<eh::Seh4FramePlan>);
static_assert(!HasUnwind<eh::Seh4FramePlan>);
static_assert(!HasFunclets<eh::Seh4FramePlan>);
static_assert(!HasScopeTableEa<eh::EhFunctionPlan>);

// ---------------------------------------------------------------------------
// Constructors (hand-built manifests; no PE).
// ---------------------------------------------------------------------------

eh::EhOwnerCandidate make_owner(guest_ea anchor, guest_ea fi, guest_ea reg,
                                guest_ea stub, eh::EhPatternKind kind,
                                bool resolved, const std::string& reason) {
    eh::EhOwnerCandidate owner;
    owner.funcinfo_ea = fi;
    owner.registration_anchor_ea = anchor;
    owner.registered_handler_ea = reg;
    owner.handler_stub_ea = stub;
    owner.registration_kind = kind;
    owner.resolved = resolved;
    owner.reason = reason;
    return owner;
}

eh::EhUnwindMapEntry make_unwind(guest_ea fi, u32 index,
                                 std::int32_t to_state, guest_ea action,
                                 bool executable) {
    eh::EhUnwindMapEntry entry;
    entry.funcinfo_ea = fi;
    entry.index = index;
    entry.to_state = to_state;
    entry.action_ea = action;
    entry.action_executable = executable;
    return entry;
}

eh::EhTryBlockRecord make_try(guest_ea fi, u32 index, u32 low, u32 high,
                              u32 catch_high, u32 n_catches,
                              guest_ea handler_array) {
    eh::EhTryBlockRecord try_block;
    try_block.funcinfo_ea = fi;
    try_block.index = index;
    try_block.try_low = low;
    try_block.try_high = high;
    try_block.catch_high = catch_high;
    try_block.n_catches = n_catches;
    try_block.handler_array_ea = handler_array;
    return try_block;
}

eh::EhHandlerRecord make_handler(guest_ea fi, u32 try_index, u32 handler_index,
                                 guest_ea handler_type, u32 adjectives,
                                 guest_ea type_descriptor,
                                 std::int32_t disp_catch_obj,
                                 guest_ea address, bool catch_all) {
    eh::EhHandlerRecord handler;
    handler.funcinfo_ea = fi;
    handler.try_block_index = try_index;
    handler.handler_index = handler_index;
    handler.handler_type_ea = handler_type;
    handler.adjectives = adjectives;
    handler.type_descriptor_ea = type_descriptor;
    handler.disp_catch_obj = disp_catch_obj;
    handler.address_of_handler_ea = address;
    handler.catch_all = catch_all;
    return handler;
}

eh::Seh4ScopeRecord make_scope_record(guest_ea table, guest_ea record_ea,
                                      u32 index, std::int32_t enclosing,
                                      bool terminal, guest_ea filter,
                                      guest_ea handler, bool filter_present) {
    eh::Seh4ScopeRecord record;
    record.scope_table_ea = table;
    record.record_ea = record_ea;
    record.index = index;
    record.enclosing_level = enclosing;
    record.enclosing_terminal = terminal;
    record.filter_ea = filter;
    record.handler_ea = handler;
    record.filter_present = filter_present;
    record.filter_executable = filter_present && filter != 0;
    record.handler_executable = handler != 0;
    record.depth = terminal ? 1u : 2u;
    return record;
}

eh::EhCandidate make_seh4_helper_candidate(guest_ea anchor,
                                           eh::EhCandidateStatus status,
                                           bool has_target, guest_ea target,
                                           bool has_scope_table,
                                           guest_ea scope_table, bool has_handler,
                                           guest_ea handler) {
    eh::EhCandidate candidate;
    candidate.ea = anchor;
    candidate.kind = eh::EhPatternKind::Seh4PrologueHelperCall;
    candidate.status = status;
    candidate.has_transfer_target = has_target;
    candidate.transfer_target_ea = target;
    candidate.has_scope_table_ea = has_scope_table;
    candidate.scope_table_ea = scope_table;
    candidate.has_handler_ea = has_handler;
    candidate.handler_ea = handler;
    return candidate;
}

eh::EhWindowCandidate make_cxx_window(eh::EhWindowKind kind, guest_ea anchor,
                                      guest_ea fi, eh::EhWindowStatus status,
                                      eh::EhWindowMappingRule rule,
                                      guest_ea start,
                                      std::vector<eh::EhStartSource> sources,
                                      u32 preceding) {
    eh::EhWindowCandidate window;
    window.kind = kind;
    window.anchor_ea = anchor;
    window.funcinfo_ea = fi;
    window.registration_anchor_ea =
        kind == eh::EhWindowKind::HandlerStub ? 0 : anchor;
    window.status = status;
    window.mapping_rule = rule;
    window.candidate_start_ea = start;
    window.candidate_start_sources = std::move(sources);
    window.preceding_start_count = preceding;
    return window;
}

eh::EhWindowCandidate make_seh4_window(eh::EhWindowKind kind, guest_ea anchor,
                                       eh::EhWindowStatus status,
                                       eh::EhWindowMappingRule rule,
                                       guest_ea start,
                                       std::vector<eh::EhStartSource> sources,
                                       u32 preceding) {
    eh::EhWindowCandidate window;
    window.kind = kind;
    window.anchor_ea = anchor;
    window.status = status;
    window.mapping_rule = rule;
    window.candidate_start_ea = start;
    window.candidate_start_sources = std::move(sources);
    window.preceding_start_count = preceding;
    return window;
}

// ---------------------------------------------------------------------------
// Lookup helpers.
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

const eh::Seh4FramePlan* find_frame(const eh::EhPlanManifest& plans,
                                    guest_ea anchor) {
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        if (frame.frame_anchor_ea == anchor) {
            return &frame;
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

bool has_any_funclet_ea(const eh::EhFunctionPlan& plan, guest_ea ea) {
    for (const eh::FuncletPlan& funclet : plan.funclets) {
        if (funclet.ea == ea) {
            return true;
        }
    }
    return false;
}

const eh::EhHandlerPlan* find_handler_by_address(
    const eh::EhFunctionPlan& plan, guest_ea address) {
    for (const eh::EhTryPlan& try_plan : plan.tries) {
        for (const eh::EhHandlerPlan& handler : try_plan.handlers) {
            if (handler.address_of_handler_ea == address) {
                return &handler;
            }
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

bool sources_sorted_unique(const std::vector<eh::EhStartSource>& sources) {
    for (std::size_t i = 1; i < sources.size(); ++i) {
        if (static_cast<int>(sources[i - 1]) >= static_cast<int>(sources[i])) {
            return false;
        }
    }
    return true;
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

std::string serialize_manifest(const eh::EhPlanManifest& manifest) {
    std::ostringstream os;
    os << "functions=" << manifest.functions.size() << "\n";
    for (const eh::EhFunctionPlan& f : manifest.functions) {
        os << "F " << f.owner_candidate_anchor_ea << " " << f.owner_resolved
           << " [" << f.owner_reason << "] " << f.funcinfo_ea << " "
           << f.funcinfo_record_found << " " << f.funcinfo_parsed << " "
           << static_cast<int>(f.role) << " "
           << static_cast<int>(f.registration_kind) << " "
           << f.registered_handler_ea << " " << f.handler_stub_ea << "\n";
        os << " W " << f.window.has_window << " "
           << static_cast<int>(f.window.window_kind) << " "
           << static_cast<int>(f.window.window_status) << " "
           << static_cast<int>(f.window.mapping_rule) << " "
           << f.window.window_anchor_ea << " " << f.window.candidate_start_ea
           << " " << f.window.preceding_start_count;
        for (eh::EhStartSource source : f.window.candidate_start_sources) {
            os << " " << static_cast<int>(source);
        }
        os << "\n";
        os << " FI " << f.magic_number << " " << f.bbt_flags << " "
           << f.max_state << " " << f.eh_flags << " "
           << static_cast<int>(f.metadata_rejection) << " ["
           << f.metadata_reason << "]\n";
        os << " U" << f.unwind.size();
        for (const eh::EhUnwindPlan& u : f.unwind) {
            os << " (" << u.index << "," << u.to_state << "," << u.action_ea
               << "," << u.has_action << "," << u.action_executable << ")";
        }
        os << "\n";
        os << " T" << f.tries.size();
        for (const eh::EhTryPlan& t : f.tries) {
            os << " {t" << t.index << "," << t.try_low << "," << t.try_high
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
        os << " C" << f.funclets.size();
        for (const eh::FuncletPlan& c : f.funclets) {
            os << " {" << static_cast<int>(c.kind) << "," << c.ea << ","
               << c.owner_candidate_anchor_ea << " s";
            for (guest_ea shared : c.shared_owner_candidate_anchors) {
                os << "," << shared;
            }
            os << "}";
        }
        os << "\n";
        os << " D" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    os << "seh4=" << manifest.seh4_frames.size() << "\n";
    for (const eh::Seh4FramePlan& f : manifest.seh4_frames) {
        os << "S " << f.frame_anchor_ea << " "
           << static_cast<int>(f.frame_kind) << " " << f.scope_table_ea << " "
           << f.has_table << " " << f.shared_handler_ea << " "
           << f.has_prolog_helper << " " << f.prolog_helper_ea << "\n";
        os << " W " << f.window.has_window << " "
           << static_cast<int>(f.window.window_kind) << " "
           << static_cast<int>(f.window.window_status) << " "
           << static_cast<int>(f.window.mapping_rule) << " "
           << f.window.window_anchor_ea << " " << f.window.candidate_start_ea
           << " " << f.window.preceding_start_count;
        for (eh::EhStartSource source : f.window.candidate_start_sources) {
            os << " " << static_cast<int>(source);
        }
        os << "\n";
        os << " ST " << static_cast<int>(f.frame_status) << " "
           << static_cast<int>(f.frame_rejection) << " [" << f.frame_reason
           << "] " << f.table_found << " "
           << static_cast<int>(f.table_status) << " "
           << static_cast<int>(f.table_rejection) << " [" << f.table_reason
           << "] " << static_cast<int>(f.scope_count_basis) << "\n";
        os << " Sc" << f.scopes.size();
        for (const eh::Seh4ScopePlan& s : f.scopes) {
            os << " (" << s.index << "," << s.record_ea << ","
               << s.enclosing_level << "," << s.enclosing_terminal << ","
               << s.filter_ea << "," << s.handler_ea << ","
               << s.filter_present << "," << static_cast<int>(s.kind) << ")";
        }
        os << "\n";
        os << " D" << f.diagnostics.size();
        for (const std::string& d : f.diagnostics) {
            os << " [" << d << "]";
        }
        os << "\n";
    }
    return os.str();
}

// ---------------------------------------------------------------------------
// Synthetic C++ EH fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kA = 0x701000;
constexpr guest_ea kB = 0x701100;
constexpr guest_ea kC = 0x701200;
constexpr guest_ea kD = 0x701300;
constexpr guest_ea kE = 0x701400;
constexpr guest_ea kF = 0x701500;
constexpr guest_ea kG = 0x701600;

constexpr guest_ea kFiA = 0x710000;
constexpr guest_ea kFiC = 0x710100;
constexpr guest_ea kFiE = 0x710200;  // no record in func_infos
constexpr guest_ea kFiF = 0x710300;
constexpr guest_ea kFiG = 0x710400;

constexpr guest_ea kRegA = 0x702000;
constexpr guest_ea kStubA = 0x702100;
constexpr guest_ea kRegB = 0x702200;
constexpr guest_ea kStubB = 0x702300;
constexpr guest_ea kRegC = 0x702400;
constexpr guest_ea kStubC = 0x702500;
constexpr guest_ea kRegD = 0x702600;
constexpr guest_ea kRegE = 0x702700;
constexpr guest_ea kStubE = 0x702800;
constexpr guest_ea kRegF = 0x702900;
constexpr guest_ea kRegG = 0x702A00;
constexpr guest_ea kStubG = 0x702B00;

constexpr guest_ea kActionShared = 0x703000;
constexpr guest_ea kActionNoExec = 0x703010;
constexpr guest_ea kHandlerTyped = 0x703100;
constexpr guest_ea kHandlerCatchAll = 0x703200;
constexpr guest_ea kRejectedActionF = 0x703900;
constexpr guest_ea kRejectedActionG = 0x703910;
constexpr guest_ea kRejectedHandlerG = 0x703920;

constexpr u32 kFuncInfoMagic = 0x19930522u;

void build_cxx_fixture(eh::EhFuncInfoManifest* metadata) {
    eh::EhFuncInfoRecord fi_a;
    fi_a.funcinfo_ea = kFiA;
    fi_a.magic = kFuncInfoMagic;
    fi_a.magic_number = kFuncInfoMagic;
    fi_a.bbt_flags = 0;
    fi_a.max_state = 7;
    fi_a.n_try_blocks = 1;
    fi_a.eh_flags = 1;
    fi_a.parsed = true;
    eh::EhHandlerStubLink link_a;
    link_a.handler_stub_ea = kStubA;
    fi_a.handler_stubs.push_back(link_a);
    eh::EhHandlerStubLink link_b;
    link_b.handler_stub_ea = kStubB;
    fi_a.handler_stubs.push_back(link_b);

    eh::EhFuncInfoRecord fi_c;
    fi_c.funcinfo_ea = kFiC;
    fi_c.magic = kFuncInfoMagic;
    fi_c.magic_number = kFuncInfoMagic;
    fi_c.max_state = 1;
    fi_c.n_try_blocks = 0;
    fi_c.parsed = true;

    eh::EhFuncInfoRecord fi_f;
    fi_f.funcinfo_ea = kFiF;
    fi_f.magic_number = 0xDEADBEEFu;
    fi_f.bbt_flags = 0;
    fi_f.max_state = 9;
    fi_f.n_try_blocks = 3;  // must NOT derive role from an unparsed record
    fi_f.eh_flags = 0;
    fi_f.parsed = false;
    fi_f.rejection = eh::EhMetadataRejection::FuncInfoMagicMismatch;
    fi_f.reason = "synthetic rejected funcinfo";

    eh::EhFuncInfoRecord fi_g;
    fi_g.funcinfo_ea = kFiG;
    fi_g.magic_number = kFuncInfoMagic;
    fi_g.max_state = 4;
    fi_g.n_try_blocks = 2;  // parsed+rejection is not effectively parsed
    fi_g.parsed = true;
    fi_g.rejection = eh::EhMetadataRejection::FuncInfoMagicMismatch;
    fi_g.reason = "synthetic parsed-with-rejection";

    // Deliberately out of order, with exact duplicate records.
    metadata->func_infos.push_back(fi_c);
    metadata->func_infos.push_back(fi_g);
    metadata->func_infos.push_back(fi_a);
    metadata->func_infos.push_back(fi_f);
    metadata->func_infos.push_back(fi_a);

    metadata->owner_candidates.push_back(
        make_owner(kC, kFiC, kRegC, kStubC, eh::EhPatternKind::CppEhStandardPrologue,
                   true, ""));
    metadata->owner_candidates.push_back(
        make_owner(kA, kFiA, kRegA, kStubA, eh::EhPatternKind::CppEhStandardPrologue,
                   true, ""));
    metadata->owner_candidates.push_back(
        make_owner(kD, 0, kRegD, 0, eh::EhPatternKind::CppEhStandardPrologue,
                   false, "no accepted handler stub"));
    metadata->owner_candidates.push_back(
        make_owner(kG, kFiG, kRegG, kStubG, eh::EhPatternKind::CppEhStandardPrologue,
                   true, ""));
    metadata->owner_candidates.push_back(
        make_owner(kB, kFiA, kRegB, kStubB, eh::EhPatternKind::CppEhPrologueHelperCall,
                   true, ""));
    metadata->owner_candidates.push_back(
        make_owner(kF, kFiF, kRegF, 0x702A80, eh::EhPatternKind::CppEhPrologueHelperCall,
                   true, ""));
    metadata->owner_candidates.push_back(
        make_owner(kE, kFiE, kRegE, kStubE, eh::EhPatternKind::CppEhStandardPrologue,
                   true, ""));
    metadata->owner_candidates.push_back(metadata->owner_candidates[1]);  // dup A

    // Unwind entries, out of order with an exact duplicate.
    metadata->unwind_entries.push_back(make_unwind(kFiA, 2, 1, kActionNoExec, false));
    metadata->unwind_entries.push_back(make_unwind(kFiA, 0, -1, 0, false));
    metadata->unwind_entries.push_back(make_unwind(kFiA, 1, 0, kActionShared, true));
    metadata->unwind_entries.push_back(make_unwind(kFiA, 1, 0, kActionShared, true));
    metadata->unwind_entries.push_back(make_unwind(kFiC, 0, -1, kActionShared, true));
    metadata->unwind_entries.push_back(make_unwind(kFiF, 0, -1, kRejectedActionF, true));
    metadata->unwind_entries.push_back(make_unwind(kFiG, 0, -1, kRejectedActionG, true));

    metadata->try_blocks.push_back(make_try(kFiA, 0, 1, 3, 5, 3, 0x720000));
    metadata->try_blocks.push_back(make_try(kFiA, 0, 1, 3, 5, 3, 0x720000));
    metadata->try_blocks.push_back(make_try(kFiG, 0, 1, 2, 4, 1, 0x720100));

    // Handlers out of order with an exact duplicate; handler index 2 has no
    // address (no funclet, diagnostic retained).
    metadata->handlers.push_back(
        make_handler(kFiA, 0, 2, 0, 0, 0, 0, 0, false));
    metadata->handlers.push_back(
        make_handler(kFiA, 0, 0, 0x730000, 8, 0x740000, -4, kHandlerTyped, false));
    metadata->handlers.push_back(
        make_handler(kFiA, 0, 0, 0x730000, 8, 0x740000, -4, kHandlerTyped, false));
    metadata->handlers.push_back(
        make_handler(kFiA, 0, 1, 0x730010, 0x40, 0, 0, kHandlerCatchAll, true));
    metadata->handlers.push_back(
        make_handler(kFiG, 0, 0, 0x730020, 0, 0, 0, kRejectedHandlerG, false));
}

void test_synthetic_cxx() {
    eh::EhRecognitionManifest recognition;
    eh::EhFuncInfoManifest metadata;
    build_cxx_fixture(&metadata);
    eh::Seh4ScopeManifest seh4;

    eh::EhPlanManifest plans;
    std::string error = "must be cleared";
    eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
    CHECK(eh::build_eh_plan_metadata(inputs, &plans, &error));
    CHECK(error.empty());

    // Seven owner candidates (A..G), ascending anchor order; shared FI expands
    // to two owner plans (A and B).
    CHECK(plans.functions.size() == 7);
    if (plans.functions.size() == 7) {
        CHECK(plans.functions[0].owner_candidate_anchor_ea == kA);
        CHECK(plans.functions[1].owner_candidate_anchor_ea == kB);
        CHECK(plans.functions[2].owner_candidate_anchor_ea == kC);
        CHECK(plans.functions[3].owner_candidate_anchor_ea == kD);
        CHECK(plans.functions[4].owner_candidate_anchor_ea == kE);
        CHECK(plans.functions[5].owner_candidate_anchor_ea == kF);
        CHECK(plans.functions[6].owner_candidate_anchor_ea == kG);
    }
    CHECK(plans.seh4_frames.empty());
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        CHECK(!plan.window.has_window);
    }

    const eh::EhFunctionPlan* a = find_function(plans, kA);
    const eh::EhFunctionPlan* b = find_function(plans, kB);
    const eh::EhFunctionPlan* c = find_function(plans, kC);
    const eh::EhFunctionPlan* d = find_function(plans, kD);
    const eh::EhFunctionPlan* e = find_function(plans, kE);
    const eh::EhFunctionPlan* f = find_function(plans, kF);
    const eh::EhFunctionPlan* g = find_function(plans, kG);
    CHECK(a != nullptr && b != nullptr && c != nullptr && d != nullptr);
    CHECK(e != nullptr && f != nullptr && g != nullptr);
    if (a == nullptr || b == nullptr || c == nullptr || d == nullptr ||
        e == nullptr || f == nullptr || g == nullptr) {
        return;
    }

    // Owner/FuncInfo field mapping and role.
    CHECK(a->owner_resolved);
    CHECK(a->owner_reason.empty());
    CHECK(a->funcinfo_ea == kFiA);
    CHECK(a->funcinfo_record_found);
    CHECK(a->funcinfo_parsed);
    CHECK(a->role == eh::EhPlanFunctionRole::CxxTryCatch);
    CHECK(a->registration_kind == eh::EhPatternKind::CppEhStandardPrologue);
    CHECK(a->registered_handler_ea == kRegA);
    CHECK(a->handler_stub_ea == kStubA);
    CHECK(a->magic_number == kFuncInfoMagic);
    CHECK(a->bbt_flags == 0);
    CHECK(a->max_state == 7);
    CHECK(a->eh_flags == 1);
    CHECK(a->metadata_rejection == eh::EhMetadataRejection::None);
    CHECK(a->metadata_reason.empty());

    CHECK(b->owner_resolved);
    CHECK(b->funcinfo_ea == kFiA);
    CHECK(b->funcinfo_parsed);
    CHECK(b->role == eh::EhPlanFunctionRole::CxxTryCatch);
    CHECK(b->registration_kind == eh::EhPatternKind::CppEhPrologueHelperCall);
    CHECK(b->registered_handler_ea == kRegB);
    CHECK(b->handler_stub_ea == kStubB);

    CHECK(c->owner_resolved);
    CHECK(c->funcinfo_ea == kFiC);
    CHECK(c->funcinfo_record_found);
    CHECK(c->funcinfo_parsed);
    CHECK(c->role == eh::EhPlanFunctionRole::CxxCleanupOnly);
    CHECK(c->tries.empty());

    // Unresolved owner: no FuncInfo, role Unknown, glue retained, diagnostics.
    CHECK(!d->owner_resolved);
    CHECK(d->owner_reason == "no accepted handler stub");
    CHECK(d->funcinfo_ea == 0);
    CHECK(!d->funcinfo_record_found);
    CHECK(!d->funcinfo_parsed);
    CHECK(d->role == eh::EhPlanFunctionRole::CxxUnknown);
    CHECK(d->registered_handler_ea == kRegD);
    CHECK(d->handler_stub_ea == 0);
    CHECK(d->unwind.empty() && d->tries.empty() && d->funclets.empty());
    CHECK(!d->diagnostics.empty());

    // Resolved owner with no FuncInfo record.
    CHECK(e->owner_resolved);
    CHECK(e->funcinfo_ea == kFiE);
    CHECK(!e->funcinfo_record_found);
    CHECK(!e->funcinfo_parsed);
    CHECK(e->role == eh::EhPlanFunctionRole::CxxUnknown);
    CHECK(e->registered_handler_ea == kRegE);
    CHECK(e->handler_stub_ea == kStubE);
    CHECK(e->unwind.empty() && e->tries.empty() && e->funclets.empty());
    CHECK(!e->diagnostics.empty());

    // Rejected FuncInfo record retained; unparsed n_try_blocks must not give a
    // role, and flat entries for it must not contribute.
    CHECK(f->funcinfo_record_found);
    CHECK(!f->funcinfo_parsed);
    CHECK(f->role == eh::EhPlanFunctionRole::CxxUnknown);
    CHECK(f->metadata_rejection == eh::EhMetadataRejection::FuncInfoMagicMismatch);
    CHECK(f->metadata_reason == "synthetic rejected funcinfo");
    CHECK(f->magic_number == 0xDEADBEEFu);
    CHECK(f->max_state == 9);
    CHECK(f->unwind.empty() && f->tries.empty() && f->funclets.empty());
    CHECK(!f->diagnostics.empty());

    // Effectively unparsed (parsed=true with non-None rejection/reason).
    CHECK(g->funcinfo_record_found);
    CHECK(!g->funcinfo_parsed);
    CHECK(g->role == eh::EhPlanFunctionRole::CxxUnknown);
    CHECK(g->metadata_rejection == eh::EhMetadataRejection::FuncInfoMagicMismatch);
    CHECK(g->metadata_reason == "synthetic parsed-with-rejection");
    CHECK(g->unwind.empty() && g->tries.empty() && g->funclets.empty());
    CHECK(!g->diagnostics.empty());
    // Rejected/unresolved plans are not cleanup-only either.
    CHECK(f->role != eh::EhPlanFunctionRole::CxxCleanupOnly);
    CHECK(g->role != eh::EhPlanFunctionRole::CxxCleanupOnly);

    // A unwind: sorted by index, has_action/action_executable preserved.
    CHECK(a->unwind.size() == 3);
    if (a->unwind.size() == 3) {
        CHECK(a->unwind[0].index == 0 && a->unwind[0].to_state == -1);
        CHECK(a->unwind[0].action_ea == 0 && !a->unwind[0].has_action);
        CHECK(a->unwind[1].index == 1 && a->unwind[1].to_state == 0);
        CHECK(a->unwind[1].action_ea == kActionShared && a->unwind[1].has_action);
        CHECK(a->unwind[1].action_executable);
        CHECK(a->unwind[2].index == 2 && a->unwind[2].to_state == 1);
        CHECK(a->unwind[2].action_ea == kActionNoExec && a->unwind[2].has_action);
        CHECK(!a->unwind[2].action_executable);
    }
    // B shares the same FuncInfo data.
    CHECK(b->unwind.size() == a->unwind.size());
    CHECK(b->tries.size() == a->tries.size());
    CHECK(c->unwind.size() == 1);
    if (c->unwind.size() == 1) {
        CHECK(c->unwind[0].index == 0);
        CHECK(c->unwind[0].to_state == -1);
        CHECK(c->unwind[0].action_ea == kActionShared);
        CHECK(c->unwind[0].has_action);
        CHECK(c->unwind[0].action_executable);
    }

    // A tries and handler order/fields.
    CHECK(a->tries.size() == 1);
    if (a->tries.size() == 1) {
        const eh::EhTryPlan& try_plan = a->tries[0];
        CHECK(try_plan.index == 0);
        CHECK(try_plan.try_low == 1);
        CHECK(try_plan.try_high == 3);
        CHECK(try_plan.catch_high == 5);
        CHECK(try_plan.handlers.size() == 3);
        if (try_plan.handlers.size() == 3) {
            CHECK(try_plan.handlers[0].handler_type_ea == 0x730000);
            CHECK(try_plan.handlers[0].adjectives == 8);
            CHECK(try_plan.handlers[0].type_descriptor_ea == 0x740000);
            CHECK(try_plan.handlers[0].disp_catch_obj == -4);
            CHECK(try_plan.handlers[0].address_of_handler_ea == kHandlerTyped);
            CHECK(!try_plan.handlers[0].catch_all);
            CHECK(!try_plan.handlers[0].is_std_dotdot);
            CHECK(try_plan.handlers[1].handler_type_ea == 0x730010);
            CHECK(try_plan.handlers[1].adjectives == 0x40);
            CHECK(try_plan.handlers[1].type_descriptor_ea == 0);
            CHECK(try_plan.handlers[1].disp_catch_obj == 0);
            CHECK(try_plan.handlers[1].address_of_handler_ea == kHandlerCatchAll);
            CHECK(try_plan.handlers[1].catch_all);
            CHECK(try_plan.handlers[1].is_std_dotdot);
            CHECK(try_plan.handlers[2].address_of_handler_ea == 0);
            CHECK(!try_plan.handlers[2].catch_all);
        }
    }

    // Funclets: deduped, sorted by (kind, ea), owner anchor set, shared anchors
    // exclude self and are sorted; zero-address handler is not a funclet.
    CHECK(a->funclets.size() == 4);
    if (a->funclets.size() == 4) {
        CHECK(a->funclets[0].kind == eh::FuncletKind::UnwindAction);
        CHECK(a->funclets[0].ea == kActionShared);
        CHECK(a->funclets[1].kind == eh::FuncletKind::UnwindAction);
        CHECK(a->funclets[1].ea == kActionNoExec);
        CHECK(a->funclets[2].kind == eh::FuncletKind::Handler);
        CHECK(a->funclets[2].ea == kHandlerTyped);
        CHECK(a->funclets[3].kind == eh::FuncletKind::Handler);
        CHECK(a->funclets[3].ea == kHandlerCatchAll);
    }
    const eh::FuncletPlan* a_shared = find_funclet(*a, eh::FuncletKind::UnwindAction, kActionShared);
    CHECK(a_shared != nullptr);
    if (a_shared != nullptr) {
        CHECK(a_shared->owner_candidate_anchor_ea == kA);
        CHECK(a_shared->shared_owner_candidate_anchors.size() == 2);
        if (a_shared->shared_owner_candidate_anchors.size() == 2) {
            CHECK(a_shared->shared_owner_candidate_anchors[0] == kB);
            CHECK(a_shared->shared_owner_candidate_anchors[1] == kC);
        }
    }
    const eh::FuncletPlan* a_noexec = find_funclet(*a, eh::FuncletKind::UnwindAction, kActionNoExec);
    CHECK(a_noexec != nullptr);
    if (a_noexec != nullptr) {
        // Shared through the same FuncInfo (owner B also references it).
        CHECK(a_noexec->shared_owner_candidate_anchors.size() == 1);
        if (a_noexec->shared_owner_candidate_anchors.size() == 1) {
            CHECK(a_noexec->shared_owner_candidate_anchors[0] == kB);
        }
    }
    const eh::FuncletPlan* a_typed = find_funclet(*a, eh::FuncletKind::Handler, kHandlerTyped);
    CHECK(a_typed != nullptr);
    if (a_typed != nullptr) {
        CHECK(a_typed->shared_owner_candidate_anchors.size() == 1);
        if (!a_typed->shared_owner_candidate_anchors.empty()) {
            CHECK(a_typed->shared_owner_candidate_anchors[0] == kB);
        }
    }
    const eh::FuncletPlan* a_catchall = find_funclet(*a, eh::FuncletKind::Handler, kHandlerCatchAll);
    CHECK(a_catchall != nullptr);
    if (a_catchall != nullptr) {
        CHECK(a_catchall->shared_owner_candidate_anchors.size() == 1);
        if (!a_catchall->shared_owner_candidate_anchors.empty()) {
            CHECK(a_catchall->shared_owner_candidate_anchors[0] == kB);
        }
    }
    CHECK(!has_any_funclet_ea(*a, 0));  // zero-address handler not a funclet
    CHECK(!has_any_funclet_ea(*a, kRegA));
    CHECK(!has_any_funclet_ea(*a, kStubA));

    // B's shared lists as the other owner of the same FI.
    const eh::FuncletPlan* b_shared = find_funclet(*b, eh::FuncletKind::UnwindAction, kActionShared);
    CHECK(b_shared != nullptr);
    if (b_shared != nullptr) {
        CHECK(b_shared->owner_candidate_anchor_ea == kB);
        CHECK(b_shared->shared_owner_candidate_anchors.size() == 2);
        if (b_shared->shared_owner_candidate_anchors.size() == 2) {
            CHECK(b_shared->shared_owner_candidate_anchors[0] == kA);
            CHECK(b_shared->shared_owner_candidate_anchors[1] == kC);
        }
    }
    const eh::FuncletPlan* b_typed = find_funclet(*b, eh::FuncletKind::Handler, kHandlerTyped);
    CHECK(b_typed != nullptr);
    if (b_typed != nullptr) {
        CHECK(b_typed->shared_owner_candidate_anchors.size() == 1);
        if (!b_typed->shared_owner_candidate_anchors.empty()) {
            CHECK(b_typed->shared_owner_candidate_anchors[0] == kA);
        }
    }
    CHECK(!has_any_funclet_ea(*b, kRegB));
    CHECK(!has_any_funclet_ea(*b, kStubB));
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        for (const eh::FuncletPlan& funclet : plan.funclets) {
            CHECK(funclet.owner_candidate_anchor_ea == plan.owner_candidate_anchor_ea);
            CHECK(funclet.ea != plan.registered_handler_ea);
            CHECK(funclet.ea != plan.handler_stub_ea);
            CHECK(std::find(funclet.shared_owner_candidate_anchors.begin(),
                            funclet.shared_owner_candidate_anchors.end(),
                            plan.owner_candidate_anchor_ea) ==
                  funclet.shared_owner_candidate_anchors.end());
            CHECK(std::is_sorted(funclet.shared_owner_candidate_anchors.begin(),
                                 funclet.shared_owner_candidate_anchors.end()));
        }
    }

    // C plan: cleanup-only with shared action funclets.
    CHECK(c->funclets.size() == 1);
    if (c->funclets.size() == 1) {
        CHECK(c->funclets[0].kind == eh::FuncletKind::UnwindAction);
        CHECK(c->funclets[0].ea == kActionShared);
        CHECK(c->funclets[0].owner_candidate_anchor_ea == kC);
        CHECK(c->funclets[0].shared_owner_candidate_anchors.size() == 2);
        if (c->funclets[0].shared_owner_candidate_anchors.size() == 2) {
            CHECK(c->funclets[0].shared_owner_candidate_anchors[0] == kA);
            CHECK(c->funclets[0].shared_owner_candidate_anchors[1] == kB);
        }
    }

    // Diagnostics: action_executable=false and zero-address handler retained.
    CHECK(a->diagnostics.size() >= 2);
    CHECK(has_diagnostic_with_prefix(a->diagnostics, "unwind_action_not_executable"));
    CHECK(has_diagnostic_with_prefix(a->diagnostics, "handler_address_missing"));
    CHECK(std::is_sorted(a->diagnostics.begin(), a->diagnostics.end()));
    CHECK(sorted_unique(a->diagnostics));

    // Determinism: reversing every input vector must produce the same plan.
    {
        eh::EhRecognitionManifest rec2 = recognition;
        std::reverse(rec2.candidates.begin(), rec2.candidates.end());
        eh::EhFuncInfoManifest meta2 = metadata;
        std::reverse(meta2.func_infos.begin(), meta2.func_infos.end());
        std::reverse(meta2.unwind_entries.begin(), meta2.unwind_entries.end());
        std::reverse(meta2.try_blocks.begin(), meta2.try_blocks.end());
        std::reverse(meta2.handlers.begin(), meta2.handlers.end());
        std::reverse(meta2.owner_candidates.begin(), meta2.owner_candidates.end());
        eh::Seh4ScopeManifest seh42 = seh4;
        eh::EhPlanManifest plans2;
        std::string error2 = "old";
        eh::EhPlanMetadataInputs inputs2{&rec2, &meta2, &seh42, nullptr};
        CHECK(eh::build_eh_plan_metadata(inputs2, &plans2, &error2));
        CHECK(error2.empty());
        CHECK(serialize_manifest(plans) == serialize_manifest(plans2));
    }
}

// ---------------------------------------------------------------------------
// Synthetic SEH4 fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kT1 = 0x713000;
constexpr guest_ea kT2 = 0x713100;
constexpr guest_ea kT3 = 0x713200;
constexpr guest_ea kF1 = 0x715000;
constexpr guest_ea kF2 = 0x715100;
constexpr guest_ea kF3 = 0x715200;
constexpr guest_ea kF4 = 0x715300;
constexpr guest_ea kF5 = 0x715400;
constexpr guest_ea kF6 = 0x715500;
constexpr guest_ea kF7 = 0x715600;
constexpr guest_ea kSehHandler = 0x716000;
constexpr guest_ea kHelper1 = 0x717000;
constexpr guest_ea kHelper7 = 0x717700;

void test_synthetic_seh4() {
    eh::EhRecognitionManifest recognition;
    recognition.candidates.push_back(
        make_seh4_helper_candidate(kF1, eh::EhCandidateStatus::PatternCandidate,
                                   true, kHelper1, true, kT1, true, kSehHandler));
    recognition.candidates.push_back(
        make_seh4_helper_candidate(kF2, eh::EhCandidateStatus::Uncertain, true,
                                   0x717200, true, kT1, true, kSehHandler));
    recognition.candidates.push_back(
        make_seh4_helper_candidate(kF3, eh::EhCandidateStatus::Rejected, true,
                                   0x717300, true, kT2, true, kSehHandler));
    eh::EhCandidate inline_candidate;
    inline_candidate.ea = kF4;
    inline_candidate.kind = eh::EhPatternKind::Seh4InlinePrologue;
    inline_candidate.status = eh::EhCandidateStatus::PatternCandidate;
    recognition.candidates.push_back(inline_candidate);
    recognition.candidates.push_back(
        make_seh4_helper_candidate(kF7, eh::EhCandidateStatus::PatternCandidate,
                                   true, kHelper7, true, 0x713998, true, 0x716777));

    eh::EhFuncInfoManifest metadata;  // empty (Cxx side is not part of this case)

    eh::Seh4ScopeManifest seh4;
    eh::Seh4ScopeTable t1;
    t1.scope_table_ea = kT1;
    t1.status = eh::Seh4ScopeStatus::Parsed;
    t1.rejection = eh::Seh4ScopeRejection::None;
    t1.count_basis = eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid;
    t1.header_valid = true;
    t1.header.raw[0] = 0x11111111u;
    t1.record_count = 2;
    t1.filtered_count = 1;
    t1.cleanup_count = 1;
    t1.max_depth = 2;
    // Out of order (index 1 before index 0).
    t1.records.push_back(make_scope_record(kT1, 0x713020, 1, 0, false,
                                           0x714100, 0x714200, true));
    t1.records.push_back(make_scope_record(kT1, 0x713014, 0, -2, true, 0,
                                           0x714000, false));

    eh::Seh4ScopeTable t2;
    t2.scope_table_ea = kT2;
    t2.status = eh::Seh4ScopeStatus::Uncertain;
    t2.rejection = eh::Seh4ScopeRejection::ScopeRecordTruncated;
    t2.reason = "synthetic uncertain table";
    t2.count_basis = eh::Seh4ScopeCountBasis::RecordTruncated;
    t2.record_count = 1;
    t2.records.push_back(make_scope_record(kT2, 0x713120, 0, -2, true,
                                           0x714300, 0x714400, true));

    eh::Seh4ScopeTable t3;
    t3.scope_table_ea = kT3;
    t3.status = eh::Seh4ScopeStatus::Rejected;
    t3.rejection = eh::Seh4ScopeRejection::ScopeTableOutsideImage;
    t3.reason = "synthetic rejected table";
    t3.count_basis = eh::Seh4ScopeCountBasis::NotParsed;

    seh4.tables.push_back(t1);
    seh4.tables.push_back(t2);
    seh4.tables.push_back(t3);
    seh4.tables.push_back(t1);  // exact duplicate table (must be normalized)

    auto make_frame = [](guest_ea anchor, eh::Seh4ScopeFrameKind kind,
                         bool inline_frame, guest_ea table, guest_ea handler,
                         bool has_table, u32 table_index,
                         eh::Seh4ScopeStatus status,
                         eh::Seh4ScopeRejection rejection,
                         const std::string& reason, bool has_recognition,
                         bool has_metadata) {
        eh::Seh4ScopeFrame frame;
        frame.anchor_ea = anchor;
        frame.kind = kind;
        frame.inline_frame = inline_frame;
        frame.scope_table_ea = table;
        frame.handler_ea = handler;
        frame.has_recognition_evidence = has_recognition;
        frame.has_metadata_evidence = has_metadata;
        frame.status = status;
        frame.rejection = rejection;
        frame.reason = reason;
        frame.has_table = has_table;
        frame.table_index = table_index;
        return frame;
    };

    eh::Seh4ScopeFrame f1 =
        make_frame(kF1, eh::Seh4ScopeFrameKind::PrologueHelper, false, kT1,
                   kSehHandler, true, 0, eh::Seh4ScopeStatus::Parsed,
                   eh::Seh4ScopeRejection::None, "", true, true);
    seh4.frames.push_back(f1);
    seh4.frames.push_back(
        make_frame(kF2, eh::Seh4ScopeFrameKind::PrologueHelper, false, kT1,
                   kSehHandler, true, 0, eh::Seh4ScopeStatus::Parsed,
                   eh::Seh4ScopeRejection::None, "", true, true));
    seh4.frames.push_back(
        make_frame(kF3, eh::Seh4ScopeFrameKind::PrologueHelper, false, kT2,
                   kSehHandler, true, 1, eh::Seh4ScopeStatus::Parsed,
                   eh::Seh4ScopeRejection::None, "", true, true));
    seh4.frames.push_back(
        make_frame(kF4, eh::Seh4ScopeFrameKind::Inline, true, kT3, kSehHandler,
                   true, 2, eh::Seh4ScopeStatus::Rejected,
                   eh::Seh4ScopeRejection::FrameEvidenceMismatch,
                   "synthetic rejected frame", true, false));
    seh4.frames.push_back(
        make_frame(kF5, eh::Seh4ScopeFrameKind::PrologueHelper, false, 0x713900,
                   0, false, 0, eh::Seh4ScopeStatus::Uncertain,
                   eh::Seh4ScopeRejection::FrameMissingMetadataEvidence,
                   "synthetic missing metadata", true, false));
    seh4.frames.push_back(
        make_frame(kF6, eh::Seh4ScopeFrameKind::PrologueHelper, false, 0x713A00,
                   kSehHandler, true, 99, eh::Seh4ScopeStatus::Parsed,
                   eh::Seh4ScopeRejection::None, "", true, true));
    seh4.frames.push_back(
        make_frame(kF7, eh::Seh4ScopeFrameKind::PrologueHelper, false, 0x713999,
                   kSehHandler, true, 0, eh::Seh4ScopeStatus::Parsed,
                   eh::Seh4ScopeRejection::None, "", true, true));
    seh4.frames.push_back(f1);  // exact duplicate frame (must be normalized)

    eh::EhPlanManifest plans;
    std::string error = "old";
    eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
    CHECK(eh::build_eh_plan_metadata(inputs, &plans, &error));
    CHECK(error.empty());
    CHECK(plans.functions.empty());
    CHECK(plans.seh4_frames.size() == 7);
    if (plans.seh4_frames.size() == 7) {
        CHECK(plans.seh4_frames[0].frame_anchor_ea == kF1);
        CHECK(plans.seh4_frames[1].frame_anchor_ea == kF2);
        CHECK(plans.seh4_frames[2].frame_anchor_ea == kF3);
        CHECK(plans.seh4_frames[3].frame_anchor_ea == kF4);
        CHECK(plans.seh4_frames[4].frame_anchor_ea == kF5);
        CHECK(plans.seh4_frames[5].frame_anchor_ea == kF6);
        CHECK(plans.seh4_frames[6].frame_anchor_ea == kF7);
    }
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        CHECK(!frame.window.has_window);
    }

    const eh::Seh4FramePlan* p1 = find_frame(plans, kF1);
    const eh::Seh4FramePlan* p2 = find_frame(plans, kF2);
    const eh::Seh4FramePlan* p3 = find_frame(plans, kF3);
    const eh::Seh4FramePlan* p4 = find_frame(plans, kF4);
    const eh::Seh4FramePlan* p5 = find_frame(plans, kF5);
    const eh::Seh4FramePlan* p6 = find_frame(plans, kF6);
    const eh::Seh4FramePlan* p7 = find_frame(plans, kF7);
    CHECK(p1 && p2 && p3 && p4 && p5 && p6 && p7);
    if (!(p1 && p2 && p3 && p4 && p5 && p6 && p7)) {
        return;
    }

    // F1: helper present, table/records/status/count basis copied.
    CHECK(p1->frame_kind == eh::Seh4ScopeFrameKind::PrologueHelper);
    CHECK(p1->scope_table_ea == kT1);
    CHECK(p1->has_table);
    CHECK(p1->table_found);
    CHECK(p1->shared_handler_ea == kSehHandler);
    CHECK(p1->has_prolog_helper);
    CHECK(p1->prolog_helper_ea == kHelper1);
    CHECK(p1->frame_status == eh::Seh4ScopeStatus::Parsed);
    CHECK(p1->frame_rejection == eh::Seh4ScopeRejection::None);
    CHECK(p1->frame_reason.empty());
    CHECK(p1->table_status == eh::Seh4ScopeStatus::Parsed);
    CHECK(p1->table_rejection == eh::Seh4ScopeRejection::None);
    CHECK(p1->table_reason.empty());
    CHECK(p1->scope_count_basis ==
          eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid);
    CHECK(p1->scopes.size() == 2);
    if (p1->scopes.size() == 2) {
        CHECK(p1->scopes[0].index == 0);
        CHECK(p1->scopes[0].record_ea == 0x713014);
        CHECK(p1->scopes[0].enclosing_level == -2);
        CHECK(p1->scopes[0].enclosing_terminal);
        CHECK(p1->scopes[0].filter_ea == 0);
        CHECK(p1->scopes[0].handler_ea == 0x714000);
        CHECK(!p1->scopes[0].filter_present);
        CHECK(p1->scopes[0].kind == eh::Seh4ScopeKind::Cleanup);
        CHECK(p1->scopes[1].index == 1);
        CHECK(p1->scopes[1].record_ea == 0x713020);
        CHECK(p1->scopes[1].enclosing_level == 0);
        CHECK(!p1->scopes[1].enclosing_terminal);
        CHECK(p1->scopes[1].filter_ea == 0x714100);
        CHECK(p1->scopes[1].handler_ea == 0x714200);
        CHECK(p1->scopes[1].filter_present);
        CHECK(p1->scopes[1].kind == eh::Seh4ScopeKind::Filtered);
    }
    CHECK(p1->diagnostics.empty());
    CHECK(p1->prolog_helper_ea != p1->shared_handler_ea);
    CHECK(p1->shared_handler_ea != p1->scopes[0].handler_ea);

    // F2: shared table is copied completely into every referencing frame;
    // helper candidate is uncertain => no helper, diagnostic, no guessing.
    CHECK(p2->scope_table_ea == kT1);
    CHECK(p2->table_found);
    CHECK(p2->scopes.size() == p1->scopes.size());
    if (p2->scopes.size() == p1->scopes.size()) {
        for (std::size_t i = 0; i < p2->scopes.size(); ++i) {
            CHECK(p2->scopes[i].index == p1->scopes[i].index);
            CHECK(p2->scopes[i].record_ea == p1->scopes[i].record_ea);
            CHECK(p2->scopes[i].kind == p1->scopes[i].kind);
            CHECK(p2->scopes[i].handler_ea == p1->scopes[i].handler_ea);
            CHECK(p2->scopes[i].filter_ea == p1->scopes[i].filter_ea);
        }
    }
    CHECK(!p2->has_prolog_helper);
    CHECK(p2->prolog_helper_ea == 0);
    CHECK(has_diagnostic_with_prefix(p2->diagnostics, "seh4_prolog_helper"));

    // F3: frame Parsed but table Uncertain; both statuses are retained and the
    // count basis comes from the table.
    CHECK(p3->frame_status == eh::Seh4ScopeStatus::Parsed);
    CHECK(p3->frame_rejection == eh::Seh4ScopeRejection::None);
    CHECK(p3->table_found);
    CHECK(p3->table_status == eh::Seh4ScopeStatus::Uncertain);
    CHECK(p3->table_rejection == eh::Seh4ScopeRejection::ScopeRecordTruncated);
    CHECK(p3->table_reason == "synthetic uncertain table");
    CHECK(p3->scope_count_basis == eh::Seh4ScopeCountBasis::RecordTruncated);
    CHECK(p3->scopes.size() == 1);
    if (p3->scopes.size() == 1) {
        CHECK(p3->scopes[0].kind == eh::Seh4ScopeKind::Filtered);
        CHECK(p3->scopes[0].handler_ea == 0x714400);
        CHECK(p3->scopes[0].filter_ea == 0x714300);
    }
    CHECK(!p3->has_prolog_helper);
    CHECK(has_diagnostic_with_prefix(p3->diagnostics, "seh4_prolog_helper"));
    CHECK(!p3->diagnostics.empty());

    // F4: inline frame has no prologue helper (no missing-helper diagnostic)
    // and its rejected table is retained without records.
    CHECK(p4->frame_kind == eh::Seh4ScopeFrameKind::Inline);
    CHECK(p4->frame_status == eh::Seh4ScopeStatus::Rejected);
    CHECK(p4->frame_rejection == eh::Seh4ScopeRejection::FrameEvidenceMismatch);
    CHECK(p4->frame_reason == "synthetic rejected frame");
    CHECK(p4->table_found);
    CHECK(p4->table_status == eh::Seh4ScopeStatus::Rejected);
    CHECK(p4->table_rejection == eh::Seh4ScopeRejection::ScopeTableOutsideImage);
    CHECK(p4->table_reason == "synthetic rejected table");
    CHECK(p4->scope_count_basis == eh::Seh4ScopeCountBasis::NotParsed);
    CHECK(p4->scopes.empty());
    CHECK(!p4->has_prolog_helper);
    CHECK(p4->prolog_helper_ea == 0);
    CHECK(!has_diagnostic_with_prefix(p4->diagnostics, "seh4_prolog_helper"));

    // F5: no table; retained with diagnostics, no scope access.
    CHECK(!p5->has_table);
    CHECK(!p5->table_found);
    CHECK(p5->scopes.empty());
    CHECK(!p5->has_prolog_helper);
    CHECK(p5->frame_status == eh::Seh4ScopeStatus::Uncertain);
    CHECK(p5->frame_rejection == eh::Seh4ScopeRejection::FrameMissingMetadataEvidence);
    CHECK(p5->frame_reason == "synthetic missing metadata");
    CHECK(p5->table_status == eh::Seh4ScopeStatus::Rejected);
    CHECK(p5->table_rejection == eh::Seh4ScopeRejection::None);
    CHECK(p5->table_reason.empty());
    CHECK(p5->scope_count_basis == eh::Seh4ScopeCountBasis::NotParsed);
    CHECK(has_diagnostic_with_prefix(p5->diagnostics, "seh4_scope_table_missing"));
    CHECK(has_diagnostic_with_prefix(p5->diagnostics, "seh4_prolog_helper"));

    // F6: invalid table index; no out-of-bounds access, no scopes, success.
    CHECK(p6->has_table);
    CHECK(!p6->table_found);
    CHECK(p6->scopes.empty());
    CHECK(!p6->has_prolog_helper);
    CHECK(has_diagnostic_with_prefix(p6->diagnostics, "seh4_scope_table_index"));
    CHECK(has_diagnostic_with_prefix(p6->diagnostics, "seh4_prolog_helper"));

    // F7: helper present with mismatch diagnostics; frame/table EA mismatch is
    // retained but the table at the valid index is still copied.
    CHECK(p7->has_prolog_helper);
    CHECK(p7->prolog_helper_ea == kHelper7);
    CHECK(p7->table_found);
    CHECK(p7->scopes.size() == 2);
    CHECK(has_diagnostic_with_prefix(p7->diagnostics, "seh4_prolog_helper"));
    CHECK(has_diagnostic_with_prefix(p7->diagnostics, "seh4_scope_table_ea"));

    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        CHECK(std::is_sorted(frame.diagnostics.begin(), frame.diagnostics.end()));
        CHECK(sorted_unique(frame.diagnostics));
        for (const eh::Seh4ScopePlan& scope : frame.scopes) {
            CHECK(scope.kind == (scope.filter_present
                                     ? eh::Seh4ScopeKind::Filtered
                                     : eh::Seh4ScopeKind::Cleanup));
        }
    }

    // Determinism under reversed input order (including the duplicate table,
    // which must be remapped so frame.table_index still selects the right table).
    {
        eh::EhRecognitionManifest rec2 = recognition;
        std::reverse(rec2.candidates.begin(), rec2.candidates.end());
        eh::Seh4ScopeManifest seh42 = seh4;
        // Permute the table vector while remapping each frame's table_index so
        // the input meaning is preserved; this exercises duplicate-table
        // normalization order-independence.
        std::vector<eh::Seh4ScopeTable> reordered;
        reordered.push_back(seh4.tables[3]);
        reordered.push_back(seh4.tables[2]);
        reordered.push_back(seh4.tables[1]);
        reordered.push_back(seh4.tables[0]);
        for (eh::Seh4ScopeTable& table : reordered) {
            std::reverse(table.records.begin(), table.records.end());
        }
        auto remap_table_index = [](u32 old) -> u32 {
            switch (old) {
                case 0:
                    return 3;
                case 1:
                    return 2;
                case 2:
                    return 1;
                case 3:
                    return 0;
                default:
                    return old;
            }
        };
        seh42.tables = reordered;
        for (eh::Seh4ScopeFrame& frame : seh42.frames) {
            frame.table_index = remap_table_index(frame.table_index);
        }
        std::reverse(seh42.frames.begin(), seh42.frames.end());
        eh::EhFuncInfoManifest meta2 = metadata;
        eh::EhPlanManifest plans2;
        std::string error2 = "old";
        eh::EhPlanMetadataInputs inputs2{&rec2, &meta2, &seh42, nullptr};
        CHECK(eh::build_eh_plan_metadata(inputs2, &plans2, &error2));
        CHECK(error2.empty());
        CHECK(serialize_manifest(plans) == serialize_manifest(plans2));
    }
}

// ---------------------------------------------------------------------------
// Synthetic window association fixture.
// ---------------------------------------------------------------------------

constexpr guest_ea kW1 = 0x711000;
constexpr guest_ea kW2 = 0x711010;
constexpr guest_ea kW3 = 0x711020;
constexpr guest_ea kW4 = 0x711030;
constexpr guest_ea kW5 = 0x711040;
constexpr guest_ea kW6 = 0x711050;
constexpr guest_ea kWFiBase = 0x718000;
constexpr guest_ea kS1 = 0x712000;
constexpr guest_ea kS2 = 0x712100;

void build_window_fixture(eh::EhFuncInfoManifest* metadata,
                          eh::Seh4ScopeManifest* seh4) {
    auto add_owner = [metadata](guest_ea anchor, guest_ea fi, u32 n_try) {
        eh::EhFuncInfoRecord record;
        record.funcinfo_ea = fi;
        record.magic = kFuncInfoMagic;
        record.magic_number = kFuncInfoMagic;
        record.n_try_blocks = n_try;
        record.parsed = true;
        metadata->func_infos.push_back(record);
        metadata->owner_candidates.push_back(
            make_owner(anchor, fi, anchor + 0x100, anchor + 0x200,
                       eh::EhPatternKind::CppEhStandardPrologue, true, ""));
    };
    add_owner(kW1, kWFiBase + 0, 1);
    add_owner(kW2, kWFiBase + 1, 0);
    add_owner(kW3, kWFiBase + 2, 1);
    add_owner(kW4, kWFiBase + 3, 0);
    add_owner(kW5, kWFiBase + 4, 1);
    add_owner(kW6, kWFiBase + 5, 1);

    auto add_frame = [seh4](guest_ea anchor) {
        eh::Seh4ScopeFrame frame;
        frame.anchor_ea = anchor;
        frame.kind = eh::Seh4ScopeFrameKind::Inline;
        frame.inline_frame = true;
        frame.handler_ea = kSehHandler;
        frame.scope_table_ea = anchor + 0x100;
        frame.has_table = false;
        frame.status = eh::Seh4ScopeStatus::Uncertain;
        frame.rejection = eh::Seh4ScopeRejection::FrameScopeTableMissing;
        frame.reason = "synthetic window-only frame";
        frame.has_recognition_evidence = true;
        seh4->frames.push_back(frame);
    };
    add_frame(kS1);
    add_frame(kS2);
}

void test_synthetic_windows() {
    eh::EhRecognitionManifest recognition;
    eh::EhFuncInfoManifest metadata;
    eh::Seh4ScopeManifest seh4;
    build_window_fixture(&metadata, &seh4);

    eh::EhWindowManifest windows;
    // W1: matching CxxTryOwner, unsorted/duplicate sources, duplicate record.
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kW1, kWFiBase + 0,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW1,
        {eh::EhStartSource::S2Target, eh::EhStartSource::ProductEntry,
         eh::EhStartSource::S2Target},
        1));
    windows.windows.push_back(windows.windows.back());
    // W2: cleanup-only plan with a TryOwner window kind => conflict, no mount.
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kW2, kWFiBase + 1,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW2,
        {eh::EhStartSource::S2Target}, 0));
    // W3: only HandlerStub/Seh4Frame windows and a window for a different
    // FuncInfo => no Cxx match (handler-stub/SEH4 kinds never attach to Cxx).
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::HandlerStub, kW3, kWFiBase + 2,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW3,
        {eh::EhStartSource::S6EntryCandidate}, 0));
    windows.windows.push_back(make_seh4_window(
        eh::EhWindowKind::Seh4Frame, kW3, eh::EhWindowStatus::Candidate,
        eh::EhWindowMappingRule::ExactStart, kW3,
        {eh::EhStartSource::ProductEntry}, 0));
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kW3, 0x799999,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW3,
        {eh::EhStartSource::S2Target}, 0));
    // W4: cleanup-only owner with CxxCleanupOwner Ambiguous window.
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxCleanupOwner, kW4, kWFiBase + 3,
        eh::EhWindowStatus::Ambiguous,
        eh::EhWindowMappingRule::NearestPrecedingStart, kW1,
        {eh::EhStartSource::S6EntryCandidate, eh::EhStartSource::S3TFnptr}, 2));
    // W5: try owner with CxxUnknownOwner => kind/role conflict.
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxUnknownOwner, kW5, kWFiBase + 4,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW5,
        {eh::EhStartSource::S2Target}, 0));
    // W6: window for a different FuncInfo at the same anchor => no match.
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kW6, 0x799998,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kW6,
        {eh::EhStartSource::S2Target}, 0));
    // SEH4: S1 has a matching Seh4Frame window; S2 only has a Cxx window.
    windows.windows.push_back(make_seh4_window(
        eh::EhWindowKind::Seh4Frame, kS1, eh::EhWindowStatus::Candidate,
        eh::EhWindowMappingRule::ExactStart, kS1,
        {eh::EhStartSource::ProductEntry, eh::EhStartSource::ProductEntry}, 0));
    windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kS2, 0,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart, kS2,
        {eh::EhStartSource::S2Target}, 0));

    eh::EhPlanManifest plans;
    std::string error = "old";
    eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, &windows};
    CHECK(eh::build_eh_plan_metadata(inputs, &plans, &error));
    CHECK(error.empty());
    CHECK(plans.functions.size() == 6);
    CHECK(plans.seh4_frames.size() == 2);

    const eh::EhFunctionPlan* w1 = find_function(plans, kW1);
    const eh::EhFunctionPlan* w2 = find_function(plans, kW2);
    const eh::EhFunctionPlan* w3 = find_function(plans, kW3);
    const eh::EhFunctionPlan* w4 = find_function(plans, kW4);
    const eh::EhFunctionPlan* w5 = find_function(plans, kW5);
    const eh::EhFunctionPlan* w6 = find_function(plans, kW6);
    CHECK(w1 && w2 && w3 && w4 && w5 && w6);
    if (!(w1 && w2 && w3 && w4 && w5 && w6)) {
        return;
    }

    CHECK(w1->window.has_window);
    CHECK(w1->window.window_kind == eh::EhWindowKind::CxxTryOwner);
    CHECK(w1->window.window_status == eh::EhWindowStatus::Candidate);
    CHECK(w1->window.mapping_rule == eh::EhWindowMappingRule::ExactStart);
    CHECK(w1->window.window_anchor_ea == kW1);
    CHECK(w1->window.candidate_start_ea == kW1);
    CHECK(w1->window.preceding_start_count == 1);
    CHECK(w1->window.candidate_start_sources.size() == 2);
    if (w1->window.candidate_start_sources.size() == 2) {
        CHECK(w1->window.candidate_start_sources[0] == eh::EhStartSource::ProductEntry);
        CHECK(w1->window.candidate_start_sources[1] == eh::EhStartSource::S2Target);
    }
    CHECK(sources_sorted_unique(w1->window.candidate_start_sources));

    // W2 role/kind conflict: not mounted, diagnostic retained.
    CHECK(!w2->window.has_window);
    CHECK(has_diagnostic_with_prefix(w2->diagnostics, "window_kind_role_conflict"));

    // W3: HandlerStub/Seh4Frame/different-FuncInfo windows never mount on Cxx.
    CHECK(!w3->window.has_window);
    CHECK(!has_diagnostic_with_prefix(w3->diagnostics, "window_kind_role_conflict"));

    // W4: Ambiguous is copied as candidate evidence only, never as ownership.
    CHECK(w4->window.has_window);
    CHECK(w4->window.window_kind == eh::EhWindowKind::CxxCleanupOwner);
    CHECK(w4->window.window_status == eh::EhWindowStatus::Ambiguous);
    CHECK(w4->window.mapping_rule ==
          eh::EhWindowMappingRule::NearestPrecedingStart);
    CHECK(w4->window.window_anchor_ea == kW4);
    CHECK(w4->window.candidate_start_ea == kW1);
    CHECK(w4->window.preceding_start_count == 2);
    CHECK(w4->window.candidate_start_sources.size() == 2);
    if (w4->window.candidate_start_sources.size() == 2) {
        CHECK(w4->window.candidate_start_sources[0] == eh::EhStartSource::S3TFnptr);
        CHECK(w4->window.candidate_start_sources[1] ==
              eh::EhStartSource::S6EntryCandidate);
    }

    CHECK(!w5->window.has_window);
    CHECK(has_diagnostic_with_prefix(w5->diagnostics, "window_kind_role_conflict"));
    CHECK(!w6->window.has_window);

    const eh::Seh4FramePlan* s1 = find_frame(plans, kS1);
    const eh::Seh4FramePlan* s2 = find_frame(plans, kS2);
    CHECK(s1 && s2);
    if (s1 && s2) {
        CHECK(s1->window.has_window);
        CHECK(s1->window.window_kind == eh::EhWindowKind::Seh4Frame);
        CHECK(s1->window.window_status == eh::EhWindowStatus::Candidate);
        CHECK(s1->window.mapping_rule == eh::EhWindowMappingRule::ExactStart);
        CHECK(s1->window.window_anchor_ea == kS1);
        CHECK(s1->window.candidate_start_ea == kS1);
        CHECK(s1->window.candidate_start_sources.size() == 1);
        if (s1->window.candidate_start_sources.size() == 1) {
            CHECK(s1->window.candidate_start_sources[0] ==
                  eh::EhStartSource::ProductEntry);
        }
        CHECK(!s2->window.has_window);
    }

    // windows == nullptr and empty window manifest => every has_window false.
    {
        eh::EhPlanManifest no_window_plans;
        eh::EhPlanMetadataInputs no_windows_inputs{&recognition, &metadata, &seh4,
                                                   nullptr};
        CHECK(eh::build_eh_plan_metadata(no_windows_inputs, &no_window_plans,
                                          &error));
        CHECK(error.empty());
        for (const eh::EhFunctionPlan& plan : no_window_plans.functions) {
            CHECK(!plan.window.has_window);
        }
        for (const eh::Seh4FramePlan& frame : no_window_plans.seh4_frames) {
            CHECK(!frame.window.has_window);
        }
        eh::EhWindowManifest empty_windows;
        eh::EhPlanManifest empty_window_plans;
        eh::EhPlanMetadataInputs empty_windows_inputs{&recognition, &metadata,
                                                      &seh4, &empty_windows};
        CHECK(eh::build_eh_plan_metadata(empty_windows_inputs,
                                          &empty_window_plans, &error));
        CHECK(error.empty());
        for (const eh::EhFunctionPlan& plan : empty_window_plans.functions) {
            CHECK(!plan.window.has_window);
        }
        for (const eh::Seh4FramePlan& frame : empty_window_plans.seh4_frames) {
            CHECK(!frame.window.has_window);
        }
    }

    // Determinism under reversed inputs (window order must not matter).
    {
        eh::EhWindowManifest windows2 = windows;
        std::reverse(windows2.windows.begin(), windows2.windows.end());
        eh::EhFuncInfoManifest metadata2 = metadata;
        std::reverse(metadata2.func_infos.begin(), metadata2.func_infos.end());
        std::reverse(metadata2.owner_candidates.begin(),
                     metadata2.owner_candidates.end());
        eh::Seh4ScopeManifest seh42 = seh4;
        std::reverse(seh42.frames.begin(), seh42.frames.end());
        eh::EhPlanManifest plans2;
        std::string error2 = "old";
        eh::EhPlanMetadataInputs inputs2{&recognition, &metadata2, &seh42,
                                         &windows2};
        CHECK(eh::build_eh_plan_metadata(inputs2, &plans2, &error2));
        CHECK(error2.empty());
        CHECK(serialize_manifest(plans) == serialize_manifest(plans2));
    }
}

// ---------------------------------------------------------------------------
// Conflict / duplicate normalization.
// ---------------------------------------------------------------------------

void expect_hard_failure(const eh::EhPlanMetadataInputs& inputs) {
    eh::EhPlanManifest out;
    eh::EhFunctionPlan sentinel;
    sentinel.owner_candidate_anchor_ea = 0x7DEAD000;
    out.functions.push_back(sentinel);
    eh::Seh4FramePlan sentinel2;
    sentinel2.frame_anchor_ea = 0x7BEEF000;
    out.seh4_frames.push_back(sentinel2);
    std::string error = "old";
    CHECK(!eh::build_eh_plan_metadata(inputs, &out, &error));
    CHECK(!error.empty());
    CHECK(out.functions.empty());
    CHECK(out.seh4_frames.empty());
}

struct ConflictBase {
    eh::EhRecognitionManifest recognition;
    eh::EhFuncInfoManifest metadata;
    eh::Seh4ScopeManifest seh4;
    eh::EhWindowManifest windows;
    std::string base_serialized;
};

constexpr guest_ea kConfOwner = 0x720000;
constexpr guest_ea kConfFi = 0x720100;
constexpr guest_ea kConfUnwindAction = 0x720200;
constexpr guest_ea kConfHandler = 0x720300;
constexpr guest_ea kConfTable = 0x721000;
constexpr guest_ea kConfFrame = 0x722000;
constexpr guest_ea kConfSehHandler = 0x723000;
constexpr guest_ea kConfHelper = 0x724000;

void build_conflict_base(ConflictBase* base) {
    base->recognition.candidates.push_back(
        make_seh4_helper_candidate(kConfFrame,
                                   eh::EhCandidateStatus::PatternCandidate, true,
                                   kConfHelper, true, kConfTable, true,
                                   kConfSehHandler));

    eh::EhFuncInfoRecord fi;
    fi.funcinfo_ea = kConfFi;
    fi.magic = kFuncInfoMagic;
    fi.magic_number = kFuncInfoMagic;
    fi.n_try_blocks = 1;
    fi.parsed = true;
    base->metadata.func_infos.push_back(fi);
    base->metadata.owner_candidates.push_back(
        make_owner(kConfOwner, kConfFi, kConfOwner + 0x100,
                   kConfOwner + 0x200, eh::EhPatternKind::CppEhStandardPrologue,
                   true, ""));
    base->metadata.unwind_entries.push_back(
        make_unwind(kConfFi, 0, -1, kConfUnwindAction, true));
    base->metadata.try_blocks.push_back(make_try(kConfFi, 0, 1, 2, 3, 1, 0x720400));
    base->metadata.handlers.push_back(
        make_handler(kConfFi, 0, 0, 0x730000, 8, 0x740000, 0, kConfHandler, false));

    eh::Seh4ScopeTable table;
    table.scope_table_ea = kConfTable;
    table.status = eh::Seh4ScopeStatus::Parsed;
    table.count_basis = eh::Seh4ScopeCountBasis::ValidatedPrefixUntilInvalid;
    table.records.push_back(
        make_scope_record(kConfTable, kConfTable + 0x14, 0, -2, true, 0,
                          0x731000, false));
    base->seh4.tables.push_back(table);
    eh::Seh4ScopeFrame frame;
    frame.anchor_ea = kConfFrame;
    frame.kind = eh::Seh4ScopeFrameKind::PrologueHelper;
    frame.scope_table_ea = kConfTable;
    frame.handler_ea = kConfSehHandler;
    frame.has_recognition_evidence = true;
    frame.has_metadata_evidence = true;
    frame.status = eh::Seh4ScopeStatus::Parsed;
    frame.has_table = true;
    frame.table_index = 0;
    base->seh4.frames.push_back(frame);

    base->windows.windows.push_back(make_cxx_window(
        eh::EhWindowKind::CxxTryOwner, kConfOwner, kConfFi,
        eh::EhWindowStatus::Candidate, eh::EhWindowMappingRule::ExactStart,
        kConfOwner, {eh::EhStartSource::S2Target}, 0));
}

void test_conflicts() {
    ConflictBase base;
    build_conflict_base(&base);
    {
        eh::EhPlanManifest ok;
        std::string error = "old";
        eh::EhPlanMetadataInputs inputs{&base.recognition, &base.metadata,
                                        &base.seh4, &base.windows};
        CHECK(eh::build_eh_plan_metadata(inputs, &ok, &error));
        CHECK(error.empty());
        CHECK(ok.functions.size() == 1);
        CHECK(ok.seh4_frames.size() == 1);
        base.base_serialized = serialize_manifest(ok);
    }

    // Identical duplicates are normalized to the same plan.
    {
        ConflictBase dup = base;
        dup.metadata.func_infos.push_back(dup.metadata.func_infos[0]);
        dup.metadata.owner_candidates.push_back(dup.metadata.owner_candidates[0]);
        dup.metadata.unwind_entries.push_back(dup.metadata.unwind_entries[0]);
        dup.metadata.try_blocks.push_back(dup.metadata.try_blocks[0]);
        dup.metadata.handlers.push_back(dup.metadata.handlers[0]);
        dup.seh4.tables.push_back(dup.seh4.tables[0]);
        dup.seh4.frames.push_back(dup.seh4.frames[0]);
        dup.windows.windows.push_back(dup.windows.windows[0]);
        dup.recognition.candidates.push_back(dup.recognition.candidates[0]);
        eh::EhPlanManifest out;
        std::string error = "old";
        eh::EhPlanMetadataInputs inputs{&dup.recognition, &dup.metadata,
                                        &dup.seh4, &dup.windows};
        CHECK(eh::build_eh_plan_metadata(inputs, &out, &error));
        CHECK(error.empty());
        CHECK(serialize_manifest(out) == base.base_serialized);
    }

    // Conflicting owner at the same anchor.
    {
        ConflictBase bad = base;
        eh::EhOwnerCandidate other = bad.metadata.owner_candidates[0];
        other.handler_stub_ea += 0x10;
        bad.metadata.owner_candidates.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting FuncInfo at the same EA.
    {
        ConflictBase bad = base;
        eh::EhFuncInfoRecord other = bad.metadata.func_infos[0];
        other.magic_number = 0x19930521u;
        bad.metadata.func_infos.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting unwind entry at the same (funcinfo, index).
    {
        ConflictBase bad = base;
        eh::EhUnwindMapEntry other = bad.metadata.unwind_entries[0];
        other.action_ea += 0x10;
        bad.metadata.unwind_entries.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting try block at the same (funcinfo, index).
    {
        ConflictBase bad = base;
        eh::EhTryBlockRecord other = bad.metadata.try_blocks[0];
        other.catch_high += 1;
        bad.metadata.try_blocks.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting handler at the same (funcinfo, try, handler) key.
    {
        ConflictBase bad = base;
        eh::EhHandlerRecord other = bad.metadata.handlers[0];
        other.address_of_handler_ea += 0x10;
        bad.metadata.handlers.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting SEH4 frame at the same anchor.
    {
        ConflictBase bad = base;
        eh::Seh4ScopeFrame other = bad.seh4.frames[0];
        other.handler_ea += 0x10;
        bad.seh4.frames.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting SEH4 table at the same EA.
    {
        ConflictBase bad = base;
        eh::Seh4ScopeTable other = bad.seh4.tables[0];
        other.status = eh::Seh4ScopeStatus::Uncertain;
        bad.seh4.tables.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
    // Conflicting window at the same (kind, anchor, funcinfo) key.
    {
        ConflictBase bad = base;
        eh::EhWindowCandidate other = bad.windows.windows[0];
        other.status = eh::EhWindowStatus::Ambiguous;
        bad.windows.windows.push_back(other);
        eh::EhPlanMetadataInputs inputs{&bad.recognition, &bad.metadata,
                                        &bad.seh4, &bad.windows};
        expect_hard_failure(inputs);
    }
}

// ---------------------------------------------------------------------------
// Invalid input contract.
// ---------------------------------------------------------------------------

void test_invalid_inputs() {
    eh::EhRecognitionManifest recognition;
    eh::EhFuncInfoManifest metadata;
    eh::Seh4ScopeManifest seh4;
    eh::EhPlanManifest out;

    // All-empty manifests succeed with empty vectors.
    {
        std::string error = "old";
        eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
        CHECK(eh::build_eh_plan_metadata(inputs, &out, &error));
        CHECK(error.empty());
        CHECK(out.functions.empty());
        CHECK(out.seh4_frames.empty());
    }
    // error == nullptr is allowed on success and failure.
    {
        eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
        CHECK(eh::build_eh_plan_metadata(inputs, &out, nullptr));
        CHECK(out.functions.empty());
        eh::EhPlanMetadataInputs missing{nullptr, &metadata, &seh4, nullptr};
        CHECK(!eh::build_eh_plan_metadata(missing, &out, nullptr));
        CHECK(out.functions.empty());
        CHECK(out.seh4_frames.empty());
    }
    // out == nullptr is a hard error; error allowed to be null.
    {
        std::string error = "old";
        eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
        CHECK(!eh::build_eh_plan_metadata(inputs, nullptr, &error));
        CHECK(!error.empty());
        CHECK(!eh::build_eh_plan_metadata(inputs, nullptr, nullptr));
    }
    // Each required manifest is mandatory.
    {
        eh::EhPlanMetadataInputs no_rec{nullptr, &metadata, &seh4, nullptr};
        expect_hard_failure(no_rec);
        eh::EhPlanMetadataInputs no_meta{&recognition, nullptr, &seh4, nullptr};
        expect_hard_failure(no_meta);
        eh::EhPlanMetadataInputs no_seh4{&recognition, &metadata, nullptr, nullptr};
        expect_hard_failure(no_seh4);
    }
}

// ---------------------------------------------------------------------------
// Real AGE asset path: existing 06 loader/parser chain -> metadata plan.
// EAs below are only probe identity locators, never builder rules.
// ---------------------------------------------------------------------------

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
    eh::EhPlanMetadataInputs inputs{&recognition, &metadata, &seh4, nullptr};
    if (!eh::build_eh_plan_metadata(inputs, &plans, &error)) {
        std::fprintf(stderr, "FAIL: plan build failed: %s\n", error.c_str());
        ++g_failures;
        return;
    }

    // windows == nullptr => every plan/frame reports has_window == false.
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        CHECK(!plan.window.has_window);
    }
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        CHECK(!frame.window.has_window);
    }

    // Locate the WinMain C++ EH owner / FuncInfo by identity EAs only.
    constexpr guest_ea kWinMainAnchor = 0x4BA893;
    constexpr guest_ea kWinMainFuncInfo = 0x54AB0C;
    const eh::EhOwnerCandidate* owner = nullptr;
    for (const eh::EhOwnerCandidate& candidate : metadata.owner_candidates) {
        if (candidate.registration_anchor_ea == kWinMainAnchor &&
            candidate.funcinfo_ea == kWinMainFuncInfo) {
            owner = &candidate;
            break;
        }
    }
    CHECK(owner != nullptr);
    const eh::EhFuncInfoRecord* fi = nullptr;
    for (const eh::EhFuncInfoRecord& record : metadata.func_infos) {
        if (record.funcinfo_ea == kWinMainFuncInfo) {
            fi = &record;
            break;
        }
    }
    CHECK(fi != nullptr);
    if (owner == nullptr || fi == nullptr) {
        return;
    }

    std::vector<const eh::EhFunctionPlan*> winmain_plans;
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        if (plan.owner_candidate_anchor_ea == kWinMainAnchor &&
            plan.funcinfo_ea == kWinMainFuncInfo) {
            winmain_plans.push_back(&plan);
        }
    }
    CHECK(!winmain_plans.empty());
    if (winmain_plans.empty()) {
        return;
    }

    const bool fi_effectively_parsed =
        fi->parsed && fi->rejection == eh::EhMetadataRejection::None &&
        fi->reason.empty();
    const eh::EhPlanFunctionRole expected_role =
        owner->resolved && fi_effectively_parsed
            ? (fi->n_try_blocks > 0 ? eh::EhPlanFunctionRole::CxxTryCatch
                                    : eh::EhPlanFunctionRole::CxxCleanupOnly)
            : eh::EhPlanFunctionRole::CxxUnknown;

    // Expected funclet EAs and handler ordering come from the input manifests.
    std::vector<eh::EhUnwindMapEntry> fi_unwind;
    for (const eh::EhUnwindMapEntry& entry : metadata.unwind_entries) {
        if (entry.funcinfo_ea == kWinMainFuncInfo) {
            fi_unwind.push_back(entry);
        }
    }
    std::sort(fi_unwind.begin(), fi_unwind.end(),
              [](const eh::EhUnwindMapEntry& l, const eh::EhUnwindMapEntry& r) {
                  return l.index < r.index;
              });
    std::vector<eh::EhTryBlockRecord> fi_tries;
    for (const eh::EhTryBlockRecord& try_block : metadata.try_blocks) {
        if (try_block.funcinfo_ea == kWinMainFuncInfo) {
            fi_tries.push_back(try_block);
        }
    }
    std::sort(fi_tries.begin(), fi_tries.end(),
              [](const eh::EhTryBlockRecord& l,
                 const eh::EhTryBlockRecord& r) { return l.index < r.index; });
    std::vector<eh::EhHandlerRecord> fi_handlers;
    for (const eh::EhHandlerRecord& handler : metadata.handlers) {
        if (handler.funcinfo_ea == kWinMainFuncInfo) {
            fi_handlers.push_back(handler);
        }
    }
    std::sort(fi_handlers.begin(), fi_handlers.end(),
              [](const eh::EhHandlerRecord& l, const eh::EhHandlerRecord& r) {
                  if (l.try_block_index != r.try_block_index) {
                      return l.try_block_index < r.try_block_index;
                  }
                  return l.handler_index < r.handler_index;
              });

    // Build the cross-owner shared-anchor map from the output plans to check
    // the shared_owner_candidate_anchors relation without hardcoded lists.
    std::map<std::pair<int, guest_ea>, std::set<guest_ea>> funclet_owners;
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        for (const eh::FuncletPlan& funclet : plan.funclets) {
            funclet_owners[{static_cast<int>(funclet.kind), funclet.ea}].insert(
                plan.owner_candidate_anchor_ea);
        }
    }
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        for (const eh::FuncletPlan& funclet : plan.funclets) {
            std::set<guest_ea> expected =
                funclet_owners[{static_cast<int>(funclet.kind), funclet.ea}];
            expected.erase(plan.owner_candidate_anchor_ea);
            CHECK(funclet.shared_owner_candidate_anchors.size() == expected.size());
            for (guest_ea anchor : expected) {
                CHECK(std::find(funclet.shared_owner_candidate_anchors.begin(),
                                funclet.shared_owner_candidate_anchors.end(),
                                anchor) !=
                      funclet.shared_owner_candidate_anchors.end());
            }
            CHECK(funclet.owner_candidate_anchor_ea ==
                  plan.owner_candidate_anchor_ea);
        }
    }

    // Every input owner candidate with the WinMain FuncInfo has one plan with
    // the same owner fields and the same FI data (shared-FI expansion).
    std::vector<const eh::EhOwnerCandidate*> fi_owners;
    for (const eh::EhOwnerCandidate& candidate : metadata.owner_candidates) {
        if (candidate.funcinfo_ea == kWinMainFuncInfo) {
            fi_owners.push_back(&candidate);
        }
    }
    std::vector<const eh::EhFunctionPlan*> fi_plans;
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        if (plan.funcinfo_ea == kWinMainFuncInfo) {
            fi_plans.push_back(&plan);
        }
    }
    CHECK(fi_plans.size() == fi_owners.size());

    for (const eh::EhFunctionPlan* plan : fi_plans) {
        const eh::EhOwnerCandidate* matching_owner = nullptr;
        for (const eh::EhOwnerCandidate* candidate : fi_owners) {
            if (candidate->registration_anchor_ea ==
                plan->owner_candidate_anchor_ea) {
                matching_owner = candidate;
                break;
            }
        }
        CHECK(matching_owner != nullptr);
        if (matching_owner == nullptr) {
            continue;
        }
        CHECK(plan->owner_resolved == matching_owner->resolved);
        CHECK(plan->owner_reason == matching_owner->reason);
        CHECK(plan->funcinfo_ea == matching_owner->funcinfo_ea);
        CHECK(plan->registration_kind == matching_owner->registration_kind);
        CHECK(plan->registered_handler_ea == matching_owner->registered_handler_ea);
        CHECK(plan->handler_stub_ea == matching_owner->handler_stub_ea);
        CHECK(plan->funcinfo_record_found);
        CHECK(plan->funcinfo_parsed == fi_effectively_parsed);
        CHECK(plan->role == expected_role);
        CHECK(plan->magic_number == fi->magic_number);
        CHECK(plan->bbt_flags == fi->bbt_flags);
        CHECK(plan->max_state == fi->max_state);
        CHECK(plan->eh_flags == fi->eh_flags);
        CHECK(plan->metadata_rejection == fi->rejection);
        CHECK(plan->metadata_reason == fi->reason);

        if (fi_effectively_parsed) {
            CHECK(plan->unwind.size() == fi_unwind.size());
            if (plan->unwind.size() == fi_unwind.size()) {
                for (std::size_t i = 0; i < fi_unwind.size(); ++i) {
                    CHECK(plan->unwind[i].index == fi_unwind[i].index);
                    CHECK(plan->unwind[i].to_state == fi_unwind[i].to_state);
                    CHECK(plan->unwind[i].action_ea == fi_unwind[i].action_ea);
                    CHECK(plan->unwind[i].has_action ==
                          (fi_unwind[i].action_ea != 0));
                    CHECK(plan->unwind[i].action_executable ==
                          fi_unwind[i].action_executable);
                }
            }
            CHECK(plan->tries.size() == fi_tries.size());
            if (plan->tries.size() == fi_tries.size()) {
                for (std::size_t i = 0; i < fi_tries.size(); ++i) {
                    CHECK(plan->tries[i].index == fi_tries[i].index);
                    CHECK(plan->tries[i].try_low == fi_tries[i].try_low);
                    CHECK(plan->tries[i].try_high == fi_tries[i].try_high);
                    CHECK(plan->tries[i].catch_high == fi_tries[i].catch_high);
                }
            }
            // Handlers, in (try_block_index, handler_index) order.
            std::vector<const eh::EhHandlerPlan*> plan_handlers;
            for (const eh::EhTryPlan& try_plan : plan->tries) {
                for (const eh::EhHandlerPlan& handler : try_plan.handlers) {
                    plan_handlers.push_back(&handler);
                }
            }
            CHECK(plan_handlers.size() == fi_handlers.size());
            if (plan_handlers.size() == fi_handlers.size()) {
                for (std::size_t i = 0; i < fi_handlers.size(); ++i) {
                    const eh::EhHandlerRecord& source = fi_handlers[i];
                    const eh::EhHandlerPlan& handler = *plan_handlers[i];
                    CHECK(handler.adjectives == source.adjectives);
                    CHECK(handler.handler_type_ea == source.handler_type_ea);
                    CHECK(handler.type_descriptor_ea == source.type_descriptor_ea);
                    CHECK(handler.disp_catch_obj == source.disp_catch_obj);
                    CHECK(handler.address_of_handler_ea ==
                          source.address_of_handler_ea);
                    CHECK(handler.catch_all == source.catch_all);
                    CHECK(handler.is_std_dotdot ==
                          ((source.adjectives & 0x40u) != 0));
                }
            }
            // Every non-zero handler address and unwind action is a funclet of
            // the right kind; the glue fields never are.
            for (const eh::EhHandlerRecord& handler : fi_handlers) {
                if (handler.address_of_handler_ea != 0) {
                    CHECK(find_funclet(*plan, eh::FuncletKind::Handler,
                                       handler.address_of_handler_ea) != nullptr);
                }
            }
            for (const eh::EhUnwindMapEntry& entry : fi_unwind) {
                if (entry.action_ea != 0) {
                    CHECK(find_funclet(*plan, eh::FuncletKind::UnwindAction,
                                       entry.action_ea) != nullptr);
                }
            }
            if (plan->registered_handler_ea != 0 ||
                plan->handler_stub_ea != 0) {
                CHECK(!has_any_funclet_ea(*plan, plan->registered_handler_ea));
                CHECK(!has_any_funclet_ea(*plan, plan->handler_stub_ea));
            }
        }
    }

    // Handler identity 0x4BB564 (probe locator) is a catch-all copied from the
    // input manifest; its catch-all/disp facts are checked as a relationship.
    const eh::EhHandlerRecord* catch_all_source = nullptr;
    for (const eh::EhHandlerRecord& handler : fi_handlers) {
        if (handler.address_of_handler_ea == 0x4BB564) {
            catch_all_source = &handler;
            break;
        }
    }
    CHECK(catch_all_source != nullptr);
    if (catch_all_source != nullptr) {
        CHECK(catch_all_source->catch_all);
        CHECK(catch_all_source->disp_catch_obj == 0);
        for (const eh::EhFunctionPlan* plan : fi_plans) {
            const eh::EhHandlerPlan* handler =
                find_handler_by_address(*plan, 0x4BB564);
            CHECK(handler != nullptr);
            if (handler != nullptr) {
                CHECK(handler->catch_all == catch_all_source->catch_all);
                CHECK(handler->disp_catch_obj == catch_all_source->disp_catch_obj);
                CHECK(handler->adjectives == catch_all_source->adjectives);
                CHECK(handler->handler_type_ea ==
                      catch_all_source->handler_type_ea);
                CHECK(handler->type_descriptor_ea ==
                      catch_all_source->type_descriptor_ea);
                CHECK(handler->is_std_dotdot ==
                      ((catch_all_source->adjectives & 0x40u) != 0));
            }
        }
    }

    // SEH4 plan for the startup frame (0x4EDA71 / 0x54C858 as locators).
    constexpr guest_ea kSeh4FrameAnchor = 0x4EDA71;
    constexpr guest_ea kSeh4TableEa = 0x54C858;
    const eh::Seh4ScopeFrame* seh4_source = nullptr;
    for (const eh::Seh4ScopeFrame& frame : seh4.frames) {
        if (frame.anchor_ea == kSeh4FrameAnchor &&
            frame.scope_table_ea == kSeh4TableEa) {
            seh4_source = &frame;
            break;
        }
    }
    CHECK(seh4_source != nullptr);
    const eh::Seh4FramePlan* seh4_plan = find_frame(plans, kSeh4FrameAnchor);
    CHECK(seh4_plan != nullptr);
    if (seh4_source != nullptr && seh4_plan != nullptr) {
        CHECK(seh4_plan->scope_table_ea == seh4_source->scope_table_ea);
        CHECK(seh4_plan->frame_kind == seh4_source->kind);
        CHECK(seh4_plan->shared_handler_ea == seh4_source->handler_ea);
        CHECK(seh4_plan->has_table == seh4_source->has_table);
        CHECK(seh4_plan->frame_status == seh4_source->status);
        CHECK(seh4_plan->frame_rejection == seh4_source->rejection);
        CHECK(seh4_plan->frame_reason == seh4_source->reason);

        if (seh4_source->has_table &&
            seh4_source->table_index < seh4.tables.size()) {
            const eh::Seh4ScopeTable& table =
                seh4.tables[seh4_source->table_index];
            CHECK(seh4_plan->table_found);
            CHECK(seh4_plan->table_status == table.status);
            CHECK(seh4_plan->table_rejection == table.rejection);
            CHECK(seh4_plan->table_reason == table.reason);
            CHECK(seh4_plan->scope_count_basis == table.count_basis);
            CHECK(seh4_plan->scopes.size() == table.records.size());
            if (seh4_plan->scopes.size() == table.records.size()) {
                for (std::size_t i = 0; i < table.records.size(); ++i) {
                    const eh::Seh4ScopeRecord& record = table.records[i];
                    const eh::Seh4ScopePlan& scope = seh4_plan->scopes[i];
                    CHECK(scope.index == record.index);
                    CHECK(scope.record_ea == record.record_ea);
                    CHECK(scope.enclosing_level == record.enclosing_level);
                    CHECK(scope.enclosing_terminal == record.enclosing_terminal);
                    CHECK(scope.filter_ea == record.filter_ea);
                    CHECK(scope.handler_ea == record.handler_ea);
                    CHECK(scope.filter_present == record.filter_present);
                    CHECK(scope.kind ==
                          (record.filter_present ? eh::Seh4ScopeKind::Filtered
                                                 : eh::Seh4ScopeKind::Cleanup));
                }
            }
        } else {
            CHECK(!seh4_plan->table_found);
            CHECK(seh4_plan->scopes.empty());
        }

        // Prologue helper comes from the same-anchor accepted recognition
        // candidate's transfer target; inline frames have none.
        const eh::EhCandidate* helper_candidate = nullptr;
        for (const eh::EhCandidate& candidate : recognition.candidates) {
            if (candidate.ea == kSeh4FrameAnchor &&
                candidate.kind == eh::EhPatternKind::Seh4PrologueHelperCall &&
                candidate.status == eh::EhCandidateStatus::PatternCandidate &&
                candidate.has_transfer_target) {
                helper_candidate = &candidate;
                break;
            }
        }
        if (seh4_source->kind == eh::Seh4ScopeFrameKind::PrologueHelper) {
            if (helper_candidate != nullptr) {
                CHECK(seh4_plan->has_prolog_helper);
                CHECK(seh4_plan->prolog_helper_ea ==
                      helper_candidate->transfer_target_ea);
            } else {
                CHECK(!seh4_plan->has_prolog_helper);
                CHECK(seh4_plan->prolog_helper_ea == 0);
            }
        } else {
            CHECK(!seh4_plan->has_prolog_helper);
            CHECK(seh4_plan->prolog_helper_ea == 0);
        }
    }

    // Cxx/SEH4 separation relations over the whole output.
    for (const eh::EhFunctionPlan& plan : plans.functions) {
        for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
            CHECK(plan.owner_candidate_anchor_ea != frame.frame_anchor_ea);
            CHECK(plan.funcinfo_ea != frame.scope_table_ea);
        }
        for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
            for (const eh::Seh4ScopePlan& scope : frame.scopes) {
                if (scope.handler_ea != 0) {
                    CHECK(!has_any_funclet_ea(plan, scope.handler_ea));
                }
                if (scope.filter_ea != 0) {
                    CHECK(!has_any_funclet_ea(plan, scope.filter_ea));
                }
                if (frame.shared_handler_ea != 0) {
                    CHECK(!has_any_funclet_ea(plan, frame.shared_handler_ea));
                }
            }
        }
        // The Cxx handler EA located above must not be a SEH4 scope handler or
        // filter (0x4BB564 is an identity locator, not a builder rule).
        for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
            for (const eh::Seh4ScopePlan& scope : frame.scopes) {
                CHECK(scope.handler_ea != 0x4BB564);
                CHECK(scope.filter_ea != 0x4BB564);
            }
        }
    }
    for (const eh::Seh4FramePlan& frame : plans.seh4_frames) {
        for (const eh::EhFunctionPlan& plan : plans.functions) {
            CHECK(frame.frame_anchor_ea != plan.owner_candidate_anchor_ea);
        }
    }

    std::printf(
        "[eh-plans-real] functions=%zu winmain_plans=%zu seh4_frames=%zu "
        "seh4_scopes=%zu\n",
        plans.functions.size(), winmain_plans.size(), plans.seh4_frames.size(),
        seh4_plan != nullptr ? seh4_plan->scopes.size() : 0u);
}

}  // namespace

int main(int argc, char** argv) {
    std::string asset_path;
    if (argc > 1) {
        asset_path = argv[1];
    }

    test_synthetic_cxx();
    test_synthetic_seh4();
    test_synthetic_windows();
    test_conflicts();
    test_invalid_inputs();

    if (!asset_path.empty()) {
        test_real(asset_path);
    } else {
        std::printf("[eh-plans] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("age_engine_06_eh_plans_probe: ok\n");
    return 0;
}
