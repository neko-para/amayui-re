// Module 06 C++ EH + SEH4 EH window / owner candidate manifest first-slice
// probe (E1/S0-1 precursor). Synthetic fixtures assert the mechanical
// anchor -> candidate-start rule, per-EA/source deduplication, ineligible
// hints, shared FuncInfo, missing/ambiguous anchors and C++ EH / SEH4
// separation. The optional real-AGE path consumes the 01 L0b roots, 02 S2/S3
// discovery manifests, the 02 S6 candidate manifest (assembled by the probe
// from the read-only .lst view through the existing 02 API), and the 06
// recognition/metadata/SEH4-scope manifests. The 06 window builder itself
// never reads `.c`, `.lst`, the AOT closure, known EA tables, names, hashes or
// pins.
//
// Usage: age_engine_06_eh_windows_probe [<AGE.EXE> [<AGE.EXE.lst>]]

#include "age/contracts/module.h"
#include "analysis/function_discovery.h"
#include "eh/eh_metadata.h"
#include "eh/eh_recognition.h"
#include "eh/eh_seh4_scopes.h"
#include "eh/eh_windows.h"
#include "loader/module_roots.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace eh = age::engine::eh;
namespace analysis = age::engine::analysis;
namespace loader = age::engine::loader;
using age::engine::ModuleFnDesc;
using age::engine::RootKind;
using age::engine::guest_ea;
using age::engine::u32;
using age::engine::u8;

int g_failures = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr u32 kImageBase = 0x400000;

constexpr guest_ea kRootEntry = kImageBase + 0x1000;
constexpr guest_ea kS2Call = kImageBase + 0x1100;
constexpr guest_ea kS2Jmp = kImageBase + 0x1200;
constexpr guest_ea kS2Both = kImageBase + 0x1250;
constexpr guest_ea kS3Fnptr = kImageBase + 0x1300;
constexpr guest_ea kS3Data = kImageBase + 0x1400;
constexpr guest_ea kS3Pending = kImageBase + 0x1500;
constexpr guest_ea kS6Entry = kImageBase + 0x1600;
constexpr guest_ea kS6Chunk = kImageBase + 0x1700;
constexpr guest_ea kS6Boundary = kImageBase + 0x1800;
constexpr guest_ea kRootExport = kImageBase + 0x2000;
constexpr guest_ea kRootDllEntry = kImageBase + 0x3000;
constexpr guest_ea kRootOther = kImageBase + 0x4000;

constexpr guest_ea kOwnerExactA = kS6Entry;
constexpr guest_ea kOwnerExactB = kS2Jmp;
constexpr guest_ea kOwnerAmbiguousB = kImageBase + 0x1580;
constexpr guest_ea kOwnerMissingC = kImageBase + 0x0800;
constexpr guest_ea kOwnerAmbiguousD = kS6Chunk;
constexpr guest_ea kOwnerUnknownE = kImageBase + 0x6000;

constexpr guest_ea kFuncInfoA = kImageBase + 0x2100;
constexpr guest_ea kFuncInfoB = kImageBase + 0x2200;
constexpr guest_ea kFuncInfoC = kImageBase + 0x2300;
constexpr guest_ea kFuncInfoD = kImageBase + 0x2400;
constexpr guest_ea kFuncInfoE = kImageBase + 0x2500;

constexpr guest_ea kStubA = kImageBase + 0x1900;
constexpr guest_ea kStubB = kImageBase + 0x1A00;
constexpr guest_ea kStubNoFi = kImageBase + 0x1B00;
constexpr guest_ea kStubMetadataOnly = kImageBase + 0x1C00;
constexpr guest_ea kStubRecognitionOnly = kImageBase + 0x1D00;
constexpr guest_ea kStubD = kImageBase + 0x1E00;
constexpr guest_ea kStubUncertain = kImageBase + 0x1F00;

constexpr guest_ea kSeh4ExactA = kS6Entry;
constexpr guest_ea kSeh4ExactExport = kRootExport;
constexpr guest_ea kSeh4AmbiguousChunk = kS6Chunk;
constexpr guest_ea kSeh4Missing = kImageBase + 0x0900;

ModuleFnDesc make_root(guest_ea ea, RootKind kind) {
    ModuleFnDesc root{};
    root.ea = ea;
    root.root_kind = kind;
    root.rva = ea - kImageBase;
    root.module_id = 1;
    root.owner = 1;
    return root;
}

analysis::FunctionRootCandidate make_s2(guest_ea ea, bool has_call,
                                        bool has_jmp) {
    analysis::FunctionRootCandidate candidate;
    candidate.ea = ea;
    candidate.rva = ea - kImageBase;
    candidate.section_name = ".text";
    if (has_call) {
        analysis::DirectBranchEvidence evidence;
        evidence.kind = analysis::DirectBranchKind::Call;
        evidence.source_ea = ea - 4;
        evidence.target_ea = ea;
        candidate.evidence.push_back(evidence);
    }
    if (has_jmp) {
        analysis::DirectBranchEvidence evidence;
        evidence.kind = analysis::DirectBranchKind::Jmp;
        evidence.source_ea = ea - 2;
        evidence.target_ea = ea;
        candidate.evidence.push_back(evidence);
    }
    return candidate;
}

analysis::AddressTakenCandidate make_s3(
    guest_ea ea, analysis::AddressTakenClassification classification) {
    analysis::AddressTakenCandidate candidate;
    candidate.ea = ea;
    candidate.rva = ea - kImageBase;
    candidate.section_name = ".text";
    candidate.classification = classification;
    return candidate;
}

analysis::LstCandidate make_s6(guest_ea ea,
                               analysis::LstEntryDisposition disposition) {
    analysis::LstCandidate candidate;
    candidate.ea = ea;
    candidate.rva = ea - kImageBase;
    candidate.section_name = ".text";
    candidate.disposition = disposition;
    return candidate;
}

