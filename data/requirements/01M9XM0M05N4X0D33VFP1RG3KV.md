# C1 · 目标入口模型（D host entry / entry 缩表 / 4 U 例外）

- id: REQ-01M9XM0M05N4X0D33VFP1RG3KV
- type: req
- status: doing
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- tags: [emulator-lift, aot, entry-model]

## 收什么

C1：Route C 的目标入口模型（host D entrance / entry 缩表 / 非 root entry 去向 / 4 个 U 例外）。设计 + 独立复审已入库：`docs/03-emulator/v13/c1-entry/`（复审 GO-with-fixes；**C1a 已完成；C1b-1 已完成（policy/诊断，`6e666146`），C1b-2+3 未实现**）。C1a（`415773cf`，`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done）：N0=76（59 static-tail / 1 call-return / 16 jump-table）；promotion 不动点=83（7 轮）；8,414 分量 / 8,410 D roots / 168 U entries / 8,578 表行；报告 `docs/03-emulator/v13/c1-entry/c1a.md`。T0 全分量 D 目标 6,837 eligible / 1,490 skipped（8,327 分量）；当前 34,161 entries / 25,830 non-root / 5,311 multi-entry / max 242；51 已知回调 EA = 2 已 D + 49 剩余（33 eligible / 16 S5）。

## 目标模型（设计，待实现）

- host 侧新统一 D 入口 `@lift_d_<root>(ptr cpu, ptr mem, i32 ea) -> i32`（与 `LiftFn` 同签名）取代 `lift_cc_<root>`；只做 9 槽 canonical 同步 / `[esp]` ret_ea / 直调 `@g_<root>` / status 映射，不经 lookup/`@lift_enter`/kind/pd_old。
- 派发表缩到 D 分量 root（8,327） + 4 个 U 例外组件当前 entries（168） = **8,495** 行；不是 `dispatch_entries` 34,161；`writeAotTable` 实际遍历 components[].entries。`aot/closure.txt` 不改。
- **promotion 已裁（2026-12-16，用户）**：不提升（`N_promoted=0`）；外部进入 D 非 root entry 预期不会出现，若发生视为命中未知 EA 直接 crash（响亮停并点名 EA）。不保留 D 非 root 派发表行、不造多入口 D 体、不扩大 U 例外。C1a 的 N0=76 / 不动点 83 / 8,414 只作历史测量，不是目标形状。
- D 非 root entry 内化为本地标签（call 返回 / 跳表 devirt / fall-through）；需要新增 D 控制流机制（BAIL|resume 匹配、root-resume tail transfer、动态 call/jmp lookup ladder 含 shim 桩/import thunk）；BAIL 映射必须是 `status & 0x7fffffff`，不是 detail。
- 4 个 U 例外保留整个组件（168 entry，4 个混合组件；旧 ABI 设计 4 函数/10 entry 的拆分延后）；host 表 entries 映射 `@u_<root>`；`kind`/miss 响亮停诊断保留（正常 D 无 kind；例外 kind 1）。
- 剩余回调 EA 在全分量 D 后自然成为 D entry；不增加回调专用根/选择清单。

## C1b 设计与计划（2026-12-16）

- 设计增补/计划：`.tmp/v13-c1b/plan.md`；独立计划复审：`.tmp/v13-c1b/plan-review.md`（**GO-with-fixes**）。裁决落地：不 promotion、8,331 分量、外部非 root 目标生成期不 fail、运行期 `@lift_entry_miss` 响亮停并点名 EA；目标表 8,495（8,327 D roots + 168 U entries）；SEH 仍 host-pumped。
- 批次：**C1b-1**（policy header + 名字 helper 声明 + **强制只读诊断**，不改发射）**done（`6e666146`）**；**C1b-2+C1b-3**（目标切换，同批评审）必须在 C2-1..7 覆盖闭合之后才落；**C1b-4** 清旧 ABI/旧符号/测试与 mutation。
- **§5.5 硬前置（C1b-1 必须交付，不再是“可选”）**：把 `target.call.D.Local` 13 sites / 11 distinct 拆成 `self-root` vs `local-non-root`，并列出 `call-return→Dropped` 6 个 EA；若 `local-non-root > 0`，当前 D body 没有本地 call/返回机制 ⇒ 停下请父级/用户裁决，⛔ 不能静默转成未知 EA 停站点。
- **计划已按 plan-review 修订（2026-12-16）**；C1b-2+3 前须逐项核对：动态 call 的返回地址用**调用点 `ret`**（不是 `%ret_ea`，后者只用于动态 jmp/tail）；动态 ladder kind0 经 `@g_` 的 `%GuestRet` 必须在 status 0 时从 canonical reload 9 槽（kind1 走 `%GuestOut`）；`kSehDispatchEa = 0x7FFEF010` 是正数，SEH 哨兵要显式处理/断言；mixed 跳表现状（local case 已发；16 个 jump-table N 是 nonlocal，仍停站点）；补 `lift-emit-edges` mutation 的 `from/to`；明确目标 D 集激活方式与 `--proto-dabi*` 关系；CTest 档位按 §12.4 写（读取 `out/aot` 的 verify/closure 用例现为顶层无条件 pure 档）；补 D→U→D 多层 BAIL / `U→D @lift_d_` 合成夹具。

- **C2-8 已折入 C1b（2026-12-16）**：4 个 direct-call resume 根 `0x418B90`/`0x418CC0`/`0x4344A0`/`0x441DAD` 的返回 EA 为 `0x418C93`/`0x418E00`/`0x434702`/`0x441DB6`（只有 `0x418E00` 在 data-range，其余 3 个是跳表前 align）。⛔ 不做 data-range 特例、`GenStructure` 不加信号；按本单 e 规则把外部非 root / 外部 call resume 统一编译为 `@lift_entry_miss` 停站点。C1b-2+3 的 C2 闭合门只算 C2-1..7；合成夹具须覆盖 align-return（不只是表首 data-range）。

- **C2-misc 收口 / S5 依赖（2026-12-16，long-horizon）**：C2-1..7 已全部落地并独立复审，`C2-misc` done（`43effb3b`）；C1b-2+3 的 C2-1..7 门已满足。但**最终目标入口表/生成/boot 仍被 C2-S5 B2-B6 阻塞**：当前 S5 16/10（B6 后；B2 12 根全 CreateFontIndirectA / B5b 4 全量口径；B5b SEH 壳、B5a P2/P4 仍 open）。C1b-2+3 **未开始**；long-horizon 先推进 C2-S5 B2b/B3/B4 等，保持 C2-6 `loadReg` 当前值-or-fail / C1b 入口规则未动。B2a 已暴露 `EnumFontFamiliesExA` 非 Normal 需 B5b SEH 壳出口、`CreateThread` 异步 feeder 不是同步 continuation。
- **C1b-1 落地 / §5.5 gate（2026-12-16）**：`6e666146` 新增 `lift_entry_policy.h`（4 U 例外、2 U-seh / 2 U-hook，单一来源）、`genHostDEntryName` / `genUEntryName` / `entryNameFor`、`lift-entry-model` pure CTest；`--c1a-audit`（全分量与 1,332 control）复算 `target.call.D.Local` 13 sites / 11 distinct **全部 self-root**、`local-non-root=0`（gate PASS）；`call-return→Dropped` 6 sites / 6 distinct；默认 OFF 产物逐字节不变；独立变更复审 ACCEPT-with-fixes（entry membership API 与 known key 已修）。读数：raw 全分量 7,320/1,011（target-D 7,318/1,009，`c254420d` 后；旧 7,322/1,009 为旧读数），control 1,144/188。C1b-2+3 需更新 `entry_model.cpp` 的 `genFunctionName` 旧形状断言并扩展 `lift-entry-model`。
- **S5 前置满足（2026-12-16，`d5b109ee`）**：用户 SEH 裁决（font 回调 Seh → `shimAbort`；已知 SEH 仅 WndProc + `RaiseException`/`RtlUnwind`；其余 abort、不做 in-place pump）后，B2 余 `CreateFontIndirectA` + B5b `RaiseException`/`RtlUnwind` 入壳（`shimShellMigrated` 305→308）。全量探针 **8,321/10**（S5 **0**）、control **1,327/5**（S5 **0**）；ON split=8 `1,327/5`、max-part 26,142,050 B；boot/SAVE 指纹一致、raise=0。**B5a 0 S5 但 P2/P4 未迁；C3 未做**；C1b-2+3 可以开始（入口模型/表缩表/控制流内化尚待实现）。
- **C1b-2+3 代码落地（2026-12-16，`84d79d19`，未独立复审）**：目标模式默认、`@lift_d_` / `@u_` 入口、表 **8,495**（8,327 D + 168 U）、旧符号 `@lift_cc_`/`@lift_old_`/`@lift_enter` 删除、D 控制流内化、`lift_entry_miss` 点名、runtime ABI；target-D **8,327/0**；具名 CTest 8/8、node 24/24、verify-ir / host-hook / opt 8/8 绿，ON/OFF `.ll` 逐字节相同。**两个阻塞（待用户裁决，见 `docs/03-emulator/v13/c1-entry/c1b/handoff.md`）**：① split=8 max-part **41,737,590 B** > 30 MiB cap（总 333,704,171 B；`--verify-split` / `lift-aot-split-manifest` 仅因此红）；② boot-240 停 `eip=0050C764`（`@lift_entry_miss target EA 0050C764 (kind=3)`，帧 0；源 D `0x50C71C` `bb_50C735 -> 0x50C764`；`0x50C764` 是 D `0x50C75F` 的非 root entry，C1a N0 static-tail；未 promotion / 特例；SAVE10 未跑）。**独立变更复审与需求收口待做。**

## 阻塞 / 未决

- 无 promotion 悬念。C1b-1 已 done / §5.5 gate PASS；C2-misc C2-1..7 已收口；**C2-S5 的 B2 余 + B5b 已落（`d5b109ee`），S5 全量/control 均 0/0 ⇒ C1b-2+3 的 S5 前置已满足**。B5a（`EnumSystemLocalesA` / `D3DXLoadMeshHierarchyFromXInMemory`，依赖 P2/P4）与 C3（删 `shimShellMigrated` 显式清单 / `shim_shell_slots == import_slots` 结构守卫）仍未做，但当前 0 S5、不阻塞目标入口切换。
- **C1b-2+3（`84d79d19`，代码已提交、未独立复审）**：目标形状可生成（表 8,495 / 8,327 D）；**待用户裁决**：split/cap（max 41,737,590 B > 30 MiB；选项 split≥11/12 或 cap≥41,737,590 B）与 boot 非 root 外部入口 `0x50C764`（接受响亮 stop 或重裁入口模型）。裁决前不宣布 C1b-2+3 收口；独立变更复审 / 最终 boot / SAVE10 待做。
- C1a（diagnostic-only）已完成并独立复审 ACCEPT：`--c1a-audit` 只读诊断、默认 golden/`out/aot` 未变；旧 `candidates-uref=225` = 110 sites/13 distinct 非 root + 115 sites/50 distinct 未选中 root。C1a 报告勘误：51 回调 = 2 closure / 3 soft-jmptab / 46 soft-data（N 贡献 0）。

## 已决（2026-12-16）

- 接受设计方向（GO-with-fixes）与 C1a 先行；4 个 U 例外按当前 4 组件 / 168 entry 保留（拆分延后）；soft-root 折叠延后；诊断保留；不改 closure、不加临时选择/额外 D entry。
- 用户 2026-12-16 裁：不提升；外部进入非 root entry 预期不出现，若发生 = 命中未知 EA 直接 crash。决策节点 `REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH` done。
