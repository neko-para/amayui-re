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
  - 模块 01 L0a 的 PE 读取与 SHA-256 使用系统 C++ 工具链，不新增第三方依赖。
  - 模块 03 S0a 的解码用 Zydis 4.1.1（MIT，依赖 Zycore 1.5.2），通过 vcpkg manifest 解析为 build-time 依赖；`Zydis::Zydis` 只 **PRIVATE** 链接到构建期库 `age_engine_gen`，不链接 `age_engine_core` / `age-engine`，公开头不暴露 Zydis 类型。版本、许可证与上游/vcpkg 子模块来源记录在 [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md)。
  - 后续 shim 预期复用 SDL（与旧实现一致）；SDL 不属于本阶段 manifest。
- **目标**：
  - `age_engine_contracts` — 手写共享契约的 INTERFACE 库，暴露 `include/`（头文件只有这一处定义）。
  - `age_engine_core` — 内部共享核心静态库（`src/core/`、`src/memory/`，命名空间 `age::engine` / `age::engine::mem`）；PUBLIC 链接 `age_engine_contracts`，消费者自动获得共享头。
  - `age_engine_gen` — 构建期/生成期静态库（模块 01 L0a 的 PE 读取、元数据抽取与 SHA-256，落点 `src/loader/`；命名空间 `age::engine::loader`）。PUBLIC 链接 `age_engine_contracts` 并暴露 `src/` 内部头；**产品 target 不链接它**，后续构建期分析/生成模块（02/03/12）加入此库。
  - `age_engine_contracts_probe` — 共享契约的编译期探针（`tests/`），不写业务断言，产物在 `out/bin/`。
  - `age_engine_arena_e1_probe` — 模块 04（memory/arena）S1 的 arena/页状态/区域分配探针（`tests/`），只断言设计不变量并打印读数，产物在 `out/bin/`。
  - `age_engine_pe_probe` — 模块 01 L0a 的 PE 读取探针（`tests/`），用自造最小 PE32 夹具断言设计不变量与坏输入拒绝原因，并打印读数；`--pe <path>` 可手工读取真实文件（不是 CTest 默认输入），产物在 `out/bin/`。
  - `age_engine_loader_roots_probe` — 模块 01 L0b 的入口/导出根探针（`tests/`），用自造最小 PE32 夹具断言 `ModuleFnDesc` 字段、EA/RVA、owner/module id、顺序/优先级/去重与失败路径；`--pe <path>` 可手工打印真实文件的根读数（不是 CTest 默认输入），产物在 `out/bin/`。
  - `age_engine_codegen_probe` — 模块 03 S0a 的解码/归一化 IR/V1 分类/flags 探针（`tests/`），用**手写字节序列**（期望值由 Intel SDM 手算）断言允许指令的 EA/长度/操作数/前缀/条件码/直接目标/flags 事实，以及内存、8/16 位、call/间接、x87/SSE、rep/lock、段覆盖、截断/非法与可见操作数过多的响亮失败；产物在 `out/bin/`。
  - `age-engine` — 产品入口可执行文件（`src/entry/`），产物在 `out/bin/`。
- **CLI 入口**：只提供 `--version` 与 `--help`；版本号取自 CMake `project(... VERSION ...)`。游戏/guest 运行逻辑不在入口实现。
- **CTest**：`age-engine-cli-version` 是最小 `--version` 可运行检查；`age-engine-contracts` 运行编译期契约探针；`age-engine-arena-e1` 运行模块 04 S1 的 arena 探针；`age-engine-loader-pe` 运行模块 01 L0a 的 PE 读取夹具探针；`age-engine-loader-roots` 运行模块 01 L0b 的入口/导出根夹具探针；`age-engine-codegen-decode` 运行模块 03 S0a 的解码/分类探针。它们都注册在根 `CMakeLists.txt` 最外层无条件位置（pure 档）。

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
| 10 | Win32 shim | `src/shim/` |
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

### PE 读取 / 元数据抽取（01 L0a）

`src/loader/pe_image.{h,cpp}` 与 `src/loader/sha256.{h,cpp}` 是模块 01 的 L0a 落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）。公共头只放在 `src/loader/`（内部构建期头，不进 `include/age/contracts/`）；命名空间 `age::engine::loader`。

