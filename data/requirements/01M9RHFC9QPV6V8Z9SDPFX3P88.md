# AOT v13 S3b 遗留 · 浮点 / __m128 / sret 返回值通道（被 D 体 x87/SSE 禁令阻塞）

- id: REQ-01M9RHFC9QPV6V8Z9SDPFX3P88
- type: req
- status: dropped
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- dropped_reason: not a v13 deliverable: this image has 0 testable sites for the float/__m128/sret return channel (ST0/XMM0 writers 0, sret 0, the only float-returning shim site 0x51D4C4 is untestable: not a root + x87 body + return value discarded), and 'make x87/SSE usable in D bodies' is a separate P3.5 gap (the D-body ban must not be relaxed for this ticket). Reopen if: the D-body x87/SSE ban is lifted, or a real float/__m128/sret-returning shim site with a hot D-body caller appears (criterion: %ShimOut.st0/.xmm0 gets a second consumer and matches OFF bit-for-bit).

## 背景（S3 的实测筛选，2026-12-14）

S3 的返回值通道面在本镜像**筛不到可测槽**（3,376 root 的 D 体里有 250 个 `call [IAT 槽]` 站点 / 80 个槽）：

- **ST0 写者 0、XMM0 写者 0**（唯一的写者在 `aot/exec_fpu.cpp` 的 SSE / x87 指令执行，不是 shim）；
- 唯一 EDX 写者 `shimGetTickCount64` 的导入 `GetTickCount64` 在整个 PE **0 命中**（导入表 310 条）；
- sret 形状 0 处（`shimIdentity` / `shimSetHandleCount` 都不写结构）；
- 唯一真实 float 返回的 `d3dx9_43!D3DXVec3Normalize`（槽 `0x0051D4C4`）站点**三重不可测**：
  `0x49A080` 不是 root、函数体本身是 x87、`0x49A0CB` 之后紧跟 `fld` 把返回值丢弃。

## 阻塞在哪

不是"没写"，是 **D 体在生成期拒绝 x87 / SSE 指令**（`protoDabiNeedsCpuReason`）⇒"调用点之后要用
ST0 / XMM0 的根"根本进不了 D 体。skip 直方图（3,376 root）：
`fs:/gs 245 + x87 232 + SSE/MMX-SSE 2 + div 31 + computed-jump 79 + D-D canonical 9 + atomic 4 +
intrinsic 1 + cmpxchg 1 + segment 1`。

## 裁决：dropped（2026-12-14 父级）

**不是 v13 的交付物**：本镜像里这条通道**没有可测站点**（筛选见上），而"让 x87 / SSE 在 D 体里可用"是
**P3.5 的独立缺口**（⛔ 不要为了本单去放宽那条禁令）。v13 的收口判据只要求 S1–S5；S3b 被拆出来正是为了让 v13 能收。

**重开条件（写死）**：① D 体的 x87/SSE 禁令被解除（另单）；或 ② 出现"真实 float / `__m128` / sret 返回 + 在 D 体里有热站点"
的槽（判据：`%ShimOut.st0` / `.xmm0` 有第二个消费者，且与 OFF 逐位相同）。

## 未做

- `%ShimOut.st0` / `.xmm0` 字段今天**没有任何消费者**（类型面已由 S3a 的 9 槽 + `static_assert` 钉住，但那不是执行读数）。
- 3,376 root 的 skip 直方图里 741 根的按原因收口（x87 232 / fs-gs 245 / …）—— 属"语义与覆盖"侧，不在本单。
