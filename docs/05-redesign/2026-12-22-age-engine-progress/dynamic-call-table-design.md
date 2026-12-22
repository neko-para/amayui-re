# GetProcAddress + 固定 ABI 查表调用（`rt::resolve_fn<Fn>`）设计与取证

- 日期：2026-12-22
- 范围：`apps/age-engine`（只读核查；未修改任何仓库跟踪文件，未运行 `cmake --build`）
- 本文件为设计报告，落在 `.tmp/age-codegen/`，不是实现补丁。

## 0. 口径更新（按 lead 最新架构）

**废除 `rt::call_indirect<Fn>(target, args...)` 黑盒包装。** 所有“运行期才拿到函数地址”的调用
（`GetProcAddress` 返回的动态 shim 索引地址，或 PE `.text` 中的 guest 函数 EA）统一改为：

```cpp
// 生成代码形状（lower.cpp 发射）
eax = rt::resolve_fn<std::uint32_t(std::uint32_t /*ecx*/, std::uint32_t /*arg0*/)>(
          target_expr)(ecx, p0);
```

- `rt::resolve_fn<Fn>(std::uint32_t target)` 返回 **`Fn*`**（强类型 host 函数指针）。
- 查表、范围判定、ABI 签名 tag 校验、`reinterpret_cast<Fn*>`（从表里的 `std::uintptr_t` 地址）
  全部封装在 `rt::resolve_fn<Fn>` 内部；生成代码里不出现 cast、不出现参数转发模板。
- 调用点直接写 `rt::resolve_fn<Fn>(target)(args...)`；不匹配或未知目标：打印诊断 + `std::abort()`
  （fail-closed，**不要用可被 `NDEBUG` 编掉的 `assert`**，用自定义 runtime check/abort）。
- 两类目标的 host ABI 都统一为“扁平 C++ 函数类型 `Fn`”：
  - **动态 shim**（`[kDynamicShimBase, kDynamicShimEnd)`）：表项指向一个生成出来的扁平
    boundary wrapper（`R(uint32_t × N)`，内部 `current_thread()` + 调语义层）；`resolve_fn`
    校验 `(arity, ret, arg tags)` 后返回 wrapper 的指针，生成代码直接调用它。
  - **静态 guest 函数**（PE `.text` 中的 EA）：表项指向 `&guest_fn_XXXXXXXX`，其原型天然就是
    `Fn`（生成器已按 ABI 解析生成 `uint32_t / uint64_t / double` 参数与返回类型）；
    `resolve_fn` 校验签名 tag 后返回该函数指针。

这样生成代码把“取地址”和“调用”拆开但都在一个表达式里，语义透明；运行期没有 FFI、没有汇编、
没有运行期 trampoline，也没有额外的参数拆包/转发层。

---

## 1. 只读取证摘要（现状事实）

### 1.1 当前地址布局（`apps/age-engine/src/runtime/address_layout.h`）

| 区间 | 用途 |
|---|---|
| `0x00400000 .. 0x10000000` | PE image（`AGE.EXE`，实际 SizeOfImage `0x001C4000`，到 `0x005C4000`） |
| `0x10000000 .. 0x70000000` | 动态窗口：GuestHeap（`0x10000000` 起 256 MiB）+ `virtual_alloc(hint=0)` |
| `0x7E000000 .. 0x7E800000` | 主线程 arena host stack（`kHostStackHint` 起） |
| `0x7FF00000 .. 0x7FFE0000` | 系统页区（GS `0x7FFDC000`、TLS array `0x7FFDD000`、TEB `0x7FFDE000`、PEB `0x7FFDF000`） |
| `0x7FFE0000 .. 0x80000000` | **空闲**（本次规划给动态 shim 句柄） |

`address_layout.h` 末尾已有递增的 `static_assert` 链，新段接在其后即可。

### 1.2 现有 `call_indirect` 占位

- `apps/age-engine/src/runtime/age_engine_generated_runtime.hpp:191-197`：
  模板 `call_indirect` 目前直接 `generated_runtime_abort("call_indirect is not implemented", target)`。
- `apps/age-engine/src/codegen/emit/render.cpp:214-226`：
  非 runtime 分支的 `support.hpp` 发射了同名空 stub 模板（仅用于 `-fsyntax-only` / 发射守卫编译）。
- `apps/age-engine/src/codegen/emit/lower.cpp:9025` 与 `9414`：两处发射 `rt::call_indirect<...>`：
  1. `emit_indirect_call()` 普通间接调用；
  2. `emit_direct_call()/tail` 路径中 `jmp [slot]` 经 IAT 槽的间接尾调用场景。

### 1.3 生成物读数（`generated/` 是脚本产物）

- `generated/indirect_calls.tsv`：4,436 行；状态分布 `auto_inferred=3895`、
  `manual_ambiguous=324`、`manual_unsupported=217`。
- 生成代码 `functions_*.cpp` 中共有 **2,281** 个 `rt::call_indirect` 调用点，返回类型全部为
  `std::uint32_t`；参数类型目前全部为 `std::uint32_t`。目标形态：
  `reg:edx=1058`、`reg:eax=898`、`rt::rd32(...)` 内存读=208、`reg:ecx=104`、其余少量。
- `generated/functions.hpp`：**5,550** 个 `guest_fn_*` 原型/定义（一一对应）：
  返回 `std::uint32_t` 5510、`double` 34、`std::uint64_t` 6；参数类型
  `std::uint32_t` 11666、`std::uint64_t` 34、`double` 2；最大 arity 18；266 个函数体是
  `"whole_function"` manual trap（仍应进入静态表，调用它们会按设计响亮 abort）。
- 56 条 `indirect_calls.tsv` 行解析出的目标为 `KERNEL32.dll!GetProcAddress`
  （`slot=0x0051D2C8`）；其中 25 条当前是 manual（多为 CRT Concurrency/UMS 不可达路径或
  `__mtinit` 的第一处）。
- `apps/age-engine/src/codegen/emit/render.cpp:41-91`：`signature_params()` 已按
  ecx→edx→eax→ebx→esi→edi→stack args（u32/u64 按宽度）→st0 的顺序渲染原型，可直接作为
  静态表签名 tag 的生成来源。

### 1.4 `__mtinit`（`0x004F0CE5`）实际机器码（ndisasm 32-bit）

```asm
004F0CE5  mov edi,edi
004F0CE7  push edi                     ; save push
...
004F0D02  push esi                     ; save push（块 0x4F0D02 头）
004F0D03  mov esi,[0x51d2c8]           ; GetProcAddress IAT
004F0D09  push 0x5303ec                ; "FlsAlloc"
004F0D0E  push edi                     ; hModule
004F0D0F  call esi                     ; GetProcAddress(edi,"FlsAlloc")
...
004F0D1C  call esi                     ; FlsGetValue
004F0D29  call esi                     ; FlsSetValue
004F0D36  call esi                     ; FlsFree
...
004F0DAB  call 0x4ee0fd                ; __init_pointers
004F0DB6  mov esi,[0x51d264]           ; EncodePointer IAT
004F0DBC..004F0DE3 call esi (x4)       ; EncodePointer(4 个函数指针)
...
004F0DF3  mov edi,[0x51d260]           ; DecodePointer IAT
004F0DF9  push 0x4f0b48                ; ← 外层调用的实参（给 FlsAlloc 的 callback）
004F0DFE  push dword [0x55e464]        ; ← DecodePointer 自己的实参（encoded FlsAlloc）
004F0E04  call edi                     ; DecodePointer(...) -> eax
004F0E06  call eax                     ; FlsAlloc(0x4f0b48)（会写入 [0x55a230]）
...
004F0E26  push esi                     ; ← 外层 FlsSetValue 的 arg1
004F0E27  push dword [0x55a230]        ; ← 外层 FlsSetValue 的 arg0
004F0E2D  push dword [0x55e46c]        ; ← DecodePointer 自己的实参（encoded FlsSetValue）
004F0E33  call edi                     ; DecodePointer(...) -> eax
004F0E35  call eax                     ; FlsSetValue(index, esi)
004F0E37  test eax,eax
...
```

关键结构：**MSVC 把外层间接调用的实参先 push，再 push `DecodePointer` 的实参并调用
`DecodePointer`，返回后 `call eax` 调用被解码出的函数指针**。`DecodePointer` 是 `__stdcall`
（1 槽，自身 `ret 4`），它只弹掉自己的实参；下面预置的外层实参跨这次调用留在“pending”里。

### 1.5 生成代码 / tsv 对应读数

