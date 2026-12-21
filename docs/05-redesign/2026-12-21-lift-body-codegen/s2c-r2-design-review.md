# S2c-r2 设计复审（独立复审，非设计者）

日期：2026-12-21（Asia/Shanghai）。对象：`.tmp/age-codegen/s2c-r2-design.md`（1,068 行）。
复审依据：`decisions.md` §24–§28（以 §28 为准）、`indirect-target-resolution-census.md`、
`target-resolution-census/{sites.tsv,common.py,resolve.py}`、当前
`apps/age-engine/src/codegen/emit/{emit.h,lower.cpp,lower.h,render.cpp,tables.cpp}`、
`tests/body_emit_gen.cpp`、`tests/body_emit_guard.cpp`、`tests/body_emit_driver_support.h`、
`.tmp/age-abi-all/`、当前 `generated/`、语料 `AGE.EXE` 与 `.lst`。

本次只做只读核对与复审；没有改产品代码 / ABI / 数据 / 语料，没有 commit，没有派 subagent。
文中命令均为只读（读 `.lst` / PE / `sites.tsv` / `generated/`）。

## 0. 结论

**需修改（不放行；方向与复杂度边界基本正确，但有 P0 必须先改设计/裁决，另有若干 P1 必须在实现前收口）。**

理由概括：

1. 设计 §2.3 的 64/256 硬上限与 §28.6 直接冲突；§28.6 要求有限格/单调 worklist、
   按格高×块数推导防御上界、超限置 Unknown 并计数/报告，且必须有 >64 块/长循环守卫。
2. 设计对 import 原型的覆盖口径建立在普查正则 `\(\s*(?:__\w+\s+)?\*` 上，漏掉了 3 个带
   `__noreturn` 的 import 原型（其中 `ExitProcess` 是 B 点）；因此设计的
   “287/310、no_prototype 23、ExitProcess 无原型、B 1,788/1,789”在**设计自己的原型解析规则**下不成立。
   这会影响 §28.5 的前提与 §10 报告口径。
3. 若干 P1：空参数列表 `()` 的语义未定义、目标要求寄存器的 manual/structural 写可用性矛盾、
   `eax` 被 call 改写 / 隐藏写未计入继承判断、不可达块与 worklist 失败时目标结果未定义、
   发射期 snapshot 降级只回写 plan 不够、TSV 校验缺排序/跨字段/名称一致性、
   `abs_slots` 包含可执行段等。
4. 19 类守卫与 M1–M7 覆盖了大部分风险，但缺少 >64 块/长循环、间接 call kill、
   写发生在调用之后/宽度重叠、manual 写、不可达、TSV 排序/跨字段、snapshot 级联等用例；
   M5 把机制捆在一起，需拆开。

与 §28 的关系：**除 P0-1（硬上限）和 P0-2（§28.5 的覆盖前提被语料事实推翻）外，其余主要是实现前必须补齐的设计点；
设计对 F=A、call kill、4 status、Multi 不后备、冲突只对后备、override 优先等方向性决定与 §28 一致，但文本仍多处写“待父级确认”。**

## 1. 问题表

### P0（实现前必须改）

| ID | 位置 | 判据（可验证） | 建议 |
|---|---|---|---|
| P0-1 | 设计 §2.3 L130–132；§8 L815–860；§9 L862–876 | 设计写“迭代到不动点（建议上限 64/256）；超限则所有目标按 unresolved 处理”。§28.6 明确禁止 64/256 静默上限，要求有限格、单调 worklist、防御上界由格高×块数推导、超限置 Unknown 并**计数/报告**；设计未给格高、未给超限计数、§8 无 >64 块/长循环用例、§9 无对应变异。 | 定义值域格 `⊥ < 具体值 < Multi < Unknown`（每个值寄存器高度 ≤3，块状态高度 ≤18）；worklist 按块入队、状态相等即停止；防御上界用 `18 × 块数` 或等价推导。超限时把可解析目标置 Unknown（→ unresolved / R-A+ 后备），保留 NotAttempted 的形态语义，并输出计数；补 >64 块与长循环守卫、对应变异。 |
| P0-2 | 设计 §3.4 L343–346、L349–373；§3.5 L381–404；§10 L920–924；§28.5 | `.lst` L406525：`void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)`；L406539 `FreeLibraryAndExitThread`、L406553 `ExitThread` 同样带 `__noreturn`。设计 step 1“找第一个含 `*` 的顶层括号组并紧跟参数括号组”会匹配它们；step 2 若把 `__*` 都当约定 → 多约定 `parse_error`，若只取 `*` 前 token → `non_stdcall`；无论哪种都**不是** `no_prototype`。按设计解析器的形状独立计数：import slot 有 FP 形注释 **290**（不是 287），无原型 **20**（不是 23）；**全部 171 个 B 用槽 / 1,789 个 B 点都有原型注释**（不是 1,788/1,789）。 | 必须裁决 `__noreturn` 等非调用约定属性：①当属性忽略（只认 `__stdcall`/`__cdecl`/`__fastcall`/`__thiscall`，其它 `__*` 不作为约定）→ 3 槽变 ok，import ok 288 / no_prototype 20；B ok 169 槽 / 1,720 点，ExitProcess 点转为 auto 且签名从 S2c 的 `ecx=1` 变为无 ecx（B auto 1,487→1,488，总 auto 3,651→3,652，manual 674→673，`indirect_target_abi_unavailable` 71→70，`incompatible` 8,402→8,401）。②当不支持的属性一律拒绝 → 3 槽 `parse_error`/`non_stdcall`；import ok 285 / no_prototype 20 / parse_error 3；B 的 ExitProcess 记为 `parse_error`（不是 no_prototype），B 的 aggregate auto/manual 与设计相同。无论哪种，都必须改 §3.5 覆盖表、§4.6 预测、§10 报告口径，并请父级修正 §28.5 的 287/168/1,719/“ExitProcess 无原型”前提。 |

