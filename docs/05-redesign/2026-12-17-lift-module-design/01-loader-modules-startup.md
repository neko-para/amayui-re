# 01 · 装载 / 模块 / 启动（PE 映射、IAT、启动链、AGERC / 动态模块）

> 模块：`01-loader-modules-startup` · 日期：2026-12-17 · 状态：**设计**（只读产出，不是实现）
> 前提：`docs/05-redesign/2026-12-17-lift-technical-plan.md`（下称“方案”）·
> `docs/05-redesign/2026-12-17-lift-verification/`（下称“核实”）的 `decisions.md`、`summary.md` 与
> `startup-loading.md`、`tls-lifecycle.md`、`threads.md`、`abi-signature.md`、`seh-bridge.md`、
> `cost-eh.md` §9；执行源 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（下称 AGE）与
> `corpus/assets/agerc/AGERC.DLL`（下称 AGERC）。
> 标签：**`[已核]`** = 核实报告或本设计补读的直接事实；**`[推断]`** = 由已核事实推出；**`[待核]`** = 需运行期/别的模块/实验确认。
> 本文件只写设计；不修改归档、方案、代码、语料、构建产物。

本模块的回答是：**怎样把 PE 镜像变成新 lift 里的“guest 模块”，怎样在编译期钉死静态 IAT，
怎样让 guest 自己的 CRT 启动链跑起来，以及动态模块（AGERC 与 Win32 系统 DLL）在两端各是什么契约。**
异常语义、shim 的 Win32 语义、CRT 函数本身、线程/栈/ABI 不在这里重做设计。

---

## 0. 关键设计决策（速查）

| # | 决策 | 依据 / 指向 | 主要消费方 |
|---|---|---|---|
| L1 | **启动 = 调用 guest 的 PE entry**。宿主不重实现 `___tmainCRTStartup`/`__cinit`/`doexit` 的初始化顺序；启动包装只装配环境，然后进入 guest 栈调用 entry。 | 顺序/失败语义/条件分支由 guest 代码自身保持（`startup-loading.md` §1.2–1.3）；方案 §1.2 允许“翻译或等价运行时”，本设计选“执行 guest 入口”，CRT 函数可由 `11` 逐个替换。 | 02/03、05、11、12 |
| L2 | **本版固定基址、不重定位**：AGE `0x400000`（必须；无 `.reloc`、无 `DYNAMIC_BASE`，且 CRT 把 hInstance=`0x400000` 写进 `_WinMain` 参数）；AGERC `0x10000000`。运行期与构建期都**不做** `.reloc` 重定位；范围冲突 = 启动失败（exit 2），不做旧式 fallback。 | `startup-loading.md` §1.1、§1.2.2、§1.8.2 A；AGERC `objdump -p`（DYNAMIC_BASE / `.reloc` 只作事实记录）；A4。重定位是未来独立设计，必须同时改 `.reloc`、生成代码地址物化、函数表/RTTI/pin。 | 04、02/03、08、12 |
| L3 | **4G arena 的宿主基址运行期决定，guest 基址是 32 位偏移**。装载器从不出现宿主地址字面量；`guest_ea`、模块 handle、`guest_fn32` 全是 32 位；模块/堆/栈/TEB 都由 04 在同一个 4G 区域内排布。 | 方案 §1.1/§1.3；`stack-arena.md` §0“基址不能硬编码（macOS `0x100000000` 不可用）”。 | 04、全部 |
| L4 | **模块表是模块/句柄的唯一真源**。模块句柄是**值**，不是 04 handle-table 条目：有 guest 镜像的模块 handle = 映射基址（AGE `0x400000`、AGERC `0x10000000`）；没有镜像的 shim 系统模块 handle 取独立**值域**（04 提供值域保留/校验，不提交页、不是 `reserveRegion`；01 发号/维护）。API 一律经模块表解析；不要求 shim handle 可解引用。 | 核实 §1.5.2：hInstance/HMODULE 被当 32 位值存/传，AGERC 的 handle 还被传进 `LoadIconA`；A8：模块句柄不是 handle-table 条目，`ShimHandleWindow` 改为值域保留。 | 04、10、11 |
| L5 | **静态 IAT 编译期目标解析 + 按需物化**：构建期由 import descriptor 求出槽位与导入身份，静态目标仍编译期确定（D7 不变）；`03` 的 T1 折叠分析给出每槽 `IatSlotPlan`（`IatUseClass`/`folded_call_sites`/`materialize_value`/`materialize_entry`）。**全部使用都能折叠为直接 host 调用且无数据读/取址/未知间接 → 01 不写 IAT 槽、02 不建 value/entry**；否则由 02 分配/注册合成值，01 写同一值，该值只作 guest 数据、**不是调用中转**。01 不自行发号。**DataDirectory[12] 不作为槽集合真源。** | `startup-loading.md` §1.1；`call-sites-iat.md` §1；D7；A11、用户 2026-12-17 IAT 意见；02 `IatSlotPlan`、03 T1 折叠、12 校验。 | 02、03、10、12 |
| L6 | **动态目标才走运行期注册**：`LoadLibrary`/`GetProcAddress` 只解析“已构建的 guest module manifest”与 `10` 的“已知 shim 模块 catalog”；不运行期 lift 任意 PE。动态目标经 02 的 `register_host_function`/`register_alias` 承接；静态 IAT 不使用该接口。 | D7、D13；旧 `platform-effort.md` 的“脚本指名 DLL”属 `[待核]`；A11/M7。 | 02、10 |
| L7 | **DllMain = 调模块 PE entry**（AGERC entry 是 `0x10032C08` 的 `DllEntryPoint`，不是直接找 `_DllMain@12`）；attach/detach 有引用计数；只有 guest 镜像模块有 DllMain。 | `startup-loading.md` §1.4.2；AGERC `.lst` 的 `DllEntryPoint` 与 `_DllMain@12` 两个不同 EA。 | 10、02 |
| L8 | **FLS 由 `GuestEnvProfile.fls_exports` 决定，默认 `Present`（4 个 `Fls*` 导出并真实实现）**；`05`/`11` 给每线程值/线程退出回调，`10` catalog 按 profile 回答。显式 `AbsentXp` profile 变体才走 TLS 回退，并由 `11`/`05`/`12` 登记 `__mtinit` 回退、`_freefls` 不执行、PTD 释放差异。 | `tls-lifecycle.md` §1.1.3/§1.6；A10（默认 profile 导出 4 个 Fls*；XP/缺 FLS 只作显式变体）；H11/M6/M15。 | 05、10、11、12 |
| L9 | **CPU 特征的唯一来源是 `09` 的 `CpuFeature`**（含 `IsProcessorFeaturePresent(10)=1`）；`01` 在启动时**消费并记录**，`10` 的 shim 转发；01 不复制固定答案表，不把宿主 CPU 当 guest CPU；C 初始化器 #4/#5 前答案必须就绪。 | D9；`startup-loading.md` §1.3.2；A14/M11/M15；`fp-persistent.md`。 | 09、10、11 |
| L10 | **执行源身份钉住**：manifest 带 sha256 + entry；main 不匹配 = 启动失败（exit 2）；guest DLL 文件缺失 = 126，有 lifted 代码的 DLL 哈希不匹配 = 进程终止（exit 2）。 | 旧 AOT 的 pin 原则（`aot_host.cpp:219`）按新模型重述；A28（01 负责 pin/启动/配置失败的 2）；旧 `sha256` 只作素材。 | 04、10、12 |
| L11 | **Stage 0 与完整集共用本模块的装载/模块/IAT/启动包装**；差异只在 guest 异常语义（06/07/11）。loader 调 entry/DllMain 是普通 host 调用：完整集同线程 guest 异常沿 guest 调用链传播（loader 不 catch），是否终止由 06 边界规则定；Stage 0 一律 terminate（A20）。`Command_Exit_Exception` 的 throw/catch 在 `sub_412290` 内（EA `0x4123C4`/`0x413551`）；正常退出唯一 override 是 06 的 `NormalExitSpecial`，01 只接退出接缝。 | `cost-eh.md` §9.2；`startup-loading.md` §1.4.3；A12、A20；`seh-bridge.md` §1.9。 | 06、07、11 |
| L12 | **PEB 由 01 创建/初始化**；`05` 的 `GuestThreadCtx` 只保存 PEB handle。**guest 段选择子常量由 01 的 `GuestEnvProfile` 单点定义**（07 的 CONTEXT 消费）；05 不提供 guest FS/GS 基址，`fs:0` 由 03/06 识别/改写，若生成期发现其它 guest 段访问则 03 abort。 | A3/H2/M15-①。01 只要求 05 提供 `GuestThreadCtx`/TEB 数据对象 + arena 栈；不要求 FS/GS 视图。 | 05、07、03/06 |
| L13 | **AGERC 生成范围由 `ModuleScope` 参数化**：只有 scope 包含 AGERC 时，其导出才作为 03 根/生成 body；shim-only 时由 01/10 回答导出（仍须显式实现或 trap），不生成 03 body。D13 延后不等于默认 stub。 | A29/M12；D13。 | 02、03、10、11、12 |
| L14 | **进程退出码合同**：0 正常 / **2 启动/pin/配置失败（01 负责）** / 3 guest trap/terminate（07） / 4 host 内部失败（07/12）。01 的启动/装载终止按 2/4 映射；guest 可见 API 失败不是进程退出。 | A28/M11；12 §5.3。 | 07、10、12 |

---

## 1. 范围 / 非目标 / 前提

### 1.1 本模块负责

- PE 读取与镜像映射：头、节、BSS、权限元数据；固定基址/`.reloc` 事实的识别（本版不重定位）；执行源 pin。
- 模块表与模块句柄：主镜像、guest 镜像 DLL（AGERC 及其他 manifest 模块）、shim 系统模块；
  loaded/attaching/attached/detached、引用计数、名字归一化、依赖加载。
- 导入表 / 导出表识别；**静态 IAT 的构建期目标表与按 import/IAT 槽用途的按需物化**（`IatSlotPlan.materialize_value`）；`Trap` 目标。
- 动态模块 API 的机制：`LoadLibraryA/W`、`GetProcAddress`、`GetModuleHandleA/W`、
  `FreeLibrary`；模块 PE entry 的 attach/detach/线程通知；AGERC 的 3 个入口与反向回调。
- 启动包装：进程/模块环境、入口参数的环境来源、**PEB 的创建/初始化**、**guest 段选择子常量**、
  `GuestThreadCtx`/TEB/TLS/FLS/PTD 的**启动接缝**（05 建 ctx/TEB/栈与每线程值；01 不建 FS/GS 视图）、
  `_WinMain` 的启动链（由 guest CRT 调它）、`ExitProcess` 挂点。
- 静态初始化（C 7 / C++ 16）/ atexit / 前终止表的**识别与根声明**；不重实现其运行顺序。
- `IsProcessorFeaturePresent` 的启动期使用与两端一致的值契约：**消费 09 的 `CpuFeature` 并记录**，不复制/不另立答案表（A14）。
- 诊断/一次性启动读数；与 04/02/03/05/06/07/09/10/11/12 的接口清单。

### 1.2 非目标（明确不在这里设计）

- PE 重定位：**本版不做运行期/构建期 `.reloc` 重定位**（A4）；未来若要支持，是同时改自身文档/02/04/08/12 的独立设计。
- 任意动态 PE 的运行时 lift（无 AOT 编译的模块）。
- shim 的 Win32 语义本身（`10`）：名字搜索的完整 Windows 语义、资源/版本/文件解析、LastError 值域的具体文档依据、COM、窗口、DShow/DSound 等。
- guest 线程创建、`GuestThreadCtx`/TEB 数据对象与 arena 栈、guard、每线程 TLS/FLS/PTD 值、FLS 回调执行时机（`05`）；
  **guest FS/GS 基址不提供**（A3）；PTD 字段与 guest EH 运行时的语义（`06`/`11`）。
- C++ EH/SEH4 语义、`Command_Exit_Exception` 的正常退出裁决、`_InitBadAllocException` 的保留/替换（`06`/`11`）。
- 函数入口发现、ABI 签名分类、`guest_fn32` 的内部分配算法（`02`/`03`）；**合成 guest_fn32 的命名空间/发号归 02**（A11）；本文件只给**必须提供**的接口与根集合。
- 硬件 fault 捕获/translator（`07`）；RTTI/`exception_ptr` 内部（`08`）。
- AGERC 的内部 UI/菜单/地图语义（`D13` 延后）；本文件只给装载/导出/句柄/资源与双向回调合同。
- 构建管线/验证工具的实现（`12`）。

### 1.3 前提与不可继承的旧前提

- 平台：**win x64 与 macOS arm64 同等重要**（D1）；所有 guest 可见 Win32 接口由 shim 实现、**不透传宿主系统**（D2）。
- guest 函数是 host ABI 函数；guest 内存/句柄是 32 位；4G arena + handle（方案 §1.1/§1.2/§1.8）；guest CRT 可被翻译或被 handle-aware 运行时替换。
- 静态 IAT 目标编译期已知（D7）；运行时注册只给 `LoadLibrary`/`GetProcAddress`/COM 等动态目标。**按需物化不改变 D7**：每个静态导入的 host 目标仍在编译期确定，只决定是否在 guest IAT 内存里物化一个 guest 数据值；调用点直接展开为真实 host 调用，不生成 IAT load→`lookup_fn32`→invoker 中转。
- **本版模块基址固定、不重定位**（A4）；**PEB 归 01、05 只存 PEB handle、guest 段选择子常量归 01**（A3）；**默认 `GuestEnvProfile` 导出并真实实现 `Fls*`**（A10）；**CPU 特征唯一来源 09**（A14）；**AGERC 生成范围由 `ModuleScope` 参数化**（A29）。
- 旧实现只作素材，不能因“旧 AOT 这样写/依赖了某物”成为前提（D10）；每条复用按新方案重新论证（§7）。
- AGERC 暂不研究，但方案不能默认为纯 stub（D13）；本模块保证其装载/导出/反向回调/资源契约，不在 Stage 0 假设它只是几个 no-op。

### 1.4 事实基线（直接引用核实，不重做核实）

| 事实 | 读数 / 位置 | 来源 |
|---|---|---|
| AGE 是 PE32 x86；ImageBase `0x400000`；entry RVA `0xEDBDE` → EA `0x4EDBDE`；SizeOfImage `0x1C4000`；8 节 | `.text`/`poly` RWX；`.data` 等 RW；`sec5` RawSize 0 | `startup-loading.md` §1.1 |
| AGE **无 `.reloc`、无 DYNAMIC_BASE**；无 TLS 目录/回调；无 LoadConfig/Exception/CLR 目录；导出目录 1 个导出 | DataDirectory[5]=0、[9]=0、[10]=0、[14]=0；`_GetClassObject@4` RVA `0xB52F0` → EA `0x4B52F0` | `startup-loading.md` §1.1 |
| AGE 导入 **18 DLL / 310 函数**（307 名 + 3 按序号：OLEAUT32 #8/#7/#9）；328 个槽（含 18 个 NUL）在 `0x51D000..0x51D520`；所有 descriptor 的 `OriginalFirstThunk=0`；文件 IAT 里是 **hint/name RVA** 或 ordinal 标志，不是宿主地址 | DataDirectory[12] = `0x11D080/0x520`，与 descriptor 槽集合不重合（前 0x80 未覆盖、后 0x80 压到 C++ 初始化表） | `startup-loading.md` §1.1、§1.9; `call-sites-iat.md` §1 |
| 入口 10 字节：`start` `0x4EDBDE` = `call 0x5044C4`（`__security_init_cookie`）+ `jmp 0x4EDA71`（`___tmainCRTStartup`；`.lst` 符号名，核实文字中也写作 `__tmainCRTStartup`）；`_WinMain@16` 唯一调用点在 `0x4EDB86` | hInstance 固定 `0x400000`，hPrevInstance=0，lpCmdLine 来自 `__wincmdln`，nShowCmd 来自 STARTUPINFO 或 10 | `startup-loading.md` §1.2.1–§1.2.2 |
| C 初始化器 7 个（`__initterm_e(0x51D568,0x51D588)`）；C++ 初始化器 16 个（`__cinit` 内联循环 `0x51D520..0x51D564`）；9 个初始化器登记 atexit；`__cinit` 还登记 `_atexit(0x50449E)`；条件 `_atexit(0x51C2E0)` | 两个空 `_initterm` 循环 `0x543CB8/0x543CC0` 是空操作；`0x543B80..` 的 RVA 表身份待核 | `startup-loading.md` §1.3.1–§1.3.3 |
| 退出：`_WinMain` 0/-1 → CRT `_exit` → `doexit`（atexit 链 → `0x51D58C..0x51D59C` 三个前终止函数 → 空表 `0x51D5A0..`）→ `ExitProcess`(IAT `0x51D224`) | `doexit` 自身有 SEH4 帧（`0x4EE1F2`） | `startup-loading.md` §1.2.3；`seh-bridge.md` §1.9.3 |
| `_set_se_translator`/`_set_new_handler` 安装在 `sub_412290`（`0x4122CE`/`0x4122D8`），同函数退出 catch 路径清 NULL（`0x41389C`/`0x4138A3`）；不在 CRT 启动段 | `sub_412290` 由 `_WinMain` `0x4BB517` 调用 | `startup-loading.md` §1.3.3、§1.4.3 |
| 正常退出使用 C++ 异常：`sub_412290` `0x4123C4` 抛 `Command_Exit_Exception`；同函数 `0x413551` catch；`_WinMain` 的 catch(...) 只包退出后的清理段 | 审计称“Quit 清理是 `_WinMain` catch”只对一半 | `startup-loading.md` §1.4.3；`cost-eh.md` §9.2 |
| AGERC：ImageBase `0x10000000`、SizeOfImage `0x1AC000`、`DYNAMIC_BASE`、有 `.reloc`（RVA `0x1A6000/0x44E8`）、无 TLS 目录；导入 7 DLL / 150 槽；21 个导出；entry RVA `0x32C08`（`.lst` `DllEntryPoint`）；`_DllMain@12` 在 `0x10034CA0` | 本设计 2026-12-17 用 `objdump -p` 复核头/目录；`DllEntryPoint`/`_DllMain@12` 读 `.lst` | `startup-loading.md` §1.4.2；本设计补读 |
| AGERC 的 3 个 AGE 用导出是 5 字节 `jmp` thunk（`_GetInstance@0` `0x10033121`、`_ShowDialog@12` `0x10033446`、`_OperateMenu@16` `0x10032A69`） | 18 个地图/碰撞导出也存在；`_GetInstance@0` 的返回值被当 HINSTANCE 传给 `LoadIconA` | `startup-loading.md` §1.4.2 |
| AGERC 的 `_DllMain@12` 在 `DLL_PROCESS_ATTACH` 里 `GetModuleHandleA(NULL)` + `GetProcAddress("_GetClassObject@4")`，之后 `_OperateMenu`/`_ShowDialog` 用 `"AGE:reg"`/`"AGE:IAGEService"` 回调 AGE 导出 | 构成 AGE↔AGERC 双向依赖；main 模块的 PE 导出必须可查 | `startup-loading.md` §1.4.2 |
| AGE 无 PE TLS 目录/回调；`fs:` 全在 `fs:0`（无 `fs:2C`）；CRT `__mtinit` 优先解析 FLS（4 个 Fls*），失败回退 Tls*；CRT 两个 OS 索引 `0x55A234`/`0x55A230` | `0x55EF58` 是 ConcRT 索引，不是 CRT PTD | `tls-lifecycle.md` §1.1；`startup-loading.md` §1.6 |
| `IsProcessorFeaturePresent` IAT 槽 `0x51D0B0`；C 初始化器 #4/#5（`0x4F110F`/`0x4F1644`）各调用一次，参数 0x0A | C init 的调用点；本设计未发现其它直接调用者（下界） | 本设计 2026-12-17 读 `.lst`（`grep` 结果） |
| `argc`/`retn` 等签名问题、call `[IAT]` 1450 / `mov` 135 / `jmp` 3；旧文档另有 202 处 `mov reg,[槽]` 读 | 不是本模块的签名结论；说明不能假设“所有 IAT 都可折叠不物化”，必须由 03 的逐槽 use plan 分类（用户 2026-12-17 IAT 意见） | `call-sites-iat.md` §1; `abi-signature.md` §0 |

---

## 2. 识别策略

### 2.1 输入与总原则

- **真源 = 被 pin 的 PE 字节与 PE 元数据**。`.lst`/`.c` 只作线索；折叠区（COLLAPSED）按 PE 字节重解码，不能因为 `.lst` 看不见就漏（`startup-loading.md` §1.5、`threads.md` §1.1）。
- 识别分两层：
  1. **构建期**：读 PE → 模块清单、导入身份、导出表、启动表、函数根、sha/entry、基址规划、静态 IAT 目标解析与 `IatSlotPlan`/按需物化决定。
  2. **运行期**：把 guest 镜像按清单映射、**按 `IatSlotPlan.materialize_value` 只写需要物化的 IAT 槽**、按 guest 调用展开模块加载/查询、执行 PE entry；
     只有名字来自运行期数据的动态解析才在运行期决策。
- 所有找不到/不一致都**显式**：构建期失败、生成 `Trap`、运行期 API 失败码或 abort，见 §5。
- 不假设固定计数（7/16/21 等）；从 PE 数据与启动代码的实际引用读数生成，形状不符即报错。

### 2.2 PE 与“模块身份 / 固定基址 / 重定位事实”的识别

**读什么**：`Machine`、`Magic`、`ImageBase`、`AddressOfEntryPoint`、`SizeOfImage`、`SizeOfHeaders`、节表、`DllCharacteristics`、DataDirectory[5]（BaseReloc）、[9]（TLS）、[0]（Export）、[1]（Import）、[2]（Resource）、[4]（Security）、[12]（IAT，仅记录）、`OriginalFirstThunk`/`FirstThunk`。

**规则**：

| 输入形态 | 识别结果 | 设计动作 |
|---|---|---|
| `ImageBase`（本版唯一的基址来源） | 模块 guest 基址；AGE 必须是 `0x400000`，AGERC 必须是 `0x10000000` | 构建期写入 manifest；04 预留；冲突 = 启动失败（exit 2） |
| `BaseReloc=0` 或 `DYNAMIC_BASE` 未置位 | 不能换基址的事实 | 基址必须 = `ImageBase`；本版没有备用基址路径 |
| `BaseReloc` 存在 / `DYNAMIC_BASE` 置位（AGERC） | 只记录事实；**本版仍不应用重定位** | 固定 `ImageBase`；重定位是未来独立设计（A4），不在构建期/运行期触发 |
| DataDirectory[9]（TLS）非 0 / 有 TLS 回调 | 静态 TLS 形态 | AGE/AGERC 均为 0；遇到即构建期报“不支持”，不静默忽略 |
| 模块有导出但无入口 / 入口不存在于代码节 | 坏模块 | 构建期拒绝 |
| 非 PE32 / 截断 / 损坏节表 | 坏输入 | 构建期拒绝（错误文本带原因） |
| 镜像头被 guest 读到 | 必需行为 | 映射必须包含 PE 头（`___tmainCRTStartup` 会读自己的 MZ/PE/magic/DataDirectory[14]） |

