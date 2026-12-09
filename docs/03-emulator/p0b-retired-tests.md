# P0b：退役的解释器测试 / 失去的守卫（2026-12-09 起）

> 本文件记三类事实，**都只供历史与锚点迁移使用**：
> ① **批次 1** 删除的 15 个解释器测试文件（§删除的 15 个文件）；
> ② **批次 4** 删除后失去载体的缺陷锚；
> ③ **批次 2 / 2C / §5** 缩水后**失去的守卫**（2026-12-10 新增，见最后一节）。
> 不是当前守卫清单；当前守卫看 `ctest -N` 与各需求单的 `verify`。
> ⛔ 本文件不伪造等价守卫：写"没有"就是没有。

## 删除的 15 个文件

| 文件 | target | 原 CTest | 处置 |
|---|---|---|---|
| `tests/dispatch.cpp` | `lift-dispatch` | `dispatch` | 解释器 BlockCache 语义；P0b 删除 |
| `tests/dispatch_tax.cpp` | `lift-dispatch-tax` | `dispatch-tax`（LIFT_STRESS） | 解释器派发成本；P0b 删除 |
| `tests/bench.cpp` | `lift-bench` | 无 | 解释器吞吐；P0b 删除 |
| `tests/insn_cost.cpp` | `lift-insn-cost` | `insn-cost` | 解释器块时钟；P0b 删除 |
| `tests/boot_trace.cpp` | `lift-boot-trace` | `boot-trace`（LIFT_STRESS） | 解释器启动 trace；P0b 删除 |
| `tests/profile_window.cpp` | `lift-profile-window` | `profile-window` | 解释器窗口 profile；P0b 删除 |
| `tests/shim_abi.cpp` | `lift-shim-abi` | `shim-abi` | 解释器 trampoline 清栈；P0b 删除 |
| `tests/conformance.cpp` | `lift-conformance` | `conformance` / `conformance-safe` / `conformance-rejects-hollow-case` | 解释器 `exec_*` 语义；P0b 删除 |
| `tests/conformance_cases.cpp` | `lift-conformance` | 同上 | 解释器 `exec_*` 用例；P0b 删除 |
| `tests/input_marker.cpp` | `lift-input-marker` | `input-marker` | 解释器输入脚本调度；P0b 删除 |
| `tests/input_anchor.cpp` | `lift-input-anchor` | `input-anchor` | 解释器输入锚；P0b 删除 |
| `tests/input_expect.cpp` | `lift-input-expect` | `input-expect` | 解释器输入 expect；P0b 删除 |
| `tests/input_unfinished.cpp` | `lift-input-unfinished` | `input-unfinished` | 解释器输入收尾；P0b 删除 |
| `tests/ops_diff.cpp` | `lift-ops-diff` | `lift-ops-diff` | 解释器 vs AOT 逐站点 oracle；P0b 删除 |
| `tests/x87_diff.cpp` | `lift-x87-diff` | `lift-x87-diff` | 解释器 x87 oracle；P0b 删除 |

## 需要新 repro 锚的缺陷

### 01M6JFZ7CCH5DVX510W92VVRHK

- 原标题：A4 的 trace 逐字节判据没有真的比对：boot-trace 只哈希寄存器 / 不跑 `--trace-shims`。
- 历史 repro：`tests/boot_trace.cpp#fnv(h, cpu.r, sizeof(cpu.r))`（随批次 1 删除）。
- 历史证据：`boot-trace` 的两份 `--trace-shims` 输出字节相等且非空（`run1=108914 / run2=108914`）。
- 当前：解释器退役，`--trace-shims` 的 Machine 路径不存在；修复点在 `Machine`/trace 写入路径，随解释器一并退役。
  没有等价 AOT 夹具。本缺陷不再作为活缺陷跟踪；若将来补 AOT trace 合同，另开单。

### 01M6KJWSAVXZ2MHS8E4JA5YBAN