### P1（同轮必须改/补）

| ID | 位置 | 判据（可验证） | 建议 |
|---|---|---|---|
| P1-1 | 设计 §3.4 L354–356 | 语料有 **27 个** import 原型使用 `()` 作为零参数（如 `.lst` L406333 `GetOEMCP`、L406335 `GetACP`），其中 **12 个 B 用槽 / 165 个 B 点**（当前 6 个 auto）；若按“空参数段 → parse_error”字面实现，这些合同全部失效。设计 285 ok / B 1,719 的预测显然要求 `()` = 0 参。 | 明确：参数列表整体为空 `()` = 0 个固定参数；只有畸形空段（如 `(int,,)`、尾逗号造成的空段）才是 `parse_error`。`--selftest` 加入 `()`、`(void)`、`(int,)`、`(int,,)` 四例。 |
| P1-2 | 设计 §4.4 L482–500；`lower.cpp:4483–4504` | 设计规则 2 调 `visible_reg_written_in_block()`，但该 helper 只跳过 `structural`，**不跳过 `manual_pre`**；设计 L499 又说“目标 ABI 要求的寄存器若同块可写但写法是 manual/structural，不可用”。当前 manual 指令在生成代码里会写 `reg = 0`（`lower.cpp:5347–5352`），按旧 helper 会把占位 0 当作可用形参证据，与设计文字相反。 | 为新一致性检查定义“目标可用写”谓词：可见写且 `!manual_pre`（structural 本来就跳过）；或者若决定沿用 S2c 证据口径，就删掉 L499 的承诺并在报告写明。补“manual 写目标寄存器 → `indirect_target_args_mismatch`”守卫（含 `visible` 掩码非零但 `manual_pre` 的指令）。 |
| P1-3 | 设计 §4.4 L483–490（“同块中位于一个 call 之前的写仍算可用（生成代码的 C++ 局部变量口径）”）；§4.4 规则 3 | 该口径对 `ecx/edx/ebx/esi/edi` 成立（生成代码按值传参、调用者局部变量不被改写），但 **`eax` 不成立**：direct/indirect call 在生成代码里都写 `eax = ...`（`lower.cpp:5078`、`lower.cpp:5201`），所以调用前的 eax 显式写和 eax 入口继承都会被 call 覆盖。规则 3 还用 `visible_reg_written_before()`，它跳过 `cdq/mul/div` 的隐藏写；若这些隐藏写改写了 edx/eax，就不能再称“入口继承”。 | 把“可用性/继承”的证据谓词写清：对 `ecx/edx/ebx/esi/edi`，写用可见+隐藏/structural 的实际写判断；对 `eax`，任何先前的 direct/indirect call（以及隐藏写）都必须让“可用/继承”失败；不要依赖只查 visible 的 helper。补“目标要求 eax，先 direct/indirect call → 不可用”“目标要求 edx，先 cdq → 不可用/不称入口继承”守卫。 |
| P1-4 | 设计 §2.3 L131–139；§2.4 L143–152 | 设计说只对可达块运行；但 `target_resolutions_` 对不可达块中的间接调用、以及 worklist 失败时的缺省值没有定义。普查 F 的根因里含 22 个“不可达”点（`indirect-target-resolution-census.md` §2 / §5）；设计 §4.6 的分类表没有“不可达”桶。若枚举默认取 `NotAttempted`，这些点会从 Unresolved 变成 NotAttempted，note/分类计数与设计表不符；若默认 Unresolved，目标索引启用时又与“NotAttempted = 不可解析形态/禁用”语义混用。worklist 失败时设计说“所有目标按 unresolved”，也没说 `call(m_mem32)/call(m_ebp32)` 是否保持 NotAttempted。 | 明确：目标索引启用时，可达块中可变形态但未解析/不可达 → `Unresolved`（走 R-A+ 后备）；只有 m_mem32/m_ebp32/禁用索引才是 `NotAttempted`。worklist 防御超限：所有可解析形态置 Unresolved 并计数，NotAttempted 形态保持 NotAttempted（或由父级另裁）。补“不可达块中的 call r32”和“worklist 失败含 m_mem32/m_ebp32”守卫，并把这两类纳入报告。 |
| P1-5 | 设计 §4.3 L465–469、§7.2 L770–773、§8.19 L859–860；`lower.cpp:5149–5198`、`5298–5334` | 设计只要求“发射期 snapshot 降级回写 `indirect_plans_[i]`，使 record/manual/incompatible 一致”。当前 `emit_indirect_call` 在 snapshot 失败时只调 `handle_manual_call`（写 manual spot），**不向 `result_.incompatible` 追加记录**；且 `handle_manual_call` 会清空 `pending_`，一次降级会使**同一函数后续**间接调用的待处理栈与 planning 不一致。§8.19 只构造单点。 | 定义降级时：①回写 `indirect_plans_[i]`（status/reason/detail/live/stack_args）；②补一条 `IncompatibleCall`（kind=indirect_call，reason 一致），使 `manual.tsv` / `incompatible.tsv` / record 三者一致；③说明后续 pending/`push_needed_` 如何重算或明确该函数后续点必须重新评估；④至少补“两个间接调用、第一个降级、第二个仍被检查”的守卫。若判定该路径在目标优先下不可达，应保证分析期已排除并给出断言，而不是只在发射期兜底。 |
| P1-6 | 设计 §3.3 L319–329；§3.4 L339–373；§8.17 L854–856 | TSV fail-closed 仍有缺口：未要求/校验 `slot_ea` 严格升序（但 emitter 对 `EmitTargetIndex.imports` 做二分）；未校验 `status=ok` 时 `proto_nargs == stack_slots`、`varargs==0`、字段数值范围；未要求 `# lst_sha256` 存在/格式；`proto_conv/proto_nargs/varargs` 在非 ok 行是否允许 `-` 未定义；未校验原型注释中声明的函数名与 `listing_name`/PE 名一致；无 `.lst` data label 时是 `label_mismatch` 还是其他状态未定义。 | 在 driver/shared parser 增加：行按 slot 升序且唯一；`status=ok` 的跨字段不变量；所有非 ok 行的占位规则；`# age-import-contracts v1`、`# pe_sha256`、`# lst_sha256` 的格式与存在性（driver 无 `.lst` 时只要求存在/格式，`--check` 负责逐字节/两 sha）；名称一致性（name import：原型声明名 = listing label = PE name；ordinal：原型声明名 = listing label，但身份仍只按 ordinal）；补对应 guard/`--selftest`。 |
| P1-7 | 设计 §2.5 L173–175 | `abs_slots` 从“PE 所有带 raw 数据的 section”取 dword，包含 `.text`/`poly` 可执行段。PE 实测：`.text` 有 1,160,704 映射字节（290,176 个 dword），可执行段合计 290,688 个 dword，全表 436,480 个 dword；若某函数把代码区内 dword 当绝对内存读，而该 dword 恰好等于某个组函数 EA，就会被误判为 `GroupFunction` 并生成 typed 间接调用（静默 fail-open）。普查的 4 个非 IAT 目标槽都在 `.data`/未命名可写段；没有理由把可执行段内容当函数指针表。 | `abs_slots` 限 `!IMAGE_SCN_MEM_EXECUTE` 的 raw-backed section（或把可执行段槽一律标 Unresolved）；构造时校验 raw 边界、按 VA 4 字节对齐；IAT 仍排除。补“代码区 dword 看起来像函数 EA 的绝对读 → Unresolved”守卫。 |
| P1-8 | 设计 §8 L809–860；§9 L862–876 | 19 类用例覆盖了 IAT、Multi、循环、栈参、extra、ABI 不可用、override、conflict、note、TSV 错配、snapshot；但缺：>64 块/长循环收敛（§28.6 明确要求）、**间接 call 自身 kill**（§8.13 只测 direct call kill；M2 把 direct+indirect 捆在一起，无法证明 indirect 分支）、写发生在调用之后/部分宽度重叠（§8.14 只测调用前 full-width 写）、不可达块、manual 写导致寄存器不可用、`eax` 被 call 覆盖、TSV 排序/跨字段/`lst_sha`/原型名、snapshot 级联。M5 把 “varargs/no_prototype 可用（或忽略 ordinal 身份）” 两个机制写在一行，预期红标签只写了 varargs；M2 同样捆 direct/indirect。 | 补上述守卫；把 M5 拆成 M5a（varargs/no_prototype 可用）与 M5b（ordinal 身份错误，守卫 #17 的 ordinal 用例应红）；M2 若保留，应分别验证 direct 与 indirect kill；新增 M8（worklist 硬上限/不收敛）、M9（去掉 abs 写失效）、M10（去掉 manual 写排除或 eax call 覆盖），每条点名具体 FAIL 标签（不能只看 exit code）。 |
| P1-9 | 设计 §0 L34–35；§5.2 L588–613；§11.3/§11.10/§11.11/§11.12 L951–979；§6.2 L660–663 | §28 已裁决：F=A、call kill 对 direct+indirect、组 ABI 门不要求 `abi_source=auto`、4 status、import 覆盖、Multi 不后备、冲突只对后备、override 优先。设计仍多处写“需要父级确认/必须先裁决/如果父级要求……”；§5.2 还把 B/C 作为可选方案，§11.3 还问 `abi_source=auto`，§11.11 还问 indirect call kill。虽然设计推荐值大多与 §28 一致，但实现/复审者会看到冲突文本。 | 按 §28 统一改文本：F 按 A 落；call kill 对所有 `Op::Call`；组 ABI 门不额外要 auto；4 status；Multi 不后备；只保留与 §28 一致的建议。把 §11.10/§11.11/§11.3/§11.12/§11.5 的“待裁决”改为“已裁决/不作”，并删除 B/C 选项或标为“§28 已否决”。 |

