#pragma once

// Self-contained SHA-256 (FIPS 180-4) for module 01 (loader) L0a: the PE
// reader records the digest of the exact bytes it parsed. This slice adds no
// dependency for the digest; the algorithm is a public standard and is
// independent of the old emulator-lift implementation.

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "age/contracts/types.h"

namespace age::engine::loader {

std::array<u8, 32> sha256(const void* data, std::size_t size);
std::array<u8, 32> sha256(const std::vector<u8>& data);

// Lowercase hexadecimal, two characters per byte.
std::string to_hex(const u8* bytes, std::size_t n);
std::string to_hex(const std::array<u8, 32>& digest);
std::string sha256_hex(const void* data, std::size_t size);

}  // namespace age::engine::loader
