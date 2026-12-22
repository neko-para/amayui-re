// age-engine Win32 semantic layer: Media Foundation (MF / MFPlat), EVR and
// DXVA2 shims, following emulator-lift's mf_video policy
// (apps/emulator-lift/src/win32-shim/mf_video.cpp):
//
//   * MFStartup / MFShutdown / MFInvokeCallback -> S_OK (no real media stack
//     is initialized; there is no async result queue).
//   * Every MFCreate* / MFGetService / DXVA2CreateDirect3DDeviceManager9 ->
//     E_FAIL with the output pointer cleared.  No fake COM object is ever
//     handed to the guest: the caller receives E_FAIL and takes its
//     "no video / no audio" degradation path instead of calling into a
//     fabricated vtable.
//   * DXVA2CreateDirect3DDeviceManager9 also clears *pResetToken.
//
// Everything here is portable C++20 without windows.h.  Output pointers are
// only written through the checked MemoryArena::wr32 helper.

#include <cstdint>

#include "win32_shims.hpp"

namespace age::runtime::win32 {
namespace {

constexpr std::uint32_t kSOk = 0x00000000u;
constexpr std::uint32_t kEfail = 0x80004005u;

// The shared "deferred media object" path: clear the output pointer (when
// non-NULL) and report E_FAIL.  A write that cannot be performed is ignored,
// exactly like emulator-lift's failWithNull().
std::uint32_t fail_with_null(ThreadCtx& thread, std::uint32_t out_pointer) {
    if (out_pointer != 0u && thread.process != nullptr) {
        (void)thread.process->memory().wr32(out_pointer, 0u);
    }
    return kEfail;
}

}  // namespace
}  // namespace age::runtime::win32

namespace age::runtime::win32::mfplat {

std::uint32_t MFStartup(ThreadCtx& thread, std::uint32_t version,
                        std::uint32_t flags) {
    (void)thread;
    (void)version;
    (void)flags;
    return kSOk;
}

std::uint32_t MFShutdown(ThreadCtx& thread) {
    (void)thread;
    return kSOk;
}

std::uint32_t MFInvokeCallback(ThreadCtx& thread,
                               std::uint32_t async_result) {
    (void)thread;
    (void)async_result;
    return kSOk;
}

std::uint32_t MFCreateAsyncResult(ThreadCtx& thread,
                                  std::uint32_t punkObject,
                                  std::uint32_t pCallback,
                                  std::uint32_t punkState,
                                  std::uint32_t ppAsyncResult) {
    (void)punkObject;
    (void)pCallback;
    (void)punkState;
    return fail_with_null(thread, ppAsyncResult);
}

std::uint32_t MFCreateAttributes(ThreadCtx& thread,
                                 std::uint32_t ppMFAttributes,
                                 std::uint32_t cInitialSize) {
    (void)cInitialSize;
    return fail_with_null(thread, ppMFAttributes);
}

std::uint32_t MFCreateMediaType(ThreadCtx& thread,
                                std::uint32_t ppMFType) {
    return fail_with_null(thread, ppMFType);
}

}  // namespace age::runtime::win32::mfplat

namespace age::runtime::win32::mf {

std::uint32_t MFCreateTopologyNode(ThreadCtx& thread,
                                   std::uint32_t nodeType,
                                   std::uint32_t ppNode) {
    (void)nodeType;
    return fail_with_null(thread, ppNode);
}

std::uint32_t MFGetService(ThreadCtx& thread, std::uint32_t punkObject,
                           std::uint32_t guidService, std::uint32_t riid,
                           std::uint32_t ppvObject) {
    (void)punkObject;
    (void)guidService;
    (void)riid;
    return fail_with_null(thread, ppvObject);
}

std::uint32_t MFCreateVideoRendererActivate(ThreadCtx& thread,
                                            std::uint32_t hwndVideo,
                                            std::uint32_t ppActivate) {
    (void)hwndVideo;
    return fail_with_null(thread, ppActivate);
}

std::uint32_t MFCreateAudioRendererActivate(ThreadCtx& thread,
                                            std::uint32_t ppActivate) {
    return fail_with_null(thread, ppActivate);
}

std::uint32_t MFCreateTopology(ThreadCtx& thread, std::uint32_t ppTopo) {
    return fail_with_null(thread, ppTopo);
}

std::uint32_t MFCreateMediaSession(ThreadCtx& thread,
                                   std::uint32_t pConfiguration,
                                   std::uint32_t ppMediaSession) {
    (void)pConfiguration;
    return fail_with_null(thread, ppMediaSession);
}

std::uint32_t MFCreateSourceResolver(ThreadCtx& thread,
                                     std::uint32_t ppISourceResolver) {
    return fail_with_null(thread, ppISourceResolver);
}

}  // namespace age::runtime::win32::mf

namespace age::runtime::win32::evr {

std::uint32_t MFCreateVideoSampleFromSurface(ThreadCtx& thread,
                                             std::uint32_t pUnkSurface,
                                             std::uint32_t ppSample) {
    (void)pUnkSurface;
    return fail_with_null(thread, ppSample);
}

}  // namespace age::runtime::win32::evr

namespace age::runtime::win32::dxva2 {

std::uint32_t DXVA2CreateDirect3DDeviceManager9(
    ThreadCtx& thread, std::uint32_t pResetToken,
    std::uint32_t ppDeviceManager) {
    if (pResetToken != 0u && thread.process != nullptr) {
        (void)thread.process->memory().wr32(pResetToken, 0u);
    }
    return fail_with_null(thread, ppDeviceManager);
}

}  // namespace age::runtime::win32::dxva2