- `load_pe_file(path, out, error)` 读文件并解析；`parse_pe_image(bytes, out, error)` 解析已读字节。两者都计算 SHA-256。`load_pe_file` 的 `path` 契约是 **UTF-8**（Windows 先转原生 wide path 再打开，POSIX 直接把 UTF-8 字节交给系统）。`out` 是只读模型 `PeImage`：path/bytes/sha256、PE 头字段、DataDirectory 事实（Export/Import/Resource/Security/BaseReloc/TLS/IAT）、节、导入槽、导出表。
- 校验口径：PE32（magic 0x10B）/x86（machine 0x14C）、MZ 与 PE 签名、`NumberOfRvaAndSizes` 不超过 optional header 实际可容纳目录数、optional header/节表/节 raw 与虚拟区间、入口 RVA 落在可执行且有 raw 数据的节（设计 §2.2）、导入描述符全零终止、thunk 表零终止、DLL/函数名可读且 NUL 终止、hint/name 可读、IAT 槽落在已映射节、重复槽 EA 拒绝、导入 descriptor 的 DLL 名（ASCII 大小写不敏感）重复即报错、导出名称/序号/RVA 合理；坏输入返回 `false` 并带原因，不静默跳过。**本片附加严格约束**：非 forwarder 导出 RVA 也要求落在可执行且有 raw 数据的节（AGE/AGERC 均满足）；数据导出/非代码导出本片不支持，设计 §2.2 只对入口明确该规则。
- 导入：从 DataDirectory[1] 遍历 descriptor 到全零；`OriginalFirstThunk == 0` 合法（此时 FirstThunk 同时承担名字数组与槽位）；名字数组按 `OFT != 0 ? OFT : FT` 选择；按名字/序号 thunk 都产出 `ImportSlot`（`slot_rva`/`slot_ea = image_base + slot_rva`/`descriptor_index`/`dll_name`/`ImportKey`/`hint`/原 thunk 值等）。DataDirectory[12]（IAT）只记录，不作为导入槽真源。
- 导出：记录全部导出（名字 + 序号 + RVA；无名字的序号槽也记录），提供 `find_export_by_name`（区分大小写）与 `find_export_by_ordinal`。导出 RVA 落在导出目录范围内即 forwarder；本片遇到 forwarder 返回错误。
- TLS：本版不支持静态 TLS；遇到 DataDirectory[9] 非零直接拒绝。
- BaseReloc / DYNAMIC_BASE 只记录事实（`has_reloc`/`dynamic_base`），**不应用重定位**；`is_dll` 取自 Characteristics。
- 查询：`section_of_rva`、`rva_to_file_offset`（头区按 RVA=文件偏移）与导出查询。节的虚拟跨度按 `VirtualSize`，节内可读 raw 窗口为 `min(SizeOfRawData, VirtualSize)`：`raw_size > vsize` 的 raw padding 不作为镜像内容可寻址；`raw_size == 0` 的 BSS 节有虚拟跨度而没有文件字节；`vsize == 0` 的节不提供虚拟跨度（按设计 §3.2，不回退到 `SizeOfRawData`）。
- 不做：映射到 arena、完整 `ModuleManifest` 构造、根注册、pin/核对、启动表、IAT 用法判定/物化/写槽、解码、运行时 loader。

### 入口/导出根（01 L0b）

`src/loader/module_roots.{h,cpp}` 是模块 01 的 L0b 落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::loader`。它消费已解析的 `PeImage`，产出一组共享的 `age::engine::ModuleFnDesc` 根描述符；不另造根类型，不在本片填 ABI / `guest_fn32`。

- `collect_pe_roots(image, module_id, owner, out, error)`：EXE 的 PE entry → `RootKind::Entry`，DLL 的 PE entry → `RootKind::DllEntry`；每个 `PeImage.exports` 条目 → `RootKind::Export`（`ea = image_base + rva`，`export_name` 非拥有、指向 `PeImage.exports[i].name`，无名导出为 `nullptr`，`has_ordinal = true`）。entry 根 `export_name = nullptr`、`has_ordinal = false`、`ordinal = 0`。`ModuleId` 与 `RootOwnerId` 原样写入每条描述符。
- 无 entry 且无导出的 DLL（L0a 接受的唯一无 entry 形态）不产生 entry 根；无 entry 的可执行文件、或有导出但无 entry 的模块被拒绝。
- 同一 EA 只保留一个根，按设计 01 §3.1 的优先级 `Entry > DllEntry > Export > ...` 选择（本片只产出前三类，entry 根先于导出输出）；导出别名/同 RVA 时保留 `PeImage.exports` 顺序中的第一项。去重是通用的按 EA 去重，没有按导出或按 EA 的特例。
- 失败语义：任何不一致（含 `image_base + rva` 超出 32 位 guest 空间、forwarder、导出 RVA 为 0）返回 `false`、在 `*error` 写明原因，并让 `*out` 为空；不静默丢根、不产出部分根列表。
- `export_name` 生命周期：描述符只引用 `PeImage` 的内存，`PeImage`（含其 `exports`）必须比描述符活得久；调用方若先销毁 `PeImage` 再注册，必须自行复制名字。
- 不做：完整 `ModuleManifest`、`ModuleScope` 过滤、`ImportBinding`/`IatSlotPlan`/pin/启动表、`InitTable`/`AtexitTarget`/`OtherAddressTaken` 发现、ABI、函数表注册、映射与运行期模块表。

## 构建

构建树固定为 `apps/age-engine/out`（预设 `binaryDir` 为 `${sourceDir}/out`）；同一棵树增量重建，不新建 `out-*` 树。

```bash
cd apps/age-engine
cmake --preset macos-arm64
cmake --build --preset macos-arm64
./out/bin/age-engine --version
./out/bin/age-engine --help
./out/bin/age_engine_pe_probe
./out/bin/age_engine_loader_roots_probe
ctest --test-dir out -R age-engine-cli-version --output-on-failure
ctest --test-dir out -R age-engine-contracts --output-on-failure
ctest --test-dir out -R age-engine-arena-e1 --output-on-failure
ctest --test-dir out -R age-engine-loader-pe --output-on-failure
ctest --test-dir out -R age-engine-loader-roots --output-on-failure
```

Windows x64：

```bash
cd apps/age-engine
cmake --preset windows-x64
cmake --build --preset windows-x64
out\bin\age-engine.exe --version
```

> Windows 口径：`windows-x64` 预设以 `clang-cl` 作为**初始、可改**的编译器选择；参考编译器尚未由用户冻结，且该预设尚未在 win 上实测，不得把 `clang-cl` 当成已冻结结论。冻结/实测后以预设与本节同步为准。

### 指令解码 / 归一化 IR（03 S0a）

`src/codegen/` 是模块 03 的 build-time 解码/IR/分类落点，编译进 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::codegen`。公开头（`src/codegen/*.h`）不 include / 暴露任何 Zydis 类型；只有 `decode.cpp` include Zydis 头文件。

