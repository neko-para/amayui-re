#pragma once

// Internal file-handle helpers shared between kernel32_fs_sys.cpp and
// winmm.cpp (borrowed Win32 HANDLE access for mmioOpenA).  Not part of the
// guest ABI surface.

#include <cstddef>
#include <cstdint>

namespace age::runtime {
struct ThreadCtx;
}  // namespace age::runtime

namespace age::runtime::win32::kernel32 {

struct BorrowedFileInfo {
    std::uint64_t current_offset = 0u;
    std::uint64_t file_size = 0u;
    bool readable = false;
};

// Queries a live HandleTag::File handle without taking ownership.
// Returns false if the handle is invalid or host tell/seek fails.
bool query_file_handle(ThreadCtx& thread, std::uint32_t handle,
                       BorrowedFileInfo* out);

// Reads up to `size` bytes from a live readable HandleTag::File handle at
// absolute file offset `offset`, leaving the file pointer at
// `offset + *bytes_read`.  Does not close or take ownership of the handle.
bool read_file_handle_at(ThreadCtx& thread, std::uint32_t handle,
                         std::uint64_t offset, std::uint8_t* out,
                         std::size_t size, std::size_t* bytes_read);

// Reads up to `size` bytes from a live readable HandleTag::File handle at
// its current file pointer, advancing it by `*bytes_read`.
bool read_file_handle(ThreadCtx& thread, std::uint32_t handle,
                      std::uint8_t* out, std::size_t size,
                      std::size_t* bytes_read);

}  // namespace age::runtime::win32::kernel32
