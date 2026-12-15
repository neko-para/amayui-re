# v13 U2 设计复审（只读）

- 复审日期：2026-12-15（win32）
- 复审对象：`.tmp/v13-u2/design.md`（font `EnumFontFamiliesExA` 同步迁移）
- 性质：只读复审；未改产品代码 / 文档 / 需求，未构建、未跑测试、未 commit，只写本文件
- 树：`E:\Projects\amayui-re`（main）与 `E:\Projects\amayui-re-dev`（dev），HEAD 均为 `ab63a3c1`
  - **核对时的实际状态（与设计/任务描述的"两树 clean"不一致）**：main 干净；dev **不干净**，有 U1 在途改动
    （`CMakeLists.txt` / `lift_gen.cpp` / `lift_gen_emit.cpp` / `lift_gen_emit.h` 已改，另有
    `tests/proto_fsgs_lifted.cpp`、`tests/ir/roots_fsgs.txt`、`tests/ir/lift_fsgs_stub.cpp`、
    `tools/make-fsgs-pe.mjs`、`tools/test/dabi-fsgs.test.mjs` 未跟踪）。U1 diff 只动 fs/gs gate、
    `eaOf` 的 D 分支和注释，未动 U2 相关文件；U2 目标文件（`gdi32_font.cpp` / `user32_window.cpp` /
    `tests/sync_call.cpp` / `tests/gdi.cpp` / `lift_iat.h` / `lift_iat.cpp`）均未改。⇒ U1 仍是
    **未落地**状态，本复审对 `lift_gen_emit.cpp` 的代码读取包含 U1 在途改动（但 U1 diff 未触及
    `@lookup_entry` / `@lift_call_guest_sync` 发射段，结论不受影响）。

## 结论

**GO-with-fixes**。

主体的技术路线成立，且与现有 S4b / `callGuestSync` / `invokePrepared` 语义对得上：
宿主 `for` 循环逐条 `callGuestSync`；`Normal` 才做 EAX 极性判断和共享堆缓冲释放；`Stop/Seh/
Redirect/Bail/Unavailable` 按 S4b 同形上行；取得哨兵后的 `Unavailable` 响亮停；`sentinel==0`
保留旧 `GuestCallStack` fallback。没有发现必须否定方案的代码事实，也没有发现需要改
`callGuestSync` ABI / roots / closure / shell 清单的功能性理由。

但存在以下**送实现前必须补齐/纠正**的点（不改变父级既定政策，只是设计文本漏项或事实写错）：

1. **U1 前置未满足**：`0x45EAC0` 当前仍被 `fs:/gs` 拒（`.tmp/v13-s4b/impl/on-gen.log:151`），
   `@lookup_entry` 只遍历装好的幸存集（`lift_gen_emit.cpp:10370-10384` + `:11747-11801`），
   所以未过 U1 时第一次同步回调会落 `le_miss`（kind=-1）→ `lift_proto_sync_not_dabi` → Stop。
   必须等 U1 真正 commit/land 并在 ON/split=8 生成里确认 `skip 0x45EAC0` 消失、`le_hit_45EAC0`
   且 kind=0，再开始 U2 实现与重读基线。dev 现在带 U1 在途改动，也不能按"HEAD clean"直接开工。
2. **`stop_why` 的后备存储必须写明**：设计伪代码只写"`stop_why = "..."`"，但 `X86::stop_why`
   是 `const char*`（`core/x86.h:283`）。必须用静态字面量，或像 WndProc 那样用静态/thread_local
   字符缓冲（`user32_window.cpp:177-182`）；**不能**指向局部 `std::string::c_str()` 或栈缓冲。
   否则是悬垂指针。
3. **caller-ECX 差异必须显式接受或说明**：旧路 `GuestCallStack::resume()` 在续延前恢复 caller ECX
   （`core/guest_call.cpp:113-115`）；同步路 `callGuestSync` 写回的是回调最终 9 槽
   （`lift_abi.cpp:1679-1681`）。S4b 已明确接受同形差异（`docs/03-emulator/v13/s4b/impl.md:172-173`、
   `s4b/change-review.md:100`），但 U2 设计没有提到。对当前唯一调用点/回调可证明不可观察
   （调用者 `0x45F76D` 立即重写 ECX；回调序言 `0x45EAC0-0x45EAD4` 不读 ECX），但设计不应声称
   "逐项等价"而不写这条。
4. **`Normal && !cpu.running` 的"建议防御性检查"悬空**：设计在 `design.md:216` 的表里写了
   "建议防御性检查"，但 `design.md:151-190` 的目标循环没有这条；需要明确写死行为（加/不加、
   加在什么位置、是否 free）或删掉该建议。若保留，应该放在每次 `Normal` 的 EAX 判断之前，且
   属于"非正常完成"（不 free）；否则实现者会两边都说得通。
5. **include 事实写错**：`HostStopKind` 定义在 `core/x86.h:171`（`gdi32_font.cpp:39` 已 include），
   不在 `win32-obj/host_stop.h`。U2 实际需要新增的是 `aot/lift_abi.h` 与 `core/seh.h`
   （`kSehDispatchEa`，`core/seh.h:73`）。`win32-obj/host_stop.h` 不是必需；设计里的括号注释应改。
