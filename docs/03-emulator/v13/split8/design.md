# split=8 全闭包设计分析（REQ-01M9SCS8AKZ550C33N1R0FNG90）

- 日期：2026-12-15（只读分析；未改产品代码、未构建、未跑测试、未 kill 进程）
- 分析树：`E:\Projects\amayui-re-dev`（代码与现成 ON split=1 生成物；C1 的 `lift_iat.h` 改动未提交）+ `E:\Projects\amayui-re`（需求单/真相件）
- 输入实物：`apps/emulator-lift/out/aot/lift_aot.ll`，**162,158,545 B**，mtime 2026-12-15 01:00:53，ON/`--proto-dabi-file roots-1332.txt`/split=1，C1 后（42 个 shim 壳）。
- 代码行号若未特别说明均指 dev 树（该树相对 main 仅 `lift_iat.h` 有 C1 变化，发射器/生成器行号与 main 相同）。

## §1 结论（TL;DR）

1. **空桶仍会出现（在当前算法下，1,332 根 + ON + split=8 必现）**：
   `emitModuleSplit` 的分桶把 **`ir_target.proto_dabi_eas`（请求集，1,332 个 EA）全部钉进 part0**，不是只钉实际 `specialized` 的 807 个（`lift_gen_emit.cpp:12628-12636` 用原始 `ir_target`，而 support 发射用 `eff_proto`，见 `:11691-11749`）。
   以现成 split=1 产物按当前分桶算法只读模拟：`total(chunk)=162,152,645 B`、`target=ceil(T/8)=20,269,081 B` ⇒ **part0=83,152,636 B / 2,362 个分量；part1..4 各约 20.2 MB；part5/6/7 为空**（与 3,376 根旧现场的空桶 5/6/7 同型）。即使只钉实际选中的 807 个，part0 仍 = 51,355,643 B、**part7 为空**。
   最小修法：空份清单写 `-`（首末根两列），`verifyAotSplit` **只在 `functions==0` 时接受 `-`**，其它判据不变；`tests/cmake/lift_aot_split.cmake` 同步该字段校验。manifest 的 `split=... functions=... bytes=... max-bytes=...` 汇总与每份 `sha256/bytes/functions` 字段**格式不变**（空份仍是纯 prologue 的字节数/sha，`functions=0`）。
   3,376 根时“manifest 只 1 字节 `#`”是崩溃前 `ofstream` 缓冲未 flush、`hostFault` 走 `_Exit(4)`（`src/core/memory.h:206-210`）造成的未完成写；修掉崩溃即不再出现，**本轮不需要查**（见 §2.3）。
2. **散开选中 D 分量**：必须去掉“全部 part0”的钉法，改走 **declare 路线**（不要求 `@g_<EA>_s` 与调用点同份）。把 support 拆成 **每份最小 header（类型/declare）** + **全局只定义一次的 support definitions**；除此之外还缺一类此前没被 declare 扫描覆盖的跨份引用：**`@lift_old_<EA>`**（U/旧体 → D root 的 `uCallCallee`，`lift_gen_emit.cpp:4616-4634,6186-6190,5284-5289`），以及 `@g_<EA>` thunk 地址引用（`@lookup_entry`，`:10336-10351`）、`@g_<EA>_s`（D→D/尾转，`:5430-5431,5593-5594`）、`@lift_enter`（所有 selected wrapper，`:10938`）、shim 壳（`:5885`）。逐条见 §3。
   - `@shim_p0_*` 当前是 `define internal`（`:10690`）；split>1 时改为**外部定义一次**（在 support definitions 份），其它份 `declare`；split=1/OFF 可保持原字节。
   - **OFF 档 split=8 不改**：无 `--proto-dabi` 选中时走原分桶分支、不发任何 support 类型/声明；shim 壳在 OFF 也根本不发（FnEmit::run 的 `dabi_` 分支才调用 `emitProtoSupport`，`:11182-11249`）。新逻辑必须按“实际有 D 分量”分支，不改 OFF 的字节。
3. **20 MiB 上界**：以现成产物实测/模拟，`kMaxPartBytes = 20,971,520`（20 MiB，`lift_gen.cpp:3865`）下，**当前目标 1,332 根 + ON + split=8 在最小 header + 声明 + LPT 均衡后可以放下**：
   - 单文件总 162,158,545 B；prologue=5,900 B；support chunk=223,805 B；chunk 合计 162,152,645 B；最大单 chunk=2,814,071 B；组件数 8,331（= `LIFT_AOT_PIN_FUNCTIONS`），实际 specialized=807。
   - 理想均分 20,269,818 B；模拟的“support 块钉在 part0 + 其余按 chunk 大小 LPT 分桶 + 每份最小 header/declare”**最大份约 20.34 MB（20,338,420 B）**；按更保守的独立 support 项模型约 **20.41 MB（20,413,257 B）**；**均 < 20,971,520 B，余量约 0.56–0.63 MB（2.7%–3.0%）**。前提：非 support 份**不得**把 807 个 `%g_*_in/_out` 全量重复（每份全量会多约 0.8 MB 而超界）；只发该份文本引用到的 hex 类型。
   - 结论：**本目标不需要改 20 MiB 上界、不需要改 SPLIT=8**。若实现后实测超界，改动上界或 SPLIT 属**需父级/用户裁决**（代价见 §4.3）。
4. **验证/守卫**：无新增 CTest 必要。必须改 `--verify-split` 的 `-` 接受条件（与 `tests/cmake/lift_aot_split.cmake` 同步）；`lift-aot-split-manifest`（CMakeLists:172-173）、`lift-aot-ir-target-attrs`（:188-191）、`lift-aot-ir-verify`（opt，:1933）以及 clang 编译会分别守住清单形状、属性、每份 IR 合法性/缺 declare。不要加新 mutation 条目（缺 declare/重复定义是构建期响亮红，不满足 §10 三问的“静默”）。
5. **提交切分**：① 空桶 `-` + verify-split/cmake 脚本（可独立先落，只修崩溃不修 20 MB）；② support 拆 header/definitions + 全部跨份 declare + 去掉钉桶/改 ON 分桶 + shim 壳外部化（必须同一提交；若强行拆，declare/header 必须先于散桶）；③ 上界/SPLIT 裁决：**本轮不需要**，若未来需要单独裁决提交。
6. 风险：20 MiB 余量只有约 0.56–0.63 MB，任何“每份全量类型/support 重复/多份 prologue 之外的意外声明”都会顶穿上界；必须用实际 `--verify-split` 的 `max-part` 读数验收，不能用估算当结论。

## §2 现状机制 / 失败点

### 2.1 生成路径与 support 发射

