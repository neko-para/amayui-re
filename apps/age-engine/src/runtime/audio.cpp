// age-engine · 音频设备模型 / feeder 线程（照搬 emulator-lift `src/host/audio.cpp`）
//
// 与 lift 的差异（仅宿主装配面，见 `.tmp/sdl-eval/step3-audio-design.md` §4.3）：
//   * 没有 X86 / GuestToken / GuestCallStack / GuestLayout；guest 回调走
//     `call_guest_callback<std::uint32_t(std::uint32_t, std::uint32_t>>(*feeder_ctx_,
//     0x004B6C30, stream, quarter)`，feeder 的 guest 上下文是普通 ThreadCtx，在
//     feederThreadMain 里用 ThreadActivation 绑定。
//   * 时钟用 std::chrono::steady_clock 自算 100 ns。
//   * feeder 独立 TEB / guest 栈由 MemoryArena::virtual_alloc 动态分配。
//   * 日志直接写 stderr（`[audio] …`）；`LIFT_AUDIO_TRACE` 开逐 fill 诊断。
//   * 静音门在唯一交付点（generateTo 末尾、pushMixed 之前）——未改。
//
// ★ 核心正确性原样保留：Buffer 状态、cursorOf、fireCrossings、generateTo 的定点插值 /
//   增益 / 饱和、写见证、stop/setPosition/addBuffer/removeBuffer 的三层 generation
//   作废 + waitFill、AudioStats 口径、静音门、feeder 的 12 段 native 重排。

#include "audio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <SDL3/SDL.h>

#include "critical_sections.h"
#include "dynamic_dispatch.h"
#include "guest_call.h"
#include "memory_arena.h"
#include "os_state.h"

namespace age::runtime {
namespace {

constexpr std::uint32_t kSampleRate = 48000u;
constexpr std::uint32_t kBlockAlign = 4u;  // 16 bit / 2 ch
constexpr std::uint32_t kBytesPerSec = kSampleRate * kBlockAlign;  // 192000
constexpr std::uint64_t kTicksPerSec = 10'000'000ull;             // 100 ns ticks

static_assert(kThreadLeadBytes ==
                  (static_cast<std::uint64_t>(kBytesPerSec) * 100ull) / 1000ull,
              "audio_policy.h 的 kThreadLeadBytes 与 48k/16bit/2ch 的字节率漂了");

constexpr std::uint32_t kFillWaitTimeoutMs = 3000;

constexpr std::uint32_t kFeederStartEa = 0x004B5AA0u;
constexpr std::uint32_t kSoundSlots = 0x654u;       // [Sound+0x654+4*s] = SoundBuffer*
constexpr std::uint32_t kSoundCsBase = 0x690u;      // [Sound+0x690+24*s] = CRITICAL_SECTION
constexpr std::uint32_t kSoundInflight = 0x7F8u;    // [Sound+0x7F8+4*s] = 在飞计数
constexpr std::uint32_t kSoundQuitEvent = 0x514u;   // 事件 #60
constexpr std::uint32_t kSlotCount = 15u;
constexpr std::uint32_t kStreamDsBuffer = 0x40Cu;   // SoundBuffer +0x40C = IDirectSoundBuffer8
constexpr std::uint32_t kStreamBytes = 0x444u;      // SoundBuffer +0x444 = 环长度 L
constexpr std::uint32_t kStreamWrittenLaps = 0x2468u;
constexpr std::uint32_t kStreamDone = 0x2458u;
constexpr std::uint32_t kSub4B6C30 = 0x004B6C30u;

constexpr std::uint32_t kGuestPageSize = 4096u;
constexpr std::uint32_t kFeederStackBytes = 1024u * 1024u;

std::int32_t gainQ16(double amp) {
    if (!(amp > 0.0)) return 0;
    const double q = amp * 65536.0;
    if (q >= 2147483000.0) return 2147483000;
    return static_cast<std::int32_t>(q + 0.5);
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

bool traceEnabled() { return std::getenv("LIFT_AUDIO_TRACE") != nullptr; }

void audioLog(const char* fmt, ...) {
    std::fprintf(stderr, "[audio] ");
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

void traceDword(const MemoryArena& mem, std::uint32_t ea, char* out, std::size_t n) {
    if (n == 0) return;
    if (mem.range_readable(ea, 4)) {
        const auto value = mem.rd32(ea);
        if (value.has_value()) {
            std::snprintf(out, n, "0x%08X", static_cast<unsigned>(*value));
            return;
        }
    }
    std::snprintf(out, n, "?");
}

bool resolveFeederEntry(ProcessState& process, std::string* err) {
    const auto lookup = process.guest_fn_lookup();
    if (lookup == nullptr) {
        if (err) *err = "guest callback resolver not installed (ProcessState::set_guest_fn_lookup)";
        return false;
    }
    constexpr auto expected =
        dynamic_dispatch::fn_traits<std::uint32_t(std::uint32_t, std::uint32_t)>::signature;
    std::uintptr_t addr = 0;
    const char* module = nullptr;
    const char* name = nullptr;
    if (!lookup(kSub4B6C30, expected, &addr, &module, &name) || addr == 0) {
        if (err) {
            *err = "guest function 0x004B6C30 is not resolvable (missing entry or ABI mismatch)";
        }
        return false;
    }
    return true;
}

}  // namespace

const char* audioModeName(AudioMode m) {
    switch (m) {
        case AudioMode::Off: return "off";
        case AudioMode::Sdl: return "sdl";
    }
    return "?";
}

AudioEngine::AudioEngine(ProcessState& process) : process_(&process) {}

AudioEngine::~AudioEngine() { end(); }

std::uint64_t AudioEngine::now100ns() const {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count();
    return nanos > 0 ? static_cast<std::uint64_t>(nanos) / 100u : 0u;
}

std::string AudioEngine::feederErrorText() const {
    std::lock_guard<std::mutex> lk(feeder_err_mutex_);
    return feeder_error_text_;
}

void AudioEngine::setFeederError(std::string text) {
    {
        std::lock_guard<std::mutex> lk(feeder_err_mutex_);
        feeder_error_text_ = std::move(text);
    }
    feeder_error_.store(true);
}

void AudioEngine::setFeederTemplate(const ThreadCtx& source) {
    main_teb_fs_base_ = source.fs_base;
    main_gs_base_ = source.gs_base;
    main_thread_id_ = source.thread_id != 0u ? source.thread_id : 1u;
    main_seh_chain_head_ = source.seh_chain_head;
}

bool AudioEngine::configure(AudioMode mode, const std::string& dump_path, bool sound,
                            std::string* err) {
    if (begun_) {
        if (err) *err = "音频已 begin，不能再改配置";
        return false;
    }
    configured_mode_ = mode;
    dump_path_ = dump_path;
    mute_ = !sound;
    dump_requested_ = !dump_path_.empty();
    device_free_ = (configured_mode_ == AudioMode::Off && dump_requested_);
    return true;
}

bool AudioEngine::begin(std::string* err) {
    if (begun_) return true;
    if (process_ == nullptr) {
        if (err) *err = "AudioEngine 没有 ProcessState";
        return false;
    }
    mode_ = configured_mode_;
    sdl_device_opened_ = false;
    device_free_ = (mode_ == AudioMode::Off && dump_requested_);
    if (mode_ == AudioMode::Off && !device_free_) {
        begun_ = true;
        return true;
    }
    if (feeder_.registered || !buffers_.empty()) {
        if (err) *err = "音频不支持同一 ProcessState 的第二次 run（guest DS 对象仍在）";
        return false;
    }
    buffers_.clear();
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        pending_.clear();
    }
    feeder_ = Feeder{};
    played_ = generated_ = pushed_ = queued_ = 0;
    stats_ = AudioStats{};
    in_fill_ = false;
    filling_obj_.store(0);
    origin_100ns_ = now100ns();
    if (!dump_path_.empty() && !openDump()) {
        audioLog("dump 打不开：%s（继续，只是没有 WAV）", dump_path_.c_str());
    }
    if (mode_ == AudioMode::Sdl) {
        if (!openSdl()) {
            mode_ = AudioMode::Off;
            if (dump_requested_) device_free_ = true;
            audioLog("SDL3 音频设备打不开（%s）⇒ 没有音频输出（不跑混音；档位按 off 记，摘要 "
                     "device=none）%s",
                     SDL_GetError(),
                     dump_requested_ ? "；--audio-dump 仍会写文件（设备无关路径）" : "");
        } else {
            sdl_device_opened_ = true;
        }
    }
    begun_ = true;
    if (enabled()) startMixThread();
    if (enabled()) {
        audioLog("mode=%s %u Hz / 16 bit / 2 ch（lead=%llu B）；游标=%s；feeder=host-thread；"
                 "muted=%d%s；PCM 由 guest 解码器产生，宿主只做混音与输出",
                 audioModeName(mode_), static_cast<unsigned>(kSampleRate),
                 static_cast<unsigned long long>(kThreadLeadBytes),
                 sdl_device_opened_ ? "SDL 设备已消费字节" : "墙钟", mute_ ? 1 : 0,
                 mute_ ? "（缺省；--sound 可听）" : "（--sound）");
    }
    return true;
}

bool AudioEngine::openSdl() {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        audioLog("SDL_InitSubSystem(AUDIO) 失败：%s", SDL_GetError());
        return false;
    }
    sdl_inited_ = true;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16LE;
    spec.channels = 2;
    spec.freq = static_cast<int>(kSampleRate);
    SDL_AudioStream* stream =
        SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (stream == nullptr) {
        audioLog("SDL_OpenAudioDeviceStream 失败：%s", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_inited_ = false;
        return false;
    }
    if (!SDL_ResumeAudioStreamDevice(stream)) {
        audioLog("SDL_ResumeAudioStreamDevice 失败：%s", SDL_GetError());
        SDL_DestroyAudioStream(stream);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_inited_ = false;
        return false;
    }
    stream_ = stream;
    sdl_ok_ = true;
    const char* name = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    audioLog("SDL 音频设备：%s", name ? name : "（默认设备，名字不可用）");
    {
        SDL_AudioSpec dev_spec{};
        int dev_frames = 0;
        if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &dev_spec, &dev_frames) &&
            dev_frames > 0) {
            dev_sample_frames_ = static_cast<std::uint32_t>(dev_frames);
            audioLog("SDL 设备缓冲：%d 帧（%.1f ms，%d Hz）；与预读 lead 是两笔账", dev_frames,
                     static_cast<double>(dev_frames) * 1000.0 / static_cast<double>(kSampleRate),
                     dev_spec.freq);
        } else {
            dev_sample_frames_ = 0;
        }
    }
    return true;
}

