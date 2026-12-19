// Module 02 slice 02-0c probe: non-root FunctionTable registration / generic
// deferred-entry attach + EntryOwnershipManifest -> FunctionTable consumer.
//
// Synthetic fixtures always run: they cover the manifest positive path,
// generic non-root registration/attach, root API compatibility, read-only
// preflight validation, the full deferred-entry completeness gate, and the
// consumer's preflight/commit failure atomicity (including root_not_declared).
// The optional argv[1] real-AGE branch loads the existing 01 Entry/Export roots
// and S2/S3 discovery data and supplies EXPLICIT test-provided FunctionExtent
// fixtures (not 03 recovery results and not a product claim about the real
// function ranges). It asserts relationships only, never fixed asset counts.
//
// This probe does not execute guest code, does not recover extents, does not
// read `.lst`/`.c`, and does not infer ABI or EH ownership. EA values in the
// real branch are probe identity anchors / fixture endpoints only.

#include "abi/entry_ownership.h"
#include "abi/entry_ownership_table.h"
#include "abi/function_table.h"
#include "analysis/function_discovery.h"
#include "codegen/function_extent.h"
#include "loader/module_roots.h"
#include "loader/pe_image.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace abi = age::engine::abi;
namespace analysis = age::engine::analysis;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
using age::engine::AbiId;
using age::engine::FnId;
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

// Synthetic fixture values (not game addresses or game counts).
constexpr ModuleId kModule = 3;
constexpr ModuleId kModule2 = 4;
constexpr ModuleId kModuleUnknown = 99;
constexpr RootOwnerId kOwner = 9;
constexpr guest_ea kBase = 0x400000;
constexpr u32 kModuleSize = 0x10000;
constexpr guest_ea kRoot0Ea = kBase + 0x1000;
constexpr guest_ea kRoot1Ea = kBase + 0x2000;
constexpr guest_ea kNonRootEa = kBase + 0x3000;
constexpr guest_ea kUnprovenS2Ea = kBase + 0x4000;
constexpr guest_ea kUnprovenS3Ea = kBase + 0x5000;
constexpr guest_ea kNewEa = kBase + 0x6000;
constexpr guest_ea kNextEa = kBase + 0x7000;

abi::CodeRange range_for(guest_ea begin, guest_ea end,
                         ModuleId module = kModule) {
    abi::CodeRange range;
    range.begin = begin;
    range.end = end;
    range.module = module;
    range.role = abi::RangeRole::NormalBody;
    return range;
}

std::span<const abi::CodeRange> one_range(const abi::CodeRange& range) {
    return std::span<const abi::CodeRange>(&range, 1);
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
    return make_extent(entry_ea, module,
                       std::vector<abi::CodeRange>{
                           range_for(entry_ea, end, module)},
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
    candidate.rva = ea >= kBase ? ea - kBase : 0;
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
    candidate.rva = ea >= kBase ? ea - kBase : 0;
    candidate.classification = classification;
    return candidate;
}

analysis::AddressTakenDiscovery make_s3(
    std::vector<analysis::AddressTakenCandidate> candidates) {
    analysis::AddressTakenDiscovery s3;
    s3.candidates = std::move(candidates);
    return s3;
}

abi::EntryOwnershipBuildResult build_manifest(
    const std::vector<ModuleFnDesc>& roots, ModuleId discovery_module,
    const analysis::DirectCallRootDiscovery* s2,
    const analysis::AddressTakenDiscovery* s3,
    const std::vector<codegen::FunctionExtent>& extents) {
    return abi::build_entry_ownership(
        std::span<const ModuleFnDesc>(roots.data(), roots.size()),
        discovery_module, s2, s3, nullptr,
        std::span<const codegen::FunctionExtent>(extents.data(),
                                                 extents.size()));
}

std::size_t find_entry_index(const abi::EntryOwnershipManifest& manifest,
                             ModuleId module, guest_ea ea) {
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        if (manifest.entries[i].module == module &&
            manifest.entries[i].ea == ea) {
            return i;
        }
    }
    return manifest.entries.size();
}

std::size_t find_root_index(const std::vector<ModuleFnDesc>& roots,
                            ModuleId module, guest_ea ea) {
    for (std::size_t i = 0; i < roots.size(); ++i) {
        if (roots[i].module_id == module && roots[i].ea == ea) {
            return i;
        }
    }
    return roots.size();
}

bool has_unproven(const abi::EntryOwnershipManifest& manifest, guest_ea ea,
                  abi::UnprovenReason reason) {
    for (const abi::UnprovenRecord& record : manifest.unproven) {
        if (record.ea == ea && record.reason == reason) {
            return true;
        }
    }
    return false;
}

bool has_edge(const abi::EntryOwnershipManifest& manifest, guest_ea site,
              guest_ea callee, abi::OwnershipEdgeKind kind) {
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        if (edge.site_ea == site && edge.callee_ea == callee &&
            edge.kind == kind) {
            return true;
        }
    }
    return false;
}

// Zero fixed params, I32 return in EAX (this_unused is caller metadata).
abi::GuestAbi zero_param_i32_abi(bool this_unused = true) {
    abi::GuestAbi value;
    value.arg_area_mode = abi::ArgAreaMode::Direct;
    value.this_unused = this_unused;
    value.params_count = 0;
    value.ret.kind = abi::RetKind::I32;
    value.ret.value_cls = abi::AbiClass::I32;
    value.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    value.ret.width_bits = 32;
    value.cleanup.owner = abi::CleanupOwner::Caller;
    value.cleanup.ret_imm_bytes = 0;
    value.cleanup.unique_ret = true;
    value.cleanup.normal_ret_count = 1;
    value.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    return value;
}

// Same structural AbiKey as zero_param_i32_abi() (arg_area/params/ret/regs),
// different per-entry metadata (this_unused/cleanup/writes/this_loc/id).
abi::GuestAbi zero_param_i32_abi_metadata_variant() {
    abi::GuestAbi value = zero_param_i32_abi(false);
    value.cleanup.owner = abi::CleanupOwner::Callee;
    value.cleanup.ret_imm_bytes = 8;
    value.cleanup.unique_ret = false;
    value.cleanup.normal_ret_count = 2;
    value.writes = abi::RegSet::of(abi::Reg::EAX);
    value.this_loc.kind = abi::Location::Kind::Reg;
    value.this_loc.reg = abi::Reg::ECX;
    value.this_loc.size = 4;
    return value;
}

// Snapshot of the observable table state used for "table unchanged" checks.
struct TableState {
    std::vector<FnId> ids;
    std::vector<guest_ea> eas;
    std::vector<std::vector<abi::CodeRange>> ranges;
    std::vector<AbiId> abi_ids;
    std::vector<bool> callable;
    std::vector<bool> is_root;
    std::vector<bool> exported;
};