### P2（建议同轮或后续；不阻塞方向）

| ID | 位置 | 判据 | 建议 |
|---|---|---|---|
| P2-1 | 设计 §2.2 L109–111 | `is_self_mov_noop_insn`/`is_self_lea_noop_insn` 被标 `structural_noop`，生成代码实际不写；按“结构指令只做 gpr_write_mask 保守 kill”会杀掉 `mov edi,edi` 的值。独立扫描 B 函数发现 82 处 `mov reg,reg`（多数为入口 hotpatch；未发现落在 B 目标装载之后、调用之前，但这是语料偶然）。 | 对 `structural_noop` 不做 kill（或显式跳过）；补自移动守卫，防止未来 B 目标寄存器被误杀。 |
| P2-2 | 设计 §6.2 L665–694；§8.18 | 结构化前缀的 token 顺序、`extra_ignored` 寄存器顺序（建议按 `ecx,edx,eax,ebx,esi,edi`）、`abi=` 在 args mismatch 时写 `import_contract`/`group_abi` 还是 `unavailable`、form/read-plan 失败的 `target=` 写什么、dll/name 含 `;`/`|` 时的转义均未写死；当前旧 detail 中未出现 ` | `，但未定义防冲突。 | 把 note 前缀当稳定 ABI 写死：字段顺序、分隔符、转义/拒绝规则、每种失败路径的 `src/target/abi` 取值；补“args mismatch 的 abi 值”和“form 失败 target 值”守卫。 |
| P2-3 | 设计 §7.3 L786–787；§10 L893–908 | `regenerate.sh` 现有 `$1` 是 indirect overrides；默认传契约 TSV 后，如何显式走 S2c 对照（`-` 应该放哪个参数）没有定义；且脚本固定写 `generated/`，S2c 对照会覆盖目标优先产物。 | 定义脚本参数（如 `$1`=overrides、`$2`=contracts，`-` 禁用；或环境变量）与可选输出目录；在 §10 给出两条独立命令（目标优先 / S2c 对照）。“target_index=nullptr 对照”必须写到独立目录后再比哈希。 |
| P2-4 | 设计 §6.4 L726–736；§1 L59–60 | 新 stdout 计数若在 `target_index` 禁用时仍打印，则“行为回到 S2c（完全兼容）”对 stdout 不成立（文件 22 件可不变）。 | 明确兼容性范围：22 件逐字节 + 新 stdout 只统计或只在 target index 启用时输出；在报告/守卫中固定。 |
| P2-5 | 设计 §2.7 L246–256；§3.3 L319–329 | `EmitInput.index` 允许为 null（`lower.cpp:1911` 处理）；目标索引非 null 但 `EmitIndex` 为 null 时，group/thunk 查询必须 fail-closed，不能解引用。 | 明确 target analyzer 对 `index == nullptr` / `target_index == nullptr` 的行为；补 guard（目标索引有 import、无 EmitIndex）断言不崩且走 fallback/import 仅由 target index 决定。 |
| P2-6 | 设计 §3.1 L272–274；§3.4 L341–346 | “语料 310 槽 0 不符”不精确：310 中 3 个 ordinal 不做 label 比较，实际 name 槽是 307；实测 307/307 的 data label 等于 PE name。`label_mismatch` 在状态优先级表中也没给位置（相对 parse_error/varargs/wide）。 | 改为“307 个 name import label 全等，3 个 ordinal 不比较”；补充 label_mismatch 的优先级（建议最高，身份类 fail-closed）。 |
| P2-7 | 设计 §3.4 L349–373；§7.4 L789–793 | 原型解析的宽度启发式对多 token 类型/限定词未定义：`const LARGE_INTEGER`、`unsigned __int64`、`long long`、`long double` 的“完整标识符相等”如何实现；`()` 与 `void`（见 P1-1）；`__noreturn`（见 P0-2）。设计说“其余 typedef 假定 4 字节”，可能把未知 8 字节聚合 typedef 当 4 字节接受（已知局限，§11.2）。 | 写清“类型 token 序列归一化（去参数名/限定词/指针/数组） + 已知宽/聚合 token 任意出现即拒绝”；对已知多 token 宽类型显式处理；把未知 typedef 的 fail-open 作为已知局限写入报告，必要时对返回类型也加宽/浮点检查（见可选）。 |
| P2-8 | 设计 §7.4 L789–793；`target-resolution-census/common.py:49` | 新脚本若照抄普查 `common.py` 会硬编码 import directory RVA `0x1c1000`，且普查的 import 解析不保证与 `PeImage` 的 `OriginalFirstThunk==0` / duplicate DLL 拒绝语义一致；驱动身份核对会 fail-closed（exit 2），但脚本本身不可复现/不可移植。 | 脚本从 PE optional header 解析 import directory，按 `PeImage` 同一语义生成 `slot_ea/dll/key`；禁止硬编码 RVA；`--selftest` 覆盖 `OriginalFirstThunk==0`、ordinal、重复 DLL；`--check` 通过后再交付。 |
| P2-9 | 设计 §11.14 L983–985 | `abs_slots` 全表 436,480 项（约 3.5 MB，按 8 byte/项）；限制非可执行段后约 145,792 项（约 1.2 MB）。当前成本可接受，但不是必须全量。 | 采用 P1-7 的非可执行段限制即可显著减半以上；若进一步担心内存，可按“只收集被绝对读引用的槽”生成稀疏表（需要额外解码扫描，可选）。 |
| P2-10 | 设计 §4.1 L431；§4.6 | A 表 prose 写 `__fpmath` “`stack_offsets=0`”又写“栈 1 == pending 1”；manifest 的 `stack_offsets` 列是 `0`（一个偏移，表示 1 个栈槽）。读者可能误读为 0 槽。 | 改为“`stack_offsets=[0]`（1 槽）”；A 表用 `target_stack_n=1` 明确。 |
| P2-11 | 设计 §3.3 L319–329；§3.4 L370–372 | 设计未给 TSV `proto_nargs`/`proto_conv`/`varargs` 在 `no_prototype/parse_error/...` 行的占位值；`status=ok` 时 `proto_nargs` 与 `stack_slots` 关系也没在 driver 校验（见 P1-6）。 | 写死非 ok 行占位（建议 `-`/`-`/0 或全 `-`），并在 driver/shared parser 做跨字段校验；`--stats` 打印每状态计数。 |
| P2-12 | 设计 §4.3 L451–469 | 设计说“目标已知时不再因块首/save-like 单独阻塞”，但 `pending_lost` 仍需阻塞；当前 `pending_lost_` 对块首/join 的传播已在 S2c 修复轮实现。设计没有明确“目标 ABI 已知时，块首/save-like 的旧 ambiguous 理由是否完全不加入 detail/note”。 | 明确：target-known 分支只走新 reason 集合；旧 `block head/join/save-like/entry inherited` 文本仅 fallback 输出；target ABI unavailable/args mismatch 的 detail 不混入旧 ambiguous。补 guard 防 report 双计。 |
| P2-13 | 设计 §11.7 L964–966；§3.1 L270 | 设计说 IAT 槽 PE 初值是 import thunk 地址；本 PE 的 IAT 初值实测是 hint/name RVA（例如 `0x51d10c -> 0x1c18ef`），不是代码 thunk EA。设计只用 import 表身份、不用该值解析目标，功能上无冲突，但文档易误导实现者把 IAT 初值当 thunk 入口。 | 改为“IAT 槽 PE 初值是 hint/name RVA（本镜像），不是可调用 EA；身份只来自 PE import 表；代码 thunk 入口来自 `EmitIndex.imports`（本语料 329 个 group 入口首指令为 `jmp/call [IAT]`）”。 |

