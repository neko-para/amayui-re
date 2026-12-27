// age-engine Win32 semantic layer: GDI32.dll (all 23 static import slots).
//
// Semantics follow emulator-lift's GDI shims
// (apps/emulator-lift/src/win32-shim/gdi32_{object,font,region}.cpp) where the
// age-engine runtime has an equivalent facility, re-expressed as portable
// C++20 without windows.h:
//
//   * DC / font / region / font-memory objects live in one GDI-owned hash
//     table (GApiStore) guarded by its own mutex: lookup, selection, and
//     deletion are O(1).  Every object carries an incremental
//     `selected_refcount`; SelectObject updates the old and new objects'
//     counters, and DeleteObject tests the counter instead of scanning DCs.
//     Stock objects occupy the fixed deterministic token range
//     0x00013000..0x00013020 and are never owned by the caller.
//   * SelectObject returns the previous object and can restore it.  Stock
//     fonts select the deterministic default font description; stock
//     brushes / pens / palette only record their token.  DeleteObject refuses
//     stock objects, DCs, font-memory handles, and still-selected objects.
//   * Font glyphs / metrics come from the host FreeType backend
//     (`age::runtime::FontEngine`, loaded with the Amayui CN font) when it is
//     available.  GGO_METRICS and GGO_BITMAP / GGO_GRAY2 / GGO_GRAY4 /
//     GGO_GRAY8 are packed from real FreeType coverage, honouring baseline
//     compensation and `lfWidth` horizontal scaling.  When the host font is
//     unavailable (pure in-memory / asset-free runs) gdi32 falls back to the
//     previous deterministic model driven by the full LOGFONT description.
//     Both paths are keyed by the complete description (plus the glyph code /
//     text bytes) and never by HDC.
//   * TextOutA follows emulator-lift's gdiDrawText exactly: a DC bound to a
//     drawable guest surface (DirectDraw IDirectDrawSurface3::GetDC binds the
//     DC to the surface pixel block via gdi32::bind_dc_surface) really
//     rasterizes the same FreeType coverage used by GetGlyphOutlineA into the
//     surface: text color / background color, OPAQUE cell fill vs
//     TRANSPARENT, CP932/UTF-8 decoding, per-glyph advance/origin, clipping,
//     16/32bpp channel masks.  As in lift, the host font backend is required:
//     when it is unavailable TextOutA returns 0 (no deterministic FontModel
//     fallback, no pixels).  An unbound DC (CreateICA's DISPLAY DC) keeps
//     lift's accounting-only behavior: the same glyph/pixel counts are
//     recorded (text_calls / glyphs_drawn / pixels_written) and no pixels are
//     written.  A DC whose bound surface no longer exists aborts loudly like
//     lift's surface_missing path.
//   * Region construction / boolean operations use the same canonical
//     integer rectangle representation as emulator-lift (pixel-centre
//     ellipse and odd-even polygon scanlines, y-band boolean algebra,
//     RGNDATA layout, half-open hit tests).  WINDING polygon fill is refused
//     (NULL) rather than silently treated as ALTERNATE.
//   * AddFontMemResourceEx registers a readable guest font image with the
//     host FontEngine as a missing-glyph fallback (the main face stays Amayui
//     CN); Remove releases it in O(1).  *pNumFonts is written as 1 on success
//     and 0 on failure.
//   * EnumFontFamiliesExA validates the DC and callback, resolves the guest
//     callback via the signature-checked `guest_fn_lookup()` bridge, writes
//     TEXTMETRICA once and each of the 16 CP932 family names into a guest-heap
//     LOGFONTA (echoing the requested `lfCharSet`), invokes the callback with
//     `TRUETYPE_FONTTYPE` (4), stops on 0, and returns the last callback result.
//
// Everything here is portable C++20.  Guest memory is only touched through
// MemoryArena's checked rd*/wr* helpers; every GDI operation holds the GDI
// object-table mutex only for its own table mutation (never while reading or
// writing guest memory or computing metrics).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "kernel32_cp932.h"
#include "runtime/dynamic_dispatch.h"
#include "runtime/font_engine.h"
#include "runtime/win32/gdi32_internal.h"
#include "win32_shims.hpp"

namespace age::runtime::win32::gdi32 {
namespace {

// ---------------------------------------------------------------------------
// Win32 constants and x86 structure offsets
// ---------------------------------------------------------------------------

constexpr std::uint32_t kGdiError = 0xFFFFFFFFu;
constexpr std::uint32_t kStockObjectBase = 0x00013000u;
constexpr int kStockObjectMax = 32;
constexpr std::uint32_t kDefaultGuiFontIndex = 17u;

constexpr std::int32_t kTransparent = 1;
constexpr std::int32_t kOpaque = 2;

constexpr std::uint32_t kObjPen = 1u;
constexpr std::uint32_t kObjBrush = 2u;
constexpr std::uint32_t kObjPal = 5u;
constexpr std::uint32_t kObjFont = 6u;
constexpr std::uint32_t kObjBitmap = 7u;

constexpr std::int32_t kPolygonAlternate = 1;
constexpr std::int32_t kPolygonWinding = 2;

constexpr std::int32_t kMaxRegionCoord = 16384;

constexpr std::int32_t kRgnError = 0;
constexpr std::int32_t kRgnNull = 1;
constexpr std::int32_t kRgnSimple = 2;
constexpr std::int32_t kRgnComplex = 3;

constexpr std::int32_t kRgnAnd = 1;
constexpr std::int32_t kRgnOr = 2;
constexpr std::int32_t kRgnXor = 3;
constexpr std::int32_t kRgnDiff = 4;
constexpr std::int32_t kRgnCopy = 5;

constexpr std::uint32_t kLogFontSize = 60u;
constexpr std::uint32_t kTextMetricSize = 56u;
constexpr std::uint32_t kGlyphMetricsSize = 20u;
constexpr std::uint32_t kLogFaceNameOffset = 28u;
constexpr std::uint32_t kLogFaceNameLength = 32u;

constexpr std::size_t kMaxGuestStringBytes = 4096u;
constexpr std::size_t kMaxGuestTextBytes = 1u << 20;
constexpr std::size_t kMaxPolygonPoints = 1u << 20;

constexpr std::uint32_t kGgoMetrics = 0u;
constexpr std::uint32_t kGgoBitmap = 1u;
constexpr std::uint32_t kGgoGray2 = 4u;
constexpr std::uint32_t kGgoGray4 = 5u;
constexpr std::uint32_t kGgoGray8 = 6u;
constexpr std::uint32_t kGgoUnhinted = 0x0100u;

// ---------------------------------------------------------------------------
// GDI region model (ports emulator-lift's core/region.{h,cpp} semantics)
// ---------------------------------------------------------------------------

struct RgnRect {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
    bool empty() const { return right <= left || bottom <= top; }
    bool operator==(const RgnRect&) const = default;
};

struct RgnPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

enum class RgnCombine : std::uint8_t { And, Or, Xor, Diff, Copy };

std::int64_t floor_div(std::int64_t a, std::int64_t b) {
    std::int64_t q = a / b;
    if ((a % b) != 0 && a < 0) {
        --q;
    }
    return q;
}

std::int64_t ceil_div(std::int64_t a, std::int64_t b) {
    std::int64_t q = a / b;
    if ((a % b) != 0 && a > 0) {
        ++q;
    }
    return q;
}

std::uint64_t isqrt64(std::uint64_t value) {
    if (value == 0) {
        return 0;
    }
    std::uint64_t root =
        static_cast<std::uint64_t>(std::sqrt(static_cast<double>(value)));
    while ((root + 1) * (root + 1) <= value && root < 0xFFFFFFFFu) {
        ++root;
    }
    while (root * root > value) {
        --root;
    }
    return root;
}

bool in_coord_range(std::int32_t value) {
    return value >= -kMaxRegionCoord && value <= kMaxRegionCoord;
}

struct Interval {
    std::int32_t left = 0;
    std::int32_t right = 0;
};

std::vector<Interval> normalize_intervals(std::vector<Interval> values) {
    std::sort(values.begin(), values.end(),
              [](const Interval& a, const Interval& b) {
                  if (a.left != b.left) {
                      return a.left < b.left;
                  }
                  return a.right < b.right;
              });
    std::vector<Interval> out;
    out.reserve(values.size());
    for (const Interval& iv : values) {
        if (iv.right <= iv.left) {
            continue;
        }
        if (!out.empty() && iv.left <= out.back().right) {
            if (iv.right > out.back().right) {
                out.back().right = iv.right;
            }
            continue;
        }
        out.push_back(iv);
    }
    return out;
}

std::vector<Interval> and_intervals(const std::vector<Interval>& a,
                                    const std::vector<Interval>& b) {
    std::vector<Interval> out;
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const std::int32_t left = a[i].left > b[j].left ? a[i].left : b[j].left;
        const std::int32_t right =
            a[i].right < b[j].right ? a[i].right : b[j].right;
        if (right > left) {
            out.push_back({left, right});
        }
        if (a[i].right < b[j].right) {
            ++i;
        } else {
            ++j;
        }
    }
    return out;
}

std::vector<Interval> diff_intervals(const std::vector<Interval>& a,
                                     const std::vector<Interval>& b) {
    std::vector<Interval> out;
    std::size_t j = 0;
    for (const Interval& ai : a) {
        while (j < b.size() && b[j].right <= ai.left) {
            ++j;
        }
        std::int32_t current = ai.left;
        std::size_t k = j;
        while (k < b.size() && b[k].left < ai.right) {
            if (b[k].left > current) {
                out.push_back(
                    {current, b[k].left < ai.right ? b[k].left : ai.right});
            }
            if (b[k].right > current) {
                current = b[k].right;
            }
            if (current >= ai.right) {
                break;
            }
            ++k;
        }
        if (current < ai.right) {
            out.push_back({current, ai.right});
        }
    }
    return out;
}

std::vector<Interval> or_intervals(const std::vector<Interval>& a,
                                   const std::vector<Interval>& b) {
    std::vector<Interval> all;
    all.reserve(a.size() + b.size());
    all.insert(all.end(), a.begin(), a.end());
    all.insert(all.end(), b.begin(), b.end());
    return normalize_intervals(std::move(all));
}

class GdiRegion {
public:
    void setRect(std::int32_t left, std::int32_t top, std::int32_t right,
                 std::int32_t bottom) {
        rects_.clear();
        if (right <= left || bottom <= top) {
            return;
        }
        rects_.push_back({left, top, right, bottom});
    }

    bool setEllipse(const RgnRect& box) {
        rects_.clear();
        if (!in_coord_range(box.left) || !in_coord_range(box.top) ||
            !in_coord_range(box.right) || !in_coord_range(box.bottom)) {
            return false;
        }
        if (box.empty()) {
            return true;
        }
        const std::int64_t l = box.left;
        const std::int64_t t = box.top;
        const std::int64_t r = box.right;
        const std::int64_t b = box.bottom;
        const std::int64_t rx2 = r - l;
        const std::int64_t ry2 = b - t;
        const std::int64_t cx2 = l + r;
        const std::int64_t cy2 = t + b;
        const std::uint64_t ry_sq =
            static_cast<std::uint64_t>(ry2) * static_cast<std::uint64_t>(ry2);
        const std::uint64_t rx_sq =
            static_cast<std::uint64_t>(rx2) * static_cast<std::uint64_t>(rx2);
        for (std::int64_t y = t; y < b; ++y) {
            const std::int64_t yy = 2 * y + 1 - cy2;
            const std::int64_t rem = ry2 * ry2 - yy * yy;
            if (rem < 0) {
                continue;
            }
            const std::uint64_t q = rx_sq * static_cast<std::uint64_t>(rem) /
                                    ry_sq;
            const std::int64_t xm =
                static_cast<std::int64_t>(isqrt64(q));
            std::int64_t xmin = ceil_div(cx2 - xm - 1, 2);
            std::int64_t xmax = floor_div(cx2 + xm - 1, 2);
            if (xmin < l) {
                xmin = l;
            }
            if (xmax > r - 1) {
                xmax = r - 1;
            }
            if (xmax < xmin) {
                continue;
            }
            rects_.push_back({static_cast<std::int32_t>(xmin),
                              static_cast<std::int32_t>(y),
                              static_cast<std::int32_t>(xmax + 1),
                              static_cast<std::int32_t>(y + 1)});
        }
        canonicalize();
        return true;
    }

