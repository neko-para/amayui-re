// Compile-time contract probe for the handwritten shared headers in
// include/age/contracts/. It only checks that the headers compile and that
// the declared type/field relationships hold; it contains no business
// assertions and does not depend on the game, saves, or corpus.

#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "age/contracts/diagnostic.h"
#include "age/contracts/mode.h"
#include "age/contracts/module.h"
#include "age/contracts/types.h"

namespace age::engine::contracts_probe {

// ---- types.h: fixed-width aliases and 32-bit guest values ----
static_assert(sizeof(u8) == 1);
static_assert(sizeof(u16) == 2);
static_assert(sizeof(u32) == 4);
static_assert(sizeof(u64) == 8);

static_assert(std::is_same_v<g32, u32>);
static_assert(sizeof(g32) == 4 && !std::is_pointer_v<g32>);
static_assert(std::is_same_v<guest_ea, u32>);
static_assert(std::is_same_v<guest_fn32, u32>);
static_assert(sizeof(guest_ea) == 4 && !std::is_pointer_v<guest_ea>);
static_assert(sizeof(guest_fn32) == 4 && !std::is_pointer_v<guest_fn32>);
static_assert(std::is_same_v<ModuleId, u32>);
static_assert(std::is_same_v<FnId, u32>);
static_assert(std::is_same_v<AbiId, u32>);
static_assert(std::is_same_v<RootOwnerId, u32>);

// ---- mode.h: Mode / PlatformTarget / CheckPolicy ----
static_assert(std::is_same_v<std::underlying_type_t<Mode>, u8>);
static_assert(std::is_same_v<std::underlying_type_t<PlatformTarget>, u8>);
static_assert(std::is_same_v<std::underlying_type_t<CheckPolicy>, u8>);
static_assert(Mode::Stage0 != Mode::Full);
static_assert(PlatformTarget::WinX64Msvc != PlatformTarget::WinX64ClangCl);
static_assert(PlatformTarget::WinX64ClangCl != PlatformTarget::MacOsArm64);
static_assert(CheckPolicy::Auto != CheckPolicy::Checked);
static_assert(CheckPolicy::Checked != CheckPolicy::Unchecked);

// ---- diagnostic.h: unified Diagnostic fields ----
static_assert(std::is_same_v<decltype(Diagnostic::schema_version), u32>);
static_assert(std::is_same_v<decltype(Diagnostic::phase), std::string>);
static_assert(std::is_same_v<decltype(Diagnostic::code), std::string>);
static_assert(std::is_same_v<decltype(Diagnostic::severity), std::string>);
static_assert(std::is_same_v<decltype(Diagnostic::module), std::string>);
static_assert(std::is_same_v<decltype(Diagnostic::fn_ea), std::optional<guest_ea>>);
static_assert(std::is_same_v<decltype(Diagnostic::insn_ea), std::optional<guest_ea>>);
static_assert(std::is_same_v<decltype(Diagnostic::mnemonic), std::optional<std::string>>);
static_assert(std::is_same_v<decltype(Diagnostic::form), std::optional<std::string>>);
static_assert(std::is_same_v<decltype(Diagnostic::reason), std::string>);
static_assert(std::is_same_v<decltype(Diagnostic::candidates), std::vector<std::string>>);
static_assert(std::is_same_v<decltype(Diagnostic::report_anchor), std::string>);

// ---- module.h: RootKind / ModuleFnDesc / ModuleScope ----
static_assert(std::is_same_v<std::underlying_type_t<RootKind>, u8>);
static_assert(RootKind::Entry != RootKind::DllEntry);
static_assert(RootKind::DllEntry != RootKind::Export);
static_assert(RootKind::Export != RootKind::InitTable);
static_assert(RootKind::InitTable != RootKind::AtexitTarget);
static_assert(RootKind::AtexitTarget != RootKind::OtherAddressTaken);

template <typename T>
concept HasAbiIdMember = requires(T value) { value.abi_id; };
template <typename T>
concept HasGuestFn32Member = requires(T value) { value.guest_fn32; };

static_assert(!HasAbiIdMember<ModuleFnDesc>);
static_assert(!HasGuestFn32Member<ModuleFnDesc>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::ea), guest_ea>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::module_id), ModuleId>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::root_kind), RootKind>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::export_name), const char*>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::ordinal), u16>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::has_ordinal), bool>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::owner), RootOwnerId>);
static_assert(std::is_same_v<decltype(ModuleFnDesc::rva), u32>);

static_assert(
    std::is_same_v<decltype(ModuleScope::lifted_modules), std::vector<std::string>>);
static_assert(std::is_same_v<
              decltype(std::declval<const ModuleScope&>().includes(std::string_view{})),
              bool>);
static_assert(std::is_same_v<
              decltype(std::declval<const ModuleScope&>().includes(
                  std::declval<const ModuleScope&>())),
              bool>);
static_assert(std::is_same_v<
              decltype(std::declval<const ModuleScope&>() ==
                       std::declval<const ModuleScope&>()),
              bool>);

}  // namespace age::engine::contracts_probe

int main() {
    return 0;
}