TableState capture(const abi::FunctionTable& table) {
    TableState state;
    for (const abi::FunctionEntry& entry : table.entries()) {
        state.ids.push_back(entry.id);
        state.eas.push_back(entry.ea);
        state.ranges.push_back(entry.ranges);
        state.abi_ids.push_back(entry.abi_id);
        state.callable.push_back(entry.callable);
        state.is_root.push_back(entry.is_root);
        state.exported.push_back(entry.exported);
    }
    return state;
}

bool same_state(const TableState& a, const TableState& b) {
    return a.ids == b.ids && a.eas == b.eas && a.ranges == b.ranges &&
           a.abi_ids == b.abi_ids && a.callable == b.callable &&
           a.is_root == b.is_root && a.exported == b.exported;
}

bool setup_roots(abi::FunctionTable& table,
                 const std::vector<ModuleFnDesc>& roots,
                 abi::RootRegistrationResult* registration) {
    if (!table.add_module_image(abi::ModuleImageRange{kModule, kBase,
                                                      kModuleSize})) {
        return false;
    }
    *registration = table.register_module_functions(
        std::span<const ModuleFnDesc>(roots.data(), roots.size()));
    return registration->ok;
}

struct StandardFixture {
    std::vector<ModuleFnDesc> roots;
    std::vector<codegen::FunctionExtent> extents;
    analysis::DirectCallRootDiscovery s2;
    analysis::AddressTakenDiscovery s3;
    abi::EntryOwnershipBuildResult built;
};

StandardFixture make_standard_fixture() {
    StandardFixture f;
    f.roots.push_back(make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000,
                                kOwner));
    f.roots.push_back(make_root(kRoot1Ea, kModule, RootKind::Export, 0x2000,
                                kOwner, "exported_fn", 7, true));
    f.extents.push_back(make_extent(kRoot0Ea, kModule, kRoot0Ea + 0x10u));
    f.extents.push_back(make_extent(kRoot1Ea, kModule, kRoot1Ea + 0x10u));
    f.extents.push_back(make_extent(kNonRootEa, kModule,
                                    std::vector<abi::CodeRange>{range_for(
                                        kNonRootEa, kNonRootEa + 0x100u)}));
    f.s2 = make_s2({
        make_candidate(kNonRootEa,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      kRoot0Ea + 4u, kNonRootEa, "call")}),
        make_candidate(kUnprovenS2Ea,
                       {make_evidence(analysis::DirectBranchKind::Call,
                                      kRoot0Ea + 8u, kUnprovenS2Ea, "call")}),
    });
    f.s3 = make_s3({
        make_s3_candidate(kUnprovenS3Ea,
                          analysis::AddressTakenClassification::T_FNPTR),
        make_s3_candidate(kNonRootEa,
                          analysis::AddressTakenClassification::Pending),
    });
    f.built = build_manifest(f.roots, kModule, &f.s2, &f.s3, f.extents);
    return f;
}

bool apply_fails_unchanged(abi::FunctionTable& table,
                           std::span<const ModuleFnDesc> declared,
                           const abi::EntryOwnershipManifest& manifest,
                           abi::RootIssueCode expected_code) {
    const TableState before = capture(table);
    const abi::EntryOwnershipTableResult result =
        abi::apply_entry_ownership_manifest(table, declared, manifest);
    if (result.ok || !result.fn_ids.empty() || result.issues.empty()) {
        return false;
    }
    if (result.issues.front().code != expected_code) {
        return false;
    }
    return same_state(before, capture(table));
}

template <typename Mutate>
bool apply_fails_with_mutation(Mutate mutate,
                               abi::RootIssueCode expected_code) {
    StandardFixture f = make_standard_fixture();
    abi::FunctionTable table;
    abi::RootRegistrationResult reg;
    if (!setup_roots(table, f.roots, &reg)) {
        return false;
    }
    abi::EntryOwnershipManifest manifest = f.built.manifest;
    mutate(manifest);
    return apply_fails_unchanged(
        table,
        std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
        manifest, expected_code);
}

