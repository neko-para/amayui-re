// emulator-lift · MPEG-1 Layer I（MP1）音频解码（宿主侧；不依赖 vendored pl_mpeg）
//
// ★ 实现依据：ISO/IEC 11172-3（Layer I）：
//   · 帧头 32 bit（sync / version / layer / CRC / bitrate / samplerate / padding / mode）；
//     Layer I 的 bitrate 表与 Layer II 不同（index 6 = 192 kbps），帧长 =
//     (12·bitrate/samplerate + padding)·4 字节（Layer I 的 slot = 4 B）。
//   · 每帧 = 32 子带 × 12 样本；每子带 4-bit allocation（0 = 不分配；n>0 ⇒ 每样本 n+1 bit），
//     每个已分配子带每声道 6-bit scale factor（63 = 保留 ⇒ 0，不造声）。
//   · 反量化：nb = allocation+1；s = (mant - 2^(nb-1) + 1) · 2 · 2^(1-sf/3) / (2^nb - 1)，
//     再乘 2^15 送多相合成（与 pl_mpeg 的 Layer II 合成同一套定点约定）。
//   · 合成：ISO 表 3-B.3 的 512 窗 + 32→64 矩阵 cos((16+i)(2k+1)π/64)；与 pl_mpeg 的
//     `plm_audio_idct36` + 窗循环逐项等价（数值对拍见本文件头注与 .tmp 报告）。
//
// ★ 为什么复制一张 512 窗系数：`third_party/pl_mpeg/pl_mpeg.h` 的窗表在实现段里
//   （`PL_MPEG_IMPLEMENTATION` 内），公共头看不到；⛔ 不改 vendored 文件，也不为它加桥。
//   这张表是 ISO 11172-3 表 3-B.3 的公开常量（与 vendored 副本逐值相同）。
//
// ★ 与 ffmpeg 的 mp1 解码对拍（MVS125.MPG，77 帧 / 29568 样本）：
//   PCM 相关系数 **-0.99999998**，仅差 (a) 整体极性（pl_mpeg 合成固有的负号）与
//   (b) 65/64 电平（pl_mpeg 的合成除数 1090519040 = 2^30·65/64）。
//   为与既有 MP2 路径保持一致，本模块沿用同样的极性/电平 ≈ 不做额外补偿。
#include "runtime/video/mpeg1_layer1.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace age::runtime::video::layer1 {
namespace {

constexpr std::uint32_t kLayer1SamplesPerFrame = 384;  // 32 子带 × 12 样本
constexpr std::uint32_t kMaxFrameBytes = 4096;         // 448 kbps / 32 kHz 也只有 ~676 B

// MPEG-1 Layer I 的 bitrate 表（⚠ 与 Layer II 不同：index 6 = 192 kbps）。
constexpr std::uint32_t kBitrateKbps[16] = {0,  32, 64,  96,  128, 160, 192, 224,
                                            256, 288, 320, 352, 384, 416, 448, 0};
constexpr std::uint32_t kSampleRateTable[4] = {44100, 48000, 32000, 0};

// ISO 11172-3 表 3-B.3 的多相合成窗（512 个系数；pl_mpeg 副本的同一张表）。
// 合成循环会访问 [0, 1024)（原实现把表复制成两份）；这里按 `index & 511` 取，
// 与原实现 D[i] = window[i % 512] 逐值相同。
constexpr float kSynthesisWindow[512] = {
    0.0f, -0.5f, -0.5f, -0.5f, -0.5f, -0.5f, -0.5f, -1.0f,
    -1.0f, -1.0f, -1.0f, -1.5f, -1.5f, -2.0f, -2.0f, -2.5f,
    -2.5f, -3.0f, -3.5f, -3.5f, -4.0f, -4.5f, -5.0f, -5.5f,
    -6.5f, -7.0f, -8.0f, -8.5f, -9.5f, -10.5f, -12.0f, -13.0f,
    -14.5f, -15.5f, -17.5f, -19.0f, -20.5f, -22.5f, -24.5f, -26.5f,
    -29.0f, -31.5f, -34.0f, -36.5f, -39.5f, -42.5f, -45.5f, -48.5f,
    -52.0f, -55.5f, -58.5f, -62.5f, -66.0f, -69.5f, -73.5f, -77.0f,
    -80.5f, -84.5f, -88.0f, -91.5f, -95.0f, -98.0f, -101.0f, -104.0f,
    106.5f, 109.0f, 111.0f, 112.5f, 113.5f, 114.0f, 114.0f, 113.5f,
    112.0f, 110.5f, 107.5f, 104.0f, 100.0f, 94.5f, 88.5f, 81.5f,
    73.0f, 63.5f, 53.0f, 41.5f, 28.5f, 14.5f, -1.0f, -18.0f,
    -36.0f, -55.5f, -76.5f, -98.5f, -122.0f, -147.0f, -173.5f, -200.5f,
    -229.5f, -259.5f, -290.5f, -322.5f, -355.5f, -389.5f, -424.0f, -459.5f,
    -495.5f, -532.0f, -568.5f, -605.0f, -641.5f, -678.0f, -714.0f, -749.0f,
    -783.5f, -817.0f, -849.0f, -879.5f, -908.5f, -935.0f, -959.5f, -981.0f,
    -1000.5f, -1016.0f, -1028.5f, -1037.5f, -1042.5f, -1043.5f, -1040.0f, -1031.5f,
    1018.5f, 1000.0f, 976.0f, 946.5f, 911.0f, 869.5f, 822.0f, 767.5f,
    707.0f, 640.0f, 565.5f, 485.0f, 397.0f, 302.5f, 201.0f, 92.5f,
    -22.5f, -144.0f, -272.5f, -407.0f, -547.5f, -694.0f, -846.0f, -1003.0f,
    -1165.0f, -1331.5f, -1502.0f, -1675.5f, -1852.5f, -2031.5f, -2212.5f, -2394.0f,
    -2576.5f, -2758.5f, -2939.5f, -3118.5f, -3294.5f, -3467.5f, -3635.5f, -3798.5f,
    -3955.0f, -4104.5f, -4245.5f, -4377.5f, -4499.0f, -4609.5f, -4708.0f, -4792.5f,
    -4863.5f, -4919.0f, -4958.0f, -4979.5f, -4983.0f, -4967.5f, -4931.5f, -4875.0f,
    -4796.0f, -4694.5f, -4569.5f, -4420.0f, -4246.0f, -4046.0f, -3820.0f, -3567.0f,
    3287.0f, 2979.5f, 2644.0f, 2280.5f, 1888.0f, 1467.5f, 1018.5f, 541.0f,
    35.0f, -499.0f, -1061.0f, -1650.0f, -2266.5f, -2909.0f, -3577.0f, -4270.0f,
    -4987.5f, -5727.5f, -6490.0f, -7274.0f, -8077.5f, -8899.5f, -9739.0f, -10594.5f,
    -11464.5f, -12347.0f, -13241.0f, -14144.5f, -15056.0f, -15973.5f, -16895.5f, -17820.0f,
    -18744.5f, -19668.0f, -20588.0f, -21503.0f, -22410.5f, -23308.5f, -24195.0f, -25068.5f,
    -25926.5f, -26767.0f, -27589.0f, -28389.0f, -29166.5f, -29919.0f, -30644.5f, -31342.0f,
    -32009.5f, -32645.0f, -33247.0f, -33814.5f, -34346.0f, -34839.5f, -35295.0f, -35710.0f,
    -36084.5f, -36417.5f, -36707.5f, -36954.0f, -37156.5f, -37315.0f, -37428.0f, -37496.0f,
    37519.0f, 37496.0f, 37428.0f, 37315.0f, 37156.5f, 36954.0f, 36707.5f, 36417.5f,
    36084.5f, 35710.0f, 35295.0f, 34839.5f, 34346.0f, 33814.5f, 33247.0f, 32645.0f,
    32009.5f, 31342.0f, 30644.5f, 29919.0f, 29166.5f, 28389.0f, 27589.0f, 26767.0f,
    25926.5f, 25068.5f, 24195.0f, 23308.5f, 22410.5f, 21503.0f, 20588.0f, 19668.0f,
    18744.5f, 17820.0f, 16895.5f, 15973.5f, 15056.0f, 14144.5f, 13241.0f, 12347.0f,
    11464.5f, 10594.5f, 9739.0f, 8899.5f, 8077.5f, 7274.0f, 6490.0f, 5727.5f,
    4987.5f, 4270.0f, 3577.0f, 2909.0f, 2266.5f, 1650.0f, 1061.0f, 499.0f,
    -35.0f, -541.0f, -1018.5f, -1467.5f, -1888.0f, -2280.5f, -2644.0f, -2979.5f,
    3287.0f, 3567.0f, 3820.0f, 4046.0f, 4246.0f, 4420.0f, 4569.5f, 4694.5f,
    4796.0f, 4875.0f, 4931.5f, 4967.5f, 4983.0f, 4979.5f, 4958.0f, 4919.0f,
    4863.5f, 4792.5f, 4708.0f, 4609.5f, 4499.0f, 4377.5f, 4245.5f, 4104.5f,
    3955.0f, 3798.5f, 3635.5f, 3467.5f, 3294.5f, 3118.5f, 2939.5f, 2758.5f,
    2576.5f, 2394.0f, 2212.5f, 2031.5f, 1852.5f, 1675.5f, 1502.0f, 1331.5f,
    1165.0f, 1003.0f, 846.0f, 694.0f, 547.5f, 407.0f, 272.5f, 144.0f,
    22.5f, -92.5f, -201.0f, -302.5f, -397.0f, -485.0f, -565.5f, -640.0f,
    -707.0f, -767.5f, -822.0f, -869.5f, -911.0f, -946.5f, -976.0f, -1000.0f,
    1018.5f, 1031.5f, 1040.0f, 1043.5f, 1042.5f, 1037.5f, 1028.5f, 1016.0f,
    1000.5f, 981.0f, 959.5f, 935.0f, 908.5f, 879.5f, 849.0f, 817.0f,
    783.5f, 749.0f, 714.0f, 678.0f, 641.5f, 605.0f, 568.5f, 532.0f,
    495.5f, 459.5f, 424.0f, 389.5f, 355.5f, 322.5f, 290.5f, 259.5f,
    229.5f, 200.5f, 173.5f, 147.0f, 122.0f, 98.5f, 76.5f, 55.5f,
    36.0f, 18.0f, 1.0f, -14.5f, -28.5f, -41.5f, -53.0f, -63.5f,
    -73.0f, -81.5f, -88.5f, -94.5f, -100.0f, -104.0f, -107.5f, -110.5f,
    -112.0f, -113.5f, -114.0f, -114.0f, -113.5f, -112.5f, -111.0f, -109.0f,
    106.5f, 104.0f, 101.0f, 98.0f, 95.0f, 91.5f, 88.0f, 84.5f,
    80.5f, 77.0f, 73.5f, 69.5f, 66.0f, 62.5f, 58.5f, 55.5f,
    52.0f, 48.5f, 45.5f, 42.5f, 39.5f, 36.5f, 34.0f, 31.5f,
    29.0f, 26.5f, 24.5f, 22.5f, 20.5f, 19.0f, 17.5f, 15.5f,
    14.5f, 13.0f, 12.0f, 10.5f, 9.5f, 8.5f, 8.0f, 7.0f,
    6.5f, 5.5f, 5.0f, 4.5f, 4.0f, 3.5f, 3.5f, 3.0f,
    2.5f, 2.5f, 2.0f, 2.0f, 1.5f, 1.5f, 1.0f, 1.0f,
    1.0f, 1.0f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f,
};

void setError(std::string* err, const char* message) {
    if (err != nullptr) *err = message;
}

void setError(std::string* err, const std::string& message) {
    if (err != nullptr) *err = message;
}

// 32→64 矩阵：cos((16+i)(2k+1)π/64)。首次调用时算一次（与 pl_mpeg 的 idct36 等价）。
const std::array<std::array<float, 32>, 64>& cosMatrix() {
    static const std::array<std::array<float, 32>, 64> kMatrix = [] {
        constexpr double kPi = 3.14159265358979323846;
        std::array<std::array<float, 32>, 64> m{};
        for (int i = 0; i < 64; ++i) {
            for (int k = 0; k < 32; ++k) {
                m[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] =
                    static_cast<float>(std::cos((16.0 + i) * (2.0 * k + 1.0) * kPi / 64.0));
            }
        }
        return m;
    }();
    return kMatrix;
}

// Layer I scale factor（6 bit，0..62；63 = 保留 ⇒ 0）。S = 2^(1 - sf/3)。
double scaleFactor(int sf) {
    static const std::array<double, 64> kScale = [] {
        std::array<double, 64> s{};
        for (int i = 0; i < 63; ++i) s[static_cast<std::size_t>(i)] = std::pow(2.0, 1.0 - i / 3.0);
        s[63] = 0.0;
        return s;
    }();
    return kScale[static_cast<std::size_t>(sf & 63)];
}

std::uint16_t readU16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::size_t findStartCode(const std::uint8_t* p, std::size_t size, std::size_t from) {
    for (std::size_t i = from; i + 3 < size; ++i) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) return i;
    }
    return size;
}

