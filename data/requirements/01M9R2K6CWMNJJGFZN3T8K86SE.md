# AOT v13 S2 · cdecl + 写 guest 内存的槽迁到真调用（目标内存逐字节对照）

- id: REQ-01M9R2K6CWMNJJGFZN3T8K86SE
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 做什么

把 cdecl + **写 guest 内存**的槽（`GetSystemTime` 一类）迁到真调用形状。

## 判据

- ⛔ 不用"调用计数不变"当判据（那证明不了参数取对）；
- 改成**目标 guest 内存字节与 OFF 逐字节对照**；
- `esp` 断言：cdecl 的 `add esp,N` 是 caller 的 guest 指令——迁完后 caller 的 `%esp` 必须与 OFF 相同；
- 26 根指纹 + OFF 12/12。
