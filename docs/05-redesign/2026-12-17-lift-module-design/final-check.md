# 最终一致性复核（`final-check`）

> 复核者：独立最终复核 subagent `final-check`（非任何模块作者；只读）。
> 日期：2026-12-17。工作树：`/Users/nekosu/Documents/Projects/amayui-re`，`main`，macOS arm64。
> 对象：`README.md`、`RESOLUTIONS.md`、`review-a-post.md`、`review-b-post.md`，以及 `01`–`12`。
> 方法：对照 B1–B4、P1–P6、A1/A6/A7/A18、R1–R12、D1–D13 与 Stage0/FLS/PTD/cost，用 `rg` 逐节核对签名/字段/枚举/归属；不采信“已修”的自述。
> 约束：只写本文件；未改任何模块文档、归档、方案、代码；未构建、未测试、未 commit、未起子代理。

---

## 0. 结论摘要

| 范围 | 结果 |
|---|---|
| **B1–B4** | **B1 pass、B2 pass、B4 pass；B3 fail（文档级）** |
| **P1–P6** | **6/6 pass**（P3、P5 各有一条低严重度注释/待确认残留，不改变已冻结类型/枚举） |
| **A1/A6/A7/A18** | **A1 partial（仅 B3 命名）；A6 fixed；A7 fixed；A18 partial（12 侧 fixed，08/09/01/05 仍有 stale）** |
| **R1–R12** | **R1–R12 全部无原残留（12/12 通过）**；另有 A18 类 stale（见 §2.3） |
| **decisions** | D1–D13 无新硬违反；**D9/A14 的 `IsProcessorFeaturePresent(10)` 值在 09 §4.4-11 仍写“值仍可裁决”**（与 A14/09 §3.8 的 `=1` 冲突） |
| **真语义阻塞项** | **无高；中 2 项**：09 的 A14 残留、08 的 `__XcptFilter` 归属残留 |
| **能否进入实现** | **可并行开工**：01/02/03/04/05/09/10/11/12；**06/07/08 的 Stage 0/非依赖切片也可开工**。Full 的搜索/展开与精确异常集需 P0-1/P0-4 实验前置；接口签收前先清 B3 命名两处与 A14 一句 |

**一句话给父级**：B1/B2/B4、P1–P6 已真正落地；现在没有会卡编译的签名/字段冲突。剩余两处语义级文档冲突（09 A14 值、08 `__XcptFilter` 归属）应在本轮清掉；B3 只剩 02/11 两处命名文字（07 有内联别名，不会编译失败，但会让“A1 已冻结”签不了字）。

---

## 1. 阻塞项修复确认

### B1 `call_filter` —— **pass**

- 06 明确采用 4 参 canonical：
  - 06 §3.3.2 L464：`**GuestFrameDesc::call_filter 的唯一 canonical 为 4 参**：int call_filter(void* frame_ctx, uint16_t rec, uint32_t ep_ea, uint32_t establisher_ea)；rec 是当前 GuestScopeDesc 的 scope record 索引（uint16_t）；**06 唯一定义 GuestFrameDesc/GuestFrameNode**，07 删除其重复定义并改为 4 参调用；不保留 3 参版本。`
  - 06 §4.2 L766 的结构体字段与 06 §9.5 L1143、§6.4 L947 均为同一 4 参。
- 07 只引用 06 的类型，不重复定义：
  - 07 §3.5.1 L409–410：`using GuestFrameDesc = eh::GuestFrameDesc;` / `using GuestFrameNode = eh::GuestFrameNode;`（“07 只引用/别名 06 的类型，不重复定义任何字段”）。
  - 全仓 `struct GuestFrameDesc` / `struct GuestFrameNode` 的唯一定义在 06 §4.2 L761/L769；07 无结构体定义。
- 07 搜索调用已改为 4 参：
  - 07 §3.5.2 L446：`disp = d.call_filter(node.frame_ctx, rec_index, view.ep_ea, establisher_ea)`。
  - 07 §3.5.2 L453 明确 `rec_index` 是 `GuestScopeDesc` 的 scope record 索引，不是结构体。
- 07 复核修订 L1074 明确“review-b-post 的 3 参 view 建议被取代”。

**判定**：pass。06/07 双侧签名、参数、owner 定义一致。

### B2 `type_match` —— **pass**

- 06 传 `handler.handler_type_ea`，明确第一参是 `HandlerType*` EA：
  - 06 §2.7 L169：`type_match 的 handler_type_ea 是 HandlerType 的 EA（HandlerType*；pType@+4/adjectives@+0），不是 pType（TypeDescriptor 地址）`。
  - 06 §3.2.4 L404：`if rtti::type_match(handler.handler_type_ea, ct_ea, ex.throw_info_ea):`。
  - 06 §3.8 L580 同调用；06 §4.1 L633 的 `EhHandler` 新增 `g32 handler_type_ea; // HandlerType*`，`type_desc` 仅作 catch-all 判零/诊断。
  - 06 §9.5 L1144（P2）明确“不再传 `handler.pType`”。
