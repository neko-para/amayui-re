# v13 · S4b 剩余项：可执行实现单（只读审计产出）

> **审计面**：HEAD `948ad38e` · macOS arm64 · `main` 单树。**只读**：未改产品代码 / 未构建 / 未跑 ctest /
> 未 commit / 未动 `apps/emulator-lift/out/`（只**读**了 `out/aot/*` 的文本与符号）。
> 唯一写入 = 本文件。
> **真源**：设计 `docs/03-emulator/aot-function-abi-design.md` §13（§13.1 的"现状"是 v13 开工前的）·
> 需求单 `data/requirements/01M9R2K7WSF01NZ7FY34ZSXH1B.md`（S4）· 交接 `CTX.md` §1/§4.1。
> **命令/读数编号**（`R1…R22`）见文末附录；表中引用即"附录里那条命令的真实输出"。
>
> ⚠ 审计期间工作树出现 2 个 **untracked** 需求单（`01M9SCS6F840CD2XEV3MS02BGG` / `01M9SCS8AKZ550C33N1R0FNG90`，
> 父级刚开的 S2/S3 遗留），**不是本审计产出**；tracked 文件零改动（R1/R2）。

---

## 结论摘要

| 档 | 项 | 一句话 |
|---|---|---|
| **可立刻做（无裁决）** | **⑦** | `guest_call.cpp` 末尾缺 LF，补一字节；不配守卫（§10 三问全否）。 |
| | **③** | `popSyncFrame` 的静默 no-op 改成**返回 bool + 响亮停**（⛔ 不用 `assert`：`RelWithDebInfo` 带 `-DNDEBUG`，断言是死码，R15）。 |
| | **⑥a** | 删**死回调泵**（`@lift_proto_callback_pump` 0 调用者）+ 只被它引用的 12 个 runtime 函数 + 读数三列；**必须一次原子提交**（否则 `lift-proto-rep-lifted` 链接红，R8）。 |
| **需要裁决** | **⑤** | status 3 逃出同步调用时：**延后 pop 让 SEH 泵仍看得见边界** / **立即响亮停** / **泵内联**。三选一。 |
| | **⑧** | 接缝档位：保持"启动响亮停"（今天）/ 加**构建期 gate**（ON 形状检查）/ 真"链接红"。 |
| | **④** | 文案分档本身可做；但它是**诊断**，按 §10 不配独立守卫 —— 建议**并入 ⑤ 的夹具**（同一断言）。 |
| | **⑥b** | `kContinuationEa` 的"下一个该跑谁"语义 + `GuestCallStack::resume` 调度：**被阻塞**，退役前提不满足（还有 **12 处**旧路入口/站点，见 Q3）。 |
| **已被 S5 删除（自动消解）** | ⑥ 的"退 ④ 分支" | `b13cc0a1` 已删 HANDOFF 里的 `@lift_proto_callback_active` 分支（R18）；今天只剩死泵里的 `cp_chk_active`。 |
| **已核（只读确认）** | 第 8 项 | `@lift_proto_callback_pump` **0 调用者**（泵体内 10 个 `call` 全指向 callback runtime / `shim_post_stop`）；数法 = 源里数 `call`/`define`、生成物里数 `call`、`nm` 里数 `T`/`U`（三层，见 Q2 / 第 8 项）。 |
| **已被纪律覆盖（不配守卫）** | **⑨** | 工具侧 restore 走 `writeFileSync`（mtime 必变）+ 重建；`798449bd` 的实验也显式"刷新 mtime"。只剩手工 A/B 的书面提醒。 |

**一句话结论**：S4b 里真正能"今天做完就有判据"的只有 **③⑦ + ⑥a**；**⑤ 必须先裁决协议**；**⑥b 只能做一半**；
`cs_lost` 的根因不是文案（④），而是 **⑤ 的协议缺口** —— 回调体里 raise 今天**根本到不了 status 3**（见 Q1 后的链条）。

### ⚠ 与"已核事实"不符（点名，不改判）

1. **"157 个测试 target"不可复现**：顶层 `add_executable(` **158 行 / 唯一名 155**（`lift-s7-structured` /
   `lift-s7-indirect` / `lift-atomic-inline` 在互斥 if/else 两支各出现一次）/ 其中链 `amayui-runtime` 的 **139**（R11）。
   ⇒ 立判据请用 **139**。出处 `apps/emulator-lift/src/aot/lift_sync_stub.cpp:6,9`、`lift_abi.h:546`、需求单 ⑧。
2. **"64 步上界已整族删除"只对 ⑤ 成立**：同步调用**自己的** HANDOFF 续接仍带 64 上界，且活在当前生成物里
   （R10：`out/aot/rep_stosd.ll` 的 `%t67 = icmp uge i32 %t62, 64`；发射点 `emitProtoCallGuestSync` 的 `cs_cont_hdr`，
   由 S4a `2287fe57` 引入，注释自认"与 ⑤ 的 64 上界同一常数"）。
3. **"唯一生产者 DispatchMessageA → WndProc"是 shim 入口级**，不是调用点级：同一个 WndProc 生产者还有 **5 个旧路入口**
   （`CreateWindowExA/WM_CREATE` / `DestroyWindow/WM_DESTROY` / `ShowWindow/WM_SIZE` / `UpdateWindow/WM_PAINT` /
   `SendMessageA/WndProc`），R12。需求单"另 6 个生产者"是**子系统**计数，不含它们。
4. **两处代码注释已过期**：`lift_proto_callback_active` 注释写"由 HANDOFF 的 `pd_handoff_*` 与回调泵调用"——
   HANDOFF 那条已被 S5b 删；`lift_proto_in_stub_page` / `shim_stub` 只写"回调泵 ③ 调用"—— 现在还有 S4a 的
   `cs_cont_stub`（生成物里各 **2** 个 call，R7）。

---

## 结构性问答 Q1–Q4

### Q1：S5a/S5b 之后，④「回调活动 ⇒ 整帧交回宿主」在生成物里还在吗？没了 ⇒ ⑥ 的"退 ④ 分支"自动消解？

**没了，自动消解。** 证据：

- `git show b13cc0a1 -- apps/emulator-lift/src/gen/lift_gen_emit.cpp` 里被删的行含
  `add(act + " = call i32 @lift_proto_callback_active(ptr %host)")`、`pd_handoff_<id>` 出口与 `pd_cont_*` 九块（R18）。
- 今天的 `FnEmit::emitProtoHandoffImpl`（`emitProtoHandoff` 的唯一实现）明确写着
  "⛔ 也不在这里判回调活动：HANDOFF 一律交回宿主"；发出的是 `{0x40000000, target}` 一条出口。
- `FnEmit::emitProtoWrapper` 里的 `pd_handoff:` **不是** ④：它只是把 `@lift_enter` 返回的 HANDOFF 现场同步回 `%cpu` 并
  `ret i32 <next>`（逐槽 load/store），没有任何 `calls.active()` 判据。

⇒ ④ 的**唯一残留**是死泵的 `cp_chk_active` / `cp_degrade`（`emitProtoCallbackPump`，0 调用者）。所以 ⑥ 里
"退 ④ 分支"= **随 ⑥a 删泵**，不是独立一项工作。

### Q2：`lift_proto_callback_{is_cont,cont_ok,cont_fallback}` 与 `@lift_proto_callback_pump` 今天还有**生产者**吗？删 runtime 面是纯删除吗？会不会 157 target 链接红？

**（a）生产者 = 死泵本身；泵 = 0 调用者。** 怎么数（这是"源 vs 生成物"的关键）：

| 数什么 | 命令 | 读数 |
|---|---|---|
| 发射器里 `@lift_proto_callback_pump` 的**调用** | `rg -n '@lift_proto_callback_pump\(' apps/emulator-lift/src/gen/lift_gen_emit.cpp` | **1** 行 = `10128` 的 `put("define …")`，**没有** `call`（R5） |
| 发射器里对 `@lift_proto_callback_*` 的**调用**发射 | `rg -n 'call .*@lift_proto_callback_' …/lift_gen_emit.cpp` | **10** 行，`10131…10232`，**全在** `emitProtoCallbackPump` 体内（R6） |
| 生成物里泵的**调用者** | `rg -c 'call .*@lift_proto_callback_pump\(' out/aot/rep_stosd.ll` | **0**（R7） |
| 生成物里泵的**定义** | `rg -c 'define %GuestRet @lift_proto_callback_pump' …` | **1**（353–448，R7） |
| 生成物里 callback 家族的调用 | `rg -c 'call .*@lift_proto_callback_' …` | **10**，行 355–428（全在泵体内，R7） |
| `_match` 有没有调用 | `rg -c 'call .*@lift_proto_callback_match' …` | **0**（只有 declare，R7） |
| `shim_post_stop` | `rg -c 'call void @lift_proto_shim_post_stop' …` | **2**（泵的两个出口，R7） |