void AudioEngine::closeSdl() {
    if (stream_) {
        SDL_DestroyAudioStream(static_cast<SDL_AudioStream*>(stream_));
        stream_ = nullptr;
    }
    sdl_ok_ = false;
    if (sdl_inited_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        sdl_inited_ = false;
    }
}

bool AudioEngine::openDump() {
    dump_ = std::fopen(dump_path_.c_str(), "wb");
    if (!dump_) return false;
    std::uint8_t hdr[44] = {};
    std::memcpy(hdr + 0, "RIFF", 4);
    putLe32(hdr + 4, 36u);
    std::memcpy(hdr + 8, "WAVEfmt ", 8);
    putLe32(hdr + 16, 16u);
    putLe16(hdr + 20, 1u);
    putLe16(hdr + 22, 2u);
    putLe32(hdr + 24, kSampleRate);
    putLe32(hdr + 28, kBytesPerSec);
    putLe16(hdr + 32, static_cast<std::uint16_t>(kBlockAlign));
    putLe16(hdr + 34, 16u);
    std::memcpy(hdr + 36, "data", 4);
    putLe32(hdr + 40, 0u);
    dump_ok_ = std::fwrite(hdr, 1, sizeof(hdr), dump_) == sizeof(hdr);
    dump_bytes_ = 0;
    if (!dump_ok_) {
        std::fclose(dump_);
        dump_ = nullptr;
    }
    return dump_ok_;
}

void AudioEngine::closeDump() {
    if (!dump_) return;
    const std::uint64_t data = dump_bytes_;
    std::uint8_t patch[4];
    std::fseek(dump_, 4, SEEK_SET);
    putLe32(patch, static_cast<std::uint32_t>(36ull + data));
    std::fwrite(patch, 1, 4, dump_);
    std::fseek(dump_, 40, SEEK_SET);
    putLe32(patch, static_cast<std::uint32_t>(data));
    std::fwrite(patch, 1, 4, dump_);
    std::fclose(dump_);
    dump_ = nullptr;
    dump_ok_ = false;
}

void AudioEngine::writeDump(const std::uint8_t* pcm, std::size_t n) {
    if (!dump_ || !dump_ok_ || n == 0) return;
    if (std::fwrite(pcm, 1, n, dump_) != n) {
        audioLog("dump 写失败（已写 %llu B）⇒ 停止 dump",
                 static_cast<unsigned long long>(dump_bytes_));
        dump_ok_ = false;
        closeDump();
        return;
    }
    dump_bytes_ += n;
}

void AudioEngine::abortFill() {
    if (!in_fill_) return;
    MemoryArena& mem = process_->memory();
    audioLog("run 在音频 fill 中结束 ⇒ 回滚在飞计数 / CS");
    if (fill_inf_ea_ != 0u) {
        const auto cur = mem.rd32(fill_inf_ea_);
        if (cur.has_value() && *cur > 0u) (void)mem.wr32(fill_inf_ea_, *cur - 1u);
    }
    for (int i = 0; i < 8 && fill_cs_ea_ != 0u; ++i) {
        if (critical_sections::owner(mem, fill_cs_ea_) != fill_thread_id_) break;
        std::string leave_err;
        if (!critical_sections::leave_as(mem, fill_cs_ea_, fill_thread_id_, &leave_err)) {
            audioLog("abortFill：离开 CS 失败：%s", leave_err.c_str());
            break;
        }
    }
    in_fill_ = false;
    filling_obj_.store(0);
}

void AudioEngine::end() {
    if (!begun_ && !dump_ && !stream_ && !mix_thread_.joinable() &&
        !feeder_thread_.joinable() && feeder_teb_ == 0u && feeder_stack_base_ == 0u) {
        return;
    }
    stopMixThread();
    joinFeeder();
    abortFill();
    if (feeder_.registered && !feeder_.exited) {
        audioLog("运行结束：喂料泵仍在运行（fills=%llu）⇒ 直接关闭（不再写 guest）",
                 static_cast<unsigned long long>(stats_.fills));
    }
    closeSdl();
    closeDump();
    releaseFeederResources();
    if (enabled() && traceEnabled()) {
        audioLog("统计：played=%llu mixed=%llu pushed=%llu notify=%llu fills=%llu deferred=%llu "
                 "dropped=%llu underruns=%llu",
                 static_cast<unsigned long long>(stats_.played_bytes),
                 static_cast<unsigned long long>(stats_.mixed_bytes),
                 static_cast<unsigned long long>(stats_.pushed_bytes),
                 static_cast<unsigned long long>(stats_.notifications),
                 static_cast<unsigned long long>(stats_.fills),
                 static_cast<unsigned long long>(stats_.deferred),
                 static_cast<unsigned long long>(stats_.dropped),
                 static_cast<unsigned long long>(stats_.underruns));
        for (const auto& b : buffers_) {
            audioLog("buffer state=0x%08X obj=0x%08X bytes=%u %uch/%uHz/%ubit playing=%d notify=%u "
                     "start=%llu initial=%u vol=%d pan=%d",
                     b.state_ea, b.obj_ea, b.bytes, b.fmt.channels, b.fmt.sample_rate,
                     b.fmt.bits, b.playing ? 1 : 0, b.notify_count,
                     static_cast<unsigned long long>(b.start_mixed), b.initial_pos,
                     b.volume, b.pan);
        }
    }
    begun_ = false;
}