// A. Positive manifest consumption + non-root registration.
void test_manifest_positive() {
    StandardFixture f = make_standard_fixture();
    CHECK(f.built.ok);
    CHECK(f.built.issues.empty());
    const abi::EntryOwnershipManifest& manifest = f.built.manifest;

    const std::size_t root0_index =
        find_entry_index(manifest, kModule, kRoot0Ea);
    const std::size_t root1_index =
        find_entry_index(manifest, kModule, kRoot1Ea);
    const std::size_t non_root_index =
        find_entry_index(manifest, kModule, kNonRootEa);
    CHECK(root0_index != manifest.entries.size());
    CHECK(root1_index != manifest.entries.size());
    CHECK(non_root_index != manifest.entries.size());
    if (root0_index == manifest.entries.size() ||
        root1_index == manifest.entries.size() ||
        non_root_index == manifest.entries.size()) {
        return;
    }
    CHECK(manifest.entries[root0_index].is_root);
    CHECK(manifest.entries[root1_index].is_root);
    CHECK(!manifest.entries[non_root_index].is_root);
    CHECK(has_unproven(manifest, kUnprovenS2Ea,
                       abi::UnprovenReason::ExtentMissing));
    CHECK(has_unproven(manifest, kUnprovenS3Ea,
                       abi::UnprovenReason::S3NotEntry));
    // The upgraded entry EA also keeps an S3 unproven record; this must not
    // veto the entry.
    CHECK(has_unproven(manifest, kNonRootEa,
                       abi::UnprovenReason::S3NotEntry));
    CHECK(has_edge(manifest, kRoot0Ea + 4u, kNonRootEa,
                   abi::OwnershipEdgeKind::DirectCall));

    abi::FunctionTable table;
    abi::RootRegistrationResult reg;
    CHECK(setup_roots(table, f.roots, &reg));
    CHECK(reg.fn_ids.size() == f.roots.size());

    const abi::EntryOwnershipTableResult result =
        abi::apply_entry_ownership_manifest(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            manifest);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.fn_ids.size() == manifest.entries.size());
    if (result.fn_ids.size() != manifest.entries.size()) {
        return;
    }

    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const abi::OwnershipEntry& owned = manifest.entries[i];
        const abi::FunctionEntry* entry = table.find_by_ea(owned.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->id == result.fn_ids[i]);
        CHECK(entry->ea == owned.ea);
        CHECK(entry->module == owned.module);
        CHECK(entry->guest_fn32 == owned.ea);
        CHECK(entry->ranges == owned.ranges);
        CHECK(entry->abi_id == abi::kUnknownAbi);
        CHECK(entry->callable == false);
        CHECK(entry->is_root == owned.is_root);
        if (owned.is_root) {
            const std::size_t root_index =
                find_root_index(f.roots, owned.module, owned.ea);
            CHECK(root_index != f.roots.size());
            CHECK(table.find_product_root_by_ea(owned.ea) == entry);
            CHECK(entry->id == reg.fn_ids[root_index]);
            CHECK(entry->rva == owned.rva);
            CHECK(entry->root_kind == owned.root_kind);
            CHECK(entry->root_owner == owned.root_owner);
            CHECK(entry->exported ==
                  (owned.root_kind == RootKind::Export));
            CHECK(entry->export_ordinal == owned.export_ordinal);
            CHECK(entry->has_export_ordinal == owned.has_export_ordinal);
            CHECK((entry->export_name == nullptr) == !owned.has_export_name);
            if (owned.has_export_name && entry->export_name != nullptr) {
                CHECK(std::strcmp(entry->export_name,
                                  owned.export_name.c_str()) == 0);
            }
        } else {
            CHECK(table.find_product_root_by_ea(owned.ea) == nullptr);
            CHECK(entry->rva == owned.rva);
            CHECK(entry->kind == abi::FnKind::GuestFunction);
            CHECK(entry->exported == false);
            CHECK(entry->export_name == nullptr);
            CHECK(entry->id > reg.fn_ids.back());
        }
    }

    // Lookup classification over the attached entries.
    for (const abi::OwnershipEntry& owned : manifest.entries) {
        const abi::LookupResult lookup = table.lookup_fn32(owned.ea);
        CHECK(lookup.status == abi::LookupStatus::UnknownAbi);
        CHECK(lookup.entry == table.find_by_ea(owned.ea));
    }
    {
        const abi::LookupResult mid = table.lookup_fn32(kNonRootEa + 4u);
        CHECK(mid.status == abi::LookupStatus::MidEntry);
        CHECK(mid.owner_ea == kNonRootEa);
        CHECK(mid.offset == 4u);
        CHECK(mid.entry == nullptr);
    }
    CHECK(table.lookup_fn32(kUnprovenS2Ea).status ==
          abi::LookupStatus::Miss);
    CHECK(table.lookup_fn32(kUnprovenS3Ea).status ==
          abi::LookupStatus::Miss);

    // Full completeness gate: every manifest entry has extents, so only
    // UnknownAbi remains (no ExtentMissing).
    {
        const std::vector<abi::RootIssue> gate = table.incomplete_entries();
        CHECK(gate.size() == manifest.entries.size());
        for (const abi::RootIssue& issue : gate) {
            CHECK(issue.code == abi::RootIssueCode::UnknownAbi);
        }
        for (const abi::OwnershipEntry& owned : manifest.entries) {
            bool found = false;
            for (const abi::RootIssue& issue : gate) {
                if (issue.ea == owned.ea && issue.module == owned.module &&
                    issue.code == abi::RootIssueCode::UnknownAbi) {
                    found = true;
                }
            }
            CHECK(found);
        }
    }
    // Root-only gate is unchanged: roots only, one UnknownAbi each.
    {
        const std::vector<abi::RootIssue> gate = table.incomplete_roots();
        CHECK(gate.size() == f.roots.size());
        for (const abi::RootIssue& issue : gate) {
            CHECK(issue.code == abi::RootIssueCode::UnknownAbi);
        }
        for (const ModuleFnDesc& root : f.roots) {
            bool found = false;
            for (const abi::RootIssue& issue : gate) {
                if (issue.ea == root.ea && issue.module == root.module_id) {
                    found = true;
                }
            }
            CHECK(found);
        }
    }

    // Unproven candidates are not entries; edges produce no table entries.
    CHECK(table.find_by_ea(kUnprovenS2Ea) == nullptr);
    CHECK(table.find_by_ea(kUnprovenS3Ea) == nullptr);
    for (const abi::UnprovenRecord& record : manifest.unproven) {
        if (find_entry_index(manifest, record.module, record.ea) ==
            manifest.entries.size()) {
            CHECK(table.find_by_ea(record.ea) == nullptr);
        }
    }
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        CHECK(find_entry_index(manifest, edge.module, edge.site_ea) ==
              manifest.entries.size());
    }
    CHECK(table.size() == manifest.entries.size());

    // Repeated apply fails in preflight and leaves the table unchanged.
    {
        const TableState before = capture(table);
        const abi::EntryOwnershipTableResult again =
            abi::apply_entry_ownership_manifest(
                table,
                std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
                manifest);
        CHECK(!again.ok);
        CHECK(again.fn_ids.empty());
        CHECK(!again.issues.empty());
        CHECK(same_state(before, capture(table)));
    }
}