// 5 字节 PTS/DTS：prefix(4) + 33 bit + 3 个 marker。返回 90 kHz 计数。
std::int64_t decodePts90k(const std::uint8_t* p) {
    return (static_cast<std::int64_t>((p[0] >> 1) & 0x07) << 30) |
           (static_cast<std::int64_t>(p[1]) << 22) |
           (static_cast<std::int64_t>((p[2] >> 1) & 0x7F) << 15) |
           (static_cast<std::int64_t>(p[3]) << 7) |
           static_cast<std::int64_t>(p[4] >> 1);
}

// 90 kHz → 100 ns（1e7 / 9e4 = 1000 / 9；四舍五入）。
std::int64_t pts90kTo100ns(std::int64_t pts) {
    return (pts * 1000 + 4) / 9;
}

// 一帧的 16-bit 交织 PCM（384 每声道，恒 stereo）。
constexpr std::size_t kPcmSamples = static_cast<std::size_t>(kLayer1SamplesPerFrame) * 2u;

class BitReader {
  public:
    BitReader(const std::uint8_t* data, std::size_t bit_start, std::size_t bit_limit)
        : data_(data), pos_(bit_start), limit_(bit_limit) {}

    // 读 n 位（MSB-first）。越界 ⇒ false（不写 *out）。
    bool read(unsigned n, std::uint32_t* out) {
        if (n > 32 || pos_ + n > limit_) return false;
        std::uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i) {
            const std::size_t p = pos_++;
            v = (v << 1) | ((data_[p >> 3] >> (7u - (p & 7u))) & 1u);
        }
        *out = v;
        return true;
    }

  private:
    const std::uint8_t* data_;
    std::size_t pos_;
    std::size_t limit_;
};