- `emitModule` 与 `emitModuleSplit` 都只经 `emitBodies`（唯一 body 入口，`lift_gen_emit.cpp:11603-11869`；红线注释见 `:11603-11607`）。
- `emitBodies` 对每个 component：
  - `selected = proto_target.proto_dabi_eas.count(comp.root) != 0`（`:11761`）；`proto_target` 是经过 `--proto-dabi-skip-unsupported` 不动点剔除后的 `eff_proto`（`:11691-11749`）。
  - `closure_comp = proto_dabi_closure && selected`成立时先发旧 ABI body `@lift_old_<root>`（`old_emit`，`emit_support=false`，`:11764-11782`）。
  - `emit_support_here = selected ? !proto_support_emitted : true`（`:11783`），`emit` 用这个值构造；`if (selected) proto_support_emitted = true`（`:11791`）。
  - `one = oldone + "\n" + one`，`proto_support_emitted = true`（`:11792-11795`）。因此 support 文本只出现在**第一个被选中分量**的 chunk 里。
- `FnEmit::run()` 的 `if (dabi_)` 分支才调用 `emitProtoSupport()`（`:11182-11258`，具体 `:11249`）；`emitProtoSupport` 自己又在 `!emit_proto_support_` 时早退（`:10299`）。
- OFF 档（无 `--proto-dabi` 选中）：所有 `selected==false` ⇒ `emit_support_here` 恒 true，但 `FnEmit` 的 `dabi_` 恒 false（构造 `:2126`），走 `else` 分支，**从不调用 `emitProtoSupport`**；`proto_support_emitted` 不置位也没有任何 support 文本。于是 OFF split=8 只有每份相同的 prologue（含 prologue 里的 declare），**不会出现重复定义**。这一点已核对源码（`FnEmit` 构造 `:2118-2160`，`run` 的 `dabi_` 分支 `:11182-11259`）。
- `emitModuleSplit` 在 `emitBodies` 之后才分桶（`:12617-12648`），但 support 文本已经在 chunk 字符串里；分桶只看 chunk 字节数。

### 2.2 分桶与空桶（现状）

当前分桶（`lift_gen_emit.cpp:12617-12648`）：

```cpp
// 先钉：对 order 里每个 component，若 ir_target.proto_dabi_eas.count(root) != 0
buckets[0].push_back(idx); placed[idx]=true;            // 注意：用原始请求集，不是 eff_proto
// 再贪心 next-fit 未钉分量：acc+sz > target 且未到最后桶 ⇒ ++bi, acc=0
```

- `target = ceil(Σ chunk bytes / split)`；这里 `Σ chunk bytes` 不含 prologue，因为 prologue 是每份最后统一加的（`:12649-12710`）。
- 当前 ON 请求集 `roots-1332.txt` 有 1,332 个 EA，`emitModuleSplit` 收到的 `ir_target.proto_dabi_eas` 就是这 1,332 个（`lift_gen.cpp:4496-4497` 设置，`emitModuleSplit` 调用 `lift_gen.cpp:5166-5168`），所以 **part0 还包含 525 个被 skip 的普通分量**（它们最终无 `@g_`/`@lift_old_`，但还是被钉进 part0）。这也是为什么现成产物实际 specialized=807，而当前分桶模拟 part0 却是 83.15 MB。
- 只读模拟（用现成 `lift_aot.ll` 按 chunk 边界按字节切，不依赖文本行号）：
  - 请求集钉 1,332 个：`part0 = 83,152,636 B` / 2,362 个分量；part1=20,263,792（850）、part2=20,256,680（740）、part3=20,266,608（607）、part4=18,212,929（3,772）、**part5/6/7 = 0**。
  - 若只钉实际 807 个：`part0 = 51,355,643 B` / 1,857 个分量；part1..6 约 20 MB，part6=10,750,427（3,026）、**part7 = 0**。
  - 结论：**空桶不是假想**。只要 part0 被钉的字节 `S > T/8`（这里请求集路径 S≈62.88 MB，实际 807 路径 S≈31.28 MB，均 > 20.27 MB），尾部桶就必空；先修 `front()` 不修钉桶，`--verify-split` 仍会红在 part0 的 20 MiB 判据。
- 空桶行写出位置：`lift_gen.cpp:5289-5296` 的 `part_roots[i].front()/back()` 裸解引用（`part_roots[i].empty()` 无守卫）。
- 旧需求单里的 `part00=109,473,143 B`（3,376 根/1,942 specialized 的那次）与本次 1,332 根/807 specialized 的 83.15 MB 是不同输入；两者空桶都是 5/6/7 的同型结果。

### 2.3 manifest 写出与“只 1 字节 `#`”

- 写出流程 `lift_gen.cpp:5275-5304`：先写 3 行 `#` 注释，再循环 `part` 行，再写汇总行；`std::ofstream` 在循环前没有 `flush()`，也没有临时文件 + rename。
- 旧现场在循环第一行 `part_roots[i].front()` 解引用空 vector ⇒ `hostFault`；`hostFault` 用 `_Exit(4)`（`src/core/memory.h:206-210`），绕过 `ofstream` 析构/flush，所以只留下缓冲区里已经落盘的前缀（观测为 1 字节 `#`）。这是**异常退出下的流缓冲残片**，不是 split 行格式或 sha/bytes 逻辑的 bug；它无法区分空桶位置，旧现场才需要靠 part 产物逐字节相同反推。
- 修掉空桶崩溃后，正常返回会走 `file.close()`（`:5300`），manifest 完整写出；**本轮不必追 1 字节机制**。若要防未来异常退出留下半截清单，可选在写 header 后 `flush()`（正常产物字节不变），或写临时文件再 rename；均不是本轮必需项。

### 2.4 `emitProtoSupport` 具体发什么（实测/源码）

`emitProtoSupport()` 在 `lift_gen_emit.cpp:10298-10380`：

| 类别 | 源码位置 | 内容 | 现成 ON split=1 产物中字节数（对应行 409-5197） |
|---|---|---|---:|
| 命名类型 | `:10302-10313` | `%GuestRet = type { i32, i32 }`、`%LiftEntry = type { i32, ptr }`；closure 时对每个 `proto_dabi_eas` 发 `%g_<hx>_in`（9×i32）与 `%g_<hx>_out`（11×i32） | `%g_*` 类型 1,614 行 / **118,629 B**（in 行 68 B、out 行 79 B/hex，一对 147 B）；另两行 242 B 中的一部分 |
| runtime declares（12） | `:10314-10334` | `@lift_tick_host`、`@lift_proto_host`、`@lift_proto_d2d`、`@lift_proto_d2d_ok`、`@lift_proto_handoff`、`@lift_proto_stop`、`@lift_proto_in_stub_page`、`@lift_proto_shim_stub`、`@lift_proto_step`、`@lift_proto_rep_bulk`、`@lift_proto_fault_commit`、`@lift_entry_miss` | 全部 declare 共 16 行 / **742 B**（见下） |
| `@lookup_entry` | `:10336-10351` | `define %LiftEntry @lookup_entry(i32)`；switch 807 个 selected root，每个命中 `ret %LiftEntry { i32 0, ptr @g_<hx> }`，miss `{i32 -1, ptr null}` | `@lookup_entry` + `@lift_enter` + sync/present 的 definitions 合计 2,814 行 / **92,723 B** |
| `@lift_enter` | `:10354-10375` | `define %GuestRet @lift_enter(ptr, ptr, i32, i32)`；调 `@lookup_entry`，kind 0 调 thunk，kind 1/其它走 `@lift_entry_miss` | 同上 |
| `%GuestOut` + sync | `:10407-10653` | `%GuestOut = type { i32×11, i64, <2 x i64> }`；`declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)`、`@lift_proto_sync_not_dabi`、`@lift_proto_sync_lost`；`define %GuestOut @lift_call_guest_sync(...)`；`define i32 @lift_call_guest_sync_present()` | 见上/下 |
| `%ShimOut` + 壳 | `:10669-10705` | `%ShimOut = type {...}`；`declare void @lift_proto_shim_shell(ptr, i32, i32, i32, ptr)`；对 `structure.shim_shell_slots` 每个槽 `define internal %ShimOut @shim_p0_<slot>(ptr, ptr, i32)`（C1 后 42 个） | **11,468 B**（340 行） |
| 其它 | — | 4 个非 `%g_` 类型行 242 B + 16 个 declare 行 742 B + 1 个空行 1 B | 243 + 742 + 1 |

