// emulator-lift · CLI 的 `--cli-config` ——**文件层 + 触发扫描 + effective argv 拼接**
//
// ★ JSON 语法 / 键校验在 `cli_config_json.cpp`（唯一 include nlohmann 的 TU）；
//   本文件只做"扫 token / 拼路径 / 读字节 / 拼 argv"（⛔ 不含 nlohmann）。
// ★ 读文件走 `lift::openHostFileUtf8`（Windows 上路径是 UTF-8，与产品其余路径同一口径）；
//   上限先按 `file_size` 判（⛔ 不先整份读进内存再判断）。
// ★ 取消 `--cli-config` 的三条口径（父级裁决 2026-12-10）：
//   · 裸写（下一 token 以 `-` 开头 / 没有下一 token）⇒ `<cwd>/amayui-cli.json`；
//   · `--cli-config <path>` 与 `--cli-config=<path>` 同结论；空值 ⇒ exit 2（⛔ 不静默当裸写）；
//   · 多份**不同**路径 ⇒ exit 2；同一路径重复 ⇒ 接受一次（只读一次）。
// ★ 配置 args 里出现 `--cli-config` / `--cli-config=…` ⇒ exit 2「不允许递归」（⛔ 不静默忽略：
//   否则"我改的是 preset B、跑的是 preset A"无症状）。
#include "entry/cli_config.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "core/vfs.h"
#include "entry/app_paths.h"

namespace lift::aot {

namespace {

bool fail(CliConfigError* err, const std::string& file, const std::string& key,
          const std::string& message) {
    if (err != nullptr) *err = CliConfigError{file, key, message};
    return false;
}

// 相对路径按调用方给的 cwd 绝对化（**纯词法**：⛔ 不 realpath、⛔ 不查文件系统）。
std::string resolveConfigPath(const std::string& cwd, const std::string& raw) {
    return absoluteHostTextAgainst(cwd, raw);
}

// 同一路径重复 ⇒ 接受一次；不同路径 ⇒ 硬错（先例：`--std-font` / `--jp-font` 的冲突文案）。
bool recordConfigPath(const std::string& path, bool* seen, std::string* chosen, CliConfigError* err) {
    if (!*seen) {
        *seen = true;
        *chosen = path;
        return true;
    }
    if (*chosen == path) return true;
    return fail(err, "", "",
                "给了两份不同的配置路径（`" + *chosen + "` / `" + path +
                    "`）⇒ exit 2（⛔ 不静默取一个）");
}

bool readConfigText(const std::string& path, const std::string& cwd, std::string* out,
                    CliConfigError* err) {
    std::error_code ec;
    const std::filesystem::path host = hostPathFromUtf8(path);
    // ★ 判据是"普通文件"（与 `hostFileExists` 同一口径）：目录也能 open ⇒ ⛔ 不拿 fopen 当代替。
    if (!std::filesystem::is_regular_file(host, ec)) {
        return fail(err, path, "",
                    "找不到配置文件（目录 / 不存在 / 权限不足都落这条；cwd = " +
                        (cwd.empty() ? std::string("<未知>") : cwd) + "；缺省名 " +
                        kCliConfigDefaultFileName + "）");
    }
    const std::uintmax_t size = std::filesystem::file_size(host, ec);
    if (ec) return fail(err, path, "", "读不出配置文件的大小（" + ec.message() + "）");
    if (size > kCliConfigMaxFileBytes) {
        return fail(err, path, "",
                    "配置文件过大（" + std::to_string(size) + " 字节 > " +
                        std::to_string(kCliConfigMaxFileBytes) + "）");
    }
    std::FILE* f = lift::openHostFileUtf8(path, "rb");
    if (f == nullptr) return fail(err, path, "", "读不出配置文件（打开失败）");
    std::string text;
    char buffer[8192];
    std::size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) != 0) text.append(buffer, n);
    const bool read_error = std::ferror(f) != 0;
    std::fclose(f);
    if (read_error) return fail(err, path, "", "读不出配置文件（读取失败）");
    // UTF-8 BOM（Windows 编辑器常见）⇒ 去掉；严格 JSON 不允许它（与 `amayui.json` 同一口径）。
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    *out = std::move(text);
    return true;
}

}  // namespace

