# age-engine

AGE 原机器码的 lift 引擎项目。按 `docs/05-redesign/2026-12-17-lift-module-design/` 的设计，构建期把 guest x86-32 代码翻译成低层 C++，由宿主编译器编译；运行期只执行生成物 + runtime，不重新解码/翻译 guest 指令，不以 LLVM IR 为主产物，也不继承 `apps/emulator-lift` 的 AOT/LLVM IR 形状或旧假设。

设计真源（实现必须服从，不在此复述或改写 B1–B22）：

- [`docs/05-redesign/2026-12-17-lift-module-design/README.md`](../../docs/05-redesign/2026-12-17-lift-module-design/README.md) — 模块 01–12 切分
- [`docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md`](../../docs/05-redesign/2026-12-17-lift-module-design/12-build-validation.md) — 构建/生成/验证合同（B1–B22、生成物不入库、构建树、FP 合同、退出码）

## 工程口径

- **命名空间**：全部产品代码使用 `age::engine`。
- **语言/标准**：C++20，`CXX_EXTENSIONS OFF`（不使用编译器扩展）。
- **FP 合同**：禁止 fast-math；Clang/GNU 使用 `-ffp-contract=off -fno-fast-math`，MSVC 使用 `/fp:precise`。选项加在目录级，后续所有 runtime/生成 TU 目标一并继承（设计 12 §3.4.2 / B7）。
- **源码列表**：CMake 中显式列出，不用 `file(GLOB ...)`；生成 `.cpp` 的槽位等生成物规则由模块 12 定义。
- **依赖**：允许第三方库；外部依赖由 vcpkg 管理（manifest 为 `apps/age-engine/vcpkg.json`，复用已入库的 `apps/vcpkg` 子模块，toolchain 由 CMake preset 注入）。
  - 模块 01 的 PE 读取与 SHA-256 使用系统 C++ 工具链，不新增第三方依赖。
  - 模块 03 的解码用 Zydis 4.1.1（MIT，依赖 Zycore 1.5.2），通过 vcpkg manifest 解析为 build-time 依赖；`Zydis::Zydis` 只 **PRIVATE** 链接到构建期库 `age_engine_gen`，不链接 `age_engine_core` / `age-engine`，公开头不暴露 Zydis 类型。版本、许可证与上游/vcpkg 子模块来源记录在 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
  - 后续 shim 预期复用 SDL（与旧实现一致）；SDL 不属于本阶段 manifest。
- **目标**：
  - `age_engine_contracts` — 手写共享契约的 INTERFACE 库，暴露 `include/`（头文件只有这一处定义）。
  - `age_engine_core` — 内部共享核心静态库（`src/core/`、`src/loader/`、`src/memory/`、`src/threads/`、`src/win32-shim/` 的启动子集；命名空间 `age::engine` / `age::engine::mem`）；PUBLIC 链接 `age_engine_contracts`，消费者自动获得共享头。
  - `age_engine_gen` — 构建期/生成期静态库：模块 02 的 canonical ABI 数据/最小函数表/通用 ABI 推断与 lowering/entry ownership；模块 03 的解码/IR/唯一分析入口/CFG/flags/输出模型与唯一 writer/唯一 call plan resolver/唯一 `generate_function`（唯一 action pipeline：Action IR、P1/P4/P3/A1/P5/P6/P7、`PassManager`/`AnalysisStore`/`BarrierSpec`/`BarrierLedger`/`HelperCatalog`/`P7TerminalSet`、ActionLowerer、neutral flags plan、D15 中性值头 `generation_fallback.h`、唯一前端原生 `FrontendReport`/inventory）/共享生成校验/函数 extent；模块 06 的 EH recognition/metadata/SEH4/plans/emit plan；模块 05 的 `FramePlan` 构建期数据；以及函数发现入口。落点 `src/abi/`、`src/codegen/`、`src/analysis/`、`src/eh/`、`src/threads/frame_plan.cpp`。PUBLIC 链接 `age_engine_contracts` 并暴露 `src/` 内部头；PRIVATE 链接 `age_engine_core` 与 `Zydis::Zydis`（仅 03 解码），两者都不进 PUBLIC 接口/产品；**产品 target 不链接它**。
  - `age_engine_pass` — 仅 test/观测用的内部库（`src/codegen/m1a_observer.cpp`、`generation_observer.cpp`、`barrier_sidecar.cpp`）：前端原生 observation→coverage/ledger 的唯一转换、observed generation 胶水与 sidecar 序列化；只被测试/观测层链接；`age_engine_gen` 不依赖它，`age_engine_build` 与产品 target 不链接它。产品生成路径不经过这个库。
  - `age_engine_build` — 构建期粘合库（`src/build/product_function_binding.cpp`）：把 01 根、03 extent、02 ownership/manifest、03 统一分析与 `AbiFacts` 投影、02 generic ABI 推断绑定进一张 `FunctionTable`；PUBLIC 链接 `age_engine_gen`/`age_engine_core`，不链接 `age_engine_pass`，**产品 target 不链接它**。
  - `age-engine` — 产品入口可执行文件（`src/entry/`）；只链接 `age_engine_core`。
- **CLI 入口**：只提供 `--version` 与 `--help`；版本号取自 CMake `project(... VERSION ...)`。游戏/guest 运行逻辑不在入口实现。

## 生成函数 host 签名与生成约定（base 首参）

- 所有生成 guest 函数的 host 函数第一个参数都是 base（`std::uint8_t* base`），其后才是 `GuestAbi.params` 的 guest 参数（按 `GuestAbi.params` 的顺序）。base 是宿主指针，**不是** guest 参数/guest 值域的一部分，不进入 `GuestAbi`、guest 栈参数顺序、返回值或 cleanup。
- 生成函数体内不读取任何全局 base；内存读写 helper 统一为 `age::engine::mem::rd8(base, ea)`/`rd32(base, ea)`/`wr32(base, ea, value)`（`src/core/mem_helper.h`），没有 `g_base`/`set_base`。首参 base 一律为 mutable `std::uint8_t*`（写路径需要）；`rd8`/`rd32` 仍可接受 `const std::uint8_t*`，mutable base 隐式转换。
- base 由调用方（未来的 invoker/运行期函数表）持有并传入；调用方应把 base 缓存在局部/callee-saved 寄存器或等价位置并跨 guest 调用复用。在调用点每次从全局重新加载 base 只会把 load 从生成函数搬到调用方，不构成 load 消除。01 `EntryInvoker` 只在调用边界把 base 与 args 交给调用方提供的 entry 调用形状；它不是产品 invoker/函数表 runner，不构成函数发现，也不是 WinMain/PE entry/CRT/tmain 启动链。
- `generate_function` 的输入契约由 `GenerateInputs`（`src/codegen/function_codegen.h`）、entry 的 `GuestAbi` 与一次成功的 `FunctionAnalysis` 定义。任何超出支持面的 ABI/指令形态都 fail closed（拒绝并填 `Diagnostic`，不静默生成、不产半成品）；支持面由唯一 `analyze_function` 的 union 分类、入口共享 ABI 校验与共享 support predicate（P6 唯一支持门，`src/codegen/function_validation.{h,cpp}`）共同决定，不在 README 维护支持/不支持清单。
- cleanup/ret_imm 是 guest ABI/函数表元数据；host 签名仍接收 guest 参数，不凭空生成 guest 栈清理操作。
- 生成函数体：guest 值寄存器建模为函数内局部；callee-saved 保存/恢复为局部槽；仅物化被 CFG 消费的 flags；标签 + `goto`/`if (...)`，不做完整 SSA/phi 优化；直接 call 经 P4（消费唯一 `resolve_call_plans` 产生的不可变 `CallEmitPlan`）形成 `AbiCall`，guest 参数 push 与 `add esp` 清理只作元数据、不产生 host 代码。
- 具体支持面与剩余缺口见 `IMPLEMENTATION_STATUS.md` 与本地 `.tmp/age-engine/winmain-evidence/`（gitignored，非必需路径），不得把未支持形态写成已支持。

## 模块目录映射（01–12）

`src/core/` 是共享基础（命名空间、版本、公共工具）；`src/entry/` 是产品入口。其余按模块分目录，模块文档编号与目录的对应关系固定如下；目录在实现落地时创建，不预建空目录、不写占位实现。

