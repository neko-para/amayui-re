# SEH/EH 相关 manual 负担盘点（survey）

- 工作树：`E:\Projects\amayui-re`（main），HEAD `a1fef4a9`（`git rev-parse --short HEAD`）。
- 日期：2026-12-28。
- 性质：只读取证。本文件只基于现有源码 / 冻结输入 / 本地生成物；取证期间未改任何 tracked 文件、未 build、未跑写盘测试（本次落档 `docs` 与本文件除外）。
- 落档：本文件由 `.tmp/seh-recognition/survey.md` 迁入 `docs/05-redesign/2026-12-28-seh-recognition/`（2026-12-28）。证据快照基线 `a1fef4a9`；落档时 main HEAD 为 `72ea8fd8`（`fix(age-engine): define static 8/16-bit shift flags in body emitter`），本文件**未**针对该提交重新生成/复核读数；读数日期与命令见正文。
- 父级裁决与设计方案：见同目录 `design.md`（尤其是 §0 `父级裁决（2026-12-28，定稿）`）。
- 主证据：`apps/age-engine/generated/{manifest,manual,incompatible}.tsv` 与 `functions_*.cpp`（2026-12-28 01:27 生成的本地快照，gitignored）。该快照与 `CTX.md` §2 的 `a1fef4a9` 读数逐项一致（见 §2.1），按当前 HEAD 的生成物使用。
- 语料证据强度：`.lst` 里大量 EH 运行时函数是 `COLLAPSED`（只有符号/大小，没有指令）。因此**指令级**事实全部以 PE 字节的生成物（`generated/`）和 TSV 为准；`.lst` 只用来读符号、thunk 属性、chunk 归属注释（例如 `sub_4137D1` 的 `Attributes: thunk`、`sub_4EFB42`/`sub_4EFB51` 的指令、`label_004E7034`/`label_004EFF86` 的 chunk 注释）。凡仅来自 collapsed 符号的，不写成指令级结论。

## 0. 结论速览

| 项目 | 读数 | 口径 |
|---|---:|---|
| 函数组总数 | **5,550** | `generated/manifest.tsv` 数据行 |
| manual 行总数 | **582** | `generated/manual.tsv` 数据行 |
| status：auto / local_manual / host_override | **5,243 / 180 / 127** | manifest `status` 列 |
| status_manual_function | **0** | 同上 |
| strict 快照（`--optimistic-indirect-pending` 关） | 632 行 / auto 5,226 / local 197 / host 127 | `.tmp/gen-strict` |
| **SEH/EH 运行时/原语/碎片（本盘点口径，共 52 个组）** | **154 行**（其中 42 个 manual 函数；P0 的 10 个 host_override 为 0 行） | 见 §1、§2 |
| 其中 P1（12 函数） | **66 行** | 见 §2.2 |
| 其中 P2（C++ EH + `__ExceptionPtr`，19 函数） | **48 行** | 见 §2.2 |
| 其中 `sub_4137D1` | **9 行** | 见 §2.2 |
| 其中“其他 EH/SEH 运行时/碎片”（10 函数） | **31 行** | 见 §2.2 |
| CTX 剩余计划（P1+P2+`sub_4137D1`） | **123 行 / 32 函数** | 与本文差 31 行 / 10 函数 |
| 含 EH 痕迹但**不属于** EH 运行时原语的 manual 函数 | **25 函数 / 100 行** | `fs:[0]` / `_CxxThrowException` / EH prolog 形状；manual 行是普通 lowering gap，见 §2.5 |
| 其余非 EH manual 函数 | **113 函数 / 328 行** | 180 − 42 − 25 = 113；582 − 154 − 100 = 328 |

关键结论：

1. **当前 EH/SEH 运行时原语/碎片的 manual 负担是 154 行 / 42 个 manual 函数**（另 10 个 P0 host_override 已 0 行）。它在 582 行里占 26.5%；在 180 个 manual 函数里占 23.3%。strict 模式下此 154 行、42 函数**完全不变**（见 §2.1）。`[已核]`
2. CTX 的 P1+P2+`sub_4137D1` = 123 行没有覆盖同一族的另 **31 行 / 10 函数**（`__XcptFilter`、`__global_unwind2`、`__87except`、`_EH4_CallFilterFunc`、`_EH4_TransferToHandler`、`sub_4EFB42`、`sub_4EFB51`、`label_004E7034`、`sub_4E7039`、`label_004EFF86`）。建议并入同一批。`[已核]`（数字）/ 纳入范围 `[待核]`（需父级定）
3. **当前 main 的 SEH/EH prolog/epilog 正常路径识别是有效的**：按 PE 字节扫描，147 个组入口精确匹配 prolog helper 形态（`__SEH_prolog4` 38、`__EH_prolog3` 94、`__EH_prolog3_catch` 11、`__EH_prolog3_GS` 3、`__EH_prolog3_catch_GS` 1），其中 132 个 `emitted_auto`、1 个 host_override、14 个 `emitted_local_manual`；14 个 manual 的 41 行全部是普通路径/调用 ABI gap，不是 prolog 识别失败（§3.5）。`[已核]`
4. **最大的机制缺口不是“EH 函数本体不能 lowering”，而是三类叠加**：
   - **调用/尾跳到 EH 运行时被当普通 guest 调用**（20 行 `callee_abi_unsupported` 及连锁的 `call_args_unconsumed`/`push_surplus`）；
   - **thunk/隶属边界没被识别**（`sub_4137D1` 的 extent 跟到 0x4138C8，把 `sub_412290` 的 epilogue 拉进来，9 行；`__NLG_Notify1` 跳到另一个组内部的 0x5069F0，`unknown_target`；`__unwind_handler` 跳到独立 1 字节组 `_uh_return`，`unknown_target`）；
   - **host override 只解决了“本体不生成”，没解决“被调用时 ABI 可靠”**：P0 已 host-override 的 `__local_unwind4`/`__local_unwind2` 仍被 `call_gate_reliable()` 判为 unreliable，调用它们的 `_seh_longjmp_unwind4`/`_EH4_LocalUnwind`/`__unwind_handler` 照样 manual（§3.3）。`[已核]`
5. **没有发现与“不支持异常、触发点直接 abort”相抵触的硬反证**。运行时 import 契约已经把 `kernel32!RaiseException` 与 `kernel32!RtlUnwind` 实现成“打诊断后 abort”（`shim/contracts/implemented.tsv`；`kernel32_locale_misc.cpp`），`_CxxThrowException` 当前 emit 成 `rt::shim_RaiseException(...)`，本身 0 manual 行。`[已核]`

## 1. 分类口径与可复跑读数

### 1.1 “SEH/EH 相关”的判定（不是按名字猜）

本盘点把以下两类算作 **SEH/EH 负担**：

- **A 类：EH/SEH 运行时原语、其编译器生成 helper、运行时 continuation/碎片**。判定用**显式 EA 集合**（下表），不依赖符号文本；EA 是本 PE 的固定地址。
- **B 类：EH 标记/边界造成的 manual**。指 A 类函数内部因 `extent/CFG/ABI/lowering` 产生的行，不包含普通函数里含 `fs:[0]` 的普通 lowering gap。

**显式 EA 集合（52 个组）**如下（分组即 §2.2 的 P0/P1/P2/sub_4137D1/Other）：

