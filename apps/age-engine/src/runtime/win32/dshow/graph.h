#pragma once

// age-engine host-side DirectShow FilterGraph implementation.
// Ported from apps/emulator-lift/src/win32-obj/dshow/graph.{h,cpp}.
//
// Unlike emulator-lift's continuation state machine, age-engine executes guest
// vtable slots synchronously via call_guest_callback<Fn>.

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "runtime/win32/dshow/dshow.h"

namespace age::runtime {
struct ThreadCtx;
}

namespace age::runtime::win32::dshow {

class AudioRenderer;
class HostObjects;

using Now100ns = std::function<std::int64_t()>;

// IAsyncReader vtable offsets (CAsyncOutputPin @ .data:0x51D95C).
inline constexpr std::uint32_t kAsyncVtblSyncRead = 0x1Cu;
inline constexpr std::uint32_t kAsyncVtblLength = 0x20u;

struct Stats {
    std::uint32_t connect_hr = 0;
    std::uint32_t pin_count = 0;
    std::uint64_t samples_delivered = 0;
    std::uint64_t frames_decoded = 0;
    std::uint64_t receive_calls = 0;
    std::uint64_t dropped_busy = 0;
    std::int64_t last_pts_100ns = 0;
    bool completed = false;
    std::uint32_t notify_allocator_hr = kEFail;
    std::uint32_t allocator_ea = 0;
    std::uint32_t sample_ea = 0;
    std::uint32_t input_pin_ea = 0;
    std::uint32_t mem_input_ea = 0;
    std::uint32_t media_type_ea = 0;

    std::uint32_t source_qi_hr = kEFail;
    std::uint32_t source_pin = 0;
    std::uint32_t source_length_hr = kEFail;
    std::int64_t source_total = 0;
    std::int64_t source_available = 0;
    std::uint64_t source_bytes_read = 0;
    std::uint32_t source_first4 = 0;
    std::uint32_t source_chunks = 0;
    std::uint32_t source_iasync_ea = 0;
    std::uint32_t source_vtable_ea = 0;
    std::uint32_t source_read_buf_bytes = 0;
    bool decoder_opened = false;
    std::uint32_t decoder_width = 0;
    std::uint32_t decoder_height = 0;
};

class Graph {
public:
    Graph(ThreadCtx& thread, Now100ns now = {}, FrameFeed* feed = nullptr);
    ~Graph();
    Graph(const Graph&) = delete;
    Graph& operator=(const Graph&) = delete;

    void setGraphUnknown(std::uint32_t ea) { graph_unknown_ = ea; }
    bool hasFilters() const { return renderer_ != 0u || source_ != 0u; }

    bool addFilter(std::uint32_t filter_obj, std::uint32_t name_ea,
                   std::string* err);
    bool render(std::uint32_t source_pin, std::string* err);

    void run();
    void pause();
    void stop();
    int state() const { return state_; }

    double currentPosition();
    double stopPosition() const { return duration_sec_; }
    double duration() const { return duration_sec_; }
    double prerollTime() const { return 0.0; }

    void setVolumeDb(double db);
    int volumeDb100() const { return volume_db100_; }

    const Stats& stats() const { return stats_; }
    bool opened() const { return opened_; }
    bool wired() const { return wired_; }

private:
    struct Filter {
        std::uint32_t ea = 0;
        std::string name;
    };

    bool ensureObjects(std::string* err);
    bool readSource(std::uint32_t source_pin, std::string* err);
    bool prepareWiring(std::string* err);
    bool wireRenderer(std::string* err);
    void pump();
    void pumpAudio(std::int64_t now_100ns);
    bool copyFrame(const std::uint8_t* rgb, std::uint32_t src_stride,
                   std::int64_t pts);
    void complete();
    void endRunState();
    void endPauseState();
    void endStopState();
    void releaseAll();
    bool guardRendererPin(const char* api);
    std::string readName(std::uint32_t name_ea) const;

    ThreadCtx& thread_;
    Now100ns now_;
    FrameFeed* feed_ = nullptr;
    bool feed_injected_ = false;
    std::unique_ptr<FrameFeed> owned_feed_;

    std::vector<Filter> filters_;
    std::uint32_t renderer_ = 0;
    std::uint32_t source_ = 0;
    std::uint32_t graph_unknown_ = 0;
    std::string render_bail_;

    std::uint32_t source_pin_ = 0;
    std::uint32_t input_pin_ = 0;
    std::uint32_t mem_input_ = 0;

    Stats stats_;
    int state_ = 0;  // 0=Stopped, 1=Paused, 2=Running
    bool opened_ = false;
    bool wired_ = false;
    bool completed_ = false;
    double volume_db_ = 0.0;
    int volume_db100_ = 0;

    std::int64_t duration_100ns_ = 0;
    double duration_sec_ = 0.0;
    std::int64_t start_100ns_ = 0;
    std::int64_t last_pump_100ns_ = 0;
    std::int64_t last_pts_100ns_ = 0;
    bool has_pts_ = false;
    std::int64_t frozen_100ns_ = 0;

    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t stride_ = 0;

    std::uint32_t scratch_ = 0;
    std::uint32_t iid_mem_input_ = 0;
    std::uint32_t iid_async_reader_ = 0;
    std::uint32_t media_type_ = 0;
    std::uint32_t video_info_ = 0;

    std::unique_ptr<AudioRenderer> audio_;
    std::unique_ptr<HostObjects> objs_;
};

}  // namespace age::runtime::win32::dshow
