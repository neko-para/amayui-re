// emulator-lift · 影片解码模块夹具（pure：自造字节 + fake 帧源，不碰游戏 / LFS）
//
// 判据（红了意味着什么）：
//   ① 空 / 垃圾字节 ⇒ `open()` 返回 false + `err` 非空，不崩、不抛异常（用户给的影片可能是坏的）；
//   ② `info()` 在 open 之前返回 false（别让"没打开"看起来像"打开了一个 0x0 的影片"）；
//   ③ `decodeTo()` 的时间语义（用可注入的 FrameSource seam 验）：
//      单调、不重复返回同一帧、`ended` 只在「刚解到流尾」那一次置 true；
//   ④ 返回的 `Frame::pixels` 在**下一次 decode 之前**稳定（同一 now 再调一次不会改内容）；
//   ⑤ `seek` / `rewind` 之后能重新从目标位置起解。
//   ⑤' **视频头 OK 但音频不是 MP2** 分两路：
//       · `0xC0` 是**合法 MPEG-1 Layer I**（游戏的 `MVS*.MPG` 卡片影片）⇒ 必须打开、`info()` 标
//         `AudioKind::Mpeg1Layer1`、`nextAudio()` frames>0 / 44.1k / 样本非零（⛔ 不静音）；
//       · 其它（无音频头 / 不支持的编码）⇒ 只播视频，`info()` 标 Unsupported/None 且给 reason。
//       负对照：没有 sequence header 仍拒绝（退路不放宽视频判据）。
//
// ★ 为什么用 fake 帧源：仓库里没有影片资产（`.MPG` 不进 LFS），而时间语义与 pl_mpeg 无关，
//   是 MovieDecoder 自己的逻辑 —— 所以把它抽成 seam 单独测（真解像素的正确性靠 pl_mpeg 自身
//   与 `tools/test/emulator-cxx-pl-mpeg-sync.test.mjs` 的逐字节守卫）。
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "runtime/video/movie_decoder.h"

namespace {

using lift::video::AudioFrame;
using lift::video::AudioKind;
using lift::video::Frame;
using lift::video::FrameSource;
using lift::video::Info;
using lift::video::MovieDecoder;

constexpr std::uint32_t kWidth = 2;
constexpr std::uint32_t kHeight = 2;
constexpr std::uint32_t kStride = kWidth * 3u;

// 30fps 下 1/29.97… 的 100ns 计数（四舍五入后 333667）：正好覆盖"不要因 0.999999 抖动"的场景。
constexpr std::int64_t kFrameTicks = 333667;

// 假帧源：pts 由用例给定；每帧把全部字节填成 `pts & 0xFF`，这样"同一帧内容有没有被覆盖"一测就知。
class FakeSource final : public FrameSource {
public:
    explicit FakeSource(std::vector<std::int64_t> pts) : pts_(std::move(pts)) {}

    bool info(Info* out) override {
        if (out == nullptr) return false;
        out->width = kWidth;
        out->height = kHeight;
        out->fps = 30.0;
        out->duration_100ns = pts_.empty() ? 0 : pts_.back();
        return true;
    }

    bool next(std::int64_t* pts_100ns, Frame* frame, bool* ended, std::string* err) override {
        if (ended != nullptr) *ended = false;
        if (index_ >= pts_.size()) {
            if (ended != nullptr) *ended = true;
            return false;
        }
        if (++calls_ > 1000) {  // 防"时间语义写错导致无限解码"把测试挂死
            if (err != nullptr) *err = "fake: 解了 1000 帧还没结束";
            return false;
        }
        const std::int64_t pts = pts_[index_++];
        std::memset(pixels_, static_cast<int>(pts & 0xFF), sizeof(pixels_));
        frame->pixels = pixels_;
        frame->width = kWidth;
        frame->height = kHeight;
        frame->stride = kStride;
        frame->pts_100ns = pts;
        *pts_100ns = pts;
        return true;
    }

    void rewind() override {
        index_ = 0;
        has_pending_ = false;
    }

    // 简单 seek：从第一个 pts >= t 的帧起（够验 MovieDecoder 的状态重置）。
    bool seek(std::int64_t t_100ns, std::string* err) override {
        (void)err;
        std::size_t i = 0;
        while (i < pts_.size() && pts_[i] < t_100ns) ++i;
        index_ = i;
        has_pending_ = false;
        return true;
    }

