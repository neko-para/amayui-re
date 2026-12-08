// emulator-lift · 随包插件清单（`<distRoot>/resources/plugins/index.json`）的**纯解析 / 纯决策**
//
// 判据（红了意味着什么）：
//   ① 清单不再是**唯一枚举面**（改成扫 `resources/plugins/` 目录）⇒ 用户往目录里丢一个未列出的
//      文件就会被执行；这是"从用户可写目录执行 JS"的信任模型变化，且**没有任何运行期症状**。
//   ② `plugins.disabled` 不再生效（全启用 / 只按未知 id 去重）⇒ 玩家在配置界面关掉的插件照装。
//   ③ `entry` 越界 / 缺件 / sha 不符被降级成 warn ⇒ 包不完整时仍启动，跑的是"另一份字节"。
//
// ★ 本头 **nlohmann-free**（照 `runtime/bundle_manifest.h` 的 PIMPL 口径）：实现只在
//   `plugin_index.cpp` 里 include nlohmann；pure CTest `plugin-index` 直接驱动这些函数，
//   只碰宿主临时目录 / 文本，不读 GPU / 游戏资产。
// ★ 两个来源的边界（用户裁决 2026-12-03）：
//   · **随包** = 本清单（默认启用；清单之外的 `resources/plugins/` 文件 ⛔ 不会被装载）；
//   · **用户** = `<distRoot>/plugins/` 非递归 `.ts/.js/.mts`（默认禁用；只有 `user_enabled` 命中才进装载路径）；
//   · **CLI 显式** = `--plugin`（现有解析；不经过本文件，也不读用户目录）。
//   ⇒ 本文件**只**做"文本 → 条目 / 条目 → 路径 + sha / 启用决策 / 用户目录列名"；
//     ⛔ 不 include `plugin_search`、⛔ 不调用 `initFromFile`、⛔ 不执行任何脚本。
#pragma once

#include <string>
#include <vector>

namespace lift::plugin {

/** `resources/plugins/index.json` 的一条（`name` 未给时为空串，显示名回落 id）。 */
struct PluginIndexEntry {
    std::string id;
    std::string name;
    /** POSIX 相对 distRoot；必须在 `resources/plugins/` 下，且 stem == id。 */
    std::string entry;
    /** 入口文件字节的小写 64 hex（模块图的完整性由 `resources/manifest.json` 覆盖）。 */
    std::string sha256;
};

/** 一次成功解析的结果。`warnings` 是"未知字段"这类**前向兼容**说明（不是失败）。 */
struct PluginIndex {
    int schema = 1;
    std::vector<PluginIndexEntry> entries;
    std::vector<std::string> warnings;
};

/**
 * 结构化错误：文件 / 键 / 期望（三者都要能落到一行给人看）。
 * `empty()` = 没有错误。`formatPluginIndexError` 只负责拼那一行。
 */
struct PluginIndexError {
    std::string file;
    std::string key;
    std::string message;

    bool empty() const { return message.empty(); }
};

std::string formatPluginIndexError(const PluginIndexError& err);

/**
 * 解析清单文本（不碰文件系统）。
 * 失败面（全部 `false` + err，调用方 exit 2）：语法错 / 顶层不是对象 / schema != 1 /
 * `plugins` 不是数组 / 条目不是对象 / id 形状错 / id 重复 / id == `hud` / `entry` 越界 /
 * entry 的 stem != id / sha256 不是小写 64 hex。
 * 未知字段（含顶层）**忽略 + 一条 warning**（旧二进制读新清单的前向兼容）；`_` 前缀键静默忽略。
 */
bool parsePluginIndex(const std::string& text, const std::string& file, PluginIndex* out,
                      PluginIndexError* err);

/** 解析成功的条目（`path` = 宿主可用的装载路径；`sha256` = 清单里的期望值）。 */
struct ResolvedPluginEntry {
    std::string id;
    std::string name;
    std::string path;
    std::string entry;
    std::string sha256;
};

/**
 * 把清单条目拼成 `<dist_root>/<entry>` 并校验：entry 仍在 `resources/plugins/` 内、是**常规文件**、
 * 入口字节的 sha256 与清单一致。
 * 失败（`false` + err，调用方 exit 2）：dist_root 为空 / entry 越界 / 缺件 / 不是常规文件 /
 * 读不出来 / sha 不符（错误里带期望与实际前 12 位）。
 * ★ 只算**入口**的 sha；`lib/` 下所有文件的完整性由 `resources/manifest.json` 覆盖。
 */
bool resolvePluginIndex(const std::string& dist_root, const std::vector<PluginIndexEntry>& entries,
                        std::vector<ResolvedPluginEntry>* out, PluginIndexError* err);

/**
 * `plugins.disabled` 的**唯一决策点**：缺省全启用、稀疏禁用、重复去重。
 * · `disabled` 里的未知 id ⇒ 一条 warning + 忽略（降级发行 / 前向兼容）；
 * · 返回顺序 = 清单顺序（⛔ 不按 disabled 重排）。
 * ★ 坏 id 形状由 `AppConfig` 的严格载入器硬错；这里不重复造第二套判据。
 */
std::vector<PluginIndexEntry> enabledBundledEntries(const std::vector<PluginIndexEntry>& entries,
                                                    const std::vector<std::string>& disabled,
                                                    std::vector<std::string>* warnings);

/**
 * 一次"读清单 + 解析 + 解析入路径"的完整 catalog（C1b 拆分点：**可在 preflight 之前**调用）。
 *
 * ★ `resolved` 是清单里的**全部**条目（sha 已核）；`collectPluginPaths` 才按 `plugins.disabled` /
 *   `plugins.user_enabled` 过滤。C2 的配置界面用 `entries`（id/name）与 `resolved`（路径）列清单，
 *   不必自己再读一次 index。
 * ★ `DevBuild` = `resources/plugins/index.json` 与 `resources/manifest.json` **都不在** ⇒
 *   不自动装载（`note` 是一行说明），⛔ 不是错误；`Error` = 包不完整 / index 坏 / 缺件 / sha 不符
 *   （`error` 带文件 + 键 + 期望，调用方 exit 2）。
 * ★ CLI target ⛔ 不调用本函数。
 */
struct PluginCatalog {
    enum class Status { NotLoaded, Ok, DevBuild, Error };

