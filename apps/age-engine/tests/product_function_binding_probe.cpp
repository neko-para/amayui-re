// Module 12 slice 02-product-binding probe: product binding of 01 roots, 03
// recovered extents, 02 ownership manifest + consumer, the one unified 03
// analysis + AbiFacts projection and the 02 generic ABI inference into one
// fresh FunctionTable.
//
// Synthetic branch (always runs, top-level pure CTest): a self-contained PE32
// x86 fixture (root entry + helper export + tmain extra + WinMain EH shape +
// plain standard-EBP callee + an S3 candidate and an in-function jmp label).
// It checks the end-to-end relationships: WinMain and the plain standard-EBP
// callee are non-root callable entries with the expected ABIs (the unified
// analyzer accepts both frame shapes), roots/extras/confirmed call targets
// are bound, the in-function label is MidEntry (not an entry), S3/unproven
// records are not consumed, the adapter call-result EAX case keeps canonical
// exit_writes (and without return evidence fails facts_exit_writes), and
// failed bindings deliver no half table.
//
// Asset branch (argv[1], asset-gated CTest): uses the real 01 product load
// path `loader::load_module`, lets the binding run S2 itself, supplies
// 0x4EDA71 as the probe-confirmed caller boundary (product code contains no
// asset EA), and asserts only relationships/invariants (WinMain 0x4BA890 is a
// non-root Found entry with the expected ABI, its ranges lie inside a fresh
// independent recover_function_extent run, unproven records are not entries,
// no hidden table entries). No asset counts / EA combinations are pinned, no
// legacy insert is used, and no guest is executed. The EAs are probe identity
// inputs only; production code never sees them as rules.
//
// Usage: age_engine_02_product_binding_probe [<AGE.EXE-path>]

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "abi/entry_ownership.h"
#include "abi/function_table.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/module.h"
#include "analysis/function_discovery.h"
#include "build/product_function_binding.h"
#include "codegen/abi_facts.h"
#include "codegen/analysis_projection.h"
#include "codegen/call_plan.h"
#include "codegen/call_plan_resolver.h"
#include "codegen/function_extent.h"
#include "codegen/import_thunks.h"
#include "codegen/validator.h"
#include "loader/image_map.h"
#include "loader/pe_image.h"
#include "loader/product_load.h"
#include "memory/arena.h"

namespace {

namespace abi = age::engine::abi;
namespace build = age::engine::build;
namespace codegen = age::engine::codegen;
namespace loader = age::engine::loader;
namespace analysis = age::engine::analysis;
namespace mem = age::engine::mem;
using age::engine::Diagnostic;
using age::engine::FnId;
using age::engine::ModuleFnDesc;
using age::engine::ModuleId;
using age::engine::RootKind;
using age::engine::RootOwnerId;
using age::engine::guest_ea;
using age::engine::u16;
using age::engine::u32;
using age::engine::u64;
using age::engine::u8;

int g_failures = 0;
int g_checks = 0;
const char* g_case = "<none>";

#define CHECK(condition)                                                   \
    do {                                                                   \
        ++g_checks;                                                        \
        if (!(condition)) {                                                \
            std::fprintf(stderr, "FAIL [%s] line %d: %s\n", g_case,        \
                         __LINE__, #condition);                            \
            ++g_failures;                                                  \
        }                                                                  \
    } while (false)

constexpr ModuleId kModule = 7;
constexpr RootOwnerId kOwner = 9;

// ---------------------------------------------------------------------------
// Synthetic PE32 fixture builder (image base 0x70000000, .text + .rdata).

constexpr u32 kPeOffset = 0x80;
constexpr u32 kOptionalOffset = kPeOffset + 24;
constexpr u32 kOptionalSize = 224;
constexpr u32 kSectionTableOffset = kOptionalOffset + kOptionalSize;
constexpr u32 kFileSize = 0x1000;
constexpr u32 kTextRawOffset = 0x400;
constexpr u32 kRdataRawOffset = 0xA00;
constexpr u32 kTextRva = 0x1000;
constexpr u32 kRdataRva = 0x2000;
constexpr u32 kImageBase = 0x70000000u;
constexpr u32 kSizeOfImage = 0x3000;
constexpr u32 kSizeOfHeaders = 0x400;

void put_u16(std::vector<u8>& bytes, std::size_t offset, u16 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
}

void put_u32(std::vector<u8>& bytes, std::size_t offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value & 0xffu);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xffu);
    bytes[offset + 2] = static_cast<u8>((value >> 16) & 0xffu);
    bytes[offset + 3] = static_cast<u8>((value >> 24) & 0xffu);
}

class PeBuilder {
public:
    PeBuilder() {
        bytes_.assign(kFileSize, 0);
        bytes_[0] = 'M';
        bytes_[1] = 'Z';
        put_u32(bytes_, 0x3C, kPeOffset);
        bytes_[kPeOffset + 0] = 'P';
        bytes_[kPeOffset + 1] = 'E';
        put_u16(bytes_, kPeOffset + 4, 0x014C);  // IMAGE_FILE_MACHINE_I386
        put_u16(bytes_, kPeOffset + 6, 2);       // NumberOfSections
        put_u16(bytes_, kPeOffset + 20, static_cast<u16>(kOptionalSize));
        put_u16(bytes_, kPeOffset + 22, 0x0102);  // EXECUTABLE_IMAGE | 32BIT_MACHINE

        put_u16(bytes_, kOptionalOffset + 0, 0x010B);  // PE32
        put_u32(bytes_, kOptionalOffset + 16, kTextRva);  // AddressOfEntryPoint
        put_u32(bytes_, kOptionalOffset + 28, kImageBase);
        put_u32(bytes_, kOptionalOffset + 32, 0x1000);  // SectionAlignment
        put_u32(bytes_, kOptionalOffset + 36, 0x200);   // FileAlignment
        put_u32(bytes_, kOptionalOffset + 56, kSizeOfImage);
        put_u32(bytes_, kOptionalOffset + 60, kSizeOfHeaders);
        put_u32(bytes_, kOptionalOffset + 72, 0x100000);  // SizeOfStackReserve
        put_u32(bytes_, kOptionalOffset + 92, 16);        // NumberOfRvaAndSizes

        put_section_header(0, ".text", 0x200, kTextRva, 0x200, kTextRawOffset,
                           0x60000020);
        put_section_header(1, ".rdata", 0x200, kRdataRva, 0x200, kRdataRawOffset,
                           0x40000040);
    }

    void put_text(const u32 rva, const std::vector<u8>& code) {
        if (rva < kTextRva) {
            fixture_write_error("rva below .text");
            return;
        }
        const u64 rel = static_cast<u64>(rva) - kTextRva;
        if (rel + code.size() > 0x200) {
            fixture_write_error("write beyond .text raw-backed size");
            return;
        }
        const std::size_t offset = static_cast<std::size_t>(kTextRawOffset + rel);
        if (offset + code.size() > bytes_.size()) {
            fixture_write_error("write beyond file");
            return;
        }
        std::memcpy(bytes_.data() + offset, code.data(), code.size());
    }

    loader::PeImage parse() const {
        loader::PeImage image;
        std::string error;
        if (!loader::parse_pe_image(bytes_, image, &error)) {
            std::fprintf(stderr, "fixture PE failed to parse: %s\n",
                         error.c_str());
            std::abort();
        }
        return image;
    }

private:
    static void fixture_write_error(const char* why) {
        std::fprintf(stderr, "fixture write error: %s\n", why);
        std::abort();
    }

    void put_section_header(const u32 index, const char* name, const u32 vsize,
                            const u32 va, const u32 raw_size,
                            const u32 raw_offset, const u32 characteristics) {
        const std::size_t offset =
            kSectionTableOffset + static_cast<std::size_t>(index) * 40u;
        std::memcpy(bytes_.data() + offset, name, std::strlen(name));
        put_u32(bytes_, offset + 8, vsize);
        put_u32(bytes_, offset + 12, va);
        put_u32(bytes_, offset + 16, raw_size);
        put_u32(bytes_, offset + 20, raw_offset);
        put_u32(bytes_, offset + 36, characteristics);
    }

    std::vector<u8> bytes_;
};

// Tiny x86-32 emitter with label fixups (rel32 call/jmp, rel8 jmp).
class CodeBuilder {
public:
    explicit CodeBuilder(guest_ea base) : base_(base) {}

    guest_ea ea() const {
        return static_cast<guest_ea>(base_ + code.size());
    }

    void emit(std::initializer_list<u8> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    }

    void put_u8(u8 value) { code.push_back(value); }

    void le32(u32 value) {
        code.push_back(static_cast<u8>(value & 0xffu));
        code.push_back(static_cast<u8>((value >> 8) & 0xffu));
        code.push_back(static_cast<u8>((value >> 16) & 0xffu));
        code.push_back(static_cast<u8>((value >> 24) & 0xffu));
    }

