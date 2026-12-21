# 间接调用目标解析可行性普查（只读，2026-12-21）

> 快照：`.tmp/age-codegen/target-resolution-census/` 下 `indirect_calls.tsv` / `manifest.tsv` / `manual.tsv` / `functions.hpp`
> （sha256：`indirect_calls.tsv 88a33715…`、`manifest.tsv 00be5e2d…`、`manual.tsv dac674d9…`、`functions.hpp 12b79095…`）。
> 输入：expanded `.lst`、PE `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（只读）、`.tmp/age-abi-all/{groups.tsv,group-ranges.tsv}`、
> `out/manifest.tsv`（5,550 组 ABI）。逐点：`target-resolution-census/sites.tsv`（4,325 行）；脚本：`common.py` / `resolve.py` / `summarize.py`（同目录）。
> **只统计、不实现、不裁决**；未改产品代码 / 语料 / 数据 / 文档，未 commit。

## 0. 口径

- 行集 = `indirect_calls.tsv` 的 4,325 个间接 call（不含 443 个间接 `jmp`）。`form` / `status` / `reason` 沿用该文件；`stack_args` 即 pending 栈参个数（与 `manual.tsv` 的 `pending_push` 逐点核对一致）。
- **目标解析**：在同一函数内做前向抽象解释（常量、寄存器复制、`[abs]` 全局槽、`[ebp+off]` 帧槽、`mov/lea` 两种来源），跨基本块按前驱合并；基本块由直接跳转目标与函数/range 起点构成。**不做**对象/类型/类布局、points-to、静态 vtable 槽解析、跨函数值传播。
- 展开 `.lst` 覆盖 3,555 点；其余 770 点（769 collapsed + 1 proc chunk）用 `ndisasm 3.02` 对 `group-ranges.tsv` 的 RANGE 线性解码；4,325 点全部有指令上下文。
- ABI 表 = `manifest.tsv` 的 `ecx` / `edx` / `stack_offsets`（`.tmp/age-abi-all/out/manifest.tsv` 与快照逐行核对相同）。B 类额外参考 `.lst` 数据注释中的 import 原型（303/310 个 IAT 槽），**不属于 5,550 ABI 表**，仅用于可行性估计。
- 分类：A 唯一组内函数 EA；B 唯一 import/IAT；C 唯一组外代码；D 多候选；E 需对象/vtable/points-to；F 继承/未知内存/算术等。E 包括 `call [reg+disp]` 的 base 来自运行对象/另一 load 的情形。
- 一致性（A）：栈参 pending 数 vs 目标 `stack_offsets` 个数；ECX/EDX 同块显式写 vs 目标 `ecx`/`edx`；额外写记为 extra。pending 含 join 丢失、save-like push、块首（非入口）等按无法可靠判断处理。
- 交叉校验：r32 目标内存装载的 base 寄存器计数与既有 census 完全一致（ecx 852 / edx 711 / eax 543 / ebx 31 / edi 19 / esi 15）；
  77 个同槽签名冲突 / 1,251 点 / 约 892 个纯冲突与 `s2c-indirect-report.md` 一致。

## 1. 目标来源形态与来源链

| form | 点 | A | B | C | D | E | F |
|---|---:|---:|---:|---:|---:|---:|---:|
| call(r32) | 2,695 | 0 | 420 | 0 | 0 | 2,194 | 81 |
| call(m_abs32) | 1,376 | 2 | 1,369 | 0 | 0 | 0 | 5 |
| call(m_mem32) | 233 | 0 | 0 | 0 | 0 | 233 | 0 |
| call(m_ebp32) | 21 | 0 | 0 | 0 | 0 | 0 | 21 |
| **合计** | **4,325** | **2** | **1,789** | **0** | **0** | **2,427** | **107** |

**call(r32)（2,695）**：目标寄存器的同块最后写者 = `mov reg,[base+disp]` 2,170（disp≠0 1,914 / 无 disp 256）、
`mov reg,[abs]` 115、同块无写（跨块/继承）409、索引装载 1。base 寄存器：ecx 852 / edx 711 / eax 543 / ebx 31 / edi 19 / esi 15（含 1 个索引装载）。
base 值的最终根（沿 load 链追溯，对 `mov reg,[base+disp]` 2,170 点）：entry 参数/对象指针 1,148、帧槽 388、全局槽/全局指针链 291、算术 166、未知 125、索引表 11、混合/其他 41。
直接 base 值类别：**另一 load 2,141**（对象/表内 load 1,930 + 全局指针 load 211）、entry 参数 4、索引表 11、混合/其他 14（含 9 个无 base）。
目标值的最终形态：IAT 420、对象/vtable 2,185 + 混合含对象 9、未知/算术/继承/非代码全局槽共 81；**函数地址常量 0**。

**call(m_abs32)（1,376）**：160 个目标槽 = 156 个 IAT 槽（1,369 点）+ 4 个非 IAT 槽（7 点）。
- 2 点：`0x52FDA0` / `0x530390`，`.lst` 数据定义分别为 `dd offset __fpmath` / `dd offset ___DestructExceptionObject`，PE 初值为组内函数 EA（A）。
- 5 点：`0x55E1B4`（4 点）/ `0x55F2FC`（1 点），`.lst` 为 `dd ?`，PE 初值 `0xe2ddea` / `0xf2fcf1ef` 不是有效代码/vtable（F）。
- 全部目标槽所在 PE 段：IAT 在 `.data`；4 个非 IAT 槽在 `.data` 或 unnamed 可写段。**没有发现只读数据段中的目标槽**（按 PE 段特性；运行期页保护未测）。IAT 的 PE 初值是 import thunk 地址，不是 DLL 真实地址；B 的判定用 IAT 成员关系。

**call(m_mem32)（233）**：目标操作数均为 `[base+disp]`（8 个展开点 + 225 collapsed 由 ndisasm 补上下文）；base 寄存器 eax 196 / edx 24 / ecx 8 / esi 4 / edi 1；
base 值来源：entry 参数 112 / 帧槽 41 / 未知 48 / 算术 28 / 混合 4。全部 E。

**call(m_ebp32)（21）**：目标为 `[ebp+off]` 帧槽；off 覆盖 +8/+12/+16/+20、-32、-268、-284、-1088 等；帧槽内值 16 点未知、2 点 call-clobber、2 点未知 operand、1 点不可达，均 F；7 个点因 `frame_slot_unknown` 本就不能形成目标 read plan。

## 2. 可解析分类 A–F

| 类 | 点 | 函数（不可相加） | 主要形态 | 结论 |
|---|---:|---:|---|---|
| A 唯一组内 EA | 2 | 2 | m_abs32 2 | 目标 `__fpmath`（0x4e7f38，ecx0/edx0/stack_offsets=0）与 `___DestructExceptionObject`（0x4efe59，ecx0/edx0/stack_offsets=0,4，ABI source=manual）；均唯一、在 5,550 组内 |
| B 唯一 import/IAT | 1,789 | 673 | m_abs32 1,369 + r32 420 | 171 个 import（KERNEL32 1,279 点 / GDI32 218 / USER32 164 / WINMM 76 / ole32 34 / OLEAUT32 11 / ADVAPI32 4 / imagehlp 3）；1,788 点有 `.lst` 原型，1 点 `ExitProcess` 无原型 |
| C 唯一组外代码 | 0 | 0 | — | PE 初值/全局槽未解析出组外代码目标 |
| D 多候选 | 0 | 0 | — | 没有“函数指针表 + 运行时 index”直接作为 call 目标的点；11 个表根 E 点是“表中取对象再解引用”，非 call 目标本身 |
| E 需对象/vtable/points-to | 2,427 | 886 | r32 2,194 + m_mem32 233 | base 为另一 load/参数/帧槽等；见 §2.1 |
| F 未解析/继承/未知 | 107 | 68 | r32 81 + m_ebp32 21 + m_abs32 5 | call-clobber 55、不可达 22、帧槽未知 16、非代码全局值 6、未知 5、算术 2、入口继承 1 |

**B 的 import 明细**（171 个，按点）：LeaveCriticalSection 181、EnterCriticalSection 114、GetLastError 100、CloseHandle 69、wsprintfA 67、
SelectObject 60、DeleteObject 59、SetEvent 56、GetProcAddress 54、InterlockedDecrement 50、ReadFile 49、GlobalFree 41 …
`.lst` 原型：1,721 个点是 `__stdcall`；67 个点是 `wsprintfA`（`int (*)(_DWORD, const char *, ...)`，变参）；1 个点 `ExitProcess` 无原型。

**A 的 unique EA**：解析到的目标 EA 只有 2 个（2 unique），均在 5,550 组内；没有组外代码目标。

**同槽多目标**：已解析的 176 个槽 / 1,797 点中，按槽汇总的目标身份（import 符号或组内 EA）**没有一槽多目标**（0 个）。
4 个非 IAT 槽中 2 个是唯一函数（2 点）、2 个是 `dd ?` 未解析（5 点）；所有 IAT 槽每槽唯一 import。
但 **77 个 m_abs32 槽出现多个推断签名**（1,251 点，1,247 B + 4 F）——这是调用点推断出的签名不同，不是目标不同；
按目标解析这些槽各只有一个 import 身份（4 个 F 槽是 `0x55E1B4` 等未初始化槽）。E 的全局根槽（83 点/20 个非零槽）可能运行时一变多，静态不能判定。

### 2.1 E 的 base 根与“仅凭对象内 vtable 指针”能否再解析

| E 的 base 根 | 点 | 说明 |
|---|---:|---|
| entry 参数/对象指针 | 1,278 | `this`/函数参数，运行期对象；无对象身份 |
| 帧槽 | 430 | `[ebp+off]` 的局部/栈参，值未知 |
| 全局槽 | 295 | 其中 212 点是抽象出的 root-slot=0（基址指针由 callee 写入帧槽，如 `ppv`；或 0 指针路径），83 点/20 个真实全局槽；`.lst` 多为 `dd ?`（如 0x55E1BC、0x55E324），PE 初值不是 vtable/代码 |
| 算术 | 195 | 指针算术/未知基址 |
| 未知 | 174 | 调用返回值/合并后未知 |
| 索引表 | 11 | 先表查再解引用（表项为对象/函数指针） |
| 混合/其他 | 44 | 多前驱合并 |

- 样例：`0x4017BE`（`mov edx,[esi]; mov eax,[edx]; call eax`）、`0x4D7EB7`（表查后 `mov ecx,[edx+8]`）、`0x4FC29C`（m_mem32 `call [eax+disp]`）。
- **放宽到“对象内 vtable 指针”仍不能自动解析**：按 PE 初值继续沿全局指针链求值，**0 个 E 点落到组内函数或组外代码**（83 个真实全局根全部失败：`dd ?` / 运行时初始化 / 非代码）。
  对 entry-param/frame/unknown 根，知道“对象首字段是 vtable 指针”也拿不到对象地址；需要 points-to / 类型 / 对象布局或运行时对象状态。
  因此 E 只能保持“调用点实参推断”或另开对象/类型/points-to 分析（后者的边界需父级裁决）。

## 3. 目标 ABI 与调用点实参一致性

A 类只有 2 点，目标 ABI 来自 5,550 表：**一致 1 / 不一致 1 / 无法判断 0**。

| call_ea | 目标 | 目标 ABI (ecx,edx,stack) | 调用点 (ecx,edx,pending) | 结果 |
|---|---|---|---|---|
| 0x4EE174 | `__fpmath` | 0,0,1 | 0,0,1 | 一致；R-A+ auto 确认 |
| 0x4F139A | `___DestructExceptionObject` | 0,0,2（source=manual） | 0,1,2 | **不一致**：调用点显式写 EDX（extra），目标 ABI 不取 EDX；R-A+ auto 被推翻 |

- 0x4F139A 的目标 ABI 是 `manual` 来源，**可能是 ABI 数据问题而不是目标解析错**；列为待核样例，不能据此直接改数据。
- B 类（import）用 `.lst` 原型作辅助一致性（非 5,550）：stack **1,536 一致 / 185 不一致 / 67 变参未知 / 1 无原型**。
  以 `indirect_calls.tsv` 现有签名列：ECX/EDX **1,144 无额外写 / 645 额外写**；若按“call 结束基本块”独立重扫则 **1,315 / 474**，
  差 189 点（如 0x4027D1：ECX 在 0x4027C7 的 call 之前写入，R-A+ 仍计入；实现的 `build_blocks` 不把 call 设为 leader）。
  不一致样例：0x4025C3 SetEvent（pending 0 vs 原型 1，join 丢 pending）、0x4042D9 mciSendCommandA（pending 6 vs 原型 4，save-like pending 含 esi）。
  这些更像 pending 记账/推断问题，不是 import 身份问题。
- A 类样本太少（2 点），不能在全量上验证 5,550 ABI 表；大样本的独立 ABI 证据只有 import 原型（且待与微软文档核对）。

## 4. 简单值传播的 auto/manual 估计与 R-A+ 对接

保守范围（只做常量/寄存器复制/`[abs]` 槽读 PE 初值，不做对象/vtable/points-to，且目标 ABI 只取 5,550 表）：

| 处置 | 点 | 函数 | 说明 |
|---|---:|---:|---|
| 目标可自动解析且 ABI 一致（A 一致） | 1 | 1 | 唯一组内目标 + stack/ECX/EDX 一致 |
| 目标可解析但 ABI 不一致（A 不一致） | 1 | 1 | 0x4F139A，需人工复核 ABI 数据或实参 |
| 需 import ABI 契约（B） | 1,789 | 673 | 目标身份已唯一；5,550 表无 ABI，需 import 原型/shim 契约 |
| 需对象/vtable/points-to（E） | 2,427 | 886 | 简单范围无法取 ABI |
| 纯未知/需人工（F） | 107 | 68 | 含 call-clobber、不可达、帧槽未知、`dd ?` 全局槽 |
| 组外代码 / 多候选（C/D） | 0 | 0 | 本轮未出现 |

- **只做简单值传播，5,550 表能自动到 ABI 一致的仅 1 点/1 函数**；目标解析的主要价值在 import 身份（B 1,789 点）和解决“目标继承/同槽冲突”，不是直接给出 5,550 函数签名。
- 若增加 **import 签名契约**（`.lst` 原型 1,788/1,789 点；1 个 ExitProcess 待补）：
  B 中 **1,403 点**（1,195 manual + 208 已 auto，pending 与原型栈参一致且无 join/save-like/块首问题）可直接按目标 ABI；
  若再处理 `wsprintfA` 变参，可到 **1,459 点**。据此 `manual` 可从 **1,892 → 约 697**（1,195 点转 auto），变参处理后可到 **约 646**。
  剩余 manual B ~371：栈参不一致 176、`wsprintfA` 变参 62（51 可与目标栈参核对，11 pending 不可靠）、栈参匹配但 pending 不可靠 133（save-like/join/块首关键字 104/58，彼此有重叠）——需先解决 pending 记账。
- 77 个签名冲突槽（1,251 点，其中 954 点 B 的栈参和可靠 pending 一致）会被目标解析“一槽一 ABI”直接消解。

**R-A+ 已 auto 的点（2,433）与目标的对比**：
- 严格只用 5,550 ABI：A 2 点（1 确认 / 1 推翻），其余 **2,431 点无目标 ABI 可对**（E 2,177 + F 31 + B 223 无 5,550 ABI）。
- 把 `.lst` import 原型作为辅助 ABI：**确认 98 / 推翻 126 / 未确认 2,209**（2,209 = E 2,177 + F 31 + B 无原型 1）。
  推翻样例：0x402356 WaitForMultipleObjects（auto 签名为 stack 4 + ecx + edx；import 原型 stack 4、无 ecx/edx）、
  0x4027C7 DeleteCriticalSection（auto 带 ecx；原型无）——主要是调用点把多余 ECX/EDX 算进签名；确认样例：0x40867D SystemParametersInfoA、0x40FF5F VirtualFree。
- 这说明目标解析能纠正调用点“多算寄存器实参”的过推断，但 **89.5% 的 auto 点（E 2,177）仍需调用点推断**，因为其目标不在 5,550/import 表。

## 5. 风险 / 局限

- **`.lst` collapsed 缺失**：770 点（769 collapsed + 1 proc chunk）只有 ndisasm 线性解码；可能因数据/跳转表 desync；2 个 collapsed 入口在 `.lst` 只有 `[COLLAPSED FUNCTION]` 注释。ndisasm 结果不是 IDA 级语义视图。
- **简单传播的盲区**：不跟踪 callee 通过指针写回的内存（如 `CoCreateInstance` 填 `ppv`，造成 212 个 E 点的 root-slot=0 伪影）；不跟踪栈 push/pop 与 esp 变化；跨基本块仅按前驱值合并；间接 jmp/jump table 会造成 22 个点“不可达”。
- **call-clobber 口径**：把 eax/ecx/edx 视为每次 call 后未知；55 个 F 点因此未知（多为 `call GetProcAddress` 后 `call eax` 一类动态解析；样例 0x407B7A）。这符合常规 ABI，但个别手写函数可能不遵守。
- **E 对象/vtable**：2,427 点中 entry 1,278 + 帧 430 + 未知 174 + 算术 195 = 2,077；全局根 83 点对应 `dd ?` 全局变量，PE 初值无意义；无法用“对象内 vtable 指针”静态求解。需要 points-to/类型/对象布局（当前合同明确不做，且要父级裁决是否放宽）。
- **import 签名**：`__stdcall` 292 / `__cdecl` 7 / 无约定 4（共 303 槽）来自 `.lst` 数据注释；未按微软文档核验，且 `wsprintfA` 变参、`ExitProcess` 缺失。
  1,721 个 B 点使用 `__stdcall` 原型，ecx/edx 期望 0；现有签名列有 645 个 B 点带额外 ECX/EDX（严格 call 边界重扫 474 个），说明 R-A+ 的“同块写即参数”在这些点会过推断。
- **未纳入**：443 个间接 `jmp`；7 个 `call(m_ebp32)` 的 `frame_slot_unknown` 不支持点；`call(m_abs32)` 的 `0x55E1B4`/`0x55F2FC` 有 5 点只能 F。
- **R-A+ 的块口径（新发现）**：`build_blocks` 不以 call 分块，`visible_reg_written_in_block` 会把前一个 call 之前的 ECX/EDX 写计入当前调用；
  与严格“call 为边界”重扫相差 189 个 B 点（474 vs 645 extra）。这是否为项目预期的寄存器/call-clobber 模型（§16 直译口径）需父级确认；本轮只报告差异，不改实现。
- **待核 `<待核>`**：`___DestructExceptionObject` 的 ABI（manual 来源与 EDX 冲突）；import 原型与微软文档逐条核对；对象/vtable/points-to 是否放宽；
  pending 的 save-like/丢 push 在具体点的真值；PE 段“只读”判定是否与实际运行期页保护一致；ndisasm 对 collapsed 的具体解码误差。
- 快照之后 `generated/` 可能被复审/实现更新；本报告数字只对应上述快照。间接 jmp 443 未统计。

## 6. 建议（不替父级裁决）

1. **目标解析优先只覆盖到 import/已初始化全局槽**：本语料里 5,550 组内唯一目标只有 2 点；E 占 56.1%，目标-first 不能替代调用点推断。
2. **先做 import 目标身份 + import 签名契约**（最小范围、收益最大）：1,789 点/673 函数、171 个 import、1,788 点已有 `.lst` 原型；
   可消解 77 个签名冲突槽（1,251 点）、约 1,195 个 manual B（变参处理后再 +51），并把 125 个 R-A+ auto 改为正确签名。
   顺序：import 表/原型（先 `__stdcall` 与无变参 170 个）→ `wsprintfA` 变参约定 → 对 176 个 manual 栈参不符（全部 185）/ save-like 104 / join 58 的 B 点修 pending 记账。
3. **A/B 的槽口径统一**：A 只用 5,550 ABI，B 的 import ABI 必须有显式契约（不放进 `manifest.tsv` 也能做，但需明确的来源与覆盖清单）；`call(m_abs32)` 已按槽聚合，可直接复用。
4. **E 维持调用点推断**（现有 R-A+），或另立对象/vtable/points-to 分析单；在父级未放宽合同前，不建议为 E 增加静态 vtable 解析。
5. **F 全部 manual**；call-clobber 的 `GetProcAddress` 类可单列“动态解析”模式（本轮不做）。
6. **实现顺序建议**：先 import 契约与目标身份（覆盖 41.4%），再做 `wsprintfA`/pending 记账；5,550 函数目标的静态解析（A/C）保持现状 2 点，不优先投入。

## 7. 复现

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
python3 .tmp/age-codegen/target-resolution-census/resolve.py     # 读快照 + .lst/PE/ndisasm → sites.tsv
python3 .tmp/age-codegen/target-resolution-census/summarize.py   # §1–§4 汇总读数
# 快照命令：cp -p .tmp/age-codegen/generated/{manual.tsv,indirect_calls.tsv,manifest.tsv,functions.hpp} \
#   .tmp/age-codegen/target-resolution-census/
```
