# 设计复审：v13 Route C · C1 目标入口模型

> 状态（2026-12-16 入库）：针对 `design.md` 的只读复审；结论 GO-with-fixes；C1a 可开始，C1b 待测量与用户裁决；尚未实现。

- 复审对象：`.tmp/v13-c1/design.md`（2026-12-16）
- 基线：main/dev HEAD `442cf245`；只读复审；未改产品代码 / docs / requirements / corpus / saves；未构建 / 未跑生成器 / 未跑测试 / 未 commit。
- 方法：读设计、T0 报告、cb-target 设计/复审、ABI 设计、当前生成器与 host 代码；对当前 `lift_table.inc` 做了只读逐行统计。
- **结论：GO-with-fixes**。C1a（先测量）方向 GO；C1b 在 C1a 结果与父级/用户裁决前**不要开工**（至少 promotion 策略、4 U 例外的 168-entry 范围、SEH/动态外部门的处理需要先定）。

---

## 一、结论与理由

1. **Host D 边界入口的方向正确**。`@lift_d_<root>(ptr cpu, ptr mem, i32 ea) -> i32` 就是旧 wrapper 的 root 分支（`lift_gen_emit.cpp:10947-11082`）去掉 `@lift_enter→@lookup_entry` 冗余查询后的最小 host adapter；它与 `LiftFn`（`lift_abi.h:420`）同签名，不改 `aot_run` / `aot_winmm` / feeder 的调用约定。它不是“额外 D 入口”：只调用 generic D thunk `@g_<root>`，每 D 分量仍只有 root 一个 host 入口。**但设计里的 BAIL 返回值公式写错了（M1），且动态路径的适配远不止 lookup（M2）。**
2. **Entry 缩表的算术在当前模型下成立**：8,331 分量 − 4 个 U 例外 = 8,327 个 D root；4 个 U 例外组件共 168 entries（4 root + 164 非 root）；目标表行 = 8,327 + 168 = **8,495 + N**。本轮只读统计与 T0 一致。5,506 是 ABI 设计的 function-only/10-entry 目标口径，**不适用于当前 8,331 分量模型**，这一点设计判断正确。
3. **但“8,495 闭合”在 C1a 之前不能承诺**。设计自己承认静态跨分量非 root 目标存在；然而它引用的 `candidates-uref=225` 既不是 distinct EA 数，也不是“非 root”数（M3）。全分量口径、静态 call 目标、混合跳表本地 case、动态/SEH/callback/sync 落点都没有测。必须先 C1a。
4. **“把外部可达非 root 提升为组件 root”是重大政策选择，不能由设计默认推荐后直接实施**。它不改 `closure.txt`，也不制造多入口 D 体，技术上自洽；但它会在 guest 函数内部新增 root（新增切分），与 `REQ-01M9TDEF…:14,29` 的“不切碎 / 不要多入口 D 体”及 T0 已批准的“soft-root 折叠暂缓、接受当前分量级模型”（`REQ-01M9XJX…:26`）存在直接张力；它还改变 `FUNCTIONS`、分量集合、C2 覆盖基线。**这是必须由父级/用户明确裁决的点，且应在 C1a 给出 N 之后裁决。**
5. **4 个 U 例外保留为整个组件（168 entries）是比 ABI 设计“4 U 函数 / 10 entry”更宽的例外**（`aot-function-abi-design.md:2198-2201`）。它与“暂缓拆混合分量”一致，但仍是放大的 U 足迹：164 个非 root 表行继续保留。必须在需求层明确写成“4 组件级 U 例外”，否则目标单“无 U 体 / 无 kind / 每函数 ABI 唯一”（`REQ-01M9TJX…:11-17,37-39`）字面不成立（M6）。
6. **当前 v13 的 SEH 是 host-pumped，不是 ABI 设计的 in-frame `@seh_pump` + BAIL 逐帧匹配**。设计把“SEH 落点可由活动 D 帧的 BAIL 匹配承担”当作缩表机制（design `:149`、`:389`）不成立；至少必须逐 EA 测/补（M4）。已知的 `0x4BB51C` 恰好已经在 U-hook 例外组件 `0x4BA890` 里（本轮核对到表行），这是例外策略的功劳，不是 BAIL 的功劳。
7. **C1a 不是字面意义上的只读**：T0 探针只报总 entry/skip，且在 tail 分析前返回（`lift_gen_emit.cpp:11810-11818`）；origin 直方图、外部门户分类、N、what-if promotion 都需要新增诊断代码（以及可能的运行 trace）。应改称“diagnostic-only 测量实现”，并明确它允许改探针代码但不得改产品选择/默认产物（M7）。

---

## 二、已核事实（file:line / 读数）

### A. 当前形状与计数（本轮只读统计）

- dev 当前 pin：`ROOTS 1332 / ENTRIES 34161 / FUNCTIONS 8331`（`E:\Projects\amayui-re-dev\apps\emulator-lift\out\aot\lift_pin.h:12-14`）；T0 同样给出 34,161 / 25,830 / 5,311 / max 242（`t0.md:16,280-287`）。
- 对当前 shape 表（`.tmp/v13-s4b/on-repro/lift_table.inc` 与 dev `out/aot/lift_table.inc`，行数一致）逐行统计：**34,161 行 / 8,331 个 `lift_cc_<root>` 分量 / 5,311 个多 entry 分量 / max 242（root 4B0833）**；4 个 U 例外组件的 entries 分别为 **5 / 3 / 17 / 143 = 168**；164 个非 root。
- 4 个例外组件的具体表行（dev 当前 `out` 表也一致）：`0x004BA718u → lift_cc_4BA6B0`、`0x004BAA33u → lift_cc_4BA890`、`0x004BB412u → lift_cc_4BA890`、`0x004BB51Cu → lift_cc_4BA890`。**这三条 host 入口/SEH 落点目前是被 U-hook 例外组件接住的，不是 BAIL 机制。**
- 8,495+N 的算式正确；N_promoted 是**额外新增 root 数**，不计入 168 个 U entry，也不改变 U 例外组件的 entry 数（除非另行拆例外组件）。
- `<假设/待核>` 8,331 已经包含生成器内部的 promotion root（`partitionComponents` 的 `root_set` 含 `promoted`，`lift_gen.cpp:2507-2513`；未覆盖入口/冲突都会触发 promotion，`:2599-2647`、`:2658-2681`）。本轮没有拆分 closure/soft/promotion 的精确细账，不能把 8,331 写成纯 closure+soft。

