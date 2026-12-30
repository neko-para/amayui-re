// ABI-only prototype over the real AGE image.
//
// Flow: PE load -> function discovery (S2 direct-call/jmp candidates) ->
// function extent recovery -> unified analysis (decode + instruction facts) ->
// AbiFacts projection -> generic ABI inference -> typed signature/ABI facts
// report. No function body is generated, no x86 state C++ is emitted, and no
// static indirect/vtable target resolution is used.
//
// Seed: WinMain@16 (0x004BA890) plus its direct callees (closure depth 1).
// Function bodies/callees are discovered from the analyzer's call-site facts,
// not from a hand-written function list. The seed label is diagnostic only.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "abi/abi_inference.h"
#include "abi/abi_model.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "analysis/function_discovery.h"
#include "analysis/thunk_classification.h"
#include "analysis/abi_facts.h"
#include "analysis/analysis_projection.h"
#include "analysis/decode.h"
#include "analysis/function_extent.h"
#include "analysis/ir.h"
#include "analysis/validator.h"
#include "loader/pe_image.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::analysis;
using namespace age::engine::codegen;
using namespace age::engine::loader;

constexpr guest_ea kDefaultSeed = 0x004BA890u;
constexpr ModuleId kModuleId = 1;
constexpr const char* kSeedLabel = "WinMain@16";

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

std::string hex_ea(guest_ea value) { return hex32(static_cast<u32>(value)); }

std::string hex_bytes(const u8* data, const std::size_t count) {
    std::string out;
    char buffer[4];
    for (std::size_t i = 0; i < count; ++i) {
        if (i != 0) {
            out.push_back(' ');
        }
        std::snprintf(buffer, sizeof(buffer), "%02X",
                      static_cast<unsigned>(data[i]));
        out += buffer;
    }
    return out;
}

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04X",
                                  static_cast<unsigned>(ch));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

std::string jstr(std::string_view text) {
    return "\"" + json_escape(text) + "\"";
}

using AbiReg = age::engine::abi::Reg;

const char* reg_name(AbiReg reg) {
    switch (reg) {
        case AbiReg::EAX: return "EAX";
        case AbiReg::ECX: return "ECX";
        case AbiReg::EDX: return "EDX";
        case AbiReg::EBX: return "EBX";
        case AbiReg::ESP: return "ESP";
        case AbiReg::EBP: return "EBP";
        case AbiReg::ESI: return "ESI";
        case AbiReg::EDI: return "EDI";
        case AbiReg::ST0: return "ST0";
        case AbiReg::XMM0: return "XMM0";
        case AbiReg::NONE: return "NONE";
    }
    return "?";
}

std::vector<AbiReg> regs_list(const RegSet& set) {
    std::vector<AbiReg> out;
    for (u32 i = 0; i < static_cast<u32>(AbiReg::NONE); ++i) {
        const AbiReg reg = static_cast<AbiReg>(i);
        if (set.contains(reg)) {
            out.push_back(reg);
        }
    }
    return out;
}

std::string regs_text(const RegSet& set) {
    std::string out;
    for (const AbiReg reg : regs_list(set)) {
        if (!out.empty()) {
            out += ",";
        }
        out += reg_name(reg);
    }
    return out;
}

std::string regs_json(const RegSet& set) {
    std::string out = "[";
    bool first = true;
    for (const AbiReg reg : regs_list(set)) {
        if (!first) {
            out += ", ";
        }
        first = false;
        out += jstr(reg_name(reg));
    }
    out += "]";
    return out;
}

const char* abi_class_name(AbiClass cls) {
    switch (cls) {
        case AbiClass::I32: return "I32";
        case AbiClass::I64: return "I64";
        case AbiClass::F32: return "F32";
        case AbiClass::F64: return "F64";
        case AbiClass::V128: return "V128";
        case AbiClass::ByvalAggregate: return "ByvalAggregate";
        case AbiClass::VarargBlock: return "VarargBlock";
        case AbiClass::VaListPtr: return "VaListPtr";
        case AbiClass::SretPtr: return "SretPtr";
        case AbiClass::Unknown: return "Unknown";
    }
    return "?";
}

const char* ret_kind_name(RetKind kind) {
    switch (kind) {
        case RetKind::Void: return "Void";
        case RetKind::I32: return "I32";
        case RetKind::I64: return "I64";
        case RetKind::F32: return "F32";
        case RetKind::F64: return "F64";
        case RetKind::V128: return "V128";
        case RetKind::OtherRegs: return "OtherRegs";
        case RetKind::Sret: return "Sret";
    }
    return "?";
}

const char* cleanup_owner_name(CleanupOwner owner) {
    switch (owner) {
        case CleanupOwner::Unknown: return "Unknown";
        case CleanupOwner::Caller: return "Caller";
        case CleanupOwner::Callee: return "Callee";
    }
    return "?";
}

const char* arg_area_mode_name(ArgAreaMode mode) {
    switch (mode) {
        case ArgAreaMode::Direct: return "Direct";
        case ArgAreaMode::InMemory: return "InMemory";
    }
    return "?";
}

const char* location_kind_name(Location::Kind kind) {
    switch (kind) {
        case Location::Kind::None: return "None";
        case Location::Kind::Reg: return "Reg";
        case Location::Kind::RegPair: return "RegPair";
        case Location::Kind::Stack: return "Stack";
        case Location::Kind::VarargSlot: return "VarargSlot";
        case Location::Kind::SretPtr: return "SretPtr";
        case Location::Kind::OutSlot: return "OutSlot";
    }
    return "?";
}

const char* stack_base_model_name(StackBaseModel model) {
    switch (model) {
        case StackBaseModel::NoStackAccess: return "NoStackAccess";
        case StackBaseModel::Unknown: return "Unknown";
        case StackBaseModel::EbpFrame: return "EbpFrame";
    }
    return "?";
}

const char* slot_definition_source_name(SlotDefinitionSource source) {
    switch (source) {
        case SlotDefinitionSource::CallerEntry: return "CallerEntry";
        case SlotDefinitionSource::ExplicitWrite: return "ExplicitWrite";
        case SlotDefinitionSource::CallMayWrite: return "CallMayWrite";
        case SlotDefinitionSource::MemoryMayWrite: return "MemoryMayWrite";
        case SlotDefinitionSource::Unknown: return "Unknown";
    }
    return "?";
}

const char* call_target_kind_name(CallTargetKind kind) {
    switch (kind) {
        case CallTargetKind::Direct: return "Direct";
        case CallTargetKind::Register: return "Register";
        case CallTargetKind::Memory: return "Memory";
    }
    return "?";
}

const char* call_arg_kind_name(CallArgFact::Kind kind) {
    switch (kind) {
        case CallArgFact::Kind::Gpr: return "Gpr";
        case CallArgFact::Kind::Imm32: return "Imm32";
        case CallArgFact::Kind::StackArg: return "StackArg";
    }
    return "?";
}

const char* gap_kind_name(FunctionExtentGapKind kind) {
    switch (kind) {
        case FunctionExtentGapKind::IndirectJmp: return "IndirectJmp";
        case FunctionExtentGapKind::UnsupportedControlFlow: return "UnsupportedControlFlow";
        case FunctionExtentGapKind::DecodeFailed: return "DecodeFailed";
        case FunctionExtentGapKind::OverlappingInstruction: return "OverlappingInstruction";
        case FunctionExtentGapKind::TargetNotExecutable: return "TargetNotExecutable";
        case FunctionExtentGapKind::FallthroughNotExecutable: return "FallthroughNotExecutable";
        case FunctionExtentGapKind::TargetBeforeEntry: return "TargetBeforeEntry";
        case FunctionExtentGapKind::EdgeIntoNonNormalWindow: return "EdgeIntoNonNormalWindow";
        case FunctionExtentGapKind::ConditionalBranchToOtherFunction: return "ConditionalBranchToOtherFunction";
        case FunctionExtentGapKind::FallthroughIntoOtherFunction: return "FallthroughIntoOtherFunction";
    }
    return "?";
}

std::string diag_summary(const Diagnostic& diag) {
    std::string out = diag.code;
    if (!diag.phase.empty()) {
        out = diag.phase + "/" + out;
    }
    if (diag.form.has_value() && !diag.form->empty()) {
        out += "[" + *diag.form + "]";
    }
    if (!diag.reason.empty()) {
        out += ": " + diag.reason;
    }
    return out;
}

