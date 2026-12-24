// Hand-written host ("host_override") bodies for two ANSI CRT locale helpers:
//   __crtGetStringTypeA_stat  0x004F9988
//     (localeinfo_struct *, dwInfoType, lpMultiByteStr, cbMultiByte,
//      lpCharType, code_page, bError) -> BOOL/u32
//   __crtLCMapStringA_stat   0x004F9E68
//     (localeinfo_struct *, Locale, dwMapFlags, lpSrcStr, cchSrc,
//      lpDestStr, cchDest, code_page, bError) -> int/u32
//
// Both guest functions are stdcall-style CRT stat wrappers (cdecl caller
// cleanup in the generated ABI; 7 and 9 32-bit stack arguments respectively).
// The machine code converts the ANSI input to a temporary UTF-16 buffer with
// MultiByteToWideChar, calls GetStringTypeW or LCMapStringW on it, and for
// lcmap converts back with WideCharToMultiByte.  The original temporary buffer
// uses _malloca/__alloca_probe_16; this host version keeps only the observable
// guest memory and Win32 contract, reusing the deterministic code-page tables
// and case/classification logic in runtime/win32/kernel32_locale_misc.cpp.
//
// Behaviour matched to the machine code:
//   * code_page == 0 resolves to [ [localeinfo_struct*] + 4 ] (guest reads).
//   * bError != 0 selects MB_PRECOMPOSED|MB_ERR_INVALID_CHARS (9) for the
//     first sizing MultiByteToWideChar; the second conversion uses
//     MB_PRECOMPOSED (1) as the original does.
//   * GetStringTypeA: cchSrc <= 0 is passed through to MultiByteToWideChar
//     (0 fails as invalid parameter; -1 scans through the NUL terminator, so
//     the NUL unit is classified too); the wide count returned by the second
//     conversion is the cchSrc given to GetStringTypeW.
//   * LCMapStringA: when cchSrc > 0 the original scans up to cchSrc bytes and
//     truncates cchSrc to first-NUL+1 when a NUL is present (otherwise keeps
//     cchSrc); cchSrc == -1 is left alone.
//   * The shared LCMapStringW shim supports only LCMAP_LOWERCASE (0x100) and
//     LCMAP_UPPERCASE (0x200); it fails closed (returns 0) for any other
//     flag, including LCMAP_SORTKEY (0x400).  There is therefore no sort-key
//     branch here: the first sizing query returns 0 and LCMapStringA returns
//     0 without writing the destination.  For the supported case the first
//     query gives the mapped UTF-16 count; the mapping goes into a temporary
//     wide buffer and WideCharToMultiByte runs with cchDest == 0 as the
//     sizing query, while a non-zero cchDest writes to the guest destination.
//   * Allocation failure or a failed conversion follows the original return
//     path (0 for GetStringTypeA / early conversions, queried count for the
//     post-query lcmap cleanup paths).