## 2. 与 §28 的差异（逐条）

1. **§28.1 F=A**：设计 §5.2 推荐 A，方向一致；但 §5.2 仍把 B/C 当选项、§11.10 仍写“必须先裁决”、§0 L34–35 仍写“F 口径待父级裁决”。§28 已裁 A，设计应删去 B/C 或标否决，并把“F 现有 29 个 auto 保留”写成已裁定事实。**不与 §28 冲突，但文本未对齐。**
2. **§28.2 call kill**：设计 §2.2 已写 direct+indirect 都 kill；§11.11 仍请父级确认。应改为“§28.2 已定”。**方向一致。**
3. **§28.3 组 ABI 门**：设计 §4.1 已复用 direct-call 门；§11.3 仍问是否只接受 `abi_source=auto`。§28 已定“不额外要求”。应删除该待裁决。**方向一致。**
4. **§28.4 status/15 列/note**：设计 §6.1/§6.2 一致；§6.2 的“第 5 个 status”只是可选，§28 已选 4。应明确不采用。**方向一致。**
5. **§28.5 import 覆盖**：**前提被语料推翻**。§28.5 的“310、287、16 非 import、B 171/1,789、ok 168/1,719、ExitProcess 无原型”中，310/171/1,789/16 基本可复现（16 是普查正则口径），但 287/23/no_prototype/ExitProcess 不是设计解析器口径；实际 import FP 形注释 290、无原型 20、B 全部有注释。需父级重裁覆盖口径与 `ExitProcess`（接受 `__noreturn` 属性则 1 点变 auto；拒绝则记 parse_error）。**这是 §28 与设计的实质冲突，必须改 §28.5 或明确采用旧口径并写明。**
6. **§28.6 worklist**：设计 §2.3 的 64/256 硬上限**直接冲突**（P0-1）；§8/§9 无对应守卫/变异。
7. **§28.7 Multi**：设计 §2.4/§4.5/§5.1/§11.15 一致（不后备、不保存候选、不折叠同身份）。**方向一致。**
8. **§28.8**：目标表达式/support/5,550 不变、冲突只对后备、`abs_slots` 对本函数写失效、TSV 错误 exit 2、snapshot 回写 plan、override 优先，设计均覆盖；但 **snapshot 还缺 incompatible 记录与级联处理**（P1-5）。**部分一致。**
9. **§28.9 复审**：本文件即独立复审；实现后还需再复审。
10. **§0 摘要的“需要父级确认的点”**：F、组 ABI 门、4 status、call kill、宽度 1,721 点等现在都有 §28 裁决；设计应把摘要改为“已按 §28 落”，只保留真正的新增待裁（如 `__noreturn` 属性、`()` 语义、不可达/失败映射）。