    bool setPolygon(const RgnPoint* pts, std::size_t count,
                    std::int32_t fill_mode) {
        rects_.clear();
        if (fill_mode != kPolygonAlternate) {
            return false;
        }
        if (count < 3 || pts == nullptr) {
            return true;
        }
        std::int32_t min_x = pts[0].x;
        std::int32_t max_x = pts[0].x;
        std::int32_t min_y = pts[0].y;
        std::int32_t max_y = pts[0].y;
        for (std::size_t i = 0; i < count; ++i) {
            if (!in_coord_range(pts[i].x) || !in_coord_range(pts[i].y)) {
                return false;
            }
            min_x = std::min(min_x, pts[i].x);
            max_x = std::max(max_x, pts[i].x);
            min_y = std::min(min_y, pts[i].y);
            max_y = std::max(max_y, pts[i].y);
        }
        struct Cross {
            std::int64_t num = 0;
            std::int64_t den = 1;
        };
        for (std::int64_t y = min_y; y < max_y; ++y) {
            const std::int64_t yy = 2 * y + 1;
            std::vector<Cross> xs;
            for (std::size_t i = 0; i < count; ++i) {
                const RgnPoint& p = pts[i];
                const RgnPoint& q = pts[(i + 1) % count];
                if (p.y == q.y) {
                    continue;
                }
                std::int64_t px = p.x;
                std::int64_t py = p.y;
                std::int64_t qx = q.x;
                std::int64_t qy = q.y;
                if (py > qy) {
                    std::swap(px, qx);
                    std::swap(py, qy);
                }
                if (y < py || y >= qy) {
                    continue;
                }
                const std::int64_t dy = qy - py;
                xs.push_back({2 * px * dy + (yy - 2 * py) * (qx - px), dy});
            }
            if (xs.size() < 2) {
                continue;
            }
            std::sort(xs.begin(), xs.end(),
                      [](const Cross& a, const Cross& b) {
                          return a.num * b.den < b.num * a.den;
                      });
            for (std::size_t k = 0; k + 1 < xs.size(); k += 2) {
                const std::int64_t fa = floor_div(xs[k].num, xs[k].den);
                const std::int64_t cb =
                    ceil_div(xs[k + 1].num, xs[k + 1].den);
                std::int64_t xmin = ceil_div(fa, 2);
                std::int64_t xmax = floor_div(cb - 2, 2);
                if (xmin < min_x) {
                    xmin = min_x;
                }
                if (xmax > std::int64_t{max_x} - 1) {
                    xmax = std::int64_t{max_x} - 1;
                }
                if (xmax < xmin) {
                    continue;
                }
                rects_.push_back({static_cast<std::int32_t>(xmin),
                                  static_cast<std::int32_t>(y),
                                  static_cast<std::int32_t>(xmax + 1),
                                  static_cast<std::int32_t>(y + 1)});
            }
        }
        canonicalize();
        return true;
    }

    void combine(const GdiRegion& a, const GdiRegion& b, RgnCombine op) {
        std::vector<std::int32_t> ys;
        ys.reserve(2 * (a.rects_.size() + b.rects_.size()));
        for (const RgnRect& r : a.rects_) {
            ys.push_back(r.top);
            ys.push_back(r.bottom);
        }
        for (const RgnRect& r : b.rects_) {
            ys.push_back(r.top);
            ys.push_back(r.bottom);
        }
        std::sort(ys.begin(), ys.end());
        ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
        std::vector<RgnRect> out;
        for (std::size_t i = 0; i + 1 < ys.size(); ++i) {
            const std::int32_t y0 = ys[i];
            const std::int32_t y1 = ys[i + 1];
            if (y1 <= y0) {
                continue;
            }
            const std::vector<Interval> ia = intervals_at(a, y0, y1);
            const std::vector<Interval> ib = intervals_at(b, y0, y1);
            std::vector<Interval> res;
            switch (op) {
                case RgnCombine::And:
                    res = and_intervals(ia, ib);
                    break;
                case RgnCombine::Or:
                    res = or_intervals(ia, ib);
                    break;
                case RgnCombine::Xor:
                    res = or_intervals(diff_intervals(ia, ib),
                                       diff_intervals(ib, ia));
                    break;
                case RgnCombine::Diff:
                    res = diff_intervals(ia, ib);
                    break;
                case RgnCombine::Copy:
                    res = ia;
                    break;
            }
            for (const Interval& iv : res) {
                out.push_back({iv.left, y0, iv.right, y1});
            }
        }
        rects_ = std::move(out);
        canonicalize();
    }

    bool contains(std::int32_t x, std::int32_t y) const {
        for (const RgnRect& r : rects_) {
            if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) {
                return true;
            }
        }
        return false;
    }

    RgnRect bounds() const {
        if (rects_.empty()) {
            return RgnRect{};
        }
        RgnRect b = rects_[0];
        for (const RgnRect& r : rects_) {
            if (r.left < b.left) {
                b.left = r.left;
            }
            if (r.top < b.top) {
                b.top = r.top;
            }
            if (r.right > b.right) {
                b.right = r.right;
            }
            if (r.bottom > b.bottom) {
                b.bottom = r.bottom;
            }
        }
        return b;
    }

    std::int32_t type() const {
        if (rects_.empty()) {
            return kRgnNull;
        }
        return rects_.size() == 1 ? kRgnSimple : kRgnComplex;
    }

    std::size_t size() const { return rects_.size(); }

    std::size_t region_data_bytes() const {
        return kRegionDataHeader + kRegionDataRect * rects_.size();
    }

    void write_region_data(std::vector<std::uint8_t>* out) const {
        if (out == nullptr) {
            return;
        }
        const std::size_t bytes = region_data_bytes();
        out->assign(bytes, 0u);
        auto put32 = [out](std::size_t off, std::uint32_t v) {
            for (unsigned i = 0; i < 4; ++i) {
                (*out)[off + i] =
                    static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu);
            }
        };
        put32(0, static_cast<std::uint32_t>(bytes));
        put32(4, 1u);
        const RgnRect b = bounds();
        put32(8, static_cast<std::uint32_t>(b.left));
        put32(12, static_cast<std::uint32_t>(b.top));
        put32(16, static_cast<std::uint32_t>(b.right));
        put32(20, static_cast<std::uint32_t>(b.bottom));
        for (std::size_t i = 0; i < rects_.size(); ++i) {
            const std::size_t off = kRegionDataHeader + kRegionDataRect * i;
            put32(off, static_cast<std::uint32_t>(rects_[i].left));
            put32(off + 4, static_cast<std::uint32_t>(rects_[i].top));
            put32(off + 8, static_cast<std::uint32_t>(rects_[i].right));
            put32(off + 12, static_cast<std::uint32_t>(rects_[i].bottom));
        }
    }

    static constexpr std::size_t kRegionDataHeader = 32;
    static constexpr std::size_t kRegionDataRect = 16;

private:
    static std::vector<Interval> intervals_at(const GdiRegion& r,
                                              std::int32_t y0,
                                              std::int32_t y1) {
        std::vector<Interval> values;
        for (const RgnRect& rc : r.rects_) {
            if (rc.top <= y0 && rc.bottom >= y1) {
                values.push_back({rc.left, rc.right});
            }
        }
        return normalize_intervals(std::move(values));
    }

    void canonicalize() {
        std::vector<RgnRect> out;
        out.reserve(rects_.size());
        for (const RgnRect& r : rects_) {
            if (!r.empty()) {
                out.push_back(r);
            }
        }
        auto sort_by_top_left = [](std::vector<RgnRect>& v) {
            std::sort(v.begin(), v.end(),
                      [](const RgnRect& a, const RgnRect& b) {
                          if (a.top != b.top) {
                              return a.top < b.top;
                          }
                          if (a.left != b.left) {
                              return a.left < b.left;
                          }
                          if (a.bottom != b.bottom) {
                              return a.bottom < b.bottom;
                          }
                          return a.right < b.right;
                      });
        };
        auto merge_vertical = [](std::vector<RgnRect>& v) {
            std::map<std::pair<std::int32_t, std::int32_t>, std::size_t> open;
            std::vector<RgnRect> merged;
            merged.reserve(v.size());
            for (const RgnRect& r : v) {
                const std::pair<std::int32_t, std::int32_t> key{r.left, r.right};
                const auto it = open.find(key);
                if (it != open.end() && merged[it->second].bottom == r.top) {
                    merged[it->second].bottom = r.bottom;
                    continue;
                }
                open[key] = merged.size();
                merged.push_back(r);
            }
            v.swap(merged);
        };
        auto merge_horizontal = [](std::vector<RgnRect>& v) {
            std::sort(v.begin(), v.end(),
                      [](const RgnRect& a, const RgnRect& b) {
                          if (a.top != b.top) {
                              return a.top < b.top;
                          }
                          if (a.bottom != b.bottom) {
                              return a.bottom < b.bottom;
                          }
                          return a.left < b.left;
                      });
            std::vector<RgnRect> merged;
            merged.reserve(v.size());
            for (const RgnRect& r : v) {
                if (!merged.empty()) {
                    RgnRect& back = merged.back();
                    if (back.top == r.top && back.bottom == r.bottom &&
                        back.right == r.left) {
                        back.right = r.right;
                        continue;
                    }
                }
                merged.push_back(r);
            }
            v.swap(merged);
        };
        sort_by_top_left(out);
        merge_vertical(out);
        merge_horizontal(out);
        merge_vertical(out);
        sort_by_top_left(out);
        rects_.swap(out);
    }

    std::vector<RgnRect> rects_;
};

// ---------------------------------------------------------------------------
// Font description / deterministic metric model
// ---------------------------------------------------------------------------

struct FontDesc {
    std::int32_t height = -16;
    std::int32_t width = 0;
    std::int32_t escapement = 0;
    std::int32_t orientation = 0;
    std::int32_t weight = 400;
    std::uint8_t italic = 0;
    std::uint8_t underline = 0;
    std::uint8_t strike_out = 0;
    std::uint8_t charset = 0;
    std::uint8_t out_precision = 0;
    std::uint8_t clip_precision = 0;
    std::uint8_t quality = 0;
    std::uint8_t pitch_and_family = 0;
    std::string face_name;

    bool operator==(const FontDesc&) const = default;
};

struct FontDescHash {
    std::size_t operator()(const FontDesc& d) const noexcept {
        std::uint64_t h = 1469598103934665603ULL;
        auto mix = [&h](std::uint64_t value) {
            h ^= value;
            h *= 1099511628211ULL;
        };
        mix(static_cast<std::uint32_t>(d.height));
        mix(static_cast<std::uint32_t>(d.width));
        mix(static_cast<std::uint32_t>(d.escapement));
        mix(static_cast<std::uint32_t>(d.orientation));
        mix(static_cast<std::uint32_t>(d.weight));
        mix(d.italic);
        mix(d.underline);
        mix(d.strike_out);
        mix(d.charset);
        mix(d.out_precision);
        mix(d.clip_precision);
        mix(d.quality);
        mix(d.pitch_and_family);
        mix(static_cast<std::uint64_t>(std::hash<std::string>{}(d.face_name)));
        return static_cast<std::size_t>(h);
    }
};

struct FontModel {
    std::int32_t height = 16;
    std::int32_t ascent = 13;
    std::int32_t descent = 3;
    std::int32_t internal_leading = 1;
    std::int32_t external_leading = 0;
    std::uint32_t ave_char_width = 8;
    std::uint32_t max_char_width = 16;
    std::int32_t weight = 400;
    std::uint8_t italic = 0;
    std::uint8_t underlined = 0;
    std::uint8_t struck_out = 0;
    std::uint8_t charset = 0;
    std::uint8_t pitch_and_family = 0;
    std::uint32_t narrow_advance = 8;
    std::uint32_t full_advance = 16;
};

