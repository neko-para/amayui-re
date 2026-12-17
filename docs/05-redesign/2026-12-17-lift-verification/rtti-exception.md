# rtti-exception — 核实报告（2026-12-17）

工作树：`/Users/nekosu/Documents/Projects/amayui-re`（macOS arm64，`main`）。
只读核实；目标源 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（PE32 x86，sha256 见语料头）。
所有命令/读数均在 **2026-12-17（Asia/Shanghai）** 执行；命令默认在本工作树根目录。
一次性脚本在 `.tmp/redesign-verify/rtti-exception/`。

---

## 0. 结论摘要（先看这个）

| 待确认问题 | 结论 | 关键证据 |
|---|---|---|
| `___RTtypeid` / `___RTDynamicCast` 定义在哪里、是否 collapsed | **[已核]** 二者都在镜像内的**静态 CRT（vcruntime）**，且都被折叠：`___RTtypeid` = 0x4EE490（0x7D 字节）、`___RTDynamicCast` = 0x4EE7A5（0x140 字节）；同区还有 `FindCompleteObject` 0x4EE50D、`PMDtoOffset` 0x4EE523、`FindMITargetTypeInstance` 0x4EE547、`FindVITargetTypeInstance` 0x4EE64F。导入表无 `MSVCR*`/`MSVCP*` ⇒ 静态 CRT | `corpus/...lst` 0x4EE490 / 0x4EE7A5 的 COLLAPSED 行；`grep "Imports from"` 列表无 MSVCR |
| 谁调用它们 / 各几个调用点 | **[已核]** `___RTtypeid`：**1** 处（0x4C87EF）；`___RTDynamicCast`：**2** 处（0x4C8815 与 **0x50DF1E**，后者在 collapsed 的 `Concurrency::details::SchedulerProxy::CreateOversubscriber` 里，审计漏掉）；`type_info::operator==`：**3** 处（0x4C87FD、0x4F05F8、0x50C5FD） | PE `.text` 全字节 `E8 rel32` 扫描（`scan_refs.py`）；逐处 capstone 重解码确认 |
| `sub_4C87B0` 属于什么子系统（审计说 Concurrency 调度器） | **[反证审计]** `sub_4C87B0` 是 `live2d::DDTexture` 虚表（0x52EDF8）第 5 槽（+0x14）的成员函数；其 RTTI 操作数是 `live2d::DrawParam` / `live2d::DrawParam_D3D`，与 Concurrency 无关。IDA 的函数原型写成 `Concurrency::details::SchedulerProxy *` 来自 0x4C5AC0 一个 13 字节 setter 的**假符号名**（与 getter 0x4C5AD0 成对） | vtable 数据 0x52EE0C = `sub_4C87B0`；0x4C87F8/0x4C8808/0x4C880D 的 `??_R0?AVDrawParam...@live2d@@`；0x4C5AC0 字节 `55 8B EC 8B 45 08 89 41 78 5D C2 04 00`；review-r3 也先独立记到 "`sub_4C87B0` 属 `DDTexture` vtable" |
| 从 `_WinMain` / 正常游玩路径是否可达 | **[已核-静态下界]/[推断-运行期]** 存在一条从 `_WinMain@16` 到 RTTI 调用的静态链：`_WinMain@16 → sub_412290 → sub_4B4040 → sub_4B06D0 → sub_4B0360 → sub_4783D0 → [Live2DModelD3D vtable+12 = 0x4BD060] → sub_4C4320 → [DDTexture vtable+0x14 = 0x4C87B0] → ___RTtypeid 0x4C87EF / type_info::operator== 0x4C87FD / ___RTDynamicCast 0x4C8815`。运行期是否实际命中未在本轮测（不构建/不跑） | 见 §1.2；两个虚边都由对象 vtable 唯一确定；**第二轮 §5.2 已核：238/238 `.MOC` 含 type 70 DDTexture（合计 5047），ModelContext.this[12] 从 PartsData+0x10 拷贝，draw 循环会走该 vtable+0x14**；运行期直接命中仍待 probe（§5.6） |
| RTTI 数据 vs 运行时操作 | **[已核]** `??_R0` 1334 行 / **365** 个数据定义、`??_R4` 659 行 / **336** 个 COL 定义——这些是每个多态类 vtable 的配套数据；真正的**运行时操作**只有 1×`__RTtypeid` + 2×`__RTDynamicCast` + 3×`type_info::operator==`；`type_info::name()` 在镜像内完全不存在（无符号、无调用） | §1.3；`collect_syms.py`、`scan_refs.py`；审计给的 1334/659 是**行数**不是定义数 |
| `std::exception_ptr` / `current_exception` 是否"只见定义" | **[反证审计]** 链接进来的不只是定义：`std::current_exception` 有真实调用点 0x4FE85D（`_TaskCollectionBase::_RaisedException`）；大量 `__ExceptionPtr*` 有调用点；并且 CRT 静态初始化表把 `m_badAllocExceptionPtr` 的初始化函数 0x51C2A9 登记在 0x51D560，`__cinit` 启动时**无条件**执行它（→ `_InitBadAllocException` → `_CopyException`）。无游戏业务直接调用；启动期无条件执行（已核）；Concurrency 路径有调用点，但 PPL/MFSession 只在影片名含 WMV/MP4 时构造，本安装 171 部影片全 `.MPG` ⇒ **正常 MPG 不进入**（§5.3/§5.4） | §1.4/§5.3/§5.4；0x4EE1A1 的 `__cinit` 循环；0x51D560 = 0x51C2A9；0x51C2AE call `_InitBadAllocException`；`sub_487A80`/`sub_488DC0` 分支 |
| 与 §1.6 异常翻译的交互 | **[已核]** guest 的 `std::current_exception` 直接读 guest `_getptd()` 的 PTD `+0x88`/`+0x8c`/`+0x90`（分别为当前异常对象 / 当前 context / uncaught-nesting 计数；由 guest SEH/EH 运行时填充）；guest `__ExceptionPtr::_CopyException` 手工拼 `EHExceptionRecord`（`0xe06d7363`、magic `0x19930520`）并调 `_CallCopyCtor`/`_CxxThrowException`。如果新方案把 guest EH 运行时换成 host 异常，这些 guest 代码看不到 host 的当前异常，必须显式替换或让它兼容 guest PTD/EH 状态 | §1.5；0x50C912 的 `_getptd` 检查；0x50CA1F 的 `_CopyException` |
| `type_info::name()` / `what()` 等标准库可观察行为 | **[已核]** `type_info::name()` 无符号、无调用（VS2010 `type_info` vtable 只有 scalar deleting dtor）；`exception::what()` 存在（0x4E8782，0xD 字节）但只有 29 个 vtable 数据引用、**没有直接调用点**；虚拟调用未完全排除。`what()` 本体是 `return this[+4] ? this[+4] : "Unknown exception"`（字面量 0x52FDB0） | §1.6；`grep "what@"` 全为 `.data` 引用；`grep "name@type_info"` 0 命中 |
| 跨 host C++ ABI（MSVC x64 vs Itanium/AAPCS64） | **[推断]** host 侧结论相同：不能拿 host `type_info`/host RTTI/host 异常类型匹配或 host `type_info::name()` 代表 guest 类型；必须按 guest 的 MSVC x86 TypeDescriptor **名字**做匹配（`___TypeMatch`/`type_info::operator==` 都是 `_strcmp`）。两种 host ABI 只影响"如果替换为 host 实现"时的后端（MSVC `__CxxFrameHandler*`/`__RTDynamicCast` vs Itanium `__cxa_*`/`__dynamic_cast`/`__gxx_personality_v0`），不影响 guest 可见语义 | §1.7 |

---

> **第二轮追加（2026-12-17，§5）**：正常路径可达性已收紧——Live2D 的 `DDTexture`/`__RTtypeid`/`__RTDynamicCast` 在 TITLE/ADV 的正常 draw 路径上（**静态可达**；仓库既有运行记录只到 Live2D 渲染 / `SETL2DMOC` 进入，尚未直接观测 RTTI 命中）；**RTTI 必须支持**。`std::current_exception` 只在 PPL chore 异常路径，而 PPL/MFSession 只在影片名含 WMV/MP4 时构造；本安装 171 个影片全为 `.MPG`，正常路径不走 PPL（§5.3）。启动期 `_InitBadAllocException` 无条件运行但不是 PTD/current_exception；`FindHandler` 的 `std::bad_exception` 比较因全部 FuncInfo `pESTypeList=0` 静态上不可达。详见 §5。

## 1. 逐项核实

### 1.1 RTTI 运行时入口：定义、调用者、sub_4C87B0 的真实子系统

**定义（[已核]）**

```
$ grep -n "___RTtypeid\|___RTDynamicCast" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
322627:.text:004C87EF call    ___RTtypeid
322639:.text:004C8815 call    ___RTDynamicCast
383428:.text:004EE490 ; [0000007D BYTES: COLLAPSED FUNCTION ___RTtypeid. ...]
383433:.text:004EE7A5 ; [00000140 BYTES: COLLAPSED FUNCTION ___RTDynamicCast. ...]
```

- 定义在 `.text` 0x4EE490 / 0x4EE7A5，都是 `COLLAPSED FUNCTION` ⇒ **不能只靠 `.lst`/`.c` 看它们的体**；本轮用 `dis_ea.py` 按 PE 字节重解码。
- 它们紧邻 `__fpclass` 0x4EE3F3、`__fclose_nolock` 0x4EE8E5、`type_info::operator==` 0x4E6FE7、`exception::what` 0x4E8782、`_strcmp` 0x4EFBD0、`___TypeMatch` 0x4EFC8A、`___CxxFrameHandler3` 0x4E7094 等 CRT 函数。
- 镜像的 `Imports from ...` 列表里没有 `MSVCR*`/`MSVCP*`/`ucrtbase` ⇒ 这些是**静态链接的 CRT（vcruntime）**，不是外部 DLL 导入。
- `___RTtypeid` 的抛点：`push 0x54c90c`(`__TI2?AVbad_typeid@std@@`) 与 `0x54c8fc`(`__TI3?AV__non_rtti_object@std@@`)；`___RTDynamicCast` 的抛点：`push 0x54c990`(`__TI2?AVbad_cast@std@@`) 与 `0x54c8fc`。⇒ 这两个运行时在失败时确实会 `_CxxThrowException`。

**调用者（[已核]，PE 字节全 `.text` 扫描）**

`scan_refs.py` 对 `.text` 所有 `E8 rel32`（call）、`E9 rel32`（jmp）、`0F 8x`（jcc）、以及 immediates 做目标匹配（目标表 40 个 RTTI/exception_ptr 符号）。结果：

| 目标 | 调用点 EA | 所在函数 | 来源 |
|---|---|---|---|
| `___RTtypeid` 0x4EE490 | **0x4C87EF** | `sub_4C87B0`（`live2d::DDTexture` vtable +0x14） | 唯一 |
| `___RTDynamicCast` 0x4EE7A5 | **0x4C8815** | `sub_4C87B0`（同上） | 第 1 处 |
| `___RTDynamicCast` 0x4EE7A5 | **0x50DF1E** | `Concurrency::details::SchedulerProxy::CreateOversubscriber`（0x50DEFE，0xB6 字节，collapsed） | 第 2 处（审计漏） |
| `type_info::operator==` 0x4E6FE7 | **0x4C87FD** | `sub_4C87B0`（Live2D） | 第 1 处 |
| `type_info::operator==` 0x4E6FE7 | **0x4F05F8** | `FindHandler`（0x4F04C9，collapsed；比较 0x55A210 = `std::bad_exception` TypeDescriptor） | 第 2 处 |
| `type_info::operator==` 0x4E6FE7 | **0x50C5FD** | `std::tr1::_Ref_count_del_alloc<__ExceptionPtr,...>::_Get_deleter(type_info const&)`（0x50C5ED；比较 0x55B81C = `void(*)(__ExceptionPtr*)` TypeDescriptor） | 第 3 处 |

> **为什么审计只看到 1 个 `___RTDynamicCast` 点**：0x50DF1E 的调用在 `COLLAPSED FUNCTION` 里面；`.lst` 的折叠行不带指令，只有 PE 字节扫描才看得到。0x4F05F8 / 0x50C5FD 同理。

**`sub_4C87B0` 的真实归属（[已核]，反证审计 §2.7 / review-r2）**

- `.data` 0x52EDF4 是 `??_R4DDTexture@live2d@@6B@`（`live2d::DDTexture` 的 COL），0x52EDF8 是 `??_7DDTexture@live2d@@6B@` 虚表；表项：
  - +0x00 0x52EDF8 = `sub_4C8CD0`
  - +0x04 0x52EDFC = `sub_4C8A60`
  - +0x08 0x52EE00 = `sub_4C8320`
  - +0x0C 0x52EE04 = `sub_4C85A0`
  - +0x10 0x52EE08 = `sub_4C8BC0`
  - **+0x14 0x52EE0C = `sub_4C87B0`**
  - +0x18 0x52EE10 = `sub_4CDEE0`
  - +0x1C 0x52EE14 = `sub_4C8770`
  - +0x20 0x52EE18 = `sub_4C88B0`
  - 下一条 vtable 的 COL 在 0x52EE1C（`??_R4DDTextureContext@live2d@@6B@`）。
- `sub_4C87B0` 体内的 RTTI 操作数：
  - 0x4C87F7 `push eax`（`__RTtypeid` 的返回值）+ 0x4C87F8 `mov ecx, offset ??_R0?AVDrawParam_D3D@live2d@@@8`（`type_info::operator==` 的 `this` = `typeid(DrawParam_D3D)`），0x4C87FD 调用
  - 0x4C8808 `push offset ??_R0?AVDrawParam_D3D@live2d@@@8`（`__RTDynamicCast` 的 TargetType）
  - 0x4C880D `push offset ??_R0?AVDrawParam@live2d@@@8`（`__RTDynamicCast` 的 SrcType）
  - 0x4C8806 `push 1`（`isReference=1`）；0x4C8812 `push 0`（`VfDelta=0`）；0x4C8814 `push ebx`（inptr = a2）。
- RTTI 层次（供边界评估）：`DrawParam_D3D` 的 BaseClassArray = {DrawParam_D3D, DrawParam, LDObject}；`DrawParam` = {DrawParam, LDObject}；全部 `mdisp=0, vfdisp=-1, disp=0` ⇒ **单继承、无成员调整**。

**为什么 IDA 把它标成 Concurrency（[已核]）**