### B. Host 入口 / wrapper / thunk / 表

- `LiftFn = uint32_t (*)(void* cpu, uint8_t* mem, uint32_t ea)`（`lift_abi.h:420`）；`lift_table.inc` 在 `aot_dispatch.cpp:57-67` 展开成函数声明 + `{ea, &fn}`；哈希查找返回 `LiftFn`。所有 host 循环调用同签名：`aot_run.cpp:1170,1209`、`aot_winmm.cpp:253,265`、`aot_feeder.cpp:75-89`。
- 旧 wrapper（D 分量）：`lift_gen_emit.cpp:10947-11082`。`pd_go` 走 `@lift_proto_host` → 9 槽 cpu→canonical（`:10972-10981`）→ `ret_ea = load [mem + cpu.esp]`（`:10982-10991`）→ `@lift_enter`（`:10992`）→：
  - status 0：写回 9 槽 + canonical.eip，`ret canonical.eip`（`:11045-11062`）；
  - HANDOFF：写回 9 槽 + eip，`ret detail`（`:11002-11017`）；
  - BAIL：写回 9 槽 + eip，**`ret st & 0x7fffffff`**（`:11038-11040`）；
  - 其它 / 停机：写回，`ret -2`（`:11063-11080`）。
  `has_old_body_` 时非 root 走 `pd_old → @lift_old_<root>`（`:10959-10964,2157`）。
- `@g_<root>` generic thunk：live-in 从 canonical 装载、调 specialized `@g_<root>_s`、status 0 写 live-out 回 canonical（`:10882-10945`）。D 体 `dabiCommitAndReturn` 对 status 0 只写 canonical.eip（`:10789-10855`），BAIL/HALT 写完整 `%full_out`。
- 所以设计 §1 的 root 路径（9 槽同步 / ret_ea / status 映射 / live-in/out）与现 wrapper 的 root 分支等价；`@lift_d` 直接调 `@g_<root>` 可行。**但设计 `:117` 的 `return detail & 0x7fffffff` 与现 `:11039-11040` 的 `st & 0x7fffffff` 不一致（M1）。**
- `@lookup_entry` 当前只遍历 `proto_dabi_eas`，kind 0 / miss -1（`:10369-10385`）；`@lift_enter` 调用它并按 kind switch（`:10388-10408`）。`@lift_call_guest_sync` 用 `kind == 0` 作入口判据（`:10469-10478`），否则 `lift_proto_sync_not_dabi` 响亮停（`:10500-10506`）。
- `writeAotTable` 实际遍历的是 **`components[].entries`**（`lift_gen.cpp:3487-3521`），不是 `dispatch_entries` 集合；`dispatch_entries = all_entries ∪ jump_table.added` 另记（`:2693-2699`）。设计已提到要改表，但实现面必须包含 writer 的遍历源，否则会继续写出非 root 行。
- `aot_host.cpp:612,726` 也调 `lookup`，但其用途只是 WndProc 是否在表的诊断；不是新 host 调用约定。

### C. 当前 SEH / dynamic / host 落点

- 当前生成物没有 in-frame `@seh_pump`（生成器里找不到该调用；只有同步续接的 `kSehDispatchEa` 识别，`lift_gen_emit.cpp:10594-10618`）；SEH 由 host 泵推进：`aot_run.cpp:222-269,989-999`，`core/seh.cpp:441-551`。泵把 `eip` 改到 handler / Transfer 落点，再交回主循环按 EA 派发。
- shim shell 的 status 3（SEH-pending）在 D 体里被翻成 HANDOFF `{0x40000000, next}`（`lift_gen_emit.cpp:5960-5972`），不是 in-frame 泵；所以 shell 的 SEH 路径仍依赖 host 派发落点。
- `@lift_call_guest`（D→U）当前把 `next != ret_ea` 的一切（含 BAIL/SEH/halt/任意 EA）都折叠成 `kProtoHandoff`（`lift_abi.cpp:1215-1238`），不做逐帧匹配。
- 当前 D 体动态 call（`:5831-5866`）和动态 jmp（`:6354-6382`，devirt default 也是）走 HANDOFF，交给 host 主循环；host 循环**先判 shim 桩页**再查表（`aot_run.cpp:1039-1041`，feeder/winmm 同形）。U 路径的 `lift_dyn` 在表 miss 时**原样返回 target**，正是让 shim 桩 EA 由 host 处理（`lift_abi.cpp:829-841`）。
- `lift_proto_step`（同步调用 HANDOFF 续接，`lift_gen_emit.cpp:10611-10637` → `lift_abi.cpp:1134-1203`）通过 `liftDynLookup` 查表并派发；mode 1 miss 返回 `kProtoNotDispatched`，后续 `lift_proto_sync_lost` 响亮停。**它不是“无落点”的普通 helper：任何非 root target 都会在缩表后 miss。**
- `GuestCallStack::start` 把 `cpu.eip` 设为回调 `fn`（`core/guest_call.cpp:50-66`）；当前 51 个已知回调 EA 都是分量 root（T0 §5），但这是当前静态/引擎值集合，不是运行期全集。

### D. Entry 来源 / 尾转移 / 跳表