- `generated/functions_13.cpp:28229-28264`（`guest_fn_004F0CE5`）：
  - `0x4F0D0F`：`rt::manual_trap(..., "call", "indirect_target_args_mismatch")`；
    后续 `0x4F0D1C/29/36` 反而成功发射为 `rt::shim_GetProcAddress(...)`。
  - `0x4F0E04`：`rt::manual_trap(..., "call", "indirect_target_args_mismatch")`。
  - `0x4F0E06`：`rt::manual_trap(..., "call", "indirect_target_ambiguous")`。
  - `0x4F0E33`：`indirect_target_args_mismatch`；`0x4F0E35`：`indirect_target_ambiguous`。
- `generated/incompatible.tsv:3416-3420`：

  ```text
  0x004F0CE5 __mtinit 0x004F0D0F indirect_call ... indirect_target_args_mismatch
      target_slot=0x0051D2C8; target stack slots=2 pending=3
  0x004F0CE5 __mtinit 0x004F0E04 indirect_call ... indirect_target_args_mismatch
      target_slot=0x0051D260; target stack slots=1 pending=2
  0x004F0CE5 __mtinit 0x004F0E06 indirect_call ... indirect_target_ambiguous
      target register eax inherited (no same-block write); ecx inherited from entry (never written)
  0x004F0CE5 __mtinit 0x004F0E33 indirect_call ... indirect_target_args_mismatch
      target_slot=0x0051D260; target stack slots=1 pending=3
  0x004F0CE5 __mtinit 0x004F0E35 indirect_call ... indirect_target_ambiguous
      target register eax inherited (no same-block write)
  ```

- `generated/manual.tsv:21092-21101`：
  - `0x4F0D0F`：`pending_push=0x004F0D02,0x004F0D09,0x004F0D0E`（`0x4F0D02` 是 `push esi` 保存 push）。
  - `0x4F0E04`：`pending_push=0x004F0DF9,0x004F0DFE`。
  - `0x4F0E33`：`pending_push=0x004F0E26,0x004F0E27,0x004F0E2D`。
- `abi/import-contracts.tsv`：`0x0051D260 DecodePointer __stdcall stack_slots=1`；
  `0x0051D2C8 GetProcAddress __stdcall stack_slots=2`；`0x0051D264 EncodePointer stack_slots=1`。

### 1.6 当前动态 API 的实现状态

- `shim/generated/manifest.tsv` 的 310 个静态导入里有 `GetProcAddress`、`EncodePointer`、
  `DecodePointer`、`TlsAlloc/TlsGetValue/TlsSetValue/TlsFree`，但
  `shim/contracts/implemented.tsv` 目前**没有**它们（仍是 loud-trap stub）。
- `FlsAlloc/FlsGetValue/FlsSetValue/FlsFree` **不在** PE 导入表里，因此不在
  `import-contracts.tsv` / `manifest.tsv` / `win32_shims.hpp`；它们只能经
  `GetProcAddress` 动态拿到。
- `src/runtime/win32/kernel32.cpp:434-480` 的 `kLoadedModules` 只有 18 个静态导入模块
  （ntdll/kernel32/advapi32/.../ole32）；`module_handle_for()` 返回
  `0x7F000000 + index*0x10000` 的假句柄，`GetModuleHandleW/A` 已实现，但 `GetProcAddress`
  只有声明没有实现。

---

## 2. `address_layout.h` 规划

在 `namespace age::runtime::layout` 中新增（放在 `kSystemRegionEnd` 之后、`static_assert` 链之前）：

```cpp
// Dynamic GetProcAddress shim handles: one opaque code-pointer-shaped value per
// registered dynamic export.  These addresses are never dereferenced as guest
// memory; they are decoded back to a table index by rt::resolve_fn<Fn>.
inline constexpr std::uint32_t kDynamicShimBase = 0x7FFE0000u;
inline constexpr std::uint32_t kDynamicShimStride = 16u;   // must be power of two
inline constexpr std::uint32_t kDynamicShimCapacity = 0x2000u;  // 8192 exports
inline constexpr std::uint32_t kDynamicShimEnd =
    kDynamicShimBase + kDynamicShimCapacity * kDynamicShimStride;  // 0x80000000

static_assert(kSystemRegionEnd <= kDynamicShimBase);
static_assert(kDynamicShimEnd <= 0x80000000u);  // 不越过 32 位用户空间，也不碰 [0x80000000,0xFFFFFFFF]
static_assert((kDynamicShimStride & (kDynamicShimStride - 1u)) == 0u);
static_assert((kDynamicShimBase & (kDynamicShimStride - 1u)) == 0u);
```

不重叠证明：

- `[0x7E000000,0x7E800000)`（host stack）、`[0x7F000000, ~0x7F120000)`（现有模块假句柄，
  18 × 0x10000；即使扩到 `<254` 个模块仍在 `0x7FFE0000` 以下）、`[0x7FF00000,0x7FFE0000)`
  （系统页）均在下界之前。
- 新段 `[0x7FFE0000,0x80000000)` 与上述所有段及 image/dynamic window 不相交；它也不与
  `kSystemRegionEnd` 的页面重合（半开区间 `[kSystemRegionBase, kSystemRegionEnd)`）。
- 上限 `0x80000000` 是 32 位用户空间常见的下半区边界，`0x80000000..0xFFFFFFFF` 继续保留
  给未来内核/高地址用途。`stride=16` 使低 4 位必须为 0：`resolve_fn` 可用
  `(target - base) & (stride-1)` 先检测损坏/未对齐句柄，再右移 4 位得到 O(1) 索引。
- 容量 8192 个动态导出 > 当前全量动态查询（约 40 个）数量级；若以后要 32768 个，可把
  stride 改成 4（`capacity=0x8000`），索引公式不变，只有移位不同。

---

## 3. 动态 shim 注册表与 `GetProcAddress`

### 3.1 表项结构（`src/runtime/dynamic_dispatch.h`）

```cpp
namespace age::runtime::dynamic_dispatch {

enum class RetTag : std::uint8_t { Void = 0, U32 = 1, U64 = 2, Double = 3 };
enum class ArgTag : std::uint8_t { U32 = 1, U64 = 2, Double = 3 };
using SignatureTag = std::uint64_t;

struct DynamicShimEntry {
    const char*   module_key;   // 归一化小写、无 .dll： "kernel32" / "user32" / ...
    const char*   export_name;  // 与 GetProcAddress 逐字节一致的导出名
    std::uint8_t  arity;        // 扁平 32-bit 实参个数（= x86 栈槽数，<= 63）
    RetTag        ret;          // 扁平 boundary wrapper 的返回类型 tag
    std::uintptr_t fn_addr;     // 指向扁平 boundary wrapper，类型为 Fn = R(uint32_t × arity)
    SignatureTag  signature;    // make_signature_tag(ret, {U32 × arity})；也可含非 u32 参数
};
```

- **O(1) 索引**：`index = (target - kDynamicShimBase) >> 4`，直接 `kDynamicShimEntries[index]`。
- **确定性**：生成器按 `(module_key 字节序, export_name 字节序)` 排序并去重；索引即排序位置，
  同一构建内 `GetProcAddress` 多次查询同一导出永远返回同一地址。
- 当前 WinAPI 的扁平 ABI 都是 `std::uint32_t(uint32_t × N)`（`win32_shims.hpp` 的所有
  `shim_*` 包装都如此，包括原本返回 `void` 的 API 也返回 `uint32_t`）；个别未来 API 若
  需要 `void` / `u64` / `double` 返回，按 `RetTag` 生成对应 boundary wrapper 并在表里写明。
- 64 位按值栈参数在现有契约里本来就按两个 32-bit 槽展开（见
  `gen_win32_shims.py` 的 `SetFilePointerEx` 注释：`HANDLE, dist_lo, dist_hi, lpNew, dwMethod`
  = 5 个 `uint32_t`），所以 `aria = contract.stack_slots`、每个参数 tag = `U32`。

### 3.2 `GetProcAddress` 语义（`src/runtime/win32/kernel32.cpp`）

