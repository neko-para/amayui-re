# AOT v13 S3 · 返回值通道：__int64 / 浮点 / __m128 / sret

- id: REQ-01M9R2K74MHJKSTDXH7976KS4G
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: S3a 达成：%ShimOut 从 6 槽扩到 9 槽 + eflags（13 字段 / 80 B / alignas(16)），调用点全量落回 SSA ⇒ “shim 写不写 callee-saved”由类型保证。证据：生成端常量组 + static_assert（把 status/next 换序 ⇒ 构建红并点名字段）、runtime offsetof 六条断言、IR alloca/load 改 align 16、4/4 站点 ok 臂恰好消费 {0,2..10}、26+28 两套生成物 16/16 .ll SHA 相同；对抗：runtime 填充 EAX/ECX 对调 ⇒ 28 根 RUN_EXIT=3（invalid guest handle）。读数：26 根 24/2、28 根 26/2、stop 00498AE4 / frames 240 / arena 108595152/108595152/21 / misses 0、shim-shell 354/3417、esp-bad 0、OFF 12/12、4/4。S3b 转单 REQ-01M9RHFC9QPV6V8Z9SDPFX3P88（本镜像没有可测的浮点/__m128/sret 通道，被 D 体 x87/SSE 禁令挡着）。提交 61068b99。

## 做什么

返回值通道扩到 §3.4 表里的全部形态：`__int64`（EDX:EAX）、`float`/`double`（ST0 或 XMM0）、
`__m128`（XMM0）、大结构 sret（隐藏指针）。

## 判据

- 每种形态至少一个真实槽，且**返回值与 OFF 逐位相同**（浮点按 §3.4 的口径，⛔ 不引入新的精度裁决）；
- 26 根指纹 + OFF 12/12。

## 前置（S0 复审点名，S3 前必须收口）

`%ShimOut` 现在只回 `eax / edx / esp`（+`st0` / `xmm0`），其余 6 槽**沿用本站 SSA** ⇒ 迁任何会写
ECX / EBX / ESI / EDI / EBP / EFLAGS 的槽都会**静默回滚** guest 寄存器（今天两个已迁槽恰好都不写，
所以 S0 不是错的）。S3 扩 `%ShimOut` 前必须把这条变成**生成期/类型保证**（或显式改 §13.3.2 的"不读 canonical"），
⛔ 不许继续靠"这个槽恰好不写"的经验契约。

## 收口时的拆分（2026-12-14）

- **S3a 已交付**（提交 `61068b99`）：`%ShimOut` 9 槽 + eflags 的**类型保证**（13 字段 / 80 B / `align 16`；
  生成端常量组 + `static_assert` 两道闸；runtime `offsetof` 断言）。对抗：`status/next` 换序 ⇒ 构建红、
  `EAX/ECX` 对调 ⇒ 28 根 `RUN_EXIT=3`。
- **S3b 转单**：浮点 / `__m128` / sret 返回值通道在本镜像**筛不到可测槽**（ST0/XMM0 写者 0、
  `GetTickCount64` 不在导入、sret 0、唯一 float 返回站点三重不可测），阻塞点是"D 体在生成期拒绝 x87/SSE"
  ⇒ 已开 `REQ-01M9RHFC9QPV6V8Z9SDPFX3P88`，⛔ 不许为了本单放宽那条禁令。
