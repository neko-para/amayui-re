# v13 U2 设计：font `EnumFontFamiliesExA` 回调生产者同步化

- 日期：2026-12-15（win32；**只读设计**：未改产品代码 / 文档 / 需求 / 构建，未 commit）
- 树：`E:\Projects\amayui-re`（main，真相/文档）与 `E:\Projects\amayui-re-dev`（dev，代码），HEAD 均为 `ab63a3c1`
- 前置：U1（`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K`）把 `0x45EAC0` 变成 D-ABI 入口；U2 只依赖这一条，不扩展回调 EA 根 / 选中集
- 说明：代码行号均按当前 HEAD 重新定位（不是旧设计稿的行号）；`<待核>` 表示需要实现期读数或父级裁决

---

## 结论 / 推荐方案

**推荐**：在 `src/win32-shim/gdi32_font.cpp` 的 `shimEnumFontFamiliesExA` 内加一条 `proto::guestSyncAvailable()` 分支，用**宿主 `for` 循环**逐条调用 `proto::callGuestSync(cpu, "EnumFontFamiliesExA", proc, sentinel, {lf_ea, tm_ea, 4u, lparam}, 4)`：

- `Normal`：按 `r.eax == 0` 停止 / 非 0 继续，保持 **API 返回值 = 最后一次回调 EAX**；只有 `Normal` 的“停止/完成”出口才 `free(lf_ea)` + `free(tm_ea)`。
- 结构不可用（`guestSyncAvailable() == false` 或 `guestSyncSentinel` 返回 0）：**原样走旧 `calls->start` / resume 路径**（OFF / 无桩页 / 测试夹具）。
- 已取得哨兵后：`Stop` / `Seh` / `Redirect` / `Bail` 按 S4b 的 outcome 表上行；`Unavailable`（取得哨兵后的运行期前置失败）**响亮停**，⛔ 不静默回退旧路。
- 不改 `callGuestSync` ABI、不改 closure / 根 / 选中集、不改 `kTakeControlImports`；建议**不**把 `gdi32!EnumFontFamiliesExA` 加入 `shimShellMigrated`（理由见 §“待父级裁决”）。（历史句；2026-12-16 C2-S5 B2a 后该槽已入 `shimShellMigrated`。）

范围：`gdi32_font.cpp` 的同步循环 + 一个纯 C++ fake-seam 测试（建议加进现有 `tests/sync_call.cpp`）+ 注释；无生成物形状改变。

---

## 已核事实（代码 / 日志 / 既有读数）

> 路径标注：代码路径相对 `E:\Projects\amayui-re-dev`；文档 / 日志路径相对 `E:\Projects\amayui-re`（main）。

### A. 回调 EA 与 U1 依赖

1. `0x45EAC0` 是 `EnumFontFamiliesExA` 的引擎回调（`gdi32_font.cpp:447-465` 的注释 + `rest-producers.md:35-36,57-64`）；它是 closure root，但当前被 D-ABI fs/gs 门拒：
   - `docs/03-emulator/v13/split8/logs/on-repro-gen.log:132`：
     `skip 0x45EAC0 proto-dabi: fs:/gs: memory operand @ insn 0x45EACA @ 0x0045EAC0`
   - S4b 后的 ON 生成日志同样保留：`.tmp/v13-s4b/impl/on-gen.log:151`（`skip 0x45EAC0`）。
   - `aot/closure.txt:431` 有 `0x0045EAC0`（间接入口根，旧稿行号；当前仍为 root）。
2. `0x45EAC0` 的静态形状（`fsgs-design.md:24,73-75`、`rest-producers.md:57-64`）：
   - 仅 `fs:0` 的 32 位 `mov` 读/写三处（`0x45EACA` / `0x45EAE5` / `0x45EB8D`），无 `gs:`、x87/SSE/div/atomic/段寄存器形式；
   - 5 个直接 call 目标都有 closure 根且当前 specialized（`0x40C210` / `0x457B90` / `0x45E6C0` / `0x4E6F18` / `0x4E73EB`）；
   - SEH handler 在 `0x515560`（`FUNCTION CHUNK`，**不是**独立根 / 分量）——异常路径未验证（`fsgs-design.md:75,441`）。
   - 推断：U1 去掉 fs/gs 后 `0x45EAC0` 预计进入 specialized（`<待核>`：需 U1 的 ON 生成日志确认 `skip 0x45EAC0` 消失、`le_hit_45EAC0` 出现）。
3. `0x45EAC0` 在 boot-240 被调用 16 次（既有读数）：
   - `.tmp/v13-s4b/impl/boot240.log:258-259`：`回调 16 条族名` + `枚举完成：16 条族名`（S4b 时仍走旧路）。
   - SAVE10 的 S4b 日志也有同样 16 条：`.tmp/v13-s4b/impl/save10.log:260-261`（旧稿 `rest-producers.md:295` 说 SAVE10“未见”，与当前 S4b 日志不一致；U2 预期读数应以当前日志为准）。

### B. 调用者与生产者的实际调用面

1. 唯一静态调用点是 `0x45F767 call EnumFontFamiliesExA`：
   - `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:150332`（函数 `0x45F6C0` 起 `:150252`，`endp` 约 `:151088`）。
   - import 槽 `0x0051D048`（`docs/03-emulator/residual-api/imports.md:552`；`.lst` 导入数据行 `:406283-406284`）。
2. 该调用者 `0x45F6C0` 目前也被 fs/gs 门 skip：
   - `.tmp/v13-s4b/impl/on-gen.log:152`：`skip 0x45F6C0 proto-dabi: fs:/gs: memory operand @ insn 0x45F6CA @ 0x0045F6C0`
   - 静态画像 `.tmp/v13-s4b/fsgs_profile.json` 的 `root=0x0045F6C0` 条目（约 `:4093`）显示 x87/sse/div/atomic/seg/shiftmem/indirectCall **全为 0**，只有 3 个 fs:0 站点。
   - 该函数体（`.lst:150252-151088`）除 `EnumFontFamiliesExA` 外还调用 `CreateFontIndirectA` / `SelectObject` / `GetGlyphOutlineA` / `DeleteObject` 等 GDI 导入（`.lst` 函数体内的 `call` 列表）。
   - **推断（未实测）**：U1 去掉 fs/gs 后，`0x45F6C0` 在 D-ABI 探针里会撞上 `S5: call site`（首先很可能是 `0x45F767` 的 `EnumFontFamiliesExA` 槽；即使补了它，后面还有 `CreateFontIndirectA` 等 GDI 槽未入壳），因此它很可能仍是 skip、仍由 U 体执行，从而 **U2 生产者的调用点仍在 U 体**。需 U1 的 ON 生成日志确认 `<待核>`。
3. `gdi32!EnumFontFamiliesExA` 当前在 `kTakeControlImports`（`src/gen/lift_iat.cpp:51-62`，注释“guest 回调”），不在 `shimShellMigrated`（`src/gen/lift_iat.h:169-350` 的清单里没有 gdi32 字体槽）；S4b 只加了 WndProc 家族 6 槽（`lift_iat.h:328-349`）。（历史句；2026-12-16 C2-S5 B2a 后该槽已入 `shimShellMigrated`。）`lift_iat.h:162-164,333-334` 的注释仍写着 `EnumFontFamiliesExA`“还没迁同步”。这是注释现状，不是行为判据。

### C. 生产者当前实现（`src/win32-shim/gdi32_font.cpp`，当前 HEAD）

