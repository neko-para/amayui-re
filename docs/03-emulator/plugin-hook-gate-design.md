# 插件 hook 的 O(1) 派发门设计（2026-12-10）

> 状态：设计稿，未实现；输入口径 = REQ-01M9DWBT2FWCK0917TF2TX0Y83 + 用户 2026-12-10 裁决
> 读数来源 = .tmp/plugin-profile/alchemy-lag-report.md
> 范围：`apps/emulator-lift`（`src/host/instr_hook.{h,cpp}` · `src/core/` 新增索引模块 · `src/plugin/plugin_host.cpp` ·
> `src/ui/script_quickjs.cpp` · `scripts/plugins/plugin.d.ts`）。
> 起点 = 用户要的 **O(1) BIN / opcode 门**（需求单的「用户裁决」1–3），⛔ **不是**读数报告 §8 的负缓存候选
> （那条已由"启动期固定索引 + 拒绝 `{script}` 单键"取代）。
> 口径：AGENTS §18（测试不是常驻门禁；验证用已有产品路径）/ §12.6（墙钟要同机交替、取中位）/ §10（读数不进 test）。

---

## 0 结论速览

| 问题 | 结论 |
|---|---|
| 无命中时最坏每指令读 guest | **3 次**（`engine` / `cur` / `frame+0x3C`）——条件是"这个 BIN 没有任何订阅"**且**没有全局 `{opcode}` |
| 被监听 BIN 但未命中 | **5 次**（pos 形：+`body`/`pc`；opcode 形：+`pc`/`opcode`） |
| 真命中（门通过） | **10–11 次**（现有 `sampleFrame` 的 10 读全部回来，但只在这一拍） |
| 名字解析 | **0 次**（`id → 名字` 改查启动索引，不再是 5+ 次 guest 读 + CP932 + 两次分配） |
| BIN 查表 | **1 次哈希查找**（id → gate slot；1 + 探测 ≤3，load ≤ 0.5） |
| opcode 查表 | 1 次掩码字载入（1024-bit 里的一个 word）；**只有该槽 / 全局存在 opcode 条目时才读 `rd32(pc)`** |
| pos 查表 | **点集线性扫描 ≤10 次比较**（n_bin<10，典型 1–3）；另有临时 range（典型 0–1 条） |
| `once` / `waitAny` / `ctx.off` 的增删 | **编辑点整表 `rebuildGate`**（O(n log n)，n ≤ 几百、µs 级；用户 2026-12-10 第二版明确允许）；probe 侧 **0 原子 / 0 锁**（§7.1） |
| 一次性内存 | ≈ 0.6 MB（名字索引，与门无关）+ ≈ **2 KB**（门：n_slots<10 的槽 + 哈希）；见 §3.4 |

**一句话**：把"每条指令先采 10 格再逐条比"换成"先采 3 格 → 查这张 BIN 有没有人在等 → 有才继续采"。

> ★ **2026-12-10 补充裁决**（见 **§13**）：① 重复的 `g_active` 判定只保留**入口**一处（§13.1）；
> ② `cpu_ptr` / `cpu.mem` 的纯判空降级为 `assert`（§13.2）；③ **删除 `tick.patch` 与整条 one-shot
> 恢复链**，只保留 scriptlet 的**窄的、非公开**一次性重定向（§13.3）⇒ §4 的第 ④ / ⑰ 步、§5 的
> 5.3 / 5.13 / 5.16 作废。**本节的 3 / 5 / 10–11 读结论不受影响**（§13.3.5：删 patch 省的是命中路径代码，
> 不是 guest 读）。
>
> ★ **2026-12-10 区间形态裁决**（见 **§14**）：④ `ctx.at` **拒绝** `{script,lo,hi}`（只允许 `pos` /
> `script+opcode` / `opcode`），`ctx.once` / `ctx.waitAny` **保留**区间且 `hi − lo ≤ 0x1000`（§14.1）。
> 读次数不变。
>
> ★ **2026-12-10 模型三版定稿**（用户质疑 1/2 + 第三版裁决，见 **§3.2–§3.4 / §4 / §7**）：
> **"点 = `[p,p+1)` 区间"是错的** —— 每个 BIN 的 `at` 只剩**有限个单点**（用户口径 `n_bin < 10`）
> ⇒ 门 = **哈希槽 + 点集 + 临时 range**，**没有**区间合并 / `kMaxIntervals` / `pos_always`。
> **编辑点保留整表 `rebuildGate`**（用户第二版："编辑部分可以接受做额外工作"），优化只压在**未命中路径**；
> **并发 = 单线程 L0**：音频线程不支持插件 ⇒ `lift_instr_hook` 在 `cpu.audio_feeder` 时**直接早退**（§4），
> 门**无锁、无原子、无 seqlock**（§7.2）。

---

## 1 目标 / 非目标 / 不变量

### 1.1 目标

1. 读数报告 §7.2 的 0.57–0.64 µs/次（`{script}` 未命中）与 G2 的 285 ns/次（pos/opcode 形未命中）
   都要降到"接近一次查表"的量级：**无命中的每指令成本不再随订阅数增长**。
2. 命中路径的**语义逐位不变**（`hits` / `on_hits` 顺序 / `Tick.now` / `tick.edit.local` / scriptlet）；`tick.patch` 面按 §13.3 整体删除（2026-12-10 补充裁决）。
3. 索引生命周期与用户裁决一致：**启动期建一次**（`SYS4INI.BIN` + `APPEND0N.AAI` + `start()` 期 mount 的 zone-6），
   **不支持运行期追加 / 重载**，**不用运行时 cache**。

### 1.2 非目标（明确不做）

- ⛔ 让"每条指令都命中"的订阅变便宜（`{script}` 单键已**拒绝**；命中 = 全量派发 + JS，见 §9）。
- ⛔ 缓存 guest 状态（engine / 帧记录指针 / body）跨指令复用 —— 那正是"运行时 cache"，且 body 会随
  `call-script` 换帧而变。
- ⛔ 运行期重扫 BIN 索引 / 重载索引 / 按拍失效。
- ⛔ 每指令加锁 / 原子 RMW / seqlock / 引用计数：**单线程 L0**（§7.2）下这些全都不需要。
- ⛔ 改 `pos` 坐标系 / `where` 的匹配语义 / `tick.edit.local` 与 `tick.scriptlet` 的窗口。

### 1.3 硬不变量（门必须满足）

> **门通过 ⟺ 这一拍至少有一条 Entry 会命中**（在 `id`/`pos`/`opcode` 可读的前提下）。**没有例外**。

新模型（§3.3）里没有"表满 / 溢出 / 保守放行"这类状态：点集、临时 range、opcode 掩码、`any_pos` 四者都精确
（点集 ⟺ `{script,pos}` 覆盖；range ⟺ `once`/`waitAny` 的区间；掩码 ⟺ `{script,opcode}`；`any_pos` ⟺ `{script}`）。
⇒ `n_hits == 0` 的守卫（`instr_hook.cpp:1293`）仍然保留，但**正常路径上不会靠它兜底**。
推导见 §3.3；`*` = 若 runtime 保留 `InstrHookForm::Script`，见 §11-③。

---

## 2 采样序列：现状 10 读 → 门 3 读（有全局 `{opcode}` 时 4–5 读）

### 2.1 现状（`src/host/instr_hook.cpp:384-408` 的 `sampleFrame`，逐条编号）

| # | 读 | 用途 | 新设计里 |
|---|---|---|---|
| 1 | `rd32(0x55E1BC)` = `engine` | 定位单例 | **门（保留）** |
| 2 | `rd32(engine+0x5D880)` = `cur` | 帧槽 | **门（保留）** |
| 3 | `rd32(frame+0x00)` = `body` | `pos` 换算 | 延后：只在"这条 BIN 被监听"或 dispatch sink / scriptlet 时才读 |
| 4 | `rd32(frame+0x04)` = `pc` | `pos` / opcode / scriptlet | 同上（全局 `{opcode}` 时必读） |
| 5 | `rd32(frame+0x3C)` = `id` | 脚本身份 | **门（提前到 #3 之前）** |
| 6 | `rd32(frame+0x08)` = `int_count` | locals 视图 | **命中后**（`InstrHit` / capture / patch 都要） |
| 7 | `rd32(frame+0x20)` = `int_base` | 同上 | **命中后** |
| 8 | `rd32(frame+0x14)` = `ptr_count` | 同上 | **命中后** |
| 9 | `rd32(frame+0x2C)` = `ptr_base` | 同上 | **命中后** |
| 10 | `rd32(engine+0x5EC8C)` = `key`（best-effort） | ENC/DEC | **命中后** |
| 11 | `rd32(pc)` = `opcode`（`has_opcode_entry` 时） | `{opcode}` | **按桶掩码决定**（见 §3.3 / §4 第 ⑫ 步） |

外加每拍必跑的：`restorePendingLocked()`（空表 = 一次 `empty()`）、`scriptletSettle`（空栈 = 一次 `empty()`）、
`has_dispatch_sink` 的逐 sink 回调（当前**生产里没有任何 sink 设 `wants_dispatch`**，见 §5.7）、
以及每条 Entry 的 `matchEntry`（`instr_hook.cpp:1230` 的循环）。

### 2.2 新设计的序列（读次数）

| 路径 | 读（guest） | 说明 |
|---|---:|---|
| `g_active == false` | **0** | 同今天（`instr_hook.cpp:1190`） |
| 有 hook，门为空（无槽、无全局 opcode）且**无** dispatch sink / scriptlet | **0** | probe **第一步**就直接返回（2026-12-10 起不再有"先恢复"那一步，§13.3） |
| 门为空但**有** scriptlet active 栈 | **3** | `engine`/`cur`/`pc`（`scriptletSettle` 只需要它） |
| 门为空但**有** dispatch sink | **4** | `engine`/`cur`/`body`/`pc`（`on_dispatch` 要判"是不是脚本体里的指令"） |
| `id` **不在任何槽**，无全局 opcode | **3** | `engine`、`cur`、`id` —— 这一档是 alchemy-helper 在 FIELD 的路径 |
| 没有槽、只有全局 `{opcode}` | **4** | `engine`、`cur`、`pc`、`opcode`（⛔ 不读 `id`） |
| `id` 不在槽，但存在全局 `{opcode}` | **5** | 上 3 + `pc` + `opcode` |
| `id` 在槽里，只有点，pos 不命中 | **5** | +`body`、`pc` |
| `id` 在槽里，只有 opcode 条目，opcode 不命中 | **5** | +`pc`、`opcode`（`body` 只在掩码命中后才读） |
| `id` 在槽里，pos+opcode 都有，且存在全局 opcode | **6** | 最坏未命中 |
| **门通过**（真命中） | **10–11** | 5 + 5（locals/key）+ `body`（opcode 形）/ opcode（如果还没读） |
| 名字（`Tick.now.script` / `InstrHit::script`） | **0** | 启动索引指针；旧的 `frameName` 只留给退化路径 |

> ★ 3 次读的这 3 格在**同一页**（`Engine+0x5D880` / `Engine+0x5D894+0x78*cur` / `Engine+0x5EC8C` 附近）；
> 剩下的 `pc` 指向脚本体（另一块 2 MB 区），`locals` 指向 local 池 —— 所以"少读 7 次"省的正是
> 最容易 cache-miss 的那几格。

### 2.3 为什么顺序是 `engine → cur → id → (槽) → body/pc → opcode → pos → locals/key`

1. **`id` 先于 `body`/`pc`**：`id` 在帧记录 `+0x3C`，和 `body`（`+0x00`）同一页；先读 `id` 能让"没人在等这本脚本"
   的指令在第 3 次读就结束（今天它要先把 10 格全采完才轮到第一个 Entry 比较）。
2. **`body`/`pc` 只为 pos / opcode / scriptlet / dispatch sink 付**：没有 pos 条件的槽不读 body。
3. **`opcode` 最后**：它是唯一"读 `pc` 处的字节"的读（`pc` 在脚本体，冷缓存），且**只有**
   `槽.opmask ≠ 0 || 全局.opmask ≠ 0` 时才读 —— 这把"只要有一个 `{opcode}` 就每拍读"（`instr_hook.cpp:1224`）
   收窄成"只有真关心 opcode 的那一层"。
4. **locals / key 只在门通过之后**：它们是 `InstrHit` 的字段，只有命中才有读者。

---

## 3 数据结构

### 3.1 启动期 BIN 索引（`ScriptIndex`，一次建好、之后只读）

来源（用户裁决 2/3）：`SYS4INI.BIN`（根 TOC，S4IC + LZSS 目录区）+ `APPEND01..05.AAI`（区索引；
本机 `links/install` 里 5 个都在，`SYS4INI.BIN` = 446,558 B）+ `start()` 期 `mountScriptBins` /
`mountScriptFiles` 合成的 zone-6（`0x06000000 | i`，`plugin_script_bins.cpp:16`、`plugin_host.cpp:551`）。
**没有运行期追加**（`mountScriptBins` 的门就是 `start()`；见 `plugin.d.ts:464-471`）。
★ 区号取 **AAI 头里的区号**（不是文件名里的数字）—— 实现时对一次（`APPEND01..05` 的区号是否恰为 1..5
本稿未取证）。

```cpp
// core/script_index.h（新；纯数据 + 纯函数，只依赖 core/vfs + core/lzss + core/cp932）
constexpr std::uint32_t kMaxZones = 256;          // id 的高 8 位 = 区号（engine_marker.cpp:52 的 volume）
constexpr std::uint32_t kNoScriptId = 0xFFFFFFFFu; // 哨兵：⛔ 不能用 0（0 是合法根 id = SYSTEM4.BIN）

struct ScriptIndex {
    // ★ 2026-12-10：本结构**只服务名字**（注册期 name→id、命中时 id→名字）。
    //   "id → 门槽"是另一张**稀疏**小表（§3.2），只为被监听的 BIN 建槽 —— 两者不共用下标。
    std::uint64_t zone_span[kMaxZones];   // (base << 32) | count；count == 0 ⇒ 该区未知
    std::uint32_t name_count;             // Σ zone_count（≈ 2.5–3 万；名字空间大小）
    // id → 名字偏移（UTF-8，口径 = `MarkerSampler::resolveName`：CP932 → UTF-16 → UTF-8；
    // zone-6 条目带 `$6$` 前缀 —— 与引擎给 `Tick.now.script` 的名字逐字节相同）
    std::string names;                    // Σ(len + 1)
    std::vector<std::uint32_t> name_off;  // 名字下标（zone_base[z] + i）→ names 偏移
    // 注册期：name → id（按名字排序；只在 add 时二分，⛔ 不进热路径）
    std::vector<std::uint32_t> by_name;
    bool trusted = false;                 // 与引擎 FileDB 对过账（§6.3）
};
```