合计 support chunk = **223,805 B**（`%g_` 类型 118,629 + shell 11,468 + definitions 92,723 + 其它 985）。这 223,805 B 以 chunk 前缀形式附在第一个 selected component（`401000`）的 old body 之后、specialized body 之前（现成 `.ll` 行 409-5197）。

`FnEmit` 的 `emit_proto_support_` 字段在构造时来自 `emit_support`（`:2119`），`emitProtoSupport` 只由 `dabi_` 分支调用；`old_body_` 强制 `dabi_=false`（`:2126`），所以 old body 自身不发 support。

## §3 跨份引用面与 support 方案

### 3.1 完整枚举：跨份引用面（逐条给方案）

| 引用/符号 | 定义在哪（现状） | 被谁引用 | 散开后的方案 |
|---|---|---|---|
| `%GuestRet` | support chunk `:10302` | `@lookup_entry`/`@lift_enter`/`@g_<EA>` thunk/`@lift_cc_<root>` wrapper（`:10833,10938-10942`） | 每个含实际 D 分量的份都要本地定义（同一 module 只能定义一次）；最小 header 发。**不要**把 `%g_*` 全量重复，只发该份用到的 hex。 |
| `%LiftEntry` | support `:10303` | `@lookup_entry`/`@lift_enter`/`@lift_call_guest_sync` | 只在 support definitions 份需要；其它份不引用可不发（为简化可每份 header 发，仅 30 B）。 |
| `%GuestOut` | support `:10409-10413`（sync 函数内） | `@lift_call_guest` 返回类型（`emitProtoCallGuest` `:5985`、`emitProtoTailTransferUref` `:5482`）；sync 定义 | 每个含 D→U 站点或有 sync 定义的份都要本地定义；每份 header 可发（~55 B）。 |
| `%ShimOut` | support `:10674-10677` | `@shim_p0_*` 调用点（`emitProtoCallShell` `:5885`、`:5899`）；shim 壳定义 | 每个有 shim 站点或壳定义的份本地定义；每份 header 发。 |
| `%g_<hx>_in/_out` | support `:10306-10312`（closure 全量 807 个） | 各 D 分量自身签名/返回值（`finalizeProtoV1` `:11058`）；D→D/尾转的 callee 类型（`:5424,5430-5431,5588,5593-5594`） | **按份按引用集合发**（扫描该份 body 的 `%g_<hx>_in/_out` 记号）；support definitions 份也只需 `%GuestRet/%LiftEntry/%GuestOut/%ShimOut`（若将 support 定义独立；若保留现 support 全量类型则 support 份已有全量）。 |
| `@lookup_entry` | support defs，外部 `define` | 只被 `@lift_enter`（同份）与 `@lift_call_guest_sync`（同份）调用；C++ 运行期不经它直接调用（`lift_abi.cpp:1473` 注释说 C++ 拿不到表） | **全局只定义一次**（放 support definitions 份，建议 part0）；其它份不需要 declare（无引用）。 |
| `@lift_enter` | support defs，外部 `define` | 所有 selected 分量的 wrapper（`:10938`） | definitions 份 define 一次；**其它含 selected 分量的份 `declare %GuestRet @lift_enter(ptr, ptr, i32, i32)`**。 |
| `@lift_call_guest_sync` / `@lift_call_guest_sync_present` | support defs，外部强符号 `:10420,10649` | 只有 C++ 链接期（`lift_abi.cpp:1502-1503,1639`；`run_app.cpp:448-456`） | 全局只定义一次（support definitions 份）；IR 其它份无引用，不需 declare；链接期 C++ 符号自然解析。 |
| `@lift_entry_miss`、`@lift_proto_*`、`@lift_call_guest`、`@lift_tick_host` 等 16 个 runtime declare | 仅 declare（support `:10314-10334,10416-10419,10682`；实现是 C++/runtime） | 各 D body / wrapper / support 函数 | **每份 header 发同一份 declare**（重复 declare 不同 module 合法）；不产生 define 重复。 |
| `@shim_p0_<slot>`（42 个） | support `:10690`，现有 `internal` | D body 的 shim 调用点（`emitProtoCallShell` `:5885`） | **改为外部 linkage**（split>1 档；split=1 保持 `internal` 以保持单文件字节）并在 support definitions 份 **define 恰好一次**；其它含调用点的份 `declare %ShimOut @shim_p0_<slot>(ptr, ptr, i32)`。原因：`internal` 不能跨 module 使用；且 `--verify-split` 的 `seen` 虽只检查 `lift_cc_*`，但重复 `define` 也会在链接期红，单文件 define 集合要求“每个名字一次”。 |
| `@g_<EA>_s` | 每个 selected component 的 specialized body（`finalizeProtoV1` `:11058`），外部 define | 同 component 的 thunk（`:10862`，同 chunk）；其它 D 分量的 D→D call / D-root tail transfer（`:5430-5431,5593-5594`） | 同份/跨份统一：调用点所在份若本份未定义，**`declare %g_<hx>_out @g_<hx>_s(ptr, ptr, i32, %g_<hx>_in)`**；签名必须与定义逐字一致（含 `%g_<hx>_in` 参数）。**删除现有同份断言**（原 `:12677-12699` 强制 `@g_<hx>_s` 必须在同份；declare 路线下改为“定义一次 + 其它份 declare”）。 |
| `@g_<EA>` thunk | 每个 selected component（`emitProtoThunk` `:10833`），外部 define | **仅** support 的 `@lookup_entry` 以地址常量 `ptr @g_<hx>` 引用（`:10347`）；D body 不直接调用 thunk | support definitions 份对“不在本份定义”的所有 selected root 发 **`declare %GuestRet @g_<hx>(ptr, ptr, i32)`**（地址被取用也需声明；这是原 declare 扫描没覆盖的一类，文本里没有 `(` 紧跟）。本份已定义的 thunk 无需 declare（定义在同 module 前/后都可，现有产物就靠后定义）。 |
| `@lift_old_<EA>` | 每个 selected D 分量的 U 体（closure 时 `emitBodies` `:11764-11782`），外部 define | ① 同 component 的 `lift_cc_` wrapper（`:10909`）；② **U/旧体 → D root 的 in-frame call / tail call**：`uCallCallee`（`:4616-4634`，`!dabi_ && d_root` 改名为 `lift_old_<owner>`）、`emitCall` 的静态 host-call 分支（`:6186-6190`）、`emitTailCallTo`（`:5284-5289`）。U 分量在别的 part 时就是跨份引用 | 与 `@lift_cc_` 同法：扫描每份 body 的 `@lift_old_<hx>(` 引用，非本份定义 ⇒ **`declare i32 @lift_old_<hx>(ptr, ptr, i32)`**。**这是当前 split 声明扫描完全没有的一项**（现只扫 `@lift_cc_`，`:12667-12675`），模拟中每份约有 118–167 个跨份 `lift_old` 引用。 |
| `@lift_cc_<root>` | 每个 component 的旧 ABI wrapper | 派发/Trampoline 运行期、D→U helper 的 `ptr @lift_cc_<owner>`（`:5482,5985`）、U 旧体的 host call（`:6189`） | **保留现有扫描并扩签名**：`declare i32 @lift_cc_<root>(ptr, ptr, i32)`（`:12662-12705` 已做；确认把 `ptr @lift_cc_` 的地址引用也扫进去，当前是按子串扫 `@lift_cc_`，已覆盖）。 |
| `%cpu`/`%mem` 等 D 体内值 | 函数参数，不跨份 | — | 无需处理。 |
| `@llvm.*` intrinsic | prologue 每份声明 | 各 D/U body | prologue 已每份重复 declare，无跨份问题。 |
| `@lift_plugin_opcode_init`、`@lift_shim_import`/`@lift_shim_reg`、`@lift_dyn`、`@lift_x87_sem` 等 prologue declare | prologue（每份） | U 体 | 现状每份相同 prologue，无跨份新面；不改。 |

