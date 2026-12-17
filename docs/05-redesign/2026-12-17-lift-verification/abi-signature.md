# abi-signature — 核实报告（2026-12-17）

> 只读核实；日期 2026-12-17（Asia/Shanghai）；工作树 `/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，main）。
> 目标执行源：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`，PE32 x86）。
> 本报告中的“已核”= 本次独立读码/字节/PE 重解码/小探针得到；“推断”= 由已核事实推出但未直接观测；“待核”= 本次未核到。
> 未改任何 tracked 文件；未构建产品、未跑全量测试、未 commit、未起子代理。脚本与一次性探针在 `.tmp/redesign-verify/abi-signature/`。

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据（EA / 命令 / 读数，2026-12-17） |
|---|---|---|
| `.lst` 的调用约定/栈清理现实 | **已核**：展开 `.lst` 中 `retn` 2617、`retn imm` 2971（53.2% 带清栈）；collapsed 再从 PE 解码出 `retn` 1100、`retn imm` 447；合计 3717/3418（47.9% 带清栈）。`retn imm` 计数混入 EH catch/cleanup 的 `retn`，不能直接当“函数返回约定”。 | `node .tmp/redesign-verify/abi-signature/scan_sig.mjs`、`./decode_collapsed …`；14 个同时有 `retn`/`retn imm` 的 proc 全部含 `__unwind`/catch；例 `0x40A858 retn`（catch 续延）与 `0x40A899 retn 0Ch` 同属 `sub_40A4C0`。 |
| `.c` 约定标签的分布 | **已核**：`.c` 定义标记 3802 个，按定义签名：`__thiscall` 2842、`__stdcall` 421、`__cdecl` 321、`__usercall` 60、`__userpurge` 20、`__fastcall` 9、无关键字 129。`.c` 顶部有 `#define __thiscall __cdecl` 编译垫片；`__usercall/__userpurge` 的声明在 “Function declarations” 区被 `//` 注释掉，只剩定义/注释。 | `node .tmp/redesign-verify/abi-signature/counts_c.mjs`；`.c` 第 29 行 `#define __thiscall __cdecl`；`.c` 定义标记 3802（仓库工具口径“有 C 3798”，差 4 未追）。 |
| `.c` 签名不可全信 | **已核（多类反例）**：返回值/参数个数/调用约定都会错。`sub_4CF190` 标 `void` 实为 ST0 double；`sub_407540` 标 `int @<eax>` 实为 EDX:EAX，且 `@<ebx>`/`@<edi>` 是保存暂存不是参数；`sub_4B87B0` 标 63 个形参（栈参 248 B）实为 264 B 按值结构体（`retn 108h`）；`sub_407CD0` 标 1 参、4 个调用点实际都推 8 B；`sub_4D6D90` 标 1 参 cdecl、回调类型却是 2 参 stdcall；`sub_4DCD50` 标 `__fastcall` 但实为调用方清 8 B。 | 见 §1.1.3–1.1.7；`0x4CDC56 call` 后 `0x4CDC5B fstp`；`0x4078C2/0x4078C8` 写 EAX/EDX；`0x4B8C16 sub esp,108h` + `0x4B886E retn 108h`；`0x4D7674` 后 `mov [ebp+var_28],edx`；`0x4DD9BB add esp,8`。 |
| `sub_4CF190` 返回 double | **已核（与审计一致）**：`.c`/`.lst` 都写 `void __cdecl`，唯一调用点 `0x4CDC56` 的下一指令 `0x4CDC5B fstp [ebp+var_8]` 消费 ST0；函数体最后 `0x4CF1B1 call sub_4CF130`，结果留在 ST0。 | `node tools/disasm.mjs --at --ea 0x4CDC56 --lines 6`；`--at --ea 0x4CF190 --lines 30`。 |
| `sub_407540` 返回 EDX:EAX | **已核（与审计一致，且补充寄存器论证）**：`.c`/`.lst` 头写 `int __usercall sub_407540@<eax>(int@<ecx>, int@<ebx>, int@<edi>)`；实机是 `ecx=this`，`0x407579 xor edi,edi` 在首次读之前，`0x407721 push ebx` 后 `0x4077C3 mov ebx,eax`，`ebx`/`edi` 是 callee-saved 暂存；返回块 `0x4078C2 mov eax,[esi+0A5090h]` / `0x4078C8 mov edx,[esi+0A5094h]`。无直接 `call`，只有 `0x476716 jmp sub_407540`（`sub_476710` 尾跳）；后者自身也带假 `@<ebx>,@<edi>`。 | `--at --ea 0x407540 --lines 450`（或逐段）；`--at --ea 0x476710 --lines 6`；`grep -n 'call sub_407540'` 0 处；数据表 `0x526BD4 dd offset sub_476710`。 |
| 64 位 EDX:EAX 返回 | **已核**：`.c` 明写 `__int64`/`unsigned __int64` 返回的定义 7 个（`sub_47FA80/47FA90/4806F0/486570/4BC500/4BFF40/4EE040`）；另有至少 3 个 `.c` 写成 `int` 的 EDX:EAX 返回：`sub_407540`、`sub_4BF8D0`、`sub_4D7100`。 | `grep -n '^(unsigned )?__int64' .c`；`sub_4BF8D0` 体 `0x4BF8D4` 读 `dword_551E2C` 入 EDX，调用点 `0x4BC509` 后 `mov [ebp+var_C+4],edx`；`sub_4D7100` 尾 `0x4D7181 or edx,edi`，调用点 `0x4D7679/0x4D767D` 分存 EAX/EDX。 |
| ST0 浮点返回 | **已核**：返回类型为 `double`/`float`/`long double` 的 `.c` 定义 29 个（含 `sub_4C8D00`、`sub_4CF130`、`sub_4E2100@<st0>`）；另 `sub_4CF190` 为 `.c` 未声明的 ST0 返回。展开 `.lst` 中“call 后下一指令消费 ST0”的调用点 220 个，其中 219 个 callee 的 `.c` 返回 double/float/long double、1 个是 `sub_4CF190` 的 `void` 错标。 | `scan_sig.mjs`（消费集合 `fstp/fst/fadd/…`，不含 `fild`）；`--at --ea 0x4E2100` 与调用点 `0x4E22D5`。 |
| varargs 实际形态 | **已核（并纠正审计口径）**：`.c` 中 68 个 `...` 行**不是 68 个 varargs 站点**：6 个 guest 变参函数（定义+原型 12 行）、`wsprintfA` 的声明/6 个函数指针 cast/42 行 guessed-type 注释/4 行函数指针变量、2 行注释的 `sprintf_s`/`printf` 声明、1 行字符串误命中。真实 varargs 调用点下界：guest 变参函数 252 + `_sprintf_s` 365 + `_printf` 5 + `wsprintfA` 61 = **683**；另有 `_vsprintf_s` 4、`__vsnprintf_s` 2、`__vsnprintf` 1 用 `va_list`（不是 `...`）。 | `counts_c.mjs`；`scan_sig.mjs`；`grep -cE 'call +_sprintf_s'` 等。MSVC x86 `va_list` = 指向首个变参槽的 32 位指针：`sub_4BFD50` 的 `0x4BFD66 lea eax,[ebp+ArgList]`（`ArgList=byte ptr 0Ch`），collapsed `_sprintf_s@0x4E8A19` 解码为 `lea eax,[ebp+0x14]; push eax; … call 0x4ED26B`。 |
| sret（隐藏返回指针） | **待核**：`.c` 0 个 `__return_ptr`、0 个按值结构体返回类型；`.c` 的指针返回中“返回首参指针”的候选多为 `return this` 或显式 out 参数（如 `sub_453FA0`），不能机械判定 sret。**但**必须保留 sret 字段：本次已核到按值结构体**参数**（`sub_4B87B0` 264 B、`retn 108h`）正是“.c 把聚合拆成标量”的形态；旧 AOT 文档 §3.4 的 sret 建模是显式指针参数，可作为合同参考。 | `grep -c '__return_ptr' .c` 0；`sub_4B87B0` 证据见 §1.1.7；`sub_453FA0` 调用点 `0x4956FC` 后 `add esp,24h`（9 参恰好 36 B，说明首参是普通 out 参数而非隐藏 sret）。 |
| 同一函数多签名 / 函数指针转换 | **已核**：存在 `.c` 定义签名与调用点函数指针类型冲突的实例；也有一函数多调用点参数数不同的实例。`sub_4D6D90`（及 `4D6D60/70/80`）`.c` 1 参 cdecl vs 传入 `sub_4D6750` 的 `int (__stdcall *)(_DWORD**, int)`；`sub_4E3720` `.c` 4 参 cdecl vs 传入 `sub_4E3BE0` 的 5 参 cdecl；`sub_407CD0` `.c` 1 参但 4 个直接调用点全推 8 B；`wsprintfA` 在 `.c` 中至少有 `int (*)(_DWORD,const char*,...)`、`void (*)(CHAR*,const char*,...)`、`void (*)(int,const char*,...)` 三类。 | `fnptr_casts.mjs`（25 次真函数指针 cast / 16 个目标；0 个目标被 cast 成 >1 种类型；上述冲突是定义签名 vs cast 类型）；`sub_4D6750` 原型见 `.c:3449`；`sub_4E3BE0` 参数 a6 类型见 `.c:3617`；`sub_407CD0` 4 个调用点 `add esp,8`。 |
| 间接调用目标比例 | **已核（总数）**：`.lst` call 行 20491：`call sub_` 11752、`call j_` 398、`call` 到导入名 1457、其它直接符号（折叠/CRT）3828、`call reg` 3028、内存间接 15、`call ds:全局` 13（合计 20491）。导入目标可静态从 PE import/IDA 注释得到；`call reg` 的目标来源（审计：2631 对象内存/vtable、167 IAT 槽、36 call 返回值、182 回看无可写者、12 其它）本次只复核总数 3028，**未独立复核这组细分**。 | `call_classify.mjs`；审计 review-r4-calls B2 的细分为审计读数（标注）。 |
| 只有取址没有直接调用点的函数 | **已核（粗口径上界）**：`.lst` 中对函数名（proc 或 `sub_`）的 `offset` 引用目标 1638 个；其中 1546 个在展开 `.lst` 里 0 个直接 `call/jmp`。因 collapsed 区间无指令，且 `offset` 含数据表/vtable/EH/RTTI 引用，这是一个**上界**，不是“真正只被取址”的精确数。代表性签名来源：Win32 回调（`StartAddress`/`Proc`/`fptc`/`sub_4B92F0`）看 Win32 原型；CRT 回调（`sub_4539B0`/`sub_453A00`/`_atexit` 回调）看 CRT 原型；vtable/函数指针表看调用点类型或 API 合同。 | `addr_taken.mjs`；`disasm-fn show sub_41D180` 显示“调用方 0 + 取址证据 1”。 |
| 旧 AOT 材料与现有实现 | **已核**：`docs/03-emulator/aot-function-abi-design.md` 的 guest ABI 表（§3.4）、sret/EDX:EAX/ST0/varargs 事实可复用；但它是旧 AOT 的 D-ABI/U-ABI/状态机设计，新方案 §2 明确不把 `%st`/canonical/入口派发表作为前提。`apps/emulator-lift` 现有 shim 侧只有 `Conv {Stdcall,Cdecl,Varargs}`（`core/shims.h`），`ShimCall::u32(i)` 读 `[esp+4+4i]`（`core/shims.cpp:127-129`）；`gen/lift_struct.cpp` 从机器码 `retn imm` 推导清栈（多值则 0 兜底）；`gen/lift_iat.h` 用 `ShimDef::conv/argc`。这些是旧状态机实现，不是新 host ABI 签名合同。 | 文件+符号见 §1.4。 |
| Host 侧 ABI（win x64 vs macOS arm64） | **已核（探针+公开规范）**：guest 侧固定（MSVC x86），host 侧可变：win x64 >8 B 聚合走隐藏 sret 指针（RCX），float/double 返回 XMM0，64 位返回 RAX，varargs 的浮点值在整数与 XMM 寄存器各放一份；macOS arm64（Apple ABI）≤16 B 聚合在 x0/x1，>16 B 走 x8，float/double 返回 d0/v0，变参参数总在栈上，`va_list` 是 `char*`（不是 AAPCS64 的 struct）。同一 guest 签名在两端的 host 函数类型/lowering 不同。 | §1.6 探针（clang 17，2026-12-17）与 Microsoft/Apple/ARM 文档；见 §1.6。 |