6. **过时注释必须作为同提交要求，而不是"可选"**：
   - `src/win32-shim/gdi32_font.cpp:463-465` 明写"机制：`GuestCallStack` 的续延里再 `start()` 并
     返回 false"，U2 后这是 fallback 机制，不再主路；
   - `src/gen/lift_iat.h:162-164` 与 `:333-334` 明写 `EnumFontFamiliesExA` "还没迁同步"；
   - `tests/gdi.cpp:24-27` 明写 `EnumFontFamiliesExA` 是"唯一必须走 `GuestCallStack` 的 shim"
     （该文件在 OFF/弱 seam 下仍走旧路，但措辞需限定）。
   设计已把前两处列在"注释 / 一致性"里，但标成"建议同提交"；建议至少把
   `gdi32_font.cpp` / `lift_iat.h` 的过时陈述升级为同提交必改（纯注释，不改行为）。
7. **插入顺序要写清**：设计的骨架（`design.md:139-147`）把 sentinel 计算放在分配之前，但
   `design.md:137` 又说同步循环放在 `writeEnumLogFont(...,0)` 之后。实现时要保留现有
   `requireDc` / `hostThreadGate` / `requireFonts` / `proc==0` / `gdiTextMetrics` 的早退顺序；
   sentinel 必须在"决定是否对 `cpu.calls==nullptr` 做旧路 abort"之前算出，但不应在
   `proc==0` 等非法调用上白做 `guestSyncSentinel`（会登记 runtime shim）。建议明确：
   入口检查 → sentinel 探测 → `sentinel==0 && cpu.calls==nullptr` 才 abort → 分配/准备
   → `writeEnumLogFont(0)` → 同步循环/旧路。

## 已核事实（文件:行 / 读数）

> 以下除标注"推断"外，均为本次读取当前工作树/日志得到的事实。dev 的 U1 在途 diff 只影响
> `lift_gen_emit.cpp` 的 fs/gs 门与 `eaOf`，不影响下文关于 sync 发射、`@lookup_entry`、
> shim/测试面的事实。

### 1. 树、基线、日志读数

- `git -C E:\Projects\amayui-re status --porcelain`：空；`rev-parse`：`ab63a3c1`。
- `git -C E:\Projects\amayui-re-dev status --short`：见上节；`rev-parse`：`ab63a3c1`。
- ON/split=8 生成基线：`.tmp/v13-s4b/impl/on-gen.log:20`
  `proto-dabi: specialized=811 skipped=521 of 1332`；`:151`
  `skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0`；`:152`
  `skip 0x45F6C0 proto-dabi: fs:/gs: memory operand @ insn 0x45F6CA @ 0x0045F6C0`。
  同内容在 `docs/03-emulator/v13/s4b/logs/on-repro-gen.log:1,132,133`。
- `--verify-split`：`.tmp/v13-s4b/impl/on-verify-split.log:1` 与
  `docs/03-emulator/v13/s4b/logs/on-repro-verify-split.log:1` 均为
  `OK (LIFT_AOT_SPLIT=8; sum-functions=8331; max-part=20461026 B)`。
- boot-240：`.tmp/v13-s4b/impl/boot240.log:258-259` 有
  `EnumFontFamiliesExA: 回调 16 条族名` / `枚举完成：16 条族名`；`:3241`
  `sync-call=2 sync-call-ok=2 sync-call-stop=0`。末行 `stop : stopped @ eip=00498AE4（正常结局）— max-frames`
  （`:3230`）、arena `in_use=108595152 peak=108595152 surfaces=21`（`:3235`）、`misses=0`（`:3234`）。
- SAVE10：`.tmp/v13-s4b/impl/save10.log:260-261` 同样有 font 16 条；`:72357`
  `sync-call=44 sync-call-ok=44 sync-call-stop=0`；`:72341` `scenario-save10: survived`；
  `:72346` `plugin-exit @ eip=00498AE4`。
- 由此 U2 当前预期：boot `2+16=18 / ok=18 / stop=0`，SAVE10 `44+16=60 / ok=60 / stop=0`。
  **这是按当前 S4b 日志的推算**；U1 落地后必须重读基线再核（设计 `design.md:341-354` 已这么写）。
- `docs/03-emulator/v13/s4b/rest-producers.md:295` 的 font 行写 SAVE10 "未见"、`:346-348`
  写 boot `sync-call=16` 是旧基线（C1 时 sync-call=0）；与当前 S4b 日志不符，设计 `design.md:41,387`
  已点名这一点，正确。验收记录不应再引用旧数字。
- `docs/03-emulator/v13/s4b/impl.md:189` 仍写 font 未迁；U2 后属于需由父级/收口文档更新的事实。

### 2. 生产者当前路径（`gdi32_font.cpp`，当前 HEAD 内容）

- 注册：`gdi32_font.cpp:781` `s.add("gdi32","EnumFontFamiliesExA",Conv::Stdcall,5,&shimEnumFontFamiliesExA)`。
- 入口：`:538-542` 读 5 个 shim 参数；`:543` `requireDc`；`:544-547` `hostThreadGate` LoudStop 时
  `call.result=0` 返回；`:548` `requireFonts`；`:549-553` `proc==0` ⇒ `call.result=0` 返回；
  `:554-556` `cpu.calls==nullptr || cpu.heap==nullptr || !cpu.heap->ready()` ⇒ `shimAbort`；
  `:557-562` `gdiTextMetrics` 失败 ⇒ 返回 0。`shimAbort` 是 `[[noreturn]]` + `std::abort()`
  （`win32-shim/register.h:142-150`）。