    std::size_t calls() const { return calls_; }

private:
    std::vector<std::int64_t> pts_;
    std::size_t index_ = 0;
    std::size_t calls_ = 0;
    bool has_pending_ = false;
    std::uint8_t pixels_[kStride * kHeight] = {};
};

std::vector<std::uint8_t> makeGarbage(std::size_t size) {
    static const char kText[] = "not an mpeg-1 program stream";
    std::vector<std::uint8_t> bytes(size);
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = static_cast<std::uint8_t>(kText[i % (sizeof(kText) - 1)]);
    }
    return bytes;
}

// ① / ②：坏输入 + open 之前的状态。
void testBadInputAndUnopenedState() {
    lift_test::g_current_case = "bad-input";
    MovieDecoder decoder;
    Info info;
    Frame frame;
    bool ended = true;
    std::string err = "stale";

    // info() 在 open 之前必须是 false（不是"0x0 的影片"）。
    LIFT_CHECK(!decoder.info(&info));

    // decodeTo 在 open 之前也是 false + err（不能静默当成"没有新帧"）。
    LIFT_CHECK(!decoder.decodeTo(0, &frame, &ended, &err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK(!ended);

    // 未 open 时 rewind / close 是 no-op（⛔ 不崩）。
    decoder.rewind();
    decoder.close();
    LIFT_CHECK(!decoder.info(&info));

    // 空输入：nullptr/0 与 非空指针/0 都必须被拒。
    err = "stale";
    LIFT_CHECK(!decoder.open(nullptr, 0, &err));
    LIFT_CHECK(!err.empty());
    const std::uint8_t one = 0;
    err = "stale";
    LIFT_CHECK(!decoder.open(&one, 0, &err));
    LIFT_CHECK(!err.empty());

    // 垃圾字节（纯文本）：找不到 MPEG-PS 的 pack/system header。
    const std::vector<std::uint8_t> garbage = makeGarbage(4096);
    err = "stale";
    LIFT_CHECK(!decoder.open(garbage.data(), garbage.size(), &err));
    LIFT_CHECK(!err.empty());

    // 伪 pack header（00 00 01 BA）+ 全 0：pl_mpeg 读进去以后必须失败，而不是越界/崩。
    std::vector<std::uint8_t> fakePack(512, 0);
    fakePack[0] = 0x00;
    fakePack[1] = 0x00;
    fakePack[2] = 0x01;
    fakePack[3] = 0xBA;
    err = "stale";
    LIFT_CHECK(!decoder.open(fakePack.data(), fakePack.size(), &err));
    LIFT_CHECK(!err.empty());

    // 失败之后仍然"未打开"。
    LIFT_CHECK(!decoder.info(&info));
    ended = true;
    err = "stale";
    LIFT_CHECK(!decoder.decodeTo(0, &frame, &ended, &err));
    LIFT_CHECK(!err.empty());
}

// ③ / ④：时间推进语义 + 帧指针稳定。
void testTimeAdvanceSemantics() {
    lift_test::g_current_case = "time-advance";
    const std::vector<std::int64_t> pts = {0, kFrameTicks, 2 * kFrameTicks, 3 * kFrameTicks,
                                           4 * kFrameTicks};
    FakeSource source(pts);
    MovieDecoder decoder(&source);

    std::string err = "stale";
    LIFT_CHECK(decoder.open(nullptr, 0, &err));
    LIFT_CHECK(err.empty());

    Info info;
    LIFT_CHECK(decoder.info(&info));
    LIFT_CHECK_EQ_U32(info.width, kWidth);
    LIFT_CHECK_EQ_U32(info.height, kHeight);
    LIFT_CHECK(info.fps > 29.0 && info.fps < 31.0);
    LIFT_CHECK_EQ_I64(info.duration_100ns, 4 * kFrameTicks);

    // 第 1 帧：pts = 0（`now = 0` 就够）。
    Frame frame;
    bool ended = true;
    LIFT_CHECK(decoder.decodeTo(0, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 0);
    LIFT_CHECK_EQ_U32(frame.width, kWidth);
    LIFT_CHECK_EQ_U32(frame.height, kHeight);
    LIFT_CHECK_EQ_U32(frame.stride, kStride);
    LIFT_CHECK(frame.pixels != nullptr);
    const std::uint8_t* const first_pixels = frame.pixels;
    const std::uint8_t first_value = static_cast<std::uint8_t>(0 & 0xFF);
    LIFT_CHECK_EQ_U32(frame.pixels[0], first_value);

    // now 不前进 ⇒ false（不重复返回同一帧），且已返回帧的存储**不被覆盖**。
    LIFT_CHECK(!decoder.decodeTo(0, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_U32(frame.pixels[0], first_value);  // frame 没被改写
    LIFT_CHECK_EQ_U32(first_pixels[0], first_value);  // 存储仍然是第 1 帧
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 0);

    // 在下一帧到达之前（now 前进一点点）仍然没有新帧。
    LIFT_CHECK(!decoder.decodeTo(kFrameTicks - 1, &frame, &ended, &err));
    LIFT_CHECK(!ended);

    // now 到达第 2 帧 ⇒ 返回 pts 最大的那一帧（= kFrameTicks）。
    LIFT_CHECK(decoder.decodeTo(kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_I64(frame.pts_100ns, kFrameTicks);
    LIFT_CHECK_EQ_U32(frame.pixels[0], static_cast<std::uint8_t>(kFrameTicks & 0xFF));

    // 大跳：一次调用把 2..4 帧全解出来，返回最新一帧（4 帧）；这时**还没有**报 ended。
    LIFT_CHECK(decoder.decodeTo(10 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 4 * kFrameTicks);
    LIFT_CHECK_EQ_U32(frame.pixels[0], static_cast<std::uint8_t>((4 * kFrameTicks) & 0xFF));

    // 再要一帧 ⇒ false + ended 置一次。
    LIFT_CHECK(!decoder.decodeTo(11 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(ended);
    LIFT_CHECK(err.empty());

    // 再来一次 ⇒ 还是 false，但 ended **不再**置位（只报一次）。
    LIFT_CHECK(!decoder.decodeTo(12 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(!ended);

    // 单调：所有返回过的 pts 严格递增（上面已经按顺序断言；这里再验一次"不会倒退"）。
    LIFT_CHECK(source.calls() <= pts.size() + 1);  // 每帧最多解一次（+1 次是流尾探测）
}

// ⑤：seek / rewind 之后重新起解；seek 也会清掉"已报结束"的状态。
void testSeekAndRewind() {
    lift_test::g_current_case = "seek-rewind";
    const std::vector<std::int64_t> pts = {0, kFrameTicks, 2 * kFrameTicks, 3 * kFrameTicks};
    FakeSource source(pts);
    MovieDecoder decoder(&source);

    std::string err;
    LIFT_CHECK(decoder.open(nullptr, 0, &err));

    Frame frame;
    bool ended = false;
    LIFT_CHECK(decoder.decodeTo(100 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 3 * kFrameTicks);
    LIFT_CHECK(!decoder.decodeTo(101 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(ended);

    // seek 到第 3 帧 ⇒ 后续 decodeTo 从该帧起，且 ended 状态被清掉。
    LIFT_CHECK(decoder.seek(2 * kFrameTicks, &err));
    LIFT_CHECK(err.empty());
    ended = true;
    LIFT_CHECK(decoder.decodeTo(2 * kFrameTicks, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 2 * kFrameTicks);
    LIFT_CHECK_EQ_U32(frame.pixels[0], static_cast<std::uint8_t>((2 * kFrameTicks) & 0xFF));

    // rewind ⇒ 回到第 1 帧。
    decoder.rewind();
    ended = true;
    LIFT_CHECK(decoder.decodeTo(0, &frame, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_I64(frame.pts_100ns, 0);
    LIFT_CHECK_EQ_U32(frame.pixels[0], 0);

    // 未 open 的 decoder：seek 必须 false + err（⛔ 不假装成功）。
    MovieDecoder never;
    err = "stale";
    LIFT_CHECK(!never.seek(0, &err));
    LIFT_CHECK(!err.empty());
}

// ⑤' 只播视频的退路：**音频头不是 MPEG-1 Layer II 时，视频头仍然说了算**。
//
// 现场（2026-11-22，`docs/03-emulator/defects.md#BUG-39`）：载入存档 010 → FIELD 点 (540,450) ⇒ 引擎建
// DirectShow 图放 `MVS*.MPG`（ALF 里恰 65540 字节、120×120/30fps 的特效小片）。视频是标准
// MPEG-1 PS（pl_mpeg 能完整解出 26/29 帧），而 `0xC0` 里是 **MPEG-1 Layer I**（`FF FF 60 00`）。
// pl_mpeg 的 `plm_has_headers` 要求**视频头与音频头都成立**（`plm_init_decoders` 无条件建音频
// 解码器）⇒ 整部片被判死 ⇒ dshow 渲染器没有输入 pin ⇒ `IMediaControl::Run` 之前就结束运行。
//
// 这条用例 = **纯字节**复现"视频头 OK + 音频是 Layer I / 不是 MP2"：
//   ① Layer I ⇒ 必须打开 + `info()` 标 Mpeg1Layer1 + `nextAudio()` 有 384 样本（⛔ 不静音）；
//   ② 不支持的音频 ⇒ 仍打开、但只播视频（`info()` 标 Unsupported + reason）；
//   ③ 负对照：把 sequence header 抹掉 ⇒ 必须仍然拒绝（退路不放宽视频判据）。
std::vector<std::uint8_t> makeLayer1AudioFrame() {
    // 208 B 的 Layer I 帧：stereo / 44.1 kHz / 192 kbps / 无 CRC / mode=0。
    // band 0 两个声道 allocation=1（2 bit/样本），scale factor=0；样本码 2 / 0（左右不同）。
    std::vector<std::uint8_t> frame;
    std::size_t bit_pos = 0;
    auto put = [&](std::uint32_t value, unsigned bits) {
        for (int i = static_cast<int>(bits) - 1; i >= 0; --i) {
            if ((bit_pos & 7u) == 0) frame.push_back(0);
            frame.back() |= static_cast<std::uint8_t>(((value >> i) & 1u) << (7u - (bit_pos & 7u)));
            ++bit_pos;
        }
    };
    put(0xFF, 8);
    put(0xFF, 8);
    put(0x60, 8);
    put(0x00, 8);
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) put((sb == 0) ? 1u : 0u, 4);
    }
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) {
            if (sb == 0) put(0, 6);
        }
    }
    for (std::uint32_t g = 0; g < 12; ++g) {
        put(2, 2);
        put(0, 2);
    }
    frame.resize(208, 0);
    return frame;
}

std::vector<std::uint8_t> makePs(bool withSequenceHeader, const std::vector<std::uint8_t>& audio_payload) {
    // pack header（与游戏影片同形：MPEG-1 pack，SCR/mux_rate 任意可解析值）。
    std::vector<std::uint8_t> b = {0x00, 0x00, 0x01, 0xBA, 0x21, 0x00, 0x01,
                                   0x00, 0x03, 0x80, 0x0A, 0xBF};
    // system header：audio_bound=1 / video_bound=1（与现场同形；正是"声明有音频"让 pl_mpeg 建音频解码器）。
    const std::uint8_t sys[] = {0x00, 0x00, 0x01, 0xBB, 0x00, 0x0C, 0x80, 0x0A, 0xBF,
                                0x04, 0xE1, 0xFF, 0xE0, 0xE0, 0xDD, 0xC0, 0xC0, 0x20};
    b.insert(b.end(), std::begin(sys), std::end(sys));
    // 视频 packet：PES 头（P-STD + PTS + DTS = 12 字节，pl_mpeg 会跳掉）+ sequence header。
    // sequence header：w=120 h=120 aspect=1 fpsCode=5(30fps)，两套量化矩阵都用默认值。
    const std::uint8_t seq[] = {0x00, 0x00, 0x01, 0xB3, 0x07, 0x80, 0x78, 0x15,
                                0x00, 0x00, 0x20, 0x00};
    const std::uint8_t pes[] = {0x60, 0xDD, 0x31, 0x00, 0x03, 0x12, 0xE9, 0x11, 0x00, 0x01, 0xFB, 0x79};
    std::vector<std::uint8_t> payload;
    payload.insert(payload.end(), std::begin(pes), std::end(pes));
    if (withSequenceHeader) {
        payload.insert(payload.end(), std::begin(seq), std::end(seq));
    } else {
        // 负对照：同样的长度、但没有 sequence header（全 0 ⇒ 找不到 00 00 01 B3）。
        payload.insert(payload.end(), sizeof(seq), 0);
    }
    payload.resize(payload.size() + 4096, 0);  // > pl_mpeg 的 sequence header 探测窗口（1088 字节）
    const auto len = static_cast<std::uint32_t>(payload.size());
    const std::uint8_t vh[] = {0x00, 0x00, 0x01, 0xE0, static_cast<std::uint8_t>(len >> 8),
                               static_cast<std::uint8_t>(len & 0xFF)};
    b.insert(b.end(), std::begin(vh), std::end(vh));
    b.insert(b.end(), payload.begin(), payload.end());

    // 音频 packet：MPEG-1 PES 头（40 20 21 + 5 字节 PTS；与 MVS125 同形）+ 载荷。
    const auto aud_len = static_cast<std::uint32_t>(7 + audio_payload.size());
    const std::uint8_t aud[] = {0x00,
                                0x00,
                                0x01,
                                0xC0,
                                static_cast<std::uint8_t>((aud_len >> 8) & 0xFF),
                                static_cast<std::uint8_t>(aud_len & 0xFF),
                                0x40,
                                0x20,
                                0x21,
                                0x00,
                                0x03,
                                0x12,
                                0xE9};
    b.insert(b.end(), std::begin(aud), std::end(aud));
    b.insert(b.end(), audio_payload.begin(), audio_payload.end());

    const std::uint8_t end[] = {0x00, 0x00, 0x01, 0xB9};
    b.insert(b.end(), std::begin(end), std::end(end));
    return b;
}

void testLayer1AudioAndVideoOnlyFallback() {
    MovieDecoder decoder;
    Info info;
    std::string err = "stale";

    // ① 视频头 OK + `0xC0` 是合法 Layer I ⇒ **必须打开、必须有音频样本**。
    lift_test::g_current_case = "layer1-audio";
    const std::vector<std::uint8_t> layer1 = makePs(true, makeLayer1AudioFrame());
    LIFT_CHECK(decoder.open(layer1.data(), layer1.size(), &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(decoder.info(&info));
    LIFT_CHECK_EQ_U32(info.width, 120u);
    LIFT_CHECK_EQ_U32(info.height, 120u);
    LIFT_CHECK(info.fps > 29.0 && info.fps < 31.0);
    LIFT_CHECK(info.audio == AudioKind::Mpeg1Layer1);
    LIFT_CHECK_EQ_U32(info.audio_samplerate, 44100u);
    LIFT_CHECK_EQ_U32(info.audio_channels, 2u);
    LIFT_CHECK(info.audio_reason.empty());

    AudioFrame audio;
    bool ended = true;
    LIFT_CHECK(decoder.nextAudio(&audio, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK(err.empty());
    LIFT_CHECK(audio.samples != nullptr);
    LIFT_CHECK_EQ_U32(audio.frames, 384u);  // Layer I 一帧 = 32 子带 × 12 样本
    LIFT_CHECK_EQ_U32(audio.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(audio.channels, 2u);
    LIFT_CHECK_EQ_I64(audio.pts_100ns, 0);
    bool nonzero = false;
    for (std::uint32_t i = 0; i < audio.frames * audio.channels; ++i) {
        if (audio.samples[i] != 0) nonzero = true;
    }
    LIFT_CHECK(nonzero);  // ⛔ 不静音、不拿假样本冒充

    // 只有 1 帧：第二次 ⇒ 到结尾（⛔ 不重复造样本）。
    LIFT_CHECK(!decoder.nextAudio(&audio, &ended, &err));
    LIFT_CHECK(ended);
    LIFT_CHECK(err.empty());

    // rewind 后能重放（音频状态跟着 reset）。
    decoder.rewind();
    ended = false;
    LIFT_CHECK(decoder.nextAudio(&audio, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_U32(audio.frames, 384u);
    decoder.close();

    // ② 视频头 OK + 音频不是 Layer I/II ⇒ 仍然打开，但只播视频，`info()` 必须点明原因。
    //    ★ 用例名保留 `video-only-audio-not-mp2`：BUG-39 的需求单 verify 锚点指着它。
    lift_test::g_current_case = "video-only-audio-not-mp2";
    const std::vector<std::uint8_t> junk = makePs(true, std::vector<std::uint8_t>(8, 0));
    err = "stale";
    LIFT_CHECK(decoder.open(junk.data(), junk.size(), &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(decoder.info(&info));
    LIFT_CHECK(info.audio == AudioKind::Unsupported);
    LIFT_CHECK(!info.audio_reason.empty());
    LIFT_CHECK_EQ_U32(info.audio_samplerate, 0u);
    LIFT_CHECK_EQ_U32(info.audio_channels, 0u);
    ended = false;
    err = "stale";
    LIFT_CHECK(!decoder.nextAudio(&audio, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK(err.empty());  // 只播视频是既有正常业务，不是错误
    decoder.close();

    // ③ 负对照：同长度但没有 sequence header ⇒ **必须仍然拒绝**（退路不放宽视频判据）。
    lift_test::g_current_case = "video-only-no-sequence-header";
    const std::vector<std::uint8_t> noSeq = makePs(false, makeLayer1AudioFrame());
    err = "stale";
    LIFT_CHECK(!decoder.open(noSeq.data(), noSeq.size(), &err));
    LIFT_CHECK(!err.empty());
    LIFT_CHECK(!decoder.info(&info));
}

}  // namespace

int main() {
    testBadInputAndUnopenedState();
    testTimeAdvanceSemantics();
    testSeekAndRewind();
    testLayer1AudioAndVideoOnlyFallback();
    return lift_test::finish("movie-decoder");
}