- 08 原型与字段偏移一致：
  - 08 §3.2.1 L228：`bool type_match(g32 handler_type_ea, g32 ct_ea, g32 thrown_ti_ea)`；L244 明确 `handler_type_ea` 是 `HandlerType*` guest EA（`adjectives@+0`、`pType@+4`、`dispCatchObj@+8`、`addressOfHandler@+0xC`），`PType` 从 `+4` 取。
  - 08 §4.3 L688 原型/§4.3 L712 再次固定“06 传 `handler.handler_type_ea`，不得传 `handler.pType`”。
- 06 §2.3 L120/L124/L172 与 08 的 HandlerType 字段布局一致。

**判定**：pass。06 不再把 TD 地址当 HandlerType*；08 的偏移/谓词一致。

### B3 搜索名 —— **fail（文档级，2 处；07 有内联别名，不导致编译错误）**

已满足的部分：
- 07 公共名为 `guest_dispatch_search(view)`：
  - 07 §3.5.2 L454：`搜索函数的 canonical 公共名是 guest_dispatch_search(const GuestExceptionView&)；06/08/11/12 一律调用该名字。本文的 search(view) 只是内部别名/简写，不再作为唯一对外名。`
  - 07 §4.1 L711 声明、L712 内联别名 `inline DispatchResult search(const GuestExceptionView& v) { return guest_dispatch_search(v); }`；§4.2 L753、复核修订 L1077 同。
- 06/08/12 使用该名：06 §3.2.1 L333、§3.3 L459；08 §3.8 L460；12 复核修订 L41/§4.3 等；11 主表 L1049/L1286 也使用 `guest_dispatch_search`。

未满足：
1. **02 把法定义名说反了**：
   - 02 §2.2 L298–300：``search(view) 是 07 的法定义名（`guest_dispatch_search` 不是 02 的引用名，若保留只是 07 侧别名）``。
   - 02 §9 L2070–2072（B3 行）重复：`异常搜索的 canonical 名是 07 的 search(view)；guest_dispatch_search 不是 02 的引用名（若 07 保留它，只是 07 侧别名）`。
   - 与 07 的 B3 裁决（07 复核修订 L1077：`canonical 公共名改为 guest_dispatch_search(const GuestExceptionView&)；search(view) 保留为内部别名/简写`）直接冲突。
2. **11 仍有一处使用 `search(view)`**：
   - 11 §2.8 L404（07 依赖行）：`... GuestExceptionView/search(view)；fault 终止；...`。
   - 11 的调用/接口主表（L1049、L1286）已用 `guest_dispatch_search`；此行为残留。

补充：07 §4.7 L806 的“已冻结”列表仍写 `search`（它是 07 自己保留的别名，非对外引用，不构成跨模块错误，但建议顺手写全名）。

**判定**：**fail**。06/08/12/07 正确；11 一处、02 两处与 B3 冻结冲突。07 保留 `search` 内联别名，所以不会造成编译/运行错误，但会使“A1 搜索接口已冻结、06/08/11/12 使用公共名”这一签收条件不成立。最小修改：02 §2.2/§9 改引 `guest_dispatch_search`（或只写“07 提供搜索，02 不引用”且不宣称 canonical）；11 §2.8-07 行改 `guest_dispatch_search(view)`。

### B4 10 exit 3 —— **pass**

- 07 有定义：
  - 07 §4.1 L718–719：`[[noreturn]] void guest_trap(TrapKind kind, uint32_t guest_ea, uint32_t site_id);` 与 `[[noreturn]] void guest_terminate(const FaultRecord& record, const char* why);`。
  - 07 §4.2 L754 接口表：`guest_trap` 不进入搜索，构造 `FaultRecord` 后转 `terminate_guest_fault`；`guest_terminate` 等价 `terminate_guest_fault`；均遵守 2/3/4 合同。
- 10 选定并写死，无“待确认”：
  - 10 §0 修订 L36：10 的 exit 3 非搜索路径使用 `guest_trap(TrapKind::Other, ea, site_id)` / `guest_terminate(record, why)`（07 已提供，不再待确认）。
  - 10 §4.4 L1295：`B4 已定：10 的 exit 3 非搜索路径用 guest_trap(TrapKind::Other, guest_ea, site_id)（默认）或 guest_terminate(record, why)`；不构造 `FaultRecord`，不走 `guest_dispatch_search`。
  - 10 §4.2 L1219/L1224 注释与 §4.3 L1252 同；`rg '非搜索.*待确认|待 07 确认' 10` 无命中。

**判定**：pass。

### P1–P6 —— **6/6 pass**

