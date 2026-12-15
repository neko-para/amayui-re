# v13 剩余回调 EA 的目标态入口 · 只读设计

> 状态（2026-12-16 入库）：只读设计；独立复审 GO-with-fixes（见 `design-review.md`）。用户已裁按目标形式推进（剩余回调 EA 最终都成为 D ABI；允许破坏性改动；不设计临时兼容 / 选择 workaround）；父级默认 scope 已获用户同意（4 U 例外、entry 缩表纳入、soft-root 暂缓、诊断保留）。**T0 探针已实现（提交 `694ddcc4`，读数见 `t0.md`）；C1/C2/C3 尚未实施。**

- 日期：2026-12-16（Asia/Shanghai）
- 性质：只读分析设计。未改产品代码 / docs / requirements / corpus / saves；未构建；未跑游戏 / 测试；未 commit。
- 读取基线：main `E:\Projects\amayui-re` clean at **29dfc2bf**。
- 工作树提醒（事实）：分析期间 dev `E:\Projects\amayui-re-dev` **并非一直 clean**（曾见 `src/aot/lift_abi.*` / `aot_run.cpp` / `core/guest_call.*` / `aot/seh_boundary.*` 的未提交改动，收尾时又见 `tests/sync_call.cpp` 的未提交改动）。本报告只读 main 树的 `29dfc2bf` 源码 / 文档 / 现有产物；不把 dev 的未提交改动当成事实。实施前应确认这些并发改动是否已收口，避免与回调/同步单元撞文件。
- 任务口径：用户 2026-12-16 裁决——剩余回调 EA 最终都成为 D-ABI 入口，按**目标形式**实现，允许破坏性改动（包括中间态不构建），**不设计临时兼容 / 选择 workaround**；旧“扩根 / 扩选中集”问题已结束，按目标态走，不走临时路线。

---

## 0. 结论 / 推荐目标形式与范围

**推荐：Route C（全 D 化），分阶段推进；不采用 Route A（扩 closure 根）或 Route B（扩 D 选择集 / 额外 D 入口）。**

目标形式（按 `REQ-01M9TJXABC4XETHZWK6X9H229J` 原文）：

- D-ABI 是**唯一 ABI**；最终没有 U-ABI 体、`@lift_old_<root>`、`lift_cc_<root>` 旧 wrapper、旧 shim 叶子；
- `@lookup_entry` / `@lift_enter` 不再有 kind 判定；`lift_entry_miss`、`uCallCallee` gate、派发表 kind 等过渡物消失；
- 每个生成函数的 ABI 唯一确定；`shimShellMigrated` 显式槽清单、`--proto-dabi*` 选择 / skip 探测、gate + old body 发射等渐进接入成本全部清除；
- 不再以“OFF 默认 / 实验档”收尾。

对回调 EA 的精确含义：

1. **不需要把回调 EA 写进 `aot/closure.txt`**。当前已核的所有剩余回调 EA 都已经是**分量根**（派发表有 `LIFT_AOT_ENTRY(0x…, lift_cc_<EA>)` 行，是 soft-root U 分量）；它们不在 closure 根集，只是不在当前 `--proto-dabi-file` 选择集里。
2. 全 D 化落地后，这些分量都是 D 体，回调 EA 自然成为 D 入口；`@lift_call_guest_sync` 不再因为“不是 closure root / 不在选择集”而 miss。
3. **回调 EA D 入口**与**生产者 shim 迁到 `callGuestSync`**是两件事：前者由全 D 覆盖解决；后者是各生产者自己的宿主循环 / 图链 / 第二上下文改写。两者必须拆成不同单元、不同验证面。
4. **范围必须覆盖全部生成分量，而不只是 closure 根分量**。当前 shape 的 manifest `functions=8331`（1,332 个 closure 根 + 其余 soft-root / promoted 分量）；剩余 49 个回调 EA 全是**非 closure 根**分量。只做“1,332 个 closure root 全 D”不会让它们成为 D 入口，除非再回到 A/B 的临时选择方案——与用户裁决冲突。
5. **全 D 化不是只补目标单列出的 12 类 skip**。移除 U 体后还必须解决“非 root entry 怎么进入”的入口面设计（见 §6 父级裁决点；这是现有 wrapper `pd_old → @lift_old_<root>` 负责的路，删 U 体时不能装作它不存在）。

最先对回调 EA 做的事：

- **只做只读 D 覆盖测量**：用“全部分量根作为 D 选择 + skip 报告”做一次生成期探测（不构建、不落产品选择），拿到每个回调 EA 的真实 skip 原因与全分量 skip 直方图；
- **不改 `aot/closure.txt`**；
- 之后按全局覆盖缺口推进（x87 / S5 / div 等），回调 EA 在全 D 切换时自动成为 D 入口；locale 的 `GetLocaleInfoA` 槽、dshow 的 42 个 EA 等作为全局覆盖里的具名验收点，而不是单独的选择 workaround。

---

## 1. 已核事实

### 1.1 当前 ON 读数（已有日志，不是本轮重跑）

- **U1（fs/gs）后 / ON split=8 / 1,332 closure roots**：
  - `proto-dabi: specialized=1003 skipped=329 of 1332`（`docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log:141`；U1 `docs/03-emulator/v13/u1-fsgs/impl.md`）。
  - skip 直方图（329 条，U1 报告）：`x87 170 · S5 call site 104 · div/idiv 31 · D-D canonical 12 · atomic 4 · host hook 2 · S5/B resume 1 · segment register 1 · cmpxchg 1 · packed 1 · SSE 1 · intrinsic 1`（`docs/03-emulator/v13/u1-fsgs/impl.md` §4.1）。
  - `0x45EAC0` 不再是 skip；`le_hit_45EAC0` = `{i32 0, ptr @g_45EAC0}`；`@g_45EAC0_s` 存在（`docs/03-emulator/v13/u1-fsgs/impl.md` §4.2；保留的 ON IR `.tmp/v13-u1/on-aot/lift_aot.part00.ll:4107,5459`）。
  - `max-part = 21,376,838 B`；固定 cap 已调成 **22 MiB = 23,068,672 B**（`docs/03-emulator/v13/u1-fsgs/impl.md` §5）。当前余量 ≈ 1,691,834 B。
- **U2（font）后**：generation 读数不变（`specialized=1003 skipped=329`）；`0x45EAC0` 是 D 入口；boot-240 `sync-call=18 ok=18 stop=0`，SAVE10 `sync-call=60 ok=60 stop=0`；boot 指纹 `stop @ 00498AE4` / frames 240 / arena `108595152/108595152/21` / table misses 0（`docs/03-emulator/v13/u2-font/logs/on-boot240.log:3257-3268` 与 `on-save10-excerpt.txt`）。
- **S4b（WndProc 家族）**：`0x4B92F0` 已是 D 入口（`le_hit_4B92F0`，kind 0）；boot 基线 sync-call 从 0 变 2（S4b），U2 后 18；SAVE10 从 44 变 60（U2）。（`REQ-01M9TFPYF0ES3MT2QVAFP43GHA` 进展段、`docs/03-emulator/v13/u2-font/impl.md`）
- **当前 `0x45F6C0`（font 的唯一调用点，非回调 EA）**：仍是 S5 skip，原因为 `call site 0x45F767`（`docs/03-emulator/v13/u2-font/impl.md` §3.1）。
- 当前 main 的 `apps/emulator-lift/out` 是 **OFF / split=8**（cache：`LIFT_AOT_PROTO_DABI=`、`LIFT_AOT_PROTO_DABI_FILE=`、`LIFT_AOT_PROTO_DABI_SKIP=OFF`、`LIFT_AOT_SPLIT=8`）；上述 ON 读数是日志 / 保留产物，不是当前 `out` 的配置。

