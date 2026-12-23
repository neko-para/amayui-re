# U1 · D-ABI 支持 fs:/gs: 内存操作数（fs:0 读写；0x45EAC0 入口）

- id: REQ-01M9V0F5MZC2J9DAV6H2BKMY1K
- type: req
- status: done
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- verify: apps/emulator-lift/tests/CMakeLists.txt#proto-fsgs-lifted
- tags: [emulator-lift, aot, fsgs]

## 收什么

D-ABI 支持 `fs:` / `gs:` 内存操作数。已实现（2026-12-16，提交 `3e2f3ef7`）：`FnEmit::eaOf` 的 D 分叉走 `%host` → `HostCtx.cpu`（`offsetof`）→ `X86.fs_base/gs_base`（两级取址）；删除 `protoDabiNeedsCpuReason` 的 fs/gs 内存操作数拒因；当时保留段寄存器操作数门与 1/2/4 字节大小门（2026-12-16 C2-1 `c4b692e3` 已删段寄存器门；1/2/4 门仍在）；U 体 `%cpu` 路径不变。设计：`docs/03-emulator/v13/s4b/fsgs-design.md`。

## 预算（2026-12-15 用户裁决：接受边界扩大）

- 保持 `LIFT_AOT_SPLIT=8`；ON split=8 实测 `max-part=21,376,838 B`（part04）。按 `max(20 MiB, (ceil(M/1 MiB)+1)*1 MiB)` 定固定上界 **22 MiB = 23,068,672 B**；`lift_gen.cpp` 的 `kMaxPartBytes` 与 `tests/cmake/lift_aot_split.cmake` 两处同步；`--verify-split` 与手工脚本均 OK。⛔ 不做无界/动态上界；后续 IR 缩减时再按实测定新上界。

## 判据 / 读数（ON split=8，1,332 根）

- `specialized=1003 skipped=329`（基线 `811/521`，+192）；`fs:/gs: memory operand` 234 → 0；`skip 0x45EAC0` 消失。
- skip 直方图（329）：x87 170 · S5 call site 104 · div/idiv 31 · D-D canonical 12 · atomic 4 · host hook 2 · S5/B resume 1 · segment register 1 · cmpxchg 1 · packed 1 · SSE 1 · intrinsic 1（部分 fs/gs 根改由第二拒因跳过，未放宽其它门）。
- `0x45EAC0` 进入 D 入口：`le_hit_45EAC0 → {i32 0, ptr @g_45EAC0}`；`@g_45EAC0_s` 内 3×两级取址（`%host+272` → `load ptr` → `+52` → `load i32`），全 part 无对 `%host` 直接 +52/56。
- boot-240：exit 0 / stop `00498AE4` / frames 240 / arena `108595152/108595152/21` / misses 0 / shim-shell-esp-bad 0 / `sync-call=2/2/0`；SAVE10：exit 0 / survived / `sync-call=44/44/0` / 无 loud stop。
- 具名 CTest（ON）：`lift-aot-split-manifest` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook` / `proto-fsgs-lifted` 4/4；OFF 还原后 `--verify-split` OK（`max-part=19279084 B`）、夹具仍 Passed。
- 守卫：`tools/test/dabi-fsgs.test.mjs`（源码形状 4/4；变异：加回 fsgs gate ⇒ 红）；`proto-fsgs-lifted`（合成 PE 运行期：错 canonical `state.s.fs_base` vs 正确 `X86.fs_base`，读/写断言；变异读 `%host+52` ⇒ 5 checks 红，已还原绿）。
- 相关纯门禁：`cmake-test-entry` / `ledger` / `cmake-print-ascii` 与守卫共 56/56 通过（修复过 CTest/finish 标签不一致）。工作稿与日志：`docs/03-emulator/v13/u1-fsgs/`。

## 未做

- 运行期只覆盖 `fs:0` 32 位 `mov`；`gs:`、非零 disp、32 位回绕、`0x45EAC0` 的 SEH 异常路径（handler `0x515560`）未做运行期断言。
- `lea` / rep-string 的 fs/gs 语义未实现、也不声称支持；单独登记 `REQ-01M9X80AARHHXPTKR15KGSPVD0`。
