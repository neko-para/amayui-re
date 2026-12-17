// Standalone compile check: age/contracts/module.h must not depend on any
// other contracts header besides its own includes.
#include "age/contracts/module.h"

namespace age::engine::contracts_include_probe {
void module_header_compiles() {}
}  // namespace age::engine::contracts_include_probe