### 1.2 机制事实（当前 HEAD，读码）

- **D 选择集就是 `--proto-dabi-file` 读入的 `proto_dabi_eas`**（`src/gen/lift_gen.cpp` 参数解析；`dabi_ = !old_body_ && proto_dabi_eas.count(comp.root)`，`src/gen/lift_gen_emit.cpp` `FnEmit` 构造处）。当前产品 ON 使用的文件是 closure 根集的同源副本（`.tmp/v13-wndproc/roots-1332.txt`，1332 个 EA + 1 行头）。
- **`@lookup_entry` 只遍历 `proto_dabi_eas`**（`src/gen/lift_gen_emit.cpp` `emitProtoSupport`）。不在选择集的 EA 不产生 `le_hit_<EA>`，因此不是 D 入口；它仍可由派发表 `lift_cc_<owner>` 进入 U 体。
- **`@lift_call_guest_sync` 的入口判据是 `@lookup_entry(callee).kind == 0`**；否则 `@lift_proto_sync_not_dabi` 响亮停并点 EA（`src/aot/lift_abi.cpp` `callGuestSync`；`REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ`）。
- **D 分量仍发 U 旧体**：`has_old_body_ = dabi_ && dabi_closure_`；wrapper `@lift_cc_<root>` 对 `ea != root` 走 `pd_old → @lift_old_<root>`（`src/gen/lift_gen_emit.cpp` `emitProtoWrapper` / `emitProtoSupport`）。这就是目标态要删的“双 ABI / 多入口旧体”成本。
- **非 root entry 由 U 体 switch 承接**：U 体 `switch i32 %ea` 覆盖 `comp.entries`（`lift_gen_emit.cpp`）。因此“删 U 体”不能只删 `@lift_old_`，还必须定义非 root entry 的去向（root-only 派发表？把真动态入口都做成 root？跨分量静态跳转目标怎么办？）。目标单的 12 类 skip 清单没有列这一项；这是本设计标出的**独立缺口**（§6）。
- **closure_build 现有 `--prune <old closure>` / `--keep-manual`**：`--prune` 以旧根集为覆盖目标、保留 hard 根与手工 overlay；当前没有新增回调根类。若走 A 才需要它；走 C 不需要改 closure。
- **`closure_imm32` 现有断言**：`tests/closure_imm32.cpp` 断言 `0x004F80E0` **不在** `aot/closure.txt`（`closure-imm32/manual-root-removed`），同时断言它在派发表与 `.ll` 有 define。走 A 把 `0x4F80E0` 加回 closure 会直接撞这条既有断言；走 C 不改 closure，不受影响。
- **回调 EA 在派发表中的身份**：当前 OFF `out/aot/lift_table.inc` 中，本报告核到的 51 个回调 EA 全部有 `LIFT_AOT_ENTRY(0x<EA>u, lift_cc_<EA>)` 行；`lift_cc_<EA>` 说明它们各自是分量根（不是别的分量的内部 entry）。已核行例：`43BEA0:7360`、`45EAC0:10146`、`47A1B0:12069`、`4B92F0:19530`、`4D5E40:23423`、`4F80E0:27687`（行号按当前 `out`，随生成物会变）。
- **保留的 U1 ON IR**（`.tmp/v13-u1/on-aot`）：`le_hit_45EAC0`、`le_hit_4B92F0` 在；`le_hit_43BEA0` / `le_hit_4D5E40` / `le_hit_4F80E0` / `le_hit_47A1B0` / `le_hit_4D0D00` 无命中；`@g_43BEA0_s` / `@g_4D5E40_s` / `@g_4F80E0_s` / `@g_47A1B0_s` 定义数 0（其余非选中的回调 EA 同理，不在选择集）。
- **回调 EA 不是“旧 closure 根”这件事不等于“不是分量”**：rest-producers 明确把 `0x43BEA0` / `0x4D5E40` / `0x4F80E0` / `0x47A1B0` 等称为 soft-root U 分量；本次派发表行复核一致（`docs/03-emulator/v13/s4b/rest-producers.md` 关键机制更正 1）。

### 1.3 回调 EA / 生产者全景（本任务范围）

下表为**当前 HEAD 可核到的全部静态可枚举回调 EA**。表中“D 现状”按当前 ON 选择集（= closure 根集）口径；“skip”一栏只对**在当前选择集中**的 EA 有意义：非选择集 EA 没有 skip 行，**不代表它已经通过 D 检查**。

| 生产者 | 回调 guest EA | closure 根？ | 派发表 / soft-root 分量？ | 当前 D？ | 当前 skip / 说明 |
|---|---|---|---|---|---|
| font `EnumFontFamiliesExA`（U2 已迁） | `0x45EAC0` | **是**（`closure.txt` 431，`indirect-entry`） | 是 | **是**（`le_hit_45EAC0`，U1） | 无 skip；U2 已 sync（boot 16 次） |
| WndProc / `DispatchMessageA` 旧兜底 | `0x4B92F0` | **是**（`closure.txt` 688，`indirect-entry`） | 是 | **是**（S4b，`le_hit_4B92F0`） | 无 skip；WndProc 5 个生产者已迁，`DispatchMessageA` OFF 旧兜底仍在 |
| DDraw `EnumDisplayModes` | `0x43BEA0` | 否 | 是（`lift_cc_43BEA0`） | 否 | 非选择集，无当前 skip；静态预期：若被选中，`0x43BEA0` 尾跳到 `0x43AFE0`（closure root），大概率 specialized（`<待核>`） |
| DDraw 回调 callee | `0x43AFE0` | 是（`closure.txt` 352，`ida-fn-start`） | 是 | 当前 ON specialized（无 skip 行；`<待核>`） | 不是回调 EA；属于其 callee |
| dshow（见 §1.4，42 个 EA） | 42 个（§1.4） | **全部否** | **全部是**（各自 `lift_cc_<EA>`） | 全部否 | 当前均非选择集；静态多维表里有大量 `fs:0` SEH（U1 后 fs/gs 门已解），是否过后续 x87/div/S5 需实测 `<待核>` |
| mesh `ID3DXAllocateHierarchy` | `0x47A1B0`（CreateFrame）· `0x47A620`（CreateMeshContainer）· `0x479290`（DestroyFrame）· `0x47A220`（DestroyContainer） | 全部否 | 全部是 | 全部否 | 前两个有 `fs:0` SEH（U1 后 fs/gs 已支持；是否还有其它门 `<待核>`）；后两个调用非 root 目标 `0x479FF0` / `0x4792C0`（它们是分量根，见 §1.2）与 `0x4E6F18`（closure root） |
| winmm `timeSetEvent` 的 `fptc` | `0x4D5E40` | 否 | 是（`lift_cc_4D5E40`） | 否 | 非选择集；静态：无 fs/gs/x87/SSE，唯一 call 到 `0x4D4200`（分量根，非 closure root）⇒ 若选中预计可过（`<待核>`） |
| `EnumSystemLocalesA` | `0x4F80E0` | 否 | 是（`lift_cc_4F80E0`） | 否 | 非选择集；字节里有 `call [0x51D094]` = `kernel32!GetLocaleInfoA`（`0x4F8124`）；该槽**不在** `shimShellMigrated` 的 48 槽里 ⇒ 选中后仍会 S5 skip（`<待核>`：先入壳才可能 specialized） |
| font 调用点（非回调） | `0x45F6C0` | 是（`closure.txt` 434，`call-target`） | 是 | 否 | **当前 S5 skip**：`call site 0x45F767`（`on-build-aot-generated-cli.log` / U2 impl） |

