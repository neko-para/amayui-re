// Synthetic body-emitter guard (direct-translation form; no corpus asset).
//
// Assertions cover: register-named lowering, §15 linear-fallthrough flag
// extraction (skip flag-pure instructions; label/branch-target and
// non-fallthrough boundaries block; no flag variables),
// polarity/true-false edges/8-16 bit/sar/PF, typed direct calls/tail calls and
// import shims, manual-call pending accounting, callee-saved save pairs,
// manual classes/forms (movsx is gp), stack-arg byte offsets, determinism and
// a forbidden-token scan over generated C++ (no flag state variables, no
// value-renaming/phi reconstruction, no x87/SSE state words).

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <deque>
#include <cstdio>
#include <initializer_list>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "abi/abi_model.h"
#include "abi/body_abi.h"
#include "age/contracts/diagnostic.h"
#include "age/contracts/types.h"
#include "codegen/decode.h"
#include "codegen/emit/emit.h"
#include "codegen/emit/host_overrides.h"
#include "codegen/result.h"
#include "codegen/validator.h"
#include "runtime/mmx_helpers.hpp"

#include "body_emit_driver_support.h"

namespace {

using namespace age::engine;
using namespace age::engine::abi;
using namespace age::engine::codegen;
using namespace age::engine::codegen::emit;

constexpr guest_ea kEntry = 0x00401000u;

std::string hex_ea(guest_ea ea) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(ea));
    return buffer;
}

int g_failures = 0;

void check(bool condition, const std::string& label, const char* detail = "") {
    if (condition) return;
    ++g_failures;
    std::printf("FAIL %s%s%s\n", label.c_str(), detail[0] ? ": " : "", detail);
}

std::vector<u8> bytes_of(std::initializer_list<unsigned> values) {
    std::vector<u8> out;
    for (const unsigned value : values) {
        out.push_back(static_cast<u8>(value));
    }
    return out;
}

BodyAbiFacts make_facts(BodyFrameKind frame) {
    BodyAbiFacts facts;
    facts.frame = frame;
    facts.frame_recognized =
        frame == BodyFrameKind::StandardEbp || frame == BodyFrameKind::EhEbp;
    return facts;
}

BodyAbiResolution make_abi() {
    BodyAbiResolution abi;
    abi.generated = true;
    abi.return_unconfirmed = true;
    abi.cleanup = CleanupOwner::Caller;
    abi.ret_imm_unique = true;
    return abi;
}

BodyAbiResolution make_stack_abi(std::initializer_list<u32> offsets) {
    BodyAbiResolution abi = make_abi();
    for (const u32 off : offsets) {
        BodyStackArg arg;
        arg.stack_off = off;
        arg.width_bits = 32;
        abi.stack_params.push_back(arg);
        abi.stack_offsets.push_back(off);
    }
    return abi;
}

EmitResult emit_with_ranges(
    const std::vector<u8>& bytes, std::span<const CodeRange> ranges,
    const BodyAbiFacts& facts, const BodyAbiResolution& abi,
    const EmitIndex* index = nullptr, bool import_thunk = false,
    bool extent_complete = true,
    std::span<const IndirectOverride> overrides = {},
    std::span<const guest_ea> conflict_slots = {},
    const EmitTargetIndex* target_index = nullptr,
    const EmitOptions& options = EmitOptions{}) {
    EmitInput input;
    input.entry_ea = kEntry;
    input.hull_base_ea = kEntry;
    input.hull = std::span<const u8>(bytes.data(), bytes.size());
    input.ranges = ranges;
    input.facts = &facts;
    input.abi = &abi;
    input.index = index;
    input.symbol = "sub_401000";
    input.kind = "proc";
    input.extent_complete = extent_complete;
    input.import_thunk = import_thunk;
    input.indirect_overrides = overrides;
    input.indirect_conflict_slots = conflict_slots;
    input.target_index = target_index;
    const EmitResult result = emit_function(input, options);
    // P0.3: every manual.tsv spot has a // MANUAL @<spot_ea> marker in the
    // generated function text (whole-function rows use the entry EA).
    for (const ManualSpot& spot : result.spots) {
        check(result.definition.find("// MANUAL @" + hex_ea(spot.ea)) !=
                  std::string::npos,
              "manual comment coverage @" + hex_ea(spot.ea));
    }
    if (result.whole_reason.has_value()) {
        check(result.definition.find("// MANUAL @" + hex_ea(kEntry)) !=
                  std::string::npos,
              "manual comment coverage (whole) @" + hex_ea(kEntry));
    }
    return result;
}

EmitResult emit_bytes(const std::vector<u8>& bytes, const BodyAbiFacts& facts,
                      const BodyAbiResolution& abi,
                      const EmitIndex* index = nullptr,
                      bool import_thunk = false,
                      bool extent_complete = true,
                      std::span<const IndirectOverride> overrides = {},
                      std::span<const guest_ea> conflict_slots = {},
                      const EmitTargetIndex* target_index = nullptr,
                      const EmitOptions& options = EmitOptions{}) {
    CodeRange range;
    range.module = 1;
    range.role = RangeRole::NormalBody;
    range.begin = kEntry;
    range.end = kEntry + static_cast<guest_ea>(bytes.size());
    const CodeRange only = range;
    return emit_with_ranges(bytes, std::span<const CodeRange>(&only, 1), facts,
                            abi, index, import_thunk, extent_complete,
                            overrides, conflict_slots, target_index, options);
}

EmitResult emit_switch_bytes(const std::vector<u8>& bytes,
                             const BodyAbiFacts& facts,
                             const BodyAbiResolution& abi,
                             const std::vector<SwitchTableFact>& switch_tables) {
    CodeRange range;
    range.module = 1;
    range.role = RangeRole::NormalBody;
    range.begin = kEntry;
    range.end = kEntry + static_cast<guest_ea>(bytes.size());
    EmitInput input;
    input.entry_ea = kEntry;
    input.hull_base_ea = kEntry;
    input.hull = std::span<const u8>(bytes.data(), bytes.size());
    input.ranges = std::span<const CodeRange>(&range, 1);
    input.facts = &facts;
    input.abi = &abi;
    input.symbol = "sub_401000";
    input.kind = "proc";
    input.extent_complete = true;
    input.switch_tables = std::span<const SwitchTableFact>(
        switch_tables.data(), switch_tables.size());
    return emit_function(input, EmitOptions{});
}

// Emit a synthetic function whose decoded ranges are disjoint (main body plus
// an out-of-line chunk). Intervals are byte offsets from kEntry; the hull pads
// the gaps with zeros, which are not decoded because they are outside ranges.
EmitResult emit_bytes_disjoint_ranges(
    const std::vector<u8>& bytes,
    const std::vector<std::pair<u32, u32>>& intervals,
    const BodyAbiFacts& facts, const BodyAbiResolution& abi) {
    std::vector<CodeRange> ranges;
    ranges.reserve(intervals.size());
    for (const auto& interval : intervals) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry + interval.first;
        range.end = kEntry + interval.second;
        ranges.push_back(range);
    }
    return emit_with_ranges(bytes, std::span<const CodeRange>(
                                       ranges.data(), ranges.size()),
                            facts, abi);
}

// Same as emit_bytes_disjoint_ranges, but the function entry can sit above a
// lower-EA out-of-line chunk (mirrors a shared tail owned by a higher-EA
// parent). Intervals are byte offsets from kEntry; hull_base is kEntry.
EmitResult emit_bytes_disjoint_ranges_entry(
    const std::vector<u8>& bytes,
    const std::vector<std::pair<u32, u32>>& intervals, u32 entry_off,
    const BodyAbiFacts& facts, const BodyAbiResolution& abi) {
    std::vector<CodeRange> ranges;
    ranges.reserve(intervals.size());
    for (const auto& interval : intervals) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry + interval.first;
        range.end = kEntry + interval.second;
        ranges.push_back(range);
    }
    EmitInput input;
    input.entry_ea = kEntry + entry_off;
    input.hull_base_ea = kEntry;
    input.hull = std::span<const u8>(bytes.data(), bytes.size());
    input.ranges = std::span<const CodeRange>(ranges.data(), ranges.size());
    input.facts = &facts;
    input.abi = &abi;
    input.symbol = "sub_401000";
    input.kind = "proc";
    input.extent_complete = true;
    return emit_function(input, EmitOptions{});
}

bool has_spot(const EmitResult& result, Reason reason) {
    for (const ManualSpot& spot : result.spots) {
        if (spot.reason == reason) return true;
    }
    return false;
}

bool has_spot_at(const EmitResult& result, guest_ea ea, Reason reason) {
    for (const ManualSpot& spot : result.spots) {
        if (spot.ea == ea && spot.reason == reason) return true;
    }
    return false;
}

bool has(const EmitResult& result, const std::string& text) {
    return result.definition.find(text) != std::string::npos;
}

const ManualSpot* find_spot(const EmitResult& result, guest_ea ea,
                            Reason reason) {
    for (const ManualSpot& spot : result.spots) {
        if (spot.ea == ea && spot.reason == reason) return &spot;
    }
    return nullptr;
}

// S2c-r2 synthetic target-resolution fixture.
EmitImportContract make_contract(guest_ea slot, const char* dll,
                                 const char* name, ImportContractState state,
                                 u8 stack_slots, bool by_ordinal = false,
                                 u16 ordinal = 0) {
    EmitImportContract contract;
    contract.slot_ea = slot;
    contract.dll = dll;
    contract.by_ordinal = by_ordinal;
    contract.ordinal = ordinal;
    contract.name = by_ordinal ? std::string() : std::string(name);
    contract.state = state;
    contract.stack_slots = state == ImportContractState::Usable ? stack_slots : 0;
    contract.detail = "ok";
    return contract;
}

struct GuardTargets {
    std::vector<EmitImportContract> imports;
    std::vector<EmitAbsSlot> abs_slots;
    std::vector<EmitCodeRange> code_ranges;
    std::vector<EmitAbiEntry> abis;
    std::vector<EmitImportThunk> thunks;

    EmitTargetIndex target() {
        std::sort(imports.begin(), imports.end(),
                  [](const EmitImportContract& a, const EmitImportContract& b) {
                      return a.slot_ea < b.slot_ea;
                  });
        std::sort(abs_slots.begin(), abs_slots.end(),
                  [](const EmitAbsSlot& a, const EmitAbsSlot& b) {
                      return a.ea < b.ea;
                  });
        std::sort(code_ranges.begin(), code_ranges.end(),
                  [](const EmitCodeRange& a, const EmitCodeRange& b) {
                      return a.begin < b.begin ||
                             (a.begin == b.begin && a.end < b.end);
                  });
        EmitTargetIndex index;
        index.imports = std::span<const EmitImportContract>(
            imports.data(), imports.size());
        index.abs_slots =
            std::span<const EmitAbsSlot>(abs_slots.data(), abs_slots.size());
        index.code_ranges = std::span<const EmitCodeRange>(
            code_ranges.data(), code_ranges.size());
        return index;
    }

    EmitIndex index() {
        std::sort(abis.begin(), abis.end(),
                  [](const EmitAbiEntry& a, const EmitAbiEntry& b) {
                      return a.ea < b.ea;
                  });
        std::sort(thunks.begin(), thunks.end(),
                  [](const EmitImportThunk& a, const EmitImportThunk& b) {
                      return a.entry_ea < b.entry_ea;
                  });
        EmitIndex out;
        out.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        out.imports =
            std::span<const EmitImportThunk>(thunks.data(), thunks.size());
        return out;
    }
};

std::string definition_signature_line(const std::string& definition) {
    std::size_t begin = 0;
    while (begin < definition.size()) {
        std::size_t end = definition.find('\n', begin);
        if (end == std::string::npos) end = definition.size();
        const std::string line = definition.substr(begin, end - begin);
        if (line.rfind("std::uint32_t guest_fn_", 0) == 0) return line;
        begin = end + 1;
    }
    return std::string();
}

std::vector<std::string> g_generated_texts;
std::vector<std::string> g_labels;

void remember(const std::string& label, const std::string& text) {
    g_labels.push_back(label);
    g_generated_texts.push_back(text);
}

bool forbidden_token(const std::string& lower) {
    static const std::set<std::string> kBanned = {
        "cf", "zf", "sf", "of", "pf", "af", "eflags", "fenv", "fldcw",
        "fnstcw", "mxcsr", "st1", "st2", "st3", "st4", "st5",
        "st6", "st7", "trampoline", "asm", "__asm", "reinterpret_cast",
        "dlsym", "dlopen", "loadlibrary", "getprocaddress", "ffi", "phi",
    };
    if (kBanned.count(lower) != 0) return true;
    if (lower.rfind("f_", 0) == 0 && lower.size() == 4 &&
        (lower == "f_cf" || lower == "f_zf" || lower == "f_sf" ||
         lower == "f_of" || lower == "f_pf" || lower == "f_af" ||
         lower == "f_df")) {
        return true;
    }
    if (lower.size() == 4 && lower[0] == 'r' && lower[1] == '_' &&
        lower[2] == 'e' && lower[3] >= 'a' && lower[3] <= 'z') {
        return true;
    }
    if (lower.rfind("xmm", 0) == 0 || lower.rfind("ymm", 0) == 0 ||
        lower.rfind("zmm", 0) == 0) {
        return true;
    }
    if (lower.size() >= 2 && lower[0] == 'v') {
        bool digits = true;
        for (std::size_t i = 1; i < lower.size(); ++i) {
            if (!(lower[i] >= '0' && lower[i] <= '9')) {
                digits = false;
                break;
            }
        }
        if (digits) return true;
    }
    return false;
}

void scan_text(const std::string& label, const std::string& text) {
    std::string token;
    bool reported = false;
    const auto flush = [&]() {
        if (token.empty()) return;
        std::string lower = token;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) {
                           return static_cast<char>(std::tolower(c));
                       });
        if (!reported && forbidden_token(lower)) {
            check(false, "forbidden token in " + label + ": " + token);
            reported = true;
        }
        token.clear();
    };
    for (const char ch : text) {
        if (std::isalnum(static_cast<unsigned char>(ch)) != 0 || ch == '_') {
            token.push_back(ch);
        } else {
            flush();
        }
    }
    flush();
}

void require_no_manual(const EmitResult& result, const std::string& label) {
    check(result.status == EmitStatus::EmittedAuto,
          label + ": auto status (" + emit_status_name(result.status) + ")");
    check(result.spots.empty(), label + ": no manual spots");
}

// 1) Standard stack frame + mov/leave/ret lowers directly onto `eax`.
void guard_standard_frame() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const EmitResult result = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC9, 0xC3}),
        facts, abi);
    require_no_manual(result, "standard frame");
    check(result.definition.find("std::uint32_t eax = 0;") != std::string::npos,
          "standard frame: non-parameter register starts at zero");
    check(result.definition.find("eax = 0x00000001u;") != std::string::npos,
          "standard frame: mov writes the register variable directly");
    check(result.definition.find("return eax;") != std::string::npos,
          "standard frame: ret returns eax");
    check(result.definition.find("L_00401000: {") != std::string::npos,
          "standard frame: entry block label present");
    check(result.definition.find("MANUAL") == std::string::npos,
          "standard frame: no manual marker");
    check(result.decoded_insns == 5 && result.lowered_insns == 5,
          "standard frame: decoded/lowered counts");
    remember("standard frame", result.definition);
}

// 2) ABI parameter names are the register names; stack args are argN.
void guard_parameter_names() {
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    abi.stack_params = {arg0};
    const std::string params = render_parameters(&abi);
    check(params == "std::uint32_t ecx, std::uint32_t arg0",
          "parameter names: ecx and arg0");
    check(render_prototype(kEntry, &abi) ==
              "std::uint32_t guest_fn_00401000(" + params + ");",
          "parameter names: prototype matches render_parameters");
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const EmitResult result = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0xC9, 0xC3}), facts, abi);
    require_no_manual(result, "param names");
    check(result.definition.find("std::uint32_t ecx = 0;") ==
              std::string::npos,
          "param names: parameter register is not redeclared");
    check(result.definition.find("std::uint32_t eax = 0;") !=
              std::string::npos,
          "param names: non-parameter register is declared");
    check(result.definition.find("eax = arg0;") != std::string::npos,
          "param names: [stack_base+8] reads arg0");
    check(definition_signature_line(result.definition) ==
              "std::uint32_t guest_fn_00401000(std::uint32_t ecx, "
              "std::uint32_t arg0)",
          "param names: definition signature matches prototype source");
    remember("param names", result.definition);
}

// 3) Register direct translation: mov eax, ecx -> eax = ecx; no value names.
void guard_register_direct() {
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const EmitResult result = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x89, 0xC8, 0xC9, 0xC3}), facts, abi);
    require_no_manual(result, "register direct");
    check(result.definition.find("eax = ecx;") != std::string::npos,
          "register direct: eax = ecx");
    check(result.definition.find(" = 0;") != std::string::npos ||
              result.definition.find("= 0;") != std::string::npos,
          "register direct: zero initialisation present");
    check(result.definition.find("= guest_fn_") == std::string::npos,
          "register direct: no call emitted");
    remember("register direct", result.definition);
}

// 4) Adjacent-only flag extraction: jcc polarity, true/false edges and the
// exact bit formulas. jz/jnz/ja/jb/jl/jg are checked.
void guard_jcc_polarity() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const auto run = [&](unsigned jcc) {
        std::vector<u8> bytes = {0x55, 0x89, 0xE5, 0x83, 0xF8, 0x01,
                                 static_cast<u8>(jcc), 0x05, 0xB8, 0x02,
                                 0x00, 0x00, 0x00, 0xC9, 0xC3};
        return emit_bytes(bytes, facts, abi);
    };
    const std::string sf = "((t2 & 0x80000000u) != 0x00000000u)";
    const std::string of =
        "((((t0 ^ t1) & (t0 ^ t2)) & 0x80000000u) != 0x00000000u)";
    const struct {
        const char* name;
        unsigned opcode;
        std::string condition;
    } cases[] = {
        {"jz", 0x74, "t0 == 0x00000000u"},
        {"jnz", 0x75, "!((t0 == 0x00000000u))"},
        {"ja", 0x77, "!(t0 < t1) && !(t2 == 0x00000000u)"},
        {"jb", 0x72, "t0 < t1"},
        {"jl", 0x7C, sf + " != " + of},
        {"jg", 0x7F, "!(t2 == 0x00000000u) && (" + sf + " == " + of + ")"},
    };
    for (const auto& item : cases) {
        const EmitResult result = run(item.opcode);
        const std::string label = std::string("jcc ") + item.name;
        require_no_manual(result, label);
        const std::string expected =
            "if (" + item.condition + ") {\n        goto L_0040100D;";
        check(result.definition.find(expected) != std::string::npos,
              label + ": exact condition + true edge",
              (label + " expected: " + expected).c_str());
        check(result.definition.find("goto L_0040100C;") == std::string::npos,
              label + ": no stray true target");
        check(result.definition.find("goto L_00401008;") != std::string::npos,
              label + ": false edge jumps to fallthrough");
        const bool z_only = item.opcode == 0x74 || item.opcode == 0x75;
        const bool cf_plus_z = item.opcode == 0x77;
        const bool cf_only = item.opcode == 0x72;
        if (z_only) {
            check(result.definition.find(
                      "std::uint32_t t0 = (eax - 0x00000001u);") !=
                      std::string::npos,
                  label + ": only the comparison result temp is materialized");
            check(result.definition.find("std::uint32_t t0 = eax;") ==
                      std::string::npos,
                  label + ": lhs operand is not materialized for ZF");
            check(result.definition.find("std::uint32_t t1") ==
                      std::string::npos,
                  label + ": rhs operand is not materialized for ZF");
        } else if (cf_only) {
            check(result.definition.find("std::uint32_t t0 = eax;") !=
                      std::string::npos &&
                      result.definition.find("std::uint32_t t1 = "
                                             "0x00000001u;") !=
                          std::string::npos,
                  label + ": CF needs lhs and rhs temps only");
            check(result.definition.find("std::uint32_t t2") ==
                      std::string::npos,
                  label + ": CF does not materialize the result");
        } else {
            check(result.definition.find("std::uint32_t t0 = eax;") !=
                      std::string::npos &&
                      result.definition.find("std::uint32_t t1 = "
                                             "0x00000001u;") !=
                          std::string::npos &&
                      result.definition.find("std::uint32_t t2 = (t0 - t1);") !=
                          std::string::npos,
                  label + ": OF/SF need lhs, rhs and result temps");
        }
        if (item.opcode == 0x7C || item.opcode == 0x7F) {
            check(result.definition.find(of) != std::string::npos,
                  label + ": OF formula references the compared operands");
            check(result.definition.find(sf) != std::string::npos,
                  label + ": SF formula uses the sign bit");
        } else {
            check(result.definition.find("0x80000000u") == std::string::npos,
                  label + ": only the needed bits are computed");
        }
        if (cf_plus_z || cf_only) {
            check(result.definition.find("t0 < t1") != std::string::npos,
                  label + ": CF formula present");
        }
        check(result.definition.find("bool ") == std::string::npos,
              label + ": no flag state variables");
        remember(label, result.definition);
    }
}

// 5) 8/16-bit comparisons use the width-specific mask and sign bit.
void guard_width_flags() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const EmitResult cmp8 = emit_bytes(
        bytes_of({0x80, 0xF8, 0x01, 0x7C, 0x05, 0xB8, 0x02, 0x00, 0x00, 0x00,
                  0xC3}),
        facts, abi);
    require_no_manual(cmp8, "cmp8");
    check(cmp8.definition.find("& 0x000000ffu") != std::string::npos,
          "cmp8: byte mask used");
    check(cmp8.definition.find("& 0x00000080u") != std::string::npos,
          "cmp8: sign bit is 0x80");
    check(cmp8.definition.find(
              "((((t0 ^ t1) & (t0 ^ t2)) & 0x00000080u) != 0x00000000u)") !=
              std::string::npos,
          "cmp8: OF formula uses the byte sign bit");
    check(cmp8.definition.find("goto L_0040100A;") != std::string::npos,
          "cmp8: true edge target");
    check(cmp8.definition.find("goto L_00401005;") != std::string::npos,
          "cmp8: false edge target");

    const EmitResult cmp16 = emit_bytes(
        bytes_of({0x66, 0x83, 0xF8, 0x01, 0x7C, 0x05, 0xB8, 0x02, 0x00, 0x00,
                  0x00, 0xC3}),
        facts, abi);
    require_no_manual(cmp16, "cmp16");
    check(cmp16.definition.find("& 0x0000ffffu") != std::string::npos,
          "cmp16: word mask used");
    check(cmp16.definition.find("& 0x00008000u") != std::string::npos,
          "cmp16: sign bit is 0x8000");
    check(cmp16.definition.find("goto L_0040100B;") != std::string::npos,
          "cmp16: true edge target");
    remember("cmp8", cmp8.definition);
    remember("cmp16", cmp16.definition);
}

// 6) sar is signed; shr is unsigned.
void guard_sar_signedness() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const EmitResult sar =
        emit_bytes(bytes_of({0xD1, 0xF8, 0xC3}), facts, abi);
    require_no_manual(sar, "sar");
    check(sar.definition.find("static_cast<std::int32_t>(eax) >> "
                              "0x00000001u") != std::string::npos,
          "sar: signed shift operates directly on the register");
    check(sar.definition.find("static_cast<std::uint32_t>((eax) >> "
                              "0x00000001u)") == std::string::npos,
          "sar: not an unsigned shift");
    check(sar.definition.find("std::uint32_t t") == std::string::npos,
          "sar: no temporary when there is no flag consumer");
    const EmitResult shr =
        emit_bytes(bytes_of({0xD1, 0xE8, 0xC3}), facts, abi);
    require_no_manual(shr, "shr");
    check(shr.definition.find("static_cast<std::uint32_t>((eax) >> "
                              "0x00000001u)") != std::string::npos,
          "shr: unsigned shift");
    check(shr.definition.find("static_cast<std::int32_t>(eax)") ==
              std::string::npos,
          "shr: not a signed shift");
    check(shr.definition.find("std::uint32_t t") == std::string::npos,
          "shr: no temporary when there is no flag consumer");
    remember("sar", sar.definition);
    remember("shr", shr.definition);
}

// 6b) Variable shift/rotate by CL: 32-bit shl/shr/sar/rol (register and
// memory), 8/16-bit shl/shr/sar (register and memory). Counts are masked to
// 5 bits without UB, and flags never get a static expression from a CL
// producer (jz after the shift fails closed).
void guard_variable_shift() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    const std::string cl_mask = "(ecx & 0x0000001fu)";

    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xE0, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl32");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>((eax) << " + cl_mask +
                  ");") != std::string::npos,
              "shift variable shl32: unsigned shift by cl & 0x1f");
        remember("shift variable shl32", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xE8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shr32");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>((eax) >> " + cl_mask +
                  ");") != std::string::npos,
              "shift variable shr32: logical shift by cl & 0x1f");
        remember("shift variable shr32", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xF8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable sar32");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>(static_cast<std::int32_t>("
                  "eax) >> " + cl_mask + ");") != std::string::npos,
              "shift variable sar32: signed shift by cl & 0x1f");
        remember("shift variable sar32", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xC0, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable rol32");
        check(r.definition.find("std::rotl(static_cast<std::uint32_t>(eax), "
                                "static_cast<int>(" + cl_mask + "))") !=
                  std::string::npos,
              "shift variable rol32: std::rotl with cl & 0x1f");
        remember("shift variable rol32", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0x20, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl32 mem");
        check(r.definition.find(
                  "rt::wr32(eax, static_cast<std::uint32_t>((rt::rd32(eax)) << " +
                  cl_mask + "))") != std::string::npos,
              "shift variable shl32 mem: masked count and memory write");
        remember("shift variable shl32 mem", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0x28, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shr32 mem");
        check(r.definition.find(
                  "rt::wr32(eax, static_cast<std::uint32_t>((rt::rd32(eax)) >> " +
                  cl_mask + "))") != std::string::npos,
              "shift variable shr32 mem: logical shift memory write");
        remember("shift variable shr32 mem", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0x38, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable sar32 mem");
        check(r.definition.find("static_cast<std::int32_t>(rt::rd32(eax)) >> " +
                                cl_mask) != std::string::npos,
              "shift variable sar32 mem: signed shift memory write");
        remember("shift variable sar32 mem", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable rol32 mem");
        check(r.definition.find("std::rotl(static_cast<std::uint32_t>("
                                "rt::rd32(eax)), static_cast<int>(") !=
                      std::string::npos &&
                  r.definition.find("rt::wr32(eax, ") != std::string::npos,
              "shift variable rol32 mem: rotate memory destination");
        remember("shift variable rol32 mem", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD3, 0xE0, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl16");
        check(r.definition.find(
                  "static_cast<std::uint32_t>((eax & 0x0000ffffu))") !=
                      std::string::npos &&
                  r.definition.find("<< " + cl_mask) != std::string::npos &&
                  r.definition.find("& 0x0000ffffu") != std::string::npos,
              "shift variable shl16: zero-extend before shift, mask result");
        remember("shift variable shl16", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD3, 0xE8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shr16");
        check(r.definition.find(">> " + cl_mask) != std::string::npos &&
                  r.definition.find("& 0x0000ffffu") != std::string::npos,
              "shift variable shr16: zero-extended logical shift");
        remember("shift variable shr16", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD3, 0xF8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable sar16");
        check(r.definition.find(
                  "static_cast<std::int16_t>(static_cast<std::uint32_t>("
                  "(eax & 0x0000ffffu)))") != std::string::npos &&
                  r.definition.find(">> " + cl_mask) != std::string::npos,
              "shift variable sar16: sign-extend before signed shift");
        remember("shift variable sar16", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0xE0, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl8");
        check(r.definition.find(
                  "static_cast<std::uint32_t>((eax & 0x000000ffu))") !=
                      std::string::npos &&
                  r.definition.find("<< " + cl_mask) != std::string::npos &&
                  r.definition.find("& 0x000000ffu") != std::string::npos,
              "shift variable shl8: zero-extend before shift, mask result");
        remember("shift variable shl8", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0xE8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shr8");
        check(r.definition.find(">> " + cl_mask) != std::string::npos &&
                  r.definition.find("& 0x000000ffu") != std::string::npos,
              "shift variable shr8: zero-extended logical shift");
        remember("shift variable shr8", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0xF8, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable sar8");
        check(r.definition.find(
                  "static_cast<std::int8_t>(static_cast<std::uint32_t>("
                  "(eax & 0x000000ffu)))") != std::string::npos &&
                  r.definition.find(">> " + cl_mask) != std::string::npos,
              "shift variable sar8: sign-extend before signed shift");
        remember("shift variable sar8", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD3, 0x20, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl16 mem");
        check(r.definition.find("rt::rd16(eax)") != std::string::npos &&
                  r.definition.find("rt::wr16(eax, ") != std::string::npos &&
                  r.definition.find("<< " + cl_mask) != std::string::npos,
              "shift variable shl16 mem: 16-bit memory destination");
        remember("shift variable shl16 mem", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0x20, 0xC3}), facts, abi);
        require_no_manual(r, "shift variable shl8 mem");
        check(r.definition.find("rt::rd8(eax)") != std::string::npos &&
                  r.definition.find("rt::wr8(eax, ") != std::string::npos &&
                  r.definition.find("<< " + cl_mask) != std::string::npos,
              "shift variable shl8 mem: 8-bit memory destination");
        remember("shift variable shl8 mem", r.definition);
    }
    {
        // 8-bit variable rotate uses std::rotl<std::uint8_t> and preserves
        // upper bits of eax.
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0xC0, 0xC3}), facts, abi);
        check(r.spots.empty(), "shift variable rol8: no manual spots");
        check(r.definition.find("std::rotl(static_cast<std::uint8_t>(") !=
                  std::string::npos,
              "shift variable rol8: uses uint8_t std::rotl");
        remember("shift variable rol8", r.definition);
    }
    {
        // shl eax,cl; jz: the variable shift writes flags without defining
        // any static bit, so the consumer is a FlagPrevNoProduce manual spot.
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xE0, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FlagPrevNoProduce),
              "shift variable flags: jz after shl eax,cl fails closed");
        check(r.definition.find("if (false) {}") != std::string::npos &&
                  r.definition.find("if (t") == std::string::npos,
              "shift variable flags: no static condition is generated");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>((eax) << " + cl_mask +
                  ");") != std::string::npos,
              "shift variable flags: shift itself still lowers");
        remember("shift variable flags", r.definition);
    }
    {
        // cmp; shl eax,cl; jz: an earlier CF/ZF producer must not be used
        // through the variable shift (cl may be zero, but this is unknown).
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0xD3, 0xE0, 0x74, 0x00, 0xC3}),
            facts, abi);
        check(has_spot_at(r, 0x00401005u, Reason::FlagPrevNoProduce),
              "shift variable flags: earlier cmp is not reused through cl shift");
        check(r.definition.find("if (false) {}") != std::string::npos &&
                  r.definition.find("if (t") == std::string::npos,
              "shift variable flags: no fused jz condition");
        remember("shift variable flags earlier cmp", r.definition);
    }
}

// 6c) Static 8/16-bit shifts: a nonzero count defines ZF/SF/PF, CF when the
// count is within the operand width, and OF only for a 1-bit shift. A count
// past the width leaves CF undefined; variable counts stay conservative.
void guard_static_shift_flags() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    {
        // shl byte ptr [eax],1; jnz: 8-bit memory shift defines ZF.
        const EmitResult r = emit_bytes(
            bytes_of({0xD0, 0x20, 0x75, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl8 mem jnz");
        check(r.definition.find("rt::rd8(eax)") != std::string::npos &&
                  r.definition.find("& 0x000000ffu") != std::string::npos,
              "static shift shl8 mem jnz: 8-bit shift lowers");
        check(r.definition.find("if (!((t0 == 0x00000000u))) {") !=
                  std::string::npos,
              "static shift shl8 mem jnz: jnz condition comes from shl result");
        remember("static shift shl8 mem jnz", r.definition);
    }
    {
        // shl byte ptr [eax],1; jo: OF is defined for a 1-bit 8-bit shift.
        const EmitResult r = emit_bytes(
            bytes_of({0xD0, 0x20, 0x70, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl8 mem jo");
        check(r.definition.find("t1 ^ t0") != std::string::npos &&
                  r.definition.find("& 0x00000080u") != std::string::npos,
              "static shift shl8 mem jo: 8-bit OF compares sign bits");
        remember("static shift shl8 mem jo", r.definition);
    }
    {
        // shl byte ptr [eax],2; jb: CF is bit (8-2)=6 of the original value.
        const EmitResult r = emit_bytes(
            bytes_of({0xC0, 0x20, 0x02, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl8 count2 jb");
        check(r.definition.find("t0 >> 0x00000006u") != std::string::npos,
              "static shift shl8 count2 jb: CF uses width-count bit");
        remember("static shift shl8 count2 jb", r.definition);
    }
    {
        // shl byte ptr [eax],2; jo: OF is undefined for a multi-bit shift.
        const EmitResult r = emit_bytes(
            bytes_of({0xC0, 0x20, 0x02, 0x70, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401003u, Reason::FlagPrevNoProduce),
              "static shift shl8 count2 jo: OF undefined blocks jo");
        remember("static shift shl8 count2 jo", r.definition);
    }
    {
        // shl byte ptr [eax],9; jz: count > width still defines ZF.
        const EmitResult r = emit_bytes(
            bytes_of({0xC0, 0x20, 0x09, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl8 count9 jz");
        check(r.definition.find("if (t0 == 0x00000000u) {") !=
                  std::string::npos,
              "static shift shl8 count9 jz: ZF is formed from the result");
        remember("static shift shl8 count9 jz", r.definition);
    }
    {
        // shl byte ptr [eax],9; jb: count > width leaves CF undefined.
        const EmitResult r = emit_bytes(
            bytes_of({0xC0, 0x20, 0x09, 0x72, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401003u, Reason::FlagPrevNoProduce),
              "static shift shl8 count9 jb: undefined CF blocks jb");
        check(r.definition.find("if (false) {}") != std::string::npos,
              "static shift shl8 count9 jb: no static CF condition");
        remember("static shift shl8 count9 jb", r.definition);
    }
    {
        // shl ax,1; jz: 16-bit shift result mask and ZF.
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD1, 0xE0, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl16 jz");
        check(r.definition.find("& 0x0000ffffu") != std::string::npos &&
                  r.definition.find("if (t0 == 0x00000000u) {") !=
                      std::string::npos,
              "static shift shl16 jz: 16-bit mask and ZF condition");
        remember("static shift shl16 jz", r.definition);
    }
    {
        // shl ax,1; jb: CF is bit (16-1)=15 of the original value.
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xD1, 0xE0, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shl16 jb");
        check(r.definition.find("t0 >> 0x0000000fu") != std::string::npos,
              "static shift shl16 jb: CF uses width-count bit");
        remember("static shift shl16 jb", r.definition);
    }
    {
        // shr ax,2; jz: 16-bit SHR still defines ZF.
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0xC1, 0xE8, 0x02, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "static shift shr16 jz");
        check(r.definition.find(">> 0x00000002u") != std::string::npos,
              "static shift shr16 jz: 16-bit logical shift lowers");
        remember("static shift shr16 jz", r.definition);
    }
    {
        // shl byte ptr [eax],cl; jz: variable counts stay conservative.
        const EmitResult r = emit_bytes(
            bytes_of({0xD2, 0x20, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FlagPrevNoProduce),
              "static shift variable 8-bit: jz still fails closed");
        check(r.definition.find("if (false) {}") != std::string::npos,
              "static shift variable 8-bit: no static ZF condition");
        remember("static shift variable 8-bit", r.definition);
    }
}

// 7) §15 flag scan: skip pure instructions, per-bit writers, label/boundary
// blocking, and fallthrough across unlabeled blocks.
void guard_flag_scan() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;

    {
        // cmp; mov; jz -> auto (mov is pure).
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0xB9, 0x02, 0x00, 0x00, 0x00, 0x74,
                      0x00, 0xC3}),
            frameless, abi);
        require_no_manual(r, "flag skip mov");
        check(r.definition.find("std::uint32_t t0 = (eax - 0x00000001u);") !=
                  std::string::npos,
              "flag skip mov: cmp result temp");
        check(r.definition.find("if (t0 == 0x00000000u) {") !=
                  std::string::npos,
              "flag skip mov: condition comes from cmp");
        remember("flag skip mov", r.definition);
    }
    {
        // cmp; inc; jb -> CF comes from cmp; inc only writes its own register.
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0xFF, 0xC0, 0x72, 0x00, 0xC3}),
            frameless, abi);
        require_no_manual(r, "flag inc cf earlier");
        check(r.definition.find("std::uint32_t t0 = eax;") != std::string::npos &&
                  r.definition.find("std::uint32_t t1 = 0x00000001u;") !=
                      std::string::npos,
              "flag inc cf earlier: cmp CF operands");
        check(r.definition.find("if (t0 < t1) {") != std::string::npos,
              "flag inc cf earlier: jb condition from cmp");
        check(r.definition.find("eax = (eax + 0x00000001u);") !=
                  std::string::npos,
              "flag inc cf earlier: inc is a direct register update");
        check(r.definition.find("std::uint32_t t2") == std::string::npos,
              "flag inc cf earlier: no unnecessary result temp");
        remember("flag inc cf earlier", r.definition);
    }
    {
        // inc; jb with no earlier CF writer -> blocked at the function entry.
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xC0, 0x72, 0x00, 0xC3}), frameless, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FlagPrevNotAdjacent),
              "flag inc no cf: reaches function start without a CF writer");
        check(!has_spot_at(r, 0x00401002u, Reason::FlagPrevNoProduce),
              "flag inc no cf: no writer is not a no_produce case");
        remember("flag inc no cf", r.definition);
    }
    {
        // cmp; call; jz -> the call writes flags, so it blocks.
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0xE8, 0xF8, 0x0F, 0x00, 0x00, 0x74,
                      0x00, 0xC3}),
            frameless, abi);
        check(has_spot_at(r, 0x00401008u, Reason::FlagPrevNoProduce),
              "flag call writer: call between cmp and jz blocks");
        remember("flag call writer", r.definition);
    }
    {
        // cmp; fld; jz -> x87 data movement lowers to native double and
        // does not write flags.
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0xD9, 0x00, 0x74, 0x00, 0xC3}),
            frameless, abi);
        check(!has_spot_at(r, 0x00401003u, Reason::FpOrVector),
              "flag skip fld: fld lowers natively");
        check(r.definition.find(
                  "fp0 = static_cast<double>(std::bit_cast<float>("
                  "rt::rd32(eax)));") != std::string::npos,
              "flag skip fld: native double load");
        check(r.definition.find("rt::x87_") == std::string::npos,
              "flag skip fld: no x87 runtime helper");
        check(!has_spot_at(r, 0x00401005u, Reason::FlagPrevNoProduce) &&
                  !has_spot_at(r, 0x00401005u, Reason::FlagPrevNotAdjacent) &&
                  !has_spot_at(r, 0x00401005u, Reason::FlagLabelBetween),
              "flag skip fld: jz is not blocked by fld");
        check(r.definition.find("if (t0 == 0x00000000u) {") !=
                  std::string::npos,
              "flag skip fld: jz condition comes from cmp");
        remember("flag skip fld", r.definition);
    }
    {
        // cmp; sub esp,8; jz -> structural stack adjust is an unlowered writer.
        BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xF8, 0x01, 0x83, 0xEC, 0x08,
                      0x74, 0x00, 0xC9, 0xC3}),
            std_facts, abi);
        check(has_spot_at(r, 0x00401009u, Reason::FlagPrevNoProduce),
              "flag structural writer: sub esp blocks jz");
        remember("flag structural writer", r.definition);
    }
    {
        // mul ecx; jz -> mul writes ZF but leaves it undefined.
        const EmitResult r = emit_bytes(
            bytes_of({0xF7, 0xE1, 0x74, 0x00, 0xC3}), frameless, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FlagPrevNoProduce),
              "flag undefined bit: mul ZF blocks jz");
        remember("flag undefined bit", r.definition);
    }
    {
        // jz as the function entry: no preceding fallthrough instruction.
        const EmitResult r =
            emit_bytes(bytes_of({0x74, 0x00, 0xC3}), frameless, abi);
        check(has_spot_at(r, 0x00401000u, Reason::FlagPrevNotAdjacent),
              "flag entry: jcc at the function entry is not_adjacent");
        remember("flag entry", r.definition);
    }
    {
        // Shared out-of-line chunk below the entry EA. insns_ is sorted by EA,
        // so the chunk (entry 0x401010 jumps down to 0x401000) appears before
        // the entry instruction in the instruction list. test/jz are adjacent
        // inside the chunk and must still source ZF from that test.
        std::vector<u8> bytes =
            bytes_of({0x85, 0xC0, 0x74, 0x01, 0xC3, 0xC3});
        bytes.resize(0x10, 0);
        // 0x401010: jmp 0x401000  (E9 rel32, rel = 0x401000 - 0x401015)
        bytes.insert(bytes.end(), {0xE9, 0xEB, 0xFF, 0xFF, 0xFF});
        const EmitResult r = emit_bytes_disjoint_ranges_entry(
            bytes, {{0, 6}, {0x10, 0x15}}, 0x10, frameless, abi);
        check(!has_spot_at(r, 0x00401002u, Reason::FlagPrevNotAdjacent),
              "flag below-entry chunk: test is the ZF producer for jz");
        require_no_manual(r, "flag below-entry chunk");
        check(r.definition.find("if (t0 == 0x00000000u) {") !=
                  std::string::npos,
              "flag below-entry chunk: jz uses the test result");
        remember("flag below-entry chunk", r.definition);
    }
    {
        // A branch target between the producer and consumer blocks the scan.
        const EmitResult r = emit_bytes(
            bytes_of({0xEB, 0x03, 0x83, 0xF8, 0x01, 0x90, 0x74, 0x00, 0xC3}),
            frameless, abi);
        check(has_spot_at(r, 0x00401006u, Reason::FlagLabelBetween),
              "flag label between: branch target in the interval blocks");
        remember("flag label between", r.definition);
    }
    {
        // The consumer itself is a branch target.
        const EmitResult r = emit_bytes(
            bytes_of({0xEB, 0x04, 0x83, 0xF8, 0x01, 0x90, 0x74, 0x00, 0xC3}),
            frameless, abi);
        check(has_spot_at(r, 0x00401006u, Reason::FlagLabelBetween),
              "flag consumer target: jcc itself is a branch target");
        remember("flag consumer target", r.definition);
    }
    {
        // cmp; jz L; jnz M: the fallthrough jnz crosses an unlabeled block
        // boundary and still sources ZF from cmp (function-scope temp).
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0x74, 0x05, 0x75, 0x03, 0xC3, 0x90,
                      0x90, 0xC3}),
            frameless, abi);
        require_no_manual(r, "flag fallthrough");
        check(r.definition.find("std::uint32_t t0 = 0;") != std::string::npos,
              "flag fallthrough: temp is declared at function scope");
        check(r.definition.find("t0 = (eax - 0x00000001u);") !=
                  std::string::npos,
              "flag fallthrough: cmp assigns the function-scope temp");
        const std::string zf = "if (t0 == 0x00000000u) {";
        const std::string nzf = "if (!((t0 == 0x00000000u))) {";
        check(r.definition.find(zf) != std::string::npos &&
                  r.definition.find(nzf) != std::string::npos,
              "flag fallthrough: both jz and jnz use cmp's ZF");
        remember("flag fallthrough", r.definition);
    }
}

// 8) Typed direct call and tail call.
void guard_direct_call() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.ecx = true;
    callee_abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    callee_abi.stack_params = {arg0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult result = emit_bytes(
        bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0xE8, 0xF6, 0x00, 0x00, 0x00,
                  0xC3}),
        facts, caller_abi, &index);
    require_no_manual(result, "direct call");
    check(result.definition.find("std::uint32_t p0 = 0x00000002u;") !=
              std::string::npos,
          "direct call: push imm snapshots into p0");
    check(result.definition.find("eax = guest_fn_00401100(ecx, p0);") !=
              std::string::npos,
          "direct call: typed call with register then stack arguments");
    check(result.definition.find("\n    ecx = ") == std::string::npos,
          "direct call: ecx is not rewritten by the call");
    check(result.definition.find("\n    edx = ") == std::string::npos,
          "direct call: edx is not rewritten by the call");
    check(result.imports.empty(), "direct call: no import use");
    check(result.definition.find("std::uint32_t p0 = 0;\n") ==
              std::string::npos,
          "direct call: same-block pN is not declared at function scope");
    check(result.incompatible.empty(), "direct call: no incompatible row");

    const EmitResult tail = emit_bytes(
        bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0xE9, 0xF6, 0x00, 0x00, 0x00}),
        facts, caller_abi, &index);
    require_no_manual(tail, "tail call");
    check(tail.definition.find("return guest_fn_00401100(ecx, p0);") !=
              std::string::npos,
          "tail call: typed return call");
    check(tail.definition.find("std::uint32_t p0 = 0;\n") ==
              std::string::npos,
          "tail call: same-block pN is not declared at function scope");
    remember("direct call", result.definition);
    remember("tail call", tail.definition);
}

// 9) Import shim: call-site arity, reverse argument order, (slot,arity) use.
void guard_import_shim() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    std::vector<EmitAbiEntry> abis;
    std::vector<EmitImportThunk> imports = {
        EmitImportThunk{0x00402000u, 0x50000010u},
    };
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult result = emit_bytes(
        bytes_of({0x6A, 0x01, 0x6A, 0x02, 0xE8, 0xF7, 0x0F, 0x00, 0x00, 0xC3}),
        facts, abi, &index);
    require_no_manual(result, "import shim");
    check(result.definition.find("std::uint32_t p0 = 0x00000001u;") !=
              std::string::npos,
          "import shim: first push snapshots p0");
    check(result.definition.find("std::uint32_t p1 = 0x00000002u;") !=
              std::string::npos,
          "import shim: second push snapshots p1");
    check(result.definition.find("eax = rt::shim_50000010(p1, p0);") !=
              std::string::npos,
          "import shim: reverse push order as call arguments");
    check(result.imports.size() == 1 && result.imports[0].slot_ea ==
                                            0x50000010u &&
              result.imports[0].arity == 2,
          "import shim: ImportUse records slot and arity");
    check(result.definition.find("std::uint32_t p0 = 0;\n") ==
              std::string::npos &&
              result.definition.find("std::uint32_t p1 = 0;\n") ==
                  std::string::npos,
          "import shim: same-block pN snapshots are block-local");
    remember("import shim", result.definition);
}

// 10) Manual/indirect calls account for the pending pushes they consume, and a
// callee-saved save push is not swallowed by the manual call.
void guard_manual_call_pending() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    const EmitResult result = emit_bytes(
        bytes_of({0x56, 0x6A, 0x00, 0xFF, 0xD0, 0x5E, 0xC3}), facts, abi);
    check(has_spot_at(result, 0x00401003u, Reason::IndirectTargetAmbiguous),
          "manual call: inherited-target indirect call is manual");
    check(has_spot_at(result, 0x00401001u, Reason::CallArgsUnconsumed),
          "manual call: pushed argument gets call_args_unconsumed");
    check(!has_spot_at(result, 0x00401000u, Reason::CallArgsUnconsumed),
          "manual call: save push is not consumed as an argument");
    const ManualSpot* call =
        find_spot(result, 0x00401003u, Reason::IndirectTargetAmbiguous);
    check(call != nullptr && call->action == "call_skipped",
          "manual call: action call_skipped");
    check(result.incompatible.size() == 1 &&
              result.incompatible[0].indirect &&
              result.incompatible[0].site_ea == 0x00401003u,
          "manual call: incompatible row is kind indirect_call");
    const ManualSpot* pushed =
        find_spot(result, 0x00401001u, Reason::CallArgsUnconsumed);
    check(pushed != nullptr && pushed->action == "manual_call_args",
          "manual call: push spot action manual_call_args");
    check(call != nullptr &&
              call->detail.find("pending_push=0x00401001") !=
                  std::string::npos,
          "manual call: call detail lists the pending push EA");
    check(result.definition.find("esi = 0;") != std::string::npos,
          "manual call: matched save pop restores the non-parameter register");
    check(result.definition.find("std::uint32_t p") == std::string::npos,
          "manual call: unconsumed pending push is not materialized");
    check(result.definition.find("// MANUAL @0x00401001") != std::string::npos,
          "manual call: call_args_unconsumed marker present");
    remember("manual call pending", result.definition);
}

// 11) A non-prologue `push ecx` is an ordinary push (no dummy special case).
void guard_push_ecx_not_dummy() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    // The push sits after a body instruction, so it is not the StandardEbp
    // prologue slot run and keeps its pending value even though the function
    // ends with `leave`.
    const EmitResult result = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x51, 0xC9,
                  0xC3}),
        facts, abi);
    check(has_spot_at(result, 0x00401008u, Reason::PushCrossBlock),
          "push ecx: left pending then cleared -> explicit manual spot");
    check(result.definition.find("std::uint32_t p0") == std::string::npos,
          "push ecx: an unused pending push is not materialized");
    check(result.definition.find("// MANUAL @0x00401008") !=
              std::string::npos,
          "push ecx: pending clear names the push EA");
    remember("push ecx", result.definition);
}

// 11b) StandardEbp leading `push ecx` run = local stack slot allocation, but
// only with fail-closed evidence: an EBP-relative access overlapping
// [ebp - 4*k, ebp), a following callee-saved prologue push, or leave /
// mov esp,ebp. Non-prologue `push ecx` stays an ordinary argument push.
void guard_prologue_push_ecx_slots() {
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);

    // Positive 1: leading `push ecx` + `[ebp-4]` access; the following call
    // takes zero stack args, so the push must clear pending instead of being
    // consumed as a mismatched argument.
    {
        BodyAbiResolution caller = make_abi();
        BodyAbiResolution callee = make_abi();
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x51, 0x89, 0x45, 0xFC, 0x8B, 0x45,
                      0xFC, 0xE8, 0xF1, 0x00, 0x00, 0x00, 0x5D, 0xC3}),
            standard, caller, &index);
        require_no_manual(r, "leading push ecx slot");
        check(r.definition.find("guest_fn_00401100()") != std::string::npos,
              "leading push ecx slot: call keeps its zero-slot signature");
        check(r.definition.find("std::uint32_t p0") == std::string::npos,
              "leading push ecx slot: push ecx is not a pending argument");
        remember("leading push ecx slot", r.definition);
    }

    // Positive 2: two leading `push ecx` reserve [ebp-8, ebp) via the
    // `[ebp-8]` access, and the scan continues to collect `push ebx` so the
    // matching `pop ebx` is structural too.
    {
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x51, 0x51, 0x53, 0x89, 0x45, 0xF8,
                      0x89, 0xC3, 0x8B, 0x45, 0xF8, 0x5B, 0x5D, 0xC3}),
            standard, abi);
        require_no_manual(r, "leading push ecx slots double");
        check(r.definition.find("std::uint32_t p0") == std::string::npos,
              "leading push ecx slots double: pushes are not pending");
        remember("leading push ecx slots double", r.definition);
    }

    // Negative 1: a non-leading `push ecx` in the body is a real argument even
    // though the function has a StandardEbp frame (0x40E710 shape).
    {
        BodyAbiResolution caller = make_abi();
        BodyAbiResolution callee = make_abi();
        callee.stack_offsets = {0};
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        callee.stack_params = {arg0};
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00, 0x51,
                      0xE8, 0xF2, 0x00, 0x00, 0x00, 0x5D, 0xC3}),
            standard, caller, &index);
        require_no_manual(r, "mid-body push ecx argument");
        check(r.definition.find("std::uint32_t p0 = ecx;") !=
                  std::string::npos,
              "mid-body push ecx argument: push ecx snapshots p0");
        check(r.definition.find("guest_fn_00401100(p0)") != std::string::npos,
              "mid-body push ecx argument: call receives the pushed ecx");
        remember("mid-body push ecx argument", r.definition);
    }

    // Positive 3: leading `push ecx` with only the `leave` epilogue as
    // evidence (0x478730 / 0x478760 shape).
    {
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x51, 0xB8, 0x01, 0x00, 0x00, 0x00,
                      0xC9, 0xC3}),
            standard, abi);
        require_no_manual(r, "leading push ecx leave evidence");
        remember("leading push ecx leave evidence", r.definition);
    }

    // Negative 2: a leading `push ecx` with no evidence (no [ebp-4] access, no
    // following saved push, no leave / mov esp,ebp) fails closed and stays an
    // ordinary argument push.
    {
        BodyAbiResolution caller = make_abi();
        BodyAbiResolution callee = make_abi();
        callee.stack_offsets = {0};
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        callee.stack_params = {arg0};
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x51, 0xE8, 0xF7, 0x00, 0x00, 0x00,
                      0x5D, 0xC3}),
            standard, caller, &index);
        require_no_manual(r, "leading push ecx no evidence");
        check(r.definition.find("std::uint32_t p0 = ecx;") !=
                  std::string::npos,
              "leading push ecx no evidence: stays a pending argument");
        check(r.definition.find("guest_fn_00401100(p0)") != std::string::npos,
              "leading push ecx no evidence: call receives the pushed ecx");
        remember("leading push ecx no evidence", r.definition);
    }
}

// 12) Stack-style save pairing: stack order is respected.
void guard_save_pairs() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    const EmitResult pair = emit_bytes(
        bytes_of({0x53, 0x90, 0x5B, 0xC3}), facts, abi);
    require_no_manual(pair, "save pair");
    check(pair.definition.find("ebx = 0;") != std::string::npos,
          "save pair: non-parameter pop restores zero");
    check(pair.definition.find("MANUAL") == std::string::npos,
          "save pair: no manual marker");

    BodyAbiResolution param_abi = make_abi();
    param_abi.ebx = true;
    const EmitResult param_pair =
        emit_bytes(bytes_of({0x53, 0x5B, 0xC3}), facts, param_abi);
    require_no_manual(param_pair, "save pair param");
    check(param_pair.definition.find("ebx = 0;") == std::string::npos,
          "save pair param: parameter register is not zeroed");

    // push ebx; pop ecx; pop ebx -> neither ebx push/pop may be skipped.
    const EmitResult stacked =
        emit_bytes(bytes_of({0x53, 0x59, 0x5B, 0xC3}), facts, abi);
    check(has_spot_at(stacked, 0x00401002u, Reason::PopWithoutPush),
          "save order: mismatched pop is not a save pair");
    check(stacked.definition.find("std::uint32_t p0 = ebx;") !=
              std::string::npos,
          "save order: push ebx stays a real push");
    check(stacked.definition.find("ecx = p0;") != std::string::npos,
          "save order: pop ecx consumes the pushed value");
    remember("save pair", pair.definition);
    remember("save order", stacked.definition);
}

// 12b) F-class save-pair recovery: token-stack forward validation over delayed
// and branch-local callee-saved saves, caller-cleanup calls, unknown calls
// with a non-empty pending area, and the fail-closed counterexamples.
void guard_save_push_recovery() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const guest_ea callee_ea = 0x00401100u;

    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto push_imm8 = [](std::vector<u8>& code, unsigned value) {
        code.push_back(0x6A);
        code.push_back(static_cast<u8>(value));
    };
    const auto push_imm32 = [&](std::vector<u8>& code, u32 value) {
        code.push_back(0x68);
        append32(code, value);
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE8);
        append32(code, static_cast<u32>(target - next));
    };
    const auto jmp_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE9);
        append32(code, static_cast<u32>(target - next));
    };
    const auto mov_reg_reg = [](std::vector<u8>& code, u8 dst, u8 src) {
        code.push_back(0x89);
        code.push_back(static_cast<u8>(0xC0 | (src << 3) | dst));
    };
    const auto mov_reg_imm = [&](std::vector<u8>& code, u8 reg, u32 value) {
        code.push_back(static_cast<u8>(0xB8 + reg));
        append32(code, value);
    };
    const auto add_esp = [](std::vector<u8>& code, u8 bytes) {
        code.push_back(0x83);
        code.push_back(0xC4);
        code.push_back(bytes);
    };
    const auto jcc8_placeholder = [](std::vector<u8>& code, u8 op) {
        code.push_back(op);
        code.push_back(0);
        return code.size() - 1;
    };
    const auto fix_jcc8 = [](std::vector<u8>& code, std::size_t rel_pos,
                             guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(rel_pos) + 1;
        code[rel_pos] =
            static_cast<u8>(static_cast<std::int64_t>(target) -
                            static_cast<std::int64_t>(next));
    };
    const auto make_callee = [](u32 slots, bool callee_cleanup) {
        BodyAbiResolution callee = make_abi();
        callee.cleanup = callee_cleanup ? CleanupOwner::Callee
                                        : CleanupOwner::Caller;
        callee.ret_imm_bytes =
            callee_cleanup ? static_cast<u16>(slots * 4u) : 0;
        for (u32 k = 0; k < slots; ++k) {
            callee.stack_offsets.push_back(k * 4u);
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            callee.stack_params.push_back(arg);
        }
        return callee;
    };
    const auto make_index = [&](BodyAbiResolution* callee) {
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        // The spans point into local vectors; copy them into a stable holder.
        // (GuardTargets keeps its own storage; tests here call emit_bytes
        // immediately while the local variables are still alive.)
        return std::make_pair(index, std::move(abis));
    };

    // Positive 1: delayed StandardEbp save; push ebx must not enter pending.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,  // push ebp; mov ebp, esp
            0x56,              // push esi (prologue save)
            0x89, 0xCE,        // mov esi, ecx
            0x53,              // push ebx (delayed save)
            0x89, 0xC3,        // mov ebx, eax
            0x6A, 0x07,        // push 7 (call argument)
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x83, 0xC4, 0x04,  // add esp, 4
                                 0x89, 0xD8,        // mov eax, ebx
                                 0x5B,              // pop ebx
                                 0x5E,              // pop esi
                                 0xC9, 0xC3});      // leave; ret
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        require_no_manual(r, "save recovery delayed StandardEbp");
        check(has_spot_at(r, kEntry + 3, Reason::PushCrossBlock) == false,
              "save recovery delayed: push ebx not pending");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery delayed: call live after save removed");
        remember("save recovery delayed", r.definition);
    }

    // Positive 2: branch-local save + multiple return paths.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code;
        code.insert(code.end(), {0x57,        // push edi
                                 0x85, 0xC0,  // test eax, eax
                                 0x74, 0x00});  // je L1 (patched)
        const std::size_t branch_pos = code.size() - 1;
        code.insert(code.end(), {0x89, 0xC7,  // mov edi, eax
                                 0x6A, 0x05});  // push 5
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x83, 0xC4, 0x04,  // add esp, 4
                                 0x5F, 0xC3});  // pop edi; ret
        const guest_ea l1 =
            kEntry + static_cast<guest_ea>(code.size());
        fix_jcc8(code, branch_pos, l1);
        code.insert(code.end(), {0x56,        // push esi
                                 0x89, 0xCE,  // mov esi, ecx
                                 0x89, 0xF7,  // mov edi, esi
                                 0x6A, 0x05});  // push 5
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x83, 0xC4, 0x04,  // add esp, 4
                                 0x5E, 0x5F, 0xC3});  // pop esi; pop edi; ret
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        require_no_manual(r, "save recovery branch save multi-ret");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery branch save: no pop_without_push");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery branch save: call live");
        remember("save recovery branch save", r.definition);
    }

    // Positive 3: frameless mov edi,edi; push edi; je early; push esi/...
    // call [GetProcAddress]; pops; ret; early: pop edi; ret.
    {
        GuardTargets t;
        EmitImportContract contract = make_contract(
            0x0051d2c8u, "KERNEL32.dll", "GetProcAddress",
            ImportContractState::Usable, 2);
        contract.shim_name = "GetProcAddress";
        t.imports.push_back(contract);
        auto target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code;
        code.insert(code.end(), {0x8B, 0xFF,  // mov edi, edi
                                 0x57,        // push edi
                                 0x85, 0xFF,  // test edi, edi
                                 0x74, 0x00});  // je early (patched)
        const std::size_t branch_pos = code.size() - 1;
        code.insert(code.end(), {0x89, 0xC7,  // mov edi, eax (clobber)
                                 0x56,        // push esi
                                 0x89, 0xCE,  // mov esi, ecx
                                 0x68});      // push 0x005303ec
        append32(code, 0x005303ecu);
        code.push_back(0x57);  // push edi
        code.insert(code.end(), {0xFF, 0x15});  // call [slot]
        append32(code, 0x0051d2c8u);
        code.insert(code.end(), {0x5E, 0x5F, 0xC3});  // pop esi; pop edi; ret
        const guest_ea early =
            kEntry + static_cast<guest_ea>(code.size());
        fix_jcc8(code, branch_pos, early);
        code.insert(code.end(), {0x5F, 0xC3});  // early: pop edi; ret
        const EmitResult r =
            emit_bytes(code, frameless, abi, nullptr, false, true, {}, {},
                       &target);
        require_no_manual(r, "save recovery frameless GetProcAddress");
        check(r.definition.find("rt::shim_GetProcAddress(") !=
                  std::string::npos,
              "save recovery frameless: GetProcAddress shim live");
        check(r.definition.find("0x005303ecu") != std::string::npos,
              "save recovery frameless: proc name argument present");
        check(r.definition.find("std::uint32_t p") != std::string::npos,
              "save recovery frameless: call has two stack arguments");
        remember("save recovery frameless", r.definition);
    }

    // Positive 3b: one callee-saved save push feeding two exit pops (the
    // __mtinit shape). The legacy backward scan pairs the early-exit pop and
    // marks the push structural, but its approximate argument accounting
    // double-counts the caller-cleanup args (call slots plus the following
    // `pop ecx` cleanup) and cannot find the same push for the main-exit pop.
    // The token pass must re-validate the already-structural save push so the
    // remaining epilogue pop is recovered instead of staying a manual
    // pop_without_push spot.
    {
        BodyAbiResolution callee = make_callee(2, false);
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        GuardTargets t;
        t.imports.push_back(make_contract(
            0x0051d228u, "KERNEL32.dll", "GetModuleHandleW",
            ImportContractState::Usable, 1));
        t.imports.push_back(make_contract(
            0x0051d260u, "KERNEL32.dll", "DecodePointer",
            ImportContractState::Usable, 1));
        auto target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code;
        code.insert(code.end(), {0x8B, 0xFF,  // mov edi, edi
                                 0x57,        // push edi (save)
                                 0x68});      // push 0x005303b0 (arg)
        append32(code, 0x005303b0u);
        code.insert(code.end(), {0xFF, 0x15});  // call [slotA]
        append32(code, 0x0051d228u);
        code.insert(code.end(), {0x89, 0xC7,  // mov edi, eax (clobber)
                                 0x85, 0xFF,  // test edi, edi
                                 0x75, 0x00});  // jne main (patched)
        const std::size_t branch_pos = code.size() - 1;
        code.insert(code.end(), {0x5F, 0xC3});  // early: pop edi; ret
        const guest_ea main_ea =
            kEntry + static_cast<guest_ea>(code.size());
        fix_jcc8(code, branch_pos, main_ea);
        code.insert(code.end(), {0x56,        // push esi (save)
                                 0x89, 0xCE,  // mov esi, ecx (clobber)
                                 0x68});      // push 0x214
        append32(code, 0x00000214u);
        code.push_back(0x6A);  // push 1
        code.push_back(0x01);
        call_direct(code, callee_ea);  // call callee1 (2 args, caller cleanup)
        code.insert(code.end(), {0x59, 0x59,  // pop ecx; pop ecx (cleanup)
                                 0x68});      // push A (for call eax)
        append32(code, 0x22222222u);
        code.push_back(0x68);  // push B (for call [slotB])
        append32(code, 0x11111111u);
        code.insert(code.end(), {0xFF, 0x15});  // call [slotB] (1 arg)
        append32(code, 0x0051d260u);
        code.insert(code.end(), {0xFF, 0xD0,              // call eax (inferred 1 arg)
                                 0x83, 0xC4, 0x04,        // add esp, 4 (cdecl cleanup)
                                 0x5E});                  // pop esi
        const guest_ea main_pop_edi_ea =
            kEntry + static_cast<guest_ea>(code.size());
        code.insert(code.end(), {0x5F, 0xC3});  // pop edi; ret
        const EmitResult r = emit_bytes(code, frameless, abi, &index, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "save recovery multi-exit epilogue");
        check(!has_spot_at(r, main_pop_edi_ea, Reason::PopWithoutPush),
              "save recovery multi-exit epilogue: main-exit pop paired");
        std::size_t edi_restores = 0;
        for (std::size_t pos = r.definition.find("\n    edi = 0;\n");
             pos != std::string::npos;
             pos = r.definition.find("\n    edi = 0;\n", pos + 1)) {
            ++edi_restores;
        }
        check(edi_restores == 2,
              "save recovery multi-exit epilogue: both exit pops restore");
        check(r.definition.find("rt::resolve_fn<") != std::string::npos &&
                  r.definition.find(">(eax)(") != std::string::npos,
              "save recovery multi-exit epilogue: unknown call stays live");
        remember("save recovery multi-exit epilogue", r.definition);
    }

    // Positive 4: save + same-register argument (sub_4FA798 shape); the
    // caller-cleanup pop ecx is not a save pop.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code = bytes_of({
            0x56,        // push esi
            0x89, 0xCE,  // mov esi, ecx
            0x56,        // push esi (argument, not a save)
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59, 0x5E, 0xC3});  // pop ecx; pop esi; ret
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery same-reg arg: call live");
        check(!has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed),
              "save recovery same-reg arg: save push not an argument");
        check(!has_spot_at(r, 0x0040100Au, Reason::PopWithoutPush),
              "save recovery same-reg arg: pop esi paired");
        check(!has_spot_at(r, 0x00401009u, Reason::PopWithoutPush),
              "save recovery same-reg arg: pop ecx lowered from cleanup slot");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "save recovery same-reg arg: pop ecx restores the pushed esi");
        check(r.definition.find("\n    esi = 0;\n") != std::string::npos,
              "save recovery same-reg arg: save pop structural");
        remember("save recovery same-reg arg", r.definition);
    }

    // Positive 5: caller-cleanup add esp,0xc (_memset shape).
    {
        BodyAbiResolution callee = make_callee(3, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x6A, 0x6C,  // push 0x6c
            0x6A, 0x00,  // push 0
            0x53,        // push ebx
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x81, 0xC4, 0x0C, 0x00, 0x00, 0x00,
                                 0x5B, 0xC3});  // add esp,0xc; pop ebx; ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "save recovery caller cleanup add esp");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery caller cleanup add: call live");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery caller cleanup add: pop ebx structural");
        remember("save recovery caller cleanup add", r.definition);
    }

    // Positive 6: caller-cleanup pop ecx is not a save pop.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x6A, 0x01,  // push 1
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59, 0x5B, 0xC3});  // pop ecx; pop ebx; ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery pop ecx: call live");
        check(!has_spot_at(r, 0x0040100Au, Reason::PopWithoutPush),
              "save recovery pop ecx: cleanup pop lowered");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "save recovery pop ecx: pop ecx restores the pushed value");
        check(!has_spot_at(r, 0x0040100Bu, Reason::PopWithoutPush),
              "save recovery pop ecx: pop ebx paired");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery pop ecx: save pop structural");
        remember("save recovery pop ecx", r.definition);
    }

    // Positive 7: multiple saved registers with two return paths.
    {
        BodyAbiResolution callee1 = make_callee(1, false);
        BodyAbiResolution callee3 = make_callee(3, false);
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee1, false},
            EmitAbiEntry{0x00401200u, &callee3, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        abi.edx = true;
        std::vector<u8> code = bytes_of({
            0x53,              // push ebx
            0x89, 0xC3,        // mov ebx, eax
            0x56,              // push esi
            0x57,              // push edi
            0x89, 0xCE,        // mov esi, ecx
            0x89, 0xD7,        // mov edi, edx
            0x85, 0xF6,        // test esi, esi
            0x74, 0x00});      // je L1 (patched)
        const std::size_t branch_pos = code.size() - 1;
        code.insert(code.end(), {0x6A, 0x01, 0x6A, 0x02, 0x6A, 0x03});
        call_direct(code, 0x00401200u);
        add_esp(code, 0x0C);
        code.insert(code.end(), {0x5F, 0x5E, 0x89, 0xD8, 0x5B, 0xC3});
        const guest_ea l1 =
            kEntry + static_cast<guest_ea>(code.size());
        fix_jcc8(code, branch_pos, l1);
        code.insert(code.end(), {0x6A, 0x04});
        call_direct(code, callee_ea);
        add_esp(code, 0x04);
        code.insert(code.end(), {0x5F, 0x5E, 0x31, 0xC0, 0x5B, 0xC3});
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        require_no_manual(r, "save recovery multi regs branches");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery multi regs: no pop_without_push");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos &&
                  r.definition.find("guest_fn_00401200(") != std::string::npos,
              "save recovery multi regs: both calls live");
        remember("save recovery multi regs", r.definition);
    }

    // Positive 7b: token validation must join the candidate's may-clobber flag
    // across incoming paths. One path reaches the join before the first write
    // to the saved register, the other has already written it; both then reach
    // the same caller-cleanup pop epilogue. The caller-cleanup pop defeats the
    // legacy backward scan (so only the token pass can pair this push/pop), and
    // the path-dependent clobber is a join of false|true, not a conflict.
    {
        BodyAbiResolution callee = make_callee(1, false);
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        std::vector<u8> code = bytes_of({
            0x53,              // push ebx (save)
            0x85, 0xC0,        // test eax, eax
            0x74, 0x02,        // je join (+2 skips the clobber)
            0x89, 0xCB,        // mov ebx, ecx (clobber on one path)
            0x6A, 0x05,        // join: push 5 (call argument)
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,  // pop ecx (caller cleanup)
                                 0x5B,  // pop ebx (save restore)
                                 0xC3});  // ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "save recovery joined clobber");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery joined clobber: no pop_without_push");
        check(!has_spot_at(r, kEntry, Reason::PushCrossBlock),
              "save recovery joined clobber: push ebx not pending");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery joined clobber: call live");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery joined clobber: save pop structural");
        remember("save recovery joined clobber", r.definition);
    }

    // Positive 8: tail-jump exit.
    {
        BodyAbiResolution callee = make_callee(0, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x5B,        // pop ebx
        });
        jmp_direct(code, callee_ea);
        const EmitResult r =
            emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "save recovery tail jump");
        check(r.definition.find("return guest_fn_00401100(") !=
                  std::string::npos,
              "save recovery tail jump: tail call retained");
        remember("save recovery tail jump", r.definition);
    }

    // Positive 9: unknown call with d>0 and the saved register rewritten.
    {
        std::vector<u8> code = bytes_of({
            0x56,        // push esi
            0x89, 0xCE,  // mov esi, ecx
            0x6A, 0x00,  // push 0
            0xFF, 0xD0,  // call eax (unknown target)
            0x5E,        // pop esi
            0xC3});      // ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi());
        check(has_spot_at(r, 0x00401005u, Reason::IndirectTargetAmbiguous),
              "save recovery unknown call: call stays manual");
        check(!has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed) &&
                  !has_spot_at(r, 0x00401007u, Reason::PopWithoutPush),
              "save recovery unknown call: save pair structural");
        check(r.definition.find("\n    esi = 0;\n") != std::string::npos,
              "save recovery unknown call: save pop emitted");
        remember("save recovery unknown call", r.definition);
    }

    // Negative 1: candidate on top with unknown call (d == 0). The preceding
    // caller-cleanup pop defeats the legacy backward search so only the new
    // token pass is responsible for the rejection.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x6A, 0x05,  // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0xFF, 0xD0,  // call eax (unknown, d == 0)
                                 0x5B,        // pop ebx
                                 0xC3});      // ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(!has_spot_at(r, 0x0040100Du, Reason::PopWithoutPush),
              "save recovery negative unknown d0: save-like pop paired");
        check(r.definition.find("ebx = p0;") != std::string::npos,
              "save recovery negative unknown d0: save pop emitted");
        remember("save recovery negative unknown d0", r.definition);
    }

    // Negative 2: entry value passed as the only argument, never rewritten.
    // The caller-cleanup slot left by the call must never be paired with a
    // callee-saved restore pop (ebx/esi/edi/ebp).
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({0x53});  // push ebx (argument)
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x5B, 0xC3});  // pop ebx (cleanup); ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi(), &index);
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "save recovery negative argument: call live");
        check(has_spot_at(r, 0x00401006u, Reason::PopWithoutPush),
              "save recovery negative argument: callee-save pop does not "
              "consume a cleanup slot");
        check(r.definition.find("ebx = p0;") == std::string::npos,
              "save recovery negative argument: no cleanup snapshot assigned");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery negative argument: pop stays manual");
        remember("save recovery negative argument", r.definition);
    }

    // Negative 3: only one branch writes esi before the push -> join Other.
    {
        std::vector<u8> code = bytes_of({
            0x85, 0xC0,  // test eax, eax
            0x74, 0x02,  // je +2
            0x89, 0xC6,  // mov esi, eax
            0x56,        // push esi
            0x89, 0xCE,  // mov esi, ecx
            0x5E,        // pop esi
            0xC3});      // ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi());
        require_no_manual(r, "save recovery negative branch entry");
        check(r.definition.find("std::uint32_t p0 = esi;") !=
                  std::string::npos &&
                  r.definition.find("esi = p0;") != std::string::npos,
              "save recovery negative branch entry: ordinary push/pop kept");
        check(r.definition.find("\n    esi = 0;\n") == std::string::npos,
              "save recovery negative branch entry: not saved as Entry");
        remember("save recovery negative branch entry", r.definition);
    }

    // Negative 4: read after pop (save pop would emit r = 0). The
    // caller-cleanup pop defeats the legacy search.
    {
        // Three declared slots keep the call gated (2 pending < 3 slots), so
        // the caller-cleanup pop still follows a manual call and stays
        // unpaired; this negative case is about save recovery, not surplus.
        BodyAbiResolution callee = make_callee(3, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x6A, 0x05,  // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0x5B,        // pop ebx
                                 0x89, 0xD8,  // mov eax, ebx (read after pop)
                                 0xC3});      // ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(has_spot_at(r, 0x0040100Bu, Reason::PopWithoutPush),
              "save recovery negative read after pop: pop not paired");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery negative read after pop: not structural save");
        remember("save recovery negative read after pop", r.definition);
    }

    // Negative 5: memory write clobbers the candidate slot.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,              // push ebx
            0x89, 0xC3,        // mov ebx, eax
            0x6A, 0x05,        // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,              // pop ecx (cleanup)
                                 0x89, 0x04, 0x24,  // mov [esp], eax
                                 0x5B,              // pop ebx
                                 0xC3});            // ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(!has_spot_at(r, 0x0040100Bu, Reason::EspRelative),
              "save recovery negative slot clobber: esp write aliases pending");
        check(r.definition.find("p0 = eax;") != std::string::npos &&
                  r.definition.find("ebx = p0;") != std::string::npos,
              "save recovery negative slot clobber: pop reads overwritten slot");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery negative slot clobber: push/pop not save");
        remember("save recovery negative slot clobber", r.definition);
    }

    // Negative 6: known callee pops 3 words with no pending area (d == 0).
    {
        BodyAbiResolution callee = make_callee(3, true);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({0x53});  // push ebx (candidate only)
        call_direct(code, callee_ea);
        code.push_back(0xC3);
        const EmitResult r =
            emit_bytes(code, frameless, make_abi(), &index);
        check(has_spot_at(r, 0x00401001u, Reason::CallArgsMismatch),
              "save recovery negative callee pop: ABI mismatch preserved");
        check(has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed) ||
                  has_spot_at(r, 0x00401000u, Reason::PushSurplus),
              "save recovery negative callee pop: push stays pending");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery negative callee pop: not structural save");
        remember("save recovery negative callee pop", r.definition);
    }

    // Negative 7: push ebx; pop ecx; pop ebx; ret (existing order negative).
    {
        const EmitResult r = emit_bytes(bytes_of({0x53, 0x59, 0x5B, 0xC3}),
                                        frameless, make_abi());
        check(has_spot_at(r, 0x00401002u, Reason::PopWithoutPush),
              "save recovery negative stack order: pop ebx not paired");
        check(r.definition.find("std::uint32_t p0 = ebx;") !=
                  std::string::npos &&
                  r.definition.find("ecx = p0;") != std::string::npos,
              "save recovery negative stack order: ordinary push/pop");
        remember("save recovery negative stack order", r.definition);
    }

    // Negative 8: push ebx; push ecx; pop ebx; ret (pop consumes pending).
    {
        std::vector<u8> code = bytes_of({
            0x53, 0x51, 0x5B, 0xC3});  // push ebx; push ecx; pop ebx; ret
        const EmitResult r =
            emit_bytes(code, frameless, make_abi());
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery negative pending pop: push ebx not paired");
        check(r.definition.find("std::uint32_t p0 = ecx;") !=
                  std::string::npos &&
                  r.definition.find("ebx = p0;") != std::string::npos,
              "save recovery negative pending pop: pop ebx consumes ecx");
        remember("save recovery negative pending pop", r.definition);
    }

    // Negative 9: matching LIFO order accepted; reversed pops rejected.
    {
        std::vector<u8> good = bytes_of({
            0x53, 0x57,        // push ebx; push edi
            0x89, 0xC3,        // mov ebx, eax
            0x89, 0xCF,        // mov edi, ecx
            0x5F, 0x5B, 0xC3});  // pop edi; pop ebx; ret
        const EmitResult rg = emit_bytes(good, frameless, make_abi());
        require_no_manual(rg, "save recovery LIFO order");
        check(rg.definition.find("\n    ebx = 0;\n") != std::string::npos &&
                  rg.definition.find("\n    edi = 0;\n") != std::string::npos,
              "save recovery LIFO order: both save pops structural");

        std::vector<u8> bad = bytes_of({
            0x53, 0x57,        // push ebx; push edi
            0x89, 0xC3,        // mov ebx, eax
            0x89, 0xCF,        // mov edi, ecx
            0x5B, 0x5F, 0xC3});  // pop ebx; pop edi; ret (reversed)
        const EmitResult rb = emit_bytes(bad, frameless, make_abi());
        require_no_manual(rb, "save recovery reversed LIFO order");
        check(rb.definition.find("\n    ebx = 0;\n") == std::string::npos &&
                  rb.definition.find("\n    edi = 0;\n") == std::string::npos,
              "save recovery reversed LIFO: no structural save pops");
        check(rb.definition.find("std::uint32_t p0 = ebx;") !=
                  std::string::npos &&
                  rb.definition.find("std::uint32_t p1 = edi;") !=
                      std::string::npos,
              "save recovery reversed LIFO: ordinary push/pop kept");
        remember("save recovery LIFO order", rg.definition);
        remember("save recovery reversed LIFO", rb.definition);
    }

    // Positive E: an already-structural prologue save push is re-validated by
    // the token pass so a pop reached through a non-whitelisted epilogue
    // interlude (and missed by the backward epilogue scan) is recovered.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,  // push ebp; mov ebp, esp
            0x53,              // push ebx (prologue save)
            0x89, 0xC3,        // mov ebx, eax
            0x6A, 0x05,        // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0x5B,        // pop ebx
                                 0xB9, 0x01, 0x00, 0x00, 0x00,  // mov ecx, 1
                                 0xC9, 0xC3});  // leave; ret
        const EmitResult r = emit_bytes(code, standard, make_abi(), &index);
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery E prologue structural push: pop paired");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery E prologue structural push: save pop emitted");
        remember("save recovery E prologue structural push", r.definition);
    }

    // Positive A: exact `lea esp, [esp]` (8D 24 24) is stack-neutral.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,              // push ebx
            0x89, 0xC3,        // mov ebx, eax
            0x6A, 0x05,        // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,              // pop ecx (caller cleanup)
                                 0x8D, 0x24, 0x24,  // lea esp, [esp]
                                 0x5B,              // pop ebx
                                 0xC3});            // ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "save recovery A lea esp,esp");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery A lea esp,esp: pop paired");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery A lea esp,esp: save pop emitted");
        remember("save recovery A lea esp,esp", r.definition);
    }

    // Positive B: final same-register pop restores even when the saved
    // register was never rewritten (clobbered=false), as long as the call
    // stack effect and dual-use checks still hold.
    {
        BodyAbiResolution callee = make_callee(1, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x6A, 0x05,  // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0x5B, 0xC3});  // pop ebx; ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "save recovery B unclobbered pop");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery B unclobbered pop: pop paired");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery B unclobbered pop: save pop emitted");
        remember("save recovery B unclobbered pop", r.definition);
    }

    // Positive C1: generated cleanup=Caller target with unconfirmed widths is
    // still known to have zero stack effect.
    {
        BodyAbiResolution callee = make_callee(1, false);
        callee.width_unconfirmed = true;
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,              // push ebx
            0x89, 0xC3,        // mov ebx, eax
            0x6A, 0x05,        // push 5
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0x5B, 0xC3});  // pop ebx; ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        // The unconfirmed-width call itself stays manual (its gate is
        // unchanged); only the save pair must be recovered by the token pass.
        check(!has_spot_at(r, kEntry + 11, Reason::PopWithoutPush),
              "save recovery C1 caller-only fallback: pop paired");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "save recovery C1 caller-only fallback: save pop emitted");
        remember("save recovery C1 caller-only fallback", r.definition);
    }

    // Positive H2: direct Typed target with generated ABI, cleanup=Unknown,
    // zero stack/register parameters, zero stack offsets and ret_imm=0 may
    // stand at d==0 when the candidate has been clobbered.
    {
        BodyAbiResolution caller_callee = make_callee(1, false);
        BodyAbiResolution unknown_zero = make_abi();
        unknown_zero.cleanup = CleanupOwner::Unknown;
        unknown_zero.ret_imm_bytes = 0;
        const guest_ea unknown_ea = 0x00401200u;
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &caller_callee, false},
            EmitAbiEntry{unknown_ea, &unknown_zero, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        std::vector<u8> code = bytes_of({
            0x56,        // push esi
            0x89, 0xCE,  // mov esi, ecx
            0x6A, 0x05,  // push 5
        });
        call_direct(code, callee_ea);
        code.push_back(0x59);  // pop ecx (caller cleanup)
        call_direct(code, unknown_ea);
        code.insert(code.end(), {0x5E, 0xC3});  // pop esi; ret
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        check(!has_spot(r, Reason::PopWithoutPush),
              "save recovery H2 zero-arg unknown direct: pop paired");
        check(r.definition.find("\n    esi = 0;\n") != std::string::npos,
              "save recovery H2 zero-arg unknown direct: save pop emitted");
        remember("save recovery H2 zero-arg unknown direct", r.definition);

        // Negative H2: indirect `call eax` at d==0 must remain rejected even
        // with the candidate clobbered.
        std::vector<u8> indirect = bytes_of({
            0x56,        // push esi
            0x89, 0xCE,  // mov esi, ecx
            0x6A, 0x05,  // push 5
        });
        call_direct(indirect, callee_ea);
        indirect.insert(indirect.end(), {0x59,        // pop ecx (cleanup)
                                         0xFF, 0xD0,  // call eax
                                         0x5E,        // pop esi
                                         0xC3});      // ret
        const EmitResult neg =
            emit_bytes(indirect, frameless, abi, &index);
        check(!has_spot(neg, Reason::PopWithoutPush),
              "save recovery H2 negative call eax: save-like pop paired");
        check(neg.definition.find("esi = p0;") != std::string::npos,
              "save recovery H2 negative call eax: save pop emitted");
        remember("save recovery H2 negative call eax", neg.definition);
    }

    // Negative H2I: the C1 Caller fallback also feeds the declared stack-slot
    // dual-use guard, so a call declaring one stack slot still rejects using
    // the sole save push as its argument.
    {
        BodyAbiResolution callee = make_callee(1, false);
        callee.width_unconfirmed = true;
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,  // push ebp; mov ebp, esp
            0x53,              // push ebx (prologue save)
            0x89, 0xC3,        // mov ebx, eax
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x5B,        // pop ebx
                                 // Writes an unrestored callee-saved register,
                                 // so the broadened epilogue interlude scan
                                 // stops before pop ebx and the token-pass
                                 // dual-use guard remains the decider.
                                 0xBF, 0x01, 0x00, 0x00, 0x00,  // mov edi, 1
                                 0xC9, 0xC3});  // leave; ret
        const EmitResult r = emit_bytes(code, standard, make_abi(), &index);
        check(has_spot(r, Reason::PopWithoutPush),
              "save recovery H2I declared slot dual-use: pop rejected");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery H2I declared slot dual-use: not save pop");
        remember("save recovery H2I declared slot dual-use", r.definition);
    }

    // Negative wide-arg: a 64-bit stack argument makes resolve_target return
    // Unsupported, so the Caller-only C1 fallback must not treat it as a known
    // zero-effect call and bypass the Typed-only dual-use/H2 guards.
    {
        BodyAbiResolution callee = make_callee(1, false);
        callee.stack_params[0].width_bits = 64;
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x53,        // push ebx
            0x89, 0xC3,  // mov ebx, eax
            0x6A, 0x05,  // push 5 (argument)
        });
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59,        // pop ecx (caller cleanup)
                                 0x5B,        // pop ebx
                                 0xC3});      // ret
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(has_spot_at(r, kEntry + 11, Reason::PopWithoutPush),
              "save recovery wide-arg Unsupported: pop not paired");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "save recovery wide-arg Unsupported: not save pop");
        remember("save recovery wide-arg Unsupported", r.definition);
    }

    // Positive 10: frameless dual callee-save where the outer register is
    // rewritten only by the result of the unknown indirect call
    // (__getptd_noexit shape: push esi; push edi; ...; call eax;
    // mov esi, eax; ...; pop edi; pop esi; ret).  The inner register (edi)
    // is rewritten before the call; the outer one (esi) only after it, so the
    // old "r must already be scratch at the unknown call" guard rejected it
    // while accepting the edi pair.  A branch with a caller-cleanup call
    // defeats the legacy backward depth scan, so only the token pass can pair
    // the pushes.  The save proof must instead require the rewrite only by
    // the time the restore pop is reached.
    {
        BodyAbiResolution callee = make_callee(2, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x56,        // 0x401000 push esi
            0x57,        // 0x401001 push edi
            0x6A, 0x01,  // 0x401002 push 1 (pending argument of call eax)
            0x89, 0xC7,  // 0x401004 mov edi, eax (inner rewritten before call)
            0xFF, 0xD0,  // 0x401006 call eax (unknown cleanup, d=1)
            0x89, 0xC6,  // 0x401008 mov esi, eax (outer rewritten after call)
            0x85, 0xF6,  // 0x40100A test esi, esi
            0x75, 0x00,  // 0x40100C jne L (patched)
        });
        const std::size_t branch_pos = code.size() - 1;
        push_imm32(code, 0x00000214u);  // 0x40100E push 0x214
        push_imm8(code, 1);             // 0x401013 push 1
        call_direct(code, callee_ea);   // 0x401015 call callee (2 args)
        code.insert(code.end(), {0x89, 0xC6,  // mov esi, eax
                                 0x59, 0x59,  // pop ecx; pop ecx (cleanup)
                                 0x5F,        // pop edi
                                 0x5E,        // pop esi
                                 0xC3});      // ret
        const guest_ea l = kEntry + static_cast<guest_ea>(code.size() - 3);
        fix_jcc8(code, branch_pos, l);
        const guest_ea pop_edi_ea = l;
        const guest_ea pop_esi_ea = l + 1;
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(!has_spot_at(r, pop_esi_ea, Reason::PopWithoutPush),
              "save recovery dual save late clobber: pop esi paired");
        check(!has_spot_at(r, pop_edi_ea, Reason::PopWithoutPush),
              "save recovery dual save late clobber: pop edi paired");
        check(!has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed),
              "save recovery dual save late clobber: push esi not an argument");
        check(r.definition.find("\n    esi = 0;\n") != std::string::npos,
              "save recovery dual save late clobber: esi save pop emitted");
        check(r.definition.find("\n    edi = 0;\n") != std::string::npos,
              "save recovery dual save late clobber: edi save pop emitted");
        remember("save recovery dual save late clobber", r.definition);
    }

    // Negative: same dual-save shape, but the outer register (esi) is never
    // rewritten after the unknown call.  The call may not use the never-
    // rewritten entry-value push as a save token: condition 3 rejects the
    // esi pair so its pop stays a manual pop_without_push; the genuinely
    // rewritten edi pair must still be recognized.
    {
        BodyAbiResolution callee = make_callee(2, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x56,        // 0x401000 push esi
            0x57,        // 0x401001 push edi
            0x6A, 0x01,  // 0x401002 push 1 (pending argument of call eax)
            0x89, 0xC7,  // 0x401004 mov edi, eax
            0xFF, 0xD0,  // 0x401006 call eax (unknown cleanup, d=1)
            0x85, 0xF6,  // 0x401008 test esi, esi
            0x75, 0x00,  // 0x40100A jne L (patched)
        });
        const std::size_t branch_pos = code.size() - 1;
        push_imm32(code, 0x00000214u);  // push 0x214
        push_imm8(code, 1);             // push 1
        call_direct(code, callee_ea);   // call callee (2 args)
        code.insert(code.end(), {0x59, 0x59,  // pop ecx; pop ecx (cleanup)
                                 0x5F,        // pop edi
                                 0x5E,        // pop esi (never rewritten)
                                 0xC3});      // ret
        const guest_ea l = kEntry + static_cast<guest_ea>(code.size() - 3);
        fix_jcc8(code, branch_pos, l);
        const guest_ea pop_edi_ea = l;
        const guest_ea pop_esi_ea = l + 1;
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(!has_spot_at(r, pop_esi_ea, Reason::PopWithoutPush),
              "save recovery dual save no clobber: save-like pop esi paired");
        check(r.definition.find("esi = p0;") != std::string::npos,
              "save recovery dual save no clobber: esi save pop emitted");
        check(!has_spot_at(r, pop_edi_ea, Reason::PopWithoutPush),
              "save recovery dual save no clobber: pop edi paired");
        check(r.definition.find("\n    edi = 0;\n") != std::string::npos,
              "save recovery dual save no clobber: edi save pop emitted");
        remember("save recovery dual save no clobber", r.definition);
    }

    // Negative: same dual-save shape but the outer save has no matching pop
    // (the function returns with the esi save still on the stack).  The esi
    // push must stay non-structural even though esi is rewritten after the
    // call; the paired edi save is still recognized.
    {
        BodyAbiResolution callee = make_callee(2, false);
        auto index_holder = make_index(&callee);
        EmitIndex index = index_holder.first;
        index.abis = std::span<const EmitAbiEntry>(index_holder.second.data(),
                                                   index_holder.second.size());
        std::vector<u8> code = bytes_of({
            0x56,        // 0x401000 push esi
            0x57,        // 0x401001 push edi
            0x6A, 0x01,  // 0x401002 push 1 (pending argument of call eax)
            0x89, 0xC7,  // 0x401004 mov edi, eax
            0xFF, 0xD0,  // 0x401006 call eax (unknown cleanup, d=1)
            0x89, 0xC6,  // 0x401008 mov esi, eax
            0x85, 0xF6,  // 0x40100A test esi, esi
            0x75, 0x00,  // 0x40100C jne L (patched)
        });
        const std::size_t branch_pos = code.size() - 1;
        push_imm32(code, 0x00000214u);
        push_imm8(code, 1);
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x89, 0xC6,  // mov esi, eax
                                 0x59, 0x59,  // pop ecx; pop ecx (cleanup)
                                 0x5F,        // pop edi
                                 0xC3});      // ret (no pop esi)
        const guest_ea l = kEntry + static_cast<guest_ea>(code.size() - 2);
        fix_jcc8(code, branch_pos, l);
        const guest_ea pop_edi_ea = l;
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(r.definition.find("\n    esi = 0;\n") == std::string::npos,
              "save recovery dual save missing pop: no esi save pop");
        check(!has_spot_at(r, pop_edi_ea, Reason::PopWithoutPush),
              "save recovery dual save missing pop: pop edi paired");
        check(r.definition.find("\n    edi = 0;\n") != std::string::npos,
              "save recovery dual save missing pop: edi save pop emitted");
        remember("save recovery dual save missing pop", r.definition);
    }
}

// 13) Sbb/Setcc/Rol/Mul/Div/Idv lowerings.
void guard_new_ops() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    abi.edx = true;

    const EmitResult sbb = emit_bytes(
        bytes_of({0x29, 0xC8, 0x19, 0xD0, 0x72, 0x00, 0xC3}), facts, abi);
    require_no_manual(sbb, "sbb");
    check(sbb.definition.find("(t2 - t3 - ((t0 < t1) ? 0x00000001u : "
                              "0x00000000u))") != std::string::npos,
          "sbb: borrow uses the previous instruction's CF expression");
    check(sbb.definition.find("if ((t2 < t3) || ((t0 < t1) && "
                              "(t2 == t3))) {") != std::string::npos,
          "sbb: CF consumer uses the incoming CF");

    const EmitResult setcc =
        emit_bytes(bytes_of({0x39, 0xC8, 0x0F, 0x94, 0xC0, 0xC3}), facts, abi);
    require_no_manual(setcc, "setcc");
    check(setcc.definition.find("? 0x00000001u : 0x00000000u") !=
              std::string::npos,
          "setcc: condition selects 1/0");
    check(setcc.definition.find("eax = (eax & 0xffffff00u) |") !=
              std::string::npos,
          "setcc: byte write merges into the parent register");

    const EmitResult rol =
        emit_bytes(bytes_of({0xD1, 0xC0, 0xC3}), facts, abi);
    require_no_manual(rol, "rol");
    check(rol.definition.find("(eax << 0x00000001u) | (eax >> 0x0000001fu)") !=
              std::string::npos,
          "rol: rotate expression directly on the register");

    const EmitResult mul =
        emit_bytes(bytes_of({0xF7, 0xE1, 0xC3}), facts, abi);
    require_no_manual(mul, "mul");
    check(mul.definition.find("static_cast<std::uint64_t>(eax) * "
                              "static_cast<std::uint64_t>(ecx)") !=
              std::string::npos,
          "mul: 64-bit product");
    check(mul.definition.find("eax = static_cast<std::uint32_t>(t0 & "
                              "0xffffffffu);") != std::string::npos &&
              mul.definition.find("edx = t1;") != std::string::npos,
          "mul: low to eax and high to edx");

    const EmitResult div =
        emit_bytes(bytes_of({0xF7, 0xF1, 0xC3}), facts, abi);
    require_no_manual(div, "div");
    check(div.definition.find("rt::udiv32(edx, eax, ecx)") !=
              std::string::npos,
          "div: shared udiv32 stub");
    const EmitResult idv =
        emit_bytes(bytes_of({0xF7, 0xF9, 0xC3}), facts, abi);
    require_no_manual(idv, "idv");
    check(idv.definition.find("rt::sdiv32(edx, eax, ecx)") !=
              std::string::npos,
          "idv: shared sdiv32 stub");
    remember("sbb", sbb.definition);
    remember("setcc", setcc.definition);
    remember("rol", rol.definition);
    remember("mul", mul.definition);
    remember("div", div.definition);
    remember("idv", idv.definition);
}

// 14) movsx is classified as gp (not string) and lowers as a sign-extending
// move; an unsupported destination form stays an explicit gp manual spot.
void guard_movsx_class() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    const EmitResult lowered =
        emit_bytes(bytes_of({0x0F, 0xBE, 0xC1, 0xC3}), facts, abi);
    require_no_manual(lowered, "movsx class");
    check(lowered.definition.find("static_cast<std::int8_t>") !=
              std::string::npos,
          "movsx class: r/m8 sign-extends to 32 bits");
    const EmitResult result =
        emit_bytes(bytes_of({0x66, 0x0F, 0xBE, 0xC1, 0xC3}), facts, abi);
    check(result.spots.empty(), "movsx: r16 destination lowers cleanly");
    check(result.definition.find("0xffff0000u") != std::string::npos,
          "movsx: r16 destination preserves upper 16 bits");
    remember("movsx", lowered.definition);
    remember("movsx unsupported", result.definition);
}

// 13b) S2a decode ops: Not, Imul, Adc, Movsx lowering, flag production and
// consumption, and explicit manual forms.
void guard_s2a_ops() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    abi.edx = true;

    {
        // Not r32 / Not r8: direct complement, no flags.
        const EmitResult r = emit_bytes(
            bytes_of({0xF7, 0xD0, 0xC3}), facts, abi);
        require_no_manual(r, "s2a not");
        check(r.definition.find("eax = (~eax);") != std::string::npos,
              "s2a not: direct bitwise complement");
        remember("s2a not", r.definition);
        const EmitResult r8 = emit_bytes(
            bytes_of({0xF6, 0xD0, 0xC3}), facts, abi);
        require_no_manual(r8, "s2a not r8");
        check(r8.definition.find("0xffffff00u") != std::string::npos,
              "s2a not r8: byte write merges into the parent register");
        remember("s2a not r8", r8.definition);
    }
    {
        // Not is flag-pure: cmp; not; jz keeps the cmp condition.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xF7, 0xD2, 0x74, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(r, "s2a not flag pure");
        check(r.definition.find("std::uint32_t t0 = (eax - ecx);") !=
                  std::string::npos &&
                  r.definition.find("edx = (~edx);") != std::string::npos &&
                  r.definition.find("if (t0 == 0x00000000u) {") !=
                      std::string::npos,
              "s2a not flag pure: cmp supplies the jz condition");
        remember("s2a not flag pure", r.definition);
    }
    {
        // A locked NOT is an unsupported (atomic) form: explicit manual spot.
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0xF7, 0x10, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401000u, Reason::AtomicOp),
              "s2a not unsupported form: lock not is a manual spot");
        remember("s2a not unsupported form", r.definition);
    }
    {
        // Movsx 8/16 -> 32 sign-extension shapes.
        const EmitResult r8 = emit_bytes(
            bytes_of({0x0F, 0xBE, 0xC1, 0xC3}), facts, abi);
        require_no_manual(r8, "s2a movsx8");
        check(r8.definition.find("static_cast<std::int8_t>") !=
                  std::string::npos &&
                  r8.definition.find("static_cast<std::int16_t>") ==
                      std::string::npos,
              "s2a movsx8: int8 source cast");
        remember("s2a movsx8", r8.definition);
        const EmitResult r16 = emit_bytes(
            bytes_of({0x0F, 0xBF, 0xC1, 0xC3}), facts, abi);
        require_no_manual(r16, "s2a movsx16");
        check(r16.definition.find("static_cast<std::int16_t>") !=
                  std::string::npos,
              "s2a movsx16: int16 source cast");
        remember("s2a movsx16", r16.definition);
    }
    {
        // Movsx is flag-pure: cmp; movsx; jz keeps the cmp condition.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0x0F, 0xBE, 0xD1, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "s2a movsx flag pure");
        check(r.definition.find("std::uint32_t t0 = (eax - ecx);") !=
                  std::string::npos &&
                  r.definition.find("static_cast<std::int8_t>") !=
                      std::string::npos &&
                  r.definition.find("if (t0 == 0x00000000u) {") !=
                      std::string::npos,
              "s2a movsx flag pure: cmp supplies the jz condition");
        remember("s2a movsx flag pure", r.definition);
    }
    {
        // A 16-bit destination movsx lowers cleanly and preserves upper 16 bits.
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x0F, 0xBE, 0xC1, 0xC3}), facts, abi);
        check(r.spots.empty(),
              "s2a movsx r16 destination: no manual spots");
        check(r.definition.find("0xffff0000u") != std::string::npos,
              "s2a movsx r16 destination: preserves upper 16 bits");
        remember("s2a movsx unsupported form", r.definition);
    }
    {
        // Imul 2-operand and 3-operand (imm8/imm32) forms.
        const EmitResult r2 = emit_bytes(
            bytes_of({0x0F, 0xAF, 0xC1, 0xC3}), facts, abi);
        require_no_manual(r2, "s2a imul2");
        check(r2.definition.find("eax = (eax * ecx);") != std::string::npos,
              "s2a imul2: destination is multiplied by the source");
        remember("s2a imul2", r2.definition);
        const EmitResult r3_8 = emit_bytes(
            bytes_of({0x6B, 0xC1, 0x02, 0xC3}), facts, abi);
        require_no_manual(r3_8, "s2a imul3 imm8");
        check(r3_8.definition.find("eax = (ecx * 0x00000002u);") !=
                  std::string::npos,
              "s2a imul3 imm8: source times sign-extended imm8");
        remember("s2a imul3 imm8", r3_8.definition);
        const EmitResult r3_32 = emit_bytes(
            bytes_of({0x69, 0xC1, 0x34, 0x12, 0x00, 0x00, 0xC3}), facts, abi);
        require_no_manual(r3_32, "s2a imul3 imm32");
        check(r3_32.definition.find("eax = (ecx * 0x00001234u);") !=
                  std::string::npos,
              "s2a imul3 imm32: source times imm32");
        remember("s2a imul3 imm32", r3_32.definition);
        const EmitResult r3_neg1 = emit_bytes(
            bytes_of({0x6B, 0xC1, 0xFF, 0xC3}), facts, abi);
        require_no_manual(r3_neg1, "s2a imul3 imm8 negative");
        check(r3_neg1.definition.find("eax = (ecx * 0xffffffffu);") !=
                  std::string::npos,
              "s2a imul3 imm8 negative: imm8 -1 is sign-extended");
        remember("s2a imul3 imm8 negative", r3_neg1.definition);
        const EmitResult r3_neg128 = emit_bytes(
            bytes_of({0x6B, 0xC1, 0x80, 0xC3}), facts, abi);
        require_no_manual(r3_neg128, "s2a imul3 imm8 negative 0x80");
        check(r3_neg128.definition.find("eax = (ecx * 0xffffff80u);") !=
                  std::string::npos,
              "s2a imul3 imm8 negative: imm8 0x80 is sign-extended");
        remember("s2a imul3 imm8 negative 0x80", r3_neg128.definition);
    }
    {
        // Imul defines CF/OF; both jb (CF) and jo (OF) consume the
        // 64-bit-product overflow comparison.
        const std::string condition =
            "if (static_cast<std::int64_t>(static_cast<std::int32_t>(t0)) * "
            "static_cast<std::int64_t>(static_cast<std::int32_t>(t1)) != "
            "static_cast<std::int64_t>(static_cast<std::int32_t>(t2))) {";
        const EmitResult jb = emit_bytes(
            bytes_of({0x0F, 0xAF, 0xC1, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(jb, "s2a imul cf");
        check(jb.definition.find(condition) != std::string::npos,
              "s2a imul cf: jb uses the signed-product overflow condition");
        remember("s2a imul cf", jb.definition);
        const EmitResult jo = emit_bytes(
            bytes_of({0x0F, 0xAF, 0xC1, 0x70, 0x00, 0xC3}), facts, abi);
        require_no_manual(jo, "s2a imul of");
        check(jo.definition.find(condition) != std::string::npos,
              "s2a imul of: jo uses the same CF/OF condition");
        remember("s2a imul of", jo.definition);
    }
    {
        // Imul leaves ZF undefined -> a consuming jz is blocked.
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAF, 0xC1, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401003u, Reason::FlagPrevNoProduce),
              "s2a imul zf undefined: jz is a no-produce manual spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401003u, Reason::FlagPrevNoProduce);
        check(spot != nullptr && spot->detail.find("ZF=") != std::string::npos,
              "s2a imul zf undefined: detail names ZF");
        remember("s2a imul zf undefined", r.definition);
    }
    {
        // S2a-2: one-operand imul r/m32 => implicit signed EDX:EAX product.
        const EmitResult r = emit_bytes(
            bytes_of({0xF7, 0xE9, 0xC3}), facts, abi);
        require_no_manual(r, "s2a2 imul1");
        check(r.definition.find(
                  "std::int64_t t0 = static_cast<std::int64_t>("
                  "static_cast<std::int32_t>(eax)) * "
                  "static_cast<std::int64_t>(static_cast<std::int32_t>(ecx));") !=
                  std::string::npos,
              "s2a2 imul1: signed 64-bit product of EAX and the source");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>("
                  "static_cast<std::uint64_t>(t0) & 0xffffffffu);") !=
                  std::string::npos &&
                  r.definition.find(
                      "edx = static_cast<std::uint32_t>("
                      "static_cast<std::uint64_t>(t0) >> 0x00000020u);") !=
                      std::string::npos,
              "s2a2 imul1: low half to EAX, high half to EDX");
        remember("s2a2 imul1", r.definition);
    }
    {
        // Aliasing: EAX/EDX sources and memory sources are read before the
        // EDX:EAX writes.
        const EmitResult eax_src = emit_bytes(
            bytes_of({0xF7, 0xE8, 0xC3}), facts, abi);
        require_no_manual(eax_src, "s2a2 imul1 eax source");
        check(eax_src.definition.find(
                  "static_cast<std::int32_t>(eax)) * "
                  "static_cast<std::int64_t>(static_cast<std::int32_t>(eax))") !=
                  std::string::npos,
              "s2a2 imul1 eax source: old EAX is the multiplicand");
        remember("s2a2 imul1 eax source", eax_src.definition);
        const EmitResult edx_src = emit_bytes(
            bytes_of({0xF7, 0xEA, 0xC3}), facts, abi);
        require_no_manual(edx_src, "s2a2 imul1 edx source");
        check(edx_src.definition.find(
                  "static_cast<std::int32_t>(eax)) * "
                  "static_cast<std::int64_t>(static_cast<std::int32_t>(edx))") !=
                  std::string::npos,
              "s2a2 imul1 edx source: old EDX is read before the writes");
        remember("s2a2 imul1 edx source", edx_src.definition);
        const EmitResult mem_src = emit_bytes(
            bytes_of({0xF7, 0x28, 0xC3}), facts, abi);
        require_no_manual(mem_src, "s2a2 imul1 memory source");
        const std::size_t product_at =
            mem_src.definition.find("std::int64_t t0 = ");
        const std::size_t write_at =
            mem_src.definition.find("eax = static_cast<std::uint32_t>(");
        check(mem_src.definition.find(
                  "static_cast<std::int32_t>(rt::rd32(eax)))") !=
                  std::string::npos,
              "s2a2 imul1 memory source: dword source reads rt::rd32");
        check(product_at != std::string::npos &&
                  write_at != std::string::npos && product_at < write_at,
              "s2a2 imul1 memory source: read happens before the writes");
        remember("s2a2 imul1 memory source", mem_src.definition);
    }
    {
        // Single-operand imul defines CF/OF; jb/jo consume the same
        // signed-product overflow comparison.
        const std::string condition =
            "if (static_cast<std::int64_t>(static_cast<std::int32_t>(t0)) * "
            "static_cast<std::int64_t>(static_cast<std::int32_t>(t1)) != "
            "static_cast<std::int64_t>(static_cast<std::int32_t>(t2))) {";
        const EmitResult jb = emit_bytes(
            bytes_of({0xF7, 0xE9, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(jb, "s2a2 imul1 cf");
        check(jb.definition.find(condition) != std::string::npos,
              "s2a2 imul1 cf: jb uses the signed-product overflow condition");
        remember("s2a2 imul1 cf", jb.definition);
        const EmitResult jo = emit_bytes(
            bytes_of({0xF7, 0xE9, 0x70, 0x00, 0xC3}), facts, abi);
        require_no_manual(jo, "s2a2 imul1 of");
        check(jo.definition.find(condition) != std::string::npos,
              "s2a2 imul1 of: jo uses the same CF/OF condition");
        remember("s2a2 imul1 of", jo.definition);
    }
    {
        // Single-operand imul leaves ZF undefined -> a consuming jz is
        // blocked while the imul itself lowers.
        const EmitResult r = emit_bytes(
            bytes_of({0xF7, 0xE9, 0x74, 0x00, 0xC3}), facts, abi);
        check(!has_spot_at(r, 0x00401000u, Reason::FormUnsupported),
              "s2a2 imul1 zf undefined: imul itself is lowered");
        check(has_spot_at(r, 0x00401002u, Reason::FlagPrevNoProduce),
              "s2a2 imul1 zf undefined: jz is a no-produce manual spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401002u, Reason::FlagPrevNoProduce);
        check(spot != nullptr && spot->detail.find("ZF=") != std::string::npos,
              "s2a2 imul1 zf undefined: detail names ZF");
        remember("s2a2 imul1 zf undefined", r.definition);
    }
    {
        // 16-bit and 8-bit one-operand imul remain unsupported/manual.
        const EmitResult r16 = emit_bytes(
            bytes_of({0x66, 0xF7, 0xE9, 0xC3}), facts, abi);
        check(has_spot_at(r16, 0x00401000u, Reason::FormUnsupported),
              "s2a2 imul1 r16: unsupported form stays manual");
        remember("s2a2 imul1 r16 unsupported", r16.definition);
        const EmitResult r8 = emit_bytes(
            bytes_of({0xF6, 0xE9, 0xC3}), facts, abi);
        check(has_spot_at(r8, 0x00401000u, Reason::FormUnsupported),
              "s2a2 imul1 r8: unsupported form stays manual");
        remember("s2a2 imul1 r8 unsupported", r8.definition);
    }
    {
        // Adc reads CF from the nearest CF writer (sub) and writes flags.
        const EmitResult r = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0xC3}), facts, abi);
        require_no_manual(r, "s2a adc reads cf");
        check(r.definition.find("eax = (t0 - t1);") != std::string::npos &&
                  r.definition.find(
                      "eax = (eax + edx + ((t0 < t1) ? 0x00000001u : "
                      "0x00000000u));") != std::string::npos,
              "s2a adc reads cf: carry is the sub CF expression");
        remember("s2a adc reads cf", r.definition);
        const EmitResult imm = emit_bytes(
            bytes_of({0x29, 0xC8, 0x83, 0xD0, 0x01, 0xC3}), facts, abi);
        require_no_manual(imm, "s2a adc imm");
        check(imm.definition.find(
                  "eax = (eax + 0x00000001u + ((t0 < t1) ? 0x00000001u : "
                  "0x00000000u));") != std::string::npos,
              "s2a adc imm: immediate form reads the same CF expression");
        remember("s2a adc imm", imm.definition);
    }
    {
        // Adc writes CF: a following jb consumes the adc CF formula.
        const EmitResult r = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "s2a adc writes cf");
        check(r.definition.find(
                  "if ((t3 < t2) || ((t0 < t1) && (t3 == t2))) {") !=
                  std::string::npos,
              "s2a adc writes cf: jb uses the adc carry-out condition");
        remember("s2a adc writes cf", r.definition);
    }
    {
        // Adc with no preceding CF writer is blocked.
        const EmitResult r = emit_bytes(
            bytes_of({0x11, 0xD0, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401000u, Reason::FlagPrevNotAdjacent),
              "s2a adc no cf: entry has no CF writer");
        remember("s2a adc no cf", r.definition);
    }
    {
        // Adc SF/ZF/PF/OF consumers, not only CF.
        const EmitResult sf = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0x79, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(sf, "s2a adc sf");
        check(sf.definition.find(
                  "if (!(((t2 & 0x80000000u) != 0x00000000u))) {") !=
                  std::string::npos,
              "s2a adc sf: jns consumes the adc result sign bit");
        remember("s2a adc sf", sf.definition);
        const EmitResult zf = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0x74, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(zf, "s2a adc zf");
        check(zf.definition.find("if (t2 == 0x00000000u) {") !=
                  std::string::npos,
              "s2a adc zf: jz consumes the adc result zero flag");
        remember("s2a adc zf", zf.definition);
        const EmitResult pf = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0x7A, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(pf, "s2a adc pf");
        check(pf.definition.find(
                  "if (((((t2 ^ (t2 >> 0x00000004u)) ^ "
                  "((t2 ^ (t2 >> 0x00000004u)) >> 0x00000002u)) ^ "
                  "(((t2 ^ (t2 >> 0x00000004u)) ^ "
                  "((t2 ^ (t2 >> 0x00000004u)) >> 0x00000002u)) >> "
                  "0x00000001u)) & 0x00000001u) == 0x00000000u) {") !=
                  std::string::npos,
              "s2a adc pf: jp consumes the adc result parity flag");
        remember("s2a adc pf", pf.definition);
        const EmitResult of = emit_bytes(
            bytes_of({0x29, 0xC8, 0x11, 0xD0, 0x70, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(of, "s2a adc of");
        check(of.definition.find(
                  "if ((((t2 ^ t4) & (t3 ^ t4)) & 0x80000000u) != "
                  "0x00000000u) {") != std::string::npos,
              "s2a adc of: jo consumes the adc result overflow flag");
        remember("s2a adc of", of.definition);
    }
    {
        // 16-bit adc is an unsupported form -> manual.
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x11, 0xD0, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401000u, Reason::FormUnsupported),
              "s2a adc unsupported form: 16-bit adc is manual");
        remember("s2a adc unsupported form", r.definition);
    }
}

// 13b-2) Additional scalar integer lowerings (rotate right, double shifts,
// rotate through carry, SAHF, XLAT, bit tests, sign-extension and BSWAP) and
// the flag fail-closed rules that go with them.
void guard_scalar_ops_extra() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    abi.edx = true;
    abi.ebx = true;
    const std::size_t npos = std::string::npos;

    {
        const EmitResult r = emit_bytes(
            bytes_of({0xC1, 0xC8, 0x07, 0xC3}), facts, abi);
        require_no_manual(r, "ror imm");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>((eax >> 0x00000007u) | "
                  "(eax << 0x00000019u));") != npos,
              "ror imm: rotate-right expression");
        remember("ror imm", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD3, 0xC8, 0xC3}), facts, abi);
        require_no_manual(r, "ror cl");
        check(r.definition.find(
                  "std::rotr(static_cast<std::uint32_t>(eax), "
                  "static_cast<int>((ecx & 0x0000001fu)))") != npos,
              "ror cl: variable rotate-right uses std::rotr");
        remember("ror cl", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xC1, 0xC8, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "ror zero");
        check(r.definition.find("static_cast<std::uint32_t>((eax >>") ==
                  npos,
              "ror zero: count 0 leaves eax unchanged without a write");
    }
    {
        // ror eax,1; jb: CF is the result MSB.
        const EmitResult r = emit_bytes(
            bytes_of({0xD1, 0xC8, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "ror cf");
        check(r.definition.find(
                  "std::uint32_t t0 = static_cast<std::uint32_t>((eax >> "
                  "0x00000001u) | (eax << 0x0000001fu));") != npos,
              "ror cf: destination result is captured in t0");
        check(r.definition.find("(t0 >> 0x0000001fu) & 0x00000001u") !=
                  npos,
              "ror cf: jb consumes the result MSB");
        remember("ror cf", r.definition);
    }
    {
        // ror eax,7; jo: OF is undefined for count > 1.
        const EmitResult r = emit_bytes(
            bytes_of({0xC1, 0xC8, 0x07, 0x70, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::FlagPrevNoProduce),
              "ror imm OF undefined: jo is fail-closed");
        const ManualSpot* spot =
            find_spot(r, kEntry + 3, Reason::FlagPrevNoProduce);
        check(spot != nullptr && spot->detail.find("OF=") != npos,
              "ror imm OF undefined: detail names OF");
    }
    {
        // ROR leaves ZF/SF/PF untouched: an earlier cmp still feeds jz.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xD1, 0xC8, 0x74, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(r, "ror preserves zsp");
        check(r.definition.find("if (t0 == 0x00000000u) {") != npos,
              "ror preserves zsp: jz keeps the cmp ZF");
        remember("ror preserves zsp", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA4, 0xC1, 0x01, 0xC3}), facts, abi);
        require_no_manual(r, "shld imm");
        check(r.definition.find(
                  "ecx = static_cast<std::uint32_t>((ecx << 0x00000001u) | "
                  "(eax >> 0x0000001fu));") != npos,
              "shld imm: double shift left expression");
        remember("shld imm", r.definition);
    }
    {
        // shld ecx,eax,1; jc: CF is bit (32-count) of the old destination.
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA4, 0xC1, 0x01, 0x72, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(r, "shld cf");
        check(r.definition.find("std::uint32_t t0 = ecx;") != npos &&
                  r.definition.find(
                      "ecx = static_cast<std::uint32_t>((t0 << "
                      "0x00000001u) | (eax >> 0x0000001fu));") != npos,
              "shld cf: old destination capture feeds both result and CF");
        check(r.definition.find("(t0 >> 0x0000001fu) & 0x00000001u") !=
                  npos,
              "shld cf: CF uses the shifted-out destination bit");
        remember("shld cf", r.definition);
    }
    {
        // shld ecx,eax,1; jz: ZF comes from the 32-bit result.
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA4, 0xC1, 0x01, 0x74, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(r, "shld zf");
        check(r.definition.find("if (t0 == 0x00000000u) {") != npos,
              "shld zf: jz consumes the result ZF");
        remember("shld zf", r.definition);
    }
    {
        // shld ecx,eax,2; jo: OF is defined only for count 1.
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA4, 0xC1, 0x02, 0x70, 0x00, 0xC3}), facts,
            abi);
        check(has_spot_at(r, kEntry + 4, Reason::FlagPrevNoProduce),
              "shld imm OF undefined: jo is fail-closed");
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA5, 0xC1, 0xC3}), facts, abi);
        require_no_manual(r, "shld cl");
        check(r.definition.find(
                  "0x00000020u - (ecx & 0x0000001fu)") != npos &&
                  r.definition.find("(ecx & 0x0000001fu)") != npos,
              "shld cl: variable count masks CL and handles zero via ternary");
        remember("shld cl", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA5, 0xC1, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::FlagPrevNoProduce),
              "shld cl flags: variable count leaves flags fail-closed");
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAC, 0xC8, 0x01, 0xC3}), facts, abi);
        require_no_manual(r, "shrd imm");
        check(r.definition.find(
                  "eax = static_cast<std::uint32_t>((eax >> 0x00000001u) | "
                  "(ecx << 0x0000001fu));") != npos,
              "shrd imm: double shift right expression");
        remember("shrd imm", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAD, 0xC8, 0xC3}), facts, abi);
        require_no_manual(r, "shrd cl");
        check(r.definition.find("(eax >> (ecx & 0x0000001fu))") != npos &&
                  r.definition.find(
                      "(ecx << (0x00000020u - (ecx & 0x0000001fu)))") != npos,
              "shrd cl: variable count shifts both sources");
        remember("shrd cl", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAD, 0xC8, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::FlagPrevNoProduce),
              "shrd cl flags: variable count leaves flags fail-closed");
    }
    {
        // shrl ebx; rcrl ecx: RCR reads the CF produced by SHR.
        const EmitResult r = emit_bytes(
            bytes_of({0xD1, 0xEB, 0xD1, 0xD9, 0xC3}), facts, abi);
        require_no_manual(r, "rcr cf input");
        check(r.definition.find("(t0 >> 0x00000000u) & 0x00000001u") != npos &&
                  r.definition.find("static_cast<std::uint64_t>(ecx)") !=
                      npos &&
                  r.definition.find("<< 0x00000020u") != npos,
              "rcr cf input: builds the 33-bit carry chain from SHR CF");
        remember("rcr cf input", r.definition);
    }
    {
        // rcr eax,1 at entry has no CF producer -> fail-closed (not
        // op_unsupported: the form is recognized, only its input is missing).
        const EmitResult r = emit_bytes(
            bytes_of({0xD1, 0xD8, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry, Reason::FlagPrevNotAdjacent),
              "rcr missing cf: flag input fail-closed");
        check(!has_spot_at(r, kEntry, Reason::OpUnsupported),
              "rcr missing cf: form is lowered, not op_unsupported");
        const ManualSpot* spot =
            find_spot(r, kEntry, Reason::FlagPrevNotAdjacent);
        check(spot != nullptr && spot->detail.find("CF=") != npos,
              "rcr missing cf: detail names CF");
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xC1, 0xD8, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "rcr zero");
        check(r.definition.find("std::uint64_t") == npos,
              "rcr zero: masked count zero needs no carry chain");
    }
    {
        // rcr eax,0 leaves flags untouched: cmp; rcr eax,0; jz keeps cmp ZF.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xC1, 0xD8, 0x00, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "rcr zero preserves flags");
        check(r.definition.find("if (t0 == 0x00000000u) {") != npos,
              "rcr zero preserves flags: jz keeps the cmp ZF");
        remember("rcr zero preserves flags", r.definition);
    }
    {
        // shrl ebx; rcrl ecx; jb: RCR output CF is the old LSB of ECX.
        const EmitResult r = emit_bytes(
            bytes_of({0xD1, 0xEB, 0xD1, 0xD9, 0x72, 0x00, 0xC3}), facts,
            abi);
        require_no_manual(r, "rcr cf output");
        check(r.definition.find("std::uint32_t t1 = ecx;") != npos &&
                  r.definition.find("(t1 >> 0x00000000u) & 0x00000001u") !=
                      npos,
              "rcr cf output: jb consumes the rotated-out low bit");
        remember("rcr cf output", r.definition);
    }
    {
        // mov eax,0x4000; sahf; mov eax,0; jz: SAHF takes ZF from AH bit 6
        // and the branch condition must use the captured AH value.
        const EmitResult r = emit_bytes(
            bytes_of({0xB8, 0x00, 0x40, 0x00, 0x00, 0x9E, 0xB8, 0x00, 0x00,
                      0x00, 0x00, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "sahf flags");
        check(r.definition.find(
                  "std::uint32_t t0 = ((eax >> 0x00000008u) & "
                  "0x000000ffu);") != npos,
              "sahf flags: AH is captured into t0");
        check(r.definition.find("if ((t0 & 0x00000040u) != 0x00000000u) {") !=
                  npos,
              "sahf flags: jz consumes AH bit 6, not the later eax");
        remember("sahf flags", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xD7, 0xC3}), facts, abi);
        require_no_manual(r, "xlat");
        check(r.definition.find(
                  "eax = (eax & 0xffffff00u) | (rt::rd8((ebx + (eax & "
                  "0x000000ffu))) & 0x000000ffu);") != npos,
              "xlat: AL = byte at EBX + zero-extended AL");
        remember("xlat", r.definition);
    }
    {
        // XLAT is flag-pure: an earlier cmp still feeds jz.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xD7, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "xlat flag pure");
        check(r.definition.find("if (t0 == 0x00000000u) {") != npos,
              "xlat flag pure: jz keeps the cmp ZF");
        remember("xlat flag pure", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA3, 0xC8, 0x72, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "bt cf");
        check(r.definition.find(
                  "std::uint32_t t0 = ((eax >> (ecx & 0x0000001fu)) & "
                  "0x00000001u);") != npos,
              "bt cf: selected bit is captured in t0");
        check(r.definition.find("if (t0 != 0x00000000u) {") != npos,
              "bt cf: jb consumes CF as the selected bit");
        remember("bt cf", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAB, 0xC8, 0xC3}), facts, abi);
        require_no_manual(r, "bts reg");
        check(r.definition.find(
                  "eax = (eax | (0x00000001u << (ecx & 0x0000001fu)));") !=
                  npos,
              "bts reg: sets the selected bit");
        remember("bts reg", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xB3, 0xC8, 0xC3}), facts, abi);
        require_no_manual(r, "btr reg");
        check(r.definition.find(
                  "eax = (eax & ~(0x00000001u << (ecx & 0x0000001fu)));") !=
                  npos,
              "btr reg: clears the selected bit");
        remember("btr reg", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xBB, 0xC8, 0xC3}), facts, abi);
        require_no_manual(r, "btc reg");
        check(r.definition.find(
                  "eax = (eax ^ (0x00000001u << (ecx & 0x0000001fu)));") !=
                  npos,
              "btc reg: complements the selected bit");
        remember("btc reg", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xAB, 0x48, 0x04, 0xC3}), facts, abi);
        require_no_manual(r, "bts mem");
        check(r.definition.find("rt::rd32(") != npos &&
                  r.definition.find("rt::wr32(") != npos &&
                  r.definition.find(">> 0x00000005u") != npos &&
                  r.definition.find("0x00000004u") != npos,
              "bts mem: indexed word offset, read-modify-write");
        remember("bts mem", r.definition);
    }
    {
        // BT/BTS/BTR/BTC leave ZF undefined: a following jz is blocked.
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xA3, 0xC8, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::FlagPrevNoProduce),
              "bt undefined ZF: jz is fail-closed");
        const ManualSpot* spot =
            find_spot(r, kEntry + 3, Reason::FlagPrevNoProduce);
        check(spot != nullptr && spot->detail.find("ZF=") != npos,
              "bt undefined ZF: detail names ZF");
    }
    {
        const EmitResult cwde = emit_bytes(
            bytes_of({0x98, 0xC3}), facts, abi);
        require_no_manual(cwde, "cwde");
        check(cwde.definition.find(
                  "eax = static_cast<std::uint32_t>(static_cast<std::int32_t>("
                  "static_cast<std::int16_t>(eax & 0x0000ffffu)));") != npos,
              "cwde: sign-extends AX into EAX");
        remember("cwde", cwde.definition);
    }
    {
        const EmitResult cbw = emit_bytes(
            bytes_of({0x66, 0x98, 0xC3}), facts, abi);
        require_no_manual(cbw, "cbw");
        check(cbw.definition.find("static_cast<std::int8_t>") != npos &&
                  cbw.definition.find("0xffff0000u") != npos,
              "cbw: sign-extends AL into AX and preserves upper EAX");
        remember("cbw", cbw.definition);
    }
    {
        const EmitResult cwd = emit_bytes(
            bytes_of({0x66, 0x99, 0xC3}), facts, abi);
        require_no_manual(cwd, "cwd");
        check(cwd.definition.find(
                  "edx = (edx & 0xffff0000u) | (((eax & 0x00008000u) ? "
                  "0x0000ffffu : 0x00000000u) & 0x0000ffffu);") != npos,
              "cwd: sign-extends AX into DX and preserves upper EDX");
        remember("cwd", cwd.definition);
    }
    {
        const EmitResult bswap = emit_bytes(
            bytes_of({0x0F, 0xC9, 0xC3}), facts, abi);
        require_no_manual(bswap, "bswap");
        check(bswap.definition.find(
                  "ecx = static_cast<std::uint32_t>(((ecx & 0x000000ffu) << "
                  "0x00000018u) | ((ecx & 0x0000ff00u) << 0x00000008u) | "
                  "((ecx & 0x00ff0000u) >> 0x00000008u) | ((ecx & "
                  "0xff000000u) >> 0x00000018u));") != npos,
              "bswap: swaps the four bytes of the 32-bit register");
        remember("bswap", bswap.definition);
    }
    {
        // CWDE is flag-pure: an earlier cmp still feeds jz.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0x98, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "cwde flag pure");
        check(r.definition.find("if (t0 == 0x00000000u) {") != npos,
              "cwde flag pure: jz keeps the cmp ZF");
        remember("cwde flag pure", r.definition);
    }
}

// 13c) The shared classifier explicitly rejects the S2a decode ops with the
// same diagnostic as Unclassified; emitter support must not leak into ABI
// classification.
void guard_s2a_validator_rejects() {
    struct Case {
        const char* name;
        Op op;
        std::vector<u8> bytes;
    };
    const std::vector<Case> cases = {
        {"not", Op::Not, bytes_of({0xF7, 0xD0})},
        {"imul", Op::Imul, bytes_of({0x0F, 0xAF, 0xC1})},
        {"adc", Op::Adc, bytes_of({0x11, 0xD0})},
        {"movsx", Op::Movsx, bytes_of({0x0F, 0xBE, 0xC1})},
        {"ror", Op::Ror, bytes_of({0xC1, 0xC8, 0x07})},
        {"shrd", Op::Shrd, bytes_of({0x0F, 0xAC, 0xC8, 0x01})},
        {"rcr", Op::Rcr, bytes_of({0xD1, 0xD8})},
        {"sahf", Op::Sahf, bytes_of({0x9E})},
        {"xlat", Op::Xlat, bytes_of({0xD7})},
        {"bt", Op::Bt, bytes_of({0x0F, 0xA3, 0xC8})},
        {"bts", Op::Bts, bytes_of({0x0F, 0xAB, 0xC8})},
        {"btr", Op::Btr, bytes_of({0x0F, 0xB3, 0xC8})},
        {"btc", Op::Btc, bytes_of({0x0F, 0xBB, 0xC8})},
        {"cwde", Op::Cwde, bytes_of({0x98})},
        {"bswap", Op::Bswap, bytes_of({0x0F, 0xC9})},
    };
    for (const Case& item : cases) {
        const std::string label =
            std::string("validator reject ") + item.name;
        const DecodeResult decoded = decode_instruction(
            std::span<const u8>(item.bytes.data(), item.bytes.size()), kEntry);
        check(decoded.ok(), label + ": synthetic bytes decode");
        if (!decoded.ok()) continue;
        check(decoded.insn->op == item.op,
              label + ": decode maps to the S2a op");
        ValidatedInsn validated;
        Diagnostic diagnostic;
        const bool accepted = validate_instruction(
            *decoded.insn, &validated, &diagnostic, "synthetic");
        check(!accepted, label + ": validator must reject the op");
        check(diagnostic.code == kDiagCodeOpUnclassified,
              label + ": diagnostic code is gen.op_unclassified",
              diagnostic.code.c_str());
        check(diagnostic.reason.find(
                  "decoded instruction is not in the normalized op table") !=
                  std::string::npos,
              label + ": diagnostic text is unchanged",
              diagnostic.reason.c_str());
    }
}

// 15) Stack-argument byte offsets and cross-slot rejection.
void guard_stack_byte_offsets() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    abi.stack_params = {arg0};
    const EmitResult byte_read = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x8A, 0x45, 0x09, 0xC9, 0xC3}), facts, abi);
    require_no_manual(byte_read, "stack byte offset");
    check(byte_read.definition.find("((arg0 >> 0x00000008u) & 0x000000ffu)") !=
              std::string::npos,
          "stack byte offset: reads byte 1 of arg0");
    const EmitResult byte_write = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x88, 0x4D, 0x09, 0xC9, 0xC3}), facts, abi);
    require_no_manual(byte_write, "stack byte write");
    check(byte_write.definition.find("arg0 = (arg0 & 0xffff00ffu) | ") !=
              std::string::npos &&
              byte_write.definition.find("<< 0x00000008u") !=
                  std::string::npos,
          "stack byte offset: merges the byte into arg0");
    const EmitResult word_read = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x0F, 0xB7, 0x45, 0x0A, 0xC9, 0xC3}), facts,
        abi);
    require_no_manual(word_read, "stack word offset");
    check(word_read.definition.find(
              "((arg0 >> 0x00000010u) & 0x0000ffffu)") != std::string::npos,
          "stack word offset: reads word 1 of arg0");
    const EmitResult word_write = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x66, 0x89, 0x4D, 0x0A, 0xC9, 0xC3}), facts,
        abi);
    require_no_manual(word_write, "stack word write");
    check(word_write.definition.find(
              "arg0 = (arg0 & 0x0000ffffu) | ") != std::string::npos &&
              word_write.definition.find("<< 0x00000010u") !=
                  std::string::npos,
          "stack word offset: merges the word into arg0");
    const EmitResult last_byte_read = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x0F, 0xB6, 0x45, 0x0B, 0xC9, 0xC3}), facts,
        abi);
    require_no_manual(last_byte_read, "stack last byte offset");
    check(last_byte_read.definition.find(
              "((arg0 >> 0x00000018u) & 0x000000ffu)") != std::string::npos,
          "stack byte offset: reads the last byte of arg0");
    const EmitResult cross = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x09, 0xC9, 0xC3}), facts, abi);
    bool cross_ok = false;
    for (const ManualSpot& spot : cross.spots) {
        if (spot.reason == Reason::FormUnsupported &&
            spot.detail.find("stack_arg_cross_slot") != std::string::npos) {
            cross_ok = true;
        }
    }
    check(cross_ok, "stack byte offset: 32-bit access at offset 1 is manual");
    const EmitResult word_cross = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x0F, 0xB7, 0x45, 0x0B, 0xC9, 0xC3}), facts,
        abi);
    bool word_cross_ok = false;
    for (const ManualSpot& spot : word_cross.spots) {
        if (spot.reason == Reason::FormUnsupported &&
            spot.detail.find("stack_arg_cross_slot") != std::string::npos) {
            word_cross_ok = true;
        }
    }
    check(word_cross_ok,
          "stack byte offset: 16-bit access at offset 3 is manual");
    remember("stack byte read", byte_read.definition);
    remember("stack byte write", byte_write.definition);
}

// 16) Partial writes merge into the parent; parent variables always exist.
void guard_partial_write() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const EmitResult merged =
        emit_bytes(bytes_of({0xB0, 0x01, 0xC3}), facts, abi);
    require_no_manual(merged, "partial merge");
    check(merged.definition.find("eax = (eax & 0xffffff00u) |") !=
              std::string::npos,
          "partial merge: low-byte write preserves the parent bits");
    remember("partial merge", merged.definition);
}

// 17) Frame checks remain structural whole-function decisions.
void guard_frame_checks() {
    BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution none = make_abi();
    const EmitResult ebp_read =
        emit_bytes(bytes_of({0x8B, 0x45, 0x08, 0xC3}), frameless, none);
    check(has_spot(ebp_read, Reason::FrameSlotUnknown),
          "frameless access: records frame_slot_unknown");
    const EmitResult frame_read =
        emit_bytes(bytes_of({0x8B, 0xC5, 0xC3}), frameless, none);
    check(frame_read.status == EmitStatus::EmittedLocalManual &&
              has_spot(frame_read, Reason::FrameRegisterRead),
          "frame register read: local manual frame_register_read");
    BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
    const EmitResult esp_read = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC4, 0xC9, 0xC3}), std_facts, none);
    require_no_manual(esp_read, "esp value read (StandardEbp relation known)");
    check(esp_read.definition.find("eax = rt::addr32(frame_buf + 0x10);") !=
              std::string::npos,
          "esp value read: relation-known ESP anchor value emitted");
    remember("frameless access", ebp_read.definition);
    remember("frame read", frame_read.definition);
    remember("esp read", esp_read.definition);
}

// 18) Indirect/unknown jumps and manual calls.
void guard_jump_and_call_manual() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    const EmitResult indirect =
        emit_bytes(bytes_of({0xFF, 0xE0}), facts, abi);
    check(has_spot(indirect, Reason::IndirectJump),
          "indirect jmp: records indirect_jump");
    check(indirect.definition.find("return eax;") != std::string::npos,
          "indirect jmp: placeholder termination");
    const EmitResult outside =
        emit_bytes(bytes_of({0xE9, 0x0B, 0x00, 0x00, 0x00}), facts, abi);
    check(has_spot(outside, Reason::UnknownTarget),
          "out-of-range jmp: records unknown_target");
    check(outside.definition.find("return 0x00000000u;") !=
              std::string::npos,
          "out-of-range jmp: gated tail returns zero");
    check(outside.incompatible.size() == 1 &&
              outside.incompatible[0].reason == Reason::UnknownTarget &&
              outside.incompatible[0].tail,
          "out-of-range jmp: incompatible row recorded");
    const EmitResult indirect_call =
        emit_bytes(bytes_of({0xFF, 0xD0, 0xC3}), facts, abi);
    check(has_spot(indirect_call, Reason::IndirectTargetAmbiguous),
          "indirect call: inherited target is manual_ambiguous");
    check(indirect_call.incompatible.size() == 1 &&
              indirect_call.incompatible[0].indirect &&
              indirect_call.incompatible[0].reason ==
                  Reason::IndirectTargetAmbiguous,
          "indirect call: incompatible row recorded as indirect");
    remember("indirect jmp", indirect.definition);
    remember("unknown target", outside.definition);
    remember("indirect call", indirect_call.definition);
}

// 19) Notes.
void guard_notes() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    facts.no_ret = true;
    facts.ret_imm_conflict = true;
    const BodyAbiResolution none = make_abi();
    const EmitResult result = emit_bytes(
        bytes_of({0xB8, 0x01, 0x00, 0x00, 0x00}), facts, none, nullptr, false,
        false);
    check(result.status == EmitStatus::EmittedAuto,
          "notes: auto status (not manual)");
    check(std::find(result.notes.begin(), result.notes.end(), "no_ret") !=
              result.notes.end(),
          "notes: no_ret");
    check(std::find(result.notes.begin(), result.notes.end(),
                    "ret_imm_conflict") != result.notes.end(),
          "notes: ret_imm_conflict");
    check(std::find(result.notes.begin(), result.notes.end(),
                    "extent_incomplete") != result.notes.end(),
          "notes: extent_incomplete");
    check(std::find(result.notes.begin(), result.notes.end(),
                    "fallthrough_return") != result.notes.end(),
          "notes: fallthrough_return");
    check(result.definition.find("return eax;") != std::string::npos,
          "notes: function tail returns eax");
    remember("notes", result.definition);
}

// 20) Census classes: esp-relative, segment override, movsx; x87/atomic.
void guard_census_classes() {
    BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution none = make_abi();
    const EmitResult esp = emit_bytes(
        bytes_of({0x8B, 0x44, 0x24, 0x04, 0xC3}), frameless, none);
    bool esp_ok = false;
    for (const ManualSpot& spot : esp.spots) {
        if (spot.reason == Reason::EspRelative && spot.op_class == "gp" &&
            spot.form == "mov(r32,m_esp32)") {
            esp_ok = true;
        }
    }
    check(esp_ok, "esp-relative: class gp/form mov(r32,m_esp32)");
    const EmitResult segment = emit_bytes(
        bytes_of({0x2E, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0xC3}), frameless,
        none);
    bool seg_ok = false;
    for (const ManualSpot& spot : segment.spots) {
        if (spot.reason == Reason::SegmentOverride &&
            spot.op_class == "gp" && spot.form == "mov(r32,m_seg32)") {
            seg_ok = true;
        }
    }
    check(seg_ok, "non-FS/GS segment override: class gp/form mov(r32,m_seg32)");

    BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    const EmitResult fld = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0xD9, 0x20, 0xC9, 0xC3}), std_facts, abi);
    bool fld_ok = false;
    for (const ManualSpot& spot : fld.spots) {
        if (spot.reason == Reason::FpOrVector && spot.op_class == "x87" &&
            spot.mnemonic == "fldenv" && spot.form == "fldenv(m_mem224)") {
            fld_ok = true;
        }
    }
    check(fld_ok, "unsupported x87 form: class x87 and form fldenv(m_mem224)");
    const EmitResult atomic = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0xF0, 0xF7, 0x10, 0xC9, 0xC3}),
        std_facts, abi);
    bool atomic_ok = false;
    for (const ManualSpot& spot : atomic.spots) {
        if (spot.reason == Reason::AtomicOp && spot.op_class == "atomic" &&
            spot.form == "lock:not(m_mem32)") {
            atomic_ok = true;
        }
    }
    check(atomic_ok, "lock not: class atomic and lock:not form");
    remember("esp relative", esp.definition);
    remember("segment override", segment.definition);
    remember("fld", fld.definition);
    remember("lock not", atomic.definition);
}

// 20b) Atomic ops: locked memory RMW lowering into rt::atomic_*, register
// exchange via temporaries, flag production/consumption (lock xadd,
// lock dec; jz refcount release, lock cmpxchg; jz, xchg purity), fail-closed
// cold forms, and the support-header atomic stub shapes.
void guard_atomic_ops() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    abi.edx = true;
    const std::size_t npos = std::string::npos;

    {
        // lock xadd [eax], ecx; jz +0; ret
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0x0F, 0xC1, 0x08, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "atomic xadd");
        check(r.definition.find("rt::atomic_xadd32(eax, ecx)") != npos,
              "atomic xadd: calls rt::atomic_xadd32(address, source)");
        check(r.definition.find("ecx = t") != npos,
              "atomic xadd: source register receives the old value");
        check(r.definition.find("== 0x00000000u") != npos,
              "atomic xadd: jz consumes the ADD result flags");
        remember("atomic xadd", r.definition);
    }
    {
        // lock dec dword [eax]; jz +0; ret (reference-count release pattern)
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0xFF, 0x08, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "atomic dec jz");
        check(r.definition.find("rt::atomic_dec32(eax)") != npos,
              "atomic dec jz: calls rt::atomic_dec32(address)");
        check(r.definition.find("- 0x00000001u") != npos,
              "atomic dec jz: flags come from old_value - 1");
        check(r.definition.find("== 0x00000000u") != npos,
              "atomic dec jz: jz consumes the decrement ZF");
        remember("atomic dec jz", r.definition);
    }
    {
        // cmp eax, ecx; lock dec dword [eax]; jb +0; ret
        // lock dec writes ZF/SF/OF/PF but must preserve CF from the cmp.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xF0, 0xFF, 0x08, 0x72, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "atomic dec preserves cf");
        check(r.definition.find("rt::atomic_dec32(eax);") != npos,
              "atomic dec preserves cf: no consumed result temp");
        check(r.definition.find(" < ") != npos,
              "atomic dec preserves cf: jb still reads the earlier cmp CF");
        remember("atomic dec preserves cf", r.definition);
    }
    {
        // lock cmpxchg [eax], ecx; jz +0; ret
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0x0F, 0xB1, 0x08, 0x74, 0x00, 0xC3}),
            facts, abi);
        require_no_manual(r, "atomic cmpxchg jz");
        check(r.definition.find("rt::atomic_cmpxchg32(eax, eax, ecx)") != npos,
              "atomic cmpxchg jz: calls rt::atomic_cmpxchg32(addr, eax, src)");
        check(r.definition.find(".exchanged") != npos &&
                  r.definition.find(".old_value") != npos,
              "atomic cmpxchg jz: handles exchanged/old_value result");
        check(r.definition.find("== 0x00000000u") != npos,
              "atomic cmpxchg jz: ZF comes from eax - old_value");
        remember("atomic cmpxchg jz", r.definition);
    }
    {
        // xchg eax, ecx: direct temporary swap, no runtime helper, no flags.
        const EmitResult r = emit_bytes(bytes_of({0x91, 0xC3}), facts, abi);
        require_no_manual(r, "atomic xchg reg reg");
        check(r.definition.find("rt::atomic") == npos,
              "atomic xchg reg reg: no runtime call");
        const bool swapped =
            r.definition.find("eax = ecx;") != npos &&
            r.definition.find("ecx = t") != npos;
        const bool swapped_rev =
            r.definition.find("ecx = eax;") != npos &&
            r.definition.find("eax = t") != npos;
        check(swapped || swapped_rev,
              "atomic xchg reg reg: swaps through a temporary");
        remember("atomic xchg reg reg", r.definition);
    }
    {
        // cmp eax, ecx; xchg eax, edx; jz +0; ret: xchg is flag-pure.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0x92, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "atomic xchg flag pure");
        check(r.definition.find("rt::atomic") == npos &&
                  r.definition.find("== 0x00000000u") != npos,
              "atomic xchg flag pure: jz keeps the cmp condition");
        remember("atomic xchg flag pure", r.definition);
    }
    {
        // xchg dword [eax], ecx; ret
        const EmitResult r = emit_bytes(
            bytes_of({0x87, 0x08, 0xC3}), facts, abi);
        require_no_manual(r, "atomic xchg mem");
        check(r.definition.find("rt::atomic_xchg32(eax, ecx)") != npos,
              "atomic xchg mem: calls rt::atomic_xchg32(address, source)");
        check(r.definition.find("ecx = t") != npos,
              "atomic xchg mem: source register receives the old value");
        remember("atomic xchg mem", r.definition);
    }
    {
        // lock and [eax], ecx; jz +0; ret (corpus lock:and shape)
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0x21, 0x08, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "atomic and jz");
        check(r.definition.find("rt::atomic_and32(eax, ecx)") != npos &&
                  r.definition.find("== 0x00000000u") != npos,
              "atomic and jz: helper call and result-based ZF");
        remember("atomic and jz", r.definition);
    }
    {
        // lock or [eax], ecx; ret (corpus lock:or shape)
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0x09, 0x08, 0xC3}), facts, abi);
        require_no_manual(r, "atomic or");
        check(r.definition.find("rt::atomic_or32(eax, ecx)") != npos,
              "atomic or: calls rt::atomic_or32(address, source)");
        remember("atomic or", r.definition);
    }
    {
        // lock inc dword [eax]; ret
        const EmitResult r = emit_bytes(
            bytes_of({0xF0, 0xFF, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "atomic inc");
        check(r.definition.find("rt::atomic_inc32(eax)") != npos,
              "atomic inc: calls rt::atomic_inc32(address)");
        remember("atomic inc", r.definition);
    }
    {
        // Cold/unsupported atomic forms stay explicit AtomicOp manual spots.
        const EmitResult neg = emit_bytes(
            bytes_of({0xF0, 0xF7, 0x18, 0xC3}), facts, abi);
        check(has_spot_at(neg, 0x00401000u, Reason::AtomicOp),
              "atomic cold: lock neg stays AtomicOp");
        const EmitResult xchg8 = emit_bytes(
            bytes_of({0x86, 0xC8, 0xC3}), facts, abi);
        check(has_spot_at(xchg8, 0x00401000u, Reason::AtomicOp),
              "atomic cold: 8-bit xchg stays AtomicOp");
        remember("atomic cold neg", neg.definition);
        remember("atomic cold xchg8", xchg8.definition);
    }
    {
        // Support-header non-runtime stubs for every atomic helper.
        const std::string header = render_support_header(
            std::span<const ImportUse>());
        check(header.find("struct cmpxchg_result {\n"
                          "    std::uint32_t old_value;\n"
                          "    bool exchanged;\n"
                          "};") != npos,
              "support: cmpxchg_result stub struct");
        const std::vector<std::string> stubs = {
            "inline std::uint32_t atomic_xadd32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_xchg32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline cmpxchg_result atomic_cmpxchg32(std::uint32_t address, "
            "std::uint32_t expected, std::uint32_t desired) {\n    "
            "(void)address;\n    (void)expected;\n    (void)desired;\n    "
            "return {};\n}",
            "inline std::uint32_t atomic_add32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_sub32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_and32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_or32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_xor32(std::uint32_t address, "
            "std::uint32_t value) {\n    (void)address;\n    "
            "(void)value;\n    return {};\n}",
            "inline std::uint32_t atomic_inc32(std::uint32_t address) {\n"
            "    (void)address;\n    return {};\n}",
            "inline std::uint32_t atomic_dec32(std::uint32_t address) {\n"
            "    (void)address;\n    return {};\n}",
        };
        for (const std::string& stub : stubs) {
            check(header.find(stub) != npos,
                  "support: atomic stub shape " + stub.substr(0, 54));
        }
        remember("support atomic stubs", header);
    }
}

// 21) Forbidden mnemonics never leak into C++ comments.
void guard_comment_mnemonic_sanitized() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const EmitResult result = emit_bytes(
        bytes_of({0xD9, 0x2C, 0x24, 0xD9, 0x3C, 0x24, 0xC3}), facts, abi);
    bool saw_fldcw = false;
    bool saw_fnstcw = false;
    for (const ManualSpot& spot : result.spots) {
        if (spot.mnemonic == "fldcw" &&
            spot.reason == Reason::EspRelative) {
            saw_fldcw = true;
        }
        if (spot.mnemonic == "fnstcw" &&
            spot.reason == Reason::EspRelative) {
            saw_fnstcw = true;
        }
    }
    check(saw_fldcw && saw_fnstcw,
          "comment sanitize: TSV spots keep the real mnemonics");
    std::string lower = result.definition;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    check(lower.find("fldcw") == std::string::npos,
          "comment sanitize: no fldcw token in C++ text");
    check(lower.find("fnstcw") == std::string::npos,
          "comment sanitize: no fnstcw token in C++ text");
    remember("comment sanitize", result.definition);
}

// 22) Support header: deterministic, sorted/deduplicated shims, all inline.
void guard_support_header() {
    const std::vector<ImportUse> imports = {
        {0x50000010u, 1},
        {0x50000008u, 2},
        {0x50000010u, 1},
        {0x50000008u, 1},
    };
    const std::string header = render_support_header(
        std::span<const ImportUse>(imports.data(), imports.size()));
    const std::string again = render_support_header(
        std::span<const ImportUse>(imports.data(), imports.size()));
    check(header == again, "support: deterministic");
    check(header.find("#pragma once") != std::string::npos,
          "support: repeated include guard");
    check(header.find("#ifdef AGE_ENGINE_USE_RUNTIME") != std::string::npos,
          "support: runtime mode guard present");
    check(header.find("#include \"runtime/age_engine_generated_runtime.hpp\"") !=
              std::string::npos,
          "support: runtime mode includes bridge header");
    check(header.find("#include \"runtime/mmx_helpers.hpp\"") !=
              std::string::npos,
          "support: mmx helpers included");
    check(header.find("#include \"runtime/mmx_helpers.hpp\"") <
              header.find("#ifdef AGE_ENGINE_USE_RUNTIME"),
          "support: mmx helpers included unconditionally at the top");
    const std::size_t runtime_branch =
        header.find("#ifdef AGE_ENGINE_USE_RUNTIME");
    const std::size_t else_branch = header.find("#else");
    const std::size_t frame_scope = header.find("struct FrameScope {");
    const std::size_t endif_branch =
        header.find("#endif  // AGE_ENGINE_USE_RUNTIME");
    check(runtime_branch != std::string::npos &&
              else_branch != std::string::npos &&
              frame_scope != std::string::npos &&
              endif_branch != std::string::npos &&
              runtime_branch < else_branch && else_branch < frame_scope &&
              frame_scope < endif_branch,
          "support: FrameScope stub lives in the non-runtime branch");
    check(header.find("explicit FrameScope(std::uint32_t frame_bytes) noexcept") !=
              std::string::npos,
          "support: FrameScope stub constructor");
    check(header.find("FrameScope(const FrameScope&) = delete;") !=
              std::string::npos,
          "support: FrameScope stub copy deleted");
    check(header.find("FrameScope(FrameScope&&) = delete;") !=
              std::string::npos,
          "support: FrameScope stub move deleted");
    {
        const std::size_t frame_ptr_stub = header.find(
            "inline std::uint8_t* frame_buf_ptr(std::uint32_t) { return nullptr; }");
        const std::size_t frame_ptr_uninit_stub = header.find(
            "inline std::uint8_t* frame_buf_ptr_uninit(std::uint32_t) { return nullptr; }");
        check(frame_ptr_stub != std::string::npos &&
                  frame_ptr_uninit_stub != std::string::npos &&
                  else_branch < frame_ptr_stub &&
                  frame_ptr_stub < frame_ptr_uninit_stub &&
                  frame_ptr_uninit_stub < endif_branch,
              "support: frame_buf_ptr and frame_buf_ptr_uninit stubs live in the non-runtime branch");
    }
    check(header.find("shim_50000008(std::uint32_t a0,") !=
              std::string::npos,
          "support: arity 2 shim has two parameters");
    check(header.find("shim_50000008(std::uint32_t a0) {") !=
              std::string::npos,
          "support: arity 1 shim");
    check(header.find("shim_50000010(std::uint32_t a0) {") !=
              std::string::npos,
          "support: second slot shim");
    std::size_t shim_count = 0;
    std::size_t pos = 0;
    while ((pos = header.find("inline std::uint32_t shim_", pos)) !=
           std::string::npos) {
        ++shim_count;
        pos += 1;
    }
    check(shim_count == 3, "support: shims deduplicated by (slot, arity)");
    const std::vector<std::string> helper_names = {
        "rd8(", "rd16(", "rd32(", "wr8(", "wr16(", "wr32(",
        "frame_base(", "addr32(", "udiv32(", "sdiv32(", "trap(",
        "frame_rd8(", "frame_rd16(", "frame_rd32(", "frame_rd64(",
        "frame_wr8(", "frame_wr16(", "frame_wr32(", "frame_wr64(",
        "frame_indexed_offset(",
    };
    for (const std::string& name : helper_names) {
        const std::size_t at = header.find(name);
        if (at == std::string::npos) {
            check(false, "support: helper present " + name);
            continue;
        }
        const std::size_t line_begin =
            header.rfind('\n', at) == std::string::npos
                ? 0
                : header.rfind('\n', at) + 1;
        check(header.compare(line_begin, 7, "inline ") == 0,
              "support: inline helper " + name);
    }
    check(header.find("inline std::uint32_t addr32(const void* ptr) {\n"
                      "    (void)ptr;\n"
                      "    return {};\n"
                      "}") != std::string::npos,
          "support: addr32 empty stub shape");
    check(header.find("#include <cstddef>") != std::string::npos,
          "support: cstddef included for frame helper offsets");
    check(header.find("x87_") == std::string::npos,
          "support: no x87 runtime helper stubs");
    check(header.find("#include <cmath>") != std::string::npos,
          "support: cmath included for native double <=> ops");
    check(header.find("#include <utility>") != std::string::npos,
          "support: utility included for std::swap");
    const std::vector<std::string> fsgs_helpers = {
        "fs_read8(", "fs_read16(", "fs_read32(", "fs_write8(",
        "fs_write16(", "fs_write32(", "gs_read8(", "gs_read16(",
        "gs_read32(", "gs_write8(", "gs_write16(", "gs_write32(",
    };
    for (const std::string& name : fsgs_helpers) {
        const std::size_t at = header.find(name);
        if (at == std::string::npos) {
            check(false, "support: FS/GS helper present " + name);
            continue;
        }
        const std::size_t line_begin =
            header.rfind('\n', at) == std::string::npos
                ? 0
                : header.rfind('\n', at) + 1;
        check(header.compare(line_begin, 7, "inline ") == 0,
              "support: inline FS/GS helper " + name);
    }
    check(header.find("inline std::uint32_t fs_read8(std::uint32_t offset) {\n"
                      "    (void)offset;\n"
                      "    return {};\n"
                      "}") != std::string::npos,
          "support: fs_read8 empty stub shape");
    check(header.find("inline void gs_write32(std::uint32_t offset, "
                      "std::uint32_t value) {\n"
                      "    (void)offset;\n"
                      "    (void)value;\n"
                      "}") != std::string::npos,
          "support: gs_write32 empty stub shape");
    check(header.find("#include <type_traits>") != std::string::npos,
          "support: type_traits included for runtime compatibility");
    check(header.find("#include <bit>") != std::string::npos,
          "support: bit included for bit_cast");
    check(header.find(
              "template <class Fn>\n"
              "Fn* resolve_fn(std::uint32_t target) {\n"
              "    (void)target;\n"
              "    return nullptr;\n"
              "}") != std::string::npos,
          "support: generic resolve_fn stub shape");
    check(header.find("rt::call_" "indirect") == std::string::npos,
          "support: no legacy indirect-call template remains (resolve_fn only)");
    remember("support", header);
}

// 23) Import thunk bodies are whole manual.
void guard_import_thunk() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const EmitResult result =
        emit_bytes(bytes_of({0xC3}), facts, abi, nullptr, true);
    check(result.status == EmitStatus::ManualFunction,
          "import thunk: manual_function status");
    check(result.whole_reason.has_value() &&
              *result.whole_reason == Reason::ImportThunkBody,
          "import thunk: whole reason import_thunk_body");
    remember("import thunk", result.definition);
}

// 24) Register defaults: entry non-parameter registers are zero.
void guard_register_defaults() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    abi.stack_params = {arg0};
    const EmitResult result = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0xC9, 0xC3}), facts, abi);
    require_no_manual(result, "register defaults");
    check(result.definition.find("std::uint32_t eax = 0;") !=
              std::string::npos,
          "register defaults: eax default zero");
    check(result.definition.find("std::uint32_t ebx = 0;") !=
              std::string::npos,
          "register defaults: ebx default zero");
    check(result.definition.find("std::uint32_t ecx = 0;") ==
              std::string::npos,
          "register defaults: parameter register not redeclared");
    remember("register defaults", result.definition);
}

// 25) Cross-check with body_abi's read-clear predicates (shared contract):
// self-mov/self-lea/zeroing/constant-result idioms clear the ABI entry read;
// paired callee-saved push/pop clears the save read; the ABI-only `push ecx`
// dummy exclusion is NOT used as a codegen skip.
void guard_body_abi_cross() {
    const auto scan = [](const std::vector<u8>& bytes, BodyFunctionScan* out) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry;
        range.end = kEntry + static_cast<guest_ea>(bytes.size());
        BodyInput input;
        input.entry_ea = kEntry;
        input.hull_base_ea = kEntry;
        input.hull = std::span<const u8>(bytes.data(), bytes.size());
        input.ranges = std::span<const CodeRange>(&range, 1);
        std::string error;
        return scan_body_function(input, out, &error);
    };
    const auto abi_facts = [&](const std::vector<u8>& bytes,
                               BodyAbiFacts* out) {
        BodyFunctionScan found;
        if (!scan(bytes, &found)) return false;
        *out = found.abi;
        return true;
    };
    const struct {
        const char* name;
        std::vector<u8> bytes;
    } read_clears[] = {
        {"self mov", bytes_of({0x89, 0xC9, 0xC3})},
        {"self lea", bytes_of({0x8D, 0x09, 0xC3})},
        {"xor self", bytes_of({0x31, 0xC9, 0xC3})},
        {"or all ones", bytes_of({0x83, 0xC9, 0xFF, 0xC3})},
        {"and zero", bytes_of({0x83, 0xE1, 0x00, 0xC3})},
    };
    for (const auto& item : read_clears) {
        BodyAbiFacts facts;
        check(abi_facts(item.bytes, &facts),
              std::string(item.name) + ": scan ok");
        check(!facts.ecx_param,
              std::string(item.name) + ": body_abi clears the entry ECX read");
        BodyAbiFacts emit_facts = make_facts(BodyFrameKind::Frameless);
        BodyAbiResolution abi = make_abi();
        const EmitResult emitted =
            emit_bytes(item.bytes, emit_facts, abi);
        check(!has_spot(emitted, Reason::OpUnsupported),
              std::string(item.name) + ": emitter lowers the idiom");
        remember(item.name, emitted.definition);
    }

    {
        BodyAbiFacts facts;
        check(abi_facts(bytes_of({0x53, 0x5B, 0xC3}), &facts),
              "save pair cross: scan ok");
        check((facts.other_reg_mask & (1u << 3)) == 0,
              "save pair cross: body_abi clears the paired EBX save read");
        BodyAbiFacts emit_facts = make_facts(BodyFrameKind::Frameless);
        BodyAbiResolution abi = make_abi();
        const EmitResult emitted =
            emit_bytes(bytes_of({0x53, 0x5B, 0xC3}), emit_facts, abi);
        require_no_manual(emitted, "save pair cross");
        remember("save pair cross", emitted.definition);
    }

    {
        // `push ecx` in a standard frame with no sub esp: body_abi records the
        // ABI-only dummy exclusion, while the emitter must treat the push as a
        // real push (no codegen skip) and account for it as manual.
        const std::vector<u8> bytes = bytes_of({0x55, 0x89, 0xE5, 0x51, 0xC3});
        BodyAbiFacts facts;
        check(abi_facts(bytes, &facts), "push ecx cross: scan ok");
        check(facts.ecx_push_dummy_excluded,
              "push ecx cross: body_abi records the ABI-only dummy");
        const BodyAbiFacts emit_facts = make_facts(BodyFrameKind::StandardEbp);
        const BodyAbiResolution abi = make_abi();
        const EmitResult emitted = emit_bytes(bytes, emit_facts, abi);
        check(emitted.definition.find("std::uint32_t p0") == std::string::npos,
              "push ecx cross: emitter does not materialize an unused push");
        check(has_spot_at(emitted, 0x00401003u, Reason::PushCrossBlock),
              "push ecx cross: pending push is explicitly accounted");
        check(emitted.definition.find("// MANUAL @0x00401003") !=
                  std::string::npos,
              "push ecx cross: push EA is named in a MANUAL marker");
        remember("push ecx cross", emitted.definition);
    }
}

// 26) Cross-block pending: the push is in the entry block and the call is in a
// later block reached by a jump. pN must be function-scope and assigned at the
// push, and the call must receive its value.
void guard_cross_block_pending() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    callee_abi.stack_params = {arg0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult result = emit_bytes(
        bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0xEB, 0x05, 0xC3, 0x90, 0x90,
                  0x90, 0x90, 0xE8, 0xEF, 0x00, 0x00, 0x00, 0xC3}),
        facts, caller_abi, &index);
    require_no_manual(result, "cross-block pending");
    check(result.definition.find("std::uint32_t p0 = 0;") != std::string::npos,
          "cross-block pending: p0 is declared at function scope");
    check(result.definition.find("p0 = 0x00000002u;") != std::string::npos,
          "cross-block pending: the push block assigns p0");
    check(result.definition.find("eax = guest_fn_00401100(p0);") !=
              std::string::npos,
          "cross-block pending: the call block receives the p0 value");
    check(result.definition.find("std::uint32_t p0 = 0x00000002u;") ==
              std::string::npos,
          "cross-block pending: no shadowing block-local p0");
    check(result.incompatible.empty(),
          "cross-block pending: no incompatible call");
    remember("cross-block pending", result.definition);
}

// 27) Typed-call gate: unreliable callee or pending != declared stack slots
// must block the call itself, keep every consumed push accounted, and emit an
// incompatible.tsv row.
void guard_call_gate() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    std::vector<EmitImportThunk> imports;

    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.stack_offsets = {0, 4};
        BodyStackArg a0;
        a0.stack_off = 0;
        a0.width_bits = 32;
        BodyStackArg a1;
        a1.stack_off = 4;
        a1.width_bits = 32;
        callee_abi.stack_params = {a0, a1};
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0xE8, 0xF6, 0x00, 0x00,
                      0x00, 0xC3}),
            facts, caller_abi, &index);
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "gate missing: no live call is emitted");
        check(has_spot_at(r, 0x00401005u, Reason::CallArgsMismatch),
              "gate missing: call site has call_args_mismatch");
        check(has_spot_at(r, 0x00401005u, Reason::CallArgMissing),
              "gate missing: missing stack arg spot retained");
        check(has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed),
              "gate missing: consumed push is recorded");
        const ManualSpot* call =
            find_spot(r, 0x00401005u, Reason::CallArgsMismatch);
        check(call != nullptr && call->action == "call_skipped",
              "gate missing: call action is call_skipped");
        check(r.definition.find("eax = 0x00000000u;") != std::string::npos,
              "gate missing: eax zero placeholder");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].site_ea == 0x00401005u &&
                  r.incompatible[0].target_ea == 0x00401100u &&
                  r.incompatible[0].reason == Reason::CallArgsMismatch &&
                  !r.incompatible[0].tail,
              "gate missing: incompatible row");
        remember("gate missing", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0xE8, 0xF6, 0x00, 0x00,
                      0x00, 0xC3}),
            facts, caller_abi, &index);
        // Caller-cleanup (ret_imm == 0) is allowed to see a surplus pending
        // push: the zero-slot call stays live, keeps the pending push, and
        // the unconsumed leftover is reported as PushCrossBlock at block end.
        check(r.definition.find("eax = guest_fn_00401100();") !=
                  std::string::npos,
              "gate surplus: live zero-arg call is emitted");
        check(!has_spot_at(r, 0x00401005u, Reason::CallArgsMismatch),
              "gate surplus: call site has no call_args_mismatch");
        check(has_spot_at(r, 0x00401000u, Reason::PushCrossBlock),
              "gate surplus: unconsumed surplus push reported at block end");
        check(!has_spot_at(r, 0x00401000u, Reason::PushSurplus) &&
                  !has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed),
              "gate surplus: live call records no surplus/consumed gate spot");
        check(r.incompatible.empty(),
              "gate surplus: no incompatible row for allowed surplus");
        remember("gate surplus", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.unknown_reasons = "width";
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, caller_abi,
            &index);
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "gate unreliable: no live call is emitted");
        check(has_spot_at(r, 0x00401000u, Reason::CalleeAbiUnsupported),
              "gate unreliable: call site has callee_abi_unsupported");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].reason == Reason::CalleeAbiUnsupported &&
                  r.incompatible[0].detail.find("unknown_reasons=width") !=
                      std::string::npos,
              "gate unreliable: incompatible row names the reason");
        remember("gate unreliable", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, caller_abi,
            &index);
        require_no_manual(r, "gate reliable empty");
        check(r.definition.find("eax = guest_fn_00401100();") !=
                  std::string::npos,
              "gate reliable empty: zero-arg reliable call stays live");
        remember("gate reliable empty", r.definition);
    }
}

// 28) Call-gate token narrowing: caller_conflict_* is allowed, everything
// else (including ret_imm_conflict and unknown tokens) stays fail-closed.
// An explicit ECX callee parameter always receives the current C++ ecx.
void guard_call_gate_conflicts() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    std::vector<EmitImportThunk> imports;

    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.unknown_reasons = "caller_conflict_ecx";
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, make_abi(),
            &index);
        require_no_manual(r, "caller_conflict ecx live");
        check(r.definition.find("eax = guest_fn_00401100();") !=
                  std::string::npos,
              "caller_conflict ecx live: no ecx argument is passed");
        check(r.definition.find("guest_fn_00401100(ecx") == std::string::npos,
              "caller_conflict ecx live: callee has no ecx parameter");
        check(r.incompatible.empty(),
              "caller_conflict ecx live: no incompatible row");
        remember("caller_conflict ecx live", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.unknown_reasons = "caller_conflict_ecx, caller_conflict_edx";
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, make_abi(),
            &index);
        require_no_manual(r, "caller_conflict edx live");
        check(r.definition.find("eax = guest_fn_00401100();") !=
                  std::string::npos,
              "caller_conflict edx live: allowlisted token is trimmed");
        remember("caller_conflict edx live", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.unknown_reasons = "caller_conflict_ecx,extent_incomplete";
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, make_abi(),
            &index);
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "gate token unknown: no live call");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].detail.find(
                      "unknown_reasons=extent_incomplete") !=
                      std::string::npos,
              "gate token unknown: only the blocking token is named");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].detail.find("caller_conflict_ecx") ==
                      std::string::npos,
              "gate token unknown: allowlisted token is not reported as blocker");
        remember("gate token unknown", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.unknown_reasons = "caller_conflict_ecx,ret_imm_conflict";
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, make_abi(),
            &index);
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "gate ret_imm_conflict: no live call");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].detail.find(
                      "unknown_reasons=ret_imm_conflict") != std::string::npos,
              "gate ret_imm_conflict: remains a blocking token");
        remember("gate ret_imm_conflict", r.definition);
    }
    {
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.ecx = true;
        BodyAbiResolution caller_abi = make_abi();
        caller_abi.ecx = true;
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{0x00401100u, &callee_abi, false},
        };
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports = std::span<const EmitImportThunk>(imports.data(),
                                                         imports.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3}), facts, caller_abi,
            &index);
        require_no_manual(r, "call gate explicit ecx");
        check(definition_signature_line(r.definition).find(
                  "std::uint32_t ecx") != std::string::npos,
              "call gate explicit ecx: caller ecx is a parameter");
        check(r.definition.find("eax = guest_fn_00401100(ecx);") !=
                  std::string::npos,
              "call gate explicit ecx: passes the current ecx without a mov");
        check(r.definition.find("ecx = ") == std::string::npos,
              "call gate explicit ecx: no synthetic ecx write");
        remember("call gate explicit ecx", r.definition);
    }
}

// 29) Sparse stack offsets: [0,8] declares max slot 2 but has a hole at slot
// 1. With three pending pushes the old max-count check would have called live
// and silently dropped the middle push; the gate must skip the call instead.
void guard_sparse_stack_offsets() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.stack_offsets = {0, 8};
    BodyStackArg a0;
    a0.stack_off = 0;
    a0.width_bits = 32;
    BodyStackArg a1;
    a1.stack_off = 8;
    a1.width_bits = 32;
    callee_abi.stack_params = {a0, a1};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult r = emit_bytes(
        bytes_of({0x6A, 0x01, 0x6A, 0x02, 0x6A, 0x03, 0xE8, 0xF5, 0x00, 0x00,
                  0x00, 0xC3}),
        facts, caller_abi, &index);
    check(r.definition.find("= guest_fn_") == std::string::npos,
          "sparse stack offsets: no live call is emitted");
    check(has_spot_at(r, 0x00401006u, Reason::CallArgsMismatch),
          "sparse stack offsets: call site has call_args_mismatch");
    check(r.incompatible.size() == 1 &&
              r.incompatible[0].reason == Reason::CallArgsMismatch &&
              r.incompatible[0].detail.find("sparse stack offsets") !=
                  std::string::npos &&
              r.incompatible[0].detail.find("[0,8]") != std::string::npos,
          "sparse stack offsets: incompatible detail names the sparse offsets");
    check(has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed) &&
              has_spot_at(r, 0x00401002u, Reason::CallArgsUnconsumed) &&
              has_spot_at(r, 0x00401004u, Reason::CallArgsUnconsumed),
          "sparse stack offsets: all three pushes stay accounted");
    remember("sparse stack offsets", r.definition);
}

// 30) P1.7 join: two reachable predecessors with equal pending_out propagate
// the pending push; unequal pending_out lists do not.
void guard_join_pending() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.stack_offsets = {0};
    BodyStackArg a0;
    a0.stack_off = 0;
    a0.width_bits = 32;
    callee_abi.stack_params = {a0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    {
        // test eax,eax; push 2; jz call; jmp call; (unreachable ret/nops);
        // call 0x401100; ret. Both predecessors carry the same push index.
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x68, 0x02, 0x00, 0x00, 0x00, 0x74, 0x08,
                      0xEB, 0x06, 0xC3, 0x90, 0x90, 0x90, 0x90, 0x90, 0xE8,
                      0xEA, 0x00, 0x00, 0x00, 0xC3}),
            facts, caller_abi, &index);
        require_no_manual(r, "join pending equal");
        check(r.definition.find("std::uint32_t p0 = 0;") !=
                  std::string::npos,
              "join pending equal: p0 is function-scope");
        check(r.definition.find("p0 = 0x00000002u;") != std::string::npos,
              "join pending equal: push assigns p0");
        check(r.definition.find("eax = guest_fn_00401100(p0);") !=
                  std::string::npos,
              "join pending equal: both predecessors propagate the push");
        check(r.incompatible.empty(),
              "join pending equal: no incompatible row");
        remember("join pending equal", r.definition);
    }
    {
        // jz pathB; pathA push 2; jmp join; pathB push 3; jmp join; call.
        // The pending lists hold different push indices but the same arity:
        // the acyclic merge pass replaces them with one Phi slot.
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x09, 0xC3,
                      0x90, 0x90, 0x90, 0x6A, 0x03, 0xEB, 0x01, 0x90, 0xE8,
                      0xEA, 0x00, 0x00, 0x00, 0xC3}),
            facts, caller_abi, &index);
        require_no_manual(r, "join pending equal-arity merge");
        check(r.definition.find("eax = guest_fn_00401100(pj_00401011_0);") !=
                  std::string::npos,
              "join pending equal-arity merge: call reads the Phi slot");
        const std::size_t pj_decl =
            r.definition.find("std::uint32_t pj_00401011_0 = 0;");
        check(pj_decl != std::string::npos &&
                  pj_decl < r.definition.find("L_00401000:"),
              "join pending equal-arity merge: pj declared before L_");
        check(r.definition.find("pj_00401011_0 = p0;") != std::string::npos &&
                  r.definition.find("pj_00401011_0 = p1;") != std::string::npos,
              "join pending equal-arity merge: both preds assign pj");
        check(r.incompatible.empty(),
              "join pending equal-arity merge: no incompatible row");
        remember("join pending equal-arity merge", r.definition);
    }
}

// 31) P1.9: a manual non-call Pop must not silently consume pending. The push
// before pop [esp] survives to the following live call.
void guard_manual_pop_keeps_pending() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.stack_offsets = {0};
    BodyStackArg a0;
    a0.stack_off = 0;
    a0.width_bits = 32;
    callee_abi.stack_params = {a0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult r = emit_bytes(
        bytes_of({0x6A, 0x02, 0x8F, 0x04, 0x24, 0xE8, 0xF6, 0x00, 0x00, 0x00,
                  0xC3}),
        facts, caller_abi, &index);
    check(has_spot_at(r, 0x00401002u, Reason::EspRelative),
          "manual pop keeps pending: pop [esp] remains manual");
    check(r.definition.find("eax = guest_fn_00401100(p0);") !=
              std::string::npos,
          "manual pop keeps pending: following call still sees the push");
    check(has_spot_at(r, 0x00401005u, Reason::CallArgsMismatch) == false,
          "manual pop keeps pending: call is not gated for missing arg");
    check(has_spot_at(r, 0x00401000u, Reason::CallArgsUnconsumed) == false &&
              has_spot_at(r, 0x00401000u, Reason::PushCrossBlock) == false,
          "manual pop keeps pending: the push is consumed by the call");
    check(r.incompatible.empty(),
          "manual pop keeps pending: no incompatible row");
    remember("manual pop keeps pending", r.definition);
}

// 32) PF: parity of the low byte, with both jp and jnp polarity.
void guard_pf_bit() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const auto run = [&](u8 opcode) {
        return emit_bytes(bytes_of({0x85, 0xC0, opcode, 0x00, 0xC3}), facts,
                          abi);
    };
    const EmitResult jp = run(0x7A);
    require_no_manual(jp, "pf jp");
    check(jp.definition.find("std::uint32_t t0 = (eax & eax);") !=
              std::string::npos,
          "pf jp: test result is materialized");
    check(jp.definition.find("(t0 ^ (t0 >> 0x00000004u))") !=
              std::string::npos &&
              jp.definition.find("0x00000001u) == 0x00000000u") !=
                  std::string::npos,
          "pf jp: PF is parity of the low byte");
    check(jp.definition.find("0x80000000u") == std::string::npos,
          "pf jp: only PF is computed");
    check(jp.definition.find("if (!") == std::string::npos,
          "pf jp: condition polarity is positive");
    check(jp.definition.find("goto L_00401004;") != std::string::npos,
          "pf jp: true edge target");

    const EmitResult jnp = run(0x7B);
    require_no_manual(jnp, "pf jnp");
    check(jnp.definition.find("(t0 ^ (t0 >> 0x00000004u))") !=
              std::string::npos &&
              jnp.definition.find("if (!") != std::string::npos,
          "pf jnp: PF condition is negated");
    remember("pf jp", jp.definition);
    remember("pf jnp", jnp.definition);
}

// 32b) x87 helpers: supported forms lower to empty-stub calls with the right
// width, pop, ST index and address/value-bits argument; fnstsw ax preserves the
// high half; unsupported forms and existing manual memory categories stay
// manual; x87 compare/status instructions are flag-pure.
void guard_x87_helpers() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    const auto with_fld1 = [&](int count, std::initializer_list<unsigned> body) {
        std::vector<u8> bytes;
        for (int i = 0; i < count; ++i) {
            bytes.push_back(0xD9);
            bytes.push_back(0xE8);
        }
        const std::vector<u8> tail = bytes_of(body);
        bytes.insert(bytes.end(), tail.begin(), tail.end());
        return bytes;
    };
    const auto expect = [&](const std::vector<u8>& bytes,
                            const std::string& label,
                            const std::string& shape) {
        const EmitResult r = emit_bytes(bytes, frameless, abi);
        require_no_manual(r, label);
        check(has(r, shape), label + " shape", shape.c_str());
        check(!has(r, "rt::x87_"), label + ": no rt::x87_ helper");
        remember(label, r.definition);
        return r;
    };
    const auto expect_no_code = [&](const std::vector<u8>& bytes,
                                    const std::string& label) {
        const EmitResult r = emit_bytes(bytes, frameless, abi);
        require_no_manual(r, label);
        check(!has(r, "rt::x87_"), label + ": no rt::x87_ helper");
        remember(label, r.definition);
        return r;
    };

    {
        const EmitResult r = expect(
            {0xD9, 0x00, 0xC3}, "x87 fld m32",
            "fp0 = static_cast<double>(std::bit_cast<float>("
            "rt::rd32(eax)));");
        check(has(r, "double fp0 = 0.0;"), "x87 fld m32: fp0 declared");
    }
    expect({0xDD, 0x00, 0xC3}, "x87 fld m64",
           "fp0 = std::bit_cast<double>(static_cast<std::uint64_t>("
           "rt::rd32(eax)) |");
    expect({0xDB, 0x00, 0xC3}, "x87 fild m32int",
           "fp0 = static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax)));");
    expect(with_fld1(1, {0xD9, 0x18, 0xC3}), "x87 fstp m32",
           "rt::wr32(eax, std::bit_cast<std::uint32_t>("
           "static_cast<float>(fp0)));");
    expect(with_fld1(1, {0xDD, 0x18, 0xC3}), "x87 fstp m64",
           "rt::wr32(eax, static_cast<std::uint32_t>("
           "std::bit_cast<std::uint64_t>(fp0)));");
    expect(with_fld1(1, {0xDF, 0x38, 0xC3}), "x87 fistp m64int",
           "static_cast<std::int64_t>(fp0)");
    expect(with_fld1(3, {0xD9, 0xC2, 0xC3}), "x87 fld st(2)",
           "fp3 = fp0;");
    expect(with_fld1(2, {0xDD, 0xD9, 0xC3}), "x87 fstp st(1)",
           "fp0 = fp1;");
    expect(with_fld1(2, {0xD9, 0xC9, 0xC3}), "x87 fxch st(1)",
           "std::swap(fp1, fp0);");
    expect(with_fld1(2, {0xD8, 0xC1, 0xC3}), "x87 fadd st,st(1)",
           "fp1 = (fp1 + fp0);");
    expect(with_fld1(2, {0xDE, 0xC1, 0xC3}), "x87 faddp st(1),st",
           "fp0 = (fp0 + fp1);");
    expect(with_fld1(2, {0xDE, 0xE1, 0xC3}), "x87 fsubrp st(1),st",
           "fp0 = (fp1 - fp0);");

    const std::string sw_decl = "std::uint16_t fp_sw = 0;";
    const std::string sw_assign =
        "fp_sw = static_cast<std::uint16_t>((fp_sw & 0xbaffu) |";
    const std::string nan_a = "std::isnan(fp1) || std::isnan(fp0)";
    {
        const EmitResult r = expect(with_fld1(2, {0xD8, 0xD1, 0xC3}),
                                    "x87 fcom st(1)", sw_assign);
        check(has(r, sw_decl), "x87 fcom st(1): fp_sw declared");
        check(has(r, nan_a) && has(r, "0x4500u") && has(r, "0x0100u") &&
                  has(r, "0x4000u"),
              "x87 fcom st(1): NaN/greater/less/equal flags composed");
    }
    expect(with_fld1(2, {0xD8, 0xD9, 0xC3}), "x87 fcomp st(1)",
           nan_a);
    expect(with_fld1(2, {0xDD, 0xE1, 0xC3}), "x87 fucom st(1)",
           nan_a);
    expect(with_fld1(3, {0xDD, 0xEA, 0xC3}), "x87 fucomp st(2)",
           "std::isnan(fp2) || std::isnan(fp0)");
    expect(with_fld1(2, {0xDE, 0xD9, 0xC3}), "x87 fcompp", nan_a);
    expect(with_fld1(2, {0xDA, 0xE9, 0xC3}), "x87 fucompp", nan_a);
    expect(with_fld1(1, {0xDC, 0x10, 0xC3}), "x87 fcom m64",
           "const double t0 = std::bit_cast<double>");
    expect(with_fld1(1, {0xD8, 0x18, 0xC3}), "x87 fcomp m32",
           "const double t0 = static_cast<double>("
           "std::bit_cast<float>(rt::rd32(eax)));");

    {
        const EmitResult r = expect_no_code({0xD9, 0x28, 0xC3},
                                            "x87 fldcw");
        check(!has(r, "fldcw"), "x87 fldcw: structurally ignored");
    }
    expect({0xD9, 0x38, 0xC3}, "x87 fnstcw",
           "rt::wr16(eax, 0x0000027fu);");
    {
        const EmitResult r = expect(
            {0xDF, 0xE0, 0xC3}, "x87 fnstsw ax",
            "eax = (eax & 0xffff0000u) | "
            "static_cast<std::uint32_t>(fp_sw);");
        check(has(r, sw_decl), "x87 fnstsw ax: fp_sw declared");
    }
    expect({0xDD, 0x38, 0xC3}, "x87 fnstsw mem",
           "rt::wr16(eax, static_cast<std::uint32_t>(fp_sw));");
    expect_no_code({0x9B, 0xC3}, "x87 fwait");
    expect({0xD9, 0xEE, 0xC3}, "x87 fldz", "fp0 = 0.0;");
    expect({0xD9, 0xE8, 0xC3}, "x87 fld1", "fp0 = 1.0;");
    expect(with_fld1(1, {0xD9, 0xE0, 0xC3}), "x87 fchs",
           "fp0 = -fp0;");
    expect(with_fld1(1, {0xD9, 0xE1, 0xC3}), "x87 fabs",
           "fp0 = std::fabs(fp0);");
    expect(with_fld1(1, {0xD9, 0xFA, 0xC3}), "x87 fsqrt",
           "fp0 = std::sqrt(fp0);");
    expect(with_fld1(1, {0xD9, 0xFE, 0xC3}), "x87 fsin",
           "fp0 = std::sin(fp0);");
    expect(with_fld1(1, {0xD9, 0xFF, 0xC3}), "x87 fcos",
           "fp0 = std::cos(fp0);");

    // Mechanically lowered constants and <cmath> unary operations.
    expect({0xD9, 0xEB, 0xC3}, "x87 fldpi",
           "fp0 = 3.14159265358979323846;");
    expect({0xD9, 0xEA, 0xC3}, "x87 fldl2e",
           "fp0 = 1.44269504088896340736;");
    expect({0xD9, 0xEC, 0xC3}, "x87 fldlg2",
           "fp0 = 0.30102999566398119521;");
    expect({0xD9, 0xED, 0xC3}, "x87 fldln2",
           "fp0 = 0.69314718055994530942;");
    expect(with_fld1(1, {0xD9, 0xFC, 0xC3}), "x87 frndint",
           "fp0 = std::nearbyint(fp0);");
    expect(with_fld1(1, {0xD9, 0xF0, 0xC3}), "x87 f2xm1",
           "fp0 = (std::exp2(fp0) - 1.0);");
    expect(with_fld1(2, {0xD9, 0xF1, 0xC3}), "x87 fyl2x",
           "fp0 = (fp0 * std::log2(fp1));");
    expect(with_fld1(2, {0xD9, 0xF3, 0xC3}), "x87 fpatan",
           "fp0 = std::atan2(fp0, fp1);");
    expect(with_fld1(2, {0xD9, 0xFD, 0xC3}), "x87 fscale",
           "fp1 = (fp1 * std::exp2(std::trunc(fp0)));");
    // fnclex/fclex/fnop are depth-free control no-ops: valid at depth 0.
    expect_no_code({0xDB, 0xE2, 0xC3}, "x87 fnclex at depth 0");
    expect_no_code({0xD9, 0xD0, 0xC3}, "x87 fnop at depth 0");

    // Cold x87 operations stay fail-closed manual, not runtime-stack calls.
    const auto expect_cold_manual = [&](unsigned opcode,
                                       const std::string& label) {
        const EmitResult r =
            emit_bytes(with_fld1(1, {0xD9, opcode, 0xC3}), frameless, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FpOrVector),
              label + ": fail-closed manual spot");
        check(!has(r, "rt::x87_"), label + ": no rt::x87_ helper");
        remember(label, r.definition);
    };
    expect_cold_manual(0xF8, "x87 fprem manual");
    expect_cold_manual(0xFD, "x87 fscale depth1 manual");

    expect({0xDF, 0x00, 0xC3}, "x87 fild m16int",
           "fp0 = static_cast<double>(static_cast<std::int16_t>("
           "rt::rd16(eax)));");
    expect({0xDF, 0x28, 0xC3}, "x87 fild m64int",
           "fp0 = static_cast<double>(static_cast<std::int64_t>(");
    {
        const EmitResult r = emit_bytes(bytes_of({0xDB, 0x28, 0xC3}),
                                        frameless, abi);
        check(has_spot_at(r, 0x00401000u, Reason::FpOrVector),
              "x87 fld m80: unsupported width stays manual");
        check(!has(r, "rt::x87_"), "x87 fld m80: no rt::x87_ helper");
        remember("x87 fld m80 manual", r.definition);
    }
    {
        const EmitResult r = emit_bytes(with_fld1(1, {0xDB, 0x38, 0xC3}),
                                        frameless, abi);
        check(has_spot_at(r, 0x00401002u, Reason::FpOrVector),
              "x87 fstp m80: unsupported width stays manual");
        check(!has(r, "rt::x87_"), "x87 fstp m80: no rt::x87_ helper");
        remember("x87 fstp m80 manual", r.definition);
    }

    expect(with_fld1(1, {0xDF, 0x10, 0xC3}), "x87 fist m16int",
           "rt::wr16(eax, static_cast<std::uint32_t>("
           "static_cast<std::uint16_t>(static_cast<std::int16_t>(fp0))));");
    expect(with_fld1(1, {0xDF, 0x18, 0xC3}), "x87 fistp m16int",
           "static_cast<std::int16_t>(fp0)");
    expect(with_fld1(1, {0xD9, 0x10, 0xC3}), "x87 fst m32",
           "rt::wr32(eax, std::bit_cast<std::uint32_t>("
           "static_cast<float>(fp0)));");
    expect(with_fld1(1, {0xDD, 0x10, 0xC3}), "x87 fst m64",
           "std::bit_cast<std::uint64_t>(fp0)");
    expect(with_fld1(1, {0xDB, 0x10, 0xC3}), "x87 fist m32int",
           "rt::wr32(eax, static_cast<std::uint32_t>("
           "static_cast<std::int32_t>(fp0)));");
    expect(with_fld1(1, {0xDB, 0x18, 0xC3}), "x87 fistp m32int",
           "static_cast<std::int32_t>(fp0)");

    expect(with_fld1(1, {0xD8, 0x00, 0xC3}), "x87 fadd m32",
           "fp0 = (fp0 + static_cast<double>(std::bit_cast<float>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xDC, 0x00, 0xC3}), "x87 fadd m64",
           "fp0 = (fp0 + std::bit_cast<double>(");
    expect(with_fld1(1, {0xD8, 0x20, 0xC3}), "x87 fsub m32",
           "fp0 = (fp0 - static_cast<double>(std::bit_cast<float>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xD8, 0x28, 0xC3}), "x87 fsubr m32",
           "fp0 = (static_cast<double>(std::bit_cast<float>("
           "rt::rd32(eax))) - fp0);");
    expect(with_fld1(1, {0xD8, 0x30, 0xC3}), "x87 fdiv m32",
           "fp0 = (fp0 / static_cast<double>(std::bit_cast<float>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xD8, 0x38, 0xC3}), "x87 fdivr m32",
           "fp0 = (static_cast<double>(std::bit_cast<float>("
           "rt::rd32(eax))) / fp0);");
    expect(with_fld1(2, {0xD8, 0xE9, 0xC3}), "x87 fsubr st,st(1)",
           "fp1 = (fp0 - fp1);");
    expect(with_fld1(2, {0xD8, 0xF9, 0xC3}), "x87 fdivr st,st(1)",
           "fp1 = (fp0 / fp1);");
    expect(with_fld1(1, {0xDA, 0x00, 0xC3}), "x87 fiadd m32int",
           "fp0 = (fp0 + static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xDA, 0x20, 0xC3}), "x87 fisub m32int",
           "fp0 = (fp0 - static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xDA, 0x28, 0xC3}), "x87 fisubr m32int",
           "fp0 = (static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax))) - fp0);");
    expect(with_fld1(1, {0xDA, 0x30, 0xC3}), "x87 fidiv m32int",
           "fp0 = (fp0 / static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax))));");
    expect(with_fld1(1, {0xDA, 0x38, 0xC3}), "x87 fidivr m32int",
           "fp0 = (static_cast<double>(static_cast<std::int32_t>("
           "rt::rd32(eax))) / fp0);");

    // Stack arguments are C++ parameters: value bits, never an address.
    const BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
    BodyStackArg arg64;
    arg64.stack_off = 0;
    arg64.ebp_disp = 8;
    arg64.width_bits = 64;
    BodyAbiResolution stack64 = make_abi();
    stack64.ecx = true;
    stack64.stack_params = {arg64};
    const auto emit_stack = [&](const std::vector<u8>& body,
                                const BodyAbiResolution& a) {
        std::vector<u8> bytes = {0x55, 0x89, 0xE5};
        bytes.insert(bytes.end(), body.begin(), body.end());
        bytes.push_back(0xC9);
        bytes.push_back(0xC3);
        return emit_bytes(bytes, std_facts, a);
    };
    const auto expect_stack = [&](const std::vector<u8>& body,
                                  const BodyAbiResolution& a,
                                  const std::string& label,
                                  const std::string& shape) {
        const EmitResult r = emit_stack(body, a);
        require_no_manual(r, label);
        check(has(r, shape), label + " shape", shape.c_str());
        check(!has(r, "rt::x87_"), label + ": no rt::x87_ helper");
        remember(label, r.definition);
        return r;
    };
    {
        const EmitResult r = expect_stack(
            with_fld1(0, {0xDD, 0x45, 0x08}), stack64,
            "x87 stack64 fld m64",
            "fp0 = std::bit_cast<double>(static_cast<std::uint64_t>("
            "arg0));");
        check(r.definition.find("rt::rd") == std::string::npos,
              "x87 stack64 fld m64: no guest memory read");
    }
    expect_stack(with_fld1(1, {0xDD, 0x5D, 0x08}), stack64,
                 "x87 stack64 fstp m64",
                 "arg0 = std::bit_cast<std::uint64_t>(fp0);");
    expect_stack(
        with_fld1(0, {0xDB, 0x45, 0x0C}), stack64,
        "x87 stack64 fild m32int",
        "fp0 = static_cast<double>(static_cast<std::int32_t>("
        "static_cast<std::uint32_t>(((arg0 >> 0x00000020u) & "
        "0xffffffffu))));");
    {
        const EmitResult r = expect_stack(with_fld1(0, {0xD9, 0x6D, 0x0E}),
                                          stack64, "x87 stack64 fldcw", "");
        check(!has(r, "rt::x87_"), "x87 stack64 fldcw: no helper");
    }
    expect_stack(
        with_fld1(0, {0xD9, 0x7D, 0x0E}), stack64,
        "x87 stack64 fnstcw",
        "arg0 = (arg0 & 0x0000ffffffffffffull) | "
        "(static_cast<std::uint64_t>(0x0000027fu & 0x0000ffffu) << "
        "0x00000030u);");
    expect_stack(
        with_fld1(1, {0xD9, 0x5D, 0x08}), stack64, "x87 stack64 fstp m32",
        "arg0 = (arg0 & 0xffffffff00000000ull) | "
        "(std::bit_cast<std::uint32_t>(static_cast<float>(fp0)) & "
        "0xffffffffu);");

    BodyStackArg arg32;
    arg32.stack_off = 0;
    arg32.ebp_disp = 8;
    arg32.width_bits = 32;
    BodyAbiResolution stack32 = make_abi();
    stack32.ecx = true;
    stack32.stack_params = {arg32};
    {
        const EmitResult r = expect_stack(with_fld1(0, {0xD9, 0x6D, 0x0A}),
                                          stack32, "x87 stack32 fldcw", "");
        check(!has(r, "rt::x87_"), "x87 stack32 fldcw: no helper");
    }
    expect_stack(
        with_fld1(0, {0xD9, 0x7D, 0x0A}), stack32,
        "x87 stack32 fnstcw",
        "arg0 = (arg0 & 0x0000ffffu) | "
        "((0x0000027fu & 0x0000ffffu) << 0x00000010u);");
    expect_stack(with_fld1(1, {0xD9, 0x5D, 0x08}), stack32,
                 "x87 stack32 fstp m32",
                 "arg0 = std::bit_cast<std::uint32_t>("
                 "static_cast<float>(fp0));");

    // Existing manual categories stay manual.
    const EmitResult esp =
        emit_bytes(bytes_of({0xD9, 0x04, 0x24, 0xC3}), frameless, abi);
    check(has_spot_at(esp, 0x00401000u, Reason::EspRelative),
          "x87 esp memory stays manual");
    remember("x87 esp manual", esp.definition);
    const EmitResult segment = emit_bytes(
        bytes_of({0x64, 0xD9, 0x00, 0xC3}), frameless, abi);
    check(has_spot_at(segment, 0x00401000u, Reason::SegmentOverride),
          "x87 segment memory stays manual");
    remember("x87 segment manual", segment.definition);
    const EmitResult fcomi =
        emit_bytes(bytes_of({0xDB, 0xF1, 0xC3}), frameless, abi);
    check(has_spot_at(fcomi, 0x00401000u, Reason::FpOrVector),
          "x87 fcomi stays manual");
    remember("x87 fcomi manual", fcomi.definition);
    const EmitResult fldenv =
        emit_bytes(bytes_of({0xD9, 0x20, 0xC3}), frameless, abi);
    check(has_spot_at(fldenv, 0x00401000u, Reason::FpOrVector),
          "x87 unsupported form stays manual");
    remember("x87 fldenv manual", fldenv.definition);

    // A lowered x87 compare does not write EFLAGS and is skipped by the flag
    // scan: cmp; fld1; fld1; fcom st(1); jz -> jz uses the cmp.
    const EmitResult flag = emit_bytes(
        bytes_of({0x83, 0xF8, 0x01, 0xD9, 0xE8, 0xD9, 0xE8, 0xD8, 0xD1,
                  0x74, 0x00, 0xC3}),
        frameless, abi);
    require_no_manual(flag, "x87 compare is flag-pure");
    check(has(flag, sw_assign) && has(flag, nan_a),
          "x87 compare is flag-pure: native fp_sw compare preserved");
    check(!has(flag, "rt::x87_"),
          "x87 compare is flag-pure: no runtime helper");
    remember("x87 compare flag pure", flag.definition);
}

// 32b-2) Hidden ST0 input ABI (`REGS <group> st0`): the signature appends
// `double st0`; a st0 callee starts at x87 depth 1 with fp0 = st0; a caller
// at depth d passes its top fp<d-1> and the height drops by one (net 0 when
// the callee also returns Double); a depth-0 call fails closed.
void guard_st0_abi() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    {
        BodyAbiResolution abi = make_abi();
        abi.st0 = true;
        check(render_signature(kEntry, &abi) ==
                  "std::uint32_t guest_fn_00401000(double st0)",
              "st0 signature: appends double st0");
        BodyAbiResolution full = make_abi();
        full.ecx = true;
        full.st0 = true;
        full.stack_offsets = {0};
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        full.stack_params = {arg0};
        check(render_signature(kEntry, &full) ==
                  "std::uint32_t guest_fn_00401000(std::uint32_t ecx, "
                  "std::uint32_t arg0, double st0)",
              "st0 signature: appended after register and stack params");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        callee.return_kind = ReturnKind::Double;
        const EmitResult r =
            emit_bytes(bytes_of({0xD9, 0xE0, 0xC3}), frameless, callee);
        require_no_manual(r, "st0 callee fchs ret");
        check(has(r, "double fp0 = st0;"),
              "st0 callee: fp0 initialized from the st0 parameter");
        check(has(r, "fp0 = -fp0;"), "st0 callee: body lowers on fp0");
        check(has(r, "return fp0;"), "st0 callee: ret returns fp0");
        remember("st0 callee fchs ret", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // fld1; call 0x401100; ret
        const std::vector<u8> code = {0xD9, 0xE8, 0xE8, 0xF9, 0x00,
                                      0x00, 0x00, 0xC3};
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "st0 caller passes fp0");
        check(has(r, "double fp0 = 0.0;"),
              "st0 caller: depth 1 slot declared");
        check(has(r, "eax = guest_fn_00401100(fp0);"),
              "st0 caller: passes fp0 as the trailing st0 argument");
        check(!has(r, "fp1"), "st0 caller: height drops by one after the call");
        remember("st0 caller passes fp0", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        callee.ecx = true;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // fld1; mov ecx,5; call 0x401100; ret
        const std::vector<u8> code = {0xD9, 0xE8, 0xB9, 0x05, 0x00, 0x00,
                                      0x00, 0xE8, 0xF4, 0x00, 0x00, 0x00,
                                      0xC3};
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        require_no_manual(r, "st0 caller with ecx");
        check(has(r, "eax = guest_fn_00401100(ecx, fp0);"),
              "st0 caller: st0 argument follows the register arguments");
        remember("st0 caller with ecx", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        callee.return_kind = ReturnKind::Double;
        BodyAbiResolution caller = make_abi();
        caller.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // fld1; call 0x401100; ret
        const std::vector<u8> code = {0xD9, 0xE8, 0xE8, 0xF9, 0x00,
                                      0x00, 0x00, 0xC3};
        const EmitResult r = emit_bytes(code, frameless, caller, &index);
        require_no_manual(r, "st0 double callee caller");
        check(has(r, "double fp0 = 0.0;"),
              "st0 double callee: caller depth 1 slot declared");
        check(has(r, "fp0 = 1.0;"), "st0 double callee: caller push");
        check(has(r, "fp0 = guest_fn_00401100(fp0);"),
              "st0 double callee: net 0 writes fp0 with fp0 as st0 argument");
        check(has(r, "return fp0;"),
              "st0 double callee: caller returns the same top slot");
        check(!has(r, "fp1"),
              "st0 double callee: no second slot after net-0 call");
        remember("st0 double callee caller", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // call 0x401100 at depth 0; ret
        const std::vector<u8> code = {0xE8, 0xFB, 0x00, 0x00, 0x00, 0xC3};
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(r.status != EmitStatus::EmittedAuto,
              "st0 depth 0 call: function is not emitted auto");
        check(has_spot_at(r, kEntry, Reason::FpOrVector),
              "st0 depth 0 call: call site fails closed");
        check(!has(r, "guest_fn_00401100"),
              "st0 depth 0 call: no typed call emitted");
        check(!has(r, "double fp0"),
              "st0 depth 0 call: no x87 slot declared");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].reason == Reason::FpOrVector &&
                  r.incompatible[0].detail.find("st0 argument") !=
                      std::string::npos,
              "st0 depth 0 call: incompatible row names the st0 argument");
        remember("st0 depth 0 call fail-closed", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // jmp 0x401100 (tail call to a st0 callee at depth 0) fails closed
        // with FpOrVector because the required x87 stack slot is not live.
        const std::vector<u8> code = {0xE9, 0xFB, 0x00, 0x00, 0x00};
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(has_spot_at(r, kEntry, Reason::FpOrVector),
              "st0 tail call: fails closed");
        check(!has(r, "return guest_fn_00401100"),
              "st0 tail call: no typed tail return");
        remember("st0 tail call fail-closed", r.definition);
    }
}

// 32b-3) Two hidden ST0 inputs (`REGS <group> st0,st0`): signature renders
// `double st1, double st0` bottom-to-top, the caller passes fp<depth-2>,
// fp<depth-1>, the call net delta is -1 (consume 2, double result pushes 1),
// and a caller with fewer than two live slots fails closed.
void guard_st0_two_input_abi() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    {
        BodyAbiResolution abi = make_abi();
        abi.st0 = true;
        abi.st0_inputs = 2;
        check(render_signature(kEntry, &abi) ==
                  "std::uint32_t guest_fn_00401000(double st1, double st0)",
              "two st0 inputs: signature renders st1 then st0");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        callee.st0_inputs = 2;
        callee.return_kind = ReturnKind::Double;
        BodyAbiResolution caller = make_abi();
        caller.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // fld1; fld1; call 0x401100; ret
        const std::vector<u8> code = {0xD9, 0xE8, 0xD9, 0xE8, 0xE8, 0xF7,
                                      0x00, 0x00, 0x00, 0xC3};
        const EmitResult r = emit_bytes(code, frameless, caller, &index);
        require_no_manual(r, "two st0 callee caller");
        check(has(r, "double fp0 = 0.0, fp1 = 0.0;"),
              "two st0 callee: caller declares two slots");
        check(has(r, "fp1 = 1.0;"),
              "two st0 callee: second fld1 pushes fp1");
        check(has(r, "fp0 = guest_fn_00401100(fp0, fp1);"),
              "two st0 callee: passes fp0 (st1), fp1 (st0) and writes result "
              "to fp0");
        check(has(r, "return fp0;"),
              "two st0 callee: net -1 leaves the result on the top slot");
        check(!has(r, "fp2"), "two st0 callee: no third slot needed");
        remember("two st0 callee caller", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.st0 = true;
        callee.st0_inputs = 2;
        callee.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        // fld1; call 0x401100; ret (only one live ST0 slot)
        const std::vector<u8> code = {0xD9, 0xE8, 0xE8, 0xF9, 0x00, 0x00,
                                      0x00, 0xC3};
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index);
        check(r.status != EmitStatus::EmittedAuto,
              "two st0 depth 1 call: function is not emitted auto");
        check(has_spot_at(r, kEntry, Reason::FpOrVector),
              "two st0 depth 1 call: call site fails closed");
        check(!has(r, "guest_fn_00401100"),
              "two st0 depth 1 call: no typed call emitted");
    }
}

// 32c) S2c-FS: FS/GS segment memory lowers to fs_/gs_ read/write helper calls;
// LEA ignores the segment prefix; stack-base segment memory and segment
// register moves stay manual.
void guard_s2c_fs_helpers() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    abi.edx = true;

    const auto expect_lowered = [&](const std::vector<u8>& bytes,
                                    const std::string& label,
                                    const std::string& needle) {
        const EmitResult result = emit_bytes(bytes, facts, abi);
        require_no_manual(result, label);
        check(result.definition.find(needle) != std::string::npos,
              label + ": helper/offset shape");
        remember(label, result.definition);
    };

    struct SegmentCase {
        unsigned prefix;
        const char* name;
    };
    const SegmentCase segments[] = {{0x64u, "fs"}, {0x65u, "gs"}};
    for (const SegmentCase& seg : segments) {
        const std::string helper = std::string("rt::") + seg.name;
        const std::string label = seg.name;
        expect_lowered(bytes_of({seg.prefix, 0x8A, 0x00, 0xC3}),
                       "s2c " + label + " read8", helper + "_read8(eax)");
        expect_lowered(bytes_of({seg.prefix, 0x66, 0x8B, 0x00, 0xC3}),
                       "s2c " + label + " read16", helper + "_read16(eax)");
        expect_lowered(bytes_of({seg.prefix, 0x8B, 0x00, 0xC3}),
                       "s2c " + label + " read32", helper + "_read32(eax)");
        expect_lowered(bytes_of({seg.prefix, 0x88, 0x00, 0xC3}),
                       "s2c " + label + " write8", helper + "_write8(eax,");
        expect_lowered(bytes_of({seg.prefix, 0x66, 0x89, 0x00, 0xC3}),
                       "s2c " + label + " write16", helper + "_write16(eax,");
        expect_lowered(bytes_of({seg.prefix, 0x89, 0x00, 0xC3}),
                       "s2c " + label + " write32",
                       helper + "_write32(eax, eax);");
    }

    expect_lowered(bytes_of({0x64, 0x8B, 0x44, 0x88, 0x10, 0xC3}),
                   "s2c fs base+index*scale+disp",
                   "rt::fs_read32(eax + (ecx * 0x00000004u) + 0x00000010u)");
    expect_lowered(bytes_of({0x64, 0x8B, 0x05, 0x78, 0x56, 0x34, 0x12, 0xC3}),
                   "s2c fs absolute offset", "rt::fs_read32(0x12345678u)");

    const EmitResult rmw =
        emit_bytes(bytes_of({0x64, 0x01, 0x00, 0xC3}), facts, abi);
    require_no_manual(rmw, "s2c fs rmw add");
    check(rmw.definition.find("rt::fs_read32(eax)") != std::string::npos &&
              rmw.definition.find("rt::fs_write32(eax, (rt::fs_read32(eax) + "
                                  "eax));") != std::string::npos,
          "s2c fs rmw add: read then write");
    remember("s2c fs rmw add", rmw.definition);

    const EmitResult rmw_flag = emit_bytes(
        bytes_of({0x64, 0x01, 0x08, 0x74, 0x00, 0xC3}), facts, abi);
    require_no_manual(rmw_flag, "s2c fs rmw add flags");
    check(rmw_flag.definition.find(
              "std::uint32_t t0 = (rt::fs_read32(eax) + ecx);") !=
              std::string::npos,
          "s2c fs rmw add flags: read result materialized once");
    check(rmw_flag.definition.find("rt::fs_write32(eax, t0);") !=
              std::string::npos,
          "s2c fs rmw add flags: write uses the computed result");
    check(rmw_flag.definition.find("if (t0 == 0x00000000u) {") !=
              std::string::npos,
          "s2c fs rmw add flags: jz consumes the add flags");
    remember("s2c fs rmw add flags", rmw_flag.definition);

    for (const SegmentCase& seg : segments) {
        const std::string label = seg.name;
        const EmitResult lea = emit_bytes(
            bytes_of({seg.prefix, 0x8D, 0x44, 0x88, 0x10, 0xC3}), facts, abi);
        require_no_manual(lea, "s2c " + label + " lea ignores segment");
        check(lea.definition.find(
                  "eax = eax + (ecx * 0x00000004u) + 0x00000010u;") !=
                  std::string::npos,
              "s2c " + label + " lea ignores segment: offset only");
        check(lea.definition.find("rt::fs_") == std::string::npos &&
                  lea.definition.find("rt::gs_") == std::string::npos,
              "s2c " + label + " lea ignores segment: no segment helper call");
        remember("s2c " + label + " lea ignores segment", lea.definition);
    }

    const EmitResult esp = emit_bytes(
        bytes_of({0x64, 0x8B, 0x44, 0x24, 0x04, 0xC3}), facts, abi);
    check(has_spot_at(esp, 0x00401000u, Reason::EspRelative),
          "s2c fs esp-base segment memory stays manual");
    check(esp.definition.find("rt::fs_") == std::string::npos,
          "s2c fs esp-base segment memory: no helper call");
    remember("s2c fs esp-base manual", esp.definition);

    const EmitResult ebp = emit_bytes(
        bytes_of({0x64, 0x8B, 0x45, 0x08, 0xC3}), facts, abi);
    check(has_spot_at(ebp, 0x00401000u, Reason::FrameSlotUnknown),
          "s2c fs ebp-base segment memory stays manual");
    check(ebp.definition.find("rt::fs_") == std::string::npos,
          "s2c fs ebp-base segment memory: no helper call");
    remember("s2c fs ebp-base manual", ebp.definition);

    const EmitResult ebp_index = emit_bytes(
        bytes_of({0x64, 0x8B, 0x44, 0x68, 0x08, 0xC3}), facts, abi);
    check(has_spot_at(ebp_index, 0x00401000u, Reason::FrameIndexed),
          "s2c fs indexed ebp segment memory stays manual");
    check(ebp_index.definition.find("rt::fs_") == std::string::npos,
          "s2c fs indexed ebp segment memory: no helper call");
    remember("s2c fs indexed ebp manual", ebp_index.definition);

    const EmitResult seg_mov = emit_bytes(
        bytes_of({0x8C, 0xE0, 0xC3}), facts, abi);
    check(has_spot_at(seg_mov, 0x00401000u, Reason::FormUnsupported),
          "s2c segment-register mov ax, fs stays manual");
    check(seg_mov.definition.find("rt::fs_") == std::string::npos,
          "s2c segment-register mov ax, fs: no helper call");
    remember("s2c segment-register mov manual", seg_mov.definition);
}

// 32d) S2c indirect calls: default call-site inference, same-slot conflict,
// manual override, save-like pending, width/N limits, target kinds and the
// output record used for indirect_calls.tsv.
void guard_s2c_indirect_calls() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto ov = [](guest_ea ea, bool ecx, bool edx, bool eax, bool ebx,
                       bool esi, bool edi, u8 stack, const char* note) {
        IndirectOverride o;
        o.call_ea = ea;
        o.ecx = ecx;
        o.edx = edx;
        o.eax = eax;
        o.ebx = ebx;
        o.esi = esi;
        o.edi = edi;
        o.stack_args = stack;
        o.note = note;
        return o;
    };
    const auto expect_live = [&](const EmitResult& result,
                                 const std::string& label,
                                 const std::string& shape) {
        require_no_manual(result, label);
        check(has(result, shape), label + ": shape", shape.c_str());
        check(has(result, "rt::resolve_fn<"),
              label + ": resolve_fn emitted");
        remember(label, result.definition);
    };

    // 1) call r32 + stack arg + explicit same-block ECX/EDX writes.  EDX is
    // never guessed from a same-block write (cand_edx is disabled), so only
    // ECX and the pending stack argument remain in the inferred signature.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00, 0x00,
                      0x00, 0x8B, 0x03, 0x6A, 0x03, 0xFF, 0xD0, 0x83, 0xC4,
                      0x04, 0xC3}),
            frameless, abi);
        expect_live(
            r, "s2c indirect r32 stack ecx edx",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, "
            "std::uint32_t /*arg0*/)>(eax)(ecx, p0);");
        check(r.indirect.size() == 1 &&
                  r.indirect[0].status == IndirectStatus::AutoInferred &&
                  r.indirect[0].ecx && !r.indirect[0].edx &&
                  r.indirect[0].stack_args == 1 &&
                  r.indirect[0].target_kind == "reg" &&
                  !r.indirect[0].has_abs_target &&
                  r.indirect[0].note == "-",
              "s2c indirect r32: record signature/target kind");
    }

    // 2) call r32 target register is excluded from the argument list.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00, 0x8B, 0x13, 0xFF, 0xD2,
                      0xC3}),
            frameless, abi);
        expect_live(
            r, "s2c indirect target register excluded",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/)>("
            "edx)(ecx);");
        check(!has(r, "/*edx*/"),
              "s2c indirect target register excluded: edx is not an argument");
        check(r.indirect.size() == 1 && r.indirect[0].ecx &&
                  !r.indirect[0].edx,
              "s2c indirect target register excluded: record");
    }

    // 3) cdq/mul implicit EDX writes are not argument evidence.
    {
        const EmitResult cdq = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00, 0x99, 0xFF, 0x15, 0x78,
                      0x56, 0x34, 0x12, 0xC3}),
            frameless, abi);
        expect_live(
            cdq, "s2c indirect implicit cdq not an argument",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/)>("
            "rt::rd32(0x12345678u))(ecx);");
        check(!has(cdq, "/*edx*/"),
              "s2c indirect implicit cdq: edx is not an argument");
        check(cdq.indirect.size() == 1 &&
                  cdq.indirect[0].has_abs_target &&
                  cdq.indirect[0].target_ea == 0x12345678u &&
                  cdq.indirect[0].target_kind == "abs" &&
                  cdq.indirect[0].note.find("target_abs=0x12345678") !=
                      std::string::npos,
              "s2c indirect abs target record");
        const EmitResult mul = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00, 0xF7, 0xE1, 0xFF, 0x15,
                      0x78, 0x56, 0x34, 0x12, 0xC3}),
            frameless, abi);
        expect_live(
            mul, "s2c indirect implicit mul not an argument",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/)>("
            "rt::rd32(0x12345678u))(ecx);");
        check(!has(mul, "/*edx*/"),
              "s2c indirect implicit mul: edx is not an argument");
    }

    // 4) inherited call r32 target -> manual_ambiguous.
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xFF, 0xD0, 0xC3}), frameless, abi);
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect inherited target: no live call");
        check(has_spot_at(r, 0x00401000u, Reason::IndirectTargetAmbiguous),
              "s2c indirect inherited target: manual_ambiguous spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401000u, Reason::IndirectTargetAmbiguous);
        check(spot != nullptr && spot->action == "call_skipped",
              "s2c indirect inherited target: call_skipped");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].indirect &&
                  r.incompatible[0].reason == Reason::IndirectTargetAmbiguous,
              "s2c indirect inherited target: incompatible row");
        remember("s2c indirect inherited target", r.definition);
    }

    // 5) block-head/branch-target call -> manual_ambiguous.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xEB, 0x01, 0x90, 0xFF, 0x15, 0x78, 0x56, 0x34, 0x12,
                      0xC3}),
            frameless, abi);
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect block head: no live call");
        check(has_spot_at(r, 0x00401003u, Reason::IndirectSignatureAmbiguous),
              "s2c indirect block head: manual_ambiguous spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401003u, Reason::IndirectSignatureAmbiguous);
        check(spot != nullptr &&
                  spot->detail.find("block head/join") != std::string::npos,
              "s2c indirect block head: detail names the join");
        remember("s2c indirect block head", r.definition);
    }

    // 6) multi-predecessor pending disagreement with equal arity: the merge
    // pass gives the join a Phi slot, so the indirect call later in the join
    // block is auto-inferred from it instead of hitting pending loss.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x07, 0x68, 0x01, 0x00, 0x00, 0x00,
                      0xEB, 0x09, 0x68, 0x02, 0x00, 0x00, 0x00, 0x90, 0x90,
                      0x90, 0x90, 0x90, 0xFF, 0x15, 0x78, 0x56, 0x34, 0x12,
                      0x83, 0xC4, 0x04, 0xC3}),
            frameless, abi);
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(0x12345678u))(pj_00401014_0);"),
              "s2c indirect join merged: live call reads the Phi slot");
        check(find_spot(r, 0x00401015u, Reason::IndirectSignatureAmbiguous) ==
                  nullptr,
              "s2c indirect join merged: no manual_ambiguous spot");
        const IndirectCallRecord* rec = nullptr;
        for (const IndirectCallRecord& row : r.indirect) {
            if (row.call_ea == 0x00401015u) rec = &row;
        }
        check(rec != nullptr &&
                  rec->status == IndirectStatus::AutoInferred &&
                  rec->stack_args == 1 &&
                  rec->note.find("pending lost after join") == std::string::npos,
              "s2c indirect join merged: record is auto_inferred");
        remember("s2c indirect join merged", r.definition);
    }

    // 7) call(m_abs32): same slot conflict forces non-overridden sites
    // manual; an override is trusted and stays live.
    {
        const std::vector<guest_ea> conflict = {0x12345678u};
        const std::span<const guest_ea> conflict_span(conflict.data(),
                                                      conflict.size());
        const EmitResult plain = emit_bytes(
            bytes_of({0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3}), frameless,
            abi);
        expect_live(plain, "s2c indirect abs no conflict",
                    "eax = rt::resolve_fn<std::uint32_t()>("
                    "rt::rd32(0x12345678u))();");
        const EmitResult conflicted = emit_bytes(
            bytes_of({0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3}), frameless,
            abi, nullptr, false, true, std::span<const IndirectOverride>(),
            conflict_span);
        check(!has(conflicted, "rt::resolve_fn<"),
              "s2c indirect slot conflict: no live call");
        check(has_spot_at(conflicted, 0x00401000u,
                          Reason::IndirectSignatureAmbiguous),
              "s2c indirect slot conflict: manual_ambiguous spot");
        const ManualSpot* spot = find_spot(
            conflicted, 0x00401000u, Reason::IndirectSignatureAmbiguous);
        check(spot != nullptr &&
                  spot->detail.find("signature conflict at target slot "
                                    "0x12345678") != std::string::npos,
              "s2c indirect slot conflict: detail names the slot");
        check(conflicted.indirect.size() == 1 &&
                  conflicted.indirect[0].status ==
                      IndirectStatus::ManualAmbiguous &&
                  conflicted.indirect[0].note.find("signature conflict") !=
                      std::string::npos,
              "s2c indirect slot conflict: record status/note");
        remember("s2c indirect slot conflict", conflicted.definition);

        std::vector<IndirectOverride> overrides = {
            ov(0x00401000u, true, false, false, false, false, false, 0,
               "slot override"),
        };
        const EmitResult overridden = emit_bytes(
            bytes_of({0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3}), frameless,
            abi, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            conflict_span);
        expect_live(
            overridden, "s2c indirect slot conflict override",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/)>("
            "rt::rd32(0x12345678u))(ecx);");
        check(overridden.indirect.size() == 1 &&
                  overridden.indirect[0].status ==
                      IndirectStatus::AutoOverride &&
                  overridden.indirect[0].note.find("slot override") !=
                      std::string::npos,
              "s2c indirect slot conflict override: record");
    }

    // 8) override with EAX/EBX/ESI/EDI parameters and two stack args: arg0 is
    // the last push (p1), arg1 the earlier push (p0); the inherited EDX target
    // is trusted by the override.
    {
        std::vector<IndirectOverride> overrides = {
            ov(0x0040100Au, true, false, true, true, true, true, 2,
               "manual-vtable"),
        };
        const EmitResult r = emit_bytes(
            bytes_of({0x68, 0x01, 0x00, 0x00, 0x00, 0x68, 0x02, 0x00, 0x00,
                      0x00, 0xFF, 0xD2, 0xC3}),
            frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()));
        expect_live(
            r, "s2c indirect override live",
            "eax = rt::resolve_fn<std::uint32_t("
            "std::uint32_t /*ecx*/, std::uint32_t /*eax*/, "
            "std::uint32_t /*ebx*/, std::uint32_t /*esi*/, "
            "std::uint32_t /*edi*/, std::uint32_t /*arg0*/, "
            "std::uint32_t /*arg1*/)>(edx)(ecx, eax, ebx, esi, edi, p1, p0);");
        check(!has(r, "/*edx*/"),
              "s2c indirect override live: target EDX is not a parameter");
        check(r.indirect.size() == 1 &&
                  r.indirect[0].status == IndirectStatus::AutoOverride &&
                  r.indirect[0].stack_args == 2 && r.indirect[0].ecx &&
                  !r.indirect[0].edx && r.indirect[0].eax &&
                  r.indirect[0].ebx && r.indirect[0].esi &&
                  r.indirect[0].edi &&
                  r.indirect[0].note == "manual-vtable",
              "s2c indirect override live: record");
    }

    // 9) an override with stack_args < pending consumes only the top pushes;
    // the earlier pending push survives for the next call.
    {
        std::vector<IndirectOverride> overrides = {
            ov(0x0040100Cu, false, false, false, false, false, false, 1, ""),
        };
        const EmitResult r = emit_bytes(
            bytes_of({0x68, 0x01, 0x00, 0x00, 0x00, 0x68, 0x02, 0x00, 0x00,
                      0x00, 0x8B, 0x03, 0xFF, 0xD0, 0x8B, 0x03, 0xFF, 0xD0,
                      0x83, 0xC4, 0x04, 0xC3}),
            frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()));
        require_no_manual(r, "s2c indirect override keeps pending");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t("
                     "std::uint32_t /*arg0*/)>(eax)(p1);"),
              "s2c indirect override keeps pending: first call takes p1");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t("
                     "std::uint32_t /*arg0*/)>(eax)(p0);"),
              "s2c indirect override keeps pending: next call sees p0");
        check(r.indirect.size() == 2 &&
                  r.indirect[0].status == IndirectStatus::AutoOverride &&
                  r.indirect[1].status == IndirectStatus::AutoInferred &&
                  r.indirect[0].stack_args == 1 &&
                  r.indirect[1].stack_args == 1,
              "s2c indirect override keeps pending: records");
        remember("s2c indirect override keeps pending", r.definition);
    }

    // 10) save-like pending (saved EBX/ESI/EDI pushed before any explicit
    // write, with a matching pop) is not counted as a stack argument; an
    // explicit write beforehand clears save-like status.
    {
        const struct {
            unsigned push_op;
            unsigned pop_op;
            const char* reg;
            unsigned mov_op;
        } saves[] = {
            {0x53u, 0x5Bu, "ebx", 0xBBu},
            {0x56u, 0x5Eu, "esi", 0xBEu},
            {0x57u, 0x5Fu, "edi", 0xBFu},
        };
        for (const auto& save : saves) {
            const std::string label =
                std::string("s2c indirect save-like ") + save.reg;
            const EmitResult r = emit_bytes(
                bytes_of({save.push_op, 0xFF, 0x15, 0x78, 0x56, 0x34, 0x12,
                          save.pop_op, 0xC3}),
                frameless, abi);
            check(has(r, "rt::resolve_fn<"),
                  label + ": live call");
            check(!has_spot_at(r, 0x00401001u,
                               Reason::IndirectSignatureAmbiguous),
                  label + ": no manual_ambiguous spot");
            check(r.indirect.size() == 1 && r.indirect[0].stack_args == 0,
                  label + ": stack_args == 0");
            remember(label, r.definition);

            const EmitResult written = emit_bytes(
                bytes_of({save.mov_op, 0x01, 0x00, 0x00, 0x00, save.push_op,
                          0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0x83, 0xC4,
                          0x04, 0xC3}),
                frameless, abi);
            require_no_manual(written, label + " written");
            check(has(written, "/*arg0*/"),
                  label + " written: explicit write turns the push into an arg");
            remember(label + " written", written.definition);
        }
    }

    // 11) push width must be 32 bits.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x6A, 0x01, 0xFF, 0x15, 0x78, 0x56, 0x34, 0x12,
                      0xC3}),
            frameless, abi);
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect push width: no live call");
        check(has_spot_at(r, 0x00401003u,
                          Reason::IndirectSignatureUnsupported),
              "s2c indirect push width: manual_unsupported spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401003u, Reason::IndirectSignatureUnsupported);
        check(spot != nullptr &&
                  spot->detail.find("width 16") != std::string::npos,
              "s2c indirect push width: detail names the 16-bit push");
        remember("s2c indirect push width", r.definition);
    }

    // 12) Save-like pending push window isolation:
    // a) push esi (save-like) + push 1 + call eax + pop esi + ret:
    //    indirect call uses only the top 1-arg window and does not emit
    //    IndirectSignatureAmbiguous; pop esi pairs with the preserved save-like
    //    slot and does not emit PopWithoutPush.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x56, 0x6A, 0x01, 0xFF, 0xD0, 0x5E, 0xC3}),
            frameless, abi);
        check(!has_spot(r, Reason::IndirectSignatureAmbiguous),
              "save-like window indirect: no IndirectSignatureAmbiguous");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save-like window indirect: no PopWithoutPush");
        check(r.indirect.size() == 1 && r.indirect[0].stack_args == 1,
              "save-like window indirect: stack_args == 1");
        remember("save-like window indirect", r.definition);
    }

    // b) push edi (save-like) + push 2 + direct cdecl call (1 arg) + add esp,4
    //    + pop edi + ret: save-like slot survives the call and pop edi pairs.
    {
        constexpr guest_ea kCalleeEa = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.cleanup = abi::CleanupOwner::Caller;
        callee.ret_imm_bytes = 0;
        callee.ret_imm_unique = true;
        callee.stack_offsets = {0};
        EmitAbiEntry abi_entry;
        abi_entry.ea = kCalleeEa;
        abi_entry.abi = &callee;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(&abi_entry, 1);
        std::vector<u8> code = bytes_of(
            {0x57, 0x6A, 0x02, 0xE8, 0xF8, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04,
             0x5F, 0xC3});
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        check(has(r, "guest_fn_00401100("),
              "save-like window direct cdecl: live call");
        check(!has_spot(r, Reason::PopWithoutPush),
              "save-like window direct cdecl: no PopWithoutPush");
        remember("save-like window direct cdecl", r.definition);
    }

    // c) Dual-use negative: push ebx (save-like) + push 3 + direct cdecl call
    //    declaring 3 args (exceeds both non_save=1 and pending=2) stays gated.
    {
        constexpr guest_ea kCalleeEa = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.cleanup = abi::CleanupOwner::Caller;
        callee.ret_imm_bytes = 0;
        callee.ret_imm_unique = true;
        callee.stack_offsets = {0, 4, 8};
        EmitAbiEntry abi_entry;
        abi_entry.ea = kCalleeEa;
        abi_entry.abi = &callee;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(&abi_entry, 1);
        std::vector<u8> code = bytes_of(
            {0x53, 0x6A, 0x03, 0xE8, 0xF8, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x08,
             0x5B, 0xC3});
        const EmitResult r = emit_bytes(code, frameless, abi, &index);
        check(!has(r, "guest_fn_00401100("),
              "save-like window dual-use negative: call stays gated");
        check(has_spot(r, Reason::CallArgsMismatch),
              "save-like window dual-use negative: CallArgsMismatch");
        remember("save-like window dual-use negative", r.definition);
    }

    // 12) more than 16 pending stack args.
    {
        std::vector<u8> bytes;
        for (unsigned i = 0; i < 17; ++i) {
            bytes.push_back(0x6A);
            bytes.push_back(static_cast<u8>(i + 1));
        }
        const auto tail = bytes_of({0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3});
        bytes.insert(bytes.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(bytes, frameless, abi);
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect >16 stack args: no live call");
        check(has_spot_at(r, 0x00401022u,
                          Reason::IndirectSignatureUnsupported),
              "s2c indirect >16 stack args: manual_unsupported spot");
        const ManualSpot* spot =
            find_spot(r, 0x00401022u, Reason::IndirectSignatureUnsupported);
        check(spot != nullptr && spot->detail.find("> 16") != std::string::npos,
              "s2c indirect >16 stack args: detail names the cap");
        check(r.indirect.size() == 1 && r.indirect[0].stack_args == 17 &&
                  r.indirect[0].status ==
                      IndirectStatus::ManualUnsupported,
              "s2c indirect >16 stack args: record");
        remember("s2c indirect >16 stack args", r.definition);
    }

    // 13) invalid overrides are reported to the driver (fail-closed).
    {
        std::vector<IndirectOverride> too_many = {
            ov(0x00401000u, false, false, false, false, false, false, 1, ""),
        };
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xD0, 0xC3}), frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(too_many.data(),
                                              too_many.size()));
        check(r.override_errors.size() == 1 &&
                  r.override_errors[0].find("exceeds pending") !=
                      std::string::npos,
              "s2c indirect override error: stack_args exceeds pending");
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect override error: no live call");
        check(has_spot_at(r, 0x00401000u,
                          Reason::IndirectSignatureUnsupported),
              "s2c indirect override error: manual_unsupported spot");
        remember("s2c indirect override error", r.definition);
    }
    {
        std::vector<IndirectOverride> unsupported = {
            ov(0x00401000u, true, false, false, false, false, false, 0, ""),
        };
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x54, 0x24, 0x04, 0xC3}), frameless, abi, nullptr,
            false, true,
            std::span<const IndirectOverride>(unsupported.data(),
                                              unsupported.size()));
        check(r.override_errors.size() == 1 &&
                  r.override_errors[0].find("target unsupported") !=
                      std::string::npos,
              "s2c indirect override error: unsupported target");
        check(!has(r, "rt::resolve_fn<"),
              "s2c indirect override error target: no live call");
        check(has_spot_at(r, 0x00401000u, Reason::IndirectTargetUnsupported),
              "s2c indirect override error target: manual_unsupported spot");
        remember("s2c indirect override error target", r.definition);
    }

    // 14) target kinds: general memory and frame stack-arg memory; an
    // undecodable frame target is unsupported.
    {
        const EmitResult mem = emit_bytes(
            bytes_of({0xFF, 0x50, 0x04, 0xC3}), frameless, abi);
        expect_live(mem, "s2c indirect target mem",
                    "eax = rt::resolve_fn<std::uint32_t()>("
                    "rt::rd32(eax + 0x00000004u))();");
        check(mem.indirect.size() == 1 &&
                  mem.indirect[0].target_kind == "mem" &&
                  !mem.indirect[0].has_abs_target,
              "s2c indirect target mem: record");

        BodyAbiResolution stack_abi = make_abi();
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        stack_abi.stack_offsets = {0};
        stack_abi.stack_params = {arg0};
        const EmitResult ebp = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0xFF, 0x55, 0x08, 0xC9, 0xC3}),
            make_facts(BodyFrameKind::StandardEbp), stack_abi);
        expect_live(ebp, "s2c indirect target ebp",
                    "eax = rt::resolve_fn<std::uint32_t()>(arg0)();");
        check(ebp.indirect.size() == 1 &&
                  ebp.indirect[0].target_kind == "ebp",
              "s2c indirect target ebp: record");

        const EmitResult ebp_unknown =
            emit_bytes(bytes_of({0xFF, 0x55, 0x08, 0xC3}), frameless, abi);
        check(!has(ebp_unknown, "rt::resolve_fn<"),
              "s2c indirect target ebp unknown: no live call");
        check(has_spot_at(ebp_unknown, 0x00401000u,
                          Reason::IndirectTargetUnsupported),
              "s2c indirect target ebp unknown: manual_unsupported spot");
        remember("s2c indirect target ebp unknown", ebp_unknown.definition);
    }

    // 15) ECX/EDX declared as entry parameters by the outer function ABI
    // are defined indirect-call arguments even without a local write; a
    // same-block explicit write still supplies ECX.
    {
        BodyAbiResolution ecx_edx = make_abi();
        ecx_edx.ecx = true;
        ecx_edx.edx = true;
        const EmitResult inherited = emit_bytes(
            bytes_of({0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3}), frameless,
            ecx_edx);
        expect_live(
            inherited, "s2c indirect entry inherit",
            "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, "
            "std::uint32_t /*edx*/)>(rt::rd32(0x12345678u))(ecx, edx);");
        check(inherited.indirect.size() == 1 &&
                  inherited.indirect[0].ecx && inherited.indirect[0].edx &&
                  inherited.indirect[0].status ==
                      IndirectStatus::AutoInferred,
              "s2c indirect entry inherit: ecx and edx in signature record");
        check(inherited.definition.find("inherited from entry") ==
                  std::string::npos,
              "s2c indirect entry inherit: no inherited ambiguity detail");
        remember("s2c indirect entry inherit", inherited.definition);

        BodyAbiResolution ecx_only = make_abi();
        ecx_only.ecx = true;
        const EmitResult written = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00, 0xFF, 0x15, 0x78, 0x56,
                      0x34, 0x12, 0xC3}),
            frameless, ecx_only);
        expect_live(written, "s2c indirect entry written",
                    "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                    "/*ecx*/)>(rt::rd32(0x12345678u))(ecx);");
    }
}

// 32e) S2c review fix round: join pending-loss taint propagates to successor
// blocks until a structural stack reset; cross-block override retains the
// pending pushes it does not consume; and the driver-side TSV/conflict
// helpers keep their strict contract.
void guard_s2c_indirect_fix_round() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };

    // 1) join at 0x401010; the fallthrough block 0x401014 has the indirect
    // call at 0x401016. The equal-arity join merges to a Phi slot, so pending
    // loss is gone and the call is auto_inferred with one stack arg.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x07, 0x68, 0x01, 0x00, 0x00, 0x00,
                      0xEB, 0x05, 0x68, 0x02, 0x00, 0x00, 0x00, 0x85, 0xC0,
                      0x74, 0x0B, 0x90, 0x90, 0xFF, 0x15, 0x78, 0x56, 0x34,
                      0x12, 0x83, 0xC4, 0x04, 0xC3}),
            frameless, abi);
        require_no_manual(r, "s2c merge join successor");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(0x12345678u))(pj_00401010_0);"),
              "s2c merge join successor: live call reads the Phi slot");
        check(find_spot(r, 0x00401016u, Reason::IndirectSignatureAmbiguous) ==
                  nullptr,
              "s2c merge join successor: no manual_ambiguous spot");
        bool found = false;
        for (const IndirectCallRecord& rec : r.indirect) {
            if (rec.call_ea != 0x00401016u) continue;
            found = true;
            check(rec.status == IndirectStatus::AutoInferred &&
                      rec.stack_args == 1 &&
                      rec.note.find("pending lost after join") ==
                          std::string::npos,
                  "s2c merge join successor: record is auto_inferred");
        }
        check(found, "s2c merge join successor: record present");
        remember("s2c merge join successor", r.definition);
    }

    // 2) same join, but the join block first performs a structural stack
    // update (add esp,4), then pushes one file argument and makes the indirect
    // call at 0x401018. The plain positive `add esp` consumes exactly the one
    // merged Phi slot silently (no PushCrossBlock spots), while the call after
    // it still recovers auto_inferred from the fresh push.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x07, 0x68, 0x01, 0x00, 0x00, 0x00,
                      0xEB, 0x05, 0x68, 0x02, 0x00, 0x00, 0x00, 0x83, 0xC4,
                      0x04, 0x68, 0x03, 0x00, 0x00, 0x00, 0xFF, 0x15, 0x78,
                      0x56, 0x34, 0x12, 0x83, 0xC4, 0x04, 0xC3}),
            frameless, abi);
        check(has(r,
                  "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                  "/*arg0*/)>(rt::rd32(0x12345678u))(p2);"),
              "s2c fix join reset recovers auto: live call shape");
        bool found = false;
        for (const IndirectCallRecord& rec : r.indirect) {
            if (rec.call_ea != 0x00401018u) continue;
            found = true;
            check(rec.status == IndirectStatus::AutoInferred,
                  "s2c fix join reset recovers auto: status auto_inferred");
            check(rec.stack_args == 1,
                  "s2c fix join reset recovers auto: stack_args 1");
            check(rec.note.find("pending lost") == std::string::npos,
                  "s2c fix join reset recovers auto: no lost note");
        }
        check(found, "s2c fix join reset recovers auto: record present");
        check(find_spot(r, 0x00401018u, Reason::IndirectSignatureAmbiguous) ==
                  nullptr,
              "s2c fix join reset recovers auto: call not manual");
        check(!has_spot_at(r, 0x00401004u, Reason::PushCrossBlock) &&
                  !has_spot_at(r, 0x0040100Bu, Reason::PushCrossBlock),
              "s2c fix join reset recovers auto: Phi slot popped without spots");
        require_no_manual(r, "s2c fix join reset recovers auto");
        remember("s2c fix join reset recovers auto", r.definition);
    }

    // 3) cross-block override: 0x40100C consumes only p1; the successor block
    // at 0x401010 still sees p0 and infers stack_args=1. This exercises the
    // simulate_pending override branch across a CFG edge.
    {
        std::vector<IndirectOverride> overrides;
        IndirectOverride o;
        o.call_ea = 0x0040100Cu;
        o.stack_args = 1;
        o.note = "cross-block";
        overrides.push_back(o);
        const EmitResult r = emit_bytes(
            bytes_of({0x68, 0x02, 0x00, 0x00, 0x00, 0x68, 0x01, 0x00, 0x00,
                      0x00, 0x8B, 0x03, 0xFF, 0xD0, 0xEB, 0x00, 0x8B, 0x03,
                      0xFF, 0xD0, 0x83, 0xC4, 0x04, 0xC3}),
            frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()));
        require_no_manual(r, "s2c fix cross-block override keeps pending");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(eax)(p1);"),
              "s2c fix cross-block override keeps pending: override takes p1");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(eax)(p0);"),
              "s2c fix cross-block override keeps pending: next block sees p0");
        bool first = false;
        bool second = false;
        for (const IndirectCallRecord& rec : r.indirect) {
            if (rec.call_ea == 0x0040100Cu) {
                first = true;
                check(rec.status == IndirectStatus::AutoOverride &&
                          rec.stack_args == 1,
                      "s2c fix cross-block override: override record");
            } else if (rec.call_ea == 0x00401012u) {
                second = true;
                check(rec.status == IndirectStatus::AutoInferred &&
                          rec.stack_args == 1,
                      "s2c fix cross-block override: successor record");
            }
        }
        check(first && second,
              "s2c fix cross-block override: both records present");
        remember("s2c fix cross-block override keeps pending", r.definition);
    }

    // 4) defensive sorting of indirect_conflict_slots in run(): callers pass
    // descending slots, the emitter still finds the target slot.
    {
        const std::vector<guest_ea> unsorted = {0x20000000u, 0x10000000u};
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x15, 0x00, 0x00, 0x00, 0x10, 0xC3}), frameless,
            abi, nullptr, false, true, std::span<const IndirectOverride>(),
            std::span<const guest_ea>(unsorted.data(), unsorted.size()));
        check(!has(r, "rt::resolve_fn<"),
              "s2c fix conflict slots sorted: no live call");
        check(has_spot_at(r, 0x00401000u, Reason::IndirectSignatureAmbiguous),
              "s2c fix conflict slots sorted: manual spot");
        const ManualSpot* spot = find_spot(
            r, 0x00401000u, Reason::IndirectSignatureAmbiguous);
        check(spot != nullptr &&
                  spot->detail.find("signature conflict at target slot "
                                    "0x10000000") != std::string::npos,
              "s2c fix conflict slots sorted: detail names the slot");
        remember("s2c fix conflict slots sorted", r.definition);
    }
}

// 32f) S2c P2-1: lost taint propagation must reach a fixed point for any CFG.
// A reverse-index chain of 70 blocks needs >64 sweeps in an index-ordered
// fixed-point loop: the join sits at the highest block index and the taint
// walks down the chain to (and through 70 blocks). The far call must still be
// manual while an unrelated entry-block call stays auto (it is not a successor
// of the join). Forward long chains and loops keep their normal behaviour.
void guard_s2c_lost_convergence() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto record_at = [](const EmitResult& result, guest_ea ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect) {
            if (rec.call_ea == ea) return &rec;
        }
        return nullptr;
    };
    const auto emit_into = [](std::vector<u8>& code,
                              std::initializer_list<unsigned> values) {
        for (const unsigned value : values) {
            code.push_back(static_cast<u8>(value));
        }
    };
    const auto emit_jmp32 = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        emit_into(code, {0xE9, rel & 0xFF, (rel >> 8) & 0xFF,
                         (rel >> 16) & 0xFF, (rel >> 24) & 0xFF});
    };
    constexpr std::size_t kChainBlocks = 70;

    // 1) Reverse-index chain: entry (with an unrelated auto indirect call) ->
    // two push predecessors -> join at the highest address -> 70 preserving
    // jmp blocks descending to the indirect call at the lowest chain address.
    {
        const guest_ea chain_base =
            kEntry + 6 + 2 + 2 + 5 + 5 + 5 + 5;  // entry call/test/jz/pushes
        const guest_ea join = chain_base + 7 + 2 * (kChainBlocks - 1);
        const guest_ea chain_last = join - 2;
        std::vector<u8> code;
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12});  // entry call
        emit_into(code, {0x85, 0xC0});                          // test eax,eax
        emit_into(code, {0x74, 0x0A});                          // jz P2
        emit_into(code, {0x68, 0x01, 0x00, 0x00, 0x00});        // push 1
        emit_jmp32(code, join);
        emit_into(code, {0x68, 0x02, 0x00, 0x00, 0x00});        // push 2
        emit_jmp32(code, join);
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0xC3});
        emit_into(code, {0xEB, 0xF7});  // chain block 1 -> chain block 0
        for (std::size_t i = 2; i < kChainBlocks; ++i) {
            emit_into(code, {0xEB, 0xFC});  // -> previous (lower) block
        }
        emit_jmp32(code, chain_last);  // join -> highest chain block
        check(kEntry + static_cast<guest_ea>(code.size()) == join + 5,
              "s2c fix lost reverse chain: layout");
        const EmitResult r = emit_bytes(code, frameless, abi);
        const IndirectCallRecord* entry = record_at(r, kEntry);
        check(entry != nullptr &&
                  entry->status == IndirectStatus::AutoInferred &&
                  entry->stack_args == 0 &&
                  entry->note.find("pending lost") == std::string::npos,
              "s2c fix lost reverse chain: entry call stays auto");
        const IndirectCallRecord* far = record_at(r, chain_base);
        check(far != nullptr &&
                  far->status == IndirectStatus::ManualAmbiguous &&
                  far->note.find("call at block head/join") !=
                      std::string::npos &&
                  far->note.find("pending lost after join") ==
                      std::string::npos,
              "s2c merge lost reverse chain: far call stays block-head manual");
        const ManualSpot* spot =
            find_spot(r, chain_base, Reason::IndirectSignatureAmbiguous);
        check(spot != nullptr &&
                  spot->detail.find("call at block head/join") !=
                      std::string::npos &&
                  spot->detail.find("pending lost after join") ==
                      std::string::npos,
              "s2c merge lost reverse chain: detail no longer names loss");
        remember("s2c fix lost reverse chain", r.definition);
    }

    // 2) Forward long chain: join at the lowest blocks, the taint walks up 70
    // preserving blocks in index order; the far block still sees the loss,
    // then a structural reset + push recovers auto_inferred.
    {
        const guest_ea join = kEntry + 2 + 2 + 5 + 5 + 5 + 5;  // 0x401018
        const guest_ea far = join + 2 * kChainBlocks;
        std::vector<u8> code;
        emit_into(code, {0x85, 0xC0});                    // test
        emit_into(code, {0x74, 0x0A});                    // jz P2
        emit_into(code, {0x68, 0x01, 0x00, 0x00, 0x00});  // push 1
        emit_jmp32(code, join);                           // jmp join
        emit_into(code, {0x68, 0x02, 0x00, 0x00, 0x00});  // push 2
        emit_jmp32(code, join);                           // jmp join
        emit_into(code, {0xEB, 0x00});                    // join -> chain 0
        for (std::size_t i = 1; i < kChainBlocks; ++i) {
            emit_into(code, {0xEB, 0x00});                // -> next block
        }
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12});  // lost call
        emit_into(code, {0x83, 0xC4, 0x04});                    // add esp,4
        emit_into(code, {0x68, 0x03, 0x00, 0x00, 0x00});        // push 3
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12});  // call
        emit_into(code, {0x83, 0xC4, 0x04});                    // add esp,4
        emit_into(code, {0xC3});                                // ret
        check(kEntry + static_cast<guest_ea>(code.size()) == far + 24,
              "s2c fix lost forward long chain: layout");
        const EmitResult r = emit_bytes(code, frameless, abi);
        const IndirectCallRecord* lost = record_at(r, far);
        check(lost != nullptr &&
                  lost->status == IndirectStatus::ManualAmbiguous &&
                  lost->note.find("call at block head/join") !=
                      std::string::npos &&
                  lost->note.find("pending lost after join") ==
                      std::string::npos,
              "s2c merge lost forward long chain: far call stays block-head manual");
        const IndirectCallRecord* recovered = record_at(r, far + 14);
        check(recovered != nullptr &&
                  recovered->status == IndirectStatus::AutoInferred &&
                  recovered->stack_args == 1 &&
                  recovered->note.find("pending lost") == std::string::npos,
              "s2c fix lost forward long chain: reset recovers auto");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(0x12345678u))(p2);"),
              "s2c fix lost forward long chain: recovered call shape");
        remember("s2c fix lost forward long chain", r.definition);
    }

    // 3) Loop/backedge: join header with a lost call, a structural reset, then
    // a deterministic call; the jnz backedge must not re-taint it.
    {
        const guest_ea loop = kEntry + 19;  // 0x401013
        std::vector<u8> code;
        emit_into(code, {0x85, 0xC0});                    // test
        emit_into(code, {0x74, 0x0A});                    // jz P2
        emit_into(code, {0x68, 0x01, 0x00, 0x00, 0x00});  // push 1
        emit_jmp32(code, loop);
        emit_into(code, {0x68, 0x02, 0x00, 0x00, 0x00});  // push 2
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12});  // lost call
        emit_into(code, {0x83, 0xC4, 0x04});                    // add esp,4
        emit_into(code, {0x68, 0x03, 0x00, 0x00, 0x00});        // push 3
        emit_into(code, {0xFF, 0x15, 0x78, 0x56, 0x34, 0x12});  // call
        emit_into(code, {0x83, 0xC4, 0x04});                    // add esp,4
        emit_into(code, {0x75, 0xE7});                          // jnz loop
        emit_into(code, {0xC3});                                // ret
        check(kEntry + static_cast<guest_ea>(code.size()) == loop + 26,
              "s2c fix lost loop: layout");
        const EmitResult r = emit_bytes(code, frameless, abi);
        const IndirectCallRecord* lost = record_at(r, loop);
        check(lost != nullptr &&
                  lost->status == IndirectStatus::ManualAmbiguous &&
                  lost->note.find("pending lost after join") !=
                      std::string::npos,
              "s2c fix lost loop: header call is manual");
        const IndirectCallRecord* recovered = record_at(r, loop + 14);
        check(recovered != nullptr &&
                  recovered->status == IndirectStatus::AutoInferred &&
                  recovered->stack_args == 1 &&
                  recovered->note.find("pending lost") == std::string::npos,
              "s2c fix lost loop: reset recovers auto");
        remember("s2c fix lost loop", r.definition);
    }
}

// S2c-r2: target-priority emitter contract (synthetic bytes only).
void guard_s2c_r2_target_priority() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto record_at = [](const EmitResult& result, guest_ea ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect) {
            if (rec.call_ea == ea) return &rec;
        }
        return nullptr;
    };
    const auto has_note = [](const IndirectCallRecord* rec,
                             const char* text) {
        return rec != nullptr && rec->note.find(text) != std::string::npos;
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto push_imm8 = [](std::vector<u8>& code, unsigned value) {
        code.push_back(0x6A);
        code.push_back(static_cast<u8>(value));
    };
    const auto push_reg = [](std::vector<u8>& code, u8 reg) {
        code.push_back(static_cast<u8>(0x50 + reg));
    };
    const auto call_abs = [&](std::vector<u8>& code, u32 slot) {
        code.push_back(0xFF);
        code.push_back(0x15);
        append32(code, slot);
    };
    const auto call_reg = [](std::vector<u8>& code, u8 reg) {
        code.push_back(0xFF);
        code.push_back(static_cast<u8>(0xD0 + reg));
    };
    const auto mov_reg_abs = [&](std::vector<u8>& code, u8 reg, u32 slot) {
        code.push_back(0x8B);
        code.push_back(static_cast<u8>(0x05 | (reg << 3)));
        append32(code, slot);
    };
    const auto mov_reg_imm = [&](std::vector<u8>& code, u8 reg, u32 value) {
        code.push_back(static_cast<u8>(0xB8 + reg));
        append32(code, value);
    };
    const auto mov_reg_reg = [](std::vector<u8>& code, u8 dst, u8 src) {
        code.push_back(0x89);
        code.push_back(static_cast<u8>(0xC0 | (src << 3) | dst));
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        append32(code, rel);
    };
    const auto make_override = [](guest_ea ea, u8 stack, const char* note) {
        IndirectOverride ov;
        ov.call_ea = ea;
        ov.stack_args = stack;
        ov.note = note;
        return ov;
    };

    // 1) IAT m_abs32 target with a stdcall contract.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500010u, "KERNEL32.dll",
                                          "LeaveCriticalSection",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        std::vector<u8> code;
        push_imm8(code, 1);
        call_abs(code, 0x00500010u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c r2 IAT abs");
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->abi_source == TargetAbiSource::ImportContract &&
                  rec->resolved_ea == 0x00500010u && !rec->ecx && !rec->edx &&
                  rec->stack_args == 1,
              "s2c r2 IAT abs: record target/resolved_ea/signature");
        check(has_note(rec, "src=target; target=import "
                            "KERNEL32.dll!LeaveCriticalSection; "
                            "abi=import_contract"),
              "s2c r2 IAT abs: note prefix");
        check(has_note(rec, "target_abs=0x00500010"),
              "s2c r2 IAT abs: note keeps target_abs");
        check(r.definition.find(
                  "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                  "/*arg0*/)>(rt::rd32(0x00500010u))(p0);") !=
                  std::string::npos,
              "s2c r2 IAT abs: no ecx/edx in call type");
        remember("s2c r2 IAT abs", r.definition);
    }

    // 2) IAT r32 same-block and cross-block/predecessor merge.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500020u, "KERNEL32.dll", "FnA",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500020u);
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c r2 IAT r32");
        const IndirectCallRecord* rec = record_at(r, kEntry + 6);
        check(rec != nullptr && rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred &&
                  rec->target_kind == "reg",
              "s2c r2 IAT r32: same-block target");
        check(has_note(rec, "target_slot=0x00500020"),
              "s2c r2 IAT r32: target slot detail");
        remember("s2c r2 IAT r32", r.definition);
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500030u, "KERNEL32.dll", "FnB",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        code.push_back(0x85);
        code.push_back(0xC0);  // test eax,eax
        code.push_back(0x74);
        code.push_back(0x08);  // jz L2 (ea kEntry+12)
        mov_reg_abs(code, 3, 0x00500030u);
        code.push_back(0xEB);
        code.push_back(0x06);  // jmp L3 (ea kEntry+18)
        mov_reg_abs(code, 3, 0x00500030u);
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c r2 predecessor same");
        const IndirectCallRecord* rec = record_at(r, kEntry + 18);
        check(rec != nullptr && rec->target_resolution == TargetResolution::Import,
              "s2c r2 predecessor same: resolves to Import");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500030u, "KERNEL32.dll", "FnB",
                                          ImportContractState::Usable, 0));
        t.imports.push_back(make_contract(0x00500040u, "KERNEL32.dll", "FnC",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        code.push_back(0x85);
        code.push_back(0xC0);
        code.push_back(0x74);
        code.push_back(0x08);
        mov_reg_abs(code, 3, 0x00500030u);
        code.push_back(0xEB);
        code.push_back(0x06);
        mov_reg_abs(code, 3, 0x00500040u);
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 18);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::MultipleCandidates &&
                  rec->status == IndirectStatus::ManualAmbiguous &&
                  rec->reason == Reason::IndirectTargetAmbiguous,
              "s2c r2 predecessor different: MultipleCandidates manual");
        check(has_note(rec, "src=target; target=multi; abi=unavailable"),
              "s2c r2 predecessor different: note multi");
        check(r.definition.find("rt::resolve_fn<") == std::string::npos,
              "s2c r2 predecessor different: no fallback call");
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(kEntry + 18, 0, "multi override"));
        const EmitResult overridden = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        const IndirectCallRecord* fixed = record_at(overridden, kEntry + 18);
        check(fixed != nullptr &&
                  fixed->status == IndirectStatus::AutoOverride &&
                  has_note(fixed, "src=override; target=multi; abi=override"),
              "s2c r2 predecessor different: override wins");
        remember("s2c r2 predecessor different", r.definition);
    }

    // 3) Loop fixed point: same value, concrete disagreement, Unknown merge.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500050u, "KERNEL32.dll", "FnL",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500050u);
        code.push_back(0x85);
        code.push_back(0xC0);
        code.push_back(0x75);
        code.push_back(0xFC);  // jnz back to the test (ea kEntry+6)
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 10);
        check(rec != nullptr && rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred,
              "s2c r2 loop same value: converges to Import");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500050u, "KERNEL32.dll", "FnL",
                                          ImportContractState::Usable, 0));
        t.imports.push_back(make_contract(0x00500060u, "KERNEL32.dll", "FnM",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500050u);
        call_reg(code, 3);  // 0x401006
        code.push_back(0x85);
        code.push_back(0xC0);
        code.push_back(0x74);
        code.push_back(0x08);
        mov_reg_abs(code, 3, 0x00500060u);
        code.push_back(0xEB);
        code.push_back(0xF2);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 6);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::MultipleCandidates &&
                  rec->status == IndirectStatus::ManualAmbiguous,
              "s2c r2 loop disagreement: Multi manual");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500050u, "KERNEL32.dll", "FnL",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500050u);
        call_reg(code, 3);  // 0x401006
        code.push_back(0x85);
        code.push_back(0xC0);
        code.push_back(0x74);
        code.push_back(0x04);
        mov_reg_reg(code, 3, 0);  // mov ebx,eax (eax is entry-Unknown)
        code.push_back(0xEB);
        code.push_back(0xF6);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 6);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved &&
                  has_note(rec, "src=infer; target=unresolved; abi=infer"),
              "s2c r2 loop unknown: Unresolved fallback");
    }

    // 4) PE initial value resolves to a group function; target ABI gate and
    // required-register inheritance.
    {
        BodyAbiResolution callee = make_abi();
        callee.ecx = true;
        callee.stack_offsets = {0};
        BodyStackArg arg;
        arg.stack_off = 0;
        arg.width_bits = 32;
        callee.stack_params = {arg};
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600000u, 0x00402000u});
        t.abis.push_back(EmitAbiEntry{0x00402000u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        mov_reg_imm(code, 1, 1);  // mov ecx,1
        push_imm8(code, 1);
        call_abs(code, 0x00600000u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c r2 group auto");
        const IndirectCallRecord* rec = record_at(r, kEntry + 7);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::GroupFunction &&
                  rec->abi_source == TargetAbiSource::GroupAbi &&
                  rec->status == IndirectStatus::AutoInferred && rec->ecx &&
                  rec->stack_args == 1,
              "s2c r2 group auto: target ABI signature");
        check(has_note(rec, "src=target; target=func 0x00402000; "
                            "abi=group_abi"),
              "s2c r2 group auto: note");
        remember("s2c r2 group auto", r.definition);

        std::vector<u8> missing;
        push_imm8(missing, 1);
        call_abs(missing, 0x00600000u);
        missing.push_back(0xC3);
        const EmitResult mr = emit_bytes(missing, frameless, caller, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* mrec = record_at(mr, kEntry + 2);
        check(mrec != nullptr &&
                  mrec->status == IndirectStatus::ManualUnsupported &&
                  mrec->reason == Reason::IndirectTargetArgsMismatch &&
                  mrec->target_resolution == TargetResolution::GroupFunction &&
                  mrec->ecx && mrec->stack_args == 1,
              "s2c r2 group missing ecx: args mismatch");
        check(has_note(mrec, "target requires ecx (unavailable)"),
              "s2c r2 group missing ecx: detail");

        BodyAbiResolution inherited = caller;
        inherited.ecx = true;
        const EmitResult ir = emit_bytes(missing, frameless, inherited, &index,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* irec = record_at(ir, kEntry + 2);
        check(irec != nullptr &&
                  irec->status == IndirectStatus::AutoInferred && irec->ecx,
              "s2c r2 group ecx entry inheritance: auto");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.width_unconfirmed = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600010u, 0x00402010u});
        t.abis.push_back(EmitAbiEntry{0x00402010u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600010u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualUnsupported &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "abi=unavailable") &&
                  has_note(rec, "width_unconfirmed"),
              "s2c r2 group ABI unavailable: width_unconfirmed");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.unknown_reasons = "control_flow_unknown";
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600018u, 0x00402018u});
        t.abis.push_back(EmitAbiEntry{0x00402018u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600018u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "unknown_reasons=control_flow_unknown"),
              "s2c r2 group ABI unavailable: unknown_reasons");
    }

    // 5) Stack count / pending loss / push width consistency.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500070u, "KERNEL32.dll", "FnS",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        std::vector<u8> none;
        call_abs(none, 0x00500070u);
        none.push_back(0xC3);
        const EmitResult r0 = emit_bytes(none, frameless, caller, nullptr,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* rec0 = record_at(r0, kEntry);
        check(rec0 != nullptr &&
                  rec0->reason == Reason::IndirectTargetArgsMismatch &&
                  rec0->stack_args == 1 &&
                  has_note(rec0, "target stack slots=1 pending=0"),
              "s2c r2 stack mismatch zero: detail");

        std::vector<u8> two;
        push_imm8(two, 1);
        push_imm8(two, 2);
        call_abs(two, 0x00500070u);
        two.push_back(0xC3);
        const EmitResult r2 = emit_bytes(two, frameless, caller, nullptr,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* rec2 = record_at(r2, kEntry + 4);
        check(rec2 != nullptr &&
                  rec2->status == IndirectStatus::AutoInferred &&
                  rec2->stack_args == 1 &&
                  has_spot_at(r2, kEntry, Reason::PushCrossBlock),
              "s2c r2 stack surplus: top push consumed, leftover reported");

        std::vector<u8> wide;
        wide.push_back(0x66);
        push_imm8(wide, 1);
        call_abs(wide, 0x00500070u);
        wide.push_back(0xC3);
        const EmitResult rw = emit_bytes(wide, frameless, caller, nullptr,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* recw = record_at(rw, kEntry + 3);
        check(recw != nullptr &&
                  recw->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(recw, "width 16 != 32"),
              "s2c r2 stack mismatch push width: detail");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500080u, "KERNEL32.dll", "FnLost",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        const std::vector<u8> lost = bytes_of(
            {0x85, 0xC0, 0x74, 0x07, 0x68, 0x01, 0x00, 0x00, 0x00, 0xEB, 0x05,
             0x68, 0x02, 0x00, 0x00, 0x00, 0x85, 0xC0, 0x74, 0x08, 0x90, 0x90,
             0xFF, 0x15, 0x80, 0x00, 0x50, 0x00, 0xC3});
        const EmitResult r = emit_bytes(lost, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 22);
        check(rec != nullptr &&
                  rec->reason == Reason::OpUnsupported &&
                  rec->status == IndirectStatus::AutoInferred &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->stack_args == 0 &&
                  rec->note.find("pending lost after join") ==
                      std::string::npos,
              "s2c r2 stack mismatch merged: surplus pending no longer lost");
        check(has_spot_at(r, 0x00401004u, Reason::PushCrossBlock) &&
                  has_spot_at(r, 0x0040100Bu, Reason::PushCrossBlock),
              "s2c r2 stack mismatch merged: surplus Phi origins reported");
    }

    // 6) Extra registers are ignored when the target ABI does not take them.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500090u, "KERNEL32.dll", "FnX",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_imm(code, 1, 1);
        mov_reg_imm(code, 2, 2);
        call_abs(code, 0x00500090u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c r2 extra ignored");
        const IndirectCallRecord* rec = record_at(r, kEntry + 10);
        check(rec != nullptr && !rec->ecx && !rec->edx &&
                  rec->status == IndirectStatus::AutoInferred &&
                  has_note(rec, "extra_ignored=ecx,edx"),
              "s2c r2 extra ignored: ecx/edx dropped and listed");
        if (rec != nullptr) {
            const std::string& note = rec->note;
            const std::size_t p_src = note.find("src=");
            const std::size_t p_target = note.find("; target=");
            const std::size_t p_abi = note.find("; abi=");
            const std::size_t p_extra = note.find("; extra_ignored=");
            const std::size_t p_detail = note.find(" | ");
            check(p_src == 0 && p_target > p_src && p_abi > p_target &&
                      p_extra > p_abi && p_detail > p_extra,
                  "s2c r2 note field order: src; target; abi; extra | detail");
        }
    }

    // 7) Required register missing and target register conflict.
    {
        BodyAbiResolution callee = make_abi();
        callee.edx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600020u, 0x00402020u});
        t.abis.push_back(EmitAbiEntry{0x00402020u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600020u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires edx (unavailable)"),
              "s2c r2 required edx missing: args mismatch");

        std::vector<u8> conflict;
        mov_reg_imm(conflict, 2, 0x00402020u);
        call_reg(conflict, 2);
        conflict.push_back(0xC3);
        const EmitResult cr = emit_bytes(conflict, frameless, caller, &index,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* crec = record_at(cr, kEntry + 5);
        check(crec != nullptr &&
                  crec->target_resolution == TargetResolution::GroupFunction &&
                  crec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(crec, "target requires edx (target register)"),
              "s2c r2 target register not a formal");
    }

    // 8) Known ABI ignores the old block-head / save-like blockers.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000A0u, "KERNEL32.dll", "FnH",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        std::vector<u8> code;
        push_imm8(code, 1);
        code.push_back(0xEB);
        code.push_back(0x00);
        call_abs(code, 0x005000A0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 4);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->target_resolution == TargetResolution::Import,
              "s2c r2 known ABI block-head: auto");
        remember("s2c r2 known ABI block-head", r.definition);

        std::vector<u8> save;
        push_reg(save, 3);
        call_abs(save, 0x005000A0u);
        save.push_back(0xC3);
        const EmitResult sr = emit_bytes(save, frameless, caller, nullptr,
                                         false, true, {}, {}, &target);
        const IndirectCallRecord* srec = record_at(sr, kEntry + 1);
        check(srec != nullptr &&
                  srec->status == IndirectStatus::AutoInferred &&
                  srec->target_resolution == TargetResolution::Import,
              "s2c r2 known ABI save-like: auto");
    }

    // 9) Target ABI unavailable variants.
    {
        BodyAbiResolution sparse = make_abi();
        sparse.stack_offsets = {0, 8};
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600030u, 0x00402030u});
        t.abis.push_back(EmitAbiEntry{0x00402030u, &sparse, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600030u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "sparse stack offsets [0,8]"),
              "s2c r2 ABI sparse offsets: unavailable");
    }
    {
        BodyAbiResolution many = make_abi();
        for (u32 k = 0; k <= 64; k += 4) many.stack_offsets.push_back(k);
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600040u, 0x00402040u});
        t.abis.push_back(EmitAbiEntry{0x00402040u, &many, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600040u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "stack slots > 16"),
              "s2c r2 ABI >16 slots: unavailable");
    }
    {
        BodyAbiResolution wide = make_abi();
        wide.stack_offsets = {0};
        BodyStackArg arg;
        arg.stack_off = 0;
        arg.width_bits = 80;
        wide.stack_params = {arg};
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600050u, 0x00402050u});
        t.abis.push_back(EmitAbiEntry{0x00402050u, &wide, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600050u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "stack argument wider than 32 bits"),
              "s2c r2 ABI >64-bit stack arg: unavailable");
    }
    {
        BodyAbiResolution bare = make_abi();
        bare.generated = false;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600060u, 0x00402060u});
        t.abis.push_back(EmitAbiEntry{0x00402060u, &bare, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600060u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "no generated ABI"),
              "s2c r2 ABI not generated: unavailable");
    }
    {
        BodyAbiResolution label_abi = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600070u, 0x00402070u});
        t.abis.push_back(EmitAbiEntry{0x00402070u, &label_abi, true});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00600070u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "label-only group"),
              "s2c r2 ABI label-only: unavailable");
    }
    for (const auto& entry :
         {std::make_pair(ImportContractState::VarArgs, "contract=varargs"),
          std::make_pair(ImportContractState::NonStdcall, "contract=non_stdcall"),
          std::make_pair(ImportContractState::NoPrototype,
                         "contract=no_prototype"),
          std::make_pair(ImportContractState::ParseError, "contract=parse_error"),
          std::make_pair(ImportContractState::WideOrAggregate,
                         "contract=wide_or_aggregate"),
          std::make_pair(ImportContractState::TooManyArgs,
                         "contract=too_many_args"),
          std::make_pair(ImportContractState::LabelMismatch,
                         "contract=label_mismatch"),
          std::make_pair(ImportContractState::NotProvided,
                         "contract=not_provided")}) {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000B0u, "USER32.dll", "FnU",
                                          entry.first, 0));
        auto target = t.target();
        std::vector<u8> code;
        call_abs(code, 0x005000B0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, entry.second),
              std::string("s2c r2 import contract state ") + entry.second);
    }

    // 10) Override priority and invalid override fail-closed.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000C0u, "KERNEL32.dll", "FnO",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(kEntry + 2, 1, "ecx override"));
        overrides[0].ecx = true;
        std::vector<u8> code;
        push_imm8(code, 1);
        call_abs(code, 0x005000C0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr && rec->status == IndirectStatus::AutoOverride &&
                  rec->ecx && rec->stack_args == 1 &&
                  has_note(rec, "src=override; target=import "
                                "KERNEL32.dll!FnO; abi=override"),
              "s2c r2 override priority: auto_override");
        check(r.definition.find(
                  "rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, "
                  "std::uint32_t /*arg0*/)>") != std::string::npos,
              "s2c r2 override priority: override signature emitted");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000D0u, "USER32.dll", "FnBad",
                                          ImportContractState::VarArgs, 0));
        auto target = t.target();
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(kEntry, 0, "unavailable override"));
        std::vector<u8> code;
        call_abs(code, 0x005000D0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr && rec->status == IndirectStatus::AutoOverride &&
                  has_note(rec, "src=override; target=import USER32.dll!FnBad; "
                                "abi=override"),
              "s2c r2 override on unavailable target: override wins");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000E0u, "KERNEL32.dll", "FnInv",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(kEntry, 1, "too many"));
        std::vector<u8> code;
        call_abs(code, 0x005000E0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        check(!r.override_errors.empty() &&
                  r.override_errors[0].find("exceeds pending") !=
                      std::string::npos,
              "s2c r2 invalid override: fail-closed error");
        check(r.definition.find("rt::resolve_fn<") == std::string::npos,
              "s2c r2 invalid override: no live call");
    }

    // 11) Fallback (Unresolved / NotAttempted) and S2c-null notes.
    {
        GuardTargets t;
        auto target = t.target();
        std::vector<u8> code;
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved &&
                  rec->status == IndirectStatus::ManualAmbiguous &&
                  rec->reason == Reason::IndirectTargetAmbiguous &&
                  has_note(rec, "src=infer; target=unresolved; abi=infer"),
              "s2c r2 fallback r32 inherited: unresolved ambiguous");
    }
    {
        GuardTargets t;
        auto target = t.target();
        std::vector<guest_ea> conflicts = {0x00700000u};
        std::vector<u8> code;
        call_abs(code, 0x00700000u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true, {},
            std::span<const guest_ea>(conflicts.data(), conflicts.size()),
            &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved &&
                  rec->reason == Reason::IndirectSignatureAmbiguous &&
                  has_note(rec, "signature conflict at target slot 0x00700000"),
              "s2c r2 fallback abs same-slot conflict");
    }
    {
        GuardTargets t;
        auto target = t.target();
        const BodyAbiFacts ebp_frame = make_facts(BodyFrameKind::StandardEbp);
        std::vector<u8> code;
        call_reg(code, 5);  // call ebp: r32 form, frame register
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, ebp_frame, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetUnsupported &&
                  rec->target_resolution == TargetResolution::Unresolved &&
                  has_note(rec, "src=target; target=unresolved; abi=unavailable"),
              "s2c r2 form failure r32: target note");
    }
    {
        GuardTargets t;
        auto target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x10);  // call [eax] (m_mem32)
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::NotAttempted &&
                  has_note(rec, "src=infer; target=not_attempted; abi=infer"),
              "s2c r2 m_mem32 not attempted");
    }
    {
        GuardTargets t;
        auto target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x55);
        code.push_back(0x08);  // call [ebp+8] (m_ebp32, frameless)
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetUnsupported &&
                  rec->target_resolution == TargetResolution::NotAttempted &&
                  has_note(rec, "src=infer; target=not_attempted; abi=infer"),
              "s2c r2 m_ebp32 form failure: infer note");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x005000F0u, "KERNEL32.dll", "FnN",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 0, 0x005000F0u);
        call_reg(code, 0);
        code.push_back(0xC3);
        const EmitResult with_target = emit_bytes(code, frameless, caller,
                                                  nullptr, false, true, {}, {},
                                                  &target);
        const EmitResult without = emit_bytes(code, frameless, caller);
        const IndirectCallRecord* rec_with = record_at(with_target, kEntry + 6);
        const IndirectCallRecord* rec_without = record_at(without, kEntry + 6);
        check(rec_with != nullptr &&
                  rec_with->target_resolution == TargetResolution::Import &&
                  has_note(rec_with, "src=target; target=import ") &&
                  has_note(rec_with, "abi=import_contract"),
              "s2c r2 target index enabled: structured note");
        check(rec_without != nullptr &&
                  rec_without->target_resolution ==
                      TargetResolution::NotAttempted &&
                  rec_without->note == "-",
              "s2c r2 target index null: legacy note unchanged");
    }

    // 12) Register-parameter evidence (nearest writer): manual/structural
    // writes, self-move no-ops, hidden writes and eax call writers.
    {
        BodyAbiResolution callee = make_abi();
        callee.ecx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600080u, 0x00402080u});
        t.abis.push_back(EmitAbiEntry{0x00402080u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        code.push_back(0xD1);
        code.push_back(0xD1);  // rcl ecx, 1 -> manual instruction
        call_abs(code, 0x00600080u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires ecx (unavailable)"),
              "s2c r2 manual write: not usable evidence");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.ebx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600090u, 0x00402090u});
        t.abis.push_back(EmitAbiEntry{0x00402090u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        push_reg(code, 3);
        code.push_back(0x5B);  // pop ebx (save-pair structural write)
        call_abs(code, 0x00600090u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires ebx (unavailable)"),
              "s2c r2 structural write: not usable evidence");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500100u, "KERNEL32.dll", "FnSelf",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500100u);
        mov_reg_reg(code, 3, 3);  // self mov no-op
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 8);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred,
              "s2c r2 self-mov no-op: does not kill target");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500100u, "KERNEL32.dll", "FnSelf",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500100u);
        code.push_back(0x8D);
        code.push_back(0x1B);  // lea ebx,[ebx]
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 8);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred,
              "s2c r2 self-lea no-op: does not kill target");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.ebx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000A0u, 0x004020A0u});
        t.abis.push_back(EmitAbiEntry{0x004020A0u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_ebx = caller;
        caller_ebx.ebx = true;
        std::vector<u8> code;
        mov_reg_reg(code, 3, 3);  // self mov must not block entry inheritance
        call_abs(code, 0x006000A0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_ebx, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ebx,
              "s2c r2 self-mov inherits entry parameter");
    }

    // 13) eax is killed by previous calls; ecx is not a call writer.
    {
        BodyAbiResolution direct_callee = make_abi();
        BodyAbiResolution needs_eax = make_abi();
        needs_eax.eax = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000B0u, 0x00402100u});
        t.abis.push_back(EmitAbiEntry{0x00403000u, &direct_callee, false});
        t.abis.push_back(EmitAbiEntry{0x00402100u, &needs_eax, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_eax = caller;
        caller_eax.eax = true;
        std::vector<u8> code;
        call_direct(code, 0x00403000u);
        call_abs(code, 0x006000B0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_eax, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 5);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires eax (unavailable)"),
              "s2c r2 eax call writer blocks inheritance");
    }
    {
        BodyAbiResolution direct_callee = make_abi();
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500290u, "KERNEL32.dll", "FnDc",
                                          ImportContractState::Usable, 0));
        t.abis.push_back(EmitAbiEntry{0x00403000u, &direct_callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        mov_reg_abs(code, 1, 0x00500290u);
        call_direct(code, 0x00403000u);
        call_reg(code, 1);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 11);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 direct call kills ecx");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500280u, "KERNEL32.dll", "FnIw",
                                          ImportContractState::Usable, 0));
        BodyAbiResolution needs_eax = make_abi();
        needs_eax.eax = true;
        t.abs_slots.push_back(EmitAbsSlot{0x00600100u, 0x00402150u});
        t.abis.push_back(EmitAbiEntry{0x00402150u, &needs_eax, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_eax = caller;
        caller_eax.eax = true;
        std::vector<u8> code;
        call_abs(code, 0x00500280u);
        call_abs(code, 0x00600100u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_eax, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 6);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires eax (unavailable)"),
              "s2c r2 indirect call eax writer blocks inheritance");
    }
    {
        BodyAbiResolution needs_edx = make_abi();
        needs_edx.edx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00600110u, 0x00402160u});
        t.abis.push_back(EmitAbiEntry{0x00402160u, &needs_edx, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_edx = caller;
        caller_edx.edx = true;
        std::vector<u8> code;
        code.push_back(0xF7);
        code.push_back(0xE3);  // mul ebx (hidden edx write)
        call_abs(code, 0x00600110u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_edx, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 2);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires edx (unavailable)"),
              "s2c r2 mul hidden write blocks edx inheritance");
    }
    {
        BodyAbiResolution needs_edx = make_abi();
        needs_edx.edx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000C0u, 0x00402110u});
        t.abis.push_back(EmitAbiEntry{0x00402110u, &needs_edx, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_edx = caller;
        caller_edx.edx = true;
        std::vector<u8> code;
        code.push_back(0x99);  // cdq (hidden edx write)
        call_abs(code, 0x006000C0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_edx, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 1);
        check(rec != nullptr &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  has_note(rec, "target requires edx (unavailable)"),
              "s2c r2 hidden write blocks edx inheritance");
    }
    {
        BodyAbiResolution needs_ecx = make_abi();
        needs_ecx.ecx = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000D0u, 0x00402120u});
        t.abis.push_back(EmitAbiEntry{0x00403000u, &caller, false});
        t.abis.push_back(EmitAbiEntry{0x00402120u, &needs_ecx, false});
        auto target = t.target();
        auto index = t.index();
        // direct callee must be a generated stack-0 ABI; reuse caller.
        std::vector<u8> code;
        mov_reg_imm(code, 1, 1);  // mov ecx,1
        call_direct(code, 0x00403000u);
        call_abs(code, 0x006000D0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 10);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx,
              "s2c r2 call is not an ecx writer");
    }
    {
        BodyAbiResolution needs_eax = make_abi();
        needs_eax.eax = true;
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000E0u, 0x00402130u});
        t.abis.push_back(EmitAbiEntry{0x00402130u, &needs_eax, false});
        auto target = t.target();
        auto index = t.index();
        BodyAbiResolution caller_eax = caller;
        caller_eax.eax = true;
        std::vector<u8> code;
        call_abs(code, 0x006000E0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller_eax, &index,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->eax,
              "s2c r2 eax entry inheritance: auto");
    }

    // 14) Target escaping in the note identity fields.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500110u, "DLL;A|B%C", "Fn;X|Y%Z",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        call_abs(code, 0x00500110u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(has_note(rec, "target=import DLL%3BA%7CB%25C!Fn%3BX%7CY%25Z"),
              "s2c r2 note identity escaping");
    }

    // 15) EmitInput.index == nullptr with a target index: imports still
    // resolve; group/constant targets fail closed without dereferencing.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500120u, "KERNEL32.dll", "FnIdx",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 0, 0x00500120u);
        call_reg(code, 0);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 6);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred,
              "s2c r2 index null: import still resolved");
    }
    {
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x006000F0u, 0x00402140u});
        t.abis.push_back(EmitAbiEntry{0x00402140u, &callee, false});
        auto target = t.target();
        std::vector<u8> code;
        call_abs(code, 0x006000F0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 index null: group/constant target unresolved");
    }

    // 16) Snapshot degradation (auto) and override fail-closed, using an
    // invalid-override call to create the analysis/emission pending divergence.
    {
        const guest_ea call_bad = kEntry + 4;
        const guest_ea call_degrade = kEntry + 7;
        const guest_ea call_second = kEntry + 13;
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500130u, "KERNEL32.dll", "FnDeg",
                                          ImportContractState::Usable, 2));
        t.imports.push_back(make_contract(0x00500140u, "KERNEL32.dll", "FnTwo",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(call_bad, 0, "bad target"));
        std::vector<u8> code;
        push_imm8(code, 1);
        push_imm8(code, 2);
        code.push_back(0xFF);
        code.push_back(0x14);
        code.push_back(0x24);  // call [esp]: target form failure
        call_abs(code, 0x00500130u);
        call_abs(code, 0x00500140u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        const IndirectCallRecord* bad = record_at(r, call_bad);
        check(bad != nullptr && !r.override_errors.empty() &&
                  r.override_errors[0].find("target unsupported") !=
                      std::string::npos,
              "s2c r2 snapshot injector: invalid override reported");
        const IndirectCallRecord* deg = record_at(r, call_degrade);
        check(deg != nullptr &&
                  deg->status == IndirectStatus::ManualUnsupported &&
                  deg->reason == Reason::IndirectTargetArgsMismatch &&
                  deg->target_resolution == TargetResolution::Import &&
                  deg->abi_source == TargetAbiSource::ImportContract &&
                  deg->note.find("pending snapshot not materialized") !=
                      std::string::npos,
              "s2c r2 snapshot degradation: record downgraded consistently");
        check(has_spot_at(r, call_degrade, Reason::IndirectTargetArgsMismatch),
              "s2c r2 snapshot degradation: manual spot");
        bool degrade_incompatible = false;
        for (const IncompatibleCall& call : r.incompatible) {
            if (call.site_ea == call_degrade && call.indirect &&
                call.reason == Reason::IndirectTargetArgsMismatch &&
                call.detail.find("pending snapshot not materialized") !=
                    std::string::npos) {
                degrade_incompatible = true;
            }
        }
        check(degrade_incompatible,
              "s2c r2 snapshot degradation: incompatible row");
        const IndirectCallRecord* second = record_at(r, call_second);
        check(second != nullptr &&
                  second->status == IndirectStatus::AutoInferred &&
                  second->target_resolution == TargetResolution::Import &&
                  second->stack_args == 0 &&
                  has_note(second, "target=import KERNEL32.dll!FnTwo"),
              "s2c r2 snapshot cascade: second call unchanged");
        check(r.definition.find("rt::rd32(0x00500140u)") != std::string::npos,
              "s2c r2 snapshot cascade: second call still emitted");
        remember("s2c r2 snapshot cascade", r.definition);
    }
    {
        const guest_ea call_bad = kEntry + 4;
        const guest_ea call_override = kEntry + 7;
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500150u, "KERNEL32.dll", "FnOv",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        std::vector<IndirectOverride> overrides;
        overrides.push_back(make_override(call_bad, 0, "bad target"));
        overrides.push_back(make_override(call_override, 1, "override snapshot"));
        std::vector<u8> code;
        push_imm8(code, 1);
        push_imm8(code, 2);
        code.push_back(0xFF);
        code.push_back(0x14);
        code.push_back(0x24);
        call_abs(code, 0x00500150u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true,
            std::span<const IndirectOverride>(overrides.data(),
                                              overrides.size()),
            {}, &target);
        bool override_snapshot_error = false;
        for (const std::string& message : r.override_errors) {
            if (message.find("override @0x00401007") != std::string::npos &&
                message.find("pending snapshot not materialized") !=
                    std::string::npos) {
                override_snapshot_error = true;
            }
        }
        check(override_snapshot_error,
              "s2c r2 override snapshot: override_errors fail-closed");
        const IndirectCallRecord* rec = record_at(r, call_override);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualUnsupported &&
                  rec->reason == Reason::IndirectSignatureUnsupported &&
                  rec->note.find("pending snapshot not materialized") !=
                      std::string::npos,
              "s2c r2 override snapshot: no silent degradation");
        check(r.definition.find("rt::resolve_fn<") == std::string::npos,
              "s2c r2 override snapshot: no live call emitted");
    }
}

// S2c-r2: finite target worklist, unreachable blocks, indirect call kills and
// absolute-slot write invalidation.
void guard_s2c_r2_target_edges() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto record_at = [](const EmitResult& result, guest_ea ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect) {
            if (rec.call_ea == ea) return &rec;
        }
        return nullptr;
    };
    const auto has_note = [](const IndirectCallRecord* rec,
                             const char* text) {
        return rec != nullptr && rec->note.find(text) != std::string::npos;
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto push_imm8 = [](std::vector<u8>& code, unsigned value) {
        code.push_back(0x6A);
        code.push_back(static_cast<u8>(value));
    };
    const auto call_abs = [&](std::vector<u8>& code, u32 slot) {
        code.push_back(0xFF);
        code.push_back(0x15);
        append32(code, slot);
    };
    const auto call_reg = [](std::vector<u8>& code, u8 reg) {
        code.push_back(0xFF);
        code.push_back(static_cast<u8>(0xD0 + reg));
    };
    const auto mov_reg_abs = [&](std::vector<u8>& code, u8 reg, u32 slot) {
        code.push_back(0x8B);
        code.push_back(static_cast<u8>(0x05 | (reg << 3)));
        append32(code, slot);
    };
    const auto mov_abs_imm32 = [&](std::vector<u8>& code, u32 slot, u32 value) {
        code.push_back(0xC7);
        code.push_back(0x05);
        append32(code, slot);
        append32(code, value);
    };
    const auto mov_abs_imm16 = [&](std::vector<u8>& code, u32 slot, u16 value) {
        code.push_back(0x66);
        code.push_back(0xC7);
        code.push_back(0x05);
        append32(code, slot);
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
    };
    const auto mov_abs_imm8 = [&](std::vector<u8>& code, u32 slot, u8 value) {
        code.push_back(0xC6);
        code.push_back(0x05);
        append32(code, slot);
        code.push_back(value);
    };

    // 1) >64 blocks and a long cyclic loop still converge (no 64/256 cap).
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500200u, "KERNEL32.dll", "FnChain",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500200u);
        for (int i = 0; i < 70; ++i) {
            code.push_back(0xEB);
            code.push_back(0x00);
        }
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 6 + 140);
        check(rec != nullptr && rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred &&
                  !r.target_worklist_failed,
              "s2c r2 worklist >64 blocks: converges without failure");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500210u, "KERNEL32.dll", "FnLoop",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500210u);
        const guest_ea loop = kEntry + 6;
        call_reg(code, 3);  // loop header call
        for (int i = 0; i < 69; ++i) {
            code.push_back(0xEB);
            code.push_back(0x00);
        }
        const guest_ea back_next = kEntry + static_cast<guest_ea>(code.size()) + 2;
        const u32 back_rel = static_cast<u32>(loop - back_next);
        code.push_back(0xEB);
        code.push_back(static_cast<u8>(back_rel & 0xFF));
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, loop);
        check(rec != nullptr && rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred &&
                  !r.target_worklist_failed,
              "s2c r2 worklist long loop: converges without failure");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500220u, "KERNEL32.dll", "FnFail",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500220u);
        call_reg(code, 3);        // ea kEntry+6
        call_abs(code, 0x00500220u);  // ea kEntry+8
        code.push_back(0xFF);
        code.push_back(0x10);     // call [eax] ea kEntry+14
        code.push_back(0xFF);
        code.push_back(0x55);
        code.push_back(0x08);     // call [ebp+8] ea kEntry+16
        code.push_back(0xEB);
        code.push_back(0x00);
        code.push_back(0xEB);
        code.push_back(0x00);
        code.push_back(0xC3);
        EmitOptions options;
        options.target_worklist_update_limit = 1;
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target, options);
        check(r.target_worklist_failed,
              "s2c r2 worklist failure: result flag");
        const IndirectCallRecord* rreg = record_at(r, kEntry + 6);
        const IndirectCallRecord* rabs = record_at(r, kEntry + 8);
        const IndirectCallRecord* rmem = record_at(r, kEntry + 14);
        const IndirectCallRecord* rebp = record_at(r, kEntry + 16);
        check(rreg != nullptr &&
                  rreg->target_resolution == TargetResolution::Unresolved,
              "s2c r2 worklist failure: r32 maps to Unresolved");
        check(rabs != nullptr &&
                  rabs->target_resolution == TargetResolution::Unresolved,
              "s2c r2 worklist failure: m_abs32 maps to Unresolved");
        check(rmem != nullptr &&
                  rmem->target_resolution == TargetResolution::NotAttempted,
              "s2c r2 worklist failure: m_mem32 stays NotAttempted");
        check(rebp != nullptr &&
                  rebp->target_resolution == TargetResolution::NotAttempted,
              "s2c r2 worklist failure: m_ebp32 stays NotAttempted");
    }

    // 2) Unreachable blocks: dead-block elision removes their records too,
    // so a dead site never surfaces in indirect_calls.tsv / incompatible.tsv.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500230u, "KERNEL32.dll", "FnDead",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        code.push_back(0xC3);  // ret; following block is unreachable
        call_reg(code, 3);     // ea kEntry+1
        call_abs(code, 0x00500230u);  // ea kEntry+3
        code.push_back(0xFF);
        code.push_back(0x10);  // call [eax] ea kEntry+9
        code.push_back(0xFF);
        code.push_back(0x55);
        code.push_back(0x08);  // call [ebp+8] ea kEntry+11
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        check(record_at(r, kEntry + 1) == nullptr &&
                  record_at(r, kEntry + 3) == nullptr &&
                  record_at(r, kEntry + 9) == nullptr &&
                  record_at(r, kEntry + 11) == nullptr,
              "s2c r2 unreachable: dead block contributes no indirect record");
        check(r.spots.empty() && r.incompatible.empty(),
              "s2c r2 unreachable: dead block contributes no manual row");
    }

    // 3) An indirect call kills eax/ecx/edx but preserves ebx/esi/edi.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500240u, "KERNEL32.dll", "FnKillA",
                                          ImportContractState::Usable, 0));
        t.imports.push_back(make_contract(0x00500250u, "KERNEL32.dll", "FnKillB",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 3, 0x00500240u);
        call_abs(code, 0x00500250u);
        call_reg(code, 3);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 12);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->status == IndirectStatus::AutoInferred,
              "s2c r2 indirect call kill: ebx preserved");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500240u, "KERNEL32.dll", "FnKillA",
                                          ImportContractState::Usable, 0));
        t.imports.push_back(make_contract(0x00500250u, "KERNEL32.dll", "FnKillB",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 1, 0x00500240u);
        call_abs(code, 0x00500250u);
        call_reg(code, 1);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 12);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 indirect call kill: ecx killed");
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500240u, "KERNEL32.dll", "FnKillA",
                                          ImportContractState::Usable, 0));
        t.imports.push_back(make_contract(0x00500250u, "KERNEL32.dll", "FnKillB",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_reg_abs(code, 0, 0x00500240u);
        call_abs(code, 0x00500250u);
        call_reg(code, 0);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 12);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 indirect call kill: eax killed");
    }

    // 4) Absolute-slot write invalidation (call-before/after, partial width,
    // IAT slot, and executable-section slot omitted from abs_slots).
    {
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00601000u, 0x00402200u});
        t.abis.push_back(EmitAbiEntry{0x00402200u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        mov_abs_imm32(code, 0x00601000u, 0);
        call_abs(code, 0x00601000u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 10);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 abs write before call: Unresolved");
    }
    {
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00601010u, 0x00402210u});
        t.abis.push_back(EmitAbiEntry{0x00402210u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00601010u);
        mov_abs_imm32(code, 0x00601010u, 0);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 abs write after call: Unresolved");
    }
    {
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00601020u, 0x00402220u});
        t.abis.push_back(EmitAbiEntry{0x00402220u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        mov_abs_imm8(code, 0x00601020u, 0);
        call_abs(code, 0x00601020u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 7);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 abs partial byte write: Unresolved");
    }
    {
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abs_slots.push_back(EmitAbsSlot{0x00601030u, 0x00402230u});
        t.abis.push_back(EmitAbiEntry{0x00402230u, &callee, false});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        mov_abs_imm16(code, 0x00601030u, 0);
        call_abs(code, 0x00601030u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 9);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 abs partial word write: Unresolved");
    }
    // Writes whose start lies inside the 4-byte slot (offset +1/+2/+3), for
    // both non-IAT abs slots and IAT slots, must invalidate the slot. Cover
    // 1/2/4-byte widths so the slot/interval overlap rule is exercised.
    {
        struct WriteCase {
            int width;
            int offset;
        };
        const WriteCase cases[] = {{1, 1}, {1, 2}, {1, 3}, {2, 1}, {2, 2},
                                   {2, 3}, {4, 1}, {4, 2}, {4, 3}};
        for (const WriteCase& c : cases) {
            BodyAbiResolution callee = make_abi();
            GuardTargets t;
            const guest_ea slot = 0x00601100u;
            t.abs_slots.push_back(EmitAbsSlot{slot, 0x00402300u});
            t.abis.push_back(EmitAbiEntry{0x00402300u, &callee, false});
            auto target = t.target();
            auto index = t.index();
            std::vector<u8> code;
            const u32 write_slot = slot + static_cast<u32>(c.offset);
            std::size_t write_size = 0;
            if (c.width == 1) {
                mov_abs_imm8(code, write_slot, 0);
                write_size = 7;
            } else if (c.width == 2) {
                mov_abs_imm16(code, write_slot, 0);
                write_size = 9;
            } else {
                mov_abs_imm32(code, write_slot, 0);
                write_size = 10;
            }
            call_abs(code, slot);
            code.push_back(0xC3);
            const EmitResult r = emit_bytes(code, frameless, caller, &index,
                                            false, true, {}, {}, &target);
            const IndirectCallRecord* rec =
                record_at(r, kEntry + static_cast<guest_ea>(write_size));
            const std::string label = "s2c r2 abs overlap write offset+" +
                                      std::to_string(c.offset) + " width " +
                                      std::to_string(c.width) + ": Unresolved";
            check(rec != nullptr &&
                      rec->target_resolution == TargetResolution::Unresolved,
                  label);
        }
        for (const WriteCase& c : cases) {
            GuardTargets t;
            const guest_ea slot = 0x00500280u;
            t.imports.push_back(make_contract(slot, "KERNEL32.dll",
                                              "FnOverlap",
                                              ImportContractState::Usable, 0));
            auto target = t.target();
            std::vector<u8> code;
            const u32 write_slot = slot + static_cast<u32>(c.offset);
            std::size_t write_size = 0;
            if (c.width == 1) {
                mov_abs_imm8(code, write_slot, 0);
                write_size = 7;
            } else if (c.width == 2) {
                mov_abs_imm16(code, write_slot, 0);
                write_size = 9;
            } else {
                mov_abs_imm32(code, write_slot, 0);
                write_size = 10;
            }
            call_abs(code, slot);
            code.push_back(0xC3);
            const EmitResult r = emit_bytes(code, frameless, caller, nullptr,
                                            false, true, {}, {}, &target);
            const IndirectCallRecord* rec =
                record_at(r, kEntry + static_cast<guest_ea>(write_size));
            const std::string label = "s2c r2 IAT overlap write offset+" +
                                      std::to_string(c.offset) + " width " +
                                      std::to_string(c.width) + ": Unresolved";
            check(rec != nullptr &&
                      rec->target_resolution == TargetResolution::Unresolved,
                  label);
        }
    }
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500260u, "KERNEL32.dll", "FnIatW",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<u8> code;
        mov_abs_imm32(code, 0x00500260u, 0);
        call_abs(code, 0x00500260u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 10);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 IAT write: Unresolved");
    }
    {
        // A slot in an executable range is not in abs_slots and must not be
        // treated as a callable EA or fall back to a PE value.
        BodyAbiResolution callee = make_abi();
        GuardTargets t;
        t.abis.push_back(EmitAbiEntry{0x00402240u, &callee, false});
        t.code_ranges.push_back(EmitCodeRange{0x00601040u, 0x00602040u});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        call_abs(code, 0x00601040u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 executable slot: Unresolved");
    }

    // 5) Code outside the group table and non-code constants.
    {
        GuardTargets t;
        t.code_ranges.push_back(EmitCodeRange{0x00500000u, 0x00501000u});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        code.push_back(0xB8);
        append32(code, 0x00500000u);
        call_reg(code, 0);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 5);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::CodeOutsideGroups &&
                  rec->reason == Reason::IndirectTargetAbiUnavailable &&
                  has_note(rec, "src=target; target=code 0x00500000; "
                                "abi=unavailable"),
              "s2c r2 code outside groups: ABI unavailable");
    }
    {
        GuardTargets t;
        t.code_ranges.push_back(EmitCodeRange{0x00500000u, 0x00501000u});
        auto target = t.target();
        auto index = t.index();
        std::vector<u8> code;
        code.push_back(0xB8);
        append32(code, 0x00600000u);
        call_reg(code, 0);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, kEntry + 5);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "s2c r2 non-code constant: Unresolved");
    }

    // 6) Same-slot conflict scope: resolved imports skip; fallback unresolved
    // still participates.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500270u, "KERNEL32.dll", "FnC1",
                                          ImportContractState::Usable, 0));
        auto target = t.target();
        std::vector<guest_ea> conflicts = {0x00500270u};
        std::vector<u8> code;
        call_abs(code, 0x00500270u);
        call_abs(code, 0x00500270u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true, {},
            std::span<const guest_ea>(conflicts.data(), conflicts.size()),
            &target);
        const IndirectCallRecord* a = record_at(r, kEntry);
        const IndirectCallRecord* b = record_at(r, kEntry + 6);
        check(a != nullptr && b != nullptr &&
                  a->target_resolution == TargetResolution::Import &&
                  b->target_resolution == TargetResolution::Import &&
                  a->status == IndirectStatus::AutoInferred &&
                  b->status == IndirectStatus::AutoInferred,
              "s2c r2 conflict scope: resolved import skips conflict");
    }
    {
        GuardTargets t;
        auto target = t.target();
        std::vector<guest_ea> conflicts = {0x00700100u};
        std::vector<u8> code;
        push_imm8(code, 1);
        call_abs(code, 0x00700100u);
        call_abs(code, 0x00700100u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(
            code, frameless, caller, nullptr, false, true, {},
            std::span<const guest_ea>(conflicts.data(), conflicts.size()),
            &target);
        const IndirectCallRecord* a = record_at(r, kEntry + 2);
        const IndirectCallRecord* b = record_at(r, kEntry + 8);
        check(a != nullptr && b != nullptr &&
                  a->reason == Reason::IndirectSignatureAmbiguous &&
                  b->reason == Reason::IndirectSignatureAmbiguous &&
                  has_note(a, "signature conflict at target slot 0x00700100"),
              "s2c r2 conflict scope: fallback unresolved still conflicts");
    }
}

// S2c-r2 driver-side import-contract parser and conflict-scope contract.
void guard_s2c_r2_driver_support() {
    using body_emit_driver::ExpectedImport;
    using body_emit_driver::group_indirect_conflict_slots;
    using body_emit_driver::parse_import_contracts_text;
    std::string pe_sha;
    for (int i = 0; i < 64; ++i) pe_sha += "0123456789abcdef"[i % 16];
    std::string lst_sha;
    for (int i = 0; i < 64; ++i) lst_sha += "fedcba9876543210"[i % 16];
    const std::vector<ExpectedImport> expected = {
        ExpectedImport{0x0051D148u, "KERNEL32.dll", false, 0,
                       "LeaveCriticalSection"},
        ExpectedImport{0x0051D200u, "OLEAUT32.dll", true, 8, ""},
    };
    const std::string header =
        "# age-import-contracts v1\n"
        "# pe_sha256 " + pe_sha + "\n"
        "# lst_sha256 " + lst_sha + "\n"
        "# generated_by build_import_contracts.py\n"
        "slot_ea\tdll\timport_key\tlisting_name\tproto_conv\tproto_nargs\t"
        "varargs\tstack_slots\tstatus\tprototype\n";
    const std::string row_name =
        "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\tLeaveCriticalSection\t"
        "__stdcall\t1\t0\t1\tok\tvoid (__stdcall *LeaveCriticalSection)(LPVOID "
        "lp)\n";
    const std::string row_ord =
        "0x0051D200\tOLEAUT32.dll\t#8\tSysStringLen\t__stdcall\t1\t0\t1\tok\t"
        "BSTR (__stdcall *SysStringLen)(BSTR bstr)\n";
    std::vector<EmitImportContract> contracts;
    std::size_t missing = 0;
    std::string error;
    const auto parse = [&](const std::string& text) {
        return parse_import_contracts_text(text, expected, pe_sha, &contracts,
                                           &missing, &error);
    };
    {
        const bool ok = parse(header + row_name + row_ord);
        check(ok, "s2c r2 tsv: valid 10-column TSV accepted");
        check(contracts.size() == 2 && missing == 0,
              "s2c r2 tsv: all expected rows parsed");
        check(contracts.size() == 2 &&
                  contracts[0].slot_ea == 0x0051D148u &&
                  contracts[0].state == ImportContractState::Usable &&
                  contracts[0].stack_slots == 1 &&
                  contracts[1].slot_ea == 0x0051D200u &&
                  contracts[1].by_ordinal && contracts[1].ordinal == 8,
              "s2c r2 tsv: sorted slots and ordinal identity");
        check(contracts.size() == 2 && contracts[1].state ==
                                           ImportContractState::Usable,
              "s2c r2 tsv: ordinal ok row accepted");
    }
    {
        const bool ok = parse(header + "# extra comment\n" + row_name + row_ord);
        check(ok, "s2c r2 tsv: comment and column header accepted");
    }
    {
        const bool ok = parse(
            "# age-import-contracts v1\n# pe_sha256 " + pe_sha +
            "\n# lst_sha256 " + lst_sha + "\n" + row_name + row_ord);
        check(ok, "s2c r2 tsv: optional column-name row not required");
    }
    {
        const std::string row = row_name.substr(0, row_name.size() - 1) +
                                "\textra\n";
        check(!parse(header + row),
              "s2c r2 tsv: 11 columns rejected");
        check(error.find("expected 10") != std::string::npos,
              "s2c r2 tsv: 11-column error names 10 fields");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t"
            "LeaveCriticalSection\t__stdcall\t1\t0\t1\tok\n";
        check(!parse(header + row),
              "s2c r2 tsv: 9 columns rejected");
    }
    {
        check(!parse(header + "slot_ea\n" + row_name + row_ord),
              "s2c r2 tsv: single-column slot_ea row rejected");
        check(error.find("expected 10") != std::string::npos,
              "s2c r2 tsv: single-column slot_ea error names 10 fields");
    }
    {
        check(!parse(header + row_name + row_name + row_ord),
              "s2c r2 tsv: duplicate slot rejected");
        check(error.find("duplicate") != std::string::npos,
              "s2c r2 tsv: duplicate error");
    }
    {
        check(!parse(header + row_ord + row_name),
              "s2c r2 tsv: unsorted slots rejected");
        check(error.find("strictly ascending") != std::string::npos ||
                  error.find("ascending") != std::string::npos,
              "s2c r2 tsv: unsorted error");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\tok\t");
        row.replace(pos, 4, "\tmystery\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: unknown status rejected");
        check(error.find("unknown status") != std::string::npos,
              "s2c r2 tsv: unknown status error");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\t__stdcall\t");
        row.replace(pos, 11, "\t__cdecl\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: ok non-stdcall rejected");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\t0\t1\tok\t");
        row.replace(pos, 8, "\t1\t1\tok\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: ok varargs rejected");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\t1\t0\t1\tok\t");
        row.replace(pos, 10, "\t1\t0\t17\tok\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: ok stack_slots >16 rejected");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\t1\t0\t1\tok\t");
        row.replace(pos, 10, "\t2\t0\t1\tok\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: ok proto_nargs != stack_slots rejected");
    }
    {
        std::string row = row_name;
        const std::size_t pos = row.find("\t1\t0\t1\tok\t");
        row.replace(pos, 10, "\t1\t0\t-\tok\t");
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: ok stack_slots '-' rejected");
    }
    {
        std::string text = header;
        const std::string good = text;
        const std::size_t pos = good.find(pe_sha);
        std::string bad = good;
        bad.replace(pos, 64, std::string(64, '0'));
        check(!parse(bad + row_name + row_ord),
              "s2c r2 tsv: pe_sha mismatch rejected");
        check(error.find("pe_sha256") != std::string::npos,
              "s2c r2 tsv: pe_sha error");
        std::string no_pe = header;
        const std::size_t line = no_pe.find("# pe_sha256");
        const std::size_t end = no_pe.find('\n', line);
        no_pe.erase(line, end - line + 1);
        check(!parse(no_pe + row_name + row_ord),
              "s2c r2 tsv: missing pe_sha header rejected");
        std::string bad_lst = header;
        const std::size_t lpos = bad_lst.find(lst_sha);
        bad_lst.replace(lpos, 64, std::string(63, '0'));
        check(!parse(bad_lst + row_name + row_ord),
              "s2c r2 tsv: malformed lst_sha rejected");
        std::string no_lst = header;
        const std::size_t lh = no_lst.find("# lst_sha256");
        const std::size_t le = no_lst.find('\n', lh);
        no_lst.erase(lh, le - lh + 1);
        check(!parse(no_lst + row_name + row_ord),
              "s2c r2 tsv: missing lst_sha header rejected");
        std::string no_version = header;
        const std::size_t vline = no_version.find("# age-import-contracts v1");
        const std::size_t vend = no_version.find('\n', vline);
        no_version.erase(vline, vend - vline + 1);
        check(!parse(no_version + row_name + row_ord),
              "s2c r2 tsv: missing version header rejected");
    }
    {
        std::string wrong_dll = row_name;
        wrong_dll.replace(wrong_dll.find("KERNEL32.dll"), 12, "KERNEL33.dll");
        check(!parse(header + wrong_dll + row_ord),
              "s2c r2 tsv: dll identity mismatch rejected");
    }
    {
        std::string wrong_name = row_name;
        wrong_name.replace(wrong_name.find("\tLeaveCriticalSection\t"),
                           22, "\tLeaveCriticalSectioN\t");
        check(!parse(header + wrong_name + row_ord),
              "s2c r2 tsv: name import identity mismatch rejected");
    }
    {
        std::string wrong_ord = row_ord;
        wrong_ord.replace(wrong_ord.find("\t#8\t"), 4, "\t#9\t");
        check(!parse(header + row_name + wrong_ord),
              "s2c r2 tsv: ordinal identity mismatch rejected");
    }
    {
        const std::string extra =
            "0x0051D300\tKERNEL32.dll\tFoo\tFoo\t__stdcall\t0\t0\t0\tok\t"
            "void (__stdcall *Foo)()\n";
        check(!parse(header + row_name + row_ord + extra),
              "s2c r2 tsv: slot not in PE import table rejected");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t-\t-\t-\t0\t-\t"
            "no_prototype\t\n";
        check(parse(header + row),
              "s2c r2 tsv: no_prototype placeholders accepted");
        check(contracts.size() == 2 && missing == 1 &&
                  contracts[0].state == ImportContractState::NoPrototype &&
                  contracts[1].state == ImportContractState::NotProvided,
              "s2c r2 tsv: no_prototype + missing row NotProvided");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t-\t-\t-\t0\t-\t"
            "no_prototype\ttext\n";
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: no_prototype with prototype rejected");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t-\t-\t-\t0\t-\t"
            "no_prototype\n";
        check(!parse(header + row + row_ord),
              "s2c r2 tsv: non-ok column count still enforced");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\tLeaveCriticalSection"
            "\t-\t-\t0\t-\tparse_error\tint (__stdcall *Bad)(int,)\n";
        check(parse(header + row + row_ord),
              "s2c r2 tsv: parse_error placeholders accepted");
        check(contracts.size() == 2 &&
                  contracts[0].state == ImportContractState::ParseError,
              "s2c r2 tsv: parse_error state");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\tLeaveCriticalSection"
            "\t-\t2\t1\t-\tvarargs\tint (*wsprintfA)(_DWORD, const char *, "
            "...)\n";
        check(parse(header + row + row_ord),
              "s2c r2 tsv: varargs placeholders accepted");
        check(contracts.size() == 2 &&
                  contracts[0].state == ImportContractState::VarArgs,
              "s2c r2 tsv: varargs state");
        std::string bad_row = row;
        bad_row.replace(bad_row.find("\t1\t-\tvarargs"), 12, "\t1\t1\tvarargs");
        check(!parse(header + bad_row + row_ord),
              "s2c r2 tsv: varargs with stack_slots rejected");
    }
    {
        const std::string varargs_row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t"
            "LeaveCriticalSection\t-\t2\t1\t-\tvarargs\t\n";
        check(!parse(header + varargs_row + row_ord),
              "s2c r2 tsv: empty-prototype varargs rejected");
        const std::string parse_error_row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t"
            "LeaveCriticalSection\t-\t-\t0\t-\tparse_error\t\n";
        check(!parse(header + parse_error_row + row_ord),
              "s2c r2 tsv: empty-prototype parse_error rejected");
    }
    {
        const std::string row =
            "0x0051D148\tKERNEL32.dll\tLeaveCriticalSection\t-\t__stdcall\t1\t0"
            "\t-\tlabel_mismatch\tvoid (__stdcall *Bar)(int)\n";
        check(parse(header + row + row_ord),
              "s2c r2 tsv: label_mismatch state accepted (not exit 2)");
        check(contracts.size() == 2 &&
                  contracts[0].state == ImportContractState::LabelMismatch,
              "s2c r2 tsv: label_mismatch state");
    }
    {
        const std::vector<ExpectedImport> z_expected = {
            ExpectedImport{0x0051D310u, "K.dll", false, 0, "Z"},
            ExpectedImport{0x0051D314u, "K.dll", false, 0, "V"},
        };
        const std::string z_text =
            header +
            "0x0051D310\tK.dll\tZ\tZ\t__stdcall\t0\t0\t0\tok\t"
            "void (__stdcall *Z)()\n"
            "0x0051D314\tK.dll\tV\tV\t__stdcall\t0\t0\t0\tok\t"
            "void (__stdcall *V)(void)\n";
        std::vector<EmitImportContract> z_contracts;
        std::size_t z_missing = 0;
        std::string z_error;
        check(parse_import_contracts_text(z_text, z_expected, pe_sha,
                                          &z_contracts, &z_missing, &z_error),
              "s2c r2 tsv: () and (void) zero-arg rows accepted");
        check(z_contracts.size() == 2 && z_missing == 0 &&
                  z_contracts[0].stack_slots == 0 &&
                  z_contracts[1].stack_slots == 0,
              "s2c r2 tsv: zero-arg stack slots");
    }
    {
        const std::string only_name = header + row_name;
        check(parse(only_name), "s2c r2 tsv: missing row accepted");
        check(contracts.size() == 2 && missing == 1 &&
                  contracts[1].slot_ea == 0x0051D200u &&
                  contracts[1].state == ImportContractState::NotProvided,
              "s2c r2 tsv: missing expected slot is NotProvided");
    }

    // Conflict grouping skips resolved/Multi records and keeps fallback.
    {
        std::vector<IndirectCallRecord> records;
        IndirectCallRecord a;
        a.has_abs_target = true;
        a.target_ea = 0x0051D148u;
        a.ecx = true;
        a.target_resolution = TargetResolution::Import;
        IndirectCallRecord b = a;
        b.call_ea = 0x00402010u;
        b.ecx = false;
        b.edx = true;
        records.push_back(a);
        records.push_back(b);
        check(group_indirect_conflict_slots(records).empty(),
              "s2c r2 conflict grouping: Import records skipped");
    }
    {
        std::vector<IndirectCallRecord> records;
        IndirectCallRecord a;
        a.has_abs_target = true;
        a.target_ea = 0x00700000u;
        a.ecx = true;
        a.target_resolution = TargetResolution::Unresolved;
        IndirectCallRecord b = a;
        b.call_ea = 0x00402010u;
        b.ecx = false;
        b.edx = true;
        records.push_back(a);
        records.push_back(b);
        const std::vector<guest_ea> slots =
            group_indirect_conflict_slots(records);
        check(slots.size() == 1 && slots[0] == 0x00700000u,
              "s2c r2 conflict grouping: Unresolved still conflicts");
    }
    {
        std::vector<IndirectCallRecord> records;
        IndirectCallRecord a;
        a.has_abs_target = true;
        a.target_ea = 0x0051D148u;
        a.ecx = true;
        a.target_resolution = TargetResolution::MultipleCandidates;
        IndirectCallRecord b = a;
        b.call_ea = 0x00402010u;
        b.ecx = false;
        b.edx = true;
        records.push_back(a);
        records.push_back(b);
        check(group_indirect_conflict_slots(records).empty(),
              "s2c r2 conflict grouping: MultipleCandidates skipped");
    }
    {
        std::vector<IndirectCallRecord> records;
        IndirectCallRecord a;
        a.has_abs_target = true;
        a.target_ea = 0x0051D148u;
        a.ecx = true;
        a.target_resolution = TargetResolution::GroupFunction;
        IndirectCallRecord b = a;
        b.call_ea = 0x00402010u;
        b.ecx = false;
        b.edx = true;
        b.target_resolution = TargetResolution::CodeOutsideGroups;
        records.push_back(a);
        records.push_back(b);
        check(group_indirect_conflict_slots(records).empty(),
              "s2c r2 conflict grouping: group/code records skipped");
    }
}

// Driver-side shared helper contract (TSV parsing and conflict grouping).
void guard_s2c_driver_support() {
    using body_emit_driver::group_indirect_conflict_slots;
    using body_emit_driver::parse_indirect_overrides_text;

    std::vector<IndirectOverride> overrides;
    std::string error;
    {
        const std::string line = "0x004010D5\t0\t0\t0\t0\t0\t0\t1\n";
        check(!parse_indirect_overrides_text(line, &overrides, &error),
              "s2c driver override: 8 columns rejected");
        check(error.find("expected 9") != std::string::npos,
              "s2c driver override: 8-column error names 9 fields");
    }
    {
        const std::string text =
            "call_ea\tecx\tedx\teax\tebx\tesi\tedi\tstack_args\tnote\n"
            "# comment\n"
            "0x004010D5\t1\t0\t0\t0\t0\t0\t1\t\n";
        check(parse_indirect_overrides_text(text, &overrides, &error),
              "s2c driver override: header + 9 columns accepted");
        check(overrides.size() == 1 && overrides[0].call_ea == 0x004010D5u &&
                  overrides[0].ecx && !overrides[0].edx &&
                  overrides[0].stack_args == 1 && overrides[0].note.empty(),
              "s2c driver override: empty trailing note parsed");
    }
    {
        const std::string text =
            "0x004010D5\t0\t1\t0\t1\t0\t0\t2\tmanual vtable\n";
        check(parse_indirect_overrides_text(text, &overrides, &error),
              "s2c driver override: non-empty note accepted");
        check(overrides.size() == 1 && overrides[0].edx &&
                  overrides[0].ebx && overrides[0].stack_args == 2 &&
                  overrides[0].note == "manual vtable",
              "s2c driver override: 9-column fields parsed");
    }
    {
        const std::string text =
            "0x004010D5\t0\t0\t0\t0\t0\t0\t1\t\n"
            "0x004010D5\t0\t0\t0\t0\t0\t0\t2\t\n";
        check(!parse_indirect_overrides_text(text, &overrides, &error),
              "s2c driver override: duplicate call_ea rejected");
        check(error.find("duplicate call_ea") != std::string::npos,
              "s2c driver override: duplicate error names call_ea");
    }
    {
        const std::string text =
            "0x004010D5\t2\t0\t0\t0\t0\t0\t1\t\n";
        check(!parse_indirect_overrides_text(text, &overrides, &error),
              "s2c driver override: illegal flag rejected");
        check(error.find("parameter flags") != std::string::npos,
              "s2c driver override: illegal flag error");
    }

    // Conservative conflict grouping: manual candidates and override
    // definitions both participate; identical signatures do not conflict.
    {
        std::vector<IndirectCallRecord> records;
        IndirectCallRecord manual;
        manual.call_ea = 0x00402000u;
        manual.has_abs_target = true;
        manual.target_ea = 0x0051D0D0u;
        manual.ecx = true;
        manual.status = IndirectStatus::ManualAmbiguous;
        records.push_back(manual);

        IndirectCallRecord overridden;
        overridden.call_ea = 0x00402010u;
        overridden.has_abs_target = true;
        overridden.target_ea = 0x0051D0D0u;
        overridden.status = IndirectStatus::AutoOverride;
        records.push_back(overridden);

        IndirectCallRecord same_a;
        same_a.call_ea = 0x00402020u;
        same_a.has_abs_target = true;
        same_a.target_ea = 0x0051D0E0u;
        same_a.status = IndirectStatus::AutoInferred;
        records.push_back(same_a);
        IndirectCallRecord same_b = same_a;
        same_b.call_ea = 0x00402030u;
        same_b.status = IndirectStatus::ManualAmbiguous;
        records.push_back(same_b);

        IndirectCallRecord non_abs;
        non_abs.call_ea = 0x00402040u;
        non_abs.has_abs_target = false;
        non_abs.target_ea = 0x0051D0D0u;
        records.push_back(non_abs);

        const std::vector<guest_ea> slots =
            group_indirect_conflict_slots(records);
        check(slots.size() == 1 && slots[0] == 0x0051D0D0u,
              "s2c driver conflicts: manual + override form one conflict");
    }
}

// 32e) P1b: IAT `FF 25 <disp32>` tail-jump lowering and fail-closed gates.
void guard_iat_jump_lowering() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        for (int shift = 0; shift < 32; shift += 8) {
            code.push_back(
                static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    const auto jmp_iat = [&](std::vector<u8>& code, u32 slot) {
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, slot);
    };
    const auto jmp_iat_bytes = [&](u32 slot) {
        std::vector<u8> code;
        jmp_iat(code, slot);
        return code;
    };
    const auto fail_detail = [](const EmitResult& result, guest_ea ea,
                                const char* token) {
        const ManualSpot* spot =
            find_spot(result, ea, Reason::IndirectJump);
        return spot != nullptr &&
               spot->detail.find(token) != std::string::npos;
    };

    // 1) Zero-slot pure thunk, including an unused entry register parameter.
    {
        constexpr u32 slot = 0x00500010u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnZero",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        require_no_manual(r, "iat jmp zero-slot thunk");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500010u))();"),
              "iat jmp zero-slot thunk: zero-arg call shape");
        check(r.decoded_insns == 1 && r.lowered_insns == 1,
              "iat jmp zero-slot thunk: decoded/lowered counts");
        remember("iat jmp zero-slot thunk", r.definition);
    }
    {
        constexpr u32 slot = 0x00500014u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnEcxUnused",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        require_no_manual(r, "iat jmp unused ecx param");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500014u))();"),
              "iat jmp unused ecx param: register param ignored");
        check(!has(r, "/*ecx*/"),
              "iat jmp unused ecx param: ecx not in call type");
        check(definition_signature_line(r.definition).find(
                  "std::uint32_t ecx") != std::string::npos,
              "iat jmp unused ecx param: signature keeps ecx");
        remember("iat jmp unused ecx param", r.definition);
    }

    // 2) add esp,4; jmp [IAT] tail-jmp (sub_5C3510 shape): the stack-pointer
    // adjustment discards the return address, so direct resolve_fn
    // lowering must fail closed.
    {
        constexpr u32 slot = 0x00500018u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnSwitch",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.manual = true;
        std::vector<u8> code = {0x83, 0xC4, 0x04};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp add-esp tail: no live call");
        check(has_spot_at(r, kEntry + 3, Reason::IndirectJump),
              "iat jmp add-esp tail: manual indirect_jump");
        check(fail_detail(r, kEntry + 3, "stack pointer adjusted"),
              "iat jmp add-esp tail: detail names stack adjustment");
        remember("iat jmp add-esp tail", r.definition);
    }
    // Verified standard EBP epilogue restore before the IAT tail-jump is safe.
    {
        constexpr u32 slot = 0x00500060u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnEpilogue",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        const BodyAbiFacts std_facts =
            make_facts(BodyFrameKind::StandardEbp);
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x55, 0x89, 0xE5, 0xC9};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, std_facts, abi, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "iat jmp standard epilogue");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500060u))();"),
              "iat jmp standard epilogue: call shape");
        remember("iat jmp standard epilogue", r.definition);
    }

    // 3) Pending stack argument tail-jmp (compute_push_usage must keep p0/p1).
    {
        constexpr u32 slot = 0x0050001Cu;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnOne",
                                          ImportContractState::Usable, 1));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x6A, 0x01};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "iat jmp pending arg");
        check(has(r, "std::uint32_t p0 = 0x00000001u;"),
              "iat jmp pending arg: push snapshot materialized");
        check(has(r, "return "
                     "rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(0x0050001cu))(p0);"),
              "iat jmp pending arg: forwards p0 as arg0");
        remember("iat jmp pending arg", r.definition);
    }
    {
        constexpr u32 slot = 0x00500020u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnTwo",
                                          ImportContractState::Usable, 2));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x6A, 0x01, 0x6A, 0x02};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "iat jmp two pending args");
        check(has(r, "return "
                     "rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/, std::uint32_t /*arg1*/)>("
                     "rt::rd32(0x00500020u))(p1, p0);"),
              "iat jmp two pending args: top push is arg0");
        remember("iat jmp two pending args", r.definition);
    }

    // 4) Entry thunk forwarding declared contiguous stack params.
    {
        constexpr u32 slot = 0x00500024u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnEntryTwo",
                                          ImportContractState::Usable, 2));
        EmitTargetIndex target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        abi.stack_offsets = {0, 4};
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        require_no_manual(r, "iat jmp entry stack offsets");
        check(has(r, "return "
                     "rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/, std::uint32_t /*arg1*/)>("
                     "rt::rd32(0x00500024u))(arg0, arg1);"),
              "iat jmp entry stack offsets: forwards arg0,arg1");
        check(!has(r, "/*ecx*/"),
              "iat jmp entry stack offsets: unused ecx ignored");
        remember("iat jmp entry stack offsets", r.definition);
    }
    {
        constexpr u32 slot = 0x00500028u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnEntryParams",
                                          ImportContractState::Usable, 2));
        EmitTargetIndex target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.stack_offsets = {0, 4};
        for (u32 off = 0; off < 8; off += 4) {
            BodyStackArg arg;
            arg.stack_off = off;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
        }
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        require_no_manual(r, "iat jmp entry stack params");
        check(has(r, "rt::rd32(0x00500028u))(arg0, arg1);"),
              "iat jmp entry stack params: forwards arg0,arg1");
        remember("iat jmp entry stack params", r.definition);
    }

    // 5) Fail-closed negatives: every refusal stays Reason::IndirectJump.
    // 5a) Pending count mismatch.
    {
        constexpr u32 slot = 0x00500030u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnOneSlot",
                                          ImportContractState::Usable, 1));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x6A, 0x01, 0x6A, 0x02};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp pending mismatch: no live call");
        check(has_spot_at(r, kEntry + 4, Reason::IndirectJump),
              "iat jmp pending mismatch: manual indirect_jump");
        check(fail_detail(r, kEntry + 4, "pending stack args 2 != "
                                       "tail jmp stack args 1"),
              "iat jmp pending mismatch: detail names mismatch");
        remember("iat jmp pending mismatch", r.definition);
    }
    // 5b) Entry stack offsets are not contiguous 0,4.
    {
        constexpr u32 slot = 0x00500034u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnSparse",
                                          ImportContractState::Usable, 2));
        EmitTargetIndex target = t.target();
        BodyAbiResolution abi = make_abi();
        abi.stack_offsets = {0, 8};
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp entry sparse stack: no live call");
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "iat jmp entry sparse stack: manual indirect_jump");
        check(fail_detail(r, kEntry, "not contiguous"),
              "iat jmp entry sparse stack: detail names layout");
        remember("iat jmp entry sparse stack", r.definition);
    }
    // 5c) 16-bit push width.
    {
        constexpr u32 slot = 0x00500038u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnWide",
                                          ImportContractState::Usable, 1));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x66, 0x6A, 0x01};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp 16-bit push: no live call");
        check(has_spot_at(r, kEntry + 3, Reason::IndirectJump),
              "iat jmp 16-bit push: manual indirect_jump");
        check(fail_detail(r, kEntry + 3, "width 16 != 32"),
              "iat jmp 16-bit push: detail names width");
        remember("iat jmp 16-bit push", r.definition);
    }
    // 5d) Non-Usable / missing / >16-slot contract.
    {
        constexpr u32 slot = 0x0050003Cu;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnVar",
                                          ImportContractState::VarArgs, 0));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp non-usable contract: no live call");
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "iat jmp non-usable contract: manual indirect_jump");
        check(fail_detail(r, kEntry, "contract=varargs"),
              "iat jmp non-usable contract: detail names contract state");
        remember("iat jmp non-usable contract", r.definition);
    }
    {
        constexpr u32 slot = 0x00500040u;
        GuardTargets t;
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "import contract not provided") &&
                  !has(r, "rt::resolve_fn<"),
              "iat jmp missing contract: fail closed");
        remember("iat jmp missing contract", r.definition);
    }
    {
        constexpr u32 slot = 0x00500044u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnMany",
                                          ImportContractState::Usable, 17));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(jmp_iat_bytes(slot), frameless, abi,
                                        nullptr, false, true, {}, {}, &target);
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "stack slots > 16") &&
                  !has(r, "rt::resolve_fn<"),
              "iat jmp >16 contract slots: fail closed");
        remember("iat jmp >16 contract slots", r.definition);
    }
    // 5e) contracts='-' compatibility: target_index == nullptr.
    {
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(jmp_iat_bytes(0x00500048u), frameless,
                                        abi);
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "iat jmp target_index null: manual indirect_jump");
        check(fail_detail(r, kEntry, "import contracts not provided"),
              "iat jmp target_index null: detail names missing contracts");
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp target_index null: no live call");
        remember("iat jmp target_index null", r.definition);
    }
    // 5f) Non-IAT control transfers.
    {
        const BodyAbiResolution abi = make_abi();
        GuardTargets t;
        t.imports.push_back(make_contract(0x0050004Cu, "KERNEL32.dll", "FnN",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        const EmitResult reg = emit_bytes(bytes_of({0xFF, 0xE0}), frameless,
                                          abi, nullptr, false, true, {}, {},
                                          &target);
        check(has_spot_at(reg, kEntry, Reason::IndirectJump) &&
                  !has(reg, "rt::resolve_fn<"),
              "iat jmp non-IAT reg: fail closed");
        const EmitResult mem = emit_bytes(bytes_of({0xFF, 0x60, 0x04}), frameless,
                                          abi, nullptr, false, true, {}, {},
                                          &target);
        require_no_manual(mem, "iat jmp non-IAT base+disp inferred");
        check(has(mem, "return rt::resolve_fn<std::uint32_t()>("
                       "rt::rd32(eax + 0x00000004u))();"),
              "iat jmp non-IAT base+disp: call-site inferred call");
        const EmitResult indexed = emit_bytes(
            bytes_of({0xFF, 0x24, 0x85, 0x4C, 0x00, 0x50, 0x00}), frameless,
            abi, nullptr, false, true, {}, {}, &target);
        check(has_spot_at(indexed, kEntry, Reason::IndirectJump) &&
                  !has(indexed, "rt::resolve_fn<"),
              "iat jmp non-IAT index: fail closed");
        remember("iat jmp non-IAT reg", reg.definition);
        remember("iat jmp non-IAT base", mem.definition);
        remember("iat jmp non-IAT index", indexed.definition);
    }
    // 5g) Absolute write overlapping the IAT slot.
    {
        constexpr u32 slot = 0x00500260u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnIatW",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0xC7, 0x05};
        append32(code, slot);
        append32(code, 0);
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp slot written: no live call");
        check(has_spot_at(r, kEntry + 10, Reason::IndirectJump),
              "iat jmp slot written: manual indirect_jump");
        check(fail_detail(r, kEntry + 10,
                          "absolute slot written in function"),
              "iat jmp slot written: detail names slot write");
        remember("iat jmp slot written", r.definition);
    }
    // 5h) Prefix overrides on the FF 25 form.
    {
        constexpr u32 slot = 0x00500050u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnPref",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        const BodyAbiResolution abi = make_abi();
        std::vector<u8> code = {0x3E};
        jmp_iat(code, slot);
        const EmitResult r = emit_bytes(code, frameless, abi, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "iat jmp prefixed: no live call");
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "iat jmp prefixed: manual indirect_jump");
        check(fail_detail(r, kEntry, "indirect jump not lowered"),
              "iat jmp prefixed: original fail-closed detail");
        remember("iat jmp prefixed", r.definition);
    }
}

// 32f) Task5: generalized indirect tail-jump lowering (`jmp r32` /
// `jmp [mem]` sharing the `rt::resolve_fn<Fn>` path with the FF 25 IAT form).
// Signature priority: site override -> statically resolved import / group ABI
// -> fail-closed Reason::IndirectJump manual. Caller registers are never
// guessed. Switch jump tables and every unproven form stay manual.
void guard_indirect_tail_jump_lowering() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        for (int shift = 0; shift < 32; shift += 8) {
            code.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };
    const auto fail_detail = [](const EmitResult& result, guest_ea ea,
                                const char* token) {
        const ManualSpot* spot =
            find_spot(result, ea, Reason::IndirectJump);
        return spot != nullptr &&
               spot->detail.find(token) != std::string::npos;
    };
    const auto jmp_record = [](const EmitResult& result,
                               guest_ea site) -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect_jumps) {
            if (rec.call_ea == site) return &rec;
        }
        return nullptr;
    };
    const auto zero_override = [](guest_ea site) {
        IndirectOverride ov;
        ov.call_ea = site;
        return ov;
    };

    // 1) jmp eax + explicit zero-argument u32() override (0x0048E62C shape).
    {
        IndirectOverride ov = zero_override(kEntry);
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xE0}), frameless, make_abi(), nullptr, false,
            true, std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp eax override");
        check(r.override_errors.empty(),
              "indirect tail jmp eax override: no override errors");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>(eax)();"),
              "indirect tail jmp eax override: u32() resolve_fn shape");
        check(r.indirect_jumps.size() == 1, "indirect tail jmp eax override: one record");
        const IndirectCallRecord* rec = jmp_record(r, kEntry);
        check(rec != nullptr && rec->status == IndirectStatus::AutoOverride &&
                  rec->target_kind == "reg" && !rec->ecx && !rec->eax &&
                  rec->stack_args == 0,
              "indirect tail jmp eax override: auto_override reg record");
        remember("indirect tail jmp eax override", r.definition);
    }

    // 2) jmp eax override that selects the target register is rejected.
    {
        IndirectOverride ov = zero_override(kEntry);
        ov.eax = true;
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xE0}), frameless, make_abi(), nullptr, false,
            true, std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<"),
              "indirect tail jmp target register override: no live call");
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "indirect tail jmp target register override: manual indirect_jump");
        bool found = false;
        for (const std::string& err : r.override_errors) {
            if (err.find("target register eax") != std::string::npos) found = true;
        }
        check(found, "indirect tail jmp target register override: error names eax");
        remember("indirect tail jmp target register override", r.definition);
    }

    // 3) Full 0x0048E620 shape: cmp [ecx+4],0; jnz; xor eax,eax; ret;
    //    mov eax,[ecx+8]; jmp eax -- override at the jmp site (kEntry + 12).
    {
        const std::vector<u8> body = bytes_of({
            0x83, 0x79, 0x04, 0x00,  // cmp dword ptr [ecx+4], 0
            0x75, 0x03,              // jnz +3
            0x33, 0xC0,              // xor eax, eax
            0xC3,                    // ret
            0x8B, 0x41, 0x08,        // mov eax, [ecx+8]
            0xFF, 0xE0,              // jmp eax  (kEntry + 12)
        });
        const guest_ea site = kEntry + 12;
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        abi.cleanup = CleanupOwner::Caller;
        abi.return_unconfirmed = true;
        IndirectOverride ov = zero_override(site);
        ov.note = "AGERC.DLL!_GetInstance@0 stdcall u32() via [ecx+8]";
        const EmitResult r = emit_bytes(
            body, frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "0048E620 indirect tail jmp override");
        check(!has(r, "MANUAL @0x0040100C"),
              "0048E620: jmp site is no longer manual");
        check(has(r, "eax = rt::rd32(ecx + 0x00000008u);"),
              "0048E620: mov eax,[ecx+8] lowered");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>(eax)();"),
              "0048E620: zero-arg u32 resolve_fn tail");
        check(definition_signature_line(r.definition).find(
                  "std::uint32_t guest_fn_00401000(std::uint32_t ecx)") !=
              std::string::npos,
              "0048E620: caller signature keeps its ecx parameter");
        const IndirectCallRecord* rec = jmp_record(r, site);
        check(rec != nullptr && rec->status == IndirectStatus::AutoOverride &&
                  rec->ecx == false && rec->stack_args == 0 &&
                  rec->note.find("_GetInstance@0") != std::string::npos,
              "0048E620: override note and record status");
        remember("0048E620 indirect tail jmp override", r.definition);
    }

    // 4) Same shape without an override: the shared call-site inference
    //    forwards the declared ecx entry argument through resolve_fn.
    {
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0x79, 0x04, 0x00, 0x75, 0x03, 0x33, 0xC0, 0xC3,
                      0x8B, 0x41, 0x08, 0xFF, 0xE0}),
            frameless, abi);
        require_no_manual(r, "0048E620 no override inferred");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*ecx*/)>(eax)(ecx);"),
              "0048E620 no override: call-site inferred resolve_fn");
        const IndirectCallRecord* rec = jmp_record(r, kEntry + 12);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->abi_source == TargetAbiSource::CallSiteInfer &&
                  rec->ecx && !rec->eax && rec->stack_args == 0,
              "0048E620 no override: auto-inferred record forwards ecx");
        remember("0048E620 no override inferred", r.definition);
    }

    // 5) jmp edx with two pending 32-bit pushes (top push is arg0).
    {
        IndirectOverride ov = zero_override(kEntry + 4);
        ov.stack_args = 2;
        const EmitResult r = emit_bytes(
            bytes_of({0x6A, 0x01, 0x6A, 0x02, 0xFF, 0xE2}), frameless,
            make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp pending args");
        check(has(r, "std::uint32_t p0 = 0x00000001u;") &&
                  has(r, "std::uint32_t p1 = 0x00000002u;"),
              "indirect tail jmp pending args: both snapshots materialized");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/, std::uint32_t /*arg1*/)>(edx)(p1, p0);"),
              "indirect tail jmp pending args: top push is arg0");
        const IndirectCallRecord* rec = jmp_record(r, kEntry + 4);
        check(rec != nullptr && rec->stack_args == 2 &&
                  rec->status == IndirectStatus::AutoOverride,
              "indirect tail jmp pending args: record arity 2");
        remember("indirect tail jmp pending args", r.definition);
    }

    // 6) 16-bit pending push is refused.
    {
        IndirectOverride ov = zero_override(kEntry + 3);
        ov.stack_args = 1;
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x6A, 0x01, 0xFF, 0xE2}), frameless, make_abi(),
            nullptr, false, true, std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry + 3, Reason::IndirectJump) &&
                  fail_detail(r, kEntry + 3, "width 16 != 32"),
              "indirect tail jmp 16-bit push: fail closed on width");
        remember("indirect tail jmp 16-bit push", r.definition);
    }

    // 7) More pending pushes than declared stack args is refused (no garbage
    //    stack left for the callee's ret).
    {
        IndirectOverride ov = zero_override(kEntry + 6);
        ov.stack_args = 2;
        const EmitResult r = emit_bytes(
            bytes_of({0x6A, 0x01, 0x6A, 0x02, 0x6A, 0x03, 0xFF, 0xE2}),
            frameless, make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry + 6, Reason::IndirectJump) &&
                  fail_detail(r, kEntry + 6,
                              "pending stack args 3 != tail jmp stack args 2"),
              "indirect tail jmp surplus pending: fail closed");
        remember("indirect tail jmp surplus pending", r.definition);
    }

    // 8) jmp [eax+28h] with entry-stack arg0 forwarding (frameless entry).
    {
        IndirectOverride ov = zero_override(kEntry);
        ov.stack_args = 1;
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x60, 0x28}), frameless, abi, nullptr, false,
            true, std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp entry stack");
        check(has(r, "rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(eax + 0x00000028u))(arg0);"),
              "indirect tail jmp entry stack: arg0 forwarded");
        remember("indirect tail jmp entry stack", r.definition);
    }

    // 9) jmp [eax+28h] with one pending push and a declared arity mismatch
    //    (pending mode uses the pushed snapshot p0).
    {
        IndirectOverride ov = zero_override(kEntry + 2);
        ov.stack_args = 1;
        const EmitResult r = emit_bytes(
            bytes_of({0x6A, 0x01, 0xFF, 0x60, 0x28}), frameless, make_abi(),
            nullptr, false, true, std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp mem pending arg");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(eax + 0x00000028u))(p0);"),
              "indirect tail jmp mem pending arg: p0 forwarded");
        remember("indirect tail jmp mem pending arg", r.definition);
    }

    // 10) jmp [eax] / jmp [edx] / jmp [ebx] with a zero-arg override.
    {
        const struct {
            std::vector<u8> code;
            const char* read;
            const char* label;
        } cases[] = {
            {bytes_of({0xFF, 0x20}), "rt::rd32(eax)", "jmp [eax]"},
            {bytes_of({0xFF, 0x22}), "rt::rd32(edx)", "jmp [edx]"},
            {bytes_of({0xFF, 0x23}), "rt::rd32(ebx)", "jmp [ebx]"},
        };
        for (const auto& c : cases) {
            IndirectOverride ov = zero_override(kEntry);
            const EmitResult r = emit_bytes(
                c.code, frameless, make_abi(), nullptr, false, true,
                std::span<const IndirectOverride>(&ov, 1));
            require_no_manual(r, std::string(c.label) + " override");
            const std::string call = std::string("return rt::resolve_fn<"
                                                 "std::uint32_t()>(") +
                                     c.read + ")();";
            check(has(r, call), std::string(c.label) + ": resolve_fn read shape");
            remember(c.label, r.definition);
        }
    }

    // 11) jmp [eax*4+table] is a switch jump table: always manual, even when
    //     an override names the site (no record => driver rejects the site).
    {
        IndirectOverride ov = zero_override(kEntry);
        std::vector<u8> code = {0xFF, 0x24, 0x85};
        append32(code, 0x00500000u);
        const EmitResult r = emit_bytes(
            code, frameless, make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "indexed jump table") &&
                  !has(r, "rt::resolve_fn<"),
              "indirect tail jmp switch table: always manual");
        check(r.indirect_jumps.empty(),
              "indirect tail jmp switch table: no indirect jump record");
        check(r.override_errors.empty(),
              "indirect tail jmp switch table: override ignored in analysis");
        remember("indirect tail jmp switch table", r.definition);
    }

    // 12) Plain jmp eax without an override stays manual.
    {
        const EmitResult r = emit_bytes(bytes_of({0xFF, 0xE0}), frameless,
                                        make_abi());
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "target register eax inherited") &&
                  !has(r, "rt::resolve_fn<"),
              "indirect tail jmp no override: ambiguous target stays manual");
        remember("indirect tail jmp no override", r.definition);
    }

    // 13) Non-zero ESP delta before the jmp fails closed even with override.
    {
        IndirectOverride ov = zero_override(kEntry + 3);
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xC4, 0x04, 0xFF, 0xE0}), frameless, make_abi(),
            nullptr, false, true, std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry + 3, Reason::IndirectJump) &&
                  fail_detail(r, kEntry + 3, "stack pointer adjusted"),
              "indirect tail jmp add esp: fail closed");
        remember("indirect tail jmp add esp", r.definition);
    }

    // 14) Entry-stack mode without declared contiguous stack params is refused.
    {
        IndirectOverride ov = zero_override(kEntry);
        ov.stack_args = 1;
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x60, 0x28}), frameless, make_abi(), nullptr,
            false, true, std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "entry stack"),
              "indirect tail jmp entry stack without ABI: fail closed");
        remember("indirect tail jmp entry stack without ABI", r.definition);
    }

    // 15) Override selecting an undeclared/undefined register is an error.
    {
        IndirectOverride ov = zero_override(kEntry);
        ov.ecx = true;
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xE0}), frameless, make_abi(), nullptr, false,
            true, std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry, Reason::IndirectJump),
              "indirect tail jmp unavailable register: fail closed");
        bool found = false;
        for (const std::string& err : r.override_errors) {
            if (err.find("unavailable register ecx") != std::string::npos) {
                found = true;
            }
        }
        check(found,
              "indirect tail jmp unavailable register: override error names ecx");
        remember("indirect tail jmp unavailable register", r.definition);
    }

    // 16) Declared caller register parameter is forwarded by name.
    {
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        IndirectOverride ov = zero_override(kEntry);
        ov.ecx = true;
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xE0}), frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp declared reg arg");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*ecx*/)>(eax)(ecx);"),
              "indirect tail jmp declared reg arg: ecx forwarded");
        remember("indirect tail jmp declared reg arg", r.definition);
    }

    // 17) Static group-function target via mov eax,<ea>; jmp eax (no override).
    {
        constexpr guest_ea callee_ea = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.ecx = true;
        BodyAbiResolution caller = make_abi();
        caller.ecx = true;
        GuardTargets t;
        t.abis.push_back(EmitAbiEntry{callee_ea, &callee, false});
        EmitIndex index = t.index();
        EmitTargetIndex target = t.target();
        std::vector<u8> code = {0xB8};
        append32(code, callee_ea);
        code.push_back(0xFF);
        code.push_back(0xE0);
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "indirect tail jmp static group target");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*ecx*/)>(eax)(ecx);"),
              "indirect tail jmp static group target: group ABI resolve_fn");
        const IndirectCallRecord* rec = jmp_record(r, kEntry + 5);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->target_resolution == TargetResolution::GroupFunction &&
                  rec->ecx,
              "indirect tail jmp static group target: auto record");
        remember("indirect tail jmp static group target", r.definition);

        // Return-kind mismatch fails closed.
        callee.return_kind = abi::ReturnKind::Void;
        const EmitResult bad = emit_bytes(code, frameless, caller, &index,
                                          false, true, {}, {}, &target);
        check(!has(bad, "rt::resolve_fn<") &&
                  has_spot_at(bad, kEntry + 5, Reason::IndirectJump) &&
                  fail_detail(bad, kEntry + 5, "return kind mismatch"),
              "indirect tail jmp static group target: return kind mismatch");
        remember("indirect tail jmp static group return mismatch", bad.definition);
    }

    // 18) Static absolute slot whose initial value is an import thunk pointer
    //     (FF 25 abs data slot) resolves to the import contract slot.
    {
        constexpr u32 iat_slot = 0x00500010u;
        constexpr u32 data_slot = 0x00500020u;
        constexpr u32 thunk_ea = 0x00402000u;
        GuardTargets t;
        t.imports.push_back(make_contract(iat_slot, "KERNEL32.dll", "FnAbs",
                                          ImportContractState::Usable, 0));
        t.thunks.push_back(EmitImportThunk{thunk_ea, iat_slot});
        t.abs_slots.push_back(EmitAbsSlot{data_slot, thunk_ea});
        EmitIndex index = t.index();
        EmitTargetIndex target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, data_slot);
        const EmitResult r = emit_bytes(code, frameless, make_abi(), &index,
                                        false, true, {}, {}, &target);
        require_no_manual(r, "indirect tail jmp static abs import slot");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500010u))();"),
              "indirect tail jmp static abs import slot: resolved IAT read");
        remember("indirect tail jmp static abs import slot", r.definition);
    }

    // 19) Static abs slot with an override (unresolved slot) reads the slot at
    //     runtime and checks the tag through resolve_fn.
    {
        constexpr u32 abs_slot = 0x00500060u;
        GuardTargets t;
        EmitTargetIndex target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, abs_slot);
        IndirectOverride ov = zero_override(kEntry);
        const EmitResult r = emit_bytes(
            code, frameless, make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1), {}, &target);
        require_no_manual(r, "indirect tail jmp unresolved abs slot override");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500060u))();"),
              "indirect tail jmp unresolved abs slot override: runtime read");
        remember("indirect tail jmp unresolved abs slot override", r.definition);
    }

    // 20) A dynamic target (vtable-like load) without an override reuses the
    //     shared call-site ecx inference.
    {
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x01, 0xFF, 0xE0}), frameless, abi);
        require_no_manual(r, "indirect tail jmp vtable inferred");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*ecx*/)>(eax)(ecx);"),
              "indirect tail jmp vtable: call-site inferred ecx argument");
        remember("indirect tail jmp vtable inferred", r.definition);
    }

    // 21) ebp-based memory target stays manual.
    {
        IndirectOverride ov = zero_override(kEntry);
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x65, 0x08}), frameless, make_abi(), nullptr,
            false, true, std::span<const IndirectOverride>(&ov, 1));
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  !has(r, "rt::resolve_fn<"),
              "indirect tail jmp [ebp+8]: manual");
        check(r.indirect_jumps.empty() && r.override_errors.empty(),
              "indirect tail jmp [ebp+8]: not a recognized branch record");
        remember("indirect tail jmp [ebp+8]", r.definition);
    }

    // 22) Void caller with a dynamic override cannot pick the u32 tag: manual.
    {
        BodyAbiResolution abi = make_abi();
        abi.return_kind = abi::ReturnKind::Void;
        IndirectOverride ov = zero_override(kEntry);
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xE0}), frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        check(!has(r, "rt::resolve_fn<") &&
                  has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "u32 caller return kind"),
              "indirect tail jmp void caller override: fail closed");
        remember("indirect tail jmp void caller override", r.definition);
    }

    // 23) Verified standard EBP epilogue restore before jmp eax is safe.
    {
        const BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
        IndirectOverride ov = zero_override(kEntry + 4);
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0xC9, 0xFF, 0xE0}), std_facts,
            make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1));
        require_no_manual(r, "indirect tail jmp standard epilogue");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>(eax)();"),
              "indirect tail jmp standard epilogue: resolve_fn shape");
        remember("indirect tail jmp standard epilogue", r.definition);
    }

    // 24) Intact IAT tail jump regression also produces an auto record.
    {
        constexpr u32 slot = 0x00500030u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnReg",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, slot);
        const EmitResult r = emit_bytes(code, frameless, make_abi(), nullptr,
                                        false, true, {}, {}, &target);
        require_no_manual(r, "iat tail jmp regression record");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(0x00500030u))();"),
              "iat tail jmp regression record: resolve_fn shape");
        const IndirectCallRecord* rec = jmp_record(r, kEntry);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->target_kind == "abs" && rec->target_resolution ==
                  TargetResolution::Import,
              "iat tail jmp regression record: auto import record");
        remember("iat tail jmp regression record", r.definition);
    }

    // 25) Void->Void static group tail jump: the emitted call must return
    //     explicitly; otherwise execution falls through into the next block
    //     emitted in address order (here L_0040100B).
    {
        constexpr guest_ea callee_ea = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.return_kind = abi::ReturnKind::Void;
        BodyAbiResolution caller = make_abi();
        caller.return_kind = abi::ReturnKind::Void;
        GuardTargets t;
        t.abis.push_back(EmitAbiEntry{callee_ea, &callee, false});
        EmitIndex index = t.index();
        EmitTargetIndex target = t.target();
        std::vector<u8> code = bytes_of({
            0x85, 0xC9,        // test ecx, ecx
            0x74, 0x07,        // jz +7 -> kEntry+0x0B
        });
        code.push_back(0xB8);
        append32(code, callee_ea);  // mov eax, callee_ea
        code.push_back(0xFF);
        code.push_back(0xE0);       // jmp eax @ kEntry+0x09
        code.push_back(0xB8);
        append32(code, 1u);         // mov eax, 1 (block kEntry+0x0B)
        code.push_back(0xC3);       // ret
        const EmitResult r = emit_bytes(code, frameless, caller, &index, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "indirect tail jmp void group tail");
        const std::string call = "rt::resolve_fn<void()>(eax)();";
        const std::size_t call_pos = r.definition.find(call);
        check(call_pos != std::string::npos,
              "indirect tail jmp void group tail: void resolve_fn emitted");
        const std::size_t ret_pos =
            call_pos == std::string::npos
                ? std::string::npos
                : r.definition.find("return;", call_pos);
        const std::size_t next_label =
            call_pos == std::string::npos
                ? std::string::npos
                : r.definition.find("L_0040100B:", call_pos);
        check(ret_pos != std::string::npos &&
                  (next_label == std::string::npos || ret_pos < next_label),
              "indirect tail jmp void group tail: return; before next block");
        check(has(r, "return rt::resolve_fn<void()>(eax)();") == false &&
                  has(r, call),
              "indirect tail jmp void group tail: statement form retention");
        remember("indirect tail jmp void group tail", r.definition);
    }

    // 26) An override on a static Import tail-jump site is rejected: the
    //     static IAT slot holds a real import pointer, not a resolve_fn
    //     handle, so resolve_fn(rt::rd32(slot)) would abort at runtime.
    {
        constexpr u32 slot = 0x00500034u;
        GuardTargets t;
        t.imports.push_back(make_contract(slot, "KERNEL32.dll", "FnOvr",
                                          ImportContractState::Usable, 0));
        EmitTargetIndex target = t.target();
        std::vector<u8> code;
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, slot);
        IndirectOverride ov = zero_override(kEntry);
        const EmitResult r = emit_bytes(
            code, frameless, make_abi(), nullptr, false, true,
            std::span<const IndirectOverride>(&ov, 1), {}, &target);
        check(!has(r, "rt::resolve_fn<"),
              "indirect tail jmp static import override: no resolve_fn");
        check(has_spot_at(r, kEntry, Reason::IndirectJump),
              "indirect tail jmp static import override: fail closed manual");
        bool found = false;
        for (const std::string& err : r.override_errors) {
            if (err.find("static import") != std::string::npos) found = true;
        }
        check(found,
              "indirect tail jmp static import override: override_errors names static import");
        const IndirectCallRecord* rec = jmp_record(r, kEntry);
        check(rec != nullptr && rec->status ==
                                    IndirectStatus::ManualUnsupported,
              "indirect tail jmp static import override: manual record");
        remember("indirect tail jmp static import override", r.definition);
    }
}

// 32b) P1c (S1): EhEbp consecutive-epilogue dummy `pop ecx`.
// A `pop ecx` immediately after the SEH restore `mov fs:[0], ecx` and inside
// an already-recognized Ret-terminated epilogue tail is structural. Every
// other shape stays an explicit PopWithoutPush manual spot.
void guard_eh_epilogue_pop_ecx() {
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto append_fs0_write_ecx = [](std::vector<u8>& code) {
        code.push_back(0x64);
        code.push_back(0x89);
        code.push_back(0x0D);
        for (int k = 0; k < 4; ++k) code.push_back(0x00);
    };
    std::vector<u8> prologue = bytes_of({
        0x55,                    // push ebp
        0x89, 0xE5,              // mov ebp, esp
        0x6A, 0xFF,              // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,  // push handler
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
        0x50,                    // push eax
        0x53,                    // push ebx
        0x56,                    // push esi
        0x57,                    // push edi
        0x83, 0xEC, 0x10,        // sub esp, 0x10
        0x8D, 0x4D, 0xF4,        // lea ecx, [ebp-0x0C]
    });
    append_fs0_write_ecx(prologue);  // mov fs:[0], ecx (SEH slot)
    const std::vector<u8> restore = bytes_of({
        0x8B, 0x4D, 0xF4,        // mov ecx, [ebp-0x0C]
    });
    const std::vector<u8> tail = bytes_of({
        0x59,                    // pop ecx (dummy)
        0x5F,                    // pop edi
        0x5E,                    // pop esi
        0x5B,                    // pop ebx
        0x8B, 0xE5,              // mov esp, ebp
        0x5D,                    // pop ebp
        0xC3,                    // ret
    });
    const auto join = [](std::initializer_list<std::vector<u8>> parts) {
        std::vector<u8> out;
        for (const std::vector<u8>& part : parts) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    };
    constexpr guest_ea kPopEcxEa = kEntry + 44;

    // Positive: EhEbp prologue + fs:[0] restore + dummy pop ecx + Ret tail.
    {
        std::vector<u8> code = join({prologue, restore});
        append_fs0_write_ecx(code);
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, eh, abi);
        require_no_manual(r, "eh dummy pop ecx");
        check(!has_spot_at(r, kPopEcxEa, Reason::PopWithoutPush),
              "eh dummy pop ecx: structural skip, no PopWithoutPush");
        check(r.definition.find("ecx = 0x00000000u") == std::string::npos,
              "eh dummy pop ecx: no zero placeholder assignment");
        remember("eh dummy pop ecx", r.definition);
    }

    // Negative 1: same bytes classified as a standard EBP frame.
    {
        std::vector<u8> code = join({prologue, restore});
        append_fs0_write_ecx(code);
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, standard, abi);
        check(has_spot_at(r, kPopEcxEa, Reason::PopWithoutPush),
              "eh dummy pop ecx: standard frame stays PopWithoutPush");
    }

    // Negative 2: pop ecx is read by mov eax, ecx before ret.
    {
        std::vector<u8> code = join({prologue, restore});
        append_fs0_write_ecx(code);
        const std::vector<u8> read_tail = bytes_of({
            0x59,                    // pop ecx
            0x89, 0xC8,              // mov eax, ecx
            0xC3,                    // ret
        });
        code.insert(code.end(), read_tail.begin(), read_tail.end());
        const EmitResult r = emit_bytes(code, eh, abi);
        check(has_spot_at(r, kPopEcxEa, Reason::PopWithoutPush),
              "eh dummy pop ecx: ECX read before ret stays PopWithoutPush");
    }

    // Negative 3: instruction before pop ecx is not mov fs:[0], ecx.
    {
        std::vector<u8> code = join({prologue, restore});
        code.insert(code.end(), {0x64, 0x89, 0x15, 0x00, 0x00, 0x00, 0x00});
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, eh, abi);
        check(has_spot_at(r, kPopEcxEa, Reason::PopWithoutPush),
              "eh dummy pop ecx: fs:[0] restore of edx stays PopWithoutPush");
    }

    // Negative 4: the epilogue tail ends in a tail jmp, not ret.
    {
        std::vector<u8> code = join({prologue, restore});
        append_fs0_write_ecx(code);
        std::vector<u8> jmp_tail = bytes_of({
            0x59,                    // pop ecx
            0x5F,                    // pop edi
            0x5E,                    // pop esi
            0x5B,                    // pop ebx
            0x8B, 0xE5,              // mov esp, ebp
            0x5D,                    // pop ebp
            0xFF, 0xE0,              // jmp eax (tail jmp)
        });
        code.insert(code.end(), jmp_tail.begin(), jmp_tail.end());
        const EmitResult r = emit_bytes(code, eh, abi);
        check(has_spot_at(r, kPopEcxEa, Reason::PopWithoutPush),
              "eh dummy pop ecx: tail jmp stays PopWithoutPush");
    }
}

// 32c) MSVC __SEH_prolog4 / __SEH_epilog4 frame shape. The helper owns the
// EBP frame; a `mov esp, [ebp-d]` in an unreachable SEH handler block is a
// local manual spot (frame_modified) while the normal path emits. The same
// store on a reachable path stays whole-manual fail-closed. Any stack-base
// write in an unreachable block is dead-block eliminated.
void guard_seh_prolog4_frame() {
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiResolution abi = make_abi();
    constexpr guest_ea kResetEa = kEntry + 0x18;
    const EmitResult positive = emit_bytes(bytes_of({
        0x6A, 0x08,                    // push 8
        0x68, 0x10, 0x20, 0x30, 0x40,  // push imm32
        0xE8, 0x24, 0x02, 0x0F, 0x00,  // call 0x004F1230 (__SEH_prolog4)
        0x8B, 0x45, 0xFC,              // mov eax, [ebp-4]
        0x89, 0x45, 0xFC,              // mov [ebp-4], eax
        0xE8, 0x5E, 0x02, 0x0F, 0x00,  // call 0x004F1275 (__SEH_epilog4)
        0xC3,                          // ret
        0x8B, 0x65, 0xE8,              // unreachable: mov esp, [ebp-0x18]
        0x8B, 0x45, 0xFC,              // mov eax, [ebp-4]
        0xE8, 0x52, 0x02, 0x0F, 0x00,  // call 0x004F1275 (__SEH_epilog4)
        0xC3,                          // ret
    }), eh, abi);
    check(!positive.whole_reason.has_value(),
          "seh prolog4: unreachable mov esp does not whole-manual");
    check(positive.status == EmitStatus::EmittedAuto &&
              positive.spots.empty(),
          "seh prolog4: unreachable handler block is dead-code eliminated");
    check(positive.definition.find(
              "L_" + hex_ea(kResetEa).substr(2)) == std::string::npos &&
              positive.definition.find("manual_trap") ==
                  std::string::npos,
          "seh prolog4: dead block emits neither a label nor a trap");
    check(positive.definition.find("eax = local_04;") != std::string::npos &&
              positive.definition.find("local_04 = eax;") !=
                  std::string::npos,
          "seh prolog4: normal path [ebp-4] accesses lower normally");
    check(positive.definition.find("WHOLE_MANUAL") == std::string::npos,
          "seh prolog4: no whole-manual placeholder");
    remember("seh prolog4 positive", positive.definition);

    // Negative: the mov esp,[ebp-0x18] is on the reachable entry path.
    const EmitResult reachable = emit_bytes(bytes_of({
        0x6A, 0x08,
        0x68, 0x10, 0x20, 0x30, 0x40,
        0xE8, 0x24, 0x02, 0x0F, 0x00,
        0x8B, 0x65, 0xE8,              // reachable: mov esp, [ebp-0x18]
        0xE8, 0x61, 0x02, 0x0F, 0x00,  // call 0x004F1275
        0xC3,                          // ret
    }), eh, abi);
    check(reachable.status == EmitStatus::EmittedLocalManual &&
              has_spot(reachable, Reason::FrameModified),
          "seh prolog4: reachable mov esp emits local manual frame_modified");
    check(reachable.definition.find("rt::manual_trap(") != std::string::npos &&
              reachable.definition.find("frame_modified") != std::string::npos,
          "seh prolog4: reachable mov esp emits local manual_trap");
    check(reachable.definition.find("0x0040100C") != std::string::npos,
          "seh prolog4: reachable local manual names the mov esp EA");

    // An unreachable stack-base write (mov ebp,eax) is dead-block eliminated
    // and does not fail the function with frame_modified.
    const EmitResult other_write = emit_bytes(bytes_of({
        0x6A, 0x08,
        0x68, 0x10, 0x20, 0x30, 0x40,
        0xE8, 0x24, 0x02, 0x0F, 0x00,
        0xC3,                          // ret ends the reachable path
        0x89, 0xC5,                    // unreachable: mov ebp, eax
        0xC3,                          // ret
    }), eh, abi);
    check(other_write.status == EmitStatus::EmittedAuto &&
              other_write.spots.empty() &&
              !other_write.whole_reason.has_value() &&
              other_write.definition.find("manual_trap") ==
                  std::string::npos,
          "seh prolog4: unreachable mov ebp is dead-block eliminated");
}

// 32d) MSVC __EH_prolog3* / __EH_epilog3* frame shape. The entry is
// `push imm (S); mov eax, imm32; call __EH_prolog3*`; the helper leaves ESP
// at EBP - (S + 0x1C) and preserves ECX/EDX. All four prolog3 helpers and the
// three epilog3 helpers are structural, the matching `call __EH_epilog3*;
// ret` tail is structural too, and a non-matching second instruction or a
// non-adjacent ret fails closed.
void guard_eh_prolog3_frame() {
    constexpr guest_ea kPrologHelpers[] = {
        0x004EFA56u,
        0x004EFA89u,
        0x004EFABFu,
        0x004EFAF5u,
    };
    constexpr guest_ea kEpilogHelpers[] = {
        0x004EFB2Eu,
        0x004EFB42u,
        0x004EFB51u,
    };
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiResolution abi = make_abi();
    const auto append_call = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const std::int64_t rel =
            static_cast<std::int64_t>(target) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
    };
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    const std::vector<u8> push_imm8 = bytes_of({0x6A, 0x08});
    const std::vector<u8> push_imm32 =
        bytes_of({0x68, 0x08, 0x00, 0x00, 0x00});
    const std::vector<u8> mov_eax_imm32 =
        bytes_of({0xB8, 0x11, 0x22, 0x33, 0x44});

    for (std::size_t h = 0; h < 4; ++h) {
        for (std::size_t e = 0; e < 3; ++e) {
            std::vector<u8> code = (h % 2 == 0) ? push_imm8 : push_imm32;
            code.insert(code.end(), mov_eax_imm32.begin(),
                        mov_eax_imm32.end());
            append_call(code, kPrologHelpers[h]);
            code.insert(code.end(), {0x8B, 0x45, 0xFC, 0x89, 0x45, 0xFC});
            append_call(code, kEpilogHelpers[e]);
            code.push_back(0xC3);
            const EmitResult r = emit_bytes(code, eh, abi);
            const std::string label =
                "eh prolog3 #" + std::to_string(h) + " epilog3 #" +
                std::to_string(e);
            require_no_manual(r, label);
            check(has(r, "eax = local_04;") &&
                      has(r, "local_04 = eax;"),
                  label + ": frame body accesses lower normally");
            check(r.definition.find("WHOLE_MANUAL") == std::string::npos,
                  label + ": no whole-manual placeholder");
            remember(label, r.definition);
        }
    }

    // Frame-depth regression: S=0x101 + 0x1C = 0x11D rounds to 0x120 (not the
    // SEH_prolog4 0x20 amount, which would produce 0x130). The LEA target
    // [ebp-0x10] maps to frame_buf[0x120 - 0x10] = frame_buf[0x110].
    {
        std::vector<u8> code = bytes_of({
            0x68, 0x01, 0x01, 0x00, 0x00,  // push 0x101 (S)
            0xB8, 0x11, 0x22, 0x33, 0x44,  // mov eax, imm32
        });
        append_call(code, kPrologHelpers[0]);
        code.insert(code.end(), {0x8D, 0x45, 0xF0});  // lea eax,[ebp-0x10]
        append_call(code, kEpilogHelpers[0]);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, eh, abi);
        require_no_manual(r, "eh prolog3 frame depth");
        check(has(r, "frame_buf[0x120]"),
              "eh prolog3 frame depth: S=0x101 + 0x1c rounds to 0x120");
        check(!has(r, "frame_buf[0x130]"),
              "eh prolog3 frame depth: not the SEH_prolog4 0x130");
        check(has(r, "rt::addr32(&frame_buf[0x110])"),
              "eh prolog3 frame depth: LEA maps [ebp-0x10] to 0x110");
        check(r.definition.find("FrameScope") == std::string::npos &&
                  r.definition.find("rt::frame_base()") == std::string::npos,
              "eh prolog3 frame depth: no FrameScope/frame_base");
        remember("eh prolog3 frame depth", r.definition);
    }

    // Negative: second instruction is `mov ecx, imm32`, not `mov eax, imm32`.
    {
        std::vector<u8> code = bytes_of({
            0x6A, 0x08,
            0xB9, 0x11, 0x22, 0x33, 0x44,  // mov ecx, imm32
        });
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        append_call(code, kPrologHelpers[0]);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(r, call_ea, Reason::UnknownTarget),
              "eh prolog3 negative: mov ecx, imm32 is not a prologue shape");
        check(has(r, "ecx = 0x44332211u;"),
              "eh prolog3 negative: mov ecx, imm32 lowers as a body write");
        check(!has(r, "frame_buf["),
              "eh prolog3 negative: mov ecx, imm32 has no static frame_buf");
        remember("eh prolog3 negative mov ecx", r.definition);
    }

    // Negative: call __EH_epilog3 is not immediately followed by ret.
    {
        std::vector<u8> code = push_imm8;
        code.insert(code.end(), mov_eax_imm32.begin(), mov_eax_imm32.end());
        append_call(code, kPrologHelpers[0]);
        const guest_ea epilog_call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        append_call(code, kEpilogHelpers[0]);
        code.push_back(0x90);  // nop: breaks direct adjacency with ret
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  r.spots.size() == 1 &&
                  has_spot_at(r, epilog_call_ea, Reason::UnknownTarget),
              "eh prolog3 negative: non-adjacent epilog3 ret fails closed");
        remember("eh prolog3 negative epilog not adjacent ret", r.definition);
    }
}

// 32b) S2 (pop_without_push): bounded epilogue interlude whitelist. A Ret
// tail may step over a narrow set of already-lowered instructions (return
// value writes and the GS cookie check triple) between the restored
// prologue-saved pops and `ret`. The interludes themselves stay
// non-structural; a pop whose target is read by such an interlude is
// fail-closed, and any push/ESP update/branch/frame write stops the scan.
void guard_pop_without_push_interludes() {
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiResolution abi = make_abi();
    const auto join = [](std::initializer_list<std::vector<u8>> parts) {
        std::vector<u8> out;
        for (const std::vector<u8>& part : parts) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    };
    // EhEbp prologue with `push ebx; push ecx`: both pushes are structural,
    // but save_search() hits `push ecx` at depth zero (register mismatch) for
    // a following `pop ebx`, so mark_save_pairs() cannot claim the pop. The
    // pop is structural only through the S2 interlude walk.
    const std::vector<u8> eh_scratch_prologue = bytes_of({
        0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
        0x6A, 0xFF,                          // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,        // push handler
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
        0x50,                                // push eax
        0x53, 0x51,                          // push ebx; push ecx
    });

    // Positive 1a: saved-register pop tail, then `xor eax, eax` before ret.
    {
        const std::vector<u8> code = join({eh_scratch_prologue, bytes_of({
            0x5B,                    // pop ebx
            0x31, 0xC0,              // xor eax, eax
            0xC3,                    // ret
        })});
        const EmitResult r = emit_bytes(code, eh, abi);
        require_no_manual(r, "pop interlude xor eax");
        check(!has_spot_at(r, kEntry + 20, Reason::PopWithoutPush),
              "pop interlude xor eax: pop ebx structural");
        check(r.definition.find("eax = (eax ^ eax);") != std::string::npos,
              "pop interlude xor eax: return value still lowered");
        remember("pop interlude xor eax", r.definition);
    }

    // Positive 1b: same tail with `mov eax, 1` before ret.
    {
        const std::vector<u8> code = join({eh_scratch_prologue, bytes_of({
            0x5B,                    // pop ebx
            0xB8, 0x01, 0x00, 0x00, 0x00,  // mov eax, 1
            0xC3,                    // ret
        })});
        const EmitResult r = emit_bytes(code, eh, abi);
        require_no_manual(r, "pop interlude mov eax");
        check(!has_spot_at(r, kEntry + 20, Reason::PopWithoutPush),
              "pop interlude mov eax: pop ebx structural");
        check(r.definition.find("eax = 0x00000001u;") != std::string::npos,
              "pop interlude mov eax: return value still lowered");
        remember("pop interlude mov eax", r.definition);
    }

    // Positive 2: EhEbp dummy pop ecx (after the SEH restore) plus saved
    // pops, interrupted by the GS cookie check triple before mov esp,ebp.
    {
        std::vector<u8> code = bytes_of({
            0x55,                          // push ebp
            0x89, 0xE5,                    // mov ebp, esp
            0x6A, 0xFF,                    // push -1
            0x68, 0x78, 0x56, 0x34, 0x12,  // push handler
            0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
            0x50,                          // push eax
            0x53, 0x56, 0x57,              // push ebx; push esi; push edi
            0x83, 0xEC, 0x10,              // sub esp, 0x10
            0x8D, 0x4D, 0xF4,              // lea ecx, [ebp-0x0C]
            0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,  // mov fs:[0], ecx
            0x59,                          // pop ecx (dummy)
            0x5F, 0x5E, 0x5B,              // pop edi; pop esi; pop ebx
            0x8B, 0x4D, 0xF0,              // mov ecx, [ebp-0x10]
            0x33, 0xCD,                    // xor ecx, ebp
        });
        const std::size_t call_offset = code.size();
        const guest_ea call_ea = kEntry + static_cast<guest_ea>(call_offset);
        const guest_ea helper_ea = 0x00401100u;
        const std::int64_t rel = static_cast<std::int64_t>(helper_ea) -
                                 static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);  // call helper
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});  // mov esp,ebp; pop ebp; ret
        BodyAbiResolution helper_abi = make_abi();
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{helper_ea, &helper_abi, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r = emit_bytes(code, eh, abi, &index);
        require_no_manual(r, "pop interlude gs cookie");
        check(!has_spot_at(r, kEntry + 34, Reason::PopWithoutPush),
              "pop interlude gs cookie: dummy pop ecx structural");
        check(!has_spot_at(r, kEntry + 37, Reason::PopWithoutPush),
              "pop interlude gs cookie: saved pop ebx structural");
        check(r.definition.find("guest_fn_00401100()") != std::string::npos,
              "pop interlude gs cookie: cookie call still lowered");
        remember("pop interlude gs cookie", r.definition);
    }

    // Negative 1: an interlude reads the register a saved pop would restore.
    // The extra prologue `push ecx` makes the save-pair scan fail closed, so
    // the pop must be lowered from its pending push (ebx = p0).
    {
        const std::vector<u8> head = bytes_of({
            0x55, 0x89, 0xE5,        // push ebp; mov ebp, esp
            0x53,                    // push ebx (recognized prologue save)
            0x51,                    // push ecx (scratch; breaks save pairing)
        });
        const std::vector<u8> code = join({head, bytes_of({
            0x5B,                    // pop ebx
            0x89, 0xD8,              // mov eax, ebx
            0xC3,                    // ret
        })});
        const EmitResult r = emit_bytes(code, standard, abi);
        check(r.definition.find("ebx = p0;") != std::string::npos,
              "pop interlude read: pop ebx is not structural");
        check(r.definition.find("p0 = ecx;") != std::string::npos,
              "pop interlude read: pending push still lowered");
        remember("pop interlude read", r.definition);
    }

    // Negative 2 (push / add esp / jcc): these instructions stop the
    // backwards scan, so the saved pop is not marked structural. The same
    // prologue desync keeps the save-pair scan from claiming it.
    {
        const std::vector<u8> head = bytes_of({
            0x55, 0x89, 0xE5, 0x53, 0x51,  // push ebp; mov ebp,esp; push ebx; push ecx
            0x5B,                          // pop ebx
        });
        const auto check_stops = [&](const std::vector<u8>& interlude,
                                     const char* label) {
            const std::vector<u8> code =
                join({head, interlude, bytes_of({0xC3})});
            const EmitResult r = emit_bytes(code, standard, abi);
            check(r.definition.find("ebx = p0;") != std::string::npos,
                  std::string("pop interlude stop ") + label +
                      ": pop ebx stays lowered");
        };
        check_stops(bytes_of({0x50}), "push");           // push eax
        check_stops(bytes_of({0x83, 0xC4, 0x04}), "add esp");  // add esp, 4
        check_stops(bytes_of({0x74, 0x00}), "jcc");      // je $+2
    }

    // Negative 2 (ESP/EBP write): the write is not an interlude, and the
    // whole function stays fail-closed at frame_check.
    {
        const std::vector<u8> head = bytes_of({
            0x55, 0x89, 0xE5, 0x53, 0x51,
            0x5B,                          // pop ebx
        });
        const std::vector<u8> esp_write = join({head, bytes_of({
            0x89, 0xC4,                    // mov esp, eax
            0xC3,
        })});
        const EmitResult re = emit_bytes(esp_write, standard, abi);
        check(re.status == EmitStatus::EmittedLocalManual &&
                  has_spot(re, Reason::FrameModified),
              "pop interlude stop esp write: FrameModified local");
        const std::vector<u8> ebp_write = join({head, bytes_of({
            0x89, 0xC5,                    // mov ebp, eax
            0xC3,
        })});
        const EmitResult rb = emit_bytes(ebp_write, standard, abi);
        check(rb.status == EmitStatus::EmittedLocalManual &&
                  has_spot(rb, Reason::FrameModified),
              "pop interlude stop ebp write: FrameModified local");
    }

    // Negative 3: the pop target is not in prologue_saved and is not ebp.
    {
        const std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,        // push ebp; mov ebp, esp
            0x53,                    // push ebx
            0x5A,                    // pop edx (not saved, not ebp)
            0x5B,                    // pop ebx
            0xC3,                    // ret
        });
        const EmitResult r = emit_bytes(code, standard, abi);
        check(has_spot_at(r, kEntry + 4, Reason::PopWithoutPush),
              "pop interlude target: pop edx stays PopWithoutPush");
    }
}

// 32b3) Caller-cleanup `pop r32`: a live direct CleanupOwner::Caller call
// leaves the snapshots of its consumed 32-bit stack slots available to plain
// `pop r32` instructions later in the same block. The retained stack is
// invalidated by a push, another call, a stack adjustment, a manual mark, or
// a block boundary; callee cleanup, non-live/indirect calls and exhausted
// slots stay fail-closed PopWithoutPush.
void guard_cross_block_save_and_scalar_forms() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();

    // 1) push esi (save-like) before a loop, loop body, pop esi after loop:
    //    0x00401000: push esi          (56)
    //    0x00401001: xor eax, eax      (31 C0)
    //  loop:
    //    0x00401003: inc eax           (40)
    //    0x00401004: cmp eax, 3        (83 F8 03)
    //    0x00401007: jl loop           (7C FA -> -6 -> 0x00401003)
    //    0x00401009: pop esi           (5E)
    //    0x0040100A: ret               (C3)
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x56, 0x31, 0xC0, 0x40, 0x83, 0xF8, 0x03, 0x7C, 0xFA,
                      0x5E, 0xC3}),
            frameless, abi);
        check(r.spots.empty(), "save_like across loop: no manual spots");
    }

    // 2) imul r16, r16 (66 0F AF C1; C3) -> preserves upper 16 bits of eax.
    {
        const EmitResult r =
            emit_bytes(bytes_of({0x66, 0x0F, 0xAF, 0xC1, 0xC3}), frameless, abi);
        check(r.spots.empty(), "imul r16, r16: no manual spots");
        check(r.definition.find("0xffff0000u") != std::string::npos,
              "imul r16, r16: preserves upper 16 bits");
    }

    // 3) movzx r16, byte ptr [ecx] (66 0F B6 01; C3)
    {
        const EmitResult r =
            emit_bytes(bytes_of({0x66, 0x0F, 0xB6, 0x01, 0xC3}), frameless, abi);
        check(r.spots.empty(), "movzx r16, byte ptr [ecx]: no manual spots");
        check(r.definition.find("0xffff0000u") != std::string::npos,
              "movzx r16, byte ptr [ecx]: preserves upper 16 bits");
    }

    // 4) movsx r16, byte ptr [ecx] (66 0F BE 01; C3)
    {
        const EmitResult r =
            emit_bytes(bytes_of({0x66, 0x0F, 0xBE, 0x01, 0xC3}), frameless, abi);
        check(r.spots.empty(), "movsx r16, byte ptr [ecx]: no manual spots");
        check(r.definition.find("0xffff0000u") != std::string::npos,
              "movsx r16, byte ptr [ecx]: preserves upper 16 bits");
    }

    // 5) rol r8, imm (C0 C0 03; C3) -> preserves upper 24 bits of eax.
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xC0, 0xC0, 0x03, 0xC3}), frameless, abi);
        check(r.spots.empty(), "rol r8, imm: no manual spots");
        check(r.definition.find("0xffffff00u") != std::string::npos,
              "rol r8, imm: preserves upper 24 bits");
    }
}

void guard_caller_cleanup_pop_r32() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller_abi = make_abi();
    const guest_ea callee_ea = 0x00401100u;
    std::vector<EmitImportThunk> imports;
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto push_imm8 = [](std::vector<u8>& code, unsigned value) {
        code.push_back(0x6A);
        code.push_back(static_cast<u8>(value));
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE8);
        append32(code, static_cast<u32>(target - next));
    };
    const auto jmp_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE9);
        append32(code, static_cast<u32>(target - next));
    };
    const auto make_callee = [](u32 slots, CleanupOwner cleanup) {
        BodyAbiResolution callee = make_abi();
        callee.cleanup = cleanup;
        callee.ret_imm_bytes =
            cleanup == CleanupOwner::Callee
                ? static_cast<u16>(slots * 4u)
                : 0;
        for (u32 k = 0; k < slots; ++k) {
            callee.stack_offsets.push_back(k * 4u);
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            callee.stack_params.push_back(arg);
        }
        return callee;
    };
    const auto make_index = [&](BodyAbiResolution* callee,
                                std::vector<EmitAbiEntry>& entries) {
        entries = {EmitAbiEntry{callee_ea, callee, false}};
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        return index;
    };

    // Positive 1: live cdecl call with one stack slot, then pop ecx.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x2A);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.push_back(0x59);  // pop ecx
        code.push_back(0xC3);  // ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup single pop ecx");
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush),
              "caller cleanup single pop ecx: no PopWithoutPush");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "caller cleanup single pop ecx: ecx takes the pushed snapshot");
        remember("caller cleanup single pop ecx", r.definition);
    }

    // Positive 2: two-slot cdecl call, consecutive pops drain top to bottom.
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        push_imm8(code, 0x22);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x5A, 0xC3});  // pop ecx; pop edx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup multi pop ecx edx");
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush) &&
                  !has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off + 1),
                               Reason::PopWithoutPush),
              "caller cleanup multi pop: both pops lowered");
        const std::size_t first = r.definition.find("ecx = p1;");
        const std::size_t second = r.definition.find("edx = p0;");
        check(first != std::string::npos && second != std::string::npos &&
                  first < second,
              "caller cleanup multi pop: first pop takes the last push");
        remember("caller cleanup multi pop", r.definition);
    }

    // Positive 3: the AGE shape with two consecutive `pop ecx` (same reg).
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x14);
        push_imm8(code, 0x01);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x59, 0xC3});  // pop ecx; pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup consecutive pop ecx");
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush) &&
                  !has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off + 1),
                               Reason::PopWithoutPush),
              "caller cleanup consecutive pop ecx: both pops lowered");
        check(r.definition.find("ecx = p1;") != std::string::npos &&
                  r.definition.find("ecx = p0;") != std::string::npos,
              "caller cleanup consecutive pop ecx: both snapshots assigned");
        remember("caller cleanup consecutive pop ecx", r.definition);
    }

    // Positive 3b: two consecutive cdecl calls, each with one argument, and a
    // delayed pop ecx pair. The cleanup slots are a persistent stack below
    // pending: the second call's argument push does not discard the first
    // call's cleanup slot, and the two pops drain top (p1) then bottom (p0).
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        push_imm8(code, 0x22);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x59, 0xC3});  // pop ecx; pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup consecutive calls delayed pop");
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush) &&
                  !has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off + 1),
                               Reason::PopWithoutPush),
              "caller cleanup consecutive calls delayed pop: both pops lowered");
        const std::size_t first = r.definition.find("ecx = p1;");
        const std::size_t second = r.definition.find("ecx = p0;");
        check(first != std::string::npos && second != std::string::npos &&
                  first < second,
              "caller cleanup consecutive calls delayed pop: LIFO order");
        remember("caller cleanup consecutive calls delayed pop", r.definition);
    }

    // Negative 1: callee-cleanup must not leave a caller-cleanup stack.
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Callee);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        push_imm8(code, 0x22);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x59, 0xC3});
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "caller cleanup callee-cleanup: call is live");
        check(has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                          Reason::PopWithoutPush) &&
                  has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off + 1),
                              Reason::PopWithoutPush),
              "caller cleanup callee-cleanup: both pops fail closed");
        remember("caller cleanup callee-cleanup", r.definition);
    }

    // Negative 2: one caller-cleanup slot, second pop exceeds the stack.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x59, 0xC3});
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush),
              "caller cleanup overrun: first pop lowered");
        check(has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off + 1),
                          Reason::PopWithoutPush),
              "caller cleanup overrun: beyond-slot pop fails closed");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "caller cleanup overrun: first pop takes its snapshot");
        remember("caller cleanup overrun", r.definition);
    }

    // Negative 3: a non-live (gated) direct call cannot own cleanup slots.
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0xC3});
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, kEntry + 2, Reason::CallArgsMismatch),
              "caller cleanup non-live: call is gated");
        check(has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                          Reason::PopWithoutPush),
              "caller cleanup non-live: pop fails closed");
        remember("caller cleanup non-live", r.definition);
    }

    // Positive 4: the caller-cleanup pop is in another block. The pop target
    // (ecx) is dead after the pop, so the slot crosses the block boundary as a
    // pure stack cleanup discard.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size() + 5;
        jmp_direct(code, kEntry + static_cast<guest_ea>(pop_off));
        code.insert(code.end(), {0x59, 0xC3});  // pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup cross-block dead target");
        check(r.definition.find("guest_fn_00401100(") != std::string::npos,
              "caller cleanup cross-block: call is live");
        check(!has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                           Reason::PopWithoutPush),
              "caller cleanup cross-block: dead-target pop lowered");
        check(r.definition.find("caller-cleanup discard") !=
                  std::string::npos,
              "caller cleanup cross-block: dead value discarded");
        remember("caller cleanup cross-block", r.definition);
    }

    // Negative 4b: the cross-block pop target is read before any rewrite, so
    // the slot must not be discarded.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t pop_off = code.size() + 5;
        jmp_direct(code, kEntry + static_cast<guest_ea>(pop_off));
        code.insert(code.end(), {0x59, 0x89, 0xC8, 0xC3});  // pop ecx; mov eax,ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, kEntry + static_cast<guest_ea>(pop_off),
                          Reason::PopWithoutPush),
              "caller cleanup cross-block live target: pop fails closed");
        check(r.definition.find("caller-cleanup discard") ==
                  std::string::npos,
              "caller cleanup cross-block live target: no discard emitted");
        remember("caller cleanup cross-block live target", r.definition);
    }

    // Positive 6: a push after the call sits above the retained cleanup
    // stack. Pops consume pending first and then continue into the older
    // caller-cleanup slots (the cleanup stack is persistent under pending).
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        push_imm8(code, 0x22);
        call_direct(code, callee_ea);
        push_imm8(code, 0x33);
        const std::size_t pop_off = code.size();
        code.insert(code.end(), {0x59, 0x59, 0xC3});
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup push keeps cleanup");
        check(r.definition.find("ecx = p2;") != std::string::npos &&
                  r.definition.find("ecx = p1;") != std::string::npos,
              "caller cleanup push keeps cleanup: first pop takes the new "
              "push, second pop the older cleanup slot");
        remember("caller cleanup push keeps cleanup", r.definition);
    }

    // Positive 5: two predecessors reach a join with one caller-cleanup slot
    // each (from different pushes). All reachable predecessor exits agree on
    // the slot count and the joined pop target ecx is dead, so the slot can be
    // consumed as a discard. This is the __setenvp (0x00503F1E) shape.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        code.insert(code.end(), {0x85, 0xC0});  // test eax, eax
        code.push_back(0x75);                   // jne branch block
        const std::size_t jne_rel_pos = code.size();
        code.push_back(0x00);
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t jmp_pos = code.size();
        code.push_back(0xE9);                   // jmp join
        for (int k = 0; k < 4; ++k) code.push_back(0);
        const guest_ea branch_ea =
            kEntry + static_cast<guest_ea>(code.size());
        code[jne_rel_pos] = static_cast<u8>(
            branch_ea - (kEntry + static_cast<guest_ea>(jne_rel_pos) + 1));
        push_imm8(code, 0x22);
        call_direct(code, callee_ea);
        const guest_ea join_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const u32 rel = static_cast<u32>(
            join_ea - (kEntry + static_cast<guest_ea>(jmp_pos) + 5));
        for (int k = 0; k < 4; ++k) {
            code[jmp_pos + 1 + k] =
                static_cast<u8>((rel >> (8 * k)) & 0xFFu);
        }
        code.insert(code.end(), {0x59, 0xC3});  // join: pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup join dead discard");
        check(!has_spot_at(r, join_ea, Reason::PopWithoutPush),
              "caller cleanup join dead discard: joined pop lowered");
        check(r.definition.find("caller-cleanup discard") !=
                  std::string::npos,
              "caller cleanup join dead discard: joined value discarded");
        remember("caller cleanup join dead discard", r.definition);
    }

    // Negative 6: the two predecessors disagree on the caller-cleanup slot
    // count (one vs zero). The join must not propagate either stack, so the
    // joined pop fails closed with PopWithoutPush.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        code.insert(code.end(), {0x85, 0xC0});  // test eax, eax
        code.push_back(0x75);                   // jne unbalanced block
        const std::size_t jne_rel_pos = code.size();
        code.push_back(0x00);
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        const std::size_t jmp_pos = code.size();
        code.push_back(0xE9);                   // jmp join
        for (int k = 0; k < 4; ++k) code.push_back(0);
        const guest_ea branch_ea =
            kEntry + static_cast<guest_ea>(code.size());
        code[jne_rel_pos] = static_cast<u8>(
            branch_ea - (kEntry + static_cast<guest_ea>(jne_rel_pos) + 1));
        code.insert(code.end(), {0x33, 0xC0});  // xor eax, eax (no cleanup)
        const guest_ea join_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const u32 rel = static_cast<u32>(
            join_ea - (kEntry + static_cast<guest_ea>(jmp_pos) + 5));
        for (int k = 0; k < 4; ++k) {
            code[jmp_pos + 1 + k] =
                static_cast<u8>((rel >> (8 * k)) & 0xFFu);
        }
        code.insert(code.end(), {0x59, 0xC3});  // join: pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, join_ea, Reason::PopWithoutPush),
              "caller cleanup unbalanced join: pop fails closed");
        check(r.definition.find("caller-cleanup discard") ==
                  std::string::npos,
              "caller cleanup unbalanced join: no discard emitted");
        remember("caller cleanup unbalanced join", r.definition);
    }

    // Negative 7: the block-tail `jne` sits at the end of the instruction
    // range, so its fallthrough has no decoded block and the emitter lowers
    // it to `emit_fallthrough()`'s implicit `return eax`. The visible branch
    // target overwrites eax; ignoring that implicit return would call the
    // `pop eax` dead and discard it, returning the call result instead of the
    // popped stack value. The dead-value proof must fail closed.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        push_imm8(code, 0x11);
        call_direct(code, callee_ea);
        jmp_direct(code, kEntry + 0x0012u);  // jmp B
        // K: mov eax, 0; ret  (overwrites the pop target)
        code.insert(code.end(), {0xB8, 0x00, 0x00, 0x00, 0x00, 0xC3});
        // B: pop eax; test ecx, ecx; jne K  (last instruction in the range)
        code.insert(code.end(), {0x58, 0x85, 0xC9, 0x75, 0xF5});
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, kEntry + 0x0012u, Reason::PopWithoutPush),
              "caller cleanup implicit fallthrough return: pop eax fails "
              "closed");
        check(r.definition.find("caller-cleanup discard") ==
                  std::string::npos,
              "caller cleanup implicit fallthrough return: no discard emitted");
        remember("caller cleanup implicit fallthrough return", r.definition);
    }

    // Positive 8: two predecessors each push a 32-bit arg and jump to a join
    // block whose Phi slot feeds a live direct cdecl 1-arg call followed by
    // `pop ecx; ret`. The caller-cleanup slot preserves the Phi identity so
    // `pop ecx` emits `ecx = pj_<join>_0;` directly instead of trapping as
    // `pop_without_push` or relying on `register_dead_after`.
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller);
        std::vector<EmitAbiEntry> entries;
        const EmitIndex index = make_index(&callee, entries);
        std::vector<u8> code;
        // 00: test eax, eax
        code.insert(code.end(), {0x85, 0xC0});
        // 02: je pred_b (rel8 patched below)
        const std::size_t je_pos = code.size();
        code.insert(code.end(), {0x74, 0x00});
        // 04: pred_a: push 0x11; jmp join (rel8 patched below)
        push_imm8(code, 0x11);
        const std::size_t jmp_pos = code.size();
        code.insert(code.end(), {0xEB, 0x00});
        // pred_b: push 0x22
        const std::size_t pred_b_pos = code.size();
        code[je_pos + 1] = static_cast<u8>(pred_b_pos - (je_pos + 2));
        push_imm8(code, 0x22);
        // join: call callee; pop ecx; ret
        const std::size_t join_pos = code.size();
        code[jmp_pos + 1] = static_cast<u8>(join_pos - (jmp_pos + 2));
        const std::string phi_name =
            "pj_" +
            [&] {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%08X",
                              static_cast<unsigned>(
                                  kEntry + static_cast<guest_ea>(join_pos)));
                return std::string(buf);
            }() +
            "_0";
        call_direct(code, callee_ea);
        code.insert(code.end(), {0x59, 0xC3});  // pop ecx; ret
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "caller cleanup phi arg pop r32");
        check(r.definition.find("pop_without_push") == std::string::npos,
              "caller cleanup phi arg pop r32: no pop_without_push");
        check(r.definition.find("manual_trap") == std::string::npos,
              "caller cleanup phi arg pop r32: no manual_trap");
        check(r.definition.find("guest_fn_00401100(" + phi_name + ")") !=
                  std::string::npos,
              "caller cleanup phi arg pop r32: call passes phi arg");
        check(r.definition.find("ecx = " + phi_name + ";") !=
                  std::string::npos,
              "caller cleanup phi arg pop r32: pop emits exact phi value");
        remember("caller cleanup phi arg pop r32", r.definition);
    }
}

// 32b2) GS stack-cookie pairing: the MSVC /GS prologue triple
// `mov r32,[abs]; xor r32,ebp; mov [ebp+neg],r32` and the paired epilogue
// check `mov ecx,[ebp+neg]; xor ecx,ebp; call helper` are marked structural
// together. The absolute cookie global is never hard-coded, the epilogue may
// have saved-register pops / return-value writes between the three parts, and
// the cookie slot must not be read or address-taken by any other instruction
// (fail-closed otherwise).
void guard_gs_cookie_pairing() {
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiResolution abi = make_abi();
    const guest_ea helper_ea = 0x00401100u;
    const std::vector<u8> prologue = bytes_of({
        0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
        0x83, 0xEC, 0x08,                    // sub esp, 8
        0xA1, 0x68, 0x9A, 0x55, 0x00,        // mov eax, [0x00559A68]
        0x33, 0xC5,                          // xor eax, ebp
        0x89, 0x45, 0xFC,                    // mov [ebp-4], eax
    });
    const auto append_call = [&](std::vector<u8>& code) {
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const std::int64_t rel =
            static_cast<std::int64_t>(helper_ea) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
    };
    const auto join = [](std::initializer_list<std::vector<u8>> parts) {
        std::vector<u8> out;
        for (const std::vector<u8>& part : parts) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    };
    BodyAbiResolution helper_abi = make_abi();
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{helper_ea, &helper_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const auto no_gs = [](const EmitResult& r) {
        return r.definition.find("FrameScope") == std::string::npos &&
               r.definition.find("rt::frame_base()") == std::string::npos &&
               r.definition.find("00559a68") == std::string::npos &&
               r.definition.find("guest_fn_00401100(") == std::string::npos;
    };

    // Positive 1: StandardEbp GS prologue + `push ebx` + a remaining local
    // `[ebp-8]` + paired epilogue check. The cookie slot is not part of the
    // promoted local set; `local_08` is.
    {
        std::vector<u8> code = prologue;
        code.insert(code.end(), {0x53,                     // push ebx
                                 0x8B, 0x45, 0xF8,         // mov eax,[ebp-8]
                                 0x89, 0x45, 0xF8,         // mov [ebp-8],eax
                                 0x5B,                     // pop ebx
                                 0x8B, 0x4D, 0xFC,         // mov ecx,[ebp-4]
                                 0x33, 0xCD});              // xor ecx,ebp
        append_call(code);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});  // mov esp,ebp; pop ebp; ret
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        require_no_manual(r, "gs cookie positive 1");
        check(no_gs(r), "gs cookie positive 1: no GS lowering / frame_base");
        check(r.definition.find("std::uint32_t local_08 = 0;") !=
                  std::string::npos,
              "gs cookie positive 1: local_08 promoted");
        check(r.definition.find("local_08 = ") != std::string::npos,
              "gs cookie positive 1: local_08 lowered");
        check(!has_spot(r, Reason::PopWithoutPush),
              "gs cookie positive 1: push/pop ebx paired");
        remember("gs cookie positive 1", r.definition);
    }

    // Positive 2: the 0x00420910 shape, with `pop edi` between `mov` and
    // `xor` and `pop esi` between `xor` and `call`.
    {
        std::vector<u8> code = prologue;
        code.insert(code.end(), {0x56, 0x57,              // push esi; push edi
                                 0x8B, 0x45, 0xF8,        // mov eax,[ebp-8]
                                 0x89, 0x45, 0xF8,        // mov [ebp-8],eax
                                 0x8B, 0x4D, 0xFC,        // mov ecx,[ebp-4]
                                 0x5F,                    // pop edi
                                 0x33, 0xCD,              // xor ecx,ebp
                                 0x5E});                  // pop esi
        append_call(code);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        require_no_manual(r, "gs cookie positive 2");
        check(no_gs(r), "gs cookie positive 2: no GS lowering / frame_base");
        check(r.definition.find("std::uint32_t local_08 = 0;") !=
                  std::string::npos,
              "gs cookie positive 2: local_08 promoted");
        check(r.definition.find("edi = 0;") != std::string::npos &&
                  r.definition.find("esi = 0;") != std::string::npos,
              "gs cookie positive 2: interleaved pops structural");
        remember("gs cookie positive 2", r.definition);
    }

    // Positive 3: EhEbp SEH prologue with the GS cookie triple, paired with
    // the EBP-form epilogue check after the SEH restore. Both halves are
    // structural (the old behavior skipped the prologue but lowered the
    // check).
    {
        std::vector<u8> code = bytes_of({
            0x55,                          // push ebp
            0x89, 0xE5,                    // mov ebp, esp
            0x6A, 0xFF,                    // push -1
            0x68, 0x78, 0x56, 0x34, 0x12,  // push handler
            0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
            0x50,                          // push eax
            0x53, 0x56, 0x57,              // push ebx; push esi; push edi
            0x83, 0xEC, 0x10,              // sub esp, 0x10
            0xA1, 0x68, 0x9A, 0x55, 0x00,  // mov eax, [0x00559A68]
            0x33, 0xC5,                    // xor eax, ebp
            0x89, 0x45, 0xF0,              // mov [ebp-0x10], eax
            0x8D, 0x4D, 0xF4,              // lea ecx, [ebp-0x0C]
            0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,  // mov fs:[0], ecx
            0x59,                          // pop ecx (dummy)
            0x5F, 0x5E, 0x5B,              // pop edi; pop esi; pop ebx
            0x8B, 0x4D, 0xF0,              // mov ecx, [ebp-0x10]
            0x33, 0xCD,                    // xor ecx, ebp
        });
        append_call(code);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});
        const EmitResult r = emit_bytes(code, eh, abi, &index);
        require_no_manual(r, "gs cookie positive 3 eh");
        check(no_gs(r), "gs cookie positive 3 eh: no GS lowering / frame_base");
        check(r.definition.find("guest_fn_00401100(") ==
                  std::string::npos,
              "gs cookie positive 3 eh: check stays structural");
        remember("gs cookie positive 3 eh", r.definition);
    }

    // Negative 1: only the epilogue check, no paired prologue GS cookie.
    // The old epilogue-interlude path may still lower the call; it must not
    // become structural.
    {
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
            0x83, 0xEC, 0x04,                    // sub esp, 4
            0xB8, 0x01, 0x00, 0x00, 0x00,        // mov eax, 1
            0x89, 0x45, 0xFC,                    // mov [ebp-4], eax
            0x8B, 0x4D, 0xFC,                    // mov ecx, [ebp-4]
            0x33, 0xCD,                          // xor ecx, ebp
        });
        append_call(code);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        check(r.definition.find("guest_fn_00401100(") !=
                  std::string::npos,
              "gs cookie negative no prologue: call stays lowered");
        check(r.definition.find("rt::addr32(frame_buf + ") != std::string::npos,
              "gs cookie negative no prologue: xor ecx,ebp stays lowered");
        remember("gs cookie negative no prologue", r.definition);
    }

    // Negative 2: the cookie slot is read by business logic (not the check),
    // so neither the prologue nor the epilogue may be structural.
    {
        std::vector<u8> code = prologue;
        code.insert(code.end(), {0x53,                     // push ebx
                                 0x8B, 0x55, 0xFC,         // mov edx,[ebp-4]
                                 0x8B, 0x45, 0xF8,         // mov eax,[ebp-8]
                                 0x89, 0x45, 0xF8,         // mov [ebp-8],eax
                                 0x5B,                     // pop ebx
                                 0x8B, 0x4D, 0xFC,         // mov ecx,[ebp-4]
                                 0x33, 0xCD});              // xor ecx,ebp
        append_call(code);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        check(r.definition.find("00559a68") != std::string::npos,
              "gs cookie negative slot read: prologue stays lowered");
        check(r.definition.find("guest_fn_00401100(") !=
                  std::string::npos,
              "gs cookie negative slot read: call stays lowered");
        remember("gs cookie negative slot read", r.definition);
    }
}

// 32b4) Prologue straight-line scan / split GS cookie epilogue:
// - ordinary non-stack instructions between the frame setup and the first
//   branch/call do not end the StandardEbp prologue scan, so later
//   push ebx/esi/edi are still recognized as save pushes;
// - a register written before `push r` is an argument push, not a save push;
// - an epilogue GS cookie check split by callee-saved pops and harmless
//   stack-neutral interludes still pairs the restore pops structurally.
void guard_prologue_epilogue_scan_extensions() {
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const guest_ea helper_ea = 0x00401100u;
    const auto append_call = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const std::int64_t rel =
            static_cast<std::int64_t>(target) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
    };

    // Positive 1: ordinary loads / moves are interleaved between the save
    // pushes (but never write ebx/esi/edi before their save push).
    {
        const std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x10,              // sub esp, 0x10
            0x8B, 0x45, 0xF8,              // mov eax, [ebp-8]
            0x53,                          // push ebx (save)
            0x8B, 0x55, 0xF4,              // mov edx, [ebp-0xc]
            0x56,                          // push esi (save)
            0xB9, 0x01, 0x00, 0x00, 0x00,  // mov ecx, 1
            0x57,                          // push edi (save)
            0x8B, 0x45, 0xF0,              // mov eax, [ebp-0x10]
            0x5F, 0x5E, 0x5B,              // pop edi; pop esi; pop ebx
            0x8B, 0xE5, 0x5D, 0xC3,        // mov esp,ebp; pop ebp; ret
        });
        const EmitResult r = emit_bytes(code, standard, abi);
        require_no_manual(r, "prologue interleaved save pushes");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos &&
                  r.definition.find("\n    esi = 0;\n") != std::string::npos &&
                  r.definition.find("\n    edi = 0;\n") != std::string::npos,
              "prologue interleaved save pushes: all restore pops structural");
        check(r.definition.find("std::uint32_t p") == std::string::npos,
              "prologue interleaved save pushes: no pending snapshots");
        remember("prologue interleaved save pushes", r.definition);
    }

    // Negative 1: `mov ebx, eax; push ebx` is an argument push because ebx
    // was written first. The call must receive its one stack argument.
    {
        BodyAbiResolution callee = make_abi();
        callee.cleanup = CleanupOwner::Caller;
        callee.ret_imm_bytes = 0;
        callee.return_kind = ReturnKind::U32;
        BodyStackArg arg;
        arg.stack_off = 0;
        arg.width_bits = 32;
        callee.stack_params = {arg};
        callee.stack_offsets = {0};
        std::vector<EmitAbiEntry> entries = {
            EmitAbiEntry{helper_ea, &callee, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,        // push ebp; mov ebp, esp
            0x83, 0xEC, 0x10,        // sub esp, 0x10
            0x89, 0xC3,              // mov ebx, eax (writes ebx first)
            0x53,                    // push ebx (argument, not save)
        });
        append_call(code, helper_ea);
        code.insert(code.end(), {0x83, 0xC4, 0x04,        // add esp, 4
                                 0x8B, 0xE5, 0x5D, 0xC3});  // epilogue
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        require_no_manual(r, "prologue argument push after write");
        check(r.definition.find("guest_fn_00401100(p0)") !=
                  std::string::npos,
              "prologue argument push after write: call receives push tx");
        check(r.definition.find("\n    ebx = 0;\n") == std::string::npos,
              "prologue argument push after write: not a save push");
        remember("prologue argument push after write", r.definition);
    }

    // Positive 2: the GS prologue triple is paired with an epilogue check
    // whose mov / xor / call are split by pop edi / pop esi / xor eax,eax /
    // pop ebx. The body rewrites all three callee-saved registers so the
    // token pass alone cannot pair the restore pops; the epilogue scan must.
    {
        BodyAbiResolution helper_abi = make_abi();
        std::vector<EmitAbiEntry> entries = {
            EmitAbiEntry{helper_ea, &helper_abi, false},
        };
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        std::vector<u8> code = bytes_of({
            0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
            0x83, 0xEC, 0x10,                    // sub esp, 0x10
            0xA1, 0x68, 0x9A, 0x55, 0x00,        // mov eax, [0x00559A68]
            0x33, 0xC5,                          // xor eax, ebp
            0x89, 0x45, 0xFC,                    // mov [ebp-4], eax
            0x53, 0x56, 0x57,                    // push ebx; push esi; push edi
            0x89, 0xC3,                          // mov ebx, eax
            0x89, 0xCE,                          // mov esi, ecx
            0x89, 0xD7,                          // mov edi, edx
            0x8B, 0x4D, 0xFC,                    // mov ecx, [ebp-4]
            0x5F, 0x5E,                          // pop edi; pop esi
            0x33, 0xCD,                          // xor ecx, ebp
            0x33, 0xC0,                          // xor eax, eax
            0x5B,                                // pop ebx
        });
        append_call(code, helper_ea);
        code.insert(code.end(), {0x8B, 0xE5, 0x5D, 0xC3});
        const EmitResult r = emit_bytes(code, standard, abi, &index);
        require_no_manual(r, "split gs cookie epilogue");
        check(r.definition.find("guest_fn_00401100(") ==
                  std::string::npos,
              "split gs cookie epilogue: cookie call structural");
        check(r.definition.find("\n    edi = 0;\n") != std::string::npos &&
                  r.definition.find("\n    esi = 0;\n") != std::string::npos &&
                  r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "split gs cookie epilogue: restore pops structural");
        remember("split gs cookie epilogue", r.definition);
    }
}

// 32c) F1 (frame_register_read): EhEbp write-only SEH saved-ESP slot store.
// `mov dword [ebp-0x10], esp` is structural only when the frame is EhEbp and
// the whole decoded function (all ranges, out-of-line chunks included) shows
// the [ebp-0x10] byte range is written by such stores and nothing else.
void guard_frame_register_saved_esp_store() {
    const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const std::vector<u8> eh_head = bytes_of({
        0x55,                          // push ebp
        0x89, 0xE5,                    // mov ebp, esp
        0x6A, 0xFF,                    // push -1
        0x68, 0x78, 0x56, 0x34, 0x12,  // push handler
        0x64, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,  // mov eax, fs:[0]
        0x50,                          // push eax
        0x83, 0xEC, 0x10,              // sub esp, 0x10
        0x8D, 0x4D, 0xF4,              // lea ecx, [ebp-0x0C]
        0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,  // mov fs:[0], ecx
    });
    const std::vector<u8> eh_store_tail = bytes_of({
        0x89, 0x65, 0xF0,              // mov [ebp-0x10], esp
        0xC9,                          // leave
        0xC3,                          // ret
    });
    const guest_ea store_ea =
        kEntry + static_cast<guest_ea>(eh_head.size());
    const auto join = [](std::initializer_list<std::vector<u8>> parts) {
        std::vector<u8> out;
        for (const std::vector<u8>& part : parts) {
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    };
    const auto whole_reason_is = [](const EmitResult& result, Reason reason) {
        return result.status == EmitStatus::ManualFunction &&
               result.whole_reason.has_value() &&
               *result.whole_reason == reason;
    };

    // Positive: EhEbp frame, valid SEH prologue, [ebp-0x10] write-only.
    {
        const std::vector<u8> code = join({eh_head, eh_store_tail});
        const EmitResult r = emit_bytes(code, eh, abi);
        check(!has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: EhEbp write-only slot not manual");
        check(r.status != EmitStatus::ManualFunction &&
                  !r.whole_reason.has_value(),
              "frame reg saved-esp store: EhEbp write-only slot emits");
        remember("frame reg saved-esp store positive", r.definition);
    }

    // Positive: an indexed EBP access is attributed to its static base
    // displacement (the WinMain shape [ebp+edx+Destination]); a displacement
    // that does not overlap the slot is not a slot access.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {
            0x89, 0x65, 0xF0,              // mov [ebp-0x10], esp
            0x8B, 0x84, 0x15, 0xEC, 0xFE, 0xFF, 0xFF,  // [ebp+edx-0x114]
            0xC9, 0xC3});
        const EmitResult r = emit_bytes(body, eh, abi);
        check(!has_spot(r, Reason::FrameRegisterRead) &&
                  !r.whole_reason.has_value() &&
                  r.status != EmitStatus::ManualFunction,
              "frame reg saved-esp store: unrelated indexed EBP access is not a slot access");
        remember("frame reg saved-esp store indexed positive", r.definition);
    }

    // Positive 1a: the same store in a StandardEbp frame now lowers: the
    // prologue + sub esp,0x10 give a known ESP = EBP-0x10 relation (unified
    // stack anchors), so the ESP value store is a normal frame local write.
    {
        const std::vector<u8> code = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x83, 0xEC, 0x10,  // sub esp, 0x10
            0x89, 0x65, 0xF0,  // mov [ebp-0x10], esp
            0xC9,              // leave
            0xC3,              // ret
        });
        const EmitResult r = emit_bytes(code, standard, abi);
        require_no_manual(r,
                          "frame reg saved-esp store: StandardEbp anchor store");
        check(!has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: StandardEbp no frame_register_read");
        check(r.definition.find(
                  "rt::wr32(rt::addr32(frame_buf + 0x10) + 0xfffffff0u, "
                  "(rt::addr32(frame_buf + 0x10) + 0xfffffff0u));") !=
                  std::string::npos,
              "frame reg saved-esp store: StandardEbp ESP value store emitted");
        remember("frame reg saved-esp store standard", r.definition);
    }

    // Negative 1b: Frameless frame with the same store.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x89, 0x65, 0xF0, 0xC3}), frameless, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  !r.spots.empty(),
              "frame reg saved-esp store: Frameless stays FrameRegisterRead");
    }

    // Negative 2a: a later read of the slot.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xF0, 0x8B, 0x4D, 0xF0, 0xC9,
                                 0xC3});
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: slot read stays FrameRegisterRead");
        check(r.definition.find(hex_ea(store_ea)) != std::string::npos,
              "frame reg saved-esp store: read case points at the store");
    }

    // Negative 2b: LEA materializes the slot address.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xF0, 0x8D, 0x45, 0xF0, 0xC9,
                                 0xC3});  // lea eax, [ebp-0x10]
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: slot LEA stays FrameRegisterRead");
    }

    // Negative 2c: another store into the same slot.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xF0, 0x89, 0x45, 0xF0, 0xC9,
                                 0xC3});  // mov [ebp-0x10], eax
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: second slot write fails closed");
    }

    // Negative 2d: a 16-bit store overlaps the low half of the 32-bit slot.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xF0, 0x66, 0x89, 0x65, 0xF2,
                                 0xC9, 0xC3});  // mov word [ebp-0xe], sp
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: partial overlap fails closed");
    }

    // Negative 3: a different local slot ([ebp-0x14]) is not the SEH slot.
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xEC, 0xC9,
                                 0xC3});  // mov [ebp-0x14], esp
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: -0x14 slot stays FrameRegisterRead");
    }

    // Negative 3b: an indexed EBP access whose static displacement overlaps
    // the slot is still a slot access (the index does not bypass the check).
    {
        std::vector<u8> body = eh_head;
        body.insert(body.end(), {0x89, 0x65, 0xF0, 0x8B, 0x44, 0x15, 0xF0,
                                 0xC9, 0xC3});  // mov eax, [ebp+edx-0x10]
        const EmitResult r = emit_bytes(body, eh, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot(r, Reason::FrameRegisterRead),
              "frame reg saved-esp store: indexed overlapping slot fails closed");
    }

    // Chunk range coverage: the conflicting slot read lives in an
    // out-of-line chunk (separate decoded range), not the entry body.
    {
        const std::vector<u8> main_code = join({eh_head, eh_store_tail});
        const std::vector<u8> chunk_read =
            bytes_of({0x8B, 0x4D, 0xF0, 0xC3});  // mov ecx,[ebp-0x10]; ret
        const std::vector<u8> chunk_ok =
            bytes_of({0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3});
        const u32 chunk_off = static_cast<u32>(main_code.size()) + 4;
        std::vector<u8> bytes = main_code;
        bytes.insert(bytes.end(), 4, 0);
        const auto emit_chunk = [&](const std::vector<u8>& chunk) {
            std::vector<u8> all = bytes;
            all.insert(all.end(), chunk.begin(), chunk.end());
            const std::vector<std::pair<u32, u32>> intervals = {
                {0, static_cast<u32>(main_code.size())},
                {chunk_off, chunk_off + static_cast<u32>(chunk.size())}};
            return emit_bytes_disjoint_ranges(all, intervals, eh, abi);
        };
        const EmitResult ok = emit_chunk(chunk_ok);
        check(ok.status != EmitStatus::ManualFunction &&
                  !has_spot(ok, Reason::FrameRegisterRead),
              "frame reg saved-esp store: unrelated chunk keeps store structural");
        const EmitResult bad = emit_chunk(chunk_read);
        check(bad.status == EmitStatus::EmittedLocalManual &&
                  has_spot(bad, Reason::FrameRegisterRead),
              "frame reg saved-esp store: chunk slot read fails closed");
    }
}

// 33) Determinism.
void guard_determinism() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    const std::vector<u8> bytes = bytes_of(
        {0x55, 0x89, 0xE5, 0x83, 0xF8, 0x01, 0x75, 0x05, 0xB8, 0x02, 0x00,
         0x00, 0x00, 0xC9, 0xC3});
    const EmitResult first = emit_bytes(bytes, facts, abi);
    const EmitResult second = emit_bytes(bytes, facts, abi);
    check(first.definition == second.definition,
          "determinism: definition bytes identical");
    check(first.spots.size() == second.spots.size(),
          "determinism: spot count identical");
    for (std::size_t i = 0;
         i < first.spots.size() && i < second.spots.size(); ++i) {
        check(first.spots[i].ea == second.spots[i].ea &&
                  first.spots[i].reason == second.spots[i].reason &&
                  first.spots[i].detail == second.spots[i].detail,
              "determinism: spot fields identical");
    }
    check(first.notes == second.notes, "determinism: notes identical");
}

// 49) Return-kind emission (stage 2): signatures, returns, direct/indirect
// calls and tail-call compatibility.
void guard_return_kind_emission() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& result, const std::string& text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        for (int shift = 0; shift < 32; shift += 8) {
            code.push_back(static_cast<u8>((value >> shift) & 0xFFu));
        }
    };

    {
        const auto signature_for = [](ReturnKind kind) {
            BodyAbiResolution abi = make_abi();
            abi.return_kind = kind;
            return render_signature(kEntry, &abi);
        };
        check(signature_for(ReturnKind::U64) ==
                  "std::uint64_t guest_fn_00401000()",
              "return kind: u64 signature");
        check(signature_for(ReturnKind::Double) ==
                  "double guest_fn_00401000()",
              "return kind: double signature");
        check(signature_for(ReturnKind::Void) ==
                  "void guest_fn_00401000()",
              "return kind: void signature");
        check(signature_for(ReturnKind::U32) ==
                  "std::uint32_t guest_fn_00401000()",
              "return kind: u32 signature");
        check(signature_for(ReturnKind::Unknown) ==
                  "std::uint32_t guest_fn_00401000()",
              "return kind: unknown signature falls back to u32");
        BodyAbiResolution u64 = make_abi();
        u64.return_kind = ReturnKind::U64;
        check(render_prototype(kEntry, &u64) ==
                  "std::uint64_t guest_fn_00401000();",
              "return kind: u64 prototype");
    }

    {
        BodyAbiResolution abi = make_abi();
        abi.return_kind = ReturnKind::U64;
        const EmitResult result = emit_bytes(
            bytes_of({0xB8, 0x01, 0x00, 0x00, 0x00, 0xBA, 0x02, 0x00, 0x00,
                      0x00, 0xC3}),
            frameless, abi);
        require_no_manual(result, "return kind u64 ret");
        check(has(result, "std::uint64_t guest_fn_00401000()"),
              "return kind u64: definition signature");
        check(has(result,
                  "return (static_cast<std::uint64_t>(edx) << 32) | "
                  "static_cast<std::uint32_t>(eax);"),
              "return kind u64: ret joins edx:eax");
        check(!has(result, "\n    return eax;"),
              "return kind u64: no bare eax return");
        remember("return kind u64 ret", result.definition);
    }

    {
        BodyAbiResolution abi = make_abi();
        abi.return_kind = ReturnKind::Void;
        const EmitResult result =
            emit_bytes(bytes_of({0xC3}), frameless, abi);
        require_no_manual(result, "return kind void ret");
        check(has(result, "void guest_fn_00401000()"),
              "return kind void: definition signature");
        check(has(result, "\n    return;\n"),
              "return kind void: ret emits return;");
        check(!has(result, "return eax"),
              "return kind void: no return eax");
        remember("return kind void ret", result.definition);
    }

    {
        BodyAbiResolution abi = make_abi();
        abi.return_kind = ReturnKind::Double;
        const EmitResult result =
            emit_bytes(bytes_of({0xC3}), frameless, abi);
        require_no_manual(result, "return kind double ret");
        check(has(result, "double guest_fn_00401000()"),
              "return kind double: definition signature");
        check(has(result, "return 0.0;"),
              "return kind double: empty stack returns 0.0");
        check(!has(result, "rt::x87_"),
              "return kind double: no x87 runtime helper");
        remember("return kind double ret", result.definition);

        const EmitResult pushed = emit_bytes(
            bytes_of({0xD9, 0xE8, 0xC3}), frameless, abi);
        require_no_manual(pushed, "return kind double fld1 ret");
        check(has(pushed, "double fp0 = 0.0;"),
              "return kind double fld1: fp0 declared");
        check(has(pushed, "return fp0;"),
              "return kind double fld1: ret returns the native top slot");
        check(!has(pushed, "rt::x87_"),
              "return kind double fld1: no x87 runtime helper");
        remember("return kind double fld1 ret", pushed.definition);
    }

    const BodyAbiResolution caller_unknown = make_abi();
    const auto emit_direct_to = [&](ReturnKind kind) {
        BodyAbiResolution callee = make_abi();
        callee.return_kind = kind;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        const std::vector<u8> code = {0x90, 0x90, 0x90, 0x90, 0x90, 0xE8,
                                      0xF6, 0x00, 0x00, 0x00, 0xC3};
        return emit_bytes(code, frameless, caller_unknown, &index);
    };
    {
        const EmitResult result = emit_direct_to(ReturnKind::U64);
        require_no_manual(result, "return kind u64 direct call");
        check(has(result, "const std::uint64_t t0 = guest_fn_00401100();"),
              "return kind u64 direct: temp receives u64");
        check(has(result, "eax = static_cast<std::uint32_t>(t0);"),
              "return kind u64 direct: low half to eax");
        check(has(result, "edx = static_cast<std::uint32_t>(t0 >> 32);"),
              "return kind u64 direct: high half to edx");
        check(!has(result, "eax = guest_fn_00401100"),
              "return kind u64 direct: no plain u32 assignment");
        remember("return kind u64 direct", result.definition);
    }
    {
        const EmitResult result = emit_direct_to(ReturnKind::Void);
        require_no_manual(result, "return kind void direct call");
        check(has(result, "guest_fn_00401100();"),
              "return kind void direct: call statement only");
        check(!has(result, "= guest_fn_00401100"),
              "return kind void direct: no assignment");
        remember("return kind void direct", result.definition);
    }
    {
        const EmitResult result = emit_direct_to(ReturnKind::Double);
        require_no_manual(result, "return kind double direct call");
        check(has(result, "fp0 = guest_fn_00401100();"),
              "return kind double direct: return value lands on ST0 slot");
        check(!has(result, "(void)"),
              "return kind double direct: return value is never discarded");
        check(has(result, "double fp0 = 0.0;"),
              "return kind double direct: fp0 declared");
        check(!has(result, "eax = guest_fn_00401100"),
              "return kind double direct: no eax assignment");
        remember("return kind double direct", result.definition);
    }

    const auto emit_indirect_to = [&](ReturnKind kind, u32 slot,
                                      guest_ea target_ea) {
        BodyAbiResolution callee = make_abi();
        callee.return_kind = kind;
        GuardTargets targets;
        targets.abs_slots.push_back(EmitAbsSlot{slot, target_ea});
        targets.abis.push_back(EmitAbiEntry{target_ea, &callee, false});
        EmitTargetIndex target_index = targets.target();
        EmitIndex index = targets.index();
        std::vector<u8> code = {0xFF, 0x15, 0, 0, 0, 0, 0xC3};
        code[2] = static_cast<u8>(slot & 0xFFu);
        code[3] = static_cast<u8>((slot >> 8) & 0xFFu);
        code[4] = static_cast<u8>((slot >> 16) & 0xFFu);
        code[5] = static_cast<u8>((slot >> 24) & 0xFFu);
        return emit_bytes(code, frameless, caller_unknown, &index, false, true,
                          {}, {}, &target_index);
    };
    {
        const EmitResult result =
            emit_indirect_to(ReturnKind::Double, 0x00600020u, 0x00402020u);
        require_no_manual(result, "return kind double indirect call");
        check(has(result,
                  "fp0 = rt::resolve_fn<double()>("
                  "rt::rd32(0x00600020u))();"),
              "return kind double indirect: double Fn type writes ST0 slot");
        check(!has(result, "(void)"),
              "return kind double indirect: return value is never discarded");
        check(has(result, "double fp0 = 0.0;"),
              "return kind double indirect: fp0 declared");
        check(!has(result, "eax = rt::resolve_fn<double"),
              "return kind double indirect: no eax assignment");
        remember("return kind double indirect", result.definition);
    }
    {
        const EmitResult result =
            emit_indirect_to(ReturnKind::Void, 0x00600030u, 0x00402030u);
        require_no_manual(result, "return kind void indirect call");
        check(has(result,
                  "rt::resolve_fn<void()>(rt::rd32(0x00600030u))();"),
              "return kind void indirect: void Fn type");
        check(!has(result, "eax = rt::resolve_fn"),
              "return kind void indirect: no assignment");
        remember("return kind void indirect", result.definition);
    }
    {
        const EmitResult result =
            emit_indirect_to(ReturnKind::U64, 0x00600010u, 0x00402010u);
        require_no_manual(result, "return kind u64 indirect call");
        check(has(result,
                  "const std::uint64_t t0 = "
                  "rt::resolve_fn<std::uint64_t()>("
                  "rt::rd32(0x00600010u))();"),
              "return kind u64 indirect: u64 Fn type");
        check(has(result, "eax = static_cast<std::uint32_t>(t0);"),
              "return kind u64 indirect: low half to eax");
        check(has(result, "edx = static_cast<std::uint32_t>(t0 >> 32);"),
              "return kind u64 indirect: high half to edx");
        remember("return kind u64 indirect", result.definition);
    }

    {
        BodyAbiResolution caller = make_abi();
        caller.return_kind = ReturnKind::U32;
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::U64;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        std::vector<u8> code;
        code.push_back(0xE9);
        append32(code, 0x00401100u - (kEntry + 5u));
        const EmitResult result = emit_bytes(code, frameless, caller, &index);
        check(has_spot_at(result, kEntry, Reason::CalleeAbiUnsupported),
              "return kind tail mismatch: manual spot");
        check(result.incompatible.size() == 1 && result.incompatible[0].tail &&
                  result.incompatible[0].reason ==
                      Reason::CalleeAbiUnsupported &&
                  result.incompatible[0].detail.find("return kind mismatch") !=
                      std::string::npos,
              "return kind tail mismatch: incompatible row");
        check(!has(result, "return guest_fn_00401100"),
              "return kind tail mismatch: no typed tail return");
        remember("return kind tail mismatch", result.definition);

        BodyAbiResolution caller64 = make_abi();
        caller64.return_kind = ReturnKind::U64;
        const EmitResult live =
            emit_bytes(code, frameless, caller64, &index);
        require_no_manual(live, "return kind u64 tail match");
        check(has(live, "return guest_fn_00401100();"),
              "return kind u64 tail match: typed tail return");
        remember("return kind u64 tail match", live.definition);
    }

    // Double-returning call at height 0 with a Double-returning caller: the
    // result is written to fp0 and returned (never discarded).
    {
        BodyAbiResolution caller_double = make_abi();
        caller_double.return_kind = ReturnKind::Double;
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        const std::vector<u8> code = {0xE8, 0xFB, 0x00, 0x00,
                                      0x00, 0xC3};
        const EmitResult result =
            emit_bytes(code, frameless, caller_double, &index);
        require_no_manual(result, "return kind double call then ret");
        check(has(result, "double fp0 = 0.0;"),
              "return kind double call+ret: fp0 declared at depth 0");
        check(has(result, "fp0 = guest_fn_00401100();"),
              "return kind double call+ret: call result written to fp0");
        check(has(result, "return fp0;"),
              "return kind double call+ret: ret returns fp0");
        check(!has(result, "return 0.0;"),
              "return kind double call+ret: no empty-stack return 0.0");
        check(!has(result, "(void)"),
              "return kind double call+ret: result never discarded");
        remember("return kind double call then ret", result.definition);
    }

    // Height propagation: fld1 pushes depth to 1, the Double call writes
    // fp1 at depth 1, the pop-combine returns to depth 1, and ret reads fp0.
    {
        BodyAbiResolution caller_double = make_abi();
        caller_double.return_kind = ReturnKind::Double;
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        const std::vector<u8> code = {0xD9, 0xE8, 0xE8, 0xF9, 0x00,
                                      0x00, 0x00, 0xDE, 0xC1, 0xC3};
        const EmitResult result =
            emit_bytes(code, frameless, caller_double, &index);
        require_no_manual(result, "return kind double depth propagation");
        check(has(result, "double fp0 = 0.0, fp1 = 0.0;"),
              "return kind double depth: fp0+fp1 declared");
        check(has(result, "fp0 = 1.0;"),
              "return kind double depth: fld1 writes fp0");
        check(has(result, "fp1 = guest_fn_00401100();"),
              "return kind double depth: call writes fp1 at depth 1");
        check(has(result, "return fp0;"),
              "return kind double depth: ret returns top slot fp0");
        check(!has(result, "(void)"),
              "return kind double depth: result never discarded");
        remember("return kind double depth propagation", result.definition);
    }

    // Tail Double -> Double passes through as a typed tail return.
    {
        BodyAbiResolution caller_double = make_abi();
        caller_double.return_kind = ReturnKind::Double;
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        std::vector<u8> code;
        code.push_back(0xE9);
        append32(code, 0x00401100u - (kEntry + 5u));
        const EmitResult result =
            emit_bytes(code, frameless, caller_double, &index);
        require_no_manual(result, "return kind double tail match");
        check(has(result, "return guest_fn_00401100();"),
              "return kind double tail match: typed tail return");
        remember("return kind double tail match", result.definition);

        BodyAbiResolution caller_u32 = make_abi();
        caller_u32.return_kind = ReturnKind::U32;
        const EmitResult mismatch =
            emit_bytes(code, frameless, caller_u32, &index);
        check(has_spot_at(mismatch, kEntry, Reason::CalleeAbiUnsupported),
              "return kind double tail mismatch: manual spot");
        check(mismatch.incompatible.size() == 1 &&
                  mismatch.incompatible[0].tail &&
                  mismatch.incompatible[0].reason ==
                      Reason::CalleeAbiUnsupported &&
                  mismatch.incompatible[0].detail.find("return kind mismatch") !=
                      std::string::npos,
              "return kind double tail mismatch: rejected");
        check(!has(mismatch, "return guest_fn_00401100"),
              "return kind double tail mismatch: no typed tail return");
        remember("return kind double tail mismatch", mismatch.definition);
    }

    // Unknown/conflicting x87 height (faddp on an empty stack) makes the
    // Double-returning direct call fail closed to a manual call, never a
    // discarded `(void)t0` and never a typed call.
    {
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::Double;
        GuardTargets targets;
        targets.abis.push_back(EmitAbiEntry{0x00401100u, &callee, false});
        EmitIndex index = targets.index();
        const std::vector<u8> code = {0xDE, 0xC1, 0xE8, 0xF9,
                                      0x00, 0x00, 0x00, 0xC3};
        const EmitResult result =
            emit_bytes(code, frameless, caller_unknown, &index);
        check(has_spot_at(result, kEntry + 2u, Reason::FpOrVector),
              "return kind double x87 fail-closed: manual call spot");
        check(!has(result, "(void)"),
              "return kind double x87 fail-closed: no discarded result");
        check(!has(result, "guest_fn_00401100"),
              "return kind double x87 fail-closed: no typed call");
        check(!has(result, "double fp0"),
              "return kind double x87 fail-closed: no fp slot declared");
        remember("return kind double x87 fail-closed", result.definition);
    }

    // Same fail-closed behavior for an indirect Double call site.
    {
        GuardTargets targets;
        targets.abs_slots.push_back(
            EmitAbsSlot{0x00600020u, 0x00402020u});
        BodyAbiResolution callee = make_abi();
        callee.return_kind = ReturnKind::Double;
        targets.abis.push_back(
            EmitAbiEntry{0x00402020u, &callee, false});
        EmitTargetIndex target_index = targets.target();
        EmitIndex index = targets.index();
        const std::vector<u8> code = {0xDE, 0xC1, 0xFF, 0x15, 0x20,
                                      0x00, 0x60, 0x00, 0xC3};
        const EmitResult result =
            emit_bytes(code, frameless, caller_unknown, &index, false, true,
                       {}, {}, &target_index);
        check(has_spot_at(result, kEntry + 2u, Reason::FpOrVector),
              "return kind double indirect x87 fail-closed: manual spot");
        check(!has(result, "(void)"),
              "return kind double indirect x87 fail-closed: no discard");
        check(!has(result, "resolve_fn<double"),
              "return kind double indirect x87 fail-closed: no typed call");
        check(!has(result, "double fp0"),
              "return kind double indirect x87 fail-closed: no fp slot");
        remember("return kind double indirect x87 fail-closed",
                 result.definition);
    }
}

// 33) Win32 shim manifest: resolved static import calls are emitted directly
// as rt::shim_<cpp_name>(...) (fixed_stdcall and cdecl_varargs), pure IAT
// thunks forward directly, and an absolutely-written IAT slot fails closed.
void guard_direct_winapi_shim_emission() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto push_imm8 = [](std::vector<u8>& code, unsigned value) {
        code.push_back(0x6A);
        code.push_back(static_cast<u8>(value));
    };
    const auto call_abs = [&](std::vector<u8>& code, u32 slot) {
        code.push_back(0xFF);
        code.push_back(0x15);
        append32(code, slot);
    };
    const auto jmp_abs = [&](std::vector<u8>& code, u32 slot) {
        code.push_back(0xFF);
        code.push_back(0x25);
        append32(code, slot);
    };
    const auto mov_abs_imm32 = [&](std::vector<u8>& code, u32 slot,
                                   u32 value) {
        code.push_back(0xC7);
        code.push_back(0x05);
        append32(code, slot);
        append32(code, value);
    };
    const auto record_at = [](const EmitResult& result, guest_ea ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect) {
            if (rec.call_ea == ea) return &rec;
        }
        return nullptr;
    };
    const auto has = [](const EmitResult& result, const char* text) {
        return result.definition.find(text) != std::string::npos;
    };
    const auto no_resolve_fn = [](const EmitResult& result) {
        return result.definition.find("rt::resolve_fn<") ==
                   std::string::npos &&
               result.definition.find("rt::rd32(") == std::string::npos;
    };
    const auto shim_contract = [](guest_ea slot, const char* dll,
                                  const char* name,
                                  ImportContractState state, u8 stack_slots,
                                  const char* shim, bool varargs) {
        EmitImportContract contract =
            make_contract(slot, dll, name, state, stack_slots);
        contract.stack_slots = stack_slots;
        contract.shim_name = shim;
        contract.is_cdecl_varargs = varargs;
        return contract;
    };

    // 1) call [IAT] -> eax = rt::shim_CreateFileA(...), no resolve_fn.
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500010u, "KERNEL32.dll", "CreateFileA",
            ImportContractState::Usable, 7, "CreateFileA", false));
        auto target = t.target();
        std::vector<u8> code;
        for (unsigned i = 0; i < 7; ++i) push_imm8(code, i + 1);
        call_abs(code, 0x00500010u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "direct shim CreateFileA");
        check(has(r, "eax = rt::shim_CreateFileA(p6, p5, p4, p3, p2, p1, p0);"),
              "direct shim: call [IAT] emits rt::shim_CreateFileA with "
              "reversed args");
        check(no_resolve_fn(r),
              "direct shim: no resolve_fn/rd32 for CreateFileA");
        check(r.imports.size() == 1 &&
                  r.imports[0].shim_name == "CreateFileA" &&
                  r.imports[0].arity == 7 &&
                  !r.imports[0].is_cdecl_varargs,
              "direct shim: CreateFileA ImportUse identity/arity");
        remember("direct shim CreateFileA", r.definition);
    }

    // 2) wsprintfA cdecl_varargs: 3-arg and 4-arg calls forward every pending
    //    push top-to-bottom and clear pending.
    const auto check_wsprintf = [&](std::size_t argc, const char* expected,
                                    const char* label) {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500020u, "USER32.dll", "wsprintfA",
            ImportContractState::VarArgs, 2, "wsprintfA", true));
        auto target = t.target();
        std::vector<u8> code;
        for (std::size_t i = 0; i < argc; ++i) push_imm8(code, i + 1);
        call_abs(code, 0x00500020u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, label);
        check(has(r, expected), label);
        check(no_resolve_fn(r),
              std::string(label) + ": no resolve_fn/rd32");
        check(r.imports.size() == 1 &&
                  r.imports[0].shim_name == "wsprintfA" &&
                  r.imports[0].arity == 2 &&
                  r.imports[0].is_cdecl_varargs,
              std::string(label) + ": ImportUse fixed prefix 2 + varargs");
        remember(label, r.definition);
    };
    check_wsprintf(3, "eax = rt::shim_wsprintfA(p2, p1, p0);",
                   "direct shim wsprintfA 3 args");
    check_wsprintf(4, "eax = rt::shim_wsprintfA(p3, p2, p1, p0);",
                   "direct shim wsprintfA 4 args");

    // 3) SetFilePointerEx: fixed_stdcall 5-slot direct shim call.
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500030u, "KERNEL32.dll", "SetFilePointerEx",
            ImportContractState::Usable, 5, "SetFilePointerEx", false));
        auto target = t.target();
        std::vector<u8> code;
        for (unsigned i = 0; i < 5; ++i) push_imm8(code, i + 1);
        call_abs(code, 0x00500030u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "direct shim SetFilePointerEx");
        check(has(r, "eax = rt::shim_SetFilePointerEx(p4, p3, p2, p1, p0);"),
              "direct shim: SetFilePointerEx 5 slots");
        check(no_resolve_fn(r),
              "direct shim: no resolve_fn/rd32 for SetFilePointerEx");
        check(r.imports.size() == 1 && r.imports[0].shim_name ==
                                              "SetFilePointerEx" &&
                  r.imports[0].arity == 5,
              "direct shim: SetFilePointerEx ImportUse arity 5");
        remember("direct shim SetFilePointerEx", r.definition);
    }

    // 4) An absolute write overlapping the IAT slot invalidates the import
    //    identity: no direct shim emission, target resolution stays Unresolved.
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500040u, "KERNEL32.dll", "CreateFileA",
            ImportContractState::Usable, 1, "CreateFileA", false));
        auto target = t.target();
        std::vector<u8> code;
        mov_abs_imm32(code, 0x00500040u, 0);
        push_imm8(code, 1);
        call_abs(code, 0x00500040u);
        code.insert(code.end(), {0x83, 0xC4, 0x04});  // add esp, 4
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        check(!has(r, "rt::shim_CreateFileA"),
              "written IAT slot: no direct shim emission");
        check(has(r, "rt::resolve_fn<"),
              "written IAT slot: fails closed to runtime slot resolve_fn");
        const IndirectCallRecord* rec =
            record_at(r, kEntry + 12);
        check(rec != nullptr &&
                  rec->target_resolution == TargetResolution::Unresolved,
              "written IAT slot: target resolution stays Unresolved");
        remember("written IAT slot", r.definition);
    }

    // 5) Pure IAT thunk (`FF 25 <slot>`) with contract stack args forwards
    //    directly as return rt::shim_<name>(arg0, arg1).
    const auto make_stack_abi = [](u8 slots) {
        BodyAbiResolution abi = make_abi();
        abi.stack_offsets.clear();
        abi.stack_params.clear();
        for (u8 k = 0; k < slots; ++k) {
            const u32 offset = static_cast<u32>(k) * 4u;
            abi.stack_offsets.push_back(offset);
            BodyStackArg arg;
            arg.stack_off = offset;
            arg.ebp_disp = 8u + offset;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
        }
        return abi;
    };
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500050u, "KERNEL32.dll", "FnThunk",
            ImportContractState::Usable, 2, "FnThunk", false));
        auto target = t.target();
        std::vector<u8> code;
        jmp_abs(code, 0x00500050u);
        const BodyAbiResolution thunk_abi = make_stack_abi(2);
        const EmitResult r = emit_bytes(code, frameless, thunk_abi, nullptr,
                                        false, true, {}, {}, &target);
        require_no_manual(r, "pure IAT thunk named shim");
        check(has(r, "return rt::shim_FnThunk(arg0, arg1);"),
              "pure IAT thunk: direct shim return forwards arg0, arg1");
        check(no_resolve_fn(r),
              "pure IAT thunk: no resolve_fn/rd32 for named shim");
        check(r.imports.size() == 1 &&
                  r.imports[0].shim_name == "FnThunk" &&
                  r.imports[0].arity == 2,
              "pure IAT thunk: ImportUse identity/arity");
        remember("pure IAT thunk named shim", r.definition);
    }
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500054u, "OLE32.dll", "CoAddRefServerProcess",
            ImportContractState::Usable, 0, "CoAddRefServerProcess", false));
        auto target = t.target();
        std::vector<u8> code;
        jmp_abs(code, 0x00500054u);
        const BodyAbiResolution thunk_abi = make_stack_abi(0);
        const EmitResult r = emit_bytes(code, frameless, thunk_abi, nullptr,
                                        false, true, {}, {}, &target);
        require_no_manual(r, "pure IAT thunk zero-slot named shim");
        check(has(r, "return rt::shim_CoAddRefServerProcess();"),
              "pure IAT thunk: zero-slot forward has no args");
        remember("pure IAT thunk zero-slot named shim", r.definition);
    }

    // 6) Proc import-thunk classification path (input.import_thunk) also
    //    forwards directly when the manifest aligns its stack signature.
    {
        GuardTargets t;
        t.imports.push_back(shim_contract(
            0x00500060u, "KERNEL32.dll", "FnProcThunk",
            ImportContractState::Usable, 2, "FnProcThunk", false));
        auto target = t.target();
        GuardTargets ix;
        ix.thunks.push_back(EmitImportThunk{kEntry, 0x00500060u});
        auto index = ix.index();
        std::vector<u8> code = bytes_of({0xFF, 0x25, 0x60, 0x00, 0x50, 0x00});
        const BodyAbiResolution thunk_abi = make_stack_abi(2);
        const EmitResult r = emit_bytes(code, frameless, thunk_abi, &index,
                                        true, true, {}, {}, &target);
        require_no_manual(r, "proc import thunk named shim");
        check(has(r, "return rt::shim_FnProcThunk(arg0, arg1);"),
              "proc import thunk: direct shim return forwards arg0, arg1");
        check(r.imports.size() == 1 &&
                  r.imports[0].shim_name == "FnProcThunk" &&
                  r.imports[0].arity == 2,
              "proc import thunk: ImportUse identity/arity");
        remember("proc import thunk named shim", r.definition);
    }

    // 7) Support header: named fixed stub + cdecl_varargs template stub.
    {
        const std::vector<ImportUse> uses = {
            {0x00500010u, 7, "CreateFileA", false},
            {0x00500020u, 2, "wsprintfA", true},
        };
        const std::string header = render_support_header(
            std::span<const ImportUse>(uses.data(), uses.size()));
        check(header.find("inline std::uint32_t shim_CreateFileA("
                          "std::uint32_t a0,") != std::string::npos,
              "support: named fixed_stdcall shim stub");
        check(header.find("template <class... Args>\n"
                          "inline std::uint32_t shim_wsprintfA("
                          "std::uint32_t a0, std::uint32_t a1, "
                          "Args... args) {") != std::string::npos,
              "support: wsprintfA varargs template stub");
        remember("shim support header", header);
    }
}

// 49) Static x87 height analysis is fail-closed: a branch merge with
// conflicting stack heights (or a negative depth) turns the affected x87
// instructions into manual spots; no software x87 stack is emitted.
void guard_x87_height_fail_closed() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    {
        // test eax,eax; jz +2; fld1; fld1; ret
        // Fallthrough path reaches the join at depth 1; the taken path reaches
        // it at depth 0 -> the join block's height is unknown. Only the join
        // block is fail-closed: the first fld1 (block depth 0) still lowers.
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x02, 0xD9, 0xE8, 0xD9, 0xE8, 0xC3}),
            facts, abi);
        check(r.status != EmitStatus::EmittedAuto,
              "x87 height conflict: function is not emitted auto");
        check(!has_spot_at(r, 0x00401004u, Reason::FpOrVector),
              "x87 height conflict: known-depth block still lowers");
        check(has_spot_at(r, 0x00401006u, Reason::FpOrVector),
              "x87 height conflict: join fld1 is manual");
        check(has(r, "fp0 = 1.0;"),
              "x87 height conflict: known-depth fld1 lowers natively");
        check(has(r, "double fp0 = 0.0;"),
              "x87 height conflict: known-depth block declares fp0");
        check(r.definition.find("rt::x87_") == std::string::npos,
              "x87 height conflict: no rt::x87_ helper");
        check(r.definition.find("// MANUAL @0x00401006") != std::string::npos,
              "x87 height conflict: manual marker at the join");
        remember("x87 height conflict manual", r.definition);
    }
    {
        // fstp m32 at entry depth 0 -> negative stack depth.
        const EmitResult r =
            emit_bytes(bytes_of({0xD9, 0x18, 0xC3}), facts, abi);
        check(r.status != EmitStatus::EmittedAuto,
              "x87 negative depth: function is not emitted auto");
        check(has_spot_at(r, 0x00401000u, Reason::FpOrVector),
              "x87 negative depth: fstp is manual");
        check(r.definition.find("rt::x87_") == std::string::npos,
              "x87 negative depth: no rt::x87_ helper");
        check(r.definition.find("double fp") == std::string::npos,
              "x87 negative depth: no x87 locals declared");
        remember("x87 negative depth manual", r.definition);
    }
}

// FrameScope is emitted exactly for functions whose body still uses
// frame_base(): first statement after the opening brace, size is the max
// negative frame offset rounded up to 16 (minimum 16), and functions without
// frame_base() get none. These fixtures keep the frame arena alive with a bare
// EBP read so [ebp-d] slots are not promoted to C++ locals.
void guard_frame_scope_emission() {
    const BodyAbiFacts std_facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0x8B, 0x45, 0xF0,
                      0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope -0x10");
        const std::size_t scope = r.definition.find(
            "alignas(16) std::uint8_t frame_buf[0x10] = {};");
        check(scope != std::string::npos,
              "frame scope -0x10: aligned literal 0x10");
        const std::size_t brace = r.definition.find("{\n");
        check(brace != std::string::npos && scope == brace + 6,
              "frame scope -0x10: first statement after opening brace");
        const std::size_t eax =
            r.definition.find("std::uint32_t eax = 0;");
        const std::size_t label = r.definition.find("L_00401000:");
        check(scope < eax && eax < label,
              "frame scope -0x10: before register declarations and labels");
        check(r.definition.find(
                  "rt::rd32(rt::addr32(frame_buf + 0x10) + 0xfffffff0u)") !=
                  std::string::npos,
              "frame scope -0x10: frame local read emitted");
        remember("frame scope -0x10", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0x8B, 0x45, 0xE0,
                      0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope -0x20");
        check(r.definition.find("alignas(16) std::uint8_t frame_buf[0x20] = {};") !=
                  std::string::npos,
              "frame scope -0x20: aligned literal 0x20");
        remember("frame scope -0x20", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0x0F, 0xB6, 0x45,
                      0xFE, 0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope -0x2 byte");
        check(r.definition.find("alignas(16) std::uint8_t frame_buf[0x10] = {};") !=
                  std::string::npos,
              "frame scope -0x2 byte: rounds up to 0x10");
        check(r.definition.find(
                  "rt::rd8(rt::addr32(frame_buf + 0x10) + 0xfffffffeu)") !=
                  std::string::npos,
              "frame scope -0x2 byte: byte frame local read emitted");
        remember("frame scope -0x2 byte", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0x8B, 0x45, 0xDF,
                      0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope -0x21");
        check(r.definition.find("alignas(16) std::uint8_t frame_buf[0x30] = {};") !=
                  std::string::npos,
              "frame scope -0x21: rounds up to 0x30");
        remember("frame scope -0x21", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope EBP read");
        check(r.definition.find("alignas(16) std::uint8_t frame_buf[0x10] = {};") !=
                  std::string::npos,
              "frame scope EBP read: minimum 0x10 frame");
        check(r.definition.find("rt::addr32(frame_buf + 0x10)") != std::string::npos,
              "frame scope EBP read: frame_base emitted");
        remember("frame scope EBP read", r.definition);
    }
    {
        // > 64 KiB frame fallback: mov eax, ebp; mov eax, [ebp - 0x10004]; leave; ret
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0xC5, 0x8B, 0x85, 0xFC,
                      0xFF, 0xFE, 0xFF, 0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope >64KiB fallback");
        check(r.definition.find("rt::FrameScope frame_scope(0x00010010u);") !=
                  std::string::npos,
              "frame scope >64KiB fallback: FrameScope emitted");
        remember("frame scope >64KiB fallback", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0xB8, 0x01, 0x00, 0x00, 0x00,
                      0xC9, 0xC3}),
            std_facts, abi);
        require_no_manual(r, "frame scope absent");
        check(r.definition.find("FrameScope") == std::string::npos,
              "frame scope absent: no FrameScope line without frame_base");
        check(r.definition.find("frame_base") == std::string::npos,
              "frame scope absent: no frame_base use");
        remember("frame scope absent", r.definition);
    }
}

// Whole-frame frame_buf layout: a clean recognized EBP frame with at least
// one fixed [ebp-d] LEA keeps every [ebp-d] access (direct, x87, LEA) in one
// contiguous guest-ordered byte buffer.  P covers structural stack
// instructions across the whole function, D = round_up_16(max(P, A)), and
// out-of-range/cross-EBP/dynamic-frame accesses fail closed.  Functions
// without a fixed local LEA keep the scalar-promotion track.
void guard_frame_buffer_layout() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    // G1: sub esp,0x20; push esi -> P=0x24, A=0x20, D=0x30.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x56,
                      0x8D, 0x45, 0xE0, 0x8B, 0x4D, 0xFC, 0x89, 0x4D,
                      0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g1");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x30] = {};"),
              "frame buffer g1: D=0x30 declaration");
        const std::size_t decl = r.definition.find("frame_buf[0x30]");
        const std::size_t label = r.definition.find("L_00401000:");
        check(decl != std::string::npos && label != std::string::npos &&
                  decl < label,
              "frame buffer g1: declaration precedes labels");
        check(has(r, "rt::addr32(&frame_buf[0x10])"),
              "frame buffer g1: LEA maps [ebp-0x20] to D-0x20=0x10");
        check(has(r, "rt::frame_rd32(frame_buf, 0x2c)"),
              "frame buffer g1: direct read maps [ebp-4] to 0x2c");
        check(has(r, "rt::frame_wr32(frame_buf, 0x20, ecx)"),
              "frame buffer g1: direct write maps [ebp-0x10] to 0x20");
        check(r.definition.find("local_") == std::string::npos,
              "frame buffer g1: no promoted local scalars");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "frame buffer g1: no FrameScope / frame_base");
        remember("frame buffer g1", r.definition);
    }
    // G2: push ebx; sub esp,0x10; [ebp-0x14] is below the sub-esp extent
    // because the saved push occupies 4 bytes.  P=0x14, D=0x20.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x53, 0x83, 0xEC, 0x10,
                      0x8D, 0x45, 0xEC, 0x8B, 0x4D, 0xF0, 0x89, 0x4D,
                      0xEC, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g2");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame buffer g2: P=0x14 rounds to D=0x20");
        check(has(r, "rt::addr32(&frame_buf[0xc])"),
              "frame buffer g2: LEA maps [ebp-0x14] to 0xc");
        check(has(r, "rt::frame_rd32(frame_buf, 0x10)"),
              "frame buffer g2: direct read maps [ebp-0x10] to 0x10");
        check(has(r, "rt::frame_wr32(frame_buf, 0xc, ecx)"),
              "frame buffer g2: direct write maps [ebp-0x14] to 0xc");
        check(r.definition.find("local_") == std::string::npos,
              "frame buffer g2: no promoted local scalars");
        remember("frame buffer g2", r.definition);
    }
    // G3: non-clean function with a bare EBP read keeps FrameScope, but its
    // size comes from P (sub esp,0x40), not only the scanned access A=0x10.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x40, 0x89, 0xE8,
                      0x8B, 0x4D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g3");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x40] = {};"),
              "frame buffer g3: FrameScope size is P=0x40");
        check(has(r, "rt::rd32(rt::addr32(frame_buf + 0x40) + 0xfffffff0u)"),
              "frame buffer g3: FrameScope local read emitted");
        check(r.definition.find("FrameScope") == std::string::npos,
              "frame buffer g3: no frame_buf on the non-clean path");
        remember("frame buffer g3", r.definition);
    }
    // G4: dword access at [ebp-2] crosses the EBP top (width > d); it must be
    // a manual spot rather than an out-of-bounds wr32 at 0xfffffffe.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x89, 0x45,
                      0xFE, 0xC9, 0xC3}),
            facts, abi);
        check(r.status == EmitStatus::EmittedLocalManual,
              "frame buffer g4: local manual status");
        check(has_spot_at(r, kEntry + 6, Reason::FrameSlotUnknown),
              "frame buffer g4: cross-EBP write is a frame_slot_unknown spot");
        check(r.definition.find("frame_wr32") == std::string::npos &&
                  r.definition.find(
                      "rt::wr32(rt::frame_base() + 0xfffffffeu)") ==
                      std::string::npos,
              "frame buffer g4: no out-of-bounds write emitted");
        remember("frame buffer g4", r.definition);
    }
    // G4b: P=0x10001 exceeds the 64 KiB cap after rounding (0x10010);
    // static frame_buf[] is skipped and the function uses FrameScope +
    // rt::frame_buf_ptr() so address-taken buffers are never promoted to
    // 4-byte locals.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x81, 0xEC, 0x01, 0x00, 0x01,
                      0x00, 0x8D, 0x45, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        check(r.status == EmitStatus::EmittedAuto,
              "frame buffer g4b: over-cap frame uses FrameScope");
        check(r.definition.find("std::uint8_t frame_buf[") == std::string::npos,
              "frame buffer g4b: no frame_buf declaration emitted");
        check(r.definition.find("rt::FrameScope frame_scope(") !=
                  std::string::npos,
              "frame buffer g4b: uses rt::FrameScope");
        check(r.definition.find("rt::frame_buf_ptr(") != std::string::npos,
              "frame buffer g4b: uses rt::frame_buf_ptr");
        remember("frame buffer g4b", r.definition);
    }
    // G4c: the cap only applies when frame storage is emitted.  A clean
    // no-LEA function with a huge P keeps scalar promotion and no FrameScope.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x81, 0xEC, 0x01, 0x00, 0x01,
                      0x00, 0x8B, 0x45, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g4c");
        check(has(r, "std::uint32_t local_10 = 0;"),
              "frame buffer g4c: scalar promotion stays without a LEA");
        check(r.definition.find("frame_buf") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "frame buffer g4c: no frame storage emitted");
        remember("frame buffer g4c", r.definition);
    }
    // G5: x87 memory and LEA in the same function both use frame_buf.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x45, 0xF0, 0xD9, 0x45,
                      0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g5");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};"),
              "frame buffer g5: framebuf D=0x10");
        check(has(r, "rt::addr32(&frame_buf[0x0])"),
              "frame buffer g5: LEA uses frame_buf");
        check(has(r,
                  "std::bit_cast<float>(rt::frame_rd32(frame_buf, 0x0))"),
              "frame buffer g5: x87 fld reads frame_buf");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "frame buffer g5: no frame_base / FrameScope mix");
        check(r.definition.find("local_") == std::string::npos,
              "frame buffer g5: no promoted local scalars");
        remember("frame buffer g5", r.definition);
    }
    // G6: a structural sub esp after an unrelated instruction still counts
    // in P: mov edx,[ebp+0xc]; sub esp,0x18; lea eax,[ebp-0x18].
    {
        BodyAbiResolution abi6 = make_abi();
        abi6.stack_offsets = {4};
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x55, 0x0C, 0x83, 0xEC,
                      0x18, 0x8D, 0x45, 0xE8, 0xC9, 0xC3}),
            facts, abi6);
        require_no_manual(r, "frame buffer g6");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame buffer g6: later sub esp counts in P");
        check(has(r, "rt::addr32(&frame_buf[0x8])"),
              "frame buffer g6: LEA maps [ebp-0x18] to 0x8");
        check(r.definition.find("local_") == std::string::npos,
              "frame buffer g6: no promoted local scalars");
        remember("frame buffer g6", r.definition);
    }
    // G6b: `add esp, -0x10` (imm8 F0 normalized to 0xFFFFFFF0) must be
    // sign-extended to int32 before computing the depth delta.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x83, 0xC4,
                      0xF0, 0x8D, 0x45, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g6b");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame buffer g6b: signed add esp negative immediate depth");
        check(has(r, "rt::addr32(&frame_buf[0x10])"),
              "frame buffer g6b: LEA maps [ebp-0x10] to 0x10");
        remember("frame buffer g6b", r.definition);
    }
    // G6c: a structural pop in a low-address early-return block must not
    // shrink P for a higher-address branch that later does `sub esp,0x30`.
    // Conservative P = 0x20 + 4(push ebx) + 0x30 = 0x54 -> D = 0x60.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x53,
                      0x85, 0xC0, 0x75, 0x03, 0x5B, 0xC9, 0xC3,
                      0x83, 0xEC, 0x30, 0x8D, 0x45, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame buffer g6c");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x60] = {};"),
              "frame buffer g6c: early-return pop does not reduce P");
        check(has(r, "rt::addr32(&frame_buf[0x50])"),
              "frame buffer g6c: LEA maps [ebp-0x10] to 0x50");
        remember("frame buffer g6c", r.definition);
    }
    // G6d: __SEH_prolog4 leaves ESP at EBP-(S+0x20); the first `push imm`
    // S=0x101 therefore gives P=0x121, rounded up to D=0x130.
    {
        std::vector<u8> code = bytes_of({
            0x68, 0x01, 0x01, 0x00, 0x00,  // push 0x101 (S)
            0x68, 0x00, 0x20, 0x40, 0x00,  // push imm32 handler
        });
        const auto append_call = [&](guest_ea target) {
            const guest_ea call_ea =
                kEntry + static_cast<guest_ea>(code.size());
            const std::int64_t rel =
                static_cast<std::int64_t>(target) -
                static_cast<std::int64_t>(call_ea + 5);
            const u32 rel32 = static_cast<u32>(rel);
            code.push_back(0xE8);
            for (int k = 0; k < 4; ++k) {
                code.push_back(
                    static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
            }
        };
        append_call(0x004F1230u);  // __SEH_prolog4
        code.insert(code.end(), {0x8D, 0x45, 0xF0});  // lea eax,[ebp-0x10]
        append_call(0x004F1275u);  // __SEH_epilog4
        code.push_back(0xC3);
        const BodyAbiFacts eh = make_facts(BodyFrameKind::EhEbp);
        const EmitResult r = emit_bytes(code, eh, abi);
        require_no_manual(r, "frame buffer g6d seh prolog4");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x130] = {};"),
              "frame buffer g6d: S=0x101 + 0x20 = 0x121 rounds to 0x130");
        check(has(r, "rt::addr32(&frame_buf[0x120])"),
              "frame buffer g6d: LEA maps [ebp-0x10] to 0x120");
        check(r.definition.find("FrameScope") == std::string::npos &&
                  r.definition.find("rt::frame_base()") == std::string::npos,
              "frame buffer g6d: no FrameScope/frame_base");
        remember("frame buffer g6d", r.definition);
    }
    // G7: a direct call to a dynamic alloca probe fails closed instead of
    // assuming the static frame depth.
    {
        std::vector<u8> code = bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC,
                                         0x10});
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        const std::int64_t rel =
            static_cast<std::int64_t>(0x004E7480u) -
            static_cast<std::int64_t>(call_ea + 5);
        const u32 rel32 = static_cast<u32>(rel);
        code.push_back(0xE8);
        for (int k = 0; k < 4; ++k) {
            code.push_back(static_cast<u8>((rel32 >> (8 * k)) & 0xFFu));
        }
        const std::vector<u8> tail =
            bytes_of({0x8D, 0x45, 0xF0, 0xC9, 0xC3});
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, facts, abi);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  !r.spots.empty(),
              "frame buffer g7: dynamic alloca probe fails closed");
        remember("frame buffer g7", r.definition);
    }
}

// Dynamic indexed [ebp + index*scale + disp] frame accesses share the
// contiguous frame_buf with fixed [ebp-d] accesses and compute their offset
// through the runtime-checked rt::frame_indexed_offset helper.  Malformed
// forms (disp>=0, frameless, index=EBP, FS/GS) remain fail-closed; a bare
// EBP read is a legal anchor value under the unified stack model.
void guard_frame_indexed_buffer() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    // H1: only an indexed read, no fixed LEA: still selects frame_buf.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed h1");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed h1: indexed-only enables frame_buf");
        check(has(r,
                  "rt::frame_rd32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h1: read uses checked indexed offset");
        check(has(r,
                  "rt::frame_indexed_offset(0x00000020u, ecx, "
                  "static_cast<std::int32_t>(0xfffffff0u), 0x00000004u, "
                  "0x00000004u)"),
              "frame indexed h1: index/scale/disp/width arguments");
        check(!has(r, "rt::frame_rd32(frame_buf, 0x"),
              "frame indexed h1: no unchecked constant frame_rd32");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed h1: no scalar promotion / FrameScope");
        remember("frame indexed h1", r.definition);
    }
    // H2: 8/16/32-bit writes and an indexed RMW all reuse the helper.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x88, 0x44,
                      0x8D, 0xF0, 0x66, 0x89, 0x44, 0x8D, 0xF0, 0x89,
                      0x44, 0x8D, 0xF0, 0xFF, 0x44, 0x8D, 0xF0, 0xC9,
                      0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed h2");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed h2: frame_buf declaration");
        check(has(r, "rt::frame_wr8(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h2: 8-bit write uses helper");
        check(has(r, "rt::frame_wr16(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h2: 16-bit write uses helper");
        check(has(r, "rt::frame_wr32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h2: 32-bit write uses helper");
        check(has(r, "rt::frame_rd32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h2: RMW read uses helper");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed h2: no scalar promotion / FrameScope");
        remember("frame indexed h2", r.definition);
    }
    // H3: fixed LEA and indexed access coexist in the same frame_buf.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x45,
                      0xE0, 0x8B, 0x44, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed h3");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed h3: frame_buf declaration");
        check(has(r, "rt::addr32(&frame_buf[0x0])"),
              "frame indexed h3: fixed LEA still maps to frame_buf");
        check(has(r,
                  "rt::frame_rd32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed h3: indexed read uses helper");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed h3: no scalar promotion / FrameScope");
        remember("frame indexed h3", r.definition);
    }
    // H3b: an indexed LEA in the same function as an indexed read is lowered
    // through the checked pointer-only indexed offset and shares frame_buf.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x8D, 0xF0, 0x8D, 0x4C, 0x8D, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed h3b");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};") &&
                  has(r, "rt::frame_rd32(frame_buf, "
                         "rt::frame_indexed_offset("),
              "frame indexed h3b: indexed memory still uses frame_buf");
        check(has(r,
                  "ecx = rt::addr32(&frame_buf["
                  "rt::frame_indexed_offset(0x00000020u, ecx, "
                  "static_cast<std::int32_t>(0xfffffffcu), 0x00000004u, "
                  "0x00000000u)]);"),
              "frame indexed h3b: indexed LEA uses pointer-only offset");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed h3b: no scalar promotion / FrameScope");
        remember("frame indexed h3b", r.definition);
    }
    // H4: x87 indexed memory load/store.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0xD9, 0xE8,
                      0xD9, 0x5C, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed x87 store");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed x87 store: frame_buf declaration");
        check(has(r, "rt::frame_wr32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed x87 store: fstp uses helper");
        check(!has(r, "rt::frame_base()") && !has(r, "FrameScope"),
              "frame indexed x87 store: no frame_base / FrameScope");
        remember("frame indexed x87 store", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0xD9, 0x44,
                      0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed x87 load");
        check(has(r,
                  "std::bit_cast<float>(rt::frame_rd32(frame_buf, "
                  "rt::frame_indexed_offset("),
              "frame indexed x87 load: fld uses helper");
        remember("frame indexed x87 load", r.definition);
    }
    // MMX 64-bit indexed access also goes through the same checked helper.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x0F, 0x6F,
                      0x44, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed mmx load");
        check(has(r, "rt::frame_rd64(frame_buf, rt::frame_indexed_offset("),
              "frame indexed mmx load: uses helper");
        remember("frame indexed mmx load", r.definition);
    }
    // H5: fail-closed regressions.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x8D, 0x08, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::FrameIndexed),
              "frame indexed disp>=0: stays FrameIndexed");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed disp>=0: no frame_buf / helper");
        remember("frame indexed disp>=0 manual", r.definition);
    }
    {
        const BodyAbiFacts frameless =
            make_facts(BodyFrameKind::Frameless);
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x44, 0x8D, 0xFC, 0xC3}), frameless, abi);
        check(has_spot_at(r, kEntry, Reason::FrameIndexed),
              "frame indexed frameless: stays FrameIndexed");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed frameless: no frame_buf / helper");
        remember("frame indexed frameless manual", r.definition);
    }
    {
        // A bare EBP read is a legal anchor value under the unified stack
        // model; together with the indexed access it shares the frame_buf.
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xE8,
                      0x8B, 0x44, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed bare EBP anchor");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed bare EBP anchor: frame_buf declaration");
        check(has(r, "rt::frame_rd32(frame_buf, rt::frame_indexed_offset("),
              "frame indexed bare EBP anchor: indexed read uses helper");
        check(has(r, "eax = rt::addr32(frame_buf + 0x20);"),
              "frame indexed bare EBP anchor: EBP value is the buffer top");
        check(!has_spot(r, Reason::FrameIndexed),
              "frame indexed bare EBP anchor: no FrameIndexed spot");
        remember("frame indexed bare EBP anchor", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x68, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::FrameIndexed),
              "frame indexed index=EBP: stays FrameIndexed");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed index=EBP: no frame_buf / helper");
        remember("frame indexed index=ebp manual", r.definition);
    }
    for (const unsigned prefix : {0x64u, 0x65u}) {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, prefix, 0x8B,
                      0x44, 0x4D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        const std::string seg = prefix == 0x64u ? "fs" : "gs";
        check(has_spot_at(r, kEntry + 6, Reason::FrameIndexed),
              "frame indexed " + seg + ": stays FrameIndexed");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset") &&
                  !has(r, "rt::" + seg + "_"),
              "frame indexed " + seg + ": no frame_buf / helper");
        remember("frame indexed " + seg + " manual", r.definition);
    }
}

// Every mergeable [ebp-d] local slot becomes a real C++ local
// (local_<hex>) declared before all labels, with no FrameScope / frame_base
// left. Mixed 8/16/32-bit accesses merge with the same masks as argN /
// partial GPR writes; x87 f32/f64 locals keep their bit pattern through
// std::bit_cast. Fixed local LEAs are address-taken through
// rt::addr32(&local_<hex>); bare EBP reads / 80-bit / >8-byte intervals /
// indexed EBP / ESP-relative keep the frame_base() fallback.
void guard_local_promotion() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0xFC, 0x89, 0x45,
                      0xF8, 0x66, 0x8B, 0x4D, 0xFC, 0x66, 0x89, 0x4D,
                      0xFC, 0x8A, 0x55, 0xFC, 0x88, 0x55, 0xFC, 0x66,
                      0x8B, 0x75, 0xF8, 0x66, 0x89, 0x75, 0xF8, 0x8A,
                      0x55, 0xF8, 0x88, 0x55, 0xF8, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "local promotion");
        check(has(r, "std::uint32_t local_04 = 0;"),
              "local promotion: local_04 declaration");
        check(has(r, "std::uint32_t local_08 = 0;"),
              "local promotion: local_08 declaration");
        check(has(r, "eax = local_04;"),
              "local promotion: 32-bit read uses local_04");
        check(has(r, "local_08 = eax;"),
              "local promotion: 32-bit write uses local_08");
        check(has(r, "0x0000ffffu") && has(r, "0x000000ffu"),
              "local promotion: 8/16-bit read/write masks emitted");
        const std::size_t decl = r.definition.find("local_04");
        const std::size_t label = r.definition.find("L_00401000:");
        check(decl != std::string::npos && label != std::string::npos &&
                  decl < label,
              "local promotion: declarations precede labels");
        check(r.definition.find("rt::frame_base()") == std::string::npos,
              "local promotion: no frame_base for clean locals");
        check(r.definition.find("FrameScope") == std::string::npos,
              "local promotion: no FrameScope for clean locals");
        remember("local promotion", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0xD9, 0x45, 0xFC, 0xD9, 0x5D,
                      0xFC, 0xDD, 0x45, 0xF0, 0xDD, 0x5D, 0xF0, 0xC9,
                      0xC3}),
            facts, abi);
        require_no_manual(r, "local promotion x87");
        check(has(r, "std::uint32_t local_04 = 0;"),
              "local promotion x87: 32-bit slot");
        check(has(r, "std::uint64_t local_10 = 0;"),
              "local promotion x87: 64-bit slot");
        check(has(r, "std::bit_cast<float>(local_04)"),
              "local promotion x87: f32 load bit_cast");
        check(has(r, "std::bit_cast<std::uint32_t>(static_cast<float>(fp0))"),
              "local promotion x87: f32 store bit_cast");
        check(has(r, "std::bit_cast<double>(static_cast<std::uint64_t>(local_10))"),
              "local promotion x87: f64 load bit_cast");
        check(has(r, "std::bit_cast<std::uint64_t>(fp0)"),
              "local promotion x87: f64 store bit_cast");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "local promotion x87: no frame_base / FrameScope");
        remember("local promotion x87", r.definition);
    }
    {
        // A fixed local LEA switches the whole function to frame_buf:
        // direct reads and the guest address share the same byte buffer.
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0xFC, 0x8D, 0x45,
                      0xFC, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "local promotion lea");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};"),
              "local promotion lea: frame_buf declaration");
        check(has(r, "eax = rt::frame_rd32(frame_buf, 0xc);"),
              "local promotion lea: direct read uses frame_buf");
        check(has(r, "eax = rt::addr32(&frame_buf[0xc]);"),
              "local promotion lea: LEA uses frame_buf address");
        check(r.definition.find("local_") == std::string::npos,
              "local promotion lea: no promoted local scalars");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "local promotion lea: no frame_base / FrameScope");
        check(!has_spot(r, Reason::ArgAddressTaken),
              "local promotion lea: no ArgAddressTaken");
        remember("local promotion lea", r.definition);
    }
    {
        // A LEA into the middle of a dword slot maps to the exact buffer
        // byte (final guest displacement, no extra slot offset).
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0xF0, 0x8D, 0x4D,
                      0xF2, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "local promotion lea subbyte");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};"),
              "local promotion lea subbyte: frame_buf declaration");
        check(has(r, "eax = rt::frame_rd32(frame_buf, 0x0);"),
              "local promotion lea subbyte: direct read uses frame_buf");
        check(has(r, "ecx = rt::addr32(&frame_buf[0x2]);"),
              "local promotion lea subbyte: exact buffer byte address");
        check(r.definition.find("local_") == std::string::npos,
              "local promotion lea subbyte: no promoted local scalars");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "local promotion lea subbyte: no frame_base / FrameScope");
        remember("local promotion lea subbyte", r.definition);
    }
}

// Fixed local / stack-argument LEAs lower to the address of the promoted C++
// local / parameter: rt::addr32(&local_<hex>) and rt::addr32(&argN), with the
// sub-byte displacement added when the slot byte is offset. Stack arguments
// stay C++ parameters (no entry spill). Indexed EBP with clean frame_buf mode
// is handled by guard_frame_indexed_lea; the [ebp+0..7] gap, ESP-relative LEAs,
// empty (D==0) frames and unrecognized frames stay ArgAddressTaken fail-closed.
void guard_frame_lea_lowering() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    {
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x45, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame local lea");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};"),
              "frame local lea: frame_buf declaration");
        check(has(r, "eax = rt::addr32(&frame_buf[0x0]);"),
              "frame local lea: frame_buf address expression");
        check(r.definition.find("local_") == std::string::npos,
              "frame local lea: no promoted local scalars");
        check(r.definition.find("rt::frame_base()") == std::string::npos &&
                  r.definition.find("FrameScope") == std::string::npos,
              "frame local lea: no frame_base / FrameScope");
        check(!has_spot(r, Reason::ArgAddressTaken),
              "frame local lea: no ArgAddressTaken");
        remember("frame local lea", r.definition);
    }
    {
        BodyAbiResolution abi = make_abi();
        abi.stack_offsets = {0};
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.ebp_disp = 8;
        arg0.width_bits = 32;
        abi.stack_params = {arg0};
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x45, 0x08, 0x8B, 0x4D,
                      0x08, 0x89, 0x4D, 0x08, 0x8D, 0x45, 0x0B, 0xD9,
                      0x45, 0x08, 0xD9, 0x5D, 0x08, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame arg lea");
        check(has(r, "std::uint32_t arg0"),
              "frame arg lea: arg0 parameter stays");
        check(has(r, "eax = rt::addr32(&arg0);"),
              "frame arg lea: arg0 address via rt::addr32");
        check(has(r, "eax = (rt::addr32(&arg0) + 0x00000003u);"),
              "frame arg lea: arg0+3 sub-byte address");
        check(has(r, "ecx = arg0;"),
              "frame arg lea: read stays on arg0");
        check(has(r, "arg0 = ecx;"),
              "frame arg lea: write stays on arg0");
        check(has(r, "fp0 = static_cast<double>(std::bit_cast<float>(arg0));"),
              "frame arg lea: x87 read stays on arg0");
        check(has(r, "arg0 = std::bit_cast<std::uint32_t>(static_cast<float>(fp0));"),
              "frame arg lea: x87 write stays on arg0");
        check(r.definition.find("FrameScope") == std::string::npos &&
                  r.definition.find("rt::frame_base()") == std::string::npos,
              "frame arg lea: no FrameScope / frame_base");
        check(r.definition.find("rt::wr32(rt::frame_base()") == std::string::npos,
              "frame arg lea: no entry spill");
        check(!has_spot(r, Reason::ArgAddressTaken),
              "frame arg lea: no ArgAddressTaken");
        remember("frame arg lea", r.definition);
    }
    {
        BodyAbiResolution abi = make_abi();
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.ebp_disp = 8;
        arg0.width_bits = 64;
        abi.stack_params = {arg0};
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x45, 0x08, 0x8D, 0x4D,
                      0x0C, 0xDD, 0x45, 0x08, 0xDD, 0x5D, 0x08, 0xC9,
                      0xC3}),
            facts, abi);
        require_no_manual(r, "frame arg64 lea");
        check(has(r, "std::uint64_t arg0"),
              "frame arg64 lea: 64-bit parameter stays");
        check(has(r, "eax = rt::addr32(&arg0);") &&
                  has(r, "ecx = (rt::addr32(&arg0) + 0x00000004u);"),
              "frame arg64 lea: arg0 and sub-word addresses");
        check(has(r, "fp0 = std::bit_cast<double>(static_cast<std::uint64_t>(arg0));"),
              "frame arg64 lea: x87 64-bit read stays on arg0");
        check(has(r, "arg0 = std::bit_cast<std::uint64_t>(fp0);"),
              "frame arg64 lea: x87 64-bit write stays on arg0");
        check(r.definition.find("FrameScope") == std::string::npos &&
                  r.definition.find("rt::frame_base()") == std::string::npos,
              "frame arg64 lea: no FrameScope / frame_base");
        check(!has_spot(r, Reason::ArgAddressTaken),
              "frame arg64 lea: no ArgAddressTaken");
        remember("frame arg64 lea", r.definition);
    }
    {
        const BodyAbiResolution abi = make_abi();
        const EmitResult gap = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x45, 0x04, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot(gap, Reason::ArgAddressTaken),
              "frame lea gap: ArgAddressTaken fail-closed");
        remember("frame lea gap", gap.definition);
        const EmitResult esp = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x44, 0x24, 0x04, 0xC9,
                      0xC3}),
            facts, abi);
        check(has_spot(esp, Reason::ArgAddressTaken),
              "frame lea esp: ArgAddressTaken fail-closed");
        remember("frame lea esp", esp.definition);
        // Clean but empty frame (P=A=0 => D=0): the indexed LEA still stays
        // fail-closed and must not fabricate a zero-sized frame_buf.
        const EmitResult indexed_empty = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x44, 0x8D, 0xFC, 0xC9,
                      0xC3}),
            facts, abi);
        check(has_spot(indexed_empty, Reason::ArgAddressTaken),
              "frame lea indexed empty frame: ArgAddressTaken fail-closed");
        check(indexed_empty.definition.find("frame_buf") ==
                      std::string::npos &&
                  indexed_empty.definition.find("frame_indexed_offset") ==
                      std::string::npos,
              "frame lea indexed empty frame: no frame_buf / helper");
        remember("frame lea indexed empty frame", indexed_empty.definition);
        const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
        const EmitResult unknown = emit_bytes(
            bytes_of({0x8D, 0x45, 0xF0, 0xC3}), frameless, abi);
        check(has_spot(unknown, Reason::ArgAddressTaken),
              "frame lea unrecognized frame: ArgAddressTaken fail-closed");
        check(unknown.definition.find("rt::addr32") == std::string::npos,
              "frame lea unrecognized frame: no addr32 emitted");
        remember("frame lea unrecognized", unknown.definition);
    }
}

// Indexed EBP LEA in a clean, non-empty frame_buf function lowers to
// rt::addr32(&frame_buf[rt::frame_indexed_offset(D, idx, disp, scale, 0)]).
// The width-0 argument marks a pointer-only computation.  Every indexed LEA
// whose form is not a clean negative-displacement GPR32 base=EBP access stays
// ArgAddressTaken fail-closed: disp>=0, index=EBP, FS/GS, empty frames and
// frameless bodies never enter the frame_buf path. A relation-known ESP base
// is normalized to the same EBP coordinate instead of being rejected by
// register identity.
void guard_frame_indexed_lea() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    // Only an indexed LEA (no fixed LEA, no indexed memory access) selects
    // frame_buf as long as the function has a non-empty frame.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x44,
                      0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed lea only");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed lea only: indexed LEA enables frame_buf");
        check(has(r,
                  "eax = rt::addr32(&frame_buf["
                  "rt::frame_indexed_offset(0x00000020u, ecx, "
                  "static_cast<std::int32_t>(0xfffffff0u), 0x00000004u, "
                  "0x00000000u)]);"),
              "frame indexed lea only: checked pointer-only address");
        check(!has_spot(r, Reason::ArgAddressTaken) &&
                  !has_spot(r, Reason::FrameIndexed),
              "frame indexed lea only: no manual spots");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed lea only: no scalar promotion / FrameScope");
        remember("frame indexed lea only", r.definition);
    }
    // An indexed LEA and a fixed [ebp-d] LEA coexist in the same frame_buf.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x45,
                      0xE0, 0x8D, 0x54, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed lea fixed coexist");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed lea fixed coexist: frame_buf declaration");
        check(has(r, "eax = rt::addr32(&frame_buf[0x0]);"),
              "frame indexed lea fixed coexist: fixed LEA still maps to buffer");
        check(has(r,
                  "edx = rt::addr32(&frame_buf["
                  "rt::frame_indexed_offset(0x00000020u, ecx, "
                  "static_cast<std::int32_t>(0xfffffff0u), 0x00000004u, "
                  "0x00000000u)]);"),
              "frame indexed lea fixed coexist: indexed LEA address");
        check(!has(r, "local_") && !has(r, "FrameScope") &&
                  !has(r, "rt::frame_base()"),
              "frame indexed lea fixed coexist: no scalar promotion / FrameScope");
        remember("frame indexed lea fixed coexist", r.definition);
    }
    // scale=1 with a disp32 (the 0x004F38F6 multi-byte-string shape).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x81, 0xEC, 0x10, 0x01, 0x00,
                      0x00, 0x8D, 0x94, 0x0D, 0xFC, 0xFE, 0xFF, 0xFF,
                      0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed lea scale1");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x110] = {};"),
              "frame indexed lea scale1: frame_buf declaration");
        check(has(r,
                  "edx = rt::addr32(&frame_buf["
                  "rt::frame_indexed_offset(0x00000110u, ecx, "
                  "static_cast<std::int32_t>(0xfffffefcu), 0x00000001u, "
                  "0x00000000u)]);"),
              "frame indexed lea scale1: scale=1 disp32 arguments");
        remember("frame indexed lea scale1", r.definition);
    }
    // disp >= 0 stays ArgAddressTaken.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x44,
                      0x8D, 0x08, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::ArgAddressTaken),
              "frame indexed lea disp>=0: stays ArgAddressTaken");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed lea disp>=0: no frame_buf / helper");
        remember("frame indexed lea disp>=0 manual", r.definition);
    }
    // index=EBP stays ArgAddressTaken.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x44,
                      0xAD, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::ArgAddressTaken),
              "frame indexed lea index=ebp: stays ArgAddressTaken");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed lea index=ebp: no frame_buf / helper");
        remember("frame indexed lea index=ebp manual", r.definition);
    }
    // ESP base with a known relation normalizes to the same EBP coordinate
    // and uses the runtime-checked indexed offset; the old ESP-base rejection
    // was a register-identity proxy, not a region proof.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x44,
                      0x8C, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed lea esp base");
        check(has(r,
                  "eax = rt::addr32(&frame_buf["
                  "rt::frame_indexed_offset(0x00000020u, ecx, "
                  "static_cast<std::int32_t>(0xffffffdcu), 0x00000004u, "
                  "0x00000000u)]);"),
              "frame indexed lea esp base: ESP EBP-0x20 normalized indexed LEA");
        check(!has_spot(r, Reason::ArgAddressTaken),
              "frame indexed lea esp base: no ArgAddressTaken spot");
        remember("frame indexed lea esp base lowered", r.definition);
    }
    // Stack-neutral alignment NOP `lea esp, [esp+0]` (8D 64 24 00) must not
    // disable frame_buffer_mode_ or reject indexed [ebp+idx-disp] accesses.
    {
        const EmitResult r = emit_bytes(
            bytes_of({
                0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
                0x81, 0xEC, 0x20, 0x01, 0x00, 0x00,  // sub esp, 0x120
                0x8D, 0x64, 0x24, 0x00,              // lea esp, [esp+0]
                0x80, 0xBC, 0x05, 0xEF, 0xFE, 0xFF, 0xFF, 0x5C,  // cmp byte ptr [ebp+eax-0x111], 0x5C
                0x74, 0x02,                          // je +2
                0x31, 0xC0,                          // xor eax, eax
                0xC9, 0xC3,                          // leave; ret
            }),
            facts, abi);
        check(r.status == EmitStatus::EmittedAuto,
              "frame indexed with lea esp,[esp+0]: emitted_auto");
        check(!has_spot(r, Reason::FrameIndexed),
              "frame indexed with lea esp,[esp+0]: no frame_indexed spot");
        check(has(r, "frame_indexed_offset"),
              "frame indexed with lea esp,[esp+0]: uses frame_indexed_offset");
        remember("frame indexed with lea esp,[esp+0]", r.definition);
    }
    // FS/GS prefixes stay ArgAddressTaken and never reach segment helpers.
    for (const unsigned prefix : {0x64u, 0x65u}) {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, prefix, 0x8D,
                      0x44, 0x8D, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        const std::string seg = prefix == 0x64u ? "fs" : "gs";
        check(has_spot_at(r, kEntry + 6, Reason::ArgAddressTaken),
              "frame indexed lea " + seg + ": stays ArgAddressTaken");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset") &&
                  !has(r, "rt::" + seg + "_"),
              "frame indexed lea " + seg + ": no frame_buf / helper");
        remember("frame indexed lea " + seg + " manual", r.definition);
    }
    // A bare EBP read is a legal anchor value and no longer vetoes the frame
    // image; the indexed LEA shares the buffer with the anchor.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xE8,
                      0x8D, 0x44, 0x8D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "frame indexed lea bare EBP anchor");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x20] = {};"),
              "frame indexed lea bare EBP anchor: frame_buf declaration");
        check(has(r, "eax = rt::addr32(frame_buf + 0x20);"),
              "frame indexed lea bare EBP anchor: EBP value is buffer top");
        check(has(r, "rt::frame_indexed_offset(0x00000020u, ecx, "
                     "static_cast<std::int32_t>(0xfffffff0u), 0x00000004u, "
                     "0x00000000u)"),
              "frame indexed lea bare EBP anchor: indexed LEA uses helper");
        remember("frame indexed lea bare EBP anchor", r.definition);
    }
    // Frameless body: no frame exists to map the indexed LEA onto.
    {
        const BodyAbiFacts frameless =
            make_facts(BodyFrameKind::Frameless);
        const EmitResult r = emit_bytes(
            bytes_of({0x8D, 0x44, 0x8D, 0xFC, 0xC3}), frameless, abi);
        check(has_spot_at(r, kEntry, Reason::ArgAddressTaken),
              "frame indexed lea frameless: stays ArgAddressTaken");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "frame indexed lea frameless: no frame_buf / helper");
        remember("frame indexed lea frameless manual", r.definition);
    }
}

// Unified StandardEbp stack anchors: ESP and EBP are both relation-decorated
// frame addresses. Relation-known ESP-relative operands share the EBP frame
// coordinate (FrameLocal/FrameIndexed/StackParam); truly unknown/clobbered
// ESP, stack-register indices, cross-region widths, segment overrides,
// pending address-taking, dynamic-alloca non-pending accesses and
// call-through-local stay fail-closed. Static __alloca_probe allocation is
// part of the relation but never feeds the frame size D.
void guard_unified_stack_anchors() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    const auto count = [](const std::string& s, const std::string& needle) {
        std::size_t n = 0;
        std::size_t pos = 0;
        while ((pos = s.find(needle, pos)) != std::string::npos) {
            ++n;
            pos += needle.size();
        }
        return n;
    };
    const auto append_call = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };

    // Positive A (sub_4DA000 shape): StandardEbp + prologue frame +
    // __alloca_probe_16 + indexed [ebp+ecx*4-0x20] fstp/fld/lea + an ESP call
    // argument write reserved with `sub esp,8; fstp qword [esp]; call f(2)`.
    // One FrameScope(D), one frame_buf pointer and one dyn_esp declaration;
    // fixed locals and indexed accesses share that buffer.
    {
        constexpr guest_ea kCallee = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.cleanup = CleanupOwner::Caller;
        callee.ret_imm_bytes = 0;
        for (u32 k = 0; k < 2; ++k) {
            BodyStackArg arg{};
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            callee.stack_params.push_back(arg);
            callee.stack_offsets.push_back(k * 4u);
        }
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{kCallee, &callee, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,                    // sub esp, 0x20
            0xB8, 0x10, 0x00, 0x00, 0x00,        // mov eax, 0x10
        };
        append_call(code, 0x004EEB20u);          // __alloca_probe_16
        code.insert(code.end(), {
            0xD9, 0xE8,                          // fld1
            0xD9, 0x5C, 0x8D, 0xE0,              // fstp dword [ebp+ecx*4-0x20]
            0xD9, 0x44, 0x8D, 0xE0,              // fld dword [ebp+ecx*4-0x20]
            0xDD, 0xD8,                          // fstp st(0)
            0x8D, 0x54, 0x8D, 0xE0,              // lea edx, [ebp+ecx*4-0x20]
            0x83, 0xEC, 0x08,                    // sub esp, 8
            0xD9, 0xE8,                          // fld1
            0xDD, 0x1C, 0x24,                    // fstp qword [esp]
        });
        append_call(code, kCallee);
        code.insert(code.end(), {0x83, 0xC4, 0x08, 0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi, &idx);
        require_no_manual(r, "unified anchors sub_4DA000 shape");
        check(has(r, "rt::FrameScope frame_scope(0x00000030u);") &&
                  has(r, "rt::frame_buf_ptr_uninit(0x00000030u)"),
              "unified anchors sub_4DA000 shape: one FrameScope(D) + uninitialized frame_buf");
        check(count(r.definition, "rt::FrameScope frame_scope(") == 1 &&
                  count(r.definition, "frame_buf_ptr") == 1 &&
                  count(r.definition,
                        "std::uint32_t dyn_esp = 0;") == 1 &&
                  count(r.definition, "frame_scope.alloca_16(") == 1,
              "unified anchors sub_4DA000 shape: unique frame storage and dyn_esp");
        check(!has(r, "alignas(16) std::uint8_t frame_buf") &&
                  !has(r, "MANUAL @"),
              "unified anchors sub_4DA000 shape: no host frame_buf / manual spot");
        check(has(r, "rt::frame_indexed_offset(0x00000030u, ecx, "
                     "static_cast<std::int32_t>(0xffffffe0u), 0x00000004u, "
                     "0x00000000u)"),
              "unified anchors sub_4DA000 shape: indexed LEA uses checked offset");
        check(has(r, "rt::frame_rd32(frame_buf, "
                     "rt::frame_indexed_offset(0x00000030u, ecx, "
                     "static_cast<std::int32_t>(0xffffffe0u), 0x00000004u, "
                     "0x00000004u))"),
              "unified anchors sub_4DA000 shape: indexed fld uses checked offset");
        remember("unified anchors sub_4DA000 shape", r.definition);
    }

    // Positive B: [ebp-0x10] and the relation-known ESP coordinate ESP+0x10
    // (ESP = EBP-0x20) resolve to the same frame_buf byte.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0x45,
                      0xF0, 0x8D, 0x55, 0xF0, 0x8B, 0x44, 0x24, 0x10,
                      0x8B, 0x4D, 0xF0, 0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "unified anchors ebp/esp same coordinate");
        check(has(r, "rt::frame_wr32(frame_buf, 0x10, eax);") &&
                  has(r, "edx = rt::addr32(&frame_buf[0x10]);"),
              "unified anchors ebp/esp same coordinate: write/LEA share offset");
        check(count(r.definition, "rt::frame_rd32(frame_buf, 0x10)") == 2,
              "unified anchors ebp/esp same coordinate: both reads share offset");
        check(!has(r, "rt::frame_base()") && !has(r, "esp"),
              "unified anchors ebp/esp same coordinate: no frame_base / esp text");
        remember("unified anchors ebp/esp same coordinate", r.definition);
    }

    // Positive C: framed ESP access into the declared argument region maps to
    // the same StackParam as the EBP argument access.
    {
        const BodyAbiResolution stack_abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x24, 0x28, 0x8D, 0x4C, 0x24, 0x28, 0xC9, 0xC3}),
            facts, stack_abi);
        require_no_manual(r, "unified anchors framed esp stack arg");
        check(has(r, "eax = arg0;") && has(r, "ecx = rt::addr32(&arg0);"),
              "unified anchors framed esp stack arg: maps to arg0");
        check(!has_spot(r, Reason::EspRelative) &&
                  !has_spot(r, Reason::FrameSlotUnknown),
              "unified anchors framed esp stack arg: no esp_relative/frame_slot_unknown");
        remember("unified anchors framed esp stack arg", r.definition);
    }

    // Positive D: static __alloca_probe contributes to the ESP relation but
    // not to D; the post-probe [esp+4] lands at EBP-0xC.
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,
            0xB8, 0x00, 0x01, 0x00, 0x00,        // mov eax, 0x100
        };
        append_call(code, 0x004E7480u);          // __alloca_probe
        code.insert(code.end(), {0x8D, 0x45, 0xF0, 0xC9, 0xC3});
        const EmitResult d = emit_bytes(code, facts, abi);
        require_no_manual(d, "unified anchors probe not in D");
        check(has(d, "alignas(16) std::uint8_t frame_buf[0x10] = {};") &&
                  !has(d, "frame_buf[0x110]") &&
                  !has(d, "FrameScope"),
              "unified anchors probe not in D: D stays 0x10 (probe 0x100 excluded)");
        check(has(d, "rt::addr32(&frame_buf[0x0])"),
              "unified anchors probe not in D: fixed LEA maps to frame_buf");
        remember("unified anchors probe not in D", d.definition);
    }
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,
            0xB8, 0x10, 0x00, 0x00, 0x00,        // mov eax, 0x10
        };
        append_call(code, 0x004E7480u);          // __alloca_probe
        code.insert(code.end(), {0x8B, 0x44, 0x24, 0x04, 0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi);
        require_no_manual(r, "unified anchors static probe esp coordinate");
        check(has(r, "rt::rd32(rt::addr32(frame_buf + 0x10) + 0xfffffff4u)") &&
                  has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};"),
              "unified anchors static probe esp coordinate: [esp+4] == EBP-0xC");
        remember("unified anchors static probe esp coordinate", r.definition);
    }

    // Negative: an unknown/clobbered ESP read stays fail-closed.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x89, 0xC4, 0x8B, 0x44, 0x24,
                      0x08, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 5, Reason::EspRelative),
              "unified anchors clobbered esp: [esp+8] stays EspRelative");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors clobbered esp: no frame_buf / helper");
        remember("unified anchors clobbered esp", r.definition);
    }
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x89, 0xC4, 0x8B, 0x44, 0x8C,
                      0xF0, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 5, Reason::EspRelative),
              "unified anchors clobbered esp indexed: [esp+ecx*4-0x10] stays EspRelative");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors clobbered esp indexed: no frame_buf / helper");
        remember("unified anchors clobbered esp indexed", r.definition);
    }

    // Negative: a direct call with unknown stack effect makes the following
    // non-pending [esp+8] fail closed.
    {
        std::vector<u8> code = {0x55, 0x89, 0xE5};
        append_call(code, 0x00401100u);
        code.insert(code.end(), {0x8B, 0x44, 0x24, 0x08, 0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi);
        check(has_spot_at(r, kEntry + 8, Reason::EspRelative),
              "unified anchors unknown call effect: [esp+8] stays EspRelative");
        check(!has(r, "frame_buf"),
              "unified anchors unknown call effect: no frame_buf");
        remember("unified anchors unknown call effect", r.definition);
    }

    // Negative: anchor registers used as an index ([esp+ebp*4], [eax+ebp*4]).
    {
        const EmitResult esp_idx = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x04, 0xAC, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(esp_idx, kEntry + 3, Reason::EspRelative),
              "unified anchors esp+ebp*4: stays EspRelative");
        check(!has(esp_idx, "frame_buf") &&
                  !has(esp_idx, "frame_indexed_offset"),
              "unified anchors esp+ebp*4: no frame_buf / helper");
        remember("unified anchors eax esp index", esp_idx.definition);
        const EmitResult ebp_idx = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x04, 0xA8, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(ebp_idx, kEntry + 3, Reason::FrameIndexed),
              "unified anchors eax+ebp*4: stays FrameIndexed");
        check(!has(ebp_idx, "frame_buf") &&
                  !has(ebp_idx, "frame_indexed_offset"),
              "unified anchors eax+ebp*4: no frame_buf / helper");
        remember("unified anchors eax ebp index", ebp_idx.definition);
    }

    // Negative: a dword at [ESP-2] crosses EBP (width > d) and the frame
    // region; an FS-prefixed ESP stack access keeps segment semantics.
    {
        const EmitResult cross = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x8B, 0x44,
                      0x24, 0x0E, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(cross, kEntry + 6, Reason::FrameSlotUnknown),
              "unified anchors cross-EBP ESP dword: FrameSlotUnknown");
        check(!has(cross, "frame_buf"),
              "unified anchors cross-EBP ESP dword: no frame_buf");
        remember("unified anchors cross-EBP ESP dword", cross.definition);
    }
    for (const unsigned prefix : {0x64u, 0x65u}) {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, prefix, 0x8B,
                      0x44, 0x24, 0x04, 0xC9, 0xC3}),
            facts, abi);
        const std::string seg = prefix == 0x64u ? "fs" : "gs";
        check(has_spot_at(r, kEntry + 6, Reason::EspRelative),
              "unified anchors " + seg + " esp: stays EspRelative");
        check(!has(r, "frame_buf") && !has(r, "rt::" + seg + "_"),
              "unified anchors " + seg + " esp: no frame_buf / segment helper");
        remember("unified anchors " + seg + " esp manual", r.definition);
    }

    // Negative: an un-materialized pending push slot may not be addressed by
    // LEA (taking its address must stay fail-closed).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x50, 0x8D, 0x0C, 0x24, 0xC9,
                      0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 4, Reason::ArgAddressTaken),
              "unified anchors pending LEA: ArgAddressTaken");
        check(!has(r, "rt::addr32(&frame_buf[") &&
                  !has(r, "frame_indexed_offset"),
              "unified anchors pending LEA: no frame address emitted");
        remember("unified anchors pending LEA", r.definition);
    }

    // Negative: after __alloca_probe_16 a non-pending [esp+4] read is
    // dynamic and stays fail-closed.
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,
            0xB8, 0x20, 0x00, 0x00, 0x00,        // mov eax, 0x20
        };
        append_call(code, 0x004EEB20u);          // __alloca_probe_16
        code.insert(code.end(), {0x8B, 0x44, 0x24, 0x04, 0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi);
        check(has_spot_at(r, kEntry + 13, Reason::EspRelative),
              "unified anchors dyn non-pending esp read: EspRelative");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors dyn non-pending esp read: no frame_buf / helper");
        remember("unified anchors dyn non-pending esp read", r.definition);
    }

    // Negative: an indexed LEA on an empty (D=0) frame stays fail-closed.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x8D, 0x44, 0x8C, 0xFC, 0xC9,
                      0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::ArgAddressTaken),
              "unified anchors empty frame indexed LEA: ArgAddressTaken");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors empty frame indexed LEA: no frame_buf / helper");
        remember("unified anchors empty frame indexed LEA", r.definition);
    }

    // Negative: `call [ebp-d]` still vetoes the frame image (the indexed LEA
    // that would otherwise lower stays ArgAddressTaken) and the indirect call
    // through a local stays fail-closed.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x44,
                      0x8D, 0xF0, 0xFF, 0x55, 0xFC, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::ArgAddressTaken),
              "unified anchors call [ebp-4]: indexed LEA stays ArgAddressTaken");
        check(r.status == EmitStatus::EmittedLocalManual &&
                  !r.spots.empty() &&
                  !has(r, "frame_indexed_offset"),
              "unified anchors call [ebp-4]: no frame image / helper");
        remember("unified anchors call through local", r.definition);
    }

    // Negative (B1): an indirect call has an unknown stack effect, so the
    // following [esp+4] must not be normalized to an EBP frame local; the
    // call itself and the post-call access stay fail-closed.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0xFF, 0xD2,
                      0x8B, 0x44, 0x24, 0x04, 0xC9, 0xC3}),
            facts, abi);
        bool call_spot = false;
        for (const ManualSpot& spot : r.spots) {
            if (spot.ea == kEntry + 6) call_spot = true;
        }
        check(r.status == EmitStatus::EmittedLocalManual && call_spot,
              "unified anchors indirect call: call edx stays manual");
        check(has_spot_at(r, kEntry + 8, Reason::EspRelative),
              "unified anchors indirect call: [esp+4] stays EspRelative");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors indirect call: no frame_buf / helper");
        remember("unified anchors indirect call", r.definition);
    }

    // Negative (B2): ESP value materialization with an un-materialized
    // pending slot (push eax / mov ebx,esp / mov ecx,[ebx]) must fail closed;
    // the pending value must not be read back from zeroed frame memory.
    {
        constexpr guest_ea kCallee = 0x00401100u;
        BodyAbiResolution callee = make_abi();
        callee.cleanup = CleanupOwner::Callee;
        callee.ret_imm_bytes = 4;
        BodyStackArg arg{};
        arg.stack_off = 0;
        arg.width_bits = 32;
        callee.stack_params.push_back(arg);
        callee.stack_offsets.push_back(0);
        std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{kCallee, &callee, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,
            0xB8, 0x78, 0x56, 0x34, 0x12,        // mov eax, 0x12345678
            0x50,                                // push eax (pending, non-addr-slot)
            0x89, 0xE3,                          // mov ebx, esp
            0x8B, 0x0B,                          // mov ecx, [ebx]
        };
        append_call(code, kCallee);
        code.insert(code.end(), {0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi, &idx);
        check(r.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(r, kEntry + 9, Reason::FrameRegisterRead),
              "unified anchors pending ESP value: mov ebx,esp fails closed");
        check(!has(r, "ebx = (rt::addr32(frame_buf") &&
                  !has(r, "frame_buf"),
              "unified anchors pending ESP value: no ESP anchor materialized / frame_buf");
        remember("unified anchors pending ESP value", r.definition);
    }

    // Negative (R2-1): with an addr-slot (EspSlot) pending stack, a
    // `mov reg,esp` may only take the legacy EspSlot bridge value; the
    // relation value must not appear as a second ESP value.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xC8,
                      0x83, 0xEC, 0x1C, 0x8B, 0xCC, 0x89, 0xEC, 0x5D,
                      0xC3}),
            facts, abi);
        require_no_manual(r, "unified anchors addr-slot pending mov reg esp");
        check(has(r, "0xffffffa4u") && !has(r, "0xffffffc4u"),
              "unified anchors addr-slot pending mov reg esp: only legacy EspSlot value");
        remember("unified anchors addr-slot pending mov reg esp", r.definition);
    }

    // Negative (R2-1/R2-6): push esp / arithmetic ESP reads with an addr-slot
    // pending stack must fail closed rather than materializing a relation
    // ESP value.
    {
        const EmitResult push_esp = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xC8,
                      0x83, 0xEC, 0x1C, 0x54, 0x89, 0xEC, 0x5D, 0xC3}),
            facts, abi);
        check(push_esp.status == EmitStatus::EmittedLocalManual &&
                  !push_esp.spots.empty(),
              "unified anchors addr-slot pending push esp: fail-closed");
        check(!has(push_esp, "0xffffffc4u"),
              "unified anchors addr-slot pending push esp: no relation ESP value");
        remember("unified anchors addr-slot pending push esp",
                 push_esp.definition);
        const EmitResult add_operand_esp = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xC8,
                      0x83, 0xEC, 0x1C, 0x50, 0x03, 0xC4, 0x89, 0xEC,
                      0x5D, 0xC3}),
            facts, abi);
        check(add_operand_esp.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(add_operand_esp, kEntry + 12,
                              Reason::FrameRegisterRead),
              "unified anchors pending add eax,esp: fail-closed");
        check(!has(add_operand_esp, "0xffffffc0u"),
              "unified anchors pending add eax,esp: no relation ESP value");
        remember("unified anchors pending add eax esp",
                 add_operand_esp.definition);
        const EmitResult add_slot_esp = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x89, 0xC8,
                      0x83, 0xEC, 0x1C, 0x8B, 0xCC, 0x03, 0xC4, 0x89,
                      0xEC, 0x5D, 0xC3}),
            facts, abi);
        check(add_slot_esp.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(add_slot_esp, kEntry + 13,
                              Reason::FrameRegisterRead),
              "unified anchors addr-slot pending add eax,esp: fail-closed");
        check(!has(add_slot_esp, "0xffffffc4u"),
              "unified anchors addr-slot pending add eax,esp: no relation ESP value");
        remember("unified anchors addr-slot pending add eax esp",
                 add_slot_esp.definition);
    }

    // Negative (S2): a pending-slot read after push is rejected at emission
    // (the check pass is optimistic until the pending flow exists).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x50, 0x8B, 0x0C, 0x24, 0xC9,
                      0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 4, Reason::EspRelative),
              "unified anchors pending read: [esp] stays EspRelative");
        check(!has(r, "frame_buf"),
              "unified anchors pending read: no frame_buf");
        remember("unified anchors pending read", r.definition);
    }

    // Negative (S6): a clobbered-ESP write shape must not keep feasible=true
    // and enable the frame image for the indexed access.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8B, 0x44,
                      0x8D, 0xF0, 0x89, 0xC4, 0xD9, 0xE8, 0xD9, 0x5C,
                      0x24, 0x04, 0xC9, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 6, Reason::FrameIndexed),
              "unified anchors clobbered write shape: indexed read stays FrameIndexed");
        check(has_spot_at(r, kEntry + 14, Reason::EspRelative),
              "unified anchors clobbered write shape: fstp [esp+4] stays EspRelative");
        check(!has(r, "frame_buf") && !has(r, "frame_indexed_offset"),
              "unified anchors clobbered write shape: no frame_buf / helper");
        remember("unified anchors clobbered write shape", r.definition);
    }

    // Positive (S3): a large non-dyn frame image with frame_base anchors
    // declares exactly one FrameScope / one frame_buf pointer, and keeps the
    // legacy non-zero FrameScope semantics via frame_buf_ptr_uninit.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x81, 0xEC, 0x10, 0x00, 0x01,
                      0x00, 0x8D, 0x55, 0xF0, 0x8B, 0xC4, 0x8B, 0xCD,
                      0xC9, 0xC3}),
            facts, abi);
        require_no_manual(r, "unified anchors large non-dyn frame image");
        check(count(r.definition, "rt::FrameScope frame_scope(") == 1 &&
                  count(r.definition, "frame_buf_ptr_uninit(") == 1,
              "unified anchors large non-dyn frame image: single FrameScope / frame_buf_ptr_uninit");
        check(has(r, "rt::FrameScope frame_scope(0x00010010u);") &&
                  has(r, "frame_buf_ptr_uninit(0x00010010u)"),
              "unified anchors large non-dyn frame image: D=0x10010");
        check(!has(r, "alignas(16) std::uint8_t frame_buf") &&
                  has(r, "rt::addr32(&frame_buf[0x10000])"),
              "unified anchors large non-dyn frame image: guest frame storage");
        check(has(r, "rt::frame_base()"),
              "unified anchors large non-dyn frame image: frame_base anchor preserved");
        remember("unified anchors large non-dyn frame image", r.definition);
    }

    // Positive (S3 edge): a host frame image whose body scan (static-probe
    // ESP anchor) exceeds the 64 KiB cap still replaces frame_base(); the
    // host frame_buf and a residual rt::frame_base() must never coexist.
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5,
            0xB8, 0x10, 0x00, 0x01, 0x00,        // mov eax, 0x10010
        };
        append_call(code, 0x004E7480u);          // __alloca_probe
        code.insert(code.end(), {0x8D, 0x4D, 0xF0, 0x8B, 0xC4, 0xC9, 0xC3});
        const EmitResult r = emit_bytes(code, facts, abi);
        require_no_manual(r, "unified anchors host frame image large anchor");
        check(has(r, "alignas(16) std::uint8_t frame_buf[0x10] = {};") &&
                  has(r, "(rt::addr32(frame_buf + 0x10) + 0xfffefff0u)"),
              "unified anchors host frame image large anchor: frame_base replaced");
        check(!has(r, "rt::frame_base()") && !has(r, "FrameScope"),
              "unified anchors host frame image large anchor: no residual frame_base / FrameScope");
        remember("unified anchors host frame image large anchor", r.definition);
    }
}

// String instructions: movs/stos lower directly to rt::rdN/wrN with forward
// (+width) pointer updates and optional rep loops; DF is assumed zero and a
// function containing `std` keeps every string op fail-closed. Cold forms
// (scas/cmps/lods/...) stay Reason::StringOp fail-closed.
void guard_string_ops() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    const std::size_t npos = std::string::npos;

    {
        const EmitResult r =
            emit_bytes(bytes_of({0xF3, 0xA5, 0xC3}), facts, abi);
        require_no_manual(r, "rep movsd");
        check(r.definition.find("while (ecx != 0x00000000u) {") != npos,
              "rep movsd: zero-count loop");
        check(r.definition.find("rt::wr32(edi, rt::rd32(esi));") != npos,
              "rep movsd: copies dword from esi to edi");
        check(r.definition.find("esi = (esi + 0x00000004u);") != npos &&
                  r.definition.find("edi = (edi + 0x00000004u);") != npos,
              "rep movsd: advances esi/edi by +4");
        check(r.definition.find("ecx = (ecx - 0x00000001u);") != npos,
              "rep movsd: decrements ecx");
        remember("rep movsd", r.definition);
    }
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xF3, 0xA4, 0xC3}), facts, abi);
        require_no_manual(r, "rep movsb");
        check(r.definition.find("while (ecx != 0x00000000u) {") != npos,
              "rep movsb: zero-count loop");
        check(r.definition.find("rt::wr8(edi, rt::rd8(esi));") != npos,
              "rep movsb: byte copy");
        check(r.definition.find("esi = (esi + 0x00000001u);") != npos &&
                  r.definition.find("edi = (edi + 0x00000001u);") != npos,
              "rep movsb: advances esi/edi by +1");
        remember("rep movsb", r.definition);
    }
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xF3, 0xAB, 0xC3}), facts, abi);
        require_no_manual(r, "rep stosd");
        check(r.definition.find("while (ecx != 0x00000000u) {") != npos,
              "rep stosd: zero-count loop");
        check(r.definition.find("rt::wr32(edi, eax);") != npos,
              "rep stosd: stores eax");
        check(r.definition.find("edi = (edi + 0x00000004u);") != npos &&
                  r.definition.find("rt::rd32(esi)") == npos,
              "rep stosd: advances edi and does not read esi");
        remember("rep stosd", r.definition);
    }
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xF3, 0xAA, 0xC3}), facts, abi);
        require_no_manual(r, "rep stosb");
        check(r.definition.find("rt::wr8(edi, (eax & 0x000000ffu));") != npos,
              "rep stosb: stores al");
        check(r.definition.find("edi = (edi + 0x00000001u);") != npos,
              "rep stosb: advances edi by +1");
        remember("rep stosb", r.definition);
    }
    {
        const EmitResult r =
            emit_bytes(bytes_of({0x66, 0xF3, 0xAB, 0xC3}), facts, abi);
        require_no_manual(r, "rep stosw");
        check(r.definition.find("rt::wr16(edi, (eax & 0x0000ffffu));") != npos &&
                  r.definition.find("edi = (edi + 0x00000002u);") != npos,
              "rep stosw: stores ax and advances edi by +2");
        remember("rep stosw", r.definition);
    }
    {
        const EmitResult r = emit_bytes(bytes_of({0xA5, 0xC3}), facts, abi);
        require_no_manual(r, "movsd");
        check(r.definition.find("rt::wr32(edi, rt::rd32(esi));") != npos &&
                  r.definition.find("while (") == npos,
              "movsd: single dword copy, no loop");
        check(r.definition.find("esi = (esi + 0x00000004u);") != npos &&
                  r.definition.find("edi = (edi + 0x00000004u);") != npos &&
                  r.definition.find("ecx = (ecx - 0x00000001u);") == npos,
              "movsd: advances pointers without touching ecx");
        remember("movsd", r.definition);
    }
    {
        const EmitResult r = emit_bytes(bytes_of({0xAA, 0xC3}), facts, abi);
        require_no_manual(r, "stosb");
        check(r.definition.find("rt::wr8(edi, (eax & 0x000000ffu));") != npos &&
                  r.definition.find("edi = (edi + 0x00000001u);") != npos &&
                  r.definition.find("rt::rd8(esi)") == npos &&
                  r.definition.find("while (") == npos,
              "stosb: single byte store, advances edi only");
        remember("stosb", r.definition);
    }
    {
        const EmitResult r = emit_bytes(bytes_of({0xAB, 0xC3}), facts, abi);
        require_no_manual(r, "stosd");
        check(r.definition.find("rt::wr32(edi, eax);") != npos &&
                  r.definition.find("edi = (edi + 0x00000004u);") != npos &&
                  r.definition.find("while (") == npos,
              "stosd: single dword store, advances edi only");
        remember("stosd", r.definition);
    }
    {
        // cmp eax, ecx; rep movsd; jz +0; ret: movs leaves flags untouched,
        // and the compare's operands are captured before ecx is decremented.
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xF3, 0xA5, 0x74, 0x00, 0xC3}), facts, abi);
        require_no_manual(r, "cmp rep movsd jz");
        const std::size_t cmp_pos =
            r.definition.find("std::uint32_t t0 = (eax - ecx);");
        const std::size_t loop_pos =
            r.definition.find("while (ecx != 0x00000000u) {");
        const std::size_t jz_pos =
            r.definition.find("if (t0 == 0x00000000u) {");
        check(cmp_pos != npos && loop_pos != npos && jz_pos != npos &&
                  cmp_pos < loop_pos && loop_pos < jz_pos,
              "cmp rep movsd jz: cmp result survives the loop into jz");
        remember("cmp rep movsd jz", r.definition);
    }
    {
        // std before rep movsd: DF is not known to be 0, keep fail-closed.
        const EmitResult r = emit_bytes(
            bytes_of({0xFD, 0xF3, 0xA5, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401001u, Reason::StringOp),
              "std before rep movsd: string_op fail-closed");
        check(r.definition.find("while (ecx != 0x00000000u)") == npos,
              "std before rep movsd: no forward loop emitted");
        remember("std before rep movsd", r.definition);
    }
    {
        // std after rep movsd still gates the whole function.
        const EmitResult r = emit_bytes(
            bytes_of({0xF3, 0xA5, 0xFD, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401000u, Reason::StringOp),
              "std after rep movsd: string_op fail-closed");
        check(r.definition.find("while (ecx != 0x00000000u)") == npos,
              "std after rep movsd: no forward loop emitted");
        remember("std after rep movsd", r.definition);
    }
    {
        // repne scasb stays fail-closed; a following jz sees flag writes with
        // no static definition and cannot reuse an earlier cmp.
        const EmitResult scas =
            emit_bytes(bytes_of({0xF2, 0xAE, 0xC3}), facts, abi);
        check(has_spot_at(scas, 0x00401000u, Reason::StringOp),
              "repne scasb: stays string_op fail-closed");
        check(scas.definition.find("rt::rd8(edi)") == npos,
              "repne scasb: no read emitted");
        remember("repne scasb", scas.definition);
        const EmitResult r = emit_bytes(
            bytes_of({0x39, 0xC8, 0xF2, 0xAE, 0x74, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401002u, Reason::StringOp),
              "repne scasb after cmp: string_op fail-closed");
        check(has_spot_at(r, 0x00401004u, Reason::FlagPrevNoProduce),
              "repne scasb: following jz cannot trace through scas flags");
        remember("repne scasb flags", r.definition);
    }
    {
        // Cold string forms stay Reason::StringOp.
        const EmitResult lods = emit_bytes(bytes_of({0xAC, 0xC3}), facts, abi);
        check(has_spot_at(lods, 0x00401000u, Reason::StringOp),
              "lodsb: stays string_op fail-closed");
        remember("lodsb", lods.definition);
    }
    {
        // Non-string F2/F3 prefixes: `rep ret` (F3 C3) and `pause` (F3 90)
        // lower cleanly; SSE2 `cvttsd2si eax, [esp]` (F2 0F 2C 04 24) stays
        // Reason::FpOrVector instead of Reason::StringOp.
        const EmitResult rep_ret = emit_bytes(bytes_of({0xF3, 0xC3}), facts, abi);
        check(rep_ret.status == EmitStatus::EmittedAuto,
              "rep ret: emitted_auto without string_op");
        check(rep_ret.definition.find("return") != std::string::npos,
              "rep ret: emits return");
        remember("rep ret", rep_ret.definition);

        const EmitResult pause =
            emit_bytes(bytes_of({0xF3, 0x90, 0xC3}), facts, abi);
        check(pause.status == EmitStatus::EmittedAuto,
              "pause: emitted_auto without string_op");
        remember("pause", pause.definition);

        const EmitResult cvtt = emit_bytes(
            bytes_of({0xF2, 0x0F, 0x2C, 0x04, 0x24, 0xC3}), facts, abi);
        check(has_spot_at(cvtt, 0x00401000u, Reason::FpOrVector),
              "cvttsd2si: classified as fp_or_vector, not string_op");
        remember("cvttsd2si", cvtt.definition);
    }
}


// Manual lowering points are loud at runtime: the generated C++ calls
// rt::manual_trap(func_ea, spot_ea, mnemonic, reason) at primary points only.
// The non-runtime support header carries the same four-argument no-op stub.
void guard_manual_trap_emission() {
    {
        // Whole-manual: mov eax, ebp; ret -> frame_register_read.
        const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
        const BodyAbiResolution abi = make_abi();
        const EmitResult r =
            emit_bytes(bytes_of({0x8B, 0xC5, 0xC3}), facts, abi);
        check(r.status == EmitStatus::EmittedLocalManual,
              "manual trap: local-manual status");
        check(r.definition.find(
                  "rt::manual_trap(0x00401000u, 0x00401000u, ") != std::string::npos &&
                  r.definition.find("\"frame_register_read\");") != std::string::npos,
              "manual trap: local trap uses mov(r32,r32) form");
        check(r.definition.find("// MANUAL @0x00401000") != std::string::npos,
              "manual trap: local marker kept");
        remember("manual trap whole", r.definition);
    }
    {
        // Primary local manual: push 0; ret -> pending push cleared at block end.
        const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
        const BodyAbiResolution abi = make_abi();
        const EmitResult r =
            emit_bytes(bytes_of({0x6A, 0x00, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401000u, Reason::PushCrossBlock),
              "manual trap: pending push is a primary manual spot");
        check(r.definition.find(
                  "rt::manual_trap(0x00401000u, 0x00401000u, \"push\", "
                  "\"push_cross_block\");") != std::string::npos,
              "manual trap: primary local trap names mnemonic and reason");
        check(r.definition.find("// MANUAL @0x00401000") != std::string::npos,
              "manual trap: primary local marker kept");
        remember("manual trap push", r.definition);
    }
    {
        // Secondary call_args_unconsumed push: only the call itself traps.
        const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x56, 0x6A, 0x00, 0xFF, 0xD0, 0x5E, 0xC3}), facts, abi);
        check(has_spot_at(r, 0x00401001u, Reason::CallArgsUnconsumed),
              "manual trap: secondary push spot present");
        check(has_spot_at(r, 0x00401003u, Reason::IndirectTargetAmbiguous),
              "manual trap: primary call spot present");
        const std::size_t first = r.definition.find("rt::manual_trap(");
        const std::size_t last = r.definition.rfind("rt::manual_trap(");
        check(first != std::string::npos && first == last,
              "manual trap: exactly one trap (the primary call)");
        check(r.definition.find(
                  "rt::manual_trap(0x00401000u, 0x00401003u, \"call\", "
                  "\"indirect_target_ambiguous\");") != std::string::npos,
              "manual trap: call trap names the call site");
        check(r.definition.find("rt::manual_trap(0x00401000u, 0x00401001u,") ==
                  std::string::npos,
              "manual trap: secondary push does not emit a trap");
        check(r.definition.find("// MANUAL @0x00401001") != std::string::npos,
              "manual trap: secondary push marker kept");
        remember("manual trap secondary", r.definition);
    }
    {
        const std::string header = render_support_header(
            std::span<const ImportUse>());
        check(header.find(
                  "inline void manual_trap(std::uint32_t func_ea, "
                  "std::uint32_t spot_ea,\n"
                  "                        const char* mnemonic, "
                  "const char* reason) {") != std::string::npos,
              "manual trap: support header has the four-argument stub");
        check(header.find("    (void)mnemonic;\n") != std::string::npos &&
                  header.find("    (void)reason;\n") != std::string::npos,
              "manual trap: support stub voids both string parameters");
        remember("manual trap support", header);
    }
}

// int3 is a legal noreturn terminal instruction: the unified decoder and
// validator accept the one-byte CC breakpoint, the CFG ends its block with no
// fallthrough, and the body emitter lowers it to a loud rt::trap without a
// manual placeholder.
void guard_int3_terminal_trap() {
    {
        const std::vector<u8> cc = bytes_of({0xCC});
        const DecodeResult decoded = decode_instruction(
            std::span<const u8>(cc.data(), cc.size()), kEntry);
        check(decoded.ok(), "int3 terminal: synthetic CC decodes");
        if (decoded.ok()) {
            check(decoded.insn->op == Op::Int3 &&
                      decoded.insn->flow == FlowClass::Trap,
                  "int3 terminal: decode maps CC to Op::Int3/FlowClass::Trap");
            ValidatedInsn validated;
            Diagnostic diagnostic;
            const bool accepted =
                validate_instruction(*decoded.insn, &validated, &diagnostic,
                                     "synthetic");
            check(accepted, "int3 terminal: validator accepts the terminal CC");
            check(validated.structure == StructuralKind::None,
                  "int3 terminal: no legacy structural role");
        }
    }
    {
        // Standard frame: jns normal epilogue; the error path ends in int3.
        // 55 89e5       push ebp; mov ebp,esp
        // 85c0          test eax,eax
        // 7901          jns +1 (to pop ebp; ret at 0x401008)
        // cc            int3
        // 5d c3         pop ebp; ret
        const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x55, 0x89, 0xE5, 0x85, 0xC0, 0x79, 0x01,
                      0xCC, 0x5D, 0xC3}),
            facts, abi);
        require_no_manual(r, "int3 terminal");
        check(!r.whole_reason.has_value(),
              "int3 terminal: not a whole-function manual fallback");
        check(r.definition.find("rt::trap(0x000000ccu);") != std::string::npos,
              "int3 terminal: emits rt::trap(0xCC)");
        check(r.definition.find("rt::manual_trap") == std::string::npos &&
                  r.definition.find("// MANUAL @") == std::string::npos,
              "int3 terminal: no manual placeholder or marker");
        check(std::find(r.notes.begin(), r.notes.end(),
                        "fallthrough_return") == r.notes.end(),
              "int3 terminal: trap block does not fall through to the epilogue");
        remember("int3 terminal", r.definition);
    }
}

// 33b) Trap terminal semantics in the save-pair proof and the pending-push
// diagnostics: a reachable int3 branch is a noreturn terminal (it must not
// withdraw a callee-save pair proven on the normal path), and argument pushes
// left pending in a trap block are dead state (no PushCrossBlock manual spot).
void guard_trap_save_pairs_and_pending() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);

    // Positive 1: push ebx; test eax,eax; jne normal; xor eax,eax; int3;
    // normal: pop ebx; ret. Before the Trap route fix the int3 path rejected
    // the ebx save-pair candidate (it never reaches the restore).
    {
        BodyAbiResolution abi = make_abi();
        abi.eax = true;
        const EmitResult r = emit_bytes(
            bytes_of({0x53, 0x85, 0xC0, 0x75, 0x03, 0x33, 0xC0, 0xCC,
                      0x5B, 0xC3}),
            frameless, abi);
        require_no_manual(r, "trap save pair");
        check(r.definition.find("rt::trap(0x000000ccu);") != std::string::npos,
              "trap save pair: int3 branch emits the runtime trap");
        check(r.definition.find("\n    ebx = 0;\n") != std::string::npos,
              "trap save pair: pop ebx is a structural save restore");
        check(r.definition.find("ebx = p") == std::string::npos,
              "trap save pair: push ebx is not a pending argument");
        check(!has_spot(r, Reason::PopWithoutPush) &&
                  !has_spot(r, Reason::PushCrossBlock),
              "trap save pair: no pop/push manual spot");
        remember("trap save pair", r.definition);
    }

    // Positive 2: the trap block itself leaves an argument push pending after
    // the noreturn trap. That stack is unobservable and must be dropped without
    // a PushCrossBlock spot on the dead push.
    {
        BodyAbiResolution abi = make_abi();
        abi.eax = true;
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x75, 0x02, 0x50, 0xCC, 0x33, 0xC0,
                      0xC3}),
            frameless, abi);
        require_no_manual(r, "trap block pending push");
        check(r.definition.find("rt::trap(0x000000ccu);") != std::string::npos,
              "trap block pending push: int3 emits the runtime trap");
        check(!has_spot_at(r, kEntry + 4, Reason::PushCrossBlock),
              "trap block pending push: no PushCrossBlock on the dead push");
        remember("trap block pending push", r.definition);
    }
}

// 34) S2c R1 + R2: a target-known stdcall consumes only the top `slots`
// pending pushes (pre-positioned outer args remain), and an earlier call in
// the same block defines EAX for the following indirect call.
void guard_s2c_r1_r2_prepositioned_args() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto has = [](const EmitResult& result, const std::string& needle) {
        return result.definition.find(needle) != std::string::npos;
    };

    // mov edi,[0x00500010]; push 0x11111111; push 0x22222222;
    // call edi; call eax; add esp, 4; ret
    const std::vector<u8> code = bytes_of(
        {0x8B, 0x3D, 0x10, 0x00, 0x50, 0x00,
         0x68, 0x11, 0x11, 0x11, 0x11,
         0x68, 0x22, 0x22, 0x22, 0x22,
         0xFF, 0xD7,
         0xFF, 0xD0,
         0x83, 0xC4, 0x04,
         0xC3});
    {
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500010u, "KERNEL32.dll",
                                          "DecodePointer",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        const EmitResult r = emit_bytes(code, frameless, caller, nullptr, false,
                                        true, {}, {}, &target);
        require_no_manual(r, "s2c R1+R2 pre-positioned outer arg");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(edi)(p1);"),
              "s2c R1: target-known call consumes only top push p1");
        check(has(r, "eax = rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(eax)(p0);"),
              "s2c R2: preceding call defines eax for call eax");
        check(r.indirect.size() == 2 &&
                  r.indirect[0].call_ea == kEntry + 16 &&
                  r.indirect[0].ecx == false &&
                  r.indirect[0].edx == false &&
                  r.indirect[0].stack_args == 1 &&
                  r.indirect[0].status == IndirectStatus::AutoInferred &&
                  r.indirect[0].target_resolution == TargetResolution::Import &&
                  r.indirect[1].call_ea == kEntry + 18 &&
                  r.indirect[1].ecx == false &&
                  r.indirect[1].edx == false &&
                  r.indirect[1].stack_args == 1 &&
                  r.indirect[1].status == IndirectStatus::AutoInferred &&
                  r.indirect[1].target_resolution ==
                      TargetResolution::Unresolved,
              "s2c R1+R2: records keep leftover pending for the second call");
        remember("s2c R1+R2 pre-positioned args", r.definition);
    }
    {
        // Without the consuming `call eax`, the leftover pre-positioned push
        // must still be reported as unconsumed (no silent surplus).
        const std::vector<u8> surplus = bytes_of(
            {0x8B, 0x3D, 0x10, 0x00, 0x50, 0x00,
             0x68, 0x11, 0x11, 0x11, 0x11,
             0x68, 0x22, 0x22, 0x22, 0x22,
             0xFF, 0xD7,
             0xC3});
        GuardTargets t;
        t.imports.push_back(make_contract(0x00500010u, "KERNEL32.dll",
                                          "DecodePointer",
                                          ImportContractState::Usable, 1));
        auto target = t.target();
        const EmitResult r = emit_bytes(surplus, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        check(has_spot_at(r, kEntry + 6, Reason::PushCrossBlock) ||
                  has_spot_at(r, kEntry + 6, Reason::CallArgsUnconsumed),
              "s2c R1: leftover pre-positioned push still reported");
        remember("s2c R1 leftover push reported", r.definition);
    }
}

// 34b) A target-resolved live indirect cdecl call (CleanupOwner::Caller,
// ret_imm == 0) leaves its consumed argument pushes on the guest stack and
// must register them as caller-cleanup slots, exactly like a direct call.
// Without those slots the following `pop ecx` falls into PopWithoutPush.
void guard_indirect_caller_cleanup_slots() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.cleanup = CleanupOwner::Caller;
    callee_abi.ret_imm_bytes = 0;
    callee_abi.ret_imm_unique = true;
    callee_abi.return_kind = ReturnKind::U32;
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    callee_abi.stack_params = {arg0};
    callee_abi.stack_offsets = {0};

    GuardTargets targets;
    targets.abs_slots.push_back(EmitAbsSlot{0x00600040u, 0x00402040u});
    targets.abis.push_back(EmitAbiEntry{0x00402040u, &callee_abi, false});
    const EmitTargetIndex target_index = targets.target();
    const EmitIndex index = targets.index();

    // 6a 2A        push 0x2A
    // FF 15 40 00 60 00  call dword ptr [0x00600040] -> 0x00402040
    // 59           pop ecx   (caller-cleanup slot)
    // C3           ret
    const std::vector<u8> code = bytes_of(
        {0x6A, 0x2A, 0xFF, 0x15, 0x40, 0x00, 0x60, 0x00, 0x59, 0xC3});
    const EmitResult r = emit_bytes(code, facts, caller_abi, &index, false,
                                    true, {}, {}, &target_index);
    require_no_manual(r, "indirect caller cleanup pop ecx");
    check(has_spot_at(r, kEntry + 8, Reason::PopWithoutPush) == false,
          "indirect caller cleanup: pop ecx is not PopWithoutPush");
    check(r.definition.find(
              "eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*arg0*/)>("
              "rt::rd32(0x00600040u))(p0);") != std::string::npos,
          "indirect caller cleanup: typed cdecl call emitted");
    check(r.definition.find("ecx = p0;") != std::string::npos,
          "indirect caller cleanup: ecx takes the consumed push snapshot");
    check(r.indirect.size() == 1 &&
              r.indirect[0].status == IndirectStatus::AutoInferred &&
              r.indirect[0].stack_args == 1 &&
              r.indirect[0].target_resolution ==
                  TargetResolution::GroupFunction,
          "indirect caller cleanup: target-resolved live record");
    remember("indirect caller cleanup pop ecx", r.definition);

    // Rule C1: a single unresolved indirect call with pending stack args and
    // no same-block `add esp` cleanup is allowed to AutoInferred (consuming all
    // pending slots naturally) and leaves tentative cleanup slots for a later
    // volatile `pop ecx`.
    {
        GuardTargets unresolved_targets;
        const EmitTargetIndex unresolved_target_index =
            unresolved_targets.target();
        const EmitIndex unresolved_index = unresolved_targets.index();
        // 6A 2A                    push 0x2A
        // FF 15 40 00 60 00        call dword ptr [0x00600040] (unresolved)
        // 59                       pop ecx
        // C3                       ret
        const std::vector<u8> auto_code = bytes_of(
            {0x6A, 0x2A, 0xFF, 0x15, 0x40, 0x00, 0x60, 0x00, 0x59, 0xC3});
        const EmitResult ar = emit_bytes(
            auto_code, facts, caller_abi, &unresolved_index, false, true, {},
            {}, &unresolved_target_index);
        require_no_manual(ar, "auto inferred indirect cleanup pop ecx");
        check(ar.indirect.size() == 1 &&
                  ar.indirect[0].status == IndirectStatus::AutoInferred &&
                  ar.indirect[0].stack_args == 1,
              "auto inferred indirect cleanup: live auto record");
        check(ar.definition.find("ecx = p0;") != std::string::npos,
              "auto inferred indirect cleanup: tentative slot binds p0");
        remember("auto inferred indirect cleanup pop ecx", ar.definition);
    }

    // Rule B positive: sandwiched cdecl indirect call with explicit same-block
    // `add esp, 4` consumes only the top pending slot and keeps the outer push.
    {
        const std::vector<u8> sandwiched = bytes_of(
            {0x8B, 0x03,                    // mov eax, [ebx]
             0x68, 0x11, 0x11, 0x11, 0x11,  // push 0x11111111 (outer)
             0x68, 0x22, 0x22, 0x22, 0x22,  // push 0x22222222 (inner cdecl)
             0xFF, 0xD0,                    // call eax
             0x83, 0xC4, 0x04,              // add esp, 4
             0x8B, 0x03,                    // mov eax, [ebx]
             0xFF, 0xD0,                    // call eax
             0x83, 0xC4, 0x04,              // add esp, 4
             0xC3});
        const EmitResult sr = emit_bytes(sandwiched, facts, caller_abi);
        require_no_manual(sr, "rule B sandwiched cdecl add esp");
        check(sr.indirect.size() == 2 &&
                  sr.indirect[0].status == IndirectStatus::AutoInferred &&
                  sr.indirect[0].stack_args == 1 &&
                  sr.indirect[1].status == IndirectStatus::AutoInferred &&
                  sr.indirect[1].stack_args == 1,
              "rule B sandwiched cdecl add esp: each call consumes 1 slot");
        check(sr.definition.find("(p1);") != std::string::npos &&
                  sr.definition.find("(p0);") != std::string::npos,
              "rule B sandwiched cdecl add esp: outer p0 preserved for 2nd call");
        remember("rule B sandwiched cdecl add esp", sr.definition);
    }

    // Rule C1 positive: single unresolved indirect call with pending stack arg
    // and no `add esp` cleanup is allowed to AutoInferred and consumes pending.
    {
        const std::vector<u8> no_cleanup = bytes_of(
            {0x8B, 0x03,        // mov eax, [ebx]
             0x6A, 0x03,        // push 3
             0xFF, 0xD0,        // call eax
             0xC3});            // ret
        const EmitResult nr = emit_bytes(no_cleanup, facts, caller_abi);
        require_no_manual(nr, "rule C1 single missing add esp");
        check(nr.indirect.size() == 1 &&
                  nr.indirect[0].status == IndirectStatus::AutoInferred &&
                  nr.indirect[0].stack_args == 1,
              "rule C1 single missing add esp: auto_inferred consumes pending");
        check(nr.definition.find("rt::resolve_fn<") != std::string::npos,
              "rule C1 single missing add esp: emits live resolve_fn");
        remember("rule C1 single missing add esp", nr.definition);
    }

    // Rule C1 negative 1: consecutive unresolved indirect calls where the
    // first call's return value (eax) is pushed as an argument to the second
    // must reject the first call as ManualAmbiguous.
    {
        const std::vector<u8> consec_ret_push = bytes_of(
            {0x8B, 0x03,        // mov eax, [ebx]
             0x6A, 0x01,        // push 1
             0xFF, 0xD0,        // call eax (unresolved #1)
             0x50,              // push eax (return value flows into #2)
             0x8B, 0x03,        // mov eax, [ebx]
             0xFF, 0xD0,        // call eax (unresolved #2)
             0xC3});            // ret
        const EmitResult cr = emit_bytes(consec_ret_push, facts, caller_abi);
        check(cr.indirect.size() == 2 &&
                  cr.indirect[0].status == IndirectStatus::ManualAmbiguous &&
                  cr.indirect[0].note.find("return value flows into next call") !=
                      std::string::npos,
              "rule C1 consecutive unresolved (push eax): first rejected");
        remember("rule C1 consecutive unresolved (push eax)", cr.definition);
    }

    // Rule C1 negative 2: consecutive unresolved indirect calls where the
    // first call's return value flows via `lea esi, [eax+0x0c]; push esi`
    // into the second must reject the first call as ManualAmbiguous.
    {
        const std::vector<u8> consec_lea_push = bytes_of(
            {0x8B, 0x03,              // mov eax, [ebx]
             0x6A, 0x01,              // push 1
             0xFF, 0xD0,              // call eax (unresolved #1)
             0x8D, 0x70, 0x0C,        // lea esi, [eax+0x0c]
             0x56,                    // push esi
             0x8B, 0x03,              // mov eax, [ebx]
             0xFF, 0xD0,              // call eax (unresolved #2)
             0xC3});                  // ret
        const EmitResult cr = emit_bytes(consec_lea_push, facts, caller_abi);
        check(cr.indirect.size() == 2 &&
                  cr.indirect[0].status == IndirectStatus::ManualAmbiguous &&
                  cr.indirect[0].note.find("return value flows into next call") !=
                      std::string::npos,
              "rule C1 consecutive unresolved (lea+push): first rejected");
        remember("rule C1 consecutive unresolved (lea+push)", cr.definition);
    }

    // Rule C1 positive: two sequential independent unresolved indirect calls
    // where eax is overwritten before the second call and each has its own
    // push window must both AutoInfer with stack_args == 1.
    {
        const std::vector<u8> consec_independent = bytes_of(
            {0x8B, 0x03,        // mov eax, [ebx]
             0x6A, 0x01,        // push 1
             0xFF, 0xD0,        // call eax (unresolved #1)
             0x8B, 0x03,        // mov eax, [ebx]
             0x6A, 0x02,        // push 2
             0xFF, 0xD0,        // call eax (unresolved #2)
             0xC3});            // ret
        const EmitResult cr =
            emit_bytes(consec_independent, facts, caller_abi);
        require_no_manual(cr, "rule C1 consecutive independent");
        check(cr.indirect.size() == 2 &&
                  cr.indirect[0].status == IndirectStatus::AutoInferred &&
                  cr.indirect[0].stack_args == 1 &&
                  cr.indirect[1].status == IndirectStatus::AutoInferred &&
                  cr.indirect[1].stack_args == 1,
              "rule C1 consecutive independent: both auto_inferred stack_args=1");
        remember("rule C1 consecutive independent", cr.definition);
    }

    // Rule C1 positive: two consecutive indirect calls in the same block where
    // the first has explicit same-block `add esp, 4` (sandwiched cdecl) must
    // still AutoInfer the first with stack_args == 1 and preserve outer pending
    // for the second (even when the second has no `add esp`).
    {
        const std::vector<u8> sandwiched_c1 = bytes_of(
            {0x8B, 0x03,                    // mov eax, [ebx]
             0x68, 0x11, 0x11, 0x11, 0x11,  // push 0x11111111 (outer)
             0x68, 0x22, 0x22, 0x22, 0x22,  // push 0x22222222 (inner cdecl)
             0xFF, 0xD0,                    // call eax (#1 cdecl)
             0x83, 0xC4, 0x04,              // add esp, 4
             0x8B, 0x03,                    // mov eax, [ebx]
             0xFF, 0xD0,                    // call eax (#2 no add esp)
             0xC3});                        // ret
        const EmitResult sr = emit_bytes(sandwiched_c1, facts, caller_abi);
        require_no_manual(sr, "rule C1 sandwiched cdecl before unresolved");
        check(sr.indirect.size() == 2 &&
                  sr.indirect[0].status == IndirectStatus::AutoInferred &&
                  sr.indirect[0].stack_args == 1 &&
                  sr.indirect[1].status == IndirectStatus::AutoInferred &&
                  sr.indirect[1].stack_args == 1,
              "rule C1 sandwiched cdecl before unresolved: both consume 1 slot");
        check(sr.definition.find("(p1);") != std::string::npos &&
                  sr.definition.find("(p0);") != std::string::npos,
              "rule C1 sandwiched cdecl before unresolved: outer p0 preserved");
        remember("rule C1 sandwiched cdecl before unresolved", sr.definition);
    }

    // Surplus pending negative: three pushes with a two-slot cdecl call leave
    // one surplus push below the two arguments. The call must not build
    // cleanup slots from a mixed pending+cleanup state: the following pop edx
    // has to fail closed instead of silently reading p2 as a wrong value.
    {
        BodyAbiResolution surplus_callee = make_abi();
        surplus_callee.cleanup = CleanupOwner::Caller;
        surplus_callee.ret_imm_bytes = 0;
        surplus_callee.ret_imm_unique = true;
        surplus_callee.return_kind = ReturnKind::U32;
        BodyStackArg a0;
        a0.stack_off = 0;
        a0.width_bits = 32;
        BodyStackArg a1;
        a1.stack_off = 4;
        a1.width_bits = 32;
        surplus_callee.stack_params = {a0, a1};
        surplus_callee.stack_offsets = {0, 4};

        GuardTargets surplus_targets;
        surplus_targets.abs_slots.push_back(
            EmitAbsSlot{0x00600040u, 0x00402040u});
        surplus_targets.abis.push_back(
            EmitAbiEntry{0x00402040u, &surplus_callee, false});
        const EmitTargetIndex surplus_target_index =
            surplus_targets.target();
        const EmitIndex surplus_index = surplus_targets.index();

        // 6A 11 / 6A 22 / 6A 33  push A, B, C
        // FF 15 40 00 60 00      call [0x00600040] -> cdecl slots=2
        // 59                     pop ecx
        // 5A                     pop edx
        // C3                     ret
        const std::vector<u8> surplus_code = bytes_of(
            {0x6A, 0x11, 0x6A, 0x22, 0x6A, 0x33,
             0xFF, 0x15, 0x40, 0x00, 0x60, 0x00,
             0x59, 0x5A, 0xC3});
        const EmitResult sr = emit_bytes(
            surplus_code, facts, caller_abi, &surplus_index, false, true, {},
            {}, &surplus_target_index);
        check(has_spot_at(sr, kEntry + 13, Reason::PopWithoutPush),
              "indirect caller cleanup surplus: pop edx fails closed");
        check(sr.definition.find("edx = p2;") == std::string::npos &&
                  sr.definition.find("edx = p1;") == std::string::npos,
              "indirect caller cleanup surplus: pop edx has no wrong cleanup "
              "assignment");
        check(has_spot_at(sr, kEntry + 6,
                          Reason::IndirectTargetArgsMismatch) &&
                  sr.definition.find("rt::resolve_fn<") == std::string::npos,
              "indirect caller cleanup surplus: surplus call fails closed");
        check(sr.indirect.size() == 1 &&
                  sr.indirect[0].status ==
                      IndirectStatus::ManualUnsupported &&
                  sr.indirect[0].reason ==
                      Reason::IndirectTargetArgsMismatch &&
                  sr.indirect[0].stack_args == 2,
              "indirect caller cleanup surplus: manual mismatch record");
        remember("indirect caller cleanup surplus", sr.definition);
    }
}

// 35) Intra-function direct call: a `call` whose target lives inside the
// caller's own decoded range is a local helper entry, not a group function.
// The straight-line push/call/pop/ret thunk is inlined at the call site (its
// trailing `ret` becomes the call's return); non-thunk local targets stay
// fail-closed as unknown_target.
void guard_intra_function_local_call() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller_abi = make_abi();
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.stack_offsets = {0};
    BodyStackArg arg0;
    arg0.stack_off = 0;
    arg0.width_bits = 32;
    callee_abi.stack_params = {arg0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee_abi, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    {
        // 0x401000 call 0x401020; 0x401005 ret; nops; then the local thunk
        // 0x401020 push 0x0d; call 0x401100; pop ecx; ret.
        std::vector<u8> code = bytes_of(
            {0xE8, 0x1B, 0x00, 0x00, 0x00, 0xC3});
        for (int i = 0; i < 26; ++i) code.push_back(0x90);
        const std::vector<u8> thunk = bytes_of(
            {0x6A, 0x0D, 0xE8, 0xD9, 0x00, 0x00, 0x00, 0x59, 0xC3});
        code.insert(code.end(), thunk.begin(), thunk.end());
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "local thunk call");
        check(r.definition.find("// local thunk @0x00401020") !=
                  std::string::npos,
              "local thunk call: same-function helper is inlined at the site");
        check(r.definition.find("std::uint32_t p0 = 0x0000000du;") !=
                  std::string::npos,
              "local thunk call: thunk push is materialized at the call site");
        check(r.definition.find("eax = guest_fn_00401100(p0);") !=
                  std::string::npos,
              "local thunk call: nested direct call is typed");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "local thunk call: thunk pop consumes the caller-cleanup slot");
        check(r.definition.find("guest_fn_00401020") == std::string::npos,
              "local thunk call: no fabricated guest function entry");
        check(r.incompatible.empty(),
              "local thunk call: no incompatible row");
        remember("local thunk call", r.definition);
    }
    {
        // Branched local epilogue (the `__ehvec_ctor` / `__ehvec_dtor` shape):
        //   0x401000 call 0x401020
        //   0x401005 add eax, 1
        //   0x401008 ret
        //   ... nops ...
        //   0x401020 test eax, eax
        //   0x401022 jnz 0x40102D
        //   0x401024 push 0x0D
        //   0x401026 call 0x401100
        //   0x40102B pop ecx
        //   0x40102C nop
        //   0x40102D ret
        // The local block has an internal conditional branch, push/pop and a
        // nested typed call; every path returns through the same local `ret`.
        std::vector<u8> code = bytes_of(
            {0xE8, 0x1B, 0x00, 0x00, 0x00, 0x83, 0xC0, 0x01, 0xC3});
        for (int i = 0; i < 23; ++i) code.push_back(0x90);
        const std::vector<u8> local = bytes_of({
            0x85, 0xC0, 0x75, 0x09, 0x6A, 0x0D, 0xE8, 0xD5, 0x00, 0x00,
            0x00, 0x59, 0x90, 0xC3,
        });
        code.insert(code.end(), local.begin(), local.end());
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        require_no_manual(r, "local epilogue call");
        check(r.definition.find("// local thunk @0x00401020") !=
                  std::string::npos,
              "local epilogue call: same-function helper is inlined at the site");
        check(r.definition.find("L_inl_00401000_00401020_") !=
                  std::string::npos &&
                  r.definition.find("goto L_inl_") != std::string::npos,
              "local epilogue call: internal branches target inline labels");
        check(r.definition.find("std::uint32_t p0 = 0x0000000du;") !=
                  std::string::npos,
              "local epilogue call: conditional path materializes the push");
        check(r.definition.find("eax = guest_fn_00401100(p0);") !=
                  std::string::npos,
              "local epilogue call: nested direct call is typed");
        check(r.definition.find("ecx = p0;") != std::string::npos,
              "local epilogue call: pop consumes the caller-cleanup slot");
        check(r.definition.find("guest_fn_00401020") == std::string::npos,
              "local epilogue call: no fabricated guest function entry");
        check(r.definition.find("eax = (eax + 0x00000001u);") !=
                  std::string::npos,
              "local epilogue call: the caller continues after the call");
        check(r.incompatible.empty(),
              "local epilogue call: no incompatible row");
        remember("local epilogue call", r.definition);
    }
    {
        // 0x401000 call 0x401010; 0x401005 ret; nops; 0x401010 int3; ret.
        // A local target containing an unsupported instruction stays
        // fail-closed as unknown_target at the call site.
        std::vector<u8> code = bytes_of(
            {0xE8, 0x0B, 0x00, 0x00, 0x00, 0xC3});
        for (int i = 0; i < 10; ++i) code.push_back(0x90);
        code.push_back(0xCC);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, 0x00401000u, Reason::UnknownTarget),
              "local thunk negative: unsupported local body stays unknown_target");
        remember("local thunk negative", r.definition);
    }
    {
        // 0x401000 call 0x401010; 0x401005 ret; nops; 0x401010 fld1; ret.
        // x87 depth is planned per original block, not per inline call site:
        // a local body touching the x87 stack stays fail-closed.
        std::vector<u8> code = bytes_of(
            {0xE8, 0x0B, 0x00, 0x00, 0x00, 0xC3});
        for (int i = 0; i < 10; ++i) code.push_back(0x90);
        code.push_back(0xD9);
        code.push_back(0xE8);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, facts, caller_abi, &index);
        check(has_spot_at(r, 0x00401000u, Reason::UnknownTarget),
              "local thunk negative: x87 local body stays unknown_target");
        remember("local thunk x87 negative", r.definition);
    }
}

// Batch 1a: unresolved indirect-call signature heuristics.
//
//   * cand_edx is never inferred from a same-block write (only a known target
//     ABI or an explicit override may select EDX);
//   * a preceding call truncates the pending window for explicit ECX writes;
//   * COM vtable-in-ECX and COM this-on-stack shapes drop the ECX guess;
//   * real __thiscall sites (0x0047967E / 0x00401D21 shapes) keep ECX.
void guard_indirect_com_abi_shapes() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto record_at = [](const EmitResult& result, guest_ea call_ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& record : result.indirect) {
            if (record.call_ea == call_ea) return &record;
        }
        return nullptr;
    };
    const auto expect_live = [&](const EmitResult& result,
                                 const std::string& label) {
        require_no_manual(result, label);
        check(result.definition.find("rt::resolve_fn<") != std::string::npos,
              label + ": resolve_fn emitted");
        remember(label, result.definition);
    };

    // cand_edx disabled: an explicit same-block EDX write is not a parameter.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0xBA, 0x02, 0x00, 0x00, 0x00, 0x8B, 0x03, 0xFF, 0xD0,
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: cand_edx disabled");
        const IndirectCallRecord* rec = record_at(r, 0x00401007u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx && rec->stack_args == 0,
              "abi: cand_edx disabled record");
        check(r.definition.find("/*edx*/") == std::string::npos,
              "abi: cand_edx disabled shape");
    }

    // A preceding call truncates the ECX window: the write before the call is
    // clobbered and cannot be forwarded to the second call.
    {
        std::vector<EmitImportContract> contracts = {
            make_contract(0x50000010u, "kernel32.dll", "GetLastError",
                          ImportContractState::Usable, 0),
        };
        std::vector<EmitAbsSlot> abs_slots;
        std::vector<EmitCodeRange> code_ranges;
        EmitTargetIndex target_index;
        target_index.imports = std::span<const EmitImportContract>(
            contracts.data(), contracts.size());
        target_index.abs_slots =
            std::span<const EmitAbsSlot>(abs_slots.data(), abs_slots.size());
        target_index.code_ranges = std::span<const EmitCodeRange>(
            code_ranges.data(), code_ranges.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00,  // mov ecx, 1
                      0xFF, 0x15, 0x10, 0x00, 0x00, 0x50,  // call [IAT]
                      0xFF, 0xD0,  // call eax
                      0xC3}),
            frameless, abi, nullptr, false, true, {}, {}, &target_index);
        expect_live(r, "abi: call-clobber truncates ecx");
        const IndirectCallRecord* rec = record_at(r, 0x0040100Bu);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx,
              "abi: call-clobber truncates ecx record");
        check(r.definition.find("rt::resolve_fn<std::uint32_t()>(eax)()") !=
                  std::string::npos,
              "abi: call-clobber truncates ecx shape");
    }

    // Writing ECX after the preceding call keeps the candidate.
    {
        std::vector<EmitImportContract> contracts = {
            make_contract(0x50000010u, "kernel32.dll", "GetLastError",
                          ImportContractState::Usable, 0),
        };
        std::vector<EmitAbsSlot> abs_slots;
        std::vector<EmitCodeRange> code_ranges;
        EmitTargetIndex target_index;
        target_index.imports = std::span<const EmitImportContract>(
            contracts.data(), contracts.size());
        target_index.abs_slots =
            std::span<const EmitAbsSlot>(abs_slots.data(), abs_slots.size());
        target_index.code_ranges = std::span<const EmitCodeRange>(
            code_ranges.data(), code_ranges.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xB9, 0x01, 0x00, 0x00, 0x00,  // mov ecx, 1
                      0xFF, 0x15, 0x10, 0x00, 0x00, 0x50,  // call [IAT]
                      0xB9, 0x02, 0x00, 0x00, 0x00,  // mov ecx, 2
                      0xFF, 0xD0,  // call eax
                      0xC3}),
            frameless, abi, nullptr, false, true, {}, {}, &target_index);
        expect_live(r, "abi: ecx write after call stays live");
        const IndirectCallRecord* rec = record_at(r, 0x00401010u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx && !rec->edx,
              "abi: ecx write after call stays live record");
    }

    // Feature A1: vtable-in-ECX via mov ecx, [obj]; mov r, [ecx+off]; call r.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x08,        // mov ecx, [eax]
                      0x8B, 0x51, 0x10,  // mov edx, [ecx+0x10]
                      0xFF, 0xD2,        // call edx
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: feature A vtable-in-ecx (mov+call r)");
        const IndirectCallRecord* rec = record_at(r, 0x00401005u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx,
              "abi: feature A vtable-in-ecx (mov+call r) record");
        check(r.definition.find(
                  "rt::resolve_fn<std::uint32_t()>(edx)()") !=
                  std::string::npos,
              "abi: feature A vtable-in-ecx shape drops ecx");
    }

    // Feature A2: vtable-in-ECX via direct call dword ptr [ecx + off].
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x08,        // mov ecx, [eax]
                      0xFF, 0x51, 0x10,  // call dword ptr [ecx+0x10]
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: feature A vtable-in-ecx (call [ecx+off])");
        const IndirectCallRecord* rec = record_at(r, 0x00401002u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx,
              "abi: feature A vtable-in-ecx (call [ecx+off]) record");
    }

    // Feature B: COM this-on-stack shape from 0x004A0570.  ECX has a visible
    // memory read, but vtable_reg=[obj_reg], target=[vtable_reg+off], and the
    // last pending push is obj_reg.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x86, 0x10, 0x04, 0x00, 0x00,  // mov eax,[esi+0x410]
                      0x8B, 0x10,                          // mov edx,[eax]
                      0x8B, 0x92, 0x90, 0x00, 0x00, 0x00,  // mov edx,[edx+0x90]
                      0x8B, 0x4E, 0x08,                    // mov ecx,[esi+8]
                      0x51,                                // push ecx
                      0x50,                                // push eax (this)
                      0xFF, 0xD2,                          // call edx
                      0x83, 0xC4, 0x08,                    // add esp, 8
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: feature B com-this-on-stack");
        const IndirectCallRecord* rec = record_at(r, 0x00401013u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx && rec->stack_args == 2,
              "abi: feature B com-this-on-stack record");
    }

    // Real __thiscall 0x0047967E shape: target=[vtable_reg], this in ECX; the
    // last push is an immediate, so the ECX candidate is retained.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x16,  // mov edx, [esi]
                      0x8B, 0x02,  // mov eax, [edx]
                      0x6A, 0x01,  // push 1
                      0x8B, 0xCE,  // mov ecx, esi
                      0xFF, 0xD0,  // call eax
                      0x83, 0xC4, 0x04,  // add esp, 4
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: thiscall 0x0047967E shape keeps ecx");
        const IndirectCallRecord* rec = record_at(r, 0x00401008u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx && !rec->edx && rec->stack_args == 1,
              "abi: thiscall 0x0047967E shape keeps ecx record");
        check(r.definition.find("/*ecx*/") != std::string::npos,
              "abi: thiscall 0x0047967E shape emits ecx");
    }

    // Real __thiscall 0x00401D21 shape: ECX = object, vtable is dereferenced
    // separately, and the last pending push is not the object register.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x56, 0x0C,        // mov edx,[esi+0x0C]
                      0x8B, 0x4E, 0x04,        // mov ecx,[esi+4] (object)
                      0x8B, 0x01,              // mov eax,[ecx]
                      0x8B, 0x40, 0x04,        // mov eax,[eax+4]
                      0x52,                    // push edx
                      0x8B, 0x56, 0x08,        // mov edx,[esi+8]
                      0x52,                    // push edx
                      0xFF, 0xD0,              // call eax
                      0x83, 0xC4, 0x08,        // add esp, 8
                      0xC3}),
            frameless, abi);
        expect_live(r, "abi: thiscall 0x00401D21 shape keeps ecx");
        const IndirectCallRecord* rec = record_at(r, 0x00401010u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx && !rec->edx && rec->stack_args == 2,
              "abi: thiscall 0x00401D21 shape keeps ecx record");
        check(r.definition.find("/*ecx*/") != std::string::npos,
              "abi: thiscall 0x00401D21 shape emits ecx");
    }

    // Explicit override still selects EDX (the target-ABI path is covered by
    // the existing target-resolution guards).
    {
        IndirectOverride ov;
        ov.call_ea = 0x00401000u;
        ov.ecx = false;
        ov.edx = true;
        ov.eax = false;
        ov.ebx = false;
        ov.esi = false;
        ov.edi = false;
        ov.stack_args = 0;
        ov.note = "abi guard override";
        const IndirectOverride overrides[1] = {ov};
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0xD0, 0xC3}), frameless, abi, nullptr, false, true,
            std::span<const IndirectOverride>(overrides, 1));
        check(r.definition.find("std::uint32_t /*edx*/") != std::string::npos,
              "abi: explicit override keeps edx");
        remember("abi: explicit override keeps edx", r.definition);
    }
}

// Host-implemented bodies (abi/host-overrides.tsv): strict parser, the
// "skip the body but keep the ABI artifacts" result shape, and the
// resolution.generated == false fail-closed check used by the driver.
void guard_host_overrides() {
    using age::engine::codegen::emit::HostBodyOverride;
    using age::engine::codegen::emit::HostBodyOverrides;
    using age::engine::codegen::emit::make_host_override_result;
    using age::engine::codegen::emit::parse_host_overrides;
    using age::engine::codegen::emit::validate_host_override_abi;

    // Valid text: UTF-8 BOM, comments, blank line, CRLF one line, uppercase
    // 0X prefix, spaces in the note.
    {
        HostBodyOverrides parsed;
        std::string error;
        const std::string text =
            "\xEF\xBB\xBF# host overrides\n"
            "\n"
            "HOST\t0x004E74B0\tcrt_memory\t_memcpy host body\r\n"
            "HOST\t0X004E78E0\tcrt_memory\t_memcpy_0 host body\n";
        check(parse_host_overrides(text, &parsed, &error),
              "host overrides: valid text parses" +
                  (error.empty() ? std::string() : ": " + error));
        check(parsed.entries.size() == 2,
              "host overrides: valid text has two entries");
        const auto it = parsed.entries.find(0x004E74B0u);
        check(it != parsed.entries.end() && it->second.ea == 0x004E74B0u &&
                  it->second.reason == "crt_memory" &&
                  it->second.note == "_memcpy host body",
              "host overrides: entry fields are preserved");
        check(parsed.entries.count(0x004E78E0u) == 1,
              "host overrides: second entry EA is parsed");
    }
    {
        HostBodyOverrides parsed;
        std::string error;
        check(parse_host_overrides("", &parsed, &error) &&
                  parsed.entries.empty(),
              "host overrides: empty contract parses to zero entries");
    }

    const auto rejects = [](const std::string& text, const std::string& label,
                            const char* needle) {
        HostBodyOverrides parsed;
        std::string error;
        const bool ok = parse_host_overrides(text, &parsed, &error);
        check(!ok, "host overrides: rejects " + label);
        check(!ok && error.find(needle) != std::string::npos,
              "host overrides: rejection names " + label,
              error.c_str());
    };
    rejects("BODY\t0x004E74B0\tcrt_memory\tnote\n", "unknown record",
            "unknown record type");
    rejects("HOST\t0x004E74B0\tcrt_memory\n", "three fields",
            "expected 4 tab-separated fields");
    rejects("HOST\t0x004E74B0\tcrt_memory\tnote\textra\n", "five fields",
            "expected 4 tab-separated fields");
    rejects("HOST\t0x004E74B0\t\tnote\n", "empty reason", "empty reason");
    rejects("HOST\t0x004E74B0\treason\t\n", "empty note", "empty note");
    rejects("HOST\t0\tcrt_memory\tnote\n", "zero EA",
            "invalid or zero EA");
    rejects("HOST\t0x100000000\tcrt_memory\tnote\n", "33-bit EA",
            "invalid or zero EA");
    rejects("HOST\t0x00ZZ0000\tcrt_memory\tnote\n", "non-hex EA",
            "invalid or zero EA");
    rejects("garbage line\n", "non-comment garbage", "expected 4");
    rejects("HOST\t0x004E74B0\tcrt_memory\tnote\n"
            "HOST\t0x004E74B0\tcrt_memory\tother note\n",
            "duplicate EA", "duplicate host override EA 0x004E74B0");

    // `_memcpy` / `_memcpy_0`: a body that cannot decode (decode_failed) gets
    // generated == false without a manual ABI override, and generated == true
    // with the three-stack cdecl/u32 manual ABI used by the real contract.
    BodyAbiFacts decode_failed_facts;
    decode_failed_facts.decode_failed = true;
    const BodyRegCompletion completion;
    const BodyAbiResolution no_abi = resolve_body_abi(
        decode_failed_facts, completion, nullptr, true, true);
    check(!no_abi.generated,
          "host overrides: decode_failed without manual ABI is not generated");

    ManualAbiOverride manual;
    std::string manual_error;
    const std::string manual_text =
        "GROUP\tmanual_crt\t0\t0\t0,4,8\tCaller\t0\ttrue\tcrt cdecl 3stack\n"
        "MEMBER\tmanual_crt\t0x004E74B0\n"
        "RETEA\t0x004E74B0\tu32\tcrt u32 return\n";
    check(parse_manual_overrides(manual_text, &manual, &manual_error),
          "host overrides: manual ABI test contract parses",
          manual_error.c_str());
    const ManualAbiSignature* signature =
        find_manual_signature(manual, 0x004E74B0u);
    check(signature != nullptr, "host overrides: manual signature is found");
    BodyAbiResolution resolved = resolve_body_abi(
        decode_failed_facts, completion, signature, true, true);
    check(resolved.generated, "host overrides: manual ABI makes it generated");
    check(resolved.manual, "host overrides: manual ABI is marked manual");
    check(resolved.return_kind == ReturnKind::U32 &&
              resolved.return_source == ReturnSource::Manual &&
              !resolved.return_unconfirmed,
          "host overrides: RETEA confirms u32 return");
    check(resolved.stack_offsets == std::vector<u32>({0, 4, 8}),
          "host overrides: three 32-bit stack arguments are kept");
    check(resolved.cleanup == CleanupOwner::Caller,
          "host overrides: cleanup stays Caller");
    check(!resolved.ecx && !resolved.edx,
          "host overrides: no register arguments");

    // The declaration and the dispatch signature tag are rendered from the
    // same resolution even though the body is skipped.
    const std::string prototype =
        render_prototype(0x004E74B0u, &resolved);
    check(prototype ==
              "std::uint32_t guest_fn_004E74B0(std::uint32_t arg0, "
              "std::uint32_t arg1, std::uint32_t arg2);",
          "host overrides: prototype is still rendered for the host EA",
          prototype.c_str());
    const std::string signature_tag = render_signature_tag(&resolved);
    std::size_t arg_tag_count = 0;
    std::size_t tag_pos = 0;
    while ((tag_pos = signature_tag.find(
                "::age::runtime::dynamic_dispatch::ArgTag::U32",
                tag_pos)) != std::string::npos) {
        ++arg_tag_count;
        tag_pos += 1;
    }
    check(arg_tag_count == 3 &&
              signature_tag.find(
                  "::age::runtime::dynamic_dispatch::RetTag::U32") !=
                  std::string::npos,
          "host overrides: dispatch signature tag keeps u32 return/3 args",
          signature_tag.c_str());

    HostBodyOverride entry;
    entry.ea = 0x004E74B0u;
    entry.reason = "crt_memory";
    entry.note = "overlap-safe host memcpy";
    std::string abi_error;
    check(!validate_host_override_abi(entry, no_abi, &abi_error),
          "host overrides: generated == false fails closed");
    check(abi_error.find("manual-overrides") != std::string::npos,
          "host overrides: fail-closed message asks for manual-overrides",
          abi_error.c_str());
    std::string generated_error;
    check(validate_host_override_abi(entry, resolved, &generated_error) &&
              generated_error.empty(),
          "host overrides: generated ABI passes validation");

    const EmitResult result = make_host_override_result(entry);
    check(result.status == EmitStatus::HostOverride,
          "host overrides: result status is HostOverride");
    check(std::string(emit_status_name(result.status)) == "host_override",
          "host overrides: status name is host_override");
    check(result.definition ==
              "// host-implemented: 0x004E74B0 crt_memory - "
              "overlap-safe host memcpy\n",
          "host overrides: definition is only the marker comment",
          result.definition.c_str());
    check(result.spots.empty() && !result.whole_reason.has_value() &&
              result.decoded_insns == 0 && result.lowered_insns == 0 &&
              result.indirect.empty() && result.incompatible.empty() &&
              result.imports.empty(),
          "host overrides: no body/spot/indirect rows are produced");
    check(result.definition.find("guest_fn_") == std::string::npos &&
              result.definition.find("manual_trap") == std::string::npos &&
              result.definition.find("// MANUAL @") == std::string::npos,
          "host overrides: marker contains no generated body/trap");
    check(result.detail == entry.note,
          "host overrides: manifest detail carries the contract note");
}


// 32g) Acyclic equal-arity pending slot merge (join Phi slots). Covers the
// positive merges (join -> call, join -> push -> 2-slot call, join -> pop,
// jcc true/fallthrough to two different joins) and the negative gates
// (unequal arity, cyclic backedge, 16-bit slot, predecessor pending_lost).
void guard_pending_slot_merge() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    BodyAbiResolution callee1 = make_abi();
    {
        BodyStackArg a0;
        a0.stack_off = 0;
        a0.width_bits = 32;
        callee1.stack_offsets = {0};
        callee1.stack_params = {a0};
    }
    BodyAbiResolution callee2 = make_abi();
    {
        BodyStackArg a0;
        a0.stack_off = 0;
        a0.width_bits = 32;
        BodyStackArg a1;
        a1.stack_off = 4;
        a1.width_bits = 32;
        callee2.stack_offsets = {0, 4};
        callee2.stack_params = {a0, a1};
    }
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee1, false},
        EmitAbiEntry{0x00401200u, &callee2, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());

    const std::string pj_decl = "std::uint32_t pj_00401011_0 = 0;";
    // 1) equal arity join -> 1-slot typed call.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x09, 0xC3,
                      0x90, 0x90, 0x90, 0x6A, 0x03, 0xEB, 0x01, 0x90, 0xE8,
                      0xEA, 0x00, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        require_no_manual(r, "pending merge equal arity call");
        check(r.definition.find(pj_decl) != std::string::npos &&
                  r.definition.find(pj_decl) <
                      r.definition.find("L_00401000:"),
              "pending merge equal arity call: pj declared before L_");
        check(r.definition.find("pj_00401011_0 = p0;") != std::string::npos &&
                  r.definition.find("pj_00401011_0 = p1;") != std::string::npos,
              "pending merge equal arity call: both pred edges assign pj");
        check(r.definition.find(
                  "eax = guest_fn_00401100(pj_00401011_0);") !=
                  std::string::npos,
              "pending merge equal arity call: call reads the Phi slot");
        check(r.incompatible.empty(),
              "pending merge equal arity call: no incompatible row");
        remember("pending merge equal arity call", r.definition);
    }

    // 2) join then a fresh push -> 2-slot typed call (Phi + new push).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x09, 0xC3,
                      0x90, 0x90, 0x90, 0x6A, 0x03, 0xEB, 0x01, 0x90, 0x6A,
                      0x04, 0xE8, 0xE8, 0x01, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        require_no_manual(r, "pending merge join then push");
        check(r.definition.find(
                  "eax = guest_fn_00401200(p2, pj_00401011_0);") !=
                  std::string::npos,
              "pending merge join then push: call takes new push then Phi");
        remember("pending merge join then push", r.definition);
    }

    // 3) join -> pop (the xtoa_s-shaped join/pop pattern).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x09, 0xC3,
                      0x90, 0x90, 0x90, 0x6A, 0x03, 0xEB, 0x01, 0x90, 0x58,
                      0xC3}),
            frameless, caller, &index);
        require_no_manual(r, "pending merge join pop");
        check(r.definition.find("eax = pj_00401011_0;") != std::string::npos,
              "pending merge join pop: pop reads the Phi slot");
        remember("pending merge join pop", r.definition);
    }

    // 4) one jcc block whose true target and fallthrough are two different
    // merge joins (both joins also have the other branch as a predecessor).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x01, 0x85, 0xC0, 0x74,
                      0x0A, 0x58, 0xC3, 0x6A, 0x03, 0x85, 0xC0, 0x74, 0xF8,
                      0xEB, 0x00, 0x58, 0xC3}),
            frameless, caller, &index);
        require_no_manual(r, "pending merge jcc two joins");
        check(r.definition.find("std::uint32_t pj_0040100A_0 = 0;") !=
                  std::string::npos &&
                  r.definition.find("std::uint32_t pj_00401014_0 = 0;") !=
                      std::string::npos,
              "pending merge jcc two joins: both pj are declared");
        check(r.definition.find("eax = pj_0040100A_0;") != std::string::npos &&
                  r.definition.find("eax = pj_00401014_0;") != std::string::npos,
              "pending merge jcc two joins: both pops read their own Phi");
        check(r.definition.find(
                  "        pj_00401014_0 = p0;\n"
                  "        goto L_00401014;\n"
                  "    }\n"
                  "    pj_0040100A_0 = p0;\n"
                  "    goto L_0040100A;") != std::string::npos,
              "pending merge jcc two joins: true/false edges assign apart");
        check(r.definition.find(
                  "        pj_0040100A_0 = p1;\n"
                  "        goto L_0040100A;") != std::string::npos &&
                  r.definition.find(
                  "    pj_00401014_0 = p1;\n"
                  "    goto L_00401014;") != std::string::npos,
              "pending merge jcc two joins: second pred assigns both targets");
        remember("pending merge jcc two joins", r.definition);
    }

    // 5) unequal arity: the join stays a conflict (baseline path).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x01, 0xEB, 0x09, 0xC3,
                      0x90, 0x90, 0x90, 0x6A, 0x02, 0x6A, 0x03, 0x90, 0xE8,
                      0xEA, 0x00, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        check(r.definition.find("pj_") == std::string::npos,
              "pending merge unequal arity: no pj emitted");
        check(has_spot_at(r, 0x00401011u, Reason::CallArgsMismatch),
              "pending merge unequal arity: call stays gated");
        check(has_spot_at(r, 0x00401004u, Reason::PushCrossBlock) &&
                  has_spot_at(r, 0x0040100Cu, Reason::PushCrossBlock) &&
                  has_spot_at(r, 0x0040100Eu, Reason::PushCrossBlock),
              "pending merge unequal arity: pushes stay accounted");
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "pending merge unequal arity: no live call");
        remember("pending merge unequal arity", r.definition);
    }

    // 6) loop backedge: equal arity (1 push on each side) but the header is
    // in a cyclic SCC, so it is frozen at the baseline conflict.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x6A, 0x01, 0xEB, 0x00, 0x85, 0xC0, 0x74, 0x05, 0x58,
                      0x6A, 0x02, 0xEB, 0xF7, 0xC3}),
            frameless, caller, &index);
        check(r.definition.find("pj_") == std::string::npos,
              "pending merge loop backedge: no pj emitted");
        check(has_spot_at(r, 0x00401008u, Reason::PopWithoutPush),
              "pending merge loop backedge: body pop stays manual");
        check(has_spot_at(r, 0x00401009u, Reason::PushCrossBlock),
              "pending merge loop backedge: body push stays accounted");
        remember("pending merge loop backedge", r.definition);
    }

    // 7) 16-bit slot: equal arity but one origin is a 66-prefixed push.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x0A, 0xC3,
                      0x90, 0x90, 0x90, 0x66, 0x6A, 0x03, 0xEB, 0x01, 0x90,
                      0xE8, 0xE9, 0x00, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        check(r.definition.find("pj_") == std::string::npos,
              "pending merge 16-bit slot: no pj emitted");
        check(has_spot_at(r, 0x00401012u, Reason::CallArgsMismatch),
              "pending merge 16-bit slot: call stays gated");
        check(has_spot_at(r, 0x00401004u, Reason::PushCrossBlock) &&
                  has_spot_at(r, 0x0040100Cu, Reason::PushCrossBlock),
              "pending merge 16-bit slot: both pushes stay accounted");
        remember("pending merge 16-bit slot", r.definition);
    }

    // 8) candidate join whose one predecessor is pending_lost (it comes from
    // an upstream unequal-arity conflict join that is not merged).
    {
        std::vector<u8> code;
        std::vector<std::pair<std::size_t, std::string>> fixups;
        std::vector<std::pair<std::string, std::size_t>> labels;
        const auto emit = [&](std::initializer_list<unsigned> values) {
            for (const unsigned v : values) code.push_back(static_cast<u8>(v));
        };
        const auto mark = [&](const std::string& name, std::size_t* out) {
            *out = code.size();
            labels.emplace_back(name, code.size());
        };
        const auto target_of = [&](const std::string& name) {
            for (const auto& item : labels) {
                if (item.first == name) return kEntry + static_cast<guest_ea>(item.second);
            }
            return kEntry;
        };
        const auto jump_rel32 = [&](const std::string& name) {
            emit({0xE9});
            fixups.emplace_back(code.size(), name);
            emit({0, 0, 0, 0});
        };
        const auto jz_rel32 = [&](const std::string& name) {
            emit({0x0F, 0x84});
            fixups.emplace_back(code.size(), name);
            emit({0, 0, 0, 0});
        };
        std::size_t unused = 0;
        emit({0x85, 0xC0});  // entry: test eax,eax
        jz_rel32("D");
        mark("A", &unused);
        emit({0x6A, 0x01});  // push 1
        jump_rel32("U");
        mark("Bpath", &unused);
        emit({0x6A, 0x02});  // push 2
        emit({0x6A, 0x03});  // push 3 (unequal arity vs A)
        jump_rel32("U");
        mark("D", &unused);
        emit({0x6A, 0x05});  // push 5
        jump_rel32("Bjoin");
        mark("U", &unused);
        emit({0x6A, 0x04});  // push 4 (U is pending_lost after its conflict)
        jump_rel32("Bjoin");
        std::size_t bjoin_off = 0;
        mark("Bjoin", &bjoin_off);
        const std::size_t call_off = code.size();
        emit({0xE8});
        fixups.emplace_back(code.size(), "callee");
        emit({0, 0, 0, 0});
        emit({0xC3});
        for (const auto& fix : fixups) {
            const guest_ea target =
                fix.second == "callee" ? guest_ea{0x00401100u}
                                       : target_of(fix.second);
            const guest_ea next = kEntry + static_cast<guest_ea>(fix.first) + 4;
            const u32 rel = static_cast<u32>(target - next);
            code[fix.first] = static_cast<u8>(rel & 0xFFu);
            code[fix.first + 1] = static_cast<u8>((rel >> 8) & 0xFFu);
            code[fix.first + 2] = static_cast<u8>((rel >> 16) & 0xFFu);
            code[fix.first + 3] = static_cast<u8>((rel >> 24) & 0xFFu);
        }
        const guest_ea call_ea = kEntry + static_cast<guest_ea>(call_off);
        const EmitResult r = emit_bytes(code, frameless, caller, &index);
        check(r.definition.find("pj_") == std::string::npos,
              "pending merge pred lost: no pj emitted");
        check(has_spot_at(r, call_ea, Reason::CallArgsMismatch),
              "pending merge pred lost: join call stays gated");
        check(r.definition.find("= guest_fn_") == std::string::npos,
              "pending merge pred lost: no live call");
        remember("pending merge pred lost", r.definition);
    }
}

// 33a) Dead-block elision: a decoded block with no path from the entry
// through the emitted CFG (MSVC C++ EH funclets, shared out-of-line chunks,
// unreachable handler blocks) is not emitted and produces no manual spot or
// incompatible record. Previously such blocks were lowered in place and
// produced structured traps even though no emitted edge could reach them.
void guard_cxx_frame_handler3_tail() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto mov_eax_imm32 = [&](std::vector<u8>& code, u32 value) {
        code.push_back(0xB8);
        append32(code, value);
    };
    const auto mov_edx_esp8 = [&](std::vector<u8>& code) {
        code.insert(code.end(), {0x8B, 0x54, 0x24, 0x08});
    };
    const auto lea_eax_edx_0c = [&](std::vector<u8>& code) {
        code.insert(code.end(), {0x8D, 0x42, 0x0C});
    };
    const auto jmp_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE9);
        append32(code, static_cast<u32>(target - next));
    };
    const std::vector<u8> reachable_prefix =
        bytes_of({0x55, 0x89, 0xE5, 0xC9, 0xC3});
    const std::string dead_label =
        "L_" + hex_ea(kEntry + static_cast<guest_ea>(reachable_prefix.size()))
                  .substr(2);

    // Positive: reachable ret, then the unreachable ___CxxFrameHandler3
    // funclet tail. The dead block is elided: no label, trap, spot or
    // incompatible row; the caller-facing path still returns normally.
    {
        std::vector<u8> code = reachable_prefix;
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7094u);
        const EmitResult r = emit_bytes(code, facts, abi);
        require_no_manual(r, "dead cxx handler tail");
        check(r.status == EmitStatus::EmittedAuto,
              "dead cxx handler tail: dead block adds no manual status");
        check(r.incompatible.empty(),
              "dead cxx handler tail: no incompatible call row");
        check(r.definition.find("seh_cxx_frame_handler3") ==
                  std::string::npos,
              "dead cxx handler tail: dead block emits no structured trap");
        check(r.definition.find(dead_label) == std::string::npos,
              "dead cxx handler tail: dead block label is not emitted");
        check(r.definition.find("guest_fn_004E7094") == std::string::npos,
              "dead cxx handler tail: no call to the runtime helper");
        check(r.definition.find("return eax;") != std::string::npos,
              "dead cxx handler tail: reachable path still returns");
        remember("dead cxx handler tail", r.definition);
    }

    // Positive: an unreachable handler stub block with the establisher-frame
    // load is dropped as a whole (no EspRelative spot, no zeroing
    // specialization emitted).
    {
        std::vector<u8> code = reachable_prefix;
        mov_edx_esp8(code);
        lea_eax_edx_0c(code);
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7094u);
        const EmitResult r = emit_bytes(code, facts, abi);
        require_no_manual(r, "dead seh handler stub entry");
        check(!has_spot(r, Reason::EspRelative),
              "dead seh handler stub entry: no EspRelative spot");
        check(r.definition.find("edx = 0u; /* seh handler stub establisher "
                                "frame */") == std::string::npos,
              "dead seh handler stub entry: dead block is not specialized");
        check(r.definition.find(dead_label) == std::string::npos,
              "dead seh handler stub entry: dead block label is not emitted");
        remember("dead seh handler stub entry", r.definition);
    }

    // Negative: a reachable entry block's `mov edx, [esp+8]` keeps the
    // fail-closed EspRelative classification.
    {
        const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
        std::vector<u8> code;
        mov_edx_esp8(code);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, frameless, abi);
        check(has_spot_at(r, kEntry, Reason::EspRelative),
              "seh handler stub reachable entry: EspRelative spot");
        check(r.status != EmitStatus::EmittedAuto,
              "seh handler stub reachable entry: not auto");
        check(r.definition.find("seh handler stub establisher frame") ==
                  std::string::npos,
              "seh handler stub reachable entry: no stub specialization");
    }

    // Negative: the same load in an unreachable block is also gone, whatever
    // its tail looks like.
    {
        std::vector<u8> code = reachable_prefix;
        mov_edx_esp8(code);
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7098u);
        const EmitResult r = emit_bytes(code, facts, abi);
        check(!has_spot(r, Reason::EspRelative) && r.spots.empty(),
              "dead seh handler stub wrong tail: dead block adds no spot");
        check(r.definition.find("seh_cxx_frame_handler3") == std::string::npos,
              "seh handler stub wrong tail: no structured handler trap");
    }

    const auto expect_dead_elided = [&](const std::vector<u8>& code,
                                        const char* label) {
        const EmitResult r = emit_bytes(code, facts, abi);
        check(r.definition.find("seh_cxx_frame_handler3") ==
                  std::string::npos,
              std::string(label) + ": no structured trap is emitted");
        check(r.spots.empty() && r.incompatible.empty(),
              std::string(label) + ": dead block adds no manual/incompatible");
        check(r.status == EmitStatus::EmittedAuto,
              std::string(label) + ": dead block adds no manual status");
        check(r.definition.find(dead_label) == std::string::npos,
              std::string(label) + ": dead block label is not emitted");
    };

    // All unreachable variants after the reachable ret are dead code: wrong
    // target EA, a nop between mov and jmp, a different state register, a
    // pending push, and zero / unaligned state immediates.
    {
        std::vector<u8> code = reachable_prefix;
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7098u);
        expect_dead_elided(code, "dead cxx handler other target");
    }
    {
        std::vector<u8> code = reachable_prefix;
        mov_eax_imm32(code, 0x00000004u);
        code.push_back(0x90);
        jmp_direct(code, 0x004E7094u);
        expect_dead_elided(code, "dead cxx handler nop between");
    }
    {
        std::vector<u8> code = reachable_prefix;
        code.insert(code.end(), {0xB9, 0x04, 0x00, 0x00, 0x00});
        jmp_direct(code, 0x004E7094u);
        expect_dead_elided(code, "dead cxx handler mov ecx");
    }
    {
        std::vector<u8> code = reachable_prefix;
        code.insert(code.end(), {0x6A, 0x04});
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7094u);
        expect_dead_elided(code, "dead cxx handler pending push");
    }
    {
        std::vector<u8> code = reachable_prefix;
        mov_eax_imm32(code, 0x00000000u);
        jmp_direct(code, 0x004E7094u);
        expect_dead_elided(code, "dead cxx handler zero imm");
    }
    {
        std::vector<u8> code = reachable_prefix;
        mov_eax_imm32(code, 0x00000002u);
        jmp_direct(code, 0x004E7094u);
        expect_dead_elided(code, "dead cxx handler unaligned imm");
    }
    // Negative: same tail on the reachable entry path stays fail-closed.
    {
        const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
        std::vector<u8> code;
        mov_eax_imm32(code, 0x00000004u);
        jmp_direct(code, 0x004E7094u);
        const EmitResult r = emit_bytes(code, frameless, abi);
        check(r.definition.find("seh_cxx_frame_handler3") ==
                  std::string::npos,
              "cxx frame handler3 reachable entry: structured trap is not "
              "emitted");
        check(!r.spots.empty() && !r.incompatible.empty(),
              "cxx frame handler3 reachable entry: fail-closed call gate");
    }
}

// 33b) Callee-cleanup ret imm completes the implied stack slots. Simulates
// `_WinMain@16 -> sub_4350B0` (Callee ret 4; the body never touches a stack
// slot) and a sparse ret-16 callee (observed {0,8,12}) using the real
// resolve_body_abi result in the call gate. Both calls must now go live.
void guard_callee_ret_imm_call_gate() {
    const auto scan = [](const std::vector<u8>& bytes, BodyFunctionScan* out) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry;
        range.end = kEntry + static_cast<guest_ea>(bytes.size());
        BodyInput input;
        input.entry_ea = kEntry;
        input.hull_base_ea = kEntry;
        input.hull = std::span<const u8>(bytes.data(), bytes.size());
        input.ranges = std::span<const CodeRange>(&range, 1);
        std::string error;
        return scan_body_function(input, out, &error);
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE8);
        append32(code, static_cast<u32>(target - next));
    };
    const BodyAbiFacts caller_facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();

    // _WinMain@16 -> sub_4350B0: Callee ret 4, body has no stack access.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x5D, 0xC2, 0x04, 0x00}),
                   &body),
              "callee ret-imm gate: sub_4350B0 ret-4 body scans");
        check(body.abi.stack_args.empty() && body.abi.cleanup_callee &&
                  body.abi.ret_imm_bytes == 4,
              "callee ret-imm gate: sub_4350B0 is Callee/4 with no stack "
              "access");
        BodyRegCompletion completion;
        BodyAbiResolution callee_abi = resolve_body_abi(
            body.abi, completion, nullptr, true, true);
        check(callee_abi.generated &&
                  callee_abi.stack_offsets == std::vector<u32>({0}) &&
                  callee_abi.stack_params.size() == 1,
              "callee ret-imm gate: resolution adds the implied slot 0");
        EmitAbiEntry entries[] = {{0x004350B0u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.push_back(0x6A);
        code.push_back(0x2A);  // push 0x2a
        call_direct(code, 0x004350B0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "callee ret-imm gate WinMain -> sub_4350B0");
        check(r.definition.find("eax = guest_fn_004350B0(p0);") !=
                  std::string::npos,
              "callee ret-imm gate: _WinMain@16 call to sub_4350B0 is live");
        check(r.incompatible.empty(),
              "callee ret-imm gate: _WinMain@16 call has no incompatible row");
        remember("callee ret-imm gate WinMain", r.definition);
    }

    // Sparse ret-16 callee: observed {0,8,12} -> completed {0,4,8,12}.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                             0x10, 0x8B, 0x55, 0x14, 0x5D, 0xC2, 0x10, 0x00}),
                   &body),
              "callee ret-imm gate: sparse ret-16 body scans");
        check(body.abi.stack_args.size() == 3 && body.abi.cleanup_callee &&
                  body.abi.ret_imm_bytes == 16,
              "callee ret-imm gate: sparse body observes {0,8,12} + ret 16");
        BodyRegCompletion completion;
        BodyAbiResolution callee_abi = resolve_body_abi(
            body.abi, completion, nullptr, true, true);
        check(callee_abi.generated &&
                  callee_abi.stack_offsets ==
                      std::vector<u32>({0, 4, 8, 12}) &&
                  callee_abi.stack_params.size() == 4,
              "callee ret-imm gate: sparse ret-16 resolution is {0,4,8,12}");
        EmitAbiEntry entries[] = {{0x004350C0u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(),
                    {0x6A, 0x44, 0x6A, 0x33, 0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x004350C0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "callee ret-imm gate sparse ret 16");
        check(r.definition.find(
                  "eax = guest_fn_004350C0(p3, p2, p1, p0);") !=
                  std::string::npos,
              "callee ret-imm gate: sparse ret-16 call passes with four args");
        check(r.incompatible.empty(),
              "callee ret-imm gate: sparse ret-16 call has no incompatible "
              "row");
        remember("callee ret-imm gate sparse ret 16", r.definition);
    }
}

// 33c) Caller-cleanup sparse slots: an auto Caller body that only observes a
// subset of its caller-pushed arguments resolves to the contiguous dword span
// [0, max_off]. The call gate must accept those calls as live; manual and
// type-unconfirmed sparse lists must stay gated.
void guard_caller_sparse_stack_slots_call_gate() {
    const auto scan = [](const std::vector<u8>& bytes, BodyFunctionScan* out) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry;
        range.end = kEntry + static_cast<guest_ea>(bytes.size());
        BodyInput input;
        input.entry_ea = kEntry;
        input.hull_base_ea = kEntry;
        input.hull = std::span<const u8>(bytes.data(), bytes.size());
        input.ranges = std::span<const CodeRange>(&range, 1);
        std::string error;
        return scan_body_function(input, out, &error);
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE8);
        append32(code, static_cast<u32>(target - next));
    };
    const BodyAbiFacts caller_facts = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller_abi = make_abi();

    // {4} -> {0,4}: two pushes -> live call.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x0C, 0x5D, 0xC3}),
                   &body),
              "caller slots gate: sparse {4} body scans");
        check(body.abi.stack_args.size() == 1 &&
                  body.abi.stack_args[0].stack_off == 4 &&
                  !body.abi.cleanup_callee && body.abi.ret_imm_bytes == 0,
              "caller slots gate: {4} body is Caller/0");
        BodyRegCompletion completion;
        BodyAbiResolution callee_abi =
            resolve_body_abi(body.abi, completion, nullptr, true, true);
        check(callee_abi.generated &&
                  callee_abi.stack_offsets == std::vector<u32>({0, 4}) &&
                  callee_abi.stack_params.size() == 2,
              "caller slots gate: {4} resolution completes to {0,4}");
        EmitAbiEntry entries[] = {{0x004350D0u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x004350D0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "caller slots gate {4} -> {0,4}");
        check(r.definition.find("eax = guest_fn_004350D0(p1, p0);") !=
                  std::string::npos,
              "caller slots gate: Caller {4} call passes with two args");
        check(r.incompatible.empty(),
              "caller slots gate: Caller {4} call has no incompatible row");
        remember("caller slots gate {4} -> {0,4}", r.definition);
    }

    // {4,8} -> {0,4,8}: three pushes -> live call.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x0C, 0x8B, 0x4D,
                             0x10, 0x5D, 0xC3}),
                   &body),
              "caller slots gate: sparse {4,8} body scans");
        BodyRegCompletion completion;
        BodyAbiResolution callee_abi =
            resolve_body_abi(body.abi, completion, nullptr, true, true);
        check(callee_abi.generated &&
                  callee_abi.stack_offsets == std::vector<u32>({0, 4, 8}) &&
                  callee_abi.stack_params.size() == 3,
              "caller slots gate: {4,8} resolution completes to {0,4,8}");
        EmitAbiEntry entries[] = {{0x004350E0u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x33, 0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x004350E0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "caller slots gate {4,8} -> {0,4,8}");
        check(r.definition.find("eax = guest_fn_004350E0(p2, p1, p0);") !=
                  std::string::npos,
              "caller slots gate: Caller {4,8} call passes with three args");
        check(r.incompatible.empty(),
              "caller slots gate: Caller {4,8} call has no incompatible row");
        remember("caller slots gate {4,8} -> {0,4,8}", r.definition);
    }

    // {0,4,12} -> {0,4,8,12}: four pushes -> live call.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x08, 0x8B, 0x4D,
                             0x0C, 0x8B, 0x55, 0x14, 0x5D, 0xC3}),
                   &body),
              "caller slots gate: sparse {0,4,12} body scans");
        BodyRegCompletion completion;
        BodyAbiResolution callee_abi =
            resolve_body_abi(body.abi, completion, nullptr, true, true);
        check(callee_abi.generated &&
                  callee_abi.stack_offsets ==
                      std::vector<u32>({0, 4, 8, 12}) &&
                  callee_abi.stack_params.size() == 4,
              "caller slots gate: {0,4,12} resolution completes to {0,4,8,12}");
        EmitAbiEntry entries[] = {{0x004350F0u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(),
                    {0x6A, 0x44, 0x6A, 0x33, 0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x004350F0u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "caller slots gate {0,4,12} -> {0,4,8,12}");
        check(r.definition.find(
                  "eax = guest_fn_004350F0(p3, p2, p1, p0);") !=
                  std::string::npos,
              "caller slots gate: Caller {0,4,12} call passes with four args");
        check(r.incompatible.empty(),
              "caller slots gate: Caller {0,4,12} call has no incompatible "
              "row");
        remember("caller slots gate {0,4,12} -> {0,4,8,12}", r.definition);
    }

    // Manual override with a sparse Caller list keeps its hole and stays gated
    // with the sparse stack offsets detail.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0x8B, 0x45, 0x0C, 0x5D, 0xC3}),
                   &body),
              "caller slots gate: manual sparse body scans");
        ManualAbiOverride overrides;
        std::string error;
        const std::string text =
            "GROUP\tg\t0\t0\t4\tCaller\t0\tfalse\tg\n"
            "MEMBER\tg\t0x00435100\n";
        check(parse_manual_overrides(text, &overrides, &error),
              "caller slots gate: manual sparse Caller TSV parses",
              error.c_str());
        const ManualAbiSignature* sig =
            find_manual_signature(overrides, 0x00435100u);
        BodyRegCompletion completion;
        BodyAbiResolution abi =
            sig != nullptr
                ? resolve_body_abi(body.abi, completion, sig, true, true)
                : BodyAbiResolution{};
        check(abi.generated && abi.manual &&
                  abi.stack_offsets == std::vector<u32>({4}),
              "caller slots gate: manual override keeps sparse {4}");
        EmitAbiEntry entries[] = {{0x00435100u, &abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x00435100u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        check(r.definition.find("= guest_fn_00435100") == std::string::npos,
              "caller slots gate: manual sparse call is not live");
        check(!r.incompatible.empty() &&
                  r.incompatible[0].detail.find("sparse stack offsets [4]") !=
                      std::string::npos,
              "caller slots gate: manual sparse call stays gated as sparse");
    }

    // An 80-bit FP argument leaves type_unconfirmed set: the resolution keeps
    // its sparse {4} list and the call gate does not emit a live call.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0xDB, 0x6D, 0x0C, 0x5D, 0xC3}),
                   &body),
              "caller slots gate: 80-bit FP body scans");
        BodyRegCompletion completion;
        BodyAbiResolution abi =
            resolve_body_abi(body.abi, completion, nullptr, true, true);
        check(abi.generated && abi.type_unconfirmed &&
                  abi.stack_offsets == std::vector<u32>({4}),
              "caller slots gate: type_unconfirmed keeps sparse {4}");
        EmitAbiEntry entries[] = {{0x00435110u, &abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x00435110u);
        code.push_back(0xC3);
        const EmitResult r = emit_bytes(code, caller_facts, caller_abi, &index);
        check(r.definition.find("= guest_fn_00435110") == std::string::npos,
              "caller slots gate: type_unconfirmed call is not live");
        bool sparse_reported = false;
        bool wide_gated = false;
        for (const IncompatibleCall& call : r.incompatible) {
            if (call.detail.find("sparse stack offsets") != std::string::npos) {
                sparse_reported = true;
            }
            if (call.detail.find("wider than 32 bits") != std::string::npos) {
                wide_gated = true;
            }
        }
        check(!r.incompatible.empty() && wide_gated && !sparse_reported,
              "caller slots gate: type_unconfirmed wide arg stays gated");
    }
}

// 33b) Direct-call gate: surplus pending pushes (pending > declared stack
// slots) are allowed only for a direct Call whose typed Callee/Caller cleanup
// contract accounts for the declared slots, with every pending slot 32-bit.
// Callee-cleanup pops exactly the top slots; caller-cleanup keeps the stack
// for a later add esp / pop r32; every other shape stays fail-closed.
void guard_direct_call_surplus() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const guest_ea kCalleeA = 0x00401100u;
    const guest_ea kCalleeB = 0x00401200u;
    const guest_ea kCalleeC = 0x00401300u;

    const auto make_callee = [](u32 slots, CleanupOwner cleanup,
                                u16 ret_imm) {
        BodyAbiResolution abi = make_abi();
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        for (u32 k = 0; k < slots; ++k) {
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
            abi.stack_offsets.push_back(k * 4u);
        }
        return abi;
    };
    const auto emit_code = [&](const std::vector<u8>& code,
                               std::vector<EmitAbiEntry> entries) {
        std::sort(entries.begin(), entries.end(),
                  [](const EmitAbiEntry& a, const EmitAbiEntry& b) {
                      return a.ea < b.ea;
                  });
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        return emit_bytes(code, frameless, caller, &index);
    };
    const auto push_imm = [](std::vector<u8>& code, u8 value) {
        code.push_back(0x6A);
        code.push_back(value);
    };
    const auto add_esp = [](std::vector<u8>& code, u8 value) {
        code.push_back(0x83);
        code.push_back(0xC4);
        code.push_back(value);
    };
    const auto pop_reg = [](std::vector<u8>& code, u8 reg) {
        code.push_back(static_cast<u8>(0x58 + reg));
    };
    const auto call_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const auto jmp_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE9);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const auto expect_gated = [&](const EmitResult& r, guest_ea call_ea,
                                  const char* label) {
        check(r.definition.find("= guest_fn_") == std::string::npos,
              std::string(label) + ": no live call");
        check(has_spot_at(r, call_ea, Reason::CallArgsMismatch),
              std::string(label) + ": call site has call_args_mismatch");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].site_ea == call_ea &&
                  r.incompatible[0].reason == Reason::CallArgsMismatch,
              std::string(label) + ": incompatible call_args_mismatch row");
    };
    const auto expect_two_push_gated = [&](BodyAbiResolution callee,
                                           const char* label) {
        std::vector<u8> code;
        push_imm(code, 0x11);
        push_imm(code, 0x22);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, label);
    };

    // 1) Callee-cleanup surplus: the inner ret 4 pops only its own declared
    // slot; the outer pending push survives for the next callee-cleanup call.
    {
        BodyAbiResolution inner = make_callee(1, CleanupOwner::Callee, 4);
        BodyAbiResolution outer = make_callee(1, CleanupOwner::Callee, 4);
        std::vector<u8> code;
        push_imm(code, 0x11);  // outer argument
        push_imm(code, 0x22);  // inner argument
        call_direct(code, kCalleeA);
        call_direct(code, kCalleeB);
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &inner, false},
                   EmitAbiEntry{kCalleeB, &outer, false}});
        require_no_manual(r, "surplus callee-cleanup retained");
        check(r.definition.find("eax = guest_fn_00401100(p1);") !=
                  std::string::npos,
              "surplus callee-cleanup retained: inner call takes top push");
        check(r.definition.find("eax = guest_fn_00401200(p0);") !=
                  std::string::npos,
              "surplus callee-cleanup retained: outer call sees survivor");
        check(r.incompatible.empty(),
              "surplus callee-cleanup retained: no incompatible row");
        remember("surplus callee-cleanup retained", r.definition);
    }

    // 1b) Zero-slot Callee thunk nested between outer pushes: a tail-jump
    // thunk with slots=0, ret_imm=0 and no_ret=true has a net-zero stack
    // effect (call/ret cancel and nothing is popped), so the four outer
    // push(r32) arguments must survive the inner call and feed the 5-slot
    // stdcall target after push eax.
    {
        BodyAbiResolution thunk = make_callee(0, CleanupOwner::Callee, 0);
        thunk.no_ret = true;
        BodyAbiResolution outer = make_callee(5, CleanupOwner::Callee, 20);
        std::vector<u8> code;
        code.push_back(0x51);  // push ecx (outer arg 4 -> p0)
        code.push_back(0x52);  // push edx (outer arg 3 -> p1)
        code.push_back(0x53);  // push ebx (outer arg 2 -> p2)
        code.push_back(0x56);  // push esi (outer arg 1 -> p3)
        const guest_ea inner_call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);  // 0-slot no-ret Callee thunk
        code.push_back(0x50);         // push eax (outer arg 0 -> p4)
        const guest_ea outer_call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeB);  // 5-slot stdcall
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &thunk, false},
                   EmitAbiEntry{kCalleeB, &outer, false}});
        require_no_manual(r, "zero-slot callee thunk nested");
        check(r.definition.find("eax = guest_fn_00401100();") !=
                  std::string::npos,
              "zero-slot callee thunk nested: inner thunk call is emitted");
        check(r.definition.find(
                  "eax = guest_fn_00401200(p4, p3, p2, p1, p0);") !=
                  std::string::npos,
              "zero-slot callee thunk nested: outer 5-slot call keeps all "
              "four outer pushes plus push eax");
        check(!has_spot_at(r, inner_call_ea, Reason::CallArgsMismatch) &&
                  !has_spot_at(r, outer_call_ea, Reason::CallArgsMismatch),
              "zero-slot callee thunk nested: neither call is gated");
        check(r.incompatible.empty(),
              "zero-slot callee thunk nested: no incompatible row");
        remember("zero-slot callee thunk nested", r.definition);
    }

    // 2) Caller-cleanup nested f(a, g(b)): inner call retains both pushes,
    // add esp,4 consumes g's argument, then f receives (result, a).
    {
        BodyAbiResolution g = make_callee(1, CleanupOwner::Caller, 0);
        BodyAbiResolution f = make_callee(2, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);  // f's first arg, kept pending (p0)
        push_imm(code, 0x22);  // g's arg b (p1)
        call_direct(code, kCalleeA);  // g(b): surplus, KeepAll
        add_esp(code, 4);             // caller cleans g's arg (p1)
        code.push_back(0x50);         // push eax (g result p2)
        call_direct(code, kCalleeB);  // f(result, a)
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &g, false},
                   EmitAbiEntry{kCalleeB, &f, false}});
        require_no_manual(r, "surplus caller nested add esp");
        check(r.definition.find("eax = guest_fn_00401100(p1);") !=
                  std::string::npos,
              "surplus caller nested add esp: g receives b");
        check(r.definition.find("eax = guest_fn_00401200(p2, p0);") !=
                  std::string::npos,
              "surplus caller nested add esp: f receives result and outer arg");
        check(r.incompatible.empty(),
              "surplus caller nested add esp: no incompatible row");
        remember("surplus caller nested add esp", r.definition);
    }

    // 3) Two consecutive caller-cleanup surplus calls followed by a merged
    // add esp,8 that consumes both inner arguments and leaves the outer push.
    {
        BodyAbiResolution f1 = make_callee(1, CleanupOwner::Caller, 0);
        BodyAbiResolution f2 = make_callee(1, CleanupOwner::Caller, 0);
        BodyAbiResolution f3 = make_callee(1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);  // outer p0
        push_imm(code, 0x22);  // f1 arg p1
        call_direct(code, kCalleeA);
        push_imm(code, 0x33);  // f2 arg p2
        call_direct(code, kCalleeB);
        add_esp(code, 8);      // merged cleanup of p2 and p1
        call_direct(code, kCalleeC);
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &f1, false},
                   EmitAbiEntry{kCalleeB, &f2, false},
                   EmitAbiEntry{kCalleeC, &f3, false}});
        require_no_manual(r, "surplus merged add esp 8");
        check(r.definition.find("eax = guest_fn_00401100(p1);") !=
                  std::string::npos,
              "surplus merged add esp 8: f1 takes p1");
        check(r.definition.find("eax = guest_fn_00401200(p2);") !=
                  std::string::npos,
              "surplus merged add esp 8: f2 takes p2");
        check(r.definition.find("eax = guest_fn_00401300(p0);") !=
                  std::string::npos,
              "surplus merged add esp 8: stale args removed, outer survives");
        check(r.incompatible.empty(),
              "surplus merged add esp 8: no incompatible row");
        remember("surplus merged add esp 8", r.definition);
    }

    // 4) Caller-cleanup surplus followed by pop r32 cleanup.
    {
        BodyAbiResolution f1 = make_callee(1, CleanupOwner::Caller, 0);
        BodyAbiResolution f2 = make_callee(1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);  // outer p0
        push_imm(code, 0x22);  // f1 arg p1
        call_direct(code, kCalleeA);
        pop_reg(code, 1);      // pop ecx consumes p1
        call_direct(code, kCalleeB);
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &f1, false},
                   EmitAbiEntry{kCalleeB, &f2, false}});
        require_no_manual(r, "surplus caller pop cleanup");
        check(r.definition.find("eax = guest_fn_00401100(p1);") !=
                  std::string::npos &&
                  r.definition.find("ecx = p1;") != std::string::npos &&
                  r.definition.find("eax = guest_fn_00401200(p0);") !=
                      std::string::npos,
              "surplus caller pop cleanup: pop consumes arg, outer survives");
        check(r.incompatible.empty(),
              "surplus caller pop cleanup: no incompatible row");
        remember("surplus caller pop cleanup", r.definition);
    }

    // 5) Fail-closed negatives.
    {
        BodyAbiResolution callee = make_callee(2, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "surplus neg pending<slots");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller, 4);
        expect_two_push_gated(callee, "surplus neg caller ret_imm!=0");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Callee, 8);
        expect_two_push_gated(callee, "surplus neg callee ret_imm!=slots*4");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Callee, 0);
        expect_two_push_gated(callee, "surplus neg callee ret_imm<slots*4");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Callee, 4);
        callee.no_ret = true;
        expect_two_push_gated(callee, "surplus neg callee no_ret");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Callee, 4);
        callee.ret_imm_unique = false;
        expect_two_push_gated(callee, "surplus neg callee ret_imm_conflict");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Unknown, 0);
        expect_two_push_gated(callee, "surplus neg cleanup owner unknown");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller, 0);
        callee.st0 = true;
        callee.st0_inputs = 1;
        expect_two_push_gated(callee, "surplus neg callee st0 input");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        code.insert(code.end(), {0x66, 0x6A, 0x02});  // 16-bit push
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "surplus neg 16-bit push");
    }
    {
        BodyAbiResolution callee = make_abi();
        callee.cleanup = CleanupOwner::Caller;
        callee.stack_offsets = {0, 8};
        BodyStackArg a0;
        a0.stack_off = 0;
        a0.width_bits = 32;
        BodyStackArg a1;
        a1.stack_off = 8;
        a1.width_bits = 32;
        callee.stack_params = {a0, a1};
        std::vector<u8> code;
        push_imm(code, 0x11);
        push_imm(code, 0x22);
        push_imm(code, 0x33);
        push_imm(code, 0x44);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "surplus neg sparse stack offsets");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].detail.find("sparse stack offsets") !=
                      std::string::npos &&
                  r.incompatible[0].detail.find("[0,8]") != std::string::npos,
              "surplus neg sparse stack offsets: sparse detail names offsets");
    }
    {
        BodyAbiResolution callee = make_callee(1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        push_imm(code, 0x22);
        const guest_ea jmp_ea =
            kEntry + static_cast<guest_ea>(code.size());
        jmp_direct(code, kCalleeA);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        check(r.definition.find("return guest_fn_") == std::string::npos &&
                  r.definition.find("= guest_fn_") == std::string::npos,
              "surplus neg tail jmp: no live call or tail return");
        check(r.incompatible.size() == 1 && r.incompatible[0].tail &&
                  r.incompatible[0].site_ea == jmp_ea &&
                  r.incompatible[0].reason == Reason::CallArgsMismatch,
              "surplus neg tail jmp: tail incompatible call_args_mismatch row");
        check(has_spot_at(r, jmp_ea, Reason::CallArgsMismatch),
              "surplus neg tail jmp: jmp site has call_args_mismatch");
    }

    // 6) DAG merge + surplus: the join Phi slot is retained across a surplus
    // caller-cleanup call and consumed by the following exact call.
    {
        BodyAbiResolution f1 = make_callee(1, CleanupOwner::Caller, 0);
        BodyAbiResolution f2 = make_callee(1, CleanupOwner::Caller, 0);
        std::vector<u8> code = bytes_of(
            {0x85, 0xC0, 0x74, 0x08, 0x6A, 0x02, 0xEB, 0x09, 0xC3,
             0x90, 0x90, 0x90, 0x6A, 0x03, 0xEB, 0x01, 0x90});
        push_imm(code, 0x04);         // join argument p2
        call_direct(code, kCalleeA);  // f1(p2) surplus, KeepAll
        pop_reg(code, 1);             // pop ecx consumes p2
        call_direct(code, kCalleeB);  // f2(pj) exact
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &f1, false},
                   EmitAbiEntry{kCalleeB, &f2, false}});
        require_no_manual(r, "surplus dag phi merge");
        check(r.definition.find("std::uint32_t pj_00401011_0 = 0;") !=
                  std::string::npos,
              "surplus dag phi merge: pj declared before labels");
        check(r.definition.find("pj_00401011_0 = p0;") != std::string::npos &&
                  r.definition.find("pj_00401011_0 = p1;") !=
                      std::string::npos,
              "surplus dag phi merge: predecessor edges still assign pj");
        check(r.definition.find("eax = guest_fn_00401100(p2);") !=
                  std::string::npos,
              "surplus dag phi merge: f1 takes fresh push");
        check(r.definition.find("ecx = p2;") != std::string::npos,
              "surplus dag phi merge: pop consumes fresh push");
        check(r.definition.find("eax = guest_fn_00401200(pj_00401011_0);") !=
                  std::string::npos,
              "surplus dag phi merge: f2 reads the Phi slot");
        check(r.incompatible.empty(),
              "surplus dag phi merge: no incompatible row");
        remember("surplus dag phi merge", r.definition);
    }

    // 7) add esp boundary regressions: larger-than-pending add esp, sub esp
    // and leave still take the fail-closed clear_pending_with_spots path.
    {
        struct BoundaryCase {
            const char* label;
            std::vector<u8> bytes;
        };
        std::vector<BoundaryCase> cases;
        {
            std::vector<u8> code;
            push_imm(code, 0x11);
            add_esp(code, 8);  // 2 words > 1 pending word
            code.push_back(0xC3);
            cases.push_back({"add esp larger than pending", std::move(code)});
        }
        {
            std::vector<u8> code;
            push_imm(code, 0x11);
            code.insert(code.end(), {0x83, 0xEC, 0x04});  // sub esp, 4
            code.push_back(0xC3);
            cases.push_back({"sub esp", std::move(code)});
        }
        for (const BoundaryCase& c : cases) {
            const EmitResult r = emit_bytes(c.bytes, frameless, caller);
            check(has_spot_at(r, kEntry, Reason::PushCrossBlock),
                  std::string("add esp boundary ") + c.label +
                      ": pending push reported");
            check(r.definition.find("= guest_fn_") == std::string::npos,
                  std::string("add esp boundary ") + c.label +
                      ": no live call");
        }
        // leave is structural only in a recognized StandardEbp frame.
        {
            const BodyAbiFacts standard =
                make_facts(BodyFrameKind::StandardEbp);
            const std::vector<u8> code =
                bytes_of({0x55, 0x89, 0xE5, 0x6A, 0x05, 0xC9, 0xC3});
            const EmitResult r = emit_bytes(code, standard, caller);
            check(has_spot_at(r, kEntry + 3, Reason::PushCrossBlock),
                  "add esp boundary leave: pending push reported");
            check(r.definition.find("= guest_fn_") == std::string::npos,
                  "add esp boundary leave: no live call");
        }
    }
}

// 33b-bis) Double-return surplus: a Double-returning callee may consume the
// top declared stack slots while outer pending arguments survive, so the
// pre-positioned outer slot reaches the following exact call. Both cleanup
// owners must keep their integer stack effect (Caller KeepAll, Callee
// PopSlots) independent of the x87 result.
void guard_double_return_surplus() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution caller = make_abi();
    caller.return_kind = ReturnKind::Double;
    const guest_ea kCalleeA = 0x00401100u;
    const guest_ea kCalleeB = 0x00401200u;
    const auto make_callee = [](u32 slots, CleanupOwner cleanup, u16 ret_imm,
                                ReturnKind kind) {
        BodyAbiResolution abi = make_abi();
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        abi.return_kind = kind;
        for (u32 k = 0; k < slots; ++k) {
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
            abi.stack_offsets.push_back(k * 4u);
        }
        return abi;
    };
    const auto emit_code = [&](const std::vector<u8>& code,
                               std::vector<EmitAbiEntry> entries) {
        std::sort(entries.begin(), entries.end(),
                  [](const EmitAbiEntry& a, const EmitAbiEntry& b) {
                      return a.ea < b.ea;
                  });
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        return emit_bytes(code, frameless, caller, &index);
    };
    const auto push_imm = [](std::vector<u8>& code, u8 value) {
        code.push_back(0x6A);
        code.push_back(value);
    };
    const auto add_esp = [](std::vector<u8>& code, u8 value) {
        code.push_back(0x83);
        code.push_back(0xC4);
        code.push_back(value);
    };
    const auto call_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };

    // Caller-cleanup Double callee: the surplus outer push survives the
    // call and add esp,4 consumes only the inner argument; a later exact
    // call receives the outer push plus its own fresh push.
    {
        BodyAbiResolution inner =
            make_callee(1, CleanupOwner::Caller, 0, ReturnKind::Double);
        BodyAbiResolution outer =
            make_callee(2, CleanupOwner::Caller, 0, ReturnKind::U32);
        std::vector<u8> code;
        push_imm(code, 0x11);  // outer p0
        push_imm(code, 0x22);  // inner p1
        const guest_ea inner_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        add_esp(code, 4);
        push_imm(code, 0x33);  // outer p2
        const guest_ea outer_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeB);
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &inner, false},
                   EmitAbiEntry{kCalleeB, &outer, false}});
        require_no_manual(r, "double return caller-cleanup surplus");
        check(r.definition.find(
                  "fp0 = guest_fn_00401100(p1);") != std::string::npos,
              "double return caller-cleanup surplus: inner Double call "
              "takes the top pending slot");
        check(r.definition.find(
                  "eax = guest_fn_00401200(p2, p0);") != std::string::npos,
              "double return caller-cleanup surplus: outer exact call sees "
              "the surviving push");
        check(!has_spot_at(r, inner_ea, Reason::CallArgsMismatch) &&
                  !has_spot_at(r, outer_ea, Reason::CallArgsMismatch),
              "double return caller-cleanup surplus: neither call is gated");
        check(r.incompatible.empty(),
              "double return caller-cleanup surplus: no incompatible row");
        remember("double return caller-cleanup surplus", r.definition);
    }

    // Callee-cleanup Double callee: ret 4 pops only its own declared slot;
    // the outer pending slot remains and feeds the following exact stdcall.
    {
        BodyAbiResolution inner =
            make_callee(1, CleanupOwner::Callee, 4, ReturnKind::Double);
        BodyAbiResolution outer =
            make_callee(1, CleanupOwner::Callee, 4, ReturnKind::U32);
        std::vector<u8> code;
        push_imm(code, 0x11);  // outer p0
        push_imm(code, 0x22);  // inner p1
        const guest_ea inner_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        const guest_ea outer_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeB);
        code.push_back(0xC3);
        const EmitResult r = emit_code(
            code, {EmitAbiEntry{kCalleeA, &inner, false},
                   EmitAbiEntry{kCalleeB, &outer, false}});
        require_no_manual(r, "double return callee-cleanup surplus");
        check(r.definition.find(
                  "fp0 = guest_fn_00401100(p1);") != std::string::npos,
              "double return callee-cleanup surplus: inner Double call "
              "takes the top pending slot");
        check(r.definition.find(
                  "eax = guest_fn_00401200(p0);") != std::string::npos,
              "double return callee-cleanup surplus: outer exact call sees "
              "the surviving push");
        check(!has_spot_at(r, inner_ea, Reason::CallArgsMismatch) &&
                  !has_spot_at(r, outer_ea, Reason::CallArgsMismatch),
              "double return callee-cleanup surplus: neither call is gated");
        check(r.incompatible.empty(),
              "double return callee-cleanup surplus: no incompatible row");
        remember("double return callee-cleanup surplus", r.definition);
    }
}

// 33b-ter) Cross-block target-register must-def: a register defined on every
// reachable predecessor feeds a non-head indirect call at the join. If only
// one predecessor defines the register the must-def intersection is empty and
// the target stays IndirectTargetAmbiguous. A caller ABI-declared entry
// register is defined at the entry block.
void guard_cross_block_target_mustdef() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };

    // Both predecessors define edi; the join block starts with nop and the
    // indirect call follows, so only the cross-block must-def rule can prove
    // the target.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC9, 0x74, 0x07,
                      0xBF, 0x11, 0x00, 0x00, 0x00, 0xEB, 0x05,
                      0xBF, 0x22, 0x00, 0x00, 0x00, 0x90,
                      0xFF, 0xD7, 0xC3}),
            frameless, caller);
        const guest_ea call_ea = kEntry + 17;
        require_no_manual(r, "cross-block must-def both predecessors");
        check(!has_spot_at(r, call_ea, Reason::IndirectTargetAmbiguous),
              "cross-block must-def both predecessors: target is defined");
        check(has(r, "rt::resolve_fn<std::uint32_t()>(edi)();"),
              "cross-block must-def both predecessors: live call emitted");
        check(r.indirect.size() == 1 &&
                  r.indirect[0].status == IndirectStatus::AutoInferred,
              "cross-block must-def both predecessors: auto-inferred record");
        remember("cross-block must-def both predecessors", r.definition);
    }
    // Only the fallthrough predecessor defines edi; the jz path jumps
    // straight to the join, so the intersection must be empty.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC9, 0x74, 0x05,
                      0xBF, 0x11, 0x00, 0x00, 0x00, 0x90,
                      0xFF, 0xD7, 0xC3}),
            frameless, caller);
        const guest_ea call_ea = kEntry + 10;
        check(!has(r, "rt::resolve_fn<"),
              "cross-block must-def single predecessor: no live call");
        check(has_spot_at(r, call_ea, Reason::IndirectTargetAmbiguous),
              "cross-block must-def single predecessor: still ambiguous");
        remember("cross-block must-def single predecessor", r.definition);
    }
    // An ABI-declared entry register is defined on every path from entry.
    {
        BodyAbiResolution entry_args = make_abi();
        entry_args.edi = true;
        const EmitResult r =
            emit_bytes(bytes_of({0xFF, 0xD7, 0xC3}), frameless, entry_args);
        require_no_manual(r, "cross-block must-def entry parameter");
        check(has(r, "rt::resolve_fn<std::uint32_t()>(edi)();"),
              "cross-block must-def entry parameter: declared register is "
              "defined at entry");
        remember("cross-block must-def entry parameter", r.definition);
    }
}

// 33b-quater) A block ending in a known-noreturn direct call that was actually
// emitted has an unobservable continuation: pending argument pushes are dead
// state, not PushCrossBlock manual spots. The check covers both a known
// noreturn symbol and the pinned 0x004F1557 abort helper (no descriptive
// symbol), while a normal returning callee still reports the pending push.
void guard_noreturn_direct_call_tail_pending() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto emit_tail = [&](guest_ea target, const char* symbol,
                               const BodyAbiResolution& callee) {
        EmitAbiEntry entry;
        entry.ea = target;
        entry.abi = &callee;
        entry.label_only = false;
        entry.symbol = symbol;
        std::vector<EmitAbiEntry> abis = {entry};
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        std::vector<u8> code = {0x6A, 0x01, 0x6A, 0x02,
                                0xE8, 0x00, 0x00, 0x00, 0x00};
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size());
        const u32 rel = static_cast<u32>(target - next);
        code[5] = static_cast<u8>(rel & 0xFFu);
        code[6] = static_cast<u8>((rel >> 8) & 0xFFu);
        code[7] = static_cast<u8>((rel >> 16) & 0xFFu);
        code[8] = static_cast<u8>((rel >> 24) & 0xFFu);
        return emit_bytes(code, frameless, caller, &index);
    };
    {
        BodyAbiResolution callee = make_abi();
        const EmitResult r = emit_tail(0x00401100u, "abort", callee);
        require_no_manual(r, "noreturn direct call tail (symbol)");
        check(r.definition.find("guest_fn_00401100") != std::string::npos,
              "noreturn direct call tail (symbol): call emitted");
        check(!has_spot(r, Reason::PushCrossBlock),
              "noreturn direct call tail (symbol): pending cleared");
        remember("noreturn direct call tail symbol", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        const EmitResult r = emit_tail(0x004F1557u, "sub_4F1557", callee);
        require_no_manual(r, "noreturn direct call tail (0x4F1557)");
        check(r.definition.find("guest_fn_004F1557") != std::string::npos,
              "noreturn direct call tail (0x4F1557): call emitted");
        check(!has_spot(r, Reason::PushCrossBlock),
              "noreturn direct call tail (0x4F1557): pending cleared");
        remember("noreturn direct call tail 4F1557", r.definition);
    }
    {
        BodyAbiResolution callee = make_abi();
        const EmitResult r = emit_tail(0x00401100u, "ordinary_helper", callee);
        check(r.definition.find("guest_fn_00401100") != std::string::npos,
              "noreturn direct call tail: returning callee still emitted");
        check(has_spot(r, Reason::PushCrossBlock),
              "noreturn direct call tail: returning callee keeps the "
              "pending PushCrossBlock");
        remember("noreturn direct call tail returning callee", r.definition);
    }
}

// 33b-quinquies) A dead fallthrough edge from a known-noreturn direct call
// (such as __CxxThrowException@8) must not pollute the join block's pending
// stack in pending-stack dataflow.
void guard_noreturn_dead_fallthrough_pending_join() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    BodyAbiResolution callee = make_stack_abi({0});
    callee.ecx = true;
    callee.cleanup = CleanupOwner::Callee;
    callee.ret_imm_bytes = 4;
    callee.ret_imm_unique = true;
    callee.return_unconfirmed = false;
    BodyAbiResolution noreturn_callee = make_abi();

    const guest_ea kCalleeEa = 0x00401100u;
    const guest_ea kThrowEa = 0x00401200u;
    EmitAbiEntry callee_entry;
    callee_entry.ea = kCalleeEa;
    callee_entry.abi = &callee;
    callee_entry.label_only = false;
    callee_entry.symbol = "callee_thiscall_1arg";
    EmitAbiEntry throw_entry;
    throw_entry.ea = kThrowEa;
    throw_entry.abi = &noreturn_callee;
    throw_entry.label_only = false;
    throw_entry.symbol = "__CxxThrowException@8";
    std::vector<EmitAbiEntry> abis = {callee_entry, throw_entry};
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());

    // push ebx; cmp eax, 1; jz join;
    // call callee_thiscall_1arg; call __CxxThrowException@8;
    // join: call callee_thiscall_1arg; ret
    std::vector<u8> code = {
        0x53,                                // 0x401000: push ebx
        0x83, 0xF8, 0x01,                    // 0x401001: cmp eax, 1
        0x74, 0x0A,                          // 0x401004: jz +0x0A -> 0x401010
        0xE8, 0x00, 0x00, 0x00, 0x00,        // 0x401006: call callee
        0xE8, 0x00, 0x00, 0x00, 0x00,        // 0x40100B: call __CxxThrowException
        0xE8, 0x00, 0x00, 0x00, 0x00,        // 0x401010: join: call callee
        0xC3,                                // 0x401015: ret
    };
    const auto patch_rel32 = [&](std::size_t off, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(off + 4);
        const u32 rel = static_cast<u32>(target - next);
        code[off] = static_cast<u8>(rel & 0xFFu);
        code[off + 1] = static_cast<u8>((rel >> 8) & 0xFFu);
        code[off + 2] = static_cast<u8>((rel >> 16) & 0xFFu);
        code[off + 3] = static_cast<u8>((rel >> 24) & 0xFFu);
    };
    patch_rel32(7, kCalleeEa);
    patch_rel32(12, kThrowEa);
    patch_rel32(17, kCalleeEa);

    const EmitResult r = emit_bytes(code, frameless, caller, &index);
    require_no_manual(r, "noreturn dead fallthrough pending join");
    check(!has_spot(r, Reason::CallArgsMismatch),
          "noreturn dead fallthrough pending join: no call_args_mismatch");
    check(!has_spot(r, Reason::CallArgMissing),
          "noreturn dead fallthrough pending join: no call_arg_missing");
    check(r.definition.find("rt::manual_trap") == std::string::npos,
          "noreturn dead fallthrough pending join: no manual_trap");
    check(r.definition.find("guest_fn_00401100(ecx,") != std::string::npos,
          "noreturn dead fallthrough pending join: callee emitted with arg");
    remember("noreturn dead fallthrough pending join", r.definition);
}

// 33c) Variadic minimum-fixed-arity gate: a verified target keeps its full
// declared body signature (the trailing address-taken home slot stays a
// parameter), while a direct Caller-cleanup caller may supply only the fixed
// prefix; the missing trailing slot(s) are passed as zero. Exact arity, the
// existing surplus path, tail jmps, and every non-Caller / non-zero-ret-imm /
// join-tainted shape are covered.
void guard_varargs_min_fixed_arity() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const guest_ea kCalleeA = 0x00401100u;

    const auto make_callee = [](u32 slots, u32 min_fixed,
                                CleanupOwner cleanup, u16 ret_imm) {
        BodyAbiResolution abi = make_abi();
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        abi.varargs_min_fixed_slots = min_fixed;
        for (u32 k = 0; k < slots; ++k) {
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
            abi.stack_offsets.push_back(k * 4u);
        }
        return abi;
    };
    const auto emit_code = [&](const std::vector<u8>& code,
                               std::vector<EmitAbiEntry> entries) {
        std::sort(entries.begin(), entries.end(),
                  [](const EmitAbiEntry& a, const EmitAbiEntry& b) {
                      return a.ea < b.ea;
                  });
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        return emit_bytes(code, frameless, caller, &index);
    };
    const auto push_imm = [](std::vector<u8>& code, u8 value) {
        code.push_back(0x6A);
        code.push_back(value);
    };
    const auto call_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const auto jmp_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE9);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const auto expect_gated = [&](const EmitResult& r, guest_ea call_ea,
                                  const char* label) {
        check(r.definition.find("= guest_fn_") == std::string::npos &&
                  r.definition.find("return guest_fn_") == std::string::npos,
              std::string(label) + ": no live call");
        check(has_spot_at(r, call_ea, Reason::CallArgsMismatch),
              std::string(label) + ": call site has call_args_mismatch");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].site_ea == call_ea &&
                  r.incompatible[0].reason == Reason::CallArgsMismatch,
              std::string(label) + ": incompatible call_args_mismatch row");
    };

    // 1) pending == min_fixed < slots: the trailing home slot is zero-filled.
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        require_no_manual(r, "varargs min fixed: pending == min fixed");
        check(r.definition.find(
                  "eax = guest_fn_00401100(p0, 0x00000000u);") !=
                  std::string::npos,
              "varargs min fixed: trailing slot zero-filled");
        check(r.incompatible.empty(),
              "varargs min fixed: no incompatible row");
        remember("varargs min fixed: pending == min fixed", r.definition);
    }
    // 2) Exact arity packs the trailing variadic arg into va_args_0[1].
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        push_imm(code, 0x22);
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        require_no_manual(r, "varargs min fixed: exact arity");
        check(r.definition.find(
                  "alignas(16) std::uint32_t va_args_0[1] = { p0 };") !=
                  std::string::npos,
              "varargs min fixed: exact arity packs trailing arg");
        check(r.definition.find(
                  "eax = guest_fn_00401100(p1, rt::addr32(va_args_0));") !=
                  std::string::npos,
              "varargs min fixed: exact arity passes rt::addr32(va_args_0)");
        check(r.incompatible.empty(),
              "varargs min fixed: exact arity has no incompatible row");
    }
    // 2b) 3 variadic args (4 total pushes, min_fixed=1): packs all 3 in x86
    // stack order (first variadic pushed last -> index 0) and passes
    // rt::addr32(va_args_0).
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x33);  // extra_2 (pushed first, highest addr)
        push_imm(code, 0x22);  // extra_1
        push_imm(code, 0x11);  // extra_0 (pushed last of varargs, lowest addr)
        push_imm(code, 0x44);  // fixed arg0
        call_direct(code, kCalleeA);
        // add esp, 0x10 (caller cleanup)
        code.push_back(0x83);
        code.push_back(0xC4);
        code.push_back(0x10);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        require_no_manual(r, "varargs min fixed: 3 variadic args");
        check(r.definition.find(
                  "alignas(16) std::uint32_t va_args_0[3] = { p2, p1, p0 };") !=
                  std::string::npos,
              "varargs min fixed: 3 variadic args packed in x86 stack order");
        check(r.definition.find(
                  "eax = guest_fn_00401100(p3, rt::addr32(va_args_0));") !=
                  std::string::npos,
              "varargs min fixed: 3 variadic args passes rt::addr32(va_args_0)");
        check(r.incompatible.empty(),
              "varargs min fixed: 3 variadic args has no incompatible row");
    }
    // 2c) Callee side: lea eax, [ebp+0Ch] for arg<min_fixed> emits arg1
    // directly instead of rt::addr32(&arg1).
    {
        const BodyAbiFacts ebp_facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution var_callee =
            make_callee(2, 1, CleanupOwner::Caller, 0);
        // push ebp; mov ebp, esp; lea eax, [ebp+0x0C]; pop ebp; ret
        const std::vector<u8> code = {
            0x55, 0x89, 0xE5, 0x8D, 0x45, 0x0C, 0x5D, 0xC3,
        };
        const EmitResult r = emit_bytes(code, ebp_facts, var_callee, nullptr);
        require_no_manual(r, "varargs callee lea arg1");
        check(r.definition.find("eax = arg1;") != std::string::npos,
              "varargs callee lea emits arg1 directly");
        check(r.definition.find("rt::addr32(&arg1)") == std::string::npos,
              "varargs callee lea does not take address of arg1");
    }
    // 3) pending < min_fixed: still gated.
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg below min_fixed");
    }
    // 4) Tail jmp: same relaxed arity and zero-fill.
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        jmp_direct(code, kCalleeA);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        check(r.definition.find(
                  "return guest_fn_00401100(p0, 0x00000000u);") !=
                  std::string::npos,
              "varargs min fixed tail jmp: zero-filled tail call");
        check(r.incompatible.empty(),
              "varargs min fixed tail jmp: no incompatible row");
        remember("varargs min fixed tail jmp", r.definition);
    }
    // 5) Fail-closed shape negatives.
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Callee, 8);
        std::vector<u8> code;
        push_imm(code, 0x11);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg callee cleanup");
    }
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 4);
        std::vector<u8> code;
        push_imm(code, 0x11);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg nonzero ret_imm");
    }
    {
        BodyAbiResolution callee = make_callee(2, 2, CleanupOwner::Caller, 0);
        std::vector<u8> code;
        push_imm(code, 0x11);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg min_fixed == slots");
    }
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        callee.st0 = true;
        callee.st0_inputs = 1;
        std::vector<u8> code;
        push_imm(code, 0x11);
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg st0");
    }
    // 6) Join-tainted pending: the two predecessors disagree on pending_out,
    // so the join block is pending-lost. Its fresh push reaches min_fixed but
    // the truncated stack must stay gated instead of being zero-filled.
    {
        BodyAbiResolution callee = make_callee(2, 1, CleanupOwner::Caller, 0);
        std::vector<u8> code = bytes_of(
            {0x85, 0xC0, 0x74, 0x0A,             // test eax,eax; jz +0x0A
             0x68, 0x11, 0x00, 0x00, 0x00,       // push 0x11
             0xE9, 0x0A, 0x00, 0x00, 0x00,       // jmp join
             0x68, 0x22, 0x00, 0x00, 0x00,       // push 0x22
             0x68, 0x33, 0x00, 0x00, 0x00,       // push 0x33
             0x68, 0x44, 0x00, 0x00, 0x00});     // join: push 0x44
        const guest_ea call_ea =
            kEntry + static_cast<guest_ea>(code.size());
        call_direct(code, kCalleeA);
        code.push_back(0xC3);
        const EmitResult r =
            emit_code(code, {EmitAbiEntry{kCalleeA, &callee, false}});
        expect_gated(r, call_ea, "varargs min fixed neg join-tainted pending");
        check(r.incompatible.size() == 1 &&
                  r.incompatible[0].detail.find("pending stack args 1") !=
                      std::string::npos,
              "varargs min fixed neg join-tainted pending: detail names 1 arg");
    }
}

// Integer MMX instructions (18 forms plus EMMS) lower onto plain std::uint64_t
// mm0..mm7 locals.  The helpers implement portable packed-lane arithmetic;
// SSE encodings that share the mnemonic stay fail-closed as FpOrVector.
void guard_mmx_ops() {
    namespace rt = age::generated::rt;

    // Direct helper values (header-only, portable uint64_t arithmetic).
    check(rt::mmx_sext16(0x8000u) == -32768 && rt::mmx_sext16(0x7fffu) == 32767,
          "mmx sext16 boundaries");
    check(rt::mmx_pandn(0x00FF00FF00FF00FFull, 0xFFFF0000FFFF0000ull) ==
              0xFF000000FF000000ull,
          "mmx pandn (~a) & b");
    check(rt::mmx_pand(0xF0F0F0F0F0F0F0F0ull, 0x0FF00FF00FF00FF0ull) ==
              0x00F000F000F000F0ull,
          "mmx pand");
    check(rt::mmx_por(0xF0F0000000000000ull, 0x0000FFFF00000000ull) ==
              0xF0F0FFFF00000000ull,
          "mmx por");
    check(rt::mmx_pxor(0xFFFF0000FFFF0000ull, 0x0F0F0F0F0F0F0F0Full) ==
              0xF0F00F0FF0F00F0Full,
          "mmx pxor");
    check(rt::mmx_paddw(0x80007FFF0001FFFFull, 0x80010001FFFF0001ull) ==
              0x0001800000000000ull,
          "mmx paddw wraps each 16-bit lane independently");
    check(rt::mmx_psubw(0xFFFF800000050000ull, 0xFFFF000100070001ull) ==
              0x00007FFFFFFEFFFFull,
          "mmx psubw borrows per 16-bit lane");
    check(rt::mmx_pmullw(0x00028000FFFF0100ull, 0x8000000200020100ull) ==
              0x00000000FFFE0000ull,
          "mmx pmullw truncates each lane product to 16 bits");
    check(rt::mmx_paddusw(0x00010000FFF0FFFFull, 0x0001FFFF00200001ull) ==
              0x0002FFFFFFFFFFFFull,
          "mmx paddusw saturates unsigned lanes at 0xFFFF");
    check(rt::mmx_psubsw(0x000080007FFF8000ull, 0x80007FFFFFFF0001ull) ==
              0x7FFF80007FFF8000ull,
          "mmx psubsw saturates signed lanes to [-32768, 32767]");
    check(rt::mmx_psllw(0x123456789ABCDEF0ull, 4) ==
              0x23406780ABC0EF00ull &&
              rt::mmx_psllw(0x123456789ABCDEF0ull, 0) ==
                  0x123456789ABCDEF0ull &&
              rt::mmx_psllw(0x123456789ABCDEF0ull, 16) == 0 &&
              rt::mmx_psllw(0x123456789ABCDEF0ull, 64) == 0,
          "mmx psllw count 0 / 4 / >=16");
    check(rt::mmx_psrlw(0x123456789ABCDEF0ull, 4) ==
              0x0123056709AB0DEFull &&
              rt::mmx_psrlw(0x123456789ABCDEF0ull, 0) ==
                  0x123456789ABCDEF0ull &&
              rt::mmx_psrlw(0x123456789ABCDEF0ull, 16) == 0,
          "mmx psrlw count 0 / 4 / >=16");
    check(rt::mmx_psraw(0x80007FFFFFFF0001ull, 4) ==
              0xF80007FFFFFF0000ull &&
              rt::mmx_psraw(0x80007FFFFFFF0001ull, 0) ==
                  0x80007FFFFFFF0001ull &&
              rt::mmx_psraw(0x80007FFFFFFF0001ull, 16) ==
                  0xFFFF0000FFFF0000ull &&
              rt::mmx_psraw(0x80007FFFFFFF0001ull, 99) ==
                  0xFFFF0000FFFF0000ull,
          "mmx psraw arithmetic sign fill at count 0 / 4 / >=16");
    check(rt::mmx_psrlq(0x8000000000000001ull, 0) ==
                  0x8000000000000001ull &&
              rt::mmx_psrlq(0x8000000000000001ull, 32) ==
                  0x0000000080000000ull &&
              rt::mmx_psrlq(0x8000000000000001ull, 63) == 1 &&
              rt::mmx_psrlq(0x8000000000000001ull, 64) == 0 &&
              rt::mmx_psrlq(0x8000000000000001ull, 65) == 0,
          "mmx psrlq is one 64-bit logical shift");
    check(rt::mmx_punpcklbw(0x1122334455667788ull, 0x99AABBCCDDEEFF00ull) ==
              0xDD55EE66FF770088ull,
          "mmx punpcklbw interleaves low bytes a0,b0,...");
    check(rt::mmx_packuswb(0x7FFFFFFF01000001ull, 0x00FF800000100000ull) ==
              0xFF001000FF00FF01ull,
          "mmx packuswb saturates four signed words to bytes");
    check(rt::mmx_pcmpeqw(0x0001000200010003ull, 0x0001000000010004ull) ==
              0xFFFF0000FFFF0000ull,
          "mmx pcmpeqw lane equality");

    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    const auto lower_ok = [&](const std::string& label,
                              std::initializer_list<unsigned> opcode,
                              const std::string& shape) {
        std::vector<u8> bytes = bytes_of(opcode);
        bytes.push_back(0xC3);
        const EmitResult r = emit_bytes(bytes, frameless, abi);
        require_no_manual(r, label);
        check(has(r, shape), label + " shape", shape.c_str());
        remember(label, r.definition);
        return r;
    };

    {
        const EmitResult r = lower_ok("mmx movq mm,mm", {0x0F, 0x6F, 0xC1},
                                      "mm0 = mm1;");
        check(has(r, "std::uint64_t mm0 = 0;") &&
                  has(r, "std::uint64_t mm1 = 0;"),
              "mmx movq: referenced mm0/mm1 declared");
    }
    {
        const EmitResult r = lower_ok(
            "mmx movd mm,r32", {0x0F, 0x6E, 0xC0},
            "mm0 = static_cast<std::uint64_t>(eax);");
        check(!has(r, "mm0 = eax;"), "mmx movd mm,r32: zero-extends to 64 bits");
    }
    lower_ok("mmx pand", {0x0F, 0xDB, 0xC1},
             "mm0 = rt::mmx_pand(mm0, mm1);");
    lower_ok("mmx por", {0x0F, 0xEB, 0xC1},
             "mm0 = rt::mmx_por(mm0, mm1);");
    lower_ok("mmx pxor", {0x0F, 0xEF, 0xC1},
             "mm0 = rt::mmx_pxor(mm0, mm1);");
    lower_ok("mmx pandn", {0x0F, 0xDF, 0xC1},
             "mm0 = rt::mmx_pandn(mm0, mm1);");
    lower_ok("mmx paddw", {0x0F, 0xFD, 0xC1},
             "mm0 = rt::mmx_paddw(mm0, mm1);");
    lower_ok("mmx psubw", {0x0F, 0xF9, 0xC1},
             "mm0 = rt::mmx_psubw(mm0, mm1);");
    lower_ok("mmx paddusw", {0x0F, 0xDD, 0xC1},
             "mm0 = rt::mmx_paddusw(mm0, mm1);");
    lower_ok("mmx psubsw", {0x0F, 0xE9, 0xC1},
             "mm0 = rt::mmx_psubsw(mm0, mm1);");
    lower_ok("mmx pmullw", {0x0F, 0xD5, 0xC1},
             "mm0 = rt::mmx_pmullw(mm0, mm1);");
    lower_ok("mmx psllw", {0x0F, 0xF1, 0xC1},
             "mm0 = rt::mmx_psllw(mm0, mm1);");
    lower_ok("mmx psrlw", {0x0F, 0xD1, 0xC1},
             "mm0 = rt::mmx_psrlw(mm0, mm1);");
    lower_ok("mmx psraw", {0x0F, 0xE1, 0xC1},
             "mm0 = rt::mmx_psraw(mm0, mm1);");
    lower_ok("mmx psrlq", {0x0F, 0xD3, 0xC1},
             "mm0 = rt::mmx_psrlq(mm0, mm1);");
    lower_ok("mmx punpcklbw", {0x0F, 0x60, 0xC1},
             "mm0 = rt::mmx_punpcklbw(mm0, mm1);");
    lower_ok("mmx packuswb", {0x0F, 0x67, 0xC1},
             "mm0 = rt::mmx_packuswb(mm0, mm1);");
    lower_ok("mmx pcmpeqw", {0x0F, 0x75, 0xC1},
             "mm0 = rt::mmx_pcmpeqw(mm0, mm1);");
    {
        const EmitResult r =
            emit_bytes(bytes_of({0x0F, 0x77, 0xC3}), frameless, abi);
        require_no_manual(r, "mmx emms");
        check(!has(r, "std::uint64_t mm"), "mmx emms: no mm locals declared");
        check(!has(r, "rt::mmx_"), "mmx emms: no helper call");
        remember("mmx emms", r.definition);
    }

    // movq load/store use two 32-bit accesses, low dword first (little endian).
    {
        const EmitResult r = lower_ok(
            "mmx movq load m64", {0x0F, 0x6F, 0x00},
            "mm0 = (static_cast<std::uint64_t>(rt::rd32(eax)) | "
            "(static_cast<std::uint64_t>(rt::rd32((eax) + 4u)) << 32));");
        check(has(r, "rt::rd32(eax)") && has(r, "rt::rd32((eax) + 4u)"),
              "mmx movq load m64: low dword then high dword");
    }
    {
        const EmitResult r = lower_ok(
            "mmx movq store m64", {0x0F, 0x7F, 0x00},
            "rt::wr32(eax, static_cast<std::uint32_t>(mm0));");
        check(has(r, "rt::wr32((eax) + 4u, static_cast<std::uint32_t>"
                     "((mm0) >> 32));"),
              "mmx movq store m64: high dword written at address + 4");
    }
    lower_ok("mmx movd mm,m32", {0x0F, 0x6E, 0x00},
             "mm0 = static_cast<std::uint64_t>(rt::rd32(eax));");
    lower_ok("mmx movd r32,mm", {0x0F, 0x7E, 0xC0},
             "eax = static_cast<std::uint32_t>(mm0);");
    lower_ok("mmx movd m32,mm", {0x0F, 0x7E, 0x00},
             "rt::wr32(eax, static_cast<std::uint32_t>(mm0));");
    {
        const EmitResult r = lower_ok(
            "mmx fs movq load", {0x64, 0x0F, 0x6F, 0x00},
            "mm0 = (static_cast<std::uint64_t>(rt::fs_read32(eax)) | "
            "(static_cast<std::uint64_t>(rt::fs_read32((eax) + 4u)) << 32));");
        check(has(r, "rt::fs_read32((eax) + 4u)"),
              "mmx fs movq load: high dword read through the segment helper");
    }
    {
        const EmitResult r = lower_ok(
            "mmx fs movq store", {0x64, 0x0F, 0x7F, 0x00},
            "rt::fs_write32(eax, static_cast<std::uint32_t>(mm0));");
        check(has(r, "rt::fs_write32((eax) + 4u, static_cast<std::uint32_t>"
                     "((mm0) >> 32));"),
              "mmx fs movq store: high dword written to offset + 4");
    }
    lower_ok("mmx psllw imm8", {0x0F, 0x71, 0xF0, 0x03},
             "mm0 = rt::mmx_psllw(mm0, 0x0000000000000003ull);");
    lower_ok("mmx paddw m64", {0x0F, 0xFD, 0x00},
             "mm0 = rt::mmx_paddw(mm0, (static_cast<std::uint64_t>("
             "rt::rd32(eax)) | (static_cast<std::uint64_t>("
             "rt::rd32((eax) + 4u)) << 32)));");

    // Only the mm registers actually referenced are declared.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x0F, 0xFD, 0xDD, 0xC3}), frameless, abi);  // paddw mm3,mm5
        require_no_manual(r, "mmx referenced registers only");
        check(has(r, "std::uint64_t mm3 = 0;") &&
                  has(r, "std::uint64_t mm5 = 0;"),
              "mmx referenced registers only: mm3/mm5 declared");
        check(!has(r, "std::uint64_t mm0 = 0;") &&
                  !has(r, "std::uint64_t mm4 = 0;"),
              "mmx referenced registers only: unused mm0/mm4 absent");
        check(has(r, "mm3 = rt::mmx_paddw(mm3, mm5);"),
              "mmx referenced registers only: helper uses the right lanes");
        remember("mmx referenced registers only", r.definition);
    }

    // Flag purity: MOVQ/PADDW/EMMS do not write EFLAGS, so cmp's ZF still
    // feeds the following jz.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x01, 0x0F, 0x6F, 0xC1, 0x0F, 0xFD, 0xC1,
                      0x0F, 0x77, 0x74, 0x00, 0xC3}),
            frameless, abi);
        require_no_manual(r, "mmx flag purity");
        check(has(r, "std::uint32_t t0 = (eax - 0x00000001u);"),
              "mmx flag purity: cmp result temp");
        check(has(r, "if (t0 == 0x00000000u) {"),
              "mmx flag purity: jz condition comes from cmp");
        check(has(r, "mm0 = rt::mmx_paddw(mm0, mm1);") &&
                  has(r, "std::uint64_t mm0 = 0;"),
              "mmx flag purity: mmx instructions lower between cmp and jz");
        remember("mmx flag purity", r.definition);
    }

    // 64-bit [ebp-d] accesses: promoted local, frame_buf image, and frame_base
    // fallback paths.
    {
        const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
        const BodyAbiResolution frame_abi = make_abi();
        {
            const EmitResult r = emit_bytes(
                bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x0F, 0x6F,
                          0x45, 0xF8, 0xC9, 0xC3}),
                standard, frame_abi);
            require_no_manual(r, "mmx movq promoted local");
            check(has(r, "std::uint64_t local_08 = 0;") &&
                      has(r, "mm0 = local_08;"),
                  "mmx movq promoted local: 64-bit slot promoted");
            remember("mmx movq promoted local", r.definition);
        }
        {
            const EmitResult r = emit_bytes(
                bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x20, 0x8D, 0x45,
                          0xE0, 0x0F, 0x6F, 0x4D, 0xF8, 0x0F, 0x7F, 0x45,
                          0xF8, 0xC9, 0xC3}),
                standard, frame_abi);
            require_no_manual(r, "mmx movq frame buffer");
            check(has(r, "rt::frame_rd64(frame_buf, 0x18)") &&
                      has(r, "mm1 = rt::frame_rd64(frame_buf, 0x18);"),
                  "mmx movq frame buffer: frame_rd64 at D-8");
            check(has(r, "rt::frame_wr64(frame_buf, 0x18, "
                         "static_cast<std::uint64_t>(mm0));"),
                  "mmx movq frame buffer: frame_wr64 at D-8");
            remember("mmx movq frame buffer", r.definition);
        }
        {
            const EmitResult r = emit_bytes(
                bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x89, 0xE8,
                          0x0F, 0x6F, 0x45, 0xF8, 0xC9, 0xC3}),
                standard, frame_abi);
            require_no_manual(r, "mmx movq frame_base fallback");
            check(has(r, "rt::rd32(rt::addr32(frame_buf + 0x10) + 0xfffffff8u)") &&
                      has(r, "rt::rd32((rt::addr32(frame_buf + 0x10) + 0xfffffff8u) + 4u)"),
                  "mmx movq frame_base fallback: two 32-bit frame reads");
            remember("mmx movq frame_base fallback", r.definition);
        }
    }

    // SSE that shares an MMX mnemonic must stay on the fail-closed path.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x0F, 0xDB, 0xC1, 0xC3}), frameless, abi);
        check(has_spot_at(r, kEntry, Reason::FpOrVector),
              "mmx negative: SSE pand xmm0,xmm1 stays FpOrVector");
        check(!has(r, "rt::mmx_pand") && !has(r, "std::uint64_t mm"),
              "mmx negative: SSE pand is not lowered as MMX");
        remember("mmx sse pand negative", r.definition);
    }
}

// 36a) Cyclic SCC equal-arity pending stack merge: a loop join inside an SCC
// gets Phi slots when both predecessor arms provide the same 32-bit arity.
void guard_cyclic_pending_merge() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    BodyAbiResolution callee = make_abi();
    callee.cleanup = CleanupOwner::Callee;
    callee.ret_imm_bytes = 4;
    callee.ret_imm_unique = true;
    BodyStackArg a0;
    a0.stack_off = 0;
    a0.width_bits = 32;
    callee.stack_offsets = {0};
    callee.stack_params = {a0};
    std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{0x00401100u, &callee, false},
    };
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());
    const EmitResult r = emit_bytes(
        bytes_of({0x6A, 0x01, 0x85, 0xC0, 0x74, 0x04, 0x6A, 0x02, 0xEB, 0x04,
                  0x6A, 0x03, 0xEB, 0x00, 0xE8, 0xED, 0x00, 0x00, 0x00, 0x83,
                  0xC4, 0x04, 0x49, 0x75, 0xE7, 0xC3}),
        frameless, caller, &index);
    require_no_manual(r, "cyclic pending merge");
    check(r.definition.find("std::uint32_t pj_0040100E_0 = 0;") !=
              std::string::npos &&
              r.definition.find("std::uint32_t pj_0040100E_1 = 0;") !=
                  std::string::npos,
          "cyclic pending merge: both Phi slots declared");
    check(r.definition.find("pj_0040100E_1 = p") != std::string::npos ||
              r.definition.find("pj_0040100E_1 = pj_") != std::string::npos,
          "cyclic pending merge: Phi slot assigned on the edges");
    check(r.definition.find("guest_fn_00401100(pj_0040100E_1)") !=
              std::string::npos,
          "cyclic pending merge: call consumes the Phi slot");
    remember("cyclic pending merge", r.definition);
}

// 36b) Outer ABI entry registers are defined indirect-call arguments.
void guard_indirect_entry_arguments() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    abi.edx = true;
    const EmitResult r = emit_bytes(
        bytes_of({0xB8, 0x00, 0x11, 0x40, 0x00, 0xFF, 0xD0, 0xC3}), frameless,
        abi);
    require_no_manual(r, "indirect entry ABI arguments");
    check(r.definition.find("/*ecx*/") != std::string::npos &&
              r.definition.find("/*edx*/") != std::string::npos,
          "indirect entry ABI arguments: ecx and edx are call arguments");
    check(r.indirect.size() == 1 && r.indirect[0].ecx && r.indirect[0].edx &&
              r.indirect[0].status == IndirectStatus::AutoInferred,
          "indirect entry ABI arguments: record reports the arguments");
    remember("indirect entry ABI arguments", r.definition);
}

// 36c) Cross-block / branch-target flag merge: both predecessor exits define
// ZF from different producers; each edge writes the bool Phi variable.
void guard_flag_phi_branch_target() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const EmitResult r = emit_bytes(
        bytes_of({0x25, 0x1F, 0x00, 0x00, 0x80, 0x79, 0x07, 0xFF, 0xC8, 0x83,
                  0xC8, 0xE0, 0xFF, 0xC0, 0x75, 0x00, 0xC3}),
        frameless, abi);
    require_no_manual(r, "flag phi branch target");
    check(r.definition.find("bool fj_0040100E_1 = false;") !=
              std::string::npos,
          "flag phi branch target: bool Phi variable declared");
    std::size_t uses = 0;
    std::size_t pos = 0;
    const std::string needle = "fj_0040100E_1";
    while ((pos = r.definition.find(needle, pos)) != std::string::npos) {
        ++uses;
        pos += needle.size();
    }
    check(uses >= 3,
          "flag phi branch target: declaration plus both predecessor edges");
    remember("flag phi branch target", r.definition);
}

// 36d) Non-entry callee-saved save push whose two exit paths restore it:
// the dominating restore pops are paired with the save push.
void guard_dominating_save_pops() {
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const EmitResult r = emit_bytes(
        bytes_of({0x55, 0x89, 0xE5, 0x83, 0xEC, 0x10, 0x85, 0xC0, 0x74, 0x1E,
                  0x90, 0xFF, 0x15, 0x78, 0x56, 0x34, 0x12, 0x53, 0x85, 0xC0,
                  0x74, 0x14, 0x89, 0xC3, 0x89, 0x45, 0xFC, 0x53, 0xFF, 0x15,
                  0x78, 0x56, 0x34, 0x12, 0x83, 0xC4, 0x04, 0x5B, 0xC9, 0xC3,
                  0xC9, 0xC3, 0x5B, 0xC9, 0xC3}),
        standard, abi);
    require_no_manual(r, "dominating save pops");
    std::size_t restores = 0;
    std::size_t pos = 0;
    const std::string needle = "ebx = 0;";
    while ((pos = r.definition.find(needle, pos)) != std::string::npos) {
        ++restores;
        pos += needle.size();
    }
    check(restores >= 2,
          "dominating save pops: both exit restores materialized");
    remember("dominating save pops", r.definition);
}

// 37) pending_lost is narrowed to the argument window of a fixed-arity target:
// a cyclic loop-header join taints the pending stack, but three pushes made in
// the call's own block form an intact top-3 window for a 3-slot stdcall
// (the `_malloc` / HeapAlloc shape, 0x004EA55E). A window that reaches the
// tainted prefix, a shorter push run, and cdecl varargs all stay fail-closed.
void guard_pending_lost_reliable_suffix() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto record_at = [](const EmitResult& result, guest_ea ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : result.indirect) {
            if (rec.call_ea == ea) return &rec;
        }
        return nullptr;
    };
    const auto has = [](const EmitResult& result, const char* text) {
        return result.definition.find(text) != std::string::npos;
    };
    const guest_ea kSlot = 0x005000B0u;

    // Loop header at kEntry+19: entry-side pending arities (1) differ from the
    // backedge (0, the call consumed its pushes) => join conflict => taint.
    // In the tainted header block three fresh pushes precede the call.
    const std::vector<u8> positive = bytes_of(
        {0x85, 0xC0, 0x74, 0x0A, 0x68, 0x01, 0x00, 0x00, 0x00, 0xE9, 0x05, 0x00,
         0x00, 0x00, 0x68, 0x02, 0x00, 0x00, 0x00, 0x68, 0x03, 0x00, 0x00, 0x00,
         0x68, 0x04, 0x00, 0x00, 0x00, 0x68, 0x05, 0x00, 0x00, 0x00, 0xFF, 0x15,
         0xB0, 0x00, 0x50, 0x00, 0x75, 0xE9, 0xC3});

    {
        GuardTargets t;
        t.imports.push_back(make_contract(kSlot, "KERNEL32.dll", "FnAlloc",
                                          ImportContractState::Usable, 3));
        auto target = t.target();
        const guest_ea call_ea = kEntry + 34;
        const EmitResult r = emit_bytes(positive, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, call_ea);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::AutoInferred &&
                  rec->target_resolution == TargetResolution::Import &&
                  rec->stack_args == 3 &&
                  rec->note.find("pending lost after join") ==
                      std::string::npos,
              "pending lost reliable suffix: 3 fresh pushes satisfy 3 slots");
        check(find_spot(r, call_ea, Reason::IndirectTargetArgsMismatch) ==
                  nullptr &&
                  !has_spot_at(r, call_ea, Reason::IndirectTargetArgsMismatch),
              "pending lost reliable suffix: no IndirectTargetArgsMismatch");
        check(has(r, "(p2, p1, p0);"),
              "pending lost reliable suffix: call passes all three arguments");
        remember("pending lost reliable suffix: positive", r.definition);
    }

    // Same tainted loop, but the target declares 4 slots while only 3 pushes
    // sit in the reliable suffix (pending=3): still fail-closed.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(kSlot, "KERNEL32.dll", "FnAlloc4",
                                          ImportContractState::Usable, 4));
        auto target = t.target();
        const guest_ea call_ea = kEntry + 34;
        const EmitResult r = emit_bytes(positive, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, call_ea);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualUnsupported &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  rec->note.find("pending lost after join") !=
                      std::string::npos,
              "pending lost reliable suffix: 4 slots > 3 reliable stays lost");
        check(has_spot_at(r, call_ea, Reason::IndirectTargetArgsMismatch),
              "pending lost reliable suffix: 4-slot site is manual");
    }

    // Tainted predecessor with 1 surviving stack slot, then a successor block
    // pushes 3 more and calls a 4-slot stdcall. The top-4 window includes the
    // inherited tainted slot (pending=4, reliable=3) => still lost.
    {
        GuardTargets t;
        t.imports.push_back(make_contract(kSlot, "KERNEL32.dll", "FnAlloc4",
                                          ImportContractState::Usable, 4));
        auto target = t.target();
        const std::vector<u8> inherited = bytes_of(
            {0x85, 0xC0, 0x74, 0x0A, 0x68, 0x01, 0x00, 0x00, 0x00, 0xE9, 0x05,
             0x00, 0x00, 0x00, 0x68, 0x02, 0x00, 0x00, 0x00, 0x68, 0x03, 0x00,
             0x00, 0x00, 0xE9, 0x00, 0x00, 0x00, 0x00, 0x68, 0x04, 0x00, 0x00,
             0x00, 0x68, 0x05, 0x00, 0x00, 0x00, 0x68, 0x06, 0x00, 0x00, 0x00,
             0xFF, 0x15, 0xB0, 0x00, 0x50, 0x00, 0x75, 0xDF, 0xC3});
        const guest_ea call_ea = kEntry + 44;
        const EmitResult r = emit_bytes(inherited, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, call_ea);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualUnsupported &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  rec->note.find("pending lost after join") !=
                      std::string::npos,
              "pending lost reliable suffix: window into tainted slot stays "
              "lost");
        check(has_spot_at(r, call_ea, Reason::IndirectTargetArgsMismatch),
              "pending lost reliable suffix: tainted-window site is manual");
    }

    // cdecl varargs consumes every pending slot: the same 3-push loop header
    // must keep the join-taint veto even when the fixed prefix is satisfied.
    {
        EmitImportContract contract =
            make_contract(kSlot, "KERNEL32.dll", "FnVar",
                          ImportContractState::VarArgs, 0);
        contract.is_cdecl_varargs = true;
        contract.stack_slots = 1;
        GuardTargets t;
        t.imports.push_back(contract);
        auto target = t.target();
        const guest_ea call_ea = kEntry + 34;
        const EmitResult r = emit_bytes(positive, frameless, caller, nullptr,
                                        false, true, {}, {}, &target);
        const IndirectCallRecord* rec = record_at(r, call_ea);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualUnsupported &&
                  rec->reason == Reason::IndirectTargetArgsMismatch &&
                  rec->note.find("pending lost after join") !=
                      std::string::npos,
              "pending lost reliable suffix: cdecl varargs stays fail-closed");
        check(has_spot_at(r, call_ea, Reason::IndirectTargetArgsMismatch),
              "pending lost reliable suffix: varargs site is manual");
    }
}

// 37a) Explicit indirect overrides clear incoming pending_lost taint so a
// downstream cross-block pending_merge_join_ indirect call can still merge its
// fresh predecessor pushes (mirrors sub_49E390 L_0049E50B/L_0049E608 -> L_0049E662).
void guard_override_clears_pending_lost_for_join() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    std::vector<u8> code;
    std::vector<std::pair<std::size_t, std::string>> fixups;
    std::vector<std::pair<std::string, std::size_t>> labels;
    const auto emit = [&](std::initializer_list<unsigned> values) {
        for (const unsigned v : values) code.push_back(static_cast<u8>(v));
    };
    const auto mark = [&](const std::string& name) {
        labels.emplace_back(name, code.size());
        return kEntry + static_cast<guest_ea>(code.size());
    };
    const auto target_of = [&](const std::string& name) {
        for (const auto& item : labels) {
            if (item.first == name) return kEntry + static_cast<guest_ea>(item.second);
        }
        return kEntry;
    };
    const auto jmp_rel32 = [&](const std::string& name) {
        emit({0xE9});
        fixups.emplace_back(code.size(), name);
        emit({0, 0, 0, 0});
    };
    const auto jz_rel32 = [&](const std::string& name) {
        emit({0x0F, 0x84});
        fixups.emplace_back(code.size(), name);
        emit({0, 0, 0, 0});
    };

    // Upstream conflict join into a self-loop header H so H is pending_lost.
    emit({0x85, 0xC0});  // test eax, eax
    jz_rel32("B1");
    mark("A0");
    emit({0x6A, 0x01});  // push 1
    jmp_rel32("H");
    mark("B1");
    emit({0x6A, 0x02});  // push 2
    emit({0x6A, 0x03});  // push 3
    jmp_rel32("H");
    mark("H");
    emit({0x85, 0xDB});  // test ebx, ebx
    jz_rel32("H_exit");
    jmp_rel32("H");
    mark("H_exit");
    emit({0x85, 0xC9});  // test ecx, ecx
    jz_rel32("P2");

    // Both predecessors of J enter tainted from H, clear taint via an
    // explicit indirect override, then push 2 fresh words before jumping to J.
    mark("P1");
    const guest_ea p1_call_ea = kEntry + static_cast<guest_ea>(code.size());
    emit({0xFF, 0x10});  // call [eax]
    emit({0x6A, 0x11});  // push 0x11
    emit({0x6A, 0x22});  // push 0x22
    jmp_rel32("J");

    mark("P2");
    const guest_ea p2_call_ea = kEntry + static_cast<guest_ea>(code.size());
    emit({0xFF, 0x10});  // call [eax]
    emit({0x6A, 0x33});  // push 0x33
    emit({0x6A, 0x44});  // push 0x44
    jmp_rel32("J");

    mark("J");
    emit({0x6A, 0x55});  // push 0x55
    const guest_ea j_call_ea = kEntry + static_cast<guest_ea>(code.size());
    emit({0xFF, 0x12});  // call [edx]
    emit({0xC3});        // ret

    for (const auto& fix : fixups) {
        const guest_ea target = target_of(fix.second);
        const guest_ea next = kEntry + static_cast<guest_ea>(fix.first) + 4;
        const u32 rel = static_cast<u32>(target - next);
        code[fix.first] = static_cast<u8>(rel & 0xFFu);
        code[fix.first + 1] = static_cast<u8>((rel >> 8) & 0xFFu);
        code[fix.first + 2] = static_cast<u8>((rel >> 16) & 0xFFu);
        code[fix.first + 3] = static_cast<u8>((rel >> 24) & 0xFFu);
    }

    auto make_ov = [](guest_ea ea, u8 stack_args) {
        IndirectOverride ov;
        ov.call_ea = ea;
        ov.stack_args = stack_args;
        return ov;
    };
    const std::vector<IndirectOverride> overrides = {
        make_ov(p1_call_ea, 0),
        make_ov(p2_call_ea, 0),
        make_ov(j_call_ea, 3),
    };
    const EmitResult r = emit_bytes(
        code, frameless, caller, nullptr, false, true,
        std::span<const IndirectOverride>(overrides.data(), overrides.size()));
    check(r.override_errors.empty(),
          "override clears pending_lost for join: no override errors");
    check(r.definition.find("pj_") != std::string::npos,
          "override clears pending_lost for join: emits Phi slots at J");
    check(!has_spot_at(r, p1_call_ea, Reason::IndirectSignatureAmbiguous) &&
              !has_spot_at(r, p2_call_ea, Reason::IndirectSignatureAmbiguous) &&
              !has_spot_at(r, j_call_ea, Reason::IndirectSignatureAmbiguous),
          "override clears pending_lost for join: no ambiguous indirect spots");
    check(!has_spot_at(r, p1_call_ea + 2, Reason::PushCrossBlock) &&
              !has_spot_at(r, p2_call_ea + 2, Reason::PushCrossBlock),
          "override clears pending_lost for join: no push_cross_block spots");
    remember("override clears pending_lost for join", r.definition);
}

// Frameless entry-ESP stack arguments: [esp+disp] normalizes to a declared
// entry slot by per-program-point D = ESP - entry ESP, and lower emits argN
// reads/writes. rel<4 windows, LEA, unknown-cleanup calls and join conflicts
// stay fail-closed.
void guard_frameless_esp_entry_args() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    {
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x44, 0x24, 0x04, 0x8B, 0x4C, 0x24, 0x08, 0xC3}),
            facts, abi);
        require_no_manual(r, "frameless esp entry reads");
        check(r.definition.find("eax = arg0;") != std::string::npos,
              "frameless esp entry reads: [esp+4] reads arg0");
        check(r.definition.find("ecx = arg1;") != std::string::npos,
              "frameless esp entry reads: [esp+8] reads arg1");
    }
    {
        // mov eax,[esp+4]; push ebx; mov ecx,[esp+8]; mov edx,[esp+0xc];
        // pop ebx; ret. After the save push the same literal [esp+8] is arg0
        // and [esp+0xc] is arg1.
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x44, 0x24, 0x04, 0x53, 0x8B, 0x4C, 0x24, 0x08,
                      0x8B, 0x54, 0x24, 0x0C, 0x5B, 0xC3}),
            facts, abi);
        require_no_manual(r, "frameless esp push depth");
        check(definition_signature_line(r.definition) ==
                  "std::uint32_t guest_fn_00401000(std::uint32_t arg0, "
                  "std::uint32_t arg1)",
              "frameless esp push depth: signature keeps only arg0, arg1");
        check(r.definition.find("eax = arg0;") != std::string::npos &&
                  r.definition.find("ecx = arg0;") != std::string::npos &&
                  r.definition.find("edx = arg1;") != std::string::npos,
              "frameless esp push depth: literal disp maps by program point");
        check(r.definition.find("arg2") == std::string::npos,
              "frameless esp push depth: no undeclared arg2");
    }
    {
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0x6C, 0x24, 0x04, 0x01, 0xC3}), facts, abi);
        require_no_manual(r, "frameless esp entry write");
        check(r.definition.find("arg0 = (arg0 - 0x00000001u);") !=
                  std::string::npos,
              "frameless esp entry write: sub [esp+4],1 writes arg0");
    }
    {
        // sub esp,8; mov [esp],eax; ret -> rel = -8 is a local window.
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xEC, 0x08, 0x89, 0x04, 0x24, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 3, Reason::EspRelative),
              "frameless esp local window: [esp] stays esp_relative");
        check(r.status != EmitStatus::EmittedAuto,
              "frameless esp local window: not auto");
    }
    {
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r =
            emit_bytes(bytes_of({0x8D, 0x44, 0x24, 0x04, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry, Reason::ArgAddressTaken),
              "frameless esp lea: lea [esp+4] stays arg_address_taken");
        check(r.definition.find("&arg0") == std::string::npos,
              "frameless esp lea: no host &arg0 address is materialized");
    }
    {
        // test eax,eax; jz join; sub esp,4; join: mov eax,[esp+8]; ret.
        // [esp+8] is arg0 on one path (D=-4) and arg1 on the other (D=0).
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x03, 0x83, 0xEC, 0x04, 0x8B, 0x44,
                      0x24, 0x08, 0xC3}),
            facts, abi);
        check(has_spot_at(r, kEntry + 7, Reason::EspRelative),
              "frameless esp join: differing depths stay esp_relative");
        check(r.definition.find("eax = arg") == std::string::npos,
              "frameless esp join: no guessed argN at the join");
    }
    {
        // A loop back edge with the same D keeps the header depth known:
        // L: test eax,eax; jz done; mov eax,[esp+4]; test eax,eax; jnz L; ret
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x85, 0xC0, 0x74, 0x08, 0x8B, 0x44, 0x24, 0x04, 0x85,
                      0xC0, 0x75, 0xF4, 0xC3}),
            facts, abi);
        require_no_manual(r, "frameless esp balanced loop");
        check(r.definition.find("eax = arg0;") != std::string::npos,
              "frameless esp balanced loop: loop-body read is arg0");
    }
    {
        // A collapsed multi-range owner with an out-of-line chunk below its
        // entry EA: execution must enter at the entry label, not at the
        // lower-address chunk emitted first.
        std::vector<u8> bytes(0x15, 0xCC);
        bytes[0] = 0x8B;  // chunk @0x401000: mov eax,[esp+4]
        bytes[1] = 0x44;
        bytes[2] = 0x24;
        bytes[3] = 0x04;
        bytes[4] = 0xC3;
        bytes[0x10] = 0xE9;  // entry @0x401010: jmp 0x401000 (rel32 = -0x15)
        bytes[0x11] = 0xEB;
        bytes[0x12] = 0xFF;
        bytes[0x13] = 0xFF;
        bytes[0x14] = 0xFF;
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes_disjoint_ranges_entry(
            bytes, {{0, 5}, {0x10, 0x15}}, 0x10, facts, abi);
        const std::size_t entry_goto =
            r.definition.find("goto L_00401010;");
        const std::size_t chunk_label = r.definition.find("L_00401000:");
        check(entry_goto != std::string::npos &&
                  chunk_label != std::string::npos &&
                  entry_goto < chunk_label,
              "frameless esp below-entry chunk: entry goto precedes chunk label");
        check(r.definition.find("eax = arg0;") != std::string::npos,
              "frameless esp below-entry chunk: entry body reads arg0");
    }
    {
        // mov eax,[esp+4]; call unknown; mov ecx,[esp+4]; ret. The call has
        // unknown cleanup, so the post-call access stays fail-closed.
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x44, 0x24, 0x04, 0xE8, 0x00, 0x00, 0x00, 0x00,
                      0x8B, 0x4C, 0x24, 0x04, 0xC3}),
            facts, abi);
        check(r.definition.find("eax = arg0;") != std::string::npos,
              "frameless esp unknown call: pre-call access still maps");
        check(has_spot_at(r, kEntry + 9, Reason::EspRelative),
              "frameless esp unknown call: post-call access stays esp_relative");
    }
    {
        // A manual 0-stack ABI must not borrow arg0 from body stack facts:
        // find_stack_param's facts fallback is not the resolution signature.
        BodyAbiFacts with_args = make_facts(BodyFrameKind::Frameless);
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 32;
        with_args.stack_args = {arg0};
        const BodyAbiResolution abi = make_abi();
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x44, 0x24, 0x04, 0xC3}), with_args, abi);
        check(has_spot_at(r, kEntry, Reason::EspRelative),
              "frameless esp undeclared slot: zero-stack ABI stays esp_relative");
        check(r.definition.find("arg0") == std::string::npos,
              "frameless esp undeclared slot: no undeclared arg0 reference");
    }
    {
        // 66 50 = push ax: stack_width_bits is the stack-pointer width (32),
        // not the operand width. A 16-bit push must not be charged 4 bytes;
        // the following [esp+8] read has unknown depth and stays esp_relative.
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x50, 0x8B, 0x44, 0x24, 0x08, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry + 2, Reason::EspRelative),
              "frameless esp 16-bit push ax: following [esp+8] stays esp_relative");
        check(r.definition.find("eax = arg") == std::string::npos,
              "frameless esp 16-bit push ax: no guessed argN");
    }
    {
        // 8F 44 24 04 = pop dword ptr [esp+4]. POP's memory EA is evaluated
        // after the increment, so the pre-POP depth must not map arg0.
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(
            bytes_of({0x8F, 0x44, 0x24, 0x04, 0xC3}), facts, abi);
        check(has_spot_at(r, kEntry, Reason::EspRelative),
              "frameless esp pop [esp+4]: pre-POP depth is not used");
        check(r.definition.find("arg0 = ") == std::string::npos &&
                  r.definition.find("= arg0;") == std::string::npos,
              "frameless esp pop [esp+4]: no arg0 memory write emitted");
    }
    {
        // 5C = pop esp: dest is ESP, so the stack pointer is undefined.
        // frame_check fails the whole function closed (frame_modified).
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x5C, 0x8B, 0x44, 0x24, 0x04, 0xC3}), facts, abi);
        check(!r.spots.empty(),
              "frameless esp pop esp: local fail-closed frame_modified");
        check(r.status == EmitStatus::EmittedLocalManual,
              "frameless esp pop esp: not auto");
    }
    {
        // 66 5C = pop sp: Gpr16 ESP is also a stack-pointer write.
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x5C, 0x8B, 0x44, 0x24, 0x04, 0xC3}), facts, abi);
        check(!r.spots.empty(),
              "frameless esp pop sp: local fail-closed frame_modified");
        check(r.status == EmitStatus::EmittedLocalManual,
              "frameless esp pop sp: not auto");
    }
}

// Tail entry-stack forwarding: a direct tail `jmp` whose callee slots are
// exactly the caller's own declared contiguous stack params may pass argN by
// value only when the entry ESP is provably intact at the jmp and the
// cleanup/ret-imm contract matches. Everything else stays fail-closed.
void guard_tail_entry_stack_forward() {
    const guest_ea kCallee = 0x00401100u;
    const auto append_jmp = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE9);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const auto make_callee = [](std::initializer_list<u32> slots, bool ecx,
                                CleanupOwner cleanup, u16 ret_imm,
                                ReturnKind kind = ReturnKind::Unknown) {
        BodyAbiResolution abi = make_stack_abi(slots);
        abi.ecx = ecx;
        abi.ecx_source = ecx ? BodyRegSource::Body : BodyRegSource::None;
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        abi.no_ret = false;
        abi.return_kind = kind;
        abi.return_source = kind == ReturnKind::Unknown
                                ? ReturnSource::Unconfirmed
                                : ReturnSource::Inferred;
        abi.return_unconfirmed = kind == ReturnKind::Unknown;
        return abi;
    };
    const auto emit_indexed = [&](const std::vector<u8>& code,
                                  const BodyAbiFacts& facts,
                                  const BodyAbiResolution& caller,
                                  const BodyAbiResolution& callee) {
        std::vector<EmitAbiEntry> entries = {
            EmitAbiEntry{kCallee, &callee, false}};
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis =
            std::span<const EmitAbiEntry>(entries.data(), entries.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        return emit_bytes(code, facts, caller, &index);
    };
    const auto expect_auto_tail = [&](const EmitResult& r,
                                      const std::string& label) {
        require_no_manual(r, label);
        check(r.definition.find("manual_trap") == std::string::npos,
              label + ": no manual trap");
        check(r.incompatible.empty(), label + ": no incompatible row");
    };
    const auto expect_gated = [&](const EmitResult& r, guest_ea site,
                                  Reason reason, const std::string& label) {
        check(r.definition.find("return guest_fn_") == std::string::npos,
              label + ": no typed tail forward");
        check(has_spot_at(r, site, reason),
              label + ": manual spot at the site");
        bool found = false;
        for (const IncompatibleCall& rec : r.incompatible) {
            if (rec.site_ea == site && rec.tail && rec.reason == reason) {
                found = true;
            }
        }
        check(found, label + ": incompatible tail record");
    };
    const BodyAbiFacts ebp = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    std::vector<u8> atoi_code =
        bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x5D});
    const guest_ea atoi_site =
        kEntry + static_cast<guest_ea>(atoi_code.size());
    append_jmp(atoi_code, kCallee);

    // 1) _atoi exact shape with Caller/0 and Callee/4 contracts.
    {
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_auto_tail(r, "tail entry _atoi Caller/0");
        check(r.definition.find("return guest_fn_00401100(arg0);") !=
                  std::string::npos,
              "tail entry _atoi Caller/0: forwards arg0");
        remember("tail entry _atoi Caller/0", r.definition);
    }
    {
        BodyAbiResolution caller = make_stack_abi({0});
        caller.cleanup = CleanupOwner::Callee;
        caller.ret_imm_bytes = 4;
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Callee, 4);
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_auto_tail(r, "tail entry _atoi Callee/4");
        check(r.definition.find("return guest_fn_00401100(arg0);") !=
                  std::string::npos,
              "tail entry _atoi Callee/4: forwards arg0");
    }
    // Return-kind compatibility: Unknown/Unknown and U32/U32 both forward.
    {
        BodyAbiResolution caller = make_stack_abi({0});
        caller.return_kind = ReturnKind::U32;
        caller.return_source = ReturnSource::Inferred;
        caller.return_unconfirmed = false;
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0,
                        ReturnKind::U32);
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_auto_tail(r, "tail entry return U32/U32");
        check(r.definition.find("return guest_fn_00401100(arg0);") !=
                  std::string::npos,
              "tail entry return U32/U32: forwards arg0");
    }

    // 2) Arg-adjustor: sub dword [esp+4], 0x18; jmp target (Frameless).
    {
        std::vector<u8> code =
            bytes_of({0x83, 0x6C, 0x24, 0x04, 0x18});
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(code, frameless, caller, callee);
        expect_auto_tail(r, "tail entry arg-adjustor");
        check(r.definition.find("arg0 = (arg0 - 0x00000018u);") !=
                  std::string::npos,
              "tail entry arg-adjustor: sub [esp+4] lowers to arg0");
        check(r.definition.find("return guest_fn_00401100(arg0);") !=
                  std::string::npos,
              "tail entry arg-adjustor: forwards adjusted arg0");
        remember("tail entry arg-adjustor", r.definition);
    }

    // 3) Three contiguous slots: argN order is offset ascending.
    {
        std::vector<u8> code =
            bytes_of({0x83, 0x6C, 0x24, 0x04, 0x14});
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_stack_abi({0, 4, 8});
        const BodyAbiResolution callee =
            make_callee({0, 4, 8}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(code, frameless, caller, callee);
        expect_auto_tail(r, "tail entry three slots");
        check(r.definition.find(
                  "return guest_fn_00401100(arg0, arg1, arg2);") !=
                  std::string::npos,
              "tail entry three slots: opts ascending");
    }

    // 4) This-adjustor with callee ECX: register args precede stack args.
    {
        std::vector<u8> code = bytes_of({0x83, 0xE9, 0x04});
        append_jmp(code, kCallee);
        BodyAbiResolution caller = make_stack_abi({0});
        caller.ecx = true;
        caller.ecx_source = BodyRegSource::Body;
        const BodyAbiResolution callee =
            make_callee({0}, true, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(code, frameless, caller, callee);
        expect_auto_tail(r, "tail entry this-adjustor ecx");
        check(r.definition.find(
                  "return guest_fn_00401100(ecx, arg0);") !=
                  std::string::npos,
              "tail entry this-adjustor ecx: register then stack arg");
    }

    // 4b) 0x0050FD27 shape: caller ECX=false, callee ECX=true.
    // The empty frame does not define ECX: it must stay gated (never forward
    // the generated local's zero initialization). If the caller ABI declares
    // ECX, or the body fully defines ECX before the jmp, forwarding is valid.
    {
        BodyAbiResolution caller = make_stack_abi({0});
        BodyAbiResolution callee =
            make_callee({0}, true, CleanupOwner::Caller, 0);
        EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry 0050FD27 shape missing ECX input");
        check(r.definition.find("return guest_fn_00401100(ecx") ==
                  std::string::npos,
              "tail entry 0050FD27 shape: no ecx-to-callee forward");

        caller = make_stack_abi({0});
        caller.ecx = true;
        caller.ecx_source = BodyRegSource::Body;
        r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_auto_tail(r, "tail entry 0050FD27 shape caller ECX input");
        check(r.definition.find(
                  "return guest_fn_00401100(ecx, arg0);") !=
                  std::string::npos,
              "tail entry 0050FD27 shape: declared ECX input is forwarded");

        std::vector<u8> ecx_defined = bytes_of(
            {0xB9, 0x34, 0x12, 0x00, 0x00});
        append_jmp(ecx_defined, kCallee);
        caller = make_stack_abi({0});
        r = emit_indexed(ecx_defined, frameless, caller, callee);
        expect_auto_tail(r, "tail entry caller body defines ECX");
        check(r.definition.find("ecx = 0x00001234u;") != std::string::npos &&
                  r.definition.find(
                      "return guest_fn_00401100(ecx, arg0);") !=
                      std::string::npos,
              "tail entry caller body defines ECX: body value is forwarded");
    }

    // 5) K>0 is fail-closed in this version: push + jmp (pending 1, slots 2).
    {
        std::vector<u8> code = bytes_of({0x6A, 0x2A});
        const guest_ea site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0, 4}, false, CleanupOwner::Caller, 0);
        const EmitResult r =
            emit_indexed(code, frameless, caller, callee);
        expect_gated(r, site, Reason::CallArgsMismatch,
                     "tail entry K>0 push imm");
    }

    // 7) Caller declares 0 slots (today's _atoi): the callee slot cannot be
    // invented for it.
    {
        const BodyAbiResolution caller = make_abi();
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry zero-slot caller");
        const ManualSpot* spot =
            find_spot(r, atoi_site, Reason::CallArgsMismatch);
        check(spot != nullptr &&
                  spot->detail.find(
                      "pending stack args 0 != declared slots 1") !=
                      std::string::npos,
              "tail entry zero-slot caller: mismatch detail preserved");
    }

    // 8/9) Caller/callee stack counts must match exactly.
    {
        BodyAbiResolution caller = make_stack_abi({0});
        BodyAbiResolution callee =
            make_callee({0, 4}, false, CleanupOwner::Caller, 0);
        EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry caller 1 callee 2");
        caller = make_stack_abi({0, 4});
        callee = make_callee({0}, false, CleanupOwner::Caller, 0);
        r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry caller 2 callee 1");
        const BodyAbiResolution no_stack = make_abi();
        callee = make_callee({0, 4, 8}, false, CleanupOwner::Caller, 0);
        r = emit_indexed(atoi_code, ebp, no_stack, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry zero-slot caller callee 3");
    }

    // 10) address_taken / unconfirmed caller slots never forward by value.
    {
        BodyAbiResolution caller = make_stack_abi({0});
        caller.stack_params[0].address_taken = true;
        BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry caller address_taken");
        caller = make_stack_abi({0});
        caller.stack_params[0].width_unconfirmed = true;
        r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry caller slot width_unconfirmed");
        caller = make_stack_abi({0});
        caller.width_unconfirmed = true;
        r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry caller width_unconfirmed");
    }
    // A real lea [ebp+8] body with an address-taken caller slot: the lea lowers
    // to an address helper, and the tail still refuses to forward by value.
    {
        std::vector<u8> code = bytes_of(
            {0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x8D, 0x45, 0x08, 0x5D});
        const guest_ea site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        BodyAbiResolution caller = make_stack_abi({0});
        caller.stack_params[0].address_taken = true;
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(code, ebp, caller, callee);
        check(r.definition.find("return guest_fn_") == std::string::npos,
              "tail entry lea arg body: no by-value forward");
        check(has_spot_at(r, site, Reason::CallArgsMismatch),
              "tail entry lea arg body: tail stays call_args_mismatch");
    }

    // 11) Sparse target offsets keep the sparse diagnostic, never missing-fill.
    {
        BodyAbiResolution callee = make_abi();
        for (const u32 off : {0u, 8u}) {
            BodyStackArg arg;
            arg.stack_off = off;
            arg.width_bits = 32;
            callee.stack_offsets.push_back(off);
            callee.stack_params.push_back(arg);
        }
        const BodyAbiResolution caller = make_stack_abi({0, 4, 8});
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry sparse target");
        const ManualSpot* spot =
            find_spot(r, atoi_site, Reason::CallArgsMismatch);
        check(spot != nullptr &&
                  spot->detail.find("sparse stack offsets [0,8]") !=
                      std::string::npos,
              "tail entry sparse target: sparse detail preserved");
    }

    // 12) Varargs target: no missing fill and no zero-fill.
    {
        BodyAbiResolution callee =
            make_callee({0, 4, 8}, false, CleanupOwner::Caller, 0);
        callee.varargs_min_fixed_slots = 1;
        const BodyAbiResolution caller = make_stack_abi({0, 4, 8});
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry varargs target");
        const ManualSpot* spot =
            find_spot(r, atoi_site, Reason::CallArgsMismatch);
        check(spot != nullptr &&
                  spot->detail.find(
                      "pending stack args 0 != declared slots 3") !=
                      std::string::npos,
              "tail entry varargs target: mismatch detail preserved");
    }

    // 13) st0 targets gate with FpOrVector when no x87 slot is live; Double
    // targets vs U32 caller keep the existing CalleeAbiUnsupported gate.
    {
        BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        callee.st0 = true;
        callee.st0_inputs = 1;
        const BodyAbiResolution caller = make_stack_abi({0});
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::FpOrVector,
                     "tail entry st0 target");
        BodyAbiResolution caller_u32 = make_stack_abi({0});
        caller_u32.return_kind = ReturnKind::U32;
        caller_u32.return_source = ReturnSource::Inferred;
        caller_u32.return_unconfirmed = false;
        const BodyAbiResolution double_callee =
            make_callee({0}, false, CleanupOwner::Caller, 0,
                        ReturnKind::Double);
        const EmitResult r2 =
            emit_indexed(atoi_code, ebp, caller_u32, double_callee);
        expect_gated(r2, atoi_site, Reason::CalleeAbiUnsupported,
                     "tail entry Double target vs U32 caller");
    }

    // 14) Caller/callee cleanup or ret_imm disagreement is never forwarded.
    {
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Callee, 4);
        EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry cleanup mismatch caller Caller/0");
        BodyAbiResolution caller_callee = make_stack_abi({0});
        caller_callee.cleanup = CleanupOwner::Callee;
        caller_callee.ret_imm_bytes = 4;
        const BodyAbiResolution caller_cleanup =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        r = emit_indexed(atoi_code, ebp, caller_callee, caller_cleanup);
        expect_gated(r, atoi_site, Reason::CallArgsMismatch,
                     "tail entry cleanup mismatch caller Callee/4");
    }

    // 15) Join-tainted pending at the jmp must fail closed even when ESP is
    // balanced and the caller ABI has the matching slot.
    {
        // test eax,eax; jz B; push 0x11; jmp J; B: sub esp,4; J: pop ecx; jmp.
        std::vector<u8> code = bytes_of(
            {0x85, 0xC0, 0x74, 0x04, 0x6A, 0x11, 0xEB, 0x03, 0x83, 0xEC,
             0x04, 0x59});
        const guest_ea site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r = emit_indexed(code, frameless, caller, callee);
        expect_gated(r, site, Reason::CallArgsMismatch,
                     "tail entry join-tainted pending");
    }

    // 16) ESP not back at its entry value at the jmp.
    {
        std::vector<u8> code = bytes_of(
            {0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x5D});
        const guest_ea site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        EmitResult r = emit_indexed(code, ebp, caller, callee);
        expect_gated(r, site, Reason::CallArgsMismatch,
                     "tail entry unbalanced sub esp,8");
        code = bytes_of({0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0xC9});
        const guest_ea leave_site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        r = emit_indexed(code, ebp, caller, callee);
        expect_gated(r, leave_site, Reason::CallArgsMismatch,
                     "tail entry leave; jmp");
    }

    // 17) StandardEbp with ESP memory access: has_esp_memory_access is not
    // normalized to an entry arg, so no entry-fill.
    {
        std::vector<u8> code = bytes_of(
            {0x8B, 0xFF, 0x55, 0x8B, 0xEC, 0x83, 0x6C, 0x24, 0x04, 0x18,
             0x5D});
        const guest_ea site =
            kEntry + static_cast<guest_ea>(code.size());
        append_jmp(code, kCallee);
        BodyAbiFacts esp_facts = make_facts(BodyFrameKind::StandardEbp);
        esp_facts.has_esp_memory_access = true;
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r =
            emit_indexed(code, esp_facts, caller, callee);
        check(r.definition.find("return guest_fn_") == std::string::npos,
              "tail entry StandardEbp esp memory: no typed forward");
        check(has_spot_at(r, site, Reason::CallArgsMismatch),
              "tail entry StandardEbp esp memory: tail stays manual");
    }

    // 18) Unreliable target (0x50B605 shape): callee_abi_unsupported.
    {
        BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        callee.unknown_reasons = "regs_unconfirmed";
        const BodyAbiResolution caller = make_stack_abi({0});
        const EmitResult r = emit_indexed(atoi_code, ebp, caller, callee);
        expect_gated(r, atoi_site, Reason::CalleeAbiUnsupported,
                     "tail entry unreliable target unknown");
    }

    // 19) Deterministic output for the same input.
    {
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult a = emit_indexed(atoi_code, ebp, caller, callee);
        const EmitResult b = emit_indexed(atoi_code, ebp, caller, callee);
        check(a.definition == b.definition,
              "tail entry fill: deterministic definition");
    }

    // 20) Old paths stay untouched: a normal call with pending < slots is
    // still gated, and a pending-arg tail (pending == slots, no entry fill)
    // still forwards using pending snapshots.
    {
        std::vector<u8> call_code = bytes_of({0xE8});
        const u32 rel = static_cast<u32>(kCallee - (kEntry + 5));
        call_code.push_back(static_cast<u8>(rel & 0xFFu));
        call_code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        call_code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        call_code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
        call_code.push_back(0xC3);
        const BodyAbiResolution caller = make_stack_abi({0});
        const BodyAbiResolution callee =
            make_callee({0}, false, CleanupOwner::Caller, 0);
        const EmitResult r =
            emit_indexed(call_code, frameless, caller, callee);
        check(r.definition.find("= guest_fn_") == std::string::npos &&
                  r.definition.find("return guest_fn_") == std::string::npos,
              "normal call pending<slots: no entry-fill");
        check(has_spot_at(r, kEntry, Reason::CallArgsMismatch),
              "normal call pending<slots: call_args_mismatch spot");
        check(r.incompatible.size() == 1 && !r.incompatible[0].tail &&
                  r.incompatible[0].reason == Reason::CallArgsMismatch,
              "normal call pending<slots: non-tail incompatible row");
    }
    {
        std::vector<u8> code = bytes_of({0x6A, 0x02});
        append_jmp(code, kCallee);
        const BodyAbiResolution caller = make_abi();
        const BodyAbiResolution callee =
            make_callee({0}, true, CleanupOwner::Caller, 0);
        const EmitResult r =
            emit_indexed(code, frameless, caller, callee);
        expect_auto_tail(r, "old pending tail path");
        check(r.definition.find(
                  "return guest_fn_00401100(ecx, p0);") !=
                  std::string::npos,
              "old pending tail path: pending snapshot forwarding preserved");
    }
}

// 37b) `[esp+disp]` aliases a current pending stack slot:
//   - a write-only pending push (`push ecx; fstp [esp]` / `mov [esp],imm`),
//   - x87 64-bit stores spanning two adjacent 32-bit pending slots,
//   - a same-block `sub esp, N` out-argument reservation whose slots are all
//     written before the consuming call (the call may follow extra pushes or
//     leave the reservation for a later same-block call/cleanup),
//   - ordinary local `sub esp` and unconsumed reservations stay fail-closed.
void guard_pending_esp_alias_and_reserve() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const guest_ea kCallee = 0x00401100u;
    const auto make_callee = [&](u32 slots, CleanupOwner cleanup,
                                 u16 ret_imm) {
        BodyAbiResolution abi = make_abi();
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        for (u32 k = 0; k < slots; ++k) {
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
            abi.stack_offsets.push_back(k * 4u);
        }
        return abi;
    };
    const auto emit_with_callee =
        [&](const std::vector<u8>& code,
            const BodyAbiResolution& callee) {
            std::vector<EmitAbiEntry> abis = {
                EmitAbiEntry{kCallee, &callee, false},
            };
            std::vector<EmitImportThunk> imports;
            EmitIndex index;
            index.abis =
                std::span<const EmitAbiEntry>(abis.data(), abis.size());
            index.imports = std::span<const EmitImportThunk>(
                imports.data(), imports.size());
            return emit_bytes(code, frameless, caller, &index);
        };
    const auto append_call = [&](std::vector<u8>& code) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(kCallee - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    const BodyAbiResolution callee1 =
        make_callee(1, CleanupOwner::Caller, 0);
    const BodyAbiResolution callee2 =
        make_callee(2, CleanupOwner::Caller, 0);
    const BodyAbiResolution callee3 =
        make_callee(3, CleanupOwner::Caller, 0);

    // 1) push ecx; fld1; fstp dword ptr [esp]; call f(1); ret
    {
        std::vector<u8> code =
            bytes_of({0x51, 0xD9, 0xE8, 0xD9, 0x1C, 0x24});
        append_call(code);
        code.push_back(0xC3);
        const EmitResult r = emit_with_callee(code, callee1);
        require_no_manual(r, "pending esp alias x87 push");
        check(r.definition.find("std::uint32_t p0 = ecx;") !=
                  std::string::npos,
              "pending esp alias x87 push: stable p0 snapshot");
        check(r.definition.find(
                  "p0 = std::bit_cast<std::uint32_t>(static_cast<float>("
                  "fp0));") != std::string::npos,
              "pending esp alias x87 push: store writes the pending slot");
        check(r.definition.find("eax = guest_fn_00401100(p0);") !=
                  std::string::npos,
              "pending esp alias x87 push: call consumes the updated slot");
        remember("pending esp alias x87 push", r.definition);
    }

    // 2) push ecx; mov dword ptr [esp], 0x12345678; call f(1); ret
    {
        std::vector<u8> code = bytes_of(
            {0x51, 0xC7, 0x04, 0x24, 0x78, 0x56, 0x34, 0x12});
        append_call(code);
        code.push_back(0xC3);
        const EmitResult r = emit_with_callee(code, callee1);
        require_no_manual(r, "pending esp alias mov imm");
        check(r.definition.find("p0 = 0x12345678u;") !=
                  std::string::npos,
              "pending esp alias mov imm: immediate writes the pending slot");
        check(r.definition.find("eax = guest_fn_00401100(p0);") !=
                  std::string::npos,
              "pending esp alias mov imm: call consumes the updated slot");
        remember("pending esp alias mov imm", r.definition);
    }

    // 3) push 0x11; push 0x22; fld1; fstp qword ptr [esp]; call f(2); ret
    {
        std::vector<u8> code =
            bytes_of({0x6A, 0x11, 0x6A, 0x22, 0xD9, 0xE8, 0xDD, 0x1C, 0x24});
        append_call(code);
        code.push_back(0xC3);
        const EmitResult r = emit_with_callee(code, callee2);
        require_no_manual(r, "pending esp alias x87 qword");
        check(r.definition.find("std::bit_cast<std::uint64_t>(fp0)") !=
                  std::string::npos,
              "pending esp alias x87 qword: double bits materialized");
        check(r.definition.find(
                  "p1 = static_cast<std::uint32_t>(t0);") !=
                      std::string::npos &&
                  r.definition.find(
                      "p0 = static_cast<std::uint32_t>(t0 >> "
                      "0x00000020u);") != std::string::npos,
              "pending esp alias x87 qword: low/high written to adjacent "
              "slots");
        check(r.definition.find("eax = guest_fn_00401100(p1, p0);") !=
                  std::string::npos,
              "pending esp alias x87 qword: call sees low then high slot");
        remember("pending esp alias x87 qword", r.definition);
    }

    // 4) push 0x11; sub esp,8; fld1; fld1; fstp [esp+4]; fstp [esp];
    //    call f(3); ret. The push below stays pending; the two reserved slots
    //    are written through their reserve aliases and become stack args.
    {
        std::vector<u8> code = bytes_of(
            {0x6A, 0x11, 0x83, 0xEC, 0x08, 0xD9, 0xE8, 0xD9, 0xE8,
             0xD9, 0x5C, 0x24, 0x04, 0xD9, 0x1C, 0x24});
        append_call(code);
        code.push_back(0xC3);
        const EmitResult r = emit_with_callee(code, callee3);
        require_no_manual(r, "pending esp sub reserve block");
        check(r.definition.find("std::uint32_t p0 = 0x00000011u;") !=
                  std::string::npos,
              "pending esp sub reserve block: existing push retained");
        check(r.definition.find(
                  "std::uint32_t pr_00401002_0 = 0;") !=
                      std::string::npos &&
                  r.definition.find(
                      "std::uint32_t pr_00401002_1 = 0;") !=
                      std::string::npos,
              "pending esp sub reserve block: reserve slots declared");
        check(r.definition.find(
                  "pr_00401002_1 = std::bit_cast<std::uint32_t>("
                  "static_cast<float>(fp1));") != std::string::npos &&
                  r.definition.find(
                      "pr_00401002_0 = std::bit_cast<std::uint32_t>("
                      "static_cast<float>(fp0));") != std::string::npos,
              "pending esp sub reserve block: x87 stores alias reserve slots");
        check(r.definition.find(
                  "eax = guest_fn_00401100(pr_00401002_0, "
                  "pr_00401002_1, p0);") != std::string::npos,
              "pending esp sub reserve block: call receives reserve + push "
              "in stack order");
        remember("pending esp sub reserve block", r.definition);
    }

    // 5) Negative: ordinary local sub esp with no consuming call must keep
    // clearing pending (the old push_cross_block/esp_relative fail-closed).
    {
        const std::vector<u8> code = bytes_of(
            {0x6A, 0x11, 0x83, 0xEC, 0x08, 0x89, 0x04, 0x24, 0x89, 0x4C,
             0x24, 0x04, 0xC3});
        const EmitResult r = emit_with_callee(code, callee1);
        check(has_spot_at(r, kEntry, Reason::PushCrossBlock),
              "pending esp local sub negative: sub still clears pending");
        check(has_spot_at(r, kEntry + 5, Reason::EspRelative) &&
                  has_spot_at(r, kEntry + 8, Reason::EspRelative),
              "pending esp local sub negative: local writes stay esp_relative");
        check(r.definition.find("pr_") == std::string::npos,
              "pending esp local sub negative: no reserve slots allocated");
        remember("pending esp local sub negative", r.definition);
    }

    // 6) Negative: all reserved slots written but the call leaves them
    // unconsumed before ret; must revert to the ordinary clearing sub esp.
    {
        std::vector<u8> code = bytes_of(
            {0x83, 0xEC, 0x08, 0x89, 0x04, 0x24, 0x89, 0x4C, 0x24, 0x04});
        append_call(code);
        code.push_back(0xC3);
        const EmitResult r = emit_with_callee(code, callee1);
        check(has_spot_at(r, kEntry + 3, Reason::EspRelative) &&
                  has_spot_at(r, kEntry + 6, Reason::EspRelative),
              "pending esp unconsumed reserve negative: writes stay "
              "esp_relative");
        check(r.definition.find("pr_") == std::string::npos,
              "pending esp unconsumed reserve negative: no reserve slots");
        remember("pending esp unconsumed reserve negative", r.definition);
    }
}

// 37c) A confirmed aligned 64-bit stack parameter consumes two dword slots.
// The caller's two adjacent 32-bit pending pushes are merged into the
// uint64_t argument in the same low/high order as the rendered prototype.
// Unaligned 64-bit and 80-bit observations stay fail-closed.
void guard_aligned_64_stack_arg_call_gate() {
    const auto scan = [](const std::vector<u8>& bytes, BodyFunctionScan* out) {
        CodeRange range;
        range.module = 1;
        range.role = RangeRole::NormalBody;
        range.begin = kEntry;
        range.end = kEntry + static_cast<guest_ea>(bytes.size());
        BodyInput input;
        input.entry_ea = kEntry;
        input.hull_base_ea = kEntry;
        input.hull = std::span<const u8>(bytes.data(), bytes.size());
        input.ranges = std::span<const CodeRange>(&range, 1);
        std::string error;
        return scan_body_function(input, out, &error);
    };
    const auto append32 = [](std::vector<u8>& code, u32 value) {
        code.push_back(static_cast<u8>(value & 0xFF));
        code.push_back(static_cast<u8>((value >> 8) & 0xFF));
        code.push_back(static_cast<u8>((value >> 16) & 0xFF));
        code.push_back(static_cast<u8>((value >> 24) & 0xFF));
    };
    const auto call_direct = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        code.push_back(0xE8);
        append32(code, static_cast<u32>(target - next));
    };
    const BodyAbiFacts caller_facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller_abi = make_abi();

    // Positive: fld qword [ebp+8] body -> arg0 is uint64_t at offsets 0,4.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0xDD, 0x45, 0x08, 0x5D, 0xC3}),
                   &body),
              "64-bit stack arg: aligned fld qword body scans");
        check(body.abi.stack_args.size() == 1 &&
                  body.abi.stack_args[0].width_bits == 64 &&
                  !body.abi.stack_args[0].width_unconfirmed,
              "64-bit stack arg: body keeps one confirmed width-64 arg");
        BodyRegCompletion completion;
        const BodyAbiResolution callee_abi = resolve_body_abi(
            body.abi, completion, nullptr, true, true);
        check(callee_abi.generated && !callee_abi.width_unconfirmed &&
                  !callee_abi.type_unconfirmed &&
                  callee_abi.stack_offsets == std::vector<u32>({0, 4}) &&
                  callee_abi.stack_params.size() == 1 &&
                  callee_abi.stack_params[0].width_bits == 64,
              "64-bit stack arg: resolution spans two dword slots");
        EmitAbiEntry entries[] = {{0x00435200u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        // push high dword, push low dword: low sits at [esp].
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x00435200u);
        code.push_back(0xC3);
        const EmitResult r =
            emit_bytes(code, caller_facts, caller_abi, &index);
        require_no_manual(r, "64-bit stack arg call");
        check(r.incompatible.empty(),
              "64-bit stack arg call: no incompatible row");
        check(r.definition.find(
                  "((static_cast<std::uint64_t>(p0) << 32) | "
                  "static_cast<std::uint64_t>(p1))") != std::string::npos,
              "64-bit stack arg call: adjacent pushes merge into uint64_t");
        check(r.definition.find("guest_fn_00435200(((static_cast<std::uint64_t>"
                                "(p0) << 32) | static_cast<std::uint64_t>(p1)))") !=
                  std::string::npos,
              "64-bit stack arg call: one uint64_t argument is passed");
        remember("64-bit stack arg call", r.definition);
    }

    // Negative: an unaligned qword stays width/type-unconfirmed and gates.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0xDD, 0x45, 0x09, 0x5D, 0xC3}),
                   &body),
              "64-bit stack arg: unaligned qword body scans");
        BodyRegCompletion completion;
        const BodyAbiResolution callee_abi = resolve_body_abi(
            body.abi, completion, nullptr, true, true);
        check(callee_abi.generated && callee_abi.width_unconfirmed &&
                  callee_abi.type_unconfirmed,
              "64-bit stack arg: unaligned qword stays unconfirmed");
        EmitAbiEntry entries[] = {{0x00435210u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x00435210u);
        code.push_back(0xC3);
        const EmitResult r =
            emit_bytes(code, caller_facts, caller_abi, &index);
        check(r.definition.find("= guest_fn_00435210") == std::string::npos,
              "64-bit stack arg: unaligned qword call is not live");
        check(!r.incompatible.empty() &&
                  r.incompatible[0].detail.find("wider than 32 bits") !=
                      std::string::npos,
              "64-bit stack arg: unaligned qword stays gated as a wide arg");
    }

    // Negative: an 80-bit x87 stack argument is still wider than supported
    // and gates with the old wider-than-32-bits detail.
    {
        BodyFunctionScan body;
        check(scan(bytes_of({0x55, 0x89, 0xE5, 0xDB, 0x6D, 0x08, 0x5D, 0xC3}),
                   &body),
              "64-bit stack arg: 80-bit tbyte body scans");
        BodyRegCompletion completion;
        const BodyAbiResolution callee_abi = resolve_body_abi(
            body.abi, completion, nullptr, true, true);
        check(callee_abi.generated && callee_abi.width_unconfirmed &&
                  callee_abi.type_unconfirmed,
              "64-bit stack arg: 80-bit tbyte stays unconfirmed");
        EmitAbiEntry entries[] = {{0x00435220u, &callee_abi, false}};
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(entries, 1);
        std::vector<u8> code;
        code.insert(code.end(), {0x6A, 0x22, 0x6A, 0x11});
        call_direct(code, 0x00435220u);
        code.push_back(0xC3);
        const EmitResult r =
            emit_bytes(code, caller_facts, caller_abi, &index);
        bool wider_gated = false;
        for (const IncompatibleCall& call : r.incompatible) {
            if (call.detail.find("wider than 32 bits") != std::string::npos) {
                wider_gated = true;
            }
        }
        check(r.definition.find("= guest_fn_00435220") == std::string::npos &&
                  wider_gated,
              "64-bit stack arg: 80-bit call stays gated");
    }
}

// 37d) Caller-cleanup residual slots: a later same-block [esp+disp] write to
// the retired top slot reactivates it as an active pending argument. Unwritten
// residual slots must not become arguments by themselves.
void guard_caller_cleanup_residual_reuse() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const auto make_callee = [&](u32 slots, CleanupOwner cleanup, u16 ret_imm) {
        BodyAbiResolution abi = make_abi();
        abi.cleanup = cleanup;
        abi.ret_imm_bytes = ret_imm;
        for (u32 k = 0; k < slots; ++k) {
            BodyStackArg arg;
            arg.stack_off = k * 4u;
            arg.width_bits = 32;
            abi.stack_params.push_back(arg);
            abi.stack_offsets.push_back(k * 4u);
        }
        return abi;
    };
    const BodyAbiResolution cdecl1 =
        make_callee(1, CleanupOwner::Caller, 0);
    const BodyAbiResolution cdecl2 =
        make_callee(2, CleanupOwner::Caller, 0);
    const BodyAbiResolution stdcall2 =
        make_callee(2, CleanupOwner::Callee, 8);
    const BodyAbiResolution stdcall3 =
        make_callee(3, CleanupOwner::Callee, 12);
    const guest_ea kCdecl1 = 0x00401100u;
    const guest_ea kCdecl2 = 0x00401200u;
    const guest_ea kStdcall2 = 0x00402200u;
    const guest_ea kStdcall3 = 0x00402300u;
    const auto append_call = [&](std::vector<u8>& code, guest_ea target) {
        const guest_ea next = kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    EmitAbiEntry entries[] = {
        {kCdecl1, &cdecl1, false},
        {kCdecl2, &cdecl2, false},
        {kStdcall2, &stdcall2, false},
        {kStdcall3, &stdcall3, false},
    };
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(entries, 4);
    const auto emit_reuse = [&](const std::vector<u8>& code) {
        return emit_bytes(code, facts, caller, &index);
    };

    // push eax(arg); call cdecl1; mov [esp],0x22; push 0x33; call stdcall2.
    {
        std::vector<u8> full = {0x6A, 0x11};
        append_call(full, kCdecl1);
        full.insert(full.end(),
                    {0xC7, 0x04, 0x24, 0x22, 0x00, 0x00, 0x00, 0x6A, 0x33});
        append_call(full, kStdcall2);
        full.push_back(0xC3);
        const EmitResult r = emit_reuse(full);
        require_no_manual(r, "caller-cleanup residual mov imm reuse");
        check(r.incompatible.empty(),
              "caller-cleanup residual mov imm reuse: no incompatible row");
        check(r.definition.find("std::uint32_t prw_") != std::string::npos,
              "caller-cleanup residual mov imm reuse: reuse value declared");
        check(r.definition.find("= guest_fn_00402200(p1, prw_") !=
                  std::string::npos,
              "caller-cleanup residual mov imm reuse: written slot becomes "
              "the second argument");
        remember("caller-cleanup residual mov imm reuse", r.definition);
    }

    // Negative: the residual slot is never written, so the next call sees one
    // pending argument instead of two. The retired slot is not surplus.
    {
        std::vector<u8> code = {0x6A, 0x11};
        append_call(code, kCdecl1);
        code.push_back(0x6A);
        code.push_back(0x33);
        append_call(code, kStdcall2);
        code.push_back(0xC3);
        const EmitResult r = emit_reuse(code);
        check(r.definition.find("= guest_fn_00402200") == std::string::npos,
              "caller-cleanup residual unwritten: call is not live");
        bool missing = false;
        for (const IncompatibleCall& call : r.incompatible) {
            if (call.detail.find("pending stack args 1 != declared slots 2") !=
                std::string::npos) {
                missing = true;
            }
        }
        check(missing,
              "caller-cleanup residual unwritten: retired slot is not a "
              "next-call argument/surplus");
    }

    // fstp dword [esp] writes one residual 32-bit slot.
    {
        std::vector<u8> code = {0x6A, 0x11};
        append_call(code, kCdecl1);
        code.insert(code.end(), {0xD9, 0xE8, 0xD9, 0x1C, 0x24, 0x6A, 0x33});
        append_call(code, kStdcall2);
        code.push_back(0xC3);
        const EmitResult r = emit_reuse(code);
        require_no_manual(r, "caller-cleanup residual fstp dword reuse");
        check(r.definition.find(
                  "prw_") != std::string::npos &&
                  r.definition.find(
                      " = std::bit_cast<std::uint32_t>(static_cast<float>("
                      "fp0));") != std::string::npos,
              "caller-cleanup residual fstp dword reuse: x87 store writes the "
              "reused slot");
        check(r.definition.find("= guest_fn_00402200(p1, prw_") !=
                  std::string::npos,
              "caller-cleanup residual fstp dword reuse: slot is passed");
        remember("caller-cleanup residual fstp dword reuse", r.definition);
    }

    // fstp qword [esp] writes both residual slots of a two-slot cdecl call.
    {
        std::vector<u8> code = {0x6A, 0x11, 0x6A, 0x22};
        append_call(code, kCdecl2);
        code.insert(code.end(), {0xD9, 0xE8, 0xDD, 0x1C, 0x24, 0x6A, 0x33});
        append_call(code, kStdcall3);
        code.push_back(0xC3);
        const EmitResult r = emit_reuse(code);
        require_no_manual(r, "caller-cleanup residual fstp qword reuse");
        check(r.definition.find("= guest_fn_00402300(p2, prw_") !=
                  std::string::npos,
              "caller-cleanup residual fstp qword reuse: both slots are "
              "passed");
        remember("caller-cleanup residual fstp qword reuse", r.definition);
    }

    // Cross-block deterministic residual slot: push; call cdecl1; jmp L1;
    // L1: mov [esp], imm; push imm; call stdcall2; ret.
    {
        std::vector<u8> code = {0x6A, 0x11};
        append_call(code, kCdecl1);
        code.insert(code.end(), {0xEB, 0x01, 0x90});  // jmp L1; nop
        // L1: mov dword ptr [esp], 0x22; push 0x33; call kStdcall2; ret
        code.insert(code.end(),
                    {0xC7, 0x04, 0x24, 0x22, 0x00, 0x00, 0x00, 0x6A, 0x33});
        append_call(code, kStdcall2);
        code.push_back(0xC3);
        const EmitResult r = emit_reuse(code);
        require_no_manual(r, "caller-cleanup cross-block residual reuse");
        check(r.definition.find("prw_") != std::string::npos,
              "caller-cleanup cross-block residual reuse: reuse value "
              "declared");
        check(r.definition.find("= guest_fn_00402200(p1, prw_") !=
                  std::string::npos,
              "caller-cleanup cross-block residual reuse: written slot becomes "
              "the second argument");
        remember("caller-cleanup cross-block residual reuse", r.definition);
    }

    // Multi-predecessor ambiguous residual slot: two predecessors leave
    // different push_index residual slots at L_join; mov [esp], imm must
    // stay fail-closed.
    {
        std::vector<u8> code = {0x85, 0xC0, 0x74, 0x09};  // test eax,eax; jz +9
        code.insert(code.end(), {0x6A, 0x11});             // push 0x11
        append_call(code, kCdecl1);                        // call kCdecl1
        code.insert(code.end(), {0xEB, 0x07});             // jmp +7 (L_join)
        // L_alt:
        code.insert(code.end(), {0x6A, 0x22});             // push 0x22
        append_call(code, kCdecl1);                        // call kCdecl1
        // L_join:
        code.insert(code.end(),
                    {0xC7, 0x04, 0x24, 0x33, 0x00, 0x00, 0x00, 0x6A, 0x44});
        append_call(code, kStdcall2);
        code.push_back(0xC3);
        const EmitResult r = emit_reuse(code);
        check(r.definition.find("= guest_fn_00402200") == std::string::npos,
              "caller-cleanup ambiguous join residual: call is not live");
        check(r.definition.find("prw_") == std::string::npos,
              "caller-cleanup ambiguous join residual: no reuse emitted");
        remember("caller-cleanup ambiguous join residual", r.definition);
    }
}

}  // namespace

// 32b-y) Per-block x87 height dataflow: a step failure in one block taints
// only that block and its successors; known-noreturn direct calls do not
// contribute an x87 fallthrough edge to the following block.
void guard_x87_block_scoped_and_noreturn() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };

    // cmp eax,0; jnz bad; fld1; jmp join; bad: fstp st(0); join: fld1; ret
    // The fstp at depth 0 taints only the bad block and the join; the good
    // block's fld1 keeps its statically known depth (0) and lowers natively.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x83, 0xF8, 0x00, 0x75, 0x04, 0xD9, 0xE8, 0xEB, 0x02,
                      0xDD, 0xD8, 0xD9, 0xE8, 0xC3}),
            frameless, abi);
        check(has_spot_at(r, 0x00401009u, Reason::FpOrVector),
              "x87 step failure: bad block stays manual");
        check(has_spot_at(r, 0x0040100Bu, Reason::FpOrVector),
              "x87 step failure: tainted join stays manual");
        check(!has_spot_at(r, 0x00401005u, Reason::FpOrVector),
              "x87 step failure: independent known-depth block lowers");
        check(has(r, "fp0 = 1.0;") && has(r, "double fp0 = 0.0;"),
              "x87 step failure: known-depth fld1 and fp0 declaration kept");
        check(r.definition.find("rt::x87_") == std::string::npos,
              "x87 step failure: no rt::x87_ helper");
        remember("x87 step failure block scoped", r.definition);
    }

    // cmp eax,0; jz join; fld1; call noreturn; join: fldz; ret
    // The taken path reaches the join at depth 0; the call path would arrive
    // at depth 1, but a known-noreturn call has no fallthrough edge.
    const auto noreturn_code = bytes_of({
        0x83, 0xF8, 0x00,                    // cmp eax, 0
        0x74, 0x07,                          // jz +7 -> join
        0xD9, 0xE8,                          // fld1 (depth 0 -> 1)
        0xE8, 0xF4, 0x00, 0x00, 0x00,        // call 0x00401100
        0xD9, 0xEE,                          // join: fldz (depth 0)
        0xC3,
    });
    const char* const noreturn_symbols[] = {
        "__CxxThrowException@8",
        "_CxxThrowException(x,x)",
        "_exit",
        "terminate(void)",
        "__startOneArgErrorHandling",
    };
    for (const char* symbol : noreturn_symbols) {
        BodyAbiResolution callee = make_abi();
        EmitAbiEntry entry;
        entry.ea = 0x00401100u;
        entry.abi = &callee;
        entry.label_only = false;
        entry.symbol = symbol;
        std::vector<EmitAbiEntry> abis = {entry};
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r =
            emit_bytes(noreturn_code, frameless, abi, &index);
        const std::string label =
            std::string("x87 noreturn fallthrough ") + symbol;
        require_no_manual(r, label);
        check(has(r, "fp0 = 1.0;") && has(r, "fp0 = 0.0;"),
              label + ": both blocks keep their native x87 lowering");
        remember(label, r.definition);
    }
    {
        // Control: a normal returning callee propagates depth 1 into the join,
        // conflicting with the taken path's depth 0 and tainting it.
        BodyAbiResolution callee = make_abi();
        EmitAbiEntry entry;
        entry.ea = 0x00401100u;
        entry.abi = &callee;
        entry.label_only = false;
        std::vector<EmitAbiEntry> abis = {entry};
        std::vector<EmitImportThunk> imports;
        EmitIndex index;
        index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        index.imports =
            std::span<const EmitImportThunk>(imports.data(), imports.size());
        const EmitResult r =
            emit_bytes(noreturn_code, frameless, abi, &index);
        check(has_spot_at(r, 0x0040100Cu, Reason::FpOrVector),
              "x87 returning call: fallthrough reaches the join and taints it");
        check(r.definition.find("\n    fp0 = 0.0;") == std::string::npos,
              "x87 returning call: tainted join fldz stays manual");
    }
}

// 32f-y) Dynamic indirect tail jumps reuse the shared call-site signature
// inference (registers + pending / entry stack, u32 caller return kind);
// every ambiguity remains fail-closed.
void guard_indirect_tail_jump_callsite_inference() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const auto has = [](const EmitResult& r, const std::string& text) {
        return r.definition.find(text) != std::string::npos;
    };
    const auto jmp_record = [](const EmitResult& r,
                               guest_ea site) -> const IndirectCallRecord* {
        for (const IndirectCallRecord& rec : r.indirect_jumps) {
            if (rec.call_ea == site) return &rec;
        }
        return nullptr;
    };
    const auto fail_detail = [](const EmitResult& result, guest_ea ea,
                                const char* token) {
        const ManualSpot* spot =
            find_spot(result, ea, Reason::IndirectJump);
        return spot != nullptr &&
               spot->detail.find(token) != std::string::npos;
    };

    // 1) jmp [eax+4] with no call-site evidence: zero-argument u32 tail.
    {
        const EmitResult r = emit_bytes(bytes_of({0xFF, 0x60, 0x04}),
                                        frameless, make_abi());
        require_no_manual(r, "tail jmp dynamic mem inferred");
        check(has(r, "return rt::resolve_fn<std::uint32_t()>("
                     "rt::rd32(eax + 0x00000004u))();"),
              "tail jmp dynamic mem inferred: resolve_fn shape");
        const IndirectCallRecord* rec = jmp_record(r, kEntry);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->abi_source == TargetAbiSource::CallSiteInfer &&
                  rec->target_resolution == TargetResolution::NotAttempted &&
                  rec->stack_args == 0,
              "tail jmp dynamic mem inferred: auto record");
        remember("tail jmp dynamic mem inferred", r.definition);
    }

    // 2) jmp eax after a visible same-block definition, caller ABI ecx.
    {
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x41, 0x08, 0xFF, 0xE0}), frameless, abi);
        require_no_manual(r, "tail jmp reg inferred");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*ecx*/)>(eax)(ecx);"),
              "tail jmp reg inferred: ecx forwarded");
        const IndirectCallRecord* rec = jmp_record(r, kEntry + 3);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->abi_source == TargetAbiSource::CallSiteInfer &&
                  rec->ecx && !rec->eax && rec->stack_args == 0,
              "tail jmp reg inferred: auto record");
        remember("tail jmp reg inferred", r.definition);
    }

    // 3) Pending 32-bit stack args win (top push is arg0).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x6A, 0x01, 0xFF, 0x60, 0x28}), frameless,
            make_abi());
        require_no_manual(r, "tail jmp pending inferred");
        check(has(r, "std::uint32_t p0 = 0x00000001u;"),
              "tail jmp pending inferred: push snapshot materialized");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(eax + 0x00000028u))(p0);"),
              "tail jmp pending inferred: pending arg forwarded");
        const IndirectCallRecord* rec = jmp_record(r, kEntry + 2);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->stack_args == 1,
              "tail jmp pending inferred: auto record arity");
        remember("tail jmp pending inferred", r.definition);
    }

    // 4) Entry-stack forwarding of the caller's own stack ABI.
    {
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x60, 0x28}), frameless, abi);
        require_no_manual(r, "tail jmp entry stack inferred");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(eax + 0x00000028u))(arg0);"),
              "tail jmp entry stack inferred: arg0 forwarded");
        remember("tail jmp entry stack inferred", r.definition);
    }

    // 5) An inherited target register (no same-block write) stays fail-closed.
    {
        const EmitResult r =
            emit_bytes(bytes_of({0xFF, 0xE0}), frameless, make_abi());
        check(has_spot_at(r, kEntry, Reason::IndirectJump) &&
                  fail_detail(r, kEntry, "inherited") &&
                  !has(r, "rt::resolve_fn<"),
              "tail jmp inherited target: fail closed");
        const IndirectCallRecord* rec = jmp_record(r, kEntry);
        check(rec != nullptr &&
                  rec->status == IndirectStatus::ManualAmbiguous,
              "tail jmp inherited target: manual_ambiguous record");
    }

    // 6) A 16-bit pending push remains fail-closed.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x66, 0x6A, 0x01, 0xFF, 0x60, 0x28}), frameless,
            make_abi());
        check(has_spot_at(r, kEntry + 3, Reason::IndirectJump) &&
                  fail_detail(r, kEntry + 3, "width 16 != 32") &&
                  !has(r, "rt::resolve_fn<"),
              "tail jmp 16-bit pending inferred: fail closed");
    }

    // 7) Caller stack params with a stack-neutral `mov gpr32, ...` prefix at
    //    a non-entry jmp forward the caller's entry stack args.
    {
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0xC0, 0xFF, 0x60, 0x28}), frameless, abi);
        require_no_manual(r, "tail jmp non-entry caller stack args");
        check(has(r, "return rt::resolve_fn<std::uint32_t(std::uint32_t "
                     "/*arg0*/)>(rt::rd32(eax + 0x00000028u))(arg0);"),
              "tail jmp non-entry caller stack args: arg0 forwarded");
    }
}

void guard_switch_jump_tables() {
    constexpr guest_ea kTable = 0x00402000u;
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();

    // 1) DirectDword with duplicate target labels merged (case 0 and case 2
    //    share one goto edge).
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xF8, 0x02,                    // cmp eax, 2
            0x77, 0x07,                          // ja default (+12)
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00,  // jmp [eax*4+table]
            0x31, 0xC0, 0xC3,                    // default
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // case0/case2 target
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // case1 target
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 5;
        fact.default_ea = kEntry + 12;
        fact.table_ea = kTable;
        fact.index_reg = 0;
        fact.shape = SwitchShape::DirectDword;
        fact.cases = {{0, kEntry + 15}, {1, kEntry + 21},
                      {2, kEntry + 15}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(r.status == EmitStatus::EmittedAuto && r.spots.empty(),
              "switch direct: emitted auto without spots");
        check(has(r, "switch (static_cast<std::uint32_t>(eax)) {"),
              "switch direct: switch on the index register");
        check(has(r, "case 0x00000000u:") && has(r, "case 0x00000002u:") &&
                  has(r, "case 0x00000001u:"),
              "switch direct: all case labels emitted");
        check(has(r, "default:") && has(r, "rt::manual_trap("),
              "switch direct: default traps loudly");
        const std::string goto_edge = "goto L_0040100F;";
        const std::size_t first = r.definition.find(goto_edge);
        check(first != std::string::npos &&
                  r.definition.find(goto_edge, first + 1) == std::string::npos,
              "switch direct: duplicate target labels share one goto");
        check(!has_spot_at(r, kEntry + 5, Reason::IndirectJump),
              "switch direct: switch site is not an indirect jump spot");
        check(r.indirect_jumps.empty(),
              "switch direct: not reported as an indirect tail jump");
        remember("switch direct", r.definition);
    }

    // 2) ByteMappedDword with r_new != r_old and an intermediate mov.
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xF9, 0x01,                    // cmp ecx, 1
            0x77, 0x13,                          // ja default (+24)
            0x0F, 0xB6, 0x81, 0x00, 0x20, 0x40, 0x00,  // movzx eax, byte[ecx+bt]
            0xBA, 0x18, 0x00, 0x00, 0x00,        // mov edx, 0x18
            0xFF, 0x24, 0x85, 0x04, 0x20, 0x40, 0x00,  // jmp [eax*4+dt]
            0x31, 0xD2, 0xC3,                    // default
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // v=5 target
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // v=2 target
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 17;
        fact.default_ea = kEntry + 24;
        fact.table_ea = kTable + 4;
        fact.byte_table_ea = kTable;
        fact.index_reg = 0;
        fact.shape = SwitchShape::ByteMappedDword;
        fact.cases = {{2, kEntry + 33}, {5, kEntry + 27}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(r.status == EmitStatus::EmittedAuto && r.spots.empty(),
              "switch bytemap: emitted auto without spots");
        check(has(r, "switch (static_cast<std::uint32_t>(eax)) {") &&
                  has(r, "case 0x00000002u:") &&
                  has(r, "case 0x00000005u:"),
              "switch bytemap: switch and mapped case labels");
        check(has(r, "default:") && has(r, "rt::manual_trap("),
              "switch bytemap: default traps loudly");
        remember("switch bytemap", r.definition);
    }

    // 3) ByteMappedDword in-place (r_new == r_old).
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xF9, 0x01,
            0x77, 0x0E,
            0x0F, 0xB6, 0x89, 0x00, 0x20, 0x40, 0x00,
            0xFF, 0x24, 0x8D, 0x04, 0x20, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 12;
        fact.default_ea = kEntry + 19;
        fact.table_ea = kTable + 4;
        fact.byte_table_ea = kTable;
        fact.index_reg = 1;
        fact.shape = SwitchShape::ByteMappedDword;
        fact.cases = {{2, kEntry + 28}, {5, kEntry + 22}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(r.status == EmitStatus::EmittedAuto && r.spots.empty(),
              "switch bytemap in-place: emitted auto");
        check(has(r, "switch (static_cast<std::uint32_t>(ecx)) {") &&
                  has(r, "case 0x00000002u:") &&
                  has(r, "case 0x00000005u:"),
              "switch bytemap in-place: index register and labels");
        remember("switch bytemap inline", r.definition);
    }

    // 4) Direct trampoline jmp in front of the switch jmp.
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xFA, 0x01,
            0x77, 0x09,
            0xEB, 0x00,
            0xFF, 0x24, 0x95, 0x00, 0x20, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 7;
        fact.default_ea = kEntry + 14;
        fact.table_ea = kTable;
        fact.index_reg = 2;
        fact.shape = SwitchShape::DirectDword;
        fact.cases = {{0, kEntry + 17}, {1, kEntry + 23}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(r.status == EmitStatus::EmittedAuto && r.spots.empty(),
              "switch trampoline: emitted auto");
        check(has(r, "switch (static_cast<std::uint32_t>(edx)) {") &&
                  has(r, "case 0x00000000u:") &&
                  has(r, "case 0x00000001u:"),
              "switch trampoline: switch through transparent jmp");
        remember("switch trampoline", r.definition);
    }

    // 5) Negative: a case target that is not a decoded block is rejected and
    //    leaves the historical manual indirect-jump spot.
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xF8, 0x01, 0x77, 0x07,
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 5;
        fact.default_ea = kEntry + 12;
        fact.table_ea = kTable;
        fact.index_reg = 0;
        fact.shape = SwitchShape::DirectDword;
        fact.cases = {{0, kEntry + 15}, {1, kEntry + 0x500}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(has_spot_at(r, kEntry + 5, Reason::IndirectJump) &&
                  !has(r, "switch ("),
              "switch negative missing target: manual indirect jump");
    }

    // 6) Negative: index register mismatch rejects the fact.
    {
        const std::vector<u8> bytes = bytes_of({
            0x83, 0xF8, 0x01, 0x77, 0x07,
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00,
            0x31, 0xC0, 0xC3,
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 5;
        fact.default_ea = kEntry + 12;
        fact.table_ea = kTable;
        fact.index_reg = 1;
        fact.shape = SwitchShape::DirectDword;
        fact.cases = {{0, kEntry + 15}, {1, kEntry + 21}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(has_spot_at(r, kEntry + 5, Reason::IndirectJump) &&
                  !has(r, "switch ("),
              "switch negative index mismatch: manual indirect jump");
    }

    // 7) Pending pushes survive the recognized switch's multi-successor
    //    branch and are consumed independently in every target block.
    {
        const std::vector<u8> bytes = bytes_of({
            0x6A, 0x01,                          // push 1
            0x83, 0xF8, 0x01,                    // cmp eax, 1
            0x77, 0x07,                          // ja default (+14)
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x40, 0x00,  // jmp [eax*4+table]
            0x59, 0x31, 0xC0, 0xC3,              // default: pop ecx; xor eax,eax; ret
            0x59, 0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // case0
            0x59, 0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // case1
        });
        SwitchTableFact fact;
        fact.site_ea = kEntry + 7;
        fact.default_ea = kEntry + 14;
        fact.table_ea = kTable;
        fact.index_reg = 0;
        fact.shape = SwitchShape::DirectDword;
        fact.cases = {{0, kEntry + 18}, {1, kEntry + 25}};
        const EmitResult r =
            emit_switch_bytes(bytes, frameless, abi, {fact});
        check(r.status == EmitStatus::EmittedAuto && r.spots.empty() &&
                  has(r, "switch (static_cast<std::uint32_t>(eax)) {"),
              "switch pending: branch keeps pending stack without spots");
        remember("switch pending", r.definition);
    }
}

void guard_esp_alias_and_save_search_esp_delta() {
    BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const guest_ea callee_ea = 0x00450100;
    auto push_call_rel32 = [](std::vector<u8>& bytes, guest_ea caller_base,
                              guest_ea target) {
        const guest_ea call_ea = caller_base + static_cast<guest_ea>(bytes.size());
        const std::int32_t rel = static_cast<std::int32_t>(target - (call_ea + 5));
        const std::uint32_t u = static_cast<std::uint32_t>(rel);
        bytes.push_back(0xE8);
        bytes.push_back(static_cast<u8>(u & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 8) & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 16) & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 24) & 0xFFu));
    };

    // 1) sub esp, 8; mov eax, esp; mov [eax], ecx; mov [eax+4], edx; call; add esp, 8; ret
    {
        BodyAbiResolution caller_abi = make_abi();
        caller_abi.ecx = true;
        caller_abi.edx = true;
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.cleanup = abi::CleanupOwner::Caller;
        callee_abi.stack_offsets = {0, 4};

        std::vector<u8> bytes = bytes_of({0x83, 0xEC, 0x08, 0x8B, 0xC4, 0x89, 0x08,
                                          0x89, 0x50, 0x04});
        push_call_rel32(bytes, 0x00401000, callee_ea);
        bytes.push_back(0x83);
        bytes.push_back(0xC4);
        bytes.push_back(0x08);
        bytes.push_back(0xC3);

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, frameless, caller_abi, &idx);
        check(res.status == EmitStatus::EmittedAuto &&
                  (!res.whole_reason.has_value() ||
                   *res.whole_reason != Reason::FrameRegisterRead),
              "esp alias normalization: sub esp, 8; mov eax, esp; ...; call emits auto without frame_register_read");
    }

    // 2) sub esp, 8; mov ecx, esp; mov [ecx], eax; call thiscall (fail-closed)
    {
        BodyAbiResolution caller_abi = make_abi();
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.ecx = true;
        callee_abi.cleanup = abi::CleanupOwner::Callee;
        callee_abi.stack_offsets = {0, 4};

        std::vector<u8> bytes = bytes_of({0x83, 0xEC, 0x08, 0x8B, 0xCC, 0x89, 0x01});
        push_call_rel32(bytes, 0x00401000, callee_ea);
        bytes.push_back(0xC3);

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, frameless, caller_abi, &idx);
        check(res.status == EmitStatus::EmittedAuto &&
                  res.definition.find("rt::addr32(frame_buf + ") != std::string::npos,
              "esp slot addr: mov ecx, esp passed to thiscall lowers via frame_base");
    }

    // 2b) sub esp, 10h; mov eax, esp; mov [eax+0..0Ch], ...; push eax; call (guest_fn_0045EC60 shape)
    {
        BodyAbiResolution caller_abi = make_abi();
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.cleanup = abi::CleanupOwner::Caller;
        callee_abi.stack_offsets = {0, 4, 8, 12, 16};

        // sub esp, 0x10; mov eax, esp;
        // mov dword ptr [eax], 1; mov dword ptr [eax+4], 2;
        // mov dword ptr [eax+8], 3; mov dword ptr [eax+0xC], 4;
        // push eax; call callee; add esp, 0x14; ret
        std::vector<u8> bytes = bytes_of({
            0x83, 0xEC, 0x10,
            0x8B, 0xC4,
            0xC7, 0x00, 0x01, 0x00, 0x00, 0x00,
            0xC7, 0x40, 0x04, 0x02, 0x00, 0x00, 0x00,
            0xC7, 0x40, 0x08, 0x03, 0x00, 0x00, 0x00,
            0xC7, 0x40, 0x0C, 0x04, 0x00, 0x00, 0x00,
            0x50,
        });
        push_call_rel32(bytes, 0x00401000, callee_ea);
        bytes.insert(bytes.end(), {0x83, 0xC4, 0x14, 0xC3});

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, frameless, caller_abi, &idx);
        check(res.status != EmitStatus::ManualFunction &&
                  !has_spot(res, Reason::FrameRegisterRead) &&
                  res.definition.find("rt::addr32(frame_buf + ") != std::string::npos,
              "esp slot addr: sub esp, 10h; mov eax, esp; push eax; call lowers without frame_register_read");
    }

    // 2c) sub esp, 1Ch; mov ecx, esp; mov [ecx], eax; call thiscall (sub_45FF00 shape)
    {
        BodyAbiResolution caller_abi = make_abi();
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.ecx = true;
        callee_abi.cleanup = abi::CleanupOwner::Callee;
        callee_abi.stack_offsets = {};

        // sub esp, 0x1C; mov ecx, esp; mov [ecx], eax; call thiscall; add esp, 0x1C; ret
        std::vector<u8> bytes = bytes_of({0x83, 0xEC, 0x1C, 0x8B, 0xCC, 0x89, 0x01});
        push_call_rel32(bytes, 0x00401000, callee_ea);
        bytes.insert(bytes.end(), {0x83, 0xC4, 0x1C, 0xC3});

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, frameless, caller_abi, &idx);
        check(res.status == EmitStatus::EmittedAuto &&
                  res.definition.find("rt::addr32(frame_buf + ") != std::string::npos,
              "esp slot addr: sub esp, 1Ch; mov ecx, esp; call thiscall lowers without frame_register_read");
    }

    // 3) push esi; push edi; push eax; call cdecl_1arg; add esp, 4; pop edi; pop esi; ret
    {
        BodyAbiResolution caller_abi = make_abi();
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.cleanup = abi::CleanupOwner::Caller;
        callee_abi.stack_offsets = {0};

        std::vector<u8> bytes = bytes_of({0x56, 0x57, 0x50});
        push_call_rel32(bytes, 0x00401000, callee_ea);
        bytes.push_back(0x83);
        bytes.push_back(0xC4);
        bytes.push_back(0x04);
        bytes.push_back(0x5F);
        bytes.push_back(0x5E);
        bytes.push_back(0xC3);

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{callee_ea, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, frameless, caller_abi, &idx);
        check(!has_spot(res, Reason::PopWithoutPush),
              "save_search esp delta: push esi/edi + call cdecl + add esp, 4 + pop edi/esi has no pop_without_push");
    }
}

void guard_x87_ftst_fxam() {
    const std::vector<u8> bytes = {
        0xD9, 0xEE,  // fldz
        0xD9, 0xE4,  // ftst
        0xD9, 0xE5,  // fxam
        0xDD, 0xD8,  // fstp st(0)
        0xC3,        // ret
    };
    BodyAbiFacts frameless;
    BodyAbiResolution abi;
    abi.generated = true;
    abi.cleanup = CleanupOwner::Caller;
    abi.return_kind = ReturnKind::Void;
    const EmitResult res = emit_bytes(bytes, frameless, abi);
    check(res.spots.empty(),
          "x87 ftst/fxam: lowered natively without manual spots");
    check(res.definition.find("std::fpclassify") != std::string::npos &&
              res.definition.find("std::signbit") != std::string::npos,
          "x87 ftst/fxam: emitted fxam classification");
}

void guard_frameless_ebp_mem_write_save_restore() {
    const std::vector<u8> bytes = {
        0x56,              // push esi
        0x89, 0x45, 0x04,  // mov [ebp+4], eax (frameless EBP as GP pointer)
        0x5E,              // pop esi
        0xC3,              // ret
    };
    BodyAbiFacts frameless;
    BodyAbiResolution abi;
    abi.generated = true;
    abi.cleanup = CleanupOwner::Caller;
    abi.return_kind = ReturnKind::Void;
    abi.eax = true;
    const EmitResult res = emit_bytes(bytes, frameless, abi);
    check(!has_spot(res, Reason::PopWithoutPush),
          "frameless ebp mem write: does not clobber save slot");
}

void guard_zero_slot_st0_surplus() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const guest_ea kHelper = 0x00401100u;
    const guest_ea kOuter = 0x00401200u;

    BodyAbiResolution helper_abi = make_abi();
    helper_abi.cleanup = CleanupOwner::Caller;
    helper_abi.ret_imm_bytes = 0;
    helper_abi.st0 = true;
    helper_abi.st0_inputs = 1;
    helper_abi.return_kind = ReturnKind::U32;

    BodyAbiResolution outer_abi = make_abi();
    outer_abi.cleanup = CleanupOwner::Callee;
    outer_abi.ret_imm_bytes = 8;
    for (u32 k = 0; k < 2; ++k) {
        BodyStackArg arg;
        arg.stack_off = k * 4u;
        arg.width_bits = 32;
        outer_abi.stack_params.push_back(arg);
        outer_abi.stack_offsets.push_back(k * 4u);
    }

    std::vector<EmitAbiEntry> entries;
    {
        EmitAbiEntry e;
        e.ea = kHelper;
        e.symbol = "fn_helper";
        e.abi = &helper_abi;
        entries.push_back(e);
    }
    {
        EmitAbiEntry e;
        e.ea = kOuter;
        e.symbol = "fn_outer";
        e.abi = &outer_abi;
        entries.push_back(e);
    }
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(entries.data(), entries.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());

    const auto call_direct = [](std::vector<u8>& code, guest_ea target) {
        const guest_ea next =
            kEntry + static_cast<guest_ea>(code.size()) + 5;
        const u32 rel = static_cast<u32>(target - next);
        code.push_back(0xE8);
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };

    // Outer push, fldz (st0 depth=1), call 0-slot st0-input helper, push eax,
    // call 2-slot outer callee.
    std::vector<u8> code;
    code.push_back(0x6A);
    code.push_back(0x2A);  // push 0x2a
    code.push_back(0xD9);
    code.push_back(0xEE);  // fldz
    call_direct(code, kHelper);
    code.push_back(0x50);  // push eax
    call_direct(code, kOuter);
    code.push_back(0xC3);  // ret

    const EmitResult r = emit_bytes(code, frameless, caller, &index);
    check(r.status == EmitStatus::EmittedAuto,
          "zero-slot st0 surplus: emitted auto without manual spots");
    check((r.definition.find("fn_helper") != std::string::npos ||
           r.definition.find("401100") != std::string::npos) &&
              (r.definition.find("fn_outer") != std::string::npos ||
               r.definition.find("401200") != std::string::npos),
          "zero-slot st0 surplus: both calls emitted");
    remember("zero-slot st0 surplus", r.definition);
}

void guard_delayed_save_with_arg_push() {
    // Delayed callee-saved `push edi` followed by an argument `push edi`
    // before a callee-cleanup call, then `pop edi` restore.
    const guest_ea callee_ea = 0x00402000u;
    std::vector<u8> bytes;
    auto emit_u8 = [&](u8 v) { bytes.push_back(v); };
    auto emit_i32 = [&](std::int32_t v) {
        const u32 u = static_cast<u32>(v);
        bytes.push_back(static_cast<u8>(u & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 8) & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 16) & 0xFFu));
        bytes.push_back(static_cast<u8>((u >> 24) & 0xFFu));
    };
    emit_u8(0x53u);                                  // push ebx
    emit_u8(0x56u);                                  // push esi
    emit_u8(0x85u); emit_u8(0xC9u);                  // test ecx, ecx
    emit_u8(0x74u); emit_u8(0x02u);                  // jz +2
    emit_u8(0x8Bu); emit_u8(0xF1u);                  // mov esi, ecx
    emit_u8(0x57u);                                  // push edi (delayed save)
    emit_u8(0x57u);                                  // push edi (arg push)
    emit_u8(0x8Bu); emit_u8(0xCEu);                  // mov ecx, esi
    emit_u8(0xE8u);                                  // call callee_ea
    const guest_ea call_next_ea =
        kEntry + static_cast<guest_ea>(bytes.size() + 4);
    emit_i32(static_cast<std::int32_t>(callee_ea - call_next_ea));
    emit_u8(0x5Fu);                                  // pop edi
    emit_u8(0x5Eu);                                  // pop esi
    emit_u8(0x5Bu);                                  // pop ebx
    emit_u8(0xC3u);                                  // ret

    BodyAbiResolution callee_abi = make_abi();
    callee_abi.generated = true;
    callee_abi.cleanup = CleanupOwner::Callee;
    callee_abi.ret_imm_bytes = 4;
    callee_abi.ecx = true;
    callee_abi.stack_params.push_back(BodyStackArg{0, 32, false});
    callee_abi.stack_offsets.push_back(0);
    std::vector<EmitAbiEntry> entries;
    EmitAbiEntry e;
    e.ea = callee_ea;
    e.symbol = "fn_callee";
    e.abi = &callee_abi;
    entries.push_back(e);
    std::vector<EmitImportThunk> imports;
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(entries.data(), entries.size());
    index.imports =
        std::span<const EmitImportThunk>(imports.data(), imports.size());

    BodyAbiResolution caller_abi = make_abi();
    caller_abi.generated = true;
    caller_abi.ecx = true;
    const EmitResult r = emit_bytes(
        bytes, make_facts(BodyFrameKind::Frameless), caller_abi, &index);
    check(r.status == EmitStatus::EmittedAuto,
          "delayed_save_with_arg_push: emitted_auto");
    check(r.definition.find("402000") != std::string::npos,
          "delayed_save_with_arg_push: call arg lowered");
    remember("delayed_save_with_arg_push", r.definition);
}

void guard_save_push_before_live_typed_call() {
    // push edi (save_like); push 0x11; call 0x00402000 (1 stack arg, stdcall);
    // pop edi; ret
    const std::vector<u8> bytes = {
        0x57,                          // push edi
        0x6A, 0x11,                    // push 0x11
        0xE8, 0xF4, 0x0F, 0x00, 0x00,  // call 0x00402000 (from 0x00401003 + 5 = 0x00401008 + 0x0ff4 = 0x00401ffc? wait: 0x00401000: 57 (1), 6A 11 (2) -> call at 0x00401003, next=0x00401008, target=0x00402000 => rel = 0x0FF8)
        0x5F,                          // pop edi
        0xC3,                          // ret
    };
    // Fix rel32: 0x00402000 - 0x00401008 = 0x00000FF8
    std::vector<u8> fixed = bytes;
    fixed[4] = 0xF8;

    BodyAbiResolution callee = make_abi();
    callee.generated = true;
    callee.cleanup = CleanupOwner::Callee;
    callee.ret_imm_bytes = 4;
    callee.stack_offsets = {0};
    BodyStackArg arg;
    arg.stack_off = 0;
    arg.width_bits = 32;
    callee.stack_params = {arg};
    const std::vector<EmitAbiEntry> entries = {{0x00402000u, &callee, false}};
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(entries.data(), entries.size());

    BodyAbiResolution caller_abi = make_abi();
    caller_abi.generated = true;
    const EmitResult r = emit_bytes(
        fixed, make_facts(BodyFrameKind::Frameless), caller_abi, &index);
    check(r.status == EmitStatus::EmittedAuto,
          "save_push_before_live_typed_call: emitted_auto");
    check(r.definition.find("guest_fn_00402000(") != std::string::npos,
          "save_push_before_live_typed_call: call lowered");
    check(r.definition.find("pending snapshot not materialized") ==
              std::string::npos,
          "save_push_before_live_typed_call: no unmaterialized snapshot");
    remember("save_push_before_live_typed_call", r.definition);
}

void guard_alloca_probe_lowering() {
    // 1. Static __alloca_probe (0x004E7480): mov eax, 0x10020; call 0x004E7480;
    //    mov dword ptr [ebp-0x10020], 1; mov eax, [ebp-0x10020]; leave; ret
    //    call rel32 = 0x004E7480 - (0x00401000 + 13) = 0x000E6473
    const BodyAbiFacts standard = make_facts(BodyFrameKind::StandardEbp);
    auto push_rel32 = [](std::vector<u8>& code, guest_ea target) {
        const std::uint32_t next_ea =
            kEntry + static_cast<std::uint32_t>(code.size()) + 4u;
        const std::uint32_t rel = target - next_ea;
        code.push_back(static_cast<u8>(rel & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
        code.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    };
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5, 0xB8, 0x20, 0x00, 0x01, 0x00, 0xE8,
        };
        push_rel32(code, 0x004E7480u);
        const std::vector<u8> tail = {
            0xC6, 0x85, 0xE0, 0xFF, 0xFE, 0xFF, 0x01,
            0x8B, 0x85, 0xE0, 0xFF, 0xFE, 0xFF,
            0xC9, 0xC3,
        };
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, standard, make_abi());
        check(r.status == EmitStatus::EmittedAuto,
              "static __alloca_probe: EmittedAuto");
        check(r.definition.find("manual_trap") == std::string::npos,
              "static __alloca_probe: no manual_trap");
        remember("static_alloca_probe", r.definition);
    }
    // 2. Dynamic __alloca_probe_16 (0x004EEB20): push ebp; mov ebp, esp; push edi;
    //    mov eax, 64; call 0x004EEB20; mov edi, esp; mov eax, edi; pop edi; pop ebp; ret
    {
        std::vector<u8> code = {
            0x55, 0x89, 0xE5, 0x57,
            0xB8, 0x40, 0x00, 0x00, 0x00,
            0xE8,
        };
        push_rel32(code, 0x004EEB20u);
        const std::vector<u8> tail = {
            0x89, 0xE7,
            0x89, 0xF8,
            0x5F, 0x5D, 0xC3,
        };
        code.insert(code.end(), tail.begin(), tail.end());
        const EmitResult r = emit_bytes(code, standard, make_abi());
        check(r.status == EmitStatus::EmittedAuto,
              "dynamic __alloca_probe_16: EmittedAuto");
        check(r.definition.find("frame_scope.alloca_16(") != std::string::npos,
              "dynamic __alloca_probe_16: emits frame_scope.alloca_16");
        check(r.definition.find("dyn_esp") != std::string::npos,
              "dynamic __alloca_probe_16: lowers mov edi, esp to dyn_esp");
        remember("dynamic_alloca_probe_16", r.definition);
    }
}

void guard_esp_slot_multi_and_placement_new() {
    constexpr guest_ea kCallee5 = 0x00450100u;
    constexpr guest_ea kCallee4 = 0x00450200u;
    constexpr guest_ea kCtor1 = 0x00450300u;
    constexpr guest_ea kOuter7 = 0x00450400u;

    std::deque<BodyAbiResolution> res_pool;
    std::vector<EmitAbiEntry> abis;
    std::vector<EmitCodeRange> ranges;
    auto add_abi = [&](guest_ea ea, std::size_t stack_slots,
                       std::uint16_t ret_pop) {
        BodyAbiResolution r = make_abi();
        r.cleanup = CleanupOwner::Callee;
        r.ret_imm_bytes = ret_pop;
        for (std::size_t k = 0; k < stack_slots; ++k) {
            const u32 off = static_cast<u32>(k * 4);
            BodyStackArg arg{};
            arg.stack_off = off;
            arg.width_bits = 32;
            r.stack_params.push_back(arg);
            r.stack_offsets.push_back(off);
        }
        res_pool.push_back(std::move(r));
        EmitAbiEntry e{};
        e.ea = ea;
        e.symbol = "callee_" + std::to_string(stack_slots);
        e.abi = &res_pool.back();
        abis.push_back(std::move(e));
        ranges.push_back({ea, ea + 0x10});
    };
    add_abi(kCallee5, 5, 20);
    add_abi(kCallee4, 4, 16);
    add_abi(kCtor1, 1, 4);
    add_abi(kOuter7, 7, 28);
    BodyAbiFacts facts{};
    facts.frame = BodyFrameKind::StandardEbp;
    facts.frame_recognized = true;
    EmitIndex idx{abis};
    EmitTargetIndex target_idx{};
    target_idx.code_ranges = ranges;

    // 2) sub esp, 8; mov edi, esp; sub esp, 8; mov edi, esp; call kCallee4; ret
    {
        // sub esp, 8: 83 EC 08; mov edi, esp: 89 E7
        std::vector<std::uint8_t> bytes = {
            0x55, 0x8B, 0xEC,
            0x83, 0xEC, 0x08, 0x89, 0xE7,
            0x83, 0xEC, 0x08, 0x89, 0xE7};
        const std::uint32_t rel =
            static_cast<std::uint32_t>(kCallee4 - (kEntry + bytes.size() + 5));
        bytes.push_back(0xE8);
        bytes.push_back(static_cast<std::uint8_t>(rel & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel >> 8) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel >> 16) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel >> 24) & 0xFFu));
        bytes.push_back(0x5D);
        bytes.push_back(0xC3);

        const EmitResult r =
            emit_bytes(bytes, facts, make_abi(), &idx, false, true, {}, {}, &target_idx);
        require_no_manual(r, "consecutive sub esp slots");
        check(r.definition.find("00450200(") != std::string::npos,
              "consecutive sub esp slots: emits callee_4");
        remember("consecutive sub esp slots", r.definition);
    }

    // 3) sub esp, 0x1C; mov ecx, esp; push 1; call kCtor1; call kOuter7; ret
    {
        // sub esp, 0x1C: 83 EC 1C
        // mov ecx, esp: 89 E1
        // push 1: 6A 01
        // call kCtor1
        // call kOuter7
        // ret: C3
        std::vector<std::uint8_t> bytes = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x89, 0xE1, 0x6A, 0x01};
        const std::uint32_t rel_ctor =
            static_cast<std::uint32_t>(kCtor1 - (kEntry + bytes.size() + 5));
        bytes.push_back(0xE8);
        bytes.push_back(static_cast<std::uint8_t>(rel_ctor & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_ctor >> 8) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_ctor >> 16) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_ctor >> 24) & 0xFFu));
        const std::uint32_t rel_outer =
            static_cast<std::uint32_t>(kOuter7 - (kEntry + bytes.size() + 5));
        bytes.push_back(0xE8);
        bytes.push_back(static_cast<std::uint8_t>(rel_outer & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_outer >> 8) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_outer >> 16) & 0xFFu));
        bytes.push_back(static_cast<std::uint8_t>((rel_outer >> 24) & 0xFFu));
        bytes.push_back(0x5D);
        bytes.push_back(0xC3);

        const EmitResult r =
            emit_bytes(bytes, facts, make_abi(), &idx, false, true, {}, {}, &target_idx);
        require_no_manual(r, "placement-new across inner ctor call");
        check(r.definition.find("00450300(") != std::string::npos &&
                  r.definition.find("00450400(") != std::string::npos,
              "placement-new across inner ctor call: emits both ctor and outer");
        remember("placement-new across inner ctor call", r.definition);
    }
}

void guard_esp_slot_cross_block() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    constexpr guest_ea kCallee4 = 0x00450200u;
    BodyAbiResolution c_abi = make_abi();
    c_abi.cleanup = CleanupOwner::Callee;
    c_abi.ret_imm_bytes = 16;
    for (std::size_t k = 0; k < 4; ++k) {
        const u32 off = static_cast<u32>(k * 4);
        BodyStackArg arg{};
        arg.stack_off = off;
        arg.width_bits = 32;
        c_abi.stack_params.push_back(arg);
        c_abi.stack_offsets.push_back(off);
    }
    EmitAbiEntry e{};
    e.ea = kCallee4;
    e.symbol = "callee_4";
    e.abi = &c_abi;
    std::vector<EmitAbiEntry> abis{e};
    EmitIndex index{abis};

    const std::int32_t call_rel =
        static_cast<std::int32_t>(kCallee4 - (kEntry + 18));
    std::vector<u8> code = {
        0x55, 0x89, 0xE5,                   // push ebp; mov ebp, esp
        0x83, 0xEC, 0x10,                   // sub esp, 0x10
        0x83, 0xF8, 0x00,                   // cmp eax, 0
        0x74, 0x00,                         // je L1 (+0)
        0x89, 0xE0,                         // L1: mov eax, esp
        0xE8,                               // call callee_4
        static_cast<u8>(call_rel & 0xFF),
        static_cast<u8>((call_rel >> 8) & 0xFF),
        static_cast<u8>((call_rel >> 16) & 0xFF),
        static_cast<u8>((call_rel >> 24) & 0xFF),
        0xC9, 0xC3,                         // leave; ret
    };
    const EmitResult res = emit_bytes(code, facts, abi, &index);
    check(res.status == EmitStatus::EmittedAuto,
          "esp_slot_cross_block: emitted auto");
    check(res.spots.empty(), "esp_slot_cross_block: no manual spots");
}

void guard_dyn_alloca_cross_jump() {
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    constexpr guest_ea kProbe = 0x004EEB20u;
    const std::int32_t call_rel =
        static_cast<std::int32_t>(kProbe - (kEntry + 13));
    std::vector<u8> code = {
        0x55, 0x89, 0xE5,                   // push ebp; mov ebp, esp
        0xB8, 0x20, 0x00, 0x00, 0x00,       // mov eax, 0x20
        0xE8,                               // call __alloca_probe_16
        static_cast<u8>(call_rel & 0xFF),
        static_cast<u8>((call_rel >> 8) & 0xFF),
        static_cast<u8>((call_rel >> 16) & 0xFF),
        static_cast<u8>((call_rel >> 24) & 0xFF),
        0xEB, 0x00,                         // jmp L1 (+0)
        0x89, 0xE7,                         // L1: mov edi, esp
        0xC9, 0xC3,                         // leave; ret
    };
    const EmitResult res = emit_bytes(code, facts, abi);
    check(res.status == EmitStatus::EmittedAuto,
          "dyn_alloca_cross_jump: emitted auto");
    check(res.spots.empty(), "dyn_alloca_cross_jump: no manual spots");
}

void guard_esp_slot_with_surrounding_pushes() {
    // Regression: compute_push_usage() second pass must also append EspSlot
    // refs for structural sub esp, imm, otherwise surrounding pushes are not
    // marked push_needed_ and emit_direct_call fails with
    // "internal: pending snapshot not materialized".
    constexpr guest_ea kCallee11 = 0x00450500u;
    constexpr guest_ea kFn = 0x00401000u;

    BodyAbiResolution r = make_abi();
    r.cleanup = CleanupOwner::Callee;
    r.ret_imm_bytes = 44;
    for (std::size_t k = 0; k < 11; ++k) {
        const u32 off = static_cast<u32>(k * 4);
        BodyStackArg arg{};
        arg.stack_off = off;
        arg.width_bits = 32;
        r.stack_params.push_back(arg);
        r.stack_offsets.push_back(off);
    }
    EmitAbiEntry e{};
    e.ea = kCallee11;
    e.symbol = "callee_11";
    e.abi = &r;
    std::vector<EmitAbiEntry> abis{e};
    std::vector<EmitCodeRange> ranges{{kCallee11, kCallee11 + 0x10}};
    BodyAbiFacts facts{};

    // push 1; sub esp, 0x10; mov eax, esp;
    // push 1; sub esp, 0x10; mov eax, esp;
    // push 0; call kCallee11; ret
    std::vector<u8> bytes = {
        0x6A, 0x01,              // push 1
        0x83, 0xEC, 0x10,        // sub esp, 0x10
        0x8B, 0xC4,              // mov eax, esp
        0x6A, 0x01,              // push 1
        0x83, 0xEC, 0x10,        // sub esp, 0x10
        0x8B, 0xC4,              // mov eax, esp
        0x6A, 0x00,              // push 0
        0xE8, 0x00, 0x00, 0x00, 0x00,  // call kCallee11
        0xC3                     // ret
    };
    const std::size_t call_off = 16;
    const std::int32_t rel =
        static_cast<std::int32_t>(kCallee11) -
        static_cast<std::int32_t>(kFn + call_off + 5);
    std::memcpy(bytes.data() + call_off + 1, &rel, 4);

    EmitIndex idx{};
    idx.abis = abis;
    const EmitResult res = emit_bytes(bytes, facts, make_abi(), &idx);
    require_no_manual(res, "esp_slot_with_surrounding_pushes");
}

void guard_esp_slot_diamond_join() {
    constexpr guest_ea kEntry = 0x00401000;
    constexpr guest_ea kCallee6 = 0x00450500;
    BodyAbiResolution callee_abi = make_abi();
    callee_abi.cleanup = abi::CleanupOwner::Callee;
    callee_abi.stack_offsets = {0, 4, 8, 12, 16, 20};
    const std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{kCallee6, &callee_abi, false},
    };
    EmitIndex idx;
    idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());

    BodyAbiFacts facts;
    facts.frame = abi::BodyFrameKind::Frameless;

    // test eax, eax; jz +10 (to branch 2)
    // branch 1: push ebx; sub esp, 10h; mov eax, esp; push 24h; jmp +8 (to L_join)
    // branch 2: push ecx; sub esp, 10h; mov eax, esp; push 25h
    // L_join: mov [eax], edx; call kCallee6; ret
    std::vector<u8> bytes = {
        0x85, 0xC0, 0x74, 0x0A,
        0x53, 0x83, 0xEC, 0x10, 0x8B, 0xC4, 0x6A, 0x24, 0xEB, 0x08,
        0x51, 0x83, 0xEC, 0x10, 0x8B, 0xC4, 0x6A, 0x25,
        0x89, 0x10,
    };
    const std::uint32_t rel =
        static_cast<std::uint32_t>(kCallee6 - (kEntry + bytes.size() + 5));
    bytes.push_back(0xE8);
    bytes.push_back(static_cast<u8>(rel & 0xFFu));
    bytes.push_back(static_cast<u8>((rel >> 8) & 0xFFu));
    bytes.push_back(static_cast<u8>((rel >> 16) & 0xFFu));
    bytes.push_back(static_cast<u8>((rel >> 24) & 0xFFu));
    bytes.push_back(0xC3);

    const EmitResult r = emit_bytes(bytes, facts, make_abi(), &idx);
    require_no_manual(r, "esp slot diamond join");
    const std::size_t wr_pos = r.definition.find("rt::wr32(");
    const std::size_t call_pos = r.definition.find("450500");
    const std::size_t rd_pos = r.definition.find("rt::rd32(", wr_pos == std::string::npos ? 0 : wr_pos);
    const bool ok = wr_pos != std::string::npos && call_pos != std::string::npos &&
                    rd_pos != std::string::npos && wr_pos < rd_pos && wr_pos < call_pos;
    if (!ok) {
        std::printf("wr=%zu call=%zu rd=%zu\n%s\n", wr_pos, call_pos, rd_pos,
                    r.definition.c_str());
    }
    check(ok, "esp slot diamond join: lazy rt::rd32 after mov [eax], edx");
    remember("esp slot diamond join", r.definition);
}

void guard_esp_slot_diamond_join_mov_esp() {
    // StandardEbp:
    //   push ebp; mov ebp, esp
    //   test ecx, ecx; jz else
    //   sub esp, 0x10; jmp join
    // else:
    //   sub esp, 0x10
    // join:
    //   mov eax, esp; mov [eax], edx; call callee_4; leave; ret
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.ecx = true;
    abi.edx = true;
    std::vector<std::uint8_t> bytes = {
        0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
        0x85, 0xC9,                    // test ecx, ecx
        0x74, 0x05,                    // jz +5 -> else
        0x83, 0xEC, 0x10,              // sub esp, 0x10
        0xEB, 0x03,                    // jmp +3 -> join
        0x83, 0xEC, 0x10,              // else: sub esp, 0x10
        0x89, 0xE0,                    // join: mov eax, esp
        0x89, 0x10,                    // mov [eax], edx
        0xE8, 0x00, 0x00, 0x00, 0x00,  // call callee_4
        0xC9, 0xC3                     // leave; ret
    };
    const std::size_t call_imm_off = 20;
    const guest_ea fn_ea = 0x00401000u;
    const guest_ea callee_ea = 0x00450500u;
    const std::int32_t rel = static_cast<std::int32_t>(
        callee_ea - (fn_ea + static_cast<guest_ea>(call_imm_off + 4)));
    std::memcpy(&bytes[call_imm_off], &rel, 4);

    BodyAbiResolution callee_abi = make_abi();
    callee_abi.cleanup = abi::CleanupOwner::Callee;
    callee_abi.stack_offsets = {0, 4, 8, 12};
    const std::vector<EmitAbiEntry> abis = {
        EmitAbiEntry{callee_ea, &callee_abi, false},
    };
    EmitIndex index;
    index.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());

    const EmitResult res = emit_bytes(bytes, facts, abi, &index);
    check(res.status == EmitStatus::EmittedAuto,
          "esp_slot diamond join mov eax, esp -> emitted_auto");
    check(res.definition.find("rt::addr32(frame_buf") != std::string::npos ||
              res.definition.find("rt::frame_base()") != std::string::npos,
          "esp_slot diamond join uses frame_base");
    remember("esp_slot_diamond_join_mov_esp", res.definition);
}

void guard_esp_slot_unaligned_sub_esp() {
    // StandardEbp:
    //   push ebp; mov ebp, esp
    //   sub esp, 13; mov eax, esp
    //   leave; ret
    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    const std::vector<std::uint8_t> bytes = {
        0x55, 0x89, 0xE5,                    // push ebp; mov ebp, esp
        0xBA, 0x01, 0x00, 0x00, 0x00,        // mov edx, 1
        0x83, 0xEC, 0x0D,                    // sub esp, 13
        0x89, 0xE0,                          // mov eax, esp
        0xC9, 0xC3                           // leave; ret
    };
    const EmitResult res = emit_bytes(bytes, facts, abi);
    check(res.status == EmitStatus::EmittedAuto,
          "unaligned sub esp, 13; mov eax, esp -> emitted_auto");
    check(res.definition.find("rt::addr32(frame_buf") != std::string::npos ||
              res.definition.find("rt::frame_base()") != std::string::npos,
          "unaligned sub esp, 13 uses frame_base");
    remember("esp_slot_unaligned_sub_esp", res.definition);
}

void guard_shrink_wrapped_callee_save_all_paths_agree() {
    // Shrink-wrapped callee-saved push esi / pop esi with an early-return
    // path that skips both, and a main path that merges two branches before
    // pop esi; ret.
    std::vector<std::uint8_t> bytes;
    // 0x00: push ebp; mov ebp, esp (55 89 E5)
    // 0x03: test eax, eax (85 C0)
    // 0x05: jz +0x0E (74 0E -> 0x15, early return)
    // 0x07: push esi (56)
    // 0x08: test eax, 1 (A9 01 00 00 00)
    // 0x0D: jz +0x05 (74 05 -> 0x14)
    // 0x0F: mov esi, 1 (BE 01 00 00 00)
    // 0x14: pop esi (5E)
    // 0x15: xor eax, eax (31 C0)
    // 0x17: pop ebp (5D)
    // 0x18: ret (C3)
    bytes.clear();
    bytes.insert(bytes.end(), {0x55, 0x89, 0xE5});
    bytes.insert(bytes.end(), {0x85, 0xC0});
    bytes.insert(bytes.end(), {0x74, 0x0E});
    bytes.push_back(0x56);
    bytes.insert(bytes.end(), {0xA9, 0x01, 0x00, 0x00, 0x00});
    bytes.insert(bytes.end(), {0x74, 0x05});
    bytes.insert(bytes.end(), {0xBE, 0x01, 0x00, 0x00, 0x00});
    bytes.push_back(0x5E);
    bytes.insert(bytes.end(), {0x31, 0xC0});
    bytes.push_back(0x5D);
    bytes.push_back(0xC3);

    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    const EmitResult res = emit_bytes(bytes, facts, abi);
    check(res.status == EmitStatus::EmittedAuto,
          "shrink_wrapped_callee_save_all_paths_agree -> emitted_auto");
    check(res.definition.find("pop_without_push") == std::string::npos,
          "shrink_wrapped_callee_save_all_paths_agree: no pop_without_push");
    check(res.definition.find("push_cross_block") == std::string::npos,
          "shrink_wrapped_callee_save_all_paths_agree: no push_cross_block");
}

void guard_shrink_wrapped_callee_save_with_indirect_override() {
    // Shrink-wrapped push ebx; push esi ... call [edx] (explicit override
    // with 0 stack args) ... pop esi; pop ebx; ret, with an early return
    // skipping both push and pop and a branch bypassing the call.
    // 0x00: push ebp; mov ebp, esp (55 89 E5)
    // 0x03: test eax, eax (85 C0)
    // 0x05: jz +0x0C (74 0C -> 0x13, early return)
    // 0x07: push ebx (53)
    // 0x08: push esi (56)
    // 0x09: test ecx, ecx (85 C9)
    // 0x0B: jz +0x04 (74 04 -> 0x11, skip call)
    // 0x0D: mov edx, [ecx] (8B 11)
    // 0x0F: call dword ptr [edx] (FF 12)
    // 0x11: pop esi (5E)
    // 0x12: pop ebx (5B)
    // 0x13: xor eax, eax (31 C0)
    // 0x15: pop ebp (5D)
    // 0x16: ret (C3)
    std::vector<std::uint8_t> bytes;
    bytes.insert(bytes.end(), {0x55, 0x89, 0xE5});
    bytes.insert(bytes.end(), {0x85, 0xC0});
    bytes.insert(bytes.end(), {0x74, 0x0C});
    bytes.push_back(0x53);
    bytes.push_back(0x56);
    bytes.insert(bytes.end(), {0x85, 0xC9});
    bytes.insert(bytes.end(), {0x74, 0x04});
    bytes.insert(bytes.end(), {0x8B, 0x11});
    bytes.insert(bytes.end(), {0xFF, 0x12});
    bytes.push_back(0x5E);
    bytes.push_back(0x5B);
    bytes.insert(bytes.end(), {0x31, 0xC0});
    bytes.push_back(0x5D);
    bytes.push_back(0xC3);

    IndirectOverride ov;
    ov.call_ea = kEntry + 0x0Fu;
    ov.ecx = true;
    ov.stack_args = 0;
    ov.note = "shrink-wrap indirect override";

    BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    const EmitResult res =
        emit_bytes(bytes, facts, abi, nullptr, false, true,
                   std::span<const IndirectOverride>(&ov, 1));
    check(res.status == EmitStatus::EmittedAuto,
          "shrink_wrapped_callee_save_with_indirect_override -> emitted_auto");
    check(res.definition.find("pop_without_push") == std::string::npos,
          "shrink_wrapped_callee_save_with_indirect_override: no pop_without_push");
    check(res.definition.find("push_cross_block") == std::string::npos,
          "shrink_wrapped_callee_save_with_indirect_override: no push_cross_block");
    check(res.definition.find("manual_trap") == std::string::npos,
          "shrink_wrapped_callee_save_with_indirect_override: no manual_trap");
}

void guard_shrink_wrapped_callee_save_overridden_arg_and_join() {
    // 1) Callee-saved GPR pushed as stack argument to an overridden indirect
    //    call (sub_49E390 shape):
    //    0x00: push ebp; mov ebp, esp (55 89 E5)
    //    0x03: push ebx (53)
    //    0x04: push esi (56)
    //    0x05: cmp eax, 0 (83 F8 00)
    //    0x08: je +0x03 (74 03 -> 0x0D)
    //    0x0A: push esi (56)
    //    0x0B: call dword ptr [edx] (FF 12) ; override stack_args=1
    //    0x0D: pop esi (5E)
    //    0x0E: pop ebx (5B)
    //    0x0F: pop ebp (5D)
    //    0x10: ret (C3)
    {
        const std::vector<std::uint8_t> bytes = {
            0x55, 0x89, 0xE5, 0x53, 0x56, 0x83, 0xF8, 0x00, 0x74, 0x03,
            0x56, 0xFF, 0x12, 0x5E, 0x5B, 0x5D, 0xC3};
        IndirectOverride ov;
        ov.call_ea = kEntry + 0x0Bu;
        ov.ecx = false;
        ov.stack_args = 1;
        ov.note = "shrink-wrap callee-saved arg push";

        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        const EmitResult res =
            emit_bytes(bytes, facts, abi, nullptr, false, true,
                       std::span<const IndirectOverride>(&ov, 1));
        check(res.status == EmitStatus::EmittedAuto,
              "shrink_wrapped_overridden_callee_save_arg -> emitted_auto");
        check(res.definition.find("pop_without_push") == std::string::npos,
              "shrink_wrapped_overridden_callee_save_arg: no pop_without_push");
        check(res.definition.find("push_cross_block") == std::string::npos,
              "shrink_wrapped_overridden_callee_save_arg: no push_cross_block");
        check(res.definition.find("manual_trap") == std::string::npos,
              "shrink_wrapped_overridden_callee_save_arg: no manual_trap");
    }

    // 2) Branch-join of two different non-save arg pushes before an overridden
    //    indirect call (ShrinkSlot::operator== ignores push_index/reg when
    //    !valid):
    //    0x00: push ebp; mov ebp, esp (55 89 E5)
    //    0x03: push ebx (53)
    //    0x04: push esi (56)
    //    0x05: test eax, eax (85 C0)
    //    0x07: jz +0x03 (74 03 -> 0x0C)
    //    0x09: push eax (50)
    //    0x0A: jmp +0x01 (EB 01 -> 0x0D)
    //    0x0C: push ecx (51)
    //    0x0D: call dword ptr [edx] (FF 12) ; override stack_args=1
    //    0x0F: pop esi (5E)
    //    0x10: pop ebx (5B)
    //    0x11: pop ebp (5D)
    //    0x12: ret (C3)
    {
        const std::vector<std::uint8_t> bytes = {
            0x55, 0x89, 0xE5, 0x53, 0x56, 0x85, 0xC0, 0x74, 0x03, 0x50,
            0xEB, 0x01, 0x51, 0xFF, 0x12, 0x5E, 0x5B, 0x5D, 0xC3};
        IndirectOverride ov;
        ov.call_ea = kEntry + 0x0Du;
        ov.ecx = false;
        ov.stack_args = 1;
        ov.note = "shrink-wrap non-save arg push join";

        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        const EmitResult res =
            emit_bytes(bytes, facts, abi, nullptr, false, true,
                       std::span<const IndirectOverride>(&ov, 1));
        check(res.status == EmitStatus::EmittedAuto,
              "shrink_wrapped_nonsave_arg_join -> emitted_auto");
        check(res.definition.find("pop_without_push") == std::string::npos,
              "shrink_wrapped_nonsave_arg_join: no pop_without_push");
        check(res.definition.find("push_cross_block") == std::string::npos,
              "shrink_wrapped_nonsave_arg_join: no push_cross_block");
        check(res.definition.find("manual_trap") == std::string::npos,
              "shrink_wrapped_nonsave_arg_join: no manual_trap");
    }

    // 3) Branch-join of callee-saved arg push (push edi) vs non-save arg
    //    push (push 0) before an overridden indirect call (sub_49E390
    //    L_0049E662 shape): element-wise lattice meet degrades only the
    //    mismatched top slot to invalid while preserving [ebx, esi].
    //    0x00: push ebp; mov ebp, esp (55 89 E5)
    //    0x03: push ebx (53)
    //    0x04: push esi (56)
    //    0x05: test eax, eax (85 C0)
    //    0x07: jz +0x03 (74 03 -> 0x0C)
    //    0x09: push edi (57)
    //    0x0A: jmp +0x02 (EB 02 -> 0x0E)
    //    0x0C: push 0 (6A 00)
    //    0x0E: call dword ptr [edx] (FF 12) ; override stack_args=1
    //    0x10: pop esi (5E)
    //    0x11: pop ebx (5B)
    //    0x12: pop ebp (5D)
    //    0x13: ret (C3)
    {
        const std::vector<std::uint8_t> bytes = {
            0x55, 0x89, 0xE5, 0x53, 0x56, 0x85, 0xC0, 0x74, 0x03, 0x57,
            0xEB, 0x02, 0x6A, 0x00, 0xFF, 0x12, 0x5E, 0x5B, 0x5D, 0xC3};
        IndirectOverride ov;
        ov.call_ea = kEntry + 0x0Eu;
        ov.ecx = false;
        ov.stack_args = 1;
        ov.note = "shrink-wrap mixed save/imm arg push join";

        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        const EmitResult res =
            emit_bytes(bytes, facts, abi, nullptr, false, true,
                       std::span<const IndirectOverride>(&ov, 1));
        check(res.status == EmitStatus::EmittedAuto,
              "shrink_wrapped_mixed_arg_join -> emitted_auto");
        check(res.definition.find("pop_without_push") == std::string::npos,
              "shrink_wrapped_mixed_arg_join: no pop_without_push");
        check(res.definition.find("push_cross_block") == std::string::npos,
              "shrink_wrapped_mixed_arg_join: no push_cross_block");
        check(res.definition.find("manual_trap") == std::string::npos,
              "shrink_wrapped_mixed_arg_join: no manual_trap");
    }
}

void guard_esp_slot_mov_to_ebp_local() {
    auto append_call = [](std::vector<u8>& bytes, guest_ea target) {
        bytes.push_back(0xE8);
        const std::int32_t rel = static_cast<std::int32_t>(
            target - (kEntry + static_cast<guest_ea>(bytes.size() + 4)));
        const u32 bits = static_cast<u32>(rel);
        bytes.push_back(static_cast<u8>(bits & 0xFFu));
        bytes.push_back(static_cast<u8>((bits >> 8) & 0xFFu));
        bytes.push_back(static_cast<u8>((bits >> 16) & 0xFFu));
        bytes.push_back(static_cast<u8>((bits >> 24) & 0xFFu));
    };

    auto extract_ecx_expr = [](const std::string& def) -> std::string {
        const std::string prefix = "    ecx = ";
        const std::size_t pos = def.find(prefix);
        if (pos == std::string::npos) return {};
        const std::size_t end = def.find(";\n", pos + prefix.size());
        if (end == std::string::npos) return {};
        return def.substr(pos + prefix.size(), end - (pos + prefix.size()));
    };

    // 1) Positive (sub_494220 shape):
    //    sub esp, 1Ch; mov ecx, esp; mov [ebp-4], esp; push eax; call thiscall
    {
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        abi.eax = true;
        abi.ecx = true;
        constexpr guest_ea kCallee = 0x00450600u;
        BodyAbiResolution callee_abi = make_abi();
        callee_abi.ecx = true;
        callee_abi.cleanup = abi::CleanupOwner::Callee;
        callee_abi.ret_imm_bytes = 4;
        BodyStackArg s0{};
        s0.stack_off = 0;
        s0.width_bits = 32;
        callee_abi.stack_params = {s0};
        callee_abi.stack_offsets = {0};

        std::vector<u8> bytes = {
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,              // sub esp, 0x20
            0x89, 0xC8,                    // mov eax, ecx (end prologue)
            0x8D, 0x55, 0xFC,              // lea edx, [ebp-4] (keep [ebp-4] in frame memory)
            0x83, 0xEC, 0x1C,              // sub esp, 0x1C
            0x8B, 0xCC,                    // mov ecx, esp
            0x89, 0x65, 0xFC,              // mov [ebp-4], esp
            0x50,                          // push eax
        };
        append_call(bytes, kCallee);
        bytes.insert(bytes.end(), {0x89, 0xEC, 0x5D, 0xC3});  // mov esp, ebp; pop ebp; ret

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{kCallee, &callee_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, facts, abi, &idx);
        const std::string slot_expr = extract_ecx_expr(res.definition);
        check(res.status == EmitStatus::EmittedAuto &&
                  !has_spot(res, Reason::FrameRegisterRead) &&
                  !has(res, "rt::manual_trap"),
              "esp_slot mov [ebp-4], esp (sub_494220 shape): emits auto without frame_register_read");
        check(!slot_expr.empty() &&
                  slot_expr.find("frame_buf") != std::string::npos &&
                  has(res, slot_expr + ");\n") &&
                  slot_expr.find("esp") == std::string::npos,
              "esp_slot mov [ebp-4], esp (sub_494220 shape): writes EspSlot guest address matching ecx");
        check(has(res, "rt::wr32(rt::addr32(frame_buf + ") ||
                  has(res, "rt::frame_wr32(frame_buf, "),
              "esp_slot mov [ebp-4], esp (sub_494220 shape): writes through frame memory helper");
        remember("esp_slot_mov_to_ebp_local_494220", res.definition);
    }

    // 2) Positive (sub_495610 shape):
    //    sub esp, 1Ch (7 slots); mov ecx, esp; call cdecl_6args (caller cleanup, KeepAll);
    //    mov ecx, esp; mov [ebp-4], esp; call thiscall
    {
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        abi.ecx = true;
        constexpr guest_ea kCdecl = 0x00450700u;
        constexpr guest_ea kThiscall = 0x00450800u;
        BodyAbiResolution cdecl_abi = make_abi();
        cdecl_abi.cleanup = abi::CleanupOwner::Caller;
        for (std::size_t k = 0; k < 6; ++k) {
            const u32 off = static_cast<u32>(k * 4);
            BodyStackArg arg{};
            arg.stack_off = off;
            arg.width_bits = 32;
            cdecl_abi.stack_params.push_back(arg);
            cdecl_abi.stack_offsets.push_back(off);
        }
        BodyAbiResolution this_abi = make_abi();
        this_abi.ecx = true;
        this_abi.cleanup = abi::CleanupOwner::Callee;

        std::vector<u8> bytes = {
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,              // sub esp, 0x20
            0x89, 0xC8,                    // mov eax, ecx (end prologue)
            0x8D, 0x55, 0xFC,              // lea edx, [ebp-4] (keep [ebp-4] in frame memory)
            0x83, 0xEC, 0x1C,              // sub esp, 0x1C
            0x8B, 0xCC,                    // mov ecx, esp (anchor EspSlotAlloc like sub_495610)
        };
        append_call(bytes, kCdecl);
        bytes.insert(bytes.end(), {
            0x8B, 0xCC,                    // mov ecx, esp
            0x89, 0x65, 0xFC,              // mov [ebp-4], esp
        });
        append_call(bytes, kThiscall);
        bytes.insert(bytes.end(), {0x89, 0xEC, 0x5D, 0xC3});  // mov esp, ebp; pop ebp; ret

        const std::vector<EmitAbiEntry> abis = {
            EmitAbiEntry{kCdecl, &cdecl_abi, false},
            EmitAbiEntry{kThiscall, &this_abi, false},
        };
        EmitIndex idx;
        idx.abis = std::span<const EmitAbiEntry>(abis.data(), abis.size());
        const EmitResult res = emit_bytes(bytes, facts, abi, &idx);
        const std::string slot_expr = extract_ecx_expr(res.definition);
        check(res.status == EmitStatus::EmittedAuto &&
                  !has_spot(res, Reason::FrameRegisterRead) &&
                  !has(res, "rt::manual_trap"),
              "esp_slot mov [ebp-4], esp (sub_495610 shape): emits auto across caller-cleanup call");
        check(!slot_expr.empty() &&
                  slot_expr.find("frame_buf") != std::string::npos &&
                  has(res, slot_expr + ");\n"),
              "esp_slot mov [ebp-4], esp (sub_495610 shape): writes EspSlot guest address matching ecx");
        remember("esp_slot_mov_to_ebp_local_495610", res.definition);
    }

    // 3a) StandardEbp with a known ESP = EBP-0x20 relation: the ESP value
    // store is a frame local write (no EspSlot is required any more).
    {
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        const std::vector<u8> bytes = {
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,              // sub esp, 0x20 (prologue only)
            0x89, 0x65, 0xFC,              // mov [ebp-4], esp
            0x89, 0xEC, 0x5D, 0xC3,        // mov esp, ebp; pop ebp; ret
        };
        const EmitResult res = emit_bytes(bytes, facts, abi);
        require_no_manual(res, "esp_slot mov [ebp-4], esp StandardEbp 3a");
        check(!has_spot(res, Reason::FrameRegisterRead),
              "esp_slot mov [ebp-4], esp StandardEbp 3a: no frame_register_read");
        check(res.definition.find(
                  "rt::wr32(rt::addr32(frame_buf + 0x20) + 0xfffffffcu, "
                  "(rt::addr32(frame_buf + 0x20) + 0xffffffe0u));") !=
                  std::string::npos,
              "esp_slot mov [ebp-4], esp StandardEbp 3a: ESP anchor value written to the local");
    }

    // 3b) Negative fail-closed: the pending top is a non-addr-slot push
    // (push eax), so ESP points at an un-materialized pending stack slot and
    // must not be materialized as an ordinary anchor value.
    {
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        abi.eax = true;
        const std::vector<u8> bytes = {
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,              // sub esp, 0x20
            0x89, 0xC8,                    // mov eax, ecx (end prologue)
            0x83, 0xEC, 0x1C,              // sub esp, 0x1C
            0x50,                          // push eax (top is no longer is_addr_slot)
            0x89, 0x65, 0xFC,              // mov [ebp-4], esp
            0x89, 0xEC, 0x5D, 0xC3,        // mov esp, ebp; pop ebp; ret
        };
        const EmitResult res = emit_bytes(bytes, facts, abi);
        check(res.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(res, kEntry + 12, Reason::FrameRegisterRead),
              "esp_slot mov [ebp-4], esp StandardEbp 3b: unmaterialized pending slot stays fail-closed");
        check(res.definition.find("rt::addr32(frame_buf") == std::string::npos,
              "esp_slot mov [ebp-4], esp StandardEbp 3b: no ESP anchor materialized");
        remember("esp_slot_mov_to_ebp_local_3b", res.definition);
    }

    // 3c) Negative fail-closed: with an EspSlot/addr-slot pending stack the
    // ESP value must come only from the legacy EspSlot bridge; the relation
    // value must not create a second ESP value or write through the
    // relation-normalized StackParam path.
    {
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        BodyAbiResolution abi = make_abi();
        BodyStackArg a0{};
        a0.stack_off = 0;
        a0.width_bits = 32;
        BodyStackArg a1{};
        a1.stack_off = 4;
        a1.width_bits = 32;
        abi.stack_params = {a0, a1};
        abi.stack_offsets = {0, 4};
        abi.ecx = true;
        const std::vector<u8> bytes = {
            0x55, 0x89, 0xE5,              // push ebp; mov ebp, esp
            0x83, 0xEC, 0x20,              // sub esp, 0x20
            0x89, 0xC8,                    // mov eax, ecx (end prologue)
            0x83, 0xEC, 0x1C,              // sub esp, 0x1C
            0x8B, 0xCC,                    // mov ecx, esp
            0x89, 0x65, 0x0C,              // mov [ebp+0Ch], esp (disp >= 0)
            0x89, 0xEC, 0x5D, 0xC3,        // mov esp, ebp; pop ebp; ret
        };
        const EmitResult res = emit_bytes(bytes, facts, abi);
        check(res.status == EmitStatus::EmittedLocalManual &&
                  has_spot_at(res, kEntry + 13, Reason::FrameRegisterRead),
              "esp_slot mov [ebp+0Ch], esp StandardEbp 3c: addr-slot pending ESP store fails closed");
        check(res.definition.find("arg1 = ") == std::string::npos &&
                  res.definition.find("0xffffffc4u") == std::string::npos,
              "esp_slot mov [ebp+0Ch], esp StandardEbp 3c: no relation ESP value / arg1 materialize");
        check(res.definition.find("0xffffffa4u") != std::string::npos,
              "esp_slot mov [ebp+0Ch], esp StandardEbp 3c: legacy EspSlot bridge value retained");
    }
}

void guard_fuzzy_sp_frame_lowering() {
    // Case 1: sub esp, 8 + frame_buf + lea [ebp-4] + lea [ebx+8] -> arg0
    // mirrored in frame_buf tail slot, zero manual spots.
    {
        const std::vector<u8> bytes = {
            0x53,                          // push ebx
            0x8B, 0xDC,                    // mov ebx, esp
            0x83, 0xEC, 0x08,              // sub esp, 8
            0x83, 0xE4, 0xF0,              // and esp, -16
            0x83, 0xC4, 0x04,              // add esp, 4
            0x55,                          // push ebp
            0x8B, 0x6B, 0x04,              // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,        // mov [esp+4], ebp
            0x8B, 0xEC,                    // mov ebp, esp
            0x83, 0xEC, 0x10,              // sub esp, 0x10
            0x8D, 0x45, 0xFC,              // lea eax, [ebp-4]
            0x8D, 0x4B, 0x08,              // lea ecx, [ebx+8]
            0x89, 0x01,                    // mov [ecx], eax
            0x8B, 0x43, 0x08,              // mov eax, [ebx+8]
            0x8B, 0xE5,                    // mov esp, ebp
            0x5D,                          // pop ebp
            0x8B, 0xE3,                    // mov esp, ebx
            0x5B,                          // pop ebx
            0xC2, 0x04, 0x00,              // retn 4
        };
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        facts.fuzzy_sp_aligned = true;
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.ebp_disp = 8;
        arg0.width_bits = 32;
        arg0.read = true;
        arg0.address_taken = true;
        facts.stack_args.push_back(arg0);
        BodyAbiResolution abi = make_stack_abi({0});
        abi.cleanup = CleanupOwner::Callee;
        abi.ret_imm_bytes = 4;
        abi.stack_params[0].address_taken = true;
        const EmitResult res = emit_bytes(bytes, facts, abi);
        check(res.spots.empty(),
              "fuzzy-sp frame_buf emit: zero manual spots");
        check(res.definition.find("frame_buf[0x20]") != std::string::npos,
              "fuzzy-sp frame_buf emit: frame_buf expanded to 0x20");
        check(res.definition.find("rt::frame_wr32(frame_buf, 0x10, arg0);") !=
                  std::string::npos,
              "fuzzy-sp frame_buf emit: arg0 initialized in tail slot");
        check(res.definition.find("rt::addr32(&frame_buf[0x10])") !=
                  std::string::npos,
              "fuzzy-sp frame_buf emit: lea [ebx+8] uses frame_buf tail slot");
        check(res.definition.find("rt::frame_rd32(frame_buf, 0x10)") !=
                  std::string::npos,
              "fuzzy-sp frame_buf emit: mov [ebx+8] reads frame_buf tail slot");
        check(res.definition.find("manual_trap") == std::string::npos,
              "fuzzy-sp frame_buf emit: no manual_trap");
    }
    // Case 2: hotpatch + push ecx; push ecx + mov [ebx+8] + ret -> no
    // push_cross_block / pop_without_push / frame_register_read /
    // frame_modified.
    {
        const std::vector<u8> bytes = {
            0x8B, 0xFF,                    // mov edi, edi
            0x53,                          // push ebx
            0x8B, 0xDC,                    // mov ebx, esp
            0x51,                          // push ecx
            0x51,                          // push ecx
            0x83, 0xE4, 0xF0,              // and esp, -16
            0x83, 0xC4, 0x04,              // add esp, 4
            0x55,                          // push ebp
            0x8B, 0x6B, 0x04,              // mov ebp, [ebx+4]
            0x89, 0x6C, 0x24, 0x04,        // mov [esp+4], ebp
            0x8B, 0xEC,                    // mov ebp, esp
            0x83, 0xEC, 0x10,              // sub esp, 0x10
            0x8B, 0x43, 0x08,              // mov eax, [ebx+8]
            0x8B, 0xE5,                    // mov esp, ebp
            0x5D,                          // pop ebp
            0x8B, 0xE3,                    // mov esp, ebx
            0x5B,                          // pop ebx
            0xC3,                          // ret
        };
        BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
        facts.fuzzy_sp_aligned = true;
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.ebp_disp = 8;
        arg0.width_bits = 32;
        arg0.read = true;
        facts.stack_args.push_back(arg0);
        BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult res = emit_bytes(bytes, facts, abi);
        check(res.spots.empty(),
              "fuzzy-sp push-ecx emit: zero manual spots");
        check(!has_spot(res, Reason::PushCrossBlock) &&
                  !has_spot(res, Reason::PopWithoutPush) &&
                  !has_spot(res, Reason::FrameRegisterRead) &&
                  !has_spot(res, Reason::FrameModified),
              "fuzzy-sp push-ecx emit: no prologue/epilogue traps");
        check(res.definition.find("eax = arg0;") != std::string::npos,
              "fuzzy-sp push-ecx emit: reads arg0 directly");
    }
}

void guard_l1_self_loop_pending() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution caller = make_abi();
    const guest_ea callee_ea = 0x00401200u;
    BodyAbiResolution callee_abi = make_stack_abi({0});
    callee_abi.cleanup = CleanupOwner::Callee;
    callee_abi.ret_imm_bytes = 4;
    EmitAbiEntry entry{};
    entry.ea = callee_ea;
    entry.symbol = "sub_401200";
    entry.abi = &callee_abi;
    std::vector<EmitAbiEntry> abis{entry};
    EmitIndex index{abis};

    // 1) Neutral single-block strlen-like self-loop with plain `push eax`
    //    before the loop, loop mutates dl and eax, then calls callee(1 arg):
    //      0x00401000: push eax                (50)
    //    loop (0x00401001):
    //      0x00401001: mov dl, [eax]           (8A 10)
    //      0x00401003: inc eax                 (40)
    //      0x00401004: cmp dl, bl              (3A D3)
    //      0x00401006: jnz loop                (75 F9 -> -7 -> 0x00401001)
    //      0x00401008: call 0x00401200         (E8 F3 01 00 00)
    //      0x0040100D: ret                     (C3)
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x50, 0x8A, 0x10, 0x40, 0x3A, 0xD3, 0x75, 0xF9, 0xE8,
                      0xF3, 0x01, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        check(r.spots.empty(),
              "l1 self-loop neutral: zero manual spots");
        check(!has_spot(r, Reason::PushCrossBlock) &&
                  !has_spot(r, Reason::CallArgsMismatch),
              "l1 self-loop neutral: pending survives self-loop");
        check(r.definition.find("guest_fn_00401200(p") != std::string::npos,
              "l1 self-loop neutral: call consumes snapshotted push temp");
        check(r.definition.find("= eax;") != std::string::npos,
              "l1 self-loop neutral: push snapshots eax before loop");
        remember("l1 self-loop neutral", r.definition);
    }

    // 2) Non-neutral single-block self-loop (contains a call) must stay
    //    fail-closed and must not propagate plain pending push through.
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x50, 0xE8, 0xFA, 0x01, 0x00, 0x00, 0x85, 0xC0, 0x75,
                      0xF7, 0xE8, 0xF1, 0x01, 0x00, 0x00, 0xC3}),
            frameless, caller, &index);
        check(has_spot(r, Reason::PushCrossBlock) ||
                  has_spot(r, Reason::CallArgsMismatch),
              "l1 self-loop with call: stays fail-closed");
        remember("l1 self-loop with call", r.definition);
    }
}

void guard_gp_u64_stack_arg_half_slot() {
    const std::vector<u8> bytes = bytes_of({
        0x55,                    // push ebp
        0x89, 0xE5,              // mov ebp, esp
        0x8B, 0x45, 0x08,        // mov eax, [ebp+8]
        0x8B, 0x55, 0x0C,        // mov edx, [ebp+0Ch]
        0x89, 0x4D, 0x0C,        // mov [ebp+0Ch], ecx
        0x0F, 0xB7, 0x45, 0x0A,  // movzx eax, word ptr [ebp+0Ah]
        0x5D,                    // pop ebp
        0xC3,                    // ret
    });
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    {
        BodyAbiResolution abi = make_abi();
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 64;
        arg0.width_unconfirmed = false;
        abi.stack_params.push_back(arg0);
        abi.stack_offsets.push_back(0);
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "gp_u64_stack_arg_half_slot auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("eax = static_cast<std::uint32_t>(arg0);") !=
                  std::string::npos,
              "gp_u64_stack_arg_half_slot low32 read");
        check(r.definition.find(
                  "edx = static_cast<std::uint32_t>(arg0 >> 0x00000020u);") !=
                  std::string::npos,
              "gp_u64_stack_arg_half_slot high32 read");
        check(r.definition.find("arg0 = (arg0 & 0x00000000ffffffffull) | "
                                "(static_cast<std::uint64_t>(ecx) << 0x00000020u);") !=
                  std::string::npos,
              "gp_u64_stack_arg_half_slot high32 write");
        check(r.definition.find("static_cast<std::uint32_t>((arg0 >> 0x00000010u) & "
                                "0x0000ffffu)") != std::string::npos,
              "gp_u64_stack_arg_half_slot u16 shifted read");
        remember("gp_u64_stack_arg_half_slot", r.definition);
    }
    {
        // Fail-closed: width_unconfirmed 64-bit arg must still be rejected.
        BodyAbiResolution abi = make_abi();
        BodyStackArg arg0;
        arg0.stack_off = 0;
        arg0.width_bits = 64;
        arg0.width_unconfirmed = true;
        abi.stack_params.push_back(arg0);
        abi.stack_offsets.push_back(0);
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(!r.spots.empty() &&
                  r.spots.front().detail == "stack_arg_width_gt32",
              "gp_u64_stack_arg_half_slot unconfirmed rejected");
    }
}

void guard_x87_split64_stack_args() {
    const std::vector<u8> bytes = bytes_of({
        0x55,              // push ebp
        0x89, 0xE5,        // mov ebp, esp
        0xDD, 0x45, 0x08,  // fld qword ptr [ebp+8]
        0xDD, 0x5D, 0x08,  // fstp qword ptr [ebp+8]
        0x5D,              // pop ebp
        0xC3,              // ret
    });
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    {
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "x87_split64_stack_args auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("((static_cast<std::uint64_t>(arg1) << 32) | "
                                "static_cast<std::uint64_t>(arg0))") !=
                  std::string::npos,
              "x87_split64_stack_args read merge");
        check(r.definition.find("const std::uint64_t ") != std::string::npos &&
                  r.definition.find("arg0 = static_cast<std::uint32_t>(") !=
                      std::string::npos &&
                  r.definition.find("arg1 = static_cast<std::uint32_t>(") !=
                      std::string::npos &&
                  r.definition.find(">> 0x00000020u);") != std::string::npos,
              "x87_split64_stack_args write split");
        remember("x87_split64_stack_args", r.definition);
    }
    {
        // Fail-closed: missing second 32-bit slot must not split64.
        const BodyAbiResolution abi = make_stack_abi({0});
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(!r.spots.empty(),
              "x87_split64_stack_args missing hi rejected");
    }
}

void guard_packed_non_tail_stack_args() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    // Case 1: prefix arg0 untouched + non-tail lea [ebp+0x0C] (&arg1) +
    // sub-byte lea [ebp+0x0E] (&arg1+2) + GP 32-bit/8-bit read & write on
    // arg1..arg3 + x87 32-bit read/write on packed slot.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,                    // push ebp
            0x89, 0xE5,              // mov ebp, esp
            0x8D, 0x45, 0x0C,        // lea eax, [ebp+0x0C]
            0x8D, 0x4D, 0x0E,        // lea ecx, [ebp+0x0E]
            0x8B, 0x55, 0x10,        // mov edx, [ebp+0x10]
            0x89, 0x55, 0x14,        // mov [ebp+0x14], edx
            0x0F, 0xB6, 0x45, 0x0E,  // movzx eax, byte ptr [ebp+0x0E]
            0x88, 0x45, 0x0E,        // mov byte ptr [ebp+0x0E], al
            0xD9, 0x45, 0x10,        // fld dword ptr [ebp+0x10]
            0xD9, 0x5D, 0x10,        // fstp dword ptr [ebp+0x10]
            0x5D,                    // pop ebp
            0xC3,                    // ret
        });
        const BodyAbiResolution abi = make_stack_abi({0, 4, 8, 12});
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "packed_non_tail case1 auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("alignas(16) std::uint8_t packed_args[0x10] = {};") !=
                  std::string::npos,
              "packed_non_tail case1 buffer decl");
        check(r.definition.find("rt::frame_wr32(packed_args, 0x0, arg1);") !=
                  std::string::npos &&
                  r.definition.find("rt::frame_wr32(packed_args, 0x4, arg2);") !=
                      std::string::npos &&
                  r.definition.find("rt::frame_wr32(packed_args, 0x8, arg3);") !=
                      std::string::npos,
              "packed_non_tail case1 entry copies arg1..arg3");
        check(r.definition.find(", arg0);") == std::string::npos,
              "packed_non_tail case1 arg0 not packed");
        check(r.definition.find("eax = rt::addr32(&packed_args[0x0]);") !=
                  std::string::npos &&
                  r.definition.find("ecx = rt::addr32(&packed_args[0x2]);") !=
                      std::string::npos,
              "packed_non_tail case1 lea routed to packed_args");
        check(r.definition.find("rt::frame_rd32(packed_args, 0x4)") !=
                  std::string::npos &&
                  r.definition.find("rt::frame_wr32(packed_args, 0x8,") !=
                      std::string::npos &&
                  r.definition.find("rt::frame_rd8(packed_args, 0x2)") !=
                      std::string::npos &&
                  r.definition.find("rt::frame_wr8(packed_args, 0x2,") !=
                      std::string::npos,
              "packed_non_tail case1 gp rd/wr routed to packed_args");
        remember("packed_non_tail_case1", r.definition);
    }
    // Case 2: 64-bit uint64_t stack parameter inside packed range + x87
    // split64 across packed slots.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x8D, 0x45, 0x08,  // lea eax, [ebp+0x08]
            0xDD, 0x45, 0x08,  // fld qword ptr [ebp+0x08]
            0xDD, 0x5D, 0x08,  // fstp qword ptr [ebp+0x08]
            0x5D,              // pop ebp
            0xC3,              // ret
        });
        BodyAbiResolution abi = make_stack_abi({0, 8});
        abi.stack_params[0].width_bits = 64;
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "packed_non_tail case2 auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("alignas(16) std::uint8_t packed_args[0x10] = {};") !=
                  std::string::npos,
              "packed_non_tail case2 buffer decl");
        check(r.definition.find("rt::frame_wr64(packed_args, 0x0, arg0);") !=
                  std::string::npos &&
                  r.definition.find("rt::frame_wr32(packed_args, 0x8, arg2);") !=
                      std::string::npos,
              "packed_non_tail case2 entry copies u64 and u32");
        check(r.definition.find("rt::frame_rd64(packed_args, 0x0)") !=
                  std::string::npos ||
                  r.definition.find("rt::frame_rd32(packed_args, 0x0)") !=
                      std::string::npos,
              "packed_non_tail case2 x87 read routed to packed_args");
        check(r.definition.find("rt::frame_wr64(packed_args, 0x0,") !=
                  std::string::npos ||
                  r.definition.find("rt::frame_wr32(packed_args, 0x0,") !=
                      std::string::npos,
              "packed_non_tail case2 x87 write routed to packed_args");
        remember("packed_non_tail_case2", r.definition);
    }
    // Case 3: tail-only negative check (arg0, arg1 where ONLY lea [ebp+0x0C]
    // is taken) -> packed_args MUST NOT be emitted.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x8D, 0x45, 0x0C,  // lea eax, [ebp+0x0C]
            0x5D,              // pop ebp
            0xC3,              // ret
        });
        const BodyAbiResolution abi = make_stack_abi({0, 4});
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "packed_non_tail case3 tail-only auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("packed_args") == std::string::npos,
              "packed_non_tail case3 no packed_args");
        check(r.definition.find("eax = rt::addr32(&arg1);") !=
                  std::string::npos,
              "packed_non_tail case3 keeps addr32(&arg1)");
        remember("packed_non_tail_case3", r.definition);
    }
}

void guard_lea_esp_ebp_epilogue() {
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    // Case 1: standard epilogue restore `lea esp, [ebp - 0x10]` before
    // saved-register pops + `mov esp, ebp; pop ebp; ret` lowers cleanly.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x83, 0xEC, 0x04,  // sub esp, 4
            0x53,              // push ebx
            0x56,              // push esi
            0x57,              // push edi
            0x8D, 0x65, 0xF0,  // lea esp, [ebp - 0x10]
            0x5F,              // pop edi
            0x5E,              // pop esi
            0x5B,              // pop ebx
            0x89, 0xEC,        // mov esp, ebp
            0x5D,              // pop ebp
            0xC3,              // ret
        });
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.spots.empty(),
              "lea_esp_ebp_epilogue case1 standard epilogue auto",
              r.spots.empty() ? "" : r.spots.front().detail.c_str());
        check(r.definition.find("frame_modified") == std::string::npos,
              "lea_esp_ebp_epilogue case1 no frame_modified");
        remember("lea_esp_ebp_epilogue_case1", r.definition);
    }
    // Case 2: non-epilogue `lea esp, [ebp - 0x10]` must fail closed.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x83, 0xEC, 0x10,  // sub esp, 0x10
            0x8D, 0x65, 0xF0,  // lea esp, [ebp - 0x10]
            0xB8, 0x01, 0x00, 0x00, 0x00,  // mov eax, 1
            0x89, 0xEC,        // mov esp, ebp
            0x5D,              // pop ebp
            0xC3,              // ret
        });
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(r.definition.find("frame_modified") != std::string::npos,
              "lea_esp_ebp_epilogue case2 non-epilogue fails closed");
    }
    // Case 3: positive displacement `lea esp, [ebp + 0x10]` in epilogue must
    // fail closed.
    {
        const std::vector<u8> bytes = bytes_of({
            0x55,              // push ebp
            0x89, 0xE5,        // mov ebp, esp
            0x56,              // push esi
            0x8D, 0x65, 0x10,  // lea esp, [ebp + 0x10]
            0x5E,              // pop esi
            0x89, 0xEC,        // mov esp, ebp
            0x5D,              // pop ebp
            0xC3,              // ret
        });
        const EmitResult r = emit_bytes(bytes, facts, abi);
        check(!r.spots.empty() &&
                  r.definition.find("rt::manual_trap") != std::string::npos,
              "lea_esp_ebp_epilogue case3 positive disp fails closed");
    }
}

void guard_cpuid_lowering() {
    const std::vector<u8> bytes = bytes_of({
        0xB8, 0x01, 0x00, 0x00, 0x00,  // mov eax, 1
        0x0F, 0xA2,                    // cpuid
        0x89, 0xD0,                    // mov eax, edx
        0xC3,                          // ret
    });
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    const BodyAbiResolution abi = make_abi();
    const EmitResult r = emit_bytes(bytes, facts, abi);
    check(r.spots.empty(), "cpuid_lowering: no manual spots");
    check(r.definition.find("op_unsupported") == std::string::npos,
          "cpuid_lowering: no op_unsupported");
    check(r.definition.find("manual_trap") == std::string::npos,
          "cpuid_lowering: no manual_trap");
    check(r.definition.find("rt::cpuid_result ") != std::string::npos &&
              r.definition.find("= rt::cpuid(eax);") != std::string::npos,
          "cpuid_lowering: calls rt::cpuid(eax)");
    check(r.definition.find(".eax;") != std::string::npos &&
              r.definition.find(".ebx;") != std::string::npos &&
              r.definition.find(".ecx;") != std::string::npos &&
              r.definition.find(".edx;") != std::string::npos,
          "cpuid_lowering: writes eax/ebx/ecx/edx");
    remember("cpuid_lowering", r.definition);
    const std::string header = render_support_header({});
    check(header.find("struct cpuid_result") != std::string::npos &&
              header.find("inline cpuid_result cpuid(std::uint32_t leaf)") !=
                  std::string::npos,
          "cpuid_lowering: support header declares rt::cpuid");
}

// Guarded MSVC vtable call where `this` is loaded into ECX in a predecessor
// block before a null check:
//   mov ecx, [esi]; test ecx, ecx; jz skip
//   mov eax, [ecx]; mov edx, [eax]; push 1; call edx
// ECX is not written in the call block, yet the target is loaded through a
// vtable dereference rooted at [ecx], so ECX must be inferred as a live arg.
void guard_guarded_live_in_ecx_vtable_call() {
    const BodyAbiFacts frameless = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const auto record_at = [](const EmitResult& result, guest_ea call_ea)
        -> const IndirectCallRecord* {
        for (const IndirectCallRecord& record : result.indirect) {
            if (record.call_ea == call_ea) return &record;
        }
        return nullptr;
    };

    // Indirect reg form: mov eax, [ecx]; mov edx, [eax]; push 1; call edx
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x0E,        // mov ecx, [esi]
                      0x85, 0xC9,        // test ecx, ecx
                      0x74, 0x08,        // jz +8 -> 0x0040100E
                      0x8B, 0x01,        // mov eax, [ecx]
                      0x8B, 0x10,        // mov edx, [eax]
                      0x6A, 0x01,        // push 1
                      0xFF, 0xD2,        // call edx (@ 0x0040100C)
                      0xC3}),            // ret (@ 0x0040100E)
            frameless, abi);
        require_no_manual(r, "guarded live-in ecx vtable (mov+call edx)");
        const IndirectCallRecord* rec = record_at(r, 0x0040100Cu);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx && !rec->edx && rec->stack_args == 1,
              "guarded live-in ecx vtable (mov+call edx): record");
        check(r.definition.find(
                  "rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, "
                  "std::uint32_t /*arg0*/)>") != std::string::npos,
              "guarded live-in ecx vtable (mov+call edx): signature");
        check(r.definition.find("(ecx, p0)") != std::string::npos,
              "guarded live-in ecx vtable (mov+call edx): passes (ecx, p0)");
        remember("guarded live-in ecx vtable (mov+call edx)", r.definition);
    }

    // Direct mem form: mov eax, [ecx]; push 1; call dword ptr [eax + 4]
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x8B, 0x0E,              // mov ecx, [esi]
                      0x85, 0xC9,              // test ecx, ecx
                      0x74, 0x07,              // jz +7 -> 0x0040100D
                      0x8B, 0x01,              // mov eax, [ecx]
                      0x6A, 0x01,              // push 1
                      0xFF, 0x50, 0x04,        // call [eax+4] (@ 0x0040100A)
                      0xC3}),                  // ret (@ 0x0040100D)
            frameless, abi);
        require_no_manual(r, "guarded live-in ecx vtable (call [eax+4])");
        const IndirectCallRecord* rec = record_at(r, 0x0040100Au);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  rec->ecx && !rec->edx && rec->stack_args == 1,
              "guarded live-in ecx vtable (call [eax+4]): record");
        check(r.definition.find(
                  "rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, "
                  "std::uint32_t /*arg0*/)>") != std::string::npos,
              "guarded live-in ecx vtable (call [eax+4]): signature");
        check(r.definition.find("(ecx, p0)") != std::string::npos,
              "guarded live-in ecx vtable (call [eax+4]): passes (ecx, p0)");
        remember("guarded live-in ecx vtable (call [eax+4])", r.definition);
    }

    // Negative: push ecx before vtable load (COM __stdcall shape).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x51,              // push ecx
                      0x8B, 0x01,        // mov eax, [ecx]
                      0xFF, 0x50, 0x04,  // call [eax+4] (@ 0x00401003)
                      0xC3}),            // ret
            frameless, abi);
        require_no_manual(r, "guarded live-in ecx vtable neg (push ecx)");
        const IndirectCallRecord* rec = record_at(r, 0x00401003u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx && rec->stack_args == 1,
              "guarded live-in ecx vtable neg (push ecx): must not infer ecx");
        remember("guarded live-in ecx vtable neg (push ecx)", r.definition);
    }

    // Negative: push copy of ecx before vtable load (COM __stdcall shape).
    {
        const EmitResult r = emit_bytes(
            bytes_of({0x89, 0xCA,        // mov edx, ecx
                      0x52,              // push edx
                      0x8B, 0x01,        // mov eax, [ecx]
                      0xFF, 0x50, 0x04,  // call [eax+4] (@ 0x00401005)
                      0xC3}),            // ret
            frameless, abi);
        require_no_manual(r, "guarded live-in ecx vtable neg (push copy)");
        const IndirectCallRecord* rec = record_at(r, 0x00401005u);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx && rec->stack_args == 1,
              "guarded live-in ecx vtable neg (push copy): must not infer ecx");
        remember("guarded live-in ecx vtable neg (push copy)", r.definition);
    }

    // Negative: prior Op::Call before vtable load clobbers ecx.
    {
        std::vector<EmitImportContract> contracts = {
            make_contract(0x50000010u, "kernel32.dll", "GetLastError",
                          ImportContractState::Usable, 0),
        };
        std::vector<EmitAbsSlot> abs_slots;
        std::vector<EmitCodeRange> code_ranges;
        EmitTargetIndex target_index;
        target_index.imports = std::span<const EmitImportContract>(
            contracts.data(), contracts.size());
        target_index.abs_slots =
            std::span<const EmitAbsSlot>(abs_slots.data(), abs_slots.size());
        target_index.code_ranges = std::span<const EmitCodeRange>(
            code_ranges.data(), code_ranges.size());
        const EmitResult r = emit_bytes(
            bytes_of({0xFF, 0x15, 0x10, 0x00, 0x00, 0x50,  // call [IAT]
                      0x8B, 0x01,        // mov eax, [ecx]
                      0x6A, 0x01,        // push 1
                      0xFF, 0x50, 0x04,  // call [eax+4] (@ 0x0040100A)
                      0xC3}),            // ret
            frameless, abi, nullptr, false, true, {}, {}, &target_index);
        require_no_manual(r, "guarded live-in ecx vtable neg (prior call)");
        const IndirectCallRecord* rec = record_at(r, 0x0040100Au);
        check(rec != nullptr && rec->status == IndirectStatus::AutoInferred &&
                  !rec->ecx && !rec->edx && rec->stack_args == 1,
              "guarded live-in ecx vtable neg (prior call): must not infer ecx");
        remember("guarded live-in ecx vtable neg (prior call)", r.definition);
    }
}

void guard_save_search_diamond_memo() {
    // 16 chained two-way diamonds (65,536 paths) between push esi; push edi
    // and pop edi; pop esi; ret. Without cycle-safe (block, depth) memoization
    // in save_search(), the budget (20000) is exhausted and the pops become
    // pop_without_push manual traps.
    std::vector<u8> code = {
        0x56,        // push esi
        0x57,        // push edi
        0x31, 0xC0,  // xor eax, eax
    };
    for (int d = 0; d < 16; ++d) {
        const std::initializer_list<unsigned> diamond = {
            0x85, 0xC0,  // test eax, eax
            0x74, 0x03,  // jz else_arm (+3)
            0x40,        // inc eax
            0xEB, 0x01,  // jmp join (+1)
            0x48,        // dec eax (else_arm)
        };
        for (const unsigned b : diamond) code.push_back(static_cast<u8>(b));
    }
    code.push_back(0x5F);  // pop edi
    code.push_back(0x5E);  // pop esi
    code.push_back(0xC3);  // ret

    const BodyAbiFacts facts = make_facts(BodyFrameKind::Frameless);
    const BodyAbiResolution abi = make_abi();
    const EmitResult r = emit_bytes(code, facts, abi);
    check(r.status == EmitStatus::EmittedAuto,
          "save_search diamond memo: emitted_auto");
    check(!has_spot(r, Reason::PopWithoutPush),
          "save_search diamond memo: no PopWithoutPush spot");
    check(!has(r, "pop_without_push"),
          "save_search diamond memo: no pop_without_push text");
    check(!has(r, "manual_trap"),
          "save_search diamond memo: no manual_trap text");
    remember("save_search diamond memo", r.definition);
}

// Backwards epilogue scan may step back across a bounded, stack-neutral
// single-entry/single-exit diamond (`test eax, eax; jz skip; dec eax;
// mov [ecx+8], eax; skip: mov esp, ebp; pop ebp; ret`) to match prologue-saved
// pops before the branch (`std::_Tree::erase` pattern).
void guard_epilogue_scan_diamond_step() {
    const std::vector<u8> code = bytes_of({
        0x55,              // push ebp
        0x89, 0xE5,        // mov ebp, esp
        0x53,              // push ebx
        0x56,              // push esi
        0x57,              // push edi
        0x5F,              // pop edi
        0x5E,              // pop esi
        0x5B,              // pop ebx
        0x85, 0xC0,        // test eax, eax
        0x74, 0x04,        // jz skip (+4)
        0x48,              // dec eax
        0x89, 0x41, 0x08,  // mov [ecx+8], eax
        0x89, 0xEC,        // skip: mov esp, ebp
        0x5D,              // pop ebp
        0xC3,              // ret
    });
    const BodyAbiFacts facts = make_facts(BodyFrameKind::StandardEbp);
    BodyAbiResolution abi = make_abi();
    abi.eax = true;
    abi.ecx = true;
    const EmitResult r = emit_bytes(code, facts, abi);
    check(r.status == EmitStatus::EmittedAuto,
          "epilogue scan diamond: emitted_auto (" +
              std::string(emit_status_name(r.status)) + ")");
    check(!has_spot(r, Reason::PopWithoutPush),
          "epilogue scan diamond: no PopWithoutPush spot");
    check(!has(r, "pop_without_push"),
          "epilogue scan diamond: no pop_without_push text");
    check(!has(r, "manual_trap"),
          "epilogue scan diamond: no manual_trap text");
    remember("epilogue scan diamond", r.definition);
}

int main() {
    guard_frameless_ebp_mem_write_save_restore();
    guard_x87_ftst_fxam();
    guard_standard_frame();
    guard_parameter_names();
    guard_register_direct();
    guard_jcc_polarity();
    guard_width_flags();
    guard_sar_signedness();
    guard_variable_shift();
    guard_static_shift_flags();
    guard_flag_scan();
    guard_direct_call();
    guard_import_shim();
    guard_manual_call_pending();
    guard_push_ecx_not_dummy();
    guard_prologue_push_ecx_slots();
    guard_save_pairs();
    guard_save_push_recovery();
    guard_new_ops();
    guard_movsx_class();
    guard_s2a_ops();
    guard_scalar_ops_extra();
    guard_s2a_validator_rejects();
    guard_stack_byte_offsets();
    guard_partial_write();
    guard_frame_checks();
    guard_jump_and_call_manual();
    guard_notes();
    guard_census_classes();
    guard_atomic_ops();
    guard_comment_mnemonic_sanitized();
    guard_support_header();
    guard_import_thunk();
    guard_register_defaults();
    guard_body_abi_cross();
    guard_cross_block_pending();
    guard_call_gate();
    guard_call_gate_conflicts();
    guard_sparse_stack_offsets();
    guard_join_pending();
    guard_pending_slot_merge();
    guard_manual_pop_keeps_pending();
    guard_pf_bit();
    guard_x87_helpers();
    guard_mmx_ops();
    guard_st0_abi();
    guard_st0_two_input_abi();
    guard_s2c_fs_helpers();
    guard_s2c_indirect_calls();
    guard_s2c_indirect_fix_round();
    guard_s2c_lost_convergence();
    guard_pending_lost_reliable_suffix();
    guard_override_clears_pending_lost_for_join();
    guard_s2c_r2_target_priority();
    guard_s2c_r2_target_edges();
    guard_s2c_r2_driver_support();
    guard_s2c_driver_support();
    guard_host_overrides();
    guard_iat_jump_lowering();
    guard_indirect_tail_jump_lowering();
    guard_indirect_tail_jump_callsite_inference();
    guard_direct_winapi_shim_emission();
    guard_eh_epilogue_pop_ecx();
    guard_seh_prolog4_frame();
    guard_eh_prolog3_frame();
    guard_pop_without_push_interludes();
    guard_cross_block_save_and_scalar_forms();
    guard_caller_cleanup_pop_r32();
    guard_gs_cookie_pairing();
    guard_prologue_epilogue_scan_extensions();
    guard_frame_register_saved_esp_store();
    guard_determinism();
    guard_return_kind_emission();
    guard_x87_height_fail_closed();
    guard_x87_block_scoped_and_noreturn();
    guard_frame_scope_emission();
    guard_frame_buffer_layout();
    guard_frame_indexed_buffer();
    guard_local_promotion();
    guard_frame_lea_lowering();
    guard_frame_indexed_lea();
    guard_unified_stack_anchors();
    guard_string_ops();
    guard_manual_trap_emission();
    guard_int3_terminal_trap();
    guard_trap_save_pairs_and_pending();
    guard_s2c_r1_r2_prepositioned_args();
    guard_indirect_caller_cleanup_slots();
    guard_intra_function_local_call();
    guard_indirect_com_abi_shapes();
    guard_cxx_frame_handler3_tail();
    guard_callee_ret_imm_call_gate();
    guard_caller_sparse_stack_slots_call_gate();
    guard_direct_call_surplus();
    guard_varargs_min_fixed_arity();
    guard_cyclic_pending_merge();
    guard_indirect_entry_arguments();
    guard_flag_phi_branch_target();
    guard_dominating_save_pops();
    guard_esp_alias_and_save_search_esp_delta();
    guard_frameless_esp_entry_args();
    guard_tail_entry_stack_forward();
    guard_pending_esp_alias_and_reserve();
    guard_aligned_64_stack_arg_call_gate();
    guard_caller_cleanup_residual_reuse();
    guard_switch_jump_tables();
    guard_double_return_surplus();
    guard_cross_block_target_mustdef();
    guard_noreturn_direct_call_tail_pending();
    guard_noreturn_dead_fallthrough_pending_join();
    guard_zero_slot_st0_surplus();
    guard_delayed_save_with_arg_push();
    guard_save_push_before_live_typed_call();
    guard_alloca_probe_lowering();
    guard_esp_slot_multi_and_placement_new();
    guard_esp_slot_cross_block();
    guard_dyn_alloca_cross_jump();
    guard_esp_slot_diamond_join();
    guard_esp_slot_with_surrounding_pushes();
    guard_esp_slot_diamond_join_mov_esp();
    guard_esp_slot_unaligned_sub_esp();
    guard_shrink_wrapped_callee_save_all_paths_agree();
    guard_shrink_wrapped_callee_save_with_indirect_override();
    guard_shrink_wrapped_callee_save_overridden_arg_and_join();
    guard_esp_slot_mov_to_ebp_local();
    guard_fuzzy_sp_frame_lowering();
    guard_l1_self_loop_pending();
    guard_gp_u64_stack_arg_half_slot();
    guard_x87_split64_stack_args();
    guard_packed_non_tail_stack_args();
    guard_lea_esp_ebp_epilogue();
    guard_cpuid_lowering();
    guard_guarded_live_in_ecx_vtable_call();
    guard_save_search_diamond_memo();
    guard_epilogue_scan_diamond_step();

    for (std::size_t i = 0; i < g_generated_texts.size(); ++i) {
        scan_text(g_labels[i], g_generated_texts[i]);
    }
    if (g_failures != 0) {
        std::printf("%d guard check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("age-engine-body-emit guard: all checks passed\n");
    return 0;
}
