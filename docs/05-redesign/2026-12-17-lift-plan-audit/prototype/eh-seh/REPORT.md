# 原型报告：C++ EH / SEH 翻译（eh-seh）

> 注：本报告中的原型源码/测试/脚本/生成物是 2026-12-17 的临时验证资料，未入库；命令/路径仅记录当时过程。

日期：2026-12-17（Asia/Shanghai）
工作树：`E:\Projects\amayui-re`（main，win32）
目录：`docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/`
目标二进制：`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（sha256 `1937F086…B134`）

## 0. 一句话结论

按方案 §1.6 / §1.8 的形态（guest 函数 → host ABI 函数；guest EH 元数据 → host C++ 的 try/catch + RAII 清理；
`_CxxThrowException` → `throw_guest`；`___CxxFrameHandler3` / fs:0 / GS cookie 不再翻译）**可以生成并运行**；
4 个指定函数全部有可编译、可执行的 host C++ 版本，`_WinMain` 的 `catch(...)` 做了切片，13 组测试
**68/68 通过**。没有发现需要改变 EH 总体策略的反证；发现的是若干**必须细化的机制**（`nIPMapEntries=0` 下
状态/区域恢复、同帧 cleanup+catch 组合、SEH 桥的 guest x86 CONTEXT、动态 alloca 等）。
另外确认：**业务异常类型与 SEH→C++ translator 是真实主线**（不是“异常只在标准库”），但用上述 host EH
形态可以表达，不需要回到 guest `__CxxFrameHandler3` 展开。

---

## 1. 范围 / 选取函数

| # | EA | 函数 | 规模 | 选取理由 | 本原型覆盖 |
|---|---|---|---|---|---|
| 1 | `0x401100` | `sub_401100` (`__thiscall int (this, lpFileName, a3)`) | `.lst` 244 条，0xD450 帧 | 标准 `fs:0` 序言；FuncInfo `0x543cd8`（maxState=2，nTry=0，nIPMapEntries=0）；cleanup-only，unwind action `0x513410` / `0x51341b`；`__alloca_probe`@`0x401116`；54KB 帧；GlobalAlloc/GlobalFree | 全文翻译（含文件头解析、分配、两条 cleanup 路径、显式清理与异常清理），SEH/GS/栈探测丢弃 |
| 2 | `0x4B5090` | `sub_4B5090` (`__thiscall void (this)`) | `.lst` 73 条（`0x4B5090..0x4B5160`） | `__thiscall`；FuncInfo `0x54a87c`；TryBlockMap `0x54a868`；业务 typed catch `Command_ShowMessage_Exception`（HandlerType `0x54a848`，dispCatchObj=-0x24，handler `0x4B512D`）；GS cookie | try/catch/循环全文翻译；callee（`sub_4559C0`/`sub_4B6570`/`sub_4034C0`）为 host 桩；catch 对象/类型匹配按 guest TypeDescriptor 名 |
| 3 | `0x4539B0` | `sub_4539B0`（SEH translator）+ `sub_453830` | `.lst` 20 条 / 19 条（sub_453830） | `_set_se_translator` 安装的 translator（`0x4122CE`）；`__EXCEPTION_POINTERS` → `SE_Exception` → `__CxxThrowException`；`__TI1?AVSE_Exception@@`（对象大小 828） | 20 条全翻译（cookie/esp 调整除外）；`sub_453830` 也按 `.lst` 翻译；用合成 `_EXCEPTION_POINTERS` 测试（不触发真硬件异常） |
| 4 | `0x4EF04C` | `Concurrency::event::~event`（COLLAPSED） | PE 127 字节（`0x4EF04C..0x4EF0CA`） | `__EH_prolog3` 辅助序言（`push 0xC; mov eax,0x51B633; call 0x4EFA56`）；FuncInfo `0x54ca0c`（maxState=1，nTry=0，nIPMapEntries=0，EHFlags=1）；cleanup-only；虚拟调用 | 127 字节全部用 capstone 译出（含两个链表循环与两个虚拟调用）；cleanup action 调用 `nullsub_3` 桩；用合成对象/vtable 测试 |
| 5（stretch） | `0x4BB51C` / `0x4BB564` | `_WinMain@16` 的 `catch(...)` 区域（**切片**） | 0x4BB51C..0x4BB56E | FuncInfo `0x54ab0c`；TryBlockMap `0x54aaf8`（tryLow=tryHigh=4，catchHigh=5）；HandlerType `0x54aae8`（pType=0 → catch(...)，handler `0x4BB564`） | **只做切片**：try 体（state 4）+ catch(...) → state 3；不是整个 `_WinMain`；其它 try 区/退出路径未做 |

> 读法：`.lst` 行号是派生视图，所有结论锚定上面的 EA。`sub_401100` 的 `__alloca_probe` 是**固定大帧探测**（见 §7）。

生成方式：**手写翻译**（对照 `.lst` 逐段改写；每个文件头注明 EA 与关键指令地址），折叠函数
`0x4EF04C` 与 `0x4EFA56` 用 **capstone 从 PE 字节反汇编**后手写（`scan_refs.py`），不是自动翻译器。
所有 shim 是 host 桩并明确标注；guest 的真实被调函数没有在本原型翻译。

---

## 2. 最小 runtime 与生成形态

代码：`guest_rt.{h,cpp}`、`shims.{h,cpp}`、`lifted.h`。

### 2.1 arena / g32 / 访存

* `guest::base`：`VirtualAlloc((void*)0x100000000, 4GB, MEM_RESERVE, PAGE_NOACCESS)`；
  本机实测 base = `0000000100000000`（低 32 位 = 0），提交 32MB（`committed`）。失败时退化为
  reserve 8GB 再向上对齐（保留尾部）。
* `g32 = uint32_t` 是 guest handle = arena 内偏移；`host = base + h`；
  `ld<T> / st<T>`、`ld32/st32/ld8`、`guest::memcpy_g` 等都对 `committed` 做边界检查（越界即 stderr + abort）。
* 宿主栈保持 OS 栈（**没有**把 RSP 切进 arena）；需要 guest 可见地址的局部/对象/参数槽放在 arena。
  本原型为了 EH funclet 按 `[ebp+off]` 访问对象，把**整个 guest 帧**物化为一个 arena blob
  （`ebp = blob + frameSize`），所有 `[ebp+off]` 通过 `ld/st` 访问；这只是保守选择，方案 §1.3 的 SSA 优化
  可用于不取址、不被 EH 访问的局部。

### 2.2 函数地址表

`guest::register_fn(g32 ea, void* fp)` / `guest::find_fn(g32 ea)`（host `unordered_map`）。
`sub_4EF04C` 的 `call [eax]` / `call [eax+8]` 中，vtable 槽里放的是 32 位 guest 函数 handle；翻译代码
从 arena 读 vtable → 读 handle → 查表 → 以 host 签名调用（本原型用合成 handle
`0x7FFEF000/4/8` 注册 host 桩）。`_set_se_translator` 存 translator handle `0x4539B0`，由相同的表
找到 `lift_sub_4539B0`。这与方案 §1.5 的“EA→native 函数指针表”一致。

### 2.3 异常对象 / 类型描述

* **guest TypeDescriptor** 在 arena：`+0 vfptr(0)`、`+4 spare(0)`、`+8 char name[]`；name 是 MSVC 装饰名
  （实测字符串 VA：`.?AVSE_Exception@@` = `0x5503D0`；`.?AVCommand_ShowMessage_Exception@@` = `0x5502F4`。
  由 `scan_names.py` 在 PE 字节中定位）。
* **GuestThrow**（host 异常类型）：`{ typeDesc(arena handle), obj(arena handle), size, catchable[8], ncatch }`。
* `throw_guest(typeName, payload, n)`：把 payload 复制到 arena（模拟 `_CxxThrowException` 的
  thrown-object store），构造 `GuestThrow` 并 `throw`。`throw_guest_handle` 用于对象已在 arena 的情况。
* `type_matches(e, handlerTypeDesc)`：读 arena 里两个 TypeDescriptor 的装饰名做字符串比较
  （等价于 MSVC 的 TypeDescriptor 匹配；基类列表由 `ThrowInfo->CatchableTypeArray` 给出，本原型只用了
  CTA 计数 1 的两种类型）。
* `materialize_catch(e, dst, size)`：把 thrown object 复制到 guest 帧的 `dispCatchObj` 槽（本原型
  `Command_ShowMessage_Exception` 8 字节、`SE_Exception` 828 字节）。

### 2.4 shim / 日志

`shims.cpp` 记录了原型的全部 callee 桩（`sub_454700`、`sub_4364E0`、`sub_454730`、`sub_454800`、
`sub_436500`、`sub_454920`、`sub_454900`、`GetFileSize`、`sub_4559C0`、`sub_4B6570`、`sub_4034C0`、
`sub_4EC2D9`、`nullsub_3`、虚拟方法、`CloseHandle`、`Sleep`、`OutputDebugStringA` 等）。
它们按需记录参数、模拟返回值，并可在指定调用点抛 guest 异常（测试注入）。
**这些是 host 桩，不是翻译结果**；真实 guest 函数体的语义不在本原型范围。

### 2.5 编译/运行

```powershell
cd E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\eh-seh
.\build.ps1
.\eh_proto.exe
```

`build.ps1` 实际执行（clang++ 22.1.2，target x86_64-pc-windows-msvc）：

```text
clang++ -std=c++17 -O1 -g -fno-omit-frame-pointer guest_rt.cpp shims.cpp lift_401100.cpp
        lift_4B5090.cpp lift_4539B0.cpp lift_4EF04C.cpp lift_winmain_slice.cpp main.cpp -o eh_proto.exe