- `comp.entries` 来源确实包括 root、call return（`lift_gen.cpp:2555-2561`）、D21 jump-table added（`:2605-2629`）、`foldJumpTableCaseRoots` 合并进来的条目（`:2752-2800`）。被并分量自己的 call return / D21 entries 也会随 `entries` 合并进来，所以 **origin 不是互斥四分类**；C1a 直方图需规定优先级并报告重叠。
- `ProtoTailKind::URef` 的判据是：不是 `proto_dabi_eas`（当前 D 选择集），但在 `gpr_entries` 且 `owner != 0`（`:2084-2098`）。因此 URef 包括“未在当前 D 选择集里的分量 root”（尤其大量 soft root），**不等于非 root entry**。
- `proto_tail_candidates_*` 按**站点**累加（`:11531-11578`），不是 distinct target EA；225 是当前 ON 1,003 D-root 选择下的站点数（T0 日志 `on-build-aot-generated-cli.log:472`）。历史读数 79→89→178→225 随 selection/specialized 变化（`docs/03-emulator/v13/unsplit/report.md:220`、`split8/impl.md:68` 等），进一步说明它不是非 root 目标数。
- D21 的本地 case 并非自动都可 devirt：`protoDevirtCases` 要求表里**所有** item 都在 `comp_.blocks` 且 `localBlockEdge`（`:5039-5049`）；否则该 site 根本不发 switch。`:6410-6415` 的 switch 只覆盖全 local 的表；混合表/未 devirt 表的本地非 root case 仍会在 dynamic default/lookup 里要入口。D21 entries 在缩表后没有表行时，这里是一个遗漏面（M5）。
- 本地块判定 `localBlockEdge` 本来就只要求块在本分量（`:5030-5037`），所以 call-return / D21 块在 D 体内**本来就已经是本地标签**；真正需要新增的是“外部 host/dynamic 不再能进入它们”和“非本地返回能在帧内接住”，不是把它们从本地 CFG 里再找出来。

### E. 需求 / ABI 设计依据

- 目标单：`REQ-01M9TJXABC4XETHZWK6X9H229J:11-17`（无 U 体 / 无 `lift_cc_` / 无 kind / 每函数 ABI 唯一 / 清脚手架）；`:37-39` 收口判据；`:54-58` 后裁保留 `kind` 入口判据 / `lift_entry_miss` / `lift_proto_sync_not_dabi` 诊断。
- 不切碎裁决：`REQ-01M9TDEF4TFXSVFTRVEMNKVMTM:14`“不切碎；也不要多入口 D 体”；`:29`“本次不做严格 function-only / entry-only”；`:42` 未做项。
- T0 已批准 scope：`REQ-01M9XJXHENR046WZCJRR68VP2V:24-27`“保留 4 个 U 函数；entry 缩表纳入；soft-root 折叠暂缓（接受当前分量级模型）；保留诊断（kind/miss 点名 EA）”。
- ABI 设计：5,506 = 5,496 IDA 函数起点 + 2 hooks + 2 SEH roots + 6 SEH 内部 entry（`aot-function-abi-design.md:2044-2054`）；目标 4 个 U 函数 / 10 entry，且当前 4 个混合分量 168 entry 需切分（`:2198-2201`）；`0x4BB51C` 在该设计里不进表（`:2066-2067`），但那依赖其 in-frame `@seh_pump` + BAIL 形态，当前 v13 未实现。
- T0 全分量：eligible=6,839 / skipped=1,492；扣除 2 个 U-seh eligible、2 个 U-hook skipped ⇒ 目标 D 口径 6,837 / 1,490（`t0.md:14,163-165`）；4 例外 eligibility/entry 见 `t0.md:264-273`。

### F. 假设 / `<待核>`（不是本轮已核事实）

- 全分量 D 选择下 `candidates-uref` 的站点数、distinct EA 数、其中 root / non-root 的拆分；静态 call（非 jmp/jcc/fallthrough）到非 root entry 的站点；均为 `<待核>`。
- `N_promoted` 的最终不动点（含 promotion 引起的二次冲突/收敛）及 promotion 后的 8,331+N / C2 skip 直方图变化：`<待核>`。
- 动态/SEH/callback 运行期全集：当前只有静态已知集合与历史日志，缺一次系统性 trace；handler EA 来自运行期异常链，静态不可全枚举。
- 全分量 D（含 4 例外）最终 IR / part0 support / max-part 与 22 MiB cap：`<待核>`；T0 未发射。
- 当前生成器 promotion root 的精确数量与 closure/soft/promotion 细账：`<待核>`（本轮只核到代码机制，不核到计数）。
- 4 例外 `@lookup_entry` kind 1 同步路径是否会被任何 `callGuestSync` 调用者命中：`<待核>`。

---

## 三、设计问题 / 必须修 / 建议修

### 必须修（M）

**M1 · Host D 入口的 BAIL 返回值写错（行为级 bug）**
- 设计 `:117` 写“status < 0 (BAIL) → return `detail & 0x7fffffff`”。当前 wrapper 对 BAIL 返回的是 **`st & 0x7fffffff`**（`lift_gen_emit.cpp:11038-11040`），而 D body 的 BAIL `detail` 恒为 0（`dabiCommitAndReturn` 只把 target 放进 status 高位置）。按设计字面实现会把所有 BAIL 的 next EA 变成 0。
- 修法：contract 改成 `return status & 0x7fffffff`，并把它写成纯测试断言（0 / HANDOFF / BAIL / halt 四支都测）。其余 9 槽、ret_ea、eip、status 0 返回 canonical.eip 的映射与现 wrapper 一致，可保留。
- 另：`%ea != root` 的 guard（`:109`）建议明确是 `llvm.trap` 还是点名 loud stop；不管选哪个都要在生成物守卫里证明 normal D 不会触发。

