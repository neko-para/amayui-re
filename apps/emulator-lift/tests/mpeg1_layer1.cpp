// emulator-lift · MPEG-1 Layer I（MP1）解码夹具
//
// 判据（红了意味着什么）：
//   ① 帧头解析：MPEG-1 / Layer I / 合法 bitrate+samplerate / 帧长 = (12·br/sr+pad)·4；
//      Layer II/III、MPEG-2、free format、保留值 ⇒ **必须拒绝**（⛔ 不蒙混）；
//   ② MPEG-PS 抽取：`0xC0` PES 的载荷按文件顺序拼接（跨 PES 边界的帧也要拼对）；
//   ③ 合成帧：反量化 + 512 窗合成出 **384 个每声道样本 × 2 声道**、44.1 kHz、非零；
//      rewind/seek 之后能重放；
//   ④ **不静默造声**：位流越界 / 截断帧 ⇒ open/next false + err（⛔ 不输出半帧/假样本）；
//   ⑤ 真实 `MVS125.MPG`（安装树 `SYS4INI.BIN` 的 ALF 索引里）：44100 Hz / 每帧 384 /
//      总帧数与 probe 一致 / 样本非零。缺安装树 ⇒ `LIFT_SKIP(77)`（⛔ 不假绿）。
//
// ★ 为什么 `MVS125.MPG` 从 ALF 读：游戏把影片放在 `DATA*.ALF`（不是松散文件）；
//   `SYS4INI.BIN` 的索引给出 archive/offset/length。这里复用测试侧最小 ALF 读者
//   （先例 `tests/gdi_font_fallback.cpp`），LZSS 复用生产实现 `lift::lzssDecode`。
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "check.h"
#include "runtime/native_overrides.h"
#include "runtime/video/mpeg1_layer1.h"

namespace {

using lift::video::layer1::Decoder;
using lift::video::layer1::Header;
using lift::video::layer1::PcmFrame;
using lift::video::layer1::StreamInfo;

constexpr std::uint32_t kFrameBytes = 208;

// 小端 / 大端无关的位写入器（MSB-first；MPEG 位流顺序）。
class BitWriter {
  public:
    void put(std::uint32_t value, unsigned bits) {
        for (int i = static_cast<int>(bits) - 1; i >= 0; --i) {
            if ((bit_pos_ & 7u) == 0) data_.push_back(0);
            const std::uint8_t bit = static_cast<std::uint8_t>((value >> i) & 1u);
            data_.back() |= static_cast<std::uint8_t>(bit << (7u - (bit_pos_ & 7u)));
            ++bit_pos_;
        }
    }
    std::vector<std::uint8_t>& data() { return data_; }
    std::size_t bits() const { return bit_pos_; }

  private:
    std::vector<std::uint8_t> data_;
    std::size_t bit_pos_ = 0;
};

// 造一个合法 Layer I 帧：stereo / 44.1 kHz / 192 kbps / 无 CRC。
// `alloc0` 是 band 0 的 4-bit allocation（0 = 静音）；`sf` 是 band 0 的 6-bit scale factor；
// `mant0/mant1` 是 12 个 granule 的样本码。其余子带不分配（0），剩余字节补 0（ancillary）。
std::vector<std::uint8_t> makeLayer1Frame(std::uint32_t alloc0, std::uint32_t sf, std::uint32_t mant0,
                                          std::uint32_t mant1) {
    BitWriter bw;
    // 先写 4 字节帧头：FF FF 60 00（MPEG-1 / Layer I / 无 CRC / 192 kbps / 44.1 kHz / stereo）。
    bw.put(0xFFu, 8);
    bw.put(0xFFu, 8);
    bw.put(0x60u, 8);
    bw.put(0x00u, 8);

    // 32 子带 × 2 声道 × 4-bit allocation（band 0 有分配，其余 0）。
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) {
            bw.put((sb == 0) ? alloc0 : 0u, 4);
        }
    }
    // 已分配子带的 6-bit scale factor（每声道一个）。
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) {
            if (sb == 0 && alloc0 != 0) bw.put(sf, 6);
        }
    }
    // 12 个 granule × band 0 两个声道 × (alloc+1) bit。
    const unsigned sample_bits = alloc0 + 1;
    for (std::uint32_t g = 0; g < 12; ++g) {
        if (alloc0 != 0) {
            bw.put(mant0 & ((1u << sample_bits) - 1u), sample_bits);
            bw.put(mant1 & ((1u << sample_bits) - 1u), sample_bits);
        }
    }

    std::vector<std::uint8_t> frame = bw.data();
    frame.resize(kFrameBytes, 0);  // 帧长固定 208 B；ancillary 补 0
    return frame;
}

