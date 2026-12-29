// age-engine host-side DirectShow FilterGraph implementation.
// Ported from apps/emulator-lift/src/win32-obj/dshow/graph.cpp.

#include "runtime/win32/dshow/graph.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

#include "runtime/audio.h"
#include "runtime/guest_call.h"
#include "runtime/guest_heap.h"
#include "runtime/memory_arena.h"
#include "runtime/os_state.h"
#include "runtime/win32/dshow/audio_render.h"
#include "runtime/win32/dshow/decoder_feed.h"
#include "runtime/win32/dshow/objects.h"

namespace age::runtime::win32::dshow {
namespace {

// Engine COM vtable offsets (from AGE.EXE .lst; see emulator-lift graph.cpp).
constexpr std::uint32_t kUnknownAddRef = 0x04u;
constexpr std::uint32_t kUnknownRelease = 0x08u;

constexpr std::uint32_t kFilterStop = 0x10u;
constexpr std::uint32_t kFilterPause = 0x14u;
constexpr std::uint32_t kFilterRun = 0x18u;
constexpr std::uint32_t kFilterSetSyncSource = 0x20u;
constexpr std::uint32_t kFilterEnumPins = 0x28u;
constexpr std::uint32_t kFilterJoinFilterGraph = 0x34u;
constexpr std::uint32_t kFilterGraphField = 0x34u;
constexpr std::uint32_t kRendererInputPinField = 0x6Cu;

constexpr std::uint32_t kPinQueryInterface = 0x00u;
constexpr std::uint32_t kPinRelease = 0x08u;
constexpr std::uint32_t kPinReceiveConnection = 0x10u;
constexpr std::uint32_t kPinQueryDirection = 0x24u;

constexpr std::uint32_t kEnumRelease = 0x08u;
constexpr std::uint32_t kEnumNext = 0x0Cu;

constexpr std::uint32_t kMemInputNotifyAllocator = 0x10u;
constexpr std::uint32_t kMemInputReceive = 0x18u;
constexpr std::uint32_t kMemInputFromPinDelta = 0x98u - 0x0Cu;

constexpr std::uint32_t kSourceChunks[] = {8u << 20, 1u << 20, 64u << 10};
constexpr std::int64_t kSourceUnknownCap = 512ll << 20;

enum : std::uint32_t {
    kScratchEnumPins = 0u,
    kScratchPin = 4u,
    kScratchFetched = 8u,
    kScratchDirection = 12u,
    kScratchQiOut = 16u,
};
constexpr std::uint32_t kScratchBytes = 32u;

constexpr std::int64_t kDefaultAvgTimePerFrame100ns = 10000000 / 30;
constexpr double kTicksPerSecond = 1e7;
constexpr int kMaxSamplesPerPump = 2;

using Fn1 = std::uint32_t(std::uint32_t);
using Fn2 = std::uint32_t(std::uint32_t, std::uint32_t);
using Fn3 = std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t);
using Fn4 = std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t);
using Fn5 = std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t, std::uint32_t);

std::int64_t defaultNow100ns() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<
               std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>>(now)
        .count();
}

void writeGuidAt(MemoryArena& mem, std::uint32_t ea, const Guid& g) {
    (void)mem.wr32(ea, g.data1);
    (void)mem.wr16(ea + 4u, g.data2);
    (void)mem.wr16(ea + 6u, g.data3);
    for (std::uint32_t i = 0; i < 8u; ++i) {
        (void)mem.wr8(ea + 8u + i, g.data4[i]);
    }
}

