// Module 02 slice 02-entry-ownership probe (first slice): entry-ownership
// manifest rules.
//
// Synthetic fixtures always run. They exercise root entries, S2 call/jmp
// target upgrade, source merge, DirectCall/TailJmp edges, in-function jmp,
// mid-entry, edge owner uniqueness, unproven reasons, S3/S6 non-entry
// invariants, extent validation, overlap hard failures, and multi-module
// ownership. An optional argv[1] real-AGE branch loads the existing 01
// Entry/Export roots and S2/S3 discovery data, then supplies EXPLICIT
// test-provided FunctionExtent fixtures (not 03 recovery results and not a
// product claim about the real function ranges) to check the ownership rules
// against the startup chain by relationship, not by fixed asset counts.
//
// This probe does not execute guest code, does not insert into FunctionTable,
// does not recover extents, does not read `.lst`/`.c`, and does not infer ABI or
// EH ownership. EA values in the real branch are probe identity anchors only.

#include "abi/entry_ownership.h"
#include "analysis/function_discovery.h"
#include "codegen/function_extent.h"
#include "loader/module_roots.h"
#include "loader/pe_image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace analysis = age::engine::analysis;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
using age::engine::guest_ea;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::RootKind;
using age::engine::RootOwnerId;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__,           \
                         #condition);                                      \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

abi::CodeRange make_range(guest_ea begin, guest_ea end, ModuleId module) {
    abi::CodeRange range;
    range.begin = begin;
    range.end = end;
    range.module = module;
    range.role = abi::RangeRole::NormalBody;
    return range;
}

ModuleFnDesc make_root(guest_ea ea, ModuleId module, RootKind kind, u32 rva,
                       RootOwnerId owner, const char* name = nullptr,
                       u16 ordinal = 0, bool has_ordinal = false) {
    ModuleFnDesc root{};
    root.ea = ea;
    root.module_id = module;
    root.root_kind = kind;
    root.export_name = name;
    root.ordinal = ordinal;
    root.has_ordinal = has_ordinal;
    root.owner = owner;
    root.rva = rva;
    return root;
}

codegen::FunctionExtent make_extent(guest_ea entry_ea, ModuleId module,
                                    std::vector<abi::CodeRange> ranges,
                                    bool complete = true) {
    codegen::FunctionExtent extent;
    extent.entry_ea = entry_ea;
    extent.module = module;
    extent.normal_ranges = std::move(ranges);
    extent.complete = complete;
    return extent;
}

codegen::FunctionExtent make_extent(guest_ea entry_ea, ModuleId module,
                                    guest_ea end, bool complete = true) {
    return make_extent(entry_ea, module, {make_range(entry_ea, end, module)},
                       complete);
}

analysis::DirectBranchEvidence make_evidence(analysis::DirectBranchKind kind,
                                            guest_ea source, guest_ea target,
                                            const char* mnemonic,
                                            u8 length = 5) {
    analysis::DirectBranchEvidence evidence;
    evidence.kind = kind;
    evidence.source_ea = source;
    evidence.target_ea = target;
    evidence.mnemonic = mnemonic;
    evidence.length = length;
    evidence.byte_count = length;
    evidence.bytes.fill(0);
    for (u8 i = 0; i < length && i < 15; ++i) {
        evidence.bytes[i] = static_cast<u8>(0x10 + i);
    }
    return evidence;
}

analysis::FunctionRootCandidate make_candidate(
    guest_ea ea, std::vector<analysis::DirectBranchEvidence> evidence) {
    analysis::FunctionRootCandidate candidate;
    candidate.ea = ea;
    candidate.rva = ea >= 0x400000u ? ea - 0x400000u : 0;
    candidate.evidence = std::move(evidence);
    return candidate;
}

analysis::DirectCallRootDiscovery make_s2(
    std::vector<analysis::FunctionRootCandidate> candidates) {
    analysis::DirectCallRootDiscovery s2;
    s2.candidates = std::move(candidates);
    return s2;
}

analysis::AddressTakenCandidate make_s3_candidate(
    guest_ea ea, analysis::AddressTakenClassification classification) {
    analysis::AddressTakenCandidate candidate;
    candidate.ea = ea;
    candidate.classification = classification;
    return candidate;
}

analysis::AddressTakenDiscovery make_s3(
    std::vector<analysis::AddressTakenCandidate> candidates) {
    analysis::AddressTakenDiscovery s3;
    s3.candidates = std::move(candidates);
    return s3;
}

analysis::LstCandidate make_s6_candidate(
    guest_ea ea, analysis::LstEntryDisposition disposition, guest_ea hint_end) {
    analysis::LstCandidate candidate;
    candidate.ea = ea;
    candidate.disposition = disposition;
    candidate.normal_entry_candidate =
        disposition == analysis::LstEntryDisposition::EntryCandidate;
    candidate.range.start_ea = ea;
    candidate.range.end_ea = hint_end;
    candidate.range.has_end = true;
    candidate.range.end_is_exclusive = true;
    candidate.range.end_kind = analysis::LstRangeEndKind::CollapsedByteSize;
    candidate.range.declared_byte_size = hint_end > ea ? hint_end - ea : 0;
    return candidate;
}

analysis::LstCandidateDiscovery make_s6(
    std::vector<analysis::LstCandidate> candidates) {
    analysis::LstCandidateDiscovery s6;
    s6.candidates = std::move(candidates);
    return s6;
}

abi::EntryOwnershipBuildResult build(
    const std::vector<ModuleFnDesc>& roots, ModuleId discovery_module,
    const analysis::DirectCallRootDiscovery* s2,
    const analysis::AddressTakenDiscovery* s3,
    const analysis::LstCandidateDiscovery* s6,
    const std::vector<codegen::FunctionExtent>& extents) {
    return abi::build_entry_ownership(
        std::span<const ModuleFnDesc>(roots.data(), roots.size()),
        discovery_module, s2, s3, s6,
        std::span<const codegen::FunctionExtent>(extents.data(),
                                                 extents.size()));
}

const abi::OwnershipEntry* find_entry(const abi::EntryOwnershipManifest& manifest,
                                      ModuleId module, guest_ea ea) {
    for (const abi::OwnershipEntry& entry : manifest.entries) {
        if (entry.module == module && entry.ea == ea) {
            return &entry;
        }
    }
    return nullptr;
}

const abi::OwnershipEdge* find_edge(const abi::EntryOwnershipManifest& manifest,
                                    guest_ea site, guest_ea callee,
                                    abi::OwnershipEdgeKind kind) {
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        if (edge.site_ea == site && edge.callee_ea == callee &&
            edge.kind == kind) {
            return &edge;
        }
    }
    return nullptr;
}

bool has_edge_at_site(const abi::EntryOwnershipManifest& manifest,
                      guest_ea site) {
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        if (edge.site_ea == site) {
            return true;
        }
    }
    return false;
}

