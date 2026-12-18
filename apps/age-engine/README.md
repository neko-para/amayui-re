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
  - `age_engine_gen` — 构建期/生成期静态库（模块 01 的 PE 读取/根/固定基址镜像映射、模块 02 的 canonical ABI 数据/最小函数表/首个竖切的最小 ABI 形状（从 `AbiFacts` 推断的 leaf ABI）、模块 03 的解码/分类/V1 叶函数生成与 V1 直线叶 `AbiFacts` 机器事实分析、probe-only V2 simple-frame 与 V2 memory simple-frame facts/codegen、probe-only V2 flag straight-line facts/codegen、probe-only V2 I64 straight-line facts/ABI 推断/codegen、probe-only V3 CFG compare facts/ABI 推断/codegen；落点 `src/loader/`、`src/abi/`、`src/codegen/`）。PUBLIC 链接 `age_engine_contracts` 并暴露 `src/` 内部头；PRIVATE 链接 `age_engine_core`（仅 01 L1 映射经 04 `Arena`）与 `Zydis::Zydis`（仅 03 解码），两者都不进 PUBLIC 接口/产品；**产品 target 不链接它**，产品 `age-engine` 只链接 `age_engine_core`；后续构建期分析/生成模块（12）加入此库。
  - `age_engine_v1_probe_gen` — 模块 12 V1 探针的构建期生成器可执行文件（`tools/`），链接 `age_engine_gen`；把内存构造的合成 PE32 x86（module id/owner `65535`、ImageBase `0x70000000`、entry RVA `0x1000` → EA `0x70001000`；**SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE function; no real AGE bytes/pin/function discovery**）依次送进 01 解析/根、03 `analyze_leaf_facts`、02 `infer_leaf_abi_from_facts`/`FunctionTable`、03 `generate_leaf_function`，只把 `v1_leaf.h`/`v1_leaf.cpp` 写到 `${CMAKE_BINARY_DIR}/gen/v1`（即 `out/gen/v1`，不入库）。不是 CTest；产品 target 不链接它，V1 探针也不链接它。
  - `age_engine_v1_real_probe_gen` — 模块 12 真实 AGE V1 叶探针的构建期生成器可执行文件（`tools/`，仅在 `AGE_ENGINE_REAL_AGE_PATH` 资产存在时定义），链接 `age_engine_gen`；只读解析真实 PE32 x86 AGE（要求 ImageBase `0x400000`、可执行且有 raw 的 `.text`），在**非 executable 节**的 raw 字节中按 4 字节对齐的小端字（4-byte aligned）看绝对 32 位值做 probe-only address-taken 候选扫描，按 EA 升序用现有 03 解码/`analyze_leaf_facts` → 02 `infer_leaf_abi_from_facts`/`FunctionTable` → 03 `generate_leaf_function` 选出最低的 V1 零返回直线叶（以通用寄存器求值确认 EAX=0，不按字节串/EA/名字特判），只把 `v1_real_leaf.h`/`v1_real_leaf.cpp` 写到 `${CMAKE_BINARY_DIR}/gen/v1_real`（即 `out/gen/v1_real`，不入库）。这是 **probe-only** 选取：不是产品函数发现/最终 root 分类；探测根用 module id/owner `1`（01 manifest/模块号分配尚未实现，`1` 不是最终 manifest 结果），`root_kind=OtherAddressTaken`。不是 CTest；产品 target 不链接它。
  - `age_engine_v1_real_leaf_probe` — 模块 12 真实 AGE V1 叶宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，调用生成的 base-first 真实叶符号 `lift_fn_1_004d3da0(nullptr)` 并断言返回 `0`（x86 整数语义手算；如选中真实 `0x4D3DA0` 的三字节 `xor eax,eax; ret`，符号为 `age::engine::generated::lift_fn_1_004d3da0`）；文件头注明 real AGE bytes/选中 EA/资产 SHA-256/probe-only address-taken selection/not product function discovery/module id 1 probe assignment；只链接 `age_engine_contracts`（include path），不链接 `age_engine_gen`/Zydis/core；产物在 `out/bin/`。
  - `age_engine_v2_real_probe_gen` — 模块 12 真实 AGE V2 simple-frame 探针生成器（`tools/`，仅在 `AGE_ENGINE_REAL_AGE_PATH` 资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x4CC2D0`，用 `PeImage::rva_to_file_offset` 读取并核对实际 16 字节 body（`55 8B EC 8B 45 08 83 C0 A0 33 D2 F7 75 0C 5D C3`），以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken` 仅作占位；**不是 address-taken 事实，也不是最终 root 分类/产品函数发现**）走 03 `analyze_v2_simple_frame_facts` → 02 `infer_v2_simple_frame_abi_from_facts` → `FunctionTable` → 03 `generate_v2_simple_frame_function`；只把 `v2_real_leaf.{h,cpp}` 写到 `out/gen/v2_real`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字选 ABI（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v2_real_leaf_probe` — 模块 12 真实 AGE V2 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，调用 base-first 生成的 `lift_fn_1_004cc2d0(nullptr, u32 a0, u32 a1)`（该叶无 guest 内存读，base 未使用）并断言手算正常路径 `(0x120,3)→0x40`、`(0x100,7)→0x16`（只断言 EAX/商，正常输入分母非 0）；文件头注明 real AGE bytes/选中 EA/资产 SHA-256/probe-only root seed/not product function discovery/simple-frame V2 范围（不是完整 03 S2/S3）。`div` 走 header-only helper `src/core/div_helper.h`（`age::engine::rt::div_u32_zero_edx`：EDX=0 的 32 位无符号除，显式零除数 trap，不物化 flags）；探针只链接 `age_engine_contracts`，另加 `src/` include path 供该 header-only helper 使用，不链接 `age_engine_gen`/Zydis/core；产物在 `out/bin/`。
  - `age_engine_v2_real_memory_probe_gen` — 模块 12 真实 AGE V2 memory simple-frame 探针生成器（`tools/`，仅在资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x4E4BD0`，用 `PeImage::rva_to_file_offset` 读取并核对实际 21 字节 body（`55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 2B 08 8B C1 5D C3`），并核对 `.text:0x4E4CAF` 的 address-taken 立即数 `push 0x004E4BD0` 与 `.text:0x4E4CBE` 的 call 指令字节；以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken`，该根有 address-taken 证据但仍只是 probe-only seed；**不是产品函数发现/最终 root 分类**）走 03 `analyze_v2_memory_facts` → 02 `infer_v2_memory_abi_from_facts` → `FunctionTable` → 03 `generate_v2_memory_function`；只把 `v2_mem_leaf.{h,cpp}` 写到 `out/gen/v2_mem`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字选 ABI/内存行为（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v2_real_memory_probe` — 模块 12 真实 AGE V2 memory 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，初始化 04 `Arena` 并固定 reserve/commit 真实 guest 页，把 04 Arena base 缓存为局部 base（`src/core/mem_helper.h` 的 unchecked `rd32(base, ea)`/`rd8(base, ea)`，不再有全局 base），写入两层指针数据（`a1/a2` 指向 u32 值的地址），调用 `lift_fn_1_004e4bd0(base, u32 a0, u32 a1)` 并断言手算正常路径（`0x10-0x20→0xFFFFFFF0`、`0x89ABCDEF-0→0x89ABCDEF`）；只断言已提交正常路径，不测缺页/保护/fault。文件头注明 real AGE bytes/选中 EA/资产 SHA-256/probe-only root seed/not product function discovery/V2 memory 范围（不是完整 03 S2/S3）。探针链接 `age_engine_core`（`Arena`），并加 `src/` include path 供 header-only helper 使用；不链接 `age_engine_gen`/Zydis；产物在 `out/bin/`。
  - `age_engine_v2_real_getter_probe_gen` — 模块 12 真实 AGE V2 memory getter 探针生成器（`tools/`，仅在资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x4D7090`，用 `PeImage::rva_to_file_offset` 读取并核对实际 14 字节 body（`55 8B EC 8B 45 08 8B 08 0F B6 41 04 5D C3`），并核对 `.text:0x4D7650` 的 `E8 3B FA FF FF` 直接 call 字节（并计算 rel32 目标为 `0x4D7090`）；该目标是直接调用、**没有 address-taken 证据**，以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken` **仅作占位**；不是 address-taken 事实/最终 root 分类/产品函数发现）走 03 `analyze_v2_memory_facts` → 02 `infer_v2_memory_abi_from_facts`（1 个 I32 栈参） → `FunctionTable` → 03 `generate_v2_memory_function`；只把 `v2_getter_leaf.{h,cpp}` 写到 `out/gen/v2_getter`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字选 ABI/内存行为（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v2_real_getter_probe` — 模块 12 真实 AGE V2 memory getter 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，初始化 04 `Arena`、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入，准备 `a0 → [a0] = block` 并在 `block+4` 放字节；调用 `lift_fn_1_004d7090(base, u32 a0)` 并断言手算正常路径（`block+4=0xAB` 返回 `0xAB`；页尾未对齐字节 `0x80` 返回 `0x00000080`，验证零扩展与字节宽度，不误读后续 3 字节）；只断言已提交正常路径，不测缺页/保护/fault。文件头注明 real AGE bytes/选中 EA/资产 SHA-256/直接 call 非 address-taken/probe-only root seed/not product function discovery/1 参 + `movzx` byte V2 memory 范围/helper unchecked 未接 07。探针链接 `age_engine_core`（`Arena`），并加 `src/` include path 供 header-only helper 使用；不链接 `age_engine_gen`/Zydis；产物在 `out/bin/`。
  - `age_engine_v3_real_compare_probe_gen` — 模块 12 真实 AGE V3 CFG compare 探针生成器（`tools/`，仅在资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x401000`（`.text` 起点上的长度受限有符号比较函数，**不是 memcpy，不是 Entry**；Entry RVA `0xEDBDE`），用 `PeImage::rva_to_file_offset` 读取并核对实际 118 字节 body（`55 8B EC ... 5E 5D C3`），并核对 `.text:0x401584` 的 `E8 77 FA FF FF` 直接 call（rel32 目标 `0x401584+5-0x589=0x401000`）；以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken` **仅作占位**；直接 call 只是 seed 证据；**不是 address-taken 事实/最终 root 分类/产品函数发现**）走 03 `analyze_v3_cfg_facts` → 02 `infer_v3_cfg_abi_from_facts` → `FunctionTable` → 03 `generate_v3_cfg_function`；只把 `v3_compare_leaf.{h,cpp}` 写到 `out/gen/v3_compare`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字/字节选 ABI/行为（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v3_real_compare_probe` — 模块 12 真实 AGE V3 CFG compare 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，初始化 04 `Arena`、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入，写入 guest 数组，调用 `lift_fn_1_00401000(base, u32 a0, u32 a1, u32 a2)` 并断言手算正常路径（相等 4/5 字节 → 0；首字节不同 → ±1；长度 <4；长度 5 第 5 字节不同 → ±1；长度 0；1024 字节大数组相等）；只断言已提交正常路径，不测缺页/保护/fault。文件头注明 real AGE bytes/选中 EA/资产 SHA-256/直接 call 非 address-taken/probe-only root seed/not product function discovery/3 栈参 + 两 returns + CFG 循环/flags + ESI/EDI 保存恢复 + helper unchecked 未接 07。探针链接 `age_engine_core`（`Arena`），并加 `src/` include path 供 header-only helper 使用；不链接 `age_engine_gen`/Zydis；产物在 `out/bin/`。
  - `age_engine_v2_real_flag_compare_probe_gen` — 模块 12 真实 AGE V2 flag straight-line compare 探针生成器（`tools/`，仅在资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x4D9AA0`，用 `PeImage::rva_to_file_offset` 读取并核对实际 **27** 字节 body（任务文字写 26，但给定的字节序列与真实资产 body 都是 27 字节；`55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 39 08 1B D2 F7 DA 8D 44 12 FF 5D C3`），并核对 `.text:0x4D9B85` 的 address-taken 证据 `push 0x004D9AA0`（`68 A0 9A 4D 00`）；该目标不是 Entry/Export、无直接 call。以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken`，有 address-taken 证据但仍是 probe-only seed；**不是产品函数发现/最终 root 分类**）走 03 `analyze_v2_flag_facts` → 02 `infer_v2_flag_abi_from_facts` → `FunctionTable` → 03 `generate_v2_flag_function`；只把 `v2_flag_compare_leaf.{h,cpp}` 写到 `out/gen/v2_flag_compare`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字/字节选 ABI/行为（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v2_real_flag_compare_probe` — 模块 12 真实 AGE V2 flag compare 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，初始化 04 `Arena`、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入，写两层指针数据，调用 `lift_fn_1_004d9aa0(base, u32 a0, u32 a1)` 并断言手算正常路径 `2*(**second < **first)-1`（first/second = 5/3→1、3/5→0xFFFFFFFF、4/4→0xFFFFFFFF、0/0xFFFFFFFF→0xFFFFFFFF、0xFFFFFFFF/0→1、0x80000000/0x7FFFFFFF→1、0x7FFFFFFF/0x80000000→0xFFFFFFFF）；只断言已提交正常路径，不测缺页/保护/fault。文件头注明 real AGE bytes/选中 EA/资产 SHA-256/27 字节 body/address-taken 非 Entry/Export/无直接 call/probe-only root seed/not product function discovery/2 栈参 + 1 return + 只读 32 位内存 cmp + CF/sbb/neg/lea/base-first/helper unchecked 未接 07。探针链接 `age_engine_core`（`Arena`），并加 `src/` include path 供 header-only helper 使用；不链接 `age_engine_gen`/Zydis；产物在 `out/bin/`。
  - `age_engine_v2_real_i64_probe_gen` — 模块 12 真实 AGE V2 I64 straight-line 探针生成器（`tools/`，仅在资产存在时定义），链接 `age_engine_gen`；针对父级选定的真实函数 EA `0x4D7100`，用 `PeImage::rva_to_file_offset` 读取并核对实际 **135** 字节（`0x87`）body（任务文字写约 `0x86`/134 字节，但资产与 `.lst` 的 `ret` 在 `0x4D7186`，实际 body 为 135 字节；生成器按实际 135 字节逐字节核对），并核对 `.text:0x4D7674` 的直接 `call`（`E8 87 FA FF FF` -> `0x4D7100`）、`.text:0x4D767A` 的 `89 45 D4`（存 EAX）与 `.text:0x4D767D` 的 `89 55 D8`（存 EDX，作为 EDX:EAX/I64 返回的调用方证据，不用 `.c` 的 `int` 原型）；该目标不是 Entry/Export。以 probe-only `ModuleFnDesc` 根种子（module id/owner `1`、`root_kind=OtherAddressTaken` **仅占位，不是 address-taken 事实、最终 root 分类或产品函数发现**）走 03 `analyze_v2_i64_facts` → 02 `infer_v2_i64_abi_from_facts` → `FunctionTable` → 03 `generate_v2_i64_function`；只把 `v2_i64_leaf.{h,cpp}` 写到 `out/gen/v2_i64`（不入库，不新建 `out-*`）。不做 pin/SHA/manifest/资产校验；不按 EA/名字/字节选 ABI/行为（EA 只用于本次 probe 目标定位与身份核对），不用旧 emulator/AOT 或 `.lst` 作 oracle。不是 CTest；产品 target 不链接它。
  - `age_engine_v2_real_i64_probe` — 模块 12 真实 AGE V2 I64 宿主探针（`tests/`，仅在资产存在时定义）：编译/链接上述生成物，初始化 04 `Arena`、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入，写两层指针数据（`a0 → [a0] = block`，block 的 offset 6..13 放字节），调用 `u64 lift_fn_1_004d7100(const std::uint8_t* base, u32 a0)` 并断言手算 64 位正常路径（b6..b13=01..08 → `0x0807060504030201`；`00,80,FF,00,11,22,33,44` → `0x4433221100FF8000`；全 `FF` → `0xFFFFFFFFFFFFFFFF`；全 `00` → 0）；只断言已提交正常路径，不测缺页/保护/fault。文件头注明 real AGE bytes/选中 EA/资产 SHA-256/135 字节 body/`int` 原型与真实 EDX:EAX 语义差异/调用方使用仅作返回值证据、root 占位非 address-taken 事实/probe-only root seed/not product function discovery/1 栈参 + EDX:EAX/u64 返回 + ESI/EDI 保存恢复/helper unchecked 未接 07。探针链接 `age_engine_core`（`Arena`），并加 `src/` include path 供 header-only helper 使用；不链接 `age_engine_gen`/Zydis；产物在 `out/bin/`。
  - `age_engine_contracts_probe` — 共享契约的编译期探针（`tests/`），不写业务断言，产物在 `out/bin/`。
  - `age_engine_arena_e1_probe` — 模块 04（memory/arena）S1 的 arena/页状态/区域分配探针（`tests/`），只断言设计不变量并打印读数，产物在 `out/bin/`。
  - `age_engine_va_manager_probe` — 模块 04（memory/arena）S2 的 VA 管理器探针（`tests/`），链接 `age_engine_core`，断言 VA 保留/提交/退回/保护/查询/释放语义、失败后 Arena 状态不变，以及 `VaManager` query 与 Arena 区域/页状态一致，并打印读数；产物在 `out/bin/`。
  - `age_engine_mem_helper_probe` — 模块 04 S5 最小访存 helper 探针（`tests/`），链接 `age_engine_core`：初始化 Arena、固定 reserve/commit guest 页、缓存 Arena base 为局部指针并作为首参传给 `mem::rd8(base, ea)`/`rd32(base, ea)`，断言 `mem::rd8` 的零值/对齐/高位字节/相邻字节/页与用户窗口边界读，以及 `mem::rd32` 的零值/对齐/未对齐（`memcpy`）/大值/页与用户窗口边界读；只测 unchecked 正常读，不测页状态/fault（07 后续）；产物在 `out/bin/`。
  - `age_engine_pe_probe` — 模块 01 L0a 的 PE 读取探针（`tests/`），用自造最小 PE32 夹具断言设计不变量与坏输入拒绝原因，并打印读数；`--pe <path>` 可手工读取真实文件（不是 CTest 默认输入），产物在 `out/bin/`。
  - `age_engine_loader_roots_probe` — 模块 01 L0b 的入口/导出根探针（`tests/`），用自造最小 PE32 夹具断言 `ModuleFnDesc` 字段、EA/RVA、owner/module id、顺序/优先级/去重与失败路径；`--pe <path>` 可手工打印真实文件的根读数（不是 CTest 默认输入），产物在 `out/bin/`。
  - `age_engine_image_map_probe` — 模块 01 L1 的固定基址 PE 镜像映射探针（`tests/`），用自造最小 PE32 夹具（PE 头、带 raw padding 的可执行 raw-backed 节、带零尾的 raw-backed 数据节、零 raw 的 BSS 节、一个导入槽与一个存在但不应用的 `.reloc` 目录）映射到 04 `Arena` 的固定 `0x400000`，断言区域/页状态与权限、头/节/`min(raw,vsize)`/BSS/尾部逐字节、导入槽保持文件原值、再次同基址映射失败且不破坏已映射区域；产物在 `out/bin/`。
  - `age_engine_image_map_real_probe` — 模块 01 L1 的真实 AGE 映射探针（`tests/`，仅在 `AGE_ENGINE_REAL_AGE_PATH` 资产存在时定义）：用 `load_pe_file` 只读解析真实 AGE，映射到固定 `0x400000`，验证头/各节/BSS/尾部/导入槽与真实 PE 逐字节一致并打印 `0x401000` 处字节（该 EA 是当前资产 `.text` 起点/比较函数，不是 memcpy/entry；entry RVA 是 `0xEDBDE`）；只验证映射，不生成函数、不声称 lift；产物在 `out/bin/`。
  - `age_engine_abi_table_probe` — 模块 02 02-0 的 canonical ABI 数据模型/最小函数表探针（`tests/`），用自造 `ModuleFnDesc`/显式 `GuestAbi`/`CodeRange` 断言 `FunctionEntry` 字段与 root 来源、`guest_fn32 == ea`、FnId/AbiId 的确定性分配、表查找、重复/非法输入拒绝且不污染表；不含自动 ABI 推断/函数发现/根注册断言；产物在 `out/bin/`。
  - `age_engine_abi_inference_probe` — 模块 02 02-1 的从 `AbiFacts` 推断 leaf ABI 探针（首个竖切的最小 ABI 形状，`tests/`），先用 03 `analyze_leaf_facts` 对手写字节取事实再调 02 `infer_leaf_abi_from_facts`，断言正例的最小 ABI（0 参数、I32/EAX、`this_unused`、`writes` 记录含非 EAX 的退出写、cleanup `Caller/0`）与负例（`scope`/帧/栈参/`arg_address_taken`/`entry_live_in`（含 EAX/ECX/EDX/EBX/ESI/EDI/EBP/ST0/XMM0 位）/normal return 数量/尾跳/非 0 `ret_imm_bytes`/`EAX` 退出写/`function_ea == 0`/`out == nullptr`）的 `gen.abi_missing` 诊断与 `*out` 不被修改、成功不改 `*diagnostic`、非 0 `function_ea` 仅用于诊断；并验证推断 ABI 插入 `FunctionTable` 后分配 `AbiId`（`abi.id == abi_id`）；产物在 `out/bin/`。
  - `age_engine_codegen_probe` — 模块 03 S0a 的解码/归一化 IR/V1 分类/flags 探针（`tests/`），用**手写字节序列**（期望值由 Intel SDM 手算）断言允许指令的 EA/长度/操作数/前缀/条件码/直接目标/flags 事实，以及内存、8/16 位、call/间接、x87/SSE、rep/lock、段覆盖、截断/非法与可见操作数过多的响亮失败；产物在 `out/bin/`。
  - `age_engine_codegen_facts_probe` — 模块 03 S1b 的 V1 直线叶 `AbiFacts` 机器事实探针（`tests/`），用**手写字节序列**断言入口 live-in（`xor r,r`/`sub r,r` 清零习语不记 live-in）、正常返回路径的 exit-writes（含 EBX/ESI/EDI/EDX 等非 EAX 写）、normal return 的 EA/`ret_imm_bytes`、纯值/nop+ret 的 `NoStackAccess`/`frame_unknown=false` 与含结构帧形态的 `Unknown`/`frame_unknown=true`、空 `stack_arg_reads`/`arg_address_taken`，并断言分支/cmp·test/call/内存/窄宽/x87·SSE·MMX/int3/rep·lock·段/空/缺 ret/ret 后残留/`code_base != function_ea`/`function_ea == 0` 的诊断码、EA 与原因且失败不修改 `*out`；`push/pop ebx` 与 `esp_unsupported` 形态也在闭表负例中；产物在 `out/bin/`。
  - `age_engine_leaf_codegen_probe` — 模块 03 S1a 的 V1 叶函数生成探针（`tests/`），用**显式 ABI** + `FunctionEntry` + `CodeRange` + 手写字节断言 symbol/声明/定义（base 首参）与“生成函数体内无 `g_base`/`set_base`”、SSA 形态（含零值习语 `xor r,r`/`sub r,r`）与确定性，结构 prologue/epilogue 跳过，ABI/范围校验，以及分支/cmp·test/call/内存/窄宽/x87·SSE/rep·lock·段/未定义读/受限写/缺 ret/残留字节/空 code 的诊断码、EA 与原因且失败不产半成品；产物在 `out/bin/`。
  - `age_engine_v3_cfg_facts_probe` — 模块 03/02 V3 CFG 事实与 ABI 推断探针（`tests/`）：以嵌入的真实 `0x401000` compare body 作 V3 闭表夹具（期望由 x86 语义/V3 闭表手推，不读旧 emulator/AOT/`.lst`），断言 3 个 I32 栈参、2 个 normal return、CF/ZF flags、CFG 块/分支/循环、ESI/EDI 保存恢复、`exit_writes={EAX,ECX,EDX}`（不把保存恢复的 ESI/EDI 当 clobber）、V3 ABI 推断与 `FunctionTable` 分配；负例覆盖缺帧、未知 jcc、call、内存写、越界分支、未支持形态，以及 ABI 推断的 scope/栈参/返回数/帧未知/`entry_live_in`/saved-restored-clobber 拒绝与失败不改 `*out`；产物在 `out/bin/`。
  - `age_engine_v3_cfg_codegen_probe` — 模块 03 V3 CFG codegen 探针（`tests/`）：断言 base-first host 签名（`const std::uint8_t* base` + 3 个 guest `u32` 参数）与“生成函数体内无 `g_base`/`set_base`”、标签/两个 `return r_eax;`、guest ESI/EDI 局部保存恢复、`rd32`/`rd8` helper 发射、CF/ZF 活性（CF-only 夹具不出现 `f_zf`）、确定性、失败不改 `*out`；负例覆盖错误 ABI、未定义读、缺帧、未知 jcc、内存写与范围/`code_base` 不匹配；不编译 generated TU（真实 compare probe 负责编译/链接调用）；产物在 `out/bin/`。
  - `age_engine_v3_cfg_sar_probe_gen` / `age_engine_v3_cfg_sar_probe` — 模块 12/03 合成 V3 CFG **SAR-ZF** 夹具生成器与宿主探针（`tools/` + `tests/`；**SYNTHETIC fixture; not AGE.EXE; unrelated to any real AGE function; no real AGE bytes/pin/function discovery**）。夹具 `cmp eax,ecx; sar eax,31; jz zero; ...; two returns`：SAR count 31 写 CF+ZF（ZF=结果==0），前面的 cmp flags 被 SAR 覆盖；生成器走 03 V3 facts → 02 V3 ABI 推断 → `FunctionTable` → 03 V3 codegen，只写 `out/gen/v3_sar/v3_sar_leaf.{h,cpp}`；探针编译/调用 `lift_fn_65535_70002000(nullptr, x, ecx, unused)`（该夹具无 guest 内存读）断言 x=5/0/0x7FFFFFFF→0、x=0x80000000/0xFFFFFFFF→1（含 cmp ZF 与 SAR ZF 相反的用例）。只链 contracts + src include path（生成源 include header-only mem helper，但夹具无 guest 内存读）；CTest `age-engine-v3-cfg-sar`。
  - `age_engine_v1_leaf_probe` — 模块 12 V1 单叶端到端探针（`tests/`）：**SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE function; no real AGE bytes/pin/function discovery**；编译/链接 CMake 构建期生成的 `v1_leaf.cpp`，由 host 直接调用 `age::engine::generated::lift_fn_65535_70001000(nullptr)`（该叶无 guest 内存读）并断言返回 `15`（`mov eax,7; add eax,8; ret` 的 x86 整数语义手算）；只链接 `age_engine_contracts`（include path），不链接 `age_engine_gen`/Zydis/core；产物在 `out/bin/`。
  - `age-engine` — 产品入口可执行文件（`src/entry/`），产物在 `out/bin/`。
- **CLI 入口**：只提供 `--version` 与 `--help`；版本号取自 CMake `project(... VERSION ...)`。游戏/guest 运行逻辑不在入口实现。
- **CTest**：`age-engine-cli-version` 是最小 `--version` 可运行检查；`age-engine-contracts` 运行编译期契约探针；`age-engine-arena-e1` 运行模块 04 S1 的 arena 探针；`age-engine-va` 运行模块 04 S2 的 VA 管理器探针；`age-engine-mem-helper` 运行模块 04 S5 最小访存 helper 探针（`mem::rd8(base, ea)`/`rd32(base, ea)`，base 由调用方传入）；`age-engine-loader-pe` 运行模块 01 L0a 的 PE 读取夹具探针；`age-engine-loader-roots` 运行模块 01 L0b 的入口/导出根夹具探针；`age-engine-image-map` 运行模块 01 L1 的固定基址镜像映射夹具探针；`age-engine-abi-table` 运行模块 02 02-0 的 canonical ABI 数据/最小函数表探针；`age-engine-abi-inference` 运行模块 02 02-1 的从 `AbiFacts` 推断 leaf ABI 探针（首个竖切的最小 ABI 形状）；`age-engine-codegen-decode` 运行模块 03 S0a 的解码/分类探针；`age-engine-codegen-facts` 运行模块 03 S1b 的 V1 直线叶 `AbiFacts` 机器事实探针；`age-engine-leaf-codegen` 运行模块 03 S1a 的 V1 叶函数生成探针；`age-engine-v1-leaf` 运行模块 12 V1 的单叶生成→宿主编译→调用探针；`age-engine-v3-cfg-facts` / `age-engine-v3-cfg-codegen` 运行模块 03/02 V3 CFG facts/ABI 与 codegen 探针；`age-engine-v3-cfg-sar` 运行合成 V3 SAR-ZF 夹具编译/执行探针。它们都注册在根 `CMakeLists.txt` 最外层无条件位置（pure 档）；构建期生成器 `age_engine_v1_probe_gen` 自身不是 CTest。真实 AGE 探针 `age-engine-v1-real-leaf`、`age-engine-v2-real-leaf`、`age-engine-v2-real-memory`、`age-engine-v2-real-getter`、`age-engine-v3-real-compare`、`age-engine-v2-real-flag-compare`、`age-engine-v2-real-i64` 与真实 AGE 映射探针 `age-engine-image-map-real` 只在 `AGE_ENGINE_REAL_AGE_PATH` 指向的资产存在时注册（`if(EXISTS ...)` 内，资产条件）；缺资产时 configure 打 `STATUS` 且**不注册**这八个测试（不静默 skip）。构建期生成器 `age_engine_v1_real_probe_gen`、`age_engine_v2_real_probe_gen`、`age_engine_v2_real_memory_probe_gen`、`age_engine_v2_real_getter_probe_gen`、`age_engine_v3_real_compare_probe_gen`、`age_engine_v2_real_flag_compare_probe_gen`、`age_engine_v2_real_i64_probe_gen` 自身不是 CTest。

### 生成函数 host 签名（base 首参）

- 所有生成 guest 函数的 host 函数第一个参数都是 base（`const std::uint8_t* base`），其后才是 GuestAbi 的 guest 参数：V1 `u32 lift_fn_...(const std::uint8_t* base)`；V2 arithmetic/memory/flag `(const std::uint8_t* base, u32 a0[, u32 a1])`；V2 I64 `u64 lift_fn_...(const std::uint8_t* base, u32 a0)`（EDX:EAX → host `u64`）；V3 compare `(const std::uint8_t* base, u32 a0, u32 a1, u32 a2)`。base 是宿主指针，**不是** guest 参数/guest 值域的一部分，不进入 `GuestAbi`、guest 栈参数顺序、返回值或 cleanup。
- 生成函数体内不读取任何全局 base；内存读 helper 统一为 `age::engine::mem::rd8(base, ea)`/`rd32(base, ea)`（`src/core/mem_helper.h`），不再有 `g_base`/`set_base`。没有内存读的 leaf 也保持 base 首参（当前 probes 传 `nullptr`）。
- base 由调用方（未来的 invoker/运行期函数表）持有并传入；调用方应把 base 缓存在局部/callee-saved 寄存器或等价位置并跨 guest 调用复用。在调用点每次从全局重新加载 base 只会把 load 从生成函数搬到调用方，不构成 load 消除。当前没有产品 invoker/函数表条目携带 host 签名的实现，本仓的 base 传递只发生在 probe 调用点，**probe 不是产品 invoker，也不构成函数发现**。
- 当前生成的 guest 目标全部是叶函数；`base` 只有在叶函数内才能留在 host 参数寄存器。arm64 的 `x0`（以及通用 host 参数寄存器）是 caller-saved，跨 call 必须保存/重传；未来引入 call 或非叶生成函数时必须重新确定 base 的保存/传递方式（callee-saved 保存或新的传递约定），不能假设参数寄存器跨 call 存活。也正因此，base-first 的收益只在调用方缓存 base 时成立。
- 本批 helper 仅只读，参数为 `const std::uint8_t* base`；未来内存写 helper 需要 mutable base（`std::uint8_t*`）或明确的 write helper 签名，当前未实现。
- 验证条件与已测取舍（详见本批报告 `.tmp/age-engine/impl-base-first-signatures-report.md`，README 不复述读数）：当前目标全是 leaf；在调用方缓存 base 时，V2 memory 类有静态且已测的收益，V2 getter 与 V3 compare 没有可分辨的时间收益；调用方每轮 reload base 时 load 只是转移。不要把这套签名当作无条件提速。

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

### 固定基址 PE 镜像映射（01 L1）

`src/loader/image_map.{h,cpp}` 与 `src/loader/pe_image.{h,cpp}` 同属模块 01，编译进构建期静态库 `age_engine_gen`（该库 PRIVATE 链接 `age_engine_core` 以使用 04 `Arena`；产品 target 不链接）。命名空间 `age::engine::loader`。

- `map_pe_image(arena, image, module, out, error)` 消费已由 01 L0a 校验的 `PeImage`，在 04 `Arena` 中把镜像固定映射到 `image.image_base`：`Arena::reserveRegion`（`RegionKind::Image`、`fixed=true`、`fixedBase=ImageBase`、`size=SizeOfImage`、按 guest 页对齐）、`commit`（可写、新页清零）、拷贝 PE 头（`SizeOfHeaders`）与每节 `min(SizeOfRawData, VirtualSize)` raw 字节、按节属性应用页保护元数据（可执行/只读内容 `Prot::Read`，可写数据节 `Prot::ReadWrite`；头/间隙/尾部 `Read`）。BSS/尾部/间隙保持 `commit` 的零；PE 头、目录、节头原样保留（guest self-PE 扫描依赖）。
- 校验在触碰 `Arena` 之前完成：PE32/x86；`ImageBase` 非 0 且按 guest 页对齐；`SizeOfImage`/`SizeOfHeaders` 非 0；映射范围落在 04 用户窗口内；头字节在文件内且不超过 `SizeOfImage`；每节虚拟跨度在 `SizeOfImage` 内且不与 PE 头/其他节虚拟区间重叠；每个非空 raw 范围在文件内；映射 raw 取 `min(raw_size, vsize)`。任何校验失败返回 `false`、写出原因、`*out` 不变、不保留/提交任何页。
- 失败语义：固定基址 `reserveRegion` 失败即返回（不换基址、不重定位）；保留后若 `commit`/写/`protect` 失败，尽量 `releaseRegion` 归还范围，`release` 自身失败会在错误文本里记录（不假装成功）。成功后才写 `*out`（`base`/`size`/`module`）。`ImageMap` 不拥有范围、不持有 `Arena`、不暴露宿主指针（宿主侧验证用 `Arena::host(base)`），范围由调用方用 `Arena::releaseRegion(base)` 释放。
- 权限元数据记录在 04 页状态（`Arena::page`）；本片不设置 04 的 `image_code` 标志（S1 无置位接口）、不声称完成产品权限模型，也不扩 04 的用户态执行策略（宿主从不映射 arena 为可执行）。`Prot::Read` 只表示 guest 页状态，宿主仍可读。
- 不做：根/模块表注册、IAT 写槽/导入绑定、`.reloc` 解析或重定位（`has_reloc`/`dynamic_base` 仅作为事实保留，映射后字节保持文件原样）、pin、启动包装、线程、函数发现、V1 生成器集成、产品入口。
- 探针：`age_engine_image_map_probe`（夹具）与 `age_engine_image_map_real_probe`（真实 AGE，资产条件）见上；夹具覆盖 `raw_size > vsize` 的 raw padding 不映射与 `vsize > raw_size` 的零尾、BSS、导入槽保持文件原值、同基址二次映射返回 `RegionOverlap` 且不破坏首个映射。

## 构建

构建树固定为 `apps/age-engine/out`（预设 `binaryDir` 为 `${sourceDir}/out`）；同一棵树增量重建，不新建 `out-*` 树。

```bash
cd apps/age-engine
cmake --preset macos-arm64
cmake --build --preset macos-arm64
./out/bin/age-engine --version
./out/bin/age-engine --help
./out/bin/age_engine_va_manager_probe
./out/bin/age_engine_mem_helper_probe
./out/bin/age_engine_pe_probe
./out/bin/age_engine_loader_roots_probe
./out/bin/age_engine_image_map_probe
./out/bin/age_engine_image_map_real_probe      # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_abi_table_probe
./out/bin/age_engine_abi_inference_probe
./out/bin/age_engine_codegen_facts_probe
./out/bin/age_engine_leaf_codegen_probe
./out/bin/age_engine_v3_cfg_facts_probe
./out/bin/age_engine_v3_cfg_codegen_probe
./out/bin/age_engine_v3_cfg_sar_probe
./out/bin/age_engine_v1_leaf_probe
./out/bin/age_engine_v1_real_leaf_probe          # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v2_real_leaf_probe          # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v2_real_memory_probe        # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v2_real_getter_probe        # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v3_real_compare_probe       # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v2_real_flag_compare_probe  # 仅当真实 AGE 资产存在时构建
./out/bin/age_engine_v2_real_i64_probe          # 仅当真实 AGE 资产存在时构建
ctest --test-dir out -R age-engine-cli-version --output-on-failure
ctest --test-dir out -R age-engine-contracts --output-on-failure
ctest --test-dir out -R age-engine-arena-e1 --output-on-failure
ctest --test-dir out -R age-engine-va --output-on-failure
ctest --test-dir out -R age-engine-mem-helper --output-on-failure
ctest --test-dir out -R age-engine-loader-pe --output-on-failure
ctest --test-dir out -R age-engine-loader-roots --output-on-failure
ctest --test-dir out -R age-engine-image-map --output-on-failure
ctest --test-dir out -R age-engine-image-map-real --output-on-failure   # 仅当资产存在时注册
ctest --test-dir out -R age-engine-abi-table --output-on-failure
ctest --test-dir out -R age-engine-abi-inference --output-on-failure
ctest --test-dir out -R age-engine-codegen-facts --output-on-failure
ctest --test-dir out -R age-engine-v1-leaf --output-on-failure
ctest --test-dir out -R age-engine-v1-real-leaf --output-on-failure   # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v2-real-leaf --output-on-failure   # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v2-real-memory --output-on-failure # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v2-real-getter --output-on-failure # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v3-real-compare --output-on-failure # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v2-real-flag-compare --output-on-failure # 仅当资产存在时注册
ctest --test-dir out -R age-engine-v2-real-i64 --output-on-failure          # 仅当资产存在时注册
```

Windows x64：

```bash
cd apps/age-engine
cmake --preset windows-x64
cmake --build --preset windows-x64
out\bin\age-engine.exe --version
```

> Windows 口径：`windows-x64` 预设以 `clang-cl` 作为**初始、可改**的编译器选择；参考编译器尚未由用户冻结，且该预设尚未在 win 上实测，不得把 `clang-cl` 当成已冻结结论。冻结/实测后以预设与本节同步为准。

### canonical ABI 数据模型 / 最小函数表（02-0）

`src/abi/abi_model.h` 与 `src/abi/function_table.{h,cpp}` 是模块 02 的 02-0 落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::abi`。`AbiClass`、`RetKind`、`Reg`、`Location`、`GuestParam`、`ReturnDesc`、`Cleanup`、`GuestAbi`、`CodeRange`、`RangeRole`、`FnKind`、`FunctionEntry` 按设计 02 §4.1 的字段名/语义定义 V1 子集（`RangeRole` 本片只落 `NormalBody`；`FnKind` 声明设计词汇，本片只构造 `GuestFunction`）；本片不声明、也不伪造推断来源（`Confidence`/`ParamSource`/`Evidence`）、varargs/sret/fastcall、EH 窗口、host lowering/invoker、ABI 兼容集合等未实现字段。

