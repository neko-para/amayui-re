// emulator-lift · **插件面**（语言无关）：`PluginScript` = 插件回调的宿主侧形状，
//                 `PluginCallHost` = 回调能调的宿主操作（`ctx.*` 的唯一来路）。
//
// 合同：`docs/03-emulator/plugin-runtime.md` §4.5 / §4.6 / §5 C2。
// 最终形态（2026-11-28 父级裁决）：**只剩 v2** —— RunCtx = `at/once/waitAny/task/off/finish/
//   quit/exit/fail/config/appdata/patch/read/params/profile`；Tick = `now/local/edit/input/patch`
//   （guest 写**只**走 Tick）；RenderCtx = `draw/ui/config/game`。
//   v1 兼容层（`onTrigger` / Trigger 工厂 / armed 集合 / `ctx.hook` / `ctx.now` / `ctx.state` /
//   `ctx.ui` / `ctx.log` / `ctx.edit` / `ctx.input`）已整条删除。
//
// ★ 本头是**语言无关**的：`quickjs.h` ⛔ **不许**出现在这里（唯一 TU 是 `ui/script_quickjs.cpp`，
//   守卫 `tools/test/core-shape.test.mjs` 行 11）。⇒ 本头只认 `Receipt` / `GlobalValue` /
//   `InputPoint` 这些**核心值类型**，不认任何 JS 引擎类型。
//
// ★ 为什么 `PluginScript` **继承** `UiScript`（C2b 定稿）：`render` 是插件的可选成员，
//   而**唯一的**渲染出口是 `UiScript::render(builder, readings)`（present_sdl 的叠层路径只认
//   这个接口，`adoptOverlayScript` 的形参就是它）。⇒ **同一个实例**既跑 Run（每读点）又画本帧
//   （每帧），⛔ 不需要第二个 QJS context / 第二个实例。
//   ★ 两条面的失败口径一致（`err` 形状 `<origin>: <message>\n<stack>`），但预算两档
//   （Run 回调 2 ms/100k vs render 20 ms/1e6）**不在这里合并**。
//
// ★ **`ctx` 不是全局**：每次入口由 `PluginScript` 新建一个值对象。⇒ 本头没有"当前 ctx"这种状态：
//   `PluginCallHost` 的每个方法都**隐含**"现在正在那次入口里"（宿主在入口外调用它们是实现错误，
//   由宿主自己守）。
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ui/appdata.h"         // AppDataStat（ctx.appdata.stat 的结果对象；语言无关）
#include "host/budget.h"          // Budget（每次 Run 回调的 CPU + op 上限；只有一个真源）
#include "ui/config.h"          // ConfigValue / ConfigReceipt（ctx.config 的值与回执；语言无关）
#include "host/instr_hook.h"      // InstrHookStatus / InstrPatchKind（Tick/at 的语言无关值）
#include "win32-obj/input_device.h"    // MouseButton
#include "core/input_point.h"     // InputPoint
#include "ui/intent.h"          // Receipt（Input 的回执；与 Edit 共用同一份形状）
#include "ui/patch_view.h"      // PatchLookup / PatchGroup（ctx.patch 的语言无关值；无 nlohmann / 无 JS）
#include "ui/script_globals.h"  // GlobalKind / GlobalValue（EngineRead / EditSink 的词汇）
#include "ui/script.h"               // UiScript / UiFrameReadings（render 的**唯一**出口）

namespace lift {
class FontEngine;
}  // namespace lift