1. 入口签名 / 参数（`:538-542`）：`hdc = call.u32(0)`、`logfont_in = call.u32(1)`、`proc = call.u32(2)`、`lparam = call.u32(3)`；注册为 `Conv::Stdcall, 5`（`:781`）。
2. 入口检查：
   - `requireDc`（`:543`）；`hostThreadGate(..., HostQueue, "EnumFontFamiliesExA")`（`:544-547`，LoudStop 时 `call.result=0` 返回）；
   - `requireFonts`（`:548`）；`proc == 0` ⇒ 日志 + `call.result=0` 返回（`:549-553`）；
   - `cpu.calls == nullptr || cpu.heap == nullptr || !cpu.heap->ready()` ⇒ `shimAbort`（`:554-556`）；
   - `gdiTextMetrics` 失败 ⇒ 日志 + `call.result=0` 返回（`:557-562`）。
3. 分配与上下文（`:563-611`）：
   - guest heap 分配 `lf_ea`（`kLogFontSize=60`）、`tm_ea`（`kTextMetricSize=56`），失败则 free 已分配的并 `shimAbort`（`:563-569`）；
   - `EnumFontCtx`（`:497-507`）：保存 `lf_ea/tm_ea/proc/lparam/cleanup/charset/desc/names/index`；`ctx->cleanup = 4u + call.stdcall_bytes`（`:576`；5 参 stdcall ⇒ `stdcall_bytes=20`，`cleanup=24`）；
   - 族名表：`fontConfig().use_engine_name` 时 1 条 A/B 名单（`:586-595`），否则 16 条 `kEnumFamilyNames` 经 `utf8ToCp932`（`:596-609`）；
   - `writeTextMetricA` + 第一条 `writeEnumLogFont(..., 0)`（`:610-611`）。
4. 旧续延状态机（`:613-679`）：
   - `X86* cp = &cpu`（`:613`）；`cont` lambda（`:623-662`）接收回调 EAX（`result`）：
     - `result == 0`：日志“第 N 条…返回 0 ⇒ 停止枚举”；若 `cp->heap != nullptr` 则 free `lf_ea`/`tm_ea`；`*shim_result = 0`；返回 `true`（`:625-635`）；
     - 非 0：`++c->index`；若 `index >= names.size()`：日志“枚举完成”；free 两个缓冲；`*shim_result = result`；返回 `true`（`:636-645`）；
     - 否则 `writeEnumLogFont(*cp, *c, c->index)`，再次 `calls->start(...)`（args `{lf,tm,4,lparam}`，cleanup=`c->cleanup`，续延 `nullptr`）：启动失败则日志、free、`*shim_result=0`、返回 `true`；成功返回 `false`（`:647-661`）；
   - 首次：`call.take_control = true`（`:664`），`calls->start(...)`，args 同上、`cleanup=ctx->cleanup`、传入 `cont`（`:666-669`）；`started == false` ⇒ free、`take_control=false`、`shimAbort`（`:670-675`）；
   - 初始日志在 start 成功后打（`:676-678`）。
5. 语义要点（已有注释 `:614-622`）：极性是“非 0 = 继续，0 = 停止”；返回值 = 最后一次回调 EAX；`lf_ea`/`tm_ea` 每次 API 调用只分配一次、在所有回调结束后释放一次。`EnumFontCtx` 的 `cleanup` 只服务旧 `GuestCallStack` 路径。

### D. 同步调用 API（已建立，U2 不重设计）

1. `proto::guestSyncAvailable()`（`src/aot/lift_abi.h:566-568`）：接缝探针 `lift_call_guest_sync_present()==1`；OFF/无生成物为 false。
2. `proto::guestSyncSentinel(cpu, &why)`（`lift_abi.h:587-590`，实现 `src/aot/lift_abi.cpp:1508-1523`）：懒登记 `lift!__guest_sync_return`，由 `ShimRegistry::addRuntime` 发号；返回 0 表示结构上无桩页/无注册表。
3. `proto::callGuestSync(cpu, api, callee, ret_sentinel, args, argc)`（`lift_abi.h:592-599`，实现 `lift_abi.cpp:1595-1723`）：
   - 签名无 `cleanup_bytes`、无 `callee_ecx`；`args` 是被调回调自身的参数；在当前 guest 栈压 `argc` 个参数 + 哨兵（`frame_esp = esp - 4*(argc+1)`）；
   - `Normal`（status 0）：9 槽已回写 `cpu`，`r.eax` 有效；`Stop`（status 1）、`Seh`（status 3）、`Redirect`（0x40000000）、`Bail`（0x80000000|EA）原样上行；
   - `Unavailable` 的返回条件（`lift_abi.cpp:1600-1606,1628-1631`）：`!guestSyncAvailable()`、`cpu.calls==nullptr`、`callee==0`、`ret_sentinel==0`、`argc!=0 && args==nullptr`、`cpu.esp()<need`、帧区间未提交、`pushSyncFrame` 失败；
   - status 3 时 `retainSyncFrameForSeh`（`lift_abi.cpp:1647-1660`）；非 3 时 `popSyncFrame` 失败也会置停并返回 `Stop`（`:1661-1677`）；
   - `Unavailable` 的早期返回不会调用生成物接缝；`pushSyncFrame` 失败会打一行 `[sync-call] ... 本段保持旧路`（`:1628-1631`），但发起方仍必须自己决定是否回旧路。
4. 旧 `GuestCallStack` 接口（`core/guest_call.h` / `core/guest_call.cpp`）：旧路 `start` 用 `cleanup` 弹“发起 shim”的返回地址 + 参数；同步路不需要 `cleanup`，Normal/Stop 由 `invokePrepared` 在 `take_control=false` 时弹 `4+stdcall_bytes`（`core/shims.cpp:750-754`）；`take_control=true` 时按 `popped_bytes`（缺省 0，`shims.cpp:775-782`）。旧路 `resume` 语义见 `core/guest_call.cpp`，U2 不改。

### E. 可复用的 S4b 生产者模式（`src/win32-shim/user32_window.cpp`）

- `wndProcSyncCall`（`:141-214`）：
  - 先 `!w || w->proc==0` ⇒ 返回 false（不适用）；
  - `!proto::guestSyncAvailable()` ⇒ 返回 false（结构不可用，走旧路）；
  - `guestSyncSentinel` 返回 0 ⇒ 返回 false（结构不可用，走旧路）；
  - 调用 `proto::callGuestSync(cpu, api, w->proc, sentinel, args, 4)`；
  - `Normal`：`call.take_control=false`，执行调用方 `on_normal`；
  - `Stop`：`call.result=0`、`take_control=false`；
  - `Seh`：`take_control=true`、`cpu.eip=kSehDispatchEa`、`result=0`；
  - `Redirect` / `Bail`：`take_control=true`、`cpu.eip=r.next`、`result=0`；
  - **取得哨兵后仍得到 `Unavailable`**：`cpu.running=false`、`stop_kind=Trap`、`stop_why` 点名 api、`call.result=0`、`take_control=false`、stderr `[sync-call] ⛔ ...`，返回 true（不落回旧路）。
- 各 WndProc 生产者把 `Normal` 的宿主副作用包在 `on_normal` 内；非 Normal 不做（例如 `DestroyWindow` 不销毁窗口，`UpdateWindow` 不清无效区）。旧 `startWndProc`/`finishShim` 保留为 OFF/结构不可用 fallback（`:120-139`，`:287-431` 各生产者）。
- 现有 WndProc 行为守卫：`tests/sync_call.cpp:409-539`（DestroyWindow Normal/Stop/Redirect/Seh/Bail）、`:542-614`（ShowWindow）、`:617-693`（CreateWindowExA）、`:696-799`（UpdateWindow）、`:802-826`（SendMessageA）、`:828-857`（取得哨兵后 `cpu.calls=nullptr` 的 Unavailable 响亮停）。

