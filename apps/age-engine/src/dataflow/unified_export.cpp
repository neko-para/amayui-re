#include "dataflow/unified_export.h"

#include <algorithm>
#include <cstdio>
#include <sstream>

namespace age::engine::dataflow::unified {
namespace {

std::string hex_ea(guest_ea ea) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%08X", ea);
    return buf;
}

std::string join_strings(const std::set<std::string>& items) {
    if (items.empty()) return "-";
    std::string out;
    bool first = true;
    for (const auto& s : items) {
        if (!first) out += ",";
        first = false;
        out += s;
    }
    return out;
}

std::string join_eas(const std::vector<guest_ea>& eas) {
    if (eas.empty()) return "-";
    std::string out;
    for (std::size_t i = 0; i < eas.size(); ++i) {
        if (i > 0) out += ",";
        out += hex_ea(eas[i]);
    }
    return out;
}

std::string format_ret_bytes(const RetBytesLat& rb) {
    switch (rb.kind) {
    case RetBytesKind::Unset:    return "unset";
    case RetBytesKind::Known:    return std::to_string(rb.bytes);
    case RetBytesKind::Conflict: return "conflict";
    }
    return "unset";
}

std::string format_stack_args(const StackArgBytes& sab) {
    switch (sab.kind) {
    case StackArgKind::Unset:   return "unset";
    case StackArgKind::Known:   return std::to_string(stack_arg_bytes_to_slots(sab));
    case StackArgKind::Unknown: return "unknown";
    }
    return "unset";
}

}  // namespace

std::string export_regions_tsv(const SolverResult& result) {
    std::ostringstream oss;
    oss << "region_id\tcanonical_id\tkind\tsize_hint\tfield_count\n";
    // std::map<RegionId, ...> is already sorted in canonical total order.
    for (const auto& [r, rs] : result.regions) {
        const std::string name = format_region(r);
        oss << name << '\t'
            << name << '\t'
            << region_kind_name(r.kind) << '\t'
            << rs.size_hint << '\t'
            << rs.fields.size() << '\n';
    }
    return oss.str();
}

std::string export_fields_tsv(const SolverResult& result) {
    std::ostringstream oss;
    oss << "canonical_region\toffset_expr\twidth\tabstract_value\tsources\n";
    for (const auto& [r, rs] : result.regions) {
        const std::string rname = format_region(r);
        for (const auto& [off, slot] : rs.fields) {
            const AbstractValue eff = effective_slot_value(slot);
            std::set<std::string> srcs = slot.sources;
            if (slot.locked) srcs.insert("locked");
            oss << rname << '\t'
                << format_access_offset(AccessOffset::make_const(off)) << '\t'
                << static_cast<unsigned>(slot.width) << '\t'
                << format_value(eff) << '\t'
                << join_strings(srcs) << '\n';
        }
        // Sort strided_writes deterministically by formatted offset string.
        std::vector<const StridedWriteEntry*> sorted_sw;
        sorted_sw.reserve(rs.strided_writes.size());
        for (const auto& sw : rs.strided_writes) {
            sorted_sw.push_back(&sw);
        }
        std::sort(sorted_sw.begin(), sorted_sw.end(),
                  [](const StridedWriteEntry* a, const StridedWriteEntry* b) {
                      return format_access_offset(a->acc_off) <
                             format_access_offset(b->acc_off);
                  });
        for (const auto* sw : sorted_sw) {
            oss << rname << '\t'
                << format_access_offset(sw->acc_off) << '\t'
                << static_cast<unsigned>(sw->width) << '\t'
                << format_value(sw->val) << '\t'
                << join_strings(sw->sources) << '\n';
        }
    }
    return oss.str();
}

std::string export_fn_ptrs_tsv(const SolverResult& result) {
    std::ostringstream oss;
    oss << "site_ea\ttarget_kind\ttarget_var\ttargets\tabi_reg_mask\t"
           "stack_args\tret_bytes\tcleanup\treturn_kind\tnoreturn\tsource\n";
    for (const auto& cs : result.call_sites) {
        oss << hex_ea(cs.site_ea) << '\t'
            << cs.target_kind << '\t'
            << cs.target_var << '\t'
            << join_eas(cs.targets) << '\t'
            << format_reg_mask_hex(cs.abi.reg_arg_mask) << '\t'
            << format_stack_args(cs.abi.stack_arg_bytes) << '\t'
            << format_ret_bytes(cs.abi.ret_bytes) << '\t'
            << cleanup_lat_name(cs.abi.cleanup) << '\t'
            << return_kind_lat_name(cs.abi.return_kind) << '\t'
            << noreturn_lat_name(cs.abi.noreturn) << '\t'
            << emit::record_source_name(cs.source) << '\n';
    }
    return oss.str();
}

std::string export_abi_summary_tsv(const SolverResult& result) {
    std::ostringstream oss;
    oss << "func_ea\treg_arg_mask\tstack_args\tret_bytes\tcleanup\t"
           "return_kind\tnoreturn\tsource\n";
    for (const auto& [func_ea, abi] : result.func_abis) {
        emit::RecordSource src = emit::RecordSource::Auto;
        if (abi.has_conflict()) {
            src = emit::RecordSource::Conflict;
        } else if (abi.locks.any()) {
            src = emit::RecordSource::Override;
        } else if (abi.reg_arg_mask != emit::RegArgMask::None ||
                   abi.stack_arg_bytes.kind != StackArgKind::Unset ||
                   abi.ret_bytes.kind != RetBytesKind::Unset ||
                   abi.cleanup != CleanupLat::Unset ||
                   abi.return_kind != ReturnKindLat::Unset ||
                   abi.noreturn != NoReturnLat::Unset) {
            src = emit::RecordSource::Derived;
        }
        oss << hex_ea(func_ea) << '\t'
            << format_reg_mask_hex(abi.reg_arg_mask) << '\t'
            << format_stack_args(abi.stack_arg_bytes) << '\t'
            << format_ret_bytes(abi.ret_bytes) << '\t'
            << cleanup_lat_name(abi.cleanup) << '\t'
            << return_kind_lat_name(abi.return_kind) << '\t'
            << noreturn_lat_name(abi.noreturn) << '\t'
            << emit::record_source_name(src) << '\n';
    }
    return oss.str();
}

std::string export_diagnostics_tsv(const SolverResult& result) {
    std::ostringstream oss;
    oss << "code\tfunc_ea\tea\tregion\toffset\tdetail\n";
    for (const auto& d : result.diagnostics) {
        oss << diagnostic_code_name(d.code) << '\t'
            << hex_ea(d.func_ea) << '\t'
            << hex_ea(d.ea) << '\t'
            << (d.region.empty() ? "-" : d.region) << '\t'
            << (d.offset.empty() ? "-" : d.offset) << '\t'
            << (d.detail.empty() ? "-" : d.detail) << '\n';
    }
    return oss.str();
}

}  // namespace age::engine::dataflow::unified
