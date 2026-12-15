# C1a · entry-origin / external-target / N-promotion 审计（diagnostic-only）

- id: REQ-01M9XRFVJZNCS0WWZDMS8H8E7F
- type: req
- status: done
- parent: REQ-01M9XM0M05N4X0D33VFP1RG3KV
- done_reason: diagnostic-only audit 完成：--c1a-audit；N0=76 / fixed point=83 promoted（7 rounds；8,414 分量 / 8,410 D roots / 168 U entries / 8,578 rows）；默认 golden 与 out/aot 未变；control audit 独立复跑一致；无产品语义守卫（读数类诊断）
- tags: [emulator-lift, aot, measurement, entry-model]

## 收什么

C1a：diagnostic-only entry-origin / external-target / N-promotion 审计（`--c1a-audit`，隐含 `--proto-dabi-probe`，不写产品产物）。实现提交 `415773cf`；报告与日志：`docs/03-emulator/v13/c1-entry/c1a.md`、`logs/c1a/`。声明/默认输出/closure 不改；promotion 仅模拟、未实施。

## 读数（2026-12-16）

- Entry origins（8,331 分量 / 34,161 entry）：root 8,331；call-return 25,401；static-jcc/fallthrough 2,452；static-jmp 958；D21 6；folded jump-table-item 1,287；重叠 `1=30,340 / 2=3,379 / 3=431 / 4=11`，无 0 标记。既有 promoted 组件 root 473；U 例外 entry 168。
- **N₀ = 76 distinct 非 root D entry**：static-tail 59（276 sites）、call-return 1（`0x4346EC`）、jump-table 16（owner `0x448050`）；static-call/known/extra 0。Promotion 不动点 = **83 个提升 EA**（7 轮）；**8,414 分量 / 8,410 D roots / 168 U entries / 8,578 表行 = 8,495 + 83**，剩余 N=0；基线模拟精确复现 8,331/8,327/168/N=76。
- 旧 `candidates-uref=225` 是站点数：110 sites / 13 distinct 非 root entry + 115 sites / 50 distinct 未选中 root。全分量 URef = 279 sites / 61 distinct；target-D requested = 280/62（59 非 root + 3 U 例外）。
- 51 个已知回调 EA 全是 component root（2 closure / 3 soft-jmptab / 46 soft-data）；35 eligible / 16 S5 skip；N 贡献 0。
- C1 依赖：25,101 local D call-return；135 root-resume；3,018 D dynamic-call + 166 D dynamic-jmp；328 import-thunk roots（98 in shell / 230 not）；70 jump tables（46 all-local / 19 mixed / 5 no-local；65 switches emitted）；6 D21；578 folded item 分量。
- 验证：generator build exit 0（`--parallel 4`）；golden hash `C883C69F…FBE23` 与旧一致；`out/aot` 30/30 文件未变；T0 all/sanity probe 日志字节相同；control audit 独立复跑字节相同；sanity 1003/329。无新增 CTest/mutation（诊断读数，非产品守卫）。

## 未做 / 残余

- runtime dynamic call/jmp targets、runtime SEH handler EA、runtime shim-stub EA、未知回调无法静态枚举；promotion 政策仍待用户裁决；fixed point 假设 promoted roots durable、fixed blocks/S1；full all-D IR 大小 / 22 MiB 未测；`@lift_call_guest_sync` / `@lift_proto_step` HANDOFF continuation targets 未显式枚举（C1b 必须处理）。
