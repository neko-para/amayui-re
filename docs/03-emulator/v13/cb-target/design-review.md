# 设计复审：v13 剩余回调 EA 的目标态入口

> 状态（2026-12-16 入库）：针对 `design.md` 的只读复审；结论 GO-with-fixes；设计尚未实施。

- 复审对象：`.tmp/v13-cb-target/design.md`（2026-12-16）
- 基线：`E:\Projects\amayui-re` main **29dfc2bf**；dev 的未提交改动不作为事实；本轮只读，未构建 / 未跑测试 / 未改产品 / 未 commit。
- 复审结论：**GO-with-fixes**（Route C 的方向 GO；“全 8,331 分量 D”作为目标形状**尚未收口**，在 entry/例外裁决前不应进入 C1/C2 的实现）。
- 一句话：49 个剩余回调 EA 确实全是**非 closure 根的分量根**；Route C 是唯一符合用户 2026-12-16 裁决与目标单的路线。但设计漏掉了 ABI 设计里保留的 **4 个 U 函数（2 个 U-hook + 2 个 U-seh）** 和当前 **34,161 entries / 25,830 非 root entry / 5,311 多 entry 分量**；删 U 体前必须做 entry 缩表或明确例外。C0 的取证方法（用 stale `out`、需要真发射 ~400 MB、不测 entry）也要先修。

---

## 一、结论与理由

### 1.1 路线判断：C 是对的

- 用户 2026-12-16 裁决写在需求单 `REQ-01M9TFPYF...`：最终回调 EA 都成为 D-ABI、按目标形式、不设计临时兼容/选择 workaround、破坏性可接受（`:9`）。目标态 `REQ-01M9TJX...:11-17` 要求无遗留 U-ABI 体、每个函数 ABI 唯一、`shimShellMigrated` / `--proto-dabi*` / skip 探测最终消失。
- **Route A（扩 closure 根）** 会保留 selection / skip / U 旧体 / kind 整套脚手架；**Route B（扩选择集或额外 D 入口）** 要么是临时选择，要么引入多入口 D 体。两者都不是目标态；A 还可能与 `tests/closure_imm32.cpp:145-146` 的 `0x4F80E0 不在 closure` 断言冲突。C 是正确解释。
- **C 确实解决回调 EA 的入口问题，且没有产品侧临时选择**：49 个 EA 已全部是分量根；当所有分量都发 D 体、去掉选择集后，`@lookup_entry` 会覆盖它们（`lift_gen_emit.cpp:10341-10385` 的 switch 遍历 `proto_dabi_eas`），`@lift_call_guest_sync` 不再因“不在选择集”而 miss。若所有分量 D，这些 EA 自然有 `le_hit_<EA>` / `@g_<EA>_s`。
- **但这个“自然”有前提**：它依赖“这些 EA 仍是分量 root”。当前 soft-root 分量模型下成立；若以后做 S4 软根折叠 / function-only，回调 EA 会变成函数内部 entry，必须重新作为 root / entry-only（见 §四）。

### 1.2 为什么不是无条件 GO

设计把“全 D”等同于“当前 8,331 个分量各自 D”，但没有处理两类目标形状问题：

1. **4 个 U 函数**：`docs/03-emulator/aot-function-abi-design.md:2198-2201` 的目标形状是 **4 个 U 函数 / 10 entry**（2 个 U-hook + 2 个 U-seh；后者点名 `0x41389A` 5 entry、`0x513B90` 3 entry；`0x4BA6B0` / `0x4BA890` 当前被 skip 标为 host hook）。这四个都在当前 8,331 分量里，且当前是 U 体；目标单的“D 唯一 / 无 U 体”与这份更早的 ABI 设计冲突。设计完全没提到它们。
2. **非 root entry / 多 entry 分量**：当前 34,161 个 dispatch entry，25,830 个是非 root entry，5,311 个分量多 entry。D body 只从 root 进入，非 root entry 现在由 U 体 `switch %ea` 接（`lift_gen_emit.cpp:10957-10962` 的 `pd_old → @lift_old_`；`:11820-11835` 为每个选中的闭包分量发旧 U 体）。删 U 体后，这 25,830 个 entry 没有入口；设计 §6 也把这列为“独立缺口”，但 C1 还没有答案，且设计 §2.3/§6.1 又写“各单入口 D 体、不新增多入口”，这与当前多 entry 事实矛盾。

因此：**方向 GO；目标形状不是 GO**。在 entry 模型与 4 U 函数裁决确定前，C2 的覆盖投入可能整锅重做（尤其若先做 S4 折叠 / entry 缩表，分量集合与 skip 直方图都会变）。

---

## 二、已核事实

### 2.1 已核（文件:行 / 读数）

**闭包、选择集、基线**