**核心结论**：不能只加 `@g_<EA>_s` 的 declare；至少还要加 `@lift_old_`、`@g_<EA>`（地址引用）、`@lift_enter`、`@shim_p0_*` 的 declare，并处理 `@shim_p0_*` 的 internal→external。若漏任意一项，`clang -c`/`opt verify` 会报未解析符号（响亮），不是运行期静默。

### 3.2 support 的推荐形态：header（每份） + definitions（一次）

为了同时满足“support 只发一份定义”与“每份 module 自足”，建议把 `emitProtoSupport` 的文本**拆成两段**，但仍共享同一组字符串/常量避免漂移：

1. **`support definitions`（全局一次，放 part0）**：
   - `@lookup_entry`（`%LiftEntry` 返回）
   - `@lift_enter`（`%GuestRet` 返回）
   - `@lift_call_guest_sync` + `@lift_call_guest_sync_present`
   - 42 个 `@shim_p0_<slot>`（split>1 时外部 linkage；split=1 保持 `internal`）
   - 这些定义自身不重复发类型/运行期 declare（由 header 提供）；或者保留现有 emitProtoSupport 文本作为 definitions 段（包含它自己的类型/declare），但那时 part0 的 header 不得重复同名命名类型/声明——两种实现都可，关键是**同 module 不重复定义同一命名类型**。
2. **`support header`（每个“含实际 D 分量或引用 D 符号”的份，放在 prologue 之后、body 之前）**：
   - 4 个命名类型（`%GuestRet`/`%LiftEntry`/`%GuestOut`/`%ShimOut`）——若 definitions 段已含某命名类型且同份，则本份 header 不重复该类型。
   - **该份 body 实际引用到的** `%g_<hx>_in` / `%g_<hx>_out`（扫描 `%g_<hx>_(in|out)` 记号，另并入 `@g_<hx>_s` 引用的 hex 以保签名完整）。**禁止**无差别发全部 807 个：那会让每份多约 118.6 KB，8 份约 +830 KB，直接顶穿 20 MiB。
   - 16 条 runtime declare（`@lift_tick_host` … `@lift_proto_shim_shell`）。
   - 若本份不是 definitions 份且含 selected wrapper：`declare %GuestRet @lift_enter(ptr, ptr, i32, i32)`。
   - 该份引用的 `@shim_p0_<slot>` 的 declare（若本份不是 definitions 份；definitions 份有定义）。
   - 跨份 generated 符号的 declare（见 §3.1）：`@lift_cc_`、`@lift_old_`、`@g_<hx>_s`、`@g_<hx>`；每条按“本份定义的符号集合”过滤，避免与同份定义重复。
3. **实现落点（最小可靠）**：
   - 在 `emitBodies` 增加 split 模式的输出/开关：split>1 且实际有 D 分量时，组件 chunk 不再内嵌 support；改由 `emitModuleSplit` 在组装时插入 `support definitions`（part0）与每份 header/declare。split=1/OFF 仍走现有 `emitProtoSupport` 路径，**逐字节保持不变**（可选：split 模式给 `GenIrTarget`/FnEmit 加一个 `split_mode` 位，仅影响 shim 壳 `internal` 与 support 外置；该位不得进入 prologue 输出）。
   - 若能接受极小重构，更干净的是把 `emitProtoSupport` 拆成 `supportHeader(hexSet, isDefPart)` 与 `supportDefinitions()` 两个自由函数/成员，共用类型与 declare 文本模板；这样不存在“类型在 chunk 中间、declare 在前”的 LLVM 顺序风险。
   - **不建议**保留 support 全量 807 个类型并只做 declare（会增加每份/单份 118 KB 且限制分桶）；也不建议把 `@g_<hx>_s` 约束保持为同份（那会要求整个 D→D 强连通图放同一桶，807 个 root 的图很可能是大块，无法满足 20 MiB 均衡）。

### 3.3 `emit_support_here` 在 OFF / ON 的现状核对

- OFF：`selected=false` ⇒ `emit_support_here=true`；但 `FnEmit::run()` 走非 `dabi_` 分支（`:11259` 起），不调 `emitProtoSupport`，不产生支持定义。`proto_support_emitted` 保持 false。⇒ OFF split=8 只有 prologue 的重复 declare（每份合法），没有重复 `define`。**这是核对源码后的结论，不是猜测**。
- ON split=1（现成）：1 个 module，第一个 selected 分量（`401000`）的 chunk 内嵌 223,805 B support，其它 selected 的 `emit_support_here=false`；`@lookup_entry` 引用所有 `@g_<hx>` thunk（定义在后面的同一 module，允许前向引用）；`@g_<hx>_s` 同份断言成立。
- ON split=8（旧）：所有 selected（其实还包含请求集里 skip 的分量）钉进 part0，所以 support 与 D body 在同一个 part；其它 part 里的 U 体仍可能引用 `@lift_old_<Droot>`（见 §3.1 表），这是旧的 `--verify-split`/编译前未走到但会红的面。
- 新增的 split 逻辑必须以**实际 specialized 集合**（而非原始请求集）判断“哪些份含 D 分量/需要 header”；skip 的 root 只有普通 `lift_cc_` 体，不需要 D header，也不应被钉进 part0。

