# C1 · 外部可达非 root entry 的提升政策（已裁：不提升，按未知 EA 直接 crash）

- id: REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH
- type: req
- status: done
- parent: REQ-01M9XM0M05N4X0D33VFP1RG3KV
- done_reason: 用户 2026-12-16 裁决：不提升外部可达非 root entry（N_promoted=0，保持 8,331 分量）；该情况预期不出现，若发生按命中未知 EA 直接 crash（响亮停/点名 EA）；C1b 按此开工。
- tags: [emulator-lift, aot, entry-model, decision]

## 要裁决什么

C1 设计发现：若保持“8,331 个分量 + 每个 D 分量只有一个 root 入口”，则**仍被外部进入的 D 非 root entry**（静态跨分量 transfer、动态目标、SEH 等）无法在目标形状内被 host 派发。C1a 实测：**N0 = 76** distinct 非 root entry，promotion 不动点 = **83 个提升 EA**（7 轮；`8,414` 分量 / `8,410` D roots / `168` U entries / `8,578` 表行）。当时可走路线：

- **提升为组件 root**（C1 设计推荐，但需用户裁决）：把外部可达非 root entry 提升为组件 root，`8,331 + N` 个分量；不改 `aot/closure.txt`，不造多入口 D 体。代价/冲突：会进一步拆分 guest 函数，与 `REQ-01M9TDEF…` 的“不切碎 / 无多入口 D 体”以及 2026-12-16 接受的“当前分量级模型”冲突；改变 `FUNCTIONS`/分量集合/C2 基线。
- **S4 / function-only 折叠**（已延后）：重新打开函数边界恢复；可能回到 5,496 函数目标，但工作量大。
- **严格 8,331 + 其他**：保留部分非 root 派发表行 / 多入口 D body / 额外 U 例外；与已批准 scope（无多入口 D、无临时选择）冲突，或目标不闭合。

## 测量前置（C1a）

C1a 已完成（`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done，`415773cf`）：N0=76（59 static-tail / 1 call-return / 16 jump-table）；promotion 不动点 83。报告：`docs/03-emulator/v13/c1-entry/c1a.md`。N>0，需用户决定上述路线；runtime 动态/SEH/shim/未知回调不可静态枚举，fixed point 假设 promoted roots durable、fixed blocks/S1。

## 为什么 agent 不能代决

提升会改变用户既有的“不切碎 guest 函数”裁决与已接受的当前分量级模型（以及 C2 基线）；这是产品/目标取舍，不是实现细节。

## 裁决（2026-12-16，用户）

- **不提升**（选项 1 / 2 不采用）：`N_promoted = 0`，分量保持 **8,331**；不改 `aot/closure.txt`；不造多入口 D 体；不保留 D 非 root 派发表行；不扩大 U 例外。
- 外部进入 D 非 root entry **预期不会出现**；若发生，**视为命中未知 EA，直接 crash**（响亮停并点名 EA）。这是目标行为，不是临时兼容。
- 目标表（C2 覆盖闭合后）= 8,327 个 D 分量 root + 4 个 U 例外组件的 168 entry = **8,495** 行。
- C1a 的 N0=76 外部静态目标（59 static-tail / 1 call-return / 16 jump-table）按此政策归为“预期不可达”；若 boot / SAVE / 具名 route 实测命中，登记发现并停下重审，⛔ 不静默 promote。
- promotion 不动点 83 / 8,414 只保留为历史测量，不是目标形状。C1b 可按本裁决开工。

## 状态

- 2026-12-16 已裁决并收口（见上）。
