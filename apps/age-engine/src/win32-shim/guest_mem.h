#pragma once

// Module 10 (win32-shim), slice 10-S1a: narrow checked guest memory adapter.
//
// Scope: just the u32/u64 read/write operations needed by the first startup
// shim slice. It checks each guest 4 KiB page through module 04's
// Arena::page()/host() instead of using unchecked memory helpers. A range is
// split page by page with 32-bit address arithmetic (including wraparound);
// every covered page must be committed and its protection must allow the
// access. Guard pages are rejected for read and write; image_code pages are
// rejected for write. All pages are validated before any byte is modified, so
// a failed operation changes no memory. The adapter never stores a host
// pointer in guest memory. This is a temporary narrow adapter: it is intended
// to be replaced by module 04's checked helper when that lands, and does not
// claim to be the complete 04 checked-memory implementation (no fault records,
// atomics, blocks or 8/16-bit helpers).

#include <cstdint>

#include "memory/arena.h"

namespace age::engine::win32_shim {

class GuestMem {
public:
    virtual ~GuestMem() = default;
    virtual bool read_u32(std::uint32_t ea, std::uint32_t* out) const noexcept = 0;
    virtual bool read_u64(std::uint32_t ea, std::uint64_t* out) const noexcept = 0;
    virtual bool write_u32(std::uint32_t ea, std::uint32_t value) noexcept = 0;
    virtual bool write_u64(std::uint32_t ea, std::uint64_t value) noexcept = 0;
};

// 04 Arena-backed implementation of the narrow adapter.
class ArenaGuestMem final : public GuestMem {
public:
    explicit ArenaGuestMem(mem::Arena& arena) noexcept : arena_(arena) {}

    bool read_u32(std::uint32_t ea, std::uint32_t* out) const noexcept override;
    bool read_u64(std::uint32_t ea, std::uint64_t* out) const noexcept override;
    bool write_u32(std::uint32_t ea, std::uint32_t value) noexcept override;
    bool write_u64(std::uint32_t ea, std::uint64_t value) noexcept override;

private:
    bool validate_range(std::uint32_t ea, std::uint32_t size,
                        bool write) const noexcept;

    mem::Arena& arena_;
};

}  // namespace age::engine::win32_shim
