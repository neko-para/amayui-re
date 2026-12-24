// age-engine · 宿主字体 / GDI 字体栅格叶子层实现（照搬 emulator-lift
// `src/host/font.cpp` 的 FontEngine 段，去掉 lift-core / 测试接缝 / GDI 对象表 /
// 表面绘制；这些仍留在 Win32 shim 与未来步骤）。

#include "font_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H  // TT_OS2（xAvgCharWidth）/ FT_SFNT_OS2

namespace age::runtime {
namespace {

// ---------------------------------------------------------------------------
// 配置（进程级；`fontSetConfig` 每次换代，FontEngine 在自己入口比对）
// ---------------------------------------------------------------------------
std::string boldPathFor(const std::string& regular) {
    if (regular.empty()) return {};
    const std::size_t dot = regular.rfind(".ttf");
    if (dot == std::string::npos) return regular;
    return regular.substr(0, dot) + "-Bold.ttf";
}

FontConfig makeDefaultConfig() {
    FontConfig cfg;
#ifdef AGE_ENGINE_HOST_FONT_PATH
    cfg.regular_path = AGE_ENGINE_HOST_FONT_PATH;
#endif
    cfg.bold_path = boldPathFor(cfg.regular_path);
    return cfg;
}

FontConfig g_config = makeDefaultConfig();
std::uint64_t g_config_epoch = 1;

bool hostFileExists(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    const std::filesystem::path native{std::u8string(
        reinterpret_cast<const char8_t*>(path.data()), path.size())};
    return std::filesystem::is_regular_file(native, ec);
}

long long roundDivAway(long long num, long long den) {
    long long q = num / den;
    const long long r = num % den;
    if (r == 0) return q;
    const long long abs_r = r < 0 ? -r : r;
    if (abs_r * 2 >= den) q += (num < 0 ? -1 : 1);
    return q;
}

int clampToInt(long long v) {
    if (v > 0x7FFFFFFFll) return 0x7FFFFFFF;
    if (v < -0x7FFFFFFFll - 1) return -0x7FFFFFFF - 1;
    return static_cast<int>(v);
}

}  // namespace

// ===========================================================================
// 配置 / 基线 / lfWidth 纯函数
// ===========================================================================
FontConfig fontDefaultConfig() { return makeDefaultConfig(); }

void fontSetConfig(const FontConfig& cfg) {
    g_config = cfg;
    if (g_config.bold_path.empty()) g_config.bold_path = boldPathFor(g_config.regular_path);
    ++g_config_epoch;  // 换配置 ⇒ 所有 FontEngine 的缓存作废
}

const FontConfig& fontConfig() { return g_config; }

int fontBaselineLiftForPixelSize(int pixel_size) {
    const FontConfig& cfg = fontConfig();
    if (cfg.baseline_lift == 0) return 0;
    if (!cfg.baseline_lift_by_size) return cfg.baseline_lift;
    const int px = std::clamp(pixel_size, 1, 512);
    for (const BaselineLiftRow& row : kBaselineLiftBySize) {
        if (px <= row.max_px) return row.lift;
    }
    return cfg.baseline_lift;
}

int fontWidthScaleValue(int base, int natural_num, int natural_den, int lf_width) {
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) return base;
    const long long width =
        lf_width < 0 ? -static_cast<long long>(lf_width) : lf_width;
    if (width == 0) return base;
    const long long numerator =
        static_cast<long long>(base) * width * natural_den;
    return clampToInt(roundDivAway(numerator, natural_num));
}

int fontWidthScaleAdvance(int base_advance, int natural_num, int natural_den,
                          int lf_width) {
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) return base_advance;
    const int scaled =
        fontWidthScaleValue(base_advance, natural_num, natural_den, lf_width);
    return scaled < 1 ? 1 : scaled;
}