### F. 现有字体相关测试与既有读数

1. `tests/gdi.cpp`：
   - 头注 `:24-27`：`EnumFontFamiliesExA` 当前是唯一必须走 `GuestCallStack` 的 shim，测试用宿主侧回调替身（不执行 guest 指令）；
   - `EnumDriver`（`:145-178`）逐帧读 shim 铺好的 LOGFONT、记录名字/charset/lparam、调 `resumeCallback`；
   - `enumFamilies`（`:180-190`）直调 shim 后 pump；
   - 用例：`enum-font-families`（`:448-476`，多条、lParam、返回非 0、5 个目标族名、charset=0x80）、`enum-font-families-stop`（`:542-561`，返回 0 ⇒ 只 1 条、API 返回 0、堆账回到基线）、`enum-font-families-complete`（`:563-576`，全部继续 ⇒ 堆账回到基线）。
   - 这些用例在 OFF/无强 seam 时仍走旧路；是 OFF fallback 的现成回归面。
2. `tests/sync_call.cpp`：`lift-sync-call` 在自己的 TU 定义强 `lift_call_guest_sync` / `lift_call_guest_sync_present`（`:75-102`），覆盖 runtime 弱 stub；测 C++ 侧 status 映射、帧登记、错误文案、WndProc producer 接线；**不**测生成物 `@lookup_entry`，也**不**覆盖 font shim。
3. 既有 S4b 读数（不是本轮重跑）：
   - boot-240（ON/split=8）：`.tmp/v13-s4b/impl/boot240.log:3241` **`sync-call=2 sync-call-ok=2 sync-call-stop=0`**；font 16 条回调仍走旧路（`:258-259`）；`docs/03-emulator/v13/s4b/impl.md:132-139` 记录同一读数与指纹（exit 0、stop `00498AE4`、frames 240、arena `108595152/108595152/21`、misses=0）。
   - SAVE10（ON/split=8）：`.tmp/v13-s4b/impl/save10.log:72357` **`sync-call=44 sync-call-ok=44 sync-call-stop=0`**；font 16 条回调（`:260-261`）；`impl.md:142-152` 记录 `scenario-save10: survived`、`plugin-exit @ 00498AE4`。
   - 旧稿 `rest-producers.md:346-348` 的“boot-240 `sync-call=16`”是 **C1 时代基线（当时 `sync-call=0`）**；S4b 已把 boot 基线变成 2、SAVE10 变成 44，U2 的预期应在此基线上加 16。
4. `lift_abi.h` / `lift_abi.cpp` 的 sync API 现有语义已被 `tests/sync_call.cpp:162-356`（Seh/Normal/Stop/Redirect/Bail/bad-status/文案）和 WndProc 用例覆盖；U2 不改这些文件。

---

## 现路径与目标路径

### 1. 现路径（逐步）

1. shim 入口做参数读取、DC/gate/font/proc/heap 检查；分配 `lf_ea`/`tm_ea`；构造 16 条（或 A/B 1 条）名字；写 `TEXTMETRICA` 和第一条 `LOGFONTA`。
2. 设 `call.take_control = true`，以 `GuestCallStack::start(proc, {lf_ea, tm_ea, 4, lparam}, cleanup=4+5*4, cont)` 铺**第一个**回调帧；guest 在后续派发中执行 `0x45EAC0`，`retn 10h` 回到续延桩，`resume` 调 `cont(EAX)`。
3. 续延每条回调：
   - 回调 EAX = 0 ⇒ 停止，free 两个缓冲，API 返回值 0（`Normal` 完成，但 `call.take_control` 仍为 true 直到续延收尾）；
   - EAX ≠ 0 ⇒ `index++`；
     - 已到末尾 ⇒ “枚举完成”，free，API 返回值 = 这次 EAX；
     - 未到末尾 ⇒ 写 `index` 对应的 LOGFONT，再 `start` 下一帧；下一帧启动失败 ⇒ free，API 返回值 0（不再发回调）；
   - 首次 `start` 失败 ⇒ free，`take_control=false`，`shimAbort`。
4. 每次“下一帧”都复用同一对 `lf_ea`/`tm_ea`，所有回调结束后只 free 一次。`cleanup=24` 只用于旧 `GuestCallStack::resume` 弹“发起 shim”的返回地址 + 5 个参数；回调自身的 `retn 10h` 弹它自己的 4 个参数与续延桩返回地址。

### 2. 目标路径（同步分支）

**结构**（推荐；分支放在名字构造 / 第一次 `writeEnumLogFont` 之后、旧 `X86* cp` / `cont` 定义之前）：

```cpp
// 1) 先决定本调用是否走同步路（结构判据）
const bool sync_seam = proto::guestSyncAvailable();
std::uint32_t sentinel = 0;
const char* why = nullptr;
if (sync_seam) sentinel = proto::guestSyncSentinel(cpu, &why);
// ⚠ 旧路需要 cpu.calls；同步路不先 abort，让 callGuestSync 的 Unavailable 走响亮停
if (sentinel == 0 && cpu.calls == nullptr) shimAbort("gdi32", "EnumFontFamiliesExA", ...);
if (cpu.heap == nullptr || !cpu.heap->ready()) shimAbort("gdi32", "EnumFontFamiliesExA", ...);

// 2) 分配 lf/tm、准备 names（与现有 :563-611 相同）
// 3) sentinel != 0 ⇒ 同步循环：
if (sentinel != 0) {
    // 初始日志（复用现有文案；放在循环前，语义内容与旧路相同）
    for (std::size_t index = 0;;) {
        const std::uint32_t args[4] = {lf_ea, tm_ea, 4u /* TRUETYPE_FONTTYPE */, lparam};
        const auto r = proto::callGuestSync(cpu, "EnumFontFamiliesExA", proc, sentinel, args, 4);
        switch (r.kind) {
            case proto::GuestSyncKind::Normal:
                break;
            case proto::GuestSyncKind::Stop:
                call.result = 0; call.take_control = false; return;      // 不 free
            case proto::GuestSyncKind::Seh:
                call.take_control = true; cpu.eip = kSehDispatchEa;
                call.result = 0; return;                                 // 不 free
            case proto::GuestSyncKind::Redirect:
            case proto::GuestSyncKind::Bail:
                call.take_control = true; cpu.eip = r.next;
                call.result = 0; return;                                 // 不 free
            case proto::GuestSyncKind::Unavailable:
                // 取得哨兵后的运行期前置失败 ⇒ 与 wndProcSyncCall 相同的响亮停
                cpu.running = false; cpu.stop_kind = HostStopKind::Trap;
                // stop_why = "proto-dabi: EnumFontFamiliesExA 同步调用在取得哨兵后返回 Unavailable ..."
                call.result = 0; call.take_control = false;
                std::fprintf(stderr, "[sync-call] ⛔ ...");
                return;                                                  // ⛔ 不落回旧路
        }
        // Normal：
        if (r.eax == 0) {                       // 回调返回 0 = 停止枚举
            // 与旧续延 :625-634 相同日志
            free lf_ea/tm_ea (if heap != nullptr);
            call.result = 0; call.take_control = false; return;          // API 返回值 = 0
        }
        ++index;
        if (index >= names.size()) {            // 全部回调结束
            // 与旧续延 :637-644 相同日志
            free lf_ea/tm_ea (if heap != nullptr);
            call.result = r.eax; call.take_control = false; return;      // API 返回值 = 最后一次 EAX
        }
        writeEnumLogFont(cpu, *ctx, index);      // 写下一帧共享 LOGFONT 后继续
    }
}

// 4) sentinel == 0 ⇒ 现有旧路（:664 的 take_control=true + calls->start + cont）原样执行
```