## 3. 必须修的设计点清单

1. **P0-1**：定义有限格与 worklist（无 64/256 硬上限）、推导防御上界、超限置 Unknown 并计数/报告；补 >64 块/长循环守卫与变异。
2. **P0-2**：处理 `__noreturn` 属性的原型（`ExitProcess`/`FreeLibraryAndExitThread`/`ExitThread`）；重算 import 覆盖（290/20 或 288/20 或 285/20+3 parse_error）、B 覆盖（171/1,789；ok 168/1,719 或 169/1,720）；修正 §3.5/§4.6/§10 与 §28.5 前提。
3. **P1-1**：写死 `()` = 0 参数；区分畸形空段；补 selftest/守卫（27 import slots / 12 B 槽 / 165 B 点；当前 6 个 auto）。
4. **P1-2/P1-3**：重写目标形参可用性/继承谓词，排除 manual/structural 写，处理 `eax` 的 call 覆盖与 `cdq/mul/div` 隐藏写；补守卫。
5. **P1-4**：定义不可达块与 worklist 失败时的 target_resolution（Unresolved vs NotAttempted）、note、计数；补守卫。
6. **P1-5**：snapshot 降级要同步 plan/record/manual/incompatible，并处理同函数后续 pending/push 级联；补 ≥2 调用守卫。
7. **P1-6**：driver/shared parser 增排序、跨字段不变量、名字一致性、`lst_sha`/版本/占位规则；补 guard。
8. **P1-7**：`abs_slots` 只取非可执行 raw section（或可执行段槽 Unresolved），并做 raw 边界/对齐校验；补代码区误命中守卫。
9. **P1-8**：补齐守卫/变异缺项（间接 call kill、写后/部分宽度、manual 写、不可达、TSV 排序/跨字段/名称、snapshot 级联、worklist cap）；M2/M5 拆分或独立断言。
10. **P1-9/P2-3**：把 §28 已裁事项从“待确认”改为“已裁定”；定义 `regenerate.sh` 双模式（默认契约 TSV / `-` S2c 对照）与独立输出目录。

