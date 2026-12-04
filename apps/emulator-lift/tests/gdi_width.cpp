// emulator-lift · GDI `lfWidth` 的完整语义（真实 Amayui CN；assets 档）
//
// 判据（红了意味着什么；缺字体文件 ⇒ `LIFT_SKIP` → 77，⛔ 不假绿）：
//   ① **`tmAveCharWidth` = OS/2 平均宽**：Amayui CN regular @30px = **19**，且 ≠ 'M' 的 advance（27）。
//      红了 ⇒ 有人把 GDI 平均宽退回 `'M'`（引擎会据此把 `lfWidth` 推成 -28，字距错位）。
//   ② **`lfWidth == 0` = 自然宽度**：advance 30、字形位图与 `FontEngine::glyph` **逐字节相同**。
//   ③ **`lfWidth` 按 GDI 语义横向缩放**（advance / 黑框 / origin / 位图一起）：
//        -19 ⇒ 30（中性）、-20 ⇒ **31**、-10 ⇒ **16**（19.2 分母 + 四舍五入，⛔ 不是 floor 的 15）。
//      `GetGlyphOutlineA` 的 `gmCellIncX` / `gmBlackBoxX` / `gmptGlyphOrigin.x`、
//      `GetTextExtentPoint32A` 的宽、`TextOutA` 的推进、`gdiDrawText` 的 advance **同源**（`gdiGlyph`）。
//   ④ **`GetTextMetricsA.tmAveCharWidth = |lfWidth|`**（≠ 0 时）；`tmMaxCharWidth` 按同一比例缩放；
//      `tmHeight / tmAscent` 不动（纵向不缩放）。
//   ⑤ 正负 `lfWidth` 同值；缩放是确定的（同一字形两次结果逐字节相同）。
//   ★ 真机读数出处：`.tmp/plugin-adv-overlay/measure_gdi2.exe`（Amayui CN、lfHeight=-30、weight normal）。
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "runtime/font.h"
#include "interp/machine.h"
#include "win32-shim/register.h"

namespace {

constexpr std::uint32_t kCode = 0x00401000u;
constexpr std::uint32_t kLogFont0 = 0x00402000u;   // lfWidth = 0
constexpr std::uint32_t kLogFont19 = 0x00402040u;  // lfWidth = -19
constexpr std::uint32_t kLogFont20 = 0x00402080u;  // lfWidth = -20
constexpr std::uint32_t kMat = 0x00402100u;
constexpr std::uint32_t kText = 0x00402120u;  // CP932「漢」
constexpr std::uint32_t kDisplay = 0x00402140u;
constexpr std::uint32_t kTm[3] = {0x00402200u, 0x00402240u, 0x00402280u};
constexpr std::uint32_t kGm[3] = {0x00402300u, 0x00402340u, 0x00402380u};
constexpr std::uint32_t kSize[3] = {0x00402400u, 0x00402440u, 0x00402480u};
constexpr std::uint32_t kHdc = 0x00403000u;
constexpr std::uint32_t kFont[3] = {0x00403004u, 0x00403008u, 0x0040300Cu};
constexpr std::uint32_t kOldObject = 0x00403010u;
constexpr std::uint32_t kStubBase = 0x7FF80000u;
constexpr std::uint32_t kSentinel = 0xFFFFFFFFu;
constexpr std::uint32_t kFixtureHeap = 0x00100000u;
constexpr int kPixelSize = 30;
constexpr std::uint32_t kHanGgo = 0x8ABFu;  // CP932「漢」

struct Asm {
    explicit Asm(std::uint32_t code_base) : base(code_base) {}
    std::vector<std::uint8_t> b;
    std::uint32_t base = 0;
    std::uint32_t ea() const { return base + static_cast<std::uint32_t>(b.size()); }
    void u8(std::uint8_t v) { b.push_back(v); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
    void pushImm(std::uint32_t v) { u8(0x68); u32(v); }
    void pushMem(std::uint32_t slot) { u8(0xFF); u8(0x35); u32(slot); }
    void callRel(std::uint32_t target) {
        const std::uint32_t at = ea();
        u8(0xE8);
        u32(static_cast<std::uint32_t>(static_cast<std::int32_t>(target - (at + 5))));
    }
    void storeEax(std::uint32_t slot) { u8(0xA3); u32(slot); }
    void ret() { u8(0xC3); }
};

std::uint32_t stubOf(lift::Machine& m, const char* name) {
    const lift::ShimDef* d = m.shims().find("gdi32", name);
    if (!d || !d->stub_ea) {
        std::fprintf(stderr, "stub missing: %s\n", name);
        return 0;
    }
    return d->stub_ea;
}

void put32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) buf[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
}

}  // namespace

