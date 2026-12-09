// emulator-lift · 字体对象的**两个正交概念**（charset = 字体属性 · code_page = 解码）—— P0
// （pure 档；不读字体文件）
//
// 为什么有这条用例：在这之前，`GetGlyphOutlineA` 的 `uChar → Unicode` 恒按 CP932 解、主 face 恒
// `FontFace::Host`（硬编码）。fork 的字体对象（P2）要同时表达两件事：
//   · **charset**（`lfCharSet`，字体属性）：Sarasa Gothic SC（简体）⇒ `GB2312_CHARSET`(134) ⇒ face `Std`；
//   · **code_page**（解码权威）：fork 的字体对象显式设 65001（`CP_UTF8`）。
// 两者**正交**：`GB2312_CHARSET` 只是 SC 字面的字符集属性，⛔ **不**表示 UTF-8（P0 的第一版曾这么借用）。
//
// 守的是什么（每条都会红）：
//   ① `codepage/charset-map`：`lfCharSet` 只用来派生**缺省**码页 —— 0x80 / 0(ANSI) / 1(DEFAULT) /
//      0xFF(OEM) ⇒ 932；134(GB2312) ⇒ 936、136(CHINESEBIG5) ⇒ 950、129(HANGUL) ⇒ 949。
//   ② `decode/932`：`gdiDecodeChar(0x9356, 932)` 仍是 CP932 的天 U+5929；`gdiDecodeText` 走
//      `gdiDecodeCp932`（逐字节不变）。
//   ③ `decode/65001`：`gdiDecodeChar(0x5929, 65001) == 0x5929`（**不再** CP932 解）；
//      `gdiDecodeChar(0x9356, 65001) == 0x9356`；`gdiDecodeText` 按 **UTF-8**（3 字节 / 4 字节非 BMP /
//      非法 ⇒ U+FFFD，⛔ 不静默丢字节）。
//   ④ `decode/unsupported`：其它码页（936）**明确失败**（返回 false），⛔ 不静默当 932、⛔ 不悄悄当 UTF-8。
//   ⑤ `face/charset` + `glue/face`：face 只由 **charset** 选 —— 134（SC 字面）⇒ `Std`、0x80 ⇒ `Host`；
//      `gdiGlyph` / `gdiTextMetrics` 的 `face_out` 读数跟着 charset 走，且 legacy 的字形 / 度量数值
//      逐值不变（合成源不区分 face）。
//   ⑥ `shim/ggo-*`（**真 shim 形状**，直调）：
//      · charset=0x80 的普通字体对象 ⇒ code_page=932，`uChar=0x9356` 拿到 **U+5929（天）**；
//      · charset=134（SC 字面）+ `lfFaceName == kUtf8CodePageFaceName` ⇒ code_page=**65001**，
//        同一个 `uChar=0x9356` 拿到 **U+9356** 的字形、`uChar=0x5929` 拿到 **天的字形**；
//        且该字体对象的主 face = `Std`（charset 134）⇒ 证明"charset 选 face、codepage 解码"是分开的；
//      · charset=134 但**没有**码页声明 ⇒ 缺省码页 936 ⇒ GGO 返回 `GDI_ERROR`（明确失败）
//        ⇒ 证明 fork **必须显式**声明 65001，⛔ 不是"134 就自动 UTF-8"。
//
// ★ 为什么 pure 能跑：`FontEngine::setSyntheticForTest(true)` 只替换**字形 / 度量的来源**（确定性的
//   合成 mask：`black_box_x = 5 + cp%3`、`origin_x = (cp&1) ? +1 : -1`）；解码、码页分派、
//   GDI 形状、GGO 写 GLYPHMETRICS 全部走生产路径。
// ★ 执行面（P0b 2B-1）：`BareFixture` 直调（`invoke()` 把参数铺到 guest 栈上再调 shim）；
//   ⛔ 不生成、不执行任何 guest 字节（原来的三段合成小程序逐句换成直调，断言不变）。
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "fake_x86.h"
#include "host/font.h"
#include "win32-shim/register.h"

