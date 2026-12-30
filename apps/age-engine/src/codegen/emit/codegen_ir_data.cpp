#include "codegen/emit/codegen_ir_data.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <sstream>
#include <map>

namespace age::engine::codegen::emit {
namespace {

std::string format_hex_ea(guest_ea ea) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(ea));
    return std::string(buf);
}

std::string format_hex_u32(u32 v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%X", static_cast<unsigned>(v));
    return std::string(buf);
}

bool parse_hex_u32(std::string_view text, u32& out) noexcept {
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return false;
    }
    u32 val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 16);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = val;
    return true;
}

bool parse_i32(std::string_view text, std::int32_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    std::int32_t val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec != std::errc{} || ptr != end) {
        return false;
    }
    out = val;
    return true;
}

bool parse_u8(std::string_view text, u8& out) noexcept {
    u32 val = 0;
    const auto* begin = text.data();
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, val, 10);
    if (ec != std::errc{} || ptr != end || val > 255u) {
        return false;
    }
    out = static_cast<u8>(val);
    return true;
}

std::string format_ea_list(std::span<const guest_ea> eas) {
    if (eas.empty()) {
        return "-";
    }
    std::string out;
    for (std::size_t i = 0; i < eas.size(); ++i) {
        if (i != 0) {
            out.push_back(',');
        }
        out += format_hex_ea(eas[i]);
    }
    return out;
}

bool parse_ea_list(std::string_view text, std::vector<guest_ea>& out) {
    out.clear();
    if (text.empty() || text == "-") {
        return true;
    }
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t comma = text.find(',', pos);
        const std::string_view item =
            (comma == std::string_view::npos) ? text.substr(pos) : text.substr(pos, comma - pos);
        u32 ea = 0;
        if (!parse_hex_u32(item, ea)) {
            return false;
        }
        out.push_back(ea);
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return true;
}

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> cols;
    std::size_t pos = 0;
    while (true) {
        const std::size_t tab = line.find('\t', pos);
        if (tab == std::string_view::npos) {
            cols.push_back(line.substr(pos));
            break;
        }
        cols.push_back(line.substr(pos, tab - pos));
        pos = tab + 1;
    }
    return cols;
}

const char* return_kind_to_str(abi::ReturnKind rk) noexcept {
    switch (rk) {
    case abi::ReturnKind::Void:    return "void";
    case abi::ReturnKind::U32:     return "u32";
    case abi::ReturnKind::U64:     return "u64";
    case abi::ReturnKind::Double:  return "double";
    case abi::ReturnKind::Unknown:
    default:                       return "unknown";
    }
}

std::optional<abi::ReturnKind> parse_return_kind_str(std::string_view s) noexcept {
    if (s == "void")    return abi::ReturnKind::Void;
    if (s == "u32")     return abi::ReturnKind::U32;
    if (s == "u64")     return abi::ReturnKind::U64;
    if (s == "double")  return abi::ReturnKind::Double;
    if (s == "unknown") return abi::ReturnKind::Unknown;
    return std::nullopt;
}

const char* cleanup_to_str(abi::CleanupOwner c) noexcept {
    switch (c) {
    case abi::CleanupOwner::Caller: return "caller";
    case abi::CleanupOwner::Callee: return "callee";
    case abi::CleanupOwner::Unknown:
    default:                        return "unknown";
    }
}

std::optional<abi::CleanupOwner> parse_cleanup_str(std::string_view s) noexcept {
    if (s == "caller")  return abi::CleanupOwner::Caller;
    if (s == "callee")  return abi::CleanupOwner::Callee;
    if (s == "unknown") return abi::CleanupOwner::Unknown;
    return std::nullopt;
}