要点 / 必须保持的语义：

- 回调参数是 **`{lf_ea, tm_ea, 4u, lparam}`、`argc=4`**（回调签名 4 参），不是 shim 自己的 5 个参数；`4u` 是 `TRUETYPE_FONTTYPE`。
- **回调 EAX 的极性**：非 0 继续、0 停止。`Normal` 且 EAX=0 时 shim 仍**正常返回**（`call.result=0`、`take_control=false`、`ShimOutcome::Normal`），不是 sync 的 `Stop`。
- **API 返回值 = 最后一次回调 EAX**：`Normal` 全部跑完取最后一次 `r.eax`；EAX=0 停止时取 0。
- **`call.take_control`**：`Normal` / `Stop` 必须为 `false`（让 `invokePrepared` 弹发起 shim 的 `4 + call.stdcall_bytes = 24` 并写 `ret_ea`）；`Seh` / `Redirect` / `Bail` 必须为 `true`（不弹参，上行 `eip`）。旧路仍按原样置 `true`。
- **不传 cleanup / 不填 `popped_bytes`**：`callGuestSync` 没有 cleanup 参数；发起 shim 的弹参由 `invokePrepared` 在 `take_control=false` 时完成。`ctx->cleanup` 和 `popped_bytes` 只服务旧 fallback，U2 不碰。
- **共享缓冲只分配一次、只在 Normal 的停止/完成出口 free 一次**；`writeEnumLogFont` 在每次继续前覆盖同一 `lf_ea`。
- **日志**：保留现有两条关键读数（初始“回调 %zu 条族名…”和结束“枚举完成/第 N 条后返回 0…”），以便 boot/SAVE 读数和人工复核；初始日志在同步循环前打，旧路仍在 start 成功后打（内容、数量一致）。
- **旧路原样**：`cont` / `calls->start` / `finish` 语义保留；同步分支的所有出口都必须 `return`，避免落进旧路的 `take_control=true`。

### 3. 旧续延状态机 → 新循环的逐项对照

| 旧续延状态 / 出口 | 旧行为 | 新同步循环行为 | 是否保留 / 说明 |
|---|---|---|---|
| 首次/后续 `calls->start` 成功 | `take_control=true`，控制交给 guest | 不再使用；每轮 `callGuestSync` 同步跑完 | **改变**：ON 主路不再经过 `calls->start`；旧路仅在结构不可用时保留 |
| 回调 EAX == 0 | 日志；free lf/tm；shim result = 0；结束 | `Normal` + `r.eax==0`：同日志、同 free、result=0；`take_control=false` | **保留语义**；新的 Normal 由 `invokePrepared` 弹参 |
| 回调 EAX ≠ 0，尚有下一条 | `index++`；写下一 LOGFONT；再 `start`；`return false` | `index++`；写下一 LOGFONT；继续循环 | **保留**（第 N 条的顺序、共享缓冲） |
| 回调 EAX ≠ 0，已是最后一条 | `index>=size`；日志完成；free；result=最后 EAX | 同：日志、free、`call.result=r.eax` | **保留** |
| 非最后一条的 `start` 失败 | 日志；free；shim result=0；返回（Normal 完成） | 无对应旧 `start`；若 `callGuestSync` 成功但下一次失败，则其结果为 `Unavailable`/`Stop` 等，按 outcome 表**不 free、响亮停/上行** | **有意改变**：同步路径不把“下一次起不来”伪装成 result=0；这是 `callGuestSync` 既定契约（入口非 D 明亮响停、post-sentinel Unavailable 响亮停） |
| 首次 `start` 失败 | free；`take_control=false`；`shimAbort` | 若同步入口不可用（`Unavailable` 且尚未进 seam/已取得哨兵后）分别：结构不可用 ⇒ 旧路；取得哨兵后 ⇒ 响亮停（不 abort） | **有意改变 / 需接受**：按 S4b 口径把运行期前置失败升级为 Trap 响亮停；结构不可用仍可走旧路 |
| 回调 EAX 为 0 但 `cpu.running` 已 false 等 | 旧续延不会运行（控制已停） | 正常来说 `callGuestSync` 会返回 `Stop` 而不是 `Normal`；若出现 `Normal` 且 `!cpu.running`，建议视作基础设施 Stop（不再发下一次回调） | **建议防御性检查**（见风险） |
| `proc` 不是 D 入口（U1 未完成 / 运行期别的 EA） | 旧路可能仍能通过派发表/旧体运行 | `callGuestSync` 的 `@lookup_entry.kind!=0` ⇒ `@lift_proto_sync_not_dabi` ⇒ `Stop`，响亮停并点名 EA | **既定契约**：不静默回退；U1 必须保证 `0x45EAC0` 是 kind=0 |

---

## OFF fallback 与同步 outcome 处理

### 1. OFF / 结构不可用（`Unavailable` 的前哨）

| 情形 | 处理 |
|---|---|
| OFF 构建 / 测试夹具无强 seam（`guestSyncAvailable()==false`） | 不调用 `guestSyncSentinel` / `callGuestSync`，原样走旧 `calls->start` + `cont`（含 `take_control=true`、`ctx->cleanup`、`resume`）。`off` 的 `gdi` 测试继续覆盖。 |
| ON 但没有可用桩页/注册表（`guestSyncAvailable()` 但 `guestSyncSentinel` 返回 0） | 同上，旧路 fallback；不写死哨兵、不 silent 变化。 |
| `cpu.calls==nullptr` 且走旧路（OFF/结构不可用） | 保留旧入口的 `shimAbort`（旧路本来就无回调栈可用）。 |
| `cpu.calls==nullptr` 且同步路已取得哨兵 | **推荐**：不要提前 abort；让 `callGuestSync` 返回 `Unavailable`，按下方“取得哨兵后 Unavailable”响亮停（与 S4b `wndProcSyncCall` 一致，且可被测试覆盖）。若父级要求完全保留旧入口 abort，则此格改为 abort；那会把 `calls==nullptr` 归到结构不可用而不是运行期失败，见待裁决。 |

### 2. 取得哨兵后的 outcome 表（font 专用）

| `GuestSyncKind` | `call.result` | `call.take_control` | `cpu.eip` | 宿主副作用 / free | 备注 |
|---|---:|---|---|---|---|
| `Normal` + `r.eax == 0` | `0` | `false` | 不写（`invokePrepared` 写 `ret_ea`） | 日志；free `lf_ea`/`tm_ea`；停止枚举 | API 正常返回，返回值 0；不是 Stop |
| `Normal` + `r.eax != 0` 且还有下一条 | 暂不写 | `false` | — | 写下一 LOGFONT；继续循环 | — |
| `Normal` + `r.eax != 0` 且最后一条 | `r.eax` | `false` | 不写（`invokePrepared` 写 `ret_ea`） | 日志“枚举完成”；free；结束 | API 返回值 = 最后一次 EAX |
| `Stop` | `0` | `false` | 不写（`invokePrepared` 写 `ret_ea` 并弹参） | ⛔ 不继续、⛔ 不 free；`cpu.running` 已由 runtime 置 false | 与 S4b 同一口径；旧路此时 `take_control=true` 不弹参，**接受 Stop 现场差异** |
| `Seh` | `0` | `true` | `kSehDispatchEa` | ⛔ 不继续、⛔ 不 free；同步帧已 retain | 不重建帧；等 `AotHost::pumpSyntheticEas` 在 SEH 收口后 pop retained frame |
| `Redirect` | `0` | `true` | `r.next` | ⛔ 不继续、⛔ 不 free | 原样上行；外层归 `ShimOutcome::Redirect` |
| `Bail` | `0` | `true` | `r.next` | ⛔ 不继续、⛔ 不 free | 与 S4b 一样在 shim 出口并入 `Redirect`（`shims.cpp:777-780`） |
| `Unavailable`（**取得哨兵后**） | `0` | `false` | 不写（`invokePrepared` 写 `ret_ea`） | ⛔ 不继续、⛔ 不 free、⛔ 不落旧路；`cpu.running=false`、`stop_kind=Trap`、`stop_why` 点名 api，stderr `[sync-call] ⛔` | 与 `wndProcSyncCall` 同一响亮停；`callGuestSync` 可能已打印“本段保持旧路”，但发起方**不得**据此 fallback |

