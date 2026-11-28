// emulator-lift · **`PluginHost`** —— QJS 插件的宿主适配器（★ 多 `--plugin`：**每插件一个实例**，
// 由 `aot_main` 顺序装配 / 顺序调用；本类只多三处"我是第几个"的开关：input 单驱动 / stop 汇总 /
// readout 前缀 —— 见下面 `setInputDriver` / `setStopFlag` / `setReadoutLabel`）。
//
// 合同：`docs/03-emulator/plugin-runtime.md` §4.1（分层：`src/plugin/` 只做适配）/ §4.5 / §4.6。
// 最终形态（2026-11-28 父级裁决）：v1 兼容层（`TriggerRunner` / 工厂 / armed 集合 /
//   `onTrigger` / `ctx.hook` / `ctx.now` / `ctx.state` / `ctx.ui` / `ctx.log`）**整条删除**。
//
// ★ **本类同时是两个接口的实现**：
//   · `ReadPointObserver`：**唯一入口**（`input.h` 四个投递口 → 本类 → `IntentExecutor::atPoint`）；
//   · `ui::PluginCallHost`：`ctx.*` 的宿主方法。
//   执行循环文件（`aot_run.cpp` / `machine.cpp`）里⛔ **不出现**任何 pump 词
//   （守卫 `tools/test/input-plan-shape.test.mjs` 的 `LOOP_FORBIDDEN`）。
//
// ★ **本类不 include `quickjs.h`、不调 `input::` / `writeGlobal`**（合同 §6 行 11 / 22）：
//   语言面在 `ui/plugin.h`（接口），JS 面在 `ui/script_quickjs.cpp`（唯一 TU），
//   guest 写只经 `EditSink`（`GuestEditSink`）、guest 输入只经 `IntentQueue`。
//
// ★ **装配顺序**：`initFromFile`（编译 + 沙箱，⛔ 不调 start）→ `attachMemory`（Edit/Read）→
//   `windows->setReadPointObserver(&host)` → `run_opts.stop_requested = quitFlag()`。
//   第一个读点上：`executor_.atPoint` → `script_->pump` → `runStart`（= JS `start`）。
//   ⇒ `start` 里的 Input 落 `staged_`，**下一读点**才提升。
//
// ★ **Run 模型（唯一形状）**：
//   · 存活 = `hasPendingWork()`（task / once / waitAny / delay / at 订阅）；
//   · 收口 = `runTerminal() || (begun_ && !hasPendingWork())`；
//   · 预算 = 本类的 `budget_`（缺省 `Budget{}` = 2 ms / 100k；测试可 `setBudget`）。
//
// ★ **三个出口各有各的语义**（⛔ 不要合并）：
//   · `ctx.fail(name, reason)` → 本次 Run 失败（readout `run=failed`）；
//   · `ctx.finish(code, reason)` → 结束本次 Run + 记录 exit（**不改进程 exit**；R3）；
//   · `ctx.quit(reason)` → `stop_requested`（宿主在**下一个块边界**以 `Stopped` 收口，
//     `detail` 由 `AotRunOptions::stop_detail` 归因为 `plugin: quit`）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "plugin/plugin_appdata.h"
#include "plugin/plugin_config.h"
#include "plugin/plugin_patch_index.h"
#include "runtime/edit_sink.h"
#include "runtime/intent_executor.h"
#include "runtime/intent_queue.h"
#include "runtime/read_point.h"
#include "ui/plugin.h"

namespace lift {

class GuestMemory;
class WindowManager;

namespace ui {

// `ctx.profile.*` 的既有桥（定义在 `ui/script.h`）。本头只存**指针** ⇒ ⛔ 不需要完整类型。
struct UiHostOps;

}  // namespace ui

}  // namespace lift