std::string_view trim_cr(std::string_view line) noexcept {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

std::string sanitize_tsv_field(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (ch == '\t' || ch == '\r' || ch == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

}  // namespace

const char* record_source_name(RecordSource source) noexcept {
    switch (source) {
    case RecordSource::Auto:     return "auto";
    case RecordSource::Derived:  return "derived";
    case RecordSource::Override: return "override";
    case RecordSource::Conflict: return "conflict";
    }
    return "auto";
}

std::optional<RecordSource> parse_record_source(std::string_view text) noexcept {
    if (text == "auto")     return RecordSource::Auto;
    if (text == "derived")  return RecordSource::Derived;
    if (text == "override") return RecordSource::Override;
    if (text == "conflict") return RecordSource::Conflict;
    return std::nullopt;
}

std::string format_reg_args(RegArgMask mask) {
    std::string out;
    auto add = [&](RegArgMask bit, const char* name) {
        if (has_reg_arg(mask, bit)) {
            if (!out.empty()) out.push_back(',');
            out += name;
        }
    };
    add(RegArgMask::Eax, "eax");
    add(RegArgMask::Ecx, "ecx");
    add(RegArgMask::Edx, "edx");
    add(RegArgMask::Ebx, "ebx");
    add(RegArgMask::Esi, "esi");
    add(RegArgMask::Edi, "edi");
    return out.empty() ? "-" : out;
}

std::optional<RegArgMask> parse_reg_args(std::string_view text) noexcept {
    if (text.empty() || text == "-") {
        return RegArgMask::None;
    }
    RegArgMask mask = RegArgMask::None;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t comma = text.find(',', pos);
        const std::string_view item =
            (comma == std::string_view::npos) ? text.substr(pos) : text.substr(pos, comma - pos);
        if (item == "eax")      mask = mask | RegArgMask::Eax;
        else if (item == "ecx") mask = mask | RegArgMask::Ecx;
        else if (item == "edx") mask = mask | RegArgMask::Edx;
        else if (item == "ebx") mask = mask | RegArgMask::Ebx;
        else if (item == "esi") mask = mask | RegArgMask::Esi;
        else if (item == "edi") mask = mask | RegArgMask::Edi;
        else return std::nullopt;
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    return mask;
}

void CodegenSnapshot::sort_all() {
    std::sort(function_abis.begin(), function_abis.end(),
              [](const FunctionAbiRecord& a, const FunctionAbiRecord& b) {
                  return a.entry_ea < b.entry_ea;
              });
    std::sort(indirect_abis.begin(), indirect_abis.end(),
              [](const IndirectCallAbiRecord& a, const IndirectCallAbiRecord& b) {
                  return a.call_ea < b.call_ea;
              });
    std::sort(vtable_slots.begin(), vtable_slots.end(),
              [](const VTableSlotRecord& a, const VTableSlotRecord& b) {
                  if (a.vtable_ea != b.vtable_ea) return a.vtable_ea < b.vtable_ea;
                  return a.slot_off < b.slot_off;
              });
    std::sort(dataflow_facts.begin(), dataflow_facts.end(),
              [](const DataflowFactRecord& a, const DataflowFactRecord& b) {
                  if (a.site_ea != b.site_ea) return a.site_ea < b.site_ea;
                  return a.location < b.location;
              });
}

const FunctionAbiRecord* CodegenSnapshot::find_function_abi(guest_ea entry_ea) const noexcept {
    auto it = std::lower_bound(
        function_abis.begin(), function_abis.end(), entry_ea,
        [](const FunctionAbiRecord& r, guest_ea ea) { return r.entry_ea < ea; });
    if (it != function_abis.end() && it->entry_ea == entry_ea) {
        return &(*it);
    }
    return nullptr;
}

const IndirectCallAbiRecord* CodegenSnapshot::find_indirect_abi(guest_ea call_ea) const noexcept {
    auto it = std::lower_bound(
        indirect_abis.begin(), indirect_abis.end(), call_ea,
        [](const IndirectCallAbiRecord& r, guest_ea ea) { return r.call_ea < ea; });
    if (it != indirect_abis.end() && it->call_ea == call_ea) {
        return &(*it);
    }
    return nullptr;
}

const VTableSlotRecord* CodegenSnapshot::find_vtable_slot(guest_ea vtable_ea,
                                                          u32 slot_off) const noexcept {
    struct Key {
        guest_ea vtable_ea;
        u32 slot_off;
    } key{vtable_ea, slot_off};
    auto it = std::lower_bound(
        vtable_slots.begin(), vtable_slots.end(), key,
        [](const VTableSlotRecord& r, const Key& k) {
            if (r.vtable_ea != k.vtable_ea) return r.vtable_ea < k.vtable_ea;
            return r.slot_off < k.slot_off;
        });
    if (it != vtable_slots.end() && it->vtable_ea == vtable_ea && it->slot_off == slot_off) {
        return &(*it);
    }
    return nullptr;
}

std::string serialize_function_abis_tsv(std::span<const FunctionAbiRecord> records) {
    std::ostringstream oss;
    oss << "entry_ea\tsymbol\tgenerated\treg_args\tstack_args\treturn_kind\tcleanup\tnoreturn\tsource\tnote\n";
    for (const auto& r : records) {
        oss << format_hex_ea(r.entry_ea) << '\t'
            << sanitize_tsv_field(r.symbol) << '\t'
            << (r.generated ? '1' : '0') << '\t'
            << format_reg_args(r.reg_args) << '\t'
            << static_cast<unsigned>(r.stack_args) << '\t'
            << return_kind_to_str(r.return_kind) << '\t'
            << cleanup_to_str(r.cleanup) << '\t'
            << (r.noreturn ? '1' : '0') << '\t'
            << record_source_name(r.source) << '\t'
            << sanitize_tsv_field(r.note) << '\n';
    }
    return oss.str();
}

std::string serialize_indirect_abis_tsv(std::span<const IndirectCallAbiRecord> records) {
    std::ostringstream oss;
    oss << "call_ea\ttarget_kind\ttarget_ea\tcandidates\treg_args\tstack_args\treturn_kind\tcleanup\tsource\tnote\n";
    for (const auto& r : records) {
        oss << format_hex_ea(r.call_ea) << '\t'
            << sanitize_tsv_field(r.target_kind) << '\t'
            << format_hex_ea(r.target_ea) << '\t'
            << format_ea_list(r.candidates) << '\t'
            << format_reg_args(r.reg_args) << '\t'
            << static_cast<unsigned>(r.stack_args) << '\t'
            << return_kind_to_str(r.return_kind) << '\t'
            << cleanup_to_str(r.cleanup) << '\t'
            << record_source_name(r.source) << '\t'
            << sanitize_tsv_field(r.note) << '\n';
    }
    return oss.str();
}

std::string serialize_vtable_slots_tsv(std::span<const VTableSlotRecord> records) {
    std::ostringstream oss;
    oss << "vtable_ea\tslot_off\ttarget_ea\tthis_adjust\tverified_by_ctor\tsource\tnote\n";
    for (const auto& r : records) {
        oss << format_hex_ea(r.vtable_ea) << '\t'
            << format_hex_u32(r.slot_off) << '\t'
            << format_hex_ea(r.target_ea) << '\t'
            << r.this_adjust << '\t'
            << (r.verified_by_ctor ? '1' : '0') << '\t'
            << record_source_name(r.source) << '\t'
            << sanitize_tsv_field(r.note) << '\n';
    }
    return oss.str();
}

std::string serialize_dataflow_facts_tsv(std::span<const DataflowFactRecord> records) {
    std::ostringstream oss;
    oss << "site_ea\tlocation\tvtable_ea\tcandidates\tsource\tnote\n";
    for (const auto& r : records) {
        oss << format_hex_ea(r.site_ea) << '\t'
            << sanitize_tsv_field(r.location) << '\t'
            << format_hex_ea(r.vtable_ea) << '\t'
            << format_ea_list(r.candidates) << '\t'
            << record_source_name(r.source) << '\t'
            << sanitize_tsv_field(r.note) << '\n';
    }
    return oss.str();
}

bool parse_function_abis_tsv(std::string_view text,
                             std::vector<FunctionAbiRecord>& out,
                             std::string& error) {
    out.clear();
    error.clear();
    std::size_t pos = 0;
    std::size_t lineno = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = trim_cr(
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos));
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        ++lineno;
        if (line.empty() || line[0] == '#') continue;
        if (lineno == 1 && line.starts_with("entry_ea\t")) continue;

        auto cols = split_tabs(line);
        if (cols.size() < 9) {
            error = "function_abis line " + std::to_string(lineno) + ": expected >=9 columns";
            return false;
        }
        FunctionAbiRecord r;
        if (!parse_hex_u32(cols[0], r.entry_ea)) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid entry_ea";
            return false;
        }
        r.symbol = std::string(cols[1]);
        r.generated = (cols[2] == "1");
        auto regs = parse_reg_args(cols[3]);
        if (!regs) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid reg_args";
            return false;
        }
        r.reg_args = *regs;
        if (!parse_u8(cols[4], r.stack_args)) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid stack_args";
            return false;
        }
        auto rk = parse_return_kind_str(cols[5]);
        if (!rk) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid return_kind";
            return false;
        }
        r.return_kind = *rk;
        auto cl = parse_cleanup_str(cols[6]);
        if (!cl) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid cleanup";
            return false;
        }
        r.cleanup = *cl;
        r.noreturn = (cols[7] == "1");
        auto src = parse_record_source(cols[8]);
        if (!src) {
            error = "function_abis line " + std::to_string(lineno) + ": invalid source";
            return false;
        }
        r.source = *src;
        if (cols.size() >= 10) r.note = std::string(cols[9]);
        out.push_back(std::move(r));
    }
    return true;
}