| # | 项 | 判定 | 证据 |
|---|---|---|---|
| **P1** | `call_filter` 4 参 | **pass** | 06 §3.3.2 L464、§4.2 L766、§9.5 L1143；07 §3.5.1 L409–415、§3.5.2 L446、复核修订 L1074；07 只 `using` 06 类型（L409–410） |
| **P2** | `type_match` HandlerType* | **pass** | 06 §2.7 L169、§3.2.4 L404、§3.8 L580、§4.1 L633；08 §3.2.1 L228/L244、§4.3 L712 |
| **P3** | 04/07 fault 类型对齐 | **pass（低残留见注）** | 04 §4.3 L900–933：`FaultAccessClass`（9 值）、`FaultSiteInfo`（`Site` 为别名）、`FaultClassification`；07 §4.1 L647–672：保留 `FaultClass`（4 值），`FaultRecord` 嵌入 `FaultClassification classification` 与 `FaultSiteInfo site`；07 L648/L661 写明 04 owner、不复制。**低残留**：07 §4.1 L655–659 的注释草图仍把 `Site` 写成 4 字段、`FaultSiteInfo` 写成含 `Site site`、`FaultClassification` 顶层带 `RegionKind region`；04 实际是 `using Site = FaultSiteInfo`（flat 字段，含 `fault_guest_ea`/`region` 在 `FaultSiteInfo` 内）。权威定义在 04，07 注释应改为“引用 04 §4.3”，不改变实现 |
| **P4** | 05 `usable_low = StackRegion.usable_low` | **pass** | 05 §3.2 L209：`StackDesc.usable_low = StackRegion.usable_low`；`region_low = StackRegion.base`；04 §4.2 L824–832 定义 `base = guard 起`、`usable_low = base + guard_bytes`；全仓无 `usable_low = StackRegion.base` / `usable_low = base` |
| **P5** | 07 `FaultPolicy` enum + 03 `state_thunk` 调度器 | **pass（低残留见注）** | 07 §4.1 L729：`enum class FaultPolicy : uint8_t { Stage0_Terminate, Full };`；§4.1 L736–743 映射 `Mode::Stage0→Stage0_Terminate`、`Mode::Full→Full`；03 §4.1 L612：`void state_thunk(FaultSiteId site_id, GuestStateSnapshot* out)`，§3.2 L280/§4.3 L662 同；07 §4.1 L640–644 按 `state_thunk_id != 0` 判定并用 `site_id` 调用。**低残留**：12 §4.4 L661 仍把“`FaultPolicy` 与 `Mode`/`CheckPolicy` 同投影的最终接口”列为待确认（07 已定义；12 §3.4.1 L357/L479 已引用） |
| **P6** | 02 `ModuleFnDesc` 字段 + 唯一 `register_module_functions` + `declare_root` 删除（01 同步） | **pass** | 02 §4.1 L1267–1280 给出字段（`ea/module_id/root_kind/export_name/ordinal/has_ordinal/owner/rva`；不含 ABI/`guest_fn32`）；02 §4.2 L1063 唯一根路径；02 全文 `declare_root` 仅为“已删除/不存在”的历史说明；01 §3.1 L295–312 的 `FunctionRoot` 与之 1:1，01 全文无 `declare_root`；12 复核修订 L43–44、§1.5 L122、L981 记为已冻结 |

### A1/A6/A7/A18 是否可升为 fixed

| 裁决 | 判定 | 依据 |
|---|---|---|
| **A1 搜索先于展开** | **partial（仅 B3 命名）** | 机制与类型已 fixed：06 §3.2.1 L333、§3.3 L459/§3.7 L541、§4.2 L761–772；07 FB-D2 L78、§3.5.1 L409–415、§3.5.2 L446；06 删除 `raise_foreign`（§3.7 L563）；07 不再重复定义描述符。**唯一未闭合**：B3 的 02/11 两处命名（见上）。修掉后**可升 fixed** |
| **A6 `type_match`** | **fixed** | 06 §2.7 L169、§3.2.4 L404、§3.8 L580 改用 `handler.handler_type_ea`；08 §3.2.1 L228/L244、§4.3 L712 为 canonical；06/08 均明确 `td_equal` 仅用于 `operator==`/异常规格；11 §3.2.2 R(08)（11 L528）、12 复核修订 L28 引用 |
| **A7 ABI/varargs** | **fixed** | 02 §4.2.2 L147–157 为 canonical（`GuestAbi`/`AbiId`/`GuestCallFrame`/`GuestRetBuf`/`InvokerFn`/`VarargBlock`）；10 L55/L997–1001 仅保留 `AbiDesc`/`HostFnRef` 别名/历史；11 复核修订 L37 用 `g32 arg_area`（+可选 `slot_count`）；12 L28/L41 用 `g32 arg_area`，无旧名接口；07 trap/fault API 为唯一（B4） |
| **A18 stale / 12 集成** | **partial** | 12 侧 fixed：12 L6/L28/L43/L118–120/L645–650 接入 08/10/11 输入；10 的旧同步提醒已清（10 L43）；09/11 头部已清。**残留**：08 §4.5 L724/§4.6 L738/§9.1 L1037 仍称“01 §4.1 目前写‘08 无直接接口’，需补接口行”（01 §4.1 L715 **已有 08 行**）；08 §1.2 L47/§4.5 L731 仍写 `FP/__XcptFilter 归 07/09`（A17 owner 为 **11 T(full)+09 码表+06 调用**，09 §4.4 L755–756/§3.10 L485 明确）；09 L209/L755/L996/L1068 仍称 11 表“仅标签/不可达/需改”（11 L563 已 R(09)、L799 已整链 R(09)）；09 L757 仍把 `IsProcessorFeaturePresent(10)` 值列为待裁决（A14 已定 1）；01 L1113/L1124 仍称 11 需改 01 §1.5（11 L45/L1314 已是 `01 §1.4/§4.3`）；05 L881 仍称“A3 仍需 01 文档同步”（01 L33/L1100 已按 A3 改） |

