# D→U 直接调用改真调用 · 极简设计审计

> 只读审计：未改源码 / 未构建 / 未跑 / 未 commit。开工前 `node tools/experience.mjs status` = **INACTIVE**（exit 0）。
> 仓 HEAD `e61e65ba`（2026-12-14），构建物只读 `.tmp/v13-full/split1/lift_aot.ll`（185,475,417 B）。
> 本文所有行号以 HEAD 为准。

## 结论摘要

- **推荐在哪做**：在 `emitProtoCall` 的 **S5 前置 B**（`lift_gen_emit.cpp:5494-5514`，当前发 `emitProtoHandoff(target)`）原地改成一次真调用：新增 runtime helper `@lift_call_guest(host, mem, fn, target, ret_ea) -> %GuestOut`（A′ = A 的静态化：`fn` 由 IR 传**生成期已知**的 `@lift_cc_<owner>` 函数指针，helper 不查派发表），helper 内 `canonical --36 B--> cpu`、`fn(&cpu, mem, target)`、`cpu --40 B--> canonical`，返回 `{status, next, 9 槽}`；IR 侧 `status==0` 把 9 槽落回 `reg_cache_` 并继续 `bb_<ret>`，非 0 原样按 `%g_<root>_out` 上抛。
- **最小改动面**：`lift_abi.h` 1 个 `extern "C"` 声明；`lift_abi.cpp` 1 个 helper（复用已有的 `HostCtx` / `X86` / `GuestOut` / `GuestRegs`）；`lift_gen_emit.cpp` 1 个新发射函数 + 1 处分支替换 + 1 条 `declare`（复用现有 `%GuestOut` 类型，0 个新 IR 类型）；**不动** U 体 ABI、D→D 直呼、shim 薄壳、U→D gate、`X86` / canonical 布局、`@lift_enter`/`@lookup_entry`。
- **主要风险**：① `status 0 ⇔ next == ret_ea` 正是设计 §13.9 裁决 (c) 拒绝的那条“回到返回到 ret 才算返回”的推断（见下：它对 U callee 与 OFF 的 `emitCallReturnCheck` 完全同形，但必须显式改写那条裁决）；② **D 体的 `canonical.eip` 在入口根本没同步**（`emitProtoWrapper` 只拷 9 槽，`lift_gen_emit.cpp:10535-10541`），helper 入向必须只拷 36 B / 不回写 eip，否则会拿旧的 `host.state.eip` 覆盖 `cpu.eip`，让停机现场偏离 OFF；③ U callee 的停机 / SEH 不能返回 `status 3`（D wrapper 会把 3 落到 `pd_halt`），必须走 `{0x40000000, next}` 让 trampoline 处理。

---

## Q1 · 状态模型：D 与 U 到底怎么接

### Q1.1 `%st` / `%cpu` 的布局与“同一块内存吗”

**不是同一块内存**：D 体用 `HostCtx.state`（thread-local 的 `GuestState`），U 体用 `X86*`（`HostCtx.cpu` 指向的本线程 `X86`）。两者**只有前 40 B 活镜像同布局**，由每个宿主边界显式 `memcpy` 同步；40..267 B（x87 / XMM / seg / fs·gs / mxcsr）只在 `X86` 里，canonical 不保存（也不许用 268 B 覆盖 `X86`，会把它们清零）。

| 事实 | 位置 / 证据 |
|---|---|
| `GuestRegs` = `r[8]@0..31 + eflags@32 + eip@36`，40 B | `src/aot/guest_state.h:20-24,62` |
| `GuestState` = 272 B（r/seg/pad/fpu/xmm/mxcsr）；`kSyncBytes = 268` 只是老 P2a 整块同步口径 | `guest_state.h:41-49,66-73,82-84` |
| **`HostCtx.state` 在 +0，是 `GuestState`（272 B），不是 40 B** | `guest_state.h:102-111` |
| `HostCtx.cpu` 在 **+272**（`static_assert`） | `guest_state.h:111` |
| `X86` 前 40 B 与 `GuestRegs` 同布局（r@0 / eflags@32 / eip@36；`seg` 紧跟 eip） | `core/x86.h:177-184`；二次断言 `aot/lift_abi.cpp:49-60` |
| 当前 canonical 的活镜像只有 **40 B**（`GuestRegs`）；“P2b-5 仍只有 40 B 是活镜像” | `lift_abi.cpp:953-965,1185-1195` |
| D wrapper 的 `%st` = `host+0` | `lift_gen_emit.cpp:10673-10710` 的 prelude（`%st = gep i8, ptr %host, i64 0`） |
| U 体的 `%st` = `cpu+0` | `lift_gen_emit.cpp:10875-10883` |

### Q1.2 谁设置 `h.cpu` / `h.state`：`lift_proto_host`、`AotHost`、`lift_enter`

- `AotHost::prepare` 只把宿主服务挂到 `cpu_`（`cpu_.mem = &mem_`、`cpu_.shims = &shims_` 等），**不碰** `HostCtx`：`aot_host.cpp:83-87`。
- `AotHost::run` 开头安装 `lift::liftDynLookup = &lookupForLiftDyn`：`aot_run.cpp:365`；而 `lookupForLiftDyn` = `lookupUncounted`（**不计 `DispatchStats.lookups`**）：`aot_run.cpp:95`、`aot_dispatch.cpp:355-385`。
- 每个 D 分量 wrapper 的 `pd_go` 调 `@lift_proto_host(%cpu)`：`lift_gen_emit.cpp:10533-10534`。
  - `lift_proto_host(cpu)` 做三件事：设 `g_proto_host.cpu = cpu`（thread-local）、计一次 `dispatches`、登记 fault 现场；**返回 `&g_proto_host`，不做任何 state 拷贝**：`lift_abi.cpp:1018-1031`。
- `h.state` 由 **wrapper 入口的 9 槽同步**填：`for slot 0..8 load cpu+4s; store host+4s`：`lift_gen_emit.cpp:10535-10541`。
  - ⚠ **它没有拷 `eip`（+36）**。所以 D 体入口时 `host.state.eip` 是**陈旧/未定义**的；这是 Q1.6 / Q2 的关键。
- `@lift_enter` **不是 C++ 函数，是 `emitProtoSupport` 生成的 IR**：`lift_gen_emit.cpp:9917,9972-9993`。
  - 它 `lookup_entry(%ea)` → `switch kind`：`kind==0` 调 `@g_<EA>(host, mem, ret_ea)`（D thunk）；`kind==1/2` 调 C++ `@lift_entry_miss`（响亮停，status 1）。
  - `@lookup_entry` 的表项**只来自 `ir_target_.proto_dabi_eas`**（即实际特化成功的 D 根）：`lift_gen_emit.cpp:9954-9966`。U 根不在里面（skip 的根已被探针从 `proto_dabi_eas` 剔除，`lift_gen_emit.cpp:11160-11217`）⇒ **D 体不能经 `@lift_enter` 进 U root**。

### Q1.3 U 体 ABI 与 `ret` 返回值