bool equalsIgnoreCase(const std::string& a, const char* b) {
    const std::size_t n = std::strlen(b);
    if (a.size() != n) return false;
    for (std::size_t i = 0; i < n; ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

std::uint32_t readVtblSlot(ThreadCtx& thread, std::uint32_t obj,
                           std::uint32_t offset) {
    if (thread.process == nullptr || obj == 0u) return 0u;
    auto& mem = thread.process->memory();
    if (!mem.range_readable(obj, 4u)) return 0u;
    const std::uint32_t vtbl = mem.rd32(obj).value_or(0u);
    if (vtbl == 0u || !mem.range_readable(vtbl + offset, 4u)) return 0u;
    return mem.rd32(vtbl + offset).value_or(0u);
}

bool commitGuestBlock(ThreadCtx& thread, std::uint32_t address,
                      std::uint32_t bytes) {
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

}  // namespace

Graph::Graph(ThreadCtx& thread, Now100ns now, FrameFeed* feed)
    : thread_(thread), now_(std::move(now)), feed_(feed) {
    if (!now_) now_ = defaultNow100ns;
    audio_ = std::make_unique<AudioRenderer>();
    audio_->bind(
        [this] { return now_(); },
        [this](const std::int16_t* pcm, std::uint32_t frames) {
            if (thread_.process != nullptr) {
                thread_.process->audio().pushHostPcm(pcm, frames);
            }
        });
    feed_injected_ = feed != nullptr;
}

Graph::~Graph() {
    releaseAll();
}

std::string Graph::readName(std::uint32_t name_ea) const {
    std::string out;
    if (name_ea == 0u || thread_.process == nullptr) return out;
    auto& mem = thread_.process->memory();
    for (std::uint32_t i = 0; i < 256u; ++i) {
        const std::uint32_t ea = name_ea + i * 2u;
        if (!mem.range_readable(ea, 2u)) break;
        const std::uint16_t ch = mem.rd16(ea).value_or(0u);
        if (ch == 0u) break;
        out.push_back(ch >= 0x20u && ch <= 0x7Eu ? static_cast<char>(ch) : '?');
    }
    return out;
}

void Graph::releaseAll() {
    if (audio_) {
        audio_->stop();
        audio_->unbind();
        audio_.reset();
    }
    owned_feed_.reset();
    feed_ = nullptr;
    if (objs_) {
        objs_->destroy(thread_);
        objs_.reset();
    }
    if (media_type_ != 0u) {
        MediaTypeBlock mt{media_type_, video_info_, 0u};
        freeMediaType(thread_, &mt);
        media_type_ = 0u;
        video_info_ = 0u;
    }
    if (thread_.process != nullptr) {
        auto& heap = thread_.process->heap();
        if (scratch_ != 0u) {
            (void)heap.release(scratch_);
            scratch_ = 0u;
        }
        if (iid_mem_input_ != 0u) {
            (void)heap.release(iid_mem_input_);
            iid_mem_input_ = 0u;
        }
        if (iid_async_reader_ != 0u) {
            (void)heap.release(iid_async_reader_);
            iid_async_reader_ = 0u;
        }
    }
}

bool Graph::ensureObjects(std::string* err) {
    if (thread_.process == nullptr) {
        if (err) *err = "ensureObjects: thread.process is null";
        return false;
    }
    if (!objs_) objs_ = std::make_unique<HostObjects>();
    if (!objs_->create(thread_, err)) return false;

    if (scratch_ == 0u) {
        auto& heap = thread_.process->heap();
        auto& mem = thread_.process->memory();
        scratch_ = heap.allocate(kScratchBytes, 16u);
        iid_mem_input_ = heap.allocate(16u, 16u);
        iid_async_reader_ = heap.allocate(16u, 16u);
        if (scratch_ == 0u || iid_mem_input_ == 0u || iid_async_reader_ == 0u ||
            !commitGuestBlock(thread_, scratch_, kScratchBytes) ||
            !commitGuestBlock(thread_, iid_mem_input_, 16u) ||
            !commitGuestBlock(thread_, iid_async_reader_, 16u)) {
            if (err) *err = "ensureObjects: failed to allocate scratch blocks";
            return false;
        }
        std::memset(mem.base() + scratch_, 0, kScratchBytes);
        writeGuidAt(mem, iid_mem_input_, kIidMemInputPin);
        writeGuidAt(mem, iid_async_reader_, kIidAsyncReader);
    }
    return true;
}

bool Graph::addFilter(std::uint32_t filter_obj, std::uint32_t name_ea,
                      std::string* err) {
    if (filter_obj == 0u) {
        if (err) *err = "AddFilter: pFilter is NULL";
        return false;
    }
    if (thread_.process == nullptr) {
        if (err) *err = "AddFilter: thread.process is null";
        return false;
    }
    auto& mem = thread_.process->memory();
    if (!mem.range_readable(filter_obj, 4u)) {
        if (err) *err = "AddFilter: pFilter vtable unreadable";
        return false;
    }

    const std::string n = readName(name_ea);
    filters_.push_back(Filter{filter_obj, n});
    const bool named_renderer = equalsIgnoreCase(n, "TextureRenderer");
    if (renderer_ == 0u) renderer_ = filters_[0].ea;
    if (source_ == 0u && filters_.size() >= 2u) source_ = filters_[1].ea;
    if (named_renderer) {
        if (source_ == filter_obj) source_ = 0u;
        renderer_ = filter_obj;
    }
    if (n.empty() && filter_obj != renderer_) source_ = filter_obj;
    if (source_ == renderer_) source_ = 0u;

    const std::uint32_t graph_field =
        mem.range_readable(filter_obj + kFilterGraphField, 4u)
            ? mem.rd32(filter_obj + kFilterGraphField).value_or(0u)
            : 0u;
    if (graph_field == 0u && graph_unknown_ != 0u) {
        if (const std::uint32_t addref_ea =
                readVtblSlot(thread_, filter_obj, kUnknownAddRef)) {
            (void)call_guest_callback<Fn1>(thread_, addref_ea, filter_obj);
        }
        if (const std::uint32_t join_ea =
                readVtblSlot(thread_, filter_obj, kFilterJoinFilterGraph)) {
            (void)call_guest_callback<Fn3>(thread_, join_ea, filter_obj,
                                           graph_unknown_, name_ea);
        }
    }
    return true;
}

bool Graph::render(std::uint32_t source_pin, std::string* err) {
    render_bail_.clear();
    if (renderer_ == 0u) {
        if (err) *err = "Render: no renderer filter added";
        render_bail_ = "renderer filter is 0";
        return false;
    }
    if (!ensureObjects(err)) {
        render_bail_ = "ensureObjects failed";
        return false;
    }
    source_pin_ = source_pin;
    stats_.source_pin = source_pin;

    if (!feed_injected_) {
        if (source_pin == 0u) {
            if (err) *err = "Render: source_pin is NULL";
            render_bail_ = "source_pin is NULL";
            return false;
        }
        if (!readSource(source_pin, err)) return false;
    }

    if (!prepareWiring(err)) return false;
    return wireRenderer(err);
}

bool Graph::readSource(std::uint32_t source_pin, std::string* err) {
    auto& mem = thread_.process->memory();
    auto& heap = thread_.process->heap();

    const std::uint32_t qi_ea =
        readVtblSlot(thread_, source_pin, kPinQueryInterface);
    if (qi_ea == 0u) {
        render_bail_ = "source pin QueryInterface missing";
        if (err) *err = render_bail_;
        return false;
    }
    (void)mem.wr32(scratch_ + kScratchQiOut, 0u);
    const std::uint32_t qi_hr = call_guest_callback<Fn3>(
        thread_, qi_ea, source_pin, iid_async_reader_, scratch_ + kScratchQiOut);
    stats_.source_qi_hr = qi_hr;
    const std::uint32_t iasync =
        (qi_hr == kSOk) ? mem.rd32(scratch_ + kScratchQiOut).value_or(0u) : 0u;
    if (iasync == 0u) {
        render_bail_ = "source pin QI(IAsyncReader) failed";
        if (err) *err = render_bail_;
        return false;
    }
    stats_.source_iasync_ea = iasync;
    stats_.source_vtable_ea = mem.rd32(iasync).value_or(0u);

    std::int64_t total = -1;
    if (const std::uint32_t len_ea =
            readVtblSlot(thread_, iasync, kAsyncVtblLength)) {
        const std::uint32_t len_hr = call_guest_callback<Fn3>(
            thread_, len_ea, iasync, scratch_, scratch_ + 8u);
        stats_.source_length_hr = len_hr;
        if (len_hr == kSOk) {
            const std::uint64_t lo = mem.rd32(scratch_).value_or(0u);
            const std::uint64_t hi = mem.rd32(scratch_ + 4u).value_or(0u);
            total = static_cast<std::int64_t>(lo | (hi << 32));
            const std::uint64_t alo = mem.rd32(scratch_ + 8u).value_or(0u);
            const std::uint64_t ahi = mem.rd32(scratch_ + 12u).value_or(0u);
            stats_.source_total = total;
            stats_.source_available = static_cast<std::int64_t>(alo | (ahi << 32));
        }
    }

    std::uint32_t read_buf = 0u;
    std::uint32_t read_buf_bytes = 0u;
    for (const std::uint32_t want : kSourceChunks) {
        std::uint32_t bytes = want;
        if (total > 0 && static_cast<std::uint64_t>(total) < bytes) {
            bytes = static_cast<std::uint32_t>(total);
        }
        if (bytes == 0u) continue;
        const std::uint32_t p = heap.allocate(bytes, 16u);
        if (p != 0u && commitGuestBlock(thread_, p, bytes)) {
            read_buf = p;
            read_buf_bytes = bytes;
            break;
        }
        if (p != 0u) (void)heap.release(p);
    }

    std::vector<std::uint8_t> source_bytes;
    if (read_buf != 0u) {
        stats_.source_read_buf_bytes = read_buf_bytes;
        if (total > 0 && total < (std::int64_t{1} << 31)) {
            source_bytes.reserve(static_cast<std::size_t>(total));
        }
        const std::uint32_t sync_read_ea =
            readVtblSlot(thread_, iasync, kAsyncVtblSyncRead);
        const std::int64_t end = total > 0 ? total : kSourceUnknownCap;
        std::int64_t pos = 0;
        while (sync_read_ea != 0u && pos < end) {
            std::int64_t remain = end - pos;
            std::uint32_t chunk = read_buf_bytes;
            if (remain < static_cast<std::int64_t>(chunk)) {
                chunk = static_cast<std::uint32_t>(remain);
            }
            if (chunk == 0u) break;
            const std::uint32_t hr = call_guest_callback<Fn5>(
                thread_, sync_read_ea, iasync,
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(pos) &
                                           0xFFFFFFFFu),
                static_cast<std::uint32_t>(static_cast<std::uint64_t>(pos) >> 32),
                chunk, read_buf);
            std::uint32_t got = 0u;
            bool done = false;
            if (hr == kSOk) {
                got = chunk;
            } else if (hr == kSFalse) {
                if (total > 0 && pos + chunk <= total) got = chunk;
                done = true;
            } else {
                done = true;
            }
            if (got != 0u) {
                const std::size_t old = source_bytes.size();
                source_bytes.resize(old + got);
                std::memcpy(source_bytes.data() + old, mem.base() + read_buf,
                            got);
                if (old == 0u && got >= 4u) {
                    stats_.source_first4 = mem.rd32(read_buf).value_or(0u);
                }
                pos += got;
                ++stats_.source_chunks;
                stats_.source_bytes_read += got;
            }
            if (done) break;
        }
        (void)heap.release(read_buf);
    }

    if (const std::uint32_t rel_ea =
            readVtblSlot(thread_, iasync, kUnknownRelease)) {
        (void)call_guest_callback<Fn1>(thread_, rel_ea, iasync);
    }

    if (stats_.source_bytes_read == 0u) {
        render_bail_ = "source read 0 bytes";
        stats_.connect_hr = kEFail;
        if (err) *err = render_bail_;
        return false;
    }

    std::string ferr;
    owned_feed_ = makeDecoderFeed(std::move(source_bytes), &ferr);
    if (!owned_feed_) {
        render_bail_ = "MovieDecoder::open failed: " + ferr;
        stats_.connect_hr = kEFail;
        if (err) *err = render_bail_;
        return false;
    }
    feed_ = owned_feed_.get();
    stats_.decoder_opened = true;
    std::uint32_t w = 0u, h = 0u;
    std::int64_t dur = 0;
    if (feed_->info(&w, &h, &dur)) {
        stats_.decoder_width = w;
        stats_.decoder_height = h;
    }
    return true;
}

bool Graph::prepareWiring(std::string* err) {
    std::uint32_t w = 0u, h = 0u;
    std::int64_t dur = 0;
    if (feed_ == nullptr || !feed_->info(&w, &h, &dur) || w == 0u || h == 0u) {
        if (err) *err = "Render: feed info failed or zero dimensions";
        stats_.connect_hr = kEFail;
        render_bail_ = "prepareWiring: feed info failed";
        return false;
    }
    opened_ = true;
    duration_100ns_ = dur < 0 ? 0 : dur;
    duration_sec_ = static_cast<double>(duration_100ns_) / kTicksPerSecond;
    width_ = w;
    height_ = h;
    stride_ = strideForRgb24(w);

    if (media_type_ != 0u) {
        MediaTypeBlock old{media_type_, video_info_, 0u};
        freeMediaType(thread_, &old);
        media_type_ = 0u;
        video_info_ = 0u;
    }
    MediaTypeBlock mt;
    if (!buildVideoMediaType(thread_, w, h, kDefaultAvgTimePerFrame100ns, &mt,
                             err)) {
        render_bail_ = "prepareWiring: buildVideoMediaType failed";
        return false;
    }
    media_type_ = mt.media_type_ea;
    video_info_ = mt.video_info_ea;
    if (!objs_->prepareBuffer(thread_, stride_ * h, err)) {
        render_bail_ = "prepareWiring: prepareBuffer failed";
        return false;
    }
    objs_->setSampleMediaType(thread_, media_type_);
    stats_.pin_count = 0u;
    stats_.connect_hr = kEFail;
    stats_.notify_allocator_hr = kEFail;
    stats_.media_type_ea = media_type_;
    stats_.allocator_ea = objs_->allocator();
    stats_.sample_ea = objs_->sample();
    return true;
}

bool Graph::wireRenderer(std::string* err) {
    auto& mem = thread_.process->memory();

    const std::uint32_t enum_pins_ea =
        readVtblSlot(thread_, renderer_, kFilterEnumPins);
    if (enum_pins_ea == 0u) {
        render_bail_ = "renderer EnumPins missing";
        if (err) *err = render_bail_;
        return false;
    }
    (void)mem.wr32(scratch_ + kScratchEnumPins, 0u);
    const std::uint32_t enum_hr = call_guest_callback<Fn2>(
        thread_, enum_pins_ea, renderer_, scratch_ + kScratchEnumPins);
    if (enum_hr != kSOk) {
        stats_.connect_hr = enum_hr;
        render_bail_ = "EnumPins failed";
        return false;
    }
    const std::uint32_t penum =
        mem.rd32(scratch_ + kScratchEnumPins).value_or(0u);
    if (penum == 0u) {
        stats_.connect_hr = kEFail;
        render_bail_ = "EnumPins returned NULL";
        return false;
    }

    input_pin_ = 0u;
    const std::uint32_t next_ea = readVtblSlot(thread_, penum, kEnumNext);
    while (next_ea != 0u) {
        (void)mem.wr32(scratch_ + kScratchPin, 0u);
        (void)mem.wr32(scratch_ + kScratchFetched, 0u);
        const std::uint32_t nxt_hr = call_guest_callback<Fn4>(
            thread_, next_ea, penum, 1u, scratch_ + kScratchPin,
            scratch_ + kScratchFetched);
        if (nxt_hr != kSOk) break;
        const std::uint32_t fetched =
            mem.rd32(scratch_ + kScratchFetched).value_or(0u);
        const std::uint32_t pin =
            mem.rd32(scratch_ + kScratchPin).value_or(0u);
        if (fetched == 0u || pin == 0u) break;
        ++stats_.pin_count;

        bool is_input = false;
        if (const std::uint32_t qdir_ea =
                readVtblSlot(thread_, pin, kPinQueryDirection)) {
            (void)mem.wr32(scratch_ + kScratchDirection, 1u);
            if (call_guest_callback<Fn2>(thread_, qdir_ea, pin,
                                         scratch_ + kScratchDirection) == kSOk) {
                is_input = mem.rd32(scratch_ + kScratchDirection).value_or(1u) == 0u;
            }
        }
        if (is_input) {
            input_pin_ = pin;
            stats_.input_pin_ea = pin;
            break;
        }
        if (const std::uint32_t rel_ea =
                readVtblSlot(thread_, pin, kPinRelease)) {
            (void)call_guest_callback<Fn1>(thread_, rel_ea, pin);
        }
    }

    if (const std::uint32_t rel_enum_ea =
            readVtblSlot(thread_, penum, kEnumRelease)) {
        (void)call_guest_callback<Fn1>(thread_, rel_enum_ea, penum);
    }

    if (input_pin_ == 0u) {
        stats_.connect_hr = kVfwETypeNotAccepted;
        render_bail_ = "renderer has no input pin";
        return false;
    }

    if (const std::uint32_t recv_conn_ea =
            readVtblSlot(thread_, input_pin_, kPinReceiveConnection)) {
        stats_.connect_hr = call_guest_callback<Fn3>(
            thread_, recv_conn_ea, input_pin_, objs_->outputPin(), media_type_);
    } else {
        stats_.connect_hr = kEFail;
    }

    std::uint32_t mem_in = 0u;
    if (const std::uint32_t qi_ea =
            readVtblSlot(thread_, input_pin_, kPinQueryInterface)) {
        (void)mem.wr32(scratch_ + kScratchQiOut, 0u);
        if (call_guest_callback<Fn3>(thread_, qi_ea, input_pin_, iid_mem_input_,
                                     scratch_ + kScratchQiOut) == kSOk) {
            mem_in = mem.rd32(scratch_ + kScratchQiOut).value_or(0u);
        }
    }
    if (mem_in == 0u) {
        mem_in = input_pin_ + kMemInputFromPinDelta;
    }
    mem_input_ = mem_in;
    stats_.mem_input_ea = mem_in;

    if (const std::uint32_t notify_ea =
            readVtblSlot(thread_, mem_input_, kMemInputNotifyAllocator)) {
        stats_.notify_allocator_hr = call_guest_callback<Fn3>(
            thread_, notify_ea, mem_input_, objs_->allocator(), 0u);
    } else {
        stats_.notify_allocator_hr = kEFail;
    }

    wired_ = (stats_.connect_hr == kSOk && stats_.notify_allocator_hr == kSOk);
    return true;
}

bool Graph::guardRendererPin(const char* api) {
    if (renderer_ == 0u || thread_.process == nullptr) return true;
    auto& mem = thread_.process->memory();
    const std::uint32_t pin =
        mem.range_readable(renderer_ + kRendererInputPinField, 4u)
            ? mem.rd32(renderer_ + kRendererInputPinField).value_or(0u)
            : 0u;
    if (pin != 0u) return true;
    std::fprintf(stderr,
                 "age-engine dshow: %s renderer=0x%08X input pin is 0 (%s)\n",
                 api, renderer_,
                 render_bail_.empty() ? "render not called" : render_bail_.c_str());
    std::fflush(stderr);
    return false;
}

void Graph::run() {
    if (!hasFilters()) {
        state_ = 2;
        start_100ns_ = now_();
        last_pump_100ns_ = 0;
        return;
    }
    if (!guardRendererPin("IMediaControl::Run")) return;

    const std::uint32_t clk = objs_ ? objs_->clock() : 0u;
    if (clk != 0u) {
        if (renderer_ != 0u) {
            if (const std::uint32_t ea =
                    readVtblSlot(thread_, renderer_, kFilterSetSyncSource)) {
                (void)call_guest_callback<Fn2>(thread_, ea, renderer_, clk);
            }
        }
        if (source_ != 0u) {
            if (const std::uint32_t ea =
                    readVtblSlot(thread_, source_, kFilterSetSyncSource)) {
                (void)call_guest_callback<Fn2>(thread_, ea, source_, clk);
            }
        }
    }
    if (renderer_ != 0u) {
        if (const std::uint32_t ea =
                readVtblSlot(thread_, renderer_, kFilterPause)) {
            (void)call_guest_callback<Fn1>(thread_, ea, renderer_);
        }
    }
    if (source_ != 0u) {
        if (const std::uint32_t ea =
                readVtblSlot(thread_, source_, kFilterPause)) {
            (void)call_guest_callback<Fn1>(thread_, ea, source_);
        }
        const std::int64_t t = now_();
        const std::uint32_t lo =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(t) & 0xFFFFFFFFu);
        const std::uint32_t hi =
            static_cast<std::uint32_t>(static_cast<std::uint64_t>(t) >> 32);
        if (const std::uint32_t ea =
                readVtblSlot(thread_, source_, kFilterRun)) {
            (void)call_guest_callback<Fn3>(thread_, ea, source_, lo, hi);
        }
    }
    endRunState();
}

