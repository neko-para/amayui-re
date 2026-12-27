# CTX — 交接快照（2026-12-28 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`aae68983`（`fix(age-engine): preserve eax across __security_check_cookie calls and tail calls`，未 push）。

## 1. 本轮主要推进（`c79a7709 → aae68983`）

- **Tail-jmp / `esp` / 栈帧 / Rule C1 通用修复**：
  - `fbfe281e`：`body_emit_gen.cpp` 将 `host_overrides` 并入 `proc` tail-jmp 边界（方案 A，清零 `P0` 吞并宿主函数）。
  - `60f082bc`：`lower.cpp` `emit_tail_call` 支持 hidden `st0` 尾调用（`guest_fn_004B5500 @ 0x004B5545` 发射为 `return guest_fn_004E82C0(fp0);`）。
  - `58a272ad` / `90a53756` / `e918f050`：`lower.cpp` 支持栈中性与平衡 `ebp` 帧前缀的间接 tail-jmp 推断与发射（`guest_fn_004BECD0` 转为 `emitted_auto`）。
  - `65c8c38c` / `57687c76`：`lower.cpp` `direct_caller_cleanup_call` 放行 `Double` 返回、`EspSlot` 与 `Reserve` pending refs。
  - `e246767d`：`lower.cpp` `has_cleanup` 分支改用 `cleanup_words > pending.size()` 并撤掉 `0x004D8DA2` 手工 override。
  - `c4f46bfe`：`lower.cpp` `call_site_candidates` 在 `ecx` 被 `push ecx` 压作栈参数时不再误推 `out.ecx = true`（修复 `0x004D8DA2`/`0x004D8E11` 误推 `__thiscall`）。
  - `10147acd`：`lower.cpp` 支持 `__cdecl` cleanup 残余槽深偏移 `[esp+off]` 复用（消除 `sub_4E2130 @ 0x004E2432` 与 `0x004E2442`）。
  - `804b6657`：`lower.cpp` `simulate_dyn_block` 升级为 3 态格 `DynState { kind, delta }`（消除 `sub_4E2130 @ 0x004E222A mov ebx, esp` 等 4 处 `frame_register_read`）。
  - `92daf46f`：`lower.cpp` 识别同基本块内连续 `__cdecl` 调用的合并 `add esp` 清理（**`sub_4E2130` 823/823 零陷阱转为 `emitted_auto`**）。
  - `d770a663`：`body_emit_guard.cpp` 更新 4 条旧尾调用断言以匹配新契约。
  - `bfd83582`：`body_abi.cpp` / `lower.cpp` 穿透 `sub/add ecx, imm; jmp loc_...` adjustor thunk 前缀识别序言（**`sub_4D7000` 19 → 0 转为 `emitted_auto`**）。
  - `d27f411d`：`lower.cpp` `plan_frame_usage()` 放行 `/GS` 栈 cookie 的 `xor r32, ebp`（**`guest_fn_004D9270` 7 处 `frame_indexed` 全部消除**）。
  - `b968c02b`：`lower.cpp` Rule C1 `local_push` 计数纳入前导 `PendingRef::Kind::Phi` 槽位（`manual_rows -36`、`sub_4C1EA0`/`sub_4C3290` `18 → 6`）。
  - `faf72bcd`：`lower.cpp` `push_is_save_like` 要求函数内存在配对 `Op::Pop`（`0x004D7EB7` 自动识别为 2 栈参 `__cdecl` 调用）。
  - `cdcd5d6e`：`pair_shrink_wrapped_callee_saves()` 在 `add esp` 清理时改为 `s.resize()` 而非 `s.clear()`（**`_qsort` `0x004ED5C0` 彻底清零为 0 陷阱**）。
  - `5072d6ad` / `60353cf8`：`pair_shrink_wrapped_callee_saves()` 已知调用 resize 与未知调用按本块 push 数重试推断（`manual_rows -21`）。
  - `a0ac245b`：新增可切换开关 `--optimistic-indirect-pending` / `AGE_ENGINE_OPTIMISTIC_PENDING=1`（默认 `false`，开启后对未解析间接调用放开 `block_head` / `pending_lost` veto，由运行时 `resolve_fn` 强校验兜底）。
  - `aae68983`：`lower.cpp` 对 `0x004E73EB`（`__security_check_cookie`）调用/尾调用不写回 `eax`（改为 `(void)guest_fn_004E73EB(ecx); return eax;`，**修复 `guest_fn_004D9270` `_make_words` 恒返回 0 导致 libVorbis codebook 未建表崩溃 `rva=0xAA570`**）。
- **GPR `live_in` 迁移与扫描工具**：
  - `2a7bf18f`：新增跨函数错误内联扫描脚本 `apps/age-engine/scripts/check_cross_fn_inline.mjs`（`P0=0 P1=421 P2=0 P3=0`）。
  - `0657baae` / `fb59876c` / `41881438` / `663d674d`：新增并精炼 `apps/age-engine/scripts/check_uninitialized_reg_reads.mjs`（`1,238 → 48`）。
  - `795e07d8` / `7c416d2a` / `3fcbbe34`：从 `emulator-lift` 迁移块级 GPR `live_in` 分析至 `src/abi/gpr_liveness.{h,cpp}` + `tests/gpr_liveness_guard.cpp`，并喂入 `body_abi.cpp` 已过滤的 `use_masks`/`def_masks`。
  - `8deadbe0` / `069b4d17`：`body_emit_gen.cpp` 自动输出 `redundant_override` 清单，累计清理 **60 个整组完全冗余的 `manual-overrides.tsv` 组（-222 行）**。