bool ascii_contains_lower(std::string_view haystack,
                          std::string_view needle) {
    if (needle.empty() || needle.size() > haystack.size()) {
        return false;
    }
    auto lower = [](char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (lower(haystack[i + j]) != needle[j]) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

int face_width_percent(const FontDesc& desc) {
    int percent = 50;
    bool matched = false;
    if (ascii_contains_lower(desc.face_name, "narrow") ||
        ascii_contains_lower(desc.face_name, "condensed")) {
        percent = 42;
        matched = true;
    } else if (ascii_contains_lower(desc.face_name, "mincho") ||
               ascii_contains_lower(desc.face_name, "serif") ||
               ascii_contains_lower(desc.face_name, "times") ||
               ascii_contains_lower(desc.face_name, "roman")) {
        percent = 52;
        matched = true;
    } else if (ascii_contains_lower(desc.face_name, "fixed") ||
               ascii_contains_lower(desc.face_name, "mono") ||
               ascii_contains_lower(desc.face_name, "terminal") ||
               ascii_contains_lower(desc.face_name, "courier") ||
               ascii_contains_lower(desc.face_name, "consolas")) {
        percent = 55;
        matched = true;
    } else if (ascii_contains_lower(desc.face_name, "gothic") ||
               ascii_contains_lower(desc.face_name, "sans") ||
               ascii_contains_lower(desc.face_name, "meiryo") ||
               ascii_contains_lower(desc.face_name, "arial") ||
               ascii_contains_lower(desc.face_name, "ui")) {
        percent = 50;
        matched = true;
    }
    if (!matched && !desc.face_name.empty()) {
        std::uint32_t sum = 0;
        for (const char ch : desc.face_name) {
            sum += static_cast<std::uint8_t>(ch);
        }
        percent += static_cast<int>(sum % 3u) - 1;
    }
    return percent;
}

FontModel compute_font_model(const FontDesc& desc) {
    std::int64_t abs_height =
        desc.height < 0 ? -static_cast<std::int64_t>(desc.height)
                        : static_cast<std::int64_t>(desc.height);
    if (abs_height == 0) {
        abs_height = 16;
    }
    if (abs_height < 1) {
        abs_height = 1;
    }
    if (abs_height > 512) {
        abs_height = 512;
    }
    const std::int32_t pixel_height = static_cast<std::int32_t>(abs_height);

    std::int32_t weight = desc.weight;
    if (weight <= 0) {
        weight = 400;
    }
    weight = std::clamp(weight, 1, 1000);

    const std::int64_t percent = face_width_percent(desc);
    std::int64_t narrow =
        (static_cast<std::int64_t>(pixel_height) * percent + 50) / 100;
    if (weight >= 600) {
        narrow += std::max<std::int64_t>(1, pixel_height / 16);
    }
    if (desc.width != 0) {
        std::int64_t width =
            desc.width < 0 ? -static_cast<std::int64_t>(desc.width)
                           : static_cast<std::int64_t>(desc.width);
        narrow = std::clamp<std::int64_t>(width, 1, 512);
    }
    narrow = std::clamp<std::int64_t>(narrow, 1, 1024);
    std::int64_t full =
        std::max<std::int64_t>(pixel_height, narrow * 2);
    full = std::clamp<std::int64_t>(full, 1, 2048);

    std::int32_t descent = 0;
    if (pixel_height >= 5) {
        descent = pixel_height / 5;
    } else if (pixel_height >= 2) {
        descent = 1;
    }
    const std::int32_t ascent = pixel_height - descent;
    const std::int32_t internal_leading =
        pixel_height >= 10 ? pixel_height / 10 : 0;

    FontModel model;
    model.height = pixel_height;
    model.ascent = ascent;
    model.descent = descent;
    model.internal_leading = internal_leading;
    model.external_leading = 0;
    model.ave_char_width = static_cast<std::uint32_t>(narrow);
    model.max_char_width = static_cast<std::uint32_t>(full);
    model.weight = weight;
    model.italic = desc.italic;
    model.underlined = desc.underline;
    model.struck_out = desc.strike_out;
    model.charset = desc.charset;
    model.pitch_and_family = desc.pitch_and_family;
    model.narrow_advance = static_cast<std::uint32_t>(narrow);
    model.full_advance = static_cast<std::uint32_t>(full);
    return model;
}

struct Extent {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

struct GlyphModel {
    std::uint32_t black_box_x = 0;
    std::uint32_t black_box_y = 0;
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    std::int32_t advance = 0;
    // Real FreeType glyph coverage (empty for the deterministic fallback;
    // the fallback path keeps its historical filled-box packing).
    std::vector<std::uint8_t> coverage;
};

bool is_utf8_face(const FontDesc& desc) {
    return desc.face_name == "Amayui UTF-8";
}

bool is_cp932_lead(std::uint8_t value) {
    return (value >= 0x81u && value <= 0x9Fu) ||
           (value >= 0xE0u && value <= 0xFCu);
}

bool is_cp932_trail(std::uint8_t value) {
    return (value >= 0x40u && value <= 0x7Eu) ||
           (value >= 0x80u && value <= 0xFCu);
}

// Returns true when the byte represents a full-width (double-byte) glyph and
// sets *consumed to the number of bytes that make up the character.
bool consume_char(const FontDesc& desc, std::string_view text,
                  std::size_t pos, std::size_t* consumed, bool* blank) {
    const auto byte = [&text](std::size_t i) {
        return static_cast<std::uint8_t>(
            static_cast<unsigned char>(text[i]));
    };
    const std::uint8_t first = byte(pos);
    *blank = first < 0x20u || first == 0x7Fu;
    if (first == 0u) {
        *consumed = 1;
        return false;
    }
    if (is_utf8_face(desc)) {
        std::size_t n = 1;
        if (first >= 0xF0u && first <= 0xF4u) {
            n = 4;
        } else if (first >= 0xE0u && first <= 0xEFu) {
            n = 3;
        } else if (first >= 0xC2u && first <= 0xDFu) {
            n = 2;
        }
        if (n > text.size() - pos) {
            n = 1;
        }
        for (std::size_t k = 1; k < n; ++k) {
            if ((byte(pos + k) & 0xC0u) != 0x80u) {
                n = 1;
                break;
            }
        }
        *consumed = n;
        return first >= 0x80u;
    }
    if (is_cp932_lead(first)) {
        if (pos + 1 < text.size() &&
            is_cp932_trail(byte(pos + 1))) {
            *consumed = 2;
            return true;
        }
        *consumed = 1;
        return true;
    }
    *consumed = 1;
    return !((first < 0x80u) || (first >= 0xA1u && first <= 0xDFu));
}

Extent compute_extent(const FontDesc& desc, const FontModel& model,
                      std::string_view text) {
    std::int64_t width = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t consumed = 1;
        bool blank = false;
        const bool full =
            consume_char(desc, text, pos, &consumed, &blank);
        if (!blank) {
            width += full ? model.full_advance : model.narrow_advance;
            if (width > 0x7FFFFFFFLL) {
                width = 0x7FFFFFFFLL;
                break;
            }
        }
        pos += consumed == 0 ? 1 : consumed;
    }
    Extent extent;
    extent.width = static_cast<std::uint32_t>(width);
    extent.height = static_cast<std::uint32_t>(model.height);
    return extent;
}

GlyphModel compute_glyph(const FontDesc& desc, const FontModel& model,
                         std::uint32_t uchar) {
    GlyphModel glyph;
    const bool utf8 = is_utf8_face(desc);
    bool full = false;
    if (utf8) {
        full = uchar > 0x7Fu;
    } else if (uchar > 0xFFu) {
        full = true;
    } else if (uchar >= 0xA1u && uchar <= 0xDFu) {
        full = false;  // half-width katakana
    } else {
        full = uchar >= 0x80u;
    }
    const std::uint32_t advance =
        full ? model.full_advance : model.narrow_advance;
    glyph.advance = static_cast<std::int32_t>(advance);
    const bool blank = uchar == 0u || uchar < 0x20u || uchar == 0x7Fu;
    if (blank) {
        if (uchar == 0u) {
            glyph.advance = 0;
        }
        return glyph;
    }
    glyph.black_box_x = advance;
    glyph.black_box_y = static_cast<std::uint32_t>(model.ascent);
    glyph.origin_x = 0;
    glyph.origin_y = model.ascent;
    return glyph;
}

// ---------------------------------------------------------------------------
// Host FreeType font bridge (used when FontEngine is available; otherwise
// every helper falls back to the deterministic model above)
// ---------------------------------------------------------------------------
int font_pixel_size(const FontDesc& desc) {
    std::int64_t height = desc.height < 0
                              ? -static_cast<std::int64_t>(desc.height)
                              : static_cast<std::int64_t>(desc.height);
    if (height == 0) height = 16;
    if (height < 1) height = 1;
    if (height > 512) height = 512;
    return static_cast<int>(height);
}

bool font_is_bold(const FontDesc& desc) { return desc.weight >= 700; }

// lift `gdiHalfEmReferenceRequest`: MS Gothic + |lfWidth| == |lfHeight|/2 is a
// neutral reference request on real GDI; skip lfWidth scaling for it.
bool half_em_reference_request(const FontDesc& desc) {
    if (desc.width == 0 || desc.height == 0) return false;
    const long long h =
        desc.height < 0 ? -static_cast<long long>(desc.height) : desc.height;
    const long long w =
        desc.width < 0 ? -static_cast<long long>(desc.width) : desc.width;
    if (h <= 0 || w * 2 != h) return false;
    static const char kMsGothic[] =
        "\x82\x6C\x82\x72\x20\x83\x53\x83\x56\x83\x62\x83\x4E";
    constexpr std::size_t kMsGothicLen = sizeof(kMsGothic) - 1;
    const std::string& name = desc.face_name;
    if (name.size() == kMsGothicLen &&
        name.compare(0, kMsGothicLen, kMsGothic) == 0) {
        return true;
    }
    if (name.size() == kMsGothicLen + 1 && name[0] == '@' &&
        name.compare(1, kMsGothicLen, kMsGothic) == 0) {
        return true;
    }
    std::string lower;
    lower.reserve(name.size());
    for (const char c : name) {
        lower.push_back(static_cast<char>(
            c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
    return lower == "ms gothic" || lower == "@ms gothic";
}

// A-version `uChar` → Unicode codepoint for the host FreeType face.
char32_t engine_codepoint(const FontDesc& desc, std::uint32_t uchar) {
    if (is_utf8_face(desc)) return static_cast<char32_t>(uchar);
    return static_cast<char32_t>(
        kernel32::cp932_uchar_to_unicode(uchar));
}

// A-version text bytes → Unicode codepoints (CP932 unless the UTF-8 sentinel
// face was requested; invalid UTF-8 bytes become U+FFFD).
bool decode_engine_text(const FontDesc& desc, std::string_view text,
                        std::vector<char32_t>* out) {
    out->clear();
    if (is_utf8_face(desc)) {
        std::size_t i = 0;
        while (i < text.size()) {
            const std::uint8_t b0 =
                static_cast<std::uint8_t>(text[i]);
            if (b0 < 0x80u) {
                out->push_back(static_cast<char32_t>(b0));
                ++i;
                continue;
            }
            std::size_t need = 0;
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
            bool ok = need != 0 && i + need < text.size();
            for (std::size_t k = 1; ok && k <= need; ++k) {
                const std::uint8_t cont =
                    static_cast<std::uint8_t>(text[i + k]);
                if ((cont & 0xC0u) != 0x80u) {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (cont & 0x3Fu);
            }
            if (ok) {
                ok = cp >= min && cp <= 0x10FFFFu &&
                     !(cp >= 0xD800u && cp <= 0xDFFFu);
            }
            if (!ok) {
                out->push_back(0xFFFDu);
                ++i;
                continue;
            }
            out->push_back(cp);
            i += need + 1;
        }
        return true;
    }
    std::size_t i = 0;
    while (i < text.size()) {
        const std::uint8_t b0 = static_cast<std::uint8_t>(text[i]);
        if (is_cp932_lead(b0) && i + 1 < text.size()) {
            const std::uint8_t b1 =
                static_cast<std::uint8_t>(text[i + 1]);
            if (is_cp932_trail(b1)) {
                const std::uint32_t uchar =
                    (static_cast<std::uint32_t>(b0) << 8) | b1;
                out->push_back(static_cast<char32_t>(
                    kernel32::cp932_uchar_to_unicode(uchar)));
                i += 2;
                continue;
            }
        }
        out->push_back(static_cast<char32_t>(
            kernel32::cp932_uchar_to_unicode(b0)));
        ++i;
    }
    return true;
}

FontEngine* font_engine_if_available(ThreadCtx& thread) {
    if (thread.process == nullptr) return nullptr;
    FontEngine& fonts = thread.process->fonts();
    return fonts.available() ? &fonts : nullptr;
}

bool real_glyph(FontEngine& fonts, const FontDesc& desc, char32_t cp,
                GlyphModel* out) {
    const int size = font_pixel_size(desc);
    const bool bold = font_is_bold(desc);
    GlyphMask mask;
    if (!fonts.glyph(cp, size, bold, &mask)) return false;
    if (desc.width != 0 && !half_em_reference_request(desc)) {
        int natural_num = 0;
        int natural_den = 0;
        if (fonts.naturalAverageWidth(size, bold, &natural_num,
                                      &natural_den)) {
            GlyphMask scaled;
            fontWidthScaleGlyph(mask, natural_num, natural_den, desc.width,
                                &scaled);
            mask = std::move(scaled);
        }
    }
    GlyphModel glyph;
    glyph.black_box_x =
        static_cast<std::uint32_t>(std::max(0, mask.black_box_x));
    glyph.black_box_y =
        static_cast<std::uint32_t>(std::max(0, mask.black_box_y));
    glyph.origin_x = mask.origin_x;
    glyph.origin_y = mask.origin_y;
    glyph.advance = mask.advance;
    glyph.coverage = std::move(mask.coverage);
    *out = std::move(glyph);
    return true;
}

bool real_text_metrics(FontEngine& fonts, const FontDesc& desc,
                       FontModel* out) {
    const int size = font_pixel_size(desc);
    const bool bold = font_is_bold(desc);
    HostTextMetrics tm;
    if (!fonts.metrics(size, bold, &tm)) return false;
    FontModel model;
    model.height = tm.height;
    model.ascent = tm.ascent;
    model.descent = tm.descent;
    model.internal_leading = tm.internal_leading;
    model.external_leading = tm.external_leading;
    model.ave_char_width = static_cast<std::uint32_t>(
        std::max(0, tm.ave_char_width));
    model.max_char_width = static_cast<std::uint32_t>(
        std::max(0, tm.max_char_width));
    if (desc.width != 0) {
        const long long width =
            desc.width < 0 ? -static_cast<long long>(desc.width) : desc.width;
        const int requested =
            width > 0x7FFFFFFFll ? 0x7FFFFFFF : static_cast<int>(width);
        if (!half_em_reference_request(desc)) {
            int natural_num = 0;
            int natural_den = 0;
            int max_char_width =
                static_cast<int>(model.max_char_width);
            if (fonts.naturalAverageWidth(size, bold, &natural_num,
                                          &natural_den)) {
                max_char_width = fontWidthScaleValue(
                    max_char_width, natural_num, natural_den, desc.width);
            } else {
                max_char_width = fontWidthScaleValue(
                    max_char_width,
                    static_cast<int>(model.ave_char_width), 1, desc.width);
            }
            if (max_char_width < requested) max_char_width = requested;
            model.max_char_width = static_cast<std::uint32_t>(
                std::max(0, max_char_width));
        }
        model.ave_char_width = static_cast<std::uint32_t>(requested);
    }
    model.weight = desc.weight;
    model.italic = desc.italic;
    model.underlined = desc.underline;
    model.struck_out = desc.strike_out;
    model.charset = desc.charset;
    model.pitch_and_family = desc.pitch_and_family;
    *out = model;
    return true;
}

// Pack a real FreeType glyph's continuous coverage into the GGO buffer
// layout: BITMAP = 1bpp rows DWORD-aligned; GRAY2/4/8 = byte-per-pixel
// arrays (values 0..4 / 0..16 / 0..64) with rows DWORD-aligned.
bool pack_real_glyph(const GlyphModel& glyph, std::uint32_t format,
                     std::vector<std::uint8_t>* out) {
    const int width = static_cast<int>(glyph.black_box_x);
    const int height = static_cast<int>(glyph.black_box_y);
    if (width < 0 || height < 0) return false;
    std::uint32_t pitch = 0;
    if (format == kGgoBitmap) {
        pitch = static_cast<std::uint32_t>(((width + 31) >> 5) << 2);
    } else if (format == kGgoGray2 || format == kGgoGray4 ||
               format == kGgoGray8) {
        pitch = static_cast<std::uint32_t>((width + 3) & ~3);
    } else {
        return false;
    }
    const std::uint64_t total =
        static_cast<std::uint64_t>(pitch) * static_cast<std::uint64_t>(height);
    if (total > 0xFFFFFFFFULL) return false;
    out->assign(static_cast<std::size_t>(total), 0);
    if (width == 0 || height == 0) return true;
    if (glyph.coverage.size() <
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {
        return false;
    }
    const std::uint32_t max_level =
        format == kGgoGray2 ? kGray2MaxLevel
                            : (format == kGgoGray4 ? kGray4MaxLevel
                                                   : kGray8MaxLevel);
    for (int row = 0; row < height; ++row) {
        std::uint8_t* dst = out->data() + static_cast<std::size_t>(row) * pitch;
        for (int col = 0; col < width; ++col) {
            const std::uint8_t coverage =
                glyph.coverage[static_cast<std::size_t>(row) * width + col];
            if (format == kGgoBitmap) {
                if (coverage >= 128u) {
                    dst[col >> 3] |= static_cast<std::uint8_t>(
                        0x80u >> (col & 7));
                }
            } else {
                const std::uint32_t level =
                    (static_cast<std::uint32_t>(coverage) * max_level + 127u) /
                    255u;
                dst[col] = static_cast<std::uint8_t>(
                    std::min(level, max_level));
            }
        }
    }
    return true;
}

class GdiMetricsCache {
public:
    FontModel model(const FontDesc& desc) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = models_.find(desc);
            if (it != models_.end()) {
                return it->second;
            }
        }
        const FontModel computed = compute_font_model(desc);
        std::lock_guard<std::mutex> lock(mutex_);
        if (models_.size() >= 512u) {
            models_.clear();
        }
        models_.emplace(desc, computed);
        return computed;
    }

    Extent extent(const FontDesc& desc, const FontModel& model,
                  std::string_view text) {
        TextKey key{desc, std::string(text)};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = extents_.find(key);
            if (it != extents_.end()) {
                return it->second;
            }
        }
        const Extent computed = compute_extent(desc, model, text);
        std::lock_guard<std::mutex> lock(mutex_);
        if (extents_.size() >= 2048u) {
            extents_.clear();
        }
        extents_.emplace(std::move(key), computed);
        return computed;
    }

    GlyphModel glyph(const FontDesc& desc, std::uint32_t uchar) {
        GlyphKey key{desc, uchar};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto it = glyphs_.find(key);
            if (it != glyphs_.end()) {
                return it->second;
            }
        }
        const FontModel model = this->model(desc);
        const GlyphModel computed = compute_glyph(desc, model, uchar);
        std::lock_guard<std::mutex> lock(mutex_);
        if (glyphs_.size() >= 4096u) {
            glyphs_.clear();
        }
        glyphs_.emplace(std::move(key), computed);
        return computed;
    }

private:
    struct TextKey {
        FontDesc desc;
        std::string text;
        bool operator==(const TextKey&) const = default;
    };
    struct TextKeyHash {
        std::size_t operator()(const TextKey& key) const noexcept {
            const std::size_t seed = FontDescHash{}(key.desc);
            return seed ^ (std::hash<std::string>{}(key.text) +
                           0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
        }
    };
    struct GlyphKey {
        FontDesc desc;
        std::uint32_t uchar = 0;
        bool operator==(const GlyphKey&) const = default;
    };
    struct GlyphKeyHash {
        std::size_t operator()(const GlyphKey& key) const noexcept {
            const std::size_t seed = FontDescHash{}(key.desc);
            return seed ^ (static_cast<std::size_t>(key.uchar) +
                           0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2));
        }
    };

    std::mutex mutex_;
    std::unordered_map<FontDesc, FontModel, FontDescHash> models_;
    std::unordered_map<TextKey, Extent, TextKeyHash> extents_;
    std::unordered_map<GlyphKey, GlyphModel, GlyphKeyHash> glyphs_;
};

GdiMetricsCache& metrics_cache() {
    static GdiMetricsCache cache;
    return cache;
}

// ---------------------------------------------------------------------------
// DC state / GDI object table
// ---------------------------------------------------------------------------

struct DcState {
    std::uint32_t font_handle = 0;
    FontDesc font;
    std::uint32_t bitmap_handle = 0;
    std::uint32_t pen_handle = 0;
    std::uint32_t brush_handle = 0;
    std::uint32_t palette_handle = 0;
    std::uint32_t text_color = 0x00FFFFFFu;
    std::uint32_t bk_color = 0x00000000u;
    std::int32_t bk_mode = kOpaque;
    bool display = false;
    std::string device;
    // Optional target surface bound by DirectDraw GetDC (unbound = no
    // drawable target; TextOutA aborts loudly on such a DC).
    GdiDcSurface surface;
    std::uint32_t text_calls = 0;
    std::uint32_t glyphs_drawn = 0;
    std::uint32_t pixels_written = 0;
};

// ---------------------------------------------------------------------------
// DC surface rasterization (TextOutA on a surface-bound DC)
// ---------------------------------------------------------------------------

struct RgbColor {
    int r = 0;
    int g = 0;
    int b = 0;
};

RgbColor decode_colorref(std::uint32_t colorref) {
    RgbColor c;
    c.r = static_cast<int>(colorref & 0xFFu);
    c.g = static_cast<int>((colorref >> 8) & 0xFFu);
    c.b = static_cast<int>((colorref >> 16) & 0xFFu);
    return c;
}

unsigned mask_shift(std::uint32_t mask) {
    unsigned shift = 0;
    while (mask != 0u && (mask & 1u) == 0u) {
        mask >>= 1;
        ++shift;
    }
    return shift;
}

unsigned mask_bits(std::uint32_t mask) {
    unsigned bits = 0;
    while (mask != 0u) {
        bits += mask & 1u;
        mask >>= 1;
    }
    return bits;
}

// Same GDI channel math as emulator-lift's pixel_format helpers: expansion
// floors (v*255/max), packing rounds ((v*max+127)/255).
int expand_channel_gdi(std::uint32_t raw, std::uint32_t mask) {
    if (mask == 0u) return 0;
    const unsigned bits = mask_bits(mask);
    if (bits == 0u) return 0;
    const std::uint64_t maxv =
        (bits >= 32u) ? 0xFFFFFFFFull : ((1ull << bits) - 1ull);
    const std::uint64_t v =
        (static_cast<std::uint64_t>(raw & mask)) >> mask_shift(mask);
    return static_cast<int>(v * 255ull / maxv);
}

std::uint32_t pack_channel_gdi(unsigned v8, std::uint32_t mask) {
    if (mask == 0u) return 0u;
    const unsigned bits = mask_bits(mask);
    if (bits == 0u) return 0u;
    const std::uint64_t maxv =
        (bits >= 32u) ? 0xFFFFFFFFull : ((1ull << bits) - 1ull);
    unsigned v = v8 > 255u ? 255u : v8;
    const std::uint64_t scaled =
        (static_cast<std::uint64_t>(v) * maxv + 127ull) / 255ull;
    return (static_cast<std::uint32_t>(scaled) << mask_shift(mask)) & mask;
}

bool surface_format_supported(const GdiDcSurfaceDesc& d) {
    if (d.pixels_ea == 0u || d.width <= 0 || d.height <= 0) return false;
    if (d.bpp != 16u && d.bpp != 32u) return false;
    const std::uint32_t bytes = d.bpp / 8u;
    if (bytes == 0u ||
        static_cast<std::uint64_t>(d.width) * bytes >
            static_cast<std::uint64_t>(d.pitch)) {
        return false;
    }
    if (d.rmask == 0u || d.gmask == 0u || d.bmask == 0u) return false;
    const std::uint32_t allowed =
        d.bpp == 32u ? 0xFFFFFFFFu : 0x0000FFFFu;
    if ((d.rmask & ~allowed) != 0u || (d.gmask & ~allowed) != 0u ||
        (d.bmask & ~allowed) != 0u || (d.amask & ~allowed) != 0u) {
        return false;
    }
    if ((d.rmask & d.gmask) != 0u || (d.rmask & d.bmask) != 0u ||
        (d.gmask & d.bmask) != 0u) {
        return false;
    }
    const std::uint64_t total =
        static_cast<std::uint64_t>(d.pitch) * static_cast<std::uint64_t>(d.height);
    if (total == 0u || total > 0xFFFFFFFFull) return false;
    return true;
}

std::uint32_t read_surface_pixel(const std::uint8_t* base,
                                 const GdiDcSurfaceDesc& s, int x, int y) {
    const std::size_t bytes = s.bpp / 8u;
    const std::size_t off = static_cast<std::size_t>(y) * s.pitch +
                            static_cast<std::size_t>(x) * bytes;
    std::uint32_t value = 0;
    std::memcpy(&value, base + off, bytes);
    return value;
}

void store_surface_pixel(std::uint8_t* base, const GdiDcSurfaceDesc& s, int x,
                         int y, std::uint32_t value) {
    const std::size_t bytes = s.bpp / 8u;
    const std::size_t off = static_cast<std::size_t>(y) * s.pitch +
                            static_cast<std::size_t>(x) * bytes;
    std::memcpy(base + off, &value, bytes);
}

void fill_surface_rect(std::uint8_t* base, const GdiDcSurfaceDesc& s, int x0,
                       int y0, int w, int h, const RgbColor& color) {
    const std::uint32_t solid = pack_channel_gdi(color.r, s.rmask) |
                                pack_channel_gdi(color.g, s.gmask) |
                                pack_channel_gdi(color.b, s.bmask);
    for (int row = 0; row < h; ++row) {
        const int y = y0 + row;
        if (y < 0 || y >= s.height) continue;
        for (int col = 0; col < w; ++col) {
            const int x = x0 + col;
            if (x < 0 || x >= s.width) continue;
            store_surface_pixel(base, s, x, y, solid);
        }
    }
}

void blend_surface_pixel(std::uint8_t* base, const GdiDcSurfaceDesc& s, int x,
                         int y, const RgbColor& color, int coverage,
                         std::uint32_t* written) {
    if (x < 0 || y < 0 || x >= s.width || y >= s.height) return;
    if (coverage <= 0) return;
    if (coverage > 255) coverage = 255;
    const std::uint32_t before = read_surface_pixel(base, s, x, y);
    const int dr = expand_channel_gdi(before, s.rmask);
    const int dg = expand_channel_gdi(before, s.gmask);
    const int db = expand_channel_gdi(before, s.bmask);
    const int keep = 255 - coverage;
    const int r = (color.r * coverage + dr * keep) / 255;
    const int g = (color.g * coverage + dg * keep) / 255;
    const int b = (color.b * coverage + db * keep) / 255;
    std::uint32_t out =
        before & ~(s.rmask | s.gmask | s.bmask);
    out |= pack_channel_gdi(static_cast<unsigned>(r), s.rmask);
    out |= pack_channel_gdi(static_cast<unsigned>(g), s.gmask);
    out |= pack_channel_gdi(static_cast<unsigned>(b), s.bmask);
    store_surface_pixel(base, s, x, y, out);
    if (written != nullptr) ++*written;
}

// Renders one TextOutA string into the bound surface (surface != nullptr), or
// performs lift's screen-DC accounting (surface == nullptr).  The host font
// backend is required (lift's gdiDrawText returns not-ok when gdiTextMetrics
// fails); glyph coverage comes from FontEngine, never from the deterministic
// FontModel fallback.  Never called with the GDI table lock held.
bool paint_text(ThreadCtx& thread, const FontDesc& desc,
                std::uint32_t text_color, std::uint32_t bk_color,
                std::int32_t bk_mode, const GdiDcSurface* surface, int x, int y,
                const std::string& text, std::uint32_t* glyphs_out,
                std::uint32_t* pixels_out, bool* surface_missing) {
    if (glyphs_out != nullptr) *glyphs_out = 0u;
    if (pixels_out != nullptr) *pixels_out = 0u;
    if (surface_missing != nullptr) *surface_missing = false;
    if (thread.process == nullptr) {
        return false;
    }
    std::uint8_t* base = nullptr;
    if (surface != nullptr) {
        if (!surface->bound() || !surface_format_supported(surface->desc)) {
            return false;
        }
        if (surface->desc.alive != nullptr &&
            !surface->desc.alive(thread, surface->desc.token)) {
            if (surface_missing != nullptr) *surface_missing = true;
            return false;
        }
        MemoryArena& memory = thread.process->memory();
        const std::uint64_t total =
            static_cast<std::uint64_t>(surface->desc.pitch) *
            static_cast<std::uint64_t>(surface->desc.height);
        if (!memory.range_writable(surface->desc.pixels_ea,
                                   static_cast<std::size_t>(total))) {
            return false;
        }
        base = memory.base() + surface->desc.pixels_ea;
    }

    FontEngine* fonts = font_engine_if_available(thread);
    if (fonts == nullptr) return false;  // lift: no host font -> TextOutA 0
    FontModel model;
    if (!real_text_metrics(*fonts, desc, &model)) return false;
    const int cell_height = std::max(0, model.height);
    const int baseline = y + model.ascent;
    const RgbColor fg = decode_colorref(text_color);
    const RgbColor bg = decode_colorref(bk_color);
    std::vector<char32_t> codepoints;
    decode_engine_text(desc, text, &codepoints);
    int pen = x;
    std::uint32_t glyphs = 0u;
    std::uint32_t pixels = 0u;
    for (const char32_t cp : codepoints) {
        GlyphModel glyph;
        if (!real_glyph(*fonts, desc, cp, &glyph)) return false;
        const std::uint32_t bw = glyph.black_box_x;
        const std::uint32_t bh = glyph.black_box_y;
        if (bw > 8192u || bh > 8192u) return false;
        const std::size_t needed =
            static_cast<std::size_t>(bw) * static_cast<std::size_t>(bh);
        if (glyph.coverage.size() < needed) return false;
        if (surface != nullptr && bk_mode == kOpaque) {
            fill_surface_rect(base, surface->desc, pen, y, glyph.advance,
                              cell_height, bg);
        }
        for (std::uint32_t row = 0; row < bh; ++row) {
            for (std::uint32_t col = 0; col < bw; ++col) {
                const int coverage = static_cast<int>(
                    glyph.coverage[static_cast<std::size_t>(row) * bw + col]);
                if (coverage <= 0) continue;
                if (surface != nullptr) {
                    blend_surface_pixel(
                        base, surface->desc,
                        pen + glyph.origin_x + static_cast<int>(col),
                        baseline - glyph.origin_y + static_cast<int>(row), fg,
                        coverage, &pixels);
                } else {
                    ++pixels;  // screen DC: same coverage accounting, no write
                }
            }
        }
        ++glyphs;
        pen += glyph.advance;
    }
    if (glyphs_out != nullptr) *glyphs_out = glyphs;
    if (pixels_out != nullptr) *pixels_out = pixels;
    return true;
}

enum class GdiKind : std::uint8_t {
    Dc,
    Font,
    Bitmap,
    Brush,
    Pen,
    Region,
    FontMem,
};

struct GdiObject {
    GdiKind kind = GdiKind::Font;
    std::uint32_t selected_refcount = 0;
    DcState dc;
    FontDesc font;
    GdiRegion region;
    std::uint32_t font_mem_bytes = 0;
    std::uint32_t font_mem_id = 0;  // FontEngine memory-font id (0 = none)
};

struct GdiStore {
    std::mutex mutex;
    std::unordered_map<std::uint32_t, GdiObject> objects;
    std::uint32_t next_handle = 0x00020000u;

    std::uint32_t issue_locked() {
        if (next_handle == 0u || next_handle >= 0xFFFFFFFFu) {
            return 0u;
        }
        return next_handle++;
    }
};

GdiStore& store() {
    static GdiStore s;
    return s;
}

bool is_stock_handle(std::uint32_t handle) {
    return handle >= kStockObjectBase &&
           handle < kStockObjectBase + kStockObjectMax;
}

int stock_index(std::uint32_t handle) {
    if (!is_stock_handle(handle)) {
        return -1;
    }
    return static_cast<int>(handle - kStockObjectBase);
}

bool is_stock_font(int index) {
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

bool is_deletable_kind(GdiKind kind) {
    switch (kind) {
        case GdiKind::Font:
        case GdiKind::Bitmap:
        case GdiKind::Brush:
        case GdiKind::Pen:
        case GdiKind::Region:
            return true;
        default:
            return false;
    }
}

bool is_selectable_kind(GdiKind kind) {
    switch (kind) {
        case GdiKind::Font:
        case GdiKind::Bitmap:
        case GdiKind::Brush:
        case GdiKind::Pen:
            return true;
        default:
            return false;
    }
}

void decrement_selection(GdiStore& s, std::uint32_t handle) {
    if (handle == 0u || is_stock_handle(handle)) {
        return;
    }
    const auto it = s.objects.find(handle);
    if (it != s.objects.end() && it->second.selected_refcount > 0u) {
        --it->second.selected_refcount;
    }
}

std::uint32_t create_object(GdiObject&& object) {
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const std::uint32_t handle = s.issue_locked();
    if (handle == 0u) {
        return 0u;
    }
    s.objects.emplace(handle, std::move(object));
    return handle;
}

bool copy_dc_font(ThreadCtx& thread, std::uint32_t hdc, FontDesc* out) {
    if (thread.process == nullptr) {
        return false;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(hdc);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return false;
    }
    *out = it->second.dc.font;
    return true;
}

// ---------------------------------------------------------------------------
// Guest-memory helpers (only MemoryArena's checked rd*/wr* helpers)
// ---------------------------------------------------------------------------

bool read_guest_ansi(ThreadCtx& thread, std::uint32_t address,
                     std::string* out) {
    out->clear();
    if (address == 0u || thread.process == nullptr) {
        return address == 0u;
    }
    auto& memory = thread.process->memory();
    const std::uint64_t room =
        (std::uint64_t{1} << 32) - static_cast<std::uint64_t>(address);
    const std::size_t limit =
        room < kMaxGuestStringBytes ? static_cast<std::size_t>(room)
                                    : kMaxGuestStringBytes;
    for (std::size_t offset = 0; offset < limit; ++offset) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(offset));
        if (!value.has_value()) {
            return false;
        }
        if (*value == 0u) {
            return true;
        }
        out->push_back(static_cast<char>(*value));
    }
    return false;
}

bool read_guest_bytes(ThreadCtx& thread, std::uint32_t address,
                      std::size_t size,
                      std::vector<std::uint8_t>* out) {
    out->assign(size, 0u);
    if (thread.process == nullptr) {
        return false;
    }
    if (address == 0u ||
        static_cast<std::uint64_t>(address) + size >
            (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t i = 0; i < size; ++i) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(i));
        if (!value.has_value()) {
            return false;
        }
        (*out)[i] = *value;
    }
    return true;
}

bool write_guest_bytes(ThreadCtx& thread, std::uint32_t address,
                       const std::uint8_t* data, std::size_t size) {
    if (thread.process == nullptr || address == 0u) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + size >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::size_t i = 0; i < size; ++i) {
        if (!memory.wr8(address + static_cast<std::uint32_t>(i), data[i])) {
            return false;
        }
    }
    return true;
}