void fontWidthScaleGlyph(const GlyphMask& in, int natural_num, int natural_den,
                         int lf_width, GlyphMask* out) {
    if (out == nullptr) return;
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) {
        *out = in;
        return;
    }
    const int old_w = in.black_box_x;
    const int old_h = in.black_box_y;
    GlyphMask m;
    m.black_box_x = fontWidthScaleValue(old_w, natural_num, natural_den, lf_width);
    if (old_w > 0 && m.black_box_x < 1) m.black_box_x = 1;
    m.black_box_y = old_h;
    m.origin_x = fontWidthScaleValue(in.origin_x, natural_num, natural_den, lf_width);
    m.origin_y = in.origin_y;
    m.advance =
        std::max(1, fontWidthScaleValue(in.advance, natural_num, natural_den, lf_width));
    const int new_w = m.black_box_x;
    if (new_w == old_w || old_h <= 0) {
        m.coverage = in.coverage;
        *out = std::move(m);
        return;
    }
    if (new_w <= 0 || old_w <= 0) {
        m.coverage.clear();
        *out = std::move(m);
        return;
    }
    if (in.coverage.size() <
        static_cast<std::size_t>(old_w) * static_cast<std::size_t>(old_h)) {
        *out = in;  // 自相矛盾的输入：不越界读，原样返回
        return;
    }
    // 最近邻 + 中心采样（与 lift 同一份口径；old_w == new_w 已提前返回）。
    m.coverage.assign(
        static_cast<std::size_t>(new_w) * static_cast<std::size_t>(old_h), 0);
    for (int y = 0; y < old_h; ++y) {
        const std::size_t src_row =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(old_w);
        const std::size_t dst_row =
            static_cast<std::size_t>(y) * static_cast<std::size_t>(new_w);
        for (int x = 0; x < new_w; ++x) {
            int sx = static_cast<int>(
                (static_cast<long long>(2 * x + 1) * old_w) / (2 * new_w));
            if (sx < 0) sx = 0;
            if (sx >= old_w) sx = old_w - 1;
            m.coverage[dst_row + static_cast<std::size_t>(x)] =
                in.coverage[src_row + static_cast<std::size_t>(sx)];
        }
    }
    *out = std::move(m);
}

// ===========================================================================
// FontEngine Impl
// ===========================================================================
struct FontEngine::Impl {
    FT_Library lib = nullptr;
    bool lib_tried = false;
    std::map<std::string, FT_Face> faces;       // host path → face
    std::set<std::string> failed_faces;         // 失败过的路径（只 warn 一次）
    std::map<std::string, int> face_size;       // host path → 当前 pixel size
    // 字形缓存键 = (cp, size, bold, face, provider)；provider 0 = 主 face，
    // 1+i = 第 i 个后备，-1 = 都缺 ⇒ .notdef。
    std::map<std::tuple<std::uint32_t, int, int, int, int>, GlyphMask> cache;
    std::map<std::tuple<int, int, std::string>, HostTextMetrics> metrics_cache;
    std::uint64_t metrics_hits = 0;
    std::uint64_t metrics_misses = 0;
    std::uint64_t config_epoch = 0;
    struct MemoryFont {
        std::vector<std::uint8_t> bytes;
        FT_Face face = nullptr;
        int pixel_size = 0;
        std::string family;
    };
    std::map<std::uint32_t, MemoryFont> memory_fonts;
    std::uint32_t next_memory_font_id = 1;
    std::uint64_t fallback_glyphs = 0;
    std::uint64_t notdef_glyphs = 0;
    bool warned_missing_glyph = false;
    bool warned_missing = false;
    bool warned_bold = false;
    bool warned_os2 = false;
    bool warned_std_missing = false;
    bool warned_std_unparseable = false;
    bool availability_known = false;
    bool available_value = false;
};