---

## 2. R1–R12 stale/旧名核对

### 2.1 R1–R12

| # | 原残留 | 判定 | 当前证据 |
|---|---|---|---|
| **R1** | 10 的 `CrtArgReader` | **已清（pass）** | `rg CrtArgReader 10-win32-shim.md` 无命中；10 L43 已关闭 11 `FormatService`；11 L37/L1250 仅为“删除/降级/不另造”；02 L1607 为历史映射说明 |
| **R2** | 10 称“11 当前正文仍旧/format 可选” | **已清** | `rg '当前正文仍' 10` 无命中；10 L43 写“已关闭” |
| **R3** | 10 称“12 当前正文仍有 08/10/11 未产出” | **已清** | `rg 当前正文仍 10`、`rg 未产出 10` 均无命中；12 L6/L28/L118/L119 已“已产出/已接入” |
| **R4** | 10 的非搜索终止“待 07 确认” | **已清** | 10 L36/L1295 已写 B4 定；10 L1252/§4.3 改用 07；`rg 非搜索.*待确认 10`、`rg 待 07 确认 10` 均无命中 |
| **R5** | 12 的 `ShimDecl` 仍用 `HostFnRef` | **已清** | 12 L119/L649 为 `host_fn: HostFn`；`rg HostFnRef 12` 无命中 |
| **R6** | 12 仍待确认 `AbiDesc`/`VarArgSpan` | **已清** | `rg AbiDesc 12`、`rg VarArgSpan 12` 均无命中；12 L28 用 `g32 arg_area`+`slot_count`；12 L18/L40 记 A7 canonical 已统一 |
| **R7** | 05 的 `EhThreadState`/`ThreadExceptionState` 同对象待确认 | **已清** | 05 L21/L502/L514 明确“两个独立对象，不再列为待确认”；`rg 同一对象 05`、`rg 共享投影 05` 均仅见否定句 |
| **R8** | 03 的 `12 §12.8` | **已清** | 03 L783/L860/L1003 改为 `AGENTS.md §12.8`；`rg '12 §12.8' 03` 无命中 |
| **R9** | 10 的 `05 §3.6.7` | **已清** | `rg '3\\.6\\.7' 10` 无命中；10 L59 用“05 §3.6 第 6 条” |
| **R10** | 10 的 `FormatService`“最终类型名/字段”待定 | **已清** | 10 L43 已关闭；10 L515/L1236/L1308 用 11 `FormatService::format_a(const CrtFormatRequest&)` |
| **R11** | 10/07 终止入口未选 | **已清** | 10 L1252/L1295；07 §4.2 L754；07 §4.1 L718–719 定义 |
| **R12** | 10 的 FormatService 最终字段待定 | **已清** | 同 R10；12 L119/L650 也以 11 `CrtFormatRequest` 消费 |

**R1–R12 结论：全部无原残留（12/12）**。

### 2.2 全局旧名 grep（只应收敛为别名/否定/历史）