bool write_guest_u32(ThreadCtx& thread, std::uint32_t address,
                     std::uint32_t value) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    return thread.process->memory().wr32(address, value);
}

bool read_guest_u32(ThreadCtx& thread, std::uint32_t address,
                    std::uint32_t* out) {
    if (thread.process == nullptr || address == 0u ||
        address > 0xFFFFFFFFu - 3u) {
        return false;
    }
    const auto value = thread.process->memory().rd32(address);
    if (!value.has_value()) {
        return false;
    }
    *out = *value;
    return true;
}

bool read_ansi_text(ThreadCtx& thread, std::uint32_t address,
                    std::int32_t cch, std::string* out) {
    out->clear();
    if (thread.process == nullptr) {
        return false;
    }
    if (address == 0u) {
        return true;
    }
    if (cch == 0) {
        return true;
    }
    if (cch < 0) {
        return read_guest_ansi(thread, address, out);
    }
    const std::size_t count = static_cast<std::size_t>(cch);
    if (count > kMaxGuestTextBytes) {
        return false;
    }
    if (static_cast<std::uint64_t>(address) + count >
        (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    out->resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto value =
            memory.rd8(address + static_cast<std::uint32_t>(i));
        if (!value.has_value()) {
            out->clear();
            return false;
        }
        (*out)[i] = static_cast<char>(*value);
    }
    return true;
}

// Validates a large guest range by checking both ends of every 4 KiB page it
// touches (MemoryArena maps/protects at page granularity; rd8 checks the
// containing region as well).  Used for AddFontMemResourceEx's opaque image.
bool guest_range_readable(ThreadCtx& thread, std::uint32_t address,
                          std::uint32_t size) {
    if (thread.process == nullptr || address == 0u || size == 0u) {
        return false;
    }
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + size;
    if (end > (std::uint64_t{1} << 32)) {
        return false;
    }
    auto& memory = thread.process->memory();
    for (std::uint64_t page = begin & ~std::uint64_t{4095};
         page < end; page += 4096u) {
        const std::uint64_t first = page < begin ? begin : page;
        const std::uint64_t last =
            (page + 4096u) > end ? end - 1u : page + 4095u;
        if (!memory.rd8(static_cast<std::uint32_t>(first)).has_value()) {
            return false;
        }
        if (!memory.rd8(static_cast<std::uint32_t>(last)).has_value()) {
            return false;
        }
    }
    return true;
}

void put_u32(std::uint8_t* bytes, std::uint32_t value) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    bytes[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    bytes[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

std::uint32_t get_u32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

bool write_text_metric(ThreadCtx& thread, std::uint32_t address,
                       const FontModel& model) {
    if (address == 0u || address > 0xFFFFFFFFu - (kTextMetricSize - 1u)) {
        return false;
    }
    std::array<std::uint8_t, kTextMetricSize> bytes{};
    put_u32(bytes.data() + 0, static_cast<std::uint32_t>(model.height));
    put_u32(bytes.data() + 4, static_cast<std::uint32_t>(model.ascent));
    put_u32(bytes.data() + 8, static_cast<std::uint32_t>(model.descent));
    put_u32(bytes.data() + 12,
            static_cast<std::uint32_t>(model.internal_leading));
    put_u32(bytes.data() + 16,
            static_cast<std::uint32_t>(model.external_leading));
    put_u32(bytes.data() + 20, model.ave_char_width);
    put_u32(bytes.data() + 24, model.max_char_width);
    put_u32(bytes.data() + 28, static_cast<std::uint32_t>(model.weight));
    put_u32(bytes.data() + 32, 0u);  // tmOverhang
    put_u32(bytes.data() + 36, 96u);  // tmDigitizedAspectX
    put_u32(bytes.data() + 40, 96u);  // tmDigitizedAspectY
    bytes[44] = 0x20u;        // tmFirstChar
    bytes[45] = 0xFFu;        // tmLastChar
    bytes[46] = static_cast<std::uint8_t>('?');  // tmDefaultChar
    bytes[47] = static_cast<std::uint8_t>(' ');  // tmBreakChar
    bytes[48] = model.italic;
    bytes[49] = model.underlined;
    bytes[50] = model.struck_out;
    // TMPF_TRUETYPE (0x40) | TMPF_FIXED_PITCH (0x01, "variable pitch").
    bytes[51] = 0x41u;
    bytes[52] = model.charset;  // tmCharSet
    return write_guest_bytes(thread, address, bytes.data(), bytes.size());
}

bool write_glyph_metrics(ThreadCtx& thread, std::uint32_t address,
                         const GlyphModel& glyph) {
    if (address == 0u || address > 0xFFFFFFFFu - (kGlyphMetricsSize - 1u)) {
        return false;
    }
    std::array<std::uint8_t, kGlyphMetricsSize> bytes{};
    put_u32(bytes.data() + 0, glyph.black_box_x);
    put_u32(bytes.data() + 4, glyph.black_box_y);
    put_u32(bytes.data() + 8, static_cast<std::uint32_t>(glyph.origin_x));
    put_u32(bytes.data() + 12, static_cast<std::uint32_t>(glyph.origin_y));
    bytes[16] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(glyph.advance) & 0xFFu);
    bytes[17] = static_cast<std::uint8_t>(
        static_cast<std::uint16_t>(glyph.advance) >> 8);
    return write_guest_bytes(thread, address, bytes.data(), bytes.size());
}

bool mat2_is_identity(ThreadCtx& thread, std::uint32_t address) {
    if (address == 0u) {
        return true;
    }
    const std::uint32_t expected[4] = {0x00010000u, 0u, 0u, 0x00010000u};
    for (std::uint32_t i = 0; i < 4; ++i) {
        std::uint32_t value = 0;
        if (!read_guest_u32(thread, address + i * 4u, &value)) {
            return false;
        }
        if (value != expected[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

// ===========================================================================
// GDI32 API implementations (all 23 static import slots)
// ===========================================================================

std::uint32_t DeleteObject(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    if (is_stock_handle(arg0)) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end()) {
        return 0u;
    }
    const GdiObject& object = it->second;
    if (!is_deletable_kind(object.kind)) {
        return 0u;
    }
    if (object.selected_refcount != 0u) {
        return 0u;
    }
    s.objects.erase(it);
    return 1u;
}

std::uint32_t AddFontMemResourceEx(ThreadCtx& thread, std::uint32_t arg0,
                                   std::uint32_t arg1, std::uint32_t arg2,
                                   std::uint32_t arg3) {
    (void)arg2;
    if (thread.process == nullptr) {
        return 0u;
    }
    if (!write_guest_u32(thread, arg3, 0u)) {
        return 0u;
    }
    if (arg0 == 0u || arg1 == 0u ||
        !guest_range_readable(thread, arg0, arg1)) {
        return 0u;
    }
    std::vector<std::uint8_t> bytes;
    if (!read_guest_bytes(thread, arg0, arg1, &bytes)) {
        return 0u;
    }
    // Register with the host FreeType engine as a missing-glyph fallback
    // (main face stays Amayui CN).  Invalid font bytes fail loudly with 0.
    std::string family;
    const std::uint32_t font_id =
        thread.process->fonts().addMemoryFont(bytes.data(), bytes.size(), &family);
    if (font_id == 0u) {
        return 0u;
    }
    GdiObject object;
    object.kind = GdiKind::FontMem;
    object.font_mem_bytes = arg1;
    object.font_mem_id = font_id;
    const std::uint32_t handle = create_object(std::move(object));
    if (handle == 0u) {
        thread.process->fonts().removeMemoryFont(font_id);
        return 0u;
    }
    if (!write_guest_u32(thread, arg3, 1u)) {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.objects.erase(handle);
        thread.process->fonts().removeMemoryFont(font_id);
        return 0u;
    }
    return handle;
}

std::uint32_t SelectObject(ThreadCtx& thread, std::uint32_t arg0,
                           std::uint32_t arg1) {
    if (thread.process == nullptr) {
        return 0u;
    }
    const int stock = stock_index(arg1);
    if (stock >= 0) {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto dc_it = s.objects.find(arg0);
        if (dc_it == s.objects.end() ||
            dc_it->second.kind != GdiKind::Dc) {
            return 0u;
        }
        DcState& dc = dc_it->second.dc;
        if (is_stock_font(stock)) {
            const std::uint32_t old = dc.font_handle;
            if (old != arg1) {
                decrement_selection(s, old);
                dc.font_handle = arg1;
                dc.font = FontDesc{};
            }
            return old;
        }
        std::uint32_t* slot = nullptr;
        if (stock <= 5) {
            slot = &dc.brush_handle;
        } else if (stock <= 8) {
            slot = &dc.pen_handle;
        } else if (stock == 15) {
            slot = &dc.palette_handle;
        } else if (stock == 18) {
            slot = &dc.brush_handle;
        } else if (stock == 19) {
            slot = &dc.pen_handle;
        }
        if (slot == nullptr) {
            return 0u;
        }
        const std::uint32_t old = *slot;
        decrement_selection(s, old);
        *slot = arg1;
        return old;
    }

    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto dc_it = s.objects.find(arg0);
    if (dc_it == s.objects.end() || dc_it->second.kind != GdiKind::Dc) {
        return 0u;
    }
    const auto object_it = s.objects.find(arg1);
    if (object_it == s.objects.end()) {
        return 0u;
    }
    GdiObject& object = object_it->second;
    if (!is_selectable_kind(object.kind)) {
        return 0u;
    }
    DcState& dc = dc_it->second.dc;
    std::uint32_t* slot = nullptr;
    switch (object.kind) {
        case GdiKind::Font:
            slot = &dc.font_handle;
            break;
        case GdiKind::Bitmap:
            slot = &dc.bitmap_handle;
            break;
        case GdiKind::Brush:
            slot = &dc.brush_handle;
            break;
        case GdiKind::Pen:
            slot = &dc.pen_handle;
            break;
        default:
            return 0u;
    }
    const std::uint32_t old = *slot;
    if (old == arg1) {
        if (object.kind == GdiKind::Font) {
            dc.font = object.font;
        }
        return old;
    }
    if (object.selected_refcount == 0xFFFFFFFFu) {
        return 0u;
    }
    decrement_selection(s, old);
    ++object.selected_refcount;
    *slot = arg1;
    if (object.kind == GdiKind::Font) {
        dc.font = object.font;
    }
    return old;
}

std::uint32_t GetTextExtentPoint32A(ThreadCtx& thread, std::uint32_t arg0,
                                    std::uint32_t arg1, std::uint32_t arg2,
                                    std::uint32_t arg3) {
    FontDesc desc;
    if (!copy_dc_font(thread, arg0, &desc)) {
        return 0u;
    }
    std::string text;
    if (!read_ansi_text(thread, arg1, static_cast<std::int32_t>(arg2),
                        &text)) {
        return 0u;
    }
    if (arg3 == 0u || arg3 > 0xFFFFFFFFu - 7u) {
        return 0u;
    }
    Extent extent;
    bool have_extent = false;
    if (FontEngine* fonts = font_engine_if_available(thread)) {
        std::vector<char32_t> codepoints;
        decode_engine_text(desc, text, &codepoints);
        std::int64_t pen = 0;
        bool ok = true;
        for (const char32_t cp : codepoints) {
            GlyphModel glyph;
            if (!real_glyph(*fonts, desc, cp, &glyph)) {
                ok = false;
                break;
            }
            pen += glyph.advance;
            if (pen > 0x7FFFFFFFLL) pen = 0x7FFFFFFFLL;
        }
        HostTextMetrics tm;
        if (ok &&
            fonts->metrics(font_pixel_size(desc), font_is_bold(desc), &tm)) {
            extent.width = static_cast<std::uint32_t>(pen);
            extent.height = static_cast<std::uint32_t>(
                std::max(0, tm.height));
            have_extent = true;
        }
    }
    if (!have_extent) {
        const FontModel model = metrics_cache().model(desc);
        extent = metrics_cache().extent(desc, model, text);
    }
    if (!write_guest_u32(thread, arg3, extent.width)) {
        return 0u;
    }
    if (!write_guest_u32(thread, arg3 + 4u, extent.height)) {
        return 0u;
    }
    return 1u;
}

std::uint32_t GetTextMetricsA(ThreadCtx& thread, std::uint32_t arg0,
                              std::uint32_t arg1) {
    FontDesc desc;
    if (!copy_dc_font(thread, arg0, &desc)) {
        return 0u;
    }
    FontModel model;
    bool have_model = false;
    if (FontEngine* fonts = font_engine_if_available(thread)) {
        have_model = real_text_metrics(*fonts, desc, &model);
    }
    if (!have_model) {
        model = metrics_cache().model(desc);
    }
    if (!write_text_metric(thread, arg1, model)) {
        return 0u;
    }
    return 1u;
}

std::uint32_t GetGlyphOutlineA(ThreadCtx& thread, std::uint32_t arg0,
                               std::uint32_t arg1, std::uint32_t arg2,
                               std::uint32_t arg3, std::uint32_t arg4,
                               std::uint32_t arg5, std::uint32_t arg6) {
    FontDesc desc;
    if (!copy_dc_font(thread, arg0, &desc)) {
        return kGdiError;
    }
    std::uint32_t format = arg2;
    if (arg3 == 0u || arg3 > 0xFFFFFFFFu - (kGlyphMetricsSize - 1u)) {
        return kGdiError;
    }
    if (!mat2_is_identity(thread, arg6)) {
        return kGdiError;
    }
    if ((format & kGgoUnhinted) != 0u) {
        format &= ~kGgoUnhinted;
    }
    if (format != kGgoMetrics && format != kGgoBitmap &&
        format != kGgoGray2 && format != kGgoGray4 &&
        format != kGgoGray8) {
        return kGdiError;
    }
    GlyphModel glyph;
    bool used_engine = false;
    if (FontEngine* fonts = font_engine_if_available(thread)) {
        const char32_t cp = engine_codepoint(desc, arg1);
        used_engine = real_glyph(*fonts, desc, cp, &glyph);
    }
    if (!used_engine) {
        glyph = metrics_cache().glyph(desc, arg1);
    }
    if (!write_glyph_metrics(thread, arg3, glyph)) {
        return kGdiError;
    }
    if (format == kGgoMetrics) {
        return 1u;
    }
    std::vector<std::uint8_t> packed;
    if (used_engine && !pack_real_glyph(glyph, format, &packed)) {
        return kGdiError;
    }
    std::uint32_t row_bytes = 0;
    std::uint32_t needed = 0;
    if (used_engine) {
        needed = static_cast<std::uint32_t>(packed.size());
    } else {
        if (format == kGgoBitmap) {
            row_bytes = ((glyph.black_box_x + 31u) / 32u) * 4u;
        } else if (format == kGgoGray4) {
            row_bytes = ((glyph.black_box_x + 1u) / 2u + 3u) / 4u * 4u;
        } else {
            row_bytes = (glyph.black_box_x + 3u) / 4u * 4u;
        }
        const std::uint64_t needed64 =
            static_cast<std::uint64_t>(row_bytes) * glyph.black_box_y;
        if (needed64 > 0xFFFFFFFFULL) {
            return kGdiError;
        }
        needed = static_cast<std::uint32_t>(needed64);
    }
    if (needed == 0u) {
        return 0u;
    }
    if (arg4 == 0u) {
        return needed;
    }
    if (arg4 < needed) {
        return kGdiError;
    }
    if (arg5 == 0u ||
        static_cast<std::uint64_t>(arg5) + needed >
            (std::uint64_t{1} << 32)) {
        return kGdiError;
    }
    auto& memory = thread.process->memory();
    if (used_engine) {
        for (std::uint32_t i = 0; i < needed; ++i) {
            if (!memory.wr8(arg5 + i, packed[i])) {
                return kGdiError;
            }
        }
    } else {
        const std::uint8_t fill =
            format == kGgoGray2 ? 0x04u : (format == kGgoGray4 ? 0x11u : 0xFFu);
        for (std::uint32_t i = 0; i < needed; ++i) {
            if (!memory.wr8(arg5 + i, fill)) {
                return kGdiError;
            }
        }
    }
    return needed;
}

std::uint32_t CreateFontIndirectA(ThreadCtx& thread, std::uint32_t arg0) {
    std::vector<std::uint8_t> bytes;
    if (!read_guest_bytes(thread, arg0, kLogFontSize, &bytes)) {
        return 0u;
    }
    FontDesc desc;
    desc.height = static_cast<std::int32_t>(get_u32(bytes.data() + 0));
    desc.width = static_cast<std::int32_t>(get_u32(bytes.data() + 4));
    desc.escapement = static_cast<std::int32_t>(get_u32(bytes.data() + 8));
    desc.orientation = static_cast<std::int32_t>(get_u32(bytes.data() + 12));
    desc.weight = static_cast<std::int32_t>(get_u32(bytes.data() + 16));
    desc.italic = bytes[20];
    desc.underline = bytes[21];
    desc.strike_out = bytes[22];
    desc.charset = bytes[23];
    desc.out_precision = bytes[24];
    desc.clip_precision = bytes[25];
    desc.quality = bytes[26];
    desc.pitch_and_family = bytes[27];
    std::size_t face_length = 0;
    while (face_length < kLogFaceNameLength &&
           bytes[kLogFaceNameOffset + face_length] != 0u) {
        ++face_length;
    }
    desc.face_name.assign(
        reinterpret_cast<const char*>(bytes.data() + kLogFaceNameOffset),
        face_length);
    GdiObject object;
    object.kind = GdiKind::Font;
    object.font = std::move(desc);
    return create_object(std::move(object));
}

std::uint32_t PtInRegion(ThreadCtx& thread, std::uint32_t arg0,
                         std::uint32_t arg1, std::uint32_t arg2) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end() || it->second.kind != GdiKind::Region) {
        return 0u;
    }
    return it->second.region.contains(
               static_cast<std::int32_t>(arg1),
               static_cast<std::int32_t>(arg2))
               ? 1u
               : 0u;
}

std::uint32_t RemoveFontMemResourceEx(ThreadCtx& thread,
                                      std::uint32_t arg0) {
    if (thread.process == nullptr) {
        return 0u;
    }
    std::uint32_t font_id = 0;
    {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.objects.find(arg0);
        if (it == s.objects.end() || it->second.kind != GdiKind::FontMem) {
            return 0u;
        }
        font_id = it->second.font_mem_id;
        s.objects.erase(it);
    }
    if (font_id != 0u) {
        thread.process->fonts().removeMemoryFont(font_id);
    }
    return 1u;
}

std::uint32_t DeleteDC(ThreadCtx& thread, std::uint32_t arg0) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return 0u;
    }
    const DcState& dc = it->second.dc;
    decrement_selection(s, dc.font_handle);
    decrement_selection(s, dc.bitmap_handle);
    decrement_selection(s, dc.pen_handle);
    decrement_selection(s, dc.brush_handle);
    decrement_selection(s, dc.palette_handle);
    s.objects.erase(it);
    return 1u;
}

constexpr std::uint32_t kTrueTypeFontType = 4u;

// Enumerated font family names in fixed order, pre-encoded as CP932 bytes
// matching apps/emulator-lift/src/win32-shim/gdi32_font.cpp:kEnumFamilyNames.
constexpr const char* kEnumFamilyNames[] = {
    "Amayui CN",
    "\x82\x6C\x82\x72\x20\x83\x53\x83\x56\x83\x62\x83\x4E",  // ＭＳ ゴシック
    "\x82\x6C\x82\x72\x20\x96\xBE\x92\xA9",                  // ＭＳ 明朝
    "AGE Extend",
    "\x49\x50\x41\x20\x50\x83\x53\x83\x56\x83\x62\x83\x4E",  // IPA Pゴシック
    "\x49\x50\x41\x20\x50\x96\xBE\x92\xA9",                  // IPA P明朝
    "MS PMincho",
    "MS Mincho",
    "MS UI Gothic",
    "MS PGothic MC",
    "MS PGothic",
    "MS Gothic",
    "Meiryo UI Bold",
    "Meiryo UI",
    "Meiryo Bold",
    "Meiryo",
};

using EnumFontFamExProcFn = std::uint32_t (*)(std::uint32_t, std::uint32_t,
                                              std::uint32_t, std::uint32_t);

std::uint32_t EnumFontFamiliesExA(ThreadCtx& thread, std::uint32_t arg0,
                                  std::uint32_t arg1, std::uint32_t arg2,
                                  std::uint32_t arg3, std::uint32_t arg4) {
    (void)arg4;
    if (thread.process == nullptr || arg2 == 0u) {
        return 0u;
    }
    FontDesc desc;
    if (!copy_dc_font(thread, arg0, &desc)) {
        return 0u;
    }
    const auto lookup = thread.process->guest_fn_lookup();
    if (lookup == nullptr) {
        return 0u;
    }
    constexpr auto kSignature =
        dynamic_dispatch::fn_traits<
            std::uint32_t(std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t)>::signature;
    std::uintptr_t cb_addr = 0;
    const char* module = nullptr;
    const char* name = nullptr;
    if (!lookup(arg2, kSignature, &cb_addr, &module, &name) || cb_addr == 0u) {
        return 0u;
    }
    const auto cb = reinterpret_cast<EnumFontFamExProcFn>(cb_addr);

    std::uint8_t charset = desc.charset;
    if (arg1 != 0u && arg1 <= 0xFFFFFFFFu - 23u) {
        if (const auto requested = thread.process->memory().rd8(arg1 + 23u);
            requested.has_value()) {
            charset = *requested;
        }
    }

    FontModel model;
    bool have_model = false;
    if (FontEngine* fonts = font_engine_if_available(thread)) {
        have_model = real_text_metrics(*fonts, desc, &model);
    }
    if (!have_model) {
        model = metrics_cache().model(desc);
    }

    constexpr std::uint32_t kEnumBufSize = kLogFontSize + kTextMetricSize;
    auto& heap = thread.process->heap();
    const std::uint32_t buf_ea = heap.allocate(kEnumBufSize, 16u);
    if (buf_ea == 0u) {
        return 0u;
    }
    struct HeapReleaseGuard {
        GuestHeap& heap;
        std::uint32_t ea;
        ~HeapReleaseGuard() {
            if (ea != 0u) {
                (void)heap.release(ea);
            }
        }
    } release_guard{heap, buf_ea};

    const std::uint32_t page_base = buf_ea & ~4095u;
    const std::uint64_t buf_end =
        static_cast<std::uint64_t>(buf_ea) + kEnumBufSize;
    const std::uint64_t page_end = (buf_end + 4095u) & ~std::uint64_t{4095u};
    if (page_end > (std::uint64_t{1} << 32) ||
        thread.process->memory().virtual_alloc(
            page_base, static_cast<std::uint32_t>(page_end - page_base),
            MemoryArena::AllocMode::Commit,
            MemoryProtection::ReadWrite) != page_base) {
        return 0u;
    }

    const std::uint32_t lf_ea = buf_ea;
    const std::uint32_t tm_ea = buf_ea + kLogFontSize;
    if (!write_text_metric(thread, tm_ea, model)) {
        return 0u;
    }

    std::uint32_t ret = 0u;
    for (const char* family : kEnumFamilyNames) {
        std::array<std::uint8_t, kLogFontSize> lf{};
        put_u32(lf.data() + 0, static_cast<std::uint32_t>(desc.height));
        put_u32(lf.data() + 4, static_cast<std::uint32_t>(desc.width));
        put_u32(lf.data() + 8, static_cast<std::uint32_t>(desc.escapement));
        put_u32(lf.data() + 12, static_cast<std::uint32_t>(desc.orientation));
        put_u32(lf.data() + 16, static_cast<std::uint32_t>(desc.weight));
        lf[20] = desc.italic;
        lf[21] = desc.underline;
        lf[22] = desc.strike_out;
        lf[23] = charset;
        lf[24] = desc.out_precision;
        lf[25] = desc.clip_precision;
        lf[26] = desc.quality;
        lf[27] = desc.pitch_and_family;
        const std::string_view face(family);
        const std::size_t copy_len =
            std::min<std::size_t>(face.size(), kLogFaceNameLength - 1u);
        for (std::size_t i = 0; i < copy_len; ++i) {
            lf[kLogFaceNameOffset + i] = static_cast<std::uint8_t>(face[i]);
        }
        if (!write_guest_bytes(thread, lf_ea, lf.data(), lf.size())) {
            return 0u;
        }
        ret = cb(lf_ea, tm_ea, kTrueTypeFontType, arg3);
        if (ret == 0u) {
            return 0u;
        }
    }
    return ret;
}

std::uint32_t CreateICA(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1, std::uint32_t arg2,
                        std::uint32_t arg3) {
    (void)arg2;
    (void)arg3;
    if (thread.process == nullptr) {
        return 0u;
    }
    std::string driver;
    std::string device;
    if (!read_guest_ansi(thread, arg0, &driver)) {
        driver.clear();
    }
    if (!read_guest_ansi(thread, arg1, &device)) {
        device.clear();
    }
    if (device.empty()) {
        device = "DISPLAY";
    }
    GdiObject object;
    object.kind = GdiKind::Dc;
    object.dc.font_handle = kStockObjectBase + kDefaultGuiFontIndex;
    object.dc.font = FontDesc{};
    object.dc.display = true;
    object.dc.device = std::move(device);
    (void)driver;
    return create_object(std::move(object));
}

// ---------------------------------------------------------------------------
// Internal helpers shared with DirectDraw GetDC / user32 UpdateWindow
// ---------------------------------------------------------------------------

std::uint32_t create_memory_dc(ThreadCtx& thread, const char* device) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiObject object;
    object.kind = GdiKind::Dc;
    object.dc.font_handle = kStockObjectBase + kDefaultGuiFontIndex;
    object.dc.font = FontDesc{};
    object.dc.display = false;
    object.dc.device = device != nullptr ? device : "DISPLAY";
    return create_object(std::move(object));
}

