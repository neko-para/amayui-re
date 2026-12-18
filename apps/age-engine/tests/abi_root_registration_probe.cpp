// Module 02 slice 02-0b probe: P6 unique root registration + product table
// data plane (unresolved ABI / extent state, attach, lookup classification,
// completeness gate).
//
// Everything without argv[1] is synthetic data: expected values come from the
// semantics documented in src/abi/function_table.h and design 02 §3.4.3/§4.1/
// §9.1, not from the game, saves, corpus, or the old emulator. The optional
// argv[1] asset path (asset-gated CTest only) derives Entry/Export roots and
// EA values from the parsed PeImage and prints them as a readout; no EA value
// is hard-coded in an assertion.
//
// Not tested here because they are not part of this slice: ABI inference,
// function/extent discovery, EH windows, invoker/runtime table, per-EA or
// per-name behavior.

#include "abi/function_table.h"
#include "loader/module_roots.h"
#include "loader/pe_image.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace {

namespace abi = age::engine::abi;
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
constexpr ModuleId kModuleHigh = 5;
constexpr ModuleId kModuleOverflow = 6;
constexpr RootOwnerId kOwner = 9;
constexpr guest_ea kBase = 0x400000;
constexpr u32 kModuleSize = 0x10000;
constexpr guest_ea kEa0 = kBase + 0x1000;
constexpr guest_ea kEa1 = kBase + 0x2000;
constexpr guest_ea kEa2 = kBase + 0x3000;
constexpr guest_ea kEa3 = kBase + 0x4000;
constexpr guest_ea kEa4 = kBase + 0x5000;
constexpr guest_ea kEa5 = kBase + 0x6000;
constexpr u32 kRva0 = 0x1000;
constexpr u32 kRva1 = 0x2000;
constexpr u32 kRva2 = 0x3000;
constexpr u32 kRva3 = 0x4000;
constexpr u32 kRva4 = 0x5000;
constexpr u32 kRva5 = 0x6000;

ModuleFnDesc desc_at(guest_ea ea, u32 rva, RootKind kind = RootKind::Entry,
                     RootOwnerId owner = kOwner, ModuleId module = kModule,
                     const char* export_name = nullptr, u16 ordinal = 0,
                     bool has_ordinal = false) {
    ModuleFnDesc desc{};
    desc.ea = ea;
    desc.module_id = module;
    desc.root_kind = kind;
    desc.export_name = export_name;
    desc.ordinal = ordinal;
    desc.has_ordinal = has_ordinal;
    desc.owner = owner;
    desc.rva = rva;
    return desc;
}

abi::CodeRange range_for(guest_ea begin, guest_ea end, ModuleId module = kModule) {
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

// One stack I32 parameter, I32 return in EAX: a structurally different ABI.
abi::GuestAbi one_stack_param_i32_abi() {
    abi::GuestAbi value = zero_param_i32_abi(false);
    value.params_count = 1;
    abi::GuestParam param;
    param.index = 0;
    param.cls = abi::AbiClass::I32;
    param.size = 4;
    param.loc.kind = abi::Location::Kind::Stack;
    param.loc.stack_off = 0;
    param.loc.size = 4;
    param.is_this = false;
    value.params.push_back(param);
    value.cleanup.owner = abi::CleanupOwner::Callee;
    value.cleanup.ret_imm_bytes = 4;
    value.writes = abi::RegSet::of(abi::Reg::EAX);
    return value;
}

abi::RootRegistrationResult register_one(abi::FunctionTable& table,
                                         const ModuleFnDesc& desc) {
    return table.register_module_functions(
        std::span<const ModuleFnDesc>(&desc, 1));
}

abi::RootRegistrationResult register_all(abi::FunctionTable& table,
                                         const std::vector<ModuleFnDesc>& descs) {
    return table.register_module_functions(
        std::span<const ModuleFnDesc>(descs.data(), descs.size()));
}

bool add_image(abi::FunctionTable& table, ModuleId module, guest_ea base,
               u32 size, abi::RootIssue* issue = nullptr) {
    abi::RootIssue local_issue;
    abi::RootIssue* target = issue != nullptr ? issue : &local_issue;
    const bool ok = table.add_module_image(
        abi::ModuleImageRange{module, base, size}, target);
    if (ok) {
        CHECK(target->code == abi::RootIssueCode::None);
    }
    return ok;
}

// G-ROOT / G-EA: root mapping fields, name copy, unresolved state, and
// descriptor/module/rva validation with batch atomicity.
void test_root_registration() {
    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(add_image(table, kModule, kBase, kModuleSize, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);

    std::string mutable_name = "exported_fn";
    std::vector<ModuleFnDesc> descs;
    descs.push_back(desc_at(kEa0, kRva0));
    descs.push_back(desc_at(kEa1, kRva1, RootKind::Export, kOwner, kModule,
                            mutable_name.c_str(), 7, true));
    descs.push_back(desc_at(kEa2, kRva2, RootKind::DllEntry, kOwner + 1));
    const char* expected_names[3] = {nullptr, "exported_fn", nullptr};

    const abi::RootRegistrationResult result = register_all(table, descs);
    CHECK(result.ok);
    CHECK(result.issues.empty());
    CHECK(result.fn_ids.size() == descs.size());
    CHECK(table.size() == descs.size());
    CHECK(table.entries().size() == descs.size());

    // Mutating the source name after registration must not change the stored
    // copy (export_name is copied into table-owned storage).
    mutable_name.assign("renamed_after_registration");

    for (std::size_t i = 0; i < descs.size(); ++i) {
        const abi::FunctionEntry* entry = table.find_by_ea(descs[i].ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(table.find_by_fn32(descs[i].ea) == entry);
        CHECK(entry->id == result.fn_ids[i]);
        CHECK(entry->id == i + 1);
        CHECK(entry->ea == descs[i].ea);
        CHECK(entry->guest_fn32 == entry->ea);
        CHECK(entry->module == kModule);
        CHECK(entry->rva == descs[i].rva);
        CHECK(entry->kind == abi::FnKind::GuestFunction);
        CHECK(entry->is_root == true);
        CHECK(entry->root_kind == descs[i].root_kind);
        CHECK(entry->root_owner == descs[i].owner);
        CHECK(entry->exported == (descs[i].root_kind == RootKind::Export));
        CHECK(entry->export_ordinal == descs[i].ordinal);
        CHECK(entry->has_export_ordinal == descs[i].has_ordinal);
        if (expected_names[i] == nullptr) {
            CHECK(entry->export_name == nullptr);
        } else {
            CHECK(entry->export_name != nullptr);
            if (entry->export_name != nullptr) {
                CHECK(std::strcmp(entry->export_name, expected_names[i]) == 0);
            }
        }
        // Product root starts in the explicit unresolved-ABI / no-extent state.
        CHECK(entry->abi_id == abi::kUnknownAbi);
        CHECK(entry->abi.id == abi::kUnknownAbi);
        CHECK(entry->abi.params.empty());
        CHECK(entry->callable == false);
        CHECK(entry->ranges.empty());
        CHECK(entry->this_unused == false);
    }

    // G-EA: invalid descriptors are rejected as RootInvalid and leave the table
    // unchanged; a failed batch consumes no FnId.
    {
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(0, 0));
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[0].ea == 0);
            CHECK(r.issues[0].module == kModule);
        }
        CHECK(table.size() == 3);
    }
    {
        // Unknown module (no ModuleImageRange).
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa3, kRva3, RootKind::Entry, kOwner, kModule2));
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[0].ea == kEa3);
            CHECK(r.issues[0].module == kModule2);
        }
        CHECK(table.size() == 3);
    }
    {
        // EA below the module image window.
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kBase - 0x10, 0));
        CHECK(!r.ok);
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
        }
        CHECK(table.size() == 3);
    }
    {
        // EA at the exclusive end of the module image window.
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kBase + kModuleSize, 0));
        CHECK(!r.ok);
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
        }
        CHECK(table.size() == 3);
    }
    {
        // rva != 0 and ea != base + rva.
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa4, kRva3));
        CHECK(!r.ok);
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[0].ea == kEa4);
        }
        CHECK(table.size() == 3);
    }
    {
        // All issues in input order; the valid descriptor in the failing batch
        // is not registered.
        std::vector<ModuleFnDesc> batch;
        batch.push_back(desc_at(0, 0));
        batch.push_back(desc_at(kEa4, kRva4));
        batch.push_back(desc_at(kEa5, kRva4));
        const abi::RootRegistrationResult r = register_all(table, batch);
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 2);
        if (r.issues.size() == 2) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[0].ea == 0);
            CHECK(r.issues[1].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[1].ea == kEa5);
        }
        CHECK(table.size() == 3);
        CHECK(table.find_by_ea(kEa4) == nullptr);
        CHECK(table.find_by_ea(kEa5) == nullptr);
    }
    {
        // Failed batches above consumed no FnId: the next success gets FnId 4.
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa4, kRva4));
        CHECK(r.ok);
        CHECK(r.fn_ids.size() == 1);
        if (r.fn_ids.size() == 1) {
            CHECK(r.fn_ids[0] == 4);
        }
        CHECK(table.size() == 4);
    }
    {
        // rva == 0 means "not provided": the rva check is skipped.
        abi::FunctionTable other;
        CHECK(add_image(other, kModule, kBase, kModuleSize));
        const abi::RootRegistrationResult r = register_one(
            other, desc_at(kEa3, 0, RootKind::OtherAddressTaken));
        CHECK(r.ok);
        CHECK(r.fn_ids.size() == 1);
        CHECK(other.entries().size() == 1);
        if (other.entries().size() == 1) {
            CHECK(other.entries()[0].rva == 0);
            CHECK(other.entries()[0].root_kind == RootKind::OtherAddressTaken);
        }
    }
}