> 计数：本表回调 EA 共 **51** 个：`45EAC0`、`4B92F0`、`43BEA0`、`4D5E40`、`4F80E0`、mesh 4 个、dshow 42 个。其中当前已 D = 2（`45EAC0`、`4B92F0`）；剩余 **49** 个均非 closure 根、均已在派发表为分量根、当前均非 D。`45F6C0` 是 font 调用点，不计入回调 EA。

**关于“已核”的范围**：
- 51 个 EA 对 `aot/closure.txt` 与 `out/aot/lift_table.inc` 的 membership 是本次逐 EA 扫描核过的（脚本结果：45EAC0/4B92F0 closure=1，其余 closure=0；51 个全部 dispatch=1；当前 ON log 中它们均无 skip 行，因为除 2 个 closure 根外都没被选中）。
- 每个非选择集 EA 在 U1 后“若被选中会过 / 会以什么原因 skip”**没有实测**，表中为静态预期，必须用 §4 的全分量覆盖探测确认。

### 1.4 dshow 的 42 个 EA（静态 vtable 并集，示例对象）

`docs/03-emulator/v13/s4b/rest-producers.md` §2.2 从 `.lst` 的 vtable 静态解出；同一个 `invokeGuest` 步骤会因 `renderer_` / `source_` / pin 对象不同而落到不同 EA。19 个 `invokeGuest` 调用点（`graph.cpp:497-602`）不是 19 个 EA。已核集合：

- **渲染器 filter `0x52F43C`**：`4D23F0`、`4D2410`、`487BC0`（QI/AddRef/Release），`4CFCF0`、`4D5780`、`4D5860`、`4D5980`、`4D3BB0`、`4CFD60`、`4D30A0`、`4D02B0`
- **源 filter `0x51D9A4`**：同一组 QI/AddRef/Release + `4CFCF0`、`4CFE70`、`4CFF20`、`4CFFF0`、`4CFD30`、`4CFD60`、`4D30A0`、`4D02B0`
- **IPin `0x52F57C`**：`4D23F0`、`4D2410`、`487BC0`、`4D2C70`、`4D0D00`、`4D1060`
- **IMemInputPin `0x52F53C`**：`4D55E0`、`4D5610`、`4D5600`、`4D1250`、`4D1310`、`4D4730`
- **IAsyncReader `0x51D95C`**：`402970`、`402990`、`4D6E20`、`402C70`、`402DA0`、`403030`、`402EE0`、`403090`、`4030C0`、`4030E0`、`403100`
- **CEnumPins `0x52F2C0`**：`4D0460`、`4D04C0`、`4D04E0`、`4D2920`、`4D0510`、`4D0560`、`4D2870`

去重后 **42 个 distinct EA**。这是静态 vtable 并集；**运行期对象 / vtable 若还有别的实例槽，可能还有额外 EA**（`<待核>`）。已锚的实际触发例：SAVE10 旧/当前日志有 `ReceiveConnection` / `NotifyAllocator` / Pause / Run / Stop 等；`0x4D0D00` 等在 SAVE10 实际走到（`docs/03-emulator/v13/cb-migration/plan.md`；当前 `.tmp/v13-u2/impl/on-save10.log:69106-69164`）。

### 1.5 当前 U1/U2 后的生产者运行状态（已核）

- font：`0x45EAC0` D；`gdi32_font.cpp` 正常路已 `callGuestSync` 宿主循环；boot-240 16 次回调走 sync；OFF fallback 保留（`docs/03-emulator/v13/u2-font/impl.md`）。
- WndProc 家族：`0x4B92F0` D；5 个旧路入口已迁 sync；`DispatchMessageA` 的 OFF fallback 仍是旧 `startWndProc`（`docs/03-emulator/v13/s4b/`；`src/win32-shim/user32_window.cpp`）。
- DDraw：`shimEnumDisplayModes` 仍 `calls->start` / resume；无 route（`rest-producers.md`；`src/win32-shim/ddraw.cpp`）。
- dshow：`invokeGuest` 仍 `cpu.calls->start` + `callee_ecx=this_ea` + tail 续延；`Graph::launch`/`continueChain` 仍是 `suspended_` 链；当前 U2 SAVE10 仍走旧路（`.tmp/v13-u2/impl/on-save10.log:69106-69164` 的 Graph 日志；`synthetic : 续延=49`，`on-save10-excerpt.txt` / full log `:72287`）。
- mesh：`startCallback` / `loadStep` 仍 `calls->start`；无 AOT route（`rest-producers.md`；`src/win32-shim/d3dx9_mesh.cpp`）。
- winmm：`AotWinmmRunner::run` 仍 `beginFrame(fire, kTimerCallbackReturnEa)` 自铺固定帧；`pumpSeh` 仍扫 `kContinuationEa`；boot/SAVE `定时器回调=0`，无 arm 路由（`rest-producers.md`；`src/aot/aot_winmm.cpp`；`current SAVE10`）。
- locale：`GuestCallbackState` 单实例状态机仍用 `startGuestCallback` / `finishGuestCallback` / 内部 `lift!__guest_callback_return` 桩；当前 SAVE10 **实际走到**：`[shim] kernel32!EnumSystemLocalesA: guest 回调返回 FALSE ⇒ 停止枚举（已回调 2/2 次）`（`.tmp/v13-u2/impl/on-save10.log:55793`）。
- `kTakeControlImports` 仍含 `EnumSystemLocalesA`、`EnumFontFamiliesExA`、user32 WndProc 家族 5 项 + DispatchMessageA，以及 RaiseException / RtlUnwind（`src/gen/lift_iat.cpp:51-62`）。目标态要删表；这是 producer 迁移后的清理面。

---

## 2. 路线对比

### 2.1 Route A：把回调 EA 加进 closure root / D 选择集