| 旧名 | 命中位置（当前） | 性质 |
|---|---|---|
| `CrtArgReader` | 02 §3.3 L597（描述 11 旧名以 `arg_area` 为输入）、02 §4.2.2 L1607（删除/降级）、11 L37（删除/降级）、11 L1250（11 不另造） | 均为否定/历史；**无接口使用** |
| `VarArgSpan` | 02 L147/L157/L1607；03 L435/L695/L1000；10 L55/L302/L521/L1261/L1590/L1720；11 L37/L89/L1250 | 均为“删除/禁止/旧名”；**12 无命中** |
| `HostFnRef` | 02 L152/L1605（映射）、10 L1001（“旧 HostFnRef 概念拆为…”） | 历史/映射；**无别名定义、无使用** |
| `AbiDesc` | 02 L29/L147/L1600（别名清单）、10 L192/L293/L997（`using AbiDesc = GuestAbi; // 10 旧名`） | 允许的别名/历史；**12 无命中** |
| `FaultInfo` | 04 L31/L521/L935/L1060；06 L68/L286/L313/L563/L774/L832；07 L661/L764/L806/L815；08 L40/L460；10 L36/L685 | 全为“删除/不再定义/收敛”说明；**无运行期重定义** |
| `ForeignRecord` | 06 L543/L563/L774/L832；07 L764/L771；08 L460/L1023 | 全为否定；**无定义** |
| `declare_root` | 02 L199/L1089/L1564/L1608/L1701（“已删除/不存在”）；12 L43/L44/L122/L641/L655/L656/L764/L981（“已删除”） | 历史；**01 无命中** |
| `FaultClass::Module` | 全目录无命中 | 已不存在 |
| `usable_low = StackRegion.base` / `usable_low = base` | 全目录无命中；05 L209 为 `usable_low = StackRegion.usable_low` | 已改正 |

### 2.3 指定模块专项

- **12**：`rg 'declare_root|最终形状|ModuleFnDesc 最终' 12` 只命中 `declare_root 已删除`；无“ModuleFnDesc 最终形状待确认”。P6 在 12 L44/L122/L981 明确“已冻结，不再列未决”。**false（不存在原残留）**。
- **10**：`rg '当前正文仍|3\\.6\\.7|非搜索.*待确认' 10` 无命中；10 L43 明列“已关闭：07 guest_trap/guest_terminate（B4）；11 FormatService 接口”。**false**。
- **05**：`EhThreadState`/`ThreadExceptionState` 不再列为“同一对象/共享投影”待确认；05 L502 与 L514 明确两个独立对象。**false**。
- **03**：无旧 `§12.8`，均为 `AGENTS.md §12.8`（03 L783/L860/L1003）。**false**。

### 2.4 A18 类 stale 残留（R1–R12 之外）

| 位置 | 残留（原句/现状） | 性质 |
|---|---|---|
| 08 §4.5 L724、§4.6 L738、§9.1 L1037 | `01 §4.1 目前写“08 无直接接口”，需补接口行` —— 01 §4.1 L715 已有 `08 RTTI/exception_ptr` 行 | 文字 stale；不阻塞 08 |
| 08 §1.2 L47、§4.5 L731 | `FP 异常码/__XcptFilter 归 07/09` —— 与 A17（11 T(full)+09 码表+06 调用；09 L485/L755–756、11 L528）冲突 | **归属语义冲突**（见 §4） |
| 09 §4.4 L755、§8.2 L996、§9.1 L1068、§2.5 L209 | `11 现表“仅标签/不可达”需改为 R(09)`/`需 11 更新` —— 11 L563 已 R(09)、L799 已整链 R(09)、L506 同 | 文字 stale；11 已修 |
| 09 §4.4-11 L757 | `IsProcessorFeaturePresent(10) 最终取值（本设计推荐 1；A14 已定定义归属，值仍可裁决）` —— A14/09 §3.8 L435 已定 `=1`，01 L30/L667、10 L8/L1288 同 | **语义级残留**（见 §4） |
| 01 §9 L1113/L1124 | `11 引用 01 §1.5 需 11 自行改为 §1.4/§4.3` —— 11 L45/L1314 已是 `01 §1.4/§4.3` | 文字 stale |
| 05 §4.5 L881 | `A3 对账（已裁决…仍需 01 文档同步）` —— 01 L33/L1100 已按 A3 删除旧句 | 文字 stale |
| 12 §4.4 L661 | 仍把 `FaultPolicy` 与 `Mode`/`CheckPolicy` 同投影的“最终接口”列为待确认 —— 07 L729/L736–743 已定义 enum 与映射 | 文字 stale（不阻塞） |
| 07 §4.1 L655–659 | `Site`/`FaultSiteInfo`/`FaultClassification` 草图 vs 04 §4.3 L919–933 实际定义（见 P3 注） | 低严重度注释 stale |
| 02 §2.2 L298–300、§9 L2070–2072 | 把 `search(view)` 说成法定义名、把 `guest_dispatch_search` 说成别名 | B3 命名冲突（见 §1） |
| 11 §2.8 L404 | `GuestExceptionView/search(view)` | B3 命名残留（见 §1） |

---

## 3. decisions 对齐