**AGERC 补读（2026-12-17 本设计 `objdump -p`）**：ImageBase `0x10000000`、SizeOfImage `0x1AC000`、entry RVA `0x32C08`、`.reloc` 在、DYNAMIC_BASE、TLS 目录 0、导出 21、导入 7 DLL/150 槽。它的 `.reloc`/DYNAMIC_BASE 只作为**事实记录**；本版固定 `0x10000000`，不应用重定位、不做 fallback（A4）。这是必要的：旧实现已记录 `_SetNameLenMax@20` 在换基址后写向旧堆区间（`RVA 0x367FB` 的 HIGHLOW）——未来重定位必须同时处理数据 `.reloc` 与生成代码地址物化，不能只改 loader。

**模块身份字段**（manifest）：`guest_name`（归一化，如 `AGE.EXE`、`AGERC.DLL`）、`guest_path`（guest/VFS 路径）、`sha256`、`entry_rva`、`image_base`、`size_of_image`、`size_of_headers`、`is_main`、`is_dll`、`in_codegen_scope`（`ModuleScope`，A29）、`code_pin_required`；`has_reloc`/`dynamic_base` 只记录事实，不产生可选基址。

### 2.3 导入表 / IAT 槽识别

**算法**（构建期，必须在任何 IAT 覆盖之前完成，因为文件里的名字就在第一跳 thunk 里）：

1. 从 DataDirectory[1]（Import Directory）开始遍历 descriptor，直到全 0 descriptor 终表；每个 descriptor 读 `Name`、`OriginalFirstThunk`（OFT）、`FirstThunk`（FT）、`TimeDateStamp`/`ForwarderChain`（只记录，AGE 全是 0/0）。
2. 名字数组的 RVA = `OFT != 0 ? OFT : FT`。**OFT=0 是合法形态**（AGE 18/18）：此时 FT 既承担名字数组也承担槽位。不得把 OFT=0 当坏表，也不得拿 FT 去“冒充” OFT 的诊断位置。
3. 沿名字数组读 thunk 直到 0：
   - 最高位为 1 → 按序号（`ordinal = thunk & 0xFFFF`，高位 `0x80000000` 的其余位一并校验）；
   - 否则是 hint/name RVA → 读 `IMAGE_IMPORT_BY_NAME`（hint + NUL 名字），定位名字节。
4. 槽位 EA = `module_image_base + FT_descriptor_base + 4*i`。**槽集合以 descriptor 遍历结果为准**，不采信 DataDirectory[12] 的 `RVA/Size`：
   - 该目录在 AGE 上既漏前 0x80 又越过后 0x80（压到 `0x51D520` 的 C++ 初始化表）；它只能作为诊断字段记录。
5. 校验：每个读出的 RVA 必须落在有 raw 数据的节或 PE 头；hint/name 必须 NUL 终止；槽位必须落在已映射的节范围内；同一 EA 不得被两个 descriptor 同时占用；同名描述符合并/明确报错；descriptor 数与槽数按遍历实际值，不写死。
6. 产出 `ImportSlot`：`{slot_rva, descriptor_index, dll_name, key={name|ordinal}, hint, slot_ea}`。`hint` 只作诊断。AGE 的 3 个按序号导入（OLEAUT32 #8/#7/#9）要求 `10` 的 catalog 支持按 ordinal 解析；ordinal 值不参与 hint 换算。
7. **用途判定（03/02/12 对齐）**：`03` 的 T1 折叠分析对每个槽给出 `IatSlotPlan`（02 定义；§3.4）：`IatUseClass use`、`folded_call_sites`、`materialize_value`、`materialize_entry`。`01` 只消费 `materialize_value` 决定是否写槽，不重新从字节猜用途；缺 `IatSlotPlan` 的槽是构建错误。`wsprintfA` 的 68 个可见点（61 direct + 7 IAT；均静态 T1）是“全部折叠且无数据读 → 不物化”的候选例（用户 2026-12-17 要求；具体以 03 的最终清单为准）。

**归并到绑定表**：每条 `ImportSlot` 的 `(dll_name, key)` 必须在 `10` 的 shim catalog 中有身份；`10` 给出目标（实现或 `Trap`）与 ABI/guest_fn32 规则（具体由 `10`/`02` 定，见 §4）；`01` 一律按 `IatSlotPlan.materialize_value` 决定是否写 `guest_fn32`。`01` 不相信 `hint`/`hint name` 本身。

**时序要求**：文件 IAT 映射后、第一条 guest 指令前，只对 `materialize_value=true` 的槽写绑定值；`materialize_value=false` 的槽**不写**（保留 PE 映射的文件内容；不把它当函数指针使用）。任何落到 DataDirectory[12] 但不在 descriptor 集合的槽都不属于导入槽，不得当成导入目标使用。

**不做的**：不按原 IAT（`.idata` 中 0x5C1024 等）查导入；`call-sites-iat.md` 已指出那里是 descriptor 字段；不把 IAT 值写宿主地址；不在运行时重新解析名字（只读构建 manifest）；不把 `materialize_value=false` 的 IAT 槽当调用目标/函数指针。

### 2.4 导出表与导出函数根识别

**读什么**：DataDirectory[0] 的 `IMAGE_EXPORT_DIRECTORY`（名字、ordinal base、函数数、名字数、`AddressOfFunctions`、`AddressOfNames`、`AddressOfNameOrdinals`）。

**规则**：
- 建立 `name → (ordinal, RVA)` 与 `ordinal → RVA` 两张查询表；导出名**区分大小写**（`GetProcAddress` 的 Windows 语义），模块名**不区分**。
- `RVA` 落在导出目录范围内 = forwarder 字符串。AGE/AGERC 的已知导出均非 forwarder；遇到 forwarder：构建期报不支持（不静默返回名字地址）。
- AGE：1 个导出 `_GetClassObject@4`（EA `0x4B52F0`，主模块恒在 `ModuleScope`）；AGERC：21 个导出，**全部**在 manifest 的导出表里登记（name/ordinal/RVA），不按“AGE 只取 3 个”收窄。18 个地图/碰撞导出可能被引擎数据动态点名（`startup-loading.md` §1.4.2；`platform-effort.md` 的运行期读数待复跑）。
- **`ModuleScope` 决定“是否作为 03 根/生成 body”**（A29/M12）：AGE 恒在 scope；AGERC 只有本轮生成范围包含它时，其导出/entry 才由 03 生成并作为 02 函数根。若 AGERC 为 shim-only（scope 不含），不生成 03 body；21 个导出 **仍须由 01/10 回答**（`10` 的 catalog 按 `GuestEnvProfile`/模块目录给出 `Implemented`/`PresentUnimplemented`(trap)，不得默认返回 0 的纯 stub）；导出 answer 必须指向 02 表中已注册的可调用目标。D13 延后不能替代这个显式 scope 决策，也不能用“无 manifest 就拒绝”把 AGERC 当不存在。
- **短跳 thunk 的导出**（AGERC 的 3 个是 5 字节 `jmp`；其余也可能）：
  - `GetProcAddress` 返回的 32 位值对 guest 来说必须是可调用的 `guest_fn32`；**in-scope guest 模块**的导出继承“导出 RVA 对应的 EA”（保持 Windows 的 HMODULE/导出地址关系），`out-of-scope` 模块由 10 的 catalog answer 给出目标（可引用该 EA 上注册的 host override，或 02 分配的合成值）。
  - 对 in-scope 模块：“导出 RVA 本身”必须是函数根，且该处的 `jmp` 目标也要在函数表可达；`01` 把导出 `FunctionRoot` 转为 `ModuleFnDesc` 交给 `02`（`register_module_functions`），`02/03` 必须保证 thunk 及其直接 `jmp` 目标都能被调用。若 02 无法给某个导出根 ABI/实现，**构建期失败**（因为 `GetProcAddress` 可能把任何导出交给 guest 的间接调用）。
  - AGERC 的 `_GetInstance@0` 等被 shim 替换时可以保留“导出 EA”作为 guest_fn32，由 02/10 把该 EA 的实现覆盖为 host shim（见 §4.3）；也可由 10 的 catalog 返回 02 分配的合成值。无论哪种，值必须已在 02 函数表中可调用。
- `DllEntryPoint`（AGERC `0x10032C08`）不是导出；它是 PE entry，另作为 `entry_rva` 进 manifest；`_DllMain@12`（`0x10034CA0`）不是 loader 直接调用的符号。out-of-scope 的 entry/DllMain 也必须由 10 提供显式实现（不是纯 stub 的默认 no-op）；否则 `LoadLibrary` 失败（§3.5/§5）。
- 导出根同时是 `GetProcAddress` 的结果来源；主镜像导出不依赖 shim catalog。

### 2.5 启动调用链识别（入口是这个，不是 `_WinMain`）

**识别出的链**（`startup-loading.md` §1.2）：
```
PE entry 0x4EDBDE (start)
  call __security_init_cookie 0x5044C4
  jmp  ___tmainCRTStartup 0x4EDA71
    ... GetStartupInfoW / HeapSetInformation / self-PE CLR scan /
        __heap_init / __mtinit / (empty initterm) / __ioinit /
        GetCommandLineA / ___crtGetEnvironmentStringsA / __setargv / __setenvp /
        __cinit / __wincmdln / STARTUPINFO → nShowCmd
    call _WinMain@16 0x4BA890
```
- **loader 只调用 PE entry**。`_WinMain` 由 guest CRT 通过 `0x4EDB86` 调用，参数全由 guest 栈/guest 逻辑生成：
  hInstance=0x400000、hPrevInstance=0、lpCmdLine=`__wincmdln()`、nShowCmd 由 `GetStartupInfoW` 的 STARTUPINFO 或 10 决定。loader 不直接调 `_WinMain`，也不替它算参数。
- **为什么必须调 entry**：C/C++ 初始化顺序、`__initterm_e` 的早停、`atexit` 登记、`__setargv`/`__setenvp` 的副作用、`_WinMain` 返回码到 `_exit` 的路径都在 guest CRT 代码里；宿主复制一份顺序等于把 CRT 语义搬进 loader，且会与 `11` 的替换策略冲突。这也符合方案“CRT/STL 翻译或等价运行时”，本设计选“执行 guest 入口，CRT 函数可替换”。
- **loader 需要提前准备好的环境**（由对应模块提供）：
  - 主模块已在模块表；静态导入的 shim 模块（18 个 DLL，含 `KERNEL32.DLL`）处于已加载；
  - IAT 按 `IatSlotPlan.materialize_value` 完成按需物化（未物化槽保持文件内容）；主镜像头/节已映射（CLR 自检读头）；
  - 命令行/环境块/STARTUPINFO（`10`/`11`）；
  - `09` 的 `CpuFeature` 取值（`10` 的 `IsProcessorFeaturePresent` shim 转发；§2.8）；
  - **PEB（01 创建/初始化）**；`05` 提供的 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈（**不要求 guest FS/GS 基址**，A3）；
  - TLS/FLS 分配 API（`05`+`10`）；PTD 的 guest 对象由 guest `__mtinit` 创建（或 `11` 替换时由 11 说明）；
  - 进程/线程/时钟/堆 API（`10`/`04`）。
- `__security_init_cookie` 使用 `GetSystemTimeAsFileTime`/`GetCurrentProcessId`/`GetCurrentThreadId`/`GetTickCount`/`QueryPerformanceCounter`（`startup-loading.md` §1.2.1）；这些是 shim/宿主值，但 guest 看不到宿主指针；cookie 值本身不作确定性判据。
- 入口自身的 `call`/`jmp` 目标（`___tmainCRTStartup`）由 `02/03` 的函数发现与尾跳处理覆盖；`01` 把 entry 根以 `ModuleFnDesc` 注册给 `02`（`register_module_functions`），启动链分析用于校验与启动读数。
- 入口链中**没有 `CreateThread`**（`startup-loading.md` §1.2.2）；后续线程由 `05` 设计，loader 的模块表会收到线程通知（§3.5）。
- `___tmainCRTStartup`（`0x4EDA71`）有 SEH4 帧（prolog call `0x4EDA78`），包住 `_WinMain` 调用；`_WinMain` 自身有 C++ catch(...) 清理帧。**这些帧的 lowering 归 06/03**；loader 只要求 entry 在 Stage 0 与完整集下都“可作为普通 host 函数调用”。

### 2.6 静态初始化 / atexit / 退出表的识别

- **不要硬编码“C 7 / C++ 16 / atexit 9”**。构建期从启动代码的实际引用读数抽取(指令/数据引用事实可由 `02`/`03` 的构建期分析提供；不得依赖 `.lst` 行号，也不得从任何符号名猜表内容)：
  - 从 `___tmainCRTStartup` 的 `0x4EDB57 call __cinit` 找到 `__cinit`（`0x4EE154`）；解出它的 `__initterm_e` 调用参数（C 表首尾 `0x51D568`/`0x51D588`）与内联 C++ 循环的首尾（`0x51D520`/`0x51D564`）；读指针数组、零哨兵与条目。
  - **只采信由启动代码引用到的表**。不要把 `.data` 里所有“看起来像函数指针”的 dword 都当初始化表：`0x543B80..0x543CB4` 那段 RVA 表身份未定，两个空 `_initterm` 循环（`0x543CB8`/`0x543CC0`）是空操作（`startup-loading.md` §1.3.3）；误当表会把非根 dword 塞进 02。
  - `__initterm_e` 的语义：首尾之间逐 4 字节调用，非 0 立即停止并由 CRT 走 `__amsg_exit`；顺序固定为表顺序（不是地址顺序）。C++ 表由 `__cinit` 内联循环按表顺序调用，无参数。
  - `__initp_misc_cfltcvt_tab`、`[0x52FDA0]`/`__fpmath`、`[0x55F2FC]` 等条件项只记录为“启动期间接作用”，其语义归 09/11；不把它们展开成主机逻辑。
- **atexit 识别**：
  - 9 个初始化器在初始化体内登记析构/清理；`__cinit` 在 C++ 表前登记 `_atexit(0x50449E)`（空循环）；`sub_429390` 有条件登记 `_atexit(0x51C2E0)`（非启动段条件路径，转 02/11 记录）。
  - 退出时 `doexit`（`0x4EE1EB`）的 atexit 链、`0x51D58C..0x51D59C` 的 3 个前终止函数（`0x4EC889`/`0x51309D`/`0x4EDF42`）、空表 `0x51D5A0..` 的身份全部记录；实际执行由 guest 完成。
  - 由 `_atexit` 直接参数产生的目标 EA 也列入函数根集合；折叠/条件路径的 `_atexit` 调用需在构建期扫描（`startup-loading.md` §1.3.3 记录了下界 ≥11，含折叠）。
- **无条件启动项**：C++ 初始化器 #16 `0x51C2A9` → `__ExceptionPtr::_InitBadAllocException`，atexit `0x51C423`；它不读 PTD 的 `+0x88/+0x8c/+0x90`，成功路径不抛，但使用 guest 对象模型（`rtti-exception.md`、`cost-eh.md` §9.2）。`01` 在 manifest 中记录**结构性站点**（`init_bad_alloc_site`，EA 0x51C2A9/0x51C423），并记录由 **08/11 唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）派生的构建标记** `has_init_bad_alloc_exception`（Keep=true、Stub=false；A13/M9）；`01` 不裁决 route、不代它构造对象。若选 Stub，`11` 负责替换/跳过并登记差异；结构站点仍保留在 manifest 供 12 验证。
- **不是启动项但必须识别**：
  - `_set_se_translator`/`_set_new_handler` 只在 `sub_412290`（主循环）安装、退出 catch 复位；它们的 per-thread 状态归 `06`/`11`，线程初始化归 `05`。`01` 在启动读数里记录这些调用点作为环境是否就绪的校验，但不把它们的安装搬到 loader。
  - C init #7 `0x503DFE` 的 `SetUnhandledExceptionFilter(__CxxUnhandledExceptionFilter)` 是启动期调用；`07`/`06` 决定 UEF 语义；`10` 提供 shim。
- **输出** `StartupTableManifest`：C 表/ C++ 表的条目 EA（按顺序）、`__cinit` 的早停语义、初始 atexit 登记（含 body 内登记）、前终止表、空表标记、`init_bad_alloc_site` 与 `StartupExceptionPtrRoute`/派生布尔 `has_init_bad_alloc_exception`、退出路径的 `_exit`/`doexit`/`ExitProcess` 关系。`01` 用它（a）把 in-scope 函数根交给 `02`（b）给 `11` 作为替换时的行为对照（c）做构建期一致性检查。
- **运行期的顺序不归 loader**：见 §3.7。

### 2.7 动态模块名 / 动态导出名识别

构建期扫描（展开 + 折叠重解码；`startup-loading.md` §1.5、`threads.md` §1.1 的方法），得到“动态解析清单”：

| 类别 | 已核调用点 / 形态 | 本设计的处理 |
|---|---|---|
| 静态名字 `LoadLibraryA/W` | `LoadLibraryA` 21 次（含 2 次经 `edi` 的 KERNEL32/COMCTL32）；`LoadLibraryW` 2 次（CRT/Concurrency） | 名字取自立即数/字符串；构建期必须能在 manifest（guest module）或 10 的 shim catalog（系统模块）中找到；找不到 = 运行期 126 |
| 引擎数据指名的 `LoadLibraryA` + `GetProcAddress` | `sub_4229D0`/`sub_42FEF0`，调用点 `0x422A30`/`0x42FF36` 与 `GetProcAddress` 两个；名字不是立即数 | **运行期动态路径**；只允许 manifest 或 shim catalog 已登记名字；实际名字/导出待核（旧文档称 SAVE.BIN/剧本来，运行期未复跑）；处理同“未知名字 → 126”并在诊断中点名 |
| AGERC 装载与导出解析 | `sub_48E730`（`0x48E74B` `LoadLibraryA("AGERC.DLL")`；3 个 `GetProcAddress` `0x48E7A8/0x48E7BA/0x48E7CC`） | 走 guest module 路径（映射/导出/entry/资源/版本）；导出实现是否由 03 生成由 `ModuleScope` 决定（A29）：in-scope=03 根/body；shim-only=01/10 回答（实现或 trap，不能默认 stub） |
| AGERC DllMain 反向查 AGE | `GetModuleHandleA(NULL)` `0x10034CDE` + `GetProcAddress("_GetClassObject@4")` `0x10034CF9`；之后的 `"AGE:reg"`/`"AGE:IAGEService"` | 主模块必须在 DllMain 前注册；`GetProcAddress` 必须查主模块 PE 导出目录；返回的 32 位 guest_fn32 要能被 `call reg` 调用 |
| CRT 的隐藏动态解析 | `__mtinit` 的 `GetModuleHandleW(L"KERNEL32.DLL")` + 4 个 `GetProcAddress("FlsAlloc"/"FlsGetValue"/"FlsSetValue"/"FlsFree")`（`0x4F0CED`..） | 启动前 `KERNEL32` 必须已加载；**默认 `GuestEnvProfile.fls_exports=Present`**：`10` 的 catalog 必须回答 4 个导出（`Implemented`），`05`/`11` 提供每线程值/回调；仅 `AbsentXp` 变体才全 absent→TLS 回退并登记差异（L8/A10/H11） |
| 其余 `GetProcAddress` | 展开层 31 个（`RegisterTouchWindow`、`SHGetFolderPathA`、`IsDebuggerPresent`、`DirectDrawCreate`、`DirectSoundCreate`、`Dwm*`、`LoadTypeLib`、`SetThreadExecutionState`、`_TrackMouseEvent`、`Close*Handle` 等）+ 折叠层至少 4 个（FLS） | 由 `10` catalog 提供导出/ABI；不存在时按 GetProcAddress 语义返回 0+127（guest 可能自行降级）；不得在 loader 里按名字猜实现 |
| `FreeLibrary` | 展开层 28 个 `call j_FreeLibrary*`；`_WinMain` 的 KERNEL32/COMCTL32、RCDLL 析构 `0x48E720` → `0x452F8B` 的 AGERC 卸载 | 走模块表引用计数；系统模块有静态导入引用时不卸载；guest DLL 真卸载（entry DETACH） |
| `GetModuleHandleA/W` | 展开层 `sub_4EC6D8`(0x4EC6EF) + 折叠 `__mtinit` + AGERC `0x10034CDE`；`GetModuleHandleA(NULL)` 返回主模块 | 只回答“已加载”；manifest 中已知但未 LoadLibrary 的 module（AGERC）返回 0；不得像旧实现那样预映射并让 GetModuleHandle 认为已加载 |

**输出**：`DynamicCallSite` 清单（EA/所属函数、API、名字来源、若已知则 module/export、失败时期望）给 `10` 做实现/测试；动态名字的未知项单列 `[待核]`，不得在构建期虚构名字。

**不做的**：不因为看到 `LoadLibraryA(<非立即数>)` 就开放任意 PE 的运行时 lift；不把旧 `kernel32_process.cpp` 的“系统里有没有”名单当新 catalog（只作事实素材）。

### 2.8 CPU 特征识别

- 识别 `IsProcessorFeaturePresent` 的导入身份（AGE IAT 槽 `0x51D0B0`，来自 KERNEL32）。
- 识别启动期的调用者：C 初始化器 #4 `0x4F110F`（调用点 `0x4F1111`）、#5 `0x4F1644`（调用点 `0x4F1646`），参数均为 `0x0A`（`PF_XMMI64_INSTRUCTIONS_AVAILABLE`，即 SSE2 可用性）。这两项在 `__cinit` 的 C 表内，用 §2.6 的同一套表抽取得到，不另设硬编码表。
- **唯一数据来源是 `09` 的 `CpuFeature`**（含 `IsProcessorFeaturePresent(10)=1`；D9/D2）：`01` **消费并记录**启动时使用的值，`10` 的 shim 转发它；`01` 不持有/不复制答案表（A14/M11/M15）。
- 该值会影响 CRT 选取哪条数学/FP 路径（#4/#5 的条件分支），因此必须在第一次 C 初始化之前就确定；`01` 只保证 `09` 的定义在启动环境中已经可用/被记录，不允许运行期按宿主 CPU 变化。
- 运行期对该 API 的其它调用同理：由 `10` 转发 `09` 的同一 `CpuFeature` 值。若未来需要“只模拟一套 FP 路径”，由 `09` 把不支持的位显式设为 0，而不是把宿主值透传（D2）。

