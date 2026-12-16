# C1b 设计增补 + 分批实施计划

> 只读设计 / 计划。本文件只写 `.tmp/v13-c1b/plan.md`；未改产品代码、docs、data/requirements、corpus、out；未构建、未跑生成器/测试/游戏、未 commit。
>
> 基线：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，单工作树，分支 `main`，HEAD `172c4fb8`；工作树另有 C2/x87 进行中的未提交改动，非本计划范围）。本仓 v13 目标态 = 正常组件单一 D-ABI（4 个 U 例外组件保留）；C1 = 目标入口模型；C1a 已完成（diagnostic-only，`415773cf`），C1b 尚未实现。
>
> 本计划是**在 2026-12-16 用户裁决下**的 C1b 设计增补，已吸收独立计划复审 `.tmp/v13-c1b/plan-review.md` 的 P0/P1/P2。裁决真源：`data/requirements/01M9XM0V4ZXW7HK7TPBBHYTQXH.md`（done）（不提升、`N_promoted=0`、8,331 分量、不改 closure、不造多入口 D 体、不保留 D 非 root 派发表行、不扩大 U 例外；外部进入 D 非 root entry 预期不出现，若发生 = 命中未知 EA，直接 crash/响亮停并点名 EA）。C1 节点：`data/requirements/01M9XM0M05N4X0D33VFP1RG3KV.md`（doing）；目标态节点 `01M9TJX...` 已按要求写明 4 U 例外 / `@lift_enter` 删除 / `@lookup_entry`、`lift_entry_miss` 保留。

---

> **2026-12-16 后续裁决/进度（父级，优先于下文旧句）**：C2-8（4 direct-call resume）已移出 C2-misc、折进本单 e 规则（外部非 root / 外部 call resume → `@lift_entry_miss` 停站点；不做 data-range 特例，`GenStructure` 不加信号）；C1b-2+3 的 C2 闭合门只算 C2-1..7。cap 已为 **30 MiB = 31,457,280 B**（`39c1b7cf`）；split 默认后改为 **16**（2026-12-16 晚裁决，晚于本计划；下文 split=8 / 22 MiB 是历史）。C2-x87 已落（`09ecdfb8` + 前置 `00083d14`/`fcadda5d`/`c254420d`），ON control 1144/188。**C1b-1 done（`6e666146`）**：Local gate PASS（13 sites / 11 distinct 全 self-root，`local-non-root=0`；6 Dropped）；raw 全分量 7,320/1,011（target-D 7,318/1,009；旧 7,322/1,009 是 `c254420d` 前读数）。C1b-2+3 仍等 C2-1..7 与同批评审。

## 0. 输入、已核事实与历史读数

### 0.1 设计/复审/C1a

- C1 设计：`docs/03-emulator/v13/c1-entry/design.md`（§C1a/C1b、改动面与不变量、单元拆分）。
- 独立复审：`docs/03-emulator/v13/c1-entry/design-review.md`（M1–M7、S1–S5、结论 1–5、五）。
- C1a 报告：`docs/03-emulator/v13/c1-entry/c1a.md`；变更复审：`c1a-change-review.md`（ACCEPT；默认产物不变）。
- 目标态节点：`data/requirements/01M9TJXABC4XETHZWK6X9H229J.md`（已按要求对齐：4 U 例外保留、`@lift_enter` 删除、`@lookup_entry` / `lift_entry_miss` 保留为诊断、不 promotion、8,495；无需再请求重裁）。
- v13 父单：`data/requirements/01M9R2K0TRR800XA2K0HMDYM10.md`；回调 EA 入口面：`data/requirements/01M9TFPYF0ES3MT2QVAFP43GHA.md`。
- T0/C1a 已入库读数（只作输入，不作新断言）：
  - T0 全分量 8,331 分量 / 34,161 entries；D 目标为 6,837 eligible / 1,490 skipped（扣 4 U 例外）。
  - C1a：N0 = 76 distinct 非 root entry（59 static-tail / 1 call-return / 16 jump-table）；promotion 不动点 83 / 8,414 分量 / 8,410 D roots / 168 U entries / 8,578 表行 = **历史测量**。
  - C1a 依赖证据：static call D→D root 19,966 sites / 3,544 distinct；D→U exception 1/1；D→Local call 13/11；call-return local 25,101；call-return→D root 135；call-return→D non-root 1（`0x4346EC`）；call-return→Dropped 6；D dynamic-call 3,018；D dynamic-jmp 166；import-thunk roots 328（98 in shell / 230 not）；jump tables 70（46 all-local / 19 mixed / 5 no-local；65 switches；5 not emitted）；D21 added 6；folded item 578；4 U 例外 168 entries（5+3+17+143）。
  - C1a 根来源：closure-root 1,332；promoted 473（当前分量内的既有 promotion，**不是** C1a 的 83 模拟）；soft-call 2,579；soft-data 2,832；soft-jmptab 663；soft-store 452；soft-jmptab-item 0（全 folded）。

### 0.2 本轮只读核到的代码机制（当前 HEAD 行号，供实施者按符号定位）

- `apps/emulator-lift/src/gen/lift_gen_emit.cpp`：
  - `FnEmit` 构造：`dabi_ = !old_body_ && proto_dabi_eas.count(root)`（约 `:2131`）；`has_old_body_ = dabi_ && dabi_closure_`（约 `:2154-2157`）；`dabiUnsupportedReason` skip（`:2141-2151`）。
  - `protoTailKindOf`（`:2084`）；`tryProtoTailTransfer`（`:5398`）；`emitProtoTailTransferDroot`（`:5426`）；`emitProtoTailTransferUref`（`:5487`）。
  - `emitProtoCall`（`:5594`）；`emitProtoCallShell`（`:5903`）；`emitProtoCallGuest`（`:5993`）。
  - `emitProtoSupport`（`:10331`）内含 `lift_entry_miss` declare（`:10368`）、`@lookup_entry`（`:10370-10385`）、`@lift_enter`（`:10388-10408`）、`emitProtoCallGuestSync` 调用（`:10412`）。
  - `emitProtoCallGuestSync`（`:10456`）；`dabiCommitAndReturn`（`:10789`）；`emitProtoThunk`（`:10882`）；`emitProtoWrapper`（`:10947-11082`）。
  - `genFunctionName`（`:11473`，当前 `lift_cc_`）；`emitBodies`（`:11663`）；old body 发射循环约 `:11830-11870`；`emitModuleSplit`（`:12692`，support/defined 与跨份扫描约 `:12840-13010`）。
  - `emitProtoHandoffImpl`（`:5329`）；`emitTerminator` 间接 jmp / 跳表 default 约 `:6340-6460`；`uCallCallee` 约 `:4644-4663`。
- `apps/emulator-lift/src/gen/lift_gen.cpp`：
  - `writeAotPin`（`:3476`，`LIFT_AOT_PIN_ENTRIES` 当前由调用方传 `dispatch_entries.size()`）；`writeAotTable`（`:3523`，实际遍历 `components[].entries`）。
  - `liftDefineNames`（`:3689`，只收 `define i32 @lift_cc_`）；`verifyAotSplit`（`:3825`）；`verifyAotIrTarget`（`:4038`，前缀 `define i32 @lift_cc_`）；`verifyAotHostHook`（`:4171`）。
  - `reportProtoDabiProbe`（约 `:4283-4449`）；C1a 的 `c1aUExceptionRoots`（`:4502`）当前是独立于产品发射的例外 list；C1a 报告入口约 `:6575-6586`。
- `apps/emulator-lift/src/aot/lift_abi.cpp`：
  - `lift_dyn`（`:816`）；`lift_proto_step`（`:1200`）；`lift_call_guest`（`:1220`）；`lift_proto_in_stub_page`（`:1245`）；`lift_proto_shim_stub`（`:1263`）。
  - `lift_proto_sync_not_dabi`（`:1580`）；`lift_proto_sync_lost`（`:1607`）；`lift_proto_stop`（`:1082`）；`lift_entry_miss`（`:1869`，当前不点名 EA）。
- `apps/emulator-lift/src/aot/aot_run.cpp`：主循环 shim 桩判断约 `:1039-1041`；表 miss 响亮停并点名 EA 约 `:1170-1199`；`lookup`/`fn(cpu,mem,ea)` 调用约 `:1170,1209`。
- `apps/emulator-lift/src/aot/aot_dispatch.cpp`：`LiftFn` 表展开约 `:52-70`；`LiftFn = uint32_t(*)(void*, uint8_t*, uint32_t)`（`src/aot/lift_abi.h:420`）。
- `apps/emulator-lift/src/core/fault_state.cpp:88-90`、`src/core/memory.cpp:503`：诊断文本仍打印 `lift_cc_<EA>`（不是符号）。
- 形状守卫/测试：`tools/test/lift-ud-gate.test.mjs`、`du-call.test.mjs`、`tail-handoff.test.mjs`、`dabi-jmp-handoff.test.mjs`、`root-proto-phi.test.mjs`；`tests/closure_imm32.cpp`、`tests/emit_edges.cpp`、`tests/cmake/lift_aot_split.cmake`；`tools/mutate-check.mjs` 的 `lift-aot-ir-target-attrs`（约 `:3061-3076`）、`lift-closure-imm32`（约 `:3086-3098`）。

---

## 1. 裁决落地语义（可实现的规则）

### 1.1 不改变的事实（避免把 C1b 做成别的票）

1. **不提升**：不新增任何 C1 外部可达非 root entry 的 component root；`N_promoted = 0`。C1a 的 76/83/8,414/8,578 只作历史测量。
2. **保持 8,331 分量**：当前分量里的 **473 个既有 internal promoted roots** 是当下 8,331 的一部分（C1a root-origin 读数）；C1b 不改现有 `root_set = roots ∪ softRoots ∪ promoted` 的既有分区行为，也不把 C1a 模拟的 83 个 seed 进去。不要为了“C1 不提升”去删既有 promoted 机制。
3. **不改** `aot/closure.txt`（1,332 根）。
4. **不造多入口 D 体**、**不保留 D 非 root 派发表行**、**不扩大 U 例外**、**不加回调专用 root/选择清单**。
5. **4 个 U 例外组件**保持当前整组件：`0x41389A`（U-seh，5 entries）、`0x513B90`（U-seh，3）、`0x4BA6B0`（U-hook，17）、`0x4BA890`（U-hook，143）；共 168 entries（164 非 root + 4 root）。不做 mixed-component split。
6. **目标表行**：8,327 个 D 分量 root（8,331 − 4 U 例外）+ 168 个 U 例外 entries = **8,495** 行（C2 覆盖闭合后为最终形状）；行符号对 D root 为 `@lift_d_<root>`，对 U 例外 entries 为 `@u_<root>`（同一 U 组件所有 entry 共用）。
7. **FUNCTIONS 仍为 8,331**：8,327 个 `@lift_d_` + 4 个 `@u_`（每个分量一个 i32 entry 函数；表行数与函数数不同，U 组件一行/entry、多行共用一个 `@u_`）。`ROOTS` 仍是 closure roots 1,332。
8. `LiftFn` 签名、宿主主循环/winmm/feeder 调用约定不变；canonical 9 槽模型不变。

### 1.2 不变量 4 的修订（核心）

**原文（design §4 不变量 4）**：D 体内每条边若是非 root 外部 ⇒ 生成期 fail 或 promote。

**修订后（本裁决落地）**：

> 4. **本地控制流闭合（修订）**：D 体内每条 `call` / `ret` 的 successor / `jmp` / `jcc` / fallthrough 目标按以下顺序处置：
>    a. 目标是本分量本地标签 ⇒ 本地 `br`（或本地返回语义），不产生表行；
>    b. 目标是 D 分量 root ⇒ 直接 call / tail transfer（不查表、不 HANDOFF）；
>    c. 目标是 4 个 U 例外组件的 entry ⇒ 经 `@u_<root>`（`@lift_call_guest` 或 U 尾转）；
>    d. 目标是既有显式边界（host hook / shim 桩 / import thunk / intrinsic root / 其它既有专门路径）⇒ 沿用该既有路径；
>    e. 其余**任何外部目标**（D 非 root entry、dropped、非 entry 块、未知 EA）⇒ **生成期不得 fail**，必须编译为**未知 EA 停站点**：调用 `@lift_entry_miss(host, target, 3)`（诊断 helper，点名 target EA），本帧以 status 1 结束该控制流；不得为它生成派发表行、不得提升 root、不得调用任何 body、不得改成 U 例外。
>    f. 运行期命中 e. ⇒ 响亮停并点名 target EA（直接 crash 语义）。宿主侧仍保留自己的表 miss 兜底（SEH 落点 / sync 续接 / U 动态目标等自然交回宿主的路径）。
>    g. 生成期硬失败只保留给：目标 / owner 缺失导致无法构造 IR、覆盖不达标（C2 覆盖未闭合的非例外分量没有 D body）、生成器自身不一致。**目标形状不得因为存在 e. 而整体不可生成。**
>
> 注：以上 e. 只覆盖**外部目标**。同分量内的静态 `call` 目标为本地非 root 块（`target.call.D.Local` 中可能存在的 `local-non-root`）不在 e. 的范围内；它既不是“外部进入”，也不能用 promotion 解决。C1b-1 的强制诊断必须先把它测出来（§5.5）；若 `local-non-root > 0`，C1b-2+3 停下请父级/用户裁决，⛔ 不能静默把它编译成未知 EA 停站点。