```

实测输出（完整保存在 `test_output.txt`）：

```text
arena base = 0000000100000000 (low 32 bits = 0x0), committed = 32 MB
...
=== summary: 68 passed, 0 failed ===
（进程退出码 0；13 组测试，见 §5）
```

---

## 3. EH 元数据 → host C++ 的映射

这一节是本次原型最核心的“方案形态验证”。所有读数值均来自本目录脚本/命令（见 §8）。

### 3.1 FuncInfo（magic 0x19930522）

MSVC x86 的 FuncInfo 字段（本原型只用到前 6 个）：

```text
magic, maxState, pUnwindMap, nTryBlocks, pTryBlockMap, nIPMapEntries,
pIPToStateMap, pESTypeList, EHFlags
```

`sub_401100` 的 `0x543cd8` 原始字节：

```text
00543cd8  22 05 93 19 | 02 00 00 00 | C8 3C 54 00 | 00 00 00 00
          22 05 93 19   02           0x543cc8       0
          pTryBlockMap=0, nIPMapEntries=0, pIPToStateMap=0, pESTypeList=0, EHFlags=0
```

* `maxState=2`、`nTryBlocks=0` → **cleanup-only**；`nIPMapEntries=0` → **没有 IP→state 表**。
* handler stub `0x513426` 的 `mov eax, offset stru_543CD8; jmp ___CxxFrameHandler3`（`0x513444..0x513449`）
  是编译器生成的元数据入口；我们的翻译**不使用它**：FuncInfo 只在翻译期读取，运行期换成 host guard。

### 3.2 UnwindMap → host RAII（cleanup-only 的主映射）

`sub_401100` 的 UnwindMap `0x543cc8` 原始字节：

```text
FF FF FF FF  10 34 51 00     ; state 0: { toState=-1, action=0x513410 }
00 00 00 00  1B 34 51 00     ; state 1: { toState=0,  action=0x51341b }
```

action 的 guest 代码（`0x513410`、`0x51341B`）：

```asm
0x513410  lea ecx, [ebp+var_D454]   ; D454 对象
0x513416  jmp sub_454920
0x51341B  lea ecx, [ebp+var_D440]   ; D440（0xD440 字节大对象）
0x513421  jmp sub_436500
```

翻译成 host（`lift_401100.cpp` 的 `Guard401100` 析构函数）：

```cpp
struct Guard401100 {
  g32 ebp;
  ~Guard401100() {
    int st = (int)guest::ld32s(ebp - 4);
    while (st != -1) {
      if (st == 0) { sh::sub_454920(ebp - 0xD454); st = -1; }      // action 0x513410
      else if (st == 1) { sh::sub_436500(ebp - 0xD440); st = 0; }  // action 0x51341b, next 0
      else abort();
    }
  }
};
```

* 这是标准的 MSVC 算法：`while (state > target) { if (action[state]) action(state); state = next[state]; }`，
  target = -1（异常离开本帧）；本原型没有 catch，所以 target 恒为 -1。
* **cleanup 为什么用 host RAII 析构而不是手写 try/catch**：guest cleanup 的触发点是“栈帧展开”，
  既包括异常穿过的路径，也包括正常返回前的显式清理；host 析构函数由宿主编译器插入在同一个 unwind
  landing pad 上，宿主 unwinder 负责调用，正好同时覆盖两条路径，并避免了手写 catch 容易造成的重复清理。
  也就是说：catch 用 host `try/catch`，cleanup 用 host C++ EH 的析构清理动作（都是宿主编译器生成的
  EH 元数据/landing pad 承担）。
* host 编译器生成的 landing pad 在异常离开本函数时调用该析构函数，于是**逐帧清理由 host unwinder 完成**，
  不需要 guest `__CxxFrameHandler3` / `RtlUnwind` / fs:0 链。
* 正常路径上 guest 代码**自己**调用清理函数（`0x4013A3`/`0x4013CB`/`0x4011E0`），并在调用前把
  `[ebp-4]` 置为合适状态（0 或 -1）；guard 析构函数读到的 state 若已是 -1 则**不重复清理**。
  本原型的 T3/T4 专门验证了“显式清理恰好一次、guard 不参与”。

### 3.3 状态变量与 `nIPMapEntries=0`

`nIPMapEntries=0` 意味着：**state 不由元数据按 IP 给出，而由 guest 代码写入栈帧状态槽**。
在 4 个样本里状态槽都是 `[ebp-4]`：

* `sub_401100`：序言 `0x401103 push 0FFFFFFFFh` 把 `[ebp-4]` 初始化为 -1；
  `0x401144 mov [ebp-4], ebx`（=0）、`0x401152 mov byte ptr [ebp-4], 1`（=1）、
  `0x4013B2 / 0x4013DA / 0x4011EF` 等写 -1。
* `sub_4B5090`：`0x4B50EA mov [ebp-4], 0`（进入 try）、`0x4B5123 mov [ebp-4], -1`（try 正常结束）、
  `0x4B5139 mov [ebp-4], -1`（catch 体后）。
* `event::~event`：`__EH_prolog3` 把状态槽初始化为 -1；`0x4EF062 mov [ebp-4], ebx`（=0）、
  `0x4EF0BC or dword ptr [ebp-4], -1`。
* `_WinMain`：`0x4BB51C mov byte ptr [ebp-4], 4`；`0x4BB55B/0x4BB56F mov [ebp-4], 3`。

原型的处理：**把状态槽当作普通的 arena 内存，guest 的写入逐条翻译为 `guest::st32(ebp-4, imm)`**；
guard/catch 在运行时读同一个槽。这样：
* cleanup-only 函数不需要恢复 IP 区间，只需要状态写正确；
* 但 **TryBlockMap 的 try/catch 区域**（`tryLow/tryHigh` 只是状态值，没有 IP 范围）必须由
  状态写入 + CFG 重建：本原型的 `sub_4B5090` 是**手工**把 `0x4B50EA..0x4B5123` 映射为 host `try`，
  `_WinMain` 切片也是手工映射。这是方案需要补的机械规则（见 §7）。

### 3.4 TryBlockMap / HandlerType → host try/catch

`sub_4B5090` 的元数据：

```text
FuncInfo 0x54a87c: maxState=2 nTry=1 pTryBlockMap=0x54a868 nIP=0
TryBlockMap 0x54a868: tryLow=0 tryHigh=0 catchHigh=1 nCatches=1 pHandlerArray=0x54a848
HandlerType 0x54a848: adjectives=0
                      pType=??_R0?AVCommand_ShowMessage_Exception@@@8
                      dispCatchObj=-36 (-0x24)
                      addressOfHandler=0x4B512D