- P0（10，`abi/host-overrides.tsv` 行 121–130）：`0x00505AF0 __except1`、`0x004F1230 __SEH_prolog4`、`0x00505F40 __local_unwind4`、`0x004EFAF5 __EH_prolog3_catch_GS`、`0x00506935 __local_unwind2`、`0x004EFABF __EH_prolog3_GS`、`0x004EFA89 __EH_prolog3_catch`、`0x004EFA56 __EH_prolog3`、`0x004EFB2E __EH_epilog3`、`0x004F1275 __SEH_epilog4`。
- P1（12）：`0x005068F0 __unwind_handler`、`0x004F142E __call_reportfault`、`0x004E7480 __alloca_probe`、`0x004EEB20 __alloca_probe_16`、`0x004EEB36 __alloca_probe_8`、`0x005069DC __NLG_Notify1`、`0x005069E5 __NLG_Notify`、`0x00506A04 __NLG_Call`、`0x004F1290 SEH_505240`、`0x00506016 _seh_longjmp_unwind4`、`0x0050607B _EH4_LocalUnwind`、`0x00505BBA __except2`。
- P2（19）：`0x004E7094 ___CxxFrameHandler3`、`0x004E70CA CatchGuardHandler`、`0x004E70FD _CallSETranslator`、`0x004E71D4 TranslatorGuardHandler`、`0x004E7273 _GetRangeOfTrysToCheck`、`0x004EFD38 ___FrameUnwindToState`、`0x004EFEE8 IsInExceptionSpec`、`0x004EFF5E CallUnexpected`、`0x004F0143 ___BuildCatchObjectHelper`、`0x004F02C2 ___BuildCatchObject`、`0x004F03C2 FindHandlerForForeignException`、`0x004F04C9 FindHandler`、`0x004F0F00 _CallSettingFrame`、`0x004E7007 _JumpToContinuation`、`0x004E7339 __FindAndUnlinkFrame`、`0x0050C2BA __ExceptionPtr::_CallCopyCtor`、`0x0050C46C __ExceptionPtr::~__ExceptionPtr`、`0x0050CA1F __ExceptionPtr::_CopyException`、`0x0050C87B shared_ptr<__ExceptionPtr>::reset`。
- `sub_4137D1`（1）：`0x004137D1 sub_4137D1`。
- Other（10）：`0x004FA18A __XcptFilter`、`0x005068D0 __global_unwind2`、`0x00506F87 __87except`、`0x00506032 _EH4_CallFilterFunc`、`0x00506049 _EH4_TransferToHandler`、`0x004EFB42 sub_4EFB42`、`0x004EFB51 sub_4EFB51`、`0x004E7034 label_004E7034`、`0x004E7039 sub_4E7039`、`0x004EFF86 label_004EFF86`。

**未计入 52 组的 EH 运行时 0 行组**（设计要覆盖、不影响本盘点）：`_CxxThrowException`、`___InternalCxxFrameHandler`、`CallCatchBlock`、`CatchIt`、`_CallCatchBlock2`、`_UnwindNestedFrames`、`_GetRangeOfTrysToCheck`（已在 P2）等；此外 `__uncaught_exception`、`std::current_exception`、`terminate`、`unexpected`、`_set_se_translator`、`__CxxUnhandledExceptionFilter`、`_UnwindNestedFrames`、`__ArrayUnwind`、`__IsExceptionObjectToBeDestroyed`、`__DestructExceptionObject`、`ExFilterRethrow`、`___FrameUnwindFilter`、`___TypeMatch` 等在 manifest 中为 `emitted_auto`、0 行。`[已核]`

### 1.2 复跑命令（本机 / 当前生成物）

```powershell
cd E:\Projects\amayui-re
git rev-parse --short HEAD                                   # a1fef4a9
(Get-Content apps/age-engine/generated/manifest.tsv).Count  # 5551 -> 5550 data rows
(Get-Content apps/age-engine/generated/manual.tsv).Count    # 583  -> 582 data rows
rg -c "^HOST" apps/age-engine/abi/host-overrides.tsv         # 127
rg -c "crt_eh_runtime" apps/age-engine/abi/host-overrides.tsv # 10
```

逐 EA 的行数（例）：

```powershell
rg '^0x004F1290\t' apps/age-engine/generated/manual.tsv | Measure-Object | % Count   # 10 (SEH_505240)
rg '^0x005068F0\t' apps/age-engine/generated/manual.tsv | Measure-Object | % Count   # 11 (__unwind_handler)
rg '^0x004137D1\t' apps/age-engine/generated/manual.tsv | Measure-Object | % Count   # 9  (sub_4137D1)
```

分类合计是上表 52 个 EA 的 `manual.tsv` 行数求和（P0=0、P1=66、P2=48、sub_4137D1=9、Other=31）；`manifest.tsv` 的 `status` 列给出 5243/180/127。本次读数也可由下面这条最小 Node 脚本复核（只读两个 TSV，不写盘）：

```powershell
@'
const fs=require("fs");
const man=fs.readFileSync("apps/age-engine/generated/manifest.tsv","utf8").replace(/\r/g,"").split("\n").filter(Boolean);
const h=man[0].split("\t"); const rows=man.slice(1).map(l=>{const c=l.split("\t");const o={};h.forEach((k,i)=>o[k]=c[i]);return o;});
const st={}; for(const r of rows) st[r.status]=(st[r.status]||0)+1;
const m=fs.readFileSync("apps/age-engine/generated/manual.tsv","utf8").replace(/\r/g,"").split("\n").filter(Boolean).slice(1).map(l=>l.split("\t"));
const by={}; for(const c of m) by[c[0]]=(by[c[0]]||0)+1;
console.log(rows.length, m.length, st);
'@ | node -
```

> 注：`generated/` 是 gitignored 的本地生成物；`regenerate.sh` 的默认输出路径是 `apps/age-engine/generated`，输入固定为 `groups.tsv` / `group-ranges.tsv` / `manual-overrides.tsv` / `import-contracts.tsv` / `indirect-overrides.tsv` / `host-overrides.tsv`。本文件没有重新生成。

## 2. 盘点

### 2.1 总量与同步性

| 文件/读数 | 读数 | 证据 |
|---|---:|---|
| `generated/manifest.tsv` 数据行 | 5,550 | `(Get-Content ...).Count` → 5551 |
| `generated/manual.tsv` 数据行 | 582 | `(Get-Content ...).Count` → 583 |
| manifest status | auto 5,243 / local 180 / host 127 / manual_function 0 | manifest 第 6 列 |
| `CTX.md` §2 同项 | auto 5,243 / local 180 / host 127 / manual_rows 582 | `CTX.md` 与生成物逐项一致 |
| strict 快照 `.tmp/gen-strict` | 632 行 / auto 5,226 / local 197 / host 127 | 同口径；与 CTX 严格模式读数一致 |
| strict 中本盘点 52 组 | **154 行 / 42 manual 函数（与 optimistic 相同）** | 同口径筛选 `.tmp/gen-strict/manual.tsv` |

> 结论：生成的 582 行 / 180 函数是**当前 HEAD 的 optimistic 模式**；EH/SEH 子集的 154 行在 strict 模式下不变，说明这 154 行不是由 `--optimistic-indirect-pending` 引入的。`[已核]`

### 2.2 分类合计与 reason 分布