```cpp
std::uint32_t GetProcAddress(ThreadCtx& thread, std::uint32_t hModule,
                             std::uint32_t lpProcName) {
    // 1) hModule -> 归一化模块 key；不认得/主模块无导出 => 0 + 127
    const std::string key = module_key_for_handle(hModule);
    if (key.empty()) {
        thread.last_error = 127u;  // ERROR_PROC_NOT_FOUND
        return 0u;
    }
    // 2) lpProcName < 0x10000 = MAKEINTRESOURCE 序号；动态表只按键名登记
    std::string name;
    if (lpProcName < 0x10000u) {
        name = "#" + std::to_string(lpProcName);  // 表里无 ordinal 条目 => 127
    } else {
        if (lpProcName == 0u ||
            !read_guest_ansi_string(thread, lpProcName, &name)) {
            thread.last_error = 127u;
            return 0u;
        }
    }
    // 3) 二分之查找动态导出表（大小写敏感）；命中返回句柄地址，未命中 0 + 127
    const std::uint32_t index =
        ::age::runtime::dynamic_dispatch::find_dynamic_export(key, name);
    if (index == kNoDynamicExport) {
        thread.last_error = 127u;
        return 0u;
    }
    return ::age::runtime::layout::kDynamicShimBase +
           index * ::age::runtime::layout::kDynamicShimStride;
}
```

- 成功不修改 `last_error`（Win32 行为：GetProcAddress 只在失败时设置最后错误）。
- 失败统一 `0` + `ERROR_PROC_NOT_FOUND(127)`（含未知模块句柄；lead 口径即“未命中则返回 0
  并设 last_error=127”）。若以后要区分“句柄不认得=126”，可在模块键不存在分支另设 126，
  但默认按本单口径 127。
- 名字读取复用 `kernel32.cpp` 已有匿名命名空间里的 `read_guest_ansi_string()`（逐字节读 guest 内存，
  上限 4096 字节；不可读返回 false）。
- 查找是大小写敏感的（与 `loader/pe_image.h:131` 的 GetProcAddress 语义注释一致）；模块 key
  则忽略大小写/去 `.dll`/去路径（复用现有 `module_key()`）。

### 3.3 模块句柄反向映射

现有 `module_handle_for()` 正向映射：`ntdll` → `0x7F000000`，`kernel32` → `0x7F010000`……
反向：

```cpp
std::string module_key_for_handle(std::uint32_t handle) {
    if (handle == layout::kImageBase) return "age";  // 主映像，无动态 WinAPI 导出
    if (handle >= kFakeModuleBase) {
        const std::uint32_t off = handle - kFakeModuleBase;
        if (off % kFakeModuleStride == 0u) {
            const std::size_t index = off / kFakeModuleStride;
            if (index < std::size(kLoadedModules)) return kLoadedModules[index];
        }
    }
    return {};
}
```

配套（后续实装 `LoadLibraryA/W` 时）：把 `ddraw`、`dsound`、`comctl32`、`dwmapi` 等动态模块纳入
统一模块表（handle ↔ key、loaded 状态），`LoadLibraryA/W` 返回确定性假句柄；`LoadLibraryA` 目前
还是 stub trap（`implemented.tsv` 无 `LoadLibraryA`），所以访问 `AGERC.DLL` / `DSOUND.DLL` 等
路径前必须先补该 shim。

### 3.4 `EncodePointer` / `DecodePointer`（必须成对实现，且对 shim 句柄是双射）

- 现有 `win32_shims.hpp:782/783` 已有声明
  `std::uint32_t EncodePointer(ThreadCtx&, std::uint32_t)` / `DecodePointer(...)`，
  但 `kernel32.cpp` 没有定义（`implemented.tsv` 也未登记）。
- 设计为进程内固定非零 cookie 的异或：
  ```cpp
  constexpr std::uint32_t kPointerCookie = 0x5A17C0DEu;  // 进程内固定；与 emulator-lift 的恒等不同
  std::uint32_t EncodePointer(ThreadCtx&, std::uint32_t p) { return p ^ kPointerCookie; }
  std::uint32_t DecodePointer(ThreadCtx&, std::uint32_t p) { return p ^ kPointerCookie; }
  ```
- 异或是对合：`DecodePointer(EncodePointer(x)) == x` 对任意 `uint32_t x` 成立，包括
  `kDynamicShimBase + index*16`（4 字节对齐、任意位型均还原），所以 `__mtinit` 里
  `EncodePointer(GetProcAddress(...))` 存入全局、之后 `DecodePointer(...)` 取出、`call eax`
  拿到的仍是精确的动态 shim 句柄地址。
- `EncodePointer(0) = cookie != 0` 与真实 Windows 的 “encoded null” 形似；不改变
  `GetProcAddress`/guest 可见语义的跨进程防护（本模拟器不建模跨进程保护）；
  若坚持 emulator-lift 的恒等口径也可以（`Decode(Encode(x))==x` 同样成立），但异或更贴近
  Win32 观测且与 `__encoded_null` 用法兼容。
- `implemented.tsv` 需补 `KERNEL32.dll EncodePointer`、`DecodePointer` 两行；生成器重跑后
  `win32_shim_stubs.cpp` 对应两个 trap stub 消失。

### 3.5 需要注册的动态导出清单（AGE.EXE 全量 GetProcAddress 清点）

通过反汇编 / `generated/indirect_calls.tsv`（56 处 `GetProcAddress` 间接调用点）与生成代码中
的字符串字面量地址还原，得到所有**字面量可识别**的动态查询。`LPCTSTR` 常量从 PE 内存镜像读出：

| 模块 (归一化 key) | 导出名 | 主要调用点（func_ea @ call_ea） | 栈槽数 | 扁平返回 tag | 建议初始处置 |
|---|---|---|---:|---|---|
| `kernel32` | `FlsAlloc` | `0x004F0CE5 @ 0x004F0D0F`（`__mtinit`） | 1 | U32 | **实现并注册**（动态 export 表） |
| `kernel32` | `FlsGetValue` | `0x004F0CE5 @ 0x004F0D1C` | 1 | U32 | **实现并注册** |
| `kernel32` | `FlsSetValue` | `0x004F0CE5 @ 0x004F0D29` | 2 | U32 | **实现并注册** |
| `kernel32` | `FlsFree` | `0x004F0CE5 @ 0x004F0D36` | 1 | U32 | **实现并注册** |
| `kernel32` | `IsDebuggerPresent` | `0x00415640 @ 0x00415A82` | 0 | U32 | 未实现前 127；后续实现返回 0 |
| `kernel32` | `SetThreadExecutionState` | `0x004BA890 @ 0x004BB456` | 1 | U32 | 按 XP 缺席策略 → 127 |
| `kernel32` | 两个运行期计算名 | `0x00422AB0 @ 0x00422AF0`；`0x0042FEF0 @ 0x0042FFB1` | ? | ? | 名字由 whole-manual `0x0041B640` 生成，静态不可列；未注册名 → 127 |
| `user32` | `RegisterTouchWindow` | `0x00407B20 @ 0x00407B65` | 2 | U32 | XP 无触摸 → 127 |
| `user32` | `UnregisterTouchWindow` | `0x00407B20 @ 0x00407B96` | 1 | U32 | XP 无触摸 → 127 |
| `user32` | `GetTouchInputInfo` | `0x00477B70 @ 0x00477BD8` | 4 | U32 | XP 无触摸 → 127 |
| `user32` | `GetGestureInfo` | `0x00477CE0 @ 0x00477D2F` | 2 | U32 | XP 无手势 → 127 |
| `user32` | `MessageBoxW` | `0x005080CC @ 0x00508123` | 4 | U32 | 待实现 User32 后注册；当前 127 |
| `user32` | `GetActiveWindow` | `0x005080CC @ 0x00508141` | 0 | U32 | 待实现后注册；当前 127 |
| `user32` | `GetLastActivePopup` | `0x005080CC @ 0x00508151` | 1 | U32 | 待实现后注册；当前 127 |
| `user32` | `GetUserObjectInformationW` | `0x005080CC @ 0x00508161` | 5 | U32 | 待实现后注册；当前 127 |
| `user32` | `GetProcessWindowStation` | `0x005080CC @ 0x00508175` | 0 | U32 | 待实现后注册；当前 127 |
| `shell32` | `SHGetFolderPathA` | `0x00408A40 @ 0x00408B36`；`0x00409A40 @ 0x00409B36`；`0x004350F0 @ 0x00435226`；`0x004900F0 @ 0x004901D8` | 5 | U32 | 待实现后注册；当前 127 |
| `ddraw` | `DirectDrawCreate` | `0x0043AE30 @ 0x0043AE79` | 3 | U32 | 待实现后注册；当前 127 |
| `dwmapi` | `DwmIsCompositionEnabled` | `0x00452F30 @ 0x00452F54` | 1 | U32 | XP 无 dwmapi → 127 |
| `dwmapi` | `DwmEnableComposition` | `0x00452F30 @ 0x00452F69` | 1 | U32 | XP 无 dwmapi → 127 |
| `comctl32` | `_TrackMouseEvent` | `0x004BA890 @ 0x004BB482` | 1 | U32 | 当前 127 |
| `dsound` | `DirectSoundCreate` | `0x004B5C50 @ 0x004B5CA5` | 3 | U32 | 待实现后注册；当前 127 |
| `oleaut32` | `LoadRegTypeLib` | `0x004D60F0 @ 0x004D613E` | 5 | U32 | 待实现后注册；当前 127 |
| `oleaut32` | `LoadTypeLib` | `0x004D60F0 @ 0x004D6161` | 2 | U32 | 待实现后注册；当前 127 |
| `mscoree` | `CorExitProcess` | `0x004EE0A8 @ 0x004EE0C2` | 1 | U32 | `mscoree` 当前不在 `kLoadedModules`，`GetModuleHandleW` 返回 0，代码不会走到 GetProcAddress；若加入模块表则 127 |
| `agerc` | `_GetInstance@0` / `_ShowDialog@12` / `_OperateMenu@16` | `0x0048E730 @ 0x0048E7A8/7BA/7CC` | 0/3/4 | U32 | **不是 WinAPI**：AGERC.DLL 是真实 guest 模块；需要 guest DLL 装载/导出表解析（或 host 桥接表），不走 WinAPI 动态 shim 语义；当前 `LoadLibraryA` 亦未实现 |

