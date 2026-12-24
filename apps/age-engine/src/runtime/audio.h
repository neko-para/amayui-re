// age-engine · 音频设备模型 + **feeder 线程**（照搬 emulator-lift 的 host/audio）
//
// ★ 口径（与 emulator-lift `docs/03-emulator/audio.md` 同源；判据只有一份 =
//   `runtime/audio_policy.h`）：
//   - 引擎的音频喂料线程 `sub_4B5AA0` **不执行它的线程体**：`CreateThread(0x4B5AA0)` 只登记身份，
//     `ResumeThread` 启动**真宿主 feeder 线程**；线程体里的 12 段 native + 1 段 guest
//     （`0x4B5B03 call sub_4B6C30`）由 feeder 在自己的 guest 上下文里、经
//     `call_guest_callback<U32(U32,U32)>(ctx, 0x004B6C30, stream, quarter)` 执行。
//   - feeder 有自己的 guest 栈 / TEB（独立一页，从主线程 TEB 拷贝后改写 SEH 链头 / 栈界 /
//     Self / UniqueThread）；⛔ 不与主线程共用 TEB（lift BUG-22）。
//   - `--audio` 只决定输出位置（sdl 设备 / 无输出 / `--audio-dump` 的 WAV）。
//   - 设备模型（游标 / 4 个位置通知 / 状态机 / 混音）在宿主；PCM 仍由 guest 解码器产生。
//   - 时钟：唯一档 = 墙钟（`std::chrono::steady_clock`）。设备游标由宿主设备"已消费字节"驱动
//     （`pushed - queued`）；没有真设备时（dump）由 `now100ns() - origin_100ns_` 驱动。
//   - 数据通路：mixer 线程混音（读 guest 环）→ `SDL_PutAudioStreamData`。SDL 的内部线程只碰
//     自己的队列，**从不读 guest 内存** ⇒ 不需要内存序模拟。
//
// ★ 头里不出现 SDL 类型（`void* stream_` 同 lift），也不出现 ThreadCtx 的完整定义。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_policy.h"

namespace age::runtime {

class ProcessState;
struct ThreadCtx;

// 一条位置通知（顺序 = 设备游标越过通知点的顺序）。
struct AudioNotifyEvent {
    std::uint32_t obj = 0;      // IDirectSoundBuffer8 的 guest EA
    std::uint32_t quarter = 0;  // 0..3（引擎 0x4B5AFF 的 `esi & 3`）
    // 产生这条通知时该 Buffer 的 generation。Stop / SetCurrentPosition 会 `++generation`
    // 让**已经排队**与**已 pop、还没跑**的条目一起失效。
    std::uint64_t generation = 0;
};

// 每条 DS 缓冲自己的 WAVEFORMATEX（引擎会建 44.1k mono / 48k stereo 等）。
// 宿主输出固定 48k / 16 bit / 2 ch；这里按采样率 / 声道做逐缓冲转换。
struct AudioFormat {
    std::uint32_t sample_rate = 48000;
    std::uint32_t channels = 2;
    std::uint32_t bits = 16;
    std::uint32_t block_align = 4;
    std::uint32_t avg_bytes = 192000;
};

struct AudioStats {
    std::uint64_t played_bytes = 0;
    std::uint64_t mixed_bytes = 0;
    // 交付点被静音门覆盖掉的字节数（缺省 == mixed_bytes；`--sound` 时 0）。
    std::uint64_t muted_bytes = 0;
    std::uint64_t pushed_bytes = 0;
    std::uint64_t notifications = 0;
    std::uint64_t fills = 0;
    std::uint64_t fill_bytes = 0;
    std::uint64_t deferred = 0;
    std::uint64_t dropped = 0;
    std::uint64_t underruns = 0;
    std::uint64_t underrun_silence_bytes = 0;
    std::uint64_t underrun_silence_events = 0;
    std::uint64_t fill_witnessed = 0;
    std::uint64_t guest_silence_fills = 0;
    std::uint64_t stale = 0;
    std::uint64_t slot_miss = 0;
    std::uint64_t play_on_playing = 0;
    std::uint64_t fill_waits = 0;
    std::uint64_t fill_wait_timeouts = 0;
    std::uint64_t fill_overlapped = 0;
    std::uint64_t slot_reverify_fail = 0;
    std::uint64_t fill_max_us = 0;
    std::uint64_t fill_slow = 0;
    std::uint64_t fill_wait_us = 0;
    std::uint64_t fill_wait_max_us = 0;
    std::uint64_t gen_overflow = 0;
    std::uint32_t max_buffers = 0;
};

class AudioEngine {
public:
    explicit AudioEngine(ProcessState& process);
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // 由 CLI 在 run 前调用；可在 begin 前反复调用（begin 之后改无效）。
    bool configure(AudioMode mode, const std::string& dump_path, bool sound, std::string* err);
    bool begin(std::string* err);
    void end();
    void shutdown() { end(); }

