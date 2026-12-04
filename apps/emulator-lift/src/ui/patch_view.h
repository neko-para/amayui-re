// emulator-lift · **`ctx.patch` 的语言无关值类型**（ADV 日文反查索引的查询结果）
//
// 合同：`docs/03-emulator/plugin-runtime.md`（`ctx.patch` 的宿主面）；索引真源 =
//       `tools/adv-overlay-index.md`（生成物 `dist/adv-overlay/**`）。
//
// ★ 本头是 **POD / 纯值**：
//   · ⛔ 不 include `nlohmann/json.hpp`（JSON 解析只在 `plugin/plugin_patch_index.cpp` 的 PIMPL 里）；
//   · ⛔ 不 include 任何 JS 引擎头（QJS 面只在 `ui/script_quickjs.cpp`）；
//   · 只带 `std::string` / `std::vector` / `std::pair` —— 谁 include 它都不多花编译时间。
//
// ★ `page` 的边界（⛔ 不要据此算"第几页"）：索引的 `pages[].id` 是 **group 序**（= `pages` 下标），
//   没有文本指令的空页不建 group（全量 118 页）⇒ **物理页号不在 schema 里**。当前索引里
//   `pages[id].id == id`，所以 `page` 与 `group_id` 同值；它只为 d.ts 的 `{groupId,page}` 形状存在。
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace lift {

/** `ctx.patch.lookup(script,pos)` 的命中：group id + group 序（见上）。 */
struct PatchLookup {
    std::uint32_t group_id = 0;
    std::uint32_t page = 0;
};

/** 一页里的一个日文片段（索引 `pages[].tokens[]`；顺序 = 基线页内行序）。 */
struct PatchToken {
    enum class Kind { Text, Ruby, Line };
    Kind kind = Kind::Text;
    /** `kind == Text`：`show-text` 的字面量。 */
    std::string text;
    /** `kind == Ruby`：`display-furigana` 的主词。 */
    std::string word;
    /** `kind == Ruby`：`display-furigana` 的よみ。 */
    std::string reading;
};

/**
 * 字体对象的一个颜色设置（索引 `font.mainColor` / `subColor`）。
 *
 * ★ **只存 raw / global 引用**：`0x76` / `0x77` 的操作数可能是字面量，也可能是 `(global-int X)`。
 *   构建期不折算最终 RGB（字节序口径见 `tools/adv-overlay-index.mjs` 的 `describe()` 的
 *   「颜色字节序」：脚本侧 = `0xRRGGBB`；字体对象里按 COLORREF 的 BGR 序存放）。
 */
struct PatchColor {
    enum class Kind { Literal, Global };
    Kind kind = Kind::Literal;
    /** `kind == Literal`：操作数原值（0..0xFFFFFF，脚本侧 0xRRGGBB）。 */
    std::uint32_t value = 0;
    /** `kind == Global`：guest global 的 id（运行期用 `ctx.read.global.get("int", global_int)` 读）。 */
    std::uint32_t global_int = 0;
};

/**
 * 索引的字体元数据（script 级 / 每页各一份）。
 *
 * 缺省 = 引擎建立字体对象时的值：A 支字号 24、B 支字号 8、主色白、副色黑
 * （spec `60-ops-forward` / `60-ops-render`）。
 */
struct PatchFont {
    std::uint32_t font_size = 24;
    std::uint32_t ruby_size = 8;
    PatchColor main_color;  // 缺省 literal 0xFFFFFF
    PatchColor sub_color;   // 缺省 literal 0x000000

    PatchFont() {
        main_color.kind = PatchColor::Kind::Literal;
        main_color.value = 0xFFFFFFu;
        sub_color.kind = PatchColor::Kind::Literal;
        sub_color.value = 0u;
    }
};

/** `ctx.patch.group(script,id)` 的一页（索引 schema v3）。 */
struct PatchGroup {
    std::uint32_t id = 0;
    /** **兼容 / deprecated**：`tokens` 里 `kind=text` 的序列（只有 show-text 字面量，丢振り仮名主词）。 */
    std::vector<std::string> japanese;
    /** **兼容 / deprecated**：`tokens` 里 `kind=ruby` 的序列（`[主词, よみ]`）。 */
    std::vector<std::pair<std::string, std::string>> furigana;
    /**
     * ★ **按基线页内行序**的日文片段（schema v2 主字段；v3 加 `Line`）。
     * `text` = `show-text` 字面量；`ruby` = `display-furigana` 的 `word`（主词）/ `reading`（よみ）；
     * `line` = `end-text-line`（行封口，没有字符；插件按它分行，⛔ 不再按宽度重排）。
     * 只收字面量（无字面量的 `show-text … (global-string …)` 不进）。
     */
    std::vector<PatchToken> tokens;
    /** 该页的字体元数据（页内第一个文本指令那一刻；见索引 `describe` 的 invariant 8）。 */
    PatchFont font;
    std::vector<std::uint32_t> sites;
};

/**
 * ADV 文本层的一层几何（索引 manifest 的 `advLayout.layers[]`）。
 *
 * 来源（构建期从视图解析，⛔ 不是插件里硬编码的脚本表）：
 *   · `x/y/w/h` ← `SYSTEM4.BIN` 的 `0x70`（层矩形；坐标 / 尺寸是 1280×720 参考系）；
 *   · `origin_x/origin_y` ← `0x79`（层内文本原点）；
 *   · `align_mode/align_base` ← `0x303`（绘制期逐行对齐；模式 1 = 居中，基准是层内坐标）；
 *   · `text_right/text_bottom` ← `0x1c1` 的**宽 / 高拷贝**（文本区；层内坐标、未缩放）。
 *     ★ 这两格**不是**层矩形的一部分：折行的右界就是 `text_right`，不是 `w`。
 *     该层没被 `0x1c1` 写过 ⇒ `has_* = false`（消费方退回 `w` / `h`，⛔ 不猜）。
 */
struct PatchAdvLayer {
    std::uint32_t layer = 0;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t w = 0;
    std::int32_t h = 0;
    std::int32_t origin_x = 0;
    std::int32_t origin_y = 0;
    std::int32_t align_mode = 0;
    std::int32_t align_base = 0;
    /** `0x1c1` 的宽拷贝（文本区右界；层内、未缩放）。`has_text_right = false` = 这一层没写过。 */
    bool has_text_right = false;
    std::int32_t text_right = 0;
    /** `0x1c1` 的高拷贝（文本区高）。`has_text_bottom = false` = 这一层没写过。 */
    bool has_text_bottom = false;
    std::int32_t text_bottom = 0;
};

/**
 * ADV 默认层规则（索引 manifest 的 `advLayout.layerRule`）。
 *
 * `CALLBACK_LOAD.BIN` 的 `i080` 两支：条件 = `eq (local) (global-int G) V` ⇒
 * `global[G] == V` 时用 `when_true` 层，否则 `when_false` 层。插件在 Run 侧读
 * `ctx.read.global.get("int", G)` 即可选层（⛔ 不需要按脚本名硬编码）。
 */
struct PatchAdvLayout {
    bool valid = false;
    bool has_rule = false;
    std::int32_t global_int = 0;
    std::int32_t equals = 0;
    std::uint32_t when_true = 0;
    std::uint32_t when_false = 0;
    std::vector<PatchAdvLayer> layers;
};

}  // namespace lift
