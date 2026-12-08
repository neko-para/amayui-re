// emulator-lift · 宿主 GDI 字体 / 文本层（P2）——实现
//
// ★ 见 `font.h` 的口径。这里只有四件事：
//   ① FreeType 桥（face / size / metrics / 覆盖率）＋ 纯档的合成接缝；
//   ② GDI 对象表（DC / 字体）落在现有 `HandleTable` 上的 helper；
//   ③ **唯一**的取字/推进路径 `gdiGlyph`（GGO / extent / TextOut 都从它派生）；
//   ④ GGO 的格式算术（`gdiPackGlyph`，纯函数）与写表面（`gdiDrawText`）。
// ★ ⛔ 这里不出现 Win32 形状（参数解包 / 返回值约定 / 句柄校验的响亮失败）——那些在 shims/。
#include "host/font.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <optional>
#include <tuple>
#include <utility>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H  // TT_OS2（xAvgCharWidth）/ FT_SFNT_OS2

#include "core/cp932.h"
#include "host/pixel_format.h"
#include "core/vfs.h"  // openHostFileUtf8（Windows 的 UTF-8 路径）

namespace lift {

// =======================================================================================
// ★ 临时诊断层（`LIFT_TEXT_TRACE=1`；默认零输出）—— 只为「读档标题乱码」这一单取证。
//   ⛔ 不改行为；取证结束后可整段删（调用点各 1 个 `if (textTraceEnabled())`）。
// =======================================================================================
bool textTraceEnabled() {
    static const bool on = std::getenv("LIFT_TEXT_TRACE") != nullptr;
    return on;
}

void textTrace(const char* fmt, ...) {
    if (!textTraceEnabled()) return;
    std::fputs("[text-trace] ", stderr);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

void traceCp932Walk(const char* who, std::string_view bytes) {
    if (!textTraceEnabled()) return;
    const std::uint8_t* p = reinterpret_cast<const std::uint8_t*>(bytes.data());
    std::size_t off = 0;
    int index = 0;
    textTrace("%s: walk len=%zu", who, bytes.size());
    while (off < bytes.size() && index < 96) {
        char16_t wide = 0;
        const int consumed = cp932Decode(p + off, bytes.size() - off, &wide);
        textTrace("%s: cp[%d] off=+%zu consumed=%d cp=U+%04X", who, index, off, consumed,
                  static_cast<unsigned>(wide));
        if (consumed <= 0) break;  // 非法序列：真路径也是"按 Windows 口径跳过 1 字节"
        off += static_cast<std::size_t>(consumed);
        ++index;
    }
}

namespace {

// ---------------------------------------------------------------------------------------
// 配置（进程级；CLI 在 Machine 之前调 `fontSetConfig`）
// ---------------------------------------------------------------------------------------
std::string boldPathFor(const std::string& regular) {
    if (regular.empty()) return {};
    const std::size_t dot = regular.rfind(".ttf");
    if (dot == std::string::npos) return regular;
    return regular.substr(0, dot) + "-Bold.ttf";
}

FontConfig makeDefaultConfig() {
    FontConfig cfg;
#ifdef LIFT_HOST_FONT_PATH
    cfg.regular_path = LIFT_HOST_FONT_PATH;
#endif
    cfg.bold_path = boldPathFor(cfg.regular_path);
    return cfg;
}

FontConfig g_config = makeDefaultConfig();

// ★ 配置代际：`fontSetConfig` 每次 +1。各 FontEngine 在自己的取字 / 度量入口比对它 ——
//   不一致就清掉两级缓存（字形 + 度量）。这是 `fontSetConfig` **唯一的**失效钩子：
//   它没有引擎清单可遍历（配置是进程级、引擎是每 Machine 一台），所以用代际而不是回调。
std::uint64_t g_config_epoch = 1;

bool hostFileExists(const std::string& path) {
    if (path.empty()) return false;
    std::FILE* f = openHostFileUtf8(path, "rb");
    if (!f) return false;
    std::fclose(f);
    return true;
}

// note: 诊断日志只在**第一次**失败时打，避免每个字都刷屏；返回值仍是 false（调用方必须失败返回）。

struct Rgb {
    int r = 255;
    int g = 255;
    int b = 255;
};

Rgb decodeColor(std::uint32_t colorref) {
    Rgb c;
    c.r = static_cast<int>(colorref & 0xFFu);
    c.g = static_cast<int>((colorref >> 8) & 0xFFu);
    c.b = static_cast<int>((colorref >> 16) & 0xFFu);
    return c;
}

// 通道换算走 runtime/pixel_format（唯一一份，⛔ 这里不再保留 maskShift/maskBits 的副本）

std::uint32_t readSurfacePixel(const GuestSurface& s, const std::uint8_t* base, int x, int y) {
    const std::size_t off = static_cast<std::size_t>(y) * s.pitch +
                            static_cast<std::size_t>(x) * s.format.bytesPerPixel();
    std::uint32_t value = 0;
    std::memcpy(&value, base + off, s.format.bytesPerPixel());
    return value;
}

void storeSurfacePixel(const GuestSurface& s, std::uint8_t* base, int x, int y, std::uint32_t value) {
    const std::size_t off = static_cast<std::size_t>(y) * s.pitch +
                            static_cast<std::size_t>(x) * s.format.bytesPerPixel();
    std::memcpy(base + off, &value, s.format.bytesPerPixel());
}

// 表面像素 = 通道掩码解码后的 RGB；混合后按同一组掩码编回去（16/24/32bpp 同一份算式）。
void blendSurfacePixel(GuestSurface& s, std::uint8_t* base, int x, int y, const Rgb& color,
                       int coverage, std::uint32_t* written) {
    if (x < 0 || y < 0 || x >= s.width || y >= s.height) return;
    if (coverage <= 0) return;
    if (coverage > 255) coverage = 255;
    const std::uint32_t before = readSurfacePixel(s, base, x, y);
    const int dr = pixel_format::expandChannelGdi(before, s.format.rmask);
    const int dg = pixel_format::expandChannelGdi(before, s.format.gmask);
    const int db = pixel_format::expandChannelGdi(before, s.format.bmask);
    const int keep = 255 - coverage;
    const int r = (color.r * coverage + dr * keep) / 255;
    const int g = (color.g * coverage + dg * keep) / 255;
    const int b = (color.b * coverage + db * keep) / 255;
    std::uint32_t out = before & ~(s.format.rmask | s.format.gmask | s.format.bmask);
    out |= pixel_format::packChannelGdi(r, s.format.rmask);
    out |= pixel_format::packChannelGdi(g, s.format.gmask);
    out |= pixel_format::packChannelGdi(b, s.format.bmask);
    storeSurfacePixel(s, base, x, y, out);
    if (written) ++*written;
}

void fillSurfaceRect(GuestSurface& s, std::uint8_t* base, int x0, int y0, int w, int h,
                     const Rgb& color) {
    const std::uint32_t solid = pixel_format::packChannelGdi(color.r, s.format.rmask) |
                                pixel_format::packChannelGdi(color.g, s.format.gmask) |
                                pixel_format::packChannelGdi(color.b, s.format.bmask);
    for (int row = 0; row < h; ++row) {
        const int y = y0 + row;
        if (y < 0 || y >= s.height) continue;
        for (int col = 0; col < w; ++col) {
            const int x = x0 + col;
            if (x < 0 || x >= s.width) continue;
            storeSurfacePixel(s, base, x, y, solid);
        }
    }
}

}  // namespace

// =======================================================================================
// 配置
// =======================================================================================
FontConfig fontDefaultConfig() { return makeDefaultConfig(); }

void fontSetConfig(const FontConfig& cfg) {
    g_config = cfg;
    if (g_config.bold_path.empty()) g_config.bold_path = boldPathFor(g_config.regular_path);
    ++g_config_epoch;  // ★ 换配置 ⇒ 所有 FontEngine 的缓存作废（在各自入口比对，见 `syncConfigEpoch`）
}

const FontConfig& fontConfig() { return g_config; }

int fontBaselineLiftForPixelSize(int pixel_size) {
    // ★ 返回值**就是**施加量：同一字号下所有字形共用它（⛔ 不按字形的 `ascent − bitmap_top`
    //   再夹一次 —— 用户 2026-11-18 裁决：基线一致性优先于绝对不裁）。
    const FontConfig& cfg = fontConfig();
    if (cfg.baseline_lift == 0) return 0;                      // 0 = 关：逐字号都 0（A/B 的 off 臂）
    if (!cfg.baseline_lift_by_size) return cfg.baseline_lift;  // 旧行为：全字号常量（A/B 的 legacy 臂）
    // ★ 表键 = `glyph()` 里 clamp 后的 size（与字形缓存键同一维；⛔ 不用裸 lfHeight）。
    const int px = std::clamp(pixel_size, 1, 512);
    for (const BaselineLiftRow& row : kBaselineLiftBySize) {
        if (px <= row.max_px) return row.lift;
    }
    return cfg.baseline_lift;  // 默认行**派生**自配置（⛔ 不抄字面 2）
}

// =======================================================================================
// ★ GDI `lfWidth` 的横向缩放（纯函数；口径见 font.h）
// =======================================================================================
namespace {

// 四舍五入（.5 远离 0）。`num/den` 可负（origin_x）；den 恒 > 0（调用方保证）。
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

int fontWidthScaleValue(int base, int natural_num, int natural_den, int lf_width) {
    // `lf_width == 0` = 自然宽度（默认路径）⇒ 原样。分母非正 ⇒ 没有自然平均（⛔ 不除 0）。
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) return base;
    // `lf_width` 可以是 INT_MIN ⇒ 升 long long 再取绝对值。
    const long long width = lf_width < 0 ? -static_cast<long long>(lf_width) : lf_width;
    if (width == 0) return base;
    // base × |w| / (num/den) = base × |w| × den / num。量级：2^15 × 2^31 × 2^16 < 2^63。
    const long long numerator = static_cast<long long>(base) * width * natural_den;
    return clampToInt(roundDivAway(numerator, natural_num));
}

int fontWidthScaleAdvance(int base_advance, int natural_num, int natural_den, int lf_width) {
    // `lf_width == 0` 是**默认路径** ⇒ 逐字节原样返回（含 0 / 负 base）。
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) return base_advance;
    const int scaled = fontWidthScaleValue(base_advance, natural_num, natural_den, lf_width);
    // GDI 的推进不为 0：`lfWidth != 0` 时至少 1 px（默认路径不夹，避免改变 0 的语义）。
    return scaled < 1 ? 1 : scaled;
}

void fontWidthScaleGlyph(const GlyphMask& in, int natural_num, int natural_den, int lf_width,
                         GlyphMask* out) {
    if (out == nullptr) return;
    if (lf_width == 0 || natural_num <= 0 || natural_den <= 0) {
        *out = in;
        return;
    }
    const int old_w = in.black_box_x;
    const int old_h = in.black_box_y;
    GlyphMask m;
    // 黑框宽 / origin.x / advance 用**同一个比例**（round）；纵向一格不动。
    m.black_box_x = fontWidthScaleValue(old_w, natural_num, natural_den, lf_width);
    if (old_w > 0 && m.black_box_x < 1) m.black_box_x = 1;  // 有墨迹的字形别缩成 0 宽
    m.black_box_y = old_h;
    m.origin_x = fontWidthScaleValue(in.origin_x, natural_num, natural_den, lf_width);
    m.origin_y = in.origin_y;
    m.advance = std::max(1, fontWidthScaleValue(in.advance, natural_num, natural_den, lf_width));
    const int new_w = m.black_box_x;
    if (new_w == old_w || old_h <= 0) {
        // 比例 1（或空字形）：覆盖率逐字节不变。
        m.coverage = in.coverage;
        *out = std::move(m);
        return;
    }
    if (new_w <= 0 || old_w <= 0) {
        m.coverage.clear();
        *out = std::move(m);
        return;
    }
    if (in.coverage.size() < static_cast<std::size_t>(old_w) * static_cast<std::size_t>(old_h)) {
        // 输入自相矛盾（黑框与覆盖率长度对不上）：⛔ 不越界读，原样返回（调用方按原 mask 打包会失败）。
        *out = in;
        return;
    }
    // 最近邻 + 中心采样：目标 x 的中心 (x+0.5)/new_w 映射回源列。
    // ★ old_w == new_w 时上式恒等（已提前返回）⇒ 比例 1 的路径逐字节不变。
    m.coverage.assign(static_cast<std::size_t>(new_w) * static_cast<std::size_t>(old_h), 0);
    for (int y = 0; y < old_h; ++y) {
        const std::size_t src_row = static_cast<std::size_t>(y) * static_cast<std::size_t>(old_w);
        const std::size_t dst_row = static_cast<std::size_t>(y) * static_cast<std::size_t>(new_w);
        for (int x = 0; x < new_w; ++x) {
            int sx = static_cast<int>((static_cast<long long>(2 * x + 1) * old_w) / (2 * new_w));
            if (sx < 0) sx = 0;
            if (sx >= old_w) sx = old_w - 1;
            m.coverage[dst_row + static_cast<std::size_t>(x)] =
                in.coverage[src_row + static_cast<std::size_t>(sx)];
        }
    }
    *out = std::move(m);
}

// =======================================================================================
// FontEngine
// =======================================================================================
struct FontEngine::Impl {
    FT_Library lib = nullptr;
    bool lib_tried = false;
    std::map<std::string, FT_Face> faces;   // host path → face（生命周期 = 本对象）
    std::map<std::string, int> face_size;   // host path → 当前 pixel size
    // ★ 字形缓存键 = `(cp, size, bold, face, provider)`。`face` = 请求的**主 face 选择器**
    //   （0 = Host、1 = Std；`Std` 不可用而退回 Host 时仍记 1 —— 那次解析的"提供者"确实是 Std 通道的
    //   退路，键多一维不会串值）。`provider` = 这个字形**最终由谁提供**
    //   （0 = 主 face、1+i = 第 i 个后备、-1 = 都缺 ⇒ `.notdef`）。⛔ 少 provider 这一维时，同一码位今天
    //   由后备提供、明天由主 face 提供（换字体 / 后备增减）就会拿到另一条来源的位图；
    //   ⛔ 少 face 这一维时 host 与 jp 的同一个码位会互相命中（两套字形会串）。
    //   当前后备增减 / 配置换代都会清表，这两维是"清表之外还有一层"（键自描述，便于 trace）。
    std::map<std::tuple<std::uint32_t, int, int, int, int>, GlyphMask> cache;  // (cp, size, bold, face, provider)
    // ★ `metrics()` 的缓存：键 = `metrics` 的**输入集** `(clamp 后像素字号, bold, 字体路径)`。
    //   ⛔ 不用 HDC 做键 —— 同一个屏幕 DC 上会被换字体量不同字号（`gdi32_object.cpp` 的 SelectObject
    //   路径），键里少一维就把小字号的 ascent 复用给大字号（差 8px，见 `.tmp/task3-report.md` §2）。
    //   值只放 FT 派生段（weight / italic / underlined / struck_out 每次仍从 desc 覆盖）。
    std::map<std::tuple<int, int, std::string>, HostTextMetrics> metrics_cache;
    std::uint64_t metrics_hits = 0;
    std::uint64_t metrics_misses = 0;
    std::uint64_t config_epoch = 0;  // 与 `g_config_epoch` 不一致 ⇒ 清表（见 `syncConfigEpoch`）
    FontEngine::MetricsSourceForTest metrics_source = nullptr;  // 纯档接缝（生产恒 nullptr）
    void* metrics_source_user = nullptr;
    // ★ 内存字体（`AddFontMemResourceEx` 送进来的游戏字体）：**只当缺字后备**。
    //   键 = 稳定 id（单调递增 ⇒ map 的遍历顺序 = 登记顺序）。`bytes` 必须活到 `FT_Done_Face`：
    //   `FT_New_Memory_Face` **不拷贝**数据（face 直接指向这块缓冲）。
    struct MemoryFont {
        std::vector<std::uint8_t> bytes;
        FT_Face face = nullptr;
        int pixel_size = 0;  // 已经 `FT_Set_Pixel_Sizes` 设过的字号（0 = 还没设）
        std::string family;
    };
    std::map<std::uint32_t, MemoryFont> memory_fonts;
    std::uint32_t next_memory_font_id = 1;
    std::optional<FontEngine::GlyphSourceForTest> glyph_source;  // 纯档接缝（生产恒 nullopt）
    std::uint64_t fallback_glyphs = 0;  // 由后备字体提供的字形（按解析计）
    std::uint64_t notdef_glyphs = 0;    // 主 face + 全部后备都缺 ⇒ 画 `.notdef`（按解析计）
    bool warned_missing_glyph = false;
    bool warned_missing = false;
    bool warned_bold = false;
    // ★ OS/2 缺失（`tmAveCharWidth` 退回 'M' 的 advance）：每台引擎只 warn 一次。
    bool warned_os2 = false;
    // ★ 标准 face（`--std-font` / `LIFT_STD_FONT_PATH` / 系统字体）的一次性诊断
    //   （每台引擎各一次；⛔ 不按帧 / 按字刷屏）。
    bool warned_std_missing = false;       // 路径非空但文件不存在
    bool warned_std_unparseable = false;   // 文件在但 FreeType 解析失败
};

// 度量缓存上限：条目数天然是个位数（字号 × regular/bold），到顶**整表 clear**（不做 LRU、不引依赖）。
constexpr std::size_t kMetricsCacheMax = 64;

namespace {

// 代际变了（= `fontSetConfig` 跑过）⇒ 两级缓存全清。`baseline_lift` 也在这里面（它被烘进字形的
// `origin_y`），所以改 lift 之后必须清字形缓存，否则 A/B 对照档会拿到旧 origin。
void syncConfigEpoch(FontEngine::Impl& impl) {
    if (impl.config_epoch == g_config_epoch) return;
    impl.config_epoch = g_config_epoch;
    impl.cache.clear();
    impl.metrics_cache.clear();
}

FT_Library ensureLibrary(FontEngine::Impl& impl) {
    if (!impl.lib_tried) {
        impl.lib_tried = true;
        if (FT_Init_FreeType(&impl.lib) != 0) impl.lib = nullptr;
    }
    return impl.lib;
}

// ★ 临时诊断用：`face->charmap` 在 `face->charmaps[0..num_charmaps)` 里的下标（-1 = 没有）。
int traceCharmapIndex(FT_Face face) {
    if (face == nullptr || face->charmap == nullptr) return -1;
    for (int i = 0; i < face->num_charmaps; ++i) {
        if (face->charmaps[i] == face->charmap) return i;
    }
    return -1;
}

// `label` 只用于**失败诊断**（宿主 / 标准（--std-font））。成功路径不打印任何东西 ——
//   std 成功的那一行由 `stdFaceForSize` 一次性打（带 family）。
FT_Face faceFromPath(FontEngine::Impl& impl, const std::string& path, const char* label = "宿主") {
    if (path.empty()) return nullptr;
    const auto it = impl.faces.find(path);
    if (it != impl.faces.end()) return it->second;
    if (ensureLibrary(impl) == nullptr) return nullptr;
    FT_Face face = nullptr;
    if (FT_New_Face(impl.lib, path.c_str(), 0, &face) != 0 || face == nullptr) {
        std::fprintf(stderr, "[font] 无法加载%s字体：%s（GDI 文本路径会**明确失败**，不画空白）\n",
                     label, path.c_str());
        return nullptr;
    }
    impl.faces.emplace(path, face);
    if (textTraceEnabled()) {
        // 假设 ② 的判据：这个 face 里到底有几张 cmap 子表、各自 platform/encoding 是什么，
        // FreeType 默认**选中**了哪一张（`face->charmap`）。平台 1 = Mac（cnjp 重写时被跳过的那张）。
        textTrace("face %s: num_charmaps=%d selected=%d", path.c_str(), face->num_charmaps,
                  traceCharmapIndex(face));
        for (int i = 0; i < face->num_charmaps; ++i) {
            const FT_CharMap c = face->charmaps[i];
            textTrace("  charmap[%d] platformID=%u encodingID=%u ft_encoding=0x%08X", i,
                      static_cast<unsigned>(c->platform_id), static_cast<unsigned>(c->encoding_id),
                      static_cast<unsigned>(c->encoding));
        }
    }
    return face;
}

// `metrics` 缓存键里的"字体路径" = 这次**请求**要用的那份 face 的路径（与 `faceForSize` 的取法一致：
// bold 且 bold 为空 ⇒ 常规；bold 文件**存在但加载失败**时 `faceForSize` 会回退常规字面，而这里仍是
// bold_path ⇒ 那种情况下会多出一条**重复条目**（值由同一个 face 算出，数值不会串）。
// ⛔ 但**不能**把这一维去掉改成裸字号当键：bold/常规是两份 face（ascent 与 'M'/漢/あ 的 advance 都不同）。
// ★ `Std`：键用 `std_path`；未配置（空）时**退回宿主键**（那时两个选择器字面上就是同一份 face ⇒
//   共用缓存条目是精确的，也保证"缺省时 Std 与 Host 同字宽"不是靠两套数值碰巧相等）。
std::string facePathFor(bool bold, FontFace face = FontFace::Host) {
    const FontConfig& cfg = fontConfig();
    if (face == FontFace::Std && !cfg.std_path.empty()) return cfg.std_path;
    std::string path = bold ? cfg.bold_path : cfg.regular_path;
    if (path.empty()) path = cfg.regular_path;
    return path;
}

// `Std` 主 face 的解析（**不**退回到宿主；调用方负责退回）。返回值：
//   · 非空 = 可用的标准 face（已按 `pixel_size` 设好字号）；
//   · 空   = 未配置 / 文件不存在 / FreeType 解析失败 —— 每种都只打**一行**诊断（首次）。
// ★ 诊断只打一次：UI 文本可能出现在每帧的每个文本上，⛔ 不能按调用刷屏（AGENTS.md §12.8 第 3 条）。
// ★ 首次成功加载打一行 `[font] std face: family=… path=…`（**进程级一次**；e2e 的判据是这一行）。
// ★ 未配置也只在进程里 warn 一次（配置是进程级的；HUD / 插件各有引擎时不应刷两行）。
bool g_logged_std_face = false;
bool g_warned_std_unconfigured = false;
FT_Face stdFaceForSize(FontEngine::Impl& impl, int pixel_size) {
    const FontConfig& cfg = fontConfig();
    if (cfg.std_path.empty()) {
        if (!g_warned_std_unconfigured) {
            g_warned_std_unconfigured = true;
            std::fprintf(stderr,
                         "[font] 标准 face 未配置（--std-font <绝对路径>；缺省查找也没找到系统字体）"
                         "⇒ 插件/UI 绘制退回宿主 face\n");
        }
        return nullptr;
    }
    if (!hostFileExists(cfg.std_path)) {
        if (!impl.warned_std_missing) {
            impl.warned_std_missing = true;
            std::fprintf(stderr,
                         "[font] --std-font 文件不存在：%s ⇒ 标准 face 退回宿主 face（不崩）\n",
                         cfg.std_path.c_str());
        }
        return nullptr;
    }
    // 文件在 ⇒ 让 FreeType 真解析（坏文件由 `faceFromPath` 打它自己那一行；⛔ 不假装可用）。
    FT_Face face = faceFromPath(impl, cfg.std_path, "标准（--std-font）");
    if (face == nullptr) {
        if (!impl.warned_std_unparseable) {
            impl.warned_std_unparseable = true;
            std::fprintf(stderr,
                         "[font] --std-font 无法解析：%s ⇒ 标准 face 退回宿主 face（不崩）\n",
                         cfg.std_path.c_str());
        }
        return nullptr;
    }
    const auto it = impl.face_size.find(cfg.std_path);
    if (it == impl.face_size.end() || it->second != pixel_size) {
        if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixel_size)) != 0) return nullptr;
        impl.face_size[cfg.std_path] = pixel_size;
    }
    if (!g_logged_std_face) {
        g_logged_std_face = true;
        // ★ 一次性 readout（⛔ 不是周期输出）：e2e 的判据是"日志里的 family 就是那张标准字体"，
        //   不必靠截图颜色猜（`docs/03-emulator/fonts.md` 的读法）。
        std::fprintf(stderr, "[font] std face: family=\"%s\" path=%s\n",
                     face->family_name != nullptr ? face->family_name : "", cfg.std_path.c_str());
    }
    return face;
}

