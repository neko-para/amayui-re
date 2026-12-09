// emulator-lift · **启动期脚本索引**（`name ↔ id`；一次建好、之后只读）
//
// ★ 为什么需要它（REQ-01M9DWBT2FWCK0917TF2TX0Y83 的 Phase 2a）：`ctx.at` / `ctx.once` /
//   `ctx.waitAny` 今天拿**名字**去匹配；名字的打错 / 改名只能表现为"装上了但永不命中"
//   （最坏的静默失效）。索引把 `script 名 → 统一文件 id` 在**登记期**解析好 ⇒ 打错名字当场
//   TypeError，运行期只比整数（Phase 2b 的门才有东西可查）。
//
// ## id 规则（与引擎自己的一份，⛔ 不要另创）
//   · 根（`SYS4INI.BIN`，区号 0）：`id = 文件表下标`（0 = `SYSTEM4.BIN`，合法）
//   · 区 1..255（`APPEND*.AAI`）：`id = (zone << 24) | 文件表下标`
//   两处都用 `engine_marker.cpp` 的 `nameEntryEa`（`volume = id>>24`，`idx = id & 0xFFFFFF`）与
//   `plugin_script_bins.cpp` 的 `0x06000000 + i` 作对齐口径。
//
// ## 数据来源（`buildScriptIndex`）
//   ① `SYS4INI.BIN`：S4IC（`hdrSize=300`）→ `S4SECTHDR` + LZSS 目录区；
//   ② 当前目录 `*.AAI`：S4AC（`addonPos=268`，区号在头部 `+264`）→ 同上；
//   ③ 插件合成的 `S4AI`（`plugin_script_bins.cpp`：**未压缩**，268 B 头 + TOC，区号在 `+264`）：
//      本函数**跳过**它 —— 那些条目由 `PluginHost::mountScriptBins` 在 `start()` 期按返回的 id
//      **同步追加**（idx = 累积表下标，id = `0x06000000 | idx`），不重解析磁盘上的合成件。
//   盘上布局的真源 = `packages/age-format/src/alf.mts` 的 `LAYOUTS` / `readSection` / TOC 循环；
//   LZSS 解码 = `core/lzss.cpp` 的 `lzssDecode`（同一份生产实现）。
//
// ## 生命周期
//   `PluginHost::startAll()` 开头建（第一个 `start()` 之前 ⇒ 登记期可判定）；`mountScriptBins`
//   在 `start()` 期间追加；**`startAll` 末尾 `freeze()`**（此后 `add` / `addAlias` 一律返回 false；
//   宿主侧 `begun_` 门同时拒绝 `startAll` 之后的 mount）。
//   名字生命周期 = 索引（冻结后与进程同寿）⇒ `nameOf` 返回的 `const char*` 可被 Phase 2b 的
//   热路径直接持有（`InstrHit::script`）。
//
// ## 已知边界（复审 F4 / F5）
//   · **名字字段宽度**：索引按 TOC 的 `filName`（S4 = **64 B**）读；`engine_marker.cpp` 按 FileDB
//     条目的 **80 B** 读到 NUL。本安装树 25,080 条名字**最长 20 B**、非 ASCII 0 条 ⇒ 无实际影响。
//     若将来某条名字把 64 B 填满且无 NUL，marker 会把后续字段首字节读进名字、索引则截断 ⇒ 该条
//     按名字查不到（登记期 TypeError，**响亮**，不是静默永不命中）。
//   · **S5 布局未取证**：S5 的区号位置（`addonPos - 4`）是**对称推断**（本安装树全是 S4，没有样本）。
//     ⇒ S5 只建 `id → name`，**不参与 `name → id`**（`add(..., lookup_by_name=false)`）；S5 的插件
//     订阅走旧的按名字匹配。这样即使区号推断错了，也不会把条目挂到错误的区、产生"装上了但永不命中"。
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace lift {

class Vfs;

// id 的高 8 位 = 区号（与 `engine_marker.cpp` 的 `volume` 同一条）。
inline constexpr std::uint32_t kScriptIndexZoneCount = 256;
// id 的低 24 位 = 文件表下标（引擎自己也是 `id & 0xFFFFFF`）。
inline constexpr std::uint32_t kScriptIndexMaxEntriesPerZone = 1u << 24;
// ★ 0 **不是**哨兵：`id = 0` 是合法的根 id（`SYSTEM4.BIN`，见 `engine_marker.cpp:319-325`）。
//   本索引的"没有"用 `bool` / `kNoName` 表示。
inline constexpr std::uint32_t kScriptIdNone = 0xFFFFFFFFu;

/** 一次 `buildScriptIndex` 的读数（只进一次性 stderr / 报告，⛔ 不进 test 断言）。 */
struct ScriptIndexStats {
    std::uint32_t root_entries = 0;    // SYS4INI.BIN 的文件表条数（= zone 0 的 count）
    std::uint32_t append_files = 0;    // 成功解析的 APPEND*.AAI 个数（不含 S4AI 合成件）
    std::uint32_t append_entries = 0;  // 这些 APPEND 的文件表条数之和
    std::uint32_t entries = 0;         // 索引里的条目总数（根 + 区；不含后来的 mount）
    std::uint32_t named = 0;           // 名字非空的条目数（S5 只建 id→name 的条目也计入）
    std::uint32_t synthetic_skipped = 0;  // 见到的 S4AI 合成件个数（由 mount 追加，这里跳过）
    std::vector<std::string> warnings;   // 逐条可读的降级原因（一个 APPEND 坏 = 一条）
};

/**
 * `name ↔ id` 索引（只增不改；建好之后只读）。
 *
 * ★ 同一个名字可能在根表与某个 APPEND 区同时存在（`tools/test/emulator-new-aai.test.mjs`
 *   的夹具就是拿这个形状钉"基础优先"）⇒ **先到者赢**：`buildScriptIndex` 按
 *   "区 0 → 区 1..255 升序" 添加，⛔ 不做"同名多 id 全部订阅"（那会让一条 `ctx.at` 变成 N 条
 *   Entry，且 `Tick.now.script` 无法区分）。
 */
class ScriptIndex {
public:
    void clear();
    /**
     * 冻结：`PluginHost::startAll()` 末尾调用（所有 `start()` 已跑完、mount 已追加完）。
     * 之后 `add` / `addAlias` **一律返回 false** —— 这是"`startAll` 之后索引不再变"的执行器
     * （⛔ 只写在注释里不算）。`clear()` 解冻（只允许构建前用）。
     */
    void freeze() { frozen_ = true; }
    bool frozen() const { return frozen_; }
    /**
     * 登记 `(zone, index) → name`（UTF-8）。`index` = 文件表下标，必须与引擎的 id 规则一致。
     * `lookup_by_name` = false ⇒ 只登记 `id → name`（S5 未取证布局用；⛔ 不进 `name → id`）。
     * 同一个 `(zone, index)` 重复登记：同名 ⇒ true（幂等）、异名 ⇒ false（形状冲突）。
     * 冻结后 ⇒ false。
     */
    bool add(std::uint32_t zone, std::uint32_t index, std::string name, bool lookup_by_name = true);
    /**
     * 只按名字登记一条别名（不占文件表下标；`mountScriptBins` 用它追加 `$6$<name>` 与裸名）。
     * 已存在的名字**不覆盖**（根 / 先到的区优先）。空名 / 冻结后 ⇒ false。
     */
    bool addAlias(const std::string& name, std::uint32_t id);
    /** 精确 `name → id`（区分大小写；与引擎 `Tick.now.script` 的名字逐字节同源）。未命中 ⇒ false。 */
    bool findId(const std::string& name, std::uint32_t* id) const;
    /** `id → name`；没有该 id / 名字为空 ⇒ nullptr。生命周期 = 索引。 */
    const char* nameOf(std::uint32_t id) const;
    std::uint32_t zoneCount(std::uint32_t zone) const;
    std::uint32_t count() const { return entries_; }
    std::uint32_t namedCount() const { return named_; }
    bool empty() const { return entries_ == 0; }

private:
    static constexpr std::uint32_t kNoName = 0xFFFFFFFFu;
    // `zone_names_[zone][index]` = `names_` 的下标（`kNoName` = 该下标还没登记）。
    std::vector<std::vector<std::uint32_t>> zone_names_;
    std::deque<std::string> names_;                  // 稳定地址（`nameOf` 的 const char*）
    std::unordered_map<std::string, std::uint32_t> by_name_;
    std::uint32_t entries_ = 0;  // Σ zone_names_[z].size()
    std::uint32_t named_ = 0;    // 非空名字的条目数
    bool frozen_ = false;        // `freeze()` 之后 add / addAlias 一律 false
};

/**
 * 从 VFS 一次建好索引：`SYS4INI.BIN`（根）+ 当前目录 `*.AAI`（区）。
 *
 * 失败语义（调用方按"索引不可用"处理）：
 *   · 根读不到 / 根 TOC 解析不了 / 根 0 条 ⇒ **返回 false + error**（调用方退回按名字匹配 +
 *     一行响亮的 stderr；⛔ 不静默变成一个"所有名字都找不到"的索引）；
 *   · 单个 APPEND 读不出 / 形状不对 ⇒ 记 `stats->warnings` **继续**（其它区照常可用）；
 *   · 插件合成的 `S4AI` ⇒ 跳过（由 `mountScriptBins` 追加），计入 `synthetic_skipped`。
 *
 * 只解析 S4 / S5 两种布局（`alf.mts` 的 `LAYOUTS`；本安装树全是 S4）。认不出的签名 ⇒
 * 当作一个坏的 APPEND 记 warning（根则直接失败），⛔ 不猜格式。
 */
bool buildScriptIndex(const Vfs& vfs, ScriptIndex* out, ScriptIndexStats* stats, std::string* error);

}  // namespace lift
