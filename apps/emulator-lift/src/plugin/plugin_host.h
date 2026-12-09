// emulator-lift · **`PluginHost`** —— QJS 插件的宿主适配器（★ **一个 QJS context + N 个自注册 module**；
// `aot_main` 只建**一个**实例，本类按注册顺序调 start / render / 读点泵）。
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
// ★ **装配顺序**：`initFromFiles`（一个 context + 全部 module + 内置 settings，⛔ 不调 start）→
//   `attachMemory`（Edit/Read）→ `startAll`（按注册顺序逐个 JS `start`，**加载期**失败 ⇒ exit 2）→
//   `windows->setReadPointObserver(&host)` → `run_opts.stop_requested = quitFlag()`。
//   每个读点：`executor_.atPoint` → `script_->pump` → 收口判定。
//
// ★ **Run 模型（唯一形状）**：
//   · 存活 = `hasPendingWork()`（task / once / waitAny / delay / at 订阅）；
//   · 收口 = `runTerminal() || (begun_ && !hasPendingWork())`；
//   · 预算 = 本类的 `budget_`（缺省 `Budget{}` = 2 ms / 100k；测试可 `setBudget`）。
//
// ★ **四个出口各有各的语义**（⛔ 不要合并）：
//   · `ctx.fail(name, reason)` → 本次 Run 失败（readout `run=failed`）；
//   · `ctx.finish(code, reason)` → 结束本次 Run + 记录 exit（**不改进程 exit**；R3）；
//   · `ctx.quit(reason)` → `stop_requested`（宿主在**下一个块边界**以 `Stopped` 收口，
//     `detail` 由 `AotRunOptions::stop_detail` 归因为 `plugin: quit`）；
//   · `ctx.exit(code, reason)` → `stop_requested` + `stop_source=2` / `stop_code=code`
//     （宿主在**下一个块边界**以 `PluginExit` 收口，`detail` = `plugin: exit (code N)`；
//     `code == 0` ⇒ 正常结局 / 宿主 exit 0，否则非正常结局 / 宿主 exit 2）。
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
#include "core/script_index.h"
#include "ui/edit_sink.h"
#include "ui/intent_executor.h"
#include "ui/intent_queue.h"
#include "core/read_point.h"
#include "ui/plugin.h"

namespace lift {

class GuestMemory;
class GuestHeap;
class WindowManager;
class Vfs;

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
    // ★ 一个 context 装载全部 entry：先内置 `settings` module（候选顺序 = 显式 `setPluginRoot` →
    //   `<exeDir>/scripts/plugins/settings.ts` → 编译期 `LIFT_PLUGIN_DIR/settings.ts`），再按 CLI
    //   顺序装载 entry；entry 的 `import` 依赖由 JS 自己求值 / 去重。`--plugin` 重复（canonical
    //   realpath 相同）⇒ warn 一行 + skip。
    // ★ **plugin 根**（2026-11-28）= 内置 settings 所在目录 ⇒ QJS 相对 import 的允许边界；
    //   `routes/` 里的路由入口因此可以 `../lib/…`，越出该根仍拒（外部 entry 用自己的目录兜底）。
    bool initFromFiles(const std::vector<std::string>& paths, const Params& params,
                       const ui::UiHostOps* host_ops, std::string* err,
                       const std::string& exe_dir = std::string());
    // ★ 发行布局的 builtin `settings` 根：`<distRoot>/resources/plugins`（**只给目录**，函数自己拼
    //   `/settings.ts`）。由 GUI target 在 `initFromFiles` **之前**设置；空 = 不加这个候选。
    //   候选顺序 = 本根 → 旧 `<exeDir>/scripts/plugins` → `LIFT_PLUGIN_DIR`（开发回退）。
    //   ★ ⛔ 不靠打包往 `.app/Contents/MacOS` 塞第二份 `settings.ts`。
    void setPluginRoot(const std::string& root);
    // 测试 / 单入口便利：等价 `initFromFiles({path})`。
    bool initFromFile(const std::string& path, const Params& params, const ui::UiHostOps* host_ops,
                      std::string* err);
    // 测试便利（inline 源码；`origin` 只做错误定位，不做相对 import）：仍预加载内置 settings。
    bool initFromSource(const std::string& source, const std::string& origin, const Params& params,
                        const ui::UiHostOps* host_ops, std::string* err);
    // 加载完成后：按注册顺序逐个 `start(ctx)`；任一抛错 / 返回 Promise / 非 undefined ⇒ false。
    bool startAll(std::string* err);
    // guest 内存接线：Edit = `GuestEditSink`（**立即**写），Read = `GuestEngineRead`。
    // `heap` = string 记录级写的分配器（`host.cpu().heap`；非拥有）。nullptr ⇒ string 写按
    // `type_mismatch` 拒（只测 int/uint/float 的夹具可以这么给）。
    void attachMemory(lift::GuestMemory& mem, lift::GuestHeap* heap = nullptr);