bool has_edge_with_callee(const abi::EntryOwnershipManifest& manifest,
                          guest_ea callee) {
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        if (edge.callee_ea == callee) {
            return true;
        }
    }
    return false;
}

const abi::UnprovenRecord* find_unproven(
    const abi::EntryOwnershipManifest& manifest, guest_ea ea,
    abi::UnprovenReason reason) {
    for (const abi::UnprovenRecord& record : manifest.unproven) {
        if (record.ea == ea && record.reason == reason) {
            return &record;
        }
    }
    return nullptr;
}

const abi::UnprovenRecord* find_unproven_at(
    const abi::EntryOwnershipManifest& manifest, guest_ea ea,
    guest_ea related_ea, abi::UnprovenReason reason) {
    for (const abi::UnprovenRecord& record : manifest.unproven) {
        if (record.ea == ea && record.related_ea == related_ea &&
            record.reason == reason) {
            return &record;
        }
    }
    return nullptr;
}

bool has_source(const std::vector<abi::EntryEvidenceSource>& sources,
                abi::EntryEvidenceSource source) {
    return std::find(sources.begin(), sources.end(), source) != sources.end();
}

bool any_entry_has_source(const abi::EntryOwnershipManifest& manifest,
                          abi::EntryEvidenceSource source) {
    for (const abi::OwnershipEntry& entry : manifest.entries) {
        if (has_source(entry.sources, source)) {
            return true;
        }
    }
    return false;
}

bool has_issue(const abi::EntryOwnershipBuildResult& result,
               abi::OwnershipIssueCode code) {
    for (const abi::OwnershipIssue& issue : result.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

bool has_issue_at(const abi::EntryOwnershipBuildResult& result,
                  abi::OwnershipIssueCode code, guest_ea ea) {
    for (const abi::OwnershipIssue& issue : result.issues) {
        if (issue.code == code && issue.ea == ea) {
            return true;
        }
    }
    return false;
}

bool has_issue_at_pair(const abi::EntryOwnershipBuildResult& result,
                       abi::OwnershipIssueCode code, guest_ea ea,
                       guest_ea other_ea) {
    for (const abi::OwnershipIssue& issue : result.issues) {
        if (issue.code == code && issue.ea == ea &&
            issue.other_ea == other_ea) {
            return true;
        }
    }
    return false;
}

bool manifest_empty(const abi::EntryOwnershipManifest& manifest) {
    return manifest.entries.empty() && manifest.edges.empty() &&
           manifest.unproven.empty();
}

std::vector<abi::EntryEvidenceSource> normalized_sources(
    std::initializer_list<abi::EntryEvidenceSource> sources) {
    std::vector<abi::EntryEvidenceSource> result(sources);
    std::sort(result.begin(), result.end(),
              [](abi::EntryEvidenceSource a, abi::EntryEvidenceSource b) {
                  return static_cast<u8>(a) < static_cast<u8>(b);
              });
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::vector<abi::EntryEvidenceSource> expected_s2_sources(
    const analysis::FunctionRootCandidate& candidate) {
    std::vector<abi::EntryEvidenceSource> sources;
    for (const analysis::DirectBranchEvidence& evidence : candidate.evidence) {
        sources.push_back(evidence.kind == analysis::DirectBranchKind::Call
                              ? abi::EntryEvidenceSource::S2DirectCallTarget
                              : abi::EntryEvidenceSource::S2DirectJmpTarget);
    }
    std::sort(sources.begin(), sources.end(),
              [](abi::EntryEvidenceSource a, abi::EntryEvidenceSource b) {
                  return static_cast<u8>(a) < static_cast<u8>(b);
              });
    sources.erase(std::unique(sources.begin(), sources.end()), sources.end());
    return sources;
}

const analysis::FunctionRootCandidate* find_candidate(
    const analysis::DirectCallRootDiscovery& s2, guest_ea ea) {
    for (const analysis::FunctionRootCandidate& candidate : s2.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------

void test_root_entries_and_kinds() {
    std::string live_name = "ExportOne";
    std::vector<ModuleFnDesc> roots;
    roots.push_back(make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 11));
    roots.push_back(make_root(0x402000u, 1, RootKind::Export, 0x2000u, 11,
                              live_name.c_str(), 7, true));
    roots.push_back(make_root(0x403000u, 1, RootKind::DllEntry, 0x3000u, 12));
    roots.push_back(make_root(0x404000u, 1, RootKind::InitTable, 0x4000u, 13));
    roots.push_back(make_root(0x405000u, 1, RootKind::AtexitTarget, 0x5000u, 14));
    roots.push_back(make_root(0x406000u, 1, RootKind::OtherAddressTaken, 0x6000u, 15));

    std::vector<codegen::FunctionExtent> extents;
    for (const ModuleFnDesc& root : roots) {
        extents.push_back(make_extent(root.ea, root.module_id, root.ea + 0x10u));
    }

    const abi::EntryOwnershipBuildResult result =
        build(roots, 1, nullptr, nullptr, nullptr, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == roots.size());
    CHECK(result.manifest.edges.empty());

    // The manifest owns the export name: mutate the input storage after build.
    live_name.assign("changed-after-build");

    struct ExpectedRoot {
        guest_ea ea;
        RootKind kind;
        RootOwnerId owner;
        abi::EntryEvidenceSource source;
    };
    const ExpectedRoot expected[] = {
        {0x401000u, RootKind::Entry, 11, abi::EntryEvidenceSource::PeEntry},
        {0x402000u, RootKind::Export, 11, abi::EntryEvidenceSource::PeExport},
        {0x403000u, RootKind::DllEntry, 12, abi::EntryEvidenceSource::PeDllEntry},
        {0x404000u, RootKind::InitTable, 13, abi::EntryEvidenceSource::PeInitTable},
        {0x405000u, RootKind::AtexitTarget, 14, abi::EntryEvidenceSource::PeAtexitTarget},
        {0x406000u, RootKind::OtherAddressTaken, 15, abi::EntryEvidenceSource::PeOtherAddressTaken},
    };
    guest_ea last_ea = 0;
    for (const ExpectedRoot& want : expected) {
        const abi::OwnershipEntry* entry =
            find_entry(result.manifest, 1, want.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->ea == want.ea);
        CHECK(entry->module == 1);
        CHECK(entry->is_root);
        CHECK(entry->root_kind == want.kind);
        CHECK(entry->root_owner == want.owner);
        CHECK(entry->rva == want.ea - 0x400000u);
        CHECK(entry->sources == normalized_sources({want.source}));
        CHECK(entry->ranges.size() == 1);
        if (entry->ranges.size() == 1) {
            CHECK(entry->ranges[0].begin == want.ea);
            CHECK(entry->ranges[0].end == want.ea + 0x10u);
            CHECK(entry->ranges[0].module == 1);
            CHECK(entry->ranges[0].role == abi::RangeRole::NormalBody);
        }
        CHECK(entry->ea > last_ea);
        last_ea = entry->ea;
        if (want.kind == RootKind::Export) {
            CHECK(entry->has_export_name);
            CHECK(entry->export_name == "ExportOne");
            CHECK(entry->has_export_ordinal);
            CHECK(entry->export_ordinal == 7);
        } else {
            CHECK(!entry->has_export_name);
            CHECK(entry->export_name.empty());
            CHECK(!entry->has_export_ordinal);
            CHECK(entry->export_ordinal == 0);
        }
    }
}

void test_root_invalid_and_duplicate() {
    // Duplicate root (module, ea).
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
            make_root(0x401000u, 1, RootKind::Export, 0x1000u, 2),
        };
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x401000u, 1, 0x401010u),
        };
        const auto result = build(roots, 1, nullptr, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::RootDuplicate,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
    // Root ea == 0.
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0u, 1, RootKind::Entry, 0u, 1),
        };
        const auto result = build(roots, 1, nullptr, nullptr, nullptr, {});
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::RootInvalid, 0u));
        CHECK(manifest_empty(result.manifest));
    }
    // Unknown root kind.
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0x401000u, 1, static_cast<RootKind>(99), 0x1000u, 1),
        };
        const auto result = build(roots, 1, nullptr, nullptr, nullptr, {});
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::RootInvalid,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
}