// 取（并切换）一个字号的 face。bold 缺字体文件时回退常规字面（与 emulator-cxx 同口径）。
// ★ `face == Std`：`stdFaceForSize` 失败 ⇒ **退回 Host**（口径见 `FontConfig::std_path`）；
//   `bold` 对 Std 不另取文件（标准 face 只有一个路径；粗体请求用同一份 —— d.ts 只声明 `font`，
//   ⛔ 不声明 std 的粗体档）。
FT_Face faceForSize(FontEngine::Impl& impl, bool bold, int pixel_size, FontFace face = FontFace::Host) {
    if (face == FontFace::Std) {
        if (FT_Face std = stdFaceForSize(impl, pixel_size)) return std;
        // 退回宿主（与"没配置标准 face"同一条；诊断已由 `stdFaceForSize` 打过）。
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
        if (FT_Set_Pixel_Sizes(face_obj, 0, static_cast<FT_UInt>(pixel_size)) != 0) return nullptr;
        impl.face_size[path] = pixel_size;
    }
    return face_obj;
}

std::int32_t advanceOf(FT_Face face, std::uint32_t cp) {
    if (FT_Load_Char(face, static_cast<FT_ULong>(cp), FT_LOAD_DEFAULT) != 0) return 0;
    return static_cast<std::int32_t>(face->glyph->advance.x >> 6);
}