同步修订 design §2 表格、`REQ-01M9XM0M05N4X0D33VFP1RG3KV` 的“D 非 root entry 内化为本地标签”、以及 `design.md` 的风险 1（“外部非 root 目标使目标不闭合”）。按本裁决，它不再由 promote/S4/保留表行解决，而是**验收为预期不可达的 crash 路径**（前提是实际 boot/SAVE/具名 route 不命中；命中则登记发现并停下重审）。

### 1.3 入口分类与目标形状

| 类 | 目标 | 表行 | 目标代码 | 备注 |
|---|---|---|---|---|
| D 分量 root（8,327） | 唯一 D host 入口 | 1 行/root → `@lift_d_<root>` | `@lift_d_` → `@g_<root>`（generic thunk） | 校验 `%ea == root`；不等 ⇒ `@lift_entry_miss` |
| D 非 root entry（本地 call-return / D21 / folded / 本地标签） | D 体内本地标签 | **0 行** | 本地 `bb_<EA>`；调用点用 BAIL|resume 匹配；根 resume 用 in-frame tail transfer | 不再由旧 U 体 / `pd_old` 承接 |
| D 非 root entry（外部静态边：59 static-tail / 1 call-return / 其他外部目标） | 预期不可达 | **0 行** | 未知 EA 停站点 `@lift_entry_miss(host, target, 3)` | 生成期不 fail；运行期命中点名 target |
| U 例外 entries（4 组件 / 168） | U 例外入口 | 168 行 → `@u_<root>` | `@u_<root>` U 体（`switch i32 %ea` over entries） | 含 4 root；`kind=1`；host hook/SEH 保留 |
| 动态 call/jmp 目标（运行期未知） | in-frame ladder | 0 行（按目标查表，不新增行） | D root → `@g_<root>`；U 例外 entry → `@u_<root>`；shim 桩 → `@lift_proto_shim_stub`；miss/非 root → `@lift_entry_miss` | import thunk = 一个 D root，走 kind0；其内部 `jmp [IAT]` 再走桩页 |
| SEH handler/Transfer 落点（host-pumped） | 宿主派发 | 已知的都在 U 例外内；其余由表决定 | D root → 表行；U 例外 entry → 表行；其它 ⇒ 宿主表 miss 点名 EA | 不靠 BAIL 作 SEH 落点 |
| sync 回调（`@lift_call_guest_sync`） | 仅 kind0 D root | 表行 | kind0 → `@g_<root>` | kind1/例外或 non-root ⇒ `lift_proto_sync_not_dabi` 点名 EA |
| sync HANDOFF 续接（`@lift_proto_step`） | 表查 root/例外 | 表行 | miss → `lift_proto_sync_lost` 点名 EA | 不新增表行 |

### 1.4 逐类外部入口的目标行为

#### 1.4.1 C1a N0 = 76

- **59 static-tail**（static cross-component jmp/jcc/jcc-fall/fallthrough 目标为 D 非 root entry）：在每个这样的静态边处发射未知 EA 停站点，目标 EA 为常量；`jcc` 只影响对应臂；`fallthrough` 在块出口发射停站点。不保留旧 U 体路径、不 HANDOFF、不生成表行。生成成功。
- **1 call-return**（`0x4346EC`，owner `0x4344A0`）：在静态 call 的成功臂（或静态 shell/guest call 的成功臂）发现 resume 是非 root 外部目标时，发射未知 EA 停站点，点名 `0x4346EC`。生成成功。
- **16 jump-table**（owner `0x448050`，**nonlocal item**，未被已发 devirt switch 覆盖的 D 非 root item）：不硬编码、不 promote。C1a 已核这 16 个是 nonlocal item（`c1a.md:458-460`）；mixed 表当前已为 local case 发 switch，但 nonlocal item 本来就不在 switch 中，不能被它覆盖。它们的唯一目标态路径是动态 jmp 的 in-frame ladder：运行期目标若为这些 non-root EA，`@lookup_entry` miss ⇒ `@lift_entry_miss` 停并点名 EA。C1b 报告可列出剩余未被覆盖的 nonlocal item（诊断，不是 gate）。
- **6 call-return→Dropped**（C1a 依赖证据，不在 N0 76 内）：同样不得生成期 fail；按外部非 table 目标处理为未知 EA 停站点，点名 EA。
- **其它 C1a extra=0 的类别**（nonentry-block / jmptable-nonentry / unknown-target）：目标形状下若出现，按同一“外部非 table 目标”规则 emit 停站点；不需要新裁决，除非实现时发现某类无法构造 IR（见 §5）。

#### 1.4.2 动态 call/jmp

- D 体动态 `call` / 间接 `jmp` 的 `target` 是运行期 SSA；不得再直接 `HANDOFF` 给宿主（除非是明确的未知 EA 停站点，但本计划统一用 `@lift_entry_miss` 停站点）。发射 in-frame ladder：**stub 页判断 → `@lookup_entry`（kind0/kind1/miss）**；见 §2 M2。
- **返回地址区分（P0 修正）**：动态 `call` 的返回地址是**调用点的静态 `ret`**（与静态 D→D 的 `i32c(ret)`、`emitProtoCallGuest` 的 `i32c(ret)` 同一口径）；只有动态 `jmp` / tail transfer 才使用当前函数的 `%ret_ea`。动态 call 的 `@g_` / `@lift_call_guest` 入参、`next == ret` 判定、`(status & 0x7fffffff) == ret` 的 BAIL 匹配全部用调用点 `ret`。
- **9 槽来源区分（P0 修正）**：kind0 经 `@g_<root>` 只返回 `%GuestRet`（status/detail）；它在 status 0 时把 live-out 写回 canonical，非 0 时 specialized body 已经把 `%full_out` 写回 canonical。⇒ kind0 返回后必须从 canonical `%st` **reload 9 槽**再继续/重装 `%g_out`，不能沿用调用前 SSA。kind1 的 `@lift_call_guest` 返回 `%GuestOut`，其字段 2..10 自带 9 槽（`lift_abi.cpp:1220-1238`），直接用 `%GuestOut`；两源不能混用。
- 目标为 import thunk：它本身就是 D 分量 root，因此 `@lookup_entry` 命中 kind0；其 D body 中的 `jmp [IAT]` 继续走本 ladder 的 shim 桩分支。非 shell 的 import-thunk 静态调用仍是 C2/S5 覆盖问题，不是 C1b 的入口策略。
- 目标为 shim 桩 EA：`@lift_proto_in_stub_page` 命中后直接 `@lift_proto_shim_stub`（既有唯一实现）；不要因为先做 lookup 而 miss。
- 目标为 D 非 root / 未知：`@lookup_entry` miss ⇒ `@lift_entry_miss(host, target, 2)`，响亮停并点名 EA。
- **SEH 哨兵（P1 修正）**：`core/seh.h:73` 的 `kSehDispatchEa = 0x7FFEF010` 是**正数**，不是负数。`lift_call_guest` / 动态 stub 的结果编码必须显式把 `next == kSehDispatchEa` 归为 `HANDOFF`（detail = 该正哨兵），不能进入“正数 next ⇒ BAIL”分支；宿主主循环的 `cpu_.eip == kSehDispatchEa` 泵路径（`aot_run.cpp:275`）保持可达。不得用“next 为负包含 SEH”的假设。
- 动态 `jmp` 不用 `musttail`：与现有 `emitProtoTailTransferDroot` 相同形态（`call` thunk + 重装 `%g_out` + `ret`）；本仓静态 tail transfer 本来就不是 musttail。补偿：不改变既有 C 栈/guest 栈模型。

#### 1.4.3 SEH

- 当前 v13 是 **host-pumped SEH**（`aot_run.cpp` / `core/seh.cpp`），不是 in-frame `@seh_pump` + BAIL 逐帧匹配。C1b **不**新增 in-frame SEH pump；SEH 落点仍由主循环按 EA 派发。
- 已知 SEH 入口 `0x41389A`/`0x513B90`/`0x4BB51C` 都在 4 个 U 例外组件中（C1a §5.6）；目标表保留这些行 → `@u_<root>`。`0x4BB51C` 在 `0x4BA890` 的 143 entries 内，不因缩表消失。
- 运行期从异常链得到的 handler/Transfer EA 若为 D root：表行 → `@lift_d_`；若为 U 例外 entry：表行 → `@u_`；若为 D 非 root / 未知：宿主主循环表 miss ⇒ 响亮停并点名 EA（`aot_run.cpp` 现有路径）。不把 BAIL 匹配当作 SEH 落点的替代，也不为未知 SEH 落点新建表行。
- 若 boot-240 / SAVE10 / 具名 route 实测命中非 root SEH 落点：按用户裁决登记发现并停下重审，⛔ 不静默 promote。

#### 1.4.4 sync 回调 / 同步续接

- `@lift_call_guest_sync` 的入口判据仍是 `@lookup_entry(%callee).kind == 0`（D root）；kind1（U 例外）或 miss ⇒ `lift_proto_sync_not_dabi` 点名 `%callee` 并响亮停。已知 51 个回调 EA 全是分量 root（C1a §5.5），33 eligible / 16 S5 skipped；C2 闭合后它们自然成为 D entry，C1b 不加专用 root。
- `@lift_proto_step` 继续用 host 派发表查续接目标；目标形状下表只含 D roots + U 例外 entries，miss 返回 `kProtoNotDispatched` ⇒ `lift_proto_sync_lost(cause=1)` 点名 EA。不得为续接目标保留非 root 行。
- `@lift_call_guest_sync` 对 D callback 的 `%GuestRet` 的 BAIL / 非零 status 处理保持现有闭集合（C++ `callGuestSync` 已识别 `Bail` / `Handoff` / `Stop` / `Seh`）；C1b 只改生成物 lookup 的 kind 面和符号名，不改这个闭集合。

#### 1.4.5 host 侧 / 未知 EA 路径（统一口径）

本计划选**两个**既有诊断出口，不新建 trap 种类：

1. **D 体检测到未知/外部非 root 目标**：调用 `@lift_entry_miss(host, target, kind)`（现有 helper；C1b 必须把 `stop_why` 改成**点名 target EA**，并区分 kind 文本），本帧返回 status 1；host D entry 把它映射为 kLiftHalt。用于：静态外部非 root 目标、动态 lookup miss、`@lift_d_` 的 `%ea != root` guard 等。
2. **控制自然回到宿主派发环**（SEH 落点、`@lift_proto_step` 续接、U 例外 `@lift_dyn` 动态目标 miss、import/非 root 等）：主循环的既有表 miss（`aot_run.cpp` 约 `:1170-1199`）或 `lift_proto_sync_lost` / `lift_proto_sync_not_dabi` 负责响亮停并点名 EA。

**不新建** `llvm.trap()` 作为未知 EA 的出口（trap 不能点名 EA；只保留给生成器内部不可达/原 `%ea != root` 之外的内部守卫）。**不使用 host miss 代替 in-frame 已知 miss**（HANDOFF 会丢掉当前 D 帧的 C 栈 / 本地 resume 链，并把已知目标降级成宿主的二次 miss）；**不使用 `@lift_entry_miss` 代替宿主表 miss**（SEH/sync 自然回宿主的路径保持既有诊断）。

### 1.5 生成期不 fail 的边界

- 外部静态目标 / 外部 call resume 为 **非 root / 非 U 例外 / 非显式边界**：按 §1.2 e. 发停站点，**不 fail**。
- 生成期仍可 fail 的情形：
  - 目标 / owner 缺失、EA 为 0 且无法构造合法 IR；
  - **C2 覆盖**：非 4 U 例外的分量不能被 D 化（1,490 skipped）；目标形状下它没有 U/old body 可退，必须报告 coverage 失败（点名 root/reason），不是“策略 fail”；
  - 生成器内部不一致（重复分量、表行冲突、`@g_` 重复等）。
- `proto_dabi_probe` / `c1a_audit` 的 skip 直方图是诊断；C2 闭合前不能把目标形状的“不可生成”误报成 C1b 缺陷。C1b 的纯夹具只覆盖可 D 化的合成分量。

### 1.6 与 4 U 例外 / 诊断保留的关系

- 只读 `@lookup_entry` 的 kind：kind0 D root（fn = `@g_<root>` generic thunk，返回 `%GuestRet`） / kind1 U 例外 entry（fn = `@u_<root>`，返回 i32） / kind -1 miss。**kind0 与 kind1 的 fn 返回类型不同**：任何读者必须按 kind 分开调用，不能只换函数名；`@lift_call_guest_sync` 只接受 kind0；`@lift_call_guest` 接受 U 例外 kind1 的 `@u_` 作为 `LiftFn`（i32）。
- `@lift_enter` 在 C1b 目标形状中删除（wrapper 内冗余查询；没有其它生成物消费者）。`@lookup_entry` 保留；`lift_entry_miss` 保留并升级为点名 EA。`lift_proto_sync_not_dabi` / `lift_proto_sync_lost` / host miss 保留。目标态/C1 节点已由父级按此对齐（见 §5.4），C1b 不再请求重裁。

---

## 2. 复审 must-fix 的落法（M1–M7 + 必须进实现的 S）

### M1 · Host D 入口的 BAIL 返回映射

**改哪里**：`src/gen/lift_gen_emit.cpp` 的 `emitProtoWrapper`（`:10947-11082`）→ 新 `emitProtoHostEntry`；`genFunctionName` / 新 host 名 helper（`:11473`）；`emitProtoSupport` 的 `%LiftEntry` / `@lookup_entry` 保留但不再有 wrapper 的 `@lift_enter`；`lift_abi.cpp:1869` 的 `lift_entry_miss`。

