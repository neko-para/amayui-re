# 2026-12-17 lift redesign — 核实、成本评估与决策归档

> **性质**：这是对 `docs/05-redesign/2026-12-17-lift-technical-plan.md` 与
> `docs/05-redesign/2026-12-17-lift-plan-audit.md` 的**核实记录**（审计 §5.2 的待确认项、§3.2 的相关边界），
> 加上**实现成本评估**与**用户口径/决策**。它不是实现报告，也不修改方案/审计正文。
> **日期**：2026-12-17（Asia/Shanghai）。**基线**：`HEAD 75ba08b72170c202ffb785e9649f5a5af0f8ee4f`。
> **目标二进制**：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
> （sha256 `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`，PE32 x86）。

## 1. 方法与口径

- 核实由 **13 个只读工作切片**完成（每个切片一个独立 subagent），并有一个**独立的交叉复核**（`cross-review.md`，不是原报告作者）；
  之后按用户要求追加了 2 个成本评估切片（`cost-eh.md` / `cost-fault-bridge.md`）和 1 个 FP 持久设置切片（`fp-persistent.md`）。
- 每条结论尽量带 **EA 锚点 + 命令/读数**；标签口径为 `[已核]` / `[推断]` / `[待核]`；成本估计用 `[估]`。
- 本目录只保存**文档**。报告里提到的一次性脚本、反汇编派生视图、原型/探针二进制与日志保留在
  `.tmp/redesign-verify/`（gitignored 的工作材料），**未随文档入库**；报告中的 `.tmp` 路径只是当时的工作引用。
- 本目录不修改方案/审计；核实发现与审计不一致处，在对应报告和 `summary.md` §2 中列出。
- `context.md` 是当时各切片共用的工作上下文（口径、工具、约束），保留作追溯；正式结论以 `summary.md` / 各报告为准。

## 2. 先读

1. **`decisions.md`** — 本轮的**用户口径、澄清与决策**（含平台同等、shim 不透传、线程范围、签名、验收、FP、SEH/异常分阶段、实现落点/复用等）。
2. **`summary.md`** — 逐项核实结论、与审计的差异、成本合并与 Stage 0。
3. 然后按需阅读各 slice 的报告（见下）。

## 3. 报告索引

| 文件 | 内容 |
|---|---|
| `summary.md` | 父级收口：§5.2/§3.2 逐项结论、审计差异、未决项、成本合并、Stage 0 |
| `decisions.md` | 用户口径/澄清/裁决与仍待决项 |
| `context.md` | 核实阶段共用工作上下文（口径/工具/约束） |
| `stack-arena.md` | 宿主栈在 4G arena 的平台可行性；macOS arm64 实测 + win64 W1–W12 协议 |
| `seh-bridge.md` | `_set_se_translator`、SE_Exception/CONTEXT、SEH4 39 帧、当前 AOT 对照 |
| `startup-loading.md` | PE 装载、CRT 启动、`_WinMain`、IAT、AGERC/动态模块、TLS/FLS 索引 |
| `threads.md` | 线程清单/正常路径可达性；DSound/WinMM/DShow/MF/ConcRT 等；当前 AOT 实况 |
| `abi-signature.md` | 签名/ABI 现实（标准 x86 ABI、ST0/EDX:EAX、varargs 683、sret 未确认、隐式通道 A/B/C、host lowering） |
| `special-stack-forms.md` | `__alloca_probe*` 49/31、`fuzzy-sp`、显式 ESP/EBP、GS cookie、setjmp/longjmp |
| `rtti-exception.md` | RTTI/Live2D 正常路径、`exception_ptr` 启动/退出、Concurrency 条件路径 |
| `eh-patterns.md` | C++ EH 元数据/模式清点（817/544/75/146、rethrow、同帧 cleanup+catch、无 MI 样本） |
| `oracle.md` | 验收参考执行路径调研（用户口径：无需 oracle；保留作背景） |
| `tls-lifecycle.md` | guest TLS/FLS、PTD、每线程异常/translator 生命周期；当前 AOT 对照 |
| `instruction-census.md` | 完整指令清点/分类（非 A 并集 6.35%、D 仅 `int 3`、E 类两口径） |
| `fp-rounding.md` | x87 CW/MXCSR、47/94、PC=53/64、tbyte/xword、原型/平台差异 |
| `fp-persistent.md` | 47 对 cast 样板确认、真正持久 fenv、标准接口/helper、PC 语义、FP 最小方案估算 |
| `fp-width-audit.md` | 独立 PE 字节审计 47 对 `fistp` 宽度（39 qword/8 dword；`+0.5` 14/2；全部 52=40/12）；纠正 41/6 的旧文本口径 |
| `fp-width-correction.md` | 上述审计对归档文本的 old→new 修正记录；列出未改的传播位置 |
| `cross-review.md` | 独立交叉复核；§6 为 author-corrections 后的 post-review |
| `cost-eh.md` | C++ EH + SEH4 完整语义成本（50–90 人日）、最小集、Stage 0（16–30 人日） |
| `cost-fault-bridge.md` | 硬件异常/translator/每线程异常运行时成本（完整 40–71 人日；最小 11–19） |
| `cost-fault-bridge-evidence.md` | `cost-fault-bridge.md` 的证据记录 |

## 4. 注意

- 报告里的数字是当时的口径；同一对象在展开/合并 collapsed/不同 parser 下可能有不同读数，**引用时必须带口径**
  （详见 `summary.md` §3；`cross-review.md` §1/§6）。
- 审计中若已有结论被核实推翻，报告会明确标出；`summary.md` §2 是汇总。
- 本目录不是实现状态表；实现进度、需求状态仍在 `data/requirements/` 与 `pnpm tools requirements plan`，不在本目录维护。