- 原标题：SMC 把 shim 桩块一起丢掉 ⇒ `_memcpy` 调用在桩页上 decode error。
- 历史 repro：`tests/dispatch.cpp#smc-preserves-shim-blocks`（随批次 1 删除）。
- 历史证据：修前停在桩 EA `7FFE0000`、shim 调用 0；修后 `until-ea`、shim 返回值 `0xBEEF0001`。
- 当前：`BlockCache`/SMC 曾是解释器专属（块缓存已于 2026-12-10 删除）；AOT 的 SMC 面只剩
  `lift_note_write` 的 `LIFT_WATCH` 写观察 + 真实 run，没有等价的“桩块保留”夹具。本缺陷随解释器退役关闭。

### 01M7T8MKYFNV1FR1SQAMXBANYT

- 原标题：win32 全量构建的三处 C 警告（`_CRT_SECURE_NO_WARNINGS` 等）。
- 历史 repro：`tests/insn_cost.cpp#_CRT_SECURE_NO_WARNINGS`（随批次 1 删除；另两处
  `tests/native_override.cpp` 已随 native override 退役、`tests/ddraw.cpp` 仍在）。
- 当前：`tests/ddraw.cpp` 的 `static_cast` 修复仍在；`insn_cost.cpp` 载体不存在。
  win32 全量构建读数需在 win32 会话复核；本单不再有可跑的 repro 夹具。

## 批次 4（解释器库删除）后失去载体的缺陷锚

### 01M701PEB38VDQJD4QR2JEBA74

- 原标题：修区间 profiler 的运行期 arm：图脚本经 appendText 追加的 `profile_begin/end` 不重新 arm ⇒ 静默全 0 残表。
- 历史 repro：`apps/emulator-lift/src/interp/machine.cpp#window_prof_.setArmed`（随批次 4 删除）。
- 当前：`setArmed` 的 AOT 实现在 `apps/emulator-lift/src/aot/window_profile.h`；解释器臂 `Machine::prepare()`
  的“只 arm 一次”点位不存在。重开条件 = 若 AOT 的 `runApp` / `aot_run` 也只在 prepare 期 arm、运行期
  `appendText` 追加的 `profile_begin/end` 不重新 arm（窗口表仍全 0）⇒ 重开。
- 没有等价 CTest：`tests/profile_window.cpp` 随批次 1 删除；本单不再有可跑的 repro 夹具。

## P0b 批次 2 / 2C / §5：失去的守卫（2026-12-10）

> 本节与上面两节**不是同一件事**：上面记的是"**锚**失去载体"，本节记的是"**判据**失去执行面 /
> 生产者"。每条都回答三件事：**原 case（判什么）** · **为什么失去** · **现在有没有等价守卫**
> （没有就明说"没有"）。
> 锚点现状以 `data/requirements` 的 `verify:` 字段为准（本节写的是 2026-12-10 的读数，不是承诺）；
> 迁移由父级收口时处理，本节只登记事实。

### 一览

