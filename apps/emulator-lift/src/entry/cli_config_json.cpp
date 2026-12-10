// emulator-lift · `--cli-config` 的**严格 JSON 层**（唯一 include nlohmann 的 TU）
//
// ★ 严格性（父级裁决 2026-12-10）：
//   · 语法错 / 顶层不是对象 ⇒ 硬错（⛔ 不支持顶层数组：将来要加键，数组不可扩展）；
//   · `schema` 可选，出现则必须是**整数** 1（bool / 浮点 / 字符串都不算）；
//   · `args` 可选（缺省空数组），出现则必须是**字符串数组**；
//   · 每个字符串项：非空、不含 NUL、≤ 32 KiB；项数 ≤ 1024；整份文件 ≤ 256 KiB（文件层判）；
//   · `_` 前缀键忽略（说明写 `_readme`）；其它未知键**硬错**（拼写错误要响亮）；
//   · **不支持注释**（nlohmann 的 ignore_comments 保持默认 false）。
// ★ nlohmann 不拒绝**重复键**（后者胜）——与 `amayui.json` 同一条边界（写在设计报告里）。
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "entry/cli_config.h"

namespace lift::aot {

namespace {

using Json = nlohmann::ordered_json;

bool isIgnoredKey(const std::string& key) { return !key.empty() && key[0] == '_'; }

bool fail(CliConfigError* err, const std::string& file, const std::string& key,
          const std::string& message) {
    if (err != nullptr) *err = CliConfigError{file, key, message};
    return false;
}

}  // namespace

bool parseCliConfigArgsJsonText(const std::string& text, const std::string& file,
                                std::vector<std::string>* out, CliConfigError* err) {
    if (out == nullptr) return fail(err, file, "", "内部错误：输出 args 为空");
    out->clear();
    if (err != nullptr) *err = CliConfigError{};

    const Json doc = Json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return fail(err, file, "", "不是合法 JSON（语法错 / 非 UTF-8）");
    if (!doc.is_object()) {
        return fail(err, file, "", "顶层必须是 JSON 对象（{…}；⛔ 不支持顶层数组）");
    }

    // ---- schema：可选；出现则必须是整数 1（bool 不算整数）----
    if (doc.contains("schema")) {
        const Json& v = doc.at("schema");
        bool ok = false;
        if (v.is_number_integer()) {
            // 分开取：无符号大数直接 get<long long> 会落在实现定义的窄化上。
            ok = v.is_number_unsigned() ? v.get<unsigned long long>() == 1ull
                                        : v.get<long long>() == 1ll;
        }
        if (!ok) {
            return fail(err, file, "schema", "`schema` 期望整数 1（收到 " + v.dump() + "）");
        }
    }

    // ---- 未知键：只认 schema / args（`_` 前缀忽略）----
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        const std::string key = it.key();
        if (isIgnoredKey(key) || key == "schema" || key == "args") continue;
        return fail(err, file, key,
                    "未知键 `" + key + "`（只认 schema / args；`_` 前缀键被忽略）");
    }

    // ---- args：可选；出现则必须是字符串数组 ----
    if (!doc.contains("args")) {
        *out = {};
        return true;
    }
    const Json& v = doc.at("args");
    if (!v.is_array()) return fail(err, file, "args", "`args` 必须是字符串数组");
    if (v.size() > kCliConfigMaxArgs) {
        return fail(err, file, "args",
                    "`args` 项数过大（" + std::to_string(v.size()) + " > " +
                        std::to_string(kCliConfigMaxArgs) + "）");
    }
    std::vector<std::string> args;
    args.reserve(v.size());
    for (std::size_t i = 0; i < v.size(); ++i) {
        const Json& item = v.at(i);
        const std::string key = "args[" + std::to_string(i) + "]";
        if (!item.is_string()) {
            return fail(err, file, key,
                        "`args` 第 " + std::to_string(i) + " 项必须是字符串（收到 " + item.dump() +
                            "）");
        }
        const std::string item_text = item.get<std::string>();
        if (item_text.empty()) {
            return fail(err, file, key, "`args` 第 " + std::to_string(i) + " 项是空串");
        }
        if (item_text.size() > kCliConfigMaxArgBytes) {
            return fail(err, file, key,
                        "`args` 第 " + std::to_string(i) + " 项过长（" +
                            std::to_string(item_text.size()) + " 字节 > " +
                            std::to_string(kCliConfigMaxArgBytes) + "）");
        }
        // ★ NUL 不能进 argv（exec / CreateProcess 会截断）⇒ 硬错，⛔ 不静默截断。
        if (item_text.find('\0') != std::string::npos) {
            return fail(err, file, key,
                        "`args` 第 " + std::to_string(i) + " 项含 NUL（U+0000；argv 无法承载）");
        }
        args.push_back(item_text);
    }
    *out = std::move(args);
    return true;
}

}  // namespace lift::aot