namespace {

using lift::FontFace;

constexpr std::uint32_t kLogFontCp932 = 0x00402000u;
constexpr std::uint32_t kLogFontUtf8 = 0x00402040u;
constexpr std::uint32_t kLogFontGb = 0x00402080u;
constexpr std::uint32_t kMat = 0x00402100u;
constexpr std::uint32_t kDisplay = 0x00402120u;
constexpr std::uint32_t kGm932 = 0x00402200u;
constexpr std::uint32_t kGmUtf8_9356 = 0x00402240u;
constexpr std::uint32_t kGmUtf8_5929 = 0x00402280u;
constexpr std::uint32_t kGmGb = 0x004022C0u;
constexpr std::uint32_t kHdc932 = 0x00403000u;
constexpr std::uint32_t kFont932 = 0x00403004u;
constexpr std::uint32_t kOld932 = 0x00403008u;
constexpr std::uint32_t kRet932 = 0x0040300Cu;
constexpr std::uint32_t kHdcUtf8 = 0x00403010u;
constexpr std::uint32_t kFontUtf8 = 0x00403014u;
constexpr std::uint32_t kOldUtf8 = 0x00403018u;
constexpr std::uint32_t kRetUtf8_9356 = 0x0040301Cu;
constexpr std::uint32_t kRetUtf8_5929 = 0x00403020u;
constexpr std::uint32_t kHdcGb = 0x00403024u;
constexpr std::uint32_t kFontGb = 0x00403028u;
constexpr std::uint32_t kOldGb = 0x0040302Cu;
constexpr std::uint32_t kRetGb = 0x00403030u;
constexpr std::uint32_t kFixtureHeap = 0x00100000u;
constexpr std::uint32_t kPixelSize = 20;
// CP932 的「天」= 0x9356；Unicode 的「天」= U+5929。两者奇偶不同 ⇒ 合成字形的 origin_x 可判读。
constexpr std::uint32_t kUcharCp932Ten = 0x9356u;
constexpr std::uint32_t kUcharCodepointTen = 0x5929u;

void put32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) buf[off + i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
}

std::int32_t gmOriginX(lift::GuestMemory& mem, std::uint32_t ea) {
    return static_cast<std::int32_t>(mem.rd32(ea + 8));
}
std::int32_t gmBlackBoxX(lift::GuestMemory& mem, std::uint32_t ea) {
    return static_cast<std::int32_t>(mem.rd32(ea + 0));
}
std::int32_t gmCellIncX(lift::GuestMemory& mem, std::uint32_t ea) {
    return static_cast<std::int16_t>(mem.rd16(ea + 16));
}

// 合成字形源下"该码位会得到什么"的宿主侧真值（唯一路径 = `gdiGlyph`）。
lift::GlyphMask hostGlyph(lift_fixture::Bare& fx, const lift::GdiFontDesc& desc, char32_t cp) {
    lift::GlyphMask mask;
    if (!lift::gdiGlyph(fx.fonts(), desc, cp, &mask)) {
        std::fprintf(stderr, "hostGlyph(0x%04X) failed\n", static_cast<unsigned>(cp));
    }
    return mask;
}

// 一段"CreateICA → CreateFontIndirectA → SelectObject → GGO_METRICS ×N"的直调序列
// （原来的合成小程序逐句换成 `invoke()`；返回的 EAX 照旧写回 guest 槽，断言读的就是那些槽）。
struct GgoCall {
    std::uint32_t uchar;
    std::uint32_t gm_ea;
    std::uint32_t ret_slot;
};

void runProgram(lift_fixture::Bare& fx, std::uint32_t lf_ea, std::uint32_t hdc_slot,
                std::uint32_t font_slot, std::uint32_t old_slot,
                const std::vector<GgoCall>& calls) {
    const std::uint32_t hdc = fx.invoke("gdi32", "CreateICA", {kDisplay, 0, 0, 0});
    fx.mem.wr32(hdc_slot, hdc);
    const std::uint32_t font = fx.invoke("gdi32", "CreateFontIndirectA", {lf_ea});
    fx.mem.wr32(font_slot, font);
    fx.mem.wr32(old_slot, fx.invoke("gdi32", "SelectObject", {hdc, font}));
    for (const GgoCall& c : calls) {
        fx.mem.wr32(c.ret_slot, fx.invoke("gdi32", "GetGlyphOutlineA",
                                          {hdc, c.uchar, lift::kGgoMetrics, c.gm_ea, 0u, 0u, kMat}));
    }
}

}  // namespace