## 4. 可选项（可简化或后续）

- **第 5 个 status / 自动目标状态**：§28 已选 4 个；不建议。若未来消费方只看 status，可再加，但当前 note 已够。
- **import 级 override 表**：本学期不做；当前按点 override + 契约 TSV 已能修正 `wsprintfA` 等。应避免新增第二套覆盖来源。
- **abs_slots 稀疏化**：P1-7 的非可执行段限制后约 1.2 MB；若仍担心内存，可改为只收集被绝对读引用的槽（需要额外解码扫描），但会增加复杂度和扫描成本，当前不必。
- **返回类型检查**：当前契约只检查参数宽度；B 的 171 槽实测没有宽/浮点返回（只有 `wsprintfA` 非 stdcall），无当前覆盖影响。可作为后续 hardening：`wide_or_aggregate` 也覆盖返回类型，或在报告明确“返回类型不建模”。
- **新 stdout 计数**：建议只在 `target_index` 启用时输出，或明确属于兼容性扩展；不要改变 S2c 对照的可见输出。
- **`--check`/`--selftest` 纳入验收命令**：设计已列；建议报告附 stdout 计数（310/290/20 等）与 sha256，不以 CTest 替代命令证据。
- **A 表 `stack_offsets=[0]` 措辞**、`label_mismatch` 优先级、`proto_nargs` 占位值等文本项：可随本轮修正，不必另立单。

## 5. 守卫/变异覆盖评估（对照 §8/§9）

### 5.1 覆盖到的风险（19 类用例）

- IAT m_abs32 / r32 同块 / 跨块前驱合并（#1–#3）覆盖 B 主要形态与 `Multi` 的 manual_ambiguous 不后备。
- 循环定点（#4）覆盖“循环前装载、回边改写具体值 → Multi / Unknown → Unresolved”，但没有 >64 块/长循环；若实现为 worklist，需要额外用例。
- PE 初值组函数与入口继承（#5）覆盖 A 的主要路径，但没有 `eax` 被 call 覆盖、隐藏写阻断继承、manual 写不可用。
- 栈参一致/不一致/宽度/丢失（#6）、extra 忽略（#7）、目标寄存器冲突/缺寄存器（#8）、块首/save-like（#9）覆盖 §27.4/§27.5 要点。
- 目标 ABI 不可用（#10）、override（#11）、Unresolved/NotAttempted 后备（#12）覆盖来源分流。
- 直接 call kill（#13）覆盖 eax 被 direct call 杀掉、ebx 保留；但**没有间接 call kill**（§28.2 对 indirect 同样 kill；设计表内也写 indirect），也没有“间接 call 之后 ecx/edx 目标丢失”。
- AbsSlot 写失效（#14）只测调用前 full-width 写；没有调用后写、部分宽度重叠、IAT 写、写后仍应失效的整函数扫描。
- 组外代码（#15）、同槽冲突范围（#16）、TSV 错配/ordinal（#17）、note 前缀（#18）、snapshot 降级（#19）覆盖主要合同，但 #17 未覆盖排序/跨字段/`lst_sha`/原型名；#19 未覆盖级联与 incompatible 记录。
- **缺失**：不可达块；worklist 防御上限/失败计数；`EmitInput.index==nullptr`；manual 写导致目标形参不可用；`eax` 继承；`()` 零参数；`self-mov` structural_noop；多调用 snapshot 级联。

### 5.2 变异 M1–M7

- **M1**（目标寄存器当独立形参）机制命名，守卫 #8 可红。
- **M2**（去掉 direct/indirect call kill）机制命名，但 #13 只测 direct 分支 eax；若实现只保留 direct kill 的回归、indirect kill 丢失，M2 无法证明；应拆 M2a/M2b 或补 indirect 用例。
- **M3**（join 不同具体值取第一个）机制命名，守卫 #3/#4 可红；但若实现用“取第一个”而仍保留 Unknown 规则，需确保守卫走两个 concrete 前驱，不是 Unknown 前驱。
- **M4**（extra ecx/edx 当冲突）机制命名，守卫 #7 可红。
- **M5**（varargs/no_prototype 契约当可用，**或忽略 ordinal 身份**）**两个机制捆在一起**；预期红标签只写“varargs contract is unavailable”，无法证明 ordinal 分支。拆 M5a（契约状态可用）/M5b（ordinal 身份错配 → exit 2 或目标不 Import）。
- **M6**（冲突分组不跳过 resolved，或 emitter 对 resolved 仍查 conflict）机制命名，守卫 #16/#17 可红；注意 emitter 与 driver 两处需分别变异，否则只测到一半。
- **M7**（可选，目标 ABI 已知仍执行块首/save-like 阻塞）机制命名，守卫 #9 可红。
- **缺失变异**：worklist 硬上限/不收敛（对应 P0-1）、AbsSlot 写失效删除（#14）、ordinal 身份（拆自 M5）、manual 写排除或 eax call 覆盖（P1-2/P1-3）。§28.6 要求 worklist 机制至少有一个能红的变异，当前不满足。
- 设计已要求“失败标签具体、不是只看 exit code”，这点正确；实现报告需列出每个变异实际失败断言。

## 6. 复杂度边界、静默 fail-open / 欠计

**边界内**：设计只做六寄存器有限值传播、绝对槽初值、PE import 身份、寄存器复制/常量/lea、前驱合并/循环定点；不做 points-to、对象/vtable/类型、SSA、跨函数、表索引、运行时校验。与 §25 用户方向一致。新增复杂度（有限 worklist、PE abs 表、import 契约 TSV/脚本、note 前缀）都服务于“目标优先 + 显著特征专用探测”，没有超出 §25 的边界。

