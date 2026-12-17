#pragma once

#include "age/contracts/types.h"

namespace age::engine {

// Build mode (design 12 §4.1 values, §3.4.1 config item). Mode is a build
// configuration; there is no runtime mode switch.
enum class Mode : u8 {
    Stage0,
    Full,
};

// Build target (design 12 §4.1 values, §3.4.1 config item).
enum class PlatformTarget : u8 {
    WinX64Msvc,
    WinX64ClangCl,
    MacOsArm64,
};

// Check policy projected from Mode (design 12 §4.1, §3.4.1; A19).
enum class CheckPolicy : u8 {
    Auto,
    Checked,
    Unchecked,
};

}  // namespace age::engine