| 组别 | 函数数 | manual 行 | 主要 reason（次数） |
|---|---:|---:|---|
| P0（host_override） | 10 | 0 | — |
| P1 | 12 | **66** | `push_cross_block` 1; `callee_abi_unsupported` 7; `call_args_unconsumed` 14; `push_surplus` 12; `esp_relative` 8; `unknown_target` 2; `frame_modified` 2; `form_unsupported` 6; `op_unsupported` 1; `pop_without_push` 4; `frame_slot_unknown` 1; `arg_address_taken` 4; `frame_register_read` 2; `atomic_op` 1; `indirect_target_ambiguous` 1 |
| P2 | 19 | **48** | `callee_abi_unsupported` 13; `push_cross_block` 18; `frame_modified` 7; `frame_register_read` 3; `op_unsupported` 3; `indirect_jump` 2; `pop_without_push` 2 |
| `sub_4137D1` | 1 | **9** | `pop_without_push` 5; `frame_slot_unknown` 2; `frame_register_read` 2 |
| Other（10 函数，不含 `sub_4137D1`） | 10 | **31** | `push_cross_block` 5; `pop_without_push` 6; `call_args_unconsumed` 5; `push_surplus` 1; `call_args_mismatch` 1; `frame_slot_unknown` 6; `frame_modified` 2; `frame_register_read` 2; `op_unsupported` 1; `atomic_op` 1; `indirect_jump` 1 |
| **合计** | **42 manual 函数（+10 host）** | **154** | 全 52 组聚合：`push_cross_block` 24; `callee_abi_unsupported` 20; `call_args_unconsumed` 19; `pop_without_push` 17; `push_surplus` 13; `frame_modified` 11; `frame_slot_unknown` 9; `frame_register_read` 9; `esp_relative` 8; `form_unsupported` 6; `op_unsupported` 5; `arg_address_taken` 4; `indirect_jump` 3; `atomic_op` 2; `unknown_target` 2; `call_args_mismatch` 1; `indirect_target_ambiguous` 1 |

> 表内 Other 行的括号说明是为了避免把 `sub_4137D1` 重复加；**Other 10 函数 = 31 行**，`sub_4137D1 = 9 行`。Other 10 函数的 reason 分布为：`push_cross_block` 5、`pop_without_push` 6、`call_args_unconsumed` 5、`push_surplus` 1、`call_args_mismatch` 1、`frame_slot_unknown` 6、`frame_modified` 2、`frame_register_read` 2、`op_unsupported` 1、`atomic_op` 1、`indirect_jump` 1（合计 31）。`[已核]`
>
> **与 CTX 的对应**：CTX 记 P1 = 12 函数 / 66 行、P2 = 18 函数 / 48 行、`sub_4137D1` = 9 行。本盘点 P1 行数 66 与 CTX 完全一致；给定的 8 个具名 P1 函数（`__unwind_handler` 11、`__call_reportfault` 10、`__alloca_probe*` 10、`__NLG_*` 5，共 36 行 / 8 函数）之外还需 4 函数 / 30 行，正好等于 `SEH_505240` 10 + `_seh_longjmp_unwind4` 9 + `_EH4_LocalUnwind` 9 + `__except2` 2 —— 故本文件的 P1 成员是**按行数反推的候选**，成员本身 `[待核]`。P2 的“其余 C++ EH + `__ExceptionPtr`”自然集合为 19 函数 / 48 行（行数也与 CTX 完全一致，函数数多 1），说明 CTX 的 P2 函数计数可能排除了某一个 1 行函数或把某个 label/合并项算了不同口径；**精确成员 `[待核]`**。

### 2.3 逐函数清单（EA / 符号 / status / manual 行 / primary+分布）

**P1（12 函数 / 66 行）** `[已核]`（EAs + 行数来自 `manual.tsv`；符号来自 `groups.tsv`）

| EA | 符号 | rows | primary | 分布 |
|---|---|---:|---|---|
| 0x005068F0 | `__unwind_handler` | 11 | `esp_relative` | esp_relative=4, unknown_target=1, frame_modified=1, call_args_unconsumed=2, push_surplus=2, callee_abi_unsupported=1 |
| 0x004F142E | `__call_reportfault` | 10 | `form_unsupported` | form_unsupported=6, op_unsupported=1, pop_without_push=1, frame_slot_unknown=1, arg_address_taken=1 |
| 0x004E7480 | `__alloca_probe` | 6 | `arg_address_taken` | push_cross_block=1, arg_address_taken=1, frame_register_read=1, pop_without_push=1, atomic_op=1, esp_relative=1 |
| 0x004EEB20 | `__alloca_probe_16` | 2 | `arg_address_taken` | arg_address_taken=1, callee_abi_unsupported=1 |
| 0x004EEB36 | `__alloca_probe_8` | 2 | `arg_address_taken` | arg_address_taken=1, callee_abi_unsupported=1 |
| 0x005069DC | `__NLG_Notify1` | 3 | `call_args_unconsumed` | call_args_unconsumed=2, unknown_target=1 |
| 0x005069E5 | `__NLG_Notify` | 1 | `frame_register_read` | frame_register_read=1 |
| 0x00506A04 | `__NLG_Call` | 1 | `indirect_target_ambiguous` | indirect_target_ambiguous=1 |
| 0x004F1290 | `SEH_505240` | 10 | `call_args_unconsumed` | call_args_unconsumed=4, push_surplus=4, callee_abi_unsupported=2 |
| 0x00506016 | `_seh_longjmp_unwind4(x)` | 9 | `call_args_unconsumed` | esp_relative=1, frame_modified=1, call_args_unconsumed=3, push_surplus=3, callee_abi_unsupported=1 |
| 0x0050607B | `_EH4_LocalUnwind(x,x,x,x)` | 9 | `call_args_unconsumed` | esp_relative=2, call_args_unconsumed=3, push_surplus=3, callee_abi_unsupported=1 |
| 0x00505BBA | `__except2` | 2 | `pop_without_push` | pop_without_push=2 |

**P2（19 函数 / 48 行）** `[已核]`

| EA | 符号 | rows | primary | 分布（仅列非零） |
|---|---|---:|---|---|
| 0x004E7094 | `___CxxFrameHandler3` | 1 | `op_unsupported` | op_unsupported=1 |
| 0x004E70CA | `CatchGuardHandler(...)` | 1 | `op_unsupported` | op_unsupported=1 |
| 0x004E70FD | `_CallSETranslator(...)` | 1 | `frame_register_read` | frame_register_read=1 |
| 0x004E71D4 | `TranslatorGuardHandler(...)` | 4 | `frame_modified` | op_unsupported=1, frame_modified=2, indirect_jump=1 |
| 0x004E7273 | `_GetRangeOfTrysToCheck(...)` | 2 | `callee_abi_unsupported` | callee_abi_unsupported=2 |
| 0x004EFD38 | `___FrameUnwindToState` | 2 | `callee_abi_unsupported` | callee_abi_unsupported=2 |
| 0x004EFEE8 | `IsInExceptionSpec(...)` | 1 | `callee_abi_unsupported` | callee_abi_unsupported=1 |
| 0x004EFF5E | `CallUnexpected(...)` | 1 | `callee_abi_unsupported` | callee_abi_unsupported=1 |
| 0x004F0143 | `___BuildCatchObjectHelper` | 1 | `callee_abi_unsupported` | callee_abi_unsupported=1 |
| 0x004F02C2 | `___BuildCatchObject` | 7 | `push_cross_block` | push_cross_block=7 |
| 0x004F03C2 | `FindHandlerForForeignException(...)` | 1 | `callee_abi_unsupported` | callee_abi_unsupported=1 |
| 0x004F04C9 | `FindHandler(...)` | 4 | `callee_abi_unsupported` | callee_abi_unsupported=4 |
| 0x004F0F00 | `_CallSettingFrame(x,x,x)` | 5 | `frame_modified` | frame_modified=3, pop_without_push=1, push_cross_block=1 |
| 0x004E7007 | `_JumpToContinuation(void*,EHRegistrationNode*)` | 3 | `frame_modified` | frame_modified=2, indirect_jump=1 |
| 0x004E7339 | `__FindAndUnlinkFrame` | 1 | `callee_abi_unsupported` | callee_abi_unsupported=1 |
| 0x0050C2BA | `__ExceptionPtr::_CallCopyCtor(...)` | 7 | `push_cross_block` | push_cross_block=7 |
| 0x0050C46C | `__ExceptionPtr::~__ExceptionPtr(void)` | 4 | `push_cross_block` | push_cross_block=3, pop_without_push=1 |
| 0x0050CA1F | `__ExceptionPtr::_CopyException(...)` | 1 | `frame_register_read` | frame_register_read=1 |
| 0x0050C87B | `std::tr1::shared_ptr<__ExceptionPtr>::reset<...>` | 1 | `frame_register_read` | frame_register_read=1 |

