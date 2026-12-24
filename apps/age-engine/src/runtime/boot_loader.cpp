#include "boot_loader.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace age::engine::boot {
namespace {

constexpr std::uint32_t kPageSize = runtime::MemoryArena::kPageSize;
constexpr std::uint32_t kPageMask = kPageSize - 1;
constexpr std::uint16_t kMachineI386 = 0x014Cu;
constexpr std::uint16_t kPe32Magic = 0x010Bu;
constexpr std::uint32_t kSectionWrite = 0x80000000u;

bool fail(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

std::string hex32(std::uint32_t value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08X",
                  static_cast<unsigned>(value));
    return buffer;
}

}  // namespace

bool map_pe_image(const loader::PeImage& image, runtime::MemoryArena& memory,
                  MappedPeImage* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "map_pe_image: null output pointer");
    }
    if (image.machine != kMachineI386 || image.magic != kPe32Magic) {
        return fail(error, "map_pe_image: only PE32 x86 images are supported (machine=" +
                               hex32(image.machine) + " magic=" + hex32(image.magic) + ")");
    }
    if (image.image_base == 0 || (image.image_base & kPageMask) != 0) {
        return fail(error, "map_pe_image: image_base " + hex32(image.image_base) +
                               " is zero or not page aligned");
    }
    if (image.size_of_image == 0 || image.size_of_headers == 0) {
        return fail(error, "map_pe_image: SizeOfImage/SizeOfHeaders is zero");
    }
    if (image.size_of_headers > image.size_of_image) {
        return fail(error, "map_pe_image: SizeOfHeaders exceeds SizeOfImage");
    }
    if (image.size_of_headers > image.bytes.size()) {
        return fail(error, "map_pe_image: SizeOfHeaders exceeds the file size");
    }
    if (image.dynamic_base) {
        return fail(error, "map_pe_image: DYNAMIC_BASE is set; relocations are not implemented");
    }
    if (image.has_tls_directory || image.tls_rva != 0 || image.tls_size != 0) {
        return fail(error, "map_pe_image: static TLS directory is not supported");
    }
    if (image.is_dll) {
        return fail(error, "map_pe_image: DLL images are not supported");
    }
    const std::uint64_t image_end =
        static_cast<std::uint64_t>(image.image_base) + image.size_of_image;
    if (image_end > (std::uint64_t{1} << 32)) {
        return fail(error, "map_pe_image: image range exceeds the 32-bit guest space");
    }
    if (image.image_base < runtime::layout::kImageBase ||
        image_end > runtime::layout::kImageRegionEnd) {
        return fail(error, "map_pe_image: image range [" +
                               hex32(image.image_base) + ", " +
                               hex32(static_cast<std::uint32_t>(image_end)) +
                               ") is outside the PE image region [" +
                               hex32(runtime::layout::kImageBase) + ", " +
                               hex32(runtime::layout::kImageRegionEnd) + ")");
    }
    if (image.entry_rva >= image.size_of_image) {
        return fail(error, "map_pe_image: entry RVA " + hex32(image.entry_rva) +
                               " is outside SizeOfImage");
    }

    const std::uint64_t rounded_size64 =
        (static_cast<std::uint64_t>(image.size_of_image) + kPageMask) & ~std::uint64_t{kPageMask};
    if (rounded_size64 > 0xFFFFFFFFull) {
        return fail(error, "map_pe_image: rounded image size overflows");
    }
    const std::uint32_t rounded_size = static_cast<std::uint32_t>(rounded_size64);
    const std::size_t page_count = rounded_size / kPageSize;

    // Build the whole mapped image in a host buffer, then map it in contiguous
    // protection runs.  Per-page protection is merged with max(): headers and
    // gaps start ReadOnly, a writable section raises its pages to ReadWrite.
    std::vector<std::uint8_t> mapped(rounded_size, 0);
    std::vector<std::uint8_t> page_protection(
        page_count, static_cast<std::uint8_t>(runtime::MemoryProtection::ReadOnly));

    std::memcpy(mapped.data(), image.bytes.data(), image.size_of_headers);

    for (const loader::PeSection& section : image.sections) {
        const std::uint64_t section_begin = section.va;
        const std::uint64_t section_end = section_begin + section.vsize;
        if (section_end > image.size_of_image) {
            return fail(error, "map_pe_image: section '" + section.name +
                                   "' virtual range exceeds SizeOfImage");
        }
        const std::uint32_t mapped_raw = std::min(section.raw_size, section.vsize);
        if (mapped_raw != 0 &&
            static_cast<std::uint64_t>(section.raw_offset) + mapped_raw >
                image.bytes.size()) {
            return fail(error, "map_pe_image: section '" + section.name +
                                   "' raw range exceeds the file size");
        }
        if (mapped_raw != 0) {
            std::memcpy(mapped.data() + section.va,
                        image.bytes.data() + section.raw_offset, mapped_raw);
        }
        if (section.vsize == 0) {
            continue;
        }
        const std::uint8_t protection =
            (section.characteristics & kSectionWrite) != 0
                ? static_cast<std::uint8_t>(runtime::MemoryProtection::ReadWrite)
                : static_cast<std::uint8_t>(runtime::MemoryProtection::ReadOnly);
        const std::uint32_t first_page = section.va / kPageSize;
        const std::uint32_t last_page =
            static_cast<std::uint32_t>((section_end + kPageMask) / kPageSize);
        for (std::uint32_t page = first_page; page < last_page; ++page) {
            page_protection[page] = std::max(page_protection[page], protection);
        }
    }

    std::vector<std::uint32_t> mapped_runs;
    const auto rollback = [&]() {
        for (const std::uint32_t base : mapped_runs) {
            (void)memory.unmap_image_section(base);
        }
    };

    std::size_t page = 0;
    while (page < page_count) {
        const std::uint8_t protection = page_protection[page];
        std::size_t run_end = page + 1;
        while (run_end < page_count &&
               page_protection[run_end] == protection) {
            ++run_end;
        }
        const std::uint32_t run_base = static_cast<std::uint32_t>(
            image.image_base + page * kPageSize);
        const std::size_t run_bytes = (run_end - page) * kPageSize;
        const std::uint32_t mapped_base = memory.map_image_section(
            run_base, mapped.data() + page * kPageSize, run_bytes,
            protection == static_cast<std::uint8_t>(
                              runtime::MemoryProtection::ReadWrite)
                ? runtime::MemoryProtection::ReadWrite
                : runtime::MemoryProtection::ReadOnly);
        if (mapped_base != run_base) {
            rollback();
            return fail(error, "map_pe_image: map_image_section failed at " +
                                   hex32(run_base));
        }
        mapped_runs.push_back(mapped_base);
        page = run_end;
    }

    MappedPeImage result;
    result.image_base = image.image_base;
    result.entry_rva = image.entry_rva;
    result.entry_ea = image.image_base + image.entry_rva;
    result.size_of_image = image.size_of_image;
    result.size_of_headers = image.size_of_headers;
    *out = result;
    return true;
}