bool region_is_empty(ThreadCtx& thread, std::uint32_t hregion) {
    (void)thread;
    if (hregion == 0u) {
        return true;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(hregion);
    if (it == s.objects.end() || it->second.kind != GdiKind::Region) {
        return true;
    }
    return it->second.region.size() == 0u;
}

std::uint32_t GetRegionData(ThreadCtx& thread, std::uint32_t arg0,
                            std::uint32_t arg1, std::uint32_t arg2) {
    if (thread.process == nullptr) {
        return 0u;
    }
    std::vector<std::uint8_t> bytes;
    {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.objects.find(arg0);
        if (it == s.objects.end() || it->second.kind != GdiKind::Region) {
            return 0u;
        }
        it->second.region.write_region_data(&bytes);
    }
    if (bytes.size() > 0xFFFFFFFFULL) {
        return 0u;
    }
    const std::uint32_t needed = static_cast<std::uint32_t>(bytes.size());
    if (arg2 == 0u || arg1 < needed) {
        return needed;
    }
    if (!write_guest_bytes(thread, arg2, bytes.data(), bytes.size())) {
        return 0u;
    }
    return 1u;
}

std::uint32_t GetRgnBox(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1) {
    if (thread.process == nullptr) {
        return static_cast<std::uint32_t>(kRgnError);
    }
    RgnRect bounds;
    std::int32_t type = kRgnError;
    {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.objects.find(arg0);
        if (it == s.objects.end() || it->second.kind != GdiKind::Region) {
            return static_cast<std::uint32_t>(kRgnError);
        }
        bounds = it->second.region.bounds();
        type = it->second.region.type();
    }
    if (arg1 == 0u || arg1 > 0xFFFFFFFFu - 15u) {
        return static_cast<std::uint32_t>(kRgnError);
    }
    std::array<std::uint8_t, 16> bytes{};
    put_u32(bytes.data() + 0, static_cast<std::uint32_t>(bounds.left));
    put_u32(bytes.data() + 4, static_cast<std::uint32_t>(bounds.top));
    put_u32(bytes.data() + 8, static_cast<std::uint32_t>(bounds.right));
    put_u32(bytes.data() + 12, static_cast<std::uint32_t>(bounds.bottom));
    if (!write_guest_bytes(thread, arg1, bytes.data(), bytes.size())) {
        return static_cast<std::uint32_t>(kRgnError);
    }
    return static_cast<std::uint32_t>(type);
}

std::uint32_t CreateRectRgn(ThreadCtx& thread, std::uint32_t arg0,
                            std::uint32_t arg1, std::uint32_t arg2,
                            std::uint32_t arg3) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiObject object;
    object.kind = GdiKind::Region;
    object.region.setRect(static_cast<std::int32_t>(arg0),
                          static_cast<std::int32_t>(arg1),
                          static_cast<std::int32_t>(arg2),
                          static_cast<std::int32_t>(arg3));
    return create_object(std::move(object));
}