namespace {

// 度量缓存上限：条目天然是个位数（字号 × regular/bold）；到顶整表 clear。
constexpr std::size_t kMetricsCacheMax = 64;

void syncConfigEpoch(FontEngine::Impl& impl) {
    if (impl.config_epoch == g_config_epoch) return;
    impl.config_epoch = g_config_epoch;
    impl.cache.clear();
    impl.metrics_cache.clear();
    impl.failed_faces.clear();
    impl.availability_known = false;
    impl.available_value = false;
}

FT_Library ensureLibrary(FontEngine::Impl& impl) {
    if (!impl.lib_tried) {
        impl.lib_tried = true;
        if (FT_Init_FreeType(&impl.lib) != 0) impl.lib = nullptr;
    }
    return impl.lib;
}

FT_Face faceFromPath(FontEngine::Impl& impl, const std::string& path,
                     const char* label = "宿主") {
    if (path.empty()) return nullptr;
    const auto it = impl.faces.find(path);
    if (it != impl.faces.end()) return it->second;
    if (impl.failed_faces.find(path) != impl.failed_faces.end()) return nullptr;
    if (ensureLibrary(impl) == nullptr) return nullptr;
    FT_Face face = nullptr;
    if (FT_New_Face(impl.lib, path.c_str(), 0, &face) != 0 || face == nullptr) {
        impl.failed_faces.insert(path);
        std::fprintf(stderr,
                     "[font] 无法加载%s字体：%s（GDI 文本路径会明确失败，不画空白）\n",
                     label, path.c_str());
        return nullptr;
    }
    impl.faces.emplace(path, face);
    return face;
}

// `Std` 的字体路径 / 诊断（照搬 lift：未配置 / 不存在 / 解析失败都只 warn 一次）。
// 未配置 ⇒ 返回 nullptr，由调用方退回 Host。
bool g_logged_std_face = false;
bool g_warned_std_unconfigured = false;
FT_Face stdFaceForSize(FontEngine::Impl& impl, int pixel_size) {
    const FontConfig& cfg = fontConfig();
    if (cfg.std_path.empty()) {
        if (!g_warned_std_unconfigured) {
            g_warned_std_unconfigured = true;
            std::fprintf(stderr,
                         "[font] 标准 face 未配置（未指定 std_path）⇒ 插件/UI 绘制退回宿主 face\n");
        }
        return nullptr;
    }
    if (!hostFileExists(cfg.std_path)) {
        if (!impl.warned_std_missing) {
            impl.warned_std_missing = true;
            std::fprintf(stderr,
                         "[font] 标准 face 文件不存在：%s ⇒ 标准 face 退回宿主 face（不崩）\n",
                         cfg.std_path.c_str());
        }
        return nullptr;
    }
    FT_Face face = faceFromPath(impl, cfg.std_path, "标准");
    if (face == nullptr) {
        if (!impl.warned_std_unparseable) {
            impl.warned_std_unparseable = true;
            std::fprintf(stderr, "[font] 标准 face 无法解析：%s ⇒ 退回宿主 face（不崩）\n",
                         cfg.std_path.c_str());
        }
        return nullptr;
    }
    const auto it = impl.face_size.find(cfg.std_path);
    if (it == impl.face_size.end() || it->second != pixel_size) {
        if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixel_size)) != 0) {
            return nullptr;
        }
        impl.face_size[cfg.std_path] = pixel_size;
    }
    if (!g_logged_std_face) {
        g_logged_std_face = true;
        std::fprintf(stderr, "[font] std face: family=\"%s\" path=%s\n",
                     face->family_name != nullptr ? face->family_name : "",
                     cfg.std_path.c_str());
    }
    return face;
}

std::string facePathFor(bool bold, FontFace face = FontFace::Host) {
    const FontConfig& cfg = fontConfig();
    if (face == FontFace::Std && !cfg.std_path.empty()) return cfg.std_path;
    std::string path = bold ? cfg.bold_path : cfg.regular_path;
    if (path.empty()) path = cfg.regular_path;
    return path;
}