**静默 fail-open / 欠计风险（按严重度）**：

1. **P0-1 worklist 硬上限**：超限静默回到 R-A+，会把目标 ABI 可用的点重新按调用点推断；违反 §28.6，且无计数。必须改。
2. **P1-7 可执行段 abs 槽**：可能把代码 dword 当函数指针（假阳性 typed call），是真正的静默错 ABI 渠道；限制非可执行段。
3. **P1-2 manual 写寄存器**：manual 占位生成 0，若仍算“同块显式写”，目标 ABI 会把 0 当形参，可能静默生成错误调用签名；必须排除。
4. **P1-3 eax 被 call 覆盖 / 隐藏写**：把 return/隐藏结果当入口值，可能把不满足“入口继承”的点自动；必须让继承判断看到实际写。
5. **P1-4 不可达/失败映射**：只影响 note/分类/报告，但会让验收对账误判；必须定义。
6. **P1-5 snapshot 降级**：record auto 但代码 manual 的不一致（父级 §28.8 已点名）；且级联可能让后续 points 的 pending 与 planning 不一致。必须补 incompatible/级联。
7. **P1-6 TSV 校验**：若 driver 只看列数/身份，不校验排序/跨字段/名称，错误 TSV 可能静默给出错误 stack_slots；共享 parser 的 fail-closed 必须补。
8. **已知接受局限**：PE 静态初值不跟踪其他函数/指针/loader 写（§11.7）、`.lst` 转写误差、未知宽 typedef 按 4 字节、IAT 运行期改写不感知、无运行时目标校验。这些已被设计披露/父级接受，但报告必须写清；不要把 E 写成已解决。
9. **欠计来源**：collapsed/ndisasm 与实际 ranges 差异（§11.6）、manual_pre/structural 对目标状态的保守 kill、自移 struct_noop、`EmitIndex.imports` 只覆盖 group thunk（本语料 329 个 group 入口首指令为 jmp/call [IAT]，路径非空）、TSV 原型属性/`()` 解析。验收必须逐点与 `sites.tsv` 对账；不要用设计期数字代替实现后读数。

**正向核对（与设计一致）**：

- 目标解析插入点：`run()` 当前顺序 `check_instruction`（`lower.cpp:6279–6280`）→ `compute_pending_flow`（6283）→ `analyze_indirect_calls`（6284）；设计放在 `check_instruction` 之后 / `analyze_indirect_calls` 之前可行；whole-manual 函数在更早返回。`states_.manual_pre` 在 `check_instruction` 后可用；`structural`/`manual_pre` 判定与设计一致。
- pending 流不变的前提成立：目标可用且一致要求 `stack_args == pending.size()`；S2c auto 本来就消费全部 pending；目标 manual 也清 pending/deferred。target-first 不改变 `compute_pending_flow` 的既有顺序；但 snapshot 级联（P1-5）除外。
- 冲突：S2c 77 槽/1,251 点（76 个 IAT 槽 + `0x0055E1B4` 4 个 F 点）；目标优先后仅 `0x0055E1B4` 保留；驱动 group 过滤 resolved、emitter 只在 Unresolved/NotAttempted 查 `conflict_slots_` 的方向正确。
- B 目标 r32 寄存器实测 `edi 190 / esi 142 / ebx 88`；direct/indirect call 的 eax/ecx/edx kill 不影响 B 目标；与 §11.1 一致。
- B 函数未发现绝对写目标 IAT 槽（独立扫描 `.lst`/range 指令；`0x55E1B4` 等 A/F 槽也未见本函数绝对写），因此 §2.5 的整函数写失效不改变当前 A/B 计数；但若未来有写，目标会 Unresolved，报告必须逐点解释。

## 7. 计数预估独立核对

### 7.1 结论表

