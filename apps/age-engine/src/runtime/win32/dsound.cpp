// age-engine Win32 semantic layer: DirectSound (DSOUND.DLL) silent/device model.
//
// 照搬 emulator-lift `src/win32-shim/dsound.cpp`，改接 age-engine 的
// ComRegistry / GuestHeap / MemoryArena / AudioEngine：
//   * 动态入口只有一个：`LoadLibraryA("DSOUND.DLL")` → `GetProcAddress(
//     "DirectSoundCreate")`；没有 DirectSoundCreate8 / Capture / Enumerate。
//   * IDirectSound8 (11 slots) / IDirectSoundBuffer8 (24 slots) /
//     IDirectSoundNotify (4 slots) 的 vtable 由 gen_win32_shims.py 依
//     com_interfaces.tsv + com_methods.tsv 生成；语义函数在本文件
//     `age::runtime::win32::dsound` 命名空间。
//   * 状态块全部放 guest 堆（'DSD8' / 'DSB8' / 'DSN8'，挂在 COM 对象 user 槽），
//     宿主侧零全局状态；生命周期跟 refcount 走。
//   * Lock 返回真的 guest PCM 内存（引擎 0x004B5F83 会直接 memset(0, 176400)）；
//     Unlock 记账累计 PCM 字节与非 0 字节。
//   * AudioEngine 挂接点与 lift 相同：CreateSoundBuffer/DuplicateSoundBuffer →
//     addBuffer；SetNotificationPositions → setNotify；SetFormat → setFormat；
//     SetVolume/SetPan → setVolume/setPan；Play/Stop/SetCurrentPosition →
//     play/stop/setPosition；GetCurrentPosition → playedCursor；Release →
//     removeBuffer + 释放 guest 块。
//
// 日志默认关闭（诊断用 env `AGE_DSOUND_TRACE=1` / `LIFT_AUDIO_TRACE=1`）；
// 只有每个对象的每个方法第一次会打一行。未列出的 vtable 槽由生成器打 loud trap。

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "runtime/audio.h"
#include "runtime/com.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "win32_com_thunks.hpp"