- **ABI / `host-overrides` / `winmm` shim**：
  - `9a266b86`：`winmm.cpp` `mmioRead` 改为共享底层 `FileState` 当前指针并一次性读取 `wanted` 字节（消除逐字节 `fseek+fread`）。
  - `6267d0b4`：`host-overrides.tsv` + `crt_image.cpp` 新增 10 个核心 CRT SEH/EH 原语 `crt_eh_runtime` 显式桩（P0，`manual_rows -166`）。
  - `90e927b1` / `1c6e85b2` / `1dec4de4` / `4d6a3ffd` / `21808170` / `d81c95a1` / `35861985` / `481b206f` / `5c63eac8` / `5e53a39a` / `15421bbe` / `2ea9032f`：补齐 `vtail_004BECD0`、`nullsub_004D44B0`、libvorbis `0x004D8880`/`0x004D8B00`/`0x004D8CB0`、`RETEA 0x004E2100 double`、`IDirectSoundBuffer::Restore/Unlock`、修正 `sub_406730` 5 个 `stack_args=1`、以及清理虚假 `ebx`/`edi` 并补齐确认漏参的 `thiscall ecx`/`usercall eax`。

## 2. 当前读数（`aae68983`，`--optimistic-indirect-pending` 模式，5,550 组）

- `status_emitted_auto`：**5,243**（严格模式 `5,226`；起始 `5,194`）
- `status_emitted_local_manual`：**180**（严格模式 `197`；起始 `239`）
- `status_host_override`：**127**（起始 `117`，+10 SEH P0）
- `manual_rows`：**582**（严格模式 `632`；起始 `1,088`，**-506**）
- `status_manual_function`：**0**
- `indirect_auto_inferred`：**5,499**（严格模式 `5,470`）
- `indirect_manual_ambiguous`：**17**（严格模式 `46`）
- `incompatible_calls`：**127**（严格模式基线）
- 具名 CTest（提交前实测通过）：`age-engine-gpr-liveness`、`age-engine-body-emit`、`age-engine-host-fns`、`age-engine-runtime-l0`（**4/4 passed**）。

## 3. 启动实跑进度（`age_engine_cli --appdata .tmp/cli-run --present hidden`）

- 已越过：`0x004BECD0`、`0x004D44B0`、`"This Ogg bitstream does not contain Vorbis audio data."`、`0x004D8CB0 @ 0x004D8DA2`/`0x004D8E11`、`0x004E49C0`、`0x004D9270 @ 0x004D9354`、`agerc!_GetInstance@0`、`0x004904D0`、`0x004E4BF0` (`0x004D7EB7`)、`_qsort` (`0x004ED5C0 @ 0x004ED65C`)、`0x004B6C30 @ 0x004B6EDB`（音频流写入与 Vorbis 解码主体）、`rva=0xAA570`（`__security_check_cookie` 覆盖 `eax` 导致的 Huffman 空指针崩溃）。
- **当前停点**（`guest_fn_004B6C30` 函数尾声）：
  ```text
  ENCODER=DoSSOggWriter

  Bitstream is 2 channel, 48000Hz 128003kbps
  Encoded by: Xiph.Org libVorbis I 20030909

  age-engine manual trap: func=0x004B6C30 spot=0x004B7092 mnemonic=pop reason=pop_without_push
  ```

## 4. 剩余待办

1. **当前 CLI 停点**：打通 `guest_fn_004B6C30` 的 `0x004B6C7B`/`0x004B6CC5`（`push_cross_block`）↔ `0x004B7092`/`0x004B7093`（`pop_without_push`）尾声配对。
2. **SEH/EH 收敛后续**：P1（`__unwind_handler`/`__call_reportfault`/`__alloca_probe*`/`__NLG_*`，12 函数 / 66 行）、P2（其余 C++ EH / `__ExceptionPtr`，18 函数 / 48 行）、`sub_4137D1`（EH continuation thunk，9 行）。
3. **跨函数内联债务**：`check_cross_fn_inline.mjs` 检出 `P0=0 P1=421 P2=0 P3=0`（主要为 CRT/Concurrency/EH 的 `proc → collapsed` 质量问题，不阻塞正确性）。
4. **待同步的 `emulator-lift` shim**：同前（`user32!DispatchMessageA`/`SendMessageA`/`CreateWindowExA`/`ShowWindow`/`SetTimer`、`winmm!timeSetEvent`/`timeKillEvent`、`d3dx9_43!ID3DXMesh::DrawSubset`、`ddraw!DirectDrawCreate` + `IDirectDrawSurface3::*`、`kernel32!RaiseException`/`RtlUnwind` 等）。