## 1. 逐项核实

### 1.1 语料里的签名现实

#### 1.1.1 `.lst` 的 `retn` / `retn imm` 与 collapsed 重解码

**读数（2026-12-17）**：`node .tmp/redesign-verify/abi-signature/scan_sig.mjs`

- 展开 `.lst`（`.text` + `poly`；指令行解析，含 `align` 等伪指令的原始行数不作语义口径）：
  - `retn` 总 5588，其中 `retn`（0 清栈）2617、`retn imm` 2971（53.2%）。
  - `retn imm` 出现频次最高：`108h` 1 次、`0D8h` 1、`0C0h` 2、`60h` 1、`54h` 1、`50h` 2、`48h` 2、`44h` 6、`40h` 11、`3Ch` 3。最大的 `0x4B886E retn 108h` 属于 `sub_4B87B0`（按值 264 B 结构体参数）。
- 按 proc 函数统计返回形态：只含 `retn`（0）1727、只含 `retn imm` 1859、两种共存 14、proc 内无 `retn` 213（213 含尾跳/thunk/EH 等，不能当“没有返回约定”）。
  - 14 个两种共存的：`sub_40A4C0, sub_40B510, sub_40ED40, sub_410160, sub_43C4D0, sub_441410, sub_47C4F0, sub_47CD20, sub_47CE00, sub_47ECB0, sub_483940, sub_485BA0, sub_48DB80, _WinMain@16`；逐个检查其正文都含 `__unwind`/`catch`（`sub_47C4F0/sub_47CE00/sub_483940` 只有 `__unwind`，其余也有 catch）。例 `sub_40A4C0`：`0x40A858 mov eax, offset loc_40A859; retn`（EH catch 续延）与 `0x40A899 retn 0Ch`（正常返回）共存；`_WinMain@16` 同理。
  - ⇒ **`retn imm` 的机器计数不能直接推“栈清理/调用约定”**：EH catch handler 用 `retn` 把控制交回 EH 运行时给出的续延地址，不是正常函数返回。旧 AOT 的 `lift_struct.cpp` 就采用“该单元 `ret` 立即数唯一才取值、多值/无 ret 用 0（cdecl）”的保守口径（见 §1.4）。
- collapsed 区间（`.lst` 无指令，`.lst` 声明 1683 个 `COLLAPSED FUNCTION` + 122 个 `COLLAPSED CHUNK`）：用 PE 字节重解码（capstone，`decode_collapsed`）：
  - 1805 个区间 / 175,141 字节；解出 60,859 条指令、`ret` 1547（`ret` 0 清栈 1100 + `ret imm` 447，28.9% 带清栈）。
  - 合计（展开 + collapsed）机器 `ret`：zero 3717、imm 3418（47.9% 带清栈）。**这些是机器级计数，不是正常函数返回的计数**；EH chunk/catch 里的 `ret` 仍含在内。
- 与审计对比：审计 §2.6 的 2617/2971 与我的展开计数完全一致（`grep` 直接复核也可得 5588 = 2617 + 2971）；审计未给 collapsed 的 ret 计数，本次补上（1100/447）。审计 §2.6 说“`retn imm` 占比 53.2%”按展开口径成立；按加 collapsed 的总口径是 47.9%。

#### 1.1.2 `.c` 的约定标签与定义计数

**读数**：`node .tmp/redesign-verify/abi-signature/counts_c.mjs`（2026-12-17）

- 原始 token 计数（`.c` 全文件，含原型、定义、cast、注释以外的文本）：`__thiscall` 7291、`__stdcall` 3021、`__cdecl` 806、`__fastcall` 26、`__usercall` 122、`__userpurge` 42。审计给的 7282/3014/799/26/122/42 与我的方法有少量差异（我方 `grep -o` 全文件 token；审计可能排除了 `#define` 行/其它行），**不是实质性冲突**，但引用时应带方法。
- 按 `.c` 定义签名（`//----- (EA)` 后第一条签名，3802 个定义标记）：
  - `__thiscall` 2842（74.7%）、`__stdcall` 421（11.1%）、`__cdecl` 321（8.4%）、`__usercall` 60（1.6%）、`__userpurge` 20（0.5%）、`__fastcall` 9（0.24%）、无关键字 129（3.4%）。
  - 返回类型（定义）：`int` 1946、`void` 577、`_DWORD *` 446、`void *` 85、`BOOL` 80、`unsigned int` 72、`int *` 72、`std::exception *` 59、`char *` 56、`char` 53、`float *` 38、`double` 28、`__int64` 4、`unsigned __int64` 3、无按值结构体返回（所有 `struct ...` 返回都带 `*`）。
  - `__usercall/__userpurge` 定义中带寄存器注解的参数：`ecx` 47、`edi` 27、`ebx` 25、`esi` 22、`edx` 6、`eax` 25、`ebp` 3、`ax` 1、`dx` 1；其中 59 个定义至少有一个参数在 `ebx/esi/edi/ebp`（Hex-Rays 推断，**不是事实**，见 §1.1.4）。
- 结构事实：
  - `.c` 第 29 行 `#define __thiscall __cdecl // Test compile in C mode`；任何按 C 编译的视图都会把 thiscall 当 cdecl。
  - “Function declarations” 区的 `__usercall`/`__userpurge` 原型是 `//` 注释（例 `.c:162/199/237/…`）；这些签名只存在于定义/注释里。
  - `.c` 有 `unknown_libname_*`、`using guessed type`、`idb` 等，说明它是 Hex-Rays 改写视图，不是 ABI 真源；本报告把 `.c` 当“待验证的声明”，以机器码/调用点/函数体 liveness 为准。

#### 1.1.3 复核审计点名的 `sub_4CF190`（ST0 double）

**已核**（命令：`node tools/disasm.mjs --at --ea 0x4CF190 --lines 30`；`--at --ea 0x4CDC56 --lines 6`；`node .tmp/redesign-verify/abi-signature/scan_sig.mjs`）：

- `.c` 定义与 `.lst` 头都是 `void __cdecl sub_4CF190(float *, float *)`；函数体 `0x4CF193..0x4CF1B1` 做两次 `fpatan` 并把两个 double 存到栈，然后 `0x4CF1B1 call sub_4CF130`；`retn` 前没有 `fstp`，即 `sub_4CF130` 的 ST0 结果未被消费，直接作为本函数结果返回。
- 唯一直接调用点 `0x4CDC56`；下一指令 `0x4CDC5B fstp [ebp+var_8]`（`var_8 = qword ptr -8h`）证明调用者按 ST0 double 消费。调用者随后 `0x4CDC84 fld [ebp+var_C]` 等，无 `add esp` 直到 `0x4CDC66 add esp,8`（cdecl 2 个 4 字节参数，调用方清理）。
- 结论：**`sub_4CF190` 的返回类是 ST0 double，不是 `.c` 的 void**；`.c` 的 `void`/`.lst` 头都不可信。该函数还调用 `sub_4CF130`（double 返回），是跨函数 ST0 返回的二级证据。**ST0 返回是 x86/MSVC 浮点返回 ABI 的一部分；`.c` 把 double 返回标成 void 是反编译/签名推断错误，不是“隐式寄存器状态”。**
- 检索补充：`grep -n 'call sub_4CF190'` 只有 1 处；`offset sub_4CF190` 0 处。
- 本次同口径 st0 扫描：220 个“call 后下一指令消费 ST0”的调用点，219 个 callee 的 `.c` 返回 double，唯一 mismatch 就是 `sub_4CF190`。**说明 `.c` 的 double 返回大多数是对的，但不能因此省掉调用点验证**。

#### 1.1.4 复核审计点名的 `sub_407540`（EDX:EAX + 假寄存器参数）

**已核**（命令：`--at --ea 0x407540 --lines 450`；`--at --ea 0x476710 --lines 6`；`grep -n 'sub_407540' .lst`）：

- `.c` 原型：`int __usercall sub_407540@<eax>(int a1@<ecx>, int a2@<ebx>, int a3@<edi>)`；`.lst` 头同。
- 机器码：
  - `0x407553 push esi; 0x407554 mov esi, ecx`（`this` 在 ECX）；
  - `0x40756C push edi; 0x407579 xor edi, edi` —— **在 `edi` 首次被读之前就清零/赋值**，`edi` 是 callee-saved 临时；
  - `0x407721 push ebx`（保存）；`0x4077C3 mov ebx, eax`（此时才写 ebx）——ebx 也是保存/恢复的临时，不是入参；
  - 返回块 `0x4078C2 mov eax, [esi+0A5090h]`、`0x4078C8 mov edx, [esi+0A5094h]`；`0x4078DD retn` ⇒ 返回 EDX:EAX（64 位）。
