// emulator-lift · 多 `--plugin` 适配层的实现 —— 口径与"为什么"见头注（这里只有循环）。
#include "plugin/multi_plugin.h"

namespace lift::plugin {

void MultiReadPointObserver::onReadPoint(WindowManager& wm, InputPoint point) {
    // ★ 每读点每个 host **恰好一次**，顺序 = CLI 顺序（= `hosts_` 的构造顺序）。
    //   ⛔ 不在这里做 quit 汇总 / 预算 / 计数（那些是被通知方自己的账）。
    for (PluginHost* host : hosts_) {
        if (host != nullptr) host->onReadPoint(wm, point);
    }
}

bool MultiUiScript::render(ui::UiBuilder& builder, const ui::UiFrameReadings& readings,
                           std::string* err) {
    // ★ 顺序追加进**同一个** builder（后画的在上层；命中表也按绘制序建）。
    for (ui::PluginScript* script : scripts_) {
        if (script == nullptr) continue;
        if (!script->render(builder, readings, err)) return false;  // 首个失败即停
    }
    return true;
}

void MultiUiScript::flushConfig(std::string* warn) {
    for (ui::PluginScript* script : scripts_) {
        if (script != nullptr) script->flushConfig(warn);
    }
}

void MultiUiScript::forgetConfigBridge() {
    for (ui::PluginScript* script : scripts_) {
        if (script != nullptr) script->forgetConfigBridge();
    }
}

void MultiUiScript::setBudget(std::uint64_t deadline_ns, std::uint32_t op_limit) {
    for (ui::PluginScript* script : scripts_) {
        if (script != nullptr) script->setBudget(deadline_ns, op_limit);
    }
}

bool MultiUiScript::overran() const {
    for (const ui::PluginScript* script : scripts_) {
        if (script != nullptr && script->overran()) return true;
    }
    return false;
}

}  // namespace lift::plugin