// 一条已抽取的音频 PES 流（拼接后的 ES + PES PTS 表）。
struct AudioStream {
    std::uint8_t id = 0;
    std::vector<std::uint8_t> es;
    struct PtsAt {
        std::size_t es_offset = 0;
        std::int64_t pts_90k = 0;
    };
    std::vector<PtsAt> pts;
};

struct PesHeader {
    std::size_t payload = 0;
    std::size_t payload_size = 0;
    bool has_pts = false;
    std::int64_t pts_90k = 0;
};

// 解析 PES 头（MPEG-1 的 0x40/0x20 形态 + MPEG-2 的 0x80 形态）。
// `start`/`end` 是 PES_packet_length 覆盖的范围（不含 6 字节 start code + length）。
bool parsePesHeader(const std::uint8_t* ps, std::size_t start, std::size_t end, PesHeader* out) {
    std::size_t p = start;
    while (p < end && ps[p] == 0xFF) ++p;  // stuffing
    if (p >= end) {
        out->payload = end;
        out->payload_size = 0;
        return true;
    }

    const std::uint8_t c = ps[p];
    std::size_t payload = p;
    if ((c & 0xC0) == 0x40) {
        // MPEG-1 PES：buffer scale + buffer size（2 字节），其后可选 PTS/DTS。
        if (p + 2 >= end) return false;
        const std::uint8_t c2 = ps[p + 2];
        payload = p + 3;
        if ((c2 & 0xE0) == 0x20) {
            if (p + 7 > end) return false;
            out->has_pts = true;
            out->pts_90k = decodePts90k(ps + p + 2);
            payload = p + 7;
            if ((c2 & 0x10) != 0) {  // DTS 也在（跳过）
                if (payload + 5 > end) return false;
                payload += 5;
            }
        }
    } else if ((c & 0xE0) == 0x20) {
        // MPEG-1 PES：PTS 直接跟在 flags 后。
        if (p + 5 > end) return false;
        out->has_pts = true;
        out->pts_90k = decodePts90k(ps + p);
        payload = p + 5;
        if ((c & 0x10) != 0) {
            if (payload + 5 > end) return false;
            payload += 5;
        }
    } else if ((c & 0xC0) == 0x80) {
        // MPEG-2 PES：flags + header_data_length + 可选字段。
        if (p + 2 > end) return false;
        const std::uint8_t flags = c;
        const std::size_t header_len = ps[p + 1];
        payload = p + 2 + header_len;
        if (payload > end) return false;
        if ((flags & 0x80) != 0 && p + 7 <= end) {
            out->has_pts = true;
            out->pts_90k = decodePts90k(ps + p + 2);
        }
    } else if (c == 0x0F) {
        payload = p + 1;  // 无 PTS/DTS
    } else {
        payload = p;  // 不认识的头：按“载荷从这里开始”处理（由上层验证 ES）
    }

    if (payload > end) return false;
    out->payload = payload;
    out->payload_size = end - payload;
    return true;
}