```

翻译形态（`lift_4B5090.cpp`）：

```cpp
st32(ebp - 4, 0);                   // 0x4B50EA: state 0 = inside try
try {
    v = sh::sub_4559C0(...);
    sh::sub_4B6570(...);
} catch (const guest::GuestThrow& e) {
    if (guest::type_matches(e, guest::make_type_descriptor(
            ".?AVCommand_ShowMessage_Exception@@"))) {
        st32(ebp - 4, 1);           // catchHigh (model; this function has no non-null unwind action)
        guest::materialize_catch(e, ebp - 0x24, 8);  // dispCatchObj; CatchableType size 8
        sh::sub_4034C0(ld32(ebp - 0x14), ld32(ebp - 0x24)); // handler funclet 0x4B512D
        st32(ebp - 4, 0xFFFFFFFFu); // 0x4B5139
    } else {
        throw;                      // 无匹配 handler → 继续 host 展开
    }
}
st32(ebp - 4, 0xFFFFFFFFu);         // 0x4B5123
```

* **catch 类型匹配**：`type_matches` 直接读 arena 中 guest TypeDescriptor 的装饰名（`pType` 指向的
  `??_R0...` 的 name）。本原型没有使用宿主 C++ 的 `type_info`/RTTI；因此宿主类型系统不参与匹配，
  业务自定义类型（`Command_*`、`SE_Exception`、`BadAlloc_Exception` 等）自然可表达。
* **catch 对象**：MSVC runtime 会在进入 handler 前把 thrown object 复制到帧的 `dispCatchObj`
  偏移（这里是 `ebp-0x24`，8 字节）。`materialize_catch` 做同一个复制；handler funclet 的
  `mov ecx,[ebp-0x24]` 因此拿到正确的首字段（`Command_ShowMessage_Exception` = `{char* msg, int 0x10007}`，
  见真实 throw 点 `0x455A26..0x455A4C`：`[pExceptionObject]=Buffer`、`[pExceptionObject+4]=0x10007`）。
* **`catch(...)`**：HandlerType 的 `pType == 0` 映射为 host `catch(...)`（`_WinMain` 切片，
  HandlerType `0x54aae8`）。切片测试 T13 验证了异常在 try 内被 `catch(...)` 接住、handler 体执行、try 后续不执行。
* handler 是函数 chunk 里的 funclet（`0x4B512D`、`0x4BB564`），**不是函数入口**；本原型把它们内联进函数体。
* 注意：`catch` handler 代码里的 `retn` 在 host 里不表示 guest ret，而是 funclet 返回 runtime 的续延；
  本原型用 host catch 块的正常控制流等价表达。

### 3.5 throw 站点 → `throw_guest`

真实 throw 点（例 `0x455A26..0x455A4C`）是：

```asm
push offset __TI1?AVCommand_ShowMessage_Exception@@
lea  edx, [ebp+pExceptionObject]
...
lea  eax, [ebp+Buffer]
mov  [ebp+pExceptionObject], eax
mov  [ebp+var_10C], 0x10007
push edx
call __CxxThrowException@8
```

翻译规则：`__CxxThrowException(pExceptionObject, pThrowInfo)` → `throw_guest(类型名, payload, size)`。
`throw_guest` 做两件事（替代 `_CxxThrowException` 的 guest 部分）：

1. 把 guest 异常对象复制到 arena 的 thrown-object store（`_CxxThrowException` 在 guest 也会复制；
   本原型对 `Command_ShowMessage_Exception` 8 字节、`SE_Exception` 828 字节做了这个复制）；
2. 构造 host `GuestThrow`（含类型描述 handle、对象 handle、size、catchable 类型）并 `throw`。

**它如何替代 `__CxxFrameHandler3` 的 guest 展开**：
* guest 的 `_CxxThrowException` 会 `RaiseException(0xE06D7363)` → OS SEH → 每个 guest 帧的
  `___CxxFrameHandler3`（经 fs:0 链）查 FuncInfo、按 IP/state 展开、调用 unwind funclet、匹配
  HandlerType、调用 catch handler。**我们完全不模拟这一层**。
* 改为：host `throw GuestThrow` → 宿主编译器生成的 unwind 表 → 逐帧运行 host 析构函数（`Guard*` 的
  cleanup，对应 guest unwind action）→ 遇到 host `catch`（对应 guest try/catch）时按 guest
  TypeDescriptor 名匹配 → 内联的 handler 代码。跨过没有 EH 元数据的 guest 帧时，host 帧仍正常展开
  （它可能只有普通局部，析构为空），与方案 §1.6 一致。
* rethrow（42 个 `push 0; push 0; call __CxxThrowException` 站点，本原型的 `sub_4B5090` 里未出现）应映射成
  在 host catch 上下文里的 `throw;`；未做（见 §6）。`std::exception_ptr` / `current_exception` 未做。
* 异常**对象生命周期**：本原型 thrown object 是 arena 中的副本；没有实现 `__DestructExceptionObject` /
  异常对象析构、`current_exception`/`exception_ptr` 的引用计数；业务类型 `Command_ShowMessage_Exception`、
  `SE_Exception` 在 `__CTA1` 中无拷贝构造/析构（size 8 / 828），所以本原型样本不触发；`std::bad_alloc`
  等有析构/基类列表的类型未覆盖（见 §6）。

### 3.6 `__EH_prolog3`（非标准序言）

`event::~event` 的字节（capstone）：

```text
0x4EF04C  6a 0c          push 0xC
0x4EF04E  b8 33 b6 51 00 mov eax, 0x51B633        ; handler stub
0x4EF053  e8 fe 09 00 00 call 0x4EFA56            ; __EH_prolog3
```

`__EH_prolog3`@`0x4EFA56`（33 字节，capstone）关键指令：

```text
0x4EFA56 50                push eax
0x4EFA57 64 ff 35 ...      push fs:[0]
0x4EFA5E 8d 44 24 0c       lea eax,[esp+0xC]
0x4EFA62 2b 64 24 0c       sub esp,[esp+0xC]
...
0x4EFA75 ff 75 fc          push [ebp-4]
0x4EFA78 c7 45 fc ff ff ff mov [ebp-4], -1
0x4EFA7F 8d 45 f4          lea eax,[ebp-0xC]
0x4EFA82 64 a3 00 00 00 00 mov fs:[0], eax
```

映射时保留：**状态槽 `[ebp-4]` 初始化为 -1**（由 helper 做的）、handler stub 的 FuncInfo 关联
（`0x51B633` 里 `mov eax,0x54ca0c`）、帧内槽的相对偏移（`[ebp-0x18]`、`[ebp-0x14]` 等）。
丢弃：`push fs:[0]`/`mov fs:[0]`、GS cookie、helper 的栈重排、`__EH_epilog3`（`0x4EFB2E`）。
`FuncInfo 0x54ca0c` 的 `EHFlags=1` 在本原型不影响映射结果（元数据只用于翻译期读 action）。

`Guard4EF04C` 验证了 funclet 的 `this+8` 计算：action `0x51B628` 是
`mov ecx,[ebp-0x18]; add ecx,8; jmp 0x4FAAA9`，正常路径 `0x4EF0B9..0x4EF0C0` 用
`[ebp-0x14]` 计算同样的 `this+8` 并调用同一个目标。测试确认两处参数一致（`self+8`）。
**重要限制**：`0x4FAAA9` 是 1 字节的 `nullsub_3`（`ret`），所以这个函数的 cleanup 目标实际是空操作；
本原型验证的是“prolog3 状态/帧偏移/cleanup 调用路径”而不是一个非空析构效果。

### 3.7 共享 FuncInfo / 共享 chunk

`scan_shared.py`（对 PE `.text` 的立即数引用扫描）：

```text
handler 0x513426 (sub_401100)   refs=1  0x401106
FuncInfo 0x543cd8 (sub_401100)  refs=1  0x513445
handler 0x5195d0 (sub_4B5090)   refs=1  0x4b5096
FuncInfo 0x54a87c (sub_4B5090)  refs=1  0x5195e2
handler 0x51b633 (event dtor)   refs=1  0x4ef04f
FuncInfo 0x54ca0c (event dtor)  refs=1  0x51b645
handler 0x51A5C8 (shared example) refs=21  ...
FuncInfo 0x54B59C (shared example) refs=1  0x51a5da
```

* 本原型的 4 个函数**各自**有一个 handler stub / FuncInfo，但二进制确实存在**一个 handler stub 有 21 处
  `.text` 立即数引用**（`0x51A5C8`，如 `sub_4BC840` 的 `0x4BC846`、`sub_4C4760` 的 `0x4C4766` 等；对应的
  FuncInfo `0x54B59C` 只被该 stub 引用）。这与 review r2 的“544 FuncInfo / 817 函数”一致。
* 对翻译器的影响：**元数据必须按“函数 × handler stub”处理，不能假设一函数一 FuncInfo**。
  但 host 翻译在运行期不使用 FuncInfo；共享的只是**翻译期输入**（action/HandlerType 表）和**同一个
  handler stub 的代码**。每个父函数生成自己的帧/状态/guard/内联 handler；共享的 funclet 按父函数的
  `ebp` 帧句柄重新实例化（本原型的 guard/catch 均为每个 lifted 函数单独生成）。不要把共享 handler stub
  当成一个 guest 函数入口翻译一次。
* 本原型的 `sub_401100` 样本没有共享证据：handler/FuncInfo 各只有 1 处引用。全量的“一 handler 有 21 处
  `.text` 立即数引用”说明共享必须按父函数分别生成；不要据此假设每个样本都一对一。

### 3.8 序言/GS/fs:0 的处理

* 标准序言 `push -1; push handler; mov eax, fs:0; push eax; ...; lea eax,[ebp-var_C]; mov fs:0,eax`
  → 丢弃 SEH 链操作；保留 `push -1` 的语义（状态槽 = -1）与 handler/FuncInfo 的翻译期关联。
* `__EH_prolog3*` → 保留 helper 的“状态槽=-1”语义与帧布局；丢弃 fs:0/GS/栈重排。
* GS cookie：`mov eax, ds:dword_559A68; xor eax, ebp; mov [ebp-var_10], eax` 与 handler stub 的
  `sub_4E73EB` 校验 → 丢弃（host 没有 guest 栈破坏场景；host 自己的 /GS 由宿主编译器负责）。
* 本原型的可执行测试没有真的触发 GS 失败/SEH 注册（不需要）。

---

## 4. SEH translator 桥（sub_4539B0）

### 4.1 二进制事实

* `sub_4539B0`（`0x4539B0`，20 条）：`sub esp,67Ch`；调用 `sub_453830` 从 `_EXCEPTION_POINTERS`
  复制 `EXCEPTION_RECORD`（0x14 dwords = 0x50 字节）与 `CONTEXT`（0xB3 dwords = 0x2CC 字节）到
  `ebp-0x67C` 的 828 字节缓冲区；再 `rep movsd`（0xCF dwords = 0x33C 字节）到 `ebp-0x340` 的
  `pExceptionObject`；最后 `push __TI1?AVSE_Exception@@; push pExceptionObject;
  call __CxxThrowException@8`（`0x4539D6..0x4539EF`）。
* `SE_Exception` 对象布局（由 `sub_4539A0` 返回 `this+0x50` 为 CONTEXT、`0x43EB7A` 的 catch handler
  读取 `eax+0x8C..0xC8` 等 CONTEXT 字段、以及 `0x546030` 的 ThrowInfo/`0x54605C` size=828 核验）：
  `+0x00 EXCEPTION_RECORD`，`+0x50 CONTEXT`，`+0x31C char desc[0x20]`。
  注意 `sub_453830` 只写 0x31C 字节；`sub_4539B0` 复制 0x33C，后 0x20 字节在 guest 是缓冲区尾部
  （未初始化）。本原型 arena 帧为零填充，故尾部为 0。
* translator 的安装/复位：`0x4122CE call _set_se_translator(sub_4539B0)`、`0x41389C push 0;
  call _set_se_translator(0)`（review r2，本次未重新逐条核验，仅作安装点引用）；`catch(SE_Exception)` 在
  `0x412290`/`0x429460`/`0x43E9F0` 三个业务函数。`_set_new_handler(sub_453A00)` 是另一条失败→
  `BadAlloc_Exception` 路径。

### 4.2 原型的桥形态

* `shims.cpp` 的 `set_se_translator(g32 fn)` 保存 translator handle；`dispatch_seh(code, ep)`
  通过 `guest::find_fn(0x4539B0)` 取 host 函数指针并以 `void(uint32_t, g32)` 调用。
* `lift_sub_4539B0` 与 `lift_sub_453830` 按 `.lst` 翻译：`sub_453830` 用 `guest::memcpy_g` 做两次
  `rep movsd`；`sub_4539B0` 复制到 pExceptionObject 后调用
  `guest::throw_guest(".?AVSE_Exception@@", host(ebp-0x340), 0x33C)`。
* 测试 T7 在 arena 里合成 `_EXCEPTION_POINTERS`：`EXCEPTION_RECORD`（ExceptionCode=0xC0000005、
  ExceptionAddress=0x401234）与 `CONTEXT`（Eip=0x401234、Esi=0xCAFEBABE、Esp=0x7FFF0000、
  ContextFlags=0x10007 等），调用 `dispatch_seh`；捕获 `GuestThrow` 后按 guest 类型名匹配
  `catch(SE_Exception)`，并把 catch object 复制到槽后检查上述字段全部保留。**没有触发真实硬件异常**。

### 4.3 真实 SEH → translator 的宿主侧必要条件（[待核]/设计项）

要让这条路径在真实运行中成立，宿主侧至少需要：

1. **每 guest 线程的 translator 状态**：`_set_se_translator` 是 per-thread；安装点 `0x4122CE`
   只在主循环期间有效（`0x41389C` 复位）。shim 必须按 guest 线程保存/恢复。
2. **OS SEH 的捕获点**：捕获发生在产生故障的那个 guest 线程；Windows x64 上要决定用 VEH 还是用
   宿主 `__try/__except`（MSVC）/其它机制包住进入 guest 的入口。C++ 异常（`_CxxThrowException` 的
   `RaiseException(0xE06D7363)`）**不能**走这个 translator（我们直接替换 `_CxxThrowException`，
   不走 OS 的 E06D7363 路径；guest 显式 `RaiseException(0xC0000005)`@`0x47F8A5` 则应走该桥）。
3. **guest x86 的 `_EXCEPTION_POINTERS`/`EXCEPTION_RECORD`/`CONTEXT`**：translator 原样复制
   0x50+0x2CC 字节；catch(SE_Exception) 的业务 handler 读 CONTEXT 的 Eip/Esp/Esi/Ebp 等字段
   （`0x43EB7A` 起的 handler）。宿主 x64 的 CONTEXT 不是这个布局，必须构造 guest 32 位布局，
   且其中指针是 arena 内 32 位 handle，不是 host 地址。
4. **故障点→guest CONTEXT 的映射**：哪些访存会产生 guest 故障？本原型的访存是 `base+handle` 的 arena
   访问；invalid guest handle 可能落在 arena 保留区内而不触发硬件异常，或被 `ld/st` 的边界检查 abort。
   **要让 SEH 桥真实触发，需要在访存 helper/故障边界显式检测 guest 非法访问并合成
   guest EXCEPTION_RECORD/CONTEXT**，或接受行为差异。这是方案 §1.6“非 C++ SEH”边界必须裁决的
   问题（不是“异常只在标准库”这一前提的问题，而是 host 内存访问与 guest 硬件异常之间的语义差）。
5. **异常展开**：translator 内 `throw_guest` 抛出的 host 异常必须由 host unwinder 沿 guest 帧展开到
   对应 `catch(SE_Exception)` 的 host 翻译；即故障点所在函数必须已有翻译后的 cleanup/catch 元数据。
   若故障点的 guest 代码在未翻译/仅 shim 的帧中，无法正确展开。
6. **`RaiseException` 显式路径**：`sub_47F890`@`0x47F8A5` 用 `RaiseException(0xC0000005, flags=1, 0, ...)`
   显式抛 ACCESS_VIOLATION；如果该路径可达，也应该进入同一 SEH→translator 桥（而不是直接 crash）。

结论：**SEH→C++ 桥不是 C++ EH 翻译能自动带来的**，需要专门的 host 故障捕获 + guest CONTEXT 构造 +
translator 调度；但 translator 本体、`SE_Exception` 构造、`__CxxThrowException` 替换和
`catch(SE_Exception)` 的类型/对象/字段映射已经被本原型验证可表达。

---

## 5. 测试与断言（实际输出）

源文件：`main.cpp`。13 组测试，**68 个断言全部 PASS**（`test_output.txt` 完整日志）。
每组测试都重置 shim 日志/注入配置；异常由 shim 在指定调用点注入（**不是**真实 guest throw 点，
但路径经过真实的 lifted 状态写入/清理/捕获代码）。

| 测试 | 场景 | 关键期望（实际） |
|---|---|---|
| T1 `sub_401100` 状态 1 处抛 | `sub_454800` call#1 注入 | 异常穿出；guard 依次跑 state1→0x51341b→`sub_436500`，state0→0x513410→`sub_454920`；各 1 次；D440 先于 D454 |
| T2 `sub_401100` 状态 0 处抛 | `sub_4364E0` 抛 | 只跑 state0→`sub_454920`；不跑 `sub_436500` |
| T3 `sub_401100` 早失败 | `sub_454730` 返回 0 | 返回 0；guard 不跑；显式 `sub_436500` 后 `sub_454920` 各 1 次 |
| T4 `sub_401100` 成功路径 | shim 提供 `S3AI` 头 + 0x8 字节数据 | 返回 1；GlobalFree/sub_454710/sub_4010C0 路径；显式清理各 1 次；guard 不跑 |
| T5 `sub_4B5090` typed catch | `sub_4559C0` 抛 `Command_ShowMessage_Exception` | 异常被接住；`sub_4034C0` 收到 `msg` 文本 `PROTOTYPE-MSG-EXT-INFO-0`；`sub_4B6570` 未执行 |
| T6 `sub_4B5090` 类型不匹配 | 抛 `.?AVOther_Exception@@` | 异常穿出；catch 体不执行 |
| T7 `sub_4539B0` translator | 合成 `_EXCEPTION_POINTERS` | 抛 `SE_Exception`（size 0x33C）；类型匹配；ER/CTX 字段（Eip/Esi/Esp/ContextFlags）逐项等于合成值；`catch(Command_ShowMessage_Exception)` 不匹配 |
| T8 `event::~event` 正常 | 合成链表/vtable | `sub_4EC2D9` → `vmethod0` → `vmethod8` → `nullsub_3(this+8)`；guard 不跑 |
| T9 event 异常（`sub_4EC2D9` 内） | state 0 | 异常穿出；guard 跑 state0 action 0x51b628 → `nullsub_3(this+8)`；循环体未执行 |
| T10 event 异常（`vmethod8` 内） | state 0 | 两个虚拟调用都已发生；guard cleanup；`nullsub_3` 1 次 |
| T11 event `vmethod0` 返回 0 | 正常 | 第二个链表循环不执行；`nullsub_3` 1 次 |
| T12 `_WinMain` catch(...) 切片正常 | state 4 try | 虚拟调用→CloseHandle→Sleep→OutputDebugStringA("delete Command")；catch 不跑 |
| T13 `_WinMain` catch(...) 切片异常 | state 4 try 中抛 | `catch(...)` 接住；OutputDebugStringA("delete failed Command")；CloseHandle/Sleep 未执行 |

关键日志摘录（来自 `test_output.txt`）：

```text
T1 ...
    [4]   throw_guest(.?AVProtoInjected_Exception@@) from sub_454800 call#1
    [5] guard[FI=0x543cd8] state=1 action=0x51341b -> sub_436500
    [6] sub_436500(self=0x10240)
    [7] guard[FI=0x543cd8] state=0 action=0x513410 -> sub_454920
    [8] sub_454920(self=0x1022c)

