# AOT · E2：间接 call 改非尾调用 + 放宽 S7 判据 4

- id: REQ-01M8N2437D0YK0S3YMR0PCQCSP
- type: req
- status: dropped
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- dropped_reason: 字面做法被证伪（caller 宿主帧本来就在；改 lift_dyn 收益 0、最坏栈更深）；重定义 X 实测只降 0.081% 已回滚；链尾归因转 REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z
- tags: [aot, lift, s7]

## 裁决（2026-12-01）

字面做法**被证伪**：`lift_dyn` 的 caller 帧今天本来就在（调用点是普通 `call`），改它 S7 判定不变、派发收益 0、`/STACK` 更紧。重定义版 X（运行期 ESP 守卫）实测只降 0.081% 后回滚（实现 `19bb8f4` / 回滚 `dca7cc3`）。链尾归因与后续见 `REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z`。

## 一句话

把 `lift_dyn` 的间接 call 从**尾调用**改成普通调用（保留 caller 宿主帧），让 guest `call`/`ret` 对走宿主 `call`/`ret`，不再回 trampoline。

## 现状

- S7 判据 4（`apps/emulator-lift/src/aot/lift_struct.h:23-25`）：含间接 `call reg/mem` 的函数一律不可结构化
  —— 尾调用让 caller 的宿主帧在那一跳里消失，它自己的 `ret` 就不能落宿主 `ret`。
- COUNTLINK 帧：**13.4 次派发/回合 × 954,209 ≈ 12.8 M 次/帧**；按 11.3 ns/次 ≈ **144 ms**（含函数进入/switch 约 165 ms）。
- 当前单帧 ~1.20 s；E2 是唯一还能进 ~1.0 s 的大头。

## 计划

1. **先出只读可行性设计**：尾调用改普通调用后，continuation（`%r == resume`）、返回地址格、宿主帧深度三件事的证明与反例。
2. 判据与回归：S7 census 重跑、8 份 IR 差分、五项语义指纹逐位相同。
3. 实现用编译期开关 + 逐站点回退（不能"全转"）。

## 风险

- 每次间接 call 多一层宿主帧（`/STACK:33554432`，深递归要量最坏深度）。
- structured 集合扩大 ⇒ 周期职责（停机 / winmm 定时器 / present 事件泵）在结构化区域内变稀，需量最长区间。
- 改的是 S7 判据本身，必须**先证明再动手**；任何指纹差异都按语义回归处理，不按性能读数放行。

## 残留（2026-12-01 · 形态普查，`cxx-vcall/pattern.md`）

D3（`lift_dyn` 改普通 call）与 D4（`LIFT_S7_RELAX_INDIRECT=ON`）已落地。703 个「间接 call」自身降级单元的互斥分类：

| 类 | 单元 | 出口 store | 结论 |
|---|---:|---:|---|
| IAT-only（`call [IAT 槽]`，不是 vtable） | 238 | 729 | `LIFT_S7_IAT=ON` 实测 703→508（救 **195**），但该档缺省 OFF（A/B 不可判定） |
| vtable（vptr 在 `[obj]`） | 251 | 562 | 需 `ret imm` 的 `C==M` 证明；`.data` 里 323 张 `??_7` 的 slot0 `ret imm` = 4:201 / 12:30 / 0:19 ⇒ **不能假设**，要解析 对象→vtable→槽函数 |
| 对象头 `[obj-4]`→vtable（`004BEDC0` 族） | 4 | 4 | 同上 |
| 不可判（`.lst` COLLAPSED） | 109 | 413 | 需展开或对 PE 独立反汇编 |
| 其它动态 / 无发射站点 | 101 | 44 | 跨块 def-use / 字段函数指针 |

★ 尾位置间接 call（call 之后只剩 `pop…; retn`）只有 **102 单元**，且 `call` 会压返回地址 ⇒ **不能**归到 `s7_jmp_lift_dyn` 的尾调用；
`pop ebp` 要弹对必须 `C == M`（`M` = 调用点压栈字节），仍要逐目标知识。

⇒ 本单的 self 侧到此为止：再往前需要 vtable 解析（另开单）或 `LIFT_S7_IAT=ON` 的产品取舍（需要人的裁决，先不算进来）。
**宿主帧最坏深度（风险第 1 条）** 已由 `REQ-01M8R…`（S7 传染解除）的 I6 守卫覆盖。
