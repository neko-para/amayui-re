// Module 03 M1a HelperCatalog / P7TerminalSet frozen initial version
// (design-03-m1a-action-ir §6, parent decisions H2/M-5).
//
// Read-only capability data, not a pass: P1/A1 do not read it and M1a does not
// implement P6/helper selection. The AbiCall slot exists only in
// reserved_actions; nothing in M1a accepts or produces it. No helper/out
// implementation or new capability is added here.
#pragma once

#include <vector>

#include "codegen/action_ir.h"
#include "codegen/pass_types.h"

namespace age::engine::codegen {

enum class HelperId : u8 { MemRd32, MemRd8, MemWr32 };  // semantic capability id
enum class HelperKind : u8 { MemoryRead, MemoryWrite };

struct HelperCapability {
    HelperId id = HelperId::MemRd32;
    HelperKind kind = HelperKind::MemoryRead;
    u8 width_bits = 32;
    bool implemented = true;
    bool side_effect_free = true;
    bool may_fault = true;
    bool supports_linear_guest_address = true;
};

using CatalogVersion = Revision;
inline constexpr CatalogVersion kM1aHelperCatalogVersion = 1;

struct HelperCatalog {
    CatalogVersion version = kM1aHelperCatalogVersion;
    std::vector<HelperCapability> capabilities;  // sorted by HelperId
};

// Initial frozen catalog: MemRd32, MemRd8, MemWr32 only (no new helpers).
HelperCatalog make_m1a_helper_catalog();

struct TerminalSetVersion {
    u32 value = 1;
    friend bool operator==(const TerminalSetVersion&,
                           const TerminalSetVersion&) = default;
};

struct P7TerminalSet {
    TerminalSetVersion version{};
    // legal_actions: currently available M1a actions; reserved_actions: M1b
    // reserved slots that M1a explicitly does not accept.
    std::vector<action::ActionKind> legal_actions;
    std::vector<action::ActionKind> reserved_actions;
    std::vector<HelperId> legal_helpers;
    CatalogVersion helper_catalog_version = kM1aHelperCatalogVersion;

    bool is_legal_action(action::ActionKind kind) const noexcept;
    bool is_reserved_action(action::ActionKind kind) const noexcept;
    bool is_legal_helper(HelperId id) const noexcept;
    // Membership check: reserved/unlisted kind, catalog version mismatch, or
    // an unlisted/unimplemented helper requirement => false (never silently
    // accepted).
    bool accepts(const action::ActionNode& node,
                 const HelperCatalog& catalog) const;
};

inline constexpr TerminalSetVersion kM1aTerminalSetVersion{1};
inline constexpr TerminalSetVersion kM1bTerminalSetVersion{2};
// M4 test-only terminal set version: v2 legal actions + ZeroReg. The product
// keeps v2; this set is only constructed by test pipelines / P6(v3) probes.
inline constexpr TerminalSetVersion kM4TerminalSetVersion{3};

// Initial frozen terminal set: legal_actions = Assign, Load, Store, IntOp,
// Compare, Branch, Jump, Return, CalleeSavedSave, CalleeSavedRestore;
// reserved_actions = AbiCall; legal_helpers = MemRd32/MemRd8/MemWr32.
P7TerminalSet make_m1a_terminal_set();

// M1b frozen terminal set v2 (data only; P6/P7 are M1b-1b): legal_actions =
// M1a legal actions + AbiCall; reserved_actions empty; same helper set/catalog.
P7TerminalSet make_m1b_terminal_set();

// M4 test-only terminal set v3: v2 legal actions + ZeroReg; reserved_actions
// empty; same helper set/catalog (no new helpers).
P7TerminalSet make_m4_terminal_set();

}  // namespace age::engine::codegen