**机制**：
- 新 `@lift_d_<root>(ptr %cpu, ptr %mem, i32 %ea) -> i32`：
  1. 先 `%host = @lift_proto_host(%cpu)`；
  2. 若 `%ea != root` ⇒ `call @lift_entry_miss(%host, %ea, 3)`（或先置停再返回）；返回 `-2`。**不再使用 `llvm.trap()`**（无法点名 EA）；正常表行不会触发。
  3. 9 槽 cpu → HostCtx canonical（与现 wrapper `:10972-10981` 同）；
  4. `%ret_ea = load i32, [%mem + %cpu.esp]`（同现 wrapper `:10982-10991`）；
  5. `%r = call %GuestRet @g_<root>(%host, %mem, %ret_ea)`（直接调 generic thunk，不经 `@lookup_entry` / `@lift_enter`）；
  6. status 映射**沿用现 wrapper root 分支**：status 0 → 写回 9 槽 + canonical.eip，返回 canonical.eip；status == 0x40000000 → 写回 9 槽 + eip，返回 **detail**；status < 0（BAIL）→ 写回 9 槽 + eip，返回 **`status & 0x7fffffff`**；其它/停机 → 写回，返回 `-2`。
- **不得**写成 `return detail & 0x7fffffff`（design :117 的笔误；BAIL detail 恒 0）。
- **守卫**：新增合成夹具（见 §4 `lift-entry-model`）断言 host entry BAIL 分支是 `and i32 %st, 2147483647` 并返回该值，HANDOFF 分支才返回 detail；且 0 / HANDOFF / BAIL / halt 四支都有断言。改回 detail ⇒ 红；实现正确 ⇒ 绿。

### M2 · 动态 call/jmp 的 in-frame ladder 与状态契约

**改哪里**：`lift_gen_emit.cpp` 的 `emitProtoCall` 动态 call 分支（`:5831-5866`）、`emitTerminator` 间接 jmp / 跳表 default（约 `:6354-6382`）、`emitProtoHandoffImpl`（新增未知 EA stop 发射 helper）、`emitProtoSupport` 的 declare（`@lift_proto_in_stub_page` / `@lift_proto_shim_stub` / `@lift_entry_miss` 已有）、`lift_abi.cpp` 的 `lift_call_guest`（`:1220`）。

**机制**：
- 新增一个 D 体侧的动态目标发射 helper（例如 `emitProtoDynamicTargetCall/Jmp`）：
  1. **先读 target**（`call [esp+x]` 必须在 `pushValue(ret)` 之前读；jmp 在状态提交前读）。
  2. call：`pushValue(ret)`（guest ESP）→ `syncBeforeHostCall()`（9 槽物化）；jmp：仅 `syncBeforeHostCall()`。
  3. 阶梯（顺序固定）。**动态 call 用调用点静态 `ret` 作 `%resume`，动态 jmp 用当前 `%ret_ea`**：
     - `%in = call i32 @lift_proto_in_stub_page(%host, %target)`；为真 ⇒ `%next = call i32 @lift_proto_shim_stub(%host, %mem, %target)`；把 `%next` 编码成返回状态（见下，`%resume` 按 call/jmp 区分）。
     - 否则 `%e = call %LiftEntry @lookup_entry(%target)`；kind0 ⇒ `%fn = @g_<root>`，`%r = call %GuestRet %fn(%host,%mem,i32 %resume)`（call 传 `i32c(ret)`，jmp 传 `%ret_ea`）；kind1 ⇒ `%fn = @u_<root>`，`%r = call %GuestOut @lift_call_guest(%host,%mem,%fn,%target,i32 %resume)`；miss ⇒ `call @lift_entry_miss(%host, %target, 2)` + status 1 返回。
  4. **结果/9 槽来源**：
     - call 的结果分类统一：status 0 → `ret`（调用点 `ret`）的本地/根/U 例外续接（与静态 call 同一套续接 helper）；status < 0 且 `(status & 0x7fffffff) == ret` → 同一续接（BAIL 匹配）；status < 0 其它 → 上抛；status == HANDOFF → 上抛；其它 → 上抛/停。
     - **kind0 经 `@g_`**：`%GuestRet` 没有 9 槽；status 0 时 thunk 把 live-out 写回 canonical，非 0 时 specialized body 已把 `%full_out` 写回 canonical ⇒ **从 canonical `%st` reload 9 槽**，再续接 / 为重装 `%g_out` 提供槽（不能复用调用前 SSA）。
     - **kind1 经 `@lift_call_guest`**：`%GuestOut` 字段 2..10 自带 9 槽，直接取用；不要再从 canonical 重复 load。
     - jmp（无 resume）：用当前 `%ret_ea`，结果 status/detail/9 槽重装成当前 `%g_out` 后 `ret`（与 `emitProtoTailTransferDroot` 同形状，**不用 musttail**）；kind0 同样先 reload canonical，kind1 用 `%GuestOut`。
  5. **对 stub / `lift_call_guest` 返回的 `%next` 统一编码**：`next == %resume` ⇒ 0；`next == kSehDispatchEa (0x7FFEF010，正数)` ⇒ `HANDOFF` + detail next（显式特殊分支，保证宿主的 SEH 泵路径可达）；`next` 为负 ⇒ `HANDOFF` + detail next；其它非负且 != %resume ⇒ `BAIL | next`。这样 D 调用点的 BAIL 匹配能接住，且 halt / SEH 不被吞。不得把 `kSehDispatchEa` 当负数。
- **import thunk**：是 D root（`@g_` / `@lift_d_`），走 kind0；不单独发新行。其内部 `jmp [IAT]` 再走本阶梯的 stub 分支。
- **shim 桩**：必须在 lookup 前判；`@lift_proto_shim_stub` 是唯一实现，不要复制 shim 语义。
- **不变量**：动态普通路径不再发 `emitProtoHandoff(..., HandoffKind::Dyn)`；只有真正的宿主边界（SEH pending / sync 续接 / 外部未知 EA 停）才交回宿主。`@g_<root>` 返回 `%GuestRet`、`@g_<root>_s` 返回 `%g_<root>_out`；不写 musttail，不把类型不同的调用写成 tail call。
- **`lift_call_guest` 状态契约**（M4 的一部分）：`next == ret_ea` ⇒ `{0, ret_ea}`；`next == kSehDispatchEa`（正数）⇒ `{kProtoHandoff, next}`（显式特殊分支，保留 SEH 泵）；`next` 为负 ⇒ `{kProtoHandoff, next}`（保持现有 halt / SEH 语义）；其它正数且 != ret_ea ⇒ `{0x80000000 | next, next}`（BAIL|next）。调用点（`emitProtoCallGuest` / `emitProtoTailTransferUref`）必须按 status 重新打包 detail：BAIL 时 detail=0（target 在 status 低位），HANDOFF 时 detail=next，不能把所有非 0 都写 detail=nx。
- **守卫**：`dabi-jmp-handoff.test.mjs` 改写为“动态 jmp 走 stub 页判断 + lookup ladder；D root/U 例外/桩/miss 四类；普通路径无 Dyn HANDOFF”；`du-call`/`tail-handoff` 更新 U 例外和 BAIL 打包；新增合成夹具断言动态 ladder 的 IR 顺序（读 target → push → sync → stub check → lookup → call/miss），并断言：call 分支传 `i32c(ret)` 而非 `%ret_ea`；kind0 后从 canonical reload 9 槽、kind1 取 `%GuestOut`；`kSehDispatchEa` 走 HANDOFF 而非 BAIL。改动前：旧 IR 是 HANDOFF / 旧 helper 把 next 折叠成 HANDOFF；改动后：新断言绿。

### M3 · 不提升政策、N0 的处置、C1a 读数的边界

**改哪里**：C1 例外 policy（新 header，见 §3 C1b-1）；`lift_gen.cpp` 的 `partitionComponents` / `proto_dabi_eas` 输入 / `reportProtoDabiProbe`；`lift_gen_emit.cpp` 的 D 目标判定（`dabi_` 不再由 CLI selection 决定）。

**机制**：
- 不新增任何 root seed；不把 C1a 的 76 个 N 或 83 个 fixed point 写进 `root_set`；不改 `aot/closure.txt`；不改 8,331（473 既有 promoted 保留）。
- **目标 D 集必须由 generator 从 `components + policy` 计算**（P1 补齐）：在 `GenIrTarget` 增加显式目标模式字段（如 `proto_dabi_target_mode`）；`emitModule` / `emitBodies` 在目标模式下把 `eff_proto.proto_dabi_eas = targetDSet(components, policy)`（全部非 U 例外 component roots）并强制 `proto_dabi_closure = true`；`dabi_`、`emitProtoSupport` 的类型/lookup、`emitBodies` 的 eff set、`emitModuleSplit` 的 header/分桶全部继续消费这同一个 `proto_dabi_eas`。这样不需要在每个 emitter 点重算，也不会让 support/lookup 落回 CLI selection。`lift_gen.cpp` 在正常产品生成路径置目标模式 true（probe/audit 路径 false，沿用 selection 作对照）。`lift-entry-model` 合成夹具通过同一 `GenIrTarget` 字段显式进入目标模式；不要靠“旧代码不编译新 API”当红。
- **`--proto-dabi*` 关系**：`--proto-dabi` / `--proto-dabi-file` 在目标模式下是 **probe/audit-only**，不得改变产品发射的 D 集；`--proto-dabi-skip-unsupported` 也不得把非例外分量降级成 U 体（目标下缺 D body = coverage 失败）。CMake 的 `LIFT_AOT_PROTO_DABI(_FILE)` 不能继续作为产品目标形状的激活开关。C1b-2+3 可以继续接受这些 flag（保持 T0/C1a/probe/sanity 对照），但产品生成忽略它们；C3 删除。任何测试若依赖 selection 才得到所需形状（如 `lift-proto-*` 生成命令），必须在 C1b-2+3 改为目标模式或 probes/audit，不能默认为旧 selection 形状。
- `reportProtoDabiProbe` / `c1a_audit` 的诊断分开：U 例外不是 coverage failure；N0 / 83 只作历史读数；不拿 N 做 gate。
- 对 §1.2 e. 的静态外部目标，生成期**不 fail**；改为停站点。新增合成夹具：两个合成分量，源 D 有 `jmp`/`jcc`/`fallthrough` 到目标分量非 root entry，或 source call resume 为该非 root entry。断言：`emitModule` 成功、IR 含 `@lift_entry_miss` 且目标 EA 常量、没有 `@lift_cc_`/`@lift_old_` 调用、没有 `@lift_proto_handoff` 到该目标、表行集合不含该 EA。改动前（旧代码）生成失败或走 `@lift_cc_`；改动后绿。
- **`s7_contagion` 的 ON/OFF witness**（P1 补齐）：它的 ON/OFF 开关是 `--no-contagion-relax`，不是 `--proto-dabi`；但目标模式默认后，`.ll` 不再有 `define i32 @lift_cc_` / `call i32 @lift_cc_`，而是 D specialized body `@g_<hx>_s` / host entry `@lift_d_`（U 例外为 `@u_`）。因此 C1b-4 必须重写 `tests/s7_contagion.cpp` 的 `parseFunctions` 与 `countHostCallsAcrossRelax`：从 `@g_<hex>_s`（或 `@lift_d_` host entry）集合读取 ON/OFF 两档的 D 调用边，保留“ON 档 structured caller 调用到 OFF 档降级 root”的集合判据；`ret i32 <EA>` 那一项若在 D 形状下不存在，必须明确改写/降级为诊断并记录，不能只把符号换成 `@lift_d_` 或假装仍绿。`s7-contagion` 的 mutation `from`（`lift_struct.cpp`）不变，但其 guard 的 ON/OFF witness 必须继续能抓住 `contagion_relax` 翻转（合成那一半不依赖 D；真闭包 witness 需按上述重写）。
- 58/1/16 的逐 EA 清单不进产品代码、不做硬编码；仅可保留为诊断报告（非 gate）。

### M4 · SEH / BAIL / U 例外桥的状态契约

**改哪里**：`lift_gen_emit.cpp` 的 call 点分类（`emitProtoCall` D→D 分支、`emitProtoCallShell` 成功臂、`emitProtoCallGuest`、动态 ladder）、`emitProtoTailTransferUref`、`uCallCallee`、`emitProtoSupport` 的 `@lookup_entry`；`lift_abi.cpp` 的 `lift_call_guest`、`lift_entry_miss`、`lift_proto_sync_not_dabi`、`lift_proto_sync_lost`（文案/语义保持）；`aot_run.cpp` 的 SEH/host miss 路径不改。