- **做法**：在 `aot/closure.txt` 加 `0x0043BEA0`、`0x004D5E40`、`0x004F80E0`、mesh 4 个、dshow 42 个（以及可能的 `0x0045F6C0` 调用点? 不，那是另一问题），重生成 closure（`--prune` + `--keep-manual`），同步 `--proto-dabi-file` 根集。
- **目标一致性**：**低**。它保留“选择集 / 跳过 / U 旧体 / kind / 旧 wrapper”整套过渡脚手架；不是目标态。用户已经把“扩根/扩选中集”明确为不走的临时路线。
- **结构兼容性**：这些 EA 全是 IDA 独立函数起点（`proc near` / `COLLAPSED FUNCTION`；`rest-producers.md` §2.2 已逐个核对），所以把它们变成 closure root **不会**把函数切碎，也**不**构成多入口 D 体。也就是说 A 至少不违反“不切碎/不多入口 D 体”，但它对本任务来说是**多余的**：这些 EA 已经是分量根，走全 D 后自然成为 D 入口。
- **破坏面**：closure 根数 / 选择集变化；`tests/closure_imm32.cpp` 断言 `0x4F80E0` 不在 closure，会红；D-ABI 覆盖与 split 需要重测；closure guard / roots-1332 文件 / 已记录基线都要更新。
- **成本**：仅按 49 个新 D 分量估；没有实测。当前 split=8 max-part 余量约 1.69 MB，49 个 D 体按“当前 1,003 个 D 体平均增量”粗估可能接近 / 超过该余量（见 §4，仅是外推，`<待核>`）。而且做完仍要面对目标态的全部覆盖缺口。
- **结论**：**不推荐**；这是 selection expansion，不是目标形式。

### 2.2 Route B：D-ABI 入口与 closure root 解耦（额外 D 入口）

- **两种含义要分开**：
  1. **选择集并集**：`--proto-dabi-file` = closure roots ∪ 回调 EA（或任意非 closure 分量根）。技术现状已经支持（回调 EA 是分量根；生成期 `not a component` 不会发生）。这等价于 A 但不改 closure.txt。它仍然保留选择机制和 U 体，是临时 route；与用户“目标态、不要临时兼容/选择 workaround”冲突。
  2. **真正新的“额外 D 入口”机制**：让一个 D body 接受非 root EA（D body 内多入口 / 多入口 D 体），或给非分量 root 的 EA 单独造 D 入口。这直接撞用户裁决“**不要多入口 D 体**”，并且会把已经回到函数边界的 closure 又切成 EA 分发。**不可接受**。
- **对回调 EA 而言的细节**：49 个剩余 EA 都在当前派发表有 `lift_cc_<EA>` 行，是**分量 root**，所以若只是选择它们，并不产生“多入口 D body”；但这是临时选择 workaround，且最终仍要走 C 才能删掉选择/U/kind。不能把它写成目标设计。
- **结论**：**不作为目标方案**。如果为了测量，可以做“全分量 D 选择”的只读探测；但不要把额外选择清单当产品路线提交。

### 2.3 Route C：全 D 化（最终删 U 体 / kind / 选择 / skip 脚手架）

- **做法**：
  - 让每个生成分量都发 D body（最终无条件；先补全覆盖缺口）；
  - 删 U 旧体 / `@lift_old_<root>` / `lift_cc_<root>` 旧 wrapper；删 `@lift_enter` / `@lookup_entry` 的 kind 判定、`lift_entry_miss`、U→D gate；删 `--proto-dabi*` 选择 / skip 探测 / `shimShellMigrated`；删 `kTakeControlImports` 及旧回调调度（`GuestCallStack::start/resume`、`GuestCallbackState`）在 producer 全部迁完后的残留；
  - OFF 默认 / U-only 档最终消失（D 是唯一 ABI）。
- **目标一致性**：**高**。这正是 `REQ-01M9TJX...` 的目标态。回调 EA 作为已有分量 root，无需 special root list；全 D 后自然有 D 入口。
- **结构 / 规则兼容性**：
  - 如果“所有分量 = 当前 8,331 个分量根各自单入口 D 体”，则**不新增多入口 D body**；但当前 soft-root 分量（7,132 个软根）本来就切着 guest 函数，这是既有未做的 S4（`unsplit/design.md` 说软根折叠 / 真动态 entry-only 未做）。全 D 会让这些 soft-root 分量也变成 D 分量；它没有新增切分，但把既有切分从 U 变成 D。是否符合“不切碎 guest 函数”的最终意图，需要父级在“ALL components D”与“先做 soft-root 折叠 / function-only”之间裁决（§6）。
  - **非 root entry 问题**：当前 U 体 `switch %ea` 承接 `comp.entries`；删 U 体后必须明确 dispatch table 只保留哪些 entry、跨分量静态跳转目标怎么处理。这是 C 的**硬前置**，不能只靠“补 x87/S5”完成。
- **破坏面**：全量 U 体 / 旧 wrapper / 旧 shim 面的删除；OFF 档移除；大量测试与构建假设改写；中间态可能不构建 / 不运行（用户接受）。
- **成本**：最高。覆盖缺口从 1,332 roots 的 329 条扩到全部分量后只会更大（全分量 skip 直方图未测，`<待核>`）；IR / split 体量；build / test / 回归。需要按 §3/§4 分阶段。
- **结论**：**这是实际目标含义**；推荐 C，按阶段做，但不要用 A/B 代替它。

---

## 3. 建议的单元拆分 / 顺序 / 依赖

> 目标：最终 C；中间可破坏；**不**设计临时兼容 / 选择 workaround。每个“覆盖单元”只补通用能力（按形状 / 按 shim 槽，不按 callback EA 开特例）。

### 3.1 单元列表（建议提交面）

