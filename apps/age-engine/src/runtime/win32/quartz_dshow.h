#pragma once

#include <cstdint>

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::quartz {

// Handles ole32!CoCreateInstance for DirectShow / AMMultiMediaStream CLSIDs
// (CLSID_FilterGraph, CLSID_FilterGraphNoThread, CLSID_AMMultiMediaStream).
// Returns true if the CLSID was recognized and *out_hr / *out_obj are set.
// Returns false for CLSID_MemoryAllocator and all other CLSIDs (caller returns
// CLASS_E_CLASSNOTAVAILABLE).
bool co_create_instance(ThreadCtx& thread, const std::uint8_t clsid[16],
                        const std::uint8_t iid[16], std::uint32_t* out_obj,
                        std::uint32_t* out_hr);

}  // namespace age::runtime::win32::quartz