- 分配/上下文：`:563-569` guest 堆分配 `kLogFontSize=60` / `kTextMetricSize=56`，失败 free 已分配并
  abort；`EnumFontCtx` 在 `:497-507`；`:576` `ctx->cleanup = 4u + call.stdcall_bytes`；
  `ShimCallDef::cleanup = 4 + 5*4 = 24`，`call.stdcall_bytes = 24 - 4 = 20`
  （`core/shims.cpp:576-579,650-654`），故 `ctx->cleanup = 4+20 = 24`。`:586-609` 准备 names
  （`use_engine_name` 1 条，否则 16 条 CP932）；
  `:582-584` 读 `logfont_in+23` charset；`:610-611` 写 `TEXTMETRICA` 和第一条 `LOGFONTA`。
- 旧状态机：`:613-662` `cont`；`:625-635` EAX==0 ⇒ 日志、free `lf_ea`/`tm_ea`、`*shim_result=0`、
  return true；`:636-645` EAX!=0 且 `++index >= names.size()` ⇒ 日志、free、`*shim_result=result`、
  return true；`:647-660` 否则写下一份 LOGFONT 再 `calls->start(... cleanup=c->cleanup ... cont=nullptr)`，
  失败则日志/free/`*shim_result=0`/return true；`:664` `call.take_control=true`；
  `:667-669` 首次 `calls->start(..., ctx->cleanup, ..., cont)`；`:670-675` start 失败 ⇒ free、
  `take_control=false`、abort；`:676-678` 起始日志。`cont` 捕获 `cp=&cpu`，**只**在 `cp->heap != nullptr`
  时 free（`:629-632,640-643,654-657`），非 Normal 路径（guest 停机 / 改道）根本不会进 `cont`。
- EAX 极性（`:614-622`）：非 0 = 继续，0 = 停止；API 返回值 = 最后一次回调 EAX。
- `lf_ea`/`tm_ea` 只分配一次、共享、`writeEnumLogFont` 每次覆盖同一 guest 缓冲（`:511-536`）。
- **旧路语义**：start 成功把 `take_control=true` 交给 guest；续延里通过 `resume()` 收尾时
  `cpu.esp = saved_esp + cleanup_bytes`、`cpu.eip = ret_ea`、`cpu.eax = shim_result`
  （`core/guest_call.cpp:148-151`）。首次 start 在 shim 入口 `cpu.esp()` 上压帧；`saved_esp` 即
  shim 入口 esp，`cleanup_bytes=24`。

### 3. `callGuestSync` / 同步帧 / dispatcher 行为

- 接口与 kind 定义：`aot/lift_abi.h:560-599`；`guestSyncAvailable()` 是 `lift_call_guest_sync_present()==1`
  （`:566-568`）；`guestSyncSentinel` 懒登记 `lift!__guest_sync_return`，由 `addRuntime` 发号（`:587-590`，
  `lift_abi.cpp:1508-1523`）；返回值 0 表示无桩页/无注册表。
- `callGuestSync`（`lift_abi.cpp:1595-1723`）的 `Unavailable` 早退：`!guestSyncAvailable()`（`:1600`）、
  `cpu.calls==nullptr || callee==0 || ret_sentinel==0 || (argc!=0 && args==nullptr)`（`:1603-1605`）、
  `cpu.esp()<need`（`:1608`）、帧区间未提交（`:1610`）、`pushSyncFrame` 失败（`:1628-1631`）。
  这些路径**不改** cpu 的 GPR/EIP/running/stop 字段（只可能已设 `g_proto_host.cpu` / state）。
- `pushSyncFrame` 失败时打 `"[sync-call] %s：帧登记失败（%s）⇒ 本段保持旧路"`（`:1629`）；
  **只有这一个 Unavailable 子情形会打这句**，其余早退静默。发起方若已取得哨兵则不得据此回旧路。
- 帧登记：status 3 ⇒ `retainSyncFrameForSeh`（`:1647-1660`），不 pop；status 非 3 ⇒ `popSyncFrame`
  （`:1661-1677`），失败会置 `cpu.running=false` / `stop_kind=Trap` / `stop_why` 并返回 `Stop`
  （`:1651-1658,1667-1674`）。status 3 的 retain 失败也返回 `Stop`。
- 9 槽回写：所有到达状态映射的路径都会把 `r.r[0..7]` 与 `eflags` 写入 `cpu`（`:1679-1681`），
  **不写 `cpu.eip`**。
- 状态映射：`0` ⇒ Normal、`1` ⇒ Stop、`3` ⇒ Seh（next=`kSehDispatchEa`）、`kProtoHandoff` ⇒ Redirect、
  高位置位 ⇒ Bail（`:1683-1712`）；闭集合外 ⇒ 置 `running=false/Trap/stop_why` 并返回 Stop
  （`:1713-1722`）。
- **Stop 的 `running=false` 不是 `callGuestSync` 做的**：status 1 分支（`:1691-1695`）只映射 kind，不写
  running/stop。真实来源是生成物停机路径里的 `lift_proto_stop` → `lift_stop`（`:1082-1086`）或
  `lift_proto_sync_not_dabi` / `lift_proto_sync_lost`（`:1538-1540,1584-1586`）等已先把 `running=false`
  写好的地方。⇒ **fake seam 的 Stop 用例必须自己把 `cpu.running` 置 false**（当前
  `tests/sync_call.cpp:88-93` 的 `s_stop_on_call` 就是干这个），否则 `take_control=false` 会被
  `invokePrepared` 归成 Normal。
- `invokePrepared`：`cpu.eax() = call.result`（`core/shims.cpp:731`）；`!call.take_control` ⇒
  `esp += 4 + stdcall_bytes; eip = ret_ea`（`:750-754`）；`!cpu.running` ⇒ Stop（`:776`）；
  `take_control` 且 `eip==kSehDispatchEa` ⇒ Seh；`take_control` 且 `eip==ret_ea` ⇒ Normal；
  否则 Redirect（`:777-782`）；`popped = take_control ? call.popped_bytes : def.cleanup`（`:775`）。
