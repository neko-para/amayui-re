# 新 lift 原型：业务代码 / IO 文本 / 控制流 / vtable-COM（io-control）

> 注：本报告中的原型源码/测试/脚本/生成物是 2026-12-17 的临时验证资料，未入库；命令/路径仅记录当时过程。

- 日期：2026-12-17（Asia/Shanghai）
- 工作树：`E:\Projects\amayui-re`（main，win32）
- 区域目录：`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/io-control/`
- 目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（size 1,746,944；sha256 `1937F086…B134`，`tools/extract_pe_data.py` 启动时核验）
- 方式：**函数体手写低层 C++ 逐指令转写**（`src/lifted.cpp`，每段标注 guest EA）；**数据字节由脚本** `tools/extract_pe_data.py` 从基线 PE 精确抽取（`src/guest_data.inc`，自动生成）；runtime/shim 手写。
- 结论一句话：**6 个目标函数全部以真实 `.lst` 指令/PE 字节生成并可编译运行；varargs/arena、FPO-this、函数内 switch、adjustor thunk、COM vtable + shim handle、寄存器中的 import 槽六类形态均验证通过（135 assertions，0 failed）。未发现需要改变策略的硬反证；发现若干方案需细化的 ABI/句柄/COM 签名点。**

## 0. 关键发现（先看）

1. **`sub_403240`（0x403240）并不在基础虚表 `??_7CAsyncOutputPin@@6B@`（0x51D95C）里，而在次级虚表 `??_7CAsyncOutputPin@@6B@_2`（0x51D8B8）的 slot 1（0x51D8BC）**。它的 `sub [esp+arg_0],18h; jmp 0x402990`（字节 `83 6C 24 04 18 E9 46 F7 FF FF`，0x403240 起）正好减去对象构造时写在 `[esi+0x18]` 的次级 vptr 偏移（0x403332–0x403346 依次写主/`_0`/`_1`/`_2` vptr）。这是多重继承 this-adjustor 的精确形态：**入口/虚表必须按“子对象 + 槽”归属，不能按 `proc` 或主虚表**。
2. **`sub_407540`（0x407540）的真实 ABI 是 64 位返回值（EDX:EAX），不是 `.lst` 头部写的 `int @<eax>`**；同时 `.c`/`.lst` 标的 `@<ebx>`、`@<edi>` 是 callee-saved 暂存（`xor edi,edi` 在 0x407579、`push ebx` 在 0x407721，均在首次读之前）。另外它的 COM 调用槽偏移与 Windows SDK `dxdiag.h` 完全对应：`IDxDiagContainer` 的 slot 3/4/5/8 = GetNumberOfChildContainers / EnumChildContainerNames / GetChildContainer / GetProp；`.c` 把 `EnumChildContainerNames` 的宽字符缓冲 `var_CC` 误标成 `char v27[200]`（4th 参数 `100` 是 WCHAR 容量）。**host ABI 签名必须包含返回类 + 寄存器生存性；shim 方法必须有按槽的 host 签名标签。**
3. **varargs 与 import 槽都把“guest 32 位函数指针”作为数据经寄存器传递**：
   - `sub_4BFD50` 0x4BFD66 `lea eax,[ebp+ArgList]`（`8D 45 0C`；ArgList 在 `[ebp+0Ch]`）→ `_vsprintf_s`；MSVC x86 `va_list` 就是指向首个变参槽的 32 位指针，本原型在 arena 物化连续参数区并实测格式化结果。
   - `sub_4BFDA0` 0x4BFDCD `8B 35 AC D1 51 00` = `mov esi, dword ptr [0x51D1AC]`，随后 `call esi`（IAT 槽经寄存器调用）；`sub_407540` 0x4077A9 `mov edi, SysStringLen`（IAT 0x51D310）→ `call edi`（0x4077B0/0x4077C1）。PE 中 0x51D1AC 初始字节为 `92 1B 1C 00`（= 0x001C1B92，宿主导入地址），**不是 guest EA**；lift 后槽里必须是 32 位 `guest_fn32`（本原型写合成句柄 `0x7F000001` 等）并经函数表调用。

## 1. 范围与选取函数

| # | EA | 名字 / `.lst` 约定 | 规模 | 选取原因 / 覆盖形态 |
|---:|---|---|---:|---|
| 1 | 0x4BFD50 | `void sub_4BFD50(char *Format, ...)` | 27 insn | varargs；`lea [ebp+ArgList]` → `_vsprintf_s`；栈缓冲；GS cookie（dword_559A68 ^ ebp）；`call j_OutputDebugStringA_23`（thunk → IAT 槽） |
| 2 | 0x401080 | `_DWORD *__thiscall sub_401080(_DWORD *this)` | 20 insn | FPO（无 ebp）；this in ecx；写 vptr `off_51D6B8`；`_memset(this+0x0C,0,0x10C)`；返回 this；对象/vtable 在 arena |
| 3 | 0x418B90 | `int __thiscall sub_418B90(this, arg0, pExceptionObject, a2, a3)` | 84 insn | 函数内 computed jump `jmp ds:jpt_418BC7[esi*4]`（9 表项）；`type=[P+arg0*8-4]`；默认路径 throw `Command_Type_Exception`；全局 dword_55C4B4 |
| 4 | 0x403240 | `int __stdcall sub_403240(int)` | 2 insn | stdcall this-adjustor：`sub [esp+arg_0],18h; jmp sub_402990`；由次级虚表 0x51D8BC 指向；目标 sub_402990 stub |
| 5 | 0x407540 | `sub_407540`（`__usercall`；实际 64-bit 返回） | 289 insn | CoCreateInstance（0x40759B，IAT 0x51D50C）+ COM vtable 调用（`mov ecx,[obj]; … call [ecx+off]`）；CLSID/IID；BSTR/VARIANT；64-bit 乘/移位；错误路径 |
| 6 | 0x4BFDA0 | `int sub_4BFDA0(char *Format, ...)`（stretch） | 31 insn | varargs + `mov esi, OutputDebugStringA; call esi`（IAT 槽经寄存器间接调用）；条件输出 + 固定 `"\n"` |

