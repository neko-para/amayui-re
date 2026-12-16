# system-lib 原型报告 —— 系统库 / CRT / ABI / 最小 runtime

> 注：本报告中的原型源码/测试/脚本/生成物是 2026-12-17 的临时验证资料，未入库；命令/路径仅记录当时过程。

- 日期：2026-12-17（Asia/Shanghai），win32
- 目录：`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/system-lib/`（只写本目录；未改 corpus/docs/data/apps/tools；未 commit；未开子代理；未构建产品 / 未跑全量测试）
- 目标：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F086…B134`，PE32 x86）
- 性质：**手工 lowering + 脚本取证**的可编译可运行原型（不是自动翻译器）

## 结论一句话

系统库/CRT 这一面**可以**按方案的"host ABI 函数 + 4G arena handle"形态跑通：4G 对齐 arena 实分配成功、`base+handle` 低 32 位 = handle、未提交访问落到 OS AV；`_memset`、`operator new`、`_malloc`、`_free`、`__callnewh`、`_set_new_handler` 都按真实指令 lower 成 host 函数并通过 fake `HeapAlloc` shim 拿到 arena handle；`__ftol2_sse`/`__CIsqrt` 只能作为**内建/宿主 helper**（st0 入参/返回不在 host ABI 里），并且发现 `__CIsqrt` 的 helper 链还**跨函数传递 EFLAGS.ZF**——这是 §1.2"跨函数只走 host 参数/返回"的一个受限反例，但被"CRT 数学 helper 按内建替换"完全绕开，**没有本区导致策略推翻的反证**。

---

## 1. 选取函数（EA、形态、代表性）

| 优先级 | EA | 名字（依据 .lst 符号/折叠行） | 大小 | 覆盖的形态 |
|---|---|---|---|---|
| 1 | `0x4E82C0` | `__ftol2_sse`（`[0000001C BYTES: COLLAPSED FUNCTION]`，.lst 381874） | 28 B | st0 入参；读全局 `0x55F2E8`；`fstp qword [esp]` → `cvttsd2si eax,[esp]`；失败分支到 `__ftol2` |
| 2 | `0x4E7F70` | `__CIsqrt`（COLLAPSED 20 B，.lst 381863） | 20 B | st0 入/出；`fst qword [esp]`；链式 call `0x4F2808`（`__checkTOS_withFB`）→ `0x4E7F8D`（`start_0`，含 `fsqrt`） |
| 3 | `0x4E7400` | `_memset`（COLLAPSED 122 B，.lst 381846） | 122 B | 标量 `rep stosd`/字节 loop；`jmp 0x4F1055`（`COLLAPSED CHUNK OF FUNCTION _memset`，.lst 383623）里是 SSE2 `movdqa`；chunk 内又分 `0x4F10B5`（16B loop，.lst 383625） |
| 4 | `0x4E7D0D` | `operator new(uint)`（COLLAPSED 127 B，.lst 381857） | 127 B | `_malloc` → `__callnewh` 重试循环；失败构造 `std::bad_alloc`（vftable `0x51DD7C`）并 `__CxxThrowException(obj, ThrowInfo 0x544044)` |
| 4 | `0x4EA519` | `_malloc`（COLLAPSED 148 B，.lst 382202） | 148 B | size 上限判断；`hHeap`（`0x55E920`）懒初始化；`HeapAlloc`（IAT `0x51D254`）；`_newmode`（`0x55EF54`）；errno=12 |
| 4(opt) | `0x4EA462` | `_free`（COLLAPSED 58 B，.lst 382199） | 58 B | `HeapFree`（IAT `0x51D258`）；失败走 `_errno`/`GetLastError`（本原型 stub） |
| 辅助 | `0x4E8C58` | `__callnewh`（COLLAPSED 40 B，.lst 382113） | 40 B | `DecodePointer([0x55E3DC])` → 非空时经函数地址表间接调用新处理器 |
| 辅助 | `0x4E8C21` | `_set_new_handler`（COLLAPSED 55 B，.lst 382112） | 55 B | `lock`/`EncodePointer`/`DecodePointer`/`unlock` 序列 |
| 辅助 | `0x4F110F` | `sub_4F110F` | 15 B | `IsProcessorFeaturePresent(10)`（SSE2）→ `[0x55F2E8]`（`__sse2_available`） |

为什么有代表性：这组函数同时覆盖（a）st0 跨函数 ABI、（b）`rep`/SSE2 + 函数 chunk、（c）`operator new`/`malloc` 到 Win32 Heap API 的分布、失败与 new-handler 边界、（d）折叠函数必须从 PE 字节重解码（`.lst` 无指令行）。

## 2. 生成方式与输入（手写 lowering；不是自动翻译）

1. **取证脚本**：`tools/extract_disasm.py`（自写，只读 PE）——解析 PE 节表、按 EA 取 PE 原始字节、capstone 32 位线性反汇编并解析 `call/jmp` 目标；`extract_disasm.ps1` 对 15 个 EA 重生成 `disasm/*.txt`。
2. **低层 C++**：`src/*.cpp` 是**按上述反汇编逐条手写**的 host ABI 函数（每条 guest 指令在 C++ 注释里标注 EA）；没有使用 `.c`（Hex-Rays 视图）作为语义依据。
3. 数据源：`.lst` 用于符号名/折叠大小/chunk 归属与函数起止（锚 EA）；指令与字节取 PE 原始字节 + capstone（折叠区间也按字节取）。

复跑取证：

```powershell
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\extract_disasm.ps1
```

读数：15 个 disasm 文件写出；例如 `disasm/ftol2_sse.txt` 的原始字节：
`833de8f2550000742d558bec83ec0883e4f8dd1c24f20f2c0424c9c3` →
`cmp dword ptr [0x55f2e8],0; je 0x4e82f6; …; fstp qword ptr [esp]; cvttsd2si eax, qword ptr [esp]; leave; ret`。

## 3. 各函数的 lowering 对照（关键锚）

### 3.1 `__ftol2_sse` @ `0x4E82C0`（st0 → host builtin）

真实指令（`disasm/ftol2_sse.txt`）：

```
004E82C0 cmp dword ptr [0x55f2e8], 0      ; __sse2_available
004E82C7 je  0x4E82F6                      ; -> __ftol2
004E82C9 push ebp; mov ebp,esp; sub esp,8; and esp,-8
004E82D2 fstp qword ptr [esp]              ; pop st0 -> double on guest stack
004E82D5 cvttsd2si eax, qword ptr [esp]    ; 32-bit result in eax
004E82DA leave; ret
```

host lowering（`lifted_crt.cpp`）：`std::int32_t lifted_ftol2_sse(double x)`；`fstp qword [esp]` 的语义在"统一 double"模型下等于参数已经是 double；`cvttsd2si` 用 `_mm_cvttsd_si32(_mm_set_sd(x))` 保留 **32 位**语义（越界/NaN → `0x80000000`）；`[0x55F2E8]==0` 分支调 `lifted_ftol2`（stub 模型）。测试覆盖 30 个值（截断、负数、越界、±inf、NaN、2^31 边界）对照独立 reference（`trunc`+范围）。call-site 形态来自真实 0x4035E9：`call __ftol2_sse; mov [edi],eax` —— 调用方只消费 eax。

偏差（已登记）：
- x87 80 位 → double（方案 §1.7）；`fstp qword` 的 80→64 舍入在统一 double 下不存在。
- fallback `__ftol2`（`0x4E82F6`，117 B，x87）真实返回 **edx:eax 64 位**；本原型只按 32 位截断模型（调用 `__ftol2_sse` 的代码只用 eax）。越出 int32 的输入属于 C++ UB，两个 guest 路径本身不一致；不在原型主张内。
- `[0x55F2E8]` 的真实初值来自 `0x4F110F`（`IsProcessorFeaturePresent(10)`），原型的 `lifted_init_sse2_flag()` 用真实 Win32 API 复现（读数 `[0x55F2E8]=1`）。

### 3.2 `__CIsqrt` @ `0x4E7F70`（st0 in/out → host builtin）+ **EFLAGS.ZF 跨调用**

真实指令（`disasm/CIsqrt.txt`）：

```
004E7F70 sub esp, 0Ch
004E7F73 fst qword ptr [esp]      ; store st0 (keeps st0)
004E7F76 call 0x4F2808            ; __checkTOS_withFB
004E7F7B call 0x4E7F8D            ; start_0 (contains fsqrt at 0x4E7FAC)
004E7F80 add esp, 0Ch
004E7F83 ret                       ; result stays in st0
```

`__checkTOS_withFB`（`0x4F2808`，`disasm/CIsqrt_checkTOS.txt`）：
`mov eax,[esp+8]; and eax,0x7ff00000; cmp eax,0x7ff00000; je …; ret` —— **之后返回时 ZF = (指数域全 1)**。
`start_0`（`0x4E7F8D`，`disasm/CIsqrt_start_0.txt`）开头：
`push edx; wait; fnstcw [esp]; mov eax,[esp+0Ch]; je 0x4E7FE9` —— 这几条都不改 ZF，`je` 消费的是**上一个 call（`__checkTOS_withFB`）留下的 ZF**。另外 `start_0` 还读全局 `0x55E3D8`（数学错误状态）、调用 `0x4F2795/0x4F27ac/0x4F2737` 等。

结论：**这条 st0 helper 链不只用 st0 传值，还跨函数传 EFLAGS.ZF**。所以：
- 如果按"每个 guest 函数一个 host 函数、跨函数只走参数/返回"去翻译 `__CIsqrt`/`__checkTOS_withFB`/`start_0` 这条链，会丢 ZF（`je` 行为变错）；
- 方案允许把 CRT 数学 helper 当内建/替换 → 原型按 `double lifted_CIsqrt(double) = SSE2 sqrtsd` 实现，完全绕开该链。
- 测试：14 个硬编码位模式（含 2/3/5、1e±300、subnormal、DBL_MAX/MIN）逐位相等；负值 → NaN、±inf、±0、NaN；2000 个 sweep 值与 `sqrt()` 逐位相等。偏差：guest 对负值返回 `0x5304d0` 处的特定 NaN 常量、更新数学错误全局/调用 error support；原型不模拟（只保证 `isnan` 等 C++ 可见语义）。

### 3.3 `_memset` @ `0x4E7400`（标量 + SSE2 chunk；chunk 归属）

真实指令（`disasm/memset.txt` 关键行）：

```
004E7400 mov edx,[esp+0Ch] (n); mov ecx,[esp+4] (dst); test edx,edx; je return dst
004E740C xor eax,eax; mov al,[esp+8] (val)
004E7412 test al,al; jne scalar
004E7416 cmp edx,0x80; jb scalar
004E741E cmp dword ptr [0x55f2e8],0; je scalar
004E7427 jmp 0x4F1055           ; SSE2 chunk
004E742C scalar: head align to 4, spread al to dword, rep stosd (0x4E745F), tail bytes
004E746F mov eax,[esp+8] (dst); pop edi; ret
```

chunk（`.lst` 383623/383625 明确标 `COLLAPSED CHUNK OF FUNCTION _memset`）：
- entry `0x4F1055`：`pxor xmm0,xmm0; push ecx; push ebx; mov eax,ecx; and eax,0xF; …`，对齐头部后 8×`movdqa`/128B 循环，最后 `0x4F10B5` 的 16B `movdqa [ecx],xmm0` 循环，尾部 `dword/byte` loop；`pop ebx; pop eax` 返回 `eax = 原 ecx = dst`。
- 任务里写的"SSE2 chunk 0x4F10B5"实际**入口是 0x4F1055**（`jmp` 目标），`0x4F10B5` 是 chunk 内 16B 循环标签；两者都不是函数入口。

host lowering：一个 host 函数 `g32 lifted_memset(g32 dst, uint8_t val, uint32_t n)`；标量路径用 dword/byte store helper 复现 head-align/`rep stosd`/tail；SSE2 路径用 `_mm_store_si128`（并检查 16B 对齐，否则抛错），完全按 guest 的控制流与寄存器值（ecx/edx）实现。**chunk 不登记进函数地址表**（见 §4、§6 的 miss 断言）。

测试：208 个组合（26 个 size（0..1000）× 2 个 value {0,0xAB} × 4 个目标错位 {0,1,5,15}），与 host 参考 `memset` 字节对比、前后 sentinel 0xCC 保护、返回值 == dst、SSE2/标量路径计数符合 `val==0 && n>=0x80 && flag`；另测 flag=0 时强制走标量路径、n<0x80 与 val!=0 不走 SSE2。

### 3.4 `operator new` @ `0x4E7D0D` + `_malloc` @ `0x4EA519` + `_free` @ `0x4EA462`

`operator new` 真实控制流（`disasm/opnew.txt`）：
`0x4E7D15 jmp 0x4E7D24; 0x4E7D24 call _malloc(input); test eax; je 0x4E7D17; ret; 0x4E7D17 call __callnewh(size); test eax; jne 0x4E7D24; 0x4E7D33 … 构造 bad_alloc … call __CxxThrowException(obj,&0x544044)`。
失败对象：guest 在 `[ebp-0x10]` 建 `std::bad_alloc`（`mov [local], offset ??_7bad_alloc@std@@6B@` = `0x51DD7C`；`ThrowInfo` = `0x544044`，均在 `.lst` 核对），地址被传入 `__CxxThrowException` → **取址局部/EH 可见对象物化到 arena 的现成样本**。

host lowering：`g32 lifted_operator_new(uint32_t)`：循环 `lifted_malloc` → `lifted_callnewh`；失败时从 `g_eh_objects` bump 区物化 16B 对象、写 vftable handle `0x51DD7C`，`throw GuestCxxThrow{0x544044, obj, "bad_alloc@std"}`（host C++ 异常；`__CxxThrowException` 是 stub 桥）。

`_malloc` 真实控制流（`disasm/malloc.txt`）：
- `size > 0xFFFFFFE0` → `call __callnewh(size)` → `*__errno()=12` → 0；
- `hHeap==0` → `__heap_init`（`0x4FA2D4`，stub：`HeapCreate(0,0x1000,0)` 后写 `[0x55E920]`）；
- `HeapAlloc(hHeap,0,size?size:1)`（`call dword ptr [0x51D254]`）→ 非空返回；
- 失败：`if ([0x55EF54] /*_newmode*/ != 0) { if (__callnewh(size)) retry; }`；否则 `*errno=12` 返回 0。
  （`0x55EF54` 在 `.lst` 里未命名；本原型按 `0x4EA56D` 处的 `cmp dword ptr [0x55EF54], eax`（此时 eax=0）分支语义把它当 `_newmode`；测试覆盖 0/1 两条路径。）

`_free`：空指针直接返回；`HeapFree(hHeap,0,ptr)`（`0x51D258`）；失败路径的 `__get_errno_from_oserr` **stub**（写 errno=22 并记录）。

host shim：`HeapShim` 的堆对象/负载都在 arena：descriptor handle `0x30000000`，payload 从 `0x20000000` 起 **8 字节对齐**（32 位 Windows 堆对齐，`_malloc` 本身不做对齐计算）；`HeapAlloc` 支持 `HEAP_ZERO_MEMORY`、first-fit 复用、失败注入；`HeapFree` 标记空闲并支持复用。

### 3.5 `__callnewh` @ `0x4E8C58` / `_set_new_handler` @ `0x4E8C21`

- `__callnewh`：`push [0x55E3DC]; call [0x51D260](DecodePointer); test eax; je 0; push size; call eax; … return eax?1:0`。host 版本：`shim_DecodePointer`（恒等）→ `g_fn_table.call_i32_u32(handler, size)`（**函数地址表 + ABI 标签**）。
- `_set_new_handler`：`push 4; call _lock(4); DecodePointer(old); EncodePointer(new); [0x55E3DC]=new; unlock; return old`；host 版本 lock/unlock stub、Encode/Decode 恒等（句柄往返）。
- 测试里新处理器用**合成 EA `0x7FFE0000`** 注册进函数表（host 函数），验证：`_set_new_handler` 存/取、`__callnewh` 查表调用、`_newmode=0/1` 两条 malloc 失败路径、`operator new` 重试与抛 `bad_alloc`（handler 返回 0 / 无 handler）。

## 4. 最小 runtime

| 元素 | 实现 | 验证/读数 |
|---|---|---|
| 4G arena | `VirtualAlloc((void*)0x100000000, 4GB, MEM_RESERVE, PAGE_NOACCESS)` 成功；失败回退 0x200000000/0x300000000/0x400000000（未走到）。`commit(h,size)` 用 `VirtualAlloc(base+page, size, MEM_COMMIT, PAGE_READWRITE)` 按需提交 | base `0x0000000100000000`，`base mod 4GB = 0`；`base+handle` 低 32 位 = handle（含 0xFFFFFFFF）；`handle 0 → base`（guest NULL 不是 host nullptr） |
| 边界 | 未提交页在 reservation 内为 `MEM_RESERVE`；子进程读 `base+0x70000000` → 进程退出码 `0xC0000005`（STATUS_ACCESS_VIOLATION）。`VirtualQuery` 对保留页报 `Protect=0`（不是 PAGE_NOACCESS）；提交后可用 | 子进程 probe 读数 `0xC0000005`；提交后 store/load 成功 |
| guest 全局 | 原 EA 的页在 arena 提交（`0x55E000..0x560000`）；`[0x55F2E8]`、`[0x55E920]`、`[0x55E3DC]`、`[0x55EF54]` 等直接按 guest EA 读写（低 32 位 = EA） | `0x55F2E8` 读写往返；页面 committed |
| 宿主栈/物化 | 宿主栈保持 OS 栈；`BumpAllocator` 区分 scoped 物化区（`0x10000000`）与 EH 对象区（`0x18000000`）；`&local` 由显式 slot 产生 handle | `&host_local` 在 arena 外；物化物 `p == base+h` 且 `p&7==0`；throw 对象在 `0x18000000`，vftable 可读 |
| 函数地址表 | `{g32 ea; void* fn; AbiTag abi; const char* name}`；表含翻译函数 EA 与运行时合成 EA；`require()` 在 miss 或 ABI tag 不匹配时响亮报错（原型抛 `TableError`；实际运行时应带 EA abort） | `_memset` 经表调用返回 dst；合成 EA 经表调用；tag 不匹配被拒；chunk `0x4F1055` miss |
| 内建/覆盖 | `CoverageTable` 区分 `Translated/Builtin/Stub/InternalChunk`；`__ftol2_sse`/`__CIsqrt` 是 Builtin（**不入表**）；chunk 是 InternalChunk | 断言 `find(0x4E82C0)==nullptr`、`find(0x4F1055)==nullptr` 等 |
| 异常 | `GuestCxxThrow{throw_info, object, type_name}`；`__CxxThrowException` stub 抛 host 异常；guest 对象/ThrowInfo 均为 32 位 handle | 捕获 `throw_info=0x544044`、`object=0x18000000`、vftable `0x51DD7C` |
| shim | `HeapCreate/HeapAlloc/HeapFree`、`EncodePointer/DecodePointer`（恒等）、`IsProcessorFeaturePresent`、`GetLastError`；`__heap_init`/`__errno`/lock/unlock 为 stub | 见 §5/§6 |

## 5. 编译与运行（实际命令 + 输出）

```powershell
# 构建 + 运行（脚本内部就是下面的 clang++ 命令）
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\build_run.ps1
```

等价命令：

```powershell
clang++ -std=c++17 -O2 -fno-strict-aliasing -fexceptions -Wall -Wextra `
  -o docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\systemlib_proto.exe `
  docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\src\guest_rt.cpp `
  docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\src\lifted_crt.cpp `
  docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\tests\test_main.cpp
docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\systemlib_proto.exe
```

实际输出（`run-output.txt`，退出码 0）：

```text
system-lib prototype: AGE.EXE CRT/ABI/runtime

== 1. 4GB aligned arena ==
  base = 0000000100000000
  base mod 4GB = 0x0
  VirtualQuery(base): state=8192 protect=0x0 region=0x55e000
  VirtualQuery(base+0xFFFFFFFF): state=8192 protect=0x0 region=0x1000
  &host_local = 0000004BF44FF948 (outside arena: YES)

== 2. function address table / ABI tags / coverage ==
  table: _memset abi=4; synthetic new-handler EA=0x7FFE0000 call -> 0 (calls=1)
  coverage: 0x4E82C0=__ftol2_sse Builtin, 0x4E7F70=__CIsqrt Builtin, 0x4E7400=_memset Translated, 0x4F1055/0x4F10B5 InternalChunk, 0x4E8A6E Stub

== 3. __ftol2_sse (st0 -> int32 builtin) ==
  30 values checked against truncation reference, mismatches=0
  ftol(2.5)=2 ftol(-2.5)=-2 ftol(2147483647.0)=2147483647 ftol(2147483648.0)=0x80000000 ftol(NaN)=0x80000000
  dispatch: sse_count=36 fallback_count=6