    bool enabled() const { return mode_ != AudioMode::Off || device_free_; }
    bool audioRequested() const {
        return configured_mode_ != AudioMode::Off || dump_requested_ || device_free_;
    }
    bool deviceFreeMix() const { return device_free_; }
    AudioMode mode() const { return mode_; }
    AudioMode configuredMode() const { return configured_mode_; }
    bool muted() const { return mute_; }
    const AudioStats& stats() const { return stats_; }
    const std::string& lastError() const { return last_error_; }
    bool feederFailed() const { return feeder_error_.load(); }
    std::string feederErrorText() const;

    // ---- 设备 / 缓冲（由 dsound shim 调）----
    void addBuffer(std::uint32_t state_ea, std::uint32_t obj_ea, std::uint32_t data_ea,
                   std::uint32_t bytes, std::uint32_t flags, const AudioFormat& fmt);
    void removeBuffer(std::uint32_t state_ea);
    void setFormat(std::uint32_t state_ea, const AudioFormat& fmt);
    void setNotify(std::uint32_t state_ea, std::uint32_t count, const std::uint32_t* offsets);
    void clearNotify(std::uint32_t state_ea);
    void play(std::uint32_t state_ea, bool looping);
    void stop(std::uint32_t state_ea);
    void setPosition(std::uint32_t state_ea, std::uint32_t pos);
    void setVolume(std::uint32_t state_ea, std::int32_t centibel);
    void setPan(std::uint32_t state_ea, std::int32_t pan);
    std::uint32_t playedCursor(std::uint32_t state_ea) const;

    // ---- 影片音频（宿主 PCM 源；留给未来 DShow AudioRenderer）----
    void pushHostPcm(const std::int16_t* interleaved, std::uint32_t frames);
    void clearHostPcm();
    bool hostPcmActive() const { return !host_pcm_.empty(); }

    // ---- 喂料线程控制（由 kernel32_sync 调）----
    bool shouldOwnThread(std::uint32_t start_ea) const;
    // 在主线程的 CreateThread 上记下 TEB 模板（fs/gs/thread id）。
    void setFeederTemplate(const ThreadCtx& source);
    bool registerFeeder(std::uint32_t start_ea, std::uint32_t param, std::uint32_t thread_id,
                        std::uint32_t handle);
    void resumeFeeder();
    bool isFeederHandle(std::uint32_t handle) const;
    void noteEventSet(std::uint32_t handle);
    void joinFeeder();
    bool feederRegistered() const { return feeder_.registered; }
    bool feederExited() const { return feeder_.exited; }
    bool inFeederFill() const { return in_fill_; }
    void abortFill();

    void dumpSummary(std::FILE* out) const;

    struct Snapshot {
        const char* mode = "off";
        const char* device = "none";
        bool muted = false;
        double fill_max_ms = 0.0;
        std::uint64_t fills = 0;
        std::uint64_t fill_bytes = 0;
        std::uint64_t pushed_bytes = 0;
        std::uint64_t muted_bytes = 0;
        std::uint64_t underruns = 0;
        std::uint64_t fill_slow = 0;
        std::uint64_t fill_wait_timeouts = 0;
        std::uint64_t slot_reverify_fail = 0;
        std::uint64_t underrun_silence_events = 0;
        std::uint64_t fill_overlapped = 0;
        std::uint64_t fill_witnessed = 0;
    };
    Snapshot snapshot() const;

private:
    struct Buffer {
        std::uint32_t state_ea = 0;
        std::uint32_t obj_ea = 0;
        std::uint32_t data_ea = 0;
        std::uint32_t bytes = 0;
        std::uint32_t flags = 0;
        AudioFormat fmt;
        bool playing = false;
        bool looping = false;
        std::uint64_t generation = 0;
        std::uint32_t initial_pos = 0;
        std::uint64_t start_mixed = 0;
        std::uint32_t notify_count = 0;
        std::uint32_t notify_off[4] = {};
        std::uint64_t witness[4] = {};
        std::uint64_t consumed[4] = {};
        std::uint32_t read_quarter = 0;
        bool read_started = false;
        bool read_stale = false;
        std::int32_t volume = 0;
        std::int32_t pan = 0;
    };

    struct Feeder {
        bool registered = false;
        bool runnable = false;
        bool exited = false;
        std::uint32_t start_ea = 0;
        std::uint32_t sound = 0;
        std::uint32_t thread_id = 0;
        std::uint32_t handle = 0;
        std::uint32_t quit_event = 0;  // [Sound+0x514]
    };