**`sub_4137D1`（1 函数 / 9 行）** `[已核]`：manual 分布 `frame_slot_unknown=2, pop_without_push=5, frame_register_read=2`；manifest 记 `status=emitted_local_manual`, `decoded_insns=13`, `static_insns=1`，见 §3.2。

**Other（10 函数 / 31 行）** `[已核]`

| EA | 符号 | rows | primary | 分布 |
|---|---|---:|---|---|
| 0x004FA18A | `__XcptFilter` | 8 | `push_cross_block` | push_cross_block=5, pop_without_push=3 |
| 0x005068D0 | `__global_unwind2` | 7 | `call_args_unconsumed` | call_args_unconsumed=5, push_surplus=1, call_args_mismatch=1 |
| 0x00506F87 | `__87except` | 3 | `frame_slot_unknown` | frame_slot_unknown=3 |
| 0x00506032 | `_EH4_CallFilterFunc(x,x)` | 1 | `frame_modified` | frame_modified=1 |
| 0x00506049 | `_EH4_TransferToHandler(x,x)` | 1 | `frame_modified` | frame_modified=1 |
| 0x004EFB42 | `sub_4EFB42` | 2 | `frame_register_read` | frame_slot_unknown=1, frame_register_read=1 |
| 0x004EFB51 | `sub_4EFB51` | 2 | `frame_register_read` | frame_slot_unknown=1, frame_register_read=1 |
| 0x004E7034 | `label_004E7034` | 2 | `op_unsupported` | pop_without_push=1, op_unsupported=1 |
| 0x004E7039 | `sub_4E7039` | 4 | `pop_without_push` | pop_without_push=2, atomic_op=1, indirect_jump=1 |
| 0x004EFF86 | `label_004EFF86` | 1 | `frame_slot_unknown` | frame_slot_unknown=1 |

**P0（10 函数 / 0 行）** `[已核]`：`__except1`、`__SEH_prolog4`、`__local_unwind4`、`__EH_prolog3_catch_GS`、`__local_unwind2`、`__EH_prolog3_GS`、`__EH_prolog3_catch`、`__EH_prolog3`、`__EH_epilog3`、`__SEH_epilog4`，manifest 中均为 `host_override` / `crt_eh_runtime`，`decoded_insns=0`、`manual_spots=0`。

### 2.4 任务点名的符号覆盖

| 点名符号 | EA | 状态（manifest） | manual 行 | 说明 |
|---|---|---:|---:|---|
| `__SEH_prolog4` | 0x004F1230 | host_override | 0 | `host-overrides.tsv`；`crt_image.cpp` abort stub；其调用在 prolog 形态被结构化跳过 |
| `__SEH_epilog4` | 0x004F1275 | host_override | 0 | 同上 |
| `__unwind_handler` | 0x005068F0 | emitted_local_manual | 11 | P1；见 §3.3/§3.4 |
| `__call_reportfault` | 0x004F142E | emitted_local_manual | 10 | P1；6 条 segment-move form_unsupported |
| `__alloca_probe` / `_16` / `_8` | 0x004E7480 / 0x004EEB20 / 0x004EEB36 | emitted_local_manual | 6 / 2 / 2 | P1；`_16`/`_8` 尾跳 `__alloca_probe` 被 ABI 门挡 |
| `__NLG_Notify1` | 0x005069DC | emitted_local_manual | 3 | P1；跳到 `__NLG_Notify` 内部 0x5069F0 |
| `__NLG_Notify` | 0x005069E5 | emitted_local_manual | 1 | P1；`frame_register_read` |
| `__NLG_Call` | 0x00506A04 | emitted_local_manual | 1 | P1；`call(r32)` 目标由入口继承 |
| `_CxxThrowException(x,x)` | 0x004E8A6E | **emitted_auto** | **0** | `decoded_insns=30/30`；生成物最终调 `rt::shim_RaiseException(...)`（见 §3.4）；229 个调用组 / 276 个调用点（见 §2.5） |
| `___CxxFrameHandler3` | 0x004E7094 | emitted_local_manual | 1 | P2；唯一行是 0x4E709D `cld: op_unsupported` |
| `__CxxFrameHandler` | — | — | — | **groups.tsv 中没有此符号**；本 PE 只有 `___CxxFrameHandler3`(0x4E7094)、`___InternalCxxFrameHandler`(0x4F085B, auto, 0 行)、`__CxxUnhandledExceptionFilter`(0x503DBC, auto, 0 行) |
| `__ExceptionPtr*` | 见 §2.3 P2 | emitted_local_manual / auto | 7/4/1/1 等 | manual 的 4 个组：`_CallCopyCtor` 7、`~__ExceptionPtr` 4、`_CopyException` 1、`shared_ptr::reset` 1；其余多数 auto 0 行 |
| `sub_4137D1` | 0x004137D1 | emitted_local_manual | 9 | `jmp loc_4138C8`；目标在 `sub_412290` 的 sidecar/INSN 内（见 §3.2） |
| `__except1` / `__except2` | 0x00505AF0 / 0x00505BBA | host_override / manual | 0 / 2 | P0 / P1 |

### 2.5 与非 SEH 函数的区分

`[已核]` 以下数字都能在 `generated/manifest.tsv` / `manual.tsv` / `functions_*.cpp` 复算；**“这些行不是 EH 造成”** 是基于 reason/detail 与抽查生成代码的判断，不是形式化证明。

