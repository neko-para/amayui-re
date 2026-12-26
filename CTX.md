# CTX — 交接快照（2026-12-26 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`d5294059`（`fix(age-engine): pack non-tail address-taken stack params into local packed_args`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI**：
  - 此前基线（至 `9c731540`）：已完成闭合 CFG 可达 `ret_imm` 统计、`[esp+disp]` pending 槽别名、标量/x87 lowering、MSVC switch 跳表、`FrameScope`/`alloca_16`、L1 单块中性自循环 `pending_` 穿透、`Reg` 虚表 85 处 override、`CallSiteInfer` 策略收紧、`EspSlot` 漏接与 callee-save 去双计、`sub_4C7220` 边界修复、`crt_math_dead` 40 条清理、64-bit 栈参支持。
  - **非字符串 `F2`/`F3` 前缀与 `9c731540` 隐藏编译错误修复**（`3c91faf6`）：
    - `decode.cpp` 忽略 `ZYDIS_PREFIX_TYPE_MANDATORY` 的 `0xF2`/`0xF3` 写入 `out.rep`；`rep ret`（`F3 C3`）清零 `out.rep`；`CVTTSD2SI`/`CVTSD2SI`/`CVTTSS2SI`/`CVTSS2SI` 标记 `fp_or_vector = true`。
    - `lower.cpp` 新增 `is_pause_hint()` 放行无操作数 `pause`（`F3 90`）；解除 `sub_4E73EB @ 0x004E73F3` 阻塞，`string_op` 从 11 降至 2（仅余 `_strrchr @ 0x00506A30` 的两条真 `repne:scasb()`）。
    - 修复 `find_stack_param_covering()` 被 `stack_offsets`/`facts->stack_args` 覆盖已确认 64-bit 参数高 dword 的 bug（`functions_00/13/15.cpp` 未声明 `arg1` 编译错误清零）。
  - **`frame_indexed` 与 `>64 KiB` `FrameScope` 缓冲区修复**（`3c91faf6`）：
    - `plan_frame_usage()` 跳过 `is_lea_esp_esp(insn)` 与 `is_seh_handler_stub_establisher_frame_load(i)`，解除不可达 `SEH_455750 @ 0x00514E6E` 判脏问题；`sub_455750 @ 0x004557B9` 转为 `emitted_auto`，`frame_indexed` 从 48 降至 31。
    - 超过 `kMaxFrameBytes`（64 KiB）的 clean 取址/索引栈帧保持 `frame_buffer_mode_ = true`，改由 `rt::FrameScope` + 新增 `rt::frame_buf_ptr(buf_size)` 分配在 guest frame stack 并清零；修复 `sub_454A20`（`FileDB::FileDB()`，`0x10030` 栈帧）误把 `var_10024` 提升为 4 字节标量导致 `_memset([0x7E4008F8, +0x8000))` 越界的 bug，同步更新 `G4b` 守卫。
  - **`EspSlot` `frame_buf` 越界修复与 CLI 崩溃捕获器**（`66ee4c08`）：
    - `cli/main.cpp` 新增 Windows-only `AddVectoredExceptionHandler`（捕获 `0xC0000005` 等异常后立即打印 RVA、`access`、`addr` 与 `CaptureStackBackTrace` 并退出，避免 LLDB 在 PDB 符号解析时挂死；配合 `llvm-symbolizer.exe` 秒级还原调用栈）。
    - 修复 `lower.cpp` 在 `frame_buffer_mode_ == true` 时跳过将 `esp_slot_allocs_` 计入 `frame_bytes_` 的 bug（`guest_fn_00494220` 从 `frame_buf[0x3a0]` 扩至 `frame_buf[0x470]`，消除 `L_00494CDB` 读 `0x0000000F` 的 `0xC0000005` 崩溃）。
    - 仅当函数实际存在 `esp_slot_by_mov_` 或非 padding `[esp+...]` 引用时才扩展 `frame_bytes_`，`G6c` 守卫保持未放宽通过。
  - **非尾参栈参取址局部紧排**（`d5294059`）：
    - 保持对外扁平 C++ ABI（`std::uint32_t` / `std::uint64_t argN`、`functions.hpp`、`guest_dispatch_table.cpp`）不变（兼容 62 个虚表/函数指针间接调用目标与 `SignatureTag`），不做过程间 `param_span` 模型。
    - 在 `lower.cpp` 新增 `plan_packed_stack_args()`，对 `frame_recognized()` 且 `min_taken_stack_off < max_declared_stack_off` 的函数（全仓共 196 个）在入口一次性将 `[min_taken_stack_off, max_declared_end)` 紧排写入局部 `alignas(16) std::uint8_t packed_args[]`，并将该区间栈参的 `Op::Lea`、GP 读写及 x87（含 `split64`）访问统一路由至 `packed_args`；单/尾参保持 `rt::addr32(&argN)`。
    - 在 `body_emit_guard.cpp` 新增 `guard_packed_non_tail_stack_args()`（修前 9 项断言红，修后通过；独立复审两处变异实测红并还原）。
- **`apps/age-engine` SDL3 宿主层与 Win32 shim**：
  - 已对齐 `address_layout.h`（heap `[0x28000000, 0x38000000)`，stack `[0x7E001000, 0x7E401000)`），SDL3 窗口/GPU/音频/FreeType/`AGERC.DLL` 保持就绪。

## 2. 当前读数（`d5294059`，5,550 组）

- `age_engine_body_emit_gen.exe` 重新生成读数：
  - `emitted_auto`：**5,156（92.90%）**
  - `emitted_local_manual`：**279（5.03%）**
  - `manual_function`：**0（0.00%）**
  - `host_override`：**115（2.07%）**
  - `manual_rows`：**1,226**（`string_op = 2`、`frame_indexed = 31`）
  - 含 `alignas(16) std::uint8_t packed_args[` 函数数：**196**
- 单测：`ctest --test-dir apps/age-engine/out -R "age-engine-body-emit|age-engine-host-fns"` → **2/2 Passed**（0.28s）。
  - 注：`tests/runtime_l0_guard.cpp:1558` 存在预存函数指针类型比较编译错误（`unsigned long long (*)()` vs `std::uint64_t (*)(u32, u32, u32, u32)`），待顺手对齐。
- 已知环境坑：Windows 下 `lldb -b -o "bt 30"` 对 `age_engine_cli.exe` 做 PDB 符号解析会挂死；崩溃定位统一改用内置 VEH 打印 RVA + `llvm-symbolizer.exe`。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- 已越过：`0x004E73EB`（`rep ret`）、`0x00455750`（`frame_indexed`）、`0x00454A20`（`FileDB::FileDB()` `_memset` 越界）、`0x00494220`（`EspSlot` `0xC0000005`）、`0x00491800`（Win64 非尾参 `&arg1` 按值 24B `std::string` 散装错位导致的 `_memcpy` 越界）。
- **当前停点**：
  `age-engine manual trap: func=0x004E9F5D spot=0x004EA0C1 mnemonic=lea reason=frame_modified`（`_strupr_s_l_stat(char *,uint,localeinfo_struct *)`，`kind=collapsed`）。

## 4. 下一步计划

1. 排查并解除新启动停点 `0x004E9F5D @ 0x004EA0C1`（`_strupr_s_l_stat`，`reason=frame_modified`，可通过 CRT `host_override` 或 `lower.cpp` 帧修改模式消解）并继续推进 `age_engine_cli` 启动路径。
2. 修复 `tests/runtime_l0_guard.cpp:1558` 预存的 64-bit 返回签名指针类型比较编译错误。