| 模块 | 主题 | 目录 |
|---|---|---|
| 共享 | 手写共享契约（跨模块基础类型） | `include/age/contracts/` |
| 01 | 装载 / 模块 / 启动 | `src/loader/` |
| 02 | 函数发现 / ABI 签名 / 函数表 | `src/abi/` |
| 03 | 指令解码 / IR / 低层 C++ 生成 | `src/codegen/` |
| 04 | 地址空间 / arena / 堆 / 句柄 | `src/memory/` |
| 05 | 栈 / 线程 / TLS / PTD | `src/threads/` |
| 06 | C++ EH + SEH4 | `src/eh/` |
| 07 | 硬件异常 / translator 桥 | `src/fault/` |
| 08 | RTTI / exception_ptr | `src/rtti/` |
| 09 | FP / x87 / SSE / fenv | `src/fp/` |
| 10 | Win32 shim | `src/win32-shim/` |
| 11 | CRT / STL 运行时与 helper 替换 | `src/crt/` |
| 12 | 构建 / 生成管线与验证 | `tools/`（构建期生成/校验工具，不进运行期产品）+ `tests/`（探针/验证定义）+ 根 `CMakeLists.txt`/`CMakePresets.json` |

模块编号与主题的权威定义见设计目录的 `README.md`；本文只落目录命名口径。

### 手写共享契约（`include/age/contracts/`）

`include/age/contracts/` 是**手写**的跨模块共享契约，不是 12 的生成物；生成头只能引用这里的类型，不拥有或改写它们。每个头可独立 include，不提供汇总所有头的 god header。owner 归属：

| 头 | 内容 | owner / 模块归属 |
|---|---|---|
| `types.h` | `u8`–`u64`、`g32`、`guest_ea`、`guest_fn32`、`ModuleId`、`FnId`、`AbiId`、`RootOwnerId` | 值类型/身份为共享契约；ABI 术语与规则归 02 |
| `mode.h` | `Mode`、`PlatformTarget`、`CheckPolicy` | 12（构建/模式/检查策略） |
| `diagnostic.h` | `Diagnostic` | 12（统一诊断；跨模块不另建第二套） |
| `module.h` | `RootKind`、`ModuleFnDesc`、`ModuleScope` | 01（`ModuleFnDesc` 是 01→02 的根种子；02 只消费） |

`g32` 与 guest 地址/函数值均为 32 位，契约中不出现宿主指针或 64 位 guest 地址。`ModuleScope::includes` 的重载接受模块名或另一个 `ModuleScope`；以 `ModuleManifest` 为参数的包含判断由 01 提供。

契约探针 target 为每个契约头各编译一个独立翻译单元，因此任一头的 include 依赖缺失都会让构建失败；`age_engine_core` 通过 PUBLIC 链接获得同一 `include/` 路径。

### PE 读取 / 元数据抽取（模块 01）

`src/loader/pe_image.{h,cpp}` 与 `src/loader/sha256.{h,cpp}` 是模块 01 的落点，加入 `age_engine_core`（产品入口链接 `age_engine_core`；构建期库 `age_engine_gen` 通过 PRIVATE 链接复用，不链接任何运行期产品 target 之外的实现）。公共头只放在 `src/loader/`（内部构建期头，不进 `include/age/contracts/`）；命名空间 `age::engine::loader`。

- `load_pe_file(path, out, error)` 读文件并解析；`parse_pe_image(bytes, out, error)` 解析已读字节。两者都计算 SHA-256。`load_pe_file` 的 `path` 契约是 **UTF-8**（Windows 先转原生 wide path 再打开，POSIX 直接把 UTF-8 字节交给系统）。`out` 是只读模型 `PeImage`：path/bytes/sha256、PE 头字段、DataDirectory 事实（Export/Import/Resource/Security/BaseReloc/TLS/IAT）、节、导入槽、导出表。
- 校验口径：PE32（magic 0x10B）/x86（machine 0x14C）、MZ 与 PE 签名、`NumberOfRvaAndSizes` 不超过 optional header 实际可容纳目录数、optional header/节表/节 raw 与虚拟区间、入口 RVA 落在可执行且有 raw 数据的节（设计 §2.2）、导入描述符全零终止、thunk 表零终止、DLL/函数名可读且 NUL 终止、hint/name 可读、IAT 槽落在已映射节、重复槽 EA 拒绝、导入 descriptor 的 DLL 名（ASCII 大小写不敏感）重复即报错、导出名称/序号/RVA 合理；**非 forwarder 导出 RVA 也要求落在可执行且有 raw 数据的节（AGE/AGERC 均满足）；数据导出/非代码导出不支持**；坏输入返回 `false` 并带原因，不静默跳过。
- 导入：从 DataDirectory[1] 遍历 descriptor 到全零；`OriginalFirstThunk == 0` 合法（此时 FirstThunk 同时承担名字数组与槽位）；名字数组按 `OFT != 0 ? OFT : FT` 选择；按名字/序号 thunk 都产出 `ImportSlot`（`slot_rva`/`slot_ea = image_base + slot_rva`/`descriptor_index`/`dll_name`/`ImportKey`/`hint`/原 thunk 值等）。DataDirectory[12]（IAT）只记录，不作为导入槽真源。
- 导出：记录全部导出（名字 + 序号 + RVA；无名字的序号槽也记录），提供 `find_export_by_name`（区分大小写）与 `find_export_by_ordinal`。导出 RVA 落在导出目录范围内即 forwarder；遇到 forwarder 返回错误。
- TLS：本版不支持静态 TLS；遇到 DataDirectory[9] 非零直接拒绝。
- BaseReloc / DYNAMIC_BASE 只记录事实（`has_reloc`/`dynamic_base`），**不应用重定位**；`is_dll` 取自 Characteristics。
- 查询：`section_of_rva`、`rva_to_file_offset`（头区按 RVA=文件偏移）与导出查询。节的虚拟跨度按 `VirtualSize`，节内可读 raw 窗口为 `min(SizeOfRawData, VirtualSize)`：`raw_size > vsize` 的 raw padding 不作为镜像内容可寻址；`raw_size == 0` 的 BSS 节有虚拟跨度而没有文件字节；`vsize == 0` 的节不提供虚拟跨度（按设计 §3.2，不回退到 `SizeOfRawData`）。
- `product_load`（`src/loader/product_load.{h,cpp}`，在 `age_engine_core`）是产品镜像装载入口：`load_module(arena, path, module_id, owner, out, error)` 依次完成 PE 解析、根收集、固定基址映射；失败不改 `*out`、不留下已保留/提交的页；不解析 IAT/重定位，不执行入口/函数，不建函数表。
- 不做：完整 `ModuleManifest` 构造、根注册、pin/核对、启动表、IAT 用法判定/物化/写槽、解码、运行时 loader。

### 入口/导出根（模块 01）

`src/loader/module_roots.{h,cpp}` 是模块 01 的落点，加入 `age_engine_core`；命名空间 `age::engine::loader`。它消费已解析的 `PeImage`，产出一组共享的 `age::engine::ModuleFnDesc` 根描述符；不另造根类型，不填 ABI / `guest_fn32`。

- `collect_pe_roots(image, module_id, owner, out, error)`：EXE 的 PE entry → `RootKind::Entry`，DLL 的 PE entry → `RootKind::DllEntry`；每个 `PeImage.exports` 条目 → `RootKind::Export`（`ea = image_base + rva`，`export_name` 非拥有、指向 `PeImage.exports[i].name`，无名导出为 `nullptr`，`has_ordinal = true`）。entry 根 `export_name = nullptr`、`has_ordinal = false`、`ordinal = 0`。`ModuleId` 与 `RootOwnerId` 原样写入每条描述符。
- 无 entry 且无导出的 DLL（PE 解析接受的唯一无 entry 形态）不产生 entry 根；无 entry 的可执行文件、或有导出但无 entry 的模块被拒绝。
- 同一 EA 只保留一个根，按设计 01 §3.1 的优先级 `Entry > DllEntry > Export > ...` 选择（本模块只产出 Entry/DllEntry/Export 三类根，entry 根先于导出输出）；导出别名/同 RVA 时保留 `PeImage.exports` 顺序中的第一项。去重是通用的按 EA 去重，没有按导出或按 EA 的特例。
- 失败语义：任何不一致（含 `image_base + rva` 超出 32 位 guest 空间、forwarder、导出 RVA 为 0）返回 `false`、在 `*error` 写明原因，并让 `*out` 为空；不静默丢根、不产出部分根列表。
- `export_name` 生命周期：描述符只引用 `PeImage` 的内存，`PeImage`（含其 `exports`）必须比描述符活得久；调用方若先销毁 `PeImage` 再注册，必须自行复制名字。
- 不做：完整 `ModuleManifest`、`ModuleScope` 过滤、`ImportBinding`/`IatSlotPlan`/pin/启动表、`InitTable`/`AtexitTarget`/`OtherAddressTaken` 发现、ABI、函数表注册、映射与运行期模块表。

### 固定基址 PE 镜像映射（模块 01）