eh::EhCandidate make_registration(guest_ea ea) {
    eh::EhCandidate candidate;
    candidate.ea = ea;
    candidate.kind = eh::EhPatternKind::CppEhStandardPrologue;
    candidate.status = eh::EhCandidateStatus::PatternCandidate;
    return candidate;
}

eh::EhCandidate make_handler_stub(guest_ea ea, guest_ea funcinfo_ea,
                                  bool has_funcinfo) {
    eh::EhCandidate candidate;
    candidate.ea = ea;
    candidate.kind = eh::EhPatternKind::HandlerStub;
    candidate.status = eh::EhCandidateStatus::PatternCandidate;
    candidate.has_funcinfo_ea = has_funcinfo;
    candidate.funcinfo_ea = funcinfo_ea;
    return candidate;
}

eh::EhFuncInfoRecord make_funcinfo(guest_ea funcinfo_ea, bool parsed,
                                   u32 n_try_blocks,
                                   const std::vector<guest_ea>& stub_eas) {
    eh::EhFuncInfoRecord record;
    record.funcinfo_ea = funcinfo_ea;
    record.parsed = parsed;
    record.n_try_blocks = n_try_blocks;
    for (guest_ea stub_ea : stub_eas) {
        eh::EhHandlerStubLink link;
        link.handler_stub_ea = stub_ea;
        record.handler_stubs.push_back(link);
    }
    return record;
}

eh::EhOwnerCandidate make_owner(guest_ea funcinfo_ea, guest_ea anchor_ea,
                                guest_ea stub_ea) {
    eh::EhOwnerCandidate owner;
    owner.funcinfo_ea = funcinfo_ea;
    owner.registration_anchor_ea = anchor_ea;
    owner.registered_handler_ea = anchor_ea + 8;
    owner.handler_stub_ea = stub_ea;
    owner.registration_kind = eh::EhPatternKind::CppEhStandardPrologue;
    owner.resolved = true;
    return owner;
}

eh::Seh4ScopeFrame make_seh4_frame(guest_ea anchor_ea, guest_ea table_ea) {
    eh::Seh4ScopeFrame frame;
    frame.anchor_ea = anchor_ea;
    frame.scope_table_ea = table_ea;
    frame.handler_ea = kImageBase + 0x7200;
    frame.has_recognition_evidence = true;
    frame.has_metadata_evidence = true;
    frame.status = eh::Seh4ScopeStatus::Parsed;
    frame.has_table = true;
    frame.record_count = 1;
    return frame;
}

const eh::EhStartCandidate* find_start(const eh::EhWindowManifest& manifest,
                                       guest_ea ea) {
    for (const eh::EhStartCandidate& start : manifest.starts) {
        if (start.ea == ea) {
            return &start;
        }
    }
    return nullptr;
}

const eh::EhWindowCandidate* find_window(const eh::EhWindowManifest& manifest,
                                         eh::EhWindowKind kind,
                                         guest_ea anchor_ea,
                                         guest_ea funcinfo_ea) {
    for (const eh::EhWindowCandidate& window : manifest.windows) {
        if (window.kind == kind && window.anchor_ea == anchor_ea &&
            window.funcinfo_ea == funcinfo_ea) {
            return &window;
        }
    }
    return nullptr;
}