bool expandCliConfigArgv(const std::vector<std::string>& argv, const std::string& cwd,
                         std::vector<std::string>* out, CliConfigExpand* info, CliConfigError* err) {
    if (out == nullptr) return fail(err, "", "", "内部错误：输出 argv 为空");
    out->clear();
    if (info != nullptr) *info = CliConfigExpand{};
    if (err != nullptr) *err = CliConfigError{};

    bool seen = false;
    std::string config_path;
    // 除 `--cli-config` 之外的 token（保持原顺序；`rest[0]` 仍是 argv[0]）。
    std::vector<std::string> rest;
    rest.reserve(argv.size());
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (i == 0) {
            rest.push_back(a);  // argv[0] 永远不是 flag（⛔ 不把 exe 路径当 `--cli-config`）
            continue;
        }
        if (a == "--cli-config") {
            // 裸写判据：下一 token **以 `-` 开头**（或没有下一 token）⇒ 取缺省文件名。
            //   显式空 token 不是裸写：它是"给了空值" ⇒ exit 2（与 `--cli-config=` 同一条）。
            bool has_value = false;
            std::string raw;
            if (i + 1 < argv.size() && argv[i + 1].empty()) {
                raw.clear();
                has_value = true;
                ++i;
            } else if (i + 1 < argv.size() && argv[i + 1][0] != '-') {
                raw = argv[++i];
                has_value = true;
            }
            if (has_value) {
                if (raw.empty()) {
                    return fail(err, "", "",
                                "的值为空（`--cli-config` 的空 token / `--cli-config=` 不是裸写；"
                                "裸写 = 不跟路径）⇒ exit 2");
                }
                if (!recordConfigPath(resolveConfigPath(cwd, raw), &seen, &config_path, err)) {
                    return false;
                }
            } else {
                const std::string path =
                    resolveConfigPath(cwd, std::string(kCliConfigDefaultFileName));
                if (!recordConfigPath(path, &seen, &config_path, err)) return false;
            }
            continue;
        }
        const std::string eq_prefix = "--cli-config=";
        if (a.rfind(eq_prefix, 0) == 0) {
            const std::string raw = a.substr(eq_prefix.size());
            if (raw.empty()) {
                return fail(err, "", "",
                            "的值为空（`--cli-config=` 不是裸写；裸写 = 不跟路径）⇒ exit 2");
            }
            if (!recordConfigPath(resolveConfigPath(cwd, raw), &seen, &config_path, err)) {
                return false;
            }
            continue;
        }
        rest.push_back(a);
    }

    // ★ 无触发 ⇒ 逐字返回、一行文件都不读（钉住"⛔ 无自动装载"）。
    if (!seen) {
        *out = argv;
        return true;
    }

    if (info != nullptr) {
        info->triggered = true;
        info->path = config_path;
    }

    std::string text;
    if (!readConfigText(config_path, cwd, &text, err)) return false;
    std::vector<std::string> config_args;
    if (!parseCliConfigArgsJsonText(text, config_path, &config_args, err)) return false;

    // 递归拒绝：config args 里出现 `--cli-config` / `--cli-config=…` ⇒ exit 2。
    for (const std::string& a : config_args) {
        if (a == "--cli-config" || a.rfind("--cli-config=", 0) == 0) {
            return fail(err, config_path, "args",
                        "配置 args 里出现 --cli-config（不允许递归；⛔ 不静默忽略）⇒ exit 2");
        }
    }

    if (info != nullptr) info->arg_count = config_args.size();

    // ★ `effective = [argv0] + config_args + argv[1:]`（config 在前、显式 argv 在后）。
    out->reserve(argv.size() + config_args.size());
    if (!argv.empty()) out->push_back(argv[0]);
    out->insert(out->end(), config_args.begin(), config_args.end());
    for (std::size_t i = 1; i < rest.size(); ++i) out->push_back(rest[i]);
    return true;
}

std::string formatCliConfigError(const CliConfigError& err) {
    if (err.message.empty()) return {};
    std::string out = "amayui-cli: --cli-config " + err.message;
    if (!err.file.empty() && err.message.find(err.file) == std::string::npos) {
        out += "：" + err.file;
    }
    return out;
}

}  // namespace lift::aot