// ★ GDI `tmAveCharWidth` 的真值来源：OS/2 表的 `xAvgCharWidth`（**字体单位**）。
//   返回**未取整**的像素平均值（精确有理数 `numerator / denominator`）：
//   `xAvgCharWidth × ppem / units_per_EM`（Amayui CN regular @30px = 640×30/1000 = 19.2）。
//   ⛔ 不是 'M' 的 advance（30px 下 27）；GDI 也不用取整后的 19 当缩放分母（见 font.h）。
//   false = 该 face 没有可用的 OS/2（version==0xFFFF / 缺表 / xAvg<=0 / upem==0）。
bool os2AverageWidth(FT_Face face, int pixel_size, int* numerator, int* denominator) {
    if (face == nullptr || pixel_size <= 0) return false;
    const FT_UInt upem = face->units_per_EM;
    if (upem == 0) return false;
    const TT_OS2* os2 = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(face, FT_SFNT_OS2));
    if (os2 == nullptr || os2->version == 0xFFFF || os2->xAvgCharWidth <= 0) return false;
    const long long num = static_cast<long long>(os2->xAvgCharWidth) * pixel_size;
    if (num <= 0 || num > 0x7FFFFFFFll) return false;
    if (numerator != nullptr) *numerator = static_cast<int>(num);
    if (denominator != nullptr) *denominator = static_cast<int>(upem);
    return true;
}

// 自然平均宽取整（= GDI `tmAveCharWidth`）：四舍五入。19.2 ⇒ 19、19.83 ⇒ 20、12.8 ⇒ 13。
int os2AveragePixels(FT_Face face, int pixel_size, bool* has_os2) {
    int num = 0;
    int den = 0;
    const bool ok = os2AverageWidth(face, pixel_size, &num, &den);
    if (has_os2 != nullptr) *has_os2 = ok;
    if (!ok) return 0;
    return static_cast<int>(roundDivAway(num, den));
}

// ★ 推进 = **floor**(26.6)：`>> 6`（不是四舍五入）。extent / GGO / TextOut 共用它（`gdiGlyph` 是唯一路径）。
//   合成字形也走这里（26.6 的 6*64+32 ⇒ 6）⇒ 变异"floor→round"在 pure 档就能红。
int advancePixels(std::int64_t advance_266) { return static_cast<int>(advance_266 >> 6); }

// 纯档的合成字形：确定性、与字体文件无关。
//   advance = 6（= floor(6.5px)；26.6 的 6*64+32 ⇒ `>>6` 得 6，**四舍五入**会变 7 ⇒ 变异条目）
//   origin.x 依赖 cp 的奇偶（奇数 = -1，覆盖"负 origin 也要如实写出"这条）
//   覆盖率里 (0,0) 恒为 255 ⇒ GRAY4 的最大级必须是 16、GRAY8 必须是 64（值域用例靠它）
GlyphMask syntheticMask(char32_t cp, int pixel_size) {
    const std::uint32_t v = static_cast<std::uint32_t>(cp);
    GlyphMask m;
    m.black_box_x = 5 + static_cast<int>(v % 3u);
    m.black_box_y = std::max(1, pixel_size);
    m.origin_x = (v & 1u) ? 1 : -1;
    m.origin_y = m.black_box_y;
    m.advance = advancePixels(6 * 64 + 32);  // 26.6 的 6.5px ⇒ floor = 6
    m.coverage.assign(static_cast<std::size_t>(m.black_box_x) * static_cast<std::size_t>(m.black_box_y),
                      0);
    for (int y = 0; y < m.black_box_y; ++y) {
        for (int x = 0; x < m.black_box_x; ++x) {
            m.coverage[static_cast<std::size_t>(y) * m.black_box_x + x] =
                static_cast<std::uint8_t>((x * 37 + y * 53 + static_cast<int>(v) * 11) & 0xFF);
        }
    }
    m.coverage[0] = 255;
    return m;
}

