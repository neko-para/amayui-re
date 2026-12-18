// Module 02 slice 02-0 probe: canonical ABI data model + minimal function
// table built from explicit ModuleFnDesc / GuestAbi / CodeRange inputs.
//
// Everything here is synthetic data. No test asserts automatic ABI inference,
// function discovery, root registration, call-site resolution, or runtime
// dispatch, because those are not implemented in this slice. Expected values
// come from the design 02 §4.1 field/table semantics and the allocation rules
// documented in src/abi/function_table.h, not from the game, saves, corpus, or
// the old emulator.

#include "abi/abi_lowering.h"
#include "abi/function_table.h"

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>

namespace {

namespace abi = age::engine::abi;
using age::engine::AbiId;
using age::engine::FnId;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::RootKind;
using age::engine::RootOwnerId;
using age::engine::u16;
using age::engine::u32;
using age::engine::guest_ea;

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

// Synthetic fixture values, shared by the tests below. They are not game
// addresses or game counts.
constexpr ModuleId kModule = 3;
constexpr ModuleId kOtherModule = 4;
constexpr RootOwnerId kOwner = 9;
constexpr guest_ea kEa0 = 0x401000;
constexpr u32 kRva0 = 0x1000;

abi::GuestAbi zero_param_i32_abi() {
    abi::GuestAbi abi;
    abi.arg_area_mode = abi::ArgAreaMode::Direct;
    abi.this_unused = true;
    abi.params_count = 0;
    abi.ret.kind = abi::RetKind::I32;
    abi.ret.value_cls = abi::AbiClass::I32;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = abi::CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    return abi;
}

// A caller-explicit one-stack-parameter ABI, used to exercise GuestParam and
// non-zero ret_imm data mapping. It is not inferred from any function body.
abi::GuestAbi one_param_i32_callee_cleanup_abi() {
    abi::GuestAbi abi;
    abi.arg_area_mode = abi::ArgAreaMode::Direct;
    abi.this_unused = false;
    abi.params_count = 1;

    abi::GuestParam param;
    param.index = 0;
    param.cls = abi::AbiClass::I32;
    param.size = 4;
    param.loc.kind = abi::Location::Kind::Stack;
    param.loc.stack_off = 0;
    param.loc.size = 4;
    param.is_this = false;
    param.name_hint = "arg0";
    abi.params.push_back(param);

    abi.ret.kind = abi::RetKind::I32;
    abi.ret.value_cls = abi::AbiClass::I32;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = abi::CleanupOwner::Callee;
    abi.cleanup.ret_imm_bytes = 4;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX);
    return abi;
}

// A caller-explicit one-register-parameter ABI, used to compare ABI-identity
// fields (is_this/Location) while keeping the rest of the shape fixed.
abi::GuestAbi one_register_param_abi(abi::Reg reg) {
    abi::GuestAbi abi;
    abi.arg_area_mode = abi::ArgAreaMode::Direct;
    abi.this_unused = false;
    abi.params_count = 1;

    abi::GuestParam param;
    param.index = 0;
    param.cls = abi::AbiClass::I32;
    param.size = 4;
    param.loc.kind = abi::Location::Kind::Reg;
    param.loc.reg = reg;
    param.loc.reg_width = 32;
    param.loc.size = 4;
    param.is_this = false;
    param.name_hint = nullptr;
    abi.params.push_back(param);

    abi.ret.kind = abi::RetKind::I32;
    abi.ret.value_cls = abi::AbiClass::I32;
    abi.ret.regs = abi::RegSet::of(abi::Reg::EAX);
    abi.ret.width_bits = 32;
    abi.cleanup.owner = abi::CleanupOwner::Caller;
    abi.cleanup.ret_imm_bytes = 0;
    abi.cleanup.unique_ret = true;
    abi.cleanup.normal_ret_count = 1;
    abi.writes = abi::RegSet::of(abi::Reg::EAX);
    return abi;
}

// Explicit 2x I32 stack stdcall shape (no this): used to prove the thiscall
// shape does not share its AbiId just because it also has two stack params.
abi::GuestAbi two_stack_stdcall_abi() {
    abi::GuestAbi abi = one_param_i32_callee_cleanup_abi();
    abi.this_unused = true;
    abi.this_loc = abi::Location{};
    abi.cleanup.owner = abi::CleanupOwner::Callee;
    abi.cleanup.ret_imm_bytes = 8;
    abi.params_count = 2;
    abi.params.clear();
    for (std::size_t i = 0; i < 2; ++i) {
        abi::GuestParam param;
        param.index = static_cast<u16>(i);
        param.cls = abi::AbiClass::I32;
        param.size = 4;
        param.loc.kind = abi::Location::Kind::Stack;
        param.loc.stack_off = static_cast<u16>(i * 4);
        param.loc.size = 4;
        param.is_this = false;
        abi.params.push_back(param);
    }
    abi.writes = abi::RegSet::of(abi::Reg::EAX).with(abi::Reg::EDX);
    return abi;
}

// Explicit thiscall shape per design 02 §2.4.3/§4.1: ECX this is params[0]
// (is_this=true, Register ECX), followed by the two stack params[1]/[2].
abi::GuestAbi two_stack_thiscall_abi() {
    abi::GuestAbi abi = two_stack_stdcall_abi();
    abi.this_unused = false;
    abi.this_loc.kind = abi::Location::Kind::Reg;
    abi.this_loc.reg = abi::Reg::ECX;
    abi.this_loc.reg_hi = abi::Reg::NONE;
    abi.this_loc.reg_width = 32;
    abi.this_loc.stack_off = 0;
    abi.this_loc.size = 4;
    abi.params_count = 3;
    abi::GuestParam this_param;
    this_param.index = 0;
    this_param.cls = abi::AbiClass::I32;
    this_param.size = 4;
    this_param.loc.kind = abi::Location::Kind::Reg;
    this_param.loc.reg = abi::Reg::ECX;
    this_param.loc.reg_hi = abi::Reg::NONE;
    this_param.loc.reg_width = 32;
    this_param.loc.stack_off = 0;
    this_param.loc.size = 4;
    this_param.is_this = true;
    abi.params.insert(abi.params.begin(), this_param);
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        abi.params[i].index = static_cast<u16>(i);
    }
    return abi;
}

ModuleFnDesc export_root(guest_ea ea, u32 rva) {
    ModuleFnDesc desc{};
    desc.ea = ea;
    desc.module_id = kModule;
    desc.root_kind = RootKind::Export;
    desc.export_name = "probe_export";  // string literal; outlives the tests
    desc.ordinal = 7;
    desc.has_ordinal = true;
    desc.owner = kOwner;
    desc.rva = rva;
    return desc;
}