== 4. __CIsqrt (st0 in/out -> double sqrt builtin) ==
  14 exact bit patterns checked, mismatches=0
  special values ok; 2000 sweep values bit-equal to sqrt()

== 5. _memset (scalar rep-stosd + SSE2 chunk 0x4F1055/0x4F10B5) ==
  208 cases (sizes x values x misalign), bad=0

== 6. operator new / _malloc / _free / __callnewh / _set_new_handler ==
  _malloc(24) -> 0x20000008 (handle%8=0), hHeap=0x30000000, live=1
  _malloc(0xFFFFFFE1) -> 0, errno=12, callnewh count=1
  _newmode=1 retry: _malloc(64) -> 0x20000038, handler_calls=2
  operator new retry: 0x200000B8, handler_calls=3
  operator new failure: throw_info=0x00544044 object=0x18000000 vftable=0x0051DD7C type=bad_alloc@std
  _free/_malloc reuse: a=0x20000008 b=0x20000030 c=0x20000008 (same as a: yes)

== 7. host stack stays OS stack; explicit arena materialization ==

== 8. uncommitted arena access (child process probe) ==
  child exit code = 0xC0000005 (expect 0xC0000005 STATUS_ACCESS_VIOLATION)

== 9. sse2 flag init ==
  IsProcessorFeaturePresent(10) -> [0x55F2E8]=1, [0x55F2E4]=1