// 把一个已渲染的 FT glyph slot 拷成 `GlyphMask`（连续覆盖率 + 黑框/origin/advance）。
// ★ 真字体档的**唯一**位移点在这里（基线补偿）：主 face 与后备 face 都走同一个位移，否则同一行里的
//   ♡ 会比相邻汉字低 N px（"位移只在一处"这条口径不变）。
// ★ 施加量 = **按像素字号查表**（`fontBaselineLiftForPixelSize`），同一字号下所有字形完全一致。
//   ⛔ **不做逐字型夹取**（用户 2026-11-18 裁决，`REQ-01M7Q9C16JR9ATFJK11A873B26`）：
//   按 `ascent − bitmap_top` 逐字型收紧会让同一行里的「天」与「結」抬不同的量 ⇒ 基线错位，
//   比顶部被裁更糟。行框余量只在**测试 / 文档**里当采样读数用，⛔ 不进产品判定。
bool buildMaskFromSlot(const FT_GlyphSlot slot, int pixel_size, GlyphMask* out) {
    if (slot == nullptr || out == nullptr) return false;
    const FT_Bitmap& bitmap = slot->bitmap;
    GlyphMask m;
    m.black_box_x = static_cast<int>(bitmap.width);
    m.black_box_y = static_cast<int>(bitmap.rows);
    m.origin_x = slot->bitmap_left;
    m.origin_y = slot->bitmap_top + fontBaselineLiftForPixelSize(pixel_size);
    // ★ 推进 = **floor**(26.6)：`>> 6`（不是四舍五入）。extent / GGO / TextOut 共用它。
    m.advance = advancePixels(slot->advance.x);
    const std::size_t count =
        static_cast<std::size_t>(m.black_box_x) * static_cast<std::size_t>(m.black_box_y);
    m.coverage.assign(count, 0);
    if (count != 0 && bitmap.buffer != nullptr) {
        for (int row = 0; row < m.black_box_y; ++row) {
            const std::uint8_t* src = bitmap.buffer + static_cast<std::ptrdiff_t>(row) * bitmap.pitch;
            for (int col = 0; col < m.black_box_x; ++col) {
                std::uint8_t value = 0;
                if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
                    value = ((src[col >> 3] >> (7 - (col & 7))) & 1u) != 0 ? 255 : 0;
                } else if (bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) {
                    value = src[static_cast<std::size_t>(col) * 4 + 3];
                } else {
                    value = src[col];
                }
                m.coverage[static_cast<std::size_t>(row) * m.black_box_x + col] = value;
            }
        }
    }
    *out = std::move(m);
    return true;
}

// 一个来源（主 face = slot 0；后备 = slot 1+i）**有没有**这个码位的字形。
// ★ 判据只能是 `FT_Get_Char_Index != 0`：`FT_Load_Char` 对缺字**不报错**（加载 glyph 0 = `.notdef`
//   并返回 0）⇒ 拿 load 的返回值判"有字形"会把 `.notdef` 当成功画出去（`docs/03-emulator/fonts.md` §4.3）。
std::uint32_t glyphIndexFor(FontEngine::Impl& impl, FT_Face face, int slot, char32_t cp) {
    if (impl.glyph_source.has_value()) {
        const FontEngine::GlyphSourceForTest& src = *impl.glyph_source;
        return src.char_index != nullptr ? src.char_index(src.user, slot, cp) : 0u;
    }
    if (face == nullptr) return 0;
    return static_cast<std::uint32_t>(FT_Get_Char_Index(face, static_cast<FT_ULong>(cp)));
}

// 从**指定来源**载入字形。false = FT 载入失败（⛔ 与"缺字"是两回事：缺字由 `glyphIndexFor` 判）。
//   ★ 缺字时 `FT_Load_Char` 仍成功并给出 glyph 0（`.notdef`）—— 这条路径只在"都缺 ⇒ 诚实画
//   `.notdef`"时被调用（那里已记账 + warn），⛔ 不是它的判据。
bool loadGlyphFor(FontEngine::Impl& impl, FT_Face face, int slot, char32_t cp, int size,
                  bool bold, GlyphMask* out) {
    if (impl.glyph_source.has_value()) {
        const FontEngine::GlyphSourceForTest& src = *impl.glyph_source;
        return src.load != nullptr && src.load(src.user, slot, cp, size, bold, out);
    }
    if (face == nullptr) return false;
    (void)bold;  // 粗体是"用哪份 face"的选择，不是单次 load 的参数
    if (FT_Load_Char(face, static_cast<FT_ULong>(cp), FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) {
        return false;
    }
    return buildMaskFromSlot(face->glyph, size, out);
}

}  // namespace

FontEngine::FontEngine() : impl_(new Impl()) {}
FontEngine::~FontEngine() {
    if (!impl_) return;
    for (auto& entry : impl_->faces) {
        if (entry.second != nullptr) FT_Done_Face(entry.second);
    }
    impl_->faces.clear();
    // ★ 内存字体：先 `FT_Done_Face` 再放掉字节（face 指向 `bytes` 的缓冲）。
    for (auto& entry : impl_->memory_fonts) {
        if (entry.second.face != nullptr) FT_Done_Face(entry.second.face);
    }
    impl_->memory_fonts.clear();
    if (impl_->lib != nullptr) FT_Done_FreeType(impl_->lib);
}

void FontEngine::setSyntheticForTest(bool on) {
    synthetic_ = on;
    if (!impl_) return;
    // ★ 合成档与真字体档的**签名不同**（合成：height=size+2 / ascent=size / ave=6）⇒ 切档必须把
    //   **两级**缓存都清掉，否则合成的度量会被真字体调用复用（反之亦然）。
    impl_->cache.clear();
    impl_->metrics_cache.clear();
}

void FontEngine::clearCache() {
    if (!impl_) return;
    impl_->cache.clear();
    impl_->metrics_cache.clear();
}

void FontEngine::setMetricsSourceForTest(MetricsSourceForTest fn, void* user) {
    if (!impl_) return;
    impl_->metrics_source = fn;
    impl_->metrics_source_user = user;
    impl_->metrics_cache.clear();  // 换源 ⇒ 旧结果作废（否则守卫会先命中旧条目）
}

std::uint32_t FontEngine::addMemoryFont(const void* data, std::size_t size, std::string* family_out) {
    if (family_out != nullptr) family_out->clear();
    if (!impl_) return 0;
    if (data == nullptr || size == 0) {
        std::fprintf(stderr, "[font] AddFontMemResourceEx：内存字体字节为空（%zu）⇒ 不登记\n", size);
        return 0;
    }
    if (ensureLibrary(*impl_) == nullptr) {
        std::fprintf(stderr, "[font] AddFontMemResourceEx：FreeType 起不来 ⇒ 内存字体不登记\n");
        return 0;
    }
    const std::uint8_t* first = static_cast<const std::uint8_t*>(data);
    Impl::MemoryFont font;
    // ★ **拷贝**：guest 的内存在 `AddFontMemResourceEx` 返回后随时会被释放 / 复用；`FT_New_Memory_Face`
    //   不拷贝数据，所以 face 指向的必须是我们自己的这份缓冲。
    font.bytes.assign(first, first + size);
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(impl_->lib, font.bytes.data(), static_cast<FT_Long>(font.bytes.size()), 0,
                           &face) != 0 ||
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
    // ★ 之前缓存下来的 `.notdef`（或"由别的后备提供"）不能继续命中：新后备可能正好能提供这些字形。
    impl_->cache.clear();
    if (family_out != nullptr) *family_out = family;
    return id;
}

bool FontEngine::removeMemoryFont(std::uint32_t id) {
    if (!impl_) return false;
    const auto it = impl_->memory_fonts.find(id);
    if (it == impl_->memory_fonts.end()) return false;
    if (it->second.face != nullptr) FT_Done_Face(it->second.face);
    impl_->memory_fonts.erase(it);
    impl_->cache.clear();  // 后备集合变了 ⇒ 旧字形（可能是它提供的）作废
    return true;
}

std::size_t FontEngine::memoryFontCount() const { return impl_ ? impl_->memory_fonts.size() : 0; }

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

void FontEngine::setGlyphSourceForTest(const GlyphSourceForTest& src) {
    if (!impl_) return;
    if (src.char_index == nullptr && src.load == nullptr) {
        impl_->glyph_source.reset();  // 两个原语都空 = 卸下替身（回到真字体路径）
    } else {
        impl_->glyph_source = src;
    }
    // ★ 换源 ⇒ 旧字形（可能来自真 face 或另一份替身）作废。
    impl_->cache.clear();
    impl_->warned_missing_glyph = false;
}

std::uint64_t FontEngine::metricsHits() const { return impl_ ? impl_->metrics_hits : 0; }
std::uint64_t FontEngine::metricsMisses() const { return impl_ ? impl_->metrics_misses : 0; }

bool FontEngine::fontFileAvailable(bool bold, FontFace face) const {
    const FontConfig& cfg = fontConfig();
    if (face == FontFace::Std) {
        // ★ Std 的"可用" = 配置了 + 文件在 + FreeType 解析得了（未配置 / 坏文件都 false）。
        //   为什么要解析：只用 `hostFileExists` 会把"路径写错成一张图 / 半个下载文件"报成可用，
        //   而那正是 UI 绘制静默退回宿主、用户却以为在看标准字体的形态。
        if (cfg.std_path.empty()) return false;
        if (!hostFileExists(cfg.std_path)) return false;
        if (!impl_) return false;
        return faceFromPath(*impl_, cfg.std_path, "标准（--std-font）") != nullptr;
    }
    const std::string& path = (bold && !cfg.bold_path.empty()) ? cfg.bold_path : cfg.regular_path;
    return hostFileExists(path);
}

