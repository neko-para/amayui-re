# S2c-r2 设计 rev2 复核（独立复审，非设计者）

日期：2026-12-21（Asia/Shanghai）。对象：`.tmp/age-codegen/s2c-r2-design.md` rev2（1,404 行）+
`decisions.md` §29。只读核对；未改产品代码/设计文档，未 commit，未派 subagent。

## 0. 结论

**P0/P1 均关闭；rev2 没有引入新的 P0/P1。结论：放行，可进入实现。**

剩余只有 P2 级文本/流程项（见 §3），其中 **§29.6 的 `label_mismatch` 优先级/声明名检查范围**在
rev2 的“摘要 vs §3.3/§3.4 正文”之间还有一处表述不一致；不影响本语料任何计数
（`label_mismatch` 实测 0 条），建议实现前请父级确认统一口径。其余为 argc 文案、脚本/变异执行方式、
`regenerate.sh` 防覆盖等非阻塞修正。

## 1. P0/P1 关闭核对

| 项 | 状态 | 复核依据 |
|---|---|---|
| P0-1 worklist 硬上限 / 有限格 / 超限映射 / 守卫 | **关闭** | rev2 §2.3：格 `⊥ < 具体值 < Multi < Unknown`，每寄存器高度 ≤3、块状态 ≤18；`18×块数` 推导防御上界；超限只把 r32/m_abs32 置 Unresolved，m_mem32/m_ebp32 保持 NotAttempted；`EmitResult.target_worklist_failed` + `EmitOptions.target_worklist_update_limit`（默认 0，仅守卫注入）；§8 #20、#21 与 §9 M8 覆盖 >64 块/长循环和故障映射。未发现 64/256 业务上限残留（只在“旧口径/变异目标”语境出现）。 |
| P0-2 `__noreturn`/import 覆盖 | **关闭** | rev2 §3.4：只认 5 个已知约定，其它 `__*` 为属性；`()`/`(void)`=0；§3.5：310 / 290 / 20 / 288 ok / 1 varargs / 1 wide；B 171/1,789 全有注释、169/1,720 ok；B auto 1,488；全量 3,652/673；`indirect_target_abi_unavailable` 70；`incompatible` 8,401。独立复算一致（见 §2）。 |
| P1-1 `()`/`(void)`/畸形空段 | **关闭** | §3.3/§3.4 写死 `()`/`(void)`=0，`(int,)`/`(int,,)`/`void` 混用 = parse_error；§8 #17/#27、§9 M12；selftest 覆盖。 |
| P1-2/P1-3 最近写者 / eax call / 隐藏写 / manual/structural | **关闭** | §4.4 改为最近写者谓词：可用写=同块 visible、非 manual、非 structural、非 structural_noop；ecx/edx/ebx/esi/edi 的 call 不算 writer；eax 的任何先前 direct/indirect call 都算 writer；隐藏写阻断继承；更早块写不作证据；明令不得直接复用旧 `visible_reg_written_*` 作为新谓词。§8 #24/#25、§9 M10/M11。 |
| P1-4 不可达 / worklist 失败映射 | **关闭** | §2.3/§2.4：target index 启用时，可达/不可达/失败的可解析形态默认 Unresolved（后备），m_mem32/m_ebp32 才是 NotAttempted；§8 #20/#21。 |
| P1-5 发射期 snapshot 降级 | **关闭** | §4.3：auto（目标/后备）消费全部 pending；snapshot 失败回写 plan（reason 按目标/后备区分）、补 IncompatibleCall、record/manual/incompatible 一致、pending 记账不变；override 选中 push 不可物化 → `override_errors`（exit 2）；§8 #19 含双调用级联；§9 M13。 |
| P1-6 TSV fail-closed | **基本关闭，残留文本项** | 排序/唯一、版本/pe_sha/lst_sha、10 列、ok 跨字段、非 ok 占位、缺行 NotProvided、name/ordinal 声明名、`label_mismatch` 语义均已写入 §3.3/§3.4/§7.5，§8 #17、§9 M5a/M5b/M12。**但 `label_mismatch` 优先级在 §3.4 是第三（no_prototype > parse_error > label_mismatch > …），与 §29.6“最高”及 rev2 摘要“身份类最高优先级”不一致；§3.3 step 5 把声明名检查限定在 `status=ok`，而 §29.6/摘要的字面是“违规 exit 2”。见 §3.1。** |
| P1-7 abs_slots 非可执行段 / 写失效 | **关闭** | §2.5：只取非可执行 raw-backed+4 字节对齐+min(vsize,raw)；可执行段槽 → Unresolved；整函数绝对写（含调用之后、8/16 部分宽度）失效；§8 #23、§9 M9。PE 实测非可执行 dword 145,792 个（≈1.2 MB），与 §11.14 一致。 |
| P1-8 守卫/变异补缺 | **关闭** | §8 扩到 28 类（worklist、不可达、间接 call kill、写后/部分宽度、manual 写、自移动、eax/隐藏写、index==nullptr、TSV、snapshot 级联等）；§9 M2a/b、M5a/b、M6a/b、M8–M14。M8 worklist 机制至少一条。**仅存在脚本用例（#27/#28）不是 CTest 的执行方式小问题，见 §3.2。** |
| P1-9 文本对齐 §28/§29 | **关闭** | 摘要 §0 写“本轮没有阻塞方向的待裁点”；F=A、所有 call kill、组 ABI 门不要求 auto、4 status、Multi、冲突只对后备、override 优先均改为已裁定；F 的 B/C 只保留“已否决、不实现”供追溯；旧 287/168/1,719/1,787/1,487/674/8,402 只出现在“旧口径作废”语境。 |

