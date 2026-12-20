// Module 03 M1a-2 AnalysisStore + canonical dependency keys
// (design-03-m1a-action-ir §5.1/§5.2; M-1 key invalidation, M-2 commit).
#include "codegen/analysis_store.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

namespace age::engine::codegen {

namespace {

bool fail_with(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

bool dependency_shape_valid(const InputDependency& dep) {
    switch (dep.kind) {
        case InputKind::Machine:
        case InputKind::Action:
            return dep.unit.kind == UnitKind::Function;
        case InputKind::ModuleFacts:
            return dep.unit.kind == UnitKind::Module;
        case InputKind::ModuleData:
            return dep.unit.kind == UnitKind::DataObject && dep.unit.id != 0;
        case InputKind::Plan:
            return dep.unit.kind == UnitKind::Plan &&
                   dep.plan.kind != PlanKind::None &&
                   dep.plan.id == dep.unit.id;
        case InputKind::HelperCatalog:
            return dep.unit.kind == UnitKind::HelperCatalog;
        case InputKind::Policy:
            return dep.unit.kind == UnitKind::Policy;
        case InputKind::CallerAbi:
            // M2 stamp dependency (D-M2-3): Function-unit only, just like
            // Machine/Action function input revisions (H-1).
            return dep.unit.kind == UnitKind::Function;
        case InputKind::TerminalSet:
        case InputKind::ValidationInputs:
        case InputKind::LoweringBinding:
            // M1b requirement/accessor kinds are never CacheStamp dependencies.
            return false;
    }
    return false;
}

}  // namespace

DependencyKey dependency_key(const InputDependency& dependency) {
    DependencyKey key;
    key.kind = dependency.kind;
    key.unit = dependency.unit;
    key.plan_kind = dependency.plan.kind;
    key.plan_id = dependency.plan.id;
    return key;
}

bool canonicalize(CacheStamp* stamp, std::string* error) {
    if (stamp == nullptr) {
        return fail_with(error, "null stamp");
    }
    std::vector<InputDependency>& deps = stamp->deps;
    std::sort(deps.begin(), deps.end());
    std::map<DependencyKey, InputDependency> by_key;
    std::vector<InputDependency> unique;
    unique.reserve(deps.size());
    for (const InputDependency& dep : deps) {
        if (!dependency_shape_valid(dep)) {
            return fail_with(error, "dependency unit/plan shape mismatch");
        }
        const DependencyKey key = dependency_key(dep);
        const auto it = by_key.find(key);
        if (it != by_key.end()) {
            if (!(it->second == dep)) {
                return fail_with(error,
                                 "conflicting revisions for one dependency key");
            }
            continue;  // identical duplicate merges
        }
        by_key.emplace(key, dep);
        unique.push_back(dep);
    }
    // Policy id consistency (at most one Policy dependency, matching stamp.policy).
    int policy_count = 0;
    const InputDependency* policy_actual = nullptr;
    for (const InputDependency& dep : unique) {
        if (dep.kind == InputKind::Policy) {
            ++policy_count;
            policy_actual = &dep;
        }
    }
    if (policy_count > 1) {
        return fail_with(error, "multiple Policy dependencies");
    }
    if (policy_count == 1) {
        if (stamp->policy == PolicyId::None) {
            return fail_with(error, "Policy dependency without stamp policy");
        }
        if (policy_actual->unit.module != 0 ||
            policy_actual->unit.id != static_cast<u64>(stamp->policy)) {
            return fail_with(error,
                             "Policy dependency does not match stamp policy");
        }
    }
    // L-1: a non-None policy stamp must carry exactly one matching Policy dep;
    // otherwise a policy-revision change could silently reuse the entry.
    if (stamp->policy != PolicyId::None && policy_count == 0) {
        return fail_with(error,
                         "non-None policy stamp requires a Policy dependency");
    }
    deps.swap(unique);
    return true;
}

bool make_cache_stamp(const InputVersions& current,
                      std::initializer_list<InputKind> kinds, CacheStamp* out,
                      std::string* error) {
    if (out == nullptr) {
        return fail_with(error, "null stamp output");
    }
    std::vector<InputDependency> deps;
    for (const InputKind kind : kinds) {
        bool found = false;
        for (const InputDependency& dep : current.deps) {
            if (dep.kind == kind) {
                deps.push_back(dep);
                found = true;
            }
        }
        if (!found) {
            return fail_with(error, "missing declared dependency kind");
        }
    }
    CacheStamp stamp;
    // L-1: every non-None policy analysis stamp depends on exactly one Policy
    // dependency matching current.policy, even when kinds did not list Policy.
    if (current.policy != PolicyId::None) {
        const InputDependency* policy_dep = nullptr;
        int policy_count = 0;
        for (const InputDependency& dep : current.deps) {
            if (dep.kind == InputKind::Policy) {
                policy_dep = &dep;
                ++policy_count;
            }
        }
        if (policy_count != 1 || policy_dep->unit.module != 0 ||
            policy_dep->unit.id != static_cast<u64>(current.policy)) {
            return fail_with(
                error,
                "current non-None policy requires exactly one matching Policy "
                "dependency");
        }
        bool already_included = false;
        for (const InputDependency& dep : deps) {
            if (dep.kind == InputKind::Policy) {
                already_included = true;
                break;
            }
        }
        if (!already_included) {
            deps.push_back(*policy_dep);
        }
    }
    stamp.deps = std::move(deps);
    stamp.policy = current.policy;
    if (!canonicalize(&stamp, error)) {
        return false;
    }
    *out = std::move(stamp);
    return true;
}

void AnalysisStore::invalidate_dependents(const DependencyKey& key) {
    for (auto it = entries_.begin(); it != entries_.end();) {
        bool affected = false;
        for (const InputDependency& dep : it->second.stamp.deps) {
            if (dependency_key(dep) == key) {
                affected = true;
                break;
            }
        }
        if (affected) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
}

void AnalysisStore::invalidate_all() { entries_.clear(); }

bool AnalysisStore::find_entry_stamp(const AnalysisIdentity& id,
                                     CacheStamp* out) const {
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        return false;
    }
    if (out != nullptr) {
        *out = it->second.stamp;
    }
    return true;
}

bool AnalysisStore::preflight_commit(
    const AnalysisCommitPlan& plan,
    std::vector<PassDiagnostic>* diagnostics) const {
    const auto fail = [&](const char* code, std::string reason) {
        if (diagnostics != nullptr) {
            PassDiagnostic diagnostic;
            diagnostic.code = code;
            diagnostic.form = "analysis_store";
            diagnostic.reason = std::move(reason);
            diagnostics->push_back(std::move(diagnostic));
        }
        return false;
    };
    std::set<AnalysisIdentity> published;
    for (const AnalysisSubmission& submission : plan.publish) {
        if (submission.id.id == AnalysisId::None) {
            return fail("analysis_store.id_none", "analysis identity None");
        }
        if (!submission.value.has_value()) {
            return fail("analysis_store.value_empty", "analysis value is empty");
        }
        if (!analysis_value_type_matches(submission.id.id,
                                         submission.value.type())) {
            return fail("analysis_store.type_mismatch",
                        "analysis value type does not match AnalysisId");
        }
        CacheStamp canonical = submission.stamp;
        std::string error;
        if (!canonicalize(&canonical, &error)) {
            return fail("analysis_store.stamp", std::move(error));
        }
        if (!published.insert(submission.id).second) {
            return fail("analysis_store.duplicate_identity",
                        "duplicate published analysis identity");
        }
    }
    return true;
}

void AnalysisStore::commit_preflighted(const AnalysisCommitPlan& plan) {
    // Copy-on-swap: build the next map, then swap once. No failure path.
    std::map<AnalysisIdentity, Entry> next = entries_;
    std::set<DependencyKey> keys(plan.invalidate.begin(), plan.invalidate.end());
    for (auto it = next.begin(); it != next.end();) {
        bool affected = false;
        for (const InputDependency& dep : it->second.stamp.deps) {
            if (keys.count(dependency_key(dep)) != 0) {
                affected = true;
                break;
            }
        }
        if (affected) {
            it = next.erase(it);
        } else {
            ++it;
        }
    }
    for (const AnalysisSubmission& submission : plan.publish) {
        CacheStamp canonical = submission.stamp;
        std::string error;
        if (!canonicalize(&canonical, &error) ||
            !submission.value.has_value() ||
            !analysis_value_type_matches(submission.id.id,
                                         submission.value.type())) {
            return;  // programming error after preflight: leave store unchanged
        }
        Entry entry;
        entry.stamp = std::move(canonical);
        entry.value = submission.value;
        next[submission.id] = std::move(entry);
    }
    entries_.swap(next);
}

}  // namespace age::engine::codegen
