# 🐞 guest memory fault @ 0x41C062（local-ptr 槽被解引用为 0xAAB9437C）

- id: REQ-01M8N2588MTZAACEPFR4S11S6T
- type: bug
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- repro: docs/03-emulator/guest-fault-report.md#4
- tags: [bug, guest-fault, script-vm]

## 现象

2026-11-30 一次真实运行：`0xC0000005 READ 4 @ fault ea 0xAAB9437C`（未登记区，堆与栈之间），
`eip=0x422D0C`（block `lift_cc_00422D0C`）。日志里的 `access 0x1031F6B8` / `region heap` 是**陈旧** `g_access`，
不是本次 fault。

## 已核

- 最可能的 faulting 指令：`0x41C062 mov eax,[edx]`（`sub_41BF50` 取脚本操作数，case 12 = 操作数类型 `0xC` local-ptr）；
  `edx` 来自 `0x41C05F mov edx,[eax+edx*4]`（池里那一格）。
- 调用链：`0x41284A`（opcode 派发）→ 槽 505（`0x416A1A` 写 `[engine+0xA5880]`，`0xA5880−0xA509C = 4×505`）
  → `sub_422CB0` → `0x422D0C` 块 → `0x422D10 call sub_41BF50(engine,1)`（返回点 `0x422D15`）。
- 不是 M1/M2′/M4 的回归（该调用链零 shim、`eip` 不在桩页）；`defects.md` / `observations.md` 无同 EA/同形状记录。

## 假设

1. 本地指针槽被 guest 运行期写成野地址（帧池装载时清零 ⇒ 非零必是 guest 写的；`sub_4189B0` 是 `&pool[idx]` 赋值通道）。
2. 该值其实是颜色 `0xAA_B9_43_7C`（ARGB，α=0xAA），被当作 local-ptr 解引用 ⇒ 操作数类型判错（脚本或语义 bug）。

## 已补诊断（`7898d1f`）

fault 报告追加：host 异常上下文（VEH `ContextRecord`）、脚本 name/id/slot/pos、local-ptr 池（`value == fault ea` 标 `<- fault`）。
零稳态成本、fault 路径零分配、读前 `committed()`。CTest `fault-diag`（56 checks）。读法见 `docs/03-emulator/guest-fault-report.md`。

## 待补

- **下一次触发的新报告**：看池里 `<- fault` 的槽号与邻居、`script pos`；池偏移 `+0x14/+0x2C/+0x60` 与步长 4 是推断，
  首份新报告用 `LIFT_FAULT_DUMP` 对账。
- 复现：用户暂不能稳定复现；先靠诊断现场，不阻塞。
- 若证实是"颜色被当指针"（假设 2），转成脚本操作数类型解码的语义单（走 `AGENTS.md` §6 准入门）。