- `decode_instruction(std::span<const u8>, guest_ea)` 把一段 guest 字节解码为归一化 `DecodedInsn`（EA/length/raw/op/至多 3 个可见操作数/操作数与地址宽度/rep·lock·段覆盖/条件码/BranchKind 与直接目标），或返回结构化 `DecodeError`（含 EA、可用字节、Zydis 状态与原因）。Zydis 模式固定为 `ZYDIS_MACHINE_MODE_LEGACY_32` + `ZYDIS_STACK_WIDTH_32`（真正的 x86-32，不是 long-mode 兼容子模式）。空输入、截断、非法编码、超过 15 字节、可见操作数 >3 都显式失败，不补 0、不截断操作数。
- `classify_v1` 对 V1 闭表分类并给出 `FlagsFacts`（读/写/未定义位掩码）；未覆盖的指令/形态返回共享 `Diagnostic`（`phase="analyze"`，code 为 `gen.decode_error` / `gen.op_unclassified` / `gen.form_unsupported` / `gen.esp_unsupported`）。分类失败不静默跳过、不 no-op、不回退到任何运行期语义。
- ESP/EBP 的读/写/取址只允许出现在已识别结构形态（`push/pop ebp`、`mov ebp,esp`、`mov esp,ebp`、`sub esp,imm8/imm32`、`leave`、`ret`）；值形态或其他未识别使用报 `gen.esp_unsupported`。`sub esp,imm` 的 guest ESP 更新由结构处理剥离，但其 `FlagsFacts` 仍记录 x86 SUB 写入的六个算术 flags，不静默清 0。
- S0a 不做 CFG/SSA/lowering/ABI facts/函数发现；V1 允许表以 `src/codegen/classify.cpp` 的闭表为准，`tests/codegen_decode_probe.cpp` 以 SDM 手算期望覆盖允许形态与负例；期望值不取自旧 emulator、`.lst` 或 `.c`。

### 内存 / arena（04）

`src/memory/arena.{h,cpp}` 是模块 04 的 S1 落点，已加入 `age_engine_core`（显式源列表）：4 GiB 对齐的 4 GiB 宿主预留、guest 4 KiB 页状态/保护/标志、区域分配（reserve/release/regionOf）与 `commit`/`decommit`/`protect`/`page` 基础。arena base 在启动时由平台空闲区候选搜索选出（macOS 用 `mach_vm_region` 枚举 + `mmap` 校验；Windows 用 `VirtualAlloc2` 优先并回退 `VirtualAlloc` 候选），**不写死固定基址**；宿主页粒度按系统查询，不硬编码。宿主保护按宿主页粗化：同一宿主页内只有**已提交** guest 页的保护一致时才施加真实宿主保护，未提交页不参与（避免只读已提交页因邻页未提交被放宽为 RW）；已提交页保护混配时宿主页保持 RW。Full 仍按 guest 4 KiB 页状态做显式检查；Stage0 接受这层宿主页粗化。探针会打印最终 base、对齐、宿主页大小与页状态读数；最终数值不是业务断言。

`reserveValueRange` / `validateValueRange` 的接口与不重叠约束已在 S1 头文件中预留，但行为实现不属于 S1；`reserveStack`、VA 管理器、堆、句柄表、`mem::` 访存 helper、fault 分类不在 S1。

## 生成物规则

遵循设计 12 的 B5 与 §3.3：

- **不入库**：生成的低层 C++ 源/头/表/pin 头、生成清单/报告、对象文件、库、可执行文件、map、日志/运行记录原文。全部落在 `out/`（固定构建树）或本机 `.tmp/` 下。
- **入库**：输入 pin、override/策略、测试与验证定义、生成器源码与手写 runtime 源码。这些由 `apps/age-engine/.gitignore` 与设计 12 约束，不依赖根 `.gitignore` 的偶然匹配。
- 生成物规则由模块 12 定义；生成物的生成与校验归模块 12，不在入口或核心库里生成 guest 代码。