| # | 原 case / 判据 | 所在 target · CTest | 锚 | 为什么失去 | 等价守卫 |
|---|---|---|---|---|---|
| 1 | `gdi-font-fallback-assets/profile/glyph-fallback-line` | `lift-gdi-font-fallback` · `gdi-font-fallback-assets`（assets 臂） | 无 | 唯一生产者 `Machine::dumpProfile()` 已删 | **没有**（只有数值面保留） |
| 2 | `audio-device/feeder-fill-bytes` | `lift-audio` · `audio-device` | 无 | 判据来自 feeder 线程真跑完 `sub_4B6C30` | **全仓 CTest 无替代** |
| 3 | `input-injection/present-tail-stamp` | `lift-input-injection` · `input-injection` | `REQ-01M72QRX9X1BRE5CYNSZ18QS56` | `present_tail` 记账是 run-loop 产物 | **没有**（S4 转移表保留） |
| 4 | `present-window` run-loop 关窗 stop | `lift-present-window` · `present-window` | 无（未设 `g_current_case`） | 观察点 = `Machine::run` 块边界泵 | 半个（"关窗只投递、不停机"仍在） |
| 5 | `message-pump` 的 `RunResult` 归类 | `lift-message-pump` · `message-pump` | 无 | `RunResult` / `exitCodeForRun` 随 `machine.h` 删 | 半个（`stop_why` / `stop_kind` 仍在） |
| 6 | `ddraw/enum-display-modes` | `lift-ddraw` · `ddraw` | 无 | 枚举结果**只**经 guest 回调交付 | **没有** |
| 7 | `ddraw/release-owner-not-active` | `lift-ddraw` · `ddraw` | `REQ-01M6ZY8SZRR3KA92ZC9QBNQ349` | 双 `Machine` + 进程级 `activeMachine` | `lift-host-services-owns-cpu` |
| 8 | `locale-ext/enum-locales-no-cache` | `lift-locale-ext` · `locale-ext` | `REQ-01M7G61MEJ0W0SQ5F3NBDJ6H4D` | 解释器代跑 guest 回调 | **没有**（只剩代码路径） |
| 9 | `d3d9/arena-reclaim-under-other-machine` | `lift-d3d9` · `d3d9` | `REQ-01M6X4MSCMMFEXYXCSK6V61QR2` | `activeMachine` 全局随解释器消失 | `lift-host-services-owns-cpu` + `d3d9/texture-bound-then-guest-release` |
| 10 | `mechanism/stop-kind-reset-per-run` · `mechanism/exit-code-for-run` | `lift-mechanism` · `mechanism` | 正文 `REQ-01M6WW9R6SJ7P8XA4522XCR48A` | run loop 自己的语义 | 半个（重置有代码路径、无 CTest；映射无等价物） |
| 11 | `d3dx9/create-sprite-oom` 的 3 条映射级断言 | `lift-d3dx9` · `d3dx9` | `REQ-01M6WW9R6SJ7P8XA4522XCR48A`（case 仍在） | `RunResult::ok()` / `stopReasonName` / `exitCodeForRun` 已删 | 半个（置位点字段仍在） |
| 12 | `pipe-warn` 摘要行 | `lift-d3d9-pipeline` · `d3d9-pipeline` | 无 verify 锚（正文 `REQ-01M70SHFT6RZA7RRY1R051Z2PB` 的 `done_reason` 点名 `d3d9p/pipe-warn-categories`） | 打印器只在 `Machine::dumpRunSummary` | 半个（`pipeWarnCounts()` 同源计数） |
| 13 | `lift-abi-probe/note-write-smc` | `lift-abi-probe` · `lift-abi-probe` | 无 | 观察量 = `BlockCache::get()->misses()` | **没有**（SMC 面只有 `LIFT_WATCH` 代码路径） |
| 14 | `rep-bulk` 两臂差分（`diff/*`） | `lift-rep-bulk` · `rep-bulk` | `REQ-01M75XK0XRTSWCZ4G8A5W2GW8`（`#gate/direction-overlap` 仍在） | `X86::rep_bulk` 开关 + 两台 `Machine` | 半个（`gate/*` 判定 + AOT 真实 run） |
| 15 | `lift-ir-proto` 的 S3-b / S3-c / §2b oracle | `lift-ir-proto` · `lift-ir-gen-proto` | `REQ-01M7CHEA5HQ1905ZAJQYHX97CN`（锚在 CMake） | 差的"另一半"是解释器臂 | 半个（外部锚 + lifted-only + 热路径闭式） |
| 16 | `lift_ir_shim` 解释器轨迹 | `lift-ir-shim` · `lift-ir-gen-shim` | `REQ-01M7CNWR94KV612C0EK1R2Y3WS`（锚在 CMake） | `Machine` + `cpu.last_eip` 环形缓冲 | 半个（trampoline 自己的 dispatch 序列） |
| 17 | `s7` 两臂逐位 | `lift-s7-structured` · `lift-s7-indirect` | `REQ-01M81PTTC7XBK365YGQNQTTXWA`（`#s7-indirect` 仍在） | 解释器臂当 oracle | 半个（AOT 自身形状判据全在） |

### 逐条（原 case · 为什么失去 · 等价守卫）

**2B-A · #1 `gdi-font-fallback-assets/profile/glyph-fallback-line`**
- 原 case：`FontEngine` 的 profile 行（`glyph-fallback-line`）里的数字必须与三个存取器一致 —— 判的是**产物格式**。
- 为什么失去：唯一生产者是 `Machine::dumpProfile()`（`interp/machine.cpp`，随批次 4 删除），
  且全仓没有产品调用者（`rg '\.dumpProfile'` 当年只命中这条测试）⇒ 直调夹具要复现"生产格式"
  只能变成"测试自己格式化再自己断言"（恒真 / 假绿）。