`src/loader/image_map.{h,cpp}` 与 `src/loader/pe_image.{h,cpp}` 同属模块 01，加入 `age_engine_core`（`age_engine_gen` 通过 PRIVATE 链接使用 04 `Arena`）；命名空间 `age::engine::loader`。

- `map_pe_image(arena, image, module, out, error)` 消费已由 01 PE 解析校验的 `PeImage`，在 04 `Arena` 中把镜像固定映射到 `image.image_base`：`Arena::reserveRegion`（`RegionKind::Image`、`fixed=true`、`fixedBase=ImageBase`、`size=SizeOfImage`、按 guest 页对齐）、`commit`（可写、新页清零）、拷贝 PE 头（`SizeOfHeaders`）与每节 `min(SizeOfRawData, VirtualSize)` raw 字节、按节属性应用页保护元数据（可执行/只读内容 `Prot::Read`，可写数据节 `Prot::ReadWrite`；头/间隙/尾部 `Read`）。BSS/尾部/间隙保持 `commit` 的零；PE 头、目录、节头原样保留（guest self-PE 扫描依赖）。
- 校验在触碰 `Arena` 之前完成：PE32/x86；`ImageBase` 非 0 且按 guest 页对齐；`SizeOfImage`/`SizeOfHeaders` 非 0；映射范围落在 04 用户窗口内；头字节在文件内且不超过 `SizeOfImage`；每节虚拟跨度在 `SizeOfImage` 内且不与 PE 头/其他节虚拟区间重叠；每个非空 raw 范围在文件内；映射 raw 取 `min(raw_size, vsize)`。任何校验失败返回 `false`、写出原因、`*out` 不变、不保留/提交任何页。
- 失败语义：固定基址 `reserveRegion` 失败即返回（不换基址、不重定位）；保留后若 `commit`/写/`protect` 失败，尽量 `releaseRegion` 归还范围，`release` 自身失败会在错误文本里记录（不假装成功）。成功后才写 `*out`（`base`/`size`/`module`）。`ImageMap` 不拥有范围、不持有 `Arena`、不暴露宿主指针（宿主侧验证用 `Arena::host(base)`），范围由调用方用 `Arena::releaseRegion(base)` 释放。
- 权限元数据记录在 04 页状态（`Arena::page`）；不设置 04 的 `image_code` 标志（`Arena` 不提供该置位接口）、不声称完成产品权限模型，也不扩 04 的用户态执行策略（宿主从不映射 arena 为可执行）。`Prot::Read` 只表示 guest 页状态，宿主仍可读。
- 不做：根/模块表注册、IAT 写槽/导入绑定、`.reloc` 解析或重定位（`has_reloc`/`dynamic_base` 仅作为事实保留，映射后字节保持文件原样）、pin、启动包装、线程、函数发现、12 生成管线集成、产品入口。
- 探针：`age_engine_image_map_probe`（夹具）与 `age_engine_image_map_real_probe`（真实 AGE，资产条件）；夹具覆盖 `raw_size > vsize` 的 raw padding 不映射与 `vsize > raw_size` 的零尾、BSS、导入槽保持文件原值、同基址二次映射返回 `RegionOverlap` 且不破坏首个映射。

### 入口调用底座（`EntryInvoker`，模块 01）

`src/loader/entry_invoker.{h,cpp}` 加入 `age_engine_core`，命名空间 `age::engine::startup`；它是 01 的纯入口调用底座，不是 WinMain/PE entry/CRT/tmain 启动链。

- API：`EntryCall{invoke(base, args), args}`、`EntryInvokeStatus`、`EntryInvokeResult{status, guest_return}`、`invoke_generated_entry(ctx, arena, entry)` 与 `EntryInvoker::invoke(...)`（同一实现）。`base` 是 arena 宿主指针，`args` 原样转发、不解释/不解引用。
- 执行路径：唯一复用 05 `threads::run_on_guest_stack`；不调用 `acquireMain`、不绑定/解绑、不创建 ctx/栈/TEB/TLS；不读 guest 栈、不算 `ret n`、不做 ABI 解释；失败不自动绑定，未绑定/坏 ctx/坏栈按状态 fail closed（非 `Ok` 时 `guest_return=0`）。
- 边界：typed entry adapter 归 03 生成/12 发布/02 提供 ABI，01 只消费；`EntryInvoker` 不是 WinMain、不是 PE entry、不是 CRT/tmain/WinMain 启动；真实 Entry/CRT/tmain/WinMain 链还需 01 的 LaunchEnv/PEB/模块表、ImportBinding/IAT、启动装配，以及 10/11/03/12 的工程前置。`HostInvariantFailure` 到产品宿主失败的映射留给 01 的启动装配/07/12。
- 测试：`age-engine-01-entry-invoker`（pure）；`tests/entry_invoker_fixture.{h,cpp}` 是 tracked 合成同形夹具，`tests/entry_invoker_adapter.{h,cpp}` 是 tests-only 3 参适配器，均不是 WinMain/AGE PE entry/生成物。

### canonical ABI 数据模型 / 最小函数表（模块 02）

`src/abi/abi_model.h` 与 `src/abi/function_table.{h,cpp}` 是模块 02 的落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::abi`。`AbiClass`、`RetKind`、`Reg`、`Location`、`GuestParam`、`ReturnDesc`、`Cleanup`、`GuestAbi`、`CodeRange`、`RangeRole`、`FnKind`、`FunctionEntry` 按设计 02 §4.1 的字段名/语义定义；`RangeRole`/`FnKind` 的取值与新增属于 02 设计变更。本模型不声明、也不伪造推断来源（`Confidence`/`ParamSource`/`Evidence`）、varargs/sret/独立 fastcall 标签字段（寄存器参数以普通 `params[i]` 的 `Location` 表示，没有单独的 fastcall 标签）、EH 窗口、host lowering/invoker、ABI 兼容集合等字段；实际可用取值以 `src/abi/abi_model.h` 与 02 具名测试为准。

- **调用方提供的 ABI**：`GuestAbi` 由调用方提供：可以是显式 ABI，也可以是从 `AbiFacts`/evidence 推断出的 ABI；`FunctionTable` 不关心来源、自身不推断。0 个参数、I32/EAX 返回、`this_unused`、cleanup/`ret_imm_bytes`、writes 均可表达。文本/名字只作诊断，不参与 ABI 选择。
- **纯映射**：`make_function_entry(desc, abi, ranges, fn_id, abi_id, out, error)` 把 `ModuleFnDesc` 的 ea/module/rva 与 root 字段原样带入，`guest_fn32 = ea`，kind = `GuestFunction`，`is_root = true`，`this_unused = abi.this_unused`。`exported` 定义为“该 root 描述符本身是 Export 根”（`root_kind == Export`），不按名字文本推断；入口根兼 PE 导出的边角留给 manifest/export 事实。纯 `make_function_entry` 的 `export_name` 是调用方非拥有指针（调用方负责名称存活）。
- **export_name 生命周期**：`ModuleFnDesc.export_name` 只保证注册调用期间有效；`FunctionTable::insert` 会把名字复制进表内稳定存储（`std::deque<std::string>`），表项的 `export_name` 指向该副本，不依赖 `PeImage` 活到表之后。
- **canonical ABI 作用域**：本构建只允许一个由 02 拥有的 canonical ABI 表；`FunctionTable` 是唯一 AbiId 分配者，03/10/11 只消费 02 给出的 `AbiId`/ABI，不各自建表。不拆独立 `AbiTable`；若将来需要多表，必须先提取共享 canonical 表/上下文，不能各自分配 AbiId。
- **最小确定性函数表**：`FunctionTable::insert` 按插入顺序分配 FnId（从 1 开始），按 AbiKey 结构相等首次出现顺序分配 AbiId（从 1 开始）。AbiKey 是结构比较，不是地址或哈希：包含 `arg_area_mode`、`params_count`、参数 `cls/size/is_this` 与完整 `Location`、返回 `kind/value_cls/regs`；不含 `ret.width_bits`（按设计 ret 键），比较完整 `Location`（含 `size`/`reg_hi`）是对设计键描述的保守扩展；`this_unused`/`this_loc`/cleanup/writes/`name_hint` 不进 AbiId。表内 `canonical_abis_` 只是私有的形状缓存（保存该 key 首次出现的完整 `GuestAbi`），per-target 字段不因此成为 canonical，也不对外暴露。重复 `guest_fn32`/EA 或非法输入返回 false 且不改变表；`find_by_fn32`/`find_by_ea` 精确查找，miss 返回 `nullptr`。
- **校验**：root EA 非 0；至少一个 `CodeRange`，且每个 range 非空、属于同一模块、role 为 `NormalBody`；入口 EA 必须是一个 `NormalBody` range 的起点；`params_count == params.size()` 且 `params[i].index == i`。`rva` 原样带入；`ea == fixed base + rva` 的核对需要 01/12 的模块表，不属于本模块。
- **模块边界（本模块不做）**：`register_module_functions` 根注册、函数发现/extent 恢复、ABI 自动推断（见下节）、调用点解析、合成 `guest_fn32`、Invoker、运行期派发/EH/varargs/sret/fastcall 识别、跨模块 shim/CRT。`FunctionTable` 是构建期内存数据表，不是运行期注册/派发路径。`FunctionEntry.name_hint`、多值 `RangeRole`、仅存 AbiKey 形状的 canonical 存储等不在此模型提供；`FnId == 0` 是 02 实现约定（设计未定义 FnId 哨兵），`AbiId == 0` 是设计的 unknown 哨兵。

### 从 `AbiFacts`/evidence 推断 ABI（模块 02；generic）

`src/abi/abi_inference.{h,cpp}` 是模块 02 的落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::abi`。对外面是通用的“evidence + data policy → `GuestAbi`”推断，不重解码、不做函数发现/CFG/代码生成，也不建函数表项：