void test_synthetic() {
    std::vector<ModuleFnDesc> roots;
    roots.push_back(make_root(kRootEntry, RootKind::Entry));
    roots.push_back(make_root(kRootDllEntry, RootKind::DllEntry));
    roots.push_back(make_root(kRootExport, RootKind::Export));
    roots.push_back(make_root(kRootOther, RootKind::OtherAddressTaken));

    analysis::DirectCallRootDiscovery s2;
    s2.candidates.push_back(make_s2(kS2Call, true, false));
    s2.candidates.push_back(make_s2(kS2Call, true, false));  // duplicate EA
    s2.candidates.push_back(make_s2(kS2Jmp, false, true));
    s2.candidates.push_back(make_s2(kS2Both, true, true));

    analysis::AddressTakenDiscovery s3;
    s3.candidates.push_back(
        make_s3(kS3Fnptr, analysis::AddressTakenClassification::T_FNPTR));
    s3.candidates.push_back(
        make_s3(kS3Data, analysis::AddressTakenClassification::T_DATA));
    s3.candidates.push_back(
        make_s3(kS3Pending, analysis::AddressTakenClassification::Pending));
    s3.candidates.push_back(
        make_s3(kS6Entry, analysis::AddressTakenClassification::Pending));

    analysis::LstCandidateDiscovery s6;
    s6.candidates.push_back(
        make_s6(kS6Entry, analysis::LstEntryDisposition::EntryCandidate));
    s6.candidates.push_back(
        make_s6(kS6Chunk, analysis::LstEntryDisposition::ChunkHint));
    s6.candidates.push_back(
        make_s6(kS6Boundary, analysis::LstEntryDisposition::BoundaryHint));

    eh::EhRecognitionManifest recognition;
    recognition.candidates.push_back(make_registration(kOwnerExactA));
    recognition.candidates.push_back(make_registration(kOwnerExactB));
    recognition.candidates.push_back(make_registration(kOwnerAmbiguousB));
    recognition.candidates.push_back(make_registration(kOwnerMissingC));
    recognition.candidates.push_back(make_registration(kOwnerAmbiguousD));
    recognition.candidates.push_back(make_registration(kOwnerUnknownE));
    recognition.candidates.push_back(
        make_handler_stub(kStubA, kFuncInfoA, true));
    recognition.candidates.push_back(
        make_handler_stub(kStubB, kFuncInfoB, true));
    recognition.candidates.push_back(
        make_handler_stub(kStubNoFi, 0, false));
    recognition.candidates.push_back(
        make_handler_stub(kStubRecognitionOnly, 0, false));
    recognition.candidates.push_back(
        make_handler_stub(kStubD, kFuncInfoD, true));
    eh::EhCandidate uncertain = make_handler_stub(kStubUncertain, 0, false);
    uncertain.status = eh::EhCandidateStatus::Uncertain;
    recognition.candidates.push_back(uncertain);
    std::sort(recognition.candidates.begin(), recognition.candidates.end(),
              [](const eh::EhCandidate& a, const eh::EhCandidate& b) {
                  return a.ea < b.ea;
              });

    eh::EhFuncInfoManifest metadata;
    metadata.func_infos.push_back(
        make_funcinfo(kFuncInfoA, true, 1, {kStubA}));
    metadata.func_infos.push_back(
        make_funcinfo(kFuncInfoB, true, 1, {kStubB}));
    metadata.func_infos.push_back(
        make_funcinfo(kFuncInfoC, true, 0, {kStubMetadataOnly}));
    metadata.func_infos.push_back(
        make_funcinfo(kFuncInfoD, true, 0, {kStubD}));
    metadata.func_infos.push_back(make_funcinfo(kFuncInfoE, false, 1, {}));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoA, kOwnerExactA, kStubA));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoA, kOwnerExactA, kStubA));  // duplicate window
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoB, kOwnerExactB, kStubB));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoB, kOwnerAmbiguousB, kStubB));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoC, kOwnerMissingC, kStubMetadataOnly));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoD, kOwnerAmbiguousD, kStubD));
    metadata.owner_candidates.push_back(
        make_owner(kFuncInfoE, kOwnerUnknownE, 0));
    metadata.stubs_without_funcinfo.push_back(kStubNoFi);

    eh::Seh4ScopeManifest seh4;
    seh4.frames.push_back(make_seh4_frame(kSeh4Missing, kImageBase + 0x7100));
    seh4.frames.push_back(make_seh4_frame(kSeh4ExactA, kImageBase + 0x7101));
    seh4.frames.push_back(
        make_seh4_frame(kSeh4AmbiguousChunk, kImageBase + 0x7102));
    seh4.frames.push_back(
        make_seh4_frame(kSeh4ExactExport, kImageBase + 0x7103));
    std::sort(seh4.frames.begin(), seh4.frames.end(),
              [](const eh::Seh4ScopeFrame& a, const eh::Seh4ScopeFrame& b) {
                  return a.anchor_ea < b.anchor_ea;
              });

    eh::EhWindowManifest manifest;
    std::string error = "sentinel";
    CHECK(eh::build_eh_window_manifest(roots, &s2, &s3, &s6, recognition,
                                       metadata, seh4, &manifest, &error));
    CHECK(error.empty());

    CHECK(manifest.product_entry_roots == 1);
    CHECK(manifest.product_dll_entry_roots == 1);
    CHECK(manifest.product_export_roots == 1);
    CHECK(manifest.product_other_roots == 1);
    CHECK(manifest.s2_candidates == 4);
    CHECK(manifest.s2_with_call_evidence == 3);
    CHECK(manifest.s2_with_jmp_evidence == 2);
    CHECK(manifest.s3_candidates == 4);
    CHECK(manifest.s3_t_fnptr_candidates == 1);
    CHECK(manifest.s3_t_data_candidates == 1);
    CHECK(manifest.s3_pending_candidates == 2);
    CHECK(manifest.s6_candidates == 3);
    CHECK(manifest.s6_entry_candidates == 1);
    CHECK(manifest.s6_chunk_hints == 1);
    CHECK(manifest.s6_boundary_hints == 1);

    CHECK(manifest.starts_total == 13);
    CHECK(manifest.starts_eligible == 10);
    CHECK(manifest.starts_multi_source == 1);
    CHECK(manifest.duplicate_start_sources_merged == 1);

    const eh::EhStartCandidate* multi = find_start(manifest, kS6Entry);
    CHECK(multi != nullptr);
    if (multi != nullptr) {
        CHECK(multi->eligible_start);
        CHECK(multi->sources.size() == 2);
        CHECK(multi->sources[0] == eh::EhStartSource::S3Pending);
        CHECK(multi->sources[1] == eh::EhStartSource::S6EntryCandidate);
    }
    const eh::EhStartCandidate* t_data = find_start(manifest, kS3Data);
    CHECK(t_data != nullptr);
    if (t_data != nullptr) {
        CHECK(!t_data->eligible_start);
        CHECK(t_data->sources.size() == 1);
        CHECK(t_data->sources[0] == eh::EhStartSource::S3TData);
    }
    const eh::EhStartCandidate* chunk = find_start(manifest, kS6Chunk);
    CHECK(chunk != nullptr);
    if (chunk != nullptr) {
        CHECK(!chunk->eligible_start);
    }
    const eh::EhStartCandidate* boundary = find_start(manifest, kS6Boundary);
    CHECK(boundary != nullptr);
    if (boundary != nullptr) {
        CHECK(!boundary->eligible_start);
    }

    CHECK(manifest.windows_total == 16);
    CHECK(manifest.cxx_owner_windows == 6);
    CHECK(manifest.cxx_try_owner_windows == 3);
    CHECK(manifest.cxx_cleanup_owner_windows == 2);
    CHECK(manifest.cxx_unknown_owner_windows == 1);
    CHECK(manifest.handler_stub_windows == 6);
    CHECK(manifest.seh4_frame_windows == 4);
    CHECK(manifest.windows_candidate == 4);
    CHECK(manifest.windows_ambiguous == 10);
    CHECK(manifest.windows_missing == 2);
    CHECK(manifest.cxx_owner_candidate == 2);
    CHECK(manifest.cxx_owner_ambiguous == 3);
    CHECK(manifest.cxx_owner_missing == 1);
    CHECK(manifest.handler_stub_candidate == 0);
    CHECK(manifest.handler_stub_ambiguous == 6);
    CHECK(manifest.handler_stub_missing == 0);
    CHECK(manifest.seh4_frame_candidate == 2);
    CHECK(manifest.seh4_frame_ambiguous == 1);
    CHECK(manifest.seh4_frame_missing == 1);
    CHECK(manifest.duplicate_windows_merged == 5);
    CHECK(manifest.shared_func_infos == 1);
    CHECK(manifest.owner_windows_on_shared_func_infos == 2);
    CHECK(manifest.max_owner_windows_per_funcinfo == 2);
    CHECK(manifest.recognition_handler_stubs == 5);
    CHECK(manifest.metadata_handler_stub_links == 4);
    CHECK(manifest.metadata_stubs_without_funcinfo == 1);
    CHECK(manifest.handler_stub_windows_missing_recognition_evidence == 1);
    CHECK(manifest.handler_stub_windows_missing_metadata_evidence == 1);

    // Exact anchor: Candidate, with the exact start EA and source list.
    const eh::EhWindowCandidate* exact_a = find_window(
        manifest, eh::EhWindowKind::CxxTryOwner, kOwnerExactA, kFuncInfoA);
    CHECK(exact_a != nullptr);
    if (exact_a != nullptr) {
        CHECK(exact_a->status == eh::EhWindowStatus::Candidate);
        CHECK(exact_a->mapping_rule == eh::EhWindowMappingRule::ExactStart);
        CHECK(exact_a->candidate_start_ea == kOwnerExactA);
        CHECK(exact_a->candidate_start_sources.size() == 2);
        CHECK(exact_a->preceding_start_count == 7);
        CHECK(exact_a->evidence_records == 2);
        CHECK(exact_a->funcinfo_ea == kFuncInfoA);
        CHECK(exact_a->registration_anchor_ea == kOwnerExactA);
        CHECK(exact_a->handler_stub_ea == kStubA);
        CHECK(exact_a->has_recognition_evidence);
        CHECK(exact_a->has_metadata_evidence);
        CHECK(!exact_a->shared_funcinfo);
        CHECK(exact_a->owner_windows_on_funcinfo == 1);
        CHECK(exact_a->seh4_scope_table_ea == 0);
    }

    // Preceding start: Ambiguous; containment is not proven.
    const eh::EhWindowCandidate* ambiguous_b = find_window(
        manifest, eh::EhWindowKind::CxxTryOwner, kOwnerAmbiguousB,
        kFuncInfoB);
    CHECK(ambiguous_b != nullptr);
    if (ambiguous_b != nullptr) {
        CHECK(ambiguous_b->status == eh::EhWindowStatus::Ambiguous);
        CHECK(ambiguous_b->mapping_rule ==
              eh::EhWindowMappingRule::NearestPrecedingStart);
        CHECK(ambiguous_b->candidate_start_ea == kS3Pending);
        CHECK(ambiguous_b->preceding_start_count == 6);
        CHECK(ambiguous_b->shared_funcinfo);
        CHECK(ambiguous_b->owner_windows_on_funcinfo == 2);
    }

    // An ineligible S6 chunk at the anchor is not a start; the nearest eligible
    // start wins, and the chunk stays only as a start-record hint.
    const eh::EhWindowCandidate* ambiguous_d = find_window(
        manifest, eh::EhWindowKind::CxxCleanupOwner, kOwnerAmbiguousD,
        kFuncInfoD);
    CHECK(ambiguous_d != nullptr);
    if (ambiguous_d != nullptr) {
        CHECK(ambiguous_d->status == eh::EhWindowStatus::Ambiguous);
        CHECK(ambiguous_d->candidate_start_ea == kS6Entry);
        CHECK(ambiguous_d->mapping_rule ==
              eh::EhWindowMappingRule::NearestPrecedingStart);
    }

    // Missing anchor below every candidate start.
    const eh::EhWindowCandidate* missing_c = find_window(
        manifest, eh::EhWindowKind::CxxCleanupOwner, kOwnerMissingC,
        kFuncInfoC);
    CHECK(missing_c != nullptr);
    if (missing_c != nullptr) {
        CHECK(missing_c->status == eh::EhWindowStatus::Missing);
        CHECK(missing_c->mapping_rule == eh::EhWindowMappingRule::NoStart);
        CHECK(missing_c->candidate_start_ea == 0);
        CHECK(missing_c->candidate_start_sources.empty());
        CHECK(missing_c->preceding_start_count == 0);
    }

    // Unparsed FuncInfo retains the owner window but has an unknown role.
    const eh::EhWindowCandidate* unknown_e = find_window(
        manifest, eh::EhWindowKind::CxxUnknownOwner, kOwnerUnknownE,
        kFuncInfoE);
    CHECK(unknown_e != nullptr);
    if (unknown_e != nullptr) {
        CHECK(unknown_e->status == eh::EhWindowStatus::Ambiguous);
        CHECK(unknown_e->candidate_start_ea == kRootOther);
        CHECK(unknown_e->preceding_start_count == 10);
    }

    // Handler stubs: union evidence, shared owner linkage, diagnostic mapping.
    const eh::EhWindowCandidate* stub_b = find_window(
        manifest, eh::EhWindowKind::HandlerStub, kStubB, kFuncInfoB);
    CHECK(stub_b != nullptr);
    if (stub_b != nullptr) {
        CHECK(stub_b->evidence_records == 2);
        CHECK(stub_b->has_recognition_evidence);
        CHECK(stub_b->has_metadata_evidence);
        CHECK(stub_b->shared_funcinfo);
        CHECK(stub_b->owner_windows_on_funcinfo == 2);
        CHECK(stub_b->linked_owner_anchors.size() == 2);
        if (stub_b->linked_owner_anchors.size() == 2) {
            CHECK(stub_b->linked_owner_anchors[0] == kOwnerExactB);
            CHECK(stub_b->linked_owner_anchors[1] == kOwnerAmbiguousB);
        }
        CHECK(stub_b->status == eh::EhWindowStatus::Ambiguous);
        CHECK(stub_b->candidate_start_ea == kS6Entry);
    }
    const eh::EhWindowCandidate* stub_metadata_only = find_window(
        manifest, eh::EhWindowKind::HandlerStub, kStubMetadataOnly,
        kFuncInfoC);
    CHECK(stub_metadata_only != nullptr);
    if (stub_metadata_only != nullptr) {
        CHECK(!stub_metadata_only->has_recognition_evidence);
        CHECK(stub_metadata_only->has_metadata_evidence);
        CHECK(stub_metadata_only->owner_windows_on_funcinfo == 1);
    }
    const eh::EhWindowCandidate* stub_recognition_only = find_window(
        manifest, eh::EhWindowKind::HandlerStub, kStubRecognitionOnly, 0);
    CHECK(stub_recognition_only != nullptr);
    if (stub_recognition_only != nullptr) {
        CHECK(stub_recognition_only->has_recognition_evidence);
        CHECK(!stub_recognition_only->has_metadata_evidence);
        CHECK(stub_recognition_only->owner_windows_on_funcinfo == 0);
        CHECK(stub_recognition_only->linked_owner_anchors.empty());
    }
    const eh::EhWindowCandidate* stub_no_fi = find_window(
        manifest, eh::EhWindowKind::HandlerStub, kStubNoFi, 0);
    CHECK(stub_no_fi != nullptr);
    if (stub_no_fi != nullptr) {
        CHECK(stub_no_fi->evidence_records == 2);
        CHECK(stub_no_fi->has_recognition_evidence);
        CHECK(stub_no_fi->has_metadata_evidence);
        CHECK(stub_no_fi->owner_windows_on_funcinfo == 0);
    }

    // SEH4 frames stay separate from C++ EH and map by the same rule.
    const eh::EhWindowCandidate* seh4_exact = find_window(
        manifest, eh::EhWindowKind::Seh4Frame, kSeh4ExactA, 0);
    CHECK(seh4_exact != nullptr);
    if (seh4_exact != nullptr) {
        CHECK(seh4_exact->status == eh::EhWindowStatus::Candidate);
        CHECK(seh4_exact->candidate_start_ea == kSeh4ExactA);
        CHECK(seh4_exact->seh4_has_scope_table);
        CHECK(seh4_exact->seh4_record_count == 1);
    }
    const eh::EhWindowCandidate* seh4_export = find_window(
        manifest, eh::EhWindowKind::Seh4Frame, kSeh4ExactExport, 0);
    CHECK(seh4_export != nullptr);
    if (seh4_export != nullptr) {
        CHECK(seh4_export->status == eh::EhWindowStatus::Candidate);
        CHECK(seh4_export->candidate_start_ea == kRootExport);
    }
    const eh::EhWindowCandidate* seh4_missing = find_window(
        manifest, eh::EhWindowKind::Seh4Frame, kSeh4Missing, 0);
    CHECK(seh4_missing != nullptr);
    if (seh4_missing != nullptr) {
        CHECK(seh4_missing->status == eh::EhWindowStatus::Missing);
    }
    for (const eh::EhWindowCandidate& window : manifest.windows) {
        if (window.kind == eh::EhWindowKind::Seh4Frame) {
            CHECK(window.funcinfo_ea == 0);
            CHECK(window.handler_stub_ea == 0);
            CHECK(window.registration_anchor_ea == 0);
        } else {
            CHECK(window.seh4_scope_table_ea == 0);
            CHECK(!window.seh4_has_scope_table);
            CHECK(window.seh4_record_count == 0);
        }
    }

    // A single owner per FuncInfo: no shared FuncInfo, but the maximum is 1
    // (not 0).
    {
        eh::EhFuncInfoManifest single_owner_metadata = metadata;
        single_owner_metadata.owner_candidates.clear();
        single_owner_metadata.owner_candidates.push_back(
            make_owner(kFuncInfoA, kOwnerExactA, kStubA));
        eh::EhWindowManifest single_owner;
        std::string single_error = "sentinel";
        CHECK(eh::build_eh_window_manifest({}, nullptr, nullptr, nullptr,
                                           recognition,
                                           single_owner_metadata, seh4,
                                           &single_owner, &single_error));
        CHECK(single_error.empty());
        CHECK(single_owner.cxx_owner_windows == 1);
        CHECK(single_owner.shared_func_infos == 0);
        CHECK(single_owner.max_owner_windows_per_funcinfo == 1);
    }

    // Optional discovery inputs may be absent: no starts -> every window is
    // Missing rather than silently claiming a candidate.
    {
        eh::EhWindowManifest no_starts;
        std::string no_start_error = "sentinel";
        CHECK(eh::build_eh_window_manifest({}, nullptr, nullptr, nullptr,
                                           recognition, metadata, seh4,
                                           &no_starts, &no_start_error));
        CHECK(no_start_error.empty());
        CHECK(no_starts.starts_total == 0);
        CHECK(no_starts.windows_total == 16);
        CHECK(no_starts.windows_missing == 16);
        CHECK(no_starts.windows_candidate == 0);
        CHECK(no_starts.s2_candidates == 0);
        CHECK(no_starts.s3_candidates == 0);
        CHECK(no_starts.s6_candidates == 0);
    }

    // Null output is an error, not a partial result.
    {
        std::string null_error = "stale";
        CHECK(!eh::build_eh_window_manifest(roots, &s2, &s3, &s6, recognition,
                                            metadata, seh4, nullptr,
                                            &null_error));
        CHECK(!null_error.empty());
    }
}