// 取（并切换）一个字号的 face。bold 缺字体文件时回退常规字面（与 lift 同口径）。
FT_Face faceForSize(FontEngine::Impl& impl, bool bold, int pixel_size,
                    FontFace face = FontFace::Host) {
    if (face == FontFace::Std) {
        if (FT_Face std = stdFaceForSize(impl, pixel_size)) return std;
        return faceForSize(impl, bold, pixel_size, FontFace::Host);
    }
    const FontConfig& cfg = fontConfig();
    std::string path = facePathFor(bold, FontFace::Host);
    FT_Face face_obj = faceFromPath(impl, path);
    if (face_obj == nullptr && bold) {
        if (!impl.warned_bold) {
            impl.warned_bold = true;
            std::fprintf(stderr, "[font] 粗体文件不可用（%s）⇒ 回退常规字面\n", path.c_str());
        }
        path = cfg.regular_path;
        face_obj = faceFromPath(impl, path);
    }
    if (face_obj == nullptr) return nullptr;
    const auto it = impl.face_size.find(path);
    if (it == impl.face_size.end() || it->second != pixel_size) {
        if (FT_Set_Pixel_Sizes(face_obj, 0, static_cast<FT_UInt>(pixel_size)) != 0) {
            return nullptr;
        }
        impl.face_size[path] = pixel_size;
    }
    return face_obj;
}

std::int32_t advanceOf(FT_Face face, std::uint32_t cp) {
    if (FT_Load_Char(face, static_cast<FT_ULong>(cp), FT_LOAD_DEFAULT) != 0) return 0;
    return static_cast<std::int32_t>(face->glyph->advance.x >> 6);
}

bool os2AverageWidth(FT_Face face, int pixel_size, int* numerator, int* denominator) {
    if (face == nullptr || pixel_size <= 0) return false;
    const FT_UInt upem = face->units_per_EM;
    if (upem == 0) return false;
    const TT_OS2* os2 =
        static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2));
    if (os2 == nullptr || os2->version == 0xFFFF || os2->xAvgCharWidth <= 0) {
        return false;
    }
    const long long num = static_cast<long long>(os2->xAvgCharWidth) * pixel_size;
    if (num <= 0 || num > 0x7FFFFFFFll) return false;
    if (numerator != nullptr) *numerator = static_cast<int>(num);
    if (denominator != nullptr) *denominator = static_cast<int>(upem);
    return true;
}

int os2AveragePixels(FT_Face face, int pixel_size, bool* has_os2) {
    int num = 0;
    int den = 0;
    const bool ok = os2AverageWidth(face, pixel_size, &num, &den);
    if (has_os2 != nullptr) *has_os2 = ok;
    if (!ok) return 0;
    return static_cast<int>(roundDivAway(num, den));
}

int advancePixels(std::int64_t advance_266) {
    return static_cast<int>(advance_266 >> 6);
}

bool buildMaskFromSlot(const FT_GlyphSlot slot, int pixel_size, GlyphMask* out) {
    if (slot == nullptr || out == nullptr) return false;
    const FT_Bitmap& bitmap = slot->bitmap;
    GlyphMask m;
    m.black_box_x = static_cast<int>(bitmap.width);
    m.black_box_y = static_cast<int>(bitmap.rows);
    m.origin_x = slot->bitmap_left;
    m.origin_y = slot->bitmap_top + fontBaselineLiftForPixelSize(pixel_size);
    m.advance = advancePixels(slot->advance.x);
    const std::size_t count =
        static_cast<std::size_t>(m.black_box_x) * static_cast<std::size_t>(m.black_box_y);
    m.coverage.assign(count, 0);
    if (count != 0 && bitmap.buffer != nullptr) {
        for (int row = 0; row < m.black_box_y; ++row) {
            const std::uint8_t* src =
                bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch;
            for (int col = 0; col < m.black_box_x; ++col) {
                std::uint8_t value = 0;
                if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
                    value = ((src[col >> 3] >> (7 - (col & 7))) & 1u) != 0 ? 255 : 0;
                } else if (bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) {
                    value = src[static_cast<std::size_t>(col) * 4 + 3];
                } else {
                    value = src[col];
                }
                m.coverage[static_cast<std::size_t>(row) * m.black_box_x + col] =
                    value;
            }
        }
    }
    *out = std::move(m);
    return true;
}

