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

/** `ctx.patch.group(script,id)` 的一页：日文字面量 / 振假名对 / 该页 site 的 pos。 */
struct PatchGroup {
    std::uint32_t id = 0;
    std::vector<std::string> japanese;
    std::vector<std::pair<std::string, std::string>> furigana;
    std::vector<std::uint32_t> sites;
};

}  // namespace lift