void test_root_extent_failures() {
    const ModuleFnDesc root =
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1);

    // Missing extent.
    {
        const auto result = build({root}, 1, nullptr, nullptr, nullptr, {});
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::ExtentMissing,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
    // Incomplete extent.
    {
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x401000u, 1, 0x401010u, false),
        };
        const auto result = build({root}, 1, nullptr, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::ExtentIncomplete,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
    // Structural invalid extents.
    {
        struct Case {
            codegen::FunctionExtent extent;
        };
        std::vector<codegen::FunctionExtent> cases;

        // begin == end.
        cases.push_back(make_extent(0x401000u, 1,
                                    std::vector<abi::CodeRange>{
                                        make_range(0x401000u, 0x401000u, 1)}));
        // Non-NormalBody role (the enum currently only has NormalBody; this
        // synthetic value proves the explicit role check is live).
        {
            abi::CodeRange range = make_range(0x401000u, 0x401010u, 1);
            range.role = static_cast<abi::RangeRole>(77);
            cases.push_back(make_extent(0x401000u, 1, {range}));
        }
        // range.module differs from extent.module.
        cases.push_back(make_extent(
            0x401000u, 1,
            std::vector<abi::CodeRange>{make_range(0x401000u, 0x401010u, 2)}));
        // Range begins before entry_ea (with another range at entry_ea).
        cases.push_back(make_extent(
            0x401000u, 1,
            std::vector<abi::CodeRange>{
                make_range(0x401000u, 0x401010u, 1),
                make_range(0x400F00u, 0x400F10u, 1)}));
        // No range begins at entry_ea.
        cases.push_back(make_extent(
            0x401000u, 1,
            std::vector<abi::CodeRange>{make_range(0x401010u, 0x401020u, 1)}));
        // Internal range overlap.
        cases.push_back(make_extent(
            0x401000u, 1,
            std::vector<abi::CodeRange>{
                make_range(0x401000u, 0x401030u, 1),
                make_range(0x401020u, 0x401040u, 1)}));

        for (const codegen::FunctionExtent& extent : cases) {
            const auto result =
                build({root}, 1, nullptr, nullptr, nullptr, {extent});
            CHECK(!result.ok);
            CHECK(has_issue_at(result, abi::OwnershipIssueCode::ExtentInvalid,
                               0x401000u));
            CHECK(manifest_empty(result.manifest));
        }
    }
    // Duplicate (module, entry_ea) extents.
    {
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x401000u, 1, 0x401010u),
            make_extent(0x401000u, 1, 0x401010u),
        };
        const auto result = build({root}, 1, nullptr, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at(result, abi::OwnershipIssueCode::ExtentDuplicate,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
    // Root/module mismatch: same EA, extent belongs to another module.
    {
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x401000u, 2, 0x401010u),
        };
        const auto result = build({root}, 1, nullptr, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at(result,
                           abi::OwnershipIssueCode::ExtentModuleMismatch,
                           0x401000u));
        CHECK(manifest_empty(result.manifest));
    }
}