// G-DUP: duplicate EA within a batch or against an already registered root,
// atomic rejection, no FnId consumption, detail retains both sides.
void test_duplicate_roots() {
    abi::FunctionTable table;
    CHECK(add_image(table, kModule, kBase, kModuleSize));
    const abi::RootRegistrationResult first =
        register_one(table, desc_at(kEa0, kRva0, RootKind::Entry, kOwner));
    CHECK(first.ok);
    CHECK(table.size() == 1);

    // Same-batch duplicate with a different owner and root kind.
    {
        std::vector<ModuleFnDesc> batch;
        batch.push_back(desc_at(kEa1, kRva1, RootKind::Entry, kOwner));
        batch.push_back(desc_at(kEa1, kRva1, RootKind::Export, kOwner + 5));
        const abi::RootRegistrationResult r = register_all(table, batch);
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootDuplicate);
            CHECK(r.issues[0].ea == kEa1);
            CHECK(r.issues[0].module == kModule);
            CHECK(r.issues[0].detail.find("owner=9") != std::string::npos);
            CHECK(r.issues[0].detail.find("owner=14") != std::string::npos);
        }
        CHECK(table.size() == 1);
        CHECK(table.find_by_ea(kEa1) == nullptr);
    }

    // Duplicate against an already registered product root.
    {
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa0, kRva0, RootKind::Export, 42));
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootDuplicate);
            CHECK(r.issues[0].ea == kEa0);
            CHECK(r.issues[0].detail.find("owner=9") != std::string::npos);
            CHECK(r.issues[0].detail.find("owner=42") != std::string::npos);
        }
        CHECK(table.size() == 1);
    }

    // Batch with one valid and one duplicate is rejected atomically.
    {
        std::vector<ModuleFnDesc> batch;
        batch.push_back(desc_at(kEa2, kRva2));
        batch.push_back(desc_at(kEa0, kRva0));
        const abi::RootRegistrationResult r = register_all(table, batch);
        CHECK(!r.ok);
        CHECK(r.fn_ids.empty());
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootDuplicate);
            CHECK(r.issues[0].ea == kEa0);
        }
        CHECK(table.size() == 1);
        CHECK(table.find_by_ea(kEa2) == nullptr);
    }

    // Failed batches consumed no FnId: next success gets FnId 2.
    {
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa2, kRva2));
        CHECK(r.ok);
        CHECK(r.fn_ids.size() == 1);
        if (r.fn_ids.size() == 1) {
            CHECK(r.fn_ids[0] == 2);
        }
    }
}