### 3.4 分桶策略（去掉 part0 钉法后的确定性算法）

建议 ON split>1 分支（有实际 D 分量时）：

1. **保留 support 所在的第一块在 part0**（符合旧“part0 带 support”约定，运行时/测试不需改）：把含 support 的第一个 selected component（现成产物是 `401000`）的 chunk 作为 part0 的初始项；它的 262,844 B（含 support）计入 part0 初始负载。
2. 其余所有 component chunk（含所有普通 U 体、所有 selected D 体、被 skip 的请求 root）作为 item；按 **size 降序、root EA 升序**排序（稳定确定），依次放入当前负载最小的桶（负载相同取最小桶号）。这就是 LPT（Longest Processing Time）贪心；每份最终非空，结果只依赖输入（同输入同字节）。
3. **空桶保证**：`lift_gen.cpp:5159-5163` 已拒绝 `split > components.size()`；`emitModuleSplit` 又在 `:12600` clamp `split = min(split, components.size())`。只要 `split <= components.size()` 且每项都分配，LPT 会让 8 个桶都至少拿到一项（首个桶已有 support 项），结构性不会空。manifest 的 `-` 作为防御性约定仍实现（例如未来有独立 support-only 项/约束变化）。
4. **强相连分量**：选 declare 路线后**不需要**按 D→D 连通分量分组；`@g_<EA>_s`、`@lift_old_` 等跨份用 declare，语义不变（LTO 全链接仍可内联，编译单元划分不影响 guest 可见语义）。若坚持同份约束，则需把 D→D 强连通分量整体放一个桶，大 SCC 可能无法 ≤20 MiB；不推荐。
5. **OFF 分支**：`ir_target.proto_dabi_eas` 为空（或实际 specialized=0）时走现有 root-order next-fit 分支原样输出；不要对 OFF 施加 LPT，否则会改变 OFF split=8 的产物字节（违反“OFF 产物不应变化”）。manifest/sha/bytes 对 OFF 也保持原样。

## §4 分桶 / 20 MiB 量化

### 4.1 现成 ON split=1 产物实测（只读）

| 量 | 读数 | 依据 |
|---|---:|---|
| 文件总字节 | 162,158,545 B | `apps/emulator-lift/out/aot/lift_aot.ll` |
| prologue（首行到 first define 前） | 5,900 B | 行 1-408（含 comment/attributes/declare） |
| 组件 chunk 合计 | 162,152,645 B | 总 - prologue |
| 组件数（`lift_cc_*` define） | 8,331 | = `lift_pin.h` `LIFT_AOT_PIN_FUNCTIONS 8331`；`lift_gen.cpp:3642-3654` 只数 `define i32 @lift_cc_` |
| 实际 selected D 分量 | 807 | `rg '^define i32 @lift_old_'` = 807；`specialized=807 skipped=525 of 1332` |
| support chunk（内嵌） | 223,805 B | 见 §2.4；行 409-5197 |
| 其中 `%g_*` 类型 | 118,629 B | 1,614 行 |
| 其中 shim 壳（42 个） | 11,468 B | 340 行 |
| 其中 support definitions（lookup/enter/sync/present） | 92,723 B | 2,814 行 |
| 其中 declare/其它 | 985 B | 16 declare 742 + 4 类型 242 + 1 |
| 最大单 chunk | 2,814,071 B | 逐 chunk 统计 |
| 理想 8 等分（总/8） | 20,269,818 B | 对比 `kMaxPartBytes=20,971,520`（20 MiB） |
| 上界剩余（理想） | 701,702 B | 20,971,520 - 20,269,818 |

### 4.2 模拟：现行分桶 vs 新 LPT（含 prologue/header/declare 估算）

**现行分桶（钉请求集 1,332）**：见 §2.2：part0=83,152,636 B，part5/6/7 空；`max-part` 超上界 20 MiB，且 `part_roots[5].front()` 崩。

**新 LPT（support chunk 在 part0；其余按字节 LPT；每份最小 header + 全部跨份 declare）** 只读模拟结果：

| 份 | 体（含 support 的 chunk） | header/declare 估算 | prologue | 合计 |
|---|---:|---:|---:|---:|
| part00（带 support） | 20,268,940 | 63,580（含 703 个 thunk declare、586 cc、118 old、47 g_s） | 5,900 | 20,338,420 |
| part01 | 20,269,272 | 62,516（161 个 hex 类型 + 614 cc + 167 old + 63 g_s + 2 shim） | 5,900 | 20,337,688 |
| part02 | 20,268,944 | 56,107 | 5,900 | 20,330,951 |
| part03 | 20,268,942 | 58,358 | 5,900 | 20,333,200 |
| part04 | 20,268,944 | 57,383 | 5,900 | 20,322,227 |
| part05 | 20,269,326 | 51,312 | 5,900 | 20,326,538 |
| part06 | 20,268,944 | 57,920 | 5,900 | 20,332,764 |
| part07 | 20,269,333 | 56,813 | 5,900 | 20,332,046 |

- **最大份 ≈ 20,338,420 B**（若 support 定义独立成项、每份 header 发全量 4 类型等，保守模型最大 20,413,257 B）；**均 < 20,971,520 B**，余量 **633,100 B（0.60 MiB）/ 558,263 B（0.53 MiB，按最保守 20.41 MB）**。相对上界约 97.0%–97.3%。
- 估算口径的注意点：
  - 每份 prologue 重复 5,900 B ⇒ 8 份比单文件多 7×5,900=41,300 B。
  - header 的 `%g_*` 只按该份引用集合发（每份约 130–161 个 hex，约 19–24 KB）；**不能**每份发全部 807 个（会额外约 +0.83 MB，超过余量）。
  - 跨份 declare 估算按现成文本扫描实际引用计数；实现时必须把“同一份已定义”过滤掉（否则重复 define/declare 或多余字节）。
  - 上述数字是**对现有 split=1 文本的只读切分估算**，不是构建后实测；验收以实际 `--verify-split` 的 `max-part` 为准。

### 4.3 20 MiB 裁决建议

- **本目标（1,332 根 + ON + split=8）不需要改 `kMaxPartBytes`，也不需要改 `LIFT_AOT_SPLIT`**：按 §4.2 的推荐形态，最大份约 20.34 MB（保守 20.41 MB），在 20,971,520 B 内有余量。
- 两处“副本”：
  - `apps/emulator-lift/src/gen/lift_gen.cpp:3865`：`constexpr std::uint64_t kMaxPartBytes = 20971520;`（唯一运行时判据）。
  - `apps/emulator-lift/tests/cmake/lift_aot_split.cmake:138-140`：手工诊断脚本同样硬编码 `20971520`；注释 `:21` 写的是“20 MB（design.md §3.1 的上界：max(20 MB, 最大分量)）” **与实现不符**（实现是固定 20 MiB，无 max(最大分量)）；若本轮不动上界，至少把 `:21` 注释改正，避免后来人按错误口径改代码。