// 判据只能是 FT_Get_Char_Index != 0：FT_Load_Char 对缺字不报错（加载 glyph 0
// = `.notdef` 并返回 0）。
bool loadGlyphFor(FT_Face face, char32_t cp, int pixel_size, GlyphMask* out) {
    if (face == nullptr) return false;
    if (FT_Load_Char(face, static_cast<FT_ULong>(cp),
                     FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) {
        return false;
    }
    return buildMaskFromSlot(face->glyph, pixel_size, out);
}

bool computeFaceMetrics(FontEngine::Impl& impl, bool bold, int size,
                        HostTextMetrics* out, FontFace face_kind) {
    FT_Face face = faceForSize(impl, bold, size, face_kind);
    if (face == nullptr) {
        if (!impl.warned_missing) {
            impl.warned_missing = true;
            std::fprintf(stderr,
                         "[font] 没有可用的宿主字体（AGE_ENGINE_HOST_FONT_PATH）⇒ "
                         "GetGlyphOutlineA / GetTextMetricsA 返回失败\n");
        }
        return false;
    }
    const FT_Size_Metrics& sm = face->size->metrics;
    out->ascent = std::max<std::int32_t>(0, static_cast<std::int32_t>(sm.ascender >> 6));
    out->descent =
        std::max<std::int32_t>(0, static_cast<std::int32_t>((-sm.descender) >> 6));
    out->height = out->ascent + out->descent;
    out->external_leading =
        std::max<std::int32_t>(0, static_cast<std::int32_t>(sm.height >> 6) - out->height);
    out->internal_leading = std::max<std::int32_t>(0, out->height - size);
    bool has_os2 = false;
    const int ave = os2AveragePixels(face, size, &has_os2);
    const bool use_os2 = has_os2 && ave > 0;
    if (!use_os2 && !impl.warned_os2) {
        impl.warned_os2 = true;
        std::fprintf(stderr,
                     "[font] 字体没有可用的 OS/2 xAvgCharWidth（%s）⇒ tmAveCharWidth "
                     "退回 'M' 的 advance\n",
                     face->family_name != nullptr ? face->family_name : "?");
    }
    out->ave_char_width = use_os2 ? ave : advanceOf(face, 'M');
    std::int32_t max_adv = out->ave_char_width;
    if (face->units_per_EM != 0 && face->max_advance_width > 0) {
        max_adv = std::max<std::int32_t>(
            max_adv,
            static_cast<std::int32_t>(roundDivAway(
                static_cast<long long>(face->max_advance_width) * size,
                static_cast<long long>(face->units_per_EM))));
    }
    out->max_char_width = max_adv;
    out->overhang = 0;
    return true;
}

}  // namespace

FontEngine::FontEngine() : impl_(new Impl()) {}

FontEngine::~FontEngine() {
    if (!impl_) return;
    if (impl_->lib != nullptr) {
        for (auto& entry : impl_->faces) {
            if (entry.second != nullptr) FT_Done_Face(entry.second);
        }
        impl_->faces.clear();
        for (auto& entry : impl_->memory_fonts) {
            if (entry.second.face != nullptr) FT_Done_Face(entry.second.face);
        }
        impl_->memory_fonts.clear();
        FT_Done_FreeType(impl_->lib);
    }
}

void FontEngine::clearCache() {
    if (!impl_) return;
    impl_->cache.clear();
    impl_->metrics_cache.clear();
}

bool FontEngine::available() {
    if (!impl_) return false;
    syncConfigEpoch(*impl_);
    if (!impl_->availability_known) {
        impl_->availability_known = true;
        impl_->available_value =
            faceForSize(*impl_, false, 16, FontFace::Host) != nullptr;
    }
    return impl_->available_value;
}

