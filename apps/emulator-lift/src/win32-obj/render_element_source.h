// emulator-lift · **渲染元素源**（Phase 1）：脚本期影子表 + 纹理索引 + Present 期 join
//
// ★ 取代原型的 `FrameDrawSource`：**不再读** Engine 单例 / 渲染上下文 / 纹理槽表 / 分割纹理
//   布局 / 分块边长全局，也**不再**按游戏对象类型打标。类型是游戏语义，留在插件侧（`key` 映射）。
//
// 三层（design §2）：
//   ① 脚本期（emit，`InstrHook` 的 opcode 入口 + 通用 operand capture）：
//      0x1fb 入/改绘制项；0x1f7 / 0x1f6 / 0x23b 删除 / 清空；0x1f8/0x1f9/0x249/0x1fa/0x23d
//      更新纹理索引。影子表**不读引擎记录表**，只按 opcode + 求值后的操作数推演。
//   ② 纹理索引：绑定 opcode 命中 → 打开创建窗口；`createTextureState` 的观察者把 serial / 尺寸
//      记进该窗口；下一条脚本指令派发前由 `on_dispatch` 关窗。身份 = `TextureInfo::serial`
//      （进程内单调、永不复用）。
//   ③ Present 期（`beginFrame`）：冻结上一 Present 之后的 sprite facts → 按
//      `serial → 纹理槽 + 键序 + 分块覆盖` join → 发布 `UiRenderSnapshot`。
//
// ★ 只读：不写 guest、不改渲染状态、不跑 JS。只在**叠层真的打开**时 `install()`（headless 不装）。
// ★ 非 owning：观察者 / `InstrHookSink` 在 `uninstall()`（析构 / Run 收口）摘掉。
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "host/render_join.h"
#include "host/render_types.h"

namespace lift {

class GuestMemory;
struct InstrHit;

namespace d3d9 {
struct TextureCreateObs;
}  // namespace d3d9

namespace d3dx9 {
struct SpriteDrawObs;
}  // namespace d3dx9

class RenderElementSource final : public ui::UiRenderSource {
public:
    RenderElementSource() = default;
    ~RenderElementSource() override;

    RenderElementSource(const RenderElementSource&) = delete;
    RenderElementSource& operator=(const RenderElementSource&) = delete;

    // 装 / 摘：sprite 观察者 + 纹理创建观察者 + `InstrHookSink`（opcode 入口 + on_dispatch）。
    // 只在叠层打开时装（headless 不装 ⇒ 零成本）。幂等。
    void install();
    void uninstall();
    bool installed() const { return installed_; }

    void beginFrame(std::uint64_t frame, const ui::UiRenderGeometry& geom,
                    const std::string& top_script) override;
    bool build(const ui::UiRenderQuery& q, ui::UiRenderSnapshot* out, std::string* err) override;

    // =================================================================================
    // 可测试的纯簿记面（不依赖 InstrHook / D3D / 窗口；夹具直接驱动）
    // =================================================================================
    struct TexturePart {
        std::uint32_t serial = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t usage = 0;
        std::uint32_t state_ea = 0;
        std::uint32_t device_ea = 0;
    };
    struct TextureBinding {
        std::uint32_t id = 0;
        std::uint32_t generation = 0;  // 每次重绑 +1（从 1 起；0 = 从未绑定）
        bool active = false;
        ui::UiRenderTextureSource source{};
        std::vector<TexturePart> parts;  // 本代创建的纹理（含分块）
    };

    // 应用一条**已求值**的操作数（`ops[i]` = 第 i 个操作数；`ops_ok` 的 bit i = 解析成功）。
    // 返回 false = 需要的操作数没解析出来（⛔ 表不动）。
    bool applyOpcode(std::uint32_t opcode, const std::vector<std::uint32_t>& ops,
                     std::uint32_t ops_ok, std::uint32_t script_id, const char* script,
                     std::uint32_t pos);

    // 纹理索引（夹具直接驱动；生产由 opcode / 观察者调）。
    void bindTexture(std::uint32_t id, bool has_source, std::uint8_t source_kind,
                     std::uint32_t source_id);
    void noteTextureCreated(const TexturePart& part);
    void closeTextureWindow();
    void releaseTexture(std::uint32_t id);
    void releaseAllScriptBoundTextures();
    void clearElements();  // 0x1f6：清影子表 + epoch++（纹理索引不清）

    bool pendingBind() const { return pending_active_; }
    std::uint64_t epoch() const { return epoch_; }
    const TextureBinding* textureBinding(std::uint32_t id) const;
    const ui::UiRenderElement* element(std::int64_t key) const;
    std::vector<ui::UiRenderElement> elements() const;
    RenderTextureSnapshot textureSnapshot() const;
    void noteSpriteFact(const ui::UiRenderFact& fact);

    // 诊断：累计观察到的 sprite / 纹理创建事件。
    std::uint64_t observedSprites() const { return observed_sprites_; }
    std::uint64_t observedTextures() const { return observed_textures_; }

private:
    static void onSprite(void* user, const d3dx9::SpriteDrawObs& obs);
    static void onTexture(void* user, const d3d9::TextureCreateObs& obs);
    static void onHits(void* user, const InstrHit* hits, std::size_t count);
    static void onDispatch(void* user);

    void observeSprite(const d3dx9::SpriteDrawObs& obs);
    void observeTexture(const d3d9::TextureCreateObs& obs);
    void handleHit(const InstrHit& hit);
    void dropSerialOwner(std::uint32_t id);

    // key → 元素（key = 绘制键；同一 key 后写覆盖先写，与引擎一致）。
    std::unordered_map<std::int64_t, ui::UiRenderElement> elements_;
    std::uint64_t epoch_ = 0;

    std::unordered_map<std::uint32_t, TextureBinding> textures_;
    // serial → (纹理槽 id, 绑定代号)。serial 永不复用；旧代的 serial 在重绑时移除。
    std::unordered_map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> serial_owner_;
    bool pending_active_ = false;
    std::uint32_t pending_id_ = 0;
    std::uint32_t pending_gen_ = 0;

    // 本 Present 累积的原始 facts（`beginFrame` 冻结 / join）。
    std::vector<ui::UiRenderFact> pending_facts_;
    int last_source_w_ = 0;
    int last_source_h_ = 0;
    std::uint64_t generation_ = 0;   // 每个 Present +1
    std::uint64_t draw_serial_ = 0;  // 有新 facts 才 +1
    ui::UiRenderSnapshot published_;

    bool installed_ = false;
    std::uint64_t owner_ = 0;
    struct HookEntry {
        std::uint32_t handle = 0;
        std::uint32_t opcode = 0;
    };
    std::vector<HookEntry> hooks_;

    std::uint64_t observed_sprites_ = 0;
    std::uint64_t observed_textures_ = 0;
};

}  // namespace lift
