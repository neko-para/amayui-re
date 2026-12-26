# CTX — 交接快照（2026-12-26 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`9c731540`（`fix(age-engine): keep aligned 64-bit stack args confirmed on sub-dword GP access`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI**：
  - 此前基线（至 `8512eb73`）：已完成闭合 CFG 可达 `ret_imm` 统计、`[esp+disp]` pending 槽别名、标量/x87 指令 lowering、MSVC switch 跳表三层恢复、`save_like` pending 窗口隔离、`FrameScope` / `alloca_16`、`manual_function` 降为 0、`regs_unconfirmed` 自动复核、跨块 shrink-wrapped callee-saved `push`/`pop` 配对。
  - **L1 单块中性自循环 `pending_` 穿透**（`ddfbf69d`）：零 `esp` 变化、零 `call` 的单块自循环保留 `pending_`（含 `Push` / `EspSlot` / `Reuse`），彻底消除 `sub_4963E0` 全部 93 行 manual（转为 `emitted_auto`）。
  - **间接调用 `Reg` 虚表 ABI 登记**（`f64b7f6e`、`d115ba19`、`620f003e`）：取证并登记 `??_7Reg@@6B@`（`0x005297DC`，无派生类）共 85 处 `vt+0x04`/`0x08`/`0x0C`/`0x10` override（`indirect-overrides.tsv` 总计 86 条，含 `0x00499B21`）；修复 `pair_shrink_wrapped_callee_saves()` 探针泄漏 `result_.override_errors` 的 bug（`0x00493075` 恢复正常）。
  - **间接调用 `CallSiteInfer` 策略收紧**（`7c3f02f3`、`1aa89996`、`620f003e`）：保留同块 `add esp, N` 精确切片（含 `tentative_top_words` 出栈顺序与 `followed_by_add_esp` 跳过 `structural` 修复）；无 `add esp` 证据且 `arg_window > 0` 的连续未知间接调用引入 8-bit GPR `eax` taint 传播与 `local_push` 脏窗口检测，仅精确拦截真嵌套/链式接收者与脏窗口（17 处）。
  - **ROI #2 子因 A — `EspSlot` 漏接修复**（`2a1122a8`）：在 `analyze_indirect_calls()` 与 `analyze_indirect_tail_jumps()` 补齐 `esp_slot_by_sub_` 分支，`sub_41EA30` / `sub_447330` 等 28 行 `pending push cleared by stack update` 清零，并暴露 2 条真实 `>16` 槽调用（`sub_41DBA0 @ 0x0041DF7E` 17 槽、`sub_4531B0 @ 0x00453251` 48 槽）。
  - **ROI #1 — Callee-save 去双计与低地址 chunk 修复**（`fda75322`）：`call_arg_estimate()` 对已知 `!no_ret` 的 `Callee`/`Caller`（带同块 `add esp` 护栏）不再双计；修复 `register_written_before()` CFG 化、`pair_shrink_wrapped_callee_saves()` 使用 `entry_block_`、`recover_save_pairs_by_token()` 跳过 `structural_noop` / `structural && !save_pop`。`sub_41FF60`、`sub_421070`、`sub_426540`、`sub_4760D0` 全部清零（`pop_without_push` -60）。
  - **`sub_4C7220` switch 跳表边界修复**（`93f22bd2`）：`function_extent.cpp` 在 `FlowClass::Call` fallthrough 检查中跳过最多 4 字节对齐填充（`90`/`CC`/`8B FF`/`66 90`），仅当命中已知 `switch_table_ranges` 时中止 fallthrough；`sub_4C7220` 38 条 manual 清零为 `emitted_auto`（`manual_rows` -57，`unknown_target` -8）。
  - **用户面 `fp_or_vector` 归零**（`61a276da`）：新增 `_atof` (`0x004E8E61`) `crt_conv` host override、`sub_4CF130` / `sub_4CF190` `RETEA double`、`IndirectOverride` 可选第 10 列 `return_kind`（登记 `0x00499B21` `double`）；`sub_41C300`、`sub_499AF0`、`sub_4CDB40` 全部转为 `emitted_auto`。
  - **CRT 死 x87 辅助例程与 FP 控制函数清理**（`64443722`、`454bdfab`）：登记 36 + 4 = 40 条无外部/用户调用者的 `crt_math_dead`（`dead_helper()` loud trap，消除 290 行 `manual.tsv`，其中 `fp_or_vector` -162、`unknown_target` -30）。
  - **64-bit 栈参完整支持**（`ead1f756`、`9c731540`）：`lower.cpp` 支持已确认 `u64 argN` 的 GP 半槽/子字段读写与双连续 32-bit 槽 x87 `split64`（`sub_4CF130` 转为 `emitted_auto`）；`body_abi.cpp` 放行完全落在对齐 64-bit 槽内且不越内部 4 字节 dword 边界的 `{8, 16, 32}` 位子访问，消除全部 21 行 `stack_arg_width_gt32`（`sub_4081B0`、`__fpclass`、`__set_exp`、`__decomp`、`__umatherr`、`sign<double>` 全部转为 `emitted_auto`，`manual_rows` -140）。