bool FontEngine::glyph(char32_t cp, int pixel_size, bool bold, GlyphMask* out, FontFace face) {
    if (out == nullptr) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    if (synthetic_) {
        // ★ 合成档**不**吃基线补偿：它的 `origin_y = black_box_y` 是格式算术的契约
        //   （`tests/gdi.cpp` 逐值钉住），不是 FT 的 `bitmap_top`，也没有"Amayui 与参考字体的
        //   ascent 差"这回事（补偿的理由见 `kBaselineLift`）。真字体档才位移。
        //   ★ 合成档也不区分 face（没有字体文件 / 没有两套字形）。
        *out = syntheticMask(cp, size);
        return true;
    }
    if (!impl_) return false;
    syncConfigEpoch(*impl_);
    // 主 face：真字体档必须有（纯档接缝用替身，不需要字体文件 —— 否则 pure 档没法守 fallback）。
    //   ★ `face == Std` 且标准 face 不可用 ⇒ `faceForSize` 内部退回 Host（⛔ 不是失败）。
    FT_Face primary = nullptr;
    if (!impl_->glyph_source.has_value()) {
        primary = faceForSize(*impl_, bold, size, face);
        if (primary == nullptr) {
            if (!impl_->warned_missing) {
                impl_->warned_missing = true;
                std::fprintf(stderr,
                             "[font] 没有可用的宿主字体（LIFT_HOST_FONT_PATH / --font）⇒ "
                             "GetGlyphOutlineA / GetTextMetricsA / TextOutA 会返回失败\n");
            }
            return false;
        }
    }
    // 后备来源：真字体档 = 登记的内存字体（按登记顺序）；纯档接缝 = 替身声明的槽 1..face_count-1。
    std::vector<FT_Face> fallback_faces;
    int fallback_count = 0;
    if (impl_->glyph_source.has_value()) {
        fallback_count = std::max(0, impl_->glyph_source->face_count - 1);
        fallback_faces.assign(static_cast<std::size_t>(fallback_count), nullptr);  // 替身没有 FT_Face
    } else {
        for (auto& entry : impl_->memory_fonts) {
            Impl::MemoryFont& font = entry.second;
            // ★ 每个登记项都占一个槽（即使这次字号设不上）—— 槽号 = `memory_fonts` 的遍历顺序，
            //   这样 trace 里的 `family` 与缓存键的 `provider` 不会因为某个字号失败而错位。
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
        fallback_count = static_cast<int>(fallback_faces.size());
    }

    // ★★ 缺字判据（⛔ 不是 `FT_Load_Char` 的返回值）：glyph index == 0 就是**没有**这个字形。
    //    FreeType 对缺字不报错（加载 glyph 0 = `.notdef` 并返回 0）⇒ 用"load 成功"判会把
    //    `.notdef` 当成功画出去（`docs/03-emulator/fonts.md` §4.3）。
    GlyphMask m;
    const bool primary_has_glyph = glyphIndexFor(*impl_, primary, 0, cp) != 0;
    int provider = primary_has_glyph ? 0 : -1;  // 0 = 主 face；1+i = 第 i 个后备；-1 = 都缺
    for (int i = 0; provider < 0 && i < fallback_count; ++i) {
        FT_Face face = (i < static_cast<int>(fallback_faces.size())) ? fallback_faces[i] : nullptr;
        if (glyphIndexFor(*impl_, face, i + 1, cp) != 0) provider = i + 1;
    }
    // 缓存键带"最终由谁提供"与主 face 选择器（见 `Impl::cache`）。
    const std::tuple<std::uint32_t, int, int, int, int> key{
        static_cast<std::uint32_t>(cp), size, bold ? 1 : 0, static_cast<int>(face), provider};
    const auto cached = impl_->cache.find(key);
    if (cached != impl_->cache.end()) {
        *out = cached->second;
        return true;
    }
    if (textTraceEnabled() && primary != nullptr) {
        // 假设 ② 的判据：**选中的那张 cmap 子表**（platformID / encodingID）+ 该码位查到的 glyph id。
        const FT_CharMap cm = primary->charmap;
        textTrace("glyph cp=U+%04X size=%d bold=%d charmap[%d] platformID=%u encodingID=%u glyphID=%u",
                  static_cast<unsigned>(cp), size, bold ? 1 : 0,
                  cm ? traceCharmapIndex(primary) : -1,
                  cm ? static_cast<unsigned>(cm->platform_id) : 999u,
                  cm ? static_cast<unsigned>(cm->encoding_id) : 999u,
                  static_cast<unsigned>(FT_Get_Char_Index(primary, static_cast<FT_ULong>(cp))));
    }
    if (provider >= 0) {
        FT_Face face =
            provider == 0 ? primary : fallback_faces[static_cast<std::size_t>(provider - 1)];
        if (!loadGlyphFor(*impl_, face, provider, cp, size, bold, &m)) return false;
        if (provider > 0) ++impl_->fallback_glyphs;
    } else {
        // ★ 主 face 与**全部**后备都没有这个字形：诚实画 `.notdef`（FT 的 glyph 0）——
        //   记账 + 首次 warn，⛔ 不静默把 `.notdef` 当成功字形（也⛔ 不当作"没有字体"失败）。
        ++impl_->notdef_glyphs;
        if (!impl_->warned_missing_glyph) {
            impl_->warned_missing_glyph = true;
            std::fprintf(stderr,
                         "[font] 缺字形：U+%04X（%dpx%s）—— 主字体与 %d 个后备字体都没有 ⇒ 画 "
                         ".notdef（已计数；⛔ 这不是成功字形）\n",
                         static_cast<unsigned>(cp), size, bold ? " bold" : "", fallback_count);
        }
        if (!loadGlyphFor(*impl_, primary, 0, cp, size, bold, &m)) return false;
    }
    if (textTraceEnabled()) {
        // ★ 「这条走了 fallback（哪个族名）/ notdef」—— 让"♡ 有没有出现"可被判读（⛔ 不靠截图猜）。
        if (provider > 0) {
            const std::string family =
                impl_->glyph_source.has_value()
                    ? std::string("test-source")
                    : memoryFontFamily(static_cast<std::size_t>(provider - 1));
            textTrace("glyph source cp=U+%04X %dpx bold=%d ⇒ fallback[%d] family=\"%s\" "
                      "blackbox=%dx%d advance=%d",
                      static_cast<unsigned>(cp), size, bold ? 1 : 0, provider, family.c_str(),
                      m.black_box_x, m.black_box_y, m.advance);
        } else if (provider < 0) {
            textTrace("glyph source cp=U+%04X %dpx bold=%d ⇒ NOTDEF（主 face + %d 个后备都没有该字形）",
                      static_cast<unsigned>(cp), size, bold ? 1 : 0, fallback_count);
        } else {
            textTrace("glyph source cp=U+%04X %dpx bold=%d ⇒ 主 face", static_cast<unsigned>(cp), size,
                      bold ? 1 : 0);
        }
    }
    impl_->cache.emplace(key, m);
    *out = std::move(m);
    return true;
}

namespace {

// FT 派生段（**缓存的就是这一段**）：TEXTMETRICA 里随字体 / 字号变化的那些格子。
// 返回 false = 没有可用的 face（调用方按失败返回，⛔ 不画空白冒充成功）。
bool computeFaceMetrics(FontEngine::Impl& impl, bool bold, int size, HostTextMetrics* out,
                        FontFace face_kind = FontFace::Host) {
    if (impl.metrics_source != nullptr) {
        // 纯档接缝：只替换"FT 怎么算"，缓存 / 键 / 失效全部照旧走 `metrics()`。
        return impl.metrics_source(impl.metrics_source_user, size, bold, out);
    }
    FT_Face face = faceForSize(impl, bold, size, face_kind);
    if (face == nullptr) {
        if (!impl.warned_missing) {
            impl.warned_missing = true;
            std::fprintf(stderr,
                         "[font] 没有可用的宿主字体（LIFT_HOST_FONT_PATH / --font）⇒ "
                         "GetGlyphOutlineA / GetTextMetricsA / TextOutA 会返回失败\n");
        }
        return false;
    }
    const FT_Size_Metrics& sm = face->size->metrics;
    out->ascent = std::max<std::int32_t>(0, static_cast<std::int32_t>(sm.ascender >> 6));
    out->descent = std::max<std::int32_t>(0, static_cast<std::int32_t>((-sm.descender) >> 6));
    out->height = out->ascent + out->descent;
    out->external_leading =
        std::max<std::int32_t>(0, static_cast<std::int32_t>(sm.height >> 6) - out->height);
    out->internal_leading = std::max<std::int32_t>(0, out->height - size);
    // ★ `tmAveCharWidth` = **GDI 语义**：OS/2 `xAvgCharWidth` 按 ppem 换算后四舍五入
    //   （Amayui CN regular @30px = round(19.2) = 19；bold = round(19.83) = 20）。
    //   ⛔ 不是 'M' 的 advance（30px regular = 27）：用 'M' 会让引擎把 `lfWidth` 推成 -28，
    //   再经 lfWidth 缩放后字距错位（`.tmp/plugin-adv-overlay/gdi-lfwidth-report.md` §2）。
    //   读不到 OS/2 ⇒ 退回 'M' 的 advance + 每台引擎 warn 一次（⛔ 不崩、不猜 0）。
    bool has_os2 = false;
    const int ave = os2AveragePixels(face, size, &has_os2);
    const bool use_os2 = has_os2 && ave > 0;
    if (!use_os2 && !impl.warned_os2) {
        impl.warned_os2 = true;
        std::fprintf(stderr,
                     "[font] 字体没有可用的 OS/2 xAvgCharWidth（%s）⇒ tmAveCharWidth 退回 'M' 的 "
                     "advance（GDI 语义对不齐；不影响取字）\n",
                     face->family_name != nullptr ? face->family_name : "?");
    }
    out->ave_char_width = use_os2 ? ave : advanceOf(face, 'M');
    // `tmMaxCharWidth` = 字体里最宽字形的 advance：`hhea.advanceWidthMax` 按 ppem 换算（四舍五入）。
    //   ★ 真 GDI 对 Amayui CN 报 118（本机 hhea 只给 3000 单位 = 90px）—— GDI 会逐字形扫；
    //     这里用 face 级的最大值（GDI 语义的**下界**），⛔ 不为此逐字形扫全表。
    std::int32_t max_adv = out->ave_char_width;
    if (face->units_per_EM != 0 && face->max_advance_width > 0) {
        max_adv = std::max<std::int32_t>(
            max_adv, static_cast<std::int32_t>(roundDivAway(
                         static_cast<long long>(face->max_advance_width) * size,
                         static_cast<long long>(face->units_per_EM))));
    }
    out->max_char_width = max_adv;
    out->overhang = 0;
    return true;
}

}  // namespace

bool FontEngine::metrics(int pixel_size, bool bold, HostTextMetrics* out, FontFace face) {
    if (out == nullptr) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    if (synthetic_) {
        // ★ synthetic **不进缓存**（它不读字体文件，也没有 3 次 `FT_Load_Char` 的成本）。
        out->height = size + 2;
        out->ascent = size;
        out->descent = 2;
        out->internal_leading = 0;
        out->external_leading = 0;
        out->ave_char_width = 6;
        out->max_char_width = 6;
        out->overhang = 0;
        return true;
    }
    if (!impl_) return false;
    syncConfigEpoch(*impl_);
    // ★ 键 = `metrics` 的输入集：clamp 后的像素字号 / bold / 字体路径（⛔ 不是 HDC：同一个屏幕 DC
    //   上会被 SelectObject 换字体、量不同字号）。**desc 派生的四格（weight / italic / underlined /
    //   struck_out）不在这里** —— 它们不是 FT 派生物，只由 `gdiTextMetrics` 每次从 desc 覆盖。
    //   ★ 只留**一处**写这四个字段：两处写同一个字段时，删掉任一处守卫都照样绿（实测见交付说明 M4）。
    const std::tuple<int, int, std::string> key{size, bold ? 1 : 0, facePathFor(bold, face)};
    const auto cached = impl_->metrics_cache.find(key);
    if (cached != impl_->metrics_cache.end()) {
        ++impl_->metrics_hits;
        *out = cached->second;
        return true;
    }
    ++impl_->metrics_misses;
    if (!computeFaceMetrics(*impl_, bold, size, out, face)) return false;
    // ★ **入表的值只放 FT 派生段**：`weight/italic/underlined/struck_out` 是 desc 派生物、不归这一层
    //   （否则"表里那格"= 首个请求者的 desc 值，命中时又盖回调用方 —— 那正是"两处写同一字段"的隐式版：
    //   今天靠 `gdiTextMetrics` 无条件重写才不出错）。显式清零 = 缓存里根本没这四格。
    out->weight = 0;
    out->italic = 0;
    out->underlined = 0;
    out->struck_out = 0;
    if (impl_->metrics_cache.size() >= kMetricsCacheMax) {
        // 到顶**整表 clear**（不做 LRU：条目天然个位数，引一个淘汰策略只会多一条要测的路径）。
        impl_->metrics_cache.clear();
    }
    impl_->metrics_cache.emplace(key, *out);
    return true;
}

bool FontEngine::naturalAverageWidth(int pixel_size, bool bold, int* numerator, int* denominator,
                                     FontFace face) {
    if (numerator != nullptr) *numerator = 0;
    if (denominator != nullptr) *denominator = 0;
    if (!impl_) return false;
    const int size = std::clamp(pixel_size, 1, 512);
    syncConfigEpoch(*impl_);
    FT_Face ft = faceForSize(*impl_, bold, size, face);
    if (ft == nullptr) return false;
    // `faceForSize` 已经按 `size` 设过字号；OS/2 的 xAvg 是字体单位，换算只用 ppem + upem。
    return os2AverageWidth(ft, size, numerator, denominator);
}

// =======================================================================================
// ★ 引擎的「参考字体」请求（半 em 自然宽）—— 字体替换补偿
//
//   EA：`sub_456DF0`（横，0x456DF0）与 `sub_456F40`（竖，0x456F40）固定用
//   `asc_52686C` = "ＭＳ ゴシック" / `asc_52687C` = "@ＭＳ ゴシック"，`lfHeight=-size`、
//   `lfWidth = -size/2`。**真机** GDI 选中真正的 MS Gothic：它的自然平均宽 = **size/2**
//   （本机实测：MS Gothic @30px 的 `tmAveCharWidth` = 15），⇒ 这个请求在真机上是**中性**（scale 1）。
//
//   我们的 GDI 把**所有** face 都替换成宿主 Amayui CN（OS/2 平均宽 = 0.64 em）。若按宿主缩放
//   `-size/2`，参考量度会被缩到 `15/19.2 = 0.78×`；引擎随后用
//   `sub_4581F0`（0x4581F0，`reference.gmBlackBoxX / own.gmBlackBoxX × -tmAve`）反推描述 width
//   ⇒ 得到 **-14**（不是 -19）⇒ 正文 advance 22px/字（36 字/行）—— 实测见
//   `.tmp/plugin-adv-overlay/gdi-width-report.md`。
//   ⇒ 这两个 face + `|lfWidth| == |lfHeight|/2` 的请求按**中性**处理（跳过缩放），但
//   `tmAveCharWidth` 仍按 GDI 报 `|lfWidth|`（= size/2，与真机 MS Gothic 同值）。
//   ★ 只跳过 lfWidth 缩放；字形仍来自宿主（⛔ 不是"按 face 路由字形"）。
// =======================================================================================
namespace {

bool gdiHalfEmReferenceRequest(const GdiFontDesc& desc) {
    if (desc.width == 0 || desc.height == 0) return false;
    const long long h = desc.height < 0 ? -static_cast<long long>(desc.height) : desc.height;
    const long long w = desc.width < 0 ? -static_cast<long long>(desc.width) : desc.width;
    if (h <= 0 || w * 2 != h) return false;  // |lfWidth| == |lfHeight|/2
    // CP932「ＭＳ ゴシック」/「@ＭＳ ゴシック」（引擎的常量字面名，见 EA 0x52686C / 0x52687C）。
    static const char kMsGothic[] = "\x82\x6C\x82\x72\x20\x83\x53\x83\x56\x83\x62\x83\x4E";
    constexpr std::size_t kMsGothicLen = sizeof(kMsGothic) - 1;
    const std::string& name = desc.face_name;
    if (name.size() == kMsGothicLen && name.compare(0, kMsGothicLen, kMsGothic) == 0) return true;
    if (name.size() == kMsGothicLen + 1 && name[0] == '@' &&
        name.compare(1, kMsGothicLen, kMsGothic) == 0) {
        return true;
    }
    // ASCII 形式（配置里写 "MS Gothic"；真机同样选到半 em 的 MS Gothic）。
    std::string lower;
    lower.reserve(name.size());
    for (const char c : name) lower.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    if (lower == "ms gothic" || lower == "@ms gothic") return true;
    return false;
}

}  // namespace

// =======================================================================================
// GDI 对象表 helper
// =======================================================================================
std::uint32_t gdiStockObject(int index) {
    if (index < 0 || index >= kStockObjectMax) return 0;
    return kStockObjectBase + static_cast<std::uint32_t>(index);
}

int gdiStockIndex(std::uint32_t handle) {
    if (handle < kStockObjectBase || handle >= kStockObjectBase + static_cast<std::uint32_t>(kStockObjectMax)) {
        return -1;
    }
    return static_cast<int>(handle - kStockObjectBase);
}

bool gdiIsStockFont(int index) {
    switch (index) {
        case 10:  // OEM_FIXED_FONT
        case 11:  // ANSI_FIXED_FONT
        case 12:  // ANSI_VAR_FONT
        case 13:  // SYSTEM_FONT
        case 14:  // DEVICE_DEFAULT_FONT
        case 16:  // SYSTEM_FIXED_FONT
        case 17:  // DEFAULT_GUI_FONT
            return true;
        default:
            return false;
    }
}

namespace {

void destroyDc(void* payload) { delete static_cast<GdiDcObject*>(payload); }
void destroyFont(void* payload) { delete static_cast<GdiFontObject*>(payload); }

}  // namespace

GdiDcObject* gdiAsDc(HandleTable& table, std::uint32_t hdc) {
    HandleEntry* entry = table.get(hdc);
    if (entry == nullptr || entry->kind != HandleKind::GdiDc || entry->payload == nullptr) return nullptr;
    return static_cast<GdiDcObject*>(entry->payload);
}

GdiFontObject* gdiAsFont(HandleTable& table, std::uint32_t hfont) {
    HandleEntry* entry = table.get(hfont);
    if (entry == nullptr || entry->kind != HandleKind::GdiFont || entry->payload == nullptr) return nullptr;
    return static_cast<GdiFontObject*>(entry->payload);
}

GdiFontDesc gdiDefaultFontDesc() {
    GdiFontDesc desc;
    desc.height = -static_cast<std::int32_t>(kStockFontHeight);
    desc.weight = static_cast<std::int32_t>(kStockFontWeight);
    desc.face_name = fontConfig().use_engine_name ? std::string() : std::string("Amayui CN");
    return desc;
}

int gdiPixelSize(const GdiFontDesc& desc) {
    int size = desc.height < 0 ? -desc.height : desc.height;
    if (size == 0) size = static_cast<int>(kStockFontHeight);
    return std::clamp(size, 1, 512);
}

bool gdiBold(const GdiFontDesc& desc) { return desc.weight >= 700; }

GdiFontDesc gdiEffectiveFont(const GdiDcState& dc) { return dc.font; }

std::uint32_t gdiCreateDc(HandleTable& table, bool display, const std::string& device) {
    auto* object = new GdiDcObject();
    object->state.font = gdiDefaultFontDesc();
    object->state.font_handle = gdiStockObject(static_cast<int>(kDefaultGuiFont));
    object->state.display = display;
    object->state.device = device;
    const std::uint32_t handle =
        table.add(HandleKind::GdiDc, display ? "display-dc" : "dc", object, 0);
    if (HandleEntry* entry = table.get(handle)) entry->destroy = &destroyDc;
    return handle;
}

std::uint32_t gdiCreateFont(HandleTable& table, const GdiFontDesc& desc) {
    auto* object = new GdiFontObject();
    object->desc = desc;
    const std::uint32_t handle = table.add(HandleKind::GdiFont, "font", object, 0);
    if (HandleEntry* entry = table.get(handle)) entry->destroy = &destroyFont;
    return handle;
}

// =======================================================================================
// 取字 / 度量 / 推进（三个 GDI API 的唯一来源）
// =======================================================================================
std::vector<char32_t> gdiDecodeCp932(std::string_view bytes) {
    std::vector<char32_t> out;
    if (bytes.empty()) return out;
    const std::u16string wide = cp932ToWide(bytes);
    for (std::size_t i = 0; i < wide.size(); ++i) {
        const char16_t unit = wide[i];
        if (unit >= 0xD800 && unit <= 0xDBFF && i + 1 < wide.size() && wide[i + 1] >= 0xDC00 &&
            wide[i + 1] <= 0xDFFF) {
            const char32_t cp = 0x10000u + ((static_cast<char32_t>(unit) - 0xD800u) << 10) +
                                (static_cast<char32_t>(wide[i + 1]) - 0xDC00u);
            out.push_back(cp);
            ++i;
        } else {
            out.push_back(static_cast<char32_t>(unit));
        }
    }
    return out;
}

char32_t gdiCp932Char(std::uint32_t uchar) {
    // A 版 API：`uChar` 是**代码页的字节序列**。CP932 双字节按"前导字节在高位"打包
    // （与 emulator-cxx 的 `gdi_font_metrics` 同一约定：`bytes = {值>>8, 值&0xFF}`）。
    std::uint8_t bytes[2] = {0, 0};
    int length = 0;
    if (uchar <= 0xFFu) {
        bytes[0] = static_cast<std::uint8_t>(uchar & 0xFFu);
        length = 1;
    } else {
        bytes[0] = static_cast<std::uint8_t>((uchar >> 8) & 0xFFu);
        bytes[1] = static_cast<std::uint8_t>(uchar & 0xFFu);
        length = 2;
    }
    char16_t wide = 0;
    if (cp932Decode(bytes, static_cast<std::size_t>(length), &wide) > 0) {
        return static_cast<char32_t>(wide);
    }
    // 不是合法的 CP932 序列：如实按 Unicode 码点兜底（调用方会进 notdef；⛔ 不崩、不假装成功）
    return static_cast<char32_t>(uchar);
}

// =======================================================================================
// ★ 字体对象的两个**正交**概念（P0；口径与接缝见 `font.h` 的同名段落）
//
//   · `charset`（`lfCharSet`）= **字体属性**（"这份字面支持哪个字符集"）。只决定**主 face**：
//     `GB2312_CHARSET`(134) = Sarasa Gothic SC（简体）⇒ `Std`；其余（含 `SHIFTJIS_CHARSET` 0x80
//     = Amayui CN 日文）⇒ `Host`（现状）。⛔ 不看它决定解码。
//   · `code_page` = **解码权威**。只在这里的 `gdiDecodeChar` / `gdiDecodeText` 里分派：
//     932 ⇒ CP932（现状）；65001 ⇒ UTF-8 / `uChar` 直接是码位；其它 ⇒ **明确失败**。
//   ⛔ 不按 opcode / 不按帧路由（AGENTS.md §9）；`lfFaceName` 只在 `CreateFontIndirectA` 里被用来
//     识别**码页声明哨兵名**（`kUtf8CodePageFaceName`，见 shim），⛔ 不用来选择字形来源。
//
//   `lfCharSet` 只用来**派生**缺省 code page（等价于 `TranslateCharsetInfo`）：
//     SHIFTJIS(0x80) / ANSI(0) / DEFAULT(1) / OEM(0xFF) / SYMBOL(2) / MAC(77) ⇒ 932
//     （本游戏是日文 CP932，系统 ANSI 码页 = 932）；已知的其它 CJK 字符集 ⇒ 它们的码页
//     （GB2312(134) ⇒ 936、CHINESEBIG5(136) ⇒ 950、HANGUL(129) ⇒ 949）——
//     那些码页在本模拟器里**未实现** ⇒ 解码明确失败（⛔ 不静默当 932、也⛔ 不悄悄当 UTF-8）。
//     ★ 所以 fork 的字体对象（SC 字面 charset=134）**必须**显式把 code_page 设成 65001，
//       否则它会按真 GB2312 的码页（936）走并**响亮失败** —— 这正是"显式声明"的意义。
//   未知 charset ⇒ 932（与 ANSI 同桶；本游戏的字体对象只请求 SHIFTJIS，见
//   `gdi32_font.cpp` 的 EnumFontFamiliesExA 注释：引擎回调按 `lfCharSet == 0x80` 过滤）。
// =======================================================================================
std::uint16_t gdiCodePageForCharset(std::uint8_t charset) {
    switch (charset) {
        case 129:  // HANGUL_CHARSET
            return 949;
        case 134:  // GB2312_CHARSET
            return 936;
        case 136:  // CHINESEBIG5_CHARSET
            return 950;
        case 0x80:  // SHIFTJIS_CHARSET
        case 0:     // ANSI_CHARSET
        case 1:     // DEFAULT_CHARSET
        case 2:     // SYMBOL_CHARSET
        case 77:    // MAC_CHARSET
        case 0xFF:  // OEM_CHARSET
            return kCodePageCp932;
        default:
            return kCodePageCp932;
    }
}

FontFace gdiFontFaceForCharset(std::uint8_t charset) {
    // ★ 只有 SC 的字面属性（GB2312_CHARSET）⇒ 标准 face（Sarasa Gothic SC 系）；
    //   其余（Amayui CN 的日文属性 0x80 / 缺省的 0）⇒ 宿主主 face = 现状。
    return charset == kCharsetGb2312 ? FontFace::Std : FontFace::Host;
}

bool gdiDecodeChar(std::uint32_t uchar, std::uint16_t code_page, char32_t* out) {
    if (out == nullptr) return false;
    if (code_page == kCodePageCp932) {
        *out = gdiCp932Char(uchar);  // 现状：CP932 单/双字节码 ⇒ Unicode
        return true;
    }
    if (code_page == kCodePageUtf8) {
        // fork 的逐字循环已经把 UTF-8 解成 Unicode 码位后交给 GGO ⇒ `uChar` 就是码位。
        *out = static_cast<char32_t>(uchar);
        return true;
    }
    *out = 0xFFFDu;  // 未实现的码页：调用方按失败返回（这里给一个可见的兜底值，⛔ 不崩）
    return false;
}

namespace {

// 65001：文本字节 = **UTF-8**（fork 的字体对象声明"码页 = UTF-8"，文本由我们编码）。
//   非法序列输出 U+FFFD（每次前进 1 字节）—— 可见的错，⛔ 不静默丢字节（932 的 CP932 路径
//   维持原来的"丢掉非法字节"语义，⛔ 不改）。
bool decodeUtf8(std::string_view bytes, std::vector<char32_t>* out) {
    out->clear();
    std::size_t i = 0;
    while (i < bytes.size()) {
        const std::uint8_t b0 = static_cast<std::uint8_t>(bytes[i]);
        if (b0 < 0x80u) {
            out->push_back(static_cast<char32_t>(b0));
            ++i;
            continue;
        }
        std::size_t need = 0;  // 后续续字节个数
        char32_t cp = 0;
        char32_t min = 0;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 1;
            cp = b0 & 0x1Fu;
            min = 0x80u;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 2;
            cp = b0 & 0x0Fu;
            min = 0x800u;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 3;
            cp = b0 & 0x07u;
            min = 0x10000u;
        }
        bool ok = need != 0 && i + need < bytes.size();
        for (std::size_t k = 1; ok && k <= need; ++k) {
            const std::uint8_t cont = static_cast<std::uint8_t>(bytes[i + k]);
            if ((cont & 0xC0u) != 0x80u) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (cont & 0x3Fu);
        }
        if (ok) ok = cp >= min && cp <= 0x10FFFFu && !(cp >= 0xD800u && cp <= 0xDFFFu);
        if (!ok) {
            out->push_back(0xFFFDu);  // U+FFFD REPLACEMENT CHARACTER
            ++i;
            continue;
        }
        out->push_back(cp);
        i += need + 1;
    }
    return true;
}

}  // namespace