说明：

- `Normal` 的 `r.eax` 是唯一有效返回值；非 Normal 的 `eax` 字段不读。
- `Seh` / `Redirect` / `Bail` 的 `call.result=0`、`take_control=true` 与 S4b 完全同形；`invokePrepared` 在 `take_control` 下不弹发起 shim 的参数，`cpu.eip` 由我们写。
- **不要**在非 Normal 路径 free `lf_ea`/`tm_ea`：旧续延在 Stop/Seh/Redirect/Bail 下不会执行 free；且 SEH handler / 改道目标可能仍需要这些缓冲。它们只在 Normal 的“停止/完成”出口 free。Stop 是终态，留下的两小块 guest heap 与旧路径现场一致 `<待核：是否需要为长期可 resume 的 stop 补清理>`。
- **不要**设置 `call.popped_bytes`；它只服务旧 `finishGuestCallback` 路径（`core/shims.h:60-67`）。
- **不要**把 `ctx->cleanup` 传给 `callGuestSync`，也不要手动 `cpu.esp() += cleanup`；Normal/Stop 的 `4+stdcall_bytes` 由 `invokePrepared` 弹（与 S4b 相同）。

### 3. 与 WndProc S4b 模式的可复用 / font 特有部分

- **可复用**：`guestSyncAvailable()` → `guestSyncSentinel` 的结构判断；`callGuestSync` 调用；`Switch` 的 outcome 映射（Normal 才执行宿主续延；Stop/Seh/Redirect/Bail 的 `call`/`cpu` 写法；取得哨兵后 Unavailable 的响亮停）；`call.take_control` 的 false/true 规则；不传 cleanup / 不填 popped_bytes；哨兵必须由 `guestSyncSentinel` 发号而不是字面量。
- **font 特有**：
  - 多回调 **宿主循环**（不是单次回调）：每轮都要在两次调用之间写下一份共享 `LOGFONT`；
  - `Normal` 的 `r.eax` 有业务含义（0 停止 / 非 0 继续），且 **API 返回值 = 最后一次回调 EAX**；
  - 共享 `lf_ea`/`tm_ea` 的分配/释放纪律只属于 font；
  - `Normal` 停止/完成出口才 free；非 Normal 不 free；
  - `proc` 是运行期参数，不是窗口对象字段。
- **不建议**为了复用把这套逻辑做成新的通用 helper / 改 `callGuestSync`；当前 `callGuestSync` 签名对 font 足够（4 参 stdcall、返回值走 EAX、无 this/ECX/sret/浮点）。WndProc 的 helper 留在 user32；font 在 gdi32_font.cpp 内写等价 switch 即可（或只做一个本地小 helper 负责 outcome 映射）。

---

## 守卫与验证计划

### 1. 现有覆盖（不改）

- `tests/gdi.cpp`（CTest `gdi`，OFF 无强 seam）：`enum-font-families` / `enum-font-families-stop` / `enum-font-families-complete` 覆盖**旧路**的多回调、EAX 极性、API 返回 0/最后一次 EAX、堆 free 平衡。U2 保留旧路 ⇒ 这些用例应继续绿；它也是“OFF fallback 未删”的现成守卫。
- `tests/sync_call.cpp`（CTest `sync-call`，强 seam）：覆盖 `callGuestSync` 的 Normal/Stop/Seh/Redirect/Bail/bad-status、边界 retain、文案、WndProc Normal/Stop/Seh/Redirect/Bail 与 post-sentinel Unavailable 的响亮停。U2 不改变这些用例的期望。
- `tests/lift_shim_outcome.cpp` 等只覆盖旧 `take_control` 状态机（与 font 无直接关系）；`sync-call` 的 `strong-seam-present` 会验证强符号覆盖。

### 2. 建议新增的最小行为守卫（纯 C++ / fake seam）

**建议位置**：扩展现有 `tests/sync_call.cpp`（已有强 seam 与 producer 测试，避免新增第二份 seam/CMake target）。若实现者认为 GDI/字体 fixture 会让该文件过重，可另建同形 `tests/gdi_font_sync.cpp` + 顶层 `add_executable(lift-gdi-font-sync ...)` / `add_test(NAME gdi-font-sync ...)`（pure，与 `gdi` 同档）；两选一，不要在 `gdi.cpp` 里定义强 seam（会破坏它的 OFF 旧路覆盖）。

测试所需的 fake seam 扩展（只影响新用例的开关，旧用例不变）：

- 按调用序号返回 EAX：例如 `s_font_mode` / 序号脚本，让**: 前 N 次返回非 0（且每次值不同，用于验证“最后一次”），第 N+1 次返回 0**；同时记录最后一次实际返回的 EAX。
- 现有 `s_echo_entry_esp` 必须为 true，保证 Normal 的 9 槽 ESP 回显本次 shim 入口；Stop 用例沿用 `s_stop_on_call`（置 `cpu.running=false`、写 `stop_why`）；Seh/Redirect/Bail 沿用 `s_reply.status/next`。
- 断言用 `ShimRegistry::invokeByIdOutcome` 取 `ShimOutcome`，像 `caseWndProcDestroy` 那样检查 `kind` / `next` / `cleanup` / `cpu.eip` / `cpu.esp` / `cpu.eax`，不要仅看编译绿。

建议用例（命名可随父级调整）：

1. `sync-call/font-enum-complete`
   - fixture：`Bare` + `initGuestCalls()` + `bind()` + `initHeap()` + `initSurfaces()` + `fonts().setSyntheticForTest(true)` + 注册 `registerGdiFontShims`；放 `"DISPLAY"` 串、建 DC、放 `lfCharSet=0x80` 的过滤器（照 `gdi.cpp`）。
   - fake seam 每次返回不同的非 0 EAX（例如 `0x100 + call_index`）。
   - 断言：`s_calls > 1`（证明是宿主循环而不是单次回调）；`s_last_callee == 0x0045EAC0`（若用真实 EA 作 proc；或测试传入的 proc）；`argc == 4`；args `[2] == 4u`、`[3] == lparam`、`[0]/[1] != 0`；`ShimOutcome` 为 `Normal`、`cleanup == 24`、`cpu.eip == ret_ea`、`cpu.esp == entry + 24`；`cpu.eax == 最后一次 seam 返回的 EAX`（不是第一次的值）；heap `bytesInUse()` 回到调用前基线（lf/tm 已 free）。
   - 可选：在 seam 里用 `h->cpu->mem` 读 `args[0]+28`，记录每次 `lfFaceName`，断言相邻两次不同、且收到的名字序列与旧测试相同的首条/目标名。若嫌耦合可只断言调用次数 >1 与 args 地址稳定。