- `sub_4C87B0` 的 `.c` 签名是 `void __thiscall sub_4C87B0(int this, Concurrency::details::SchedulerProxy *a2, int a3, float *a4)`；这是 IDA 由被调函数符号倒推出来的。
- 0x4C8870 的 `call` 实际目标是 0x4C5AC0（PE 字节 `E8 4B D2 FF FF`，5+rel32 → 0x4C5AC0），`.lst` 把 0x4C5AC0 标成 `Concurrency::details::SchedulerProxy::SetQueueLength(uint)`（13 字节，collapsed）。
- 0x4C5AC0 的字节是 `55 8B EC 8B 45 08 89 41 78 5D C2 04 00` = `push ebp; mov ebp,esp; mov eax,[ebp+8]; mov [ecx+78h],eax; pop ebp; retn 4` —— **一个普通 setter**；紧邻 0x4C5AD0 是它的 getter `mov eax,[ecx+78h]; retn`。该地址属于 Live2D 函数区（首个 live2d vftable 0x4BC342、最后一个 0x4CF10C；0x4C5AC0 在此区间）。
- 结论：**IDA 对这个 13 字节 setter 的符号名/原型是不可靠的（符号冲突/ICF 或 FLIRT 误配）**；`a2` 的实际类型是 `live2d::DrawParam*`，`sub_4C87B0` 是 `live2d::DDTexture` 的 vtable 方法。审计 §2.7 的"Concurrency 调度器相关"、review-r2 的"Concurrency 的 `sub_4C87B0`"应更正。
- 审计附件 **review-r3-instructions.md 已经**独立写了 "`sub_4C1EA0` 的 caller `sub_4C87B0` 属 `DDTexture` vtable"（review-r3:372）——即审计内部本身就不一致；本轮独立证据支持 review-r3。

**与审计的异同**

| 项 | 审计 §2.7 / review-r2 | 本轮独立核 |
|---|---|---|
| `___RTtypeid` 调用点 | 0x4C87EF | 同（唯一） |
| `___RTDynamicCast` 调用点 | 0x4C8815 | **多 1 处 0x50DF1E（Concurrency）** |
| `sub_4C87B0` 子系统 | Concurrency 调度器 | **live2d::DDTexture**（Concurrency 的 dynamic_cast 在 0x50DF1E） |
| `type_info::operator==` 运行时调用 | 未计 | **3 处**（0x4C87FD / 0x4F05F8 / 0x50C5FD） |
| 可达性 | 待核（Concurrency 路径） | Live2D 路径**静态可达**（见 §1.2）；Concurrency 路径仍待核 |

---

### 1.2 从 `_WinMain` / 正常游玩路径的可达性（静态下界）

**已核的静态调用链（直接调用用 `.lst`/字节；两处虚调用由 vtable 唯一确定）**

1. PE 入口 = 0x4EDBDE（`start`，0x4EDBDE `call 0x5044c4; jmp 0x4EDA71`）→ `___tmainCRTStartup` 0x4EDA71 → 其中 0x4EDB59 `call __cinit`。`__cinit` 0x4EE154 在 0x4EE1A1 起遍历 0x51D520..0x51D564（XCU 初始化表）。[已核]
2. `_WinMain@16` 0x4BA890 调用 `sub_412290`（`call sub_412290` @0x4BB517）；`sub_412290` 调用 `sub_4B4040`（@0x4127E2 等 8 个调用方之一）；`sub_4B4040` 调用 `sub_4B06D0`（@0x4B40C4）；`sub_4B06D0` 调用 `sub_4B0360`（@0x4B0A3E 等）；`sub_4B0360` 调用 `sub_4783D0`（@0x4B064C）。[已核]（`impact sub_4B06D0 --up --depth 6` 里 `_WinMain@16` 出现在深度 3；逐层 `callers` 复核）
3. `sub_4783D0`（游戏侧 Live2D 帧绘制包装，`.c` 92303–92339）在 0x478462 `mov eax,[edx+0Ch]` / 0x478465 `call eax` 对 `[esi]`（模型对象）的 vtable +0xC 调用；模型对象由 `sub_478330` → `sub_4BD0A0` → `sub_4BCEB0` 创建，`sub_4BCEB0` 在 0x4BCF.. 写 `*this = &live2d::Live2DModelD3D::vftable`（vtable 0x52E4FC），第 3 槽（0x52E508）= `sub_4BD060`。[已核]
4. `sub_4BD060` 0x4BD060（Live2DModelD3D vtable+0xC）→ `sub_4C4320`（@0x4BD067）。`sub_4C4320` 在 0x4C4393 `mov edx,[ecx]`、0x4C4395 `mov eax,[edx+14h]`、0x4C439A `call eax`：对 `this[12]`（`ModelContext +0x30` = `LDVector<IDrawData*>`）的某个元素调用 vtable +0x14。[已核]
5. `IDrawData` 是 `DDTexture` 的基类（`??_R2DDTexture@live2d@@8` 数组 = {DDTexture, IDrawData, ISerializableV2, LDObject}）。DDTexture 虚表 +0x14 = 0x4C87B0 是**唯一**把 0x4C87B0 写进数据的 vtable 槽（grep 全 `.lst` 只有 0x52EE0C）。因此该元素是 DDTexture 实例时，这条边落到 `sub_4C87B0`。[推断，基于唯一数据引用]
6. `sub_4C87B0` 在 0x4C87EF/0x4C87FD/0x4C8815 发 RTTI 调用。[已核]

**对象创建路径（与上面的绘制路径配套）**

- `sub_4BCEB0`（Live2DModelD3D 构造）由 `sub_4BD0A0` 调；`sub_4BD0A0` 由 `sub_478330` 调；`sub_478330` 由 `sub_4A1860` 调；`sub_4A1860` 由 `sub_427BA0` 调。
- `sub_427BA0` 是 **Live2D 模型文件装载函数**：`sub_4A1860(...)` 失败时 `_CxxThrowException` 抛 `Command_ShowMessage_Exception`（消息 `L2Dモデルファイル %s の読み込みに失敗しました`）。其地址由 `T_Command` 构造器 `sub_415640` 在 0x417294 存到 `[esi+0xA5DA0]`（函数指针）。
- `sub_415640` 由 `_WinMain@16` 在 0x4BAA2E 调用（`_WinMain` 内 T_Command 构造）。
- 因此：**模型创建 + 模型文件装载都是正常引擎路径；绘制路径 `sub_4B0360→sub_4783D0→Live2DModelD3D vtable+0xC` 也走同一套 `sub_4B0360` 场景命令发射器。** [已核-静态]

**结论与边界**

- 静态上（下界）Live2D 的 RTTI 调用从 `_WinMain` 可达。虚边只有两处（`sub_4783D0` 的模型 vtable+0xC；`sub_4C4320` 的 draw-data vtable+0x14），目标都是已核的 Live2D 类 vtable 槽。
- **运行期是否命中**：[待核]。本轮不允许构建/跑全量测试，未做运行期 trace。仓库已有观察可作为线索（不是本轮读数）：
  - `data/requirements/01M7372BPVGBD247KAGHB53YK7.md` 记 `0x47843A-0x47847B` 每帧走 `CreateStateBlock(D3DSBT_ALL) → Live2D draw → Apply → Release`；
  - `data/requirements/01M6GJMENJ8XEK4ZPTA768YBPW.md` 记 ADV 足迹有 Live2D opcode（`0x341/0x345/0x34e/0x352`），且 `01M6H6G7FN5BAAJPPQYQEB2M27` 记 TITLE 三张 2048² PNG 是 Live2D 图集页、Live2D 渲染正确。
  - `docs/03-emulator/platform-effort.md` §3.8 仍把 "Live2D 的 draw 走哪套（Live2DModelD3D vs DDTextureContext）" 列为 `<待核>`；但本轮已核 `Live2DModelD3D` 的构造（0x4BCEB0）与游戏包装 `sub_478330` 的连接，以及 `DDTexture` 是 `IDrawData` 子类。
- **还需要什么运行期验证**：在 AOT/新执行器上跑一次加载 Live2D 模型的 ADV/TITLE 场景，在 0x4C87EF / 0x4C87FD / 0x4C8815 下断点或计数；同时确认 `ModelContext +0x30` 的 draw-data 表里至少一个元素是 DDTexture（即游戏模型文件含该 draw-data 类型）。在此之前，"正常游玩必命中"应写成静态可达 + 待运行期确认。

**Concurrency 的 `___RTDynamicCast`（0x50DF1E）**

- `sub_50DEFE` 是 `ISchedulerProxy`/`UMSSchedulerProxy` vtable 里的 `CreateOversubscriber`（数据引用 0x53A6EC、0x53A734；虚调用，不是直接 call）。参数：inptr=`[ebp+8]`（`Concurrency::IExecutionResource*`），vfDelta=0，SrcType=0x55B874 (`IExecutionResource`)，TargetType=0x55B840 (`details::ExecutionResource`)，isReference=0（指针转换，失败返回 null）。失败时（0x50DF2C 起）构造 `std::invalid_argument("pExecutionResource")`（ThrowInfo 0x5481B8）并 `_CxxThrowException`。
- 层次：`ExecutionResource` = {ExecutionResource, IExecutionResource}，单继承、mdisp=0。
- 是否可达：该函数是 oversubscription 路径（同一 PPL 里还有 `InternalContextBase::Oversubscribe(bool)` 0x4FDD82、`ThreadScheduler::ManageOversubscribers` 0x50B1FD）。PPL/Concurrency 被 **MFSession** 使用（§1.4），但 MFSession 只在影片名含 `WMV`/`MP4` 时构造；本安装 171 部影片全为 `.MPG`，正常路径走 DirectShow（§5.3 更正）⇒ **正常 MPG 下不进入 PPL scheduler，`CreateOversubscriber` 应为 0**；probe 与条件见 §5.3/§5.6。
- 这条与 Live2D 的 `sub_4C87B0` **不是同一个函数**；审计把两条混成了一条。

---

### 1.3 RTTI 数据存在 ≠ 运行时被调用

**数据计数（[已核]）**

| 记号 | 行出现次数 | 数据定义数 | 说明 |
|---|---:|---:|---|
| `??_R0` TypeDescriptor | 1334 | **365**（`dd offset ??_7type_info@@6B@`） | 每个有 RTTI 的类型的 TypeDescriptor 数据；被 `??_R4` / `??_R2` / `??_R3` 等引用，也被 vtable COL 间接引用 |
| `??_R4` COL | 659 | **336**（`dd` 定义） | 每个多态类的 COL（`vtable[-1]` 指向它）；运行时 `__RTtypeid`/`__RTDynamicCast` 经 `vtable[-1]` 取它 |
| `type_info` 文本行 | 393 | — | 含注释/引用，不是操作计数 |

> 计数里若按"唯一 symbol token"切会多出 30 多个**带 `_<addr>` 后缀的伪重名**（IDA 对同名符号的区分），所以这里只把"数据定义数"当定义数；审计的 1334/659 是原始行数。

> 审计的 1334/659 是 `grep` 行数；`??_R0` 数据定义 365、`??_R4` 336。vtable 的 RTTI 指针（`vtable[-1] = COL`）不等于任何 `dynamic_cast`/`typeid` 调用——这是所有多态类都有的 ABI 数据。

**运行时操作清单（[已核]，全 `.text` 字节扫描 + capstone 复核）**

| 操作 | 调用点 EA | 所在函数 | 参数/语义 | 可达性 |
|---|---|---|---|---|
| `__RTtypeid` | 0x4C87EF | `sub_4C87B0`（Live2D DDTexture） | a2 = `DrawParam*`（动态类型 `DrawParam_D3D`）；读 a2 的 vtable→COL→TypeDescriptor | Live2D 路径静态可达；运行期待核 |
| `type_info::operator==` | 0x4C87FD | `sub_4C87B0` | 比较 `typeid(*a2)` 与 `&typeid(DrawParam_D3D)`；实现是名字 `_strcmp`（从对象 +9 起，即跳过前导 `.`） | 同上 |
| `__RTDynamicCast` | 0x4C8815 | `sub_4C87B0` | `(a2, 0, &TD(DrawParam), &TD(DrawParam_D3D), 1)`；isReference=1，单继承 | 同上；同一路径上 `typeid==` 已成立，运行时不会失败抛 `bad_cast` |
| `__RTDynamicCast` | 0x50DF1E | `SchedulerProxy::CreateOversubscriber` | `(IExecutionResource*, 0, &TD(IExecutionResource), &TD(ExecutionResource), 0)`；isReference=0，单继承 | [待核] oversubscription 路径 |
| `type_info::operator==` | 0x4F05F8 | `FindHandler`（guest EH 运行时） | 与 0x55A210 (`std::bad_exception` TypeDescriptor) 比较；通用 catch 匹配不靠它（见 §1.5） | **第二轮 §5.5 更正**：仅在异常规格违例（`PTD+0x94` 非空）分支；本镜像 544 FuncInfo 的 `pESTypeList` 全 0 ⇒ 静态上不触发；通用 type 匹配是 `___TypeMatch` |
| `type_info::operator==` | 0x50C5FD | `_Ref_count_del_alloc<__ExceptionPtr,...>::_Get_deleter` | 与 0x55B81C（`void(*)(__ExceptionPtr*)`）比较；`std::get_deleter` 路径 | [推断] 仅 `get_deleter` 被调用时到；无直接调用证据 |
| `type_info::name()` | — | — | 镜像内无此符号、无调用 | 不可达（未链接） |
| `std::type_info` 虚调用 | — | — | vtable 0x52FD5C 只有 scalar deleting dtor 0x4E6FC6；没有 `name()`/`operator==` 虚槽 | — |
| `exception::what()` 直接调用 | — | — | 只有 29 个 vtable 数据引用；无直接 call | [待核] 虚拟调用未完全排除 |

**关于 `type_info::operator==` 的实现（[已核]）**

`0x4E6FE7`（32 字节）：
```
8B FF; 55; 8B EC; 8B 45 08; 83 C1 09; 51; 83 C0 09; 50; E8 D4 8B 00 00; F7 D8; 59; 1B C0; 59; 40; 5D; C2 04 00
```
→ 对 `this` 和 `arg` 的 `+9` 做 `_strcmp`（0x4EFBD0），相等返回 1。TypeDescriptor 名字字符串在对象 +8，且以 `.` 开头；比较从 +9 开始（跳过 `.`），对两侧结果等价。**这是按名字（不是按类型地址）比较**。

**为什么有 1334 个 `??_R0` 却没有 1334 个操作**：TypeDescriptor 被每个含 RTTI 的 vtable 的 COL 以及 `??_R2`/`??_R3`/CatchableType 引用，是**数据**；只有编译器发出的 `typeid(多态对象)`/`dynamic_cast`/`type_info::operator==` 以及 EH 运行时的类型匹配才会**执行**它。本轮运行时操作只有上表 6 个调用点（3 种）。

---

### 1.4 `std::exception_ptr` / `std::current_exception` / 重抛

**镜像内出现的符号（[已核]）**

