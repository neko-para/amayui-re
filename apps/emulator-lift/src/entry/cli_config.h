// emulator-lift · CLI 的 `--cli-config`（启动参数预置）——**中立值类型 + 纯解析 / 展开声明**
//
// ★ 本头**零第三方头**（nlohmann 只在 `cli_config_json.cpp` 里 include）⇒ 任何 target 都能安全 include。
// ★ **CLI-only**：展开只发生在 `runApp` 的 `gui_target == false` 分支（GUI 参数面零改动）。
// ★ 文件形状：顶层对象 `{"schema":1,"args":[...]}` ——
//   · `args` 可选（缺省空数组），必须是字符串数组；
//   · `schema` 可选，出现则必须是整数 1；
//   · `_` 前缀键忽略（说明写 `_readme`），其它未知键硬错；
//   · 项数 ≤ 1024、每项非空且 ≤ 32 KiB、文件 ≤ 256 KiB；**不支持注释**。
// ★ 优先级 = **config 在前、显式 argv 在后**：`effective = [argv0] + config_args + argv[1:]`。
//   解析器是 last-wins ⇒ 显式标量覆盖 preset；`--plugin` / `--plugin-param` 累积。
// ★ config args 只当**文本 token**：相对路径的语义不变（按进程 cwd，⛔ 不按配置文件目录）。
// ★ 不给 `--cli-config` ⇒ 一行文件都不读（⛔ 无自动装载）。
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace lift::aot {

// 上限（值的**唯一**一份；测试直接引用，⛔ 不在两处各写一个数字）。
inline constexpr std::size_t kCliConfigMaxArgs = 1024;
inline constexpr std::size_t kCliConfigMaxArgBytes = 32u * 1024u;
inline constexpr std::size_t kCliConfigMaxFileBytes = 256u * 1024u;
// 裸写 `--cli-config` 时的缺省文件名（相对调用方给的 cwd）。
inline constexpr const char* kCliConfigDefaultFileName = "amayui-cli.json";

// 坏 preset 的**结构化**错误（渲染成一行见 `formatCliConfigError`）。
struct CliConfigError {
    std::string file;     // 解析到的配置文件（绝对 / 词法规范化；"还没读到文件"的错误为空）
    std::string key;      // JSON 键 / 项下标文本（空 = 文件级）
    std::string message;  // 完整的一句（含人照它改的期望）

    bool empty() const { return message.empty(); }
};

// 一次展开的读数（`--log-level info` 的那一行；未触发时 `triggered=false`）。
struct CliConfigExpand {
    bool triggered = false;
    std::string path;           // 实际读取的配置文件（绝对；未触发 = 空）
    std::size_t arg_count = 0;  // 从配置里取到的 `args` 项数（不含 argv[0] / 显式 argv）
};

// 纯：JSON 文本 → args（不碰文件系统；`file` 只进错误）。
// ★ 失败时 `out` 为空、`err` 被填；成功时 `out` = 配置里的 args（顺序保持）。
bool parseCliConfigArgsJsonText(const std::string& text, const std::string& file,
                                std::vector<std::string>* out, CliConfigError* err);

// 扫 argv（剥 `--cli-config` token / 冲突判定 / 裸写拼 `<cwd>/amayui-cli.json`）+ 读盘 + 拼 effective。
//   · `argv` 含 argv[0]；`cwd` 是相对路径与裸写的解析根（由调用方注入 ⇒ 纯测试不读真 cwd）；
//   · 未触发 ⇒ `out` **逐字等于** `argv`，一行文件都不读；
//   · 触发 ⇒ `out = [argv[0]] + config_args + argv[1:]`（`--cli-config` token 已全部剥掉）。
bool expandCliConfigArgv(const std::vector<std::string>& argv, const std::string& cwd,
                         std::vector<std::string>* out, CliConfigExpand* info, CliConfigError* err);

// 一行错误（**唯一**一份文案）：`amayui-cli: --cli-config <message>（<file>）`。
std::string formatCliConfigError(const CliConfigError& err);

}  // namespace lift::aot