**机制**：
- **SEH 落点**：不实现 in-frame `@seh_pump`；不假定“BAIL 匹配覆盖 SEH 落点”。已知 SEH 入口在 U 例外内（表行 `@u_`）；未知落点由宿主表 miss 点名。`0x4BB51C` 保留在 `0x4BA890` entries。
- **SEH 哨兵（P1）**：`kSehDispatchEa = 0x7FFEF010` 是正数（`core/seh.h:73`）。`lift_call_guest` / 动态 stub 的结果编码必须显式识别它并走 `HANDOFF`（detail = 该哨兵），不能落进“正数 next ⇒ BAIL”分支；宿主 `aot_run.cpp:275` 的 `cpu_.eip == kSehDispatchEa` 泵路径必须仍可到达。新增断言：`lift_call_guest` 返回该哨兵时 status == HANDOFF、detail == kSehDispatchEa；不得把“SEH 哨兵是负数”写成事实。
- **D call 点 BAIL 匹配**：D→D / D→U / 动态 D / 动态 U 的返回后，若 `status < 0 && (status & 0x7fffffff) == 本站 ret` ⇒ 按本地返回（若 ret 是本地块则 `br bb_ret`；若 ret 是 root 则 in-frame tail transfer；若 ret 是 U 例外 entry 则 U 尾转；若 ret 是外部非 root/dropped ⇒ 未知 EA 停站点，点名 ret）；否则原样上抛。shell 返回没有 BAIL（shim 四档只有 0/1/3）；不要给 shell 造 BAIL。动态 call 的 `ret` 是调用点静态 `ret`，不是 `%ret_ea`（M2）。
- **D→U helper**：`lift_call_guest` 按 M2 的编码保留正数 next 为 BAIL|next（`kSehDispatchEa` 例外为 HANDOFF）；调用点按 BAIL/HANDOFF 分开写 detail；`emitProtoCallGuest` 的 non-local resume 不再一律 `emitProtoHandoff(ret, ResumeDu)`，而是先判 root/U 例外/非 table 目标；非 table 目标 ⇒ 停站点。`emitProtoTailTransferUref` 只对 U 例外 entry 合法；D 非 root 目标改为停站点。
- **U→D**：`uCallCallee` 对 D root 返回 `@lift_d_<target>`（不再 `@lift_old_`）；对 U 例外 owner 返回 `@u_<owner>`；`@lift_dyn` 对 U 例外动态调用仍走表（D root → `@lift_d_`，U 例外 entry → `@u_`）；非 root target 时 `lift_dyn` 原样返回 target，宿主表 miss 点名（既有语义）。U 体 `ret` 的 BAIL 语义不新造：U 体只返回 i32 next；U→D 的 BAIL 若逃到宿主，由 host 表 miss/sync_lost 点名。**边界**：`@g_` / `@g_*_s` 只覆盖 D roots；`@u_` 只覆盖 4 个 U 例外的 root；`writeAotTable` / `@lookup_entry` 不要把 U 行的 fn 误用 `@lift_d_` / `@g_`。
- **旧 producer 边界**：`GuestCallStack` / `kContinuationEa` 的旧回调 producer 本批**不动**；它们依赖表 root 行。已知 51 个回调 EA 全是分量 root（16 个 S5 skip 由 C2 覆盖后成为 D root）；不得为它们加表行/专用 root/选择清单。`aot_host.cpp` 的 WndProc 表查询仍是诊断（`aot_host.cpp:612,726`），不是新 host 调用约定。
- **sync 续接**：`@lift_proto_step` 表只含 root/例外；miss 返回 `kProtoNotDispatched` ⇒ `lift_proto_sync_lost`（已经点名 EA）。`@lift_call_guest_sync` 对 kind1/non-root 仍 `lift_proto_sync_not_dabi` 点名。不得为 sync 续接增加表行。
- **`lift_entry_miss` 点名**：`lift_abi.cpp:1869` 改成构造含 `target`（`0x%08X`）与 kind 文本的 `stop_why`；不要再写“原型只有一个 entry”。设 `stop_kind = Trap`；返回 `{1, target}`。D 体停站点调用它并返回 status 1；host D entry 的 `%ea != root` guard 调用它并返回 -2。
- **守卫与落点（P1 补齐）**：IR 形状夹具（`emitModule` 公共 API）与 runtime ABI 夹具（链接 `amayui-runtime`，可用 fake `LiftFn` / 最小 HostCtx）分开落点，不把 `lift-entry-model` 说成一个同时测 IR 与 ABI 的测试。必须补：
  - `D→U→D` 多层 BAIL：合成 U 例外分量调 D root，D root 再调 U 例外并把 `BAIL|祖先 resume` 逐层上抛；断言最内层匹配到原祖先 call 站点（或按目标形状停），9 槽与 status 正确。
  - `U→D @lift_d_`：合成 U 例外分量经 `uCallCallee` 调 `@lift_d_<D-root>`；断言调用形状/9 槽/返回状态；旧 `lift-ud-gate` 的源码断言不是这条的替代。
  - `GuestCallStack` / `kContinuationEa`：本批不改，但用现有回调 root 表行确认不被缩表破坏。
  - `lift_call_guest` 用 fake `LiftFn` 返回 `ret+8` ⇒ `status = 0x80000000 | (ret+8)`（BAIL|next）、返回 `ret` ⇒ status 0、返回 `kSehDispatchEa` ⇒ HANDOFF、返回 `-2` ⇒ HANDOFF；`lift_entry_miss` 的 `stop_why` 含目标 EA；`@lift_call_guest_sync` 对 kind1 callee 走 `sync_not_dabi` 且文案含 EA。
  - 红→绿：旧 `lift_call_guest` 把所有 `next != ret` 折成 HANDOFF（正数 next 用例红）；旧 `lift_entry_miss` 不点名（文案用例红）；`lift-ud-gate` 旧断言要求 `@lift_old_`（新语义红）。改动后绿。不要把“旧代码不编译新 API”当红证明。

### M5 · 混合跳表 / 未 devirt 的本地 case（按复审修正现状）

**现状（已核）**：`jmptab_devirt` 只存本 owner 的 local case（`lift_gen.cpp:2787-2836`；`local` 仅 `componentOfBlock == owner`）；D 体对任何非空 case 集都发 switch（`lift_gen_emit.cpp:6365-6382`）。C1a：70 张表（46 all-local / 19 mixed / 5 no-local），**65 switches emitted / 5 not emitted**；mixed 表只为 local case 发 switch（`c1a.md:458-460`）。当前要改的是 D 体 **default 块的 `emitProtoHandoff(..., Dyn)`**（约 `:6377-6381`），不是“给 mixed 表补 switch”。

**改哪里**：`lift_gen_emit.cpp` 的 `emitTerminator` 间接 jmp 分支（约 `:6340-6460`）把 default 从 HANDOFF 改为 §M2 的动态 ladder；`protoDevirtCases` / `buildSsaGraph` 的 local case 机制保留。`lift_gen.cpp` 的 `jmptab.devirt` 结构不改。

**机制**：
- 已发的 local-case switch 保留；default 块走动态 ladder（stub 页 → lookup → D/U/miss）。
- **16 个 `0x448050` 的 N jump-table EA 是 nonlocal item**（C1a 的 75 个 nonlocal items 中 58 个 D root + 16 个 D 非 root），它们不在 local switch 中，**不能被 switch 覆盖**；目标态只有动态 ladder miss ⇒ `@lift_entry_miss` 停并点名，仍是外部停站点。不得把这 16 个写成“若被本地 case 覆盖就变本地标签”。
- no-local 表仍无 switch，全部走 default ladder；mixed 表的 nonlocal item 由 default ladder 按 root/U/miss 处置。
- 报告可列出未被 local switch 覆盖的 nonlocal item（诊断，不作 gate）；不要断言 70/19/16 等历史数字。

**守卫（红→绿修正）**：合成夹具含 mixed 表（一个 local item + 一个 D root item）：**改动前** mixed 表已经有 local case switch，但 default 是 `emitProtoHandoff(..., Dyn)`；**改动后** default 是 stub 页判断 + lookup + D/U/miss，且无 `emitProtoHandoff(..., Dyn)`。断言 local case 仍在 switch 中、不产生表行；不要把“改动前 mixed 无 switch”当红面。16 个 nonlocal 的行为用动态 ladder 的 miss 路径断言（合成 nonlocal 非 root item 的 default 走 `@lift_entry_miss`）。

### M6 · 4 个 U 例外（4 组件 / 168 entry）与 kind

**改哪里**：新 policy header（§3 C1b-1）；`lift_gen_emit.cpp` 的 `emitBodies`（非 D 分量的 U 体只对 4 例外发；D 分量不发 U 体/old body）、`emitProtoSupport`（`@lookup_entry` 覆盖所有 D root + 例外 entries）、`genFunctionName`/name helper、`uCallCallee`、`emitProtoCallGuest`、`emitProtoTailTransferUref`；`lift_gen.cpp` 的 `writeAotTable` / `writeAotPin` / `reportProtoDabiProbe`；`verifyAotHostHook` 保持。

**机制**：
- 编译期 policy（唯一来源，非 CLI/运行时选择）：4 个 root + kind（U-seh / U-hook）。C2 覆盖统计和 probe 必须把 4 组件排除出“应 D 化”，不记 skip failure。
- U 体：`define i32 @u_<root>(ptr %cpu, ptr %mem, i32 %ea)` + `switch i32 %ea` over `comp.entries`；`0x4BA718` / `0x4BAA33` 的 host hook 注入仍在 U 体块入口（`emitProtoHostHook`）。不做 mixed-component split；164 个非 root entry 继续有表行。
- **单源边界（M6 强调）**：`@g_` / `@g_*_s` 只覆盖 D roots；`@u_` 只覆盖 4 个 U 例外的 root；U 表行的 fn 必须是 `@u_<root>`，不能误用 `@lift_d_` / `@g_`；D 表行的 fn 必须是 `@lift_d_<root>`，不能误用 `@g_`（`@g_` 只在 `@lookup_entry` kind0 / 内部调用面）。
- 表行：U 例外组件每个 entry 一行，fn = `@u_<root>`（同一 root 多行）；D 分量只 root 一行，fn = `@lift_d_<root>`。`@lookup_entry`：D root → kind0 / `@g_<root>`；U 例外 entries → kind1 / `@u_<root>`；miss → -1。为压缩 support 文本，U 例外可以按 owner 分组到一个标签（case 值仍逐个列出），但语义是每个 entry 都 kind1。
- `@lift_call_guest_sync` 只接受 kind0；U 例外 callee 仍 `sync_not_dabi`。`@lift_proto_step` 用表，不查 kind。
- **守卫**：合成夹具：一个普通分量（root + 1 非 root entry）和一个 U 例外分量（root + 2 entries）。断言：普通分量无 `@u_`/无 U 体、表行只有 root；例外分量有 `@u_<root>`、表行 3 行、`@lookup_entry` 对其 entries 返回 kind1；`@lift_call_guest_sync` 只把 kind0 当可调用；`@lift_enter` 不存在。改动前：表遍历所有 entries、旧 `lift_cc_`/`lift_old_` 形状 ⇒ 红；改动后绿。

### M7 · 表 writer / 符号 / split / verify / 诊断面

**改哪里**：`lift_gen.cpp` 的 `writeAotTable`（`:3523`）、`writeAotPin`（`:3476`）、`liftDefineNames`（`:3689`）、`verifyAotSplit`（`:3825`）、`verifyAotIrTarget`（`:4038`）；`lift_gen_emit.cpp` 的 `emitProtoSupport`、`emitModuleSplit`（`:12692` 起）、`genFunctionName`（`:11473`）、`fmt` 名称；`src/aot/aot_dispatch.*` / `aot_run.cpp` / `aot_winmm.cpp` / `aot_feeder.cpp`（只注释/readout 文案）；`tests/*` / `tools/test/*` / `tools/mutate-check.mjs`。

**机制**：
1. **表行集合的唯一来源**：新增/抽出一个纯函数（建议 `src/gen/lift_entry_table.h` 或 `lift_gen_emit` 可测的 `buildAotEntryRows(components, policy)`），返回 `vector<{ea, fn, is_u_exception}>`：
   - 非 U 例外 component：只加入 `{root, @lift_d_<root>}`；
   - U 例外 component：加入每个 `entry` → `{entry, @u_<root>}`；
   - D 非 root entries 不入行。
   `writeAotTable` 只遍历这个 row builder（不再遍历 `comp.entries`）；`writeAotPin` 的 `LIFT_AOT_PIN_ENTRIES` = `rows.size()`（**调用点 `lift_gen.cpp:6755` 现在传 `dispatch_entries.size()`，必须同步改**）；`LIFT_AOT_PIN_FUNCTIONS` = 唯一 `fn` 数（或 `components.size()`，同一事实，建议由 rows 求唯一集）；`LIFT_AOT_PIN_ROOTS` 仍 closure roots `roots.size()`。`@lookup_entry` 也按同一 row 集合生成，保证表 / lookup / pin 不漂。
   - 行冲突检测保留（同 EA 多 owner 拒绝）；同 fn 多行（U 例外）是合法的。
