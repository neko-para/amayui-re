#include "loader/image_map.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace age::engine::loader {
namespace {

constexpr u16 kMachineI386 = 0x014Cu;
constexpr u16 kPe32Magic = 0x010Bu;
constexpr u32 kSectionWrite = 0x80000000u;  // IMAGE_SCN_MEM_WRITE
constexpr u32 kSectionExecute = 0x20000000u;  // IMAGE_SCN_MEM_EXECUTE

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned>(value));
    return buffer;
}

std::string arena_error_text(u32 error) {
    switch (static_cast<mem::ArenaError>(error)) {
        case mem::ArenaError::AlreadyInitialized:
            return "AlreadyInitialized";
        case mem::ArenaError::InvalidArgument:
            return "InvalidArgument";
        case mem::ArenaError::NotInitialized:
            return "NotInitialized";
        case mem::ArenaError::OutOfMemory:
            return "OutOfMemory";
        case mem::ArenaError::RegionNotFound:
            return "RegionNotFound";
        case mem::ArenaError::RegionOverlap:
            return "RegionOverlap";
        case mem::ArenaError::OutOfRange:
            return "OutOfRange";
        case mem::ArenaError::NotReserved:
            return "NotReserved";
        case mem::ArenaError::NoAlignedBase:
            return "NoAlignedBase";
        case mem::ArenaError::HostPageGranularity:
            return "HostPageGranularity";
        case mem::ArenaError::NoSpace:
            return "NoSpace";
    }
    if ((error & mem::kInternalErrorFlag) != 0) {
        return "internal arena error " + hex32(error);
    }
    return "platform error " + std::to_string(error);
}

bool fail_after_reserve(mem::Arena& arena, u32 base, const std::string& stage,
                        std::string reason, std::string* error) {
    std::string message = "map_pe_image: " + stage + " failed: " + std::move(reason);
    const mem::Result released = arena.releaseRegion(base);
    if (released.ok) {
        message += "; released reserved image region at " + hex32(base);
    } else {
        message += "; rollback releaseRegion(" + hex32(base) +
                   ") failed: " + arena_error_text(released.error);
    }
    return fail(error, std::move(message));
}

struct CopyPlan {
    u32 va = 0;
    u32 raw_offset = 0;
    u32 length = 0;  // min(raw_size, vsize)
};

bool ranges_overlap(u64 a_begin, u64 a_end, u64 b_begin, u64 b_end) {
    return a_begin < b_end && b_begin < a_end;
}

}  // namespace