- **调用方提供的 ABI**：`GuestAbi` 由调用方提供：可以是显式 ABI（02-0/探针/后续集成步骤构造），也可以是 02-1 从 03 `AbiFacts` 推断出的 leaf ABI（首个竖切的最小 ABI 形状）；`FunctionTable` 不关心来源、自身不推断。0 个参数、I32/EAX 返回、`this_unused`、cleanup/`ret_imm_bytes`、writes 均可表达。文本/名字只作诊断，不参与 ABI 选择。
- **纯映射**：`make_function_entry(desc, abi, ranges, fn_id, abi_id, out, error)` 把 `ModuleFnDesc` 的 ea/module/rva 与 root 字段原样带入，`guest_fn32 = ea`，kind = `GuestFunction`，`is_root = true`，`this_unused = abi.this_unused`。`exported` 在 02-0 定义为“该 root 描述符本身是 Export 根”（`root_kind == Export`），不按名字文本推断；入口根兼 PE 导出的边角留给后续 manifest/export 事实。纯 `make_function_entry` 的 `export_name` 是调用方非拥有指针（调用方负责名称存活）。
- **export_name 生命周期**：`ModuleFnDesc.export_name` 只保证注册调用期间有效；`FunctionTable::insert` 会把名字复制进表内稳定存储（`std::deque<std::string>`），表项的 `export_name` 指向该副本，不依赖 `PeImage` 活到表之后。
- **canonical ABI 作用域**：本构建只允许一个由 02 拥有的 canonical ABI 表；`FunctionTable` 是唯一 AbiId 分配者，03/10/11 只消费 02 给出的 `AbiId`/ABI，不各自建表。本片不拆独立 `AbiTable`；若将来需要多表，必须先提取共享 canonical 表/上下文，不能各自分配 AbiId。
- **最小确定性函数表**：`FunctionTable::insert` 按插入顺序分配 FnId（从 1 开始），按 AbiKey 结构相等首次出现顺序分配 AbiId（从 1 开始）。AbiKey 是结构比较，不是地址或哈希：包含 `arg_area_mode`、`params_count`、参数 `cls/size/is_this` 与完整 `Location`、返回 `kind/value_cls/regs`；不含 `ret.width_bits`（按设计 ret 键），比较完整 `Location`（含 `size`/`reg_hi`）是对设计键描述的保守扩展；`this_unused`/`this_loc`/cleanup/writes/`name_hint` 不进 AbiId。表内 `canonical_abis_` 只是私有的形状缓存（保存该 key 首次出现的完整 `GuestAbi`），per-target 字段不因此成为 canonical，也不对外暴露。重复 `guest_fn32`/EA 或非法输入返回 false 且不改变表；`find_by_fn32`/`find_by_ea` 精确查找，miss 返回 `nullptr`。
- **校验**：root EA 非 0；至少一个 `CodeRange`，且每个 range 非空、属于同一模块、role 为 `NormalBody`；入口 EA 必须是一个 `NormalBody` range 的起点；`params_count == params.size()` 且 `params[i].index == i`。`rva` 原样带入；`ea == fixed base + rva` 的核对需要 01/12 的模块表，不属于本片。
- **本片不做**：`register_module_functions` 根注册、函数发现/extent 恢复、ABI 自动推断（02-1，见下节）、调用点解析、T0–T5、合成 `guest_fn32`、Invoker、运行期派发/EH/varargs/sret/fastcall 识别、跨模块 shim/CRT。`FunctionTable` 是构建期内存数据表，不是运行期注册/派发路径。`FunctionEntry.name_hint`、多值 `RangeRole`、仅存 AbiKey 形状的 canonical 存储等为后续/deferred 项；`FnId == 0` 是 02-0 实现约定（设计未定义 FnId 哨兵），`AbiId == 0` 是设计的 unknown 哨兵。

