# AOT · 效率前置：清测试/解释器脚手架 + %st 派生 + tick 内联 + 调用点 intrinsic

- id: REQ-01M9DB7CDZ7EX2422D89DPBR3V
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, efficiency, aot, cleanup]

## 背景

独立审计确认：product 已不链解释器，但 `X86` 仍同时承担**生成码 ABI 对象 / 服务定位器 /
诊断袋 / 第二上下文拷贝源**；多个 test/interp-only 字段与死管线仍在 product 编译面或热路径上。
它们不是 32bpp 无法向量化的直接原因（guest 形状才是），但持续制造 ABI 约束、布局风险与假 host-call 税。

★ 2026-12-01 的 alias 负结果（+1.06% / 上界 −1.37%）是**旧构建**读数；当前树已
`_memcpy → llvm.memmove` 且 LTO 已内联 `_lift_cc_4E74B0`（最终二进制 0 个 `bl`）。
⇒ 旧读数只作风险提示，**不否决结构正确的优化**；收益判据必须用当前 build 重新 A/B。

## 收什么

### P0 · 删除零消费者死脚手架（product 行为不变）

- `lift_intrinsic_memcpy_gate/do`、`IntrinsicWhy`、`kMemcpyFastMaxBytes`、计数器；
  `--no-intrinsics` 与 `intrinsics:` readout；`aot/intrinsics.txt` / `aot-intrinsics.md` 中已与
  当前 IR 相反的“闸门 + 回退”契约；CTest `lift-intrinsics` + `mutate-check` 对应条目。
- `X86::readMem…push32`、`lst`、`machine` / `class Machine;`、`rep_bulk` 测试开关
  （保留 `repBulkPlan` / 诊断计数）。
- `X86::cache/cache_hooks/BlockCacheHooks` + `lift_note_write` 的 SMC 半边（先改 4 处 product 读取）。
- `src/win32-shim/ddraw.cpp:47` 的 interp include。
- 测试面：删 `lift-interp`/`lift-session`/`src/interp`/`src/session/audio_interp_feeder.*`；
  74 个不用 `Machine` 却链 `lift-session` 的 target 先改链 `amayui-runtime`；A 组 12 + oracle 删，
  B 组 56 个产品合同改 fake-X86/AotHost（别连断言一起删）；修 `data/requirements` 的 `verify:` 锚。

### P1 · 唯一 ABI 级改动：`%st = gep(%cpu,0)`

- 音频 feeder 改 `liftRegsView(cpu)`（winmm 已如此）→ 删 `LiftRegs`/`regsAliasCpu`/
  `liftRegsToCpu/ToRegs` 的 product 路径。
- `LiftFn(cpu, mem, ea)`；入口 `%st = getelementptr i8, ptr %cpu, 0`。
- 目标：`%st+0..32` 与 `lift_tick` 的 `%cpu+0x690` 按常量偏移分开；**不靠 `noalias`**。
- `%cpu` 仍是 helper 上下文，不能删；`%mem` 仍是平行参数。

### P2 · 去掉每块/每像素的假 host-call 税

- `lift_tick` 发射改为内联 `load/add/store %cpu.insns`（`kInsns` 进 `x87_layout.h`）；
  guard ON 时才保留探针路径。
- `_memcpy` 调用点：callee ∈ `aot/intrinsics.txt` ⇒ 在**调用点**发 `llvm.memmove` + EAX/ESP/ret
  （判据是 callee，不是调用者 EA）；不再每像素 `call _lift_cc_4E74B0`。
- 目标：去掉每块 `syncBeforeHostCall()` 的 `%st` 写回与每像素 guest call；不新增 per-EA override。

### P3 · 上下文三分（P1/P2 之后评估）

`CpuState`（POD，生成码唯一偏移面）+ `GuestMemory`（`%mem`）+ `HostServices*` + `DiagState*`
（`last_eip` 环 / `host_call_depth` / `rep_bulk_*` / `audio_feeder` 独立分配）；第二上下文不再整份
拷贝 `X86`。结构正确性收益，收益判据用当前 build。

## 判据

- `cmake --build --preset macos-arm64` 绿；只跑改动面具名 CTest，不跑全量（AGENTS §18）。
- P0：IR 中 gate/do 调用 = 0；`--no-intrinsics`/`lift-intrinsics` 不存在；product 头无
  `readMem…push32`/`lst`/`machine`/`BlockCache`；`ddraw.cpp` 不再 include interp；product 链接图不变。
- P1：`LiftFn` 无 `%st` 参数；product 无 `LiftRegs`；feeder 走 `liftRegsView`；`%st` GEP 全落
  `%cpu+0..32`；调用点不再传 `%st`。
- P2：默认（guard OFF）IR 无 `call @lift_tick`；`_memcpy` 调用点无 `call _lift_cc_4E74B0`；
  IR 有 `llvm.memmove`；语义指纹（`exit`/`frames`/`stop @ EA`/arena/table misses）不变。
- 当前 build A/B：静态 `%st` load/store、`__text`、call 站点；SAVE23 两尖峰 `insns`/帧墙钟；
  ⛔ 旧读数不当 gate；⛔ <5% 墙钟不当通过条件。
- `pnpm tools requirements validate` 绿（含锚点迁移）。

## 不做

- ⛔ 为 32bpp 重设计 ABI/内存模型；全局 `noalias %mem`；loop versioning 写成 439200 特判。
- ⛔ 全局/TLS `cpu`/`mem`（每线程一个可另议，但不解决 alias）。
- ⛔ per-EA override / 宿主重实现（AGENTS §12.5/§12.8）。
- ⛔ 保留 `Machine`/`lift-session`/解释器测试；没有“只能靠 Machine 验证”的产品行为。