所有地址都锚 **EA**；`.c` 仅作结构线索（见 §0 第 2 条的误型反例）。

## 2. 证据获取与生成方式

### 2.1 `.lst` 只读读取

`node tools/disasm.mjs --at --ea <EA> --lines N` 的输出已保存到 `disasm/`：

- `sub_4BFD50.lst.txt`（0x4BFD50；`.lst` 行约 305826–305866）
- `sub_4BFDA0.lst.txt`、`sub_401080.lst.txt`、`sub_418B90.lst.txt`、`sub_403240.lst.txt`、`sub_407540.lst.txt`
- `vtable_CAsyncOutputPin_2.lst.txt`（0x51D8B8）、`vtable_CAsyncOutputPin.lst.txt`（0x51D95C）、`vtable_401080_ptr.lst.txt`（0x51D6B8）
- `cases_418B90.txt`（`node tools/disasm.mjs --cases --ea 0x418B90`：jpt_418BC7，9 case）
- `pe_bytes.txt`：关键遥测点的 PE 原始字节（含 0x403240、0x51D8B8、0x4BFD63、0x4BFDC8、0x40759B、0x40761E、0x40777B、0x51D1AC、0x52E2A8、0x559A68 等）

关键读数（命令：`node tools/disasm.mjs --at --ea 0x403240 --bytes 12` 等，已存入 `disasm/pe_bytes.txt`）：

- 0x403240：`83 6C 24 04 18 E9 46 F7 FF FF`（`sub dword ptr [esp+4],18h; jmp 0x402990`）
- 0x51D8B8：`80 32 40 00 40 32 40 00 C0 32 40 00 40 11 4D 00 10 11 4D 00`
  → `[0x403280, 0x403240, 0x4032C0, 0x4D1140, 0x4D1110]`
- 0x51D95C（44 B / 11 槽）：`70 29 40 00 90 29 40 00 20 6E 4D 00 …` → slot1=0x402990，**无 0x403240**
- 0x51D1AC（IAT 初始）：`92 1B 1C 00 A7 1B 1C 00`（宿主导入地址，不是 guest code）
- 0x52E2A8（CLSID）：`A65B8071-3BFE-4213-9A5B-491DA4461CA7`
- 0x52E2B8（IID）：`9C6B4CB0-23F8-49CC-A3ED-45A55000A6D2`
- 0x559A68（cookie）：`4E E6 40 BB` = 0xBB40E64E
- 0x55C4B4：位于 `sec3` 的虚拟尾部（BSS，文件无字节，运行时初值 0）——`--bytes` 响亮报错，符合预期

### 2.2 数据字节脚本

`tools/extract_pe_data.py`：
- 读基线 PE，先校验 sha256 == `1937F086…B134`；
- 解析节表，按 VA→文件偏移抽取所需区间；
- 生成 `src/guest_data.inc`（`static const std::uint8_t` 数组）：虚表、CLSID/IID、宽字符串 `DxDiag_DisplayDevices` / `szDisplayMemoryEnglish`、4 条 CP932 错误格式串、cookie、`"\n"`。
- 输出示例（实际 `build_output.txt`）：`Vtable_CAsyncOutputPin_2 ea 0x0051d8b8 len 0x14`、`ClsidDxDiagProvider ea 0x0052e2a8 len 0x10`、`Fmt_err_child ea 0x0051e618 len 0x4b` 等。

### 2.3 函数体生成方式

`src/lifted.cpp` 为**手工逐指令转写**，不是自动翻译器产物：
- 每个 guest 函数映射为一个 host C++ 函数；基本块用标签/`goto`/`switch`；
- 访存统一为 `ld8/16/32/64`、`st8/16/32/64`（`g_base + handle`）；
- 只落 `address-taken` / shim 可见的局部/参数/`this`/varargs/EH 槽到 arena（见 §3）；
- 注释中标注对应 guest 指令/EAs 与 `.lst` 行区间（行区间仅作阅读方便，锚是 EA）。

## 3. 最小 runtime

### 3.1 arena（4G 基址 + 32 位 handle）

- `VirtualAlloc(0x100000000, 4GB, MEM_RESERVE)`，实测基址低 32 位 = 0；`g_base + h` 即 guest 句柄 h 的宿主地址。
- committed 区：
  - heap：guest `0x30000000..0x34000000`（64MB）；持久分配从 `0x30000000` 向上，frame 从 `0x34000000` 向下（`FrameGuard` RAII 恢复）。
  - 真实数据页：`0x51D000..0x531000`（IAT、虚表、字符串、CLSID/IID）、`0x559000..0x55D000`（cookie + dword_55C4B4）。