- **180 个 manual 函数的分桶**：
  - A 类（§2.2 的 42 个 EH/SEH manual 函数）：**154 行**。
  - 含 EH 痕迹但非 A 类的普通 manual 函数：**25 函数 / 100 行**。痕迹口径 = 生成代码中有 `rt::fs_read/write`（SEH 链/GS）、直接调用 `guest_fn_004E8A6E`（`_CxxThrowException`）、或入口精确匹配 EH/SEH prolog helper 形态（PE 字节扫描；147 个组中 14 个 manual，其中 6 个是 A 类，8 个是普通函数）。25 个函数清单：
    `0x0040ED40(10), 0x00414AC0(6), 0x0041DBA0(9), 0x00428A60(3), 0x0045F1B0(2), 0x00462040(4), 0x004634B0(6), 0x00466000(4), 0x004675A0(6), 0x0047A250(10), 0x00480F90(2), 0x00483870(2), 0x0049EF60(1), 0x004BE490(2), 0x004CAD50(1), 0x004EAB30(1), 0x004EF131(1), 0x004FAEF5(5), 0x004FC08F(6), 0x004FD254(5), 0x004FE426(5), 0x004FE976(1), 0x00509E0C(5), 0x00512454(1), 0x00512722(2)`。
    这 100 行的 reason 分布：`call_args_unconsumed` 30、`push_cross_block` 14、`frame_indexed` 10、`call_arg_missing` 7、`call_args_mismatch` 7、`arg_address_taken` 6、`indirect_signature_ambiguous` 6、`flag_prev_no_produce` 4、`pop_without_push` 5、`frame_register_read` 3、`frame_modified` 2、`unknown_target` 2、`indirect_signature_unsupported` 1、`indirect_jump` 1、`flag_label_between` 1、`op_unsupported` 1。抽查详见 §3.5；这些是普通 push/call 参数、间接签名、`frame_indexed`、flags 问题，**不是 EH 语义**。
  - 其余非 EH manual 函数：**113 函数 / 328 行**。
- **可见 EH 痕迹的下界**：生成代码中 `rt::fs_read32/fs_write32` 共 712 个函数（写 885 次 / 读 7 次）；直接调用 `_CxxThrowException` 的 229 个组 / 276 个调用点。只含**不可达** funclets/handler 的函数在生成物里没有痕迹（死块被省略），所以“含 EH 痕迹的普通函数”在本口径下是**下界**，不是全集。`[已核]`（下界性质）
- **EH prolog 现状（反误伤的关键证据）**：按 PE 字节扫描，组入口精确匹配 EH/SEH prolog helper 形态的函数共 **147** 个（`__SEH_prolog4` 38、`__EH_prolog3` 94、`__EH_prolog3_catch` 11、`__EH_prolog3_GS` 3、`__EH_prolog3_catch_GS` 1）。状态：`emitted_auto` 132、`host_override` 1（`0x505D38 ___set_fpsr_sse2`）、`emitted_local_manual` 14：
  `0x4EAB30, 0x4EF131, 0x4EFD38, 0x4EFF5E, 0x4F0143, 0x4F02C2, 0x4FAEF5, 0x4FC08F, 0x4FD254, 0x4FE976, 0x50C2BA, 0x50CA1F, 0x512454, 0x512722`，共 41 行。其中 6 个是 A 类（`___FrameUnwindToState` 2、`CallUnexpected` 1、`___BuildCatchObjectHelper` 1、`___BuildCatchObject` 7、`_CallCopyCtor` 7、`_CopyException` 1 = 19 行），其余 8 个是普通 Concurrency 函数（22 行），其 reason 为普通路径 gap。`[已核]`
- **epilog 现状**：PE 字节扫描到 `__SEH_epilog4` 调用 36 处（32 auto、3 manual、1 host）、`__EH_epilog3` 调用 105 处（94 auto、7 manual、4 处在未被 sidecar 覆盖的 handler chunk 内）、`__EH_epilog3_GS` 调用 3 处（3 manual）、`__EH_epilog3_catch_GS` 调用 1 处（auto）、`jmp __EH_epilog3` 2 处（即 `sub_4EFB42`/`sub_4EFB51` 本体）。这些 manual 归属函数都已列在 §2.3（A 类）或普通 Concurrency 函数里；没有看到“因为 epilog helper 未识别而整函数 manual”的普通函数。`[已核]`
- **P0 的 166 行**：CTX 记 `6267d0b4`（10 个 host override）使 `manual_rows -166`。当前生成物中这 10 个 EA 都是 0 行；但当前 `.tmp` 里没有 6267d0b4 之前的同代生成物（最近的 12/27 23:55 `diag-gen` 已是 P0 之后），无法在本轮独立复算 **-166**。`[待核]`（仅 CTX 记录）

## 3. 机制缺口（逐条触发路径 + EA 样例）

> 下面“行”都指 `generated/manual.tsv` 中 `func_ea` 为该 EA 的行；`incompatible.tsv` 的 `site_ea/target_ea` 是调用门拒绝的证据。

### 3.1 EH 运行时函数本体：ABI/lowering 本身无法完成（与外部调用无关）

这些行即使没有“别人调用它”也会存在：函数体（或它的 prologue）用了 emitter 不支持的形态。

- **`__call_reportfault` 0x004F142E（10 行）**：6 行 `form_unsupported` 在 0x4F14AA/0x4F14B1/0x4F14B8/0x4F14BF/0x4F14C6/0x4F14CD，form=`mov(m_ebp16,seg)`（`manual.tsv`，detail=`register class`）；另有 0x4F14D4 `pushfd: op_unsupported`、0x4F14D5 `pop: pop_without_push`、0x4F14DB `mov: frame_slot_unknown`、0x4F14DE `lea: arg_address_taken`。这是终止路径本体，属于“EH 函数本体 lowering”而不是 thunk 误解析。`[已核]`
- **`__alloca_probe` 0x004E7480（6 行）**：0x4E7480 `push: push_cross_block`、0x4E7481 `lea r,[esp]: arg_address_taken`、0x4E748D `mov: frame_register_read`、0x4E749A `pop: pop_without_push`、0x4E749B `xchg: atomic_op`、0x4E749E `mov esp`: `esp_relative`。`__alloca_probe_16` 0x004EEB20（2 行）与 `__alloca_probe_8` 0x004EEB36（2 行）各含 1 行 `arg_address_taken` 和 1 行 `callee_abi_unsupported`（后者见 §3.3）。`[已核]`
- **`___CxxFrameHandler3` 0x004E7094（1 行）**：0x4E709D `cld: op_unsupported`（`manual.tsv` form=`cld()`）。作为 C++ EH 的 handler 本体，它的行是单条不支持指令，不是 thunk 边界。`[已核]`
- **P2 的 ABI 门相关**：`_GetRangeOfTrysToCheck` 2、`___FrameUnwindToState` 2、`IsInExceptionSpec` 1、`CallUnexpected` 1、`___BuildCatchObjectHelper` 1、`FindHandlerForForeignException` 1、`FindHandler` 4、`__FindAndUnlinkFrame` 1 行的 primary 都是 `callee_abi_unsupported`，指向的 callee 是同一族 helper（见 §3.3）。`___BuildCatchObject` 7、`_CallCopyCtor` 7、`~__ExceptionPtr` 3 行是 `push_cross_block`（函数自己的 pending push 边界），属于本体 CFG/lowering。`_JumpToContinuation` 3 行（frame_modified 2 + indirect_jump 1）、`_CallSettingFrame` 5 行（frame_modified 3 + pop 1 + push_cross_block 1）是本体 ESP/EBP/间接尾跳形态。`[已核]`
- **`SEH_505240` 0x004F1290（10 行）**：它自己的 2 个调用点 0x4F13C0/0x4F1415 调 `_EH4_LocalUnwind`(0x0050607B)，被 ABI 门挡，连带 4 行 push（2 处 × push_surplus + call_args_unconsumed 各 2）= 10 行；它**没有别的** manual 行。见 §3.3。`[已核]`
- **`__unwind_handler` 0x005068F0（11 行）**：2 行 `esp_relative`（0x5068F0、0x506902）、2 行 `esp_relative`（0x506925、0x506929）、1 行 `unknown_target`（0x506900 `jz`）、1 行 `frame_modified`（0x506911）、2 行 push + 1 行 call 门 = 是“本体 ESP/EBP + 跳出组外 + 调 `__local_unwind2`”的混合。`[已核]`