```
std::current_exception(void)                                 0x4FE7B9  (collapsed 0x18)
std::tr1::shared_ptr<__ExceptionPtr> ...                     0x50C6B1 等
__ExceptionPtr::__ExceptionPtr(EHExceptionRecord const*,bool) 0x50C332
__ExceptionPtr::~__ExceptionPtr()                            0x50C46C
__ExceptionPtr::_CopyException(...)                          0x50CA1F
__ExceptionPtr::_CurrentException()                          0x50C912
__ExceptionPtr::_RethrowException()                          0x50C4D0
__ExceptionPtr::_CallCopyCtor(...)                           0x50C2BA
__ExceptionPtr::_BadAllocException()                         0x50C8BC
__ExceptionPtr::_InitBadAllocException()                     0x50CBB1
__ExceptionPtrCreate / Destroy / Copy / Rethrow / CurrentException 0x50C67F / 0x50C86A / 0x50C8E1 / 0x50C694 / 0x50CB73
_DeleteExceptionPtr                                          0x50C66C
`dynamic atexit destructor for 'std::tr1::shared_ptr<__ExceptionPtr> __ExceptionPtr::m_badAllocExceptionPtr'` 0x51C423
```

- **没有** `std::rethrow_exception`、`std::make_exception_ptr`、`std::nested_exception`、`std::exception_ptr` 这些符号（`grep -c` 全 0；`.lst`/`.c` 均 0）。VS2010 的 `std::exception_ptr` 实现是 `std::tr1::shared_ptr<__ExceptionPtr>` 的别名（由 `std::current_exception` 返回类型和 `shared_ptr<__ExceptionPtr>` 符号可见）。
- 重抛的 guest 入口不是 `std::rethrow_exception` 符号，而是 0x4FE7D1（IDA 的 `unknown_libname_18`，0x2E 字节），内部 `__ExceptionPtrRethrow(0x50C694)` + `__ExceptionPtrDestroy`。

**调用点（[已核]，PE 字节扫描；括号内为所在函数）**

| 调用点 | 被调 | 所在函数/说明 |
|---|---|---|
| 0x4FE85D | `std::current_exception` 0x4FE7B9 | `_TaskCollectionBase::_RaisedException` 0x4FE813（Concurrency） |
| 0x4FE796 | `__ExceptionPtrCreate` 0x50C67F | `unknown_libname_17` 0x4FE77F（= `std::current_exception` 的内部实现帮助函数） |
| 0x4FE7A9 | `__ExceptionPtrCurrentException` 0x50CB73 | 同上 |
| 0x4FE7E5 | `__ExceptionPtrRethrow` 0x50C694 | `unknown_libname_18` 0x4FE7D1（重抛入口） |
| 0x4FE7F2、0x4FE9A0、0x4FE9DD | `__ExceptionPtrDestroy` 0x50C86A | 前者在 `unknown_libname_18`，后两者在 `_TaskCollectionBase::_RethrowException` 0x4FE976 |
| 0x4FE996、0x4FE9C7 | `__ExceptionPtrCopy` 0x50C8E1 | `_TaskCollectionBase::_RethrowException` 0x4FE976 |
| 0x4FE778 | `__ExceptionPtrDestroy` 0x50C86A | `sub_4FE775`（异常清理把 `__ExceptionPtrDestroy` 当析构；被 0x51B96A/0x51B98E/0x51B9B1 的 cleanup chunk 跳入） |
| 0x51C2AE | `__ExceptionPtr::_InitBadAllocException` 0x50CBB1 | 静态初始化器 `sub_51C2A9`（XCU 表项 0x51D560） |
| 0x50CBF0 | `__ExceptionPtr::_CopyException` 0x50CA1F | `_InitBadAllocException` 0x50CBB1 |
| 0x50C452、0x50C589 | `__ExceptionPtr::_CallCopyCtor` 0x50C2BA | `__ExceptionPtr::__ExceptionPtr` 0x50C332 / `_CopyException` 内部 |
| 0x50C99C | `__ExceptionPtr::__ExceptionPtr` 0x50C332 | `__ExceptionPtr::_CurrentException` 0x50C912 |
| 0x50CA9A、0x50CAF6 | `__ExceptionPtr::__ExceptionPtr` 0x50C332 | `_CopyException` |
| 0x50C9E4、0x50CB45 | `__ExceptionPtr::_BadAllocException` 0x50C8BC | `_CurrentException` / `_CopyException` |

**启动期静态初始化（关键反证，[已核]）**

- `.data` 0x51D520..0x51D564 是 C++ 动态初始化函数指针表（末尾 0x51D564=0）。其中 **0x51D560 = 0x51C2A9**。
- `__cinit` 0x4EE154 在 0x4EE1A1 起循环：`eax=0x51D520; esi=0x51D564; ... call eax` —— 对每个非空项调用。
- 0x4EDB59 `call __cinit` 在 `___tmainCRTStartup` 0x4EDA71 里；PE 入口 0x4EDBDE 的 `start` 先 `call 0x5044c4` 再 `jmp 0x4EDA71`。
- 0x51C2A9 的代码：`push 0x55F170; call 0x50CBB1` → `_InitBadAllocException(&m_badAllocExceptionPtr)`；随后把 0x51C423（`atexit` 析构）登记到 `_atexit`。
- `_InitBadAllocException` 0x50CBB1：在栈上构造 `std::bad_alloc`（vtable 0x51DD7C），`push 0; push 0x544044 (__TI2?AVbad_alloc@std@@); push &obj; push dest; call 0x50CA1F (_CopyException)`。`_CopyException` 0x50CA1F 在栈上拼一个 `EHExceptionRecord`：`ExceptionCode=0xe06d7363`、`ExceptionInformation[0]=0x19930520`（若 ThrowInfo 有 8 位则 0x1994000）、`ExceptionInformation[2]=ThrowInfo`，再 `call 0x50C332 (__ExceptionPtr::__ExceptionPtr(EHExceptionRecord*,bool))`。成功路径不抛；失败路径（`__malloc_crt` 为 null）构造 `std::bad_alloc` 并 `_CxxThrowException`（0x4e8a6e）。
- 启动路径同时登记 `atexit` 析构 0x51C423（`shared_ptr<__ExceptionPtr>` 释放 → `__ExceptionPtr::~__ExceptionPtr` 0x50C46C → `_DeleteExceptionPtr`）。
- 因此：**每次正常进程启动都会执行 guest 的 `__ExceptionPtr` / `shared_ptr` / `_CopyException` / `_CallCopyCtor` 机制，并在退出时执行清理**；这不是"只见定义"。

**Concurrency 使用线索（[已核-静态]）**

- `sub_4237B0`（`T_Command` 构造器 `sub_415640` 在 0x416AF6 存到 Engine+0xA58D8 的函数指针 = **opcode 0x20F play-movie 的 handler**）→ `sub_488DC0` → `sub_485620`（**MFSession 构造器**；它在 0x485681 `call _TaskCollection::_TaskCollection`，并在对象 +1048 建 `_TaskCollection`、+1168 建 `unbounded_buffer<bool>`）的直接 call（@0x488F24）。`sub_4237B0` 本身没有直接调用方，只有 `sub_415640` 这一处取址（[已核-静态]）⇒ PPL 任务集合**出现在一个被登记到 T_Command 对象的回调里**，不是链接器未引用的死代码；该回调是 **opcode 0x20F（play-movie）的 handler**（Engine+0xA58D8；第二轮 §5.3 已核），正常启动会走到它。**但第二轮更正**：`sub_488DC0` 的 MFSession/PPL 分支只在影片名含 `WMV`/`MP4` 时；本安装 171 部影片全为 `.MPG`，`LOGO.MPG` 走 DirectShow，**不构造 MFSession/PPL**。运行期直接命中 TaskCollection 计数仍 [待核]，但按分支应为 0。
- `_TaskCollectionBase::_RaisedException` 0x4FE813 的调用方（字节扫描）：0x4EAC5C（`Concurrency::details::_TaskCollection::_RaisedException` 0x4EAC54）与 0x4ECA11（`_UnrealizedChore::_StructuredChoreWrapper` 0x4EC964）。`_TaskCollectionBase::_RethrowException` 0x4FE976 的调用方：0x4EB1F4（`_TaskCollection::_Reset`）、0x4EB5BD（`_StructuredTaskCollection::_Abort`）。
- ⇒ 如果 PPL 任务里抛异常，`std::current_exception`（0x4FE85D）与重抛/销毁路径会被执行。是否实际抛异常 [待核]；但 **current_exception 不是"无调用"**。

**与审计的差异**

- 审计 §2.7："`std::exception_ptr`/`current_exception` 只见定义/内部符号，无业务调用证据（待核实）"。
- 本轮：[已核] 有 0x4FE85D 的 `current_exception` 调用点、有 0x4FE7D1 重抛包装调用点、有启动期 0x51C2A9 无条件初始化。仍然**没有游戏业务代码直接调用**；但"只见定义"不成立，且新方案必须处理启动期与 PPL 内部路径。

---

### 1.5 与 §1.6 异常翻译的交互

**guest 实现依赖 guest EH/PTD 状态（[已核]）**

- `std::current_exception` 0x4FE7B9（0x18 字节）：
  ```
  push [ebp+8]; call 0x4FE77F (unknown_libname_17); mov eax,[ebp+8]; ...
  ```
  0x4FE77F（0x3A 字节）调用 `__ExceptionPtrCreate`（0x50C67F）与 `__ExceptionPtrCurrentException`（0x50CB73）。
- `__ExceptionPtrCurrentException` 0x50CB73 → `__ExceptionPtr::_CurrentException` 0x50C912。0x50C912 的关键动作：
  - 多次 `call 0x4F0B2E` = `__getptd()`（guest CRT per-thread data）；
  - 读 `[ptd+0x88]`（当前异常对象）与 `[ptd+0x90]`（uncaught/nesting 计数，必须为 0；0x50C93F `cmp [eax+0x90], edi` → `jne 0x50CA11`；PTD 的当前 context 是 `+0x8c`，不是 `+0x90`），并检查 CLR 异常码 `0xE0434F4D`、`0xE0434352`（.NET 异常）；
  - 用记录指针 `[ptd+0x88]` 作为参数 `call 0x50C332`（`__ExceptionPtr::__ExceptionPtr(EHExceptionRecord*, bool)`）；
  - 失败路径 `_CxxThrowException` 抛 `std::bad_alloc`。
- 字段标签（与 `tls-lifecycle.md` 一致）：`+0x88` = 当前异常对象，`+0x8c` = 当前 context，`+0x90` = uncaught/nesting 计数（必须为 0 才允许取当前异常）。
- 这些 PTD 字段由 guest 的 SEH/EH 运行时（`_CxxThrowException`/`__CxxFrameHandler3`/`RtlUnwind`）维护；新方案 §1.6 要把 guest EH 运行时替换成 host C++ 异常后，**host 的 throw 不会自动写入 guest PTD 的 +0x88/+0x8c/+0x90**（当前异常/context/计数）。
- `__ExceptionPtr::_CopyException` 0x50CA1F 也直接构造 `EHExceptionRecord`（见 §1.4），依赖 guest `_ThrowInfo` / `_CatchableType` 数据与 guest `_CallCopyCtor`（内部是 `0x4E7039` 的 thunk 跳到 CatchableType 的 copyFunction）。`_RethrowException` 0x50C4D0 / `__ExceptionPtrRethrow` 0x50C694 同样依赖 guest `_CxxThrowException` 语义。
- `std::bad_alloc` 等异常类型的 catch 匹配走 guest `___TypeMatch`（见 §1.6），不是 host 的 type_info。

**新方案必须明确的边界（事实 + 选项 + 影响；不代裁决）**

1. **启动期 `__ExceptionPtr` 构造**：
   - 现状：CRT 启动 XCU 表无条件执行 `_InitBadAllocException`。若新方案替换 guest EH 运行时且不处理这个初始化，启动就在 guest `__ExceptionPtr` 代码处失败/行为偏离。
   - 选项：(a) 把 guest `__ExceptionPtr*` 整套随 CRT 一起翻译（同时保留/模拟 guest `EHExceptionRecord`/`ThrowInfo`/`_CallCopyCtor` 等模型，至少在无在飞异常的路径）；(b) 识别该初始化器与 `__ExceptionPtr*` 符号，替换为 host 等价的 `m_badAllocExceptionPtr` 状态，且拦截所有对 `__ExceptionPtr*`/`current_exception`/重抛的调用；(c) 把这条路径列为显式 abort/跳过并登记，但会改变 `m_badAllocExceptionPtr` 的语义（`_BadAllocException` 回退路径依赖它），影响 `new` 失败/抛 `bad_alloc` 的行为。
2. **`std::current_exception` / 重抛**：
   - 现状：guest `_CurrentException` 读 guest PTD；`_RethrowException` 依赖 guest EH。
   - 若新方案用 host C++ 异常承载 guest 异常（统一 wrapper 或映射类型），必须在 guest `catch`/landing pad 中把 host 当前异常同步到 guest 可读的状态（至少写入 guest PTD 的 +0x88/+0x8c/+0x90，或让 `_CurrentException` 被 host 等价入口替换）。否则 PPL 异常路径里的 `current_exception` 会得到空/错误结果。
   - 若新方案用"统一 guest 异常对象 + catch-all + 手工匹配"（不依赖 host 类型 RTTI），则 exception_ptr 可以在 guest 侧用 guest 对象实现，但也必须处理 `_getptd`/PTD 状态与 rethrow 的 guest 语义。
3. **`std::bad_alloc` / copy ctor 抛出的异常**：`__ExceptionPtr::__ExceptionPtr` 在 `_CallCopyCtor` 失败时可走 `_BadAllocException` 或抛 `std::bad_alloc`；新方案对 `operator new` 失败/异常对象拷贝构造的异常语义仍需与 guest 一致。
4. **`EHExceptionRecord` 的可见性**：`_CopyException` 拼出的 `EHExceptionRecord` 是 guest CRT 内部结构；它不是 guest C++ 语义的一部分，但 `__ExceptionPtr`/`m_badAllocExceptionPtr` 直接依赖它。新方案应把它当"需要保留的 CRT 内部模型"或整体替换，不能假设"host 异常运行时映射"自动覆盖。
5. **异常类型匹配与 RTTI 的关系**：`___TypeMatch` 0x4EFC8A（0x5F 字节）用 `_strcmp`（0x4EFBD0）比较两个 CatchableType 的 TypeDescriptor **名字**（TypeDescriptor +8 的字符串）；指针相同是快速路径。`FindHandler` 0x4F04C9 在 0x4F05F8 只对 `std::bad_exception`（0x55A210）另做 `type_info::operator==` 特殊比较（**且只在异常规格违例分支，见 §5.5**）；通用 catch 匹配由**被抛类型的 ThrowInfo 里的 CatchableTypeArray**（编译器为被抛类型枚举可 catch 的基类 + PMD）驱动。⇒ 异常类型匹配**依赖 guest RTTI 数据/名字**，不是独立于 RTTI 的另一套东西。
6. **跨模块 RTTI**：RTTI 数据（COL/TypeDescriptor）用 32 位**绝对 guest 地址**（数据里是 `dd offset ??_R0...`，不是 RVA）；若新方案把 guest 模块装入 4G arena，需要做正常 guest 重定位/保持原 imagebase。类型比较按名字（`_strcmp`），所以 AGE.EXE 与 AGERC.DLL 的相同类型名可比较相等（即使 TypeDescriptor 地址不同）；`type_info::operator==` 跳过前导 `.` 的比较也不破坏这一点（两侧名都以 `.` 开头）。这一点影响 `LoadLibrary("AGERC.DLL")` 之后的跨模块 catch/RTTI 语义。
7. **`type_info::name()` 的可观察字符串**：guest 镜像里没有 `name()`，所以**当前二进制没有需要保持的 `type_info::name()` 行为**；但如果新方案用 host `type_info` 替代 guest RTTI，就必须知道 host 名称字符串在 MSVC x64 与 Itanium 上不同（见 §1.7），会引入 guest 可见差异。既然 guest `name()` 不可达，不应引入"host 名称"的边界，而应保持 guest TypeDescriptor 数据按 guest 规则比较。