- 调用关系：无直接 `call sub_407540`；唯一代码引用是 `0x476716 jmp sub_407540`（`sub_476710` 尾跳）。`sub_476710` 的 `.c` 也是 `int __usercall sub_476710@<eax>(int a1@<ebx>, int a2@<edi>)`，功能只是 `0x476710 mov ecx, dword_55E1BC; 0x476716 jmp sub_407540`。⇒ 错误签名会**沿尾跳链传播**；`sub_476710` 的 `ebx/edi` 注解也应来自错误的 callee 模型，而不是真实参数。
- 数据侧：`.data:0x526BD0 dd offset sub_4766E0`、`0x526BD4 dd offset sub_476710`……该表混有 stdcall 形函数（`sub_4766E0` 等）和这个 usercall 包装；表在 `.lst` 中未见代码引用（只作为数据），因此其调用者/签名来源是**待核**。
- 结论：审计说“`sub_407540` 实为 EDX:EAX，`.c` 类型/寄存器参数不可靠”**成立**；本次进一步确认 `.c` 的 `@<ebx>/@<edi>` 是假参数（liveness 反证），且 `sub_476710` 的表项会继承错签名。

#### 1.1.5 更多 64 位 / ST0 / 返回值类反例

**已核**：

- **EDX:EAX 反例**（`.c` 写成 `int`）：
  - `sub_4BF8D0`：`.c` `int sub_4BF8D0()`；机器 `0x4BF8D0 mov eax, dword_551E28; 0x4BF8D5 mov edx, dword_551E2C; … 0x4BF8DF cmp ecx,0FFFFFFFFh; … 0x4BF8E4 call sub_4EE040; 0x4BF8E9 cdq; retn`；调用点 `0x4BC509`/`0x4BC650` 分存 `[var_C]=eax`/`[var_C+4]=edx`；`0x4BFF47` 后 `adc edx,[ebp+arg_0+4]`。`.c` 的 `sub_4BC500` 还报 `v2 is possibly undefined`（Hex-Rays 只看到低 32 位）。
  - `sub_4D7100`：`.c` `int __cdecl sub_4D7100(int)`；机器体用 `shld edi,esi,8`/`or edx,edi` 拼 64 位，尾 `0x4D7181 or edx,edi; retn`；调用点 `0x4D7674` 后 `0x4D7679 mov [ebp+var_2C],eax`（`0x4D767A`）与 `0x4D767D mov [ebp+var_28],edx`。
  - 审计未点名这两个；它们说明“`.c` 没写 `__int64`”不等于不是 64 位返回。`.c` 明确写 64 位的定义只有 7 个（§0 表）。
- **ST0 更多佐证**：
  - `sub_4E2100`：`.c`/`.lst` `double __usercall sub_4E2100@<st0>(_DWORD *@<eax>)`；机器只写 EAX（参数）和 ST0（`fstp/fld` 序列），不写 EDX；调用点 `0x4E22D5` 后 `fmul dbl_51D7F8` 消费 ST0，随后 `0x4E22E0 lea eax,[edx+1]` 继续使用 EDX（循环变量）。
  - `sub_4C8D00` `.c` 返回 `long double`（MSVC x86 8 字节）、`sub_4CF130` 返回 `double`；与 `.c` 的 double 定义一致。
- **`.c` 返回值可能纯属噪音**：`sub_44AD70` `.c` 返回 `__m64 *`，唯一调用点 `0x450E75` 后 `jmp loc_450EA8` 根本不读 EAX；该返回类型不应作为 ABI 合同（原型报告也提到这点；本次复核调用点未见 EAX 使用）。
- **方法学（已核）**：仅在调用点看到 EDX 被使用，**不能**推出 EDX:EAX 返回——调用者可能只是把 EDX 当 caller local 跨调用保留。例：
  - `sub_4CF2D0`（`.c` 只返回 int，函数体 `0x4CF2D0..0x4CF2E2` 只碰 EAX），调用者 `sub_4CF2F0` 在 `0x4CF303` 后 `test edx,edx`；
  - `sub_47CC10`（只碰 EAX，`0x47CC22/0x47CC28 retn`），调用者 `0x47F6D4 mov [edi+464h], edx`；
  - `sub_4E2100`（不写 EDX），调用者 `0x4E22E0` 继续用 EDX。
  - 本次 `edx_scan2.mjs` 得到 15 个“`.c` 非 64 位但调用后 3 条内用到 EDX”的候选；人工核到 `sub_4BF8D0`/`sub_4D7100` 是真 EDX:EAX 返回，其余多为 callee 不写 EDX 的 caller local（或 `cdq` 等隐式写 EDX）。⇒ **返回类推断必须检查被调方的写集（是否写 EDX/ST0），不能只看调用点用法。**

#### 1.1.7 thiscall / fastcall / usercall / 按值结构体 / `ret n` 的独立例子

**已核**：

- **thiscall（真实）**：`sub_401080`/`sub_401100` `.c` thiscall；`0x401080` 体 `mov esi,ecx`；调用点 `0x4558C2 mov ecx,eax; 0x4558C4 call sub_401080`（无栈参）；`0x4558E0 mov ecx,esi; 0x4558E2 call sub_401100`（this in ECX + 2 个栈参被推）。`.c` 的 thiscall 与机器一致。占比见 §1.1.2（2842 个定义）。
- **fastcall（真实 stdcall 清栈）**：`sub_40ED40` `.c` `int __fastcall(a1,a2,void*,int)`；调用点 `0x40F783 mov ecx,esi; 0x40F78B call sub_40ED40`，之前 `push ecx`/`push edx` 两个栈参；函数体以 `ecx` 为 a1、`edx` 为 a2；结尾 `retn 8`（2 个栈参 ×4）——与 MSVC fastcall 规格一致。`sub_4CDB40` 同理（`retn 8`，`pExceptionObject`/`arg_4` 在栈）。
- **fastcall 标签与清栈责任不一致（反例）**：`sub_4DCD50` `.c`/`.lst` 写 `void __fastcall sub_4DCD50(float*, float*, float, float)`；机器 `0x4DCD54 fld dword ptr [edx]`、`0x4DCD59 fld dword ptr [ecx]`（前两参在 ECX/EDX），第三/四参在 `[ebp+arg_0]/[ebp+arg_4]`；函数结尾是 `0x4DCE0D retn` / `0x4DCE13 retn`（**0 清栈**）。调用点 `0x4DD9B6` 前 `sub esp,8; fstp [esp+..]` 两次，调用后 `0x4DD9BB add esp,8`（**调用方清栈**）。MSVC 规范（`__fastcall`：被调方弹栈；我另用 `clang++ --target=i686-pc-windows-msvc` 的 fastcall 浮点探针得到 `retl $8`）与本函数不一致。⇒ `.c` 的 `__fastcall` 标签不能同时推出参数位置和清栈责任，必须分开记录。
- **usercall（寄存器参数 + ST0 返回）**：`sub_4E2100`（arg `@<eax>`、返回 `@<st0>`）见 §1.1.5；`.c` 中 `__usercall` 定义 60 个、`__userpurge` 20 个（§1.1.2），有 59 个含 `ebx/esi/edi/ebp` 参数注解；但 `sub_407540` 已证注解可假。标注 `@<edx>@<ecx>` 的 fastcall 风格参数（如 `sub_4DDEB0`、`sub_4E0600`）还需逐个用 liveness 核查；本轮只抽核了 `407540/4E2100`。
- **按值结构体参数 / 大 `retn`**：
  - `sub_4B87B0`：`.c` `void __userpurge sub_4B87B0(int a1@<ecx>, int a2..a63)`（63 个形参：1 个 this@ecx + 62 个栈标量 = 248 B）；机器 `0x4B8862 lea esi,[ebp+arg_0]; 0x4B8865 rep movsd`（`ecx=42h` ⇒ 66 dword = 264 B）并 `0x4B886E retn 108h`（264 B）。调用者 `0x4B8C16 sub esp,108h; 0x4B8C1C mov edi,esp; 0x4B8C1E mov ecx,42h; 0x4B8C23 lea esi,[ebp+var_420]; 0x4B8C29 rep movsd; 0x4B8C2B mov ecx,ebx; 0x4B8C2D call sub_4B87B0`。⇒ 实际是 **264 B 按值结构体**；`.c` 少 16 B（且只有 `.c` 的 63 个参数无法还原结构体/清栈）。
  - 同型大清栈函数还有 `sub_4B5660`（`retn 0C0h`=192 B，49 个形参）、`sub_4B58C0`（`retn 0D8h`=216 B，55 个形参）、`sub_4531B0`（`retn 0C0h`，49 个形参；三者均含 this@ecx，`.c` 把栈标量展开）。它们可能是同类的按值结构体展开（[推断]：`.c` 的参数字节数与 `retn imm` 对得上，但本报告未逐个确认结构体语义）。
  - `sub_407CD0`：`.c` 1 参 `char*`；机器函数头有 `arg_0`/`arg_4`，正文只读 `arg_0`（`0x407CF5 mov ecx,[ebp+arg_0]`），`arg_4` 从未引用；4 个直接调用点（`0x40B4E4/0x40E888/0x40FD25/0x432665`）都在调用后 `add esp,8`，即实际推了 2 个栈参（8 B）。⇒ `.c` 漏掉未使用的第二实参；这不是 sret（返回 `void*` 在 EAX，且 `arg_4` 未被写/读）。
- **`ret n` 栈清理差异**：`sub_4DCD50` 是调用方清栈；`sub_4B87B0`/`sub_4B5660`/`sub_4B58C0`/`sub_4531B0` 是被调方大额清栈；`sub_407CD0` 是调用方清 8 B（虽然 callee 只用一个）。`ret imm` 并不总能由 `.c` 参数数推出（见 §1.1.6 的 2 个 mismatch 与 §1.1.7 的例子）。

#### 1.1.8 sret（隐藏返回指针）

**待核**：

- `.c` 中 `__return_ptr` 0 处；按定义返回类型没有按值结构体（`struct tagRECT *`/`struct _GLYPHMETRICS *` 等均带 `*`）——因此从 `.c` 的文本层**看不到 sret 记号**。
- 机器级 sret 的常见形态（MSVC x86：隐藏返回指针作为第一个栈参数、callee 把该指针放进 EAX；若为 thiscall/stdcall 通常由 `retn imm` 多弹 4 B）——用 `.c` 参数数 vs `retn imm` 对比，我只找到 2 个 mismatch（`sub_4B87B0` 的结构体参数 + `sub_4DCD50` 的 fastcall 清栈），没有可确认的“多 4 B”sret；cdecl 侧 `add esp = 参数字节+4` 的 309 个候选中，绝大多数可由 varargs/未使用额外参数/调用点临时栈解释（如 `sub_407CD0`、`sub_408050` varargs），不能据此确认 sret。`sub_453FA0`（`.c` `void **__cdecl(a1,...9参)`）的调用点 `0x4956FC` 后 `add esp,24h` 正好 9×4 B，说明其首参是普通 out 参数而不是隐藏 sret。⇒ **本轮没有可确认的 sret 实例**；需要专门的类型/调用点扫描（或从 C++ 源级 struct 返回点反推）。
- 但**不能因此把 sret 从合同删掉**：本作有大量按值结构体参数（§1.1.7）证明 `.c` 会把聚合按标量展开；同理 C++ 返回聚合时 `.c` 可能把隐藏返回指针当成普通指针参数。合同必须带 `sret` 标志/隐藏指针位置；旧 AOT 设计 §3.4 明确“sret 建模成显式指针参数，不依赖宿主 sret”（可直接作为 guest 侧事实复用；见 §1.4）。
- 宿主侧 sret 是另一层：win x64 >8 B 聚合走 sret（RCX），macOS arm64 ≤16 B 走 x0/x1、>16 B 走 x8（§1.6 探针）。**guest 的 sret 是 guest 4G arena 中的一个 32 位句柄**；若用 host 的按值聚合返回，结果会落在 host 栈/寄存器，必须再复制回 guest 内存——这和新方案“guest 内存经 base+handle 访问”的形态不一致。是否保留显式指针参数是要裁决的；本报告只陈述事实与代价（不裁决）。

