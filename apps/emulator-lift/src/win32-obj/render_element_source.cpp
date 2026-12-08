// emulator-lift · `RenderElementSource` —— 影子表 / 纹理索引 / Present join（实现）
//
// ★ 采集点：`d3dx9::compositeBatch` 的 GPU 入队之后（`spriteDrawAddObserver`）—— 四角 `quad` 是
//   **最终后缓冲像素**（相机 / 场景变换已在 `ID3DXSprite::SetTransform` 的矩阵里），源矩形**已含**
//   动画帧偏移。⛔ 这里不做任何变换。
// ★ 元素 / 纹理的来源全部是**脚本 opcode + 操作数**（`InstrHook` 的 opcode 入口）与**宿主自己的
//   纹理创建**（`textureCreateAddObserver`）。⛔ 不读 Engine 单例、记录表、纹理槽表或任何
//   分割纹理的布局。
#include "win32-obj/render_element_source.h"

#include <algorithm>
#include <cmath>

#include "host/instr_hook.h"
#include "win32-obj/d3d9.h"
#include "win32-obj/d3dx9_sprite.h"

namespace lift {
namespace {

// Phase 1 的 opcode 表（「新增放置型 opcode」= 往这里加一行；⛔ 不在别处开特判）。
struct OpcodeEntry {
    std::uint32_t opcode;
    std::uint32_t operands;  // 需要 capture 的操作数个数（0 = 无操作数）
};
constexpr OpcodeEntry kRenderOpcodes[] = {
    {0x1f6u, 0u},  // 清场景对象表（无操作数）
    {0x1f7u, 2u},  // {绘制键, 个数} → 删 [key, key+max(count,1))
    {0x1f8u, 4u},  // {纹理 id, 宽, 高, 种类} → bind(id, source=无)
    {0x1f9u, 3u},  // {文件号, 纹理 id, 颜色键} → bind(id, source=file)
    {0x1fau, 1u},  // {纹理 id} → release(id)
    {0x1fbu, 8u},  // {key, tex, srcL, srcT, srcW, srcH, x, y} → upsert
    {0x249u, 3u},  // {ALF entry id, 纹理槽, 颜色键} → bind(slot, source=alf)
    {0x23bu, 7u},  // {startKey, cg, value, x, y, digits, flags} → 删 [start, start+digits)
    {0x23du, 0u},  // 退出清理（无操作数）→ release 槽 42..999
};

bool hasOps(std::uint32_t ok, std::uint32_t count) {
    const std::uint32_t need = count >= 32u ? 0xFFFFFFFFu : ((1u << count) - 1u);
    return (ok & need) == need;
}

std::int64_t keyOf(std::uint32_t raw) { return static_cast<std::int64_t>(static_cast<std::int32_t>(raw)); }

std::uint32_t operandsFor(std::uint32_t opcode) {
    for (const OpcodeEntry& entry : kRenderOpcodes) {
        if (entry.opcode == opcode) return entry.operands;
    }
    return 0;
}

}  // namespace

RenderElementSource::~RenderElementSource() { uninstall(); }

void RenderElementSource::install() {
    if (installed_) return;
    // ① sprite 事实（最终提交给后缓冲的那一拍）。
    d3dx9::spriteDrawAddObserver(this, &RenderElementSource::onSprite);
    // ② 纹理创建（绑定 opcode 的 handler 里同步发生）。
    d3d9::textureCreateAddObserver(this, &RenderElementSource::onTexture);
    // ③ 脚本 opcode 入口（影子表）+ 通用操作数求值 + 创建窗口关闭。
    owner_ = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this));
    InstrHookSink sink;
    sink.user = this;
    sink.on_hits = &RenderElementSource::onHits;
    sink.on_released = nullptr;
    sink.on_dispatch = &RenderElementSource::onDispatch;
    sink.wants_dispatch = true;
    instrHookAddSink(sink);
    for (const OpcodeEntry& entry : kRenderOpcodes) {
        InstrHookWhere where;
        where.form = InstrHookForm::Opcode;
        where.opcode = entry.opcode;
        const char* err = nullptr;
        const std::uint32_t handle = instrHookAddEx(owner_, where, InstrHookKind::Sub, &err);
        if (handle == 0) continue;
        if (entry.operands != 0) instrHookSetOperandCapture(handle, entry.operands);
        hooks_.push_back(HookEntry{handle, entry.opcode});
    }
    installed_ = true;
}