2. **符号名**：`genFunctionName` 改为策略感知（D root → `lift_d_<root>`，U 例外 → `u_<root>`），或拆 `genHostDEntryName` / `genUEntryName` + `entryNameFor`；所有旧 `lift_cc_`/`lift_old_` 发射点移除。D 体 host entry 用 `genHostDEntryName`；U 体用 `genUEntryName`；U→D 用 `@lift_d_`；D→U 用 `@u_`；`@lookup_entry` kind0 用 `@g_`（注意不是 `@lift_d_`），kind1 用 `@u_`。
3. **split 扫描**：`emitModuleSplit` 删除 `@lift_cc_` / `@lift_old_` / `@lift_enter` 扫描与 `defined.insert`；新增 `@lift_d_<hex>`、`@u_<hex>` 的扫描/declare（`declare i32 @... (ptr, ptr, i32)`）；`@g_<hex>_s` / `@g_<hex>` / `@shim_p0_` 保留；support `defined` 去掉 `lift_enter`，保留 `lookup_entry` / `lift_call_guest_sync` / `lift_call_guest_sync_present` / shim 壳。`%LiftEntry` 保留。
4. **verify-split**：`liftDefineNames` 改为收 `define i32 @lift_d_<hex>` 与 `define i32 @u_<hex>`；表解析接受 `lift_d_`/`u_`；dedup 函数名后与 define 集合比对；`Σ functions` 仍对 `LIFT_AOT_PIN_FUNCTIONS`。`tests/cmake/lift_aot_split.cmake` 的手工解析同步到同一口径（即使不接 CTest）。**复核判据 5**（`bb_exit_` / `bb_tail_` 的 EA 必须 ∈ 派发表 ∪ shim 桩页 ∪ 宿主钩子 EA；`lift_gen.cpp:3765-3817,3864-3891`）：可派发集合从 34,161 缩到 root/例外/桩/钩子后，U 体的 `ret i32` 静态出口必须仍落在 root/例外/桩/钩子；C1a 显示 U 静态 call-return 全 Local、U jmp 到 D root，但 C1b-4 必须实跑 `--verify-split` 复核，不能只换前缀。
5. **verify-ir-target**：`define_prefix` 从 `define i32 @lift_cc_` 改成 `define i32 @lift_d_` 与 `define i32 @u_` 两个前缀（每行 ` #0 {` 仍要求）；其它规则不变。**mutation** `lift-aot-ir-target-attrs` 的 `from/to` 改到新 host entry 的 `define` 行；`lift-closure-imm32` 的 `from`（`closure_scan.h`）不变，但 guard 的符号断言改新符号；**既有 `lift-emit-edges` mutation 必须保持/更新**（`mutate-check.mjs:4148-4160` 的 `from` 是 `FnEmit::labelFor` 的 `localBlockEdge` 分支，guard = `ctest:lift-emit-edges`）：改写 `tests/emit_edges.cpp` 成目标 D 形状时，必须保留“同分量本地 jcc 边 ⇒ `br bb_<EA>`”的断言（或同步更新 mutation 的 guard/test），不能把这条既有守卫悄悄变绿。`lift-s7-contagion` 的 mutation（`lift_struct.cpp`）`from` 不变，但其 guard `tests/s7_contagion.cpp` 的 ON/OFF witness 改写后需复核（§M3）。
6. **诊断**：`lift_entry_miss` 点名 EA（M4）；`@lookup_entry` kind1 的 fn 签名（i32）只在 `@lift_call_guest` / 诊断使用；`@lift_call_guest_sync` 只 kind0；host 侧 `aot_run.cpp:1170-1199` 保留 EA 点名；`aot_host.cpp` 的 WndProc 表查询只是诊断；`lift_dyn` / `lift_proto_step` 的 miss 语义保持。`fault_state.cpp:88-90` / `memory.cpp:503` 的 `lift_cc_` 文本是诊断文本，**本批不改**（若父级要求改名，另列测试更新；不是符号）。C1b-1 若改变 probe 的 U 例外标记/直方图，诊断行会变，但默认生成物逐字节不变。
7. **host caller 清单**（逐条归位）：`aot_run.cpp` / `aot_winmm.cpp` / `aot_feeder.cpp` 调 `LiftFn` 不变；`aot_host.cpp` 的 table 查询仅诊断；`GuestCallStack::start` 的回调入口依赖 callee 是 root（sync 入口判据）；`lift_dyn` / `lift_proto_step` 依赖表行（目标只含 root/例外，miss 响亮停）。不得为这些路径新增表行。`kContinuationEa` / 旧 `GuestCallStack` producer 本批不动（§M4 边界）。
8. **测试/锚点**：见 §4、§5.3。CTest 名尽量不变，减少 requirement 锚变更。`lift-proto-rep-lifted` / `lift-proto-fsgs-lifted` / `lift-proto-x87-lifted` 的生成命令仍带 `--proto-dabi`；C1b-2+3 必须确认它们在目标模式下仍能生成所需 `@g_401000`（selection 不再作为产品形状来源），否则改为目标模式或 probe/audit 路径；`tests/ir/*` 的 test-owned stub 不强制改名。

### S1–S5 中必须进实现的

- **S3（测试分级）**：新增的合成 CTest 必须顶层无条件 `add_test`（pure）；读取 `out/aot` 的 `--verify-*` / `lift-closure-imm32` / `lift-aot-ir-target-attrs` / `lift-aot-split-manifest` **现在是顶层无条件 `add_test` ⇒ 按 AGENTS §12.4 也是 pure 档**，缺产物时 skip（exit 0）；不要称它们为“产物档/非默认门禁”，也不要改它们的注册位置。它们只是按 §18 的开发期节奏不在每次改动都跑、C2 闭合后作为产物判据。新增 IR 形状夹具与 runtime ABI 夹具分开落点（后者链接 `amayui-runtime`）。`tools/test/*.test.mjs` 保持 `@env pure` 的源码形状守卫。
- **S4（新增守卫）**：不新增读数型 mutation；更新/复核既有 `lift-aot-ir-target-attrs`、`lift-closure-imm32`、`lift-emit-edges`、`lift-s7-contagion` 条目（前两条改 `from/to` 或 guard 符号，`lift-emit-edges` 保 guard/测试，`lift-s7-contagion` 复核 guard 测试）。新增 `lift-entry-model` 纯夹具（IR 形状）与 runtime ABI 夹具（`lift_call_guest` / `lift_entry_miss` / `D→U→D` / `U→D @lift_d_`）。若实现中新增“改了就是静默用户可见错”的守卫，才按 §5.3 加 mutation 条目并用 `--match` 实测红；本计划不新增 mutation 条目。
- **S5（顺序）**：C1b-1 策略/符号面 → C1b-2+C1b-3 目标切换（同批评审）→ C1b-4 清理/验证；C2 覆盖可并行准备，但最终生成/`--verify-*`/boot/SAVE 必须在 C2 闭合后，且 C2 之后按新分量集合重新 probe（不要冻结 T0 直方图）。
- **S1/S2**：术语与 origin 统计不改产品代码；C1a 已完成；5,506 不是当前 gate 写进父级/ABI 设计注记（不在本任务写 docs）。

---

## 3. 分批实施计划

> 约束：中间态可以不构建/不 boot；禁止临时兼容 / 选择清单 / 多入口 D 体 / 扩大 U 例外 / 静默 promote。每批都只改 C1b 相关代码面；C2 覆盖工作不混入。

### C1b-1 · 显式例外 policy + 目标符号面（源级、无产品行为变化）

**批次性质**：先建立唯一 policy 和符号/分类基础，**不切换发射**。这样避免在没有 C2 的情况下把生成器变成“半目标”而无法评审。设计原稿把“删 `@lift_enter`”放在 C1b-1；本计划把它放到 C1b-2+3，因为 `@lift_enter` 的删除必须与 host D entry 替换同批，否则旧 wrapper 无法工作（这是同一 target 切换的一部分，不违反设计方向）。

**改哪里**：

- **新增** `apps/emulator-lift/src/gen/lift_entry_policy.h`（名字可调，位置固定为 generator 内唯一 policy）：4 个 U 例外 root + kind（U-seh/U-hook）+ `isUExceptionRoot(ea)` / `isUExceptionEntry(ea, owner)` / `entryNameFor(owner)` 等纯函数/常量；不含 CLI、不含运行时选择。
- `src/gen/lift_gen.cpp`：把 `c1aUExceptionRoots()`（`:4502`）改为引用 policy header（诊断也同一来源）；`reportProtoDabiProbe` 的 U 例外标记/覆盖直方图使用 policy；不改 `writeAotTable` / `writeAotPin`，不改默认产物。
- `src/gen/lift_gen_emit.cpp` / `.h`：引入 policy header；新增 `genHostDEntryName` / `genUEntryName`（或 `entryNameFor`）的**声明/定义**，但旧 `genFunctionName` 的调用点在 C1b-1 暂不改名（或保留 alias）；不改 `dabi_` / `has_old_body_` / `emitProtoWrapper` / `emitProtoSupport` 发射行为。
- **强制只读诊断（P0；C1b-1 交付项，不再是“可选”）**：在 C1a/T0/新 `--c1-entry-local-audit`（名字可实现）里输出：
  - `target.call.D.Local` 的 **13 个 site**：`site EA`、`target EA`、`source root`、`target == comp.root`、`comp.blocks.count(target)`；
  - **11 个 distinct target EA** 的 `self-root` vs `local-non-root` 归类与 owner；
  - **6 个 `call-return→Dropped` 的 EA**（源、target、owner）。
  已入库 C1a 只有 13/11 计数（`c1a.md:579`；`audit-1332.log:9743`），且 `lift_gen.cpp:4617-4619` 把 Local 判在本分量块先于 root/entry，`printC1aSamples` 只有定义没有调用（`lift_gen.cpp:5025`），所以必须新增/启用只读诊断并重跑 audit；⚠ 不是把 13/11 从旧日志猜出来。
  - **Gate**：若 `local-non-root > 0`，**C1b-2+3 不开工**，停下请父级/用户裁决（当前 D body 没有本地 call 返回机制，`dabiCommitAndReturn` 以 `%ret_ea` 判返回/BAIL，局部块 `ret` 会退回整个 D 函数；不能静默转成未知 EA 停站点）。若为 0（13 个全是 self-root），按普通 D→D 自调用处理。
  - 该诊断必须 C1b-2+3 改动面之前完成/可复算；C1b-1 的验收报告要附结果。
- 新 pure 测试：`lift-entry-model` 可以先只放 policy 断言（4 个 root 分类 + 普通 root 为 D）；或单独 `lift-entry-policy`。建议合并进 `lift-entry-model`，C1b-2+3 再加形状断言。

**预期生成物形状**：默认生成物**逐字节不变**（policy 只被诊断/未来分类引用；没有发射切换）。C1a/T0 的 probe/audit 诊断行按 policy 归一化（**默认产物不变，诊断输出可能变化**）；新增的 Local 诊断是只读、无产品变更。

**需同步的既有测试/守卫**：无生成物断言变化；可用 `node tools/mutate-check.mjs --list` 确认已有条目 `from` 未被碰。若新增 pure policy 测试，加入 `apps/emulator-lift/CMakeLists.txt` 顶层无条件 `add_test`。

**能独立验证**：`cmake --build out --target emulator-lift-gen --parallel 4` 成功；新增 pure policy CTest 通过；默认 golden（同样输入、不同输出路径）与改前 SHA 相同（比较，不断言历史数字）；C1a/T0 control 的 probe 重跑不改变 default 产物；强制 Local 诊断给出 13/11 与 6 Dropped 的逐 EA 结果。
**不能验证**：host D 入口、表缩表、D 控制流内化、目标形状生成、boot/SAVE、`--verify-*`（都等 C1b-2+3 / C2）。

**与 C2 共享文件**：`src/gen/lift_gen.cpp`（policy 诊断与 probe）、`src/gen/lift_gen_emit.h`（policy include/名称 helper）、`CMakeLists.txt`（若新增 CTest）；C2 覆盖也可能动这些文件，父级需串行合入。

### C1b-2 + C1b-3 · 目标切换（同批评审，不可单独声称可运行）

**批次性质**：这三件事必须一起落，否则会出现“表已缩、非 root 外部入口打断”或“host entry 已换、控制流仍 HANDOFF 到非 root”的半形状。允许中间态不构建/不 boot。**硬条件**：C1b-1 强制 Local 诊断给出 `local-non-root == 0` 且 C2 覆盖闭合前，C1b-2+3 **不得合入/不得当作产品形状**；这不是仅“验证后置”。

**改哪里（按符号）**：

1. **policy 接入发射**：
   - **目标模式激活**（M3 实现入口）：在 `GenIrTarget` 增加目标模式字段；正常产品生成在 `lift_gen.cpp` 置 true，probe/audit 置 false。`emitBodies` / `emitModule` 在目标模式下用 `targetDSet(components, policy)` 覆盖 eff `proto_dabi_eas`（全部非 U 例外 root）并强制 `proto_dabi_closure=true`；`dabi_`、support 类型/lookup、split 使用同一 eff set。`--proto-dabi*` 不再参与产品发射；CMake 的 `LIFT_AOT_PROTO_DABI(_FILE)` 不是产品开关（C3 删除）。
   - `FnEmit` 构造：`dabi_` 的判据改为“不是 U 例外 root 且属于目标 D 集”；`has_old_body_` 删除；old body 发射循环删除；4 个 U 例外走既有 U 体发射（名称 `@u_<root>`）；D 分量只发 D body + host entry；非例外、非 eligible 分量 ⇒ coverage 错误（C2）。
   - `emitProtoSupport`：`%g_*` 类型覆盖全部 D roots；`@lookup_entry` 覆盖所有 D roots + 4 例外 entries（kind0/kind1）；删除 `@lift_enter` 定义；保留 `@lift_entry_miss` declare、`@lift_call_guest` / `@lift_call_guest_sync` declare；`%LiftEntry` 保留。U 例外 entries 的 kind1 可以按 owner 分标签。`@g_` / `@g_*_s` 只发 D roots，`@u_` 只发 4 例外。
   - `emitProtoWrapper` → `emitProtoHostEntry`：新 `@lift_d_<root>`（M1；先取 `%host` 再判 `%ea`）；`finalizeProtoV1` 改调它；`emitProtoThunk` 保留；`genFunctionName` 策略化或替换为 `genHostDEntryName`/`genUEntryName`。
2. **表 / pin / lookup / split / verify**：
   - 抽 row builder；`writeAotTable` / `writeAotPin`（调用点 `lift_gen.cpp:6755`）/ `@lookup_entry` 同源（M7）；pin ENTRIES = rows，FUNCTIONS = 唯一 entry 函数数，ROOTS 不变。
   - `emitModuleSplit` 新扫描 `@lift_d_`/`@u_`，删除 `@lift_cc_`/`@lift_old_`/`@lift_enter`；support `defined` 去掉 `lift_enter`；`liftDefineNames` / `verifyAotSplit` / `verifyAotIrTarget` 改符号前缀；`tests/cmake/lift_aot_split.cmake` 同步。`verifyAotSplit` 判据 5 的 `bb_exit_`/`bb_tail_` 可派发集合收缩需复核（M7.4）。
   - `reportProtoDabiProbe` / `c1a_audit`：4 U 例外单列、不记 coverage failure；N0 数字只作历史报告，不 gate。