std::uint32_t GetStockObject(ThreadCtx& thread, std::uint32_t arg0) {
    (void)thread;
    const std::int32_t index = static_cast<std::int32_t>(arg0);
    if (index < 0 || index >= kStockObjectMax) {
        return 0u;
    }
    return kStockObjectBase + static_cast<std::uint32_t>(index);
}

std::uint32_t CreatePolygonRgn(ThreadCtx& thread, std::uint32_t arg0,
                               std::uint32_t arg1, std::uint32_t arg2) {
    if (thread.process == nullptr) {
        return 0u;
    }
    const std::int32_t count = static_cast<std::int32_t>(arg1);
    const std::int32_t mode = static_cast<std::int32_t>(arg2);
    if (mode != kPolygonAlternate && mode != kPolygonWinding) {
        return 0u;
    }
    if (mode == kPolygonWinding) {
        return 0u;  // WINDING fill is not modelled: refuse, do not fake.
    }
    if (count < 0) {
        return 0u;
    }
    const std::size_t point_count = static_cast<std::size_t>(count);
    if (point_count > kMaxPolygonPoints) {
        return 0u;
    }
    std::vector<RgnPoint> points;
    if (point_count > 0u) {
        if (arg0 == 0u ||
            static_cast<std::uint64_t>(arg0) + point_count * 8u >
                (std::uint64_t{1} << 32)) {
            return 0u;
        }
        points.resize(point_count);
        auto& memory = thread.process->memory();
        for (std::size_t i = 0; i < point_count; ++i) {
            const std::uint32_t at =
                arg0 + static_cast<std::uint32_t>(i * 8u);
            const auto x = memory.rd32(at);
            const auto y = memory.rd32(at + 4u);
            if (!x.has_value() || !y.has_value()) {
                return 0u;
            }
            points[i].x = static_cast<std::int32_t>(*x);
            points[i].y = static_cast<std::int32_t>(*y);
        }
    }
    GdiObject object;
    object.kind = GdiKind::Region;
    if (!object.region.setPolygon(point_count == 0u ? nullptr : points.data(),
                                  point_count, mode)) {
        return 0u;
    }
    return create_object(std::move(object));
}