| 单元 | 内容 | 依赖 | 验证面 |
|---|---|---|---|
| **C0 · 全分量 D 覆盖测量** | 只读探测：取当前派发表 / pin 的全部 `lift_cc_<root>` 分量根作 `--proto-dabi-file`，带 `--proto-dabi-skip-unsupported` 生成一期（不构建），统计全分量 skip 直方图 + 49 个回调 EA 逐 EA skip 原因 | 仅 main HEAD；不改产品 | 生成日志 / skip 名单；与当前 closure-root 329 对照 |
| **C1 · 入口面 / soft-root 设计** | 定义“全 D 后 dispatcher 还有哪些 entry”：非 root entry（call 返回 / jcc 落点 / soft-root 内部 entry）是否退出派发表；真动态 entry（回调 / computed jump）必须是分量 root；跨分量静态跳转目标的处理；soft-root 是否折叠（S4） | C0 读数 | 设计单 + 生成守卫；无多入口 D 体 |
| **C2 · D 覆盖补齐（按类别，可再拆）** | ① x87（当前 root 数 170，全分量数 `<待核>`）② S5 call site / 全部 shim 槽真调用（当前 root 数 104；目标删 `shimShellMigrated`）③ div/idiv（31）④ D-D canonical（12）⑤ atomic（4）/ S5-B resume（1）/ host hook（2）/ segment（1）/ cmpxchg（1）/ packed（1）/ SSE（1）/ intrinsic（1）；每一类都按生成期判定与发射器能力补，不按 EA 特判 | 独立；x87 可能阻塞其它类之后的解锁 | 每类的 skip 计数下降；生成器单测 / 形状守卫；全部 `specialized+skipped` 平衡 |
| **C3 · 目标切换（所有分量 D，删过渡面）** | `dabi_` 无条件覆盖所有分量；删 `--proto-dabi*` 选择 / skip 开关 / `shimShellMigrated`；删 U 旧体 / `@lift_old_` / `lift_cc_` 旧 wrapper / `@lift_enter` kind / `lift_entry_miss` / U→D gate / `pd_old` / U shim 面；删 OFF 默认（或 OFF 档）；可拆成多提交（先“全 D 仍留诊断”，再“删旧体/kind/选择”，再“删 OFF”） | C1 + C2 + producer 迁移面 | 生成物无 U/旧 wrapper/kind；既有 boot/SAVE 指纹；`max-part`；新目标守卫 |
| **P1 · DDraw producer 同步** | `shimEnumDisplayModes` 旧续延 → 宿主循环 `callGuestSync`（`43BEA0`）；`Normal` 继续/停止、EAX=DDENUMRET、API 返回 kOk；free 纪律 | `43BEA0` 是 D 入口（C2/C3 或阶段性全-D）；无现成 AOT route | 纯夹具（扩 `ddraw` / `sync_call`）+ 新 route 或 AOT 夹具；`sync-call` 增量 |
| **P2 · locale producer 同步** | `EnumSystemLocalesA`：删 `GuestCallbackState` / `startGuestCallback` / `finishGuestCallback` / `shimGuestCallbackReturn` / 内部 `lift!__guest_callback_return` 桩（OFF fallback 视 C3 时序）；宿主循环 `callGuestSync`（`4F80E0`）；`GetLocaleInfoA` 槽先入 D 壳（S5） | `4F80E0` D；`GetLocaleInfoA` S5 覆盖；SAVE10 route | SAVE10：locale 2 次回调；`sync-call` +2；`sync-call-stop=0`；`tests/lift_shim_outcome.cpp` 旧状态机断言随目标态改 / 删 |
| **P3 · dshow producer 同步** | 新增 `invokeGuestSync`（vtableSlot → callGuestSync）；`Graph::launch`/`continueChain` 由续延链改为宿主循环 / 状态机；删 `suspended_` / `take_control` 依赖（目标态）；42 个 EA 逐个 D；确认 ECX / thiscall 形状（若必要时扩 `callGuestSync`，用户已接受破坏性） | 42 个 EA D（受 x87/S5/div 等覆盖影响最大）；SAVE10 route | 纯 fake-seam：result / tail / Stop/Seh/Redirect/Bail；SAVE10 全部 Graph 步骤 sync；`sync-call` 增量；指纹 |
| **P4 · mesh producer 同步** | `startCallback`/`loadStep` 续延 → 循环；4 个 EA D；HRESULT 语义 | 4 EA D（47A1B0/47A620 的 fs/gs 已由 U1 解决，其余门 `<待核>`）；无 AOT route | 纯 CTest `d3dx9/mesh-hierarchy` 扩同步路径；AOT route（`.x` 加载）或合成夹具 |
| **P5 · winmm producer 同步** | `AotWinmmRunner::run` 不再 `beginFrame` 自铺固定帧；第二上下文用 `callGuestSync`；删 `kTimerCallbackReturnEa` 固定帧 / `pumpContinuation`；`pumpSeh` 改登记边界；加真正的 arm 定时器 route | `4D5E40` D；第二上下文 / SEH 边界；route | 第二上下文夹具 / `winmm-second-context` 更新；真实 arm route；`sync-call` 增量 |
| **P6 · 旧回调调度清理** | `DispatchMessageA` OFF fallback 删；各 producer 的 OFF/resume fallback 在 C3 删 OFF 后清；`kTakeControlImports` / `IatModel::modelled` 相关删除；`GuestCallStack::start/resume`、`GuestCallbackState`、`kContinuationEa` 退役（对应 S4 ⑥b） | P1–P5 + C3 | `rg` 旧入口归零（目标态无 fallback）；`sync-call` 覆盖全部回调；无 kind |

> 单元拆分的要点：**C2/C3（D 入口）与 P1–P5（shim 同步）必须分提交**。前者改变生成物 / ABI，后者改变生产者 C++ 路径。不要用一个提交同时补 x87、改 dshow 图链和删 U 体。

### 3.2 顺序与依赖（推荐）

1. **C0 测量**：先拿全分量 skip 直方图 / 回调 EA 逐 EA 原因；确认 `ALL components` 是否是父级认可的目标范围。
2. **C1 设计裁决**：先把“非 root entry / soft-root / 多入口 D 体”规则定死；否则 C3 删 U 体时会卡住。
3. **C2 覆盖**：按“覆盖面大 → 小”做：x87（最大）→ S5/全部 shim 槽 → div/idiv → D-D canonical → 其余小类。locale 的 `GetLocaleInfoA` 槽可放在 S5 批次内优先做（它同时是当前 SAVE10 route 的具名验收点）；dshow 42 个 EA / mesh / winmm 的静态门在覆盖批次中逐个核对。
4. **P 系列可并行开发**：各 producer 同步代码 + fake-seam 测试可以与 C2 并行（不依赖真实 AOT D 入口即可写代码 / 跑 pure 测试）。但**真实 AOT 验证**必须等对应 EA 的 D 入口就绪；在 C3 之前，ON 下这些回调 EA 仍可能 miss ⇒ 预期响亮停，不要安排 SAVE10 全绿。
5. **C3 目标切换**：删选择 / skip / U 旧体 / kind / OFF。建议按以下子提交拆分，避免一个提交不可审：
   - C3a：全分量 D 发射 + 仍保留旧诊断（如 skip = 0 报告 / debug）但不再按 closure root 选择；或直接采用无条件 D，视 C2 完成度；
   - C3b：删 U 旧体 / `@lift_old_` / 旧 wrapper / `@lift_enter` kind / lookup kind / gate；
   - C3c：删 `--proto-dabi*` / `shimShellMigrated` / OFF 默认；
   - C3d：删 `kTakeControlImports` / 旧 dispatch / `GuestCallStack` / `GuestCallbackState` 残留（依赖 P1–P5 全部完成）。
6. **P1–P5 收尾与运行时验证**：在 C3 之后/同批，按 route 可用的顺序验证：locale + dshow（SAVE10）→ DDraw/mesh/winmm（需先补 route）→ DispatchMessageA fallback 清理。
7. **最终**：boot-240 + SAVE10 + 具名 route 指纹；目标态守卫；A/B（用户当前测量暂停，打开条件见目标单）。

**回调 EA 的 first action**：只做 C0 的全分量覆盖测量；**不要**先改 closure / 选择集。回调 EA 本身不需要单独的 root 操作；真正需要优先做的是：

- 若 c0 显示回调 EA 有全局覆盖类别之外的独有 blocker，则在对应类别里把它作为具名验收点（例如 locale 的 `GetLocaleInfoA` S5 槽）；
- 生产者同步代码可先写 fake-seam / pure 测试，但 AOT 验证排在 C3 之后。

**关于 OFF**：目标态是 D 唯一 ABI；但 P 系列如保留 OFF fallback，只是现有的过渡债，在 C3 删除 OFF 时一起删。不要把“继续保留 OFF 兼容”当成设计目标；也不要在 producer 迁移中**新增**临时 fallback 分支（沿用既有 fallback 仅限过渡，且要有删除单元）。