- 等价守卫：**没有**。数值判据（fallback / notdef / memory-fonts）由 `engine/*` / `shim/*` 逐值保留；
  断开的是"那行文本的格式与数字一致"这一条。锚：无。

**2B-B · #2 `audio-device/feeder-fill-bytes`**
- 原 case：feeder 线程真跑完 `sub_4B6C30` 之后 `stats().fill_bytes == 环长/4`。
- 为什么失去：唯一生产者是 `AudioEngine::feederEvent`（真 feeder 跑完一刀 fill 才有 bytes）；
  2B-B 的夹具按裁决**不再执行 feeder guest**（不许在测试里造第二个 guest 执行器）。
- 等价守卫：**全仓 CTest 没有替代**。`aot-audio-wiring` 只断 `fills=0`；AOT 真 feeder 的
  `fills>0` / `fill_bytes>0` **只能靠手工 e2e**（音频 e2e 那一步）证明，若要长期守卫需另开
  "AOT 播放场景断 `fills>0`"的单。锚：无（只有需求正文提及）。

**2C-A · #3 `input-injection/present-tail-stamp`**
- 原 case：一次 run 内从 shim 调 `present()` ⇒ `present_tail.any` / `last_frame` /
  `insns_at_last_present == cpu.insns` / `tail_insns == insns − 章`；同一台机器第二轮不 Present ⇒ `any==false`。
- 为什么失去：这是**解释器 run loop 的记账产物**（`RunResult::present_tail`），块执行面一删就不存在。
- 等价守卫：**没有**。S4 转移表（电平 / 消息 / 租约 / 跨帧 click）与 `DispatchMessageA` 进 WndProc
  那几段都保留（直调 + 宿主驱动 `GuestCallStack`），断的只是 present-tail 计数。
  锚：`REQ-01M72QRX9X1BRE5CYNSZ18QS56`（其 `verify:` 已迁到 `#input-injection/click-spans-sample`）。

**2C-A · #4 `present-window` run-loop 关窗 stop**
- 原 case：窗口关闭 ⇒ run 以 `Stopped` 收口（`exit 0` 的判据）。
- 为什么失去：观察点是 `Machine::run` 的**块边界泵**；AOT 的同名逻辑在 `aot_run`，要用真 PE ⇒ 不进 pure 档。
- 等价守卫：**半个**。"关窗只投递、永不停机"（SC2060）由
  `present-window/close-posts-wm-close-no-stop` 与 `present-window/close-no-stop-after-30-frames`
  （后者是 `REQ-01M8YJGC8A0EWNVBS07KN9SRJJ` 的 verify/repro 锚，前者由同一单正文点名）继续守，
  `SdlWindow::stopRequested()` 的语义由 `host_stop` 的 pure 用例覆盖；
  丢的是"run 因关窗以 `Stopped` 收口"这一条正向观察。锚：无（该 case 从未设 `g_current_case`）。

**2C-A · #5 `message-pump` 的 `RunResult` 归类**
- 原 case：宿主 stop（关窗 / `ExitProcess` / 资源耗尽）在 `RunResult` 上归到哪个 `StopReason`、给什么退出码。
- 为什么失去：`RunResult` / `StopReason` / `stopReasonName` / `exitCodeForRun` 全在 `interp/machine.h`，随批次 4 删。
- 等价守卫：**半个**。`message-pump-stop/*` 六个 case 全部保留（执行面改直调 `BareFixture::invoke`），
  它们断的 `stop_why` 逐字文本、`!running`、`host_stop_reason`、`wait_ms`、`stopRequested()` 都在；
  丢的是"这些字段 → `RunResult` / 退出码"的那层**归类**。锚：无。

**2C-B · #6 `ddraw/enum-display-modes`**
- 原 case：`EnumDisplayModes` 的 guest 回调真的被调到、CANCEL 提前终止、回调参数（`DDSURFACEDESC`）逐字段。
- 为什么失去：枚举结果**只经回调交付**（宿主侧没有可观察的"计数 / 返回"面），而回调是测试自造的
  合成字节、靠 `Machine::run` 执行 ⇒ 没有 run loop 就没有这条判据。⛔ 不为它建执行器。