- `apps/emulator-lift/aot/closure.txt` 当前 **1,332 个 root**（逐行 `^0x` 计数）。
- `docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log:141`：`specialized=1003 skipped=329 of 1332`；`:473`：`roots=1332 soft-roots=7132(...)`；`on-boot240.log:47`：`roots=1332 entries=34161 funcs=8331`。
- 当前 `out/aot/lift_pin.h:12-14` 是 **ROOTS 3376 / ENTRIES 35345 / FUNCTIONS 10510**，且 `out/aot/*` 时间为 2026-12-14 10:19，而 closure 的 prune 提交 `ca712329` 是 22:19 ⇒ **当前 `out` 是 prune 前的旧形状**。设计 §1.2 从 `out/aot/lift_table.inc` 取 51 个 EA 的 membership / 行号，证据是旧的。
  - **但结论本身成立**：用 1,332 根 shape 的 `.tmp/v13-s4b/on-repro/lift_table.inc`（pin 1332/8331）复核，51 个回调 EA（不含 `0x45F6C0`）**全部**有 `LIFT_AOT_ENTRY(0x<EA>u, lift_cc_<EA>)`；只有 `0x45EAC0` / `0x4B92F0` 在 closure 里；其余 49 个不是 closure root。
- `0x45F6C0`（font 调用点，不是回调 EA）仍 S5 skip：`on-build-aot-generated-cli.log:201`。
- 当前 ON IR（1,332 根形状）里 `le_hit_45EAC0`、`le_hit_4B92F0` 在；`le_hit_43BEA0` / `le_hit_4D5E40` / `le_hit_4F80E0` / `le_hit_47A1B0` / `le_hit_4D0D00` 不存在（`.tmp/v13-u1/on-aot/lift_aot.part00.ll` 逐 EA 计数；`le_hit` 总数为 1,003）。
- `0x45EAC0` 是 D（`le_hit_45EAC0` + `@g_45EAC0_s` 在 part00）；`0x4B92F0` 是 D（`le_hit_4B92F0` 在 part00；`@g_4B92F0_s` **在 part04**）。⇒ 跨 part 检查是必要的，不能只看 part0。

**规模 / cap**

- `u1-fsgs/impl.md:14-18`：`max-part=21,376,838 B`；cap **22 MiB = 23,068,672 B**；`impl.md:144`：ON `split=8 functions=8331 bytes=170,975,594 max-bytes=21376838`；`u2-font/impl.md:148-149`：OFF `split=8 functions=8331 bytes=139,166,331 max-bytes=19279084`。
- `src/gen/lift_gen.cpp:3868` 的 `kMaxPartBytes = 23068672`；`:3926` 越界报错。当前余量 `23,068,672 − 21,376,838 = 1,691,834 B`。设计这些读数正确。
- 当前 split 的 support 锚点 / LPT 分桶：`lift_gen_emit.cpp:12669-12707`（`split_support = split>1 && 实际 selected 非空`）、`:12746-12815`（support 固定在 part0，其余按 chunk 大小降序 LPT）。**不是**旧文档里的“所有 selected 都钉进 part0”。

**生成器机制（设计 §1.2 的机制主张）**

- `dabi_ = !old_body_ && proto_dabi_eas.count(comp.root) != 0`：`lift_gen_emit.cpp:2131`。
- `proto_dabi_eas` 外的 root 不产生 D；skip 由 `dabiUnsupportedReason` 决定，`:2141-2151`。
- `has_old_body_ = dabi_ && dabi_closure_`；闭包档里每个 D 分量都发 `@lift_old_<root>`：`:2153-2157`；旧体发射 `:11820-11835`；wrapper 对 `ea != root` 走 `pd_old → @lift_old_<root>`：`:10957-10962`。
- `@lookup_entry` 只遍历 `proto_dabi_eas`：`:10341-10385`；`@lift_enter` 按 `%LiftEntry.kind` switch：`:10388-10400`。
- `@lift_call_guest_sync` 的入口判据（生成物侧）查 `@lookup_entry.kind`；C++ 侧的非 D 响亮停在 `src/aot/lift_abi.cpp:1525-1546`（`lift_proto_sync_not_dabi`）。设计引用的机制正确。
- `--proto-dabi-file` 的 `proto_dabi_closure = eas.size() > 1`：`lift_gen.cpp:4376`；因此“全部分量作为 `--proto-dabi-file`”会进入 closure 形状。

**回调集合**

- 51 个回调 EA = font `45EAC0` + WndProc `4B92F0` + DDraw `43BEA0` + winmm `4D5E40` + locale `4F80E0` + mesh 4 个（`47A1B0`/`47A620`/`479290`/`47A220`）+ dshow 42 个。dshow 42 是六张 vtable 列表去重后的计数（renderer 11、source 11、IPin 6、IMemInputPin 6、IAsyncReader 11、CEnumPins 7；去重 42）——按列表算术成立。
- 当前已 D = 2（`45EAC0`、`4B92F0`）；剩余 49 = 1+1+1+4+42，全部非 closure 根、全部有 `lift_cc_<EA>` 派发表行。设计计数正确。
- `GetLocaleInfoA` 不在 `shimShellMigrated`（`src/gen/lift_iat.h` 无 GetLocaleInfoA 命中；shim 已在 `src/win32-shim/kernel32_string.cpp:614` 注册、`:940` 绑定）；`tests/closure_imm32.cpp:145-146` 断言 `0x4F80E0` 不在 closure。设计这一点正确。（2026-12-16 历史注记：C2-S5 B1 已把 `GetLocaleInfoA` 与同批 `EnterCriticalSection` / `LeaveCriticalSection` / `SetEvent` / `InterlockedIncrement` / `InterlockedDecrement` 加入 `shimShellMigrated`；本行是审查当时的读数，B1 后已失效。）