- U 体定义形状：`define i32 @lift_cc_<root>(ptr %cpu, ptr %mem, i32 %ea)`，入口 `%st = gep cpu,0`，`switch i32 %ea` 覆盖 `entries`（`lift_gen_emit.cpp:10875-10899`）。`%ea` 是**入口 EA**（root 或非 root entry）。
- U 体 `ret` 的返回值 = **从 guest 栈 `[esp]` 弹出的值**：`emitRet` 用 `popValue()`（`popValue` 读 `[esp]` 并 `esp += 4`，`lift_gen_emit.cpp:4512-4519`），然后 `flushRegs(); ret i32 <弹出的 EA>`（`lift_gen_emit.cpp:5938-5956`）。所以 U 体返回值 `next` 是**下一个 guest EA**（正常是调用者的 ret_ea；也可能是别的 EA / 停机哨兵）。
- 停机：U 体 `emitStop` 先 `@lift_stop(cpu, ea, kind)`，再 `ret i32 kLiftHalt`（`lift_gen_emit.cpp:6729-6753`）。
- 派发循环约定：进入 `fn` 前 `cpu_.eip = ea`（`aot_run.cpp:922`），`next = fn(&cpu_, mem_.host(0), ea)`（`aot_run.cpp:1205`）；`next == kLiftHalt` ⇒ 停（`aot_run.cpp:1209-1218`），`!cpu_.running` ⇒ 停（`aot_run.cpp:1219-1224`），否则 `ea = next`（`aot_run.cpp:1225`）。

### Q1.4 D 体怎么拿 `%cpu` / 有没有现成 helper

- D 体作用域只有 `%host`、`%mem`、`%ret_ea`（`%g_<root>_s` 的签名：`lift_gen_emit.cpp:10673`），以及 `%st = host+0`。**没有 `%cpu`**。
- 生成器自己知道这一点：`dabiUnsupportedReason` 把“需要 `%cpu` 的形状”挡在特化之外（`protoDabiNeedsCpuReason`：`lift_gen_emit.cpp:10729-10780`；skip 报告由 `reportProtoDabiCoverage` 打印，`lift_gen_emit.cpp:11914-11932`）。`loadReg` 的 D 分支明确“**specialized body 禁止从 canonical load**”（`lift_gen_emit.cpp:2848-2880`）。
- **没有任何现成的 `@lift_proto_cpu(host)` / `lift_proto_get_cpu`**：所有现成 `extern "C"` helper 都是**收 `host` 在 C++ 内部用 `h.cpu`**，例如：
  - `lift_tick_host(host,n)` → `h.cpu->insns += n`：`lift_abi.cpp:1054-1059`；
  - `lift_proto_step(host,mem,target,mode)` → `protoStepOnce` 用 `h.cpu`：`lift_abi.cpp:1099-1168`；
  - `lift_proto_shim_shell(host,...)` → `HostCtx& h; X86& cpu = *h.cpu`：`lift_abi.cpp:1310-1400+`；
  - `lift_proto_rep_bulk` / `lift_proto_stop` / `lift_proto_clock_ms_direct` 等同理。
- `HostCtx` 的 `cpu` 偏移 272 只在 C++ 侧被 `static_assert` 钉住；**发射器不能猜**，IR 里也没有 `HostCtx` 类型。因此“从 D 体拿 `%cpu`”只有两条路：加一个 IR 可见的 C++ helper（如 `@lift_proto_cpu`），或者把整个“取 cpu + 同步 + 调 U + 取回 9 槽”放进一个 C++ helper。后者就是 Q2 的 A。

### Q1.5 `canonical` 与 `cpu` 的同步方向 / 现成先例

- `protoSyncIn(h)` = **canonical → cpu**（40 B）；`protoSyncOut(h)` = **cpu → canonical**（40 B）：`lift_abi.cpp:954-965`（二者还记 `host_bytes` / `host_syncs_in/out`）。
- `protoStepOnce`：先 `memcpy(&cpu, &h.state, 40)`（canonical→cpu，`lift_abi.cpp:1103`），调 `fn(&cpu, mem, target)`（`1132`），按 `next` 写 `cpu.eip`（仅真 EA，`1144-1146`），最后 `memcpy(&h.state, &cpu, 40)`（cpu→canonical，`1159`）。
- `lift_proto_shim_shell`：先 canonical→cpu 40 B，再设 `cpu.eip=stub`/`cpu.esp=sp`，执行 shim，最后 cpu→canonical 40 B：`lift_abi.cpp:1310-1360`。
- `lift_proto_rep_bulk`：canonical↔cpu 各 40 B：`lift_abi.cpp:1659-1675`。
- `lift_proto_begin` / `lift_proto_end` 是**老 P2a 整块 268 B**，v1 生成物不再调用，且会把 40..267 的清零盖进 cpu：`lift_abi.cpp:1035-1050`（注释明确禁止重新接上）。
- `lift_proto_clock_ms_direct` / `peek_direct` / `host_hook` 等 D-ABI 包装都走 `protoSyncIn/Out`（`lift_abi.cpp:1690-1722`）。

### Q1.6 关键前提更正（读代码后发现的五条）

1. **`@lift_call_guest` 确实不存在**：`rg '@lift_call_guest' src/` 只命中 `@lift_call_guest_sync`（及其文案）；生成的 `.ll` 里也只有 `@lift_call_guest_sync` / `_present`（`.tmp/v13-full/split1/lift_aot.ll:13277,13643`）。D→U 的静态直接调用落在 `emitProtoCall` 的 S5 前置 B，发 `pushValue(ret); emitProtoHandoff(target)`（`lift_gen_emit.cpp:5511-5512`）。
2. **`lift_enter` 是 IR 不是 C++**（见 Q1.2），且只认 D 根；不能用它进 U。
3. **`lift::liftDynLookup` 是 `lookupUncounted`**（`aot_run.cpp:95,365`），不记 `DispatchStats.lookups`（`table lookups`）；它记的是 `DispatchStats.lift_dyn_lookups` / `lift_dyn_misses`（`aot_dispatch.cpp:355-385`，`printProbeLine` 打印为 `lift_dyn lookups=`）。所以“helper 里查一次表会多一次 **counted** lookup”这个前提不成立；但仍有一次哈希探测 + 一组 `lift_dyn_*` 计数，A′ 把这次查表彻底消掉。
4. **D canonical 的 `eip` 入口不同步**（wrapper 只拷 9 槽，见 Q1.2）。任何“canonical→cpu 拷 40 B”的 helper（包括现成的 `protoStepOnce`）在 D 入口都会把**旧的 `h.state.eip`** 盖进 `cpu.eip`。OFF 的 in-frame U 调用不碰 `cpu.eip`（U caller 的 `emitCallReturnCheck` 只比较 `next==resume`，见 `lift_gen_emit.cpp:5124-5142`）⇒ 为了与 OFF 等价，新的 D→U helper 入向只能拷 **36 B（r + eflags）**，保留 `cpu.eip`；出向再拷 **40 B**，把 callee 最终 `eip` 带回 canonical。
5. **设计 §13.9 有一条相反裁决**：`docs/03-emulator/aot-function-abi-design.md:3782-3787` 写“**不引入 `@lift_call_guest` 这个新兜底原语**；非 D-ABI callee ⇒ HANDOFF”。本次目标（把 D→U 也变真调用）与它直接冲突。裁决理由担心的是“`next == 哨兵 ⇒ 返回了`”这条推断；但对 **U callee**，OFF 的 `emitCallReturnCheck` 本来就用 `next == resume` 判正常返回（`lift_gen_emit.cpp:5124-5142`），且 U-ABI 没有 status 通道。若采用本设计，需要显式把 §13.9 的那条裁决改为“只对 D callee 用 status；U callee 走 OFF 同一条 `next==ret_ea` 判据”。

---