namespace lift::ui {

// `ctx.params` 的宿主形状：**只来自 `--plugin-param <json>` 覆盖的扁平测试视图**
// （key = 域内 key；值统一 string；同名 key 后写覆盖）。主业务配置走 `ctx.config`；
// ⛔ 不要把它当产品配置面（`--plugin-param` 是测试 / 诊断口）。
using PluginParams = std::map<std::string, std::string>;

// `ctx.mountScriptBins` 的输入：`name` = 文件表名（宿主演成 `$6$<name>`），`bytes` = 一个合法 v4 BIN。
// ★ 宿主侧合成 zone-6 的 `APPEND06.AAI` + `APPEND06.ALF`（标题逐字节复制 `SYS4INI.BIN[+8..NUL)`）。
struct PluginScriptBin {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

// `ctx.mountScriptFiles` 的输入：`name` = 文件表名（同上），`path` = **分发文件**的相对路径。
// ★ 字节由**宿主**读（上限 64 KiB）；插件只交名字 + 路径 ⇒ BIN 是分发物、不在运行期构造。
//   解析根按序：① `<distRoot>/plugin-bins/`（开发树）② `<插件模块目录>/bins/`（发行树）。
struct PluginScriptFile {
    std::string name;
    std::string path;
};

// `ctx.input.status(id)` 的四态（d.ts 的 `"queued" | "applied" | "failed" | "unknown"`）。
// ★ `IntentQueue::Status::Dropped` 映射成 `"failed"`。
enum class PluginInputState : std::uint8_t {
    Queued = 0,
    Applied = 1,
    Failed = 2,
    Unknown = 3,
};

inline const char* pluginInputStateName(PluginInputState state) {
    switch (state) {
        case PluginInputState::Queued:
            return "queued";
        case PluginInputState::Applied:
            return "applied";
        case PluginInputState::Failed:
            return "failed";
        case PluginInputState::Unknown:
            return "unknown";
    }
    return "unknown";
}

// =====================================================================================
// `ctx.*` 的宿主侧（唯一实现 = `src/plugin/plugin_host.cpp` 的 `PluginHost`）
//
// ★ 四条操作类语义（⛔ 不要在这里合并成一个"exec"）：
//   · **Edit**（`editGlobalSet`）：**立即**同步写，不排队；失败走 receipt 的 `code`；
//   · **Input**（`inputClick/Move/Down/Up`）：进 `IntentQueue`，**下一读点**才可能落地；
//   · **EngineRead**（`readGlobal`）：同步只读、不暂停；失败走 `code`；
//   · **Tick 写面**（`instrHookSetTickPatch`）：只作用于本拍命中的条目（one-shot）。
//
// ★ `read` 在 `render` 里也会被调？—— 最终形态的 `RenderCtx` **没有 `read`**（只有
//   `draw/ui/config/game`）⇒ `read` 只服务 RunCtx / Tick 语境，绑 `in_callback_` 与否由实现定。
//
// ★ 三条装配线（Edit / Input / Read）各判各的：
//   false ⇒ 宿主没接这条操作类 ⇒ JS 侧一律 **TypeError**（⛔ 不静默 no-op、⛔ 不编一个假回执）。
// =====================================================================================
class PluginCallHost {
public:
    virtual ~PluginCallHost() = default;

    // ---- 装配检查（都是**实现错误**，不是用户输入）----
    virtual bool editWired() const = 0;
    virtual bool inputWired() const = 0;
    virtual bool readWired() const = 0;

    // ★ `Tick.edit` / `Tick.input` 的**装配**检查 —— **不含** `in_callback_`，也**不含**
    //   "正在 Run 回调里"。tick 入口 `in_callback_` 恒 false，而写面不是"把 in_callback_ 打开"。
    //   ⇒ tick 的写 trampoline 用**这两条**（装配）+ `tickRefOf`（这一拍没 stale）。
    virtual bool editAttached() const = 0;
    virtual bool inputAttached() const = 0;

    // 现在是否在 **Run 回调**（`start` / task continuation 之外的同步回调）里；render / tick 期间
    //  恒 false。★ 为什么需要这一位：RunCtx 的写面（`edit` / `input`）与 `fail`/`finish`/`quit` 的
    //  门都靠它；render 期间 `call_host` **非空**（config/draw 要用），那把 RunCtx 存进模块变量就能
    //  在 render 里调这些出口 —— 这个门是"成员表不是画出来的门面"的落点。
    virtual bool inCallback() const = 0;

    // ★ 本 Run 是否**已经**失败。泵 / task settle 用它做"不重复 fail"。
    virtual bool failed() const { return false; }

    // ★ 本 Run 是否**请求停机**（`ctx.quit`）。`runInstrHits` 的收口用它判"要不要丢已提交的 input"。
    virtual bool quitRequested() const { return false; }

    // ★ 本 Run 是否**请求显式退出**（`ctx.exit`；停因 `plugin-exit`）。与 `quitRequested()` 分开：
    //   它不是"请求宿主停机"，而是"插件宣告本次运行的结局"（code 决定正常 / 非正常）。
    //   `runInstrHits` 的收口用它判"要不要丢已提交的 input"（与 `quit` 同一条 F3 裁决）。
    virtual bool exitRequested() const { return false; }

    /**
     * ★ F3 裁决的 v2 延伸：`ctx.fail` / `ctx.quit` / `ctx.exit` 从**任意 Run 侧入口**（Run 回调 /
     * task continuation / tick handler）返回后，本入口已提交的 input 必须被丢掉（⛔ 不许在下一读点落地）。
     * 默认 no-op（没有输入面的实现）；`PluginHost` 覆盖为 `releaseRunInput()`。
     */
    virtual void releaseAbortedInput() {}