bool parse_indirect_abis_tsv(std::string_view text,
                             std::vector<IndirectCallAbiRecord>& out,
                             std::string& error) {
    out.clear();
    error.clear();
    std::size_t pos = 0;
    std::size_t lineno = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = trim_cr(
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos));
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        ++lineno;
        if (line.empty() || line[0] == '#') continue;
        if (lineno == 1 && line.starts_with("call_ea\t")) continue;

        auto cols = split_tabs(line);
        if (cols.size() < 9) {
            error = "indirect_abis line " + std::to_string(lineno) + ": expected >=9 columns";
            return false;
        }
        IndirectCallAbiRecord r;
        if (!parse_hex_u32(cols[0], r.call_ea)) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid call_ea";
            return false;
        }
        r.target_kind = std::string(cols[1]);
        if (!parse_hex_u32(cols[2], r.target_ea)) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid target_ea";
            return false;
        }
        if (!parse_ea_list(cols[3], r.candidates)) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid candidates";
            return false;
        }
        auto regs = parse_reg_args(cols[4]);
        if (!regs) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid reg_args";
            return false;
        }
        r.reg_args = *regs;
        if (!parse_u8(cols[5], r.stack_args)) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid stack_args";
            return false;
        }
        auto rk = parse_return_kind_str(cols[6]);
        if (!rk) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid return_kind";
            return false;
        }
        r.return_kind = *rk;
        auto cl = parse_cleanup_str(cols[7]);
        if (!cl) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid cleanup";
            return false;
        }
        r.cleanup = *cl;
        auto src = parse_record_source(cols[8]);
        if (!src) {
            error = "indirect_abis line " + std::to_string(lineno) + ": invalid source";
            return false;
        }
        r.source = *src;
        if (cols.size() >= 10) r.note = std::string(cols[9]);
        out.push_back(std::move(r));
    }
    return true;
}