3. **D 控制流内化（C1b-3）**：
   - `protoTailKindOf`：分成 `DRoot` / `UException` / `DNonRootEntry`（以及既有 special None）；`tryProtoTailTransfer` 对 DNonRootEntry 发未知 EA 停站点（不再 `@lift_cc_` / `@lift_old_`），对 UException 用 `@u_<owner>` 尾转。
   - `emitProtoCall`：D→D 保留 direct specialized call；加 BAIL 匹配与 ret 续接（本地 / root tail / U 例外 tail / 外部非 table 停）；非 D root 的静态 guest call：U 例外 → `emitProtoCallGuest`（fn `@u_`），D 非 root / dropped / unknown → 停站点；动态 call → M2 ladder；静态 shell call 保留但成功臂按新 ret 规则；不再有 `@lift_cc_` / `@lift_old_` / `@lift_enter`。
   - `emitProtoCallShell`：成功臂 ret 本地 `br`；ret root → tail transfer；ret U 例外 → U 尾转；ret 非 table → 停站点；不 fail。非 0 出口保持 shim 四档语义；status 3 仍 HANDOFF/SEH（用户已裁 SEH 仅退出路径）。
   - `emitProtoCallGuest`：D→U 仅 4 例外；fn `@u_<owner>`；成功臂 ret 规则同上；非 0 按 M4 BAIL/HANDOFF 打包；不再依赖 `@lift_old_`。
   - `emitProtoTailTransfer*`：`emitProtoTailTransferDroot` 保留；`emitProtoTailTransferUref` 只对 U 例外；D 非 root 目标不再走此函数。
   - `emitTerminator` 间接 jmp / 跳表 default：M2 ladder（动态 call 用调用点 `ret`，动态 jmp 用 `%ret_ea`；kind0 from canonical reload，kind1 from `%GuestOut`；`kSehDispatchEa` 显式 HANDOFF）；保留 M5 已有的 local case switch；不再发 `HandoffKind::Dyn` 给普通目标。
   - `uCallCallee`：U→D root → `@lift_d_<target>`；U→U → `@u_<owner>`；不再 `@lift_old_` / `@lift_cc_`；旧 gate 删除。
4. **运行时契约**：
   - `lift_call_guest`（M2/M4）保留 BAIL 正数 next；`emitProtoCallGuest` / `emitProtoTailTransferUref` 按 status 写 detail。
   - `lift_entry_miss` 点名 EA + kind；host entry `%ea != root` 使用它；`@lookup_entry` kind1 不用于 sync。
   - `aot_run` / `aot_winmm` / `aot_feeder` / `aot_dispatch` 不改调用约定，只注释/readout 文案（若改）；`LiftFn` 不变。
   - `core/guest_call` / `fault_state` / `memory` 不改（诊断文本保持）。
5. **测试/守卫同步（同批）**：
   - `tools/test/lift-ud-gate.test.mjs` 改写（新不变量：例外 U→D `@lift_d_`、D 分量无 `@lift_old_`/`@lift_cc_`/`@lift_enter`、`uCallCallee` 不再 gate）；`du-call`（D→U `@u_`、BAIL 打包）；`tail-handoff`（split scans 新符号、S3 URef 仅 U 例外、D 非 root stop）；`dabi-jmp-handoff`（动态 ladder；mixed 表的 local switch 保留，默认从 HANDOFF 改 ladder）；`root-proto-phi`（若断言旧 D 形状则改）。
   - `tests/emit_edges.cpp` 改为目标 D 形状（或改为 4 U 例外的 U 形状夹具）；**必须保留“同分量本地 jcc 边 ⇒ `br bb_<EA>`”的断言**，否则 `lift-emit-edges` mutation 的 guard 会失效（M7.5）。`tests/closure_imm32.cpp` 的 define 查找按 D root / U 例外；`tests/s7_contagion.cpp` 的 ON/OFF witness 重写（M3：`parseFunctions` / `countHostCallsAcrossRelax` 走 `@g_<hx>_s` / `@lift_d_`；`ret i32` 项按 D 形状重述或降级并记录）；`tests/lift_ir_proto.cpp` / `lift_ir_shim.cpp` / `tests/ir/lift_stub.cpp` / `lift_4D4B40.ll` / `lift_436D00.ll` 建议保留为 test-owned stub（不改产品符号），只加注释说明；`tests/proto_fsgs_lifted.cpp` / `proto_rep_lifted.cpp` / `proto_x87_lifted.cpp` 按新 D 入口形状复核；`tests/aot_quit_exit.cpp` 复核 `0x4BB51C` 仍由 `0x4BA890` U 体承接；`tests/fault_report.cpp` 若不改诊断文本则不动。
   - 新增 **`lift-entry-model` 纯 CTest（IR 形状）**：覆盖 policy、表行、lookup kind、host entry 四支、BAIL 匹配、静态外部非 root 停站点、动态 ladder、mixed jump table default/本地 switch 保留、4 U 例外/无 U 体、无旧符号。**此测试是 C1b-2+3 的主要源级 IR 判据**。
   - 新增/扩展现有 **runtime ABI 夹具（链接 `amayui-runtime`，如 `tests/proto_dabi.cpp` 或新的 `lift-entry-abi` CTest）**：`lift_call_guest` 正数 next / ret / `kSehDispatchEa` / 负数 next 四支、`lift_entry_miss` 点名 target、`@lift_call_guest_sync` kind1 拒绝、`D→U→D` 多层 BAIL、`U→D @lift_d_`、`GuestCallStack` / `kContinuationEa` 边界。与 IR 形状分开落点，不用“旧代码不编译新 API”当红证明。
   - `tools/mutate-check.mjs`：更新 `lift-aot-ir-target-attrs` 的 `from/to` 到新 `emitProtoHostEntry` 的 define 行；`lift-closure-imm32` 的 `from` 不变、guard 测试符号更新；`lift-emit-edges` 的 guard/测试保持（`from` 不变；若 `labelFor` 行改动则同步）；复核 `lift-s7-contagion` 的 guard 测试（`from` 在 `lift_struct.cpp` 不变）。不要新增 mutation 条目。

**预期生成物形状**（C2 闭合后）：8,327 个 `@lift_d_` + 4 个 `@u_` = 8,331 个 i32 entry 定义；表行 8,495（D root 8,327 + U entries 168）；lookup switch 8,495 个 EA（kind0/kind1）；生成物无 `@lift_cc_` / `@lift_old_` / `@lift_enter`；`@lift_entry_miss` / `@lift_proto_sync_not_dabi` / `@lift_proto_sync_lost` 仍在；`@g_*` / `@g_*_s` 仍覆盖全部 D roots；`@u_` 仅在 4 例外。以上是形状关系，**不作为数字断言**。
**能独立验证**：`emulator-lift-gen` 构建；`lift-entry-model` CTest；更新的 `node --test` 源码形状守卫；对合成夹具的 IR 断言。**不能验证**：真实 ON 全量目标生成（C2 未闭合，1,490 非例外 skip）；`--verify-split` / `--verify-ir-target` / `--verify-host-hook`（需要目标生成物）；`lift-aot-ir-target-attrs` / `lift-closure-imm32` / `lift-aot-split-manifest` / `s7_contagion` 的产物执行；boot-240 / SAVE10；A/B。
**与 C2 共享文件**：`src/gen/lift_gen_emit.{h,cpp}`（D 发射、coverage、S5/x87 覆盖同文件）、`src/gen/lift_gen.cpp`（probe、table、pin、verify；C2 覆盖直方图）、`tests/emit_edges.cpp`、`tests/closure_imm32.cpp`、`tests/cmake/lift_aot_split.cmake`、`tools/test/{lift-ud-gate,du-call,tail-handoff,dabi-jmp-handoff,root-proto-phi}.test.mjs`、`CMakeLists.txt`、`tools/mutate-check.mjs`。C2 与 C1b 必须串行合入这些文件；建议 C1b-1 后先合 C2 的“覆盖能力”提交，再合 C1b-2+3 的 target 切换（或父级指定的顺序），避免两边同时改 `emitProtoCall` / `dabiUnsupportedReason`。

### C1b-4 · 清理、验证面与收尾

**批次性质**：删除旧 ABI 残留，更新测试/verify/CMake/注释，在 C2 闭合后跑目标形状验证；不引入新选择。

**改哪里**：

- 删除：`@lift_enter` 相关声明/扫描/定义残留；`has_old_body_` / old body 发射循环 / `lift_old_`；`@lift_cc_` 旧 wrapper / `genFunctionName` 旧名；`uCallCallee` 旧 gate；C1a 重复 policy；`emitModuleSplit` 旧符号扫描；`tests/cmake/lift_aot_split.cmake` 旧正则（同步完即可）；注释中的老 ABI 描述（`src/aot/*`、`src/gen/*`、`src/gen/CMakeLists.txt`）。
- 更新：`tools/mutate-check.mjs` 两条 `from/to`（`lift-aot-ir-target-attrs`、`lift-closure-imm32`）并保持/复核 `lift-emit-edges`、`lift-s7-contagion` 的 guard；`tests/*` 中剩余旧符号（区分产品形状 vs test-owned stub）；`s7_contagion` 的 ON/OFF witness 按 M3 重写；任何依赖 `--proto-dabi` selection 得到形状的测试（`lift-proto-rep-lifted` / `lift-proto-fsgs-lifted` / `lift-proto-x87-lifted` 等）改为目标模式或明确 probe/audit 路径。
- 保留：`lift_entry_miss`（点名）、`@lookup_entry`（kind 诊断）、`lift_proto_sync_not_dabi`、`lift_proto_sync_lost`、host miss、`fault_state`/`memory` 的 `lift_cc_` 诊断文本（除非另裁）；`--proto-dabi*` 选择 flag 留 C3；`shimShellMigrated` / `lift_iat.h` 不动（C2/S5）。
- C2 闭合后：目标 `--verify-split`（含判据 5 的 U 体 `bb_exit_`/`bb_tail_` 目标复核）、`--verify-ir-target`、`--verify-host-hook`；目标形状的 `lift-aot-ir-target-attrs` / `lift-closure-imm32` / `lift-aot-split-manifest` / `lift-emit-edges` / `lift-s7-contagion`；boot-240 / SAVE10 指纹（A/B 不做，用户测量暂停）；若 boot/SAVE 命中 N0 外部非 root 入口，登记发现并停下重审（不是 C1b 自动 promote）。

**能独立验证**：generator 构建；pure/source guards；被删除的旧符号在源码/生成物扫描中为 0（生成物需 C2）；CMake 注释/测试解析不红。
**不能验证**：C2 未闭合前一切目标产物 / boot / SAVE / max-part（见 §5.1）。

---

## 4. 守卫与判据（AGENTS §18 / §10 / §5.3）

### 4.1 原则

- 不改 `test` 去记录历史读数；不写“当前 skip 数 / 表行数 / 83 / 76 / 168 / 8,495”这类会过期的断言。
- 每个新/改守卫在**改动前**应有明确红面（旧代码/旧夹具），**改动后**绿；用合成 fixture 或生成器纯夹具，不依赖 `out` 的当前产物。读取 `out/aot` 的 `--verify-*` / `lift-closure-imm32` / `lift-aot-ir-target-attrs` / `lift-aot-split-manifest` 现在也是顶层无条件 pure 档（缺产物 skip），只是在 §18 的节奏下不在每次改动都跑；这不是“产物档/非默认门禁”。
- 只跑改动面相关的具名用例/命令；**不跑全量 ctest / pnpm test / 全量 mutation**（§18）。不构建产品 exe / 不 boot，除非 C2 已闭合且父级安排。
- 新守卫只加满足 §10 三问的：本计划建议加 `lift-entry-model`（IR 形状）与 runtime ABI 夹具（`lift_call_guest` / `lift_entry_miss` / `D→U→D` / `U→D @lift_d_`）；不新增读数型守卫 / mutation 条目。
- 具名命令一律用 `--parallel 4`（用户 2026-12-16 构建并行限制）。

### 4.2 具名用例与红→绿