- `infer_guest_abi(evidence, policy, out, error)`：消费 `AbiEvidence` 与 `AbiInferencePolicy`（check 列表 + `ReturnDesc` + `EcxRole` 数据）。policy 由数据组成，没有 scope/ABI 名/函数 EA/字节串选择器。
- `make_shared_cfg_abi_policy(ecx_role)`：共享 EBP 帧 CFG 路径的 policy。它只声明通用接口不变量：已知 EBP 帧、由调用方提供的 ECX 角色（不参数/寄存器参数/this 元数据）、32 位栈参读、无 address-taken 参数、无 tail-jump return、`exit_writes` 含 EAX（I32/EAX 返回合同）、EBX/ESI/EDI 集合中的保存恢复。栈参数按真实 EBP 位移（相对 arg0）保留洞，`stack_arg_bytes = max_read_end - arg0_offset`；非 0 `ret_imm` 与栈跨度交叉校验；`Cleanup` owner（`ret_imm == 0` → Caller，否则 Callee）、`normal_ret_count`/`unique_ret` 从 evidence 推导；`writes` 复制 `exit_writes`。
- `abi_evidence_from_facts(facts)`：从统一投影的 `AbiFacts` 纯结构映射出 `AbiEvidence`（不搬 `call_sites` 等非 ABI 事实；不把 `call_sites[].caller_saved_writes` 并进 `exit_writes`）。
- `infer_generic_abi_from_facts(facts, function_ea, ecx_role, out, diagnostic)`：产品绑定使用的 generic facts adapter：`abi_evidence_from_facts` → `infer_guest_abi(..., make_shared_cfg_abi_policy(ecx_role), ...)`；没有 scope/EA/name/byte 选择器，不碰 `FunctionTable`。
- 输出 ABI 是 body-only inferred（不是调用点确认的原型）：`ArgAreaMode::Direct`、栈参数为 I32/size 4、返回 I32/`{EAX}`/32、`this` 角色信息只在 policy/元数据中；失败的诊断是共享 `Diagnostic`（`phase="analyze"`、`code="gen.abi_missing"`、`fn_ea`），失败不修改 `*out`，成功不修改 `*diagnostic`。
- 02 推断与 03 生成的支持面相互独立：推断能产出某个 ABI 不等于生成器支持该 ABI；生成侧只接受入口共享校验（`generation_entry`/`function_validation`）与 P6 support predicate 认可的 ABI/指令形态，其余 fail closed（具体支持面与缺口见 `IMPLEMENTATION_STATUS.md` 与本地任务台账）。
- 详细夹具/证据与读数在本地任务台账（不入库），不在 README 复述。

### 唯一分析/生成路径（03）

