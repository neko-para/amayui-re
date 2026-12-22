# call_args_mismatch / indirect_target_args_mismatch / call_arg_missing 只读拆解

- 日期：2026-12-22（Asia/Shanghai）。角色：只读取证（scout-call-args-mismatch）。
- 基线：HEAD `2e1cd1d0`；数据 `apps/age-engine/generated/{incompatible,manual,indirect_calls,manifest}.tsv`，
  并对照 `apps/age-engine/abi/{groups,manual-overrides,import-contracts}.tsv`、
  `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 与 PE 字节（capstone）。
- 只读声明：未改任何跟踪文件，未运行 `cmake --build`，未运行测试；本文件是唯一写入（`.tmp/` 下）。

## 0. 口径、快照与归因方法

### 0.1 快照与并发重生成说明

- 开始时 `generated/`（19:41）为：`incompatible.tsv` 4,302 行数据、`manual.tsv` 31,253 行、
  `manifest.tsv` 5,550 行；`status`：`emitted_auto=3,002 / emitted_local_manual=2,273 / manual_function=275`。
- 取证中途（21:02）**其他并行会话重生成过 `generated/`**：`incompatible.tsv` 变为 4,292 行数据、
  `manual.tsv` 变为 27,647 行（主要少了 `fp_or_vector` 等），`manifest` 变为
  `emitted_auto=3,025 / emitted_local_manual=2,250 / manual_function=275`。
- **本报告关注的四个口径在两次快照中逐行一致**：`call_args_mismatch=2,385`、`call_arg_missing=3,436`、
  `indirect_target_args_mismatch=213`、`call_args_unconsumed=7,709`；1,251 个 caller 函数也一致。
  下文分类、Top 表、伴生行归因都以这 2,385 行为全集（两次快照的 mismatch 站点集合完全相同）。
- 翻盘 `emitted_auto` 的估计按**当前（21:02）`manual.tsv`** 重算；初始 19:41 快照上的严格口径略有差别
  （A 79 / B 23 / C 0 / D 30 / E 39 / F 1），原因是期间其它修复（如 `fp_or_vector` 行减少）改变了少数函数的
  reason 集合，不改变本报告的任何 mismatch 行级结论。

### 0.2 方法

1. 对每条 `incompatible.tsv` 的 `call_args_mismatch` 行，用 `manual.tsv` 对应行的 `detail` 取 `pending_push=...`
   列表（即 emitter 实际计入 `pending_` 的 push EA），用 capstone 解码每个 push 指令与其所在函数前缀。
2. 对每个 pending push 判定是否为**保存寄存器 push（save-push）**：目标寄存器∈{ebx,esi,edi,ebp}，且在
   从 `func_ea` 线性解码到该 push 之前**从未被写过**（`mov/lea/xor/pop/...` 目标不含该寄存器），
   因此它是保存进入函数时的原值；若寄存器此前已被赋值（例如 `mov esi,ecx` 之后的 `push esi` 是实参值），
   则算实参 push。这一步只解释“多出来的 pending”。
3. 用 `functions_*.cpp` 解析每个 caller 的块/前驱图（`L_XXXX` 块、`goto`），判断 mismatch 调用点是否在
   **≥2 前驱的 join 块**（join 冲突会清空 pending）。这给出 D 类中的跨块丢 pending。
4. 用 `incompatible.tsv` 的 `detail` 取 `pending`/`declared slots`；用 `functions.hpp` 的 `guest_fn_<EA>` 原型取
   `argN` 个数（声明栈槽数）；用 `.lst`/PE 取目标的 `ret imm`（callee cleanup 真正消费的槽数）。
5. 对“调用点之后紧跟 `add esp, 4*pending`”的 cdecl 调用，把 `pending` 视为调用方真实实参个数（callee 可能
   不读某些参数，但仍按该个数清栈 → ABI 声明槽数少算）。
6. 对 varargs 目标，扫描目标函数体的 `lea reg,[ebp+第一变参偏移]` 并核对它转发给 `_vsprintf_s` 等；
   识别出 7 个变参目标（见 §2 B）。

> 归类原则：**主因互斥**（每行归 1 类，总和 2,385）；重叠因素单独列在 §2.7。启发式无法百分百区分的地方
> （约 20–30 行，见 §2.8）在对应类中标注了不确定性。

---

## 1. `call_args_mismatch` 总览（2,385 行 / 1,251 函数 / 500 个目标）

- 行数：2,385；caller 函数：1,251；目标（target_ea+symbol）：500；`(target_symbol,target_ea,detail)` 聚合组：594。
- 方向（按行）：
  - `pending > declared slots`：**1,154 行**（572 个 caller 函数）
  - `pending < declared slots`：**1,067 行**（893 个 caller 函数）
  - `sparse stack offsets`：**164 行**（129 个 caller 函数）
- Top 25 目标合计 **1,561 行（65.5%）**；Top 50 合计 1,714 行（71.9%）；Top 100 合计 1,899 行（79.6%）。
- 行数最多的 `(target,detail)` 组：`___CxxFrameHandler3` `0!=4` 502；`sub_41BF50` `2!=1` 326；
  `sub_4BC360` `2!=1` 81；`sub_4BC380` `2!=1` 77；`_sprintf_s` `3!=4` 49 / `5!=4` 41 / `2!=4` 31；
  `sub_408050` `3!=4` 36 / `5!=4` 34；`nullsub_1` `2!=0` 26；`sub_41BF50` `4!=1` 26 / `3!=1` 25；
  `sub_40CAD0` sparse `[4]` 24；`j_D3DXMatrixScaling`/`Translation` `1!=4` 各 20。

### 1.1 Top 25 目标函数表（计数按 `(target_symbol,target_ea,detail)` 精确聚合）

表中“归类”是 §2 的互斥主因（A–F）；“样例”给该目标最常见 detail 的一个 `func symbol @ site_ea`。

| # | target_symbol | target_ea | 行数 | caller 函数数 | detail 分布（精确计数） | 归类（行数） | 样例（func @ site） |
|---:|---|---|---:|---:|---|---|---|
| 1 | `___CxxFrameHandler3` | `0x004e7094` | 502 | 502 | `pending stack args 0 != declared slots 4` ×502 | A 502 | `sub_4016C0` @ `0x0051347B` |
| 2 | `sub_41BF50` | `0x0041bf50` | 383 | 145 | `2!=1` ×326；`4!=1` ×26；`3!=1` ×25；`7!=1` ×4；`5!=1` ×1；`0!=1` ×1 | D 315，F 68 | `sub_41CAF0` @ `0x0041CB21`（2!=1） |
| 3 | `_sprintf_s` | `0x004e8a19` | 129 | 70 | `3!=4` ×49；`5!=4` ×41；`2!=4` ×31；`8!=4` ×3；`6!=4` ×3；`7!=4` ×1；`12!=4` ×1 | B 98，D 31 | `sub_421070` @ `0x004211EA`（3!=4） |
| 4 | `sub_408050` | `0x00408050` | 90 | 48 | `3!=4` ×36；`5!=4` ×34；`2!=4` ×8；`0!=4` ×5；`6!=4` ×5；`7!=4` ×2 | B 77，D 13 | `sub_414AC0` @ `0x00414BA7`（3!=4） |
| 5 | `sub_4BC360` | `0x004bc360` | 81 | 23 | `2!=1` ×81 | A 81 | `sub_4BC720` @ `0x005199E0` |
| 6 | `sub_4BC380` | `0x004bc380` | 77 | 31 | `2!=1` ×77 | A 77 | `sub_4BC720` @ `0x004BC76B` |
| 7 | `nullsub_1` | `0x00404ca0` | 26 | 17 | `2!=0` ×26 | A 26 | `sub_40A160` @ `0x00514098` |
| 8 | `sub_40CAD0` | `0x0040cad0` | 24 | 18 | sparse `[4] (declared slots 2, pending 2)` ×24 | E 24 | `sub_40E520` @ `0x0040E535` |
| 9 | `j_D3DXMatrixTranslation` | `0x004bc2cc` | 23 | 17 | `1!=4` ×20；`2!=4` ×3 | C 23 | `sub_478990` @ `0x00478A06` |
| 10 | `j_D3DXMatrixScaling` | `0x004bc2d8` | 21 | 16 | `1!=4` ×20；`2!=4` ×1 | C 21 | `sub_478990` @ `0x004789C1` |
| 11 | `sub_4BFDA0` | `0x004bfda0` | 20 | 19 | `1!=2` ×19；`3!=2` ×1 | B 20 | `sub_4BFAD0` @ `0x004BFAEF` |
| 12 | `_strcpy_s` | `0x004e7c41` | 18 | 17 | `2!=3` ×10；`0!=3` ×6；`6!=3` ×2 | D 16，F 2 | `sub_401610` @ `0x0040163F`（2!=3） |
| 13 | `_CxxThrowException(x,x)` | `0x004e8a6e` | 18 | 18 | `1!=2` ×17；`0!=2` ×1 | D 18 | `Concurrency::details::_TaskCollection::_RunAndWait(...)` @ `0x004EB915` |
| 14 | `sub_41C300` | `0x0041c300` | 17 | 5 | `2!=1` ×17 | D 13，F 4 | `sub_425BC0` @ `0x00425BDF` |
| 15 | `sub_41B640` | `0x0041b640` | 16 | 10 | `2!=1` ×10；`3!=1` ×5；`4!=1` ×1 | D 15，F 1 | `sub_41FB00` @ `0x0041FB33` |
| 16 | `sub_454FA0` | `0x00454fa0` | 14 | 12 | `2!=1` ×7；`3!=1` ×2；`5!=1`、`11!=1`、`7!=1`、`0!=1`、`4!=1` 各 1 | D 13，A 1 | `sub_4083B0` @ `0x00408400`（2!=1） |
| 17 | `sub_441060` | `0x00441060` | 13 | 13 | `1!=2` ×13 | D 13 | `sub_41D180` @ `0x0041D277` |
| 18 | `_memcpy` | `0x004e74b0` | 13 | 9 | `1!=3` ×6；`0!=3` ×4；`2!=3` ×2；`5!=3` ×1 | D 13 | `sub_42D150` @ `0x0042D18D`（1!=3） |
| 19 | `sub_45CB20` | `0x0045cb20` | 13 | 8 | sparse `[4] (declared 2, pending 2)` ×13 | E 13 | `sub_4323C0` @ `0x004323D5` |
| 20 | `_atoi` | `0x004e8a4d` | 11 | 11 | `1!=0` ×11 | A 11 | `sub_407540` @ `0x004077F6` |
| 21 | `operator delete(void *)` | `0x004e6f18` | 11 | 11 | `2!=1` ×6；`0!=1` ×5 | F 6，D 3，A 2 | `sub_4FA798` @ `0x004FA7AD`（2!=1） |
| 22 | `sub_4350E0` | `0x004350e0` | 11 | 3 | `1!=0` ×10；`4!=0` ×1 | A 10，D 1 | `sub_478050` @ `0x00478075`（1!=0） |
| 23 | `ContextBase::TraceContextEvent(ConcRT_EventType,uchar,ulong,ulong)` | `0x004fceac` | 11 | 11 | `3!=4` ×11 | D 11 | `ContextBase::ContextBase(...)` @ `0x004FD2E4` |
| 24 | `operator new[](uint)` | `0x004e6db8` | 10 | 9 | `2!=1` ×5；`4!=1` ×4；`3!=1` ×1 | D 7，F 3 | `sub_4A0120` @ `0x004A0153`（2!=1） |
| 25 | `std::exception::exception(char const * const &,int)` | `0x004e8765` | 9 | 9 | `2!=1` ×9 | A 9 | `operator new(uint)` @ `0x004E7D5C` |

说明：`operator delete(void *)` 的 2 行 A（A2 子类）是“别的函数尾跳到 operator delete”的行，不是
operator delete 调用点；`sub_454FA0` 的 1 行 A 同理是尾跳。`operator delete` 自身的调用点多因保存
push（F6）或 join 丢 pending（D3）。

---

## 2. 根因大类拆解（互斥主因，总计 2,385 行）

| 类 | 含义 | 行数 | 涉及 caller 函数 | 目标函数数 | 代表 |
|---|---|---:|---:|---:|---|
| **A** | ABI / 冻结签名槽数偏差（尾跳继承栈参、ret imm 未计入、cdecl callee 不读的实参被 ABI 漏算等） | **862** | **645** | 108 | `___CxxFrameHandler3`、`sub_4BC360/80`、`_atoi`、`std::exception::exception` |
| **B** | 变参函数（ABI 把“取第一个变参地址”的槽算成了固定参数） | **214** | **121** | 7 | `_sprintf_s`、`sub_408050`、`sub_4BFDA0` |
| **C** | 浮点/64-bit/by-value 栈参用 `sub esp,N` + `fstp/mov [esp]` 构造，pending 只数 `push` | **54** | **38** | 5 | `j_D3DXMatrix*`（Translation/Scaling/RotationAxis/RotationYawPitchRoll/PerspectiveFovLH） |
| **D** | pending 记账丢失/残留（join 冲突清空；callee-cleanup 调用把为后续调用保留的 surplus push 清掉或算成多余；上一调用清空 pending 导致下游缺参） | **871** | **427** | 264 | `sub_41BF50` 家族、`sub_441060`、`_strcpy_s`、`_CxxThrowException` |
| **E** | Sparse stack offsets（声明栈槽有洞，gate 直接拒绝） | **164** | **129** | 70 | `sub_40CAD0`、`sub_45CB20`、`sub_40A160`、`operator new(uint,void*)` |
| **F** | 其它/未识别的非实参 push：主要是 prologue/中段保存寄存器 push 未结构识别（含 cookie/SEH 后置的 save push） | **220** | **210** | 87 | `operator delete`、`operator new[]`、`_memset`、`sub_4AAA50`、`operator new[](uint)` |
| | **合计** | **2,385** | **1,251**（去重） | **500**（去重） | |

### 2.1 A 类（862 行 / 645 函数 / 108 目标）四分

| 子类 | 行数 | caller 函数 | 目标数 | 机制与证据 |
|---|---:|---:|---:|---|
| **A1 `___CxxFrameHandler3`** | **502** | 502 | 1 | 502 条全是 SEH funclet 的尾跳 `jmp ___CxxFrameHandler3`（如 `sub_4016C0` 的 `0x51347B`、`sub_401610` 的 `0x513449`）。目标 `0x4E7094` 体读 `[ebp+8..0x14]` 共 4 槽；funclet 没有 push，栈参是 OS 异常分发入口继承下来的帧。emitter 的尾调用按 `pending_.size()` 对 0 vs 4 判不等。附带产生 **2,008 行 `call_arg_missing`**（502 站点 ×4 槽）。 |
| **A2 尾跳 thunk 继承栈参** | **85** | 85 | 58 | 函数体是 `jmp target`（或 `sub [esp+arg],imm; jmp target` / epilogue `pop ebp; jmp target`），本函数没有显式 push，参数由调用者沿原栈帧传入，例如 `sub_47C2D0`：`sub dword ptr [esp+4],4; jmp sub_47C290`（`sub_47C290` 声明 1 槽）；`_DeleteExceptionPtr` 0x50C67A `jmp _free`；`operator delete` 自身 0x4E6F1E `jmp _free`；`sub_47C270/47C380/487BC0/4D23F0/4D2410/4D6E20` 等成组出现（`jmp` 形式共 588 行 = A1 502 + A2 85 + E 1）。 |
| **A3 `ret imm` 未计入声明槽数** | **39** | 25 | 17 | 目标 `ret imm` 消费的槽数大于 `stack_offsets.max/4+1`：如 `std::exception::exception(char const* const&,int)` 0x4E8765 声明 1 槽、`ret 8`（2 槽），9 行 `2!=1`；`sub_4350E0` 声明 0、`ret 4`（1 槽），10 行 `1!=0`；`sub_4CF250` 声明0/`ret4` 3 行；`sub_4350B0` 2 行等。另有 `sub_4B5020`（ret 8）、`sub_4D60D0` 等 1–2 行。 |
| **A4 cdecl 调用方按 4*p 清栈、ABI 少算未读实参** | **236** | 99 | 32 | 调用方 `push` 了 p 个真实参数并在 call 后立刻 `add esp,4*p`（或等价的 cdecl cleanup），callee 体只读前几个、甚至像 `nullsub_1` 只有 `ret`；自动 ABI 只数被读的栈槽。例：`sub_4BC360/4BC380`（158 行）：调用方 `push eax; push 0x20; call ...; add esp,8`，但 ABI 声明 1 槽；`nullsub_1` 26 行：cleanup funclet `push eax; push ecx; call nullsub_1; add esp,8`；`_atoi` 11 行：`_atoi` 是 `jmp 0x4E8A37` thunk，自动 ABI 因只解码 thunk 体而声明 0 槽，调用方 `push arg; call _atoi; add esp,4`；其余 `sub_407CD0`(4)、`sub_4996C0`(3)、`sub_48EDD0`(3)、`sub_42A2C0`(2)、`sub_4BEDC0`(2) 等。 |

**A 的修复形态**：A2 需要在直接尾跳（`jmp` 到组内函数且目标有栈参数/callee-cleanup）按本函数签名/原栈帧转发参数；
A3 在 ABI 推断时用 `max(offsets.max/4+1, ret_imm_bytes/4)` 或给目标加 `manual-overrides.tsv` 的 `GROUP/MEMBER`；
A4 对“所有调用点都 `push` p 且 call 后 `add esp,4*p`”的目标在 ABI/override 中补足声明槽数。

### 2.2 B 类（214 行 / 121 函数 / 7 目标）

| target | target_ea | 真固定参数 | 当前声明槽 | B 行 | 归 D 的 p<固定参数行 | 证据 |
|---|---|---:|---:|---:|---:|---|
| `_sprintf_s` | `0x004e8a19` | 3 | 4 | 98 | 31（p=2，join 丢参） | 0x4E8A1E `lea eax,[ebp+0x14]`（首个变参地址）：函数读 [ebp+8..0x10] 3 个固定参数 + 把 [ebp+0x14] 当 va_list 起点；自动 ABI 把它计成第 4 个固定槽。 |
| `sub_408050` | `0x00408050` | 3 | 4 | 77 | 13（p=0/2） | 0x408069 `lea eax,[ebp+ArgList]`（0x14）+ 转发 `_vsprintf_s`；调用方 3/5/6/7 个实参。 |
| `sub_4BFDA0` | `0x004bfda0` | 1 | 2 | 20 | 0 | `int sub_4BFDA0(char *Format, ...)`：`lea eax,[ebp+ArgList]`(0xC) → `_vsprintf_s`；调用方 p=1/3。 |
| `sub_4A1C50` | `0x004a1c50` | 2 | 3 | 5 | 1（p=1 join） | `Buffer, Format, ...`：`lea eax,[ebp+ArgList]`(0x10) → `_vsprintf_s`；调用方 p=4/6/9。 |
| `sub_4BFD50` | `0x004bfd50` | 1 | 2 | 5 | 0 | 同上（Format,..., `_vsprintf_s`）；p=1/3。 |
| `sub_4BFE00` | `0x004bfe00` | 1 | 2 | 5 | 0 | 同上；p=1/3。 |
| `_printf` | `0x004edbe8` | 1 | 2 | 4 | 0 | 0x4EDC3E `lea eax,[ebp+0xc]`（Format 后的首变参）；p=1。 |

合计 B=**214 行 / 121 函数 / 7 目标**；另有 45 行“变参目标但 pending 连固定前缀都不够”的行归 D（主要是 join 丢失或前面调用清 pending）。
注意：若只改 B 而不保留 join/pending-lost 门，`_sprintf_s` 3 个 join 块内的 p=3 与 `sub_408050` 2 个 join 块内的 p=3 可能把
“本来丢了变参”的调用误发射成“0 个变参”的合法调用；变参放行必须与 lost/join 门叠加。

### 2.3 C 类（54 行 / 38 函数 / 5 目标）

- 目标全部是 D3DX9 矩阵 stdcall thunk（collapsed `j_*`，`jmp dword ptr [IAT]`）：

| target | target_ea | 声明槽 | C 行 | 典型调用形态 |
|---|---|---:|---:|---|
| `j_D3DXMatrixTranslation` | `0x004bc2cc` | 4 | 23（p=1×20，p=2×3） | `sub esp,0Ch; fstp [esp+...] ×3; push pOut; call`（如 `sub_478990` @ `0x478A06`、`sub_48DFB0` @ `0x48E001`） |
| `j_D3DXMatrixScaling` | `0x004bc2d8` | 4 | 21（p=1×20，p=2×1） | 同上（`sub_478990` @ `0x4789C1`：`sub esp,0Ch; fstp [esp+0F8h-var_F0]; ...; push eax; call`） |
| `j_D3DXMatrixRotationAxis` | `0x004bc30e` | 3 | 7（p=1） | `sub esp` 后 `fstp [esp]` 写 Angle，再 `push pOut; push pV`（`sub_4AC660` @ `0x4AC72E`） |
| `j_D3DXMatrixRotationYawPitchRoll` | `0x004bc2d2` | 4 | 2（p=1） | 同类 FP 参数 |
| `j_D3DXMatrixPerspectiveFovLH` | `0x004bc308` | 5 | 1（p=1） | 同类 |

- D3DX thunk 一共 59 行 mismatch：除上述 54 行 C 外，余 5 行是
  `j_D3DXMatrixMultiply` 3 行（p=4/1/2 vs3：p=4 是保存 push，p=1/2 是 join/前调用清 pending）、
  `j_D3DXMatrixRotationAxis` p=5 1 行（保存 push + FP）、`j_D3DXCreateTexture` p=1 1 行（非 FP，前面调用清 pending）→ 归 D/F。
- **重要**：C 类 38 个 caller 函数**全部同时有 `esp_relative` manual spot**（38/38），另有 68 个 `pop_without_push`、
  25 个 `push_surplus`、13 个 `push_cross_block`；因此单做 C 的“消减行数”是 54 行（+伴随 264 行），
  但 **strict 翻盘 = 0**，必须与 `esp_relative`/FP 栈槽 lowering 一起做才能翻函数。

### 2.4 D 类（871 行 / 427 函数 / 264 目标）

| 子类 | 行数 | 机制 | 代表证据 |
|---|---:|---|---|
| **D2_surplus** | **554** | callee-cleanup（`ret imm`）或零参调用前，pending 里既有本次实参又有为后续调用保留的 surplus push；gate 用 `pending.size() != slots` 判不等（或以 0 槽调用清掉 pending 后仍继续） | `sub_41BF50` 0x41BF50 声明 1 槽、`ret 4`；调用方如 `sub_41CAF0` @ `0x41CB21`：`push eax`（上一调用返回值，留给后面的 `call edx`）+ `push 3`（本次实参）；emitter 在每次 `call` 后 `pending.clear()`，于是本次看到 p=2 vs1；下一调用只剩 1 个参数又产生 `p<s` 级联（`sub_441060` 13 行就是前一个 `sub_41BF50` 清掉 `push 0` 后缺 1）。同族：`sub_41C300`(13 D)、`sub_41B640`(15 D)、`sub_454FA0`(13 D)、`sub_42AEA0`(8)、`sub_4AAA50`、`sub_4AAC00/AACA0/AAD40`、`sub_40DC30`、`sub_453A60`、`sub_46BE30`、`sub_4CF250`、`sub_4350E0` 等。 |
| **D2_prevcall** | **122** | 上一调用（常是前面 D2 的 manual call，或 `__ftol2_sse`/`__convertTOStoQNaN` 这类零栈参调用）把 pending 清空/截断，后续调用缺参（p<s）；包括 `TraceContextEvent` 11 行：0x4FD2D7 `push eax` 后 `call [eax+4]` 清 pending，随后 3 个 push 的 `TraceContextEvent` 实际应为 4 个参数；`GetProcAddress` 的间接版同理 | `sub_408050` p=2? 不，那是 D1；例子：`sub_441060` @ `0x41D277`（`push 0; push 1; call sub_41BF50; push eax; lea ecx; call sub_441060`：前一个 callee-cleanup 只清顶层 1 个参数，`push 0` 本应留给 `sub_441060`，却被整栈清掉 → p=1 vs2）；`sub_46BE30`/`sub_46CBF0`/`sub_410160` 的 `push eax; call` 同理。 |
| **D2_other** | **5** | 其余 D2 小变体 | — |
| **D1_join_loss** | **190** | 调用点所在块有 ≥2 可达前驱，前驱的 pending_out 索引向量不完全相等 → `compute_pending_flow` 清空 `pending_in` 并标 `pending_join_conflict`/lost；典型是两支各 push 不同 EA 但等 arity 汇合到同一 call | `sub_401610` → `_strcpy_s` @ `0x40163F`：fall-through 支在 0x401631 `push offset Source`，`loc_401636` 还是另一支的汇合点（无 push），汇合后只计 2 个 push（p=2 vs3）；`sub_40ED40` → `_strcpy_s` @ `0x40EEAF`：两支各自 push 3 个，EA 不同，汇合块 pending=0（0 vs3）；`_CxxThrowException` 18 行、`_strcpy_s` 16 行、`_memcpy` D1 若干；`sub_4370D0` 是间接版的同型 3-way 等 arity 汇合（`indirect_target_args_mismatch`: pending lost after join）。 |

D 合计：554+122+5+190 = **871 行 / 427 函数 / 264 目标**。
- 机制代码：`simulate_pending` 对任何 `Op::Call` 都 `pending.clear()`；`handle_manual_call` 也把 `pending_` 全清；
  `compute_pending_flow` 只有前驱 `pending_out` 逐项相等才继承。
- 若把 D2 的“callee-cleanup 只消费顶层 N 槽、surplus 保留；零栈参调用不清 pending”修掉，
  预计直接消减 D2_surplus 554 + D2_prevcall 122 + D2_other 5 = **681 行**（另有伴随行 3,238 行，见 §5）。
- D1 190 行是值级 join/phi-push 问题，严格单因翻盘仅 1 个，放宽到连带 `push_cross_block/pop_without_push` 的
  上限为 35 个；建议按之前的 top-patterns 结论暂留 manual，或作为“pending 值级化”整体做。

### 2.5 E 类（164 行 / 129 函数 / 70 目标）

- 声明栈 offsets 有洞（`offsets.size() != offsets.back()/4+1`），被 `evaluate_call_gate` 的 `contiguous` 检查和
  `target_group_abi_usable` 的 `sparse stack offsets` 检查直接拒绝；detail 形如
  `sparse stack offsets [4] (declared slots 2, pending 2)`。
- Top：`sub_40CAD0` 24（18 funcs）、`sub_45CB20` 13（8）、`sub_40A160` 6（3，`[4,8]`）、`sub_47A6C0` 6（3，`[4,8]`）、
  `operator new(uint,void *)` 6（5，`[4]`）、`sub_438120` 5（`[0,8,12]`）、`sub_40B660` 4（`[4,8]`）、
  `sub_45CA30` 4、`sub_45CAC0` 4、`sub_48A440` 4、`___FrameUnwindToState` 3（`[0,8,12]`）、
  `___crtGetStringTypeA` 3（`[0,4,8,12,16,20,28]`）等。
- 其中 `sub_40A160`/`sub_47A6C0`/`sub_438120`/`operator new(uint,void*)` 等的 `ret imm` 也大于声明槽数，
  但主因是 sparse gate；即便 A 修好仍会被 sparse 拒。
- 39 个函数目前只有 `call_args_mismatch(+伴随)` 这一类 blocker；允许按 offsets 洞映射（把洞当未用槽，
  pending 仍按调用方实际 push 数）即可直接翻盘（strict 39）。

### 2.6 F 类（220 行 / 210 函数 / 87 目标）

- 全为**保存寄存器 push 未被 emitter 结构识别**导致 pending 多算：push 的寄存器∈{ebx,esi,edi,ebp}，且从函数入口到
  该 push 前该寄存器未被写过（所以它是保存入参现场，而非本次实参值）。常出现在：
  - 无 `push ebp; mov ebp,esp` 帧的 frameless thiscall 函数入口：`push esi; mov esi,ecx; ...; push arg; call`；
  - 有 cookie/SEH 注册的非标准 prologue 之后：`sub esp,...; mov eax,fs:0; ...; push ebx; mov ebx,...; push esi; push edi`；
  - 中段 `push esi` 保存后再 `push esi` 作为 `this` 实参（`operator delete` 的 0x4FA7AD、0x4FCF4F 等）。
- 代表：`operator delete` 6 行（`sub_4FA798` @ `0x4FA7AD`：`push esi`（保存，0x4FA7A1）+ `push esi`（this 实参，0x4FA7AC）→ p=2 vs1）；
  `operator new[]` 中也有保存 push 版本；`_memset` 6 行（`sub_43E550` @ `0x43E560`：入口 `push ebx;...;push esi; push edi` 保存 + 3 个实参 → p=5 vs3）；
  `sub_4AAA50` 8 行（`push ebp; mov ebp,esp; push esi; push edi; push eax; call` → p=3 vs1）；
  `sub_4AAC00/AACA0` 各 6、`sub_453A60` 5、`sub_43E550` 4、`__ftol2_sse` 4、`std::_Xout_of_range` 4、`__errno` 4、`sub_489E50` 3、`__calloc_crt` 等。
- F 的 210 个函数中 **209 个同时有 `pop_without_push`**（保存 push 未结构识别 ⇒ 对应 epilogue pop 失配）；
  另 210/210 有 `push_surplus`、210/210 有 `call_args_unconsumed`。因此单看 strict base 翻盘只有 1，
  但把 save push 识别为结构 push（同时配对 epilogue pop）可翻盘约 **45** 个函数（上限代理）。

### 2.7 重叠因素（非互斥）

- 带保存 push 的 `call_args_mismatch` 共 **290 行**：其中 F 220（主因）、D 61、B 8、E 1。也就是说
  “看到 pending 多”不都是 F：例如 `sub_41BF50` 的 68 行保存 push 是 F（去掉后 pending 正好 1 槽匹配），
  其余 315 行是 D2 surplus；`_sprintf_s` 8 行既有保存 push 又有变参超槽（主因 B），修 B 时若不同时修 F，
  这些调用仍会把保存寄存器值当成变参传入。
- D 类内也有 61 行带保存 push（但去掉保存 push 后仍 p≠s，所以主因仍是 D2）。
- C 类 38/38 函数带 `esp_relative`，13 函数带 `push_cross_block`；B 121 函数中 24 有 `push_cross_block`、
  68 有 `pop_without_push`；E 129 函数中 54 有 `esp_relative`、23 有 `pop_without_push`。
- `call_args_unconsumed`（7,709 行）和 `call_arg_missing`（3,436 行）绝大部分是这些阻塞的伴生记录（§3、§4）。

### 2.8 不确定/残余（影响约 ±20–30 行）

- 归类依赖“push 前寄存器是否被写过来识别 save-push”，对 `sub_4F1557` 的 5×`push 0`（noreturn abort 辅助）、
  `__convertTOStoQNaN` 的 `push edx`（`fnstcw [esp]` 当栈临时槽）、`GetSharedTimerQueue` 的 p=2 vs0 等
  “非实参但非保存寄存器 push”未单列，目前落入 D2_gt（约 20 行）。它们本身也是调用方栈用法/非实参 push，
  不影响“A/B/C/E 与 D2 大方向”的结论。
- varargs 放行（B）与 join/lost 门的交互：B 类中至少 `_sprintf_s` p=3 的 3 个 join 块、`sub_408050` p=3 的 2 个 join 块
  仍带 join 标记；报告建议 B 的修复必须**继续保留 lost/join 阻断**，避免静默少传变参。

---

## 3. `indirect_target_args_mismatch`（213 行 / 146 函数）

- 213 行全部与 `indirect_calls.tsv` 的 `manual_unsupported / indirect_target_args_mismatch` 一一对应；
  `incompatible.tsv` 的 `target_ea` 是槽（`call m_abs32`）或 0（`call r32`，带 `target_slot=`），
  真实目标要从 `indirect_calls.tsv` 的 `note` + `import-contracts.tsv` 解析。
- **目标构成与题面假设不同**：213 行解析后是 **66 个 Win32 DLL import API**，全部是 `import`（
  `KERNEL32/GDI32/USER32/WINMM/ole32` 等）；**D3DX9 目标 0 个、内部函数 0 个**。D3DX 的 mismatch 全在上一节的
  `call_args_mismatch` 里（直接 `call j_D3DX*`）。`call(m_abs32)` 137 行、`call(r32)` 76 行。
- 方向/机制总览：

| 形态 | 行数 | 机制 |
|---|---:|---|
| pending > target slots，pending 含保存 push | **77** | F 同型：保存寄存器 push 未被结构识别；例如 `EnterCriticalSection`（槽 1，p=2/3，入口 `push ebx/push esi/push edi` 保存 + 1 个实参），`mciGetErrorStringA`（槽 3，p=5），`GetCurrentObject`（槽 2，p=5） |
| pending > target slots，无保存 push | **32** | D2 surplus：前面调用/后续调用共用的 pending 未消费（如 `GetModuleHandleW` 槽1/p=2–3、`InterlockedIncrement` 槽1/p=2–3、`DecodePointer` 槽1/p=2–3、`CloseHandle` 槽1/p=2） |
| pending < target slots，带 `pending lost after join` | **22** | D1：join 冲突清 pending（如 `LeaveCriticalSection` 5 行全为 lost；`InterlockedDecrement` 5 行） |
| pending < target slots，无 lost 标记 | **42** | D2 prevcall：前一个调用把 pending 清空/截断。典型 `GetProcAddress` 24 行：0x4FEC91 `push 0x5370bc; push 0x53706c; call [IAT GetModuleHandleW]; push eax; call [IAT GetProcAddress]`，第一调用后 pending 被清，GetProcAddress 只剩 1 个参数（槽 2）；`CreateFileA` 5 行、`TlsSetValue` 2 行等同型 |
| pending == target slots，但 `pending lost after join` | **40** | D1 纯 join lost：数目碰巧相等但值不可信，仍被 `pending_lost` 置 mismatch（`InterlockedDecrement` 6、`QueryDepthSList` 5、`EnterCriticalSection` 3、`GlobalAlloc`/`CloseHandle`/`InterlockedIncrement`/`InterlockedFlushSList` 等） |

合计：`pending > slots` **109**（77 save + 32 surplus）；`pending < slots` **64**（22 lost + 42 prevcall）；
`pending == slots 且 lost` **40**。总带 `pending lost after join` 标记 = 40+22+3 = 65 行。

### 3.1 Top 15 目标（按真实 API 名合并；GtSave/GtNoSave/LtLost/LtNoSave/EqLost 均为行数）

| # | 实际目标（DLL!API） | 行数 | Gt+save | Gt+nosave | Lt+lost | Lt+nosave | Eq+lost | 形式（主） | 样例（func @ site；detail） |
|---:|---|---:|---:|---:|---:|---:|---:|---|---|
| 1 | `KERNEL32.dll!GetProcAddress` | 25 | 1 | 0 | 0 | 24 | 0 | call(r32) 20 / m_abs32 5 | `0x004F0CE5` @ `0x004F0D0F`：2 槽、p=3（gt save）；lt 样例 `0x004FEC6C` @ `0x004FECA2`：2 槽、p=1 |
| 2 | `KERNEL32.dll!InterlockedDecrement` | 15 | 4 | 0 | 5 | 0 | 6 | m_abs32 10 / r32 5 | `0x00405050` @ `0x00405071`：1 槽、p=1、pending lost after join |
| 3 | `KERNEL32.dll!EnterCriticalSection` | 15 | 12 | 0 | 0 | 0 | 3 | call(m_abs32) | `0x004B6390` @ `0x004B63E0`：1 槽、p=2（保存 push + 实参） |
| 4 | `KERNEL32.dll!DecodePointer` | 8 | 1 | 7 | 0 | 0 | 0 | m_abs32 5 / r32 3 | `0x004E861A` @ `0x004E862F`：1 槽、p=2 |
| 5 | `KERNEL32.dll!QueryDepthSList` | 8 | 1 | 2 | 0 | 0 | 5 | r32 5 / m_abs32 3 | `0x004FBED2` @ `0x004FBF56`：1 槽、p=1、pending lost after join |
| 6 | `KERNEL32.dll!GetModuleHandleW` | 8 | 0 | 8 | 0 | 0 | 0 | m_abs32 5 / r32 3 | `0x004FEBE0` @ `0x004FEBFC`：1 槽、p=3 |
| 7 | `KERNEL32.dll!CreateFileA` | 7 | 1 | 1 | 0 | 5 | 0 | m_abs32 5 / r32 2 | `0x0042D580` @ `0x0042D5C4`：7 槽、p=1（前调清 pending） |
| 8 | `KERNEL32.dll!InterlockedIncrement` | 5 | 3 | 1 | 0 | 0 | 1 | r32 3 / m_abs32 2 | `0x00405050` @ `0x0040505F`：1 槽、p=3 |
| 9 | `KERNEL32.dll!GlobalAlloc` | 5 | 4 | 0 | 0 | 0 | 1 | call(m_abs32) | `0x0041A6C0` @ `0x0041A6E2`：2 槽、p=2、pending lost after join |
| 10 | `KERNEL32.dll!CloseHandle` | 5 | 4 | 0 | 0 | 0 | 1 | r32 4 / m_abs32 1 | `0x0042E1F0` @ `0x0042E2A8`：1 槽、p=2 |
| 11 | `GDI32.dll!GetCurrentObject` | 5 | 5 | 0 | 0 | 0 | 0 | call(m_abs32) | `0x00456C90` @ `0x00456CDF`：2 槽、p=5 |
| 12 | `KERNEL32.dll!LeaveCriticalSection` | 5 | 0 | 0 | 5 | 0 | 0 | m_abs32 4 / r32 1 | `0x0047E890` @ `0x0047EB8C`：1 槽、p=0、pending lost after join |
| 13 | `KERNEL32.dll!InterlockedFlushSList` | 5 | 2 | 2 | 0 | 0 | 1 | r32 4 / m_abs32 1 | `0x00508A08` @ `0x0050880B`：1 槽、p=3 |
| 14 | `WINMM.dll!mciGetErrorStringA` | 4 | 4 | 0 | 0 | 0 | 0 | call(m_abs32) | `0x004042C0` @ `0x004042F2`：3 槽、p=5 |
| 15 | `GDI32.dll!SelectObject` | 4 | 1 | 0 | 2 | 0 | 1 | m_abs32 3 / r32 1 | `0x00404EE0` @ `0x00404F29`：2 槽、p=4 |

- 结论：213 行中无一条是 import-contract 的栈槽数写错（contract 均 `ok/Usable`；唯一 varargs import `wsprintfA`
  的 3 行全是 `lt + lost after join`，是 join 丢 pending，不是栈槽契约）。主要修复杠杆仍是和直接调用同一套
  pending 引擎：F 保存 push 77 行、D2 surplus/prevcall 74 行、D1 join 65 行（含重叠 3 行）。
- 不建议为这些 API 再改 `import-contracts.tsv` 槽数来“迁就 pending”——会把真实缺参/多参掩盖成错误调用。

---

## 4. `call_arg_missing`（3,436 行 / 1,008 函数）与伴生关系

### 4.1 生成机制

在 `lower.cpp` 的 `emit_direct_call` 门槛路径：任何被 gate 拦下的**直接调用**（非 import shim、非 live typed）
在 `record_gate_diagnostics` 中按目标声明的栈 offsets 逐槽检查 `k < pending.size()`，不够就为每个缺失槽
记一条 `call_arg_missing`（detail=`missing stack argument at offset ... for call @...`），action=`placeholder`；
它与 `call_args_unconsumed`（handle_manual_call 为每个 pending push 记的伴生）一起，是 manual call 的**伴随诊断**，
不是独立 blocker。

### 4.2 精确重叠统计

- `call_arg_missing`：3,436 行、**1,219 个 distinct call sites**、1,008 个函数；全部 action=`placeholder`；
  mnemonic：`jmp` 2,142 行、`call` 1,294 行。
- 按调用点与 `incompatible.tsv` 同 `(func_ea,site_ea)` 对齐：
  - **1,080 个 sites / 3,071 行**与 `call_args_mismatch` 同站点（`call_args_mismatch` 的 2,385 个 sites 中有 1,080 个带 missing）；
    其中 `call` 940 行 + `jmp` 2,131 行。
  - **139 个 sites / 365 行**与 `callee_abi_unsupported` 同站点（`call` 354 + `jmp` 11）。
  - **0 个独立站点**（没有第三种情况；无 `call_arg_missing` 单独出现的调用点）。
- 按原因集合看函数：1,008 个函数中含 `call_arg_missing` 的 reason 组合有 190 种；
  **纯阻塞函数 = 0**（无论是否允许伴生 `call_args_unconsumed`），即没有任何函数只靠它阻塞；
  这些函数全部是 `emitted_local_manual`。
- 与 `push_cross_block`：1,008 个函数中 **186 个**也含 `push_cross_block`；`call_arg_missing` 的 3,436 行中
  有 649 行父调用主因是 D（其中 D1 367? 实为 D1 368、D2 281）、其余 A 2,130 / C 152 / B 114 / E 26。
- Top 目标（missing 行数 / caller 函数数）：
  - `___CxxFrameHandler3` **2,008 行 / 502 函数**（=58.4% 的全部 missing 行；每个尾跳缺 4 槽）
  - `_sprintf_s` 111 / 47；`sub_408050` 72 / 30；`j_D3DXMatrixTranslation` 66 / 17；
    `j_D3DXMatrixScaling` 62 / 16；`_strcpy_s` 28 / 15；`_memcpy` 26 / 8；`sub_441410` 24 / 8；
    `__startOneArgErrorHandling` 21 / 6；`sub_4BFDA0` 19 / 18；`_CxxThrowException` 19 / 18。
   前 10 目标占 71%。
- 按父 `call_args_mismatch` 主因归类（行）：A **2,130**（A1 2008 + A2 122）、D **649**（D1 368 + D2_prev 281）、
  C 152、B 114、E 26、F 0；再加 `callee_abi_unsupported` 365 = 3,436。

### 4.3 与 `call_args_unconsumed`（7,709 行）的关系

- `call_args_unconsumed` 7,709 行 / 1,392 函数 / **3,104 个调用点**；detail 形如
  `consumed by manual call @0x... call`，是 `handle_manual_call` 对 manual call 的每个 pending push 自动追加的行。
- 父调用 `incompatible.tsv` reason（行）：`call_args_mismatch` 4,257；`callee_abi_unsupported` 2,224；
  `indirect_signature_ambiguous` 530；`indirect_target_args_mismatch` 498；`indirect_target_ambiguous` 185；
  `indirect_target_unsupported` 8；`unknown_target` 4；`indirect_target_abi_unavailable` 2；`fp_or_vector` 1。
- 其中归到 `call_args_mismatch` 主因的 4,257 行：A 589（A3 284+A4 305）、B 813、C 58、D 1,727
  （D1 197+D2_prev 176+D2_surplus 1338+D2_other 16）、E 494、F 576。
- 结论：**`call_args_unconsumed` 与 `call_arg_missing` 都不构成独立修复目标**——它们随父 manual call 的消失
  成组消失；任何只看它们的“优化”都是改报表不是改语义。

---

## 5. 高杠杆可修项排序（行数消减 + `emitted_auto` 翻盘估算）

### 5.1 按主因汇总（主行 + 归因伴生行）

“归因伴生行”= 该主因调用点上的 `call_arg_missing + call_args_unconsumed + push_surplus`（不含函数里其它无关
manual spot，也不含独立的 `push_cross_block`/`pop_without_push`/`callee_abi_unsupported` 等）。
“strict 翻盘”= 该函数所有 local manual 行 reason ⊆ `{call_args_mismatch, call_arg_missing, call_args_unconsumed, push_surplus}`，
且全部 `call_args_mismatch` 主因都属于该类；“上限翻盘”= 再允许 `push_cross_block` 与 `pop_without_push` 作为可被
该类修复连带清掉的 reason（对这些类偏乐观，仅作上限）。

| 类 | 主行 | caller 函数 | 主行+归因伴生行 | strict 翻盘 | 上限翻盘 | 备注 |
|---|---:|---:|---:|---:|---:|---|
| A | 862 | 645 | **3,899** | **81** | 87（当前快照；A2 49+A3 12+A4 26） | A1 2,510 总行但 strict 翻盘 0；A2 85 行换 46 翻盘最高 ROI；A3 39 行/10 翻盘；A4 236 行/25 翻盘 |
| B | 214 | 121 | 1,285 | **23** | 46（含 pcb/pop 上限，不可靠；保守取 strict 23） | 7 个 varargs 目标；必须保留 lost/join 门 |
| C | 54 | 38 | 264 | **0** | 0 | 38/38 函数同时有 esp_relative；需与 FP/esp 栈槽 lowering 合并做 |
| D | 871 | 427 | **4,098** | **28** | **109** | 其中 D2=681 主行（554 surplus + 122 prevcall + 5 other）；D1 190 主行 strict 1 / 上限 35 |
| E | 164 | 129 | 698 | **39** | 39 | 164 行换 39 翻盘，flip/行效率最高之一；改 sparse gate 低风险 |
| F | 220 | 210 | 1,120 | **1** | **45** | 209/210 函数同时有 pop_without_push；save push 识别与 pop 配对一起做才翻盘 |

> 注：翻盘是静态代理上限，真正是否翻盘仍以重跑 emitter 为准（本轮只读不重建）。strict 口径下各主因
> 要求函数只有一个 mismatch 主因，因此六个类的 strict 翻盘彼此不相交，合计 **172 个 distinct 函数**
> （当前 2,250 个 `emitted_local_manual` 的 7.6%）；“上限翻盘”合计 326 个（14.5%），但它允许把
> `push_cross_block`/`pop_without_push` 也算作连带清除，尤其 B=46 偏乐观。主要价值是先把
> 11,364 行（主因+伴生）里的绝大部分清掉，暴露后续独立 blocker。

### 5.2 建议排序（按“翻盘/行数 × 实现代价”）

1. **A：先做 ABI/调用边界的 3 个无争议子项，合计 360 主行（A2+A3+A4；另 A1 单列 502 主行 + 2,008 missing）**
   - **A2 尾跳 thunk（85 行/85 函数，strict 46 翻盘）**：调整直接尾跳的 gate/发射，让 `jmp` 到有栈参的组内函数
     按本函数签名转发原栈帧（或对 `sub [esp+arg],imm; jmp` 这类 stdcall thunk 识别为继承 1 槽）。
     这是全表**翻盘/行数最高**的单独动作。
   - **A4 cdecl 少算未读实参（236 行/99 函数，strict 25 翻盘）**：按“调用点 `push` p 且 call 后 `add esp,4*p`”
     给目标补足 ABI 槽数，或直接在 `apps/age-engine/abi/manual-overrides.tsv` 为 Top 目标补真实 `GROUP/MEMBER`
     签名。优先 target：`sub_4BC360`(81)、`sub_4BC380`(77)、`nullsub_1`(26)、`_atoi`(11)、`sub_407CD0`(4)、
     `sub_4996C0`(3)、`sub_48EDD0`(3)、`sub_42A2C0`(2)、`sub_4BEDC0`(2)。仅前 4 个就 195 行。
   - **A3 `ret imm` 漏计（39 行/25 函数，strict 10 翻盘）**：`resolve_body_abi`/槽数计算中加
     `slots = max(offsets.back()/4+1, ret_imm_bytes/4)`；优先目标 `std::exception::exception`（9）、
     `sub_4350E0`（10）、`sub_4CF250`（3）、`sub_4350B0`（2）、`sub_485F90`（2）等。
   - **A1 `___CxxFrameHandler3`（502 行/502 函数 + 2,008 missing = 2,510 行）**：不在 strict 翻盘里（0），
     但它是**报表行数最大单项**（手工可读性、`call_arg_missing` 58% 来源）；SEH funclet 的 `jmp ___CxxFrameHandler3`
     有固定形态（`mov eax, offset stru_xxx; jmp ___CxxFrameHandler3`，位于 EH cleanup 尾部 chunk），
     若识别为 handler 分发尾跳（不要求 pending=4），可一次删 2,510 行。

2. **D2：pending 记账改成 callee-cleanup 感知（681 主行 / 2,662 归因伴生行，合计 3,343 行；strict 20、上限 52）**
   - `simulate_pending`/`handle_manual_call` 目前对任何 `Op::Call` 清空整个 pending。改为：
     - 直接调用目标有 `ret_imm=4*r`（stdcall/thiscall callee-cleanup）时，只消费顶层 r 个 pending push；
       若 `pending.size() > r`，gate 不应判 mismatch（surplus 是留给后续调用的）——这正是 `sub_41BF50` 383 行
       的 315 行 D 及触发它的 `sub_41B640/41C300/454FA0/441060/42AEA0/4AAA50/...` 整族。
     - 0 栈槽的 cdecl 调用（`__ftol2_sse` 等）不应清掉非本次实参的 pending；按 callee 实际消费槽数清顶层。
   - 收益最大且机制集中；`D2_prevcall` 122 行（`TraceContextEvent`、`GetProcAddress` 等）会自动随之消失。
     D1（join loss 190 行）建议暂缓：strict 翻盘 1、上限 35，需要 pending 值级 phi，成本高。

3. **E：允许 sparse stack offsets（164 行/129 函数，strict 39 翻盘，flip/行效率最高）**
   - `evaluate_call_gate` 的 `contiguous` 检查和 `target_group_abi_usable` 的 `offsets.size()!=count` 可直接放宽为：
     只要 `pending.size() >= offsets.back()/4+1` 且每个声明的非洞槽 k 能取到对应 pending 值即可发射
     （洞槽未用；`live_typed_arguments` 已按 offset 取 `pending_[n-1-k]`）。
   - Top：`sub_40CAD0`(24)、`sub_45CB20`(13)、`sub_40A160`(6)、`sub_47A6C0`(6)、`operator new(uint,void*)`(6)、
     `sub_438120`(5) 等；39 个纯 E 阻塞函数可直接 `emitted_auto`。

4. **可并行的第二梯队**
   - **F save-push 识别（220 行/210 函数，上限 45 翻盘）**：把 prologue 里被 cookie/SEH/非标准指令打断的
     `push ebx/esi/edi/ebp` 及其 epilogue `pop` 纳入结构配对（`sub_4AAA50`、`_memset`、`operator delete` 等）；
     与 pop_without_push 一起修，能同时清掉 ~1,120 行并翻 45 个函数。
   - **B varargs（214 行/121 函数，strict 23 翻盘，+1,071 行伴生）**：给 7 个目标在 `manual-overrides.tsv`/ABI 推断里
     去掉“取 ArgList 地址”产生的 +1 假固定槽（`_sprintf_s`/`sub_408050`→3，`sub_4A1C50`→2，`sub_4BFDA0`/`sub_4BFD50`/`sub_4BFE00`/`_printf`→1），
     并对 varargs 调用允许 `pending >= fixed`；同时保留 `pending_lost/join` 阻断。
   - **C / D3DX FP 栈参（54 行，翻盘 0）**：只做它不翻函数（38/38 caller 还有 esp_relative）；若 `esp_relative`
     改成栈槽/FP 原生参数 lowering，再把 `sub esp,N + fstp [esp]` 计入 pending（或直接作为实参表达式）才有翻盘价值。
     当前收益仅是 54 主行 + 210 伴生行。

### 5.3 最小落地建议（若只做 2–3 件）

- **第一件：D2 callee-cleanup 感知的 pending 消费**（681 主行、3,000+ 伴生行；同时清 indirect 的 D2 42+32 行）。
- **第二件：A2 尾跳 thunk + A3/A4 ABI 槽数补齐**（85+39+236 = 360 主行，strict 翻盘 46+10+25 = 81；
  若含 A1 handler 处理再减 2,510 行）。
- **第三件：E sparse 放行**（164 主行、39 翻盘，改动面最小、风险可控）。

---

## 附：关键复现口径

- 全量聚合均可对 `apps/age-engine/generated/incompatible.tsv`、`manual.tsv`、`indirect_calls.tsv`、`manifest.tsv`
  用 Python `csv.DictReader(delimiter='\t')` 重算；`call_args_mismatch` 的 `(func_ea,site_ea)` 与 `manual.tsv`
  对应行一一对应（2,385 = 2,385，无重复、无缺行）。
- 方向计数：`detail` 正则 `pending stack args (\d+) != declared slots (\d+)`；sparse 为 `sparse stack offsets`。
- 目标原型/声明槽：`apps/age-engine/generated/functions.hpp` 中 `guest_fn_<EA>` 的 `argN` 个数。
- 目标 ret imm：`.lst` 的 `retn` 或 collapsed 函数体 capstone `ret/retn` 立即数；声明槽与 `ret_imm/4` 的差即 A3。
- 分类脚本执行时未写入仓库任何跟踪文件；临时文件在 `/tmp`，本报告在 `.tmp/age-codegen/`。