补充说明：

- `Fls*` 的调用点名字对应关系：`0x4F0D0F` 的字符串 `0x5303ec = "FlsAlloc"`、
  `0x5303e0 = "FlsGetValue"`、`0x5303d4 = "FlsSetValue"`、`0x5303cc = "FlsFree"`；
  `0x5303b0 = L"KERNEL32.DLL"`（`GetModuleHandleW` 参数）。
- 以上名字已与 `apps/emulator-lift` 的 `kernel32_error_tls.cpp` / `dynamic_exports.cpp` 对照：
  emulator-lift 把 `Fls*`、`EncodePointer`/`DecodePointer`、`IsDebuggerPresent`、`SHGetFolderPathA`、
  `DirectDrawCreate`、`LoadTypeLib/LoadRegTypeLib`、`MessageBoxW` 等注册为 shim；把触摸/手势、
  `_TrackMouseEvent`、`SetThreadExecutionState` 等列为 absent → 0+127。本设计沿用同一判据源：
  **动态导出表只登记已经实现语义的导出**，未实现/OS 不存在的导出不登记，因此自然得到
  0 + `ERROR_PROC_NOT_FOUND(127)`。
- 56 条 `GetProcAddress` 调用行还包含 CRT Concurrency/UMS 的若干不可达函数
  （`0x004FEBE0`、`0x004FEC6C`、`0x004FED1E`、`0x00500BB8`、`0x0050D260` 等，25 条目前为
  manual）；它们查询的名字在生成代码里不是字面量或同样由计算得到。只要不登记它们，运行期
  未命中即 0+127；若被调用到 `resolve_fn` 收到的地址并非动态 shim/guest 函数，同样响亮 abort。

### 3.6 FLS / TLS 存储细节（写实现时注意）

- `ProcessState` 已有 `SlotTable tls_slots_` / `fls_slots_`（`os_state.cpp:60-70`）与
  `ThreadCtx::tls_values` / `fls_values`；但 `ThreadCtx` 构造时一次性
  `assign(owner.fls_slot_count(), 0)`（`os_state.cpp:9-10`）。
- **问题**：`__mtinit` 在 boot 后调用 `FlsAlloc`，槽表 `used_` 会增长，而既有 `ThreadCtx::fls_values`
  长度还是创建时的 0，直接按 index 访问会越界。
- 设计：FLS/TLS 取值时按 `process->fls_slot_count()` 惰性 resize（`fls_values.resize(count, 0)`），
  或把每线程值移到以槽号为键的进程侧表；`FlsAlloc` 返回 `thread.process->fls_alloc()`
  （0 起始索引，`0xFFFFFFFF` 失败语义可保留）；`FlsSetValue(index,val)` 校验
  `index < fls_slot_count()` 且槽位已用，非法 → 返回 0 且 `thread.last_error = 87`
  (`ERROR_INVALID_PARAMETER`)；`FlsGetValue` 合法返回存储值并清 `last_error=0`；
  `FlsFree` 调 `fls_free(index)`，非法返回 0+87。
- `FlsAlloc` 的 `PFLS_CALLBACK_FUNCTION` 参数当前不注册回调（没有 guest 线程 teardown 模型），
  与 emulator-lift 的偏差一致，可记录为已知偏差；参数仍作为第 1 个槽参与签名匹配。
- **重要**：如果只注册部分 FLS 或故意让 GetProcAddress 返回 0（模拟 XP），`__mtinit` 会走
  0x4F0D62 的回退分支，把 `0x004F094A`（`__crtTlsAlloc` thunk）和
  `[0x51d250]/[0x51d0cc]/[0x51d0c8]`（TlsGetValue/TlsSetValue/TlsFree 的 IAT 槽）直接写入
  全局函数指针；这些 `rt::rd32(IAT slot)` 目前读出的是 PE 原始的 import hint/name RVA
  （如 `0x1c19ea`），**不是**可执行地址（loader 目前不物化 IAT）。因此若不实现 FLS 动态注册，
  还必须先实现 boot 期 IAT 槽物化（把每个已实现导入槽写成对应动态 shim 地址），
  否则回退分支必在 `resolve_fn` 处 loud abort。**推荐直接注册 FLS 四个动态导出**（emulator-lift
  同口径：动态导出走 shim 注册表，而不是 XP 回退）。

---

## 4. 运行期 `rt::resolve_fn<Fn>` 查表与 ABI 校验

### 4.1 签名 tag

`dynamic_dispatch.h` 内定义（生成器 Python 侧用同一算法产生常量：

```cpp
template <class T> struct return_tag_of;
template <> struct return_tag_of<void>          { static constexpr RetTag tag = RetTag::Void;   };
template <> struct return_tag_of<std::uint32_t> { static constexpr RetTag tag = RetTag::U32;    };
template <> struct return_tag_of<std::uint64_t> { static constexpr RetTag tag = RetTag::U64;    };
template <> struct return_tag_of<double>        { static constexpr RetTag tag = RetTag::Double; };

template <class T> struct arg_tag_of;
template <> struct arg_tag_of<std::uint32_t> { static constexpr ArgTag tag = ArgTag::U32; };
template <> struct arg_tag_of<std::uint64_t> { static constexpr ArgTag tag = ArgTag::U64; };
template <> struct arg_tag_of<double>        { static constexpr ArgTag tag = ArgTag::Double; };

constexpr SignatureTag make_signature_tag(RetTag ret,
                                          std::initializer_list<ArgTag> args) noexcept {
    // bits[1:0]  ret (Void=0, U32=1, U64=2, Double=3)
    // bits[7:2]  arity (0..63)
    // bits[8+2*i +: 2] arg_i (U32=1, U64=2, Double=3)
    std::uint64_t tag = (static_cast<std::uint64_t>(ret) & 3u) |
                        ((static_cast<std::uint64_t>(args.size()) & 0x3Fu) << 2);
    std::uint32_t shift = 8;
    for (const ArgTag a : args) {
        tag |= (static_cast<std::uint64_t>(a) & 3u) << shift;
        shift += 2;
    }
    return tag;
}

template <class Fn> struct fn_traits;  // 只接受函数类型
template <class R, class... A>
struct fn_traits<R(A...)> {
    using result_type = R;
    static constexpr std::size_t arity = sizeof...(A);
    static constexpr SignatureTag signature = make_signature_tag(
        return_tag_of<R>::tag, {arg_tag_of<A>::tag...});
};
```

- 2 位/参数 × 最多 28 个参数（当前 `call_indirect` 最大 arity 18；guest 最大 18），完全装进
  `uint64_t`；arity 字段 6 位。
- `fn_traits<Fn>` 同时从 `Fn` 的返回类型与参数类型推出 tag；签名不匹配（arity 或任意参数/
  返回类型不同）在 `resolve_fn` 入口立刻 abort，绝不误调用。
- 动态 shim 表项的 `signature` 由 `ret` + `arity` 个 `U32` 生成；guest 表的 `signature`
  按 `render.cpp::signature_params()` 的 `std::uint32_t / std::uint64_t / double` 以及
  `return_type_name(abi)` 生成（见 §5.1）。