### 2.9 构建期 vs 运行期（契约）

| 事项 | 构建期 | 运行期 |
|---|---|---|
| PE 解析 / sha / entry | 读文件、校验、产出 manifest；pin | 启动/装载时校验 manifest 与文件；不重新猜结构 |
| 模块基址 | manifest 固定；范围预留计划 | 按固定基址映射；不选 fallback、不重定位 |
| 导入身份 / IAT 槽 | 遍历 descriptor；关联 shim catalog；消费 03 的 `IatSlotPlan`；产出 binding table（含 `materialize_value`） | 只对 `materialize_value=true` 的槽写 `guest_fn32`；fold-only 槽不写/保持文件内容；不解析 hint/name、不查 shim catalog 名字 |
| 导出表 | 解析 PE export；建 name/ordinal 表；`ModuleScope` 内的导出作为 03 根/`ModuleFnDesc`；scope 外的导出保留 manifest 回答 | 随模块装载注册激活；只查已装载模块的导出；scope 外由 01/10 回答 |
| 启动表/atexit | 从启动代码抽取；in-scope 根交给 02；给 11 对照；`StartupExceptionPtrRoute` 派生标记 | guest 自己按原顺序执行 |
| CPU 特征 | 读取 `09` 的 `CpuFeature` 定义（不复制）；`10` 转发 | 调用返回 09 的同一值 |
| `LoadLibrary`/`GetProcAddress` | 列出静态/动态调用点与允许的名字来源 | 查模块表/导出表/catalog；失败走 API 错误 |
| DllMain / 依赖 | 标记 entry/DLL；依赖由 import 识别；`ModuleScope` 决定 entry/导出实现来源 | attach/detach、引用计数、线程通知；A20 异常边界 |
| 异常 | 只识别启动帧、throw/catch 点（06） | 不在此模块裁决；Stage 0/full 的 06/07 边界 |

### 2.10 误判 / 缺失 / 歧义时的动作

- PE 解析失败、节表/导入/导出 RVA 无法映射、descriptor 无终止、名字无 NUL、槽位重复：**构建期失败**。
- 导入 DLL 不在候选 catalog / 不在 manifest：**构建期失败**（Windows loader 也会因静态导入缺 DLL 失败；不能假装加载成功）。
- 导入函数有 ABI 但无实现：生成 `Trap` 目标 + 构建报告（不阻塞未用到的可选导入）；有实现无 ABI：**构建期失败**。
- **in-scope** 导出根没有 ABI/实现、导出 thunk 的 `jmp` 目标不在可调用集合：**构建期失败**（动态 GetProcAddress 可能取到它）。out-of-scope（如 shim-only AGERC）的 21 个导出必须由 01/10 逐个回答（实现或 trap），不得默认返回 0/纯 stub；missing answer = 构建失败/明确的 `GetProcAddress` 失败（§4.3）。
- **in-scope** 启动表形状不符合已知模式（`__initterm_e`/内联循环/`doexit` 数组）：**构建期失败**并打印 EA/模式；不猜 7/16。
- 动态名字不在 manifest/catalog：运行期 API 返回失败（`10` 按 Windows 错误码映射），诊断点名名字与调用点；不自动 lift。
- AGERC 文件缺失/哈希不符：DLL 缺失走 `LoadLibrary` 失败（126）；有 lifted 代码的哈希不符走进程终止 exit 2（§5）；主镜像缺失/不符同样是启动失败 exit 2。
- 任何“先按旧布局预设、冲突后再换”的行为一律不做；范围冲突是装配错误。

---

## 3. 生成 / 运行期设计

### 3.1 生成物与数据模型

构建管线（`12` 组织，`01` 定义 schema）为每个执行源生成：

```cpp
// ---- 静态 manifest（构建期，与运行期无关的 host 数据） ----
enum class ModuleKind { MainExe, GuestDll, ShimSystem };

struct ExportDesc { std::string name; uint16_t ordinal; uint32_t rva; bool forwarder; };
struct ImportKey  { std::string name; uint16_t ordinal; bool by_ordinal; };

enum class ImportTargetKind { Shim, Trap };
struct ImportBinding {
    uint32_t slot_rva;
    uint32_t slot_ea;          // base + slot_rva；写 guest 用的地址
    uint32_t descriptor_index;
    std::string dll_name;
    ImportKey key;
    uint16_t hint;             // 仅诊断
    uint32_t original_thunk_value; // PE 文件里的 hint/name RVA 或 ordinal 标志；仅 fold-only 自检/诊断
    ImportTargetKind kind;
    uint32_t shim_symbol_id;   // kind==Shim 时有效
    IatSlotPlan plan;          // 02 定义 / 03 用途分析输出（materialize_value/entry、folded_call_sites）
    uint32_t guest_fn32;       // 02 分配的合成值；仅在 plan.materialize_value 时写入 guest IAT
    uint32_t abi_id;           // AbiId（02/10）；直接 host 调用所需（不等于写 IAT 槽）
};

// 01 的根记录；与 02 的 ModuleFnDesc 字段 1:1（P6）
// ⛔ 不含 ABI/guest_fn32：02 从机器事实派生 ABI，并生成 guest_fn32/FunctionEntry
enum class RootKind { Entry, DllEntry, Export, InitTable, AtexitTarget, OtherAddressTaken };
using Why = RootKind; // 02 文档中旧称 FunctionRoot::Why；与 RootKind 同值

struct FunctionRoot {
    uint32_t ea;               // 01 计算：固定 base + rva
    ModuleId module_id;        // 01 的模块 id（ModuleScope 内模块）
    RootKind root_kind;        // Entry/DllEntry/Export/InitTable/AtexitTarget/OtherAddressTaken
    std::string export_name;   // 可选；Export 时填 PE export 名（非 Export 为空）
    bool has_export_name;
    uint16_t ordinal;          // 可选；PE export ordinal（仅 has_ordinal 时有效）
    bool has_ordinal;
    uint32_t owner;            // RootOwnerId：01 的根 owner（模块/根清单/init 表/atexit 表 owner）
    uint32_t rva;              // 可选；01 填 (ea - 固定 base)，02 校验 ea == base + rva
};
// 01 → 02：把 FunctionRoot 转为 02::ModuleFnDesc（字段同上；export_name 为空 → nullptr），
// 一次调用 register_module_functions(span<const ModuleFnDesc>)；见 §4.2。
```

**01 根列表 → `ModuleFnDesc.root_kind` 的映射（P6）**：

| 01 的根来源 | `root_kind` | `export_name`/`ordinal` | `owner` / `rva` |
|---|---|---|---|
| PE entry（AGE `0x4EDBDE`；其他 manifest 模块的 entry） | `Entry` | 不填 | 模块 owner；`ea - module.image_base` |
| 模块 PE entry 为 DLL 入口（AGERC `0x10032C08` 的 `DllEntryPoint`） | `DllEntry` | 不填 | 模块 owner；`ea - base` |
| PE 导出（AGE `_GetClassObject@4`；AGERC 21 个，仅 in-scope 时） | `Export` | 填 PE export 名与 ordinal（`has_ordinal`） | 模块 owner；`ea - base` |
| C / C++ 初始化表条目（`__cinit` 的 7/16 表） | `InitTable` | 不填 | 对应 init 表 owner；`ea - base` |
| atexit/onexit/前终止表目标 | `AtexitTarget` | 不填 | 对应 atexit/前终止表 owner；`ea - base` |
| 其它 in-scope address-taken 根（回调/`_set_se_*` 目标等） | `OtherAddressTaken` | 不填（除非同时是导出） | 根清单/模块 owner；`ea - base` |

> 一个 EA 同时有多种来源时，**01 的根清单只登记一次**并选一个 `root_kind`（构造规则：Entry > DllEntry > Export > InitTable/AtexitTarget > OtherAddressTaken；导出名/ordinal 随之）；不要重复登记同一 EA 的多个根；重复由 02 报 `root_duplicate`。

```cpp
struct StartupTableManifest {
    std::vector<uint32_t> c_entries;       // 按表顺序；零哨兵不进
    std::vector<uint32_t> cpp_entries;
    std::vector<uint32_t> initial_atexit;  // 构建期能观察到的初始登记
    std::vector<uint32_t> preterminate;    // doexit 的 0x51D58C.. 形态
    bool has_empty_initterm_loops;
    // StartupExceptionPtrRoute 由 08/11 唯一定义（A13/M9）；01 不定义第二份枚举
    bool has_init_bad_alloc_exception;     // A13：route==Keep 派生；不是第二份裁决
    uint32_t init_bad_alloc_site_ea;       // 结构性：0x51C2A9
    uint32_t init_bad_alloc_atexit_ea;     // 结构性：0x51C423
    std::vector<uint32_t> conditional_atexit_sites;
    uint32_t exit_call_site;               // ExitProcess 绑定点（诊断用）
};

struct ModuleManifest {
    ModuleKind kind;
    std::string guest_name;      // 归一化大写不带路径
    std::string guest_path;      // guest/VFS 路径（如 "<game>\\AGERC.DLL"）
    std::string sha256;
    uint32_t image_base;         // guest 偏移，固定
    uint32_t size_of_image;
    uint32_t size_of_headers;
    uint32_t entry_rva;          // EXE entry 或 DLL entry（DllEntryPoint）
    bool is_dll;
    bool has_reloc;              // 事实记录；本版不应用（A4）
    bool dynamic_base;           // 事实记录；本版不应用（A4）
    bool has_tls_directory;
    bool in_codegen_scope;       // ModuleScope（A29）：只有 true 的模块产生 03 根/body
    bool code_pin_required;      // 有 lifted 代码/需要按字节 pin
    std::vector<ExportDesc> exports; // 所有导出都在；是否作 03 根看 in_codegen_scope
    std::vector<ImportBinding> imports;
    std::vector<FunctionRoot> roots;
    StartupTableManifest startup;
    uint32_t resource_rva, resource_size;
};

struct ModuleScope {             // 12 的生成范围开关；01/11/12 共用（A29/M12）
    std::vector<std::string> lifted_modules; // 本轮生成 03 body/根；main 必在
    bool includes(const ModuleManifest& m) const;
};

struct ModuleSetManifest {       // 本次产品内置的闭集
    std::vector<ModuleManifest> modules; // MainExe + 可动态装载的 GuestDll
    ModuleScope scope;           // AGE 恒在；AGERC 可入可出
    std::string main_name;
};

// 运行期由 10 生成/提供的 shim 目录（构建期即确定符号/guest_fn32/ABI）
struct ShimModuleDesc {
    std::string module_name;     // 归一化；如 KERNEL32.DLL
    bool statically_imported;    // 主镜像静态导入与否（决定初始 loaded）
    std::vector<ShimExportDesc> exports; // name/ordinal, guest_fn32(引用 02), abi_id, impl_id
};

struct ShimCatalog {
    std::vector<ShimModuleDesc> modules;
    // CPU 特征不在此复制：IsProcessorFeaturePresent 由 10 转发 09 的 CpuFeature（A14）
    // + 名字与导出查询（resolve_import/resolve_dynamic_export，按 GuestEnvProfile）；只由 10 提供
};
```

运行期模块表：

```cpp
enum class ModuleState { Known, Attaching, Loaded, Detached, Failed };

struct ModuleRecord {
    uint32_t handle;             // HMODULE 值（不是 04 handle-table 条目）；guest 镜像=base；shim=独立值域
    ModuleKind kind;
    const ModuleManifest* manifest; // guest 镜像模块（Main/Dll）；Shim 为 nullptr
    const ShimModuleDesc* shim;     // ShimSystem；Guest 为 nullptr
    std::string name;            // 归一化名称
    uint32_t base;               // guest 镜像基址（仅 Guest/Main）；Shim 无镜像 = 0
    uint32_t size;
    uint32_t explicit_loads;     // 显式 LoadLibrary 计数（FreeLibrary 递减）
    uint32_t static_refs;        // 主镜像/已加载 guest DLL 的静态 import 引用数
    ModuleState state;
    std::string file_path;       // guest DLL 的文件来源（VFS）
};
```

- 模块表（`ModuleTable`）是 `name → record` 与 `handle → record` 的唯一查询源，进程级；变更在 loader lock 下（递归锁，见 §3.5）。
- `ModuleSetManifest` 是闭集；运行期不会创建 manifest 之外的新 guest 模块。
- **模块 handle**：
  - `MainExe`/`GuestDll`：`handle = base`（AGE `0x400000`，AGERC `0x10000000`）。Guest 约定 `GetModuleHandle(NULL)` 与 `_WinMain` 的 hInstance 是同一个 32 位值。
  - `ShimSystem`：模块 handle 是**非映射 32 位值**，从 04 提供的**值域**（不是 `reserveRegion`/页区；不提交页）中由 01 发号（稳定、唯一；A8）。它**没有可解引用的 guest 镜像**；资源/版本等 API 必须经模块表。此处不继承旧 `0x7F000000 + index*64K` 的编号。
- **名字归一化**：模块名去路径、ASCII 大小写不敏感、无扩展名时按 shim catalog 规则补 `.DLL`（`10` 定）；导出名大小写敏感。`GetModuleHandleA(NULL)` 用主模块。
- **`guest_fn32`**：
  - guest 镜像中的函数：`guest_fn32 = guest EA`（对导出保持 `base + RVA` 关系；见 §2.4）。
  - shim 函数：由构建期 catalog 给的稳定 32 位值；与 guest code/模块基址不冲突（值域与 04/02 协商标定）。不保证 shim 的 `guest_fn32` 落在其模块 handle 附近（`fn - HMODULE` 关系只对 guest 镜像导出成立）。
  - 任何 guest 内存中保存的函数指针只能是 `guest_fn32`，不得是 host 函数指针。

### 3.2 模块地址计划与 4G arena 的关系（与 `04` 的接口）

**宿主角与 guest 角分开写**：

- `04` 在运行期挑选一个 4 GiB 的宿主保留区（4 GiB 对齐，具体能力/对齐要求由 04 的实验给；不得硬编码 `0x100000000` 或任何宿主字面量）。`arena_base` 是宿主地址；`guest_ea` 是相对 `arena_base` 的 32 位偏移。
- `01` 的模块基址全部是 **guest_ea**。AGE `0x400000` 是 PE 的 `ImageBase`，也是 guest 偏移；它和宿主 `arena_base` 无关。所有访存经 `04` 的 `guest_read/write(arena_base + guest_ea)`。
- `01` 在启动装配前把**固定镜像范围**交给 `04`（在 04 分配堆/栈/TEB/其它区域之前）；按 04 的接口是对每个模块调用 `Arena::reserveRegion({kind=Image, fixedBase=ImageBase, mustBeFixed})`（N6），不是批接口：
  - `MainExe`: `[0x400000, 0x400000+0x1C4000)`（AGE；`SizeOfImage` 以 manifest 为准）；
  - 每个 `GuestDll` 的 manifest 基址范围（AGERC `[0x10000000, 0x101AC000)`）；
  - 之后 `04` 才分配 guest 堆、栈、TEB/PEB、TLS/FLS 数组、PTD 等；任何这些区域与模块固定范围重叠 = **装配错误**，不是“挪模块”。
- **值域（不是区域）单列**（A8/A11）：`ShimSystem` 的模块 handle 值、`02` 的合成 `guest_fn32` 值不是可映射地址、不调用 `reserveRegion`/`commit`。04 提供**值域保留/校验**（不提交页；具体 API 名待 04 对齐，如 `reserveValueRange`/`validateValueRange`）；01 从模块句柄值域发号并检查不与模块/堆/栈/系统句柄/`win_handle32` 冲突；02 从合成函数值域发号；10 的 catalog 引用 02 的值；12 生成/校验唯一性。`ShimHandleWindow` 不再作为页区保留（A8/M12）。
- 基址冲突策略：**本版固定基址、不做运行期/构建期重定位**（A4）。AGE 无 `.reloc` 且 hInstance 写死 `0x400000`；AGERC 本版固定 `0x10000000`。旧实现“冲突就换 `agerc_fallback_base` 但不应用 `.reloc`”是必须移除的布局 bug（旧 `_SetNameLenMax@20` 会写到旧堆）。未来若支持重定位，是同时改 `.reloc`/生成代码地址物化/函数表/RTTI/pin 的独立设计，不在本设计内。
- 映射内容：PE 头（`SizeOfHeaders`）、每个节 raw 字节（拷贝 `min(SizeOfRawData, VirtualSize)`）、BSS/尾部零填充到 `VirtualSize`，并提交到 `SizeOfImage`；保持 section 头/目录字段原样（guest 的 self-PE 扫描依赖它）。`SizeOfRawData > VirtualSize` 的填充仍要满足文件范围校验（旧 `image.cpp` 的经验可复用，见 §7）。`04` 没有 `map_guest_image` 时，01 用 `Arena::host()/base()` + `commit` + `guest_write` 写入（N6）；若 04 提供镜像映射 helper，01 只提供 manifest/字节并校验。
- 镜像权限元数据由 manifest/映射记录，是否在 guest 内存 helper 上强制读/写权限由 `04`/`03` 定；AGE 的 8 节全是 RW(X)，不是本版主要风险；不把“权限”当作模块表职责。
- 映射前校验：04 的固定范围已保留；文件读数与 manifest 的 sha/entry 相符；`SizeOfImage` 不越 4G；入口在映射范围内。校验失败不产生“半载入”（写之前先验证）。
- 文件来源：`04`/`10` 的 VFS 按 `guest_path` 读；**不**调用宿主 `LoadLibrary`/`GetProcAddress`/`GetFileVersionInfo` 来装载 guest PE（win64 上 32 位 PE 本就不能当 64 位模块用；macOS 没有 Win32 loader；D2）。文件缺失/哈希不符的处理见 L10/§5。
- AGERC 的基线**不在启动时预映射**：启动只注册其 manifest；`LoadLibrary("AGERC.DLL")` 时才读文件/映射/绑定/调用 entry。这样 `GetModuleHandle("AGERC.DLL")` 在装载前返回 0（与 Windows 语义一致；旧实现曾预映射但用 `agerc_loaded` 标志挡住）。资源/版本需要在装载后使用；`GetFileVersionInfoA` 按磁盘文件读，所以装载时文件就是同一个被 pin 的文件。

### 3.3 模块表操作与生命周期（伪代码）

```cpp
// 仅示意；名字解析的具体错误码/LastError 由 10 按 Win32 文档给
Result<ModuleRecord*> ModuleTable::load(const std::string& guest_name) {
    auto* rec = find_by_name_normalized(guest_name);
    if (rec && rec->kind == MainExe) return rec; // 主模块不记可卸载引用，不重入 entry
    if (rec && (rec->state == Loaded || rec->state == Attaching)) {
        rec->explicit_loads++;
        return rec;                          // 已加载：不重复 DllMain
    }
    if (!rec) return Error::ModuleNotFound;  // 10 -> GetLastError=ERROR_MOD_NOT_FOUND
    if (rec->kind == ShimSystem) {
        rec->state = Attaching;
        for (dep : /* catalog 的依赖，如有 */) ensure_loaded(dep);
        rec->state = Loaded; rec->explicit_loads = 1; return rec; // shim 无 DllMain，无镜像
    }
    // guest DLL：文件、pin、依赖、映射、IAT、导出激活、DllMain
    rec->state = Attaching;
    auto bytes = vfs.read(rec->guest_path);             // 04/10 VFS
    if (!bytes) { rec->state = Detached; return Error::ModuleNotFound; } // 126
    if (rec->manifest->code_pin_required && !verify_pin(bytes,*rec->manifest))
        fatal_abort("module pin mismatch", rec->name, /*exit*/2);  // 不静默换文件（A28）
    for (dep : imported_modules(*rec->manifest))          // import 依赖先加载，并给 dep 加 static_refs
        if (!ensure_loaded(dep) || !add_static_ref(dep)) { rollback; return Error::ModuleNotFound; }
    map_image_fresh(rec, *bytes);                        // 头/节/BSS；旧内容作废
    materialize_iat(*rec);                               // 仅 plan.materialize_value 的槽写；见 §3.4
    // in_codegen_scope：01 由 FunctionRoot 构造 ModuleFnDesc → 02 register_module_functions(span)；
    // 02 由此派生 ABI/guest_fn32；01 不提供 ABI/guest_fn32。scope 外不注册 03 根。
    if (rec->manifest->in_codegen_scope) register_module_roots(rec);
    register_exports(rec);                               // 激活 manifest 的导出查询（A29）
    if (!call_dll_entry(rec, DLL_PROCESS_ATTACH /*1*/, 0)) {
        rollback_deps(rec); rec->state = Failed; return Error::DllInitFailed; // 见 10 的错误码
    }
    rec->state = Loaded; rec->explicit_loads = 1;
    return rec;
}

bool ModuleTable::free(uint32_t handle) {
    auto* rec = lookup_loaded(handle); if (!rec) return false;
    if (rec->kind == MainExe) return false;          // 主模块不可卸载（10 记录错误）
    if (rec->explicit_loads == 0) return false;      // 没有可释放的 LoadLibrary 引用
    rec->explicit_loads--;
    if (rec->explicit_loads != 0 || rec->static_refs != 0) return true; // 仍被引用
    if (rec->kind == GuestDll) {
        call_dll_entry(rec, DLL_PROCESS_DETACH /*0*/, 0); // 返回值忽略
        detach_dependencies(rec);                    // 释放对依赖模块的 static_refs
    }
    rec->state = Detached;                           // 句柄今后不解析；镜像保留/下次重读
    return true;
}
```

- **DllMain 的调用点**：`call_dll_entry` 调的是模块 PE entry（AGERC `0x10032C08` 的 `DllEntryPoint`），不是按符号找 `_DllMain@12`。`01` 用 `02/03` 的 typed invocation（已知 Windows 原型 `BOOL WINAPI(HINSTANCE,DWORD,LPVOID)`），不猜签名。**loader 调 entry/DllMain 是普通 host 调用**：完整集同线程 guest 异常可沿 guest 调用链传播（loader 不 catch），是否终止由 06 的边界规则定；Stage 0 一律 terminate（A20）。
- **加载失败回滚**：attach 的 entry 返回 0 → 撤销导出激活/依赖引用，标记 Failed/Detached；是否对已 attach 的依赖回滚引用按表处理。**失败时是否调用 DETACH**（Windows loader 行为）标记 `[待核]`；本设计选择不在 attach 失败后调 DETACH，避免在 loader 失败时再执行 guest 代码（10 可按实测调整）。
- **重新 LoadLibrary**：guest 镜像在 Detached 后再次 attach 时**重新读文件并覆盖镜像**（这样 guest 的 static data 回到初值，与 Windows 重新装载语义一致）；若 04 支持释放固定范围，也可释放后重映射。主镜像保持常驻。
- **DllMain 线程通知**：`05` 创建/退出 guest 线程时调用 loader 钩子：
  - `notify_thread_attach(ThreadCtx&)`：对每个已加载的 guest DLL 调 entry(`DLL_THREAD_ATTACH`=2)；
  - `notify_thread_detach(ThreadCtx&)`：在线程 teardown 前调 entry(`DLL_THREAD_DETACH`=3)。
  - Windows 语义：LoadLibrary 时对已存在线程不补发 THREAD_ATTACH；之后新建线程才通知；本设计照此；`05` 的线程初始化必须在通知前完成。shim 模块没有 DllMain，不收通知。Stage 0 是否需要此通知由 AGERC 的 CRT 需求决定；先按契约提供钩子，若 06/11 在 Stage 0 关闭 guest CRT 则退化为 no-op（显式登记）。
