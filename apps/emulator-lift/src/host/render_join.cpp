// emulator-lift · `joinRenderFrame` —— Present 期 join 的**唯一**实现（纯函数）
//
// ★ 判据 / 算法见 `host/render_join.h` 与 `.tmp/render-elements/design.md` §4.1.5。
//   ⛔ 这里不读 guest、不做世界→屏幕变换：facts 的 `screen` 已经是后缓冲像素。
#include "host/render_join.h"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>

namespace lift {
namespace {

int floorDiv(int a, int b) {
    if (b <= 0) return 0;
    int q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}

int scaled(int v, int from, int to) {
    if (from <= 0 || to <= 0 || from == to) return v;
    return static_cast<int>((static_cast<long long>(v) * to) / from);
}

void scaleScreen(ui::UiRenderRect* r, const ui::UiRenderGeometry& g) {
    if (g.source_w <= 0 || g.ref_w <= 0 || g.source_w == g.ref_w) {
        if (g.source_h <= 0 || g.ref_h <= 0 || g.source_h == g.ref_h) return;
    }
    const int x0 = scaled(r->x, g.source_w, g.ref_w);
    const int y0 = scaled(r->y, g.source_h, g.ref_h);
    const int x1 = scaled(r->x + r->w, g.source_w, g.ref_w);
    const int y1 = scaled(r->y + r->h, g.source_h, g.ref_h);
    r->x = x0;
    r->y = y0;
    r->w = x1 - x0;
    r->h = y1 - y0;
}

// 一个分组里的 fact + 去重后的出现次数（同 serial/src/screen 的连续提交 = 多趟 DRAWOBJ）。
struct GroupFact {
    ui::UiRenderFact fact;
    std::uint32_t occurrences = 1;
    std::size_t index = 0;  // 原始 facts 下标（回填 element_key 用）
};

bool sameFact(const ui::UiRenderFact& a, const ui::UiRenderFact& b) {
    return a.texture_serial == b.texture_serial && a.src_x == b.src_x && a.src_y == b.src_y &&
           a.src_w == b.src_w && a.src_h == b.src_h && a.screen.x == b.screen.x &&
           a.screen.y == b.screen.y && a.screen.w == b.screen.w && a.screen.h == b.screen.h;
}

// 分块覆盖数：一个 draw 在 AGF 图集里跨了几块（§4.1.4）。`count` 只作**上界**，
// 最终仍由屏幕相邻校验决定；`sw/sh` 未知（0）⇒ 1。
std::uint32_t coveredParts(const ui::UiRenderElement& el, const ui::UiRenderFact& first,
                           std::uint32_t page_w, std::uint32_t page_h) {
    if (el.src.w <= 0 || el.src.h <= 0 || page_w == 0 || page_h == 0) return 1;
    const long long left = first.src_x;
    const long long right = left + el.src.w;
    const long long top = first.src_y;
    const long long bottom = top + el.src.h;
    const long long cols =
        static_cast<long long>(floorDiv(static_cast<int>(right - 1), static_cast<int>(page_w))) -
        floorDiv(static_cast<int>(left), static_cast<int>(page_w)) + 1;
    const long long rows =
        static_cast<long long>(floorDiv(static_cast<int>(bottom - 1), static_cast<int>(page_h))) -
        floorDiv(static_cast<int>(top), static_cast<int>(page_h)) + 1;
    if (cols <= 0 || rows <= 0) return 1;
    const long long count = cols * rows;
    if (count > 64) return 64;  // 防御上界（正常 AGF 远小于它）
    return static_cast<std::uint32_t>(count);
}

bool adjacent(const ui::UiRenderFact& a, const ui::UiRenderFact& b) {
    // 同一行（y/h 一致）且水平相邻；或同一列（x/w 一致）且垂直相邻。D3DX 的 -0.5 顶点
    // 偏置让相邻分块**重叠 1 px** ⇒ 容差 1。
    const bool sameRow = a.screen.y == b.screen.y && a.screen.h == b.screen.h;
    const bool sameCol = a.screen.x == b.screen.x && a.screen.w == b.screen.w;
    const bool hAdj = std::abs((a.screen.x + a.screen.w) - b.screen.x) <= 1 ||
                      std::abs((b.screen.x + b.screen.w) - a.screen.x) <= 1;
    const bool vAdj = std::abs((a.screen.y + a.screen.h) - b.screen.y) <= 1 ||
                      std::abs((b.screen.y + b.screen.h) - a.screen.y) <= 1;
    return (sameRow && hAdj) || (sameCol && vAdj);
}

void mergeChunk(ui::UiRenderElement* el, const std::vector<GroupFact>& chunk, std::uint64_t frame) {
    if (chunk.empty()) return;
    ui::UiRenderPresent p;
    p.present = true;
    p.draw_order = chunk.front().fact.draw_order;
    p.occurrences = 0;
    p.screen = chunk.front().fact.screen;
    p.src_x = chunk.front().fact.src_x;
    p.src_y = chunk.front().fact.src_y;
    p.src_w = chunk.front().fact.src_w;
    p.src_h = chunk.front().fact.src_h;
    bool first = true;
    for (const GroupFact& gf : chunk) {
        const ui::UiRenderFact& f = gf.fact;
        p.occurrences += gf.occurrences;
        p.visible = p.visible || f.visible;
        if (first) {
            p.screen = f.screen;
            p.src_x = f.src_x;
            p.src_y = f.src_y;
            p.src_w = f.src_w;
            p.src_h = f.src_h;
        } else {
            const int x0 = std::min(p.screen.x, f.screen.x);
            const int y0 = std::min(p.screen.y, f.screen.y);
            const int x1 = std::max(p.screen.x + p.screen.w, f.screen.x + f.screen.w);
            const int y1 = std::max(p.screen.y + p.screen.h, f.screen.y + f.screen.h);
            p.screen = ui::UiRenderRect{x0, y0, x1 - x0, y1 - y0};
            // ★ `src` **不**做并集：分块 fact 的 `src` 是**各自纹理内**的局部矩形（分割纹理
            //   在 DrawSprite 里已减去该块原点）—— 并集会得到一个从 0 开始的假矩形。
            //   设计 §4.1.6 的"最终 fact 的 src 左上 = base + 偏移"说的正是**第一条** fact 的左上。
            //   所以 `present.src` / `srcDelta` 一律取 chunk 的第一条（= 提交序最左/最上那一块）。
        }
        first = false;
        ui::UiRenderPart part;
        part.screen = f.screen;
        part.src_x = f.src_x;
        part.src_y = f.src_y;
        part.src_w = f.src_w;
        part.src_h = f.src_h;
        p.parts.push_back(part);
    }
    p.src_delta_x = p.src_x - el->src.x;
    p.src_delta_y = p.src_y - el->src.y;
    el->present = std::move(p);
    el->seen_frame = frame;
}

}  // namespace

void joinRenderFrame(const RenderTextureSnapshot& textures, const ui::UiRenderGeometry& geometry,
                     std::uint64_t frame, std::vector<ui::UiRenderElement>* elements,
                     const std::vector<ui::UiRenderFact>& facts,
                     std::vector<ui::UiRenderFact>* out_facts, RenderJoinResult* result) {
    RenderJoinResult stats;
    if (out_facts != nullptr) out_facts->assign(facts.begin(), facts.end());
    if (elements != nullptr) {
        for (ui::UiRenderElement& el : *elements) {
            el.present = ui::UiRenderPresent{};
            el.join = ui::UiRenderJoin::None;
        }
    }
    if (elements == nullptr) {
        stats.unmatched = static_cast<std::uint32_t>(facts.size());
        if (result != nullptr) *result = stats;
        return;
    }

    // serial → binding（binding 的 serials 是**当前代**的；旧代的 serial 不在表里 ⇒ unmatched）。
    std::unordered_map<std::uint32_t, std::uint32_t> serial_to_binding;  // serial -> bindings 下标
    for (std::size_t i = 0; i < textures.bindings.size(); ++i) {
        for (const std::uint32_t serial : textures.bindings[i].serials) {
            if (serial != 0) serial_to_binding[serial] = static_cast<std::uint32_t>(i);
        }
    }

    // 把 facts 做屏幕坐标换算 + 按纹理分组（保持提交序）。
    std::vector<GroupFact> scaled;
    scaled.reserve(facts.size());
    for (const ui::UiRenderFact& f : facts) {
        GroupFact gf;
        gf.fact = f;
        gf.index = scaled.size();
        scaleScreen(&gf.fact.screen, geometry);
        scaled.push_back(std::move(gf));
    }

    std::vector<std::vector<GroupFact>> groups;  // 按纹理分组的去重后 facts
    std::vector<std::uint32_t> group_binding;    // 每组的 binding 下标
    std::unordered_map<std::uint32_t, std::uint32_t> binding_to_group;  // binding 下标 -> group
    std::vector<std::uint32_t> unbound;          // 没有 binding 的 fact 下标（进 scaled）
    for (std::size_t i = 0; i < scaled.size(); ++i) {
        const auto it = serial_to_binding.find(scaled[i].fact.texture_serial);
        if (it == serial_to_binding.end()) {
            unbound.push_back(static_cast<std::uint32_t>(i));
            continue;
        }
        if (out_facts != nullptr) {
            (*out_facts)[i].has_texture_id = true;
            (*out_facts)[i].texture_id = textures.bindings[it->second].id;
        }
        auto git = binding_to_group.find(it->second);
        std::uint32_t gi = 0;
        if (git == binding_to_group.end()) {
            gi = static_cast<std::uint32_t>(groups.size());
            binding_to_group[it->second] = gi;
            groups.emplace_back();
            group_binding.push_back(it->second);
        } else {
            gi = git->second;
        }
        // 连续重复 fact 去重：同一 serial/src/screen ⇒ occurrences+1。
        if (!groups[gi].empty() && sameFact(groups[gi].back().fact, scaled[i].fact)) {
            groups[gi].back().occurrences += 1;
        } else {
            groups[gi].push_back(std::move(scaled[i]));
        }
    }

    // 预算每个 binding 的元素（按 key 升序）。stale（代不符）不参与配对。
    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
        const RenderTextureBinding& binding = textures.bindings[group_binding[gi]];
        std::vector<std::size_t> els;
        for (std::size_t ei = 0; ei < elements->size(); ++ei) {
            ui::UiRenderElement& el = (*elements)[ei];
            if (el.kind != ui::UiRenderKind::Sprite || !el.has_texture) continue;
            if (el.texture_id != binding.id) continue;
            if (el.texture_gen != binding.generation) {
                el.join = ui::UiRenderJoin::Stale;
                continue;
            }
            els.push_back(ei);
        }
        std::sort(els.begin(), els.end(), [&](std::size_t a, std::size_t b) {
            return (*elements)[a].key < (*elements)[b].key;
        });

        const std::vector<GroupFact>& gf = groups[gi];
        if (els.empty()) {
            stats.unmatched += static_cast<std::uint32_t>(gf.size());
            continue;
        }
        if (els.size() == 1) {
            // B1：单一元素 ⇒ 本纹理的全部 facts 归它（不再按分块覆盖切）。
            mergeChunk(&(*elements)[els[0]], gf, frame);
            (*elements)[els[0]].join = ui::UiRenderJoin::Exact;
            if (out_facts != nullptr) {
                for (std::size_t i = 0; i < facts.size(); ++i) {
                    if ((*out_facts)[i].texture_serial == 0 || !(*out_facts)[i].has_texture_id) continue;
                    if ((*out_facts)[i].texture_id != binding.id) continue;
                    (*out_facts)[i].has_element = true;
                    (*out_facts)[i].element_key = (*elements)[els[0]].key;
                }
            }
            continue;
        }

        // B2 + 分块覆盖：按 key 序逐个取 nextFact，chunk 大小 = coveredParts。
        std::size_t pos = 0;
        for (const std::size_t ei : els) {
            if (pos >= gf.size()) break;
            ui::UiRenderElement& el = (*elements)[ei];
            std::uint32_t count = coveredParts(el, gf[pos].fact, binding.page_w, binding.page_h);
            if (count > gf.size() - pos) count = static_cast<std::uint32_t>(gf.size() - pos);
            if (count == 0) count = 1;
            bool ok = true;
            for (std::uint32_t k = 1; ok && k < count; ++k) {
                if (!adjacent(gf[pos + k - 1].fact, gf[pos + k].fact)) ok = false;
            }
            if (!ok) {
                count = 1;
                el.join = ui::UiRenderJoin::Ambiguous;
            } else {
                el.join = ui::UiRenderJoin::Ordered;
            }
            std::vector<GroupFact> chunk(gf.begin() + static_cast<std::ptrdiff_t>(pos),
                                         gf.begin() + static_cast<std::ptrdiff_t>(pos + count));
            mergeChunk(&el, chunk, frame);
            if (out_facts != nullptr) {
                for (std::uint32_t k = 0; k < count; ++k) {
                    const std::size_t fi = gf[pos + k].index;
                    if (fi < out_facts->size()) {
                        (*out_facts)[fi].has_element = true;
                        (*out_facts)[fi].element_key = el.key;
                    }
                }
            }
            pos += count;
        }
        stats.unmatched += static_cast<std::uint32_t>(gf.size() - pos);
    }

    stats.unmatched += static_cast<std::uint32_t>(unbound.size());
    if (result != nullptr) *result = stats;
}

}  // namespace lift