## Q2 · 候选形状与推荐

### 2.1 三个候选

| | 形状 | 优点 | 代价 / 问题 |
|---|---|---|---|
| **A（lookup 版）** | `@lift_call_guest(host, mem, target, ret_ea) -> %GuestOut`；helper 内 `lift::liftDynLookup(target)` 取 `fn` 后调 | 与 trampoline 同一份目标解析；IR 只传 target | 每次多一次哈希探测（记 `lift_dyn_lookups`，不是 `table lookups`）；需要 `fn==nullptr` 的 miss 语义；target 明明是编译期常量却仍查表 |
| **A′（推荐）** | `@lift_call_guest(host, mem, fn, target, ret_ea) -> %GuestOut`；IR 用 `ownerOf(target)` 解析出 `@lift_cc_<owner>` 当 `ptr` 传入 | **不查表、无 miss 分支、无计数污染**；静态目标在生成期已经知道 callee；与 OFF 的 `uCallCallee` 解析同源 | helper 多一个 `ptr` 参数；IR 需引用 `@lift_cc_<owner>`（split 的自动 declare 会补，见下） |
| **B（IR 直调 U 体）** | IR 里直接 `call i32 @lift_cc_<owner>(ptr %cpu, ptr %mem, i32 target)` | 最“像 OFF”；理论上 LTO 可内联 | D 体没有 `%cpu`；要新增 `@lift_proto_cpu(host)` **并且** canonical↔cpu 的 36/40 B 同步 helper（至少 2~3 次宿主调用/站点）；i32 返回值还不带 9 槽（得再从 canonical load，破坏“payload 同形”）；改动面反而更大 |

**推荐 A′**。理由：B 要新增 IR 可见的 `%cpu` 与同步原语，且 9 槽只能从 canonical 读，形状最脏；A（lookup）不必要地保留了一次运行期查表与 miss 语义；A′ 的“函数名静态解析 + runtime 只做同步与调用”同时满足最小改动与最小运行成本。

### 2.2 为什么不用现成的 `@lift_proto_step`

`@lift_proto_step(host, mem, target, mode)`（`lift_abi.cpp:1164-1168`）看起来正好能做 A，但它在本用途上有四个问题：

1. `protoStepOnce` 入向拷 **40 B**（`lift_abi.cpp:1103`）⇒ 会把 Q1.6 的陈旧 `host.state.eip` 灌进 `cpu.eip`（D 入口没同步 eip）。
2. 只返回 `i32 next`（`1160`）；调用点要么从 canonical 再 load 9 槽（新的形状），要么没有 live-out 载荷。
3. `mode==0` 会记 `bridge_calls/bridge_bytes`（`1133-1135`），把旧桥计数重新弄脏；`mode==1` miss 返回 `kProtoNotDispatched`（`1112-1116`），调用点还得再分一档。
4. 它内部用 `liftDynLookup`（`1107-1109`），A′ 本来就可以免掉这次查表。

所以“新 helper”实际比“改 `proto_step` 的语义/加 out 参数”更小、更安全。

### 2.3 A′ 的 helper 契约（设计草图，未实施）

```cpp
// lift_abi.cpp（与 lift_proto_step 同块，位于 namespace lift::proto / anonymous 邻近；C linkage）
extern "C" proto::GuestOut lift_call_guest(void* host, void* mem, lift::LiftFn fn,
                                           std::uint32_t target, std::uint32_t ret_ea) {
    assert(host != nullptr);
    HostCtx& h = *static_cast<HostCtx*>(host);
    assert(h.cpu != nullptr);
    assert(fn != nullptr);
    X86& cpu = *h.cpu;
    // 入：只拷 r[8]+eflags（36 B），**不碰 cpu.eip**（OFF in-frame 语义；D canonical.eip 入口未同步）
    std::memcpy(static_cast<void*>(&cpu), &h.state, offsetof(proto::GuestRegs, eip));
    const std::uint32_t next = fn(&cpu, mem, target);   // U 体不变，签名仍是 LiftFn
    // 出：拷 40 B（含 callee 最终 eip），与 OFF 的 ret i32 next 后现场一致
    std::memcpy(&h.state, static_cast<const void*>(&cpu), sizeof(proto::GuestRegs));
    proto::GuestOut o{};                                 // 80 B，复用已有 ABI
    o.status = (next == ret_ea) ? 0u : ::kProtoHandoff;
    o.next = next;
    for (int s = 0; s < 8; ++s) o.r[s] = cpu.r[s];
    o.r[8] = cpu.eflags;
    return o;                                             // st0/xmm0 = 0；D 体不消费（D 拒绝 x87/SSE）
}
```

**返回值类型的选择**：复用现成的 `%GuestOut`（80 B；已含 `status/next/9 槽/st0/xmm0` 的 `static_assert` 与两侧 ABI 验证），而不是新建 44 B 的 `{status,next,9 槽}` 类型。代价是每次 helper 返回走 80 B sret（D→D 的 `%g_<target>_out` 是 44 B）；换来 0 个新 IR 类型 / 0 个新 C++ 结构。若以后测量显示这次 sret 有成本，再单开一个 44 B 共享类型（不改 U ABI、不改 canonical 布局）；本轮不先做。

**状态闭集合（重要）**：helper **只返回 `{0, 0x40000000}`**：

- `next == ret_ea` ⇒ `status=0`、`next=ret_ea`（正常返回，D caller 继续本地 `bb_<ret>`）。
- 其他所有 `next`（含 `kLiftHalt`、`kSehDispatchEa`、栈哨兵、任意 EA）⇒ `status=kProtoHandoff(0x40000000)`、`next=next`。调用点原样把 `status/detail` 放进 `%g_<root>_out`；D wrapper 的 `pd_handoff` 把 canonical 9 槽+eip 写回 `cpu` 并 `ret i32 detail`（`lift_gen_emit.cpp:10560-10578`）⇒ trampoline 以 `next` 继续：`kLiftHalt` 进停（`aot_run.cpp:1209`）、`kSehDispatchEa` 进 SEH 泵、其他 EA 进派发。**不要**在 helper 里返回 `status 3`：D wrapper 没有 status-3 臂，`3` 会落到 `pd_halt` 变成 `ret i32 -2`（`lift_gen_emit.cpp:10603-10641`），等于把 SEH 吞成停机。也不要在 helper 里 `cpu.running==false ⇒ status 1`：OFF 的 U call 点 (`emitCallReturnCheck`) 不查 running；停机由 trampoline 在 frame 返回时统一收口，保持 `status=0 ⇔ next==ret_ea` 最贴近 OFF。若将来要“立即停”，那是相对 OFF 的**语义改动**，单独立项。

> 关于“一次宿主边界”：每次 D→U 调用只有一次 `call @lift_call_guest`；helper 内直接 `fn(&cpu, mem, target)`。对比现状 `emitProtoHandoff(target)` → trampoline 查表 → U body → `ret` → trampoline 再查表 → D caller 的 U 体（`@lift_old_<root>`，因为 wrapper 只对 root 走 D：`lift_gen_emit.cpp:10514-10525`），确实是 2 次 trampoline 往返；新路径把这 2 次都消掉。