bool gdiDecodeText(std::string_view bytes, std::uint16_t code_page, std::vector<char32_t>* out) {
    if (out == nullptr) return false;
    if (code_page == kCodePageCp932) {
        *out = gdiDecodeCp932(bytes);  // 现状
        return true;
    }
    if (code_page == kCodePageUtf8) return decodeUtf8(bytes, out);
    out->clear();
    out->push_back(0xFFFDu);  // 未实现的码页：一个可见的占位（调用方按失败返回）
    return false;
}


bool gdiGlyph(FontEngine& fonts, const GdiFontDesc& desc, char32_t cp, GlyphMask* out,
              FontFace* face_out) {
    if (out == nullptr) return false;
    const int size = gdiPixelSize(desc);
    const bool bold = gdiBold(desc);
    // ★ 主 face 由**字体对象的 code page** 决定（P0）：932 ⇒ `Host`（Amayui CN，现状不变）；
    //   65001 ⇒ `Std`。`Std` 不可用（未配置 / 文件坏了）时 `FontEngine::glyph` 内部退回 Host，⛔ 不失败。
    const FontFace face = gdiFontFaceForCharset(desc.charset);
    if (face_out != nullptr) *face_out = face;
    GlyphMask mask;
    if (!fonts.glyph(cp, size, bold, &mask, face)) return false;
    // ★ `lfWidth != 0` ⇒ GDI 把**整份字形**横向缩放：advance / 黑框宽 / origin.x 一起变，
    //   位图按新宽重建（`fontWidthScaleGlyph`）。`lfWidth == 0` 是自然宽度 ⇒ 原样（逐字节不变）。
    //   分母 = 该 face 的**未取整**自然平均宽（OS/2 xAvg × ppem / upem）；读不到 ⇒ 不缩放。
    //   ★ 引擎的「参考字体」半 em 请求（MS Gothic + |lfWidth|==|lfHeight|/2）跳过缩放：
    //     真机在该 face 上本来就是中性（MS Gothic 自然平均 = size/2）；见上方注释。
    int natural_num = 0;
    int natural_den = 0;
    const bool scale_width = desc.width != 0 && !gdiHalfEmReferenceRequest(desc);
    if (scale_width && fonts.naturalAverageWidth(size, bold, &natural_num, &natural_den, face)) {
        GlyphMask scaled;
        fontWidthScaleGlyph(mask, natural_num, natural_den, desc.width, &scaled);
        *out = std::move(scaled);
        return true;
    }
    *out = std::move(mask);
    return true;
}

