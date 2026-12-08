// emulator-lift · **渲染元素**的语言无关数据模型 + 宿主取数口（Phase 1）
//
// ★ 为什么在 `src/host/`：同一份 POD 有**两个**消费者 —— `ui/script.h` 的脚本读数面（ui 依赖
//   host）与 `host/render_join.{h,cpp}` 的纯 join（host 内部）。放在 `ui/script.h` 会让 host
//   反向依赖 ui（库依赖方向是 `win32-obj → ui → host → core`）。
//   命名空间仍是 `lift::ui`：这是**脚本接口面**的值类型，位置只表示"无依赖的公共头"。
//
// ★ 所有"没有值"用 `has_*` / optional 语义表达，⛔ 不编 0：
//   · `UiRenderPresent::present == false` ⇒ 其余字段（screen/src/srcDelta/parts）无意义；
//   · `UiRenderTextureSource::present == false` ⇒ `kind/id` 无意义（0x1f8 空白创建没有来源）；
//   · `UiRenderFact::has_texture_id` = join 是否回填了运行期槽。
//
// ★ 这些 POD 是**只读输出**（脚本 → 宿主 → JS）；⛔ 没有 guest 句柄 / COM 指针 / SDL 类型。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lift::ui {

// ---- 枚举（闭集合；新增 = 加一个值 + 一个 fact/emit 分支）----
enum class UiRenderKind : std::uint8_t { Sprite = 0, Mesh = 1, Text = 2, Fill = 3, Movie = 4, Unknown = 5 };
enum class UiRenderTable : std::uint8_t { DrawItem = 0, Mesh = 1, Text = 2, Host = 3 };
enum class UiRenderJoin : std::uint8_t { None = 0, Exact = 1, Ordered = 2, Ambiguous = 3, Stale = 4 };

/**
 * 一条 sprite fact 的「真的可见」判据（**唯一一份**；宿主 `observeSprite` 与 pure 夹具共用）：
 * · 屏幕矩形面积 > 0（`x1 > x0 && y1 > y0`）——零尺寸 quad 不画；
 * · 调制色 **alpha != 0**（D3DCOLOR `0xAARRGGBB`；alpha=0 的提交在 D3D 里不可见）；
 * · 与后缓冲相交（右/下开区间）。
 *
 * ★ 为什么不能只看相交：SAVE21 封锁后引擎仍提交同一条 sprite、alpha=0（quad 正常），
 *   旧判据给 `visible=true` ⇒ HUD 跟着一条看不见的旋涡画（2026-12-07 实测）。
 */
constexpr bool uiRenderFactVisible(int x0, int y0, int x1, int y1, std::uint32_t color, int target_w,
                                  int target_h) {
    if (x1 <= x0 || y1 <= y0) return false;
    if (((color >> 24) & 0xFFu) == 0) return false;
    return x1 > 0 && y1 > 0 && x0 < target_w && y0 < target_h;
}

inline const char* uiRenderKindName(UiRenderKind kind) {
    switch (kind) {
        case UiRenderKind::Sprite:
            return "sprite";
        case UiRenderKind::Mesh:
            return "mesh";
        case UiRenderKind::Text:
            return "text";
        case UiRenderKind::Fill:
            return "fill";
        case UiRenderKind::Movie:
            return "movie";
        case UiRenderKind::Unknown:
            return "unknown";
    }
    return "unknown";
}

inline const char* uiRenderTableName(UiRenderTable table) {
    switch (table) {
        case UiRenderTable::DrawItem:
            return "draw-item";
        case UiRenderTable::Mesh:
            return "mesh";
        case UiRenderTable::Text:
            return "text";
        case UiRenderTable::Host:
            return "host";
    }
    return "draw-item";
}

inline const char* uiRenderJoinName(UiRenderJoin join) {
    switch (join) {
        case UiRenderJoin::None:
            return "none";
        case UiRenderJoin::Exact:
            return "exact";
        case UiRenderJoin::Ordered:
            return "ordered";
        case UiRenderJoin::Ambiguous:
            return "ambiguous";
        case UiRenderJoin::Stale:
            return "stale";
    }
    return "none";
}