- 旧 `GuestCallStack::resume` 恢复 caller ECX（`guest_call.cpp:113-115`）；`callGuestSync` 不恢复
  （写回的是 callee 最终 9 槽）。这是已知的 S4b 同形差异，见下方必须修第 3 条。

### 4. WndProc S4b 可复用模式（`user32_window.cpp`）

- `wndProcSyncCall`（`:151-214`）：`!w` 或 `proc==0` ⇒ false；`!guestSyncAvailable()` ⇒ false；
  `guestSyncSentinel==0` ⇒ false（`:154-167`）；`callGuestSync`（`:169`）；
  `Unavailable` ⇒ `running=false` / `stop_kind=Trap` / `stop_why`（thread_local 缓冲，
  `:171-186`，`why_buf` 在 `:177-182`）/ `result=0` / `take_control=false` / stderr `[sync-call] ⛔`；
  `Normal` ⇒ `take_control=false` + `on_normal`；`Stop` ⇒ `result=0` / `take_control=false`；
  `Seh` ⇒ `take_control=true` / `eip=kSehDispatchEa` / `result=0`；`Redirect/Bail` ⇒
  `take_control=true` / `eip=r.next` / `result=0`（`:188-211`）。
- 现有 WndProc 用例在 `tests/sync_call.cpp:409-539`（DestroyWindow）、`:542-614`（ShowWindow）、
  `:617-693`（CreateWindowExA）、`:696-799`（UpdateWindow）、`:802-826`（SendMessageA）、
  `:828-857`（取得哨兵后 `cpu.calls=nullptr` 的 Unavailable 响亮停）。这些用例验证了
  `cleanup`（Normal=shim cleanup，Seh/Redirect/Bail=0）、`cpu.eip/esp`、`take_control` 效果。
  设计 `design.md:91-102` 对其归纳与代码一致。

### 5. shell / 迁移清单 / 调用点

- `lift_iat.h:169-350` 的 `shimShellMigrated` **没有任何 gdi32 项**（`rg 'gdi32'` 无命中）；
  `gdi32!EnumFontFamiliesExA` 也不在清单里。S4b 只加了 user32 的 6 个 WndProc 槽
  （`:328-348`），清单注释仍写 `EnumFontFamiliesExA` "还没迁同步"（`:162-164,333-334`）。
- `lift_iat.cpp:51-62` 的 `kTakeControlImports` 仍含 `{"gdi32","EnumFontFamiliesExA"}`（`:55`）；
  `mayTakeControl`（`:64-70`）只影响 `IatModel.modelled`（`:90-94`），不直接控制壳。
- 唯一静态调用点：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:150332`
  `.text:0045F767 call EnumFontFamiliesExA`；导入槽 `0x0051D048`（`:406283-406284`）；
  该函数（`0x45F6C0`，`.lst:150252` 起）还调用 `CreateFontIndirectA`（`:0x45FD3B`）/
  `SelectObject`（`0x45FD4F`、`0x45FE35`）/ `GetGlyphOutlineA`（`0x45FD8E`）/ `DeleteObject`
  （`0x45FE42`）等，**没有任何 gdi32 槽在壳清单里**。
- `aot/closure.txt:431` 有 `0x0045EAC0 # why: indirect-entry`；`:434` 有 `0x0045F6C0 # why: call-target`。
- `0x45F76D`（EnumFontFamiliesExA 的返回点）立刻 `mov ecx,[ebp+arg_4]`，即调用者不依赖返回后的 ECX。
- 回调 `Proc`（`0x45EAC0`，`.lst:149006` 起）的序言 `0x45EAC0-0x45EAD4` 使用 EBP/EAX/ESP，不读 ECX；
  `0x45EACA` 的 `fs:0` 见 U1 设计。
- `@lookup_entry` 只对**幸存 specialized 根**发 `{i32 0, ptr @g_<EA>}`，未命中返回 `{i32 -1, null}`
  （`lift_gen_emit.cpp:10370-10384`）；`proto_dabi_eas` 在 skip-unsupported 后是幸存集
  （`:11747-11801`）。因此当前 `0x45EAC0` 不在 surviving 表里，未过 U1 时 `@lift_call_guest_sync`
  会走 `lift_proto_sync_not_dabi`（入口 kind!=0）→ status 1（`:10447-10483`；`lift_abi.cpp:1525-1546`）。
- `@lift_call_guest_sync` 是 support chunk 的一部分，随选中的 D 根一起发射（`lift_gen_emit.cpp:10392`、
  `:10447`），不要求调用点本身是 D 体；U 体 shim 调它结构上可行。

### 6. 测试设施与 fixture 重量

- `tests/sync_call.cpp` 在本 TU 定义强 `lift_call_guest_sync` / `lift_call_guest_sync_present`
  （`:75-102`），覆盖 `aot/lift_sync_stub.cpp` 弱 stub；`setupSync` 初始化 `GuestCallStack`、`bind`、
  `guestSyncSentinel`（`:116-136`）；`arm`（`:141-157`）重置 fake；`beginFake`（`:385-401`）已有
  `s_echo_entry_esp` / `s_stop_on_call`；WndProc cases 直接用 `ShimRegistry::invokeByIdOutcome`
  （`:426` 等）。
