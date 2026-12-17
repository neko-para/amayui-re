// Standalone compile check: age/contracts/mode.h must not depend on any other
// contracts header besides its own includes.
#include "age/contracts/mode.h"

namespace age::engine::contracts_include_probe {
void mode_header_compiles() {}
}  // namespace age::engine::contracts_include_probe