bool parse_vtable_slots_tsv(std::string_view text,
                            std::vector<VTableSlotRecord>& out,
                            std::string& error) {
    out.clear();
    error.clear();
    std::size_t pos = 0;
    std::size_t lineno = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = trim_cr(
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos));
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        ++lineno;
        if (line.empty() || line[0] == '#') continue;
        if (lineno == 1 && line.starts_with("vtable_ea\t")) continue;

        auto cols = split_tabs(line);
        if (cols.size() < 6) {
            error = "vtable_slots line " + std::to_string(lineno) + ": expected >=6 columns";
            return false;
        }
        VTableSlotRecord r;
        if (!parse_hex_u32(cols[0], r.vtable_ea) ||
            !parse_hex_u32(cols[1], r.slot_off) ||
            !parse_hex_u32(cols[2], r.target_ea) ||
            !parse_i32(cols[3], r.this_adjust)) {
            error = "vtable_slots line " + std::to_string(lineno) + ": invalid numeric column";
            return false;
        }
        r.verified_by_ctor = (cols[4] == "1");
        auto src = parse_record_source(cols[5]);
        if (!src) {
            error = "vtable_slots line " + std::to_string(lineno) + ": invalid source";
            return false;
        }
        r.source = *src;
        if (cols.size() >= 7) r.note = std::string(cols[6]);
        out.push_back(std::move(r));
    }
    return true;
}

