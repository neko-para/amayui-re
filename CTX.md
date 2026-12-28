# CTX — 交接快照（2026-12-28 · main）

> 本文件仅记录当前交接状态；真源仍是 git、`docs/` 与源码。
> 代码基线：`c14d2f7c`（`fix(age-engine): keep ESP values on the legacy pending bridge`，未 push）。
> `main` 与 `dev` 两个工作树都在 `c14d2f7c`（dev 已收口后 fast-forward），两树工作树干净。

## 1. 本轮主要推进（`aae68983 → c14d2f7c`）

### 1.1 flag_prev_no_produce / flags 分析
- `72ea8fd8`：`lower.cpp` 修正静态 8/16 位移位的 flags 分析（`flag_effect_for` 定义 ZF/SF/PF；CF 按 `count <= width` 定义且 CF 位按 `width - count`/`count - 1` 计算；OF 仅 `count == 1` 定义；`count >= width` 的 CF 保持未定义）。新增合成守卫 `guard_static_shift_flags`。
- `0x00436921` 的 `flag_prev_no_produce` 消失，`sub_4367B0` 转为 `emitted_auto`。
- 当前仍余 7 条 `flag_prev_no_produce`，均已确认是 manual 前驱的伴生（按用户 2026-12-28 口径不强行修复）：
  - `0x0046259D`/`0x00463936`/`0x0046657D`/`0x00467A16`（`cmp [ebp+edi*4+var],0` 为 `frame_indexed` manual_pre）
  - `0x004F7CAC`/`0x004F9AE5`（前驱 `bt esp,...` 为 `esp_relative` manual_pre）
  - `0x00506EDC`（前驱 `dec` 为 `frame_register_read` manual_pre）

### 1.2 emulator-lift shim 同步（dev → main）
按用户口径严格比照 emulator-lift 已实现语义（除可证明一致的重构不改行为）：
- 新增 WinMM 多媒体定时器服务 `winmm_timers.{h,cpp}`：独立宿主线程 + 私有 guest `ThreadCtx`/TEB/arena `HostStack`/`ThreadActivation`；支持 one-shot/周期、`TIME_KILL_SYNCHRONOUS`、回调参数与错误码；`ProcessState::alloc_guest_thread_id()` 统一线程 id 发号；`address_layout.h` 预留 WinMM 回调栈区间。
- DirectDraw：`DDRAW.dll!DirectDrawCreate` 动态导出 + `IDirectDraw2`/`IDirectDrawSurface3` COM 运行时（`src/runtime/win32/ddraw.cpp`）；动态导出表现在 14 项。
- `ID3DXMesh::DrawSubset` 走现有 D3D9 pipeline 实现。
- user32：CreateWindowExA 同步 WM_CREATE（返回 -1 销毁）、DestroyWindow WM_DESTROY、ShowWindow WM_SIZE、UpdateWindow WM_PAINT、SetTimer/KillTimer 定时器泵 WM_TIMER、WaitMessage 的 SDL 宿主事件非阻塞泵。
- GDI DC 表面基建：DDraw `GetDC` 绑定的 GDI DC 按 lift `gdiDrawText` 语义栅格化写像素（FreeType 覆盖率、OPAQUE/TRANSPARENT、颜色、CP932/UTF-8、裁剪、16/32bpp 掩码）；屏幕/display DC 保持 lift 的记账语义；surface 销毁后旧 DC 的 TextOutA 按 lift 走 `surface_missing` 响亮 abort，`ReleaseDC` 返回 `DDERR_INVALIDOBJECT`，`Lock` 在有未释放 DC 时 `DDERR_SURFACEBUSY`；无宿主字体时 TextOutA 返回 0。
- 与 lift 对齐的记录型/降级行为保留：`SetTimer lpTimerFunc` 只记录不调用（lift 口径）、无 surface DC 的 TextOutA 只记账、DDraw 未列槽 loud trap。
- 相关提交：`5ecc8e4b`、`b666c8d2`、`0086f1cf`、`91ab452f`、`1ba5f5b5`、`d5756f10`、`62137ebc`、`efaffa69`、`8fa99dea`、`87881e2b`、`10e16de1`、`bfec1db2`；收口 merge：`cc3b192d`、`3599b345`。
- 集成守卫修复：`3fb07636`（`body_emit_guard` 3 条过期 save-like fixture，按 `faf72bcd` 的配对 pop 契约更新）；`bfec1db2`（`runtime_l0_guard` 动态导出 13→14，含 DDraw DirectDrawCreate）。

