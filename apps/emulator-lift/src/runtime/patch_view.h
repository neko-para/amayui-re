// emulator-lift · **`ctx.patch` 的语言无关值类型**（ADV 日文反查索引的查询结果）
//
// 合同：`docs/03-emulator/plugin-runtime.md`（`ctx.patch` 的宿主面）；索引真源 =
//       `tools/adv-overlay-index.md`（生成物 `dist/adv-overlay/**`）。
//
// ★ 本头是 **POD / 纯值**：
//   · ⛔ 不 include `nlohmann/json.hpp`（JSON 解析只在 `plugin/plugin_patch_index.cpp` 的 PIMPL 里）；
//   · ⛔ 不 include 任何 JS 引擎头（QJS 面只在 `ui/script_quickjs.cpp`）；
//   · 只带 `std::string` / `std::vector` / `std::pair` —— 谁 include 它都不多花编译时间。
//
// ★ `page` 的边界（⛔ 不要据此算"第几页"）：索引的 `pages[].id` 是 **group 序**（= `pages` 下标），
//   没有文本指令的空页不建 group（全量 118 页）⇒ **物理页号不在 schema 里**。当前索引里
//   `pages[id].id == id`，所以 `page` 与 `group_id` 同值；它只为 d.ts 的 `{groupId,page}` 形状存在。
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace lift {

/** `ctx.patch.lookup(script,pos)` 的命中：group id + group 序（见上）。 */
struct PatchLookup {
    std::uint32_t group_id = 0;
    std::uint32_t page = 0;
};

/** 一页里的一个日文片段（索引 `pages[].tokens[]`；顺序 = 基线页内行序）。 */
struct PatchToken {
    enum class Kind { Text, Ruby };
    Kind kind = Kind::Text;
    /** `kind == Text`：`show-text` 的字面量。 */
    std::string text;
    /** `kind == Ruby`：`display-furigana` 的主词。 */
    std::string word;
    /** `kind == Ruby`：`display-furigana` 的よみ。 */
    std::string reading;
};

/** `ctx.patch.group(script,id)` 的一页（索引 schema v2）。 */
struct PatchGroup {
    std::uint32_t id = 0;
    /** **兼容 / deprecated**：`tokens` 里 `kind=text` 的序列（只有 show-text 字面量，丢振り仮名主词）。 */
    std::vector<std::string> japanese;
    /** **兼容 / deprecated**：`tokens` 里 `kind=ruby` 的序列（`[主词, よみ]`）。 */
    std::vector<std::pair<std::string, std::string>> furigana;
    /**
     * ★ **按基线页内行序**的日文片段（schema v2 的主字段；插件应优先用它）。
     * `text` = `show-text` 字面量；`ruby` = `display-furigana` 的 `word`（主词）/ `reading`（よみ）。
     * 只收字面量（无字面量的 `show-text … (global-string …)` 不进）。
     */
    std::vector<PatchToken> tokens;
    std::vector<std::uint32_t> sites;
};

}  // namespace lift