### 3.2 thunk/隶属边界导致 extent/CFG 误解析，把相邻/别的组的代码拉进 manual

**（1）`sub_4137D1` 0x004137D1（9 行）—— extent 跟 `jmp` 跨进 `sub_412290` 的 chunk `[已核]`**

- `.lst` 显示它是 `Attributes: thunk`，唯一指令 `jmp loc_4138C8`（`0x004137D1`）；`loc_4138C8` 紧挨的是 `sub_412290` 的 chunk 内容（`.lst` 有 `START OF FUNCTION CHUNK FOR sub_412290` 注释；`0x4138C8` 位于该函数正常 epilogue）。
- 生成物 `manifest.tsv`：`0x004137D1 status=emitted_local_manual decoded_insns=13 static_insns=1`。`functions_01.cpp` 的生成体从 `L_004137D1` 直接 `goto L_004138C8;`，然后对 0x4138C8 起的 9 条指令逐条给 `frame_slot_unknown`/`pop_without_push`/`frame_register_read`，例如：
  ```cpp
  L_004138C8: {
      // MANUAL @0x004138C8 mov: frame_slot_unknown
      rt::manual_trap(0x004137d1u, 0x004138c8u, "mov", "frame_slot_unknown");
      ecx = 0x00000000u;
      ...
  ```
- 归属证据：`abi/group-ranges.tsv` 中有 `INSN 00412290 004138C8`（`sub_412290` 的 sidecar 拥有 0x4138C8），而 `0x4138C8` 不是任何组的入口。`body_emit_gen` 的 extent 输入只有 `other_function_entries`（组入口），不包含“别人的 sidecar 字节”；所以 extent 把 `jmp loc_4138C8` 当成同函数内跳转继续解，最终把 `sub_412290` 的 epilogue 拉进 `sub_4137D1`。**这是“thunk 边界→跨组 extent 合并”的直接样例。**
- 当前已无生成代码引用 `0x4137D1`（`rg -i "guest_fn_004137D1|0x004137d1"` 只在该函数自己的 manual 行/定义中出现）；它的地址只在 `sub_412290` 的不可达 catch-handler chunk 里被 `mov eax, offset sub_4137D1` 引用（.lst 的 `0x4137CB`），该 chunk 不进入生成代码。也就是说：它是纯 EH 产物。

**（2）`sub_4EFB42` 0x004EFB42 与 `sub_4EFB51` 0x004EFB51（各 2 行）—— EH epilog GS 碎片被当独立函数 `[已核]`**

- `.lst` 展开体（这两个不是 collapsed）：
  - 0x4EFB42: `mov ecx,[ebp-10h]; xor ecx,ebp; call sub_4E73EB; jmp __EH_epilog3`
  - 0x4EFB51: `mov ecx,[ebp-14h]; xor ecx,ebp; call sub_4E73EB; jmp __EH_epilog3`
- `lower.cpp` 的 `is_eh_epilog3_helper_ea()` 已经把 `0x004EFB42`/`0x004EFB51` 列入 epilog3 helper 集合（常量在 `lower.cpp` 134–135 行，判断在 197–200 行）；但 `abi/host-overrides.tsv` 只覆盖了基版 `__EH_epilog3` 0x004EFB2E，没有这两个 GS 变体。于是它们作为 groups.tsv 的 `proc` 被 `emit_function` 当普通函数发射，入口没有 `push ebp; mov ebp,esp`，`[ebp-10]`/`[ebp-14]` 落到 `frame_slot_unknown`/`frame_register_read`。
- 生成体（`functions_13.cpp`）：`L_004EFB42` 两条 `manual_trap` 后 `return guest_fn_004EFB2E();`（`__EH_epilog3` 本身是 host_override abort stub）。`[已核]`
- 当前无任何生成代码调用 `guest_fn_004EFB42`/`guest_fn_004EFB51`（`rg` 只命中定义本身）；但 PE 扫描到 3 处 `call 0x4EFB42`（0x4EAC10、0x4EF208、0x5127D5，分别落在 0x4EAB30/0x4EF131/0x512722 里，均被 `is_eh_epilog3_tail` 识别成结构化 call+ret，不发射 call）。这正说明“识别表（lower）与 host-override 表不同步”。

**（3）独立 label/chunk 组与跨组 label 分支**

- `label_004E7034` 0x004E7034（2 行）：3 条指令 `pop ebx; leave; retn 8`，紧接在 `_JumpToContinuation` 的 sidecar RANGE `004E7007..004E7034` 之后；`groups.tsv` 把它作为 `label` 组单独发射，生成体是 `pop: pop_without_push` + `leave: op_unsupported`。`.lst` 显示这 3 条没有独立函数头/编号，属于 orphan chunk。`[已核]`
- `sub_4E7039` 0x004E7039（4 行）：`static_insns=4`，生成体 `pop; pop; xchg esp,reg; jmp reg`（manual 行 pop×2、atomic_op、indirect_jump）；被 `__ExceptionPtr`/`___DestructExceptionObject` 等函数调用（`functions_13.cpp`/`functions_15.cpp` 的 `guest_fn_004E7039(...)`）。它是可调用的 7 字节 EH 运行时 stub，不是普通业务函数。`[已核]`；语义细节 `[待核]`
- `label_004EFF86` 0x004EFF86（1 行）：`or [ebp-4], -1; call terminate`，紧接 `CallUnexpected` 的 RANGE 004EFF5E..004EFF86；`.lst` 注释明确 `COLLAPSED CHUNK OF FUNCTION CallUnexpected`；被当独立 `label` 组发射，`or: frame_slot_unknown`。`[已核]`
- `_uh_return` 0x00506934：1 字节 collapsed 组，位于 `__unwind_handler` 的 RANGE 005068F0..00506934 之后、`__local_unwind2` 之前。`__unwind_handler` 的 `jz` 目标 0x506900 → 0x506934 是**另一个组入口**，不在当前函数解码块里，所以产生 `unknown_target`（`manual.tsv`: `conditional target 0x00506934 is not a decoded block`）。它不是 extent 错跟，而是“共享 label 被拆成独立组”的 CFG 串联缺口。`[已核]`

**（4）跳到另一组内部 label（非入口）**

- `__NLG_Notify1` 0x005069DC（3 行）：`manual.tsv` 0x5069DC/0x5069DD 各 1 行 `call_args_unconsumed`（detail: `consumed by manual call @0x005069E3 jmp`），0x5069E3 1 行 `unknown_target`；`incompatible.tsv` 第 76 行：`0x005069DC ... 0x005069E3 tail_jmp 0x005069F0 - jmp(rel) unknown_target target 0x005069F0 is not in the group index`。0x5069F0 在 `__NLG_Notify` 的 sidecar RANGE 005069E5..00506A04 内，但不是入口。生成体只保留 `ebx=0x55b190; [push markers]; jmp manual_trap`，等待的两次 push 既没有被消费也没有被清空，于是连带两行 manual。`[已核]`

### 3.3 调用/尾跳到 EH 运行时被当普通 guest 调用（ABI 门）

`lower.cpp` 的 call/tail-call 门先查 `call_gate_reliable(abi)`（13059–13068 行），再查 `callee_stack_offsets` / pending 参数（19187–19226 行）。`manual-overrides.tsv` 里这些 EH helper 虽然多数有 `GROUP`，但其 `UNKNOWN` 原因（`control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed` 等）不在 allow 列表里，因此仍被 `callee_abi_unsupported` 拒绝。具体证据（`incompatible.tsv`）：