// 造一个“分配 16 bit × 全子带”的坏帧：合法头，但样本区必然越界（用于“不造声”判据）。
std::vector<std::uint8_t> makeUnderflowFrame() {
    BitWriter bw;
    bw.put(0xFFu, 8);
    bw.put(0xFFu, 8);
    bw.put(0x60u, 8);
    bw.put(0x00u, 8);
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) bw.put(15u, 4);  // allocation 15 ⇒ 16 bit/sample
    }
    for (std::uint32_t sb = 0; sb < 32; ++sb) {
        for (std::uint32_t ch = 0; ch < 2; ++ch) bw.put(0u, 6);  // scale factor
    }
    // 故意不写样本位：204 B 的数据区远不够 12×64×16 bit ⇒ 解码必须失败。
    std::vector<std::uint8_t> frame = bw.data();
    frame.resize(kFrameBytes, 0);
    return frame;
}

// 最小 MPEG-PS：pack + system header + 一个视频 packet（可带/不带 sequence header）+
// 若干 0xC0 音频 PES + end code。`audio_chunks` 会被切成多个 PES（测跨 PES 拼接）。
std::vector<std::uint8_t> makePs(const std::vector<std::vector<std::uint8_t>>& audio_chunks,
                                 bool with_sequence_header) {
    std::vector<std::uint8_t> b = {0x00, 0x00, 0x01, 0xBA, 0x21, 0x00, 0x01,
                                   0x00, 0x03, 0x80, 0x0A, 0xBF};
    const std::uint8_t sys[] = {0x00, 0x00, 0x01, 0xBB, 0x00, 0x0C, 0x80, 0x0A, 0xBF,
                                0x04, 0xE1, 0xFF, 0xE0, 0xE0, 0xDD, 0xC0, 0xC0, 0x20};
    b.insert(b.end(), std::begin(sys), std::end(sys));

    // 视频 packet：PES 头 + sequence header（120×120 / 30fps），后面补 0 让 pl_mpeg 有探测窗口。
    const std::uint8_t seq[] = {0x00, 0x00, 0x01, 0xB3, 0x07, 0x80, 0x78, 0x15,
                                0x00, 0x00, 0x20, 0x00};
    const std::uint8_t pes[] = {0x60, 0xDD, 0x31, 0x00, 0x03, 0x12, 0xE9,
                                0x11, 0x00, 0x01, 0xFB, 0x79};
    std::vector<std::uint8_t> payload;
    payload.insert(payload.end(), std::begin(pes), std::end(pes));
    if (with_sequence_header) {
        payload.insert(payload.end(), std::begin(seq), std::end(seq));
    } else {
        payload.insert(payload.end(), sizeof(seq), 0);
    }
    payload.resize(payload.size() + 4096, 0);
    const auto vlen = static_cast<std::uint32_t>(payload.size());
    const std::uint8_t vh[] = {0x00, 0x00, 0x01, 0xE0, static_cast<std::uint8_t>(vlen >> 8),
                               static_cast<std::uint8_t>(vlen & 0xFF)};
    b.insert(b.end(), std::begin(vh), std::end(vh));
    b.insert(b.end(), payload.begin(), payload.end());

    // 音频 PES：MPEG-1 PES 头（与 MVS125 同形：40 20 21 + 5 字节 PTS）。
    for (const auto& chunk : audio_chunks) {
        const std::size_t pes_len = 7 + chunk.size();
        b.push_back(0x00);
        b.push_back(0x00);
        b.push_back(0x01);
        b.push_back(0xC0);
        b.push_back(static_cast<std::uint8_t>((pes_len >> 8) & 0xFF));
        b.push_back(static_cast<std::uint8_t>(pes_len & 0xFF));
        const std::uint8_t ph[] = {0x40, 0x20, 0x21, 0x00, 0x03, 0x12, 0xE9};
        b.insert(b.end(), std::begin(ph), std::end(ph));
        b.insert(b.end(), chunk.begin(), chunk.end());
    }

    const std::uint8_t end[] = {0x00, 0x00, 0x01, 0xB9};
    b.insert(b.end(), std::begin(end), std::end(end));
    return b;
}