- 等价守卫：**没有**。键色 `Blt` / `BltFast` 裁剪 / `Lock` / `Flip` / 确定性（⑦）全保留，但不覆盖枚举。
  锚：无。

**2C-B · #7 `ddraw/release-owner-not-active`**
- 原 case："另一台 `Machine` 抢过进程级 `activeMachine`"之后，本 cpu 的 surface 销毁仍必须回收 arena。
- 为什么失去：`activeMachine()` 是解释器全局，随 `Machine` 一起退役 ⇒ **局面本身不存在**（不是判据变弱）。
- 等价守卫：**有** —— `lift-host-services-owns-cpu` 的 `ownsCpu(owner)=true / ownsCpu(copy)=false`
  与"销毁后 `surfaceCount()` 回基线"。
  锚：`REQ-01M6ZY8SZRR3KA92ZC9QBNQ349`（`verify:` 已迁到 `host_services_owns_cpu.cpp#lift-host-services-owns-cpu`）。

**2C-B · #8 `locale-ext/enum-locales-no-cache`**
- 原 case：把 `EnumSystemLocalesA` 整个流程放到**没有块缓存**的 `X86` 上、按 AOT 的方式派发 ⇒
  2 个 locale 回调都真的发生、停因不是 `Trap`、栈上那个 EA 能被 `byStubEa` 查到（BUG-25 的守卫）。
- 为什么失去：这条 case 的**唯一执行面**是"解释器代跑 guest 回调"（`Machine::run` + 合成回调字节）。
- 等价守卫：**没有**。`locale-ext/enum-locales-bad-args` 保留的是**宿主参数面**（回调为 NULL /
  未知 flag / INSTALLED|SUPPORTED 互斥）—— 它不跑回调，因此**不覆盖**"续延桩必须可被 `byStubEa` 路由"
  这条不变量；后者今天只剩代码路径（`kernel32_string.cpp` 的响亮停 + `startGuestCallback`）。
  锚：`REQ-01M7G61MEJ0W0SQ5F3NBDJ6H4D`（该单已 `done`，`done_reason` 已写明"不再有等价守卫"）。

**2B-D · #9 `d3d9/arena-reclaim-under-other-machine`**
- 原 case："另一台 `Machine` 抢走 `g_active` 之后，本 cpu 的纹理 / 设备销毁仍必须回收 arena 像素块"。
- 为什么失去：`activeMachine` / `g_active` 是解释器全局（`interp/machine.cpp`），随解释器删除 ⇒ 局面不存在。
- 等价守卫：**有** —— `lift-host-services-owns-cpu` 覆盖"按 owner 回收"；
  `d3d9/texture-bound-then-guest-release` 覆盖"设备销毁 ⇒ 纹理像素块跟着回收"（同一个 1280×1152 纹理、两遍基线对账）。
  锚：`REQ-01M6X4MSCMMFEXYXCSK6V61QR2`（`verify:` 已迁到 `#d3d9/texture-bound-then-guest-release`）。

**2B-D · #10 `mechanism/stop-kind-reset-per-run` · `mechanism/exit-code-for-run`**
- 原 case：① `Machine::run` 每轮开头把 `stop_kind` 重置成 `None`（防跨轮串味）；
  ② `RunResult` → `stopReasonName` / `exitCodeForRun` 的映射（"停住了 ≠ 到达目标"那条口径）。
- 为什么失去：两条都是 **run loop 自己的语义**（不是 shim 语义），`RunResult` / `exitCodeForRun` /
  `stopReasonName` 全在 `interp/machine.h`（批次 4 删）；AOT 侧等价物 `aotStopOk` 会拉进生成派发表，
  本组不为一条映射级断言造那棵树。
- 等价守卫：**半个**。重置：`aot_run.cpp` 每轮开头确实写 `cpu_.stop_kind = None`（代码路径，**无 CTest**）；
  映射：`AotStop` 的分类由 `aot_run.cpp:122-123` 做，**没有**对应 CTest。
  锚：正文 `REQ-01M6WW9R6SJ7P8XA4522XCR48A` 里被点名（该单 `verify:` 指的是 `#d3dx9/create-sprite-oom`，未断）。

