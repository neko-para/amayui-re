# AOT · tick 内联（P2a）与 `%st = gep(%cpu,0)`（P1a）· 实现与读数（2026-12-09）

> 口径：只跑改动面具名 CTest；⛔ 不跑全量。墙钟用同机交替 A/B；读数只作归因，不是 test 断言。
> 平台 macOS 26.3.1 arm64（M3 Pro）· RelWithDebInfo · Ninja · `LIFT_AOT_HOST_DEPTH_GUARD=OFF`。
> 源码：`main` HEAD `619a8613` + 未提交的 P0a / P2a / P1a。

## 0 一句话

- **P2a**：`lift_tick` 的发射从 `call @lift_tick` 改成内联 `load i64 / add i64 / store i64 %cpu.insns`
  （guard OFF；guard ON 仍走 call）。站点 74,710 个。
- **P1a**：`LiftFn` 从 `(st, mem, ea, cpu)` 改成 `(cpu, mem, ea)`；入口 `%st = gep(%cpu,0)`；
  `%st+0..32` 与 `%cpu.insns` 变成同基址常量偏移，BasicAA 不再需要假设两个 `ptr` 可能 alias。
- **P2b 延后**：当前机器码 `bl _lift_cc_4E74B0` = 0（LTO 已把 206 个 IR call 内联）；调用点替换只改 IR
  形状、收益接近 0，且要复制“dst 可覆写返回地址槽”的动态 `[esp]` 语义到 206 个站点。
- **P1b 已做**（2026-12-09 · win32 `windows-x64` 全量重建）：helper 的 C ABI **删掉 `st`** ——
  `lift_shim` / `lift_shim_id` / `lift_shim_import` / `lift_shim_reg` / `lift_clock_ms_direct` /
  `lift_peek_direct` / `lift_rep_bulk` / `lift_dyn` 都只收 `cpu`；`lift_dyn` 采用 **`(cpu, ea)`**
  （父级裁决 = 备选 B，**没有**加 `musttail`）。寄存器现场的唯一来源就是 `cpu.r[]`（生成物入口的
  `%st` 是它的同基址别名）。产品三处调用点（`aot_run` / `aot_winmm` / `aot_feeder`）只剩 `cpu`；
  `lift::regsAliasCpu` 与所有物化 / 回读一起删除；`LiftRegs` / `liftRegsToCpu` / `liftCpuToRegs` /
  `liftRegsView` 保留给测试 / 诊断。
  ★ 静态判据（`cd apps/emulator-lift/out/aot`；`rg -c --fixed-strings -g 'lift_aot.part*.ll' '<串>' .`
  按文件求和）：`call void @lift_tick` = **0** · `getelementptr i8, ptr %cpu, i64 0` = **10,987**
  （10,979 站点 + 8 条头注释；`define i32 @lift_cc_` = 10,979 互为校验）· `, ptr %st, ptr %cpu)` = **0** ·
  `@lift_dyn(ptr %cpu, ptr %st` = **0** · `declare i32 @lift_dyn(ptr, ptr, i32)` = **0** ·
  `llvm.memmove` = **17**；另 `@lift_dyn(ptr %cpu, i32` = 3,541（与 P1b 前同数）。

## 1 静态读数（`apps/emulator-lift/out/aot/lift_aot.part*.ll`）

| 判据 | P2a+P1a 后 | 说明 |
|---|---:|---|
| `call void @lift_tick` | **0** | guard OFF 的内联形状 |
| `declare void @lift_tick` | **0** | 只有 call 路径才 declare |
| 内联 tick 的 `load i64, ptr` | **74,710** | 与 HEAD IR 的 `call @lift_tick` 站点一一对应 |
| `define i32 @lift_cc_*` | **10,979** | 与 P2a 前相同 |
| `%st = getelementptr i8, ptr %cpu, i64 0` | **10,979** | 每个入口一条（裸串 10,987 = +8 条头注释） |
| 旧 4 参 `ptr %st, ptr %mem, i32` | **0** | `LiftFn` 形状已切换 |
| `call i32 @lift_cc_4E74B0` | **206** | P2b 未做；LTO 已在机器码层内联 |
| `part07.ll` | **19,096,870 B** | < 20,971,520 B（`lift-aot-split-manifest` 绿） |

机器码（`libamayui-core.dylib`，arm64）：

| 量 | P2a | P1a | 说明 |
|---|---:|---:|---|
| `bl _lift_tick` | 0 | 0 | LTO 早已内联；P2a 是 IR 形状 |
| `ldr … #0x690` | 64,911 | **59,277（−8.68%）** | P1a 的常量偏移让 LTO 合并访存 |
| `__text` | 15,994,376 | **15,798,064（−1.23%）** | 静态判据，不是墙钟 |

## 2 语义指纹

- `exit=0` + `stop` 原因 `plugin-exit` + arena 四项
  （`in_use=108,905,472 / peak=118,762,248 / surfaces=283 / heap_blocks=19,845`）逐位相同。
- `insns` 在 8 s 墙钟采样路线上有 ~0.003% 抖动（同二进制自身两次跑也会差）；⛔ 不据此判回归，
  也不据此记收益。它不是 §12.6 的完整确定性指纹（`stop @ eip` 随跑次变）——已知限制。