std::uint32_t FontEngine::addMemoryFont(const void* data, std::size_t size,
                                        std::string* family_out) {
    if (family_out != nullptr) family_out->clear();
    if (!impl_) return 0;
    if (data == nullptr || size == 0) {
        std::fprintf(stderr, "[font] AddFontMemResourceEx：内存字体字节为空（%zu）⇒ 不登记\n",
                     size);
        return 0;
    }
    if (ensureLibrary(*impl_) == nullptr) {
        std::fprintf(stderr, "[font] AddFontMemResourceEx：FreeType 起不来 ⇒ 内存字体不登记\n");
        return 0;
    }
    const std::uint8_t* first = static_cast<const std::uint8_t*>(data);
    Impl::MemoryFont font;
    font.bytes.assign(first, first + size);  // FT_New_Memory_Face 不拷贝数据
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(impl_->lib, font.bytes.data(),
                           static_cast<FT_Long>(font.bytes.size()), 0, &face) != 0 ||
        face == nullptr) {
        std::fprintf(stderr, "[font] AddFontMemResourceEx：%zu 字节的内存字体解析失败 ⇒ 不登记\n",
                     size);
        return 0;
    }
    font.face = face;
    font.family = (face->family_name != nullptr) ? face->family_name : std::string();
    const std::uint32_t id = impl_->next_memory_font_id++;
    const std::string family = font.family;
    impl_->memory_fonts.emplace(id, std::move(font));
    impl_->cache.clear();  // 新后备可能提供之前缓存成 `.notdef` 的码位
    if (family_out != nullptr) *family_out = family;
    return id;
}

bool FontEngine::removeMemoryFont(std::uint32_t id) {
    if (!impl_) return false;
    const auto it = impl_->memory_fonts.find(id);
    if (it == impl_->memory_fonts.end()) return false;
    if (it->second.face != nullptr) FT_Done_Face(it->second.face);
    impl_->memory_fonts.erase(it);
    impl_->cache.clear();
    return true;
}

std::size_t FontEngine::memoryFontCount() const {
    return impl_ ? impl_->memory_fonts.size() : 0;
}

std::string FontEngine::memoryFontFamily(std::size_t index) const {
    if (!impl_ || index >= impl_->memory_fonts.size()) return {};
    auto it = impl_->memory_fonts.begin();
    std::advance(it, static_cast<std::ptrdiff_t>(index));
    return it->second.family;
}

FontEngine::GlyphFallbackStats FontEngine::glyphFallbackStats() const {
    GlyphFallbackStats stats;
    if (!impl_) return stats;
    stats.fallback_uses = impl_->fallback_glyphs;
    stats.notdefs = impl_->notdef_glyphs;
    return stats;
}

std::uint64_t FontEngine::metricsHits() const { return impl_ ? impl_->metrics_hits : 0; }
std::uint64_t FontEngine::metricsMisses() const { return impl_ ? impl_->metrics_misses : 0; }

bool FontEngine::fontFileAvailable(bool bold, FontFace face) const {
    const FontConfig& cfg = fontConfig();
    if (face == FontFace::Std) {
        if (cfg.std_path.empty()) return false;
        if (!hostFileExists(cfg.std_path)) return false;
        if (!impl_) return false;
        return faceFromPath(*impl_, cfg.std_path, "标准") != nullptr;
    }
    const std::string& path =
        (bold && !cfg.bold_path.empty()) ? cfg.bold_path : cfg.regular_path;
    return hostFileExists(path);
}