**当前 entry/多入口事实（设计未量化）**

- 由 1,332 根 shape 的 `lift_table.inc`（8,331 个分量符号）统计：**总 entries = 34,161；非 root entry = 25,830；多 entry 分量 = 5,311；最大分量 242 entry**。
- `0x41389A` = 5 entry；`0x513B90` = 3 entry；`0x4BA6B0` = 17 entry；`0x4BA890` = 143 entry。
- 目标 ABI 设计写的目标是 **≤5,506 entry**（4 U 函数 / 10 entry 见 `aot-function-abi-design.md:2198-2201`；5,506 上界见同文档 `:2518`；另见 `:2174-2179` 可退役 entry 清单）。当前 34,161 与 5,506 之间差 28k 级，这不是一个小设计点。

**目标单 / 诊断保留的冲突**

- `REQ-01M9TJX...:11-17`：最终无 U-ABI 体、每个函数 ABI 唯一。`:37-39` 收口判据：无 `@lift_old_` / `@lift_cc_` 旧体、`@lookup_entry` / `@lift_enter` 无 kind。
- 但同一单 `:54-58` 的 2026-12-14 追加裁决明确说：为排查保留诊断面，点名 `@lookup_entry.kind` 入口判据、`lift_entry_miss`、`lift_proto_sync_not_dabi`；不要为了墙钟移除必要诊断。设计 C3 把这些列入“删”清单，未处理这条后裁。
- `lift_table.inc` 本身没有 kind 字段（一行 `LIFT_AOT_ENTRY(EA, lift_cc_<root>)`，`lift_gen.cpp:3503-3508`）；kind 在 `%LiftEntry` / `@lift_enter`。设计说“派发表的 kind”措辞不准确。

**split 形状方面**

- `lift_gen_emit.cpp:10341-10345` 给每个 selected root 发 `%g_<EA>_in/_out` 类型；`:10370-10385` 发 lookup switch。全分量 selected 会让 support 覆盖 8,331 个类型 + switch，且 support 全在 part0（`:12758-12792`）。这是 part0 体积风险，需实测，不是已证阻塞。
- 设计 §4.2 的“全 D + U 并存 ≈50 MB/part、必然超 cap”是**中间态**的线性外推；最终目标（删 U 体）大小未知，设计也承认，不能把中间态和最终态混为一谈。

### 2.2 假设 / 未核（与已核分开）

- dshow 42 是**静态 vtable 并集**（rest-producers §2.2 列表），不等于运行期全集；dshow 的其他 vtable 实例 / 运行期 trace 未做。
- 51 个是**当前引擎值 / 静态可枚举值**；这些回调 EA 多为运行期参数（font/DDraw/locale/winmm/mesh）或 vtable 槽（dshow），运行期可能取到别的 EA；`@lift_call_guest_sync` 必须对未知 EA 继续响亮停。
- 49 个非选择集 EA 在 U1/U2 之后“若选中会不会 skip、skip 原因是什么”**没有实测**；设计表中的静态预期都是 `<待核>`。
- 最终 all-D（去掉 U 体，或保留 4 U 例外）的 IR bytes / max-part 未知；C0（含非 root entry 状态）也没有。
- 当前 `out` 是旧形状，不能用于 C0 的根集或行号；`u2-font` 的 ON 日志来自 dev 构建路径（`on-build-aot-generated-cli.log` 里是 `amayui-re-dev`），但结果已入库，且 pin 1332/8331 与 main closure 一致。

---

## 三、设计问题 / 必须修 / 建议修

### 必须修（M）

**M1 · 目标形状缺 4 个 U 函数和 entry 模型（最大的架构阻塞）**

- 设计要写清：`0x4BA6B0` / `0x4BA890`（host hook，当前 skip）与 `0x41389A` / `0x513B90`（U-seh，5/3 entry）是否仍按 `aot-function-abi-design.md:2198-2201` 作为 **4 个 U 函数 / 10 entry** 保留。
  - 若保留：目标单“D 是唯一 ABI / 无 U 体 / 无 kind”必须修订为“除这 4 个 U 函数外”；C3 的“删 `@lookup_entry.kind` / `@lift_enter` kind”对它们不能成立；守卫要显式列出例外。用户 2026-12-16 的裁决是“回调 EA 成为 D 入口”，不要求把 SEH 协程函数改成 D；这条路线**仍满足用户裁决**。
  - 若不保留：必须给出多 entry / coroutine D 体的设计（与“不要多入口 D 体”和 unsplit 冲突）以及 entry 缩表（见 M2）。
- 设计 §2.3/§6.1 写“各分量 root = 单入口 D 体，不新增多入口 D 体”——只在“非 root entry 全部退出派发表”之后才成立。当前 5,311 个多 entry 分量、25,830 个非 root entry 说明并非如此。不能把“D body 只从 root 进入”当成“分量只有 root 入口”。

**M2 · 把 entry 缩表列为删除 U 体的硬前置，并给出范围**