2. `sync-call/font-enum-stop`
   - fake seam 第 1 次返回 0。
   - 断言：`s_calls == 1`；`ShimOutcome` 为 `Normal`、`cleanup == 24`、`cpu.eip == ret_ea`、`cpu.esp == entry + 24`、`cpu.eax == 0`；heap 回到基线；没有第二次回调。
   - 这条钉住“回调返回 0 是 API 正常返回，不是 `GuestSyncKind::Stop`”。
3. `sync-call/font-enum-sync-stop`
   - fake seam 返回 status 1（并置 `cpu.running=false`、写 `stop_why`）；如能模拟旧路 `take_control=true` 的对照更好，但本用例只断言新路径。
   - 断言：`s_calls == 1`；`ShimOutcome::Stop`；`cpu.running == false`；`cpu.eax == 0`；`cpu.eip == ret_ea`；`cpu.esp == entry + 24`（`take_control=false` 弹了 shim 的 24 B）；没有继续下一回调（`s_calls` 仍 1）；若实现选择非 Normal 不 free，可断言 heap 未回到基线（或不断言堆，避免锁死）；`s_canonical_esp_seen`/seam 调用证明它没有走旧路。
4. `sync-call/font-enum-post-sentinel-unavailable-loud`（推荐）
   - 取得哨兵后让 `cpu.calls = nullptr`（需采纳 §“待裁决”中的“同步路不提前 abort”），或退而用“入口 ESP 靠近栈底使 `callGuestSync` 帧区间未提交”的方式诱导。
   - 断言：`ShimOutcome::Stop`；`!cpu.running`；`cpu.stop_kind == Trap`；`stop_why` 含 `Unavailable` 与 `EnumFontFamiliesExA`；`s_calls == 0`（没进 fake seam）；`cpu.eax == 0`；`cpu.eip == ret_ea`；`cpu.esp == entry + 24`；没有执行旧路的 `GuestCallStack` 回调（`guest_calls_.depth() == 0`，或旧帧未被启动）；不出现第二次回调。
   - 这条钉住“取得哨兵后不可用必须响亮停，⛔ 静默落回旧路”。
5. 可选（若想锁定 Seh/Redirect/Bail 的 font 特有“不 free”）：`sync-call/font-enum-seh` / `-redirect` / `-bail`，用 fake status 3 / 0x40000000 / 0x80000003，断言 `take_control` 效果（`cleanup==0`、`cpu.eip==kSehDispatchEa` / `next`、`cpu.esp==entry`）、不继续下一回调、heap 未 free；Seh 还要 `hasRetainedSehFrame()` 并 `popRetainedSehFrame` 收口。若父级只想保最小守卫，可只做 1–4；共享 outcome 映射已有 WndProc 用例覆盖，但 font 的“不 free / 不继续”是新增组合。

### 3. 命令与红 / 绿判据

OFF 回归（无需生成物 / 强 seam 自足）：

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
cmake --build out --target lift-gdi lift-sync-call
ctest --test-dir out -R '^(gdi|sync-call)$' --output-on-failure
```

- **绿**：`gdi` 仍走旧路并通过（OFF fallback 保留）；`sync-call` 现有用例全过；新增 font 用例过。
- **红的含义**：
  - 新增用例在实现前应**红**（旧代码不会调用强 seam，期望 `s_calls` 与实际不符，或旧路的 `take_control` 使 `ShimOutcome` 为 Redirect）。实现后变绿，这才证明接线真的走到了新路。
  - 若新增用例仍绿但 `s_calls` 为 0，说明测试没有进同步分支（强 seam 未生效/分支条件错），必须停下查，⛔ 不能靠“编译绿”算完成。
  - `gdi` 红而 `sync-call` 绿 ⇒ 旧路被破坏（fallback 未保留），必须修。

U1 前置 / 生成读数（在实现 U2 前重读，不在 U2 中改生成）：

```powershell
# U1 落地后的 ON/split=8 生成日志（实际路径按父级约定）
rg -n "skip 0x45EAC0|skip 0x45F6C0|le_hit_45EAC0" <on-gen.log> <out>\aot\lift_aot.part*.ll
# 绿：无 skip 0x45EAC0；@lookup_entry(0x45EAC0) 命中（le_hit_45EAC0）
# 注意：0x45F6C0 可能从 fs/gs skip 变成 S5 skip（如 0x45F767 EnumFontFamiliesExA），需读原因
```

- 若 U1 后仍有 `skip 0x45EAC0` 或 U2 首次同步调用得到 `[sync-call] ⛔ ... EA 0045EAC0 不是可派发的入口` ⇒ **阻塞 / 响亮停**，不得在 U2 里放宽入口判据或加根。
- U2 本身预期不改变 `specialized/skipped`、`--verify-split` 的 `max-part`，不改变 closure/roots；若读数变了，先查是否误改了 `lift_iat.h` 功能清单 / 生成器。

ON 运行（boot-240，父级执行；用私有 `--appdata`，不改 `saves/`）：

```powershell
$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有> `
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info `
  2>&1 | Tee-Object -FilePath <boot240-u2.log>