### 从 `AbiFacts` 推断 leaf ABI（02-1；首个竖切的最小 ABI 形状）

`src/abi/abi_inference.{h,cpp}` 是模块 02 的 02-1 落点，编译进构建期静态库 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::abi`。`infer_leaf_abi_from_facts(const codegen::AbiFacts&, guest_ea function_ea, GuestAbi* out, Diagnostic* diagnostic)` 只消费 03 S1b 已分析的 V1 `AbiFacts`（`src/codegen/abi_facts.h`），不重解码、不做函数发现/CFG/flags/完整 ABI/代码生成，也不建函数表项。输出是 **body-only inferred**（设计 02 §2.4.3 第 6 步的 body-only `inferred`，不是 `confirmed`）：只来自 V1 `AbiFacts` 子集，没有调用点/原型/接口佐证，本切片的 `GuestAbi` 也没有 `Confidence`/`ParamSource`/`Evidence` 字段，不能当作 `confirmed` 或完整 ABI。`function_ea` 只写进诊断 `fn_ea` 并做保留值 0 的身份防御（与 03/`FunctionTable` 一致）；非 0 EA 不改变推断规则或产出的 ABI，不把函数名/导出名/EA 当 ABI 来源。

- **输入前提（全部由 facts/身份验证，不猜）**：`function_ea != 0`（0 是保留的 null `guest_fn32`）；`scope == V1StraightLineLeaf`；`frame_unknown == false` 且 `stack_base_model == NoStackAccess`；`stack_arg_reads`、`arg_address_taken` 为空；`entry_live_in` 为空（本片不推断 ECX/EDX/其他寄存器参数，EBP 永不当参数）；`normal_returns` 恰一条、`tail_jump == false` 且 `ret_imm_bytes == 0`（非 0 只说明 callee 弹 N 字节；本片没有 `stack_arg_bytes` 事实做设计 02 §2.4.3 的栈参交叉校验，因此拒绝而不是猜 `Callee` cleanup 或 `stack_bytes_conflict`）；`exit_writes` 含 `EAX`（该切片的 I32/EAX 返回标记）。任何一条不满足即失败。
- **输出 ABI**：`id = 0`（`FunctionTable` 分配）；`arg_area_mode = Direct`；`this_loc = Location{}`（`Kind::None`）；`this_unused = true`；`params_count = 0`、`params` 空；`ret = {I32, I32, {EAX}}`、`width_bits = 32`；`cleanup = {Caller, 0, unique_ret=true, normal_ret_count=1}`（plain `ret`；非 0 ret imm 已拒绝）；`writes = facts.exit_writes`（原样复制，含非 EAX GPR）。非 EAX 写只记 `writes`，不据 EDX 等推断 I64/其他返回类。
- **未分析字段**：`AbiFacts` 未声明的 `saved_restored`/`call_sites`/`tail_targets`/`byval_copy_shape`/`frame_local_aliases`/`eh_region`/`flags_cross_call`/`address_taken`/`function_pointer_uses`、`NormalReturn` 的返回输出位置/定义来源、`NoStackAccess` 之外的帧模型均不当作事实；`exit_writes` 只用于 EAX 返回存在性与 `writes`，不是完整返回输出/定义来源的替代。
- **诊断/失败**：共享 `age/contracts/diagnostic.h`，`phase="analyze"`、`code="gen.abi_missing"`、`severity="error"`、`fn_ea=function_ea`，`form`/`reason` 点明失败前提（`abi_result`/`function_ea`/`facts_scope`/`facts_frame_unknown`/`facts_stack_base_model`/`facts_stack_arg_reads`/`facts_arg_address_taken`/`facts_entry_live_in`/`facts_normal_returns`/`facts_tail_jump`/`facts_ret_imm_bytes`/`facts_exit_writes`）。`out == nullptr` 被拒绝；失败时 `*out` 完全不变（不产半成品），成功时 `*diagnostic` 不变。
- **V2 补充**：同一文件另提供 probe-only `infer_v2_simple_frame_abi_from_facts`，只消费 `V2SimpleFrameLeaf` facts，推出 2 个 I32 栈参的 cdecl 形状（见「真实 AGE V2 simple-frame 探针」）；V1 推断函数/行为不变。
- **本片不做**：函数发现/extent/CFG/SSA/flags、栈参/寄存器参/`this` 推断、`void`/`I64`/FP/其他返回类、尾跳/透传、非 0 `ret_imm`/`stack_arg_bytes` 交叉校验、varargs/sret/fastcall/usercall、EH 窗口、调用点解析、`Confidence`/来源字段、12 生成器/工具接入（02-1 库本身不接触 12 工具；V1 生成器消费其推断结果见「V1 生成管线探针」）、修改 `abi_facts.{h,cpp}` 或 03 codegen、产品 target 链接 `age_engine_gen`/Zydis。`tests/abi_inference_probe.cpp` 只用 03 事实/手写字节/结构不变量（不设 oracle、不读游戏/存档、不跑全量）。

### 指令解码 / 归一化 IR（03 S0a）

`src/codegen/` 是模块 03 的 build-time 解码/IR/分类落点，编译进 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::codegen`。公开头（`src/codegen/*.h`）不 include / 暴露任何 Zydis 类型；只有 `decode.cpp` include Zydis 头文件。