namespace age::runtime::win32::dsound {
namespace {

using ::age::generated::com::find_com_vtable;

// ---- 返回码 ----
constexpr std::uint32_t kDsOk = 0u;
constexpr std::uint32_t kEInvalidArg = 0x80070057u;
constexpr std::uint32_t kENoInterface = 0x80004002u;
constexpr std::uint32_t kOutOfMemory = 0x8007000Eu;
constexpr std::uint32_t kDsErrInvalidCall = 0x88780032u;
constexpr std::uint32_t kDsErrNoAggregation = 0x80040110u;

// ---- IID（SDK dsound.h；与 lift 相同）----
constexpr std::uint8_t kIidDirectSound8[16] = {0x93, 0x7E, 0x0A, 0xC5, 0xF3, 0x95, 0x48, 0x34,
                                               0x9E, 0xF6, 0x7F, 0xA9, 0x9D, 0xE5, 0x09, 0x66};
constexpr std::uint8_t kIidDirectSound[16] = {0x83, 0xFA, 0x9A, 0x27, 0x81, 0x49, 0xCE, 0x11,
                                              0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60};
constexpr std::uint8_t kIidDirectSoundBuffer8[16] = {0x49, 0xA4, 0x25, 0x68, 0x24, 0x75, 0x82, 0x4D,
                                                     0x92, 0x00, 0x50, 0xDC, 0x6C, 0x49, 0x5C, 0xF8};
constexpr std::uint8_t kIidDirectSoundBuffer[16] = {0x85, 0xFA, 0x9A, 0x27, 0x81, 0x49, 0xCE, 0x11,
                                                    0xA5, 0x21, 0x00, 0x20, 0xAF, 0x0B, 0xE5, 0x60};
constexpr std::uint8_t kIidDirectSoundNotify[16] = {0x83, 0x07, 0x21, 0xB0, 0xCD, 0x89, 0xD0, 0x11,
                                                    0xAF, 0x08, 0x00, 0xA0, 0xC9, 0x25, 0xCD, 0x16};
constexpr std::uint8_t kIidUnknown[16] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                          0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

// ---- 状态块 ----
constexpr std::uint32_t kDevMagic = 0x38445344u;  // 'DSD8'
constexpr std::uint32_t kBufMagic = 0x38425344u;  // 'DSB8'
constexpr std::uint32_t kDevBytes = 0x20u;
constexpr std::uint32_t kBufBytes = 0x80u;

constexpr std::uint32_t kNotifyMagic = 0x384E5344u;  // 'DSN8'
constexpr std::uint32_t kNotifyBytes = 0x60u;
constexpr std::uint32_t kNotifyOffMagic = 0x00;
constexpr std::uint32_t kNotifyOffOwner = 0x04;
constexpr std::uint32_t kNotifyOffCount = 0x08;
constexpr std::uint32_t kNotifyOffPositions = 0x0C;  // 4 × {DWORD offset, HANDLE event} = 32 B
constexpr std::uint32_t kNotifyOffSeen = 0x2C;
constexpr std::uint32_t kMaxNotifyPositions = 4u;

constexpr std::uint32_t kDevOffMagic = 0x00;
constexpr std::uint32_t kDevOffHwnd = 0x04;
constexpr std::uint32_t kDevOffCoop = 0x08;
constexpr std::uint32_t kDevOffBuffers = 0x0C;
constexpr std::uint32_t kDevOffSpeaker = 0x10;
constexpr std::uint32_t kDevOffSeen = 0x14;
constexpr std::uint32_t kDevOffCreates = 0x18;

constexpr std::uint32_t kBufOffMagic = 0x00;
constexpr std::uint32_t kBufOffDevice = 0x04;
constexpr std::uint32_t kBufOffBytes = 0x08;
constexpr std::uint32_t kBufOffData = 0x0C;
constexpr std::uint32_t kBufOffFlags = 0x10;
constexpr std::uint32_t kBufOffFmtTag = 0x14;
constexpr std::uint32_t kBufOffChannels = 0x18;
constexpr std::uint32_t kBufOffSamples = 0x1C;
constexpr std::uint32_t kBufOffAvgBytes = 0x20;
constexpr std::uint32_t kBufOffBlockAlign = 0x24;
constexpr std::uint32_t kBufOffBits = 0x28;
constexpr std::uint32_t kBufOffCbSize = 0x2C;
constexpr std::uint32_t kBufOffHasFmt = 0x30;
constexpr std::uint32_t kBufOffPlaying = 0x34;
constexpr std::uint32_t kBufOffLooping = 0x38;
constexpr std::uint32_t kBufOffSeen = 0x3C;
constexpr std::uint32_t kBufOffLockDepth = 0x40;
constexpr std::uint32_t kBufOffLock1 = 0x44;
constexpr std::uint32_t kBufOffLock1Bytes = 0x48;
constexpr std::uint32_t kBufOffLock2 = 0x4C;
constexpr std::uint32_t kBufOffLock2Bytes = 0x50;
constexpr std::uint32_t kBufOffPcmBytes = 0x54;
constexpr std::uint32_t kBufOffNonZero = 0x58;
constexpr std::uint32_t kBufOffPlays = 0x5C;
constexpr std::uint32_t kBufOffStops = 0x60;
constexpr std::uint32_t kBufOffLocks = 0x64;
constexpr std::uint32_t kBufOffVolume = 0x68;
constexpr std::uint32_t kBufOffFrequency = 0x6C;
constexpr std::uint32_t kBufOffPan = 0x70;
constexpr std::uint32_t kBufOffCursor = 0x74;
constexpr std::uint32_t kBufOffRestores = 0x78;

enum : std::uint32_t {
    kSeenQi = 1u << 0,
    kSeenAddRef = 1u << 1,
    kSeenRelease = 1u << 2,
    kSeenCreateBuffer = 1u << 3,
    kSeenGetCaps = 1u << 4,
    kSeenDuplicate = 1u << 5,
    kSeenSetCoop = 1u << 6,
    kSeenSpeaker = 1u << 7,
    kSeenLock = 1u << 8,
    kSeenUnlock = 1u << 9,
    kSeenPlay = 1u << 10,
    kSeenStop = 1u << 11,
    kSeenSetPos = 1u << 12,
    kSeenGetPos = 1u << 13,
    kSeenSetVolume = 1u << 14,
    kSeenSetFreq = 1u << 15,
    kSeenSetPan = 1u << 16,
    kSeenSetFormat = 1u << 17,
    kSeenGetFormat = 1u << 18,
    kSeenStatus = 1u << 19,
    kSeenRestore = 1u << 20,
};

constexpr std::uint32_t kMaxDetailedBuffers = 32u;

bool dsTraceEnabled() {
    static const bool enabled = [] {
        return std::getenv("AGE_DSOUND_TRACE") != nullptr ||
               std::getenv("LIFT_AUDIO_TRACE") != nullptr;
    }();
    return enabled;
}

void dsLog(const char* method, const char* fmt, ...) {
    if (!dsTraceEnabled()) return;
    std::fprintf(stderr, "[dsound] %s: ", method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

[[noreturn]] void dsTrap(const char* method, const char* fmt, ...) {
    std::fprintf(stderr, "\n=== unimplemented DirectSound call ===\n  %s\n  reason: ",
                 method ? method : "?");
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fprintf(stderr, "\n  (loud trap; not a silent return)\n");
    std::fflush(stderr);
    std::abort();
}

void putLe16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}
void putLe32(std::uint8_t* p, std::uint32_t v) {
    p[0] = static_cast<std::uint8_t>(v & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}
std::uint16_t le16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}
std::uint32_t le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

MemoryArena* memoryOf(ThreadCtx& thread) {
    return thread.process == nullptr ? nullptr : &thread.process->memory();
}

bool readable(ThreadCtx& thread, std::uint32_t ea, std::size_t n) {
    MemoryArena* mem = memoryOf(thread);
    return mem != nullptr && (n == 0u || mem->range_readable(ea, n));
}
bool writable(ThreadCtx& thread, std::uint32_t ea, std::size_t n) {
    MemoryArena* mem = memoryOf(thread);
    return mem != nullptr && (n == 0u || mem->range_writable(ea, n));
}

bool readBytes(ThreadCtx& thread, std::uint32_t ea, std::uint8_t* out, std::size_t n) {
    MemoryArena* mem = memoryOf(thread);
    if (mem == nullptr || !mem->range_readable(ea, n)) return false;
    std::memcpy(out, mem->base() + ea, n);
    return true;
}
bool writeBytes(ThreadCtx& thread, std::uint32_t ea, const std::uint8_t* in, std::size_t n) {
    MemoryArena* mem = memoryOf(thread);
    if (mem == nullptr || !mem->range_writable(ea, n)) return false;
    std::memcpy(mem->base() + ea, in, n);
    return true;
}

std::uint32_t stateU32(ThreadCtx& thread, std::uint32_t st, std::uint32_t off) {
    MemoryArena* mem = memoryOf(thread);
    if (mem == nullptr || st == 0u) return 0u;
    if (!mem->range_readable(st + off, 4u)) return 0u;
    const auto v = mem->rd32(st + off);
    return v.value_or(0u);
}
void setStateU32(ThreadCtx& thread, std::uint32_t st, std::uint32_t off, std::uint32_t v) {
    MemoryArena* mem = memoryOf(thread);
    if (mem == nullptr || st == 0u) return;
    if (mem->range_writable(st + off, 4u)) (void)mem->wr32(st + off, v);
}
void bumpState(ThreadCtx& thread, std::uint32_t st, std::uint32_t off, std::uint32_t by = 1u) {
    setStateU32(thread, st, off, stateU32(thread, st, off) + by);
}
bool firstTime(ThreadCtx& thread, std::uint32_t st, std::uint32_t bit, std::uint32_t seen_off) {
    if (st == 0u) return true;
    const std::uint32_t seen = stateU32(thread, st, seen_off);
    if ((seen & bit) != 0u) return false;
    setStateU32(thread, st, seen_off, seen | bit);
    return true;
}

// Commit backing pages for a guest-heap block (same pattern as com.cpp).
bool commitGuestBlock(ThreadCtx& thread, std::uint32_t address, std::uint32_t bytes) {
    if (thread.process == nullptr || address == 0u || bytes == 0u) return false;
    const std::uint64_t end = static_cast<std::uint64_t>(address) + bytes;
    if (end > (std::uint64_t{1} << 32)) return false;
    constexpr std::uint32_t kPageSize = 4096u;
    const std::uint32_t page_base = address & ~(kPageSize - 1u);
    const std::uint32_t page_end = static_cast<std::uint32_t>(
        (end + (kPageSize - 1u)) & ~static_cast<std::uint64_t>(kPageSize - 1u));
    return thread.process->memory().virtual_alloc(
               page_base, page_end - page_base, MemoryArena::AllocMode::Commit,
               MemoryProtection::ReadWrite) == page_base;
}

std::uint32_t guestAlloc(ThreadCtx& thread, std::uint32_t bytes, bool zero) {
    if (thread.process == nullptr) return 0u;
    const std::uint32_t alloc_bytes = bytes == 0u ? 1u : bytes;
    auto& heap = thread.process->heap();
    const std::uint32_t address = heap.allocate(alloc_bytes, 16u);
    if (address == 0u) return 0u;
    if (!commitGuestBlock(thread, address, alloc_bytes)) {
        (void)heap.release(address);
        return 0u;
    }
    if (zero) std::memset(thread.process->memory().base() + address, 0, alloc_bytes);
    return address;
}
void guestFree(ThreadCtx& thread, std::uint32_t address) {
    if (thread.process != nullptr && address != 0u) {
        (void)thread.process->heap().release(address);
    }
}

bool sameGuid(ThreadCtx& thread, std::uint32_t ea, const std::uint8_t (&want)[16]) {
    if (ea == 0u || thread.process == nullptr) return false;
    auto& memory = thread.process->memory();
    if (!memory.range_readable(ea, 16u)) return false;
    std::uint8_t got[16];
    std::memcpy(got, memory.base() + ea, sizeof(got));
    for (int i = 0; i < 16; ++i)
        if (got[i] != want[i]) return false;
    return true;
}

// ---- WAVEFORMATEX ----
struct Wfx {
    std::uint32_t tag = 0;
    std::uint32_t channels = 0;
    std::uint32_t samples = 0;
    std::uint32_t avg_bytes = 0;
    std::uint32_t block_align = 0;
    std::uint32_t bits = 0;
    std::uint32_t cb_size = 0;
    bool present = false;
};

constexpr std::uint32_t kWfxBytes = 18u;

Wfx readWfx(ThreadCtx& thread, std::uint32_t ea) {
    Wfx w;
    if (thread.process == nullptr || ea == 0u) return w;
    auto& mem = thread.process->memory();
    if (!mem.range_readable(ea, kWfxBytes)) return w;
    const std::uint8_t* p = mem.base() + ea;
    w.tag = le16(p + 0);
    w.channels = le16(p + 2);
    w.samples = le32(p + 4);
    w.avg_bytes = le32(p + 8);
    w.block_align = le16(p + 12);
    w.bits = le16(p + 14);
    w.cb_size = le16(p + 16);
    w.present = true;
    return w;
}

std::string wfxText(const Wfx& w) {
    if (!w.present) return std::string("无（没给 lpwfxFormat）");
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "tag=%u(%s) ch=%u rate=%uHz bits=%u blockAlign=%u avgBytes=%u cbSize=%u",
                  static_cast<unsigned>(w.tag), w.tag == 1 ? "PCM" : "非 PCM",
                  static_cast<unsigned>(w.channels), static_cast<unsigned>(w.samples),
                  static_cast<unsigned>(w.bits), static_cast<unsigned>(w.block_align),
                  static_cast<unsigned>(w.avg_bytes), static_cast<unsigned>(w.cb_size));
    return std::string(buf);
}

void storeWfx(ThreadCtx& thread, std::uint32_t st, const Wfx& w) {
    setStateU32(thread, st, kBufOffFmtTag, w.tag);
    setStateU32(thread, st, kBufOffChannels, w.channels);
    setStateU32(thread, st, kBufOffSamples, w.samples);
    setStateU32(thread, st, kBufOffAvgBytes, w.avg_bytes);
    setStateU32(thread, st, kBufOffBlockAlign, w.block_align);
    setStateU32(thread, st, kBufOffBits, w.bits);
    setStateU32(thread, st, kBufOffCbSize, w.cb_size);
    setStateU32(thread, st, kBufOffHasFmt, w.present ? 1u : 0u);
}

Wfx loadWfx(ThreadCtx& thread, std::uint32_t st) {
    Wfx w;
    w.present = stateU32(thread, st, kBufOffHasFmt) != 0u;
    w.tag = stateU32(thread, st, kBufOffFmtTag);
    w.channels = stateU32(thread, st, kBufOffChannels);
    w.samples = stateU32(thread, st, kBufOffSamples);
    w.avg_bytes = stateU32(thread, st, kBufOffAvgBytes);
    w.block_align = stateU32(thread, st, kBufOffBlockAlign);
    w.bits = stateU32(thread, st, kBufOffBits);
    w.cb_size = stateU32(thread, st, kBufOffCbSize);
    return w;
}

AudioFormat audioFormatOf(const Wfx& w) {
    AudioFormat f;
    if (!w.present) return f;
    f.sample_rate = w.samples ? w.samples : 44100u;
    f.channels = w.channels ? w.channels : 2u;
    f.bits = w.bits ? w.bits : 16u;
    f.block_align = w.block_align ? w.block_align : (f.bits / 8u) * f.channels;
    f.avg_bytes = w.avg_bytes ? w.avg_bytes : f.sample_rate * f.block_align;
    if (f.block_align == 0) f.block_align = 4;
    if (f.avg_bytes == 0) f.avg_bytes = f.sample_rate * f.block_align;
    return f;
}

constexpr std::uint32_t kDsBufferDescBytes = 36u;
constexpr std::uint32_t kDbOffSize = 0;
constexpr std::uint32_t kDbOffFlags = 4;
constexpr std::uint32_t kDbOffBytes = 8;
constexpr std::uint32_t kDbOffReserved = 12;
constexpr std::uint32_t kDbOffFormat = 16;

constexpr std::uint32_t kCapsPrimary = 0x00000001u;
constexpr std::uint32_t kStatusPlaying = 0x00000001u;
constexpr std::uint32_t kStatusLooping = 0x00000002u;
constexpr std::uint32_t kPlayLooping = 0x00000001u;

enum class ObjKind { Device, Buffer, Notify, Unknown };

ObjKind kindOf(const std::string& iface) {
    if (iface.find("Buffer") != std::string::npos) return ObjKind::Buffer;
    if (iface.find("Notify") != std::string::npos) return ObjKind::Notify;
    if (iface.find("Sound") != std::string::npos) return ObjKind::Device;
    return ObjKind::Unknown;
}

std::uint32_t seenOffsetFor(ObjKind kind) {
    switch (kind) {
        case ObjKind::Notify: return kNotifyOffSeen;
        case ObjKind::Buffer: return kBufOffSeen;
        default: return kDevOffSeen;
    }
}

std::uint32_t stateOf(ThreadCtx& thread, std::uint32_t obj) {
    return thread.process == nullptr ? 0u : thread.process->com().user_of(obj);
}

void destroyBufferBlocks(ThreadCtx& thread, std::uint32_t st) {
    if (st == 0u || thread.process == nullptr) return;
    thread.process->audio().removeBuffer(st);
    const std::uint32_t data = stateU32(thread, st, kBufOffData);
    if (data != 0u) guestFree(thread, data);
    guestFree(thread, st);
}

void destroyNotifyBlock(ThreadCtx& thread, std::uint32_t st) {
    if (st == 0u) return;
    // Notification positions belong to the buffer; releasing the notify
    // interface does not clear the AudioEngine notify table.
    guestFree(thread, st);
}

// ---- buffer object creation ----
std::uint32_t createBufferObject(ThreadCtx& thread, std::uint32_t device_obj,
                                 std::uint32_t desc_ea, const char* method,
                                 std::uint32_t* out_state) {
    if (out_state) *out_state = 0u;
    if (thread.process == nullptr) return 0u;
    if (desc_ea == 0u || !readable(thread, desc_ea, kDsBufferDescBytes)) {
        dsLog(method, "lpDirectSoundBufferDesc=0x%08X 为 NULL / 不可读 ⇒ DSERR_INVALIDPARAM",
              desc_ea);
        return 0u;
    }
    auto& mem = thread.process->memory();
    const std::uint8_t* d = mem.base() + desc_ea;
    const std::uint32_t size = le32(d + kDbOffSize);
    const std::uint32_t flags = le32(d + kDbOffFlags);
    const std::uint32_t bytes = le32(d + kDbOffBytes);
    const std::uint32_t fmt_ea = le32(d + kDbOffFormat);
    if (size != kDsBufferDescBytes) {
        dsLog(method, "DSBUFFERDESC.dwSize=%u（期望 %u）—— 仍按 36 字节布局读",
              static_cast<unsigned>(size), static_cast<unsigned>(kDsBufferDescBytes));
    }
    const Wfx wfx = readWfx(thread, fmt_ea);
    if (fmt_ea != 0u && !wfx.present) {
        dsLog(method, "DSBUFFERDESC.lpwfxFormat=0x%08X 不可读 %u 字节（WAVEFORMATEX）⇒ 不读格式",
              fmt_ea, static_cast<unsigned>(kWfxBytes));
    }
    const std::uint32_t alloc_bytes = bytes != 0u ? bytes : 1u;
    const std::uint32_t data = guestAlloc(thread, alloc_bytes, true);
    if (data == 0u) {
        dsLog(method, "guest 堆分配 %u 字节 PCM 块失败 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(alloc_bytes));
        return 0u;
    }
    const std::uint32_t st = guestAlloc(thread, kBufBytes, true);
    if (st == 0u) {
        guestFree(thread, data);
        dsLog(method, "guest 堆分配 %u 字节状态块失败 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(kBufBytes));
        return 0u;
    }
    setStateU32(thread, st, kBufOffMagic, kBufMagic);
    setStateU32(thread, st, kBufOffDevice, device_obj);
    setStateU32(thread, st, kBufOffBytes, bytes);
    setStateU32(thread, st, kBufOffData, data);
    setStateU32(thread, st, kBufOffFlags, flags);
    setStateU32(thread, st, kBufOffFrequency, wfx.present ? wfx.samples : 44100u);
    storeWfx(thread, st, wfx);
    const ComVtableSpec* spec = find_com_vtable("IDirectSoundBuffer8");
    if (spec == nullptr) {
        guestFree(thread, data);
        guestFree(thread, st);
        dsTrap(method, "find_com_vtable(\"IDirectSoundBuffer8\") 返回 null（生成器未注册该接口）");
    }
    const std::uint32_t obj =
        thread.process->com().create_object(thread, spec, st);
    if (obj == 0u) {
        guestFree(thread, data);
        guestFree(thread, st);
        dsLog(method, "在 guest 内存里建 IDirectSoundBuffer8 对象失败");
        return 0u;
    }
    if (out_state) *out_state = st;
    thread.process->audio().addBuffer(st, obj, data, bytes, flags, audioFormatOf(wfx));
    const std::uint32_t dst = stateOf(thread, device_obj);
    bumpState(thread, dst, kDevOffBuffers);
    const std::uint32_t nth = stateU32(thread, dst, kDevOffBuffers);
    if (nth <= kMaxDetailedBuffers) {
        dsLog(method,
              "#%u ⇒ DS_OK：对象 0x%08X bytes=%u flags=0x%08X%s %s（数据块 0x%08X）",
              static_cast<unsigned>(nth), obj, static_cast<unsigned>(bytes),
              static_cast<unsigned>(flags), (flags & kCapsPrimary) != 0u ? " [primary]" : "",
              wfxText(wfx).c_str(), data);
    } else if (nth == kMaxDetailedBuffers + 1u) {
        dsLog(method, "建过 %u 个 buffer：后续同类调用不再逐条打", static_cast<unsigned>(nth));
    }
    return obj;
}

std::uint32_t bufferState(ThreadCtx& thread, std::uint32_t self, const char* method) {
    const std::uint32_t st = stateOf(thread, self);
    if (st == 0u || stateU32(thread, st, kBufOffMagic) != kBufMagic) {
        dsLog(method, "this=0x%08X 不是本模拟器建的 buffer（状态块 0x%08X）⇒ DSERR_INVALIDPARAM",
              self, st);
        return 0u;
    }
    return st;
}

std::uint32_t scanNonZero(ThreadCtx& thread, std::uint32_t ptr, std::uint32_t len) {
    if (ptr == 0u || len == 0u) return 0u;
    MemoryArena* mem = memoryOf(thread);
    if (mem == nullptr || !mem->range_readable(ptr, len)) return 0u;
    const std::uint8_t* p = mem->base() + ptr;
    std::uint32_t nonzero = 0u;
    for (std::uint32_t i = 0; i < len; ++i)
        if (p[i] != 0u) ++nonzero;
    return nonzero;
}

std::uint32_t createDeviceState(ThreadCtx& thread, std::uint32_t* out_state) {
    if (out_state) *out_state = 0u;
    const std::uint32_t st = guestAlloc(thread, kDevBytes, true);
    if (st == 0u) return 0u;
    setStateU32(thread, st, kDevOffMagic, kDevMagic);
    setStateU32(thread, st, kDevOffSpeaker, 0u);
    if (out_state) *out_state = st;
    return st;
}

}  // namespace

// -------------------------------------------------------------------------
// IUnknown (shared by device / buffer / notify)
// -------------------------------------------------------------------------
std::uint32_t com_QueryInterface(ThreadCtx& thread, std::uint32_t self,
                                 std::uint32_t riid, std::uint32_t ppv) {
    if (thread.process == nullptr) return kEInvalidArg;
    auto& com = thread.process->com();
    if (!com.find(self)) {
        dsLog("QueryInterface", "this=0x%08X 不是 ComRegistry 对象 ⇒ E_NOINTERFACE(0x%08X)",
              self, kENoInterface);
        return kENoInterface;
    }
    const std::string iface = com.iface_of(self);
    const ObjKind kind = kindOf(iface);
    const bool buffer = kind == ObjKind::Buffer;
    const bool notify = kind == ObjKind::Notify;
    const char* method = buffer ? "IDirectSoundBuffer8::QueryInterface"
                         : notify ? "IDirectSoundNotify::QueryInterface"
                                  : "IDirectSound8::QueryInterface";
    if (ppv == 0u || !writable(thread, ppv, 4u)) {
        dsLog(method, "ppvObj 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM(0x%08X)", kEInvalidArg);
        return kEInvalidArg;
    }
    if (!thread.process->memory().wr32(ppv, 0u)) return kEInvalidArg;
    if (riid == 0u || !readable(thread, riid, 16u)) {
        dsLog(method, "riid 为 NULL / 不可读 ⇒ DSERR_INVALIDPARAM(0x%08X)", kEInvalidArg);
        return kEInvalidArg;
    }
    if (buffer && sameGuid(thread, riid, kIidDirectSoundNotify)) {
        const std::uint32_t nst = guestAlloc(thread, kNotifyBytes, true);
        if (nst == 0u) return kOutOfMemory;
        setStateU32(thread, nst, kNotifyOffMagic, kNotifyMagic);
        setStateU32(thread, nst, kNotifyOffOwner, stateOf(thread, self));
        const ComVtableSpec* spec = find_com_vtable("IDirectSoundNotify");
        if (spec == nullptr) {
            guestFree(thread, nst);
            dsTrap(method, "find_com_vtable(\"IDirectSoundNotify\") 返回 null");
        }
        const std::uint32_t obj = thread.process->com().create_object(thread, spec, nst);
        if (obj == 0u) {
            guestFree(thread, nst);
            return kOutOfMemory;
        }
        if (!thread.process->memory().wr32(ppv, obj)) {
            (void)thread.process->com().release(thread, obj);
            return kEInvalidArg;
        }
        if (firstTime(thread, stateOf(thread, self), kSeenQi, kBufOffSeen)) {
            dsLog(method, "QI IDirectSoundNotify 成功 ⇒ 新对象 0x%08X", obj);
        }
        return kDsOk;
    }
    bool wanted = false;
    if (buffer) {
        wanted = sameGuid(thread, riid, kIidDirectSoundBuffer8) ||
                 sameGuid(thread, riid, kIidDirectSoundBuffer) ||
                 sameGuid(thread, riid, kIidUnknown);
    } else if (notify) {
        wanted = sameGuid(thread, riid, kIidDirectSoundNotify) ||
                 sameGuid(thread, riid, kIidUnknown);
    } else {
        wanted = sameGuid(thread, riid, kIidDirectSound8) ||
                 sameGuid(thread, riid, kIidDirectSound) ||
                 sameGuid(thread, riid, kIidUnknown);
    }
    if (!wanted) {
        dsLog(method, "riid 不是本对象的接口 ⇒ E_NOINTERFACE(0x%08X)", kENoInterface);
        return kENoInterface;
    }
    if (com.add_ref(thread, self) == 0u) {
        dsLog(method, "this=0x%08X 不是 ComRegistry 建出来的对象 ⇒ E_NOINTERFACE", self);
        return kENoInterface;
    }
    if (!thread.process->memory().wr32(ppv, self)) {
        (void)com.release(thread, self);
        return kEInvalidArg;
    }
    if (firstTime(thread, stateOf(thread, self), kSeenQi, seenOffsetFor(kind))) {
        dsLog(method, "QI 成功 ⇒ 同一对象（refcount=%u）",
              static_cast<unsigned>(com.ref_count(self)));
    }
    return kDsOk;
}

std::uint32_t com_AddRef(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) return 0u;
    const std::uint32_t count = com.add_ref(thread, self);
    if (count == 0u) return 0u;
    const std::string iface = com.iface_of(self);
    const std::uint32_t st = com.user_of(self);
    if (firstTime(thread, st, kSeenAddRef, seenOffsetFor(kindOf(iface)))) {
        dsLog("AddRef", "this=0x%08X ⇒ refcount=%u", self, static_cast<unsigned>(count));
    }
    return count;
}

std::uint32_t com_Release(ThreadCtx& thread, std::uint32_t self) {
    if (thread.process == nullptr) return 0u;
    auto& com = thread.process->com();
    if (!com.find(self)) {
        dsLog("Release", "this=0x%08X 不是本 ComRegistry 的对象 ⇒ 返回 0", self);
        return 0u;
    }
    const std::string iface = com.iface_of(self);
    const ObjKind kind = kindOf(iface);
    const std::uint32_t st = com.user_of(self);
    const bool last = com.ref_count(self) == 1u;
    if (last && kind == ObjKind::Notify) {
        dsLog("Release", "IDirectSoundNotify 0x%08X 释放（count=%u）", self,
              static_cast<unsigned>(stateU32(thread, st, kNotifyOffCount)));
    } else if (last && kind == ObjKind::Buffer && st != 0u) {
        dsLog("Release",
              "IDirectSoundBuffer8 最终账本：bytes=%u flags=0x%08X %s pcmBytes=%u nonzeroBytes=%u "
              "locks=%u plays=%u stops=%u restores=%u volume=%d freq=%u pan=%d",
              static_cast<unsigned>(stateU32(thread, st, kBufOffBytes)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffFlags)),
              wfxText(loadWfx(thread, st)).c_str(),
              static_cast<unsigned>(stateU32(thread, st, kBufOffPcmBytes)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffNonZero)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffLocks)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffPlays)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffStops)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffRestores)),
              static_cast<int>(static_cast<std::int32_t>(stateU32(thread, st, kBufOffVolume))),
              static_cast<unsigned>(stateU32(thread, st, kBufOffFrequency)),
              static_cast<int>(static_cast<std::int32_t>(stateU32(thread, st, kBufOffPan))));
    } else if (last && kind == ObjKind::Device && st != 0u) {
        dsLog("Release",
              "IDirectSound8 最终账本：creates=%u cooperativeLevel=%u hwnd=0x%08X buffers=%u "
              "speakerConfig=0x%08X",
              static_cast<unsigned>(stateU32(thread, st, kDevOffCreates)),
              static_cast<unsigned>(stateU32(thread, st, kDevOffCoop)),
              static_cast<unsigned>(stateU32(thread, st, kDevOffHwnd)),
              static_cast<unsigned>(stateU32(thread, st, kDevOffBuffers)),
              static_cast<unsigned>(stateU32(thread, st, kDevOffSpeaker)));
    }
    const std::uint32_t remaining = com.release(thread, self);
    if (last) {
        if (kind == ObjKind::Buffer) destroyBufferBlocks(thread, st);
        else if (kind == ObjKind::Notify) destroyNotifyBlock(thread, st);
        else if (kind == ObjKind::Device) guestFree(thread, st);
    }
    return last ? 0u : remaining;
}

