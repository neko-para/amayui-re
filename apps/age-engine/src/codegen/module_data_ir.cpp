// Module 03 M1a-2 minimal ModuleData seam (design-03-m1a-action-ir §5.6).
#include "codegen/module_data_ir.h"

#include <algorithm>
#include <set>
#include <utility>

namespace age::engine::codegen {

const ModuleDataObject* find_module_data(const ModuleProgram& program,
                                         DataId id) {
    for (const ModuleDataObject& object : program.data) {
        if (object.id == id) {
            return &object;
        }
    }
    return nullptr;
}

bool resolve_module_data(const ModuleProgram& program, DataId id,
                         Revision revision, const ModuleDataObject** out) {
    const ModuleDataObject* object = find_module_data(program, id);
    if (object == nullptr || object->revision != revision) {
        return false;
    }
    if (out != nullptr) {
        *out = object;
    }
    return true;
}

namespace {

bool fail(std::vector<PassDiagnostic>* diagnostics, const char* code,
          std::string reason) {
    if (diagnostics != nullptr) {
        PassDiagnostic diagnostic;
        diagnostic.code = code;
        diagnostic.form = "data_delta";
        diagnostic.reason = std::move(reason);
        diagnostics->push_back(std::move(diagnostic));
    }
    return false;
}

}  // namespace

bool apply_data_deltas(const ModuleProgram& base,
                       const std::vector<DataDelta>& deltas,
                       const PassId& producer_pass, Revision next_revision,
                       ModuleProgram* out,
                       std::vector<PassDiagnostic>* diagnostics) {
    if (out == nullptr) {
        return fail(diagnostics, "data.null_output", "null ModuleProgram output");
    }
    if (deltas.empty()) {
        *out = base;
        return true;
    }
    ModuleProgram working = base;
    std::set<u64> seen_ids;
    for (const DataDelta& delta : deltas) {
        if (delta.id.value == 0) {
            return fail(diagnostics, "data.id_zero", "DataId 0 is invalid");
        }
        if (!seen_ids.insert(delta.id.value).second) {
            return fail(diagnostics, "data.duplicate_id",
                        "duplicate DataId in one delta batch");
        }
        auto it = std::find_if(
            working.data.begin(), working.data.end(),
            [&](const ModuleDataObject& object) {
                return object.id == delta.id;
            });
        switch (delta.kind) {
            case DataUpdateKind::Insert: {
                if (it != working.data.end()) {
                    return fail(diagnostics, "data.insert_exists",
                                "Insert of an existing DataId (duplicate "
                                "producer/insert)");
                }
                if (!delta.data.has_value()) {
                    return fail(diagnostics, "data.insert_missing",
                                "Insert requires a data object");
                }
                if (delta.data->id != delta.id) {
                    return fail(diagnostics, "data.id_mismatch",
                                "data object id differs from delta id");
                }
                if (delta.data->producer_pass != producer_pass) {
                    return fail(diagnostics, "data.producer_mismatch",
                                "Insert producer_pass is not the current pass");
                }
                ModuleDataObject object = *delta.data;
                object.revision = next_revision;
                working.data.push_back(std::move(object));
                break;
            }
            case DataUpdateKind::Update: {
                if (it == working.data.end()) {
                    return fail(diagnostics, "data.update_missing",
                                "Update of an absent DataId");
                }
                if (delta.old_revision != it->revision) {
                    return fail(diagnostics, "data.old_revision",
                                "Update old_revision does not match current");
                }
                if (it->producer_pass != producer_pass) {
                    return fail(diagnostics, "data.not_producer",
                                "Update by a non-canonical producer");
                }
                if (!delta.data.has_value()) {
                    return fail(diagnostics, "data.update_missing_object",
                                "Update requires a data object");
                }
                if (delta.data->id != delta.id) {
                    return fail(diagnostics, "data.id_mismatch",
                                "data object id differs from delta id");
                }
                if (delta.data->producer_pass != producer_pass) {
                    return fail(diagnostics, "data.producer_mismatch",
                                "Update producer_pass is not the current pass");
                }
                ModuleDataObject object = *delta.data;
                object.revision = next_revision;
                *it = std::move(object);
                break;
            }
            case DataUpdateKind::Retire: {
                if (it == working.data.end()) {
                    return fail(diagnostics, "data.retire_missing",
                                "Retire of an absent DataId");
                }
                if (delta.old_revision != it->revision) {
                    return fail(diagnostics, "data.old_revision",
                                "Retire old_revision does not match current");
                }
                if (delta.data.has_value()) {
                    return fail(diagnostics, "data.retire_has_object",
                                "Retire must not carry a data object");
                }
                if (it->root || it->address_significant) {
                    return fail(diagnostics, "data.retire_referenced",
                                "root/address_significant data cannot be "
                                "silently retired");
                }
                working.data.erase(it);
                break;
            }
        }
    }
    std::sort(working.data.begin(), working.data.end(),
              [](const ModuleDataObject& a, const ModuleDataObject& b) {
                  return a.id < b.id;
              });
    working.revision = next_revision;
    *out = std::move(working);
    return true;
}

}  // namespace age::engine::codegen