> 若要按任务书的“`running==false ⇒ Stop`”做 `status 1`：对 `kLiftHalt` 而言，`{status=1, next=0}` 与本文的 `{status=kProtoHandoff, next=kLiftHalt}` 在 **D wrapper + trampoline 上落到同一个 `ret i32 -2` / 停机**（`pd_halt` 与 `pd_handoff` 都先同步 canonical 再返回；trampoline 的 `next==kLiftHalt` 分支在 `aot_run.cpp:1209`）。差别只在“`!running` 但 `next!=kLiftHalt`”的边角诊断文案，且前者偏离 OFF 的 `emitCallReturnCheck`（它不查 running）。因此本文选 HANDOFF+next；两种实现不要让 reviewer 以为是同一形状。

### 2.4 改动文件 / 符号清单（只列清单，未动）

1. **`apps/emulator-lift/src/aot/lift_abi.h`**
   - 在 `proto::GuestOut` 定义/`static_assert` 之后（约 `:538-552`）加声明：
     ```cpp
     extern "C" GuestOut lift_call_guest(void* host, void* mem, lift::LiftFn fn,
                                         std::uint32_t target, std::uint32_t ret_ea);
     ```
     （与 `lift_call_guest_sync` 同处 `namespace proto`；C linkage 下 IR 符号就是 `lift_call_guest`。）
   - 不改 `LiftFn`、不改 `GuestOut` 布局、不改任何现有签名。
2. **`apps/emulator-lift/src/aot/lift_abi.cpp`**
   - 在 `protoStepOnce` / `lift_proto_step` 附近（约 `:1164` 之后）新增 `lift_call_guest`（2.3 的草图）。
   - 依赖：`HostCtx`、`GuestRegs`、`GuestOut`、`X86`、`LiftFn`、`kProtoHandoff` 都已有；无需新 include（`core/seh.h` 已包含，若按 2.3 不特判 SEH 甚至不用它）。
   - **不需要** `protoSyncIn/Out`（它们固定 40 B）；用 36 B in / 40 B out。
   - **不要**用 `::kLiftHalt`（见 Q4 的 `lift-abi-shape.test.mjs` 计数门槛）。
3. **`apps/emulator-lift/src/gen/lift_gen_emit.cpp`**
   - 类内（约 `:2597`，`emitProtoCallShell` 声明旁）加 `void emitProtoCallGuest(const Insn& in, std::uint32_t target);`。
   - 实现放在 `emitProtoCallShell` 附近（约 `:5602` 之后）：2.5 的 IR 形状。
   - 在 `emitProtoCall` 的 S5 前置 B（`:5494-5514`）里：
     - **删掉** `if (comp_.blocks.count(ret)!=0) { preds_.erase(cur_block_ea_); }` 的整段（那条边现在有真实成功臂，不能再从 `preds_` 删）；
     - `pushValue(i32c(ret));` 保留；
     - 把 `emitProtoHandoff(target);` 换成 `emitProtoCallGuest(in, target);`；
     - `dispatchable(target)` / `import_thunk_eas` / `dispatchable(ret)` 的门保持**不动**。
   - 在 `emitProtoCallGuestSync()` 里 `%GuestOut = type …` **之后**加：
     `put("declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)\n");`
     （必须在 `%GuestOut` 类型定义之后；`emitProtoSupport` 开头的 `%GuestRegs` 声明区还没有 `%GuestOut` 类型。）
   - split 可见性：所有选中的 D 分量都被钉在 **part 0**（`lift_gen_emit.cpp:12002-12010`），所以 support（`%GuestOut` + declare）与所有 D 体同份；若 `@lift_cc_<owner>` 定义在别的 part，跨份自动 declare 的扫描会按 `@lift_cc_` 子串补 `declare i32 @lift_cc_<root>(ptr, ptr, i32)`（`12036-12052`），函数指针引用因此可链接。单份 split=1 时该扫描差集为空，函数先后次序不影响 LLVM 解析。
   - **不要**改 `emitProtoSupport` 的 `%GuestOut` 类型、`emitProtoShimShells`、`lift_proto_step` 的声明。
4. **不改**：`src/aot/guest_state.h`、`src/core/x86.h`、`src/aot/aot_dispatch.*`、`lift_sync_stub.cpp`、`src/aot/aot_run.cpp`、`uCallCallee` / U→D gate（`lift_gen_emit.cpp:4544-4565`）、D→D 分支（`5313-5401`）、shim 薄壳（`5602-5690`）。
5. **可选（只做读数，不做判据）**：若想证明新路径真的被走到，可在 `HostCtx`/`ProtoDabiStats`/`run_app.cpp` 汇总行加一个 `du_calls` 计数；但这会改 ABI 结构 + 汇总输出，非最小；`table lookups` 下降与 IR grep 已能证明。⛔ 不要为它加 test/mutation。

### 2.5 推荐下的“关键决策”汇总

- 只处理**静态直接调用** `op.kind == Imm` 且 `dispatchable(target)`、非导入 thunk、且 target 不是当前 D root（D root 已被 d2d 分支接走）——即目前 S5/B 的**整个分支**，不新增更窄的“只 U root”条件。
- 使用 `ownerOf(target)` + `genFunctionName(owner)` 拿 `@lift_cc_<owner>`；不要用 `uCallCallee`（它含 U→D gate 的 `lift_old_` 分支，D 体走不到那个分支，直接写 `genFunctionName` 更清楚，并在生成期保证 target 不是 D root）。
- helper 不查表；不返回 status 3；不检查 running；入向 36 B / 出向 40 B。
- **要改裁决**：把设计 §13.9 的“不引入 `@lift_call_guest`”改成“D callee 真调用；U callee 走 OFF 同一条 `next == ret_ea` 判据的 helper”。这是设计文档/需求单的后续编辑，不在本只读审计里动。

---

## Q3 · 调用点 IR 形状（关键细节）

### 3.1 覆盖哪些 target

目前 S5/B 的门（`lift_gen_emit.cpp:5490-5495`）：

```cpp
auto dispatchable = [this](std::uint32_t ea) {
    return gpr_entries_.count(ea) != 0 && ownerOf(ea) != 0 && dropped_.count(ea) == 0 &&
           !inShimPage(ea);
};
if (op.kind == OpKind::Imm && target != 0 && dispatchable(target) &&
    structure_.import_thunk_eas.count(target) == 0) { ... }
```

建议**覆盖这个分支的全部**：

- **包括**：U 分量（被 skip 的根）的 root；U 分量的非 root entry；D 分量的**非 root** entry（D root 已在 `d2d` 分支：`5313-5398`）；被 skip 的 D root（已从 `proto_dabi_eas` 剔除，见 `11160-11217`）。
- **不包括**：间接/动态目标（`call %reg` / `call [mem]`，在 S5/D 分支 `:5515+` 继续 HANDOFF）；shim 槽/导入 thunk（S1b/S5 前置 A/C 已先接走，`:5405-5464`）；不在派发表的目标（仍 `fail`，`:5574`）。
- **为什么“root 还是非 root”都能覆盖**：`ownerOf(target)` 返回该 entry 所属分量根（`entry_owner` 由 `comp.entries` 逐个 `emplace(ea, root)`，`lift_gen_emit.cpp:11091-11093`）；U 体就是一个按 `entries` 分派的 `switch i32 %ea`（`10894-10899`），非 root entry 也有 case。对 D 分量的非 root entry，`@lift_cc_<owner>` 是 wrapper，`ea != root` 走 `@lift_old_<owner>` 的 U 体（`10520-10525`），与 OFF 行为一致（closure 档每个 D 分量都发 `@lift_old_`：`has_old_body_ = dabi_ && dabi_closure_`，`2117-2120`，发射循环 `11226-11238`）。
- 你提到的“49 个 U 分量”与当前实测 `specialized=2635 skipped=741 of 3376`（`.tmp/v13-full/logs/m1-generate.stderr:621`）不是同一口径；**设计不按计数特判**，只看上面的生成期门。
- 不需要要求“target 的 root 在 `comp_.blocks` 里”：`dispatchable` 已经要求 `gpr_entries_`（派发表入口集）与 `ownerOf != 0`；`writeAotTable` 的契约是“表里一行 = 对应函数 `switch i32 %ea` 里一定有 label”（`lift_gen.cpp:3476-3500`），当前路径若遇到表项与 U body switch 不一致就已经是既有 bug，不是这个设计要放宽的面。