- **loader lock**：用进程级递归锁保护模块表/引用计数；`DllMain` 在持锁下调用（与 Windows loader lock 的常见可重入语义一致）。`DllMain` 中的 `GetProcAddress`/`GetModuleHandle` 可重入；`DllMain` 中再 `LoadLibrary` 由递归锁/状态机处理（不宣称与 Windows 完全等价，见 §8）。**锁必须 RAII**：完整集 guest 异常穿出时释放锁并继续按 06 的传播规则，不能被 host `catch(...)` 吞掉。
- **进程退出**：`ExitProcess` shim（10）不返回；是否对仍加载的 guest DLL 调 `DLL_PROCESS_DETACH` 作为显式边界：正常路径中 AGERC 已在 `_WinMain` 清理段被 `FreeLibrary`，所以本版**不**在 `ExitProcess` 里再遍历执行 DllMain，避免退出时执行 guest 代码；如未来发现其它 guest DLL 依赖进程 detach，再补并实验（§8）。`ExitProcess` 退出码/日志收尾与 `07`/`12` 统一（§5）。
- **模块表查询**：`GetModuleHandle*` 只返回 state=Loaded/Attaching 的模块（Attaching 允许 DllMain 内查询）；manifest 已知但未装载的返回 0。`GetProcAddress` 对 Detached/未知句柄失败。`FreeLibrary` 对主模块返回失败（由 10 映射错误码）。这些状态与旧实现“预映射但 loaded 标志”的不同处见 §7。

### 3.4 静态 IAT：编译期目标解析与按需物化

**D7 不变**：每个静态导入的 host 目标仍在编译期确定；本节的“按需”只决定**是否在 guest IAT 内存里物化一个 guest 数据值**，不改变目标/ABI 的静态解析。**调用点直接展开为真实 host 函数调用**（T1），不生成 `IAT load → lookup_fn32 → invoker` 链；合成 `guest_fn32` 只在 guest-visible 数据读/取址/无法静态证明的间接调用时存在，**不是调用中转**。

**输入：`IatSlotPlan`（02 定义形状；03 的 T1 折叠/数据流分析填；12 校验；01 消费）**

```cpp
// 02 §4.1 的 canonical 形状（01 不另定义/不重算）
enum class IatUseClass : u8 {
  CallOnlyFolded,   // 所有使用均为 T1 直接折叠（call [IAT] / 唯一 mov reg,[IAT]; call reg 且只作 call target）
  DataRead,         // guest 读槽值（比较/传数据/存值）
  AddressTaken,     // 槽/值地址被取
  UnknownIndirect,  // 值进入不能静态证明的间接调用
  Mixed             // 折叠调用 + 数据/取址/未知间接
};
struct IatSlotPlan {
  guest_ea slot_ea;
  ModuleId module;
  const char* import_key;
  IatUseClass use;
  bool materialize_value = false;   // 需要 guest 可见的合成 guest_fn32
  bool materialize_entry = false;   // 需要 FunctionEntry/FnTableEntry
  std::vector<guest_ea> folded_call_sites; // T1 直接折叠点
};
```

| `IatUseClass` | `materialize_value` | 01 的装载行为 | 02/03 |
|---|---|---|---|
| `CallOnlyFolded` | **false** | **不写 IAT 槽**；槽保持 PE 映射的文件内容；**不作为函数指针使用** | 03 直接 host 调用；02 不要求 value/entry；`folded_call_sites` 是验证读数 |
| `DataRead` / `AddressTaken` / `UnknownIndirect` / `Mixed` | **true** | 写 02 分配的合成 `guest_fn32` 到 `slot_ea`；值只作 guest 数据（后续若被 guest 当函数指针调用，走 02 正常函数表解析，不是 loader 的中转） | 02 分配/注册 value（`materialize_entry` 时建表项）；03 对可证明的调用点仍直接 host 调用 |

```cpp
// 01 的装载/写入接口；只消费 plan，不重算用途
void materialize_iat(ModuleRecord& rec) {
    for (const ImportBinding& b : rec.manifest->imports) {
        if (!b.plan.materialize_value) continue;      // fold-only：不写，保留 PE 文件值
        guest_write32(rec.base + b.slot_rva, b.guest_fn32); // 02 输出的合成值（guest 数据）
    }
    verify_iat_materialization(rec);                  // 逐槽检查 write/no-write
}
```

- **01 只按 `plan.materialize_value` 写槽**；它不读取/重算 03 的数据流，也不自己从 `mov reg,[槽]` 猜用途。`plan` 缺失/与 `slot_ea` 不对应/`materialize_value=false` 但 03 报告 data/address/unknown 使用 = 构建错误（§5.1）。
- **同一 import 多槽**：`IatSlotPlan` 按槽给出（与“某 import 的全部使用”语义一致：该 import 的任一槽若有不折叠/数据/取址/未知间接使用，则该槽 `materialize_value=true`）；01 逐槽执行，03/12 可汇总为 import 级报告。
- `materialize_entry` 归 02 的函数表；01 不建表项。直接 host 调用需要的是 10/02 的目标/ABI（`shim_symbol_id`/`abi_id`），**不是 IAT 槽里的值**。
- **T1 两形态**：`call [IAT]` 与唯一来源为 IAT、只作 call target 的 `mov reg,[IAT]; call reg` 都由 03 直接生成 host 调用；**不得**生成 IAT load→`lookup_fn32`→invoker 链。若同一寄存器还有数据用途/逃逸，调用点仍可折叠直调，槽的值只作数据（03 的 `Mixed`/`DataRead` 会物化）。
- **`wsprintfA` 例**：68 个可见点（61 direct + 7 IAT；均静态 T1；02/03 的当前读数）。若 03 的最终 `IatSlotPlan` 全部为 `CallOnlyFolded` 且无数据读，则 `materialize_value=false`——**样例/测试验证 IAT 槽不写**；68 点/arity 是诊断/验证数据，不是生成器常量。若实际出现数据读/取址，必须按 `Mixed`/对应类物化，不得为了“省写”牺牲语义。
- **`Trap`**：无 shim 实现的目标仍按同一 `IatSlotPlan`：03 能直接折叠为 host trap/abort 则不写槽；存在数据/未知间接使用则写 02 分配的 trap 值。调用点按 07 的 guest trap/terminate 处理，不在进入宿主 shim 前解释参数/ABI。
- **时序/自检**：写入发生在镜像映射之后、第一条 guest 指令前；若 04 对镜像页设保护，装载器必须能写（或先映射可写、写后设保护）。自检 `verify_iat_materialization(rec)` 按每个槽分别检查：`materialize_value=true` → 槽 == `guest_fn32`；`false` → 槽 == 原始 PE 文件值且 loader 未写（构建期把原始 thunk 值/PE 字节 pin 进 manifest 供校验）。违反 = exit 4（loader 内部不变量）。
- **原始值/诊断**：我们保留 PE 原始 thunk 值（hint/name RVA/ordinal 标志）作为 fold-only 的自检/读数用途；它**绝不**被当作函数地址。`01` 不按原 IAT（`.idata` 的 0x5C1024 等）查导入，不用 DataDirectory[12] 决定槽集合，不把 IAT 值写成宿主指针。
- **动态目标**（`LoadLibrary`/`GetProcAddress`/COM）不写静态 IAT 槽；它们返回 `guest_fn32`（§3.5/§4）。若 guest 自己写 IAT 槽，它是 guest 对可写内存的普通行为，loader 不拦截；随后调用可能因函数表 miss 而 abort（见 05/03）。
- **不做的**：不把 `materialize_value=false` 的槽当调用目标；不把 hint/name RVA 当代码地址；不用 IAT 槽/合成值做调用中转；不改变 D7 的“静态目标编译期已知”。
### 3.5 动态模块 API 的机制（`10` 的 shim 外壳调用 `01` 的机制）

`01` 提供名字/句柄解析与生命周期；`10` 负责 guest 参数读取（`stdcall`/`cdecl` 的实际 ABI 由 `02`）、字符串转换、LastError、返回给 guest 的 32 位值。以下为 `10` 调用 `01` 时的语义。

**`LoadLibraryA/W(lpLibFileName)`**
1. 10 读 guest 字符串并按 ASCII/UTF-16 解码（系统模块名 ASCII；非 ASCII 名字按 `10` 的编码规则，不做主机编码透传）。
2. 归一化（去路径、大小写不敏感、按 catalog 规则补扩展名）。
3. 若 manifest 有同名 guest module（main 除外）→ 走 `load_guest_module`（§3.3）；`file missing` → 失败 126；`pin mismatch`（有 lifted 代码）→ 进程终止 exit 2（§5）。
4. 若 shim catalog 有同名 module → 走 shim 模块加载（无 DllMain、无镜像）；已加载则引用计数++。
5. 若名字等于主模块（`AGE.EXE`/`AGE`）→ 返回主 handle（不增加卸载计数；主模块不可卸载）。
6. 否则失败（10 设 LastError，典型 126），打一次诊断点名调用点（EA 由 10/追踪提供）；不尝试宿主搜索路径、不尝试运行期 lift。
7. 依赖：guest DLL 的 import 依赖在本模块 entry 调用前 `ensure_loaded`（系统模块来自 catalog；guest 依赖来自 manifest）；任一失败 → 回滚并失败。
8. 同一模块重复 LoadLibrary：已 Loaded → `explicit_loads++`，不重入 entry；Detached → 重新 attach（重读/重映射/重新绑定/再 entry）。

**`GetProcAddress(hModule, lpProcName)`**
1. 10 判定 `lpProcName` 的 ordinal/name（`MAKEINTRESOURCE` 规则由 10 实现）。
2. `01` 查模块表：句柄未知/未加载/已 Detached → 失败（10 设 LastError；旧语义/文档值由 10 核）。
3. 模块是 guest 镜像：
   - 从 manifest 的 `ExportDesc` 查（name 精确、ordinal）；找不到 → 失败（典型 127）。
   - **`in_codegen_scope`**：返回 `guest_fn32 = base + export.rva`（导出 EA；见 §2.4）；`02` 的表中必须存在该 EA 的实现/ABI（包括 shim override）。
   - **scope 外（shim-only，如 AGERC 未进本轮生成）**：按 `10` 的 `ShimCatalog::resolve_dynamic_export(ModuleKey, name, profile)` 回答；`ExportAnswer` 必须是 `Implemented` 或 `PresentUnimplemented`(trap) 的可调用目标，且已由 `02` 注册；不得返回 0/纯 stub 或未注册值（A29/D13）。若该 profile/模块元数据没有该导出的答案 = 构建缺陷/`GetProcAddress` 失败并诊断（不能静默成功）。
4. 模块是 shim 系统模块：查 catalog 的导出（name/ordinal）→ 返回 02 分配、catalog 引用的 `guest_fn32`；缺失 → 失败（典型 127）。
5. 不返回 0 后假造地址；不为“未知导出”在运行期新建目标；不把导出名装饰（`@N`）当 ABI 真源（`@N` 仅名字，ABI 由 `02/10` 判定）。
6. 对已经返回过的导出保持同一值（稳定、跨两端一致）。对未实现但已知的 guest 导出，**构建期就已保证**它是函数根/函数表条目（或 10 的 shim/trap 答案），运行期不得出现“返回地址但调用必 miss”。

**`GetModuleHandleA/W(lpModuleName)`**
- `NULL` → 主模块 handle `0x400000`（主模块在启动时注册）。
- 名字归一化后只在 loaded/attaching 模块中找；不返回 manifest 中未装载的 AGERC；不返回仅“系统里有”但未加载的 shim 模块。找不到 → 0（10 映射 LastError）。
- 该查询必须在 `_WinMain` 内、AGERC 的 DllMain 反向回调期间可用（见 §2.7）。

**`FreeLibrary(hLibModule)`**
- `01` 按引用计数（§3.3）递减；主模块拒绝；shim 模块在引用为零时从 loaded 集合移除（句柄不再解析），无 DllMain；guest 模块在引用为零时调用 entry `DLL_PROCESS_DETACH`（返回忽略）、解除依赖、state=Detached。
- 静态导入的 shim 模块由 `static_refs` 计数（主镜像的 import DLL、已加载 guest DLL 的 import 依赖），不会被 `FreeLibrary` 卸掉（`_WinMain` 释放 KERNEL32 不会破坏 IAT）。这是对旧“恒 TRUE”的替换。
- 本版 `FreeLibrary` 只递减 `explicit_loads`（由 `LoadLibrary` 取得）；对仅由静态导入或 `GetModuleHandle` 得到的句柄调用 `FreeLibrary` 不递减模块引用并返回失败。这是对 Windows 引用计数的一处简化，正常路径不依赖；`10` 记录错误，实验时确认（§8.3）。
- 卸载后旧函数指针/旧句柄是 guest UB/错误使用；`10` 的句柄查询按未加载处理。函数表中的旧 `guest_fn32` 条目是否立即失效由 `02` 定；本设计要求**`GetProcAddress`/`GetModuleHandle`/`FreeLibrary` 对 Detached handle 的行为一致**，不要求对已取出的函数指针做陷阱（与 Windows 卸载后调用同类的 UB；§5）。

**`DllMain` / 模块 entry**
- `01` 只调模块 PE entry；`10`/`02` 提供 typed call。entry 的返回值为 FALSE(0) 时 attach 失败；detach 的返回值忽略。loader 调 entry 是普通 host 调用；完整集 guest 异常可沿 guest 调用链传播（loader 不 catch），Stage 0 terminate（A20；06 边界）。
- AGERC 的 entry 是 `0x10032C08` (`DllEntryPoint`)；`_DllMain@12` (`0x10034CA0`) 由 guest CRT/entry 自己调用。因此 `01` 必须保证 entry 的实现（lifted 或显式 shim）可用；若 entry 是 Trap，`LoadLibrary` 以失败 + 诊断结束（不调 entry、不假装成功）；主模块的 entry 是 Trap 才是启动 abort。
- entry 在 DllMain 中可能调用 `GetModuleHandleA(NULL)`/`GetProcAddress` 查询主导出：模块表在 entry 调用前已激活本模块，主模块已注册；允许重入。

**运行期注册接口（仅动态目标；A11/M7 统一用 02 的 API）**

`02` 拥有函数表与合成 `guest_fn32` 的命名空间/分配；`01`/`10` 不自行发号。与本模块相接的 02 接口是：

```cpp
// 02（owner）：
FnHandle register_module_functions(span<const ModuleFnDesc> descs); // 唯一根路径（P6）；01 给 in-scope 根
FnHandle register_module_function(ModuleId, u32 rva, AbiId, HostFnPtr,
                                  InvokerFn, const char* name, FnFlags); // 仅非根
guest_fn32 alloc_synthetic_fn_value(const SyntheticFnKey&);
FnHandle register_host_function(guest_fn32 value, AbiId, HostFnPtr,
                                InvokerFn, const char* module_name, FnFlags); // 10 的 shim/COM/回调
FnHandle register_alias(guest_fn32 alias_value, FnHandle target);          // thunk/别名
void     mark_module_unloaded(ModuleId);                                   // 卸载失效
LookupResult lookup_fn32(guest_fn32);                                      // 精确/诊断分类
```

- 已知 **in-scope guest 镜像导出**：`01` 由 `FunctionRoot` 构造 `ModuleFnDesc`（不填 ABI/`guest_fn32`），一次调用 `register_module_functions(span<const ModuleFnDesc>)`；`02` 从机器事实派生 ABI/`guest_fn32`/表项。`LoadLibrary` 只是把已注册导出激活进模块表；这是“模块/导出运行期激活”，不是 target 创建。**根 EA 只能经 `ModuleFnDesc` 进入**；根 EA 若只经 `register_module_function` 注册 → `root_not_declared` 构建错误。
- 已知 **shim 导出**：构建期 `10` 的 catalog 引用 `02` 分配的合成值；`GetProcAddress` 只查询。`10` 的 `ShimCatalog::resolve_import`/`resolve_dynamic_export` 返回同一个值。
- 真正需要 `register_host_function`（或 `register_alias`）的是 host 侧动态构造的对象/回调（如 shim 创建的 COM 对象表、shim 回调）——由 `10`/`02` 在对象创建时注册；本设计不要求它在 Stage 0 被静态 IAT 或已知导出使用。`01` 不调用 `alloc_synthetic_fn_value`，也不定义任何旧的运行时 target 注册 API。
- 目标值分配必须**确定性**（02 按符号/对象偏移等定义，不按第一次调用顺序）；`01` 只对 `IatSlotPlan.materialize_value=true` 的槽引用 `10` catalog/`02` 表中的同一值；直接调用仍用 target/ABI，不读 IAT 槽。这样两端和不同运行的启动读数可比。

### 3.6 启动包装与 CRT 启动链

**启动包装不是 CRT**。它只做环境装配，然后进入 guest 栈调用 PE entry：

```text
run_process(launch_cfg):
  1. 04: 选 4G arena 宿主基址；按模块 reserveRegion(fixedBase=ImageBase) 保留固定镜像范围；
         保留 shim 模块 handle 值域/02 合成函数值域（值域，不提交页）；
         之后才允许堆/栈/TEB/PEB 等分配。
  2. 01: 校验主 manifest 与主镜像文件（sha/entry）；注册主模块 handle=0x400000；
         注册 shim catalog 中与主镜像静态导入相关的模块为 loaded，并对每个 import DLL 加 static_refs
         （含 KERNEL32）；不装载 AGERC（它等 guest LoadLibrary）。
  3. 01: 映射主镜像（头/节/BSS）；按 `IatSlotPlan.materialize_value` 物化主 IAT（§3.4）；把主模块 in-scope 根（Entry/Export/InitTable/
         AtexitTarget/OtherAddressTaken）由 FunctionRoot 转为 ModuleFnDesc，一次调用 02 的
         register_module_functions(span<const ModuleFnDesc>)；02 派生 ABI/guest_fn32；激活主导出
         （只有 _GetClassObject@4）。
  4. 01 提供 GuestEnvProfile 启动字段（fls_exports 默认 Present、段选择子常量）；10/11 装配 launch 环境：
         GetCommandLine 的 guest 字符串、environment、STARTUPINFO、文件/堆/时钟/进程与线程 id 等 shim；
         读取 09 的 CpuFeature（不复制，§2.8）。
  5. 01 建 PEB（04 分配、写字段，得到 PEB handle）；05 的 acquireMainThread 建主 GuestThreadCtx/
         guest TEB 数据对象/arena 栈/TLS/FLS 表/初始 LastError；PEB handle 由 01 提供，05 以 `GuestThreadCtx.peb_handle=01.peb` 存入 TEB；05 不创建 PEB；
         此时不预创建 guest PTD（PTD 由 guest __mtinit 创建；若 11 替换则按 11 契约）；不提供 guest FS/GS 基址。
  6. 05: 通过 run_on_guest_stack 切到 arena 栈，进入 02/03 的 typed entry 调用；
         entry = manifest.entry（AGE 0x4EDBDE）。
  7. guest 自己执行：__security_init_cookie → ___tmainCRTStartup → __mtinit →
         __initterm_e/C++ 初始化器 → ... → _WinMain@16 → 主循环 → 退出/返回。
  8. 正常路径最终到 guest _exit/doexit/atexit → ExitProcess shim（10）。
     若 entry 返回（CRT 被替换/异常路径的包装返回），把返回值作为进程退出码交给宿主；
     不在此再跑 guest atexit（已经由 guest CRT 处理或按 11 契约处理）。
```

- **loader 不直接调 `_WinMain`**；`_WinMain` 的参数由 guest CRT 在 `0x4EDB86` 前准备好。`01` 只保证 `GetCommandLineA`、`GetEnvironmentStringsA`、`GetStartupInfoW`、`GetModuleHandleW("KERNEL32.DLL")`、`GetProcAddress(Fls*)`、`TlsAlloc`/`FlsAlloc`、`GetSystemTimeAsFileTime`/`GetCurrentProcessId`/`GetCurrentThreadId`/`GetTickCount`/`QueryPerformanceCounter` 等 shim 在进入 entry 时已可用（它们属于 `10`/`11`/`05`）。
- **`__mtinit` 的 FLS 选路**：`GetModuleHandleW("KERNEL32.DLL")` 必须非 0（KERNEL32 是主镜像的静态导入，启动时已在 loaded 集合）。**默认 `GuestEnvProfile.fls_exports=Present`**：`10` catalog 回答 4 个 Fls*，`05`/`11` 实现 `FlsAlloc` 回调与线程退出调用（L8/A10）；仅显式 `AbsentXp` 变体才走 TLS 回退并登记差异。loader 不替 CRT 选路。
- **PEB / TEB / FS/GS**：**PEB 由 01 创建/初始化**，`05` 的 `GuestThreadCtx`/TEB 只保存其 handle；`05` 提供 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈，**不提供 guest FS/GS 基址**（A3）。loader 只依赖 05 的 ctx/TEB 数据对象与栈；TEB 偏移语义归 05。`fs:0` 由 03/06 识别/改写（Stage0 丢弃、完整集走 06/07 描述符链），不是 01 的“FS 视图”；若生成期发现其它 guest 段访问，03 abort。
- **`fs:0` / 段访问 / SEH 链**：`fs:0` 是已识别/改写的 EH 结构（`03/06`；Stage0 丢弃、完整集走 06/07 描述符链），loader 不建立 guest SEH 链、不提供 FS 基址。`___tmainCRTStartup` 的 `__SEH_prolog4` 是正常帧的一部分，`03/06` 必须让 entry 调用继续；不是 loader 的职责。其它 guest `fs`/`gs` 访问若不能被 03/06 改写 = 生成期 abort。
- **CLR 自检**：`___tmainCRTStartup` 读自己 PE 头判断 `DataDirectory[14].RVA != 0`；映射必须包含头且原值保留。AGE 的目录值为 0；若将来被改动，guest 会走 managed 分支，这是 guest 行为，loader 不替它剔除。
- **`_WinMain` 的 `-1` 早退与 `0` 正常**：参数/返回值由 guest 决定；loader 只观察最终 `ExitProcess` 码或 entry 返回值。`CreateSemaphoreA` 失败路径返回 -1（`0x4BA917`）属 guest 业务。
- **`ExitProcess`**：`10` 的 shim 在 guest `doexit` 跑完 atexit/前终止后调用；它不应返回；收尾日志/退出码交 `07`/`12` 统一。不通过 guest 异常机制退出；Stage 0 也安全。`_WinMain` 清理段在 `ExitProcess` 前已执行（`FreeLibrary` AGERC、KERNEL32/COMCTL32、析构等）。
- **`_set_se_translator`/`_set_new_handler`**：不在此装配；它们在 `sub_412290` 运行时执行（进入主循环前），需要主线程 PTD 环境；loader 保证启动后环境连续，状态归 06/11。
- **启动包装自己的失败**（文件缺、sha 不符、范围/值域冲突、entry 缺根）：在 guest 代码执行前按 A28 终止（配置/pin/启动失败 = exit 2；loader 内部不变量违反 = exit 4；对于 guest DLL 的 LoadLibrary 按 API 失败，见 §5），不走 guest 异常；不留下半装配进程。