- **`apps/age-engine` SDL3 宿主层与 Win32 shim**：
  - 已对齐 `address_layout.h`（heap `[0x28000000, 0x38000000)`，stack `[0x7E004000, 0x7E404000)`），SDL3 窗口/GPU/音频/FreeType/`AGERC.DLL` 保持就绪。

## 2. 当前读数（`9c731540`，5,550 组）

- `manifest.tsv`（`node apps/age-engine/scripts/manual_stats.mjs`）：
  - `emitted_auto`：**5,149（92.77%）**
  - `emitted_local_manual`：**286（5.15%）**
  - `manual_function`：**0（0.00%）**
  - `host_override`：**115（2.07%）**
- `manual.tsv`：**1,252** 数据行 / **286** 唯一函数 / 27 种 reason：
  - 前六：`call_args_unconsumed = 257`、`push_cross_block = 187`、`pop_without_push = 153`、`indirect_signature_ambiguous = 66`、`frame_register_read = 61`、`frame_slot_unknown = 61`
  - 其余关注：`callee_abi_unsupported = 57`、`esp_relative = 56`、`call_arg_missing = 48`、`frame_indexed = 48`、`arg_address_taken = 41`、`frame_modified = 40`、`call_args_mismatch = 39`、`indirect_jump = 16`、`unknown_target = 16`、`fp_or_vector = 12`（仅余 `Concurrency::details::HillClimbing::*`）
- 单测：`ctest --test-dir apps/age-engine/out -R "age-engine-body-abi|age-engine-body-emit"` → **2/2 Passed**。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- **待重跑复核**：本轮合入 `L1`、`Reg` overrides、64-bit 栈参、`sub_4C7220` 与 `crt_math_dead` 后尚未重跑 `age_engine_cli` 启动验收。
- 此前停点（`8512eb73`）：`func=0x00494220 spot=0x00494CE0 mnemonic=mov reason=frame_register_read`。

## 4. 下一步计划

1. **重跑 `age_engine_cli` 启动验证**：确认新基线（`9c731540`）启动路径与当前停点（`0x00494220 @ 0x00494CE0` 或之后）。
2. **低成本死 CRT 尾项清理**（可选）：已确认无外部调用者的 4 个 FP 异常/控制上游（`__except1`、`__except2`、`__87except`、`__controlfp_s`）可按 `crt_math_dead` 范式清理（预计再减 ~67 行，含当前 hotspot #1 `__except1` 31 行）。
3. **继续压低剩余用户侧 manual**：优先 ROI #2 子因 B（`sub_4057B0 @ 0x00405E0E/0x00405F1C`、`sub_406220 @ 0x00406353`）、ROI #3（`this`-adjust thunk `sub_4D6E60`/`sub_4D7000` 及跨块参数 `push`）、以及剩余热点（`sub_49E390`、`sub_4B5500`、`sub_4C1EA0`、`sub_4C3290`）。