- 如果实现后发现某个 part 实测 > 20,971,520：
  - (a) 先查是否有“每份全量类型/support definitions 重发/多份 prologue 之外的重复”实现偏差，优先修正（不应放宽）；
  - (b) 把上界提到 `max(20 MiB, 实际最大份 + 余量)` 或直接提高 `kMaxPartBytes`：需**父级/用户裁决**；代价 = 单份 clang 编译时间/内存上升（旧观测：最大分片 18.13 MB/3,638 函数单独 compile ≈15.74 s，线性预测 16.3 s，见 docs/03-emulator/observations.md:1272），并需同步改 C++ 与 cmake 脚本两处副本；上界本身是设计约束（design.md §3.1），不能由实现者顺手放宽；
  - (c) 把 `LIFT_AOT_SPLIT` 提到 9/10/12：同样需裁决（产品形状/`LIFT_AOT_SHAPE`/manifest/obj 数/测试都会变；CMake 支持 ≤100，但用户已裁决“产品形状 split=8，不再用 split=1 做验证”，改份数等于改产品形状），且收益只是把每份缩小约 1/N，代价是更多编译单元和 manifest 变更；
  - (d) 继续 trim overhead（例如仅发引用到的 shell declare、避免每份完整 16 declares）可再省几十 KB，但余量已够，非必需。

## §5 验证与守卫

### 5.1 现有具名 CTest / 工具会不会红

| 用例/工具 | 入口 | 新形状下是否红/需改 |
|---|---|---|
| `lift-aot-split-manifest`（CMakeLists:172-173） | `emulator-lift-gen --verify-split <out/aot> --split <N>` | **需改**：manifest 空份 `-` 时，`verifyAotSplit` 应仅在 `want_fns==0` 接受 `-`；当前代码只数 `lift_cc_` define，不解析 f[5]/f[6] 根字段（`lift_gen.cpp:3870-3920`），需补字段校验。非空份、20 MiB、sha/bytes、Σfunctions==pin、符号两两不交、并集==派发表、可派发判据**全部不变**。ON split=8 应绿（按 §4.2 推算）。 |
| `lift-aot-ir-target-attrs`（CMakeLists:188-191） | `--verify-ir-target` | **不需改**：每份要求恰好一行 `attributes #0 = {` 且 `define i32 @lift_cc_*` 行尾 ` #0 {`（`lift_gen.cpp:3962-4073`）；每份 prologue 仍各有一份 attributes；新增的 declare/命名类型不影响；空份只有 prologue 也仍是一行 attributes、0 个 lift_cc define，整体 defines>0 不触发 `:4065` 的空壳检查。 |
| `lift-aot-ir-verify`（CMakeLists:1933） | `lift-aot-ir-verify` 对 `lift_aot*.ll`（含 `part*.ll`）跑 `opt -passes=verify`（`tests/lift_aot_ir_verify.cpp:51-56,83-94`） | **不需改**；这是发现“某份缺 declare / 类型顺序错 / 跨份未解析符号”的现有 LLVM 级守卫。当前 win32 `out/CMakeCache.txt` `LIFT_LLVM_OPT=NOTFOUND` ⇒ 该 CTest 走 SKIP 77；若机器有 `opt`（或后续提供）就应跑。 |
| `lift-gen-host-hook`（CMakeLists:202） | `--verify-host-hook` | **不需改**：扫描 `lift_aot.ll` 与 `lift_aot.part*.ll` 全树（`lift_gen.cpp:4095-4120`），support/header 不复制两个 hook 调用；每个 part 仍无重复块。 |
| `--verify-ir-target` 单独手工 | 同上 | 与 CTest 同判据；拆分/空份不改其约束。 |
| 编译/链接（`amayui-cli` / clang-cl） | 生成 part*.obj | 缺 declare/类型/重复定义会在这里响亮红（不是静默）；也是本轮真正的“形状能否链接”验收。 |
| 其它 CTest（490 个 test target） | — | 本轮不改运行时/guest 语义，不需要全量 ctest（§18）；只跑上述具名条目即可。 |

- `--verify-split` 的 manifest 字段精确改动建议：
  - 空份：`part <i> <file> <sha> <bytes> 0 - -`（`first-root`/`last-root` 两个字段都写 `-`；⛔ 不写 `0x00000000`、不补哑 root、不少发份）。
  - `verifyAotSplit`：解析 `f[6]`/`f[7]`；`want_fns==0` 时要求两者都是 `-`（若一个 `-` 一个非 `-` 也 fail）；`want_fns!=0` 时要求匹配 `0x[0-9A-Fa-f]+` 且不是 `-`；其余 8 字段/计数/sha/上界/sum/table/可派发判据不动。
  - `lift_aot_split.cmake` 同步：`list(GET _f 6 _first)`/`list(GET _f 7 _last)` 做同样条件校验；`:21` 的“max(20 MB, 最大分量)”注释改成实际固定 20 MiB 口径。
  - manifest 汇总行 `split=<N> functions=<Σ> bytes=<Σ> max-bytes=<max>` 保持；空份 `functions=0`、`bytes`=该份 prologue 字节（实际写出 prologue，非 0 文件）、`sha` 对应该纯 prologue 文本；`verifyAotSplit` 对空份仍做 sha/bytes/≤上界/define 数 0 检查即可通过。不要为了空份改动汇总字段格式（避免改变 OFF manifest 字节）。可选在 stderr/printf 加一次性 `empty-parts=` 读数，不要写进 manifest 旧格式。
- “空桶在 manifest 只写 1 字节 `#`”不作为判据面：本轮不新增针对它的 CTest；修后不会再发生。

### 5.2 所需新形状断言 / 守卫（§10 三问 + §16）

- **不需要新增 CTest / mutation 条目**：跨份缺 declare、重复 support define、命名类型缺失都会在 clang/opt 阶段响亮失败（用户可见的构建红，不是静默）；§10 三问的②/③不满足。已有三项（split-manifest / ir-target / ir-verify）+ `--verify-split` 字段校验已足够。
- 建议（可选、非测试）在 `emitModuleSplit` 组完每份后加生成期自检 `fail()`：
  - 每个在 body 中出现的外部符号（`@lift_cc_`/`@lift_old_`/`@g_*_s`/`@g_*`/`@shim_p0_`/`@lift_enter`）在该份的“定义集合 ∪ 生成 declare 集合”内；
  - 每份至多定义一次 support 定义（`@lookup_entry`/`@lift_enter`/`@lift_call_guest_sync`/present/每个 shim）；生成器自己能在写盘前点名错误，避免留下需要 clang 才能发现的坏 `.ll`。这不是新 CTest，只是让生成器 fail 更早；若担心 §10 纪律，可只保留内部断言不加 mutation。