void Graph::pause() {
    if (!hasFilters()) {
        state_ = 1;
        return;
    }
    if (!guardRendererPin("IMediaControl::Pause")) return;
    if (renderer_ != 0u) {
        if (const std::uint32_t ea =
                readVtblSlot(thread_, renderer_, kFilterPause)) {
            (void)call_guest_callback<Fn1>(thread_, ea, renderer_);
        }
    }
    if (source_ != 0u) {
        if (const std::uint32_t ea =
                readVtblSlot(thread_, source_, kFilterPause)) {
            (void)call_guest_callback<Fn1>(thread_, ea, source_);
        }
    }
    endPauseState();
}

void Graph::stop() {
    if (hasFilters()) {
        if (renderer_ != 0u) {
            if (const std::uint32_t ea =
                    readVtblSlot(thread_, renderer_, kFilterStop)) {
                (void)call_guest_callback<Fn1>(thread_, ea, renderer_);
            }
        }
        if (source_ != 0u) {
            if (const std::uint32_t ea =
                    readVtblSlot(thread_, source_, kFilterStop)) {
                (void)call_guest_callback<Fn1>(thread_, ea, source_);
            }
        }
    }
    endStopState();
}

void Graph::endRunState() {
    start_100ns_ = now_();
    if (audio_) audio_->begin(start_100ns_);
    last_pump_100ns_ = 0;
    frozen_100ns_ = 0;
    completed_ = false;
    state_ = 2;
}

