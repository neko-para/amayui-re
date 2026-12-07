// emulator-lift · `FrameDrawSource`（`game.draws()` 的宿主采集器）—— 实现
//
// ★ 采集点 = `d3dx9::compositeBatch` 的 GPU 入队之后（`d3dx9_sprite.cpp` 的 `notifySpriteDrawObservers`）：
//   四角 `quad` 已经是**引擎矩阵之后**的后缓冲像素坐标（相机 / 场景变换都在里面），源矩形**已含**
//   动画帧偏移。⛔ 这里不再做任何变换，只做 bbox / 可见性 / 源矩形宽高的换算。
//
// ★ type 的来源（**只在本宿主侧**，插件不碰）：`DRAWOBJ.BIN` 的动画 `draw-texture`（pos `0x0BA8`）
//   是唯一画类型 5 的脚本点（`.tmp/vortex-render/draw-path.md`）。宿主在该点用
//   `instrHookAddEx` + `instrHookSetCapture` 读 `local-int 1`（类型）/`local-int 9`（handle）
//   /`local-ptr 1` 的目标（运行期纹理槽 = `510439[type]`），再用引擎单例
//   （`ds:0x55E1BC`）的渲染上下文 `Engine+322832` 的纹理槽表 `+42456+4*slot` → 槽对象
//   （type 5 = `DividedTexture`）的分块 `NormalTexture+1036` 取到 **D3D9 纹理对象 EA**。
//   ⇒ 之后 final draw 的 `texture` 与这些 EA 相等即 `type=5`。**只读 guest**，不写、不跑 JS。
#include "win32-obj/frame_draws.h"

#include <algorithm>
#include <cmath>

#include "core/engine_marker.h"  // kEngineSingletonGlobal（0x55E1BC；发布点 0x4BAA3A）
#include "core/memory.h"
#include "host/instr_hook.h"
#include "win32-obj/d3dx9_sprite.h"

namespace lift {
namespace {
// `DRAWOBJ.BIN` 的动画 `draw-texture`（脚本 pos；见 `.tmp/vortex-render/draw-path.md` §2.1 ⑧）。
constexpr std::uint32_t kDrawObjScriptDrawTexturePos = 0x0ba8u;
// `DRAWOBJ` 的 handle 基址：handle = 0x3A98 + slot（`DRAWOBJ.BIN` pos `0x0280` 的 add）。
constexpr std::uint32_t kDrawObjHandleBase = 0x3a98u;
// 渲染上下文 = `Engine + 322832`（`sub_412290` 的 `sub_4B4040(this + 322832)`；EA 0x412290）。
// `sub_4A2D50` 的纹理槽表：`NormalTexture* = *(renderCtx + 42456 + 4*slot)`（EA 0x4A2D50 的取址）。
constexpr std::uint32_t kEngineRenderCtx = 322832u;
constexpr std::uint32_t kRenderCtxTextureSlots = 42456u;
// `NormalTexture + 1036` = 它的 `IDirect3DTexture9` 对象 EA（`sub_48AE60` 的 `this[259]`）。
constexpr std::uint32_t kNormalTextureD3dTexture = 1036u;
// `DividedTexture`（type 5 的槽对象；vtable 0x521A34）：宽/高/分块指针数组（`sub_438EE0` 的取址）。
constexpr std::uint32_t kDividedTextureWidth = 1040u;   // this[260]
constexpr std::uint32_t kDividedTextureHeight = 1044u;  // this[261]
constexpr std::uint32_t kDividedTextureParts = 1104u;   // this[276]
constexpr std::uint32_t kDividedTexturePageGlobal = 0x0055052Cu;  // ds:dword_55052C（分块边长）
constexpr std::uint64_t kDividedTextureMaxParts = 256u;
}  // namespace

FrameDrawSource::~FrameDrawSource() { uninstall(); }

void FrameDrawSource::install() {
    if (installed_) return;
    d3dx9::spriteDrawAddObserver(this, &FrameDrawSource::onSprite);
    installed_ = true;
    // ★ 脚本点（type 5 打标）：与观察者同一生命周期（只在叠层打开时装）。
    //   `Sub` 订阅在 Run 收口时由 `instrHookReleaseOwner` 清掉（这里也显式清）。
    owner_ = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(this));
    InstrHookSink sink;
    sink.user = this;
    sink.on_hits = &FrameDrawSource::onHits;
    sink.on_released = nullptr;
    instrHookAddSink(sink);
    InstrHookWhere where;
    where.form = InstrHookForm::Pos;
    where.script = "DRAWOBJ.BIN";
    where.pos = kDrawObjScriptDrawTexturePos;
    const char* err = nullptr;
    hook_ = instrHookAddEx(owner_, where, InstrHookKind::Sub, &err);
    if (hook_ != 0) {
        // `local-int 1` = 类型；`local-int 9` = handle；`local-ptr 1` 的目标 = 运行期纹理槽。
        instrHookSetCapture(hook_, {1u, 9u}, {1u});
    }
}

