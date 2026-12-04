// emulator-lift · 可选 IR 校验：对 `out/aot/` 的每份生成物跑 `opt -passes=verify -disable-output`
//
// ★ 判据（红了意味着什么）：`lift-gen` 吐出的 `lift_aot.ll` / `lift_aot.partNN.ll` 在 LLVM 自己的
//   verifier 下不合法（支配关系 / 类型 / 前向引用 / phi 形状）。`clang -c` 通常也会红，但这层能
//   在不重编的前提下直接验一份 `.ll`（手工改 IR / 只重跑生成命令 / 换 pass 时尤其有用）。
//
// ★ 为什么是**可选**：
//   · `opt` 不在 PATH（mac 上常见：Homebrew LLVM 不自动进 PATH）⇒ `LIFT_SKIP(77)`，配置照常成功；
//   · 没有生成物（缺 clang / 执行源 / closure.txt）⇒ 同样 skip。
//   ⛔ 不硬编码 `/opt/homebrew/opt/llvm/bin/opt`：本机存在与否不是契约。
//
// ★ 档位 = **pure**（顶层无条件 `add_test`；不读 PE / `.lst` / 真游戏）。
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "check.h"

#ifndef LIFT_LLVM_OPT
#define LIFT_LLVM_OPT ""
#endif
#ifndef LIFT_AOT_DIR
#define LIFT_AOT_DIR ""
#endif

namespace {

// `std::system` 走 shell：带空格的路径必须整体加引号。
// POSIX 用单引号（内部的 `'` 用 `'\''` 收口）；win32 用双引号（路径里不会有 `"`）。
std::string shellQuote(const std::string& s) {
#ifdef _WIN32
    return "\"" + s + "\"";
#else
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out += c;
        }
    }
    out += "'";
    return out;
#endif
}

// 只认生成物的两种命名：`lift_aot.ll`（single）与 `lift_aot.partNN.ll`（split）。
bool isGeneratedIr(const std::filesystem::path& p) {
    if (p.extension() != ".ll") return false;
    const std::string name = p.filename().string();
    return name == "lift_aot.ll" || name.rfind("lift_aot.part", 0) == 0;
}

}  // namespace

int main() {
    lift_test::g_current_case = "lift-aot-ir-verify";

    const std::filesystem::path dir(LIFT_AOT_DIR);
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) {
        LIFT_SKIP("没有 out/aot 目录（本次构建没有生成物）");
    }

    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (isGeneratedIr(it->path())) files.push_back(it->path());
    }
    if (files.empty()) {
        LIFT_SKIP("out/aot 里没有 lift_aot*.ll（本次构建没有生成物）");
    }
    std::sort(files.begin(), files.end());

    const std::string opt = LIFT_LLVM_OPT;
    if (opt.empty()) {
        LIFT_SKIP("PATH 里没有 opt（可选工具；不硬编码 Homebrew 路径）");
    }

    for (const auto& f : files) {
        const std::string cmd =
            shellQuote(opt) + " -passes=verify -disable-output " + shellQuote(f.string());
        std::printf("opt -passes=verify: %s\n", f.filename().string().c_str());
        std::fflush(stdout);
        const int rc = std::system(cmd.c_str());
        if (rc != 0) {
            std::fprintf(stderr, "FAIL [%s] opt -passes=verify rc=%d: %s\n",
                         lift_test::g_current_case, rc, cmd.c_str());
        }
        LIFT_CHECK(rc == 0);
    }

    return lift_test::finish("lift-aot-ir-verify");
}
