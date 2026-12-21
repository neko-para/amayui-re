# 全函数 ABI 骨架生成 — 父级裁决（2026-12-21）

目标：在现有 `2,902` 骨架基础上，**为全部 5,550 个函数组生成 ABI 骨架**（不再留 `unsupported`；自动或人工签名组/函数覆盖）。**范围已按用户最新指令扩展到 collapsed/library**：5,550 = 3,813 IDA proc（game/entry）+ 1,676 collapsed FUNCTION owner + 61 label-only region；1,805 个 collapsed 条目中的 122 CHUNK 归并到 owner，不作为新函数组；library/collapsed = 1,737 组。保持简化模型：栈参数 + ECX/EDX（及稀少人工 usercall 寄存器参数）+ ret/cleanup；返回/类型后置。**不新增复杂识别逻辑**：剩余小类优先人工，不实现 points-to / general ESP tracking / other-register 自动识别。

> 范围修正（用户 2026-12-21 后追加）：之前列出的 911 未覆盖、96 人工项是 **3,813 game/entry** 口径；加入 1,737 library/collapsed 后总量与人工项需按 5,550 重测。CSV/输出/报告都必须同时给 game(3,813) 与 library(1,737) 分列；不得把 library 静默丢掉。人工预算目标仍尽量接近/保持 <100；若 library 的人工项增加，优先按签名组归并、对简单形态用上述自动/占位，不要引入新的大规模识别逻辑；超出时报告实际分类再裁决。

## 现有未覆盖 911 的构成（基线：`.tmp/age-abi-simple/out`，2,902/911）

- frameless 646（另 13 个 frameless 的 extent/control 计在下面）
- fp_stack_arg 162
- extent_incomplete 46
- facts56_other_reg 35
- other_reg_params 9
- eh_partial 8
- unsupported_control_flow 5

（按 frame 来看：994 frameless = 335 handler manual + 659 unsupported；659 中 57 有 `[esp+...]`，602 无 ESP 访问。602 = 450 无栈 thiscall/leaf + 77 旧 gen_instruction + 75 旧 tail_jump；57 = 37 `sub [esp+arg_0], imm; jmp` 尾调模式 + 20 其它 omit-frame。）

## 处理策略（目标：自动 815、人工 96，人工记录 + handler 组仍 <100）

### 自动（只做简单、已有事实能直接判的；总计约 815）

1. **无栈 frameless**：无 ESP memory 的 frameless（无栈参数/无 ESP 寻址）直接用 body 的 ECX/EDX + ret/cleanup 生成。覆盖 450 无栈 thiscall/leaf；其中 239 个旧 strict 本来已有 ABI，另 211 个是旧 frame/ABI gate。
2. **无栈、函数体旧语义失败**：上面 602 里 77 个旧 `gen_instruction` 中，除 9 个 extent/control 外的 68 个直接生成（未知 data 指令不阻塞，ABI 简单）。
3. **直接尾调用 thunk**：75 个旧 `tail_jump` 中 64 个有直接目标（17 个 vtable setup + `jmp`、16 个 `sub/add ecx,imm; jmp`、31 个普通 direct tail；另 11 个 `jmp reg` 间接虚分派留人工）。**继承目标 ABI**（this 调整不改变参数形状；目标在语料里可解析时链式解析；目标不可用则人工）。目标 ABI 可能来自 auto 或 manual；迭代至不动点。
4. **ESP 尾调模式**：57 个 ESP 函数中 37 个 `sub [esp+arg_0], imm; jmp target` 简单模式，继承直接目标 ABI（栈参数形状不变；只处理这一种模式，不实现通用 ESP tracking；其余 20 个留人工）。
5. **FP/wide 栈参数**：162 个 `fp_stack_arg` 不再 unsupported；**不推断类型**，按栈宽度用大小不透明占位（4-byte `std::uint32_t`、8-byte `std::uint64_t`；>8 用单参赛占位或已知策略）并标 `width_unconfirmed/type_unconfirmed`；参数槽/offset/span 仍在 manifest。80/128-bit 不因类型未定阻塞骨架。
6. **非 frameless extent_incomplete**：46 个 extent 中除 frameless 的 12（其中 9 个留人工）外的 34 个，用现有已解码/可达 facts 生成 ABI 骨架并标 `extent_incomplete`/unknown，不新增 CFG/points-to；若某函数确实无任何 ABI 证据，可转 manual。
7. **handler 544**：维持 1 个 manual group（ECX=this，无栈，Caller，ret 0，return unconfirmed）。
8. **不实现**：间接虚分派目标解析、通用 ESP tracking、多寄存器自动识别/其它寄存器自动 ABI、完整 EH/points-to、返回类型/类型推断；这些用人工。