void test_s2_chain_edges_and_merge() {
    std::vector<ModuleFnDesc> roots = {
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
    };
    analysis::DirectCallRootDiscovery s2 = make_s2({
        // Same EA as the root: merge sources, no duplicate entry.
        make_candidate(0x401000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x404008u, 0x401000u, "call")}),
        // Call target from the root and jmp target from 0x404000: both sources.
        make_candidate(
            0x403000u,
            {make_evidence(analysis::DirectBranchKind::Call, 0x401008u,
                           0x403000u, "call"),
             make_evidence(analysis::DirectBranchKind::Jmp, 0x40400Cu,
                           0x403000u, "jmp")}),
        // Tail jmp target from the root.
        make_candidate(0x404000u,
                       {make_evidence(analysis::DirectBranchKind::Jmp,
                                      0x40100Cu, 0x404000u, "jmp")}),
        // Local jmp target inside 0x404000's own range: mid-entry, no edge.
        make_candidate(0x404010u,
                       {make_evidence(analysis::DirectBranchKind::Jmp,
                                      0x404004u, 0x404010u, "jmp")}),
        // Call target from 0x403000.
        make_candidate(0x405000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x403010u, 0x405000u, "call")}),
    });
    std::vector<codegen::FunctionExtent> extents = {
        make_extent(0x401000u, 1, 0x401020u),
        make_extent(0x403000u, 1, 0x403020u),
        make_extent(0x404000u, 1, 0x404020u),
        make_extent(0x405000u, 1, 0x405010u),
    };

    const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == 4);

    const abi::OwnershipEntry* root_entry =
        find_entry(result.manifest, 1, 0x401000u);
    CHECK(root_entry != nullptr);
    if (root_entry != nullptr) {
        CHECK(root_entry->is_root);
        CHECK(root_entry->sources ==
              normalized_sources({abi::EntryEvidenceSource::PeEntry,
                                  abi::EntryEvidenceSource::S2DirectCallTarget}));
    }

    const abi::OwnershipEntry* call_entry =
        find_entry(result.manifest, 1, 0x403000u);
    CHECK(call_entry != nullptr);
    if (call_entry != nullptr) {
        CHECK(!call_entry->is_root);
        CHECK(call_entry->rva == 0x3000u);
        CHECK(call_entry->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget,
                                  abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }
    const abi::OwnershipEntry* jmp_entry =
        find_entry(result.manifest, 1, 0x404000u);
    CHECK(jmp_entry != nullptr);
    if (jmp_entry != nullptr) {
        CHECK(!jmp_entry->is_root);
        CHECK(jmp_entry->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }
    const abi::OwnershipEntry* fifth_entry =
        find_entry(result.manifest, 1, 0x405000u);
    CHECK(fifth_entry != nullptr);
    if (fifth_entry != nullptr) {
        CHECK(!fifth_entry->is_root);
        CHECK(fifth_entry->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget}));
    }
    CHECK(find_entry(result.manifest, 1, 0x404010u) == nullptr);

    const abi::OwnershipEdge* edge1 =
        find_edge(result.manifest, 0x401008u, 0x403000u,
                  abi::OwnershipEdgeKind::DirectCall);
    CHECK(edge1 != nullptr);
    if (edge1 != nullptr) {
        CHECK(edge1->owner_ea == 0x401000u);
        CHECK(edge1->callee_ea == 0x403000u);
        CHECK(edge1->module == 1);
        CHECK(edge1->mnemonic == "call");
        CHECK(edge1->length == 5);
        CHECK(edge1->byte_count == 5);
        CHECK(edge1->bytes[0] == 0x10);
        CHECK(edge1->bytes[4] == 0x14);
    }
    const abi::OwnershipEdge* edge2 =
        find_edge(result.manifest, 0x40100Cu, 0x404000u,
                  abi::OwnershipEdgeKind::TailJmp);
    CHECK(edge2 != nullptr);
    if (edge2 != nullptr) {
        CHECK(edge2->owner_ea == 0x401000u);
    }
    const abi::OwnershipEdge* edge3 =
        find_edge(result.manifest, 0x403010u, 0x405000u,
                  abi::OwnershipEdgeKind::DirectCall);
    CHECK(edge3 != nullptr);
    if (edge3 != nullptr) {
        CHECK(edge3->owner_ea == 0x403000u);
    }
    const abi::OwnershipEdge* edge4 =
        find_edge(result.manifest, 0x404008u, 0x401000u,
                  abi::OwnershipEdgeKind::DirectCall);
    CHECK(edge4 != nullptr);
    if (edge4 != nullptr) {
        CHECK(edge4->owner_ea == 0x404000u);
    }
    const abi::OwnershipEdge* edge5 =
        find_edge(result.manifest, 0x40400Cu, 0x403000u,
                  abi::OwnershipEdgeKind::TailJmp);
    CHECK(edge5 != nullptr);
    if (edge5 != nullptr) {
        CHECK(edge5->owner_ea == 0x404000u);
    }
    CHECK(result.manifest.edges.size() == 5);
    CHECK(!has_edge_at_site(result.manifest, 0x404004u));

    const abi::UnprovenRecord* mid =
        find_unproven(result.manifest, 0x404010u,
                      abi::UnprovenReason::MidEntry);
    CHECK(mid != nullptr);
    if (mid != nullptr) {
        CHECK(mid->related_ea == 0);
        CHECK(mid->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }
    CHECK(result.manifest.unproven.size() == 1);
}

void test_no_owner_and_target_not_entry() {
    std::vector<ModuleFnDesc> roots = {
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
    };
    analysis::DirectCallRootDiscovery s2 = make_s2({
        make_candidate(
            0x403000u,
            {make_evidence(analysis::DirectBranchKind::Call, 0x401040u,
                           0x403000u, "call"),
             make_evidence(analysis::DirectBranchKind::Call, 0x402000u,
                           0x403000u, "call")}),
        make_candidate(0x404000u,
                       {make_evidence(analysis::DirectBranchKind::Jmp,
                                      0x401044u, 0x404000u, "jmp")}),
        make_candidate(0x405000u,
                       {make_evidence(analysis::DirectBranchKind::Jmp,
                                      0x401010u, 0x405000u, "jmp")}),
        make_candidate(0x406000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x401014u, 0x406000u, "call")}),
    });
    std::vector<codegen::FunctionExtent> extents = {
        make_extent(0x401000u, 1, 0x401040u),
        make_extent(0x403000u, 1, 0x403010u),
        make_extent(0x404000u, 1, 0x404010u),
    };

    const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == 3);
    CHECK(result.manifest.edges.empty());

    const abi::UnprovenRecord* no_owner_end =
        find_unproven_at(result.manifest, 0x401040u, 0x403000u,
                         abi::UnprovenReason::NoOwnerEntry);
    CHECK(no_owner_end != nullptr);
    if (no_owner_end != nullptr) {
        CHECK(no_owner_end->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget}));
    }
    const abi::UnprovenRecord* no_owner_gap =
        find_unproven_at(result.manifest, 0x402000u, 0x403000u,
                         abi::UnprovenReason::NoOwnerEntry);
    CHECK(no_owner_gap != nullptr);
    const abi::UnprovenRecord* jmp_no_owner =
        find_unproven_at(result.manifest, 0x401044u, 0x404000u,
                         abi::UnprovenReason::NoOwnerEntry);
    CHECK(jmp_no_owner != nullptr);
    if (jmp_no_owner != nullptr) {
        CHECK(jmp_no_owner->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }

    const abi::UnprovenRecord* jmp_target =
        find_unproven(result.manifest, 0x405000u,
                      abi::UnprovenReason::ExtentMissing);
    CHECK(jmp_target != nullptr);
    if (jmp_target != nullptr) {
        CHECK(jmp_target->related_ea == 0);
        CHECK(jmp_target->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }
    const abi::UnprovenRecord* call_target =
        find_unproven(result.manifest, 0x406000u,
                      abi::UnprovenReason::ExtentMissing);
    CHECK(call_target != nullptr);
    if (call_target != nullptr) {
        CHECK(call_target->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget}));
    }
    // The target already has its own candidate-level unproven record; no
    // duplicate edge-site fallback records are invented.
    CHECK(find_unproven_at(result.manifest, 0x401010u, 0x405000u,
                           abi::UnprovenReason::TailTargetNotEntry) == nullptr);
    CHECK(find_unproven_at(result.manifest, 0x401014u, 0x406000u,
                           abi::UnprovenReason::CalleeNotEntry) == nullptr);
    CHECK(find_unproven(result.manifest, 0x401010u,
                        abi::UnprovenReason::TailTargetNotEntry) == nullptr);
    CHECK(find_unproven(result.manifest, 0x401014u,
                        abi::UnprovenReason::CalleeNotEntry) == nullptr);
    CHECK(result.manifest.unproven.size() == 5);
}

void test_edge_fallback_reasons() {
    std::vector<ModuleFnDesc> roots = {
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
    };
    analysis::DirectCallRootDiscovery s2 = make_s2({
        make_candidate(
            0x403000u,
            {make_evidence(analysis::DirectBranchKind::Call, 0x401008u,
                           0x409000u, "call"),
             make_evidence(analysis::DirectBranchKind::Jmp, 0x40100Cu,
                           0x40A000u, "jmp")}),
    });
    std::vector<codegen::FunctionExtent> extents = {
        make_extent(0x401000u, 1, 0x401040u),
        make_extent(0x403000u, 1, 0x403010u),
    };

    const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == 2);
    CHECK(result.manifest.edges.empty());

    const abi::UnprovenRecord* callee_missing =
        find_unproven_at(result.manifest, 0x401008u, 0x409000u,
                         abi::UnprovenReason::CalleeNotEntry);
    CHECK(callee_missing != nullptr);
    if (callee_missing != nullptr) {
        CHECK(callee_missing->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget}));
    }
    const abi::UnprovenRecord* tail_missing =
        find_unproven_at(result.manifest, 0x40100Cu, 0x40A000u,
                         abi::UnprovenReason::TailTargetNotEntry);
    CHECK(tail_missing != nullptr);
    if (tail_missing != nullptr) {
        CHECK(tail_missing->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectJmpTarget}));
    }
    CHECK(result.manifest.unproven.size() == 2);
}