- `tests/sync_call.cpp` 当前**没有**注册 GDI shim，也没有 font fixture 用例；但 include 已含
  `win32-shim/register.h`（`:41`），该头声明 `registerGdiFontShims`（`register.h:72`）。
- `tests/fake_x86.h` 的 `BareFixture` 已提供所需设施：`initHeap`（`:243-255`）、`initSurfaces`
  （`:233-240`）、`placeData`/`cstr`/`zero`（`:258-268,425-447`）、`fonts()`（`:267-268`）、
  `initGuestCalls()`（`:397-405`）；`cpu.handles` 在 `BareFixture::init()` 恒接（`:212-214`），
  `cpu.fonts` 恒接（`:224-225`）。
- `EnumFontFamiliesExA` 测试所需：`initHeap`（`lf_ea`/`tm_ea` 分配）、
  `fonts().setSyntheticForTest(true)`（避免真实字体文件；`host/font.cpp:954-968` 的 synthetic 分支
  让 `gdiTextMetrics` 成功）、`registerGdiFontShims`、`CreateICA`（只需 handles，无表面需求，
  `gdi32_object.cpp:214-233`）、带 `lfCharSet=0x80` 的 filter LOGFONT、`DISPLAY` 串（或 NULL）。
  `initSurfaces` **不是** EnumFontFamiliesExA 必需（gdi.cpp 调它是为了后面的 surface 用例）。
  ⇒ 不需要新 target，CMake `lift-sync-call`（`CMakeLists.txt:687-689`）与 `gdi`（`:1107-1109`）均无需改。
- 现有 OFF 旧路用例：`tests/gdi.cpp:24-27` 说明、`EnumDriver`/`enumFamilies`（`:145-190`）、
  主 fixture（`:330-335`）、`enum-font-families`（`:448-476`）、`enum-font-families-stop`（`:542-561`）、
  `enum-font-families-complete`（`:563-576`）。这些用弱 seam / OFF 路径，U2 保留 fallback 后应继续绿。

## 必须修（设计文本 / 实现前置）

1. **把 U1 落地 + ON 生成验证作为硬门**（不是 U2 代码内可绕过的事）：
   - U1 commit 后重新跑 ON/split=8 生成日志，确认 `skip 0x45EAC0` 消失、
     `@lookup_entry` 有 `le_hit_45EAC0`（kind=0）、`@g_45EAC0` 存在；
   - 重读 S4b 基线（boot `sync-call=2`，SAVE10 `44`，font 16 条）后再写 U2 验收；
   - dev 当前带 U1 在途改动，必须等它落定后再在 U2 目标文件上开工（两条车道不同时改同批文件；
     U2 文件目前未被动）。
2. **补 `stop_why` 的后备存储写法**：用静态字面量或静态/thread_local 字符缓冲
   （照 `user32_window.cpp:177-182`），或等价的永久存储；禁止指向局部对象。设计的 Unavailable
   响亮停段落应明确这一实现要求。
3. **补 caller-ECX 差异的显式接受说明**：至少写：
   - 旧路 `GuestCallStack::resume` 恢复 caller ECX（`guest_call.cpp:113-115`），新路保留回调最终 ECX；
   - 与 S4b 同一口径（`s4b/impl.md:172-173` / `change-review.md:100`）；
   - 当前唯一调用者 `0x45F76D` 立刻重写 ECX，回调序言不读 ECX（证据如上），所以本路径不可观察；
   - 不要求改 `callGuestSync`（若要严格等价，那是另开 ABI/helper 的决策，不在 U2）。
4. **把 `Normal && !cpu.running` 的建议落成确定规则或删掉**。若加，建议在每次 `Normal` 分支
   判断 `r.eax` 之前：`if (!cpu.running) { call.result=0; call.take_control=false; return; }`
   并且**不 free**（属非正常完成）；若不加，应写明"依赖 runtime 契约：status 0 必 running=true；
   不额外防御"并说明与 S4b 一致。不能两边都保留。
5. **修正 include 列表**：`HostStopKind` 来自 `core/x86.h`（已 include），
   新增 `aot/lift_abi.h`、`core/seh.h`；`win32-obj/host_stop.h` 不是必需（也不定义 HostStopKind）。
6. **把过时注释的更新升级为同提交必改（至少两处）**：
   - `src/win32-shim/gdi32_font.cpp:463-465` 的"机制"描述（主路改为同步循环，旧路仅 fallback）；
   - `src/gen/lift_iat.h:162-164` 与 `:333-334` 的"还没迁同步"陈述（改说正常路已同步但仍不壳化，
     原因调用点在 U 体；不改变清单返回语句）。
   - `tests/gdi.cpp:24-27` 的"唯一"措辞建议同改（可选但推荐）。
7. **固定入口/插入顺序**：保留 `requireDc` / `hostThreadGate` / `requireFonts` / `proc==0` /
   `gdiTextMetrics` 的现有早退与副作用顺序；`guestSyncSentinel` 在需要做
   `cpu.calls==nullptr` 分流判断之前算，但不要放在 `proc==0` 等非法调用之前；分配/准备后、
   `writeEnumLogFont(...,0)` 之后、`X86* cp`/`cont` 之前进入同步循环；循环所有出口都 return，
   保证不会落进旧路的 `call.take_control=true`。

## 建议修（非阻塞）

1. **fixture 可以更轻**：设计列的 `initSurfaces()` 对本用例不是必需；实际只需
   `initHeap` + `fonts().setSyntheticForTest(true)` + `registerGdiFontShims` + `CreateICA`+
   filter；不必为了"照 gdi.cpp"多初始化 arena（不影响正确性，只是少做组件）。