#include "functions.hpp"
#include "runtime/age_engine_generated_runtime.hpp"
#include "win32_shims.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace age::generated {
namespace {

constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kMaxGuestStringBytes = 65536u;

[[noreturn]] void fail_guest_range(const char* name, const char* which,
                                   std::uint32_t address, std::uint32_t size) {
    std::fprintf(stderr,
                 "age-engine host_fn %s: invalid guest %s range "
                 "[0x%08X, +0x%08X)\n",
                 name, which, static_cast<unsigned>(address),
                 static_cast<unsigned>(size));
    std::fflush(stderr);
    std::abort();
}

std::uint32_t read_guest_u32(const char* name, const char* which,
                             std::uint32_t address) {
    const auto value =
        ::age::runtime::current_process().memory().rd32(address);
    if (!value.has_value()) {
        fail_guest_range(name, which, address, 4u);
    }
    return *value;
}

// Resolves the effective code page exactly as the CRT stat wrappers do: a zero
// code_page argument comes from localeinfo_struct's first pointer's +4 field.
std::uint32_t resolve_stat_code_page(const char* name,
                                     std::uint32_t localeinfo,
                                     std::uint32_t code_page) {
    if (code_page != 0u) return code_page;
    const std::uint32_t locale_data =
        read_guest_u32(name, "localeinfo_struct pointer field", localeinfo);
    const std::uint64_t field_ea =
        static_cast<std::uint64_t>(locale_data) + 4u;
    if (field_ea > 0xFFFFFFFFull) {
        fail_guest_range(name, "localeinfo code_page field",
                         locale_data, 8u);
    }
    return read_guest_u32(name, "localeinfo code_page field",
                          static_cast<std::uint32_t>(field_ea));
}

bool read_source_byte(::age::runtime::MemoryArena& memory,
                      std::uint32_t source, std::uint32_t offset,
                      std::uint8_t* out) {
    const std::uint64_t ea =
        static_cast<std::uint64_t>(source) + offset;
    if (ea > 0xFFFFFFFFull) return false;
    const auto byte = memory.rd8(static_cast<std::uint32_t>(ea));
    if (!byte.has_value()) return false;
    *out = *byte;
    return true;
}

// The runtime's MultiByteToWideChar decodes a 0x00 ANSI byte as U+FFFD (its
// single-byte helper uses 0 as the "unmapped" sentinel), while Windows and the
// MSVC CRT keep embedded/terminating NULs as U+0000.  Both CRT helpers need
// that contract, especially cchSrc == -1 (the terminator is part of the
// converted count and gets classified) and LCMapStringA's NUL-inclusive
// clamp.  These two wrappers keep the shared shim's code-page tables and flag
// validation, but split the guest input at NUL bytes: each non-NUL run is
// converted by the shim and each NUL contributes one U+0000 unit.  Inputs
// without NULs (and invalid argument shapes) go straight to the shim.
std::uint32_t query_ansi_wide(::age::runtime::ThreadCtx& thread,
                              std::uint32_t code_page, std::uint32_t flags,
                              std::uint32_t source, std::int32_t cch) {
    auto& memory = ::age::runtime::current_process().memory();
    const auto direct = [&]() {
        return ::age::runtime::win32::kernel32::MultiByteToWideChar(
            thread, code_page, flags, source,
            static_cast<std::uint32_t>(cch), 0u, 0u);
    };
    if (source == 0u || cch == 0 || cch < -1) return direct();
    std::uint32_t length = 0u;
    if (cch == -1) {
        bool found = false;
        for (std::uint32_t offset = 0u; offset < kMaxGuestStringBytes;
             ++offset) {
            std::uint8_t byte = 0u;
            if (!read_source_byte(memory, source, offset, &byte)) {
                return direct();
            }
            if (byte == 0u) {
                length = offset + 1u;
                found = true;
                break;
            }
        }
        if (!found) return direct();
    } else {
        length = static_cast<std::uint32_t>(cch);
        bool has_nul = false;
        for (std::uint32_t offset = 0u; offset < length; ++offset) {
            std::uint8_t byte = 0u;
            if (!read_source_byte(memory, source, offset, &byte)) {
                return direct();
            }
            if (byte == 0u) has_nul = true;
        }
        if (!has_nul) return direct();
    }

    std::uint64_t total = 0u;
    std::uint32_t segment_start = 0u;
    for (std::uint32_t offset = 0u; offset < length; ++offset) {
        std::uint8_t byte = 0u;
        if (!read_source_byte(memory, source, offset, &byte)) {
            return direct();
        }
        if (byte != 0u) continue;
        if (offset > segment_start) {
            const std::uint32_t segment_length = offset - segment_start;
            const std::uint32_t segment_address = static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(source) + segment_start);
            const std::uint32_t units =
                ::age::runtime::win32::kernel32::MultiByteToWideChar(
                    thread, code_page, flags, segment_address,
                    segment_length, 0u, 0u);
            if (units == 0u) return 0u;
            total += units;
            if (total > 0xFFFFFFFFull) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
        }
        ++total;  // the NUL byte maps to one U+0000 unit
        if (total > 0xFFFFFFFFull) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
        segment_start = offset + 1u;
    }
    if (segment_start < length) {
        const std::uint32_t segment_length = length - segment_start;
        const std::uint32_t segment_address = static_cast<std::uint32_t>(
            static_cast<std::uint64_t>(source) + segment_start);
        const std::uint32_t units =
            ::age::runtime::win32::kernel32::MultiByteToWideChar(
                thread, code_page, flags, segment_address, segment_length, 0u,
                0u);
        if (units == 0u) return 0u;
        total += units;
        if (total > 0xFFFFFFFFull) {
            thread.last_error = kErrorInvalidParameter;
            return 0u;
        }
    }
    return static_cast<std::uint32_t>(total);
}