bool parse_dataflow_facts_tsv(std::string_view text,
                              std::vector<DataflowFactRecord>& out,
                              std::string& error) {
    out.clear();
    error.clear();
    std::size_t pos = 0;
    std::size_t lineno = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view line = trim_cr(
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos));
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
        ++lineno;
        if (line.empty() || line[0] == '#') continue;
        if (lineno == 1 && line.starts_with("site_ea\t")) continue;

        auto cols = split_tabs(line);
        if (cols.size() < 5) {
            error = "dataflow_facts line " + std::to_string(lineno) + ": expected >=5 columns";
            return false;
        }
        DataflowFactRecord r;
        if (!parse_hex_u32(cols[0], r.site_ea)) {
            error = "dataflow_facts line " + std::to_string(lineno) + ": invalid site_ea";
            return false;
        }
        r.location = std::string(cols[1]);
        if (!parse_hex_u32(cols[2], r.vtable_ea)) {
            error = "dataflow_facts line " + std::to_string(lineno) + ": invalid vtable_ea";
            return false;
        }
        if (!parse_ea_list(cols[3], r.candidates)) {
            error = "dataflow_facts line " + std::to_string(lineno) + ": invalid candidates";
            return false;
        }
        auto src = parse_record_source(cols[4]);
        if (!src) {
            error = "dataflow_facts line " + std::to_string(lineno) + ": invalid source";
            return false;
        }
        r.source = *src;
        if (cols.size() >= 6) r.note = std::string(cols[5]);
        out.push_back(std::move(r));
    }
    return true;
}

std::vector<FunctionAbiRecord> merge_function_abis(
    std::span<const FunctionAbiRecord> auto_records,
    std::span<const FunctionAbiRecord> overrides) {
    std::map<guest_ea, FunctionAbiRecord> table;
    for (const auto& r : auto_records) {
        table[r.entry_ea] = r;
    }
    for (const auto& r : overrides) {
        FunctionAbiRecord copy = r;
        copy.source = RecordSource::Override;
        table[copy.entry_ea] = std::move(copy);
    }
    std::vector<FunctionAbiRecord> out;
    out.reserve(table.size());
    for (auto& [_, r] : table) {
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<IndirectCallAbiRecord> merge_indirect_abis(
    std::span<const IndirectCallAbiRecord> auto_records,
    std::span<const IndirectCallAbiRecord> overrides) {
    std::map<guest_ea, IndirectCallAbiRecord> table;
    for (const auto& r : auto_records) {
        table[r.call_ea] = r;
    }
    for (const auto& r : overrides) {
        IndirectCallAbiRecord copy = r;
        copy.source = RecordSource::Override;
        table[copy.call_ea] = std::move(copy);
    }
    std::vector<IndirectCallAbiRecord> out;
    out.reserve(table.size());
    for (auto& [_, r] : table) {
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<VTableSlotRecord> merge_vtable_slots(
    std::span<const VTableSlotRecord> auto_records,
    std::span<const VTableSlotRecord> overrides) {
    std::map<std::pair<guest_ea, u32>, VTableSlotRecord> table;
    for (const auto& r : auto_records) {
        table[{r.vtable_ea, r.slot_off}] = r;
    }
    for (const auto& r : overrides) {
        VTableSlotRecord copy = r;
        copy.source = RecordSource::Override;
        table[{copy.vtable_ea, copy.slot_off}] = std::move(copy);
    }
    std::vector<VTableSlotRecord> out;
    out.reserve(table.size());
    for (auto& [_, r] : table) {
        out.push_back(std::move(r));
    }
    return out;
}

}  // namespace age::engine::codegen::emit