- 当前 34,161 entry（`on-boot240.log:47`），目标 ~5,506（`aot-function-abi-design.md:2198-2201`）；非 root entry 25,830。ABI 设计的 P3 写过“entry 缩表 / 24,245 resume / 1,013 root=return / 跳表项 / SEH 中段可退役”（`aot-function-abi-design.md:2174-2179`）。当前 v13 目标单与设计都没有把这件事列为本任务的依赖或量级。
- 设计 C1 必须回答：dispatch 表最终保留哪些 entry？非 root entry 怎么消失（本地块 / entry 退役 / 变成 root）？真动态入口（回调 / computed jump / SEH）哪些是 root？跨分量静态跳转目标怎么进 D body？
- 在 M2 未定前，“全 D = 删 U 体”不可实现；这是 C3 的硬前置，也是 T0 之后、C2 之前必须做的父级/设计裁决。

**M3 · C0 的取证方法不可直接照做**

- 根集：不要用当前 `out/aot/lift_table.inc` / `lift_pin.h`（ROOTS 3376 / FUNCTIONS 10510，`out/aot/lift_pin.h:12-14`）。应从**当前** closure + 生成器自身分量集合得到 1,332 roots / 8,331 components（或在 C0 里直接迭代 `components`，不依赖外部 roots 文件）。
- 发射成本：设计 §4.3 的 `--split 1 --out ...` 会落一份 ~400 MB 级 IR（设计自己估的）；而且 `--proto-dabi-skip-unsupported` 的 probe 已经会对每个候选 root 做一次完整 `FnEmit::run()`（`lift_gen_emit.cpp:11747-11804`），全部分量 + 多轮 fixed point 的 CPU 也不小。正确做法是：**先加一个只探测不发射的诊断模式**，复用现有 per-root probe（`probe_mode`），打印全分量 skip 直方图 / 49 EA 逐 EA 原因 / **非 root entry 与多 entry 分量统计**，然后在主发射前退出。该模式是诊断脚手架（目标单标题允许保留“诊断性脚手架”），⛔ 不要接线成 CMake/ON 产品选择。
- 指标缺口：C0 只算 D body 的 skip 直方图**不能**证明目标可收口——D body 目前只从 root 进入，probe 不会测 25,830 个非 root entry。C0 必须同时报：每个回调 EA 的 skip 原因；多 entry 分量数 / 非 root entry 数；若保留 4 U，4 个 U 的 D eligibility 与 entry 数；最终目标（含例外）下的 entry 数。
- C0 的对照口径：全分量 selected 时 `dabi_closure_` 翻转，D→D / tail / canonical 规则与当前 1,332 根的 329 条 skip **不可直接对比**；设计已提一句，但应把“这是当前 soft-root 模型的上界，不是最终目标读数”写进 C0 结论。

**M4 · “不修改 closure.txt”是有条件的，不能写成无条件结论**

- 当前 49 个回调 EA 是非 closure 根的 soft-root 分量根；在“保留当前分量模型”下，全分量 D 确实不需要改 closure。设计 §0.1 的这一结论只在**接受当前 soft-root 分量、不做 S4 折叠**时成立。
- 若 C1/父级选择 function-only / S4 折叠，回调 EA 是 IDA 独立函数起点（rest-producers 已逐 EA 核过），要么继续作为 root（就要改 closure / roots / 守卫），要么设计 entry-only（与 unsplit 的多入口禁令有冲突）。必须先定模型，再写“不改 closure”。若改 closure，`tests/closure_imm32.cpp:145-146`（`0x4F80E0` 不在 closure）等既有断言要重审。

**M5 · 诊断保留与 kind 删除冲突**

- 目标单后裁（`:54-58`）明确保留 `@lookup_entry.kind` 入口判据、`lift_entry_miss`、`lift_proto_sync_not_dabi` 这些诊断面；设计 C3 却把它们全列为删除项。
- 正确目标形状应是：`@lookup_entry` 对 D 只剩一个函数指针（或 kind 仅保留给 4 个 U 例外）；`@lift_call_guest_sync` 对 **miss / null** 仍响亮停并点名 EA，不能因为“所有分量都是 D”就删掉这个安全诊断。`@lift_enter` 的冗余 `@lookup_entry` 查询可以去掉（目标单已列为可删），但“无 kind”不等于“无 miss 诊断”。C3/守卫要按这个修正。

**M6 · C3 的分步与 22 MiB 预算自相矛盾**

- 设计 §4.2 自己算：全 8,331 分量 D + 所有 U 旧体并存 ≈403 MB（50 MB/part），必然超 22 MiB。C3a 写“全分量 D 发射 + 仍保留旧诊断（skip=0 报告 / debug）”：若这里仍保留 U 旧体（设计 C3b 才删），它正是那个不可构建的形状。
- 要么把“全分量 D”与“删 U 旧体”放进同一个可构建的目标形状（用户允许破坏性，但不要把一个必然超 cap 的形状当可验证里程碑）；要么明确写“C3a 是**不可构建的过渡提交**，不要求生成/构建/指纹，验证只能等 C3b”。设计 §3.2 的“用户已原则接受中间态不构建”可以支撑后者，但表里不能暗示 C3a 可验证。
- 若最终 all-D（含 4 U 例外）仍 >22 MiB，按目标单要“测后再定”，不要静默放宽 cap；这是父级裁决（见 §六）。