std::uint32_t convert_ansi_to_wide(::age::runtime::ThreadCtx& thread,
                                   std::uint32_t code_page,
                                   std::uint32_t flags, std::uint32_t source,
                                   std::int32_t cch, std::uint32_t dest,
                                   std::uint32_t dest_units) {
    auto& memory = ::age::runtime::current_process().memory();
    const auto direct = [&]() {
        return ::age::runtime::win32::kernel32::MultiByteToWideChar(
            thread, code_page, flags, source,
            static_cast<std::uint32_t>(cch), dest, dest_units);
    };
    if (source == 0u || cch == 0 || cch < -1) return direct();
    std::uint32_t length = 0u;
    if (cch == -1) {
        bool found = false;
        for (std::uint32_t offset = 0u; offset < kMaxGuestStringBytes;
             ++offset) {
            std::uint8_t byte = 0u;
            if (!read_source_byte(memory, source, offset, &byte)) {
                return direct();
            }
            if (byte == 0u) {
                length = offset + 1u;
                found = true;
                break;
            }
        }
        if (!found) return direct();
    } else {
        length = static_cast<std::uint32_t>(cch);
        bool has_nul = false;
        for (std::uint32_t offset = 0u; offset < length; ++offset) {
            std::uint8_t byte = 0u;
            if (!read_source_byte(memory, source, offset, &byte)) {
                return direct();
            }
            if (byte == 0u) has_nul = true;
        }
        if (!has_nul) return direct();
    }

    std::uint32_t unit_offset = 0u;
    std::uint32_t segment_start = 0u;
    for (std::uint32_t offset = 0u; offset <= length; ++offset) {
        const bool at_end = (offset == length);
        std::uint8_t byte = 0u;
        if (!at_end &&
            !read_source_byte(memory, source, offset, &byte)) {
            return 0u;
        }
        if (!at_end && byte != 0u) continue;
        if (offset > segment_start) {
            if (unit_offset >= dest_units) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            const std::uint32_t segment_length = offset - segment_start;
            const std::uint32_t segment_address = static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(source) + segment_start);
            const std::uint64_t dest_ea =
                static_cast<std::uint64_t>(dest) +
                static_cast<std::uint64_t>(unit_offset) * 2u;
            if (dest_ea > 0xFFFFFFFFull) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            const std::uint32_t got =
                ::age::runtime::win32::kernel32::MultiByteToWideChar(
                    thread, code_page, flags, segment_address, segment_length,
                    static_cast<std::uint32_t>(dest_ea),
                    dest_units - unit_offset);
            if (got == 0u) return 0u;
            if (got > dest_units - unit_offset) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            unit_offset += got;
        }
        if (!at_end) {
            if (unit_offset >= dest_units) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            const std::uint64_t dest_ea =
                static_cast<std::uint64_t>(dest) +
                static_cast<std::uint64_t>(unit_offset) * 2u;
            if (dest_ea > 0xFFFFFFFFull ||
                !memory.wr16(static_cast<std::uint32_t>(dest_ea), 0u)) {
                thread.last_error = kErrorInvalidParameter;
                return 0u;
            }
            ++unit_offset;
        }
        segment_start = offset + 1u;
    }
    return unit_offset;
}

// Temporary guest page allocation standing in for the original stack/heap
// _malloca buffer.  It is released before returning and holds only the
// intermediate UTF-16 text; no guest-visible state survives.
class GuestScratch {
public:
    explicit GuestScratch(::age::runtime::MemoryArena& memory)
        : memory_(&memory) {}
    ~GuestScratch() {
        if (address_ != 0u) {
            static_cast<void>(memory_->virtual_free(
                address_, 0u, ::age::runtime::MemoryArena::FreeMode::Release));
        }
    }
    GuestScratch(const GuestScratch&) = delete;
    GuestScratch& operator=(const GuestScratch&) = delete;

    // Returns 0 on failure.  bytes > 0 is required.
    std::uint32_t allocate(std::uint32_t bytes) {
        address_ = memory_->virtual_alloc(
            0u, bytes, ::age::runtime::MemoryArena::AllocMode::ReserveCommit,
            ::age::runtime::MemoryProtection::ReadWrite);
        return address_;
    }