- 不要给“空桶 `-`”加 mutation 条目：空指针/清单字段错误是响亮红，不是静默通过；且 split 形状守卫已由 `--verify-split` 覆盖。若未来确实加，参考旧 plan Q1.4 曾建议但明确不配 mutation 的结论。

### 5.3 win32 dev 验证命令计划（只写计划，未执行）

> 全部在 **dev** 树 `E:\Projects\amayui-re-dev` 做；不碰 main 的 `out` / `out-user`。当前 dev `out/CMakeCache.txt` 是 ON/split=1（`LIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt`、`SKIP=ON`、`SPLIT=1`；见 cache 行 302/306/310/323）。  
> 按用户口径：不跑 `-j1`，不构建 490 个 test target（避免 vcpkg `z-applocal` `Access is denied` 竞态）；只构建生成器/生成步骤与 `amayui-cli`。

```powershell
$root = 'E:\Projects\amayui-re-dev'
Set-Location "$root\apps\emulator-lift"

# 0) 前置
node "$root\tools\experience.mjs status"          # 期望 INACTIVE；⛔ 不 kill 别人的 pid
Test-Path "$root\links\install"                   # 应 True

# 1) 切 ON / split=8：先清 split=1 的单份产物（以及旧 split 清单/part，避免两种 shape 混在树里）
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.split.txt, .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" `
  "-DLIFT_AOT_SPLIT=8"

# 2) 只构建“生成器 + 生成步骤”（target = emulator-lift-aot-generated，CMakeLists:339-340）：
#    会先编 emulator-lift-gen，再运行 --closure-gate --split 8 ...；不编 8 个 part obj，也不编测试 target
cmake --build out --target emulator-lift-aot-generated 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-wndproc\split8-on-gen.log"
"gen_exit=$LASTEXITCODE"
```

读生成日志（`--quiet` 的坑：`src/gen/CMakeLists.txt:305-306` 给产品生成命令追加 `--quiet`，所以 **`lift-gen: <N> parts (...)` 与 `[shim-shell] slots/sites` 这类 `!quiet()` 行不会出现在产品构建日志里**；不要因缺行误判）：

```powershell
$log = "$root\.tmp\v13-wndproc\split8-on-gen.log"
# 这些在 --quiet 下仍打印（reportProtoDabiCoverage / printClosureSummary / handoff 汇总不受 quiet 门）
rg -n "lift-gen --check:|proto-dabi: specialized=|proto-dabi:   skip 0x4B92F0|proto-dabi-handoff-sites" $log
# 期望：closure 一行以 "=> PASS" 结尾；specialized/skipped 的精确值按实际读（当前 artifact 是 807/525）；
#       若仍有 skip 0x4B92F0，记录其首个原因（<待核>，C1 只加 30 槽，未必消除）
```

看 manifest / 分片形状（不依赖 quiet 行）：

```powershell
Get-Content .\out\aot\lift_aot.split.txt -Tail 1
# 期望：split=8 functions=8331 bytes=<实际> max-bytes=<实际 ≤ 20971520>
# 8 行 part 行全部 functions>0；首末根字段为 0x<hex>（若出现空份则为 "- -"，但按 §3.4 LPT 不应出现）
# 若需要 "lift-gen: 8 parts (...)" 这一行：从 out/build.ninja 复制 generator 命令，
# 去掉 --quiet 并把 --out-dir/--pin/--table 指向 .tmp 下的空目录重跑（不要覆盖 out/ 产物）。

# 3) 形状守卫（用已编好的 emulator-lift-gen，不需要编测试 exe）
.\out\emulator-lift-gen.exe --verify-split .\out\aot --split 8
# 期望：lift-gen --verify-split: OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=<实测> B)
#       max-part 必须 ≤ 20971520；并按 §4.2 重点看是否 ~20.3–20.4 MB

ctest --test-dir out -R "^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook)$" --output-on-failure
# 这三条命令入口都是 emulator-lift-gen（CMakeLists:172-173/188-191/202-203），不依赖 test target 编译
# 若有 opt（当前 cache LIFT_LLVM_OPT=NOTFOUND ⇒ 该用例会 SKIP 77）：
#   cmake --build out --target lift-aot-ir-verify
#   ctest --test-dir out -R "^lift-aot-ir-verify$" --output-on-failure
```

```powershell
# 4) 只编产品 target（避免 490 个测试 target 的 z-applocal 竞态；默认并行，不用 -j1）
cmake --build out --target amayui-cli 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-wndproc\split8-on-cli.log"
"cli_build_exit=$LASTEXITCODE"
# 这一步会编 8 个 partNN.obj（clang -c -O2 -flto）并链 amayui-cli；若遇偶发 Access is denied，
# 对同一 target 重跑即可，⛔ 不要用 -j1 串行化全树，也不要全量 cmake --build out。
```

boot-240 正确性指纹（ON / split=8；私有 appdata）：

```powershell
$appdata = "$root\.tmp\v13-wndproc\split8-boot240\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $appdata | Out-Null

$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-wndproc\split8-boot240.log"
"run_exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$blog = "$root\.tmp\v13-wndproc\split8-boot240.log"
rg -n "^stop      : stopped @ eip=00498AE4|^frames    : 240|^region    : arena in_use=108595152 peak=108595152 surfaces=21|^table     : .*misses=0|^proto-dabi: .*sync-call=|shim-shell-esp-bad" $blog
```

- 指纹要求（沿用既有口径）：`exit 0`；`stop : stopped @ eip=00498AE4`；`frames : 240`；`region : arena in_use=108595152 peak=108595152 surfaces=21`；`table ... misses=0`；`proto-dabi:` 行 `shim-shell-esp-bad=0`。`sync-call=` 数值按实际路由读（C1 修复后 `<待核>`，不把旧值当断言）。若 `sync-call-stop` 非 0，先看 `[sync-call] ⛔` 与 stop 行是否点名 `004B92F0`。

收尾还原 OFF / split=8（结束态必须是用户产品形状）：

```powershell
Set-Location "$root\apps\emulator-lift"
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj, .\out\aot\lift_aot.split.txt -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" `
  "-DLIFT_AOT_SPLIT=8"
cmake --build out --target amayui-cli 2>&1 |
  Tee-Object -FilePath "$root\.tmp\v13-wndproc\split8-off-restore.log"
"off_build_exit=$LASTEXITCODE"