2. **测试 3（sync-stop）不要断言"heap 未回到基线"**，或明确这是有意锁定"不 free"。
   "非 Normal 不 free"是父级接受的临时取舍，不是希望长期保持的不变量；断言它会把以后
   补清理变成红灯。改成断言：`s_calls==1`、`ShimOutcome::Stop`、`!cpu.running`、`stop_kind=Trap`、
   `cpu.eax==0`、`cpu.eip==ret_ea`、`cpu.esp==entry+24`、未继续下一回调即可。
3. **测试 1 不要硬写 `s_last_callee==0x0045EAC0`**，除非测试用的 `proc` 常量本身就是它；
   断言 `s_last_callee == <测试传入的 proc>` 更能证明参数接线。`args[0]/args[1]` 非零、`args[2]==4`、
   `args[3]==lparam`、`argc==4`、相邻两次 `lf_ea` 地址一致/名字编号变化（可选）即可。
4. **`callGuestSync` 的"本段保持旧路"文案冲突**（`lift_abi.cpp:1629`）：U2 不改 ABI，只需在
   font 的 Unavailable 响亮停消息或实现注释里注明"该通用文案不表示本调用会回旧路"；若要把
   共享文案改中性，是另一条跨 S4b 的改动，不并入 U2。
5. **可选的"无桩页"替身**：若要验证"strong seam 存在但 `guestSyncSentinel()` 返回 0 → 回落旧路"，
   需另设不调用 `bind` 的 fixture；这不是必需（见守卫结论）。
6. **设计措辞**：`design.md:214` 的"若 callGuestSync 成功但下一次失败，则其结果为 Unavailable/Stop 等"
   可写得更准确：`callGuestSync` 对**每次调用**返回独立结果，第二次调用返回什么就按该次 outcome 映射，
   不会因第一次成功而变成"伪装 result=0"。

## 父级裁决逐条结论

| # | 父级拟裁决 | 复审结论与证据 |
|---|---|---|
| 1 | **不**把 `gdi32!EnumFontFamiliesExA` 加入 `shimShellMigrated` | **接受（但注释要同步）**。`lift_iat.h` 无任何 gdi32 槽；唯一调用点 `0x45F6C0` 还调用 `CreateFontIndirectA`/`SelectObject`/`GetGlyphOutlineA`/`DeleteObject`，这些均不在壳清单。只加 font 槽不能解锁 `0x45F6C0`（仍会被 S5 站点挡），只会改 skip 原因/IR 与壳槽；U2 只需改 producer。`EnumFontFamiliesExA` 仍留在 `kTakeControlImports` 是保守正确的（fallback 与 Seh/Redirect/Bail 路径仍可 take_control；`modelled=false`）。注意 `lift_iat.h:162-164,333-334` 的"还没迁同步"必须改成新事实。 |
| 2 | **接受** S4b 式 Stop 现场差异（`take_control=false` ⇒ 弹 24 B / 写 `ret_ea`） | **接受**。旧路 `take_control=true` 不弹（`gdi32_font.cpp:664`）；新路 Stop 走 `call.take_control=false`，`invokePrepared` 弹 `4+20=24` 并写 `eip=ret_ea`（`core/shims.cpp:750-754,775-776`）；`!cpu.running` ⇒ Stop。与 S4b 现有口径一致（`user32_window.cpp:194-198` 及 `s4b` 测试 `tests/sync_call.cpp:440-464`）。boot/SAVE 指纹是 max-frames/plugin-exit，不走这条 Stop 路径，不受影响。 |
| 3 | **接受** 非 Normal（Stop/Seh/Redirect/Bail/Unavailable）不 free `lf`/`tm` | **接受**。旧续延只在 `result==0` / 完成 / start 失败三处 free（`gdi32_font.cpp:629-632,640-643,654-657`）；guest 停机、改道、SEH 时 `cont` 不执行，净效果也是没 free。SEH 期间缓冲仍可能被 handler 用到，非 Normal 不 free 合理。注意 Stop 是终态，这两块 guest 堆会留下（已接受的取舍）；不要用 test 把它锁成长期不变量（见建议修 2）。 |
| 4 | **拆分**入口 `cpu.calls==nullptr`：旧路仍 abort；同步路不预 abort，让 `callGuestSync` 返回 `Unavailable`（取得哨兵后）→ 响亮 Trap Stop | **接受**。同步路取得哨兵后，`cpu.calls==nullptr` 会让 `callGuestSync` 早退 `Unavailable`（`lift_abi.cpp:1603-1605`）；旧路确实需要 `cpu.calls`（`gdi32_font.cpp:554`、`guest_call.cpp:17-35`）。先 `guestSyncAvailable()` + `guestSyncSentinel()` 判结构，再在 `sentinel==0` 时保留旧 abort；取得哨兵后按 `user32_window.cpp:171-186` 同形响亮停。这样 post-sentinel Unavailable 可用 `cpu.calls=nullptr` 直接测，也与 S4b 的测试方法一致（`tests/sync_call.cpp:843-856`）。 |
| 5 | 新用例放现有 `tests/sync_call.cpp`（除非 GDI fixture 过重） | **接受；fixture 不成问题**。`BareFixture` 已有 heap/font/synthetic/registration 设施（见 §"测试设施与 fixture 重量"）；不需要第二个 seam 或新 CMake target。`initSurfaces` 非必需，可省。不要改 `tests/gdi.cpp` 的旧路语义。 |
| 6 | 不加新的 mutation 条目 | **接受**。按 `AGENTS.md §5.3/§16` 默认不加；新测试是同步 producer 契约/行为覆盖（EAX 极性、free、栈/停点），不是"改了就是静默用户可见错"的单一守卫。旧 `gdi` 用例已守现有 EAX 极性/堆账。 |