| 口径 | 判定 | 证据/说明 |
|---|---|---|
| **D1 平台同等** | **通过** | 01 §1 L71、05 顶部 L6、12 §6.4；01/05/07/12 均两端；12 的 MSVC 是工具链不构成平台优先 |
| **D2 shim 不透传** | **通过** | 10 G1 L53、G9 L61、G10 L62；01 §3.4/§5；12 §3.4.2 `T-SOURCE`；04/05 仅作宿主设施 |
| **D3 RTTI 直接支持** | **通过** | 08 主方案 T 路线（§3.1 L188）；`___TypeMatch` R(08) helper（11 L528）；06/11/12 host RTTI off |
| **D4 线程只 DSound+WinMM** | **通过** | 05 §3.13 L72/L120；10 G12（L45 ⑨ DShow 只同步）/§3.13；07 L572 明确 DShow async 不在范围；MF/ConcRT 门控 |
| **D5 标准 x86 ABI + 特判** | **通过** | 02 §2.4；10 §2.5；A7 后 10/11 用 02 `GuestAbi`/`AbiId`；无 `.c`/IDA 真源 |
| **D6 无 oracle / 不全状态比较** | **通过** | 12 §6.1 L753–755（不设独立 oracle、不 bit-identical、旧 AOT 不作参考）；12 L62 B10；06/07/08/09/11 探针均标非整机 oracle |
| **D7 IAT 编译期** | **通过** | 01 L5/L6 L26–27；02 §3.4；10 G2；12 pin；运行时注册只留动态目标（01 L27/L562） |
| **D8 EFLAGS helper 内部** | **通过** | 02 L37/L124/L368/L1622；03 L753；09/11；`__CIsqrt` ZF 仅 `HelperAnnotation` |
| **D9 FP M1/UB/PC** | **基本通过，1 处残留** | 09 L15（M1 主、`IsProcessorFeaturePresent(10)=1`）、L435；D11 x87→double 09 L7；UB L7；PC=53/64 09 L15/L404；11/12 编译合同（12 B7/§3.4.2）。**残留**：09 §4.4-11 L757 仍把值列为待裁决（见 §4） |
| **D10 旧实现复用/不继承** | **通过** | 07 §7.2 L930–941、08 §7.4 L912、09 L227/§7.3、10 §7.2、11 §7.3、12 §7.3；全目录无 `%st`/canonical/旧派发表/旧 TLS 共享作为新前提 |
| **D11 x87→double** | **通过** | 09 L4/L7/L404/L487；11 L698/L799；12 B7；`_strgtold12_l` 整链 R(09)（11 L799） |
| **D12 真线程** | **通过** | 05 L6/L135/L399；10 G8/G12；D4 范围；无 GIL/单令牌恢复（05 L1045） |
| **D13 AGERC 延后、不默认 stub** | **通过（默认 scope 待用户）** | 01 L13/L34/L159/L562/L790–791；10 G18；11 §2.6/L1314；12 `ModuleScope`；A29。本轮 AGERC 是否 in-scope 仍待父级/用户（非互斥） |
| **Stage0 / Full** | **通过（S0-6A/B 待用户）** | 12 B3 L55/B8 L60/§3.4.1 L414；06 §3.1/§3.6；07 FB-D5 L81/§3.8 L586；`-fno-exceptions`/S0-6B 对齐。S0-6A/B 仍待 06/用户（A12 数据已备） |
| **FLS** | **通过** | 01 L8 L29、L74、L693；05 L451；10 L59/L62；11 §3.9/§4.5；12 B13/pin；默认 `Present`、`AbsentXp` 显式 |
| **PTD** | **通过** | 11 §4.1/§4.4/§4.5 owner/accessor；05 L21/L502/L469（不分配 PTD，只给槽/回调）；06/07 经 11 accessor（05 L469、07 L80） |
| **cost（12 30–53、M18 边界）** | **通过** | 12 §8.4 L1031–1038：合计 `30–53（点估约 41）`，T6/T7/T8 与 08/10/11 分账边界；08 L999 默认合计 `约 8–19`；10 W0–W12 与 12 W1–W17 区分（12 L1032） |
| **A19 Full checked / Mode–FaultPolicy 投影** | **通过（12 §4.4-7 文字残留）** | 07 L729/L736–743；04 L30/L515–525；03 L753–770；12 L357/L371/L412/L479/L537。A14 值见 §4 |

---

## 4. 仍存在的真冲突/阻塞项

> 只列会阻止并行实现或会导致语义错误的。纯命名（B3）与低优先 stale 不放进本表（见 §2.4 / §5）。

