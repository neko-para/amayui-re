# CTX — 交接快照（2026-12-26 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`8512eb73`（`feat(age-engine): pair shrink-wrapped callee-saved push/pop across blocks`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI**：
  - 已完成闭合 CFG 可达 `ret_imm` 统计（解决 `__ehvec_ctor` 等 19 个函数 `ret_imm_conflict`）、通用函数内局部 `call` 内联与不可达死块跳过（`98c6037d`）。
  - 已完成 `[esp+disp]` pending 槽别名与同块 `sub esp` 出参保留块建模（`0f090530`）、caller-cleanup 持久槽位与帧 prologue/epilogue 保存配对增强（`81ffe5a7`）。
  - 已完成 `ror`/`shld`/`shrd`/`rcr`/`sahf`/`xlat`/`bt*`/`bswap`/`cwde` 等标量指令 lowering（`8489e10b`）及 8/16-bit `rol`/`ror`/`imul`/`movzx`/`movsx`（`9d00ed70`）。
  - 已完成 manual `UNKNOWN` 自动 ABI 复核、`other_reg_params` 自动转正、FP 槽内 16 位访问确认（`51aff4ef`）、以及 64 位对齐栈参与 caller-cleanup 物理残槽复用（`c9f820d5`、`711d89b1`）。
  - 已完成 x87 高度分析按块 fail-closed + noreturn 不落空 + 动态间接 tail jump 复用 `infer_indirect_call`（`9c6b827f`）、x87 ST0 return kind 跨调用传播 + `ftst`/`fxam`（`5f20fc2d`）、零栈参 `st0` 输入 helper surplus 放行（`6503030a`）。
  - 已完成 MSVC DirectDword 与 ByteMappedDword switch 跳表三层恢复（`1d724fa2`）及 `cmp reg, reg` 常量溯源（`c2d77420`）。
  - 已完成 `save_like` pending 窗口隔离（`3b0fa9ce`）、`compute_push_usage` 第二趟 `EspSlot` 物化（`c4a5e815`）、trivial `<=64KiB` `FrameScope` 迁移至宿主栈 `frame_buf` + `rt::addr32`（`0d4bc4c4`）、`FrameScope::alloca_16` 与 `__alloca_probe*` 支持（`e71ff8f6`）、以及整函数 `manual_function` 降级为局部 spot（`b54d093b`，**`manual_function` 降至 0**）。
  - 已完成 `sub esp, N` 分配与 `mov r, esp` 正向解耦（支持任意 `N` 字节局部槽、跨分支 `EspSlot` 并入 `pending_` 延迟 `rt::rd32` 读取、`7ce697ae` / `5950963f`）。
  - 已完成 `regs_unconfirmed` 自动 ABI 复核（`body_abi.{h,cpp}` 新增 `eax_param` 剥离 `Op::Ret` 隐式读取与 `indirect_call_count`，`5caadb25`）及跨块 shrink-wrapped callee-saved `push`/`pop` 全路径一致配对（`lower.cpp` 新增 `pair_shrink_wrapped_callee_saves()` 并复用 `infer_indirect_call` 处理 `stdcall` 间接调用栈清理，`8512eb73`）。
- **`apps/age-engine` SDL3 宿主层与 Win32 shim**：
  - 已对齐 `address_layout.h`（heap `[0x28000000, 0x38000000)`，stack `[0x7E004000, 0x7E404000)`），SDL3 窗口/GPU/音频/FreeType/`AGERC.DLL` 保持就绪。

## 2. 当前读数（`8512eb73`，5,550 组）

- `manifest.tsv`（`node apps/age-engine/scripts/manual_stats.mjs`）：
  - `emitted_auto`：**5,060（91.17%）**
  - `emitted_local_manual`：**416（7.50%）**
  - `manual_function`：**0（0.00%）**
  - `host_override`：**74（1.33%）**
- `manual.tsv`：**2,361** 数据行 / **416** 唯一函数 / 26 种 reason（前五：`call_args_unconsumed = 307`、`push_cross_block = 278`、`call_arg_missing = 257`、`pop_without_push = 244`、`frame_slot_unknown = 221`；`callee_abi_unsupported = 87`、`frame_register_read = 168`）。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- **已跑通**：完整 CRT 启动链 → `_WinMain@16`（`0x004BA890`）→ 多开检测与 `AGERC.DLL` → 游戏初始化主流程 `sub_48E640` → 越过 `0x0048E6DB`（`_strchr`）、`0x004157CF`（`__ehvec_ctor`）、`0x004E8BBA`（局部 epilogue）、`0x004158FF`（`0x00454A20` 大帧 `__alloca_probe`）、`0x004F49BC`（`__output_l` switch 跳表）、`0x004F52A9`（`__output_l` 调用 `_write_string` `regs_unconfirmed`）及 `0x004ED266`（`__vsnprintf_helper` shrink-wrapped `pop esi`）。
- **当前停点**：`func=0x00494220 spot=0x00494CE0 mnemonic=mov reason=frame_register_read`。

## 4. 下一步计划

1. **收口当前工作树改动**：对 `lower.cpp` 的 `pair_shrink_wrapped_callee_saves()` 做独立变更复审，视情况提交。
2. **推进 `age_engine_cli` 当前停点**：排查并解决 `0x00494220 @ 0x00494CE0` 的 `frame_register_read`，继续往后推进启动流程。
3. **继续压低剩余局部 manual**：优先处理 `call_args_unconsumed`（307）、`push_cross_block`（278）、`call_arg_missing`（257）与 `pop_without_push`（244）。