    // `ctx.appdata` 的根（**在 `init` / `initFromFile` 之前**由 `aot_main` 调）。
    bool attachAppData(const std::string& appdata_dir, const std::string& install_dir,
                       std::string* err);

    // ★ `ctx.mountScriptBins` 的 VFS 接线（**非拥有**；`startAll` 之前由 `run_app` 调）。
    //   nullptr ⇒ 只能走 shadow 后端；virtual 后端会响亮失败。
    void attachVfs(lift::Vfs* vfs) { vfs_ = vfs; }

    // ★ `ctx.mountScriptFiles` 的**分发文件根**（`<distRoot>/plugin-bins`；`startAll` 之前由 `run_app`
    //   调）。解析顺序 = 本根 → `<插件模块目录>/bins`（显式 `setPluginRoot` / 编译期 `LIFT_PLUGIN_DIR`）。
    //   空 = 只用插件模块目录那一条（测试 / 无 distRoot 的夹具）。
    void setScriptFileRoot(const std::string& root) { script_file_root_ = root; }

    // `ctx.config`：读 `<--appdata>/plugin-config.json`。
    // 返回 false ⇒ 配置文件坏（调用方 **exit 2**）；true 时 `available=false` 只是"没有 appdata"。
    bool attachConfig(std::string* err);

    // `--plugin-param <json>` 的内存覆盖层（**必须在 `attachConfig` 之后、`initFromFiles` / `start`
    // 之前**调用；可多次 = 按 CLI 出现顺序浅合并）。不落盘：`flushIfDirty` 只写基座文件。
    bool applyConfigOverlay(const std::map<std::string, ConfigValue>& domains, std::string* err);

    // ★ C1a：把 `registerPlugin({ settings })` 在 module 顶层声明的 schema 写进**保留域**
    //   `settings.schema`（形状 = 设置页读侧的 `{owner?, title, live, entries}`）。
    //   · 调用点：`initFromFiles` 成功之后、`startAll` 之前（**不调 start** 就能写）。
    //   · **永不失败**（返回 void）：`no_appdata` 静默（install 档是常态）；`read_only` / 校验 /
    //     flush 失败只打一行 stderr。
    //   · 幂等：已相同的域不写；第二次调用不产生写盘。⛔ 不擦除不再声明的域（R4 既有行为）。
    //   · 装载期归一的 warning（含被整条丢弃的 spec）在这里用**显式插件名**打到 stderr ——
    //     module 求值期 `log` 还不可用。
    void syncSettingsSchema();

    // `ctx.patch`：`--overlay-index <dir>`（**在 `initFromFiles` 之前**由 `aot_main` 调）。
    // 返回 false ⇒ manifest 缺失 / 坏（调用方 **warn + 继续**，⛔ 不是 exit 2）；
    // 逐脚本 JSON 的坏 / 缺是**首次查询**时才发现（同样降级，不崩）。
    bool attachPatchIndex(const std::string& dir, std::string* err);

