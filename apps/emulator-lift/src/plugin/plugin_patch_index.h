// emulator-lift · **`ctx.patch` 的宿主索引**（ADV 日文反查：懒加载 + 窄查询；PIMPL 藏 nlohmann）
//
// 合同：`docs/03-emulator/plugin-runtime.md`（`ctx.patch`）；索引真源 =
//       `tools/adv-overlay-index.md` / `pnpm tools adv-overlay-index describe`。
//
// ★ 索引 = `dist/adv-overlay/**`（**生成物**；含日文原文 ⇒ 不入库）：
//   · `manifest.json`：`schemaVersion == 3` + `scripts[]` 白名单 + `mismatches[]`；
//   · `<SCRIPT>.json`：`{script, font, pages:[{id,japanese,furigana,tokens,font,sites}], siteToGroup}`
//     （`<SCRIPT>` 含 `.BIN`）。`tokens` 是 v2 起的主字段（**按基线页内行序**的
//     `{kind:"text",text}` / `{kind:"ruby",word,reading}`；v3 加 `{kind:"line"}` = `end-text-line`）；
//     `font` 是 v3 的字体元数据（字号 / 振り仮名字号 / 主色 / 副色 raw 或 global 引用）。
//     `japanese` / `furigana` 是**兼容投影**。
//   · v1（没有 `tokens`）/ v2（没有 `line` / `font`）⇒ `schemaVersion` 不匹配、整份拒读（调用方 `gen --write` 重生成）。
//
// ★ **不做 ~11 MB 全量预解析**：`attach` 只读 manifest；`lookup` / `group` 首次碰到某脚本时才
//   解析它，之后按脚本缓存（`std::map`）。中位 < 1 KB / 最大 < 0.5 MB ⇒ 一次 parse 毫秒级。
//
// ★ **只允许 manifest 名单 + 固定目录**：`script` 参数只能命中 `manifest.scripts[].name`，
//   路径永远是 `<dir>/<name>.json` ⇒ 插件没有"传任意路径"的口子（⛔ 不做 `--overlay-index` 的
//   缺省猜测：调用方给哪个目录就是哪个目录）。
//
// ★ 失败口径（⛔ 不崩、⛔ 不半可用）：
//   · manifest 缺失 / 坏 JSON / `schemaVersion != 2` / `scripts` 形状错 / 非法脚本名 ⇒
//     `attach` 返回 false（调用方 **warn + 继续**，⛔ 不是 exit 2），`available=false` + `reason` 点名文件；
//   · 逐脚本 JSON 缺失 / 坏 JSON / 字段类型错 / 与 manifest 不自洽 ⇒ **整份索引** `available=false` +
//     `reason` 点名那个文件；之后 `lookup` / `group` 一律 false（⛔ 不"这一支坏了别的照用"）；
//   · `manifest.mismatches` 非空 ⇒ `available` 仍是 true（列出来的脚本都是完整的），但 `reason` 记下
//     "M 支脚本页数不等、没有索引"（供调用方 warn / 插件展示）。
//   · `script` 不在 manifest / `pos` 没命中 / `id` 越界 ⇒ **false（无错误）**，不动 `available`。
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "runtime/patch_view.h"

namespace lift::plugin {

class PluginPatchIndex {
public:
    PluginPatchIndex();
    ~PluginPatchIndex();
    PluginPatchIndex(const PluginPatchIndex&) = delete;
    PluginPatchIndex& operator=(const PluginPatchIndex&) = delete;

    // `dir` = **绝对宿主路径**（UTF-8）。空串 ⇒ false（"没接索引"由调用方决定，⛔ 不猜缺省目录）。
    // 只读 `<dir>/manifest.json`（校验 schemaVersion / scripts / mismatches），**不**预解析逐脚本 JSON。
    bool attach(const std::string& dir, std::string* err);

    bool available() const;
    // 不可用的原因 / 部分可用的提示（mismatch）；空串 = 无话可说。只用于 warn / 插件展示。
    std::string reason() const;

    // 首次碰到该脚本时懒加载 `<dir>/<script>.json` 并缓存；`script` 必须精确命中 manifest 名单。
    // 命中 ⇒ true 且填 `*out`；pos 不在 / 脚本不在名单 / 索引不可用 ⇒ false（⛔ 不抛）。
    bool lookup(const std::string& script, std::uint32_t pos, lift::PatchLookup* out);

    // 同文件的 `pages[id]`（校验 `id` 范围）；返回日文 / 振假名 / site pos。
    bool group(const std::string& script, std::uint32_t id, lift::PatchGroup* out);

    // manifest 的 `advLayout`（ADV 文本层几何 + 默认层规则；可选字段）。没有 ⇒ false。
    // ★ 只读 manifest，不触发逐脚本懒加载。
    bool advLayout(lift::PatchAdvLayout* out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lift::plugin
