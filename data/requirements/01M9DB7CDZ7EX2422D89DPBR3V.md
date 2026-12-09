# AOT · 效率前置：清测试/解释器脚手架 + %st 派生 + tick 内联 + 调用点 intrinsic

- id: REQ-01M9DB7CDZ7EX2422D89DPBR3V
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, efficiency, aot, cleanup]

## 背景
独立审计确认：product 已不链解释器，但 `X86` 仍承担生成码 ABI / 服务定位器 / 诊断袋 / 第二上下文
拷贝源；多个 test/interp-only 字段与死管线仍在 product 编译面或热路径上。它们不是 32bpp 无法向量化
的直接原因（guest 形状才是），但持续制造 ABI 约束、布局风险与假 host-call 税。

★ 2026-12-01 alias 负结果（+1.06% / 上界 −1.37%）是旧构建读数；当前树已 `_memcpy → llvm.memmove`、
LTO 已内联 `_lift_cc_4E74B0`（最终二进制 0 个 `bl`）⇒ 旧读数只作风险提示，收益判据必须用当前 build
重新 A/B（同机交替，⛔ 不读历史单点）。

## 收什么

### P0 · 删除零消费者死脚手架（product 行为不变）
- `lift_intrinsic_memcpy_gate/do`、`IntrinsicWhy`、`kMemcpyFastMaxBytes`、计数器；`--no-intrinsics`
  与 `intrinsics:` readout；`aot/intrinsics.txt` / `aot-intrinsics.md` 中与当前 IR 相反的“闸门 + 回退”
  契约；CTest `lift-intrinsics` + `mutate-check` 对应条目。
- `X86::readMem…push32`、`lst`、`machine` / `class Machine;`、`rep_bulk` 测试开关；`X86::cache/cache_hooks/
  BlockCacheHooks` + `lift_note_write` 的 SMC 半边；`src/win32-shim/ddraw.cpp` 的 interp include。
- 测试面：删 `lift-interp`/`lift-session`/`src/interp`/`src/session/audio_interp_feeder.*`；
  74 个不用 `Machine` 却链 `lift-session` 的 target 先改链 `amayui-runtime`；A 组 12 + oracle 删，
  B 组 56 个产品合同改 fake-X86/AotHost（别连断言一起删）；修 `data/requirements` 的 `verify:` 锚。

### P1 · 唯一 ABI 级改动：`%st = gep(%cpu,0)`
- `LiftFn(cpu, mem, ea)`；入口 `%st = getelementptr i8, ptr %cpu, 0`；`%st+0..32` 与 `%cpu.insns`
  按常量偏移分开（**不靠 `noalias`**）；`%cpu` 仍是 helper 上下文，`%mem` 仍是平行参数。
- 音频 feeder 走 `liftRegsView(cpu)`；`LiftRegs` / 搬运函数保留给测试（P1b 再删 helper 的 `st` 参数）。

### P2 · 去掉每块/每像素的假 host-call 税
- `lift_tick` 发射改为内联 `load/add/store %cpu.insns`（`kInsns` 进 `x87_layout.h`，`1688 + kStringAbiSkew`）；
  guard ON 时才保留探针路径。guard OFF 的 IR 无 `call @lift_tick`。
- **P2b（调用点 memmove）延后**：当前 `.tmp/ab/new` 的 `bl _lift_cc_4E74B0` = 0（LTO 已把 206 个 IR call
  内联成 memmove 序列）；调用点替换只改 IR 形状、收益接近 0，且要复制“dst 可覆写返回地址槽 ⇒
  memmove 后动态读 `[esp]`”到 206 个站点。保留根入口。
- ⛔ “去掉每块 `syncBeforeHostCall()` 的 `%st` 写回”与 E2/S2 寄存器缓存设计冲突：那是把块内缓存物化到
  `cpu.r[]`，不是自拷贝。P1 只去掉 `%st`/`%cpu` 的别名不确定性。