**2B-D · #11 `d3dx9/create-sprite-oom` 的 3 条映射级断言**
- 原 case：OOM ⇒ `ResourceExhausted` + `RunResult::ok()==false` + `stopReasonName` / `exitCodeForRun` 的映射。
- 为什么失去：前者的**执行面**改直调后落到置位点写的 `X86` 字段
  （`stop_kind` / `running` / `stop_why`，三条仍在）；后三条是**映射级**（`RunResult::ok()` /
  `stopReasonName` / `exitCodeForRun`），随 `interp/machine.h` 删除。
- 等价守卫：**半个**。`stop_kind == ResourceExhausted`、`!running`、`stop_why == "D3DX 资源耗尽"`、
  缺口计数不增、`allocCount()+1`、占满后回基线全部保留；映射层没有等价物。
  锚：`REQ-01M6WW9R6SJ7P8XA4522XCR48A`（case 名与 `verify:` 都还在）。

**2B-D · #12 `pipe-warn` 摘要行**
- 原 case：运行摘要里那行 `pipe-warn : vertex-stream=… index=… texture=… other=…`，
  断言"两类各 6 次拒绝 ⇒ 摘要双计数 + 默认级别可见行 ≥10"。
- 为什么失去：打印器只在 `Machine::dumpRunSummary`（`interp/machine.cpp`，批次 4 删）⇒
  没有可调用的纯入口；AOT 运行摘要**没有** `pipe-warn` 行。
- 等价守卫：**半个**。`d3d9p/pipe-warn-categories` 改为断 `pipeWarnCounts()`（那行读的**同一份**计数），
  即"计数对"仍然守，"那行文本被渲染出来"这一条不守。
  锚：无 verify 锚；`REQ-01M70SHFT6RZA7RRY1R051Z2PB` 的 `done_reason` 点名该 case（该单 verify 指的是
  `#d3dx9/sprite-early-exit-stale-texture`）。

**§5 · #13 `lift-abi-probe/note-write-smc`**
- 原 case：`lift_note_write` 写一段**已解码过**的代码页 ⇒ `BlockCache::get()` 的 `misses()` +1（SMC 失效）。
- 为什么失去：观察量本身（`BlockCache::misses()`）随块缓存删除；`lift_note_write` 的 SMC 半边也一并删，
  今天只剩 `LIFT_WATCH` 的写观察。
- 等价守卫：**没有**。原判据 ①（布局）②（`liftCpuToRegs` / `liftRegsToCpu` 往返）一条没删。
  锚：无（case 名从未进需求单）。

**§5 · #14 `rep-bulk` 两臂差分（`diff/*`）**
- 原 case：同一份合成机器码，`X86::rep_bulk = true/false` 各起一台 `Machine`，比目标区逐字节 +
  ECX/ESI/EDI/EAX/EFLAGS + insns + `g_access`（34 例矩阵）；外加 `runEcxZeroUncommitted()`。
- 为什么失去：`X86::rep_bulk` 开关与两台 `Machine` 都随解释器删除；"`ECX==0` × 未提交页不 fault"
  是 run loop 的产物。
- 等价守卫：**半个**。`gate/*` 5 组（`Ok / NotApplicable / CrossBoundary / Uncommitted / ReverseOverlap`）
  逐条断 `repBulkPlan` 的判定 —— 这仍是本文件今天唯一能独立证明的东西；执行面交给 AOT 的真实 run
  （`@lift_rep_bulk` → `repBulkTry` → `repBulkPlan` + `repBulkExecute`）。
  丢的是"两臂**逐字节**相同"这个 oracle。锚：`REQ-01M75XK0XRTSWCZ4G8A5W2GW8`（`#gate/direction-overlap` 仍在）。