void Graph::endPauseState() {
    if (state_ == 2) {
        const std::int64_t rel = now_() - start_100ns_;
        frozen_100ns_ = rel > 0 ? rel : 0;
        if (duration_100ns_ > 0 && frozen_100ns_ > duration_100ns_) {
            frozen_100ns_ = duration_100ns_;
        }
    }
    if (audio_) audio_->pause();
    state_ = 1;
}

void Graph::endStopState() {
    state_ = 0;
    completed_ = false;
    has_pts_ = false;
    last_pts_100ns_ = 0;
    last_pump_100ns_ = 0;
    start_100ns_ = 0;
    frozen_100ns_ = 0;
    if (objs_) objs_->releaseBuffer(thread_);
    if (feed_ != nullptr) feed_->rewind();
    if (audio_) {
        audio_->stop();
        audio_->rewind();
    }
    if (thread_.process != nullptr) {
        thread_.process->audio().clearHostPcm();
    }
}

void Graph::setVolumeDb(double db) {
    volume_db_ = db;
    volume_db100_ = static_cast<int>(db * 100.0);
    if (audio_) audio_->setVolumeDb(db);
}

double Graph::currentPosition() {
    if (state_ == 0) return 0.0;
    if (state_ == 1) return static_cast<double>(frozen_100ns_) / kTicksPerSecond;
    pump();
    const std::int64_t rel = now_() - start_100ns_;
    if (rel <= 0) return 0.0;
    double sec = static_cast<double>(rel) / kTicksPerSecond;
    if (duration_sec_ > 0.0 && sec > duration_sec_) sec = duration_sec_;
    return sec;
}