    // ★ per-plugin profile（CLI `--plugin-profile`；缺省关）—— 本类只**转发开关**，⛔ 不存账。
    // ★ **必须在 `initFromFiles` / `initFromSource` 之前**调：`start` 已在 `startAll` 里跑过，装完再开
    //   会丢 start 样本，而 `profile_slots` 已按 `profile_on=false` 建好（少建 ⇒ 要么补建、要么漏账）。
    void setPluginProfile(bool on) { plugin_profile_ = on; }

    // `ctx.draw.text` / `ctx.draw.measure` 的生产字体来源（**非拥有**）。`nullptr` = 没接。
    void setFont(lift::FontEngine* font);

    // `ctx.quit()` / `ctx.exit()` 的汇总位（非拥有；指向 `aot_main` 的 `plugin_quit` /
    //   `plugin_stop_source` / `plugin_exit_code`）。写法直写 ⇒ tick handler（指令点，不在读点）
    //   里的 quit / exit 也在下一个块边界生效。
    //   ★ **唯一写点纪律**：`stop_flag_` 只由 `quit()` / `exit()` 写，且在写它**之前**先把
    //     `stop_source_`（0 = none / 1 = quit / 2 = exit）与 `stop_code_` 写好（同线程、程序序）。
    void setStopBridge(bool* flag, std::uint8_t* source, int* code) {
        stop_flag_ = flag;
        stop_source_ = source;
        stop_code_ = code;
    }

    // ---- ReadPointObserver（唯一入口）----
    void onReadPoint(WindowManager& wm, InputPoint point) override;

    // ---- `ui::PluginCallHost`（`ctx.*` 的宿主侧；形状见 `ui/plugin.h`）----
    // ★ 三条**写类**装配线（Edit / Input / Read）各判各的，Edit/Input 还要求**正在 Run 回调里**
    //   （`in_callback_`）：回调外调用它们是实现错误 ⇒ JS 侧一律 TypeError（⛔ 不静默 no-op）。
    bool editWired() const override { return in_callback_ && edit_ != nullptr; }
    // ★ `tick.input` 全部注册项共享**一个** `IntentQueue` / `IntentExecutor`（用户口径 10）。
    bool inputWired() const override { return in_callback_ && true; }
    bool readWired() const override { return read_ != nullptr; }
    // ★ `Tick.edit` / `Tick.input` 的**装配**门（⛔ 不含 `in_callback_`）。
    bool editAttached() const override { return edit_ != nullptr; }
    bool inputAttached() const override { return true; }
    // ★ render 期 `call_host` **非空**（config / draw 要用），但 `fail`/`finish`/`quit`/
    //   `profile.*` 是 **Run 回调**的出口 ⇒ 那些 trampoline 靠这一位拒绝"存下来的 RunCtx
    //   在 render 里用"。⛔ 不要把它也放松成恒 true。
    bool inCallback() const override { return in_callback_; }