**M2 · 动态 call/jmp 的 in-frame ladder 漏了 shim 桩 / import thunk / host 目标类；`musttail` 形状也不成立**
- 当前动态 call/jmp 通过 HANDOFF 让 host 处理 shim 桩 EA（`aot_run.cpp:1039-1041`）；U 路径 `lift_dyn` 的表 miss 正是为了把这个 target 交回 host（`lift_abi.cpp:829-841`）。设计 `:156`、`:148` 把动态路径改成 `@lookup_entry(target)`，miss 就响亮停；但 `@lookup_entry` 只覆盖 D root / 例外 entry，**没有 shim 桩 EA**。这会打断 `jmp [IAT]`、`call reg`（寄存器里的 API 指针）等现有常见形态。
- 动态 ladder 必须显式列出：D root（`@g_<t>`）、U 例外 entry（U helper）、shim 桩（`@lift_proto_in_stub_page` / `@lift_proto_shim_stub` 或保持 HANDOFF）、未知/非 root（响亮停并点名 EA）。import thunk 是否在表里也要归到某一类并测。
- `@g_<root>` 返回 `%GuestRet`，specialized 返回 `%g_<root>_out`；设计说的“`musttail`/`tail` 直接调 D 泛型 thunk”在需要把结果重装成 caller 的 `%g_out` 时不成立。应写成“先 `syncBeforeHostCall()` 物化 9 槽 → 调用 thunk → 重装 %g_out/状态”，或者说明改用哪一条不涨宿主栈的 adapter；不能把返回类型不同的调用写成 musttail。
- 动态 call 的 `ret_ea` / 返回地址压栈 / canonical 提交也要在目标形状里写清楚；当前 `syncBeforeHostCall()` 只写 9 槽不写 eip（`:3021-3042`），与“eip=target 的 HANDOFF”不是同一条路径。
- 缺的 existing guard：`tools/test/dabi-jmp-handoff.test.mjs` 等只测 HANDOFF 形状；改成 lookup 后要同时覆盖 shim 桩路径与真实 D root 路径，不能只改断言。

**M3 · 外部非 root 的 promotion 政策不能默认成立；225 的解读不成立；C1a 必须重新定义 N**
- `candidates-uref=225` 是**站点数**（`:11531-11578`），不是 distinct EA，也不是“非 root 目标数”；URef 的判据是“在 `gpr_entries` 但不在当前 D 选择集”（`:2084-2098`），包含大量尚未被选中的分量 **root**（soft root）。设计 `:22`/`:48`/`:147` 把它说成“当前有静态跨分量非 root 目标”欠证据。
- C1a 应在 **all-component D 选择（`proto_dabi_eas` = 所有 D root，排除 4 例外）** 下重算：`candidates-droot`/`candidates-uref` 的站点与 distinct target；把每个 URef target 按 `target == owner`（root）/ `target != owner`（non-root entry）/ 例外 entry 分类；按 edge 类型分 `call` / `jmp` / `jcc` / fallthrough；补上**静态 call 目标**（现有 tail 统计不含 call）、混合跳表 case、SEH/动态/host 集。
- promotion 不是当前已批准 scope 的自然结论：它不改 `closure.txt`、不制造多入口 D 体，但会**在 guest 函数内新增 root（新增切碎）**，与 `REQ-01M9TDEF…:14,29`、T0 `:26` 的“接受当前分量级模型”冲突；同时改变 `FUNCTIONS`、C2 覆盖基线与 D eligibility。**promotion 策略是必须由父级/用户裁决的事项（结论 4）**；C1a 提供 N 与分类之后才能裁决。若拒绝 promotion 且 N>0，当前约束下没有合规的“只剩部分表行”选项：必须 S4（已延后）、扩大 U 例外（改动 4 例外政策），或接受目标不闭合（响亮停）；不能靠临时兼容/选择 workaround。
- 如果裁决允许 promotion：实现必须把外部 target 作为 **partition 的 root seed**（进入 `root_set`，与现有 promoted 同路），重跑收敛，而不是在 fold/table 之后补 root；最终 N 可能大于静态 distinct 数（promotion 会引发新的冲突/uncovered）。随后重新跑 all-D probe、重钉 `FUNCTIONS`/`ENTRIES`、重算 C2 skip 直方图。

**M4 · SEH / BAIL / U 例外桥的状态契约不完整；设计高估了 BAIL 匹配的覆盖面**
- 当前 v13 没有 in-frame `@seh_pump`；SEH 由 host 泵，泵后的 handler/Transfer 落点要靠 **主循环派发表** 进入（`aot_run.cpp:989-999`）。所以设计 `:149`“其他 SEH 落点必须是 D root，或在活动 D 帧里被 BAIL 匹配”在现状下不能同时成立：BAIL 逐帧匹配是旧 ABI 的同步 SEH 形态（ABI 设计 `§4.4`，依赖 `@seh_pump`），当前生成物不存在该调用；shell 的 status 3 还明确被翻成 HANDOFF（`:5960-5972`）。
- 已知 `0x4BB51C`（Quit 续延）当前是 `4BA890` 的 entry（表行已核），被例外策略保留；**不要把它当作“BAIL 匹配已覆盖”的证据**。其他 SEH handler/Transfer EA 必须 C1a 列出；运行期 handler EA 来自异常链，静态不可全枚举，需要 trace 或显式风险接受。
- D→U / U→D 的 status 契约必须写完：
  - `lift_call_guest` 当前把任何 `next != ret_ea` 折叠为 HANDOFF（`lift_abi.cpp:1215-1238`）；若 D→U 调用下方 D 帧返回 BAIL 到祖先 resume，必须让 helper 保留 `BAIL|target`（或定义等价的逐帧路径），否则 D 调用点的 BAIL 匹配永远收不到。
  - U→D 改走 `@lift_d_<root>` 后返回的是 i32 next（wrapper 映射后的 EA），不是 `%GuestRet`；U 体只做 `%r == resume` 检查，不能做 D 帧的 BAIL 匹配。U 体逃逸到非 root D entry 时仍是 host miss；需要明确政策（promote / 例外 / 响亮停）和测试。
  - `lift_proto_step` / `@lift_call_guest_sync` 的 HANDOFF 续接目标要在缩表后仍是 root/例外；否则同步调用链会走 `lift_proto_sync_lost`（`lift_gen_emit.cpp:10666-10686`、`lift_abi.cpp:1603-1625`）。设计把它列为 `<待核>`，必须提升为 C1a/C1b 的硬前置项。

