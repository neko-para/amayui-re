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