## 守卫结论

**最小必需（建议采用）**：
1. `sync-call/font-enum-complete`：fake seam 逐次返回**不同的非 0 EAX**，记录最后一次；断言
   `s_calls > 1`、`s_last_argc==4`、`args[2]==4`、`args[3]==lparam`、`args[0]/args[1]` 稳定且非 0、
   `ShimOutcomeKind::Normal`、`cleanup==24`、`cpu.eip==ret_ea`、`cpu.esp==entry+24`、
   `cpu.eax==last_fake_eax`、`heap.bytesInUse()` 回到调用前基线。可证"宿主循环 + 共享缓冲 +
   最后一次 EAX + Normal free"。
2. `sync-call/font-enum-stop`：fake 第一次返回 0；断言 `s_calls==1`、`Normal`、`cleanup==24`、
   `cpu.eip==ret_ea`、`cpu.esp==entry+24`、`cpu.eax==0`、堆回基线。钉"回调 EAX=0 是 API 正常返回 0，
   不是 GuestSyncKind::Stop"。
3. `sync-call/font-enum-post-sentinel-unavailable-loud`（需采纳裁决 4）：fixture 正常 setup（含
   `guestSyncSentinel` 成功）后置 `cpu.calls=nullptr`；断言 `Stop`、`!cpu.running`、
   `stop_kind==Trap`、`stop_why` 含 `Unavailable` 与 `EnumFontFamiliesExA`、`s_calls==0`（没进 fake）、
   `cpu.eax==0`、`cpu.eip==ret_ea`、`cpu.esp==entry+24`、`guest_calls_.depth()==0`（没启动旧帧）。
4. **建议加** `sync-call/font-enum-sync-stop`：fake 返回 status 1 且置 `cpu.running=false`；断言
   `s_calls==1`、`Stop`、`!cpu.running`、`cpu.eax==0`、`cpu.eip==ret_ea`、`cpu.esp==entry+24`、
   没有再调 fake。不要断言堆未释放（见建议修 2）。
5. **可选** font 的 Seh/Redirect/Bail：若加，Seh 要断言 `hasRetainedSehFrame()` 并在用例末尾
   `popRetainedSehFrame(&err)`；Redirect/Bail 断言 `cleanup==0`、`cpu.eip==next`、`cpu.esp==entry`。
   这些与 WndProc 用例同形，但能额外钉住 font 的"不继续/不 free"组合。

**红会红吗？** 会。
- 当前 HEAD 的 font shim 完全不走 `callGuestSync`：即使 fake seam 已在，旧路会直接把控制交给
  `calls->start`，`s_calls` 保持 0；`ShimOutcome` 会因 `take_control=true` 且 `cpu.eip=proc`
  成为 `Redirect`，`assert s_calls>...` / `Normal` 必红。sync-stop/Seh/Redirect/Bail 同理。
- 第 3 条在当前 HEAD 会在入口 `gdi32_font.cpp:554` 命中 `cpu.calls==nullptr` ⇒ `shimAbort` 直接
  abort（非零退出，仍属红）；实现拆分后才会走到 `callGuestSync` 的 Unavailable 并响亮停。
- 若实现后 `s_calls` 仍为 0（分支没进/强 seam 没生效）或仍 `Redirect`，测试说明接错，不是"编译绿"。

**断言现实性**：
- `cleanup==24` / `esp==entry+24` 对 Normal/Stop/Unavailable 成立（5 参 stdcall：`4+5*4=24`；
  `take_control=false`），对 Seh/Redirect/Bail 应为 `cleanup==0` / `esp==entry`（`take_control=true`）。
- `eip==ret_ea` 对 Normal/Stop/Unavailable 成立（后两者由 `invokePrepared` 写）。`cpu.eax` 对
  Normal 是 last EAX、对 Stop/Unavailable 是 0。
- fake seam 必须 `s_echo_entry_esp=true`：`callGuestSync` 的 status 0/1/3 会把 9 槽写回 cpu，
  ESP 槽若不回显入口会破坏下一次调用或 `invokePrepared` 的弹参/esp 断言。Stop 还必须
  `s_stop_on_call=true`（fake 置 `running=false`），因为 status 1 本身不设 running
  （`lift_abi.cpp:1691-1695`）。设计 `design.md:278-282,295-300` 已点这两条。
- fake seam 的现有单值 `s_reply` 不够，需要按调用序号返回不同 EAX（并记录）；这是新增的
  test-local 设施，不影响 WndProc 用例（参考 `tests/sync_call.cpp:75-102`）。
- 若 `s_last_callee==0x0045EAC0`，测试的 `proc` 就传这个常量；不执行 guest，fake 只记录 callee，
  所以用真实 EA 也没问题，但断言应与传入值绑定。

**OFF fallback 守卫**：
- **不需要新增**。现有 `gdi` CTest（`CMakeLists.txt:1107-1109`）在弱符号 / OFF 下覆盖旧路：
  多回调、EAX 极性、API 返回值、堆账平衡（`tests/gdi.cpp:448-576`）。只要 U2 保留
  `sentinel==0` 的旧路分支，它应继续绿，且它正是"fallback 未被删"的现成守卫。