void FrameDrawSource::uninstall() {
    if (!installed_) return;
    d3dx9::spriteDrawRemoveObserver(this);
    installed_ = false;
    if (hook_ != 0) {
        instrHookReleaseOwner(owner_);
        hook_ = 0;
    }
    instrHookRemoveSink(this);
    pending_.clear();
    published_ = ui::UiDrawSnapshot{};
    vortex_textures_.clear();
}

void FrameDrawSource::beginFrame(std::uint64_t frame) {
    published_.ok = installed_;
    published_.frame = frame;
    published_.generation = ++generation_;
    published_.stale = pending_.empty();
    published_.sprites = std::move(pending_);
    pending_.clear();
    // ★ `DividedTexture` 会把**一个** AGF 帧按 128 px 分块切开（type 5 的 100 px 帧跨块时 = 两条
    //   相邻的 sprite）。这里按"同一 y/h + 水平相邻 + 都是 type 5"合并回一个矩形 —— 只是 bbox
    //   拼接，⛔ 没有重新做任何变换。`src` 保留第一条分块的（内容后续再评估）。
    std::vector<ui::UiDrawSprite> merged;
    merged.reserve(published_.sprites.size());
    for (const ui::UiDrawSprite& s : published_.sprites) {
        if (s.type == 5 && !merged.empty()) {
            ui::UiDrawSprite& p = merged.back();
            // D3DX 的 -0.5 顶点偏置让相邻分块**重叠 1 px**（29 + 73 = 102 > 101）⇒ 容差 1。
            const bool adjacent = std::abs((p.x + p.w) - s.x) <= 1 || std::abs((s.x + s.w) - p.x) <= 1;
            if (p.type == 5 && p.y == s.y && p.h == s.h && adjacent) {
                const int x0 = std::min(p.x, s.x);
                const int x1 = std::max(p.x + p.w, s.x + s.w);
                p.x = x0;
                p.w = x1 - x0;
                p.visible = p.visible || s.visible;
                continue;
            }
        }
        merged.push_back(s);
    }
    published_.sprites = std::move(merged);
}

const ui::UiDrawSnapshot* FrameDrawSource::snapshot(std::string* err) {
    if (!installed_) {
        if (err != nullptr) *err = "没有 sprite draw 源（叠层未打开 / headless）";
        return nullptr;
    }
    if (err != nullptr) err->clear();
    return &published_;
}

void FrameDrawSource::onSprite(void* user, const d3dx9::SpriteDrawObs& obs) {
    if (user == nullptr) return;
    static_cast<FrameDrawSource*>(user)->observe(obs);
}

void FrameDrawSource::onHits(void* user, const InstrHit* hits, std::size_t count) {
    if (user == nullptr || hits == nullptr) return;
    FrameDrawSource* self = static_cast<FrameDrawSource*>(user);
    for (std::size_t i = 0; i < count; ++i) {
        if (hits[i].handle == self->hook_) {
            self->noteDrawTextureHit();
            return;
        }
    }
}