- **建表**：`PluginHost::startAll()`（`plugin_host.cpp:776`）**开头**、进入第一个 `runStartOne` **之前**。
  ⛔ 不能放进 `runStartOne`：`start` 回调有 2 ms JS / 20 ms 宿主安全网（`plugin_host.cpp:821-828`），
  446 KB 的 LZSS 目录区 + 2.1 万条名字解析会把第一个插件的 start 预算打爆 —— 那会变成"插件装载失败"。
- **zone-6 增量**：`mountScriptBins` 拿到 `ids`（`plugin_host.cpp:548-553`）之后**同步**把
  `$6$<name>` 追加进索引（名字是宿主自己造的，`plugin_script_bins.cpp:74-95`）⇒ 索引顺序天然一致，
  不需要再解析合成出来的 AAI。
- **冻结 = 执行器，不是注释（2026-12-10 复审 F1）**：`PluginHost::startAll()` 末尾调
  `ScriptIndex::freeze()`（此后 `add` / `addAlias` 一律 false）；`mountScriptBins` / `mountScriptFiles`
  的**宿主侧**另判 `begun_`（`startAll` 末尾才置 true）⇒ `startAll` 之后的 mount（`ctx.task` 的
  异步续段、`ctx.once` 的 `.then` 等）**当场失败**（JS 侧 TypeError），⛔ 不是"挂上了但引擎 boot
  早已枚举完 AAI ⇒ 永不命中"。`by_name_` 在冻结后不可变（Phase 2b 的 `nameOf` 热路径依赖它）。
- **S5 布局的区号未取证（复审 F5）**：S5 的区号位置（`addonPos - 4`）是对称推断，本安装树没有
  S5 样本 ⇒ S5 只建 `id → name`、**不参与 `name → id`**（保守：宁可用旧的按名字匹配，也不把条目
  挂到推断错的区）。S4 路径不受影响。
- **内存**：`name_off` 4·M + `by_name` 4·M + `names` ≈ M·(平均名字长 + 1)。M ≈ 25.5k（根 21,109 +
  APPEND01..05 解出的条目 + zone-6 ≤ 256）⇒ 名字按平均 16 B 算 ≈ 410 KB，总 **≈ 0.6 MB**；
  最坏（每条名字都 64 B）≈ 1.7 MB。一次性的，不进热路径。★ **它的大小与"门"无关**：门只有 <20 KB（§3.4）。

**名字优先序**：同一个名字可能在根表与某个 APPEND 区同时存在（`tools/test/emulator-new-aai.test.mjs:128-131`
的夹具就是拿这个形状钉"基础优先"）⇒ 解析规则 = **区号 0 优先，然后区号 1..255 升序**，与文件系统的装载优先
一致；⛔ 不做"同名多 id 全部订阅"（那会让一个 `ctx.at` 变成 N 条 Entry，且 `Tick.now.script` 无法区分）。

### 3.2 `id → gate slot`：**小哈希**（只有被监听的 BIN 才有槽）

> ★ **2026-12-10 改写**（用户质疑 2）：`at` 是"关键逻辑节点"的订阅，**每个 BIN 的点有限**（用户口径：`n_bin < 10`，
> 不太可能 > 10）。⇒ 门的槽表是**稀疏小表**（只为"有订阅的 id"建槽），不是全 id 空间的映射。
> 表本身由 `rebuildGate`（§7.1）**整表重建**——编辑点做这点额外工作是用户允许的（2026-12-10 第二版裁决）。

| 方案 | 内存 | 最坏查找 | 结论 |
|---|---|---|---|
| 全局 bitset（按 32-bit id） | 4 GiB / 8 = **512 MB** | 1 load | ⛔ 不可行（值域大） |
| 两级 zone 表 + 稠密 `slot_bucket`（**旧稿**） | `zone_span` 2 KB + 26 KB 稠密表 | 3 次 dependent load | ⛔ 旧模型要"全 id 空间 → 槽"；槽只为监听者建 ⇒ 26 KB 与两层查表都是白付 |
| 排序数组 + 二分（≤10 项） | 10 × 8 B = 80 B | ≤4 次比较 | ✅ 更省内存；但每次 rebuild 都要排序（n<10 无所谓） |
| **开放寻址（id → gate slot，容量 2×n_slots）** | 哈希表 ≈ 2·n_slots × 4 B ≈ **80 B**（n=10） | 1 + 探测（load ≤ 0.5 ⇒ 典型 1、最坏 3） | ✅ **推荐**：O(1) 期望、无节点分配、rebuild 时重填 |

```cpp
// gateSlotOf：热路径唯一一次查表（1 次数组访问 + 1 次比较，最坏 3 次探测）
// g.hash_[h] 存 `slot + 1`（0 = 空）；槽本体在 g.slots[slot]；两张表都由 rebuildGate 整表重填
int gateSlotOf(const InstrGate& g, std::uint32_t id) {
    std::uint32_t h = (id * 2654435761u) & (g.hash_mask);    // 1 次乘法 + 1 次与
    for (int probe = 0; probe < 3; ++probe, h = (h + 1) & g.hash_mask) {
        const std::uint32_t e = g.hash_[h];
        if (e == 0) return -1;                               // 空桶 ⇒ 没有订阅
        if (g.slots[e - 1].script_id == id) return static_cast<int>(e - 1);
    }
    return -1;                                               // load ≤ 0.5 ⇒ 正常到不了这里
}
```

- `rebuildGate` 按 Entry 表里**首次出现顺序**分配槽号（`slot = 0,1,2…`），哈希表容量 = 下一个 ≥ `2·n_slots` 的 2 的幂
  （`hash_mask = cap - 1`）；`n_slots = 0` ⇒ 两张表都空，门在 ⑧ 直接返回。
- 探测上限写死 3：load ≤ 0.5 时线性探测的期望 ≤1.5 步；写死上限让热路径无循环上界风险
  （真撞到 3 次还找不到 = 建表逻辑坏了 ⇒ 返回 miss 并**一次** warn，⛔ 不静默漏命中）。
- ⛔ 不用 `std::unordered_map`：节点 + 哈希间接，且不能内联进 probe；⛔ 不用全局位图（值域大）。

### 3.3 门：**点集** / 临时区间表 / opcode 掩码（无合并、无溢出、无保守放行）

```cpp
constexpr std::uint32_t kOpmaskWords = 32;   // 1024 位（128 B/槽）

struct Point {                  // 一条 `{script, pos}` 订阅（`ctx.at` 只产生它）
    std::uint32_t pos;
    std::uint32_t entry_id;
};
struct TempRange {              // 一条 `once` / `waitAny` 的 `{script, lo, hi}` 臂（**临时侧**，命中即撤）
    std::uint32_t lo, hi;
    std::uint32_t entry_id;
};

struct BinSlot {
    std::uint32_t script_id = 0;         // 诊断
    bool any_pos = false;                // 有"既无 pos 也无 opcode"的条目（只有 `InstrHookForm::Script`，若保留）
    std::uint32_t opmask[kOpmaskWords] = {};  // 本 BIN 里 `{script,opcode}` 的并集（rebuild 时清零重算）
    std::vector<Point>     points;       // 按 pos 升序；**n_bin < 10**（典型 1–3）
    std::vector<TempRange> ranges;       // 按 lo 升序；只给 `once` / `waitAny`，典型 0–1 条
};

struct InstrGate {                   // ★ 只在主线程读写（§7.2），**无并发保护**
    bool index_untrusted = false;    // **唯一**退路（§6.3）：索引与引擎 FileDB 对不上 ⇒ 走旧全量 probe
    std::uint32_t n_slots = 0;
    std::uint32_t hash_mask = 0;     // = hash_.size() - 1（2 的幂 - 1）
    std::vector<BinSlot> slots;      // 大小 = n_slots（rebuild 时 resize）
    std::vector<std::uint32_t> hash_;  // 开放寻址：0 = 空，否则 `slot + 1`
    std::uint32_t opmask_global[kOpmaskWords];  // `{opcode}`（无 script）
};
```

> ★ **为什么这里用 `std::vector` 是安全的**：门只在**主线程**读写（§7.2 的 L0 结论 + `lift_instr_hook` 的
> `audio_feeder` 早退），probe 与 `rebuildGate` 不会并发 ⇒ 不需要定长数组、不需要 seqlock、不需要任何原子。
> 上一版（用户质疑 1/2 之前）为了"读者无锁"选过定长数组 + seqlock，**已按 2026-12-10 第三版裁决删除**。

**点集（主索引）**
- `{script,pos}` → `points` 里一条 `{pos, entry_id}`，`rebuildGate` 时按 `pos` 升序**重排**（n<10）。
- 查：`for (const Point& p : points) if (p.pos == pos) return true;` —— **≤ n_bin 次比较**（用户口径 <10；
  典型 1–3）。也可以二分（≤4 次比较），**实现只选一种**，⛔ 不要两套。
- ⛔ **没有**区间合并、`kMaxIntervals`、`pos_always`、"槽满保守放行" —— 点就是点，放行必须精确。

**临时区间表（`once` / `waitAny` 专用）**
- `{script,lo,hi}` 只来自 `once` / `waitAny`（§14.1：`at` 拒绝区间）⇒ 进 `ranges`，**不进点集**。
- 命中即撤（`once` 撤自己、`waitAny` 撤整组）⇒ 绝大多数时间这张表是**空**的（Run 里同时活着的等待 ≤ 个位数）。
- 查：线性扫 `ranges`，成本 = 该 BIN 上的临时 range 数（典型 0–1；`waitAny` 的 32 条臂落在**同一本**脚本时最多 32，
  那是 `waitAny` 本身的成本，且命中后整组撤掉）。宽度上限 `hi − lo ≤ 0x1000` 仍在登记期校验（§14.1-3）。

**`rebuildGate` 重建什么（每次 AddEx / Remove / ReleaseOwner / Clear 尾部）**
1. `slots.resize(n_slots)` 并**重置每个槽**（`points.clear()` / `ranges.clear()` / `opmask` 清零 / `any_pos = false`），
   `hash_` 按 Entry 首次出现顺序重填（`id → slot`）；
2. 每条 Entry 按 form 落位：`Pos` → 该槽 `points`；`Opcode`（无 script）→ `opmask_global`；
   `Opcode`（有 script）→ 该槽 `opmask`；`Range` → 该槽 `ranges`；`Script`（若保留）→ `any_pos`；
3. 每槽 `points` / `ranges` 排序；**不做区间合并、不做任何"旧值保留"**（⛔ 不是增量，是重建）。
- 复杂度 O(n log n)（n = Entry 数，≤ 几百；实际几十），**µs 级**。**编辑点做这点额外工作是用户明确允许的**
  （2026-12-10 第二版裁决：`{script,lo,hi}` 那条"编辑点可以多做事，重点在未命中路径"）。
- ⛔ 不需要任何并发保护（L0，§7.2）。

**opcode 掩码 / `any_pos` 怎么来**：都在 `rebuildGate` 里从 Entry 表**整体重算**（`|=` 逐条）——
不做 per-bit 计数、不做增量加/减（那正是上一版为了 O(1) 编辑引入的复杂度，**已删**）。

**`any_pos` 的归属（写死）**
- `any_pos` = 该槽有"**既没有 pos 也没有 opcode**"的条目 —— 只有 `InstrHookForm::Script`（`{script}` 单键，
  若 §11-3 保留 runtime form）。
- **`{script,opcode}` 不置 `any_pos`**：它由 `opmask` 判；置了就等于"整本脚本放行"、每拍全量派发 ——
  那正是拒绝 `{script}` 的理由。`{opcode}`（无 script）根本没有槽，进全局 mask。

**门的判定（精确，无超集）**
```
pass = false
if (slot) {
    if (slot.any_pos) pass = true
    else if (!slot.points.empty()) pass = pointHit(slot, pos)        // ≤ n_bin 次比较
    if (!pass && !slot.ranges.empty()) pass = rangeHit(slot, pos)    // 只在有等待时非空
    if (!pass && slot.opmask 非全 0 && opcode_ok) pass = bit(slot.opmask, opcode)
}
if (!pass && 全局 opmask 非全 0 && opcode_ok) pass = bit(gate.opmask_global, opcode)
```
- **为什么精确**：点集 ⟺ `{script,pos}` 覆盖；`ranges` ⟺ `once`/`waitAny` 的区间覆盖；`opmask` ⟺
  `{script,opcode}` 的 opcode 相等；`any_pos` ⟺ `{script}` 恒真。四者取或，再与全局 `{opcode}` 取或。
- **opcode 掩码位宽 = 1024**（`kOpmaskWords = 32`，128 B/槽）：`where.opcode` 是 32 位，引擎派发表是 1024 槽；
  ⛔ 不要"截断到 256 位"（`{opcode: 0x1c1}` 会静默永不命中）。★ 位宽仍留在 §11-④ 请裁决。

### 3.4 内存 / 复杂度总账（定稿：rebuild + 点集）