### 4.2 表项与查找

```cpp
struct GuestFnEntry {
    std::uint32_t  ea;
    std::uintptr_t fn_addr;   // &guest_fn_XXXXXXXX（按 Fn 原型）
    SignatureTag   signature;
};
```

- 动态表 `kDynamicShimEntries[kDynamicShimEntryCount]`：按 `(module_key, export_name)` 排序。
- 静态表 `kGuestFnEntries[kGuestFnEntryCount]`：5,550 项，按 `ea` 升序；可用
  `std::lower_bound` 查询（~13 次比较），或生成器顺带生成 284 项页目录（0x1000 页 → 首/末索引）
  做 O(1) 定位；两种都不影响正确性。
- 表为只读静态数据（const / constexpr），无初始化顺序依赖、无锁、无全局可变态。

### 4.3 `rt::resolve_fn<Fn>` 伪代码（全部校验在内部）

```cpp
namespace age::runtime::dynamic_dispatch {

template <class Fn>
Fn* resolve_fn(std::uint32_t target) {
    static_assert(std::is_function_v<Fn>, "resolve_fn<Fn> requires a function type");
    constexpr SignatureTag expected = fn_traits<Fn>::signature;
    std::uintptr_t addr = 0;
    const char* kind = "?";

    if (target >= layout::kDynamicShimBase && target < layout::kDynamicShimEnd) {
        const std::uint32_t delta = target - layout::kDynamicShimBase;
        if ((delta & (layout::kDynamicShimStride - 1u)) != 0u ||
            delta / layout::kDynamicShimStride >= kDynamicShimEntryCount) {
            abort_bad_target(target, expected, "unaligned/out-of-range dynamic shim handle");
        }
        const DynamicShimEntry& e = kDynamicShimEntries[delta / layout::kDynamicShimStride];
        if (e.signature != expected) {
            abort_signature_mismatch(target, expected, e.signature,
                                     e.module_key, e.export_name);
        }
        return reinterpret_cast<Fn*>(e.fn_addr);   // cast 封装在这里
    }

    if (target >= layout::kImageBase && target < layout::kImageRegionEnd) {
        const GuestFnEntry* e = ::age::generated::dispatch::lookup_guest_fn(target);
        if (e == nullptr) {
            abort_bad_target(target, expected, "PE image target is not a generated guest_fn entry");
        }
        if (e->signature != expected) {
            abort_signature_mismatch(target, expected, e->signature, "guest_fn", "");
        }
        return reinterpret_cast<Fn*>(e->fn_addr);
    }

    abort_bad_target(target, expected, "target outside dynamic shim and PE image ranges");
}

}  // namespace age::runtime::dynamic_dispatch
```

- `lookup_guest_fn` 由生成物（`generated/guest_dispatch_table.cpp` 或并入分区）定义，
  返回 `const GuestFnEntry*`（找不到返回 `nullptr`）；在 `dynamic_dispatch.h` 中声明于
  `namespace age::generated::dispatch`。
- `age_engine_generated_runtime.hpp` 在 `age::generated::rt` 中放：
  ```cpp
  #include "dynamic_dispatch.h"
  namespace age::generated::rt {
  using ::age::runtime::dynamic_dispatch::resolve_fn;
  }
  ```
  生成代码里的 `rt::resolve_fn<Fn>(target)(args...)` 即调这个模板。
- **fail-closed**：`abort_bad_target` / `abort_signature_mismatch` 定义在
  `dynamic_dispatch.cpp`（非模板、不可被内联消除），打印
  `target=0x%08X expected_sig=0x%llX got_sig=0x%llX module=%s name=%s reason=%s`
  后 `std::abort()`。不要使用会被 `NDEBUG` 移除的 `assert()`。
- 未知目标（如未初始化的函数指针 `0`、被 guest 写坏的值、或不是入口的 `.text` 内地址）均
  abort；不会静默返回 0 或落到相邻表项。

### 4.4 为什么动态 shim 的 boundary wrapper 必须是 `Fn` 本身

`Fn*` 必须能被生成代码直接以 `(args...)` 调用且返回类型匹配，因此动态表项的 `fn_addr`
不能是 `Ret(ThreadCtx&, uint32_t...)` 语义函数（类型不同、无法强转后调用），而是生成器生成
的扁平包装：

```cpp
// 生成的 win32_dynamic_exports.cpp 里
std::uint32_t dyn_shim_FlsAlloc(std::uint32_t arg0) {
    return ::age::runtime::win32::kernel32::FlsAlloc(
        ::age::runtime::current_thread(), arg0);
}
std::uint32_t dyn_shim_FlsSetValue(std::uint32_t arg0, std::uint32_t arg1) {
    return ::age::runtime::win32::kernel32::FlsSetValue(
        ::age::runtime::current_thread(), arg0, arg1);
}
// 返回类型按 RetTag 映射：U32->std::uint32_t, U64->std::uint64_t,
// Double->double, Void->void
```

`resolve_fn` 校验 `signature == U32(U32 × arity)` 后返回 `&dyn_shim_FlsAlloc`，生成代码
直接调用，语义层内部用 `current_thread()` 绑定 guest 线程；与静态导入发射的
`rt::shim_FlsAlloc(...)` 最终调用同一条语义路径。整个调用路径没有 `reinterpret_cast` 出现在
生成代码里；没有运行期装配参数。

### 4.5 跨平台约束

- 全部为标准 C++20：函数指针、`reinterpret_cast<Fn*>(uintptr_t)`、`std::is_function_v`、
  `if constexpr`、`std::abort`、`thread_local`（`os_state.h` 的 `g_active_thread`）。
- 无 `libffi`、无汇编、无 `mprotect`/`mmap` 可执行页、无动态 trampoline、无按平台分支。
- Windows x64 与 macOS arm64 都是 64-bit 宿主、LP64/LLP64 下 `std::uintptr_t` 足够存函数地址；
  函数指针与 `uintptr_t` 的往返是主流编译器支持的表示（表在生成 .cpp 内对 `&fn` 做
  `reinterpret_cast<std::uintptr_t>`，调用侧再转回 `Fn*`）。

---

## 5. 生成期联动

### 5.1 静态 guest 函数表（`.text` 查表）

- **输入**：生成器已经为每个函数解析出的 `abi::BodyAbiResolution`（`functions.hpp` 的原型来源）。
- **规模**：5,550 条（含 266 个 whole-manual stub；它们也有 `guest_fn_*` 定义与原型，应入表，
  被间接调用时由函数体里的 manual_trap 响亮 abort）。
- **生成位置**：`age_engine_body_emit_gen` 新增输出一个生成源文件（例如
  `generated/guest_dispatch_table.cpp`）并加入 CMake 的 `AGE_ENGINE_GENERATED_SOURCES`；
  或将其并进 `functions_00.cpp`。不要在 `support.hpp` 里内联 5,550 项（每个 TU 重复编译膨胀）。
- **表内容**（示例）：

  ```cpp
  namespace age::generated::dispatch {
  const ::age::runtime::dynamic_dispatch::GuestFnEntry kGuestFnEntries[] = {
      {0x00401000u,
       reinterpret_cast<std::uintptr_t>(&::age::generated::guest_fn_00401000),
       ::age::runtime::dynamic_dispatch::make_signature_tag(
           ::age::runtime::dynamic_dispatch::RetTag::U32,
           {::age::runtime::dynamic_dispatch::ArgTag::U32, ...})},
      // ... 5,550 项，按 EA 升序
  };
  constexpr std::size_t kGuestFnEntryCount = std::size(kGuestFnEntries);

  const ::age::runtime::dynamic_dispatch::GuestFnEntry*
  lookup_guest_fn(std::uint32_t ea) noexcept {
      // lower_bound by ea; 未命中返回 nullptr
  }
  }  // namespace age::generated::dispatch
  ```

- **签名来源**：`render.cpp::signature_params()` 已给出每个参数的类型（`std::uint32_t`、
  `std::uint64_t`、`double`）和顺序，`return_type_name()` 给出返回类型；生成器可复用同一函数，
  在 `render_signature` 之外输出 tag（`U32/U64/Double/Void` 枚举）；生成 `--selftest` 必须覆盖
  34 个 double 返回、6 个 u64 返回、1 个 double 参数、全 u32 参数函数。
- **覆盖判定**：入表 EA 集合 = `functions.hpp` 的 5,550 个 `guest_fn_*` 原型集合，与
  `functions_*.cpp` 定义数一致（本次核对：prototypes=5550, definitions=5550, 无差集）。