⚠ **怎么数才对**：`emitProtoSupport` 里有 **12 行 `declare`**（`pump_enter/after_call/done/sentinel/is_cont/host_ea/
is_entry/not_entry/cont_resume` + `callback_active` + `callback_match` + `shim_post_stop`）。**`declare` 不是调用者**；
`_match` 连泵都不调它（0 call）。⛔ 不要拿源里的声明或 `declare` 行当调用者。

⚠ **生成物在哪数**：本树的 `out/aot/lift_aot.part00..07.ll` 是**产品 OFF 形状**（`LIFT_AOT_PROTO_DABI` 空，R16），
里面一条 D-ABI 也没有 ⇒ 在那里数只会得到 0 个**无关**原因。唯一在当前 HEAD 上新鲜生成的 D-ABI 模块是
**夹具的** `out/aot/rep_stosd.ll`（`--proto-dabi 0x401000,0x401100`，mtime 2026-12-14 12:25，R17）。
要在产品上数，先 ON 配置一次再数 `out/aot/lift_aot.part*.ll`（命令见附录 R7 的第二行）。

**（b）不是纯删除 —— 必须与发射器同一次提交。** `clang -c -O2` 之后死泵**没有**被 DCE 掉：

```
nm out/aot/rep_stosd.obj | rg 'lift_proto_(callback|shim_post_stop|step)'
0000000000000388 T _lift_proto_callback_pump          ← 定义还在（cold noinline）
                 U _lift_proto_callback_{active,after_call,cont_resume,done,host_ea,is_cont,is_entry,not_entry,pump_enter,sentinel}
                 U _lift_proto_shim_post_stop
                 U _lift_proto_step
```
（R8，`U` = 未定义引用。）⇒ **先删 runtime 定义、后删泵**（或反过来分两次提交）会让
`lift-proto-rep-lifted`（唯一链生成 D-ABI 模块的测试 target）**当场链接红**。

**（c）会不会 139 个链 runtime 的测试链接红？不会。** `rg -n 'lift_proto_callback|lift_proto_shim_post_stop' tests` = **0**（R14）。
它们是**库里有定义、没人引用**；删定义不影响链接。真正的链接面只有两处：产品 DLL（ON 形状）+
`lift-proto-rep-lifted` 的生成 obj。

### Q3：⑥ 的退役前提（设计 §13.3.4 末："全部回调走同步调用"）今天满足吗？还有哪些宿主→guest 回调生产者？

**不满足。** 已迁移的只有 **1 个入口**（`DispatchMessageA → WndProc`，且它自己还有旧路兜底）。
其余旧路（`GuestCallStack::start` / `resume` 家族 + 两个自带状态机）：

| # | 生产者（符号） | 触发点 / 今天触发吗 | 证据 |
|---|---|---|---|
| 1 | `CreateWindowExA` → `startWndProc(kWmCreate)` | 建主窗口时**必触发**（boot） | `user32_window.cpp:262`（R12） |
| 2 | `DestroyWindow` → `startWndProc(kWmDestroy)` | 关窗时 | `user32_window.cpp:291` |
| 3 | `ShowWindow` → `startWndProc(kWmSize)` | 显示窗口时（boot） | `user32_window.cpp:322` |
| 4 | `UpdateWindow` → `startWndProc(kWmPaint)` | 脏区重绘（boot/每帧路径） | `user32_window.cpp:353` |
| 5 | `SendMessageA` → `startWndProc` | guest 主动发消息（常见） | `user32_window.cpp:991` |
| 6 | `DispatchMessageA` 的**旧路兜底** `startWndProc` | 仅 ON 缺哨兵 / OFF | `user32_window.cpp:947` |
| 7 | `shimEnumFontFamiliesExA` → `calls->start`（多回调续延） | boot 建字体名表**必触发**；回调 `0x0045EAC0`，**被 D-ABI 拒**（`fs:` @`0x45EACA`）⇒ 不能原样迁 | `gdi32_font.cpp:650,667`；`src/gen/lift_gen_emit.cpp:10720` 的 `protoDabiNeedsCpuReason` 返回 `"fs:/gs: memory operand"`；EA/偏移见 `defects.md` BUG-18 与 `gdi32_font.cpp` 注释 |
| 8 | `IDirectDraw2::EnumDisplayModes` → `calls->start` | DDraw 枚举（S4a：boot-240/SAVE10 未触发） | `ddraw.cpp:774,786` |
| 9 | `dshow` `invokeGuest` → `calls->start` | 影片/图回调（同上未触发） | `dshow/guest_invoke.cpp:87` |
| 10 | `d3dx9` mesh loader `startCallback` → `calls->start` | 模型加载回调（同上未触发） | `d3dx9_mesh.cpp:467` |
| 11 | `AotWinmmRunner` 定时器回调（**自带帧** + `kTimerCallbackReturnEa`，不走 `start`） | 设了定时器才跑（同上未触发） | `aot_winmm.cpp:182`（`ctx_->beginFrame(fire, kTimerCallbackReturnEa, err)`） |
| 12 | `KERNEL32!EnumSystemLocalesA`（**自带状态机** `cpu.shim.callback` + `kCallbackContinuationName` 桩） | 枚举 locale（同上未触发） | `kernel32_string.cpp:716,777,926` |

⇒ ⑥ **只能做 ⑥a**（删死泵 + 它的 runtime 面 + 读数）；**⑥b 被阻塞**：`kContinuationEa` 的"下一个该跑谁"语义
就是 `GuestCallStack::resume()` 的核心，上面 12 处每一处都还依赖它。

### Q4：⑤ 能否用**合成夹具**造出"回调体里 raise ⇒ status 3"？现有能力够不够？

**结论：现有夹具不够；但"真 raise 路由"不是必需 —— 需要的是"合成生成物"这一档，而它的管线已经存在。**

- `tests/fake_x86.h` 的 `BareFixture` 装配 `GuestMemory / X86 / ShimRegistry / GuestCallStack / HostServices(seh)`
  但**没有 run loop、没有派发表、没有 `AotHost`**（头注自述"⛔ 没有 `BlockCache` / run / pumpSeh"）⇒ 它**执行不了**
  一段会 raise 的 guest 体。
- `tests/seh_boundary.cpp` 只测 `pushSyncFrame/popSyncFrame/innermostBoundary/sehBoundaryOf` 与 `resume()`，
  **不执行** guest 指令；`tests/proto_dabi.cpp` 只测 runtime 包装（M45 四组 + fault 冷块），也不执行生成体。
- **但** `tests/proto_rep_lifted.cpp` 证明了另一档能力：合成 PE（`tools/make-rep-pe.mjs`）→
  `emulator-lift-gen --proto-dabi 0x401000,0x401100` → `clang -c -O2` → 链进测试 exe → 直接用 `BareFixture` 造
  `HostCtx` 并调 `@g_401000`。这条管线**可以**扩成"回调体 raise"：
  - 需要一个**新的合成 PE 生成器**（`make-rep-pe.mjs` 目前写死 `rep stosd`，且**没有导入表**）；
  - 回调体要能调 `kernel32!RaiseException` ⇒ 合成 PE 要有 IAT + `--no-close-calls` + 测试侧调
    `registerBootstrapShims(ShimRegistry&)`（`src/win32-shim/kernel32_bootstrap.cpp:1092`，`RaiseException` 在 1151 登记）；
  - 测试侧要装 `Seh`（`BareFixture` 有 `seh()`）、`liftDynLookup`（测试可直写 `lift::liftDynLookup`，先例：
    `tests/s7_structured.cpp:139` / `tests/lift_shim_import.cpp:410`）、以及绑定的桩页（`guestSyncSentinel` 要发号）；
  - 然后调 `callGuestSync(cpu, "test", 0x401000, sentinel, args, 4)`，看 `kind`。
- **而且今天就算造出来也到不了 status 3**：D 体里 shim 抛 SEH → `emitProtoCallShell` 的 `pd_sh_esc_*` 把
  **status 3 翻成 0x40000000**（`st2 = select is3, 1073741824`，设计 §13 自认这是 S1 的临时偏离），
  续接 `cs_cont_body` 把 `kSehDispatchEa` 喂给 `@lift_proto_step` ⇒ miss(-3) ⇒ **`cs_lost` ⇒ status 1 STOP**（R9/R20）。
  ⇒ ⑤ 的**第一半（发射器边）**必须先修，IR 级夹具才有意义。