**需要写入方案（不是裁决）**：§1.6 的 "`std::exception_ptr` / `current_exception` / rethrow ... 在 host 异常运行时中映射" 需要细化为上述 (1)(2)(3)；§3.1.1 的"异常只在标准库"清点也应加入"CRT 启动初始化与 PPL 内部使用 exception_ptr"这一来源；§3.2 的 "RTTI/dynamic_cast 是否可达" 应改为"Live2D 路径静态可达，需支持/明确 abort 边界"。

---

### 1.6 `type_info::name()` / 异常 `what()` 等标准库可观察行为

**`type_info::name()`（[已核]）**

- `grep -nE "name@type_info|type_info@@.*name|__std_type_info" corpus/...lst` → 0 命中（全文件）。
- `type_info` 的 vtable 只有一项：0x52FD5C `??_7type_info@@6B@ dd offset sub_4E6FC6`（scalar deleting dtor）；没有 `name()`/`operator==` 虚槽。
- ⇒ VS2010 静态 CRT 的 `type_info::name()` 未被链接（没有使用它的代码），**当前二进制不存在可观察的 `type_info::name()` 调用**。§3.2 不必为它设边界（但这是"当前镜像无使用"，不是"标准库永远没有"；新方案若引入 host `name()` 才需要重评）。

**`exception::what()`（[已核] + [待核]）**

- 定义：0x4E8782，0xD 字节（collapsed）：
  ```
  mov eax,[ecx+4]; test eax,eax; jne +5; mov eax,0x52FDB0; ret
  ```
  即返回对象 `+4` 的字符串指针，空则返回 `"Unknown exception"`（0x52FDB0）。
- `.lst` 里 `what@exception` 共 29 行，**全部是 `.data` 的 vtable 槽引用**（`std::exception` 及其派生类的 vtable），没有 `call ?what@...`。`.c` 里也没有 `what` 调用文本。
- [待核] 虚调用（`vtable+4`）在静态上未完全排除；本轮尝试用 capstone 对 `.text` 扫描虚拟调用失败（ctypes/capstone 段错误；见 §4），粗粒度字节模式有 468 个候选（绝大多数是 IOleWindow/COM 等对象的 +4 槽，不能归为 `what()`）。因此只能说：**没有直接调用；虚拟调用没有正面证据**。
- 若新方案把新增/业务可见的 `what()` 调用接到 host `std::exception::what()` 上，字符串会因 host 平台/编译器而不同；但 guest 的 `what()` 本体是 guest 代码 + guest 字面量，翻译后返回 guest 32 位 handle 即可保持 guest 行为。当前没有证据表明业务调用它。

**其他标准库可观察行为**：locale/time、`std::exception::what()` 之外如 `std::string` 等不在本 slice；本轮没有为它们取证。

---

### 1.7 跨 host C++ ABI：MSVC x64 vs Itanium/AAPCS64（平台口径更正，2026-12-17）

> 用户口径：win x64 与 macOS arm64 同等重要，没有"win 优先"；下面把两端都写清。前提：**拟议的生成物是 guest 语义的 host C++ 代码**；guest 代码/数据（RTTI 结构、TypeDescriptor、ThrowInfo、__ExceptionPtr 等）还是 MSVC x86-32 的 32 位数据。

| 面 | 宿主 MSVC x64（Windows） | 宿主 Itanium/AAPCS64（macOS arm64） | 对 guest 语义的影响 |
|---|---|---|---|
| `typeid(obj)` | host 编译器的 `type_info`/`__RTtypeid` 是 64 位版，COL/指针布局与 x86 不同；只对 host 类型有效 | `typeid` 用 vtable[-1] 的 typeinfo + `__cxa_*`；`__dynamic_cast` 走 Itanium RTTI | 不能拿 host RTTI 表示 guest 类；guest 类是 4G arena 里的数据，翻译器不恢复类层次（§1.9），host 编译器不知道 guest 类型 |
| `dynamic_cast` | host `__RTDynamicCast` 语义是 MSVC 64 位 RTTI；guest 的 MSVC x86 COL/BaseClassArray 是 guest 数据，不能直接喂 host | host `__dynamic_cast` + `__class_type_info` 体系，同样不能用 guest 的 MSVC 数据 | 两边都不能靠 host dynamic_cast；要么翻译 guest `___RTtypeid`/`___RTDynamicCast`（纯 guest 代码，读 guest RTTI 数据），要么写 guest 数据驱动的等价 helper |
| `type_info::name()` | 厂商/版本相关的装饰名（可能带 `.?AV...`，较新 MSVC 也可能 demangle 成 `class Foo`） | libc++abi 返回 mangled 名（`_Z...`），需 `__cxa_demangle` 才可读 | 两边字符串不同；**不能作为 guest 可观察语义**；guest 镜像里 `name()` 未链接（§1.6） |
| 异常类型匹配 | host catch 按 host `type_info`/`.xdata` 类型；MSVC x64 的 EH 是 SEH 表驱动 | host catch 按 Itanium `.gcc_except_table` + `__gxx_personality_v0` 的类型匹配 | 都不能直接做 guest 的 catch 匹配（guest 类型名是 MSVC 装饰名）；应按 guest TypeDescriptor 名字 + CTA/PMD 做，两端一致 |
| SEH/EH 元数据 | guest 的 x86 `FuncInfo`/`TryBlockMap`/`HandlerType`/`__CxxFrameHandler3` 与 host MSVC x64 的 x64 EH 格式不同；`__CxxFrameHandler*`、`RtlUnwind` 不可直接用 | Itanium 没有 SEH/`__CxxFrameHandler3`，靠 DWARF unwinder/`__gxx_personality_v0` | 方案已决定把 guest EH 元数据映射成宿主编译器生成的 landing pad/cleanup；两端都要做这个映射，不能指望"直接把 guest SEH 交给 host" |
| `std::exception_ptr`/current_exception/rethrow | host 版在 vcruntime 中，使用 host 的 per-thread EH 状态；`std::exception_ptr` 是 host 类型 | libc++abi 的 `std::current_exception` 用 `__cxa_eh_globals`、`__cxa_current_primary_exception`/`__cxa_rethrow_primary_exception` 等 | 如果 guest 异常映射成 host throw，`exception_ptr` 可由 host 承载（需要把 guest `__ExceptionPtr` 对象/接口替换为 host 等价物或加 handle 间接层）；如果 guest 异常保持"统一 guest 对象 + catch-all 手工匹配"，则 exception_ptr 应在 guest 侧实现，两端都不依赖 host ABI |
| `__ExceptionPtr` 的 guest 数据 | guest `std::tr1::shared_ptr<__ExceptionPtr>` 对象在 4G arena；不能用 host 指针/宿主标准库容器直接塞进去 | 同左 | 两端一致：guest 可见对象必须仍在 4G arena/32 位 handle；host 侧对象通过 handle 表间接 |
| 跨模块 RTTI | guest COL/TypeDescriptor 是 32 位绝对 guest 地址；host 重定位与 guest 重定位分开 | 同左 | 需要保持 guest imagebase/做 guest 重定位；类型比较按名字（`_strcmp`），跨模块一致 |

**结论（两端共同）**：
- **host ABI 差异不应泄露到 guest 语义**。当前 guest 的 RTTI/异常类型匹配在设计上就依赖"guest TypeDescriptor 名字 + guest 元数据"；保持这一点，MSVC x64 与 Itanium/AAPCS64 上生成物的 guest 可见行为可以一致。
- 只有"替换实现的后端"不同：MSVC x64 上若用 host C++ 异常/类型，需要 host MSVC 的 RTTI/EH 运行时；Itanium 上需要 libc++abi 的对应物。**建议（事实性选项，不是裁决）**：优先翻译 guest 的 RTTI/异常运行时，或写成只操作 guest 数据的 helper；不要引入 host `type_info::name()`/host catch 类型匹配。
- 若最终选"host 异常类型映射"（把 guest 异常类型映射到 host 异常类型），需要先有"guest 类型 → host 类型"的映射表；但 §1.9 明确"翻译器不以理解 C++ 类型/对象布局为输入"，且译后没有 guest 类的 host C++ 类型；因此这条路线与本方案自身前提冲突，须显式裁决（至少对 RTTI/异常类型匹配不能依赖它）。**这是需要在方案里写清的取舍。**

---

## 2. 仍未核 / 需要运行期（或别的设备）验证的

1. **[待核] Live2D RTTI 的运行期命中**：静态链从 `_WinMain` 可达；但未运行。需要在加载 Live2D 模型的 ADV/TITLE 场景对 0x4C87EF / 0x4C87FD / 0x4C8815 做 trace/断点。
2. **[第二轮 §5.2 已核] 游戏 Live2D 模型数据里有 DDTexture draw-data**：238/238 个 `.MOC` 都含 type 70 `DDTexture`（`46 32 <len> D_...`，合计 5047 处）；`sub_4C5050` 在 0x4C5248–0x4C5267 把 PartsData+0x10 的 IDrawData 指针拷到 `ModelContext+0x30`，`sub_4C4320` 的 draw 循环再调 vtable+0x14。运行期直接命中仍 [待核]（§5.6）。
3. **[第二轮 §5.3 更正] Concurrency 的 `CreateOversubscriber`（0x50DF1E）**：它是 oversubscription 虚方法；且 PPL 由 MFSession 使用，MFSession 只在影片名含 WMV/MP4 时构造；本安装全 MPG、走 DirectShow ⇒ **normal MPG 下应为 0**；条件路径 = WMV/MP4 + oversubscribe。probe 见 §5.6。
4. **[第二轮 §5.4 更正] `std::current_exception`（0x4FE85D）**：它只在 PPL chore 抛异常时走；而 normal MPG 不构造 MFSession/PPL ⇒ **正常路径应为 0**。条件路径（WMV/MP4）下错误是否抛入 task 仍 [待核]。启动期 `_InitBadAllocException` 用的是合成 EHExceptionRecord，不经过 `current_exception`/PTD（§5.4）。
5. **[待核] `exception::what()` 的虚拟调用**：未找到直接 `call`；虚拟分派是否存在于业务/CRT 未证明。需要运行期/更精细的模式分析（本轮 capstone 脚本段错误，见 §4）。
6. **[待核] 新方案在两套 host ABI 上的实际生成/运行**：本轮只做静态核实，没有构建；没有验证 MSVC x64 / macOS arm64 生成物对 guest RTTI/异常语义的实现。
7. **[待核] `type_info::name()` 在 AGERC.DLL 或其他模块中是否出现**：本轮只核 AGE.EXE；AGERC 按约定不在本轮展开。AGE.EXE 内无 `name()` 符号/调用。

---

## 3. 复跑命令与读数清单（2026-12-17）

> 全部在 `/Users/nekosu/Documents/Projects/amayui-re` 执行。工具：`node tools/disasm-fn.mjs`、`node tools/disasm.mjs`、系统 `cstool`/capstone（`/opt/homebrew/lib/libcapstone.dylib`）。一次性脚本：
> `.tmp/redesign-verify/rtti-exception/{collect_syms.py,scan_refs.py,dis_ea.py,vcall4.py}`。

