// emulator-lift · **多 `--plugin` 的适配层**（N 个独立插件，按 CLI 顺序调用）
//
// 合同：`.tmp/plugin-v2/final/multi-plugin-design.md` §5（最小形状）。
// 用户口径（2026-11-28）：**多插件天然支持** —— 每个插件只在 `start` 里注册自己的回调/订阅，
//   宿主**顺序调用每一个**。⛔ 不做多 Run 调度器 / 优先级 / 隔离子沙箱 / 时间片。
//
// ★ 本文件只放**两件**"合成"的事（都是单指针接口的必然结果）：
//   ① `MultiReadPointObserver`：`WindowManager::setReadPointObserver` 只收**一个**观察者 ⇒
//      一个栈上 observer 顺序 fanout 到每个 `PluginHost`（每读点每个 host **恰好一次**）；
//   ② `MultiUiScript`：`adoptOverlayScript` 只收**一个** `UiScript` ⇒ 一个合成脚本按 CLI 顺序
//      把每个插件 render 的 display list **追加进同一个 builder**（一次 rasterize / present / 命中表）。
//
// ★ 为什么是新文件而不是塞 `aot_main.cpp`：这两件都能被 **pure 单测**（无 GPU / 无 QJS）判
//   （`plugin/multi-ui-order` / `plugin/multi-owner-serial`）。⛔ 不进 `src/ui/`：它是**插件适配层**
//   （只认 `PluginScript` / `ReadPointObserver`），`core-shape` 的 `PLUGIN_FORBIDDEN` 对它零成本成立。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "plugin/plugin_host.h"
#include "runtime/read_point.h"
#include "ui/plugin.h"

namespace lift::plugin {

// ① 读点 fanout：CLI 顺序，一次读点每个 host 恰好一次。
//   ★ 不做 quit 汇总：quit 由 `PluginHost::quit()` 直写 `aot_main` 的 `plugin_quit`（§2-③）。
//   ★ 非拥有：`hosts_` 的生命周期 = `aot_main` 的 `plugin_hosts`（observer 是栈上对象，先于 hosts 析构）。
class MultiReadPointObserver final : public ReadPointObserver {
public:
    MultiReadPointObserver() = default;
    explicit MultiReadPointObserver(std::vector<PluginHost*> hosts) : hosts_(std::move(hosts)) {}

    void setHosts(std::vector<PluginHost*> hosts) { hosts_ = std::move(hosts); }
    void onReadPoint(WindowManager& wm, InputPoint point) override;
    std::size_t size() const { return hosts_.size(); }
    bool empty() const { return hosts_.empty(); }

private:
    std::vector<PluginHost*> hosts_;
};

// ② 渲染 composition：顺序把每个 child 的 display list 追加进**同一个** builder。
//   ★ children 非拥有（生命周期 = 各自的 `PluginHost`；`aot_main` 保证 `MultiUiScript` 先于
//     `plugin_hosts` 析构，且 `releaseOverlayScript()` 在它析构之前就把 adopted 指针摘掉）。
class MultiUiScript final : public ui::UiScript {
public:
    MultiUiScript() = default;
    explicit MultiUiScript(std::vector<ui::PluginScript*> scripts) : scripts_(std::move(scripts)) {}

    // 顺序 = 构造顺序（后画的在上层）；**首个失败即停**（`err` 已带 `<origin>:line:col`）。
    //   `scripts_` 为空 ⇒ true + 不碰 builder（空列表不崩）。
    bool render(ui::UiBuilder& builder, const ui::UiFrameReadings& readings,
                std::string* err) override;
    // ★ 必须转发（否则 D2 的每帧 flush 静默失效 / 收口时对已销毁的桥调虚函数）。
    void flushConfig(std::string* warn) override;
    void forgetConfigBridge() override;
    // ★ 转发**同一个绝对 deadline** ⇒ N 个插件共享一帧 20 ms 预算（`present_sdl.cpp` 的"每帧"
    //   合同不因 N 变大而 ×N）。
    void setBudget(std::uint64_t deadline_ns, std::uint32_t op_limit) override;
    bool overran() const override;
    // ★ 非拥有：生命周期 = `PluginHost`（adopted script 本来也不走 shutdown —— `present_sdl`
    //   的 shutdown 只 reset 指针）⇒ 不转发。
    void shutdown() override {}

    std::size_t size() const { return scripts_.size(); }
    bool empty() const { return scripts_.empty(); }

private:
    std::vector<ui::PluginScript*> scripts_;
};

}  // namespace lift::plugin