**因此 ⑤ 的守卫分两层**：
1. **C++ 接缝（现有能力够，无需新 PE）**：测试自己的 TU 里定义**强符号** `lift_call_guest_sync` /
   `lift_call_guest_sync_present`（覆盖 `aot/lift_sync_stub.cpp` 的弱符号），返回构造好的 `%GuestOut`
   （含 status=3）⇒ 能断言 `callGuestSync` 的**映射 / 帧存活 / 边界登记 / ESP / 哨兵**。
   这套只测 C++ 侧协议，**测不到** `cs_seh` / `cs_lost` 的 IR 分支。
2. **IR 级（要新合成 PE 夹具）**：只有它能证明"回调体里 raise ⇒ 逃出 status 3"。

---

## 逐项裁决表

> 六列口径：**现状**（已做 / 仍存在 / 已被 S5 删除 / 被阻塞，各带一句理由）· **证据**（`文件:符号` + 命令与计数）·
> **最小改法**（到函数与行为）· **守卫怎么红**（具名用例 + 变异点）· **风险** · **裁决**（要用户拍板的显式标出）。

### （S4b ①② 已交付，不在本单）

`798449bd` 已把 `pumpSeh` 判据提成 `lift::aot::sehBoundaryOf` 并加 `CTest seh-boundary`（79 checks）。
**不在本单**（CTX §4.1 已说明）。

---

### ③ `popSyncFrame` 的静默 no-op 改断言

| 列 | 内容 |
|---|---|
| **现状** | **仍存在**。`GuestCallStack::popSyncFrame()` 是 `if (!frames_.empty() && frames_.back().sync) frames_.pop_back();` —— 栈空 / 顶帧不是同步帧时**静默什么都不做**；全仓唯一调用点 `proto::callGuestSync` 的返回值是 `void`，所以没人知道它没弹（R3：4 行引用 = 1 decl / 1 def / 1 call / 1 注释）。 |
| **证据** | `apps/emulator-lift/src/core/guest_call.cpp:GuestCallStack::popSyncFrame`（函数体只有那条 `if`）；`apps/emulator-lift/src/aot/lift_abi.cpp:proto::callGuestSync` 的 `cpu.calls->popSyncFrame();`（第 1495 行，紧接在 `lift_call_guest_sync(...)` 之后）。真实可达性：回调体里若嵌套了一个**旧 resume 帧**且它没正常 `resume()`（HANDOFF / 停机 / 报错），`frames_.back()` 就不是同步帧 ⇒ 同步帧**永久泄漏**，之后 `innermostBoundary` 会永远指向一个死帧。 |
| **最小改法** | `GuestCallStack::popSyncFrame(std::string* err = nullptr) -> bool`：<br>· `frames_.empty()` ⇒ `*err = "popSyncFrame: 帧栈为空（同步帧没有登记 / 已被弹掉）"`，返回 `false`（⛔ 不 pop）；<br>· `!frames_.back().sync` ⇒ `*err = "popSyncFrame: 最内层帧不是同步帧（api=<back().api> depth=<n>）"`，返回 `false`（⛔ 不 pop、⛔ 不"从中间抽"）；<br>· 成功：`pop_back()` + 刷新 watch（现有行为），返回 `true`。<br>`proto::callGuestSync` 侧：`std::string perr; if (!cpu.calls->popSyncFrame(&perr)) { cpu.running=false; cpu.stop_kind=HostStopKind::Trap; static thread_local char b[192]; std::snprintf(... "%s", perr); cpu.stop_why=b; protoCount(kCtrSyncCallStop); out.kind=GuestSyncKind::Stop; return out; }`。<br>⚠ **不要用 `assert`**（见风险）。 |
| **守卫怎么红** | 具名用例：`ctest -R seh-boundary`（新增 case `seh-boundary/pop-non-sync-is-loud`，加进 `apps/emulator-lift/tests/seh_boundary.cpp` 的 `main()`）：① `start()` 压一个旧帧后调 `popSyncFrame(&err)` ⇒ 必须 `false` + `err` 含"不是同步帧" + `depth()` 仍 1 + 边界仍指旧帧；② `reset()` 后调 ⇒ `false` + err 含"为空"；③ 正常 `pushSyncFrame` 后 ⇒ `true` + `depth()==0`。<br>**变异点**：把实现退回 `if (!frames_.empty() && frames_.back().sync)` 的静默版 ⇒ ①② 断言当场红（返回 true / 帧被弹 / 边界丢失）。 |
| **风险** | ① API 变更只碰 1 个调用方（`callGuestSync`）与 1 个测试文件，guest 可见语义在**正常路径**零变化（成功分支逐字不变）；② 若真有路径让同步帧不在栈顶，改动后**行为从静默变响亮停**——这正是目的，但会改变"以前能跑过去"的现场（今天该现场无已知 run）；③ 平台无关；④ ⚠ 与 **⑤ 同文件同函数**（⑤ 要延后 pop）⇒ 两项**串行**，③ 先落地，⑤ 再把"延后"写成新分支。 |
| **裁决** | **不需要**（`bool + 响亮停` 是唯一能在 `RelWithDebInfo` 里活下来的形态；若用户偏好 `std::abort()` 的"更吵"，可替换，但 ⛔ 不要 `assert`）。 |

---

### ④ `cs_lost` 文案分档（"入口不可派发" vs "回调体内旧路生产者 / HANDOFF miss"）

| 列 | 内容 |
|---|---|
| **现状** | **仍存在**。`cs_bad`（`@lookup_entry(%callee).kind != 0`）与 `cs_lost`（HANDOFF 续接失败）**共用同一个 runtime 函数** `lift_proto_sync_not_dabi`，文案说"…不是可派发的入口（入口判据 `@lookup_entry.kind != 0` / HANDOFF 续接 miss）"——把两件事压进一句（生成物：2 个 call —— R9 的 90 = cs_bad、284 = cs_lost；82 是 declare）。 |
| **证据** | `apps/emulator-lift/src/aot/lift_abi.cpp:lift_proto_sync_not_dabi`（注释明写"两处生产者共用本消息：① 入口…② HANDOFF 续接里 `@lift_proto_step` miss"）；`apps/emulator-lift/src/gen/lift_gen_emit.cpp:FnEmit::emitProtoCallGuestSync` 的 `cs_bad` / `cs_lost` 两块；生成物读数 R9（`rg -n 'lift_proto_sync_not_dabi' out/aot/rep_stosd.ll` ⇒ 3 行）。`cs_lost` 还有**三个**成因（不是两个）：`%over`（64 步预算，R10）、`cs_cont_neg2` 的负数非 halt（`-3` miss / `-1` 栈哨兵）、以及将来 ⑤ 不修时 D 体 raise 的 `kSehDispatchEa` miss。 |
| **最小改法** | ① `lift_abi.{h,cpp}` 新增 `extern "C" void lift_proto_sync_lost(void* host, std::uint32_t ea, std::uint32_t cause)`：`cause` 0=预算 64、1=派发表 miss、2=负数非 halt；三条不同文案（每条都点名 `%08X` EA 与"回调体 HANDOFF 续接"），置停同现有函数。<br>② `cs_lost` 块改成 `call void @lift_proto_sync_lost(ptr %host, i32 %cur, i32 <cause>)`：在 `cs_cont_hdr` 的 over 边传 0；`cs_cont_neg2` 的非 halt 边传 1（`-3`）/2（其它负数）。③ `cs_bad` 保持 `lift_proto_sync_not_dabi`，把它的文案收窄成**只**讲入口（删掉 "HANDOFF 续接 miss" 那半句）。④ `emitProtoSupport`/`emitProtoCallGuestSync` 的 `declare` 补一条。 |
| **守卫怎么红** | 纯夹具（新 `tests/sync_call.cpp`，或并入 `tests/proto_dabi.cpp`）直接调两个 runtime 入口（`HostCtx` 由 `lift_proto_host(&cpu)` 造，先例 `proto_dabi.cpp`）：断言 ① 入口文案含"入口"且**不含**"HANDOFF"；② lost 文案含 HANDOFF/续接 + 那个 EA 的十六进制；③ 两者 `cpu.stop_why` 字符串**不相等**。<br>**变异点**：把两个函数改成写同一句话（或把 `cs_lost` 的调用换回 `_not_dabi`）⇒ 断言 ①②③ 红。 |
| **风险** | ① 只改诊断文案（不改 guest 可见语义）；② `cause` 是新增 i32 参数，IR 侧一处 + 声明一处；③ ⚠ 与 ⑤ 同一函数 / 同一 runtime 区段（`lift_abi.cpp` 1440–1540 + `emitProtoCallGuestSync`）⇒ **必须与 ⑤ 同批同提交**，否则 hunk 互踩；④ 按 §10 三问：文案错了**会被看见**（stderr + stop_why）、不改变行为 ⇒ 单独不配守卫。 |
| **裁决** | **需要（弱）**：是否接受"④ 的诊断断言**并入 ⑤ 的 `sync-call` 夹具**、不单独立守卫"。若用户要求 ④ 独立成单，则守卫就是上面那条纯夹具（可红，但不是用户可见错）。 |