| 结构 | 大小 | 写频 | 读频 |
|---|---|---|---|
| `ScriptIndex`：`names` + `name_off` + `by_name` | ≈ 0.6 MB（最坏 1.7 MB；**与门无关**） | 启动一次（mount 追加尾部） | 注册期 + 命中时取 `const char*` |
| `ScriptIndex.zone_span[256]` | 2 KB | 启动一次 | 命中时 `nameOf(id)` 1 次 |
| `gate.slots`（`BinSlot`：掩码 128 B + 两个 `vector` 头 + 头 ~16 B） | `n_slots` × ~160 B（n<10 ⇒ **≈ 1.6 KB**）+ 点 ≈ 80 B + range ≈ 几十 B | **rebuild 时整表重填** | 每指令 1 次哈希查找 |
| `gate.hash_` | 2 的幂 ≥ 2·n_slots × 4 B（n<10 ⇒ **≈ 128 B**） | rebuild | 每指令 1 次 |
| `opmask_global` | 128 B | rebuild（从 Entry 表重算） | 有 `{opcode}` 时每拍 1 次 |

**复杂度口径（按"未命中路径优先"）**

| 面 | 复杂度 | 说明 |
|---|---|---|
| **probe 未命中（主战场）** | **3 次 guest 读**（`engine`/`cur`/`id`）+ **1 次槽查找**（哈希，≤3 探测）+ **1 次 opcode 掩码载入**（仅当有 opcode 兴趣）+ **点集 ≤10 次比较** | 这是定稿要压的东西；与订阅数无关、与区间无关 |
| probe 命中 | 再加 5 读（locals/key） | 只在真命中那一拍 |
| **编辑点**（`AddEx` / `Remove` / `off` / `once` / `waitAny` / owner 收口 / `clear`） | **O(n log n) 整表 rebuild**（n = Entry 数，≤ 几百、实际几十；**µs 级**） | **允许**：用户 2026-12-10 第二版裁决"编辑部分可以接受做额外工作" |

- 内存**下界** = 0（没有插件时 gate 全空，probe 在 `lift_instr_hook` 入口就被挡掉）；
  **上界** ≈ 名字索引 0.6 MB + 门 ≈ 2 KB（n_slots<10）≈ **0.6 MB**（大头永远是名字索引）。
- ⛔ 定稿**保留** `rebuildGate`（不是增量索引）、**删除**了 `kMaxIntervals` / `pos_always` / 区间合并 /
  `gate_version` / seqlock / 定长数组上限（这些是中间版本的东西，见 §3.2 的注与 §7）。

### 3.5 与"启动期 name→id 索引"的关系：**一份索引 + 一张稀疏门表**

- `ScriptIndex` 一份：`name → id`（注册期）与 `id → 名字`（命中时的 `Tick.now.script`）；生命周期 = 启动一次。
- 门的 `id → gate slot` 是**运行时稀疏表**：只为"有订阅的 BIN"建槽（`n_bin < 10`），键是 `id`、值是槽号
  ⇒ 它不复制名字、不复制索引；`mount` 只动 `ScriptIndex`，门槽由 `rebuildGate` 从 Entry 建 ⇒ **没有第二套失效路径**。
- ⛔ 不要把门表做成全 id 空间的稠密数组（旧稿的 `slot_bucket`）：26 KB + 两层查表，换来的只是
  "查一个几乎总是 miss 的 id"——而实际只有 <10 个 id 被监听。
- `mountScriptBins` 的 zone-6 追加只影响 `ScriptIndex`（名字 / id）；门的槽由 `rebuildGate`（§7.1）按 Entry 表重建，不手工维护。

---

## 4 快速路径伪代码（`instrHookProbe` 的新开头）

> ★ **2026-12-10 补充裁决（§13）改了三处**：第 ① 步（`g_active` 判定）**删除**（§13.1：只在入口保留）；
> `cpu.mem == nullptr` 的判空**改成前置条件 + assert**（§13.2）；第 ④ 步的 `restorePendingLocked()`
> 换成 scriptlet 的单槽 redirect 恢复（§13.3.3），第 ⑰ 步的 one-shot 应用段**删除**。
> ★ **2026-12-10 模型定稿（§3.2–§3.4）**：第 ⑧–⑬ 步是"**哈希槽 + 点集 + 临时 range**"（点不进区间表、
> 区间不合并）；唯一退路是 `gate.index_untrusted`（§6.3）。**并发 = 单线程 L0**：`lift_instr_hook` 在
> `cpu.audio_feeder` 时早退（下面第一段），`instrHookProbe` 只在主线程被调用（assert）。其余步骤与
> §2.2 的读次数**不变**。

```cpp
// ── 唯一入口（AOT 在 3 个脚本派发点注入）。★ 插件面只在主线程：音频 feeder 直接早退。
extern "C" void lift_instr_hook(void* cpu_ptr) {
    assert(cpu_ptr != nullptr);                                  // §13.2：前置条件
    lift::X86& cpu = *static_cast<lift::X86*>(cpu_ptr);
    if (lift::ageInsnProfileActive()) lift::ageInsnProfileTick(cpu);   // 原样（与插件面无关）
    // ★ 2026-12-10 第三版裁决：插件是纯游戏业务，**不感知其它线程**。
    //   probe 只在主线程；音频 feeder 的 IR 即使走到这 3 个派发点，**也不进插件面**。
    //   ⛔ 这不是"支持 feeder 并发"，是**前置条件**（§7.2）。
    if (cpu.audio_feeder) return;
    if (!lift::instrHooksActive()) return;
    lift::instrHookProbe(cpu);
}

void instrHookProbe(X86& cpu) {
    // ☆ 前置条件（§7.2）：**只在主线程**调用（`lift_instr_hook` 已保证 `!cpu.audio_feeder`）；
    //    debug 用 assert 钉住，release 下违反契约 = 与注册点并发读写（UB，用户接受）。
    assert(!cpu.audio_feeder);
    // ① 删除（2026-12-10，§13.1）：`g_active` 只在入口 `lift_instr_hook` 判一次。
    // ☆ `cpu.mem != nullptr` 是**前置条件**（§13.2：debug assert；⛔ 热路径不再判）。
    State& st = state();

    // ② 退化（唯一一种：索引与引擎 FileDB 对不上账，§6.3）+ 取门：
    //    `probeSlowPath` = 现在这 ~190 行原样搬走（它自己置 `st.mem` / 恢复 pending / 采样 / 名字解析）。
    //    ⛔ 不要在快路径上先恢复一遍再进慢路径 —— 会付两次。
    if (st.gate.index_untrusted) { probeSlowPath(cpu); return; }
    const InstrGate& g = st.gate;        // ★ L0（§7.2）：只在主线程读写，**无原子 / 无锁**

    GuestMemory& mem = *cpu.mem;
    st.mem = &mem;                                                  // ③ 原样（clear / scriptlet 恢复要用）

    // ④ ★ 2026-12-10（§13.3.3）：原 `restorePendingLocked()`（每条指令的恢复义务）删除；
    //    只剩 scriptlet 的单槽 redirect —— 只有它 arm 着时才有事做。
    if (st.redirect.armed) restoreScriptletRedirect();

    const ScriptIndex& ix = scriptIndex();                          // 启动期只读

    // ⑤ 定位帧：3 读里的前 2 个（#1/#2）
    std::uint32_t engine = 0, cur = 0;
    if (!read32(mem, kEngineSingletonGlobal, &engine) || engine == 0) return;
    if (!read32(mem, engine + kEngineCurOffset, &cur) || cur >= kFrameCount) return;
    const std::uint32_t frame = engine + kFrameBase + kFrameStride * cur;

    std::uint32_t body = 0, pc = 0, id = 0;
    bool have_pc = false;                       // pc 是否已读（opcode 分支只需要它）
    bool have_bp = false;                       // body/pc 是否都已读
    bool in_body = false;                       // 原 `instr_hook.cpp:1205` 的判据，只在需要时算
    const auto loadPc = [&]() -> bool {         // 1 读
        if (have_pc) return true;
        if (!read32(mem, frame + kFramePcOffset, &pc)) return false;
        have_pc = true;
        return true;
    };
    const auto loadBodyPc = [&]() -> bool {     // 最多 2 读（顺序与今天 sampleFrame 相同：body 先、pc 后）
        if (have_bp) return true;
        if (!read32(mem, frame + kFrameBodyBaseOffset, &body)) return false;
        if (!loadPc()) return false;
        have_bp = true;
        in_body = body != 0 && pc >= body && (pc - body) <= kMaxScriptBodyBytes;
        return true;
    };

    // ⑥ scriptlet active 栈：非空才需要 pc（`scriptletSettle` 只读 pc / cur）；判据与今天逐字相同
    //    （今天 = sampleFrame 之后立刻 scriptletSettle；空栈时它第一行就 return false）
    if (!st.scriptlets.empty()) {
        if (!loadPc()) return;
        if (scriptletSettle(pc, cur)) return;   // scratch 内部（或 arena 孤儿）⇒ 对外不可见
    }

    // ⑦ dispatch sink：**每一条**脚本指令一次（今天也在 body/pc 门之后；instr_hook.cpp:1208-1212）
    if (st.has_dispatch_sink) {
        if (!loadBodyPc()) return;
        if (!in_body) return;                   // 今天同一条门（:1205）
        for (const InstrHookSink& s : st.sinks)
            if (s.wants_dispatch && s.on_dispatch != nullptr) s.on_dispatch(s.user);
    }

    // ⑧ 门的静态空判：没有任何槽、也没有全局 `{opcode}` ⇒ 这条 run 没有订阅（只剩 dispatch sink）
    //    ★ L0（§7.2）：门只在主线程读写（`lift_instr_hook` 的 `audio_feeder` 早退 + 注册点都在 Run 侧），
    //      所以 ⑧–⑫ 是**裸读**：没有原子、没有重试、没有锁。
    const bool want_opcode_global = !opmaskEmpty(g.opmask_global);
    if (g.n_slots == 0 && !want_opcode_global) return;

    // ⑨ BIN 门：只有存在槽时才需要 id（全局 `{opcode}` 用不到它）
    if (g.n_slots != 0) {
        if (!read32(mem, frame + kFrameIdentityOffset, &id)) return;
    }
    // ★ 2026-12-10（用户质疑 2）：**1 次哈希查找**（≤3 探测），不再有 zone_span → slot_bucket 两层
    const int slot_index = (g.n_slots != 0) ? gateSlotOf(g, id) : -1;
    const BinSlot* b = (slot_index >= 0) ? &g.slots[slot_index] : nullptr;

    // ⑩ 没有槽、也没有全局 opcode ⇒ ★ 3 读快路径到此结束
    if (b == nullptr && !want_opcode_global) return;

    // ⑪ pos 门：只有"这个槽有 pos 条件"才需要 body/pc
    bool pass = false;
    const bool slot_has_pos = (b != nullptr) && (b->any_pos || !b->points.empty() || !b->ranges.empty());
    if (slot_has_pos) {
        if (!loadBodyPc()) return;
        if (!in_body) return;                   // 今天同一条门（:1205）——pos 只在脚本体里有意义
        const std::uint32_t pos_now = kScriptHeaderLen + (pc - body);
        if (!b->any_pos) {
            pass = pointHit(*b, pos_now);       // ≤ n_bin 次比较（点集；<10）
            if (!pass && !b->ranges.empty()) pass = rangeHit(*b, pos_now);   // 临时侧，典型 0–1 条
        } else {
            pass = true;                        // `{script}` 恒真（仅当 §11-3 保留该 form）
        }
    }

    // ⑫ opcode 门：**只有** 本槽关心 opcode 或 全局关心 opcode 时才付 rd32(pc)
    //    ★ `body` 延到"掩码命中之后"才读（opcode 只看 `pc`）：opcode 形未命中 = 5 读，不是 6
    std::uint32_t opcode = 0;
    bool opcode_ok = false;
    const bool slot_has_opcode = (b != nullptr) && !opmaskEmpty(b->opmask);
    if (!pass && (slot_has_opcode || want_opcode_global)) {
        if (!loadPc()) return;                  // 1 读（pos 分支已经读过 ⇒ 0 读）
        opcode_ok = read32(mem, pc, &opcode);   // 1 读
        if (opcode_ok) {
            if (slot_has_opcode) pass = opmaskTest(b->opmask, opcode);
            if (!pass && want_opcode_global) pass = opmaskTest(g.opmask_global, opcode);
        }
        if (pass) {                             // ★ 放行前必须过 body/pc 门（与今天同一条）
            if (!loadBodyPc()) return;
            if (!in_body) return;
        }
    }
    if (!pass) return;                          // ⑤–⑫ 的读到此为止

    const std::uint32_t pos = kScriptHeaderLen + (pc - body);   // 此刻 in_body 已成立

    // ⑬ 门通过 ⇒ 现在才付"其余的 5 读"（locals + key），并装配 Frame
    //    ★ **门通过 ⇒ 至少一条命中**（新模型没有"保守超集"：点集 / 临时 range / 掩码 / `any_pos` 都是精确的）。
    //      仍然保留 `:1293` 的 `n_hits == 0` 守卫（那是既有代码，不额外加判据）。
    //    ★ **必须补读 opcode**：本槽 / 全局存在 opcode 条目时，`matchEntry` 的 Opcode 分支要求
    //      `f.opcode_ok`（`:457-460`）。pos 命中而没读 opcode 的话，同一拍里"另一条 `{script,opcode}`
    //      也命中"会被静默丢掉 —— 这与今天的 `has_opcode_entry` 每拍先读（`:1224`）不等价。
    if (!opcode_ok && (slot_has_opcode || want_opcode_global)) opcode_ok = read32(mem, pc, &opcode);
    Frame f;
    f.engine = engine; f.cur = cur; f.body = body; f.pc = pc; f.id = id; f.pos = pos;
    f.opcode = opcode; f.opcode_ok = opcode_ok;         // 已读的复用，⛔ 不重读
    if (!read32(mem, frame + kLocalIntCount, &f.int_count)) return;
    if (!read32(mem, frame + kLocalIntBase, &f.int_base)) return;
    if (!read32(mem, frame + kLocalPtrCount, &f.ptr_count)) return;
    if (!read32(mem, frame + kLocalPtrBase, &f.ptr_base)) return;
    f.has_key = read32(mem, engine + kCodecKeyOffset, &f.key);
    st.probe_serial += 1;

    // ⑭ 既有条目循环（matchEntry 逐字不变）+ 命中记账 + capture：
    //    原 instr_hook.cpp:1220-1292，**扣掉 patch 段**（`if (!e.patch) continue;` / `targetAddressIn` /
    //    `recordPending` —— 2026-12-10 §13.3 全删）；命中记账 / hit_ids / capture 一行不改
    // ⑮ 命中之后：opcode（若未读）→ 名字（改为 index.nameOf(id)，0 次 guest 读）→ 物化 InstrHit
    //    原 :1293-1330；`h.script` = ix.nameOf(id)（生命周期 = 进程；比现在的"本拍 Frame"更强）
    // ⑯ on_hits（一次派发一次；dispatching/probe_frame/probe_mem 设置）→ 原 :1331-1342
    // ⑰ ★ 2026-12-10（§13.3.3）：原"本拍 tick.patch 的 one-shot 覆盖"（:1344-1381）**整段删除**；
    //    这里改成"应用 scriptlet 的单槽 redirect"（`wr32(redirect.addr, redirect.written)`）
}
```