- `0x004F1290 SEH_505240`：0x4F13C0 / 0x4F1415 → `_EH4_LocalUnwind` 0x0050607B，`callee_abi_unsupported callee signature unreliable unknown_reasons=esp_stack_unconfirmed,regs_unconfirmed`；加上 4 行被桥接的 push（call_args_unconsumed 4 + push_surplus 4）+ 2 行 call = **10 行**（全部 manual 行）。`[已核]`
- `0x00506016 _seh_longjmp_unwind4`：0x506026 → `__local_unwind4` 0x00505F40，`callee_abi_unsupported ... control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed`；3 个 push 被标 `call_args_unconsumed` + `push_surplus`，再加 `esp_relative`/`frame_modified` = **9 行**。注意 `__local_unwind4` **已经是 P0 host_override**；call 门仍不通过，因为 host override 只替换 body、不改善 ABI 可靠性（`validate_host_override_abi` 只要求 `resolution.generated`；`host_overrides.cpp` 183–190 行）。`[已核]`
- `0x0050607B _EH4_LocalUnwind`：0x506086 → 同一个 `__local_unwind4`；自身 9 行（3 push ×2 + call + esp_relative 2），`incompatible.tsv` 第 73 行。`[已核]`
- `0x005068F0 __unwind_handler`：0x50691C → `__local_unwind2` 0x00506935（同样是 P0 host_override），`callee_abi_unsupported ... control_flow_unknown,esp_stack_unconfirmed,regs_unconfirmed`；2 个 push 被标 unconsumed/surplus + 1 call 行。`[已核]`
- `0x004EEB20 __alloca_probe_16` / `0x004EEB36 __alloca_probe_8`：`incompatible.tsv` 第 42/43 行 tail_jmp 0x004E7480 `__alloca_probe`，同样是 `callee_abi_unsupported unknown_reasons=esp_stack_unconfirmed,regs_unconfirmed`（每条另带 1 行 `arg_address_taken`）。`[已核]`
- `0x005068D0 __global_unwind2`：0x5068E3 → `j_RtlUnwind` 0x005130B4（1 条 jmp 的 import thunk），`incompatible.tsv` 第 74 行 `call_args_mismatch pending stack args 5 > declared slots 4 (surplus not allowed)`；这是 **import 契约**（`import-contracts.tsv` 的 `RtlUnwind` stdcall 4 参）与 5 个 pending push 的 ABI 冲突，不是 thunk 形状问题。`[已核]`

`host override` 与 ABI 门的关系小结：**只把 callee 加进 `host-overrides.tsv` 不会让调用点自动变 loud-abort/auto**；要么同时把 callee 的 ABI 补成可靠（`manual-overrides.tsv` 的 GROUP 去掉 UNKNOWN 或补 RETEA），要么在 emitter 里为“EH trigger target”加专门的调用点规则（见 design）。本盘点建议后者，因为 abort stub 不需要返回值和 cleanup。`[已核]`（现状）/ 方案 `[待核]`（待裁）

### 3.4 import 分类与“已经响亮”的触发点

- `import-contracts.tsv` 对 `KERNEL32.dll!RaiseException`（slot 0x0051D1DC）和 `RtlUnwind`（0x0051D268）都有 stdcall 4 参契约；shim 实现状态在 `shim/contracts/implemented.tsv`：`RaiseException` = “loud diagnostic with code/flags/args then abort (no guest SEH dispatcher)”，`RtlUnwind` 同样 abort；`SetUnhandledExceptionFilter` 只存指针、`UnhandledExceptionFilter` 返回 CONTINUE_SEARCH。
- 所以 `_CxxThrowException`（0x004E8A6E，`emitted_auto`，0 行）的生成体末尾是 `eax = rt::shim_RaiseException(p4,p3,p2,p1);`，运行时**已经**是响亮 abort；`__call_reportfault` 目前因为本体 segment move 等 manual trap 也是响亮失败路径。策略上这两条不需要额外“去支持异常”，只需决定是否更快地 host-abort。`[已核]`
- `j_RtlUnwind` 0x005130B4 本身是 1 条 import thunk，`emitted_auto`、0 行；`__global_unwind2` 的问题在调用点 ABI，不在 import thunk 分类。`[已核]`

### 3.5 “含 SEH/EH 的普通函数”现状（反误伤证据）

- `sub_401100` 0x00401100（有 `fs:[0]` SEH 序言和 `__alloca_probe`）在 manifest 中是 `emitted_auto`；生成体有 `frame_buf[0xd460]`，无 manual、无 `guest_fn_004F1230` 调用。`[已核]`（`manifest.tsv` 0x00401100 行；`functions_00.cpp`）
- 147 个 prolog-shape 函数中 132 个 auto；14 个 manual 的 reason 见 §2.5/§2.3；其中 6 个 A 类函数的行来自 `push_cross_block`/`callee_abi_unsupported`/`frame_register_read`，不是 prolog 形态失败。`[已核]`
- §2.5 的 25 个普通 EH-marked manual 函数，抽查的 7 个 `_CxxThrowException` 调用者（0x428A60、0x4CAD50、0x4EAB30、0x4FAEF5、0x4FE426、0x509E0C、0x512454）的行分别是 `pop_without_push`、`flag_label_between`、`frame_modified`、`unknown_target`（目标 0x501CB5/0x501CBF 不在组索引）、`call_args_unconsumed`/`indirect_signature_ambiguous`、`call_arg_missing`/`call_args_mismatch`、`op_unsupported(rdtsc)`；均与“throw/SEH 语义”无关。`[已核]`
- 这说明：**不能按“有 EH 指令/有 fs:[0]”把函数整体归 EH**；当前失效点是 EH 运行时本体、其调用点、thunk 归属和独立 chunk，而不是普通函数的 EH 序言/尾声。

## 4. thunk 边界形态、当前误判与可证伪信号