## 2. 独立读数核对（只读脚本复算）

用 `common.parse_lst()` 读 `.lst`/PE；原型形状取“第一个顶层括号组含 `*` 且紧跟参数括号组”，
调用约定只认 `__stdcall/__cdecl/__fastcall/__thiscall/__vectorcall`，其他 `__*` 忽略，`()`/`(void)`=0。

| 读数 | 结果 |
|---|---|
| PE import slots | 310（307 name + 3 ordinal） |
| `.lst` import FP 形注释 | **290** |
| import `no_prototype` | **20** |
| import 状态 | **ok 288 / varargs 1 / wide_or_aggregate 1 / no_prototype 20** |
| `__noreturn` import 槽 | 3：`ExitProcess`、`FreeLibraryAndExitThread`、`ExitThread`（`.lst` 406525/406539/406553）；仅 `ExitProcess` 有 B 点 |
| `()` 零参数 | 27 个 import 槽 / 12 个 B 槽 / 165 个 B 点；`(void)` 实测 0 槽；当前 6 个 B 点为 auto |
| B 目标 | 171 槽 / 1,789 点，**全部**有 FP 形注释 |
| B 状态 | **ok 169 槽 / 1,720 点**；varargs 1/67；wide 1/2；no_prototype 0 |
| B stdcall 点 | 1,722（1,789 − 67 varargs；含 `SetFilePointerEx` 2 点）；去掉 2 宽点后可用 1,720 |
| B 当前 status | 212 auto / 1,577 manual_ambiguous；其中 7 点（`wsprintfA` 5 + `SetFilePointerEx` 2）转 manual；`ExitProcess` 1 点仍 auto 但签名无 ecx |
| B auto / manual | 1,488 / 301 |
| 全量 auto / manual | **3,652 / 673** |
| status | **3,652 / 0 / 364 / 309** |
| `indirect_target_abi_unavailable` | **70**（B 69 = 67 varargs + 2 wide；A 1） |
| `indirect_target_args_mismatch` | 232（161 栈数 + 71 lost） |
| `incompatible_calls` | 9,676 → **8,401**（间接 manual 1,948 → 673） |
| 冲突槽 | 77 → 1（76 IAT + `0x0055E1B4` 4 点） |
| A / C / D | A 2（1 auto/1 unavailable）、C 0、D 0；`__fpmath` manifest `stack_offsets=[0]` 为 1 槽 |
| 当前全量 before | 2,377 auto / 1,941 manual_ambiguous / 7 manual_unsupported |
| E / F 后备 | E 2,427（2,134/293）、F 107（29/78）；旧 reason 268/96/7 |
| B r32 目标寄存器 | edi 190 / esi 142 / ebx 88 |
| `ExitProcess` B 点 | `sites.tsv:3554`，call_ea `0x004EE0E4`，当前 auto、stack=1、ecx=1 |
| group import thunks | 329 个 group 入口首指令为 `jmp/call [IAT]` |

设计期预计 worklist 失败 0 函数/0 点；实现后以 `indirect_target_worklist_failed_*` 重生成读数为准。
上述 290/20/288、169/1,720、1,488、3,652/673、70、8,401 均与 rev2 §3.5/§4.6/§10 的数字一致。

## 3. 剩余 P2 / 实现前建议统一项

### 3.1 §29.6 与 rev2 的 `label_mismatch` / 声明名口径（唯一需要父级确认的文本项）