bool gdiTextMetrics(FontEngine& fonts, const GdiFontDesc& desc, HostTextMetrics* out,
                    FontFace* face_out) {
    if (out == nullptr) return false;
    const int size = gdiPixelSize(desc);
    const bool bold = gdiBold(desc);
    // ★ 与 `gdiGlyph` **同一个** code page ⇒ 同一个 face（GGO 的 gmCellIncX 与 extent / tmAve 才自洽）。
    const FontFace face = gdiFontFaceForCharset(desc.charset);
    if (face_out != nullptr) *face_out = face;
    if (!fonts.metrics(size, bold, out, face)) return false;
    // ★ `lfWidth != 0` 的 GDI 语义：`tmAveCharWidth` = **请求的平均宽**（|lfWidth|），
    //   `tmMaxCharWidth` 按同一比例缩放；`tmHeight / ascent / descent` 不动（纵向）。
    //   分母与字形缩放**同一个**（未取整的自然平均宽）—— extent / GGO / TextOut 才自洽。
    //   ★ 半 em 参考请求（MS Gothic + |width|==|height|/2）：不缩放（真机中性），但 tmAve
    //     仍报 |width| = size/2（与真机 MS Gothic 同值）。
    if (desc.width != 0) {
        const long long width = desc.width < 0 ? -static_cast<long long>(desc.width) : desc.width;
        const int requested = width > 0x7FFFFFFFll ? 0x7FFFFFFF : static_cast<int>(width);
        if (!gdiHalfEmReferenceRequest(desc)) {
            int natural_num = 0;
            int natural_den = 0;
            const bool exact = fonts.naturalAverageWidth(size, bold, &natural_num, &natural_den, face);
            const int natural_ave = out->ave_char_width;  // 取整值（仅作 exact=false 的退路）
            out->max_char_width =
                exact ? fontWidthScaleValue(out->max_char_width, natural_num, natural_den, desc.width)
                      : fontWidthScaleValue(out->max_char_width, natural_ave, 1, desc.width);
            if (out->max_char_width < requested) out->max_char_width = requested;
        }
        out->ave_char_width = requested;
    }
    out->weight = desc.weight;
    out->italic = desc.italic;
    out->underlined = desc.underline;
    out->struck_out = desc.strike_out;
    return true;
}