void FrameDrawSource::noteDrawTextureHit() {
    if (hook_ == 0 || mem_ == nullptr) return;
    InstrHookStatus st;
    if (!instrHookStats(hook_, &st)) return;
    if (st.last_ints.size() < 2 || st.last_ptr_targets.empty()) return;
    if (st.last_ints[0] != 5) return;  // type 5 = 魔物の渦
    const std::uint32_t handle = st.last_ints[1];
    if (handle < kDrawObjHandleBase) return;
    const std::uint32_t slot = handle - kDrawObjHandleBase;
    if (slot > 63) return;
    const std::uint32_t texture_slot = st.last_ptr_targets[0];  // 0 = 没有绑定
    if (texture_slot == 0) return;
    // renderCtx = Engine + 322832（`sub_412290` 的 `sub_4B4040(this + 322832)`）→ 纹理槽表
    // → 槽对象（type 5 是 `DividedTexture`，槽号也记在 +1032）。
    if (!mem_->committed(kEngineSingletonGlobal, 4u)) return;
    const std::uint32_t engine = mem_->rd32(kEngineSingletonGlobal);
    if (engine == 0) return;
    if (texture_slot > (0xFFFFFFFFu - kEngineRenderCtx - kRenderCtxTextureSlots) / 4u) return;
    const std::uint32_t nt_ea = engine + kEngineRenderCtx + kRenderCtxTextureSlots + 4u * texture_slot;
    if (!mem_->committed(nt_ea, 4u)) return;
    const std::uint32_t nt = mem_->rd32(nt_ea);
    if (nt == 0) return;
    // ★ type 5 的槽对象是 `DividedTexture`（vtable 0x521A34）：AGF 按 `ds:0x55052C`（实测 128）切成
    //   `ceil(w/page) * ceil(h/page)` 个 `NormalTexture` 分块，每块自己一张 D3D 纹理（`+1036`）。
    //   最终 draw 用的是**当前帧跨到的那一块/两块** ⇒ 把这一槽的全部分块纹理都记下。
    if (nt != last_divided_) {
        vortex_textures_.clear();
        last_divided_ = nt;
    }
    const bool width_ok = mem_->committed(nt + kDividedTextureWidth, 4u);
    const bool height_ok = mem_->committed(nt + kDividedTextureHeight, 4u);
    const bool parts_ok = mem_->committed(nt + kDividedTextureParts, 4u);
    const std::uint32_t page = mem_->committed(kDividedTexturePageGlobal, 4u) ? mem_->rd32(kDividedTexturePageGlobal) : 0u;
    if (!width_ok || !height_ok || !parts_ok || page == 0) return;
    const std::uint32_t width = mem_->rd32(nt + kDividedTextureWidth);
    const std::uint32_t height = mem_->rd32(nt + kDividedTextureHeight);
    const std::uint32_t parts = mem_->rd32(nt + kDividedTextureParts);
    if (parts == 0) return;
    const std::uint32_t cols = width / page + (width % page != 0 ? 1u : 0u);
    const std::uint32_t rows = height / page + (height % page != 0 ? 1u : 0u);
    std::uint64_t count = static_cast<std::uint64_t>(cols) * rows;
    if (count == 0 || count > kDividedTextureMaxParts) count = kDividedTextureMaxParts;
    for (std::uint64_t k = 0; k < count; ++k) {
        const std::uint32_t slot_ea = parts + static_cast<std::uint32_t>(4u * k);
        if (!mem_->committed(slot_ea, 4u)) continue;
        const std::uint32_t part = mem_->rd32(slot_ea);
        if (part == 0 || !mem_->committed(part + kNormalTextureD3dTexture, 4u)) continue;
        const std::uint32_t tex = mem_->rd32(part + kNormalTextureD3dTexture);
        if (tex != 0) vortex_textures_.insert(tex);
    }
}

void FrameDrawSource::observe(const d3dx9::SpriteDrawObs& obs) {
    // 四角 bbox（D3DX 的 2D 仿射四角是轴对齐的；即使不是，这里给的也是保守 bbox）。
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
    ui::UiDrawSprite s;
    s.texture = obs.texture_serial;
    s.texture_width = obs.texture_width;
    s.texture_height = obs.texture_height;
    s.x = x0;
    s.y = y0;
    s.w = x1 - x0;
    s.h = y1 - y0;
    // 可见 = 真的提交了（观察点已经保证）**且**与后缓冲相交（右/下开区间）。
    s.visible = x1 > 0 && y1 > 0 && x0 < obs.target_width && y0 < obs.target_height;
    s.src_x = obs.src_left;
    s.src_y = obs.src_top;
    s.src_w = obs.src_right - obs.src_left;
    s.src_h = obs.src_bottom - obs.src_top;
    s.draw_order = static_cast<std::uint32_t>(pending_.size());
    s.type = vortex_textures_.count(obs.texture) != 0 ? 5u : 0u;
    // 防御：叠层被关掉后 `beginFrame` 不再被调，pending 会无限增长（原型不卸载观察者）。
    if (pending_.size() >= 65536u) pending_.clear();
    pending_.push_back(s);
    ++observed_;
}

}  // namespace lift