### 3.7 静态初始化 / atexit 的运行期策略

- **运行期执行者是 guest**：`__cinit` 调 `__initterm_e`，再跑 C++ 表，再登记 `_atexit(0x50449E)` 等；`doexit` 跑 atexit 链、前终止 3 个、空表，再 `ExitProcess`。`01` 的 `StartupTableManifest` 只用于：
  1. **in-scope** 把表内目标作为 `FunctionRoot` 交给 `02`（`ModuleFnDesc`），由 02 派生 ABI/校验可调用性；
  2. 构建期检查（表存在、零哨兵、函数指针在映射代码内）；
  3. 给 `11` 作为“若替换 CRT 初始化函数，必须保持哪些顺序/失败语义/注册”的对照；
  4. 在启动读数里报告“哪些表被识别”，不声称 loader 执行了它们。
- **不得由 loader 在宿主里调用 7+16 个初始化器**。若 `11` 选择替换某几个初始化器或整个 `__cinit`/`doexit`，它必须在自己的设计/实现中保持：
  - C 表 `__initterm_e` 的早停与返回值 255 行为；
  - C++ 表按表顺序、无参数；
  - `_atexit` 的登记时机（`__cinit` 的 `_atexit(0x50449E)` 在 C++ 表前；初始化体内的登记在各自执行时）；
  - 9 个初始化器内的析构登记，以及 `_InitBadAllocException` 的无条件位置；
  - 前终止 3 个/空表/`ExitProcess` 的退出顺序。
  `01` 不替 11 写这些实现，只给 manifest。
- **条件/空表**：两个空 `_initterm` 循环不是初始化根；`0x543B80..` 未定表不当根。条件 `sub_429390` 的 `_atexit(0x51C2E0)` 是运行期条件路径，静态清单记录调用点，不把其目标强制进启动表。
- **`_InitBadAllocException`**：manifest 的结构站点 `init_bad_alloc_site`（0x51C2A9/0x51C423）总在；`StartupExceptionPtrRoute` 是 08/11 的唯一来源（默认 Keep；01 不定义第二份枚举），01 在构建时读取它并派生 `has_init_bad_alloc_exception = (route==Keep)`（A13/M9）。route=Keep：它作为普通 guest 代码跑；route=Stub：`11` 负责跳过/替换并登记 guest 堆/错误路径差异。loader 不裁决 route，不因“异常”名义删它，也不代它构造对象。
- **`_set_se_translator`/`_set_new_handler`**：不是启动初始化；`06/11` 在 `sub_412290` 上的执行由 guest 完成；`01` 的记录用于验证“启动后主线程环境已存在”。
- **Stage 0 差异**：任何 guest throw（含 `Command_Exit_Exception`）在当前 Stage 0 策略下可能 terminate；这不改变初始化表由 guest 执行的事实。若终止发生在启动初始化期间，loader 无法补救；验证路径需覆盖（§6）。若 06 的 `NormalExitSpecial` override 选择 S0-6B，也不在 loader 里实现（01 只接退出接缝）。

### 3.8 CPU 特征（消费 09，不复制答案）

- **唯一数据来源是 `09` 的 `CpuFeature`**（含 `IsProcessorFeaturePresent(10)=1`；D9/D2）。`10` 的 shim 转发该值；`01` 不提供/不复制答案表（A14/M11/M15）。`01` 的职责：
  - 保证 C init #4/#5 调用前，`09` 的定义可被 `10` 读取/转发；
  - 启动读数记录 `IsProcessorFeaturePresent(0x0A)` 的**实际返回值**与调用点（值来自 09），不作为位级“与真机等价”的证据；
  - 两端相同，不随宿主 CPU/OS 变化；若 `09` 选择 M2/保留 guest 数学，位值的取舍由 09 负责，`01` 不自作主张。
- 该 API 的 ABI/返回类型为 `BOOL WINAPI(DWORD)`；`10` 给签名，`02` 给 guest 调用 lowering；不解析为“宿主 cpuid”。
- 其它处理器特性位（若 guest 查询）由 `10` 按 `09` 的 `CpuFeature` 转发；未定义的位按 09 约定（不按宿主查询结果）。

### 3.9 两端（win x64 / macOS arm64）实现

**共同部分（两端同代码、同 guest 可见值）**：
- PE 解析/映射、manifest、IAT 目标/按需物化（`IatSlotPlan`）、模块表、导出解析、名字归一化、错误类别、启动包装、pin、结构校验。这些是平台无关的宿主 C++ 代码；它们不调用宿主 `LoadLibrary`/`GetModuleHandle`/`GetProcAddress` 来回答 guest，不把 guest 的 32 位 handle 交给宿主 API。
- guest 可见模块基址/句柄/`guest_fn32`、动态导出值、启动读数中的 guest 值两端相同；构建期 catalog 定值。

**平台差异只出现在接口背后（由 04/05/10 的内部实现）**：
- 选 4G arena 的宿主地址、保留内存/提交页（04）；win64 上大对齐保留、macOS arm64 上可用的保留方式[待核]；不假设 `0x100000000`。
- 栈/`GuestThreadCtx`/guest TEB 数据对象/线程（05）；**不提供 guest FS/GS 基址**（A3）：`fs:0` 由 03/06 识别/改写，残留 guest 段访问由 03 abort；win64 也不能把宿主 TEB/SEH 当 guest 的。PEB 归 01。
- 文件访问、字符串编码（CP932/UTF-16）、路径（`\`）与 VFS（10/04）；guest 的命令行/环境文本两端一致；`GetFileVersionInfo*` 从同一 guest 文件读，不调用宿主的版本 DLL。
- 错误输出/退出码/进程终止（07/12）；`ExitProcess` 的宿主实现不同，但 guest 可见退出码一致。
- `IsProcessorFeaturePresent` 的宿主底层可不同，返回值必须相同（09）。
- 资源/版本数据来自 guest PE/文件；win64 上不能因为宿主能调 32 位资源 API 就复用，macOS 无 Win32 资源 API；两端都走我们的 PE/资源解析（10）。

**两端必须验证但不共享运行结果**：宿主基址保留、DllMain 反向回调、资源/版本、FLS 路径、退出码、DllMain 线程通知；`win64` 的 32 位文件读/映射与 `macOS arm64` 的对应实现分别测（§6）。

### 3.10 `GuestEnvProfile`、PEB 与 guest 段模型（01 的启动常量面）

- **`GuestEnvProfile` 是进程级 guest 环境数据（两端同一份，不查宿主）**。10 §3.12 给出 OS/代码页/内存/显示/导出面等字段；**01 拥有并固化启动相关字段**：
  - `fls_exports`：默认 `Present`（4 个 `Fls*` 导出且真实实现），显式 `AbsentXp` 才走 TLS 回退；`05`/`11`/`12` 按 profile 登记并验证差异（A10/H11/M6/M15）。L8 的“若导出”措辞全部改为引用本字段。
  - `segment_selectors`：**guest 段选择子模型常量**（CS=0x1B、DS=ES=SS=0x23、FS=0x3B、GS=0x0；模型值，不从宿主读取/不参与控制流），07 的 `CONTEXT` 消费；07 不再写“待 01 确认”（A3）。若目标后续证明有其它值，只改这一张表。
  - CPU 不在此复制：`IsProcessorFeaturePresent` 的位值直接引用 `09` 的 `CpuFeature`（A14）。
  - 12 把 profile（含 `fls_exports`）作为构建/pin/验证字段；01 的启动读数记录实际 profile 字段。
- **PEB 归 01 创建/初始化**（A3）：01 用 04 的 `reserveRegion` 在 arena 分配/提交 PEB 页，写入最小 guest 字段：`ImageBaseAddress=0x400000`、`ProcessHeap`（04/10 的进程堆 handle）、`ProcessParameters`（10/11 的启动参数块 handle）、`BeingDebugged=0`、OS 版本/处理器数与 profile 一致、`NtGlobalFlag=0`，其余 0；不建 guest FS/GS 基址，不把 host PEB 映射给 guest。字段消费清单与 10/11 确认（见 §4.4）。
- **05 的 `GuestThreadCtx`/TEB 数据对象只保存 PEB handle**（`TEB+0x30`）；05 不创建 PEB、不提供 guest FS/GS 基址。01 的启动前置只是“05 的 `GuestThreadCtx`/guest TEB 数据对象 + arena 栈”（`acquireMainThread`/`run_on_guest_stack` 是 05 的接口；PEB handle 按 `GuestThreadCtx.peb_handle=01.peb` 交接）。`fs:0` 由 03/06 识别/改写（Stage0 丢弃、完整集走 06/07 描述符链）；其它 guest 段访问在生成期 abort。


---

## 4. 数据模型与跨模块接口

### 4.1 谁提供 / 谁消费（总表）

| 模块 | 向 01 提供 | 从 01 消费 |
|---|---|---|
| `04` 地址空间/arena | `arena_base`（运行期）；`reserveRegion(fixedBase=ImageBase)`/`commit`/`protect`；`Arena::base()/host()`/`guestOf`；guest 读/写；**值域保留/校验**（模块 handle 值、02 合成函数值；不提交页）；堆/栈/TEB/PEB/其它区域必须避开固定镜像/值域 | 模块固定镜像范围（manifest 基址/SizeOfImage）；01 负责的 shim handle 值域、02 负责的合成函数值域请求；PEB 区域请求；镜像映射写入顺序（N6） |
| `02` 函数发现/ABI/函数表 | **唯一根路径** `register_module_functions(span<const ModuleFnDesc>)`；由 `ModuleFnDesc` 派生 `FunctionEntry`/ABI；`register_module_function` 仅非根；`register_host_function`/`register_alias`/`mark_module_unloaded`/`lookup_fn32`；**合成 `guest_fn32` 的值域/分配算法归 02**（`alloc_synthetic_fn_value`）；`IatSlotPlan` 形状；entry/DllEntry 的 typed 调用；间接调用查表 | 01 构造的 in-scope `FunctionRoot`→`ModuleFnDesc`；IAT 直接 host 调用所需 target/ABI；按 `IatSlotPlan.materialize_value` 的 `guest_fn32`（仅数据用途时写）；02 只为 `materialize_entry` 建表项；不替 02 发号（A11/M7/P6） |
| `03` 指令/codegen | 解析出的函数/调用点/可达性；**每槽 `IatSlotPlan`（`IatUseClass`/`folded_call_sites`/`materialize_value`/`materialize_entry`；T1 直接折叠/数据读/取址/未知间接的用途分析）**；T1 两形态直接 host 调用的生成需求 | manifest、IAT binding table（直接调用目标/ABI）、函数表；不重定义 ABI；`fs:0`/其它段访问的识别/改写；`ModuleScope`；03 不改写 IAT |
| `05` 栈/线程/TLS | `GuestThreadCtx`/guest TEB 数据对象 + arena 栈；`acquireMainThread`、`run_on_guest_stack`；PEB handle（`GuestThreadCtx.peb_handle=01.peb`）；TLS/FLS 每线程值；线程创建/退出钩子；**不提供 guest FS/GS 基址** | 线程通知钩子（DllMain THREAD_ATTACH/DETACH）；主入口必须在该上下文中调用；PEB handle（01 建） |
| `06` EH/SEH | 启动/退出帧 lowering；`Command_Exit_Exception` 的唯一 `NormalExitSpecial` call-site override（owner 06）；loader entry/DllMain 异常边界规则（A20）；`_InitBadAllocException` 的语义决定 | 启动表 manifest；entry 必须可调用；Stage0/full 的 loader 边界（§5.5） |
| `07` fault/桥 | 宿主 fault 终止/退出码/诊断格式（含 0/2/3/4 的归属）；`ExitProcess` 的宿主终止接缝；`CONTEXT` 段选择子从 01 取常量 | 装载级 abort（非 guest fault）的分类；01 的 2/4 映射；进程退出码 |
| `08` RTTI/exception_ptr | 唯一 `StartupExceptionPtrRoute { Keep, Stub }`（默认 Keep）；`_InitBadAllocException` 对象模型的保留/替换意见；RTTI 数据校验结果 | `StartupTableManifest`、`init_bad_alloc_site`、`has_init_bad_alloc_exception`（route 派生）、模块固定基址/`ModuleScope`（只读）；不执行 RTTI/异常逻辑 |
| `09` FP/fenv/CPU | **`CpuFeature` 的唯一来源**（含 `IsProcessorFeaturePresent(10)=1`）；启动 FP 环境选择 | 启动期 CPU 特征调用点/时序（消费、记录、不复制） |
| `10` shim | `ShimCatalog`（已知模块/导出/ABI/实现/absent/trap；按 `GuestEnvProfile` 回答）；`resolve_import`/`resolve_dynamic_export`；`IsProcessorFeaturePresent` 转发 09；命令行/环境/STARTUPINFO、文件/VFS、资源/版本、LastError、`ExitProcess` 等 API 实现 | `GuestEnvProfile` 启动字段（`fls_exports`、段选择子等）；`Loader` API 结果；模块表查询；in-scope/out-of-scope 导出回答所需的 manifest 元数据；线程通知 |
| `11` CRT/STL | CRT 函数的翻译/替换；若替换 `___tmainCRTStartup`/`__cinit`/`__mtinit`/`doexit` 的等价实现；PTD/FLS callback 的 guest 语义；`StartupExceptionPtrRoute` 的共同 owner | 启动表/atexit manifest；IAT 按需物化完成/入口可调用的保证；`ModuleScope` 与 `_InitBadAllocException` 结构标记 |
| `12` 构建/验证 | 生成 manifest/binding/catalog 的管线；**`ModuleScope` 参数化**；pin；`GuestEnvProfile`/FLS profile 的 pin/验证；**`IatSlotPlan`/`materialize_value` 的校验（03 用途 vs 01 写槽；直接 host 调用无 lookup 链；fold-only 槽不写）**；错误策略/退出码/诊断 | schema 需求；根/ABI/trap 报告；启动读数接口；`ModuleScope`/profile 字段；`IatSlotPlan`/物化摘要 |

### 4.2 关键接口（建议签名；实现语言/命名由 12 定）

**01 → 04（布局预留，必须在堆/栈等分配前）**

```cpp
// 固定镜像范围：每个模块一次 reserveRegion（N6）
struct FixedImageRange { uint32_t lo, size; /* kind=Image */ };
struct ReserveRequest { RegionKind kind; uint32_t size, align, fixedBase; bool mustBeFixed; };
Result Arena::reserveRegion(const ReserveRequest&, uint32_t* base_out);
Result Arena::commit(uint32_t ea, uint64_t len, Prot, bool zero_new=true);
Result Arena::protect(uint32_t ea, uint64_t len, Prot, Prot* old=nullptr);
std::uintptr_t Arena::base();  std::uint8_t* Arena::host(uint32_t ea); // 宿主地址只在宿主侧
// 值域（不是页区/不提交页；A8/A11；API 名待 04 对齐）
struct ValueRange { uint32_t lo, hi; enum Kind { ModuleHandleValues, SyntheticFnValues } kind; };
Result Arena::reserveValueRange(const ValueRange&, ValueRange* out);
Result Arena::validateValueRange(const ValueRange&); // 不与模块/堆/栈/TEB/系统句柄重叠
```

- 01 对每个固定镜像调用 `reserveRegion(fixedBase=ImageBase, mustBeFixed)`，**不是**批接口；模块范围是永久标签，堆分配器/动态 VirtualAlloc 必须避开。`ReserveRequest`/`RegionKind` 用 04 的现行定义（`kind=Image`/`PEB` 等由 04 表提供）。
- 01 请求/校验两类**值域**（模块 handle 值、合成函数值），不 `reserveRegion`、不提交页；`ShimHandleWindow` 已删除（A8）。合成函数值域由 `02` 发号（A11），`01` 只校验/引用。
- 04 没有 `map_guest_image` 时，01 用 `Arena::base()/host()` + `commit` + `guest_write` 写镜像（N6）；04 的页状态/区域标签仍由 04 负责。

**01 → 02（根与调用）**

```cpp
// 02 的现行接口（M7/N7/P6；唯一根路径；旧根/运行时注册 API 已删除）
FnHandle register_module_functions(span<const ModuleFnDesc> descs); // 唯一根路径（P6）
FnHandle register_module_function(ModuleId, u32 rva, AbiId, HostFnPtr,
                                  InvokerFn, const char* name, FnFlags); // 仅非根（helper/thunk/额外入口）
guest_fn32 alloc_synthetic_fn_value(const SyntheticFnKey&); // 02 owner；01 不调用
FnHandle register_host_function(guest_fn32 value, AbiId, HostFnPtr,
                                InvokerFn, const char* module_name, FnFlags); // 10
