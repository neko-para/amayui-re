// emulator-lift · GDI `lfWidth` 的横向缩放（纯函数；不读字体）
//
// 判据（红了意味着什么）：
//   ① `lf_width == 0` ⇒ **原样返回**（= GDI 的自然宽度；默认路径逐字节不变）；
//   ② `natural_num <= 0` / `natural_den <= 0`（没有 OS/2 平均宽）⇒ 原样返回（⛔ 除 0、⛔ 猜分母）；
//   ③ **真机实测表**（Amayui CN @ lfHeight=-30，`measure_gdi2.exe`；自然平均宽 = 19200/1000 = **19.2**）：
//        lfWidth   0  -19  -20  -18  -21  -22  -25  -30  -10
//        单字      30   30   31   28   33   34   39   47   16
//      ⇒ 缩放比 = |lfWidth| / 19.2，结果**四舍五入**。⛔ 不是 `floor(base*w/round(19.2))`：
//        那会给 -20 ⇒ 32、-10 ⇒ 15（真机 31 / 16）。分母必须是**未取整**的平均宽（19.2），不是 19。
//   ④ 字形缩放：`advance` / `black_box_x` / `origin_x` **同一比例**（origin 可负 ⇒ .5 远离 0），
//      `black_box_y` / `origin_y` 不动，`coverage` 按新宽**行主序重建**；比例 1 时逐字节不变。
//   ⑤ 至少 1 px 推进（GDI 的推进不为 0）；正负 `lfWidth` 同值；INT_MIN / 大 base 不溢出。
#include <climits>
#include <cstdint>
#include <vector>

#include "check.h"
#include "runtime/font.h"

namespace {

// 真机口径：Amayui CN regular @30px 的 OS/2 平均宽 = 640×30/1000 = 19.2（精确有理数）。
constexpr int kNaturalNum = 640 * 30;  // 19200
constexpr int kNaturalDen = 1000;

void caseIdentity() {
    lift_test::g_current_case = "font-width-scale/zero-is-identity";
    // 默认路径：lfWidth == 0 ⇒ 任何 base / natural 都原样返回（含 0 / 负 base）。
    for (const int base : {0, 1, 7, 30, 47, 1234}) {
        LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(base, kNaturalNum, kNaturalDen, 0), base);
        LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(base, kNaturalNum, kNaturalDen, 0), base);
    }
    // 没有自然平均宽 ⇒ 原样返回（⛔ 除以 0 / ⛔ 用 1 当分母）。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(30, 0, 1000, -20), 30);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(30, 19200, 0, -20), 30);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, 0, 1000, -20), 30);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, -3, 1000, -20), 30);
}

void caseProbeTable() {
    lift_test::g_current_case = "font-width-scale/probe-table";
    // 真机表（自然平均宽 19.2，四舍五入）。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, 0), 30);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -19), 30);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -20), 31);  // ★ 目标点
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -18), 28);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -21), 33);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -22), 34);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -25), 39);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -30), 47);
    // ★ 取整是**四舍五入**：19.2 分母下 -10 ⇒ 15.625 ⇒ 16（floor 会给 15，与真机差 1）。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -10), 16);
    // GDI 的 lfWidth 只用**宽度量**：正负同值。
    for (const int width : {1, 10, 19, 20, 25, 30}) {
        LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, width),
                          lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -width));
    }
}

void caseRoundingAndClamp() {
    lift_test::g_current_case = "font-width-scale/rounding-and-clamp";
    // 四舍五入（不是 floor）：31×20/19.2 = 32.29 ⇒ 32；37×20/19.2 = 38.54 ⇒ 39。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(31, kNaturalNum, kNaturalDen, -20), 32);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(37, kNaturalNum, kNaturalDen, -20), 39);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(30, kNaturalNum, kNaturalDen, -15), 23);  // 23.4375
    // origin.x 可负：.5 远离 0（-2.5 ⇒ -3、+2.5 ⇒ +3）。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(-2, kNaturalNum, kNaturalDen, -24), -3);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(2, kNaturalNum, kNaturalDen, -24), 3);
    // 至少 1 px 推进；`fontWidthScaleValue` 不做这个夹取（0 就是 0）。
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleValue(0, kNaturalNum, kNaturalDen, -20), 0);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(0, kNaturalNum, kNaturalDen, -20), 1);
    LIFT_CHECK_EQ_I64(lift::fontWidthScaleAdvance(1, 1000, 1000, -1), 1);
    // 极端 lfWidth（INT_MIN）不溢出/不 UB：结果为正、单调不降。
    const int huge = lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, INT_MIN);
    LIFT_CHECK(huge > 0);
    LIFT_CHECK(huge >= lift::fontWidthScaleAdvance(30, kNaturalNum, kNaturalDen, -30));
    // 大 base 用 long long 中间量。
    LIFT_CHECK(lift::fontWidthScaleValue(1000000, kNaturalNum, kNaturalDen, -30) > 0);
}