**必须保留的既有语义（逐条，见 §5）**：
scriptlet redirect 的恢复（④）、`scriptletSettle` 在匹配之前（⑥）、`on_dispatch` 每拍一次且在
body/pc 门之后（⑦）、`hit_serial`/`on_hits` 的顺序（⑬–⑰）、`Tick.now` 的 script/pos/opcode。
⛔ `restorePendingLocked()` / `tick.patch` 不再是必须保留的语义（2026-12-10 补充裁决，§13.3）。

---

## 5 语义保持清单（对照 `instrHookProbe` 的现有 17 段）

| # | 现有语义 | 位置 | 新设计里 |
|---|---|---|---|
| 5.1 | `g_active` 是唯一缺省闸门；一条 hook 都没有 ⇒ 0 成本 | `:1190`、`:168` | 不变 |
| 5.2 | 每拍 `st.mem = cpu.mem`；恢复用同一份 | `:1193` | 不变（在读任何 guest 之前，第 ③ 步） |
| 5.3 | `restorePendingLocked()` 每拍调用（空表 = 无副作用） | `:1196` | ⛔ **作废**（2026-12-10 §13.3）：patch/pending 整条链删除；只剩 scriptlet 的单槽 redirect 恢复（`if (armed)`） |
| 5.4 | `scriptletSettle` 在**匹配插件之前**；命中 scratch ⇒ 直接 return | `:1202` | 不变（第 ⑥ 步）；只是"空栈不读 pc"（等价：今天它第一行就 `entries.empty()` 返回 false） |
| 5.5 | `body == 0 \|\| pc < body \|\| pc-body > 16 MiB` ⇒ 不派发 | `:1205` | 不变（`in_body`），且**所有**放行路径都要过它（⑦ / ⑪ / ⑫） |
| 5.6 | `pos = 0x3C + (pc − body)`；非法时 0 | `:402-405` | 不变（`in_body` 的同一公式） |
| 5.7 | `on_dispatch` 每拍一次、在任何匹配之前、只对 `wants_dispatch` sink | `:1208-1212` | 不变（门之前，第 ⑦ 步；当前生产无消费者，`wants_dispatch` 全仓只出现在 `instr_hook.{h,cpp}` 的默认值 / 闸门） |
| 5.8 | `probe_serial += 1` 每拍；`e.hit_serial == probe_serial` = 本拍命中 | `:1214`、`:1238` | 移到"门通过之后"（第 ⑬ 步；只有那里才可能有命中）；语义不变 |
| 5.9 | opcode 读闸门：有 `{opcode}` 条目才每拍读 | `:1224` | 未命中时收窄成"本槽 / 全局有 opcode 条目才读"；**命中之后若存在 opcode 条目必须补读**（否则同拍的 `{script,opcode}` 会漏，见 §4-⑬） |
| 5.10 | `matchEntry` 的四形态判定 + `script_id` 缓存写回 | `:444-470`、`:1234` | **逐字不变**；`script_id` 改为**登记时**解析（`e.script_id == 0` 的懒解析只留给退化路径） |
| 5.11 | `hits += 1` / `last_id` / `hit_serial` / hit_ids 在**任何 continue 之前** | `:1236-1248` | 不变（循环体不动） |
| 5.12 | capture（locals / operands）只在命中条目上 | `:1249-1250` | 不变 |
| 5.13 | 持久 patch：`targetAddress` → 读 raw → 编码 → 写 → `recordPending`（同址合并 / 槽满记 `skips`） | `:1251-1291` | ⛔ **作废**（§13.3）：`instrHookSetPatch` 无产品调用者，连同 `targetAddressIn` / `recordPending` / `PendingSlot` 一起删 |
| 5.14 | 命中物化：`findEntry` 重查、`hits[i].script` = 本次脚本名、`codec_ok`/`opcode_ok` 诚实位 | `:1302-1330` | 不变；`script` 改指索引里的名字（生命周期更长，仍是 `const char*`） |
| 5.15 | `on_hits` 一次派发一次；`dispatching` / `probe_frame` / `probe_mem` 只在回调期间有效 | `:1331-1342` | 不变 |
| 5.16 | `tick.patch` 在 handler **之后**应用；条目在派发期间被摘 ⇒ 覆盖无处落地 | `:1344-1381` | ⛔ **作废**（§13.3）：`tick.patch` 删除；scriptlet 的 redirect 仍在 handler 之后应用（同一时序，单槽） |
| 5.17 | `once` 的临时条目、`releaseOwner` / `clear` 的结算、`notifyReleased` 顺序 | `:1071-1141` | 不变；门的编辑改走**整表 `rebuildGate`**（§7.1；顺序仍是"表改完之后、`notifyReleased` 之前"）；pending 结算换成 `scriptletReleaseAll` 里的 redirect 恢复 |

**唯一**的语义变化（用户已裁决的两条）：

1. `AtWhere` 不再有 `{script}` 单键（`plugin.d.ts:105-110` 的第三支删掉；`readAtWhere` `:3919-3922` 的
   fallthrough 改成 `bad_where`）⇒ `ctx.at({script})` 变 TypeError，**这是有意的 API 破坏**。
2. `script` 名在**登记时**解析成 id，未命中 ⇒ 注册失败（`unknown_script`），⛔ 不再"装上了但永不命中"。

---

## 6 边界与退路

### 6.1 读不到 / 未提交 / 越界

| 情况 | 今天 | 新设计 |
|---|---|---|
| `engine` 读不到 / 为 0 | `sampleFrame` false ⇒ 不派发 | 同（第 ⑤ 步 return） |
| `cur` 读不到 / ≥ 40 | 同上 | 同 |
| 帧记录 `+0x3C` 读不到 | 今天它排在 `body`/`pc` 之后（顺序不同、结论相同：不派发） | return（不派发） |
| `id` 是垃圾（区未装载 / i 越界 / 高位为负） | 按名字解析失败 ⇒ 不命中 | `gateSlotOf` 找不到 ⇒ 无槽 ⇒ **3 读 return**（同样的"不派发"） |
| `body == 0` / `pc < body` / 偏移 > 16 MiB | `:1205` return | 同（`in_body` false，所有放行路径都挡） |
| `rd32(pc)` 读不到 | `opcode_ok=false` ⇒ opcode 条目不命中；pos 条目照常 | 同（`opcode_ok=false` 只影响 opcode 分支） |
| 帧记录在 boot 期"未装好 → 装好" | 早期读不到 ⇒ 不派发；装好后正常 | 同（没有缓存任何"帧记录位置"，每拍重算 `frame`） |

★ **`id = 0` 是合法根 id**（`SYSTEM4.BIN`）⇒ 哨兵必须是 `kNoScriptId = 0xFFFFFFFF` 或独立的 `bool`，
⛔ 不能用 0 表示"没有脚本"（`engine_marker.cpp:318-325` 也说过 `id=0` 的合法性）。

### 6.2 `script_id` 的解析：索引是唯一真源

- 登记时 `name → id`；`id` 不在索引 ⇒ **注册失败**（`unknown_script`），不产生 Entry。
- 运行期：`id` 没有槽（没人订阅它）⇒ 不派发。**允许**：脚本集合是固定的（用户裁决），
  所以"索引里没有的 id"= "不是脚本 BIN"= 不该被 `ctx.at` 命中。
- `e.script_id == 0` 的懒解析（`instr_hook.cpp:1234`）**只保留在退化路径**里（§6.3）：
  生产路径上每条 Entry 都有 `script_id`，`matchEntry` 只比整数。

### 6.3 索引与引擎 FileDB 不一致（最重要的退路）

索引是宿主自己从**文件**解析出来的；引擎的 FileDB 是它自己 boot 时建的（`engine_marker.h:60-67` 的根表 /
卷表）。两者可能漂（装的不是同一套文件 / 引擎把某个 APPEND 忽略 / 我们的 LZSS/CP932 解读错）。

**处置（推荐）**：
1. boot 后第一次 probe（或 boot 完成点）做**一次性对账**：
   - 根条目数：索引的 `zone_count[0]` vs `rd32(engine + 0xA609C + 0x40C)`；
   - 每个非零区的 `count` vs 卷表 / 子索引的 `+8`（`engine_marker.cpp:62-66`）；
   - 抽样 N（如 32）个 slot：索引名字 vs `MarkerSampler::resolveName` 的 id→名字（逐字节）。
2. 全对 ⇒ `index.trusted = true`，门启用；
   **任一对不上** ⇒ `index.trusted = false` + **一行** stderr（"脚本索引与引擎文件表不一致：…（ctx.at 退回名字匹配，
   变慢但正确）"）+ `gate.index_untrusted = true`，probe 走**今天的全量路径**。
3. ⛔ 不做"只 warn 但仍然用新门"：那会让"插件永不命中"变成静默故障。
4. ⛔ 也不做"对不上就 exit"：没有 `--plugin` 的 run 不该因为索引而死；且索引坏是**能力降级**，不是 guest 语义错。

### 6.4 动态 zone-6 / mount

- `start()` 期 `mountScriptBins` 是唯一入口（`plugin.d.ts:464-471` 的门）；索引在拿到 `ids` 的同一处
  追加 `$6$<name>`（`plugin_host.cpp:548-553`）⇒ 与引擎 boot 枚举出来的顺序 / 条数天然一致。
- **执行器（2026-12-10 复审 F1）**：`startAll` 末尾 `ScriptIndex::freeze()` + `begun_` 门 ⇒
  `startAll` 之后（含 `ctx.task` 的异步续段）再 mount 一律失败（TypeError），索引不再增长。
- `updateScriptBin`（等长替换）**不改名字 / 不改 id** ⇒ 索引不动。
- 运行期再 mount ⇒ 现在就被 `start()` 门拒绝（不是本设计新增的约束）。

### 6.5 opcode 读闸门的代价与替代

| 场景 | 每指令 opcode 读 | 说明 |
|---|---|---|
| 没有任何 `{opcode}`（含 `{script,opcode}`） | **0** | 与今天的 `has_opcode_entry == false` 相同 |
| 有 `{script,opcode}` | 只在**该 BIN** 命中时 1 次 | 新收益（今天是全局 1 次） |
| 有 `{opcode}`（无 script） | **每拍 1 次** | 不可省：没有 id 可以过滤（`adv-jp-hover` 的 G2 就吃这一档） |

⇒ G2 的 285 ns 里约 2 读（`pc` + `opcode`）是**全局 opcode 订阅的固有成本**；要再往下压只能改那个插件
（例如把 3 条 `{opcode}` 合并成 1 条 `{script,opcode}` 逐脚本装，或改成 ADV 脚本的 pos 门），那不是本设计的事。

---

## 7 运行期增删（`once` / `waitAny` / `ctx.off` / owner 收口）与并发

### 7.1 编辑点：**整表 `rebuildGate`**（用户允许；未命中路径才是要省的地方）

> ★ **裁决先后（写清，避免矛盾）**：
> - 2026-12-10（第一版，用户质疑 2）：曾要求 `at` / `off` **O(1) 或 O(n_bin)** ⇒ 上一稿因此设计了"增量槽编辑"。
> - 2026-12-10（第二版，定稿）：用户明确"**编辑部分过于优化……可以接受在编辑点做额外的工作来提供更快速的判定**"
>   ⇒ **以本版为准**：`at` / `off` 走**整表 rebuild**，不做增量索引；优化只压在**未命中路径**上（§3.4 的第二张表）。

- 登记点：`ctx.at`（`script_quickjs.cpp:4091`）、`ctx.once`（`:3602`）、`ctx.waitAny`（`:4049-4062`）、`ctx.off`、
  `releaseOwner`、`clear` 全都在 **Run 侧入口**（`runSideAllowed`）里，**不在 `instrHookProbe` 的 `on_hits` 里面**
  —— 唯一例外：`on_hits` 里可以调 `ctx.off` / `instrHookRemove`（头文件明确允许，分发在遍历之后、hits 已物化）。
- ⇒ **`instrHookAddEx` / `instrHookRemove` / `instrHookReleaseOwner` / `instrHookClear` 的尾部各跑一次
  `rebuildGate()`**（在表改完之后、`notifyReleased` 之前）：

| 操作 | 动作 | 复杂度 |
|---|---|---|
| `AddEx`（任意 form） | 改 `entries`，然后 `rebuildGate()` | **O(n log n)**，n = Entry 数（≤ 几百、实际几十）⇒ µs 级 |
| `once` / `waitAny` 的 `{script,lo,hi}` | 追加临时 Entry，然后 `rebuildGate()` | 同上 |
| `instrHookRemove(handle)` / `ctx.off` | 摘 Entry（`handle → index` 用一张小哈希或直接线性扫 n≤几十），然后 `rebuildGate()` | 同上 |
| `releaseOwner` | 摘该 owner 的全部 Entry，然后一次 `rebuildGate()` | 同上 |
| `clear` | 清空 `entries`，`rebuildGate()`（结果 = 空门） | O(1) + 重建空表 |

- `SetCapture` / `SetOperandCapture` 不碰门（不改匹配）；scriptlet 的单槽 redirect 也不碰门（§13.3）。
- ★ **`on_hits` 里改表是安全的**：probe 在 materialize 之后**不再读门**（只读 `entries` 做命中记账、
  之后应用 scriptlet redirect）⇒ handler 里 `ctx.off` / `ctx.at` 触发的 `rebuildGate` 不会与本次门判定打架；
  `entries` 的遍历也早已结束（`hits` 已物化，见 `instr_hook.cpp:1302-1330`）。