void RenderElementSource::uninstall() {
    if (!installed_) return;
    d3dx9::spriteDrawRemoveObserver(this);
    d3d9::textureCreateRemoveObserver(this);
    instrHookReleaseOwner(owner_);
    instrHookRemoveSink(this);
    hooks_.clear();
    installed_ = false;
    pending_active_ = false;
    pending_facts_.clear();
    published_ = ui::UiRenderSnapshot{};
}

void RenderElementSource::onSprite(void* user, const d3dx9::SpriteDrawObs& obs) {
    if (user == nullptr) return;
    static_cast<RenderElementSource*>(user)->observeSprite(obs);
}

void RenderElementSource::onTexture(void* user, const d3d9::TextureCreateObs& obs) {
    if (user == nullptr) return;
    static_cast<RenderElementSource*>(user)->observeTexture(obs);
}

void RenderElementSource::onHits(void* user, const InstrHit* hits, std::size_t count) {
    if (user == nullptr || hits == nullptr) return;
    auto* self = static_cast<RenderElementSource*>(user);
    for (std::size_t i = 0; i < count; ++i) self->handleHit(hits[i]);
}

void RenderElementSource::onDispatch(void* user) {
    if (user == nullptr) return;
    // 上一条脚本指令的 handler 已返回：绑定创建窗口到此结束。
    static_cast<RenderElementSource*>(user)->closeTextureWindow();
}

void RenderElementSource::handleHit(const InstrHit& hit) {
    std::uint32_t opcode = 0;
    for (const HookEntry& hook : hooks_) {
        if (hook.handle == hit.handle) {
            opcode = hook.opcode;
            break;
        }
    }
    if (opcode == 0) return;
    InstrHookStatus st;
    if (!instrHookStats(hit.handle, &st)) return;
    const std::string script = hit.script != nullptr ? std::string(hit.script) : std::string();
    (void)applyOpcode(opcode, st.last_ops, st.last_ops_ok, hit.script_id, script.c_str(), hit.pos);
}

void RenderElementSource::observeTexture(const d3d9::TextureCreateObs& obs) {
    ++observed_textures_;
    TexturePart part;
    part.serial = obs.serial;
    part.width = obs.width;
    part.height = obs.height;
    part.usage = obs.usage;
    part.state_ea = obs.state_ea;
    part.device_ea = obs.device_ea;
    noteTextureCreated(part);
}

void RenderElementSource::observeSprite(const d3dx9::SpriteDrawObs& obs) {
    // 四角 bbox（D3DX 的 2D 仿射四角是轴对齐的；即使不是，这里也是保守 bbox）。
    double minx = obs.quad[0];
    double maxx = obs.quad[0];
    double miny = obs.quad[1];
    double maxy = obs.quad[1];
    for (int k = 2; k < 8; k += 2) {
        minx = std::min(minx, obs.quad[k]);
        maxx = std::max(maxx, obs.quad[k]);
        miny = std::min(miny, obs.quad[k + 1]);
        maxy = std::max(maxy, obs.quad[k + 1]);
    }
    // 后缓冲像素（与 `compositeBatch` 的 `ix0..` 同一取整口径：floor / ceil）。
    const int x0 = static_cast<int>(std::floor(minx));
    const int y0 = static_cast<int>(std::floor(miny));
    const int x1 = static_cast<int>(std::ceil(maxx));
    const int y1 = static_cast<int>(std::ceil(maxy));
    ui::UiRenderFact fact;
    fact.kind = ui::UiRenderKind::Sprite;
    fact.texture_serial = obs.texture_serial;
    fact.screen = ui::UiRenderRect{x0, y0, x1 - x0, y1 - y0};
    // 可见 = 真的提交了（观察点已保证）**且** quad 面积 > 0、alpha != 0、与后缓冲相交。
    // ★ 判据只有一份：`ui::uiRenderFactVisible`（pure 夹具 `render/join/visible` 直接测它）。
    fact.visible = ui::uiRenderFactVisible(x0, y0, x1, y1, obs.color, obs.target_width, obs.target_height);
    fact.src_x = obs.src_left;
    fact.src_y = obs.src_top;
    fact.src_w = obs.src_right - obs.src_left;
    fact.src_h = obs.src_bottom - obs.src_top;
    fact.draw_order = static_cast<std::uint32_t>(pending_facts_.size());
    fact.color = obs.color;
    fact.texture_width = obs.texture_width;
    fact.texture_height = obs.texture_height;
    if (obs.target_width > 0) last_source_w_ = obs.target_width;
    if (obs.target_height > 0) last_source_h_ = obs.target_height;
    noteSpriteFact(fact);
}