void Graph::pumpAudio(std::int64_t now_100ns) {
    if (!audio_ || feed_ == nullptr || state_ != 2) return;
    const std::int64_t stream_now = now_100ns - start_100ns_;
    for (int i = 0; i < 8 && audio_->queueChunks() < 8; ++i) {
        AudioChunk chunk;
        bool ended = false;
        if (!feed_->nextAudio(&chunk, &ended)) break;
        audio_->feed(std::move(chunk));
    }
    audio_->pump(stream_now);
}

void Graph::pump() {
    pumpAudio(now_());
    if (state_ != 2 || !wired_) return;
    if (objs_) stats_.dropped_busy += objs_->takeDropped(thread_);

    const std::int64_t rel = now_() - start_100ns_;
    if (rel <= last_pump_100ns_) return;
    last_pump_100ns_ = rel;
    if (!opened_ || feed_ == nullptr || !objs_ || !objs_->ready()) return;
    if (duration_100ns_ > 0 && rel >= duration_100ns_) {
        complete();
        return;
    }

    for (int i = 0; i < kMaxSamplesPerPump; ++i) {
        const std::uint8_t* rgb = nullptr;
        std::uint32_t src_stride = 0u;
        std::int64_t pts = 0;
        bool ended = false;
        if (!feed_->at(rel, &rgb, &src_stride, &pts, &ended)) {
            if (ended) complete();
            return;
        }
        if (rgb == nullptr) return;
        ++stats_.frames_decoded;
        if (has_pts_ && pts <= last_pts_100ns_) return;
        if (!objs_->acquire(thread_)) {
            ++stats_.dropped_busy;
            return;
        }
        if (!copyFrame(rgb, src_stride, pts)) {
            objs_->releaseBuffer(thread_);
            return;
        }
        last_pts_100ns_ = pts;
        has_pts_ = true;
        stats_.last_pts_100ns = pts;

        ++stats_.receive_calls;
        const std::uint32_t recv_ea =
            readVtblSlot(thread_, mem_input_, kMemInputReceive);
        if (recv_ea != 0u) {
            const std::uint32_t hr = call_guest_callback<Fn2>(
                thread_, recv_ea, mem_input_, objs_->sample());
            if (hr == kSOk) ++stats_.samples_delivered;
        }
        objs_->releaseBuffer(thread_);
        return;
    }
}