void AudioEngine::releaseFeederResources() {
    feeder_ctx_.reset();
    if (process_ != nullptr) {
        if (feeder_teb_ != 0u) {
            (void)process_->memory().virtual_free(feeder_teb_, 0u,
                                                  MemoryArena::FreeMode::Release);
            feeder_teb_ = 0u;
        }
        if (feeder_stack_base_ != 0u) {
            (void)process_->memory().virtual_free(feeder_stack_base_, 0u,
                                                  MemoryArena::FreeMode::Release);
            feeder_stack_base_ = 0u;
            feeder_stack_size_ = 0u;
        }
    }
}

AudioEngine::Buffer* AudioEngine::find(std::uint32_t state_ea) {
    for (auto& b : buffers_)
        if (b.state_ea == state_ea) return &b;
    return nullptr;
}

const AudioEngine::Buffer* AudioEngine::find(std::uint32_t state_ea) const {
    for (const auto& b : buffers_)
        if (b.state_ea == state_ea) return &b;
    return nullptr;
}

AudioEngine::Buffer* AudioEngine::findByObj(std::uint32_t obj_ea) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (obj_ea == 0) return nullptr;
    for (auto& b : buffers_)
        if (b.obj_ea == obj_ea) return &b;
    return nullptr;
}

bool AudioEngine::isFeederThread() const {
    const std::thread::id id = feeder_tid_.load();
    return id != std::thread::id{} && id == std::this_thread::get_id();
}

void AudioEngine::markRingFresh(Buffer& b) {
    for (std::uint32_t q = 0; q < 4u; ++q) {
        b.consumed[q] = b.witness[q];
        ++b.witness[q];
    }
    b.read_started = false;
}

std::uint32_t AudioEngine::quarterOfRingOffset(const Buffer& b, std::uint32_t ring_off) {
    for (std::uint32_t i = 0; i < 4u; ++i) {
        if (b.notify_off[i] > ring_off) return i;
    }
    return 0u;
}

void AudioEngine::noteFillWitness(std::uint32_t obj_ea, std::uint32_t quarter, bool read_ok,
                                  std::uint32_t pre, std::uint32_t post, bool guest_silence) {
    if (quarter >= 4u) return;
    if (read_ok && pre != post) {
        ++stats_.fill_witnessed;
        if (guest_silence) ++stats_.guest_silence_fills;
    }
    Buffer* b = findByObj(obj_ea);
    if (b == nullptr || b->notify_count != 4u) return;
    if (read_ok && pre == post) return;
    ++b->witness[quarter];
}

bool AudioEngine::waitFillDone(std::uint32_t obj_ea, std::uint32_t timeout_ms, bool* waited) {
    std::unique_lock<std::mutex> lk(pending_mutex_);
    if (waited) *waited = false;
    if (filling_obj_.load() != obj_ea) return true;
    if (waited) *waited = true;
    return pending_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                [this, obj_ea] { return filling_obj_.load() != obj_ea; });
}

bool AudioEngine::waitFill(std::uint32_t obj_ea, std::unique_lock<std::recursive_mutex>& lock) {
    lock.unlock();
    bool waited = false;
    const auto t0 = std::chrono::steady_clock::now();
    const bool done = waitFillDone(obj_ea, kFillWaitTimeoutMs, &waited);
    const auto t1 = std::chrono::steady_clock::now();
    lock.lock();
    if (waited) {
        ++stats_.fill_waits;
        const std::uint64_t wait_us = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
        stats_.fill_wait_us += wait_us;
        stats_.fill_wait_max_us = std::max(stats_.fill_wait_max_us, wait_us);
    }
    if (!done) {
        ++stats_.fill_wait_timeouts;
        audioLog("等“正在跑的 fill”超时 %u ms（obj=0x%08X）⇒ 照常返回",
                 static_cast<unsigned>(kFillWaitTimeoutMs), obj_ea);
    }
    return done;
}

void AudioEngine::addBuffer(std::uint32_t state_ea, std::uint32_t obj_ea, std::uint32_t data_ea,
                            std::uint32_t bytes, std::uint32_t flags, const AudioFormat& fmt) {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    if (!enabled() || state_ea == 0) return;
    Buffer* b = find(state_ea);
    if (b != nullptr && b->obj_ea != obj_ea) {
        const std::uint32_t old_obj = b->obj_ea;
        b->playing = false;
        b->looping = false;
        ++b->generation;
        dropPending(old_obj);
        if (!isFeederThread() && filling_obj_.load() == old_obj) {
            waitFill(old_obj, lock);
            b = find(state_ea);
        }
    }
    if (b == nullptr) {
        buffers_.push_back(Buffer{});
        b = &buffers_.back();
        b->state_ea = state_ea;
    }
    b->obj_ea = obj_ea;
    b->data_ea = data_ea;
    b->bytes = bytes;
    b->flags = flags;
    b->fmt = fmt;
    if (b->fmt.block_align == 0) b->fmt.block_align = (b->fmt.bits / 8u) * b->fmt.channels;
    if (b->fmt.block_align == 0) b->fmt.block_align = 4;
    if (b->fmt.avg_bytes == 0) b->fmt.avg_bytes = b->fmt.sample_rate * b->fmt.block_align;
    b->playing = false;
    b->looping = false;
    ++b->generation;
    dropPending(obj_ea);
    b->initial_pos = 0;
    b->start_mixed = generated_;
    b->notify_count = 0;
    b->volume = 0;
    b->pan = 0;
    markRingFresh(*b);
    stats_.max_buffers = std::max(stats_.max_buffers, static_cast<std::uint32_t>(buffers_.size()));
}

void AudioEngine::setFormat(std::uint32_t state_ea, const AudioFormat& fmt) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b) b->fmt = fmt;
}

void AudioEngine::removeBuffer(std::uint32_t state_ea) {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    for (auto it = buffers_.begin(); it != buffers_.end(); ++it) {
        if (it->state_ea != state_ea) continue;
        const std::uint32_t obj = it->obj_ea;
        buffers_.erase(it);
        dropPending(obj);
        if (!isFeederThread() && filling_obj_.load() == obj) waitFill(obj, lock);
        return;
    }
}

void AudioEngine::setNotify(std::uint32_t state_ea, std::uint32_t count,
                            const std::uint32_t* offsets) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b == nullptr) return;
    b->notify_count = std::min<std::uint32_t>(count, 4u);
    for (std::uint32_t i = 0; i < b->notify_count; ++i) b->notify_off[i] = offsets ? offsets[i] : 0u;
    for (std::uint32_t i = b->notify_count; i < 4u; ++i) b->notify_off[i] = 0u;
    markRingFresh(*b);
}

void AudioEngine::clearNotify(std::uint32_t state_ea) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b) b->notify_count = 0;
}