| 严重度 | 项 | 位置/原句 | 为什么是真冲突 | 建议归属/最小修改 |
|---|---|---|---|---|
| **中** | **A14 `IsProcessorFeaturePresent(10)` 值仍写“可裁决”** | 09 §4.4-11 L757：`IsProcessorFeaturePresent(10) 最终取值（本设计推荐 1；A14 已定定义归属，值仍可裁决）`；而 09 §3.8 L435：`M1 选择 = 1（SSE2 可用），两端 shim 都返回 1`；01 L30/L667、10 L8 消费/转发 `=1`；A14 已冻结 `09 唯一定义` | 若 09 实现者按 §4.4 选 0，guest 会走 x87 fallback（`[0x55F2E8]`/`__ftol2_sse_excpt` 分支），语义与 A14/M1/01/10 的前提相反 | **09**：删除/改写该句为“A14 已定 `=1`；未来变更需显式裁决”；与 09 §3.8 L435 同步。**不**改 01/10/12 |
| **中** | **08 把 `__XcptFilter` 归属写成 `07/09`** | 08 §1.2 L47：`FP/__XcptFilter 语义（07/09）`；08 §4.5 L731：`FP 异常码/__XcptFilter 归 07/09` | A17 的 owner 是 **11 T(full)+09 码表+06 调用**（09 L485/L755–756；11 L528；07 L806 只 record/视图）。照 08 的依赖行实现会让 07 承担 disposition，或让 11/06 缺登记 | **08**：两处改为“`__XcptFilter` 归 11 T(full)+09 码表+06 调用；07 只 record/视图（A17）”；08 本身不实现 |

**无高严重度阻塞**。当前没有会让 06/07/08 编译不过或调用错签名的项（B1/B2/B4 已修）。

**不放入阻塞表但需签收前处理**：
- B3 命名：02 §2.2/§9 + 11 §2.8-07 行（见 §1）；07 有别名，不阻塞代码，但阻塞“A1 冻结”签字。
- 08 §4.5 L724/§4.6 L738/§9.1 L1037（01 08 行已存在）、09 L209/L755/L996/L1068（11 已改）、01 L1113/L1124、05 L881、12 L661、07 L655–659 注释：均不改变类型/语义，属于清尾。
- S0-6A/B、`ModuleScope` 默认、`current_exception` G/H、M2：**用户/父级未决**（文档已标注），不是互斥；影响 Stage 0 正常退出/完整集范围与验收，见 §5。

---

## 5. 能否进入实现

### 5.1 可并行开工

**接口已冻结、现在即可按模块开工**：
- **01**：P6 根路径/`ModuleFnDesc` 已冻结；A3/A4/A10/A11/A28/A29 已落。
- **02**：ABI canonical/`ModuleFnDesc`/`register_module_functions` 已冻结；P6 已落；仅 B3 文字需与 07 对齐（不阻塞 02 代码）。
- **03**：A5 `AbiFacts`/`FaultSiteDesc`/`state_thunk` 调度器、A7 local wrapper、A19 Mode 投影已落（P5 调度器 03 L612）。
- **04**：A2/P3 类型、A8 `StackRegion`/`HandleRef`、A19 Mode 已落。
- **05**：A3/A9/A16、`StackRegion` P4、A9 两槽已落。
- **09**：A14/A17/A31、M1/M2/UB/PC 已落；除 §4 的 A14 一句外。
- **10**：A7/A8/A10/A16/A24/A25/A27/A28/A29/B4 已落；B3 为引用名（10 不调用搜索）。
- **11**：A6/A9/A10/A13/A17/A21/A23/A24/A26/A31、PTD owner/FLS 已落；B3 的 L404 为表内引用。
- **12**：A18/12 集成、A19/A28/A29/A30/A31、`ModuleFnDesc`/`guest_dispatch_search`/B4 已落；P5 的 L661 为文字。

**06/07/08**：B1/B2/B4 已冻结，**06 的 Stage 0 正常帧/正常清理/`NormalExitSpecialOverride`、07 的 Stage 0 fault 捕获/终止、08 的 RTTI 数据识别/启动 exception_ptr/非 catch 匹配切片均可先开工**。Full 的搜索/描述符联调可开始写，但**搜索停止条件（内层 C++ typed catch + 外层 SEH4 filter）是 P0-4 待验证项**（06 §3.7 L547、07 §8.2 P0-4）；验证结果出来前，不要把该组合写成“已验收”。

### 5.2 仍需前置（不阻塞接口写码，但阻塞 Full 验收）

- **P0-1**：SSA 精确 CONTEXT 可恢复性（03 §4.1 L586/L599–615、07 §4.1/L386、12 §6.3）。
- **P0-4**：搜索/SEH4 顺序与“内层 C++ typed catch + 外层 SEH4 filter”停止条件（06 L547、07 §8.2）。
- **W1–W17 / 05**：win64 arena 栈/线程/FLS/PTD 实验（05 §8、12 §8.4；12 L1032 T7）。
- **A19 Full checked 策略**：04/03/07 的 checked helper 与精确 `FaultRecord` 实测（12 B11/§3.4.1；04 §4.6）。
- **探针合同**：`T-FP`/`T-EH`/`T-RTTI`/`T-SOURCE` 等（12 §6.2–6.3）。
- **用户/父级裁决**：S0-6A/B（Stage 0 正常退出：abort 还是最小 host try）、`ModuleScope` 本轮默认（AGERC 是否 in-scope）、`current_exception` G/H 是否首版支持、M2 是否投入、`GuestEnvProfile` 其余默认字段/工具链/LTO（12 §4.4 L655–661、05 L58/L1176、11 L58）。