- **参数顺序**：与生成原型一致：ecx→edx→eax→ebx→esi→edi→stack args→st0；
  `lower.cpp` 的 `call_indirect` `fn_type` 参数顺序与此一致（`ecx, edx, eax, ebx, esi, edi,
  arg0..argN`），所以 tag 可直接比较。

### 5.2 动态导出表（WinAPI 非导入导出）

- 新增维护表：`apps/age-engine/shim/contracts/dynamic_exports.tsv`，建议列：
  `module_key  export_name  arity  ret  semantic  status  note`
  - `status`: `implemented` / `absent`（absent 不必进 C++ 表，仅作设计/日志真源或也用于 selftest）。
  - `semantic`: 例如 `kernel32::FlsAlloc` / `kernel32::EncodePointer`，`implemented` 行必须有
    真实语义函数定义（或新加的声明）。
- 扩展 `scripts/gen_win32_shims.py`：
  1. 解析并校验 `dynamic_exports.tsv`（模块 key 合法、`(module, export)` 唯一、arity ≤ 16/63、
     ret ∈ {u32,u64,double,void}，semantic 存在于生成的声明/已有声明集合）；
  2. 按 `(module_key, export_name)` 排序；
  3. 生成 `shim/generated/win32_dynamic_exports.hpp`（语义声明 / 生成 `dyn_shim_*` 声明）和
     `shim/generated/win32_dynamic_exports.cpp`：
     - `dyn_shim_<Name>` 扁平 boundary wrapper（按 ret 类型）；
     - `const DynamicShimEntry kDynamicShimEntries[]`（`fn_addr` 指向 wrapper）；
     - `constexpr std::size_t kDynamicShimEntryCount`；
  4. 更新 `--write` / `--check` / `--selftest` 输出文件列表与字节一致性检查
     （当前写 4 个文件，新增 2 个后相应调整）。
- 初始 `implemented` 建议：`kernel32/FlsAlloc(1,u32)`、`FlsGetValue(1,u32)`、
  `FlsSetValue(2,u32)`、`FlsFree(1,u32)`、`EncodePointer(1,u32)`、`DecodePointer(1,u32)`、
  `TlsAlloc(0,u32)`、`TlsGetValue(1,u32)`、`TlsSetValue(2,u32)`、`TlsFree(1,u32)`、
  `GetProcAddress(2,u32)`（可选，供未来自省）。
  `EncodePointer/DecodePointer/Tls*/GetProcAddress` 已有 `win32_shims.hpp` 声明，只需在
  `kernel32.cpp` 实现并补 `implemented.tsv`；`Fls*` 不在 manifest，需要手工/新生成声明。
- 对 `absent`/未登记导出：`GetProcAddress` 自然返回 0+127，无需生成 C++ 条目；但建议把
  `absent` 行保留在 tsv 中作为与 emulator-lift 对齐的判定清单、并在 `GetProcAddress`
  诊断日志（可选）里区分“absent vs unknown”。

### 5.3 文件与链接层次（避免循环依赖）

现有链接图（`CMakeLists.txt:244-335`）：

- `age_engine_runtime`：os_state / heap / arena / ...（无 Win32、无 generated）
- `age_engine_win32_shims`：`src/runtime/win32/advapi32.cpp` + `kernel32.cpp`，PUBLIC 依赖
  `age_engine_runtime`
- `age_engine_generated`：`generated/functions_*.cpp`，PUBLIC 依赖
  `age_engine_runtime`、`age_engine_win32_shims_stub`、`age_engine_win32_shims`
- `age_engine_boot` / `age_engine_runtime_l0_guard` 链接 `age_engine_generated`

建议落点：

| 文件 | 编译进哪个 target | 依赖说明 |
|---|---|---|
| `src/runtime/dynamic_dispatch.h` | header-only 模板 + 类型 | 被 `age_engine_generated_runtime.hpp`、`kernel32.cpp` 包含 |
| `src/runtime/dynamic_dispatch.cpp` | **`age_engine_win32_shims`**（与 kernel32.cpp 同库） | 需要引用 `kDynamicShimEntries` 生成表，且 `GetProcAddress` 在 kernel32.cpp 同库调用 `find_dynamic_export`；不依赖 generated guest 表 |
| `generated/guest_dispatch_table.cpp` | **`age_engine_generated`**（加入 `AGE_ENGINE_GENERATED_SOURCES`） | 引用 `age::generated::guest_fn_*`，定义 `age::generated::dispatch::lookup_guest_fn` |
| `shim/generated/win32_dynamic_exports.cpp/.hpp` | **`age_engine_win32_shims`** | 生成物引用 `win32::<dll>::*` 语义函数；与 `dynamic_dispatch.cpp` 同库 |
| `src/runtime/age_engine_generated_runtime.hpp` | header | 包含 `dynamic_dispatch.h`；`using resolve_fn`；不再定义 `call_indirect` |

这样没有静态库环：`generated` 依赖 `win32_shims`；`dynamic_dispatch.cpp` 只引用生成动态表
（同库）；`lookup_guest_fn` 的符号由最终链接到的 `age_engine_generated` 提供，模板实例化只出现
在 generated TU / 测试 TU 中。

---

## 6. `call_indirect` → `rt::resolve_fn<Fn>` 平滑迁移

当前全仓 `call_indirect` 触点（`grep` 读数，不含 `generated/` 快照）：

| 位置 | 改动 |
|---|---|
| `src/runtime/age_engine_generated_runtime.hpp:191-197` | 删除 `call_indirect` 模板；改为 `#include "dynamic_dispatch.h"` + `namespace age::generated::rt { using ::age::runtime::dynamic_dispatch::resolve_fn; }` |
| `src/codegen/emit/lower.cpp:9025`（普通间接调用） | `call = "rt::resolve_fn<" + fn_type + ">(" + plan.target_expr + ")(" + args... + ")"`；按 ReturnKind 保持 `eax = call` / `const std::uint64_t tmp = call` / `fpN = call` / `call;` 四分支不变 |
| `src/codegen/emit/lower.cpp:9414`（间接尾调用 / IAT slot tail） | `return rt::resolve_fn<" + fn_type + ">(rt::rd32(slot))(" + args + ");` |
| `src/codegen/emit/render.cpp:214-226`（非 runtime `support.hpp` stub） | 换成 `template <class Fn> Fn* resolve_fn(std::uint32_t target) { (void)target; return nullptr; }`（仅 `-fsyntax-only` 编译路径；调用 null 永不执行）；注释同步更新 |
| `generated/support.hpp` / `functions_*.cpp` / tsv | 由 `scripts/regenerate.sh` 重新生成（本次只读未动） |
| `tests/body_emit_guard.cpp` | 78 处 `call_indirect` 字符串断言改为 `resolve_fn` 形状（正例 `eax = rt::resolve_fn<std::uint32_t(...)>(target)(args);`，负例 `has(... "rt::call_indirect<")` 改为 `has(... "rt::resolve_fn<")` / 相应目标串）；support stub 形状检查同步 |
| `tests/runtime_l0_guard.cpp` | 新增 §9 的 resolve_fn / GetProcAddress / EncodeDecode / Fls 守卫 |
| `age_engine_generated_runtime.hpp` 实现 | `resolve_fn` 实现见 §4.3 |
| CMake | 新文件加入 `age_engine_win32_shims` / `age_engine_generated`（§5.3） |

迁移顺序建议（最终状态不保留 `rt::call_indirect` 名字，避免“黑盒包装”复活）：

1. 加入 `dynamic_dispatch.{h,cpp}` + 生成的动态导出表和 guest 表（可先只生成表、保留旧模板）；
2. `age_engine_generated_runtime.hpp` 新增 `resolve_fn`（与旧 `call_indirect` 并存一个提交窗口）；
3. 改 `lower.cpp` 两处发射与 `render.cpp` stub，更新 `body_emit_guard.cpp` 期望串；
4. 跑 `scripts/regenerate.sh` 重建 `generated/`（生成物不入库或按其现有入库规则重新生成快照）；
5. 删除 `call_indirect`（runtime header + render stub 注释/测试负例全部清掉），最终
   `grep -R "call_indirect" apps/age-engine/src apps/age-engine/tests` 应为空
   （或仅剩历史说明注释——最好同步清理）；
6. 用 CTest 具名用例回归（本报告未执行构建/测试）。

说明：`lower.cpp` 的 `fn_type` 里带参数注释（如 `std::uint32_t /*ecx*/`），作为模板实参
是合法 C++ 类型（注释被预处理器去掉），`resolve_fn<Fn>` 返回 `Fn*` 后可正常带参调用。

