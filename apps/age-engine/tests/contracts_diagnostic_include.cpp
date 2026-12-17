// Standalone compile check: age/contracts/diagnostic.h must not depend on any
// other contracts header besides its own includes.
#include "age/contracts/diagnostic.h"

namespace age::engine::contracts_include_probe {
void diagnostic_header_compiles() {}
}  // namespace age::engine::contracts_include_probe