void AudioEngine::play(std::uint32_t state_ea, bool looping) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b == nullptr) return;
    if (b->playing) {
        b->looping = looping;
        ++stats_.play_on_playing;
        return;
    }
    b->playing = true;
    b->looping = looping;
    b->start_mixed = generated_;
    markRingFresh(*b);
    if (traceEnabled()) {
        audioLog("play state=0x%08X obj=0x%08X bytes=%u %uch/%uHz/%ubit loop=%d", state_ea,
                 b->obj_ea, b->bytes, b->fmt.channels, b->fmt.sample_rate, b->fmt.bits,
                 looping ? 1 : 0);
    }
    for (std::uint32_t i = 0; i < b->notify_count; ++i) {
        if (b->notify_off[i] == b->initial_pos) enqueue(b->obj_ea, i, b->generation);
    }
}

void AudioEngine::stop(std::uint32_t state_ea) {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b == nullptr) return;
    const std::uint32_t frozen = playedCursor(state_ea);
    b->playing = false;
    b->looping = false;
    ++b->generation;
    const std::uint32_t obj = b->obj_ea;
    dropPending(obj);
    if (!isFeederThread() && filling_obj_.load() == obj) {
        waitFill(obj, lock);
        b = find(state_ea);
        if (b == nullptr) return;
        if (b->obj_ea != obj) return;
    }
    b->initial_pos = b->bytes ? (frozen % b->bytes) : 0u;
    if (traceEnabled()) {
        audioLog("stop state=0x%08X obj=0x%08X cursor=%u gen=%llu feeder=%d bytes=%u", state_ea,
                 obj, b->initial_pos, static_cast<unsigned long long>(b->generation),
                 isFeederThread() ? 1 : 0, b->bytes);
    }
}

void AudioEngine::setPosition(std::uint32_t state_ea, std::uint32_t pos) {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b == nullptr) return;
    ++b->generation;
    const std::uint32_t obj = b->obj_ea;
    dropPending(obj);
    if (!isFeederThread() && filling_obj_.load() == obj) {
        waitFill(obj, lock);
        b = find(state_ea);
        if (b == nullptr) return;
        if (b->obj_ea != obj) return;
    }
    b->initial_pos = b->bytes ? (pos % b->bytes) : 0u;
    const std::uint32_t align = b->fmt.block_align ? b->fmt.block_align : 4u;
    b->initial_pos -= b->initial_pos % align;
    if (traceEnabled()) {
        audioLog("setpos state=0x%08X obj=0x%08X pos=%u initial=%u bytes=%u playing=%d", state_ea,
                 obj, pos, b->initial_pos, b->bytes, b->playing ? 1 : 0);
    }
    if (b->playing) {
        b->start_mixed = generated_;
        markRingFresh(*b);
        for (std::uint32_t i = 0; i < b->notify_count; ++i) {
            if (b->notify_off[i] == b->initial_pos) enqueue(b->obj_ea, i, b->generation);
        }
    }
}

void AudioEngine::setVolume(std::uint32_t state_ea, std::int32_t centibel) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b) b->volume = std::clamp<std::int32_t>(centibel, -10000, 0);
}

void AudioEngine::setPan(std::uint32_t state_ea, std::int32_t pan) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Buffer* b = find(state_ea);
    if (b) b->pan = std::clamp<std::int32_t>(pan, -10000, 10000);
}

std::uint32_t AudioEngine::cursorOf(const Buffer& b) const {
    if (b.bytes == 0) return 0;
    if (!b.playing) return b.initial_pos % b.bytes;
    const std::uint64_t start_frame = b.start_mixed / kBlockAlign;
    const std::uint64_t played_frame = played_ / kBlockAlign;
    if (played_frame <= start_frame) return b.initial_pos % b.bytes;
    const std::uint64_t src_elapsed = (played_frame - start_frame) * b.fmt.avg_bytes / kSampleRate;
    return static_cast<std::uint32_t>((b.initial_pos + src_elapsed) % b.bytes);
}

std::uint32_t AudioEngine::playedCursor(std::uint32_t state_ea) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const Buffer* b = find(state_ea);
    if (b == nullptr) return 0;
    return cursorOf(*b);
}

bool AudioEngine::findSlot(std::uint32_t obj_ea, std::uint32_t* slot,
                           std::uint32_t* stream) const {
    if (feeder_.sound == 0 || obj_ea == 0 || process_ == nullptr) return false;
    const MemoryArena& mem = process_->memory();
    for (std::uint32_t s = 0; s < kSlotCount; ++s) {
        const auto stream_ea = mem.rd32(feeder_.sound + kSoundSlots + 4u * s);
        if (!stream_ea.has_value() || *stream_ea == 0u) continue;
        const auto ds = mem.rd32(*stream_ea + kStreamDsBuffer);
        if (!ds.has_value() || *ds != obj_ea) continue;
        if (slot) *slot = s;
        if (stream) *stream = *stream_ea;
        return true;
    }
    return false;
}

void AudioEngine::enqueue(std::uint32_t obj_ea, std::uint32_t quarter,
                          std::uint64_t generation) {
    if (obj_ea == 0 || quarter > 3) return;
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        for (const auto& e : pending_) {
            if (e.obj == obj_ea && e.quarter == quarter && e.generation == generation) return;
        }
        if (pending_.size() >= 256) {
            pending_.pop_front();
            ++stats_.dropped;
        }
        pending_.push_back(AudioNotifyEvent{obj_ea, quarter, generation});
        ++stats_.notifications;
    }
    feeder_cv_.notify_one();
}

void AudioEngine::dropPending(std::uint32_t obj_ea) {
    if (obj_ea == 0) return;
    std::lock_guard<std::mutex> lk(pending_mutex_);
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [obj_ea](const AudioNotifyEvent& e) { return e.obj == obj_ea; }),
                   pending_.end());
}

void AudioEngine::fireCrossings(std::uint64_t old_played, std::uint64_t new_played) {
    if (new_played <= old_played) return;
    const std::uint64_t old_frame = old_played / kBlockAlign;
    const std::uint64_t new_frame = new_played / kBlockAlign;
    for (auto& b : buffers_) {
        if (!b.playing || b.bytes == 0 || b.notify_count == 0) continue;
        if (new_played <= b.start_mixed) continue;
        const std::uint64_t start_frame = b.start_mixed / kBlockAlign;
        const std::uint64_t rel_old = b.initial_pos +
                                      (old_frame > start_frame
                                           ? (old_frame - start_frame) * b.fmt.avg_bytes / kSampleRate
                                           : 0ull);
        const std::uint64_t rel_new = b.initial_pos +
                                      (new_frame > start_frame
                                           ? (new_frame - start_frame) * b.fmt.avg_bytes / kSampleRate
                                           : 0ull);
        if (rel_new <= rel_old) continue;
        std::vector<std::pair<std::uint64_t, std::uint32_t>> crosses;
        for (std::uint32_t i = 0; i < b.notify_count; ++i) {
            const std::uint64_t off = b.notify_off[i];
            if (off >= b.bytes) continue;
            const std::int64_t base = static_cast<std::int64_t>(rel_old) - static_cast<std::int64_t>(off);
            std::int64_t k = base >= 0 ? base / static_cast<std::int64_t>(b.bytes) + 1 : 0;
            if (k < 0) k = 0;
            std::uint64_t pos = off + static_cast<std::uint64_t>(k) * b.bytes;
            std::uint32_t guard = 0;
            bool truncated = false;
            while (pos <= rel_new) {
                if (guard++ >= 64u) {
                    truncated = true;
                    break;
                }
                crosses.emplace_back(pos, i);
                pos += b.bytes;
            }
            if (truncated) ++stats_.dropped;
        }
        std::sort(crosses.begin(), crosses.end(),
                  [](const std::pair<std::uint64_t, std::uint32_t>& a,
                     const std::pair<std::uint64_t, std::uint32_t>& c) {
                      return a.first != c.first ? a.first < c.first : a.second < c.second;
                  });
        for (const auto& c : crosses) enqueue(b.obj_ea, c.second, b.generation);
    }
}