    bool editGlobalSet(lift::GlobalKind kind, std::uint32_t id, const lift::GlobalValue& value,
                       const char** code) override;
    // ★ `tick.edit.local.set`：直接转发 `runtime/instr_hook.h` 的 `instrHookEditLocal`
    //   （⛔ 不经 `EditSink` —— 那个只持 `mem`，拿不到"当前帧"）。窗口 / 回执词表见头文件。
    bool editLocalSet(std::uint32_t index, std::uint32_t value, const char** code) override;
    // ---- 脚本指令点订阅（`ctx.at` / `once` / `waitAny` / `Tick.patch` / `ctx.off`）----
    std::uint32_t instrHookAddWhere(const lift::InstrHookWhere& where, lift::InstrHookKind kind,
                                    const char** err) override;
    // ---- 启动期脚本索引（Phase 2a；口径见 `core/script_index.h`）----
    // `scriptIndexReady()` = 索引已建好（根 + APPEND；`startAll` 开头建一次）。没有 VFS 的纯夹具
    // 保持 false ⇒ 注册期退回按名字匹配（老测试 / 老夹具不受影响）。
    bool scriptIndexReady() const override { return script_index_ready_; }
    bool scriptIdOf(const std::string& name, std::uint32_t* id) const override {
        return script_index_ready_ && script_index_.findId(name, id);
    }
    bool instrHookSetTickPatch(std::uint32_t handle, lift::InstrPatchKind kind, std::uint32_t index,
                               std::uint32_t value, const char** err) override;
    bool instrHookScriptlet(std::uint32_t handle, const std::vector<lift::ScriptletOp>& ops,
                            const char** err) override;
    bool instrHookScriptletImage(std::uint32_t handle, const std::uint8_t* bytes, std::size_t len,
                                 const lift::ScriptletImageParam& param,
                                 const char** err) override;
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
    // ---- 脚本 BIN 注册（`ctx.mountScriptBins`；只 RunCtx.start）----
    bool mountScriptBins(const std::vector<lift::ui::PluginScriptBin>& bins, const std::string& backend,
                         std::vector<std::uint32_t>* ids, std::string* error) override;
    // ---- 分发文件里的脚本 BIN（`ctx.mountScriptFiles`；只 RunCtx.start）----
    // 宿主读文件（≤ 64 KiB）+ 校验 v4 头，再走 `mountScriptBins` 的**同一条**累积链。
    bool mountScriptFiles(const std::vector<lift::ui::PluginScriptFile>& files,
                          const std::string& backend, std::vector<std::uint32_t>* ids,
                          std::string* error) override;
    // ---- 脚本 BIN 的运行期等长替换（`ctx.updateScriptBin`；Run 侧入口）----
    bool updateScriptBin(std::uint32_t id, const std::vector<std::uint8_t>& bytes,
                         std::string* error) override;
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
    bool patchAdvLayout(lift::PatchAdvLayout* out) override { return patch_.advLayout(out); }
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
    void exit(int exit_code, const std::string& reason) override;

    // ---- 读数 / 收口（readout 与用例的唯一入口；⛔ 不是性能判据）----
    bool begun() const { return begun_; }
    // ★ Run 存活 = 有 start 且没有待推工作（终态另算）。
    bool done() const { return begun_ && !hasPendingWork(); }
    bool failed() const override { return failed_; }
    // ★ 终态判据只有一份（failed / finished / quit / exit）。
    bool runTerminal() const override {
        return failed_ || finished_ || quit_requested_ || exit_requested_;
    }
    const std::string& failName() const { return fail_name_; }
    const std::string& failReason() const { return fail_reason_; }
    bool finished() const { return finished_; }
    int finishCode() const { return finish_code_; }
    const std::string& finishReason() const { return finish_reason_; }
    bool quitRequested() const override { return quit_requested_; }
    bool exitRequested() const override { return exit_requested_; }
    int exitCode() const { return exit_code_; }
    const std::string& exitReason() const { return exit_reason_; }

    // ★ F3（v2 延伸）：tick handler / 本入口 drain 里 `ctx.fail` / `ctx.quit` / `ctx.exit` ⇒
    //   立刻丢已提交的 input（与 Run 回调同一条裁决；`ctx.finish` 不丢）。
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

    // 一次性 readout（stdout；⛔ 不周期；**只有 `plugin: <name>`**，每注册项一行；名字来自
    // `registerPlugin`）。`readout()` = 这些行的换行拼接（测试 / 调用方兼容）。
    std::vector<std::string> readoutLines() const;
    std::string readout() const;
    // 注册项（顺序 = module 求值顺序；`settings` 在最前）。
    std::vector<ui::PluginFacet> facets() const;

private:
    PluginConfig& cfg() { return config_; }
    const PluginConfig& cfg() const { return config_; }