struct UiRenderRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct UiRenderGeometry {
    int source_w = 0;  // guest 后缓冲宽（0 = 未知 ⇒ 不做换算）
    int source_h = 0;
    int ref_w = 1280;  // UI 参考系（`ctx.draw` 的坐标空间）
    int ref_h = 720;
};

// 纹理来源（0x1f9 的 file id / 0x249 的 ALF entry id；0x1f8 没有来源）
struct UiRenderTextureSource {
    bool present = false;
    std::uint8_t kind = 0;  // 0 = unknown, 1 = ALF entry id, 2 = 统一文件 id
    std::uint32_t id = 0;
};

// 一个分块（普通纹理 1 条；分割纹理 1..N 条）
struct UiRenderPart {
    UiRenderRect screen{};                            // 该分块的最终屏幕矩形
    int src_x = 0, src_y = 0, src_w = 0, src_h = 0;   // 该分块的最终源矩形（含动画偏移）
};

// 本 Present 的最终 draw 结果（join 成功才有）
struct UiRenderPresent {
    bool present = false;       // 本 Present 真的画了
    UiRenderRect screen{};      // 合并后的最终屏幕矩形（UI 参考系）
    int src_x = 0, src_y = 0, src_w = 0, src_h = 0;  // 合并后的最终源矩形
    int src_delta_x = 0, src_delta_y = 0;            // 合并 src 左上 − 元素 base src 左上
    bool visible = false;       // 真的提交 且 与后缓冲/裁剪相交
    std::uint32_t draw_order = 0;  // 本 Present 内的提交序（0 = 先）
    std::uint32_t occurrences = 1; // 同一元素本帧被画了几次
    std::vector<UiRenderPart> parts;  // 分块明细（普通纹理 = 1 条）
};

// 脚本期元素（影子表的一行）
struct UiRenderElement {
    // ---- 稳定身份 ----
    std::int64_t key = 0;      // 绘制键（有符号；0x1fb 的第 1 操作数 / 0x23b 的起始键）
    UiRenderTable table = UiRenderTable::DrawItem;
    std::uint64_t epoch = 0;   // 场景 epoch（0x1f6 / 0x23d 时 +1）
    // ---- 来源 ----
    UiRenderKind kind = UiRenderKind::Unknown;
    std::uint32_t opcode = 0;      // 0x1fb / 0x23b / 0x320 / 0x82 ...
    std::uint32_t script_id = 0;   // 统一文件 id（frame +0x3C）
    std::string script;            // 本次派发的脚本名（InstrHit::script）
    std::uint32_t pos = 0;         // 本次派发的 pos（最后写入者）
    // ---- 语义元数据（宿主能通用拿到的）----
    bool has_texture = false;
    std::uint32_t texture_id = 0;    // 运行期纹理槽（0x1fb 的第 2 操作数）
    std::uint32_t texture_gen = 0;   // 该槽被重绑的代号（join 只在同代内做）
    UiRenderTextureSource source{};  // 该槽绑定的 ALF/文件 id
    UiRenderRect src{};              // 脚本给的 base 源矩形（0x1fb 的第 3..6 操作数）
    int dst_x = 0, dst_y = 0;        // 脚本给的 base 位置（0x1fb 的第 7/8 操作数；诊断）
    int width = 0, height = 0;       // 期望绘制尺寸（0 = 未知）
    bool has_color = false;          // 最终颜色由 fact 给；这里是可选的脚本侧读数
    std::uint32_t color = 0;
    std::string tag;                 // 可选：host/adapter 给的语义标签（通用层留空）
    // ---- join 结果 ----
    UiRenderPresent present{};
    std::uint64_t seen_frame = 0;    // 最后一次 join 上的 Present frame
    UiRenderJoin join = UiRenderJoin::None;
};