#### 1.1.9 flags / ST0 helper 的跨函数隐式通道（独立复核）

**已核**（PE 字节重解码，`show`，2026-12-17）：

- `__CIsqrt` @ `0x4E7F70`（collapsed 20 B）：`sub esp,0xC; fst qword ptr [esp]; call 0x4F2808; call 0x4E7F8D; add esp,0xC; ret`。
  - `0x4F2808`（`__checkTOS_withFB`）字节：`mov eax,[esp+8]; and eax,7FF00000h; cmp eax,7FF00000h; jz +1; ret; mov eax,[esp+8]; ret; …` ——`cmp` 设置 ZF，`jz` 不跳时 `ret` 把 **ZF 带到调用者**。
  - `0x4E7F8D`（`start_0`）开头：`push edx; wait; fnstcw [esp]; mov eax,[esp+0Ch]; je 0x4E7FE9` ——`je` 消费跨调用传来的 ZF；中间的 `mov eax` 不影响 flags。
  - ⇒ 这是一条真实的“跨函数通过 EFLAGS.ZF 传递”的通道；它不在任何参数的签名里。**ST0 的进/出是该 helper 的 A 类 ABI 参数/返回约定（不算隐式状态）；真正超出 ABI 的是 ZF**。审计/系统库原型说 CRT 数学 helper（`__CI*`/`__ftol2*`）应内建/整体替换；**若逐函数翻译而不处理 flags，会与新方案 §1.2“不再依赖隐式寄存器状态”冲突**。相关 EA 还包含 `__ftol2_sse` `0x4E82C0`（st0 入/出）等（审计 485 个 `__CI*`/`__ftol2*` 调用点；本次只复读该链的具体字节）。
- 另注：`__CIsqrt` 链的 `call 0x4F2808` 后直接 `call 0x4E7F8D`，没有消费/清 ST0；ST0 是跨多层 helper 的返回值/参数，同时 ZF 也在跨调用。签名合同若只写 `double f(double)` 仍不能覆盖 ZF 通道。

### 1.2 全程序签名推断 vs canonical fallback：证据与可量化下界

**已核（`.lst` 计数）**：`call_classify.mjs`（2026-12-17）：

| 类别 | 计数 | 说明 |
|---|---:|---|
| `call sub_*` | 11752 | 直接到 proc 起点 |
| `call j_*` | 398 | 导入 thunk（collapsed） |
| `call <导入名>`（PE import/IDA 注释可对应） | 1457 | 主要是 Win32 API（KERNEL32/USER32/GDI32/WINMM/…） |
| `call <其它符号>` | 3828 | 折叠的 CRT/STL/具名函数（`j_` 之外） |
| `call reg`（EAX/EBX/ECX/EDX/ESI/EDI） | 3028 | 寄存器间接；`edx` 1382、`eax` 1185、`edi` 138、`ecx` 133、`esi` 104、`ebx` 86 |
| `call dword ptr`/`[ebp+var]` 等 | 15 | 对象字段/局部函数指针 |
| `call ds:dword_*`（guest 全局） | 13 | `dword_55E1B4` 7 处、`dword_55E1B8` 等 |
| **合计** | **20491** | 与审计 §2.6 的 call 总量一致 |

- 审计 B2 的 `call reg` 来源细分（2631 对象内存/vtable、182 回看无写者、167 IAT 槽、36 call 返回值、12 其它）**本次未逐项复核**；我只复核了总数 3028（`call reg` 各寄存器求和正好 3028）。因此“95% 间接目标需要标签/运行期”这类结论应标 **审计读数**，不要把细分当本次独立读数。
- **可机械推断的部分（下界）**：
  - 直接 `call sub_*` 11752 个调用点的**目标**机械可知；但目标签名不因此自动正确（见 §1.1.7 的 `sub_407CD0`/`sub_4DCD50` 等）。
  - `call <导入名>` 1457 个调用点的目标是导入；`.lst` 的 `.data` 导入注释给出各 DLL 的函数原型（`; BOOL (__stdcall *GlobalFree)(HGLOBAL)` 等）。我按该注释解析到 287 个导入名/307 个 slot 声明；审计说 310 个导入/18 DLL（我的正则漏了少数形如无名/特殊修饰的条目；**导入目标的静态可解析性成立，但总数以审计 310 为准**）。这些是 shim（宿主函数），不是 guest 函数；其 ABI 标签需按 Windows SDK/导入原型逐项确定。
  - 审计说 167 个 `call reg` 来自 IAT 槽（`mov reg,<ImportName>; call reg`）——若静态回看能识别槽地址，则目标可机械解析；这是“可机械推断”的次要部分。
  - 函数指针表：`.lst` 里 `??_7*` vtable 表 **323 个**；我的解析（`vtable_scan.mjs`）得到条目 2411（审计 2427，差异来自表的尾部/相邻数据判定口径），distinct targets 1355；这些目标**可枚举**，但表本身不携带参数/返回类型；要作为 host 调用仍需 ABI 标签或调用点类型。
  - **无法机械推断、只能靠标签/运行期**：
    - `call reg` 中“从对象字段/vtable 读出的”（审计 2631）：对象动态类型/接口类型未知时，槽位偏移不能决定签名；需要运行期对象类型/接口表，或静态类型分析（本作没有 C++ 类型输入）。
    - `call` 返回值直接当函数指针（`GetProcAddress` 等，审计 36；另 `EncodePointer` 路径）：目标在运行期才由 Win32 返回；需要运行期合成 handle + ABI 标签。
    - `call ds:全局`（13）与 `call [ebp+var]`（15 中的局部部分）：指针由运行期写入（如 `dword_55E1B4` 来自 `sub_453870` 返回值），静态可能解不出。
    - 函数指针表/回调表：`0x526BD0` 这种数据表混有不同约定（`sub_4766E0` 等与 `sub_476710` veiled 包装），表里没有类型；调用者也可能在数据里没有直接 `offset` 引用（[待核]）。
    - vtable 的**入口签名**来自 C++ 接口（Windows SDK 的 COM 接口可查；guest 自定义 vtable 只能从 `.c`/函数体/调用点推），且 `vtable` 静态条目可能被 `offset` 绑定到 adjustor thunk（例 `sub_403240` 在次级 vtable，审计原型 io-control 验证）。
- **只有取址、没有直接调用点的函数**（`addr_taken.mjs`，粗口径）：函数名被 `offset` 引用 1638 个，其中 1546 个在展开 `.lst` 里 0 个直接 `call/jmp`（**上界**：collapsed 内可能有调用；`offset` 也含数据表/vtable/EH/RTTI 引用）。其签名来源分类：
  - Win32/OS 回调：`StartAddress`（`CreateThread`）、`Proc`（`EnumFontFamiliesExA`）、`fptc`（`timeSetEvent`）、`sub_4B92F0`（WndProc）——**Win32 原型**可定（stdcall 参数个数）。
  - CRT 回调：`sub_4539B0`（`_set_se_translator` cdecl 2 参）、`sub_453A00`（`_set_new_handler` cdecl 1 参）、`_atexit` 回调（cdecl 0 参）——**CRT 原型**可定。
  - vtable/虚方法：只能从函数体（`this` 在 ECX、栈参位置）或 vtable 槽的调用点/接口定义推；`sub_41D180` 是 `disasm-fn show` 的“调用方 0 + 取址证据 1”实例。若 callee 不读参数（thunk/forwarder），`.c` 会漏参（`sub_4D6D90`/`sub_4E3720` 的冲突即此类）。
  - 数据表函数指针：`sub_476710` 这类只能沿尾跳查 callee，或看表对应契约；表本身无类型。
- **可量化下界/口径建议**：
  - 机械可定“目标”的下界 ≈ 11752（direct sub）+ 398（j_）+ 1457（import）+ 3828（其它直接符号）= 17435 个 call 的**目标**；其中 guest 函数签名仍需 body/调用点/API 校验；可静态定 shim 原型的只有 import 部分（1457 个 call）。
  - 必然要运行期/标签处理的至少 3028（call reg）+ 15（内存间接）+ 13（全局函数指针）个 call，另加 `jmp` 间接/尾跳（本次未在该统计内分解）。不要把“1457 个 import 调用可静态解析”说成“ABI 合同已可全静态”。
  - 1546 个“无直接调用点”的函数是签名推断的**风险面**（上界）；不能反过来宣称“1546 个签名都要靠 .c”。

### 1.3 varargs 的实际形态与翻译要求

**已核**：

- **MSVC x86 `va_list` = 指向首个变参槽的 32 位指针**：
  - `sub_4BFD50` `.lst`：`Format= dword ptr 8`、`ArgList= byte ptr 0Ch`；`0x4BFD63 mov ecx,[ebp+Format]; 0x4BFD66 lea eax,[ebp+ArgList]; 0x4BFD69 push eax; 0x4BFD6A push ecx; … 0x4BFD77 call _vsprintf_s`。`.c` 为 `va_start(va, Format); vsprintf_s(..., va)`，`va` 位于 `[ebp+Ch]`。
  - collapsed `_sprintf_s@0x4E8A19` 20/30 B 重解码：`mov edi,edi; push ebp; mov ebp,esp; lea eax,[ebp+0x14]; push eax; push 0; push [ebp+0x10]; push [ebp+0xc]; push [ebp+8]; call 0x4ED26B; add esp,0x14; pop ebp; ret`（参数依次为 Buffer `[+8]`、BufferCount `[+0xc]`、Format `[+0x10]`、首个变参 `[+0x14]`；`lea eax,[ebp+0x14]` 就是 va_list）。
  - collapsed `_vsprintf_s@0x4ED2E2` 重解码：把 `[ebp+0x14]`（va_list 参数）转发给 `0x4ED26B`。
  - 公开规范：MSVC 头文件 `vadefs.h` 的 `typedef char* va_list;`（在 x86；CPP reference 与 Clang 提交/注释引文）；MSVC x64 的 varargs 另有“浮点参数同时放整数寄存器和 XMM 寄存器”（Microsoft x64 calling convention 文档的 Varargs 节，2026-12-17 读取）；macOS arm64（Apple ABI）变参参数总在栈上、`va_list` 是 `char*`（Apple “Writing ARM64 code for Apple platforms” 文档；我另用 clamp 探针验证了栈传递，见 §1.6）。**x86-32 不使用 x64 的 AL 计数约定**。