FnHandle register_alias(guest_fn32 alias_value, FnHandle target);
LookupResult lookup_fn32(guest_fn32);      // 精确查找/诊断分类
// 02/03 生成的 typed entry/DllEntry wrapper（按入口 GuestAbi；01 的 EntryInvoker 门面内部使用）
```

- `01` 把 §2.4/§2.5/§2.6 的 **in-scope** 根由 `FunctionRoot` 转成 `ModuleFnDesc`（`ea`/`module_id`/`root_kind`/可选 `export_name`/`ordinal`/`owner`/`rva`；**不含** ABI/`guest_fn32`），一次调用 `register_module_functions(span<const ModuleFnDesc>)`；`02` 派生 `FunctionEntry`/ABI/`guest_fn32`。缺字段/重复根/`ea != 固定 base + rva`/根 EA 仅经 `register_module_function` → `root_invalid`/`root_duplicate`/`root_not_declared` 构建错误。scope 外模块不向 02 注册 03 body；其导出由 10 的 catalog/answer 指向 02 表中的 host/trap 目标。
- `EntryInvoker` 是 **01 自己** 对 05 `run_on_guest_stack` 的调用门面，不是 02 的接口名（05 的引用保留该名）；内部必须调用 02/03 生成的 typed entry/DllEntry（entry 无参、DllEntry/DllMain 已知 Win32 原型），loader 不写 `reinterpret_cast`/不猜 host 调用约定。02/03 的 typed entry/DllEntry wrapper 名称仍待确认（不是根注册 API）。

**03/12 → 01（IAT 用途/物化决定；与 02 `IatSlotPlan` 对齐）**

- **唯一数据模型**：`IatSlotPlan`（02 §4.1）——`slot_ea`/`module`/`import_key`/`IatUseClass use`/`materialize_value`/`materialize_entry`/`folded_call_sites`。`03` 的 T1 折叠与数据流分析填 `use`/`folded_call_sites`；`12` 校验并写入 manifest/binding；`01` 只按 `materialize_value` 写槽。
- **策略**：`materialize_value = (use != CallOnlyFolded)`（即 `DataRead`/`AddressTaken`/`UnknownIndirect`/`Mixed` 均需写）；`materialize_entry` 供 02 建表项。`01` 不重算；若 03/12 的结果与用途矛盾（如 data read 但 `materialize_value=false`），构建失败。
- **02**：仅 `materialize_entry` 时建 `FunctionEntry`/FnTableEntry；全部折叠且无数据读时不分配/不建表；直接 host 调用仍按 10/02 的目标/ABI，不查 IAT 槽。
- **03**：`call [IAT]` 及唯一 `mov reg,[IAT]; call reg`（只作 call target）直接生成 host 调用；不生成 IAT load→`lookup_fn32`→invoker；不改写 IAT；数据读/取址/未知间接交由 `IatUseClass` 表示。
- **12**：校验 `IatSlotPlan` 与调用点/数据用途一致、`folded_call_sites` 为 T1 直接调用形状、`materialize_value=false` 时无 data/address/unknown 使用、01 的写槽集合与 plan 一致；`wsprintfA` 68 点（61 direct + 7 IAT）全部折叠且无数据读时作为“IAT 不写”的样例/测试（68 点是验证读数，不是生成器常量）。

**01 → 10（模块查询机制；10 的 shim 外壳调用）**

```cpp
enum class LoadError { NotFound, BadImage, DllInitFailed, InvalidHandle, PinMismatch, ... };
Result<ModuleHandle> Loader::load_library(std::string_view guest_name);
Result<uint32_t>     Loader::get_proc_address(ModuleHandle, ExportKey key);
Result<ModuleHandle> Loader::get_module_handle(std::optional<std::string_view> name);
bool                 Loader::free_library(ModuleHandle);
const ModuleRecord*  Loader::find_loaded(ModuleHandle);
```

- `Loader` 返回结构化错误；`10` 将其映射为 API 返回 0/FALSE + LastError（并决定是否记录）。`PinMismatch` 是 **01 的启动/pin 失败（exit 2，A28）**：01 在装载入口 fatal，避免 `10` 把它降成普通 `LoadLibrary` 失败；主模块缺失/不符同样 exit 2。
- `10` 不得自己再维护第二份“模块是否存在”表；`GetModuleHandle` 的“loaded vs known”由 `01` 回答。

**模块记录给 `10` 的资源/版本视图**

- `ModuleRecord.name`、`handle`、`base`、`manifest->resource_rva/resource_size`、`manifest->guest_path`。
- 资源 API 用 handle 查模块表后读映射镜像；`GetFileVersionInfo*` 用 `guest_path` 查 VFS（与装载时同一文件，pin 保证一致）；`LoadIconA` 用 AGERC handle 解析其 `.rsrc`（`_GetInstance@0` 返回值 = handle）。
- `GetFileVersionInfo` 不因为宿主是 Windows 就调用宿主版本组件（D2）。

**退出接缝**

- `10` 的 `ExitProcess(UINT code)`：记录一次性退出读数，请求 `07/12` 约定的宿主终止；不返回。
- 若 `11` 替换 `_exit`/`doexit`，它仍是 guest 正常返回路径；最终同样到 `ExitProcess` 或 11 的等价终止。`01` 的启动包装只接受“entry 返回码”（若路径能返回），不重跑 atexit。
- `Command_Exit_Exception`：`06` 负责；本模块不定义其异常传播。在 `sub_412290` 内 catch 后返回到 `_WinMain` 清理段，再走 `_exit`/`doexit`/`ExitProcess`，`01` 的模块/退出接缝与此兼容（`FreeLibrary(AGERC)` 在 `_WinMain` 清理段可见）。

### 4.3 AGERC / 跨模块函数指针的专门合同

1. **模块装载**：AGERC 是 manifest 中的 `GuestDll`，基址 `0x10000000`；`LoadLibraryA("AGERC.DLL")` 才 attach；attach 步骤 ∈ §3.3（读文件/映射/绑定 IAT/按 `ModuleScope` 激活导出/调 entry）。它在启动物理前不进入 module table 的 loaded 集合；`GetModuleHandle("AGERC.DLL")` 之前为 0。
2. **导出**：21 个全部来自 PE export directory（不手写 3 条白名单）；`GetProcAddress` 支持 name/ordinal。**in-scope**：返回 guest 导出 EA（`base + RVA`）；3 个 5 字节 jmp thunk 的 EA 必须可调用（§2.4），目标 EA（`0x10034D50`/`0x10034D90`/`0x10034DF0`）也必须在函数表中可达。**shim-only（scope 外）**：由 10 的 `resolve_dynamic_export` 按 profile 回答（`Implemented`/trap；已由 02 注册），无 03 body；不得默认 0/stub（A29/D13）。
3. **实现来源由 `ModuleScope` 参数化**：in-scope 时由 `03` 翻译并作为 02 根/body；shim-only 时由 `10`/`11` 提供实现（可在导出 EA 上注册 host override，或由 10 返回 02 分配的合成值；含 entry），不生成 03 body。`01` 只要求每个**被 scope 选中或由 10 目录回答**的导出/entry 有实现或 Trap，且 `GetProcAddress` 返回值可调用。**不默认为纯 stub**；D13 延后不等于默认 stub；也不把旧 `4 个实现 + 17 个 trap` 的清单当新方案（旧实现是产品 de-scope）。
4. **反向回调**：AGERC `_DllMain@12` 在 `DLL_PROCESS_ATTACH` 中 `GetModuleHandleA(NULL)` 得主 handle（`0x400000`）→ `GetProcAddress("_GetClassObject@4")` → 存全局；之后 `_OperateMenu`/`_ShowDialog` 用 `"AGE:reg"`/`"AGE:IAGEService"` 调它。`01` 必须在 DllMain 前注册主模块的导出查询；主导出 `0x4B52F0` 作为函数根；其 stdcall 1 参 ABI 由 02 给；调用的对象指针是 guest 内存，`_GetClassObject@4` 的语义归 AGE，不归 loader。
5. **资源/版本**：`_GetInstance@0` 返回 AGERC 的 handle（= base）被 `LoadIconA` 当 hInstance；`_showDialog`/`_OperateMenu` 可能用 AGERC 资源；`GetFileVersionInfoA("AGERC.DLL")` 读磁盘文件（非模块内存，`startup-loading.md` §1.4.2）。`01` 映射完整 `.rsrc`，模块记录带资源目录；`10` 的 API 按 handle/文件路径解析；两端实现同一套 PE 资源/版本解析，不调用宿主 Win32 的 32 位资源 API。
6. **版本关联**：loaded AGERC 镜像 = disk 文件（同一 pin）；`GetFileVersionInfo*` 读同一文件，避免“镜像/版本来源两张皮”。`set:RCVersion` 由 guest 的 `SYS4INI` 读取，版本比较交由 guest；`01` 不代比较。
7. **FreeLibrary**：RCDLL 析构/共享 chunk `0x48E720` → `0x452F8B` 释放 AGERC；`01` 递减引用计数、调 entry DETACH、把模块标 Detached；之后 stale 指针/句柄是 guest UB；再次 LoadLibrary 重新 attach。
8. **线程通知**：AGERC 装载后新建的 guest 线程（如 DirectSound）是否收到 `DLL_THREAD_ATTACH` 取决于 05 的钩子与 AGERC CRT/entry 是否消费；按 §3.3 提供通知，若 AGERC shim 化则 entry 可在相应 reason 返回 TRUE。此行为 `[待核]`（运行期对 AGERC 的 thread reason 观察）。

### 4.4 待其他模块确认（清单）

- **04**：`arena_base` 运行期选取 API；4G 对齐/保留能力（win64/macos）；**值域保留/校验 API 的正式名称/语义**（A8/A11；不提交页、不是 `reserveRegion`）；`reserveRegion(fixedBase=ImageBase)` 先于堆/栈；`commit`/`BSS`/页权限；模块 handle 值域与 02 合成函数值域互不交/不碰系统句柄；栈/TEB/PEB 区域；host 地址不得泄漏。
- **02**：`DllEntry`/`DllMain` 的 typed entry wrapper 名称/形状、entry 无参调用；合成 `guest_fn32` 的 `alloc_synthetic_fn_value(const SyntheticFnKey&)` 键形状/值域；导出 EA 上 shim override、`register_alias`、`mark_module_unloaded`；Trap 的表示/调用路径；`@N` 名字仅作线索（D5）；间接调用/函数表 miss 的 abort 行为。
- **03**：每槽 `IatSlotPlan`（`IatUseClass`/`folded_call_sites`/`materialize_value`/`materialize_entry`）必须由 03 的 T1 折叠/数据流分析产出；`call [IAT]` 与唯一 `mov reg,[IAT]; call reg` 直接 host 调用，不改写 IAT，不生成 lookup/invoker 链；Trap 调用；函数根发现（entry 尾跳、导出 5 字节 jmp 目标）；与 02 的 ABI 分工。
- **05**：`notify_thread_attach`/`notify_thread_detach` 与 FLS 回调/`DllMain` 的先后顺序（05 U13）；`run_on_guest_stack` 的调用方顺序（01 `EntryInvoker`/02 回调/10 回调）。其余已定：`GuestThreadCtx`/guest TEB 数据对象/arena 栈、`eh_state`/`fault_state` 两个独立槽、PTD 归 11/guest CRT、不提供 guest FS/GS（A3/A9/review-b-post）；PEB handle 按 `GuestThreadCtx.peb_handle=01.peb` 交接。
- **06**：`___tmainCRTStartup`/`doexit`/`_WinMain` 的启动帧 lowering；`Command_Exit_Exception` 的唯一 `NormalExitSpecial` call-site override（A12）；loader 调 entry/DllMain 的异常边界规则（A20：完整集不 catch、Stage0 terminate）；`_InitBadAllocException` route 的 Stage0 disposition（A13）；entry 在 Stage 0 是否可调用。
- **07**：装载 abort 与 guest fault 的分类；退出码 2/3/4 的归属（A28；01 负责启动/pin/配置 2）；`ExitProcess` 的宿主终止接缝；故障时 loader 状态不算 guest 异常。
- **10**：`ShimCatalog` 的完整导出/ABI（至少覆盖 18 个静态导入 DLL；AGERC 21 个导出的 shim-only 回答/`resolve_dynamic_export`）；`GuestEnvProfile` 的 `fls_exports` 默认 `Present`（4 个 `Fls*`）/`AbsentXp` 变体；错误码与 LastError；LoadLibrary 搜索/名字规则；资源/版本/文件 VFS；`ExitProcess`；DllMain 失败的错误码；`GetProcAddress` 序号细节；`PEB.ProcessParameters` 的交接。
- **11**：CRT 函数/入口替换范围；C/C++ 初始化与 atexit/前终止/退出顺序保持；`StartupExceptionPtrRoute` 的共同 owner 与 `_InitBadAllocException` 保留/替换（A13）；**`ModuleScope` 与 `_InitBadAlloc` 的 manifest 消费/无 manifest 拒绝**（A29）；启动包装调用 entry 的假设（entry 必须可由 host typed 调用）。
- **12**：manifest/binding/catalog 生成顺序；pin 校验与错误（exit 2）；`ModuleScope` 参数化与 AGERC 生成范围；`GuestEnvProfile`/`fls_exports` pin/验证；**`IatSlotPlan` 与 01 写槽集合的校验、`wsprintfA` 68 点“IAT 不写”样例/测试**；`Trap` 构建报告；构建期失败/警告策略；启动读数/诊断输出；退出码 0/2/3/4；两端构建相同的 guest 值。

---

## 5. 错误 / UB / abort / 分阶段

### 5.1 生成期错误（构建失败，不产生可运行产物）

| 情形 | 动作 |
|---|---|
| PE 读/解析失败、非 PE32、截断、节/导入/导出 RVA 不可映射、描述符/名字无终止 | 构建失败，原因带 EA/字段 |
| 导入槽重复/不属于任何节/槽集合与 descriptor 不一致 | 构建失败 |
| 导入 DLL 不在 manifest/catalog | 构建失败（静态导入缺模块不可启动） |
| 导入函数有实现但缺 ABI | 构建失败 |
| **in-scope** `ModuleFnDesc` 字段缺失/无效、重复根、`ea != 固定 base + rva`、根 EA 仅经 `register_module_function` 注册（`root_not_declared`）、02 无法派生 ABI/实现、导出 thunk 的 jmp 目标不可达 | 构建失败；01 只构造 `ModuleFnDesc` 并**一次调用** `register_module_functions(span<const ModuleFnDesc>)`（P6）；scope 外（如 AGERC shim-only）不要求 03 根，但 01/10 必须给出 21 个导出的显式 answer |
| 导出是 forwarder | 构建失败（本版不支持） |
| **in-scope** 启动表形状不认识（`__initterm_e`/C++ 循环/`doexit` 数组） | 构建失败，点名字段/EA；不猜 7/16；out-of-scope 的 shim-only 模块只需导出/entry 元数据 |
| 模块 manifest 固定基址与布局计划冲突（本版不重定位，A4） | 构建失败；runtime 映射前冲突则 exit 2 |
| PE 有 TLS 目录/回调（AGE/AGERC 无） | 构建失败（本版不支持静态 TLS） |
| manifest 与源文件 sha/entry 不一致 | 构建失败（生成期）；运行期 pin 不符 exit 2 |
| `ModuleScope` 与 manifest 不一致（scope 未含 main、scope 外模块却要求 03 根、scope 外导出无 10 答案） | 构建失败；点名字段/模块（A29/M12） |
| `GuestEnvProfile` 的 FLS 导出面不一致（默认 Present 但 catalog 缺 Fls* / 05/11 未登记回调） | 构建失败；`AbsentXp` 必须作为显式变体并登记差异（A10/H11） |
| 某静态导入缺实现 | **不失败**：写 `Trap` + 构建报告（可选的未用导入不应阻塞）；运行期调用按 07 的 guest trap/terminate 合同处理；是否写槽仍看 `IatSlotPlan.materialize_value` |
| `IatSlotPlan` 缺失/与槽不对应；`materialize_value=false` 但 03 报告 data/address/unknown 使用；`materialize_entry` 与 02 表项不一致；`folded_call_sites` 不是 T1 直接调用 | 构建失败；点名字段/槽 EA（03 用途分析/12 校验；用户 2026-12-17 IAT 意见） |

### 5.2 装配 / 装载期错误（guest 代码执行前；或 attach 时）

| 情形 | 动作 |
|---|---|
| 04 无法保留固定镜像范围/值域；范围被其它分配占用 | **fatal（exit 2，启动/配置失败）**；不挪模块、不重定位（A4/A28） |
| 主镜像文件缺失/不可读 | **fatal（exit 2）**（无 guest entry） |
| 主镜像 sha/entry 不符 | **fatal（exit 2）**（打印 manifest/实际） |
| guest DLL 文件缺失 | `LoadLibrary` 返回失败 + 126（10 映射）；这是 guest 可见失败，不编造镜像 |
| guest DLL 有 lifted 代码且 sha 不符 | **fatal（exit 2，pin 失败）**（不静默执行错误字节） |
| guest DLL 镜像映射/校验失败（损坏） | `LoadLibrary` 失败（10 按 Windows 错误码，典型 193/126）；不启动该模块 |
| attach entry 返回 FALSE | `LoadLibrary` 失败，回滚；不标记 Loaded（错误码由 10 核定；DETACH 是否调用[待核]） |
| 模块 entry 是 Trap/无实现 | guest DLL：`LoadLibrary` 失败 + 诊断（不调 entry、不假装 DllMain 成功）；主模块：**fatal（exit 4，loader 内部/构建缺陷防御）** |
| `materialize_value=true` 槽未写成 `guest_fn32`/写成非表值；`materialize_value=false` 槽被 loader 写或≠原始 PE thunk 值 | **fatal（exit 4）**（loader 自检；内部错误；按 `IatSlotPlan.materialize_value` 逐槽检查） |
| 主模块未注册就尝试加载/查询 | **fatal（exit 4）**（装配顺序/内部不变量） |
| 04/05 未满足前置（无主线程 ctx、TEB 数据对象/PEB 未建） | **fatal（exit 4）**（装配顺序/内部不变量） |

- 这些终止是 **宿主层** 失败，不是 guest fault；不构造 guest ER/CONTEXT，不经过 06/07 的异常恢复，不触发 guest `catch`。
- **退出码合同（A28/M11）**：01 负责启动/pin/配置失败的 **2**；loader 内部不变量/04/05 前置违反/构建缺陷防御为 **4**；guest 侧 trap/terminate 为 3、正常为 0（`07` 的 FB-D7 合同）；guest 可见 API 失败（`LoadLibrary` 126 等）不是进程退出码。
- `ExitProcess` 的退出码/日志格式与 `07`/`12` 统一；本模块只保证失败点发生在 guest 代码前，便于判断。

### 5.3 运行期 API 失败（guest 可见，非 abort）

由 `10` 映射成返回值 + LastError，例如：
- `LoadLibrary` 未知/不可用名字 → 失败（典型 126）；
- `GetProcAddress` 未找到导出 → 0（典型 127）；句柄未知/未加载/Detached → 0（典型 126）；
- `GetModuleHandle` 未加载 → 0；
- `FreeLibrary` 句柄无效/主模块 → 失败（具体错误码由 10 按 Windows 文档/实测）；
- 依赖 DLL 缺失 → 父 `LoadLibrary` 失败；
- `GetProcAddress` 返回的 guest_fn32 之后，调用是否成功由函数表/02 决定；**构建期已保证**已知导出是可调用根，不允许运行期才发现 miss。

### 5.4 运行期 trap / abort（loader/模块层）

| 情形 | 动作 |
|---|---|
| 调用 `Trap` 导入目标 | 按 07 的 guest trap/terminate（exit 3）统一处理；日志含 `module!export`、slot EA、线程、调用点（若可得） |
| 启动 entry / DllEntry 不在函数表 | loader 内部不变量（exit 4）；构建期应已拦 |
| guest 调用 manifest 中未实现/未 lift 的导出 | in-scope 构建期拦；out-of-scope 由 10 的显式 answer（trap/实现）处理；未注册目标 → 02/07 诊断；不得回退到宿主 |
| 未知 `LoadLibrary` 名字 | API 失败，不是 abort（§5.3）；若 guest 不处理则其后自行崩溃/错误 |
| 已保存的 guest_fn32 在 Detached 后仍被调用 | guest UB；02 若保留表项可能执行旧函数/重新装载后执行；不作为支持路径。**不**保证像 Windows 卸载后跳转那样 fault |
| IAT 槽被 guest 改写后调用未知目标 | 函数表 miss → 03/02 abort；loader 不追踪 guest 对 IAT 的写 |
| guest 用 shim 模块 handle 当内存指针读 PE 头/资源 | 无映射/非 PE → guest fault（07）或读到保留页；不作为支持行为（文档化偏差） |
| `GetProcAddress` 的 guest 字符串指针无效 | guest 访存 fault（07）；10/03 按 guest 内存 helper，不特别处理 |

### 5.5 guest 异常穿过 loader 边界（归 06/07/11）

- **DllMain/entry 中 guest throw（A20）**：loader 调 entry/DllMain 是普通 host 调用。**完整集**：同线程 guest 异常可沿 guest 调用链传播（loader 不 catch），是否终止由 06 的边界规则决定；**Stage 0**：一律 terminate（06/07）。**不得**让 host loader 用 `catch(...)` 吞掉 guest 异常后当作 LoadLibrary 成功/失败。`01` 的 loader lock 必须用 RAII 保证异常/终止时释放。
- **`Command_Exit_Exception`**：在 `sub_412290` 内 catch，不穿出 loader；正常返回 `_WinMain`。正常退出的唯一数据项是 **06 的 `NormalExitSpecial` call-site override**（`call_ea=0x4123C4` + owner + Stage0 disposition；A12）；Stage 0 的 S0-6A/B 仍待 06/用户裁决。loader 只接退出接缝，不持有/不裁决该 override。
- **`_InitBadAllocException`**：启动初始化内的异常对象模型；loader 不调 guest EH，仅确保 entry 可调用与 manifest 标记。`StartupExceptionPtrRoute` 由 08/11 给出（默认 Keep；A13），loader 不裁决；route 影响 11 的替换/跳过，不影响 loader 的 entry 调用协议。
- **启动包装自己的 C++ 异常/失败**：不得用 guest 异常机制；直接 exit 2（启动/配置/ pin）或 exit 4（内部/前置不变量）（宿主层；A28）。

### 5.6 Stage 0 与完整集的差异（本模块视角）

| 面 | Stage 0 | 完整集 |
|---|---|---|
| PE/manifest/基址/IAT/模块表/动态 API | 同一设计与同一代码 | 同一 |
| 启动入口调用 | 同一；`___tmainCRTStartup`/`doexit`/`_WinMain` 的正常帧必须 lowering 成功（06/03）；SEH4 filter 触发 = terminate（06/07） | 同一 |
| guest 初始化表/atexit/前终止 | guest 执行；loader 不重实现 | 同一 |
| `_InitBadAllocException` | 从 08/11 的 `StartupExceptionPtrRoute` 派生：默认 Keep 保留 guest 代码/对象模型；Stub 时由 11 替换/跳过并登记差异；loader 只记结构站点/派生标记 | 同一 route；对象模型完整 |
| `Command_Exit_Exception` | 06 的 `NormalExitSpecial` override（call_ea `0x4123C4`）的 S0-6A（接受 abort）或 S0-6B（特判/最小 host try）均保留数据支持；loader 只兼容退出接缝；待 06/用户裁决 | 同函数 catch，正常返回 `_WinMain`；loader 接缝不变 |
| DllMain/entry 中 guest throw | terminate（06/07） | 同线程 guest 异常可沿 guest 调用链传播，loader 不 catch；是否终止由 06 边界规则定（A20） |
| `ExitProcess` / 模块退出 | 同一宿主终止；不跑 extra DllMain detach（本版边界） | 同一（除非 06/10 另定进程 detach） |
| `Command_Exit` catch 中 translator/new_handler 复位 | 复位的 CRT 状态语义归 06/11；环境需就绪 | 同一 |
| 启动期 AGERC 代码 | 若 AGERC 实现需要 guest EH，Stage 0 可能 terminate；loader 只给入口/导出/资源 | 同入口；异常按完整集 |

### 5.7 退出 / `Command_Exit_Exception` 接缝

- **正常路径**：`GetMessageA==0` → `0x4123C4` throw `Command_Exit_Exception` → `0x413551` 同函数 catch → `0x41389A` 复位 `_set_se_translator`/`_set_new_handler` → `SendMessage(WM_CLOSE)` → 返回 `_WinMain` `0x4BB51C` → 清理段（删除 Command、CloseHandle、Sleep、日志、CoUninitialize、`FreeLibrary` KERNEL32/COMCTL32/AGERC）→ `_WinMain` 返回 0 → CRT `_exit` → `doexit`（atexit/前终止）→ `ExitProcess`。`01` 只提供模块/退出/FreeLibrary/ExitProcess 接缝；异常语义在 06。
- **Stage 0**：06 的 `NormalExitSpecial` override 决定 S0-6A（接受 abort）还是 S0-6B（特判/最小 host try；A12；待 06/用户裁决）。A 路径下 loader 的模块 detach/atexit 不会执行；B 路径走上面的正常接缝；`01` 不改。
- **`ExitProcess`**：`10` shim 为 terminal；不返回，不抛 guest 异常；退出码来自 guest（`_WinMain` 0/-1 经 CRT `_exit`/`doexit` 传入；0 正常）。`01` 不自行决定 guest 退出码；01 自己的失败按 A28 的 2/4（启动/pin/配置 vs host 内部）。
- **`FreeLibrary(AGERC)`**：在 `_WinMain` 清理段，先于 `ExitProcess`；因此正常退出路径中 AGERC 已 detach；本版 `ExitProcess` 不再遍历 guest DllMain。若 06/10 将来要求进程 detach，需按 Windows 顺序另设计并实验。

### 5.8 UB / 显式偏差

- 旧/已卸载模块的句柄/函数指针继续使用、把 shim 模块 handle 当内存、依赖 Windows 搜索路径、依赖宿主 `GetFileVersionInfo`、依赖进程退出时的 DllMain detach、依赖 IAT 槽被 loader 写成“可执行 stub 地址”的形状、对 shim 导出做 `fn - HMODULE`/依赖其落在模块范围内：均非支持用法；按方案 §0/§3 的 UB/不支持处理。
- `GetProcAddress` 返回值的数值只保证“可被 guest 调用 + 两端一致 + 稳定”：in-scope guest 导出为 base+RVA；shim/out-of-scope 导出由 02/10 的对应目标值（EA override 或合成值）。不保证与真机的某个绝对地址相同（模块基址是 guest 偏移，不是宿主/真机地址）；验收不比较绝对真机地址。
- `IsProcessorFeaturePresent` 的值是模型选择（D9），不是宿主探测；不宣称与某真机 CPU 一致。

---

## 6. 验证 / 观测

> 验收口径：**不设独立 oracle、不做完全一致状态比较**（D6）；以存档跑已知测试路径、启动读数和针对接口的探针为准。
> 两侧都测；不把 win64 的结果推给 macOS，反之亦然。

### 6.1 构建期静态检查（可重复、无运行）

1. **PE/模块清单**：对 AGE 重跑 manifest 生成，核对 §1.4 的已知结构（入口/节/导入/导出/无 reloc/TLS）与生成结果一致；AGERC 的 ImageBase/entry/21 导出/7 DLL/150 槽一致。镜像字节 pin 与文件一致。
2. **IAT 槽覆盖/按需物化**：从 descriptor 遍历得到的槽集合 ⊆ binding table；每个槽都有 `IatSlotPlan`（`materialize_value`/`materialize_entry`/`folded_call_sites`）；不存在“表里没槽”或“槽没表”；`materialize_value=true` 的槽必须写成 02 输出 `guest_fn32`，`false` 的槽不写且保持原 PE 值；`DataDirectory[12]` 不参与覆盖；原始 hint/name RVA 只留在 fold-only 槽作数据，不被当函数指针。
3. **根/ABI（按 `ModuleScope`）**：main 的 entry 必在；**in-scope** 模块（AGE 恒在；AGERC 仅当 scope 含它）的 DLL entry、全部导出、7+16 个启动表条目、可观察的 atexit 目标都在函数根集合中且 ABI 已定义；导出 thunk 的 jmp 目标可达；缺一即构建失败。scope 外 AGERC 不生成 03 根/body，但 21 个导出必须有 10 的显式 answer（实现或 trap）。故意删除一条根/ABI 的变异测试应由 12 做。
4. **启动表形状**（in-scope）：C/C++ 表零哨兵、条目在代码节内；两个空循环识别为空；不把 `0x543B80..` 当表；`init_bad_alloc_site` 存在；派生 `has_init_bad_alloc_exception` 与 08/11 的 `StartupExceptionPtrRoute` 一致（A13）。
5. **装配范围/值域**：模块固定镜像范围与 04 临时布局占用不交；**值域**（模块 handle、02 合成函数值）不与镜像/堆/栈/TEB/系统句柄重叠（A8/A11）；模块基址 = ImageBase（本版不重定位，A4）；TLS 目录为 0；AGERC `.reloc` 只记录、不应用。
6. **Profile/FLS/退出码**：默认 `GuestEnvProfile.fls_exports=Present` 时 catalog 包含 4 个 Fls*，`05/11` 登记每线程值/回调；`AbsentXp` 必须作为显式变体并有差异登记；`IsProcessorFeaturePresent` 值来自 09（01 不复制）；01 的终止映射 2/4 与 07/12 一致（A10/A14/A28）。
7. **IAT 直接展开/不写校验（12）**：直接调用必须是无 `lookup_fn32`/IAT load/invoker 的 host 调用；`materialize_value=false` 的槽无 data/address/unknown 使用；`wsprintfA` 68 点（61 direct+7 IAT，若最终均为 T1 且无数据读）作为“IAT 不写”样例/测试；`materialize_entry` 与 02 表项一致。
8. **平台静态守卫**：01 的装载库不调用宿主 `LoadLibrary`/`GetProcAddress`/`GetFileVersionInfo` 来回答 guest（可做符号/import 检查或代码审查；这是用户可见语义的正确性，不是“读数”）；`guest_fn32`/模块 handle 不写宿主指针。PEB/段常量不是宿主值。

### 6.2 启动期一次性读数（诊断，不是断言）

启动时（`--log-level info` 或等价开关）打印**一次**（不周期性；沿用 §12.8 的“一次性输出不收”原则）：

- manifest 身份：主镜像 pin（sha/entry）、模块集合 id/版本；**不打印宿主指针/时间戳/cookie**。
- guest 值：主 handle `0x400000`；AGERC 若装载则 handle `0x10000000`；各 guest 模块基址/大小；shim 模块 loaded 集合（名字 + handle 值）；PEB handle（01 建）/段选择子模型常量（启动 profile）。
- 静态 IAT：`materialize_value=true` 的槽数、fold-only 槽数、02 表项（`materialize_entry`）计数、trap 数、binding table/计划摘要（不把 hint/name RVA 当调用目标）；`wsprintfA` 等样例可报告“未写 IAT 槽”。
- 启动面：`GuestEnvProfile.fls_exports` 与 Fls* 四元组是否响应（默认 Present/4 个；AbsentXp 才 TLS 回退）；`IsProcessorFeaturePresent(0x0A)` 的实际返回值（09 的 `CpuFeature`）；08/11 的 `StartupExceptionPtrRoute` 与 01 派生的 `has_init_bad_alloc_exception`；`ModuleScope`（AGERC 是否生成）；startup 表条目数；`Command_Exit` 的安装点是否已到（可选）。
- 启动链 checkpoint（可选 debug 级；只在不同 EA 处各打一次）：`entry`、`___tmainCRTStartup`、`_WinMain`、`doexit`、`ExitProcess`；用于定位“启动到哪一步”，不用于语义等价比对。

读数必须可跨两端比较（同一字段、同一 guest 值）；宿主基址、host 地址、时间等只进本机调试行，不进对比字段。

### 6.3 运行期探针矩阵（两端分别通过）

| # | 场景 | 观察 / 期望（不是真机绝对地址） | 覆盖 |
|---|---|---|---|
| V1 | 启动主镜像 | 模块表 main=0x400000（Loaded）；PE 头可读；entry 可调用；IAT 物化摘要（materialize/fold-only）一致；启动读数一致 | 2.2/2.5/3.2/3.4 |
| V2 | 静态导入就绪/FLS profile | `GetModuleHandleW("KERNEL32.DLL")` 非 0；默认 profile 下 `__mtinit` 走 FLS（4 个 Fls* 回答且 05/11 有回调）；`AbsentXp` 变体才走 TLS 并登记差异；heap/CRT 启动调用成功 | 2.5/3.6/L8/A10 |
| V3 | IAT 两种用法 | 直接折叠的 T1 调用是真实 host 调用；存在数据读/取址/未知间接的槽已写入可用的合成 `guest_fn32`（`call reg` 能经函数表解析）；fold-only 槽不写、函数指针不被取用；至少用 `__mtinit` 的 Fls/GetModuleHandleW 路径或等价探针验证 | 3.4 |
| V4 | 启动链 | 启动读数显示 `_WinMain` 被调用；C 7/C++ 16 初始化器的可观察副作用（如 `SetUnhandledExceptionFilter` 安装、`InitializeSListHead`、std::string 构造/析构）在 guest 中发生；atexit 在退出时按 guest 顺序运行（用已知路径/退出验证） | 1.4/2.6/3.7 |
| V5 | 启动期异常对象项 | `StartupExceptionPtrRoute`（08/11）为 Keep（默认）时 `_InitBadAllocException` 保留 guest 代码；为 Stub 时 11 替换/跳过并有差异记录；01 manifest 的派生布尔随之变化；不因 loader 丢失入口 | 2.6/3.7/A13 |
| V6 | AGERC LoadLibrary（按 `ModuleScope`） | 返回 0x10000000（本版固定）；装载前 `GetModuleHandle("AGERC.DLL")==0`；装载后非 0；DllMain 内 `GetModuleHandleA(NULL)==0x400000` 且 `GetProcAddress("_GetClassObject@4")` 非 0；21 个导出均可按名/序号查询（in-scope=03 根；shim-only=10 answer，非默认 stub）；3 个 AGE 用导出可调用（`_GetInstance@0` 返回低 32 位 handle；返回值可被 `LoadIconA` 接受） | 2.7/4.3/A29 |
| V7 | AGERC 资源/版本 | `LoadIconA(AGERC handle,"IDI_ICON1")` 成功（资源来自 guest 镜像）；`GetFileVersionInfoA("AGERC.DLL")` 从同一磁盘文件读到版本（两端一致） | 4.3 |
| V8 | AGERC FreeLibrary | 清理段 FreeLibrary 后模块 Detached；`GetModuleHandle("AGERC.DLL")==0`；不重复 DETACH；再次 LoadLibrary 重新 attach（可选路径） | 3.3/4.3 |
| V9 | 动态名字/错误语义 | 未知 LoadLibrary 名字 → 0+126（10 的错误码）；缺导出 → 0+127；已知系统模块（USER32/KERNEL32/COMCTL32/DSOUND/DDRAW/dwmapi/OleAut32）按 catalog 成功；未实现可选导出返回 0 而非编造地址 | 2.7/3.5 |
| V10 | 启动表识别 | 构建期 manifest 条目与实际 `__cinit`/`doexit` 引用一致；空循环不产生根；条件 atexit 不在启动表 | 2.6 |
| V11 | CPU 特征 | 两端 `IsProcessorFeaturePresent(0x0A)` 返回值相同、且等于 09 的 `CpuFeature`（01 只消费/记录，不复制）；不在运行时随宿主 CPU 变；C init 选择路径一致 | 2.8/3.8/A14 |
| V12 | 两端退出/退出码 | 正常/早退路径的退出码一致；`ExitProcess` 已收到 `doexit` 后的调用；关闭窗口路径按 06 的 `NormalExitSpecial` override（S0-6A/B，待裁决）与 full 的 catch；01 的启动/pin 失败为 2、内部不变量为 4（A28） | 3.6/5.6/5.7 |
| V13 | pin/缺失 | 临时改 AGERC 副本、不匹配 manifest：有 lifted 代码时进程终止 exit 2（A28）；AGE 缺失/不匹配 exit 2；AGERC 缺失 → 126（guest 的错误路径）；loader 内部不变量/前置违反为 exit 4 | L10/5 |
| V14 | Stage 0/full | 同一条已知路径在两种异常策略下的启动/退出行为符合 06 文档；Stage 0 不因 loader 自身引入 guest 异常；完整集同线程 guest 异常沿 guest 调用链传播、loader 不 catch（A20） | 5.6 |
| V15 | profile 变体/范围开关 | 默认 profile（Fls* Present）与显式 `AbsentXp` 的启动/PTD 差异按 05/11/12 登记；`ModuleScope` 开关改变 AGERC 的 03 根/body 而不改变装载/导出查询契约（A10/A29） | 3.10/A10/A29 |
| V16 | IAT 按需物化样例 | `wsprintfA` 68 个可见点（61 direct + 7 IAT；以 03 最终清单为准）若全部 `CallOnlyFolded` 且无数据读 → IAT 槽不写；构造一个带 `mov reg,[槽]` 数据读的 import → 写入合成 `guest_fn32` 且值只作数据；两者直接调用仍走 host 函数、无 lookup/invoker 中转 | 3.4/用户 2026-12-17 IAT 意见 |

- **如何读**：V6/V7 需要 AGERC.DLL 在场；V12 的“关闭窗口”依赖 06 的裁决；V13 需在临时副本上改，不动原文件。V4 的副作用探针可以用已有 shim 日志/一次性启动读数/调试计数，不引入每帧日志。
- **失败时**：首先看 6.2 启动读数（模块/IAT/FLS/根）；再核对 04/05 的范围与环境；再核对 02/03 的根/ABI；不用“全量测试绿”替代这一条。

### 6.4 两端验证 / 需要的实验

- **win x64**：实际选到的 arena 宿主基址与保留方式（04）；x86-32 镜像文件只经 VFS/我们的 PE 解析，不调用宿主 64 位 `LoadLibrary`；`GuestThreadCtx`/TEB 数据对象/栈由 05 提供、PEB 由 01 建、**不提供 guest FS/GS 基址**；退出码/资源/版本；AGERC DllMain 反向回调；DirectSound 线程上的 `DLL_THREAD_ATTACH`（若提供）；loader limit 的 exit 2/4。**验证宿主 Win32 能力没有被当作 guest 语义来源**。
- **macOS arm64**：同样的启动/AGERC/资源/版本/退出码；无 Win32 loader 路径；文件路径/CP932/UTF-16 的 guest 文本一致；arena 宿主基址不是 `0x100000000` 时仍成立；signal/线程边界不影响 loader（07/05）；PEB/段常量 profile 两端一致。
- 不把任一端的运行结果外推；两端的差异只允许出现在 04/05/10 的内部宿主实现，启动读数 guest 字段必须一致。

### 6.5 观测的边界

- 不把启动读数当永久断言（观察进文档/日志，不进 test 常量）；不硬编码 7/16/21 等计数进断言；判据是“该不变量是否成立”（如 `IatSlotPlan` 与写集合一致、导出根有 ABI、FLS/TLS 选路确定、pin 拒绝）。
- 不设独立 oracle；不比较真机绝对地址；不把 `IsProcessorFeaturePresent` 的模型值当“真机等价”证据。

---

## 7. 复用评估（`apps/emulator-lift` 等现有代码）

> 复用按 D10：旧代码只是素材，每条必须按新方案重新论证；以下“可复用”指**事实/算法/错误文本/研究结论**或可复制改造的代码，不自动继承其设计前提。

### 7.1 候选表

| 素材（文件/符号） | 可复用/复制 | 必须重写/不采用 |
|---|---|---|
| `src/core/image.h`、`image.cpp`（PE 读取、节映射、sha、导入解析、坏输入原因） | PE32 读取与 RVA→文件偏移；导入 descriptor/thunk 遍历（含 OFT=0、按序号）；section raw 校验；映射“先全量校验再写”、`min(RawSize,VSize)`、PE 头保留；sha256；错误文本口径 | 固定 `imageBase`/不重定位作为设计前提（改为 manifest 固定基址、**本版不做运行期/构建期重定位**，A4）；`GuestLayout` 具体地址（heap `0x00800000`、arena `0x28000000`、TEB/PEB/TLS、桩页/AGERC fallback `0x40000000`、fake module 区）；`setupProcessStructures` 的布局；把“无 reloc”当通用事实；旧的“换基址先读 `.reloc`（M1 不做）”注释不是新设计约束 |
| `src/core/agerc_load.cpp/.h`（AGERC 读取、冲突表、选基址） | PE 读取；冲突检查/范围不交的思路；AGERC ImageBase/SizeOfImage/资源/导出事实 | “优先 ImageBase，冲突就 fallback 且不应用 `.reloc`”的路径（旧 layout bug）；`agerc_fallback_base`；把 AGERC 预映射但 `agerc_loaded` 标志；旧 fake handle 空间；按 3 个导出/4 个实现/17 个 trap 的产品范围；把 AGERC 当纯 shim 运行的旧策略（新设计按 `ModuleScope` 显式选择 lift 或 shim-only，仍须回答 21 个导出/entry） |
| `src/win32-shim/kernel32_process.cpp`（模块 API 语义、fake 句柄、GetProcAddress 导出源） | Windows 语义事实与注释：GetModuleHandle 的“已加载”vs LoadLibrary 的“可装载”；126/127 的区分（按 10 重新核）；系统模块假句柄不可解引用；对 AGERC 查真实 PE 导出的做法；按名字/序号槽的解析 | 句柄来源（`cpu.shim.module_handle`/fake `0x7F000000+…`）；导出真源=ShimRegistry（新设计 guest 模块导出来自 PE manifest）；FreeLibrary 恒 TRUE/不建模引用；无 DllMain/无模块表；预映射 AGERC 的逻辑；旧“系统中有没有”表当新 catalog |
| `src/win32-shim/kernel32_agerc.cpp` | AGERC PE export directory 是导出真源的证据；3 个实际导出及 18 个地图导出；AGERC handle 被 `LoadIconA` 使用的证据；导出名字带 `@N` 的线索 | 4 实现/17 trap 的旧产品清单；把 handle 当“真实模块基址”同时 AGERC 不 lift 的组合；旧 `_ShowDialog` 返回 1 / `_OperateMenu` no-op 的 de-scope（D13 延后，不继承）；旧 shim 桩页/`ShimRegistry::bind` 发射地址 |
| `docs/03-emulator/call-sites-iat.md` | 静态 IAT 事实：310 槽、区间、17 个空隙、OFT/重建 IAT、`call [IAT]`/`mov`/`jmp` 计数、`mov reg,[槽]; call reg` 的存在（说明存在数据/间接使用，不能一律不物化） | 旧“生成期直呼 + lift_shim_import 闸门”的实现；旧 ShimRegistry 绑定/桩页；`--no-shim-import`；把“无写槽”当永远保证（只作静态读数；按 IatSlotPlan 逐槽判定） |
| `src/aot/aot_host.cpp`（entry/pin/启动读 AGERC） | pin 原则（sha + entry 是启动前置）；从 entry 执行 guest 的想法（本设计直接采用）；启动日志/一次读数的做法 | AOT 的入口派发/closure/`AotHost::prepare` 机制；AGERC 预映射/fallback；旧 `ShimRegistry` 三格；`--exe` 作为执行源替代 pin；旧 AOT 的 `%st`/canonical/入口表/trampoline（方案 §2 已弃） |
| `docs/03-emulator/address-space.md` | “模块/堆/栈/arena 互不相交、确定性”的布局要求；旧假地址是模型选择而非 Windows 语义 | 具体旧布局数字/区域划分；旧 heap 压在 AGERC ImageBase 上的模型；把 layout 常量当协议 |
| `docs/03-emulator/platform-effort.md` §3.9、`agerc-image.md` | AGERC 的 21 导出/资源/版本事实；动态名字调用的运行期读数（仅文档证据）；AGERC 版本比较链 | “AGERC 应原生 shim、不 lift”的旧建议；“脚本指名 DLL”的运行期结论（未复跑）；任何“默认 stub” |
| `aot/closure.txt`、入口根/closure 生成 | 只作“根必须显式声明、缺根要响”的方法参考 | 旧 closure/入口派发/root/promote/组件/缩表/BAIL/HANDOFF；新根集合来自本模块 manifest（entry/导出/初始化/atexit/DllMain），不直接继承 |
| `apps/emulator-lift/src/win32-shim/kernel32_error_tls.cpp`、`audio.cpp`、`winmm_context.cpp` | 作 `05/10` 的旧实现对照事实（尤其是 FLS callback 被丢弃、共享 TLS 数组）；本设计据此要求新的每线程语义 | 不继承：`FlsAlloc` 丢弃 callback、main/feeder 共享 TLS 数组、`ExitThread` 未实现、无每线程 PTD/translator；这些在新方案必须由 05/10/11 重做（L8） |
| `apps/emulator-lift/docs/thread-model-feasibility.md`、TLS/PTD 旧文档 | 历史事实与差距清单 | “TLS 值数组进程一份”的旧口径（已被 winmm 部分推翻，且新方案要求每线程）；旧 PTD 共享策略 |

### 7.2 不继承的旧假设（逐条）

1. **“固定 `imageBase` 且不做重定位”是通用前提**：本版就是**manifest 固定基址、运行期/构建期都不重定位**（A4）；AGE/AGERC 的固定基址是输入，不是旧 loader 的通用假设。
2. **“冲突就换 `agerc_fallback_base`”**：旧实现不应用 `.reloc`，换基址会写错数据；新设计固定保留 AGERC `0x10000000`，冲突即启动失败（exit 2），不做运行期/构建期 fallback（A4）。
3. **旧 `GuestLayout` 的具体地址**（heap/arena/TEB/PEB/TLS/命令行块/shim 页/AGERC fallback）：新方案由 04 在运行期选宿主基址、在 guest 侧留固定模块范围；这些旧数字不是协议。
4. **fake module handle `0x7F000000 + index*64K`、shim 桩页、`ShimRegistry::bind` 写桩 EA**：新设计是模块表 + 构建期 guest_fn32 + 直接 host 调用；不继承。
5. **“导出真源 = shim 注册表”**：guest 模块的导出真源是 PE export directory/manifest；shim 模块的导出才是 catalog。
6. **`FreeLibrary` 恒 TRUE、无引用计数、无 DllMain、无依赖加载**：新设计实现状态/计数/entry/detach；静态导入模块不可被释放掉。
7. **AGERC 的“3 个导出/3 个实现”与“其余 trap/UI no-op”**：不继承；至少 21 个导出全部可查询；由 `ModuleScope` 显式决定是否生成 03 body，shim-only 时仍须由 01/10 给出实现/trap answer（D13/A29）。
8. **预映射 AGERC（镜像先映射，`agerc_loaded` 才为真）**：新设计在 `LoadLibrary` 时才映射；`GetModuleHandle` 之前返回 0。
9. **旧 FLS/TLS 共享与 callback 丢弃**：L8 要求默认 `GuestEnvProfile.fls_exports=Present` 的每线程语义与回调；显式 `AbsentXp` 才走 TLS 回退并登记差异（A10）。
10. **AOT 的入口派发表/closure/root/trampoline/`%st`/canonical/BAIL/HANDOFF**：不是新模型；`aot_host` 仅作 pin/从 entry 执行的事实素材。
   - 旧 `Conv {Stdcall,Cdecl,Varargs}` 三值 + `ShimCall::u32` / 旧 ABI 合同：本模块不把“调用约定三值”当 shim 的 ABI 描述；ABI 由 `02`/`10` 按标准 x86 ABI 与新模型重做（`abi-signature.md` §1.4）。
   - 旧 VEH/signal“只做诊断不转 guest SEH”：不当作新方案的异常边界前提；guest 硬件 fault 的语义归 `07`，装载失败与 guest fault 在本模块分开（§5）。
   - `docs/03-emulator/entry-binary.md` 是发行二进制的配置界面，不是 guest 入口；不得拿它解释 AGE 的 `0x4EDBDE`/`_WinMain`（`startup-loading.md` §1.7.2）。
11. **`--no-shim-import` / IAT 是否直呼作为编译开关**：新设计静态 IAT 的目标编译期确定（D7 不变）；T1 直接 host 调用是 03 的生成结果；**是否物化 IAT 合成值由 03 的 `IatSlotPlan` + 12 校验决定，不是运行期开关，也不是“所有槽都写”**。
12. **旧 `GetProcAddress` 的句柄值/假句柄编号、旧 `GetFileVersionInfo` 等宿主策略**：新设计按模块表/guest 镜像/VFS；`10` 的错误码按文档重新核。
13. **旧 AGERC 版本/资源读取的实现细节**（如“从磁盘读、版本 39”）：事实可参考，但新设计必须让镜像与磁盘版本来自同一个 pin 文件，不能默认回退。

---

## 8. 风险 / 未决 / 实验 / 工作量切片

### 8.1 依赖的未决项（不静默裁决）

- **AGERC 的 `ModuleScope` 选择**：本轮生成是否包含 AGERC（决定 03 根/body 与否）；不含时 01/10 仍须回答 21 个导出与 entry（实现/trap，非默认 stub）；entry `DllEntryPoint` 的实现来源随 scope。D13 延后不替代这个显式开关（A29/M12）；loader 契约不阻塞。
- **Stage 0 是否首阶段、`NormalExitSpecial` 的 S0-6A/B**：影响验证路径（是否含关闭窗口）与退出接缝；由 06/用户裁决（A12）；`_InitBadAllocException` 走 08/11 的 `StartupExceptionPtrRoute`（A13）；AGERC 异常路径随 06。
- **动态引擎数据指名的 DLL/导出**：`sub_4229D0`/`sub_42FEF0` 的实际名字与可达性（`[待核]`）；若它们请求 manifest/catalog 之外的名字，本设计的答案是 126；是否需要在构建期补 manifest 是需求决定。
- **FLS 默认已定、变体待登记**：默认 `GuestEnvProfile.fls_exports=Present`（4 个 Fls*，A10）；`AbsentXp` 变体的 11/05/12 差异登记仍待完成（`__mtinit` TLS 回退、`_freefls` 不执行、PTD 释放差异）。
- **模块 handle 值域语义**：guest 模块 handle = base、shim handle = 04 值域里由 01 发号的**非映射 32 位值**（A8）；若未来发现 guest 依赖 shim handle 的 PE 头/导出表/相对地址，需要额外的“合成 PE 镜像/导出”设计（当前未观察到，见 §5.4）。
- **重定位（不在本版）**：A4 已定本版固定基址、不重定位；未来若允许换基址，需同时改 `.reloc`/代码物化/函数表/RTTI/pin（独立设计，不在本版待决）。
- **DllMain 线程通知/进程退出 detach/attach 失败回滚**：与 05/06/10 的边界，先按 §3.3/§5 的显式选择；需真机/运行实验确认。
- **安装目录/文件来源**：guest 模块镜像从 VFS 读、pin 与运行时文件一致；若产品改为内嵌镜像，`LoadLibrary` 缺失语义和 `GetFileVersionInfo` 读盘会分叉，需另设计；本设计选择 VFS 文件 pin。
- **`04` 的 arena 宿主基址/对齐与 win64/macOS 能力**：W1–W12 相关实验；本设计只要求“运行期选、不得硬编码、先保留模块范围”。
- **`02` 的 ABI/函数表接口**：entry/DllMain typed wrapper 名称、合成 `guest_fn32` 的 `SyntheticFnKey`/值域、override at EA、Trap 表示、`register_host_function`/`register_alias`。本设计不替 02 决定内部 ABI 派生形状。
- **`04` 值域 API 名称**：模块 handle 值域与 02 合成函数值域的值域保留/校验接口名/结构（A8/A11）；不提交页、不是 `reserveRegion`。

### 8.2 风险

| 风险 | 影响 | 缓解/判据 |
|---|---|---|
| 4G 范围保留/布局顺序错（模块 vs 堆/栈/TEB） | 模块基址冲突/旧式 fallback 回归 | 01 在堆/栈前 reserve；V1/V6 + 04 实验；不做运行期 fallback |
| 2 处引擎数据动态名字实际请求未知模块 | 126 导致功能/流程失败 | 构建期/运行期诊断点名；已知测试路径观察；把新名字加入 manifest/catalog 是需求单，不是运行期 lift |
| AGERC 的实现被暂缓/部分 shim | 正常路径缺 `_SetNameLenMax` 等；资源/菜单/对话框 | `ModuleScope` 显式选择；loader 暴露全部 21 导出/entry/DllMain/资源；shim-only 仍须显式 answer（不是 pure stub）；V6/V7 |
| AGERC 换基址时的绝对引用 bug | 写向错误地址、静默数据破坏 | 本版固定 `0x10000000`、不重定位（A4）；禁止旧 fallback |
| 导出根遗漏（in-scope 的 21 个中） | `GetProcAddress` 返回但调用 miss/abort | in-scope 全导出为根 + ABI 构建期检查；scope 外必须有 10 的显式 answer；二次动态点的实际名字做运行期探针 |
| 静态导入缺 shim（可选 API） | 第一次调用才 abort | Trap 构建报告；正常路径验证覆盖 CRT/业务关键导入；可选导入返回 0 路径（10）；是否写槽仍按 `IatSlotPlan.materialize_value` |
| IAT 按需物化误判（数据读/取址/未知间接被 03 错判为 `CallOnlyFolded`） | 槽未写、后续 guest 数据/间接调用错/abort | 03 的 T1 折叠/数据流分析 + 12 逐槽校验（data/address/unknown ⇒ `materialize_value=true`）+ V3/V16；`wsprintfA` 68 点样例只在全部 T1 且无数据读时验证“不写”；构建期失败而非运行期猜 |
| FLS/TLS profile 不一致 | PTD 不释放/线程状态错 | 默认 profile 强制 Present + 4 个 Fls*；`AbsentXp` 显式登记；05/11 实现回调；启动读数记录 profile/选路；V2/V15 |
| DllMain 边界异常/回滚/锁重入 | 启动/退出在异常路径表现不同；潜在死锁 | 06 决异常边界；递归锁；只对 DETACH 等明确路径调 guest；V8/V12；不做进程退出额外 DllMain |
| 模块句柄值域/语义偏差 | guest 若解引用 shim handle/做差/读 PE 头会失败 | A8 值域不是页区；guest 模块 handle=base；文档化偏差；若发现依赖则扩展设计 |
| 文件 pin 与实际游戏安装不一致 | AGERC/AGE 哈希不符 abort 或错误分支 | manifest pin；诊断打印两侧；用户安装树/版本管理；AGERC 版本比较由 guest 仍可见 |
| 两端启动值不一致（CPU 特征、names、句柄/值域、profile） | 无法对比/行为分叉 | 09/02/构建期定值/值域；两端读同一字段；V11/V1/V15 |
| 旧代码复用带来的旧地址/假句柄悄悄残留 | 静默错误 | §7 表逐项审查；代码审查禁止旧布局常量；04/10 的接口不带旧数值 |

### 8.3 需要实验 / 真机或两端验证

1. **win64/macOS arena**：04 的 4G 保留、模块范围预留、栈/堆/TEB 不重叠；macOS 不以 `0x100000000` 为基址也成立。
2. **AGERC 装载/反向回调/资源/版本**：两端各跑一遍；`LoadLibraryA("AGERC.DLL")` 的返回、DllMain 期间的 `GetModuleHandleA(NULL)`/`GetProcAddress`、`LoadIconA` 资源、`GetFileVersionInfoA` 磁盘版本；与 manifest pin 一致。
3. **FLS profile**：两端默认 Present（4 个 Fls* 可解析）与 PTD/线程退出 callback；显式 `AbsentXp` 变体的 TLS 回退与 PTD 释放差异；`05/11/12` 登记。
4. **动态名字**：`sub_4229D0`/`sub_42FEF0` 在正常路径是否命中、实际请求名字；命中但不在 catalog/manifest 时的行为。
5. **DllMain 线程通知**：DirectSound 线程创建于 AGERC 装载之后；观察 AGERC entry/DllMain 是否收到 `DLL_THREAD_ATTACH`、是否依赖；Stage 0 是否可关闭。
6. **退出/进程 detach**：正常关闭窗口路径（含 `Command_Exit_Exception`/06 `NormalExitSpecial` S0-6A/B）在 Stage 0/full 的退出码；AGERC 的 FreeLibrary/detach；是否需要进程退出时额外 detach；01 的启动/pin exit 2 与 loader exit 4。
7. **`GetProcAddress`/`FreeLibrary` 的错误码与失败语义**：10 按 Windows 文档/实测核定；包括 invalid handle、module not found、DLL init failed 等。
8. **CPU 特征**：两端 `09` 的 `CpuFeature`/`IsProcessorFeaturePresent(10)` 值、C init 分支、FP 选择；本模块只消费/记录启动结果。
9. **导出 ABI（按 scope）**：in-scope AGERC 21 个导出的 stdcall 参数/返回值（尤其 18 个动态地图导出）与 `_GetClassObject@4` 的 stdcall 1 参；scope 外由 10 的 answer 给出；02 的 ABI 推断需用此语料验证（不是 loader 自证）。
10. **pin 错误体验**：主模块缺失/哈希不符 = exit 2；guest DLL 缺失 = 126；有 lifted 代码的 guest DLL 哈希不符 = exit 2（A28/L10）；产品可再裁决 guest DLL 缺失的提示，但不能静默执行错误字节。
11. **IAT 按需物化**：`wsprintfA` 68 个可见点若全部 `CallOnlyFolded` 且无数据读 → IAT 槽不写（样例/测试）；构造 data read/address-taken/unknown indirect 样例 → 写合成值且仅作 guest 数据；直接 T1 调用无 lookup/invoker 中转。

### 8.4 实现顺序 / 工作量切片（[估]，单工程师，含实现+自测，不含 04/10/11 的语义工作）

| 切片 | 内容 | 人日 [估] | 依赖 |
|---|---|---:|---|
| L0 | PE/manifest 读取：AGE/AGERC 头/节/导入/导出/启动表抽取；sha/entry；`ModuleScope` 检查；`GuestEnvProfile` 启动字段/FLS 面 | 1.5–3 | 02 的 `ModuleFnDesc`/ABI 接口（P6 已定义）、10 的 profile |
| L1 | 固定镜像范围 + 04 `reserveRegion`；值域请求/校验（模块 handle、02 合成函数）；镜像映射（头/节/BSS/PE 头保留）；pin 文件读取；主模块注册 | 1–2 | 04 范围/值域接口 |
| L2 | IAT descriptor 遍历 + `IatSlotPlan` 消费 + 按需写槽/自检 + Trap（fold-only 不写；wsprintfA 样例） | 1–2 | 10 catalog、02 目标表/分配 API、03 用途分析、12 校验 |
| L3 | 模块表/句柄值域/名字/导出查询（scope）；LoadLibrary/GetProcAddress/GetModuleHandle/FreeLibrary；依赖与引用；DllMain attach/detach；线程通知钩子 | 2.5–5 | 02 typed entry/`register_module_functions`、10 外壳/`resolve_dynamic_export`、05 线程钩子 |
| L4 | 启动包装：launch 环境、PEB（01 建）、段常量/profile、05 `acquireMainThread`/PEB handle `peb_handle=01.peb`、`run_on_guest_stack`、entry 调用、退出接缝；启动读数 | 1–2.5 | 04/05/07/09/10/11 |
| L5 | CPU 消费 09/FLS profile/启动时序验证；AGERC（按 ModuleScope）反向回调与资源探针；两端 bring-up | 1.5–3 | 05/09/10/11 |
| L6 | 诊断/错误分类/构建报告；V1–V15 探针；旧布局/假句柄清理审查；2/4 退出码 | 0.5–1.5 | 全部 |
| **合计** | 不含 AGERC 内部语义、CRT 替换、shim Win32 语义、EH/FP/线程基础设施 | **约 9–19** | — |

- 建议顺序：L0/L1 → L2（先把 CRT 启动所需的 Fls/GetModuleHandle/IAT 打通）→ L4（从 entry 到 `_WinMain`）→ L3（AGERC 动态装载）→ L5/L6（两端与探针）。L3 的 DllMain/线程通知可与 05 并行；AGERC 内部实现延后不阻塞 L0–L4 的合同（但 scope 开关与 10 的 answer 必须在 L0 明确）。
- 成本变动因素：如果 04 的镜像映射/页管理/值域 API 能力不足，L1 增加；如果 02 不能提供 entry/DllMain typed wrapper 或 in-scope 导出 ABI，L3/L4 阻塞（不是 loader 能单独解决）；AGERC 为 shim-only 时仍要在 L0/L3/L5 完成 21 导出 answer/entry/资源接口；本估算**不与 04/05/10/11 等模块工作相加**（本模块只含装载/模块/启动接缝）。

### 8.5 本设计不裁决的事项（留给对应模块/用户）

- Stage 0 是否首阶段、06 的 `NormalExitSpecial` 选 S0-6A/B（06/用户；01 只接退出接缝）。
- `StartupExceptionPtrRoute` 的最终选择（08/11；默认 Keep），以及 Stub 的差异登记。
- AGERC 是否进入本轮 `ModuleScope`（及默认取值；D13/A29）；shim-only 时 21 导出/entry 的实现来源由 10/11 定。
- 默认 FLS 已定（A10）；`AbsentXp` 变体的 11/05/12 差异登记与验证矩阵尚未冻结。
- shim 模块 handle 按 A8 为不可解引用的非映射值；若后续发现 guest 依赖其 PE 头/相对地址则重开设计。
- 动态引擎数据名字的实际集合与支持策略（需求单/实验）。
- 进程退出时是否对 guest DLL 做额外 detach（若实验发现需要）。
- 04 值域 API 正式名称/结构、02 的 entry/DllMain typed wrapper 名称。

---

## 9. 2026-12-17 复核修订（revision log）

> 依据：`RESOLUTIONS.md` A1–A32、`review-a.md`、`review-b.md`。只改本文件；未改其它设计/归档/代码。
> 下表只列**属于 01** 或直接改变 01 接口的条目；未列的条目属其它模块，未代为修改。

### 9.1 已处理

| 条目 / 裁决 | 处理 | 落点 |
|---|---|---|
| review-a **H2 / A3 / review-b M15-①**：主 TEB/PEB/FS/GS 与段选择子 | 删除“05 建 FS/GS 视图/PEB”的所有要求；**PEB 归 01 创建/初始化**，05 的 `GuestThreadCtx` 只存 PEB handle；**guest 段选择子常量**由 01 的 `GuestEnvProfile` 单点定义（07 CONTEXT 消费）；05 只提供 `GuestThreadCtx`/TEB 数据对象 + arena 栈；`fs:0` 由 03/06 识别/改写，残留 guest 段访问 03 abort。 | L12、§1.1/§2.5、§3.6、§3.9、§3.10、§4.1/§4.2/§4.4、§5.2、§6.4、§8.1/§8.5 |
| review-a **H3 / A4**：AGERC/模块基址与重定位 | 本版**固定基址、运行期/构建期都不重定位**；AGE `0x400000`、AGERC `0x10000000`；冲突 = exit 2；移除 `supports_nonpreferred_base`/“构建期选基址”措辞；`.reloc`/DYNAMIC_BASE 只记录；未来重定位是独立设计。 | L2、§1.2/§1.3、§2.2、§3.2、§5.1、§6.1、§7、§8.1/§8.2/§8.4 |
| review-a **H11 / A10 / review-b M6**：FLS 默认导出面 | 新增 `GuestEnvProfile.fls_exports`，**默认 `Present`**（4 个 `Fls*` 导出/实现）；`05`/`11` 每线程值/退出回调；`10` catalog 按 profile；`AbsentXp` 仅作显式变体并登记 `__mtinit` TLS 回退、`_freefls` 不执行、PTD 释放差异；L8 改为引用 profile 字段。 | L8、§2.7、§3.6、§3.10、§4.1/§4.4、§5.1、§6、§8.1/§8.2/§8.3/§8.5 |
| review-a **H12 / A11 / M7 / N7**：合成 `guest_fn32` 与 02 API | 合成 `guest_fn32` **由 02 分配**（`alloc_synthetic_fn_value` 等）；10 catalog 引用 02 值；01 的绑定表只取同一值，不自行发号；移除旧根/运行时注册 API 名（不保留兼容别名），改引 `register_module_functions`/`register_host_function`/`register_alias`/`lookup_fn32`；`EntryInvoker` 仅作 01 对 05 门面，内部走 02/03 typed entry。 | L5/L6、§2.4、§3.1/§3.4/§3.5、§4.1/§4.2/§4.4、§5.1、§8.1 |
| **review-a-post P6**：`ModuleFnDesc` 与唯一根路径 | `FunctionRoot` 字段改为与 02 `ModuleFnDesc` 1:1（`ea`/`module_id`/`root_kind`/可选 `export_name`/`ordinal`/`owner`/`rva`；**不含 ABI/`guest_fn32`**）；01 **只**构造 `ModuleFnDesc` 并调用 `register_module_functions(span<const ModuleFnDesc>)`；`register_module_function` 仅非根（根 EA 仅经它注册 → `root_not_declared`）；删除已废弃根 API 与旧“形状待定”措辞；`ModuleScope` 归 01/12、02 只消费 in-scope descriptors。 | §3.1、§3.3、§3.6、§4.1/§4.2/§4.4、§5.1、§8.1/§8.5、§9.3 |
| **用户 2026-12-17 IAT 意见**：调用点直接 host 调用、IAT 按需物化 | IAT 目标仍在构建期确定（D7 不变）；`03` 的 T1 折叠/用途分析产出 02 `IatSlotPlan`（`IatUseClass`/`folded_call_sites`/`materialize_value`/`materialize_entry`）。`CallOnlyFolded` 且无数据读/取址/未知间接 → **01 不写槽、02 不建 value/entry**；有数据读/取址/未知间接 → 02 分配、01 写合成 `guest_fn32`，该值只作 guest 数据、**不是调用中转**。`wsprintfA` 68 点（61 direct+7 IAT）作为“若全部折叠且无数据读则不写”的样例/测试。直接 T1 调用不生成 IAT load→`lookup_fn32`→invoker。 | L5、§1.1/§1.3、§2.3/§2.5/§2.9、§3.1/§3.3/§3.4、§4.1/§4.2/§4.4、§5.1/§5.2、§6.1/§6.2/§6.3、§7.1/§7.2、§8.2/§8.3 |
| review-a **M12 / A8**：模块句柄与句柄窗口 | 模块句柄是**值**、不是 04 handle-table 条目；guest 镜像 = base；shim 模块 handle 取独立**值域**（04 提供值域保留/校验，不提交页、不是 `reserveRegion`）；删除 `FixedGuestRange`/`ShimHandleWindow` 的页区含义；01 发号/维护模块 handle 值域，02 发号合成函数值域。 | L4、§3.1、§3.2、§3.3、§4.1/§4.2、§5.2、§6.1、§7.2、§8.1/§8.2 |
| review-a **M5 / A12 / A20**：正常退出 override 与 loader 异常边界 | 正常退出唯一数据项改为 06 的 `NormalExitSpecial` call-site override（`call_ea=0x4123C4` + owner + Stage0 disposition）；01 只接退出接缝；loader 调 entry/DllMain = 普通 host 调用：完整集同线程 guest 异常沿 guest 调用链传播（loader 不 catch），Stage0 terminate；06 边界规则为 owner；锁 RAII。 | L11、§3.3、§3.5、§4.1、§4.4、§5.5、§5.6、§5.7、§6.3/§6.4 |
| review-a **M9 / A13**：启动 `exception_ptr` route | 采用 08/11 的 **`StartupExceptionPtrRoute { Keep, Stub }`**（默认 Keep）作为唯一来源；01 manifest 记结构站点 `init_bad_alloc_site`（0x51C2A9/0x51C423）并派生 `has_init_bad_alloc_exception = (route==Keep)`；01 不裁决。 | §2.6、§3.1、§3.7、§4.1/§4.4、§5.6、§6.1/§6.2/§6.3、§8.1/§8.5 |
| review-a **M11 / A14 / review-b M15-③**：CPU 特征 | **09 的 `CpuFeature` 是唯一来源**（含 `IsProcessorFeaturePresent(10)=1`）；01 只消费/记录启动值与时序；10 转发；删除 `ShimCatalog.processor_features` 与“01 固定答案表”措辞。 | L9、§2.8、§3.1、§3.6、§3.8、§4.1/§4.4、§6、§8.1/§8.4 |
| review-b **M15-②（08 接口）** | 已同步：§4.1 有 08 行（01 向 08 提供 manifest/标记/固定基址/`ModuleScope`；08 向 01 提供 `StartupExceptionPtrRoute`）；本文件无旧占位。 | §4.1、§4.4、§5.1、§6.1/§6.2 |
| **A28 / review-b M11**：退出码 2/4 | 增加 L14；01 负责 pin/启动/配置失败 = **exit 2**，loader 内部不变量/04/05 前置/构建缺陷防御 = **exit 4**；guest trap/terminate = 3（07）、正常 0；guest 可见 API 失败不是进程退出；主镜像/guest DLL pin、缺失、范围/值域、TEB 前置映射到 2/4。 | L10/L14、§5.1/§5.2/§5.4/§5.7、§6.1/§6.3、§7.2、§8.1/§8.3 |
| **A29 / review-b M12**：AGERC 生成范围/根 | 新增 `ModuleScope`（`ModuleSetManifest.scope`/`ModuleManifest.in_codegen_scope`）；AGE 恒在；AGERC 入 scope 才产生 03 根/body；shim-only 时 01/10 回答 21 导出的显式 answer，不生成 03 body；D13 不得默认 stub；`ModuleScope` 一致性和构建错误显式。 | L13、§2.4、§2.7、§2.10、§3.1/§3.3/§3.4、§4.3、§4.4、§5.1、§6.1/§6.3、§8.1/§8.2/§8.4/§8.5 |
| review-a **N6**：04 API 名 | 04 接口改用 `Arena::reserveRegion({fixedBase=ImageBase, mustBeFixed})`/`commit`/`protect`/`Arena::base()/host()`/`guestOf`；不再用 `reserve_fixed_ranges`；`map_guest_image` 降为可选（否则 01 用 `host()`+`commit`+`guest_write`）；值域保留/校验单列。 | §3.2、§4.1/§4.2、§6.1 |
| review-b **M29** | 在 `review-a.md`/`review-b.md`/`RESOLUTIONS.md` 中**未找到该编号**；未找到其它 01 条目。 | §9.2 |

### 9.2 未处理 / 不属 01 的条目

- **review-b M29** 未在现有 review/裁决文件中找到；无对应可改内容。
- review-a **H4/H5/H6/H7/H8/H9/H10、M1–M4/M6/M10/M13/M16/M17/M19/M20/M22 等**（02/03/04/05/06/07/10/11/12 的语义/接口）不属 01；01 仅在 §4.1/§4.4 记录接口引用。**H11、H12、H2、H3、M5/M7/M8/M9/M11/M12/M15 中属 01 的部分已处理**。

### 9.3 仍待确认（修订后）

1. **`ModuleScope` 的默认/本轮取值**（AGERC 是否进入生成；D13/A29；由用户/12 定）；shim-only 时 21 个导出/entry 由 10/11 提供哪些实现/trap。
2. **`AbsentXp` profile 变体**的 11/05/12 差异登记与验证矩阵；默认 `Present` 已定（A10）。
3. **PEB 字段最小集**（`ProcessParameters`/`ProcessHeap` 与 10/11 的交接，A3）。
4. **04 值域保留/校验 API 的正式名称/结构**；**02 typed entry/DllMain wrapper 的名称/形状**。
5. **06 的 A20 loader 边界规则/NormalExitSpecial 的 S0-6A/B 选择**（06/用户）；`StartupExceptionPtrRoute` 最终选 Keep/Stub（08/11）。
6. **guest DLL 的 `LoadLibrary` 错误码/ attach 失败 DETACH/线程通知**（10 按 Windows 实测；§3.3/§5）。
7. **guest 是否依赖 shim 模块 handle 的内存/相对地址**；若发现则需扩展（A8 当前为非映射值）。
8. **动态引擎数据名字** `sub_4229D0`/`sub_42FEF0` 的实际请求与支持策略（需求/实验）。
9. **运行期 pin/文件来源**：VFS 文件 pin vs 内嵌镜像的部署选择（本设计选 VFS 文件 pin）；10/产品可再裁决。
