#pragma once

#include <string_view>

namespace age::engine {

// Project version compiled from the CMake `project(... VERSION ...)` value.
[[nodiscard]] std::string_view version() noexcept;

}  // namespace age::engine