// B1. Generic non-root registration / attach / ABI sharing / root compat.
void test_generic_attach_state_machine() {
    abi::FunctionTable table;
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule, kBase, kModuleSize}));

    FnId fn = abi::kInvalidFnId;
    abi::RootIssue issue;
    const abi::NonRootFunctionDesc desc{kModule, kNonRootEa, 0x3000};
    CHECK(table.register_module_function(desc, &fn, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(fn != abi::kInvalidFnId);
    const abi::FunctionEntry* entry = table.find_by_ea(kNonRootEa);
    CHECK(entry != nullptr);
    if (entry == nullptr) {
        return;
    }
    CHECK(entry->id == fn);
    CHECK(entry->is_root == false);
    CHECK(entry->ea == kNonRootEa);
    CHECK(entry->module == kModule);
    CHECK(entry->rva == 0x3000);
    CHECK(entry->guest_fn32 == kNonRootEa);
    CHECK(entry->kind == abi::FnKind::GuestFunction);
    CHECK(entry->exported == false);
    CHECK(entry->export_name == nullptr);
    CHECK(entry->abi_id == abi::kUnknownAbi);
    CHECK(entry->callable == false);
    CHECK(entry->ranges.empty());
    CHECK(table.find_product_root_by_ea(kNonRootEa) == nullptr);
    CHECK(table.lookup_fn32(kNonRootEa).status ==
          abi::LookupStatus::UnknownAbi);

    const abi::CodeRange extent = range_for(kNonRootEa, kNonRootEa + 0x40u);
    CHECK(table.attach_function_extents(fn, one_range(extent), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(entry->ranges.size() == 1);
    CHECK(entry->ranges[0] == extent);
    CHECK(entry->abi_id == abi::kUnknownAbi);
    CHECK(entry->callable == false);
    CHECK(table.lookup_fn32(kNonRootEa).status ==
          abi::LookupStatus::UnknownAbi);

    const abi::GuestAbi abi_a = zero_param_i32_abi(true);
    CHECK(table.attach_function_abi(fn, abi_a, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(entry->abi_id != abi::kUnknownAbi);
    CHECK(entry->abi.id == entry->abi_id);
    CHECK(entry->callable == true);
    CHECK(entry->this_unused == true);
    const abi::LookupResult found = table.lookup_fn32(kNonRootEa);
    CHECK(found.status == abi::LookupStatus::Found);
    CHECK(found.entry == entry);

    // Same structural AbiKey via legacy insert shares the AbiId; per-entry
    // metadata is not taken from the canonical shape cache.
    {
        const ModuleFnDesc legacy_desc =
            make_root(kUnprovenS2Ea, kModule, RootKind::Entry, 0x4000, kOwner);
        const abi::GuestAbi abi_b = zero_param_i32_abi_metadata_variant();
        std::string error;
        CHECK(table.insert(legacy_desc, abi_b,
                           range_for(kUnprovenS2Ea, kUnprovenS2Ea + 0x10u),
                           &error));
        const abi::FunctionEntry* legacy = table.find_by_ea(kUnprovenS2Ea);
        // The legacy insert may reallocate entries_; refresh the non-root
        // pointer before using it again.
        entry = table.find_by_ea(kNonRootEa);
        CHECK(legacy != nullptr);
        CHECK(entry != nullptr);
        if (legacy != nullptr && entry != nullptr) {
            CHECK(legacy->abi_id == entry->abi_id);
            CHECK(legacy->abi.id == legacy->abi_id);
            CHECK(legacy->this_unused == false);
            CHECK(entry->this_unused == true);
            CHECK(entry->abi.cleanup.ret_imm_bytes == 0);
            CHECK(legacy->abi.cleanup.ret_imm_bytes == 8);
            CHECK(legacy->is_root == true);

            // Generic attach rejects legacy insert entries.
            const abi::CodeRange r = range_for(kNonRootEa, kNonRootEa + 0x40u);
            CHECK(!table.attach_function_extents(legacy->id, one_range(r),
                                                 &issue));
            CHECK(issue.code == abi::RootIssueCode::RootInvalid);
            CHECK(!table.attach_function_abi(legacy->id, abi_a, &issue));
            CHECK(issue.code == abi::RootIssueCode::RootInvalid);
            CHECK(table.validate_function_extents(legacy->id,
                                                  one_range(r), &issue) ==
                  false);
            CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        }
    }

    // Second attach attempts fail and leave the entry unchanged.
    if (entry != nullptr) {
        const std::vector<abi::CodeRange> before_ranges = entry->ranges;
        const AbiId before_abi = entry->abi_id;
        const abi::CodeRange second = range_for(kNonRootEa, kNonRootEa + 0x20u);
        CHECK(!table.attach_function_extents(fn, one_range(second), &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(entry->ranges == before_ranges);
        CHECK(!table.attach_function_abi(fn, abi_a, &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(entry->abi_id == before_abi);
    }

    // Root-only APIs reject a non-root FnId.
    {
        const abi::CodeRange r = range_for(kNonRootEa, kNonRootEa + 0x10u);
        CHECK(!table.attach_root_extents(fn, one_range(r), &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(!table.attach_root_abi(fn, abi_a, &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    }

    // M5 regression guard: the assertions above use an entry that already has
    // extents + ABI, so they would still return RootInvalid via the
    // "already attached" checks if a root-only API wrongly accepted
    // non-roots. A FRESH non-root (no extents, no ABI) isolates the root-only
    // check itself: if attach_root_extents/attach_root_abi accepted a
    // non-root, these calls would succeed and the assertions below would fail.
    {
        abi::FunctionTable fresh_table;
        CHECK(fresh_table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        FnId fresh_fn = abi::kInvalidFnId;
        abi::RootIssue fresh_issue;
        CHECK(fresh_table.register_module_function(
            abi::NonRootFunctionDesc{kModule, kNewEa, 0x6000}, &fresh_fn,
            &fresh_issue));
        CHECK(fresh_issue.code == abi::RootIssueCode::None);
        const abi::FunctionEntry* fresh = fresh_table.find_by_ea(kNewEa);
        CHECK(fresh != nullptr);
        if (fresh != nullptr) {
            CHECK(fresh->ranges.empty());
            CHECK(fresh->abi_id == abi::kUnknownAbi);
            CHECK(fresh->callable == false);
            const TableState before = capture(fresh_table);
            const abi::CodeRange fresh_range =
                range_for(kNewEa, kNewEa + 0x10u);
            CHECK(!fresh_table.attach_root_extents(
                fresh_fn, one_range(fresh_range), &fresh_issue));
            CHECK(fresh_issue.code == abi::RootIssueCode::RootInvalid);
            CHECK(fresh->ranges.empty());
            CHECK(same_state(before, capture(fresh_table)));

            CHECK(!fresh_table.attach_root_abi(
                fresh_fn, zero_param_i32_abi(true), &fresh_issue));
            CHECK(fresh_issue.code == abi::RootIssueCode::RootInvalid);
            CHECK(fresh->abi_id == abi::kUnknownAbi);
            CHECK(fresh->callable == false);
            CHECK(same_state(before, capture(fresh_table)));
            CHECK(fresh_table.lookup_fn32(kNewEa).status ==
                  abi::LookupStatus::UnknownAbi);
        }
    }
}

// B2. Non-root registration failures and no FnId consumption.
void test_non_root_registration_failures() {
    abi::FunctionTable table;
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule, kBase, kModuleSize}));

    FnId first_fn = abi::kInvalidFnId;
    abi::RootIssue issue;
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &first_fn,
        &issue));
    CHECK(first_fn == 1);

    abi::RootRegistrationResult root_reg;
    {
        const ModuleFnDesc root =
            make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000, kOwner);
        root_reg = table.register_module_functions(
            std::span<const ModuleFnDesc>(&root, 1));
        CHECK(root_reg.ok);
        CHECK(root_reg.fn_ids.size() == 1);
    }
    std::string error;
    CHECK(table.insert(
        make_root(kUnprovenS2Ea, kModule, RootKind::Entry, 0x4000, kOwner),
        zero_param_i32_abi(),
        range_for(kUnprovenS2Ea, kUnprovenS2Ea + 0x10u), &error));

    const TableState before = capture(table);
    const auto expect_reg_failure = [&](const abi::NonRootFunctionDesc& desc,
                                        abi::RootIssueCode code) {
        FnId fn = 999;
        abi::RootIssue local;
        CHECK(!table.register_module_function(desc, &fn, &local));
        CHECK(local.code == code);
        CHECK(fn == abi::kInvalidFnId);
        CHECK(same_state(before, capture(table)));
    };
    expect_reg_failure(abi::NonRootFunctionDesc{kModule, 0, 0},
                       abi::RootIssueCode::RootInvalid);
    expect_reg_failure(abi::NonRootFunctionDesc{kModuleUnknown, kNewEa, 0},
                       abi::RootIssueCode::RootInvalid);
    expect_reg_failure(
        abi::NonRootFunctionDesc{kModule, kBase + kModuleSize, 0},
        abi::RootIssueCode::RootInvalid);
    expect_reg_failure(abi::NonRootFunctionDesc{kModule, kNewEa, 0x1234},
                       abi::RootIssueCode::RootInvalid);
    // Duplicate against a root, a non-root, and a legacy insert entry.
    expect_reg_failure(abi::NonRootFunctionDesc{kModule, kRoot0Ea, 0x1000},
                       abi::RootIssueCode::RootDuplicate);
    expect_reg_failure(abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000},
                       abi::RootIssueCode::RootDuplicate);
    expect_reg_failure(
        abi::NonRootFunctionDesc{kModule, kUnprovenS2Ea, 0x4000},
        abi::RootIssueCode::RootDuplicate);

    // Failed registrations consumed no FnId: the next success is sequential.
    FnId next_fn = abi::kInvalidFnId;
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNewEa, 0x6000}, &next_fn, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(next_fn == 4);
}

// B3. Non-root extent failures and overlap with root/legacy ranges.
void test_function_extent_failures() {
    // Format/placement failures on a non-root entry.
    {
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        FnId fn = abi::kInvalidFnId;
        abi::RootIssue issue;
        CHECK(table.register_module_function(
            abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &fn,
            &issue));
        const abi::FunctionEntry* entry = table.find_by_ea(kNonRootEa);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            return;
        }
        const TableState before = capture(table);
        const auto expect_extent_failure =
            [&](std::span<const abi::CodeRange> ranges,
                abi::RootIssueCode code) {
                CHECK(!table.attach_function_extents(fn, ranges, &issue));
                CHECK(issue.code == code);
                CHECK(entry->ranges.empty());
                CHECK(same_state(before, capture(table)));
            };
        expect_extent_failure(std::span<const abi::CodeRange>(),
                              abi::RootIssueCode::RootInvalid);
        {
            const abi::CodeRange r = range_for(kNonRootEa, kNonRootEa);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange r = range_for(kNonRootEa + 8u, kNonRootEa + 4u);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange r =
                range_for(kNonRootEa, kNonRootEa + 0x10u, kModule2);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            abi::CodeRange r = range_for(kNonRootEa, kNonRootEa + 0x10u);
            r.role = static_cast<abi::RangeRole>(7);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange r =
                range_for(kNonRootEa, kBase + kModuleSize + 0x10u);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange r = range_for(kNonRootEa - 4u, kNonRootEa + 4u);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange r = range_for(kNonRootEa + 4u, kNonRootEa + 8u);
            expect_extent_failure(one_range(r),
                                  abi::RootIssueCode::RootInvalid);
        }
        {
            const abi::CodeRange ranges[2] = {
                range_for(kNonRootEa, kNonRootEa + 0x20u),
                range_for(kNonRootEa + 0x10u, kNonRootEa + 0x30u)};
            expect_extent_failure(std::span<const abi::CodeRange>(ranges, 2),
                                  abi::RootIssueCode::CodeOverlap);
        }
        // A valid range still succeeds afterwards.
        const abi::CodeRange good = range_for(kNonRootEa, kNonRootEa + 0x10u);
        CHECK(table.attach_function_extents(fn, one_range(good), &issue));
        CHECK(entry->ranges.size() == 1);
    }

    // Cross-entry overlap with a product root range.
    {
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        const ModuleFnDesc root =
            make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000, kOwner);
        const abi::RootRegistrationResult reg =
            table.register_module_functions(
                std::span<const ModuleFnDesc>(&root, 1));
        CHECK(reg.ok);
        abi::RootIssue issue;
        // The root fixture range covers the future non-root EA.
        CHECK(table.attach_root_extents(
            reg.fn_ids[0],
            one_range(range_for(kRoot0Ea, kNonRootEa + 0x10u)), &issue));
        FnId fn = abi::kInvalidFnId;
        CHECK(table.register_module_function(
            abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &fn,
            &issue));
        const abi::FunctionEntry* entry = table.find_by_ea(kNonRootEa);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            const TableState before = capture(table);
            CHECK(!table.attach_function_extents(
                fn, one_range(range_for(kNonRootEa, kNonRootEa + 0x10u)),
                &issue));
            CHECK(issue.code == abi::RootIssueCode::CodeOverlap);
            CHECK(entry->ranges.empty());
            CHECK(same_state(before, capture(table)));
        }
    }

    // Cross-entry overlap with a legacy insert range.
    {
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        const ModuleFnDesc root =
            make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000, kOwner);
        const abi::RootRegistrationResult reg =
            table.register_module_functions(
                std::span<const ModuleFnDesc>(&root, 1));
        CHECK(reg.ok);
        abi::RootIssue issue;
        CHECK(table.attach_root_extents(
            reg.fn_ids[0], one_range(range_for(kRoot0Ea, kRoot0Ea + 0x20u)),
            &issue));
        std::string error;
        CHECK(table.insert(
            make_root(kUnprovenS2Ea, kModule, RootKind::Entry, 0x4000, kOwner),
            zero_param_i32_abi(),
            range_for(kUnprovenS2Ea, kUnprovenS2Ea + 0x10u), &error));
        const guest_ea near_ea = kUnprovenS2Ea - 0x10u;
        FnId fn = abi::kInvalidFnId;
        CHECK(table.register_module_function(
            abi::NonRootFunctionDesc{kModule, near_ea, near_ea - kBase}, &fn,
            &issue));
        const abi::FunctionEntry* entry = table.find_by_ea(near_ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            const TableState before = capture(table);
            CHECK(!table.attach_function_extents(
                fn, one_range(range_for(near_ea, near_ea + 0x20u)), &issue));
            CHECK(issue.code == abi::RootIssueCode::CodeOverlap);
            CHECK(entry->ranges.empty());
            CHECK(same_state(before, capture(table)));
        }
    }
}

// B4. Read-only validate_* methods change no table state / consume no id.
void test_validate_preflight() {
    abi::FunctionTable table;
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule, kBase, kModuleSize}));
    abi::RootIssue issue;
    abi::RootRegistrationResult reg;
    {
        const ModuleFnDesc root =
            make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000, kOwner);
        reg = table.register_module_functions(
            std::span<const ModuleFnDesc>(&root, 1));
        CHECK(reg.ok);
    }
    FnId non_root_fn = abi::kInvalidFnId;
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &non_root_fn,
        &issue));
    const FnId root_fn = reg.fn_ids[0];

    const abi::FunctionTable& const_table = table;
    const TableState before = capture(table);

    CHECK(const_table.validate_module_function(
        abi::NonRootFunctionDesc{kModule, kNewEa, 0x6000}, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(same_state(before, capture(table)));
    CHECK(!const_table.validate_module_function(
        abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootDuplicate);
    CHECK(!const_table.validate_module_function(
        abi::NonRootFunctionDesc{kModule, 0, 0}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(!const_table.validate_module_function(
        abi::NonRootFunctionDesc{kModuleUnknown, kNewEa, 0}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(!const_table.validate_module_function(
        abi::NonRootFunctionDesc{kModule, kNewEa, 0x1234}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(same_state(before, capture(table)));

    CHECK(const_table.validate_entry_extents(
        kModule, kNewEa, one_range(range_for(kNewEa, kNewEa + 0x10u)),
        &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(!const_table.validate_entry_extents(
        kModule, kNewEa, std::span<const abi::CodeRange>(), &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(!const_table.validate_entry_extents(
        kModule, kNewEa,
        one_range(range_for(kNewEa, kNewEa + 0x10u, kModule2)), &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(same_state(before, capture(table)));

    CHECK(const_table.validate_function_extents(
        root_fn, one_range(range_for(kRoot0Ea, kRoot0Ea + 0x10u)), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(const_table.validate_function_extents(
        non_root_fn,
        one_range(range_for(kNonRootEa, kNonRootEa + 0x10u)), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(!const_table.validate_function_extents(
        non_root_fn, std::span<const abi::CodeRange>(), &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(same_state(before, capture(table)));

    // Validations consumed no FnId: the next registration is sequential.
    FnId next_fn = abi::kInvalidFnId;
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNewEa, 0x6000}, &next_fn, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(next_fn == 3);
    // fn_out is optional.
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNextEa, 0x7000}, nullptr, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(table.find_by_ea(kNextEa) != nullptr);
}

// B5. incomplete_entries state transitions and legacy exclusion.
void test_incomplete_entries_gate() {
    abi::FunctionTable table;
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule, kBase, kModuleSize}));
    const ModuleFnDesc root =
        make_root(kRoot0Ea, kModule, RootKind::Entry, 0x1000, kOwner);
    const abi::RootRegistrationResult reg = table.register_module_functions(
        std::span<const ModuleFnDesc>(&root, 1));
    CHECK(reg.ok);
    const FnId root_fn = reg.fn_ids[0];

    {
        const std::vector<abi::RootIssue> roots_gate =
            table.incomplete_roots();
        CHECK(roots_gate.size() == 2);
        if (roots_gate.size() == 2) {
            CHECK(roots_gate[0].code == abi::RootIssueCode::UnknownAbi);
            CHECK(roots_gate[1].code == abi::RootIssueCode::ExtentMissing);
            CHECK(roots_gate[0].fn == root_fn);
            CHECK(roots_gate[1].fn == root_fn);
        }
    }

    FnId non_root_fn = abi::kInvalidFnId;
    abi::RootIssue issue;
    CHECK(table.register_module_function(
        abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, &non_root_fn,
        &issue));
    // incomplete_roots covers product roots only and does not change.
    CHECK(table.incomplete_roots().size() == 2);
    {
        const std::vector<abi::RootIssue> gate = table.incomplete_entries();
        CHECK(gate.size() == 4);
        if (gate.size() == 4) {
            CHECK(gate[0].code == abi::RootIssueCode::UnknownAbi);
            CHECK(gate[0].fn == root_fn);
            CHECK(gate[1].code == abi::RootIssueCode::ExtentMissing);
            CHECK(gate[1].fn == root_fn);
            CHECK(gate[2].code == abi::RootIssueCode::UnknownAbi);
            CHECK(gate[2].fn == non_root_fn);
            CHECK(gate[3].code == abi::RootIssueCode::ExtentMissing);
            CHECK(gate[3].fn == non_root_fn);
        }
    }

    // Legacy insert entries never appear in either gate.
    std::string error;
    CHECK(table.insert(
        make_root(kUnprovenS2Ea, kModule, RootKind::Entry, 0x4000, kOwner),
        zero_param_i32_abi(),
        range_for(kUnprovenS2Ea, kUnprovenS2Ea + 0x10u), &error));
    CHECK(table.incomplete_roots().size() == 2);
    CHECK(table.incomplete_entries().size() == 4);

    CHECK(table.attach_function_extents(
        non_root_fn, one_range(range_for(kNonRootEa, kNonRootEa + 0x10u)),
        &issue));
    {
        const std::vector<abi::RootIssue> gate = table.incomplete_entries();
        CHECK(gate.size() == 3);
        int non_root_unknown = 0;
        int non_root_extent = 0;
        for (const abi::RootIssue& item : gate) {
            if (item.fn == non_root_fn) {
                if (item.code == abi::RootIssueCode::UnknownAbi) {
                    ++non_root_unknown;
                }
                if (item.code == abi::RootIssueCode::ExtentMissing) {
                    ++non_root_extent;
                }
            }
        }
        CHECK(non_root_unknown == 1);
        CHECK(non_root_extent == 0);
    }
    CHECK(table.attach_function_abi(non_root_fn, zero_param_i32_abi(true),
                                    &issue));
    CHECK(table.incomplete_entries().size() == 2);
    CHECK(table.incomplete_roots().size() == 2);

    CHECK(table.attach_root_extents(
        root_fn, one_range(range_for(kRoot0Ea, kRoot0Ea + 0x10u)), &issue));
    CHECK(table.attach_function_abi(root_fn, zero_param_i32_abi(true),
                                    &issue));
    CHECK(table.incomplete_roots().empty());
    CHECK(table.incomplete_entries().empty());
}

// C. Consumer failure atomicity and root_not_declared.
void test_consumer_failure_atomicity() {
    // C1: declared root R1 was registered as a non-root instead of via the
    // root path -> RootNotDeclared; table unchanged.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        {
            const ModuleFnDesc r0 = f.roots[0];
            const abi::RootRegistrationResult reg =
                table.register_module_functions(
                    std::span<const ModuleFnDesc>(&r0, 1));
            CHECK(reg.ok);
        }
        abi::RootIssue issue;
        CHECK(table.register_module_function(
            abi::NonRootFunctionDesc{kModule, kRoot1Ea, 0x2000}, nullptr,
            &issue));
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::RootNotDeclared));
    }

    // C2: declared root R1 has no table entry at all -> RootNotDeclared.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        {
            const ModuleFnDesc r0 = f.roots[0];
            const abi::RootRegistrationResult reg =
                table.register_module_functions(
                    std::span<const ModuleFnDesc>(&r0, 1));
            CHECK(reg.ok);
        }
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::RootNotDeclared));
    }

    // C2b: table has a legacy insert root at R1 (is_root=true but NOT a
    // product root) -> RootNotDeclared.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        CHECK(table.add_module_image(
            abi::ModuleImageRange{kModule, kBase, kModuleSize}));
        {
            const ModuleFnDesc r0 = f.roots[0];
            const abi::RootRegistrationResult reg =
                table.register_module_functions(
                    std::span<const ModuleFnDesc>(&r0, 1));
            CHECK(reg.ok);
        }
        std::string error;
        CHECK(table.insert(
            make_root(kRoot1Ea, kModule, RootKind::Export, 0x2000, kOwner,
                      "exported_fn", 7, true),
            zero_param_i32_abi(),
            range_for(kRoot1Ea, kRoot1Ea + 0x10u), &error));
        CHECK(table.find_by_ea(kRoot1Ea) != nullptr);
        CHECK(table.find_product_root_by_ea(kRoot1Ea) == nullptr);
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::RootNotDeclared));
    }

    // C3: a declared-root manifest entry marked is_root=false -> RootNotDeclared.
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kRoot1Ea);
            if (i != manifest.entries.size()) {
                manifest.entries[i].is_root = false;
            }
        },
        abi::RootIssueCode::RootNotDeclared));

    // C4: duplicate (module,ea) manifest entry -> RootDuplicate.
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kRoot0Ea);
            if (i != manifest.entries.size()) {
                manifest.entries.push_back(manifest.entries[i]);
            }
        },
        abi::RootIssueCode::RootDuplicate));

    // C5: manifest non-root EA already present as a legacy insert entry ->
    // RootDuplicate.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        abi::RootRegistrationResult reg;
        CHECK(setup_roots(table, f.roots, &reg));
        std::string error;
        CHECK(table.insert(
            make_root(kNonRootEa, kModule, RootKind::Entry, 0x3000, kOwner),
            zero_param_i32_abi(),
            range_for(kNonRootEa, kNonRootEa + 0x10u), &error));
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::RootDuplicate));
    }

    // C5b: manifest non-root EA already present as a registered non-root ->
    // RootDuplicate.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        abi::RootRegistrationResult reg;
        CHECK(setup_roots(table, f.roots, &reg));
        abi::RootIssue issue;
        CHECK(table.register_module_function(
            abi::NonRootFunctionDesc{kModule, kNonRootEa, 0x3000}, nullptr,
            &issue));
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::RootDuplicate));
    }

    // C6: manifest root range overlaps a legacy insert entry range ->
    // CodeOverlap.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        abi::RootRegistrationResult reg;
        CHECK(setup_roots(table, f.roots, &reg));
        std::string error;
        const guest_ea inside = kRoot0Ea + 4u;
        CHECK(table.insert(
            make_root(inside, kModule, RootKind::Entry, 0x1004, kOwner),
            zero_param_i32_abi(), range_for(inside, inside + 4u), &error));
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            f.built.manifest, abi::RootIssueCode::CodeOverlap));
    }

    // C7: malformed manifest ranges (empty / inverted / bad role / outside
    // window / root empty) -> RootInvalid; preflight leaves the table
    // unchanged (no root extents attached, no non-root registered).
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kNonRootEa);
            if (i != manifest.entries.size()) {
                manifest.entries[i].ranges.clear();
            }
        },
        abi::RootIssueCode::RootInvalid));
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kNonRootEa);
            if (i != manifest.entries.size()) {
                manifest.entries[i].ranges = {
                    range_for(kNonRootEa + 8u, kNonRootEa + 4u)};
            }
        },
        abi::RootIssueCode::RootInvalid));
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kNonRootEa);
            if (i != manifest.entries.size()) {
                abi::CodeRange bad = range_for(kNonRootEa, kNonRootEa + 0x10u);
                bad.role = static_cast<abi::RangeRole>(7);
                manifest.entries[i].ranges = {bad};
            }
        },
        abi::RootIssueCode::RootInvalid));
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kNonRootEa);
            if (i != manifest.entries.size()) {
                manifest.entries[i].ranges = {
                    range_for(kNonRootEa, kBase + kModuleSize + 0x10u)};
            }
        },
        abi::RootIssueCode::RootInvalid));
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kRoot0Ea);
            if (i != manifest.entries.size()) {
                manifest.entries[i].ranges.clear();
            }
        },
        abi::RootIssueCode::RootInvalid));

    // C8: root fields disagree with product roots -> RootInvalid.
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kRoot1Ea);
            if (i != manifest.entries.size()) {
                manifest.entries[i].root_owner = kOwner + 1;
            }
        },
        abi::RootIssueCode::RootInvalid));
    CHECK(apply_fails_with_mutation(
        [](abi::EntryOwnershipManifest& manifest) {
            const std::size_t i =
                find_entry_index(manifest, kModule, kRoot1Ea);
            if (i != manifest.entries.size()) {
                manifest.entries[i].root_kind = RootKind::Entry;
            }
        },
        abi::RootIssueCode::RootInvalid));

    // C9: declared_roots validation (duplicate key / ea == 0) -> failure,
    // table unchanged.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        abi::RootRegistrationResult reg;
        CHECK(setup_roots(table, f.roots, &reg));
        std::vector<ModuleFnDesc> duplicated = f.roots;
        duplicated.push_back(f.roots[0]);
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(duplicated.data(),
                                          duplicated.size()),
            f.built.manifest, abi::RootIssueCode::RootDuplicate));

        std::vector<ModuleFnDesc> zero_ea = f.roots;
        ModuleFnDesc bad{};
        bad.ea = 0;
        bad.module_id = kModule;
        bad.root_kind = RootKind::Entry;
        bad.owner = kOwner;
        bad.rva = 0;
        zero_ea.push_back(bad);
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(zero_ea.data(), zero_ea.size()),
            f.built.manifest, abi::RootIssueCode::RootInvalid));
    }

    // C10: declared root missing from manifest; manifest root not declared.
    {
        StandardFixture f = make_standard_fixture();
        abi::FunctionTable table;
        abi::RootRegistrationResult reg;
        CHECK(setup_roots(table, f.roots, &reg));
        abi::EntryOwnershipManifest missing_root = f.built.manifest;
        const std::size_t r1 =
            find_entry_index(missing_root, kModule, kRoot1Ea);
        if (r1 != missing_root.entries.size()) {
            missing_root.entries.erase(missing_root.entries.begin() + r1);
        }
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(f.roots.data(), f.roots.size()),
            missing_root, abi::RootIssueCode::RootInvalid));

        std::vector<ModuleFnDesc> only_r0 = {f.roots[0]};
        CHECK(apply_fails_unchanged(
            table,
            std::span<const ModuleFnDesc>(only_r0.data(), only_r0.size()),
            f.built.manifest, abi::RootIssueCode::RootInvalid));
    }
}