`src/codegen/` 是模块 03 的 build-time 解码/IR/分析/生成落点，编译进 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::codegen`。公开头（`src/codegen/*.h`）不 include / 暴露任何 Zydis 类型；只有 `decode.cpp` include Zydis 头文件。唯一主路径是：

```text
PE bytes / FunctionTable / FunctionExtent / 调用方 ABI
        │
        ▼
analyze_function（唯一识别器：decode → build_cfg → 一次 union 分类 → 一次数据流）
        │   FunctionAnalysis{cfg, insns, facts}
        ├─ abi_facts_from_analysis（纯投影）→ AbiFacts（02 DTO）
        │   02 generic ABI 推断 / product binding
        │   唯一 resolve_call_plans（读 FunctionTable/target ABI）→ CallEmitPlan
        ▼
generate_function（唯一生成入口）
  共享入口检查 generation_entry → PlanBundle / FunctionValidationInputs /
  FunctionLoweringBinding / PolicySnapshot / HelperCatalog / P7TerminalSet
  → 一个 PassManager：P1 → P4 → P3 → A1 → P5 → P6 → P7（ActionLowerer）
  → 唯一 out::write_function
        ▼
LeafCodegenResult{symbol, declaration, definition}
```

- **唯一识别入口 `analyze_function`**（`src/codegen/validator.{h,cpp}`）：输入 guest 字节、`function_ea` 与可选窗口（`FunctionAnalysisOptions`：正常 range / 排除 range），一次 decode/CFG/union 分类/数据流；产物 `FunctionAnalysis{cfg, insns, facts}`，`FunctionFacts` 是 canonical 事实（entry live-in、exit writes、return defs、stack arg reads、local slots、memory read/write、saved/restored、normal returns、branches、CFG 块、arg address taken、flags、`call_sites`、`frame_local_aliases`、`return_outputs`、`eh_region`、`frame_accesses`、`lea_facts`、`segment_accesses`、`prologue_setup_writes`、逐指令 definedness facts）。`validate_instruction` 是同一 union 分类表的兼容包装，不是第二张表。
- **02 投影**（`src/codegen/analysis_projection.{h,cpp}`）：`abi_facts_from_analysis` 是纯、总函数，投影结果的 `scope` 为 `UnifiedFunction`；不 decode、不重跑 dataflow、不失败、不改输入；`analysis_matches_entry` 是 entry/analysis 窗口身份检查。`AbiFactsScope` 只有 `Unanalyzed`/`UnifiedFunction`（provenance）。
- **共享校验**：`generation_entry.{h,cpp}` 提供唯一入口检查（`check_generation_entry`：out null → entry ABI identity/lowering → caller ABI → identity/window；`merge_generation_validation`：合并不可关闭的 generic 规则）；`generation_validation.{h,cpp}` 的 `validate_generation_inputs` 是唯一 whole-function/逐指令 definedness 检查，由 P5 调用一次；对 plan 中寄存器实参的校验由 P5 消费 A1 发布的 `ActionAvailability` 完成，`validate_generation_inputs` 自身不承载 call plan 实参校验；`function_validation.{h,cpp}` 是唯一共享校验实现（call plan/FramePlan/EhEmitPlan 完整性、唯一 emitter-support predicate、诊断映射），P3/P4/P5/P6 调用同一实现，不在入口/生成器里重写。`validate_generation_inputs` 只读 `FunctionAnalysis`（不 decode/重建 CFG/重跑数据流），按固定顺序检查 whole-function 约束（canonical `exit_writes`）、`return_defs` 是否含 EAX、逐指令 flags/local/GPR definedness 与 restore 后使用；`codegen_writes_from_facts = exit_writes ∪ call_sites[].caller_saved_writes ∪ prologue_setup_writes` 只是生成侧派生视图，不回写 `AbiFacts`/`entry.abi`。generic whole-function/return-defs/allowed live-in 规则无条件执行，driver 只能追加约束，不能关闭。
- **调用计划**（`src/codegen/call_plan.h`、`call_plan_resolver.{h,cpp}`）：`CallEmitPlan`/`CallArgSource` 是中性 plan 类型；`resolve_call_plans` 是唯一读取 `FunctionTable` 与 target `GuestAbi` 的组件，只遍历 `analysis.facts.call_sites`，按 call site 解析 target、校验 target ABI 与 cleanup/ret_imm、lowering，并把相邻 push 参数映射成 plan，产出不可变 `CallEmitPlan`。P4 只消费该 plan 并调用唯一 `validate_call_plans`，不读 `FunctionTable`/target ABI/`FunctionEntry`，也不调用 resolver（不透明 call 保留为未解析节点，由 P6 support gate fail closed）。不 decode、不建 emitter/AST。
- **Action IR / pass pipeline**（`action_ir.{h,cpp}`、`action_extract.*`、`action_analysis.*`、`action_lowering_flags.*`、`action_lowering_inputs.*`、`action_call_resolution.*`、`action_plan_binding.*`、`action_effect_validation.*`、`action_helper_selection.*`、`action_lowering.*`、`action_lowering_binding.*`、`action_cpp_lowering.*`、`flags_plan.{h,cpp}`、`analysis_store.*`、`barrier_ledger.*`、`helper_catalog.*`、`module_data_ir.*`、`pass_pipeline.*`、`pass_types.h`）：一个 `PassManager` 按固定顺序跑 `P1 MachineToAction → P4 CallResolution → P3 PlanBinding → A1 ActionAnalyses → P5 EffectValidation → P6 HelperSelection → P7 CppLowering`；每个 pass 只读 manager 构造的 `PassView`，只通过 analysis/IR/data 三类显式通道通信，没有全局/静态缓存或第二 analyzer。A1 的 `ValidationInputs` 需求为可选（缺省时发布无 caller ABI allowance 的 availability），P5 的 `ValidationInputs` 需求为必需；A1 发布 `ActionAvailability`（投影 F1 source-EA facts，并携带 validation 输入存在时的已合并 caller ABI allowance；caller ABI 作为其 stamp 依赖），P5 是它的产品消费者，P7 不读取它；caller ABI 的 this/Reg/stack 摘要与 frame facts 仅作曝光，不驱动 P5 的形状检查。P1 对 `analyze_function` 已接受的所有形态做 total 提取（typed Action 或带 effect/原因的 `Opaque`），不因 emitter 不支持而提前失败；支持/能力失败留在 P6。`AnalysisStore`、`BarrierSpec`/`BarrierLedger`、`HelperCatalog`、`P7TerminalSet` 各只有一份实例/定义；A1 发布 `ActionLoweringFlags`（`AnalysisId=4`），P6 发布 `ActionLoweringPlan`（`AnalysisId=5`），P7 只消费这两项、`FunctionLoweringBinding`（含 `abi_ret_imm_bytes`）与 frozen terminal set，不读 Machine/plans/GuestAbi/FunctionTable、不重算 flags、不重选 helper。`flags_plan.{h,cpp}` 是唯一 flags plan（`CfgFlagsPlan`/`analyze_cfg_flags`）；`action_lowering_flags.cpp` 是唯一投影/调用点；没有第二份 flags 数据流。屏障账本、覆盖 sidecar 与前端诊断的稳定契约见下节。
- **唯一生成入口**（`src/codegen/function_codegen.{h,cpp}`）：`generate_function(entry, analysis, GenerateInputs, out, diagnostic)`；`GenerateInputs{calls, frame_plan, eh_emit_plan, validation, fallback_policy}`（`fallback_policy` 默认空=`FailClosed`）。共享入口检查之后由单个 `PassManager` 按顺序执行上述 pass，最后由唯一 `out::write_function` 渲染；不重解码、不查 `FunctionTable`/scope/name、不重实现共享校验、不读 raw/旧 emitter。失败原子：`*out` 不变、填 `Diagnostic`；成功 `*out` 替换、`*diagnostic` 不变。首个 manager 失败映射为唯一产品 `Diagnostic`；P6/P7 防御性失败缺 mnemonic 时按 `insn_ea` 从 `analysis.insns` 补齐。
- **唯一 lowerer（P7/ActionLowerer）**（`action_cpp_lowering.{h,cpp}`、`action_lowering.{h,cpp}`）：`ActionLowerer` 只消费 ActionProgram、`ActionLoweringFlags`、`ActionLoweringPlan`、`FunctionLoweringBinding` 与 `P7TerminalSet`，构造 `out::Function`；不带指令/EA/函数名分支，不拼文本，不重选 helper。
- **唯一输出模型/writer**（`src/codegen/out_model.h`、`out_builder.{h,cpp}`、`out_writer.{h,cpp}`）：`out` 只是 C++ 语法模型（声明/语句/表达式/函数/注释），`out_writer` 是唯一格式化实现；P7 构造 `out::Function` 后由 writer 渲染。失败时不产半成品。helper 上下文白名单：读用 `MemRd32`/`MemRd8` 表达式，32-bit general store 用 `HelperCallStmt{MemWr32}`（写 `age::engine::mem::wr32(arg0, arg1, arg2)`）；其余 helper/语句上下文 fail closed。
- **共享身份/范围**（`function_identity.{h,cpp}`、`function_extent.{h,cpp}`、`frame_access_bridge.{h,cpp}`、`result.{h,cpp}`、`operand_shape.{h,cpp}`、`emit_util.h`、`decode.{h,cpp}`、`ir.{h,cpp}`、`cfg.{h,cpp}`）：生成符号统一为 `age::engine::generated::lift_fn_<module_id>_<ea8hex>`；`recover_function_extent` 供 02/06/探针共用；`decode`/`build_cfg`/`validate_instruction` 是 01/02/06/产品绑定共享层，不随任何探针删除。
- **失败/诊断口径**：共享 `age/contracts/diagnostic.h`；分析/生成阶段用 `gen.decode_error`/`gen.op_unclassified`/`gen.form_unsupported`/`gen.esp_unsupported`/`gen.undef_value_use`/`gen.abi_missing`/`gen.layout_mismatch`/`gen.call_plan_missing`/`gen.call_plan_mismatch`/`gen.frame_plan_missing`/`gen.frame_plan_mismatch`/`gen.eh_emit_plan_missing`/`gen.eh_emit_plan_mismatch` 等通用词汇（`phase="analyze"`/`"emit"`），失败不静默、不产出半成品。
- **唯一主路径约束**：不要重新引入第二 analyzer/generator/emitter、第二输出 writer 或第二产品 driver；没有 `CfgEmitter`/`cfg_emitter.{h,cpp}` 或旧 per-instruction emitter 路径（已删除，不得重新引入）。任何指令/ABI 能力缺口都必须在唯一 analyzer/generator/pass pipeline 上补，并先更新能力台账（`.tmp/age-engine/winmain-evidence/capability-ledger.md`）。当前支持/不支持与剩余工作不进本 README；见 `IMPLEMENTATION_STATUS.md` 与本地台账。测试名 `age-engine-03-cfg-emitter-characterization`、`age-engine-03-cfg-emitter-output-patterns`、`age-engine-v3-cfg-codegen`、`age-engine-v3-cfg-sar` 是保留的 CTest 名，内容已走唯一 action pipeline 的输出/source-shape 回归，不再对应旧 emitter 实现。

### 屏障账本 / 覆盖报告 / 前端诊断（03 诊断面）

覆盖率按各屏障**输入域的处置**定义，不是 root 生成成功数。该诊断面只读取唯一 analyzer/generator/pass pipeline 的同一实现，不新增第二 analyzer、分类器、窗口规则、CFG/dataflow、ABI 推断、生成器、emitter、lowerer 或 writer；产品生成路径不依赖 observer/sidecar。

- **单一屏障规范与账本**：`BarrierSpec`（`barrier_ledger.{h,cpp}`）是 B0–B7 的唯一规范表，声明各屏障的 domain/domain mode、pass group、owner、root/inventory/output batch、允许的 drop/gap 与 terminal；`BarrierLedger` 只有一份，ledger/observer/sidecar 的 mode、batch、manager-unaccounted、N/A 与白名单均从该表派生，不维护第二份名单。屏障义务：B0 指令/代码候选→函数归属，B1 函数→机器 IR/CFG，B2 机器→Action，B3 Primitive→Composite，B4 CallSite/计划绑定，B5 Action→helper/输出，B6 out→C++ 文本，B7 模块数据/Import 数据对象。没有对应产品 pass/数据对象的屏障（例如 B3 的 Composite pass、B7 的 ModuleData 数据对象）以 `NotApplicable`/`NotEnumerated` 加机器可见 reason 表达，不伪造 Full/0；B6 的节点域与文本范围由唯一 `out::write_function` 的 optional trace（结构路径，不是 pre-order 序号）观测。
- **每项恰一处置**：每个屏障输入项必须落入 `Transformed`/`Replaced`、`Preserved`/`Forwarded`、`ExplicitDrop`、`KnownGap`/`Deferred`、`Unaccounted` 之一。`covered = transformed + preserved + explicit_drop`；`accounted = covered + known_gap`；`KnownGap` 不计 covered，`Unaccounted` 不计 covered/accounted。`ExplicitDrop` 必须有具名 pass/policy、原因、来源、证据、effect proof 与 lifetime；`KnownGap` 必须有 recorder/owner/reason/target_slice/deferred_plan/fallback/product_behavior/effect proof；`Unaccounted` 由 manager/owner 按声明域计算，pass 或前端 inventory 不得自报。失败/早失败 pass 通过 `PassExecution.declared_domain`/`uncommitted_items` 保留声明域与未提交项；它们只作观测、不计入 committed 的 covered/accounted。屏障是账本/观测义务，不是层间完成闸门；产品 gate 对未安全处理的 effectful 节点仍 fail closed。
- **两类报告与命令面**：旧 `out/coverage/closure-coverage.json` 仍是 root 首失败/最终生成的辅助投影（旧 schema、8 个桶、root 顺序、退出码与旧 CTest 名保持）；逐屏障主报告是旧 `--json` 的固定 sibling `out/coverage/closure-barrier-coverage.json`（schema `age-engine-barrier-coverage/1`，稳定排序，无绝对路径/时间/指针）。sidecar 结构/写盘失败按 harness exit 3 处理且不替换旧 JSON；`KnownGap`/`ExplicitDrop`/`Unaccounted` 是诊断，不是 coverage-real 失败；覆盖率测量不作门禁。测试入口 `age-engine-03-coverage-selftest`（pure）与 `age-engine-03-coverage-real`（asset-gated）保持原名/参数/exit 语义并校验 sidecar；`age-engine-03-barrier-coverage`（pure）校验 barrier sidecar schema、owner batch、B6 trace/TextRange、失败域与 D15 policy 合同。不 pin 计数/覆盖率/真实 EA。
- **D15 fallback 值合同**：`generation_fallback.h` 是 `GapFallback`/`ProductBehavior`/`GenerationOutcome`/`KnownGapFallbackMarker`/`EffectProof` 的唯一中性定义；`GenerationFallbackPolicy`（`pass_types.h`）是 `GenerateInputs` 的 additive 只读输入（默认空=`FailClosed`，匹配键固定为 `(reason, owner, target_slice, policy_id)`）。P6 读取/记录 KnownGap 与 proof，policy id/revision 进入 P6 plan stamp；P7 保留现有 `PolicySnapshot` 读取/stamp，但不读 fallback rule、不重选、不生成终止。clean 成功只返回 `Generated` 且不设 marker；`FailClosed`/`Unsupported` 显式失败且不产 stub/结果；产品合同不生成 Abort/Trap 终止输出：显式 Abort/Trap rule 按显式失败处理，不设 marker、不产第 9 桶；`GeneratedWithKnownGapFallback`/marker 与旧 JSON 第 9 桶只能来自显式终止输出路径，clean `generated` 不得混入；不得用 `std::abort`/`std::terminate`/`__builtin_trap`/通用 `HostCallStmt` 替代。
- **D6 前端 inventory（只读诊断）**：唯一前端 `validator.{h,cpp}` 提供原生中性类型 `FrontendStage`/`FrontendReport`/`FrontendInventoryInput`/`FrontendInventoryResult`/`FrontendCandidateObservation`/`FrontendDiagnostic`，由唯一 `analyze_function` 的 additive report 出口与同 TU 的 `run_frontend_inventory` 产生；不 include/引用 coverage/ledger/pass/action 类型。Inventory 复用同一 `decode_instruction`、同一 union classifier、同一窗口规范化 helper 与同一函数形成规则，非 fail-fast 扫描全部候选；它是只读诊断，不调用 `build_cfg`/`recognize_function_structure`/dataflow/ABI/call plan/codegen，不构造 `FunctionAnalysis`/`ActionProgram`，不馈入 `generate_function`，不成为第二 analyzer/分类表/窗口规则。B1 的机器候选（`MachineCandidate`）与 CFG/IR 成员（`CfgIrMember`/`MachineIrMember`/`FunctionObligation`）分离：只有 observer 在 F1 的 `analyze_ok && cfg_completed && has_reachable_evidence` 成功证据下装配成员；失败/无证据不产成员，unreachable 不进入 CFG/IR 覆盖。`age_engine_pass` 的 observer 是唯一把原生 observation + F1 report 转成 coverage 的装配点，经唯一 `FrontendInventoryBatch`/`commit_frontend_inventory_batch` owner batch 提交到同一 `BarrierLedger`；declared 缺失/unresolved 由 owner 计算 `Unaccounted`；对已 inventory 的 root 用 fresh ledger + root batch skip（skip-only，不新增 retire/replace API，不删除/改写旧 entry）。产品源不调用 inventory/observer，旧 JSON/旧 CTest 名不变。

### 内存 / arena（04）

`src/memory/arena.{h,cpp}` 是模块 04 的落点，已加入 `age_engine_core`（显式源列表）：4 GiB 对齐的 4 GiB 宿主预留、guest 4 KiB 页状态/保护/标志、区域分配（reserve/release/regionOf）与 `commit`/`decommit`/`protect`/`page` 基础。arena base 在启动时由平台空闲区候选搜索选出（macOS 用 `mach_vm_region` 枚举 + `mmap` 校验；Windows 用 `VirtualAlloc2` 优先并回退 `VirtualAlloc` 候选），**不写死固定基址**；宿主页粒度按系统查询，不硬编码。宿主保护按宿主页粗化：同一宿主页内只有**已提交** guest 页的保护一致时才施加真实宿主保护，未提交页不参与（避免只读已提交页因邻页未提交被放宽为 RW）；已提交页保护混配时宿主页保持 RW。Full 仍按 guest 4 KiB 页状态做显式检查；Stage0 接受这层宿主页粗化。探针会打印最终 base、对齐、宿主页大小与页状态读数；最终数值不是业务断言。

`reserveValueRange` / `validateValueRange` 的接口与不重叠约束已在 Arena 头文件中预留，但行为实现不属于 arena 基础；`reserveStack`、VA 管理器、堆、句柄表、`mem::` 访存 helper、fault 分类不在 arena 基础。为 VA 管理器增加了只读 `Arena::snapshotRegion(ea, Region*)`（在 Arena 锁内拷贝 region；`regionOf` 既有语义不变）。

- **最小访存 helper（模块 04）**：`src/core/mem_helper.h` 提供 unchecked base-first `rd8(base, ea)`/`rd32(base, ea)`（`const std::uint8_t* base`）与 `wr32(base, ea, value)`（`std::uint8_t* base`；`host(base, ea)` 有 const/mutable 重载；`std::memcpy`，未对齐也不触发宿主 UB）；**没有 `g_base`/`set_base` 全局**。guest 32 位 EA 在 helper 内加调用方提供的 arena base，不以宿主指针进入 guest 值域。base 由调用方缓存并传入（写路径必须 mutable）；尚无产品 invoker/函数表携带 base（未来必须显式携带）。这是访存 helper 的最小集合：无 checked/Full 重载、无页状态/保护检查、无 fault site/FaultRecord/07 桥、无 8/16 位写/块/volatile/原子 helper；不新建第二套页表/Arena。由唯一 action pipeline 生成的 host 例程与相关探针消费；产品仍只链 core。

### 虚拟地址管理（`va_manager`，模块 04）

`src/memory/va_manager.{h,cpp}` 是模块 04 的落点，已加入 `age_engine_core`（显式源列表）；命名空间 `age::engine::mem`。`VaManager` 持有 `Arena&`（不拥有 Arena，不可拷贝/移动），管理 VirtualAlloc 系的**保留记录**（allocation base / 64 KiB 取整 size）与 64 KiB 粒度规则；页状态、提交/退回/保护、区域存储与释放仍全部经现有 `Arena`，**不建第二套页表**。为 VA 管理器增补了只读 API `Arena::snapshotRegion(ea, Region*)`（在 Arena 锁内查询并拷贝，`regionOf` 的既有诊断指针语义不变）；VaManager 用它替代跨锁保留 `regionOf` 裸指针。query 按设计 4 GiB 用户窗口与 Arena 页状态报告：`[0,0x10000)` 的 null/low 页永不映射，作为 Free gap 成功返回（4K 对齐 `base_address`、`allocation_base=0`、`type=None`），只有系统窗（`≥0x80000000`）返回 `SystemWindow`；`ArenaConfig` 若收窄用户子域，实际 reserve/commit 仍由 Arena 强制，但 Arena 未暴露有效 user window 供 query 分类。

- **reserve**：`size` 向上取整到 64 KiB，0 失败；`has_hint=false` 由管理器/Arena 选址（`top_down` 仅是摆放偏好，不承诺地址）；`has_hint=true` 必须精确等于 hint，未 64 KiB 对齐、越出用户域、与已有 Arena 区域/值域/VA 分配冲突均失败，**不静默搬家**。地址与长度用 64 位计算，不回绕；空/0、`size` 溢出、4 GiB 用户域装不下均返回 typed 错误且不留半保留。
- **commit**：只提交**一个**由本管理器保留的范围内的页；地址/长度按 4 KiB 页取整。新页由 Arena 清零，已提交页内容保持（重复 commit 只更新保护）；未保留、跨保留、非 VA 区域（如镜像）失败且不改页状态。`commit` 不隐式 reserve（无 hint 的 MEM_COMMIT 组合留给 10 的 shim 按 Win32 合同组合；本模块不提供合并路径）。
- **decommit**：按 4 KiB 页边界退回为 Reserved + NoAccess，不释放保留记录；跨保留/非本管理器保留区失败。
- **release**：只释放整个保留：`base` 必须等于 allocation base 且 `size==0`；非基址、跨区、空闲区、非 VA 区域失败。成功时管理器记录与 Arena 区域/页状态同步清掉；Arena 平台失败时沿用 Arena 契约（可能已部分释放、保留 region 记录，本管理器也保留记录），不假装成功。
- **protect**：作用于**已提交** guest 4 KiB 页（可跨页/跨 Arena 区域，例如镜像已提交页）；范围内有未提交或空闲页即失败，`old_out` 仅在成功时写出；`Prot` 由 Arena 归一化，执行位只是 guest 记账，宿主从不把 arena 映射为可执行；保护变化反映在 query。
- **query**：返回核心 typed 结构 `VaQueryInfo`（不发 Win32 `MEMORY_BASIC_INFORMATION` 布局）：4 KiB 对齐的 `base_address`、`allocation_base`、`region_size`（同一 allocation 内连续且 state/protect/type 相同的页段）、`PageState`、`Prot`、`VaType`（`None`/`Private`/`Image`）。free/gap 是成功结果（`state=Free`、`allocation_base=0`、`type=None`），包括 null/low 页范围 `[0,0x10000)`（这些页永不映射，按 4K 对齐 `base_address` 报 Free gap）；系统窗（`≥0x80000000`）返回 `SystemWindow`，不是静默 0 成功；`ArenaConfig` 收窄子域的窗口分类未反映（Arena 无 accessor）。查询不返回宿主指针。
- **错误/并发**：核心定义 `VaError` typed 错误并通过 `VaResult`/`VaQueryResult` 返回；调用 Arena 失败时 `source_code` 保留原始 Arena 错误，不定义 Win32 LastError/返回码表（10 的映射）。Arena 初始化前调用返回 `NotInitialized`；不抛宿主异常越过 API。所有公开方法由内部 mutex 串行化，持锁调用 Arena；锁序固定为 `VaManager::mutex_` → Arena 内部锁，Arena 不回回调 `VaManager`（无锁内回调）；未做多线程压力验证。
- **不做**：Win32 `VirtualAlloc/VirtualFree/VirtualProtect/VirtualQuery` API 名称、flag 解析、`MEM_TOP_DOWN` 常量与 LastError、10 shim、值域行为（Arena 只保留声明，不伪造 ValueRange 表/检查）、堆/句柄表、`mem::` helper、fault 分类、栈/TEB、产品入口、pin/manifest/资产校验、Stage0/Full 决策。

### 模块 05 / 06 / 10（落点与测试入口）

- **05（`src/threads/`）**：栈描述、guest 线程上下文（TEB/TLS/FLS）、host stack switch（平台汇编 stub + 显式 Unsupported 回退）、guest 栈运行入口、线程管理/等待，以及构建期 `FramePlan` 数据（`frame_plan.cpp`）。探针 target：`age_engine_stack_region_probe`、`age_engine_guest_thread_ctx_probe`、`age_engine_tls_fls_data_probe`、`age_engine_host_stack_switch_probe`、`age_engine_thread_manager_probe`、`age_engine_main_thread_probe`、`age_engine_thread_wait_probe`、`age_engine_frame_plan_probe`；对应 CTest：`age-engine-05-stack-region`、`age-engine-05-teb-context`、`age-engine-05-tls-fls-data`、`age-engine-05-host-stack-switch`、`age-engine-05-run-on-guest-stack`、`age-engine-05-frameplan-fixed-ebp`、`age-engine-05-thread-manager`、`age-engine-05-main-thread`、`age-engine-05-thread-wait`（其中 `age-engine-05-run-on-guest-stack` 使用 tracked fixture `tests/run_on_guest_stack_fixture.{h,cpp}`，无构建期生成源）。
- **06（`src/eh/`）**：C++ EH/SEH4 的识别、元数据、SEH4 scope、窗口候选、plan 与 emit-plan 数据；合成夹具走纯档，真实 AGE 分支走资产门。测试目标/CTest：`age-engine-06-eh-plans`、`age-engine-06-eh-plans-code`、`age-engine-06-eh-emit-plan`（pure），以及 `age-engine-06-eh-recognition`、`age-engine-06-eh-metadata`、`age-engine-06-seh4-scopes`、`age-engine-06-eh-windows`、`age-engine-06-eh-plans-real`、`age-engine-06-eh-plans-code-real`、`age-engine-06-eh-emit-plan-real`（asset-gated）。
- **10（`src/win32-shim/`）**：启动子集的 guest 内存/时间服务、shim 运行时与 kernel32 startup catalog/wrapper；测试 `age-engine-10-shim-catalog`、`age-engine-10-kernel32-startup`（纯档，合成 Arena/05 ctx/固定时间）。10 只覆盖该启动子集/catalog/wrapper，不含 01 LaunchEnv/PEB/模块表/IAT、05 TlsFlsService、11 CRT route/helper、06/07/09 运行期服务，也不构成真实启动链。

### CRT route 数据/校验（`crt_route`，模块 11）

`src/crt/crt_route.{h,cpp}` 是模块 11 的 CRT route 数据/校验落点（命名空间 `age::engine::crt`）；它只以纯数据/校验形式存在，不加入产品库/产品 target，也不是 helper、CRT 运行时或真实启动。

- `CrtRoute` 为五值 `{Translate, Replace, Forward, Shim, Abort}`；`CrtEntry`/`CrtManifest`/`CrtResolvedTable` 保留 owner、`stage0`、`stage0_host`（Stage 0 与完整集 host 入口不同时的机读字段）、`CrtAbi` 等字段；`StartupSubset`（内置 `startup_crt_manifest()` 的 coverage）不是完整 11 manifest：未声明的 02 入口在 `resolve_crt_table` 下以 `crt_manifest_incomplete` fail closed，不默认 T；只有显式 `CompleteRouteTable` 才允许按 11 设计物化默认 T。
- 占位数据边界：内置 R 条目的 `abi_id`/host 元数据是替换 canonical ABI/HostTypeSpec 前的合成占位，必须以 `abi_id_placeholder`/`host_metadata_placeholder` 标记；由 02/12/06/09 替换，不得当作最终值。`CrtEntry.entry_view`、`CrtCallRequirement`/`CrtCallOverride`、`CrtResolvedTable.overrides`、运行期 EA→route 查找 API 不属于该数据/校验模块；`_memmove` 只有符号级 route reservation（精确 EA 由 02 提供）。
- 校验是构建期纯数据校验：manifest 字段/枚举/owner/stage0/ABI/变参/取址/PTD/heap、route 冲突、resolved 排序与失败原子性；不做 guest 执行、不生成 CRT、不做 call-site ABI/可达性/helper shape scanner/import catalog 的完整构建期校验（归 02/03/12）。
- 测试：`age-engine-11-crt-route`（pure，`age_engine_11_crt_route_probe`）。

### 构建期生成器与测试工具（12）

- **唯一保留的构建期生成器工具**：`tools/direct_call_probe_generator.cpp` → 可执行 target `age_engine_03_direct_call_probe_gen`（链接 `age_engine_gen`，不是 CTest）。它使用**合成夹具**（不是 AGE.EXE，无真实 AGE 字节/pin/函数发现）：手建 `FunctionEntry`/`GuestAbi` 与 02 `FunctionTable`，走统一 `analyze_function` → `resolve_call_plans` → `generate_function`，只把 `direct_call_leaf.{h,cpp}` 写到 `out/gen/direct_call`（不入库）。CMake 的 `add_custom_command` + target `age_engine_03_direct_call_probe_gen_files` 显式依赖生成器；`age_engine_03_direct_call_run_probe` 编译/链接该生成物并调用生成的 caller/callee；CTest `age-engine-03-direct-call-run` 在顶层 pure 档注册。产品 target 不链接该工具/生成物。
- **tracked fixture（无 generator）**：
  - `age-engine-v3-cfg-sar`：`tests/v3_cfg_sar_probe.cpp` 在进程内把嵌入的合成夹具送入唯一 `analyze_function` + `abi_facts_from_analysis` + generic 推断 + 产品 action pipeline（经 test-only `tests/action_pipeline_harness.h` 的 `P1→P4→P3→A1→P6→P7` 与唯一 writer）做 source-shape/输出回归，运行时语义由 tracked `tests/v3_cfg_sar_fixture.{h,cpp}` 提供（同符号/签名/语义）；不再有构建期生成器、`_gen_files` 依赖或生成目录 include。
  - `age-engine-05-run-on-guest-stack`：使用 tracked `tests/run_on_guest_stack_fixture.{h,cpp}`，不依赖任何构建期生成源。
- **约定**：不做第二个产品 driver/generator/emitter/analyzer；测试内的统一 helper/fixture 只属于测试（`tests/unified_generator_fixture.h`、`tests/action_pipeline_harness.h`、`tests/run_on_guest_stack_fixture.{h,cpp}`、`tests/v3_cfg_sar_fixture.{h,cpp}` 等），不得复制成生产路径。除 `tools/direct_call_probe_generator.cpp` 外不再保留 probe generator 工具；已删除生成器留下的 `out/gen/` 目录只是本地废弃产物，不作证据。

## 构建 / 测试（怎么跑）

构建树固定为 `apps/age-engine/out`（预设 `binaryDir` 为 `${sourceDir}/out`）；同一棵树增量重建，不新建 `out-*` 树。

```bash
cd apps/age-engine
cmake --preset macos-arm64          # Windows 用 windows-x64（Ninja + clang-cl）
cmake --build --preset macos-arm64  # Windows 用 windows-x64
./out/bin/age-engine --version
./out/bin/age-engine --help
ctest --test-dir out -N             # 查看当前注册的完整 CTest 列表
```

Windows：

```bash
cd apps/age-engine
cmake --preset windows-x64
cmake --build --preset windows-x64
out\bin\age-engine.exe --version
ctest --test-dir out -N
```

- **常用运行方式**：
  - 全部（显式需要时）：`ctest --test-dir out --output-on-failure`
  - 按名字筛选：`ctest --test-dir out -R '<正则>' --output-on-failure`（用 `ctest -N` 查当前全量；不要依赖 README 的示例清单）
  - 具名示例：`ctest --test-dir out -R '^age-engine-11-crt-route$' --output-on-failure`（CRT route 纯数据/校验）、`ctest --test-dir out -R '^age-engine-01-entry-invoker$' --output-on-failure`、`ctest --test-dir out -R '^age-engine-03-general-write$' --output-on-failure`、`ctest --test-dir out -R '^age-engine-03-m1b-regression$' --output-on-failure`（唯一生成入口的 current-output 回归）、`ctest --test-dir out -R '^age-engine-03-unified-analyzer$' --output-on-failure`（唯一前端 analyzer/`FrontendReport`/窗口 helper）、`ctest --test-dir out -R '^age-engine-03-barrier-coverage$' --output-on-failure`（屏障 sidecar/owner batch 与前端 inventory 纯探针）。
  - 单 target 构建：`cmake --build --preset windows-x64 --target <target>`（生成器/探针 target 名见各节与 `ninja -C out -t targets`）。
  - 代表性探针：`./out/bin/age_engine_pe_probe`、`./out/bin/age_engine_arena_e1_probe`、`./out/bin/age_engine_va_manager_probe`、`./out/bin/age_engine_mem_helper_probe`、`./out/bin/age_engine_abi_inference_probe`、`./out/bin/age_engine_codegen_probe`、`./out/bin/age_engine_03_unified_analyzer_probe`、`./out/bin/age_engine_03_generate_function_contract_probe`、`./out/bin/age_engine_03_out_model_probe`、`./out/bin/age_engine_03_general_write_probe`、`./out/bin/age_engine_03_direct_call_run_probe`、`./out/bin/age_engine_03_action_ir_probe`、`./out/bin/age_engine_03_pass_ledger_probe`、`./out/bin/age_engine_03_m1b_regression_probe`、`./out/bin/age_engine_03_m2_availability_probe`、`./out/bin/age_engine_03_fallback_policy_probe`、`./out/bin/age_engine_03_coverage_probe`、`./out/bin/age_engine_03_barrier_coverage_probe`、`./out/bin/age_engine_01_entry_invoker_probe`、`./out/bin/age_engine_run_on_guest_stack_probe`、`./out/bin/age_engine_06_eh_plans_probe`、`./out/bin/age_engine_10_shim_catalog_probe`、`./out/bin/age_engine_11_crt_route_probe`。
- **CTest 注册/档位**：判据是 CMake 注册位置（AGENTS §12.4）——顶层无条件 `add_test` 为 pure 档（默认 `ctest` 就跑）；写在资产 `if(EXISTS ...)` 条件内为 asset-gated 档。
  - **pure 档**按模块分组（以下为分组说明，不是完整清单；用例名以 `ctest -N` 为准）：CLI/共享契约（`age-engine-cli-version`、`age-engine-contracts`）；01 loader/PE/image map/entry invoker（`age-engine-loader-pe`、`age-engine-loader-roots`、`age-engine-image-map`、`age-engine-01-entry-invoker`）；02 ABI 表/推断/root/entry ownership/product binding/stack arg holes；03 解码、统一分析、投影、共享校验/合同、调用计划/直接 call、action pipeline/ActionLowerer/账本（`age-engine-03-action-ir`、`age-engine-03-pass-data`、`age-engine-03-pass-ledger`、`age-engine-03-fallback-policy`、`age-engine-03-m1a-static`、`age-engine-03-m1a-flags-lowering`、`age-engine-03-m1a-sparse`、`age-engine-03-m1b-plan-call`、`age-engine-03-m1b-static`、`age-engine-03-m1b-lowering`、`age-engine-03-m1b-regression`、`age-engine-03-m2-availability`、`age-engine-03-barrier-coverage`、`age-engine-03-coverage-selftest`、`age-engine-03-unified-analyzer`）、输出模型、CFG-SAR、函数 extent、EH facts、general write（`age-engine-03-general-write`）；04 arena/VA/mem helper；05 stack/TLS/thread/FramePlan/run-on-guest-stack；06 EH plans/code/emit plan（`age-engine-06-eh-plans`、`age-engine-06-eh-plans-code`、`age-engine-06-eh-emit-plan`）；10 shim catalog/kernel32 startup；11 CrtRoute（`age-engine-11-crt-route`）。
  - **asset-gated 档**：配置时 `AGE_ENGINE_REAL_AGE_PATH` 指向的只读 AGE 资产存在时，才注册 01/02/03/06 的真实 AGE 相关测试（例如 `age-engine-image-map-real`、`age-engine-01-product-load`、`age-engine-02-root-registration-real`、`age-engine-02-entry-ownership-real`、`age-engine-02-entry-ownership-table-real`、`age-engine-02-winmain-callable`、`age-engine-02-direct-call-roots`、`age-engine-02-address-taken-roots`、`age-engine-03-function-extent-real`、`age-engine-03-real-winmain-abi`、`age-engine-03-general-write-real`、`age-engine-06-eh-recognition`、`age-engine-06-eh-metadata`、`age-engine-06-seh4-scopes`、`age-engine-06-eh-windows`、`age-engine-06-eh-plans-real`、`age-engine-06-eh-plans-code-real`、`age-engine-06-eh-emit-plan-real`、`age-engine-03-coverage-real`）。`AGE_ENGINE_REAL_AGE_LST_PATH` 的只读 `.lst` 视图也存在时，额外注册 `age-engine-02-lst-candidates`，且 `age-engine-06-eh-windows` 会读取该 `.lst` 视图。资产缺失时 configure 打 `STATUS` 并**不注册**对应测试（不静默 skip、不用合成夹具代替）。
  - 测试用例名称中的 `v3-cfg-*`/`v5-*`/`cfg-emitter-*`/`m1a-*`/`m1b-*` 是保留的 CTest 名（承载统一分析/CFG-SAR、action pipeline/输出回归与共享校验拒绝覆盖）；不对应已退役的探针/旧 emitter 实现，不因名称含旧词而重命名。
- 生成物落点：`out/bin/` 为可执行文件；`out/gen/direct_call/` 为唯一构建期生成的合成探针源；覆盖率报告（旧 `closure-coverage.json` 与 sibling `closure-barrier-coverage.json`）落 `out/coverage/`（均不入库）。真实 AGE 资产路径由 `AGE_ENGINE_REAL_AGE_PATH` 给出，默认仓库内只读 corpus 资产，不复写资产。

## 生成物规则

遵循设计 12 的 B5 与 §3.3：

- **不入库**：生成的低层 C++ 源/头/表/pin 头、生成清单/报告、对象文件、库、可执行文件、map、日志/运行记录原文。全部落在 `out/`（固定构建树）或本机 `.tmp/` 下。
- **入库**：输入 pin、override/策略、测试与验证定义、生成器源码与手写 runtime 源码。这些由 `apps/age-engine/.gitignore` 与设计 12 约束，不依赖根 `.gitignore` 的偶然匹配。
- 生成物规则由模块 12 定义；生成物的生成与校验归模块 12，不在入口或核心库里生成 guest 代码。