bool read_text_file(const std::string& path, std::string* out) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }
    input.seekg(0, std::ios::end);
    const std::streamoff size = input.tellg();
    if (size < 0) {
        return false;
    }
    input.seekg(0, std::ios::beg);
    out->resize(static_cast<std::size_t>(size));
    input.read(out->data(), size);
    return static_cast<bool>(input) || input.eof();
}

bool is_owner_kind(eh::EhWindowKind kind) {
    return kind == eh::EhWindowKind::CxxTryOwner ||
           kind == eh::EhWindowKind::CxxCleanupOwner ||
           kind == eh::EhWindowKind::CxxUnknownOwner;
}

const eh::EhStartCandidate* greatest_eligible_start(
    const eh::EhWindowManifest& manifest, guest_ea anchor,
    std::size_t* preceding) {
    const eh::EhStartCandidate* best = nullptr;
    std::size_t count = 0;
    for (const eh::EhStartCandidate& start : manifest.starts) {
        if (!start.eligible_start) {
            continue;
        }
        if (start.ea <= anchor) {
            ++count;
            best = &start;
        } else {
            break;
        }
    }
    *preceding = count;
    return best;
}

void validate_mapping_invariants(const eh::EhWindowManifest& manifest) {
    for (const eh::EhWindowCandidate& window : manifest.windows) {
        std::size_t preceding = 0;
        const eh::EhStartCandidate* expected = greatest_eligible_start(
            manifest, window.anchor_ea, &preceding);
        CHECK(window.preceding_start_count == preceding);
        if (expected == nullptr) {
            CHECK(window.status == eh::EhWindowStatus::Missing);
            CHECK(window.mapping_rule == eh::EhWindowMappingRule::NoStart);
            CHECK(window.candidate_start_ea == 0);
            CHECK(window.candidate_start_sources.empty());
            continue;
        }
        CHECK(window.candidate_start_ea == expected->ea);
        CHECK(window.candidate_start_sources == expected->sources);
        if (expected->ea == window.anchor_ea) {
            CHECK(window.status == eh::EhWindowStatus::Candidate);
            CHECK(window.mapping_rule ==
                  eh::EhWindowMappingRule::ExactStart);
        } else {
            CHECK(window.status == eh::EhWindowStatus::Ambiguous);
            CHECK(window.mapping_rule ==
                  eh::EhWindowMappingRule::NearestPrecedingStart);
        }
    }
    for (const eh::EhWindowCandidate& window : manifest.windows) {
        if (window.kind == eh::EhWindowKind::Seh4Frame) {
            CHECK(window.funcinfo_ea == 0);
            CHECK(window.handler_stub_ea == 0);
            CHECK(window.registration_anchor_ea == 0);
        } else {
            CHECK(window.seh4_scope_table_ea == 0);
            CHECK(!window.seh4_has_scope_table);
            CHECK(window.seh4_record_count == 0);
        }
        if (window.kind == eh::EhWindowKind::HandlerStub &&
            window.funcinfo_ea != 0) {
            CHECK(window.linked_owner_anchors.size() ==
                  window.owner_windows_on_funcinfo);
        }
    }
}