### 5.3 最终确认动作

1. **清 B3**（2 处）：02 §2.2/§9 与 11 §2.8-07 行统一为 `guest_dispatch_search(view)`（02 可直接写“02 不引用搜索 API”，不要宣称 canonical）；07 §4.7 L806 的 `search` 顺手写全名。清完后 **A1 可升 fixed**。
2. **清 §4 两处语义残留**：09 §4.4-11 删“值仍可裁决”（冻结 `=1`）；08 §1.2/§4.5 的 `__XcptFilter` 归属改为 A17/11+09+06。清完后 D9/A17 无矛盾。
3. **清 §2.4 的 stale**（08 S1、09 S3、01 S20、05 A3、12 P5、07 注释）：由各 owner 各改本文件，不重开裁决。
4. **用户/父级裁决 5.2 的四项开放项**，写进各自 `待确认` 的关闭条；不要新开第二套 enum/mode。
5. **接口冻结以共享头能编译 + 字段一致为准**（04/07 `FaultRecord` 内嵌、02 `ModuleFnDesc`、05/04 `StackRegion`、06/07 descriptor、03/07 `state_thunk`）；不以“文档都写了同一句话”为准。
6. 冻结后按模块并行：**01–05/09–12 全量切片**；**06/07/08 先 Stage 0 与非依赖切片**，Full 联调按 P0-1/P0-4/W 结果放行。Full 不得把 Stage 0 桩当完整集验收；任何未纳入路径必须显式 abort/偏差。

---

## 6. 复核方法与引用

- **阅读**：`README.md` 全文；`RESOLUTIONS.md` 全文（A1–A32、B、C）；`review-a-post.md`、`review-b-post.md` 全文；`../2026-12-17-lift-verification/decisions.md` 的 A/B/C/D 段；`01`–`12` 的目标章节：
  - 06 §2.3/§2.7/§3.2/§3.3/§3.7/§4.1–4.2/§9；07 §3.5/§4.1–4.2/§5.3/复核修订；08 §2.3/§3.2/§3.8/§4.1–4.6/§9；04 §3.5/§4.2/§4.3/§4.7；05 §3.2/§3.10/§4.1/§4.5/§8；01 §3/§4.1/§4.2/§5/§9；02 §2.2/§2.7/§4.1/§4.2/§9；03 §3.8/§4.1/§4.2/§5.4/§9；09 §2.5/§3.8/§4.4/§7/§8/§9；10 §0/§2/§3/§4/§5/§8；11 §0/§3/§4/§8/§9；12 §0/§1.5/§3/§4/§6/§8/§9。
- **grep 命令**（在 `docs/05-redesign/2026-12-17-lift-module-design/` 下）：
  - `rg -n 'call_filter|GuestFrameDesc|GuestFrameNode' 0*.md 1*.md`；
  - `rg -n 'type_match|handler_type_ea|handler\.pType' 0*.md 1*.md`；
  - `rg -n 'guest_dispatch_search|search\(view\)' 0*.md 1*.md`；
  - `rg -n 'CrtArgReader|VarArgSpan|HostFnRef|AbiDesc|FaultInfo|ForeignRecord|declare_root|FaultClass::Module|usable_low = StackRegion\.base|usable_low = base' 0*.md 1*.md`；
  - `rg -n 'FaultPolicy|StateThunkDesc|state_thunk' 0*.md 1*.md`；
  - `rg -n 'ModuleFnDesc|register_module_functions|declare_root|最终形状' 0*.md 1*.md`；
  - `rg -n '当前正文仍|需 11 更新|需 12|尚未产出|未产出|待出|§12\.8|3\.6\.7' 0*.md 1*.md`；
  - 定向：`rg -n 'EhThreadState|ThreadExceptionState|同一对象|共享投影' 05...`；`rg -n 'IsProcessorFeaturePresent\(10\)|最终取值|值仍可裁决' 09...`；`rg -n '__XcptFilter' 08... 09... 11...`。
- **未做**：未构建、未跑 CTest、未 mutation、未修改 `01`–`12`/`RESOLUTIONS`/`review-*`/归档/方案/代码，未 commit，未起子代理。本文件是唯一新增产物；起始已有的 `M docs/05-redesign/2026-12-17-lift-verification/fp-persistent.md`、`M docs/05-redesign/README.md` 保持原状（设计目录为未跟踪目录）。
- **边界**：本报告是设计文本/接口最终一致性核对；不是实现验收。P0-1/P0-4/W1–W17/FP 跨端矩阵仍需实验；S0-6A/B、`ModuleScope` 默认、`current_exception` G/H、M2、预算/工具链/LTO 仍由父级/用户裁决。