void RenderElementSource::noteSpriteFact(const ui::UiRenderFact& fact) {
    // 防御：叠层被关掉后 `beginFrame` 不再被调，pending 会无限增长。
    if (pending_facts_.size() >= 65536u) pending_facts_.clear();
    pending_facts_.push_back(fact);
    ++observed_sprites_;
}

bool RenderElementSource::applyOpcode(std::uint32_t opcode, const std::vector<std::uint32_t>& ops,
                                      std::uint32_t ops_ok, std::uint32_t script_id,
                                      const char* script, std::uint32_t pos) {
    const bool has_script = script != nullptr;
    const std::string script_name = has_script ? std::string(script) : std::string();
    auto op = [&ops](std::size_t i) { return i < ops.size() ? ops[i] : 0u; };
    switch (opcode) {
        case 0x1fbu: {
            if (!hasOps(ops_ok, 8)) return false;
            const std::int64_t key = keyOf(op(0));
            ui::UiRenderElement el;
            el.key = key;
            el.table = ui::UiRenderTable::DrawItem;
            el.epoch = epoch_;
            el.kind = ui::UiRenderKind::Sprite;
            el.opcode = opcode;
            el.script_id = script_id;
            el.script = script_name;
            el.pos = pos;
            el.has_texture = true;
            el.texture_id = op(1);
            const auto it = textures_.find(el.texture_id);
            if (it != textures_.end()) {
                el.texture_gen = it->second.generation;
                el.source = it->second.source;
            }
            el.src = ui::UiRenderRect{static_cast<int>(op(2)), static_cast<int>(op(3)),
                                      static_cast<int>(op(4)), static_cast<int>(op(5))};
            el.dst_x = static_cast<int>(static_cast<std::int32_t>(op(6)));
            el.dst_y = static_cast<int>(static_cast<std::int32_t>(op(7)));
            el.width = el.src.w;
            el.height = el.src.h;
            const auto prev = elements_.find(key);
            if (prev != elements_.end()) el.seen_frame = prev->second.seen_frame;
            elements_[key] = std::move(el);
            return true;
        }
        case 0x1f7u: {
            if (!hasOps(ops_ok, 2)) return false;
            const std::int64_t key = keyOf(op(0));
            const std::int64_t count = keyOf(op(1));
            if (count <= 1) {
                elements_.erase(key);
            } else {
                const std::int64_t hi = key + count;
                for (auto it = elements_.begin(); it != elements_.end();) {
                    if (it->first >= key && it->first < hi) {
                        it = elements_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            return true;
        }
        case 0x1f6u:
            clearElements();
            return true;
        case 0x23bu: {
            // Phase 1 只做**区间删除**（保证旧元素不残留）；数字项的展开是 Phase 2。
            if (!hasOps(ops_ok, 6)) return false;  // 需要位 0（起始键）与位 5（位数）
            const std::int64_t start = keyOf(op(0));
            const std::int64_t digits = keyOf(op(5));
            if (digits > 0) {
                const std::int64_t hi = start + digits;
                for (auto it = elements_.begin(); it != elements_.end();) {
                    if (it->first >= start && it->first < hi) {
                        it = elements_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            return true;
        }
        case 0x1f8u: {
            if (!hasOps(ops_ok, 4)) return false;
            bindTexture(op(0), /*has_source=*/false, 0, 0);
            return true;
        }
        case 0x1f9u: {
            if (!hasOps(ops_ok, 3)) return false;
            // 操作数 1 = 文件号、2 = 纹理 id（spec CORE-OPS-TEXTURE-SET）。
            bindTexture(op(1), /*has_source=*/true, 2, op(0));
            return true;
        }
        case 0x249u: {
            if (!hasOps(ops_ok, 3)) return false;
            // 操作数 1 = ALF entry id、2 = 纹理槽（design §4.1.1）。
            bindTexture(op(1), /*has_source=*/true, 1, op(0));
            return true;
        }
        case 0x1fau: {
            if (!hasOps(ops_ok, 1)) return false;
            releaseTexture(op(0));
            return true;
        }
        case 0x23du:
            releaseAllScriptBoundTextures();
            // 场景代号的另一个变化点（design §5.1）：插件据此清自己的缓存 / 隐藏。
            ++epoch_;
            return true;
        default:
            return false;
    }
}

void RenderElementSource::clearElements() {
    elements_.clear();
    ++epoch_;
}

void RenderElementSource::bindTexture(std::uint32_t id, bool has_source, std::uint8_t source_kind,
                                      std::uint32_t source_id) {
    dropSerialOwner(id);
    TextureBinding& binding = textures_[id];
    binding.id = id;
    ++binding.generation;
    if (binding.generation == 0) binding.generation = 1;
    binding.active = true;
    binding.parts.clear();
    binding.source = ui::UiRenderTextureSource{};
    binding.source.present = has_source;
    binding.source.kind = source_kind;
    binding.source.id = source_id;
    // 打开创建窗口：本指令 handler 里同步创建的纹理归属这一代（下一条脚本指令派发前关窗）。
    pending_active_ = true;
    pending_id_ = id;
    pending_gen_ = binding.generation;
}

void RenderElementSource::noteTextureCreated(const TexturePart& part) {
    // RT 不是"脚本纹理"（0x1f8/0x1f9/0x249 建的是采样源）⇒ 不归属当前绑定窗口。
    if ((part.usage & d3d9::kUsageRenderTarget) != 0) return;
    if (!pending_active_ || part.serial == 0) return;
    TextureBinding& binding = textures_[pending_id_];
    binding.id = pending_id_;
    binding.generation = pending_gen_;
    binding.parts.push_back(part);
    serial_owner_[part.serial] = {pending_id_, pending_gen_};
}

void RenderElementSource::closeTextureWindow() { pending_active_ = false; }

void RenderElementSource::dropSerialOwner(std::uint32_t id) {
    for (auto it = serial_owner_.begin(); it != serial_owner_.end();) {
        if (it->second.first == id) {
            it = serial_owner_.erase(it);
        } else {
            ++it;
        }
    }
}

void RenderElementSource::releaseTexture(std::uint32_t id) {
    textures_.erase(id);
    dropSerialOwner(id);
    if (pending_active_ && pending_id_ == id) pending_active_ = false;
}

void RenderElementSource::releaseAllScriptBoundTextures() {
    // 0x23d：槽 42..999（0..41 不动；spec「退出清理」/ design §4.1.1）。
    std::vector<std::uint32_t> gone;
    for (const auto& item : textures_) {
        if (item.first >= 42u) gone.push_back(item.first);
    }
    for (const std::uint32_t id : gone) {
        textures_.erase(id);
        dropSerialOwner(id);
    }
    if (pending_active_ && pending_id_ >= 42u) pending_active_ = false;
}

const RenderElementSource::TextureBinding* RenderElementSource::textureBinding(
    std::uint32_t id) const {
    const auto it = textures_.find(id);
    return it == textures_.end() ? nullptr : &it->second;
}

const ui::UiRenderElement* RenderElementSource::element(std::int64_t key) const {
    const auto it = elements_.find(key);
    return it == elements_.end() ? nullptr : &it->second;
}

std::vector<ui::UiRenderElement> RenderElementSource::elements() const {
    std::vector<ui::UiRenderElement> out;
    out.reserve(elements_.size());
    for (const auto& item : elements_) out.push_back(item.second);
    std::sort(out.begin(), out.end(), [](const ui::UiRenderElement& a, const ui::UiRenderElement& b) {
        return a.key < b.key;
    });
    return out;
}

RenderTextureSnapshot RenderElementSource::textureSnapshot() const {
    RenderTextureSnapshot snapshot;
    snapshot.bindings.reserve(textures_.size());
    for (const auto& item : textures_) {
        const TextureBinding& binding = item.second;
        if (!binding.active) continue;
        RenderTextureBinding out;
        out.id = binding.id;
        out.generation = binding.generation;
        out.source = binding.source;
        for (const TexturePart& part : binding.parts) {
            out.page_w = std::max(out.page_w, part.width);
            out.page_h = std::max(out.page_h, part.height);
            if (part.serial != 0) out.serials.push_back(part.serial);
        }
        snapshot.bindings.push_back(std::move(out));
    }
    return snapshot;
}

void RenderElementSource::beginFrame(std::uint64_t frame, const ui::UiRenderGeometry& geom,
                                     const std::string& top_script) {
    if (!installed_) return;
    published_.ok = true;
    published_.frame = frame;
    published_.generation = ++generation_;
    published_.script = top_script;
    published_.epoch = epoch_;
    ui::UiRenderGeometry geometry = geom;
    if (geometry.source_w <= 0) geometry.source_w = last_source_w_;
    if (geometry.source_h <= 0) geometry.source_h = last_source_h_;
    published_.geometry = geometry;

    if (pending_facts_.empty()) {
        // 暂停 / 重绘 / 只有 DDraw present：本 Present 没有新 facts ⇒ `stale`；
        // 元素保留**上一次** join 的 present（design §3.1 不变量 4）。
        published_.stale = true;
        std::vector<ui::UiRenderElement> els = elements();
        std::unordered_map<std::int64_t, std::pair<ui::UiRenderPresent, std::pair<std::uint64_t, ui::UiRenderJoin>>> prev;
        prev.reserve(published_.elements.size());
        for (const ui::UiRenderElement& el : published_.elements) {
            prev[el.key] = {el.present, {el.seen_frame, el.join}};
        }
        for (ui::UiRenderElement& el : els) {
            const auto it = prev.find(el.key);
            if (it == prev.end()) continue;
            el.present = it->second.first;
            el.seen_frame = it->second.second.first;
            el.join = it->second.second.second;
        }
        published_.elements = std::move(els);
        published_.facts.clear();
        published_.content.clear();
        published_.unmatched = 0;
        return;
    }

    published_.stale = false;
    ++draw_serial_;
    published_.draw_serial = draw_serial_;
    std::vector<ui::UiRenderElement> els = elements();
    std::vector<ui::UiRenderFact> facts;
    RenderJoinResult join_result;
    joinRenderFrame(textureSnapshot(), geometry, frame, &els, pending_facts_, &facts, &join_result);
    published_.elements = std::move(els);
    published_.facts = std::move(facts);
    published_.content.clear();
    published_.unmatched = join_result.unmatched;
    pending_facts_.clear();
}

bool RenderElementSource::build(const ui::UiRenderQuery& q, ui::UiRenderSnapshot* out,
                                std::string* err) {
    if (!installed_) {
        if (err != nullptr) *err = "没有渲染元素源（叠层未打开 / headless）";
        return false;
    }
    if (err != nullptr) err->clear();
    ui::UiRenderSnapshot snap = published_;
    snap.elements.clear();
    snap.elements.reserve(published_.elements.size());
    for (const ui::UiRenderElement& el : published_.elements) {
        if ((q.kind_mask & (1u << static_cast<std::uint32_t>(el.kind))) == 0) continue;
        if (!q.script.empty() && el.script != q.script) continue;
        if (q.has_pos && el.pos != q.pos) continue;
        if (q.has_key && el.key != q.key) continue;
        if (!q.tag.empty() && el.tag != q.tag) continue;
        if (q.visible != 2) {
            const bool visible = el.present.present && el.present.visible;
            if (visible != (q.visible == 1)) continue;
        }
        if (q.presented != 2) {
            if (el.present.present != (q.presented == 1)) continue;
        }
        snap.elements.push_back(el);
        if (q.limit != 0 && snap.elements.size() >= q.limit) break;
    }
    if (!q.include_facts) snap.facts.clear();
    if (!q.include_content) snap.content.clear();
    if (!q.include_unmatched) snap.unmatched = 0;
    *out = std::move(snap);
    return true;
}

}  // namespace lift