T5 ...
    [0] sub_4559C0(self=0x22220000, arg=0x33330000, arglist=0x1, out=0x45f64)
    [1]   throw_guest(.?AVCommand_ShowMessage_Exception@@) from sub_4559C0 (real throw site 0x455A4C)
    [2] sub_4034C0(self=0x45b20, msg=0x45f80 text='PROTOTYPE-MSG-EXT-INFO-0')

T7 ...
    [0] _set_se_translator(fn=0x4539b0)
    [1] dispatch_seh(code=0xc0000005, ep=0x467ac) -> translator 0x4539b0

T9 ...
    [0] sub_4EC2D9(obj=0x47568)
    [1]   throw_guest(.?AVProtoInjected_Exception@@) from sub_4EC2D9 (state=0)
    [2] guard[FI=0x54ca0c] state=0 action=0x51b628 -> nullsub_3([ebp-0x18]+8)
    [3] nullsub_3(obj=0x47568)

T13 ...
    [1] winmain_vmethod(self=0x47a74, arg=0x1)
    [2]   throw_guest(.?AVProtoInjected_Exception@@) from [edx] at 0x4BB530 (state=4)
    [3] OutputDebugStringA('delete failed Command
```

断言为什么会在语义错误时失败（例）：
* 若 UnwindMap 的 state→action 映射写反（state1 写 `sub_454920`），T1 的 order/计数断言红；
* 若 guard 不管 state 直接跑两个 cleanup，T2 的 `sub_436500` 计数=0 断言红；
* 若 handler 不匹配类型，T5 的 `sub_4034C0` 计数和文本断言红，或 T6 的“穿出类型”红；
* 若 catch 对象未按 dispCatchObj 复制，T5 的 `msg` 文本断言红；
* 若 translator 直接把 host 指针/字段偏移搞错，T7 的 ER/CTX 字段断言红；
* 若 event 的 unwind 不读 `[ebp-0x18]` 而误用 `[ebp-0x14]` 或常量，T9 的 `nullsub_3(obj=self+8)` 断言红。

---

## 6. 未覆盖 / 限制（显式）

1. **所有 shim 都不是翻译结果**：`sub_401100` 的 callee（文件读写、`sub_4364E0`/`sub_436500`、GlobalAlloc 等）、
   `sub_4B5090` 的 callee、`event` 的虚拟方法、`_WinMain` 的 Win32 API 都是 host 桩。真正的 guest
   函数体、参数/返回的 guest 调用约定（`ret n`、thiscall 的 this 形态）没有在本原型实现。
2. **`sub_4EF04C` 的 cleanup 目标是 `nullsub_3`（1 字节 `ret`）**：本原型只验证了 unwind 路径会调用它
   并传入正确的 `this+8`，不能证明非空析构函数的语义。
3. **同帧 cleanup + catch 的组合未测**：`sub_401100` 是 cleanup-only（guard 在**离开函数**时跑），
   `sub_4B5090` 是有 catch 但 unwind action 全 0 的函数，`_WinMain` 切片是 catch(...) 但没带 cleanup guard。
   真实函数（如 `_WinMain` 整体）既有多个 try 区/cleanup 又有 catch；当异常在函数内被 catch 时，
   运行期只 unwind 到 try 状态（**不**离开函数），因此需要 per-try-scope 的 host 对象/guard 来表示
   “catch 之前要做的 cleanup”，而不能只靠函数级 guard。本原型没有做这个组合的完整验证。
4. **`nIPMapEntries=0` 的 try 区域恢复是手工的**：`sub_4B5090` 的 `try` 范围和 `_WinMain` 切片的
   `state 4` try 范围是人工对照 `.lst` 的 state 写/跳转得到的；没有做通用 CFG+状态机恢复。
   `TryBlockMap` 只给状态/HandlerType，没有 IP 范围。
5. **基类/多重继承/虚基的 catch 匹配未测**：本原型只匹配 thrown TypeDescriptor 本身（
   `CatchableTypeArray` 计数 1）。真实 `std::bad_alloc` 的 CTA 有 2 项（含 `std::exception`）、
   `Command_*` 等业务类型也可能有基类；需要按 CTA 匹配 + `mdisp/pdisp/vdisp` 调整
   （本原型 `Command_ShowMessage_Exception` 的 mdisp=0, pdisp=-1, vdisp=0，未做调整）。
6. **catch 的对象大小/按引用/指针/const/volatile、异常对象析构** 未测。`HandlerType.adjectives`、
   `__DestructExceptionObject`、`std::exception_ptr`/`current_exception`/`make_exception_ptr`/
   `rethrow_exception`/`nested_exception` 未实现。
7. **rethrow（`__CxxThrowException(0,0)` 42 个站点）** 未在原型的真实 throw 点测试；设计上映射为
   host `throw;`，但需要在重构后的 catch 上下文里生成。
8. **动态 alloca / `__alloca_probe_16`** 未做（见 §7）：本原型只丢弃了 `sub_401100` 的固定 `__alloca_probe`。
9. **真实 SEH 故障** 未触发；`RaiseException(0xC0000005)` 路径未做；`_set_se_translator` 的多线程/复位
   时机只通过桩记录，未做 per-thread 生命周期验证。
10. **`_WinMain` 只是切片**：只含 `0x4BB51C..0x4BB56E` 的 try/catch 区域；`0x4BB520` 之前的初始化、
    `0x4BB56F` 之后的清理/退出路径、其他 try 区（state 0..3、5）均未翻译；`CloseHandle`/`Sleep`/
    `OutputDebugStringA`/虚拟调用是桩。
11. **没有做多线程下异常/TLS 的测试**：异常对象/`_set_se_translator` 是 per-thread 的；本原型单线程。
12. **`__CxxFrameHandler3` 的语义没有逐指令模拟**：本原型依赖 host unwinder + 状态槽；对
    `__FrameUnwindToState`、`CallCatchBlock`、`CatchIt`、`__BuildCatchObject` 等 CRT 函数没有做等价验证。
13. **`sub_401100` 的大帧物化**：本原型用 0xD480 字节 arena 帧 + 整个 guest 帧；没有测试方案 §1.3 的
    更激进 SSA 化（只物化取址/EH 访问的槽）在解析循环上的等价性。
14. **`sub_401100` 的 catch/异常类型**：本函数本身 cleanup-only，测试中注入的异常类型是
    `.?AVProtoInjected_Exception@@`（测试用 `throw_guest`），不是从真实 guest throw 点来的。
15. **真实的 `catch(SE_Exception)` handler 没有翻译**：`0x43EB7A` 等业务 handler 读取 CONTEXT 字段并
    格式化日文错误文本、再抛 `Draw_ReadBMP_Exception`；T7 只验证了 translator 产出对象、类型匹配、
    `materialize_catch` 和 CONTEXT 字段布局，用与 HandlerType 相同的 `type_matches` 模拟 catch 站点。

---

## 7. 方案问题 / 反证

### 7.1 需要细化/明确的点（不改变总体策略）

1. **§1.6 “异常只在标准库/固定模式”**：必须改写为支持业务自定义异常、typed catch、catch(...)、rethrow
   （review r2 已给 817/544、146 HandlerType、94 catch-all、173/246 业务 throw 等读数）。本原型用
   `Command_ShowMessage_Exception` 与 `SE_Exception` 验证了类型名匹配和 catch 对象可表达。
2. **EH 状态/区域的机械恢复**：`nIPMapEntries=0`（review r2 读数 544/544；本原型 4 个样本复核均为 0）意味着 TryBlockMap
   的 try/catch 区域没有 IP 范围。翻译器必须机械地：
   * 定位状态槽（标准序言 `push -1`、`__EH_prolog3` 的 `push [ebp-4]; mov [ebp-4],-1`；本原型都在 `ebp-4`）；
   * 在 CFG 上识别状态写入（`mov [ebp-4], imm` / `mov byte ptr [ebp-4], imm` / `or ... -1`）并按
     `tryLow/tryHigh/catchHigh` 恢复 try 区域与外层 cleanup 区域；
   * 处理 `nIPMapEntries>0` 的其它编译器版本（本二进制 0，但作为边界）。
   原型是手工映射，未提供通用算法。
3. **同帧 cleanup+catch 的 host 形态**：方案说“cleanup 来源是 guest 元数据/unwind funclet；映射到 host
   清理路径”。需要明确：函数级 state-guard 只能覆盖“异常离开本帧”；被本帧 catch 的异常需要
   try 作用域内的 host 对象/scope-guard（或显式在 catch 前跑 unwind-to-try-state）。`_WinMain` 切片
   未覆盖该组合。§1.6 应把这一区分写成规则。
4. **EH 访问的帧槽必须物化**：cleanup/handler funclet 按 `[ebp+off]` 访问对象（例如
   `0x513410: lea ecx,[ebp-0xD454]`、`0x51B628: mov ecx,[ebp-0x18]+8`），所以“只有取址局部才物化”
   不够；EH 元数据/catch 对象槽（dispCatchObj）/cleanup 目标对象也要物化。原型采用整帧物化绕开，
   但方案应把物化条件写成 r1 F8 建议的并集（取址 ∪ EH ∪ varargs/alloca ∪ sret/返回值槽）。
5. **`__EH_prolog3*` 序言**：110 个函数使用；翻译器需识别 helper 序言、`push frameSize; mov eax,
   handler; call __EH_prolog3*`（及 `_GS`/`_catch` 变体）和它设置的帧/状态布局；不能只匹配标准
   `push -1; push handler; fs:0`。本原型覆盖了 `__EH_prolog3`（`event::~event`）。
6. **共享 FuncInfo/chunk**：544 FuncInfo / 817 函数；handler stub 可被多个函数 push（本原型核到
   `0x51A5C8` 有 21 处 `.text` 立即数引用）。生成期必须按父函数分别生成 guard/handler 代码；共享元数据只是
   输入表，不是“一个 guest 函数”的实现。勿把 handler stub/funclet 当作独立入口翻译。
7. **SEH→C++ 桥**：除 review r2 的边界外，本原型显式列出真实运行所需的宿主侧条件（§4.3）：
   per-thread translator、OS SEH 捕获、guest x86 `_EXCEPTION_POINTERS`/CONTEXT 构造、
   guest 故障点映射、显式 `RaiseException` 路径、跨帧 host 展开。特别地，**guest 内存访问被翻译为
   arena 访存后不会自然产生 guest 硬件异常**；需要决定是否在访存 helper 中产生 guest 故障。
   这不是“不要 host unwinder”，而是需要新增故障源/桥的机制（可归 A 细化，若要完全保持 SE_Exception
   可观察行为则不可省）。
8. **动态 alloca**：本原型的 `sub_401100` 只用固定大帧探测；但全量扫描发现存在真动态 alloca（见 7.2）。
   方案 §1.3 的“alloca/VLA 需机械识别/单独评估”应具体化为：固定栈探测（`mov eax, const;
   call __alloca_probe`）可丢；动态 `__alloca_probe_16` 需要 guest 栈/blob 的动态分配与 guest-visible
   handle 表示，或按不可支持边界 abort。未做原型的 dynamic alloca 测试。
9. **宿主异常与 guest 异常的隔离**：本原型让 shim 只抛 `GuestThrow`；host `catch(...)` 直接映射为
   guest catch(...) 会吞掉宿主异常（如 shim 里的 `std::bad_alloc`）。方案需要规定 shim 的异常契约
   （不抛/转换/noexcept），或 host catch(...) 翻译成只捕获 GuestThrow 的“catch-all”。本原型未覆盖。
10. **catch 匹配的完整语义**：按 `ThrowInfo->CatchableTypeArray`（基类）、`HandlerType.adjectives`、
    `dispCatchObj`、对象大小、指针/引用/const/volatile 需要规则；本原型只覆盖 by-value、CTA 计数 1 的
    两种类型。`__ExceptionPtr`/`std::exception_ptr` 本二进制只有定义/无业务调用证据（review r2），
    但仍应登记为边界。

### 7.2 可能影响策略的反证？（本次没发现）

* 没有出现需要回到“模拟 guest x86 EH/unwind”或“逐帧续接/BAIL”的反证。host C++ 的 try/catch + RAII
  + host unwinder 能承担逐帧展开、cleanup 和 catch 分发；guest 元数据在翻译期可读。
* 没有出现“异常无法用 host C++ 表达”的业务模式（本原型覆盖了 typed catch、catch(...)、
  cleanup-only、__EH_prolog3、SEH translator 的 throw 构造）。
* 但两个**前提级事实**需要方案文本更新（review r2 已提出，本原型再次验证）：
  (a) 异常并非只在标准库，业务异常/retthrow/catch(...) 是主线；
  (b) `_set_se_translator` + `SE_Exception` 是显式 OS SEH→C++ 路径，不能按“除 Quit 外 crash”处理
  （Quit 路径本身是 C++ catch(...)，WndProc 无 EH）。
* **动态 alloca 是新增的反证候选（针对 §1.3 的“alloca 可识别/少”假设）**：`scan_alloca2.py`
  显示 10 个 `__alloca_probe` 全是 `mov eax, imm` 的固定帧探测，而 29 个 `__alloca_probe_16`
  的 eax 是计算值（如 `mov eax, esi`、`lea eax, ds:0[edi*4]`、`mov eax,[ebp+Size]`）。这些站点在
  `0x4D9B28..0x4E3F28` 区间，涉及 `sub_4D9AC0`（.c 提示调用 alloca/qsort/malloc/free）和 `sub_4E2130`
  （935 行 `.lst`）等函数。它们是**真实的动态栈分配**，不是栈探测。方案需要在 §1.3/§3.2 给出
  明确的 lowering 或不可支持边界；若无法用 host C++ 表达，会影响这些函数的可达性。
  （本原型没有翻译/测试这些函数；仅静态扫描 + `.lst` 证据。）

### 7.3 关键读数（可复跑）

```bash
# 函数与元数据（只读）
node tools/disasm-fn.mjs show 0x401100
node tools/disasm.mjs --at --ea 0x401100 --lines 30
node tools/disasm.mjs --at --ea 0x513410 --lines 70          # unwind funclet + handler stub
node tools/disasm.mjs --at --ea 0x543cd8 --bytes 64          # FuncInfo
node tools/disasm.mjs --at --ea 0x543cc8 --bytes 32          # UnwindMap

node tools/disasm.mjs --at --ea 0x4B5090 --lines 120
node tools/disasm.mjs --at --ea 0x54a87c --bytes 96
node tools/disasm.mjs --at --ea 0x54a848 --lines 10          # HandlerType
node tools/disasm.mjs --at --ea 0x54a868 --bytes 64          # TryBlockMap

node tools/disasm.mjs --at --ea 0x4539B0 --lines 40
node tools/disasm.mjs --at --ea 0x453830 --lines 30
node tools/disasm.mjs --at --ea 0x546030 --lines 12          # ThrowInfo / CTA / size 828

node tools/disasm.mjs --at --ea 0x4BB51C --lines 45
node tools/disasm.mjs --at --ea 0x4BB564 --lines 14

# capstone / 共享 / alloca / RTTI 名（只读输入）
python docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/scan_refs.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
python docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/scan_shared.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
python docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/scan_alloca2.py
python docs/05-redesign/2026-12-17-lift-plan-audit/prototype/eh-seh/scan_names.py corpus/assets/age/AGE.EXE__dumped.sectfix.EXE
```

关键读数（本机 2026-12-17）：

* `0x401100`: `0xD450` 帧；`__alloca_probe`@`0x401116`；FuncInfo maxState=2、nTry=0、nIP=0；
  unwind 0x543cc8 = `{(-1,0x513410),(0,0x51341b)}`；handler stub 0x513426 引用 FuncInfo 0x543cd8；
  handler stub/FuncInfo 各被 1 处引用。
* `0x4B5090`: FuncInfo maxState=2、nTry=1、nIP=0；TryBlockMap `(tryLow=0,tryHigh=0,catchHigh=1,nCatches=1)`；
  HandlerType pType = `??_R0?AVCommand_ShowMessage_Exception@@@8`、dispCatchObj=-36、
  handler=0x4B512D；UnwindMap 两条 action 均 0。
* `0x4539B0`: `__TI1?AVSE_Exception@@` 的 CatchableType size=828（`0x54605C`）；TypeDescriptor 名
  `. ?AVSE_Exception@@` 在 VA `0x5503D0`。
* `0x4EF04C`: 127 字节；`__EH_prolog3`@`0x4EFA56`；FuncInfo `0x54ca0c` maxState=1、nTry=0、nIP=0、
  EHFlags=1；UnwindMap `0x54ca04` = `{(-1,0x51B628)}`；action 0x51B628 → `nullsub_3`@`0x4FAAA9`。
* 共享例：handler `0x51A5C8` 有 21 处 `.text` 引用（`0x4BC846`、`0x4C4766` 等），FuncInfo `0x54B59C`
  被 handler 自身 `0x51A5DA` 引用一次。
* alloca：10 个 `__alloca_probe`（全为 `mov eax, imm` 固定帧探测）+ 29 个 `__alloca_probe_16`
  （全为计算值；0x4D9B28..0x4E3F28）；`sub_401100` 属于前者。
* 测试：`eh_proto.exe` exit 0，68 passed / 0 failed。

---

## 8. 文件清单（本目录）

| 文件 | 作用 |
|---|---|
| `guest_rt.h/.cpp` | 4G arena、`g32` handle、ld/st、memcpy/strcmp、TypeDescriptor/`GuestThrow`/`throw_guest`、函数表 |
| `shims.h/.cpp` | callee host 桩 + 日志 + 注入配置；`_set_se_translator`/`dispatch_seh`；`_WinMain` 切片桩 |
| `lifted.h` | lifted host 函数声明 |
| `lift_401100.cpp` | `sub_401100` 全文翻译 + `Guard401100` |
| `lift_4B5090.cpp` | `sub_4B5090` 全文翻译 + typed catch |
| `lift_4539B0.cpp` | `sub_453830` + `sub_4539B0`（SEH translator） |
| `lift_4EF04C.cpp` | `Concurrency::event::~event`（`__EH_prolog3`，127B capstone） |
| `lift_winmain_slice.cpp` | `_WinMain` catch(...) **切片**（0x4BB51C..0x4BB56E） |
| `main.cpp` | 13 组测试（68 断言） |
| `build.ps1` / `run.ps1` | 编译/运行脚本 |
| `scan_refs.py` | FuncInfo/立即数引用扫描 + capstone 反汇编 0x4EF04C/0x51B628/0x4EFA56/0x4EFB2E |
| `scan_shared.py` | handler/FuncInfo 共享引用计数 |
| `scan_alloca.py` / `scan_alloca2.py` | alloca 站点上下文/分类 |
| `scan_names.py` | RTTI TypeDescriptor 名字符串定位 |
| `evidence_scan_refs.txt` / `evidence_scan_shared.txt` / `evidence_alloca.txt` / `test_output.txt` | 保存的读数 |
| `eh_proto.exe` / `eh_proto.pdb` | 构建产物（可删除后由 `build.ps1` 重建） |

## 9. 复跑

```powershell
cd E:\Projects\amayui-re\docs\05-redesign\2026-12-17-lift-plan-audit\prototype\eh-seh
.\build.ps1
.\run.ps1
# 或： .\eh_proto.exe   （退出码 0；末行 "=== summary: 68 passed, 0 failed ==="）
```