### 1.3 SEH/EH 梳理与设计（仅设计，未实施）
- 提交 `e1d8e91e`，落点 `docs/05-redesign/2026-12-28-seh-recognition/`：
  - `survey.md`：52 个 SEH/EH 运行时/原语/碎片组（P0 10 已 host_override + 42 个 manual 函数/154 行），另 25 个含 EH 痕迹的普通函数 100 行；盘点是 `a1fef4a9` 快照，**栈重构后需复核**。
  - `design.md`：显式冻结 EA 表 `abi/eh-runtime.tsv` + `EmitStatus::NotGenerated`；`host_override` / `not_generated` 两类处置；直接 call/tail-jmp 到 EH 目标在 ABI 门前直接 noreturn `rt::seh_unimplemented` abort；thunk 边界识别；可达 handler 升级 abort；父级裁决见 §0。
- **尚未实施**；不涉及异常分发/展开支持（核心策略：不支持异常，触发点直接 abort）。

### 1.4 sub_4DA000 分析与统一 ESP/EBP 帧寻址重构
- 只读分析（[`docs/05-redesign/2026-12-28-stack-anchors/analysis.md`](docs/05-redesign/2026-12-28-stack-anchors/analysis.md)）：`sub_4DA000` 11 个 spot = 7 个 `lea arg_address_taken` + 4 个 `fld frame_indexed`，全部是局部数组索引；根因是 `plan_frame_usage` 按寄存器身份把 `base_esp` 判 `clean=false` 导致 frame image 关闭（5 处 `fstp [esp+disp]` 只是恰好触发），非形态不可算。
- 实现（`415922db`、`9bca747d`、`4c73e60b`、`c14d2f7c`）：StandardEbp 栈关系分析（probe 只进 relation 不进 D、dyn alloca 处理、未知/间接 call → Unknown）、共享 resolver、ESP/EBP 同坐标；`plan_memory`/`plan_x87_memory`/LEA/`read_operand` 共用；统一 frame storage/anchor 发射（`FrameScope(D)` + `frame_buf_ptr_uninit(D)` + 单 `dyn_esp`）；任意 pending 存在时 ESP relation 值物化 fail-closed；新增 `frame_buf_ptr_uninit` 保持旧零化/非零化语义分离。
- 复审：设计复审 + 3 轮变更复审均完成（见 `docs/05-redesign/2026-12-28-stack-anchors/design-review.md`、`impl-review.md`），临时变异均红→还原→绿，最终放行。
- 结果：`0x004DA000` 11→0 `emitted_auto`（`FrameScope(0x7f40)` + `frame_buf_ptr_uninit(0x7f40)` + 单 `dyn_esp`，无 MANUAL）；`0x004E70FD` 1→0 `emitted_auto`；`0x0050C87B`、`0x004B06D0` 相对改前基线仍 manual；auto→non-auto=0。
- 生成物变化：36 个函数 body 变化（主要为 `frame_base()` 文本 → typed `frame_buf` 等价改写）；4 个 dyn+frame 存储变化（`0x004DA000`、`0x004E2130`、`0x005085DE`、`0x0050C4D0`）；`0x004F7C70`/`0x004F9AB0` 仍 manual，仅 `bt/bts` reason 由 `esp_relative` 变 `form_unsupported`。

## 2. 当前读数（`c14d2f7c`，5,550 组，`generated/` 已按当前 HEAD 重生成）

默认模式（未开 `--optimistic-indirect-pending`）：
- `status_emitted_auto`：**5,229**
- `status_emitted_local_manual`：**194**
- `status_host_override`：**127**
- `status_manual_function`：**0**
- `manual_rows`：**619**（数据行）
- `incompatible.tsv`：121 数据行
- `indirect_calls.tsv`：5,666 数据行（`auto_inferred` 5,470 / `auto_override` 142 / `manual_ambiguous` 46 / `manual_unsupported` 8）

`--optimistic-indirect-pending` 模式（输出在 `.tmp/ctx-opt-out/`）：
- `emitted_auto`：**5,246**；`emitted_local_manual`：**177**；`host_override`：**127**
- `manual_rows`：**569**；`incompatible.tsv`：92 数据行
- `indirect_calls.tsv`：5,666 数据行（`auto_inferred` 5,499 / `auto_override` 142 / `manual_ambiguous` 17 / `manual_unsupported` 8）

