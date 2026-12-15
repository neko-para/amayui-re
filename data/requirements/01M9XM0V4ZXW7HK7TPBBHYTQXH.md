# C1 · 外部可达非 root entry 的提升政策（待用户裁决）

- id: REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH
- type: req
- status: open
- parent: REQ-01M9XM0M05N4X0D33VFP1RG3KV
- tags: [emulator-lift, aot, entry-model, decision]

## 要裁决什么

C1 设计发现：若保持“8,331 个分量 + 每个 D 分量只有一个 root 入口”，则**仍被外部进入的 D 非 root entry**（静态跨分量 transfer、动态目标、SEH 等）无法在目标形状内被 host 派发。C1a 实测：**N0 = 76** distinct 非 root entry，promotion 不动点 = **83 个提升 EA**（7 轮；`8,414` 分量 / `8,410` D roots / `168` U entries / `8,578` 表行）。可走路线：

- **提升为组件 root**（C1 设计推荐，但需用户裁决）：把外部可达非 root entry 提升为组件 root，`8,331 + N` 个分量；不改 `aot/closure.txt`，不造多入口 D 体。代价/冲突：会进一步拆分 guest 函数，与 `REQ-01M9TDEF…` 的“不切碎 / 无多入口 D 体”以及 2026-12-16 接受的“当前分量级模型”冲突；改变 `FUNCTIONS`/分量集合/C2 基线。
- **S4 / function-only 折叠**（已延后）：重新打开函数边界恢复；可能回到 5,496 函数目标，但工作量大。
- **严格 8,331 + 其他**：保留部分非 root 派发表行 / 多入口 D body / 额外 U 例外；与已批准 scope（无多入口 D、无临时选择）冲突，或目标不闭合。

## 测量前置（C1a）

C1a 已完成（`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done，`415773cf`）：N0=76（59 static-tail / 1 call-return / 16 jump-table）；promotion 不动点 83。报告：`docs/03-emulator/v13/c1-entry/c1a.md`。N>0，需用户决定上述路线；runtime 动态/SEH/shim/未知回调不可静态枚举，fixed point 假设 promoted roots durable、fixed blocks/S1。

## 为什么 agent 不能代决

提升会改变用户既有的“不切碎 guest 函数”裁决与已接受的当前分量级模型（以及 C2 基线）；这是产品/目标取舍，不是实现细节。长程模式不提问；先登记、C1a 绕过推进。

## 状态

- 等待用户裁决（2026-12-16 登记）。C1a 已完成（`415773cf`，`REQ-01M9XRFVJZNCS0WWZDMS8H8E7F` done）；C1b 在此之前不开工。