namespace lift::plugin {

class GuestEngineRead;

class PluginHost final : public ReadPointObserver,
                         public ui::PluginCallHost,
                         public ConfigBridge {
public:
    using Params = lift::ui::PluginParams;

    // 单 owner（C5 才多 owner）。⛔ 不要从 CLI / 参数里取它：owner 是 Run 级的账。
    static constexpr std::uint32_t kOwner = 1;
    // 全局 `log` 的有界上限（一行一条；到顶后只再打一条"已截断"）。
    static constexpr std::uint64_t kLogLineLimit = 100;

    PluginHost();
    // ★ 显式声明 + 在 .cpp 里 `= default`：`unique_ptr<GuestEngineRead>` 的析构要求**完整类型**，
    //   而本头只前向声明它（否则每个 include 本头的 TU 都得知道 `guest_read.h`）。
    ~PluginHost() override;

    // ---- 装配（⛔ 不调 start）----
    bool init(const std::string& source, const std::string& origin, const Params& params,
              const ui::UiHostOps* host_ops, std::string* err);
    bool initFromFile(const std::string& path, const Params& params, const ui::UiHostOps* host_ops,
                      std::string* err);
    // guest 内存接线：Edit = `GuestEditSink`（**立即**写），Read = `GuestEngineRead`。
    void attachMemory(lift::GuestMemory& mem);

    // `ctx.appdata` 的根（**在 `init` / `initFromFile` 之前**由 `aot_main` 调）。
    bool attachAppData(const std::string& appdata_dir, const std::string& install_dir,
                       std::string* err);

    // `ctx.config`：读 `<--appdata>/plugin-config.json`。
    // 返回 false ⇒ 配置文件坏（调用方 **exit 2**）；true 时 `available=false` 只是"没有 appdata"。
    bool attachConfig(std::string* err);
    // ★ 多 `--plugin`：**一个 appdata ⇒ 一份 `PluginConfig`**（头注合同）。`aot_main` 只让 `hosts[0]`
    //   `attachConfig`，其余 `shareConfig(hosts[0]->configStore())`；`shared` 非拥有，生命周期 =
    //   `hosts[0]`（`plugin_hosts` 逆序析构 ⇒ 被借的那份**最后**才死）。
    //   ⛔ 不共享的代价是"后写者用自己那份内存文档覆盖前写者"（新域 / 新 key 静默丢失）。
    lift::plugin::PluginConfig* configStore() { return &cfg(); }
    void shareConfig(lift::plugin::PluginConfig* shared) { config_shared_ = shared; }

    // `ctx.patch`：`--overlay-index <dir>`（**在 `init` / `initFromFile` 之前**由 `aot_main` 调）。
    // 返回 false ⇒ manifest 缺失 / 坏（调用方 **warn + 继续**，⛔ 不是 exit 2）；
    // 逐脚本 JSON 的坏 / 缺是**首次查询**时才发现（同样降级，不崩）。
    bool attachPatchIndex(const std::string& dir, std::string* err);

    // `ctx.draw.text` / `ctx.draw.measure` 的生产字体来源（**非拥有**）。`nullptr` = 没接。
    void setFont(lift::FontEngine* font);

    // ★ 多 `--plugin`（§2-①）：是不是**唯一的** input 驱动。缺省 true ⇒ 单插件路径逐字节不变。
    void setInputDriver(bool on) { input_driver_ = on; }
    // ★ 多 `--plugin`（§2-③ / §4-⑤）：`ctx.quit()` 的**汇总位**（非拥有；指向 `aot_main` 的
    //   `plugin_quit`）。`quit()` 直写它 ⇒ tick handler（指令点，**不在读点**）里的 quit 也在
    //   下一个块边界生效。⛔ 不在 fanout 末尾汇总：那会漏掉 tick handler 的 quit。
    void setStopFlag(bool* flag) { stop_flag_ = flag; }

    // ---- ReadPointObserver（唯一入口）----
    void onReadPoint(WindowManager& wm, InputPoint point) override;

    // ---- `ui::PluginCallHost`（`ctx.*` 的宿主侧；形状见 `ui/plugin.h`）----
    // ★ 三条**写类**装配线（Edit / Input / Read）各判各的，Edit/Input 还要求**正在 Run 回调里**
    //   （`in_callback_`）：回调外调用它们是实现错误 ⇒ JS 侧一律 TypeError（⛔ 不静默 no-op）。
    bool editWired() const override { return in_callback_ && edit_ != nullptr; }
    bool inputWired() const override { return input_driver_ && in_callback_ && true; }
    bool readWired() const override { return read_ != nullptr; }
    // ★ `Tick.edit` / `Tick.input` 的**装配**门（⛔ 不含 `in_callback_`）。
    bool editAttached() const override { return edit_ != nullptr; }
    // ★ 多 `--plugin` 的**单驱动**约束（§2-①）：只有 CLI 顺序里**第一个有 `start`** 的 host 能写
    //   guest 输入（`tick.input.*`）；其余 host 这里是 false ⇒ JS 侧 **TypeError**（⛔ 不静默 no-op）。
    //   为什么必须限一个：`kOwner` 是 `constexpr 1`（两个 driver 会互相抬按钮）、`IntentExecutor` 的
    //   "一读点最多一条写"是**每 executor** 的账（N 个 driver ⇒ 一读点最多 N 条 guest 写）。
    bool inputAttached() const override { return input_driver_; }
    // ★ render 期 `call_host` **非空**（config / draw 要用），但 `fail`/`finish`/`quit`/
    //   `profile.*` 是 **Run 回调**的出口 ⇒ 那些 trampoline 靠这一位拒绝"存下来的 RunCtx
    //   在 render 里用"。⛔ 不要把它也放松成恒 true。
    bool inCallback() const override { return in_callback_; }

    bool editGlobalSet(lift::GlobalKind kind, std::uint32_t id, const lift::GlobalValue& value,
                       const char** code) override;
    // ---- 脚本指令点订阅（`ctx.at` / `once` / `waitAny` / `Tick.patch` / `ctx.off`）----
    std::uint32_t instrHookAddWhere(const lift::InstrHookWhere& where, lift::InstrHookKind kind,
                                    const char** err) override;
    bool instrHookSetTickPatch(std::uint32_t handle, lift::InstrPatchKind kind, std::uint32_t index,
                               std::uint32_t value, const char** err) override;
    bool instrHookRemove(std::uint32_t handle) override;
    // ★ 测试 / 诊断便利口（⛔ 不在 `PluginCallHost` 接口里；JS 面没有对应成员）。
    std::vector<lift::InstrHookStatus> instrHookList();
    void instrHookClear();
    lift::plugin::Receipt inputClick(int x, int y, lift::MouseButton button) override;
    lift::plugin::Receipt inputMove(int x, int y) override;
    lift::plugin::Receipt inputDown(lift::MouseButton button) override;
    lift::plugin::Receipt inputUp(lift::MouseButton button) override;
    ui::PluginInputState inputStatus(std::uint64_t id) override;
    bool readGlobal(lift::GlobalKind kind, std::uint32_t id, lift::GlobalValue* out,
                    const char** code) override;
    bool readLocal(const lift::InstrLocalView& view, lift::InstrLocalKind kind, std::uint32_t index,
                   std::uint32_t* out) override;
    // ---- AppData（同步只读宿主 I/O；只 RunCtx）----
    bool appDataAvailable() const override { return appdata_.available(); }
    std::string appDataPath() const override { return appdata_.path(); }
    lift::plugin::AppDataStat appDataStat(const std::string& rel) override {
        return appdata_.stat(rel);
    }
    // ---- Patch（ADV 日文反查；同步宿主 I/O；只 RunCtx）----
    //   ★ 未接索引 / 索引坏 ⇒ `available=false` + `lookup/group` false（JS 侧 `undefined`）。
    bool patchAvailable() const override { return patch_.available(); }
    std::string patchReason() const override { return patch_.reason(); }
    bool patchLookup(const std::string& script, std::uint32_t pos,
                     lift::PatchLookup* out) override {
        return patch_.lookup(script, pos, out);
    }
    bool patchGroup(const std::string& script, std::uint32_t id,
                    lift::PatchGroup* out) override {
        return patch_.group(script, id, out);
    }
    // ---- Config（同步宿主 I/O；**RunCtx 与 RenderCtx 两面都有**）----
    bool available() const override { return cfg().available(); }
    bool checkDomain(const std::string& id, std::string* why) const override {
        return PluginConfig::checkDomain(id, why);
    }
    bool get(const std::string& domain, const std::string& key, lift::plugin::ConfigValue* out,
             bool* found, std::string* why) override {
        return cfg().get(domain, key, out, found, why);
    }
    bool has(const std::string& domain, const std::string& key, bool* found,
             std::string* why) override {
        return cfg().has(domain, key, found, why);
    }
    bool set(const std::string& domain, const std::string& key,
             const lift::plugin::ConfigValue& value, lift::plugin::ConfigReceipt* receipt,
             std::string* why) override {
        return cfg().set(domain, key, value, receipt, why);
    }
    bool erase(const std::string& domain, const std::string& key, bool* removed,
               std::string* why) override {
        return cfg().erase(domain, key, removed, why);
    }
    lift::plugin::ConfigValue all(const std::string& domain) override { return cfg().all(domain); }
    void flushIfDirty(std::string* warn) override { cfg().flushIfDirty(warn); }
    lift::plugin::ConfigBridge* config() override { return this; }
    void log(const char* level, const std::string& message) override;
    bool profileBegin(const std::string& label, std::string* err) override;
    bool profileEnd(std::string* err) override;
    bool profileEndText(std::string* text, std::string* err) override;
    void fail(const std::string& name, const std::string& reason) override;
    void finish(int exit_code, const std::string& reason) override;
    void quit(const std::string& reason) override;

    // ---- 读数 / 收口（readout 与用例的唯一入口；⛔ 不是性能判据）----
    bool begun() const { return begun_; }
    // ★ Run 存活 = 有 start 且没有待推工作（终态另算）。
    bool done() const { return begun_ && !hasPendingWork(); }
    bool failed() const override { return failed_; }
    // ★ 终态判据只有一份（failed / finished / quit）。
    bool runTerminal() const override { return failed_ || finished_ || quit_requested_; }
    const std::string& failName() const { return fail_name_; }
    const std::string& failReason() const { return fail_reason_; }
    bool finished() const { return finished_; }
    int finishCode() const { return finish_code_; }
    const std::string& finishReason() const { return finish_reason_; }
    bool quitRequested() const override { return quit_requested_; }

    // ★ F3（v2 延伸）：tick handler / 本入口 drain 里 `ctx.fail` / `ctx.quit` ⇒ 立刻丢已提交的
    //   input（与 Run 回调同一条裁决；`ctx.finish` 不丢）。
    void releaseAbortedInput() override { releaseRunInput(); }
    // 给 `AotRunOptions::stop_requested` 的**非拥有**指针（生命周期 = 本对象）。
    const bool* quitFlag() const { return &quit_requested_; }
    std::uint64_t callbacks() const { return callbacks_; }
    std::uint64_t logLines() const { return log_lines_; }
    const std::string& lastLogLine() const { return last_line_; }
    const std::string& lastLogLevel() const { return last_level_; }

    // ★ 预算（D5：2 ms / 100k）。测试可放宽（`Fixture` 构造器设 500 ms / 1e7）。
    void setBudget(const Budget& budget) { budget_ = budget; }
    Budget budget() const { return budget_; }

    IntentQueue& queue() { return queue_; }
    IntentExecutor& executor() { return executor_; }
    ui::PluginScript* script() { return script_.get(); }
    const ui::PluginScript* script() const { return script_.get(); }

    // 释放本 owner 的未完成的输入状态（⛔ 不做 `releaseProgram`：那是"全抬"）。
    std::size_t releaseOwner(WindowManager& wm);

    // 一次性 readout（stdout；⛔ 不周期；键名固定，CTest 按 `plugin    : ` / `run=` 抓）。
    // ★ 多 `--plugin`：`aot_main` 逐 host `setReadoutLabel("plugin[i] ")`；**缺省 label 保持
    //   `plugin    ` ⇒ N=1 的 readout 逐字节不变**。
    void setReadoutLabel(std::string label) { readout_label_ = std::move(label); }
    std::string readout() const;

private:
    // ★ `ctx.config` 的**唯一**来路：自己那份，或 `shareConfig` 借来的那份（一个 appdata ⇒
    //   一个实例）。两个重载都要：`available/get/has` 是 const，`set/erase/flushIfDirty` 不是。
    PluginConfig& cfg() { return config_shared_ != nullptr ? *config_shared_ : config_; }
    const PluginConfig& cfg() const { return config_shared_ != nullptr ? *config_shared_ : config_; }

    // 一次 `start` 的公共壳：预算 + 归因。
    void runStart();
    bool hasPendingWork() const;
    // ★ 终态异常（`fail` / `quit`）⇒ 立刻清掉本 owner 的 staged input / 按住
    //   （在 `executor_.atPoint` 的 drain **之前**）。`finish` / 正常 done **不**释放。
    void releaseRunInput();
    // ★ Run 的每一条收口路径都要释放本 Run 的 hook（`instrHookReleaseOwner`）。
    void releaseRunHooks();
    // 本 Run 是否已经收口（终态 || (已开始 && 没有待推工作)）。
    bool runClosed() const;
    // 四条 Input 的公共提交点（一读点一条 / owner / origin 只在这里定）。
    Receipt submitIntent(IntentKind kind, int x, int y, MouseButton button);
    // 失败收口：记错 + 一行 stderr。
    void markFailed(const std::string& reason);
    // 一行 stderr（⛔ 不周期、⛔ 不进 stdout）。前缀带**插件名**。
    void report(const char* what, const std::string& text);

    IntentQueue queue_;
    IntentExecutor executor_;
    std::unique_ptr<GuestEditSink> edit_;
    std::unique_ptr<GuestEngineRead> read_;
    std::unique_ptr<ui::PluginScript> script_;
    PluginAppData appdata_;
    PluginConfig config_;
    // ★ 多 `--plugin`：非拥有；非空 ⇒ 用借来的那份（见 `cfg()` / `shareConfig`）。
    PluginConfig* config_shared_ = nullptr;
    // ★ ADV 日文反查索引（`ctx.patch`）：懒加载 + 窄查询；没接（显式 / 缺省都没找到）⇒ available=false。
    PluginPatchIndex patch_;
    Budget budget_{};

    const ui::UiHostOps* host_ops_ = nullptr;
    Params params_;
    std::string origin_;
    // ★ 日志归属：插件入口文件名的 stem（拿不到路径 ⇒ `plugin`）。
    std::string name_ = "plugin";

    bool in_callback_ = false;
    bool begun_ = false;
    // ★ 多 `--plugin`：是否唯一的 input 驱动（缺省 true = 单插件路径不变）。
    bool input_driver_ = true;
    // ★ 多 `--plugin`：`ctx.quit()` 的汇总位（非拥有；`nullptr` = 不汇总，单插件测试夹具的缺省）。
    bool* stop_flag_ = nullptr;
    // ★ readout 的前缀（含冒号前的那段空白）：缺省 `plugin    ` ⇒ N=1 逐字节不变。
    std::string readout_label_ = "plugin    ";
    // ★ 本 Run 的 owner 编号（Run 开始取一个**进程级单调**的值，见 `plugin_host.cpp` 的
    //   `nextRunOwnerSerial()`）。它只给 `ctx.at` / `once` 装的条目**归属**
    //   （`instrHookAddWhere(owner,…)`）⇒ Run 收口时可以只撤自己那批。
    //   ⚠ 0 仍表示"还没跑过"（`~PluginHost` 会 `instrHookReleaseOwner(0)`）；⛔ 不要把 0 改成有效 owner。
    std::uint64_t run_serial_ = 0;

    // 本次读点的窗口管理器（`onReadPoint` 存；`releaseRunInput` 要用它）。
    lift::WindowManager* current_wm_ = nullptr;

    bool failed_ = false;
    std::string fail_name_;
    std::string fail_reason_;
    bool finished_ = false;
    int finish_code_ = 0;
    std::string finish_reason_;
    bool quit_requested_ = false;
    std::string quit_reason_;

    std::uint64_t callbacks_ = 0;
    std::uint64_t log_lines_ = 0;
    std::string last_log_;   // 去重（连续相同 ⇒ 不重复打）
    std::string last_line_;  // 最后一条**已打出**的原文（只读观测，不参与去重）
    std::string last_level_; // 最后一条**已打出**的级别（同上）
};

}  // namespace lift::plugin
