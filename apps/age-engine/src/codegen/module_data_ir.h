// Module 03 M1a minimal ModuleProgram/ModuleDataObject/DataDelta seam
// (design-03-m1a-action-ir §5.6, parent decision H4).
//
// Only generic data-object lifecycle/identity/version/transaction lives here.
// ImportDecision/M0-M2/ModuleCodegenResult/12/IAT and real module data are
// explicitly out of M1a (M6).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "codegen/pass_types.h"

namespace age::engine::codegen {

enum class DataKind : u8 {
    Constant,
    Mutable,
    Table,
    ImportTable,
    ConstantPool,
    Stub,
    RelocationBlob,
    Other,
};

enum class DataStorage : u8 { HostGlobal, GuestAddressed, ExternalRuntime };
enum class DataVisibility : u8 { Internal, Module, External };
enum class MaterializationState : u8 {
    NotRequired,
    Required,
    LogicalSpec,
    Finalized,
    Failed,
};
enum class DataUpdateKind : u8 { Insert, Update, Retire };

struct ModuleDataObject {
    DataId id;
    std::string display_name;  // display only, never a key
    DataKind kind = DataKind::Other;
    DataStorage storage = DataStorage::HostGlobal;
    DataVisibility visibility = DataVisibility::Internal;
    bool mutable_data = false;
    bool address_significant = false;
    bool escaped = false;
    bool root = false;
    Owner owner = Owner::Unknown;
    PassId producer_pass;
    Revision revision = 0;
    MaterializationState materialization = MaterializationState::NotRequired;
    // M1a freezes only these lifecycle/identity fields.
};

struct ModuleProgram {
    Revision revision = 0;
    std::vector<ModuleDataObject> data;  // current objects sorted by DataId
};

struct DataDelta {
    DataUpdateKind kind = DataUpdateKind::Update;
    DataId id;
    Revision old_revision = 0;
    std::optional<ModuleDataObject> data;  // Insert/Update required; Retire empty
    std::string reason;
    std::vector<SourceRef> provenance;
};

// Current object lookup (nullptr when absent).
const ModuleDataObject* find_module_data(const ModuleProgram& program,
                                         DataId id);

// Resolve a (id, revision) reference against the current program. After
// update/retire an old revision does not resolve.
bool resolve_module_data(const ModuleProgram& program, DataId id,
                         Revision revision, const ModuleDataObject** out);

// Validate and apply deltas on a copy of base (no in-place mutation). Insert
// requires a fresh id and data.producer_pass == producer_pass; Update requires
// an existing object produced by producer_pass, matching old_revision and data;
// Retire requires an existing object with matching old_revision and refuses
// root/address_significant objects. Duplicate ids in one batch and duplicate
// producers (Insert of an existing id / Update by a non-producer) are
// rejected. On success out->revision == next_revision and objects are sorted
// by DataId; on failure *out is untouched. diagnostics may be null.
bool apply_data_deltas(const ModuleProgram& base,
                       const std::vector<DataDelta>& deltas,
                       const PassId& producer_pass, Revision next_revision,
                       ModuleProgram* out,
                       std::vector<PassDiagnostic>* diagnostics);

}  // namespace age::engine::codegen