std::string diag_json(const Diagnostic& diag) {
    std::string out = "{";
    out += "\"phase\": " + jstr(diag.phase);
    out += ", \"code\": " + jstr(diag.code);
    out += ", \"severity\": " + jstr(diag.severity);
    out += ", \"module\": " + jstr(diag.module);
    out += ", \"fn_ea\": ";
    out += diag.fn_ea.has_value() ? jstr(hex_ea(*diag.fn_ea)) : "null";
    out += ", \"insn_ea\": ";
    out += diag.insn_ea.has_value() ? jstr(hex_ea(*diag.insn_ea)) : "null";
    out += ", \"mnemonic\": ";
    out += diag.mnemonic.has_value() ? jstr(*diag.mnemonic) : "null";
    out += ", \"form\": ";
    out += diag.form.has_value() ? jstr(*diag.form) : "null";
    out += ", \"reason\": " + jstr(diag.reason);
    out += "}";
    return out;
}

std::string location_json(const Location& loc) {
    std::string out = "{";
    out += "\"kind\": " + jstr(location_kind_name(loc.kind));
    out += ", \"reg\": " + jstr(reg_name(loc.reg));
    out += ", \"reg_hi\": " + jstr(reg_name(loc.reg_hi));
    out += ", \"reg_width\": " + std::to_string(loc.reg_width);
    out += ", \"stack_off\": " + std::to_string(loc.stack_off);
    out += ", \"size\": " + std::to_string(loc.size);
    out += "}";
    return out;
}

std::string param_type_text(const GuestParam& param) {
    switch (param.cls) {
        case AbiClass::I32: return "int32_t";
        case AbiClass::I64: return "int64_t";
        case AbiClass::F32: return "float";
        case AbiClass::F64: return "double";
        case AbiClass::V128: return "v128";
        case AbiClass::ByvalAggregate:
            return "byval_" + std::to_string(param.size) + "bytes";
        case AbiClass::VarargBlock: return "vararg_block";
        case AbiClass::VaListPtr: return "va_list_ptr";
        case AbiClass::SretPtr: return "sret_ptr";
        case AbiClass::Unknown: return "abi_unknown";
    }
    return "abi_unknown";
}

std::string return_type_text(const ReturnDesc& ret) {
    switch (ret.kind) {
        case RetKind::Void: return "void";
        case RetKind::I32: return "int32_t";
        case RetKind::I64: return "int64_t";
        case RetKind::F32: return "float";
        case RetKind::F64: return "double";
        case RetKind::V128: return "v128";
        case RetKind::OtherRegs: return "abi_other_regs";
        case RetKind::Sret: return "sret";
    }
    return "abi_unknown";
}

std::string format_signature(const GuestAbi& abi, guest_ea entry) {
    std::string out = return_type_text(abi.ret);
    char name[32];
    std::snprintf(name, sizeof(name), "guest_fn_%08X", static_cast<unsigned>(entry));
    out += " ";
    out += name;
    out += "(";
    bool first = true;
    for (const GuestParam& param : abi.params) {
        if (!first) {
            out += ", ";
        }
        first = false;
        out += param_type_text(param);
        if (param.is_this) {
            out += " this";
        } else {
            out += " p";
            out += std::to_string(param.index);
        }
    }
    out += ")";
    out += " /* body-inferred; cleanup=";
    out += cleanup_owner_name(abi.cleanup.owner);
    if (abi.cleanup.ret_imm_bytes != 0) {
        out += ", ret_imm=";
        out += std::to_string(abi.cleanup.ret_imm_bytes);
    }
    out += " */";
    return out;
}