---

### ⑤ `status 3`（SEH-PENDING）逃出同步调用时的哨兵 / ESP / 边界协议

| 列 | 内容 |
|---|---|
| **现状** | **仍存在（且比需求单写的更糟：今天根本逃不出去）**。两条断点：<br>**(a) D 体里 raise 到不了 3**：`shimRaiseException` → `ShimOutcomeKind::Seh` → `emitProtoCallShell` 的 `pd_sh_esc_*` 把 status 3 **翻成 0x40000000**（`st2 = select is3, 1073741824`，S1 的临时偏离）⇒ 续接拿到 `cur = 0x7FFEF010`，`cs_cont_body` 对 `cur` 只做 `in_stub_page`/`step`（**没有** `cur == kSehDispatchEa` 的判定）⇒ `step` 查表 miss（0x7FFEF010 ∉ 派发表，也不在桩页 `[0x7FFE1000,0x7FFE9000)`）⇒ `-3` ⇒ `cs_lost` ⇒ status 1 STOP。<br>**(b) 真逃出时边界已丢**：`cs_seh` 只在"`step` **派发**的那一步**返回** 0x7FFEF010"时可达（嵌套分量的 body 里 shim 抛 SEH：U-ABI body 直接返回该 EA，或 D wrapper 把 raise 的 HANDOFF detail 原样传回）；而 `proto::callGuestSync` 在 `lift_call_guest_sync` 返回后**无条件** `popSyncFrame()`，之后 shim 置 `cpu.eip=kSehDispatchEa`，主循环 `pumpSeh` 看到 `calls_.active()==false` ⇒ **不做边界校验**，展开可以静默跨过哨兵槽（设计 §13.3.4 要防的正是这个）。 |
| **证据** | 链条：`apps/emulator-lift/src/core/shims.h:ShimOutcomeKind::Seh`（注释：`take_control && cpu.eip == kSehDispatchEa`）· `apps/emulator-lift/src/gen/lift_gen_emit.cpp:FnEmit::emitProtoCallShell` 的 `pd_sh_esc_*`（`select is3, 1073741824`）· `FnEmit::emitProtoCallGuestSync` 的 `cs_cont_body`（无 `cur` 判 SEH）· `apps/emulator-lift/src/aot/lift_abi.cpp:protoStepOnce`（miss ⇒ `kProtoNotDispatched` = -3）· `proto::callGuestSync` 的 `popSyncFrame()` · `apps/emulator-lift/src/aot/aot_run.cpp:AotHost::pumpSeh`（`if (calls_.active())` 才校验）· 常量 `src/core/seh.h:kSehDispatchEa = 0x7FFEF010` / `src/core/image.h:shim_page=0x7FFE1000, shim_slots=0x2000`（R21）。生成物直读：`out/aot/rep_stosd.ll` 的 `cs_cont_hdr:159` / `cs_cont_chk:174` / `cs_seh:221` / `cs_lost:283`（R20），`cs_cont_body` 里对 `%t61` 只调 `in_stub_page` / `step`（R7/R20）。 |
| **最小改法** | **需要先裁决协议**（见"裁决"）。若选 **⑤-1（延后 pop）**：<br>① 发射器：`cs_cont_body` 开头加 `%cs_is_seh_cur = icmp eq i32 %cur, 2147414032` + `br i1 …, label %cs_seh, label %cs_cont_body2`（把现 `cs_cont_body` 的 `in_stub_page`/`step` 挪进 `cs_cont_body2`）；这样 D 体 raise 会以 status 3 逃出而不是 `cs_lost`。<br>② runtime：`proto::callGuestSync` 在 `st==3` 时**不 pop**，改为 `cpu.calls->retainSyncFrameForSeh()`（`GuestCallStack` 新 API：把顶帧标 `seh_retained=true`，`innermostBoundary` 仍返回它）；`GuestSyncResult` 加 `bool frame_retained`（或由 `kind==Seh` 隐含）。<br>③ `AotHost::pumpSyntheticEas`：`seh_.busy()` 转 false 的那次（`pumpSeh` 返回后）调 `if (calls_.hasRetainedSehFrame()) calls_.popRetainedSehFrame();`（`seh_.busy() = !levels_.empty() || !pending_stop_.empty()`，`src/core/seh.h:Seh::busy`）。<br>④ 保留哨兵语义：逃出后 guest 若再 `ret` 到哨兵 ⇒ 现有 `shimGuestSyncReturn` 响亮停（"回调没有正常返回"= 异常族，设计 §13.3.4），⛔ 不要改成重建帧。<br>⑤ ESP 口径写进注释：status 3 时 `%GuestOut` 的 9 槽 = canonical（含 ESP），shim 只改 eip；⛔ 不弹参（那条 C++ 帧已经没了）。 |
| **守卫怎么红** | 具名用例：**新 CTest `sync-call`**（`apps/emulator-lift/tests/sync_call.cpp`，顶层无条件 `add_test` = pure 档），在测试 TU 里定义强符号 `lift_call_guest_sync`（返回受控 `%GuestOut`）与 `lift_call_guest_sync_present`（=1）覆盖弱 stub，用 `BareFixture + initGuestCalls() + 绑桩页（照 proto_dabi.cpp 的 setupImports）`：<br>· case `sync-call/seh-escape-keeps-boundary`：fake 返回 status=3 ⇒ 断言 `kind==Seh`、`next==kSehDispatchEa`、`calls_.depth()` **仍 1**、`innermostBoundary` 仍返回哨兵槽且 `sehBoundaryOf(...)==Found`、`cpu.stop_why==nullptr`；再调 `popRetainedSehFrame()` ⇒ `depth()==0`。<br>· case `sync-call/normal-pops` / `sync-call/stop-maps` / `sync-call/bad-status-is-loud`（闭集合外必须响亮停）。<br>**变异点**：把 `callGuestSync` 改回"无条件 popSyncFrame"（今天的行为）⇒ 第一条**当场红**（depth 0 / boundary 0）。<br>（IR 级 `cs_seh` 边若要**跑**红，只能上 Q4 的合成 PE 夹具；不上的话它只有"生成物文本 0 命中"的静态读数。） |
| **风险** | ① **动 guest 可见语义**（虽然今天 0 观察）：从"漏出边界校验"变成"保留边界 → 跨帧展开**响亮停**"（对"handler 在回调内"的合法场景**不改变行为**，因为展开不会到边界）；② 帧生命周期变了：`calls_.active()` 在 SEH 期间为 true ⇒ `lift_proto_callback_active`（⑥a 要删）与诊断 `currentApi()` 会多看到一个帧；③ winmm 第二上下文的 `AotWinmmRunner::pumpSeh` **不读登记**（它扫 `kContinuationEa`）⇒ 若将来在第二上下文用同步调用，边界协议必须同步改（今天没有同步调用，风险=未来）；④ 若用户选 ⑤-2（立即响停），**零 IR 改动**但把"回调里 raise 被 handler 接住"合法场景也停掉；⑤ 若选 ⑤-3（泵内联进 `@lift_call_guest_sync`），改动最大（C++ 帧里跑 `seh_.step`），但协议最干净。 |
| **裁决** | **★ 必须用户裁决**：<br>**⑤-1 延后 pop**（推荐：保住 §13.3.4 的边界证明，代价 = 帧生命周期 + 一处发射器边）；<br>**⑤-2 立即响亮停**（最小，代价 = 把合法"回调内 handler"也判死，且与设计"上行 status 3"相反）；<br>**⑤-3 泵内联**（最干净，代价 = 新控制流 + 要再判 host 栈）。<br>另需一并裁决：**逃出后回调若再正常 `ret` 到哨兵**是否就按"异常族"响亮停（本单建议：是）。 |

---

### ⑥ 退役回调旧路径