| # | 命令 | 读数（要点） |
|---|---|---|
| 1 | `grep -n "___RTtypeid\|___RTDynamicCast" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` | 调用 0x4C87EF、0x4C8815；定义折叠 0x4EE490（0x7D）、0x4EE7A5（0x140） |
| 2 | `grep -nE "COLLAPSED FUNCTION (___RTtypeid|___RTDynamicCast|type_info::operator==|exception::what|std::current_exception)"` / `collect_syms.py` | 0x4EE490、0x4EE7A5、0x4E6FE7（32B）、0x4E8782（0xD）、0x4FE7B9（0x18） |
| 3 | `python3 .tmp/redesign-verify/rtti-exception/scan_refs.py`（PE `.text` 全字节 `E8/E9/0F8x` + 数据 4 字节指针扫描） | TEXT REFS 56 条：`__RTtypeid` 1（0x4C87EF）、`__RTDynamicCast` 2（0x4C8815、**0x50DF1E**）、`type_info::operator==` 3（0x4C87FD、0x4F05F8、0x50C5FD）；current_exception/ExceptionPtr 见 §1.4；数据引用 `what` 29 条、`??_R0`/`??_R4` 见下 |
| 4 | `sed -n '415236,415260p' ...lst` | DDTexture vtable 0x52EDF8，+0x14 = 0x52EE0C = `sub_4C87B0`；vtable 前 COL 0x52EDF4；下一条 0x52EE1C = DDTextureContext COL |
| 5 | `node tools/disasm-fn.mjs show sub_4C87B0` / `sed -n '322592,322714p' ...lst` | `sub_4C87B0` 调 `__RTtypeid` 0x4C87EF（a2）、`type_info::operator==` 0x4C87FD（&TD(DrawParam_D3D)）、`__RTDynamicCast` 0x4C8815（a2,0,&TD(DrawParam),&TD(DrawParam_D3D),1） |
| 6 | `node tools/disasm.mjs --at --ea 0x4C8870 --bytes 5` | `E8 4B D2 FF FF` → 目标 0x4C5AC0 |
| 7 | `python3 .tmp/redesign-verify/rtti-exception/dis_ea.py 0x4C5AC0 0x20` | `55 8B EC 8B 45 08 89 41 78 5D C2 04 00`（setter `[ecx+0x78]=arg`）；相邻 0x4C5AD0 getter `mov eax,[ecx+78h]` |
| 8 | `python3 .../dis_ea.py 0x50DEFE 0xB6` | `CreateOversubscriber` 0x50DF1E `__RTDynamicCast`；参数 0x55B874 (`IExecutionResource`)、0x55B840 (`ExecutionResource`)、isReference=0；失败抛 `std::invalid_argument`（ThrowInfo 0x5481B8） |
| 9 | `python3 .../dis_ea.py 0x4F04C9 0x375` / `0x4F05C0 0x60` | `FindHandler` 0x4F05F3 push 0x55A210（`std::bad_exception` TD），0x4F05F8 `type_info::operator==` |
| 10 | `python3 .../dis_ea.py 0x50C5ED 0x30` | `_Get_deleter` 0x50C5F8 push 0x55B81C（`void(*)(__ExceptionPtr*)`），0x50C5FD `type_info::operator==` |
| 11 | `python3 .../dis_ea.py 0x4EFC8A 0x5F` | `___TypeMatch` 对 TypeDescriptor 名字（+8）做 `_strcmp`（0x4EFBD0）；另有指针相等快速路径 |
| 12 | `python3 .../dis_ea.py 0x4E6FE7 0x20` | `type_info::operator==` 对 `this+9`/`arg+9` 做 `_strcmp`，返回等值 |
| 13 | `python3 .../dis_ea.py 0x4E8782 0xD` | `exception::what()`：`return this[+4] ? this[+4] : 0x52FDB0 ("Unknown exception")` |
| 14 | `python3 .../dis_ea.py 0x4FE813 0x80` | `_TaskCollectionBase::_RaisedException` 0x4FE85D `call 0x4FE7B9` (`std::current_exception`) |
| 15 | `python3 .../dis_ea.py 0x4FE7B9 0x18`、`0x4FE77F 0x3A`、`0x4FE7D1 0x2E` | `current_exception` → 0x4FE77F（`__ExceptionPtrCreate`/`__ExceptionPtrCurrentException`）；0x4FE7D1 重抛包装 → `__ExceptionPtrRethrow`/`Destroy` |
| 16 | `python3 .../dis_ea.py 0x4FE976 0x73` | `_TaskCollectionBase::_RethrowException`：0x4FE996/0x4FE9C7 `__ExceptionPtrCopy`；0x4FE9A0 `__ExceptionPtrDestroy`；0x4FE9CE call 0x4FE7D1 |
| 17 | `python3 .../dis_ea.py 0x50C912 0x10D` | `_CurrentException` 多次 `call 0x4F0B2E (__getptd)`；读 `[ptd+0x88]`（当前异常）/ `[ptd+0x90]`（uncaught 计数）；PTD 的 `+0x8c` 是当前 context（相关路径）；CLR 码检查；0x50C99C call 0x50C332；失败抛 `bad_alloc` |
| 18 | `python3 .../dis_ea.py 0x50CA1F 0x153` | `_CopyException` 构造 `EHExceptionRecord`：`0xE06D7363`、magic `0x19930520`/`0x1994000`、ThrowInfo；0x50CA9A/0x50CAF6 call 0x50C332；0x50CBF0 是 `_InitBadAllocException` 对它的 call |
| 19 | `python3 .../dis_ea.py 0x51C2A9` / `sed` 表 | 0x51D520..0x51D564 初始化表；0x51D560 = 0x51C2A9；0x51C2A9 `push 0x55F170; call 0x50CBB1`，0x51C2BA `_atexit(0x51C423)` |
| 20 | `python3 .../dis_ea.py 0x4EE154 0x97` | `__cinit` 0x4EE1A1 遍历 0x51D520..0x51D564 并 `call eax`；0x4EDB59 `call __cinit`（`___tmainCRTStartup` 0x4EDA71）；PE 入口 0x4EDBDE `start` |
| 21 | `node tools/disasm-fn.mjs impact sub_4B06D0 --up --depth 6` | 深度 3 含 `_WinMain@16`；闭包 20 节点（下界，230 个解不出目标的调用点） |
| 22 | `node tools/disasm-fn.mjs callers sub_4B06D0` / `sub_4B4040` / `sub_4B0360` / `sub_4783D0` / `sub_4BD060` / `sub_4C4320` | `_WinMain@16 → sub_412290 → sub_4B4040 → sub_4B06D0 → sub_4B0360 → sub_4783D0`；`sub_4BD060` 取址于 `Live2DModelD3D` vtable 0x52E508；`sub_4C4320` 由 `sub_4BD060` 调 |
| 23 | `sed -n '184505,184525p' ...lst` / `sed -n '314260,314305p' ...lst` | `sub_4783D0` 0x47845C/0x478465 对模型 vtable +8/+0xC 调用；`sub_4C4320` 0x4C4393/0x4C4395/0x4C439A 对 `[ecx]+0x14` 虚调用 |
| 24 | `sed -n '414780,414790p' ...lst` | `Live2DModelD3D` vtable 0x52E4FC，+0xC = 0x52E508 = `sub_4BD060` |
| 25 | `python3 .../dis_ea.py 0x4C2960` / `sed`（`sub_4C2960` .c 148096–148154） | `sub_4C2960` 写 `*this = &live2d::DrawParam_D3D::vftable`；`sub_4BCEB0` 写 `Live2DModelD3D::vftable`，`this[3]` = 该 DrawParam_D3D |
| 26 | `sed -n '464040,464050p' ...lst` | `DDTexture` BaseClassArray = {DDTexture, IDrawData, ISerializableV2, LDObject}；`DrawParam_D3D` = {DrawParam_D3D, DrawParam, LDObject}；`ExecutionResource` = {ExecutionResource, IExecutionResource}（均单继承） |
| 27 | `grep -c` 数据计数命令（`??_R0`/`??_R4`/`type_info`） | 1334 / 659 / 393 行；数据定义 365 / 336 / — |
| 28 | `grep -oE "Imports from ..."` | ADVAPI32/GDI32/IMM32/KERNEL32/OLEAUT32/SHELL32/USER32/VERSION/WINMM/d3d9/d3dx9_43/dxva2/imagehlp/ole32/EVR/MF/MFPlat/ADVAPI…；**无 MSVCR*/MSVCP*/ucrtbase** |
| 29 | `grep -nE "what@|name@type_info"` / `grep -c "rethrow_exception\|make_exception_ptr\|nested_exception\|std::exception_ptr"` | `what@exception` 29 行全为 `.data`；`name@type_info` 0；`rethrow_exception`/`make_exception_ptr`/`nested_exception`/`std::exception_ptr` 均 0 |
| 30 | `node tools/disasm-fn.mjs callers sub_427BA0` / `sub_415640` | `sub_427BA0` 0 直接调用方、1 取址于 `sub_415640`（T_Command 构造器，`_WinMain` @0x4BAA2E）；`sub_4A1860` 由它调用；`sub_4BCEB0` 构造 Live2DModelD3D |
| 31 | `node tools/disasm-fn.mjs callers sub_488DC0` / `show sub_488DC0` | `sub_4237B0/4246B0/424DA0/424FA0/4255E0` 调 `sub_488DC0`；`sub_488DC0` 直接 `call sub_485620`（**MFSession 构造器**）@0x488F24；`sub_485620` 在 0x485681 call `_TaskCollection::_TaskCollection`；`sub_4237B0` 取址于 `sub_415640`（0x416AF6）= opcode 0x20F handler |
| 32 | `node tools/disasm-fn.mjs show 0x50DEFE` 失败信息 | 0x50DEFE 是 collapsed `Concurrency::details::SchedulerProxy::CreateOversubscriber`（0xB6）；vtable 数据引用 0x53A6EC / 0x53A734 |

---

## 4. 边界与未做