- 可选的额外缺口是"强 seam 存在但 `guestSyncSentinel()` 返回 0（无桩页）→ 应回落旧路"；
  S4b 目前也没有这条用例。若父级要守，可加一个不调用 `bind` 的 fixture 用例；否则在设计里
  明记这是未覆盖角落。**不需要**为此改 `gdi.cpp`。
- 若实现后发现 `gdi` 红而新 font 用例绿 ⇒ 旧路被破坏，修 fallback。

**mutation**：按父级裁决 6 不加。若父级以后要一条，真正有意义的机制是 font 同步循环的
EAX 极性 / free 出口，而不是 `sync-call` 计数；不要给计数类读数加条目。

## 风险 / `<待核>`

1. **U1 前置（硬依赖）**：`0x45EAC0` 必须 specialized 且 kind=0；否则第一次 font 回调即
   `@lift_proto_sync_not_dabi`（stop_why 点名 EA）→ 进程在 boot 内响亮停，到不了 frames 240。
   判定必须读 ON 生成日志/IR，不可用 boot 绿反推。`<待核>`（U1 落地后重读）。
2. **`0x45F6C0` 仍是 U 体**：U1 去掉 fs/gs 后它大概率仍被 S5 挡（至少 `0x45F767` 的 font 槽及
   `0x45FD3B` 的 `CreateFontIndirectA` 等都不在壳清单）。这意味着 U2 会是第一次在"U 体调用的
   shim"里执行 `callGuestSync`。结构上 `@lift_call_guest_sync` 与 D 入口支持不依赖调用方 ABI
   （`lift_gen_emit.cpp:10392,10447`），但需要 boot-240 实测确认；`<待核>`。U2 不得为此把
   `EnumFontFamiliesExA` 加壳或加 roots。
3. **ECX 差异**：见必须修 3。当前路径不可观察（调用者 `0x45F76D` 重写 ECX；回调序言不读 ECX），
   但设计需显式接受，不能写"逐项等价"。
4. **`Normal && !cpu.running`**：见必须修 4。`callGuestSync` 的 status 0 不检查 running
   （`:1683-1689`）；真实 IR 中真停机路径应走 status 1（`lift_proto_stop` 等），但多回调循环
   一旦遇到异常组合会继续发下一次回调。推荐设计写死规则，不要留下 `<待核>` 给实现者猜。
5. **SEH handler `0x515560` / fs:0 帧**：U2 不改 `0x45EAC0` 的 D 体或 SEH 机制；U1 后正常回调
   不触发异常。真正的异常展开是否可达 `0x515560` 属既有 SEH 路径 `<待核>`；`retainSyncFrameForSeh`
   只保留栈顶已知偏差（`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`），嵌套 sync 的 SEH 未验证。不要在 U2 改。
6. **嵌套/重入**：`callGuestSync` 使用线程局部 `g_proto_host`；外层 D 体由 `lift_proto_shim_shell`
   在 shim 返回后 `cpu→h.state` 重新同步（`lift_abi.cpp:1395-1431`），U 体调用方不用 `h.state`。
   结构上嵌套可工作，但 `<待核>`（无路由/测试覆盖）。U2 不应把嵌套当作已测。
7. **`callGuestSync` 的"本段保持旧路"文案**（`:1629`）与 font 的"取得哨兵后必须响亮停"矛盾：
   仅 `pushSyncFrame` 失败这一个 Unavailable 子情形会打；其余 Unavailable 静默。行为上由 font
   的响亮停覆盖（不得回旧路），但日志可能误导操作者；建议在 font 消息/注释中点明，或另开单
   把共享文案改中性。不要因此改 ABI。
8. **Stop/非 Normal 不 free**：已接受。若未来要让 Stop 可恢复且有堆账要求，另裁；当前不要
   在测试里锁死泄漏。
9. **预期读数**：boot 18 / SAVE10 60 都是基于当前日志的 +16 推算；U1 落地后必须重读基线
   （U1 可能改变 specialized 数，但不应改变 sync-call 的路由；仍以实测为准）。`<待核>`。
10. **文档/需求一致性**：`rest-producers.md:241`（Unavailable 留旧路）、`:295`（SAVE10 未见）、
    `:346-348`（boot 16）、`impl.md:189`（font 未迁）在 U2 后是过时口径；设计不直接改 docs（父级
    另行收口），但验收记录必须写全新事实，不能引用旧基线。另有 `tests/gdi.cpp:24-27`、
    `src/aot/aot_run.cpp:20` 等注释可顺手清理（后者已因 `GuestCallStack::resume` 的 Guard 有些陈旧，
    不要把它算作 U2 引入）。
11. **S4b-inherited 边界**：`take_control && cpu.eip==ret_ea ⇒ Normal`（`core/shims.cpp:777-779`）
    意味着若某个 Redirect/Bail 的 `next` 恰好等于本 shim 的 `ret_ea`，会被归 Normal 且 `cleanup=0`。
    对 font，Bail/Redirect 的 next 来自回调自己的 `ret`/handoff 目标，正常不等于 shim 的返回地址
    `0x45F76D`；S4b 已接受同一形状。无本路径证据，仅记录，不阻塞。

## 父级需要额外决策/确认的点

- 必须修 3（ECX）与 4（Normal+running）：本复审只指出事实与可选处理，**不替父级改政策**。
  若父级坚持"与旧路严格等价"，则需要动 `callGuestSync`/helper（本轮范围外）；否则按 S4b
  先例显式接受并写进设计交付。
- 必须修 2/5/6/7 属于设计文本补全与注释，不改变父级既定决策。

（本次复审未构建、未跑测试、未运行游戏；以上读数均来自现成日志、源码与 `.lst` 的只读查询。）