| 列 | 内容 |
|---|---|
| **现状** | **部分已被 S5 删除 / 部分仍存在 / 核心被阻塞**：<br>· ④「回调活动 ⇒ 整帧交回宿主」= **已被 S5 删除**（`b13cc0a1`，Q1）；<br>· `@lift_proto_callback_pump` 与 `lift_proto_callback_*`（12 个 runtime 函数）= **仍存在但已死**（泵 0 调用者，R5/R7/R8）；<br>· `kContinuationEa` 的"下一个该跑谁"语义 + `GuestCallStack::start/resume` 调度 = **仍存在且活**（12 处旧路生产者，Q3）⇒ **⑥b 被阻塞**。 |
| **证据** | 死泵：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:FnEmit::emitProtoCallbackPump`（10126–10290，`define` 在 10128）、`emitProtoSupport` 的 12 条 `declare`（9763–9784）与 `emitProtoCallbackPump()` 调用（9832）、`!0/!1` metadata（10262–10263，唯一使用者是泵的 `!llvm.loop !0` 10244）。runtime：`apps/emulator-lift/src/aot/lift_abi.cpp` 的 `lift_proto_callback_{pump_enter,after_call,done,sentinel,is_cont,host_ea,is_entry,not_entry,cont_resume,active,match}` + `lift_proto_shim_post_stop`（1636–1730、1789）；声明在 `lift_abi.h:459–505`；读数在 `src/aot/guest_state.h:ProtoDabiStats::{callback_pump,callback_resume,callback_not_entry}` + `RoleCol.callback_pump`、`src/aot/lift_abi.cpp` 的 `kCtrCallbackPump/Resume/NotEntry` 与 `protoDabiStats()`、`src/entry/run_app.cpp:2404,2412,2430-2432,2450`。泵 0 调用者：R5/R7；-O2 后仍活：R8。④ 已删：R18。旧路仍活：R12/R13 + Q3 表。 |
| **最小改法** | **⑥a（可立刻做，一次原子提交）**：<br>① `lift_gen_emit.cpp`：删 `FnEmit::emitProtoCallbackPump()` 整个函数体、`emitProtoSupport` 里的 `emitProtoCallbackPump();` 调用、12 条 `declare`、`!0/!1` 两行、类声明 `void emitProtoCallbackPump();`（2568）。<br>② `lift_abi.cpp`：删 12 个 `extern "C"` 定义 + 命名空间里的注释块；`lift_abi.h`：删对应 12 条声明与注释。<br>③ `guest_state.h`：删 3 个 stats 字段 + `RoleCol.callback_pump`；`lift_abi.cpp`：删 3 个 `kCtr*` 枚举项 + `protoDabiStats()` 的 3 行 + `by_role[...].callback_pump` 1 行。<br>④ `run_app.cpp`：删汇总行的 `callback-pump=` / `callback-resume=` / `callback-not-entry=` 三列（格式串 + 3 个实参）与 `proto-dabi-ctx` 行的 `callback-pump=`（格式串 + 1 个实参）。<br>**⑥b（被阻塞，另立单）**：`kContinuationEa`"下一个该跑谁" + `GuestCallStack::resume` 的退役 —— 等 Q3 的 12 处旧路全部迁到 `@lift_call_guest_sync` 之后。 |
| **守卫怎么红** | ① **静态禁用词**：扩 `tools/test/aot-arm-shape.test.mjs`（已有禁词表 + `@why` 范式）：禁 `emitProtoCallbackPump`（扫 `src/gen/lift_gen_emit.cpp`）与 `lift_proto_callback_` / `lift_proto_shim_post_stop`（扫 `src/aot/`）。**变异点**：把 `emitProtoCallbackPump();` 加回 `emitProtoSupport`（或把一条 `declare` 加回）⇒ `node --test tools/test/aot-arm-shape.test.mjs` 红。<br>② **生成物形状读数**（不立 test，进单的验收）：ON 配置后 `rg -c 'lift_proto_callback|lift_proto_shim_post_stop' out/aot/lift_aot.part*.ll` 全 0；夹具 `out/aot/rep_stosd.ll` 同样 0。<br>⚠ 按 §10 三问，这条属"形状/防回退"，不是用户可见错 ⇒ mutation 条目**默认不加**（只留静态测试本体）。 |
| **风险** | ① **原子性是硬约束**：`nm` 证明 -O2 后泵仍持 10 个 `U` 引用（R8）⇒ 分两次提交必链接红（这是要抓的，⛔ 不要用"留 stub"绕）；② 删读数三列会改变 `LIFT_PROTO_DABI_STATS=1` 的汇总行（允许：一次性读数，不是判据）；③ 不影响 OFF 产物（OFF 不发射 support chunk）；④ 不影响 139 个链 runtime 的测试（R14=0 引用）；⑤ 与 ⑤/④ 共享 `lift_abi.cpp`/`emitProtoSupport` 区段 ⇒ **串行**（建议 ⑥a 先做，减掉 12 个符号，⑤ 的 runtime 改动面更小）。 |
| **裁决** | ⑥a **不需要**（纯删除 + 静态守卫）。<br>**★ 需要**：⑥b 明确**不在 S4b 完成**，改立一张"旧路生产者迁移"单（12 处，字体那处还被 `fs:` 挡着，见 Q3 #7）——请用户确认这个切分。 |

---

### ⑦ `guest_call.cpp` 末尾缺换行

| 列 | 内容 |
|---|---|
| **现状** | **仍存在**。文件末字节是 `t`（`…namespace lift` 之后无 LF）：`tail -c 40 … \| od -c` ⇒ `… l i f t` + 结尾空格、**无 `\n`**；`git show HEAD:…/guest_call.cpp \| tail -c 30 \| od -c` 同（R1 的 HEAD）。由 S4a `2287fe57` 引入该文件的最后一段时带进。 |
| **证据** | `apps/emulator-lift/src/core/guest_call.cpp`（末行 `}  // namespace lift`，无尾换行）；检测命令 `if [ -n "$(tail -c 1 FILE)" ]; then echo NO-TRAILING-NEWLINE; fi` ⇒ 只对这一个文件命中（`guest_call.h` / `lift_abi.cpp` / `aot_run.cpp` 都 ok）。`.editorconfig` 已写 `insert_final_newline = true`（但**没有**守卫执行它，`rg -l 'insert_final_newline' tools` = 0）。 |
| **最小改法** | 追加一个 `\n`（一字节）。⛔ 不动内容、不重排。 |
| **守卫怎么红** | **没有产品守卫**（§10 三问：改坏不会导致用户可见错 / 会被看见 / 不会让错误静默通过 ⇒ 全否）。若要红，只能新增一条仓库级检查（如 `tools/test/eol.test.mjs`：`git ls-files` 的文本文件末字节必须是 `\n`），**变异点** = 去掉任一行末字节 ⇒ 红。 |
| **风险** | 零（`.gitattributes` 是 `text=auto eol=lf`，补 LF 不触发任何 diff 语义；win32 上 git 也不会转 CRLF）。 |
| **裁决** | **不需要**（补字节即可）。**需要**：是否要那条 EOL 守卫（建议**不**加，与 §10 一致）。 |

---

### ⑧ 接缝「链接红」档的取舍