// 从整段 MPEG-PS 抽出所有 0xC0..0xDF 音频 PES 的载荷（按流 id 分组，保持文件顺序）。
bool extractAudioStreams(const std::uint8_t* ps, std::size_t size,
                         std::vector<AudioStream>* out, std::string* err) {
    std::size_t pos = 0;
    while (pos + 4 <= size) {
        pos = findStartCode(ps, size, pos);
        if (pos + 4 > size) break;
        const std::uint8_t id = ps[pos + 3];

        if (id == 0xB9) break;  // program end
        if (id == 0xBA) {       // pack header
            if (pos + 12 > size) break;
            const std::uint8_t top = ps[pos + 4] >> 4;
            if (top == 0x2) {
                pos += 12;  // MPEG-1 pack
            } else if (top == 0x4) {
                if (pos + 14 > size) break;
                const std::size_t stuffing = ps[pos + 13] & 0x07;
                pos += 14 + stuffing;  // MPEG-2 pack
            } else {
                pos += 12;
            }
            continue;
        }

        if (pos + 6 > size) break;
        const std::uint16_t len = readU16(ps + pos + 4);
        if (id == 0xBB || id == 0xBE || id == 0xBF) {  // system header / padding / private 2
            pos += 6 + static_cast<std::size_t>(len);
            continue;
        }
        if (len == 0) {
            // 无界 PES（通常只用于视频）：跳到下一个 start code。
            pos = findStartCode(ps, size, pos + 6);
            continue;
        }

        std::size_t end = pos + 6 + static_cast<std::size_t>(len);
        if (end > size) end = size;

        if (id >= 0xC0 && id <= 0xDF) {
            PesHeader ph;
            if (parsePesHeader(ps, pos + 6, end, &ph) && ph.payload_size > 0) {
                AudioStream* stream = nullptr;
                for (AudioStream& s : *out) {
                    if (s.id == id) {
                        stream = &s;
                        break;
                    }
                }
                if (stream == nullptr) {
                    out->push_back(AudioStream{});
                    stream = &out->back();
                    stream->id = id;
                }
                const std::size_t es_offset = stream->es.size();
                if (ph.has_pts) stream->pts.push_back({es_offset, ph.pts_90k});
                stream->es.insert(stream->es.end(), ps + ph.payload, ps + ph.payload + ph.payload_size);
            }
        }
        pos = end;
    }

    if (out->empty()) {
        setError(err, "MPEG-PS 里没有 0xC0..0xDF 音频 PES");
        return false;
    }
    return true;
}

