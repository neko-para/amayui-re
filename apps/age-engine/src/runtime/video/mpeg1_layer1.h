// emulator-lift · 宿主侧 MPEG-1 Layer I（MP1）音频解码
//
// ★ 为什么有这一层：vendored `pl_mpeg` 只解 **MPEG-1 Layer II**；游戏的 `MVS*.MPG`
//   卡片影片音轨是 **MPEG-1 Layer I**（MPEG-PS 的 `0xC0` 流，典型帧头 `FF FF 60 00`，
//   192 kbps / 44.1 kHz / stereo / 208 B 帧）。`plm_has_headers()` 会因 `layer != Layer II`
//   把整部片判死，而 `movie_decoder.cpp` 的旧退路只能“只播视频” ⇒ 真实存在的音轨被静音。
//
// ★ 本模块的职责边界（与 `movie_decoder.h` 的 `AudioFrame` 契约一致）：
//   MPEG-PS 字节 → 抽出 `0xC0..0xDF` 的音频 PES → 拼成 Layer I ES → 解帧
//   （4-bit bit allocation / 6-bit scale factor / 32 子带 × 12 样本反量化）
//   → 多相合成（512 窗）→ **16-bit 交织 stereo**（单声道复制到两声道）。
//   ⛔ 不读宿主时钟、⛔ 不 sleep、⛔ 不起线程、⛔ 不依赖 pl_mpeg.h。
//
// ★ 反量化与合成（ISO/IEC 11172-3）：
//   · 每帧 32 子带 × 12 样本；allocation 4 bit（0 = 未分配；n>0 ⇒ 每样本 n+1 bit）；
//   · scale factor 6 bit（0..62；63 保留 ⇒ 按 0 处理，不造声）；
//   · s = (mant - 2^(nb-1) + 1) · 2 · 2^(1-sf/3) / (2^nb - 1)，nb = allocation+1；
//     再乘 2^15 送合成（与 pl_mpeg 的 Layer II 合成同一套定点约定）；
//   · 合成本身 = ISO 表 3-B.3 的 512 窗 + 32→64 矩阵（`cos((16+i)(2k+1)π/64)`），
//     与 pl_mpeg 的 `plm_audio_idct36` + 窗循环**数值等价**（已与 ffmpeg 的 mp1 解码对拍：
//     相关系数 -0.99999998，仅有 pl_mpeg 合成固有的 65/64 电平差与整体极性差）。
//
// ★ “不静默造声”：只接受 MPEG-1 / Layer I / 合法 bitrate+samplerate 的帧；
//   坏帧 / 位流越界 / MPEG-2 / Layer II/III / free format / 保留采样率 ⇒ false + err，
//   ⛔ 不把 Layer I 当 Layer II 解，⛔ 不对无音轨影片强行造声。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace age::runtime::video::layer1 {

// 一个 Layer I 帧头（4 字节；CRC 由 `has_crc` 表示，CRC 值不校验）。
struct Header {
    std::uint32_t version = 0;       // 3 = MPEG-1
    std::uint32_t layer = 0;         // 3 = Layer I
    bool has_crc = false;
    std::uint32_t bitrate_kbps = 0;
    std::uint32_t samplerate = 0;
    std::uint32_t padding = 0;
    std::uint32_t mode = 0;          // 0 stereo / 1 joint stereo / 2 dual channel / 3 mono
    std::uint32_t mode_ext = 0;
    std::uint32_t channels = 0;      // 1 或 2
    std::uint32_t frame_bytes = 0;   // 整帧（含 4 B 头 + CRC）
    std::uint32_t data_bytes = 0;    // frame_bytes - 4 - (has_crc ? 2 : 0)
};

// 解析一个 Layer I 帧头。只接受 MPEG-1 / Layer I / 合法 bitrate 与 samplerate；
// 其它（Layer II/III、MPEG-2、free format、保留值、长度越界）⇒ false。
bool parseHeader(const std::uint8_t* data, std::size_t size, Header* out);