    // ★ 本 Run 是否**已经到终态**（`failed` / `finished` / `quit` / `exit`）。
    //   为什么不能只判 `failed()`：`ctx.finish()` / `ctx.quit()` / `ctx.exit()` **不**置 `failed_` ⇒
    //   一个在终态之后同一入口里拒绝的 task 会把 `run=finished exit=N` **翻成 failed**。
    //   ⇒ 泵 / task settle 的"Run 已收口"判据一律用它。
    //   ⛔ 不把"没有待推工作"算进来：正常 done 的 Run 仍要每帧 render。
    virtual bool runTerminal() const = 0;

    // ---- Edit（立即）----
    virtual bool editGlobalSet(lift::GlobalKind kind, std::uint32_t id, const lift::GlobalValue& value,
                              const char** code) = 0;
    // ---- Edit · **当前帧 local**（持久写；⛔ 不登记恢复）----
    // 语义 = `tick.edit.local.set(index, value)`：写**这一拍**当前帧的 int local，立即生效、**不还原**。
    // 与 `Tick.patch`（one-shot、下一拍恢复）是**两件事**（用户口径：⛔ 不给 `tick.patch` 加持久模式）。
    // ★ 窗口 = `instrHookProbe` 的 `on_hits`（"当前帧"只在那时存在）⇒ 窗口外 `not_hit`。
    // 失败 ⇒ false + `*code`：`not_wired` / `not_hit` / `bad_target` / `no_key`。
    // ★ 默认实现 = "没接线"（`not_wired`）：⛔ 不静默成功 —— 那会让插件以为写进去了。
    virtual bool editLocalSet(std::uint32_t index, std::uint32_t value, const char** code) {
        (void)index;
        (void)value;
        if (code != nullptr) *code = "not_wired";
        return false;
    }

    // ---- Input（串行；下一读点 / 一读点一条）----
    virtual lift::plugin::Receipt inputClick(int x, int y, lift::MouseButton button) = 0;
    virtual lift::plugin::Receipt inputMove(int x, int y) = 0;
    virtual lift::plugin::Receipt inputDown(lift::MouseButton button) = 0;
    virtual lift::plugin::Receipt inputUp(lift::MouseButton button) = 0;
    virtual PluginInputState inputStatus(std::uint64_t id) = 0;

    // ---- EngineRead（同步只读 / 无暂停）----
    virtual bool readGlobal(lift::GlobalKind kind, std::uint32_t id, lift::GlobalValue* out,
                            const char** code) = 0;

    // ---- 脚本 BIN 注册（`ctx.mountScriptBins`；**只 RunCtx.start**）----
    // 宿主把 bins 合成一份 zone-6 AAI + ALF，挂到 guest 根（虚拟文件或 `<appdata>/Game/` 影子；
    // backend 由 JS 的 opts 决定：auto / virtual / shadow）。返回统一文件 id：`0x06000000 + i`。
    // 失败 ⇒ false + `*error`（**响亮**；⛔ 不静默返回空 id）。
    // 默认实现 = "没接线"（测试夹具不接 VFS / appdata）。
    virtual bool mountScriptBins(const std::vector<PluginScriptBin>& bins, const std::string& backend,
                                 std::vector<std::uint32_t>* ids, std::string* error) {
        (void)bins;
        (void)backend;
        (void)ids;
        if (error != nullptr) *error = "not_wired";
        return false;
    }

    // ---- 分发文件里的脚本 BIN（`ctx.mountScriptFiles`；**只 RunCtx.start**）----
    // 宿主按 `files[i].path` 读文件（**≤ 64 KiB**）、校验 v4 头，再走与 `mountScriptBins` 同一条
    // 合成 / 挂载链；返回的 id 与 `mountScriptBins` **同一个累积表**（`updateScriptBin` 两种都认）。
    // 失败 ⇒ false + `*error`（文件缺失 / 超上限 / 头不对；**响亮**）。
    // 默认实现 = "没接线"（测试夹具不接 VFS / appdata）。
    virtual bool mountScriptFiles(const std::vector<PluginScriptFile>& files,
                                  const std::string& backend, std::vector<std::uint32_t>* ids,
                                  std::string* error) {
        (void)files;
        (void)backend;
        (void)ids;
        if (error != nullptr) *error = "not_wired";
        return false;
    }