- ⛔ **没有** `gate_version`（只留一条日志"槽 N / 点 M / range K"）；⛔ 也不需要 `handle → EntryRef{slot,kind}`
  之类的增量簿记 —— 重建时槽位会变，任何跨登记的"槽号缓存"都会失效，**这正是 rebuild 的代价，也是它的简单之处**。

### 7.2 并发：**L0 单线程就地**（唯一形态；音频 feeder 不是支持面）

**裁决（2026-12-10 第三版，用户）**：插件是**纯游戏业务**、**预期不感知其它线程** ⇒ **probe 只在主线程**。

- **写死**：`lift_instr_hook`（§4 的第一段）在 `cpu.audio_feeder == true` 时**直接 `return`**。
  ⛔ 这不是"支持 feeder 并发"的适配，而是**前置条件**：插件面只在主线程。
- **注册面**：`AddEx` / `off` / `once` / `waitAny` 都只在**主线程**（Run 侧入口）发生。
- ⇒ `rebuildGate` **不需要任何并发保护**（无锁、无原子、无 seqlock、无 COW）；`instrHookProbe` 里
  `assert(!cpu.audio_feeder)`（debug 钉住；release 违反契约 = 与注册点并发读写，UB —— 用户接受）。
- **为什么可以把 feeder 当"到不了"**：`lift_instr_hook` 注入在 VM 的 3 个脚本派发点
  （`aot/aot_hook_ea.h` 的 `kScriptDispatchEas`）；feeder 执行的是 `0x4B6C30` 那段音频 fill
  （`aot/aot_feeder.h`），**不是 VM 循环**。即使将来某条 feeder 路径走到这 3 个点，上面的早退也把它挡在插件面外
  ⇒ **语义安全、代价为零**（不是"先假设它到不了"）。
- ⛔ **不做** L1（COW / seqlock / 每指令原子）/ L2（每指令加锁 / 引用计数）：上一稿的 seqlock 方案
  （`gate_seq`、定长数组、`too_many_points` 上限）**整套删除**，因为单线程下它们只增加复杂度与内存。

### 7.3 唯一的退路（没有"上限 / 退化"了）

| 情况 | 处置 |
|---|---|
| 索引与引擎 FileDB 对不上（§6.3） | `gate.index_untrusted` ⇒ 走旧的全量 probe（**唯一**的退路） |
| name-only 条目（没有 `script_id`） | 登记期 `bad_where`（§10.3：必须先在 `PluginHost` 解析成 id） |

- ⛔ **没有**槽数上限 / 点数上限 / `pos_always` / 保守放行 / `disabled`：rebuild 把 `slots` 按实际用到的
  BIN 数 `resize`（`n_slots` 可以 > 64，随便多少），点集也是 `vector` ⇒ **不存在"表满"**。

---

## 8 预期收益与测量方案

### 8.1 收益模型（⛔ 不是断言）

已知读数（读数报告 §5.2 / §7.2，win32 · RelWithDebInfo · 同机交替 · 中位）：

| 组 | spikeB 中位 | Δ vs G0 | 每派发（Δ ÷ 217,865 次） |
|---|---:|---:|---:|
| G0 | 578.0 ms | 0 | — |
| G2（hud+vortex+adv-jp；全是 pos/opcode 形） | 640.0 ms | **+62.0 ms** | **285 ns**（报告 §7 的口径） |
| G1（alchemy-helper，含 1 条 `{script}`） | 790.9 ms | +212.8 ms | 977 ns（spikeB 单帧摊法；报告 §7.2 的 mid5 摊法是 **637 ns**） |
| G3（只装一条 `{script}` no-op） | 780.8 ms | +202.8 ms | 931 ns（同上；mid5 摊法 568 ns） |
| G4（同条目改 `{script,pos}`，永不命中） | 626.4 ms | +48.4 ms | 222 ns |

新门的**读次数模型**（假设一次 guest 读含 `committed` + `rd32` ≈ 10–25 ns，冷缓存取下限偏差向大）：

| 组 | 现状每派发 | 新门每派发（读次数 × 单价 + 查表） | 期望 |
|---|---:|---:|---|
| G2 | 285 ns | 5 读（`engine/cur/id/pc/opcode`）+ 1 掩码 = **60–130 ns** | 降 2–4×（`pc`/`opcode` 是全局 opcode 订阅的固有成本） |
| G1/G3（`{script}` 删掉后，FIELD 里 3 读） | 931–977 ns | 3 读（`engine/cur/id`）= **35–80 ns** | 降 10–20×；G1 应回到 G2 量级或更好 |
| G4（pos 形、永不命中） | 222 ns | 5 读 = 60–130 ns | 降 2–3.5× |

**验收目标（写成目标，不写成 test 断言）**：
- G2 的每派发税 **< 100 ns**（期望 60–130 ns；若落在 150 ns 以上，说明 `pc`/`opcode` 的读或
  `matchEntry` 的循环还在为**未命中的**指令付费 —— 那是实现 bug，不是模型偏差）。
- 删掉 `{script}` + 索引就位后，**G1 ≈ G0**（在 ±5% 噪声内；报告的噪声是 ±12% 单点、中位 3–8 跑）。
- `insns` 组间差 ≤0.01%（guest 语义不变的指纹，报告 §6.3）。

### 8.2 一次性的测量方案（⛔ 不把墙钟单点当断言）

```powershell
# cwd = apps/emulator-lift；完整命令行 = 报告 §3（scenario-save23-field + 私有 appdata + 180 s）
.\out\amayui-cli.exe --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install --appdata <本次私有 appdata> `
  --present window --present-hidden --skip-logo --audio off --time-limit 180 --log-level info `
  --profile --profile-slow-frames 32 [--plugin-profile] --no-clipboard `
  --plugin scenario-save23-field [--plugin alchemy-helper | --plugin hud --plugin vortex-hud --plugin adv-jp-hover]