---

## 4. 成本与测量计划

### 4.1 已测/已读的基线（不是本轮新测）

- 当前 ON split=8 / 1,332 roots：`specialized=1003 skipped=329`；`max-part=21,376,838 B`；22 MiB cap；余量 1,691,834 B。
- ON `functions=8331`、`bytes=170,975,594`；OFF `functions=8331`、`bytes=139,166,331`（U1/U2 manifest；见 `docs/03-emulator/v13/u1-fsgs/impl.md` / `u2-font/impl.md`）。
- 当前 ON 有 1,003 个 D 分量（仍同时发 U 旧体），相对 OFF 多出的 IR 约 **31.8 MB**（170,975,594 − 139,166,331）。平均每个 D 分量约 **31.7 KB** 增量（包含 D body + wrapper/thunk/support，只是粗代理）。

### 4.2 成本估计（明确标为估算，不是测量）

- **全 D（8,331 分量）若仍与 U 旧体并存**：按 §4.1 的 31.7 KB/分量外推 ≈ **264 MB** 额外 IR（总 ≈ 403 MB），split=8 按字节均分约 **50 MB/part**，**必然超过 22 MiB cap**（`<待核>`：仅是线性外推，实际每个分量形状不同；但数量级明确）。因此“先全量开 D、稍后再删 U”在当前 22 MiB / split=8 形状下不可构建；需要把 U 体删除 / 覆盖切换放在同一个目标形状里（或接受中间态不构建并按目标 final 重测）。
- **目标 final（所有分量 D、U 体删除）**：IR 可能比上述小，但当前没有全分量 D 生成产物，**大小未知**（`<待核>`）。需要 C0 全分量探测 / 目标形状生成后才能给数；不要现在就承诺“22 MiB 能装下”。
- **Route A 的 49 个回调 EA**（仅比较用，不推荐）：按 31.7 KB/分量粗估 ≈ 1.55 MB，已接近当前 1.69 MB 余量；dshow/ddraw 函数大小未知，**可能超**（`<待核>`）。这也说明“只加 49 个回调根”未必是安全的小改动。
- **覆盖工作量**：x87 / S5 / div / D-D 等是主要成本；没有现成工时，`<待核>`。rest-producers 的旧估计（dshow 3–5 人天、mesh 1–2、winmm 1–2、DDraw 0.5 + route 0.5–1、locale 0.5–1）仅是当时生产者 shim 迁移的代码估计，不含全 D 覆盖；只作参考，不应直接当承诺。
- **route 空白**：DDraw / mesh / winmm 当前无 AOT 触发路由；locale / dshow 有 SAVE10。补 route 的成本 / 可行性 `<待核>`。

### 4.3 测量方法（实现 / 测量单元用，本任务未执行）

1. **全分量 D 选择探测（C0）**：
   - 从当前 `out/aot/lift_table.inc` 的 `LIFT_AOT_ENTRY(0x…u, lift_cc_<root>)` 去重取 `lift_cc_<root>` 对应的 root EA（或 `lift_pin.h` 的 functions），形成临时 roots 文件（`.tmp` 下，不入库）。
   - 用现成 `emulator-lift-gen` 生成一期（不构建）：`--exe <AGE.EXE> --roots aot/closure.txt --proto-dabi-file <all-components.txt> --proto-dabi-skip-unsupported --split 1 --out <tmp>/lift_aot.ll`（具体参数按当前 build.ninja 的现行命令）；读 `proto-dabi: specialized=… skipped=… of …`、skip 明细直方图；`rg 'skip 0x43BEA0|skip 0x4D5E40|skip 0x4F80E0|skip 0x47A1B0|skip 0x4D0D00'` 等。
   - **成本警告**：`split=1` 可能生成 400MB+ `.ll`；先用磁盘检查 / 采样 / 如有条件加分片；不要改动产品 out 树。更便宜的方式是给生成器加“只探测不发射”的诊断模式（属诊断性脚手架，目标态允许保留或可随后删除），但这需要实现单元。
   - 这一步必须给两个数：全分量 skip 直方图，以及每个回调 EA 的 skip 原因（若无 skip，注明“通过探针”）。
2. **目标形状 split=8 验证（C3 后）**：生成 all-D final 的 `lift_aot.part*.ll`，看 `split=8 functions=… bytes=… max-bytes=…`、`--verify-split`；与 22 MiB cap 比较；若超，父级裁决改 split / cap / 形状（不要静默放宽 cap）。
3. **构建 / 运行**：ON configure / target 构建；boot-240（240 frames）与 SAVE10（`scenario-save10-field.ts`）私有 appdata 指纹；具名 route（locale/dshow 现成；DDraw/mesh/winmm 先补 route）。
4. **测试**：C0 后写 / 扩展 pure 测试与生成守卫；每个覆盖单元只跑改动面 + 命名测试（按 AGENTS §18），不把全量测试当门禁。
5. **暂不做 A/B**：目标单写明测量暂停，等过渡成本清掉、理论不劣后再做；本设计只要求结构计数 / 指纹 / 功能验证。

---

## 5. 守卫 / 验证计划

### 5.1 证明“回调 EA 是 D 入口”

- **生成物层（每 EA）**：
  - ON 生成日志不再有 `skip 0x<EA>`（对全部 49 个剩余 EA；C0 先记录，C3 后复核为 0）。
  - `.ll` 中 `le_hit_<EA>:` 返回 `%LiftEntry { i32 0, ptr @g_<EA> }`（目标态若删 kind，则对应 D entry 命中）。
  - `@g_<EA>_s` define 存在；目标态不再有 `@lift_old_<EA>` / `lift_cc_<EA>` 旧 wrapper。
- **生成守卫（推荐结构不变量，不写死当前列表）**：
  - **目标态守卫**：生成产物 / 源码中不再出现 `@lift_old_`、`@lift_cc_` 旧 wrapper、`@lift_enter` 的 kind switch、`@lookup_entry.kind`、`lift_entry_miss` 的 kind 路径、`--proto-dabi` / `shimShellMigrated` / `--proto-dabi-skip-unsupported`。
  - **全分量 D 守卫**：对当前派发表 / pin 的每个分分量 root（或目标 shape 的每个 component root）断言存在 D 体与 D entry；这自动覆盖 49 个回调 EA，不需要硬编码 EA 清单。变异：删一个 component 的 D body ⇒ 红。
  - 现有 `lift-closure-unsplit` 保持（closure 未改时自然不动）；`lift-closure-imm32` 在 C 路线下不受影响（若将来走 A 要改它的断言）。
  - `proto-fsgs-lifted` / `lift-aot-ir-target-attrs` 等现有形状用例保留；新增任意生成守卫要有“改坏会静默通过”的 §5.3 三问，不建议为每个 EA 加新 mutation 条目。
- **回调 EA 的具名测试（可选但建议）**：一个生成期 fixture / 资产档用例，选择已知回调 EA（例如用一个 fixture roots 文件包含 `43BEA0`、`4F80E0`、`47A1B0` 等），断言 `le_hit` kind 0 / `@g_*_s` 存在。若走目标态“全分量 D”，此守卫会被全分量守卫蕴含；是否保留具名清单按项目“不把历史读数写进 test”的纪律决定（不要把当前 EA 数 / 当前 specialized 数写死）。