    Buffer* find(std::uint32_t state_ea);
    const Buffer* find(std::uint32_t state_ea) const;
    void markRingFresh(Buffer& b);
    static std::uint32_t quarterOfRingOffset(const Buffer& b, std::uint32_t ring_off);
    void noteFillWitness(std::uint32_t obj_ea, std::uint32_t quarter, bool read_ok,
                         std::uint32_t pre, std::uint32_t post, bool guest_silence);
    Buffer* findByObj(std::uint32_t obj_ea);
    bool findSlot(std::uint32_t obj_ea, std::uint32_t* slot, std::uint32_t* stream) const;
    std::uint32_t cursorOf(const Buffer& b) const;
    bool isFeederThread() const;
    bool waitFillDone(std::uint32_t obj_ea, std::uint32_t timeout_ms, bool* waited);
    bool waitFill(std::uint32_t obj_ea, std::unique_lock<std::recursive_mutex>& lock);

    void fireCrossings(std::uint64_t old_played, std::uint64_t new_played);
    void enqueue(std::uint32_t obj_ea, std::uint32_t quarter, std::uint64_t generation);
    void dropPending(std::uint32_t obj_ea);
    void generateTo(std::uint64_t target);
    void pushMixed(const std::uint8_t* pcm, std::size_t n);
    void advanceDevice();
    bool openSdl();
    void closeSdl();
    bool openDump();
    void closeDump();
    void writeDump(const std::uint8_t* pcm, std::size_t n);
    void setFeederError(std::string text);

    std::uint64_t now100ns() const;

    ProcessState* process_ = nullptr;

    AudioMode mode_ = AudioMode::Off;
    AudioMode configured_mode_ = AudioMode::Off;
    std::string dump_path_;
    std::string last_error_;
    bool begun_ = false;
    bool sdl_ok_ = false;
    bool sdl_device_opened_ = false;
    bool dump_requested_ = false;
    bool device_free_ = false;
    bool mute_ = true;
    bool dump_ok_ = false;
    bool logged_sdl_fail_ = false;
    bool warned_slot_miss_ = false;
    bool warned_underrun_ = false;
    bool underrun_active_ = false;
    bool warned_gen_overflow_ = false;

    std::vector<Buffer> buffers_;
    std::deque<AudioNotifyEvent> pending_;
    Feeder feeder_;

    std::uint64_t played_ = 0;
    std::uint64_t origin_100ns_ = 0;
    std::vector<std::int16_t> host_pcm_;
    std::uint64_t host_start_frame_ = 0;
    std::uint64_t generated_ = 0;
    std::uint64_t pushed_ = 0;
    std::uint64_t queued_ = 0;

    // SDL
    void* stream_ = nullptr;  // SDL_AudioStream*
    bool sdl_inited_ = false;

    // dump（44 字节 RIFF 头；结束时回填大小）
    std::FILE* dump_ = nullptr;
    std::uint64_t dump_bytes_ = 0;

    // feeder
    bool in_fill_ = false;
    std::uint32_t fill_cs_ea_ = 0;
    std::uint32_t fill_inf_ea_ = 0;
    std::uint32_t fill_thread_id_ = 0;
    std::uint32_t fill_stream_ea_ = 0;

    AudioStats stats_;
    std::thread feeder_thread_;
    std::condition_variable feeder_cv_;
    std::mutex pending_mutex_;
    std::atomic<std::uint32_t> filling_obj_{0};
    std::condition_variable pending_cv_;
    std::atomic<std::thread::id> feeder_tid_{};
    bool stop_requested_ = false;
    std::atomic<bool> feeder_error_{false};
    std::string feeder_error_text_;
    mutable std::mutex feeder_err_mutex_;

    // 主线程 TEB 模板（CreateThread 时记录）
    std::uint32_t main_teb_fs_base_ = 0;
    std::uint32_t main_gs_base_ = 0;
    std::uint32_t main_thread_id_ = 1;
    std::uint32_t main_seh_chain_head_ = 0xFFFFFFFFu;

    // feeder 独立上下文 / 独立 guest 栈 / 独立 TEB
    std::unique_ptr<ThreadCtx> feeder_ctx_;
    std::uint32_t feeder_teb_ = 0;
    std::uint32_t feeder_stack_base_ = 0;
    std::uint32_t feeder_stack_size_ = 0;

    // 独立 mixer 线程
    std::thread mix_thread_;
    std::mutex mix_wait_mutex_;
    std::condition_variable mix_cv_;
    bool mix_stop_ = false;
    // SDL 设备缓冲的帧数（只读诊断）
    std::uint32_t dev_sample_frames_ = 0;

    void startFeederThread();
    void feederThreadMain();
    void feederEvent(const AudioNotifyEvent& ev);
    bool setupFeederContext(std::string* err);
    void releaseFeederResources();
    void mixStep();
    void mixLoop();
    void startMixThread();
    void stopMixThread();

    mutable std::recursive_mutex mutex_;
};

}  // namespace age::runtime