- **宿主栈保持在 OS 栈**（未切换 RSP）；进入 `lift_*` 的 host 函数局部量默认是 C++ 局部量；需要 guest 地址的才在 arena 分配稳定槽。
- 帧物化示例：`sub_4BFD50` 的 `0x104` 帧（buffer=ebp-0x104，cookie=ebp-4）；`sub_407540` 的整个 `0x104` 帧（`&pvarg`、`&var_*` 传给 COM shim）；`sub_418B90` 的 `pExceptionObject` 参数槽（`lea [ebp+0xC]`）。

### 3.2 host ABI 与调用

- 每个 guest 函数对应一个 host 函数，调用约定/cdecl/stdcall/thiscall/this 寄存器差异在 host ABI 中消去；`this` 作为显式 host 参数（如 `lift_401080(g32 this_)`、`lift_418B90(this,arg0,exc,a2,a3)`、`lift_403240(g32)`）。
- varargs 的 host lowering：`lift_4BFD50(g32 Format, g32 ArgList)`；调用方在 arena 物化 `[Format][var0][var1]...` 连续 32 位槽，`ArgList` = 首个变参槽的 guest 地址（对应 guest `lea [ebp+ArgList]`）。`va_list` 在宿主侧仍是“32 位 guest 指针”，由最小 `vsprintf` shim 读取。
- 64 位返回值：`sub_407540` 用 `u64` host 返回，转写中 `EDX:EAX` 合并为 `uint64_t` 并按 `lo/hi` 读写 arena 缓存字段。
- 直接调用（`call rel32` 到已知 guest/shim 函数，如 `_vsprintf_s`、`_memset`、`_sprintf_s`、`_atoi`、`__allmul`、`sub_4E73EB`、`j_OutputDebugStringA_23`）按已知 host 函数直接调用；**间接调用**（IAT 槽 `FF 15`、寄存器 `call reg`、vtable 槽）一律查函数表。

### 3.3 函数地址表 / 句柄命名空间

`src/runtime.h`：`FnTable`（host 侧）把 **32 位 handle** 映射到 `{void* fn, Abi tag, name}`：

- **真实 guest EA**：0x4BFD50、0x4BFDA0、0x401080、0x418B90、0x403240、0x402990（stub）、0x407540、0x5C33F6（`j_OutputDebugStringA_23` 导入 thunk）、0x4015B0（stub）、0x4034C0（stub）。
- **合成 guest_fn32**：0x7F000001 OutputDebugStringA、0x7F000002 CoCreateInstance、0x7F000003 VariantInit、0x7F000004 SysStringLen、0x7F000005 VariantClear、0x7F000006 WideCharToMultiByte；COM 方法 0x7F000010–0x7F000019。
- 表中每个项带 `Abi` 标签，调用点用 `call_fn<R>(handle, expectedAbi, args...)`：缺失 → `LookupError`（响亮）；标签不匹配 → `AbiMismatch`（响亮）。
- **arena 里的 guest 可见指针**：
  - IAT 槽（0x51D1AC / 0x51D50C / 0x51D30C / 0x51D310 / 0x51D314 / 0x51D18C）写入上述合成 handle；
  - 真实 guest 虚表（0x51D6B8、0x51D8B8、0x51D95C）按 PE 字节写入 arena，槽里是真实 guest EA；
  - COM 对象的 vtable 生在 arena，槽里是合成 handle；对象自身在 arena，首 DWORD 是 vtable handle。
- 这样 `mov edx,[obj]; mov eax,[edx+off]; call eax` 仍然是“读 arena 中的 32 位槽 → 查表调用”，没有把 host 函数指针泄露进 guest 内存。

### 3.4 shim 边界（本原型实现什么/不实现什么）

- `shim_vsprintf_s` / `shim_sprintf_s`：最小 `printf` 子集，支持 `%d %i %u %x %X %o %s %c %p %%` 以及 flags/width/precision；从 guest `va_list` 指针按 4 字节/参数读取（MSVC x86 形态）。**未实现**：64 位/浮点转换、`%n`、locale、完整 `_vsprintf_s` 的 invalid-parameter-handler 行为；缓冲区不足或未支持转换返回 -1。目标函数只用 `%x`（错误串）与普通 `%d/%s/%08X`（测试）；测试意图是验证 **varargs 参数区物化 + guest va_list 读取**，不是重建完整 CRT。
- `_memset`（逐字节）、`_atoi`（十进制/空白/正负号）、`__allmul`（64 位乘法）、`security_check_cookie`（与 0x559A68 比较）。
- `OutputDebugStringA`：读 guest 字符串并记录到 `g_state.debugOut`。
- `CoCreateInstance`：校验 rclsid/riid 字节、返回 provider 对象（arena handle）、写 `ppv`；不实现实际 D3D/DirectX 功能。
- COM 方法：CLSID/IID 校验；对象/虚表/槽都是 arena 内 32 位 handle；方法语义为合成（`GetNumberOfChildContainers` 返回可配置计数，`EnumChildContainerNames` 返回宽字符串 `Display0`，`GetChildContainer` 按名字返回子容器，`GetProp("szDisplayMemoryEnglish")` 返回可配置 `VT_BSTR` 的 `"2 GB"` / `"1024 MB"` 或非 BSTR/空串）；不调用真实 D3D。
- 失败场景可注入：CoCreateInstance/Initialize/GetRootContainer/GetChildContainer/GetProp 失败；错误码 0x80004005。`_sprintf_s` 按真实错误格式串（PE 抽取的 CP932 字节）写入 `this+8`，测试按基线字节 + `%x` 替换后逐字节比对。