- **AGE 的 varargs 定义/调用点**（`scan_sig.mjs`/`grep`，2026-12-17）：
  - guest 变参函数定义 6 个：`sub_408050`（`.c` `int(char *Buffer,int a2,char *Format,...)`）、`sub_4A1C50`、`sub_4BFD50`、`sub_4BFDA0`、`sub_4BFE00`、`sub_4C8EE0`；直接调用点 252 个（205/8/6/21/11/1）。
  - Win32 varargs shim：`wsprintfA` 61 个调用点；`.c:4356` 声明 `int (*wsprintfA)(_DWORD, const char *, ...)`；4 个 cast 行到 `void (*)(CHAR*,const char*,...)`/`void (*)(int,const char*,...)`（两种首参类型、返回忽略）；`.c` 中 42 行 `// 51D378: using guessed type ...` 注释和 4 行函数指针变量声明也含 `...`，所以“68 行 `...`”不是 68 个实际站点。
  - CRT varargs（collapsed 定义，`.c` 无定义）：`_sprintf_s` 365 个调用点、`_printf` 5；`va_list` 型（不是 `...`）：`_vsprintf_s` 4、`__vsnprintf_s` 2、`__vsnprintf` 1。
  - 合计含 `...` 的真实调用点下界 **683**（252 + 365 + 5 + 61）；另有 7 个 `va_list` 型调用点。`wsprintfA`/`_sprintf_s` 的调用点在展开 `.lst` 里，collapsed 内及寄存器间接调用未计入，故是**下界**。
- **被调方如何读参数**：
  - guest 变参函数用 `lea [ebp+ArgList]` 把栈上第一个变参槽地址作为 `va_list` 传给 `_vsprintf_s`/`__vsprintf_s_l`；`_vsprintf_s` 本身只转发这个 32 位指针。
  - `wsprintfA` 是 Win32 API（宿主 shim）：旧 AOT 的 `apps/emulator-lift/src/win32-shim/kernel32_string.cpp` 里 `shimWsprintfA` 以 `call.u32(2)` 起按格式串逐个读 guest 栈参（`ShimCall::u32` 读 `[esp+4+4i]`），寄存器定义 `s.add("user32","wsprintfA",Conv::Varargs,2,…)`。这是“varargs 参数区由调用方物化在 guest 栈、被调方按 32 位槽读”的现有实现证据（旧 AOT 实现，不是新方案前提）。
- **新方案“guest 函数 = host ABI 函数”下的对齐问题（事实与机制，不裁决）**：
  - guest varargs 的实参在 guest 栈上连续 32 位槽，`va_list` 是这个地址的 32 位 handle；如果生成函数用 host C++ 的 `...`，host 编译器会按 **host ABI** 把实参放寄存器/栈（Win x64 的浮点还双写 GPR+XMM；macOS arm64 变参全放栈），而且 host `va_list` 的表示（Win x64 指向寄存器保存区/栈；macOS arm64 `char*` 指向栈；通用 AAPCS64 是 struct）与 guest `va_list`（指向连续 32 位槽的指针）不同。因此 **host `...` 不能直接充当 guest `va_list`**；host 函数内部如果调用 guest 代码（`va_start`/`_vsprintf_s`/shim），guest 侧需要的是 guest handle/参数块。
  - 审计原型采用的具体机制（可复核的原型报告，不是产品实现）：`lift_4BFD50(g32 Format, g32 ArgList)`；调用方在 arena 物化 `[Format][var0][var1]...` 连续 32 位槽，`ArgList` = 首个变参槽的 guest 地址；host 侧 `vsprintf` shim 从 guest handle 按 4 字节读（`prototype/io-control/REPORT.md` §3.2）。这保持 guest `va_list` 语义，但需要调用点/被调方都按同一参数块合同；如果只在 host 端用 C++ `...`，会同时遇到 host ABI 差异和 guest `va_list` 不可表达的问题。
  - 另：`alloca`/VLA 和 `&arg`（参数取地址）会把 guest 参数区/局部物化到 arena；变参区和物化区的生命周期/对齐要与 guest 栈布局一致（`sub_4BFD50` 的 `ArgList=byte ptr 0Ch` 是实际偏移）。这些是 §1.3 的物化合同要求，不是建议。

### 1.4 旧 AOT 材料与 `apps/emulator-lift` 现有 ABI 处理

**已核（文档/源码，2026-12-17）**：

- `docs/03-emulator/aot-function-abi-design.md`：
  - §3.4 “guest ABI 约定表”（约行 649–664）列出 cdecl/stdcall/thiscall/fastcall/varargs 的参数、栈清理、EAX/EDX:EAX/ST0/sret 返回与 `ret imm`。其中“cdecl/stdcall/thiscall/fastcall 的参数/清栈”“varargs 也是 cdecl、x86-32 不用 AL”“sret 建模成显式指针参数，不依赖宿主 sret”“`__int64` 返回 EDX:EAX（语料 `sub_4EE040`）”“float/double 返回 ST0”“`ret imm` 先弹返回地址再加 imm”是**可复用的 guest 侧事实**（文档自己也是从本作语料核对来的）。
  - §3.1/§3.2/§3.6/§3.7 的 `%LiftEntry` 16 B 实测（Win64 RCX sret、ARM64 x0/x1）、`sret?/memarg?` 字段、host ABI 分目标差异，是可复用的 host ABI 观测；但这些都是**旧 AOT 的 IR 层面 D-ABI/U-ABI/状态机**设计：`%st`/canonical/入口派发表/组件分区/BAIL/HANDOFF 等新方案 §2 已明确不作为新模型前提（`aot-function-abi-design.md` 自己也是 v12/v13 的旧方案契约）。不能把它的 `GuestState`/`%cpu`/D-ABI 签名直接搬成新 host C++ 函数签名。
  - 旧文档 §3.4 的 sret、EDX:EAX、ST0 这些结论与新方案 §1.2 的目标不冲突；但旧文档的“签名”是 `%in/%out` 聚合和 `ret_ea` 令牌，不是宿主 ABI 函数类型。
- `apps/emulator-lift` 现有实现（文件+符号）：
  - `src/core/shims.h`：`enum class Conv : uint8_t { Stdcall=0, Cdecl, Varargs }`（**没有 thiscall/fastcall/usercall**）；`struct ShimCall { X86* cpu; Conv conv; int argc; uint32_t result; … stdcall_bytes; take_control; … }`；`ShimCall::u32(int i)`。
  - `src/core/shims.cpp:127-129`：`ShimCall::u32(i) = cpu->mem->rd32(cpu->esp()+4+4*i)` —— shim 参数从 guest 栈读，不是 host 寄存器/参数块。
  - `src/aot/lift_abi.cpp`（约 740–770）：`stdcall_bytes = (def.conv == Conv::Stdcall) ? def.argc*4 : 0`；返回时 `cpu.esp() += 4u + call.stdcall_bytes`；varargs/cdecl 为 0。可见旧实现**没有 sret/EDX:EAX/ST0 在 shim 边界的 host 签名**，返回值只写 EAX；宽返回由具体 shim 自己写 `cpu.r[]`（注释提到 `QueryPerformanceCounter` 自己写 EDX）。
  - `src/gen/lift_struct.cpp:429-480`：`retn imm16` 的清理推导：“该单元所有 ret 立即数唯一 ⇒ 用它；多退出点/不唯一 ⇒ 0（cdecl 口径）；无 ret 且所有静态出口尾跳到 T ⇒ 继承 cleanup(T)”。这是**从机器码**而不是 `.c` 推清栈的旧先例，直接适用于 §1.1.1 的 EH/多 ret 问题（并且解释了为何不能把 `.c` 的 `__fastcall` 标签当清栈依据）。
  - `src/gen/lift_struct.cpp:609-720`：间接 call 的栈清理运行期才知道，不能写 `s.esp += 0`（等于假设 cdecl）。这与 §1.2 的“未知间接目标需要 ABI 标签/运行期”同向，但它是旧状态机 esp 数据流模型；新方案没有 guest ESP 后，问题转化为“未知间接目标的签名/栈参字节/清理责任如何取得”。
  - `src/gen/lift_iat.h` 的注释/常量：`IatRow::cleanup = (conv==Stdcall)?argc*4:0`、`wsprintfA` 是 varargs、`addRuntime`/`addStub` 等；`src/win32-shim/kernel32_string.cpp` 的 `shimWsprintfA` 按 `call.u32(2+)` 读 varargs。
  - 旧 AOT 的 `Conv` 只有三种，说明**旧 shim 签名元数据不足以支撑新 host ABI 的所有形态**（COM thiscall、fastcall/usercall、sret/EDX:EAX/ST0、varargs 的 guest 参数块）；可复用的是“每个 shim 自带 conv/argc 标签、调用点按标签清栈”的思路，而不是这套枚举本身。

### 1.5 建议（不裁决）：签名合同、函数表字段、fallback 与待验证

**建议合同（guest 侧固定 + host 侧可变，字段分两层）**：

