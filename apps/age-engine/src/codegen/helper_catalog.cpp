// Module 03 M1a-2 frozen HelperCatalog / P7TerminalSet
// (design-03-m1a-action-ir §6, H2/M-5).
#include "codegen/helper_catalog.h"

#include <algorithm>

namespace age::engine::codegen {

HelperCatalog make_m1a_helper_catalog() {
    HelperCatalog catalog;
    catalog.version = kM1aHelperCatalogVersion;
    HelperCapability rd32;
    rd32.id = HelperId::MemRd32;
    rd32.kind = HelperKind::MemoryRead;
    rd32.width_bits = 32;
    rd32.implemented = true;
    rd32.side_effect_free = true;
    rd32.may_fault = true;
    rd32.supports_linear_guest_address = true;
    HelperCapability rd8 = rd32;
    rd8.id = HelperId::MemRd8;
    rd8.width_bits = 8;
    HelperCapability wr32 = rd32;
    wr32.id = HelperId::MemWr32;
    wr32.kind = HelperKind::MemoryWrite;
    wr32.side_effect_free = false;
    catalog.capabilities = {rd32, rd8, wr32};
    return catalog;
}

P7TerminalSet make_m1a_terminal_set() {
    P7TerminalSet set;
    set.version = kM1aTerminalSetVersion;
    set.legal_actions = {
        action::ActionKind::Assign,       action::ActionKind::Load,
        action::ActionKind::Store,        action::ActionKind::IntOp,
        action::ActionKind::Compare,      action::ActionKind::Branch,
        action::ActionKind::Jump,         action::ActionKind::Return,
        action::ActionKind::CalleeSavedSave,
        action::ActionKind::CalleeSavedRestore,
    };
    set.reserved_actions = {action::ActionKind::AbiCall};
    set.legal_helpers = {HelperId::MemRd32, HelperId::MemRd8,
                         HelperId::MemWr32};
    set.helper_catalog_version = kM1aHelperCatalogVersion;
    return set;
}

P7TerminalSet make_m1b_terminal_set() {
    P7TerminalSet set = make_m1a_terminal_set();
    set.version = kM1bTerminalSetVersion;
    set.legal_actions.push_back(action::ActionKind::AbiCall);
    set.reserved_actions.clear();
    return set;
}

P7TerminalSet make_m4_terminal_set() {
    P7TerminalSet set = make_m1b_terminal_set();
    set.version = kM4TerminalSetVersion;
    set.legal_actions.push_back(action::ActionKind::ZeroReg);
    set.reserved_actions.clear();
    return set;
}

bool P7TerminalSet::is_legal_action(action::ActionKind kind) const noexcept {
    return std::find(legal_actions.begin(), legal_actions.end(), kind) !=
           legal_actions.end();
}

bool P7TerminalSet::is_reserved_action(action::ActionKind kind) const noexcept {
    return std::find(reserved_actions.begin(), reserved_actions.end(), kind) !=
           reserved_actions.end();
}

bool P7TerminalSet::is_legal_helper(HelperId id) const noexcept {
    return std::find(legal_helpers.begin(), legal_helpers.end(), id) !=
           legal_helpers.end();
}

namespace {

struct ExpectedHelperShape {
    HelperKind kind;
    u8 width_bits;
};

ExpectedHelperShape expected_shape(HelperId id) {
    switch (id) {
        case HelperId::MemRd32:
            return {HelperKind::MemoryRead, 32};
        case HelperId::MemRd8:
            return {HelperKind::MemoryRead, 8};
        case HelperId::MemWr32:
            return {HelperKind::MemoryWrite, 32};
    }
    return {HelperKind::MemoryRead, 0};
}

}  // namespace

bool P7TerminalSet::accepts(const action::ActionNode& node,
                            const HelperCatalog& catalog) const {
    if (catalog.version != helper_catalog_version) {
        return false;  // catalog version drift invalidates the frozen set
    }
    if (is_reserved_action(node.kind)) {
        return false;  // M1a never accepts the reserved AbiCall slot
    }
    if (!is_legal_action(node.kind)) {
        return false;
    }
    for (const action::Requirement& requirement : node.requirements) {
        if (requirement.kind != action::Requirement::Kind::Helper) {
            return false;  // only helper requirements are verifiable in M1a
        }
        const HelperId id = static_cast<HelperId>(requirement.id);
        if (!is_legal_helper(id)) {
            return false;
        }
        const ExpectedHelperShape shape = expected_shape(id);
        bool found = false;
        for (const HelperCapability& capability : catalog.capabilities) {
            if (capability.id != id) {
                continue;
            }
            found = capability.implemented && capability.kind == shape.kind &&
                    capability.width_bits == shape.width_bits;
            break;
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

}  // namespace age::engine::codegen