**M5 · 跳表/计算跳转的本地非 root case 没有处置**
- D21 添加的 entries 与 fold 合并的 entries 都是本分量 local block，缩表后应继续作为本地标签；但 `protoDevirtCases` 只在**全部表项都 local** 时发 switch（`:5039-5049`），混合表（部分 local、部分真函数入口）以及未识别/未 devirt 的表会走 dynamic HANDOFF。缩表后如果 default/dynamic target 命中这些 local non-root case，`@lookup_entry` 会 miss、响亮停；当前表行则能让它跑。
- 设计 `:146` 的“devirt switch 覆盖本地 case；default 改 lookup”假定所有本地 case 都被 switch 覆盖；这是不对的。C1a 必须统计：D21/folded 的 entry 中哪些没有被某个已发射 switch 覆盖、哪些会被动态落点命中；C1b 决定用本地 case 分发（是否算新 entry 机制需父级确认）还是 promotion/fail。

**M6 · 4 个 U 例外的真相是“4 个混合组件 / 168 entries”，不是 ABI 设计的“4 个 U 函数 / 10 entries”**
- 本轮核实 168 = 5+3+17+143；4 个 owner 是混合分量（`t0.md:264-273`、`aot-function-abi-design.md:2198-2201`）。保留整组件 U 意味着 164 个非 root entry 继续 host 可派发，且这些 U 体里包含当前可 D 的代码；这是**组件级例外**。要与用户已批准的“4 个 U 函数”区分，并在需求中写成“4 个组件 / 168 entry 的显式例外（混合分量拆分延后）”，否则目标单“无 U / 无 kind / 每函数 ABI 唯一”的审计会红。
- 相关配套：C2 覆盖直方图必须把 4 个组件（包括 2 个 D-eligible 的 U-seh、2 个 host-hook skip 的 U-hook）从“应 D 化”计数中剔除；`--proto-dabi*` 选择/探针不得把例外再选成 D；`@lookup_entry` kind 1 只覆盖例外 entries；`@lift_call_guest_sync` 对这些 entry 的 kind!=0 会响亮停（要确认没有 sync caller 命中）。
- 若以后把 0x4BA890 拆小，`0x4BB412`、`0x4BB51C`、`0x4BA718`、`0x4BAA33` 这些现在被例外接住的 host/SEH 落点要重新归位；这是混合分量拆分的隐藏依赖，设计应记录。

**M7 · C1a 不是只读；C1b 拆分/依赖与表 writer/诊断面需要补**
- C1a：T0 探针在 `emitBodies` 分类后直接返回，**不跑 SCC/tail/support/body**（`lift_gen_emit.cpp:11810-11818`），报告也只有 entry 总数、skip 直方图、per-root eligibility（`lift_gen.cpp:4420-4449`）。origin 直方图/外部 target/N 需要新增诊断代码（`PartitionResult`/probe 侧记录 origin，运行 tail 分析并分类），可能还需一次运行 trace（boot-240 / SAVE10 或临时 instrumented run）来覆盖动态/SEH/callback 落点。**应把 C1a 写成 diagnostic-only 实现单元**，并要求默认产物字节一致（像 T0 的 golden check），报告落 main 的 docs（不能只留 `.tmp`，因为 C3 可能删 `--proto-dabi*`）。
- C1b：`C1b-2`（host entry/表缩表）与 `C1b-3`（控制流内化）必须作为一个评审批次实现/审查；单独落 C1b-2 是可运行但必然 miss 的形状（设计 `:305` 自己承认）。C1b 在 C2 覆盖 1,490 个非例外 skip 之前**不能生成最终产品 IR / 不能 boot**；“源级可编译”与“生成器能跑出产物”要分开写。
- C1b-1 把 lookup/表口径改成“全部 D root + 例外 entries”，但此时非例外 D 体尚未在 C2 下全量可发射；需要明确这是目标切换批次的一部分，不能声称一个独立可用的中间档。
- 实现面遗漏：`writeAotTable` 遍历 `components[].entries`（`lift_gen.cpp:3487-3521`），不是 `dispatch_entries`；`--verify-split` / `tests/cmake/lift_aot_split.cmake` 的符号集与表解析也要按 `@lift_d_` / `@u_` 并集更新；`emitProtoSupport` 的 `%g_*` 类型/lookup switch 需要覆盖所有 D root 与例外 entry（`:10340-10385`）；split 扫描要为 `@u_` 在 support/lookup 的跨份引用发 declare；`@lookup_entry` 的 kind0（`@g_`）与 kind1（`@u_`）函数签名不同，所有读取 `%LiftEntry.fn` 的调用点必须按 kind 分开调用，不能只换符号名。
- 诊断：`lift_entry_miss` 当前只返回 `{1, target}` 并把 `stop_why` 设成不含 EA 的固定文本（`lift_abi.cpp:1869-1876`）；wrapper 的 halt 分支返回 -2、丢弃 detail（`:11063-11080`），host 打印的 `ea` 是当前 dispatch 的 root，不是 miss target。若目标路径用 `lift_entry_miss` 做动态 lookup miss，“点名 EA”必须另做（例如让 stop_why 点名 target，或走 host miss 路径）并加合成 fixture；不要把现状写成已满足。
- host caller 清单也要补：`aot_host.cpp:612,726` 的 table 查询是诊断；`GuestCallStack::start` 的旧回调入口（`core/guest_call.cpp:50-66`）与 `lift_dyn`/`lift_proto_step`（`lift_abi.cpp:816-856,1134-1203`）都是靠当前“非 root 也是表行”工作；目标态要逐条归到 root/例外/宿主处理或响亮停。