- `decode_instruction(std::span<const u8>, guest_ea)` 把一段 guest 字节解码为归一化 `DecodedInsn`（EA/length/raw/op/至多 3 个可见操作数/操作数与地址宽度/rep·lock·段覆盖/条件码/BranchKind 与直接目标），或返回结构化 `DecodeError`（含 EA、可用字节、Zydis 状态与原因）。Zydis 模式固定为 `ZYDIS_MACHINE_MODE_LEGACY_32` + `ZYDIS_STACK_WIDTH_32`（真正的 x86-32，不是 long-mode 兼容子模式）。空输入、截断、非法编码、超过 15 字节、可见操作数 >3 都显式失败，不补 0、不截断操作数。
- `classify_v1` 对 V1 闭表分类并给出 `FlagsFacts`（读/写/未定义位掩码）；未覆盖的指令/形态返回共享 `Diagnostic`（`phase="analyze"`，code 为 `gen.decode_error` / `gen.op_unclassified` / `gen.form_unsupported` / `gen.esp_unsupported`）。分类失败不静默跳过、不 no-op、不回退到任何运行期语义。
- ESP/EBP 的读/写/取址只允许出现在已识别结构形态（`push/pop ebp`、`mov ebp,esp`、`mov esp,ebp`、`sub esp,imm8/imm32`、`leave`、`ret`）；值形态或其他未识别使用报 `gen.esp_unsupported`。`sub esp,imm` 的 guest ESP 更新由结构处理剥离，但其 `FlagsFacts` 仍记录 x86 SUB 写入的六个算术 flags，不静默清 0。
- S0a 不做 CFG/SSA/lowering/ABI facts/函数发现；V1 允许表以 `src/codegen/classify.cpp` 的闭表为准，`tests/codegen_decode_probe.cpp` 以 SDM 手算期望覆盖允许形态与负例；期望值不取自旧 emulator、`.lst` 或 `.c`。

### V1 叶函数生成（03 S1a）

`src/codegen/leaf_codegen.{h,cpp}` 是模块 03 的 S1a 落点，编译进 `age_engine_gen`（产品 target 不链接，也不依赖 Zydis 头）；命名空间 `age::engine::codegen`。`generate_leaf_function(const abi::FunctionEntry&, std::span<const u8> code, guest_ea code_base, LeafCodegenResult*, Diagnostic*)` 把**调用方提供的 ABI**（显式输入或由 02 从 `AbiFacts` 推断；本 S1a 自身不推断）加一个 guest 字节区间生成为两个供 12 包装的片段：`declaration`（`u32 lift_fn_<module_id>_<8hex>(const std::uint8_t* base);`）与 `definition`（`u32 lift_fn_<module_id>_<8hex>(const std::uint8_t* base) { ... return <EAX SSA 值>; }`），`symbol` 为 `age::engine::generated::lift_fn_<module_id>_<8hex>`（模块 id 十进制 + EA 小写 8 位十六进制，例 module=42、EA=0x1234abcd → `lift_fn_42_1234abcd`；多模块/EA 重叠时不撞源码符号；名字/导出名/`name_hint` 不参与 ABI 或行为选择）。片段不含 include、文件路径、namespace 包裹、时间或随机数据；类型只用 `u32` 与 base 指针元素类型 `std::uint8_t`；当前是普通 external-linkage 函数、**不带 `static`/`noexcept` 等属性**，12 包装时统一决定并保持声明/定义一致（本片不声称片段已带 Stage0 `noexcept`）。

- **V1 闭表**：结构（跳过，不生成 guest ESP/EBP 状态）`nop`、`push ebp`、`pop ebp`、`mov ebp,esp`、`mov esp,ebp`、`sub esp,imm8/imm32`、`leave`、`ret`/`ret imm16`；值 `mov r32,r32`、`mov r32,imm32`、`add/sub/and/or/xor r32,r32`/`r32,imm`（其中同一非 ESP/EBP 32 位 GPR 的 `xor r,r`/`sub r,r` 是零值习语）。其余一律 `Diagnostic`（不 no-op）：`cmp`/`test`、所有 `jmp`/`jcc`、call/间接、内存操作数、8/16/64 位、x87/SSE/MMX、rep/lock/段覆盖、trap/int 与其他结构；V1 不建模 flags（无消费者），不把 flags 当返回/调用值。
- **SSA/寄存器规则**：每条值指令产生一个只赋值一次的 `const u32 vN` 局部；函数体无任何可变 guest 寄存器（不生成 `eax`/`ecx` 等宿主变量或寄存器文件），算术为无符号 32 位回绕。入口八个 GPR 全部未定义；读未定义 GPR → `gen.undef_value_use`；只允许写 EAX/ECX/EDX，写 EBX/ESI/EDI 或任何 ESP/EBP 值操作 → `gen.form_unsupported`（V1 leaf 限制，不改 ABI）。零值习语（与 S1b `src/codegen/abi_facts.cpp` 的 `is_zeroing_idiom` 同判定；设计 02 §2.4.3）不读源/目的、不要求 GPR 已定义，生成 `const u32 vN = 0u;` 并写目的；`xor eax,ecx` 等不同寄存器仍按 RMW 读两侧，`xor edi,edi` 仍受写限制。零值只是值事实，flags 仍不建模。
- **ABI/范围校验**：ABI 身份必须到场且一致：`entry.abi_id != kUnknownAbi`（0）且 `entry.abi.id == entry.abi_id`，否则 `gen.abi_missing`；形状必须为 0 参数（`params_count == 0` 且 `params` 为空）、`ArgAreaMode::Direct`、`RetKind::I32`/`AbiClass::I32`、`ReturnDesc.regs == {EAX}`、`width_bits == 32`，否则 `gen.abi_missing`。`entry.ea` 必须非 0（0 是保留的 null `guest_fn32`），`FunctionEntry.ranges` 必须恰一个 `NormalBody` range、`begin == entry.ea`、`end - begin == code.size()`、`code_base == entry.ea`，否则 `gen.layout_mismatch`。`ret imm16` 与 `abi.cleanup.ret_imm_bytes` 必须一致（含 plain `ret` 的 0），否则 `gen.layout_mismatch`；`ret imm` 仅作元数据，不生成 guest 栈清理。`ret` 时必须有当前 EAX 值（否则 `gen.undef_value_use`），且范围必须止于 `ret`（残留字节 `gen.form_unsupported`）；缺 `ret` 为 `gen.form_unsupported`；空 code 为 `gen.decode_error`。
- **诊断/失败**：用共享 `age/contracts/diagnostic.h`（`phase="emit"`，最终由 12 统一），带 `fn_ea`/`insn_ea`/`mnemonic`/`form`/`reason`；code 用设计 03 §5.1 的 `gen.decode_error`/`gen.op_unclassified`/`gen.form_unsupported`/`gen.undef_value_use`/`gen.abi_missing`/`gen.layout_mismatch`，不另建错误体系。失败时 `*out` 不修改（不产半成品），`*diagnostic`（非空时）填写；成功时 `*diagnostic` 不修改。
- **本片不做**：12 的生成管线/文件落盘/namespace 包装/CMake/宿主编译与链接、PE/函数发现、ABI 推断/ABI facts、CFG/SSA 全量、flags 活性/计算/物化、调用/内存/x87/SSE/helper 发射；不读游戏/存档；产品 target 不链接 `age_engine_gen`/Zydis。`tests/leaf_codegen_probe.cpp` 以显式 ABI 与手写字节/结构不变量检查（不编译生成源、不设 oracle/全量）。