ModuleFnDesc entry_root(guest_ea ea, u32 rva) {
    ModuleFnDesc desc{};
    desc.ea = ea;
    desc.module_id = kModule;
    desc.root_kind = RootKind::Entry;
    desc.export_name = nullptr;
    desc.ordinal = 0;
    desc.has_ordinal = false;
    desc.owner = kOwner;
    desc.rva = rva;
    return desc;
}

abi::CodeRange body(guest_ea begin, u32 size,
                    ModuleId module = kModule) {
    abi::CodeRange range;
    range.begin = begin;
    range.end = begin + size;
    range.module = module;
    range.role = abi::RangeRole::NormalBody;
    return range;
}

void test_regset_semantics() {
    abi::RegSet set;
    CHECK(!set.contains(abi::Reg::EAX));
    CHECK(set.mask() == 0);
    set.add(abi::Reg::NONE);
    CHECK(set.mask() == 0);

    const abi::RegSet one = abi::RegSet::of(abi::Reg::EAX);
    CHECK(one.contains(abi::Reg::EAX));
    CHECK(!one.contains(abi::Reg::ECX));
    CHECK(!one.contains(abi::Reg::NONE));

    const abi::RegSet two = one.with(abi::Reg::EDX);
    CHECK(two.contains(abi::Reg::EAX));
    CHECK(two.contains(abi::Reg::EDX));
    CHECK(!one.contains(abi::Reg::EDX));  // with() does not mutate the source
    CHECK(two != one);
    CHECK(two == (abi::RegSet::of(abi::Reg::EDX).with(abi::Reg::EAX)));
}