### 3.2 `ret_ea` 与派发表

- `ret = in.ea + in.length`（`lift_gen_emit.cpp:5310`）。
- 静态 gate **保留** `if (!dispatchable(ret)) fail(...)`（`:5496-5499`）：新路径的**本地成功臂**理论上不再需要 `ret` 在派发表里（直接 `br bb_<ret>`），但（a）这是 S5/B 既有前置条件，保留不缩小覆盖面；（b）`status != 0` 的失败路径 / 以后任何 HANDOFF 仍要求宿主机能从 `ret` 继续。注释说“每个 call resume 都是派发表入口”（`5519` 附近、`writeAotTable` 的 `entries`），当前全闭包上不丢站点。**不建议本轮放宽这个门**。
- 成功臂的本地判据沿用 d2d 的：`comp_.blocks.count(ret) != 0 && !mustDispatchAt(ret)`（d2d 在 `5359`；注意 d2d 对 `comp.blocks.count!=0 && mustDispatchAt(ret)` 的本地块会走最后 `fail`，而 S5/B 以前是 HANDOFF 能过的；**本设计不要复制 d2d 的那个 fail**——既然 `dispatchable(ret)` 已在上方验过，非本地情况直接 `emitProtoHandoff(ret)` 即可）。建议再排除 `structure_.intrinsic_roots.count(ret) != 0`（内建根必须经派发走 `lintr_entry_`，`localBlockEdge` 就是因此排除它：`localBlockEdge` 的完整判据见 `4933-4940`）。
- 若 `ret` 是本分量的一个块、不是钩子、也不是内建根 ⇒ `br bb_<ret>`（本地继续，直接受益）；否则（跨分量 / 钩子 / 内建根 / 其他派发入口）`emitProtoHandoff(ret)`（9 槽+eip 提交后交回 trampoline，语义与今天一致）。这样不会把过去能过的站点变成生成期 fail。
- **`preds_` 清理必须按 `local` 条件化（容易漏）**：旧 S5/B 在站点前**无条件**把 `cur_block_ea_` 从 `preds_[ret]` 删掉（`:5507-5510`），因为旧成功路径是 HANDOFF、没有本地 IR 边。新路径在 `local` 时成功臂是真实的 `br bb_<ret>`，必须**保留** `preds_` 并登记 `edge_src_label_`；在 `!local` 时成功臂仍是 `emitProtoHandoff(ret)`、没有本地 IR 边，**必须沿用旧的多前驱清理**（否则 `emitProtoPhi` 会为一个不存在的 IR 源 label 找 incoming / 报非法 IR）。实现上应在站点处先算 `local`：`if (!local && comp_.blocks.count(ret) != 0 && preds_[ret].size() > 1) preds_[ret].erase(cur_block_ea_);`，成功臂用同一个 `local` 决定 `br` vs `emitProtoHandoff(ret)`。

### 3.3 调用点 IR（`emitProtoCallGuest` 草图）

在 `emitProtoCall` 的 S5/B 分支里，**现有**已经做过 `pushValue(i32c(ret))`（`5511`），然后：

```llvm
; ① 公共：9 槽物化 + 真调用（syncBeforeHostCall() 已在 pushValue 之后）
call void @lift_tick_host(ptr %host, i32 N)     ; 通常 N=0（块边界已 flushTick），syncBeforeHostCall 内部发
store i32 %eax_cur, ptr %st+0, align 4
... 9 条（EAX..EFLAGS；ESP 是 push 后的值）       ; 与旧 HANDOFF 的 9 store 同量
%r  = call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>,
                                      i32 <target>, i32 <ret>)
%st = extractvalue %GuestOut %r, 0
%ok = icmp eq i32 %st, 0
br i1 %ok, label %pd_du_ok_<pair>, label %pd_du_esc_<pair>

pd_du_ok_<pair>:
  ; ② live-out：9 槽全部从参数（⛔ 不是 canonical）落回 SSA，与 pd_d2d_ok 两臂同形
  %v0 = extractvalue %GuestOut %r, 2   ; EAX
  ...
  %v8 = extractvalue %GuestOut %r, 10  ; EFLAGS
  ; reg_cache_[s]=%vs; reg_dirty_[s]=false（s=0..8）
  ; ③ 本地还是交回宿主：local = comp_.blocks.count(ret)!=0 && !mustDispatchAt(ret)
  ;                                  && structure_.intrinsic_roots.count(ret)==0
  ;    local → snapshotExit(cur_block_ea_); edge_src_label_[cur_block_ea_][ret].insert(
  ;            "pd_du_ok_<pair>"); br label %bb_<ret>
  ;    !local → emitProtoHandoff(ret)（用刚落的 9 槽；站点处已按 !local 做过 preds_ 清理）

pd_du_esc_<pair>:
  ; ④ 非 0：原样传播 helper 的 status/next + 9 槽（与 pd_d2d_esc 同形）
  %nx = extractvalue %GuestOut %r, 1
  ; %g_<root>_out = {status=%st, detail=%nx, <9 槽从 %r 字段 2..10>}
  ; ⛔ 不要把 %nx 写进 %st+36 canonical.eip：
  ;    helper 已把 cpu.eip（callee 最终/外层入口）拷回 canonical；
  ;    对 kLiftHalt/递归哨兵写 %nx 会把停机 eip 变成 0xFFFFFFFE 之类的哨兵。
  ret %g_<root>_out { ... }
```

**关于 `pd_d2d_esc` / `pd_d2d_ok` 的复用**：label 前缀用 `pd_du_` 避免与 d2d `pd_d2d_` 冲突；`pair = hex(cur_block_ea_) + "_" + hex(ret)` 的确定性拼法沿用 `5311`。

### 3.4 调用前 canonical 物化：`syncBeforeHostCall()` 能否复用、会不会多写