### 建议修（S）

- **S1 · 术语/证据**：统一“分量 root / entry / host 派发表行”三个词；URef 统计明确为站点数；5,506 的“不适用”写入 ABI 设计或目标单的注记，避免后人再拿它当当前 gate。
- **S2 · Origin 统计**：C1a 的 origin 直方图要报告重叠（folded 分量的 call return / D21 entries、promotion roots），不能把 34,161 简单分成互斥四类；建议按 precedence 分层并附“root ∩ call-return”等重叠数。
- **S3 · 测试分级**：设计把“读取生成物 / out 的测试”统称 pure 不准确；按 AGENTS §12.4 / 测试注册位置把它们分到 generated/asset 档；只把读取源码文本/纯生成器 fixture 的放 pure。boot/SAVE/`--verify-split`/`--verify-ir-target`/`--verify-host-hook` 属 ON/产物档，必须在 C2 后跑。`lift-ud-gate`（`tools/test/lift-ud-gate.test.mjs`）必须改写为新不变量，不能删了了事；`du-call`、`tail-handoff`、`dabi-jmp-handoff` 同样要改形状断言。
- **S4 · 新增守卫**：不为“读数/诊断统计”加 mutation；只有“改了就是静默的用户可见错误”才加。建议重点更新现有 shape guards，并补一条 **generator-level 表行不变量**（每个 D 分量只有 root 可入表；每例外 entry 可入表；表行函数集合 = 分片 define 集合）的 pure 检查（若已有 split guard 能覆盖则合并）。再加一个合成 miss 的 EA 点名测试（见 M7）。
- **S5 · 实现顺序建议**：C1a → 父级/用户裁决（promotion、168 entry 例外、需求修订）→ C1b（2+3 同批）→ C2 覆盖或与 C1b 交错做**但以 C1b 后的新组件集合重新探针** → final all-D 生成/`--verify-split`/cap → ON boot/SAVE 指纹。C2 不要先把 T0 的 8,331 直方图当最终基线投入。

---

## 四、关键决策（逐项）

1. **Host entry**：**接受** `@lift_d_<root>`（LiftFn 签名、9 槽/ret_ea/status 映射沿用旧 wrapper 的 root 分支；不新增 D body 入口，只是 host boundary adapter）。必须修 M1（BAIL 返回 status 而非 detail）和 M2（动态 ladder + 调用点状态）。它可取代 `lift_cc_<root>` 作为 D root 表符号；U 例外表符号用 `@u_<root>`。`@lift_enter` 的冗余查询可删；`@lookup_entry` 保留给 sync/dynamic/例外描述与诊断。
2. **Entry shrink**：**接受概念与当前模型下的 8,495+N 计数**。目标表 = 8,327 D 分量 root + 168 U 例外 entry（+ N 个新 root）。但“闭合”必须等 C1a 的外部目标清单；不能把 5,506 当当前 gate。不要新增 D 非 root 表行；D 非 root 只做本地标签。
3. **External non-root promotion**：**必须父级/用户裁决，设计不得默认落地**。C1a 先测 N（distinct EAs + 分类）。技术上 promotion 是当前约束下唯一不改 closure、不造多入口 D 体的收口路径，但它新增 guest 函数内切分，与“不切碎 / 接受当前分量级模型”冲突，并改变 FUNCTIONS/C2 基线。若用户不允许，必须改选 S4、扩大例外或接受不闭合（响亮停）；不能静默保留非 root 行作为“临时”。本复审认为 promotion 本身**不是**“merely changes component count”：它改变函数边界，需要明确授权。
4. **4 U exceptions**：**保留为显式例外，但当前设计是 4 组件 / 168 entry，不是 4 函数 / 10 entry**。若用户只批准了 4 个 U 函数，则本设计需要父级再确认“整组件 168 行 + 混合分量拆分延后”，并在需求中写明；否则应把混合分量拆分另立单元。C2 覆盖统计、lookup kind、表行、guard 都要按例外策略表（4 个 root）排除，不得把它们计成覆盖失败。
5. **C1a / C1b split**：**C1a 先做是对的**，但定义要改成“diagnostic-only 测量实现”（需改探针/可能需运行 trace，不改产品选择/默认产物），且先拿 N 与分类；C1b 条件 GO，等 C1a + 三项裁决（promotion、168 entry 例外、需求文本修订）后再开工。C1b-2 与 C1b-3 同一批；C1b 的最终生成/构建/boot 依赖 C2 与 cap 裁决。

---

## 五、测试 / 验证评估

### 能纯 / 不能纯

- **纯 / 生成器 fixture 档（不宜依赖 out）**：`FnEmit`/分区 probe 的合成夹具：
  - `@lift_d_<root>` 的 0/HANDOFF/BAIL/halt 映射（M1）、9 槽同步、ret_ea 取栈、eip 写回；
  - D 分量无 `@lift_old_` / `@lift_cc_` / `@lift_enter`、无 U body；`@lift_d_`/`@u_` 定义存在；
  - `@lookup_entry` kind0 D root / kind1 仅例外 entry / miss -1；`@lift_call_guest_sync` 对非 0 kind 响亮停；
  - D→U 例外走 `@u_<owner>`；U→D 走 `@lift_d_<root>`；U 体无旧 gate；
  - 动态 call/jmp：D root、U 例外 entry、shim 桩 EA、miss 四类；跳表 all-local switch / 混合表 fallback / 本地 D21 non-root target；
  - 外部非 root 静态边在生成期响亮 fail + 点名 EA（合成 fixture）；promotion-on-demand（若裁决允许）后的 root 集合/表行关系；
  - BAIL 逐帧匹配的递归/多层 fixture（D→D、D→U→D）；`lift_call_guest` 保留 BAIL 的测试。