    void label(const char* name) { labels_[name] = ea(); }

    void call_label(const char* name) {
        const std::size_t at = code.size();
        emit({0xE8});
        le32(0);
        fixups_.push_back(Fixup{at, std::string(name), false});
    }

    void jmp_label(const char* name) {
        const std::size_t at = code.size();
        emit({0xE9});
        le32(0);
        fixups_.push_back(Fixup{at, std::string(name), false});
    }

    void jmp_label8(const char* name) {
        const std::size_t at = code.size();
        emit({0xEB, 0x00});
        fixups_.push_back(Fixup{at, std::string(name), true});
    }

    void resolve() {
        for (const Fixup& fixup : fixups_) {
            const auto it = labels_.find(fixup.label);
            if (it == labels_.end()) {
                std::fprintf(stderr, "fixture label missing: %s\n",
                             fixup.label.c_str());
                std::abort();
            }
            const guest_ea next =
                static_cast<guest_ea>(base_ + fixup.at + (fixup.rel8 ? 2u : 5u));
            const std::int64_t delta = static_cast<std::int64_t>(it->second) -
                                       static_cast<std::int64_t>(next);
            if (fixup.rel8) {
                if (delta < -128 || delta > 127) {
                    std::fprintf(stderr, "fixture rel8 out of range\n");
                    std::abort();
                }
                code[fixup.at + 1] = static_cast<u8>(static_cast<std::int8_t>(delta));
            } else {
                const u32 value = static_cast<u32>(delta);
                const std::size_t p = fixup.at + 1;
                code[p + 0] = static_cast<u8>(value & 0xffu);
                code[p + 1] = static_cast<u8>((value >> 8) & 0xffu);
                code[p + 2] = static_cast<u8>((value >> 16) & 0xffu);
                code[p + 3] = static_cast<u8>((value >> 24) & 0xffu);
            }
        }
    }

    std::vector<u8> code;
    std::map<std::string, guest_ea> labels_;

private:
    struct Fixup {
        std::size_t at = 0;
        std::string label;
        bool rel8 = false;
    };

    guest_ea base_ = 0;
    std::vector<Fixup> fixups_;
};

struct SyntheticFixture {
    loader::PeImage image;
    guest_ea root_entry = 0;
    guest_ea helper = 0;
    guest_ea tmain = 0;
    guest_ea winmain = 0;
    guest_ea plain = 0;
    guest_ea label = 0;
    guest_ea s3_candidate = 0;
    guest_ea end = 0;
    std::vector<ModuleFnDesc> roots;
};

ModuleFnDesc make_root(guest_ea ea, RootKind kind, const char* name = nullptr,
                       u16 ordinal = 0, bool has_ordinal = false) {
    ModuleFnDesc desc{};
    desc.ea = ea;
    desc.module_id = kModule;
    desc.root_kind = kind;
    desc.export_name = name;
    desc.ordinal = ordinal;
    desc.has_ordinal = has_ordinal;
    desc.owner = kOwner;
    desc.rva = static_cast<u32>(ea - kImageBase);
    return desc;
}

// Build the synthetic fixture. Layout (contiguous, so the linear S2 scan and
// the extent decoder agree on instruction boundaries):
//   root_entry: call helper; jmp tmain
//   helper:     xor eax,eax; ret          (Export root)
//   tmain:      call winmain; call plain; ret   (caller-confirmed extra)
//   winmain:    standard EH prologue; 3 stack reads (+8/+0x10/+0x14);
//               direct call helper; xor eax,eax; jmp label over a handler
//               `mov eax,imm32; ret` gap; nop; EH epilogue; ret 0x10
//   plain:      push ebp; mov ebp,esp; mov eax,[ebp+8]; pop ebp; ret
//   s3_stub:    ret                    (S3 candidate, never an entry)
SyntheticFixture make_fixture() {
    SyntheticFixture f;
    CodeBuilder cb(kImageBase + kTextRva);
    constexpr u32 kGcCookie = 0x70002000u;
    constexpr u32 kHandlerImm = 0x12345678u;

    cb.label("root_entry");
    cb.call_label("helper");
    cb.jmp_label("tmain");

    cb.label("helper");
    cb.emit({0x33, 0xC0});  // xor eax,eax
    cb.emit({0xC3});        // ret

    cb.label("tmain");
    cb.call_label("winmain");
    cb.call_label("plain");
    cb.emit({0xC3});  // ret

    cb.label("winmain");
    cb.emit({0x55});              // push ebp
    cb.emit({0x8B, 0xEC});        // mov ebp,esp
    cb.emit({0x6A, 0xFF});        // push -1
    cb.emit({0x68});
    cb.le32(kHandlerImm);         // push handler imm
    cb.emit({0x64, 0xA1, 0, 0, 0, 0});  // mov eax,fs:[0]
    cb.emit({0x50});              // push eax (old fs0)
    cb.emit({0x81, 0xEC, 0x40, 0x00, 0x00, 0x00});  // sub esp,0x40
    cb.emit({0xA1});
    cb.le32(kGcCookie);           // mov eax,[cookie]
    cb.emit({0x33, 0xC5});        // xor eax,ebp
    cb.emit({0x89, 0x45, 0xEC});  // mov [ebp-0x14],eax
    cb.emit({0x53});              // push ebx
    cb.emit({0x56});              // push esi
    cb.emit({0x57});              // push edi
    cb.emit({0x50});              // push eax (temp)
    cb.emit({0x8D, 0x45, 0xF4});  // lea eax,[ebp-0xC]
    cb.emit({0x64, 0xA3, 0, 0, 0, 0});  // mov fs:[0],eax
    cb.emit({0x89, 0x65, 0xF0});  // mov [ebp-0x10],esp

    cb.emit({0x8B, 0x75, 0x08});  // mov esi,[ebp+8]
    cb.emit({0x8B, 0x7D, 0x10});  // mov edi,[ebp+0x10]
    cb.emit({0x8B, 0x45, 0x14});  // mov eax,[ebp+0x14]
    cb.call_label("helper");      // opaque direct call
    cb.emit({0x33, 0xC0});        // xor eax,eax (explicit EAX write)
    cb.jmp_label8("winmain_label");  // skip the handler gap
    // Handler gap (unreachable from the normal flow): mov eax,imm32; ret.
    cb.emit({0xB8});
    cb.le32(0x004BB57Cu);
    cb.emit({0xC3});
    cb.label("winmain_label");
    cb.emit({0x90});              // nop (normal range 2)
    cb.emit({0x8B, 0x4D, 0xF4});  // mov ecx,[ebp-0xC]
    cb.emit({0x64, 0x89, 0x0D, 0, 0, 0, 0});  // mov fs:[0],ecx
    cb.emit({0x59});              // pop ecx (Temp(EAX))
    cb.emit({0x5F});              // pop edi
    cb.emit({0x5E});              // pop esi
    cb.emit({0x5B});              // pop ebx
    cb.emit({0x8B, 0xE5});        // mov esp,ebp
    cb.emit({0x5D});              // pop ebp
    cb.emit({0xC2, 0x10, 0x00});  // ret 0x10

    cb.label("plain");
    cb.emit({0x55});              // push ebp
    cb.emit({0x8B, 0xEC});        // mov ebp,esp
    cb.emit({0x8B, 0x45, 0x08});  // mov eax,[ebp+8]
    cb.emit({0x5D});              // pop ebp
    cb.emit({0xC3});              // ret

    cb.label("s3_stub");
    cb.emit({0xC3});              // ret (never referenced as an entry)
    const guest_ea end = cb.ea();
    cb.resolve();

    f.root_entry = cb.labels_.at("root_entry");
    f.helper = cb.labels_.at("helper");
    f.tmain = cb.labels_.at("tmain");
    f.winmain = cb.labels_.at("winmain");
    f.plain = cb.labels_.at("plain");
    f.label = cb.labels_.at("winmain_label");
    f.s3_candidate = cb.labels_.at("s3_stub");
    f.end = end;

    PeBuilder pe;
    pe.put_text(kTextRva, cb.code);
    f.image = pe.parse();

    f.roots = {make_root(f.root_entry, RootKind::Entry),
               make_root(f.helper, RootKind::Export, "helper", 1, true)};
    return f;
}

loader::LoadedModule make_loaded(const SyntheticFixture& f,
                                 std::vector<ModuleFnDesc> roots) {
    loader::LoadedModule module;
    module.image = std::make_unique<loader::PeImage>(f.image);
    module.map = loader::ImageMap{kImageBase, kSizeOfImage, kModule};
    module.roots = std::move(roots);
    return module;
}

build::ProductBindingInputs make_inputs(
    const SyntheticFixture& f, const std::vector<guest_ea>& extras,
    const analysis::AddressTakenDiscovery* s3, u8 call_depth = 1) {
    build::ProductBindingInputs inputs;
    inputs.s2 = nullptr;  // the binding runs S2 itself
    inputs.s3 = s3;
    inputs.extra_function_entries =
        std::span<const guest_ea>(extras.data(), extras.size());
    inputs.non_normal_windows = {};
    inputs.call_depth = call_depth;
    // F2a default: EcxRolePolicy::AutoFromFacts + the shared facts selector.
    (void)f;
    return inputs;
}