    std::uint32_t address() const noexcept { return address_; }

private:
    ::age::runtime::MemoryArena* memory_;
    std::uint32_t address_ = 0u;
};

// The shared MultiByteToWideChar shim validates code_page (and the conversion
// flags) at its entry.  query_ansi_wide/convert_ansi_to_wide call the shim
// only for non-NUL runs, so an input made entirely of NUL bytes would never
// reach that validation.  Probe the shim once with an ASCII 'A' in a one-byte
// guest scratch cell: a valid code page converts it, while an unsupported
// code_page (or invalid flag shape) fails closed so the caller can return 0
// without touching any output.  The scratch cell is released by RAII.
bool ansi_code_page_supported(::age::runtime::ThreadCtx& thread,
                              std::uint32_t code_page, std::uint32_t flags) {
    auto& memory = ::age::runtime::current_process().memory();
    GuestScratch probe(memory);
    const std::uint32_t cell = probe.allocate(1u);
    if (cell == 0u) return false;
    if (!memory.wr8(cell, static_cast<std::uint8_t>('A'))) return false;
    return ::age::runtime::win32::kernel32::MultiByteToWideChar(
               thread, code_page, flags, cell, 1u, 0u, 0u) != 0u;
}

// The original __crtLCMapStringA_stat clamps a positive cchSrc to one past the
// first NUL byte within the cchSrc-byte slice (the count then includes the
// NUL).  Without a NUL in the slice (and for cchSrc <= 0) it is unchanged.
std::int32_t trim_lcmap_cch_src(const char* name, std::uint32_t source,
                                std::int32_t cch_src) {
    if (cch_src <= 0) return cch_src;
    const std::uint32_t limit = static_cast<std::uint32_t>(cch_src);
    auto& memory = ::age::runtime::current_process().memory();
    for (std::uint32_t offset = 0u; offset < limit; ++offset) {
        const std::uint64_t ea =
            static_cast<std::uint64_t>(source) + offset;
        if (ea > 0xFFFFFFFFull) {
            fail_guest_range(name, "source string", source, limit);
        }
        const auto byte = memory.rd8(static_cast<std::uint32_t>(ea));
        if (!byte.has_value()) {
            fail_guest_range(name, "source string", source, limit);
        }
        if (*byte == 0u) {
            return static_cast<std::int32_t>(offset + 1u);
        }
    }
    return cch_src;
}

}  // namespace

std::uint32_t guest_fn_004F9988(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2, std::uint32_t arg3,
                                std::uint32_t arg4, std::uint32_t arg5,
                                std::uint32_t arg6) {
    // arg0 = localeinfo_struct*, arg1 = dwInfoType, arg2 = lpMultiByteStr,
    // arg3 = cbMultiByte, arg4 = lpCharType, arg5 = code_page,
    // arg6 = bError.
    ::age::runtime::ThreadCtx& thread = ::age::runtime::current_thread();
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    const std::uint32_t code_page =
        resolve_stat_code_page("__crtGetStringTypeA_stat", arg0, arg5);
    const std::uint32_t first_flags = (arg6 != 0u) ? 9u : 1u;
    if (!ansi_code_page_supported(thread, code_page, first_flags)) return 0u;

    // First MultiByteToWideChar: query the required UTF-16 length.
    const std::uint32_t wide_count = query_ansi_wide(
        thread, code_page, first_flags, arg2,
        static_cast<std::int32_t>(arg3));
    const std::int32_t signed_wide_count =
        static_cast<std::int32_t>(wide_count);
    if (signed_wide_count <= 0 || wide_count > 0x7FFFFFF0u) {
        return 0u;
    }

    // size = 2 * cchWideChar + 8 (the original 8-byte _malloca marker).
    const std::uint64_t byte_count =
        static_cast<std::uint64_t>(wide_count) * 2u + 8u;
    if (byte_count > 0xFFFFFFFFull) return 0u;
    GuestScratch scratch(memory);
    const std::uint32_t buffer =
        scratch.allocate(static_cast<std::uint32_t>(byte_count));
    if (buffer == 0u) return 0u;

    // Second conversion uses MB_PRECOMPOSED only, matching the machine code.
    const std::uint32_t converted = convert_ansi_to_wide(
        thread, code_page, 1u, arg2, static_cast<std::int32_t>(arg3), buffer,
        wide_count);
    if (converted == 0u) return 0u;

    // GetStringTypeW writes the classification words into the guest output.
    return ::age::runtime::win32::kernel32::GetStringTypeW(
        thread, arg1, buffer, converted, arg4);
}

