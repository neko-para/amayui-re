#include "win32-shim/guest_mem.h"

#include <cstring>

namespace age::engine::win32_shim {
namespace {

bool page_allows_read(mem::PageInfo info) noexcept {
    if (info.state != mem::PageState::Committed) return false;
    if (info.guard) return false;
    switch (info.prot) {
        case mem::Prot::Read:
        case mem::Prot::ReadWrite:
        case mem::Prot::ReadExecute:
        case mem::Prot::ReadWriteExecute:
            return true;
        default:
            return false;
    }
}

bool page_allows_write(mem::PageInfo info) noexcept {
    if (info.state != mem::PageState::Committed) return false;
    if (info.guard || info.image_code) return false;
    switch (info.prot) {
        case mem::Prot::ReadWrite:
        case mem::Prot::ReadWriteExecute:
            return true;
        default:
            return false;
    }
}

}  // namespace

bool ArenaGuestMem::validate_range(std::uint32_t ea, std::uint32_t size,
                                   bool write) const noexcept {
    std::uint32_t address = ea;
    std::uint32_t remaining = size;
    while (remaining > 0) {
        const mem::PageInfo info = arena_.page(address);
        if (!(write ? page_allows_write(info) : page_allows_read(info))) {
            return false;
        }
        const std::uint32_t page_offset =
            address & (mem::kGuestPageSize - 1u);
        const std::uint32_t in_page = mem::kGuestPageSize - page_offset;
        const std::uint32_t step = remaining < in_page ? remaining : in_page;
        address += step;  // 32-bit wrap is part of guest address arithmetic
        remaining -= step;
    }
    return true;
}

bool ArenaGuestMem::read_u32(std::uint32_t ea, std::uint32_t* out) const noexcept {
    if (out == nullptr) return false;
    if (!validate_range(ea, 4, false)) return false;
    std::uint32_t value = 0;
    std::uint32_t address = ea;
    for (std::uint32_t i = 0; i < 4; ++i) {
        std::uint8_t byte = 0;
        const std::uint8_t* host = arena_.host(address);
        if (host == nullptr) return false;
        std::memcpy(&byte, host, 1);
        value |= static_cast<std::uint32_t>(byte) << (8u * i);
        address += 1;
    }
    *out = value;
    return true;
}

bool ArenaGuestMem::read_u64(std::uint32_t ea, std::uint64_t* out) const noexcept {
    if (out == nullptr) return false;
    if (!validate_range(ea, 8, false)) return false;
    std::uint64_t value = 0;
    std::uint32_t address = ea;
    for (std::uint32_t i = 0; i < 8; ++i) {
        std::uint8_t byte = 0;
        const std::uint8_t* host = arena_.host(address);
        if (host == nullptr) return false;
        std::memcpy(&byte, host, 1);
        value |= static_cast<std::uint64_t>(byte) << (8u * i);
        address += 1;
    }
    *out = value;
    return true;
}

bool ArenaGuestMem::write_u32(std::uint32_t ea, std::uint32_t value) noexcept {
    if (!validate_range(ea, 4, true)) return false;
    std::uint32_t address = ea;
    // All host pointers are checked before the first byte is written so a
    // failed operation cannot leave a partial write behind.
    for (std::uint32_t i = 0; i < 4; ++i) {
        if (arena_.host(address) == nullptr) return false;
        address += 1;
    }
    address = ea;
    for (std::uint32_t i = 0; i < 4; ++i) {
        const std::uint8_t byte =
            static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu);
        std::uint8_t* host = arena_.host(address);
        std::memcpy(host, &byte, 1);
        address += 1;
    }
    return true;
}

bool ArenaGuestMem::write_u64(std::uint32_t ea, std::uint64_t value) noexcept {
    if (!validate_range(ea, 8, true)) return false;
    std::uint32_t address = ea;
    // All host pointers are checked before the first byte is written so a
    // failed operation cannot leave a partial write behind.
    for (std::uint32_t i = 0; i < 8; ++i) {
        if (arena_.host(address) == nullptr) return false;
        address += 1;
    }
    address = ea;
    for (std::uint32_t i = 0; i < 8; ++i) {
        const std::uint8_t byte =
            static_cast<std::uint8_t>((value >> (8u * i)) & 0xFFu);
        std::uint8_t* host = arena_.host(address);
        std::memcpy(host, &byte, 1);
        address += 1;
    }
    return true;
}

}  // namespace age::engine::win32_shim