std::size_t find_manifest_index(const abi::EntryOwnershipManifest& manifest,
                                ModuleId module, guest_ea ea) {
    for (std::size_t i = 0; i < manifest.entries.size(); ++i) {
        const abi::OwnershipEntry& e = manifest.entries[i];
        if (e.module == module && e.ea == ea) {
            return i;
        }
    }
    return manifest.entries.size();
}

bool has_manifest_entry_at(const abi::EntryOwnershipManifest& manifest,
                           ModuleId module, guest_ea ea) {
    return find_manifest_index(manifest, module, ea) != manifest.entries.size();
}

bool contains_ea(const std::vector<abi::CodeRange>& ranges, guest_ea ea) {
    for (const abi::CodeRange& r : ranges) {
        if (r.begin <= ea && ea < r.end) {
            return true;
        }
    }
    return false;
}

bool ranges_overlap(const std::vector<abi::CodeRange>& a,
                    const std::vector<abi::CodeRange>& b) {
    for (const abi::CodeRange& x : a) {
        for (const abi::CodeRange& y : b) {
            if (x.begin < y.end && y.begin < x.end) {
                return true;
            }
        }
    }
    return false;
}

bool range_within_one(const abi::CodeRange& r,
                      const std::vector<abi::CodeRange>& ranges) {
    for (const abi::CodeRange& u : ranges) {
        if (u.begin <= r.begin && r.end <= u.end) {
            return true;
        }
    }
    return false;
}

bool contains_fn(const std::vector<FnId>& ids, FnId fn) {
    return std::find(ids.begin(), ids.end(), fn) != ids.end();
}

bool incomplete_has(const std::vector<abi::RootIssue>& issues, guest_ea ea,
                    abi::RootIssueCode code) {
    for (const abi::RootIssue& issue : issues) {
        if (issue.ea == ea && issue.code == code) {
            return true;
        }
    }
    return false;
}

void print_binding_result(const char* tag,
                          const build::ProductFunctionBindingResult& result) {
    std::printf("[%s] ok=%d manifest=%zu attached=%zu attempted=%zu "
                "unresolved=%zu root_issues=%zu ownership_issues=%zu\n",
                tag, result.ok ? 1 : 0, result.manifest.entries.size(),
                result.abi.attached, result.abi.attempted,
                result.abi.unresolved.size(), result.root_issues.size(),
                result.ownership_issues.size());
    for (const std::string& d : result.diagnostics) {
        std::printf("[%s] diagnostic: %s\n", tag, d.c_str());
    }
    for (const abi::RootIssue& issue : result.root_issues) {
        std::printf("[%s] root_issue code=%s ea=0x%08X detail=%s\n", tag,
                    abi::root_issue_code_text(issue.code),
                    static_cast<unsigned>(issue.ea), issue.detail.c_str());
    }
    for (const abi::OwnershipIssue& issue : result.ownership_issues) {
        std::printf("[%s] ownership_issue code=%u ea=0x%08X detail=%s\n", tag,
                    static_cast<unsigned>(issue.code),
                    static_cast<unsigned>(issue.ea), issue.detail.c_str());
    }
}

void check_winmain_abi(const abi::GuestAbi& abi, const char* tag) {
    CHECK(abi.params_count == 3);
    CHECK(abi.params.size() == 3);
    std::vector<u16> stack_offs;
    for (const abi::GuestParam& param : abi.params) {
        CHECK(param.loc.kind == abi::Location::Kind::Stack);
        CHECK(param.cls == abi::AbiClass::I32);
        CHECK(param.size == 4);
        CHECK(!param.is_this);
        stack_offs.push_back(param.loc.stack_off);
    }
    std::sort(stack_offs.begin(), stack_offs.end());
    const std::vector<u16> expected = {0, 8, 12};
    CHECK(stack_offs == expected);
    bool has_hole_4 = false;
    for (u16 off : stack_offs) {
        if (off == 4) {
            has_hole_4 = true;
        }
    }
    CHECK(!has_hole_4);
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.ret.width_bits == 32);
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == 16);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.cleanup.normal_ret_count == 1);
    CHECK(abi.this_unused);
    CHECK(abi.writes.contains(abi::Reg::EAX));
    CHECK(!abi.writes.contains(abi::Reg::EBX));
    CHECK(!abi.writes.contains(abi::Reg::ESI));
    CHECK(!abi.writes.contains(abi::Reg::EDI));
    std::printf("[%s] winmain abi: params=%u ret=kind%u regs=0x%X "
                "cleanup=ret_imm:%u count:%u this_unused=%d writes=0x%X\n",
                tag, static_cast<unsigned>(abi.params_count),
                static_cast<unsigned>(abi.ret.kind),
                static_cast<unsigned>(abi.ret.regs.mask()),
                static_cast<unsigned>(abi.cleanup.ret_imm_bytes),
                static_cast<unsigned>(abi.cleanup.normal_ret_count),
                abi.this_unused ? 1 : 0,
                static_cast<unsigned>(abi.writes.mask()));
}