- rev2 摘要 L39 写“`label_mismatch` 身份类最高优先级”，§3.3 step 5 L450 写“在可解析后优先于
  约定/变参/宽度”，但 §3.4 L512 的实际总序是
  `no_prototype > parse_error > label_mismatch > varargs > non_stdcall > wide > too_many > ok`。
  也就是 **`label_mismatch` 在 no_prototype/parse_error 之下**；父级 §29.6 写的是“最高（身份类）”。
- §3.3 step 5 只对 **`status=ok`** 强制“声明名 == listing_name == PE name（name import）/
  ordinal 声明名 == listing_name”，并明确非 ok/`label_mismatch` 行按 unavailable 接受、不因声明名
  不等 exit；而 §29.6 与 rev2 摘要 L39 的字面是“违规 exit 2”，没有限定 ok。
- 影响：本语料 name label 307/307 全等、`label_mismatch` 0 条，所以**不改任何上述计数**；但若把
  §29.6 字面实现，则“无原型但 data label 不符”应记 `label_mismatch` 而不是 `no_prototype`，
  非 ok 可解析原型的声明名不符也应 exit 2，与 rev2 §3.3/§3.4 不一致。
- 建议：父级确认一种口径并统一三处文本——(a) 按 §29.6 把 `label_mismatch` 提到总序最前（从
  `.lst` data label 与 PE name 判定，不依赖原型是否可解析），声明名一致性对所有可解析行
  （含 varargs/non_stdcall/wide）都 exit 2；或 (b) 保留 rev2 正文的“no_prototype/parse_error 先行、
  label_mismatch 在可解析后最高、声明名检查限 status=ok”，并把 §29.6/摘要改为同一表述。**建议在
  实现前落定，以免 driver/guard/script 三处各自理解。**

### 3.2 脚本用例与变异执行方式

- §8 #27（`--selftest`）/#28（stdout/S2c 对照）不是 `body_emit_guard` CTest；§3.3 已写“脚本校验
  不作为 CTest”。§9 开头仍写“重建 guard、跑具名 CTest”，而 M12 预期红 #27、M14 预期红 #28。
- 建议在 §9/§10 明确：M12/M14 用 `python3 .tmp/age-abi-all/build_import_contracts.py --selftest`
  和 driver/S2c 对照命令验证，不是 CTest；实现报告写清命令与失败标签。否则“变异能红”的流程
  对脚本项不可执行，或会误报 CTest 已完成。

### 3.3 `argc` 文案

- §7.3 L1019 写“`argc` 上限 4→8”。当前 `body_emit_gen.cpp` 是 `argc < 4 || argc > 7`（上限 7，
  不是 4）；新参数是 `argv[7]`，新上限应为 **7→8**。验收命令本身参数个数正确（7 个用户参数之后的
  第 8 个 argv 位置），建议把“4→8”改为“7→8”，并注明新参数是 `argv[7]`（用户第 7 个参数），
  避免实现者按“4→8”理解成缩小/扩大错位。

### 3.4 `regenerate.sh` 防覆盖

- §7.3/§10 要求 `contracts=-` 的 S2c 对照“必须传独立 outdir，不得覆盖 generated/”。建议脚本
  显式校验：`contracts` 禁用且 outdir==默认/generated 时直接报错退出（而不是只靠调用者自觉），
  并在 `--help`/报告里写明。否则误调用 `regenerate.sh - -` 会覆盖目标优先产物。

### 3.5 可选 hardening/澄清

- note `target=import` 转义已覆盖 `% ; |`、tab/CR/LF，但 dll/name 的 `!` 仍是 `dll!name` 的
  分隔符；若担心未来名称含 `!`，一并转义 `!`（当前语料无影响）。
- §2.3 的“任一为 Unknown（且无 `⊥` 覆盖）→ Unknown”与“`⊥` 是 bottom、`⊥∧x=x`”并存，建议措辞
  改为“除全部为 `⊥` 外，任一 Unknown → Unknown”，避免把 unreachable 前驱误当遮罩。
- §2.7/§8 #20 的 `target_worklist_update_limit` 建议写明计数单位（in-state 改变次数还是
  worklist 弹出次数）；guard 注入需要明确。当前 `emit_bytes` 扩展只提了 target index，#20 还要把
  `EmitOptions` 传进去（实现细节，非设计阻塞）。
- 返回类型不建模、未知 typedef 按 4 字节已写入报告/§11.2，保持即可。

## 4. 新问题判断

rev2 没有发现新的 P0/P1；没有改变既有 ABI 表、目标表达式、`call_indirect` 形态或 15 列合同。
上述 §3 均为 P2/文本/执行流程项。除 §3.1 需要父级确认外，其余可在实现时顺手修正，不阻塞进入实现。