std::string abi_json(const GuestAbi& abi, guest_ea entry) {
    std::string out = "{";
    out += "\"status\": \"body_inferred\"";
    out += ", \"confirmation\": \"none (body only; no call-site/interface confirmation)\"";
    out += ", \"typed_signature\": " + jstr(format_signature(abi, entry));
    out += ", \"arg_area_mode\": " + jstr(arg_area_mode_name(abi.arg_area_mode));
    out += ", \"this_unused\": ";
    out += abi.this_unused ? "true" : "false";
    out += ", \"this_loc\": " + location_json(abi.this_loc);
    out += ", \"params_count\": " + std::to_string(abi.params_count);
    out += ", \"params\": [";
    for (std::size_t i = 0; i < abi.params.size(); ++i) {
        const GuestParam& param = abi.params[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{";
        out += "\"index\": " + std::to_string(param.index);
        out += ", \"cls\": " + jstr(abi_class_name(param.cls));
        out += ", \"size\": " + std::to_string(param.size);
        out += ", \"is_this\": ";
        out += param.is_this ? "true" : "false";
        out += ", \"loc\": " + location_json(param.loc);
        out += "}";
    }
    out += "]";
    out += ", \"ret\": {";
    out += "\"kind\": " + jstr(ret_kind_name(abi.ret.kind));
    out += ", \"value_cls\": " + jstr(abi_class_name(abi.ret.value_cls));
    out += ", \"regs\": " + regs_json(abi.ret.regs);
    out += ", \"width_bits\": " + std::to_string(abi.ret.width_bits);
    out += "}";
    out += ", \"cleanup\": {";
    out += "\"owner\": " + jstr(cleanup_owner_name(abi.cleanup.owner));
    out += ", \"ret_imm_bytes\": " + std::to_string(abi.cleanup.ret_imm_bytes);
    out += ", \"unique_ret\": ";
    out += abi.cleanup.unique_ret ? "true" : "false";
    out += ", \"normal_ret_count\": ";
    out += std::to_string(abi.cleanup.normal_ret_count);
    out += "}";
    out += ", \"writes\": " + regs_json(abi.writes);
    out += "}";
    return out;
}

struct FunctionRecord {
    enum class EntryClass : u8 { Body, ImportThunk };

    guest_ea entry = 0;
    std::string role;
    bool s2_candidate = false;

    EntryClass entry_class = EntryClass::Body;
    ThunkClassification thunk;  // valid iff entry_class == ImportThunk

    bool extent_ok = false;
    std::string extent_error;
    FunctionExtent extent;

    bool hull_ok = false;
    std::string hull_error;

    bool analysis_ok = false;
    Diagnostic analysis_diag;
    std::size_t decoded_insns = 0;
    std::size_t fallback_decode_failures = 0;
    bool fallback_decode_used = false;

    bool facts_ok = false;
    AbiFacts facts;

    bool abi_ok = false;
    GuestAbi abi;
    Diagnostic abi_diag;

    std::vector<guest_ea> direct_call_targets;
};

bool is_executable_ea(const PeImage& image, guest_ea ea) {
    if (ea < image.image_base) {
        return false;
    }
    const u64 rva64 = static_cast<u64>(ea) - image.image_base;
    if (rva64 >= static_cast<u64>(image.size_of_image) ||
        rva64 > 0xFFFFFFFFull) {
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    const u32 within = rva - section->va;
    const u32 visible = std::min(section->raw_size, section->vsize);
    return within < visible;
}

bool build_hull(const PeImage& image, guest_ea entry,
                const std::vector<CodeRange>& ranges,
                std::vector<u8>* out, std::string* error) {
    if (ranges.empty()) {
        *error = "no normal ranges";
        return false;
    }
    const guest_ea start = ranges.front().begin;
    const guest_ea end = ranges.back().end;
    if (start != entry) {
        *error = "first normal range does not begin at the function entry";
        return false;
    }
    if (end < start) {
        *error = "range end precedes entry";
        return false;
    }
    out->assign(static_cast<std::size_t>(end - start), 0);
    for (const CodeRange& range : ranges) {
        if (range.end <= range.begin || range.begin < start || range.end > end) {
            *error = "invalid normal range";
            return false;
        }
        for (u64 ea64 = range.begin; ea64 < range.end; ++ea64) {
            const guest_ea ea = static_cast<guest_ea>(ea64);
            if (ea < image.image_base) {
                *error = "range address below image base";
                return false;
            }
            const u64 rva64 = static_cast<u64>(ea) - image.image_base;
            if (rva64 >= static_cast<u64>(image.size_of_image) ||
                rva64 > 0xFFFFFFFFull) {
                *error = "range address outside image";
                return false;
            }
            const u32 rva = static_cast<u32>(rva64);
            const PeSection* section = image.section_of_rva(rva);
            if (section == nullptr || !section->executable()) {
                *error = "range address is not in an executable section";
                return false;
            }
            const u32 within = rva - section->va;
            const u32 visible = std::min(section->raw_size, section->vsize);
            if (within >= visible) {
                *error = "range address is not raw-backed";
                return false;
            }
            u32 file_offset = 0;
            if (!image.rva_to_file_offset(rva, &file_offset) ||
                file_offset >= image.bytes.size()) {
                *error = "cannot map range RVA to file bytes";
                return false;
            }
            (*out)[static_cast<std::size_t>(ea - start)] =
                image.bytes[file_offset];
        }
    }
    return true;
}

void add_unique(std::vector<guest_ea>* values, guest_ea value) {
    if (std::find(values->begin(), values->end(), value) == values->end()) {
        values->push_back(value);
    }
}

FunctionRecord process_function(const PeImage& image, guest_ea entry,
                                const std::vector<guest_ea>& other_entries,
                                std::string role) {
    FunctionRecord record;
    record.entry = entry;
    record.role = std::move(role);

    // Structural classification before extent/analysis: an import thunk is a
    // single `jmp dword ptr [PE import slot]`, not an ordinary body. It is
    // reported separately with no extent/ABI facts (and no typed ABI).
    ThunkClassification thunk = classify_import_thunk(image, entry);
    if (thunk.kind != ThunkKind::None) {
        record.entry_class = FunctionRecord::EntryClass::ImportThunk;
        record.thunk = std::move(thunk);
        record.decoded_insns = 1;
        return record;
    }

    FunctionExtentInputs inputs;
    inputs.other_function_entries = std::span<const guest_ea>(
        other_entries.data(), other_entries.size());
    std::vector<FunctionExtentWindow> no_windows;
    inputs.non_normal_windows = std::span<const FunctionExtentWindow>(
        no_windows.data(), no_windows.size());

    std::string extent_error;
    if (!recover_function_extent(image, kModuleId, entry, inputs,
                                 &record.extent, &extent_error)) {
        record.extent_ok = false;
        record.extent_error = extent_error;
        return record;
    }
    record.extent_ok = true;
    record.extent_error = extent_error;

    std::vector<u8> hull;
    if (!build_hull(image, entry, record.extent.normal_ranges, &hull,
                    &record.hull_error)) {
        record.hull_ok = false;
        return record;
    }
    record.hull_ok = true;

    FunctionAnalysis analysis;
    Diagnostic analysis_diag;
    FunctionAnalysisOptions options;
    options.normal_ranges = std::span<const CodeRange>(
        record.extent.normal_ranges.data(),
        record.extent.normal_ranges.size());
    options.non_normal_ranges = std::span<const EhFactsExclusion>();

    if (analyze_function(std::span<const u8>(hull.data(), hull.size()), entry,
                         options, &analysis, &analysis_diag)) {
        record.analysis_ok = true;
        record.decoded_insns = analysis.insns.size();
        record.facts = abi_facts_from_analysis(analysis);
        record.facts_ok = true;
        for (const CallSiteFact& site : record.facts.call_sites) {
            if (site.kind == CallTargetKind::Direct &&
                is_executable_ea(image, site.target_ea)) {
                add_unique(&record.direct_call_targets, site.target_ea);
            }
        }
        Diagnostic abi_diag;
        GuestAbi abi;
        if (infer_generic_abi_from_facts(
                record.facts, entry, EcxRolePolicy::AutoFromFacts,
                EcxRole::NotAParameter, &abi, &abi_diag)) {
            record.abi_ok = true;
            record.abi = std::move(abi);
        } else {
            record.abi_ok = false;
            record.abi_diag = std::move(abi_diag);
        }
        return record;
    }

    record.analysis_ok = false;
    record.analysis_diag = std::move(analysis_diag);
    record.fallback_decode_used = true;

    // Fallback: decode the recovered normal ranges linearly so the report can
    // still say how much code was decoded and which direct call targets the
    // seed body names. No instruction classification or ABI facts are invented.
    for (const CodeRange& range : record.extent.normal_ranges) {
        guest_ea ea = range.begin;
        while (ea < range.end) {
            const std::size_t offset = static_cast<std::size_t>(ea - entry);
            const std::size_t available =
                static_cast<std::size_t>(range.end - ea);
            if (offset >= hull.size() || available > hull.size() - offset) {
                ++record.fallback_decode_failures;
                break;
            }
            const DecodeResult decoded = decode_instruction(
                std::span<const u8>(hull.data() + offset, available), ea);
            if (!decoded.ok()) {
                ++record.fallback_decode_failures;
                break;
            }
            ++record.decoded_insns;
            if (decoded.insn->flow == FlowClass::Call &&
                decoded.insn->branch == BranchKind::Direct &&
                decoded.insn->branch_target.has_value() &&
                is_executable_ea(image, *decoded.insn->branch_target)) {
                add_unique(&record.direct_call_targets,
                           *decoded.insn->branch_target);
            }
            if (decoded.insn->length == 0) {
                break;
            }
            ea += decoded.insn->length;
        }
    }
    return record;
}

struct BindingInfo {
    std::string status;
    std::string signature;
    std::string target_abi_diagnostic;
    bool import_target = false;
    std::string import_dll;
    std::string import_name;
    bool import_by_ordinal = false;
    u16 import_ordinal = 0;
    guest_ea iat_slot_ea = 0;
    u32 iat_slot_rva = 0;
};

BindingInfo bind_call_target(const CallSiteFact& site,
                            const std::map<guest_ea, const FunctionRecord*>& records) {
    BindingInfo info;
    if (site.kind != CallTargetKind::Direct) {
        info.status = "unresolved_indirect";
        return info;
    }
    const auto it = records.find(site.target_ea);
    if (it == records.end()) {
        info.status = "outside_seed_closure";
        return info;
    }
    const FunctionRecord& target = *it->second;
    if (target.entry_class == FunctionRecord::EntryClass::ImportThunk) {
        const ImportThunkFact& fact = target.thunk.import;
        info.status = "import_thunk";
        info.import_target = true;
        info.import_dll = fact.dll_name;
        info.import_name = fact.key.name;
        info.import_by_ordinal = fact.key.by_ordinal;
        info.import_ordinal = fact.key.ordinal;
        info.iat_slot_ea = fact.iat_slot_ea;
        info.iat_slot_rva = fact.iat_slot_rva;
        // No signature/ABI is modeled for import thunks.
        return info;
    }
    if (target.abi_ok) {
        info.status = "body_inferred_signature";
        info.signature = format_signature(target.abi, target.entry);
    } else {
        info.status = "target_abi_failed";
        info.target_abi_diagnostic = target.abi_diag.code;
        if (target.abi_diag.form.has_value()) {
            info.target_abi_diagnostic += "[" + *target.abi_diag.form + "]";
        }
        if (!target.abi_diag.reason.empty()) {
            info.target_abi_diagnostic += ": " + target.abi_diag.reason;
        }
    }
    return info;
}

std::string import_symbol_text(const BindingInfo& binding) {
    std::string out = binding.import_dll + "!";
    if (binding.import_by_ordinal) {
        out += "#" + std::to_string(binding.import_ordinal);
    } else {
        out += binding.import_name;
    }
    out += " slot=" + hex_ea(binding.iat_slot_ea);
    return out;
}

std::string import_symbol_text(const ImportThunkFact& fact) {
    std::string out = fact.dll_name + "!";
    if (fact.key.by_ordinal) {
        out += "#" + std::to_string(fact.key.ordinal);
    } else {
        out += fact.key.name;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Independent import-thunk guard. This deliberately does NOT call
// classify_import_thunk or the decoder: it re-derives the predicate from the
// PE raw bytes and PeImage::imports only, and cross-checks the report's
// classification, slot and bytes for every closure entry. A disagreement prints
// IMPORT_THUNK_CLASSIFICATION_MISMATCH and makes the process exit non-zero.

struct IndependentImportThunkCheck {
    bool is_import_thunk = false;
    u32 slot_ea = 0;
    u32 slot_rva = 0;
    std::array<u8, 6> bytes{};
    const ImportSlot* slot = nullptr;
    std::string detail;
};

bool independent_executable_raw_region(const PeImage& image,
                                       guest_ea address, std::size_t* offset,
                                       std::size_t* available) {
    if (address < image.image_base) {
        return false;
    }
    const u64 rva64 = static_cast<u64>(address) - image.image_base;
    if (rva64 > 0xFFFFFFFFull) {
        return false;
    }
    const u32 rva = static_cast<u32>(rva64);
    const PeSection* section = image.section_of_rva(rva);
    if (section == nullptr || !section->executable()) {
        return false;
    }
    const u64 delta = rva64 - section->va;
    if (delta >= section->raw_size) {
        return false;
    }
    const u64 span = std::min<u64>(section->vsize, section->raw_size);
    if (delta >= span) {
        return false;
    }
    const u64 file_offset = static_cast<u64>(section->raw_offset) + delta;
    if (file_offset >= image.bytes.size()) {
        return false;
    }
    u64 count = std::min<u64>(span - delta, image.bytes.size() - file_offset);
    if (count == 0) {
        return false;
    }
    *offset = static_cast<std::size_t>(file_offset);
    *available = static_cast<std::size_t>(count);
    return true;
}

IndependentImportThunkCheck independent_import_thunk_check(
    const PeImage& image, guest_ea entry) {
    IndependentImportThunkCheck out;
    std::size_t offset = 0;
    std::size_t available = 0;
    if (!independent_executable_raw_region(image, entry, &offset, &available)) {
        out.detail = "entry is not in an executable raw-backed PE section";
        return out;
    }
    if (available < out.bytes.size()) {
        out.detail = "fewer than 6 raw-backed bytes at the entry";
        return out;
    }
    for (std::size_t i = 0; i < out.bytes.size(); ++i) {
        out.bytes[i] = image.bytes[offset + i];
    }
    if (out.bytes[0] != 0xFF || out.bytes[1] != 0x25) {
        out.detail = "raw entry bytes are not FF 25";
        return out;
    }
    const u32 disp = static_cast<u32>(out.bytes[2]) |
                     (static_cast<u32>(out.bytes[3]) << 8) |
                     (static_cast<u32>(out.bytes[4]) << 16) |
                     (static_cast<u32>(out.bytes[5]) << 24);
    for (const ImportSlot& slot : image.imports) {
        if (slot.slot_ea != disp) {
            continue;
        }
        if (out.slot != nullptr) {
            out.detail = "disp32 matches more than one PE import slot";
            return out;
        }
        out.slot = &slot;
        out.slot_ea = slot.slot_ea;
        out.slot_rva = slot.slot_rva;
    }
    if (out.slot == nullptr) {
        out.detail = "disp32 is not a PE import slot EA";
        return out;
    }
    out.is_import_thunk = true;
    return out;
}

struct ImportThunkGuardResult {
    bool ok = true;
    std::size_t expected_import_thunks = 0;
    std::size_t classified_import_thunks = 0;
};

ImportThunkGuardResult check_import_thunk_classification(
    const PeImage& image, const std::vector<guest_ea>& closure_list,
    const std::map<guest_ea, FunctionRecord>& records) {
    ImportThunkGuardResult result;
    for (const guest_ea entry : closure_list) {
        const auto it = records.find(entry);
        const FunctionRecord* record = it == records.end() ? nullptr : &it->second;
        const IndependentImportThunkCheck expected =
            independent_import_thunk_check(image, entry);
        if (expected.is_import_thunk) {
            ++result.expected_import_thunks;
            bool match = true;
            std::string got;
            if (record == nullptr) {
                match = false;
                got = "missing_record";
            } else if (record->entry_class !=
                       FunctionRecord::EntryClass::ImportThunk) {
                match = false;
                got = "body";
            } else {
                const ImportThunkFact& fact = record->thunk.import;
                got = "import_thunk kind=" +
                      std::string(record->thunk.kind == ThunkKind::ImportJmpIat
                                      ? "ImportJmpIat"
                                      : "other") +
                      " slot=" + hex_ea(fact.iat_slot_ea) +
                      " slot_rva=" + hex32(fact.iat_slot_rva) +
                      " bytes=" + hex_bytes(fact.bytes.data(), fact.length);
                if (record->thunk.kind != ThunkKind::ImportJmpIat ||
                    fact.entry_ea != entry || fact.jmp_ea != entry ||
                    fact.iat_slot_ea != expected.slot_ea ||
                    fact.iat_slot_rva != expected.slot_rva ||
                    fact.length != 6 || fact.bytes != expected.bytes ||
                    fact.dll_name != expected.slot->dll_name ||
                    fact.key.by_ordinal != expected.slot->key.by_ordinal ||
                    fact.key.name != expected.slot->key.name ||
                    fact.key.ordinal != expected.slot->key.ordinal ||
                    fact.hint != expected.slot->hint) {
                    match = false;
                }
            }
            if (!match) {
                std::cout << "IMPORT_THUNK_CLASSIFICATION_MISMATCH entry="
                          << hex_ea(entry) << " expected={import_thunk slot="
                          << hex_ea(expected.slot_ea)
                          << " bytes="
                          << hex_bytes(expected.bytes.data(),
                                       expected.bytes.size())
                          << "} got={" << got << "}\n";
                result.ok = false;
            }
        } else if (record != nullptr &&
                   record->entry_class ==
                       FunctionRecord::EntryClass::ImportThunk) {
            std::cout << "IMPORT_THUNK_CLASSIFICATION_MISMATCH entry="
                      << hex_ea(entry) << " expected={body} got={import_thunk slot="
                      << hex_ea(record->thunk.import.iat_slot_ea)
                      << " bytes="
                      << hex_bytes(record->thunk.import.bytes.data(),
                                   record->thunk.import.length)
                      << "}\n";
            result.ok = false;
        }
    }
    for (const auto& [entry, record] : records) {
        (void)entry;
        if (record.entry_class == FunctionRecord::EntryClass::ImportThunk) {
            ++result.classified_import_thunks;
        }
    }
    return result;
}

std::string call_arg_json(const CallArgFact& arg) {
    std::string out = "{";
    out += "\"kind\": " + jstr(call_arg_kind_name(arg.kind));
    out += ", \"source_ea\": " + jstr(hex_ea(arg.source_ea));
    out += ", \"width_bits\": " + std::to_string(arg.width_bits);
    out += ", \"stack_off\": " + std::to_string(arg.stack_off);
    out += ", \"gpr\": " + jstr(reg_name(
        [&]() {
            switch (arg.gpr) {
                case Gpr32::Eax: return AbiReg::EAX;
                case Gpr32::Ecx: return AbiReg::ECX;
                case Gpr32::Edx: return AbiReg::EDX;
                case Gpr32::Ebx: return AbiReg::EBX;
                case Gpr32::Esp: return AbiReg::ESP;
                case Gpr32::Ebp: return AbiReg::EBP;
                case Gpr32::Esi: return AbiReg::ESI;
                case Gpr32::Edi: return AbiReg::EDI;
            }
            return AbiReg::NONE;
        }()));
    out += ", \"imm\": " + jstr(hex32(arg.imm));
    out += ", \"stack_disp\": " + std::to_string(arg.stack_disp);
    out += "}";
    return out;
}

std::string call_site_json(const CallSiteFact& site,
                           const std::map<guest_ea, const FunctionRecord*>& records) {
    const BindingInfo binding = bind_call_target(site, records);
    std::string out = "{";
    out += "\"ea\": " + jstr(hex_ea(site.ea));
    out += ", \"kind\": " + jstr(call_target_kind_name(site.kind));
    if (site.kind == CallTargetKind::Direct) {
        out += ", \"target_ea\": " + jstr(hex_ea(site.target_ea));
    } else if (site.kind == CallTargetKind::Register) {
        out += ", \"target_reg\": " + jstr(reg_name(site.target_reg));
    } else {
        out += ", \"target_mem\": {";
        out += "\"has_base\": ";
        out += site.target_has_base ? "true" : "false";
        out += ", \"base\": " + jstr(reg_name(site.target_base));
        out += ", \"has_index\": ";
        out += site.target_has_index ? "true" : "false";
        out += ", \"index\": " + jstr(reg_name(site.target_index));
        out += ", \"scale\": " + std::to_string(site.target_scale);
        out += ", \"disp\": " + std::to_string(site.target_disp);
        out += "}";
    }
    out += ", \"target_abi\": {";
    out += "\"status\": " + jstr(binding.status);
    out += ", \"signature\": ";
    out += binding.signature.empty() ? "null" : jstr(binding.signature);
    out += ", \"diagnostic\": ";
    out += binding.target_abi_diagnostic.empty()
               ? "null"
               : jstr(binding.target_abi_diagnostic);
    out += ", \"import\": ";
    if (binding.import_target) {
        out += "{\"dll\": " + jstr(binding.import_dll);
        out += ", \"name\": " + jstr(binding.import_name);
        out += ", \"by_ordinal\": ";
        out += binding.import_by_ordinal ? "true" : "false";
        out += ", \"ordinal\": " + std::to_string(binding.import_ordinal);
        out += ", \"slot_ea\": " + jstr(hex_ea(binding.iat_slot_ea));
        out += ", \"slot_rva\": " + jstr(hex32(binding.iat_slot_rva));
        out += ", \"abi_modeled\": false}";
    } else {
        out += "null";
    }
    out += "}";
    out += ", \"args\": [";
    for (std::size_t i = 0; i < site.args.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += call_arg_json(site.args[i]);
    }
    out += "]";
    out += ", \"has_cleanup\": ";
    out += site.has_cleanup ? "true" : "false";
    out += ", \"cleanup_ea\": " + jstr(hex_ea(site.cleanup_ea));
    out += ", \"cleanup_bytes\": " + std::to_string(site.cleanup_bytes);
    out += ", \"fallthrough_ea\": " + jstr(hex_ea(site.fallthrough_ea));
    out += ", \"args_across_ecx_setup\": ";
    out += site.args_across_ecx_setup ? "true" : "false";
    out += ", \"args_across_value_computation\": ";
    out += site.args_across_value_computation ? "true" : "false";
    out += ", \"caller_saved_writes\": " + regs_json(site.caller_saved_writes);
    out += "}";
    return out;
}

std::string facts_json(const AbiFacts& facts) {
    std::string out = "{";
    out += "\"scope\": \"UnifiedFunction\"";
    out += ", \"entry_live_in\": " + regs_json(facts.entry_live_in);
    out += ", \"exit_writes\": " + regs_json(facts.exit_writes);
    out += ", \"stack_base_model\": " + jstr(stack_base_model_name(facts.stack_base_model));
    out += ", \"frame_unknown\": ";
    out += facts.frame_unknown ? "true" : "false";
    out += ", \"normal_returns\": [";
    for (std::size_t i = 0; i < facts.normal_returns.size(); ++i) {
        const NormalReturn& ret = facts.normal_returns[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{\"ea\": " + jstr(hex_ea(ret.ea)) +
               ", \"ret_imm_bytes\": " + std::to_string(ret.ret_imm_bytes) +
               ", \"tail_jump\": " + (ret.tail_jump ? "true" : "false") + "}";
    }
    out += "]";
    out += ", \"stack_arg_reads\": [";
    for (std::size_t i = 0; i < facts.stack_arg_reads.size(); ++i) {
        const StackArgRead& read = facts.stack_arg_reads[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{";
        out += "\"ebp_relative\": ";
        out += read.ebp_relative ? "true" : "false";
        out += ", \"ebp_disp\": " + std::to_string(read.ebp_disp);
        out += ", \"width_bits\": " + std::to_string(read.width_bits);
        out += ", \"written_before_read\": ";
        out += read.written_before_read ? "true" : "false";
        out += ", \"byval_copy\": ";
        out += read.byval_copy ? "true" : "false";
        out += ", \"object_field\": ";
        out += read.object_field ? "true" : "false";
        out += "}";
    }
    out += "]";
    out += ", \"stack_slot_unknown\": ";
    out += facts.stack_slot_analysis_unknown ? "true" : "false";
    out += ", \"stack_slot_uses\": [";
    for (std::size_t i = 0; i < facts.stack_slot_uses.size(); ++i) {
        const StackSlotUseFact& use = facts.stack_slot_uses[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{";
        out += "\"read_ea\": " + jstr(hex_ea(use.read_ea));
        out += ", \"ebp_disp\": " + std::to_string(use.ebp_disp);
        out += ", \"width_bits\": " + std::to_string(use.width_bits);
        out += ", \"unknown\": ";
        out += use.unknown ? "true" : "false";
        out += ", \"reaching\": [";
        for (std::size_t j = 0; j < use.reaching.size(); ++j) {
            const SlotDefinitionFact& def = use.reaching[j];
            if (j != 0) {
                out += ", ";
            }
            out += "{\"source\": " +
                   jstr(slot_definition_source_name(def.source)) +
                   ", \"ea\": " + jstr(hex_ea(def.ea)) + "}";
        }
        out += "]";
        out += "}";
    }
    out += "]";
    out += ", \"saved_restored\": [";
    for (std::size_t i = 0; i < facts.saved_restored.size(); ++i) {
        const SavedRestored& saved = facts.saved_restored[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{\"reg\": " + jstr(reg_name(saved.reg)) +
               ", \"save_ea\": " + jstr(hex_ea(saved.save_ea)) +
               ", \"restore_count\": " +
               std::to_string(saved.restore_eas.size()) + "}";
    }
    out += "]";
    out += ", \"arg_address_taken\": [";
    for (std::size_t i = 0; i < facts.arg_address_taken.size(); ++i) {
        if (i != 0) {
            out += ", ";
        }
        out += jstr(hex_ea(facts.arg_address_taken[i]));
    }
    out += "]";
    out += ", \"memory_reads\": " + std::to_string(facts.memory_reads.size());
    out += ", \"memory_writes\": " + std::to_string(facts.memory_writes.size());
    out += ", \"frame_local_aliases\": " +
           std::to_string(facts.frame_local_aliases.size());
    out += ", \"return_outputs\": " +
           std::to_string(facts.return_outputs.size());
    out += ", \"flags_read\": " + jstr(hex32(facts.flags_read));
    out += ", \"flags_written\": " + jstr(hex32(facts.flags_written));
    std::size_t direct = 0;
    std::size_t reg = 0;
    std::size_t mem = 0;
    for (const CallSiteFact& site : facts.call_sites) {
        switch (site.kind) {
            case CallTargetKind::Direct: ++direct; break;
            case CallTargetKind::Register: ++reg; break;
            case CallTargetKind::Memory: ++mem; break;
        }
    }
    out += ", \"call_sites\": {\"total\": " +
           std::to_string(facts.call_sites.size()) +
           ", \"direct\": " + std::to_string(direct) +
           ", \"register\": " + std::to_string(reg) +
           ", \"memory\": " + std::to_string(mem) + "}";
    out += ", \"eh_frame_prologue\": ";
    out += facts.eh_region.has_eh_frame_prologue ? "true" : "false";
    out += ", \"eh_normal_windows\": " +
           std::to_string(facts.eh_region.normal_code_windows.size());
    out += ", \"eh_excluded_ranges\": " +
           std::to_string(facts.eh_region.excluded_ranges.size());
    out += "}";
    return out;
}

std::string extent_json(const FunctionRecord& record) {
    std::string out = "{";
    out += "\"ok\": ";
    out += record.extent_ok ? "true" : "false";
    out += ", \"complete\": ";
    out += record.extent_ok && record.extent.complete ? "true" : "false";
    out += ", \"error\": ";
    out += record.extent_error.empty() ? "null" : jstr(record.extent_error);
    out += ", \"ranges\": [";
    for (std::size_t i = 0; i < record.extent.normal_ranges.size(); ++i) {
        const CodeRange& range = record.extent.normal_ranges[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{\"begin\": " + jstr(hex_ea(range.begin)) +
               ", \"end\": " + jstr(hex_ea(range.end)) + "}";
    }
    out += "]";
    out += ", \"reachable_instructions\": " +
           std::to_string(record.extent.reachable_instructions);
    out += ", \"tail_targets\": [";
    for (std::size_t i = 0; i < record.extent.tail_targets.size(); ++i) {
        const FunctionTailTarget& target = record.extent.tail_targets[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{\"site_ea\": " + jstr(hex_ea(target.site_ea)) +
               ", \"target_ea\": " + jstr(hex_ea(target.target_ea)) + "}";
    }
    out += "]";
    out += ", \"gaps\": [";
    for (std::size_t i = 0; i < record.extent.gaps.size(); ++i) {
        const FunctionExtentGap& gap = record.extent.gaps[i];
        if (i != 0) {
            out += ", ";
        }
        out += "{\"kind\": " + jstr(gap_kind_name(gap.kind)) +
               ", \"site_ea\": " + jstr(hex_ea(gap.site_ea)) +
               ", \"target_ea\": " + jstr(hex_ea(gap.target_ea)) +
               ", \"detail\": " + jstr(gap.detail) + "}";
    }
    out += "]";
    out += "}";
    return out;
}

std::string import_thunk_json(const FunctionRecord& record) {
    const ImportThunkFact& fact = record.thunk.import;
    std::string out = "{";
    out += "\"kind\": " + jstr("ImportJmpIat");
    out += ", \"role\": " + jstr(record.role);
    out += ", \"entry_ea\": " + jstr(hex_ea(fact.entry_ea));
    out += ", \"jmp_ea\": " + jstr(hex_ea(fact.jmp_ea));
    out += ", \"iat_slot_ea\": " + jstr(hex_ea(fact.iat_slot_ea));
    out += ", \"iat_slot_rva\": " + jstr(hex32(fact.iat_slot_rva));
    out += ", \"dll\": " + jstr(fact.dll_name);
    out += ", \"name\": " + jstr(fact.key.name);
    out += ", \"by_ordinal\": ";
    out += fact.key.by_ordinal ? "true" : "false";
    out += ", \"ordinal\": " + std::to_string(fact.key.ordinal);
    out += ", \"hint\": " + std::to_string(fact.hint);
    out += ", \"length\": " + std::to_string(fact.length);
    out += ", \"bytes\": " + jstr(hex_bytes(fact.bytes.data(), fact.length));
    out += ", \"iat_slot_value_read\": false";
    out += ", \"dll_target_tracked\": false";
    out += ", \"abi_modeled\": false";
    out += "}";
    return out;
}

std::string function_json(
    const FunctionRecord& record,
    const std::map<guest_ea, const FunctionRecord*>& records) {
    std::string out = "{";
    out += "\"role\": " + jstr(record.role);
    out += ", \"entry\": " + jstr(hex_ea(record.entry));
    out += ", \"s2_direct_call_candidate\": ";
    out += record.s2_candidate ? "true" : "false";
    if (record.entry_class == FunctionRecord::EntryClass::ImportThunk) {
        out += ", \"entry_class\": \"import_thunk\"";
        out += ", \"extent\": null";
        out += ", \"hull\": null";
        out += ", \"decode\": {\"instructions\": 1, \"analysis_attempted\": false, \"note\": \"one classified jmp [IAT] instruction; no body extent/analysis/ABI facts are produced\"}";
        out += ", \"abi\": null";
        out += ", \"facts\": null";
        out += ", \"call_sites\": []";
        out += ", \"import_thunk\": " + import_thunk_json(record);
        out += "}";
        return out;
    }
    out += ", \"entry_class\": \"body\"";
    out += ", \"extent\": " + extent_json(record);
    out += ", \"hull\": {\"ok\": ";
    out += record.hull_ok ? "true" : "false";
    out += ", \"error\": ";
    out += record.hull_error.empty() ? "null" : jstr(record.hull_error);
    out += "}";
    out += ", \"decode\": {";
    out += "\"analysis_ok\": ";
    out += record.analysis_ok ? "true" : "false";
    out += ", \"instructions\": " + std::to_string(record.decoded_insns);
    out += ", \"fallback_decode_used\": ";
    out += record.fallback_decode_used ? "true" : "false";
    out += ", \"fallback_decode_failures\": " +
           std::to_string(record.fallback_decode_failures);
    out += ", \"analysis_diagnostic\": ";
    out += record.analysis_ok ? "null" : diag_json(record.analysis_diag);
    out += "}";
    out += ", \"abi\": ";
    if (record.abi_ok) {
        out += abi_json(record.abi, record.entry);
    } else {
        out += "{\"status\": ";
        out += record.analysis_ok ? "\"failed\"" : "\"not_attempted\"";
        out += ", \"diagnostic\": ";
        out += record.abi_diag.code.empty() ? "null" : diag_json(record.abi_diag);
        out += "}";
    }
    out += ", \"facts\": ";
    out += record.facts_ok ? facts_json(record.facts) : "null";
    out += ", \"call_sites\": [";
    if (record.facts_ok) {
        for (std::size_t i = 0; i < record.facts.call_sites.size(); ++i) {
            if (i != 0) {
                out += ", ";
            }
            out += call_site_json(record.facts.call_sites[i], records);
        }
    }
    out += "]";
    out += "}";
    return out;
}

void print_call_sites(const FunctionRecord& record,
                      const std::map<guest_ea, const FunctionRecord*>& records) {
    if (!record.facts_ok) {
        return;
    }
    for (const CallSiteFact& site : record.facts.call_sites) {
        std::cout << "  site " << hex_ea(site.ea) << " "
                  << call_target_kind_name(site.kind);
        if (site.kind == CallTargetKind::Direct) {
            std::cout << " target=" << hex_ea(site.target_ea);
        } else if (site.kind == CallTargetKind::Register) {
            std::cout << " target_reg=" << reg_name(site.target_reg);
        } else {
            std::cout << " target_mem=[base=" << reg_name(site.target_base)
                      << " index=" << reg_name(site.target_index)
                      << " scale=" << static_cast<unsigned>(site.target_scale)
                      << " disp=" << site.target_disp << "]";
        }
        std::cout << " args=" << site.args.size()
                  << " cleanup="
                  << (site.has_cleanup ? std::to_string(site.cleanup_bytes)
                                       : std::string("none"));
        const BindingInfo binding = bind_call_target(site, records);
        std::cout << " target_abi=" << binding.status;
        if (!binding.signature.empty()) {
            std::cout << " [" << binding.signature << "]";
        }
        if (binding.import_target) {
            std::cout << " [import=" << import_symbol_text(binding)
                      << " abi=not_modeled]";
        }
        if (!binding.target_abi_diagnostic.empty()) {
            std::cout << " (" << binding.target_abi_diagnostic << ")";
        }
        std::cout << "\n";
    }
}

void print_function_summary(
    const FunctionRecord& record,
    const std::map<guest_ea, const FunctionRecord*>& records) {
    if (record.entry_class == FunctionRecord::EntryClass::ImportThunk) {
        const ImportThunkFact& fact = record.thunk.import;
        std::cout << "[import_thunk] " << hex_ea(record.entry)
                  << " role=" << record.role
                  << " s2_candidate=" << (record.s2_candidate ? "yes" : "no")
                  << " import=" << import_symbol_text(fact)
                  << " iat_slot=" << hex_ea(fact.iat_slot_ea)
                  << " slot_rva=" << hex32(fact.iat_slot_rva)
                  << " bytes=" << hex_bytes(fact.bytes.data(), fact.length)
                  << " insns=1"
                  << " (no body ABI; import/shim contract not modeled)\n";
        return;
    }
    std::cout << "[" << record.role << "] " << hex_ea(record.entry);
    if (record.role == "seed") {
        std::cout << " (" << kSeedLabel << ")";
    }
    std::cout << " s2_candidate=" << (record.s2_candidate ? "yes" : "no");
    if (!record.extent_ok) {
        std::cout << " extent=FAILED (" << record.extent_error << ")\n";
        return;
    }
    std::cout << " extent=" << (record.extent.complete ? "complete" : "incomplete")
              << " ranges=" << record.extent.normal_ranges.size()
              << " gaps=" << record.extent.gaps.size()
              << " reachable=" << record.extent.reachable_instructions;
    if (!record.analysis_ok) {
        std::cout << " analysis=FAILED (" << diag_summary(record.analysis_diag)
                  << ") decoded=" << record.decoded_insns
                  << " fallback_decode_failures="
                  << record.fallback_decode_failures << "\n";
        return;
    }
    std::cout << " analysis=ok insns=" << record.decoded_insns;
    if (!record.abi_ok) {
        std::cout << " abi=FAILED (" << diag_summary(record.abi_diag) << ")\n";
        return;
    }
    std::cout << " abi=ok\n";
    std::cout << "  signature: " << format_signature(record.abi, record.entry)
              << "\n";
    std::cout << "  abi: params=" << record.abi.params_count
              << " ret=" << ret_kind_name(record.abi.ret.kind)
              << " ret_regs={" << regs_text(record.abi.ret.regs) << "}"
              << " cleanup=" << cleanup_owner_name(record.abi.cleanup.owner)
              << " ret_imm=" << record.abi.cleanup.ret_imm_bytes
              << " unique_ret=" << (record.abi.cleanup.unique_ret ? "yes" : "no")
              << " normal_rets="
              << static_cast<unsigned>(record.abi.cleanup.normal_ret_count)
              << " this_unused=" << (record.abi.this_unused ? "yes" : "no")
              << " writes={" << regs_text(record.abi.writes) << "}\n";
    std::cout << "  facts: live_in={" << regs_text(record.facts.entry_live_in)
              << "} exit_writes={" << regs_text(record.facts.exit_writes)
              << "} stack_base="
              << stack_base_model_name(record.facts.stack_base_model)
              << " frame_unknown=" << (record.facts.frame_unknown ? "yes" : "no")
              << " stack_reads=" << record.facts.stack_arg_reads.size()
              << " stack_slot_unknown="
              << (record.facts.stack_slot_analysis_unknown ? "yes" : "no")
              << " stack_slot_uses="
              << record.facts.stack_slot_uses.size()
              << " normal_returns=" << record.facts.normal_returns.size()
              << " saved=" << record.facts.saved_restored.size()
              << " mem_r=" << record.facts.memory_reads.size()
              << " mem_w=" << record.facts.memory_writes.size()
              << " flags_read=" << hex32(record.facts.flags_read)
              << " flags_written=" << hex32(record.facts.flags_written)
              << "\n";
    std::size_t direct = 0;
    std::size_t reg = 0;
    std::size_t mem = 0;
    for (const CallSiteFact& site : record.facts.call_sites) {
        switch (site.kind) {
            case CallTargetKind::Direct: ++direct; break;
            case CallTargetKind::Register: ++reg; break;
            case CallTargetKind::Memory: ++mem; break;
        }
    }
    std::cout << "  call_sites: total=" << record.facts.call_sites.size()
              << " direct=" << direct << " register=" << reg
              << " memory=" << mem << "\n";
    print_call_sites(record, records);
}

void print_usage() {
    std::cerr
        << "Usage: age_engine_abi_prototype <AGE.EXE> [seed_hex] [--json <path>]\n"
        << "  seed_hex defaults to 0x004BA890 (WinMain@16); closure depth is 1.\n"
        << "  Emits an ABI-only report; never generates function bodies.\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        print_usage();
        return 2;
    }
    const std::string exe_path = argv[1];
    if (exe_path == "--help" || exe_path == "-h") {
        print_usage();
        return 0;
    }
    guest_ea seed = kDefaultSeed;
    std::optional<std::string> json_path;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        }
        if (arg == "--json") {
            if (i + 1 >= argc) {
                std::cerr << "--json requires a path\n";
                return 2;
            }
            json_path = argv[++i];
            continue;
        }
        if (arg.rfind("--", 0) == 0) {
            std::cerr << "unknown option: " << arg << "\n";
            return 2;
        }
        char* end = nullptr;
        const std::string arg_text(arg);
        const unsigned long value = std::strtoul(arg_text.c_str(), &end, 0);
        if (end == nullptr || *end != '\0' || value == 0 ||
            value > 0xFFFFFFFFul) {
            std::cerr << "invalid seed EA: " << arg << "\n";
            return 2;
        }
        seed = static_cast<guest_ea>(value);
    }

    PeImage image;
    std::string load_error;
    if (!load_pe_file(exe_path, image, &load_error)) {
        std::cerr << "[abi-prototype] PE load failed: " << load_error << "\n";
        return 1;
    }

    std::cout << "=== age-engine ABI-only prototype ===\n";
    std::cout << "exe=" << exe_path << "\n";
    std::cout << "sha256=" << image.sha256 << "\n";
    std::cout << "image_base=" << hex_ea(image.image_base)
              << " entry_rva=" << hex32(image.entry_rva) << "\n";
    std::cout << "seed=" << hex_ea(seed) << " (" << kSeedLabel
              << ") depth=1\n";

    DirectCallRootDiscovery s2;
    std::string s2_error;
    const bool s2_ok =
        analysis::discover_direct_call_jmp_targets(image, &s2, &s2_error);
    std::set<guest_ea> s2_candidates;
    if (s2_ok) {
        for (const FunctionRootCandidate& candidate : s2.candidates) {
            s2_candidates.insert(candidate.ea);
        }
        std::cout << "S2 discovery: candidates=" << s2.candidates.size()
                  << " instructions=" << s2.instructions_decoded
                  << " decode_failures=" << s2.decode_failures
                  << " direct_calls=" << s2.direct_call_sites
                  << " direct_jmps=" << s2.direct_jmp_sites << "\n";
    } else {
        std::cout << "S2 discovery: FAILED (" << s2_error << ")\n";
    }

    // Phase A: recover/analyze the seed alone to discover its direct call
    // targets. The final seed record is recomputed with the closure set below.
    const FunctionRecord seed_initial =
        process_function(image, seed, {}, "seed");
    std::set<guest_ea> closure;
    closure.insert(seed);
    for (const guest_ea target : seed_initial.direct_call_targets) {
        closure.insert(target);
    }
    std::vector<guest_ea> closure_list(closure.begin(), closure.end());

    std::map<guest_ea, FunctionRecord> records;
    for (const guest_ea entry : closure_list) {
        std::vector<guest_ea> others;
        others.reserve(closure_list.size() - 1);
        for (const guest_ea other : closure_list) {
            if (other != entry) {
                others.push_back(other);
            }
        }
        FunctionRecord record = process_function(
            image, entry, others, entry == seed ? "seed" : "direct_callee");
        record.s2_candidate = s2_candidates.count(entry) != 0;
        records.emplace(entry, std::move(record));
    }

    std::map<guest_ea, const FunctionRecord*> record_ptrs;
    for (const auto& [entry, record] : records) {
        record_ptrs.emplace(entry, &record);
    }

    const ImportThunkGuardResult thunk_guard =
        check_import_thunk_classification(image, closure_list, records);

    std::cout << "closure: " << closure_list.size()
              << " functions (seed + depth-1 direct call targets; "
                 "indirect/register/memory calls are not resolved)\n\n";
    std::cout << "--- function summaries ---\n";
    for (const guest_ea entry : closure_list) {
        const FunctionRecord& record = records.at(entry);
        print_function_summary(record, record_ptrs);
    }

    std::size_t import_thunks = 0;
    std::size_t body_functions = 0;
    std::size_t extent_ok = 0;
    std::size_t extent_complete = 0;
    std::size_t analysis_ok = 0;
    std::size_t abi_ok = 0;
    std::size_t total_insns = 0;
    std::size_t body_insns = 0;
    std::size_t total_call_sites = 0;
    std::size_t direct_call_sites = 0;
    std::size_t indirect_call_sites = 0;
    std::size_t unresolved_indirect = 0;
    std::size_t direct_target_abi_failed = 0;
    std::size_t direct_target_import_thunk = 0;
    std::size_t direct_target_outside_closure = 0;
    for (const guest_ea entry : closure_list) {
        const FunctionRecord& record = records.at(entry);
        total_insns += record.decoded_insns;
        if (record.entry_class == FunctionRecord::EntryClass::ImportThunk) {
            ++import_thunks;
            continue;  // classified entry: no extent/analysis/ABI counters
        }
        ++body_functions;
        body_insns += record.decoded_insns;
        if (record.extent_ok) {
            ++extent_ok;
            if (record.extent.complete) {
                ++extent_complete;
            }
        }
        if (record.analysis_ok) {
            ++analysis_ok;
        }
        if (record.abi_ok) {
            ++abi_ok;
        }
        if (record.facts_ok) {
            total_call_sites += record.facts.call_sites.size();
            for (const CallSiteFact& site : record.facts.call_sites) {
                if (site.kind == CallTargetKind::Direct) {
                    ++direct_call_sites;
                    const auto target = records.find(site.target_ea);
                    if (target == records.end()) {
                        ++direct_target_outside_closure;
                    } else if (target->second.entry_class ==
                               FunctionRecord::EntryClass::ImportThunk) {
                        ++direct_target_import_thunk;
                    } else if (!target->second.abi_ok) {
                        ++direct_target_abi_failed;
                    }
                } else {
                    ++indirect_call_sites;
                    ++unresolved_indirect;
                }
            }
        }
    }
    const auto seed_it = records.find(seed);
    const bool seed_ok = seed_it != records.end() &&
                         seed_it->second.entry_class ==
                             FunctionRecord::EntryClass::Body &&
                         seed_it->second.extent_ok &&
                         seed_it->second.analysis_ok &&
                         seed_it->second.abi_ok;

    std::cout << "\n--- summary ---\n";
    std::cout << "functions=" << closure_list.size()
              << " import_thunks=" << import_thunks
              << " body_functions=" << body_functions
              << " extent_ok=" << extent_ok
              << " extent_complete=" << extent_complete
              << " analysis_ok=" << analysis_ok
              << " abi_ok=" << abi_ok
              << " total_instructions=" << total_insns
              << " body_instructions=" << body_insns << "\n";
    std::cout << "call_sites=" << total_call_sites
              << " direct=" << direct_call_sites
              << " indirect_unresolved=" << unresolved_indirect
              << " direct_target_abi_failed=" << direct_target_abi_failed
              << " direct_target_import_thunk=" << direct_target_import_thunk
              << " direct_target_outside_closure="
              << direct_target_outside_closure << "\n";
    std::cout << "seed_ok=" << (seed_ok ? "yes" : "no")
              << " generated_function_bodies=0 x86_state_cxx_emitted=no\n";

    std::cout << "\n--- import-thunk classification guard ---\n";
    std::cout << "classification_ok=" << (thunk_guard.ok ? "yes" : "no")
              << " expected_import_thunks="
              << thunk_guard.expected_import_thunks
              << " classified_import_thunks="
              << thunk_guard.classified_import_thunks << "\n";
    if (!thunk_guard.ok) {
        std::cout << "IMPORT_THUNK_CLASSIFICATION_MISMATCH "
                     "(independent raw-byte + PE imports check disagrees with "
                     "the reported classification; exit code will be non-zero)\n";
    }

    // Failures and explicit unsupported forms. Classified import thunks are
    // not failures and are excluded from the body counters above.
    std::cout << "\n--- failures / unresolved ---\n";
    bool any_failure = false;
    for (const guest_ea entry : closure_list) {
        const FunctionRecord& record = records.at(entry);
        if (record.entry_class == FunctionRecord::EntryClass::ImportThunk) {
            continue;
        }
        if (!record.extent_ok) {
            std::cout << "FAIL extent " << hex_ea(entry) << ": "
                      << record.extent_error << "\n";
            any_failure = true;
        } else if (!record.extent.complete) {
            std::cout << "INCOMPLETE_EXTENT " << hex_ea(entry)
                      << " gaps=" << record.extent.gaps.size() << "\n";
            any_failure = true;
        }
        if (record.extent_ok && !record.hull_ok) {
            std::cout << "FAIL hull " << hex_ea(entry) << ": "
                      << record.hull_error << "\n";
            any_failure = true;
        }
        if (record.extent_ok && record.hull_ok && !record.analysis_ok) {
            std::cout << "FAIL analysis " << hex_ea(entry) << ": "
                      << diag_summary(record.analysis_diag) << "\n";
            any_failure = true;
        }
        if (record.analysis_ok && !record.abi_ok) {
            std::cout << "FAIL abi " << hex_ea(entry) << ": "
                      << diag_summary(record.abi_diag) << "\n";
            any_failure = true;
        }
    }
    if (unresolved_indirect != 0) {
        std::cout << "UNRESOLVED_INDIRECT_CALL_SITES=" << unresolved_indirect
                  << " (reported as Register/Memory; not statically resolved; "
                     "no FFI/arbitrary-arg dispatch)\n";
        any_failure = true;
    }
    if (!any_failure) {
        std::cout << "(none)\n";
    }

    if (json_path.has_value()) {
        std::ofstream out(*json_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::cerr << "cannot open JSON output: " << *json_path << "\n";
            return 1;
        }
        out << "{\n";
        out << "  \"tool\": \"age_engine_abi_prototype\",\n";
        out << "  \"purpose\": \"ABI-only prototype: PE load -> function discovery -> extent -> decode/instruction facts -> ABI detection -> typed signature/ABI facts; no function bodies generated\",\n";
        out << "  \"exe\": " << jstr(exe_path) << ",\n";
        out << "  \"sha256\": " << jstr(image.sha256) << ",\n";
        out << "  \"image_base\": " << jstr(hex_ea(image.image_base)) << ",\n";
        out << "  \"seed\": " << jstr(hex_ea(seed)) << ",\n";
        out << "  \"seed_label\": " << jstr(kSeedLabel) << ",\n";
        out << "  \"closure\": {\n";
        out << "    \"depth\": 1,\n";
        out << "    \"policy\": \"seed + depth-1 direct call targets of the seed; each extent uses closure minus self as other_function_entries; indirect/register/memory calls are not resolved\",\n";
        out << "    \"entries\": [";
        for (std::size_t i = 0; i < closure_list.size(); ++i) {
            if (i != 0) {
                out << ", ";
            }
            out << jstr(hex_ea(closure_list[i]));
        }
        out << "]\n  },\n";
        out << "  \"import_thunks\": [";
        bool first_thunk = true;
        for (const guest_ea entry : closure_list) {
            const FunctionRecord& record = records.at(entry);
            if (record.entry_class !=
                FunctionRecord::EntryClass::ImportThunk) {
                continue;
            }
            if (!first_thunk) {
                out << ", ";
            }
            first_thunk = false;
            out << import_thunk_json(record);
        }
        out << "],\n";
        out << "  \"stages\": {\n";
        out << "    \"pe_load\": {\"ok\": true, \"sections\": "
            << image.sections.size() << ", \"imports\": " << image.imports.size()
            << ", \"exports\": " << image.exports.size() << "},\n";
        out << "    \"s2_discovery\": {\"ok\": ";
        out << (s2_ok ? "true" : "false");
        out << ", \"error\": ";
        out << (s2_ok ? "null" : jstr(s2_error));
        if (s2_ok) {
            out << ", \"candidates\": " << s2.candidates.size()
                << ", \"instructions_decoded\": " << s2.instructions_decoded
                << ", \"decode_failures\": " << s2.decode_failures
                << ", \"direct_call_sites\": " << s2.direct_call_sites
                << ", \"direct_jmp_sites\": " << s2.direct_jmp_sites
                << ", \"accepted_edges\": " << s2.accepted_edges
                << ", \"rejected_edges\": " << s2.rejected_edges;
        }
        out << "}\n  },\n";
        out << "  \"summary\": {\n";
        out << "    \"functions\": " << closure_list.size() << ",\n";
        out << "    \"import_thunks\": " << import_thunks << ",\n";
        out << "    \"body_functions\": " << body_functions << ",\n";
        out << "    \"counters_scope\": \"extent_ok/extent_complete/analysis_ok/abi_ok count body functions only; import thunks are classified closure entries with no body extent/analysis/ABI facts\",\n";
        out << "    \"extent_ok\": " << extent_ok << ",\n";
        out << "    \"extent_complete\": " << extent_complete << ",\n";
        out << "    \"analysis_ok\": " << analysis_ok << ",\n";
        out << "    \"abi_ok\": " << abi_ok << ",\n";
        out << "    \"total_instructions\": " << total_insns << ",\n";
        out << "    \"body_instructions\": " << body_insns << ",\n";
        out << "    \"call_sites\": " << total_call_sites << ",\n";
        out << "    \"direct_call_sites\": " << direct_call_sites << ",\n";
        out << "    \"indirect_call_sites\": " << indirect_call_sites << ",\n";
        out << "    \"unresolved_indirect_call_sites\": " << unresolved_indirect << ",\n";
        out << "    \"direct_call_sites_target_abi_failed\": "
            << direct_target_abi_failed << ",\n";
        out << "    \"direct_call_sites_target_import_thunk\": "
            << direct_target_import_thunk << ",\n";
        out << "    \"direct_call_sites_outside_closure\": "
            << direct_target_outside_closure << ",\n";
        out << "    \"classification_ok\": "
            << (thunk_guard.ok ? "true" : "false") << ",\n";
        out << "    \"seed_ok\": " << (seed_ok ? "true" : "false") << ",\n";
        out << "    \"generated_function_bodies\": 0,\n";
        out << "    \"x86_state_cxx_emitted\": false\n";
        out << "  },\n";
        out << "  \"failures\": [";
        bool first_failure = true;
        auto add_failure = [&](const FunctionRecord& record,
                               const char* stage, const std::string& detail) {
            if (!first_failure) {
                out << ", ";
            }
            first_failure = false;
            out << "{\"entry\": " << jstr(hex_ea(record.entry))
                << ", \"stage\": " << jstr(stage)
                << ", \"detail\": " << jstr(detail) << "}";
        };
        for (const guest_ea entry : closure_list) {
            const FunctionRecord& record = records.at(entry);
            if (record.entry_class ==
                FunctionRecord::EntryClass::ImportThunk) {
                continue;  // classified entry, not a body failure
            }
            if (!record.extent_ok) {
                add_failure(record, "extent", record.extent_error);
            } else if (!record.extent.complete) {
                std::string detail = "extent incomplete; gaps=" +
                                     std::to_string(record.extent.gaps.size());
                for (const FunctionExtentGap& gap : record.extent.gaps) {
                    detail += "; ";
                    detail += gap_kind_name(gap.kind);
                    detail += "@" + hex_ea(gap.site_ea);
                }
                add_failure(record, "extent_incomplete", detail);
            }
            if (record.extent_ok && !record.hull_ok) {
                add_failure(record, "hull", record.hull_error);
            }
            if (record.extent_ok && record.hull_ok && !record.analysis_ok) {
                add_failure(record, "analysis",
                            diag_summary(record.analysis_diag));
            }
            if (record.analysis_ok && !record.abi_ok) {
                add_failure(record, "abi", diag_summary(record.abi_diag));
            }
            if (record.analysis_ok && record.abi_ok &&
                record.facts_ok) {
                for (const CallSiteFact& site : record.facts.call_sites) {
                    if (site.kind != CallTargetKind::Direct) {
                        continue;
                    }
                    const auto target = records.find(site.target_ea);
                    if (target == records.end()) {
                        continue;  // depth-2 target: reported per call site
                    }
                    if (target->second.entry_class ==
                        FunctionRecord::EntryClass::ImportThunk) {
                        continue;  // bound as import_thunk, not an ABI failure
                    }
                    if (!target->second.abi_ok) {
                        add_failure(record, "call_site_target_abi_failed",
                                    "target " + hex_ea(site.target_ea) + " " +
                                        diag_summary(target->second.abi_diag));
                    }
                }
            }
        }
        out << "],\n";
        out << "  \"limitations\": [\n";
        out << "    \"ABI is body-only inferred from AbiFacts; nothing here is a call-site-confirmed prototype.\",\n";
        out << "    \"Call-site facts are analyzer observations; argument clusters are candidates and are not final typed call arguments.\",\n";
        out << "    \"Indirect/register/memory call targets are reported, not statically resolved. There is no object/vtable target attribution and no FFI/arbitrary-arg dispatch.\",\n";
        out << "    \"Import thunks are classified structurally (entry bytes FF 25 <disp32> where disp32 is a PE import slot); classification does not read the IAT slot value, follow the import into a DLL, or infer a typed ABI/shim contract.\",\n";
        out << "    \"Import thunks remain closure members and are reported separately; extent/analysis/ABI counters cover body functions only.\",\n";
        out << "    \"No function body or x86-state C++ is generated by this prototype.\",\n";
        out << "    \"The seed closure is a prototype sample, not the final corpus denominator.\"\n";
        out << "  ],\n";
        out << "  \"functions\": [\n";
        for (std::size_t i = 0; i < closure_list.size(); ++i) {
            const FunctionRecord& record = records.at(closure_list[i]);
            if (i != 0) {
                out << ",\n";
            }
            out << "    " << function_json(record, record_ptrs);
        }
        out << "\n  ]\n";
        out << "}\n";
        out.close();
        if (!out) {
            std::cerr << "failed while writing JSON output: " << *json_path
                      << "\n";
            return 1;
        }
        std::cout << "json_report=" << *json_path << "\n";
    }

    return (seed_ok && thunk_guard.ok) ? 0 : 1;
}