## SAVE23 复现路径与当前基线（2026-12-09）
- 路径：`repo:saves/SAVE23.DAT` → `repo:apps/emulator-lift/scripts/plugins/routes/scenario-save23-field.ts`
  （slot 23 → `FIELD.BIN` → move/click `(640,550)` → 点击后 8 s 采样）；命令骨架见
  `repo:docs/03-emulator/aot-memmove-ab.md` §1（私有 `--appdata` 拷贝）。
- 当前 HEAD（`619a8613`，20:22 CST）参考读数：帧 194 = 1067.994 ms / 2,157,242,416 insns；帧 209 =
  105.738 / 97,197,877；帧 220 = 154.987 / 202,960,176。
- 同机 6 对交替 A/B（base `0316da99` vs new `619a8613`）：大尖峰中位 **1253.266 → 1094.524 ms
  （−12.67%，6/6 同向）**；`insns` 中位 −0.087%；第二尖峰 −8.38%（4/6，含离群，弱证据）。完整表 /
  限制见 `repo:docs/03-emulator/aot-memmove-ab.md`。
- ⛔ 历史 16:07 单点不再当基线；单点方差 ±12%。后续收益判断用同机交替 A/B，⛔ <5% 不当通过条件。

## 进展与未做（2026-12-09）
- 已做：P0a（gate/do + `--no-intrinsics` + `lift-intrinsics` CTest/夹具删除；旧锚迁 `lift-emit-edges`）·
  P2a（`--tick-inline`，74,710 站点）· P1a（3 参 `LiftFn` + `%st = gep(%cpu,0)` + feeder 走别名）；静态读数与 A/B 见 `repo:docs/03-emulator/aot-tick-inline-p1.md`。
- P0 测试面：批次 1 已做（A 组 + 纯 oracle 删除、71 target 改链，`9b01cafe`）；批次 2 低风险 **21/21**
  已做（`fake_x86.h` + 2a/2b/2c，`7c986ca0` / `e88a2820` / `b4007794`）。**当前状态 = 待启动 2B**
  （23 个中风险，先扩 `fake_x86.h` 的 FontEngine / AudioEngine / GuestCallStack / TEB）；2C 11 个中
  7 个 run-loop 项待裁决“缩水 / 保留”；批次 4（删 `src/interp` / `lift-session`）与 P1b / P2b /
  guard ON / 音频 feeder 端到端未做。
- 判据口径：P2 的“调用点 0 个 `call _lift_cc_4E74B0`”**不适用**（P2b 延后）；当前判据 = guard OFF IR
  无 `call @lift_tick`、`_memcpy` 根入口有 `llvm.memmove`、语义指纹（exit / stop 原因 / arena）不变。
## 判据
- `cmake --build --preset macos-arm64` 绿；只跑改动面具名 CTest，不跑全量（AGENTS §18）；
  `pnpm tools requirements validate` 绿（含锚点迁移）。
- P0：IR 中 gate/do 调用 = 0；`--no-intrinsics`/`lift-intrinsics` 不存在；product 头无
  `readMem…push32`/`lst`/`machine`/`BlockCache`；`ddraw.cpp` 不再 include interp；链接图不变。
- P1：`LiftFn` 无 `%st`；feeder 走 `liftRegsView`；`%st` GEP 全落 `%cpu+0..32`；调用点不再传 `%st`。
- P2：guard OFF 的 IR 无 `call @lift_tick`；`_memcpy` 根入口有 `llvm.memmove`；语义指纹不变。
- 当前 build A/B：静态 `%st` load/store、`__text`、call 站点；SAVE23 两尖峰 `insns`/帧墙钟；
  ⛔ 旧读数不当 gate；⛔ <5% 墙钟不当通过条件。

## 不做

- ⛔ 为 32bpp 重设计 ABI/内存模型；全局 `noalias %mem`；loop versioning 写成 439200 特判。
- ⛔ 全局/TLS `cpu`/`mem`；per-EA override / 宿主重实现（AGENTS §12.5/§12.8）。
- ⛔ 保留 `Machine`/`lift-session`/解释器测试；没有“只能靠 Machine 验证”的产品行为。