rg -n "^LIFT_AOT_PROTO_DABI|^LIFT_AOT_SPLIT" .\out\CMakeCache.txt
# 期望：LIFT_AOT_PROTO_DABI 空 / _FILE 空 / _SKIP=OFF / _SPLIT=8
# 可选：核对 OFF split=8 的 manifest 与旧基线相同（不应被本次 split 修复改变）
Get-Content .\out\aot\lift_aot.split.txt -Tail 1
```

## §6 分提交与风险

### 6.1 分提交

| 提交 | 文件/符号 | 内容 | 可否独立 / 依赖 |
|---|---|---|---|
| ① `fix: split manifest empty parts use '-'` | `src/gen/lift_gen.cpp`：manifest writer `:5289-5300`；`verifyAotSplit` `:3869-3920`；`tests/cmake/lift_aot_split.cmake`:115-150；`:21` 注释 | 空份首末根 `-`；verify 仅在 functions==0 接受 `-`（并校验非空份格式）；manifest 格式/汇总字段不变；cmake 诊断脚本同步；可选 header 后 `flush()`（字节不变） | **可独立先落**。单独落只修崩溃，ON split=8 仍会红在 part0 20 MiB（这是预期中间态，不要求此提交单独让 split=8 全绿）。 |
| ② `fix: split8 distribute D components + per-part support` | `src/gen/lift_gen_emit.cpp`：`emitProtoSupport`/`emitProtoShimShells`/可能 `emitBodies`/`emitModuleSplit` `:12585-12718`、`lift_gen_emit.h`（若加 split_mode/输出参数）；`lift_gen.cpp`（若需要 manifest 头注可不改） | ① support 拆 header/definitions（definitions 只发一次，part0；per-part 类型只按引用 hex）；② shim 壳 split>1 改外部定义一次 + 其它份 declare；③ 全部跨份 declare：`@lift_old_`、`@g_*_s`、`@g_*`、`@lift_enter`、`@shim_p0_*`、保留 `@lift_cc_`；④ 删 `@g_*_s` 同份断言，改为定义/声明校验；⑤ ON split>1 去掉钉桶，用 LPT（support 块在 part0，其余按 size/root 确定性）；⑥ OFF（无实际 D 分量）保持原分桶原字节；⑦ 用实际 specialized 集合判断 header 需求，不用请求集（避免 525 个 skip root 被钉/误发 header） | **必须与①之后的 declare/support 改动同批落地**；若拆成两个提交，必须先落“header/declare/shim 外部化”（不做散桶也能让旧钉桶形状可编译，但 part0 仍大/空桶仍靠①的 `-`），再落“散桶”。单独落散桶而不落 declare 必炸；单独落 declare 不散桶不满足 20 MiB。建议一个原子提交（或 ②a header/declare → ②b 散桶，且明确 ②a 不单独作为可验收形状）。 |
| ③（条件性，本轮不做）`chore/decision: raise split8 part cap or split count` | `lift_gen.cpp:3865`、`tests/cmake/lift_aot_split.cmake:139`、CMake option/文档 | 只有实测 >20,971,520 时才需；改变 20 MiB 上界或 `LIFT_AOT_SPLIT`，**需父级/用户裁决**，与 ①②分开 | 不纳入本轮；不要用“把 D root 全留 part0 + 放宽上界”绕过。 |

- 需求单/真相件（`data/requirements/...`）在 main 改；本报告只落 `.tmp`。若实现改了测试名/CMake 锚点，交付需带锚点变更清单（本轮不改 CTest 名）。
- 交付验收（实现时）以 §5 具名检查和 §4.2 实际 `max-part` 为准；不要以“8 份都非空”作判据（LPT 下碰巧非空，但合法形状的判据是 manifest/verify 自洽与字节上界）。

### 6.2 风险

1. **20 MiB 余量约 2.7%–3%**：任何未计入的声明/类型重复（尤其把 807 个 `%g_*` 类型每份全发、把 support definitions 误发多份、或把 support 与 header 重复）都会超界；实现后必须读 `--verify-split` 的 `max-part`，超过就走 §4.3 裁决而不是硬改数。
2. **漏声明直到构建才红**：`@g_<EA>` 地址引用（`@lookup_entry`）与 `@lift_old_` 的跨份引用是最容易漏的两类；`@g_<EA>` 的文本是 `ptr @g_<hx>`（没有 `(`），不能只用调用正则；`@g_<hx>_s` 不能与 `@g_<hx>` 混淆。clang/opt 会红，属于响亮失败；但要在生成期内自检则需扫描所有符号引用（含地址取用）。
3. **`@shim_p0_*` 改为外部 linkage**：split>1 才改，split=1/OFF 保持 `internal`/不发；单文件产物字节不变。若不小心在 split=1 也改，会改 ON split=1 文本（虽语义不变，但破坏与既有基线的逐字节对比）；若某份漏 declare，链接红。
4. **OFF 字节回归**：必须把新分桶/header 严格挂在“有实际 D 分量 + split>1”分支；OFF split=8 的 part 内容、manifest 汇总/注释/字段应逐字节不变（可选校验 diff 历史产物）。`lift_aot_split.cmake` 只改诊断脚本，不影响产品产物。
5. **命名类型重复**：同一 module 内不能重复定义同名 `%GuestRet`/`%g_*`；support definitions 份与 header 必须互斥地分配 4 个命名类型（或统一由 header 提供、definitions 不再发）。
6. **part0 钉 support 的约定**：本方案把含 support 的 chunk 放 part0；若实现选择不钉 part0，需确认无消费方硬编码 part00 含 `@lookup_entry`/`@lift_enter`/sync（运行时按符号链接，不按 part 名；但保持 part0 可减少意外）。若请求集全 skip（实际 D 分量 0），走 OFF 原分支，不得留下空 support 头。
7. **未执行风险**：本次未构建/未跑任何验证；`opt` 在 win32 cache 为 NOTFOUND，实际验收以 `clang -c`+`--verify-split`+boot-240 为准。

## §7 待核

1. 实现后在 win32 dev 树按 §5 命令实测：生成器 exit 0、manifest 8 行且 `functions=8331`、`max-part` 实数、`--verify-split: OK`、`--verify-ir-target: OK`、`lift-aot-ir-verify`（若有 opt）、`lift-gen-host-hook`。
2. 读 `specialized=... skipped=... of 1332` 与 `skip 0x4B92F0` 的最新实跑值（C1 后基线为 artifact 的 807/525；不同实现/代码调整会变，勿写死）。
3. 跨份 declare 的实际符号清单在真实生成物上复核（尤其 `@lift_old_`、`@g_<hx>` 地址引用、`@shim_p0_*`），并确认无 clang `use of undefined value` / duplicate definition。
4. `manifest` 只 1 字节 `#` 的精确流缓冲机制（`ofstream` 库实现）未确证；**不影响本轮**，若未来仍发生再查；若加 `flush`/临时文件 rename 需单独评审（不改正常字节，但不是本缺陷必需）。
5. `tests/cmake/lift_aot_split.cmake:21` 的 `max(20 MB, 最大分量)` 注释与实现不一致，确认是否只需改注释还是曾在设计中另有“max(最大分量)”语义（当前代码/`lift_gen.cpp:3865` 是固定 20,971,520）。
6. 用户裁决约束：本轮不得为了压 20 MiB 改 guest 可见语义或把 D root 全部留 part0；若实测超界，`kMaxPartBytes`/`SPLIT` 的变更必须明确标“需父级/用户裁决”并写代价（当前预测不需要）。
