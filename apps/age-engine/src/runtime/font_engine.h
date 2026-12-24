// age-engine · 宿主字体 / GDI 字体栅格叶子层（照搬 emulator-lift `host/font.h`，
// 去掉 lift 专属 `core/*` 与 `HandleTable` / `SurfaceArena` 依赖）。
//
// 口径（详见 `apps/emulator-lift/src/host/font.h`）：
//   · 主字体总是 Amayui CN（`corpus/assets/fonts/Amayui-CN_cnjp.ttf`；粗体同目录
//     `-Bold.ttf`）。`GetGlyphOutlineA` 的 `lfFaceName` 不改变字形来源。
//   · `AddFontMemResourceEx` 送进来的内存字体**只当缺字后备**：主字体有该码位
//     的字形时永不使用它。
//   · 基线补偿是宿主视觉策略（默认按像素字号查表：≤16px=1，其余 2；0=关）。
//   · GGO 的格式（1 位 / 17 级 / 65 级 + Win32 的 GRAY2 5 级）与行 DWORD 对齐是
//     引擎合同 —— packing 在 gdi32 shim 里做，这里只产出连续覆盖率。
//
// 字体缺失 / FreeType 不可用 ⇒ `available()` false；调用方（gdi32 shim）必须
// 保持既有确定性回退，而不是假装有字形。
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "font_face.h"

namespace age::runtime {

// 宿主基线补偿量（默认字号的目标值 / 关 = 0）。默认行派生自 FontConfig。
constexpr int kBaselineLift = 2;

struct BaselineLiftRow {
    int max_px;  // 这一行覆盖的像素字号上界（含）
    int lift;    // 这个字号区间统一施加的补偿像素
};
constexpr BaselineLiftRow kBaselineLiftBySize[] = {
    {16, 1},  // ≤16px：1；>16px 回落到 FontConfig::baseline_lift
};

struct FontConfig {
    std::string regular_path;
    std::string bold_path;
    std::string std_path;
    int baseline_lift = kBaselineLift;
    bool baseline_lift_by_size = true;
};

// CMake 注入的默认配置（`AGE_ENGINE_HOST_FONT_PATH`）。
FontConfig fontDefaultConfig();
void fontSetConfig(const FontConfig& cfg);
const FontConfig& fontConfig();

// 按像素字号查基线补偿量（0 = 关）。纯函数：只读 `fontConfig()`，不碰 FT。
int fontBaselineLiftForPixelSize(int pixel_size);

// GDI `lfWidth` 横向缩放（纯函数；口径见 lift `font.h`）：
//   natural_num / natural_den = OS/2 xAvgCharWidth × ppem / units_per_EM 的精确值。
struct GlyphMask;
int fontWidthScaleValue(int base, int natural_num, int natural_den, int lf_width);
int fontWidthScaleAdvance(int base_advance, int natural_num, int natural_den, int lf_width);
void fontWidthScaleGlyph(const GlyphMask& in, int natural_num, int natural_den,
                         int lf_width, GlyphMask* out);

// GGO 格式常量（wingdi.h 真值）。
constexpr std::uint32_t kGgoMetrics = 0;
constexpr std::uint32_t kGgoBitmap = 1;
constexpr std::uint32_t kGgoNative = 2;
constexpr std::uint32_t kGgoGray2 = 4;
constexpr std::uint32_t kGgoGray4 = 5;
constexpr std::uint32_t kGgoGray8 = 6;
constexpr std::uint32_t kGgoUnhinted = 0x0100;

// 灰阶位图值域：GRAY2 = 4（5 级）、GRAY4 = 16（17 级）、GRAY8 = 64（65 级）。
constexpr std::uint32_t kGray2MaxLevel = 4;
constexpr std::uint32_t kGray4MaxLevel = 16;
constexpr std::uint32_t kGray8MaxLevel = 64;

// 字形（宿主视图）：连续覆盖率 0..255，与 GGO 的格式无关；格式在 gdi32 shim 里量化。
struct GlyphMask {
    int black_box_x = 0;   // gmBlackBoxX
    int black_box_y = 0;   // gmBlackBoxY
    int origin_x = 0;      // gmptGlyphOrigin.x（可为负）
    int origin_y = 0;      // gmptGlyphOrigin.y（已含基线补偿）
    int advance = 0;       // gmCellIncX（= floor(26.6 advance)）
    std::vector<std::uint8_t> coverage;  // black_box_x * black_box_y 行主序 0..255
};

struct HostTextMetrics {
    std::int32_t height = 0;
    std::int32_t ascent = 0;
    std::int32_t descent = 0;
    std::int32_t internal_leading = 0;
    std::int32_t external_leading = 0;
    std::int32_t ave_char_width = 0;
    std::int32_t max_char_width = 0;
    std::int32_t weight = 0;
    std::int32_t overhang = 0;
    std::uint8_t italic = 0;
    std::uint8_t underlined = 0;
    std::uint8_t struck_out = 0;
};

// 字体引擎（一台 ProcessState 一份）：FreeType 桥 + 每字 / 每字号缓存。
class FontEngine {
public:
    struct Impl;  // 实现细节（FreeType 句柄）；FT 头文件不进本头

    FontEngine();
    ~FontEngine();
    FontEngine(const FontEngine&) = delete;
    FontEngine& operator=(const FontEngine&) = delete;
    FontEngine(FontEngine&&) = delete;
    FontEngine& operator=(FontEngine&&) = delete;

    // 宿主字体是否可加载（首次调用会尝试 FT_New_Face + 设字号）。
    // false ⇒ 调用方必须走既有确定性回退（⛔ 不假装有字形）。
    bool available();

    // 登记一份内存字体（`AddFontMemResourceEx`）：字节会被拷贝。
    // 返回稳定 id（> 0）；0 = 解析失败。
    std::uint32_t addMemoryFont(const void* data, std::size_t size,
                                std::string* family_out = nullptr);
    bool removeMemoryFont(std::uint32_t id);
    std::size_t memoryFontCount() const;
    std::string memoryFontFamily(std::size_t index) const;

    struct GlyphFallbackStats {
        std::uint64_t fallback_uses = 0;
        std::uint64_t notdefs = 0;
    };
    GlyphFallbackStats glyphFallbackStats() const;

    // 取一个字形（metrics + 覆盖率）。true = 成功（含诚实的 `.notdef`）；
    // false = 没有字体后端 / FT 加载失败 ⇒ 调用方按失败或回退处理。
    bool glyph(char32_t cp, int pixel_size, bool bold, GlyphMask* out,
               FontFace face = FontFace::Host);

    // TEXTMETRICA 的 FreeType 派生段（weight / italic / underlined /
    // struck_out 由调用方从 LOGFONT 覆盖；本函数返回时清零）。
    bool metrics(int pixel_size, bool bold, HostTextMetrics* out,
                 FontFace face = FontFace::Host);

    // 该 face 的未取整自然平均宽：xAvgCharWidth × ppem / units_per_EM。
    bool naturalAverageWidth(int pixel_size, bool bold, int* numerator,
                             int* denominator, FontFace face = FontFace::Host);

    // 某个 face 的字体文件可用（Host：文件在；Std：配置了 + 文件在 + 可解析）。
    bool fontFileAvailable(bool bold, FontFace face = FontFace::Host) const;

    void clearCache();
    std::uint64_t metricsHits() const;
    std::uint64_t metricsMisses() const;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace age::runtime