// -------------------------------------------------------------------------
// IDirectSound8 methods
// -------------------------------------------------------------------------
std::uint32_t com_IDirectSound8_CreateSoundBuffer(ThreadCtx& thread,
                                                  std::uint32_t self,
                                                  std::uint32_t desc,
                                                  std::uint32_t out,
                                                  std::uint32_t outer) {
    if (outer != 0u) {
        dsLog("CreateSoundBuffer", "pUnkOuter=0x%08X 非 NULL（聚合）⇒ DSERR_NOAGGREGATION",
              outer);
        return kDsErrNoAggregation;
    }
    if (out == 0u || !writable(thread, out, 4u)) {
        dsLog("CreateSoundBuffer", "ppDSBuffer=0x%08X 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM", out);
        return kEInvalidArg;
    }
    (void)thread.process->memory().wr32(out, 0u);
    std::uint32_t st = 0;
    const std::uint32_t obj = createBufferObject(thread, self, desc, "CreateSoundBuffer", &st);
    if (obj == 0u) return kEInvalidArg;
    (void)thread.process->memory().wr32(out, obj);
    return kDsOk;
}

std::uint32_t com_IDirectSound8_GetCaps(ThreadCtx& thread, std::uint32_t self,
                                        std::uint32_t caps) {
    const std::uint32_t st = stateOf(thread, self);
    constexpr std::uint32_t kDscapsBytes = 96u;
    if (caps == 0u || !writable(thread, caps, 4u)) {
        dsLog("GetCaps", "lpDSCaps 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM(0x%08X)", kEInvalidArg);
        return kEInvalidArg;
    }
    const std::uint8_t* raw = thread.process->memory().base() + caps;
    const std::uint32_t size = le32(raw);
    if (size < kDscapsBytes) {
        dsLog("GetCaps", "DSCAPS.dwSize=%u < %u ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(size), static_cast<unsigned>(kDscapsBytes));
        return kEInvalidArg;
    }
    std::uint8_t buf[kDscapsBytes];
    std::memset(buf, 0, sizeof(buf));
    putLe32(buf + 0, kDscapsBytes);
    putLe32(buf + 4, 0x00000002u);
    putLe32(buf + 8, 8000u);
    putLe32(buf + 12, 192000u);
    putLe32(buf + 16, 1u);
    if (!writeBytes(thread, caps, buf, sizeof(buf))) return kEInvalidArg;
    if (firstTime(thread, st, kSeenGetCaps, kDevOffSeen)) {
        dsLog("GetCaps", "⇒ DS_OK：静音设备（primary=%u，硬件缓冲 0，采样率 8000..192000）",
              static_cast<unsigned>(stateU32(thread, st, kDevOffBuffers)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSound8_DuplicateSoundBuffer(ThreadCtx& thread,
                                                     std::uint32_t self,
                                                     std::uint32_t src,
                                                     std::uint32_t out) {
    if (out == 0u || !writable(thread, out, 4u)) {
        dsLog("DuplicateSoundBuffer", "ppDSBDuplicate=0x%08X 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM",
              out);
        return kEInvalidArg;
    }
    (void)thread.process->memory().wr32(out, 0u);
    const std::uint32_t src_st = stateOf(thread, src);
    if (src_st == 0u || stateU32(thread, src_st, kBufOffMagic) != kBufMagic) {
        dsLog("DuplicateSoundBuffer", "lpDSBuffer=0x%08X 不是本模拟器建的 buffer ⇒ DSERR_INVALIDPARAM",
              src);
        return kEInvalidArg;
    }
    const std::uint32_t src_bytes = stateU32(thread, src_st, kBufOffBytes);
    const std::uint32_t src_data = stateU32(thread, src_st, kBufOffData);
    const std::uint32_t flags = stateU32(thread, src_st, kBufOffFlags);
    const Wfx wfx = loadWfx(thread, src_st);
    const std::uint32_t alloc_bytes = src_bytes != 0u ? src_bytes : 1u;
    const std::uint32_t data = guestAlloc(thread, alloc_bytes, true);
    const std::uint32_t st = data != 0u ? guestAlloc(thread, kBufBytes, true) : 0u;
    if (data == 0u || st == 0u) {
        if (data != 0u) guestFree(thread, data);
        dsLog("DuplicateSoundBuffer", "guest 堆分配失败 ⇒ DSERR_INVALIDPARAM");
        return kEInvalidArg;
    }
    if (src_data != 0u && readable(thread, src_data, alloc_bytes)) {
        auto& mem = thread.process->memory();
        std::memcpy(mem.base() + data, mem.base() + src_data, alloc_bytes);
    }
    setStateU32(thread, st, kBufOffMagic, kBufMagic);
    setStateU32(thread, st, kBufOffDevice, self);
    setStateU32(thread, st, kBufOffBytes, src_bytes);
    setStateU32(thread, st, kBufOffData, data);
    setStateU32(thread, st, kBufOffFlags, flags);
    setStateU32(thread, st, kBufOffFrequency, stateU32(thread, src_st, kBufOffFrequency));
    storeWfx(thread, st, wfx);
    const ComVtableSpec* spec = find_com_vtable("IDirectSoundBuffer8");
    if (spec == nullptr) {
        guestFree(thread, data);
        guestFree(thread, st);
        dsTrap("DuplicateSoundBuffer", "find_com_vtable(\"IDirectSoundBuffer8\") 返回 null");
    }
    const std::uint32_t obj = thread.process->com().create_object(thread, spec, st);
    if (obj == 0u) {
        guestFree(thread, data);
        guestFree(thread, st);
        dsLog("DuplicateSoundBuffer", "建 IDirectSoundBuffer8 对象失败");
        return kEInvalidArg;
    }
    bumpState(thread, stateOf(thread, self), kDevOffBuffers);
    thread.process->audio().addBuffer(st, obj, data, src_bytes, flags, audioFormatOf(wfx));
    if (firstTime(thread, stateOf(thread, self), kSeenDuplicate, kDevOffSeen)) {
        dsLog("DuplicateSoundBuffer", "源 0x%08X ⇒ 新对象 0x%08X（独立 %u 字节 PCM 块 0x%08X）",
              src, obj, static_cast<unsigned>(alloc_bytes), data);
    }
    (void)thread.process->memory().wr32(out, obj);
    return kDsOk;
}

std::uint32_t com_IDirectSound8_SetCooperativeLevel(ThreadCtx& thread,
                                                    std::uint32_t self,
                                                    std::uint32_t hwnd,
                                                    std::uint32_t level) {
    const std::uint32_t st = stateOf(thread, self);
    setStateU32(thread, st, kDevOffHwnd, hwnd);
    setStateU32(thread, st, kDevOffCoop, level);
    if (firstTime(thread, st, kSeenSetCoop, kDevOffSeen)) {
        dsLog("SetCooperativeLevel", "hwnd=0x%08X level=%u ⇒ DS_OK", hwnd,
              static_cast<unsigned>(level));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSound8_GetSpeakerConfig(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t out) {
    const std::uint32_t st = stateOf(thread, self);
    const std::uint32_t cfg = stateU32(thread, st, kDevOffSpeaker);
    if (out == 0u || !writable(thread, out, 4u)) {
        dsLog("GetSpeakerConfig", "pdwSpeakerConfig 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM");
        return kEInvalidArg;
    }
    (void)thread.process->memory().wr32(out, cfg);
    if (firstTime(thread, st, kSeenSpeaker, kDevOffSeen)) {
        dsLog("GetSpeakerConfig", "⇒ DS_OK：0x%08X", static_cast<unsigned>(cfg));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSound8_SetSpeakerConfig(ThreadCtx& thread,
                                                 std::uint32_t self,
                                                 std::uint32_t cfg) {
    const std::uint32_t st = stateOf(thread, self);
    setStateU32(thread, st, kDevOffSpeaker, cfg);
    if (firstTime(thread, st, kSeenSpeaker, kDevOffSeen)) {
        dsLog("SetSpeakerConfig", "0x%08X ⇒ DS_OK", static_cast<unsigned>(cfg));
    }
    return kDsOk;
}

// -------------------------------------------------------------------------
// IDirectSoundBuffer8 methods
// -------------------------------------------------------------------------
std::uint32_t com_IDirectSoundBuffer8_GetCaps(ThreadCtx& thread,
                                              std::uint32_t self,
                                              std::uint32_t out) {
    const std::uint32_t st = bufferState(thread, self, "GetCaps");
    if (st == 0u) return kEInvalidArg;
    constexpr std::uint32_t kDsbcapsBytes = 20u;
    if (out == 0u || !writable(thread, out, kDsbcapsBytes)) {
        dsLog("GetCaps", "lpDSBCaps=0x%08X 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM", out);
        return kEInvalidArg;
    }
    std::uint8_t buf[kDsbcapsBytes];
    std::memset(buf, 0, sizeof(buf));
    putLe32(buf + 0, kDsbcapsBytes);
    putLe32(buf + 4, stateU32(thread, st, kBufOffFlags));
    putLe32(buf + 8, stateU32(thread, st, kBufOffBytes));
    putLe32(buf + 12, 0u);
    putLe32(buf + 16, 0u);
    if (!writeBytes(thread, out, buf, sizeof(buf))) return kEInvalidArg;
    if (firstTime(thread, st, kSeenGetCaps, kBufOffSeen)) {
        dsLog("GetCaps", "⇒ DS_OK flags=0x%08X bytes=%u",
              static_cast<unsigned>(stateU32(thread, st, kBufOffFlags)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffBytes)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetCurrentPosition(ThreadCtx& thread,
                                                         std::uint32_t self,
                                                         std::uint32_t play_out,
                                                         std::uint32_t write_out) {
    const std::uint32_t st = bufferState(thread, self, "GetCurrentPosition");
    if (st == 0u) return kEInvalidArg;
    auto& audio = thread.process->audio();
    const std::uint32_t cursor = audio.enabled() ? audio.playedCursor(st)
                                                 : stateU32(thread, st, kBufOffCursor);
    if (play_out != 0u && writable(thread, play_out, 4u))
        (void)thread.process->memory().wr32(play_out, cursor);
    if (write_out != 0u && writable(thread, write_out, 4u))
        (void)thread.process->memory().wr32(write_out, cursor);
    if (firstTime(thread, st, kSeenGetPos, kBufOffSeen)) {
        dsLog("GetCurrentPosition", "⇒ DS_OK play=%u write=%u（%s）",
              static_cast<unsigned>(cursor), static_cast<unsigned>(cursor),
              audio.enabled() ? "设备游标（%bytes）" : "静音设备：累计 Unlock 字节");
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetFormat(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t out,
                                                std::uint32_t cap,
                                                std::uint32_t written) {
    const std::uint32_t st = bufferState(thread, self, "GetFormat");
    if (st == 0u) return kEInvalidArg;
    const Wfx w = loadWfx(thread, st);
    if (!w.present) {
        dsLog("GetFormat", "这个 buffer 没有 WAVEFORMATEX（primary buffer 在 SetFormat 之前）⇒ DSERR_INVALIDCALL");
        return kDsErrInvalidCall;
    }
    if (written != 0u && writable(thread, written, 4u))
        (void)thread.process->memory().wr32(written, kWfxBytes);
    if (out == 0u || cap < kWfxBytes || !writable(thread, out, kWfxBytes)) {
        dsLog("GetFormat", "缓冲 0x%08X 容量 %u < %u ⇒ DSERR_INVALIDPARAM", out,
              static_cast<unsigned>(cap), static_cast<unsigned>(kWfxBytes));
        return kEInvalidArg;
    }
    std::uint8_t buf[kWfxBytes];
    std::memset(buf, 0, sizeof(buf));
    putLe16(buf + 0, static_cast<std::uint16_t>(w.tag));
    putLe16(buf + 2, static_cast<std::uint16_t>(w.channels));
    putLe32(buf + 4, w.samples);
    putLe32(buf + 8, w.avg_bytes);
    putLe16(buf + 12, static_cast<std::uint16_t>(w.block_align));
    putLe16(buf + 14, static_cast<std::uint16_t>(w.bits));
    putLe16(buf + 16, static_cast<std::uint16_t>(w.cb_size));
    if (!writeBytes(thread, out, buf, sizeof(buf))) return kEInvalidArg;
    if (firstTime(thread, st, kSeenGetFormat, kBufOffSeen)) {
        dsLog("GetFormat", "⇒ DS_OK %s", wfxText(w).c_str());
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_SetFormat(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t fmt_ea) {
    const std::uint32_t st = bufferState(thread, self, "SetFormat");
    if (st == 0u) return kEInvalidArg;
    const Wfx w = readWfx(thread, fmt_ea);
    if (!w.present) {
        dsLog("SetFormat", "lpcfxFormat=0x%08X 为 NULL / 不可读 ⇒ DSERR_INVALIDPARAM", fmt_ea);
        return kEInvalidArg;
    }
    storeWfx(thread, st, w);
    setStateU32(thread, st, kBufOffFrequency, w.samples);
    thread.process->audio().setFormat(st, audioFormatOf(w));
    if (firstTime(thread, st, kSeenSetFormat, kBufOffSeen)) {
        dsLog("SetFormat", "⇒ DS_OK %s", wfxText(w).c_str());
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetVolume(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t out) {
    const std::uint32_t st = bufferState(thread, self, "GetVolume");
    if (st == 0u) return kEInvalidArg;
    if (out == 0u || !writable(thread, out, 4u)) return kEInvalidArg;
    (void)thread.process->memory().wr32(out, stateU32(thread, st, kBufOffVolume));
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_SetVolume(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t centibel_arg) {
    const std::uint32_t st = bufferState(thread, self, "SetVolume");
    if (st == 0u) return kEInvalidArg;
    const std::int32_t v = static_cast<std::int32_t>(centibel_arg);
    setStateU32(thread, st, kBufOffVolume, static_cast<std::uint32_t>(v));
    thread.process->audio().setVolume(st, v);
    if (firstTime(thread, st, kSeenSetVolume, kBufOffSeen)) {
        dsLog("SetVolume", "%d（1/100 dB）⇒ DS_OK", static_cast<int>(v));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetPan(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t out) {
    const std::uint32_t st = bufferState(thread, self, "GetPan");
    if (st == 0u) return kEInvalidArg;
    if (out == 0u || !writable(thread, out, 4u)) return kEInvalidArg;
    (void)thread.process->memory().wr32(out, stateU32(thread, st, kBufOffPan));
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_SetPan(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t pan_arg) {
    const std::uint32_t st = bufferState(thread, self, "SetPan");
    if (st == 0u) return kEInvalidArg;
    const std::int32_t v = static_cast<std::int32_t>(pan_arg);
    setStateU32(thread, st, kBufOffPan, static_cast<std::uint32_t>(v));
    thread.process->audio().setPan(st, v);
    if (firstTime(thread, st, kSeenSetPan, kBufOffSeen)) {
        dsLog("SetPan", "%d（1/100 dB 的左右偏置）⇒ DS_OK", static_cast<int>(v));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetFrequency(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t out) {
    const std::uint32_t st = bufferState(thread, self, "GetFrequency");
    if (st == 0u) return kEInvalidArg;
    if (out == 0u || !writable(thread, out, 4u)) return kEInvalidArg;
    (void)thread.process->memory().wr32(out, stateU32(thread, st, kBufOffFrequency));
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_SetFrequency(ThreadCtx& thread,
                                                   std::uint32_t self,
                                                   std::uint32_t hz) {
    const std::uint32_t st = bufferState(thread, self, "SetFrequency");
    if (st == 0u) return kEInvalidArg;
    setStateU32(thread, st, kBufOffFrequency, hz);
    if (firstTime(thread, st, kSeenSetFreq, kBufOffSeen)) {
        dsLog("SetFrequency", "%u Hz ⇒ DS_OK", static_cast<unsigned>(hz));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_GetStatus(ThreadCtx& thread,
                                                std::uint32_t self,
                                                std::uint32_t out) {
    const std::uint32_t st = bufferState(thread, self, "GetStatus");
    if (st == 0u) return kEInvalidArg;
    std::uint32_t status = 0u;
    if (stateU32(thread, st, kBufOffPlaying) != 0u) {
        status |= kStatusPlaying;
        if (stateU32(thread, st, kBufOffLooping) != 0u) status |= kStatusLooping;
    }
    if (out != 0u && writable(thread, out, 4u))
        (void)thread.process->memory().wr32(out, status);
    if (firstTime(thread, st, kSeenStatus, kBufOffSeen)) {
        dsLog("GetStatus", "⇒ DS_OK 0x%08X（PLAYING=%d LOOPING=%d；plays=%u）", status,
              (status & kStatusPlaying) != 0u ? 1 : 0,
              (status & kStatusLooping) != 0u ? 1 : 0,
              static_cast<unsigned>(stateU32(thread, st, kBufOffPlays)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_Lock(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t offset,
                                           std::uint32_t want,
                                           std::uint32_t p1,
                                           std::uint32_t b1,
                                           std::uint32_t p2,
                                           std::uint32_t b2,
                                           std::uint32_t flags_arg) {
    const std::uint32_t st = bufferState(thread, self, "Lock");
    if (st == 0u) return kEInvalidArg;
    const std::uint32_t bytes = stateU32(thread, st, kBufOffBytes);
    const std::uint32_t data = stateU32(thread, st, kBufOffData);
    if (bytes != 0u && offset >= bytes) {
        dsLog("Lock", "offset=%u 到达/越过缓冲 %u 字节 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(offset), static_cast<unsigned>(bytes));
        return kEInvalidArg;
    }
    if (want != 0xFFFFFFFFu && want > bytes) {
        dsLog("Lock", "dwBytes=%u > 缓冲 %u 字节 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(want), static_cast<unsigned>(bytes));
        return kEInvalidArg;
    }
    if (want == 0xFFFFFFFFu) {
        if (offset != 0u) {
            dsLog("Lock", "DSBLOCK_ENTIREBUFFER 只支持 offset=0（收到 %u）⇒ DSERR_INVALIDPARAM",
                  static_cast<unsigned>(offset));
            return kEInvalidArg;
        }
        const std::uint32_t whole = bytes;
        const std::uint32_t n1 = whole;
        const std::uint32_t ptr1 = data;
        if (p1 == 0u || b1 == 0u || !writable(thread, p1, 4u) || !writable(thread, b1, 4u)) {
            dsLog("Lock", "DSBLOCK_ENTIREBUFFER：ppvAudioPtr1 / pdwAudioBytes1 为 NULL / 不可写");
            return kEInvalidArg;
        }
        if (!thread.process->memory().wr32(p1, ptr1) ||
            !thread.process->memory().wr32(b1, n1)) {
            return kEInvalidArg;
        }
        if (p2 != 0u && writable(thread, p2, 4u)) (void)thread.process->memory().wr32(p2, 0u);
        if (b2 != 0u && writable(thread, b2, 4u)) (void)thread.process->memory().wr32(b2, 0u);
        setStateU32(thread, st, kBufOffLock1, ptr1);
        setStateU32(thread, st, kBufOffLock1Bytes, n1);
        setStateU32(thread, st, kBufOffLock2, 0u);
        setStateU32(thread, st, kBufOffLock2Bytes, 0u);
        bumpState(thread, st, kBufOffLockDepth);
        bumpState(thread, st, kBufOffLocks);
        if (firstTime(thread, st, kSeenLock, kBufOffSeen)) {
            dsLog("Lock", "整块（DSBLOCK_ENTIREBUFFER）offset=%u ⇒ DS_OK p1=0x%08X b1=%u",
                  static_cast<unsigned>(offset), ptr1, static_cast<unsigned>(n1));
        }
        return kDsOk;
    }
    if (p1 == 0u || b1 == 0u || !writable(thread, p1, 4u) || !writable(thread, b1, 4u)) {
        dsLog("Lock", "ppvAudioPtr1=0x%08X / pdwAudioBytes1=0x%08X 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM",
              p1, b1);
        return kEInvalidArg;
    }
    const std::uint32_t avail = bytes - offset;
    const std::uint32_t n1 = want < avail ? want : avail;
    const std::uint32_t n2 = want - n1;
    if (n2 != 0u &&
        (p2 == 0u || b2 == 0u || !writable(thread, p2, 4u) || !writable(thread, b2, 4u))) {
        dsLog("Lock", "跨回绕 %u 字节，但 ppvAudioPtr2=0x%08X / pdwAudioBytes2=0x%08X 不可写 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(n2), p2, b2);
        return kEInvalidArg;
    }
    const std::uint32_t ptr1 = data + offset;
    if (!thread.process->memory().wr32(p1, ptr1) ||
        !thread.process->memory().wr32(b1, n1)) {
        return kEInvalidArg;
    }
    std::uint32_t ptr2 = 0u;
    if (n2 != 0u) {
        ptr2 = data;
        if (!thread.process->memory().wr32(p2, ptr2) ||
            !thread.process->memory().wr32(b2, n2)) {
            return kEInvalidArg;
        }
    } else {
        if (p2 != 0u && writable(thread, p2, 4u)) (void)thread.process->memory().wr32(p2, 0u);
        if (b2 != 0u && writable(thread, b2, 4u)) (void)thread.process->memory().wr32(b2, 0u);
    }
    setStateU32(thread, st, kBufOffLock1, ptr1);
    setStateU32(thread, st, kBufOffLock1Bytes, n1);
    setStateU32(thread, st, kBufOffLock2, ptr2);
    setStateU32(thread, st, kBufOffLock2Bytes, n2);
    bumpState(thread, st, kBufOffLockDepth);
    bumpState(thread, st, kBufOffLocks);
    if (firstTime(thread, st, kSeenLock, kBufOffSeen)) {
        dsLog("Lock",
              "offset=%u bytes=%u flags=0x%08X ⇒ DS_OK p1=0x%08X b1=%u p2=0x%08X b2=%u（缓冲共 %u 字节）",
              static_cast<unsigned>(offset), static_cast<unsigned>(want),
              static_cast<unsigned>(flags_arg), ptr1, static_cast<unsigned>(n1), ptr2,
              static_cast<unsigned>(n2), static_cast<unsigned>(bytes));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_Unlock(ThreadCtx& thread,
                                             std::uint32_t self,
                                             std::uint32_t p1,
                                             std::uint32_t n1,
                                             std::uint32_t p2,
                                             std::uint32_t n2) {
    const std::uint32_t st = bufferState(thread, self, "Unlock");
    if (st == 0u) return kEInvalidArg;
    if (stateU32(thread, st, kBufOffLockDepth) == 0u) {
        dsLog("Unlock", "没有未完成的 Lock ⇒ DSERR_INVALIDCALL(0x%08X)", kDsErrInvalidCall);
        return kDsErrInvalidCall;
    }
    if (p1 != stateU32(thread, st, kBufOffLock1) || n1 != stateU32(thread, st, kBufOffLock1Bytes)) {
        dsLog("Unlock",
              "p1=0x%08X n1=%u 与 Lock 记下的 p1=0x%08X n1=%u 不一致 ⇒ DSERR_INVALIDPARAM",
              p1, static_cast<unsigned>(n1),
              static_cast<unsigned>(stateU32(thread, st, kBufOffLock1)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffLock1Bytes)));
        return kEInvalidArg;
    }
    const std::uint32_t locked2 = stateU32(thread, st, kBufOffLock2);
    const std::uint32_t locked2_bytes = stateU32(thread, st, kBufOffLock2Bytes);
    if ((n2 != 0u && (p2 != locked2 || n2 != locked2_bytes)) ||
        (n2 == 0u && locked2_bytes != 0u)) {
        dsLog("Unlock", "p2=0x%08X n2=%u 与 Lock 记下的 p2=0x%08X n2=%u 不一致 ⇒ DSERR_INVALIDPARAM",
              p2, static_cast<unsigned>(n2), locked2, static_cast<unsigned>(locked2_bytes));
        return kEInvalidArg;
    }
    const std::uint32_t nonzero = scanNonZero(thread, p1, n1) + scanNonZero(thread, p2, n2);
    const std::uint32_t total = n1 + n2;
    bumpState(thread, st, kBufOffPcmBytes, total);
    bumpState(thread, st, kBufOffNonZero, nonzero);
    if (!thread.process->audio().enabled()) {
        setStateU32(thread, st, kBufOffCursor, stateU32(thread, st, kBufOffPcmBytes));
    }
    setStateU32(thread, st, kBufOffLockDepth, 0u);
    setStateU32(thread, st, kBufOffLock1, 0u);
    setStateU32(thread, st, kBufOffLock1Bytes, 0u);
    setStateU32(thread, st, kBufOffLock2, 0u);
    setStateU32(thread, st, kBufOffLock2Bytes, 0u);
    if (firstTime(thread, st, kSeenUnlock, kBufOffSeen)) {
        dsLog("Unlock",
              "p1=0x%08X n1=%u p2=0x%08X n2=%u ⇒ DS_OK（非 0 字节 %u；累计 PCM 字节 %u，plays=%u）",
              p1, static_cast<unsigned>(n1), p2, static_cast<unsigned>(n2),
              static_cast<unsigned>(nonzero),
              static_cast<unsigned>(stateU32(thread, st, kBufOffPcmBytes)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffPlays)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_Play(ThreadCtx& thread,
                                           std::uint32_t self,
                                           std::uint32_t reserved,
                                           std::uint32_t priority,
                                           std::uint32_t flags_arg) {
    (void)reserved;
    (void)priority;
    const std::uint32_t st = bufferState(thread, self, "Play");
    if (st == 0u) return kEInvalidArg;
    setStateU32(thread, st, kBufOffPlaying, 1u);
    setStateU32(thread, st, kBufOffLooping, (flags_arg & kPlayLooping) != 0u ? 1u : 0u);
    bumpState(thread, st, kBufOffPlays);
    const bool looping = (flags_arg & kPlayLooping) != 0u;
    thread.process->audio().play(st, looping);
    if (firstTime(thread, st, kSeenPlay, kBufOffSeen)) {
        dsLog("Play", "dwFlags=0x%08X（LOOPING=%d）⇒ DS_OK（%s；这是第 %u 次 Play）",
              static_cast<unsigned>(flags_arg), looping ? 1 : 0,
              thread.process->audio().enabled() ? "设备模型混音" : "不出声",
              static_cast<unsigned>(stateU32(thread, st, kBufOffPlays)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_Stop(ThreadCtx& thread,
                                           std::uint32_t self) {
    const std::uint32_t st = bufferState(thread, self, "Stop");
    if (st == 0u) return kEInvalidArg;
    setStateU32(thread, st, kBufOffPlaying, 0u);
    setStateU32(thread, st, kBufOffLooping, 0u);
    bumpState(thread, st, kBufOffStops);
    thread.process->audio().stop(st);
    if (firstTime(thread, st, kSeenStop, kBufOffSeen)) {
        dsLog("Stop", "⇒ DS_OK（第 %u 次 Stop；游标停在 %u 字节）",
              static_cast<unsigned>(stateU32(thread, st, kBufOffStops)),
              static_cast<unsigned>(stateU32(thread, st, kBufOffCursor)));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_SetCurrentPosition(ThreadCtx& thread,
                                                          std::uint32_t self,
                                                          std::uint32_t pos) {
    const std::uint32_t st = bufferState(thread, self, "SetCurrentPosition");
    if (st == 0u) return kEInvalidArg;
    const std::uint32_t bytes = stateU32(thread, st, kBufOffBytes);
    if (pos > bytes) {
        dsLog("SetCurrentPosition", "dwNewPosition=%u 越过缓冲 %u 字节 ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(pos), static_cast<unsigned>(bytes));
        return kEInvalidArg;
    }
    setStateU32(thread, st, kBufOffCursor, pos);
    thread.process->audio().setPosition(st, pos);
    if (firstTime(thread, st, kSeenSetPos, kBufOffSeen)) {
        dsLog("SetCurrentPosition", "%u ⇒ DS_OK", static_cast<unsigned>(pos));
    }
    return kDsOk;
}

std::uint32_t com_IDirectSoundBuffer8_Restore(ThreadCtx& thread,
                                              std::uint32_t self) {
    const std::uint32_t st = bufferState(thread, self, "Restore");
    if (st == 0u) return kEInvalidArg;
    bumpState(thread, st, kBufOffRestores);
    if (firstTime(thread, st, kSeenRestore, kBufOffSeen)) {
        dsLog("Restore", "⇒ DS_OK（第 %u 次 Restore）",
              static_cast<unsigned>(stateU32(thread, st, kBufOffRestores)));
    }
    return kDsOk;
}

// -------------------------------------------------------------------------
// IDirectSoundNotify::SetNotificationPositions
// -------------------------------------------------------------------------
std::uint32_t com_IDirectSoundNotify_SetNotificationPositions(
    ThreadCtx& thread, std::uint32_t self, std::uint32_t count_arg,
    std::uint32_t positions) {
    const std::uint32_t st = stateOf(thread, self);
    if (st == 0u || !readable(thread, st, kNotifyBytes) ||
        stateU32(thread, st, kNotifyOffMagic) != kNotifyMagic) {
        dsLog("SetNotificationPositions",
              "this=0x%08X 不是本模拟器建的 notify 对象 ⇒ DSERR_INVALIDPARAM", self);
        return kEInvalidArg;
    }
    const std::uint32_t count = count_arg;
    if (count > kMaxNotifyPositions) {
        dsLog("SetNotificationPositions", "cPositions=%u > %u ⇒ DSERR_INVALIDPARAM",
              static_cast<unsigned>(count), static_cast<unsigned>(kMaxNotifyPositions));
        return kEInvalidArg;
    }
    if (count != 0u && (positions == 0u || !readable(thread, positions, count * 8u))) {
        dsLog("SetNotificationPositions", "pPositions=0x%08X 不可读 %u 项 ⇒ DSERR_INVALIDPARAM",
              positions, static_cast<unsigned>(count));
        return kEInvalidArg;
    }
    std::uint32_t offsets[kMaxNotifyPositions] = {};
    auto& mem = thread.process->memory();
    for (std::uint32_t i = 0; i < count; ++i) {
        offsets[i] = le32(mem.base() + positions + 8u * i);
        setStateU32(thread, st, kNotifyOffPositions + 8u * i, offsets[i]);
        setStateU32(thread, st, kNotifyOffPositions + 8u * i + 4u,
                    le32(mem.base() + positions + 8u * i + 4u));
    }
    setStateU32(thread, st, kNotifyOffCount, count);
    const std::uint32_t owner = stateU32(thread, st, kNotifyOffOwner);
    if (owner != 0u) thread.process->audio().setNotify(owner, count, offsets);
    if (firstTime(thread, st, kSeenQi, kNotifyOffSeen)) {
        dsLog("SetNotificationPositions", "count=%u offsets=%u,%u,%u,%u ⇒ DS_OK", count,
              count > 0u ? offsets[0] : 0u, count > 1u ? offsets[1] : 0u,
              count > 2u ? offsets[2] : 0u, count > 3u ? offsets[3] : 0u);
    }
    return kDsOk;
}

// -------------------------------------------------------------------------
// Dynamic export: DirectSoundCreate
// -------------------------------------------------------------------------
std::uint32_t DirectSoundCreate(ThreadCtx& thread, std::uint32_t guid,
                                std::uint32_t out, std::uint32_t outer) {
    if (thread.process == nullptr) return kEInvalidArg;
    if (outer != 0u) {
        dsLog("DirectSoundCreate", "pUnkOuter=0x%08X 非 NULL（聚合）⇒ DSERR_NOAGGREGATION", outer);
        return kDsErrNoAggregation;
    }
    if (out == 0u || !writable(thread, out, 4u)) {
        dsLog("DirectSoundCreate", "ppDS=0x%08X 为 NULL / 不可写 ⇒ DSERR_INVALIDPARAM", out);
        return kEInvalidArg;
    }
    (void)thread.process->memory().wr32(out, 0u);
    if (guid != 0u) {
        if (!readable(thread, guid, 16u)) {
            dsLog("DirectSoundCreate", "pcGuidDevice=0x%08X 既不是 NULL 也不是可读的 GUID ⇒ 拒绝",
                  guid);
            return kEInvalidArg;
        }
        dsLog("DirectSoundCreate",
              "pcGuidDevice=0x%08X 指向具体设备 GUID：只有一台虚拟设备 ⇒ 按默认设备处理", guid);
    }
    std::uint32_t st = 0u;
    if (createDeviceState(thread, &st) == 0u) {
        dsLog("DirectSoundCreate", "guest 堆分配设备状态块失败 ⇒ DSERR_INVALIDPARAM");
        return kEInvalidArg;
    }
    const ComVtableSpec* spec = find_com_vtable("IDirectSound8");
    if (spec == nullptr) {
        guestFree(thread, st);
        dsTrap("DirectSoundCreate", "find_com_vtable(\"IDirectSound8\") 返回 null");
    }
    const std::uint32_t obj = thread.process->com().create_object(thread, spec, st);
    if (obj == 0u) {
        guestFree(thread, st);
        dsLog("DirectSoundCreate", "建 IDirectSound8 对象失败");
        return kEInvalidArg;
    }
    bumpState(thread, st, kDevOffCreates);
    if (!thread.process->memory().wr32(out, obj)) return kEInvalidArg;
    dsLog("DirectSoundCreate",
          "pcGuidDevice=0x%08X ⇒ DS_OK(0) + IDirectSound8 对象 0x%08X（状态块 0x%08X）", guid, obj,
          st);
    return kDsOk;
}

}  // namespace age::runtime::win32::dsound