=== 135 checks, 0 failures ===
EXIT=0
```

断言总数 135；关键"能不能区分错误语义"的点：`__ftol2_sse` 的 30 值含 `1.5→1`、`-1.5→-1`、`2.5→2`、`-2.5→-2`（round-to-nearest 会红）、`2147483648.0→0x80000000`（饱和会红）、NaN/±inf；`__CIsqrt` 的 14 个逐位期望值（float 精度 sqrt 会在 2/3/5 上红）；`_memset` 的 sentinel 守卫（越界写会红）与返回值 == dst（返回 val 会红）；分配器对齐/失败注入/errno/new-handler 重试/throw 载荷；表 miss 与 ABI tag 不匹配必须报错（静默当成功会红）。

## 6. 发现（按"需细化 / 可能改策略"分）

### 需细化（不改总体策略；但方案/实现合同要写进去）

1. **st0 helper 必须显式列为"内建/宿主 helper"这一类，而不是普通 guest 函数签名。** 锚：`__ftol2_sse` `0x4E82C0`（st0 入、eax 出、**pop st0**）、`__CIsqrt` `0x4E7F70`（st0 入、st0 出、保留栈深）。调用点形态（`0x4035E9 fld…/call __ftol2_sse/mov [edi],eax`；`0x42D1CB fld/call __CIsqrt/fstp`）要求翻译器在 call site 维护 x87 栈深度；host 签名建议固定为 `int32_t f(double)`、`double f(double)`，由翻译器把 x87 序列折叠成参数/返回。这两个 EA 在 `.lst` 里都**没有 `offset` 取址**（实测 `offset (__ftol2_sse|__CIsqrt|_memset|_free|_malloc)|offset ??2@YAPAXI@Z` 计数 0），所以"直接调用点改写为 host 内建、不建函数表项"是安全的；若别的二进制里被取址，则表项需带 `kSt0ToI32`/`kSt0ToSt0` 标签（原型已留标签枚举）。
2. **"跨函数只走 host 参数/返回"有一个受限反例：CRT 数学 helper 链跨 call 传 EFLAGS.ZF。** 锚：`0x4F2808` 的 `cmp eax,0x7ff00000`/`je` 结束于 `ret`（返回时 ZF 保留），`0x4E7F8D`（`start_0`）开头 `push edx; wait; fnstcw [esp]; mov eax,[esp+0Ch]; je 0x4E7FE9` 消费该 ZF（中间无改标志指令）；`start_0` 还读 `0x55E3D8`。按字面逐函数翻译会错。**处理选项**：把 `__CIsqrt` 整链（`0x4E7F70`/`0x4F2808`/`0x4E7F8D` + `fsqrt`/error support）登记为 CRT 内建或整体替换（原型采用，测试通过）；否则需为这类 helper 增加"隐式 EFLAGS 通道"或做链内联合 lowering——后者与 §1.2 字面冲突，应显式裁决。属"需细化"，且只需在这一小类 CRT 数学 helper 上给例外。
3. **chunk 不是函数入口，也不能被"中段进入即 abort"误杀。** `_memset` 在 `0x4E7427` `jmp 0x4F1055`；`.lst` 两处标 `COLLAPSED CHUNK OF FUNCTION _memset`（`0x4F1055` 0x5D B、`0x4F10B5` 0x5A B）；chunk 末尾 `pop ebx; pop eax; ret` 直接返回调用者（是同一逻辑函数的另一条尾）。任务里写的"chunk 0x4F10B5"其实是 chunk 内 16B 循环标签，**入口是 0x4F1055**。⇒ 函数发现必须维护 chunk→owner（`0x4F1055/0x4F10B5 → 0x4E7400`）并把内部跳转 lower 成同一 host 函数内的控制流；函数表查 `0x4F1055` 必须 miss（原型断言）。（与 R4 A2/A3 一致。）
4. **4G arena 的运行期边界要写进合同。** 实测：reserve 成功、低 32 位恒为 handle；`VirtualQuery` 对 `MEM_RESERVE` 页报 `Protect=0`（不是 PAGE_NOACCESS）——文档/脚本别用 `PAGE_NOACCESS` 判留区；未提交访问 = OS AV（子进程退出码 `0xC0000005`），不是可捕获的 guest fault；`handle 0 → base`（guest NULL 指针与 host nullptr 不是一回事，C++ 判空必须用 `g32==0`）。提交只需对用到的页做 `MEM_COMMIT`，这是可行的。
5. **CRT 初始化顺序/`__sse2_available` 初值。** `0x55F2E8` 由 `0x4F110F` 用 `IsProcessorFeaturePresent(10)` 写入；若新运行时替换/跳过 CRT 启动而不设它，`__ftol2_sse` 会走 x87 回退、`_memset` 会走标量（语义仍正确但性能路径不同；若同时不翻译 `__ftol2` 则 `__ftol2_sse` 的回退路径更不能落空）。程序装载/CRT init（R1 F4/F11）必须把该全局纳入初始化；x64 宿主恒有 SSE2，可直接由 shim 写 1（原型即这样做）。
6. **函数指针经 Encode/DecodePointer 的往返。** `__callnewh` 先 `DecodePointer([0x55E3DC])` 再经函数表调用；`_set_new_handler` 先 Encode 再存。原型用恒等 shim（句柄保持为 32 位 guest 值）即可通过；真实 runtime 的 Encode/Decode 必须对 guest handle 往返一致、不泄露 host 指针，且返回值可被表查到（R4 E1）。
7. **堆对齐/生命周期。** 本二进制没有 `_aligned_*` 证据（R2）；`_malloc` 不做对齐计算，故 `HeapAlloc` shim 的 8 字节对齐（32 位 Windows 堆默认）就是 `operator new` 的对齐上限。若未来发现 16B（SSE）对齐需求，需要在 HeapAlloc shim/`operator new` 上单独处理；原型 fake heap 明确按 8B 对齐并测试了 `%8==0`。

### 可能改策略（本区没有发现）

- 未发现需要推翻"低层 C++ + host ABI + 4G arena handle + 宿主 C++ 异常"的证据。唯一与 §1.2 字面冲突的是上面第 2 条（CRT 数学 helper 链的 ZF）；若坚持"CRT 数学 helper 也必须逐函数翻译"，则要给 §1.2 增加"隐式 flags/st0 通道"或把该链整体替换——前者是方案文字/合同的细化，后者与方案"CRT 代码按目标代码处理"的措辞需要裁决；两者都不改变翻译路线的总体形态。建议父级按第 1、2 条把"CRT helper/内建替换"列成方案里的显式分类。

## 7. 未做 / 限制

- 未做"宿主 RSP 切进 arena"实验（任务可选）；原型默认并验证了"宿主栈留在 OS 栈 + 显式物化"。
- `__ftol2`（`0x4E82F6`，x87，117 B）未逐条翻译：只作 `__ftol2_sse` 回退路径的 32 位截断模型；其 x87 精度/64 位 edx 结果未建模（越 int32 属 C++ UB，已登记）。
- `__CIsqrt` 链（`__checkTOS_withFB`/`start_0`/`fsqrt`/error support）未逐条翻译，按 host `sqrt` 内建；negative NaN 载荷、数学错误全局 `0x55E3D8`、error support 调用未模拟。
- `_free` 的 `__get_errno_from_oserr` 映射、`__errno` 的 per-thread ptd、`__heap_init` 除 `HeapCreate+store` 外的步骤、`_set_new_handler` 的 lock/unlock、`operator new` 的 lazy-init（`0x55E3D4`）与 `std::exception` 拷贝构造均是 stub（`Coverage::kStub` 或注释注明）。
- 只做了这 6+3 个函数；未翻译业务调用方（call-site x87 栈 lowering 用真实调用点形态说明，但未生成调用方的 host 函数）。
- function table/ABI 只覆盖了本次需要的标签；未做 vtable/COM/thunk/动态 `GetProcAddress` 的完整表生成（属其他原型区）。
- 未改 `.lst`/PE；disasm 是线性扫描（collapsed 填充/数据区假阳性风险见 review-r3 §1.2），本报告引用的每条代表指令均已按字节核对。

## 8. 文件清单（本目录）

| 路径 | 内容 |
|---|---|
| `src/guest_rt.h` / `src/guest_rt.cpp` | 4G arena（reserve/commit/查询）、guest 内存 load/store、BumpAllocator（物化区/EH 区）、FunctionTable+CoverageTable、GuestCxxThrow、HeapShim、Encode/Decode/IsProcessorFeaturePresent shims、原 EA 的 guest 全局 |
| `src/lifted_crt.h` / `src/lifted_crt.cpp` | `lifted_memset`、`lifted_ftol2_sse`、`lifted_ftol2`、`lifted_CIsqrt`、`lifted_operator_new`、`lifted_malloc`、`lifted_free`、`lifted_callnewh`、`lifted_set_new_handler`、`lifted_heap_init`、`lifted_errno_handle`、`lifted_init_sse2_flag`、注册与计数 |
| `tests/test_main.cpp` | 135 条断言 + 未提交页子进程 probe |
| `tools/extract_disasm.py` | PE 取字节 + capstone 反汇编（只读） |
| `extract_disasm.ps1` | 重生成 `disasm/*.txt` |
| `build_run.ps1` | clang++ 构建 + 运行 |
| `disasm/*.txt` | 15 份反汇编证据（含原始字节、目标解析） |
| `run-output.txt` | 本次实际运行输出 |

复跑：

```powershell
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\extract_disasm.ps1
pwsh -NoProfile -File docs\05-redesign\2026-12-17-lift-plan-audit\prototype\system-lib\build_run.ps1
```