    // ---- 脚本 BIN 的**运行期内容替换**（`ctx.updateScriptBin`；只 Run 侧入口，⛔ 不是 render）----
    // ★ 为什么需要：引擎在 **boot 枚举 `*.AAI`** 时就把每个条目的 `(offset, len)` 抄进自己的文件表，
    //   而 `call-script` 每次执行都**重新打开 ALF 读字节**（`0x41C6A0 → 0x40ED40 → 0x4559C0`）。
    //   ⇒ 运行期换内容可行的**唯一**形状是"**等长**替换"：偏移/长度不变 ⇒ 引擎手里的 TOC 仍然对；
    //     长度一变 ⇒ 后面所有条目的偏移全错（静默读到别的 BIN 的字节）。宿主按"与挂载时等长"校验。
    // ★ `id` 必须是本进程 `mountScriptBins` 返回过的那个（区号 6；低 24 位 = 累积下标）。
    // 失败 ⇒ false + `*error`（**响亮**）。
    virtual bool updateScriptBin(std::uint32_t id, const std::vector<std::uint8_t>& bytes,
                                 std::string* error) {
        (void)id;
        (void)bytes;
        if (error != nullptr) *error = "not_wired";
        return false;
    }

    // ---- Tick.local（**只读 guest**，只 tick 入口用）----
    // ★ 纯虚：唯一实现者 = `PluginHost`。⛔ 不给默认实现 —— 那会让"没接线"静默退化成 `undefined`。
    // ★ 语义值口径：int / ptrDword = DEC(raw, key)；ptr = 槽里原样（地址不解码）。
    //   越界 / 未提交 / 指针 0 / 没有 key ⇒ **false** ⇒ JS 侧 `undefined`（⛔ 不编 0）。
    virtual bool readLocal(const lift::InstrLocalView& view, lift::InstrLocalKind kind,
                           std::uint32_t index, std::uint32_t* out) = 0;

    // ---- 脚本指令点订阅（`ctx.at` / `once` / `waitAny` / `Tick.patch`；**只 RunCtx**）----
    // ★ `instrHookAddWhere` 是 `ctx.at` / `once` / `waitAny` 的注册口；`instrHookSetTickPatch` 是
    //   `Tick.patch` 的 one-shot 覆盖；`instrHookRemove` 是 `ctx.off`。
    //   实现 = `runtime/instr_hook.h`（唯一一份）；本接口只是语言无关的那层。
    virtual std::uint32_t instrHookAddWhere(const lift::InstrHookWhere& where, lift::InstrHookKind kind,
                                            const char** err) = 0;
    // ---- 启动期脚本索引（Phase 2a；`REQ-01M9DWBT2FWCK0917TF2TX0Y83`）----
    // ★ `ctx.at` / `ctx.once` / `ctx.waitAny` 在**登记期**把 `where.script` 解析成统一文件 id：
    //   · `scriptIndexReady() == false`（宿主没有 VFS / 纯夹具没有索引）⇒ 保留旧的按名字匹配；
    //   · 索引可用、名字不在 ⇒ 注册失败（`unknown_script`）⇒ JS 侧 TypeError，⛔ 不装一条
    //     "装上了但永不命中"的静默订阅。
    // ★ 纯虚：唯一实现者 = `PluginHost`（⛔ 不给默认 false —— 那会让"没接索引"静默退化成名字匹配）。
    virtual bool scriptIndexReady() const = 0;
    virtual bool scriptIdOf(const std::string& name, std::uint32_t* id) const = 0;
    virtual bool instrHookSetTickPatch(std::uint32_t handle, lift::InstrPatchKind kind,
                                       std::uint32_t index, std::uint32_t value,
                                       const char** err) = 0;
    // ★ scriptlet（POC）：`Tick.scriptlet(ops)` 的宿主侧。窗口 / 归属与 `Tick.patch` 同一份
    //   （只在 `on_hits` 里、只作用于本拍命中的条目）；失败 ⇒ false + `*err`（`bad_entry` /
    //   `once_tick` / `bad_op` / `too_many_ops` / `no_slot` / `bad_target` …）。
    virtual bool instrHookScriptlet(std::uint32_t handle, const std::vector<lift::ScriptletOp>& ops,
                                    const char** err) = 0;
    // ★ scriptlet 的**镜像**入口（`Tick.scriptletImage(bytes, opts?)`）：`bytes` 是**构建期已编码**
    //   的指令流（不含尾条 jmp），宿主只做拷贝 + 可选 param + 尾条 + 入口 patch。与
    //   `instrHookScriptlet` 共用 arena / active / 恢复；失败 ⇒ false + `*err`
    //   （`bad_entry` / `bad_bytes` / `bad_param` / `no_slot` / `bad_target` / `not_hit` / `once_tick`）。
    virtual bool instrHookScriptletImage(std::uint32_t handle, const std::uint8_t* bytes,
                                         std::size_t len,
                                         const lift::ScriptletImageParam& param,
                                         const char** err) = 0;
    virtual bool instrHookRemove(std::uint32_t handle) = 0;