// 一只有确定性的合成字形（10×3，origin 负、advance 12）。
lift::GlyphMask makeMask() {
    lift::GlyphMask m;
    m.black_box_x = 10;
    m.black_box_y = 3;
    m.origin_x = -2;
    m.origin_y = 12;
    m.advance = 12;
    m.coverage.resize(static_cast<std::size_t>(m.black_box_x) * static_cast<std::size_t>(m.black_box_y));
    for (int y = 0; y < m.black_box_y; ++y) {
        for (int x = 0; x < m.black_box_x; ++x) {
            m.coverage[static_cast<std::size_t>(y) * m.black_box_x + x] =
                static_cast<std::uint8_t>(10 + y * 10 + x);
        }
    }
    return m;
}

bool sameMask(const lift::GlyphMask& a, const lift::GlyphMask& b) {
    return a.black_box_x == b.black_box_x && a.black_box_y == b.black_box_y &&
           a.origin_x == b.origin_x && a.origin_y == b.origin_y && a.advance == b.advance &&
           a.coverage == b.coverage;
}

void caseGlyphScaling() {
    lift_test::g_current_case = "font-width-scale/glyph-scaling";
    const lift::GlyphMask in = makeMask();

    // ① lfWidth == 0 ⇒ 逐字节不变（默认路径）。
    {
        lift::GlyphMask out;
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, 0, &out);
        LIFT_CHECK(sameMask(in, out));
    }
    // ② 比例 = 1（num=19/den=1、w=-19）⇒ 逐字节不变。
    {
        lift::GlyphMask out;
        lift::fontWidthScaleGlyph(in, 19, 1, -19, &out);
        LIFT_CHECK(sameMask(in, out));
    }
    // ③ 比例 = 24/19.2 = 1.25：宽 10 ⇒ 13（12.5 四舍五入）、advance 12 ⇒ 15、
    //    origin.x -2 ⇒ -3（-2.5 远离 0）。纵向不动。
    {
        lift::GlyphMask out;
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, -24, &out);
        LIFT_CHECK_EQ_I64(out.black_box_x, 13);
        LIFT_CHECK_EQ_I64(out.black_box_y, in.black_box_y);
        LIFT_CHECK_EQ_I64(out.origin_x, -3);
        LIFT_CHECK_EQ_I64(out.origin_y, in.origin_y);
        LIFT_CHECK_EQ_I64(out.advance, 15);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(out.coverage.size()),
                          static_cast<std::int64_t>(out.black_box_x) * out.black_box_y);
        // 中心采样：首列取源列 0、末列取源列 9（缩宽时也按中心落点）。
        LIFT_CHECK_EQ_I64(out.coverage[0], in.coverage[0]);
        LIFT_CHECK_EQ_I64(out.coverage[12], in.coverage[9]);
    }
    // ④ 缩窄：比例 = 15/19.2 = 0.78125；宽 10 ⇒ 8、advance 12 ⇒ 9、origin -2 ⇒ -2（-1.5625）。
    {
        lift::GlyphMask out;
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, -15, &out);
        LIFT_CHECK_EQ_I64(out.black_box_x, 8);
        LIFT_CHECK_EQ_I64(out.advance, 9);
        LIFT_CHECK_EQ_I64(out.origin_x, -2);
        LIFT_CHECK_EQ_I64(static_cast<std::int64_t>(out.coverage.size()), 8 * 3);
    }
    // ⑤ 极小宽：有墨迹的黑框不缩成 0（至少 1 px），advance 至少 1。
    {
        lift::GlyphMask out;
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, -1, &out);
        LIFT_CHECK_EQ_I64(out.black_box_x, 1);
        LIFT_CHECK(out.advance >= 1);
    }
    // ⑥ 比例 = 1 的缩窄路径逐字节不变（判据 ④ 的反向对照）：同一个 in 两次结果相同（确定性）。
    {
        lift::GlyphMask a;
        lift::GlyphMask b;
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, -20, &a);
        lift::fontWidthScaleGlyph(in, kNaturalNum, kNaturalDen, -20, &b);
        LIFT_CHECK(sameMask(a, b));
    }
}

}  // namespace

int main() {
    caseIdentity();
    caseProbeTable();
    caseRoundingAndClamp();
    caseGlyphScaling();
    return lift_test::finish("font-width-scale");
}