// 在一条 ES 里找第一个完整 Layer I 帧，并计“连续可解析”的帧数。
bool findFirstFrame(const std::vector<std::uint8_t>& es, std::size_t* first, Header* header,
                    std::size_t* count, std::string* err) {
    std::size_t p = 0;
    Header h;
    while (p + 4 <= es.size()) {
        if (parseHeader(es.data() + p, es.size() - p, &h)) break;
        ++p;
    }
    if (p + 4 > es.size()) {
        setError(err, "没有 MPEG-1 Layer I 帧头（sync）");
        return false;
    }
    if (h.frame_bytes > es.size() - p) {
        setError(err, "首个 Layer I 帧不完整");
        return false;
    }

    std::size_t n = 0;
    std::size_t q = p;
    while (q + 4 <= es.size()) {
        Header fh;
        if (!parseHeader(es.data() + q, es.size() - q, &fh)) break;
        if (fh.frame_bytes > es.size() - q) break;
        if (fh.samplerate != h.samplerate || fh.channels != h.channels) break;
        ++n;
        q += fh.frame_bytes;
    }
    if (n == 0) {
        setError(err, "Layer I 帧序列为空");
        return false;
    }
    *first = p;
    *header = h;
    *count = n;
    return true;
}

}  // namespace

bool parseHeader(const std::uint8_t* data, std::size_t size, Header* out) {
    if (data == nullptr || out == nullptr || size < 4) return false;

    // 11-bit sync + version=11 (MPEG-1) + layer=11 (Layer I)。b1 的 bit0 = protection。
    if (data[0] != 0xFF) return false;
    const std::uint32_t b1 = data[1];
    if ((b1 & 0xE0) != 0xE0) return false;
    const std::uint32_t version = (b1 >> 3) & 0x03;
    const std::uint32_t layer = (b1 >> 1) & 0x03;
    if (version != 3 || layer != 3) return false;

    const std::uint32_t bitrate_index = (data[2] >> 4) & 0x0F;
    const std::uint32_t samplerate_index = (data[2] >> 2) & 0x03;
    if (bitrate_index == 0 || bitrate_index == 15) return false;  // free / reserved
    if (samplerate_index == 3) return false;                      // reserved

    Header h;
    h.version = version;
    h.layer = layer;
    h.has_crc = (b1 & 0x01) == 0;
    h.bitrate_kbps = kBitrateKbps[bitrate_index];
    h.samplerate = kSampleRateTable[samplerate_index];
    h.padding = (data[2] >> 1) & 0x01;
    h.mode = (data[3] >> 6) & 0x03;
    h.mode_ext = (data[3] >> 4) & 0x03;
    h.channels = (h.mode == 3) ? 1u : 2u;
    h.frame_bytes = (12000u * h.bitrate_kbps / h.samplerate + h.padding) * 4u;
    if (h.frame_bytes < 4u || h.frame_bytes > kMaxFrameBytes) return false;
    h.data_bytes = h.frame_bytes - 4u - (h.has_crc ? 2u : 0u);
    if (h.data_bytes == 0) return false;

    *out = h;
    return true;
}

bool probe(const std::uint8_t* ps, std::size_t size, StreamInfo* out, std::string* err) {
    if (err != nullptr) err->clear();
    if (out == nullptr) {
        setError(err, "probe: out 为空");
        return false;
    }
    *out = StreamInfo{};
    if (ps == nullptr || size == 0) {
        setError(err, "probe: 空输入");
        return false;
    }

    std::vector<AudioStream> streams;
    std::string why;
    if (!extractAudioStreams(ps, size, &streams, &why)) {
        setError(err, why);
        return false;
    }

    for (const AudioStream& stream : streams) {
        std::size_t first = 0;
        std::size_t count = 0;
        Header h;
        if (!findFirstFrame(stream.es, &first, &h, &count, &why)) continue;

        StreamInfo info;
        info.stream_id = stream.id;
        info.samplerate = h.samplerate;
        info.channels = h.channels;
        info.bitrate_kbps = h.bitrate_kbps;
        info.frame_bytes = h.frame_bytes;
        info.frame_count = count;
        info.es_bytes = stream.es.size();
        for (const auto& pt : stream.pts) {
            if (pt.es_offset <= first) {
                info.has_first_pts = true;
                info.first_pts_100ns = pts90kTo100ns(pt.pts_90k);
            } else {
                break;
            }
        }
        if (!info.has_first_pts && !stream.pts.empty()) {
            info.has_first_pts = true;
            info.first_pts_100ns = pts90kTo100ns(stream.pts.front().pts_90k);
        }
        *out = info;
        return true;
    }

    setError(err, "MPEG-PS 里没有可解码的 MPEG-1 Layer I 音频流");
    return false;
}