void test_explicit_mapping() {
    const ModuleFnDesc desc = export_root(kEa0, kRva0);
    const abi::GuestAbi abi = zero_param_i32_abi();
    const abi::CodeRange range = body(kEa0, 0x10);

    abi::FunctionEntry entry;
    std::string error = "not cleared";
    CHECK(abi::make_function_entry(desc, abi, range, 21, 8, &entry, &error));
    CHECK(error.empty());

    // Identity/root fields copied from ModuleFnDesc; guest_fn32 mirrors ea.
    CHECK(entry.id == 21);
    CHECK(entry.ea == kEa0);
    CHECK(entry.module == kModule);
    CHECK(entry.rva == kRva0);
    CHECK(entry.guest_fn32 == entry.ea);
    CHECK(entry.kind == abi::FnKind::GuestFunction);
    CHECK(entry.exported);
    CHECK(entry.is_root);
    CHECK(entry.root_kind == RootKind::Export);
    CHECK(entry.root_owner == kOwner);
    CHECK(entry.export_name == desc.export_name);  // pointer preserved
    CHECK(entry.export_name != nullptr);
    CHECK(std::string(entry.export_name) == "probe_export");
    CHECK(entry.export_ordinal == desc.ordinal);
    CHECK(entry.has_export_ordinal == desc.has_ordinal);
    CHECK(entry.callable);

    CHECK(entry.ranges.size() == 1);
    if (!entry.ranges.empty()) {
        CHECK(entry.ranges[0] == range);
    }

    // Explicit ABI fields, including zero params, I32/EAX return, this_unused,
    // cleanup/ret_imm, and writes.
    CHECK(entry.abi_id == 8);
    CHECK(entry.abi.id == 8);
    CHECK(entry.this_unused);
    CHECK(entry.abi.this_unused);
    CHECK(entry.abi.params_count == 0);
    CHECK(entry.abi.params.empty());
    CHECK(entry.abi.ret.kind == abi::RetKind::I32);
    CHECK(entry.abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(entry.abi.ret.regs.contains(abi::Reg::EAX));
    CHECK(!entry.abi.ret.regs.contains(abi::Reg::EDX));
    CHECK(entry.abi.ret.width_bits == 32);
    CHECK(entry.abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(entry.abi.cleanup.ret_imm_bytes == 0);
    CHECK(entry.abi.cleanup.unique_ret);
    CHECK(entry.abi.cleanup.normal_ret_count == 1);
    CHECK(entry.abi.writes.contains(abi::Reg::EAX));
    CHECK(entry.abi.writes.contains(abi::Reg::EDX));
    CHECK(!entry.abi.writes.contains(abi::Reg::ECX));

    // Non-Export root: exported is derived from root_kind and the non-owning
    // name/ordinal fields stay as supplied (null/absent for an entry root).
    const ModuleFnDesc entry_desc = entry_root(kEa0 + 0x100, kRva0 + 0x100);
    abi::FunctionEntry entry_entry;
    CHECK(abi::make_function_entry(entry_desc, abi, body(entry_desc.ea, 0x10),
                                   22, 9, &entry_entry, &error));
    CHECK(!entry_entry.exported);
    CHECK(entry_entry.is_root);
    CHECK(entry_entry.root_kind == RootKind::Entry);
    CHECK(entry_entry.export_name == nullptr);
    CHECK(entry_entry.export_ordinal == 0);
    CHECK(!entry_entry.has_export_ordinal);

    // Pure helper rejects reserved ids and a null output pointer.
    abi::FunctionEntry untouched;
    untouched.id = 77;
    CHECK(!abi::make_function_entry(desc, abi, range, abi::kInvalidFnId, 8,
                                    &untouched, &error));
    CHECK(!error.empty());
    CHECK(untouched.id == 77);
    CHECK(!abi::make_function_entry(desc, abi, range, 21, abi::kUnknownAbi,
                                    &untouched, &error));
    CHECK(!error.empty());
    CHECK(!abi::make_function_entry(desc, abi, range, 21, 8, nullptr, &error));
    CHECK(!error.empty());

    // Param/cleanup data mapping (caller-explicit; no inference performed).
    const ModuleFnDesc param_desc = export_root(kEa0 + 0x200, kRva0 + 0x200);
    const abi::GuestAbi param_abi = one_param_i32_callee_cleanup_abi();
    abi::FunctionEntry param_entry;
    CHECK(abi::make_function_entry(param_desc, param_abi,
                                   body(param_desc.ea, 0x20), 23, 10,
                                   &param_entry, &error));
    CHECK(param_entry.abi.params_count == 1);
    CHECK(param_entry.abi.params.size() == 1);
    if (!param_entry.abi.params.empty()) {
        const abi::GuestParam& param = param_entry.abi.params[0];
        CHECK(param.index == 0);
        CHECK(param.cls == abi::AbiClass::I32);
        CHECK(param.size == 4);
        CHECK(param.loc.kind == abi::Location::Kind::Stack);
        CHECK(param.loc.stack_off == 0);
        CHECK(param.loc.size == 4);
        CHECK(!param.is_this);
        CHECK(param.name_hint != nullptr);
    }
    CHECK(param_entry.abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(param_entry.abi.cleanup.ret_imm_bytes == 4);
    CHECK(param_entry.abi.cleanup.unique_ret);
    CHECK(param_entry.abi.cleanup.normal_ret_count == 1);
    CHECK(!param_entry.this_unused);
}

void test_table_deterministic_allocation() {
    abi::FunctionTable table_a;
    abi::FunctionTable table_b;
    std::string error;

    const ModuleFnDesc desc1 = export_root(kEa0, kRva0);
    const abi::GuestAbi abi1 = zero_param_i32_abi();
    const abi::CodeRange range1 = body(kEa0, 0x10);

    CHECK(table_a.insert(desc1, abi1, range1, &error));
    CHECK(error.empty());
    CHECK(table_b.insert(desc1, abi1, range1, &error));
    CHECK(error.empty());
    CHECK(table_a.size() == 1);
    CHECK(table_b.size() == 1);
    CHECK(!table_a.empty());

    const abi::FunctionEntry* a1 = table_a.find_by_fn32(kEa0);
    const abi::FunctionEntry* a1_by_ea = table_a.find_by_ea(kEa0);
    const abi::FunctionEntry* b1 = table_b.find_by_fn32(kEa0);
    CHECK(a1 != nullptr);
    CHECK(a1 == a1_by_ea);
    CHECK(b1 != nullptr);
    CHECK(a1->id != abi::kInvalidFnId);
    CHECK(a1->abi_id != abi::kUnknownAbi);
    CHECK(a1->id == b1->id);        // same input sequence -> same FnId
    CHECK(a1->abi_id == b1->abi_id);  // same ABI shape -> same AbiId
    CHECK(a1->abi.id == a1->abi_id);
    const auto id1 = a1->id;
    const auto abi_id1 = a1->abi_id;

    // Same structural ABI, different EA: a new FnId, the same AbiId.
    const ModuleFnDesc desc2 = export_root(kEa0 + 0x100, kRva0 + 0x100);
    CHECK(table_a.insert(desc2, abi1, body(desc2.ea, 0x10), &error));
    CHECK(table_b.insert(desc2, abi1, body(desc2.ea, 0x10), &error));
    const abi::FunctionEntry* a2 = table_a.find_by_ea(desc2.ea);
    const abi::FunctionEntry* b2 = table_b.find_by_ea(desc2.ea);
    CHECK(a2 != nullptr);
    CHECK(b2 != nullptr);
    CHECK(a2->id != id1);
    CHECK(a2->id == b2->id);
    CHECK(a2->abi_id == abi_id1);
    CHECK(a2->abi_id == b2->abi_id);
    const auto id2 = a2->id;

    // Different explicit ABI shape: a new AbiId, deterministic across tables.
    const abi::GuestAbi abi2 = one_param_i32_callee_cleanup_abi();
    const ModuleFnDesc desc3 = export_root(kEa0 + 0x200, kRva0 + 0x200);
    CHECK(table_a.insert(desc3, abi2, body(desc3.ea, 0x20), &error));
    CHECK(table_b.insert(desc3, abi2, body(desc3.ea, 0x20), &error));
    const abi::FunctionEntry* a3 = table_a.find_by_fn32(desc3.ea);
    const abi::FunctionEntry* b3 = table_b.find_by_fn32(desc3.ea);
    CHECK(a3 != nullptr);
    CHECK(b3 != nullptr);
    CHECK(a3->abi_id != abi_id1);
    CHECK(a3->abi_id == b3->abi_id);
    CHECK(a3->id == b3->id);
    CHECK(a3->id != id2);
    CHECK(a3->abi_id != abi::kUnknownAbi);
    CHECK(a3->abi.id == a3->abi_id);
    CHECK(a3->abi.params.size() == 1);
    CHECK(a3->abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(a3->abi.cleanup.ret_imm_bytes == 4);

    // Exact misses return null; no nearest/range search in this slice.
    CHECK(table_a.find_by_fn32(kEa0 + 0x999) == nullptr);
    CHECK(table_a.find_by_ea(kEa0 + 0x999) == nullptr);

    // Entries are returned in insertion order.
    const std::span<const abi::FunctionEntry> entries = table_a.entries();
    CHECK(entries.size() == 3);
    if (entries.size() == 3) {
        CHECK(entries[0].ea == desc1.ea);
        CHECK(entries[1].ea == desc2.ea);
        CHECK(entries[2].ea == desc3.ea);
    }
}

void test_abi_identity_ignores_non_identity_metadata() {
    abi::FunctionTable table;
    std::string error;

    abi::GuestAbi abi_a = zero_param_i32_abi();
    abi_a.this_unused = false;
    abi_a.cleanup.owner = abi::CleanupOwner::Caller;
    abi_a.cleanup.ret_imm_bytes = 0;
    abi_a.writes = abi::RegSet::of(abi::Reg::EAX);

    const ModuleFnDesc desc1 = export_root(kEa0, kRva0);
    CHECK(table.insert(desc1, abi_a, body(desc1.ea, 0x10), &error));
    const abi::FunctionEntry* first = table.find_by_ea(desc1.ea);
    CHECK(first != nullptr);
    const auto first_id = first->id;
    const auto first_abi_id = first->abi_id;

    // Same signature shape; different this_unused/cleanup/writes metadata.
    // None of those enter the AbiKey, so the AbiId is shared.
    abi::GuestAbi abi_b = abi_a;
    abi_b.this_unused = true;
    abi_b.cleanup.owner = abi::CleanupOwner::Callee;
    abi_b.cleanup.ret_imm_bytes = 4;
    abi_b.writes = abi::RegSet::of(abi::Reg::EDX);
    const ModuleFnDesc desc2 = export_root(kEa0 + 0x100, kRva0 + 0x100);
    CHECK(table.insert(desc2, abi_b, body(desc2.ea, 0x10), &error));
    const abi::FunctionEntry* second = table.find_by_ea(desc2.ea);
    CHECK(second != nullptr);
    CHECK(second->abi_id == first_abi_id);
    CHECK(second->id != first_id);
    CHECK(second->this_unused);
    CHECK(second->abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(second->abi.cleanup.ret_imm_bytes == 4);
    CHECK(second->abi.writes.contains(abi::Reg::EDX));

    // Diagnostic name_hint text is also not part of ABI identity.
    abi::GuestAbi named_a = one_param_i32_callee_cleanup_abi();
    named_a.params[0].name_hint = "first_name";
    abi::GuestAbi named_b = named_a;
    named_b.params[0].name_hint = "second_name";
    const ModuleFnDesc desc3 = export_root(kEa0 + 0x200, kRva0 + 0x200);
    const ModuleFnDesc desc4 = export_root(kEa0 + 0x300, kRva0 + 0x300);
    CHECK(table.insert(desc3, named_a, body(desc3.ea, 0x10), &error));
    CHECK(table.insert(desc4, named_b, body(desc4.ea, 0x10), &error));
    const abi::FunctionEntry* e3 = table.find_by_ea(desc3.ea);
    const abi::FunctionEntry* e4 = table.find_by_ea(desc4.ea);
    CHECK(e3 != nullptr);
    CHECK(e4 != nullptr);
    CHECK(e3->abi_id == e4->abi_id);
    CHECK(e3->abi_id != first_abi_id);
}

void test_duplicate_and_failure_no_pollution() {
    abi::FunctionTable table;
    std::string error;

    const ModuleFnDesc desc1 = export_root(kEa0, kRva0);
    const abi::GuestAbi abi_a = zero_param_i32_abi();
    const abi::CodeRange range1 = body(kEa0, 0x10);
    CHECK(table.insert(desc1, abi_a, range1, &error));
    const abi::FunctionEntry* first = table.find_by_ea(kEa0);
    CHECK(first != nullptr);
    const auto first_id = first->id;
    const auto first_abi = first->abi_id;

    // Duplicate guest_fn32/EA (they coincide for guest-mirror entries in this
    // slice), with a new ABI shape that must NOT be interned.
    const abi::GuestAbi abi_b = one_param_i32_callee_cleanup_abi();
    CHECK(!table.insert(desc1, abi_b, range1, &error));
    CHECK(!error.empty());
    CHECK(table.size() == 1);
    const abi::FunctionEntry* after = table.find_by_ea(kEa0);
    CHECK(after == first);
    CHECK(after->id == first_id);
    CHECK(after->abi_id == first_abi);
    CHECK(table.find_by_fn32(kEa0) == first);
    CHECK(table.find_by_ea(kEa0 + 1) == nullptr);

    // A later successful insert of the same abi_b must allocate exactly the
    // ids a fresh table would: the failed insert consumed no FnId/AbiId.
    const ModuleFnDesc desc2 = export_root(kEa0 + 0x100, kRva0 + 0x100);
    CHECK(table.insert(desc2, abi_b, body(desc2.ea, 0x10), &error));
    const abi::FunctionEntry* second = table.find_by_ea(desc2.ea);
    CHECK(second != nullptr);
    CHECK(second->id != first_id);
    CHECK(second->abi_id != first_abi);

    abi::FunctionTable fresh;
    CHECK(fresh.insert(desc1, abi_a, range1, &error));
    CHECK(fresh.insert(desc2, abi_b, body(desc2.ea, 0x10), &error));
    const abi::FunctionEntry* fresh_first = fresh.find_by_ea(kEa0);
    const abi::FunctionEntry* fresh_second = fresh.find_by_ea(desc2.ea);
    CHECK(fresh_first != nullptr);
    CHECK(fresh_second != nullptr);
    CHECK(fresh_first->id == first_id);
    CHECK(fresh_first->abi_id == first_abi);
    CHECK(fresh_second->id == second->id);
    CHECK(fresh_second->abi_id == second->abi_id);

    // Duplicate EA across modules is also rejected and does not pollute.
    ModuleFnDesc other_module = desc1;
    other_module.module_id = kOtherModule;
    CHECK(!table.insert(other_module, abi_a,
                        body(kEa0, 0x10, kOtherModule), &error));
    CHECK(!error.empty());
    CHECK(table.size() == 2);
    const abi::FunctionEntry* original_again = table.find_by_ea(kEa0);
    CHECK(original_again != nullptr);
    CHECK(original_again->id == first_id);
    CHECK(original_again->abi_id == first_abi);
    CHECK(table.find_by_fn32(kEa0) == original_again);

    // Invalid input failures also leave the table unchanged.
    CHECK(!table.insert(desc2, abi_a, abi::CodeRange{kEa0 + 0x100, kEa0 + 0x100,
                                                      kModule,
                                                      abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    CHECK(table.size() == 2);
    CHECK(table.find_by_ea(desc2.ea) == second);
}

void test_range_and_abi_validation() {
    abi::FunctionTable table;
    std::string error;

    const ModuleFnDesc desc = export_root(kEa0, kRva0);
    const abi::GuestAbi abi = zero_param_i32_abi();
    const abi::CodeRange valid_range = body(kEa0, 0x10);

    // Empty range list.
    CHECK(!table.insert(desc, abi, std::span<const abi::CodeRange>(), &error));
    CHECK(!error.empty());
    // Empty (zero-length) / inverted ranges.
    CHECK(!table.insert(desc, abi,
                        abi::CodeRange{kEa0, kEa0, kModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    CHECK(!table.insert(desc, abi,
                        abi::CodeRange{kEa0 + 0x10, kEa0, kModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    // Range module mismatch.
    CHECK(!table.insert(desc, abi,
                        abi::CodeRange{kEa0, kEa0 + 0x10, kOtherModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    // The normal body must start at the entry EA (not merely contain it
    // anywhere, and not start before it).
    CHECK(!table.insert(desc, abi,
                        abi::CodeRange{kEa0 - 4, kEa0 + 0x10, kModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    CHECK(!table.insert(desc, abi,
                        abi::CodeRange{kEa0 + 4, kEa0 + 0x10, kModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    // Root EA 0 is the reserved null guest_fn32.
    ModuleFnDesc zero_desc = desc;
    zero_desc.ea = 0;
    CHECK(!table.insert(zero_desc, abi,
                        abi::CodeRange{0, 4, kModule,
                                       abi::RangeRole::NormalBody},
                        &error));
    CHECK(!error.empty());
    // ABI structural consistency.
    abi::GuestAbi bad_count = abi;
    bad_count.params_count = 1;
    CHECK(!table.insert(desc, bad_count, valid_range, &error));
    CHECK(!error.empty());
    abi::GuestAbi bad_index = one_param_i32_callee_cleanup_abi();
    bad_index.params[0].index = 1;
    CHECK(!table.insert(desc, bad_index, valid_range, &error));
    CHECK(!error.empty());

    CHECK(table.empty());
    CHECK(table.size() == 0);
    CHECK(table.entries().empty());
    CHECK(table.find_by_ea(kEa0) == nullptr);
    CHECK(table.find_by_fn32(kEa0) == nullptr);

    // Failed attempts consumed no ids: the first successful insert matches a
    // fresh table.
    CHECK(table.insert(desc, abi, valid_range, &error));
    CHECK(error.empty());
    CHECK(table.size() == 1);
    abi::FunctionTable fresh;
    CHECK(fresh.insert(desc, abi, valid_range, &error));
    const abi::FunctionEntry* entry = table.find_by_ea(kEa0);
    const abi::FunctionEntry* fresh_entry = fresh.find_by_ea(kEa0);
    CHECK(entry != nullptr);
    CHECK(fresh_entry != nullptr);
    CHECK(entry->id == fresh_entry->id);
    CHECK(entry->abi_id == fresh_entry->abi_id);
}

void test_table_owns_export_name() {
    abi::FunctionTable table;
    std::string error;

    // The source buffer is destroyed before the stored entry is inspected.
    {
        std::string source = "owned_name_probe";
        ModuleFnDesc desc = export_root(kEa0, kRva0);
        desc.export_name = source.c_str();  // valid only for the insert call
        CHECK(table.insert(desc, zero_param_i32_abi(), body(desc.ea, 0x10),
                           &error));
        source.assign("source_mutated");  // source changes again before scope exit
    }

    const abi::FunctionEntry* entry = table.find_by_ea(kEa0);
    CHECK(entry != nullptr);
    CHECK(entry->export_name != nullptr);
    if (entry->export_name != nullptr) {
        CHECK(std::string(entry->export_name) == "owned_name_probe");
    }

    // A later insert must not disturb the earlier stored name (stable table
    // storage), and each insert copies its own name.
    const ModuleFnDesc desc2 = export_root(kEa0 + 0x100, kRva0 + 0x100);
    CHECK(table.insert(desc2, zero_param_i32_abi(), body(desc2.ea, 0x10),
                       &error));
    const abi::FunctionEntry* first_again = table.find_by_ea(kEa0);
    CHECK(first_again != nullptr);
    if (first_again != nullptr && first_again->export_name != nullptr) {
        CHECK(std::string(first_again->export_name) == "owned_name_probe");
    }
    const abi::FunctionEntry* second = table.find_by_ea(desc2.ea);
    CHECK(second != nullptr);
    if (second != nullptr && second->export_name != nullptr) {
        CHECK(std::string(second->export_name) == "probe_export");
    }

    // A null descriptor name stays null; the table does not invent a name.
    const ModuleFnDesc no_name = entry_root(kEa0 + 0x200, kRva0 + 0x200);
    CHECK(table.insert(no_name, zero_param_i32_abi(), body(no_name.ea, 0x10),
                       &error));
    const abi::FunctionEntry* third = table.find_by_ea(no_name.ea);
    CHECK(third != nullptr);
    if (third != nullptr) {
        CHECK(third->export_name == nullptr);
    }
}

void test_abikey_included_fields_and_first_ids() {
    abi::FunctionTable table;
    std::string error;

    const ModuleFnDesc base_desc = export_root(kEa0, kRva0);
    const abi::GuestAbi base_abi = zero_param_i32_abi();
    CHECK(table.insert(base_desc, base_abi, body(base_desc.ea, 0x10), &error));
    const abi::FunctionEntry* base = table.find_by_ea(base_desc.ea);
    CHECK(base != nullptr);
    // The first allocated FnId and AbiId are both 1 (0 is reserved).
    CHECK(base->id == 1);
    CHECK(base->abi_id == 1);
    CHECK(abi::kInvalidFnId == 0);
    CHECK(abi::kUnknownAbi == 0);
    const FnId base_fn_id = base->id;
    const AbiId base_abi_id = base->abi_id;

    auto insert_id = [&](guest_ea ea, const abi::GuestAbi& abi) -> AbiId {
        const ModuleFnDesc desc = export_root(ea, ea - kEa0 + kRva0);
        CHECK(table.insert(desc, abi, body(ea, 0x10), &error));
        const abi::FunctionEntry* entry = table.find_by_ea(ea);
        CHECK(entry != nullptr);
        return entry != nullptr ? entry->abi_id : abi::kUnknownAbi;
    };

    // Each included field alone changes the AbiId.
    abi::GuestAbi area = base_abi;
    area.arg_area_mode = abi::ArgAreaMode::InMemory;
    CHECK(insert_id(kEa0 + 0x100, area) != base_abi_id);

    abi::GuestAbi ret_kind = base_abi;
    ret_kind.ret.kind = abi::RetKind::Void;
    CHECK(insert_id(kEa0 + 0x110, ret_kind) != base_abi_id);

    abi::GuestAbi ret_regs = base_abi;
    ret_regs.ret.regs = abi::RegSet::of(abi::Reg::EDX);
    CHECK(insert_id(kEa0 + 0x120, ret_regs) != base_abi_id);

    abi::GuestAbi ret_cls = base_abi;
    ret_cls.ret.value_cls = abi::AbiClass::I64;
    CHECK(insert_id(kEa0 + 0x130, ret_cls) != base_abi_id);

    // ret.width_bits is NOT part of the design ret key, so it must share.
    abi::GuestAbi ret_width = base_abi;
    ret_width.ret.width_bits = 16;
    CHECK(insert_id(kEa0 + 0x140, ret_width) == base_abi_id);

    // is_this participates.
    const abi::GuestAbi reg_param = one_register_param_abi(abi::Reg::ECX);
    const AbiId reg_param_id = insert_id(kEa0 + 0x200, reg_param);
    CHECK(reg_param_id != base_abi_id);
    abi::GuestAbi this_param = reg_param;
    this_param.params[0].is_this = true;
    CHECK(insert_id(kEa0 + 0x210, this_param) != reg_param_id);

    // Location participates: only the register changes.
    const abi::GuestAbi reg_other = one_register_param_abi(abi::Reg::EDX);
    CHECK(insert_id(kEa0 + 0x220, reg_other) != reg_param_id);

    // Conservative full-Location equality: size and RegPair/reg_hi differences
    // also produce a different AbiId (documented extension of design's key).
    abi::GuestAbi loc_size = reg_param;
    loc_size.params[0].loc.size = 8;
    CHECK(insert_id(kEa0 + 0x230, loc_size) != reg_param_id);
    abi::GuestAbi loc_pair = reg_param;
    loc_pair.params[0].loc.kind = abi::Location::Kind::RegPair;
    loc_pair.params[0].loc.reg_hi = abi::Reg::EDX;
    CHECK(insert_id(kEa0 + 0x240, loc_pair) != reg_param_id);

    // Same shape shares the AbiId; FnId still advances.
    CHECK(insert_id(kEa0 + 0x150, base_abi) == base_abi_id);
    const abi::FunctionEntry* same_entry = table.find_by_ea(kEa0 + 0x150);
    CHECK(same_entry != nullptr);
    if (same_entry != nullptr) {
        CHECK(same_entry->id != base_fn_id);
        CHECK(same_entry->id > base_fn_id);
    }
}

void test_thiscall_vs_stdcall_abi_identity() {
    abi::FunctionTable table;
    std::string error;

    const ModuleFnDesc stdcall_desc = export_root(kEa0, kRva0);
    const abi::GuestAbi stdcall_abi = two_stack_stdcall_abi();
    CHECK(table.insert(stdcall_desc, stdcall_abi, body(stdcall_desc.ea, 0x10),
                       &error));
    CHECK(error.empty());
    const abi::FunctionEntry* stdcall_entry =
        table.find_by_ea(stdcall_desc.ea);
    CHECK(stdcall_entry != nullptr);
    const auto stdcall_abi_id =
        stdcall_entry != nullptr ? stdcall_entry->abi_id : abi::kUnknownAbi;
    CHECK(stdcall_abi_id != abi::kUnknownAbi);
    if (stdcall_entry != nullptr) {
        CHECK(stdcall_entry->abi.params_count == 2);
        CHECK(stdcall_entry->abi.params.size() == 2);
        CHECK(!stdcall_entry->abi.params[0].is_this);
    }

    const ModuleFnDesc this_desc = export_root(kEa0 + 0x100, kRva0 + 0x100);
    const abi::GuestAbi this_abi = two_stack_thiscall_abi();
    CHECK(table.insert(this_desc, this_abi, body(this_desc.ea, 0x10), &error));
    CHECK(error.empty());
    const abi::FunctionEntry* this_entry = table.find_by_ea(this_desc.ea);
    CHECK(this_entry != nullptr);
    const auto this_abi_id =
        this_entry != nullptr ? this_entry->abi_id : abi::kUnknownAbi;
    const auto this_fn_id =
        this_entry != nullptr ? this_entry->id : abi::kInvalidFnId;
    if (this_entry != nullptr) {
        // Same two I32 stack params, but the this param (is_this + Register
        // ECX, params_count=3) is in the AbiKey, so the AbiId must differ from
        // the 2-stack stdcall shape.
        CHECK(this_abi_id != abi::kUnknownAbi);
        CHECK(this_abi_id != stdcall_abi_id);
        CHECK(this_entry->abi.params_count == 3);
        CHECK(this_entry->abi.params.size() == 3);
        CHECK(this_entry->abi.params[0].is_this);
        CHECK(this_entry->abi.params[0].loc.kind ==
              abi::Location::Kind::Reg);
        CHECK(this_entry->abi.params[0].loc.reg == abi::Reg::ECX);
        CHECK(this_entry->abi.params[1].index == 1);
        CHECK(!this_entry->abi.params[1].is_this);
        CHECK(this_entry->abi.params[1].loc.stack_off == 0);
        CHECK(this_entry->abi.params[2].index == 2);
        CHECK(this_entry->abi.params[2].loc.stack_off == 4);
        CHECK(!this_entry->abi.this_unused);
        CHECK(this_entry->abi.this_loc.reg == abi::Reg::ECX);
    }

    // The same thiscall shape at another EA shares its AbiId.
    const ModuleFnDesc this_desc2 = export_root(kEa0 + 0x200, kRva0 + 0x200);
    CHECK(table.insert(this_desc2, this_abi, body(this_desc2.ea, 0x10),
                       &error));
    CHECK(error.empty());
    const abi::FunctionEntry* this_entry2 = table.find_by_ea(this_desc2.ea);
    CHECK(this_entry2 != nullptr);
    if (this_entry2 != nullptr) {
        CHECK(this_entry2->abi_id == this_abi_id);
        CHECK(this_entry2->id != this_fn_id);
    }
}

void test_single_ecx_equivalence_vs_two_stack() {
    // Probe-only single Register ECX parameter equivalence class: a
    // single-argument fastcall and a zero-stack thiscall have the same ABI.
    // The canonical shape uses is_this=false and this_unused=false (the target
    // reads ECX); this_loc is informational metadata and not in AbiKey.
    abi::FunctionTable table;
    std::string error;

    abi::GuestAbi unified = one_register_param_abi(abi::Reg::ECX);
    CHECK(!unified.this_unused);
    CHECK(!unified.params[0].is_this);
    const ModuleFnDesc d0 = entry_root(kEa0, kRva0);
    CHECK(table.insert(d0, unified, body(d0.ea, 0x10), &error));
    CHECK(error.empty());
    const abi::FunctionEntry* e0 = table.find_by_ea(d0.ea);
    CHECK(e0 != nullptr);
    const auto unified_id = e0 != nullptr ? e0->abi_id : abi::kUnknownAbi;
    CHECK(unified_id != abi::kUnknownAbi);

    // 0-stack thiscall-equivalent metadata: same single-ECX params
    // (is_this=false), this_unused=false, informational this_loc Register ECX.
    // It must share the unified AbiId (allowed same under the user ruling).
    abi::GuestAbi equiv = unified;
    equiv.this_loc.kind = abi::Location::Kind::Reg;
    equiv.this_loc.reg = abi::Reg::ECX;
    equiv.this_loc.reg_hi = abi::Reg::NONE;
    equiv.this_loc.reg_width = 32;
    equiv.this_loc.stack_off = 0;
    equiv.this_loc.size = 4;
    equiv.this_unused = false;
    const ModuleFnDesc d1 = entry_root(kEa0 + 0x100, kRva0 + 0x100);
    CHECK(table.insert(d1, equiv, body(d1.ea, 0x10), &error));
    CHECK(error.empty());
    const abi::FunctionEntry* e1 = table.find_by_ea(d1.ea);
    CHECK(e1 != nullptr);
    if (e1 != nullptr) {
        CHECK(e1->abi_id == unified_id);
        CHECK(!e1->abi.params[0].is_this);
        CHECK(!e1->abi.this_unused);
    }

    // 2-stack thiscall (0x4D49E0-like): ECX this + 2 I32 stack params.
    // Must differ from the unified single-ECX shape.
    abi::GuestAbi this2 = two_stack_thiscall_abi();
    const ModuleFnDesc d2 = entry_root(kEa0 + 0x200, kRva0 + 0x200);
    CHECK(table.insert(d2, this2, body(d2.ea, 0x10), &error));
    CHECK(error.empty());
    const abi::FunctionEntry* e2 = table.find_by_ea(d2.ea);
    CHECK(e2 != nullptr);
    const auto this2_id = e2 != nullptr ? e2->abi_id : abi::kUnknownAbi;
    if (e2 != nullptr) {
        CHECK(this2_id != abi::kUnknownAbi);
        CHECK(this2_id != unified_id);
        CHECK(e2->abi.params_count == 3);
        CHECK(e2->abi.params[0].is_this);
        CHECK(e2->abi.params[0].loc.kind == abi::Location::Kind::Reg);
        CHECK(e2->abi.params[0].loc.reg == abi::Reg::ECX);
    }

    // 2-stack stdcall (0x4D1820-like): two I32 stack params. Must differ from
    // both the unified single-ECX shape and the 2-stack thiscall shape.
    abi::GuestAbi std2 = two_stack_stdcall_abi();
    const ModuleFnDesc d3 = entry_root(kEa0 + 0x300, kRva0 + 0x300);
    CHECK(table.insert(d3, std2, body(d3.ea, 0x10), &error));
    CHECK(error.empty());
    const abi::FunctionEntry* e3 = table.find_by_ea(d3.ea);
    CHECK(e3 != nullptr);
    if (e3 != nullptr) {
        CHECK(e3->abi_id != abi::kUnknownAbi);
        CHECK(e3->abi_id != unified_id);
        CHECK(e3->abi_id != this2_id);
        CHECK(e3->abi.params_count == 2);
        CHECK(!e3->abi.params[0].is_this);
        CHECK(e3->abi.params[0].loc.kind == abi::Location::Kind::Stack);
    }
}

// Pure GuestAbi -> HostSignature lowering: all existing host signatures,
// base-first, this/stack mapping, I64/FP returns, and cleanup/ret_imm
// invariance. No 03 facts, body bytes, EA, or ABI name is involved.
void test_abi_lowering_host_signatures() {
    const abi::HostAbiContract contract;
    abi::HostSignature sig;
    abi::AbiLoweringError error;

    // Zero-parameter I32 cdecl (V1): base only, mutable host base first.
    {
        const abi::GuestAbi abi0 = zero_param_i32_abi();
        CHECK(abi::lower_guest_abi(abi0, contract, &sig, &error));
        CHECK(sig.ret == abi::HostValueType::U32);
        CHECK(sig.params.size() == 1);
        if (sig.params.size() == 1) {
            const abi::HostParam& p = sig.params[0];
            CHECK(p.type == abi::HostValueType::Ptr);
            CHECK(p.name == "base");
            CHECK(p.origin == abi::HostParam::Origin::Base);
            CHECK(p.guest_param_index == 0);
        }
        CHECK(abi::host_signature_text("f", sig) ==
              "u32 f(std::uint8_t* base)");
    }

    // One I32 stack parameter: Callee/ret_imm 4 and Caller/0 lower to the
    // same host signature (cleanup is ABI metadata, not a host parameter).
    {
        const abi::GuestAbi callee = one_param_i32_callee_cleanup_abi();
        CHECK(callee.cleanup.owner == abi::CleanupOwner::Callee);
        CHECK(callee.cleanup.ret_imm_bytes == 4);
        CHECK(abi::lower_guest_abi(callee, contract, &sig, &error));
        const std::string callee_text = abi::host_signature_text("f", sig);
        CHECK(callee_text == "u32 f(std::uint8_t* base, u32 a0)");
        CHECK(sig.params.size() == 2);
        if (sig.params.size() == 2) {
            CHECK(sig.params[1].type == abi::HostValueType::U32);
            CHECK(sig.params[1].name == "a0");
            CHECK(sig.params[1].origin == abi::HostParam::Origin::Param);
            CHECK(sig.params[1].guest_param_index == 0);
        }
        abi::GuestAbi caller = callee;
        caller.cleanup.owner = abi::CleanupOwner::Caller;
        caller.cleanup.ret_imm_bytes = 0;
        abi::HostSignature caller_sig;
        CHECK(abi::lower_guest_abi(caller, contract, &caller_sig, &error));
        CHECK(abi::host_signature_text("f", caller_sig) == callee_text);
    }

    // Two I32 stack parameters (stdcall Callee/ret_imm 8 and V2/V3 cdecl).
    {
        const abi::GuestAbi abi2 = two_stack_stdcall_abi();
        CHECK(abi::lower_guest_abi(abi2, contract, &sig, &error));
        CHECK(sig.params.size() == 3);
        CHECK(abi::host_signature_text("f", sig) ==
              "u32 f(std::uint8_t* base, u32 a0, u32 a1)");
        if (sig.params.size() == 3) {
            CHECK(sig.params[1].name == "a0");
            CHECK(sig.params[1].guest_param_index == 0);
            CHECK(sig.params[2].name == "a1");
            CHECK(sig.params[2].guest_param_index == 1);
        }
    }

    // Three I32 stack parameters (V3 CFG cdecl): all follow the base in guest
    // canonical order.
    {
        abi::GuestAbi abi3 = two_stack_stdcall_abi();
        abi3.cleanup.owner = abi::CleanupOwner::Caller;
        abi3.cleanup.ret_imm_bytes = 0;
        abi3.params_count = 3;
        abi::GuestParam third;
        third.index = 2;
        third.cls = abi::AbiClass::I32;
        third.size = 4;
        third.loc.kind = abi::Location::Kind::Stack;
        third.loc.stack_off = 8;
        third.loc.size = 4;
        third.is_this = false;
        abi3.params.push_back(third);
        CHECK(abi::lower_guest_abi(abi3, contract, &sig, &error));
        CHECK(sig.params.size() == 4);
        CHECK(abi::host_signature_text("f", sig) ==
              "u32 f(std::uint8_t* base, u32 a0, u32 a1, u32 a2)");
        if (sig.params.size() == 4) {
            CHECK(sig.params[1].name == "a0");
            CHECK(sig.params[1].guest_param_index == 0);
            CHECK(sig.params[2].name == "a1");
            CHECK(sig.params[2].guest_param_index == 1);
            CHECK(sig.params[3].name == "a2");
            CHECK(sig.params[3].guest_param_index == 2);
        }
    }

    // thiscall: ECX this comes from params[0] (is_this=true); the guest stack
    // params follow, named a0/a1 (not a1/a2).
    {
        const abi::GuestAbi abi3 = two_stack_thiscall_abi();
        CHECK(abi::lower_guest_abi(abi3, contract, &sig, &error));
        CHECK(sig.params.size() == 4);
        CHECK(abi::host_signature_text("f", sig) ==
              "u32 f(std::uint8_t* base, u32 this_ptr, u32 a0, u32 a1)");
        if (sig.params.size() == 4) {
            CHECK(sig.params[1].origin == abi::HostParam::Origin::This);
            CHECK(sig.params[1].name == "this_ptr");
            CHECK(sig.params[1].guest_param_index == 0);
            CHECK(sig.params[2].origin == abi::HostParam::Origin::Param);
            CHECK(sig.params[2].name == "a0");
            CHECK(sig.params[2].guest_param_index == 1);
            CHECK(sig.params[3].name == "a1");
            CHECK(sig.params[3].guest_param_index == 2);
        }
    }

    // single-ECX: the register ECX parameter is a normal host param (a0), and
    // informational this_loc metadata never adds this_ptr.
    {
        abi::GuestAbi abi4 = one_register_param_abi(abi::Reg::ECX);
        CHECK(abi::lower_guest_abi(abi4, contract, &sig, &error));
        CHECK(sig.params.size() == 2);
        CHECK(abi::host_signature_text("f", sig) ==
              "u32 f(std::uint8_t* base, u32 a0)");
        if (sig.params.size() == 2) {
            CHECK(sig.params[1].origin == abi::HostParam::Origin::Param);
            CHECK(sig.params[1].name == "a0");
            CHECK(sig.params[1].guest_param_index == 0);
        }
        abi4.this_loc.kind = abi::Location::Kind::Reg;
        abi4.this_loc.reg = abi::Reg::ECX;
        abi4.this_loc.reg_hi = abi::Reg::NONE;
        abi4.this_loc.reg_width = 32;
        abi4.this_loc.stack_off = 0;
        abi4.this_loc.size = 4;
        abi::HostSignature metadata_sig;
        CHECK(abi::lower_guest_abi(abi4, contract, &metadata_sig, &error));
        CHECK(abi::host_signature_text("f", metadata_sig) ==
              "u32 f(std::uint8_t* base, u32 a0)");
        CHECK(metadata_sig.params.size() == 2);
        if (metadata_sig.params.size() == 2) {
            CHECK(metadata_sig.params[1].origin ==
                  abi::HostParam::Origin::Param);
        }
    }

    // I64 return EDX:EAX -> host u64; F64 ST0 return -> host double.
    {
        abi::GuestAbi i64 = one_param_i32_callee_cleanup_abi();
        i64.ret.kind = abi::RetKind::I64;
        i64.ret.value_cls = abi::AbiClass::I64;
        i64.ret.regs = abi::RegSet::of(abi::Reg::EDX).with(abi::Reg::EAX);
        i64.ret.width_bits = 64;
        CHECK(abi::lower_guest_abi(i64, contract, &sig, &error));
        CHECK(sig.ret == abi::HostValueType::U64);
        CHECK(abi::host_signature_text("f", sig) ==
              "u64 f(std::uint8_t* base, u32 a0)");

        abi::GuestAbi f64 = one_param_i32_callee_cleanup_abi();
        f64.ret.kind = abi::RetKind::F64;
        f64.ret.value_cls = abi::AbiClass::F64;
        f64.ret.regs = abi::RegSet::of(abi::Reg::ST0);
        f64.ret.width_bits = 64;
        CHECK(abi::lower_guest_abi(f64, contract, &sig, &error));
        CHECK(sig.ret == abi::HostValueType::F64);
        CHECK(abi::host_signature_text("f", sig) ==
              "double f(std::uint8_t* base, u32 a0)");
    }

    // Unrepresentable shapes fail explicitly and leave *out untouched; there
    // is no ABI-name or EA-based fallback.
    {
        abi::HostSignature untouched;
        untouched.ret = abi::HostValueType::F32;
        untouched.params.push_back(abi::HostParam{});
        abi::GuestAbi bad_location = one_param_i32_callee_cleanup_abi();
        bad_location.params[0].loc.kind = abi::Location::Kind::SretPtr;
        CHECK(!abi::lower_guest_abi(bad_location, contract, &untouched,
                                    &error));
        CHECK(untouched.ret == abi::HostValueType::F32);
        CHECK(untouched.params.size() == 1);
        CHECK(!error.code.empty());

        abi::GuestAbi in_memory = zero_param_i32_abi();
        in_memory.arg_area_mode = abi::ArgAreaMode::InMemory;
        abi::HostSignature in_memory_sig;
        CHECK(!abi::lower_guest_abi(in_memory, contract, &in_memory_sig,
                                    &error));

        abi::GuestAbi bad_count = zero_param_i32_abi();
        bad_count.params_count = 1;
        abi::HostSignature bad_count_sig;
        CHECK(!abi::lower_guest_abi(bad_count, contract, &bad_count_sig,
                                    &error));

        abi::GuestAbi bad_ret = zero_param_i32_abi();
        bad_ret.ret.kind = abi::RetKind::Sret;
        abi::HostSignature bad_ret_sig;
        CHECK(!abi::lower_guest_abi(bad_ret, contract, &bad_ret_sig, &error));
    }
}


}  // namespace

int main() {
    test_regset_semantics();
    test_explicit_mapping();
    test_table_owns_export_name();
    test_abikey_included_fields_and_first_ids();
    test_table_deterministic_allocation();
    test_abi_identity_ignores_non_identity_metadata();
    test_duplicate_and_failure_no_pollution();
    test_range_and_abi_validation();
    test_thiscall_vs_stdcall_abi_identity();
    test_single_ecx_equivalence_vs_two_stack();
    test_abi_lowering_host_signatures();

    if (g_failures == 0) {
        std::printf("age-engine-abi-table: PASS (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("age-engine-abi-table: FAIL (%d failed of %d checks)\n",
                g_failures, g_checks);
    return 1;
}