- **生成物 / ON 档（需 C2、需生成）**：`--verify-split`、`--verify-ir-target`、`--verify-host-hook`、表/define 集合相等、pin `ENTRIES`/`FUNCTIONS` 与表行关系（不写死历史数字）；boot-240 / SAVE10 指纹；SEH/hook 具名 route（需要真实路径）；IR/max-part 与 cap。
- 设计的“pure（默认门禁）”清单里若包含 `out/aot` 读取或需 clang 的 fixture，应按 `AGENTS.md §12.4` 重新分档；不要把 boot/SAVE 当 default pure。

### 证明点 / 缺失项

- **新 host entry**：纯 fixture 测四支 status + 9 槽 + ret_ea；再加一个 `@lift_d` 与旧 wrapper root 路径输出逐位对照（可把旧 wrapper 保留为 test-only 形状或直接断言等价）。
- **entry 缩表**：表行集合 == D root ∪ 例外 entries ∪ promoted（关系断言，不写死 8,495）；D 非 root 无表行；例外 entries 全有表行；`@lookup_entry` 命中集合一致；`lift_entry_miss`/host miss 仍点名 EA。
- **无 U/旧符号**：生成物中 `@lift_cc_` / `@lift_old_` / `@lift_enter` 为 0（fixture/源码测试单独处理）；例外 `@u_` 仍存在；host hook 注入点（`0x4BA718`/`0x4BAA33`）仍在 U 例外体内。
- **诊断**：合成未知 EA 在 `@lookup_entry` / sync / dynamic 路径响亮停且**消息含 target EA**（当前 `lift_entry_miss` 不满足，见 M7）；host table miss 仍走 `aot_run.cpp:1171-1199` 点名。
- **boot/SAVE**：boot-240 `exit 0` / `stop @00498AE4` / `frames=240` / arena `108595152/108595152/21` / table misses=0；SAVE10 `exit 0` / `plugin-exit @00498AE4` / table misses=0 / 无 `[sync-call] ⛔`。`sync-call` 数不硬钉 U2 的 18/60，但要看增量与 stop=0。boot/SAVE 只能在 C2 完成且 C1b 目标形状可生成后跑；A/B 不跑（用户测量暂停）。
- **缺失的 existing tests/anchors（设计清单外）**：
  - `tests/aot_quit_exit.cpp`（Quit 端到端复现件，虽非门禁，但 SEH/0x4BB51C 路径应被记录/更新）；
  - `tests/fault_report.cpp:474-476,716-722` 的 `lift_cc_` 文本断言（设计已提到，需确认改名策略：保留文本 vs 同步改测试）；
  - `tests/lift_ir_shim.cpp` / `tests/lift_ir_proto.cpp` / `tests/ir/lift_stub.cpp` 的夹具符号（设计已提到，但它们是 test fixture 不是产品 ABI，需决定改 `@lift_d`/`@u` 还是改测试专用稳定符号；不要让“生成物 0 个旧符号”误伤 fixture 扫描）；
  - `tools/test/lift-ud-gate.test.mjs` 的旧不变量必须**改写**为“例外 U→D 走 `@lift_d_`，D 分量无 `@lift_old_`”；
  - `tools/mutate-check.mjs:3061-3076` 的 `lift-aot-ir-target-attrs` `from/to`；`closure_imm32` mutation 的 guard 测试符号；`tail-handoff.test.mjs:244-300`、`du-call.test.mjs` 的声明/调用形状；
  - `tests/cmake/lift_aot_split.cmake` 表正则与 define 集合必须按 `@lift_d_`/`@u_` 并集；
  - `data/requirements` 里 `verify:` / `repro:` 若引用这些测试名，需要 C1b 后 main 侧锚点变更清单（§14.4）。

### 新守卫是否合适

- 不建议新增“读数型”mutation；更新现有 shape guards 即可。若新增一条**静默回归守卫**，应只守“D 非 root 被写进表 / D 分量重新出现 U 旧体”这类改了会静默破坏目标形状且现有测试抓不到的性质；必须有明确失败面和 `--match` 红证明（AGENTS §5.3/§16）。C1a 的测量（origin/target 读数）不配 mutation。

---

## 六、风险 / `<待核>` / 需要父级或用户裁决

### 风险（按严重度）

1. **外部非 root 目标闭合失败（最大）**：若 C1a 得到 N>0 而用户/父级不允许 promotion、又不开 S4/扩大例外，则 8,495 的目标表不闭合；运行期会到 host miss / `lift_entry_miss`，或必须保留非 root 行（违反 no-multi-entry / no-extra-entry）。不能只靠设计措辞或“响亮停”解决——响亮停是诊断，不是可接受的目标功能。
2. **动态目标类漏掉 shim 桩/import thunk**：按设计当前文字实现会在 `jmp [IAT]` / 动态 `call reg` 等路径上响亮停；这是可触发的高频路径（见 M2）。
3. **SEH 落点被误认为由 BAIL 覆盖**：当前 v13 host-pumped SEH 的 handler/Transfer EA 必须可派发；0x4BB51C 在 4BA890 例外内只是巧合，不构成一般保证（M4）。
4. **U 例外与目标单字面冲突 / 范围被放大**：168 entry vs 4 函数 10 entry；不修订需求会在后续审计红（M6）。
5. **C1b 在 C2 未达标时不可生成 / 不可 boot**：C1b 去掉 U 旧体与非 root 行后，1,490 个非例外 skip 分量没有退路；任何“C1b 中间能跑”的说法都不成立。
6. **IR/split 预算**：全 D 需要 8,327 个 `%g_*` 类型 + 8,495 项 lookup switch 在 part0（support），当前 max-part 21,376,838 B / cap 22 MiB 是 U2 读数；最终大小未知；promotion 和 mixed 例外拆分都会改体量。超限需父级裁决 split/cap，不能静默放宽。
7. **运行期未知目标**：51 回调、42 dshow vtable 是静态/引擎值，不是运行期全集；SEH handler 来自运行期链；`GuestCallStack::start`/sync 调用者可能传非 root。目标态保留响亮停诊断，但“target 保证”只覆盖静态/已知集合；需要父级接受 residual 或做运行期 trace/验证。
8. **C1a/C1b 的测量与实现会在 dev/main 两树跨代码面**：探针、生成器、split/IR 守卫、测试、requirements 锚点；实施前确认 dev 工作树干净（当前核查两树 clean at 442cf245）并避免与 C2/并发改动撞文件。