### 3.5 EH（本区域只做最小表示）

`sub_418B90` 默认路径 `call __CxxThrowException@8`（`__TI1?AVCommand_Type_Exception@@`）在原型中变为 `throw GuestException{"Command_Type_Exception", payload}`；`sub_418B90` 正常/默认路径的执行结果和 payload 在测试中可观察。**这不是完整的 guest EH/RTTI 映射**；异常对象放在通过 `lea [ebp+pExceptionObject]` 物化的 arena 槽里。完整 C++ EH/SEH 留给 eh-seh 区域与方案 §1.6。

### 3.6 GS cookie / EBP

- `sub_4BFD50` / `sub_4BFDA0` / `sub_407540` 都是 `mov eax, ds:dword_559A68; xor eax, ebp; mov [ebp-4],eax` → 尾部 `xor ecx,ebp; call sub_4E73EB`。
- 本原型不保留 guest EBP；用**物化帧基址 handle** 代替 EBP（cookie 槽 = cookie ^ frameBase；尾部用同一 frameBase 再异或送回 `security_check_cookie`）。这在函数内自洽，验证了“cookie 值不传出、可用稳定 frame handle 替代”的方向；真实翻译器应机械识别并替换/丢弃，而不是保留 guest EBP 状态。

## 4. 逐函数 lowering 与验证

### 4.1 `sub_4BFD50`（0x4BFD50，varargs + GS cookie + 栈缓冲）

转写：
- `sub esp,104h` → `Arena::FrameGuard(0x104)`，`OutputString = F`（ebp-0x104），`var_4 = F+0x100`；
- `dword_559A68 ^ ebp` 写入 cookie 槽；
- `lea eax,[ebp+ArgList]` → 直接使用调用方给的 `ArgList` handle；`push 100h / Buffer / Format / ArgList` → `shim_vsprintf_s(buf, 0x100, Format, ArgList)`；
- `test eax,eax; jle` → `if (r > 0)` 才调用 `j_OutputDebugStringA_23`（host 函数 `lift_import_thunk_ODS`，内部查 IAT 槽 0x51D1AC 并过函数表）；
- cookie check → `shim_security_check_cookie`；返回 0（IDA 标 void）。

验证（实际输出）：
- `"ab=%d cd=%s ef=%08X"` + 参数 `[42, "hello", 0xDEADBEEF]` → `OutputDebugStringA` 收到 `"ab=42 cd=hello ef=DEADBEEF"`；`vsprintf_s calls=1, errors=0, security checks=1, failures=0`。
- `"n=%d c=%c u=%u x=%x"` + `[-7, 'Z', 4000000000, 0xABC]` → `"n=-7 c=Z u=4000000000 x=abc"`。
- 溢出：`"%s"` + 300 字符 > `0x100` 缓冲 → `vsprintf_s` 返回 -1，`OutputDebugStringA` 被跳过（输出 0 次），cookie 仍检查 1 次。

边界：`_vsprintf_s` 是 guest CRT 的 collapsed 函数（0x4ED2E2，29 字节）；本原型用 host shim 替代，不翻译其内部。测试意图是验证 varargs/va_list 的 host lowering 与 `lea` 传参，而不是 CRT 的完整行为。

### 4.2 `sub_401080`（0x401080，FPO + this + `_memset`）

转写：无 ebp、无局部帧；`this` 为 host 参数；`mov esi,ecx` → `esi=this_`；先 `st32(esi, 0x51D6B8)`（`offset off_51D6B8`），再 `shim_memset(esi+0x0C, 0, 0x10C)`，最后按序清 +0x11C/+0x118/+8/+4/+0x120 并返回 esi。

验证（实际输出）：
- 返回 == this（`0x300001E0`）；对象 vptr == `0x51D6B8`；`memset` 区间 [0x0C,0x118) 精确清零；+4/+8/+0x118/+0x11C/+0x120 为 0；分配 0x130 的哨兵 `0xAA` 在 +0x124/+0x12F 仍未改（没有越界写）。
- 对象虚表槽 `[0x51D6B8] = 0x4015B0`（来自 baseline PE 字节 `B0 15 40 00`）；从 vtable 槽查表 dispatch 到 `stub_4015B0`，stub 收到 this。这验证了 FPO/this 与“对象/vtable 在 arena、槽里是 guest EA”。

### 4.3 `sub_418B90`（0x418B90，函数内 switch 跳转表）

转写：`idx=[this+0x5D880]`，`P=[this+idx*120+0x5D898]`，`type=[P+arg0*8-4]`，`esi=type-6`；`if (esi > 8) default`；`switch(esi)` 0..8。C++ 中 0/1/2 → 存 `[this+0x5D818/820/828][value]`，6/7/8 → 存 `[this+idx*120+0x5D8C0/C4/C8][value]`，3/4/5 与 default → throw。默认路径物化 `[ebp+0xC]` 写 payload 并以 `GuestException` 抛出。全局 `dword_55C4B4 = P+arg0*8` 在 switch 前写入。

验证：取 `idx=1`、`arg0=k`（0..10）、`value=k%4`，输入 type 序列 `{6,7,8,9,10,11,12,13,14,5,15}`，覆盖 9 个表项（含 3/4/5 的 default 表项）及 `ja` 默认（5/15）：
- type 6/7/8/12/13/14 → 对应数组 `[value]` 收到 `exc`，不抛；
- type 9/10/11/5/15 → 抛 `Command_Type_Exception`，payload == type；
- 每个输入后 `dword_55C4B4 == P + k*8`（实际读数如 `0x3005E314` … `0x3005E364`）。
- 这验证了 computed goto 可机械映射为 C++ `switch/goto`，且跳转表全部在本函数内。