const char* layerName() { return "MPEG-1 Layer I"; }

Decoder::Decoder() = default;

Decoder::~Decoder() { close(); }

void Decoder::resetSynthesis() {
    for (auto& channel : v_) channel.fill(0.0f);
    v_pos_ = 0;
}

void Decoder::resetPlayback() {
    position_ = first_frame_offset_;
    samples_decoded_ = 0;
    ended_ = false;
    bad_reported_ = false;
    skipped_frames_ = 0;
    bad_frames_ = 0;
    resetSynthesis();
}

std::int64_t Decoder::framePts100ns() const {
    if (samplerate_ == 0) return 0;
    return (samples_decoded_ * 10000000LL + static_cast<std::int64_t>(samplerate_) / 2) /
           static_cast<std::int64_t>(samplerate_);
}

bool Decoder::open(const std::uint8_t* ps, std::size_t size, std::string* err) {
    if (err != nullptr) err->clear();
    close();
    if (ps == nullptr || size == 0) {
        setError(err, "open: 空输入");
        return false;
    }

    std::vector<AudioStream> streams;
    std::string why;
    if (!extractAudioStreams(ps, size, &streams, &why)) {
        setError(err, why);
        return false;
    }

    std::string last_err = "没有可解码的 MPEG-1 Layer I 音频流";
    for (AudioStream& stream : streams) {
        std::size_t first = 0;
        std::size_t count = 0;
        Header h;
        if (!findFirstFrame(stream.es, &first, &h, &count, &why)) continue;

        es_ = std::move(stream.es);
        first_frame_offset_ = first;
        position_ = first;
        samples_decoded_ = 0;
        samplerate_ = h.samplerate;
        ended_ = false;
        bad_reported_ = false;
        skipped_frames_ = 0;
        bad_frames_ = 0;
        resetSynthesis();

        std::string decode_err;
        if (!decodeFrameAt(first, h, &decode_err)) {
            last_err = "首个 Layer I 帧解码失败：" + decode_err;
            // 清掉这条流的临时状态，继续看下一条音频流。
            es_.clear();
            pcm_.clear();
            first_frame_offset_ = 0;
            position_ = 0;
            samples_decoded_ = 0;
            samplerate_ = 0;
            resetSynthesis();
            continue;
        }

        StreamInfo info;
        info.stream_id = stream.id;
        info.samplerate = h.samplerate;
        info.channels = h.channels;
        info.bitrate_kbps = h.bitrate_kbps;
        info.frame_bytes = h.frame_bytes;
        info.frame_count = count;
        info.es_bytes = es_.size();
        for (const auto& pt : stream.pts) {
            if (pt.es_offset <= first) {
                info.has_first_pts = true;
                info.first_pts_100ns = pts90kTo100ns(pt.pts_90k);
            } else {
                break;
            }
        }
        if (!info.has_first_pts && !stream.pts.empty()) {
            info.has_first_pts = true;
            info.first_pts_100ns = pts90kTo100ns(stream.pts.front().pts_90k);
        }
        info_ = info;

        // 首帧验证不消费它：回到开头，让 next() 从同一帧开始。
        resetPlayback();
        opened_ = true;
        return true;
    }

    setError(err, last_err);
    close();
    return false;
}

void Decoder::close() {
    opened_ = false;
    es_.clear();
    pcm_.clear();
    first_frame_offset_ = 0;
    position_ = 0;
    samples_decoded_ = 0;
    samplerate_ = 0;
    info_ = StreamInfo{};
    ended_ = false;
    bad_reported_ = false;
    skipped_frames_ = 0;
    bad_frames_ = 0;
    resetSynthesis();
}

void Decoder::rewind() {
    if (!opened_) return;
    resetPlayback();
}

bool Decoder::seek(std::int64_t t_100ns, std::string* err) {
    if (err != nullptr) err->clear();
    if (!opened_) {
        setError(err, "seek: 尚未 open");
        return false;
    }
    resetPlayback();
    if (t_100ns <= 0) return true;

    while (position_ + 4 <= es_.size()) {
        Header h;
        if (!parseHeader(es_.data() + position_, es_.size() - position_, &h)) break;
        if (h.frame_bytes > es_.size() - position_) break;
        if (framePts100ns() >= t_100ns) break;

        std::string decode_err;
        if (!decodeFrameAt(position_, h, &decode_err)) {
            setError(err, decode_err);
            return false;
        }
        position_ += h.frame_bytes;
        samples_decoded_ += static_cast<std::int64_t>(kLayer1SamplesPerFrame);
        ++skipped_frames_;
    }
    return true;
}

