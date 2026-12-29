// age-engine Win32 semantic layer: advapi32 registry no-op.
//
// The registry is a permanent no-op (apps/emulator-lift/SCOPE.md §1):
//   * RegOpenKeyExA / RegCreateKeyExA -> ERROR_SUCCESS + a non-null fake handle
//   * RegQueryValueExA              -> ERROR_FILE_NOT_FOUND(2); lpType/lpcbData
//                                      are cleared so callers fall back to defaults
//   * RegSetValueExA                -> ERROR_SUCCESS (accepted, never persisted)
//   * RegEnumValueA                 -> ERROR_NO_MORE_ITEMS(259) (empty enumeration)
//
// Argument validation follows the Win32 contract used by emulator-lift:
// invalid / NULL output pointers return ERROR_INVALID_PARAMETER(87) and write
// nothing.  In particular RegQueryValueExA allows lpData == NULL together with
// lpcbData == NULL, but rejects lpData != NULL with lpcbData == NULL.

#include <cstdint>

#include "win32_shims.hpp"

namespace age::runtime::win32::advapi32 {
namespace {

constexpr std::uint32_t kErrorSuccess = 0u;
constexpr std::uint32_t kErrorFileNotFound = 2u;
constexpr std::uint32_t kErrorInvalidParameter = 87u;
constexpr std::uint32_t kErrorNoMoreItems = 259u;
constexpr std::uint32_t kFakeKey = 0x00020001u;
constexpr std::uint32_t kRegCreatedNewKey = 1u;

std::uint32_t invalid_parameter(ThreadCtx& thread) {
    thread.last_error = kErrorInvalidParameter;
    return kErrorInvalidParameter;
}

bool write32(ThreadCtx& thread, std::uint32_t address, std::uint32_t value) {
    return thread.process != nullptr &&
           thread.process->memory().wr32(address, value);
}

}  // namespace

std::uint32_t RegQueryValueExA(ThreadCtx& thread, std::uint32_t hKey,
                               std::uint32_t lpValueName, std::uint32_t lpReserved,
                               std::uint32_t lpType, std::uint32_t lpData,
                               std::uint32_t lpcbData) {
    (void)hKey;
    (void)lpValueName;
    (void)lpReserved;
    if (lpData != 0 && lpcbData == 0) {
        return invalid_parameter(thread);
    }
    if (lpType != 0 && !write32(thread, lpType, 0u)) {
        return invalid_parameter(thread);
    }
    if (lpcbData != 0 && !write32(thread, lpcbData, 0u)) {
        return invalid_parameter(thread);
    }
    return kErrorFileNotFound;
}

std::uint32_t RegOpenKeyExA(ThreadCtx& thread, std::uint32_t hKey,
                            std::uint32_t lpSubKey, std::uint32_t ulOptions,
                            std::uint32_t samDesired, std::uint32_t phkResult) {
    (void)hKey;
    (void)lpSubKey;
    (void)ulOptions;
    (void)samDesired;
    if (phkResult == 0) {
        return invalid_parameter(thread);
    }
    if (!write32(thread, phkResult, kFakeKey)) {
        return invalid_parameter(thread);
    }
    return kErrorSuccess;
}

std::uint32_t RegEnumValueA(ThreadCtx& thread, std::uint32_t hKey,
                            std::uint32_t dwIndex, std::uint32_t lpValueName,
                            std::uint32_t lpcchValueName, std::uint32_t lpReserved,
                            std::uint32_t lpType, std::uint32_t lpData,
                            std::uint32_t lpcbData) {
    (void)hKey;
    (void)dwIndex;
    (void)lpType;
    // Win32 requires the name buffer and its length pointer; lpData requires
    // lpcbData; lpReserved must be NULL.
    if (lpValueName == 0 || lpcchValueName == 0 || lpReserved != 0 ||
        (lpData != 0 && lpcbData == 0)) {
        return invalid_parameter(thread);
    }
    return kErrorNoMoreItems;
}

std::uint32_t RegSetValueExA(ThreadCtx& thread, std::uint32_t hKey,
                             std::uint32_t lpValueName, std::uint32_t Reserved,
                             std::uint32_t dwType, std::uint32_t lpData,
                             std::uint32_t cbData) {
    (void)hKey;
    (void)lpValueName;
    (void)Reserved;
    (void)dwType;
    if (lpData == 0 && cbData != 0) {
        return invalid_parameter(thread);
    }
    return kErrorSuccess;
}

std::uint32_t RegCreateKeyExA(ThreadCtx& thread, std::uint32_t hKey,
                              std::uint32_t lpSubKey, std::uint32_t Reserved,
                              std::uint32_t lpClass, std::uint32_t dwOptions,
                              std::uint32_t samDesired,
                              std::uint32_t lpSecurityAttributes,
                              std::uint32_t phkResult,
                              std::uint32_t lpdwDisposition) {
    (void)hKey;
    (void)lpSubKey;
    (void)Reserved;
    (void)lpClass;
    (void)dwOptions;
    (void)samDesired;
    (void)lpSecurityAttributes;
    if (phkResult == 0) {
        return invalid_parameter(thread);
    }
    if (!write32(thread, phkResult, kFakeKey)) {
        return invalid_parameter(thread);
    }
    if (lpdwDisposition != 0 &&
        !write32(thread, lpdwDisposition, kRegCreatedNewKey)) {
        return invalid_parameter(thread);
    }
    return kErrorSuccess;
}

std::uint32_t RegCloseKey(ThreadCtx& thread, std::uint32_t hKey) {
    (void)thread;
    (void)hKey;
    return kErrorSuccess;
}

}  // namespace age::runtime::win32::advapi32