### V1 直线叶 AbiFacts 机器事实（03 S1b）

`src/codegen/abi_facts.{h,cpp}` 是模块 03 的 S1b 落点，编译进 `age_engine_gen`（产品 target 不链接）；命名空间 `age::engine::codegen`。`analyze_leaf_facts(std::span<const u8> code, guest_ea code_base, guest_ea function_ea, AbiFacts*, Diagnostic*)` 只对**一个 V1 直线叶子**做机器事实分析：输入是调用方（12/夹具）给的原函数区间字节，不做函数发现；要求 `function_ea != 0`、`code_base == function_ea`、区间非空且恰以 near `ret`/`ret imm16` 结束、无尾部字节。

- **子集边界**：`AbiFacts` 是 V1 最小子集，**不是完整 S1**。`scope` 默认 `Unanalyzed`，只有成功分析才设为 `V1StraightLineLeaf`。声明字段为 `entry_live_in`（入口读前未写的 GPR，用 02 的 `Reg`/`RegSet`）、`exit_writes`（带 `ret` 时已定义的 GPR）、`normal_returns`（`ea`/`ret_imm_bytes`/`tail_jump`；本片 tail 恒 false）、`stack_base_model`（只落 `NoStackAccess`/`Unknown`）、`frame_unknown`、`stack_arg_reads`（本轮空，留结构）、`arg_address_taken`（本轮空）。`saved_restored`/`call_sites`/`tail_targets`/`byval_copy_shape`/`frame_local_aliases`/`eh_region`/`flags_cross_call`/`address_taken`/`function_pointer_uses`、`NormalReturn` 的返回输出位置/定义来源（及各返回点定义来源）、EBP/ESP/FPO/fuzzy-sp/EH 帧模型**不声明、不伪造默认**；消费方必须把未声明事实当作未分析/未知，而不是“没有”。`exit_writes` 不是完整返回输出/定义来源事实的替代品。
- **闭表**：解码/分类用现有 `decode_instruction`/`classify_v1`；结构形态 `nop`（单字节 `0x90`）、`push ebp`、`pop ebp`、`mov ebp,esp`、`mov esp,ebp`、`sub esp,imm8/imm32`、`leave`、`ret`/`ret imm16` 结构跳过，不计入 EBP/ESP live-in 或 exit-writes；值形态仅 32 位 GPR `mov r32,r32`/`r32,imm32` 与 `add/sub/and/or/xor r32,r32`/`r32,imm`。`cmp`/`test`、分支/call、内存、8/16/64 位、x87/SSE/MMX、rep/lock/段覆盖、trap/int 等一律共享 `Diagnostic`。
- **寄存器事实**：读未定义 GPR **不失败**；某 GPR 第一次在写之前被读到就进入 `entry_live_in`，之后读不再影响它。`xor r,r`/`sub r,r`（同一非 ESP/EBP 32 位 GPR）是清零习语，不读任何寄存器，只把目的寄存器记入 `exit_writes`；`xor eax,ecx` 等不同寄存器仍读两侧。任意非 ESP/EBP GPR 都可写并进入 `exit_writes`（EBX/ESI/EDI/EDX 也记录，供 02 判断；不套用 codegen S1a 的“只写 EAX/ECX/EDX”限制）。直线路径；`exit_writes` 只记录本函数写过的 GPR，不因 `entry_live_in` 或结构 EBP/ESP 记入。
- **明确事实 / 帧边界**：只接受无显式内存操作数的形态，因此 `stack_arg_reads`/`arg_address_taken` 恒空，`normal_returns` 恰一条且 `tail_jump = false`（`ret imm16` 的立即数写入 `ret_imm_bytes`）。**纯值/nop + `ret`** 叶子才输出 `stack_base_model = NoStackAccess`、`frame_unknown = false`；出现任何结构帧形态（`push/pop ebp`、`mov ebp,esp`、`mov esp,ebp`、`sub esp,imm`、`leave`；`ret` 不算）时输出 `Unknown` + `frame_unknown = true`，因为本片没有 03 帧分析、没有 05 `FramePlan`，不声称帧模型已知（这不等于“无栈访问”）。
- **诊断/失败**：共享 `age/contracts/diagnostic.h`，`phase="analyze"`，带 `fn_ea`/`insn_ea`/`mnemonic`/`form`/`reason`；code 用 `gen.decode_error`/`gen.op_unclassified`/`gen.form_unsupported`/`gen.esp_unsupported`/`gen.layout_mismatch`（`function_ea == 0` 或 `code_base != function_ea`）。失败时 `*out` 完全不修改（无半成品）；成功时完整写入所有字段、`*diagnostic` 不修改。
- **本片不做**：ABI 推断/`GuestAbi` 构造（02-1）、02/12 集成、函数发现/extent、03 帧分析/05 `FramePlan` 连接、CFG/SSA/flags、`saved_restored`/EH/call/tail/varargs/sret 分析、代码生成；不改 `leaf_codegen` 行为（零值习语判定已在 S1a 侧对齐）、不改 01/02/共享契约、不读游戏/存档；产品 target 不链接 `age_engine_gen`/Zydis。`tests/abi_facts_probe.cpp` 只用自造手写字节与结构不变量（不设 oracle、不跑全量）。

### V1 生成管线探针（12；probe-only）

`tools/v1_probe_generator.cpp` 是模块 12 的 V1 单叶生成管线探针的构建期工具（target `age_engine_v1_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v1_probe_gen <output-dir>`，不是 CTest、不被产品链接）；`tests/v1_leaf_probe.cpp` 是宿主探针（target `age_engine_v1_leaf_probe`，只链接 `age_engine_contracts`）。本片是 **probe-only**，且夹具是 **SYNTHETIC probe fixture; not AGE.EXE; unrelated to any real AGE function; no real AGE bytes/pin/function discovery**：只为单个合成 Entry 叶函数打通「01 解析/根 → 03 `analyze_leaf_facts` → 02 `infer_leaf_abi_from_facts`/函数表 → 03 生成片段 → CMake 构建期生成 → 宿主编译/链接 → host 调用」，不是通用生成器，也不进入产品运行期。

- **合成 PE（内存构造，不落库）**：PE32 x86 EXE，ImageBase `0x70000000`，entry RVA `0x1000`（EA `0x70001000`），合成 module id/owner `65535`，一个 `.text` 可执行 raw 节，代码字节 `B8 07 00 00 00 83 C0 08 C3`（`mov eax,7; add eax,8; ret`），无导入/导出/TLS。生成器要求 `parse_pe_image`/`collect_pe_roots` 接受它，且 root 恰好一个 `Entry`（module id `65535`、owner `65535`）；数量/类型/身份不符即打印共享 `Diagnostic` 并非零退出。该 PE 是内存构造的合成夹具，不是 AGE.EXE，也不是任何真实 AGE 函数/地址。
- **ABI 推断 + 范围**：代码字节从 PE 的 `.text` 读取；生成器先对这段代码调 03 `analyze_leaf_facts(code, code_base, 0x70001000, &facts, &diag)` 取得 V1 `AbiFacts`，再调 02 `infer_leaf_abi_from_facts(facts, 0x70001000, &inferred_abi, &diag)` 得到 ABI；任一失败打印共享 `Diagnostic` 并非零退出。生成器不手工构造 `GuestAbi`、不保留显式/默认 ABI 旁路、不按 EA 或名字选择 ABI。用同一 `FunctionTable::insert(root, inferred_abi, NormalBody CodeRange)` 让表分配 FnId/AbiId/`abi.id`（ABI 身份来自表），再用 `find_by_ea(0x70001000)` 取回 `FunctionEntry` 交给 03。`CodeRange` 是 `[0x70001000, 0x70001009)`、module `65535`、`NormalBody`；函数发现仍未做，范围由夹具显式给出。
- **生成函数与命名**：`generate_leaf_function` 的 `symbol`/`declaration`/`definition` 被包装进 `namespace age::engine::generated`；符号为 `age::engine::generated::lift_fn_65535_70001000`。生成文件头注明 ABI 由 03 `AbiFacts`/02 inference 得到（AbiId 来自表，当前为 1）；source 直接使用 03 返回的 definition，12 只做 wrap/落盘。本片保持 external linkage、**不加 `static`**；Stage0 的 `static`/`noexcept`/wrap 由后续 12 正式管线统一决定，本片不声称已带。
- **构建期生成/落盘**：`age_engine_v1_probe_gen` 把 `v1_leaf.h` 与 `v1_leaf.cpp` 写到 `${CMAKE_BINARY_DIR}/gen/v1`（`out/gen/v1`，不入库）；`add_custom_command` 显式依赖生成器 target，生成源同时作为 V1 探针 target 的源文件，探针 target 还显式依赖生成 target。header 带 `#pragma once`、`#include "age/contracts/types.h"` 和 `namespace age::engine::generated` 中的 declaration；source include 生成的 header，并在同 namespace 放 definition；文件头有 `Generated ... do not edit` 与 synthetic/not-AGE 声明注释，不含时间/宿主路径/随机数，二进制固定 LF 换行，内容不变时不改 mtime。生成目录在 `out/` 下，不新建 `out-*`。
- **宿主探针**：`age_engine_v1_leaf_probe` 只链接 `age_engine_contracts`（include path），不链 `age_engine_gen`/Zydis/core；调用 `age::engine::generated::lift_fn_65535_70001000(nullptr)`（该叶无 guest 内存读）断言返回 `15`（`7 + 8`，x86 整数语义手算），失败打印并 exit 非 0。CTest `age-engine-v1-leaf` 在顶层无条件注册（pure 档）。合成 PE/探针不读游戏、存档或语料。
- **本片未做**：通用生成器、函数发现/extent、真实 AGE 字节、pin、镜像映射、运行期函数表、生成清单/manifest、Stage0/Full 产品模式、产品入口与运行期执行；ABI 推断扩展（寄存器/栈参数、I64/void/FP/EH、调用点解析）不在本片；不改变 01/02/03 既有行为，不改 vcpkg/SDL。

### 真实 AGE V1 叶探针（12；probe-only）

`tools/v1_real_probe_generator.cpp`（target `age_engine_v1_real_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v1_real_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v1_real_leaf_probe.cpp`（target `age_engine_v1_real_leaf_probe`，只链接 `age_engine_contracts`）是真实 AGE 的单叶端到端探针；`age_engine_v1_leaf_probe` 的合成夹具说明保留不变，两套生成物互不替代。

