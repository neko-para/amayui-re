# C1 · 目标入口模型（D host entry / entry 缩表 / 4 U 例外）

- id: REQ-01M9XM0M05N4X0D33VFP1RG3KV
- type: req
- status: doing
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- tags: [emulator-lift, aot, entry-model]

## 收什么

C1：Route C 的目标入口模型（host D entrance / entry 缩表 / 非 root entry 去向 / 4 个 U 例外）。设计 + 独立复审已入库：`docs/03-emulator/v13/c1-entry/`（复审 GO-with-fixes；**C1a 已完成；C1b 未实现，2026-12-16 已解锁**）。C1a（`415773cf`，`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done）：N0=76（59 static-tail / 1 call-return / 16 jump-table）；promotion 不动点=83（7 轮）；8,414 分量 / 8,410 D roots / 168 U entries / 8,578 表行；报告 `docs/03-emulator/v13/c1-entry/c1a.md`。T0 全分量 D 目标 6,837 eligible / 1,490 skipped（8,327 分量）；当前 34,161 entries / 25,830 non-root / 5,311 multi-entry / max 242；49 回调 EA 33 eligible / 16 S5。

## 目标模型（设计，待实现）

- host 侧新统一 D 入口 `@lift_d_<root>(ptr cpu, ptr mem, i32 ea) -> i32`（与 `LiftFn` 同签名）取代 `lift_cc_<root>`；只做 9 槽 canonical 同步 / `[esp]` ret_ea / 直调 `@g_<root>` / status 映射，不经 lookup/`@lift_enter`/kind/pd_old。
- 派发表缩到 D 分量 root（8,327） + 4 个 U 例外组件当前 entries（168） = **8,495** 行；不是 `dispatch_entries` 34,161；`writeAotTable` 实际遍历 components[].entries。`aot/closure.txt` 不改。
- **promotion 已裁（2026-12-16，用户）**：不提升（`N_promoted=0`）；外部进入 D 非 root entry 预期不会出现，若发生视为命中未知 EA 直接 crash（响亮停并点名 EA）。不保留 D 非 root 派发表行、不造多入口 D 体、不扩大 U 例外。C1a 的 N0=76 / 不动点 83 / 8,414 只作历史测量，不是目标形状。
- D 非 root entry 内化为本地标签（call 返回 / 跳表 devirt / fall-through）；需要新增 D 控制流机制（BAIL|resume 匹配、root-resume tail transfer、动态 call/jmp lookup ladder 含 shim 桩/import thunk）；BAIL 映射必须是 `status & 0x7fffffff`，不是 detail。
- 4 个 U 例外保留整个组件（168 entry，4 个混合组件；旧 ABI 设计 4 函数/10 entry 的拆分延后）；host 表 entries 映射 `@u_<root>`；`kind`/miss 响亮停诊断保留（正常 D 无 kind；例外 kind 1）。
- 剩余回调 EA 在全分量 D 后自然成为 D entry；不增加回调专用根/选择清单。

## 阻塞 / 未决

- 无 promotion 悬念。C1b 可开工；最终生成/boot 仍依赖 C2 覆盖闭合（1,490 非例外 skip）；全分量 IR/split/22 MiB 上限未测（T0 只探针不发射）。
- C1a（diagnostic-only）已完成并独立复审 ACCEPT：`--c1a-audit` 只读诊断、默认 golden/`out/aot` 未变；旧 `candidates-uref=225` = 110 sites/13 distinct 非 root + 115 sites/50 distinct 未选中 root。C1a 报告勘误：51 回调 = 2 closure / 3 soft-jmptab / 46 soft-data（N 贡献 0）。

## 已决（2026-12-16）

- 接受设计方向（GO-with-fixes）与 C1a 先行；4 个 U 例外按当前 4 组件 / 168 entry 保留（拆分延后）；soft-root 折叠延后；诊断保留；不改 closure、不加临时选择/额外 D entry。
- 用户 2026-12-16 裁：不提升；外部进入非 root entry 预期不出现，若发生 = 命中未知 EA 直接 crash。决策节点 `REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH` done。