### 4.4 `sub_403240`（0x403240，stdcall this-adjustor）

转写：`arg0 -= 0x18; return call_fn<u32>(0x402990, Abi::Guest_402990, arg0)`；目标 `sub_402990` 是本原型 stub（记录 this、返回 0x5A5A5A5A）。stub 的返回证明尾调用返回值传播。

验证：
- 从 **arena 中复制的真实虚表** 0x51D8B8 slot 1 读出 0x403240；经函数表得到 host `lift_403240`；用两个不同 this 调两次：stub 收到 `this-0x18` 分别 `0x3005E438`、`0x3005E458`，返回值均为 0x5A5A5A5A。
- 主虚表 0x51D95C 的 11 个槽中**没有** 0x403240（断言通过）；`??_7CAsyncOutputPin@@6B@` 的 slot1 是 0x402990，0x403240 只在 `_2`。
- 未注册的邻槽 0x403280 → `LookupError(0x403280)`；给 0x403240 传错 ABI 标签 → `AbiMismatch`。证明 miss/标签错是响亮的，不静默。

### 4.5 `sub_407540`（0x407540，COM/CoCreateInstance + vtable）

转写范围：**完整函数**（0x407540–0x4078DD，289 insn），不是切片。

- 入口：`esi=this`；若 `[esi+0xA5090]|[esi+0xA5094] != 0` 直接返回缓存 qword；
- `CoCreateInstance`：`FF 15 0C D5 51 00`（0x40759B）→ 查 IAT 槽 0x51D50C → 函数表 `shim_CoCreateInstance(0x52E2A8, 0, 1, 0x52E2B8, &ppv)`；失败走 0x4075A5 错误路径；
- vtable 调用均 `vtable=ld32(obj); fn=ld32(vtable+off); call_fn(..., fn, ...)`：
  - provider slot3 (0x0C) Initialize（0x40761E–0x407625；参数 `{0x10,0x6F,0,0}` = `DXDIAG_INIT_PARAMS`）；slot4 (0x10) GetRootContainer（0x407643）；
  - root/container slot5 (0x14) GetChildContainer（0x4076A2/0x40775C）；
  - container slot3 (0x0C) GetNumberOfChildContainers（0x40770A）；slot4 (0x10) EnumChildContainerNames（0x407735，`push 64h`、宽缓冲 `var_CC`）；slot8 (0x20) GetProp（0x40777B）；
  - 释放：对象 slot2 (0x08) Release。
- IAT 槽：VariantInit 0x51D30C、SysStringLen 0x51D310（mov edi 后 `call edi`）、VariantClear 0x51D314、WideCharToMultiByte 0x51D18C；`_sprintf_s`、`_atoi`、`__allmul` 是 `call rel32` 直接调用（host shim）。
- BSTR/VARIANT：`pvarg` 位于 arena 帧 `F`；GetProp 写入 `vt=8` 与 bstr handle；`SysStringLen` 读 BSTR 长度（4 字节位于 bstr-4）；`WideCharToMultiByte` 转 ASCII 到 `this+8`；`atoi`；`__allmul`（64 位乘 0xF4240）；若字符串含 `"GB"` 则 `shld/shl` 左移 10 位；
- 64 位乘法/移位：`cdq` → `__allmul(lo,hi,0xF4240,0)`；结果低/高写 `[esi+0xA5090/0xA5094]`；`GB` 分支 `(hi<<10)|(lo>>22)`、`lo<<10`（host `u64` 计算）。

验证（全部实际通过）：
- 虚表/槽：provider vtable slot3=0x7F000013、slot4=0x7F000014；container slot3=0x7F000016、slot4=0x7F000017、slot5=0x7F000015、slot8=0x7F000019；provider 对象 vptr == provider vtable（0x30000000）；各对象 handle 非零且在 arena。
- 成功 "2 GB"：返回 `0x7A120000`（2,048,000,000）；调用序列 = `Initialize,GetRootContainer,GetChildContainer,GetNumberOfChildContainers,EnumChildContainerNames,GetChildContainer,GetProp,Release,Release,Release,Release`；`this+8` = `"2 GB"`；provider/root/child/container 各 Release 一次；无错误通知；cookie 检查 1 次。
- 成功 "1024 MB"：返回 `0x3D090000`（1,024,000,000）。
- 缓存路径：缓存 `0x0123456789ABCDEF` 直接返回，CoCreateInstance/COM 调用均为 0。
- CoCreateInstance 失败：返回 0；错误消息 = `Fmt_err_co_create`（PE 原始 CP932 字节）中 `%x` 替换为 `80004005`，逐字节相等；通知 stub 1 次；无 COM 调用。
- Initialize/GetRootContainer/GetChildContainer 失败：分别得到 `Initialize,Release` / `Initialize,GetRootContainer,Release` / `Initialize,GetRootContainer,GetChildContainer,Release,Release`，错误消息分别与 `Fmt_err_initialize` / `Fmt_err_root` / `Fmt_err_child` 的 `%x` 替换结果逐字节相等；释放计数正确。
- GetProp 失败、非 BSTR（VT_I4）、空 BSTR：均走清理，返回 0；成功循环序列一致（最后 4 次 Release）；无错误通知（GetProp 失败在原函数里静默清理）。
- childContainerCount==0：`Initialize,GetRootContainer,GetChildContainer,GetNumberOfChildContainers,Release,Release,Release`，返回 0。
- **真实接口对齐**：查 `C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\um\dxdiag.h`，IDxDiagProvider 为 IUnknown + Initialize(slot3) + GetRootContainer(slot4)；IDxDiagContainer 为 IUnknown + GetNumberOfChildContainers(3) + EnumChildContainerNames(4) + GetChildContainer(5) + GetNumberOfProps(6) + EnumPropNames(7) + GetProp(8)。与 0x407540 的 `[ecx+0Ch]/[ecx+10h]/[ecx+14h]/[edx+20h]` 完全一致。