void AudioEngine::pushHostPcm(const std::int16_t* interleaved, std::uint32_t frames) {
    if (interleaved == nullptr || frames == 0) return;
    if (host_pcm_.empty()) {
        host_start_frame_ = generated_ / kBlockAlign;
    }
    host_pcm_.insert(host_pcm_.end(), interleaved,
                     interleaved + static_cast<std::size_t>(frames) * 2u);
}

void AudioEngine::clearHostPcm() {
    host_pcm_.clear();
    host_start_frame_ = 0;
}

void AudioEngine::generateTo(std::uint64_t target) {
    if (target <= generated_) return;
    std::uint64_t n = target - generated_;
    n &= ~static_cast<std::uint64_t>(kBlockAlign - 1);
    if (n == 0) return;
    const std::uint64_t out_frames64 = n / kBlockAlign;
    if (out_frames64 > 0xFFFFFFFFull) {
        ++stats_.gen_overflow;
        if (!warned_gen_overflow_) {
            warned_gen_overflow_ = true;
            audioLog("generateTo 请求越界：%llu 输出帧 > 0xFFFFFFFF（本次丢弃 %llu B）；"
                     "之后同类只计 gen_overflow",
                     static_cast<unsigned long long>(out_frames64),
                     static_cast<unsigned long long>(n));
        }
        return;
    }
    const std::uint32_t out_frames = static_cast<std::uint32_t>(out_frames64);
    std::vector<std::int64_t> acc(static_cast<std::size_t>(out_frames) * 2u, 0);
    std::vector<std::uint8_t> stale_frame(out_frames, 0);
    const std::uint64_t out_start_frame = generated_ / kBlockAlign;
    MemoryArena& mem = process_->memory();
    const std::uint8_t* const mem_base = mem.base();

    for (auto& b : buffers_) {
        if (!b.playing || b.bytes < b.fmt.block_align || b.fmt.block_align == 0) continue;
        if (b.fmt.bits != 16 && b.fmt.bits != 8) continue;
        if (b.fmt.channels == 0 || b.fmt.sample_rate == 0) continue;
        if (generated_ < b.start_mixed) continue;
        const std::uint32_t bpf = b.fmt.block_align;
        const std::uint32_t sample_bytes = b.fmt.bits / 8u;
        if (bpf < sample_bytes * std::min<std::uint32_t>(b.fmt.channels, 2u)) continue;
        const std::uint32_t total_frames = b.bytes / bpf;
        if (total_frames == 0) continue;
        if (!mem.range_readable(b.data_ea, b.bytes)) continue;

        const std::uint64_t elapsed_out = out_start_frame - b.start_mixed / kBlockAlign;
        const std::uint64_t init_frame = b.initial_pos / bpf;
        const std::uint64_t num = elapsed_out * b.fmt.sample_rate;
        std::uint64_t pos_q16 = (init_frame << 16) + ((num << 16) / kSampleRate);
        const std::uint64_t step_q16 =
            (static_cast<std::uint64_t>(b.fmt.sample_rate) * 65536ull + kSampleRate / 2) /
            kSampleRate;

        const double amp = std::pow(10.0, static_cast<double>(b.volume) / 2000.0);
        const double pl = b.pan <= 0 ? 1.0 : (10000 - b.pan) / 10000.0;
        const double pr = b.pan >= 0 ? 1.0 : (10000 + b.pan) / 10000.0;
        const std::int32_t gl = gainQ16(amp * pl);
        const std::int32_t gr = gainQ16(amp * pr);

        auto readFrame = [&](std::uint32_t idx, std::int32_t* l, std::int32_t* r) {
            const std::uint8_t* p = mem_base + b.data_ea + idx * bpf;
            if (b.fmt.bits == 16) {
                *l = static_cast<std::int16_t>(p[0] | (p[1] << 8));
                if (b.fmt.channels >= 2) {
                    *r = static_cast<std::int16_t>(p[2] | (p[3] << 8));
                } else {
                    *r = *l;
                }
            } else {
                *l = (static_cast<std::int32_t>(p[0]) - 128) << 8;
                if (b.fmt.channels >= 2) {
                    *r = (static_cast<std::int32_t>(p[1]) - 128) << 8;
                } else {
                    *r = *l;
                }
            }
        };

        bool witness_supported = (b.notify_count == 4u);
        for (std::uint32_t i = 1; witness_supported && i < 4u; ++i) {
            if (b.notify_off[i] <= b.notify_off[i - 1]) witness_supported = false;
        }
        std::uint64_t pos = pos_q16;
        for (std::uint32_t o = 0; o < out_frames; ++o) {
            const std::uint32_t idx = static_cast<std::uint32_t>((pos >> 16) % total_frames);
            const std::uint32_t frac = static_cast<std::uint32_t>(pos & 0xFFFFu);
            const std::uint32_t idx2 = (idx + 1u) % total_frames;
            if (witness_supported) {
                const std::uint32_t quarter = quarterOfRingOffset(b, idx * bpf);
                if (!b.read_started || quarter != b.read_quarter) {
                    b.read_quarter = quarter;
                    b.read_started = true;
                    b.read_stale = (b.witness[quarter] == b.consumed[quarter]);
                    b.consumed[quarter] = b.witness[quarter];
                    if (b.read_stale) {
                        ++stats_.underrun_silence_events;
                        ++stats_.underruns;
                        if (!warned_underrun_) {
                            warned_underrun_ = true;
                            audioLog("underrun：obj=0x%08X quarter=%u 环未被重写（上一圈之后没有跑完的 fill）"
                                     "⇒ 交付静音；之后同类只计 underrun_silence_bytes/events",
                                     b.obj_ea, quarter);
                        }
                    }
                }
                if (b.read_stale) stale_frame[o] = 1;
            }
            if (!witness_supported || !b.read_stale) {
                std::int32_t l0 = 0, r0 = 0;
                readFrame(idx, &l0, &r0);
                std::int32_t l1 = l0, r1 = r0;
                if (frac != 0) {
                    const bool same_quarter =
                        !witness_supported ||
                        quarterOfRingOffset(b, idx2 * bpf) == b.read_quarter;
                    if (same_quarter) readFrame(idx2, &l1, &r1);
                }
                const std::int32_t l =
                    l0 + static_cast<std::int32_t>((static_cast<std::int64_t>(l1 - l0) * frac) >> 16);
                const std::int32_t r =
                    r0 + static_cast<std::int32_t>((static_cast<std::int64_t>(r1 - r0) * frac) >> 16);
                acc[static_cast<std::size_t>(o) * 2u + 0] += (static_cast<std::int64_t>(l) * gl) >> 16;
                acc[static_cast<std::size_t>(o) * 2u + 1] += (static_cast<std::int64_t>(r) * gr) >> 16;
            }
            pos += step_q16;
        }
    }
    {
        std::uint64_t stale_out_frames = 0;
        for (std::uint8_t s : stale_frame) stale_out_frames += s;
        if (stale_out_frames != 0) {
            stats_.underrun_silence_bytes += stale_out_frames * kBlockAlign;
        }
    }

    if (!host_pcm_.empty()) {
        for (std::uint32_t o = 0; o < out_frames; ++o) {
            const std::uint64_t f = out_start_frame + o;
            if (f < host_start_frame_) continue;
            const std::uint64_t idx = (f - host_start_frame_) * 2u;
            if (idx + 1u >= host_pcm_.size()) break;
            acc[static_cast<std::size_t>(o) * 2u + 0] += host_pcm_[idx + 0u];
            acc[static_cast<std::size_t>(o) * 2u + 1] += host_pcm_[idx + 1u];
        }
        if (out_start_frame + out_frames > host_start_frame_) {
            const std::uint64_t consumed_frames = out_start_frame + out_frames - host_start_frame_;
            const std::uint64_t consumed =
                std::min<std::uint64_t>(consumed_frames * 2u, static_cast<std::uint64_t>(host_pcm_.size()));
            host_pcm_.erase(host_pcm_.begin(), host_pcm_.begin() + static_cast<std::ptrdiff_t>(consumed));
            host_start_frame_ += consumed / 2u;
        }
    }

    std::vector<std::uint8_t> out(static_cast<std::size_t>(n), 0);
    for (std::uint32_t o = 0; o < out_frames; ++o) {
        std::int64_t l = acc[static_cast<std::size_t>(o) * 2u + 0];
        std::int64_t r = acc[static_cast<std::size_t>(o) * 2u + 1];
        if (l > 32767) l = 32767;
        if (l < -32768) l = -32768;
        if (r > 32767) r = 32767;
        if (r < -32768) r = -32768;
        const std::uint16_t ul = static_cast<std::uint16_t>(static_cast<std::int16_t>(l));
        const std::uint16_t ur = static_cast<std::uint16_t>(static_cast<std::int16_t>(r));
        const std::size_t off = static_cast<std::size_t>(o) * 4u;
        out[off + 0] = static_cast<std::uint8_t>(ul & 0xFF);
        out[off + 1] = static_cast<std::uint8_t>(ul >> 8);
        out[off + 2] = static_cast<std::uint8_t>(ur & 0xFF);
        out[off + 3] = static_cast<std::uint8_t>(ur >> 8);
    }
    // ★ 唯一最终交付点：静音门。
    if (mute_) {
        std::memset(out.data(), 0, out.size());
        stats_.muted_bytes += n;
    }
    generated_ += n;
    stats_.mixed_bytes += n;
    pushMixed(out.data(), static_cast<std::size_t>(n));
}