void test_mid_entry_and_overlaps() {
    // Candidate target inside another entry's range but not at its start:
    // unproven(MidEntry), not a hard failure and not a new entry.
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
        };
        analysis::DirectCallRootDiscovery s2 = make_s2({
            make_candidate(0x401080u,
                           {make_evidence(analysis::DirectBranchKind::Call,
                                          0x401008u, 0x401080u, "call")}),
        });
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x401000u, 1, 0x401100u),
            make_extent(0x401080u, 1, 0x4010C0u),
        };
        const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
        CHECK(result.ok);
        CHECK(result.issues.empty());
        CHECK(result.manifest.entries.size() == 1);
        CHECK(find_entry(result.manifest, 1, 0x401080u) == nullptr);
        const abi::UnprovenRecord* mid =
            find_unproven(result.manifest, 0x401080u,
                          abi::UnprovenReason::MidEntry);
        CHECK(mid != nullptr);
        CHECK(result.manifest.edges.empty());
    }
    // Root inside another root's range: hard CodeOverlap, no downgrade.
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0x402000u, 1, RootKind::Entry, 0x2000u, 1),
            make_root(0x402080u, 1, RootKind::Entry, 0x2080u, 2),
        };
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x402000u, 1, 0x402100u),
            make_extent(0x402080u, 1, 0x4020C0u),
        };
        const auto result = build(roots, 1, nullptr, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at_pair(result, abi::OwnershipIssueCode::CodeOverlap,
                                0x402080u, 0x402000u));
        CHECK(manifest_empty(result.manifest));
    }
    // Root inside an S2 entry's range: hard CodeOverlap; the root is not
    // downgraded and the S2 entry is not silently selected.
    {
        std::vector<ModuleFnDesc> roots = {
            make_root(0x403200u, 1, RootKind::Entry, 0x3200u, 1),
        };
        analysis::DirectCallRootDiscovery s2 = make_s2({
            make_candidate(0x403000u,
                           {make_evidence(analysis::DirectBranchKind::Call,
                                          0x403008u, 0x403000u, "call")}),
        });
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x403200u, 1, 0x403240u),
            make_extent(0x403000u, 1, 0x403300u),
        };
        const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue_at_pair(result, abi::OwnershipIssueCode::CodeOverlap,
                                0x403200u, 0x403000u));
        CHECK(manifest_empty(result.manifest));
    }
    // S2/S2 range overlap without either entry EA inside the other's ranges
    // (non-contiguous extent): hard CodeOverlap.
    {
        analysis::DirectCallRootDiscovery s2 = make_s2({
            make_candidate(0x404000u,
                           {make_evidence(analysis::DirectBranchKind::Call,
                                          0x404008u, 0x404000u, "call")}),
            make_candidate(0x404200u,
                           {make_evidence(analysis::DirectBranchKind::Call,
                                          0x404208u, 0x404200u, "call")}),
        });
        std::vector<codegen::FunctionExtent> extents = {
            make_extent(0x404000u, 1,
                        std::vector<abi::CodeRange>{
                            make_range(0x404000u, 0x404010u, 1),
                            make_range(0x404300u, 0x404320u, 1)}),
            make_extent(0x404200u, 1, 0x404310u),
        };
        const auto result = build({}, 1, &s2, nullptr, nullptr, extents);
        CHECK(!result.ok);
        CHECK(has_issue(result, abi::OwnershipIssueCode::CodeOverlap));
        CHECK(manifest_empty(result.manifest));
    }
}