| 列 | 内容 |
|---|---|
| **现状** | **仍存在（= 取舍未落纸，今天的行为是"弱 stub + 启动响亮停"）**。`@lift_call_guest_sync` 只在 ON 生成物里 `define`；C++ 直接调用它；`aot/lift_sync_stub.cpp` 给弱定义 ⇒ **OFF / 测试的链接永远绿**；ON 构建由 `runApp` 的 `guestSyncAvailable()` 探针在启动时 `exit 2`。**这套行为今天 0 测试覆盖**（R14：tests 里 0 处引用接缝）。 |
| **证据** | `apps/emulator-lift/src/aot/lift_sync_stub.cpp:lift_call_guest_sync`（弱符号；注释自述"MSVC 无函数级弱符号 ⇒ ON 的重复定义是链接红（可接受）"）；`apps/emulator-lift/src/aot/lift_abi.cpp:proto::callGuestSync`（`if (!guestSyncAvailable()) return out;` + 直接调 `lift_call_guest_sync`）；`apps/emulator-lift/src/entry/run_app.cpp:runApp` 的 `#if LIFT_AOT_HAS_PROTO_DABI` + `exit 2`；CMake 里 `LIFT_AOT_HAS_PROTO_DABI=1` 只在 `LIFT_AOT_PROTO_DABI/_FILE` 非空时给 `entry`（`src/CMakeLists.txt:365-370`）。数量：**139** 个测试 exe 链 `amayui-runtime`（R11）——"157"是旧数。 |
| **最小改法** | 三档，**请用户选一档**：<br>**⑧-A 保持今天**（0 代码）：弱 stub + 启动响亮停；把这条取舍写进设计 §13.3.4（现在只有代码注释）。<br>**⑧-B 加构建期 gate**（推荐折中）：在 `src/CMakeLists.txt` 里仿 `lift_assert_aot_shape` 加一条 `lift_assert_aot_sync_seam`：**仅当** `LIFT_AOT_PROTO_DABI/_FILE` 非空时，用 `cmake -P`/`execute_process` 在 `out/aot/lift_aot.part00.ll` 上断言 `define %GuestOut @lift_call_guest_sync(` 与 `define i32 @lift_call_guest_sync_present(` 各出现一次；缺失 ⇒ configure 期 `FATAL_ERROR`（比运行期早，且不依赖谁真的启动一次）。<br>**⑧-C 真"链接红"**：去掉弱 stub，只有在 ON 时全树都带生成物才可行 —— 但 139 个测试 exe 没有共同 helper（`lift-test-support` 只被 **9** 个 target 链：`CMakeLists.txt:299/317/357/608/2191/2572/2600/2738`；139 见 R11），要么每个测试都链生成 obj（体积/时间不可接受），要么引入一个"测试公共 runtime 替身"target（新工作量）。**不建议**在 S4b 做。 |
| **守卫怎么红** | · ⑧-A：**无法变红**（这正是它的问题）⇒ 若选 A，本项判**不可立单**，只留文档。<br>· ⑧-B：是一条**构建期** gate，不是 CTest；**变异点** = 删掉 `emitProtoCallGuestSync()` 的调用（或改名 symbol）后 reconfigure ⇒ `FATAL_ERROR` 点名缺哪两个 define。可在 `tools/test/` 里加一条静态测试断言 CMake 里有这条 gate（防被删），但那是元守卫。<br>· ⑧-C：红 = 某个测试 target 链接失败；今天无法在不引入公共 helper 的前提下做到。 |
| **风险** | ① ⑧-B 只看 `.ll` 文本，挡不住"定义在但被 LTO 丢掉"（那种情况 `nm` 才看得见；但 `define` 存在 + C++ 调用 ⇒ 链接器会保留，风险低）；② ⑧-B 在 OFF 上不生效（合法缺席），所以今天这棵树（OFF，R16）**验证不了它**，要先 ON 配置；③ ⑧-C 会给 139 个 target 加链接面 / 构建时间，且与 `AGENTS §12.3`"树只有一个"无关但违背"测试不是常驻门禁"的精神；④ 平台：MSVC（非 clang）下弱符号不存在 ⇒ ⑧-A 在 MSVC 上其实是"链接红"（今天的 win32 用 clang-cl，所以没暴露）。 |
| **裁决** | **★ 必须用户裁决** A / B / C（并同时裁决：要不要给"启动响亮停"本身补一条测试——它今天 0 覆盖，但没有不启进程就能红的办法）。 |

---

### ⑨ 变异实验的 mtime 坑

| 列 | 内容 |
|---|---|
| **现状** | **已做（工具侧）**。`tools/mutate-check.mjs` 的还原路径是 `fs.writeFileSync(abs, before)`（mtime 必刷新）+ CTest 条目**还原后重建**（`runMutationEntry` / `restoreFromJournal`）；S4b ①② 的实验也显式"逐字节还原 + 刷新 mtime"。**仍存在**的只有**手工** A/B（win32 `.tmp/*.ps1` 用 `Copy-Item` 还原源文件 ⇒ 保留旧 mtime ⇒ Ninja 不重编 ⇒ 假读数）。 |
| **证据** | `tools/mutate-check.mjs` 的 `fs.writeFileSync(abs, before)`（约 5434 行）与 `finalizeBuildDirs` 全量重建（AGENTS §5.3 已写）；`798449bd` 的提交说明"**变异红**（工作树内、逐字节还原 + **刷新 mtime**）"；`CTX.md` §6 陷阱 2"`Copy-Item` 还原保留旧 mtime ⇒ Ninja 不重编 ⇒ 假读数；还原后必须 touch"。`.tmp` 的 win32 脚本**不在本树**（mac 单树），所以没有可读的脚本证据 —— 这条只能算"纪律 + 工具行为"。 |
| **最小改法** | ① 工具侧**不改**（已经安全）。② 手工 A/B 的书面口径落到 `docs/03-emulator/aot-function-abi-design.md` §12.7（或 §13.7 的 S4 判据旁）一句：*"还原被变异的源文件后必须 `touch`（或直接 `cmake --build` 前 `ninja -t clean <obj>`）；判据是 `ninja` 真的重编了那个 TU，不是 `build` 退出码 0。"* ③ 若要机械化：在 `.tmp` 的 A/B 脚本里还原后 `touch` + 断言 `out/.../exe` 的 mtime 比源文件新。 |
| **守卫怎么红** | ① 产品代码没有可红的点（工具已安全）。② 若要做成守卫，只能是"入库的 A/B 脚本 + 静态测试断言它 touch"，或"跑前检查 mtime 顺序"——两者都要新落点（`tools/` 里今天没有变异 A/B 脚本）。⇒ **本项判不可立单**（无可红的现有用例）。 |
| **风险** | 只写文档 = 零风险；若动 `tools/mutate-check.mjs` 反而有风险（它是**改写工作树文件**的工具，改坏会污染树）。⛔ 不建议在 S4b 动它。 |
| **裁决** | **不需要**（接受"工具侧已安全 + 文档一句"）。若要机械化，请明确给落点（`tools/` 新脚本？）——那会是新单。 |

---

### 第 8 项（附带确认）`lift_proto_callback_pump` 的 runtime 面是否真"0 调用者"

| 列 | 内容 |
|---|---|
| **现状** | **已核：是"0 调用者"**（泵函数本身 0 个 `call`；它体内的 10 个 `call` 全部指向 `lift_proto_callback_*` / `shim_post_stop`；`_match` 连泵都不调 ⇒ 0 call）。但它**不是纯删除**：这 12 个 runtime 函数只被死泵引用，而泵在 `-O2` 后仍在（`T` + 10 个 `U`）⇒ 删 runtime 必须与删泵同一次提交。 |
| **证据** | 源：R5（1 个 `define`、0 个 `call`）/ R6（10 个 call 全在 `emitProtoCallbackPump`）/ `rg -n 'lift_proto_callback_match' …/lift_gen_emit.cpp` ⇒ 只有 declare（9767）。生成物：R7（泵 call=0 / define=1 / 家族 call=10 全在 353–448 内 / match call=0 / shim_post_stop call=2）。链接面：R8（`nm` 的 `T _lift_proto_callback_pump` + 10 个 `U`）。**怎么数**（三层，⛔ 别混）：① **源**里数 `call`/`define`，不数 `declare`；② **生成物 `.ll`** 里数 `call`（本树唯一新鲜的 D-ABI 模块 = `out/aot/rep_stosd.ll`；产品 `out/aot/lift_aot.part*.ll` 是 OFF 形状，R16/R17）；③ **`.obj`/`nm`** 里数 `T`/`U`（证明 -O2 有没有 DCE —— 没有）。 |
| **最小改法** | **不需要为"确认"改代码**；把它变成 ⑥a 的**验收读数**：ON 配置后 `rg -c 'lift_proto_callback_pump|lift_proto_callback_|lift_proto_shim_post_stop' out/aot/lift_aot.part*.ll` 全 0。 |
| **守卫怎么红** | 与 ⑥a 同一条静态禁词（`tools/test/aot-arm-shape.test.mjs`）：变异 = 加回一个 `declare` / `call` ⇒ 红。单独作为"读数项"**不配守卫**（§5.3：只读统计不加）。 |
| **风险** | ① **误把 `declare` 当调用者**（`emitProtoSupport` 里 12 行 declare 会让人读成"12 个调用者"）；② **在 OFF 的 `part*.ll` 上数**（得 0 是形状不对，不是泵没调用者）；③ **以为 -O2 会 DCE 死泵**（`nm` 实测没有，R8）—— 误判会让人先删 runtime ⇒ 链接红。 |
| **裁决** | **不需要**（确认项）；它的落地形式已并入 ⑥a 的验收。 |

---

## 建议分批

> 原则：**一批一张单（一次提交）**；同文件/同区段的项必须同批或串行；每批都写清"为什么这几项能并"。

### 批 1 —— `guest_call` 收口：③ + ⑦（一张单）

- **内容**：`popSyncFrame` 改 `bool + err` + `callGuestSync` 响亮停；`guest_call.cpp` 补尾 LF；
  `tests/seh_boundary.cpp` 增 `pop-non-sync-is-loud` 三小 case。
- **为什么能并**：同一文件族（`core/guest_call.{h,cpp}` + 唯一调用方 `lift_abi.cpp` 的 15 行 + 一个纯夹具），
  ⑦ 是同一文件的 1 字节，拆单只会制造两次 `git status` 噪音。