---

## 7. 问题 3：`__mtinit` 的 `0x4F0E04/0x4F0E06` 与 `0x4F0E33/0x4F0E35` 为何报错

### 7.1 读到的证据

- `functions_13.cpp:28345-28353`（`0x4F0E04/0x4F0E06`）：

  ```text
  // MANUAL @0x004F0DF9 push: call_args_unconsumed
  // MANUAL @0x004F0DFE push: call_args_unconsumed
  // MANUAL @0x004F0E04 call: indirect_target_args_mismatch
  rt::manual_trap(0x004f0ce5u, 0x004f0e04u, "call", "indirect_target_args_mismatch");
  eax = 0x00000000u; // placeholder
  // MANUAL @0x004F0E06 call: indirect_target_ambiguous
  rt::manual_trap(0x004f0ce5u, 0x004f0e06u, "call", "indirect_target_ambiguous");
  ```

  以及 `functions_13.cpp:28379-28384`（`0x4F0E33/0x4F0E35`）同形。
- `incompatible.tsv:3417-3420`：
  - `0x4F0E04`：`target_slot=0x0051D260`（`DecodePointer` 的 IAT 槽），
    `target stack slots=1 pending=2`；
  - `0x4F0E06`：`indirect_target_ambiguous`，`target register eax inherited (no same-block write); ecx inherited from entry (never written)`；
  - `0x4F0E33`：`target_slot=0x0051D260; target stack slots=1 pending=3`；
  - `0x4F0E35`：`target register eax inherited (no same-block write)`。
- 机器码（§1.4）：`0x4F0DF9 push 0x4f0b48`（外层实参）、`0x4F0DFE push [0x55e464]`
  （DecodePointer 实参）、`0x4F0E04 call edi`（edi 来自 `[0x51d260]` = DecodePointer）、
  `0x4F0E06 call eax`。对应 `0x4F0E26/27/2D` 三个 push、`0x4F0E33 call edi`、
  `0x4F0E35 call eax`。
- `manual.tsv:21093`：`0x4F0E04 pending=2 pending_push=0x004F0DF9,0x004F0DFE`；
  `manual.tsv:21100`：`0x4F0E33 pending=3 pending_push=0x004F0E26,0x004F0E27,0x004F0E2D`。
- 发射器源码：
  - `lower.cpp:7922`（target-known 分支）：`else if (pending.size() != slots) mismatch = true;`
    （对已知 WinAPI 契约严格相等）；
  - `lower.cpp:8001`（fallback 分支）：
    `if (target_is_reg && !visible_reg_written_in_block(index, target_reg)) ambiguous.push_back(... "inherited (no same-block write)");`
  - `lower.cpp:6849-6867`：`visible_reg_written_in_block` 只扫描
    `insns_[j].visible_gpr_write_mask`（且跳过 structural）；
  - `decode.cpp:555`：`visible_gpr_write_mask` 仅来自 Zydis 解码出的**可见操作数的写动作**
    （`action_writes(source.actions)`）；`call` 指令没有写 EAX 的可见操作数（返回值是
    调用约定级的隐式 ABI 事实，不是 x86 指令写操作数），所以任何 `call` 的
    `visible_gpr_write_mask` 对 EAX 都是 0（0x4F0E04 的 `call edi` 也不例外）；
  - `lower.cpp:9168-9195` `handle_manual_call`：一旦当前调用被判 manual，`pending_.clear()`
    并把 push 标为 `call_args_unconsumed`。因此 `0x4F0E04` 被 manual 后，紧随的 `0x4F0E06`
    在 pending 追踪里拿不到任何实参；但 `eax inherited` 的直接原因仍是上面的静态写掩码检查。

### 7.2 结论：需要**两条独立的 emitter 规则**，不是“DecodePointer 先报错连累 eax”

1. **`0x4F0E04` / `0x4F0E33` 的 `indirect_target_args_mismatch` 原因 = pending 队列的
   “预置外层实参”模型缺口。**
   - `DecodePointer` 契约 `stack_slots=1`，但此刻 pending 里除了它自己的 1 个实参，还压着
     下面预留给后续 `call eax` 的 1 个（`0x4F0E04`：`pending=2`）或 2 个
     （`0x4F0E33`：`pending=3`）实参。真实 x86 里被调用的 `DecodePointer` 是 `stdcall`
     只 `ret 4` 弹自己的 1 槽，下面预置的实参跨这次调用留在栈上给后面的 `call eax`。
     发射器 `pending.size() != slots` 的“必须全消费”判据把它误判为实参不匹配。
   - 另：`0x4F0D0F`（第一次 `GetProcAddress`，`slots=2, pending=3`）是另一个同族但不同
     子因：`pending` 含了块首的保存 push `0x4F0D02 push esi`（`push_is_save_like`），
     target-known 路径没有把 save-like push 从 pending 计数中剔除（只有 fallback 路径
     会把 save-like push 作为 ambiguous 理由）；需要让 save-like push 不参与调用实参匹配
     （并正确配对函数尾的 `pop esi/edi`，否则尾部还有 `pop_without_push` 的 manual trap）。
   - **规则 R1**：对 target-known 调用，先排除 save-like push（或将其标记为非实参）；
     允许 `pending.size() > slots` 的“预置/暂存”实参：本调用只消费栈顶 `slots` 个，
     下面剩余项留在 pending 中，供后续（通常是紧接着的间接调用）消费；可在同一基本块内
     对剩余项做“后面必须被某个 call 消费，否则仍报 call_args_unconsumed”的校验，避免掩盖
     真正的 surplus。`infer_indirect_call` 里的 target-known 分支改成
     `if (pending_arg_count < slots) mismatch = true;` 并在 `plan->stack_args = slots` 后
     让 `emit_indirect_call` 现有的 `for (k < plan.stack_args) pending_.pop_back()`
     （`lower.cpp:9072`）只弹顶 `slots` 个——该机制已支持“剩留在 pending”。
     `analyze_indirect_calls` 的 live 分支（`lower.cpp:8138-8143`）同理只 `take = min(stack_args,
     pending.size())` 地弹栈顶，天然保留底下预置项。
2. **`0x4F0E06` / `0x4F0E35` 的 `indirect_target_ambiguous` 原因 = `visible_reg_written_in_block`
   不承认 `call` 的返回值写入 EAX。**
   - 即使把 `DecodePointer` 的 `0x4F0E04` 修成 live（`eax = rt::shim_DecodePointer(...)`），
     下一条 `call eax`（`0x4F0E06`）的 `target register eax` 检查仍调用
     `visible_reg_written_in_block(index, 0)`；它只数 `visible_gpr_write_mask`，而 `call`
     指令没有对 EAX 的可见写掩码（`decode.cpp:555`），所以**仍会报 `eax inherited (no same-block write)`**。
     这与 `DecodePointer` 是否先被 manual 标记无直接因果，是**独立需要补的规则**。
   - **规则 R2**：新增 `register_defined_in_block(index, reg)`（或扩展
     `visible_reg_written_in_block` 的调用点）：
     - 显式 `visible_gpr_write_mask` 写入算定义；
     - 同基本块内位于 `index` 之前的 `Op::Call`（非 structural）按其有效返回类型算写：
       `U32/Unknown → eax`，`U64 → eax + edx`，`Double → 无 GPR（x87 st0）`，
       `Void → 无`；返回类型用已有 `call_return_kind(j)`（对间接调用读
       `indirect_plans_[j].return_kind`；`DecodePointer` 是 Import 目标故为 `U32`）。
     - 该 helper 至少用于 `lower.cpp:8001` 的 target register ambiguity 检查，以及
       `lower.cpp:7719/7721` 的 `cand_ecx/cand_edx` 推断（若前一条 call 返回 U64，
       EDX 其实被写入；用同一 helper 更一致）；注意 `target_register_available`
       （`lower.cpp:7423-7453`）已有“call 按返回类型算 writer”的逻辑，可抽出复用。
   - 修完 R1+R2 后，`0x4F0E06/0x4F0E35` 走 fallback 推断：
     `pending` 剩 1 个（`0x4F0DF9 push 0x4f0b48`）或 2 个（`0x4F0E26 push esi`、
     `0x4F0E27 push [0x55a230]`），`ecx/edx` 无可见写入 → 不当作参数；
     `Fn` 推断为 `std::uint32_t(std::uint32_t)` 或
     `std::uint32_t(std::uint32_t, std::uint32_t)`，与动态表里 `FlsAlloc(1,u32)` /
     `FlsSetValue(2,u32)` 签名 tag 匹配。
   - 修完后的代码形状（示意，`__mtinit`）：

     ```cpp
     // 0x4F0DF9 / 0x4F0DFE
     std::uint32_t p12 = 0x004f0b48u;         // 预置的外层 arg0
     std::uint32_t p13 = rt::rd32(0x0055e464u); // DecodePointer 实参
     eax = rt::shim_DecodePointer(p13);       // 直接 shim（0x4F0E04）
     eax = rt::resolve_fn<std::uint32_t(std::uint32_t)>(eax)(p12); // 0x4F0E06 → FlsAlloc
     rt::wr32(0x0055a230u, eax);
     // ...
     std::uint32_t p16 = esi;                 // FlsSetValue arg1
     std::uint32_t p17 = rt::rd32(0x0055a230u); // FlsSetValue arg0
     std::uint32_t p18 = rt::rd32(0x0055e46cu); // DecodePointer 实参
     eax = rt::shim_DecodePointer(p18);       // 0x4F0E33
     eax = rt::resolve_fn<std::uint32_t(std::uint32_t, std::uint32_t)>(eax)(p17, p16); // 0x4F0E35
     ```

     （`0x4F0E06` 处 `eax` 是 `DecodePointer` 解出的动态 shim 句柄，如
     `kDynamicShimBase + index("kernel32","FlsAlloc")*16`；`resolve_fn` 校验
     `U32(U32)` 后返回 `&dyn_shim_FlsAlloc` 并调用，结果写入 `[0x55a230]`。）