void test_extent_sources_s3_s6_unproven() {
    std::vector<ModuleFnDesc> roots = {
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
    };
    analysis::DirectCallRootDiscovery s2 = make_s2({
        make_candidate(0x408000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x401008u, 0x408000u, "call")}),
        make_candidate(0x409000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x40100Cu, 0x409000u, "call")}),
        make_candidate(0x40A000u,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      0x401010u, 0x40A000u, "call")}),
    });
    analysis::AddressTakenDiscovery s3 = make_s3({
        make_s3_candidate(0x501000u,
                          analysis::AddressTakenClassification::T_FNPTR),
        make_s3_candidate(0x501010u,
                          analysis::AddressTakenClassification::T_DATA),
        make_s3_candidate(0x501020u,
                          analysis::AddressTakenClassification::Pending),
    });
    analysis::LstCandidateDiscovery s6 = make_s6({
        make_s6_candidate(0x502000u,
                          analysis::LstEntryDisposition::EntryCandidate,
                          0x503000u),
        make_s6_candidate(0x502100u, analysis::LstEntryDisposition::ChunkHint,
                          0x502200u),
        make_s6_candidate(0x502200u, analysis::LstEntryDisposition::BoundaryHint,
                          0x502300u),
        // A .lst hint on an existing root must not change its ranges.
        make_s6_candidate(0x401000u,
                          analysis::LstEntryDisposition::EntryCandidate,
                          0x409000u),
    });
    std::vector<codegen::FunctionExtent> extents = {
        make_extent(0x401000u, 1, 0x401040u),
        make_extent(0x405000u, 1, 0x405010u),  // valid, unreferenced
        make_extent(0x406000u, 1, 0x406010u, false),  // incomplete, unreferenced
        make_extent(0x407000u, 1,
                    std::vector<abi::CodeRange>{
                        make_range(0x407000u, 0x407000u, 1)}),  // invalid, unref
        make_extent(0x409000u, 1,
                    std::vector<abi::CodeRange>{
                        make_range(0x409000u, 0x409010u, 1),
                        make_range(0x409005u, 0x409020u, 1)}),  // invalid, ref
        make_extent(0x40A000u, 1, 0x40A010u, false),  // incomplete, referenced
    };

    const auto result = build(roots, 1, &s2, &s3, &s6, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == 1);

    const abi::OwnershipEntry* entry =
        find_entry(result.manifest, 1, 0x401000u);
    CHECK(entry != nullptr);
    if (entry != nullptr) {
        std::vector<abi::CodeRange> expected_ranges = {
            make_range(0x401000u, 0x401040u, 1),
        };
        CHECK(entry->ranges == expected_ranges);
    }
    CHECK(find_entry(result.manifest, 1, 0x405000u) == nullptr);
    CHECK(find_entry(result.manifest, 1, 0x502000u) == nullptr);

    struct Expected {
        guest_ea ea;
        abi::UnprovenReason reason;
        abi::EntryEvidenceSource source;
        bool expect_source;
    };
    const Expected expected[] = {
        {0x405000u, abi::UnprovenReason::ExtentWithoutSource,
         abi::EntryEvidenceSource::PeEntry, false},
        {0x406000u, abi::UnprovenReason::ExtentWithoutSource,
         abi::EntryEvidenceSource::PeEntry, false},
        {0x407000u, abi::UnprovenReason::ExtentInvalid,
         abi::EntryEvidenceSource::PeEntry, false},
        {0x408000u, abi::UnprovenReason::ExtentMissing,
         abi::EntryEvidenceSource::S2DirectCallTarget, true},
        {0x409000u, abi::UnprovenReason::ExtentInvalid,
         abi::EntryEvidenceSource::S2DirectCallTarget, true},
        {0x40A000u, abi::UnprovenReason::ExtentIncomplete,
         abi::EntryEvidenceSource::S2DirectCallTarget, true},
        {0x501000u, abi::UnprovenReason::S3NotEntry,
         abi::EntryEvidenceSource::S3AddressTakenFnptr, true},
        {0x501010u, abi::UnprovenReason::S3NotEntry,
         abi::EntryEvidenceSource::S3AddressTakenData, true},
        {0x501020u, abi::UnprovenReason::S3NotEntry,
         abi::EntryEvidenceSource::S3AddressTakenPending, true},
        {0x502000u, abi::UnprovenReason::S6NotEntry,
         abi::EntryEvidenceSource::S6FunctionHint, true},
        {0x502100u, abi::UnprovenReason::S6NotEntry,
         abi::EntryEvidenceSource::S6ChunkHint, true},
        {0x502200u, abi::UnprovenReason::S6NotEntry,
         abi::EntryEvidenceSource::S6BoundaryHint, true},
        {0x401000u, abi::UnprovenReason::S6NotEntry,
         abi::EntryEvidenceSource::S6FunctionHint, true},
    };
    for (const Expected& want : expected) {
        const abi::UnprovenRecord* record =
            find_unproven(result.manifest, want.ea, want.reason);
        CHECK(record != nullptr);
        if (record == nullptr) {
            continue;
        }
        if (want.expect_source) {
            CHECK(has_source(record->sources, want.source));
        } else {
            CHECK(record->sources.empty());
        }
        CHECK(record->related_ea == 0);
    }
    CHECK(result.manifest.unproven.size() == 13);
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S3AddressTakenFnptr));
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S3AddressTakenData));
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S3AddressTakenPending));
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S6FunctionHint));
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S6ChunkHint));
    CHECK(!any_entry_has_source(result.manifest,
                                abi::EntryEvidenceSource::S6BoundaryHint));
}

void test_multi_module_discovery() {
    std::vector<ModuleFnDesc> roots = {
        make_root(0x401000u, 1, RootKind::Entry, 0x1000u, 1),
        make_root(0x402000u, 2, RootKind::Entry, 0x2000u, 2),
    };
    analysis::DirectCallRootDiscovery s2 = make_s2({
        make_candidate(
            0x402000u,
            {make_evidence(analysis::DirectBranchKind::Call, 0x401008u,
                           0x402000u, "call"),
             make_evidence(analysis::DirectBranchKind::Call, 0x402008u,
                           0x402000u, "call")}),
    });
    std::vector<codegen::FunctionExtent> extents = {
        make_extent(0x401000u, 1, 0x401040u),
        make_extent(0x402000u, 1, 0x402020u),
        make_extent(0x402000u, 2, 0x402040u),
    };

    const auto result = build(roots, 1, &s2, nullptr, nullptr, extents);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.manifest.entries.size() == 3);

    const abi::OwnershipEntry* module1_root =
        find_entry(result.manifest, 1, 0x401000u);
    const abi::OwnershipEntry* module1_s2 =
        find_entry(result.manifest, 1, 0x402000u);
    const abi::OwnershipEntry* module2_root =
        find_entry(result.manifest, 2, 0x402000u);
    CHECK(module1_root != nullptr);
    CHECK(module1_s2 != nullptr);
    CHECK(module2_root != nullptr);
    if (module1_s2 != nullptr) {
        CHECK(!module1_s2->is_root);
        CHECK(module1_s2->sources ==
              normalized_sources({abi::EntryEvidenceSource::S2DirectCallTarget}));
    }
    if (module2_root != nullptr) {
        CHECK(module2_root->is_root);
        CHECK(module2_root->sources ==
              normalized_sources({abi::EntryEvidenceSource::PeEntry}));
    }

    // Sorted by (module, ea): module 1 entries before module 2.
    std::size_t module2_index = result.manifest.entries.size();
    for (std::size_t i = 0; i < result.manifest.entries.size(); ++i) {
        if (result.manifest.entries[i].module == 2) {
            module2_index = i;
            break;
        }
    }
    CHECK(module2_index == 2);
    for (std::size_t i = 0; i < module2_index; ++i) {
        CHECK(result.manifest.entries[i].module == 1);
    }

    // Owner and callee lookup stay in discovery_module (1), even though the
    // site/target EA also lies in module 2's root range.
    const abi::OwnershipEdge* edge1 =
        find_edge(result.manifest, 0x401008u, 0x402000u,
                  abi::OwnershipEdgeKind::DirectCall);
    CHECK(edge1 != nullptr);
    if (edge1 != nullptr) {
        CHECK(edge1->owner_ea == 0x401000u);
        CHECK(edge1->module == 1);
    }
    const abi::OwnershipEdge* edge2 =
        find_edge(result.manifest, 0x402008u, 0x402000u,
                  abi::OwnershipEdgeKind::DirectCall);
    CHECK(edge2 != nullptr);
    if (edge2 != nullptr) {
        CHECK(edge2->owner_ea == 0x402000u);  // module 1 entry, not module 2 root
        CHECK(edge2->module == 1);
    }
}

void test_synthetic() {
    test_root_entries_and_kinds();
    test_root_invalid_and_duplicate();
    test_root_extent_failures();
    test_s2_chain_edges_and_merge();
    test_no_owner_and_target_not_entry();
    test_edge_fallback_reasons();
    test_mid_entry_and_overlaps();
    test_extent_sources_s3_s6_unproven();
    test_multi_module_discovery();
}

// ---------------------------------------------------------------------------
// Real AGE asset branch. Extents below are TEST-PROVIDED known-extent fixtures
// for ownership-rule probing only; they are NOT 03 recovery results and are not
// a product claim that these are the functions' real ranges. EA values are
// probe identity anchors for the startup chain.

constexpr guest_ea kStartupEntryEa = 0x004EDBDEu;
constexpr guest_ea kStartupTmainEa = 0x004EDA71u;
constexpr guest_ea kStartupWinMainEa = 0x004BA890u;
constexpr guest_ea kStartupJmpSiteEa = 0x004EDBE3u;
constexpr guest_ea kStartupCallSiteEa = 0x004EDB86u;