- **判据**：`ctest -R seh-boundary`（**具名**，新增 case 绿）；变异：退回静默 `if` ⇒ 红。
- **验收命令**：`cmake --build apps/emulator-lift/out --target lift-seh-boundary` + `ctest --test-dir apps/emulator-lift/out -R '^seh-boundary$'`（⚠ 这是"改动面回归"，不是全量）。

### 批 2 —— 删死回调泵：⑥a（一张单，**原子**）

- **内容**：发射器 + runtime + 声明 + stats + `run_app` 三列（清单见 ⑥ 的最小改法）；扩静态禁词守卫。
- **为什么单独一批**：`nm` 证明泵在 -O2 后仍持 10 个 `U` 引用（R8）⇒ 任何"分两次"都会让
  `lift-proto-rep-lifted` 链接红；而且它删的是 12 个符号，和 ⑤/④ 的 runtime 改动区段相邻，先删能缩小 ⑤ 的面。
- **判据**：`node --test tools/test/aot-arm-shape.test.mjs`（禁词红/绿）；ON 配置后
  `rg -c 'lift_proto_callback|lift_proto_shim_post_stop' out/aot/lift_aot.part*.ll` 全 0；
  `ctest -R 'proto-rep-lifted'` 绿（证明生成 obj 不再引用被删符号）。
- **⚠ 必须在 ON 配置下验一次**（本树是 OFF，R16）；可用 26 根或 105 根任一档，跑一次 `--max-frames 240`
  确认指纹不变（⑥a 是纯删除，指纹应逐位不变）。

### 批 3 —— status 3 协议 + 文案：⑤ + ④（一张单，**先裁决 ⑤**）

- **内容**：⑤ 的选定方案（发射器 `cur==kSehDispatchEa` 边 + `callGuestSync` 帧保留 + `AotHost` 收口 pop）；
  ④ 的 `lift_proto_sync_lost` 分档 + `cs_lost` 调用点；新 `tests/sync_call.cpp`（C++ 接缝夹具）。
- **为什么能并**：两者都改 `lift_abi.cpp` 1440–1540 / `emitProtoCallGuestSync` / `lift_abi.h` 同一区段；
  ④ 的守卫只有靠 ⑤ 的夹具才立得住（否则只是文案断言）。
- **判据**：`ctest -R '^sync-call$'`（新）；变异：`callGuestSync` 无条件 pop ⇒ `seh-escape-keeps-boundary` 红；
  文案变异 ⇒ `sync-lost-message` 红。
- **⚠ 这一步**动 guest 可见语义（仅"逃出 SEH"这条 0 观察的路）⇒ 单里要写明 ⑤-1/2/3 的选择。

### 批 4 —— 接缝档位 + 纪律：⑧（裁决后）+ ⑨（文档）

- **内容**：按用户裁决落 ⑧-A/B/C 之一；⑨ 只加一段设计/纪律文字。
- **为什么放最后**：⑧ 可能只改文档（A）或改 CMake（B），不影响前三批；⑨ 纯文字。
- **判据**：⑧-A ⇒ 无（不可立单）；⑧-B ⇒ reconfigure 的 `FATAL_ERROR`（变异：删 emitter 调用）。

### 批 5 —— 阻塞项另立单：⑥b（不在 S4b）

- **内容**：Q3 的 12 处旧路生产者逐条迁到 `@lift_call_guest_sync`；全部迁完后才能删
  `kContinuationEa` / `GuestCallStack::start/resume`。
- **为什么不在 S4b**：每条都要自己的判据（回调用例 / 真触发路由），且字体那条被 `fs:` 的 D-ABI 门挡着
  （要先解决 `fs:` 进 D 体或换入口）——这是 S5/S6 级的面，不是 S4b 的尾巴。
- **判据**（建议）：`rg -n 'calls->start\(' apps/emulator-lift/src` 从 7 处降到 0；
  `rg -n 'GuestCallStack::kContinuationEa' apps/emulator-lift/src` 降到 0（⚠ 裸 `kContinuationEa` 今天 40 行，
  含 `kCallbackContinuationEa` 的子串误命中 ⇒ 验收用限定名）。

---

## 命令与读数附录

> 全部在 `/Users/nekosu/Documents/Projects/amayui-re` 或其 `apps/emulator-lift` 下执行；
> `rg` = ripgrep（**不要**用 `grep -r`，见 `AGENTS.md` §4）。行号只作定位，**锚是符号**。

**R1 树状态**
```bash
git -C /Users/nekosu/Documents/Projects/amayui-re log --oneline -1
# ⇒ 948ad38e chore: add saves
git -C /Users/nekosu/Documents/Projects/amayui-re status --porcelain
# ⇒ 2 行 untracked（父级新单 01M9SCS6… / 01M9SCS8…），tracked 零改动
```

**R2 HEAD 里的 `guest_call.cpp` 也缺尾 LF**（说明不是本会话弄的）
```bash
git -C /Users/nekosu/Documents/Projects/amayui-re show HEAD:apps/emulator-lift/src/core/guest_call.cpp | tail -c 30 | od -c | tail -3
# ⇒ … n a m e s p a c e   l i f t   （无 \n）
```

**R3 `popSyncFrame` 的全部引用（4 行：1 decl / 1 def / 1 call / 1 注释）**
```bash
rg -n 'popSyncFrame' apps/emulator-lift/src
# ⇒ lift_abi.cpp:1383(注释) · lift_abi.cpp:1495(调) · core/guest_call.cpp:194(def) · core/guest_call.h:62(decl)
```

**R4 `pushSyncFrame` 全部引用 = 5 行**（`rg -n 'pushSyncFrame' apps/emulator-lift/src | wc -l` ⇒ 5）。

**R5 发射器里泵只有 `define`、没有 `call`**
```bash
rg -n '@lift_proto_callback_pump\(' apps/emulator-lift/src/gen/lift_gen_emit.cpp
# ⇒ 10128:    put("define %GuestRet @lift_proto_callback_pump(ptr %host, ptr %mem, i32 %next, i32 %ret_ea)" …
#   （= 1，无 call）
```

**R6 发射器里对 callback 家族的调用 = 10 行，全在 `emitProtoCallbackPump` 体内**
```bash
rg -n 'call .*@lift_proto_callback_' apps/emulator-lift/src/gen/lift_gen_emit.cpp
# ⇒ 10131 pump_enter · 10146 done · 10166 host_ea · 10175 is_cont · 10179 cont_resume ·
#    10184 active · 10192 is_entry · 10196 not_entry · 10209 sentinel · 10232 after_call
```

**R7 当前 HEAD 上"新鲜"的生成 D-ABI 模块（夹具）读数** —— ⚠ 产品 `out/aot/lift_aot.part*.ll` 是 OFF 形状，别在那儿数
```bash
cd apps/emulator-lift
stat -f '%Sm %N' -t '%Y-%m-%d %H:%M' out/aot/rep_stosd.ll out/aot/lift_aot.part00.ll
# ⇒ 2026-12-14 12:25 out/aot/rep_stosd.ll（夹具，--proto-dabi 0x401000,0x401100）
#    2026-12-14 12:25 out/aot/lift_aot.part00.ll（产品 OFF 形状：LIFT_AOT_PROTO_DABI 为空）
for p in 'call .*@lift_proto_callback_pump\(' 'define %GuestRet @lift_proto_callback_pump' \
         'call .*@lift_proto_callback_' 'call .*@lift_proto_callback_match' \
         'call void @lift_proto_shim_post_stop' 'call .*@lift_proto_in_stub_page' \
         'call .*@lift_proto_shim_stub'; do printf '%-55s => %s\n' "$p" "$(rg -c "$p" out/aot/rep_stosd.ll || echo 0)"; done
# ⇒ 0 / 1 / 10 / 0 / 2 / 2 / 2
#   （in_stub_page / shim_stub 的各 2 = 泵的 ③ + S4a 同步调用的 cs_cont_stub —— 两条都要留）
rg -n '^define|^}' out/aot/rep_stosd.ll | awk -F: '$1>340 && $1<470'
# ⇒ 353 define %GuestRet @lift_proto_callback_pump … 448 }（泵体 353–448；10 个 call 在 355–428 内）
```
**ON 产品上怎么数**（本树未配置 ON，仅给命令）：
```bash
cmake --preset macos-arm64 -DLIFT_AOT_PROTO_DABI_FILE=<root集>   # 或 windows-x64
cmake --build out --target emulator-lift-aot-generated
rg -c 'call [^;]*@lift_proto_callback_pump\(' out/aot/lift_aot.part*.ll   # 期望全 0
rg -c 'define %GuestRet @lift_proto_callback_pump' out/aot/lift_aot.part*.ll # 期望恰 1 份
```