    // ---- AppData（同步只读宿主 I/O；**只 RunCtx**）----
    // ★ 没有 `appDataWired()`：`ctx.appdata` 在 RunCtx 里**恒在**（普通对象），没接根时
    //   `available=false` + `path=null` + `stat` 一律 `no_appdata`。
    virtual bool appDataAvailable() const = 0;
    virtual std::string appDataPath() const = 0;  // 空串 = null（不可用）
    virtual lift::plugin::AppDataStat appDataStat(const std::string& rel) = 0;

    // ---- Patch（ADV 日文反查索引；同步宿主 I/O；**只 RunCtx**）----
    // ★ 形状 = `{ available, reason?, lookup(script,pos), group(script,id) }`；索引目录由
    //   `--overlay-index <dir>` 或**缺省按 exe 目录自动找**（`aot_main` 的候选顺序）给，
    //   实现在 `plugin/plugin_patch_index.{h,cpp}`。
    // ★ **没有** `patchWired()`：`ctx.patch` 在 RunCtx 里恒在（普通对象），没接索引时
    //   `available=false` + `reason` 为空 + `lookup/group` 一律 `undefined`。
    // ★ 默认实现 = "没有索引"（false / 空）：⛔ 不静默编造 group；`PluginHost` 覆盖为真实转发。
    // ★ `reason` 只在有话说时非空（不可用原因 / manifest 有 mismatch 的提示）；`available=true`
    //   时也可能带 reason（部分脚本没有索引）—— 插件应把两者分开读。
    virtual bool patchAvailable() const { return false; }
    virtual std::string patchReason() const { return {}; }
    virtual bool patchLookup(const std::string& script, std::uint32_t pos, lift::PatchLookup* out) {
        (void)script;
        (void)pos;
        (void)out;
        return false;
    }
    virtual bool patchGroup(const std::string& script, std::uint32_t id, lift::PatchGroup* out) {
        (void)script;
        (void)id;
        (void)out;
        return false;
    }
    // ADV 文本层几何 + 默认层规则（manifest 的 `advLayout`；可选）。没有 ⇒ false。
    virtual bool patchAdvLayout(lift::PatchAdvLayout* out) {
        (void)out;
        return false;
    }

    // ---- Config（同步宿主 I/O；**`RunCtx` 与 `RenderCtx` 都有** `ctx.config`）----
    // ★ 形状 = `{ available, domain(id) }`；域对象 =
    //   `{ get(key, fallback?), has(key), set(key, value), delete(key), all() }`。
    // ★ 配置文件 = `<--appdata>/plugin-config.json`（appdata 根；⛔ 不在 `SAVE/`）。
    //   `set` / `delete` 只改内存 + 标脏，宿主在**每个 Run 回调末**与**每帧 render 之后**各 flush 一次。
    //   nullptr = 没接桥 ⇒ RunCtx 里调 `domain()` 是 TypeError（⛔ 不是静默 no-op）。
    virtual lift::plugin::ConfigBridge* config() { return nullptr; }

    // ---- 观测 / 副作用（HostAction 的既有桥）----
    // 一行一条、有界、去重（全局 `log`；合同 §4.10）。⛔ 不每读点刷屏（实现方自己限量）。
    virtual void log(const char* level, const std::string& message) = 0;
    // `ctx.profile.begin/end`：复用宿主既有的 `ui::UiHostOps`（D-C2-4）；false ⇒ `*err` 是原因。
    virtual bool profileBegin(const std::string& label, std::string* err) = 0;
    virtual bool profileEnd(std::string* err) = 0;
    /**
     * ★ S2 复审 I3：**不打印**的报告版本（`RenderCtx.profile.end()` 的回传路）。
     * `true` ⇒ `*text` = 报告全文（宿主的窗口已关）；`false` ⇒ `*err` = 原因（`text` 留空）。
     */
    virtual bool profileEndText(std::string* text, std::string* err) = 0;