int main() {
    using namespace lift_test;

    lift::Machine m;
    std::string err;
    g_current_case = "setup";
    LIFT_CHECK(m.initBare(&err));
    LIFT_CHECK(m.prepareStack(&err));
    LIFT_CHECK(m.heap().init(&m.mem(), m.layout().heap_base, kFixtureHeap));
    if (!m.fonts().fontFileAvailable(false)) {
        LIFT_SKIP("缺宿主字体 Amayui-CN_cnjp.ttf（LIFT_HOST_FONT_PATH / corpus/assets/fonts）");
    }
    lift::registerGdiFontShims(m.shims());
    {
        const std::size_t count = m.shims().all().size();
        for (std::uint32_t id = 0; id < count; ++id) {
            lift::ShimDef* d = const_cast<lift::ShimDef*>(m.shims().byId(id));
            if (!d || !d->fn) continue;
            d->stub_ea = kStubBase + id * 4u;
            m.cache().installShim(d->stub_ea, id);
        }
    }

    // ---- ① 自然度量：tmAve = OS/2 平均宽（19），⛔ 不是 'M' 的 advance（27）----
    g_current_case = "natural-ave-os2";
    lift::HostTextMetrics natural;
    LIFT_CHECK(m.fonts().metrics(kPixelSize, /*bold=*/false, &natural));
    LIFT_CHECK_EQ_I64(natural.ave_char_width, 19);
    lift::GlyphMask m_glyph;
    LIFT_CHECK(m.fonts().glyph(U'M', kPixelSize, false, &m_glyph));
    LIFT_CHECK_EQ_I64(m_glyph.advance, 27);  // 'M' 的 advance 不是平均宽
    LIFT_CHECK(natural.ave_char_width != m_glyph.advance);
    LIFT_CHECK(natural.max_char_width >= natural.ave_char_width);
    std::printf("natural: ave=%d max=%d height=%d ascent=%d M-adv=%d\n", natural.ave_char_width,
                natural.max_char_width, natural.height, natural.ascent, m_glyph.advance);

    // ---- ② lfWidth == 0 = 自然宽度：advance / 位图逐字节同 `FontEngine::glyph` ----
    g_current_case = "lfwidth-zero-identity";
    lift::GdiFontDesc d0;
    d0.height = -kPixelSize;
    d0.weight = 400;
    lift::HostTextMetrics tm0;
    LIFT_CHECK(lift::gdiTextMetrics(m.fonts(), d0, &tm0));
    LIFT_CHECK_EQ_I64(tm0.ave_char_width, 19);
    LIFT_CHECK_EQ_I64(tm0.height, natural.height);
    lift::GlyphMask g0;
    lift::GlyphMask raw;
    LIFT_CHECK(m.fonts().glyph(U'\u6F22', kPixelSize, false, &raw));  // 漢
    LIFT_CHECK(lift::gdiGlyph(m.fonts(), d0, U'\u6F22', &g0));
    LIFT_CHECK_EQ_I64(g0.black_box_x, raw.black_box_x);
    LIFT_CHECK_EQ_I64(g0.black_box_y, raw.black_box_y);
    LIFT_CHECK_EQ_I64(g0.origin_x, raw.origin_x);
    LIFT_CHECK_EQ_I64(g0.origin_y, raw.origin_y);
    LIFT_CHECK_EQ_I64(g0.advance, raw.advance);
    LIFT_CHECK(g0.coverage == raw.coverage);  // ★ 位图逐字节相同
    LIFT_CHECK_EQ_I64(g0.advance, 30);        // 全角 30px

    // ---- ③ lfWidth=-19 中性、-20 ⇒ 31、-10 ⇒ 16（四舍五入；floor 会给 15）----
    g_current_case = "lfwidth-scale-table";
    struct Expect {
        int width;
        int advance;
        int ave;
    };
    const Expect table[] = {
        {0, 30, 19},
        {-19, 30, 19},
        {-20, 31, 20},
        {-10, 16, 10},
        {20, 31, 20},  // 正负同值
    };
    const char han_cp932[] = {'\x8A', '\xBF'};  // CP932「漢」
    for (const Expect& e : table) {
        lift::GdiFontDesc desc;
        desc.height = -kPixelSize;
        desc.width = e.width;
        desc.weight = 400;
        lift::HostTextMetrics tm;
        LIFT_CHECK(lift::gdiTextMetrics(m.fonts(), desc, &tm));
        LIFT_CHECK_EQ_I64(tm.ave_char_width, e.ave);   // = |lfWidth|
        LIFT_CHECK_EQ_I64(tm.height, natural.height);  // 纵向不动
        lift::GlyphMask mask;
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), desc, U'\u6F22', &mask));
        LIFT_CHECK_EQ_I64(mask.advance, e.advance);  // GGO gmCellIncX / TextOut 推进
        std::int32_t w = 0;
        std::int32_t h = 0;
        LIFT_CHECK(lift::gdiTextExtent(m.fonts(), desc, std::string_view(han_cp932, 2), &w, &h));
        LIFT_CHECK_EQ_I64(w, e.advance);  // GetTextExtentPoint32A 的宽
        LIFT_CHECK_EQ_I64(h, natural.height);
        if (e.width == -20) {
            // 字形位图也横向缩放（不是只改 advance）。
            LIFT_CHECK(mask.black_box_x > raw.black_box_x);
            LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(mask.coverage.size()),
                              static_cast<std::int64_t>(mask.black_box_x) * mask.black_box_y);
        }
        if (e.width == 0) LIFT_CHECK(g0.black_box_x == mask.black_box_x);
    }
    // 两字整串 = 2×31（extent == Σ advance，唯一路径）。
    {
        lift::GdiFontDesc desc;
        desc.height = -kPixelSize;
        desc.width = -20;
        const char two[] = {'\x8A', '\xBF', '\x8A', '\xBF'};
        std::int32_t w = 0;
        std::int32_t h = 0;
        LIFT_CHECK(lift::gdiTextExtent(m.fonts(), desc, std::string_view(two, 4), &w, &h));
        LIFT_CHECK_EQ_I64(w, 62);
    }
    // TextOut 推进（屏幕 DC：只记账，不写像素）。
    {
        lift::GdiDcState dc;
        dc.display = true;
        lift::GdiFontDesc desc;
        desc.height = -kPixelSize;
        desc.width = -20;
        const lift::TextDrawResult r = lift::gdiDrawText(
            m.fonts(), desc, dc, 0, 24, std::string_view(han_cp932, 2));
        LIFT_CHECK(r.ok);
        LIFT_CHECK_EQ_I64(r.advance, 31);
        LIFT_CHECK_EQ_U32(r.glyphs, 1u);
    }

    // ---- ③b 引擎「参考字体」半 em 请求：MS Gothic + |width|==|height|/2 ⇒ 不缩放 ----
    //   EA 0x456DF0 / 0x456F40：参考量度用 "ＭＳ ゴシック"，lfWidth=-size/2。真机 MS Gothic 的
    //   自然平均宽 = size/2 ⇒ 该请求中性。我们把字形替换成 Amayui CN，若按宿主缩放会缩到 0.78×，
    //   引擎的 bbox 修正（0x4581F0）会把正文 width 推到 -14（22px/字）⇒ 这里必须中性。
    g_current_case = "reference-half-em-neutral";
    {
        const char ms_gothic[] = "\x82\x6C\x82\x72\x20\x83\x53\x83\x56\x83\x62\x83\x4E";  // ＭＳ ゴシック
        lift::GdiFontDesc ref;
        ref.height = -kPixelSize;
        ref.width = -kPixelSize / 2;
        ref.weight = 400;
        ref.face_name.assign(ms_gothic, sizeof(ms_gothic) - 1);
        lift::GlyphMask mask;
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), ref, U'\u6F22', &mask));
        LIFT_CHECK_EQ_I64(mask.advance, 30);  // 中性（真机 MS Gothic 同宽）
        LIFT_CHECK_EQ_I64(mask.black_box_x, raw.black_box_x);
        lift::HostTextMetrics tm;
        LIFT_CHECK(lift::gdiTextMetrics(m.fonts(), ref, &tm));
        LIFT_CHECK_EQ_I64(tm.ave_char_width, 15);      // 真机 MS Gothic 的 tmAve（= size/2）
        LIFT_CHECK_EQ_I64(tm.height, natural.height);  // 纵向不动
        // 同一 width 但 face 不是参考字体 ⇒ 按宿主自然平均宽缩放（-15 ⇒ round(23.44) = 23）。
        lift::GdiFontDesc normal;
        normal.height = -kPixelSize;
        normal.width = -kPixelSize / 2;
        normal.weight = 400;
        normal.face_name = "Amayui CN";
        lift::GlyphMask scaled;
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), normal, U'\u6F22', &scaled));
        LIFT_CHECK_EQ_I64(scaled.advance, 23);
        LIFT_CHECK(scaled.black_box_x < raw.black_box_x);
    }

    // ---- ④ 真 guest 路径：GGO cell / 黑框 / origin、GetTextMetricsA、extent、TextOut ----
    //   ★ A 版 LOGFONT 的 lfWidth 在 +4；三个字体只差这一格。
    g_current_case = "guest-gdi-width";
    for (int i = 0; i < 3; ++i) {
        std::vector<std::uint8_t> logfont(60, 0);
        put32(logfont, 0, static_cast<std::uint32_t>(-kPixelSize));
        const int widths[3] = {0, -19, -20};
        put32(logfont, 4, static_cast<std::uint32_t>(widths[i]));
        put32(logfont, 16, 400);
        const char engine_face[] = "\x82\x6C\x82\x72\x20\x83\x53\x83\x56\x83\x62\x83\x4E";  // ＭＳ ゴシック
        std::memcpy(&logfont[28], engine_face, sizeof(engine_face) - 1);
        const std::uint32_t slot = (i == 0) ? kLogFont0 : (i == 1 ? kLogFont19 : kLogFont20);
        LIFT_CHECK(m.placeData(slot, logfont.data(), logfont.size(), &err));
    }
    {
        std::vector<std::uint8_t> mat(16, 0);
        put32(mat, 0, 0x00010000u);
        put32(mat, 12, 0x00010000u);
        LIFT_CHECK(m.placeData(kMat, mat.data(), mat.size(), &err));
        const char text[] = {'\x8A', '\xBF', 0};
        LIFT_CHECK(m.placeData(kText, text, sizeof(text), &err));
        const char display[] = "DISPLAY";
        LIFT_CHECK(m.placeData(kDisplay, display, sizeof(display), &err));
        const std::vector<std::uint8_t> zeros(0x1000, 0);
        for (int i = 0; i < 3; ++i) {
            LIFT_CHECK(m.placeData(kTm[i], zeros.data(), 56, &err));
            LIFT_CHECK(m.placeData(kGm[i], zeros.data(), 24, &err));
            LIFT_CHECK(m.placeData(kSize[i], zeros.data(), 8, &err));
            LIFT_CHECK(m.placeData(kFont[i], zeros.data(), 4, &err));
        }
        LIFT_CHECK(m.placeData(kHdc, zeros.data(), 4, &err));
        LIFT_CHECK(m.placeData(kOldObject, zeros.data(), 4, &err));
    }

    Asm a(kCode);
    a.pushImm(0);
    a.pushImm(0);
    a.pushImm(0);
    a.pushImm(kDisplay);
    a.callRel(stubOf(m, "CreateICA"));
    a.storeEax(kHdc);
    const std::uint32_t lf[3] = {kLogFont0, kLogFont19, kLogFont20};
    for (int i = 0; i < 3; ++i) {
        a.pushImm(lf[i]);
        a.callRel(stubOf(m, "CreateFontIndirectA"));
        a.storeEax(kFont[i]);
        a.pushMem(kFont[i]);
        a.pushMem(kHdc);
        a.callRel(stubOf(m, "SelectObject"));
        a.storeEax(kOldObject);
        a.pushImm(kTm[i]);
        a.pushMem(kHdc);
        a.callRel(stubOf(m, "GetTextMetricsA"));
        // GGO_METRICS（format 0），uChar = CP932「漢」的打包双字节，MAT2 = 单位矩阵
        a.pushImm(kMat);
        a.pushImm(0);
        a.pushImm(0);
        a.pushImm(kGm[i]);
        a.pushImm(0);
        a.pushImm(kHanGgo);
        a.pushMem(kHdc);
        a.callRel(stubOf(m, "GetGlyphOutlineA"));
        // GetTextExtentPoint32A(hdc, "漢", 2, &size)
        a.pushImm(kSize[i]);
        a.pushImm(2);
        a.pushImm(kText);
        a.pushMem(kHdc);
        a.callRel(stubOf(m, "GetTextExtentPoint32A"));
        // TextOutA(hdc, 0, 24, "漢", 2)
        a.pushImm(2);
        a.pushImm(kText);
        a.pushImm(24);
        a.pushImm(0);
        a.pushMem(kHdc);
        a.callRel(stubOf(m, "TextOutA"));
    }
    a.ret();
    LIFT_CHECK(m.placeCode(kCode, a.b.data(), a.b.size(), &err));

    lift::RunOptions opt;
    opt.until_ea = kSentinel;
    opt.max_insns = 200000;
    m.cpu().eip = kCode;
    LIFT_CHECK(m.run(opt).reason == lift::StopReason::UntilEa);

    const std::int32_t widths[3] = {0, -19, -20};
    const std::int32_t want_cell[3] = {30, 30, 31};
    const std::int32_t want_ave[3] = {19, 19, 20};
    int bbox0 = 0;
    for (int i = 0; i < 3; ++i) {
        g_current_case = i == 0 ? "guest-lfwidth-0" : (i == 1 ? "guest-lfwidth-19" : "guest-lfwidth-20");
        LIFT_CHECK_NE_U32(m.mem().rd32(kFont[i]), 0u);
        LIFT_CHECK_EQ_I64(m.mem().rd32(kTm[i] + 20), want_ave[i]);          // tmAveCharWidth
        LIFT_CHECK_EQ_I64(m.mem().rd32(kTm[i] + 0), natural.height);        // tmHeight 不动
        LIFT_CHECK_EQ_I64(m.mem().rd16(kGm[i] + 16), want_cell[i]);         // gmCellIncX
        LIFT_CHECK_EQ_I64(m.mem().rd32(kSize[i] + 0), want_cell[i]);        // extent 宽
        LIFT_CHECK_EQ_I64(m.mem().rd32(kSize[i] + 4), natural.height);      // extent 高
        const int bbox = static_cast<int>(m.mem().rd32(kGm[i] + 0));        // gmBlackBoxX
        if (i == 0) {
            bbox0 = bbox;
            LIFT_CHECK_EQ_I64(bbox, raw.black_box_x);
        } else if (i == 2) {
            LIFT_CHECK(bbox > bbox0);  // 位图真的横向变宽
        }
        // 与运行时 `gdiGlyph` 同源（GGO 写的就是它）。
        lift::GdiFontDesc desc;
        desc.height = -kPixelSize;
        desc.width = widths[i];
        lift::GlyphMask mask;
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), desc, U'\u6F22', &mask));
        LIFT_CHECK_EQ_I64(m.mem().rd32(kGm[i] + 0), mask.black_box_x);
        LIFT_CHECK_EQ_I64(m.mem().rd32(kGm[i] + 4), mask.black_box_y);
        LIFT_CHECK_EQ_I64(m.mem().rd32(kGm[i] + 8), mask.origin_x);
        LIFT_CHECK_EQ_I64(m.mem().rd32(kGm[i] + 12), mask.origin_y);
        LIFT_CHECK_EQ_I64(m.mem().rd16(kGm[i] + 16), mask.advance);
    }

    // ---- ⑤ 确定性与 TextOut 的字节推进 ----
    g_current_case = "deterministic";
    {
        lift::GdiFontDesc desc;
        desc.height = -kPixelSize;
        desc.width = -20;
        lift::GlyphMask a1;
        lift::GlyphMask a2;
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), desc, U'\u6F22', &a1));
        LIFT_CHECK(lift::gdiGlyph(m.fonts(), desc, U'\u6F22', &a2));
        LIFT_CHECK(a1.coverage == a2.coverage);
        LIFT_CHECK_EQ_I64(a1.black_box_x, a2.black_box_x);
        LIFT_CHECK_EQ_I64(a1.origin_x, a2.origin_x);
    }

    return finish("gdi-width");
}