### 4.6 `sub_4BFDA0`（0x4BFDA0，stretch；IAT 槽经寄存器间接调用）

转写：与 4BFD50 相同 varargs/cookie 形状；`vsprintf_s` 后 `esi=ld32(0x51D1AC)`（`mov esi, OutputDebugStringA`）；`if (r > 0)` 用 `call_fn<u32>(esi, Abi::Shim_OutputDebugStringA, F)`；随后无条件 `call_fn<u32>(esi, ..., 0x520DA0)` 输出 `"\n"`。

验证：
- `"dbg=%d"` + 7 → debugOut 两次：`"dbg=7"`、`"\n"`；IAT 槽 0x51D1AC == 0x7F000001；cookie 检查 1 次。
- 溢出（300 字符 + `"%s"`）→ `vsprintf_s` 返回 -1，只有 `"\n"` 一次。

## 5. 构建 / 运行命令与实际输出

### 5.1 实际命令

```powershell
cd E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\io-control
pwsh -File .\build.ps1     # 先 python tools\extract_pe_data.py，再 clang++ 编译
pwsh -File .\run.ps1       # 运行 build\io-control-proto.exe
```

等价的直接命令（`build.ps1` 内实际执行）：

```powershell
python tools\extract_pe_data.py
clang++ -std=c++17 -O2 -fexceptions -fno-strict-aliasing -fwrapv `
  -Wall -Wextra -I src src\guest.cpp src\runtime.cpp src\shims.cpp src\lifted.cpp tests\main.cpp `
  -o build\io-control-proto.exe
```

工具链：clang 22.1.2（x86_64-pc-windows-msvc）、Python 3.11.3；基线 PE sha256 = `1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134`。

### 5.2 实际输出（`run_output.txt` / `build\run.log`）

`build.ps1` 关键输出：

```text
== extracting exact PE data bytes ==
PE      : ...\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE
size    : 1746944
sha256  : 1937F08628EFCEBBF4CDCF8FBB0C066A83B4C579CD9925CA7B441DE343D3B134
...
array Vtable_CAsyncOutputPin_2     ea 0x0051d8b8 len 0x14 (20) bytes=8032400040324000c032400040114d00...
array ClsidDxDiagProvider          ea 0x0052e2a8 len 0x10 (16) bytes=71805ba6fe3b13429a5b491da4461ca7
array IidDxDiagProvider            ea 0x0052e2b8 len 0x10 (16) bytes=b04c6b9cf823cc49a3ed45a55000a6d2
...
== compiling prototype ==
built build\io-control-proto.exe
```

运行关键输出（完整 162 行在 `run_output.txt`）：

```text
io-control prototype: arena + function table + shim handles
[PASS] runtime init: arena mapped

== test_guest_data_and_handles ==
[PASS] arena base low32 == 0
[PASS] vtable 0x51D8BC (secondary slot1) == sub_403240 = 0x403240
[PASS] CAsyncOutputPin main vtable (0x51D95C) does NOT contain 0x403240
[PASS] IAT 0x51D1AC holds synthetic OutputDebugStringA handle
[PASS] IAT 0x51D50C holds synthetic CoCreateInstance handle
[PASS] CLSID bytes copied from PE (first dword) = 0xA65B8071
[PASS] IID bytes copied from PE (first dword) = 0x9C6B4CB0
[PASS] security cookie from PE = 0xBB40E64E

== test_varargs_4BFD50 ==
[PASS] formatted result = "ab=42 cd=hello ef=DEADBEEF"
[PASS] security cookie checks = 0x1
[PASS] security cookie failures = 0x0
[PASS] formatted result (negative/char/large uint) = "n=-7 c=Z u=4000000000 x=abc"
[PASS] overflow: vsprintf_s returned -1 = 0x1
[PASS] overflow: OutputDebugStringA skipped = 0x0

== test_fpo_401080 ==
[PASS] sub_401080 returns this = 0x300001E0
[PASS] object vptr = off_51D6B8 = 0x51D6B8
[PASS] memset(this+0x0C, 0, 0x10C) zeroed exactly that range
[PASS] byte +0x124 untouched (0xAA) = 0xAA
[PASS] dispatch via vtable slot reached sub_4015B0 stub = 0x1

== test_switch_418B90 ==
[PASS] switch type 6 stores exc into target[value] = 0xA0000006
[PASS] switch type 9 threw Command_Type_Exception(payload=9)
[PASS] switch type 12 stores exc into target[value] = 0xA000060C
[PASS] switch type 14 stores exc into target[value] = 0xA000080E
[PASS] switch type 5 threw Command_Type_Exception(payload=5)
[PASS] switch type 15 threw Command_Type_Exception(payload=15)
...

== test_adjustor_403240 ==
[PASS] adjustor adjusted this by -0x18 = 0x3005E438
[PASS] unregistered vtable slot 0x403280 -> loud LookupError
[PASS] wrong ABI tag at dispatch -> loud AbiMismatch

== test_com_407540 ==
[PASS] provider vtable slot3 == synthetic Initialize = 0x7F000013
[PASS] container vtable slot5 == synthetic GetChildContainer = 0x7F000015
[PASS] sub_407540 returns 2 GB * 1e6 << 10 = 0x7A120000
[PASS] COM call sequence (2 GB) = "Initialize,GetRootContainer,GetChildContainer,GetNumberOfChildContainers,EnumChildContainerNames,GetChildContainer,GetProp,Release,Release,Release,Release"
[PASS] provider object vptr == provider vtable = 0x30000000
[PASS] error message (CoCreateInstance) (baseline CP932 bytes, %x substituted)
[PASS] COM call sequence (Initialize failure) = "Initialize,Release"
[PASS] COM call sequence (root failure) = "Initialize,GetRootContainer,Release"
[PASS] COM call sequence (child failure) = "Initialize,GetRootContainer,GetChildContainer,Release,Release"
[PASS] sub_407540 returns 1024 MB * 1e6 = 0x3D090000
[PASS] cached qword returned without COM call = 0x123456789ABCDEF
...

== test_import_slot_4BFDA0 ==
[PASS] sub_4BFDA0 formatted output = "dbg=7"
[PASS] IAT slot 0x51D1AC == synthetic OutputDebugStringA = 0x7F000001

==== summary: 135 passed, 0 failed ====
```

