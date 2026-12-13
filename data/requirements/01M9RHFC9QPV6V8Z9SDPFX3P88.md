# AOT v13 S3b 遗留 · 浮点 / __m128 / sret 返回值通道（被 D 体 x87/SSE 禁令阻塞）

- id: REQ-01M9RHFC9QPV6V8Z9SDPFX3P88
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 背景（S3 的实测筛选，2026-12-14）

S3 的返回值通道面在本镜像**筛不到可测槽**（3,376 root 的 D 体里有 250 个 `call [IAT 槽]` 站点 / 80 个槽）：

- **ST0 写者 0、XMM0 写者 0**（唯一的写者在 `aot/exec_fpu.cpp` 的 SSE / x87 指令执行，不是 shim）；
- 唯一 EDX 写者 `shimGetTickCount64` 的导入 `GetTickCount64` 在整个 PE **0 命中**（导入表 310 条）；
- sret 形状 0 处（`shimIdentity` / `shimSetHandleCount` 都不写结构）；
- 唯一真实 float 返回的 `d3dx9_43!D3DXVec3Normalize`（槽 `0x0051D4C4`）站点**三重不可测**：
  `0x49A080` 不是 root、函数体本身是 x87、`0x49A0CB` 之后紧跟 `fld` 把返回值丢弃。

## 阻塞在哪

不是"没写"，是 **D 体在生成期拒绝 x87 / SSE 指令**（`protoDabiNeedsCpuReason`）⇒"调用点之后要用
ST0 / XMM0 的根"根本进不了 D 体。skip 直方图（3,376 root，`specialized=2771 skipped=605`）：
`fs:/gs 245 + x87 232 + SSE/MMX-SSE 2 + div 31 + computed-jump 79 + D-D canonical 9 + atomic 4 +
intrinsic 1 + cmpxchg 1 + segment 1`。

## 做什么

先让 x87 / SSE 在 D 体里可用（那是 P3.5 的独立缺口，⛔ **不要为了本单去放宽那条禁令**），
再回来接返回值通道：`%ShimOut.st0` / `.xmm0` 字段今天**没有任何消费者**。

## 判据

- 至少一个"真实 float / `__m128` / sret 返回 + 在 D 体里有热站点"的槽迁到真调用，且返回值与 OFF 逐位相同；
- 在此之前本单停在"已筛选、已登记阻塞"，⛔ 不许用"类型覆盖"冒充执行读数。