1. **guest ABI 描述（target-independent）**
   - identity：`guest_ea`、`module`、可选名字；`kind`（guest proc / thunk / EH funclet / shim / synthetic handle / callback）。
   - `calling_convention`：至少 `{cdecl,stdcall,thiscall,fastcall,usercall,userpurge,unknown}`；**不要只用约定名**：同时给“参数位置/参数类/返回类/清栈责任”的显式字段（旧 AOT §3.4 的教训）。
   - 参数：`fixed_param_count`；每个参数的 `location`（stack slot / ECX / EDX / EBX / ESI / EDI / EBP / EAX / AX / DX / guest parameter block）、`size`、`class`（int/pointer/float/double/64-bit/aggregate）、`byval`（结构体大小/布局）、`address_taken`、栈偏移；`guest_stack_arg_bytes`（含未使用/按值/64 位双槽）；`cleanup`（caller/callee/unknown）与 `ret_stack_bytes`。`guest_stack_arg_bytes` 必须和 `fixed_param_count` 分开（`sub_407CD0`、`sub_4B87B0`、varargs）。
   - `this_location`（ECX / stack / none）与 `arg` 位置一样显式。
   - `varargs`：`flag`、首个变参槽的栈偏移（`sub_4BFD50` 是 `ArgList=0Ch`）、`va_list_representation`（x86：32 位 guest 指针；不要把 host `va_list` 当 guest 值）、`va_block_materialized`。
   - 返回：`return_class`（void / int32 / 64-bit EDX:EAX / float/double ST0 / sret / aggregate / other reg）；`return_size`；`sret_pointer_location`；`return_registers`；是否为 ST0 且调用方是否消费（`sub_4CF190`、`sub_44AD70` 的反例）。
   - `writes/clobber`：被调方实际写哪些 guest 寄存器/flags/ST（至少为“返回寄存器”与“跨调用 caller local”区分）；这可用 liveness 分析或保守“非声明寄存器均视为 caller local”的策略，但必须明确规则（见 §1.7）。
   - `multi_signatures`：函数指针 cast/回调合同/不同调用点参数差异的变体列表；每个变体标 `source`（调用点/函数体/API 原型/callback 类型）与置信度。`wsprintfA`、`sub_4D6D90`、`sub_4E3720`、`sub_407CD0` 是必须能表达的例子。
   - `abi_tag`/`abi_id`：用于表项/间接调用校验；可选 `host_lowering` 每目标（win x64 / mac arm64）一个 `host_function_type`/wrapper 名。
2. **函数表项**
   - 至少：`ea/handle`、`host_fn`（按目标编译的 native 指针或 canonical thunk）、`kind`、`guest_abi_id`、`abi_tag`、`module`、`name`；若存 guest ABI 描述可共享一份表，若存 host 签名则需每目标字段。
   - 动态注册句柄（GetProcAddress/COM/EncodePointer/跨模块导出）也要带 `abi_tag` 和来源 API 原型；缺失/标签不匹配必须响亮 abort（旧原型 `FnTable` 的 Abi tag/match 是类似机制，但新方案要走真正的 host ABI 函数签名，不能只沿用旧的 `void*` cast）。
   - 多签名项：表项可存“canonical/最大栈参”与 `signature_variants`；调用点按自己的 cast/合同选变体，未命中即 abort。
3. **无信息时 fallback 选项与代价（不裁决）**
   - **A. 全程序签名推断**：调用点 + 函数体 + API 原型 + liveness。收益是保留 typed host ABI；代价：对 1546 个“无直接调用点”（上界）的函数、thunk/forwarder（`sub_4D6D90`/`sub_4E3720`）、未使用参数（`sub_407CD0`）、按值聚合（`sub_4B87B0`）、varargs、函数指针 cast 需要复杂数据流；错误会静默（`.c` 已证明）。必须加生成期一致性与 mismatch gate。
   - **B. canonical fallback**：对所有/未知函数用统一 guest 参数块+返回值/出参 handle（例如 `g32 f(guest_arg_block*)` 或统一 `sret`/参数区），只在 `abi_tag` 已知时可以优化。代价：失去“每个参数都是 host ABI 参数”的字面承诺/性能，所有调用要物化参数块（varargs/sret 天然适合）；但两端 ABI 一致、容易覆盖 varargs/sret。是否接受需裁决（与方案 §1.2 字面冲突）。
   - **C. 混合**：直接/已知函数走 typed host ABI，间接/未知/varargs/sret 走 canonical；表项/调用点带 `abi_tag` 校验。代价：两套调用路径、需要 canonical↔typed 适配；但保留可推断部分的收益。旧 AOT 的 D-ABI/U-ABI 两档与 `FnTable` 的 ABI tag 只能作为思路参照（不是新方案前提）。
   - 对 **host varargs**：由于两端 host varargs 表示不同且 host `va_list` 不是 guest 32 位指针，直接用 `...` 作为 guest variadic 的 host 签名（无论 A/B/C）都需要额外证明/包装；至少目前 corpus 证据支持“guest 参数块 + guest 32 位 va_list handle”的机制（原型已做）。这属于需要裁决/验证的边界。
   - 对 **sret**：建议表项保留 `sret` 标志与隐藏指针位置；host 侧若采用按值聚合返回，结果位置在 host 栈/寄存器，需复制回 guest arena（并在不同 host 目标上有 sret 阈值差异）；若保持显式指针参数则两端一致、代价是 host 函数形态不等于 C++ 按值返回。这是事实+选项，不裁决。
4. **需要 Windows 运行期 / 新原型验证的**
   - Windows x64 实际 MSVC（或 clang-cl）ABI 行为（本次只用 Apple clang 17 的 `x86_64-pc-windows-msvc` 交叉编译探针；§1.6 的命令可复跑，但真要产品生成要核对实际 toolchain）。
   - Windows 运行期的动态函数指针（GetProcAddress/EncodePointer/COM/跨模块导出）与 `abi_tag` 传播；`0x526BD0` 之类的数据表是否实际可达（[待核]）。
   - Win32 API/COM 接口原型（Windows SDK）与 `.lst` 导入注释/`.c` cast 的对齐（`wsprintfA` 已是反例）。
   - `__usercall`/`__userpurge` 注解的真实性（本轮只抽核 `sub_407540`/`sub_4E2100`）；要做全量寄存器 liveness。
   - 全程序签名推断在 1546 个无直接调用点上的可行性/错误率；`sub_4D6D90/4E3720/407CD0/4B87B0/4CF190/407540/4BF8D0/4D7100/4DCD50` 这些反例应作为回归夹具。
   - varargs 的 host lowering（`guest va_list` 与 host `va_list` 的对齐）在 win x64 与 macOS arm64 两端做新原型；本轮只做了 host ABI 探针，没有翻译器原型。
   - sret 的专门清点（需要类型或调用点指针流）；本轮未确认实例。
   - 完整 `call reg` 来源细分（审计 2631/167/36/182/12）与 vtable/函数指针表的目标-签名映射；本轮只复核总计数。

### 1.6 Host 侧可变：win x64 MSVC ABI vs macOS arm64 AAPCS64/Apple ABI

**已核（2026-12-17；探针文件在 `.tmp/redesign-verify/abi-signature/`）**：

探针命令（clang Apple 17.0.0，两个 target 只编译到汇编，无产品构建）：

```bash
cd .tmp/redesign-verify/abi-signature
clang++ --target=x86_64-pc-windows-msvc -O1 -S -o host_abi_probe.x86_64-pc-windows-msvc.s host_abi_probe.cpp
clang++ --target=arm64-apple-macos -O1 -S -o host_abi_probe.arm64-apple-macos.s host_abi_probe.cpp
clang++ --target=x86_64-pc-windows-msvc -O1 -S -o host_va_probe.x86_64-pc-windows-msvc.s host_va_probe.cpp
clang++ --target=arm64-apple-macos -O1 -S -o host_va_probe.arm64-apple-macos.s host_va_probe.cpp
```

| 形态 | win x64（clang 生成；Microsoft x64 ABI） | macOS arm64（Apple ABI） |
|---|---|---|
| 64 位整数返回 | `ret64`：`leaq 1(%rcx),%rax`（RAX） | `add x0,x0,#1; ret`（x0） |
| double / float 返回 | `retd`：`addsd %xmm0,%xmm0`（XMM0） | `fadd d0,d0,d0`（d0/v0） |
| 12/16 B 聚合返回 | `retS12`/`retS16`：以 `movq %rcx,%rax` 为隐藏指针，写入 `(%rcx)`；均为 sret（RCX） | `retS12`：`orr x0,x9,x8,lsl #32`；`retS16`：x0/x1（≤16 B 寄存器返回） |
| 32 B 聚合返回 | `retS32`：sret（RCX） | `retS32`：用 `[x8]` 写回（x8 间接结果寄存器） |
| 12 B 聚合按值参数 | `takeS12`：`movl 4(%rcx),%eax`（RCX 隐藏指针/按引用） | `takeS12`：用 `x0`/`x1`（寄存器传值） |
| varargs（含 double） | `call_variadic`：`movq %xmm1,%rdx`（浮点同时放 GPR 与 XMM）；`variadic_count` 把 RDX/R8/R9 存到栈保存区，`cvttsd2si 24(%rsp),%eax` | `call_variadic`：`str x1,[sp,#8]`/`str d0,[sp]`（变参全部落栈）；callee 从栈读 |
| `va_list` | 指向寄存器保存区/栈（这里 RDX/R8/R9 保存区） | Apple ABI：`char*` 指向栈（文档；探针表现为指针式推进） |
| 寄存器参数 | RCX/RDX/R8/R9（整数/指针）、XMM0–XMM3（浮点）；>8 B 聚合按引用 | x0–x7（整数/指针）、v0–v7（浮点）；使用 AAPCS64 规则（Apple 变体） |

**公共规范（2026-12-17 读取）**：
- Microsoft “x64 calling convention” `Varargs` 节：浮点 varargs 的值必须同时放在整数寄存器和浮点寄存器；参数超过前四个放栈；`__int64` 返回 RAX，float/double 返回 XMM0；POD 聚合只有 1/2/4/8/16/32/64 **bits** 可按 RAX 返回，其它由调用者在 RCX 传隐藏指针并在 RAX 返回该指针：<https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170>。
- Apple “Writing ARM64 code for Apple platforms”：Apple 的 ARM64 与标准 AAPCS64 有偏差；变参参数（variadic）按 8 字节槽压栈；`va_list` 是 `char*` 而不是标准 struct：<https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms>（我读到的是搜索片段/文档；探针与其一致）。
- ARM AAPCS64：大于 16 B 的聚合使用 x8 间接结果寄存器；通用 ABI 的 `va_list` 是保存区结构：<https://github.com/ARM-software/abi-aa/blob/main/aapcs64/aapcs64.rst>（本次未逐页复核，只用于说明 macOS/Apple 与通用 ARM64 的差异；标 [待核-公开文档细节]）。
- MSVC x86 的 `__fastcall`：被调方清栈；浮点参数仍需在栈上（我用 `clang++ --target=i686-pc-windows-msvc` 的 `fastcall_probe` 实测速记：调用后 `retl $8`，见 `.tmp/.../fastcall_probe.s`）；与 §1.1.7 的 `sub_4DCD50` 的 `retn` 0 相反。