# ① 数派发（只有计数是精确的；⛔ --age-profile 的 wall 不参与 A/B）
#    在同一命令行上加 --age-profile <csv>
# ② 主 A/B：G0 / G1 / G2 交替 ≥3 对（报告 §5 的跑法），取中位；
#    spikeB 与 mid5 从 `frame-ms` 行差分取（报告 §4.1 的两个陷阱）
# ③ 仅作对照：--plugin-profile（它只看得见 JS 入口；G5 的盲区 = 18.6 ms vs +1.2 s）
```

- 每组读数写进**一次性报告**（不进仓库；⛔ 不写进 test —— §12.6 / §10）。
- 判据顺序：先看 `insns` / `frames` 指纹一致 ⇒ 再看 `spikeB` / `mid5` 中位差 ⇒ 最后才看每派发折算。
- ⛔ 不拿单次 run 的墙钟当结论；⛔ 不用 `--plugin-profile` 的 `total_ns` 证明"宿主没成本"。

---

## 9 风险 / 不做

### 9.1 风险（按严重度）

| # | 风险 | 失效样子 | 缓解 |
|---|---|---|---|
| R1 | 启动索引解析错（LZSS / TOC 偏移 / 区号 / 名字 CP932） | 订阅装了但**永不命中**（静默） | §6.3 的 boot 对账 + `trusted=false` 回退 + 一行 stderr；索引构建要有一份离线夹具（真 `SYS4INI.BIN` 的字节 → 名字表） |
| R2 | 同名多 id 的优先序与引擎实际装载不同 | 订阅命中的是另一个 BIN（更难查） | 规则写成"基础优先"（`emulator-new-aai.test.mjs:128-131` 的既有口径）；对账时抽样覆盖它 |
| R3 | 门的精确性被破坏（漏点 / 漏掩码 / 漏 range） | 少派发（静默） | 门是 Entry 表的**纯投影**：`rebuildGate` 从 Entry 整体重算（§7.1）；`matchEntry` 不动 ⇒ 双重判据（派发前还会再判一次） |
| R4 | 编辑点变慢（registration 频繁时每次 µs 级 rebuild） | 只在登记期；probe 不受影响 | 用 `once` 每帧一次 / `waitAny` 32 臂各压一次（§8.2 的 A/B 里能看见）；**不是**语义风险 |
| R5 | `{script}` 删除是 API 破坏 | `pnpm typecheck` 红（仓库内 4 处） | 同一轮改掉 4 处（§10.5）；插件作者按"必须给触发点"写 |
| R6 | 把 `pc`/`opcode` 读放进"未命中也要付"的路径 | G2 不降 | §8.1 的 100 ns 目标就是这条的探针 |
| R7 | `InstrHit::script` 生命周期变化 | 消费者若存指针会看到更长的生命周期（**更强**，不破坏）；但若索引退化回 `Frame::name`，语义回到"本拍" | 两种来源都是 `const char*`；契约仍写"生命周期 ≥ 本次 `on_hits`" |

### 9.2 明确不做

- ⛔ `{script}` 单键（用户裁决 1）；⛔ 运行期索引重载 / 追加；⛔ 运行时 cache（负缓存 / 正缓存都不做）。
- ⛔ 每指令加锁 / 原子 / seqlock（单线程 L0，§7.2）。
- ⛔ 缓存 guest 状态（engine / 帧记录 / body）跨指令。
- ⛔ 改 `pos` 坐标、`where` 形态、`tick.edit`/`tick.scriptlet` 的窗口、`on_hits` 的批量语义。
- ⛔ 让"命中"变便宜：一条订阅在**当前脚本的每一条指令**上都命中 ⇔ 每拍全量派发 + JS
  （报告 §6.4 的 G5：~11 µs/次）——那是**拒绝 `{script}` 的理由**，不是门的缺陷。
- ⛔ 新增 mutation 条目 / 新的常驻 test（§5.3 / §16 / §18：没有新的"用户可见且静默"的不变量；
  回归面 = 既有 `instr-hook` CTest + `plugin/*` 用例）。

---

## 10 实现切分建议（实现轮用）

| # | 文件 | 改什么 | 判据（实现轮） |
|---|---|---|---|
| 10.1 | **新** `src/core/script_index.{h,cpp}` | S4IC / S4AI-AAI 读取（`core/lzss.h` 已有 `lzssDecode`，只缺 12 B 段头 + TOC 循环）+ `zone_span` / `names` / `name_off` / `by_name` + `nameOf(id)` / `findIdByName(name)`（⛔ 不再有 `slotOf`：门槽是 §3.2 的稀疏哈希） | 离线夹具：真 `SYS4INI.BIN`（446,558 B，`links/install` 在场）⇒ `zone_count[0] == 21109`（`data/requirements/01M68Q1T7X85TPSXPPPPWBDCZN.md:30`、`tools/test/emulator-new-boot.assets.test.mjs:47` 的读数）；`ALCHEMY.BIN` 能解析到 id |
| 10.2 | `plugin_host.{h,cpp}` | `startAll()` 开头建索引（**在** `runStartOne` 之前，避开 2 ms/20 ms 预算，`plugin_host.cpp:821-828`）；`mountScriptBins` 追加 `$6$` 条目；`instrHookAddWhere`（`:890`）把 `where.script` 解析成 `where.script_id`，失败 ⇒ `unknown_script`；boot 后对账 | 一次 run 的 stderr 有索引一行读数（`index: zones=… slots=… names=… trusted=…`，**一次性**，符合 §12.8-3） |
| 10.3 | `src/host/instr_hook.{h,cpp}` | `InstrHookWhere` 加 `std::uint32_t script_id = kNoScriptId`；`State` 加 `InstrGate`（§3.3：哈希槽 + 点集 + 临时 range）；`AddEx`/`Remove`/`ReleaseOwner`/`Clear` 尾部跑 **`rebuildGate()`**（§7.1）；`lift_instr_hook` 加 **`cpu.audio_feeder` 早退**（§4）；`instrHookProbe` 换成 §4（旧实现原样改名 `probeSlowPath`）；`has_opcode_entry` 删除（被槽/全局掩码取代）；`Frame::name` 只留给慢路径；**另外按 §13 做**：删 `g_active` 重复判定 + 指针判空改 assert + 删 patch/pending 链、只留 scriptlet 单槽 redirect（**清单见 §13.3.4**） | `ctest -R 'instr-hook'` 绿（夹具改传 `script_id`，见 10.6） |
| 10.4 | `src/ui/script_quickjs.cpp` + `scripts/plugins/plugin.d.ts` | 删 `AtWhere` 的 `{script}` 支（`:108`）；`readAtWhere` 的 fallthrough（`:3919-3922`）⇒ `bad_where`；`describeAtWhere` 的 `Script` 分支删；**另按 §13.3.4 删 `Tick.patch` 面**；**再按 §14**：`readAtWhere` 加 `allow_range`（`at`=false / `once`/`waitAny`=true）+ `hi−lo ≤ 0x1000` 的 `range_too_wide`，`AtWhere` 拆成 at 三形态 / once·waitAny 四形态 | `pnpm typecheck`（类型面就是门禁，见需求单 §修法 1） |
| 10.5 | 4 处 `{script}` 调用点 + `field-point-visible` | 4 处：`alchemy-helper.ts:397`（模式门移到 `ALCHEMY` 的真实写点 `label_000026cc` 或循环尾 jmp `0xD50`）、`routes/scenario-save17-alchemy.ts:194`、`routes/scenario-save17-alchemy-helper-info.ts:200`、`routes/scenario-save20-vortex-turns.ts:173`；`field-point-visible.ts` 的静态门改成 **§13.3.2** 的形状（`pos=0x3BC` + `tick.edit.local.set(0xC,1)`） | 每个 `{script}` 都换成 `{script,pos}` / `{script,opcode}`（§14.1：`at` 不再接受区间）；`pnpm typecheck` |
| 10.6 | `tests/instr_hook.cpp` | `addExHook`（`:198-214`）填 `where.script_id`（夹具里 `FIELD.BIN`=3、`OTHER.BIN`=4，`:102-104`）；保留 `Script` form 的 2 条用例（它们走 `any_pos` 分支，不是慢路径）；**按 §13.3.4 删 patch/pending 用例、保留 scriptlet 用例** | `ctest -R instr-hook` |
| 10.7 | 文档 / 锚点 / 变异 | [plugin-runtime.md](plugin-runtime.md)（§指令点钩子 / `:862`）、[architecture.md](architecture.md)（若列 `instr_hook` 能力）；`tools/mutate-check.mjs` 的 6 条 patch 机制条目（§13.3.4）；**没有** CTest 改名 ⇒ 需求单锚点不动 | `git diff --stat`；`node tools/mutate-check.mjs --list` 里没有指向已删符号的条目 |

> ★ **2026-12-10 区间形态裁决（§14）落在 10.4 / 10.5 两格**：`readAtWhere` 加 `allow_range` + 宽度上限；
> `ctx.at` 拒绝区间后，4 个示例（`keep-others` / `maxfires` / `hud-at-pos` / `dispatch`）的**占位区间**
> 改成 `pos` 占位（它们今天也跑不起来：`lo=hi=0` 被 `range_empty` 拒）——**生产调用点 0 处要改**
> （§14.2：at+区间在生产零消费方）。
>
> ★ **2026-12-10 补充裁决（§13）落在 10.3 / 10.4 / 10.5 / 10.6 / 10.7 五格**：它不是一次独立的改动面，
> 而是**先把 patch 链拆掉、再在更小的 `instr_hook` 上做门**。理由：删完 patch 之后 `instrHookProbe`
> 的形状才稳定，门的伪代码不用写两遍。

**顺序**：§13.1（删 `g_active` 重复判定）→ §13.2（assert）→ §13.3（删 patch/pending + 换
`field-point-visible`；对应 10.4 / 10.5 / 10.6 / 10.7 里被 §13 标注的部分）→ 10.1（索引模块）→
10.2 与 10.3（可并行，接口是 `ScriptIndex`）→ 10.4 的 `{script}` 部分 → 10.5 的 4 处调用点 → 10.6 →
10.7 → 测量轮（§8.2）。

---

## 11 必须先裁决的事（实现轮开始之前）

1. **索引的构建时机**（与需求单「用户裁决」3 的原话有出入）：
   需求单写"索引在 `startAll` 之后（mount 全部完成、引擎 boot 之前）构建即可"，但 `ctx.at` 在 `start()` 里就会被调用、且要求"名字打错 ⇒ 注册失败"
   ⇒ 索引必须在**第一个 `start()` 之前**就绪。两种落法：
   - **A（推荐）**：`startAll()` 开头从**盘上**（`SYS4INI.BIN` + `APPEND01..05.AAI`）建；zone-6 由
     `mountScriptBins` 的返回值**同步追加**。⇒ 注册期可判定，契约不变。
   - **B**：`startAll` 之后建，`ctx.at` 的名字改成"延迟解析"⇒ 注册不再能报错（`ctx.at` 只能返回句柄，
     错误留给一行日志）⇒ 契约退化。**不建议**。
2. **索引不可信时的策略**：`trusted=false` 时 ①退回名字匹配（慢但正确，一行 stderr）还是 ②照用新门
   （快但可能静默不命中）？本文推荐 ①。②的唯一好处是"性能不降级"，代价正好是用户最恨的失效模式。
3. **`{script}` 在 runtime 里的去留**：只在 `AtWhere` / `readAtWhere` 拒绝（runtime 的
   `InstrHookForm::Script` 保留，`tests/instr_hook.cpp` 的 2 条用例继续覆盖"整本脚本"语义），
   还是连 runtime 的 form + `matchEntry` 的 `Script` 分支一起删？
   - 保留 = 门多一个 `any_pos` 布尔（本文按这个写），C++ 测试不动；
   - 删除 = 门的形状更窄（只有点集与 opcode 掩码、没有 `any_pos`），但那 2 条 CTest 要删/改（§12.4：删 CTest 前先
     `rg` 需求单锚点）。
4. **opcode 掩码的位宽**（256 vs 1024）：取决于"`ctx.at` 的 opcode 只可能是 < 256 吗"。⛔ 不要用
   "截断到 256 位"的实现 —— 那会让 `{opcode: 0x1c1}` 这类订阅**静默永不命中**。本设计默认 **1024 位**
   （128 B/槽；`used ≤ 10` ⇒ 实际只碰 1.3 KB），只有在确认值域后才可以收窄。

---

## 12 出处与复核

**输入**

- 需求单 `data/requirements/01M9DWBT2FWCK0917TF2TX0Y83.md`：现象 / 根因（`instr_hook.cpp:1198` 的每拍
  `Frame`、`:444` `matchEntry` 的 `Script` 无 pos 前置、`:1234` 的 `script_id` 只在命中时回写）/「用户裁决」
  1–3 /「修法」1–6。
- 读数（一次性，不进仓库）：`.tmp/plugin-profile/alchemy-lag-report.md` §5（原始读数）/ §6（判据核对）/
  §7（根因）/ §8（**已被本稿取代**的负缓存候选）。
- 区间取证（一次性，不进仓库）：`.tmp/plugin-profile/at-range-audit.md` §2（19 行区间表的 `gridOf` 重建与
  "唯一入口"扫描）/ §6（保留 vs 删除的代价对比）/ §9（残余风险）。裁决与假设更新见 **§14**。

**代码锚（本稿引用到的；实现轮以当时 HEAD 为准）**

| 事实 | 锚 |
|---|---|
| 采样 10 读 / `Frame` 局部量 / `pos` 公式 | `apps/emulator-lift/src/host/instr_hook.cpp:384-408` |
| 四种 form 的匹配 / 名字缓存 | `apps/emulator-lift/src/host/instr_hook.cpp:444-470`、`:428-435` |
| probe 的顺序（恢复 → settle → dispatch → 匹配 → on_hits → one-shot） | `apps/emulator-lift/src/host/instr_hook.cpp:1189-1382` |
| `g_active` / `has_opcode_entry` / `recomputeGates` | `apps/emulator-lift/src/host/instr_hook.cpp:168`、`:1224`、`:473-491` |
| 帧记录 / 单例 / 位置公式的常量 | `apps/emulator-lift/src/core/engine_marker.h:35-40`、`:52-57` |
| id → 名字（卷表 / 子索引 / 80 B 名字） | `apps/emulator-lift/src/core/engine_marker.cpp:44-107`、`:154-198` |
| zone-6 mount（`$6$` 前缀 / `0x06000000+i`） | `apps/emulator-lift/src/plugin/plugin_script_bins.cpp:16-95`、`plugin_host.cpp:523-563` |
| `AtWhere` 五形态（`{script}` 单键在这里） | `apps/emulator-lift/scripts/plugins/plugin.d.ts:105-110` |
| `readAtWhere` 的 fallthrough | `apps/emulator-lift/src/ui/script_quickjs.cpp:3820-3923` |
| `startAll` 的预算窗（2 ms JS / 20 ms 宿主） | `apps/emulator-lift/src/plugin/plugin_host.cpp:776-828` |
| S4IC / S4AI 的盘上布局（`hdrSize=300` / `filEntry=80` / LZSS 段） | `packages/age-format/src/alf.mts:107-110`、`:158-193` |
| LZSS 解码（已在本仓） | `apps/emulator-lift/src/core/lzss.h`、`core/lzss.cpp:12` |
| 根 TOC 21,109 条的读数 | `data/requirements/01M68Q1T7X85TPSXPPPPWBDCZN.md:30`、`tools/test/emulator-new-boot.assets.test.mjs:47` |
| 同名"基础优先"的既有口径 | `tools/test/emulator-new-aai.test.mjs:128-131` |

**怎么复核（实现轮）**

```bash
# ① 名字索引的读数（本机 links/install 在场时）：SYS4INI.BIN = 446,558 B；根条目 21,109
#    实现后的一次性 readout 应打 "index: zones=… slots=… names=… trusted=…"
# ② 门没改变匹配语义：既有 CTest 具名回归（不是全量）
ctest --test-dir apps/emulator-lift/out -R 'instr-hook' --output-on-failure
# ③ {script} 已从 API 消失（类型面 + 调用点）
rg -n 'AtWhere|readAtWhere' apps/emulator-lift/scripts/plugins/plugin.d.ts apps/emulator-lift/src/ui/script_quickjs.cpp
rg -n '(at|once)\(\s*\{\s*script\s*:[^{}]*\}\s*,' apps/emulator-lift/scripts/plugins   # ⇒ 应为 0
#    （`{script,pos}` / `{script,opcode}` 仍合法：上面的正则只匹配"对象里只有 script"的单键形态）
# ④ 收益：§8.2 的 A/B（读数进一次性报告，⛔ 不进 test）
```

⛔ 本稿不引 `data/spec/**`（spec 层短期冻结，AGENTS §11）；⛔ 不复述 `data/requirements/README.md` 的字段语义。

---

## 13 2026-12-10 补充裁决（g_active / assert / 删 patch）

> 三条都来自用户同日补充裁决。**它们不改 §1.3 的门精度、也不改 §2.2 的读次数**，改的是
> "probe 开头长什么样"和"哪些机制根本不需要存在"。本节优先于 §4 / §5 / §10 的对应步骤。

### 13.1 重复的 `g_active` 判定：只在**入口**保留一处

**现状（同一条判断做了两次）**：
- `lift_instr_hook`（`apps/emulator-lift/src/host/instr_hook.cpp:1394`）：`if (!lift::instrHooksActive()) return;`
- `instrHookProbe`（`:1190`）：`if (!g_active.load(std::memory_order_relaxed)) return;`

**裁决：保留 `lift_instr_hook` 那一处，删除 `instrHookProbe` 开头那一处。**

理由（⛔ 不是"反正 LLVM 会优化"）：

1. **无插件是默认路径**（`--plugin` 为空时每条脚本指令都会走 `lift_instr_hook`）。入口那一处的存在意义
   就是"**不调用** probe"：删它 ⇒ 每条脚本指令多付一次跨函数调用（量级 = 1.1 M 派发/run，见 §8）。
   反过来删 probe 里的那一处，成本是 0：probe 只在装了 hook 时才被调用。
2. **`instrHookProbe` 的唯一生产调用方就是 `lift_instr_hook`**（AOT 在 3 个脚本派发点注入
   `aot/aot_hook_ea.h` 的 `kScriptDispatchEas`）。其余调用方是夹具：
   `apps/emulator-lift/tests/instr_hook.cpp:176`、`tests/plugin_runtime.cpp:555` —— 两者都**先装表再派发**
   （`instrHooksActive()` 的断言在 `tests/instr_hook.cpp:316` / `:345`）⇒ 前置条件恒成立。
3. 两处判定**语义不同**：入口 = "要不要进 probe"；probe 开头 = "表里有没有东西"。后者的细粒度版本由
   `InstrGate` 的空判（§4 第 ⑧ 步）承担，且能区分"只有 dispatch sink / scriptlet active 栈"这两种
   不为空但也不该匹配的情形（§4 第 ⑥⑦ 步）。⇒ 删掉粗判不会丢任何行为。

**改动**：
- 删 `instrHookProbe` 的 `g_active` 读；`instr_hook.h:459` 的 `instrHookProbe` 注释写**前置条件**：
  "调用方必须先过 `instrHooksActive()`（唯一生产调用方 `lift_instr_hook` 已做）"。
- ⛔ 不要把 `instrHooksActive()` 挪进 probe 再让入口直接调 probe：那是把默认路径变贵。
- 行为不变：`g_active` 只在"`entries` 空 且 无 `wants_dispatch` sink"时置 false（`:692` / `:1124` / `:1138`），
  与 `instrHookList().empty()` 同源。

### 13.2 纯指针判空 → `assert`（`cpu_ptr` / `cpu.mem`）

口径 = REQ-01M8P4WMQ19KF308X3044M6VET（`data/requirements/01M8P4WMQ19KF308X3044M6VET.md`）：
**入口只收前置条件**；纯指针 null 检查降级为 `assert`（debug 断，release 由平台 fault handler 兜），
⛔ 不要再用"带消息的 `_Exit`/halt"兜这种违反契约。

| 位置 | 现状 | 改成 | 判据 |
|---|---|---|---|
| `lift_instr_hook`（`:1389`） | `if (cpu_ptr == nullptr) return;` | `assert(cpu_ptr != nullptr);` | AOT 注入点恒传 `%cpu`；没有测试调 `lift_instr_hook(nullptr)`（`rg 'lift_instr_hook' tests/` 只有 IR 断言与注释） |
| `instrHookProbe`（`:1192`） | `if (cpu.mem == nullptr) return;` | `assert(cpu.mem != nullptr);` | **同一口径 ⇒ 也改**。理由：唯一生产调用方由 AOT 注入、`cpu.mem` 在 `aot_run` 里无条件装配；两处夹具都显式 `cpu.mem = &mem`（`tests/instr_hook.cpp` 24 处、`tests/plugin_runtime.cpp:554`）⇒ 这个分支**从未被任何用例覆盖**，是"跟着检查写的"自证（同 REQ 依据第 18 行） |

**保留**的检查（它们是语义性判据，不是指针判空）：`engine == 0`（单例未发布）、`cur >= kFrameCount`、
帧记录 / `pc` 的 `committed()`、`body` 边界、`rd32(pc)` 失败 ⇒ 仍然返回"这一拍不派发"（§6.1）。

`X86::mem` 的缺省值是 `nullptr`（`src/core/x86.h:211`）⇒ 夹具必须显式设（现状已经如此）；
release 下违反契约 = 解引用空指针（REQ 接受，调试变难是已知代价）。

### 13.3 删除 `tick.patch` / one-shot 覆盖链（本轮重点）

#### 13.3.1 现状与唯一消费者

- `Tick.patch`（JS）= `jsTickPatch`（`src/ui/script_quickjs.cpp:4202`）→
  `PluginCallHost::instrHookSetTickPatch` → `lift::instrHookSetTickPatch`（`instr_hook.cpp:769`）→
  probe 在 `on_hits` **之后**写、`recordPending` 登记、**下一拍** `restorePendingLocked` 按 CAS 写回。
- **唯一产品消费者**：`apps/emulator-lift/scripts/plugins/field-point-visible.ts:296`
  （`{localPtrInt: 2} → 1`，挂在 `DRAWOBJ.BIN` 的 `DRAWOBJ_GATE_EQ = 0x03A0`）。其余出现都是示例 / 文档句。
- **持久 patch**（`instrHookSetPatch`，`instr_hook.h:228`）在产品里**一个调用者都没有**（`rg` 全仓：只有
  `instr_hook.cpp` 自身与 `tests/instr_hook.cpp` 的 **19 处**）⇒ 它和多槽 pending 一起删。
- `readPatchTargetArg`（`:4163`）还接受内部/夹具用的 `{scriptArg:n}`，`plugin.d.ts` 的 `InstrHookTarget`
  从不暴露它 ⇒ 随 patch 一起删。

#### 13.3.2 `field-point-visible` 的替代写法（**已核 `DRAWOBJ.BIN`**）

**读数方法**（本稿复核）：按视图逐条累加 `4 + 8×argc` 重建字节偏移，17 个 `label_xxxxxxxx` **全部**与
视图里的标签一致；另有两处独立对照 —— `0x0C90` 是 `jmp label_00000cc0`、`0xCC0` 是 `ret`
（与 `docs/03-emulator/plugin-script-bins/scriptlet-render.md` 的同一读数吻合）、体末 `0xCC4`。
（`DRAWOBJ.BIN` 在 `DATA1.ALF` 里，安装根没有松散件 ⇒ 未与文件长度对账。）

**静态门那一段（`DRAWOBJ.BIN`）**：

```
0x033C  lookup-array    (local-ptr 0) (global-int 511080) (local-int 1)              ; 类型 → 0xFA+类型 的源
0x0358  eq              (local-int a) (local-ptr 0) 3                                ; a = (type == 3)   ← 腿①
0x0374  lookup-array-2d (local-ptr 2) (global-int eb5c1) (global-int b222) 32 (local-int 2)
0x03A0  eq              (local-int c) (local-ptr 2) 1                                ; c = (eb5c1[map*50+slot] == 1)  ← 旧 patch 点
0x03BC  and             (local-int d) (local-int a) (local-int c)                    ; d = a & c           ← ★ 新写点
0x03D8  lookup-array    (local-ptr 3) (global-int 50ff9f) (local-int 2)
0x03F4  and             (local-int e) (local-ptr 3) 6
0x0410  eq              (local-int f) (local-int e) 2
0x042C  and             (local-int 10) (local-int d) (local-int f)
```

**替代**：订阅 **`{ script: "DRAWOBJ.BIN", pos: 0x03BC }`**，handler 里
`if (enabled) tick.edit.local.set(0xC, 1)`（`Tick.edit` 的持久写；`local-int c` = **下标 12**）。

- **为什么是 0x3BC 而不是 0x3A0**：`lift_instr_hook` 在**本条指令执行前**跑。挂在 0x3BC 上 ⇒ 写发生在
  `eq`（0x3A0）**之后**、`and`（0x3BC）**之前** ⇒ `and` 读到 c=1。挂在 0x3A0 上写 `c` 则会被 `eq` 立刻
  覆盖成真实比较结果（**无效**）——这正是"不能再用 patch、只能换写点"的原因。
- **下标 12 的界内判据**：DRAWOBJ 的 `local_vars = { 1a 1 1 9 1 1 }` ⇒ `local_integer_1 = 0x1a = 26`
  个 int（帧记录映射：`+0x08` = int 计数 ↔ `+0x20` = int 基址，`docs/03-emulator/address-space.md:67-68`）；
  全脚本用的最大 `local-int` 是 `24` ⇒ `12 < 26`，`tick.edit.local.set` 的 `index < int_count` 成立。
- **副作用面（已核）**：`(local-int c)` 在 `DRAWOBJ.BIN` 全文只有 4 处 —— `0x3A0` 写、`0x3BC` 读、
  `0x0A74` / `0x0A90` 重新赋值（`mul (local-int c) (local-int 4) 64`）⇒ **0x3BC 之后到 0xA74 之前没有读者**；
  下一次走到 `0x3A0` 时 `eq` 也会重写它 ⇒ **不需要"每拍 / 每屏重置"**。
- **不污染存档**：`local-int` 是**帧内**数组（不是 global、不进存档）；`eb5c1` 一个字节都不写
  （旧 patch 的"净变化 0"也不再需要，因为它本来就不写）。
- **残余风险（已声明边界，不是 bug）**：帧 local 数组的**生命期 / 复用是否清零**未取证（loader 在 guest 侧）。
  若某脚本复用同一帧槽、且**读 local 12 前不写**，会看到 1。DRAWOBJ 自己每处读都前有写；其它脚本读
  未初始化 local 本来就不可靠。要"零风险"只能回到 patch 机制（用户已裁决不要）。
- **回执**：`tick.edit.local.set` 返回 `{accepted, code}`；失败码 `bad_target` / `no_key` 只影响"这一次没生效"
  ⇒ handler 里**最多记一次** warn（⛔ 不逐拍刷，同 `vortex-hud` 的 `reportReceipt` 口径）。
- `on=0` ⇒ 不装订阅 ⇒ 不写（与今天完全一致）；`enabled` 仍由 `fp:draw`（0x3C）当拍设置。
- `lib/script-positions.ts` 的常量：`DRAWOBJ_GATE_EQ = 0x03A0` 的注释要改成"门 `eq` 的**结果**在
  `local-int c`；写点在它下一格 0x3BC"，并建议把这一个常量改名 / 新增 `DRAWOBJ_GATE_WRITE = 0x03BC`
  （一次改名，⛔ 不要两处各留一个语义模糊的 `GATE_EQ`）。

#### 13.3.3 scriptlet：**必须**保留一个窄的、非公开的一次性重定向

**结论：不能换掉，但可以收窄。** 依据链（逐条）：

1. `scriptletInstall`（`instr_hook.cpp:377`）今天用
   `instrHookSetTickPatch(handle, InstrPatchKind::ScriptArg, 1u, delta, &err)` 把**入口 `0x8C jmp`
   的 raw 操作数**（`pc+8`）改成 `(slot − body) >>> 2`。
2. payload 必须**在 guest VM 里、用当前帧**执行 ⇒ 唯一入口是让 PC 进 arena 槽；宿主能做的只有
   "在本条指令执行前改它的字节"。
3. 出口靠 payload 尾条 `jmp <入口原 raw>` 回原目标 ⇒ 入口 raw 必须在**下一条脚本指令派发前**改回原值；
   不改回 = 每次走到那个 `jmp` 都重新进 arena（无限重入）。
4. payload 的白名单 4 种 op（`movGlobal/movLocal/callScript/callGuest`）**写不了脚本体** ⇒ 没法让
   payload 自己恢复。
5. 改 `frame+0x04`（PC 槽）**不作为替代**（至少未证）：注入点是 3 个 `call eax/edx` 的派发站点
   （`aot/aot_hook_ea.h` 的 `kScriptDispatchEas`），handler 已按当前 `pc` 的 opcode 选好；改 PC 槽
   不保证影响本条指令，而且会让 `pos`/scriptlet 的坐标口径分叉。

**收窄后的形状（私有，不进任何公开头）**：

```cpp
// State 里一个槽（不是 8 槽、没有 entry 归属、没有同址合并、没有每 entry 账）
struct ScriptletRedirect {
    bool armed = false;
    std::uint32_t addr = 0;     // = 入口 jmp 的 `pc + 8`（raw 操作数）
    std::uint32_t raw = 0;      // 入口原 raw（恢复目标）
    std::uint32_t written = 0;  // 我写进去的 delta（CAS 比对）
};
```

- `scriptletInstall` 末段：校验通过后 `st.redirect = {true, f.pc + 8, resume_raw, delta}`（替换 `:377`）。
- probe 在 `on_hits` **之后**（原 §4 第 ⑰ 步的位置）应用：`rd32(addr)` → `wr32(addr, delta)`。
- probe **开头**（原 §4 第 ④ 步的位置）恢复：`if (armed) { if (rd32(addr) == written) wr32(addr, raw); armed = false; }`。
- `scriptletReleaseAll()` 里也恢复一次 —— 它已经被 `instrHookClear` / `instrHookReleaseOwner` /
  `instrHookRemove`（表空时）调用 ⇒ Run 收口 / 最后一个 hook 被撤时不会把脚本体留在 arena 指向。
  ⇒ **`State::mem` 保留**（就为这一处恢复用）。
- `State::probe_serial` / `Entry::hit_serial` **保留**：`instrHookScriptlet` 的 `not_hit` 判据还用它们
  （`:941`）。`Entry::tick_*` / `max_hits` / `patch` / `skips` / `restores` / `restore_conflicts` 删。
- `InstrPatchKind` 整个枚举删（`ScriptArg` 的那段地址算术变成"`f.pc + 8` + `scriptletEntryRaw` 已有的
  校验"）；`targetAddressIn` 四个 case 全删（`instrHookEditLocal` 自带 `int_base + 4*index`）。
- 失败码：`scriptletInstall` 少一个 `too_many_slots`（没有 pending 槽上限）；`once_tick` 仍由
  `instrHookScriptlet`/`Image` 自己判。

> ★ 一句话：**`Tick.patch` 的通用面全删；scriptlet 保留"单槽、只写 `pc+8`、只活一拍"的重定向。**
> 不许为了删 patch 把 scriptlet 换成"永久改 BIN / 复制 dispatcher / 宿主嵌套执行"。

#### 13.3.4 删除清单（文件 / 符号）

| 文件 | 删什么 |
|---|---|
| `src/host/instr_hook.h` | `InstrPatchKind` + `instrPatchKindName` · `instrHookSetPatch` · `instrHookSetTickPatch` · `instrHookCancelPendingAt` · `kMaxPatchSlots` · `InstrHookStatus` 的 `patch/kind/index/value/max_hits/restores/restore_conflicts/skips` · "③ 改"那一段合同注释 |
| `src/host/instr_hook.cpp` | `PendingSlot` · `State::pendings` · `settleSlot` · `restorePendingLocked` · `restorePendingForEntry` · `recordPending` · `instrHookCancelPendingAt` · `instrHookSetPatch` · `instrHookSetTickPatch` · `instrPatchKindName` · `targetAddressIn` · `Entry` 的 `patch/kind/index/value/max_hits/tick_patch/tick_kind/tick_index/tick_value/tick_addr/skips/restores/restore_conflicts` · 条目循环里的 patch 段（`:1251-1291`）· `on_hits` 之后的 one-shot 段（`:1344-1381`）· `instrHookEditLocal` 里的 `instrHookCancelPendingAt` 调用；**新增** §13.3.3 的单槽 redirect |
| `src/ui/plugin.h` | `PluginCallHost::instrHookSetTickPatch`（`:239`）· 头注里的 patch 句（`:101`） |
| `src/plugin/plugin_host.{h,cpp}` | 同名 override（`:200` / `:913`） |
| `src/ui/script_quickjs.cpp` | `jsTickPatch`（`:4202`）· `readPatchTargetArg`（`:4163`）· `"patch"` 绑定（`:4764`）；`tick_writer` **保留**（scriptlet 的归属判据也用它，`:4404` / `:4572`） |
| `src/ui/script_globals.cpp` · `src/ui/guest_string.cpp` | `instrHookCancelPendingAt` 的 4 个调用点（pending 已不存在 ⇒ 删；⛔ 不是改成 assert） |
| `scripts/plugins/plugin.d.ts` | `Tick.patch` · `InstrHookTarget` · `Tick` 注释里的 patch 句 · `EditApi.local` 的"与 tick.patch 相反"对照句 |
| `scripts/plugins/field-point-visible.ts` | `syncGate` 换成 §13.3.2 的形状（`tick.edit.local.set(12, 1)`）；头注第 35-38 / 77-79 行同步 |
| `scripts/plugins/lib/script-positions.ts` | `DRAWOBJ_GATE_EQ` 的注释 + 常量改名（§13.3.2） |
| `scripts/plugins/README.md` · `examples/*.ts` | 提到 `tick.patch` 的文档句（`:187`、`examples/hud-at-pos.ts:8` 等） |
| `tests/instr_hook.cpp` | `instrHookSetPatch` 的 **19 处**调用（用例）（`patch-restore-cas` / `patch-restore-clean` / `patch-edit-cancels-pending` / `pending-multi-slot` / `pending-same-addr` / `pending-remove-isolation` / `pending-slot-limit` …）与 `instrHookSetTickPatch`（`:1896`）→ 删；**scriptlet 用例保留**（改用 redirect 后行为不变：`instr-hook/scriptlet-entry` / `-image` 那几条断言仍然成立） |
| `tests/plugin_runtime.cpp` | `plugin/tick-patch-{cas,limit,local-ptr-int,once-tick}`（`:3546-3700`、`:4126-4140` 与注册处）→ 删 |
| `tools/mutate-check.mjs` | 6 条以 patch 为机制的条目：S0 CAS（`:4441`）· `sink-hit-fields`（`:4479`，注入锚是 `if (!e.patch) continue;`）· `pending-same-addr`（`:4570`）· `pending-multi-slot`（`:4638`）· `tick.patch` 顺序（`:4655`）· `tick.patch`/`once`（`:4689`）→ 删或改写（⛔ 别留"改坏一行但守卫已不存在"的条目） |
| `docs/03-emulator/plugin-runtime.md` | S0 / S2c-2 的 patch 段与 CTest 名（`:858`、`:1618-1620`、`:2137`、`:2141`）→ 实现轮同步（本轮不改） |

**判据（静态）**：`rg 'InstrPatchKind|instrHookSetPatch|instrHookSetTickPatch|recordPending|restorePending|instrHookCancelPendingAt|tick\.patch' apps/emulator-lift/src apps/emulator-lift/scripts` ⇒
只剩 §13.3.3 的私有名（`ScriptletRedirect` 之类）与注释里的历史说明；`ctest -R 'instr-hook'` 绿；
`pnpm typecheck` 绿。

#### 13.3.5 热路径简化（诚实口径：**0 次读**，但命中路径掉一大块）

- **guest 读次数不变**：miss 路径的 3 / 5 读（§2.2）一个不少也一个不多；`restorePendingLocked()` 在空表时
  本来就是一次 `empty()` 判断。⇒ ⛔ 不要拿"删 patch 省了读"当收益。
- **每拍代码**：少一次 `restorePendingLocked()` 调用（换成 `redirect.armed` 的一个可预测分支，同价）。
- **命中路径**（真正的简化）：条目循环里少 `if (!e.patch) continue;` 与 `max_hits` 两个分支、
  `targetAddressIn` 四个 case、每拍 pending 扫描，以及 `on_hits` 之后整段 one-shot 应用
  （~35 行：每命中一次 `findEntry` + 读 raw + 编码 + 写 + `recordPending`）。
- **源码量**：`instr_hook.{h,cpp}` 约 **−250 行**（含注释）；`Entry` 少 13 个字段；`InstrHookStatus` 少 8 个。
- **语义面（最值钱的一条）**：**"每条脚本指令前必须恢复上一拍的写"这个义务消失** ⇒ 门设计里
  "所有提前返回都要先恢复"的约束（§4 第 ④ 步 / §5.3）作废；早退路径不可能再"漏恢复 = 静默改 guest"。
  这也是把 `field-point-visible` 从"每拍瞬时覆盖"改成"一次性持久写"的正当性来源：**写入的东西不再是
  需要偿还的债**。

#### 13.3.6 门设计里随之作废 / 变化的假设

| 位置 | 原来 | 现在 |
|---|---|---|
| §2.2 首行 | "门为空 ⇒ 恢复之后直接返回（0 读）" | 空判可以提到**读任何 guest 之前**（probe 第一步）⇒ 仍然是 0 读，少一次 `restore` 分支 |
| §4 第 ④ 步 | `restorePendingLocked()`（每条指令的义务） | **删**；换成 `if (redirect.armed) restoreRedirect()`（只在 scriptlet 活着的少数拍为真） |
| §4 第 ⑰ 步 | 本拍 `tick.patch` 的 one-shot 应用 | **删**；scriptlet 的 redirect 应用挪到这里（同一位置、单槽） |
| §5.3 | 每拍 restore（空表无副作用） | 作废（写 §13.3.5 的那条替代） |
| §5.13 | 持久 patch（`targetAddressIn` / `recordPending`） | 作废（`instrHookSetPatch` 无产品调用者） |
| §5.16 | `tick.patch` 在 handler 之后应用 | 作废；scriptlet redirect 仍在 handler 之后应用（同一条时序） |
| §5.17 | owner/clear 结算 pending | 只剩"恢复 scriptlet redirect"（`scriptletReleaseAll` 里做） |
| §5.8 | `probe_serial` / `hit_serial` 服务 `tick.patch` | **保留**（`instrHookScriptlet` 的 `not_hit` 判据用它们） |
| §10.3 | `instr_hook` 改动面 | 追加 §13.3.4 的删除清单；`instrHookWhere.script_id` / `InstrGate` 的部分不变 |
| §11 | 3+1 条待裁决 | **不变**（`{script}` 去留仍是第 3 条；scriptlet 的去留已由 §13.3.3 给出结论，不再是裁决项） |
| §13.1 / §13.2 | — | 新增（`g_active` 一处 + 指针判空 assert） |

---

## 14 2026-12-10 区间形态裁决（`{script,lo,hi}`）

> 输入 = `.tmp/plugin-profile/at-range-audit.md`（**一次性取证**，⛔ 不进仓库、不进 test）：
> 15 个被消费窗口的 `lo` 是**唯一外部入口**、`hi` 都是指令边界。本节只写**裁决**与它对门设计的假设更新；
> 取证方法（`gridOf` 重建指令网格 + 区间外引用扫描）与完整 19 行表在那份报告 §2。

### 14.1 裁决

1. **`ctx.once` / `ctx.waitAny` 保留 `{script,lo,hi}`**。区间的语义是"区间内**首个**命中"——武装点可能落在
   窗口**中途**（Run 侧入口由读点泵驱动），这时区间会在**同一趟**的下一条窗口内指令命中，而 `pos: lo`
   要等下一趟。这个差别对 15 个循环 / 回调窗口只值 ≤1 个回调，但它是**区间存在的正当理由**。
2. **`ctx.at` 拒绝 `{script,lo,hi}`**（同时拒绝 `{script}` 单键，§11-3）。`ctx.at` 只允许三种形态：
   **`{script,pos}` / `{script,opcode}` / `{opcode}`**。理由：`at` + 区间 = "窗口内**每条**指令都跑"，
   生产**零消费方**（唯一按"每次命中"计数的 alchemy-helper INFO 窗口用的是 `pos: INFO_READ_INPUT_LO`
   单点）；只有 4 个**不可运行**的示例占位（`lo=hi=0`，今天就被 `range_empty` 拒）。这与"拒绝
   `{script}` 单键"同一个成本面。
3. **区间宽度上限 `hi − lo ≤ 0x1000`**（登记期校验；新回执 `range_too_wide`）。现用最大窗口 =
   `REIGN` 回调体 `0x1EC`（表里最大的 `SBUNKI_CONFIRM_ACTION` `0x23C` 没有插件消费方）⇒ `0x1000` 留 5× 余量。
   目的 = 防"把整本脚本伪装成区间"。
4. **位置表原样保留**：`script-positions.ts` 的 `_LO/_HI` 是**读数 / 文档**，不是 API 形态；`field-point-visible`
   还用 `DRAWOBJ_ENTRY_HI` 做包含性检查。⛔ 不因为 API 收窄就删常量。
5. ⛔ **不迁到单点**（不删区间）：理由见 14.2。

### 14.2 删区间之后门里也**没有**"少一层"可省（点集 ≠ 区间表）

> ⚠ 本节已按 2026-12-10 的模型改写（§3.2–§3.4）：旧版把点建模成 `[p,p+1)` 区间并说"点也进同一张有序表"。
> **那是错的**。新模型里点集与临时 range 表是**两张不同的表**，不是同一张。

- **点集**（`{script,pos}`）是**主索引**：每个 BIN 一个有序小数组（`n_bin<10`），**没有合并 /
  没有 `kMaxIntervals` / 没有 `pos_always`**（§3.3）。删掉区间**不会**让点集变简单 —— 它本来就是点。
- **临时 range 表**（`once` / `waitAny`）是**窄表**：只活到命中的那一刻，典型 0–1 条；它不参与点集、
  不参与任何"合并"。删掉它只会让 `once` / `waitAny` 失去"窗口中途武装"的语义（§14.1-1），**不会**简化主索引。
- **O(1) 的是门**（BIN 哈希 + 点集扫描 + 掩码，§3.2–§3.4）；**`at`/`off` 的编辑也是 O(1)+O(n_bin)**（§7.1），
  因为它们是**整表 `rebuildGate`**（用户第二版明确允许"编辑点多做事"）—— 优化只压在未命中路径上。
- 删区间的代价（审计 §6.2）：**~42 处生产调用点**（34 个 `awaitPosition` + 5 个 REIGN 字面量 +
  3 个 `waitAny` / `waitFirst` 臂）分布在 **13 个路由文件**，其中**只有 `scenario-fellow-switch` 有 CTest e2e**
  （且是 `LIFT_STRESS` 档、默认不跑）；测试另要改 ~250–300 行；**收益 = 0**（主索引一个字节都不省）。

### 14.3 审计证据（压缩表；完整表 + 方法见 `.tmp` 报告 §2）

| 脚本 | 窗口 `[lo,hi)` | 指令数 | `lo` 是该窗口的**唯一外部入口**吗 | 等价 `pos` |
|---|---|---:|---|---|
| TITLE.BIN | `[0x460,0x520)` | 10 | 是（只有 `mouse-callback 10 → 0x460`） | `0x460` |
| SAVE.BIN | `[0x1104,0x11C4)` | 10 | 是（`mouse-callback 10 → 0x1104`） | `0x1104` |
| REIGN.BIN | `[0x2048,0x2234)` | 23 | 是（`mouse-callback 10 → 0x2048`） | `0x2048` |
| REIGN.BIN | `[0x2214,0x2234)` | **2**（`read-mouse-pos` + `read-mouse-button`） | 是（区间外只有一条 `jcc → 0x2214`） | `0x2214` |
| SBUNKI.BIN | `[0x0AF8,0x0B18)` | **2**（同上） | 是（区间外只有一条 `jcc → 0x0AF8`） | `0x0AF8` |
| SBUNKI.BIN | `[0x0B18,0x0C58)` | 14 | 是（唯一 `jmp → 0x0B18`） | `0x0B18` |
| FELLOW ×2 / FIELD / SELACT / BTL / ROOM / INFO / INFOIT | 其余 8 个 | 2–14 | 是（回边 / fallthrough / 单个 `call`·`jcc`；`INFO`/`INFOIT` 连区间外引用都没有） | 各自的 `lo` |
| ALCHEMY.BIN | `[0xD24,0xD28)` | **1** | 是 | `0xD24`（区间本来就退化成一个点） |

- **判据**：区间外没有任何指令引用 `(lo,hi)` **内部**的 label ⇒ 进入该窗口的唯一方式就是 `lo`
  ⇒ `once({script,lo,hi})` 的首个命中**必然**是 `pos == lo`；`hi` 已逐条核对为指令边界（半开区间不切在指令中间）。
- **旁证**（不是只靠静态推理）：三个 `_LO` 已经以 `pos` 形态在**生产**跑过 —— `SAVE_INPUT_CALLBACK_LO`
  （`lib/save.ts:483` 的 `sampleSave`，回调 ≈ 61.9 个/s）、`INFO_READ_INPUT_LO`（`alchemy-helper.ts:531`，
  `INFO_CLICK_DELAY_HITS` 个回调后 click）、`DRAWOBJ_ENTRY_LO`（`field-point-visible.ts:422`）。
- **残余（写清，不当结论）**：① "`lo` 是窗口唯一入口"**没有常驻守卫**（补丁若插入跳进窗口内部的指令，
  `pos: lo` 会静默降级成偶尔漏一个窗口）；② "武装点落在窗口中途"的 ≤1 回调差异无消费者依赖，但它是
  **未被守卫钉住**的语义差异；③ `REIGN` 的区间只有静态证据（v1 的同形 e2e 读数在
  `scenario-fellow-switch` 文件头），本审计没有新的 run 读数。

### 14.4 门设计的假设更新（与 §3 / §4 / §7 对齐）

| 假设 | 更新（2026-12-10 定稿） |
|---|---|
| `at` 的 pos 条目进哪里 | **点集**（`points[]`，有序小数组，**不是**区间表）；同一 BIN 多条 pos 就是多条点，**不合并** |
| `once` / `waitAny` 的 range | **保留**，进该槽的**临时** `ranges`（`vector`，不设上限；`waitAny` 本来最多 32 臂）；登记期校验 `hi − lo ≤ 0x1000`（回执 `range_too_wide`） |
| `any_pos` 标志 | 只为 §11-3 的"runtime 保留 `InstrHookForm::Script`"服务，**与区间无关**。若 §11-3 选删，`any_pos` 一起删 |
| 登记 / 撤的复杂度 | **整表 `rebuildGate`**（O(n log n)，n 小，µs 级）；probe 侧不受影响（§7.1） |
| `instrHookSetTickPatch` 删除后 | 区间 / 点的登记撤仍走 `rebuildGate`（§13.3 只删 patch/pending，不碰槽）；触发点仍是 AddEx / Remove / ReleaseOwner / Clear 四处 |
| `kMaxIntervals` / `pos_always` | **已删除**（不存在区间合并，也就不存在溢出与保守放行）；点集 / range 用 `vector`，**不设上限** |
| `readAtWhere` 的签名 | 加 `allow_range`：`ctx.at` 传 `false`（拒绝区间），`once` / `waitAny` 传 `true`；`plugin.d.ts` 的 `AtWhere` 拆成"`at` 的三形态"与"`once`/`waitAny` 的四形态"（具体命名留给实现轮） |

### 14.5 与 §4 / §7 的冲突点（核对结论）

- **与 §4 无结构性冲突，但 §4 的第 ⑧–⑬ 步已按新模型重写**：`slot_has_pos` = `any_pos || !points.empty() || !ranges.empty()`；
  pos 判定 = 点集（≤n_bin 比较）+ 临时 range；**没有** `intervalTest` / `pos_always`。"有 pos 条件才读
  body/pc"这条判据与 3 / 5 / 10–11 的读次数**不变**。
- **与 §7 无结构性冲突**：§7.1 定稿为"**编辑点整表 `rebuildGate`**"（用户第二版允许），§7.2 定稿为
  **单线程 L0**（`audio_feeder` 早退；无 seqlock / 无原子），§7.3 只剩"索引不可信"一条退路。
- **与 §11 的关系**：本节是**裁决**，不新增待裁决项；§11 仍是 3+1 条。若 §11-3 选"连 runtime 的
  `InstrHookForm::Script` 一起删"，门里的 `any_pos` 随之消失（点集与 range 不受影响）。

---

## 15 实现注记（2026-12-10）

> 实现轮（`REQ-01M9EBPVAG7P4F0CYE9ANNH5GY`）落地后与上文的两处差异。**不是推翻裁决**，是记录实际形状。

- **`has_opcode_entry` 保留给慢路径**：§10.3 原写"被槽/全局掩码取代 ⇒ 删除"。实际保留它是为了让
  `probeSlowPath`（`gate.index_untrusted` 的唯一退路）仍能在 name-only 条目 / 索引不可用时按旧闸门读 opcode；
  快路径完全不读它，只看 `BinSlot::has_opcode` / `global_has_opcode`。
- **`script_id` 的懒写回两条路径都删**：§5.10 / §6.2 原写"只保留在退化路径"。实际慢路径也**不**在 probe 里
  改写 `Entry::script_id`（只在 `Frame` 内缓存名字）——避免"probe 改 entry id"与门/状态分叉；
  name-only 条目由 `rebuildGate` 标 `index_untrusted`，整条 run 走慢路径。