bool Decoder::next(PcmFrame* out, bool* ended, std::string* err) {
    if (err != nullptr) err->clear();
    if (ended != nullptr) *ended = false;
    if (out == nullptr) {
        setError(err, "next: out 为空");
        return false;
    }
    if (!opened_) {
        setError(err, "next: 尚未 open");
        return false;
    }
    if (ended_) {
        if (ended != nullptr) *ended = true;
        return false;
    }
    if (position_ + 4 > es_.size()) {
        ended_ = true;
        if (ended != nullptr) *ended = true;
        return false;
    }

    Header h;
    if (!parseHeader(es_.data() + position_, es_.size() - position_, &h)) {
        // 尾部残帧 / 非帧字节：如果后面再也找不到合法帧，按自然结束处理；
        // 若后面仍有合法帧，说明中间有坏帧 ⇒ 报错一次（⛔ 不造声）。
        std::size_t probe_pos = position_ + 1;
        bool later_frame = false;
        while (probe_pos + 4 <= es_.size()) {
            Header fh;
            if (parseHeader(es_.data() + probe_pos, es_.size() - probe_pos, &fh) &&
                fh.frame_bytes <= es_.size() - probe_pos) {
                later_frame = true;
                break;
            }
            ++probe_pos;
        }
        ended_ = true;
        if (!later_frame) {
            if (ended != nullptr) *ended = true;
            return false;
        }
        ++bad_frames_;
        if (!bad_reported_) {
            bad_reported_ = true;
            setError(err, "Layer I 帧头无效（流中间有坏帧）");
        }
        return false;
    }
    if (h.frame_bytes > es_.size() - position_) {
        // 最后一帧被截断：自然结束，不输出半帧。
        ended_ = true;
        if (ended != nullptr) *ended = true;
        return false;
    }

    const std::int64_t pts = framePts100ns();
    std::string decode_err;
    if (!decodeFrameAt(position_, h, &decode_err)) {
        ++bad_frames_;
        ended_ = true;
        if (!bad_reported_) {
            bad_reported_ = true;
            setError(err, decode_err);
        }
        return false;
    }

    out->samples = pcm_.data();
    out->frames = kLayer1SamplesPerFrame;
    out->samplerate = samplerate_;
    out->channels = 2;
    out->pts_100ns = pts;
    out->frame_index =
        static_cast<std::uint64_t>(samples_decoded_ / static_cast<std::int64_t>(kLayer1SamplesPerFrame));
    position_ += h.frame_bytes;
    samples_decoded_ += static_cast<std::int64_t>(kLayer1SamplesPerFrame);
    return true;
}

