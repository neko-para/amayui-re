// Standalone compile check: age/contracts/types.h must not depend on any other
// contracts header.
#include "age/contracts/types.h"

namespace age::engine::contracts_include_probe {
void types_header_compiles() {}
}  // namespace age::engine::contracts_include_probe
