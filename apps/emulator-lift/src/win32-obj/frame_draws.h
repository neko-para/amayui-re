// emulator-lift · 本帧 sprite draw 快照的**宿主采集器**（`game.draws()` 的宿主取数口）
//
// ★ 它做什么：把 `D3DXSprite` 最终提交给**后缓冲**的那些 sprite（`d3dx9::SpriteDrawObs`：最终屏幕
//   四角 / 源矩形 / 纹理身份）按 Present 边界冻结成 `ui::UiDrawSnapshot`，交给 `render` 的
//   `game.draws()`。**只读**：不写 guest、不改渲染状态、不跑 JS。
// ★ 为什么要宿主采集而不是插件复算：地图的拖动是 FIELD 场景自身变换（`0x229` 的 `b22c/b22d`），
//   引擎在 `ID3DXSprite::SetTransform` 的矩阵里已经把它乘进四角 ⇒ 插件若自己再加相机就是**第二份**
//   变换，必然漂。这里的 `quad` 就是那一拍真正提交的屏幕坐标。
// ★ 生命周期：非 owning 的观察者注册；只在**叠层真的打开**时 `install()`（headless 不装 ⇒ 零成本）。
//   进程内单线程（主线程 draw），与 `InstrHookSink` / `UiFrameSource` 同一装配口径。
#pragma once

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "ui/script.h"

namespace lift {

class GuestMemory;
struct InstrHit;
struct X86;

namespace d3dx9 {
struct SpriteDrawObs;
}  // namespace d3dx9

class FrameDrawSource final : public ui::UiDrawSource {
public:
    FrameDrawSource() = default;
    ~FrameDrawSource() override;

    FrameDrawSource(const FrameDrawSource&) = delete;
    FrameDrawSource& operator=(const FrameDrawSource&) = delete;

    // 装配（非 owning）：`mem` = guest 地址空间（读 `Engine` 单例与纹理槽表用；可空 ⇒ 不分类）。
    void bind(const GuestMemory* mem) { mem_ = mem; }

    // 注册 / 摘掉 `d3dx9::spriteDrawAddObserver` + `DRAWOBJ` 的脚本点（type 5 打标）。
    // 只在叠层打开时装（headless 不装 ⇒ 零成本）。幂等。
    void install();
    void uninstall();
    bool installed() const { return installed_; }

    // 每个 Present 一次（`SdlWindow::drawOverlay` 在 `presentUi` 之前调）：
    // 把上一次 Present 之后累积的 draw 冻结成本帧快照；`generation` 每个 Present +1。
    void beginFrame(std::uint64_t frame) override;
    // 没有装（headless / 叠层没开）⇒ nullptr + `*err`；装了 ⇒ 本帧快照（可能是空表，`ok=true`）。
    const ui::UiDrawSnapshot* snapshot(std::string* err) override;

    // 诊断：累计观察到的 sprite 条数（= 真的提交给后缓冲的那些）。
    std::uint64_t observed() const { return observed_; }
    // 诊断：被 `DRAWOBJ` 的 `draw-texture` 打上 type=5 的纹理对象数。
    std::size_t taggedTextures() const { return vortex_textures_.size(); }

private:
    static void onSprite(void* user, const d3dx9::SpriteDrawObs& obs);
    static void onHits(void* user, const InstrHit* hits, std::size_t count);
    void observe(const d3dx9::SpriteDrawObs& obs);
    // 脚本点：`DRAWOBJ.BIN` 动画 `draw-texture`（type 5 ⇒ 记录它的 `IDirect3DTexture9` 对象 EA）。
    void noteDrawTextureHit();

    const GuestMemory* mem_ = nullptr;
    bool installed_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t observed_ = 0;
    // 脚本点（`DRAWOBJ` 的 draw-texture）：type 5 ⇒ 这个 D3D 纹理对象 EA 的所有者是旋涡。
    std::uint32_t hook_ = 0;
    std::uint64_t owner_ = 0;
    std::unordered_set<std::uint32_t> vortex_textures_;
    std::uint32_t last_divided_ = 0;
    std::vector<ui::UiDrawSprite> pending_;
    ui::UiDrawSnapshot published_;
};

}  // namespace lift