### 人工（尽量按签名组；按函数/记录计目标 ≤96，加上 handler 组 ≤97）

- **frameless 剩余 40**：11 个间接虚分派 tail（`jmp reg`）、20 个其它 ESP/omit-frame、9 个 extent/control。
- **facts56**：35 个（非标准 `__usercall/__userpurge` 等，非 ECX/EDX 单模型；人工 list 寄存器参数）。
- **other_reg_params**：9 个真实 EBX/ESI/EDI 入口参数（人工 list）。
- **eh_partial**：8 个。
- **unsupported_control_flow**：5 个中除 frameless 1 个外的 4 个（frameless 控制流已计入 40）。
- 合计约 96 个函数/记录；可按相同签名合并为组，实际标注单元更少；handler 组 1 个；**<100**。若揭开后某类（如事实 56/other reg 或 extent）超出预期，优先按签名组合并；仍必须 <100；不得悄悄丢函数或猜 ABI。
- **manual override 需支持额外寄存器参数**（EAX/EBX/ESI/EDI）用于这些 usercall 函数；不引入自动多寄存器识别。参数命名可 `eax_arg/ebx_arg/esi_arg/edi_arg`；返回/类型后置。extent/cleanup/ret imm 按可用事实/人工给出；不明确处标 unknown/return_unconfirmed。
- 人工数据必须有证据（`.lst`/旧 facts/`.c` 辅助；锚 EA）；当前 42 个 facts56 DENY 可被这些 manual 签名替代；9 个 `push ecx` dummy 仍自动；不要回退已有正确结果。

## 输出/验收

- 输出 `.tmp/age-abi-all/out/{skeleton.cpp,manifest.tsv}`（可保留 `unsupported.txt` 但应为空/仅说明；**目标 3,813 个定义、零 unsupported**）。manifest 3,813 数据行，status 区分 auto_body / manual_group / manual_func（或等价）与 unknown markers。
- 所有函数有骨架；不得静默丢函数；符号/EA/排序/确定性/LF/无绝对路径/无 `this` 标签/return_unconfirmed 保持。
- 两跑 hash 一致；`c++ -std=c++20 -fsyntax-only skeleton.cpp`。
- 新增/更新合成守卫：无栈 frameless、直接 tail 继承（含 this adjust/栈参数转发）、ESP tail 模式、FP/wide 占位、extent best-effort、manual 额外寄存器/组覆盖；断言具体参数/cleanup，不只成功。旧具名测试保持通过；不跑全量 CTest。
- 报告写 `.tmp/age-abi-all/impl-report.md`：实际 auto/manual/unknown 计数、剩余 96 的实际人工计数（函数 vs 签名组）、facts56/other reg/eh/control/frameless 分类、FP/wide 策略、代码改动、测试、限制。若不新增代码而全部靠人工，也需明确数据规模和为何不做自动。
- 不改 docs/CTX/README/IMPLEMENTATION_STATUS/corpus/data；不 commit；不新建 `out-*`；不跑全量 CTest；不 revert 既有未提交实现。