bool gdiTextExtent(FontEngine& fonts, const GdiFontDesc& desc, std::string_view text,
                   std::int32_t* width, std::int32_t* height) {
    HostTextMetrics tm;
    if (!gdiTextMetrics(fonts, desc, &tm)) return false;
    if (textTraceEnabled()) {
        // 取证用（默认零输出）：折行判据读的是**哪个字体对象**的 extent（lfHeight / lfWidth / weight）。
        textTrace("extent desc h=%d w=%d weight=%d bold=%d ave=%d max=%d", desc.height, desc.width,
                  desc.weight, gdiBold(desc) ? 1 : 0, tm.ave_char_width, tm.max_char_width);
        // ★ 非 932（fork 的 UTF-8 码页）才多打一行：932 的读数行**逐字节不变**（P0 的回归判据）。
        if (desc.code_page != kCodePageCp932) {
            textTrace("extent codepage=%u ⇒ 文本按 UTF-8 解释 / face=%s",
                      static_cast<unsigned>(desc.code_page),
                      gdiFontFaceForCharset(desc.charset) == FontFace::Std ? "Std" : "Host");
        }
    }
    std::int32_t pen = 0;
    std::vector<char32_t> cps;
    if (!gdiDecodeText(text, desc.code_page, &cps)) {
        // ★ 未实现的码页 ⇒ **明确失败**（⛔ 不静默当 932、也⛔ 不悄悄当 UTF-8）。
        std::fprintf(stderr, "[font] extent: 码页 %u 未实现 ⇒ 失败（只支持 932 / 65001）\n",
                     static_cast<unsigned>(desc.code_page));
        return false;
    }
    for (const char32_t cp : cps) {
        GlyphMask mask;
        if (!gdiGlyph(fonts, desc, cp, &mask)) return false;
        pen += mask.advance;  // ★ 与 GGO 的 gmCellIncX / TextOut 的推进同一个字段
    }
    if (textTraceEnabled()) textTrace("extent ⇒ w=%d h=%d", pen, tm.height);
    if (width) *width = pen;
    if (height) *height = tm.height;
    return true;
}

// =======================================================================================
// GGO 位图打包（纯函数）
// =======================================================================================
bool gdiPackGlyph(const GlyphMask& mask, std::uint32_t format, std::vector<std::uint8_t>* out,
                  std::uint32_t* pitch_out) {
    if (mask.black_box_x < 0 || mask.black_box_y < 0) return false;
    const int width = mask.black_box_x;
    const int height = mask.black_box_y;
    std::uint32_t pitch = 0;
    if (format == kGgoBitmap) {
        // 1bpp：每 32 像素一个 DWORD（行按 DWORD 对齐）
        pitch = static_cast<std::uint32_t>(((width + 31) >> 5) << 2);
    } else if (format == kGgoGray4 || format == kGgoGray8) {
        // 8bpp（每像素 1 字节；值域 0..16 / 0..64）；行按 DWORD 对齐
        pitch = static_cast<std::uint32_t>((width + 3) & ~3);
    } else {
        return false;  // GGO_NATIVE / GRAY2 / LCD 等：⛔ 不猜布局
    }
    const std::uint32_t total = pitch * static_cast<std::uint32_t>(height);
    if (pitch_out) *pitch_out = pitch;
    if (out == nullptr) return true;
    out->assign(total, 0);
    if (width == 0 || height == 0) return true;
    if (mask.coverage.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return false;  // mask 自相矛盾（黑框与覆盖率长度对不上）
    }
    for (int row = 0; row < height; ++row) {
        std::uint8_t* dst = out->data() + static_cast<std::size_t>(row) * pitch;
        for (int col = 0; col < width; ++col) {
            const std::uint8_t coverage =
                mask.coverage[static_cast<std::size_t>(row) * width + col];
            if (format == kGgoBitmap) {
                if (coverage >= 128) {
                    dst[col >> 3] |= static_cast<std::uint8_t>(0x80u >> (col & 7));
                }
            } else {
                const std::uint32_t max_level = (format == kGgoGray4) ? kGray4MaxLevel : kGray8MaxLevel;
                // 连续覆盖率 → 量到 (max_level+1) 级：满覆盖 = max_level（16 / 64），⛔ 不是 2^n。
                const std::uint32_t level =
                    (static_cast<std::uint32_t>(coverage) * max_level + 127u) / 255u;
                dst[col] = static_cast<std::uint8_t>(std::min(level, max_level));
            }
        }
    }
    return true;
}

// =======================================================================================
// 绘制（表面 DC 真的写像素；屏幕 DC 只记账）
// =======================================================================================
TextDrawResult gdiDrawText(FontEngine& fonts, const GdiFontDesc& desc, const GdiDcState& dc,
                           int x, int y, std::string_view text) {
    TextDrawResult result;
    HostTextMetrics tm;
    if (!gdiTextMetrics(fonts, desc, &tm)) return result;

    SurfaceArena* arena = dc.surface_arena;
    GuestSurface* surface = nullptr;
    if (dc.surface_ea != 0) {
        if (arena == nullptr) {
            result.surface_missing = true;
            return result;
        }
        surface = arena->find(dc.surface_ea);
        if (surface == nullptr) {
            result.surface_missing = true;
            return result;
        }
    }
    std::uint8_t* pixels = nullptr;
    if (surface != nullptr) {
        pixels = arena->pixels(*surface);
        if (pixels == nullptr) {
            result.surface_missing = true;
            return result;
        }
    }

    // ★ 基线补偿**不在这里**：它已经烘进 `mask.origin_y`（见 `FontEngine::glyph` 里
    //   `slot->bitmap_top + baseline_lift`）。这里再减一次就是抬 2N px —— 而引擎正文走
    //   GGO + guest 自己合成，压根不经这条路径，所以补偿必须落在**两者共用**的 origin 上。
    const int baseline = y + tm.ascent;
    const Rgb fg = decodeColor(dc.text_color);
    const Rgb bg = decodeColor(dc.bk_color);
    std::vector<char32_t> cps;
    if (!gdiDecodeText(text, desc.code_page, &cps)) {
        // ★ 未实现的码页 ⇒ **明确失败**（⛔ 不静默当 932、也⛔ 不悄悄当 UTF-8）。
        std::fprintf(stderr, "[font] TextOut: 码页 %u 未实现 ⇒ 失败（只支持 932 / 65001）\n",
                     static_cast<unsigned>(desc.code_page));
        return result;
    }
    int pen = x;
    for (const char32_t cp : cps) {
        GlyphMask mask;
        if (!gdiGlyph(fonts, desc, cp, &mask)) return result;  // 没有字体后端 ⇒ 整段失败
        if (surface != nullptr && dc.bk_mode == kOpaque) {
            // OPAQUE：先铺字形格的背景（GDI 的合同；引擎的 0x204 路径不走 TextOutA）
            fillSurfaceRect(*surface, pixels, pen, y, mask.advance, tm.height, bg);
        }
        std::uint32_t drawn = 0;
        for (int row = 0; row < mask.black_box_y; ++row) {
            for (int col = 0; col < mask.black_box_x; ++col) {
                const int coverage =
                    mask.coverage[static_cast<std::size_t>(row) * mask.black_box_x + col];
                if (coverage <= 0) continue;
                if (surface != nullptr) {
                    blendSurfacePixel(*surface, pixels, pen + mask.origin_x + col,
                                      baseline - mask.origin_y + row, fg, coverage, &drawn);
                } else {
                    ++drawn;  // 屏幕 DC：同一份覆盖率的**确定性记账**（不写任何宿主窗口）
                }
            }
        }
        result.pixels += drawn;
        ++result.glyphs;
        pen += mask.advance;
    }
    result.advance = pen - x;
    result.ok = true;
    return result;
}

// =======================================================================================
// ★ 与 P1 的接缝
// =======================================================================================
// ★ 句柄表由**调用方**给（`cpu.handles`）：这两个接缝不再去问"哪台 Machine 是活动的" ——
//   句柄表本来就在 `X86` 上（`x86.h`），AOT 臂同样有它（父级裁决 D4 的解耦口径）。
bool fontAttachDcSurface(HandleTable& handles, std::uint32_t hdc, std::uint32_t surface_ea,
                         SurfaceArena* arena) {
    GdiDcObject* dc = gdiAsDc(handles, hdc);
    if (dc == nullptr) {
        std::fprintf(stderr, "[font] fontAttachDcSurface(0x%08X)：不是 GDI DC 句柄\n", hdc);
        return false;
    }
    if (surface_ea != 0 && arena == nullptr) {
        std::fprintf(stderr, "[font] fontAttachDcSurface(0x%08X)：arena 为空（surface=%08X）\n", hdc,
                     surface_ea);
        return false;
    }
    dc->state.surface_ea = surface_ea;
    dc->state.surface_arena = arena;
    return true;
}

bool fontDetachDc(HandleTable& handles, std::uint32_t hdc) {
    GdiDcObject* dc = gdiAsDc(handles, hdc);
    if (dc == nullptr) {
        std::fprintf(stderr, "[font] fontDetachDc(0x%08X)：不是 GDI DC 句柄\n", hdc);
        return false;
    }
    dc->state.surface_ea = 0;
    dc->state.surface_arena = nullptr;
    return true;
}

}  // namespace lift