### 5.2 生产者同步（每个 P 单元）

每个 producer 用 fake seam（`guestSyncAvailable` / `strong seam` 路径）做 pure C++ 测试，覆盖：

- **Normal**：回调参数 / EAX 语义 / 多回调循环 / API 返回值 / 共享缓冲 free 次数；
- **Stop / Seh / Redirect / Bail**：不继续、不执行旧续延副作用、`take_control` / EIP / 结果映射与 S4b 同形；
- **取得哨兵后 Unavailable**：响亮停（Trap + 点名 api），**不得静默回旧路**；
- **OFF / 无 seam**：若 C3 前保留 fallback，则覆盖旧路；C3 后随 OFF 删除改写。
- 建议扩展 `tests/sync_call.cpp`（已有强 seam / WndProc / font 用例）或按 producer 建纯 C++ 测试；不要只用编译绿。
- DDraw 扩 `tests/ddraw.cpp` / 新 use case；locale 扩 `tests/locale` / `lift_shim_outcome`（旧状态机断言在目标态要更新）；mesh 扩 `d3dx9/mesh-hierarchy`；winmm 改 `winmm_context` / second-context 用例；dshow 新 `invokeGuestSync` 用例 + Graph 链。

### 5.3 运行时 / 指纹

- **boot-240**：`exit 0`、`stop : stopped @ eip=00498AE4`、`frames=240`、arena `108595152/108595152/21`、`table misses=0`、`sync-call-stop=0`；`sync-call` 至少保持 U2 的 18（若后续 producer 真在 boot 触发则按新增次数；当前 boot 只有 font 16 + WndProc 2）。新 producer 触发需 route 佐证。
- **SAVE10**（只作指纹，不作 A/B）：`exit 0`、`plugin-exit @ 00498AE4`、`sync-call-stop=0`；当前 U2 为 60，其中 locale 仍有旧路径 2 次、dshow 仍续延（`续延=49`）。locale/dshow 迁移后 `sync-call` 应增加 locale 2 + dshow 实际步骤数；具体步骤数不预先猜，实施前先读基线 / 加计数点，`<待核>`。
- **具名 route**：
  - font：boot-240（已验）；
  - WndProc 家族：boot/SAVE10（已有）；
  - locale / dshow：SAVE10（当前对应用例已走到，见 `.tmp/v13-u2/impl/on-save10.log:55793,69106-69164`）；
  - DDraw / mesh / winmm：**无现成 AOT route**；必须在迁移单元内补 route 或合成 AOT 夹具，否则只能声明“生成 + fake-seam 验证”，不能声明“该处触发得真的走到”。
- 证明“真的走到”：`sync-call` 计数增加 + 生产者日志（如 dshow Graph、locale 2/2）+ `@lift_call_guest_sync` 无 `[sync-call] ⛔`。对 DDraw/mesh/winmm 的 route 证据需在实施/测量单元补。

### 5.4 提交前必须测的东西

- C0：全分量 skip 直方图 + 49 EA 逐 EA skip 原因（至少对具名回调）。
- C2 每个覆盖类：该类 skip 计数下降、无新增失败；既有形状守卫 + 目标守卫的红→绿；生成物大小 / `--verify-split`。
- C3：目标守卫（无 U/旧 wrapper/kind/选择/OFF）；`functions` / `max-part`；boot/SAVE 指纹。
- P：fake-seam 用例红→绿；旧路径 `rg`（目标态归零；过渡期只在 fallback）；对应 route / `sync-call` 增量；指纹不变（`stop_ea` 不漂移）。
- 不跑全量测试 / 不跑 A/B（按用户测量暂停与 AGENTS §18）；只跑改动面 + 具名用例。

---

## 6. 风险 / `<待核>` / 父级需裁决点

### 6.1 技术 / 范围风险（已识别）

1. **目标范围歧义（最重要）**：`REQ-01M9TJX...` 的 329 skip 直方图只统计 **1,332 closure roots**；但当前有 8,331 个生成分量。剩余 49 个回调 EA **全部是非 closure 根分量**。若“全 D”只做 closure-root 分量，回调 EA 仍不是 D 入口；若做所有分量，覆盖缺口 / IR / build 成本远大于 329 条读数。**必须请父级裁决目标范围是否 = 全部分量**。本设计推荐按全部分量（C2）实现，否则本任务无法在不走 A/B 的前提下满足用户裁决。
2. **非 root entry / 多入口冲突（目标单未覆盖）**：删 U 体后，当前由 U 体 `switch %ea` 承接的 `comp.entries`（call 返回 / jcc fallthrough / soft-root 内部 entry / 可能跨分量跳转目标）如何进入 D body？若要求 D body 只收 root，则必须证明 / 改造这些 entry 不再需要外部进入；若保留多 entry，就撞“不要多入口 D 体”。**目标单没有列这条**；必须在 C1 先设计，否则 C3 不可能收口。
3. **软根折叠 / 函数边界**：unsplit 只把 closure 根回到函数边界；7,132 软根分量仍在（当前 8,331 分量 vs 约 5,496 IDA 函数口径）。全 D 若保留全部软根分量（各单入口 D），不是“多入口 D 体”，但仍切着 guest 函数；若做 function-only，需 S4 设计 + 多入口/entry-only 冲突。需要父级决定“目标是否要求 soft-root 折叠”，还是接受“分量级全 D”。
4. **x87 覆盖是最大技术阻塞**：170/329 的 root skip（全分量未知）；且 x87 在 D body 里当前被硬拒；若取消 U 体，必须支持或给出显式替代语义。`<待核>`：D-ABI x87 的 ABI 设计、实现成本、与 268/live canonical 的关系。
5. **S5 / 全部 shim 槽**：当前 104/329 root skip（全分量未知）；目标要删 `shimShellMigrated`，即所有槽真调用。locale 的 `GetLocaleInfoA` 只是其中一个具名槽（`0x51D094`）。`<待核>`：48 → 全部槽的迁移批次、每条 slot 的 D 壳资格 / 写内存 / 返回通道。
6. **其余形状**：div/idiv 31、D-D canonical 12、atomic 4、host hook 2、S5/B resume 1、segment 1、cmpxchg 1、packed 1、SSE 1、intrinsic 1（root 读数）；全分量可能更多。每类都可能要 ABI/发射器修订；`<待核>`。
7. **split / 22 MiB budget**：当前余量 1.69 MB；全 D（U 仍并存）按粗估必然超；final all-D 大小未知。若需调 split 或 cap，是父级裁决，不能静默改（目标单要求测后再定）。`<待核>`。
8. **OFF / fallback 退役时序**：目标要删 OFF 默认与 kind；但当前测试 / 生产者 fallback 依赖 OFF（如 `gdi` / `lift_shim_outcome` 等）。需要明确 C3 时 OFF 删除与测试改写的批面；中间态可不构建（用户接受），但最终要 coherent。
9. **生产者 route 空白**：DDraw / mesh / winmm 现在没有 AOT route（boot/SAVE 不触发）；仅改 shim 或 fake-seam 测试不能证明真触发。必须补 route / 合成夹具，成本 `<待核>`。
10. **dshow 的 COM / ECX**：`invokeGuest` 旧路 `callee_ecx=this_ea`；`callGuestSync` 没有 `callee_ecx`。已核样例是 COM `__stdcall`（this 在栈第 0 参），但需逐个 EA 确认 prologue 不读 ECX / 是否存在 thiscall 槽；若需要，必须改 helper（ABI 变更允许，但要设计）。`<待核>`。
11. **winmm 第二上下文 / SEH**：`pumpSeh` 仍扫 `kContinuationEa`；同步帧后须改登记边界；`kTimerCallbackReturnEa` 固定帧 / `pumpContinuation` 需删；真正的 `timeSetEvent` arm route 不存在（当前 boot/SAVE `定时器回调=0`）。`<待核>`，最后做。
12. **locale 旧状态机 / 测试**：`GuestCallbackState` / `lift!__guest_callback_return` 与 `tests/lift_shim_outcome.cpp` 旧断言；目标态删状态机时测试要随之改；`EnumSystemLocalesA` 的 `kTakeControlImports` 条目要删。
13. **同步 SEH / 嵌套 sync**：`REQ-01M9V0ENYTWBNYF4HTQW875CNJ` 仍 open（sync 回调内 SEH / 嵌套帧保留）；producer 迁移到 sync 时可能触及（尤其 dshow / winmm），不能假定已解决。
14. **开发工作树冲突**：分析期间 dev 有未提交的 `tests/sync_call.cpp`（及早期瞬时的 aot/seh 文件）改动；实施前必须收口 / 交错，避免同一文件面冲突。
15. **dshow EA 列表完整性**：42 个是静态 vtable 并集（示例对象）；运行时是否还有其它 vtable 实例 / 对象 EA 需逐 vtable 枚举 / 运行期 trace；不能只用 19 个调用点或 42 个清单当全集。`<待核>`。