**M7 · 计数 / 证据 / 术语修正**

- “7,132 个软根”是 `lift-gen --check` 的 **soft-roots 报告**（`on-build-aot-generated-cli.log:473`），不是 8,331 分量里的非 root 分量数；按 pin，非 root 分量 = 8,331 − 1,332 = **6,999**（精确构成含 soft + promotion，需生成器细账）。设计 §2.3/§6.1 把 7,132 当成“soft-root 分量”会与 8,331 对不上。
- 设计 §1.2 的 `out/aot/lift_table.inc` 行号/证据是 prune 前旧产物；改用当前 shape 的 `.tmp/v13-s4b/on-repro/lift_table.inc`（1332/8331）或一次当前生成。结论成立，证据路径要改。
- 51 是“当前可核到的静态/引擎值集合”，不是运行期全集；dshow 42 是静态 vtable 并集。设计在 dshow 处标了 `<待核>`，但 51 的总述应把这一 caveat 提到前面。
- `lift_table.inc` 没有 kind 字段；kind 在 `%LiftEntry` / `@lift_enter`。设计“删派发表的 kind”改为“删 `%LiftEntry` / `@lift_enter` / `@lookup_entry` 的 kind 路径（以及 `pd_old` / `uCallCallee` gate）”。

**M8 · 删 `lift_cc_<root>` 旧 wrapper 后，host dispatch 入口没有定义**

- 当前 AOT host 的 `lift_table.inc` 每行把 EA 映射到 `lift_cc_<root>`，C++ `aot_dispatch.cpp:57-68` 把 `lift_cc_<root>` 作为 `LiftFn`（旧 ABI：`i32 (X86*, mem, i32)`）调用；`genFunctionName` 就是 `lift_cc_`（`lift_gen_emit.cpp:11471`）。
- 目标单要求删“`lift_cc_<root>` 旧 wrapper”；设计 C3 也这么写，但**没有定义替换**：dispatch 表以后指向什么？AOT host 怎么把 `X86*` / canonical 变成 D 入口需要的 `(host, mem, ret_ea)`？D thunk `@g_<EA>` / `@g_<EA>_s` 与旧 `LiftFn` 签名不同。C1 必须给出新的 host-entry 形状（含 9 槽 canonical 同步发生在哪、split 跨份怎么声明）。否则 C3 的“删 `lift_cc_`”连编译入口都不存在。
- 这也是回调 EA 成为 D 入口的 host 侧配套：`callGuestSync` 走 `@lookup_entry` 可以拿到 `@g_<EA>`；但主派发环的 `lift_table.inc` 仍需新入口。

**M9 · 守卫设计要能抓住目标性质，不能只做“当前 EA 列表 fixture”**

- 设计 §5.1 的“全分量 D 守卫”方向正确，但要写成：
  - 对**每个**剩余 D 分量 root（当前 8,331 或在 C1 裁剪后的集合）断言：`le_hit_<root>` 为 D 命中 / `@g_<root>_s` 定义存在；**跨 split 的所有 part**（本轮实测 `le_hit_4B92F0` 在 part00、`@g_4B92F0_s` 在 part04）。
  - 对每个 dispatch entry 断言它指向合法入口（C1 定下的新 host-entry 形状），不再有 U 旧体 / `@lift_old_` / `pd_old`。
  - 若 M1 保留 4 U：守卫用**显式例外集**（4 函数 / 10 entry）+ 其余全部 D，而不是“无 U”一票否决。
  - `@lift_call_guest_sync` 的 miss / 非分量 EA 仍**响亮停并点名**（补一条 1 个未知 EA 的 fixture；这是诊断保留，不是新 per-EA 行为测试）。
  - 回调 EA 集合的完整性：通用“全分量 root 都 D”并不能保证 49 个 EA 每个都仍是 root。建议只加一条**结构检查**：这 49 个（或一个小的静态集合）是当前生成物的分量 root 且是 D 入口；不要为每个 EA 写行为测试。设计 §5.1 的“把 49 个放进一个 fixture roots 文件断言 le_hit”是**同义反复**（选中即 le_hit），不能验证产品目标；应改为对产品 all-D 生成物做结构检查。
- 删 `shimShellMigrated` / `--proto-dabi*` / `kTakeControlImports` 后，需要结构守卫在源码/生成物里 `rg` 归零；`RaiseException` / `RtlUnwind` 两个 `kTakeControlImports` 条目依赖仍未收口的 sync-SEH（`REQ-01M9V0ENY...`），P6 要等它，不能顺手删。

### 建议修（S）