`build.ps1` / `run.ps1` 退出码均为 0。

## 6. 验证断言汇总（期望 vs 实际）

| 组 | 断言要点 | 实际 |
|---|---|---|
| guest data / handles | 基址 low32=0；虚表字节==PE；CLSID/IID/cookie==PE；IAT 槽==合成 handle | 全部 PASS |
| 4BFD50 varargs | 两组格式化结果；溢出 -1 且跳过输出；cookie 自洽 | 全部 PASS |
| 401080 FPO/this | 返回 this；vptr；memset 精确区间；越界哨兵；vtable dispatch | 全部 PASS |
| 418B90 switch | 11 组输入覆盖 9 个表项 + 2 个 `ja` 默认；数组/全局/throw payload | 全部 PASS |
| 403240 adjustor | vtable 槽=0x403240；this-0x18 两次；返回传播；miss/ABI mismatch 响亮 | 全部 PASS |
| 407540 COM | 成功 2 组、缓存、5 类失败、非 BSTR/空 BSTR、计数 0；调用序列/释放/错误串/槽内容 | 全部 PASS |
| 4BFDA0 import slot | 格式化 + 换行；溢出只换行；IAT 槽值 | 全部 PASS |
| 合计 | | **135 passed, 0 failed** |

## 7. 未做 / 限制

- 没有翻译 `_vsprintf_s`/`_sprintf_s`/`_memset`/`_atoi`/`__allmul`/`sub_4E73EB` 等 guest CRT/库函数的内部；本原型以 host shim 替代，边界见 §3.4。
- `sub_402990`、`sub_4034C0`、`sub_4015B0` 是 stub（记录参数），未翻译真实函数体；`sub_4015B0`/`sub_402990` 的真实语义未验证。
- `__CxxThrowException` 只做最小 `GuestException` wrapper，未实现 guest RTTI/catch 类型匹配/异常对象生命周期；EH/SEH 由 eh-seh 区域负责。
- 真实 D3D/DirectX COM 对象、SxS/注册表/CoInitialize、`SysStringLen`/`WideCharToMultiByte` 的完整 Unicode 语义未实现；只验证 32 位 handle/vtable/槽/调用序列/错误路径。
- 未覆盖：线程/TLS、`fs:0`/SEH 链、x87/SSE、alloca/VLA、fuzzy-sp、`__usercall` 中寄存器传参的真实函数（本区域只发现 0x407540 的 ebx/edi 是假参数）、IBinder/其他 COM 接口、vtable 表项被 guest 动态改写。
- `sub_407540` 的 `this+8` 缓冲在成功路径被用于显示内存字符串（`"2 GB"`），不是纯错误缓冲；测试已按实际行为断言。
- 本次只写本区域目录；未改 `corpus/**`、`data/**`、`docs/**`、`apps/**`、`tools/**`、`AGENTS.md`；未提交 git、未开子代理、未构建产品、未跑全量 ctest。

## 8. 方案相关发现

### 8.1 需细化 / 明确（期望不改策略）