void AudioEngine::pushMixed(const std::uint8_t* pcm, std::size_t n) {
    if (n == 0) return;
    if (sdl_ok_ && stream_) {
        if (SDL_PutAudioStreamData(static_cast<SDL_AudioStream*>(stream_), pcm, static_cast<int>(n))) {
            pushed_ += n;
            stats_.pushed_bytes = pushed_;
        } else {
            if (!logged_sdl_fail_) {
                logged_sdl_fail_ = true;
                audioLog("SDL_PutAudioStreamData 失败：%s ⇒ 之后只写 dump", SDL_GetError());
            }
            sdl_ok_ = false;
        }
    }
    writeDump(pcm, n);
}

void AudioEngine::advanceDevice() {
    if (mode_ == AudioMode::Sdl && sdl_ok_ && stream_) {
        const int q = SDL_GetAudioStreamQueued(static_cast<SDL_AudioStream*>(stream_));
        if (q >= 0) {
            queued_ = static_cast<std::uint64_t>(q);
        } else if (!logged_sdl_fail_) {
            logged_sdl_fail_ = true;
            audioLog("SDL_GetAudioStreamQueued 失败：%s", SDL_GetError());
        }
        const std::uint64_t new_played = pushed_ >= queued_ ? pushed_ - queued_ : 0ull;
        if (new_played > played_) {
            fireCrossings(played_, new_played);
            played_ = new_played;
        }
    } else {
        const std::uint64_t now = now100ns();
        const std::uint64_t elapsed = now > origin_100ns_ ? now - origin_100ns_ : 0ull;
        const std::uint64_t new_played = elapsed * kBytesPerSec / kTicksPerSec;
        if (new_played > played_) {
            fireCrossings(played_, new_played);
            played_ = new_played;
        }
    }
    stats_.played_bytes = played_;
}

void AudioEngine::mixStep() {
    advanceDevice();
    if (mode_ == AudioMode::Sdl && sdl_ok_) {
        const std::uint64_t lead = kThreadLeadBytes;
        const std::uint64_t target = played_ + lead;
        if (target > generated_) generateTo(target);
        bool playing = false;
        for (const auto& b : buffers_)
            if (b.playing && b.bytes != 0) playing = true;
        if (queued_ == 0 && playing) {
            if (!underrun_active_) {
                ++stats_.underruns;
                underrun_active_ = true;
            }
        } else {
            underrun_active_ = false;
        }
    } else if (dump_ok_) {
        if (played_ > generated_) generateTo(played_);
    } else {
        generated_ = played_;
    }
}

void AudioEngine::mixLoop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mix_wait_mutex_);
            mix_cv_.wait_for(lk, std::chrono::milliseconds(5), [this] { return mix_stop_; });
            if (mix_stop_) break;
        }
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (!begun_) break;
        mixStep();
    }
}

void AudioEngine::startMixThread() {
    if (mix_thread_.joinable()) return;
    mix_stop_ = false;
    mix_thread_ = std::thread(&AudioEngine::mixLoop, this);
}

void AudioEngine::stopMixThread() {
    {
        std::lock_guard<std::mutex> lk(mix_wait_mutex_);
        mix_stop_ = true;
    }
    mix_cv_.notify_all();
    if (mix_thread_.joinable()) mix_thread_.join();
}

bool AudioEngine::shouldOwnThread(std::uint32_t start_ea) const {
    return enabled() && start_ea == kFeederStartEa && !feeder_.registered;
}

bool AudioEngine::registerFeeder(std::uint32_t start_ea, std::uint32_t param,
                                 std::uint32_t thread_id, std::uint32_t handle) {
    if (!enabled() || start_ea != kFeederStartEa || feeder_.registered) return false;
    if (process_ == nullptr) return false;
    MemoryArena& mem = process_->memory();
    if (param == 0 || !mem.range_readable(param, 4) ||
        !mem.range_readable(param + kSoundSlots, kSlotCount * 4u) ||
        !mem.range_readable(param + kSoundCsBase, kSlotCount * 24u) ||
        !mem.range_readable(param + kSoundInflight, kSlotCount * 4u)) {
        audioLog("音频喂料线程的 param=0x%08X 不是可读的 Sound 对象 ⇒ 不接管", param);
        return false;
    }
    feeder_.registered = true;
    feeder_.runnable = false;
    feeder_.exited = false;
    feeder_.start_ea = start_ea;
    feeder_.sound = param;
    feeder_.thread_id = thread_id;
    feeder_.handle = handle;
    const auto quit = mem.rd32(param + kSoundQuitEvent);
    feeder_.quit_event = quit.has_value() ? *quit : 0u;
    audioLog("登记喂料泵：Sound=0x%08X thread=0x%08X handle=0x%08X quitEvent=0x%08X；"
             "start routine 不执行（12 段 native + 0x4B6C30 由泵调）",
             param, thread_id, handle, feeder_.quit_event);
    return true;
}

void AudioEngine::resumeFeeder() {
    if (!feeder_.registered || feeder_.exited) return;
    feeder_.runnable = true;
    startFeederThread();
    if (!feeder_error_.load()) {
        audioLog("喂料泵已启动（host-thread）；等待设备游标越过通知点");
    }
}

bool AudioEngine::isFeederHandle(std::uint32_t handle) const {
    return feeder_.registered && handle != 0 && handle == feeder_.handle;
}

void AudioEngine::noteEventSet(std::uint32_t handle) {
    if (!feeder_.registered || handle == 0 || handle != feeder_.quit_event) return;
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        stop_requested_ = true;
    }
    feeder_cv_.notify_all();
    audioLog("SetEvent(quit=0x%08X) ⇒ feeder 线程退出", handle);
}