std::uint32_t CombineRgn(ThreadCtx& thread, std::uint32_t arg0,
                         std::uint32_t arg1, std::uint32_t arg2,
                         std::uint32_t arg3) {
    if (thread.process == nullptr) {
        return static_cast<std::uint32_t>(kRgnError);
    }
    const std::int32_t mode = static_cast<std::int32_t>(arg3);
    RgnCombine op = RgnCombine::Copy;
    switch (mode) {
        case kRgnAnd:
            op = RgnCombine::And;
            break;
        case kRgnOr:
            op = RgnCombine::Or;
            break;
        case kRgnXor:
            op = RgnCombine::Xor;
            break;
        case kRgnDiff:
            op = RgnCombine::Diff;
            break;
        case kRgnCopy:
            op = RgnCombine::Copy;
            break;
        default:
            return static_cast<std::uint32_t>(kRgnError);
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto dst_it = s.objects.find(arg0);
    const auto src1_it = s.objects.find(arg1);
    if (dst_it == s.objects.end() || dst_it->second.kind != GdiKind::Region ||
        src1_it == s.objects.end() ||
        src1_it->second.kind != GdiKind::Region) {
        return static_cast<std::uint32_t>(kRgnError);
    }
    GdiRegion empty;
    const GdiRegion* src2 = &empty;
    if (op != RgnCombine::Copy) {
        const auto src2_it = s.objects.find(arg2);
        if (src2_it == s.objects.end() ||
            src2_it->second.kind != GdiKind::Region) {
            return static_cast<std::uint32_t>(kRgnError);
        }
        src2 = &src2_it->second.region;
    }
    GdiRegion result;
    result.combine(src1_it->second.region, *src2, op);
    dst_it->second.region = std::move(result);
    return static_cast<std::uint32_t>(dst_it->second.region.type());
}

std::uint32_t CreateEllipticRgnIndirect(ThreadCtx& thread,
                                        std::uint32_t arg0) {
    if (thread.process == nullptr) {
        return 0u;
    }
    if (arg0 == 0u || arg0 > 0xFFFFFFFFu - 15u) {
        return 0u;
    }
    std::uint32_t values[4] = {0u, 0u, 0u, 0u};
    for (std::uint32_t i = 0; i < 4; ++i) {
        if (!read_guest_u32(thread, arg0 + i * 4u, &values[i])) {
            return 0u;
        }
    }
    RgnRect box;
    box.left = static_cast<std::int32_t>(values[0]);
    box.top = static_cast<std::int32_t>(values[1]);
    box.right = static_cast<std::int32_t>(values[2]);
    box.bottom = static_cast<std::int32_t>(values[3]);
    GdiObject object;
    object.kind = GdiKind::Region;
    if (!object.region.setEllipse(box)) {
        return 0u;
    }
    return create_object(std::move(object));
}

std::uint32_t SetBkMode(ThreadCtx& thread, std::uint32_t arg0,
                        std::uint32_t arg1) {
    if (thread.process == nullptr) {
        return 0u;
    }
    const std::int32_t mode = static_cast<std::int32_t>(arg1);
    if (mode != kTransparent && mode != kOpaque) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return 0u;
    }
    const std::int32_t old = it->second.dc.bk_mode;
    it->second.dc.bk_mode = mode;
    return static_cast<std::uint32_t>(old);
}