    // 一次 `start` 的公共壳：预算 + 归因（`startAll` 逐注册项调用）。
    bool runStartOne(std::size_t index, std::string* err);
    bool hasPendingWork() const;
    // ★ 终态异常（`fail` / `quit` / `exit`）⇒ 立刻清掉本 owner 的 staged input / 按住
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
    // Phase 2a：`startAll` 开头建一次根 + APPEND 索引（`vfs_` 没接 ⇒ 跳过，纯夹具保持旧语义）。
    // 一次性输出 `plugin-index: root=N appends=M entries=K`（成功）/ `plugin-index: unavailable（…）`
    // （失败；此时 `script_index_ready_` 保持 false ⇒ 注册期退回按名字匹配，⛔ 不静默变成"全找不到"）。
    void ensureScriptIndex();

    IntentQueue queue_;
    IntentExecutor executor_;
    std::unique_ptr<GuestEditSink> edit_;
    std::unique_ptr<GuestEngineRead> read_;
    std::unique_ptr<ui::PluginScript> script_;
    PluginAppData appdata_;
    // `ctx.mountScriptBins` 的 VFS 接线（非拥有；nullptr = 没接 ⇒ shadow 后端仍可用）。
    lift::Vfs* vfs_ = nullptr;
    // `ctx.mountScriptFiles` 的分发文件根（`<distRoot>/plugin-bins`；空 = 只用插件模块目录）。
    std::string script_file_root_;
    // ★ 已挂载的脚本 BIN **累积表**（`updateScriptBin` 要在同一份 AAI 上重合成 ⇒ 必须记得全部条目；
    //   只记最后一次会让先挂的 id 静默失效）。
    std::vector<lift::ui::PluginScriptBin> script_bins_;
    // 挂载时的 backend 原文（`auto` / `virtual` / `shadow`；重合成用同一个，解析结果由 appdata 决定）。
    std::string script_bin_backend_;
    // ★ Phase 2a：启动期脚本索引（`name → id` / `id → name`）。`startAll` 开头建一次；
    //   `mountScriptBins` 在 `start()` 期把 `$6$<name>` 与裸名同步追加上去；`startAll` 末尾
    //   **`script_index_.freeze()`**，`begun_` 同时挡住晚 mount（复审 F1 的执行器）。之后不再变。
    ScriptIndex script_index_;
    bool script_index_built_ = false;   // 已经尝试过（成功 / 失败都算；失败不重试）
    bool script_index_ready_ = false;   // 建成功（注册期可以解析名字）
    PluginConfig config_;
    // ★ ADV 日文反查索引（`ctx.patch`）：懒加载 + 窄查询；没接（显式 / 缺省都没找到）⇒ available=false。
    PluginPatchIndex patch_;
    Budget budget_{};

    const ui::UiHostOps* host_ops_ = nullptr;
    Params params_;
    std::string origin_;
    // ★ `setPluginRoot` 的显式 builtin settings 根（空 = 不加候选；见头注）。
    std::string plugin_root_override_;
    // ★ per-plugin profile 的开关（`--plugin-profile`；只在 `initFromFiles` / `initFromSource`
    //   里拷进 `PluginLoadOptions::plugin_profile`）。本类⛔ 不存账。
    bool plugin_profile_ = false;
    // ★ 日志归属：插件入口文件名的 stem（拿不到路径 ⇒ `plugin`）。
    std::string name_ = "plugin";

    bool in_callback_ = false;
    bool begun_ = false;
    // `ctx.quit()` / `ctx.exit()` 的汇总位（非拥有；`nullptr` = 不汇总）。
    //   ★ `stop_source_` = 0（none）/ 1（quit）/ 2（exit）；`stop_code_` 只在 2 时被读。
    bool* stop_flag_ = nullptr;
    std::uint8_t* stop_source_ = nullptr;
    int* stop_code_ = nullptr;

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
    bool exit_requested_ = false;
    int exit_code_ = 0;
    std::string exit_reason_;

    std::uint64_t callbacks_ = 0;
    std::uint64_t log_lines_ = 0;
    std::string last_log_;   // 去重（连续相同 ⇒ 不重复打）
    std::string last_line_;  // 最后一条**已打出**的原文（只读观测，不参与去重）
    std::string last_level_; // 最后一条**已打出**的级别（同上）
};

}  // namespace lift::plugin