// 宿主观察到的最终 draw 事实（game.draws 的数组元素）
struct UiRenderFact {
    UiRenderKind kind = UiRenderKind::Sprite;
    std::uint32_t texture_serial = 0;  // 纹理身份（0 = 无纹理）
    bool has_texture_id = false;
    std::uint32_t texture_id = 0;      // serial → 槽（join 时回填）
    bool has_element = false;
    std::int64_t element_key = 0;      // join 结果（没有 = 未关联）
    UiRenderRect screen{};
    int src_x = 0, src_y = 0, src_w = 0, src_h = 0;
    bool visible = false;
    std::uint32_t draw_order = 0;
    std::uint32_t color = 0;
    std::uint32_t texture_width = 0, texture_height = 0;
};

// 内容事件（不是屏幕元素；Phase 2：0x204/0x205/0x20b/0x20c/0x20d/0x20e）
enum class UiRenderContentKind : std::uint8_t {
    TextureText = 0, TextureFill = 1, Clear = 2, FrameStep = 3, SetTarget = 4,
    TextureBind = 5, TextureRelease = 6
};
struct UiRenderContent {
    UiRenderContentKind kind = UiRenderContentKind::TextureText;
    bool has_texture = false;
    std::uint32_t texture_id = 0;
    UiRenderTextureSource source{};
    UiRenderRect rect{};
    bool has_color = false;
    std::uint32_t color = 0;
    bool has_text = false;
    std::string text;
    std::uint64_t frame = 0;
    std::uint32_t script_id = 0, pos = 0;
    std::string script;
};

struct UiRenderSnapshot {
    bool ok = false;
    std::uint64_t frame = 0;         // == rctx.game.frame（同一 Present）
    std::uint64_t generation = 0;    // 每个 Present +1
    std::uint64_t draw_serial = 0;   // 本 Present 有新 facts 才 +1
    bool stale = false;              // 本 Present 没有新 facts（暂停 / 重绘 / 只有 DDraw present）
    bool paused = false;             // 宿主能给出时（当前没有源；留给控制层）
    std::uint64_t epoch = 0;         // 场景 epoch（0x1f6 / 0x23d 时变）
    std::string script;              // 采集时的 top 帧（与 game.script 同一来路）
    UiRenderGeometry geometry{};
    std::vector<UiRenderElement> elements;   // 已 join（没有 fact 的元素也在，present.present=false）
    std::vector<UiRenderFact> facts;         // 原始事实（game.draws 用；join 后回填 element_key）
    std::vector<UiRenderContent> content;    // 可选（query.include_content）
    std::uint32_t unmatched = 0;             // 没有元素的 facts 数
};

// ---- 查询（JS 面过滤在 C++ 做，减少每帧 JS 对象数）----
struct UiRenderQuery {
    std::uint32_t kind_mask = 0xFFFFFFFFu;  // bit = UiRenderKind
    std::string script;
    bool has_pos = false;
    std::uint32_t pos = 0;
    bool has_key = false;
    std::int64_t key = 0;
    std::string tag;
    std::uint8_t visible = 2;   // 0 = false, 1 = true, 2 = any
    std::uint8_t presented = 2; // 本 Present 有 fact
    bool include_facts = false;
    bool include_content = false;
    bool include_unmatched = false;
    std::uint32_t limit = 0;    // 0 = 不限
};

// ---- 宿主取数口（非 owning；生命周期 = 本帧 render 期间）----
class UiRenderSource {
public:
    virtual ~UiRenderSource() = default;
    // 每个 Present 一次（在 presentUi 之前）：冻结 facts → join → publish。
    // `geom.source_w/h` = 这一拍 guest 后缓冲的尺寸（0 = 未知 ⇒ 不换算）。
    virtual void beginFrame(std::uint64_t frame, const UiRenderGeometry& geom, const std::string& top_script) {
        (void)frame;
        (void)geom;
        (void)top_script;
    }
    // 按查询构造快照；false + *err ⇒ 没有源（脚本侧 undefined）。
    virtual bool build(const UiRenderQuery& q, UiRenderSnapshot* out, std::string* err) = 0;
};

}  // namespace lift::ui