std::uint32_t guest_fn_004F9E68(std::uint32_t arg0, std::uint32_t arg1,
                                std::uint32_t arg2, std::uint32_t arg3,
                                std::uint32_t arg4, std::uint32_t arg5,
                                std::uint32_t arg6, std::uint32_t arg7,
                                std::uint32_t arg8) {
    // arg0 = localeinfo_struct*, arg1 = Locale, arg2 = dwMapFlags,
    // arg3 = lpSrcStr, arg4 = cchSrc, arg5 = lpDestStr, arg6 = cchDest,
    // arg7 = code_page, arg8 = bError.
    ::age::runtime::ThreadCtx& thread = ::age::runtime::current_thread();
    ::age::runtime::MemoryArena& memory =
        ::age::runtime::current_process().memory();
    const std::int32_t cch_src = trim_lcmap_cch_src(
        "__crtLCMapStringA_stat", arg3, static_cast<std::int32_t>(arg4));
    const std::uint32_t code_page =
        resolve_stat_code_page("__crtLCMapStringA_stat", arg0, arg7);
    const std::uint32_t first_flags = (arg8 != 0u) ? 9u : 1u;
    if (!ansi_code_page_supported(thread, code_page, first_flags)) return 0u;

    // First MultiByteToWideChar: query the required UTF-16 length.
    const std::uint32_t wide_count =
        query_ansi_wide(thread, code_page, first_flags, arg3, cch_src);
    if (static_cast<std::int32_t>(wide_count) <= 0 ||
        wide_count > 0x7FFFFFF0u) {
        return 0u;
    }
    const std::uint64_t wide_bytes =
        static_cast<std::uint64_t>(wide_count) * 2u + 8u;
    if (wide_bytes > 0xFFFFFFFFull) return 0u;
    GuestScratch wide_source(memory);
    const std::uint32_t source_buffer =
        wide_source.allocate(static_cast<std::uint32_t>(wide_bytes));
    if (source_buffer == 0u) return 0u;

    if (convert_ansi_to_wide(thread, code_page, 1u, arg3, cch_src,
                             source_buffer, wide_count) == 0u) {
        return 0u;
    }

    // First LCMapStringW: query the mapped UTF-16 length.
    const std::uint32_t mapped_count =
        ::age::runtime::win32::kernel32::LCMapStringW(
            thread, arg1, arg2, source_buffer, wide_count, 0u, 0u);
    if (mapped_count == 0u) return 0u;

    // Second LCMapStringW: materialize the mapped UTF-16 text.
    if (mapped_count > 0x7FFFFFF0u) return mapped_count;
    std::uint32_t dest_buffer = 0u;
    GuestScratch mapped_text(memory);
    const std::uint64_t mapped_bytes =
        static_cast<std::uint64_t>(mapped_count) * 2u + 8u;
    if (mapped_bytes <= 0xFFFFFFFFull &&
        static_cast<std::int32_t>(mapped_count) > 0) {
        dest_buffer =
            mapped_text.allocate(static_cast<std::uint32_t>(mapped_bytes));
        if (dest_buffer == 0u) return mapped_count;
        if (::age::runtime::win32::kernel32::LCMapStringW(
                thread, arg1, arg2, source_buffer, wide_count, dest_buffer,
                mapped_count) == 0u) {
            return mapped_count;
        }
    } else {
        return mapped_count;
    }

    // WideCharToMultiByte: cchDest == 0 is the sizing query (null destination);
    // otherwise write to the guest destination with cchWideChar = mapped count.
    const std::uint32_t dest_address =
        (static_cast<std::int32_t>(arg6) == 0) ? 0u : arg5;
    const std::uint32_t dest_length = arg6;
    return ::age::runtime::win32::kernel32::WideCharToMultiByte(
        thread, code_page, 0u, dest_buffer, mapped_count, dest_address,
        dest_length, 0u, 0u);
}

}  // namespace age::generated