### `<待核>`

- N（distinct 外部非 root EA + promotion 不动点）、全分量 URef 的 sites/EA 分类、静态 call 目标分类。
- D21/folded entry 中未被 devirt switch 覆盖者、混合跳表本地 case 的运行期命中。
- 所有 SEH handler/Transfer EA、host hook/plugin init、sync 回调、GuestCallStack 旧回调、U 例外返回/BAIL 落点是否都在 root/例外内。
- 全 D（含 4 例外）最终 IR 大小、part0 support / max-part、`--verify-split`。
- 4 个 U 例外的 `@lookup_entry` kind1 是否被任何 `callGuestSync`/dynamic 调用命中；是否需拆分混合分量。
- 当前 promotion root 精确数、closure/soft/promotion 详细账。
- `lift_proto_step` / `lift_proto_sync_lost` 续接目标在缩表后的集合。

### 需要父级或用户裁决

1. **Promotion 政策**：是否允许为外部可达非 root entry 增加 Component root（8,331 → 8,331+N、FUNCTIONS 变、closure.txt 不变、每分量单入口、新增 guest 函数内切分）？**这是本设计的前提性未决事项，不能由实现者默认采用。** 若不允许，是否选择 S4 / 扩大 U 例外 / 接受不闭合？C1a 先测 N。
2. **U 例外范围**：接受“4 组件 / 168 entry（混合分量拆分延后）”，还是要求“4 函数 / 10 entry”（需把 mixed-component split 纳入后续/当前范围）？并将例外写进 `REQ-01M9TJX…` 等目标单文本（当前字面“无 U / 无 kind”需修订）。
3. **需求文本修订**：4 U 例外、保留 `kind`/`lift_entry_miss`/`lift_proto_sync_not_dabi` 诊断、5,506 不适用于当前 8,331 分量模型、entry 缩表口径；由 main 侧更新 requirements / ABI design 注记。
4. **C1a 的“measurement-only”代号**：确认 C1a 可以改生成器诊断代码（probe-only，默认产物字节不变），并允许一次运行 trace（若需要）；否则 N 无法测全。
5. **C1b 批次与顺序**：确认 C1b-2+C1b-3 作为同一 target 切换批次评审（允许中间不可构建），C1b 最终生成/构建/boot 等 C2 与 cap 裁决；C2 是否在 C1b 后按新分量集合重新探针。
6. **split / cap**：若 final all-D > 22 MiB，是否允许调 split/cap；不得静默放宽。
7. **诊断文本 / fixture 符号**：`fault_state.cpp:88-90`、`memory.cpp:503` 与 `tests/fault_report.cpp` 的 `lift_cc_` 文本保留还是改名；`tests/lift_ir_*` 夹具用产品新符号还是测试自有符号，需明确，避免“生成物无旧符号”与 fixture 断言互相冲突。

---

## 附：本轮关键核对文件 / 行

- 设计：`.tmp/v13-c1/design.md`（`:12,22,44,48,104-123,141-157,162-164,179-189,209-229,236-241,277-320,362-405`）。
- T0：`docs/03-emulator/v13/cb-target/t0.md:13-18,104-105,157-165,191-198,264-287,293,302-311`。
- 当前表/pin：`E:\Projects\amayui-re-dev\apps\emulator-lift\out\aot\lift_pin.h:12-14`；dev `out/aot/lift_table.inc`（34,161 rows；4 例外 168；0x4BA718/0x4BAA33/0x4BB412/0x4BB51C 行已核）；`.tmp/v13-s4b/on-repro/lift_table.inc`。
- 生成器：`lift_gen.cpp:2493-2701,2605-2629,2752-2800,3487-3521,4243-4449,4983-4989`；`lift_gen_emit.cpp:2084-2098,2131,2157,3021-3042,4644-4663,5030-5049,5299-5318,5398-5546,5594-5686,5775-5866,5903-5992,5993-6067,6349-6382,6410-6415,10331-10412,10456-10612,10789-10855,10882-10945,10947-11082,11531-11578,11740-11824,12584-12631`。
- Host/runtime：`lift_abi.h:420`；`lift_abi.cpp:816-856,1134-1238,1603-1625,1869-1876`；`aot_dispatch.cpp:57-67`；`aot_run.cpp:222-269,989-999,1039-1041,1170-1229`；`aot_winmm.cpp:225-265`；`aot_feeder.cpp:45-90`；`aot_host.cpp:612,726`；`core/guest_call.cpp:50-66,71-151`；`core/seh.cpp:441-551`。
- 需求/ABI：`REQ-01M9TJX…:11-17,37-39,54-58`；`REQ-01M9TDEF…:14,20-30,40-42`；`REQ-01M9XJX…:14-27`；`aot-function-abi-design.md:2044-2054,2066-2067,2168-2214`。

---

**给父级的最终一句话**：方向 GO-with-fixes；先做 C1a 诊断测量拿 N 与外部目标分类，同时请用户裁决 promotion 政策与 4 U 例外的 168-entry 范围；在 M1（BAIL 返回 status）、M2（动态 ladder 补 shim 桩）、M4（SEH/BAIL/U bridge 状态契约）、M5（混合跳表本地 case）修完前不要实现/合并 C1b。