struct DesignReference {
    std::size_t owner_functions = 817;
    std::size_t try_owners = 75;
    std::size_t cleanup_owners = 742;
    std::size_t handler_stubs = 544;
    std::size_t seh4_frames = 39;
    std::size_t shared_func_infos = 94;
    std::size_t owners_on_shared = 367;
    std::size_t max_owners_per_funcinfo = 21;
    std::size_t s2_candidates = 8012;
    std::size_t s3_candidates = 4338;
    std::size_t s6_candidates = 24490;
    std::size_t product_entry = 1;
    std::size_t product_export = 1;
};

void print_delta(const char* name, std::size_t actual,
                 std::size_t reference) {
    const long long delta = static_cast<long long>(actual) -
                            static_cast<long long>(reference);
    std::printf("[eh-win-ref] %-28s design=%zu actual=%zu delta=%+lld\n",
                name, reference, actual, delta);
}

void test_real(const std::string& asset_path, const std::string& lst_path) {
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
    if (!eh::parse_seh4_scopes(image, recognition, &metadata, &seh4,
                               &error)) {
        std::fprintf(stderr, "FAIL: SEH4 scope parse failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    std::vector<ModuleFnDesc> roots;
    if (!loader::collect_pe_roots(image, 7, 42, &roots, &error)) {
        std::fprintf(stderr, "FAIL: 01 root collection failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    analysis::DirectCallRootDiscovery s2;
    if (!analysis::discover_direct_call_jmp_targets(image, &s2, &error)) {
        std::fprintf(stderr, "FAIL: 02 S2 discovery failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }
    analysis::AddressTakenDiscovery s3;
    if (!analysis::discover_address_taken_targets(image, &s3, &error)) {
        std::fprintf(stderr, "FAIL: 02 S3 discovery failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    analysis::LstCandidateDiscovery s6;
    const analysis::LstCandidateDiscovery* s6_input = nullptr;
    if (!lst_path.empty()) {
        std::string lst_text;
        if (!read_text_file(lst_path, &lst_text)) {
            std::fprintf(stderr, "FAIL: cannot read .lst view: %s\n",
                         lst_path.c_str());
            ++g_failures;
            return;
        }
        if (!analysis::discover_lst_function_candidates(image, lst_text, &s6,
                                                        &error)) {
            std::fprintf(stderr, "FAIL: 02 S6 discovery failed: %s\n",
                         error.c_str());
            ++g_failures;
            return;
        }
        s6_input = &s6;
    }

    eh::EhWindowManifest result;
    if (!eh::build_eh_window_manifest(roots, &s2, &s3, s6_input, recognition,
                                      metadata, seh4, &result, &error)) {
        std::fprintf(stderr, "FAIL: window manifest failed: %s\n",
                     error.c_str());
        ++g_failures;
        return;
    }

    std::size_t roots_entry = 0;
    std::size_t roots_dll_entry = 0;
    std::size_t roots_export = 0;
    std::size_t roots_other = 0;
    std::size_t roots_found_as_start = 0;
    for (const ModuleFnDesc& root : roots) {
        switch (root.root_kind) {
            case RootKind::Entry:
                ++roots_entry;
                break;
            case RootKind::DllEntry:
                ++roots_dll_entry;
                break;
            case RootKind::Export:
                ++roots_export;
                break;
            case RootKind::InitTable:
            case RootKind::AtexitTarget:
            case RootKind::OtherAddressTaken:
                ++roots_other;
                break;
        }
        if (find_start(result, root.ea) != nullptr) {
            ++roots_found_as_start;
        }
    }
    CHECK(result.product_entry_roots == roots_entry);
    CHECK(result.product_dll_entry_roots == roots_dll_entry);
    CHECK(result.product_export_roots == roots_export);
    CHECK(result.product_other_roots == roots_other);
    CHECK(roots_found_as_start == roots.size());
    CHECK(result.s2_candidates == s2.candidates.size());
    CHECK(result.s3_candidates == s3.candidates.size());
    if (s6_input != nullptr) {
        CHECK(result.s6_candidates == s6.candidates.size());
    } else {
        CHECK(result.s6_candidates == 0);
    }

    CHECK(result.cxx_owner_windows == metadata.owner_candidates_total);
    CHECK(result.cxx_try_owner_windows ==
          metadata.owner_candidates_on_try_func_infos);
    CHECK(result.cxx_cleanup_owner_windows ==
          metadata.owner_candidates_on_cleanup_only_func_infos);
    CHECK(result.cxx_unknown_owner_windows ==
          metadata.owner_candidates_on_rejected_func_infos);
    CHECK(result.handler_stub_windows == metadata.handler_stub_accepted);
    CHECK(result.recognition_handler_stubs ==
          recognition.handler_stub_candidates);
    CHECK(result.metadata_handler_stub_links ==
          metadata.handler_stub_accepted -
              metadata.stubs_without_funcinfo.size());
    CHECK(result.metadata_stubs_without_funcinfo ==
          metadata.stubs_without_funcinfo.size());
    CHECK(result.seh4_frame_windows == seh4.frames_total);
    CHECK(result.handler_stub_windows_missing_recognition_evidence == 0);
    CHECK(result.handler_stub_windows_missing_metadata_evidence == 0);
    CHECK(result.shared_func_infos ==
          metadata.shared_func_infos_multiple_owners);
    CHECK(result.owner_windows_on_shared_func_infos ==
          metadata.owners_on_shared_func_infos);
    CHECK(result.max_owner_windows_per_funcinfo ==
          metadata.max_owners_per_funcinfo);
    CHECK(result.windows_total == result.cxx_owner_windows +
                                      result.handler_stub_windows +
                                      result.seh4_frame_windows);
    CHECK(result.windows_total == result.windows_candidate +
                                      result.windows_ambiguous +
                                      result.windows_missing);
    CHECK(result.cxx_owner_windows == result.cxx_owner_candidate +
                                          result.cxx_owner_ambiguous +
                                          result.cxx_owner_missing);
    CHECK(result.handler_stub_windows == result.handler_stub_candidate +
                                             result.handler_stub_ambiguous +
                                             result.handler_stub_missing);
    CHECK(result.seh4_frame_windows == result.seh4_frame_candidate +
                                           result.seh4_frame_ambiguous +
                                           result.seh4_frame_missing);

    std::size_t owner_missing_recognition = 0;
    std::size_t seh4_missing_recognition = 0;
    std::size_t seh4_missing_metadata = 0;
    for (const eh::EhWindowCandidate& window : result.windows) {
        if (is_owner_kind(window.kind) &&
            !window.has_recognition_evidence) {
            ++owner_missing_recognition;
        }
        if (window.kind == eh::EhWindowKind::Seh4Frame) {
            if (!window.has_recognition_evidence) {
                ++seh4_missing_recognition;
            }
            if (!window.has_metadata_evidence) {
                ++seh4_missing_metadata;
            }
        }
    }
    CHECK(owner_missing_recognition == 0);
    CHECK(seh4_missing_recognition == 0);
    CHECK(seh4_missing_metadata == 0);

    validate_mapping_invariants(result);

    std::printf(
        "[eh-win] roots entry/dll-entry/export/other=%zu/%zu/%zu/%zu "
        "s2=%zu(call=%zu jmp=%zu) s3=%zu(fnptr=%zu data=%zu pending=%zu) "
        "s6=%zu(entry=%zu chunk=%zu boundary=%zu)\n",
        result.product_entry_roots, result.product_dll_entry_roots,
        result.product_export_roots, result.product_other_roots,
        result.s2_candidates, result.s2_with_call_evidence,
        result.s2_with_jmp_evidence, result.s3_candidates,
        result.s3_t_fnptr_candidates, result.s3_t_data_candidates,
        result.s3_pending_candidates, result.s6_candidates,
        result.s6_entry_candidates, result.s6_chunk_hints,
        result.s6_boundary_hints);
    std::printf(
        "[eh-win] starts total/eligible/multi-source=%zu/%zu/%zu "
        "duplicate_sources_merged=%zu\n",
        result.starts_total, result.starts_eligible,
        result.starts_multi_source,
        result.duplicate_start_sources_merged);
    std::printf(
        "[eh-win] windows owners(try/cleanup/unknown)=%zu(%zu/%zu/%zu) "
        "handler_stubs=%zu seh4=%zu total=%zu\n",
        result.cxx_owner_windows, result.cxx_try_owner_windows,
        result.cxx_cleanup_owner_windows,
        result.cxx_unknown_owner_windows, result.handler_stub_windows,
        result.seh4_frame_windows, result.windows_total);
    std::printf(
        "[eh-win] mapping candidate/ambiguous/missing=%zu/%zu/%zu "
        "owner=%zu/%zu/%zu handler_stub=%zu/%zu/%zu seh4=%zu/%zu/%zu\n",
        result.windows_candidate, result.windows_ambiguous,
        result.windows_missing, result.cxx_owner_candidate,
        result.cxx_owner_ambiguous, result.cxx_owner_missing,
        result.handler_stub_candidate, result.handler_stub_ambiguous,
        result.handler_stub_missing, result.seh4_frame_candidate,
        result.seh4_frame_ambiguous, result.seh4_frame_missing);
    std::printf(
        "[eh-win] coverage owners=%zu/%zu handler_stubs=%zu/%zu "
        "seh4=%zu/%zu (candidate+ambiguous/total)\n",
        result.cxx_owner_candidate + result.cxx_owner_ambiguous,
        result.cxx_owner_windows,
        result.handler_stub_candidate + result.handler_stub_ambiguous,
        result.handler_stub_windows,
        result.seh4_frame_candidate + result.seh4_frame_ambiguous,
        result.seh4_frame_windows);
    std::printf(
        "[eh-win] shared func_infos/owners/max=%zu/%zu/%zu "
        "duplicate_windows_merged=%zu\n",
        result.shared_func_infos,
        result.owner_windows_on_shared_func_infos,
        result.max_owner_windows_per_funcinfo,
        result.duplicate_windows_merged);
    std::printf(
        "[eh-win] evidence recognition_stubs=%zu metadata_links=%zu "
        "metadata_stubs_without_fi=%zu missing_recognition=%zu "
        "missing_metadata=%zu\n",
        result.recognition_handler_stubs,
        result.metadata_handler_stub_links,
        result.metadata_stubs_without_funcinfo,
        result.handler_stub_windows_missing_recognition_evidence,
        result.handler_stub_windows_missing_metadata_evidence);
    std::printf(
        "[eh-win] evidence owner_missing_recognition=%zu "
        "seh4_missing_recognition=%zu seh4_missing_metadata=%zu\n",
        owner_missing_recognition, seh4_missing_recognition,
        seh4_missing_metadata);

    std::size_t printed_missing = 0;
    for (const eh::EhWindowCandidate& window : result.windows) {
        if (window.status != eh::EhWindowStatus::Missing) {
            continue;
        }
        if (printed_missing >= 20) {
            break;
        }
        std::printf(
            "[eh-win-missing] kind=%s anchor=0x%08X fi=0x%08X stub=0x%08X "
            "start=0x%08X\n",
            eh::eh_window_kind_name(window.kind), window.anchor_ea,
            window.funcinfo_ea, window.handler_stub_ea,
            window.candidate_start_ea);
        ++printed_missing;
    }
    std::size_t printed_ambiguous = 0;
    for (const eh::EhWindowCandidate& window : result.windows) {
        if (window.status != eh::EhWindowStatus::Ambiguous) {
            continue;
        }
        if (printed_ambiguous >= 5) {
            break;
        }
        std::printf(
            "[eh-win-ambiguous] kind=%s anchor=0x%08X fi=0x%08X "
            "start=0x%08X preceding=%u rule=%s\n",
            eh::eh_window_kind_name(window.kind), window.anchor_ea,
            window.funcinfo_ea, window.candidate_start_ea,
            window.preceding_start_count,
            eh::eh_window_mapping_rule_name(window.mapping_rule));
        ++printed_ambiguous;
    }

    const DesignReference ref;
    print_delta("owner_functions", result.cxx_owner_windows,
                ref.owner_functions);
    print_delta("try_owners", result.cxx_try_owner_windows, ref.try_owners);
    print_delta("cleanup_owners", result.cxx_cleanup_owner_windows,
                ref.cleanup_owners);
    print_delta("handler_stubs", result.handler_stub_windows,
                ref.handler_stubs);
    print_delta("seh4_frames", result.seh4_frame_windows, ref.seh4_frames);
    print_delta("s2_candidates", result.s2_candidates, ref.s2_candidates);
    print_delta("s3_candidates", result.s3_candidates, ref.s3_candidates);
    print_delta("s6_candidates", result.s6_candidates, ref.s6_candidates);
    print_delta("shared_func_infos", result.shared_func_infos,
                ref.shared_func_infos);
    print_delta("owners_on_shared",
                result.owner_windows_on_shared_func_infos,
                ref.owners_on_shared);
    print_delta("max_owners",
                result.max_owner_windows_per_funcinfo,
                ref.max_owners_per_funcinfo);
    print_delta("product_entry", result.product_entry_roots,
                ref.product_entry);
    print_delta("product_export", result.product_export_roots,
                ref.product_export);
}

}  // namespace

int main(int argc, char** argv) {
    std::string asset_path;
    std::string lst_path;
    if (argc > 1) {
        asset_path = argv[1];
    }
    if (argc > 2) {
        lst_path = argv[2];
    }

    test_synthetic();
    if (!asset_path.empty()) {
        test_real(asset_path, lst_path);
    } else {
        std::printf("[eh-win] no asset path given; synthetic tests only\n");
    }

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