| 形态 | 例子（EA） | 当前处理 | 误判/合并？ | 可证伪检测信号 |
|---|---|---|---|---|
| prolog helper 入口 `push imm; push imm32; call __SEH_prolog4` | 38 个组入口，如 `0x4E7811 __ArrayUnwind` | `body_abi.cpp` `detect_frame` 认成 EhEbp；`lower.cpp` 标记 3 条为 structural；epilog4 call+ret 也 structural | 否（34/38 auto；3 个是 P2 manual，另有 1 host） | 入口字节为 `68/6A imm, 68 imm32, E8 rel32→0x4F1230`，且 3 之 instruction 连续；反例：第二/第三条不匹配 → 不认（现有 negative guard） |
| EH prolog3 入口 `push imm; mov eax,imm32; call __EH_prolog3*` | 109 个组入口（4 个 helper，94+11+3+1） | 同样 EhEbp/structural | 否（90/94 等 auto；14 个 manual 的行均为 prolog 之外的普通路径/调用 ABI gap） | `68/6A imm, B8 imm32, E8→{0x4EFA56,0x4EFA89,0x4EFABF,0x4EFAF5}`；`mov` 目标必须是 EAX（现有 negative guard 测 `mov ecx`） |
| epilog helper 尾调用 `call __SEH_epilog4 / __EH_epilog3*; ret[imm]` | 145 个调用点 | `is_eh_epilog*_tail` 只认 call 后紧跟 ret | 否；**GS 变体本体** 0x4EFB42/0x4EFB51 未 host-override（§3.2） | call 的 target ∈ helper EA 且 next EA 紧邻为 Ret；反例：不紧邻 ret 则失败关闭（现有 guard） |
| SEH 内联序言/收尾（fs:[0]、scope/handler 注册、`mov esp,[ebp-d]`） | 712 个函数含 `rt::fs_*`；`0x4EAB30` 等 | 正常值流 lowering；不可达 handler 的 `mov esp` 作局部 manual 预检但死块不发射 | 否；但不可达 handler 的 `mov esp`/`jmp` 只在死块；reachable 时变成局部 manual（fail-closed） | `fs_read/write`、`push -1; push handler; mov reg,fs:[0]; push reg`、`lea reg,[ebp-neg]; mov fs:[0],ecx`、死块 `mov esp,[ebp-neg]`；验证：块是否从入口 direct-reachable |
| `__try`/`__except` handler 代码块（SEH4 scope 表） | `SEH_505240` 0x4F1290；`_uh_return` 0x506934 | handler 块通常无直接 CFG 入边 → 死块省略；但本函数本身是 EH runtime，仍 manual | 部分：`SEH_505240` 本体、`__unwind_handler` 的 `jz _uh_return` 被拆组；`__except` 块里的 epilog call 被单独计入 | handler 入口常以 `mov edx,[esp+8]` / scope 表访问开头；块不被正常 CFG 边到达；`jz/jmp` 目标若是另一组入口且不在本组 ranges → 当前 `unknown_target` |
| C++ EH funcinfo/state thunk `mov eax,state; jmp ___CxxFrameHandler3` | 0x4E7094 为目标；funclet 死块 | `is_cxx_frame_handler3_funclet_tail` 只在**不可达块**认，死块整体省略；不可达 handler stub 的 `[esp+8]` load 被跳过 | 否（现有 positive/negative guard）；reachable 情形仍是 fail-closed 调用门 | target == 0x004E7094、prev 是 `B8 imm32` 且 imm 为非零 4 的倍数、同块且 unreachable、无 pending；若可达则拒绝结构化识别 |
| continuation thunk 单条 `jmp loc_XXX` 到另一组内部 | `sub_4137D1` 0x4137D1 → 0x4138C8（属 `sub_412290`） | extent 跟随到 0x4138C8，并入 13 条指令，产生 9 行 manual | **是**：跨组 extent 合并 | 单条 direct jmp（static_insns=1）且 target 位于另一个组的 sidecar INSN/RANGE 内且不是入口。已证伪：`INSN 00412290 004138C8` |
| 跳进另一组内部非入口 label | `__NLG_Notify1` 0x5069DC → 0x5069F0（`__NLG_Notify` 的 RANGE 内） | 尾跳门报 `unknown_target`（`incompatible.tsv` 第 76 行），并连带 push manual | **是**：中间目标不在组索引 | target 在另一个组 RANGE 内但不在组入口集合；`incompatible.tsv` `tail_jmp ... target ... not in the group index` |
| 独立 1 字节 label / orphan chunk | `_uh_return` 0x506934；`label_004E7034` 0x4E7034；`label_004EFF86` 0x4EFF86 | 作为独立 group 发射；`__unwind_handler` 的 `jz` 到 0x506934 报 unknown_target；两个 label 组报 pop/leave/or manual | **是**：chunk 被拆成假函数入口 | 组 `kind=label` 或 tiny collapsed；`.lst` 的 `CHUNK OF FUNCTION <owner>` 注释；sidecar 上与其前一个 owner RANGE 端点相邻（0x4E7034 紧接 `_JumpToContinuation` 的 0x4E7007..0x4E7034；0x4EFF86 紧接 `CallUnexpected` 的 0x4EFF5E..0x4EFF86） |
| import thunk `jmp dword ptr [IAT]` | `j_RtlUnwind` 0x5130B4；`RaiseException` 0x51D1DC 调用点 | `classify_import_thunk` 分类为 ImportJmpIat；import 契约给 ABI | 否（分类正常）；`__global_unwind2` 的 `call_args_mismatch` 是 stdcall 4 vs 5 pending，不是 thunk 误判 | 入口 6 字节 `FF 25 disp32` 且 disp32 是 import slot；`incompatible.tsv` 的 target_ea 指向 `j_*` |
| 函数级 jmp 到 EH helper（probe/throw 等） | `__alloca_probe_16/_8` 尾跳 `__alloca_probe`；`sub_4EFB42/51` 尾跳 `__EH_epilog3` | 前者走通用尾跳 ABI 门（callee manual/UNKNOWN）→ manual；后者的调用点已被 `call+ret` 结构化跳过，但本体仍作为独立 proc 被发射（§3.2） | 部分：`__alloca_probe` 调用被当普通调用；`sub_4EFB42/51` 本体未被识别为 epilog 碎片 | tail-jmp target ∈ A 类显式 EA 集合；或 target 在 lower 的 epilog helper 常量集但本体无 prologue |

## 5. `[待核]` / 未决

1. **CTX P1/P2 的精确成员**：P1 行数 66 匹配，但 4 个未具名成员是按行数反推；P2 行数 48 匹配但本文件自然集合为 19 函数（CTX 记 18）。成员表 `[待核]`。
2. **P0 `-166` 行**：只有 CTX 记录；现 tree 没有 6267d0b4 之前的同代生成物，无法独立复算。当前 10 个 EA 的 0 行可核。
3. **`sub_4E7039` 语义**：只核实到“7 字节、pop/pop/xchg/jmp、被若干 `__ExceptionPtr`/`___DestructExceptionObject` 调用、紧邻 `_JumpToContinuation`”；不凭记忆断言它是哪种 CRT helper。归类为“EH 运行时 stub”是结构判断。
4. **`sub_4EFB42`/`sub_4EFB51` 的未来调用点**：当前 PE 有 3 个 `call 0x4EFB42`（0x4EAC10/0x4EF208/0x5127D5）且都被识别为 epilog3 helper tail；若将来这类调用点未被识别而直接发射，单独“不生成”会缺符号，建议要么 host-override，要么保留未识别时 fail-closed 的错误。
5. **147 prolog 之外的非入口 prolog call**：PE 扫描发现 `0x4FBBFF` 有 `push 4; mov eax,0x51B82A; call __EH_prolog3`，其入口 0x4FBBF8 是 `Concurrency::details::SchedulerBase::CheckStaticConstruction`（.lst 有，但 groups.tsv 没有该组）——这是 group 覆盖缺口，不是当前生成物 manual；记录在案。
6. **“普通 EH-marked 函数”是下界**：只统计生成物仍有痕迹的（`fs`/`_CxxThrowException`/prolog 形状）；只含死 funclet/handler 的函数在生成物里无痕迹，未纳入 25/100。
7. **host override 与 ABI 可靠性**：P0 的 4 个非结构 helper（`__except1`、`__local_unwind2/4`）与 P1/P2 多数组的 ABI 是 manual/UNKNOWN；若调用点不走新的 trigger-call 规则，host override 本身不消除调用者的 manual。哪些 ABI 能在本轮证据下“确认可靠”需要父级裁定（本文件不把现有 `manual-overrides.tsv` 的 UNKNOWN 组当可靠）。
8. **`.lst` collapsed**：本文所有 collapsed 函数的指令级结论均来自 `generated/`（PE 字节产物），不是 `.lst`；如果要求“逐字核对每条字节”，需要另写只读解码脚本，不在本轮。