**结论（host 侧可变；不裁决）**：
- 同一 guest 签名（如返回一个 12 B 结构体、返回 double、64 位返回、varargs）在两端的 host 函数类型/调用指令不同；**函数表/签名推断/fallback 必须在两端都成立**：建议把“guest ABI 描述”作为表项跨平台共享，把 `host_lowering`/`host_function_type` 作为每目标层；若存 type-erased `void*`，必须用 `abi_tag` 选择正确的 host 函数类型（不能把 Windows 的按值/寄存器规则硬套到 arm64，反之亦然）。
- 生成的低层 C++ 若保持 C++ 函数类型（如 `uint64_t f(...)`、`double f(...)`），同一份源在两端由 host 编译器自动处理多数 host ABI 差异；但 guest `sret`（32 位 guest 缓冲区）不能无缝等于 host 的按值聚合返回（见 §1.1.8）；varargs 也不能无缝等于 host `...`（见 §1.3）。需要专门的低层 lowering/包装或 canonical fallback。
- §1.2 的“函数是 host ABI 函数”在**参数/返回的类型化**上两端都能成立。若签名合同没有记录 usercall 寄存器实参、EDX:EAX/ST0 返回、清栈责任、sret、varargs 等 **ABI 属性**，会丢信息或 lower 到错的 host 函数类型；但这些是 §1.2 本来就要求分析的“参数位置/返回方式/栈清理”（§1.7-A），不是“不能依赖隐式寄存器状态”的反例。真正超出 ABI 参数/返回值的是 **EFLAGS.ZF 跨函数通道**（§1.7-B；现有证据仅此一类，另有 caller-local/clobber 与签名可信度问题属 §1.7-C）。

### 1.7 与方案 §1.2“不再依赖隐式寄存器状态”的关系：A/B/C 分类

> 分类口径（2026-12-17 用户/lead 澄清）：**A = 签名/ABI 属性**（方案 §1.2 本来就要求按调用点分析出参数位置/返回方式/栈清理并 lower；不是“不能依赖隐式状态”的反例）；**B = 真正的非 ABI 隐式通道**（签名里没有的返回/输出）；**C = 需要写清但不等于隐式状态的推断/合同完整性问题**。

#### A（不是冲突，是签名/ABI 属性；应进函数签名字段/推断）

- **寄存器返回类**：EDX:EAX（`sub_407540/4BF8D0/4D7100`）、ST0（`sub_4CF190`/29 个 `double`/`float`/`long double` 函数）、其它寄存器。这些都是 guest x86/MSVC ABI 的返回方式，属于 §1.2 要分析的“返回方式”；合同需要 `return_class`/`return_registers`。**ST0 返回是 x86 浮点返回 ABI 的一部分；`sub_4CF190` 的 `.c`/`.lst` `void` 是反编译/签名推断错误（归 C），不是隐式状态**。如果合同不写返回类，会丢信息/错选 host 函数类型。
- **寄存器实参**：thiscall 的 `this` in ECX、fastcall 的 ECX/EDX、`__usercall`/`__userpurge` 的 EBX/ESI/EDI/EBP/EAX/AX/DX。例：`sub_4E2100` arg in EAX、`sub_4E4E40` arg ax/dx/ecx、`sub_401100` this in ECX、`sub_40ED40` fastcall ECX/EDX。它们是调用约定/参数位置；§1.2 已要求按调用点分析参数位置；需要 `arg_locations`/`this_location` 字段并由 liveness 验证（`sub_407540` 的 `@<ebx>/@<edi>` 是假注解 → C）。
- **`ret n` / 调用方清栈**：cdecl 调用方清、stdcall/thiscall/fastcall 通常被调方清；`sub_4DCD50` 的 `.c` fastcall 标签与“调用方清 8 B”相反，`sub_4B87B0` 大额被调方清，`sub_407CD0` 调用方清 8 B。清栈属于签名的 `cleanup`/`guest_stack_arg_bytes` 字段，是 §1.2 明确要求分析的“栈清理”，不是隐式寄存器状态。
- **sret**：隐藏返回指针是 guest ABI 的一等参数/返回方式（旧 AOT §3.4 也把它建模成显式指针参数）；需要 `sret` 字段。`sub_4B87B0` 的按值聚合参数与 `.c` 拆标量说明聚合可能被隐藏，属于 A 类的签名推断难点 + C 类“`.c` 不可信”。宿主侧 sret 阈值（win x64 RCX vs arm64 x8/x0-x1）是 host lowering 的 per-target 事项，见 §1.6。
- **varargs / `va_list`**：guest varargs 是 cdecl 栈参数区与 32 位 `va_list` 指针；它是调用约定/参数区形态（§1.2 的“参数位置/栈清理”），需要 `varargs`/`first_vararg_offset`/`va_list_representation` 字段。host `...`/host `va_list` 与 guest 表示不同属于 host lowering 问题（§1.3/§1.6），不是“隐式寄存器状态”。
- **ST0 进/出的 CRT helper 调用约定**：`__ftol2_sse`、`__CIsqrt` 等的 ST0 入/出是 helper 的返回/参数约定（A 类）；应列进调用约定/返回类，或按内建/整体替换处理。**其中跨调用传 EFLAGS.ZF 的部分是 B 类**（见下）；不要因为 ZF 反例把整个 ST0 helper 族归成隐式状态。

#### B（真正的非 ABI 隐式通道；签名中没有的返回/输出）

- **EFLAGS.ZF 跨函数**（已核，§1.1.9）：`__CIsqrt` 链 `0x4E7F70` 调 `0x4F2808`（`cmp eax,7FF00000h; jz ...; ret`，不跳时 `ret` 带着 ZF）→ 再调 `0x4E7F8D`（`je 0x4E7FE9` 消费 ZF）。签名里没有“flags 返回类”；若逐函数翻译而不内建/整体替换 CRT 数学 helper 或显式建模 ZF 通道，就确实超出 §1.2 的 ABI 参数/返回值。保留 `__CIsqrt` 证据与所有计数；`0x4E7F70` 的 ST0 参数/返回本身是 A 类。
- **“被调方写了未声明寄存器、调用方再读”的隐藏输出**：本次候选检查中**没有确认到**这一类实例。现有 EDX 候选（`edx_scan2.mjs` 15 个）不是这类：
  - `sub_4E2100`/`sub_4CF2D0`/`sub_47CC10` 的 callee 不写 EDX → 调用者读到的 EDX 是 caller-local 跨调用存活，不是 callee 的隐藏输出；
  - `sub_42AEA0` 的调用点 `0x42CD5B` 后 `cmp eax,edi; sbb edx,edx; neg edx` 使用 `cmp` 的 CF（`sbb edx,edx` 的结果与旧 EDX 无关），不是读 callee 的 EDX；
  - `sub_4E03E0`/`sub_4E6B20`/`sub_4D9FA0` 等的 callee 不写 EDX（或其调用点用循环变量/`cdq` 结果）。
  所以 B 类目前只确认 EFLAGS.ZF；若后续发现 callee 明确写一个签名未声明的寄存器且 caller 读取该值，应归 B（而不是 caller-local）。

#### C（需要写清但不等于隐式状态；推断/合同完整性问题）

- **`.c`/IDA 签名不可信**：`sub_4CF190` 的 `void` 是签名推断错误（ST0 double 返回本身是 A 类 ABI）；`sub_407540` 的 `@<ebx>/@<edi>` 是假参数、返回 EDX:EAX；`sub_407CD0` 漏参；`sub_4B87B0` 按值结构体展开；`sub_4D6D90`/`sub_4E3720` 回调签名与定义冲突；`sub_4DCD50` fastcall 标签与清栈责任不一致。这些都是签名推断/校验问题，不是“隐式状态”。
- **`__usercall` 注解真假**：`.c` 的 60+20 个 usercall/userpurge 定义中有 59 个带 `ebx/esi/edi/ebp` 参数注解；`sub_407540` 已证为假（liveness）；需逐函数验证。错误注解会使 A 类参数位置出错，但根因是推断错误，不是“必须依赖隐式状态”。
- **caller-local 跨调用的存活/clobber 规则**：`sub_4E2100` 不写 EDX、调用点 `0x4E22E0` 继续用 EDX（循环变量）；`sub_4CF2D0`/`sub_47CC10` 只写 EAX、调用者仍用 EDX。它们不是“被调方看到调用方寄存器”的隐藏参数/返回，而是**调用点 SSA/liveness 与“本次调用定义了哪些寄存器”**的合同完整性：合同需说明 write-set，或明确规则“只有签名声明的返回/参数位置被定义，其余 caller local 在调用前后保持”；同时要校验 callee 是否真的写这些寄存器，否则会静默保留实际应被破坏的值（C++ 可见语义上通常不在要求内，属于需裁决的边界）。如果翻译器按“所有 volatile 都破坏”或“调用后未定义”处理，会丢这些值。
- **多签名/函数指针转换**：`sub_4D6D90`、`sub_4E3720`、`wsprintfA` 的 cast、`sub_407CD0` 多个调用点参数数不同；需要在合同中表达多签名或取最大参数集，不能只信 `.c` 定义。
- **EH catch 的 `retn`**（14 个 mixed 函数，`0x40A858 mov eax,offset loc_40A859; retn`）：不是隐式寄存器通道，但它是非 ABI 的返回地址/续延约定，不应进入调用约定推断；新方案 EH 由宿主 unwinder 接管后需专门 lowering（单列，避免污染调用约定统计）。

**小结**：A 类应列进“函数签名字段/推断”，不是 §1.2 的反例；B 类目前只有已确认的 EFLAGS.ZF（以及若未来发现未声明寄存器隐藏输出）；C 类是 `.c`/注解可信度、caller-local liveness/clobber、多签名等合同完整性问题。`sub_4CF190` 属于“`.c` 把 double 返回标成 void”的签名推断错误（A 类 ST0 返回 + C 类签名不可信），不是隐式状态。

## 2. 仍未核 / 需要别的设备或运行期验证的

- **sret 全量清点**：本轮未找到可确认实例；需要按调用点/类型/结构体返回做专门扫描。已知按值结构体参数（`sub_4B87B0` 等）但未找到 sret。
- **`.c` 寄存器注解的真实性**：82 个带注解定义（60 usercall + 20 userpurge + 2 混合）；只抽核 `sub_407540`（假 ebx/edi）与 `sub_4E2100`（真 ST0/EAX）；其余（含 `ebx/esi/edi/ebp` 59 个）需要逐函数寄存器 liveness。
- **`call reg` 来源细分**：审计的 2631/182/167/36/12 未本次独立复核；只确认总 3028。vtable 表/条目（323 / 2411 我的解析 vs 审计 2427）的尾部判定口径差异未收口。
- **函数指针表可达性**：`0x526BD0` 表的引用/实际调用路径在 `.lst` 未见代码引用；`sub_476710`（表项）到底被谁调用是 [待核]。
- **vtable/COM 的签名来源**：guest 自定义 vtable 没有类型信息；COM host 接口需要 Windows SDK 头文件。`.c` 的 0 个 `__return_ptr` 不代表没有 sret；没看到 C++ 类型信息。
- **varargs 实际全部调用点**：683 是展开 `.lst` 的直接 call 下界；collapsed 内/间接/寄存器调用未算；`wsprintfA` 的 host lowering 在新方案中的形式未做原型。
- **flags/ST0 helper**：只复核了 `__CIsqrt` 链；`__CI*`/`__ftol2*` 共 485 个调用点、其它 st0 链的 flags 依赖未全量枚举。
- **Windows x64 实际 MSVC 工具链**：本次 host ABI 探针用 Apple clang 17 交叉编译（`x86_64-pc-windows-msvc`）；没在 Windows 上用真 MSVC/clang-cl 编译/运行，也没做 Win32 运行时。
- **macOS arm64 实际运行期**：只做了汇编探针，没做翻译器原型；Apple ABI 的 `va_list`/变参行为以文档+探针为准；通用 AAPCS64（非 Apple）差异未验证。
- **函数表/调用约定与真实执行**：所有这些静态签名结论没有通过真实游戏路径/运行期调用验证；`sub_4D6D90` 等的实际调用者参数只在数据流上推断。
- **`retn` 正常退出统计**：展开+collapsed 的 ret 计数包含 EH handler；没有按“正常函数 return”过滤；14 个 mixed 只是可机械识别的部分。