    Status status = Status::NotLoaded;
    std::string index_file;
    std::string manifest_file;
    /** `DevBuild` 的一行说明；`Error` 时为空（看 `error`）。 */
    std::string note;
    /** 结构化错误（`status == Error` 时有效）。 */
    PluginIndexError error;
    /** 解析成功的清单条目（含 `name`；未过滤）。 */
    std::vector<PluginIndexEntry> entries;
    /** 与 `entries` 同序、已核 sha 的装载路径。 */
    std::vector<ResolvedPluginEntry> resolved;
    /** 运行期前向兼容 warning（未知字段等）。 */
    std::vector<std::string> warnings;

    bool ok() const { return status == Status::Ok; }
    bool devBuild() const { return status == Status::DevBuild; }
    bool failed() const { return status == Status::Error; }
};

/** 读 `<distRoot>/resources/plugins/index.json`（必要时回读 `manifest.json` 判开发构建）+ parse +
 *  resolve（越界 / 缺件 / sha）。只碰文件系统，⛔ 不读 `app_config`、⛔ 不执行脚本。 */
PluginCatalog loadPluginCatalog(const std::string& dist_root);

/** `collectPluginPaths` 的输出（`paths` = 随包启用项 + 用户启用项；CLI 显式项由调用方排在前面）。 */
struct PluginPathPlan {
    /** 追加到 `plugin_paths` 的路径（随包启用 → 用户启用）。 */
    std::vector<std::string> paths;
    /** 实际启用的随包 id（诊断 / C2 显示；不含用户项）。 */
    std::vector<std::string> bundle_ids;
    /** `<distRoot>/plugins/` 里**发现**的用户脚本（含未启用；按 stem 排序）。 */
    std::vector<std::string> user_discovered;
    /** 未知 disabled / user_enabled、同名 stem 等一行说明。 */
    std::vector<std::string> warnings;
};

/**
 * 过滤 + 拼路径（**preflight 之后**调用，保证"同一次启动"读到 C2 写回的状态）：
 *   · `disabled` = 随包稀疏禁用表（`enabledBundledEntries`）；
 *   · `user_enabled` = 用户脚本显式启用表（`scanUserPlugins`）。
 * `catalog.status != Ok` ⇒ 空路径 + catalog.error 由调用方先处理（本函数不重复报错）。
 */
PluginPathPlan collectPluginPaths(const PluginCatalog& catalog, const std::string& dist_root,
                                  const std::vector<std::string>& disabled,
                                  const std::vector<std::string>& user_enabled);

/** 用户目录扫描的结果（全部是宿主路径 / 人读说明；`discovered` 只列名，⛔ 不执行）。 */
struct UserPluginScan {
    /** `<distRoot>/plugins/` 下非递归的 `.ts/.js/.mts`（按文件名 stem 排序；含未启用的）。 */
    std::vector<std::string> discovered;
    /** `user_enabled` 命中项（按 `enabled_ids` 顺序；**只有这些**会进装载路径）。 */
    std::vector<std::string> enabled;
    /** 未知 / 缺件 / 同名 stem 等一行说明。 */
    std::vector<std::string> warnings;
};

/**
 * 扫 `<distRoot>/plugins/`（**非递归**；只认 `.ts` / `.js` / `.mts`；跟着符号链接但只收常规文件）：
 * · 目录不存在 = 正常（开发机 / 没放脚本）⇒ 空结果、无 warning（`enabled_ids` 非空时仍 warn 缺件）；
 * · 存在但**不是目录 / 打不开** ⇒ 仍当空目录（不 exit），但 `warnings` 里多一行点名该路径 + 原因；
 * · `discovered` 只收 stem 满足 `^[A-Za-z0-9._-]{1,64}$` 的文件（中文名 / 超长名会让下次载入硬错）；
 *   同 stem 只留排序第一份（其余进 `warnings`）；
 * · 只有 `enabled_ids` 里命中的才拼成路径进 `enabled`；未知 id 进 `warnings`；
 *   enabled_ids 里的重复项只算一次。
 * ⛔ 不读文件内容、⛔ 不执行顶层代码、⛔ 不递归子目录。
 */
UserPluginScan scanUserPlugins(const std::string& dist_root,
                               const std::vector<std::string>& enabled_ids);

}  // namespace lift::plugin