| 守卫/用例 | 批次 | 红（改动前） | 绿（改动后） |
|---|---|---|---|
| 新 CTest `lift-entry-model`（`tests/entry_model.cpp`，合成 `GenComponent`，顶层 pure；IR 形状） | C1b-2+3 | 旧 emitter 无 `@lift_d_`/`@u_`，表遍历所有 entries，host entry 是 `lift_cc_`，动态 jmp 是 HANDOFF；断言红 | 目标 IR：D root 1 行/`@lift_d_`、**合成 U 例外 root + 2 entries ⇒ 3 行**（不写 168/8,495 等历史数）、`@lookup_entry` kind0/1、host entry status 四支、BAIL 匹配、静态外部非 root 停站点、动态 ladder（stub+lookup+miss）、mixed 表 local switch 保留 + default ladder、无 `@lift_cc_`/`@lift_old_`/`@lift_enter` |
| 新增 runtime ABI 夹具（链接 `amayui-runtime`；`tests/proto_dabi.cpp` 或新 `lift-entry-abi` CTest） | C1b-2+3 | 旧 `lift_call_guest` 对正数 next 一律 HANDOFF；旧 `lift_entry_miss` 不点名；旧 `lift-ud-gate` 要求 `@lift_old_` | `lift_call_guest` 正数 next ⇒ BAIL/next、ret ⇒ 0、`kSehDispatchEa` ⇒ HANDOFF、负数 ⇒ HANDOFF；`lift_entry_miss` 点名 target；`D→U→D` 多层 BAIL；`U→D @lift_d_`；`@lift_call_guest_sync` kind1 拒绝 |
| 更新 `tools/test/lift-ud-gate.test.mjs` | C1b-2+3 | 旧测试期望 `has_old_body_` + `@lift_old_` + `uCallCallee` gate；新代码删 gate ⇒ 旧断言红 | 新断言：`uCallCallee` 返回 `@lift_d_`/`@u_`；D 分量无 `@lift_old_`/`@lift_cc_`/`@lift_enter`；例外 U→D 走 `@lift_d_`（源码形状；runtime fixture 另测） |
| 更新 `tools/test/du-call.test.mjs` | C1b-2+3 | 旧断言 `@lift_call_guest(... ptr @lift_cc_<owner>)`；新代码 D→U 只对例外、fn `@u_` | 断言 `genUEntryName`/`@u_`、`syncBeforeHostCall` 在前、BAIL/HANDOFF 打包 |
| 更新 `tools/test/tail-handoff.test.mjs` | C1b-2+3 | 旧 split 扫描断言 `@lift_cc_`/`@lift_old_`/`@lift_enter`；旧 S3 URef 对 D 非 root 发 `lift_call_guest` | 新扫描断言 `@lift_d_`/`@u_`；S3 只对 U 例外；D 非 root 走停站点/本地；split define 集合新符号 |
| 更新 `tools/test/dabi-jmp-handoff.test.mjs` | C1b-2+3 | 旧断言间接 jmp 必发 `emitProtoHandoff(..., Dyn)`；当前 mixed 表 **已有** local case switch，但 default 仍是 HANDOFF | 断言 stub 页 → lookup → D/U/miss 顺序；mixed 表 local case switch 保留、default 改 ladder；无 Dyn HANDOFF；动态 call 用调用点 `ret`、动态 jmp 用 `%ret_ea` |
| 更新 `tools/test/root-proto-phi.test.mjs`（按需） | C1b-2+3 | 若旧断言依赖 D body 的 old 形状/旧符号 | 目标 D body / phi 形状仍成立；不改判据强度 |
| 更新 `tests/closure_imm32.cpp` | C1b-4（读 `out/aot`；顶层 pure，缺产物 skip） | 旧查找 `define i32 @lift_cc_<EA>`；目标无 | 0x4F80E0 找 `@lift_d_`；0x513B90/0x41389A 找 `@u_`；候选集/表行关系不写死历史数 |
| `lift-aot-split-manifest`（`verifyAotSplit` / `lift_aot_split.cmake`） | C1b-4（读 `out/aot`；顶层 pure，缺产物 skip） | 旧前缀只认 `lift_cc_`，目标定义集为空/缺；判据 5 的可派发集合仍是旧表 | 新前缀 `lift_d_`/`u_`；define 集合 = 表函数名集合；Σ functions = pin FUNCTIONS；U 体 `bb_exit_`/`bb_tail_` 目标仍 ∈ root/例外/桩/钩子 |
| `lift-aot-ir-target-attrs`（`verifyAotIrTarget` + mutation from/to） | C1b-4（读 `out/aot`；顶层 pure，缺产物 skip） | 旧 mutation `from` 在 `emitProtoWrapper` 的 define 行；目标行不存在 | `from/to` 更新到新 `emitProtoHostEntry` 行；每个 `@lift_d_`/`@u_` define 带 `#0` |
| `lift-closure-imm32` mutation | C1b-4（读 `out/aot`；顶层 pure，缺产物 skip） | 旧 guard 符号断言；候选扫描不变 | `from` 不变；guard 找新符号；候选 missing 时仍红 |
| `lift-emit-edges`（`tests/emit_edges.cpp` + 既有 mutation `from` 在 `FnEmit::labelFor`） | C1b-4（顶层 pure synthetic） | 旧断言 `define i32 @lift_cc_` / `tail call @lift_cc_`；目标默认 D 形状不同；若改写时删掉本地边断言，既有 mutation 会失效 | 改为目标 D 形状：D root 直呼/`@lift_d_`、hook HANDOFF、dropped/非 root 停站点；**保留同分量本地 jcc 边 ⇒ `br bb_<EA>`**，使 `lift-emit-edges` mutation 仍红 |
| `lift-s7-contagion`（`tests/s7_contagion.cpp`） | C1b-4（顶层 pure；witness 需生成物） | 旧 `parseFunctions` 只认 `define i32 @lift_cc_`；旧 host-call 模式 `call i32 @lift_cc_`；目标 D 形状下失效 | ON/OFF 仍由 `--no-contagion-relax` 控制；witness 改读 `@g_<hx>_s` / `@lift_d_` 的 D 调用边，保留集合判据；`ret i32` 项按 D 形状重述/降级并记录；`lift-s7-contagion` mutation guard 仍能抓 `contagion_relax` 翻转 |
| `lift-gen-host-hook` | C1b-4（读 `out/aot`；顶层 pure，缺产物 skip） | 目标 U 体仍应在 `bb_4BA718`/`bb_4BAA33` 注入 | 保持通过；若因缩表不通过则说明 U 体/ hook 被破，红 |
| `tests/fault_report.cpp` | 不变 | 若诊断文本保留 `lift_cc_` 则保持 | 若父级裁决改诊断文本，再同步断言 |

### 4.3 最小验收集（按批次）

```bash
# 通用（generator 源级，非产品构建）
cd apps/emulator-lift
cmake --build out --target emulator-lift-gen --parallel 4

# C1b-1
ctest --test-dir out -R '^lift-entry-model$' --output-on-failure   # 若该批只含 policy 断言
# 或 policy 独立命名的 CTest（文件名见实现）
# 强制 Local 诊断：按 c1a.md §2.4/§2.5 的同一 generator flags，追加实现的只读诊断 flag，
# 产出 13 sites / 11 distinct 的 self-root vs local-non-root + 6 个 Dropped EA（输出落 .tmp，不进产品）

# C1b-2 + C1b-3（源级；不依赖 out/aot）
ctest --test-dir out -R '^(lift-entry-model|lift-entry-abi)$' --output-on-failure
# 若 runtime ABI 夹具选择扩展现有 proto-dabi，命令改为 -R '^(lift-entry-model|proto-dabi)$'
node --test ../../tools/test/lift-ud-gate.test.mjs \
               ../../tools/test/du-call.test.mjs \
               ../../tools/test/tail-handoff.test.mjs \
               ../../tools/test/dabi-jmp-handoff.test.mjs

# C1b-4 / C2 闭合后（读 out/aot 的顶层 pure 用例；缺产物会 skip，C2 未闭合前不应期待绿）
cmake --build out --target emulator-lift-aot-generated --parallel 4
./out/emulator-lift-gen --verify-split out/aot --split 16
./out/emulator-lift-gen --verify-ir-target out/aot --split 16 \
  --ir-target-cpu x86-64 --ir-target-features +cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87
./out/emulator-lift-gen --verify-host-hook out/aot
ctest --test-dir out -R '^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-closure-imm32|lift-gen-host-hook|lift-emit-edges|lift-s7-contagion)$' --output-on-failure
node ../../tools/mutate-check.mjs --match 'lift-aot-ir-target-attrs'
node ../../tools/mutate-check.mjs --match 'lift-closure-imm32'
node ../../tools/mutate-check.mjs --match 'lift-emit-edges'
```

说明：
- `--verify-*` 和读取 `out/aot` 的 CTest 在没有目标生成物时会 skip（exit 0）；C2 未闭合时不要把它们当“绿”的证明。它们是顶层无条件 pure 档（§12.4），只是按 §18 的节奏不在每次改动都跑。
- 产品形状按 `LIFT_AOT_SPLIT` 的当前默认（2026-12-16 晚裁为 **16**；下文历史 split=8 不再代表当前）；不要用 split=1 验收（CTX §7）。
- 不跑 `pnpm test` / 全量 `ctest` / 全量 mutation；不跑 A/B（测量暂停）。
- 新增 CTest 必须注册在顶层无条件（pure）；`lift-aot-ir-target-attrs` / `lift-closure-imm32` 等读取 `out/aot` 的用例注册位置/档位按现有，不改。
- 既有 mutation 的 C1b 同步：`lift-aot-ir-target-attrs`（from/to 改新 host entry）、`lift-closure-imm32`（from 不变、guard 符号改）、`lift-emit-edges`（保 from/guard，测试保留本地边断言）、`lift-s7-contagion`（from 不变、guard 的 ON/OFF witness 重写后复核）。

### 4.4 不能验证 / 风险判据

- C1b-2+3 的 IR 形状夹具只能证明**IR 形状**，不能证明运行期语义（SEH、sync、shim、U 例外桥、`lift_call_guest` 状态）；运行期语义需独立 runtime ABI 夹具（`lift_entry_abi` / `proto_dabi`），真实 boot/SAVE 还要等 C2 闭合后的 boot-240 / SAVE10 / 具名 route。
- 现有 CTest `lift-emit-edges` 是合成 fixture；若改为目标 D 默认，需确认它不再读旧 ABI 的 `ret i32`/`lift_cc_`，同时保留使 `lift-emit-edges` mutation 仍红的本地边断言。它不能替代目标产物验证。
- `lift-aot-ir-target-attrs` 的 mutation 需要生成目标 `.ll` 才能真正红；C2 前只能做 `--list` 静态检查 `from` 存在。`lift-emit-edges` mutation 是纯合成，可在 C1b-4 提前验证；`lift-s7-contagion` mutation 的 real-closure witness 需生成物。C1b-4 报告必须写清“未实测/待 C2”。

---

## 5. 风险 / 未知 / 需裁决 / 明确不做

### 5.1 C2 覆盖与最终生成/boot（未闭合）

- T0：目标 D 口径 1,490 个非例外 skipped（x87 560 / S5 561 / div/idiv 107 / atomic 139 / cmpxchg 43 / D-D canonical 35 / packed 32 / SSE 5 / direct-call resume 4 / host hook 2 / segment 2 / closure-register 1 / intrinsic 1；按 T0 全分量口径再扣 4 例外）。C1b 删除旧 U 体后，这些非例外分量**没有退路**；目标形状在 C2 闭合前不能最终生成/boot，**C1b-2+3 也不得在 C2 闭合前合入**（不是仅“验证后置”）。C1b 纯夹具只使用可 D 化的合成分量。
- C2 覆盖改动与 C1b 共享 `lift_gen_emit.cpp` / `lift_gen.cpp` / CMake / tests（§3 表）。建议父级排程：C1b-1 先落（无发射变化）→ 覆盖能力（x87/div/atomic/S5 等）可并行但先合入 → C1b-2+3 target 切换（同一评审批次）→ C1b-4。C2 之后按新分量集合重新 probe，不要冻结 T0 直方图。

### 5.2 22 MiB / split=8 / IR 体量

- 目标全 D 会让 `emitProtoSupport` 发 8,327 个 `%g_*_in/_out` 类型、`@lookup_entry` 8,495 个 EA case（8,327 D + 168 U）、并给所有 D root 发 `@g_` thunk；support 固定在 part0。删除 old body / U 旧体 / 旧 wrapper 会省一些，但净大小未知（T0 未发射）。
- 固定上限 30 MiB = 31,457,280 B（2026-12-16 用户裁决，`39c1b7cf`）；split 默认由 8 改为 **16**（同日更晚裁决，`cmake/options.cmake`）。C1b 不静默改 cap / split。超限由父级裁决（调 split/cap 需显式）。C2 闭合后先测 `--verify-split`/max-part，再 boot。
- U 例外 kind1 按 owner 分组可减少 support 文本，但不改变 8,495 个 case 值；仍是风险点。

### 5.3 anchor / 需求文本变更清单

- **计划保持 CTest / 文件 / 守卫名称不变**，因此以下现行 `verify:` 锚不需要改：
  - `apps/emulator-lift/tests/emit_edges.cpp#lift-emit-edges`（`01M85TQW3Z2QR2KWGCQB34KWAP`、`01M84VAK09EGFW1T0H6GDR5PZN`）；
  - `apps/emulator-lift/tests/closure_imm32.cpp#closure-imm32/candidates` / `manual-root-removed`（`01M7HR6N2D971KV88J1JR6TPG7`、`01M7MGH13Y2JZ1ABT867VQGYF8`）；
  - `apps/emulator-lift/CMakeLists.txt#lift-aot-split-manifest`（`01M9DB7CDZ7EX2422D89DPBR3V`、`01M9SCS8AKZ550C33N1R0FNG90`、`01M7G61QAYQNJT6660V0G68PP6`）；
  - `apps/emulator-lift/CMakeLists.txt#proto-fsgs-lifted`（`01M9V0F5MZC2J9DAV6H2BKMY1K`）。
  - **被改但名称不变**：`tests/s7_contagion.cpp#lift-s7-contagion`（`01M8RKV2A5ETS4W6896WPGK2E0`）、`tests/aot_quit_exit.cpp#aot-quit/exit-zero`（`01M7CZQZ5RR0WV8CQE2ZEKJHHQ`）等；改测试内容时不改锚名即可。
- 若实现选择**改名/删除**任一 CTest 或 `g_current_case`，这些锚必须由 main 侧按 §12.4 / §14.4 同步；建议不改。`lift-aot-ir-target-attrs` / `lift-gen-host-hook` 当前未被 requirement 的 `verify:` 直接引用（本轮 `rg` 未命中），但仍可能被正文引用。
- **需求文本已对齐（P2）**：`REQ-01M9TJX...` 已写 4 U 例外保留、`@lift_enter` 删除、`@lookup_entry` / `lift_entry_miss` 保留为诊断、8,495；`REQ-01M9XM0M05...` 已写不提升、内化、8,495；ABI 设计已加 5,506 不适用注。本计划不再请求重裁；若后续发现新的真实文本冲突再单独登记（C1 节点 §11 的 49 回调 / 33/16 与 C1a 的 51 若父级顺手同步即可，不是 C1b blocker）。