**§5 · #15 `lift-ir-proto` 的 S3-b / S3-c / §2b oracle**
- 原 case：判据 ② 是"同一份真字节，解释器臂 vs lifted 臂逐位差分（8 GPR + flags + 数据窗 + EIP + ESP，
  240 组冷/热）"；挂在 `LIFT_IR_CASE_GEN` 下的定点差分 §2b（寄存器计数移位 CL）· §2c（S3-b 条件融合六条）·
  §2d（S3-c `div`/`idiv` 与 flags 两条）也都以解释器为 oracle；`measureBuildersInsns()` 的**动态**条数同理。
- 为什么失去：oracle 就是解释器臂，随 `Machine` / `BlockCache` 删除。
- 等价守卫：**半个**。保留：lifted-only 臂、`--lifted-only` 的 `_Exit(9)` 负控、`0xCBF43926` 外部锚、
  热路径 insns 闭式、dispatch 计数、"冷路径真的去调 0x436BD0"的 handoff 观测；
  `tests/ir/roots_golden.txt` 的 13 个根**仍在**（生成 / 编译仍然覆盖它们）。
  丢的是：逐位差分、两个建表器的动态条数、以及 §2b/§2c/§2d 那批定点差分（含 S3-c 的"死位仍逐位对"）。
  锚：`REQ-01M7CHEA5HQ1905ZAJQYHX97CN`（`verify:` 锚在 `CMakeLists.txt#lift-ir-proto`，target 仍在）。

**§5 · #16 `lift_ir_shim` 解释器轨迹**
- 原 case：解释器臂（`Machine`）跑同一份 payload，用 `cpu.last_eip` 环形缓冲拼出控制流序列，与
  lifted 臂逐位差分（含 insns / 计时读数）。
- 为什么失去：解释器臂 + `last_eip` 的"拼序列"用法都是解释器专属（`kLastInsns` 由 24 调到 64 就是为它）。
- 等价守卫：**半个**。保留：trampoline **自己**记的 dispatch 序列（含 shim 桩 EA、含终止哨兵，
  `std::count` 断言各恰好 1 次）、shim 探针值 / EDX、入口实参（`[esp]` / `[esp+4]` / `[esp+8]`）、
  写集合 ⊆ 声明区域、`handoff == 0`、`_Exit(9)` 负控。
  丢的是"同一个 payload 上解释器与 lifted 逐位相同"。锚：`REQ-01M7CNWR94KV612C0EK1R2Y3WS`（锚在 CMake，target 仍在）。

**§5 · #17 `s7` 两臂逐位（`lift-s7-structured` / `lift-s7-indirect`）**
- 原 case：③/② 与解释器臂逐位相同 —— 8 GPR / EFLAGS / x87（8 槽 / top / tag / 状态字 / 控制字）/
  栈窗 / 数据窗 / ESP / 两臂指令数。
- 为什么失去：解释器臂当 oracle，随 `Machine` 删除。
- 等价守卫：**半个**。`lift-s7-structured` 保留 `lookups==1`、`lifted_insns > n_callsite`、
  `esp`/`[esp]`/`[esp-4]`、`ea == kSentinel`；`lift-s7-indirect` 保留生成期 criteria、`lookups==1`、
  `lift_dyn_lookups==1`、栈口径。丢的是"两臂逐位"本身。
  锚：`REQ-01M81PTTC7XBK365YGQNQTTXWA`（`#s7-indirect` 仍在）。

### 这 17 条里"完全没有等价守卫"的（收口时要按缺口对待）

`#1` · `#2` · `#3` · `#6` · `#8` · `#13` —— **六条**。
其中 `#2` 是**唯一的端到端**（"真 feeder 真的喂了字节"），只能由手工音频 e2e 取证；
`#8` 是 BUG-25 那条 S2 缺陷**曾经**的守卫。

## 说明

- 这些测试的删除依据是 `.tmp/age-insn-profile/interp-test-audit.md` 与需求
  `REQ-01M9DB7CDZ7EX2422D89DPBR3V` 的 P0 测试面；批次 2 / 2C / §5 那一节由该需求的 **4C** 轮补登记
  （`.tmp/lift-abi-cleanup/batch4c-report.md`）。
- 历史读数留在各需求单正文与 `git log`；本文件只把“原 repro 锚 → 已删载体”这件事显式化，
  ⛔ 不伪造新的等价守卫。
