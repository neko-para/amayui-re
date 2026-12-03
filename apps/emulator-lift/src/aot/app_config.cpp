// emulator-lift · 配置文件的**文件层**（读 / 原子写）—— 零第三方头
//
// ★ JSON 语法 / 键校验在 `app_config_json.cpp`（唯一 include nlohmann 的 TU）；
//   本文件只做"字节 ↔ 文本"与"`<path>.tmp` + rename"。
// ★ 读文件走 `lift::openHostFileUtf8`（Windows 上路径是 UTF-8，与产品其余路径同一口径）。
// ★ 写失败（只读介质 / 权限）⇒ 返回 false + 点名文件，⛔ 不静默降级。
#include "aot/app_config.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "aot/app_paths.h"
#include "runtime/vfs.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace lift::aot {

namespace {

std::string readTextFile(const std::string& path, bool* ok, std::string* why) {
    *ok = false;
    std::FILE* f = lift::openHostFileUtf8(path, "rb");
    if (f == nullptr) {
        if (why != nullptr) *why = "无法打开文件（不存在 / 权限不足）";
        return {};
    }
    std::string text;
    char buffer[8192];
    std::size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), f)) != 0) text.append(buffer, n);
    const bool read_error = std::ferror(f) != 0;
    std::fclose(f);
    if (read_error) {
        if (why != nullptr) *why = "读取文件失败";
        return {};
    }
    // UTF-8 BOM（Windows 编辑器常见）⇒ 去掉；严格 JSON 不允许它。
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    *ok = true;
    return text;
}

bool writeTextFile(const std::string& path, const std::string& text, std::string* why) {
    std::FILE* f = lift::openHostFileUtf8(path, "wb");
    if (f == nullptr) {
        if (why != nullptr) *why = "无法写入文件";
        return false;
    }
    const std::size_t written = std::fwrite(text.data(), 1, text.size(), f);
    const bool write_error = std::fflush(f) != 0 || written != text.size();
    std::fclose(f);
    if (write_error) {
        if (why != nullptr) *why = "写入文件失败";
        return false;
    }
    return true;
}

// 原子替换：先写 `<path>.tmp`，再 rename 覆盖。⛔ 不"先删后写"（中间态会丢配置）。
bool replaceFileAtomically(const std::string& tmp, const std::string& path, std::string* why) {
#ifdef _WIN32
    const std::wstring wide_tmp = lift::utf8ToWide(tmp);
    const std::wstring wide_path = lift::utf8ToWide(path);
    if (wide_tmp.empty() || wide_path.empty()) {
        if (why != nullptr) *why = "路径不是合法 UTF-8";
        return false;
    }
    if (::MoveFileExW(wide_tmp.c_str(), wide_path.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
        if (why != nullptr) *why = "替换文件失败（只读介质 / 权限不足？）";
        return false;
    }
    return true;
#else
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (why != nullptr) *why = "替换文件失败（只读介质 / 权限不足？）";
        return false;
    }
    return true;
#endif
}

}  // namespace

bool loadAppConfig(const std::string& path, AppConfig* out, AppError* err) {
    if (out == nullptr) return false;
    *out = AppConfig{};
    bool ok = false;
    std::string why;
    const std::string text = readTextFile(path, &ok, &why);
    if (!ok) {
        if (err != nullptr) *err = AppError{path, "", why};
        return false;
    }
    return parseAppConfigJsonText(text, path, out, err);
}

bool writeAppConfig(const std::string& path, const AppConfig& cfg, AppError* err) {
    std::string text;
    if (!serializeAppConfigJsonText(cfg, &text)) {
        if (err != nullptr) *err = AppError{path, "", "内部错误：配置序列化失败"};
        return false;
    }
    // 父目录必须在场（配置就在 distRoot；`--config` 显式给了不存在的目录 ⇒ 报错，⛔ 不替人建）。
    const std::string tmp = path + ".tmp";
    std::string why;
    if (!writeTextFile(tmp, text, &why)) {
        std::error_code ec;
        std::filesystem::remove(hostPathFromUtf8(tmp), ec);  // 失败也不留半截 tmp
        if (err != nullptr) *err = AppError{path, "", why};
        return false;
    }
    if (!replaceFileAtomically(tmp, path, &why)) {
        std::error_code ec;
        std::filesystem::remove(hostPathFromUtf8(tmp), ec);
        if (err != nullptr) *err = AppError{path, "", why};
        return false;
    }
    return true;
}

std::string formatAppError(const AppError& err) {
    // ★ 前缀保持中性：同一个 `AppError` 也承载"发行包不完整 / AppData 建不出来"这类启动错误。
    std::string out = "配置错误：" + err.file;
    if (!err.key.empty()) {
        out += "\n  - " + err.key + ": " + err.message;
    } else {
        out += "\n  - " + err.message;
    }
    out +=
        "\n  ⇒ 修好这一项，或用 --config <path> / --game-dir <path> 覆盖；"
        "⛔ 不回退到别的目录、不猜路径";
    return out;
}

}  // namespace lift::aot