**R8 -O2 后死泵仍持 10 个未定义引用（原子删除的硬证据）**
```bash
cd apps/emulator-lift
nm out/aot/rep_stosd.obj | rg 'lift_proto_(callback|shim_post_stop|step)'
# ⇒ T _lift_proto_callback_pump
#    U _lift_proto_callback_{active,after_call,cont_resume,done,host_ea,is_cont,is_entry,not_entry,pump_enter,sentinel}
#    U _lift_proto_shim_post_stop
#    U _lift_proto_step
```

**R9 `cs_bad` / `cs_lost` 共用同一个 message 函数（生成物直读）**
```bash
rg -n 'lift_proto_sync_not_dabi' apps/emulator-lift/out/aot/rep_stosd.ll
# ⇒ 82:declare … · 90:  call void @lift_proto_sync_not_dabi(ptr %host, i32 %callee)   ← cs_bad
#    284:  call void @lift_proto_sync_not_dabi(ptr %host, i32 %t61)                  ← cs_lost
```

**R10 同步调用自己的 64 上界还在**
```bash
rg -n 'icmp uge i32 %t62, 64' apps/emulator-lift/out/aot/rep_stosd.ll
# ⇒ 162:  %t67 = icmp uge i32 %t62, 64      （cs_cont_hdr，发射点 emitProtoCallGuestSync）
```

**R11 测试 target 计数（"157" 的复现失败）**
```bash
cd apps/emulator-lift
python3 - <<'EOF'
import re
lines=open('CMakeLists.txt',encoding='utf-8').read().splitlines()
starts=[(i,m.group(1)) for i,l in enumerate(lines)
        for m in [re.match(r'\s*add_executable\(\s*([A-Za-z0-9_.-]+)',l)] if m]
rt=[name for k,(i,name) in enumerate(starts)
    if 'amayui-runtime' in '\n'.join(lines[i:(starts[k+1][0] if k+1<len(starts) else len(lines))])]
print('decls',len(starts),'unique',len(set(n for _,n in starts)),'link runtime',len(rt))
EOF
# ⇒ decls 158 unique 155 link runtime 139
```

**R12 WndProc 的 6 个 `startWndProc` 调用点（1 def + 6 call）**
```bash
rg -n 'startWndProc\(' apps/emulator-lift/src/win32-shim/user32_window.cpp
# ⇒ 120 def · 262 WM_CREATE · 291 WM_DESTROY · 322 WM_SIZE · 353 WM_PAINT · 947 Dispatch · 991 SendMessage
```

**R13 其它 `GuestCallStack::start` 生产者（7 处）**
```bash
rg -n 'calls->start\(' apps/emulator-lift/src
# ⇒ dshow/guest_invoke.cpp:87 · ddraw.cpp:774,786 · d3dx9_mesh.cpp:467 · gdi32_font.cpp:650,667 · user32_window.cpp:133
```

**R14 接缝与 callback runtime 在测试面 0 覆盖**
```bash
rg -n 'guestSyncAvailable|lift_call_guest_sync|guestSyncSentinel' apps/emulator-lift/tests | wc -l   # ⇒ 0
rg -n 'lift_proto_callback|lift_proto_shim_post_stop' apps/emulator-lift/tests | wc -l               # ⇒ 0
```

**R15 `RelWithDebInfo` 带 `-DNDEBUG`（所以"改断言"= 死码）**
```bash
rg -n 'CMAKE_CXX_FLAGS_RELWITHDEBINFO:' apps/emulator-lift/out/CMakeCache.txt
# ⇒ CMAKE_CXX_FLAGS_RELWITHDEBINFO:STRING=-O2 -g -DNDEBUG
```

**R16 本树 configure = OFF（所以 v13 路径不在当前 out 里）**
```bash
rg -n 'LIFT_AOT_PROTO_DABI:|LIFT_AOT_PROTO_DABI_FILE:|LIFT_INSTRUMENT:|LIFT_BUILD_TESTS:' apps/emulator-lift/out/CMakeCache.txt
# ⇒ PROTO_DABI 空 / _FILE 空 / INSTRUMENT ON / BUILD_TESTS ON
```

**R17 生成物新鲜度** —— 见 R7 第一段（`rep_stosd.ll` 与 `lift_aot.part00.ll` 都是 2026-12-14 12:25；
后者是 OFF 形状，前者是唯一 D-ABI 模块）。

**R18 ④ 分支确实是 `b13cc0a1` 删的**
```bash
git -C /Users/nekosu/Documents/Projects/amayui-re show b13cc0a1 -- apps/emulator-lift/src/gen/lift_gen_emit.cpp | rg -n 'callback_active|pd_handoff|in_frame'
# ⇒ 被删行含：add(act + " = call i32 @lift_proto_callback_active(ptr %host)") / pd_handoff_* / pd_cont_*
#   提交说明原文："`emitProtoHandoff` 的 `in_frame` 判据 + `pd_cont_*` 整族整套删除（`@lift_proto_callback_active` 分支…）"
```

**R19 设计真源的三条口径（§13.3.4 末）**
```bash
rg -n '退役前提 = 全部回调走同步调用|只退 resume 调度那半边|保留 `GuestCallStack` 的帧登记' docs/03-emulator/aot-function-abi-design.md
# ⇒ 3679 "退役（只退 resume 调度那半边）…kContinuationEa 的续延哨兵 = 下一个该跑谁 语义"
#    3682 "★ 保留 `GuestCallStack` 的帧登记与栈上边界槽"
#    3686 "退役前提 = 全部回调走同步调用，且 SAVE10 与 boot-240 的指纹都不变"
```

**R20 ⑤ 的生成物控制流（`cs_cont_body` 不判 `cur`）**
```bash
rg -n 'cs_cont_hdr:|cs_cont_body:|cs_cont_chk:|cs_seh:|cs_lost:' apps/emulator-lift/out/aot/rep_stosd.ll
# ⇒ 159 cs_cont_hdr · 164 cs_cont_body · 174 cs_cont_chk · 221 cs_seh · 283 cs_lost
sed -n '159,190p' apps/emulator-lift/out/aot/rep_stosd.ll
# ⇒ cs_cont_body 对 %t61（=cur）只调 in_stub_page / step；没有 "cur == 2147414032" 的边
```

**R21 哨兵 / 桩页常量**
```bash
rg -n 'kSehDispatchEa = |kSehHandlerReturnEa = ' apps/emulator-lift/src/core/seh.h
# ⇒ 73: kSehDispatchEa = 0x7FFEF010u · 75: kSehHandlerReturnEa = 0x7FFEF014u
rg -n 'kTimerCallbackReturnEa = ' apps/emulator-lift/src/core/x86.h
# ⇒ 111: kTimerCallbackReturnEa = 0x7FFEF004u（不在 seh.h；⚠ 别和 seh.h:71 的注释行混）
rg -n 'shim_page|shim_slots' apps/emulator-lift/src/core/image.h
# ⇒ shim_page = 0x7FFE1000 · shim_slots = 0x2000（×4 = 0x8000）⇒ 桩页 [0x7FFE1000, 0x7FFE9000)
#    0x7FFEF010 ∉ 桩页 ⇒ in_stub_page = 0 ⇒ 走 @lift_proto_step ⇒ 派发表 miss(-3)
```

**R22 ⑥ 的 runtime/读数清单定位**
```bash
rg -n 'kCtrCallbackPump|kCtrCallbackResume|kCtrCallbackNotEntry|callback_pump|callback_resume|callback_not_entry' \
   apps/emulator-lift/src/aot/lift_abi.cpp apps/emulator-lift/src/aot/guest_state.h apps/emulator-lift/src/entry/run_app.cpp
# ⇒ lift_abi.cpp 909-911(枚举) / 986-988 / 1001 / 1636-1663 · guest_state.h 150-155 / 180 · run_app.cpp 2404/2412/2430-2432/2450
rg -n 'callback-pump|callback-resume|callback-not-entry' apps/emulator-lift/src/entry/run_app.cpp
# ⇒ 2404(格式串) / 2412(说明) / 2450(per-role 格式串)
```

---

## 未做 / 不在本单（诚实边界）

- **没有跑任何测试 / 构建**：所有"会红"都是**设计**（用例 + 变异点），不是实测；`out/` 只读不写。
- **⑤ 的 IR 级行为没有运行证据**：本树 OFF（R16），我没有 ON 配置、没有真 raise 路由；结论全部来自
  生成物文本（R7/R9/R20）+ 代码链（抬升器 / `protoStepOnce` / `ShimOutcomeKind::Seh`）。
- **⑨ 的 win32 手工脚本**：本树是 mac 单树，`.tmp/*.ps1` 不在场，无法引它。
- **⑥b 的 12 处迁移**：只给清单与阻塞理由，不拆子项（那是下一张单）。