- **建议1 · 顺序**：先做 M1/M2 的父级裁决（4 U 例外 + entry 缩表 / S4 折叠），再做 C2 覆盖投入；C0 可以作为诊断先跑，但只作“当前模型上界”。设计当前 C0→C1→C2 的顺序可保留，前提是 C1 在 C2 前真正定死 entry / U 例外。
- **建议2 · P 系列验证面**：P1–P5 的 fake-seam / pure 测试可并行；在 C3（或真正可构建的 all-D）之前，ON 下这些回调 EA 仍不是 D 入口，`callGuestSync` 会响亮停。表里 P2/P3 写 SAVE10 要加“仅 fake-seam，真实 SAVE10 等 C3”。设计已在文字里说了一部分，表里要一致。
- **建议3 · 采样 / 路由**：DDraw / mesh / winmm 无 AOT route，`sync-SEH` 仍 open；dshow 42 的 completeness；这些保留在 `<待核>`，P1/P4/P5 不得只凭编译绿宣称“走到”。
- **建议4 · host hook / SEH**：把 `host hook 2` 与 2 个 U-seh 从“普通 skip 直方图类别”提升为 M1 的显式目标条目；不要把 4 个 U 函数混在“补覆盖”里当 D 特例。
- **建议5 · `0x45F6C0`**：font 调用点仍是 S5 skip（`:201`），不是回调 EA；目标单/覆盖计划若同时要清它，要单列，不要和回调 EA 混计。
- **建议6 · C0 结果表述**：C0 应分别给“当前 soft-root 模型”和“若做 S4 折叠 / entry 缩表”的两种口径；后者可先不做，但结论里要注明前者不是最终覆盖读数。
- **建议7 · support/part 风险**：全分量 selected 时 `%g_*` 类型 / lookup switch 全进 part0（`:10341-10345`、`:12758-12792`），8,331 个类型/switch 的 support 增长要实测；即使 chunk 可 LPT，part0 自身不能超 cap。
- **建议8 · C3 的 `@lift_enter` 冗余查询**：目标单已明确“wrapper 里 `@lift_enter→@lookup_entry` 的冗余查询可删”，但 `@lookup_entry` 本身对回调/动态任务仍是查找面；不要一起删成无查找。设计应区分“冗余查询”和“查找面”。

---

## 四、关键技术 / 范围问题

### 4.1 目标范围 = 全部 8,331 分量？

- 目标单**没有**写“8,331”；它写的是无遗留 U-ABI 体、每个函数 ABI 唯一。字面推论是：任何剩下的分量都必须有 D 体（否则没有 ABI / 发不出代码），所以“只做 1,332 closure 根”**不是**目标态选择——这一点设计判断正确。
- 但“8,331”是当前 soft-root 分量模型的产物，不是目标单的固定数。若做 S4 / function-only，分量数会变；若保留 4 U，D 分量也不是“全部 8,331”。设计应把问题写成“**剩余分量模型**（当前 8,331 vs 折叠后的函数级）+ **4 U 例外**”，而不是“8,331 vs 1,332”。1,332 选项在任何目标态下都不可行。

### 4.2 soft-root / 函数边界 / 多入口

- unsplit 需求单明确“本次不做严格 function-only / 软根折叠”（`REQ-01M9TDEF...:29`，`:40-42` 未做），同时 `:59` 记账“软根 7,132；pin funcs 8,331”。所以当前 8,331 仍切着 guest 函数；全 D 只是把既有切分从 U+soft 变成 D，**不新增切分，但把切分保留为 D 分量**。
- 与“不切碎”的最终意图是否兼容，取决于父级是否接受“本次先全 D、S4 另单”的 deferred debt。如果最终必须 function-only，则先在 S4 折叠后再做 D 能避免“先全 D 后折叠”的大返工；但 S4 本身需要新的 entry-only / 多入口规则，且回调 EA 可能需要改 closure。设计 §6.1 第 3 项已把这个裁决点列出，但建议明确推荐“先定 component 模型，再投 C2”。
- **多入口**：当前 D wrapper 并不是“只 root entry”就能覆盖整个分量；它靠 `pd_old → U 体` 承接非 root entry。删 U 体 = 删这条承接；设计已说不能装作不存在。当前 25,830 非 root / 5,311 多 entry 量化后，这个缺口是硬阻塞，不是“设计 C1 可以事后补”的小点。

### 4.3 目标单一致性

- 设计把“D 唯一 / 无 U 体 / 无 kind”当成既定目标态，但：
  1. ABI 设计 §5.7 的 4 U 函数是“目标形状”的一部分；全部变 D 需要新的 SEH/coroutine D 设计。
  2. 目标单后裁要求保留 kind / `lift_entry_miss` / `lift_proto_sync_not_dabi` 诊断；完全删 kind 与它冲突。
  3. 目标单没有把 entry 缩表列为前提；删 U 体却以它为硬前置。
- 这三条需要父级裁决或改需求单；不能靠设计单单方面“按目标态”解释掉。建议在目标单追加一段“U 例外 / entry 缩表 / 诊断保留”的明确目标形状。

### 4.4 x87 / S5 / div / split

- x87（当前 root skip 170）、S5 call site（104）、div/idiv（31）、D-D canonical（12）等是**能力覆盖**问题，不是首个实现步骤的阻塞；全分量直方图出来后才知道量级。x87 是最大技术块；S5 全槽清单里包含 10 个 `kTakeControlImports`（回调/SEH 生产者），与 P1–P5 / sync-SEH 耦合，不能只改生成器。
- split：当前余量 1.69 MB；全 D + U 并存不可构建（设计已估）；最终 all-D（含例外）必须生成后 `--verify-split`；若超 22 MiB，父级裁决 split / cap，不要静默放宽。`support` 集中在 part0 是新增风险（见 建议7）。