- **资产与门**：资产路径由 cache 变量 `AGE_ENGINE_REAL_AGE_PATH` 给出，默认仓库内 `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`（只读，不在本片写入 `corpus/**`）。configure 时 `if(EXISTS ...)`：存在才定义 generator/target/CTest；缺失时 `message(STATUS ...)` 且不注册 `age-engine-v1-real-leaf`（不产生“跳过即通过”）。生成器用 01 `load_pe_file` 解析真实资产，要求 PE32/x86、ImageBase `0x400000`、有 executable 且 raw-backed 的 `.text`，并打印/记录 asset SHA-256。
- **probe-only 选取（不是产品函数发现/root 分类）**：扫描**非 executable 节**的 raw 字节，按 4 字节对齐的小端字（4-byte aligned）看绝对 32 位值，落在任一 executable 节虚拟地址范围内的值加入候选（未对齐 4 字节窗口不扫描）；去重后按 EA 升序尝试。每个候选先从真实 PE 字节线性解码到第一个 plain `ret`（遇 decode/classify 失败、分支或 `ret imm16` 即放弃该候选），再把该精确区间送进 03 `analyze_leaf_facts` → 02 `infer_leaf_abi_from_facts` → `FunctionTable::insert`/`find_by_ea` → 03 `generate_leaf_function`；并要求 03 `AbiFacts`/02 推断接受、无帧结构（`NoStackAccess`/`frame_unknown=false`）、普通 `ret`、语义上 EAX 返回 0（对 V1 32 位 GPR 做通用常量求值，涵盖 `xor/sub r,r` 清零习语与 `mov r32,0` 等，不写死字节串/EA/名字）。取**最低 EA** 满足者；无解打印共享 `Diagnostic` 并非零退出，无合成回退。该扫描/筛选是 probe-only 夹具，不是产品函数发现或最终 root 分类；不做 CFG/完整 ABI/其他根。
- **真实 root/身份**：用 `ModuleFnDesc` 作为 probe fixture 根：`ea=选中 EA`、`rva=ea-image_base`（核对 `image_base+rva==ea`）、`module_id=1`、`owner=1`、`root_kind=OtherAddressTaken`、`export_name=nullptr`、`ordinal=0`、`has_ordinal=false`。`module_id=1` 是 probe-only 的 AGE 主模块号（01 manifest/模块号分配未实现），**不是最终 manifest 结果**。
- **生成物**：`out/gen/v1_real/v1_real_leaf.{h,cpp}`（不入库）。symbol/declaration/definition 仍由 03 生成并包进 `namespace age::engine::generated`（如选中真实 `0x4D3DA0` 时符号为 `lift_fn_1_004d3da0`）；文件头写明 real AGE bytes、选中 EA、asset SHA-256、probe-only address-taken selection、not product function discovery、module id 1 probe assignment；不再写 synthetic/not-AGE。真实代码字节经 `PeImage::rva_to_file_offset` 取得，长度由精确 leaf 范围给出，不旁路合成字节，不用旧 emulator/AOT 语义。
- **宿主探针**：编译/链接生成源，调用选中符号并断言 `0`（x86 语义手算；不等于旧 emulator oracle）；只链接 `age_engine_contracts`，不链 `age_engine_gen`/Zydis/core。CTest `age-engine-v1-real-leaf` 在资产条件内注册（资产档；缺资产不注册）。
- **本片未做**：产品函数发现/最终 root 分类、CFG/完整 ABI、01 L1/pin/manifest/模块号分配、运行期表、产品入口、生成清单；不改 01/02/03 核心库、不改旧合成 V1 的 target/源。**本 V1 片不生成真实 AGE `0x401000` 函数**：该 EA 是当前资产 `.text` 起点/比较函数（只读两个指针、不写入），不是 memcpy，也不是 PE entry（entry RVA 是 `0xEDBDE`）；本次 V1 真实叶是 `0x4D3DA0`；`0x401000` 后续由独立 V3 CFG 探针生成（见 V3 章）。

### 真实 AGE V2 simple-frame 探针（12；probe-only）

`tools/v2_real_arith_probe_generator.cpp`（target `age_engine_v2_real_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v2_real_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v2_real_arith_probe.cpp`（target `age_engine_v2_real_leaf_probe`，只链接 `age_engine_contracts` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x4CC2D0` 的 probe-only V2 simple-frame 端到端探针。不改 V1 生成器/探针的语义与产物。

- **目标与 scope**：真实函数 `0x4CC2D0`（RVA `0xCC2D0`，16 字节 `push ebp; mov ebp,esp; mov eax,[ebp+8]; add eax,0xFFFFFFA0; xor edx,edx; div [ebp+0Ch]; pop ebp; ret`；语义为 `(u32(a1)-0x60)/u32(a2)`，32 位无符号除、EDX=0）。它是 probe-only 根种子，不是 Entry/Export，不是 address-taken 候选；`root_kind=OtherAddressTaken` 只是当前唯一可用 RootKind 占位，**不声称 address-taken 事实/最终 root 分类/产品函数发现**。module id `1`、owner `1` 也是 probe-only 的 AGE 主模块赋值（01 manifest/模块号分配未实现）。
- **V2 03 facts**：`analyze_v2_simple_frame_facts`（独立 `AbiFactsScope::V2SimpleFrameLeaf`，V1 不回归）只接受标准 EBP 帧 + 32 位 GPR 值形态 + `[ebp+positive]` 栈参数读取 + `div [ebp+positive]`（EDX 必须可证明为 0）；记录 `entry_live_in`/`exit_writes`（目标为 EAX+EDX）/`normal_returns`/`stack_arg_reads`（`ebp_relative` + 正 `ebp_disp`、宽度、读前未写；无具体 guest EBP 时 `address=0`）、`stack_base_model=EbpFrame`、`frame_unknown=false`。`div` flags 不物化、不当返回；写限制 EAX/ECX/EDX；不接受内存写/局部/其他内存基址、cmp/test、分支/call、窄宽/x87/SSE/MMX/前缀/非标准帧。它是 probe-only simple-frame，不是一般帧分析、05 `FramePlan`/alloca/局部取址/一般 guest 内存，也不是完整 03 S2/S3。
- **V2 02 inference**：`infer_v2_simple_frame_abi_from_facts` 从上述 facts 推出 cdecl 2 个 I32 栈参（`params[i].loc = Stack(stack_off i*4, size 4)`，`is_this=false`；顺序按地址升序）、`ArgAreaMode::Direct`、I32/EAX 返回、`Cleanup{Caller,0}`、`this_unused`、`writes=facts.exit_writes`；拒绝 live-in 寄存器、帧未知、非栈参、缺失/额外/非 `[ebp+8]/[ebp+0Ch]` 栈参、非零 ret imm、缺失 EAX 等，失败用共享 `Diagnostic`（`gen.abi_missing`）且不产半成品；不按函数名/EA/字节串选 ABI。V1 0 参推断路径保持原样。
- **V2 03 codegen**：`generate_v2_simple_frame_function` 输出 base-first host 签名的函数 `u32 lift_fn_... (const std::uint8_t* base, u32 a0, u32 a1)`（`base` 是调用方提供的宿主 arena 指针、不是 guest 参数；`[ebp+8]`→`a0`、`[ebp+0Ch]`→`a1`；不使用 guest 栈/宿主指针不进入 guest 值域），body 为 const SSA 算术；`div` 调 `age::engine::rt::div_u32_zero_edx`（`src/core/div_helper.h`，header-only；32 位无符号、除零显式 trap，非宿主 UB/SIGFPE）。V1 codegen 行为/测试保留。
- **生成物与宿主探针**：`out/gen/v2_real/v2_real_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/asset SHA-256/probe-only root seed/not product discovery/simple-frame 范围/ABI 摘要；source include `core/div_helper.h`。宿主探针调用 `lift_fn_1_004cc2d0(nullptr, 0x120, 3)` 等并断言返回 `0x40`、`(0x100,7)→0x16`（x86 整数语义手算，无旧 emulator oracle），只跑正常路径；`age-engine-v2-real-leaf` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、05 `FramePlan`/alloca、完整 03 S2/S3/CFG/flags 物化、Windows 实测（not_run）；V2 simple-frame 自身仍不接一般访存（一般 32 位读与 8 位 `movzx` 读由独立 V2 memory scope 处理；04 S5 只落最小 unchecked base-first `rd32(base, ea)`/`rd8(base, ea)`）；本 V2 simple-frame 片不生成/声称 `0x401000`（`0x4D7090` 由 V2 memory getter 探针生成；`0x401000` 由独立 V3 CFG 探针生成，见 V3 章），不改 `0x401000` 当前资产事实（`.text` 起点比较函数，不是 memcpy/entry）。

### 真实 AGE V2 memory simple-frame 探针（12；probe-only）

`tools/v2_real_memory_probe_generator.cpp`（target `age_engine_v2_real_memory_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v2_real_memory_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v2_real_memory_probe.cpp`（target `age_engine_v2_real_memory_probe`，链接 `age_engine_core` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x4E4BD0` 的 probe-only V2 memory simple-frame 端到端探针。不改 V1、V2 simple-frame `0x4CC2D0` 的生成器/探针语义与产物。

- **目标与 scope**：真实函数 `0x4E4BD0`（RVA `0xE4BD0`，21 字节 `push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax]; mov edx,[ebp+0Ch]; mov eax,[edx]; mov ecx,[ecx]; sub ecx,[eax]; mov eax,ecx; pop ebp; ret`；语义为 `u32(**a1 - **a2)`，flags 不被消费）。它是 probe-only 根种子，不是 Entry/Export；`root_kind=OtherAddressTaken` 有 address-taken 证据（`.text:0x004E4CAF` 的 `push 0x004E4BD0`，回调传给 `.text:0x004E4CBE` 的直接调用；父级证据为 `_qsort`），但仍是 probe-only seed，**不是产品函数发现/最终 root 分类**。module id `1`、owner `1` 是 probe-only AGE 主模块赋值。
- **V2 memory 03 facts/classifier**：新增独立 `AbiFactsScope::V2MemoryLeaf`、`classify_v2_memory` 与 `analyze_v2_memory_facts`；V1 与 `V2SimpleFrameLeaf` 闭表/行为不变。标准 EBP 帧 + 1 个 `[ebp+8]` 或 2 个 `[ebp+8]/[ebp+0Ch]` 栈参读 + 只读一般 guest 内存读 `[base+disp]`（base 为非帧 32 位 GPR、无 index、32 位地址宽）：32 位 `mov r32,[base+disp]`/`add/sub/and/or/xor r32,[base+disp]`，以及 8 位 `movzx r32, byte ptr [base+disp]`；无内存写/局部/LEA/取址/分支/call/div/FP/SSE/MMX/EH/前缀。`stack_arg_reads` 只记录 EBP 栈参槽，`[eax]/[ecx]/[edx]` 等一般读不误记；base GPR 按真实读计（未写入即读则记入 `entry_live_in`，含 `movzx` 的 base）；`exit_writes` 如实记录（`0x4E4BD0` 为 EAX/ECX/EDX，`0x4D7090` 为 EAX/ECX）。一般读不在该 facts 子集单列字段（与 simple-frame 的 `div` 一样由 codegen 重解码）；不是一般帧分析/05 `FramePlan`/完整 03 S2/S3。
- **V2 memory 02 inference**：`infer_v2_memory_abi_from_facts` 只消费 `V2MemoryLeaf` facts，按实际栈参读推出 1 或 2 个 I32 栈参 cdecl ABI（1 个 `[ebp+8]` → 1 个 `Stack(0, size 4)`，`0x4D7090`；2 个 `[ebp+8]/[ebp+0Ch]` → 2 个 `Stack(0/4, size 4)`，`0x4E4BD0` 保持）；1 参形态只接受 `[ebp+8]`，孤立 `[ebp+0Ch]` 拒绝；`ArgAreaMode::Direct`、I32/EAX、`Cleanup{Caller,0}`、`this_unused`、`writes=facts.exit_writes`；一般内存读不改变参数/返回类。V2 simple-frame 推断仍固定 2 参数；simple-frame 与 memory 推断各自只接受自己的 scope；失败共享 `Diagnostic` 且不产半成品；不按名字/EA/字节选 ABI。
- **V2 memory 03 codegen**：`generate_v2_memory_function` 输出 base-first host 签名：`u32 lift_fn_... (const std::uint8_t* base, u32 a0[, u32 a1])`（base 为调用方提供的宿主 arena 指针、不是 guest 参数；`[ebp+8]`→`a0`、`[ebp+0Ch]`→`a1`；无 guest 栈），32 位一般读发射为 `age::engine::mem::rd32(base, <u32 EA SSA>)`，`movzx` byte 读发射为 `static_cast<u32>(age::engine::mem::rd8(base, <u32 EA SSA>))`（显式零扩展）；EA 用 32 位回绕 `(base + disp)` 计算，没有宿主指针进入 guest 值域；`sub` 的 flags 不物化/不当返回；body 为 const SSA；失败不产半成品。V1 与 simple-frame codegen 行为/测试保留。
- **04 S5 最小 helper**：`src/core/mem_helper.h` 提供 unchecked base-first `rd8(const std::uint8_t* base, g32 ea)`/`rd32(const std::uint8_t* base, g32 ea)`（以及 `host(base, ea)`；`std::memcpy`，未对齐也不触发宿主 UB）；没有全局 `g_base`/`set_base`，生成函数与 helper 都不从全局加载 base。语义是 guest EA 加调用方提供的 base 读 8/32 位，只做最小 unchecked 读，不实现完整 04 S5 检查/fault，`FaultSink`/07 留后续；不新建第二套页表/Arena。单线程/probe-only。
- **生成物与宿主探针**：`out/gen/v2_mem/v2_mem_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/asset SHA-256/root 证据与 probe-only seed/not product discovery/V2 memory 范围/helper unchecked 边界；source include `core/mem_helper.h`。宿主探针初始化 04 Arena、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入、写两层指针数据并调用 `lift_fn_1_004e4bd0(base, a1, a2)`，断言 `0x10-0x20=0xFFFFFFF0` 与 `0x89ABCDEF-0=0x89ABCDEF`（手算 u32 语义，不用旧 emulator/AOT 或 `.lst` 作 oracle），只断言正常已映射路径；`age-engine-v2-real-memory` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、一般内存写/分支/call/div/FP/SSE/EH、05 `FramePlan`/alloca/局部取址、checked helper/07 故障桥、完整 03 S2/S3；Windows 实测（not_run）；本 V2 memory 片不生成/声称 `0x401000`（`0x4D7090` 由下面的 V2 memory getter 探针生成；`0x401000` 由独立 V3 CFG 探针生成，见 V3 章）。

### 真实 AGE V2 memory getter 探针（12；probe-only）