- **能复用**：`syncBeforeHostCall()`（`lift_gen_emit.cpp:2953-2979`）在 `dabi_` 下无条件对 s=0..8 发 `store i32 loadReg(s), ptr stGep(s)`，并在之前 `flushTick()`、清 `seeded_` / `reg_dirty_`。这正是“全闭包 M4”为所有 D 体 helper 调用建立的完整物化契约（注释 `2962-2972`）；D→D 站点前“不得触碰 canonical”的检查只属于 d2d 分支（`5316-5321`），对本分支不适用。
- **顺序**：必须先 `pushValue(i32c(ret))` 再 `syncBeforeHostCall()`，这样 ESP 的新值也被写进 canonical（callee 的 `ret` 要弹的就是它）。`pushValue` 只改 SSA + guest 内存，不碰 canonical。
- **会不会多写**：
  - 与**当前** S5/B 的 HANDOFF 路径比：现在是 `emitProtoHandoff` 发 9 个槽 store + 1 个 `eip=target` store（`5217-5234`）；新路径 `syncBeforeHostCall` 发 9 个槽 store（且因为 D 体自己不再需要写 eip，helper 内部做 36 B memcpy）⇒ **不多写**（还少 1 条 eip store）。
  - 与“只写 dirty 槽”的理想形态比：它在每个 D→U 站点无条件写 9 条（即使某些槽干净）。但这是 M4 已经裁决的 host-call 契约（`2962-2972`），现状的 `emitProtoHandoff` 也是无条件 9 条；不要为本分支退回“只写 dirty”（那正是 `g_4745A0_s` 丢 `edx/ebp/eflags` 的旧 bug 形状）。
  - 块边界已经 `flushTick()`（`9851` 附近），所以 `syncBeforeHostCall` 内的 `flushTick()` 通常发 0 条，不会重复 tick。

### 3.5 调用后的 live-out → SSA

- 用 `%GuestOut` 的字段 2..10（与 `%ShimOut` 共用常量 `kShimOutStatus=0 / kShimOutNext=1 / kShimOutSlotBase=2 / kShimOutSlots=9`，`lift_gen_emit.cpp:1843-1852`；`%GuestOut` 类型同为 `{ i32×11, i64, <2 x i64> }`，字段 0..10 与 `%g_<root>_out` 的 `status/detail/9 槽` 同号）。
- 照 `pd_d2d_ok` 两臂（`5354-5364`）：
  ```cpp
  for (int s = 0; s < 9; ++s) {
      const std::string v = tmp();
      add(v + " = extractvalue %GuestOut " + r + ", " + std::to_string(kShimOutSlotBase + s));
      reg_cache_[s] = v;
      reg_dirty_[s] = false;
  }
  ```
  9 个一个不漏（不用“这个 callee 只写 EAX”的经验挑槽）。`st0`/`xmm0` 字段不消费：D 体生成期拒绝 x87/SSE（`protoDabiNeedsCpuReason`，`10729+`），x87/XMM 活状态一直在 `cpu` 里（helper 只动 36/40 B），不需要 payload。
- 成功臂设置 `reg_cache_` 后要 `snapshotExit(cur_block_ea_)` 并 `edge_src_label_[cur_block_ea_][ret].insert("pd_du_ok_"+pair)`，再 `br label %bb_<ret>`：`emitProtoPhi`（`3442-3520`）对多前驱块按 `edge_src_label_` 找 IR 源 label；现成的 fallback 只会为 D→D 猜 `pd_d2d_ok_*`（`3486-3499`），不会为 `pd_du_ok_*` 猜，**不登记就会落回 `bb_<p>`（错）或触发 LLVM 非法 IR**。`pd_sh_ok_*` 的成功臂也是手工登记（`5636-5640`），可照抄。
- 若成功臂走 `emitProtoHandoff(ret)`（ret 非本地块 / 是钩子），它自己用 `reg_cache_` 的 9 槽 + `eip=ret` 发 HANDOFF（`5217-5256`），不用再额外写。

### 3.6 `ret_ea` 的传法与 U 体返回地址

- D 调用点先 `pushValue(i32c(ret))`（现有 S5/B 已有，`5511`）：把 `ret` 写到 guest `[esp-4]` 并更新 SSA ESP 为 `esp-4`。
- 随后 `syncBeforeHostCall()` 把新 ESP 写进 canonical；helper 把 36 B 拷进 `cpu`；U 体执行到自己的 `ret` 时，`emitRet` 用 `popValue()` 从 guest `[esp]` 弹出这个 `ret` 并 `esp += 4`（`emitRet`/`popValue`：`:4512-4519,5938-5956`），返回 `i32 next = ret`。
- helper 把它与传入的 `ret_ea` 比较：相等 ⇒ status 0（正常返回）；不等 ⇒ HANDOFF + next（帧放弃，trampoline 处理）。**`ret_ea` 参数只用于这一比较，不参与压栈**；U 体的 ret 地址始终来自 guest 栈，与 OFF 的 `call @lift_cc` 完全一致。
- 调用点的 `ret` 常量就是 `i32 <ret>`，与 `pushValue` 写进栈的值同源；U 体的 `ret imm16` 额外弹参由 U 体自己的 `emitRet` 处理（`in.op0().imm`，`5946-5949`），helper 不需要知道。

### 3.7 return eip / 停机 / SEH 的细节（容易写错）

- helper 入向 **只拷 36 B**，所以 `cpu.eip` 保持进入 helper 前的值：即 trampoline 在本次 D 入口设的 `ea`（`aot_run.cpp:922`），或 D 体此前某个 helper（shim 壳、rep、…）留下的值——这与 OFF 的 in-frame U 调用一致（OFF 的 U caller 在直接调用 U 体时也不改 `cpu.eip`）。
- helper 出向 **拷 40 B**：把 U callee 最终 `cpu.eip`（可能是 shim 改过的、或原封不动）带回 `host.state.eip`。D wrapper 的 HANDOFF / BAIL / halt 臂都会把 canonical eip 写回 `cpu`（`10560-10641`），所以 trampoline 的 `r.ea = cpu_.eip`（`aot_run.cpp:1325`）和停机现场与 OFF 对齐。
- 明确**不要**在 helper 里 `cpu.eip = target`（会改变停机 eip，偏离 OFF）或把 `next` 写进 canonical eip（`kLiftHalt` / `kSehDispatchEa` / 栈哨兵会把停点写坏）。这与 `protoStepOnce` 特意写 `cpu.eip = next`（`1144-1146`）是不同用途：那是 D↔old 续接要“宿主下一步从 next 起跑”，这里由 trampoline 在下一步自己设。
- 停机 `kLiftHalt`：helper 分类为 HANDOFF(next=kLiftHalt)，D wrapper 返回 `ret i32 -2`，trampoline 走 `next == kLiftHalt` 停机（`1209-1218`）。SEH：`next == kSehDispatchEa` 同样 HANDOFF(next)，trampoline 走到该 EA 时进入合成 EA/SEH 泵（`aot_run.cpp:245-275, 983-990`）；**不要**在 helper 或 D wrapper 里把它当 status 3（见 Q2.3）。
- 如果未来 U callee 出现 `!cpu.running` 但 `next == ret_ea` 的边缘情形：本设计按 OFF 的 `emitCallReturnCheck` 继续（不等同于“立即停”），因为 OFF 也不在这种 site 查 running；最终在 frame 返回 trampoline 时停。若团队决定要立即停，那是另一个语义单。

---

## Q4 · 守卫怎么红

### 4.1 现有树里会红什么

- **改回 `emitProtoHandoff(target)`：现有守卫没有一条会红。** 现有 `tools/test` 与 `apps/emulator-lift/tests` 里没有任何对 `emitProtoCall` 的 S5/B 分支做形状/计数断言的用例：
  - `tools/test/lift-ud-gate.test.mjs` 守的是相反方向（U 体 in-frame 调 D root 不许落回 `@lift_cc_`）与 U body 发射条件；
  - `tools/test/root-proto-phi.test.mjs` 守根块 phi；
  - `tools/test/lift-abi-shape.test.mjs` 守 `lift_abi.cpp` 的 null/assert 形态；
  - CTest `proto-dabi`（`CMakeLists.txt:674`，`tests/proto_dabi.cpp`）只测 `HostCtx`/helper 级同步，不跑 D→U 调用的生成物；
  - 没有任何测试 grep D→U 调用点的 `@lift_call_guest` 或 `table lookups` 计数。
  ⇒ 改回 HANDOFF 在当前树上是**静默**的（语义等价、只有性能/结构计数退化）。这正是本轮测量的暴露方式（`.tmp/measure/report.md:78,82-88`：`table lookups` 3.89M vs OFF 2.23M）。
