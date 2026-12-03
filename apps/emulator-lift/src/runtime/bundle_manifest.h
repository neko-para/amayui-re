// emulator-lift · 发行 bundle 清单（`<bundle>/manifest.json`）的**校验**（纯宿主侧）
//
// ★ 形状（父级裁决 2026-12-03，`REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ`）：
//   `{"schema":1,"product":"AmayuiCN","version":"v1.15","platform":"…",
//     "files":[{"rel","sha256","size","source"}]}`
//   · `rel` = **相对 distRoot 的 POSIX 路径**（`resources/x.BIN`、`fonts/x.ttf`）——
//     由 `tools/lib/package.mjs` 的 `buildManifest` / `manifestFiles` 生成（以它为准）。
//   · 在 `bundle_dir` 前缀之下的条目 ⇒ 剥前缀后走 **`Vfs::resolveBundleFile`**（⛔ 不用
//     `Vfs::resolve`：那会回落安装树，把缺件用玩家安装根里的旧文件补上，正是"静默回退日文"）；
//   · `fonts/…` 这类在 bundle 之外的条目 ⇒ `dist_root + rel` 直接读（不经过安装树）。
//
// ★ 本头 **nlohmann-free**（照 `plugin/plugin_config.h` 的 PIMPL 口径）：实现只在
//   `bundle_manifest.cpp` 里 include nlohmann；pure CTest 可以直接驱动 `verifyBundleManifest`。
// ★ status 语义：`NotEnabled` = bundle 未启用（不读文件、不打任何输出）；`Ok` = 全部一致；
//   `Fatal` = 拒绝启动（调用方 exit 2，⛔ 不静默回退）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lift {

class Vfs;

enum class BundleManifestStatus {
    NotEnabled,  // `vfs.bundleEnabled() == false`：不读文件、无输出
    Ok,          // 逐条 size + sha256 全部一致
    Fatal,       // schema / IO / 缺件 / 大小 / sha 任一失败 ⇒ 拒绝启动
};

// 一条**逐件校验**的问题（schema 问题不在这里，见 `BundleManifestReport::fatal`）。
struct BundleManifestProblem {
    std::string rel;     // 清单里的原始 rel（人读）
    std::string kind;    // "missing" / "size" / "sha256" / "unreadable"
    std::string detail;  // 大小 / sha 的对照（人读；⛔ 不进断言）
};

struct BundleManifestReport {
    BundleManifestStatus status = BundleManifestStatus::NotEnabled;
    std::string path;  // `<bundle>/manifest.json`
    std::size_t entries = 0;
    std::vector<BundleManifestProblem> problems;
    // schema / 清单读不出来时的**整句**（status==Fatal 且 problems 为空时用）。
    std::string fatal;
    // 成功 readout 用的读数（`[bundle] N 件 / M MiB / sha256 t s ⇒ 全部一致`）。
    std::uint64_t total_bytes = 0;
    double sha256_seconds = 0.0;
};

// 校验 `<bundle>/manifest.json`。`dist_root` 只用于"不在 bundle 之下的条目"（方案 A 的
// `fonts/…`）；空 = 只认 bundle 条目。`vfs.bundleEnabled() == false` ⇒ `NotEnabled`。
BundleManifestReport verifyBundleManifest(const Vfs& vfs, const std::string& dist_root);

}  // namespace lift