bool FontEngine::glyph(char32_t cp, int pixel_size, bool bold, GlyphMask* out,
                       FontFace face) {
    if (out == nullptr) return false;
    if (!impl_) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    syncConfigEpoch(*impl_);
    FT_Face primary = faceForSize(*impl_, bold, size, face);
    if (primary == nullptr) {
        if (!impl_->warned_missing) {
            impl_->warned_missing = true;
            std::fprintf(stderr,
                         "[font] 没有可用的宿主字体（AGE_ENGINE_HOST_FONT_PATH）⇒ "
                         "GetGlyphOutlineA / GetTextMetricsA 返回失败\n");
        }
        return false;
    }
    std::vector<FT_Face> fallback_faces;
    for (auto& entry : impl_->memory_fonts) {
        Impl::MemoryFont& font = entry.second;
        if (font.face == nullptr) {
            fallback_faces.push_back(nullptr);
            continue;
        }
        if (font.pixel_size != size) {
            if (FT_Set_Pixel_Sizes(font.face, 0, static_cast<FT_UInt>(size)) != 0) {
                fallback_faces.push_back(nullptr);
                continue;
            }
            font.pixel_size = size;
        }
        fallback_faces.push_back(font.face);
    }
    const int fallback_count = static_cast<int>(fallback_faces.size());

    const bool primary_has_glyph =
        FT_Get_Char_Index(primary, static_cast<FT_ULong>(cp)) != 0;
    int provider = primary_has_glyph ? 0 : -1;
    for (int i = 0; provider < 0 && i < fallback_count; ++i) {
        FT_Face fb = fallback_faces[static_cast<std::size_t>(i)];
        if (fb != nullptr &&
            FT_Get_Char_Index(fb, static_cast<FT_ULong>(cp)) != 0) {
            provider = i + 1;
        }
    }
    const std::tuple<std::uint32_t, int, int, int, int> key{
        static_cast<std::uint32_t>(cp), size, bold ? 1 : 0,
        static_cast<int>(face), provider};
    const auto cached = impl_->cache.find(key);
    if (cached != impl_->cache.end()) {
        *out = cached->second;
        return true;
    }

    GlyphMask m;
    if (provider >= 0) {
        FT_Face chosen =
            provider == 0 ? primary : fallback_faces[static_cast<std::size_t>(provider - 1)];
        if (chosen == nullptr) {
            // 后备 face 字号设置失败：诚实按失败返回（调用方回退），不缓存坏值。
            return false;
        }
        if (!loadGlyphFor(chosen, cp, size, &m)) return false;
        if (provider > 0) ++impl_->fallback_glyphs;
    } else {
        ++impl_->notdef_glyphs;
        if (!impl_->warned_missing_glyph) {
            impl_->warned_missing_glyph = true;
            std::fprintf(stderr,
                         "[font] 缺字形：U+%04X（%dpx%s）—— 主字体与 %d 个后备字体都没有 "
                         "⇒ 画 .notdef（已计数）\n",
                         static_cast<unsigned>(cp), size, bold ? " bold" : "",
                         fallback_count);
        }
        if (!loadGlyphFor(primary, cp, size, &m)) return false;
    }
    impl_->cache.emplace(key, m);
    *out = std::move(m);
    return true;
}

bool FontEngine::metrics(int pixel_size, bool bold, HostTextMetrics* out,
                         FontFace face) {
    if (out == nullptr) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    if (!impl_) return false;
    syncConfigEpoch(*impl_);
    const std::tuple<int, int, std::string> key{size, bold ? 1 : 0,
                                                facePathFor(bold, face)};
    const auto cached = impl_->metrics_cache.find(key);
    if (cached != impl_->metrics_cache.end()) {
        ++impl_->metrics_hits;
        *out = cached->second;
        return true;
    }
    ++impl_->metrics_misses;
    if (!computeFaceMetrics(*impl_, bold, size, out, face)) return false;
    out->weight = 0;
    out->italic = 0;
    out->underlined = 0;
    out->struck_out = 0;
    if (impl_->metrics_cache.size() >= kMetricsCacheMax) {
        impl_->metrics_cache.clear();
    }
    impl_->metrics_cache.emplace(key, *out);
    return true;
}

bool FontEngine::naturalAverageWidth(int pixel_size, bool bold, int* numerator,
                                     int* denominator, FontFace face) {
    if (numerator != nullptr) *numerator = 0;
    if (denominator != nullptr) *denominator = 0;
    if (!impl_) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    syncConfigEpoch(*impl_);
    FT_Face ft = faceForSize(*impl_, bold, size, face);
    if (ft == nullptr) return false;
    return os2AverageWidth(ft, size, numerator, denominator);
}

}  // namespace age::runtime