具名 CTest（当前 HEAD）：
- main（最终状态无优化模式生成物）：`age-engine-body-emit`、`age-engine-body-abi`、`age-engine-group-corpus`、`age-engine-runtime-l0` → **4/4 passed**（`runtime-l0` 已在用当前 `generated/` 重建后复验，17.67s）。
- 合并 shim 后曾跑：`age-engine-d3d9-com`、`age-engine-win32-semantics`、`age-engine-host-fns` 通过；dev 侧对应 `age-engine-d3d9-com`/`age-engine-win32-semantics`/`age-engine-runtime-l0` 通过；`gen_win32_shims.py --check` 8 files byte-identical。
- 未跑全量 ctest（按 `AGENTS.md §18` 只跑改动面具名用例）。

## 3. 启动实跑进度（本轮未重新运行，保留上轮记录）

- **本轮没有重新跑 `age_engine_cli`/游戏**；以下为 `aae68983` 时的上一次实测停点，需用当前生成物重新跑确认：
  ```text
  ENCODER=DoSSOggWriter

  Bitstream is 2 channel, 48000Hz 128003kbps
  Encoded by: Xiph.Org libVorbis I 20030909

  age-engine manual trap: func=0x004B6C30 spot=0x004B7092 mnemonic=pop reason=pop_without_push
  ```
- 已越过（旧基线）：`0x004BECD0`、`0x004D44B0`、`0x004D9270 @ 0x004D9354`、`_qsort` (`0x004ED5C0 @ 0x004ED65C`)、`0x004B6C30 @ 0x004B6EDB`（音频流/Vorbis 主体）、`rva=0xAA570` 等。
- 重新跑时注意使用本树 `--appdata .tmp/...`，不要写 `saves/` 或 main 之外树。

## 4. 剩余待办 / 已知残余

1. **启动/CLI 当前停点**：用当前 `generated/` 重跑 `age_engine_cli --appdata .tmp/cli-run --present hidden`（或游戏），确认 `0x004B6C30` 的 `0x004B6C7B`/`0x004B6CC5`（`push_cross_block`）↔ `0x004B7092`/`0x004B7093`（`pop_without_push`）是否仍阻塞；本轮未复测。
2. **SEH/EH 实施**：设计已定稿在 `docs/05-redesign/2026-12-28-seh-recognition/`，待按 `design.md` §0 实施 `abi/eh-runtime.tsv`、`EmitStatus::NotGenerated`、EH 触发点 noreturn abort 与 host stubs；实施前按当前栈重构重新盘点（原 52 组/154 行是 `a1fef4a9` 快照）。
3. **统一栈模型后续（未做，已记录）**：
   - Stage3：pending 全坐标化、EspSlot 坐标/D/materialize 修正；5 个 `call edx` 函数仍 manual（间接调用 stack_args/ABI 未做）。
   - Stage4：frameless/dynamic bounds、fuzzy/EhEbp 之外的 anchor 扩展。
   - S2 已知残余：check 阶段与 emit 阶段的 `(!emit_active_ || pending_.empty())` 门差异（check 可能为不必要 frame image 放行，最终 emit fail-closed），代码注释已记。
   - S5 已接受：ESP-base indexed LEA 与 EBP-indexed 一致走运行时 `frame_indexed_offset` abort。
4. **flag_prev_no_produce 余 7 条**：均为 manual 前驱伴生（见 §1.1），不强行修复。
5. **emulator-lift shim 同步**：本批无已知 lift 偏差；未列 DDraw 槽（如 back buffer/GetAttachedSurface/FlipToGDISurface）按 loud trap。`kernel32!RaiseException`/`RtlUnwind` 仍是诊断 + abort（无 guest SEH 分发）。
6. **跨函数内联债务**：`check_cross_fn_inline.mjs` 本轮未复跑；上次读数 `P0=0 P1=421 P2=0 P3=0`（旧基线，主要 CRT/Concurrency/EH 的 `proc → collapsed` 质量问题，不阻塞正确性）。

## 5. 报告与落点

- SEH/EH 设计：`docs/05-redesign/2026-12-28-seh-recognition/{README,survey,design}.md`
- 统一 ESP/EBP 栈寻址（`sub_4DA000`）分析与设计/复审：`docs/05-redesign/2026-12-28-stack-anchors/{README,analysis,design,design-review,impl-review}.md`
- 本地 scratch（未入库，可按需重生成）：栈重构生成物对比 `.tmp/esp-impl-out/{before,after}/`；optimistic 读数 `.tmp/ctx-opt-out/`
- 默认生成物：`apps/age-engine/generated/`（gitignored，已按当前 HEAD 重生成）
- 两棵工作树：`main` 与 `dev` 同在 `c14d2f7c`，工作树干净，未 push。