    // ---- 归因（四个出口各有各的语义；⛔ 不要合并）----
    // `fail` = 当前 Run 失败（点名 name / reason）；
    // `finish` = 结束 Run + 记录 exit code（**不改进程 exit**；R3）；
    // `quit` = 请求宿主停机（`stop_requested` + detail 归因；D-C2-9）；
    // `exit` = 结束 Run **并**请求宿主停机（停因 `plugin-exit`；code=0 正常 / 非 0 非正常）。
    virtual void fail(const std::string& name, const std::string& reason) = 0;
    virtual void finish(int exit_code, const std::string& reason) = 0;
    virtual void quit(const std::string& reason) = 0;
    virtual void exit(int exit_code, const std::string& reason) = 0;
};

// =====================================================================================
// `PluginScript`：**一个 QJS context** 里装载的 N 个自注册 module
//
// ★ 用户口径（2026-11-28 最终）：所有 `--plugin` 共享**一个** context；模块在**顶层**调
//   `registerPlugin({ name, start?, render?, settings? })` 注册自己；依赖 = 普通 ESM `import`（JS 负责
//   去重 / 求值顺序）；宿主不发明依赖声明 / 拓扑 / 循环检测。
//   `registerPlugin` 的收集顺序 = module 求值顺序（内置 `settings` 最先）。
// ★ 每个注册项：
//   · `name` 必填（宿主只知道这个名字；readout / 错误归属用它）；
//   · `start(ctx): void` 可选，**必须同步**返回 `undefined`（Promise / 其它返回值 ⇒ 整体失败）；
//   · `render(rctx)` 可选；
//   · `settings` 可选（声明式 schema；装载期归一，**不调 start** —— C1a）。
//   `start` / `render` / `settings` 至少一个。
// ★ 生命周期：装载完成后按注册顺序逐个 `startOne`（任一失败 ⇒ 调用方 exit 2）；`render` 按注册
//   顺序逐个调、**每个单独 catch**（一个坏 module 只跳过自己）。`at` / `once` / `task` 的回调异常
//   在最外层 log + 忽略（显式 `ctx.fail` / timeout 仍按合同）。
// =====================================================================================
struct PluginFacet {
    std::string name;
    bool has_start = false;
    bool has_render = false;
    // 内置 `settings` module 的注册（readout 照打；`callbacks()` 这类旧诊断只数用户插件）。
    bool builtin = false;
    // 有**合法**的 settings 声明（`settingsSpec(i) != nullptr` 且 `domain` 非空）。
    // ★ 追加在 `builtin` **之后**：⛔ 不要插进 bool 中间 —— `facets()` 的聚合位置初始化会静默换位
    //   （`builtin` 的值落到这里、真 `builtin` 变 false）。
    bool has_settings = false;
};

// =====================================================================================
// per-plugin profile（CLI `--plugin-profile`；**只 RunCtx**）—— 语言无关的读数形状
//
// ★ 单位 = **宿主墙钟纳秒**（`plugin::pluginNowNs()`），与 2 ms 预算的 **CPU** 钟**不同源**
//   （⛔ 不要交叉相减；⛔ 不拿它判超预算）。
// ★ 与 `PluginFacet` **并列**、⛔ **不**塞进 `PluginFacet`：那个 struct 的 bool 相邻位序是
//   显式警告过的坑（见上），而本读数是每注册项 × 每类入口的累计账。
// ★ 关着时（缺 `--plugin-profile`）**没有账**：`PluginScript::profileEnabled()` 假、
//   `profileRows()` 空 —— ⛔ 不返回一片 0 冒充"已量"。
// =====================================================================================
struct PluginProfileCounters {
    std::uint64_t calls = 0;     // 已**结算**的调用次数（不含正在执行的那一次）
    std::uint64_t total_ns = 0;  // `calls` 次的和
    std::uint64_t max_ns = 0;    // 单次最大值
    std::uint64_t last_ns = 0;   // 最近一次结算的耗时（`resetPlugins()` 之后回 0）
};

// 一个注册项 = 一次 `registerPlugin({...})`。
// ★ 顺序 = 注册顺序 = `facets()` / readout 的顺序（内置 `settings` 在最前）。
// ★ **同名注册项合法**（`jsGlobalRegisterPlugin` 不去重）⇒ 唯一定位键是 `index`（不是 `name`）。
struct PluginProfileRow {
    std::size_t index = 0;  // 注册序（0 起）
    std::string name;
    bool builtin = false;  // 内置 `settings` module 的注册项（readout 照打；它不是用户插件）
    PluginProfileCounters start;
    PluginProfileCounters tick;
    PluginProfileCounters render;
};

// =====================================================================================
// 声明式插件设置 schema（C1a；`registerPlugin({ settings })`）
//
// ★ 形状 = 旧 `scripts/plugins/lib/settings.ts` 的 `SettingsSpec` / `SettingsEntrySpec`，但**归一只有
//   这里一份**（旧 JS 写侧 `registerSettings` 已退役）。值类型只有 bool / number。
// ★ 归一失败的分级（design-review P0-4）：spec 级 required 失败 ⇒ 整条声明丢弃（`domain` 留空，
//   `warnings` 仍带原因）；entry 级 required 失败 ⇒ 丢该条目；optional 失败 ⇒ 丢该字段。装载不失败。
// =====================================================================================
enum class PluginSettingType : std::uint8_t { Bool = 0, Number = 1 };

struct PluginSettingsEntry {
    std::string key;
    PluginSettingType type = PluginSettingType::Bool;
    std::string label;
    // ★ "缺失" ≠ "显式 null"：`nullopt` = 声明里没写；`ConfigValue::null()` = 写了 `default: null`。
    std::optional<lift::plugin::ConfigValue> default_value;
    std::optional<double> min;
    std::optional<double> max;
    std::optional<double> step;
};

struct PluginSettingsSpec {
    // 非空 = 合法声明（写进保留域 `settings.schema.<domain>`）；空 = 整条被丢弃（只携带 warnings）。
    std::string domain;
    std::string owner;  // 空 = 不写 `owner`（设置页回退旧的 `<title>`）
    std::string title;
    std::string live;  // 归一后恒为 "frame" / "run" / "restart"
    std::vector<PluginSettingsEntry> entries;
    // 装载期归一的诊断。★ module 求值期 `log` 不可用（`call_host_persistent` 还没接）⇒ 不能在那里
    //   打 warn；由 `PluginHost::syncSettingsSchema` 用**显式插件名**打到 stderr。
    std::vector<std::string> warnings;
};

class PluginScript : public UiScript {
public:
    ~PluginScript() override = default;