### 7.3 为什么 `0x4F0D1C/29/36` 的后续 `GetProcAddress` 正常而 `0x4F0D0F` 报错

`0x4F0D0F` 失败后 `handle_manual_call` 清空 pending（连带丢掉尚未配对的 `push esi`），所以
后面的 `push 0x5303e0; push edi; call esi` 只有 2 个 pending 项 == GetProcAddress 的 2 槽，
便显示 `auto_inferred`。这是 manual 清理 pending 的副作用，不代表 `0x4F0D0F` 的真实栈语义
不合法；修正 R1（save push 排除 + 允许预置）后第一处也应为 live。

---

## 8. 后续实装文件清单（建议，不在本次改动）

1. `apps/age-engine/src/runtime/address_layout.h`：新增 `kDynamicShimBase/Stride/Capacity/End`
   与静态断言。
2. `apps/age-engine/src/runtime/dynamic_dispatch.h`：
   `RetTag/ArgTag/SignatureTag`、`make_signature_tag`、`fn_traits`、
   `DynamicShimEntry` / `GuestFnEntry`、`resolve_fn<Fn>` 模板（call `lookup_guest_fn` 与
   `find_dynamic_export` / `resolve_dynamic_addr` 等声明）、abort 诊断声明。
3. `apps/age-engine/src/runtime/dynamic_dispatch.cpp`：
   动态表/导出二分之查找（`find_dynamic_export`）、`resolve_dynamic_shim_addr` 的越界/对齐/签名
   校验、`abort_*` 诊断（不可被 NDEBUG 编译掉）。
4. `apps/age-engine/src/runtime/age_engine_generated_runtime.hpp`：
   删除 `call_indirect` 模板，包含 `dynamic_dispatch.h` 并导出 `using resolve_fn`。
5. `apps/age-engine/src/codegen/emit/lower.cpp`（两处 `call_indirect` 发射改为 `resolve_fn` 形式）；
   `src/codegen/emit/render.cpp` 非 runtime stub 改为 `resolve_fn`。
6. 生成器：`apps/age-engine/scripts/gen_win32_shims.py`（+ `dynamic_exports.tsv` → 生成
   `win32_dynamic_exports.{hpp,cpp}`）；`age_engine_body_emit_gen`（生成 `guest_dispatch_table.cpp`
   含 5,550 项 + signature tag）；`CMakeLists.txt` 加入新生成源文件和 `dynamic_dispatch.cpp`
   到对应 target。
7. `apps/age-engine/src/runtime/win32/kernel32.cpp` + `shim/contracts/implemented.tsv`：
   `GetProcAddress`、`EncodePointer`、`DecodePointer`、`Tls*`、`Fls*` 语义实现与模块句柄反查；
   同步 `implemented.tsv` 并重跑生成器（stub 移除）。
8. `apps/age-engine/tests/body_emit_guard.cpp`（78 处 `call_indirect` 期望串迁移）、
   `tests/runtime_l0_guard.cpp`（新增以下守卫）、`generated/` 重新生成。

### 建议的新增具名守卫（本次未写、未跑）

- `GetProcAddress`：
  - `GetProcAddress(GetModuleHandleW(L"KERNEL32.DLL"), "FlsAlloc")` 返回
    `[kDynamicShimBase,kDynamicShimEnd)` 内、16 落位对齐的值；重复查询同值；
  - 同一函数经 `EncodePointer` 再 `DecodePointer` 逐位还原；
  - 未知导出名、未知模块句柄、`lpProcName=0`、不可读字符串 → 返回 0 且
    `last_error == 127`；成功不覆盖原 `last_error`；
  - `GetProcAddress` 返回的地址不是 guest 内存映射（不 dereference）。
- `rt::resolve_fn<Fn>`：
  - 动态 shim 句柄 + 匹配 `Fn`（`std::uint32_t(std::uint32_t)`）→ 返回可调用指针，
    调用 `FlsAlloc`/`FlsSetValue`/`FlsGetValue`/`FlsFree` 往返正确（index/值/BOOL）；
  - `.text` 静态目标（挑一个已生成的无参/单参函数）→ `resolve_fn<Fn>(EA)` 调用结果与直接
    `guest_fn_EA(...)` 一致；含 `double`/`uint64_t` 返回或参数的代表函数各一；
  - 签名不匹配（错误 arity/错误返回类型）→ 子进程 death test 验证 stderr 含
    `expected_sig/got_sig` 且 `SIGABRT`；未知目标（0、image 内非入口数据地址、动态区间内
    未对齐值）同样 loud abort；
  - `__mtinit` 实跑：`age_engine_boot` 不再停在 `0x4F0D0F/0x4F0E04/0x4F0E06`，能继续走过
    FLS 初始化（以实际新停点记录）。

---

## 9. 风险 / 边界备注

- **IAT 未物化**：生成器对直接导入调用发射 `rt::shim_*`，但 guest 若把 IAT 槽值读进寄存器
  （如 `mov eax,[0x51d250]; call eax`，或未来回退分支），当前内存里是 PE 原始 import hint/name
  RVA（例如 `0x51d148` 内容 `0x1c19ea`），不是 code/shim 地址。完整方案可让 boot_loader 在映射
  后把所有已实现导入的 IAT 槽写成 `kDynamicShimBase + index*stride`（动态导出表同时包含全部
  已实现导入），这样 `call_indirect`/`resolve_fn` 对 IAT 取值也能命中动态表；否则这类路径
  目前会按设计 loud abort。
- **AGERC.DLL**（`0x0048E730` 查询 `_GetInstance@0/_ShowDialog@12/_OperateMenu@16`）是真实 guest
  DLL，不是 WinAPI 动态导出；需要单独的 guest DLL 装载/执行与导出 EA 解析方案（`LoadLibraryA`
  也尚未实现），不要把它误塞进 WinAPI dynamic shim 表。
- **运行期计算名字**：`0x00422AB0` / `0x0042FEF0` 的 `GetProcAddress` 名由 manual 函数
  `0x0041B640` 产生，静态不可枚举；未注册名按 127 返回是正确 fail-closed 行为。
- **并发/多线程**：`resolve_fn` 只读静态表，无锁；`ThreadCtx*` 通过 `current_thread()`
  （`thread_local g_active_thread`）在 boundary wrapper 内绑定；FLS/TLS 值表按 §3.6 惰性扩容，
  若以后 guest 真建多线程，需要每个 ThreadCtx 独立扩容。
- **`call_indirect` 兼容残留**：最终删除 `call_indirect` 模板和非 runtime stub 后，请确认
  `generated/support.hpp` 无旧字符串残留；`body_emit_guard.cpp` 是生成器输出的契约测试，
  必须与 emitter 同步改，否则会红。
- 本报告所有读数来自只读命令（`grep`/Python 解析生成物与 PE、`ndisasm -b 32` 反汇编
  `__mtinit` 0x4F0CE5 区域）；未修改任何仓库跟踪文件，未运行 `cmake --build`。