`tools/v2_real_getter_probe_generator.cpp`（target `age_engine_v2_real_getter_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v2_real_getter_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v2_real_getter_probe.cpp`（target `age_engine_v2_real_getter_probe`，链接 `age_engine_core` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x4D7090` 的 probe-only V2 memory simple-frame 端到端探针。不改 V1、V2 simple-frame `0x4CC2D0` 与 V2 memory `0x4E4BD0` 的生成器/探针语义与产物。

- **目标与 scope**：真实函数 `0x4D7090`（RVA `0xD7090`，14 字节 `push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax]; movzx eax, byte ptr [ecx+4]; pop ebp; ret`；语义为 `u32(*(u8*)((*(u32*)a0) + 4))`，flags 不消费）。它不是 Entry/Export；`.text:0x4D7650` 的 `E8 3B FA FF FF` 是直接 call（rel32 目标 `0x4D7090`），**没有 address-taken 证据**；`root_kind=OtherAddressTaken` 只是 probe-only 占位，**不声称 address-taken 事实/最终 root 分类/产品函数发现**；module id/owner `1` 也是 probe-only 赋值。
- **facts/ABI/codegen**：`analyze_v2_memory_facts` 记录 `stack_arg_reads` 1 项（`[ebp+8]`，32 位）、`entry_live_in={}`、`exit_writes={EAX,ECX}`；`infer_v2_memory_abi_from_facts` 由事实推出 1 个 I32 栈参；`generate_v2_memory_function` 生成 base-first `u32 lift_fn_1_004d7090(const std::uint8_t* base, u32 a0)`，body 依次为 `rd32(base, a0)`、`(v + 4)`、`static_cast<u32>(rd8(base, v + 4))` 并返回。`movzx` 只在 V2 memory scope 接受 `byte ptr [base+disp]`（V1/V2 simple-frame 拒绝），零扩展由 `rd8` 的 `u8` 结果到 `u32` 的显式转换表达；无内存写/div/分支/call/FP/SSE/MMX/lock/rep/段/EH/05 `FramePlan`。
- **生成物与宿主探针**：`out/gen/v2_getter/v2_getter_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/SHA/body/direct call 非 address-taken/probe-only seed/not product discovery/1 参 + `movzx` byte V2 memory 范围/helper unchecked 未接 07；source include `core/mem_helper.h`。宿主探针初始化 04 Arena、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入、准备 `a0 → [a0] = block`，调用 `lift_fn_1_004d7090(base, a0)` 断言 `block+4=0xAB` → `0xAB`、页尾未对齐 `block+4=0x80` → `0x00000080`（手算 u32 语义，不用旧 emulator/AOT 或 `.lst` 作 oracle），只断言正常已映射路径；`age-engine-v2-real-getter` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、内存写/分支/call/div/FP/SSE/EH、05 `FramePlan`/alloca/局部取址、checked helper/07 故障桥、完整 03 S2/S3；Windows 实测（not_run）；本 V2 memory getter 片不生成/声称 `0x401000`（`0x401000` 由独立 V3 CFG 探针生成，见 V3 章）。

### 真实 AGE V3 CFG compare 探针（12；probe-only）

`tools/v3_real_compare_probe_generator.cpp`（target `age_engine_v3_real_compare_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v3_real_compare_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v3_real_compare_probe.cpp`（target `age_engine_v3_real_compare_probe`，链接 `age_engine_core` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x401000` 的 probe-only V3 CFG 端到端探针。不改 V1/V2 生成器/探针的语义与产物。

- **目标与 scope**：真实函数 `0x401000`（RVA `0x1000`，`.text` 起点，118 字节 / `0x76`：标准 EBP 帧、3 个栈参 `[ebp+8]/[ebp+0Ch]/[ebp+10h]`、ESI/EDI 保存恢复、只读 32 位/8 位 guest 内存读、`cmp/test/add/sub/and/or/xor/sar`、CF/ZF `jcc`、循环、两处 `retn`（`0x40106F`/`0x401075`）；语义为长度受限有符号比较：相等返回 0，不等返回 `(diff >> 31) | 1`）。它不是 memcpy/Entry；`.text:0x401584` 是直接 call（`E8 77 FA FF FF` -> `0x401000`），只是 probe seed 证据，**不声称 address-taken 事实/最终 root 分类/产品函数发现**；`root_kind=OtherAddressTaken` 仅占位，module id/owner `1` 是 probe 临时赋值。
- **V3 CFG facts/ABI/codegen**：`analyze_v3_cfg_facts` 记录 3 个 EBP 栈参读、两条 normal return（`ret_imm` 均为 0）、`exit_writes={EAX,ECX,EDX}`、ESI/EDI `saved_restored`（保存/恢复 EA）、CFG 块/分支（含循环）、`flags_read=flags_written={CF,ZF}`、`frame_unknown=false`/`EbpFrame`；`infer_v3_cfg_abi_from_facts` 由事实推出 3 个 I32 栈参、I32/{EAX}、Caller/0、`this_unused`、`normal_ret_count=2` 与 writes；`generate_v3_cfg_function` 生成 base-first `u32 lift_fn_1_00401000(const std::uint8_t* base, u32 a0, u32 a1, u32 a2)`。codegen 校验 `GuestAbi.writes == facts.exit_writes`（saved/restored 的 ESI/EDI 不作为 clobber）；若 ESI/EDI 被写但没有对应 push/pop，事实会把该写如实记入 `exit_writes`/`writes`，V3 不自动修复。`base` 是首参宿主指针（不是 guest 参数），其后的 host 参数代表 guest 栈参；没有 guest 栈/ESP/EBP 值状态；guest ESI/EDI 因 host 函数无 guest 寄存器状态而建模为函数内 `u32` 局部（`push`/`pop` 变成局部保存/恢复，不伪造 guest 栈）；guest 内存读全部经 `age::engine::mem::rd32(base, ea)/rd8(base, ea)`（unchecked，无全局 base）；只物化被 CFG 消费的 CF/ZF 位（SAR count!=0 写 CF+ZF，ZF=结果==0；count==0 不改 flags）；两处 return 各自发射；标签 + `goto`/`if` + 局部变量，没有完整 SSA/phi 优化。无 call/内存写/局部/LEA/取址/FP/SSE/MMX/lock/rep/段/EH/05 `FramePlan`；不是完整 03 S2/S3。
- **生成物与宿主探针**：`out/gen/v3_compare/v3_compare_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/SHA/body/三栈参/两 returns/flags-CFG/ESI-EDI 保存恢复/helper unchecked/not product discovery；source include `core/mem_helper.h`。宿主探针初始化 04 Arena、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入、写 guest 数组，调用 `lift_fn_1_00401000(base, a0, a1, a2)` 并断言手算正常路径（相等 4/5 字节 → 0；首字节不同 → ±1；长度 <4；长度 5 第 5 字节不同 → ±1；长度 0；1024 字节大数组相等），只断言已映射正常路径；`age-engine-v3-real-compare` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、call/内存写/局部/取址/FP/SSE/EH、05 `FramePlan`/alloca、checked helper/07 故障桥、完整 03 S3/SSA/phi 优化；Windows 实测（not_run）；不改旧 V1/V2 生成物。

### 真实 AGE V2 flag straight-line compare 探针（12；probe-only）

`tools/v2_real_flag_compare_probe_generator.cpp`（target `age_engine_v2_real_flag_compare_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v2_real_flag_compare_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v2_real_flag_compare_probe.cpp`（target `age_engine_v2_real_flag_compare_probe`，链接 `age_engine_core` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x4D9AA0` 的 probe-only V2 flag straight-line 端到端探针。不改 V1、V2 simple-frame `0x4CC2D0`、V2 memory `0x4E4BD0`/`0x4D7090` 与 V3 compare `0x401000` 的生成器/探针语义与产物。

- **目标与 scope**：真实函数 `0x4D9AA0`（RVA `0xD9AA0`，真实 body **27 字节**：`55 8B EC 8B 45 08 8B 08 8B 55 0C 8B 02 8B 09 39 08 1B D2 F7 DA 8D 44 12 FF 5D C3`；任务文字写 26 字节，但给定字节序列与资产实际读取均为 27 字节，生成器按实际 27 字节核对；语义为 `2*(**second < **first)-1`，first 在 `[ebp+8]`、second 在 `[ebp+0Ch]`，u32 返回 1 或 `0xFFFFFFFF`，相等也返回 `0xFFFFFFFF`）。它不是 Entry/Export、无直接 call；`.text:0x4D9B85` 的 `push 0x004D9AA0`（`68 A0 9A 4D 00`）是 address-taken 证据，但仍是 probe-only root seed（module id/owner `1`、`root_kind=OtherAddressTaken`），**不是产品函数发现/最终 root 分类**；module/owner 1 是 probe 临时赋值。
- **V2 flag facts/classifier/ABI/codegen**：新增独立 `AbiFactsScope::V2FlagLeaf`、`classify_v2_flag`、`analyze_v2_flag_facts`；V1/V2 simple-frame/V2 memory/V3 原有闭表与行为不变（旧的 `sbb/neg/lea` 在这些旧 scope 仍按原有诊断拒绝）。标准 EBP 帧 + 恰好 2 个 I32 栈参 `[ebp+8]/[ebp+0Ch]` + 只读 32 位内存（`mov r32,[ebp+slot]`/`[base+disp]`、`cmp/test` 的只读内存操作数，含 `cmp [base+disp],r32`）+ `cmp/test/sbb/neg` + 32 位 `lea` 算术（base + index*scale + disp 常量，非帧 GPR，不产生内存读/取址）+ 1 个 normal return；`writes` 限 EAX/ECX/EDX（`0x4D9AA0` 退出写 EAX/ECX/EDX）；`flags_read={CF}`（sbb）、`flags_written={CF,ZF}`（cmp/test/sbb/neg）；无分支/CFG/call/内存写/局部/div/movzx/add-sub-logic/FP/SSE/MMX/前缀/EH/05 `FramePlan`。`infer_v2_flag_abi_from_facts` 由事实推出 2 个 I32 栈参、I32/{EAX}、`Cleanup{Caller,0}`、`normal_ret_count=1`、`this_unused`、`writes=facts.exit_writes`；flags 不进入 ABI/返回值。`generate_v2_flag_function` 生成 base-first `u32 lift_fn_1_004d9aa0(const std::uint8_t* base, u32 a0, u32 a1)`；内存读经 `age::engine::mem::rd32(base, ea)`，CF 只以 host `bool f_cf` 物化被 sbb 消费的位（未消费的 ZF 不物化），`sbb` 用 `lhs - rhs - static_cast<u32>(f_cf)` 的 u32 回绕，`neg` 用 `0u - value`，`lea` 用 u32 算术；生成函数体内无 `g_base`/`set_base`、无 guest 栈、无分支/goto/CFG。
- **合成测试**：现有 `abi_facts_probe` 增加 V2 flag classifier/facts 正负例（cmp mem、sbb CF 依赖/未定义 CF、lea 含/不含帧基址、两栈参缺失/多余、内存写、分支、call、add、movzx、neg mem、失败不改 `*out`）；`abi_inference_probe` 增加 2×I32 推断与 scope/栈参/返回/帧/`entry_live_in`/`arg_address_taken`/writes 负例、flags 不改变 ABI；`leaf_codegen_probe` 增加目标精确输出、无 `f_zf`、无内存消费时 flags 不物化、sbb CF 链、neg CF 被 sbb 消费、ABI writes 校验、失败不改 `*out`、base-first/无 `g_base` 断言。
- **生成物与宿主探针**：`out/gen/v2_flag_compare/v2_flag_compare_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/SHA/27 字节 body/address-taken 非 Entry/Export/无直接 call/probe-only seed/not product discovery/2 栈参 + 1 return + CF/sbb/neg/lea/helper unchecked/无 07/无写/无分支；source include `core/mem_helper.h`。宿主探针初始化 04 Arena、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入、写两层指针数据，调用后断言上述 7 组手算正常路径；`age-engine-v2-real-flag-compare` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、分支/call/CFG/内存写/局部/LEA 取址/div/movzx/add-sub-logic/FP/SSE/EH、05 `FramePlan`/alloca、checked helper/07 故障桥、完整 03 S2/S3；Windows 实测（not_run）；不改旧 V1/V2/V3 生成物。

### 真实 AGE V2 I64 straight-line 探针（12；probe-only）

`tools/v2_real_i64_probe_generator.cpp`（target `age_engine_v2_real_i64_probe_gen`，链接 `age_engine_gen`，用法 `age_engine_v2_real_i64_probe_gen <asset-path> <output-dir>`，不是 CTest）与 `tests/v2_real_i64_probe.cpp`（target `age_engine_v2_real_i64_probe`，链接 `age_engine_core` + header-only helper 的 `src/` include path）是真实 AGE 函数 `0x4D7100` 的 probe-only V2 I64 straight-line 端到端探针。不改 V1、V2 simple-frame `0x4CC2D0`、V2 memory `0x4E4BD0`/`0x4D7090`、V2 flag `0x4D9AA0` 与 V3 compare `0x401000` 的生成器/探针语义与产物。