const char* root_kind_text(RootKind kind) {
    switch (kind) {
        case RootKind::Entry:
            return "Entry";
        case RootKind::DllEntry:
            return "DllEntry";
        case RootKind::Export:
            return "Export";
        case RootKind::InitTable:
            return "InitTable";
        case RootKind::AtexitTarget:
            return "AtexitTarget";
        case RootKind::OtherAddressTaken:
            return "OtherAddressTaken";
    }
    return "?";
}

void check_s3_not_entries(const abi::EntryOwnershipManifest& manifest,
                          const analysis::AddressTakenDiscovery& s3) {
    for (const analysis::AddressTakenCandidate& candidate : s3.candidates) {
        const abi::UnprovenRecord* record =
            find_unproven(manifest, candidate.ea,
                          abi::UnprovenReason::S3NotEntry);
        CHECK(record != nullptr);
    }
    CHECK(!any_entry_has_source(manifest,
                                abi::EntryEvidenceSource::S3AddressTakenFnptr));
    CHECK(!any_entry_has_source(manifest,
                                abi::EntryEvidenceSource::S3AddressTakenData));
    CHECK(!any_entry_has_source(manifest,
                                abi::EntryEvidenceSource::S3AddressTakenPending));
}

void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[entry-ownership-real] asset=%s loaded=%s error='%s'\n",
                asset.c_str(), loaded ? "yes" : "no", error.c_str());
    CHECK(loaded);
    if (!loaded) {
        return;
    }
    const ModuleId module_id = 1;
    const RootOwnerId owner = 1;
    std::vector<ModuleFnDesc> roots;
    error.clear();
    const bool roots_ok =
        loader::collect_pe_roots(image, module_id, owner, &roots, &error);
    CHECK(roots_ok);
    if (!roots_ok) {
        return;
    }
    analysis::DirectCallRootDiscovery s2;
    error.clear();
    const bool s2_ok =
        analysis::discover_direct_call_jmp_targets(image, &s2, &error);
    CHECK(s2_ok);
    if (!s2_ok) {
        return;
    }
    analysis::AddressTakenDiscovery s3;
    error.clear();
    const bool s3_ok =
        analysis::discover_address_taken_targets(image, &s3, &error);
    CHECK(s3_ok);
    if (!s3_ok) {
        return;
    }

    std::printf("[entry-ownership-real] image_base=0x%08X entry_rva=0x%08X "
                "roots=%zu s2_candidates=%zu s2_accepted_edges=%zu "
                "s3_candidates=%zu\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.entry_rva), roots.size(),
                s2.candidates.size(), s2.accepted_edges, s3.candidates.size());
    for (const ModuleFnDesc& root : roots) {
        std::printf("[entry-ownership-real] root kind=%s ea=0x%08X rva=0x%08X "
                    "module=%u owner=%u name='%s'\n",
                    root_kind_text(root.root_kind),
                    static_cast<unsigned>(root.ea),
                    static_cast<unsigned>(root.rva),
                    static_cast<unsigned>(root.module_id),
                    static_cast<unsigned>(root.owner),
                    root.export_name != nullptr ? root.export_name : "");
    }
    CHECK(image.entry_rva != 0);
    const guest_ea entry_ea = image.image_base + image.entry_rva;
    CHECK(entry_ea == kStartupEntryEa);

    // The startup-chain S2 targets are located by probe identity; their
    // evidence is not supplied to the ownership builder beyond the normal S2
    // result.
    const analysis::FunctionRootCandidate* tmain_candidate =
        find_candidate(s2, kStartupTmainEa);
    const analysis::FunctionRootCandidate* winmain_candidate =
        find_candidate(s2, kStartupWinMainEa);
    CHECK(tmain_candidate != nullptr);
    CHECK(winmain_candidate != nullptr);
    if (tmain_candidate == nullptr || winmain_candidate == nullptr) {
        return;
    }

    // Test-provided known extents (NOT 03 recovery results).
    std::vector<codegen::FunctionExtent> root_extents;
    for (const ModuleFnDesc& root : roots) {
        codegen::FunctionExtent extent;
        extent.entry_ea = root.ea;
        extent.module = root.module_id;
        // Artificial endpoints for this probe: the entry fixture covers the
        // startup jmp site; non-entry roots get a small 16-byte fixture. They
        // are inputs to the ownership rules, not a declared real extent.
        const guest_ea length = root.root_kind == RootKind::Entry ? 0x0Au : 0x10u;
        extent.normal_ranges.push_back(
            make_range(root.ea, root.ea + length, root.module_id));
        extent.complete = true;
        root_extents.push_back(extent);
    }
    const codegen::FunctionExtent tmain_extent = make_extent(
        kStartupTmainEa, module_id,
        std::vector<abi::CodeRange>{
            make_range(kStartupTmainEa, entry_ea, module_id)});
    const codegen::FunctionExtent winmain_extent = make_extent(
        kStartupWinMainEa, module_id,
        std::vector<abi::CodeRange>{
            make_range(kStartupWinMainEa, 0x004BB616u, module_id)});

    // Case 1: roots only (no startup-chain target extents).
    {
        const auto result =
            build(roots, module_id, &s2, &s3, nullptr, root_extents);
        std::printf("[entry-ownership-real] case1 roots-only ok=%s "
                    "entries=%zu edges=%zu unproven=%zu issues=%zu\n",
                    result.ok ? "yes" : "no", result.manifest.entries.size(),
                    result.manifest.edges.size(),
                    result.manifest.unproven.size(), result.issues.size());
        CHECK(result.ok);
        CHECK(result.issues.empty());
        CHECK(result.manifest.entries.size() == roots.size());
        for (const ModuleFnDesc& root : roots) {
            const abi::OwnershipEntry* entry =
                find_entry(result.manifest, root.module_id, root.ea);
            CHECK(entry != nullptr);
            if (entry != nullptr) {
                CHECK(entry->is_root);
                CHECK(entry->root_kind == root.root_kind);
                CHECK(entry->root_owner == root.owner);
            }
        }
        for (const abi::OwnershipEntry& entry : result.manifest.entries) {
            CHECK(entry.is_root);
        }
        CHECK(find_entry(result.manifest, module_id, kStartupTmainEa) ==
              nullptr);
        CHECK(find_entry(result.manifest, module_id, kStartupWinMainEa) ==
              nullptr);

        const abi::UnprovenRecord* tmain_record =
            find_unproven(result.manifest, kStartupTmainEa,
                          abi::UnprovenReason::ExtentMissing);
        CHECK(tmain_record != nullptr);
        if (tmain_record != nullptr) {
            CHECK(has_source(tmain_record->sources,
                             abi::EntryEvidenceSource::S2DirectJmpTarget));
        }
        const abi::UnprovenRecord* winmain_record =
            find_unproven(result.manifest, kStartupWinMainEa,
                          abi::UnprovenReason::ExtentMissing);
        CHECK(winmain_record != nullptr);
        if (winmain_record != nullptr) {
            CHECK(has_source(winmain_record->sources,
                             abi::EntryEvidenceSource::S2DirectCallTarget));
        }
        CHECK(!has_edge_at_site(result.manifest, kStartupJmpSiteEa));
        CHECK(!has_edge_at_site(result.manifest, kStartupCallSiteEa));
        check_s3_not_entries(result.manifest, s3);
    }

    // Case 2: roots + startup-chain target extents.
    {
        std::vector<codegen::FunctionExtent> extents = root_extents;
        extents.push_back(tmain_extent);
        extents.push_back(winmain_extent);
        const auto result =
            build(roots, module_id, &s2, &s3, nullptr, extents);
        std::printf("[entry-ownership-real] case2 chain-extents ok=%s "
                    "entries=%zu edges=%zu unproven=%zu issues=%zu\n",
                    result.ok ? "yes" : "no", result.manifest.entries.size(),
                    result.manifest.edges.size(),
                    result.manifest.unproven.size(), result.issues.size());
        CHECK(result.ok);
        CHECK(result.issues.empty());

        const abi::OwnershipEntry* tmain_entry =
            find_entry(result.manifest, module_id, kStartupTmainEa);
        const abi::OwnershipEntry* winmain_entry =
            find_entry(result.manifest, module_id, kStartupWinMainEa);
        CHECK(tmain_entry != nullptr);
        CHECK(winmain_entry != nullptr);
        if (tmain_entry != nullptr) {
            CHECK(!tmain_entry->is_root);
            CHECK(tmain_entry->module == module_id);
            CHECK(tmain_entry->ranges == tmain_extent.normal_ranges);
            CHECK(tmain_entry->sources == expected_s2_sources(*tmain_candidate));
        }
        if (winmain_entry != nullptr) {
            CHECK(!winmain_entry->is_root);
            CHECK(winmain_entry->module == module_id);
            CHECK(winmain_entry->ranges == winmain_extent.normal_ranges);
            CHECK(winmain_entry->sources ==
                  expected_s2_sources(*winmain_candidate));
        }
        CHECK(find_entry(result.manifest, module_id, kStartupJmpSiteEa) ==
              nullptr);
        CHECK(find_entry(result.manifest, module_id, kStartupCallSiteEa) ==
              nullptr);

        const abi::OwnershipEdge* tail_edge =
            find_edge(result.manifest, kStartupJmpSiteEa, kStartupTmainEa,
                      abi::OwnershipEdgeKind::TailJmp);
        CHECK(tail_edge != nullptr);
        if (tail_edge != nullptr) {
            CHECK(tail_edge->owner_ea == entry_ea);
            CHECK(tail_edge->callee_ea == kStartupTmainEa);
            CHECK(tail_edge->module == module_id);
        }
        const abi::OwnershipEdge* call_edge =
            find_edge(result.manifest, kStartupCallSiteEa, kStartupWinMainEa,
                      abi::OwnershipEdgeKind::DirectCall);
        CHECK(call_edge != nullptr);
        if (call_edge != nullptr) {
            CHECK(call_edge->owner_ea == kStartupTmainEa);
            CHECK(call_edge->callee_ea == kStartupWinMainEa);
            CHECK(call_edge->module == module_id);
        }
        check_s3_not_entries(result.manifest, s3);
    }

    // Case 3a: removing any product root's extent is a hard ExtentMissing.
    {
        std::vector<codegen::FunctionExtent> extents = root_extents;
        extents.push_back(tmain_extent);
        extents.push_back(winmain_extent);
        for (std::size_t missing = 0; missing < roots.size(); ++missing) {
            std::vector<codegen::FunctionExtent> reduced;
            for (const codegen::FunctionExtent& extent : extents) {
                if (extent.module == roots[missing].module_id &&
                    extent.entry_ea == roots[missing].ea) {
                    continue;
                }
                reduced.push_back(extent);
            }
            const auto result =
                build(roots, module_id, &s2, &s3, nullptr, reduced);
            CHECK(!result.ok);
            bool found = false;
            for (const abi::OwnershipIssue& issue : result.issues) {
                if (issue.code == abi::OwnershipIssueCode::ExtentMissing &&
                    issue.ea == roots[missing].ea &&
                    issue.module == roots[missing].module_id) {
                    found = true;
                }
            }
            CHECK(found);
            CHECK(manifest_empty(result.manifest));
        }
    }

    // Case 3b: an extent for a mismatched EA does not satisfy the S2 target
    // and cannot create an entry for it.
    {
        std::vector<codegen::FunctionExtent> extents = root_extents;
        extents.push_back(winmain_extent);
        const guest_ea mismatch_ea = kStartupTmainEa + 0x1000u;
        extents.push_back(make_extent(mismatch_ea, module_id,
                                      mismatch_ea + 0x10u));
        const auto result =
            build(roots, module_id, &s2, &s3, nullptr, extents);
        std::printf("[entry-ownership-real] case3b mismatch ok=%s "
                    "entries=%zu edges=%zu unproven=%zu issues=%zu\n",
                    result.ok ? "yes" : "no", result.manifest.entries.size(),
                    result.manifest.edges.size(),
                    result.manifest.unproven.size(), result.issues.size());
        CHECK(result.ok);
        CHECK(result.issues.empty());
        CHECK(find_entry(result.manifest, module_id, kStartupTmainEa) ==
              nullptr);
        const abi::UnprovenRecord* target_missing =
            find_unproven(result.manifest, kStartupTmainEa,
                          abi::UnprovenReason::ExtentMissing);
        CHECK(target_missing != nullptr);
        const abi::UnprovenRecord* orphan =
            find_unproven(result.manifest, mismatch_ea,
                          abi::UnprovenReason::ExtentWithoutSource);
        CHECK(orphan != nullptr);
        CHECK(!has_edge_with_callee(result.manifest, kStartupTmainEa));
        const abi::UnprovenRecord* no_owner =
            find_unproven_at(result.manifest, kStartupCallSiteEa,
                             kStartupWinMainEa,
                             abi::UnprovenReason::NoOwnerEntry);
        CHECK(no_owner != nullptr);
        check_s3_not_entries(result.manifest, s3);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: %s [AGE.EXE]\n",
                     argc > 0 ? argv[0] : "probe");
        return 2;
    }

    test_synthetic();
    if (argc == 2) {
        test_real_asset(argv[1]);
    }

    if (g_failures != 0) {
        std::printf("age-engine-02-entry-ownership: FAIL (%d failure(s), %d "
                    "checks)\n",
                    g_failures, g_checks);
        return 1;
    }
    std::printf("age-engine-02-entry-ownership: PASS (%d checks%s)\n", g_checks,
                argc == 2 ? " incl. real asset" : "");
    return 0;
}