bool Decoder::decodeFrameAt(std::size_t offset, const Header& header, std::string* err) {
    if (offset > es_.size() || header.frame_bytes > es_.size() - offset) {
        setError(err, "Layer I 帧越界");
        return false;
    }

    const std::uint8_t* frame = es_.data() + offset;
    const std::size_t bit_start = 32u + (header.has_crc ? 16u : 0u);
    BitReader br(frame, bit_start, static_cast<std::size_t>(header.frame_bytes) * 8u);

    auto fail = [&](const char* why) {
        setError(err, why);
        return false;
    };

    const bool mono = header.channels == 1;
    const unsigned bound =
        (header.mode == 1) ? std::min<unsigned>(32u, (header.mode_ext + 1u) * 4u) : 32u;
    int alloc[2][32] = {};
    int sf[2][32] = {};

    if (mono) {
        for (int sb = 0; sb < 32; ++sb) {
            std::uint32_t a = 0;
            if (!br.read(4, &a)) return fail("Layer I 位流在 bit allocation 处越界");
            alloc[0][sb] = alloc[1][sb] = static_cast<int>(a);
        }
        for (int sb = 0; sb < 32; ++sb) {
            if (alloc[0][sb] == 0) continue;
            std::uint32_t s = 0;
            if (!br.read(6, &s)) return fail("Layer I 位流在 scale factor 处越界");
            sf[0][sb] = sf[1][sb] = static_cast<int>(s);
        }
    } else {
        for (unsigned sb = 0; sb < bound; ++sb) {
            for (int ch = 0; ch < 2; ++ch) {
                std::uint32_t a = 0;
                if (!br.read(4, &a)) return fail("Layer I 位流在 bit allocation 处越界");
                alloc[ch][sb] = static_cast<int>(a);
            }
        }
        for (unsigned sb = bound; sb < 32; ++sb) {
            std::uint32_t a = 0;
            if (!br.read(4, &a)) return fail("Layer I 位流在 bit allocation 处越界");
            alloc[0][sb] = alloc[1][sb] = static_cast<int>(a);
        }
        for (unsigned sb = 0; sb < bound; ++sb) {
            for (int ch = 0; ch < 2; ++ch) {
                if (alloc[ch][sb] == 0) continue;
                std::uint32_t s = 0;
                if (!br.read(6, &s)) return fail("Layer I 位流在 scale factor 处越界");
                sf[ch][sb] = static_cast<int>(s);
            }
        }
        for (unsigned sb = bound; sb < 32; ++sb) {
            if (alloc[0][sb] == 0) continue;
            std::uint32_t s = 0;
            if (!br.read(6, &s)) return fail("Layer I 位流在 scale factor 处越界");
            sf[0][sb] = static_cast<int>(s);
            if (!br.read(6, &s)) return fail("Layer I 位流在 scale factor 处越界");
            sf[1][sb] = static_cast<int>(s);
        }
    }

    pcm_.resize(kPcmSamples);
    int sample[2][32][3] = {};
    const int read_channels = mono ? 1 : 2;

    for (std::uint32_t block = 0; block < 12; ++block) {
        std::memset(sample, 0, sizeof(sample));

        for (unsigned sb = 0; sb < bound; ++sb) {
            for (int ch = 0; ch < read_channels; ++ch) {
                const int a = alloc[ch][sb];
                if (a == 0) continue;
                const int bits = a + 1;
                std::uint32_t mant = 0;
                if (!br.read(static_cast<unsigned>(bits), &mant)) {
                    return fail("Layer I 位流在样本区越界（帧被截断）");
                }
                const std::int64_t val =
                    static_cast<std::int64_t>(mant) - (1LL << (bits - 1)) + 1;
                const double frac = static_cast<double>(val) * 2.0 * scaleFactor(sf[ch][sb]) /
                                    static_cast<double>((1u << bits) - 1u);
                sample[ch][sb][0] = static_cast<int>(std::llround(frac * 32768.0));
            }
        }
        for (unsigned sb = bound; sb < 32; ++sb) {
            const int a = alloc[0][sb];
            if (a == 0) continue;
            const int bits = a + 1;
            std::uint32_t mant = 0;
            if (!br.read(static_cast<unsigned>(bits), &mant)) {
                return fail("Layer I 位流在样本区越界（帧被截断）");
            }
            const std::int64_t val =
                static_cast<std::int64_t>(mant) - (1LL << (bits - 1)) + 1;
            for (int ch = 0; ch < 2; ++ch) {
                const double frac = static_cast<double>(val) * 2.0 * scaleFactor(sf[ch][sb]) /
                                    static_cast<double>((1u << bits) - 1u);
                sample[ch][sb][0] = static_cast<int>(std::llround(frac * 32768.0));
            }
        }
        if (mono) {
            for (int sb = 0; sb < 32; ++sb) sample[1][sb][0] = sample[0][sb][0];
        }
        synthesize(sample, block * 32u);
    }
    return true;
}

void Decoder::synthesize(const int sample[2][32][3], std::uint32_t frame_offset) {
    v_pos_ = (v_pos_ - 64u) & 1023u;
    const auto& cos = cosMatrix();

    for (int ch = 0; ch < 2; ++ch) {
        float* V = v_[static_cast<std::size_t>(ch)].data();

        // 32→64 矩阵（ISO 11172-3 的 matrixing；与 pl_mpeg 的 idct36 数值等价）。
        for (int i = 0; i < 64; ++i) {
            float acc = 0.0f;
            for (int k = 0; k < 32; ++k) {
                acc += cos[static_cast<std::size_t>(i)][static_cast<std::size_t>(k)] *
                       static_cast<float>(sample[ch][k][0]);
            }
            V[(v_pos_ + static_cast<std::uint32_t>(i)) & 1023u] = acc;
        }

        // 512 窗（与 pl_mpeg 的窗循环逐项相同；D[index] = window[index & 511]）。
        float U[32] = {};
        int d = 512 - static_cast<int>(v_pos_ >> 1);
        int v = static_cast<int>((v_pos_ % 128u) >> 1);
        while (v < 1024) {
            for (int i = 0; i < 32; ++i) {
                U[i] += kSynthesisWindow[static_cast<std::size_t>((d + i) & 511)] * V[v + i];
            }
            v += 128;
            d += 64;
        }
        d -= 480;
        v = (96 + 1024) - v;
        while (v < 1024) {
            for (int i = 0; i < 32; ++i) {
                U[i] += kSynthesisWindow[static_cast<std::size_t>((d + i) & 511)] * V[v + i];
            }
            v += 128;
            d += 64;
        }

        for (int j = 0; j < 32; ++j) {
            float value = U[j] / -1090519040.0f;
            if (value > 1.0f) {
                value = 1.0f;
            } else if (value < -1.0f) {
                value = -1.0f;
            }
            pcm_[(static_cast<std::size_t>(frame_offset) + static_cast<std::size_t>(j)) * 2u +
                 static_cast<std::size_t>(ch)] =
                static_cast<std::int16_t>(std::lround(value * 32767.0f));
        }
    }
}

}  // namespace age::runtime::video::layer1
