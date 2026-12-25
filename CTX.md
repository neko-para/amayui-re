# CTX — 交接快照（2026-12-25 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`5950963f`（`refactor(age-engine): decouple sub esp allocation from mov r, esp and support arbitrary N bytes`，未 push）。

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
- **`apps/age-engine` SDL3 宿主层与 Win32 shim**：
  - 已对齐 `address_layout.h`（heap `[0x28000000, 0x38000000)`，stack `[0x7E004000, 0x7E404000)`），SDL3 窗口/GPU/音频/FreeType/`AGERC.DLL` 保持就绪。

## 2. 当前读数（`5950963f`，5,550 组）

- `manifest.tsv`（`node apps/age-engine/scripts/manual_stats.mjs`）：
  - `emitted_auto`：**5,055（91.08%）**
  - `emitted_local_manual`：**421（7.59%）**
  - `manual_function`：**0（0.00%）**
  - `host_override`：**74（1.33%）**
- `manual.tsv`：**2,432** 数据行 / **421** 唯一函数 / 26 种 reason（前五：`call_args_unconsumed = 336`、`push_cross_block = 287`、`pop_without_push = 264`、`call_arg_missing = 257`、`frame_slot_unknown = 221`）。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- **已跑通**：完整 CRT 启动链 → `_WinMain@16`（`0x004BA890`）→ 多开检测与 `AGERC.DLL` → 游戏初始化主流程 `sub_48E640` → 越过 `0x0048E6DB`（`_strchr`）、`0x004157CF`（`__ehvec_ctor`）、`0x004E8BBA`（局部 epilogue）、`0x004158FF`（`0x00454A20` 大帧 `__alloca_probe`）及 `0x004F49BC`（`__output_l` switch 跳表）。
- **当前停点**：`func=0x004F4842 spot=0x004F52A9 mnemonic=call reason=callee_abi_unsupported`。

## 4. 下一步计划

1. **推进 `age_engine_cli` 当前停点**：排查并解决 `0x004F4842 @ 0x004F52A9` 的 `callee_abi_unsupported`，继续往后推进启动流程。
2. **继续压低剩余局部 manual**：优先处理 `call_args_unconsumed`（336）、`push_cross_block`（287）、`pop_without_push`（264）与 `call_arg_missing`（257）。