// G-MOD: module image windows (duplicate/overlap/size/overflow) and
// window-based root validation.
void test_module_images() {
    abi::FunctionTable table;
    abi::RootIssue issue;

    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule, kBase, kModuleSize}, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);

    // Duplicate module id.
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModule, kBase + 0x100, 0x100}, &issue));
    CHECK(issue.code == abi::RootIssueCode::ModuleConflict);
    CHECK(issue.module == kModule);

    // Overlapping window for a different module.
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModule2, kBase + kModuleSize - 0x100, 0x200},
        &issue));
    CHECK(issue.code == abi::RootIssueCode::ModuleConflict);
    CHECK(issue.module == kModule2);

    // size == 0.
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModule2, kBase + kModuleSize, 0}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);

    // base + size overflows the 32-bit guest space (computed in u64).
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModule2, 0xFFFF0000u, 0x20000u}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);

    // Adjacent window for module 2 is allowed (half-open ranges).
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModule2, kBase + kModuleSize, 0x1000}, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);

    // Duplicate of the second module.
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModule2, kBase + kModuleSize + 0x100, 0x100},
        &issue));
    CHECK(issue.code == abi::RootIssueCode::ModuleConflict);

    // base + size == 0xFFFFFFFF is allowed; 0xFFFFFFFF + 1 is not.
    CHECK(table.add_module_image(
        abi::ModuleImageRange{kModuleHigh, 0xFFFFF000u, 0xFFFu}, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(!table.add_module_image(
        abi::ModuleImageRange{kModuleOverflow, 0xFFFFFFFFu, 1u}, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);

    // Failed adds never changed the stored windows: registrations in the
    // original module and the adjacent module still succeed and validate
    // against their own windows.
    {
        const abi::RootRegistrationResult r =
            register_one(table, desc_at(kEa0, kRva0));
        CHECK(r.ok);
        CHECK(r.fn_ids.size() == 1);
        if (r.fn_ids.size() == 1) {
            CHECK(r.fn_ids[0] == 1);
        }
    }
    {
        const abi::RootRegistrationResult r = register_one(
            table, desc_at(kBase + kModuleSize + 0x10, 0x10, RootKind::Entry,
                           kOwner, kModule2));
        CHECK(r.ok);
        CHECK(r.fn_ids.size() == 1);
        if (r.fn_ids.size() == 1) {
            CHECK(r.fn_ids[0] == 2);
        }
    }
    {
        // kEa1 is inside module 3's window but the descriptor says module 2.
        const abi::RootRegistrationResult r = register_one(
            table, desc_at(kEa1, kRva1, RootKind::Entry, kOwner, kModule2));
        CHECK(!r.ok);
        CHECK(r.issues.size() == 1);
        if (r.issues.size() == 1) {
            CHECK(r.issues[0].code == abi::RootIssueCode::RootInvalid);
            CHECK(r.issues[0].module == kModule2);
        }
    }
}

// G-OWN: attach_root_extents validation, state, pointer stability, and
// cross-entry overlap (including against legacy insert entries).
void test_root_extents() {
    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(add_image(table, kModule, kBase, kModuleSize));

    const ModuleFnDesc roots[2] = {desc_at(kEa0, kRva0), desc_at(kEa1, kRva1)};
    const abi::RootRegistrationResult reg =
        table.register_module_functions(std::span<const ModuleFnDesc>(roots, 2));
    CHECK(reg.ok);
    CHECK(reg.fn_ids.size() == 2);
    if (!reg.ok || reg.fn_ids.size() != 2) {
        return;
    }
    const FnId fn0 = reg.fn_ids[0];
    const FnId fn1 = reg.fn_ids[1];

    const abi::FunctionEntry* root0 = table.find_by_ea(kEa0);
    const abi::FunctionEntry* root1 = table.find_by_ea(kEa1);
    CHECK(root0 != nullptr && root1 != nullptr);
    if (root0 == nullptr || root1 == nullptr) {
        return;
    }
    const abi::FunctionEntry* entries_before = table.entries().data();
    const abi::CodeRange r0 = range_for(kEa0, kEa0 + 0x40);

    CHECK(table.attach_root_extents(fn0, one_range(r0), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(table.entries().data() == entries_before);
    CHECK(table.find_by_ea(kEa0) == root0);
    CHECK(root0->ranges.size() == 1);
    if (root0->ranges.size() == 1) {
        CHECK(root0->ranges[0] == r0);
    }
    // Extents do not change ABI state.
    CHECK(root0->abi_id == abi::kUnknownAbi);
    CHECK(root0->callable == false);

    // Second attach is rejected and leaves the stored extents untouched.
    {
        const abi::CodeRange again = range_for(kEa0, kEa0 + 0x20);
        CHECK(!table.attach_root_extents(fn0, one_range(again), &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(issue.fn == fn0);
        CHECK(issue.ea == kEa0);
        CHECK(issue.module == kModule);
        CHECK(root0->ranges.size() == 1);
        if (root0->ranges.size() == 1) {
            CHECK(root0->ranges[0] == r0);
        }
    }

    // Empty range list.
    {
        CHECK(!table.attach_root_extents(fn1, std::span<const abi::CodeRange>(),
                                         &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(root1->ranges.empty());
    }

    const auto expect_root_invalid = [&](std::span<const abi::CodeRange> ranges) {
        CHECK(!table.attach_root_extents(fn1, ranges, &issue));
        CHECK(issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(issue.fn == fn1);
        CHECK(root1->ranges.empty());
    };

    {
        // begin == end.
        const abi::CodeRange r = range_for(kEa1 + 0x10, kEa1 + 0x10);
        expect_root_invalid(one_range(r));
    }
    {
        // begin > end.
        const abi::CodeRange r = range_for(kEa1 + 0x20, kEa1 + 0x10);
        expect_root_invalid(one_range(r));
    }
    {
        // Range module differs from the root's module.
        const abi::CodeRange r = range_for(kEa1, kEa1 + 0x10, kModule2);
        expect_root_invalid(one_range(r));
    }
    {
        // Range role is not NormalBody.
        abi::CodeRange r = range_for(kEa1, kEa1 + 0x10);
        r.role = static_cast<abi::RangeRole>(7);
        expect_root_invalid(one_range(r));
    }
    {
        // Range ends outside the module image window.
        const abi::CodeRange r = range_for(kEa1, kBase + kModuleSize + 0x10);
        expect_root_invalid(one_range(r));
    }
    {
        // No range starts at the root entry EA.
        const abi::CodeRange r = range_for(kEa1 + 0x10, kEa1 + 0x20);
        expect_root_invalid(one_range(r));
    }
    {
        // A range starts before the root entry EA.
        const abi::CodeRange ranges[2] = {range_for(kEa1, kEa1 + 0x10),
                                          range_for(kEa1 - 0x10, kEa1)};
        expect_root_invalid(std::span<const abi::CodeRange>(ranges, 2));
    }
    {
        // Self overlap within the attached range set -> CodeOverlap.
        const abi::CodeRange ranges[2] = {
            range_for(kEa1, kEa1 + 0x40),
            range_for(kEa1 + 0x20, kEa1 + 0x60)};
        CHECK(!table.attach_root_extents(
            fn1, std::span<const abi::CodeRange>(ranges, 2), &issue));
        CHECK(issue.code == abi::RootIssueCode::CodeOverlap);
        CHECK(issue.fn == fn1);
        CHECK(root1->ranges.empty());
    }

    // Valid extents for root 1.
    const abi::CodeRange r1 = range_for(kEa1, kEa1 + 0x40);
    CHECK(table.attach_root_extents(fn1, one_range(r1), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(root1->ranges.size() == 1);
    if (root1->ranges.size() == 1) {
        CHECK(root1->ranges[0] == r1);
    }

    // Cross-entry overlap: root 3 starts inside root 0's range; its own range
    // overlaps root 0's range -> CodeOverlap.
    {
        const abi::RootRegistrationResult reg3 =
            register_one(table, desc_at(kEa0 + 0x20, 0));
        CHECK(reg3.ok);
        CHECK(reg3.fn_ids.size() == 1);
        if (reg3.fn_ids.size() == 1) {
            const FnId fn3 = reg3.fn_ids[0];
            const abi::FunctionEntry* root3 = table.find_by_ea(kEa0 + 0x20);
            CHECK(root3 != nullptr);
            if (root3 != nullptr) {
                const abi::CodeRange r = range_for(kEa0 + 0x20, kEa0 + 0x30);
                CHECK(!table.attach_root_extents(fn3, one_range(r), &issue));
                CHECK(issue.code == abi::RootIssueCode::CodeOverlap);
                CHECK(issue.fn == fn3);
                CHECK(root3->ranges.empty());
            }
            CHECK(table.find_by_ea(kEa0)->ranges.size() == 1);
        }
    }

    // Overlap against a legacy insert entry, and non-product FnIds.
    {
        abi::FunctionTable other;
        abi::RootIssue other_issue;
        CHECK(add_image(other, kModule, kBase, kModuleSize));
        const abi::RootRegistrationResult reg_a =
            register_one(other, desc_at(kEa0, kRva0));
        CHECK(reg_a.ok);
        std::string error;
        const ModuleFnDesc probe_desc = desc_at(kEa2, kRva2);
        CHECK(other.insert(probe_desc, zero_param_i32_abi(),
                           range_for(kEa2, kEa2 + 0x40), &error));
        const abi::FunctionEntry* probe = other.find_by_ea(kEa2);
        CHECK(probe != nullptr);
        if (probe != nullptr) {
            const FnId probe_fn = probe->id;
            // Legacy insert entries are not product roots.
            CHECK(!other.attach_root_extents(
                probe_fn, one_range(range_for(kEa2 + 0x10, kEa2 + 0x20)),
                &other_issue));
            CHECK(other_issue.code == abi::RootIssueCode::RootInvalid);
            CHECK(other_issue.fn == probe_fn);
            CHECK(!other.attach_root_abi(probe_fn, zero_param_i32_abi(),
                                         &other_issue));
            CHECK(other_issue.code == abi::RootIssueCode::RootInvalid);
        }
        // Unknown / zero FnIds.
        CHECK(!other.attach_root_extents(
            0, one_range(range_for(kEa2 + 0x10, kEa2 + 0x20)), &other_issue));
        CHECK(other_issue.code == abi::RootIssueCode::RootInvalid);
        CHECK(!other.attach_root_extents(
            9999, one_range(range_for(kEa2 + 0x10, kEa2 + 0x20)), &other_issue));
        CHECK(other_issue.code == abi::RootIssueCode::RootInvalid);

        // Root B starts inside the legacy probe's range; attach overlaps it.
        const abi::RootRegistrationResult reg_b =
            register_one(other, desc_at(kEa2 + 0x20, 0));
        CHECK(reg_b.ok);
        CHECK(reg_b.fn_ids.size() == 1);
        if (reg_b.fn_ids.size() == 1) {
            const abi::CodeRange r = range_for(kEa2 + 0x20, kEa2 + 0x30);
            CHECK(!other.attach_root_extents(reg_b.fn_ids[0], one_range(r),
                                             &other_issue));
            CHECK(other_issue.code == abi::RootIssueCode::CodeOverlap);
            CHECK(other_issue.fn == reg_b.fn_ids[0]);
        }
    }

    // Adjacent ranges are allowed (half-open intervals).
    {
        abi::FunctionTable other;
        abi::RootIssue other_issue;
        CHECK(add_image(other, kModule, kBase, kModuleSize));
        const ModuleFnDesc two[2] = {desc_at(kEa0, kRva0),
                                     desc_at(kEa0 + 0x20, 0)};
        const abi::RootRegistrationResult reg = other.register_module_functions(
            std::span<const ModuleFnDesc>(two, 2));
        CHECK(reg.ok);
        CHECK(reg.fn_ids.size() == 2);
        if (reg.ok && reg.fn_ids.size() == 2) {
            CHECK(other.attach_root_extents(
                reg.fn_ids[0], one_range(range_for(kEa0, kEa0 + 0x20)),
                &other_issue));
            CHECK(other_issue.code == abi::RootIssueCode::None);
            CHECK(other.attach_root_extents(
                reg.fn_ids[1], one_range(range_for(kEa0 + 0x20, kEa0 + 0x40)),
                &other_issue));
            CHECK(other_issue.code == abi::RootIssueCode::None);
        }
    }
}

// G-LOOK: exact lookup classification, MidEntry without nearest fallback,
// nearest_below/nearest_above diagnostics.
void test_lookup_classification() {
    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(add_image(table, kModule, kBase, kModuleSize));

    const ModuleFnDesc roots[2] = {desc_at(kEa0, kRva0), desc_at(kEa1, kRva1)};
    const abi::RootRegistrationResult reg =
        table.register_module_functions(std::span<const ModuleFnDesc>(roots, 2));
    CHECK(reg.ok);
    CHECK(reg.fn_ids.size() == 2);
    if (!reg.ok || reg.fn_ids.size() != 2) {
        return;
    }
    const FnId fn0 = reg.fn_ids[0];
    const FnId fn1 = reg.fn_ids[1];
    const abi::FunctionEntry* root0 = table.find_by_ea(kEa0);
    const abi::FunctionEntry* root1 = table.find_by_ea(kEa1);
    CHECK(root0 != nullptr && root1 != nullptr);
    if (root0 == nullptr || root1 == nullptr) {
        return;
    }

    // 0 is the reserved null guest_fn32.
    abi::LookupResult result = table.lookup_fn32(0);
    CHECK(result.status == abi::LookupStatus::Miss);
    CHECK(result.entry == nullptr);
    CHECK(result.owner_ea == 0);
    CHECK(result.offset == 0);
    CHECK(result.nearest_below == 0);
    CHECK(result.nearest_above == kEa0);

    // Registered root, ABI unresolved -> UnknownAbi with entry.
    result = table.lookup_fn32(kEa0);
    CHECK(result.status == abi::LookupStatus::UnknownAbi);
    CHECK(result.entry == root0);
    CHECK(result.owner_ea == 0);
    CHECK(result.offset == 0);
    CHECK(result.nearest_below == 0);
    CHECK(result.nearest_above == kEa1);

    CHECK(table.attach_root_abi(fn0, zero_param_i32_abi(), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    // ABI resolved but extents not attached -> NotGenerated.
    result = table.lookup_fn32(kEa0);
    CHECK(result.status == abi::LookupStatus::NotGenerated);
    CHECK(result.entry == root0);
    CHECK(result.entry->abi_id != abi::kUnknownAbi);
    CHECK(result.entry->ranges.empty());

    const abi::CodeRange r0 = range_for(kEa0, kEa0 + 0x40);
    CHECK(table.attach_root_extents(fn0, one_range(r0), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);

    result = table.lookup_fn32(kEa0);
    CHECK(result.status == abi::LookupStatus::Found);
    CHECK(result.entry == root0);
    CHECK(result.owner_ea == 0);
    CHECK(result.offset == 0);

    // Inside a NormalBody range but not an entry -> MidEntry, never the
    // nearest entry.
    result = table.lookup_fn32(kEa0 + 0x10);
    CHECK(result.status == abi::LookupStatus::MidEntry);
    CHECK(result.entry == nullptr);
    CHECK(result.owner_ea == kEa0);
    CHECK(result.offset == 0x10);
    CHECK(result.nearest_below == kEa0);
    CHECK(result.nearest_above == kEa1);

    // Exclusive range end and an address before the entry -> Miss.
    result = table.lookup_fn32(kEa0 + 0x40);
    CHECK(result.status == abi::LookupStatus::Miss);
    CHECK(result.entry == nullptr);
    CHECK(result.owner_ea == 0);
    CHECK(result.offset == 0);
    CHECK(result.nearest_below == kEa0);
    CHECK(result.nearest_above == kEa1);

    result = table.lookup_fn32(kEa0 - 1);
    CHECK(result.status == abi::LookupStatus::Miss);
    CHECK(result.entry == nullptr);
    CHECK(result.nearest_below == 0);
    CHECK(result.nearest_above == kEa0);

    // Root 1 still has no ABI / no extents.
    result = table.lookup_fn32(kEa1);
    CHECK(result.status == abi::LookupStatus::UnknownAbi);
    CHECK(result.entry == root1);

    CHECK(table.attach_root_abi(fn1, one_stack_param_i32_abi(), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    result = table.lookup_fn32(kEa1);
    CHECK(result.status == abi::LookupStatus::NotGenerated);
    CHECK(result.entry == root1);
    CHECK(result.entry->ranges.empty());

    // Mid-entry still uses the owning range's entry, not nearest_below/above.
    result = table.lookup_fn32(kEa0 + 0x8);
    CHECK(result.status == abi::LookupStatus::MidEntry);
    CHECK(result.entry == nullptr);
    CHECK(result.owner_ea == kEa0);
    CHECK(result.offset == 0x8);
    CHECK(result.nearest_below == kEa0);
    CHECK(result.nearest_above == kEa1);
}

// G-ABI: attach_root_abi state, structural validation, shared canonical AbiId
// cache with legacy insert, per-entry metadata independence.
void test_root_abi_attach() {
    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(add_image(table, kModule, kBase, kModuleSize));

    const ModuleFnDesc roots[2] = {desc_at(kEa0, kRva0), desc_at(kEa1, kRva1)};
    const abi::RootRegistrationResult reg =
        table.register_module_functions(std::span<const ModuleFnDesc>(roots, 2));
    CHECK(reg.ok);
    CHECK(reg.fn_ids.size() == 2);
    if (!reg.ok || reg.fn_ids.size() != 2) {
        return;
    }
    const FnId fn0 = reg.fn_ids[0];
    const FnId fn1 = reg.fn_ids[1];

    const abi::GuestAbi abi_a = zero_param_i32_abi(true);
    CHECK(table.attach_root_abi(fn0, abi_a, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    const abi::FunctionEntry* e0 = table.find_by_ea(kEa0);
    CHECK(e0 != nullptr);
    if (e0 == nullptr) {
        return;
    }
    CHECK(e0->abi_id != abi::kUnknownAbi);
    CHECK(e0->abi.id == e0->abi_id);
    CHECK(e0->callable == true);
    CHECK(e0->this_unused == abi_a.this_unused);
    CHECK(e0->this_unused == true);
    CHECK(e0->ranges.empty());
    CHECK(e0->abi.arg_area_mode == abi_a.arg_area_mode);
    CHECK(e0->abi.params_count == abi_a.params_count);
    CHECK(e0->abi.params.size() == abi_a.params.size());
    CHECK(e0->abi.ret.kind == abi_a.ret.kind);
    CHECK(e0->abi.ret.value_cls == abi_a.ret.value_cls);
    CHECK(e0->abi.ret.regs == abi_a.ret.regs);
    CHECK(e0->abi.cleanup.owner == abi_a.cleanup.owner);
    CHECK(e0->abi.cleanup.ret_imm_bytes == abi_a.cleanup.ret_imm_bytes);
    CHECK(e0->abi.cleanup.unique_ret == abi_a.cleanup.unique_ret);
    CHECK(e0->abi.cleanup.normal_ret_count == abi_a.cleanup.normal_ret_count);
    CHECK(e0->abi.writes == abi_a.writes);
    const AbiId abi_a_id = e0->abi_id;

    // Second attach -> RootInvalid, entry unchanged.
    issue = abi::RootIssue{};
    CHECK(!table.attach_root_abi(fn0, one_stack_param_i32_abi(), &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(issue.fn == fn0);
    CHECK(issue.ea == kEa0);
    CHECK(table.find_by_ea(kEa0)->abi_id == abi_a_id);

    const abi::FunctionEntry* e1 = table.find_by_ea(kEa1);
    CHECK(e1 != nullptr);
    if (e1 == nullptr) {
        return;
    }

    // params_count != params.size() -> AbiInvalid, entry unchanged.
    {
        abi::GuestAbi bad = zero_param_i32_abi();
        bad.params_count = 1;
        issue = abi::RootIssue{};
        CHECK(!table.attach_root_abi(fn1, bad, &issue));
        CHECK(issue.code == abi::RootIssueCode::AbiInvalid);
        CHECK(issue.fn == fn1);
        CHECK(e1->abi_id == abi::kUnknownAbi);
        CHECK(e1->abi.id == abi::kUnknownAbi);
        CHECK(e1->callable == false);
        CHECK(e1->this_unused == false);
    }
    // A param whose index != vector position -> AbiInvalid.
    {
        abi::GuestAbi bad = one_stack_param_i32_abi();
        bad.params[0].index = 1;
        issue = abi::RootIssue{};
        CHECK(!table.attach_root_abi(fn1, bad, &issue));
        CHECK(issue.code == abi::RootIssueCode::AbiInvalid);
        CHECK(e1->abi_id == abi::kUnknownAbi);
    }
    // params_count smaller than params.size() -> AbiInvalid.
    {
        abi::GuestAbi bad = zero_param_i32_abi();
        bad.params.push_back(abi::GuestParam{});
        issue = abi::RootIssue{};
        CHECK(!table.attach_root_abi(fn1, bad, &issue));
        CHECK(issue.code == abi::RootIssueCode::AbiInvalid);
        CHECK(e1->abi_id == abi::kUnknownAbi);
    }

    // Legacy insert with the same structural shape (different per-entry
    // metadata) shares the canonical AbiId allocated by attach_root_abi, and
    // keeps its own per-entry metadata (not the cache's).
    const abi::GuestAbi variant = zero_param_i32_abi_metadata_variant();
    std::string error;
    const ModuleFnDesc probe_desc = desc_at(kEa2, kRva2);
    CHECK(table.insert(probe_desc, variant, range_for(kEa2, kEa2 + 0x10),
                       &error));
    const abi::FunctionEntry* probe = table.find_by_ea(kEa2);
    CHECK(probe != nullptr);
    if (probe == nullptr) {
        return;
    }
    CHECK(probe->abi_id == abi_a_id);
    CHECK(probe->this_unused == variant.this_unused);
    CHECK(probe->this_unused == false);
    CHECK(probe->abi.cleanup.owner == variant.cleanup.owner);
    CHECK(probe->abi.cleanup.ret_imm_bytes == variant.cleanup.ret_imm_bytes);
    CHECK(probe->abi.cleanup.unique_ret == variant.cleanup.unique_ret);
    CHECK(probe->abi.cleanup.normal_ret_count ==
          variant.cleanup.normal_ret_count);
    CHECK(probe->abi.writes == variant.writes);
    CHECK(probe->callable == true);
    const FnId probe_fn = probe->id;

    // A structurally different ABI inserted first allocates a new AbiId; the
    // product attach reuses that same AbiId.
    const abi::GuestAbi abi_b = one_stack_param_i32_abi();
    const ModuleFnDesc probe2_desc = desc_at(kEa3, kRva3);
    CHECK(table.insert(probe2_desc, abi_b, range_for(kEa3, kEa3 + 0x10),
                       &error));
    const abi::FunctionEntry* probe2 = table.find_by_ea(kEa3);
    CHECK(probe2 != nullptr);
    if (probe2 == nullptr) {
        return;
    }
    CHECK(probe2->abi_id != abi::kUnknownAbi);
    CHECK(probe2->abi_id != abi_a_id);
    const AbiId abi_b_id = probe2->abi_id;

    issue = abi::RootIssue{};
    CHECK(table.attach_root_abi(fn1, abi_b, &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    e1 = table.find_by_ea(kEa1);  // re-fetch: insert may reallocate entries_
    CHECK(e1 != nullptr);
    if (e1 != nullptr) {
        CHECK(e1->abi_id == abi_b_id);
        CHECK(e1->abi.id == abi_b_id);
        CHECK(e1->callable == true);
        CHECK(e1->this_unused == abi_b.this_unused);
        CHECK(e1->abi.params.size() == 1);
        if (e1->abi.params.size() == 1) {
            CHECK(e1->abi.params[0].loc == abi_b.params[0].loc);
            CHECK(e1->abi.params[0].cls == abi_b.params[0].cls);
        }
    }

    // Attach only applies to product roots.
    issue = abi::RootIssue{};
    CHECK(!table.attach_root_abi(probe_fn, abi_b, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(issue.fn == probe_fn);
    issue = abi::RootIssue{};
    CHECK(!table.attach_root_abi(0, abi_b, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    issue = abi::RootIssue{};
    CHECK(!table.attach_root_abi(9999, abi_b, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
}

// G-GATE: incomplete_roots ordering and content; legacy entries are excluded.
void test_completeness_gate() {
    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(add_image(table, kModule, kBase, kModuleSize));

    const ModuleFnDesc roots[2] = {desc_at(kEa0, kRva0), desc_at(kEa1, kRva1)};
    const abi::RootRegistrationResult reg =
        table.register_module_functions(std::span<const ModuleFnDesc>(roots, 2));
    CHECK(reg.ok);
    CHECK(reg.fn_ids.size() == 2);
    if (!reg.ok || reg.fn_ids.size() != 2) {
        return;
    }
    const FnId fn0 = reg.fn_ids[0];
    const FnId fn1 = reg.fn_ids[1];

    std::vector<abi::RootIssue> gate = table.incomplete_roots();
    CHECK(gate.size() == 4);
    if (gate.size() == 4) {
        CHECK(gate[0].code == abi::RootIssueCode::UnknownAbi);
        CHECK(gate[0].ea == kEa0);
        CHECK(gate[0].module == kModule);
        CHECK(gate[0].fn == fn0);
        CHECK(gate[1].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[1].ea == kEa0);
        CHECK(gate[1].fn == fn0);
        CHECK(gate[2].code == abi::RootIssueCode::UnknownAbi);
        CHECK(gate[2].ea == kEa1);
        CHECK(gate[2].fn == fn1);
        CHECK(gate[3].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[3].ea == kEa1);
        CHECK(gate[3].fn == fn1);
    }

    CHECK(table.attach_root_abi(fn0, zero_param_i32_abi(), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    gate = table.incomplete_roots();
    CHECK(gate.size() == 3);
    if (gate.size() == 3) {
        CHECK(gate[0].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[0].ea == kEa0);
        CHECK(gate[0].fn == fn0);
        CHECK(gate[1].code == abi::RootIssueCode::UnknownAbi);
        CHECK(gate[1].ea == kEa1);
        CHECK(gate[1].fn == fn1);
        CHECK(gate[2].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[2].ea == kEa1);
        CHECK(gate[2].fn == fn1);
    }

    CHECK(table.attach_root_extents(
        fn0, one_range(range_for(kEa0, kEa0 + 0x20)), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    gate = table.incomplete_roots();
    CHECK(gate.size() == 2);
    if (gate.size() == 2) {
        CHECK(gate[0].code == abi::RootIssueCode::UnknownAbi);
        CHECK(gate[0].ea == kEa1);
        CHECK(gate[0].fn == fn1);
        CHECK(gate[1].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[1].ea == kEa1);
        CHECK(gate[1].fn == fn1);
    }

    CHECK(table.attach_root_abi(fn1, one_stack_param_i32_abi(), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    gate = table.incomplete_roots();
    CHECK(gate.size() == 1);
    if (gate.size() == 1) {
        CHECK(gate[0].code == abi::RootIssueCode::ExtentMissing);
        CHECK(gate[0].ea == kEa1);
        CHECK(gate[0].fn == fn1);
    }

    // A failed extent attach does not change the gate.
    CHECK(!table.attach_root_extents(fn1, std::span<const abi::CodeRange>(),
                                     &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(table.incomplete_roots().size() == 1);

    CHECK(table.attach_root_extents(
        fn1, one_range(range_for(kEa1, kEa1 + 0x20)), &issue));
    CHECK(issue.code == abi::RootIssueCode::None);
    CHECK(table.incomplete_roots().empty());

    // Legacy insert entries are always complete and never appear in the gate.
    {
        abi::FunctionTable legacy;
        CHECK(add_image(legacy, kModule, kBase, kModuleSize));
        std::string error;
        CHECK(legacy.insert(desc_at(kEa2, kRva2), zero_param_i32_abi(),
                            range_for(kEa2, kEa2 + 0x10), &error));
        CHECK(legacy.incomplete_roots().empty());
        CHECK(legacy.lookup_fn32(kEa2).status == abi::LookupStatus::Found);
    }

    // Diagnostic error-code text (including reserved codes).
    CHECK(std::strcmp(abi::root_issue_code_text(abi::RootIssueCode::None),
                      "none") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::RootInvalid),
              "root_invalid") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::RootDuplicate),
              "root_duplicate") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::RootNotDeclared),
              "root_not_declared") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::ModuleConflict),
              "module_conflict") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::CodeOverlap),
              "code_overlap") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::RangeConflict),
              "range_conflict") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::UnknownAbi),
              "unknown_abi") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::ExtentMissing),
              "extent_missing") == 0);
    CHECK(std::strcmp(
              abi::root_issue_code_text(abi::RootIssueCode::AbiInvalid),
              "abi_invalid") == 0);
}

// G-COMPAT: legacy insert / find_* behavior unchanged; both paths coexist and
// share the AbiId namespace; product roots reject legacy EAs.
void test_compatibility_with_legacy_insert() {
    abi::FunctionTable table;
    CHECK(add_image(table, kModule, kBase, kModuleSize));
    std::string error;
    const ModuleFnDesc probe_desc = desc_at(kEa2, kRva2);
    const abi::GuestAbi abi_a = zero_param_i32_abi();
    CHECK(table.insert(probe_desc, abi_a, range_for(kEa2, kEa2 + 0x10),
                       &error));
    const abi::FunctionEntry* legacy = table.find_by_ea(kEa2);
    CHECK(legacy != nullptr);
    if (legacy == nullptr) {
        return;
    }
    const FnId legacy_fn = legacy->id;
    const AbiId legacy_abi_id = legacy->abi_id;
    CHECK(legacy_abi_id != abi::kUnknownAbi);
    CHECK(table.find_by_fn32(kEa2) == legacy);
    CHECK(legacy->is_root == true);
    CHECK(legacy->callable == true);
    CHECK(legacy->ranges.size() == 1);

    // Legacy duplicate rejection is unchanged.
    const std::size_t before = table.size();
    error = "sentinel";
    CHECK(!table.insert(probe_desc, abi_a, range_for(kEa2, kEa2 + 0x10),
                        &error));
    CHECK(!error.empty());
    CHECK(table.size() == before);

    // Product root registration coexists with the legacy entry.
    const abi::RootRegistrationResult reg =
        register_one(table, desc_at(kEa0, kRva0));
    CHECK(reg.ok);
    CHECK(reg.fn_ids.size() == 1);
    if (reg.fn_ids.size() == 1) {
        CHECK(reg.fn_ids[0] == 2);
    }
    CHECK(table.find_by_ea(kEa0) != nullptr);
    CHECK(table.find_by_fn32(kEa0) == table.find_by_ea(kEa0));

    // A product root cannot duplicate a legacy EA.
    const abi::RootRegistrationResult dup =
        register_one(table, desc_at(kEa2, kRva2));
    CHECK(!dup.ok);
    CHECK(dup.fn_ids.empty());
    CHECK(dup.issues.size() == 1);
    if (dup.issues.size() == 1) {
        CHECK(dup.issues[0].code == abi::RootIssueCode::RootDuplicate);
        CHECK(dup.issues[0].ea == kEa2);
    }
    CHECK(table.size() == 2);

    // Legacy insert still works after product registration and shares the
    // AbiId namespace.
    const ModuleFnDesc probe2_desc = desc_at(kEa3, kRva3);
    CHECK(table.insert(probe2_desc, abi_a, range_for(kEa3, kEa3 + 0x10),
                       &error));
    const abi::FunctionEntry* probe2 = table.find_by_ea(kEa3);
    CHECK(probe2 != nullptr);
    if (probe2 != nullptr) {
        CHECK(probe2->abi_id == legacy_abi_id);
        CHECK(probe2->callable == true);
    }

    // Legacy entries are not product roots: attach is rejected.
    abi::RootIssue issue;
    CHECK(!table.attach_root_abi(legacy_fn, abi_a, &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    issue = abi::RootIssue{};
    CHECK(!table.attach_root_extents(
        legacy_fn, one_range(range_for(kEa2, kEa2 + 0x10)), &issue));
    CHECK(issue.code == abi::RootIssueCode::RootInvalid);
    CHECK(table.find_by_ea(kEa2)->ranges.size() == 1);
}

const char* kind_text(RootKind kind) {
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

// G-REAL: real AGE Entry/Export roots through loader + 02 product root
// registration. EA/name values are derived from PeImage and printed, never
// hard-coded in assertions.
void test_real_asset(const std::string& asset) {
    loader::PeImage image;
    std::string error;
    const bool loaded = loader::load_pe_file(asset, image, &error);
    std::printf("[root-registration-real] asset=%s loaded=%s error='%s'\n",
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
    std::printf("[root-registration-real] roots_ok=%s roots=%zu error='%s'\n",
                roots_ok ? "yes" : "no", roots.size(), error.c_str());
    CHECK(roots_ok);
    if (!roots_ok) {
        return;
    }

    const guest_ea entry_ea =
        image.entry_rva != 0 ? image.image_base + image.entry_rva : 0;
    std::printf("[root-registration-real] image_base=0x%08X entry_rva=0x%08X "
                "entry_ea=0x%08X size_of_image=0x%X exports=%zu roots=%zu\n",
                static_cast<unsigned>(image.image_base),
                static_cast<unsigned>(image.entry_rva),
                static_cast<unsigned>(entry_ea),
                static_cast<unsigned>(image.size_of_image),
                image.exports.size(), roots.size());
    for (const loader::ExportDesc& export_desc : image.exports) {
        std::printf("[root-registration-real] export='%s' ordinal=%u "
                    "ea=0x%08X rva=0x%08X\n",
                    export_desc.name.c_str(),
                    static_cast<unsigned>(export_desc.ordinal),
                    static_cast<unsigned>(image.image_base + export_desc.rva),
                    static_cast<unsigned>(export_desc.rva));
    }
    for (std::size_t i = 0; i < roots.size(); ++i) {
        const ModuleFnDesc& root = roots[i];
        std::printf("[root-registration-real] root #%zu kind=%s "
                    "ea=0x%08X rva=0x%08X module=%u owner=%u ordinal=%u "
                    "has_ordinal=%s name='%s'\n",
                    i, kind_text(root.root_kind),
                    static_cast<unsigned>(root.ea),
                    static_cast<unsigned>(root.rva),
                    static_cast<unsigned>(root.module_id),
                    static_cast<unsigned>(root.owner),
                    static_cast<unsigned>(root.ordinal),
                    root.has_ordinal ? "yes" : "no",
                    root.export_name != nullptr ? root.export_name : "");
    }

    abi::FunctionTable table;
    abi::RootIssue issue;
    CHECK(table.add_module_image(
        abi::ModuleImageRange{module_id, image.image_base, image.size_of_image},
        &issue));
    CHECK(issue.code == abi::RootIssueCode::None);

    const abi::RootRegistrationResult reg =
        table.register_module_functions(
            std::span<const ModuleFnDesc>(roots.data(), roots.size()));
    CHECK(reg.ok);
    CHECK(reg.issues.empty());
    CHECK(reg.fn_ids.size() == roots.size());
    CHECK(table.size() == roots.size());

    for (std::size_t i = 0; i < roots.size() && i < reg.fn_ids.size(); ++i) {
        const ModuleFnDesc& root = roots[i];
        const abi::FunctionEntry* entry = table.find_by_ea(root.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->id == reg.fn_ids[i]);
        CHECK(entry->ea == root.ea);
        CHECK(entry->guest_fn32 == entry->ea);
        CHECK(entry->module == module_id);
        CHECK(entry->root_owner == owner);
        CHECK(entry->rva == root.rva);
        CHECK(entry->root_kind == root.root_kind);
        CHECK(entry->exported == (root.root_kind == RootKind::Export));
        CHECK(entry->has_export_ordinal == root.has_ordinal);
        CHECK(entry->export_ordinal == root.ordinal);
        CHECK(entry->is_root == true);
        CHECK(entry->kind == abi::FnKind::GuestFunction);
        CHECK(entry->abi_id == abi::kUnknownAbi);
        CHECK(entry->callable == false);
        CHECK(entry->ranges.empty());
        if (root.export_name == nullptr) {
            CHECK(entry->export_name == nullptr);
        } else {
            CHECK(entry->export_name != nullptr);
            if (entry->export_name != nullptr) {
                CHECK(std::strcmp(entry->export_name, root.export_name) == 0);
            }
        }
        // Root EA/rva are consistent with the parsed PE facts (derived, not
        // hard-coded).
        if (root.rva != 0) {
            CHECK(static_cast<u64>(root.ea) ==
                  static_cast<u64>(image.image_base) + root.rva);
        }
        const abi::LookupResult lookup = table.lookup_fn32(root.ea);
        CHECK(lookup.status == abi::LookupStatus::UnknownAbi);
        CHECK(lookup.entry == entry);
    }

    // Completeness gate lists UnknownAbi then ExtentMissing for every root, in
    // registration order.
    const std::vector<abi::RootIssue> gate = table.incomplete_roots();
    CHECK(gate.size() == roots.size() * 2);
    if (gate.size() == roots.size() * 2) {
        for (std::size_t i = 0; i < roots.size(); ++i) {
            CHECK(gate[2 * i].code == abi::RootIssueCode::UnknownAbi);
            CHECK(gate[2 * i].ea == roots[i].ea);
            CHECK(gate[2 * i].module == module_id);
            CHECK(gate[2 * i].fn == reg.fn_ids[i]);
            CHECK(gate[2 * i + 1].code == abi::RootIssueCode::ExtentMissing);
            CHECK(gate[2 * i + 1].ea == roots[i].ea);
            CHECK(gate[2 * i + 1].module == module_id);
            CHECK(gate[2 * i + 1].fn == reg.fn_ids[i]);
        }
    }

    // Duplicate registration of the real roots fails atomically.
    const std::size_t before = table.size();
    const abi::RootRegistrationResult dup =
        table.register_module_functions(
            std::span<const ModuleFnDesc>(roots.data(), roots.size()));
    CHECK(!dup.ok);
    CHECK(dup.fn_ids.empty());
    CHECK(dup.issues.size() == roots.size());
    for (const abi::RootIssue& dup_issue : dup.issues) {
        CHECK(dup_issue.code == abi::RootIssueCode::RootDuplicate);
    }
    CHECK(table.size() == before);

    // The PE entry root is present (derived from image.entry_rva/is_dll).
    if (image.entry_rva != 0) {
        const RootKind entry_kind =
            image.is_dll ? RootKind::DllEntry : RootKind::Entry;
        bool found_entry = false;
        for (const ModuleFnDesc& root : roots) {
            if (root.root_kind == entry_kind && root.ea == entry_ea) {
                found_entry = true;
            }
        }
        CHECK(found_entry);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "usage: %s [AGE.EXE]\n",
                     argc > 0 ? argv[0] : "probe");
        return 2;
    }

    test_root_registration();
    test_duplicate_roots();
    test_module_images();
    test_root_extents();
    test_lookup_classification();
    test_root_abi_attach();
    test_completeness_gate();
    test_compatibility_with_legacy_insert();

    if (argc == 2) {
        test_real_asset(argv[1]);
    }

    if (g_failures != 0) {
        std::printf("age-engine-02-root-registration: FAIL (%d failure(s), "
                    "%d checks)\n",
                    g_failures, g_checks);
        return 1;
    }
    std::printf("age-engine-02-root-registration: PASS (%d checks%s)\n",
                g_checks, argc == 2 ? " incl. real asset" : "");
    return 0;
}