void AudioEngine::joinFeeder() {
    if (!feeder_.registered) return;
    if (process_ != nullptr) {
        // 主线程可能仍持有某个槽 CS；feeder 会阻塞在 Enter 上 ⇒ 先放开本线程的锁。
        critical_sections::release_all(process_->memory(), main_thread_id_);
    }
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        stop_requested_ = true;
    }
    feeder_cv_.notify_all();
    if (feeder_thread_.joinable()) {
        if (isFeederThread()) {
            // 不应从 feeder 自己 join 自己；让主线程负责收尾。
            return;
        }
        feeder_thread_.join();
    }
    feeder_.exited = true;
    feeder_.runnable = false;
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        pending_.clear();
    }
    audioLog("WaitForSingleObject(喂料线程) ⇒ feeder 线程已 join（fills=%llu）",
             static_cast<unsigned long long>(stats_.fills));
}

bool AudioEngine::setupFeederContext(std::string* err) {
    if (process_ == nullptr) {
        if (err) *err = "no ProcessState";
        return false;
    }
    std::string resolve_err;
    if (!resolveFeederEntry(*process_, &resolve_err)) {
        if (err) *err = resolve_err;
        return false;
    }
    MemoryArena& mem = process_->memory();
    const std::uint32_t stack_base = mem.virtual_alloc(
        0, kFeederStackBytes, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    if (stack_base == MemoryArena::kNoAddress) {
        if (err) *err = "feeder 栈 virtual_alloc 失败";
        return false;
    }
    const std::uint32_t teb = mem.virtual_alloc(
        0, kGuestPageSize, MemoryArena::AllocMode::ReserveCommit,
        MemoryProtection::ReadWrite);
    if (teb == MemoryArena::kNoAddress) {
        (void)mem.virtual_free(stack_base, 0u, MemoryArena::FreeMode::Release);
        if (err) *err = "feeder TEB virtual_alloc 失败";
        return false;
    }
    std::uint8_t* const base = mem.base();
    if (main_teb_fs_base_ != 0u && mem.range_readable(main_teb_fs_base_, kGuestPageSize)) {
        std::memcpy(base + teb, base + main_teb_fs_base_, kGuestPageSize);
    } else {
        std::memset(base + teb, 0, kGuestPageSize);
    }
    const std::uint32_t stack_top = stack_base + kFeederStackBytes;
    mem.fast_wr32(teb + 0x00u, 0xFFFFFFFFu);  // ExceptionList（自己的链）
    mem.fast_wr32(teb + 0x04u, stack_top);    // StackBase
    mem.fast_wr32(teb + 0x08u, stack_base);   // StackLimit
    mem.fast_wr32(teb + 0x18u, teb);          // Self
    mem.fast_wr32(teb + 0x24u, feeder_.thread_id);  // UniqueThread

    std::unique_ptr<ThreadCtx> ctx = process_->create_thread();
    if (!ctx) {
        (void)mem.virtual_free(teb, 0u, MemoryArena::FreeMode::Release);
        (void)mem.virtual_free(stack_base, 0u, MemoryArena::FreeMode::Release);
        if (err) *err = "ProcessState::create_thread 失败";
        return false;
    }
    ctx->thread_id = feeder_.thread_id;
    ctx->fs_base = teb;
    ctx->gs_base = main_gs_base_;
    ctx->last_error = 0;
    ctx->seh_chain_head = 0xFFFFFFFFu;
    ctx->ensure_frame_stack();
    feeder_ctx_ = std::move(ctx);
    feeder_teb_ = teb;
    feeder_stack_base_ = stack_base;
    feeder_stack_size_ = kFeederStackBytes;
    return true;
}

void AudioEngine::startFeederThread() {
    if (feeder_thread_.joinable()) return;
    if (feeder_ctx_) releaseFeederResources();
    std::string err;
    if (!setupFeederContext(&err)) {
        audioLog("feeder 真线程启动失败（%s）", err.c_str());
        setFeederError("音频 feeder 线程启动失败：" + err);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        stop_requested_ = false;
    }
    {
        std::lock_guard<std::mutex> lk(feeder_err_mutex_);
        feeder_error_text_.clear();
    }
    feeder_error_ = false;
    feeder_thread_ = std::thread(&AudioEngine::feederThreadMain, this);
}

void AudioEngine::feederThreadMain() {
    feeder_tid_.store(std::this_thread::get_id());
    if (feeder_ctx_) {
        ThreadActivation act(*feeder_ctx_);
        for (;;) {
            AudioNotifyEvent ev;
            {
                std::unique_lock<std::mutex> lk(pending_mutex_);
                feeder_cv_.wait(lk, [this] { return stop_requested_ || !pending_.empty(); });
                if (stop_requested_) break;
                ev = pending_.front();
                pending_.pop_front();
            }
            feederEvent(ev);
            if (feeder_error_.load()) break;
        }
    }
    feeder_tid_.store(std::thread::id{});
}

void AudioEngine::feederEvent(const AudioNotifyEvent& ev) {
    MemoryArena& mem = process_->memory();
    const auto t_enter = std::chrono::steady_clock::now();
    std::uint32_t slot = 0;
    std::uint32_t stream = 0;
    if (!findSlot(ev.obj, &slot, &stream)) {
        {
            std::lock_guard<std::recursive_mutex> lk(mutex_);
            ++stats_.slot_miss;
            if (!warned_slot_miss_) {
                warned_slot_miss_ = true;
                audioLog("feeder：通知的 obj=0x%08X 在 Sound+0x654 的 15 个槽里找不到"
                         "（[stream+0x40C] 不匹配）⇒ 丢掉该 fill；之后同类只计 stats.slot_miss",
                         ev.obj);
            }
        }
        return;
    }
    const std::uint32_t cs = feeder_.sound + kSoundCsBase + 24u * slot;
    {
        std::string enter_err;
        if (!critical_sections::enter_as(mem, cs, feeder_.thread_id, &enter_err)) {
            setFeederError("feeder 进入槽 CS 失败：" + enter_err);
            audioLog("%s", feederErrorText().c_str());
            return;
        }
    }
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        if (stop_requested_) {
            std::string leave_err;
            (void)critical_sections::leave_as(mem, cs, feeder_.thread_id, &leave_err);
            return;
        }
    }
    const auto slot_ptr = mem.rd32(feeder_.sound + kSoundSlots + 4u * slot);
    const auto stream_ds = mem.rd32(stream + kStreamDsBuffer);
    if (!slot_ptr.has_value() || *slot_ptr != stream || !stream_ds.has_value() ||
        *stream_ds != ev.obj) {
        {
            std::lock_guard<std::recursive_mutex> lk(mutex_);
            ++stats_.slot_reverify_fail;
        }
        std::string leave_err;
        (void)critical_sections::leave_as(mem, cs, feeder_.thread_id, &leave_err);
        return;
    }
    bool stale = false;
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        const Buffer* gb = findByObj(ev.obj);
        if (gb == nullptr || gb->generation != ev.generation) {
            ++stats_.stale;
            stale = true;
        } else {
            filling_obj_.store(ev.obj);
        }
    }
    if (stale) {
        std::string leave_err;
        (void)critical_sections::leave_as(mem, cs, feeder_.thread_id, &leave_err);
        return;
    }
    const std::uint32_t inf_ea = feeder_.sound + kSoundInflight + 4u * slot;
    {
        const auto inf = mem.rd32(inf_ea);
        if (inf.has_value()) (void)mem.wr32(inf_ea, *inf + 1u);
    }
    fill_cs_ea_ = cs;
    fill_inf_ea_ = inf_ea;
    fill_thread_id_ = feeder_.thread_id;
    fill_stream_ea_ = stream;
    in_fill_ = true;

    const auto witness_pre = mem.rd32(stream + kStreamWrittenLaps);
    const bool witness_pre_ok = witness_pre.has_value();
    const std::uint32_t witness_pre_value = witness_pre.value_or(0u);
    const auto fill_start = std::chrono::steady_clock::now();

    bool ok = false;
    std::string run_err;
    {
        std::string resolve_err;
        if (resolveFeederEntry(*process_, &resolve_err)) {
            (void)call_guest_callback<std::uint32_t(std::uint32_t, std::uint32_t)>(
                *feeder_ctx_, kSub4B6C30, stream, ev.quarter);
            ok = true;
        } else {
            run_err = resolve_err;
        }
    }
    const auto witness_post = mem.rd32(stream + kStreamWrittenLaps);
    const bool witness_post_ok = witness_post.has_value();
    const std::uint32_t witness_post_value = witness_post.value_or(0u);
    const auto done = mem.rd32(stream + kStreamDone);
    const bool guest_silence = done.has_value() && *done >= 2u;
    const auto t_guest_done = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        const Buffer* overlapped = findByObj(ev.obj);
        if (overlapped == nullptr || overlapped->generation != ev.generation) {
            ++stats_.fill_overlapped;
        }
    }
    {
        std::lock_guard<std::mutex> lk(pending_mutex_);
        filling_obj_.store(0);
    }
    pending_cv_.notify_all();
    const auto t_trace = std::chrono::steady_clock::now();
    const std::uint64_t fill_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t_trace - fill_start).count());
    if (traceEnabled()) {
        const double total_ms = static_cast<double>(fill_us) / 1000.0;
        const double wait_ms = std::chrono::duration<double, std::milli>(fill_start - t_enter).count();
        const double guest_ms = std::chrono::duration<double, std::milli>(t_guest_done - fill_start).count();
        char f2450[16];
        char f2458[16];
        char f2470[16];
        traceDword(mem, stream + 0x2450u, f2450, sizeof f2450);
        traceDword(mem, stream + 0x2458u, f2458, sizeof f2458);
        traceDword(mem, stream + 0x2470u, f2470, sizeof f2470);
        std::fprintf(stderr,
                     "[audio] feeder fill slot=%u quarter=%u obj=0x%08X 2450=%s 2458=%s 2470=%s "
                     "wait=%.2f guest=%.2f total=%.2f ms%s\n",
                     slot, ev.quarter, ev.obj, f2450, f2458, f2470, wait_ms, guest_ms, total_ms,
                     ok ? "" : " (FAILED)");
        std::fflush(stderr);
    }
    {
        const auto cur = mem.rd32(inf_ea);
        if (cur.has_value() && *cur > 0u) (void)mem.wr32(inf_ea, *cur - 1u);
    }
    std::string leave_err;
    if (!critical_sections::leave_as(mem, cs, feeder_.thread_id, &leave_err)) {
        in_fill_ = false;
        setFeederError("feeder 离开槽 CS 失败：" + leave_err);
        audioLog("%s", feederErrorText().c_str());
        return;
    }
    in_fill_ = false;
    if (!ok) {
        setFeederError("feeder guest 执行失败：" + run_err);
        audioLog("%s", feederErrorText().c_str());
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lk(mutex_);
        ++stats_.fills;
        stats_.fill_max_us = std::max(stats_.fill_max_us, fill_us);
        if (fill_us > 1000000ull) ++stats_.fill_slow;
        const auto sb = mem.rd32(stream + kStreamBytes);
        if (sb.has_value()) stats_.fill_bytes += *sb / 4u;
        noteFillWitness(ev.obj, ev.quarter, witness_pre_ok && witness_post_ok,
                        witness_pre_value, witness_post_value, guest_silence);
    }
}