| 项目 | 设计值 | 独立核对 | 结论 |
|---|---:|---|---|
| PE import slots | 310 | 310（307 name + 3 ordinal） | ✅ |
| name import label 与 PE name 一致 | 310/0 不符 | 307/307 一致；3 ordinal 不比较 | ⚠️ 措辞应为 307 个 name 槽 |
| ordinal slots / B 点 | 3 / 11 | 3 / 11（`#7/#8/#9`，标签 SysStringLen/VariantInit/VariantClear） | ✅ |
| `.lst` 函数指针注释总数（普查正则） | 303 | 303（import 287 + 非 import 16） | ✅（但口径是普查正则） |
| import 槽有 FP 形注释 | 287 | **290**（设计解析器形状：含 `*` 的顶层声明组 + 参数组；追加 3 个 `__noreturn`）；普查正则为 287 | ❌ 设计口径不一致 |
| import 槽 no_prototype | 23 | 普查正则 23；设计解析器形状 **20** | ❌ |
| B 用槽有原型注释 | 1,788/1,789 点 | **171/171 槽、1,789/1,789 点** 有 FP 形注释 | ❌（ExitProcess 有原型） |
| B `ok` 槽 / 点 | 168 / 1,719 | 若以“ExitProcess 无原型”为口径：168/1,719；若接受 `__noreturn` 属性：169/1,720；若拒绝属性：168/1,719 + 1 parse_error | ⚠️ 条件化 |
| B varargs / wide | 1/67、1/2 | 1/67、1/2 | ✅ |
| B 171 槽 / 1,789 点 | ✅ | ✅ | ✅ |
| B 当前 status | 未列 | 212 auto / 1,577 manual_ambiguous | 参考 |
| B auto→manual 的 8 点 | 未列 | wsprintfA 5 + SetFilePointerEx 2 + ExitProcess 1（若接受 ExitProcess 属性则 7） | 报告应列出 |
| `()` 零参数 import 槽 / B 槽 / B 点 | 未列 | 27 / 12 / 165（其中当前 6 个 auto） | 必须定义 `()`=0 |
| B r32 目标寄存器 | 未列 | edi 190 / esi 142 / ebx 88 | ✅ 与设计 §11.1 一致 |
| 全量 before status | 2,377 auto / 1,941 ambiguous / 7 unsupported | 4,325 行：2,377 / 1,941 / 7 | ✅ |
| E/F 后备 | E 2,427（auto 2,134/manual 293）、F 107（auto 29/manual 78） | 一致；F 手动=71 ambiguous+7 unsupported；E/F 旧 reason 268/96/7 | ✅ |
| A/C/D | A 2（1 auto/1 unavailable）、C 0、D 0 | 一致；`__fpmath` manifest `stack_offsets=[0]`（1 槽）；`___DestructExceptionObject` 不可靠 | ✅（P2-10 措辞） |
| 冲突槽 | 77→1 | 77 槽/1,251 点；76 IAT + `0x55E1B4`（4 点）；目标优先后仅该槽保留 | ✅ |
| `incompatible_calls` | 9,676→8,402 | 9,676 数据行；按设计 302 B manual 计算 8,402；若接受 ExitProcess 属性则 8,401 | ⚠️ 条件化 |
| 设计附录联表脚本结果 | B_auto 1,487 等 | 复现：B_auto 1,487、B_args_count 161、B_args_lost 71、B_abi_varargs 67、B_abi_wide 2、B_abi_no_proto 1、A auto 1/unavail 1、E 2,134/293、F 29/71/7 | ✅（但它使用普查弱正则/`rfind`，不是设计解析器） |
| import 注释 16 个非 import | 16 | 普查正则 16；设计解析器形状按“含参数组”为 13；按宽泛“任意括组含 *”为 25 | ⚠️ 统计域需定义；不影响 import 合同 |
| group import thunk 入口 | 未列 | 329 个 group 入口首指令为 `jmp/call [IAT]` | 设计 thunk 路径非空；可补报告 |

### 7.2 关键证据

- `ExitProcess` 原型在 `.lst:406525`（`void (__stdcall __noreturn *ExitProcess)(UINT uExitCode)`），数据行 `.lst:406526`；B 点 `sites.tsv:3554`（call_ea `0x004EE0E4`，当前 `auto_inferred`，stack_args=1、ecx=1）。`FreeLibraryAndExitThread` `.lst:406539`、`ExitThread` `.lst:406553` 同为 `__stdcall __noreturn`。
- `.lst` 的 `()` 例：`.lst:406333` `UINT (__stdcall *GetOEMCP)()`、`.lst:406335` `GetACP`、`.lst:406341` `IsDebuggerPresent`。
- `SetFilePointerEx` 原型 `.lst:406483`：按参数宽度规则命中 `LARGE_INTEGER`（by value）而非 `PLARGE_INTEGER`，2 个 B 点，符合设计；`wsprintfA` `.lst:406719` 为 `int (*)(_DWORD, const char *, ...)`，67 点，符合 varargs。
- 设计期望的 import 覆盖更正（设计 L399–404）本身只对了一半：**303 总数含 16 个非 import 地址是对的；但“IAT 槽有原型 287/310”是按普查正则的读数**。按设计自己的原型解析器，还应计上 3 个 `__noreturn` 槽，得到 290/310；B 也不再是 1,788/1,789。
- 设计附录脚本的 `contract()` 使用了普查的 `rfind(')(')` 和弱正则，且状态优先级是 varargs > wide > non_stdcall，而设计 §3.4 写的是 varargs > non_stdcall > wide；本语料无同时命中非 stdcall+wide 的 import，所以结果未变，但它不能替代设计解析器作为最终口径。
- 当前 `generated/` 的 22 件、4,325 个间接调用、77 个冲突槽、`incompatible` 9,676 数据行与设计 before 数字一致；目标优先后应以实际重生成替换所有预估（设计已声明，正确）。

### 7.3 复现口径（只读）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
# 1) 普查总计与分类
python3 .tmp/age-codegen/target-resolution-census/summarize.py
# 2) 当前生成物 status
python3 - <<'PY'
import csv, collections
rows=list(csv.DictReader(open('.tmp/age-codegen/generated/indirect_calls.tsv'), delimiter='\t'))
print(len(rows), collections.Counter(r['status'] for r in rows))
PY
# 3) import/原型/`__noreturn`/`()` 核对（只读 common.parse_lst）
#    要点：
#    pe.iat_slots = 310；对每个 slot 的 data_comments 找
#      “第一个顶层括号组含 *、紧跟参数括号组” 的原型注释
#    import FP 形 = 290；no_prototype = 20；B 171/171 槽 = 1,789/1,789 点
#    3 个 __noreturn：.lst 406525/406539/406553；B 的 ExitProcess 点：sites.tsv:3554
PY
```

## 8. 最终意见

设计的主干（有限值传播、PE import 身份、目标 ABI 优先、调用点只做一致性检查、4 status/15 列/note、后备与 override、冲突只对后备）与 §25/§27/§28 的方向一致，复杂度没有越界；但 **P0-1（worklist 硬上限与缺少守卫）** 和 **P0-2（import 原型覆盖/ExitProcess 口径）** 必须先改设计/请父级重裁，**P1-1 至 P1-9** 必须在实现前写死判据并补守卫，否则会出现“设计数字可复现但实现口径不同导致验收对不上/静默 fail-open”的风险。结论：**需修改**。