int main() {
    using namespace lift_test;

    // ---- ① `lfCharSet` ⇒ 缺省码页（保持本义；⛔ 没有"charset = UTF-8"这种借用）----
    g_current_case = "codepage/charset-map";
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(0x80), lift::kCodePageCp932);  // SHIFTJIS
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(0), lift::kCodePageCp932);     // ANSI
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(1), lift::kCodePageCp932);     // DEFAULT
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(0xFF), lift::kCodePageCp932);  // OEM
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(134), 936u);                   // GB2312 ⇒ cp936
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(136), 950u);                   // CHINESEBIG5 ⇒ cp950
    LIFT_CHECK_EQ_U32(lift::gdiCodePageForCharset(129), 949u);                   // HANGUL ⇒ cp949
    LIFT_CHECK_EQ_U32(lift::kCodePageUtf8, 65001u);                              // CP_UTF8

    // ---- ② / ③ / ④ 解码 ----
    char32_t cp = 0;
    g_current_case = "decode/932";
    LIFT_CHECK(lift::gdiDecodeChar(kUcharCp932Ten, lift::kCodePageCp932, &cp));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cp), kUcharCodepointTen);  // CP932 的天（现状）
    {
        const char cp932_ten[] = {'\x93', '\x56'};
        std::vector<char32_t> out;
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(cp932_ten, 2), lift::kCodePageCp932, &out));
        LIFT_CHECK_EQ_U32(out.size(), 1u);
        if (!out.empty()) LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[0]), 0x5929u);
    }

    g_current_case = "decode/65001";
    LIFT_CHECK(lift::gdiDecodeChar(kUcharCodepointTen, lift::kCodePageUtf8, &cp));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cp), kUcharCodepointTen);  // ⛔ 不再 CP932 解
    LIFT_CHECK(lift::gdiDecodeChar(kUcharCp932Ten, lift::kCodePageUtf8, &cp));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cp), kUcharCp932Ten);  // 直接就是码位
    LIFT_CHECK(lift::gdiDecodeChar('A', lift::kCodePageUtf8, &cp));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(cp), 'A');
    {
        std::vector<char32_t> out;
        // UTF-8「天」= E5 A4 A9 ⇒ U+5929
        const char utf8_ten[] = {'\xE5', '\xA4', '\xA9'};
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(utf8_ten, 3), lift::kCodePageUtf8, &out));
        LIFT_CHECK_EQ_U32(out.size(), 1u);
        if (!out.empty()) LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[0]), 0x5929u);
        // 4 字节（非 BMP）F0 9F 98 80 ⇒ U+1F600
        const char utf8_emoji[] = {'\xF0', '\x9F', '\x98', '\x80'};
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(utf8_emoji, 4), lift::kCodePageUtf8, &out));
        LIFT_CHECK_EQ_U32(out.size(), 1u);
        if (!out.empty()) LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[0]), 0x1F600u);
        // 非法 UTF-8：两个孤立的续字节（CP932 前导字节那种）⇒ 每字节一个 U+FFFD（⛔ 不静默丢字节）
        const char bad[] = {'\x93', '\x93'};
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(bad, 2), lift::kCodePageUtf8, &out));
        LIFT_CHECK_EQ_U32(out.size(), 2u);
        if (out.size() == 2) {
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[0]), 0xFFFDu);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[1]), 0xFFFDu);
        }
        // 同一个 CP932「天」字节串在 65001 下 = 一个 U+FFFD + ASCII 'V'（0x56）—— 逐字节的诚实结果
        const char cp932_ten[] = {'\x93', '\x56'};
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(cp932_ten, 2), lift::kCodePageUtf8, &out));
        LIFT_CHECK_EQ_U32(out.size(), 2u);
        if (out.size() == 2) {
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[0]), 0xFFFDu);
            LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(out[1]), 0x56u);
        }
        LIFT_CHECK(lift::gdiDecodeText(std::string_view(), lift::kCodePageUtf8, &out));
        LIFT_CHECK(out.empty());
    }

    g_current_case = "decode/unsupported";
    LIFT_CHECK(!lift::gdiDecodeChar('A', 936, &cp));  // 936 未实现 ⇒ 明确失败
    {
        std::vector<char32_t> out;
        LIFT_CHECK(!lift::gdiDecodeText(std::string_view("A", 1), 936, &out));
    }

    // ---- ⑤ face 映射（纯函数；只由 **charset = 字体属性** 决定）----
    g_current_case = "face/charset";
    LIFT_CHECK(lift::gdiFontFaceForCharset(lift::kCharsetGb2312) == FontFace::Std);  // SC 字面
    LIFT_CHECK(lift::gdiFontFaceForCharset(lift::kCharsetShiftJis) == FontFace::Host);  // 日文字面
    LIFT_CHECK(lift::gdiFontFaceForCharset(0) == FontFace::Host);
    LIFT_CHECK(lift::gdiFontFaceForCharset(1) == FontFace::Host);
    LIFT_CHECK_EQ_U32(lift::kCharsetGb2312, 134u);   // GB2312_CHARSET（SC 的字面属性，⛔ 不是 UTF-8）
    LIFT_CHECK_EQ_U32(lift::kCharsetShiftJis, 0x80u);  // SHIFTJIS_CHARSET（Amayui CN）

    // ---- 夹具 + 合成字形源 ----
    lift_fixture::Bare fx;
    g_current_case = "setup";
    LIFT_CHECK(fx.ok);
    if (!fx.ok) return finish("gdi-font-charset-face");
    LIFT_CHECK(fx.initHeap(kFixtureHeap));
    if (!fx.heap.ready()) return finish("gdi-font-charset-face");
    lift::registerGdiFontShims(fx.shims);
    fx.fonts().setSyntheticForTest(true);  // 不读字体文件：字形 / 度量由确定性合成源给出

    // 三份 LOGFONTA（60 B；只有 lfCharSet = byte 23 与 lfFaceName = byte 28.. 不同）
    std::vector<std::uint8_t> lf_cp932(60, 0);
    put32(lf_cp932, 0, static_cast<std::uint32_t>(-kPixelSize));
    put32(lf_cp932, 16, 400);
    lf_cp932[23] = 0x80;  // SHIFTJIS_CHARSET ⇒ 932
    std::vector<std::uint8_t> lf_utf8 = lf_cp932;
    // ★ fork 的字体对象 = SC 字面（charset 134 = **字体属性**）+ 码页声明哨兵名（⇒ code_page 65001）。
    lf_utf8[23] = lift::kCharsetGb2312;
    std::snprintf(reinterpret_cast<char*>(&lf_utf8[28]), 32, "%s", lift::kUtf8CodePageFaceName);
    std::vector<std::uint8_t> lf_gb = lf_cp932;
    lf_gb[23] = lift::kCharsetGb2312;  // 同样的 SC 字面属性，但**没有**码页声明 ⇒ 缺省 936（未实现）
    LIFT_CHECK(fx.placeData(kLogFontCp932, lf_cp932.data(), lf_cp932.size()));
    LIFT_CHECK(fx.placeData(kLogFontUtf8, lf_utf8.data(), lf_utf8.size()));
    LIFT_CHECK(fx.placeData(kLogFontGb, lf_gb.data(), lf_gb.size()));
    std::vector<std::uint8_t> mat(16, 0);
    put32(mat, 0, 0x00010000u);
    put32(mat, 12, 0x00010000u);
    LIFT_CHECK(fx.placeData(kMat, mat.data(), mat.size()));
    const char display[] = "DISPLAY";
    LIFT_CHECK(fx.placeData(kDisplay, display, sizeof(display)));
    const std::vector<std::uint8_t> zeros(0x400, 0);
    for (const std::uint32_t slot : {kGm932, kGmUtf8_9356, kGmUtf8_5929, kGmGb}) {
        LIFT_CHECK(fx.placeData(slot, zeros.data(), 24));
    }
    for (const std::uint32_t slot : {kHdc932, kFont932, kOld932, kRet932, kHdcUtf8, kFontUtf8,
                                     kOldUtf8, kRetUtf8_9356, kRetUtf8_5929, kHdcGb, kFontGb,
                                     kOldGb, kRetGb}) {
        LIFT_CHECK(fx.placeData(slot, zeros.data(), 4));
    }

    g_current_case = "shim/932";
    runProgram(fx, kLogFontCp932, kHdc932, kFont932, kOld932,
               {{kUcharCp932Ten, kGm932, kRet932}});
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kRet932), 1u);  // GGO_METRICS 成功（非 0）
    lift::GdiDcObject* dc932 = lift::gdiAsDc(fx.handles, fx.mem.rd32(kHdc932));
    LIFT_CHECK(dc932 != nullptr);
    if (dc932 == nullptr) return finish("gdi-font-charset-face");
    LIFT_CHECK_EQ_U32(dc932->state.font.charset, 0x80u);          // lfCharSet 保持本义
    LIFT_CHECK_EQ_U32(dc932->state.font.code_page, lift::kCodePageCp932);  // ⇒ 932
    const lift::GdiFontDesc desc932 = lift::gdiEffectiveFont(dc932->state);

    g_current_case = "shim/65001";
    runProgram(fx, kLogFontUtf8, kHdcUtf8, kFontUtf8, kOldUtf8,
               {{kUcharCp932Ten, kGmUtf8_9356, kRetUtf8_9356},
                {kUcharCodepointTen, kGmUtf8_5929, kRetUtf8_5929}});
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kRetUtf8_9356), 1u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kRetUtf8_5929), 1u);
    lift::GdiDcObject* dc_utf8 = lift::gdiAsDc(fx.handles, fx.mem.rd32(kHdcUtf8));
    LIFT_CHECK(dc_utf8 != nullptr);
    if (dc_utf8 == nullptr) return finish("gdi-font-charset-face");
    LIFT_CHECK_EQ_U32(dc_utf8->state.font.charset, lift::kCharsetGb2312);  // SC 字面（字体属性）
    LIFT_CHECK_EQ_U32(dc_utf8->state.font.code_page, lift::kCodePageUtf8);  // 哨兵名 ⇒ 65001（解码）
    const lift::GdiFontDesc desc_utf8 = lift::gdiEffectiveFont(dc_utf8->state);

    g_current_case = "shim/unsupported";
    runProgram(fx, kLogFontGb, kHdcGb, kFontGb, kOldGb, {{'A', kGmGb, kRetGb}});
    lift::GdiDcObject* dc_gb = lift::gdiAsDc(fx.handles, fx.mem.rd32(kHdcGb));
    LIFT_CHECK(dc_gb != nullptr);
    if (dc_gb == nullptr) return finish("gdi-font-charset-face");
    LIFT_CHECK_EQ_U32(dc_gb->state.font.charset, lift::kCharsetGb2312);
    LIFT_CHECK_EQ_U32(dc_gb->state.font.code_page, 936u);
    LIFT_CHECK_EQ_U32(fx.mem.rd32(kRetGb), lift::kGdiError);  // 936 ⇒ 明确失败（⛔ 不是静默 932）

    // ---- ⑤ face 读数（`face_out` = 这一路实际用的主 face）----
    g_current_case = "glue/face";
    FontFace face_host = FontFace::Std;
    FontFace face_utf8 = FontFace::Host;
    lift::GlyphMask g_host;
    lift::GlyphMask g_utf8;
    LIFT_CHECK(lift::gdiGlyph(fx.fonts(), desc932, 0x5929, &g_host, &face_host));
    LIFT_CHECK(lift::gdiGlyph(fx.fonts(), desc_utf8, 0x5929, &g_utf8, &face_utf8));
    LIFT_CHECK(face_host == FontFace::Host);
    LIFT_CHECK(face_utf8 == FontFace::Std);
    // 合成字形源不区分 face ⇒ 数值必须逐值相同（932 的行为没有因为多传一个 face 而变）。
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_host.advance),
                      static_cast<std::uint32_t>(g_utf8.advance));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_host.black_box_x),
                      static_cast<std::uint32_t>(g_utf8.black_box_x));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(g_host.origin_x),
                      static_cast<std::uint32_t>(g_utf8.origin_x));
    FontFace m_face_host = FontFace::Std;
    FontFace m_face_utf8 = FontFace::Host;
    lift::HostTextMetrics tm_host;
    lift::HostTextMetrics tm_utf8;
    LIFT_CHECK(lift::gdiTextMetrics(fx.fonts(), desc932, &tm_host, &m_face_host));
    LIFT_CHECK(lift::gdiTextMetrics(fx.fonts(), desc_utf8, &tm_utf8, &m_face_utf8));
    LIFT_CHECK(m_face_host == FontFace::Host);
    LIFT_CHECK(m_face_utf8 == FontFace::Std);
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(tm_host.ascent),
                      static_cast<std::uint32_t>(tm_utf8.ascent));
    LIFT_CHECK_EQ_U32(static_cast<std::uint32_t>(tm_host.height),
                      static_cast<std::uint32_t>(tm_utf8.height));

    // ---- ⑥ shim 层：同一个 uChar，不同码页拿到不同码位 ----
    g_current_case = "shim/ggo-codepage";
    const lift::GlyphMask host_cp_9356 = hostGlyph(fx, desc_utf8, 0x9356);
    const lift::GlyphMask host_cp_5929 = hostGlyph(fx, desc_utf8, 0x5929);
    LIFT_CHECK_NE_U32(static_cast<std::uint32_t>(host_cp_9356.origin_x),
                      static_cast<std::uint32_t>(host_cp_5929.origin_x));  // 判读前提成立
    // 932 + uChar=0x9356 ⇒ CP932 的天（U+5929）
    LIFT_CHECK_EQ_I64(gmOriginX(fx.mem, kGm932), host_cp_5929.origin_x);
    LIFT_CHECK_EQ_I64(gmBlackBoxX(fx.mem, kGm932), host_cp_5929.black_box_x);
    LIFT_CHECK_EQ_I64(gmCellIncX(fx.mem, kGm932), host_cp_5929.advance);
    // 65001 + uChar=0x9356 ⇒ 就是 U+9356 的字形（⛔ 没有被 CP932 解成天）
    LIFT_CHECK_EQ_I64(gmOriginX(fx.mem, kGmUtf8_9356), host_cp_9356.origin_x);
    LIFT_CHECK_EQ_I64(gmBlackBoxX(fx.mem, kGmUtf8_9356), host_cp_9356.black_box_x);
    LIFT_CHECK_EQ_I64(gmCellIncX(fx.mem, kGmUtf8_9356), host_cp_9356.advance);
    // 65001 + uChar=0x5929 ⇒ 天的字形（与 932 那条同一个读数）
    LIFT_CHECK_EQ_I64(gmOriginX(fx.mem, kGmUtf8_5929), host_cp_5929.origin_x);
    LIFT_CHECK_EQ_I64(gmBlackBoxX(fx.mem, kGmUtf8_5929), host_cp_5929.black_box_x);
    LIFT_CHECK_EQ_I64(gmCellIncX(fx.mem, kGmUtf8_5929), host_cp_5929.advance);
    // 判据的可判读形态（这条会出现在 CTest 的日志里）
    std::printf(
        "ggo: 932+0x9356 ⇒ origin_x=%d box=%d adv=%d | 65001+0x9356 ⇒ origin_x=%d box=%d | "
        "65001+0x5929 ⇒ origin_x=%d | 936 ⇒ GDI_ERROR=0x%08X\n",
        gmOriginX(fx.mem, kGm932), gmBlackBoxX(fx.mem, kGm932), gmCellIncX(fx.mem, kGm932),
        gmOriginX(fx.mem, kGmUtf8_9356), gmBlackBoxX(fx.mem, kGmUtf8_9356),
        gmOriginX(fx.mem, kGmUtf8_5929), fx.mem.rd32(kRetGb));
    std::printf("face: charset=0x80（日文字面）⇒ Host, charset=134（SC 字面）⇒ Std（见 ⑤）\n");

    return finish("gdi-font-charset-face");
}