## 3. 复跑命令与读数清单（2026-12-17）

所有脚本均在 `.tmp/redesign-verify/abi-signature/`；一次性、不入库。公共环境：macOS arm64，Apple clang 17.0.0。日期：2026-12-17（Asia/Shanghai）。

### 3.1 语料计数/扫描

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
node .tmp/redesign-verify/abi-signature/counts_c.mjs          # .c 定义约定/返回类型/注解/68 个 ... 行分类
node .tmp/redesign-verify/abi-signature/scan_sig.mjs          # retn/retn imm、按 proc 返回形态、ST0 调用点、double 定义
node .tmp/redesign-verify/abi-signature/cc_mismatch.mjs       # retn imm vs .c 参数栈字节（2 个 mismatch）
node .tmp/redesign-verify/abi-signature/call_classify.mjs     # call 目标分类（11752/398/1457/3828/3028/15/13）
node .tmp/redesign-verify/abi-signature/addr_taken.mjs        # 取址/直接调用统计（1638/1546 粗口径）
node .tmp/redesign-verify/abi-signature/fnptr_casts.mjs       # .c 函数指针 cast 25 次/16 目标（排除调用返回值的 cast）
node .tmp/redesign-verify/abi-signature/edx_scan2.mjs         # EDX 后用的候选（15；含假阳性）
node .tmp/redesign-verify/abi-signature/vtable_scan.mjs       # 323 表/2411 条目（尾部口径与审计 2427 略异）
node .tmp/redesign-verify/abi-signature/sret_scan.mjs         # cdecl 参数+4 候选（309；解释见 §1.1.8）
node .tmp/redesign-verify/abi-signature/fnptr_casts.mjs       # （同）cast 统计
```

读数摘要：

- `counts_c.mjs`：定义 3802；约定 thiscall 2842 / stdcall 421 / cdecl 321 / usercall 60 / userpurge 20 / fastcall 9 / none 129；`...` 总 68 行。
- `scan_sig.mjs`：展开 retn 5588（zero 2617/imm 2971）；ST0 消费调用点 220（mismatch 1：`sub_4CF190`）；double 定义 29。
- `cc_mismatch.mjs`：3118 匹配、2 mismatch、217 无唯一 ret imm（含 14 mixed EH）；mismatch=`sub_4B87B0`（+16 B，按值结构体）与 `sub_4DCD50`（fastcall 标签但 `retn` 0）。
- `call_classify.mjs`：合计 20491；import 1457；`call reg` 3028。
- `addr_taken.mjs`：函数目标 1638；其中展开 `.lst` 无直接 call/jmp 1546（上界）。

### 3.2 collapsed 重解码

```bash
cd /Users/nekosu/Documents/Projects/amayui-re/.tmp/redesign-verify/abi-signature
node extract_collapsed.mjs                     # 1683 FUNCTION + 122 CHUNK；未解析 0
clang -O2 -I/opt/homebrew/include decode_collapsed.c -L/opt/homebrew/lib -lcapstone \
  -Wl,-rpath,/opt/homebrew/lib -o decode_collapsed
./decode_collapsed /Users/nekosu/Documents/Projects/amayui-re/corpus/assets/age/AGE.EXE__dumped.sectfix.EXE collapsed_ranges.tsv
# 读数：ranges=1805（FUNCTION=1683 CHUNK=122）bytes=175141
#       collapsed instructions=60859 ret=1547 ret_with_imm=447 ret_zero=1100
```

### 3.3 具体 EA 读法（节选）

```bash
F=/Users/nekosu/Documents/Projects/amayui-re/corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
node tools/disasm.mjs --at --ea 0x4CF190 --lines 30
node tools/disasm.mjs --at --ea 0x4CDC56 --lines 6          # 4CF190 唯一调用点后 fstp
node tools/disasm.mjs --at --ea 0x407540 --lines 20         # 开头 ecx=this/push edi/xor edi,edi
# 尾段：0x4078C2 mov eax,[esi+0A5090h] / 0x4078C8 mov edx,[esi+0A5094h]
node tools/disasm.mjs --at --ea 0x476710 --lines 6          # mov ecx,dword_55E1BC; jmp sub_407540
node tools/disasm.mjs --at --ea 0x4B8C16 --lines 20         # sub esp,108h; rep movsd; call sub_4B87B0
node tools/disasm.mjs --at --ea 0x4B886E --lines 6          # retn 108h
node tools/disasm.mjs --at --ea 0x4D7674 --lines 5          # 4D7100 返回 EAX/EDX 分存
node tools/disasm.mjs --at --ea 0x4BC509 --lines 4          # 4BF8D0 返回 EDX 存入高 32 位
node tools/disasm.mjs --at --ea 0x4DCD50 --lines 20         # fld [edx]/fld [ecx]；后面 retn 0
node tools/disasm.mjs --at --ea 0x4DD9B6 --lines 5          # call 后 add esp,8
node tools/disasm.mjs --at --ea 0x40A858 --lines 10         # EH catch 续延 retn
```

### 3.4 varargs 具体读法

```bash
node tools/disasm.mjs --at --ea 0x4BFD50 --lines 40         # ArgList=byte ptr 0Ch；lea eax,[ebp+ArgList] 传 _vsprintf_s
cd .tmp/redesign-verify/abi-signature
./show /Users/nekosu/Documents/Projects/amayui-re/corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x4E8A19 30
# _sprintf_s：lea eax,[ebp+0x14]; push eax; ... call 0x4ED26B
./show /Users/nekosu/Documents/Projects/amayui-re/corpus/assets/age/AGE.EXE__dumped.sectfix.EXE 0x4ED2E2 29
```

### 3.5 host ABI 探针

```bash
cd .tmp/redesign-verify/abi-signature
clang++ --target=x86_64-pc-windows-msvc -O1 -S -o host_abi_probe.x86_64-pc-windows-msvc.s host_abi_probe.cpp
clang++ --target=arm64-apple-macos -O1 -S -o host_abi_probe.arm64-apple-macos.s host_abi_probe.cpp
clang++ --target=x86_64-pc-windows-msvc -O1 -S -o host_va_probe.x86_64-pc-windows-msvc.s host_va_probe.cpp
clang++ --target=arm64-apple-macos -O1 -S -o host_va_probe.arm64-apple-macos.s host_va_probe.cpp
clang++ --target=i686-pc-windows-msvc -O1 -S -o fastcall_probe.s fastcall_probe.cpp
clang++ --target=i686-pc-windows-msvc -O1 -S -o sret_probe.s sret_probe.cpp
```

读数节选：

- Win x64 `retS12/S16/S32` 均以 `%rcx` 为隐藏指针；`takeS12` 用 `%rcx` 读；`ret64` 用 `%rax`；`retd` 用 `%xmm0`。
- arm64 `retS12/S16` 用 `x0/x1`；`retS32` 用 `x8`；`takeS12` 用 `x0/x1`；`ret64` 用 `x0`；`retd` 用 `d0`。
- Win x64 varargs caller `movq %xmm1,%rdx`；callee 把 RDX/R8/R9 存到栈；arm64 varargs caller `str d0,[sp]`, `str x1,[sp,#8]`；callee 从栈读。
- i686 fastcall float probe：`?f@@YIXPAM0MM@Z` 以 `retl $8` 返回（callee 清栈）。

### 3.6 公开规范（读取日期 2026-12-17）

- Microsoft x64 calling convention（Varargs、Return values、parameter passing）: <https://learn.microsoft.com/en-us/cpp/build/x64-calling-convention?view=msvc-170>
- Microsoft `__fastcall`（x86）：<https://learn.microsoft.com/en-us/cpp/cpp/fastcall?view=msvc-170>（被调方弹栈）
- Apple “Writing ARM64 code for Apple platforms”（variadic/va_list 偏差）: <https://developer.apple.com/documentation/xcode/writing-arm64-code-for-apple-platforms>
- ARM AAPCS64（x8 间接结果、va_list 结构）: <https://github.com/ARM-software/abi-aa/blob/main/aapcs64/aapcs64.rst>
- cppreference `va_list`（MSVC `char*`）: <https://en.cppreference.com/w/cpp/utility/variadic/va_list>
- MSVC `vadefs.h` `typedef char* va_list` 的引用（Clang 线程引文，作为旁证；未在 macOS 本地验证 Windows 头）: <https://lists.llvm.org/pipermail/cfe-commits/Week-of-Mon-20240722/602347.html>

## 4. 边界与未做

- 只读：未修改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`；`git status --porcelain` 结束为空（仅 `.tmp` 生成物，repo 忽略）。
- 未构建产品、未跑 `pnpm test` / `ctest` / 全量测试、未 commit、未起子代理。
- 未读/未复核：AGERC 语义、EH 全量元数据、线程/TLS、指令覆盖、x87 精度、旧 AOT 全部文档；本轮只做 ABI 签名 slice。
- 一次性脚本/探针均在 `.tmp/redesign-verify/abi-signature/`（`counts_c.mjs`、`scan_sig.mjs`、`cc_mismatch.mjs`、`call_classify.mjs`、`addr_taken.mjs`、`fnptr_casts.mjs`、`edx_scan2.mjs`、`sret_scan.mjs`、`vtable_scan.mjs`、`extract_collapsed.mjs`、`decode_collapsed.c`、`show.c`、`host_abi_probe.cpp`、`host_va_probe.cpp`、`fastcall_probe.cpp`、`sret_probe.cpp` 及汇编输出）；未入库。
- 没有把静态可达当运行期可达；没有把“未发现调用”说成“不存在”（尤其 1546 个无直接调用点的上界、collapsed 区内调用、间接调用/vtable 均未覆盖）。
- 本报告只给事实/选项/代价，不替用户裁决；签名合同/fallback 的最终取舍由方案/用户决定。