bool initialize_guest_teb(runtime::MemoryArena& memory,
                          const MappedPeImage& image,
                          std::uint32_t stack_base_ea,
                          std::uint32_t stack_limit_ea,
                          std::uint32_t stack_guard_ea,
                          runtime::ThreadCtx& thread,
                          GuestTebInit* out, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (out == nullptr) {
        return fail(error, "initialize_guest_teb: null output pointer");
    }
    if (stack_base_ea <= stack_limit_ea || stack_limit_ea < stack_guard_ea ||
        runtime::layout::ranges_overlap(stack_guard_ea, stack_base_ea,
                                        runtime::layout::kDynamicBase,
                                        runtime::layout::kDynamicEnd) ||
        runtime::layout::ranges_overlap(stack_guard_ea, stack_base_ea,
                                        runtime::layout::kSystemRegionBase,
                                        runtime::layout::kSystemRegionEnd)) {
        return fail(error,
                    "initialize_guest_teb: invalid stack range or overlap with "
                    "the fixed layout");
    }

    const std::uint32_t pages[] = {kGuestTebEa, kGuestPebEa, kGuestTlsArrayEa,
                                   kGuestGsEa};
    std::uint32_t allocated = 0;
    const auto rollback = [&]() {
        for (std::uint32_t index = 0; index < allocated; ++index) {
            (void)memory.virtual_free(pages[index], 0,
                                      runtime::MemoryArena::FreeMode::Release);
        }
    };
    for (const std::uint32_t ea : pages) {
        const std::uint32_t got = memory.virtual_alloc(
            ea, kPageSize, runtime::MemoryArena::AllocMode::ReserveCommit,
            runtime::MemoryProtection::ReadWrite);
        if (got != ea) {
            if (got != runtime::MemoryArena::kNoAddress) {
                (void)memory.virtual_free(
                    got, 0, runtime::MemoryArena::FreeMode::Release);
            }
            rollback();
            return fail(error, "initialize_guest_teb: virtual_alloc failed at " +
                                   hex32(ea));
        }
        ++allocated;
    }

    const auto write32 = [&](std::uint32_t ea, std::uint32_t value) -> bool {
        return memory.wr32(ea, value);
    };

    // Minimal guest x86 TEB.
    if (!write32(kGuestTebEa + kTebExceptionList, 0xFFFFFFFFu) ||
        !write32(kGuestTebEa + kTebStackBase, stack_base_ea) ||
        !write32(kGuestTebEa + kTebStackLimit, stack_limit_ea) ||
        !write32(kGuestTebEa + kTebSelf, kGuestTebEa) ||
        !write32(kGuestTebEa + kTebClientIdProcess, 0x00001000u) ||
        !write32(kGuestTebEa + kTebClientIdThread, 0x00001004u) ||
        !write32(kGuestTebEa + kTebTlsPointer, kGuestTlsArrayEa) ||
        !write32(kGuestTebEa + kTebPeb, kGuestPebEa) ||
        !write32(kGuestTebEa + kTebLastError, 0u) ||
        !write32(kGuestTebEa + kTebDeallocationStack, stack_guard_ea) ||
        !write32(kGuestTebEa + kTebGuaranteedStackBytes, 0u)) {
        rollback();
        return fail(error, "initialize_guest_teb: guest TEB write failed");
    }

    // Minimal guest PEB: BeingDebugged=0, ImageBaseAddress, ProcessHeap.
    if (!memory.wr8(kGuestPebEa + 0x02u, 0u) ||
        !write32(kGuestPebEa + 0x08u, image.image_base) ||
        !write32(kGuestPebEa + 0x0Cu, 0u) ||
        !write32(kGuestPebEa + 0x10u, 0u) ||
        !write32(kGuestPebEa + 0x18u, kGuestHeapBase) ||
        !write32(kGuestPebEa + 0x68u, 0u)) {
        rollback();
        return fail(error, "initialize_guest_teb: guest PEB write failed");
    }

    thread.fs_base = kGuestTebEa;
    thread.gs_base = kGuestGsEa;
    thread.seh_chain_head = 0xFFFFFFFFu;
    thread.last_error = 0u;

    GuestTebInit result;
    result.teb_ea = kGuestTebEa;
    result.peb_ea = kGuestPebEa;
    result.tls_array_ea = kGuestTlsArrayEa;
    result.gs_ea = kGuestGsEa;
    *out = result;
    return true;
}

}  // namespace age::engine::boot
