// emulator-lift · 入口/配置共用的**宿主路径**纯函数（header-only）
//
// ★ 为什么单独一份：`aot_app.cpp`（core）、`gui_main.cpp` / `config_ui.cpp`（GUI）与
//   `app_config.cpp`（载入器）都要回答同一批问题 —— "exe 目录在哪 / distRoot 在哪 /
//   相对路径按谁解析"。⛔ 不许各写一份（两份判据必然漂）。
// ★ 全部是**词法**操作：⛔ 不 realpath、⛔ 不查 cwd（发行版的 cwd 不可预测）。
#pragma once

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "core/host_encoding.h"  // utf8ToWide / wideToUtf8（Windows 的 UTF-8 路径）
#include "core/vfs.h"            // openHostFileUtf8（Windows 窄 fopen 按 ANSI 码页解释路径）

namespace lift::aot {

// 前置声明（`hostFileExists` 的"普通文件"判据要用它；定义在下面）。
inline std::filesystem::path hostPathFromUtf8(const std::string& p);

// "这个宿主动作对象是一个**普通文件**"的**唯一**判据（字体 / `AGE.EXE` / `exe` 都用它）。
// ★ 必须走 `is_regular_file`：macOS 的 `fopen("/tmp","rb")` **成功**（目录也能 open）⇒
//   旧实现把目录当文件，`--font-face <目录>` 会通过存在性检查，直到首次栅格化才 warn
//   （正是字体子单要消灭的"静默无字"形态）。⛔ 不自己拼 `stat` / `access`。
// ★ Windows 上路径必须是宽字符（`hostPathFromUtf8`），否则日文目录按 ANSI 解释。
inline bool hostFileExists(const std::string& p) {
    if (p.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(hostPathFromUtf8(p), ec);
}

// UTF-8 字符串 → `std::filesystem::path`（Windows 上必须走宽字符，否则日文路径按 ANSI 解释）。
inline std::filesystem::path hostPathFromUtf8(const std::string& p) {
#ifdef _WIN32
    return std::filesystem::path(lift::utf8ToWide(p));
#else
    return std::filesystem::path(p);
#endif
}

// 只做**词法**规范化（`..` / 多余的 `.` / 分隔符）；⛔ 不 realpath、⛔ 不查文件系统。
inline std::string lexicalHostPath(const std::string& raw) {
    if (raw.empty()) return raw;
    std::error_code ec;
    const std::filesystem::path normalized = hostPathFromUtf8(raw).lexically_normal();
    const std::string text =
#ifdef _WIN32
        lift::wideToUtf8(normalized.wstring().c_str());
#else
        normalized.string();
#endif
    return text.empty() ? raw : text;
}

// `--std-font` / `--font-face` 的路径判据：**绝对路径**（或空 = 不配置）—— ⛔ 不默认猜路径、不解析相对路径。
//   · win32：`X:\…` / `X:/…` / `\\server\…`（含 `\\?\`）；
//   · POSIX：`/…`。
//   ★ 不碰文件系统（不 canon / 不 `exists`）：这里只判**形状**。
inline bool isAbsoluteHostPath(const std::string& path) {
    if (path.empty()) return false;
    if (path[0] == '/' || path[0] == '\\') return true;
    const unsigned char c0 = static_cast<unsigned char>(path[0]);
    const bool drive = (c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z');
    return drive && path.size() >= 3 && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}

// `argv[0]`（UTF-8）的**目录部分**，含结尾分隔符；没有分隔符（PATH 搜索 / 只有文件名）⇒ 空串。
// ★ 只做字符串切分：这里要的是"**发行布局**里脚本在哪"这一跳，⛔ 不解析符号链接 / 不查 cwd
//   （aot 臂拿到的 argv[0] 是 `$<TARGET_FILE:…>` 那种绝对路径，测试与发行都覆盖）。
inline std::string exeDirOf(const std::string& argv0) {
    const std::size_t at = argv0.find_last_of("/\\");
    if (at == std::string::npos) return std::string();
    return argv0.substr(0, at + 1);
}

// `dir` + `rel`（补一个分隔符）。`dir` 空 ⇒ 空串。
inline std::string joinHostPath(const std::string& dir, const char* rel) {
    if (dir.empty()) return std::string();
    std::string out = dir;
    const char last = out[out.size() - 1];
    if (last != '/' && last != '\\') out.push_back('/');
    out += rel;
    return out;
}

// 相对路径按 `cwd` 绝对化（**纯词法**：⛔ 不 realpath、⛔ 不查文件系统）。
//   · 已经是绝对路径 ⇒ 只做词法规范化；
//   · `cwd` 空 ⇒ 原样返回规范化后的相对路径（调用方拿它当"按进程 cwd"的写法）。
// ★ 这是"相对谁"的**唯一**一份实现：`--cli-config` 的配置文件路径 / 裸写缺省名、
//   `runApp` 的 argv[0] 绝对化都调它（⛔ 不各写一份）。
// ★ cwd 由调用方注入 ⇒ 纯测试可以给临时目录，⛔ 不读真 cwd。
inline std::string absoluteHostTextAgainst(const std::string& cwd, const std::string& path) {
    const std::string normalized = lexicalHostPath(path);
    if (normalized.empty() || isAbsoluteHostPath(normalized) || cwd.empty()) return normalized;
    return lexicalHostPath(joinHostPath(cwd, normalized.c_str()));
}

// 发行根（distRoot）：
//   · win / 非 bundle：= exe 目录；
//   · mac 且 exe 在 `*.app/Contents/MacOS/` 下：= **`.app` 的父目录**（资源与配置文件在 bundle 外，
//     ⛔ 不读 `Contents/Resources/`、⛔ 不猜 `~/Library`）。
// `exe_dir` 允许带结尾分隔符（`exeDirOf` 的形状）。`is_app_bundle`（可选）回填"是不是 .app 布局"。
inline std::string distRootOf(const std::string& exe_dir, bool* is_app_bundle = nullptr) {
    if (is_app_bundle != nullptr) *is_app_bundle = false;
    if (exe_dir.empty()) return exe_dir;
    // 去掉结尾分隔符，逐段判断；只认 `<...>.app/Contents/MacOS` 这一种形状（大小写敏感，与 macOS 一致）。
    std::string trimmed = exe_dir;
    while (trimmed.size() > 1 && (trimmed.back() == '/' || trimmed.back() == '\\')) trimmed.pop_back();
    auto endsWith = [](const std::string& s, const std::string& suffix) {
        return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if (!endsWith(trimmed, "/Contents/MacOS") && !endsWith(trimmed, "\\Contents\\MacOS")) return exe_dir;
    const std::size_t macos_at = trimmed.find_last_of("/\\");
    if (macos_at == std::string::npos) return exe_dir;
    const std::string contents_dir = trimmed.substr(0, macos_at);
    const std::size_t contents_at = contents_dir.find_last_of("/\\");
    if (contents_at == std::string::npos) return exe_dir;
    const std::string app_path = contents_dir.substr(0, contents_at);
    if (app_path.size() < 4 || app_path.compare(app_path.size() - 4, 4, ".app") != 0) return exe_dir;
    const std::size_t parent_at = app_path.find_last_of("/\\");
    if (parent_at == std::string::npos) return exe_dir;
    if (is_app_bundle != nullptr) *is_app_bundle = true;
    return app_path.substr(0, parent_at + 1);
}

// 前置声明：主字体解析会用到（定义在下面；保持"绝对化口径只有一份"）。
inline std::string resolveAgainstDistRoot(const std::string& dist_root, const std::string& path);

// 主字体（宿主 Amayui CN）的**运行期**解析顺序（父级裁决 2026-12-03）：
//   ① `--font-face`（CLI/GUI 命令行；调用方已保证绝对路径）
//   ② config `font.face`（相对 distRoot）
//   ③ `<distRoot>/fonts/Amayui-CN_cnjp.ttf`（发行布局）
//   ④ `compiled_default`（= `fontDefaultConfig().regular_path`，即 `LIFT_HOST_FONT_PATH`；开发构建缺省）
// ★ 前两项是"用户明确指定"：给了但不存在 ⇒ **失败**（⛔ 不静默回落）。
// ★ 后两项是缺省候选：逐个试；全都不在 ⇒ 失败，`tried` 覆盖全部试过的路径。
// 返回空串 = 失败（`why` 说明原因）；`tried` 每条形如 `--font-face: <path>`。
inline std::string resolveHostFontFace(const std::string& explicit_cli,
                                      const std::string& config_face,
                                      const std::string& dist_root,
                                      const std::string& compiled_default,
                                      std::vector<std::string>* tried, std::string* why) {
    if (tried != nullptr) tried->clear();
    if (why != nullptr) why->clear();
    auto fail = [&](const std::string& message) {
        if (why != nullptr) *why = message;
        return std::string();
    };
    if (!explicit_cli.empty()) {
        if (tried != nullptr) tried->push_back("--font-face: " + explicit_cli);
        if (!hostFileExists(explicit_cli)) {
            return fail("--font-face 指定的文件不存在：" + explicit_cli);
        }
        return explicit_cli;
    }
    if (!config_face.empty()) {
        const std::string resolved = resolveAgainstDistRoot(dist_root, config_face);
        if (tried != nullptr) tried->push_back("config font.face: " + resolved);
        if (!hostFileExists(resolved)) {
            return fail("amayui.json 的 font.face 指向的文件不存在：" + resolved);
        }
        return resolved;
    }
    const std::string dist_candidate = joinHostPath(joinHostPath(dist_root, "fonts"), "Amayui-CN_cnjp.ttf");
    if (tried != nullptr) tried->push_back("<distRoot>/fonts: " + dist_candidate);
    if (hostFileExists(dist_candidate)) return dist_candidate;
    if (!compiled_default.empty()) {
        if (tried != nullptr) tried->push_back("LIFT_HOST_FONT_PATH: " + compiled_default);
        if (hostFileExists(compiled_default)) return compiled_default;
    }
    return fail("所有候选路径都不存在");
}

// GUI 的 game_dir 判据（`require_game_dir` 只由 GUI 打开）：非空 + 是目录 + 目录里有 `AGE.EXE`。
// 返回 false 时 `why` 给玩家能懂的一行原因（⛔ 不猜别的目录、⛔ 不静默继续）。
inline bool validateGameDir(const std::string& dir, std::string* why) {
    if (dir.empty()) {
        if (why != nullptr) *why = "game_dir 未设置";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path p = hostPathFromUtf8(dir);
    if (!std::filesystem::is_directory(p, ec)) {
        if (why != nullptr) *why = "不是目录：" + dir;
        return false;
    }
    if (!hostFileExists(joinHostPath(dir, "AGE.EXE"))) {
        if (why != nullptr) *why = "目录里没有 AGE.EXE：" + dir;
        return false;
    }
    return true;
}

// 相对路径按 `dist_root` 绝对化；已经是绝对路径 ⇒ 原样（只做词法规范化）。
// ★ 这是**配置键**的唯一解析口径（`game_dir` / `exe` / `bundle_dir` / `appdata.path` / `font.face`）；
//   CLI 参数的相对路径仍按 cwd（`resolveExePath` 的既有口径），⛔ 不要拿这个函数改 CLI 语义。
inline std::string resolveAgainstDistRoot(const std::string& dist_root, const std::string& path) {
    if (path.empty()) return path;
    if (isAbsoluteHostPath(path)) return lexicalHostPath(path);
    return lexicalHostPath(joinHostPath(dist_root, path.c_str()));
}

// 若 `path` 在 `dist_root` **之下**，返回相对 distRoot 的写法（如 `"AppData"`）；否则原样返回（绝对）。
// ★ 只做**词法**比较（⛔ 不 realpath）：配置里的 `appdata.path` 只需在整棵发行目录搬走之后仍指向
//   同一棵树的相对位置。distRoot 之外的目录（例如玩家自选的 `~/Saves`）保持绝对路径。
inline std::string relativeToDistRootIfInside(const std::string& dist_root, const std::string& path) {
    if (dist_root.empty() || path.empty()) return path;
    std::string root = lexicalHostPath(dist_root);
    while (root.size() > 1 && (root.back() == '/' || root.back() == '\\')) root.pop_back();
    const std::string candidate = lexicalHostPath(path);
    if (candidate.size() <= root.size()) return candidate;
    if (candidate.compare(0, root.size(), root) != 0) return candidate;
    const char sep = candidate[root.size()];
    if (sep != '/' && sep != '\\') return candidate;
    return candidate.substr(root.size() + 1);
}

}  // namespace lift::aot