### 6.2 父级需裁决点

1. **目标范围**：确认“全 D”= **所有 8,331 生成分量**（推荐；否则 49 个回调 EA 不覆盖），还是只 closure-root 分量（只能通过 A/B 让回调 EA D，与 2026-12-16 裁决冲突）。
2. **路由选择确认**：确认 **放弃 A（扩 closure 根）与 B（扩选择/额外 D 入口）**；不把回调 EA 加入 `aot/closure.txt`；不新建 callback 专用选择文件。仅允许只读 D 覆盖探测。
3. **soft-root / 多入口模型**：是否要求把 soft-root 分量折叠到 guest 函数 / function-only（S4）？若是，D body 要允许什么 entry？若否，是否接受“当前 soft-root 分量各自成为单入口 D 分量”（仍是既有切分）？
4. **非 root entry 的去向**：C1 必须先回答；如果父级希望把这条也纳入目标单，需要新增 / 改需求。
5. **C2 的先后**：x87 vs S5 / 全部槽 vs 小类；是否允许中间态不构建（用户已原则接受，但需明确这是允许的）；是否先做全分量探测再加诊断模式。
6. **P 单元时序 / route**：DDraw / mesh / winmm 的 route 由谁补；producer 同步是否在 C3 前先落（ON 下预期响亮停，是否接受）；locale / dshow 先做是否合适。
7. **OFF 退役**：C3 是否同时删 OFF 默认与相关 fallback / 测试；`kTakeControlImports` / `GuestCallbackState` / `GuestCallStack` 何时删。
8. **split / cap**：若 final all-D 超 22 MiB，是否调 split / cap（需新裁决；不要静默扩 cap）。
9. **dshow / winmm helper ABI**：若 dshow 有 thiscall/ECX 需求或 winmm SEH 需要改 `callGuestSync` 形状，是否允许作为 C 的一部分（用户已接受破坏性，但需明确设计）。
10. **dev 工作树并发**：确认当前 dev 未提交改动（sync_call 等）与回调 / 全 D 单元如何错开或收口。

### 6.3 待核清单（汇总，均未测）

- 全分量 skip 直方图与 49 个回调 EA 逐 EA skip 原因（after U1/U2）。
- 每个回调 EA 是否有 x87 / div / S5 / other 门；42 个 dshow EA 的实际运行期集合与 prologue 形状。
- 全 D final 的 IR bytes / max-part；是否超 22 MiB；若超的 split / cap 方案。
- 目标态 C3 后 boot/SAVE 的 sync-call 精确增量（locale 2 + dshow 步骤未知）；DDraw/mesh/winmm route 触发数。
- x87 / S5 / div / D-D / 小类的实现成本与设计（本设计未做 ABI 方案）。
- 当前 dev 未提交改动与目标单元的冲突面。

---

## 附：本报告引用的关键证据路径

- 需求：`data/requirements/01M9TFPYF0ES3MT2QVAFP43GHA.md`、`01M9TJXABC4XETHZWK6X9H229J.md`、`01M9SD822EK0PFE2X08YWET57S.md`、`01M9R2K0TRR800XA2K0HMDYM10.md`、`01M9R2KAWEN3VTFCGQVV3RPWQZ.md`、`01M9TDEF4TFXSVFTRVEMNKVMTM.md`。
- 文档：`docs/03-emulator/v13/s4b/rest-producers.md`、`docs/03-emulator/v13/cb-migration/plan.md`、`docs/03-emulator/v13/u1-fsgs/impl.md`、`docs/03-emulator/v13/u2-font/impl.md`、`docs/03-emulator/v13/unsplit/design.md`、`docs/03-emulator/v13/v13-full/plan.md`、`docs/03-emulator/aot-function-abi-design.md` §13。
- 日志 / 产物：`docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log`、`on-boot240.log`、`on-save10-excerpt.txt`；`.tmp/v13-u1/on-aot/lift_aot.part00.ll`；`.tmp/v13-u2/impl/on-save10.log`（完整大日志，gitignored）。
- 生成物：`apps/emulator-lift/aot/closure.txt`；`apps/emulator-lift/out/aot/lift_table.inc`（当前 OFF）；`.tmp/v13-wndproc/roots-1332.txt`（当前 ON 选择集）。
- 源码：`apps/emulator-lift/src/gen/lift_gen_emit.cpp`（`FnEmit`、`emitProtoSupport`、`emitProtoWrapper`、`dabi_`/`has_old_body_`/`@lookup_entry`）、`src/gen/lift_gen.cpp`（`--proto-dabi*`）、`src/gen/closure_build.cpp`（`--prune`/`--keep-manual`）、`src/gen/lift_iat.{h,cpp}`（`shimShellMigrated` / `kTakeControlImports`）、producer 文件（`ddraw.cpp`、`gdi32_font.cpp`、`user32_window.cpp`、`kernel32_string.cpp`、`dshow/guest_invoke.cpp`、`dshow/graph.cpp`、`d3dx9_mesh.cpp`、`aot/aot_winmm.cpp`、`win32-obj/winmm_context.cpp`）。

（本设计未运行生成 / 构建 / 测试，未落任何产品改动；仅写入本文件。）