AudioEngine::Snapshot AudioEngine::snapshot() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    Snapshot s;
    s.mode = audioModeName(mode_);
    s.device = sdl_device_opened_ ? "ok" : "none";
    s.muted = mute_ || !(sdl_device_opened_ || dump_requested_);
    s.fill_max_ms = static_cast<double>(stats_.fill_max_us) / 1000.0;
    s.fills = stats_.fills;
    s.fill_bytes = stats_.fill_bytes;
    s.pushed_bytes = stats_.pushed_bytes;
    s.muted_bytes = stats_.muted_bytes;
    s.underruns = stats_.underruns;
    s.fill_slow = stats_.fill_slow;
    s.fill_wait_timeouts = stats_.fill_wait_timeouts;
    s.slot_reverify_fail = stats_.slot_reverify_fail;
    s.underrun_silence_events = stats_.underrun_silence_events;
    s.fill_overlapped = stats_.fill_overlapped;
    s.fill_witnessed = stats_.fill_witnessed;
    return s;
}

void AudioEngine::dumpSummary(std::FILE* out) const {
    if (!out) return;
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const char* device = sdl_device_opened_ ? "ok" : "none";
    const bool muted = mute_ || !(sdl_device_opened_ || dump_requested_);
    std::fprintf(out,
                 "audio     : mode=%s device=%s muted=%d muted_bytes=%llu fills=%llu fill_bytes=%llu "
                 "mixed=%llu played=%llu notify=%llu deferred=%llu dropped=%llu underruns=%llu "
                 "stale=%llu slot_miss=%llu play_on_playing=%llu fill_waits=%llu "
                 "fill_wait_timeouts=%llu fill_overlapped=%llu"
                 " slot_reverify_fail=%llu fill_max_ms=%.2f fill_slow=%llu"
                 " fill_wait_ms=%.2f fill_wait_max_ms=%.2f"
                 " underrun_silence_bytes=%llu underrun_silence_events=%llu fill_witnessed=%llu"
                 " guest_silence_fills=%llu gen_overflow=%llu%s\n",
                 audioModeName(mode_), device, muted ? 1 : 0,
                 static_cast<unsigned long long>(stats_.muted_bytes),
                 static_cast<unsigned long long>(stats_.fills),
                 static_cast<unsigned long long>(stats_.fill_bytes),
                 static_cast<unsigned long long>(stats_.mixed_bytes),
                 static_cast<unsigned long long>(stats_.played_bytes),
                 static_cast<unsigned long long>(stats_.notifications),
                 static_cast<unsigned long long>(stats_.deferred),
                 static_cast<unsigned long long>(stats_.dropped),
                 static_cast<unsigned long long>(stats_.underruns),
                 static_cast<unsigned long long>(stats_.stale),
                 static_cast<unsigned long long>(stats_.slot_miss),
                 static_cast<unsigned long long>(stats_.play_on_playing),
                 static_cast<unsigned long long>(stats_.fill_waits),
                 static_cast<unsigned long long>(stats_.fill_wait_timeouts),
                 static_cast<unsigned long long>(stats_.fill_overlapped),
                 static_cast<unsigned long long>(stats_.slot_reverify_fail),
                 static_cast<double>(stats_.fill_max_us) / 1000.0,
                 static_cast<unsigned long long>(stats_.fill_slow),
                 static_cast<double>(stats_.fill_wait_us) / 1000.0,
                 static_cast<double>(stats_.fill_wait_max_us) / 1000.0,
                 static_cast<unsigned long long>(stats_.underrun_silence_bytes),
                 static_cast<unsigned long long>(stats_.underrun_silence_events),
                 static_cast<unsigned long long>(stats_.fill_witnessed),
                 static_cast<unsigned long long>(stats_.guest_silence_fills),
                 static_cast<unsigned long long>(stats_.gen_overflow),
                 dump_path_.empty() ? "" : (" dump=" + dump_path_).c_str());
}

}  // namespace age::runtime