### 4.5 回调 EA 的“全集”可靠性

- 51 个是当前引擎值 / 静态值；真正的回调 EA 是运行期参数或 vtable 槽。Route C 的好处是：**只要运行时回调 EA 是分量 root，就自动是 D 入口**，不依赖维护 49 个列表；这比 A/B 的显式列表更稳健。但**不是**任意 EA 都保证成为 D 入口：非 root entry / 非分量 EA 仍会 miss，`callGuestSync` 仍必须响亮停。设计应把“回调 EA 全 D”与“任意运行期 EA 都 D”区分开。

---

## 五、下一单元建议

### 5.1 正确第一单元（在 C1 实现前）

**T0 · 全分量 D 诊断探针（probe-only，不是产品选择）**

1. 复用 `--proto-dabi-skip-unsupported` 里已有的 per-root `probe_mode` 循环（`lift_gen_emit.cpp:11747-11804`），加一个“只分类、不主发射”的诊断出口；直接遍历生成器当前的 `components`（1,332 roots / 8,331 components），不从 `out` 旧产物取 root 列表。
2. 输出：
   - 全分量（或“全分量减去 4 U 例外”）D body skip 直方图；
   - 51 个回调 EA 逐 EA 的 skip 原因 / 是否 D（不在选择集的没有 skip 行，要单独报“未选中/未测”）；
   - **entry 指标**：总 entry、非 root entry、多 entry 分量；列出 `41389A` / `513B90` / `4BA6B0` / `4BA890` 的 entry 数；
   - 如果决定保留 4 U：报这 4 个的 D eligibility 与 entry 数。
3. 不写 400 MB split=1、不接 CMake、不改 closure、不构建；⛔ 不要把它做成产品 `--proto-dabi*` 选择文件。
4. 判据：能复现当前 329 条 skip（在 1,332 根选择下）作为控制组；全分量直方图 + entry 统计落盘到 `.tmp`；证明探针不产生产品产物。

> 这相当于把设计 C0 的“测量”拆出一个可实现的诊断模式；设计 §4.3 也提到“给生成器加只探测不发射的诊断模式”，应升级为**第一单元**，而不是 C0 的备选。

### 5.2 第一单元之后（顺序建议）

1. **父级裁决（见 §六）**：4 U 例外 / entry 缩表 / S4 折叠 / 诊断保留。至少先定 4 U 与 entry 缩表，否则 C1 无法定稿。
2. **C1**：新 host-entry 形状（替代 `lift_cc_`）、dispatch 表保留哪些 entry、非 root entry 去向、真动态 entry 的 root / entry-only、U 例外；参考 ABI 设计 §5.6/5.7 + P3 entry 缩表。
3. **C2 覆盖**：x87 → S5/全槽 → div/D-D → 小类；每类按生成期能力 + skip 计数 + 生成守卫；**此时仍不可用 ON boot/SAVE 全绿当判据**（U 体未删 / all-D 不可构建），只能生成期测量 + 单元测试。
4. **C3**：把“全分量 D + 删 U 旧体 + 删选择/kind（按例外）”做成可构建目标形状（或明确不可构建过渡提交）；实测 `--verify-split`、boot-240 / SAVE10 指纹；具名 route（DDraw/mesh/winmm 需先补）在 P 完成后验证。
5. **P1–P5** 与 C2 并行做 fake-seam / pure 测试；真实 AOT 验证等 C3；P6 清理等 P1–P5 + sync-SEH + C3。

### 5.3 必须测的数

- 全分量 D 的 skip 直方图（当前模型 / 若含 4 U 例外两种口径），与当前 329 条的差异；
- 49 个回调 EA 逐 EA 的 D 结果；`le_hit` / `@g_*_s` 跨 part 的存在；
- 非 root entry / 多 entry 分量数，以及 C1 后计划保留的 entry 集；
- 4 U 函数的 D eligibility / entry 数（`41389A` 5、`513B90` 3、`4BA6B0` 17、`4BA890` 143 当前）；
- 最终 all-D（含例外）的 IR bytes、support 大小、`--verify-split` max-part；与 22 MiB 比较；
- C3 后的 boot-240 / SAVE10：`exit` / `stop @` / frames / arena / table misses / `sync-call(-stop)`；P 的 route 计数。

---

## 六、风险 / `<待核>` / 父级裁决

### 6.1 风险

