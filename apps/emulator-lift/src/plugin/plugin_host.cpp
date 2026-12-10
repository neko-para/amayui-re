// emulator-lift · `PluginHost` 的实现 —— 口径见头注（这里只写"这一段为什么这样写"）
#include "plugin/plugin_host.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>  // std::getenv（诊断开关；⛔ 不是 CLI 旋钮、不进 --help）
#include <cstring>  // std::strcmp（`no_injection` 的响亮分支）
#include <filesystem>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "plugin/guest_read.h"     // GuestEngineRead（ctx.read.global.get 的生产实现）
#include "host/budget.h"        // Budget（回调预算的唯一真源）
#include "win32-obj/host_window.h"   // WindowManager（onReadPoint / releaseOwner）
#include "core/memory.h"        // GuestMemory（attachMemory 的形参）
#include "core/vfs.h"           // openHostFileUtf8（UTF-8 宿主路径）
#include "plugin/plugin_script_bins.h"  // ctx.mountScriptBins（AAI/ALF 合成 + 挂载）
#include "ui/script.h"             // UiHostOps（ctx.profile.* 的既有桥）

namespace lift::plugin {
namespace {

// `AotRunOptions::stop_source` 的值域（与 `aot/aot_host.h` 那份常量**逐值相同**；
//   ⛔ 不要在第三处再写一遍数字）。0 = none / 1 = quit / 2 = exit。
constexpr std::uint8_t kStopSourceQuit = 1;
constexpr std::uint8_t kStopSourceExit = 2;

// 读一个宿主文件（UTF-8 路径；失败 ⇒ false）。⛔ 不用 std::ifstream：Windows 上它按 ANSI
// 代码页解释路径，而本仓路径一律 UTF-8（游戏目录本身是日文名）。
bool readHostSource(const std::string& path, std::string* out) {
    std::FILE* f = lift::openHostFileUtf8(path, "rb");
    if (f == nullptr) return false;
    char buf[8192];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out->append(buf, n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    return !bad;
}

std::string pathToUtf8(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path pathFromUtf8(const std::string& text) {
    const std::u8string u8(reinterpret_cast<const char8_t*>(text.data()), text.size());
    return std::filesystem::path(u8);
}

// canonical realpath（失败 ⇒ false）。`--plugin` 去重的**唯一**判据（同一文件的不同写法）。
bool canonicalHostPath(const std::string& path, std::string* out) {
    std::error_code ec;
    const std::filesystem::path p = pathFromUtf8(path);
    std::filesystem::path canonical = std::filesystem::canonical(p, ec);
    if (ec) canonical = std::filesystem::weakly_canonical(p, ec);
    if (ec) return false;
    std::string text = pathToUtf8(canonical);
    for (char& c : text) {
        if (c == '\\') c = '/';
    }
    *out = std::move(text);
    return true;
}

/** 目录部分（UTF-8；`/` 与反斜杠都转 `'/'`，与 `canonicalHostPath` 同形）。 */
std::string hostDirName(const std::string& path) {
    const std::filesystem::path dir = pathFromUtf8(path).parent_path();
    std::string text = pathToUtf8(dir);
    for (char& c : text) {
        if (c == '\\') c = '/';
    }
    return text;
}

/**
 * `path` 是否在 `root` **之下**（root 本身不算；两段都按 `/` 归一化，win32 上 ASCII 大小写不敏感）。
 * 只在 `initFromFiles` 里判"entry 在不在 plugin 根下"，决定要不要给 `PluginSource::root` 填值。
 */
bool hostPathWithinRoot(const std::string& path, const std::string& root) {
    if (path.empty() || root.empty()) return false;
    const auto normalize = [](std::string text) {
        for (char& c : text) {
            if (c == '\\') c = '/';
#ifdef _WIN32
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
#endif
        }
        return text;
    };
    const std::string p = normalize(path);
    const std::string r = normalize(root);
    if (p.size() <= r.size()) return false;
    if (p.compare(0, r.size(), r) != 0) return false;
    return p[r.size()] == '/';
}

// 内置 `settings` module：显式根（发行 `resources/plugins`）→ `<exeDir>/scripts/plugins`（旧发行）→
// `LIFT_PLUGIN_DIR`（开发回退）。找不到 ⇒ 空串（调用方**整体失败**，⛔ 不静默跳过自动依赖）。
std::string findBuiltinSettingsPath(const std::string& plugin_root, const std::string& exe_dir) {
    std::vector<std::string> candidates;
    if (!plugin_root.empty()) {
        std::string root = plugin_root;
        while (!root.empty() && (root.back() == '/' || root.back() == '\\')) root.pop_back();
        if (!root.empty()) candidates.push_back(root + "/settings.ts");
    }
    if (!exe_dir.empty()) candidates.push_back(exe_dir + "/scripts/plugins/settings.ts");
#ifdef LIFT_PLUGIN_DIR
    candidates.push_back(std::string(LIFT_PLUGIN_DIR) + "/settings.ts");
#endif
    std::error_code ec;
    for (const std::string& candidate : candidates) {
        if (!std::filesystem::is_regular_file(pathFromUtf8(candidate), ec)) continue;
        std::string canonical;
        if (canonicalHostPath(candidate, &canonical)) return canonical;
        return candidate;
    }
    return {};
}

// 插件入口路径 → 日志归属名（文件名的 stem）：`.../field-point-visible.js` ⇒ `field-point-visible`。
std::string pluginNameFromPath(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    std::string file = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::size_t dot = file.find_last_of('.');
    if (dot != std::string::npos && dot != 0) file.resize(dot);
    return file.empty() ? std::string("plugin") : file;
}

// readout 是**一行**：理由文本里的换行必须折成空格。
std::string oneLine(std::string text) {
    for (char& c : text) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

// ★ per-plugin profile 的一段（`ctx.profile.plugins()` 的一类入口）：` start calls=… total_ns=…
//   max_ns=… last_ns=…`。三段**同形、顺序固定** ⇒ `rg '^plugin-profile:'` 之后可 grep / sed。
//   ⛔ 单位不折算（折算成 µs 会让 `max_ns < 1000` 的 handler 显示 0 —— 那就是"假 0"）。
std::string fmtProfileStat(const char* label, const lift::ui::PluginProfileCounters& counters) {
    return std::string(" ") + label + " calls=" + std::to_string(counters.calls) +
           " total_ns=" + std::to_string(counters.total_ns) +
           " max_ns=" + std::to_string(counters.max_ns) +
           " last_ns=" + std::to_string(counters.last_ns);
}

// =====================================================================================
// C1a · 声明式 schema 的宿主写入（`registerPlugin({ settings })` → `settings.schema`）
// =====================================================================================
// 保留域。★ 与 `scripts/plugins/lib/settings.ts` 的 `SETTINGS_SCHEMA_DOMAIN`、
//   `scripts/ui/settings-page.js` 的同一字面量逐字相同（跨上下文不能 import，三处都别改名）。
constexpr const char* kSettingsSchemaDomain = "settings.schema";

const ConfigValue* configMember(const ConfigValue& object, const std::string& key) {
    if (!object.isObject()) return nullptr;
    for (const auto& member : object.members) {
        if (member.first == key) return &member.second;
    }
    return nullptr;
}

// 结构比较（对象**顺序无关**、数组逐项）。★ 只用于 `default` 的已知字段：旧 JS 对对象/数组是
// **引用**比较（每次必重写），C++ 改结构比较是更幂等，不是回归。
bool configValuesEqual(const ConfigValue& left, const ConfigValue& right) {
    if (left.kind != right.kind) return false;
    switch (left.kind) {
        case ConfigValueKind::Null:
            return true;
        case ConfigValueKind::Bool:
            return left.boolean == right.boolean;
        case ConfigValueKind::Number:
            return left.number == right.number;
        case ConfigValueKind::String:
            return left.text == right.text;
        case ConfigValueKind::Array:
            if (left.items.size() != right.items.size()) return false;
            for (std::size_t i = 0; i < left.items.size(); ++i) {
                if (!configValuesEqual(left.items[i], right.items[i])) return false;
            }
            return true;
        case ConfigValueKind::Object:
            if (left.members.size() != right.members.size()) return false;
            for (const auto& member : left.members) {
                const ConfigValue* other = configMember(right, member.first);
                if (other == nullptr || !configValuesEqual(member.second, *other)) return false;
            }
            return true;
    }
    return false;
}

// 一个**已知字段**的"存在性 + 值"比较：**缺失 ≠ 显式 null**。
bool sameKnownField(const ConfigValue& current, const ConfigValue& next, const char* field) {
    const ConfigValue* left = configMember(current, field);
    const ConfigValue* right = configMember(next, field);
    if ((left == nullptr) != (right == nullptr)) return false;
    if (left == nullptr) return true;
    return configValuesEqual(*left, *right);
}

bool sameSettingsEntry(const ConfigValue& current, const ConfigValue& next) {
    if (!current.isObject()) return false;
    // 六个已知字段；未知字段忽略（与旧 `sameEntry` 的 fields 白名单一致）。
    for (const char* field : {"type", "label", "default", "min", "max", "step"}) {
        if (!sameKnownField(current, next, field)) return false;
    }
    return true;
}

// ★ 比较器 = "已知字段 + 存在性"，**不是**整棵值树全等（那会把旧盘的未知字段当不同 ⇒ 每次重写并
//   丢掉未知字段，也会把"缺 owner"与"owner 空串"混同）。
//   · 顶层只比 title / live / owner；未知顶层字段忽略；
//   · `owner` **参与**比较（旧盘没有、新 spec 有 ⇒ 必须重写一次）；
//   · entries 顺序无关；entry 只比六个已知字段；
//   · entries 的 key 集合必须完全一致（多一个 key ⇒ 重写，与旧 `sameSchema` 的计数判据一致）。
bool sameSettingsSchema(const ConfigValue* current, const ConfigValue& next) {
    if (current == nullptr || !current->isObject()) return false;
    if (!sameKnownField(*current, next, "title")) return false;
    if (!sameKnownField(*current, next, "live")) return false;
    if (!sameKnownField(*current, next, "owner")) return false;
    const ConfigValue* left_entries = configMember(*current, "entries");
    const ConfigValue* right_entries = configMember(next, "entries");
    if (left_entries == nullptr || right_entries == nullptr) return false;
    if (!left_entries->isObject() || !right_entries->isObject()) return false;
    if (left_entries->members.size() != right_entries->members.size()) return false;
    for (const auto& member : right_entries->members) {
        const ConfigValue* left_entry = configMember(*left_entries, member.first);
        if (left_entry == nullptr || !sameSettingsEntry(*left_entry, member.second)) return false;
    }
    return true;
}

// 归一后的 spec → `settings.schema.<domain>` 的值（写入形状与设置页读侧逐字对齐）。
ConfigValue buildSettingsNode(const ui::PluginSettingsSpec& spec) {
    ConfigValue node = ConfigValue::object();
    if (!spec.owner.empty()) node.put("owner", ConfigValue::fromString(spec.owner));
    node.put("title", ConfigValue::fromString(spec.title));
    node.put("live", ConfigValue::fromString(spec.live));
    ConfigValue entries = ConfigValue::object();
    for (const ui::PluginSettingsEntry& entry : spec.entries) {
        ConfigValue item = ConfigValue::object();
        item.put("type",
                 ConfigValue::fromString(entry.type == ui::PluginSettingType::Bool ? "bool"
                                                                                  : "number"));
        item.put("label", ConfigValue::fromString(entry.label));
        if (entry.default_value.has_value()) item.put("default", *entry.default_value);
        if (entry.min.has_value()) item.put("min", ConfigValue::fromNumber(*entry.min));
        if (entry.max.has_value()) item.put("max", ConfigValue::fromNumber(*entry.max));
        if (entry.step.has_value()) item.put("step", ConfigValue::fromNumber(*entry.step));
        entries.put(entry.key, std::move(item));
    }
    node.put("entries", std::move(entries));
    return node;
}

// 本地快照的"已写"更新：同一个域的后一个声明按**新值**比较（与 store 语义一致）。
void setConfigMember(ConfigValue& object, const std::string& key, ConfigValue value) {
    for (auto& member : object.members) {
        if (member.first == key) {
            member.second = std::move(value);
            return;
        }
    }
    object.members.emplace_back(key, std::move(value));
}

// 一行 stderr，带**显式插件名**（⛔ 不用 `PluginHost::log`：`activeName()` 入口外为空，会打成
//   `[plugin plugin]`）。
void warnSettings(const std::string& plugin, const std::string& text) {
    std::fprintf(stderr, "[plugin %s] settings: %s\n", plugin.c_str(), oneLine(text).c_str());
    std::fflush(stderr);
}

// `ctx.at` / `once` 的日志描述（`form` 决定读哪几个字段）。
std::string describeInstrWhere(const lift::InstrHookWhere& where) {
    char hex[16];
    switch (where.form) {
        case lift::InstrHookForm::Pos: {
            std::snprintf(hex, sizeof(hex), "0x%X", where.pos);
            return "script=" + where.script + " pos=" + hex;
        }
        case lift::InstrHookForm::Range: {
            char lo_hex[16];
            char hi_hex[16];
            std::snprintf(lo_hex, sizeof(lo_hex), "0x%X", where.lo);
            std::snprintf(hi_hex, sizeof(hi_hex), "0x%X", where.hi);
            return "script=" + where.script + " range=[" + lo_hex + "," + hi_hex + ")";
        }
        case lift::InstrHookForm::Script:
            return "script=" + where.script + "（整本）";
        case lift::InstrHookForm::Opcode: {
            std::snprintf(hex, sizeof(hex), "0x%X", where.opcode);
            return (where.script.empty() ? std::string() : "script=" + where.script + " ") +
                   "opcode=" + hex;
        }
    }
    return "?";
}

// =====================================================================================
// 回调耗时诊断（REQ-01M7VVDV69MJXRHNDGR50H7VHC 待查 #3）
//
// ★ 默认**零输出**、⛔ 不进 `--help`：只有 `LIFT_PLUGIN_CALLBACK_ELAPSED` 存在时才逐回调打一行。
//   唯一例外 = **超预算那条无论开关都打**。
// =====================================================================================
bool callbackElapsedDiagOn() {
    static const bool on = std::getenv("LIFT_PLUGIN_CALLBACK_ELAPSED") != nullptr;
    return on;
}

std::map<std::string, std::uint64_t>& callbackCalls() {
    static std::map<std::string, std::uint64_t> calls;
    return calls;
}

std::string diagName(const char* raw) {
    std::string out = raw != nullptr ? raw : "";
    if (out.empty()) out = "?";
    for (char& c : out) {
        if (static_cast<unsigned char>(c) < 0x20 || c == ' ') c = '_';
    }
    return out;
}

void emitCallbackDiag(const lift::plugin::CallbackDiag& d, const char* raw_name, bool ok,
                      const lift::plugin::Budget& budget) {
    const bool js_late = budget.deadline_ns != 0 && d.js_cpu_ns >= budget.deadline_ns;
    const bool host_late =
        budget.deadline_ns != 0 && d.host_ns >= lift::plugin::hostSafetyNetNs(budget);
    const bool over = d.inner_overran || js_late || host_late;
    if (!over && !callbackElapsedDiagOn()) return;
    const std::string name = diagName(raw_name);
    const std::uint64_t calls = ++callbackCalls()[name];
    const std::uint64_t gap = d.host_ns > d.inner_ns ? d.host_ns - d.inner_ns : 0;
    const unsigned long long elapsed_us = static_cast<unsigned long long>(d.host_ns / 1000u);
    const unsigned long long build_us = static_cast<unsigned long long>(d.build_ns / 1000u);
    const unsigned long long js_us = static_cast<unsigned long long>(d.js_ns / 1000u);
    const unsigned long long js_cpu_us = static_cast<unsigned long long>(d.js_cpu_ns / 1000u);
    const unsigned long long paused_us = static_cast<unsigned long long>(d.host_pause_ns / 1000u);
    const unsigned long long collect_us = static_cast<unsigned long long>(d.collect_ns / 1000u);
    const unsigned long long gap_us = static_cast<unsigned long long>(gap / 1000u);
    const unsigned long long load_us = static_cast<unsigned long long>(d.module_load_ns / 1000u);
    if (!over) {
        std::fprintf(stderr,
                     "callback name=%s elapsed_us=%llu ok=%d calls=%llu build_us=%llu js_us=%llu"
                     " js_cpu_us=%llu paused_us=%llu collect_us=%llu gap_us=%llu module_load_us=%llu\n",
                     name.c_str(), elapsed_us, ok ? 1 : 0, static_cast<unsigned long long>(calls),
                     build_us, js_us, js_cpu_us, paused_us, collect_us, gap_us, load_us);
    } else {
        const char* how = d.inner_overran
                              ? (budget.deadline_ns != 0 && d.js_cpu_ns >= budget.deadline_ns ? "deadline"
                                                                                               : "ops")
                              : (js_late ? "js" : "host");
        std::fprintf(stderr,
                     "callback name=%s elapsed_us=%llu ok=%d calls=%llu build_us=%llu js_us=%llu"
                     " js_cpu_us=%llu paused_us=%llu collect_us=%llu gap_us=%llu module_load_us=%llu"
                     " budget_us=%llu over=%s\n",
                     name.c_str(), elapsed_us, ok ? 1 : 0, static_cast<unsigned long long>(calls),
                     build_us, js_us, js_cpu_us, paused_us, collect_us, gap_us, load_us,
                     static_cast<unsigned long long>(budget.deadline_ns / 1000u), how);
    }
    std::fflush(stderr);
}

}  // namespace

PluginHost::PluginHost() : executor_(queue_) {}

void PluginHost::setPluginRoot(const std::string& root) { plugin_root_override_ = root; }

// `unique_ptr<GuestEngineRead>` 的析构要完整类型 ⇒ 定义放这里（见头注）。
PluginHost::~PluginHost() {
    // ★ 卸载 = Run 收口的一条路径 ⇒ 先撤本 owner 的 hook（未还原的写按 CAS 结算）。
    releaseRunHooks();
    // ★ Phase 2b：索引是**非拥有**指针（`instr_hook` 侧只存 `const ScriptIndex*`）⇒ 析构必须交还，
    //   ⛔ 不留悬垂指针。`instrHookClearScriptIndex` 只在当前指针 == 本对象的 `&script_index_` 时清
    //   （`plugin-runtime` 会反复建 / 拆 host，旧 host 的析构不许把新 host 的索引清掉）。
    lift::instrHookClearScriptIndex(&script_index_);
    // ★ `setCallHost` 是**非拥有**指针 ⇒ 析构时先撤掉（⛔ 不把悬垂的 `this` 留给脚本对象）。
    if (script_ != nullptr) script_->setCallHost(nullptr);
}

bool PluginHost::initFromFiles(const std::vector<std::string>& paths, const Params& params,
                               const ui::UiHostOps* host_ops, std::string* err,
                               const std::string& exe_dir) {
    params_ = params;
    host_ops_ = host_ops;

    // ---- ① 内置 `settings` module（最先求值；插件 `import "./settings.ts"` 时 JS 去重）----
    const std::string settings_path = findBuiltinSettingsPath(plugin_root_override_, exe_dir);
    if (settings_path.empty()) {
        if (err != nullptr) {
            *err = "找不到内置 settings module（候选：<distRoot>/resources/plugins/settings.ts、"
                   "<exeDir>/scripts/plugins/settings.ts、LIFT_PLUGIN_DIR/settings.ts）";
        }
        return false;
    }
    std::vector<lift::ui::PluginSource> sources;
    // ★ 2026-11-28（插件布局 v2）：**plugin 根** = 内置 settings 所在目录（显式 `resources/plugins` /
    //   `<exeDir>/scripts/plugins` / `LIFT_PLUGIN_DIR`）。QJS 相对 import 的允许边界 = 这个根
    //   ⇒ `routes/` 里的路由入口可以 `import "../lib/…"`；越出根本仍被拒。
    const std::string plugin_root = hostDirName(settings_path);
    {
        std::string source;
        if (!readHostSource(settings_path, &source)) {
            if (err != nullptr) *err = settings_path + ": 读不到内置 settings module";
            return false;
        }
        sources.push_back({settings_path, std::move(source), /*builtin=*/true, plugin_root});
    }

    // ---- ② 显式 entry：canonical realpath 去重（**只有显式重复才 warn**；依赖重复是正常的）----
    std::set<std::string> seen;
    seen.insert(settings_path);
    for (const std::string& raw : paths) {
        std::string canonical = raw;
        if (!canonicalHostPath(raw, &canonical)) canonical = raw;
        if (!seen.insert(canonical).second) {
            std::fprintf(stderr,
                         "amayui-cli: --plugin 重复（canonical realpath 相同：`%s`）⇒ warn + 跳过\n",
                         canonical.c_str());
            std::fflush(stderr);
            continue;
        }
        std::string source;
        if (!readHostSource(canonical, &source)) {
            if (err != nullptr) *err = raw + ": 读不到插件文件";
            return false;
        }
        // ★ entry 在 plugin 根下（`routes/x.ts` / 根上的 `x.ts`）⇒ 边界 = 整个根；
        //   外部路径（夹具 / 用户自己的目录）保持"自己的目录"兜底（⛔ 不把根外的文件当根内）。
        const std::string entry_root =
            hostPathWithinRoot(canonical, plugin_root) ? plugin_root : std::string();
        sources.push_back({canonical, std::move(source), /*builtin=*/false, entry_root});
    }
    if (sources.size() <= 1) {
        if (err != nullptr) *err = "没有可装载的 --plugin entry";
        return false;
    }
    origin_ = sources[1].path;
    name_ = pluginNameFromPath(sources[1].path);

    lift::ui::PluginLoadOptions opts;
    opts.origin = origin_;
    opts.params = &params_;
    opts.plugin_root = plugin_root;
    // ★ per-plugin profile：装载期定值（`setPluginProfile` 必须在 `initFromFiles` 之前调）。
    opts.plugin_profile = plugin_profile_;
    std::string load_err;
    script_ = lift::ui::makeQuickJsPlugin(sources, opts, &load_err);
    if (script_ == nullptr) {
        if (err != nullptr) *err = load_err.empty() ? (origin_ + ": 插件装载失败") : load_err;
        return false;
    }
    // ★ config / draw 的宿主来路（非拥有；生命周期 = 本对象 > 脚本）。
    script_->setCallHost(this);
    return true;
}

bool PluginHost::initFromFile(const std::string& path, const Params& params,
                              const ui::UiHostOps* host_ops, std::string* err) {
    return initFromFiles({path}, params, host_ops, err);
}

bool PluginHost::initFromSource(const std::string& source, const std::string& origin,
                                const Params& params, const ui::UiHostOps* host_ops,
                                std::string* err) {
    params_ = params;
    host_ops_ = host_ops;
    const std::string settings_path = findBuiltinSettingsPath(plugin_root_override_, {});
    if (settings_path.empty()) {
        if (err != nullptr) {
            *err = "找不到内置 settings module（查 LIFT_PLUGIN_DIR/settings.ts）";
        }
        return false;
    }
    std::string settings_source;
    if (!readHostSource(settings_path, &settings_source)) {
        if (err != nullptr) *err = settings_path + ": 读不到内置 settings module";
        return false;
    }
    std::vector<lift::ui::PluginSource> sources;
    sources.push_back({settings_path, std::move(settings_source), /*builtin=*/true,
                       hostDirName(settings_path)});
    sources.push_back({origin, source, /*builtin=*/false, std::string()});
    origin_ = origin;
    name_ = pluginNameFromPath(origin);
    lift::ui::PluginLoadOptions opts;
    opts.origin = origin_;
    opts.params = &params_;
    // ★ per-plugin profile：与 `initFromFiles` 同一条（开关在装载之前定）。
    opts.plugin_profile = plugin_profile_;
    std::string load_err;
    script_ = lift::ui::makeQuickJsPlugin(sources, opts, &load_err);
    if (script_ == nullptr) {
        if (err != nullptr) *err = load_err.empty() ? (origin_ + ": 插件装载失败") : load_err;
        return false;
    }
    script_->setCallHost(this);
    return true;
}

void PluginHost::setFont(lift::FontEngine* font) {
    if (script_ != nullptr) script_->setFont(font);
}

void PluginHost::attachMemory(lift::GuestMemory& mem, lift::GuestHeap* heap) {
    // ★ 两条都是**非拥有**引用：`mem` / `heap` 归宿主。
    edit_ = std::make_unique<GuestEditSink>(mem, heap);  // Edit：立即写（⛔ 不排队）；heap 供 string 写
    read_ = std::make_unique<GuestEngineRead>(mem);      // EngineRead：同步只读（⛔ 不暂停）
}

bool PluginHost::attachAppData(const std::string& appdata_dir, const std::string& install_dir,
                               std::string* err) {
    return appdata_.attach(appdata_dir, install_dir, err);
}

// `ctx.mountScriptBins`：合成 zone-6 AAI/ALF 并挂到 guest 根（virtual / shadow 两个后端）。
// ★ 只在 `start()` 的 Run 回调里被 JS 调到（`script_quickjs.cpp` 有门）；这里只做能力检查。
// ★ **累积语义**：同一进程里多次 mount 共享同一份 `APPEND06`（引擎 boot 时枚举一次 ⇒ 之后追加的
//   条目根本不会被看见，但**已有条目**必须继续有效）。⇒ 每次都用"累积表"重合成；id 的底数 = 之前
//   已挂条数。单次 mount 的行为与以前逐字相同（底数 0）。
bool PluginHost::mountScriptBins(const std::vector<lift::ui::PluginScriptBin>& bins,
                                 const std::string& backend, std::vector<std::uint32_t>* ids,
                                 std::string* error) {
    if (ids != nullptr) ids->clear();
    // ★ 复审 F1（执行器）：mount 只允许在 `start()` 期。`begun_` 在 `startAll` 末尾才置 true，
    //   所以"start 里的同步段 / 第一个 await 之前"仍放行；`ctx.task` 的**异步续段**（startAll 之后）
    //   一律拒绝 —— 那时引擎已经枚举完 `*.AAI`，晚挂的条目**永远不可能被引擎看见**（静默失效），
    //   这正是 Phase 2a 要消灭的形态。索引同时在 `startAll` 末尾 `freeze()`，即使有人绕过这里
    //   也改不动 `name → id`。
    if (begun_) {
        if (error != nullptr) {
            *error =
                "mountScriptBins 只允许在 start(ctx) 里调用（startAll 已结束；运行期挂载的条目"
                "引擎 boot 时枚举不到 ⇒ 永远不可能命中）";
        }
        return false;
    }
    if (vfs_ == nullptr) {
        if (error != nullptr) *error = "VFS 未接线（宿主没有 attachVfs）";
        return false;
    }
    lift::plugin::ScriptBinBackend parsed = lift::plugin::ScriptBinBackend::Auto;
    std::string why;
    if (!lift::plugin::parseScriptBinBackend(backend, &parsed, &why)) {
        if (error != nullptr) *error = why;
        return false;
    }
    const std::size_t base = script_bins_.size();
    std::vector<lift::ui::PluginScriptBin> combined = script_bins_;
    combined.insert(combined.end(), bins.begin(), bins.end());
    const bool ok = lift::plugin::mountScriptBins(*vfs_, appdata_.path(), combined, parsed, ids, &why);
    if (!ok) {
        if (error != nullptr) *error = why;
        return false;
    }
    script_bins_ = std::move(combined);
    script_bin_backend_ = backend;
    // 返回给 JS 的 id 只含**本次**新增的条目（底数 = 之前已挂条数）。
    if (ids != nullptr) {
        ids->clear();
        for (std::size_t i = base; i < script_bins_.size(); ++i) {
            ids->push_back(0x06000000u | static_cast<std::uint32_t>(i));
        }
    }
    // ★ Phase 2a：把 zone-6 条目**同步**加进启动索引（`start()` 期；之后不再变）。
    //   名字 = `$6$<name>`，与引擎从合成 AAI 的 TOC 拿到的名字逐字节相同（`plugin_script_bins.cpp`）；
    //   另登记一个**裸名别名**，让插件可以直接写 `ctx.at({script:"HUD.BIN"})`（同名冲突时根优先：
    //   `addAlias` 不覆盖已存在的名字）。
    if (script_index_ready_) {
        for (std::size_t i = base; i < script_bins_.size(); ++i) {
            const std::uint32_t id = 0x06000000u | static_cast<std::uint32_t>(i);
            const std::string engine_name = "$6$" + script_bins_[i].name;
            (void)script_index_.add(6u, static_cast<std::uint32_t>(i), engine_name);
            (void)script_index_.addAlias(script_bins_[i].name, id);
        }
    }
    // 一行可见读数（mount 成功 = 引擎 boot 枚举前的最新状态）。
    std::fprintf(stderr, "[plugin] mountScriptBins backend=%s files=%zu ids=", backend.empty() ? "auto" : backend.c_str(),
                 script_bins_.size());
    for (std::size_t i = base; ids != nullptr && i < script_bins_.size(); ++i) {
        std::fprintf(stderr, "%s0x%08X", i == base ? "" : ",", 0x06000000u | static_cast<std::uint32_t>(i));
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    return true;
}

// `ctx.mountScriptFiles`：**宿主读分发文件**再走 `mountScriptBins` 的同一条合成 / 挂载链。
// ★ 产品路径只走这一条：插件交 `{name, path}`，BIN 字节在分发时由 `node tools/plugin-bins.mjs`
//   从 `scripts/plugin-bins/*.asm.txt` 汇编出来（⛔ 不在运行期用 `lib/bin-builder.ts` 拼）。
// ★ 解析根（按序）：① `<distRoot>/plugin-bins`（开发树 / 宿主显式根）
//   ② `<插件模块目录>/bins`（发行树 `resources/plugins/bins`；显式 `setPluginRoot` 优先，否则编译期
//   `LIFT_PLUGIN_DIR/bins`，即源码树 `scripts/plugins/bins`）。
// ★ 累积语义 / id 空间与 `mountScriptBins` **共用**（交给它做），⛔ 不另开一张表。
bool PluginHost::mountScriptFiles(const std::vector<lift::ui::PluginScriptFile>& files,
                                  const std::string& backend, std::vector<std::uint32_t>* ids,
                                  std::string* error) {
    if (ids != nullptr) ids->clear();
    // ★ 复审 F1（同 `mountScriptBins`）：先判"还在 start 期"，再读文件（晚挂一律拒绝）。
    if (begun_) {
        if (error != nullptr) {
            *error =
                "mountScriptFiles 只允许在 start(ctx) 里调用（startAll 已结束；运行期挂载的条目"
                "引擎 boot 时枚举不到 ⇒ 永远不可能命中）";
        }
        return false;
    }
    if (files.empty()) {
        if (error != nullptr) *error = "files 为空";
        return false;
    }
    if (files.size() > 64) {
        if (error != nullptr) *error = "最多 64 个脚本文件（收到 " + std::to_string(files.size()) + "）";
        return false;
    }
    std::vector<std::string> roots;
    if (!script_file_root_.empty()) roots.push_back(script_file_root_);
    if (!plugin_root_override_.empty()) roots.push_back(lift::plugin::joinRootBins(plugin_root_override_));
#ifdef LIFT_PLUGIN_DIR
    roots.push_back(lift::plugin::joinRootBins(LIFT_PLUGIN_DIR));
#endif
    std::vector<lift::ui::PluginScriptBin> bins;
    bins.reserve(files.size());
    for (const lift::ui::PluginScriptFile& file : files) {
        lift::ui::PluginScriptBin bin;
        bin.name = file.name;
        std::string why;
        if (!lift::plugin::readScriptFileBytes(roots, file.path, lift::plugin::kMaxScriptFileBytes,
                                               &bin.bytes, &why)) {
            if (error != nullptr) *error = "读脚本文件失败（" + file.name + "）：" + why;
            return false;
        }
        // 一行可见读数：哪个文件被读了、多大（`mountScriptBins` 随后再打 id 行）。
        std::fprintf(stderr, "[plugin] mountScriptFiles %s path=%s bytes=%zu\n", file.name.c_str(),
                     file.path.c_str(), bin.bytes.size());
        bins.push_back(std::move(bin));
    }
    std::fflush(stderr);
    return mountScriptBins(bins, backend, ids, error);
}

// `ctx.updateScriptBin`：运行期把某个已挂 BIN 的字节换成**等长**的新内容。
// ★ 为什么等长是硬条件：引擎 boot 时已把 `(offset, len)` 抄进自己的文件表（`0x401100` 写槽）；
//   `call-script` 每次重开 ALF 读字节，但**偏移/长度用的是 boot 时那份** ⇒ 长度一变，后面条目的
//   偏移全错（静默读到别的条目）。这里先判后写，不满足就不动 VFS。
bool PluginHost::updateScriptBin(std::uint32_t id, const std::vector<std::uint8_t>& bytes,
                                 std::string* error) {
    if (vfs_ == nullptr) {
        if (error != nullptr) *error = "VFS 未接线（宿主没有 attachVfs）";
        return false;
    }
    const std::uint32_t zone = id >> 24;
    const std::uint32_t index = id & 0x00FFFFFFu;
    if (zone != 6u) {
        if (error != nullptr) *error = "id 的区号不是 6（只支持 mountScriptBins 发的 0x06xxxxxx）";
        return false;
    }
    if (index >= script_bins_.size()) {
        if (error != nullptr) *error = "id 不在本进程 mountScriptBins 返回的集合里";
        return false;
    }
    if (bytes.empty()) {
        if (error != nullptr) *error = "bytes 为空";
        return false;
    }
    const std::size_t want = script_bins_[index].bytes.size();
    if (bytes.size() != want) {
        if (error != nullptr) {
            *error = "要求等长替换（挂载时 " + std::to_string(want) + " B，收到 " +
                     std::to_string(bytes.size()) + " B）：长度变 ⇒ ALF 偏移失效";
        }
        return false;
    }
    std::vector<std::uint8_t> saved = script_bins_[index].bytes;
    script_bins_[index].bytes = bytes;
    lift::plugin::ScriptBinBackend backend = lift::plugin::ScriptBinBackend::Auto;
    std::string why;
    if (!lift::plugin::parseScriptBinBackend(script_bin_backend_, &backend, &why)) {
        script_bins_[index].bytes = std::move(saved);
        if (error != nullptr) *error = why;
        return false;
    }
    std::vector<std::uint32_t> ignored;
    if (!lift::plugin::mountScriptBins(*vfs_, appdata_.path(), script_bins_, backend, &ignored, &why)) {
        script_bins_[index].bytes = std::move(saved);  // 失败 ⇒ 恢复（VFS 没被改到一半）
        if (error != nullptr) *error = why;
        return false;
    }
    return true;
}

bool PluginHost::attachConfig(std::string* err) { return cfg().attach(appdata_.path(), err); }

bool PluginHost::applyConfigOverlay(const std::map<std::string, ConfigValue>& domains,
                                    std::string* err) {
    return cfg().applyOverlay(domains, err);
}

// =====================================================================================
// C1a · `syncSettingsSchema`：装载后把声明式 schema 写进保留域
// =====================================================================================
void PluginHost::syncSettingsSchema() {
    if (script_ == nullptr) return;
    const std::vector<ui::PluginFacet> facets = script_->facets();

    // ---- ① 归一 warning **先**打（含被整条丢弃的 spec）----
    // ★ 必须在 `available()` 早退**之前**：否则 install 档下坏声明永远无声。
    for (std::size_t i = 0; i < facets.size(); ++i) {
        const ui::PluginSettingsSpec* spec = script_->settingsSpec(i);
        if (spec == nullptr) continue;
        for (const std::string& warning : spec->warnings) {
            warnSettings(facets[i].name, warning);
        }
    }

    // ---- ② 没有 appdata ⇒ **静默**（install 档是常态；⛔ 不把默认档变成每插件一条 warn）----
    if (!available()) return;

    // 一次快照（`all()` 已合并 `--plugin-param` 覆盖层）。★ 已知边角（C1a 不修）：若覆盖层恰好写了
    // `settings.schema`，比较看到的是覆盖值、`set` 写的是基座 ⇒ 每次 sync 可能重写一次。
    ConfigValue snapshot = cfg().all(kSettingsSchemaDomain);
    bool wrote = false;
    for (std::size_t i = 0; i < facets.size(); ++i) {
        const ui::PluginSettingsSpec* spec = script_->settingsSpec(i);
        // nullptr = 没有声明；空 domain = 整条被丢弃（warning 已在 ① 打过）。
        if (spec == nullptr || spec->domain.empty()) continue;
        // 域形状只有 `PluginConfig::checkDomain` 一份真源（不在 QJS TU 里复刻正则）。
        std::string why;
        if (!checkDomain(spec->domain, &why)) {
            warnSettings(facets[i].name,
                         "丢弃设置域 `" + spec->domain + "`：" + (why.empty() ? "域 id 非法" : why));
            continue;
        }
        const ConfigValue next = buildSettingsNode(*spec);
        if (sameSettingsSchema(configMember(snapshot, spec->domain), next)) continue;

        ConfigReceipt receipt;
        std::string set_why;
        if (!cfg().set(kSettingsSchemaDomain, spec->domain, next, &receipt, &set_why)) {
            warnSettings(facets[i].name, "写 `" + std::string(kSettingsSchemaDomain) + "." +
                                             spec->domain + "` 被拒：" +
                                             (set_why.empty() ? "校验失败" : set_why));
            continue;
        }
        if (!receipt.applied) {
            const char* code = receipt.code != nullptr ? receipt.code : "not_applied";
            // `no_appdata` 静默（上面的 `available()` 已挡住；这里再兜一次）。
            if (std::strcmp(code, "no_appdata") != 0) {
                warnSettings(facets[i].name, "`" + std::string(kSettingsSchemaDomain) + "." +
                                                 spec->domain + "` 没写进去（" + code + "）");
            }
            continue;
        }
        // 已写进内存：更新本地快照（同域的后一个声明按新值比较），最后统一 flush 一次。
        setConfigMember(snapshot, spec->domain, next);
        wrote = true;
    }
    if (!wrote) return;

    // ---- ③ 只有写过才 flush（settings-only 插件没有回调替它 flush）----
    std::string flush_warn;
    cfg().flushIfDirty(&flush_warn);
    if (!flush_warn.empty()) {
        std::fprintf(stderr, "[plugin] settings: %s\n", oneLine(flush_warn).c_str());
        std::fflush(stderr);
    }
}

bool PluginHost::attachPatchIndex(const std::string& dir, std::string* err) {
    return patch_.attach(dir, err);
}

// =====================================================================================
// ReadPointObserver（唯一入口）
// =====================================================================================
void PluginHost::onReadPoint(WindowManager& wm, InputPoint point) {
    if (script_ == nullptr) return;
    current_wm_ = &wm;
    // ① executor：全部注册项共享**一个**队列 / executor（用户口径 10）。
    executor_.atPoint(wm, point);
    // ★ async 泵（**没有独立 timer**）。位置有意：`runClosed()` 判断**之前** ——
    //   泵可能在**本读点**把最后一个 task settle 掉 / 把 once 超时处理掉 ⇒ 同一个读点就要能收口。
    //   ★ 已经到终态时**不再**跑用户 JS（Run 已收口；残余 job 交给 `Impl::shutdown` 的兜底 drain）。
    if (!runTerminal()) script_->pump(*this, budget_);
    // 收口判定（start 已在 `startAll` 里跑完）。
    if (runClosed()) releaseRunHooks();
    if (failed_ || quit_requested_ || exit_requested_) releaseRunInput();
}

void PluginHost::releaseRunHooks() {
    // ★ 一个 host ⇒ 一个 owner（`kOwner` 是 Run 级的账；⛔ 不再有进程级单调序号）。
    lift::instrHookReleaseOwner(kOwner);
    // ★ Run 收口也丢掉**不再推进**的脚本侧异步工作（`ctx.delay` / `waitAny` 的账）。
    if (script_ != nullptr) script_->onRunClosed();
}

bool PluginHost::hasPendingWork() const {
    return script_ != nullptr && script_->hasPendingWork();
}

bool PluginHost::runClosed() const {
    return runTerminal() || (begun_ && !hasPendingWork());
}

// =====================================================================================
// start（加载完成后，按注册顺序逐个）
// =====================================================================================
// Phase 2a：启动期脚本索引（`core/script_index.h`）—— **只建一次**，在任何 `start()` 之前。
// ★ 为什么在这里而不是 `attachVfs`：`attachVfs` 是 inline setter（不能失败 / 不能打日志），而索引
//   的失败必须**响亮**（否则 `ctx.at` 的名字全变 `unknown_script`，看起来像插件写错了）。
// ★ 为什么不用 `runStartOne`：`start` 回调有 2 ms JS / 20 ms 宿主的安全网；解析 446 KB 的 LZSS
//   目录区 + 2.5 万条名字会把第一个插件的 start 预算打爆（那会变成"插件装载失败"）。
// ★ `vfs_ == nullptr`（纯夹具）⇒ 不建、不报，注册期保持旧的按名字匹配（`script_index_ready_` 为 false）。
void PluginHost::ensureScriptIndex() {
    if (script_index_built_) return;
    script_index_built_ = true;
    if (vfs_ == nullptr) return;
    lift::ScriptIndexStats stats;
    std::string why;
    if (!lift::buildScriptIndex(*vfs_, &script_index_, &stats, &why)) {
        script_index_ready_ = false;
        std::fprintf(stderr, "plugin-index: 不可用（%s）⇒ ctx.at / ctx.once 退回按名字匹配\n",
                     oneLine(why).c_str());
        std::fflush(stderr);
        return;
    }
    script_index_ready_ = true;
    // ★ Phase 2b（§3.1 / §6.2）：索引可用 ⇒ 交给 `instr_hook`（命中物化时 `nameOf(id)`，0 次 guest 读）。
    //   索引不可用 / 没有 VFS ⇒ **不设**：条目保持 `kNoScriptId` ⇒ `gate.index_untrusted` ⇒ 慢路径。
    lift::instrHookSetScriptIndex(&script_index_);
    // ★ 一次性读数（⛔ 不每帧 / 不每插件；AGENTS §12.8-3 的"一次性 readout 不许收"）。
    //   `named` = **有名字**的条目数（坏 CP932 / 空名 = 在这里少掉；S5 未取证只建 id→name，仍计入）；
    //   `skipped` = 被跳过的 S4AI 合成件个数（旧影子 `APPEND06.AAI`）—— 两者都是"索引没坏但少了
    //   东西"的唯一可见面。
    std::fprintf(stderr, "plugin-index: root=%u appends=%u entries=%u named=%u skipped=%u\n",
                 static_cast<unsigned>(stats.root_entries), static_cast<unsigned>(stats.append_files),
                 static_cast<unsigned>(stats.entries), static_cast<unsigned>(stats.named),
                 static_cast<unsigned>(stats.synthetic_skipped));
    for (const std::string& warning : stats.warnings) {
        std::fprintf(stderr, "plugin-index: warn: %s\n", oneLine(warning).c_str());
    }
    std::fflush(stderr);
}

bool PluginHost::startAll(std::string* err) {
    if (script_ == nullptr) {
        if (err != nullptr) *err = "quickjs: 插件已 shutdown";
        return false;
    }
    if (begun_) return true;
    // ★ Phase 2a：索引在**第一个 start 之前**就绪（`ctx.at` 在 start 里就会被调用，且要求
    //   "名字打错 ⇒ 注册失败"）。`start()` 期间的 `mountScriptBins` 追加 zone-6 条目。
    ensureScriptIndex();
    const std::vector<ui::PluginFacet> facets = script_->facets();
    for (std::size_t i = 0; i < facets.size(); ++i) {
        if (!facets[i].has_start) continue;
        if (!runStartOne(i, err)) {
            // ★ 加载期失败：记下原因 + 撤掉已经装上的 hook / 异步账（调用方 exit 2；⛔ 不带着半套状态启动）。
            markFailed(err != nullptr && !err->empty() ? *err : std::string("plugin start failed"));
            return false;
        }
    }
    // ★ 复审 F1：`start` 期结束 ⇒ 索引**冻结**（此后 `add` / `addAlias` 一律 false；mount 另由
    //   `begun_` 门拒绝）。这是"`startAll` 之后索引不再变"的执行器，Phase 2b 的 `nameOf` 热路径
    //   持有的 `const char*` 依赖它。
    script_index_.freeze();
    begun_ = true;
    if (runClosed()) releaseRunHooks();
    // ★ `start` 里 `ctx.fail` / `ctx.quit` / `ctx.exit` 是终态异常 ⇒ 已 staged 的 input 不许落地。
    if (failed_ || quit_requested_ || exit_requested_) releaseRunInput();
    return true;
}

bool PluginHost::runStartOne(std::size_t index, std::string* err) {
    const std::vector<ui::PluginFacet> facets = script_->facets();
    if (index >= facets.size()) {
        if (err != nullptr) *err = "quickjs: 注册项不存在";
        return false;
    }
    // ★ `callbacks()` 是历史诊断：只数**用户插件**（内置 `settings` 的 start 是自动依赖）。
    if (!facets[index].builtin) ++callbacks_;
    const std::uint64_t host_start_ns = pluginNowNs();
    lift::plugin::CallbackDiag& diag = lift::plugin::callbackDiag();
    diag = lift::plugin::CallbackDiag{};
    in_callback_ = true;
    std::string call_err;
    const Budget budget = budget_;
    bool ok = script_->startOne(*this, budget, index, &call_err);
    // ★ `ctx.config` 的持久化：**每个回调末** flush 一次（只写脏数据；原子替换）。
    {
        std::string flush_warn;
        cfg().flushIfDirty(&flush_warn);
        if (!flush_warn.empty()) log("warn", flush_warn);
    }
    const std::uint64_t host_end_ns = pluginNowNs();
    diag.host_ns = host_end_ns >= host_start_ns ? host_end_ns - host_start_ns : 0;
    // 判据（2026-11-21 收窄）：2 ms 只罩用户 JS 本体，且用 CPU 钟；宿主段另有 20 ms 安全网。
    const bool js_late = budget.deadline_ns != 0 && diag.js_cpu_ns >= budget.deadline_ns;
    const bool host_late =
        budget.deadline_ns != 0 && diag.host_ns >= lift::plugin::hostSafetyNetNs(budget);
    if (ok && (js_late || host_late)) {
        ok = false;
        call_err = callbackBudgetReason("start", std::string(), /*host=*/host_late && !js_late);
    }
    emitCallbackDiag(diag, "start", ok, budget);
    in_callback_ = false;
    if (!ok) {
        const std::string why =
            !call_err.empty() ? call_err
                              : (script_->overran() ? "plugin: 回调超出预算（deadline / op_limit）"
                                                    : "plugin: 回调失败");
        const std::string display = "plugin '" + facets[index].name + "' 的 start 失败：" + why;
        if (err != nullptr) *err = display;
        // ★ 加载期 start 失败 ⇒ 调用方 exit 2（⛔ 强行启动）。`fail_reason_` 保留**原始** why
        //   （诊断 / 既有用例读它；不要被前缀污染）。
        markFailed(why);
        report("start failed", display);
        return false;
    }
    return true;
}

void PluginHost::markFailed(const std::string& reason) {
    failed_ = true;
    if (fail_reason_.empty()) fail_reason_ = reason;
    releaseRunHooks();
}

void PluginHost::report(const char* what, const std::string& text) {
    const std::string& active = script_ != nullptr ? script_->activeName() : name_;
    const std::string& who = active.empty() ? name_ : active;
    std::fprintf(stderr, "[plugin %s] %s: %s\n", who.c_str(), what != nullptr ? what : "error",
                 oneLine(text).c_str());
    std::fflush(stderr);
}

// =====================================================================================
// PluginCallHost：Edit / Input / Read / tick patch / at 注册
// =====================================================================================
bool PluginHost::editGlobalSet(lift::GlobalKind kind, std::uint32_t id, const lift::GlobalValue& value,
                              const char** code) {
    if (edit_ == nullptr) {
        if (code != nullptr) *code = "not_wired";
        return false;
    }
    const Receipt receipt = edit_->globalSet(kind, id, value);
    if (code != nullptr) *code = receipt.code;
    if (!receipt.accepted) {
        // 合同 §4.3 490：失败 ⇒ receipt + **一行**（⛔ 不让核心 `exit 5`）。有界 ⇒ 不刷屏。
        log("error", std::string("ctx.edit.global.set 失败：") +
                          (receipt.code != nullptr ? receipt.code : "unknown"));
    }
    return receipt.accepted;
}

bool PluginHost::editLocalSet(std::uint32_t index, std::uint32_t value, const char** code) {
    // ★ **直接**走 `instr_hook`：local 写需要"当前帧"（`probe_frame`），而 `EditSink` 只持
    //   `GuestMemory`（它服务跨帧的全局 / 控制点写）。窗口 / 地址算术 / 回执词表只有一份。
    const char* why = nullptr;
    const bool ok = lift::instrHookEditLocal(index, value, &why);
    if (code != nullptr) *code = why;
    // ★ 不 log 成功 / 失败（tick 每拍都可能调用）；失败由 JS 回执 `code` 带走。
    return ok;
}

std::uint32_t PluginHost::instrHookAddWhere(const lift::InstrHookWhere& where, lift::InstrHookKind kind,
                                            const char** err) {
    const char* kind_name = kind == lift::InstrHookKind::Sub ? "ctx.at " : "ctx.once ";
    // ★ Phase 2a：`where.script` 在**登记期**解析成启动索引里的统一文件 id。
    //   · 索引可用 + 名字不在 ⇒ `unknown_script`（JS 侧 TypeError；⛔ 不装一条永不命中的订阅）；
    //   · 索引不可用（没有 VFS 的纯夹具 / 根读不出）⇒ 留 `script_id == kNoScriptId`，走旧的按名字
    //     匹配（这条**不是静默**：根读不出时 `ensureScriptIndex` 已打一行 `plugin-index: 不可用`）。
    //   · 解析结果是 0（根 id = `SYSTEM4.BIN`，**合法**）⇒ 保留 0，照常按整数比较
    //     （⛔ 不要把 0 当"未解析"的哨兵 —— 那会静默退化成 name-only / 慢路径）。
    lift::InstrHookWhere resolved = where;
    if (resolved.script_id == lift::kNoScriptId && !resolved.script.empty() && script_index_ready_) {
        std::uint32_t script_id = lift::kNoScriptId;
        if (!script_index_.findId(resolved.script, &script_id)) {
            if (err != nullptr) *err = "unknown_script";
            report(kind == lift::InstrHookKind::Sub ? "ctx.at" : "ctx.once",
                   "脚本 \"" + resolved.script +
                       "\" 不在启动索引里（SYS4INI.BIN / APPEND*.AAI / mount 的文件表里没有这个名字；"
                       "⛔ 装一条永不命中的订阅没有意义）");
            return 0;
        }
        resolved.script_id = script_id;
    }
    const char* why = nullptr;
    const std::uint32_t handle = lift::instrHookAddEx(kOwner, resolved, kind, &why);
    if (err != nullptr) *err = why;
    if (handle == 0) {
        // ★ `no_injection` 不是用户输入错，而是**这一趟构建没有注入站点**
        //   （`--no-s7` / 闭包没覆盖脚本派发 EA）⇒ 订阅永不命中。这条必须**响亮**。
        if (why != nullptr && std::strcmp(why, "no_injection") == 0) {
            report("ctx.at 不可用",
                   "no_injection：本构建在脚本派发点没有注入 lift_instr_hook"
                   "（--no-s7 或闭包没覆盖派发 EA）⇒ ctx.at / ctx.once 永不命中");
        } else {
            log("error", std::string(kind_name) + "失败：" + (why != nullptr ? why : "unknown"));
        }
        return 0;
    }
    // ★ 注册日志里带上解析出来的 id（Phase 2a 的可见证据：名字 → id 是**登记期**完成的）。
    std::string desc = describeInstrWhere(resolved);
    if (resolved.script_id != lift::kNoScriptId) {  // 根 id 0 也是合法 id，照样打印
        char id_hex[24];
        std::snprintf(id_hex, sizeof(id_hex), " id=0x%08X", resolved.script_id);
        desc += id_hex;
    }
    log("info", std::string(kind_name) + desc + " handle=" + std::to_string(handle));
    return handle;
}

bool PluginHost::instrHookScriptlet(std::uint32_t handle, const std::vector<lift::ScriptletOp>& ops,
                                    const char** err) {
    const char* why = nullptr;
    const bool ok = lift::instrHookScriptlet(handle, ops.data(), ops.size(), &why);
    if (err != nullptr) *err = why;
    return ok;
}

bool PluginHost::instrHookScriptletImage(std::uint32_t handle, const std::uint8_t* bytes,
                                         std::size_t len, const lift::ScriptletImageParam& param,
                                         const char** err) {
    const char* why = nullptr;
    const bool ok = lift::instrHookScriptletImage(handle, bytes, len, param, &why);
    if (err != nullptr) *err = why;
    return ok;
}

bool PluginHost::instrHookRemove(std::uint32_t handle) { return lift::instrHookRemove(handle); }
std::vector<lift::InstrHookStatus> PluginHost::instrHookList() { return lift::instrHookList(); }

void PluginHost::instrHookClear() { lift::instrHookClear(); }

Receipt PluginHost::submitIntent(IntentKind kind, int x, int y, MouseButton button) {
    Receipt receipt;
    // ★ `Tick.input` 在回调之外调用 ⇒ 用成员队列（与回调里是**同一条**）。
    Intent intent;
    intent.kind = kind;
    intent.cls = IntentClass::GuestWrite;
    intent.origin = Origin::QjsControl;  // 归因：这是插件回调提的（trace / 对账）
    intent.owner = kOwner;
    intent.x = x;
    intent.y = y;
    intent.button = button;
    return queue_.submit(intent);
}

Receipt PluginHost::inputClick(int x, int y, MouseButton button) {
    return submitIntent(IntentKind::Click, x, y, button);
}
Receipt PluginHost::inputMove(int x, int y) {
    return submitIntent(IntentKind::Move, x, y, MouseButton::Left);
}
Receipt PluginHost::inputDown(MouseButton button) {
    return submitIntent(IntentKind::MouseDown, 0, 0, button);
}
Receipt PluginHost::inputUp(MouseButton button) {
    return submitIntent(IntentKind::MouseUp, 0, 0, button);
}

ui::PluginInputState PluginHost::inputStatus(std::uint64_t id) {
    switch (queue_.status(id)) {
        case IntentQueue::Status::Queued:
            return ui::PluginInputState::Queued;
        case IntentQueue::Status::Applied:
            return ui::PluginInputState::Applied;
        case IntentQueue::Status::Dropped:
            return ui::PluginInputState::Failed;  // d.ts 的四态没有 "dropped"
        case IntentQueue::Status::Unknown:
            return ui::PluginInputState::Unknown;
    }
    return ui::PluginInputState::Unknown;
}

bool PluginHost::readGlobal(lift::GlobalKind kind, std::uint32_t id, lift::GlobalValue* out,
                            const char** code) {
    if (read_ == nullptr) {
        if (code != nullptr) *code = "not_wired";
        return false;
    }
    GlobalError err = GlobalError::None;
    const bool ok = read_->globalGet(kind, id, out, &err);
    if (code != nullptr) *code = ok ? nullptr : lift::globalErrorName(err);
    return ok;
}

bool PluginHost::readLocal(const lift::InstrLocalView& view, lift::InstrLocalKind kind,
                           std::uint32_t index, std::uint32_t* out) {
    return read_ != nullptr && read_->readLocal(view, kind, index, out);
}

// =====================================================================================
// 观测 / 归因
// =====================================================================================
void PluginHost::log(const char* level, const std::string& message) {
    // ★ 归属 = 正在执行的注册项；入口外（once / task 的 continuation）没有单一归属 ⇒ 打通用
    //   `[plugin]`（⛔ 不拿第一个 entry 的名字冒充）。
    static const std::string kGeneric = "plugin";
    const std::string& active = script_ != nullptr ? script_->activeName() : kGeneric;
    const std::string& who = active.empty() ? kGeneric : active;
    // ★ 有界 + 一行一条 + 连续重复去重（合同 §4.10；⛔ 不每读点刷屏）。
    if (log_lines_ >= kLogLineLimit) {
        if (log_lines_ == kLogLineLimit) {
            ++log_lines_;
            std::fprintf(stderr, "[plugin %s] log: 已达上限 %llu 行（后续丢弃）\n", who.c_str(),
                         static_cast<unsigned long long>(kLogLineLimit));
            std::fflush(stderr);
        }
        return;
    }
    if (!message.empty() && message == last_log_) return;
    last_log_ = message;
    last_line_ = message;
    last_level_ = level != nullptr ? level : "info";
    ++log_lines_;
    std::fprintf(stderr, "[plugin %s] %s: %s\n", who.c_str(), level != nullptr ? level : "info",
                 oneLine(message).c_str());
    std::fflush(stderr);
}

bool PluginHost::profileBegin(const std::string& label, std::string* err) {
    if (host_ops_ == nullptr || host_ops_->profile_begin == nullptr) {
        if (err != nullptr) *err = "宿主没有接 profile 桥（--plugin 的宿主能力表为空）";
        return false;
    }
    return host_ops_->profile_begin(host_ops_->ctx, label.c_str(), err);
}

bool PluginHost::profileEndText(std::string* text, std::string* err) {
    if (host_ops_ == nullptr || host_ops_->profile_end == nullptr) {
        if (err != nullptr) *err = "宿主没有接 profile 桥（--plugin 的宿主能力表为空）";
        if (text != nullptr) text->clear();
        return false;
    }
    std::string local_text;
    std::string local_err;
    const bool ok = host_ops_->profile_end(host_ops_->ctx, &local_text, &local_err);
    if (text != nullptr) *text = ok ? local_text : std::string();
    if (!ok && err != nullptr) {
        *err = local_err.empty() ? std::string("没有打开的 profile 窗口") : local_err;
    }
    return ok;
}

bool PluginHost::profileEnd(std::string* err) {
    std::string text;
    const bool ok = profileEndText(&text, err);
    if (!text.empty()) {
        std::fputs(text.c_str(), stdout);
        std::fflush(stdout);
    }
    return ok;
}

void PluginHost::fail(const std::string& name, const std::string& reason) {
    failed_ = true;
    if (!name.empty()) fail_name_ = name;
    if (!reason.empty()) fail_reason_ = reason;
    releaseRunHooks();
    report("fail", (name.empty() ? std::string("(unnamed)") : name) + ": " + reason);
}

void PluginHost::finish(int exit_code, const std::string& reason) {
    // R3：**不改进程 exit**；只结束本次 Run + 记录。
    finished_ = true;
    finish_code_ = exit_code;
    finish_reason_ = reason;
    releaseRunHooks();
}

void PluginHost::exit(int exit_code, const std::string& reason) {
    // ★ 第四个出口（2026-12-01，`IMPLEMENT(b)`）：结束本 Run **并**请求宿主停机。
    //   与 `quit()` 同一条写点纪律：`stop_flag_` 的唯一写点只有 `quit()` / `exit()` 两处，
    //   且**先**写 `stop_source_` / `stop_code_`、**再**写共享 stop 位（同线程、程序序，不需要原子）。
    //   ⛔ `finish` 的 R3 一个字节都不动：`finish` 仍不写 stop 位、不改进程 exit。
    exit_requested_ = true;
    exit_code_ = exit_code;
    if (!reason.empty()) exit_reason_ = reason;
    if (stop_source_ != nullptr) *stop_source_ = kStopSourceExit;
    if (stop_code_ != nullptr) *stop_code_ = exit_code;
    if (stop_flag_ != nullptr) *stop_flag_ = true;
    // ★ exit 是终态（与 quit 同一条 F3 裁决）：已 staged 的 input 不落地。
    releaseRunHooks();
    releaseRunInput();
    report("exit", exit_reason_.empty() ? std::string("(no reason)") : exit_reason_);
}

void PluginHost::quit(const std::string& reason) {
    quit_requested_ = true;
    // ★ 多 `--plugin`（§2-③ / §4-⑤）：**write-through** 到汇总位。为什么写在这里而不是在
    //   fanout 末尾汇总：`ctx.quit` 允许在 tick handler 里调，而 tick handler 跑在**指令点**上
    //   （不在读点上）⇒ 汇总式会漏掉它（要等下一个读点；guest 长时间不读输入时会被拖住）。
    //   ⚠ `quit_requested_` 的**唯一**置 true 点就是这里（`script_quickjs.cpp` 的 `host->quit()`）；
    //     将来若加第二个写点，必须同步写 mirror（否则"某个插件 quit 了却不停机"）。
    //   ★ `exit()` 是第二个写点：它**先**写 `stop_source_ = 2` / `stop_code_`，再写这里。
    if (stop_source_ != nullptr) *stop_source_ = kStopSourceQuit;
    if (stop_flag_ != nullptr) *stop_flag_ = true;
    if (!reason.empty()) quit_reason_ = reason;
    releaseRunHooks();
    report("quit", quit_reason_.empty() ? std::string("(no reason)") : quit_reason_);
}

// =====================================================================================
// 收口 / readout
// =====================================================================================
std::size_t PluginHost::releaseOwner(WindowManager& wm) {
    releaseRunHooks();
    return executor_.releaseOwner(wm, kOwner);
}

void PluginHost::releaseRunInput() {
    if (current_wm_ == nullptr) return;
    // `IntentExecutor::releaseOwner`：真的抬起已按住的 / 丢掉队列里未落地的。
    executor_.releaseOwner(*current_wm_, kOwner);
}

std::vector<ui::PluginFacet> PluginHost::facets() const {
    return script_ != nullptr ? script_->facets() : std::vector<ui::PluginFacet>{};
}

std::vector<std::string> PluginHost::readoutLines() const {
    // ★ 用户口径 8：readout **没有** host 状态行；每注册项一行 `plugin: <name>`（名字来自
    //   `registerPlugin`），其余内容插件自己 `log`。
    std::vector<std::string> lines;
    for (const ui::PluginFacet& facet : facets()) {
        lines.push_back("plugin: " + facet.name);
    }
    // ★ per-plugin profile（`--plugin-profile`）：**只在开着时**追加；一次性、run 收口时打
    //   （§12.8-3 允许一次性输出）。关着时**一行都不加** ⇒ 默认档 stdout 逐字节不变。
    //   头行 `plugin-profile: on plugins=<n> unit=ns` 证明"开了"（不是 0 行 = 没开）。
    //   `calls=0` 的行照打（它本身是信息："这个插件没有 render / 从没被调到"）。
    if (script_ != nullptr && script_->profileEnabled()) {
        const std::vector<ui::PluginProfileRow> rows = script_->profileRows();
        lines.push_back("plugin-profile: on plugins=" + std::to_string(rows.size()) + " unit=ns");
        for (const ui::PluginProfileRow& row : rows) {
            // `#<index>` ⇒ 同名注册项也读得开（名字不是键）。
            lines.push_back("plugin-profile: #" + std::to_string(row.index) + " name=" + row.name +
                            " builtin=" + (row.builtin ? "1" : "0") +
                            fmtProfileStat("start", row.start) + fmtProfileStat("tick", row.tick) +
                            fmtProfileStat("render", row.render));
        }
        // ★ C2（2026-12-09）：读点数一次性读数。`read_points` = `IntentExecutor::atPoint()` 的调用数
        //   （= 本 Run 走过的读点数 = **泵调用数的上界**，终态后不再泵）⇒ 它是"C2 早退到底省了多少
        //   个空转回合"的分母（`eval-shim-host.md` §5-3：这个 getter 此前全仓无消费者）。
        //   ★ 门与上面同一条：`--plugin-profile` 关着时**一行都不加** ⇒ 默认档 stdout 逐字节不变
        //     （`tests/plugin_runtime.cpp` 的 `readout()` 逐字断言照旧成立）。
        //   ⛔ 不为它加每读点 atomic / 新计数器：`read_points_` 是 `IntentExecutor` 本来的账
        //     （`ui/intent_executor.h:71`），这里只读。
        lines.push_back("plugin-pump: read_points=" + std::to_string(executor_.readPoints()));
    }
    return lines;
}

std::string PluginHost::readout() const {
    std::string out;
    for (const std::string& line : readoutLines()) {
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

}  // namespace lift::plugin