    // 任意注册项有 render / start。
    virtual bool hasRender() const = 0;
    virtual bool hasStart() const = 0;

    // 注册项（顺序 = module 求值顺序；`settings` 在最前）。readout / 测试的唯一读数面。
    virtual std::vector<PluginFacet> facets() const = 0;

    // ---- per-plugin profile（`--plugin-profile`）----
    // ★ **非纯虚**（缺省 = "没开 / 没有账"）：关着时 / 其它实现不必为它写空壳，也不会因为将来
    //   多一个测试 double 而编译断。实现 = `QuickJsPluginScript`（账在 `Impl::profile_slots`）。
    virtual bool profileEnabled() const { return false; }
    virtual std::vector<PluginProfileRow> profileRows() const { return {}; }

    // 第 `index` 个注册项的 settings 声明。**非拥有**：指向脚本内部的注册项，生命周期 = 本次装载
    // 到 `shutdown()`（`Impl::shutdown()` 会清空注册项）之间；⛔ 不要缓存 / 不要放进 `PluginFacet`。
    //   · `nullptr` = 没有 settings 成员；
    //   · 非空且 `domain` 为空 = 声明被整条丢弃（`warnings` 里有原因；`has_settings == false`）。
    virtual const PluginSettingsSpec* settingsSpec(std::size_t index) const = 0;

    // 调第 `index` 个注册项的 JS `start(ctx)`。false ⇒ `*err` 非空（整体装载失败）。
    virtual bool startOne(PluginCallHost& host, const lift::plugin::Budget& budget,
                          std::size_t index, std::string* err) = 0;

    // 当前正在执行的注册项名字（`log` / 错误归属；入口外为空）。
    virtual const std::string& activeName() const = 0;

    // 上一次**入口**是否被预算（deadline / op_limit）打断 —— 是 false 的原因之一。
    bool overran() const override = 0;

    // ★ Run 存活 = **没有待推的异步工作**。三个来源（语言无关的"有没有"）：
    //   ① `ctx.task` 登记且未 settle 的协程；② 未命中 / 未超时的 `ctx.once` / `waitAny` / `delay`；
    //   ③ `ctx.at` 的同步订阅。
    virtual bool hasPendingWork() const = 0;

    // ★ **非 tick 入口的 async 泵**（没有独立 timer）。语义：① `ctx.once` 的 deadline 到期 ⇒
    //   reject（先不 fail）；② 用同一 CPU 预算窗 drain 到静止；③ drain 之后检查 task settle；
    //   ④ 若有 timeout ⇒ **现在** fail Run（让 `catch` 先有机会 log）。
    //   调用点只有两个（⛔ 不要新增第三个泵概念）：
    //   · `PluginHost::onReadPoint`：`runClosed()` 判断**之前**；
    //   · `PluginScript::render` 的开头（render 边界；`call_host` 用 persistent 那份）。
    virtual void pump(PluginCallHost& host, const lift::plugin::Budget& budget) = 0;