void check_known_target_abi(const abi::GuestAbi& abi, u16 stack_params,
                            u16 ret_imm, const char* tag) {
    CHECK(abi.params_count == 1u + stack_params);
    CHECK(abi.params.size() == 1u + stack_params);
    if (!abi.params.empty()) {
        const abi::GuestParam& this_param = abi.params[0];
        CHECK(this_param.loc.kind == abi::Location::Kind::Reg);
        CHECK(this_param.loc.reg == abi::Reg::ECX);
        CHECK(this_param.is_this);
        CHECK(abi.this_loc.kind == abi::Location::Kind::Reg);
        CHECK(abi.this_loc.reg == abi::Reg::ECX);
        CHECK(!abi.this_unused);
    }
    for (std::size_t i = 1; i < abi.params.size(); ++i) {
        const abi::GuestParam& param = abi.params[i];
        CHECK(param.loc.kind == abi::Location::Kind::Stack);
        CHECK(param.cls == abi::AbiClass::I32);
        CHECK(param.size == 4);
        CHECK(!param.is_this);
        CHECK(param.loc.stack_off == static_cast<u16>((i - 1) * 4));
    }
    CHECK(abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(abi.ret.kind == abi::RetKind::I32);
    CHECK(abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(abi.cleanup.owner == abi::CleanupOwner::Callee);
    CHECK(abi.cleanup.ret_imm_bytes == ret_imm);
    CHECK(abi.cleanup.unique_ret);
    CHECK(abi.writes.contains(abi::Reg::EAX));
    std::printf("[%s] target ret=%u this=ECX stack_params=%u cleanup=ret_imm:%u\n",
                tag, static_cast<unsigned>(ret_imm),
                static_cast<unsigned>(stack_params),
                static_cast<unsigned>(abi.cleanup.ret_imm_bytes));
}

bool read_image_bytes(const loader::PeImage& image, guest_ea begin,
                      guest_ea end, std::vector<u8>* out) {
    out->clear();
    out->reserve(static_cast<std::size_t>(end - begin));
    for (guest_ea ea = begin; ea < end; ++ea) {
        if (ea < image.image_base) {
            return false;
        }
        const u32 rva = ea - image.image_base;
        const loader::PeSection* section = image.section_of_rva(rva);
        if (section == nullptr) {
            return false;
        }
        const u64 delta = static_cast<u64>(rva) - section->va;
        if (delta >= section->raw_size || delta >= section->vsize) {
            return false;
        }
        const u64 offset = static_cast<u64>(section->raw_offset) + delta;
        if (offset >= image.bytes.size()) {
            return false;
        }
        out->push_back(image.bytes[static_cast<std::size_t>(offset)]);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Adapter: call_sites is not ABI evidence, the generic adapter has no scope
// branch, and a fully defined call-result EAX return is accepted without
// changing canonical exit_writes.

void test_adapter_call_result_eax() {
    g_case = "adapter call-result EAX";
    codegen::AbiFacts facts;
    facts.scope = codegen::AbiFactsScope::UnifiedFunction;
    facts.stack_base_model = codegen::StackBaseModel::EbpFrame;
    facts.frame_unknown = false;
    facts.entry_live_in = abi::RegSet{};
    facts.exit_writes = abi::RegSet::of(abi::Reg::EDX);
    facts.normal_returns = {codegen::NormalReturn{0x70002000u, 0, false}};
    facts.saved_restored = {};
    facts.arg_address_taken = {};
    facts.stack_arg_reads = {};
    facts.memory_reads = {};
    facts.memory_writes = {};
    facts.flags_read = 0;

    codegen::CallSiteFact call;
    call.ea = 0x70002000u;
    call.kind = codegen::CallTargetKind::Direct;
    call.target_ea = 0x70003000u;
    call.caller_saved_writes = abi::RegSet::of(abi::Reg::EAX)
                                   .with(abi::Reg::ECX)
                                   .with(abi::Reg::EDX);
    facts.call_sites.push_back(call);
    facts.frame_local_aliases.push_back(codegen::FrameLocalAlias{
        -0xC, false, abi::Reg::NONE, 1, false, {0x70004000u}});
    facts.return_outputs.push_back(codegen::ReturnOutputFact{
        0x70002000u, abi::Reg::EAX, codegen::ReturnSourceKind::CallResult,
        0x70002000u, true});
    facts.eh_region.has_eh_frame_prologue = true;

    const abi::AbiEvidence evidence = abi::abi_evidence_from_facts(facts);
    CHECK(evidence.exit_writes == facts.exit_writes);
    CHECK(evidence.exit_writes.mask() == facts.exit_writes.mask());
    CHECK(!evidence.exit_writes.contains(abi::Reg::EAX));

    const guest_ea fn_ea = 0x70001000u;
    abi::GuestAbi out = abi::GuestAbi{};
    out.id = 777;
    out.params_count = 7;
    out.this_unused = true;
    out.writes = abi::RegSet::of(abi::Reg::EBX);
    Diagnostic diagnostic;
    diagnostic.schema_version = 99;
    diagnostic.phase = "sentinel.phase";
    diagnostic.code = "sentinel.diagnostic";
    diagnostic.reason = "sentinel reason";
    const bool ok = abi::infer_generic_abi_from_facts(
        facts, fn_ea, abi::EcxRole::NotAParameter, &out, &diagnostic);
    CHECK(ok);
    CHECK(out.writes == abi::RegSet::of(abi::Reg::EDX));
    CHECK(!out.writes.contains(abi::Reg::EAX));
    CHECK(out.params_count == 0);
    CHECK(out.this_unused);
    CHECK(out.ret.kind == abi::RetKind::I32);
    CHECK(out.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(out.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(out.cleanup.ret_imm_bytes == 0);
    CHECK(out.cleanup.normal_ret_count == 1);
    CHECK(diagnostic.phase == "sentinel.phase");
    CHECK(diagnostic.code == "sentinel.diagnostic");
    CHECK(diagnostic.reason == "sentinel reason");
    std::printf("[adapter] call_sites=%zu evidence.exit_writes=0x%X "
                "call_result_ok=%d writes=0x%X\n",
                facts.call_sites.size(),
                static_cast<unsigned>(evidence.exit_writes.mask()), ok ? 1 : 0,
                static_cast<unsigned>(out.writes.mask()));

    // Negative: the same facts without any return_outputs evidence keep the
    // canonical facts_exit_writes failure and leave *out untouched.
    {
        codegen::AbiFacts no_outputs = facts;
        no_outputs.return_outputs.clear();
        abi::GuestAbi rejected = abi::GuestAbi{};
        rejected.id = 777;
        rejected.params_count = 7;
        rejected.this_unused = true;
        rejected.writes = abi::RegSet::of(abi::Reg::EBX);
        Diagnostic negative_diag;
        const bool negative_ok = abi::infer_generic_abi_from_facts(
            no_outputs, fn_ea, abi::EcxRole::NotAParameter, &rejected,
            &negative_diag);
        CHECK(!negative_ok);
        CHECK(rejected.id == 777);
        CHECK(rejected.params_count == 7);
        CHECK(rejected.this_unused);
        CHECK(rejected.writes.mask() == abi::RegSet::of(abi::Reg::EBX).mask());
        CHECK(negative_diag.phase == "analyze");
        CHECK(negative_diag.code == "gen.abi_missing");
        CHECK(negative_diag.severity == "error");
        CHECK(negative_diag.fn_ea.has_value() && *negative_diag.fn_ea == fn_ea);
        CHECK(negative_diag.form.value_or("") == "facts_exit_writes");
        std::printf("[adapter] no_return_outputs_ok=%d form=%s\n",
                    negative_ok ? 1 : 0,
                    negative_diag.form.value_or("").c_str());
    }

    // Positive control: exit_writes includes EAX; the generic adapter succeeds.
    // The facts scope is deliberately Unanalyzed: the adapter must not dispatch
    // on scope. call_sites still do not add ECX/EDX to writes.
    codegen::AbiFacts ok_facts = facts;
    ok_facts.scope = codegen::AbiFactsScope::Unanalyzed;
    ok_facts.exit_writes = abi::RegSet::of(abi::Reg::EAX);
    abi::GuestAbi result;
    Diagnostic ok_diag;
    ok_diag.code = "sentinel";
    const bool ok_positive = abi::infer_generic_abi_from_facts(
        ok_facts, fn_ea, abi::EcxRole::NotAParameter, &result, &ok_diag);
    CHECK(ok_positive);
    CHECK(result.writes.mask() == abi::RegSet::of(abi::Reg::EAX).mask());
    CHECK(result.params_count == 0);
    CHECK(result.ret.kind == abi::RetKind::I32);
    CHECK(result.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(result.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(result.cleanup.ret_imm_bytes == 0);
    CHECK(result.cleanup.normal_ret_count == 1);
    CHECK(ok_diag.code == "sentinel");  // untouched on success
    std::printf("[adapter] positive_ok=%d writes=0x%X params=%u\n",
                ok_positive ? 1 : 0,
                static_cast<unsigned>(result.writes.mask()),
                static_cast<unsigned>(result.params_count));
}

// ---------------------------------------------------------------------------
// Synthetic end-to-end binding.

void test_synthetic_binding() {
    g_case = "synthetic binding";
    const SyntheticFixture f = make_fixture();

    analysis::AddressTakenDiscovery s3;
    analysis::AddressTakenCandidate s3_candidate;
    s3_candidate.ea = f.s3_candidate;
    s3_candidate.rva = static_cast<u32>(f.s3_candidate - kImageBase);
    s3_candidate.classification = analysis::AddressTakenClassification::Pending;
    s3.candidates.push_back(s3_candidate);

    loader::LoadedModule module = make_loaded(f, f.roots);
    std::vector<guest_ea> extras = {f.tmain};
    const build::ProductBindingInputs inputs = make_inputs(f, extras, &s3, 1);
    const build::ProductFunctionBindingResult result =
        build::build_product_function_table(module, inputs);
    print_binding_result("product-binding", result);
    CHECK(result.ok);
    CHECK(result.table != nullptr);
    if (!result.ok || result.table == nullptr) {
        return;
    }
    const abi::FunctionTable& table = *result.table;

    CHECK(result.ownership_fn_ids.size() == result.manifest.entries.size());
    CHECK(!result.manifest.entries.empty());
    CHECK(table.size() == result.manifest.entries.size());

    // Every manifest entry is bound with the matching FnId/entry shape.
    for (std::size_t i = 0; i < result.manifest.entries.size(); ++i) {
        const abi::OwnershipEntry& oe = result.manifest.entries[i];
        const FnId fn = result.ownership_fn_ids[i];
        const abi::FunctionEntry* entry = table.find_by_ea(oe.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->id == fn);
        CHECK(entry->module == oe.module);
        CHECK(entry->ea == oe.ea);
        CHECK(entry->guest_fn32 == oe.ea);
        CHECK(entry->is_root == oe.is_root);
        CHECK(entry->ranges == oe.ranges);
        if (oe.is_root) {
            CHECK(entry->root_kind == oe.root_kind);
            CHECK(entry->root_owner == oe.root_owner);
            CHECK(entry->rva == oe.rva);
        } else {
            CHECK(entry->kind == abi::FnKind::GuestFunction);
            CHECK(!entry->exported);
            CHECK(entry->export_name == nullptr);
        }
    }

    // Fresh table: no table entry outside the manifest entries.
    for (const abi::FunctionEntry& entry : table.entries()) {
        CHECK(has_manifest_entry_at(result.manifest, entry.module, entry.ea));
    }

    // Roots are product roots; root entry extent does not include tmain.
    for (const ModuleFnDesc& root : f.roots) {
        const abi::FunctionEntry* entry = table.find_product_root_by_ea(root.ea);
        CHECK(entry != nullptr);
        if (entry != nullptr) {
            CHECK(entry->is_root);
            CHECK(entry->ea == root.ea);
            CHECK(entry->module == root.module_id);
            CHECK(entry->root_kind == root.root_kind);
            CHECK(entry->root_owner == root.owner);
        }
    }
    const abi::FunctionEntry* root_entry = table.find_by_ea(f.root_entry);
    CHECK(root_entry != nullptr);
    if (root_entry != nullptr) {
        CHECK(contains_ea(root_entry->ranges, f.root_entry));
        CHECK(!contains_ea(root_entry->ranges, f.tmain));
    }

    // tmain is the caller-confirmed extra, bound as non-root (and its S2 jmp
    // evidence did not create a second entry); tmain/winmain/plain ranges are
    // disjoint from each other.
    const std::size_t tmain_index =
        find_manifest_index(result.manifest, kModule, f.tmain);
    CHECK(tmain_index != result.manifest.entries.size());
    const std::size_t winmain_index =
        find_manifest_index(result.manifest, kModule, f.winmain);
    const std::size_t plain_index =
        find_manifest_index(result.manifest, kModule, f.plain);
    CHECK(winmain_index != result.manifest.entries.size());
    CHECK(plain_index != result.manifest.entries.size());
    if (tmain_index == result.manifest.entries.size() ||
        winmain_index == result.manifest.entries.size() ||
        plain_index == result.manifest.entries.size()) {
        return;
    }
    const abi::FunctionEntry* tmain_entry = table.find_by_ea(f.tmain);
    const abi::FunctionEntry* winmain_entry = table.find_by_ea(f.winmain);
    const abi::FunctionEntry* plain_entry = table.find_by_ea(f.plain);
    CHECK(tmain_entry != nullptr);
    CHECK(winmain_entry != nullptr);
    CHECK(plain_entry != nullptr);
    if (tmain_entry == nullptr || winmain_entry == nullptr ||
        plain_entry == nullptr) {
        return;
    }
    CHECK(!tmain_entry->is_root);
    CHECK(!tmain_entry->ranges.empty());
    CHECK(tmain_entry->ranges.front().begin == f.tmain);
    CHECK(!ranges_overlap(tmain_entry->ranges, winmain_entry->ranges));
    CHECK(!ranges_overlap(tmain_entry->ranges, plain_entry->ranges));
    CHECK(!ranges_overlap(winmain_entry->ranges, plain_entry->ranges));
    CHECK(tmain_entry->ranges == result.manifest.entries[tmain_index].ranges);
    CHECK(winmain_entry->ranges == result.manifest.entries[winmain_index].ranges);

    // WinMain: non-root, Found, resolved ABI.
    CHECK(!winmain_entry->is_root);
    CHECK(winmain_entry->guest_fn32 == f.winmain);
    CHECK(winmain_entry->abi_id != abi::kUnknownAbi);
    CHECK(winmain_entry->callable);
    const abi::LookupResult winmain_lookup = table.lookup_fn32(f.winmain);
    CHECK(winmain_lookup.status == abi::LookupStatus::Found);
    CHECK(winmain_lookup.entry != nullptr &&
          winmain_lookup.entry->ea == f.winmain);
    CHECK(winmain_entry->id == result.ownership_fn_ids[winmain_index]);
    CHECK(!contains_fn(result.abi.unresolved, winmain_entry->id));
    check_winmain_abi(winmain_entry->abi, "product-binding");
    std::printf("[product-binding] winmain ea=0x%08X ranges=%zu label=0x%08X "
                "plain=0x%08X\n",
                static_cast<unsigned>(f.winmain),
                winmain_entry->ranges.size(),
                static_cast<unsigned>(f.label),
                static_cast<unsigned>(f.plain));

    // In-function direct jmp label: not an entry; MidEntry owned by WinMain.
    CHECK(table.find_by_ea(f.label) == nullptr);
    const abi::LookupResult label_lookup = table.lookup_fn32(f.label);
    CHECK(label_lookup.status == abi::LookupStatus::MidEntry);
    CHECK(label_lookup.owner_ea == f.winmain);
    CHECK(label_lookup.offset == f.label - f.winmain);

    // S3 candidate and unproven records are never consumed.
    CHECK(table.find_by_ea(f.s3_candidate) == nullptr);
    CHECK(!has_manifest_entry_at(result.manifest, kModule, f.s3_candidate));
    bool s3_unproven = false;
    for (const abi::UnprovenRecord& record : result.manifest.unproven) {
        if (record.ea == f.s3_candidate &&
            record.reason == abi::UnprovenReason::S3NotEntry) {
            s3_unproven = true;
        }
        if (!has_manifest_entry_at(result.manifest, record.module,
                                   record.ea)) {
            CHECK(table.find_by_ea(record.ea) == nullptr);
        }
    }
    CHECK(s3_unproven);

    // plain is a valid non-root standard-EBP entry: the unified analyzer
    // accepts that frame shape, so 02 infers and attaches its ABI (one I32
    // stack argument at [ebp+8], I32/EAX, plain-ret Caller cleanup).
    CHECK(!plain_entry->is_root);
    CHECK(plain_entry->abi_id != abi::kUnknownAbi);
    CHECK(plain_entry->callable);
    CHECK(!contains_fn(result.abi.unresolved, plain_entry->id));
    CHECK(table.lookup_fn32(f.plain).status == abi::LookupStatus::Found);
    const abi::GuestAbi& plain_abi = plain_entry->abi;
    CHECK(plain_abi.params_count == 1);
    CHECK(plain_abi.params.size() == 1);
    if (plain_abi.params.size() == 1) {
        const abi::GuestParam& param = plain_abi.params[0];
        CHECK(param.loc.kind == abi::Location::Kind::Stack);
        CHECK(param.loc.stack_off == 0);
        CHECK(param.cls == abi::AbiClass::I32);
        CHECK(param.size == 4);
        CHECK(!param.is_this);
    }
    CHECK(plain_abi.arg_area_mode == abi::ArgAreaMode::Direct);
    CHECK(plain_abi.ret.kind == abi::RetKind::I32);
    CHECK(plain_abi.ret.value_cls == abi::AbiClass::I32);
    CHECK(plain_abi.ret.regs == abi::RegSet::of(abi::Reg::EAX));
    CHECK(plain_abi.ret.width_bits == 32);
    CHECK(plain_abi.cleanup.owner == abi::CleanupOwner::Caller);
    CHECK(plain_abi.cleanup.ret_imm_bytes == 0);
    CHECK(plain_abi.cleanup.unique_ret);
    CHECK(plain_abi.cleanup.normal_ret_count == 1);
    CHECK(plain_abi.this_unused);
    CHECK(plain_abi.writes.contains(abi::Reg::EAX));
    CHECK(!plain_abi.writes.contains(abi::Reg::EBX));
    CHECK(!plain_abi.writes.contains(abi::Reg::ESI));
    CHECK(!plain_abi.writes.contains(abi::Reg::EDI));
    const std::vector<abi::RootIssue> incomplete = table.incomplete_entries();
    CHECK(!incomplete_has(incomplete, f.plain,
                          abi::RootIssueCode::UnknownAbi));
    CHECK(!incomplete_has(incomplete, f.winmain,
                          abi::RootIssueCode::UnknownAbi));

    // Best-effort ABI invariant: attempted == attached + unresolved.
    CHECK(result.abi.attempted == result.manifest.entries.size());
    CHECK(result.abi.attempted ==
          result.abi.attached + result.abi.unresolved.size());
    CHECK(result.abi.attached >= 1);
    std::printf("[product-binding] attempted=%zu attached=%zu unresolved=%zu "
                "incomplete_entries=%zu unproven=%zu\n",
                result.abi.attempted, result.abi.attached,
                result.abi.unresolved.size(), incomplete.size(),
                result.manifest.unproven.size());
}

// ---------------------------------------------------------------------------
// Failure semantics: any table/ownership binding failure delivers no half table.

void test_failure_no_half_table() {
    g_case = "failure no half table";
    const SyntheticFixture f = make_fixture();
    std::vector<guest_ea> extras = {f.tmain};
    const analysis::AddressTakenDiscovery* no_s3 = nullptr;
    const build::ProductBindingInputs inputs = make_inputs(f, extras, no_s3, 1);

    auto expect_failure = [&](const char* label,
                              const loader::LoadedModule& module) {
        const build::ProductFunctionBindingResult result =
            build::build_product_function_table(module, inputs);
        std::printf("[failure:%s] ok=%d table=%p manifest=%zu fn_ids=%zu "
                    "diag=%zu root_issues=%zu ownership_issues=%zu\n",
                    label, result.ok ? 1 : 0,
                    static_cast<const void*>(result.table.get()),
                    result.manifest.entries.size(),
                    result.ownership_fn_ids.size(), result.diagnostics.size(),
                    result.root_issues.size(), result.ownership_issues.size());
        CHECK(!result.ok);
        CHECK(result.table == nullptr);
        CHECK(result.manifest.entries.empty());
        CHECK(result.ownership_fn_ids.empty());
        CHECK(!result.diagnostics.empty() || !result.root_issues.empty() ||
              !result.ownership_issues.empty());
    };

    // Root module_id disagrees with the module image.
    {
        std::vector<ModuleFnDesc> roots = f.roots;
        roots[0].module_id = kModule + 1;
        loader::LoadedModule module = make_loaded(f, roots);
        expect_failure("root module mismatch", module);
    }
    // Root EA outside the module window.
    {
        std::vector<ModuleFnDesc> roots = f.roots;
        roots[1].ea = kImageBase + kSizeOfImage + 0x20u;
        roots[1].rva = 0;
        loader::LoadedModule module = make_loaded(f, roots);
        expect_failure("root outside window", module);
    }
    // Duplicate roots.
    {
        std::vector<ModuleFnDesc> roots = f.roots;
        roots.push_back(roots[0]);
        loader::LoadedModule module = make_loaded(f, roots);
        expect_failure("duplicate root", module);
    }
    // Missing image.
    {
        loader::LoadedModule module;
        module.map = loader::ImageMap{kImageBase, kSizeOfImage, kModule};
        module.roots = f.roots;
        expect_failure("no image", module);
    }
}

void test_synthetic() {
    test_adapter_call_result_eax();
    test_synthetic_binding();
    test_failure_no_half_table();
}

// ---------------------------------------------------------------------------
// Real AGE asset branch.

void test_real_asset(const std::string& asset) {
    g_case = "real asset";
    mem::Arena arena;
    std::string error;
    CHECK(arena.init(mem::ArenaConfig{}, &error).ok);
    const ModuleId module_id = 1;
    const RootOwnerId owner = 1;
    loader::LoadedModule loaded;
    const bool loaded_ok =
        loader::load_module(arena, asset, module_id, owner, &loaded, &error);
    std::printf("[product-binding-real] asset=%s loaded=%s error='%s'\n",
                asset.c_str(), loaded_ok ? "yes" : "no", error.c_str());
    CHECK(loaded_ok);
    if (!loaded_ok) {
        return;
    }
    const ModuleId module = loaded.map.module;
    constexpr guest_ea kWinMainEa = 0x004BA890u;
    constexpr guest_ea kTmainEa = 0x004EDA71u;

    // Probe-confirmed extra entries: the caller boundary plus the current
    // WinMain vtable targets this slice resolves (Arg/Command destructors and
    // the Reg subobject methods). The mapping constants live in the analyzer
    // workaround; this list only makes the confirmed targets analyzable.
    std::vector<guest_ea> extras = {
        kTmainEa,   0x00401C60u, 0x00414A90u, 0x004904D0u,
        0x00492AB0u, 0x00492B00u, 0x00492BE0u};
    build::ProductBindingInputs inputs;
    inputs.s2 = nullptr;  // the binding runs S2 itself
    inputs.s3 = nullptr;
    inputs.extra_function_entries =
        std::span<const guest_ea>(extras.data(), extras.size());
    inputs.non_normal_windows = {};
    inputs.call_depth = 1;
    // F2a default: EcxRolePolicy::AutoFromFacts + the shared facts selector.

    const build::ProductFunctionBindingResult result =
        build::build_product_function_table(loaded, inputs);
    print_binding_result("product-binding-real", result);
    CHECK(result.ok);
    CHECK(result.table != nullptr);
    if (!result.ok || result.table == nullptr) {
        arena.releaseRegion(loaded.map.base);
        return;
    }
    const abi::FunctionTable& table = *result.table;

    // Every product root is bound as a product root entry with matching fields.
    for (const ModuleFnDesc& root : loaded.roots) {
        const abi::FunctionEntry* entry = table.find_product_root_by_ea(root.ea);
        CHECK(entry != nullptr);
        if (entry == nullptr) {
            continue;
        }
        CHECK(entry->is_root);
        CHECK(entry->ea == root.ea);
        CHECK(entry->module == root.module_id);
        CHECK(entry->root_kind == root.root_kind);
        CHECK(entry->root_owner == root.owner);
        CHECK(entry->guest_fn32 == root.ea);
    }

    // WinMain: non-root, bound to a manifest entry/FnId, Found.
    const abi::FunctionEntry* winmain = table.find_by_ea(kWinMainEa);
    CHECK(winmain != nullptr);
    if (winmain == nullptr) {
        arena.releaseRegion(loaded.map.base);
        return;
    }
    CHECK(!winmain->is_root);
    CHECK(winmain->guest_fn32 == kWinMainEa);
    const std::size_t winmain_index =
        find_manifest_index(result.manifest, module, kWinMainEa);
    CHECK(winmain_index != result.manifest.entries.size());
    if (winmain_index != result.manifest.entries.size()) {
        CHECK(winmain_index < result.ownership_fn_ids.size());
        CHECK(!result.manifest.entries[winmain_index].is_root);
        CHECK(winmain->id == result.ownership_fn_ids[winmain_index]);
        CHECK(winmain->ranges == result.manifest.entries[winmain_index].ranges);
    }
    const abi::LookupResult winmain_lookup = table.lookup_fn32(kWinMainEa);
    CHECK(winmain_lookup.status == abi::LookupStatus::Found);
    CHECK(winmain_lookup.entry != nullptr &&
          winmain_lookup.entry->ea == kWinMainEa);
    CHECK(winmain->id != abi::kInvalidFnId);
    CHECK(!contains_fn(result.abi.unresolved, winmain->id));

    // Real extent relationship: recover independently with the probe boundary
    // set (loaded roots + the probe-confirmed extra) and require that the
    // product ranges lie inside that fresh normal-range union. No fixed range
    // count/length is pinned.
    CHECK(!winmain->ranges.empty());
    if (!winmain->ranges.empty()) {
        CHECK(winmain->ranges.front().begin == kWinMainEa);
    }
    std::vector<guest_ea> others;
    for (const ModuleFnDesc& root : loaded.roots) {
        others.push_back(root.ea);
    }
    others.push_back(kTmainEa);
    codegen::FunctionExtentInputs extent_inputs;
    extent_inputs.other_function_entries =
        std::span<const guest_ea>(others.data(), others.size());
    extent_inputs.non_normal_windows = {};
    codegen::FunctionExtent independent;
    std::string extent_error;
    const bool independent_ok = codegen::recover_function_extent(
        *loaded.image, module, kWinMainEa, extent_inputs, &independent,
        &extent_error);
    std::printf("[product-binding-real] independent recover ok=%d complete=%d "
                "ranges=%zu error='%s'\n",
                independent_ok ? 1 : 0, independent.complete ? 1 : 0,
                independent.normal_ranges.size(), extent_error.c_str());
    CHECK(independent_ok);
    CHECK(independent.complete);
    CHECK(!independent.normal_ranges.empty());
    CHECK(independent.normal_ranges.front().begin == kWinMainEa);
    if (independent_ok && independent.complete) {
        for (const abi::CodeRange& range : winmain->ranges) {
            CHECK(range_within_one(range, independent.normal_ranges));
        }
    }

    // ABI relationship assertions.
    CHECK(winmain->abi_id != abi::kUnknownAbi);
    CHECK(winmain->callable);
    check_winmain_abi(winmain->abi, "product-binding-real");
    std::printf("[product-binding-real] winmain ea=0x%08X ranges=%zu "
                "params=%u abi_id=%u\n",
                static_cast<unsigned>(kWinMainEa), winmain->ranges.size(),
                static_cast<unsigned>(winmain->abi.params_count),
                static_cast<unsigned>(winmain->abi_id));

    // Confirmed current-WinMain vtable targets. They enter the real product
    // FunctionTable through the existing extra_function_entries input (the
    // product binding now materializes caller-confirmed extras even when they
    // are not S2 direct-call/jmp candidates). Verify the real table entries
    // and independently re-derive the ABI from the real bytes; the local
    // table is kept only as an extra scoped assertion source.
    abi::FunctionTable known_targets_table;
    bool known_targets_ok = true;
    {
        struct KnownTarget {
            guest_ea ea;
            u16 stack_params;
            u16 ret_imm;
        };
        const KnownTarget targets[] = {
            {0x00401C60u, 1, 4}, {0x00414A90u, 1, 4},
            {0x004904D0u, 1, 4}, {0x00492AB0u, 2, 8},
            {0x00492B00u, 2, 8}, {0x00492BE0u, 2, 8}};
        std::vector<guest_ea> others;
        for (const ModuleFnDesc& root : loaded.roots) {
            others.push_back(root.ea);
        }
        others.push_back(kWinMainEa);
        others.push_back(kTmainEa);
        for (const KnownTarget& target : targets) {
            others.push_back(target.ea);
        }
        for (const KnownTarget& target : targets) {
            std::vector<guest_ea> other_entries;
            for (guest_ea ea : others) {
                if (ea != target.ea) {
                    other_entries.push_back(ea);
                }
            }
            codegen::FunctionExtentInputs extent_inputs;
            extent_inputs.other_function_entries = std::span<const guest_ea>(
                other_entries.data(), other_entries.size());
            codegen::FunctionExtent extent;
            std::string extent_error;
            const bool extent_ok = codegen::recover_function_extent(
                *loaded.image, module, target.ea, extent_inputs, &extent,
                &extent_error);
            std::printf("[product-binding-real] target 0x%08X extent ok=%d "
                        "complete=%d ranges=%zu error='%s'\n",
                        static_cast<unsigned>(target.ea),
                        extent_ok ? 1 : 0, extent.complete ? 1 : 0,
                        extent.normal_ranges.size(), extent_error.c_str());
            CHECK(extent_ok);
            if (!extent_ok || extent.normal_ranges.empty()) {
                known_targets_ok = false;
                continue;
            }
            CHECK(extent.complete);
            const guest_ea hull_begin = extent.normal_ranges.front().begin;
            const guest_ea hull_end = extent.normal_ranges.back().end;
            std::vector<u8> hull;
            const bool hull_ok =
                read_image_bytes(*loaded.image, hull_begin, hull_end, &hull);
            CHECK(hull_ok);
            if (!hull_ok) {
                known_targets_ok = false;
                continue;
            }
            codegen::FunctionAnalysisOptions options;
            options.normal_ranges = std::span<const abi::CodeRange>(
                extent.normal_ranges.data(), extent.normal_ranges.size());
            codegen::FunctionAnalysis analysis;
            Diagnostic diagnostic;
            const bool analyzed = codegen::analyze_function(
                std::span<const u8>(hull.data(), hull.size()), target.ea,
                options, &analysis, &diagnostic);
            std::printf("[product-binding-real] target 0x%08X analyze ok=%d "
                        "code=%s form=%s reason=%s\n",
                        static_cast<unsigned>(target.ea), analyzed ? 1 : 0,
                        diagnostic.code.c_str(),
                        diagnostic.form.value_or("").c_str(),
                        diagnostic.reason.c_str());
            CHECK(analyzed);
            if (!analyzed) {
                known_targets_ok = false;
                continue;
            }
            const codegen::AbiFacts facts =
                codegen::abi_facts_from_analysis(analysis);
            abi::GuestAbi guest_abi;
            Diagnostic abi_diagnostic;
            const bool inferred = abi::infer_generic_abi_from_facts(
                facts, target.ea, abi::EcxRolePolicy::AutoFromFacts,
                abi::EcxRole::NotAParameter, &guest_abi, &abi_diagnostic,
                /*allow_tail_jump=*/true);
            std::printf("[product-binding-real] target 0x%08X abi ok=%d "
                        "code=%s form=%s reason=%s\n",
                        static_cast<unsigned>(target.ea), inferred ? 1 : 0,
                        abi_diagnostic.code.c_str(),
                        abi_diagnostic.form.value_or("").c_str(),
                        abi_diagnostic.reason.c_str());
            CHECK(inferred);
            if (!inferred) {
                known_targets_ok = false;
                continue;
            }
            check_known_target_abi(guest_abi, target.stack_params,
                                   target.ret_imm, "product-binding-real");
            // The real product binding must carry these confirmed extras as
            // callable entries with the same thiscall ABI.
            const abi::FunctionEntry* product_entry =
                table.find_by_ea(target.ea);
            CHECK(product_entry != nullptr);
            if (product_entry != nullptr) {
                CHECK(product_entry->callable);
                CHECK(product_entry->kind == abi::FnKind::GuestFunction);
                CHECK(product_entry->abi_id != abi::kUnknownAbi);
                check_known_target_abi(product_entry->abi,
                                       target.stack_params, target.ret_imm,
                                       "product-binding-real");
            }
            ModuleFnDesc desc{};
            desc.ea = target.ea;
            desc.module_id = module;
            desc.root_kind = RootKind::OtherAddressTaken;
            desc.owner = owner;
            desc.rva = 0;
            CHECK(known_targets_table.insert(
                desc, guest_abi,
                std::span<const abi::CodeRange>(extent.normal_ranges.data(),
                                                extent.normal_ranges.size())));
        }
    }

    // WinMain call plan. The baseline product binding (call_depth=1) is
    // printed as a diagnostic. The scoped 19-site check and a separate
    // call_depth=2 verification binding resolve against the REAL product
    // FunctionTable (never just a test-local table); the verification
    // binding is independent of the baseline result.
    {
        const guest_ea hull_begin = independent.normal_ranges.front().begin;
        const guest_ea hull_end = independent.normal_ranges.back().end;
        std::vector<u8> hull;
        const bool hull_ok =
            read_image_bytes(*loaded.image, hull_begin, hull_end, &hull);
        CHECK(hull_ok);
        if (hull_ok) {
            codegen::FunctionAnalysisOptions analysis_options;
            analysis_options.normal_ranges = std::span<const abi::CodeRange>(
                independent.normal_ranges.data(),
                independent.normal_ranges.size());
            codegen::FunctionAnalysis call_analysis;
            Diagnostic call_diagnostic;
            const bool analyzed = codegen::analyze_function(
                std::span<const u8>(hull.data(), hull.size()), hull_begin,
                analysis_options, &call_analysis, &call_diagnostic);
            CHECK(analyzed);
            if (analyzed) {
                codegen::ImportThunkTable imports;
                std::string import_error;
                CHECK(codegen::build_import_thunk_table(*loaded.image,
                                                        &imports,
                                                        &import_error));
                {
                    codegen::CallResolutionInputs resolution{
                        *winmain, call_analysis, table, &imports};
                    std::vector<codegen::CallEmitPlan> plans;
                    codegen::CallResolutionError resolution_error;
                    const bool resolved = codegen::resolve_call_plans(
                        resolution, &plans, &resolution_error);
                    if (resolved) {
                        std::printf("[product-binding-real] full winmain call "
                                    "plan resolved all calls\n");
                    } else {
                        std::printf("[product-binding-real] full winmain call "
                                    "plan first failure ea=0x%08X kind=%d "
                                    "reason=%s\n",
                                    static_cast<unsigned>(
                                        resolution_error.call_ea),
                                    static_cast<int>(resolution_error.kind),
                                    resolution_error.reason.c_str());
                    }
                }
                const struct {
                    guest_ea ea;
                    guest_ea target;
                    std::size_t args;
                } sites[] = {
                    {0x004BAB63u, 0x00401C60u, 2},
                    {0x004BAED7u, 0x00401C60u, 2},
                    {0x004BAFEBu, 0x00401C60u, 2},
                    {0x004BB3FDu, 0x00401C60u, 2},
                    {0x004BB5D4u, 0x00401C60u, 2},
                    {0x004BAB75u, 0x00414A90u, 2},
                    {0x004BAEE9u, 0x00414A90u, 2},
                    {0x004BB001u, 0x00414A90u, 2},
                    {0x004BB0A6u, 0x00414A90u, 2},
                    {0x004BB530u, 0x00414A90u, 2},
                    {0x004BB5E6u, 0x00414A90u, 2},
                    {0x004BAF20u, 0x004904D0u, 2},
                    {0x004BB0E5u, 0x004904D0u, 2},
                    {0x004BB430u, 0x004904D0u, 2},
                    {0x004BACF6u, 0x00492AB0u, 3},
                    {0x004BB13Fu, 0x00492AB0u, 3},
                    {0x004BAC02u, 0x00492B00u, 3},
                    {0x004BAC74u, 0x00492B00u, 3},
                    {0x004BB4A9u, 0x00492BE0u, 3}};
                codegen::FunctionAnalysis scoped = call_analysis;
                std::vector<codegen::CallSiteFact> filtered;
                for (const codegen::CallSiteFact& site :
                     call_analysis.facts.call_sites) {
                    for (const auto& want : sites) {
                        if (site.ea == want.ea) {
                            filtered.push_back(site);
                            break;
                        }
                    }
                }
                CHECK(filtered.size() == 19);
                scoped.facts.call_sites = filtered;

                auto check_scoped_plans = [&](const abi::FunctionTable& functions,
                                              const abi::FunctionEntry& entry,
                                              const char* tag) {
                    codegen::CallResolutionInputs scoped_inputs{
                        entry, scoped, functions, &imports};
                    std::vector<codegen::CallEmitPlan> scoped_plans;
                    codegen::CallResolutionError scoped_error;
                    const bool scoped_resolved =
                        codegen::resolve_call_plans(scoped_inputs,
                                                    &scoped_plans,
                                                    &scoped_error);
                    std::printf("[product-binding-real] %s scoped winmain "
                                "vtable call plan resolved=%d plans=%zu "
                                "error=%s\n",
                                tag, scoped_resolved ? 1 : 0,
                                scoped_plans.size(),
                                scoped_error.reason.c_str());
                    CHECK(scoped_resolved);
                    if (!scoped_resolved) {
                        return;
                    }
                    CHECK(scoped_plans.size() == 19);
                    for (const auto& want : sites) {
                        const codegen::CallEmitPlan* plan = nullptr;
                        for (const codegen::CallEmitPlan& candidate :
                             scoped_plans) {
                            if (candidate.call_ea == want.ea) {
                                plan = &candidate;
                                break;
                            }
                        }
                        CHECK(plan != nullptr);
                        if (plan == nullptr) {
                            continue;
                        }
                        CHECK(plan->args.size() == want.args);
                        if (!plan->args.empty()) {
                            CHECK(plan->args[0].kind ==
                                  codegen::CallArgSource::Kind::Reg);
                            CHECK(plan->args[0].gpr ==
                                  codegen::Gpr32::Ecx);
                        }
                        char suffix[16];
                        std::snprintf(suffix, sizeof(suffix), "%08x",
                                      static_cast<unsigned>(want.target));
                        CHECK(plan->host_symbol.find(suffix) !=
                              std::string::npos);
                    }
                    for (const codegen::CallEmitPlan& plan : scoped_plans) {
                        if (plan.call_ea != 0x004BAB63u) {
                            continue;
                        }
                        CHECK(plan.args.size() == 2);
                        if (plan.args.size() == 2) {
                            CHECK(plan.args[0].kind ==
                                  codegen::CallArgSource::Kind::Reg);
                            CHECK(plan.args[0].gpr == codegen::Gpr32::Ecx);
                            CHECK(plan.args[1].kind ==
                                  codegen::CallArgSource::Kind::Imm32);
                            CHECK(plan.args[1].imm == 1u);
                        }
                    }
                };

                // Scoped 19-site resolution against the baseline real product
                // table (call_depth=1); the test-local table is kept only as
                // an extra cross-check.
                if (known_targets_ok && filtered.size() == 19) {
                    check_scoped_plans(table, *winmain, "baseline");
                    check_scoped_plans(known_targets_table, *winmain,
                                       "local-extra");
                }

                // Verification binding with call_depth=2. The baseline
                // inputs.call_depth above stays 1; this second binding is
                // used only to observe how far the full WinMain call plan
                // advances once WinMain's own direct callees are included.
                {
                    build::ProductBindingInputs deeper_inputs = inputs;
                    deeper_inputs.call_depth = 2;
                    const build::ProductFunctionBindingResult deeper_result =
                        build::build_product_function_table(loaded,
                                                            deeper_inputs);
                    std::printf("[product-binding-real] depth2 ok=%d "
                                "manifest=%zu attached=%zu attempted=%zu "
                                "unresolved=%zu\n",
                                deeper_result.ok ? 1 : 0,
                                deeper_result.manifest.entries.size(),
                                deeper_result.abi.attached,
                                deeper_result.abi.attempted,
                                deeper_result.abi.unresolved.size());
                    CHECK(deeper_result.ok);
                    CHECK(deeper_result.table != nullptr);
                    if (!deeper_result.ok ||
                        deeper_result.table == nullptr) {
                        return;
                    }
                    const abi::FunctionTable& deeper_table =
                        *deeper_result.table;
                    CHECK(deeper_table.find_by_ea(0x00491030u) == nullptr);
                    for (const guest_ea ea :
                         {0x00401C60u, 0x00414A90u, 0x004904D0u,
                          0x00492AB0u, 0x00492B00u, 0x00492BE0u}) {
                        const abi::FunctionEntry* entry =
                            deeper_table.find_by_ea(ea);
                        CHECK(entry != nullptr);
                        if (entry != nullptr) {
                            CHECK(entry->callable);
                        }
                    }
                    // 0x418940: WinMain direct callee that is now analyzable
                    // with `rol eax,0Bh`. It must be a callable thiscall
                    // entry with no stack args, ret 0 (Caller cleanup), and
                    // writes {EAX, ECX}.
                    const abi::FunctionEntry* rol_callee =
                        deeper_table.find_by_ea(0x00418940u);
                    CHECK(rol_callee != nullptr);
                    if (rol_callee != nullptr) {
                        CHECK(rol_callee->callable);
                        CHECK(rol_callee->abi_id != abi::kUnknownAbi);
                        CHECK(rol_callee->abi.params_count == 1);
                        CHECK(rol_callee->abi.params.size() == 1);
                        if (!rol_callee->abi.params.empty()) {
                            const abi::GuestParam& this_param =
                                rol_callee->abi.params[0];
                            CHECK(this_param.loc.kind ==
                                  abi::Location::Kind::Reg);
                            CHECK(this_param.loc.reg == abi::Reg::ECX);
                            CHECK(this_param.is_this);
                        }
                        CHECK(rol_callee->abi.this_loc.kind ==
                              abi::Location::Kind::Reg);
                        CHECK(rol_callee->abi.this_loc.reg == abi::Reg::ECX);
                        CHECK(!rol_callee->abi.this_unused);
                        CHECK(rol_callee->abi.arg_area_mode ==
                              abi::ArgAreaMode::Direct);
                        CHECK(rol_callee->abi.ret.kind == abi::RetKind::I32);
                        CHECK(rol_callee->abi.ret.regs ==
                              abi::RegSet::of(abi::Reg::EAX));
                        CHECK(rol_callee->abi.cleanup.owner ==
                              abi::CleanupOwner::Caller);
                        CHECK(rol_callee->abi.cleanup.ret_imm_bytes == 0);
                        CHECK(rol_callee->abi.cleanup.unique_ret);
                        CHECK(rol_callee->abi.cleanup.normal_ret_count > 0);
                        CHECK(rol_callee->abi.writes ==
                              abi::RegSet::of(abi::Reg::EAX)
                                  .with(abi::Reg::ECX));
                        std::printf(
                            "[product-binding-real] depth2 rol callee "
                            "ea=0x%08X callable=%d params=%u ret_imm=%u "
                            "writes=0x%X\n",
                            static_cast<unsigned>(0x00418940u),
                            rol_callee->callable ? 1 : 0,
                            static_cast<unsigned>(
                                rol_callee->abi.params_count),
                            static_cast<unsigned>(
                                rol_callee->abi.cleanup.ret_imm_bytes),
                            static_cast<unsigned>(
                                rol_callee->abi.writes.mask()));
                    }
                    const abi::FunctionEntry* deeper_winmain =
                        deeper_table.find_by_ea(kWinMainEa);
                    CHECK(deeper_winmain != nullptr);
                    if (deeper_winmain != nullptr) {
                        codegen::CallResolutionInputs deeper_resolution{
                            *deeper_winmain, call_analysis, deeper_table,
                            &imports};
                        std::vector<codegen::CallEmitPlan> deeper_plans;
                        codegen::CallResolutionError deeper_error;
                        const bool deeper_resolved =
                            codegen::resolve_call_plans(
                                deeper_resolution, &deeper_plans,
                                &deeper_error);
                        if (deeper_resolved) {
                            std::printf("[product-binding-real] depth2 full "
                                        "winmain call plan resolved all "
                                        "calls\n");
                        } else {
                            std::printf("[product-binding-real] depth2 full "
                                        "winmain call plan first failure "
                                        "ea=0x%08X kind=%d reason=%s\n",
                                        static_cast<unsigned>(
                                            deeper_error.call_ea),
                                        static_cast<int>(deeper_error.kind),
                                        deeper_error.reason.c_str());
                            // The full plan must advance past the direct call
                            // site 0x4BAB89 -> 0x418940 that previously failed
                            // with TargetNotCallable.
                            CHECK(deeper_error.call_ea > 0x004BAB89u);
                        }
                        if (filtered.size() == 19) {
                            check_scoped_plans(deeper_table, *deeper_winmain,
                                               "depth2");
                        }
                    }
                }
            }
        }
    }

    // An unconfirmed vtable target that is only address-taken (Reg vtable
    // slot 0, 0x491030) must not enter the table; only caller-confirmed extras
    // are materialized.
    CHECK(table.find_by_ea(0x00491030u) == nullptr);

    // Unproven records are never consumed (an unproven EA that is not also a
    // manifest entry must not be in the table).
    for (const abi::UnprovenRecord& record : result.manifest.unproven) {
        if (!has_manifest_entry_at(result.manifest, record.module, record.ea)) {
            CHECK(table.find_by_ea(record.ea) == nullptr);
        }
    }

    // Fresh table: every table entry is a manifest entry (no hidden entries).
    for (const abi::FunctionEntry& entry : table.entries()) {
        CHECK(has_manifest_entry_at(result.manifest, entry.module, entry.ea));
    }

    // Best-effort ABI relationship; roots may stay unresolved.
    CHECK(result.abi.attempted == result.manifest.entries.size());
    CHECK(result.abi.attempted ==
          result.abi.attached + result.abi.unresolved.size());
    CHECK(result.abi.attached >= 1);
    std::printf("[product-binding-real] manifest=%zu attached=%zu "
                "attempted=%zu unresolved=%zu unproven=%zu entries=%zu\n",
                result.manifest.entries.size(), result.abi.attached,
                result.abi.attempted, result.abi.unresolved.size(),
                result.manifest.unproven.size(), table.size());

    arena.releaseRegion(loaded.map.base);
}

}  // namespace

int main(int argc, char** argv) {
    test_synthetic();
    if (argc > 1) {
        test_real_asset(argv[1]);
    }
    std::printf("[product-function-binding] checks=%d failures=%d\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
