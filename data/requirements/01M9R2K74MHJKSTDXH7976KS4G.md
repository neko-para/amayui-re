# AOT v13 S3 · 返回值通道：__int64 / 浮点 / __m128 / sret

- id: REQ-01M9R2K74MHJKSTDXH7976KS4G
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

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