- **新路径 status 判定写错（把 `ret_ea` 当 HANDOFF）**：同样**没有现有用例会红**。
  - 若只是“该 status 0 时发了 HANDOFF”：D 帧放弃、trampoline 再派发 `ret_ea`，语义上多绕一次（且该 D 分量的非 root entry 会进 `@lift_old_` U 体），**通常是语义等价但慢**，不是数据损坏；
  - 反过来（把非 `ret_ea` 的 `next` 当 status 0，继续本地 `bb_<ret>`）才是**静默语义错**（callee 已改道/停机，caller 却按正常返回继续），必须靠新守卫挡。
- **附带的守卫交互**：如果实现者选择在 helper 里特判 `::kLiftHalt` / `running`（本设计不推荐），`tools/test/lift-abi-shape.test.mjs:102-105` 会把 `::kLiftHalt` 计数从 2 变 3 而红；该守卫的 `why` 是防“纯指针 null 分支用 `kLiftHalt` 充当诊断层”，不是禁止新的语义分类。推荐按 Q2.3 不引用 `::kLiftHalt`（只判 `next == ret_ea`），因此不需要改这条守卫；若改，必须在改动里说明这是新的合法语义用途并更新计数/注释，⛔ 不能偷偷换成不带 `::` 的写法绕过。

### 4.2 最小守卫方案（建议新增，但不改 mutation 清单）

**G2（语义，纯 C++ helper 单测，最小且最值得）**：在 `apps/emulator-lift/tests/proto_dabi.cpp` 顶部注释与 main 里加一段（或新 CTest，建议复用已注册的 `proto-dabi`，`CMakeLists.txt:674`；它已经是顶层无条件 pure 档，`tests/proto_dabi.cpp` 直接链 `amayui-runtime`）：

- 用一个假 `LiftFn`（直接传函数指针，不需要 `liftDynLookup`）：
  - 入向：设 `host.state.r.r[0]=A`、`cpu.r[0]=B`、`host.state.r.eip=0xDEAD`、`cpu.eip=E`；fake fn 断言 `cpu.r[0]==A` 且 **`cpu.eip==E`**（证明 36 B in / 不动 eip）；然后写 live-out 并返回 `ret_ea`。
  - 断言：返回 `status==0`、`next==ret_ea`、`out.r[0..8]` 是 fake 写的新值、`host.state` 的 40 B == `cpu` 的 40 B（出向同步）。
  - 返回 `next != ret_ea`（例如 `0x401234`）⇒ 断言 `status==kProtoHandoff`、`next==0x401234`、canonical 同步。
  - 返回 `kLiftHalt`（`running=false`）⇒ 断言 `status==kProtoHandoff`、`next==kLiftHalt`（设计选择：不吞、由 trampoline 停；如果实现改成 status 1，就改这条断言并同步设计）。
  - 返回 `kSehDispatchEa` ⇒ 断言 `status==kProtoHandoff`、`next==kSehDispatchEa`（由 trampoline 泵）。
  - （可选）`next==ret_ea` 且 `running=false` ⇒ 按 OFF 仍 `status==0`；如未来决定立即停，改这里并写明语义变更。
- 这条会红的情形：把 `next==ret_ea` 写成 HANDOFF（status 0 断言红）；把任意非 ret 的 next 当正常返回（`status==kProtoHandoff` 断言红，正是静默语义错方向）；入向拷 40 B（`cpu.eip==E` 断言红）；漏一个槽（`out.r[s]` 断言红）。
- 是否满足 §10 三问：**只有“非 ret 当正常返回”这一方向**满足（用户可见的错误执行 + 静默 + 删掉它该错会静默通过）⇒ 如果要给它配 mutation，点名的机制必须是这一条；但按“默认不加 mutation”的纪律，**本设计不加 mutation 条目**。`ret_ea` 误判成 HANDOFF 方向是性能/覆盖退化，不满足 §10 ①，更不该加 mutation。

**G1（形状，防止“改回 HANDOFF”静默退化；纯源码测试，无构建）**：仿 `tools/test/lift-ud-gate.test.mjs` 的风格新增 `tools/test/du-call.test.mjs`（`@env pure @kind gate @why ...`）：

- 断言 `emitProtoCall` 的 S5/B 分支（`lift_gen_emit.cpp` 中 `"AOT v13 / S5 前置 B"` 到 `"AOT v13 / S5 前置 D"` 之间）：
  - 有 `emitProtoCallGuest(` 调用，且**不再**有 `emitProtoHandoff(target)`；
  - 没有 `preds_…erase(cur_block_ea_)`（成功臂现在是真实边）；
- 断言 `emitProtoCallGuest` 体内：
  - `syncBeforeHostCall()` 出现在 `@lift_call_guest` 之前；
  - 有 `icmp eq i32 … , 0` 的成功判定；
  - 成功臂有 9 个 `extractvalue %GuestOut`（`kShimOutSlotBase + s` 或等价 9 循环）并写 `reg_cache_`；非 0 臂把 status/next + 9 槽装入 `%g_<root>_out`；
  - 没有把 `next` 写进 canonical eip（`protoGep("%st", 36)` 的 store）—— 防止那个微妙 eip 错误回来。
- 这条红的是“形状退化”：改回 HANDOFF、只带 EAX/EDX、漏 `edge_src_label_` 等。它不判运行期；按 §10 它是**性能/形状守卫**而非用户可见错误，所以**不配 mutation**（除非团队把“覆盖丢失”也定为用户可见错误）。
- 现有 `tools/test/lift-ud-gate.test.mjs` 无需改（它只约束 `emitCall`/`uCallCallee`/`emitTailCallTo`，新分支在 `emitProtoCall`，不经过这些函数；在 D 体里用 `genFunctionName(owner)` 也不触发它的断言）。

**G3（可选，端到端，不建议本轮做）**：造一个合成 PE，一个 D root 调一个必定 skip 的 U root（例如 U root 含 x87 触发 `dabiUnsupportedReason`），用 `lift-gen --proto-dabi` 生成并断言 `.ll` 里该站点是 `call %GuestOut @lift_call_guest(...)` 而不是 HANDOFF；或在 OFF/ON 两臂跑该 fixture 对比语义指纹。它最能证明“真调用”，但需要新的 PE 构造器 + CMake target（成本高于本轮极简目标）；且本轮没有 mutation 授权。

### 4.3 最小结论

- **要红“改回 HANDOFF”** ⇒ 只能靠新增 G1（源码形状）或 G3（生成物形状）；现有树里没有一条会红。
- **要红“status 判定写错”** ⇒ 新增 G2（helper 单测）；它是唯一能抓静默语义错方向（非 ret 当正常返回）的极简用例。
- **不加 mutation 条目**（§5.3 / §10 默认；G1 不满足①，G2 只有“非 ret→正常”方向值得点名，且本轮也不加）。

---

## 命令与证据附录

### 开工与环境