// D. Real AGE asset: relationship-only assertions with test-provided extents.
constexpr guest_ea kStartupEntryEa = 0x004EDBDEu;
constexpr guest_ea kStartupTmainEa = 0x004EDA71u;
constexpr guest_ea kStartupWinMainEa = 0x004BA890u;

const analysis::FunctionRootCandidate* find_candidate(
    const analysis::DirectCallRootDiscovery& s2, guest_ea ea) {
    for (const analysis::FunctionRootCandidate& candidate : s2.candidates) {
        if (candidate.ea == ea) {
            return &candidate;
        }
    }
    return nullptr;
}

void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[entry-ownership-table-real] asset=%s loaded=%s error='%s'\n",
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
    std::printf("[entry-ownership-table-real] image_base=0x%08X "
                "entry_rva=0x%08X roots=%zu s2_candidates=%zu "
                "s3_candidates=%zu\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.entry_rva), roots.size(),
                s2.candidates.size(), s3.candidates.size());

    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(table.add_module_image(abi::ModuleImageRange{
        module_id, image.image_base, image.size_of_image}, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    const abi::RootRegistrationResult reg = table.register_module_functions(
        std::span<const ModuleFnDesc>(roots.data(), roots.size()));
    CHECK(reg.ok);
    CHECK(reg.issues.empty());
    CHECK(reg.fn_ids.size() == roots.size());
    if (!reg.ok || reg.fn_ids.size() != roots.size()) {
        return;
    }

    const guest_ea entry_ea = image.image_base + image.entry_rva;
    CHECK(entry_ea == kStartupEntryEa);
    const analysis::FunctionRootCandidate* tmain_candidate =
        find_candidate(s2, kStartupTmainEa);
    const analysis::FunctionRootCandidate* winmain_candidate =
        find_candidate(s2, kStartupWinMainEa);
    CHECK(tmain_candidate != nullptr);
    CHECK(winmain_candidate != nullptr);
    if (tmain_candidate == nullptr || winmain_candidate == nullptr) {
        return;
    }

    // Test-provided known extents (NOT 03 recovery results). Only the startup
    // chain S2 targets get fixtures; the rest of the S2/S3 candidates stay
    // unproven and are never made entries.
    std::vector<codegen::FunctionExtent> extents;
    for (const ModuleFnDesc& root : roots) {
        const guest_ea length =
            root.root_kind == RootKind::Entry ? 0x0Au : 0x10u;
        extents.push_back(make_extent(
            root.ea, root.module_id,
            std::vector<abi::CodeRange>{
                range_for(root.ea, root.ea + length, root.module_id)}));
    }
    extents.push_back(make_extent(
        kStartupTmainEa, module_id,
        std::vector<abi::CodeRange>{
            range_for(kStartupTmainEa, entry_ea, module_id)}));
    extents.push_back(make_extent(
        kStartupWinMainEa, module_id,
        std::vector<abi::CodeRange>{
            range_for(kStartupWinMainEa, 0x004BB616u, module_id)}));

    const abi::EntryOwnershipBuildResult built =
        abi::build_entry_ownership(
            std::span<const ModuleFnDesc>(roots.data(), roots.size()),
            module_id, &s2, &s3, nullptr,
            std::span<const codegen::FunctionExtent>(extents.data(),
                                                     extents.size()));
    std::printf("[entry-ownership-table-real] build ok=%s entries=%zu "
                "edges=%zu unproven=%zu issues=%zu\n",
                built.ok ? "yes" : "no", built.manifest.entries.size(),
                built.manifest.edges.size(), built.manifest.unproven.size(),
                built.issues.size());
    CHECK(built.ok);
    CHECK(built.issues.empty());
    if (!built.ok) {
        return;
    }
    const abi::EntryOwnershipManifest& manifest = built.manifest;
    const std::size_t tmain_index =
        find_entry_index(manifest, module_id, kStartupTmainEa);
    const std::size_t winmain_index =
        find_entry_index(manifest, module_id, kStartupWinMainEa);
    CHECK(tmain_index != manifest.entries.size());
    CHECK(winmain_index != manifest.entries.size());

    const abi::EntryOwnershipTableResult applied =
        abi::apply_entry_ownership_manifest(
            table,
            std::span<const ModuleFnDesc>(roots.data(), roots.size()),
            manifest);
    CHECK(applied.ok);
    CHECK(applied.issues.empty());
    CHECK(applied.fn_ids.size() == manifest.entries.size());

    // Every manifest entry is in the table with the expected owner relationship;
    // no edge/unproven candidate produced a table entry.
    CHECK(table.size() == manifest.entries.size());
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const abi::OwnershipEntry& owned = manifest.entries[i];
        const abi::FunctionEntry* entry = table.find_by_ea(owned.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->id == applied.fn_ids[i]);
        CHECK(entry->module == owned.module);
        CHECK(entry->ea == owned.ea);
        CHECK(entry->guest_fn32 == owned.ea);
        CHECK(entry->ranges == owned.ranges);
        CHECK(entry->abi_id == abi::kUnknownAbi);
        CHECK(entry->callable == false);
        CHECK(entry->is_root == owned.is_root);
        if (owned.is_root) {
            CHECK(table.find_product_root_by_ea(owned.ea) == entry);
            const std::size_t root_index =
                find_root_index(roots, owned.module, owned.ea);
            CHECK(root_index != roots.size());
            if (root_index != roots.size()) {
                CHECK(entry->id == reg.fn_ids[root_index]);
            }
        } else {
            CHECK(table.find_product_root_by_ea(owned.ea) == nullptr);
            CHECK(entry->id > reg.fn_ids.back());
        }
    }
    for (const abi::FunctionEntry& entry : table.entries()) {
        CHECK(find_entry_index(manifest, entry.module, entry.ea) !=
              manifest.entries.size());
    }
    for (const abi::UnprovenRecord& record : manifest.unproven) {
        if (find_entry_index(manifest, record.module, record.ea) ==
            manifest.entries.size()) {
            CHECK(table.find_by_ea(record.ea) == nullptr);
        }
    }
    for (const abi::OwnershipEdge& edge : manifest.edges) {
        CHECK(find_entry_index(manifest, edge.module, edge.site_ea) ==
              manifest.entries.size());
    }

    // Chain entries are UnknownAbi (no ABI was attached by this slice).
    for (guest_ea ea : {entry_ea, kStartupTmainEa, kStartupWinMainEa}) {
        const abi::LookupResult lookup = table.lookup_fn32(ea);
        CHECK(lookup.status == abi::LookupStatus::UnknownAbi);
        CHECK(lookup.entry != nullptr);
        CHECK(lookup.entry == table.find_by_ea(ea));
    }
    for (const ModuleFnDesc& root : roots) {
        CHECK(table.lookup_fn32(root.ea).status ==
              abi::LookupStatus::UnknownAbi);
    }

    // Full completeness gate: every manifest entry has extents attached, so
    // only UnknownAbi remains (no ExtentMissing); relationship to manifest.
    {
        const std::vector<abi::RootIssue> gate = table.incomplete_entries();
        CHECK(gate.size() == manifest.entries.size());
        for (const abi::RootIssue& item : gate) {
            CHECK(item.code == abi::RootIssueCode::UnknownAbi);
        }
        for (const abi::OwnershipEntry& owned : manifest.entries) {
            bool found = false;
            for (const abi::RootIssue& item : gate) {
                if (item.ea == owned.ea && item.module == owned.module) {
                    found = true;
                }
            }
            CHECK(found);
        }
    }
    {
        const std::vector<abi::RootIssue> roots_gate =
            table.incomplete_roots();
        CHECK(roots_gate.size() == roots.size());
        for (const abi::RootIssue& item : roots_gate) {
            CHECK(item.code == abi::RootIssueCode::UnknownAbi);
        }
    }

    std::printf("[entry-ownership-table-real] applied ok=%s fn_ids=%zu "
                "tmain=0x%08X winmain=0x%08X\n",
                applied.ok ? "yes" : "no", applied.fn_ids.size(),
                static_cast<unsigned>(kStartupTmainEa),
                static_cast<unsigned>(kStartupWinMainEa));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: %s [AGE.EXE]\n",
                     argc > 0 ? argv[0] : "probe");
        return 2;
    }

    test_manifest_positive();
    test_generic_attach_state_machine();
    test_non_root_registration_failures();
    test_function_extent_failures();
    test_validate_preflight();
    test_incomplete_entries_gate();
    test_consumer_failure_atomicity();
    if (argc == 2) {
        test_real_asset(argv[1]);
    }

    if (g_failures != 0) {
        std::printf("age-engine-02-entry-ownership-table: FAIL (%d failure(s), "
                    "%d checks)\n",
                    g_failures, g_checks);
        return 1;
    }
    std::printf("age-engine-02-entry-ownership-table: PASS (%d checks%s)\n",
                g_checks,
                argc == 2 ? " incl. real asset" : "");
    return 0;
}