### 5.4 诊断保留 / 已对齐

- 2026-12-14 后裁保留 `@lookup_entry.kind` / `lift_entry_miss` / `lift_proto_sync_not_dabi` 等排查面；目标态/C1 节点已按此对齐。本计划按保留执行并把 `lift_entry_miss` **修复为点名 EA**；不再请求父级重裁。
- `fault_state.cpp:88-90` / `memory.cpp:503` 打印 `lift_cc_` 文本（诊断标签，不是符号）。本计划**不改**，避免无谓改 `tests/fault_report.cpp`；若父级要改名，需同步 `tests/fault_report.cpp:474-476,716-722`，另一次改动。
- 51 回调中 16 个仍 S5 skip；C2 必须让它们成为 D；C1b 不为其加专用 root / 选择清单。`GuestCallStack` / `kContinuationEa` 旧 producer 本批不动（§M4）。

### 5.5 强制只读诊断 / 可能有硬冲突的类别

1. **`target.call.D.Local` 13 sites / 11 distinct — C1b-1 强制交付，C1b-2+3 的 gate（P0）**：
   - 已入库 C1a 只有计数（`c1a.md:579`；`audit-1332.log:9743`），且 `lift_gen.cpp:4617-4619` 把本分量块判在 root/entry 前，`printC1aSamples`（`lift_gen.cpp:5025`）只有定义没有调用 ⇒ 无法从旧日志反查。
   - C1b-1 必须新增/启用**只读**诊断并重跑，输出：13 个 site 的 site EA / target EA / source root / `target == comp.root` / `comp.blocks.count(target)`；11 个 distinct EA 的 `self-root` vs `local-non-root` 归类与 owner；6 个 `call-return→Dropped` 的 EA。
   - **若 `local-non-root > 0`**：C1b-2+3 **不开工**，停下请父级/用户裁决。原因：D→D 分支只接受目标在 `proto_dabi_eas` 里的 root（`lift_gen_emit.cpp:5598`），非 D root 的静态 guest call 当前只有 `emitProtoCallGuest`（走 U 体，D 分量没有 U 体），而 D 体的 guest `ret` 是整函数出口（`dabiCommitAndReturn` 以 `%ret_ea` 判返回/BAIL，`lift_gen_emit.cpp:10789-10855`），没有本地调用栈；局部块 `ret` 会退回整个 D 函数，不能靠 BAIL/resume 匹配解决“调用目标在本地”。这不是 promotion 或外部非 root crash 裁决覆盖的问题，**不能静默转成未知 EA 停站点**。
   - 若为 0（13 个都是 self-root），按普通 D→D 自调用处理；诊断报告须附在 C1b-1 交付。
2. **`call-return→Dropped` 6 sites**：不是 N0 76 的一部分，但目标是外部非 table；目标形状应发未知 EA 停站点，不得 fail。已纳入 §1.2 e.；若实现发现 Dropped 目标缺少 owner/无法命名，需停下报告。C1a 显示 6 sites / 6 distinct；诊断需列 EA。
3. **`@lift_call_guest_sync` / `@lift_proto_step` 续接目标未显式枚举**（C1a §10 残余）：本计划用“表只含 root/例外 + miss 即 sync_lost 点名”作为硬保证；已知 51 回调是 root，但运行期非 root 续接只能响亮停。若父级要求枚举全部续接目标作为生成期 gate，需要额外测量/裁决；C1b 不做静默截断。
4. **运行期 SEH handler/Transfer 全集、动态 call/jmp 目标全集、shim 桩 EA、未知回调**：静态不可枚举；本计划接受“命中即未知 EA 响亮停”，并保留诊断。若 boot/SAVE/具名 route 命中，登记发现并停下重审。这是用户裁决的预期 residual，不是 C1b 缺陷。

### 5.6 明确不做（看似该做但属于 C2/C3 或其它单）

- 不实现 C2 覆盖（x87 / S5 / div/idiv / atomic / cmpxchg / packed / SSE / segment / canonical / direct-call resume 等 1,490 skip）；不删 `shimShellMigrated` / 不改 `lift_iat.h` / 不改 S5 槽清单；不混入 `timeGetTime` / `PeekMessageA` 快速路径；不改 `clock_fast` / `peek_fast` 计数。
- 不做 promotion（N_promoted=0）、不做 S4/function-only、不做 soft-root folding、不做 4 U 例外 mixed-component split、不扩大 U 例外、不加回调专用 root/选择清单、不改 `aot/closure.txt`。
- 不改 split / 22 MiB cap；不做墙钟 A/B；不改测量口径；不删 `--proto-dabi*` 选择 flag（C3）；不引入新的选择清单/临时兼容。
- 不做 in-frame SEH pump（SEH 仅退出路径）；不恢复旧 sync resume 语义；不补执行 SEH producer Normal 副作用（用户已裁）。
- 不把 C1b 做成“实验档 / 默认 OFF”；目标态是正常组件单一 ABI；但 C2 未闭合前不宣称目标可生成/可 boot。
- 不改 `guest_call` / `fault_state` / `memory` 的诊断文本（除非另裁）；不改 `src/core` 语义；不新增运行期 ABI 判定。
- 不新增/不跑全量测试、不跑全量 mutation、不跑 A/B、不构建 `out-user/`、不写 `saves/`、不改 `.tmp` 中他人文件。

---

## 6. 第一条实现命令 / 最小首提交建议

**第一步（不改产品行为，最小首提交）**：

1. 新建 `apps/emulator-lift/src/gen/lift_entry_policy.h`：写入 4 个 U 例外 root + kind（U-seh / U-hook）+ 纯分类函数；不接入 CLI。
2. 改 `apps/emulator-lift/src/gen/lift_gen.cpp` 的 `c1aUExceptionRoots()`（`:4502`）改为引用该 policy（同一来源），并让 C1a/T0 的 U 例外诊断使用它；**不碰** `writeAotTable` / `writeAotPin` / 默认发射。
3. **强制项（不是可选）**：在 C1b-1 加只读诊断（新 flag 或启用现有 `printC1aSamples` 的对应输出），给出 §5.5 要求的 13 site / 11 distinct 的 `self-root` vs `local-non-root` 逐 EA 分类与 6 个 `call-return→Dropped` EA；不写产物、不进产品 gate，但作为 C1b-2+3 的 gate。输出写 `.tmp`/日志，结果附在 C1b-1 交付。若 `local-non-root > 0`，立即停下报父级/用户。
4. 构建 generator：

```bash
cd apps/emulator-lift
cmake --build out --target emulator-lift-gen --parallel 4
```

5. 确认默认 golden 输出与改前一致（同一输入、不同 `.tmp` 输出路径；比较 SHA，不写死数字）；新增 `lift-entry-model`（或 policy-only CTest）在顶层注册并跑该条；重跑只读 Local 诊断。
6. 首个提交建议：C1b-1 可以先落 `feat(lift): make the C1 U-exception policy one source of truth`（policy header + C1a/诊断引用 + pure test），再在同一 C1b-1 批次补 `feat(lift): classify D Local call targets before the C1 entry shrink`（强制只读诊断）；两个提交都不含发射切换。C1b-1 只有在强制诊断给出 `local-non-root == 0` 且附 6 个 Dropped EA 后才算可放行 C1b-2+3。随后再开 C1b-2+3 的 target 切换评审批次。

**实现者应从符号定位，不要依赖本文件行号**：行号会随 C2/其它提交漂移；以 `FnEmit::emitProtoCall`、`FnEmit::emitProtoSupport`、`FnEmit::emitProtoWrapper`、`FnEmit::emitProtoCallGuestSync`、`FnEmit::emitBodies`、`lift_gen.cpp:writeAotTable` / `writeAotPin` / `verifyAotSplit` / `verifyAotIrTarget`、`lift_abi.cpp:lift_call_guest` / `lift_entry_miss` / `lift_proto_step` 为准。

**本轮修订只读检查（实际执行，未构建/未跑测试）**：
- `git log --oneline -8` / `git status --porcelain`（HEAD `172c4fb8`；工作树另有 C2/x87 进行中改动，未碰）
- `cat` / `sed` 读取 `.tmp/v13-c1b/plan-review.md`、更新后的目标态/C1 需求节点、C1a/c1a.md、`lift_gen_emit.cpp` / `lift_gen.cpp` / `lift_abi.cpp` / `aot_run.cpp` / `core/seh.h` / tests / `mutate-check.mjs` / CMake 相关片段
- `rg` 定位 `kSehDispatchEa`、`proto_dabi_closure`/`proto_dabi_eas`/`LIFT_AOT_PROTO_DABI`、`jmptab_devirt`、`printC1aSamples`、mutation 条目、CTest 注册位置
- 未构建、未跑生成器/ctest/node test、未写 out、未 commit。

**一句话给父级**：已吸收复审 P0/P1/P2；C1b-1 先落 policy + **强制 Local 诊断**，C1b-2+3 需在 `local-non-root == 0` 与 C2 闭合后同批目标切换；目标形状 = 8,327 `@lift_d_` + 4 个 U 例外 `@u_`（168 行）/ 8,495 表行，不 promote、不碰 closure；动态 call 用调用点 `ret`、动态 jmp 用 `%ret_ea`，kind0 从 canonical reload、kind1 用 `%GuestOut`，`kSehDispatchEa` 是正数并显式 HANDOFF；M1–M7 均有文件/符号与守卫落点；mutation 保留/更新 `lift-aot-ir-target-attrs`、`lift-closure-imm32`、`lift-emit-edges`、`lift-s7-contagion`。

---

## 附：本次修订对应复审条目（`.tmp/v13-c1b/plan-review.md`）

| 复审条目 | 修订位置 | 结论 |
|---|---|---|
| P0-1 Local 13/11 诊断由可选改强制；6 Dropped EA；`local-non-root>0` 停 C1b-2+3 | §5.5、§3 C1b-1、§6 | 已改为 C1b-1 强制交付与 C1b-2+3 gate；不再“可选” |
| P0-2 动态 call 返回地址用调用点 `ret` | §1.4.2、§2 M2、§3 C1b-3 | 已改；`%ret_ea` 只用于 jmp/tail |
| P0-3 动态 ladder kind0 从 canonical reload 9 槽、kind1 用 `%GuestOut` | §1.4.2、§2 M2、§3 C1b-3 | 已写明来源 |
| P1-4 `kSehDispatchEa=0x7FFEF010` 是正数；显式 HANDOFF/泵可达 + 断言 | §1.4.2、§2 M2/M4、§4.2 | 已删除“负数含 SEH”假设，改为显式 HANDOFF 与 runtime 断言 |
| P1-5 mixed 表现状修正；16 jump-table 是 nonlocal、不可被 switch 覆盖 | §1.4.1、§2 M5、§4.2 | 已改：mixed 已发 local switch，只改 default；16 仍外部停站点 |
| P1-6 既有 mutation `lift-emit-edges` 纳入 | §2 M7.5、§3 C1b-2+3/4、§4.2/§4.3 | 已加；要求保留本地边断言/同步 guard |
| P1-7 目标 D 集激活方式与 `--proto-dabi*`/CMake 关系 | §2 M3、§3 C1b-2+3、§5.1 | 已定义 `GenIrTarget` 目标模式 + eff set + CMake 非产品开关 |
| P1-8 CTest 档位口径（读 out/aot 也是顶层 pure） | §2 S3、§4.1、§4.2/§4.3 | 已改称顶层 pure（缺产物 skip），不改注册位置 |
| P1-9 D→U→D / U→D framework fixture | §2 M4、§3 C1b-2+3、§4.2 | 已补 IR 形状与 runtime ABI 分开落点 |
| P2-10 删除过时的目标/C1 文本冲突与重裁请求 | 头部、§1.6、§5.3/§5.4 | 已改为“已对齐，不再请求重裁”；只留 C1 节点 49/51 备注 |
| P2-11 C1b-1 诊断输出变化口径 | §3 C1b-1“预期生成物形状” | 已写“默认产物不变、诊断行可能变化” |
| P2-12 移除 §4.2 的 168/168 测试数值措辞 | §4.2 `lift-entry-model` 行 | 已改为“合成 root+2 entries ⇒ 3 行”关系断言 |
| P2-13 `GuestCallStack`/`kContinuationEa` producer 本批不动 | §2 M4、§5.4 | 已写明依赖表 root 行、51 回调全 root、不加表行 |
| 复审补遗 `s7_contagion` ON/OFF witness 目标模式去留 | §2 M3、§3 C1b-2+3/4、§4.2 | 已写重写 `parseFunctions`/`countHostCallsAcrossRelax`，不假装符号替换 |
| 复审补遗 `verifyAotSplit` 判据 5 的 `bb_exit_`/`bb_tail_` 收缩复核 | §2 M7.4、§3 C1b-4、§4.2 | 已列为 C1b-4 实测检查点 |
| 复审补遗 `pin` 调用点 `dispatch_entries.size()` 改 rows | §2 M7.1、§3 C1b-2+3 | 已写明 `lift_gen.cpp:6755` 调用点同步 |
| 复审补遗 测试分层：IR 形状 vs runtime ABI；不以“旧代码不编译”为红 | §2 M2/M4、§4.1/§4.2、§4.4 | 已明确两个落点与红面口径 |
| 复审补遗 `lift-proto-*` 仍带 `--proto-dabi` 的生成命令 | §2 M7.8、§3 C1b-4 | 已列为 C1b-2+3/4 必须确认/改写项 |

