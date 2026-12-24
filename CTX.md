# CTX — 交接快照（2026-12-24 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`ffcac990`（`feat(age-engine): add verified ABI override for getSystemCP (0x004F3AC3)`，未 push）。

## 1. 当前状态

- **`apps/age-engine` codegen / ABI**：
  - 已完成 `cmath` + `__CI*`（含双 ST0 入参）+ `__ftol2*` 的 ABI 补齐与 host `<cmath>` 替换（`host-overrides.tsv` 共 67 条）。
  - 已完成直接调用门 `pending > slots` + plain 正向 `add esp` 精确扣减、SEH funclet 尾部 `jmp ___CxxFrameHandler3` 与入口 `mov edx, [esp+8]` 结构化、Callee-cleanup `ret_imm / 4` 与 Caller-cleanup 稀疏 ABI 槽位补齐、`width_unconfirmed` 栈槽级判定、单槽 32-bit FP/MMX `type_unconfirmed` 放宽、`__EH_prolog3*` 帧识别与 ECX/EDX liveness 修复、18 条 MMX + `emms` portable lowering、varargs 最低固定 arity 放行、以及 `recover_save_pairs_by_token()` 后置 clobber 放宽。
- **`apps/age-engine` CLI 入口（`age_engine_cli`）**：
  - 已新增 `apps/age-engine/src/cli/main.cpp` 与 `age_engine_cli` target：通过编译期 `AGE_ENGINE_REPO_ROOT` 固定计算 PE 与只读 `links/install` 路径，仅动态支持 `--appdata <path>` 挂载 VFS overlay（含双向重叠防写穿校验）。
- **`apps/emulator-lift` CMake 隔离**：
  - 已将 3,245 行测试段抽离至 `apps/emulator-lift/tests/CMakeLists.txt`（顶层 `CMakeLists.txt` 精简为 271 行，通过 `include()` 引入），并同步更新相关守卫与 24 个需求单锚点。

## 2. 当前读数（`ffcac990`，5,550 组）

- `manifest.tsv`：
  - `emitted_auto`：**4,102（73.91%）**
  - `emitted_local_manual`：**1,146（20.65%）**
  - `manual_function`：**235（4.23%）**
  - `host_override`：**67（1.21%）**
- `manual.tsv`：**7,145** 数据行
- `incompatible.tsv`：**1,195** 数据行
- WinAPI shim（`implemented.tsv`）：**310 / 310（100%）**，`traps=0`。

## 3. CRT 启动实跑进度（`age_engine_cli`）

- **已跑通**：`start (0x004EDBDE)` → `__security_init_cookie` → `___tmainCRTStartup` → `__mtinit` → `__initptd` → `__init_pointers` → `__ioinit` → `__getptd_noexit (0x004F0AB5)` → `__setmbcp (0x004F3D28)`。
- **当前停点**：`func=0x004F388F` `spot=0x004F38C5` `mnemonic=mov` `reason=frame_indexed`（`mov byte ptr [ebp+eax-104h], al`，局部数组索引写）。

## 4. 下一步建议

1. 支持 `frame_buf` 模式下的 `frame_indexed`（`[ebp+reg*scale-disp]` 局部数组访存，全仓共 143 行），打通 `0x004F388F` 停点并继续沿 `age_engine_cli` 向 `__cinit` / `_WinMain@16` 推进。
2. 视实跑推进需要，继续清理剩余高杠杆 `manual`（EBP 帧内 `[esp+disp]` 出参折算、纯叶 CRT helper host override、同 ABI `tail_jmp` 参数继承等）。
