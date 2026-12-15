# U1 · D-ABI 支持 fs:/gs: 内存操作数（fs:0 读写；0x45EAC0 入口）

- id: REQ-01M9V0F5MZC2J9DAV6H2BKMY1K
- type: req
- status: open
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- tags: [emulator-lift, aot, fsgs]

## 收什么

D-ABI 支持 `fs:` / `gs:` 内存操作数（当前 skip 234 根，最大一类；234 根全部只有 `fs:0`，32 位 `mov` 读写，无 gs/非零偏移）。设计已备：`docs/03-emulator/v13/s4b/fsgs-design.md`（方案 A：D 体 `eaOf` 经 `%host` → `HostCtx.cpu` → `X86.fs_base/gs_base`；删 `protoDabiNeedsCpuReason` 的 `fs:/gs` 拒因；保留 8/16/32 字节与段寄存器操作数门；不读 `%host+52`）。

## 预算（2026-12-15 用户裁决：接受边界扩大）

- `REQ-01M9V0EQNKQK90HRYVGVRX171T` done：保持 `LIFT_AOT_SPLIT=8`，提高 `kMaxPartBytes`（`lift_gen.cpp` + `tests/cmake/lift_aot_split.cmake` 两处同步），因为后续 IR 会缩减回来。U1 实现时按实测 `max-part` 定新上界（⛔ 不做无界；⛔ 不改 split）。
- 当前 `max-part=20,461,026 B`（余量 510,494 B）；fs/gs 预计新增约 210 个根、全树 +14.2–20.1 MB。

## 判据（实现后）

- 1,332 根 ON split=8：`skip 0x45EAC0` 消失、`specialized/skipped` 按实测记录、fs/gs 直方图下降；`--verify-split OK` 且 `max-part` 在新上界内；boot-240 / SAVE10 指纹不变；具名测试（`lift-aot-split-manifest` / `lift-aot-ir-target-attrs` / `lift-gen-host-hook` / `sync-call` 等）绿。
- 守卫：`fsgs-design.md` 建议的 `tools/test/dabi-fsgs.test.mjs` 源码形状守卫（D 分支两级地址、不得用 `%host+52`/`cpuGep`、gate 已删、段寄存器门仍在）。

## 未做

- 实现 + 守卫 + ON 验证；U2 font 同步依赖本单把 `0x45EAC0` 变成 D 入口。