    /**
     * ★ **Run 收口**的脚本侧钩子（`PluginHost::releaseRunHooks` 是唯一调用点）。
     * 语义 = 丢掉**不再推进**的异步工作：目前只有 `ctx.delay` 的 resolve 表与 `waitAny` 的组账。
     * ⛔ 不清 `task` / `once`：那两样由 instr hook 的 owner 收口与 `Impl::shutdown` 兜底
     * （`once` 被撤时必须 reject —— 正在 await 它的 task 才能 settle；那条语义不能动）。
     * ★ 幂等；实现方自己判 `ctx == nullptr`。
     */
    virtual void onRunClosed() = 0;

    void shutdown() override = 0;

    // 全局 `log` / `ctx.config` 的宿主来路（**非拥有**）。
    // ★ 由 `PluginHost` 在 `init` 时设（生命周期 = host > script）；nullptr = 没接线 ⇒ 相关口
    //   在 JS 里一律 TypeError（⛔ 不静默 no-op）。
    virtual void setCallHost(PluginCallHost* host) = 0;

    // `ctx.draw.text` / `ctx.draw.measure` 的**宿主字体**（非拥有；C2b-2）。
    // ★ `nullptr` = 没接（测试夹具 / headless）⇒ `measure` / `text` 抛 TypeError（⛔ 不返回 0 尺寸）。
    virtual void setFont(lift::FontEngine* font) = 0;
};

// 一个待求值的 ES module（`path` = 规范化后的绝对路径；`source` = 宿主读到的原文）。
struct PluginSource {
    std::string path;
    std::string source;
    // 内置 `settings` module：它的注册项仍照常 start / readout，只是不进 `callbacks()` 诊断。
    bool builtin = false;
    // 本 entry 所属的 **plugin 根**（可空）。非空 ⇒ 相对 import 的允许边界 = 这个根（`routes/` 里的
    // 入口可以用 `../lib/…`）；空 ⇒ 边界退回本 entry 自己的目录（外部路径 / 夹具）。
    // ★ 与 `PluginLoadOptions::plugin_root` 的区别：这里按 entry 声明，后者是整个 context 的缺省根。
    std::string root;
};

// 装载参数（`origin` = 第一个 entry 的路径：错误定位用）。
struct PluginLoadOptions {
    std::string origin;
    const PluginParams* params = nullptr;
    // `ctx.draw.measure` 用（度量走宿主字体，`ui/raster.h` 的 `measureText`）；
    // noexcept：nullptr ⇒ `measure` 抛 TypeError（⛔ 不返回 0 尺寸冒充可用）。
    FontEngine* font = nullptr;
    // QJS 相对 import 的**允许边界**（plugin 根，生产 = settings 所在目录：
    // `LIFT_PLUGIN_DIR` 或 `<exeDir>/scripts/plugins`）。空 ⇒ 只用各 entry 的目录（旧行为）。
    // ★ ⛔ 不改解析语义：相对 import 仍以**导入方模块的路径**为基准（`moduleNormalize` 的
    //   `base_name` 目录），这里只放宽"落在哪个根之内"的判据；越出根仍拒。
    std::string plugin_root;
    // ★ per-plugin profile（CLI `--plugin-profile`；缺省 **false** = 一个字节都不碰）：
    //   装载期定值，进 `Impl::profile_on`。⇒ `PluginHost::setPluginProfile()` 必须在装载**之前**调
    //   （装完再开会让 `profile_slots` 少建、`start` 样本丢失）。
    bool plugin_profile = false;
};

// 在**一个** QJS context 里装载 N 个 ES module（实现 = `ui/script_quickjs.cpp` 的唯一 QJS TU）。
//   · `sources` 顺序 = 求值顺序（`settings` 在前，然后 `--plugin` 顺序）；
//   · 每个 module 顶层调 `registerPlugin`；**每个 entry 必须至少产生一个新注册**（否则该 entry 失败）；
//   · 失败 ⇒ 返回 nullptr 且 `*err` 非空（形状 `<origin>: <message>\n<stack>`）；
//   · ⛔ 没有 default export 路径；`onTrigger` / `initialState` 出现 ⇒ 装载错误（带 `file:line`）。
std::unique_ptr<PluginScript> makeQuickJsPlugin(const std::vector<PluginSource>& sources,
                                                const PluginLoadOptions& opts, std::string* err);

// 测试便利重载：单个 source（无内置 settings 预加载）。生产路径只用上面的 vector 版。
std::unique_ptr<PluginScript> makeQuickJsPlugin(const std::string& source, const PluginLoadOptions& opts,
                                                std::string* err);

}  // namespace lift::ui