1. **host ABI 签名要包含返回类与寄存器参数 liveness**（0x407540）：仅按“调用约定属性”不够；返回类为 `edx:eax`/64 位，`.lst`/`.c` 的 `int @<eax>` 与 `@<ebx>`/`@<edi>` 均不可靠。建议方案 §1.2 明确：返回类（sret、64 位、浮点 st0）、参数类的签名推断必须与机器码 liveness 一致，函数表项带 ABI 标签并在调用点校验（本原型用 `Abi` enum 实现，miss/mismatch 均 throw）。
2. **varargs/`va_list` 合同**（0x4BFD50/0x4BFDA0）：guest x86 `va_list` 是指向首个变参槽的 32 位指针；调用方必须把连续参数区物化到 arena，函数签名以 `(Format, va_handle)` 或等价 canonical 参数块表达；Win32 variadic shim 也要同一合同。建议在 §1.2/§1.3 明确规定“varargs = arena 参数块 + host shim 读取 handle”。
3. **函数地址表要包含合成 shim 句柄 + 类型标签，而不只是真实 EA 表**（IAT 0x51D1AC/0x51D50C、0x51D30C/0x51D314/0x51D18C/0x51D310；COM 槽）：guest 经 IAT/寄存器/vtable 间接调用时，槽里必须是 `guest_fn32`（真实 EA 或运行时合成 handle），查表带 ABI 标签；IAT 里的原始宿主导入地址（0x51D1AC=0x001C1B92）不能直接放进 guest 内存。直接 `call rel32` 可绕过表。
4. **COM vtable 内存必须在 4G arena 内物化**；`mov eax,[obj]; mov ecx,[eax]; call [ecx+off]` 的链路上，vptr 与槽值都必须是 guest 可寻址的 32 位值（本原型在 arena 建 vtable，槽里合成 handle）。此外 host COM shim 的**每个方法签名**需从接口头（如 `dxdiag.h`）获取；仅靠槽号无法在 host 侧正确调用（本原型的每槽 ABI 标签就是这个合同的占位）。若方案坚持“翻译器不接收 C++ 类型”，则至少要给 shim 侧提供 canonical/按槽签名表。
5. **GS cookie 与 guest EBP 解耦**：0x4BFD50/0x4BFDA0/0x407540 的 cookie 以 `ebp` 做 XOR；丢弃 guest EBP 时应物化帧基址 handle 并保持自洽（或识别后丢弃）。本原型证明可行；需在 §1.3/§3.1 的机械识别项中列明。
6. **FPO/this 与取址对象**：0x401080 的无 ebp `this` 调用和 `lea [esi+0Ch]` 传给 `_memset` 可在 host ABI + arena 对象上直接表达；对象在 arena 的 vptr/槽同样按 guest EA 处理。
7. **函数内 switch 跳表**（0x418B90 的 jpt_418BC7 9 项）：可以机械映射为 C++ `switch/goto`；case 值需先从 `sub/cmp` 归零式恢复（本例 `type-6`）；jit 表里的 default 表项 3/4/5 与范围外的 `ja` 都要保留。方案 §1.5 的“唯一中段进入=EH”措辞应区分“函数内 computed jump”与“跨函数中段进入”——本例 9 个目标全在函数内。
8. **本区域确实出现“非 proc 入口”+“虚表指向 proc 内 adjustor”**：0x403240 是 proc（2 insn）但不在主虚表；`??_7CAsyncOutputPin@@6B@_2` 的 slot1 指向它；对象构造在 `[esi+0x18]` 写 `_2` vptr，adjustor 减 0x18 回到主对象。入口集合必须按虚表/数据/address-taken 目标重建，不能只看主虚表或 `proc`。

### 8.2 硬反证 / 可能改策略

**本区域未发现硬反证。** 六类形态均可在“低层 C++ + host ABI + arena 句柄 + 函数表 + host shim”下表达。需要注意的只是上面 8.1 的合同细化；其中“shim/COM 每个方法的 host 签名表”如果不提供 canonical ABI，会变成 R1 F1 所说的签名缺失问题（属策略取舍，但不需要改变整体翻译路线）。

### 8.3 工具/口径观察（非方案）

- `node tools/disasm.mjs --cases --ea 0x418B90` 正确给出 `sub_418B90` / `jpt_418BC7` 9 case；但用跳转指令 EA `0x418BC7` 时会报成**下一个函数** `sub_418CC0` / `jpt_418CF8`。`tools/lib/disasm.mjs` 的 `spanOfFunction` 注释已说明“只对函数起点 EA 正确，EA 在体内会找到后一个函数”；`--cases` 的帮助文字写“函数内任一地址”容易误导。用函数起点 EA 即可（本次 `--ea 0x418B90`）。
- `node tools/disasm.mjs --cases --ea 0x418C94`（表 EA）同样落到下一函数；建议 case 查询以函数起点 EA 为准。

## 9. 文件清单

```text
docs/05-redesign/2026-12-17-lift-plan-audit/prototype/io-control/
  REPORT.md                  # 本报告
  build.ps1                  # 抽数据 + clang++ 编译
  run.ps1                    # 运行测试 exe
  build_output.txt           # build.ps1 实际输出
  run_output.txt             # run.ps1 实际输出（135 pass）
  src/
    guest.h                  # g32、arena、load/store、frame guard
    guest.cpp                # 4G reserve + map_range + bump/frame alloc
    runtime.h                # Abi tags、FnTable、RuntimeState、shim/lifted 声明
    runtime.cpp              # PE 数据拷贝、IAT 槽填充、函数表、COM vtable
    shims.cpp                # vsprintf/sprintf/memset/atoi/allmul/cookie/COM shims
    lifted.cpp               # 手写低层 C++：6 个目标函数 + thunk/stub
    guest_data.inc           # 脚本生成：PE 精确字节数组（勿手改）
  tests/
    main.cpp                 # 135 条断言 / 分组测试
  tools/
    extract_pe_data.py       # PE->C++ 数组 + sha256 校验
  disasm/
    sub_*.lst.txt, vtable_*.lst.txt, cases_418B90.txt, pe_bytes.txt
  build/
    io-control-proto.exe     # 构建产物（gitignored 区域）
```

复跑命令（任意 cwd 均可，脚本内部切换目录）：

```powershell
pwsh -File E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\io-control\build.ps1
pwsh -File E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\io-control\run.ps1
```