std::uint32_t TextOutA(ThreadCtx& thread, std::uint32_t arg0,
                       std::uint32_t arg1, std::uint32_t arg2,
                       std::uint32_t arg3, std::uint32_t arg4) {
    if (thread.process == nullptr) {
        return 0u;
    }
    std::string text;
    if (!read_ansi_text(thread, arg3, static_cast<std::int32_t>(arg4),
                        &text)) {
        return 0u;
    }
    FontDesc desc;
    std::uint32_t text_color = 0x00FFFFFFu;
    std::uint32_t bk_color = 0u;
    std::int32_t bk_mode = kOpaque;
    GdiDcSurface surface;
    {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.objects.find(arg0);
        if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
            return 0u;
        }
        const DcState& dc = it->second.dc;
        desc = dc.font;
        text_color = dc.text_color;
        bk_color = dc.bk_color;
        bk_mode = dc.bk_mode;
        surface = dc.surface;
    }
    if (surface.bound() && surface.owner != thread.process) {
        std::fprintf(stderr,
                     "age-engine win32 shim: gdi32!TextOutA: hdc=0x%08X surface "
                     "binding belongs to a different process\n",
                     static_cast<unsigned>(arg0));
        std::fflush(stderr);
        std::abort();
    }
    std::uint32_t glyphs = 0u;
    std::uint32_t pixels = 0u;
    bool surface_missing = false;
    const GdiDcSurface* target = surface.bound() ? &surface : nullptr;
    if (!paint_text(thread, desc, text_color, bk_color, bk_mode, target,
                    static_cast<int>(arg1), static_cast<int>(arg2), text,
                    &glyphs, &pixels, &surface_missing)) {
        if (surface_missing) {
            // Lift gdiDrawText returns surface_missing when the bound surface
            // is no longer in SurfaceArena; shimTextOutA aborts loudly with
            // this diagnostic instead of writing freed/reused pixels.
            std::fprintf(stderr,
                         "age-engine win32 shim: gdi32!TextOutA: DC 0x%08X is "
                         "bound to surface 0x%08X which no longer exists in "
                         "the surface arena (surface_missing; P1 GetDC/"
                         "ReleaseDC wiring problem)\n",
                         static_cast<unsigned>(arg0),
                         static_cast<unsigned>(surface.desc.token));
            std::fflush(stderr);
            std::abort();
        }
        std::fprintf(stderr,
                     "age-engine win32 shim: gdi32!TextOutA: rasterizing into "
                     "the DC target failed (unsupported format or unwritable "
                     "pixels; no host font backend also returns 0)\n");
        std::fflush(stderr);
        return 0u;
    }
    {
        GdiStore& s = store();
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.objects.find(arg0);
        if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
            return 0u;
        }
        ++it->second.dc.text_calls;
        it->second.dc.glyphs_drawn += glyphs;
        it->second.dc.pixels_written += pixels;
    }
    return 1u;
}

std::uint32_t GetCurrentObject(ThreadCtx& thread, std::uint32_t arg0,
                               std::uint32_t arg1) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return 0u;
    }
    const DcState& dc = it->second.dc;
    switch (arg1) {
        case kObjFont:
            return dc.font_handle != 0u
                       ? dc.font_handle
                       : kStockObjectBase + kDefaultGuiFontIndex;
        case kObjBitmap:
            return dc.bitmap_handle;
        case kObjPen:
            return dc.pen_handle;
        case kObjBrush:
            return dc.brush_handle;
        case kObjPal:
            return dc.palette_handle;
        default:
            return 0u;
    }
}

std::uint32_t SetTextColor(ThreadCtx& thread, std::uint32_t arg0,
                           std::uint32_t arg1) {
    if (thread.process == nullptr) {
        return 0u;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(arg0);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return 0u;
    }
    const std::uint32_t old = it->second.dc.text_color;
    it->second.dc.text_color = arg1;
    return old;
}

// ---------------------------------------------------------------------------
// DC surface binding shared with DirectDraw GetDC / ReleaseDC
// ---------------------------------------------------------------------------

bool bind_dc_surface(ThreadCtx& thread, std::uint32_t hdc,
                     const GdiDcSurfaceDesc& desc) {
    if (thread.process == nullptr) {
        return false;
    }
    if (!surface_format_supported(desc)) {
        std::fprintf(stderr,
                     "age-engine win32 shim: gdi32!bind_dc_surface: "
                     "unsupported format (bpp=%u masks=%08X/%08X/%08X/%08X "
                     "pitch=%u %dx%d) for hdc=0x%08X\n",
                     static_cast<unsigned>(desc.bpp),
                     static_cast<unsigned>(desc.rmask),
                     static_cast<unsigned>(desc.gmask),
                     static_cast<unsigned>(desc.bmask),
                     static_cast<unsigned>(desc.amask),
                     static_cast<unsigned>(desc.pitch),
                     static_cast<int>(desc.width),
                     static_cast<int>(desc.height),
                     static_cast<unsigned>(hdc));
        std::fflush(stderr);
        return false;
    }
    const std::uint64_t total =
        static_cast<std::uint64_t>(desc.pitch) *
        static_cast<std::uint64_t>(desc.height);
    if (!thread.process->memory().range_writable(
            desc.pixels_ea, static_cast<std::size_t>(total))) {
        std::fprintf(stderr,
                     "age-engine win32 shim: gdi32!bind_dc_surface: pixels "
                     "0x%08X (+%llu bytes) are not writable in guest memory\n",
                     static_cast<unsigned>(desc.pixels_ea),
                     static_cast<unsigned long long>(total));
        std::fflush(stderr);
        return false;
    }
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(hdc);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return false;
    }
    it->second.dc.surface.owner = thread.process;
    it->second.dc.surface.desc = desc;
    return true;
}

bool unbind_dc_surface(ThreadCtx& thread, std::uint32_t hdc) {
    (void)thread;
    GdiStore& s = store();
    std::lock_guard<std::mutex> lock(s.mutex);
    const auto it = s.objects.find(hdc);
    if (it == s.objects.end() || it->second.kind != GdiKind::Dc) {
        return false;
    }
    it->second.dc.surface.owner = nullptr;
    it->second.dc.surface.desc = GdiDcSurfaceDesc{};
    return true;
}

}  // namespace age::runtime::win32::gdi32