1. **目标模型/例外未定导致 C2 返工**：先按 8,331 全 D 投 x87/S5，之后若 S4 折叠或保留 4 U，覆盖集合、分量边界、entry 基线都变。
2. **entry 缩表是未登记的大工程**：34,161 → ~5,506；当前 v13 目标单未列；不完成就无法删 U 体。
3. **4 个 U 函数**（2 hook + 2 SEH）若被当成“普通 skip 补齐”，可能撞“多入口 D 体 / 不切碎”裁决；若保留 U，又和目标单“无 kind”矛盾。
4. **C0 探针的性能/磁盘**：不做 probe-only 会产生 ~400 MB split=1；全分量 fixed point 每轮全量 `FnEmit::run()`，时间和内存可能很大。
5. **最终 all-D 超 22 MiB**：support 全在 part0 + 8,331 类型/lookup；需要实测，不能先承诺。
6. **P 系列无路由**：DDraw / mesh / winmm 没有 AOT route；只能 fake-seam，不能宣称“真实走到”。
7. **sync-SEH 依赖**：`REQ-01M9V0ENY...` 仍 open；P3/P5 及 `kTakeControlImports` 的 `RaiseException`/`RtlUnwind` 清理要等它。
8. **未知回调 EA**：运行期参数可能取到 51 之外的 EA；Route C 只保证“是分量 root”的 EA；未知/非 root 仍要响亮停。
9. **旧 out 证据**：若不重新生成，C0 / 守卫的根集和行号会错；`out` 现在还是 3,376 根/10,510 分量。
10. **dev 并发**：dev 的 sync-SEH 改动可能撞 `tests/sync_call.cpp` / `aot/seh_boundary.*` / `lift_abi.*` / `aot_run.cpp` 等；实施前要收口/错开。

### 6.2 `<待核>`

- dshow 42 是否运行期全集；各 vtable 是否还有其他实例槽。
- 49 个 EA 在 U1/U2 后逐个的 skip 原因（本设计只有静态预期）。
- 4 个 U 函数是否仍是目标形状的 4 U / 10 entry；若否，SEH/coroutine D 的设计。
- 若做 S4：软根折叠后的分量数、回调 EA 是否仍 root、entry-only 规则。
- 最终 all-D（含例外）IR / max-part；`support` part0 体积。
- 非 root entry 的退役清单与可进入性；哪些 entry 必须保留为外部入口。
- DDraw / mesh / winmm 的真实 route 与触发计数；sync-SEH 收口时间。
- `0x43BEA0` 等“若选中可过”的静态预期（`43BEA0` tail 到 `43AFE0`；`4D5E40` call `4D4200`）需探针确认。

### 6.3 父级裁决点（按优先级）

1. **目标形状的 U 例外**：是否保留 ABI 设计 §5.7 的 **4 个 U 函数 / 10 entry**（2 U-hook + 2 U-seh，`41389A`/`513B90`）？  
   - 保留：修订目标单“D 唯一 / 无 kind”为“除这 4 个 U 函数外”；C3/守卫按例外表；用户回调裁决仍满足。**推荐先考虑这条**（改动面最小，且不动 SEH 协程）。
   - 不保留：需要新增“SEH/coroutine 的 D 化 + entry 缩表”设计，并且必须处理“多入口 D 体 / 不切碎”冲突。
2. **entry 缩表是否纳入本任务**：若纳入，把 ABI 设计 P3 的 34,161 → ~5,506 作为 C3 硬前置并写入目标单/需求；若不纳入，则“删 U 体”不成立，只能把目标降级为“U 例外 / 多 entry 分量继续 U、其余 D”，并明说这与“无 U 体 / 无 kind”冲突。
3. **S4 软根折叠 / function-only 是否现在做**：若做，C1 需处理回调 EA 作为 root/entry-only，并改 closure/`closure_imm32`；若不做的，把当前 8,331 分量保留为 D 分量的 deferred debt 明确记账。
4. **诊断保留**：确认目标单后裁的 `@lookup_entry.kind` / `lift_entry_miss` / `lift_proto_sync_not_dabi` 诊断是否在目标态保留（建议：D 的 miss / 未知 EA 仍响亮停；kind 只给 4 U 例外）。
5. **split / cap**：若最终 all-D（含例外）实测 >22 MiB，是否调 split 或 cap（按目标单“测后再定”，不要静默放宽）。
6. **P 单元与 route**：DDraw / mesh / winmm 的 route 由谁补；sync-SEH 是否阻塞 P3/P5；dev 并发改动如何错开/收口。
7. **C0 探针模式**：确认“只探测不发射”诊断模式可作为第一单元落地并保留/后续删除（目标单标题允许诊断脚手架）；它不得成为产品选择。

---

### 附：本轮关键复核命令 / 产物（只读）

- 当前 shape 表（1,332 roots / 8,331 components）：`.tmp/v13-s4b/on-repro/lift_table.inc`、`lift_pin.h`；按 `LIFT_AOT_ENTRY(0x<EA>u, lift_cc_<root>)` 统计 entries / 非 root / 多 entry。
- 当前 ON IR：`.tmp/v13-u1/on-aot/lift_aot.part00.ll`（`le_hit_*`、`@g_*_s` 跨 part 计数；`@g_4B92F0_s` 在 part04）。
- 当前日志：`docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log:141,201,473`；`on-boot240.log:47`。
- 旧 out（stale）：`apps/emulator-lift/out/aot/lift_pin.h:12-14`（3376/35345/10510）。
- 目标 / ABI 依据：`data/requirements/01M9TJX...:11-17,37-39,54-58`；`aot-function-abi-design.md:2198-2201`；`REQ-01M9TDEF...:29,40-42,59`。