bool map_pe_image(mem::Arena& arena, const PeImage& image, ModuleId module,
                  ImageMap* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "map_pe_image: output pointer is null");
    }

    // ---- validation (all before any Arena mutation) ----------------------
    if (image.machine != kMachineI386) {
        return fail(error, "map_pe_image: unsupported COFF machine " +
                               hex32(image.machine) +
                               "; only PE32 x86 (IMAGE_FILE_MACHINE_I386 0x014C) is mapped");
    }
    if (image.magic != kPe32Magic) {
        return fail(error, "map_pe_image: unsupported optional header magic " +
                               hex32(image.magic) + "; only PE32 (0x010B) is mapped");
    }
    if (image.has_tls_directory || image.tls_rva != 0 || image.tls_size != 0) {
        return fail(error, "map_pe_image: static TLS directory is present (RVA " +
                               hex32(image.tls_rva) + ", size " + hex32(image.tls_size) +
                               "); TLS is not supported and must not be silently ignored");
    }
    if (image.image_base == 0) {
        return fail(error, "map_pe_image: PE ImageBase is 0; a fixed non-zero base is required");
    }
    if (image.size_of_image == 0) {
        return fail(error, "map_pe_image: PE SizeOfImage is 0");
    }
    if (image.size_of_headers == 0) {
        return fail(error, "map_pe_image: PE SizeOfHeaders is 0");
    }

    const u64 file_size = static_cast<u64>(image.bytes.size());
    if (static_cast<u64>(image.size_of_headers) > image.size_of_image) {
        return fail(error, "map_pe_image: PE SizeOfHeaders " + hex32(image.size_of_headers) +
                               " exceeds SizeOfImage " + hex32(image.size_of_image));
    }
    if (static_cast<u64>(image.size_of_headers) > file_size) {
        return fail(error, "map_pe_image: PE SizeOfHeaders " + hex32(image.size_of_headers) +
                               " exceeds file size " + std::to_string(file_size));
    }

    const u64 base64 = static_cast<u64>(image.image_base);
    const u64 range_end = base64 + static_cast<u64>(image.size_of_image);
    if (base64 < mem::kUserBase || range_end > mem::kUserLimit) {
        return fail(error, "map_pe_image: mapping range " + hex32(image.image_base) + " + " +
                               hex32(image.size_of_image) +
                               " is outside the arena user space [" +
                               hex32(mem::kUserBase) + ", " + hex32(mem::kUserLimit) + ")");
    }
    if ((image.image_base % mem::kGuestPageSize) != 0) {
        return fail(error, "map_pe_image: PE ImageBase " + hex32(image.image_base) +
                               " is not aligned to the guest page size " +
                               hex32(mem::kGuestPageSize));
    }

    // Build the complete copy/protection plan before reserving anything. The
    // mapped raw window is min(SizeOfRawData, VirtualSize); raw padding beyond
    // VirtualSize is not image content, and VirtualSize == 0 contributes no
    // virtual span (design 01 §3.2).
    const u64 page_count =
        (static_cast<u64>(image.size_of_image) + mem::kGuestPageSize - 1) /
        mem::kGuestPageSize;
    std::vector<CopyPlan> copies;
    copies.reserve(image.sections.size());
    std::vector<mem::Prot> page_prots(static_cast<std::size_t>(page_count),
                                      mem::Prot::Read);

    for (std::size_t i = 0; i < image.sections.size(); ++i) {
        const PeSection& section = image.sections[i];
        const std::string label =
            "section #" + std::to_string(i) + " ('" + section.name + "')";
        const u64 section_end =
            static_cast<u64>(section.va) + static_cast<u64>(section.vsize);
        if (section_end > image.size_of_image) {
            return fail(error, "map_pe_image: " + label + " virtual range " +
                                   hex32(section.va) + " + " + hex32(section.vsize) +
                                   " exceeds SizeOfImage " + hex32(image.size_of_image));
        }
        if (section.vsize != 0 && static_cast<u64>(section.va) < image.size_of_headers) {
            return fail(error, "map_pe_image: " + label + " virtual range " +
                                   hex32(section.va) + " overlaps the PE headers [0, " +
                                   hex32(image.size_of_headers) +
                                   "); headers must stay byte-for-byte as in the file");
        }
        if (section.raw_size != 0 &&
            static_cast<u64>(section.raw_offset) + static_cast<u64>(section.raw_size) >
                file_size) {
            return fail(error, "map_pe_image: " + label + " raw range " +
                                   hex32(section.raw_offset) + " + " + hex32(section.raw_size) +
                                   " exceeds file size " + std::to_string(file_size));
        }
        const u32 mapped_raw = std::min(section.raw_size, section.vsize);
        if (mapped_raw != 0 &&
            static_cast<u64>(section.raw_offset) + static_cast<u64>(mapped_raw) > file_size) {
            return fail(error, "map_pe_image: " + label + " mapped raw range " +
                                   hex32(section.raw_offset) + " + " + hex32(mapped_raw) +
                                   " exceeds file size " + std::to_string(file_size));
        }
        for (std::size_t j = 0; j < i; ++j) {
            const PeSection& earlier = image.sections[j];
            if (earlier.vsize == 0 || section.vsize == 0) {
                continue;
            }
            const u64 earlier_end =
                static_cast<u64>(earlier.va) + static_cast<u64>(earlier.vsize);
            if (ranges_overlap(earlier.va, earlier_end, section.va, section_end)) {
                return fail(error, "map_pe_image: " + label + " virtual range " +
                                       hex32(section.va) + " + " + hex32(section.vsize) +
                                       " overlaps section #" + std::to_string(j) + " ('" +
                                       earlier.name + "')");
            }
        }

        copies.push_back(CopyPlan{section.va, section.raw_offset, mapped_raw});

        if (section.vsize == 0) {
            continue;
        }
        const bool executable = (section.characteristics & kSectionExecute) != 0;
        const bool writable = (section.characteristics & kSectionWrite) != 0;
        // Executable pages are marked Read (guest code runs through the
        // function table, never from arena memory; host is never executable).
        // Read-only data is Read; writable data sections are ReadWrite.
        const mem::Prot prot =
            (!executable && writable) ? mem::Prot::ReadWrite : mem::Prot::Read;
        const u64 first_page = static_cast<u64>(section.va) / mem::kGuestPageSize;
        const u64 last_page =
            (section_end + mem::kGuestPageSize - 1) / mem::kGuestPageSize;
        for (u64 page = first_page; page < last_page && page < page_count; ++page) {
            if (prot == mem::Prot::ReadWrite) {
                page_prots[static_cast<std::size_t>(page)] = mem::Prot::ReadWrite;
            }
        }
    }

    // ---- reserve the fixed range (no fallback base) -----------------------
    mem::ReserveRequest request;
    request.size = image.size_of_image;
    request.align = mem::kGuestPageSize;
    request.kind = mem::RegionKind::Image;
    request.fixed = true;
    request.fixedBase = image.image_base;
    request.preferHigh = false;

    u32 reserved_base = 0;
    mem::Result result = arena.reserveRegion(request, &reserved_base);
    if (!result.ok) {
        return fail(error, "map_pe_image: reserveRegion fixed base " +
                               hex32(image.image_base) + " size " +
                               hex32(image.size_of_image) + " failed: " +
                               arena_error_text(result.error));
    }
    if (reserved_base != image.image_base) {
        return fail_after_reserve(arena, reserved_base, "reserveRegion",
                                  "arena returned base " + hex32(reserved_base) +
                                      " instead of the requested fixed base " +
                                      hex32(image.image_base),
                                  error);
    }

    // ---- commit the full image range, zero-initialized --------------------
    result = arena.commit(image.image_base, image.size_of_image, mem::Prot::ReadWrite,
                          /*zero_new=*/true);
    if (!result.ok) {
        return fail_after_reserve(arena, image.image_base, "commit",
                                  arena_error_text(result.error), error);
    }

    // ---- copy headers and section raw bytes ------------------------------
    u8* const image_host = arena.host(image.image_base);
    if (image_host == nullptr) {
        return fail_after_reserve(arena, image.image_base, "host",
                                  "Arena::host returned null for the mapped base", error);
    }
    std::memcpy(image_host, image.bytes.data(), image.size_of_headers);
    for (const CopyPlan& copy : copies) {
        if (copy.length == 0) {
            continue;
        }
        u8* const destination =
            arena.host(static_cast<u32>(base64 + static_cast<u64>(copy.va)));
        if (destination == nullptr) {
            return fail_after_reserve(arena, image.image_base, "host",
                                      "Arena::host returned null for section RVA " +
                                          hex32(copy.va),
                                      error);
        }
        std::memcpy(destination, image.bytes.data() + copy.raw_offset, copy.length);
    }

    // ---- apply per-page protection metadata (04 S1 page state) -----------
    std::size_t page = 0;
    while (page < page_prots.size()) {
        const mem::Prot prot = page_prots[page];
        std::size_t run_end = page + 1;
        while (run_end < page_prots.size() && page_prots[run_end] == prot) {
            ++run_end;
        }
        const u64 run_base =
            base64 + static_cast<u64>(page) * static_cast<u64>(mem::kGuestPageSize);
        const u64 run_length =
            static_cast<u64>(run_end - page) * static_cast<u64>(mem::kGuestPageSize);
        result = arena.protect(static_cast<u32>(run_base), run_length, prot);
        if (!result.ok) {
            return fail_after_reserve(arena, image.image_base, "protect",
                                      "range " + hex32(static_cast<u32>(run_base)) + " + " +
                                          hex32(static_cast<u32>(run_length)) + " failed: " +
                                          arena_error_text(result.error),
                                      error);
        }
        page = run_end;
    }

    out->base = image.image_base;
    out->size = image.size_of_image;
    out->module = module;
    return true;
}

}  // namespace age::engine::loader