- **目标与 scope**：真实函数 `0x4D7100`（RVA `0xD7100`，实际 body **135 字节** / `0x87`：`push ebp; mov ebp,esp; mov eax,[ebp+8]; mov ecx,[eax]; movzx eax,byte [ecx+0Dh]; cdq; shld edx,eax,8; push esi; shl eax,8; mov esi,eax; ...; pop edi; pop esi; pop ebp; ret`；任务文字写约 `[0x4D7100,0x4D7186)`/0x86=134 字节，实际 `.lst` 与资产在 `0x4D7186` 是 `retn`，故 body 为 135 字节，生成器按实际 135 字节核对）。语义为 `block = *(u32*)a0`，把 block offset 6..13 的字节 b6..b13 拼成 64 位值 `b13<<56 | b12<<48 | ... | b7<<8 | b6`，放 EDX:EAX 返回；`.lst`/`.c` 的 `int` 原型是错标，直接调用点 `.text:0x4D7674` 后的 `.text:0x4D767A`/`.text:0x4D767D` 分别保存 EAX/EDX，证实 I64/EDX:EAX。它不是 Entry/Export；`root_kind=OtherAddressTaken` 只是 probe-only 占位，**不声称 address-taken 事实/最终 root 分类/产品函数发现**；module id/owner `1` 是 probe 临时赋值。
- **V2 I64 facts/classifier/ABI/codegen**：新增独立 `AbiFactsScope::V2I64Leaf`、`classify_v2_i64`、`analyze_v2_i64_facts`、`infer_v2_i64_abi_from_facts`、IR 的 `cdq`/`shl`/`shld` op 与 `generate_v2_i64_function`；V1/V2 simple-frame/V2 memory/V2 flag/V3 原有闭表与行为不变（旧 scope 继续拒绝 `cdq/shl/shld` 与 I64/EDX:EAX ABI）。标准 EBP 帧 + 恰好 1 个 I32 栈参 `[ebp+8]` + ESI/EDI `push/pop` 保存恢复（LIFO、保存后写/恢复后不得再用；未保存的 ESI/EDI 写如实进入 `exit_writes`）+ 只读 32 位 `[base+disp]` 与 8 位 `movzx byte [base+disp]` 内存读 + `mov/movzx/cdq/shl/shld/or` + 1 个 normal return；写限 EAX/ECX/EDX/ESI/EDI；`flags_read=0`（无 flag consumer），`shl/shld/or` 的 flags 只记录在 `flags_written`、不物化/不返回；无分支/call/内存写/div/局部/LEA 取址/FP/SSE/MMX/前缀/EH/05 `FramePlan`。`writes` 取 `exit_writes`（`0x4D7100` 为 EAX/ECX/EDX，saved/restored 的 ESI/EDI 不作 clobber）；返回 `ReturnDesc{kind=I64, value_cls=I64, regs={EAX,EDX}, width_bits=64}`，`Cleanup{Caller,0,unique,1}`、`this_unused`。`generate_v2_i64_function` 生成 base-first `u64 lift_fn_1_004d7100(const std::uint8_t* base, u32 a0)`：guest EAX/ECX/EDX/ESI/EDI 为函数内 `u32` 局部；`cdq` 用 EAX 符号位写 EDX；`shld` 用 `((dst << count) | (src >> (32-count)))`、`shl`/`or` 用 32 位回绕并按 x86 掩码 count；ESI/EDI 的 `push/pop` 变成局部保存/恢复（无 guest 栈）；内存读经 `age::engine::mem::rd32(base, ea)/rd8(base, ea)`；返回 `(static_cast<u64>(r_edx) << 32) | static_cast<u64>(r_eax)`；生成函数体内无 `g_base`/`set_base`、无 guest 栈/EBP/ESP 值状态、无分支/goto/CFG。`GuestAbi.writes == facts.exit_writes` 由 codegen 校验；失败不产半成品。
- **合成测试**：`abi_facts_probe` 增加 V2 I64 classifier/facts 正负例（cdq/shl/shld/or、ESI/EDI 保存恢复/未保存写、`[ebp+8]` 栈参、缺 EDX、内存写、分支、call、EBX 写、shl-by-CL、保存顺序、失败不改 `*out`，并验证旧 V1/V2/V2-memory/V2-flag/V3 classifier 拒绝新 op）；`abi_inference_probe` 增加 1×I32 + I64/{EAX,EDX}/width 64 推断与 scope/frame/stack/return/writes/saved-restored 负例、flags 不改变 ABI；`leaf_codegen_probe` 增加目标精确输出（base-first、`u64` 返回、cdq/shl/shld/or、ESI/EDI 保存恢复、无 guest 栈/`g_base`）、cdq 符号扩展、ABI writes 校验、I32 ABI 拒绝、旧 V2 flag 拒绝 I64 ABI、失败不改 `*out` 等断言；`codegen_decode_probe` 的 `shld` 解码期望更新为 `Op::Shld`（V1 分类仍拒绝）。
- **生成物与宿主探针**：`out/gen/v2_i64/v2_i64_leaf.{h,cpp}`（不入库），文件头写 real AGE bytes/EA/RVA/SHA/135 字节 body/`int` 与 I64/EDX:EAX 语义差异/调用方 EDX 证据/base-first/guest ESI/EDI 保存恢复/helper unchecked 未接 07/root 仅占位；source include `core/mem_helper.h`。宿主探针初始化 04 Arena、固定 reserve/commit 真实 guest 页、缓存 04 Arena base 并作为首参传入、写两层指针数据，调用 `lift_fn_1_004d7100(base, a0)` 后断言 4 组手算 64 位正常路径（含 b6..b13=01..08 → `0x0807060504030201`、含 0x80/0x00/0xFF 的 `0x4433221100FF8000`、全 `FF`、全 `00`），只断言已映射正常路径；`age-engine-v2-real-i64` 在资产条件内注册（缺资产不注册，不静默 skip）。
- **本片未做**：pin/SHA/manifest/资产校验、产品函数发现/最终 root 分类、分支/call/CFG/内存写/局部/LEA 取址/div/FP/SSE/EH、05 `FramePlan`/alloca、checked helper/07 故障桥、完整 03 S2/S3；Windows 实测（not_run）；不改旧 V1/V2/V3 生成物。

### 内存 / arena（04）

`src/memory/arena.{h,cpp}` 是模块 04 的 S1 落点，已加入 `age_engine_core`（显式源列表）：4 GiB 对齐的 4 GiB 宿主预留、guest 4 KiB 页状态/保护/标志、区域分配（reserve/release/regionOf）与 `commit`/`decommit`/`protect`/`page` 基础。arena base 在启动时由平台空闲区候选搜索选出（macOS 用 `mach_vm_region` 枚举 + `mmap` 校验；Windows 用 `VirtualAlloc2` 优先并回退 `VirtualAlloc` 候选），**不写死固定基址**；宿主页粒度按系统查询，不硬编码。宿主保护按宿主页粗化：同一宿主页内只有**已提交** guest 页的保护一致时才施加真实宿主保护，未提交页不参与（避免只读已提交页因邻页未提交被放宽为 RW）；已提交页保护混配时宿主页保持 RW。Full 仍按 guest 4 KiB 页状态做显式检查；Stage0 接受这层宿主页粗化。探针会打印最终 base、对齐、宿主页大小与页状态读数；最终数值不是业务断言。

`reserveValueRange` / `validateValueRange` 的接口与不重叠约束已在 S1 头文件中预留，但行为实现不属于 S1；`reserveStack`、VA 管理器、堆、句柄表、`mem::` 访存 helper、fault 分类不在 S1。为 04 S2 的 VA 管理器增加了只读 `Arena::snapshotRegion(ea, Region*)`（在 Arena 锁内拷贝 region；`regionOf` 既有语义不变）。

- **04 S5 最小访存 helper（probe-only）**：`src/core/mem_helper.h` 提供 unchecked base-first `rd8(base, ea)`/`rd32(base, ea)`（`const std::uint8_t* base`；`host(base, ea)`；`std::memcpy`，未对齐也不触发宿主 UB）；**不再有 `g_base`/`set_base` 全局**。guest 32 位 EA 在 helper 内加调用方提供的 arena base，不以宿主指针进入 guest 值域。base 由调用方缓存并传入；当前没有产品 invoker/函数表携带 base（未来必须显式携带）。这是全集 S5 的最小增量：无 checked/Full 重载、无页状态/保护检查、无 fault site/FaultRecord/07 桥、无写/块/volatile/原子 helper；不新建第二套页表/Arena。当前由 V2 memory 与 V3 CFG codegen/探针消费；产品仍只链 core，V1/V2 arithmetic host 探针不链 core。

### 虚拟地址管理（04 S2）

`src/memory/va_manager.{h,cpp}` 是模块 04 的 S2 落点，已加入 `age_engine_core`（显式源列表）；命名空间 `age::engine::mem`。`VaManager` 持有 `Arena&`（不拥有 Arena，不可拷贝/移动），管理 VirtualAlloc 系的**保留记录**（allocation base / 64 KiB 取整 size）与 64 KiB 粒度规则；页状态、提交/退回/保护、区域存储与释放仍全部经现有 `Arena`（S1），**不建第二套页表**。S1 只增补一个只读 API：`Arena::snapshotRegion(ea, Region*)`（在 Arena 锁内查询并拷贝，`regionOf` 的既有诊断指针语义不变）；VaManager 用它替代跨锁保留 `regionOf` 裸指针。query 按设计 4 GiB 用户窗口与 Arena 页状态报告：`[0,0x10000)` 的 null/low 页永不映射，作为 Free gap 成功返回（4K 对齐 `base_address`、`allocation_base=0`、`type=None`），只有系统窗（`≥0x80000000`）返回 `SystemWindow`；`ArenaConfig` 若收窄用户子域，实际 reserve/commit 仍由 Arena 强制，但 S1 未暴露有效 user window 供 query 分类（列在报告的“未做/限制”）。

- **reserve**：`size` 向上取整到 64 KiB，0 失败；`has_hint=false` 由管理器/Arena 选址（`top_down` 仅是摆放偏好，不承诺地址）；`has_hint=true` 必须精确等于 hint，未 64 KiB 对齐、越出用户域、与已有 Arena 区域/值域/VA 分配冲突均失败，**不静默搬家**。地址与长度用 64 位计算，不回绕；空/0、`size` 溢出、4 GiB 用户域装不下均返回 typed 错误且不留半保留。
- **commit**：只提交**一个**由本管理器保留的范围内的页；地址/长度按 4 KiB 页取整。新页由 Arena 清零，已提交页内容保持（重复 commit 只更新保护）；未保留、跨保留、非 VA 区域（如镜像）失败且不改页状态。`commit` 不隐式 reserve（无 hint 的 MEM_COMMIT 组合留给 10 的 shim 按 Win32 合同组合；本片不提供合并路径）。
- **decommit**：按 4 KiB 页边界退回为 Reserved + NoAccess，不释放保留记录；跨保留/非本管理器保留区失败。
- **release**：只释放整个保留：`base` 必须等于 allocation base 且 `size==0`；非基址、跨区、空闲区、非 VA 区域失败。成功时管理器记录与 Arena 区域/页状态同步清掉；Arena 平台失败时沿用 S1 契约（可能已部分释放、保留 region 记录，本管理器也保留记录），不假装成功。
- **protect**：作用于**已提交** guest 4 KiB 页（可跨页/跨 Arena 区域，例如镜像已提交页）；范围内有未提交或空闲页即失败，`old_out` 仅在成功时写出；`Prot` 由 Arena 归一化，执行位只是 guest 记账，宿主从不把 arena 映射为可执行；保护变化反映在 query。
- **query**：返回核心 typed 结构 `VaQueryInfo`（不发 Win32 `MEMORY_BASIC_INFORMATION` 布局）：4 KiB 对齐的 `base_address`、`allocation_base`、`region_size`（同一 allocation 内连续且 state/protect/type 相同的页段）、`PageState`、`Prot`、`VaType`（`None`/`Private`/`Image`）。free/gap 是成功结果（`state=Free`、`allocation_base=0`、`type=None`），包括 null/low 页范围 `[0,0x10000)`（这些页永不映射，按 4K 对齐 `base_address` 报 Free gap）；系统窗（`≥0x80000000`）返回 `SystemWindow`，不是静默 0 成功；`ArenaConfig` 收窄子域的窗口分类未反映（S1 无 accessor，见报告）。查询不返回宿主指针。
- **错误/并发**：核心定义 `VaError` typed 错误并通过 `VaResult`/`VaQueryResult` 返回；调用 Arena 失败时 `source_code` 保留原始 Arena 错误，不定义 Win32 LastError/返回码表（10 的映射）。Arena 初始化前调用返回 `NotInitialized`；不抛宿主异常越过 API。所有公开方法由内部 mutex 串行化，持锁调用 Arena；锁序固定为 `VaManager::mutex_` → Arena 内部锁，Arena 不回回调 `VaManager`（无锁内回调）；未做多线程压力验证。
- **不做**：Win32 `VirtualAlloc/VirtualFree/VirtualProtect/VirtualQuery` API 名称、flag 解析、`MEM_TOP_DOWN` 常量与 LastError、10 shim、值域行为（S1 仍只有声明；本片不伪造 ValueRange 表/检查）、堆/句柄表、`mem::` helper、fault 分类、栈/TEB、产品入口、pin/manifest/资产校验、Stage0/Full 决策。

## 生成物规则

遵循设计 12 的 B5 与 §3.3：

- **不入库**：生成的低层 C++ 源/头/表/pin 头、生成清单/报告、对象文件、库、可执行文件、map、日志/运行记录原文。全部落在 `out/`（固定构建树）或本机 `.tmp/` 下。
- **入库**：输入 pin、override/策略、测试与验证定义、生成器源码与手写 runtime 源码。这些由 `apps/age-engine/.gitignore` 与设计 12 约束，不依赖根 `.gitignore` 的偶然匹配。
- 生成物规则由模块 12 定义；生成物的生成与校验归模块 12，不在入口或核心库里生成 guest 代码。