- 生成期静态对齐：HEAD IR 的 74,710 个 `call @lift_tick` ↔ 74,710 个内联站点（每站点 1→3 语句，无站点增删）。

## 3 墙钟 A/B（P1a 候选 vs HEAD）

3 对顺序平衡（new→p1、p1→new、new→p1），同一 pristine appdata、同一 SAVE23 命令：

| pair | new（HEAD）大尖峰 | p1 候选 | Δ |
|---:|---:|---:|---:|
| 1 | 1040.600 ms | 1000.357 ms | −3.87% |
| 2 | 1025.977 ms | 946.708 ms | −7.73% |
| 3 | 1114.289 ms | 1065.220 ms | −4.40% |
| **中位** | **1040.600** | **1000.357** | **−3.86%** |

- 3/3 同向为负，但中位 **<5%** ⇒ 按 AGENTS §12.6 **不当通过条件**；只能记“无明显回归”，
  ⛔ 不记“P1a 有 3.86% 运行时收益”。真正的判据是 §1 的静态 `__text` / `ldr #0x690`。
- 第二尖峰中位 155.412 → 153.677 ms（−1.12%），同样不显著。

## 4 复现

```bash
cd apps/emulator-lift
cmake --build --preset macos-arm64

# 静态
cd out/aot
grep -h 'call void @lift_tick' lift_aot.part*.ll | wc -l          # 0
grep -h 'load i64, ptr' lift_aot.part*.ll | wc -l                 # 74,754（含 44 条非 tick 的 i64 访存）
grep -h 'getelementptr i8, ptr %cpu, i64 0' lift_aot.part*.ll | wc -l  # 10,987（10,979 + 8 注释）
grep -h 'call i32 @lift_cc_4E74B0' lift_aot.part*.ll | wc -l      # 206

cd ../..
otool -tvV out/libamayui-core.dylib | grep -c 'bl.*_lift_tick'    # 0
otool -tvV out/libamayui-core.dylib | grep -c 'ldr.*#0x690'       # 59,277
size -m out/libamayui-core.dylib | awk '/Section __text:/{print $3}'  # 15,798,064
```

具名 CTest（本改动面）：`lift-abi-probe` · `lift-emit-edges` · `lift-ir-proto` · `lift-ir-gen-proto` ·
`lift-ir-gen-shim` · `lift-abi-probe` · `lift-s7-structured` · `lift-s7-indirect` · `lift-ops-diff` ·
`lift-x87-diff` · `lift-aot-split-manifest` · `lift-aot-ir-verify`；另 `fault-report` / `lift-shim-import*` /
`lift-gpr-*` / `aot-audio-*` 已跑绿。

## 5 未做 / 风险

- **P1b 的 `musttail` 未做**：`lift_dyn` 现在是 `(cpu, ea)`（备选 B），与 `LiftFn(cpu, mem, ea)`
  的形参个数不同（2 vs 3）⇒ 仍不能上 `[[clang::musttail]]`；TCO 继续由 objdump 复核（`lift_dyn`
  结尾必须是 `jmp`，不是 `call` + `ret`）。把它改成 `(cpu, mem, ea)` 与 `LiftFn` 对齐签名是独立的
  可选性能项（父级裁决：本单不加）。
- ★ P1b 的测试面：`lift-shim-import/alias-st`、`lift-shim-import/peek-direct-nonalias`、
  `lift-shim-import-reg/direct-nonalias` 三条用例**删除** —— 它们守的性质（"实现不许解引用 / 写 `st`"、
  "非别名调用方 st→cpu / cpu→st"）在 ABI 里没有 `st` 之后是**结构性事实**，用例失去表达对象
  （⛔ 不是弱化；测试夹具要 `LiftRegs` 镜像时自己 `liftRegsToCpu` / `liftCpuToRegs`）。
- **P2b**：调用点 memmove 未做；保留根入口。若未来 LTO 不再内联，再按设计 §2.4 做（必须保留
  “push 返回地址 + memmove 后动态读 `[esp]`”的语义）。
- **guard ON 已实测（2026-12-10）**：ON 档 IR `call void @lift_tick` = **74,710**、`declare` = 8；OFF 档两者 = 0。
  短 run（boot 60 帧）读 `host-depth: max=1472 B limit=1048576 B`，`LIFT_AOT_HOST_DEPTH_LIMIT=0` 打 `off`，
  `=1024` 触发 exit 70。完整命令/读数见 `repo:docs/03-emulator/aot-host-depth-guard.md`；⚠ 1472 B 只是 boot 窗口，
  ⛔ 不是引擎最深深度。
- **音频 feeder 端到端已跑（2026-12-10）**：SAVE23 + `--audio sdl` 三跑 `fills=46/47/47`、`underruns=0`、
  `stop=plugin-exit`；`--audio-dump` 退路 `fills=52`。见 `repo:docs/03-emulator/aot-audio-feeder-e2e.md`。
- **P2a 内联分支的计数没有 CTest 覆盖**：`lift-ir-gen-proto` / `lift-ir-gen-shim` 链的是不传
  `--tick-inline` 的 `golden_gen.ll`（call 分支）。内联与 `lift_tick` 都是 `uint64_t += n`、站点一一对应，
  但“改坏内联计数”目前不会被测试抓到（复审已登记）。
