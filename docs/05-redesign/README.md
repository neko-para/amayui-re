# 05 · 重设计方案（归档）

> 2026-12-17 新建的分类目录。收 2026-12-17 讨论后确定的新 lift 技术方案；它是新方案的起点/存档，**不是**现有 AOT v13 / D-ABI 方案的实现记录。

| 想知道什么 | 看哪份 |
|---|---|
| 当前技术方案修订（2026-12-21 三审；真 C++ 语义输出、双架构、方向性大规模自动 + 少量局部手动、识别而非模拟、intrinsic/soft、无 guest 寄存器/EFLAGS/FENV、typed calls/手动 vtable、ABI/arena-stack） | `2026-12-21-lift-technical-plan-revision.md` |
| 当前 age-engine 代码范围审计（2026-12-21 三审） | `2026-12-21-lift-plan-audit.md` |
| 2026-12-21 证据报告归档（ABI 原型 / 清理 / 调研 / 语料形态 / 方案评审 + addendum；快照） | `2026-12-21-lift-evidence/README.md` |
| 2026-12-21 body-codegen 设计/裁决/普查/实现与复审归档（S1a–S2c-r2；快照） | `2026-12-21-lift-body-codegen/README.md` |
| 2026-12-17 技术方案原始汇总（存档；与 12-21 修订冲突处以修订为准） | `2026-12-17-lift-technical-plan.md` |
| 方案审计（review / 目标二进制形态核实 / 原型验证 / 用户裁决） | `2026-12-17-lift-plan-audit.md` |
| 审计后核实、成本评估与用户决策归档（2026-12-17） | `2026-12-17-lift-verification/README.md` |
| 模块技术方案（设计文档，2026-12-17） | `2026-12-17-lift-module-design/README.md` |
| win64 待验证项实测（W1–W17 / P0-2/P0-4 / T-* / 04 E / 01 loader / 09 FP，2026-12-18） | `2026-12-18-lift-win-verification/README.md` |
| 旧 AOT v13 / D-ABI 方案（历史，不再驱动本方案） | `../03-emulator/v13/README.md` |
| 旧 C1 入口模型 / C1b 工作稿（历史，不再驱动本方案） | `../03-emulator/v13/c1-entry/` |

## 1. 本目录放什么

- 新方案的**设计口径 / 已定边界 / 待验证项**，一份方案一份 `.md`。
- 新方案的**审计记录**（review / 目标二进制形态核实 / 原型验证 / 已裁决与待定项），日期化，一份审计一份 `.md`。
- 同日修订在文件顶部标修订记录；跨日修订另起日期化文件，不在旧文件上无声改写历史口径。

## 2. 本目录不放什么

- 实现状态、构建读数、需求单进度：那些按仓库既有口径留在对应位置，不由本目录维护。
- 旧方案的设计审计与实现报告：它们的落点在 `docs/03-emulator/v13/` 等历史位置，本目录只引用。

## 3. 与其他分类的关系

- `00-origin`：项目来源与总意图。
- `01-translation`：汉化线。
- `02-engine`：引擎语义（spec / 知识层）。
- `03-emulator`：现有模拟器实现域与其知识。
- `04-agent`：agent 基建。
- `05-redesign`：**拟替换现有 lift 实现方案的重新设计**；方案口径与实现证据归档分开存放。当前实现在 `apps/age-engine`（body emitter/ABI 前端），状态见 `CTX.md` 与 `apps/age-engine/IMPLEMENTATION_STATUS.md`。