- **没有改任何 tracked 文件**；没有构建产品、没有跑全量测试（`pnpm test`/`ctest`）、没有 commit、没有起子代理。
- 本 slice 只读/只分析；输出仅本文件与 `.tmp/redesign-verify/rtti-exception/` 下的一次性脚本/中间输出。
- **临时产物位置**：脚本与扫描输出在 `.tmp/redesign-verify/rtti-exception/`（`collect_syms.py`、`scan_refs.py`、`dis_ea.py`、`vcall4.py`、`refs.txt`、`refs.err`、`vcall4.txt`、`vcall4.err`）。开始时误在仓根生成的 `refs.txt`/`refs.err`/`vcall4.txt`/`vcall4.err` **已移入该目录**（`git status --porcelain` 结束时应只反映 `.tmp` 内文件，而 `.tmp` 已被 gitignore）。
- **读过的文件**：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（§1.9、§3.1、§3.2 等）；`docs/05-redesign/2026-12-17-lift-plan-audit.md`（§2.7、§5.2 第 7 项）；`docs/05-redesign/2026-12-17-lift-plan-audit/review-r2-eh-threads.md`（RTTI/exception_ptr 相关段）；`review-r1-plan.md`、`review-r3-instructions.md`、`review-r4-calls.md`（相关片段）；`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.{lst,c}`；`corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（只读 PE 字节）；`data/requirements/*` 中与 Live2D/PPL 相关的既有观察（作为线索，不作为本轮读数）；`docs/03-emulator/platform-effort.md` §3.8（Live2D 既有待核项）；`docs/03-emulator/v13/...` 日志仅用于确认 `0x4C87B0` 曾出现在 generation 日志（未作语义证据）。
- **没做**：
  - 没有对 Live2D / Concurrency 路径做运行期 trace/断点（需要跑游戏，本轮禁止；见 §2 第 1/3/4 项）。
  - ~~没有解析游戏安装目录里的 Live2D 模型文件（`dist/install` 里未直接看到 `.moc`；AGF 容器未展开）⇒ DDTexture 实例是否被游戏数据创建仍 [待核]。~~ **第二轮 §5.2 已补**：`DATA6.ALF` 里提取 238 个 `.MOC`（`moc-extract`），238/238 含 type 70 DDTexture（5047 处）；模型数据确认。运行期 draw 命中仍 [待核]（§5.6）。
  - 没有完成虚拟调用 `what()` 的精确扫描：`vcall4.py` 的 capstone ctypes 调用发生段错误（`Segmentation fault: 11`，输出在 `.tmp/redesign-verify/rtti-exception/vcall4.err`）；粗粒度字节模式（`mov reg,[reg+4]` 后 `call reg`）得到 468 个候选，不能可靠归为 `what()`。因此 `what()` 只报告"无直接调用；虚拟分派未证实"。
  - 没有展开 AGERC.DLL 的 RTTI/异常路径（按本轮约定延后独立研究）；跨模块 RTTI 只按 AGE 侧的 `_strcmp`/名字比较机制说明。
  - 没有为两套 host ABI 实际生成/编译任何代码；§1.7 是基于 ABI/EH 结构差异的 [推断]。
- **与审计不一致的条目（汇总）**：
  1. `___RTDynamicCast` 调用点不是 1 个而是 **2 个**（多 0x50DF1E，在 Concurrency `CreateOversubscriber`，collapsed 内）；该第二处是 **条件路径**（WMV/MP4 + oversubscribe），本安装 normal MPG 不触发（§5.3）。
  2. `sub_4C87B0` 不是 Concurrency；是 `live2d::DDTexture` 的 vtable+0x14；审计 §2.7 的 `Concurrency::details::SchedulerProxy *` 原型来自 0x4C5AC0 的假符号 setter。审计内部 review-r3 已写 DDTexture vtable。
  3. `type_info::operator==` 运行时调用有 **3** 处（审计未计）。
  4. `std::exception_ptr`/`current_exception` 不是"只见定义"：`current_exception` 在 0x4FE85D 有调用，`__ExceptionPtr*` 有调用；CRT 启动 XCU 表 0x51D560 → 0x51C2A9 无条件构造 `m_badAllocExceptionPtr`，退出时析构；PPL `_TaskCollection` 被 `MFSession` 使用（`sub_4237B0 play-movie 0x20F → sub_488DC0 → sub_485620`，但 MFSession 只在影片名含 WMV/MP4 时构造；本安装 171 部影片全 `.MPG`，正常路径走 DirectShow，不构造 MFSession/PPL）。
  5. `??_R0`/`??_R4` 的 1334/659 是行数；数据定义分别是 365/336。它们是多态类 vtable 的标准数据，不是运行时操作。
  6. `type_info::name()` 在 AGE 镜像内不存在；`exception::what()` 只有 vtable 数据引用、无直接调用（与审计"标准库可观察行为"的待裁决项相比，当前镜像没有 name() 可观察行为）。

---

## 5. 第二轮核实（2026-12-17）：正常路径可达性再收紧

> 口径：本轮仍**只读、不构建/不跑**。下表"运行期已观测"栏 = **仓库既有记录**（日期/来源在正文列出），**不是本轮读数**；"静态可达"是下界。平台口径按用户 2026-12-17 补充：win x64 与 macOS arm64 同等重要；**所有 guest 可见 Win32 API 由 shim 实现，不透传宿主系统**（Windows 系统组件也不会因为宿主是 Windows 就成为 guest 语义来源）。本轮脚本在 `.tmp/redesign-verify/rtti-exception/`（新增 `eh-scan.py`、`moc-evidence.mjs`、`moc-scan.mjs`、`moc-extract.mjs`、`alf-search.mjs`、`moc-after.mjs`）。

### 5.0 第二轮结论（先看表）

| 问题 | 静态可达 | 运行期已观测（仓库记录，非本轮） | 待核 / 条件 |
|---|---|---|---|
| **Live2D 是否正常游玩使用** | **是**：`SETL2DMOC`（ALF idx 21037 = `0x522D`）脚本有 238 条 `i341`（载模型）/ 322 条 `i345`（载纹理）；`TITLE.BIN` 有 `i34e 5274 0 0 1` 与 `i352 0 0 0`；归档里 238 个 `.MOC` | 已观测：启动 run 进入 `0x522D=SETL2DMOC`（REQ-01M6WS9G1EQRZ0EYM21V0DPZVY done_reason：三组 anchor 0 / `0x5207=EBINIT` / `0x522D=SETL2DMOC`，window/headless × 2 遍）；TITLE 有 3 张 Live2D 图集页、每帧 `CreateStateBlock` + 声明式 Draw（REQ-01M79P033W150Z107FZZJ5NX1Q 的 2026-11 实测；REQ-01M735AWXRDZKCDT4124BCFF27：用户 2026-11-13 确认 Live2D 渲染正确） | `SETL2DMOC` 的每一条 `i341` 是否都在启动期执行过——**未逐条观测**；默认配置下 Live2D 开关值未单列；但 TITLE 的实测已说明**至少正常进入 TITLE 时有 Live2D 渲染**。 |
| **模型里有 DDTexture 吗** | **是**：238/238 个 `.MOC` 都有 `46 32 <len> D_...`（type 70 DDTexture + type 50 DrawDataID）模式，合计 **5047** 处（`moc-scan.mjs`）；BM268A / BM001A 逐字节验证了结构 | 无直接运行期记录（这是静态数据/格式观察） | 若要"模型实际进入绘制列表"需运行期 probe（见 §5.6） |
| **`sub_4C87B0` 何时被调用** | **是 draw 路径**：`sub_4C4320` 遍历 `ModelContext.this[12]`（`LDVector<IDrawData*>`）时，对**可见的** `IDrawContext`（`+0x14` 非 0 且 `+0x0C` 为 0）调用 `IDrawData` vtable **+0x14**；DDTexture 虚表 +0x14 的唯一填法就是 `0x4C87B0`。不是析构、不是纯类型检查 | 已观测到 Live2D 渲染（上）；**未直接观测 0x4C87B0/0x4C87EF 命中** | 运行期 breakpoint/probe；见 §5.6 |
| **Concurrency 的第二处 `___RTDynamicCast`（0x50DF1E）** | 属于 `SchedulerProxy::CreateOversubscriber`（0x50DEFE），只经 SchedulerProxy/UMSSchedulerProxy vtable 调用；且只在 PPL scheduler 被 oversubscribe 时。**正常 MPG 路径不构造 MFSession/PPL scheduler**（见下）；本 slice 未找到 MFSession 之外的 `_TaskCollection` 使用者 | 无（本 slice 没有此路径的运行期读数） | **[待核]/[推断] 正常=0**；条件 = WMV/MP4 影片 → MFSession → PPL scheduler → oversubscription；正常 MPG 不满足。作为 abort 边界的安全空间大（§5.3） |
| **PPL `_TaskCollection` 链** `sub_4237B0 → sub_488DC0 → sub_485620` | **条件路径，不是正常 MPG 路径**：`sub_4237B0` = Engine+0xA58D8 表项 = opcode 0x20F play-movie handler（正常）；`sub_488DC0` 先调 `sub_487A80(this, Str)`，按 `Str` 是否含 `"WMV"`/`"MP4"` 写 `this[271]`（0x43C）：=1 才建 `MFSession`（`sub_485620`，0x488F24），=0 走 DirectShow `CoCreateInstance`、不建 MFSession；=1 时 MFSession tick `sub_485BA0` → `sub_485880` 调 `_TaskCollection`。本安装 171 个影片文件全是 `.MPG`；LOGO play-movie 0x5247 → `LOGO.MPG`、OP 0x4e2c → `OP.MPG`；脚本视图里能映射到的 play-movie 资源全是 MPG；18 个 `MP4*.AGF` 是 AGF 不是影片 | 已观测：2026-11-09 真安装上 **LOGO 影片自然放完**（`stop=stop-after-movie`、`[dshow]` 首帧已送渲染器、tex movie #1..#120 hash 逐段变化、exit 0；REQ-01M6QPYG431WK2M3C76F6H1XBZ/REQ-01M6K84KHPA1XF3B1HSHXME6W0）；同记录：MF 7/MFPlat 6/EVR 在所有实跑调用 **0** ⇒ 实际是 DirectShow 分支；`0x20F` handler 执行过；**未找到** MFSession/TaskCollection 的运行记录 | 条件 = 影片名含 WMV/MP4；本安装正常 MPG **不满足**。probe `sub_487A80`/`this[271]`=0、`sub_485620`=0（§5.6） |
| **`std::current_exception`（0x4FE85D）** | **异常路径，且需 PPL 存在**：`_TaskCollectionBase::_RaisedException` 0x4FE813 的调用点是 `_TaskCollection::_RaisedException` 0x4EAC54 与 `_UnrealizedChore::_StructuredChoreWrapper` 0x4EC964（其调用 0x4ECA11 在异常处理路径）；即 **PPL chore 抛异常**时。但 `_TaskCollection` 只在 WMV/MP4 的 MFSession 中；本安装全 MPG ⇒ 正常路径不进入 | 无（正常 MPG 无 PPL；未观测） | **[待核]/[推断] 正常=0**；条件 = WMV/MP4 MFSession + chore 抛异常（或其它 PPL 使用者）；正常 MPG 不满足 |
| **启动期 `_InitBadAllocException`（0x51C2A9 → 0x50CBB1 → 0x50CA1F）** | **无条件执行**（XCU 表 0x51D560 = 0x51C2A9；`__cinit` 遍历；`___tmainCRTStartup` 调用）；退出时 0x51C423 的 atexit 析构释放 shared_ptr/`__ExceptionPtr` | 无本轮直接读数；仓库没有在启动时统计它的日志 | **[待核] 运行期直接确认**；静态上无条件。**它用的是合成 `EHExceptionRecord` + ThrowInfo/CatchableType，不读 PTD `_getptd`/`+0x88/+0x8c/+0x90`，也不调用 `std::current_exception`/`_CurrentException`** ⇒ "exception_ptr 必须支持" **是**（guest `__ExceptionPtr`/EH 元数据），但"PTD/current_exception 必须在正常路径支持"**不由启动初始化单独推出** |
| **`FindHandler` 的 `type_info::operator==`（0x4F05F8）** | **本镜像应不可达**：该循环前面有 `PTD+0x94` 的门；`PTD+0x94` 由 `CallUnexpected(_s_ESTypeList const*)`（0x4EFF5E）在异常规格违例时设置；而 **544 个 FuncInfo 的 `pESTypeList` 全为 0**（`eh-scan.py`；同时 75 个有 try 块，与审计 75 个 try/catch 对上）。无异常规格 ⇒ 无 `CallUnexpected` 非空规格 ⇒ 0x4F05F8 不应执行 | 无 | **[待核] 运行期 probe**；条件 = 有异常规格的函数 + 抛出的类型不在规格里 + 规格表非空；本镜像无这种规格 |
| **`_Get_deleter` 的 `type_info::operator==`（0x50C5FD）** | 只有定义/控制块 vtable 槽（0x53A4E8）；`.lst`/`.c` 未见 `get_deleter` 调用点 | 无 | **[推断] 仅当某个 guest 调 `std::tr1::get_deleter` 于 exception_ptr 的控制块**；本镜像未见；不是异常路径 |

### 5.1 Live2D 的正常游玩使用（Q1）

**脚本与资源（[已核]，非运行期）**

- `SETL2DMOC.BIN`：`dist/views/data/SETL2DMOC.BIN.txt` 有 **238** 条 `i341`（模型载入）与 **322** 条 `i345`（纹理载入）；`rg -c '^i341'` / `'^i345'`。其 ALF 条目：`SETL2DMOC.BIN` 在 `SYS4INI.BIN` 中 idx **21037 = 0x522D**（`alf-search.mjs`/`readAlf`）。
- `TITLE.BIN`：`dist/views/data/TITLE.BIN.txt` 第 567–568 行 `i352 0 0 0`、`i34e 5274 0 0 1`（对 L2D 对象设标记/开始动作）。
- 归档资源：`alf-search.mjs` 列出 `.MOC` **238** 个、`.MTN` **233** 个；`i341` 数量与 `.MOC` 数量相同（不是证明一一对应，但量与用途相符）。`SETL2DMOC` 的 `i341` 目标 handler = 0x427BA0（表项 0xA5DA0 = 0xA509C+4*0x341，构造函数在 0x417294 写）；`i345` = 0x427CF0（表项 0xA5DB0，0x4172BC 写）——与 REQ-01M7NNNMPFB1GDB52J662Y1CMZ 的更正口径"i341 = L2D 模型 0x427BA0、i345 = L2D 纹理 0x427CF0"一致。
- `sub_427BA0` 是 Live2D 模型文件装载函数（失败时抛 `Command_ShowMessage_Exception`，消息 `L2Dモデルファイル %s の読み込みに失敗しました`）。

**脚本分析文档**：`docs/03-emulator/scripts/TITLE.md` 与 `SN0000.md` 当前只写位置/输入，没有 Live2D 章节 ⇒ 不能正面或负面证明 L2D 是否使用；本节改用 `dist/views` + requirements + 资源。

**运行期记录（仓库既有，非本轮）**

- 启动 run 进入 `0x522D=SETL2DMOC`（REQ-01M6WS9G1EQRZ0EYM21V0DPZVY 的 done_reason：anchor 0 / 0x5207=EBINIT / 0x522D=SETL2DMOC；window/headless ×2 遍）。
- TITLE 的 Live2D：REQ-01M79P033W150Z107FZZJ5NX1Q 记录 2026-11 实测"TITLE 有 3 张 PNG 纹理、每帧 CreateStateBlock + 声明式 Draw"；REQ-01M735AWXRDZKCDT4124BCFF27 记录用户 2026-11-13 确认"Live2D 渲染正确"（根因是三张 2048² 图集页）；REQ-01M6H6G7FN5BAAJPPQYQEB2M27 说 TITLE 三张 PNG + 声明式 Draw。
- 这些是**运行期已观测**的间接证据（Live2D 渲染 + 启动进入 SETL2DMOC），不是 "0x4C87EF 命中" 的直接读数。

**条件/边界**：如果用户有"关闭 Live2D"的游戏内设置且默认关闭，则 TITLE 的 Live2D 渲染证据不适用于该配置；本作现有的运行观测是在 Live2D 开启状态下得到的。设置项/默认值未在本轮核。若新方案只在"Live2D 关闭"下验收，那是另一条产品边界，必须显式写。

### 5.2 模型内容与 `DDTexture`

**全量（[已核]）**：`moc-scan.mjs`：238 个 `.MOC` 文件，**238/238** 都含 `46 32 <len-byte> 'D' '_'` 模式，总命中 **5047**。模式中 `0x46` = ASCII `'F'` = type **70**，`sub_4CA280` case 70 → `sub_4C8200`（写入 `??_7DDTexture@live2d@@6B@`）；`0x32` = type **50** = DrawDataID（`sub_4C5800`，`LDVector<DrawDataID*>`）；下一个变长整数是 ID 字符串长度，字符串是 `D_...`。

**样本逐字节（[已核]）**：

```
$ node .tmp/redesign-verify/rtti-exception/moc-evidence.mjs BM268A.MOC BM001A.MOC
BM268A.MOC DDTexture-like (46 32 len D_...): 18
   {"off":"0x1c8","len":9,"id":"D_FACE.00","after":"21 00 00 00 17 42 0f 01"}
   ...
BM001A.MOC DDTexture-like (46 32 len D_...): 13
   {"off":"0xf6","len":15,"id":"D_HAIR_FRONT.00","after":"33 0a 42 5f 42 4f 44 59"}
```

对 BM268A 的 `0x1c8` 进一步按 `readObject` 解码：`0f 02`（type 15 向量，2 个元素）→ `46`（type 70 DDTexture）→ `32 09 "D_FACE.00"`（type 50 DrawDataID）→ `21 00 00 00 17`（type 33 = 引用 `refNo`，case 33 在 `sub_4C7220` 的 switch 之前，`sub_4C0F50` 读 4 字节）→ `42 0f 01 43 ...`（type 66 PivotManager 等）。对 BM001A 的 `0xf6`：`46 32 0f "D_HAIR_FRONT.00" 33 0a "B_BODY1.00" 42 ...`（type 51 BaseDataID 直接内联）。这说明不是"随机字节碰巧出现 0x46 0x32"，而是 `DDTexture` 的真实对象流；`DDTexture` 在模型里是直接构造的 `IDrawData`。

**`sub_4C87B0` 的调用条件（[已核-静态]）**：

- `IDrawData` 在 RTTI 基类数组中只有 **`DDTexture`** 一个子类（`grep ??_R1A@?0A@EA@IDrawData@live2d@@8` 只有 3 处：DDTexture 的 Base Class Array、DDTexture 的 Base Class Descriptor、IDrawData 自己的数组）。`DDTexture` vtable 的 +0x14 = `0x4C87B0` 且是唯一数据引用（`grep '0x52EE0C'`）。
- `sub_4C4320`（由 `Live2DModelD3D` vtable+0xC 的 `sub_4BD060` 调用）在每帧 draw 循环中：取 `this[17]`（`LDVector<unsigned short>`）的索引 → `IDrawContext` 元素 `v8`（来自 `this[15]` = `LDVector<IDrawContext*>`）→ **若 `*(BYTE*)(v8+0x14) != 0 && *(BYTE*)(v8+0x0C) == 0`**，取 `this[12]`（`LDVector<IDrawData*>`）的同一索引 `v9`，调用 `v9->vtable[+0x14](v9, DrawParam_D3D, ModelContext, v8)`（a4 是同一个 `IDrawContext` 元素 `v8`，不是 BaseData）。对本镜像 `v9` 是 DDTexture 时就是 `sub_4C87B0`。
- `ModelContext.this[12]` 的填充（0x4C5248–0x4C5267，`sub_4C5050`）：`v21 = *(v63+0x10)`（PartsData 的字段）→ `v23 = *(ModelContext+0x30)`（IDrawData 向量）→ `sub_4C4680(v23, ..., v21, count, ...)` 把 PartsData 的 IDrawData 指针拷进 ModelContext；随后对每个源元素调用 `IDrawData` vtable+8（`sub_4C8320`：DDTexture 的 +8 创建 `DDTextureContext`，写入 `??_7DDTextureContext@live2d@@6B@`）并放入 `this[15]`（IDrawContext）。所以模型加载后 `this[12]/this[15]` 是配对填充的。
- 结论：`sub_4C87B0` 是**draw 循环**里的方法（不是析构/类型检查）；调用条件 = 模型 Load 后 `this[12]` 有 DDTexture 元素且对应 `IDrawContext` 的可见标志为真。正常 Live2D 显示（TITLE/ADV）会满足；数据上 238/238 模型都有 DDTexture。**运行期直接命中数仍 [待核]**。

**逻辑闭合（[推断] => 实际上必须）**：仓库既有观测是 TITLE/ADV 的 Live2D 渲染在跑（§5.1）；渲染时 `sub_4C4320` 至少对一个可见 `IDrawContext` 调用 `IDrawData` vtable+0x14；本镜像 `IDrawData` 唯一实现是 `DDTexture` ⇒ 该 vtable+0x14 = `sub_4C87B0` 被调用 ⇒ 其中的 `___RTtypeid`/`type_info::operator==`/`___RTDynamicCast` 执行。因此"正常路径是否命中"的答案在静态+既有运行记录下是**是**；剩下的是"运行期直接命中计数/落点记录"（§5.6），不是"是否"。

**对 `platform-effort.md §3.8` "两套实现谁在跑"的更正（[已核-静态]）**：游戏侧构造的是 `Live2DModelD3D`（`sub_4BCEB0` 写 vtable；`sub_4BD0A0` → ... → `Live2DModelD3D`）与 `DrawParam_D3D`（`sub_4C2960` 写 vtable）；`DDTexture` vtable+8（`sub_4C8320`）创建的是 `DDTextureContext`（0x52EE20）。因此 `DDTexture`/`DDTextureContext` 与 `Live2DModelD3D`/`DrawParam_D3D` 是**同一套 D3D 实现的 data/context 对**，不是"另两种后端二选一"；RTTI 就在实际用的这套里。`platform-effort.md §6-2` 的"两套实现在跑未定"应更新为"Live2DModelD3D + DDTexture/DDTextureContext 是配对；DirectDraw 后端未在此路径使用"。

### 5.3 Concurrency 第二处与 PPL `_TaskCollection` 链（Q2）

**先更正一个中间误判（[已核-静态]）**：`sub_4237B0` 是 play-movie 0x20F handler、正常会执行；但 `sub_488DC0` **不是无条件**建 MFSession：

- `sub_487A80(this, Str)`（0x487A80）先把 `this[271]`（0x43C）置 0，再用 `strstr(Str, "WMV")` / `strstr(Str, "MP4")` 命中任一置 1。`Str` 是 `sub_454FA0`（0x454FA0）返回的文件表条目名——`sub_4237B0` 在 0x42386A 把 `sub_454FA0(Engine+0xA609C, op1)` 传进来。
- `sub_488DC0` 读 `v6 = *(this + 1084)`（= `this[271]`）：`v6 == 1` 才 `operator new(0x668)` + `sub_485620`（MFSession）并 `sub_4803B0`（MFStartup）；`v6 == 0` 走 `CoCreateInstance` 的 DirectShow 图，**不建 MFSession**。
- 本安装：**171 个影片文件全是 `.MPG`**；`LOGO.BIN` 的 play-movie 0x5247 → `LOGO.MPG`；`OP.BIN` 的 0x4e2c → `OP.MPG`；`dist/views/data` 中实际出现的 play-movie 资源只有这两个（都是 MPG）。18 个 `MP4*.AGF` 是 AGF 资源、不是 `.MPG` 影片；`rg --files dist/install` 未发现 `.WMV`/`.MP4` 文件。
- 既有真跑：2026-11-09 LOGO 影片自然放完走的是 `[dshow]`（DirectShow，CMovieTextureRenderer），且 REQ-01M6K84KHPA1XF3B1HSHXME6W0 明确 MF 7 / MFPlat 6 / EVR 在 boot→TITLE→影片→EU-ROOM→OPTION **所有实跑调用 0**。⇒ 正常路径 `this[271]=0`，`sub_488DC0` 走 DirectShow，**不构造 MFSession/PPL TaskCollection**。

**条件链（[已核-静态]；本安装 normal 不满足）**

1. `_WinMain@16` → 0x4BAA2E `call sub_415640`（T_Command 构造器）→ 0x416AF6 写 `Engine+0xA58D8` = `sub_4237B0`；`(0xA58D8-0xA509C)/4 = 0x20F`；`LOGO.BIN` 的 `call-script 0x5262` 与 2026-11-09 的 LOGO.MPG 实跑证明 0x20F handler 会执行。
2. 仅当影片名含 `"WMV"`/`"MP4"`：`sub_4237B0` → `sub_488DC0` → `sub_485620`（0x488F24，MFSession 构造，0x668 B，CMovieToTexture+0x438 存回 0x488F36）；`sub_485620` 在 0x485681 调 `_TaskCollection::_TaskCollection`，在 +1048 建 TaskCollection、+1168 建 `unbounded_buffer<bool>`。
3. 同一条件下：MFSession 的 tick 虚方法 `sub_485BA0`（vtable 0x527A68 +0x10）→ `sub_485880`；在 MF 事件时 0x485AEF `_TaskCollection::_Schedule`、0x485B8B `_Cancel`/0x485B92 `_RunAndWait`。**本安装 MPG 不进入。**

**`CreateOversubscriber`（0x50DF1E）的触发条件（[已核-静态]/[推断-运行]）**

- `sub_50DEFE` 只作为 `ISchedulerProxy`/`UMSSchedulerProxy` 虚方法出现（vtable 槽 0x53A6EC、0x53A734）；没有直接 `call`。
- 相关路径：`ThreadScheduler::InitializeSchedulerEventHandlers` 0x50B313 用 `LoadLibraryAndCreateThread`（0x4EC78B）起后台线程 `BackgroundOversubscribeManagerProc` 0x50B2F8；`ManageOversubscribers` 0x50B1FD 在该线程等待事件（如 0x102）；`InternalContextBase::Oversubscribe(bool)` 0x4FDD82 存在。⇒ **触发条件是 oversubscription（显式策略/调度器事件）**，不是 `_TaskCollection::_Schedule/_RunAndWait` 的默认行为。
- 本 slice 的 `_TaskCollection` 使用点都在 MFSession：构造 `0x485681`；`_Schedule` 0x485AEF；`_Cancel`/`_RunAndWait` 0x485B8B/0x485B92（`sub_485880`）与 0x4813ED/0x4813F4（`sub_4812D0`，MFSession vtable）；析构 0x48557F / 0x47F9FD。**未找到 MFSession 之外的 `_TaskCollection` 使用者**。因此正常 MPG 路径既不构造 TaskCollection，也不进入 PPL scheduler；`CreateOversubscriber` 正常=0。
- 条件（若将来支持 WMV/MP4）：WMV/MP4 影片 → MFSession → PPL scheduler → 收到 oversubscribe 请求（`Oversubscribe`/manager 事件）→ 0x50DF1E。即便如此也不是默认 `_TaskCollection` 行为，需单独验证。
- 该 dynamic_cast 的类型是 `IExecutionResource*` → `details::ExecutionResource*`（单继承，isReference=0；失败返回 null 并抛 `std::invalid_argument("pExecutionResource")`）。与 Live2D 的 `sub_4C87B0` 不同；支持 guest RTTI 运行时后自然覆盖。

**运行期已观测（仓库记录，非本轮）**：2026-11-09 在真安装上 **LOGO 影片自然放完**（`stop=stop-after-movie`、`[dshow]` 首帧已送渲染器、tex movie #1..#120 hash 逐段变化、exit 0；REQ-01M6QPYG431WK2M3C76F6H1XBZ；REQ-01M6K84KHPA1XF3B1HSHXME6W0 另记 MF 7/MFPlat 6/EVR 实跑调用 0）；`0x20F` handler 执行过。**未找到** MFSession/TaskCollection/`CreateOversubscriber` 的运行期命中记录；而且按上面的 `this[271]` 分支，normal MPG **不应**有。

**结论（Q2）**：`sub_4237B0`（play-movie）是正常路径；但 `sub_4237B0 → sub_488DC0 → MFSession/PPL _TaskCollection` 只在影片名含 WMV/MP4 时成立。本安装 171 部影片全 `.MPG`，且有 DirectShow 实跑与 MF 调用 0 的记录 ⇒ **PPL `_TaskCollection` 链和 `CreateOversubscriber` 的第二处 RTTI 不在正常 MPG 路径**（条件：出现 WMV/MP4 影片，或本 slice 未找到的其它 Concurrency 使用者）。这不是"静态可达"，而是"条件静态可达；正常条件不满足"。

**与 `data/spec/chapters/45-objects.md:104` 的差异**：spec 写"全语料里唯一的运行期 typeid / dynamic_cast 落在渲染中间件（Live2D）里"。按全镜像扫描还有第二处 `___RTDynamicCast` 0x50DF1E（Concurrency `CreateOversubscriber`）；本 slice 判定它只在 WMV/MP4 + oversubscribe 条件（本安装 normal MPG 不满足）。所以 spec 这句在**正常 MPG 路径**上成立（唯一起作用的是 Live2D），但作为"全镜像唯一"不成立；spec 冻结期不改，登记为条件性差异。

### 5.4 `current_exception` 与启动期 `_InitBadAllocException`（Q3）

**`current_exception`（0x4FE85D）**

- `_TaskCollectionBase::_RaisedException` 0x4FE813 中 0x4FE85D `call std::current_exception`；该函数由 `_TaskCollection::_RaisedException` 0x4EAC54（0x4EAC5C）和 `_UnrealizedChore::_StructuredChoreWrapper` 0x4EC964（0x4ECA11）调用；0x4ECA11 的上下文（0x4EC9FD–0x4ECA27）是 `_StructuredChoreWrapper` 的异常处理分支（先 `_RaisedException`，再 `_TaskCollection` 的 reset/清理）。⇒ **仅当 PPL chore 抛异常**时走。
- **但**本安装的 normal 影片是 `LOGO.MPG`/`OP.MPG`（全 `.MPG`），`sub_487A80` 的 `this[271]=0` ⇒ `sub_488DC0` 走 DirectShow、**不建 MFSession**（§5.3）。所以本安装正常路径根本不调度 PPL chore，`current_exception` 不会走。只有 WMV/MP4 影片（或本 slice 未找到的其它 PPL 使用者）才可能进入 `MFSession`；届时 `sub_485880` 的 chore `sub_484750`（`sub_4827D0 → sub_4823B0`）若抛异常才触发。本切片未见 `sub_484750`/`sub_4823B0` 直接 `_CxxThrowException`，错误分支调 `sub_4034C0`/`sub_408050`（记录错误串）；是否抛入 PPL 任务 [待核]。⇒ **正常 MPG 运行期=0（[推断]）；条件路径是否命中 [待核]**。

**启动期（[已核]）**

- 顺序：PE 入口 0x4EDBDE `start` → `___tmainCRTStartup` → 0x4EDB59 `call __cinit` → 0x4EE1A1 遍历 0x51D520..0x51D564 → 0x51D560 = 0x51C2A9（`m_badAllocExceptionPtr` 的动态初始化）→ 0x51C2AE `_InitBadAllocException` 0x50CBB1 → 0x50CBF0 `_CopyException` 0x50CA1F → 0x50CA9A/0x50CAF6 `__ExceptionPtr::__ExceptionPtr(EHExceptionRecord*,bool)` 0x50C332 → 0x50C452/0x50C589 `_CallCopyCtor` 0x50C2BA。成功路径无 `_CxxThrowException`；`_CxxThrowException` 只在 `__malloc_crt` 失败时（0x50CAB2 分支）。
- `_CopyException` 在栈上构造 `EHExceptionRecord`（`0xe06d7363`、magic `0x19930520` / `0x1994000`、ThrowInfo），不经过 `_getptd`/PTD，也不调用 `0x4FE7B9`（current_exception）或 0x50C912（_CurrentException）。
- 退出：0x51C2BA 把 `atexit` 析构 0x51C423 登记；`__ExceptionPtr::~__ExceptionPtr` 0x50C46C 检查记录 magic，调用 `DecodePointer`（IAT 0x51D260）取对象/析构指针，再经 0x4E7039 调 guest 析构函数指针；不读 PTD、不走 guest SEH unwind。
- `__ExceptionPtr::__ExceptionPtr` 在构造时调用 `EncodePointer`（IAT 0x51D264）。`EncodePointer`/`DecodePointer` 是 guest 可见 Win32 API ⇒ **按新 shim 口径必须由 shim 实现，不能透传宿主系统（win x64 也不透传）**。

**结论（对"必须支持 exception_ptr"）**：

- [已核] **必须处理** guest `__ExceptionPtr`/`shared_ptr` + `_CopyException`/`_CallCopyCtor` + ThrowInfo/CatchableType 这套对象与 EH 元数据；它在每次正常启动/退出无条件运行，不能当作"无业务调用、可忽略"。
- [已核] 启动/退出路径**不使用** `_getptd`/PTD 状态，也不调用 `std::current_exception`；因此单靠启动初始化**不能**推出"PTD/current_exception 必须在正常路径支持"。
- [已核-静态] 正常 MPG 路径不构造 MFSession/PPL（§5.3）；`current_exception`/PTD 只可能在 WMV/MP4 + PPL chore 异常（或其它 PPL 使用者）时执行。正常路径是否 0 可用 probe 复核；当前按静态分支判 0。

### 5.5 另两处 `type_info::operator==`（Q5）

**0x4F05F8（`FindHandler` 比较 `std::bad_exception`）**

- 代码路径：`FindHandler` 在 0x4F05AF 取 `__getptd()`，读 `PTD+0x94`；为 0 则跳 0x4F064A（跳过本支）。非 0 时清 `PTD+0x94`，调用 `IsInExceptionSpec(record, pESTypeList)`（0x4EFEE8）；若为 false，则循环 `pESTypeList` 的数组，逐项比较 `type_info::operator==` 到 `std::bad_exception`（0x55A210）—— **0x4F05F8**；全不中则 `terminate`（0x4F0E60）。
- `PTD+0x94` 的写点：`CallUnexpected(_s_ESTypeList const*)`（0x4EFF5E，chunk 0x4EFF8F）在异常规格违例时设置；本镜像 **544 个 FuncInfo 的 `pESTypeList` 全为 0**（`eh-scan.py`：`FuncInfo (magic 0x19930522): 544 with nTryBlocks: 75 with pESTypeList!=0: 0`；75 与审计 try/catch 函数数一致）。
- 条件：**仅在某个函数有非空异常规格、且抛出类型不在规格内**时，`CallUnexpected` 才会以非空规格设置 PTD+0x94，继而 0x4F05F8 才可能执行。本镜像无这种函数 ⇒ **静态上不可达**（[已核]扫描 + [推断] PTD 来源）；[待核] 可用 breakpoint 复核。
- 对正常游玩：不触发；即使业务 C++ catch/throw 大量存在（typed throw 246），只要没有异常规格，就不走这条。

**0x50C5FD（`_Ref_count_del_alloc<__ExceptionPtr, void(*)(__ExceptionPtr*), ...>::_Get_deleter`）**

- 0x50C5ED 是控制块 vtable 方法（vtable 0x53A4E8 有槽），它把传入 `type_info` 与 0x55B81C（`void(*)(__ExceptionPtr*)` 的 TypeDescriptor）做 `type_info::operator==`。
- `.lst`/`.c` 未见调用（`get_deleter` 符号只有定义/vtable）；它由 `std::tr1::get_deleter<T>` 控制块查询触发，只有 guest 主动对 exception_ptr 的 shared_ptr 调 `get_deleter` 才执行。**不是异常路径**；本镜像无证据 ⇒ [推断]不可达 / [待核] probe。
- 即使未来出现，它比较的也是 guest TypeDescriptor 名字（type_info::operator==），与 RTTI 名字匹配同一机制。

### 5.6 最小运行期取证（Q4）

> 先说明工具限制（仓库既有口径）：`--until <EA>` **只认派发块边界**，不能当"函数入口 trace"（REQ/审计记录：负控 `--until 0x415640` 0 命中、正控 `--until 0x4EDBDE` 命中）。所以**不要用 `--until <函数入口>` 证明"RTTI/current_exception 执行"**。可用：opcode 钩子计数（`i341`/`i345`/`i34e`；插件/`op<hex>_hits`）+ 在目标函数/EA 上挂**一次性诊断日志**（临时 debug 产物）或用调试器 breakpoint。以下 EAs 是 **guest EA**，与宿主平台无关；但新方案的 RTTI/异常运行时要分别在 **win x64 与 macOS arm64** 上验收（shim 全部 guest Win32 API，不透传）。

| 目标 | 断点/日志 EA | 场景/输入 | 读数判据（正常成功路径） | 平台 |
|---|---|---|---|---|
| Live2D draw / RTTI | `0x4C87B0`（入口）或 0x4C87EF / 0x4C87FD / 0x4C8815 | 正常启动（不 `--skip-logo`）→ TITLE；或进入有 L2D 的 ADV/场景（如 SAVE00→SN0000、SAVE02/03→SC0000；REQ/`gpu-perspective` 的配方）；`SETL2DMOC` 的 `0x522D` anchor 也应命中 | `0x4C87B0`/0x4C87EF/0x4C87FD/0x4C8815 命中 >0；`i341`/`i345` 钩子 >0；`i34e` 钩子 >0；`0x522D` anchor 命中。若全 0：先查是否真的显示 L2D/模型是否加载，再查 `this[12]` 元素/`IDrawContext+0x14` 标志 | guest trace 可在任一宿主做；新方案在两端都要做 |
| 启动/退出 exception_ptr | `0x51C2A9`（XCU 初始化）、`0x50CBB1`、`0x50CA1F`、`0x50C332`；退出 `0x51C423` / `0x50C46C` | 任意正常启动 + 正常退出（不需要 Live2D/电影也应有） | 各至少 1 次（启动 0x51C2A9/0x50CBB1/0x50CA1F/0x50C332；退出 0x51C423/0x50C46C）；若 0 次 ⇒ 启动链被新方案替换/跳过，需显式登记替代实现 | 两端 |
| PPL `_TaskCollection` | `0x485620`（MFSession 构造）、`0x485681`（TaskCollection 构造）、`0x485AEF`（Schedule）、`0x485B8B`/`0x485B92`（Cancel/RunAndWait） | 正常启动播 LOGO.MPG（`0x20F`）；也可观察 `sub_487A80`/CMovieToTexture+0x43C | **期望 0**：normal MPG 的 `this[271]=0`，不建 MFSession；若 0x485620>0，说明该影片名含 WMV/MP4（install 没有）。要得到 >0 需 WMV/MP4 影片或其它 PPL 使用者 | 两端 |
| 影片分支（WMV/MP4?） | `0x487A80`（写状态）、观察 `CMovieToTexture+0x43C`（this[271]）；`0x488DC0`（0x488F24）、MFSession ctor 0x485620 | LOGO 的 0x20F play-movie（LOGO.MPG） | 期望 `this[271]=0`；0x485620（MFSession）命中 0；`[dshow]` 路径；若 0x485620>0，说明影片名含 WMV/MP4（install 没有） | 两端 |
| `std::current_exception` | `0x4FE85D`（或入口 0x4FE813） | (a) 正常 LOGO.MPG 播放：期望 0（且不建 MFSession）；(b) 条件测试：WMV/MP4 影片或其它 PPL 场景 + 故障注入让 chore 抛异常 | (a) 正常 0 确认不依赖 PTD/current_exception；(b) 只有进入 WMV/MP4 MFSession 后才可能；若不做 (b)，写"条件路径未验证，首版按 abort/登记" | 两端；故障注入是测试行为，不是产品语义改动 |
| `CreateOversubscriber` | `0x50DEFE` / `0x50DF1E`；辅助看 `0x50B313`（InitSchedulerEventHandlers）/0x50B2F8（背景线程）/0x50B1FD（ManageOversubscribers） | 正常启动→LOGO.MPG→TITLE/ADV | `0x50DF1E` 预期 0（normal MPG 无 PPL scheduler）；即使进入 WMV/MP4 MFSession，也须显式 oversubscribe 才可能；不能靠正常 recipe 证明命中 | 两端 |
| `FindHandler` bad_exception | `0x4F05F8`（并可看 `0x4EFF5E` CallUnexpected） | 正常启动：预期 0；再做一次业务 C++ 异常路径（如故意让 L2D 模型文件缺失触发 `Command_ShowMessage_Exception`） | 预期 0：本镜像 544 个 FuncInfo 的 pESTypeList 全 0、无异常规格；若命中，说明存在我们没扫到的异常规格/PTD+0x94 写者，需回核 | 两端 |
| `_Get_deleter` | `0x50C5FD` | 正常启动/运行 | 预期 0（无 `get_deleter` 调用）；若命中，查是哪段 guest 调 `std::tr1::get_deleter` | 两端 |

**最小可交付**：若只做一次运行期取证，按 (Live2D draw 的 0x4C87B0/0x4C87EF + 启动 exception_ptr 0x51C2A9/0x50CA1F) 两项上/下界；前者决定"RTTI 必须支持"，后者支撑"exception_ptr 必须处理启动/退出"。其余为边界登记。

**平台**：
- Guest 代码路径（这些 EAs）在 win x64 / macOS arm64 上**相同**；但宿主 shim/异常运行时的实现不同，**新方案的两端生成物都要各跑一次**这些探针。现有仓库里大量运行读数来自 win32（`emulator-lift-aot.exe`）；macOS arm64 至少需在 mac 上的产物树跑同等项。若某端缺电影/D3D shim 资源，要把该项标为端上未验，而不是用另一端的结果代替。
- 所有 `EncodePointer`/`DecodePointer`/COM/MF 等 guest 可见 Win32 API 走 shim；**win x64 也不能透传系统实现**（用户 2026-12-17 口径）。

### 5.7 对方案的结论（第二轮）

1. **RTTI：必须支持，不是 abort 边界。** 正常 Live2D 渲染路径（TITLE/ADV）会进入 `sub_4C4320` 的 draw 循环；模型（238/238）带 DDTexture 对象；`DDTexture` 的 vtable+0x14 是 `sub_4C87B0`，其中每帧发 `__RTtypeid`/`type_info::operator==`/`__RTDynamicCast`。因此首版至少必须支持这两个实际形态（单继承、mdf=0）的 typeid/dynamic_cast 语义；更稳的是翻译 guest RTTI 运行时（`0x4EE490`/`0x4EE7A5` + 辅助 + `_strcmp`）或实现 guest 数据驱动的等价 helper，以覆盖其他模型/异常类型。Live2D 路径本身就是"不 abort"的硬理由。
2. **Exception_ptr：必须处理启动/退出（无条件）的 guest `__ExceptionPtr`/EH 元数据对象模型**；不能只因为"业务没有直接调用"就删掉/忽略。它不强制 PTD/current_exception，但启动初始化器若被新方案替换/跳过，必须给出等价替代并保持 `_BadAllocException` 回退语义；`EncodePointer`/`DecodePointer` 走 shim。
3. **PTD/`std::current_exception`：只在 WMV/MP4 的 PPL chore 异常路径**。本安装 171 部影片全 `.MPG`；`sub_487A80` 判名字含 WMV/MP4 才建 MFSession/PPL（§5.3），实跑走 DirectShow 且 MF 调用 0 ⇒ **正常 MPG 路径不进入**。若新方案要支持 WMV/MP4 影片（或找到其它 PPL 使用者），则 guest PTD/current_exception 必须在 guest catch/throw 边界被填充或替换，否则 PPL 任务异常会看到错误状态；若产品接受"本安装只有 MPG，WMV/MP4 不在范围"，可把 `current_exception`/PTD 登记为显式 abort/偏差（不是"业务没调"而是"条件不满足"）。
4. **Concurrency `CreateOversubscriber` RTTI**：需要 PPL scheduler；本安装 normal MPG 不构造 MFSession/TaskCollection（§5.3），所以在 normal 路径上 **0**；即使出现 WMV/MP4，也仅 oversubscription 条件。可作为单独 abort 边界；若按 (1) 支持 guest RTTI 运行时，这条也自然覆盖。
5. **`FindHandler` 的 `std::bad_exception` 比较**：本镜像无异常规格（544/544 pESTypeList=0）⇒ 静态上不触发；方案不必把它纳入第一期，但应保留观察项（若将来发现非零 pES 或 `CallUnexpected` 命中，则需支持）。
6. **`_Get_deleter`**：无调用证据；不是异常路径；不触发。
7. **`type_info::name()` / `what()`**：`type_info::name()` 镜像内无，§3.2 不必写它；`what()` 只 vtable 引用、无直接调用，但虚拟调用未完全排除（第一轮 §1.6；vcall 扫描脚本段错误）。§3.2 仍应保留"不要引入 host `name()`/host RTTI 名称作为 guest 语义"的 host-ABI 边界；若新方案替换 guest exception 对象，`what()` 的 guest 消息行为应保留或显式登记替代（不要用 host `what()` 字面量冒充 guest 消息）。
8. **`platform-effort` 的"两套实现"**：DDTexture/DDTextureContext 与 Live2DModelD3D/DrawParam_D3D 配对，D3D 实现；无另选的 DirectDraw 实现（静态）。
9. **需要写进 §3.1/§3.2 的新 gate**：以上 5.6 的 table 应作为 §3.1 的可复跑取证矩阵；"Live2D RTTI 可达"从"待确认"升级为"必须支持"；`_InitBadAllocException` 启动项加入 §3.1.1 的 exception_ptr 来源；`type_info::operator==` 的 0x4F05F8/0x50C5FD 不在正常/异常（无规格）路径，登记为"已核静态不可达/待 probe"；**PPL/MFSession `_TaskCollection`、`std::current_exception`、`CreateOversubscriber` 只在 WMV/MP4 条件路径；本安装全 MPG，正常路径按 0 处理**；`sub_4237B0` 的 play-movie 是正常的，但 `sub_488DC0` 的 MFSession 分支不是。
10. **对审计的修正**：审计 §5.2 item 7 / review-r2 把第二处 `___RTDynamicCast` 连到 Concurrency scheduler，并暗示 PPL 与正常路径相关；本 slice 的事实是：该 site 需要 PPL scheduler，而 PPL 由 MFSession 使用，MFSession **只在 WMV/MP4 影片**分支构造；本安装无 WMV/MP4，真跑 MF 调用 0、DirectShow 路径。因此该 site 是**条件可达**，不是正常路径；Live2D 的 RTTI 才是正常路径必须支持的。

### 5.8 第二轮复跑命令与读数（2026-12-17）

| 命令 | 读数（要点） |
|---|---|
| `node .tmp/redesign-verify/rtti-exception/alf-search.mjs` | SYS4INI 21109 条目；`.MOC` 238、`.MTN` 233；`SETL2DMOC.BIN` 存在 |
| `node .tmp/redesign-verify/rtti-exception/moc-scan.mjs` | `MOC files 238 with 46 32 D_ pattern 238 total pattern hits 5047` |
| `node .tmp/redesign-verify/rtti-exception/moc-evidence.mjs BM268A.MOC BM001A.MOC` | BM268A 18 处（首条 off 0x1c8 len 9 `D_FACE.00`，after `21 00 00 00 17 42 0f 01`）；BM001A 13 处（首条 off 0xf6 len 15 `D_HAIR_FRONT.00`，after `33 0a 42 5f 42 4f 44 59`） |
| `node .tmp/redesign-verify/rtti-exception/moc-extract.mjs BM001A.MOC BM268A.MOC BM581A.MOC` | 文件头 `6d 6f 63 0a`（"moc\n"）、版本字节 0x0a；分别来自 DATA6.ALF off 224971/0/42788 |
| `python3 .tmp/redesign-verify/rtti-exception/eh-scan.py` | `FuncInfo (magic 0x19930522): 544 with nTryBlocks: 75 with pESTypeList!=0: 0` |
| `rg -c '^i341' dist/views/data/SETL2DMOC.BIN.txt` / `^i345` / `^i34e` | 238 / 322 / 0；`rg -n '^i34e|^i352' dist/views/data/TITLE.BIN.txt` → `567:i352 0 0 0`, `568:i34e 5274 0 0 1` |
| `node packages/age-format/cli.mjs alf-list dist/install/SYS4INI.BIN` | 条目 21109；归档 8 个（DATA1..8.ALF） |
| `node tools/disasm-fn.mjs show sub_485620` / `show sub_485BA0` | `sub_485620` = MFSession 构造（0x668 B；0x485681 call `_TaskCollection::_TaskCollection`）；`sub_485BA0` = MFSession vtable 0x527A68 +0x10 |
| `grep -nE "call +sub_4C5050" ...lst` | 0x4BD6B7（`sub_4BD560` 装载成功路径） |
| `sed -n '316276,316290p' ...lst` | `sub_4C5050` 在 0x4C5248 取 PartsData 的 `[+0x10]` 源、0x4C5254 取 ModelContext `[+0x30]` 目的，0x4C5267 `call sub_4C4680` 复制 IDrawData 指针 |
| `python3 .../dis_ea.py 0x4C8320 0x...` / `sed` | `sub_4C8320`（DDTexture vtable+8）在 0x4C... 写 `??_7DDTextureContext@live2d@@6B@` |
| `sed -n '100...' ...c` / `grep -nE "call +sub_48(5AEF|5B8B|5B92)" ...lst` | `_TaskCollection::_Schedule` @0x485AEF、`_Cancel`/`_RunAndWait` @0x485B8B/0x485B92，均在 `sub_485880`（MFSession tick 的调用者） |
| `sed -n '0x4EFF8F'` / `node tools/disasm-fn.mjs show 0x4EFF9B` | `CallUnexpected` 在 0x4EFF9B 写 `[ptd+0x94]`（PTD 的当前异常规格）；`FindHandler` 0x4F05B4 读/清它 |
| `node tools/disasm-fn.mjs show sub_487A80` | `this[271]`（+0x43C）先置 0；`strstr(Str,"WMV")`/`strstr(Str,"MP4")` 命中置 1（0x487A90/0x487AB8） |
| `node tools/disasm-fn.mjs show sub_488DC0` | `v6 = this[1084]`（this[271]）；==1 才 `operator new(0x668)` + `sub_485620`（0x488F24）+ `sub_4803B0`（MFStartup）；==0 走 `CoCreateInstance` 的 DirectShow 图 |
| `node tools/disasm-fn.mjs show sub_454FA0` | 返回文件表条目（`this[261] + 80*a2`）的字符指针；`sub_4237B0` 0x42386A 把 `sub_454FA0(Engine+0xA609C, op1)` 传给 `sub_488DC0` |
| `node` readAlf + `rg` 统计 | 171 个 `.MPG`；无 `.WMV`/`.MP4` 文件；18 个 `MP4*.AGF`（`rg --files dist/install` 0 个 wmv/mp4） |
| `node` 读 `dist/views/data/*.txt` 的 `play-movie` | 只有 2 个资源 id：0x5247→`LOGO.MPG`（LOGO.BIN）、0x4e2c→`OP.MPG`（OP.BIN），均 MPG |
| `REQ-01M6K84KHPA1XF3B1HSHXME6W0` | done_reason：MF 7 / MFPlat 6 / EVR 在 boot→TITLE→影片→EU-ROOM→OPTION 所有实跑调用 0；影片走 DirectShow（quartz）；2026-11-09 LOGO 影片自然放完 |
| `grep -nE "call.*TaskCollection" ...lst` | `_TaskCollection` ctor 0x485681（MFSession）、Schedule 0x485AEF、Cancel/RunAndWait 0x4813ED/0x4813F4 与 0x485B8B/0x485B92；均在 MFSession 相关代码；未找到 MFSession 之外的 `_TaskCollection` 调用 |