bool Graph::copyFrame(const std::uint8_t* rgb, std::uint32_t src_stride,
                      std::int64_t pts) {
    if (thread_.process == nullptr || !objs_) return false;
    const std::uint32_t buf = objs_->buffer();
    if (buf == 0u || rgb == nullptr) return false;

    auto& mem = thread_.process->memory();
    const std::uint32_t row_bytes = width_ * 3u;
    const std::uint32_t use_stride = src_stride != 0u ? src_stride : row_bytes;
    const std::uint32_t copy_bytes =
        use_stride < row_bytes ? use_stride : row_bytes;

    // RGB24 top-down -> BGR24 bottom-up (BI_RGB).
    std::vector<std::uint8_t> row(row_bytes);
    for (std::uint32_t y = 0u; y < height_; ++y) {
        const std::uint8_t* src =
            rgb + static_cast<std::size_t>(height_ - 1u - y) * use_stride;
        for (std::uint32_t x = 0u; x < width_; ++x) {
            row[x * 3u + 0u] = src[x * 3u + 2u];
            row[x * 3u + 1u] = src[x * 3u + 1u];
            row[x * 3u + 2u] = src[x * 3u + 0u];
        }
        if (mem.range_writable(buf + y * stride_, copy_bytes)) {
            std::memcpy(mem.base() + buf + y * stride_, row.data(), copy_bytes);
        }
    }
    objs_->setSampleLength(thread_, stride_ * height_);
    objs_->setSampleTiming(thread_, pts, pts + kDefaultAvgTimePerFrame100ns);
    objs_->setSampleMediaTime(thread_, pts, pts + kDefaultAvgTimePerFrame100ns);
    return true;
}

void Graph::complete() {
    completed_ = true;
    stats_.completed = true;
    state_ = 0;
    if (objs_) objs_->releaseBuffer(thread_);
}

}  // namespace age::runtime::win32::dshow
