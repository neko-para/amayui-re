#include "core/version.h"

#ifndef AGE_ENGINE_VERSION
#error "AGE_ENGINE_VERSION must be defined by the build (CMake project VERSION)"
#endif

namespace age::engine {

std::string_view version() noexcept {
    return AGE_ENGINE_VERSION;
}

}  // namespace age::engine