```text
$ node tools/experience.mjs status
INACTIVE —— 体验锁不存在（/var/folders/.../amayui-re-experience.json）
$ pwd
/Users/nekosu/Documents/Projects/amayui-re
$ git log --oneline -1
e61e65ba docs(req): record why the D-ABI measurement shows no gain — D->U calls still hand off ...
$ wc -l .tmp/v13-full/split1/lift_aot.ll
185475417 bytes（只读；本文未整份读入）
```

### 关键检索（行号均来自这些命令）

```text
$ rg -n 'struct HostCtx|offsetof\(HostCtx, cpu\)|GuestRegs|struct GuestState' apps/emulator-lift/src/aot/guest_state.h
20:struct GuestRegs { ... }
62:static_assert(sizeof(GuestRegs) == 40, ...)
102:struct HostCtx {
104:    X86* cpu;
110:static_assert(offsetof(HostCtx, state) == 0, ...)
111:static_assert(offsetof(HostCtx, cpu) == 272, ...)

$ rg -n 'offsetof\(lift::X86' apps/emulator-lift/src/aot/lift_abi.cpp
51:static_assert(offsetof(lift::X86, r) == 0, ...)
52:... eflags == 32
55:... eip == 36

$ rg -n 'extern "C" void\* lift_proto_host|g_proto_host.cpu =|extern "C" void lift_proto_end' apps/emulator-lift/src/aot/lift_abi.cpp
1018: extern "C" void* lift_proto_host(void* cpu_ptr)
1027: g_proto_host.cpu = static_cast<X86*>(cpu_ptr);
1046: extern "C" void lift_proto_end(void* host)
1040: memcpy(&g_proto_host.state, cpu_ptr, kSyncBytes);   // P2a 旧路 268 B

$ rg -n 'define %GuestRet @lift_enter|define %GuestOut @lift_call_guest_sync|@lift_call_guest' apps/emulator-lift/src/gen/lift_gen_emit.cpp
9972: put("define %GuestRet @lift_enter(ptr %host, ptr %mem, i32 %ret_ea, i32 %ea) {\n");
10025: void FnEmit::emitProtoCallGuestSync()
10026+: %GuestOut = type ...
```

```text
$ rg -n '@lift_call_guest' apps/emulator-lift/src/gen apps/emulator-lift/src/aot
... 只有 @lift_call_guest_sync 的注释/文案；没有裸 @lift_call_guest
$ rg -n -m 2 '@lift_call_guest' .tmp/v13-full/split1/lift_aot.ll
（无输出 = 0）
$ rg -n -m 2 '@lift_call_guest_sync' .tmp/v13-full/split1/lift_aot.ll
13277:define %GuestOut @lift_call_guest_sync(...)
13643:define i32 @lift_call_guest_sync_present()
```

```text
$ rg -n 'emitProtoHandoff\(target\)|AOT v13 / S5 前置 B|auto dispatchable' apps/emulator-lift/src/gen/lift_gen_emit.cpp
5468:  // ---- ★ AOT v13 / S5 前置 B ...
5490:  auto dispatchable = [this](std::uint32_t ea) {
5512:        emitProtoHandoff(target);
$ rg -n 'call resume|resume_entries|writeAotTable' apps/emulator-lift/src/gen/lift_gen.cpp
3476: bool writeAotTable(...)
3500: "Only real entries are allowed ..."
```

```text
$ rg -n 'define i32 @" \+ fnName|switch i32 %ea, label %bad|std::string FnEmit::emitRet|std::string FnEmit::popValue' apps/emulator-lift/src/gen/lift_gen_emit.cpp
10875: put("define i32 @" + fnName() + "(ptr %cpu, ptr %mem, i32 %ea)")
10894: put("  switch i32 %ea, label %bad [\n");
5938: void FnEmit::emitRet(const Insn& in)
4512: std::string FnEmit::popValue()
```

```text
$ rg -n 'cpu_\\.eip = ea|const std::uint32_t next = fn\\(&cpu_|lookupForLiftDyn' apps/emulator-lift/src/aot/aot_run.cpp
95:  LiftFn lookupForLiftDyn(std::uint32_t ea) { return lookupUncounted(ea); }
365: lift::liftDynLookup = &lookupForLiftDyn;
922: cpu_.eip = ea;
1205: const std::uint32_t next = fn(&cpu_, mem_.host(0), ea);
$ rg -n 'LiftFn lookupUncounted|lift_dyn_lookups' apps/emulator-lift/src/aot/aot_dispatch.cpp
355: LiftFn lookupUncounted(...)
358: ++g_stats.lift_dyn_lookups;
```

```text
$ rg -n '入口全 9 槽同步|@lift_enter\\(ptr|ret_ea = load|pd_d2d_ok_|pd_sh_ok_|pd_handoff:|pd_halt:' apps/emulator-lift/src/gen/lift_gen_emit.cpp
5351: pd_d2d_ok_...
5354-5364: d2d ok 9 槽落回 reg_cache_
5639: edge_src_label_[cur_block_ea_][ret].insert("pd_sh_ok_" + pair);
10535: 入口全 9 槽同步 ...（只有 9 槽，无 eip）
10553: call %GuestRet @lift_enter(ptr host, ptr mem, i32 ret_ea, i32 %ea)
10560-10578: wrapper pd_handoff 把 canonical 9 槽 + eip 写回 cpu / ret i32 detail
10603-10641: status 3 不在 handoff/bail/ok ⇒ pd_halt ⇒ ret i32 -2
$ rg -n 'edge_src_label_.*pd_d2d_ok|guess = "bb_"|if \\(tgt != 0 && ir_target_.proto_dabi_eas' apps/emulator-lift/src/gen/lift_gen_emit.cpp
3486-3499: emitProtoPhi 只为 D→D 猜 pd_d2d_ok，其它 call 前驱回退 bb_<p>
```

```text
$ rg -n 'dabiUnsupportedReason|comp.entries.size\\(\\) != 1|di.*proto_dabi_eas' apps/emulator-lift/src/gen/lift_gen_emit.cpp
2105: const std::string why = dabiUnsupportedReason(...)
2117-2120: has_old_body_ = dabi_ && dabi_closure_;
11160-11217: 不动点探针把 skip 的根从 proto_dabi_eas 剔除
```

### 读数（已存在，不进本设计的新结论）

```text
$ rg -n 'table lookups|specialized=2635 skipped=741' .tmp/measure/report.md .tmp/v13-full/logs/m1-generate.stderr .tmp/v13-full/m1.md
.tmp/measure/report.md:78: | `table lookups` | OFF 2,225,099.5 | ON 3,889,225 | ...
.tmp/measure/report.md:82: | `proto-dabi: d2d-calls` | 141,685 | ...
.tmp/measure/report.md:85: | `proto-dabi: shim-shell` | 3,915 | ...
.tmp/v13-full/logs/m1-generate.stderr:621: proto-dabi: specialized=2635 skipped=741 of 3376
```

### 设计文档冲突（需父级显式裁决）

- `docs/03-emulator/aot-function-abi-design.md:3642-3650`（§13.3.3 的 `@lift_call_guest` 草案，只写 `-> %GuestRet`，无 9 槽；与本设计的 `%GuestOut` 不同）。
- `docs/03-emulator/aot-function-abi-design.md:3782-3787`（§13.9 裁决：**不引入 `@lift_call_guest`**；非 D→ABI ⇒ HANDOFF）。本设计是为性能目标显式反转其中“U callee”这一半，应在实施时同步修改这份裁决/需求单，不能只改代码。