// 一条 Layer I 音频流的只读摘要（`probe` 的产物；用于 `MovieDecoder::info()` 的读数）。
struct StreamInfo {
    std::uint8_t stream_id = 0;       // 0xC0..0xDF
    std::uint32_t samplerate = 0;
    std::uint32_t channels = 0;       // 源声道数（1/2；解码输出恒为 stereo）
    std::uint32_t bitrate_kbps = 0;
    std::uint32_t frame_bytes = 0;
    std::size_t frame_count = 0;      // 从首个完整帧起、连续可解析的帧数（不含尾部残帧）
    std::size_t es_bytes = 0;         // 拼接后的音频 ES 字节数
    bool has_first_pts = false;       // 首个 PES 是否带 PTS
    std::int64_t first_pts_100ns = 0; // MPEG-PS 的 90 kHz PTS（相对影片开头，见 movie_decoder）
};

// 在整段 MPEG-PS 里探测 MPEG-1 Layer I 音频流（`0xC0..0xDF` 的 PES）。
// 成功 ⇒ 填 `*out`；失败 ⇒ false + err（没有音频 PES / 不是 Layer I / 首帧不完整）。
// ⛔ 不解码样本，只验证帧头与帧长；`Decoder::open()` 会额外试解首帧。
bool probe(const std::uint8_t* ps, std::size_t size, StreamInfo* out, std::string* err);

// 一帧已解码 PCM（**16-bit 交织**；本模块恒输出 stereo，单声道复制到两声道）。
struct PcmFrame {
    const std::int16_t* samples = nullptr; // 只在下次 next()/seek()/close() 之前有效
    std::uint32_t frames = 0;              // 每声道采样数（Layer I 一帧 = 384）
    std::uint32_t samplerate = 0;
    std::uint32_t channels = 0;            // 恒为 2
    std::int64_t pts_100ns = 0;            // 相对影片开头（按已解样本数推进，与 pl_mpeg 的 MP2 同口径）
    std::uint64_t frame_index = 0;         // 从 0 起的 Layer I 帧序号（seek/rewind 后重排）
};

// 可重放的 Layer I 解码器（一次 open 后顺序 next；seek/rewind 重建合成状态）。
class Decoder {
  public:
    Decoder();
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // 从整段 MPEG-PS 打开：抽 `0xC0..0xDF` 的 Layer I ES，验证并试解首帧。
    bool open(const std::uint8_t* ps, std::size_t size, std::string* err);
    void close();

    // 解下一帧（每声道 384 个采样）。到结尾 ⇒ false + `*ended=true`；
    // 坏帧 / 位流越界 ⇒ false + err（首次），随后 `*ended=true`；⛔ 不输出半帧。
    bool next(PcmFrame* out, bool* ended, std::string* err);

    void rewind();

    // 跳到 `t_100ns`：从头解到「第一帧 pts >= t」之前（丢弃的帧也送进合成器，保持滤波器状态），
    // 后续 next() 从该帧起。超出结尾 ⇒ 成功但后续 next() 报 ended。
    bool seek(std::int64_t t_100ns, std::string* err);

    const StreamInfo& info() const { return info_; }
    std::uint32_t skippedFrames() const { return skipped_frames_; }
    std::uint32_t badFrames() const { return bad_frames_; }

  private:
    // 从 `es_[offset]` 解一帧（含合成），写 `pcm_`。不消费 `position_` / `samples_decoded_`。
    bool decodeFrameAt(std::size_t offset, const Header& header, std::string* err);
    void synthesize(const int sample[2][32][3], std::uint32_t frame_offset);
    void resetSynthesis();
    void resetPlayback();
    std::int64_t framePts100ns() const;

    // 拼接后的 Layer I ES（PES 载荷，不含 PES 头）。
    std::vector<std::uint8_t> es_;
    // 一帧的 16-bit 交织 stereo 输出（384 × 2）。
    std::vector<std::int16_t> pcm_;

    // 多相合成的历史状态（每个声道一份 V[1024] + 环形位置）。
    std::array<std::array<float, 1024>, 2> v_{};
    std::uint32_t v_pos_ = 0;

    std::size_t first_frame_offset_ = 0; // ES 里第一个完整 Layer I 帧的偏移（前面可能有垃圾）
    std::size_t position_ = 0;           // 下一帧的偏移
    std::int64_t samples_decoded_ = 0;   // 已解出的每声道样本数（用于 pts）
    std::uint32_t samplerate_ = 0;
    StreamInfo info_{};

    bool opened_ = false;
    bool ended_ = false;
    bool bad_reported_ = false;
    std::uint32_t skipped_frames_ = 0;
    std::uint32_t bad_frames_ = 0;
};

// 实际解码层（readout / 测试用）。
const char* layerName();

} // namespace age::runtime::video::layer1