std::vector<std::uint8_t> makePsWithFrame(const std::vector<std::uint8_t>& frame) {
    return makePs({frame}, true);
}

// ---------------------------------------------------------------------------------------
// ① 帧头解析
// ---------------------------------------------------------------------------------------
void testHeaderParse() {
    lift_test::g_current_case = "header/parse";
    const std::uint8_t valid[] = {0xFF, 0xFF, 0x60, 0x00};
    Header h;
    LIFT_CHECK(lift::video::layer1::parseHeader(valid, sizeof(valid), &h));
    LIFT_CHECK_EQ_U32(h.version, 3u);
    LIFT_CHECK_EQ_U32(h.layer, 3u);
    LIFT_CHECK(!h.has_crc);
    LIFT_CHECK_EQ_U32(h.bitrate_kbps, 192u);
    LIFT_CHECK_EQ_U32(h.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(h.channels, 2u);
    LIFT_CHECK_EQ_U32(h.frame_bytes, 208u);
    LIFT_CHECK_EQ_U32(h.data_bytes, 204u);

    // 有 CRC（protection bit = 0）：帧长不变，数据区少 2 B。
    const std::uint8_t crc[] = {0xFF, 0xFE, 0x60, 0x00};
    LIFT_CHECK(lift::video::layer1::parseHeader(crc, sizeof(crc), &h));
    LIFT_CHECK(h.has_crc);
    LIFT_CHECK_EQ_U32(h.frame_bytes, 208u);
    LIFT_CHECK_EQ_U32(h.data_bytes, 202u);

    // mono（mode = 3）。
    const std::uint8_t mono[] = {0xFF, 0xFF, 0x60, 0xC0};
    LIFT_CHECK(lift::video::layer1::parseHeader(mono, sizeof(mono), &h));
    LIFT_CHECK_EQ_U32(h.channels, 1u);
    LIFT_CHECK_EQ_U32(h.mode, 3u);

    // padding bit：帧长 +4 B。
    const std::uint8_t padded[] = {0xFF, 0xFF, 0x62, 0x00};  // b2 bit1 = padding
    LIFT_CHECK(lift::video::layer1::parseHeader(padded, sizeof(padded), &h));
    LIFT_CHECK_EQ_U32(h.padding, 1u);
    LIFT_CHECK_EQ_U32(h.frame_bytes, 212u);
}

// ---------------------------------------------------------------------------------------
// ② 拒绝不是 MPEG-1 Layer I 的头
// ---------------------------------------------------------------------------------------
void testHeaderReject() {
    lift_test::g_current_case = "header/reject";
    Header h;
    LIFT_CHECK(!lift::video::layer1::parseHeader(nullptr, 0, &h));
    const std::uint8_t shortbuf[] = {0xFF, 0xFF, 0x60};
    LIFT_CHECK(!lift::video::layer1::parseHeader(shortbuf, sizeof(shortbuf), &h));

    struct Case {
        const char* why;
        std::uint8_t bytes[4];
    };
    const Case cases[] = {
        {"layer-II", {0xFF, 0xFD, 0x60, 0x00}},
        {"layer-III", {0xFF, 0xFB, 0x60, 0x00}},
        {"mpeg-2", {0xFF, 0xF7, 0x60, 0x00}},
        {"free-bitrate", {0xFF, 0xFF, 0x00, 0x00}},
        {"reserved-bitrate", {0xFF, 0xFF, 0xF0, 0x00}},
        {"reserved-samplerate", {0xFF, 0xFF, 0x6C, 0x00}},
        {"bad-sync", {0xFE, 0xFF, 0x60, 0x00}},
    };
    for (const Case& c : cases) {
        LIFT_CHECK(!lift::video::layer1::parseHeader(c.bytes, sizeof(c.bytes), &h));
        (void)c.why;
    }
}

// ---------------------------------------------------------------------------------------
// ③ 合成帧：探测 + 解码 + 输出契约
// ---------------------------------------------------------------------------------------
void testSyntheticFrame() {
    lift_test::g_current_case = "frame/synthetic";
    const std::vector<std::uint8_t> frame = makeLayer1Frame(1, 0, 2, 0);
    const std::vector<std::uint8_t> ps = makePsWithFrame(frame);

    StreamInfo info;
    std::string err = "stale";
    LIFT_CHECK(lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_U32(info.stream_id, 0xC0u);
    LIFT_CHECK_EQ_U32(info.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(info.channels, 2u);
    LIFT_CHECK_EQ_U32(info.bitrate_kbps, 192u);
    LIFT_CHECK_EQ_U32(info.frame_bytes, 208u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(info.frame_count), 1u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(info.es_bytes), 208u);
    LIFT_CHECK(info.has_first_pts);

    Decoder decoder;
    LIFT_CHECK(decoder.open(ps.data(), ps.size(), &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_U32(decoder.info().samplerate, 44100u);
    LIFT_CHECK_EQ_U32(decoder.info().channels, 2u);
    LIFT_CHECK_EQ_U32(decoder.info().frame_count, 1u);

    PcmFrame pcm;
    bool ended = false;
    LIFT_CHECK(decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK(!ended);
    LIFT_CHECK(pcm.samples != nullptr);
    LIFT_CHECK_EQ_U32(pcm.frames, 384u);
    LIFT_CHECK_EQ_U32(pcm.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(pcm.channels, 2u);
    LIFT_CHECK_EQ_I64(pcm.pts_100ns, 0);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(pcm.frame_index), 0u);

    std::size_t nonzero = 0;
    bool stereo_differ = false;
    for (std::uint32_t i = 0; i < pcm.frames; ++i) {
        const std::int16_t l = pcm.samples[static_cast<std::size_t>(i) * 2];
        const std::int16_t r = pcm.samples[static_cast<std::size_t>(i) * 2 + 1];
        if (l != 0 || r != 0) ++nonzero;
        if (l != r) stereo_differ = true;
    }
    LIFT_CHECK(nonzero > 0);
    LIFT_CHECK(stereo_differ);  // 两个声道用了不同的样本码 ⇒ 不是“单声道冒充 stereo”

    // 只有 1 帧：下一次 ⇒ 到结尾（只报一次）。
    LIFT_CHECK(!decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(ended);
    LIFT_CHECK(err.empty());
    LIFT_CHECK(!decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(ended);
    LIFT_CHECK(err.empty());

    // rewind / seek 后能重放。
    decoder.rewind();
    ended = false;
    LIFT_CHECK(decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_U32(pcm.frames, 384u);

    LIFT_CHECK(decoder.seek(0, &err));
    LIFT_CHECK(err.empty());
    ended = false;
    LIFT_CHECK(decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_U32(pcm.frames, 384u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(pcm.frame_index), 0u);
}

// ---------------------------------------------------------------------------------------
// ③' 跨 PES 边界的帧：PES 载荷拼接
// ---------------------------------------------------------------------------------------
void testPesConcatenation() {
    lift_test::g_current_case = "pes/concatenate";
    const std::vector<std::uint8_t> frame = makeLayer1Frame(1, 0, 2, 0);
    // 把同一帧切成两个 PES（100 + 108 字节）；拼起来才是完整帧。
    const std::vector<std::uint8_t> part1(frame.begin(), frame.begin() + 100);
    const std::vector<std::uint8_t> part2(frame.begin() + 100, frame.end());
    const std::vector<std::uint8_t> ps = makePs({part1, part2}, true);

    StreamInfo info;
    std::string err;
    LIFT_CHECK(lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
    LIFT_CHECK_EQ_U32(info.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(info.frame_count), 1u);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(info.es_bytes), 208u);

    Decoder decoder;
    LIFT_CHECK(decoder.open(ps.data(), ps.size(), &err));
    PcmFrame pcm;
    bool ended = false;
    LIFT_CHECK(decoder.next(&pcm, &ended, &err));
    LIFT_CHECK_EQ_U32(pcm.frames, 384u);
}

// ---------------------------------------------------------------------------------------
// ④ 不静默造声：坏帧 / 截断 / 非 Layer I / 没有音频 PES
// ---------------------------------------------------------------------------------------
void testNoFabrication() {
    lift_test::g_current_case = "frame/no-fabrication";
    std::string err;

    // 位流越界：合法头 + 全子带 16-bit allocation，但数据区不够。
    {
        const std::vector<std::uint8_t> bad = makeUnderflowFrame();
        const std::vector<std::uint8_t> ps = makePsWithFrame(bad);
        StreamInfo info;
        LIFT_CHECK(lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
        Decoder decoder;
        err = "stale";
        LIFT_CHECK(!decoder.open(ps.data(), ps.size(), &err));
        LIFT_CHECK(!err.empty());
    }

    // 截断帧（只有头 + 96 字节）：首帧不完整 ⇒ probe/open 都必须拒绝。
    {
        std::vector<std::uint8_t> truncated = makeLayer1Frame(1, 0, 2, 0);
        truncated.resize(100);
        const std::vector<std::uint8_t> ps = makePsWithFrame(truncated);
        StreamInfo info;
        err = "stale";
        LIFT_CHECK(!lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
        LIFT_CHECK(!err.empty());
        Decoder decoder;
        err = "stale";
        LIFT_CHECK(!decoder.open(ps.data(), ps.size(), &err));
        LIFT_CHECK(!err.empty());
    }

    // MPEG-PS 里没有音频 PES。
    {
        const std::vector<std::uint8_t> ps = makePs({}, true);
        StreamInfo info;
        err = "stale";
        LIFT_CHECK(!lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
        LIFT_CHECK(!err.empty());
    }

    // 0xC0 里是 Layer II 头（FF FD）：必须拒绝（⛔ 不把 Layer II 当 Layer I 解）。
    {
        std::vector<std::uint8_t> layer2(208, 0);
        layer2[0] = 0xFF;
        layer2[1] = 0xFD;
        layer2[2] = 0x60;
        const std::vector<std::uint8_t> ps = makePsWithFrame(layer2);
        StreamInfo info;
        err = "stale";
        LIFT_CHECK(!lift::video::layer1::probe(ps.data(), ps.size(), &info, &err));
        LIFT_CHECK(!err.empty());
    }

    // 垃圾空输入。
    {
        StreamInfo info;
        err = "stale";
        LIFT_CHECK(!lift::video::layer1::probe(nullptr, 0, &info, &err));
        LIFT_CHECK(!err.empty());
        Decoder decoder;
        err = "stale";
        LIFT_CHECK(!decoder.open(nullptr, 0, &err));
        LIFT_CHECK(!err.empty());
        PcmFrame pcm;
        bool ended = false;
        err = "stale";
        LIFT_CHECK(!decoder.next(&pcm, &ended, &err));
        LIFT_CHECK(!err.empty());
    }
}

// ---------------------------------------------------------------------------------------
// ⑤ 真实 MVS125.MPG（安装树 ALF）—— 缺资产 ⇒ LIFT_SKIP(77)
// ---------------------------------------------------------------------------------------
namespace fs = std::filesystem;

std::uint32_t rd32(const std::vector<std::uint8_t>& b, std::size_t off) {
    if (off + 4 > b.size()) return 0;
    return static_cast<std::uint32_t>(b[off]) | (static_cast<std::uint32_t>(b[off + 1]) << 8) |
           (static_cast<std::uint32_t>(b[off + 2]) << 16) |
           (static_cast<std::uint32_t>(b[off + 3]) << 24);
}

std::string fixedName(const std::vector<std::uint8_t>& b, std::size_t off, std::size_t len) {
    std::string out;
    for (std::size_t i = 0; i < len && off + i < b.size() && b[off + i] != 0; ++i) {
        out.push_back(static_cast<char>(b[off + i]));
    }
    return out;
}

bool readWholeFile(const fs::path& path, std::vector<std::uint8_t>* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0) return false;
    in.seekg(0, std::ios::beg);
    out->resize(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(out->data()), size);
    return static_cast<bool>(in);
}

struct AlfEntry {
    std::string name;
    std::uint32_t archive_index = 0;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

// 只读 SYS4INI.BIN 的 ALF 索引（S4 系：`S?IC` 头 300 B / `S?AC` 头 268 B；先例 gdi_font_fallback）。
bool readSys4IniIndex(const std::vector<std::uint8_t>& index, std::vector<std::string>* archives,
                      std::vector<AlfEntry>* entries, std::string* err) {
    if (index.size() < 312) {
        *err = "索引文件太短";
        return false;
    }
    const std::string sig(reinterpret_cast<const char*>(index.data()), 4);
    std::size_t section_pos = 0;
    if (sig == "S3IC" || sig == "S4IC") {
        section_pos = 300;
    } else if (sig == "S3AC" || sig == "S4AC") {
        section_pos = 268;
    } else {
        *err = "不是 S4 系 ALF 索引（前 4 字节 = \"" + sig + "\"）";
        return false;
    }
    if (section_pos + 12 > index.size()) {
        *err = "段头越界";
        return false;
    }
    const std::uint32_t original_length = rd32(index, section_pos + 0);
    const std::uint32_t packed_length = rd32(index, section_pos + 8);
    if (original_length == 0 || packed_length == 0 ||
        section_pos + 12 + packed_length > index.size()) {
        *err = "段长度自相矛盾";
        return false;
    }
    std::vector<std::uint8_t> toc(original_length, 0);
    std::uint8_t ring[4096] = {};
    if (!lift::lzssDecode(index.data() + section_pos + 12, packed_length, toc.data(), original_length,
                          ring)) {
        *err = "目录区 LZSS 解压失败";
        return false;
    }
    const std::uint32_t archive_count = rd32(toc, 0);
    std::size_t off = 4;
    if (archive_count > 64) {
        *err = "archive_count 不合理";
        return false;
    }
    for (std::uint32_t i = 0; i < archive_count; ++i, off += 256) {
        if (off + 256 > toc.size()) {
            *err = "归档名表越界";
            return false;
        }
        archives->push_back(fixedName(toc, off, 256));
    }
    if (off > toc.size()) {
        *err = "目录区太短";
        return false;
    }
    const std::uint32_t file_count = rd32(toc, off);
    off += 4;
    if (static_cast<std::size_t>(file_count) > (toc.size() - off) / 80) {
        *err = "文件条目表越界";
        return false;
    }
    for (std::uint32_t i = 0; i < file_count; ++i, off += 80) {
        AlfEntry entry;
        entry.name = fixedName(toc, off, 64);
        entry.archive_index = rd32(toc, off + 64);
        entry.offset = rd32(toc, off + 72);
        entry.length = rd32(toc, off + 76);
        entries->push_back(entry);
    }
    return true;
}

bool readArchiveMember(const fs::path& archive, std::uint32_t offset, std::uint32_t length,
                       std::vector<std::uint8_t>* out) {
    std::ifstream in(archive, std::ios::binary);
    if (!in) return false;
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in) return false;
    out->resize(length);
    in.read(reinterpret_cast<char*>(out->data()), length);
    return static_cast<bool>(in);
}

bool loadMvs125(const fs::path& game_dir, std::vector<std::uint8_t>* movie, std::string* why) {
    const fs::path index_path = game_dir / "SYS4INI.BIN";
    std::vector<std::uint8_t> index;
    if (!readWholeFile(index_path, &index)) {
        *why = "安装树里没有可读的 SYS4INI.BIN（" + index_path.string() + "）";
        return false;
    }
    std::vector<std::string> archives;
    std::vector<AlfEntry> entries;
    if (!readSys4IniIndex(index, &archives, &entries, why)) return false;
    const AlfEntry* hit = nullptr;
    for (const AlfEntry& e : entries) {
        if (e.name == "MVS125.MPG") {
            hit = &e;
            break;
        }
    }
    if (hit == nullptr) {
        *why = "SYS4INI.BIN 的 ALF 索引里没有 MVS125.MPG";
        return false;
    }
    if (hit->archive_index >= archives.size()) {
        *why = "MVS125.MPG 的 archiveIndex 越界";
        return false;
    }
    const fs::path arc_path = game_dir / archives[hit->archive_index];
    if (!readArchiveMember(arc_path, hit->offset, hit->length, movie)) {
        *why = "读不出 ALF 成员：" + arc_path.string();
        return false;
    }
    return true;
}

int testRealMvs125(const fs::path& game_dir) {
    lift_test::g_current_case = "assets/mvs125";
    std::vector<std::uint8_t> movie;
    std::string why;
    if (!loadMvs125(game_dir, &movie, &why)) {
        LIFT_SKIP(why.c_str());
    }
    LIFT_CHECK(!movie.empty());

    StreamInfo info;
    std::string err;
    LIFT_CHECK(lift::video::layer1::probe(movie.data(), movie.size(), &info, &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_U32(info.stream_id, 0xC0u);
    LIFT_CHECK_EQ_U32(info.samplerate, 44100u);
    LIFT_CHECK_EQ_U32(info.channels, 2u);
    LIFT_CHECK_EQ_U32(info.bitrate_kbps, 192u);
    LIFT_CHECK_EQ_U32(info.frame_bytes, 208u);
    LIFT_CHECK(info.frame_count >= 70);  // 0.63 s ≈ 72 帧；只做量级判据（不背具体字节数）
    LIFT_CHECK(info.es_bytes >= info.frame_count * info.frame_bytes);
    LIFT_CHECK(info.has_first_pts);

    Decoder decoder;
    LIFT_CHECK(decoder.open(movie.data(), movie.size(), &err));
    LIFT_CHECK(err.empty());
    LIFT_CHECK_EQ_U32(decoder.info().samplerate, 44100u);

    std::uint32_t frames = 0;
    std::size_t nonzero = 0;
    std::int32_t peak = 0;
    PcmFrame pcm;
    bool ended = false;
    while (decoder.next(&pcm, &ended, &err)) {
        LIFT_CHECK(err.empty());
        LIFT_CHECK_EQ_U32(pcm.frames, 384u);
        LIFT_CHECK_EQ_U32(pcm.samplerate, 44100u);
        LIFT_CHECK_EQ_U32(pcm.channels, 2u);
        LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(pcm.frame_index), frames);
        for (std::uint32_t i = 0; i < pcm.frames * 2u; ++i) {
            const std::int32_t v = pcm.samples[i];
            if (v != 0) ++nonzero;
            if (v > peak) peak = v;
            if (-v > peak) peak = -v;
        }
        ++frames;
    }
    LIFT_CHECK(ended);
    LIFT_CHECK(err.empty());  // 自然结束不是错误
    LIFT_CHECK(frames >= 70);
    LIFT_CHECK_EQ_U32(frames, static_cast<std::uint32_t>(decoder.info().frame_count));
    LIFT_CHECK(nonzero > 0);
    LIFT_CHECK(peak > 1000);  // 真实 SE 不是静音；只做量级判据

    // rewind 后能从头重放同一帧数。
    decoder.rewind();
    ended = false;
    LIFT_CHECK(decoder.next(&pcm, &ended, &err));
    LIFT_CHECK(!ended);
    LIFT_CHECK_EQ_U32(pcm.frames, 384u);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace lift_test;

    testHeaderParse();
    testHeaderReject();
    testSyntheticFrame();
    testPesConcatenation();
    testNoFabrication();

    // `--assets <dir>`：真安装树（MVS125.MPG 在 ALF 里）。缺资产 ⇒ LIFT_SKIP(77)。
    fs::path game_dir;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
            game_dir = fs::path(argv[++i]);
        }
    }
    if (!game_dir.empty()) {
        const int rc = testRealMvs125(game_dir);
        if (rc != 0) return rc;  // LIFT_SKIP(77) / 之前已有失败(1)
    }

    return finish("mpeg1-layer1");
}