```

**预期读数（未实测；在 U1 之后重新取基线后核对）**：

- U2 前（U1 后、S4b 已在）：`sync-call=2 ok=2 stop=0`（当前 S4b 基线；U1 应不改变它，但需重读）。
- U2 后：**`sync-call=18 ok=18 stop=0`**（= 2 + 16 次 font 回调；若 boot 的字体枚举实际少于 16 条，按差值调整，不能把 18 当硬断言；旧稿 `rest-producers` 的 16 是 C1 基线，已过时）。
- 指纹不变：进程 exit 0、`stop : stopped @ eip=00498AE4 — max-frames`、`frames : 240`、arena `in_use=108595152 peak=108595152 surfaces=21`、`table misses=0`、`shim-shell-esp-bad=0`、无新 `[sync-call] ⛔`。
- 若 `sync-call-stop != 0`：先看 stop 行与 `[sync-call] ⛔` 是否点名 `0045EAC0` ⇒ U1 未成功 / 回调 EA 不是 D 入口；不要静默回退。

SAVE10（指纹，非 A/B；命令同 `impl.md` §3.6，私有 `--appdata` 预置 `SAVE*.DAT`/`STH`）：

**预期读数（未实测）**：

- U2 前：`sync-call=44 ok=44 stop=0`（当前 S4b 基线）。
- U2 后：**`sync-call=60 ok=60 stop=0`**（= 44 + 16；当前 `save10.log:260-261` 也走 16 条 font 回调）。
- 指纹：exit 0、`[plugin scenario-save10-field] exit: scenario-save10: survived`、`plugin-exit @ eip=00498AE4`、无 `[sync-call] ⛔`；SAVE10 只作指纹不作 A/B。

**boot-240 / SAVE10 是否足够**：它们能证明**真实 ON 路由**的 16 次回调走了同步调用、`stop=0`、指纹/帧/arena 不变（这是运行期证据，强于纯夹具）；但覆盖不到：回调 EAX=0 停止、`Stop/Seh/Redirect/Bail`、取得哨兵后的 `Unavailable`、OFF fallback、嵌套/重入、真实 SEH。因此不能只凭这两个指纹函数宣布 U2 完成；至少要有上面的纯 fake-seam 行为用例（或父级明确接受的覆盖缺口）。

### 4. mutation 条目

**默认不加（推荐不加）**。按 `AGENTS.md §5.3 / §16` 三问：

- 这个守卫防的是同步路径接线/EAX/cleanup/free 语义；若被改坏，boot-240/SAVE10 的字体表仍可能因引擎回调恒返回 1 而不暴露（引擎当前走不到“回调返回 0”的分支），这更接近**诊断/契约覆盖**而不是“改了就是用户可见的错”；
- 旧 `gdi` 用例已经守住了现有用户可见的 EAX 极性/堆账；新增守卫是同步路径的契约测试；
- 读数/诊断类（`sync-call` 计数）明确不加 mutation。

因此不加 mutation 条目；若父级认为某处会产生静默误行为，请先点名那一条“静默失效”，再按 `--match` 单条验证，不要全量扫。

---

## 风险 / `<待核>` / 需要父级裁决的点

1. **U1 前置（硬阻塞）**：`0x45EAC0` 必须在 D-ABI specialized 且 `@lookup_entry(0x45EAC0).kind==0`；否则 U2 第一次回调即 `@lift_proto_sync_not_dabi` => `Stop` + `[sync-call] ⛔ EA 0045EAC0`，boot 不会到 frames 240。U2 不得扩大根/选中集来绕过。`<待核>`：U1 的 ON 生成日志（`le_hit_45EAC0`、`skip 0x45EAC0` 消失）。
2. **0x45F6C0 与 shell 槽（需父级裁决）**：当前唯一调用点 `0x45F767` 在 `0x45F6C0`（fs/gs skip）。U1 后它大概率仍 skip（首先撞 `S5: call site`，且后续还有 `CreateFontIndirectA` 等未入壳 GDI 槽），于是生产者由 **U 体**调用；同步回调仍能工作。**建议 U2 不把 `gdi32!EnumFontFamiliesExA` 加入 `shimShellMigrated`**（历史句；2026-12-16 C2-S5 B2a 后该槽已入 `shimShellMigrated`）：
   - 只加它不能解锁 `0x45F6C0`（后面还有 GDI 槽未入壳），只会改变 skip 原因/读数；
   - 加它会在 `lift_iat.h` 产生功能改动，可能连带解锁/改变 U 体与 D 体的选择，超出 U2 “只迁 producer”范围；
   - 若未来把 `0x45F6C0` 的整批 GDI 槽入壳，届时可另行裁决把 `EnumFontFamiliesExA` 入壳（Normal 已不 take_control，资格满足）。
   - `<待核>`：U1 的 ON 生成日志里 `0x45F6C0` 的实际 skip 原因（fsgs → S5 的具体站点）。
3. **SEH handler `0x515560` / fs:0 帧**：U2 不改 `0x45EAC0` 的 D 体或 SEH 机制；U1 后正常路径可执行 fs:0（boot 的 16 次回调可作为 U1 的冒烟）。若回调真正 raise：`callGuestSync` 返回 `Seh`、sync 帧被 `retainSyncFrameForSeh`；但 handler 0x515560 是 `FUNCTION CHUNK`、不是 root/分量，异常时如何到达它属既有 SEH 路径 `<待核>`。另 U2/S4b 共享 `retainSyncFrameForSeh` 只保留栈顶帧的已知偏差（`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`）；嵌套 sync 回调的 SEH 未验证。不要在本设计里改 `callGuestSync`。
4. **Stop 的现场差异**：新路 Stop（`take_control=false`）会让 `invokePrepared` 弹发起 shim 的 24 B 并写 `ret_ea`；旧路此时 `take_control=true` 不弹、续延不跑。S4b 已把同一差异接受为已知偏差（`impl.md:171-177`）。对 font 建议同样接受；若父级要求 Stop 现场逐字节一致，需另裁（可能需扩展 `callGuestSync` 或 Stop 特殊映射，不建议本轮）。
5. **非 Normal 不 free**：`Stop/Seh/Redirect/Bail/Unavailable` 路径不 free `lf_ea`/`tm_ea`（与旧续延“这些路径不跑”的净效果一致，且避免 SEH 期间释放仍在用的缓冲）。若 Stop 可被恢复并有堆账要求，需额外裁决；`<待核>`。旧路中途 `start` 失败会 free 并 Normal 返回 0，新路把等价失败变成响亮停/非 Normal，这是**有意改变**。
6. **`cpu.calls==nullptr` 入口口径（需父级确认）**：推荐把“旧路需要 `cpu.calls`”的 abort 仅放在旧 fallback 判定处；同步路取得哨兵后由 `callGuestSync` 返回 `Unavailable` 并响亮停（与 S4b `wndProcSyncCall` 一致，且使测试可直接设 `cpu.calls=nullptr`）。若坚持在入口无条件 abort，则 `calls==nullptr` 在同步路径也会 abort 而不是 Trap 响亮停，且测试需改用“未提交帧/栈不足”诱导。
7. **运行期 `proc` 不是 `0x45EAC0`**：若其它代码路径传入别的回调 EA，同步路会`@lift_proto_sync_not_dabi` 响亮停（设计契约，不静默回退）。当前只锚了 `0x45EAC0`；boot/SAVE10 是否还有其它 EA `<待核>`。这不应通过在 shim 里按 EA 特判规避（违反按 opcode/通用覆盖面纪律）。
8. **嵌套 / 重入**：回调内若再调用 `EnumFontFamiliesExA` 或其它同步 producer，`callGuestSync` 会压嵌套 sync 帧（`GuestCallStack` LIFO）；每个 shim 调用有自己的 `EnumFontCtx`/缓冲，理论上安全，但未验证。已知外层 sync 帧不 retain（`REQ-01M9V0ENYTWBNYF4HTQW875CNJ`）；`callGuestSync` 使用线程局部 `HostCtx` 同线程覆盖；不要把它当已测试。
9. **从 U 体调用同步原语（运行期新组合）**：若 `0x45F6C0` 仍是 skip，U2 将是首次在“由 U 体调用的 shim”内执行 `callGuestSync`（S4b 的 WndProc 同步点在 D 体）。`callGuestSync` 本身是 C++/生成物原语、不依赖调用方 ABI；但 `<待核>` 需 boot-240 实测确认（16 次 font 回调就是验证）。
10. **`callGuestSync` 失败文案**：`pushSyncFrame` 失败时 `lift_abi.cpp:1628-1631` 会打印“本段保持旧路”，但 font 取得哨兵后必须响亮停；这是运行期文案可能误导，不改 ABI、不改 `callGuestSync`，可在实现/文档中注记。若上移为共享 helper 再改文案，属另一单。
11. **`call.result=0` 对非 Normal 的 EAX 覆盖**：S4b 已接受（`invokePrepared` 在 `shims.cpp:731` 写 EAX；SEH handler 是否依赖 EAX `<待核>`）。font 照搬。
12. **读数口径**：现有 `rest-producers.md` 关于 font 的预期 `sync-call=16`、SAVE10“未见”已过时（S4b 基线 2 / 44，SAVE10 也走 16 条）。实现后的验收必须按“U1 后重读基线 + Δ16”报，而不是拿旧 16 断言。

### 需要父级裁决（建议默认值）

| # | 问题 | 推荐 |
|---|---|---|
| 1 | U2 是否把 `gdi32!EnumFontFamiliesExA` 加入 `shimShellMigrated`？ | **否**（当前调用点在 U 体；只加它不解锁 `0x45F6C0`，会改 skip/读数；留作后续 D 覆盖扩面单独裁）。（历史裁决；2026-12-16 C2-S5 B2a 后该槽已入 `shimShellMigrated`） |
| 2 | 是否接受 S4b 同形的 Stop 现场差异（弹参 + `ret_ea`）？ | **接受**（与 S4b 一致；boot/SAVE 指纹不触及） |
| 3 | 非 Normal（Stop/Seh/Redirect/Bail/Unavailable）不 free `lf/tm`？ | **接受**（保持旧续延净效果；Stop 为终态） |
| 4 | `cpu.calls==nullptr` 是否拆成“旧路 abort / 同步路 Unavailable 响亮停”？ | **拆**（与 S4b 一致、可测 post-sentinel Unavailable；OFF/结构不可用仍走旧路 abort） |
| 5 | 新守卫挂 `sync-call` 还是新 `gdi-font-sync`？ | **优先扩展现有 `tests/sync_call.cpp`**（强 seam 已在；避免第二个 seam/target）；若 GDI fixture 过重再拆 |
| 6 | 是否新增 mutation 条目？ | **否**（默认不加；读数/契约覆盖不满足 §5.3 三问） |

---

## 最小改动清单（不编辑以下文件；仅清单）

### 必改

1. `E:\Projects\amayui-re-dev\apps\emulator-lift\src\win32-shim\gdi32_font.cpp`
   - include：`aot/lift_abi.h`（`proto::guestSyncAvailable/guestSyncSentinel/callGuestSync/GuestSyncKind`）、`core/seh.h`（`kSehDispatchEa`）、`win32-obj/host_stop.h`（`HostStopKind`）；`<cstdio>` 已有。
   - `shimEnumFontFamiliesExA`：
     - 在分配/名字准备前决定 `use_sync = guestSyncAvailable() && guestSyncSentinel(...) != 0`；把原 `:554` 的 `cpu.calls==nullptr` 检查移到旧 fallback 判定（建议；若父级选保留则不改此条）；`heap` 检查保留。
     - 在 `writeEnumLogFont(...,0)` 之后、旧 `cont`/`start` 之前插入宿主同步循环（见 §目标路径）；保留旧 `X86* cp` / `cont` / `take_control=true` / `calls->start` 只在 fallback 执行。
     - `Normal` 停止/完成出口 free `lf_ea`/`tm_ea`；非 Normal 不 free、不继续；`Seh`/`Redirect`/`Bail` 置 `take_control=true` 并写 `cpu.eip`；`Stop`/`Unavailable` 置 `take_control=false` 并 `call.result=0`；`Unavailable` 取得哨兵后写 `cpu.running=false`、`stop_kind=Trap`、`stop_why`（点名 api）并打 `[sync-call] ⛔`。
     - 不写 `popped_bytes`、不向 `callGuestSync` 传 `cleanup`；不改 `registerGdiFontShims` 的 `Conv::Stdcall, 5`。
     - 更新 `EnumFontCtx`/头注中“必须 GuestCallStack”“cleanup”的措辞，说明旧路只作 fallback（仅注释）。
2. `E:\Projects\amayui-re-dev\apps\emulator-lift\tests\sync_call.cpp`（或另建 `tests/gdi_font_sync.cpp` + 顶层 CMake target/CTest）
   - 扩展强 fake seam：按调用序号返回非 0/0 的 EAX、记录最后一次返回值；保留现有开关行为。
   - 新增 GDI 字体 fixture（`initHeap`/`initSurfaces`/`fonts().setSyntheticForTest(true)`/`registerGdiFontShims`/`"DISPLAY"`/DC/filter）与上述用例（至少 complete、stop、post-sentinel Unavailable loud；建议加 sync-stop；可选 Seh/Redirect/Bail）。
   - 不改现有 `gdi.cpp` 的旧路用例、不删 `enum-font-families*` 断言语义。

### 注释 / 一致性（非功能，建议同提交）

3. `E:\Projects\amayui-re-dev\apps\emulator-lift\src\gen\lift_iat.h`
   - `:162-164` 与 `:333-334` 的“其余回调生产者还没迁同步 / EnumFontFamiliesExA 不在本清单”注释改为：`EnumFontFamiliesExA` 正常路已同步（旧路 fallback 保留），但**仍不在 `shimShellMigrated`**（其唯一调用点在 U 体；若未来入壳另行裁决）。（历史句；2026-12-16 C2-S5 B2a 后该槽已入 `shimShellMigrated`。）**不改** `shimShellMigrated` 的返回语句；**不改** `kTakeControlImports`（`src/gen/lift_iat.cpp:51-62`）。
4. 可选注释：`tests/gdi.cpp:24-27`（旧路用例说明）、`src/aot/aot_run.cpp:20`（旧续延注释）——若父级不希望扩大 diff 可不动，但避免留下与 U2 相反的“唯一/没有同步”陈述。

### 明确不改

- `src/aot/lift_abi.{h,cpp}`：不扩 ABI、不改 `callGuestSync` / sentinel / outcome 映射 / SEH retain；不做 `callee_ecx` / `cleanup` 参数。
- `src/core/guest_call.{h,cpp}`、`src/core/shims.*`：不改 sync 帧登记 / 弹参 / 分类。
- `src/win32-shim/user32_window.cpp`：不改 WndProc helper；不把 font 逻辑塞进 user32。
- `aot/closure.txt`、`--proto-dabi-file` / roots、`src/gen/lift_gen_emit.cpp`、`LIFT_AOT_SPLIT=8`、`kMaxPartBytes`：不扩根/选中集、不动生成器/拆分。
- `src/gen/lift_iat.cpp` 的 `kTakeControlImports`：不删（`EnumFontFamiliesExA` 的异常族 / fallback 仍可能 take_control；`IatModel::modelled=false` 仍保守正确）。
- `docs/**` / `data/requirements/**` / `corpus/**`：本 U2 设计不改（父级另行落文档/需求单）。
- `saves/`、`out-user/`、任何用户进程：不碰。

---

## 附：本设计引用的关键只读命令（供复核）

```powershell
# 生产者旧路（当前 HEAD）
rg -n "shimEnumFontFamiliesExA|take_control|calls->start|cleanup =|writeEnumLogFont" `
  E:\Projects\amayui-re-dev\apps\emulator-lift\src\win32-shim\gdi32_font.cpp
# 同步 API / outcome
rg -n "guestSyncAvailable|guestSyncSentinel|callGuestSync|GuestSyncKind|Unavailable" `
  E:\Projects\amayui-re-dev\apps\emulator-lift\src\aot\lift_abi.h `
  E:\Projects\amayui-re-dev\apps\emulator-lift\src\aot\lift_abi.cpp
# WndProc 模式
rg -n "wndProcSyncCall|Unavailable|kSehDispatchEa" `
  E:\Projects\amayui-re-dev\apps\emulator-lift\src\win32-shim\user32_window.cpp
# 现有测试
rg -n "enum-font-families|EnumDriver|resumeCallback" `
  E:\Projects\amayui-re-dev\apps\emulator-lift\tests\gdi.cpp
rg -n "wndproc-.*(stop|seh|redirect|bail)|post-sentinel-unavailable" `
  E:\Projects\amayui-re-dev\apps\emulator-lift\tests\sync_call.cpp
# 生成 / 读数据（U1 后重读）
rg -n "skip 0x45EAC0|skip 0x45F6C0" E:\Projects\amayui-re\.tmp\v13-s4b\impl\on-gen.log
rg -n "sync-call=|EnumFontFamiliesExA: 回调" `
  E:\Projects\amayui-re\.tmp\v13-s4b\impl\boot240.log `
  E:\Projects\amayui-re\.tmp\v13-s4b\impl\save10.log
```

（以上仅作复核；本设计未执行构建 / 测试 / 游戏运行，未写除本文件外的任何文件。）
