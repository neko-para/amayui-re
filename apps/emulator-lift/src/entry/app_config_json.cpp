// emulator-lift · 配置文件的**严格 JSON 层**（唯一 include nlohmann 的 TU）
//
// ★ 严格性（父级裁决 2026-12-03）：
//   · 语法错 / 顶层不是对象 ⇒ 硬错；
//   · `schema` 必须存在且 == 1（缺省 = 1：`{}` 是合法的首启配置）；
//   · **未知键硬错**（拼写错误要响亮；⛔ 不静默忽略）；
//   · `_` 前缀键在所有层级都忽略（模板的 `_readme`）；
//   · `appdata.mode` = `custom` / `system`；`system` v1 未实现、`install` 发行版不支持 ⇒ 硬错。
//   · nlohmann 不拒绝**重复键**（后者胜）——v1 接受这个边界，写在报告里。
// ★ 错误一律带 `file` / `key` / 人话期望，供 GUI 弹窗与 stderr 共用。
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "entry/app_config.h"

namespace lift::aot {

namespace {

using Json = nlohmann::ordered_json;

bool isIgnoredKey(const std::string& key) { return !key.empty() && key[0] == '_'; }

bool fail(AppError* err, const std::string& file, const std::string& key,
          const std::string& message) {
    if (err != nullptr) *err = AppError{file, key, message};
    return false;
}

bool readString(const Json& v, std::string* out, const std::string& file, const std::string& key,
                AppError* err) {
    if (!v.is_string()) return fail(err, file, key, "期望字符串");
    *out = v.get<std::string>();
    return true;
}

/**
 * 插件开关表元素的形状：`^[A-Za-z0-9._-]{1,64}$`（严格 schema 的一部分）。
 * ★ 与运行期清单 id 的区别：配置侧允许 `.`（用户脚本文件名 stem 可以有 `foo.bar`），
 *   清单侧 `id` 仍是 `^[A-Za-z0-9_-]{1,64}$`；两者⛔ 不要合并成一条更松的判据。
 */
bool isPluginConfigId(const std::string& text) {
    if (text.empty() || text.size() > 64) return false;
    for (const char c : text) {
        const bool alpha = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        const bool digit = c >= '0' && c <= '9';
        if (!alpha && !digit && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool readPluginIdArray(const Json& v, const std::string& file, const std::string& key, AppError* err,
                       std::vector<std::string>* out) {
    if (!v.is_array()) return fail(err, file, key, "期望字符串数组");
    std::vector<std::string> parsed;
    for (std::size_t i = 0; i < v.size(); ++i) {
        const Json& item = v.at(i);
        if (!item.is_string()) {
            return fail(err, file, key,
                        "第 " + std::to_string(i) + " 项期望字符串（收到 " + item.dump() + "）");
        }
        const std::string id = item.get<std::string>();
        if (!isPluginConfigId(id)) {
            return fail(err, file, key,
                        "第 " + std::to_string(i) +
                            " 项形状必须是 ^[A-Za-z0-9._-]{1,64}$（收到 `" + id + "`）");
        }
        bool duplicate = false;
        for (const std::string& seen : parsed) {
            if (seen == id) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) parsed.push_back(id);
    }
    *out = std::move(parsed);
    return true;
}

}  // namespace

bool parseAppConfigJsonText(const std::string& text, const std::string& file, AppConfig* out,
                            AppError* err) {
    if (out == nullptr) return false;
    *out = AppConfig{};
    const Json doc = Json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded()) return fail(err, file, "", "不是合法 JSON（语法错）");
    if (!doc.is_object()) return fail(err, file, "", "顶层必须是 JSON 对象（{…}）");

    // ---- schema：缺省 1；出现则必须是整数 1（bool 不算整数）----
    if (doc.contains("schema")) {
        const Json& v = doc.at("schema");
        if (!v.is_number_integer() || v.get<long long>() != 1) {
            return fail(err, file, "schema", "期望整数 1（收到 " + v.dump() + "）");
        }
    }

    AppConfig cfg;
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        const std::string key = it.key();
        if (isIgnoredKey(key) || key == "schema") continue;
        const Json& v = it.value();

        if (key == "game_dir" || key == "exe" || key == "bundle_dir") {
            std::string value;
            if (!readString(v, &value, file, key, err)) return false;
            if (key == "game_dir") {
                cfg.game_dir = value;
                cfg.has_game_dir = !value.empty();
            } else if (key == "exe") {
                cfg.exe = value;
                cfg.has_exe = !value.empty();
            } else {
                cfg.bundle_dir = value;
                cfg.has_bundle_dir = !value.empty();
            }
            continue;
        }

        if (key == "present") {
            std::string value;
            if (!readString(v, &value, file, key, err)) return false;
            if (value != "headless" && value != "window" && value != "auto") {
                return fail(err, file, key,
                            "期望 headless / window / auto（收到 `" + value + "`）");
            }
            cfg.present = value;
            cfg.has_present = true;
            continue;
        }

        if (key == "appdata") {
            if (!v.is_object()) return fail(err, file, key, "期望对象 {\"mode\":…,\"path\":…}");
            bool has_mode = false;
            std::string mode;
            for (auto sub = v.begin(); sub != v.end(); ++sub) {
                const std::string sub_key = sub.key();
                if (isIgnoredKey(sub_key)) continue;
                if (sub_key == "mode") {
                    if (!readString(sub.value(), &mode, file, "appdata.mode", err)) return false;
                    has_mode = true;
                } else if (sub_key == "path") {
                    std::string path;
                    if (!readString(sub.value(), &path, file, "appdata.path", err)) return false;
                    cfg.appdata_path = path;
                    cfg.has_appdata_path = !path.empty();
                } else {
                    return fail(err, file, "appdata." + sub_key, "未知键");
                }
            }
            if (!has_mode) return fail(err, file, "appdata.mode", "缺 mode（期望 custom / system）");
            if (mode == "custom") {
                cfg.appdata_mode = AppDataMode::Custom;
            } else if (mode == "system") {
                return fail(err, file, "appdata.mode",
                            "system 档 v1 尚未实现（与真机存档互通是后续项；⛔ 不静默回落）");
            } else if (mode == "install") {
                return fail(err, file, "appdata.mode",
                            "发行版不支持 install 档（引擎会回退写安装树；⛔ 不静默接受）");
            } else {
                return fail(err, file, "appdata.mode",
                            "期望 custom / system（收到 `" + mode + "`）");
            }
            continue;
        }

        if (key == "audio") {
            if (!v.is_object()) return fail(err, file, key, "期望对象 {\"mode\":\"off\"|\"sdl\",\"sound\":bool}");
            bool has_mode = false;
            for (auto sub = v.begin(); sub != v.end(); ++sub) {
                const std::string sub_key = sub.key();
                if (isIgnoredKey(sub_key)) continue;
                if (sub_key == "mode") {
                    std::string mode;
                    if (!readString(sub.value(), &mode, file, "audio.mode", err)) return false;
                    if (mode != "off" && mode != "sdl") {
                        return fail(err, file, "audio.mode",
                                    "期望 off / sdl（收到 `" + mode + "`）");
                    }
                    cfg.audio_mode = mode;
                    cfg.has_audio = true;
                    has_mode = true;
                } else if (sub_key == "sound") {
                    if (!sub.value().is_boolean()) {
                        return fail(err, file, "audio.sound", "期望布尔 true / false");
                    }
                    cfg.sound = sub.value().get<bool>();
                    cfg.has_sound = true;
                } else {
                    return fail(err, file, "audio." + sub_key, "未知键");
                }
            }
            if (!has_mode) return fail(err, file, "audio.mode", "缺 mode（期望 off / sdl）");
            continue;
        }

        if (key == "font") {
            if (!v.is_object()) return fail(err, file, key, "期望对象 {\"face\":…}");
            for (auto sub = v.begin(); sub != v.end(); ++sub) {
                const std::string sub_key = sub.key();
                if (isIgnoredKey(sub_key)) continue;
                if (sub_key != "face") return fail(err, file, "font." + sub_key, "未知键");
                std::string face;
                if (!readString(sub.value(), &face, file, "font.face", err)) return false;
                cfg.font_face = face;
                cfg.has_font_face = !face.empty();
            }
            continue;
        }

        if (key == "plugins") {
            // ★ 严格 schema（父级裁决 2026-12-03）：只允许 `disabled` / `user_enabled` 两个子键，
            //   值必须是字符串数组；未知子键硬错；`_` 前缀忽略。
            if (!v.is_object()) {
                return fail(err, file, key,
                            "期望对象 {\"disabled\":[…],\"user_enabled\":[…]}");
            }
            for (auto sub = v.begin(); sub != v.end(); ++sub) {
                const std::string sub_key = sub.key();
                if (isIgnoredKey(sub_key)) continue;
                if (sub_key != "disabled" && sub_key != "user_enabled") {
                    return fail(err, file, "plugins." + sub_key, "未知键");
                }
                std::vector<std::string> ids;
                if (!readPluginIdArray(sub.value(), file, "plugins." + sub_key, err, &ids)) {
                    return false;
                }
                if (sub_key == "disabled") cfg.plugins_disabled = std::move(ids);
                else cfg.plugins_user_enabled = std::move(ids);
            }
            continue;
        }

        return fail(err, file, key, "未知键");
    }

    *out = std::move(cfg);
    return true;
}

bool serializeAppConfigJsonText(const AppConfig& cfg, std::string* out) {
    if (out == nullptr) return false;
    Json doc;
    doc["_readme"] = Json::array(
        {"由 emulator-lift GUI 写回；严格 JSON（不支持注释）。",
         "（`_` 前缀键会被载入器忽略。）",
         "键：schema=1 / game_dir / exe / bundle_dir / appdata{...} / present / audio{...} / font{...} / plugins{disabled[],user_enabled[]}",
         "相对路径一律按 distRoot（win=exe 目录；mac=.app 的父目录）解析，⛔ 不按 cwd。"});
    doc["schema"] = 1;
    if (cfg.has_game_dir) doc["game_dir"] = cfg.game_dir;
    if (cfg.has_exe) doc["exe"] = cfg.exe;
    if (cfg.has_bundle_dir) doc["bundle_dir"] = cfg.bundle_dir;
    if (cfg.appdata_mode == AppDataMode::Custom) {
        Json appdata;
        appdata["mode"] = "custom";
        if (cfg.has_appdata_path) appdata["path"] = cfg.appdata_path;
        doc["appdata"] = std::move(appdata);
    } else if (cfg.appdata_mode == AppDataMode::System) {
        doc["appdata"] = Json{{"mode", "system"}};
    }
    if (cfg.has_present) doc["present"] = cfg.present;
    if (cfg.has_audio) {
        Json audio;
        audio["mode"] = cfg.audio_mode;
        if (cfg.has_sound) audio["sound"] = cfg.sound;
        doc["audio"] = std::move(audio);
    }
    if (cfg.has_font_face) doc["font"] = Json{{"face", cfg.font_face}};
    // 插件开关：**只写非空表**（空表不写键，保持模板干净；缺键 = 全启用 / 全禁用）。
    if (!cfg.plugins_disabled.empty() || !cfg.plugins_user_enabled.empty()) {
        Json plugins = Json::object();
        if (!cfg.plugins_disabled.empty()) plugins["disabled"] = cfg.plugins_disabled;
        if (!cfg.plugins_user_enabled.empty()) plugins["user_enabled"] = cfg.plugins_user_enabled;
        doc["plugins"] = std::move(plugins);
    }
    *out = doc.dump(2) + "\n";
    return true;
}

}  // namespace lift::aot
