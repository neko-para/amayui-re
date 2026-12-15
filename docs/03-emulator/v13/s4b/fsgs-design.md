# v13 · U1 设计：D-ABI 支持 `fs:` / `gs:` 内存操作数

- 日期：2026-12-15（win32；**只读**分析：未改产品代码、未构建、未跑测试、未 commit；只写 `.tmp`）
- 树：`E:\Projects\amayui-re` / `E:\Projects\amayui-re-dev`；HEAD 均为 `105d6f5c`（`git status --porcelain` 见 §8 的风险注：dev 树有另一个 agent 的 S4b/C2 改动，本分析只读未碰）
- 基线读数（现成产物/日志，不是本轮重跑）：
  - `docs/03-emulator/v13/split8/logs/on-repro-gen.log:1`：`proto-dabi: specialized=807 skipped=525 of 1332`
  - 同日志的 234 条 `fs:/gs: memory operand` skip；其余 `x87 152 · S5 91 · div/idiv 29 · D-D canonical 9 · atomic 4 · S5/B resume 1 · 其它 5`（任务给定直方图）
  - `docs/03-emulator/v13/split8/logs/on-repro-verify-split.log`：`max-part=20341728 B`（20 MiB 上界 `20971520`，余量 **629,792 B**）
  - 另注（不是本轮基线、但说明余量在动）：`.tmp/v13-s4b/impl/on-gen.log:20` 已有 `specialized=811 skipped=521`，`.tmp/v13-s4b/impl/on-verify-split.log` 已有 `max-part=20461026 B`（余量 510,494 B）——这应是 S4b/C2 在途树的读数，U1 必须在它落定后重读基线。

> **2026-12-16 入库追记**：本设计的“超 20 MiB 就停下等裁决 / 不改 cap”条文已被 2026-12-15 用户裁决取代（保持 split=8、按实测 max-part 提高固定上界）。实现已落（提交 `3e2f3ef7`）：实测 `max-part=21,376,838 B`，新固定上界 **22 MiB = 23,068,672 B**；ON split=8 `specialized=1003 skipped=329`、`fs:/gs` 234→0、`0x45EAC0` 进入 D 入口。实现 / 复审 / 日志见 `docs/03-emulator/v13/u1-fsgs/`；以下旧基线 / 旧命令保留为当时记录。

## §1 结论与最小方案

1. **234 个根的实际形状非常单一**：全部只有 **`fs:0`**，**没有 `gs:`**、没有非零/索引/基址形式的 fs/gs 偏移；全部是 32 位 `mov`，既有读也有写：
   - `mov eax, large fs:0`（读 SEH 链头）；
   - `mov large fs:0, eax`（建立帧）；
   - `mov large fs:0, ecx`（拆帧/多路径）。
   215 个非 collapsed 函数里：215 次读、215 次写 eax、274 次写 ecx（27 个函数有多条 unwind 路径，单函数最多 120 次）；7 个 IDA collapsed 函数（`__EH_prolog3` / `__SEH_prolog4` 等）的旧体 IR 也只出现 `%cpu+52`（fs），没有 `%cpu+56`（gs）。详见 §2。
2. **现状拒因**：`protoDabiNeedsCpuReason` 对每个 insn 的 3 个操作数扫 `OpKind::Mem && (seg_fs || seg_gs)`，命中就返回 `"fs:/gs: memory operand"`（`src/gen/lift_gen_emit.cpp:11186-11190`）。它在 `closure=true` 时也拒；不是“先跳过、后面再判”，而是**整根 skip**（`dabiUnsupportedReason` `:2388` / 探针 `:11721` 起的 probe 都会看到）。`emitProtoBody` 里另有一份同源硬检查（`:11257-11267`），删判据时要一起改/确认它走同一个函数即可。
3. **D 体 lowering 现状**：`eaOf` 的 fs/gs 分支只在“有 `%cpu` 的 U 体”形状下成立（`:4462-4468`，`cpuGep(kFsBase/kGsBase)`）。D 体没有 `%cpu`（符号签名 `@g_<EA>_s(ptr %host, ptr %mem, i32 %ret_ea, %g_<EA>_in %ins)`，见 `:11085` / `:11099`），所以今天 D 体**到不了**这段；只删 gate 不补 lowering 会生成引用未定义 `%cpu` 的 IR（clang/构建红，不是静默）。`eaOf` 还被 `Op::Lea` 共用（`:8601`）；本批 234 根没有 fs/gs 的 `lea`，行为不变。
4. **最小方案（选 A）**：在 `FnEmit::eaOf` 的 fs/gs 分支按 `dabi_` 分叉——D 体用
   `%host`（`HostCtx*`）→ 取 `HostCtx.cpu`（+272，`X86*`）→ 取 `X86.fs_base/gs_base`（+52/+56，已由 `x87_layout.h` 的 `kFsBase/kGsBase` + `lift_abi.cpp:84-87` 断言钉住）→ i32 加到 EA。
   同时删除 `protoDabiNeedsCpuReason` 的 **fs/gs 内存操作数**判据（保留 `dabiUnsupportedReason` 的 `segment register access is out of scope`，即 `mov ax, fs` 这类段寄存器操作数仍拒；保留 `:268` 的 8/16/32 字节内存大小门）。**不需要 runtime helper**，也不需要改 canonical AB；详见 §3。
5. **不要读 `%host+52`**：`HostCtx` 的 +0 是 `GuestState`，其中也有 `s.fs_base`（`guest_state.h:25-28`，偏移恰好也是 +52），但它**不是活镜像**——当前只有 40 B `GuestRegs` 是活的（`lift_abi.cpp:1254-1259` 明确写“40..267（x87 / XMM / mxcsr / seg / fs_base / gs_base）没有镜像值”；`guest_state.h:96-97` 也注“仍只有 40 B 是活镜像”）。把 `HostCtx+52` 当成 `X86.fs_base` 会静默读到 0/陈旧值，是本单元最危险的错法；必须走 `%host -> HostCtx.cpu* -> X86+52/56` 两级。
6. **`0x45EAC0`**：静态看只含这 3 个 `fs:0` 站点（`0x45EACA` / `0x45EAE5` / `0x45EB8D`），无 x87/SSE/div/atomic/段寄存器；5 个直接 call 目标 `0x40C210` / `0x457B90` / `0x45E6C0` / `0x4E6F18`（operator delete 本地目标）/ `0x4E73EB` 都是 closure 根且当前不在 skip 日志里。修 fs/gs 后**预计 D-specialized**（`<待核>`：需 ON 生成确认；SEH chunk `0x515560` 不是独立根/分量，异常路径见 §4/§8）。
7. **20 MiB 预算（必须先看 §5）**：静态估算显示，234 根中“无 x87/div 的 210 根”（包含 7 个 collapsed）若大部分成为 specialized，新增 IR 文本量约 **14.2–20.1 MB（全树）**，而 split=8 全树残余上界只有约 **5.04 MB**（基线 8×629,792 B；在途树更低）。**极可能顶穿 20 MiB**，因此实现后第一步必须实测 `--verify-split`；若超界，**提高上界 / 改 `LIFT_AOT_SPLIT` / 其它结构性减重**都要父级/用户裁决（本设计不擅自改）。
8. **顺序/依赖**：U1 与 S4b WndProc+C2 都改 `lift_gen_emit.cpp`（C2 在 `emitProtoCall` ~5800；U1 在 `eaOf` ~4462 和 `protoDabiNeedsCpuReason` ~11188，hunk 不同但同文件），且 C2 已改变 skip 计数/`max-part`。按 §14“两条活跃车道不许同时改同一批文件”，U1 应等 C2 落定后再在 dev 上做；U1 本身不依赖 WndProc 语义。U2（font `EnumFontFamiliesExA` 同步）依赖 U1 把 `0x45EAC0` 变成 D 入口。详见 §7。

---

## §2 234 个 fs/gs 根的静态画像

### 2.1 口径与复现（只读）

本节的数字来自 234 行 skip 日志 + `.lst` 语料 + 现成 split8 产物（不是新生成器读数）：

```powershell
# 根集：234 个“首个拒因是 fs/gs”的根
rg -c "fs:/gs: memory operand" docs/03-emulator/v13/split8/logs/on-repro-gen.log
# 234

# 本分析的只读脚本（仅读日志/语料/现成 .ll；脚本写在 .tmp，不碰产品代码）
node .tmp/v13-s4b/fsgs_scan.mjs          # 函数级 fs/gs 形态 + 其它静态类别
node .tmp/v13-s4b/fsgs_top.mjs           # 按旧体大小排序 + 唯一函数数
node .tmp/v13-s4b/fsgs_collapsed.mjs     # 7 个 collapsed 根的旧体 IR（fs 偏移）
node .tmp/v13-s4b/fsgs_dedup2.mjs        # 唯一函数（非 collapsed）的 fs 站点去重计数
```

扫描规则（明确边界）：
- 从日志取 `skip 0x<EA> proto-dabi: fs:/gs: memory operand` 的 EA。
- 在 `.lst` 里按根 EA 找 `proc near` / collapsed 记录；非 collapsed 根取对应的 `proc near … endp` 函数体；interior root（`# why: indirect-entry`，如 `0x0042B526`）取它所在的外层函数体。
- 统计函数体内的 **fs/gs 内存操作数**（mnemonic 操作数里出现 `fs:`/`gs:`），以及 x87/SSE/div/atomic/段寄存器/内存目的移位等静态类别。
- **已知粗度**：这是“按函数体”的静态扫描，不是生成器对 component 块的精确扫描。12 个 interior 根共享外层函数；7 个 collapsed 根 IDA 没列指令，只用旧体 IR 看了 fs 偏移；`S5 call site` / `D-D canonical` 依赖生成器侧的槽/站点分析，**静态扫不出来**。所以下文的“可能通过”是上界口径，必须 ON 生成复核。

### 2.2 结果

| 项 | 读数 | 证据 |
|---|---:|---|
| fs/gs skip 根总数 | **234** | `on-repro-gen.log` 的 234 条 `fs:/gs: memory operand` |
| 其中有 `gs:` 的根 | **0** | 215 个非 collapsed 函数 + 7 个 collapsed 旧体 IR 均无 `%cpu+56` |
| 有非零/非 `fs:0` 偏移的根 | **0** | 扫描到的唯一形式是 `large fs:0`；`fs:[reg+…]` / 非零立即数 0 条 |
| 非 collapsed 根 / 唯一函数 | 227 根 / **215** 个函数 | 12 个 `indirect-entry` interior 根共享外层函数；`# why` 见 `aot/closure.txt:272` 等 |
| collapsed 根 | **7** | `0x004EFA56` `__EH_prolog3` · `0x004EFA89` `__EH_prolog3_catch` · `0x004EFB2E` `__EH_epilog3` · `0x004F1230` `__SEH_prolog4` · `0x004F1275` `__SEH_epilog4` · `0x00505240` `__IsNonwritableInCurrentImage` · `0x005069B9` `__abnormal_termination` |
| 函数体 fs 形态（215 个唯一函数去重） | 读 `mov eax, large fs:0` **215**；写 `mov large fs:0, eax` **215**；写 `mov large fs:0, ecx` **274**；其它 mnemonic/写入形式 **0** | 27 个函数有 >1 条写 ecx（单函数最多 120 条 unwind 路径）；全部 32 位 `mov` |
| 是否有读也有写 | 是：每个函数至少 1 读 + 2 写（eax 建帧 / ecx 拆帧） | 同上；`0x45EAC0` 典型 3 站点 |
| collapsed 旧体 IR 的 fs/gs | 只有 `getelementptr i8, ptr %cpu, i64 52`（fs），0 个 `i64 56`（gs）；每函数 1–3 处 | `fsgs_collapsed.mjs`；`0x4EFA56` 3 处/`0x4F1275` 1 处等 |
| 静态可见的其它拒因（按函数体） | x87 **22** 根、div/idiv **4** 根（有重叠时按“根”计；共 24 个不同根）；SSE **0**、atomic **0**、段寄存器 **0**、内存目的移位 **0** | `fsgs_scan.mjs` 的 `cats`；例子：`0x00412290` x87=5/div=3、`0x00417800` x87=8、`0x004A7210` x87=34、`0x00469260` x87=174/div=1 |
| 静态可见的间接 call | 35 根有 `call reg` / `call [mem]`；closure 下动态目标走 HANDOFF，**本身不是拒因**；但其中若落未迁 IAT 槽/未匹配槽，可能成为 S5 第二拒因 | 扫描只按形式计数，**S5 不能静态定** |
| 静态扫描认为“除 fs/gs 外无上述指令类别”的根 | **210 = 234 − 24**（含 7 collapsed；非 collapsed 203） | `fsgs_scan.mjs`：`roots with only fs/gs (...)` / `no x87/div` |
| 静态上界 X（修 fs/gs 后可能 specialized） | 函数级粗扫 **X ≤ 210**（严格上界仍是 234：interior 根的 x87/div 若在不可达块，粗扫会误计）；下界 ≥ 1（`0x45EAC0`，但也要 ON 确认）；实际 X **`<待核>`**（S5 call site、D-D canonical、调用/续接形状、collapsed 调用面都可能再拒） | 见 §5 的预算影响 |

### 2.3 `0x45EAC0` 专查

- `.lst` 149006-149112（`Proc`）：`0x45EACA mov eax, large fs:0`、`0x45EAE5 mov large fs:0, eax`、`0x45EB8D mov large fs:0, ecx`；其余无 fs/gs。
- 直接 call 目标：`0x45EB34 → sub_40C210`、`0x45EB4A → sub_457B90`、`0x45EB5A → sub_45E6C0`、`0x45EB70 → operator delete`（本地目标 `0x4E6F18`）、`0x45EB9D → sub_4E73EB`。这 5 个 EA 都是 `aot/closure.txt` 的 `call-target` 根（行 109/396/429/1000/1003），且均不在 `on-repro-gen.log` 的 skip 列表里。
- 因此修 fs/gs 后**静态应通过**；但它的 SEH handler `Proc_SEH` 在 `0x515560`（`FUNCTION CHUNK`，不是独立根/分量），异常时主机 SEH 如何进入该 chunk 与 U1 无关且本轮未验证（`<待核>`）。普通返回路径（boot-240 的 16 次 font 回调）不触发异常。

---

## §3 D 体 lowering / 发射形状

### 3.1 现状（精确到行）

- **U 体 `eaOf`**（`src/gen/lift_gen_emit.cpp:4447-4468`）：
  1. `ea = disp`（i32 常量）+ base（`loadReg`）+ index*scale（i32 逐条 `add`/`mul`，32 位回绕）；
  2. 若 `m.seg_fs || m.seg_gs`：`b = load i32, ptr [%cpu + kFsBase/kGsBase], align 4`，然后 `ea = add i32 ea, b`；
  3. 返回 `ea`，`loadMemAt` / `storeMemAt` 再 `zext i32 ea to i64` 加 `%mem`。
  这与语义真源 `src/core/x86.cpp:69-75` 的 `X86::eaOf` 逐位一致（32 位 `uint32_t` 加法；`if (m.seg_fs && fs_base)` 加 0 恒等，故无条件加）。
- **D 体当前不能走**：`protoDabiNeedsCpuReason`（`:11141-11193`）在 `:11186-11190` 拒掉；该函数按“发射器是否引用 `%cpu`”建模（文件头 `:11127-11140` 的 M1 清单）。D 体没有 `%cpu`；`cpuGep` 定义就是 `getelementptr i8, ptr %cpu, i64 <off>`（`:8802-8805`）。所以既有 `eaOf` 的 fs/gs 分支在 D 体是“死路”，不是“已支持但没测”。
- **D 体约束**：
  - 签名固定有 `ptr %host`（`%host = HostCtx*`），`%mem = guest memory`；`%st = gep %host, 0`（`finalizeProtoV1` 的 prelude）。
  - 不能从 canonical load：`loadReg` 的 D 分叉规定“块内第一次读槽 = live-in，用 `%g_<EA>_in` 的 SSA 值；写过又被 invalidate 直接 fail”（`:2925-2958`）。所以不能把 fs_base 塞进 `HostCtx.state` 后当寄存器读。
  - `%host` 的 +0 是 `HostCtx.state`（`GuestState`），不是 `X86`；`%host + 272` 才是 `X86*`（`guest_state.h:102-111`，`static_assert(offsetof(HostCtx, cpu)==272)`）。`X86.fs_base/gs_base` 已由 `x87_layout.h:50-51` 的 `kFsBase=52 / kGsBase=56` 和 `lift_abi.cpp:84-87` 的 `static_assert` 钉住。注意 **`HostCtx+52` 与 `X86+52` 数值相同但语义完全不同**：前者是 `HostCtx.state.s.fs_base`（`GuestState` 的 `GuestSeg`：`guest_state.h:25-28`），当前不是活镜像（`lift_abi.cpp:1254-1259`）。

### 3.2 方案对比

| | A：D 体直接读 `%host → HostCtx.cpu → X86`（推荐） | B：新增 runtime helper | C：把 fs/gs 复制进 canonical/`%host` 旁路 |
|---|---|---|---|
| 改哪里 | `lift_gen_emit.cpp` 的 `eaOf` D 分叉 + 删 fs/gs gate；共享常量/断言或 `offsetof`（防漂移） | `lift_abi.{h,cpp}` 新增 helper（如 `@lift_seg_base(ptr %host, i32 seg)`），`lift_gen_emit.cpp` 的 `eaOf` 发 call，`emitProtoSupport` 与 split 每份 header 加 `declare` | 在所有 host 边界把 `HostCtx.state.s.fs_base/gs_base` 做成活镜像（8 B 同步），`eaOf` D 体读 `%host+52/56`；改 `callGuestSync` / `lift_proto_shim_stub` / `lift_call_guest` / `lift_proto_rep_bulk` / shim 壳等 40 B 镜像口径 |
| 正确性 | 每次 fs/gs 访问现读 `h.cpu->fs_base`；不缓存，host 边界改 base 能看见；语义与 U 体同源 | 同左；helper 可加 `assert(h.cpu)`，把布局知识收在 C++ | 需证明**每一个** host 边界都同步 8 B，否则静默陈旧（且会把 canonical 从 40 B 变 48/268 B 口径） |
| 代价 | 最小；无新符号；每条 fs/gs 多 2 条 GEP + 2 条 load（本来 U 体是 1 条 GEP+1 条 load） | 每条 fs/gs 一次外部调用；默认 `LIFT_AOT_LTO_RUNTIME=OFF` ⇒ runtime helper 不编 bitcode，**不能内联**；需维护 split=1 与 split>1 两份 declare；还要决定是否把它视作 host 调用（本 helper 只读，理论上不需要 `syncBeforeHostCall`，但这是额外契约） | 触点最多；且 `HostCtx.state` 现只有 40 B 活镜像，必须同时改多处同步与测试口径；风险最高 |
| 对 B 的预算影响 | 与 A 差不多（D 体本身是增长主体） | 每条 fs/gs 多一次 call，文本略少但运行时 call 多；不能解决 §5 的 20 MiB 主问题 | 不会减少 D 体数/大小 |
| 防漂移 | 用 `offsetof(lift::proto::HostCtx, cpu)`（`lift_gen_emit.cpp` 已 `#include "aot/lift_abi.h"` → `aot/guest_state.h`）或把 272 放进共享常量头 + `static_assert`；`kFsBase/kGsBase` 已有共享常量+assert | helper 内部用 `h.cpu`，布局知识只在 C++ | 需要同步布局断言，但更复杂 |

**结论：选 A。** B 的“把布局知识收进 runtime”优点抵不上新增符号、split declare 与每条指令的外部 call 成本；C 的 40 B 活镜像口径改造远大于本单元，且 §5 的 IR 增长主要来自 D 体本身，不是 fs lowering 的几条 load。

### 3.3 方案 A 的精确改法

#### (1) `eaOf`：增加 D 分叉（不改 U 形状）

伪代码（`FnEmit::eaOf`，当前 `:4462-4468`）：

```cpp
if (m.seg_fs || m.seg_gs) {
    const uint64_t xoff = m.seg_fs ? x87l::kFsBase : x87l::kGsBase;
    const std::string b = tmp();
    if (dabi_) {
        // D 体没有 %cpu；%host 是 HostCtx*。
        // ⛔ 不要写成 getelementptr %host, 52/56：那是 HostCtx.state.s.fs_base（陈旧）。
        const std::string hp = tmp();
        add(hp + " = getelementptr i8, ptr %host, i64 " + std::to_string(kHostCtxCpuOff));
        const std::string cpup = tmp();
        add(cpup + " = load ptr, ptr " + hp + ", align 8");
        const std::string bp = tmp();
        add(bp + " = getelementptr i8, ptr " + cpup + ", i64 " + std::to_string(xoff));
        add(b + " = load i32, ptr " + bp + ", align 4");
    } else {
        add(b + " = load i32, ptr " + cpuGep(xoff) + ", align 4");
    }
    ea = ea.empty() ? b : bin("add", "i32", ea, b);   // i32 add ⇒ 32 位回绕
}
return ea.empty() ? std::string("0") : ea;
```

生成 IR 形状（`0x45EACA` 的 `fs:0` 读，示意；`%tN` 由 `tmp()` 生成）：

```llvm
  %t10 = getelementptr i8, ptr %host, i64 272      ; HostCtx.cpu（用共享常量/offsetof）
  %t11 = load ptr, ptr %t10, align 8                ; X86*
  %t12 = getelementptr i8, ptr %t11, i64 52         ; X86.fs_base
  %t13 = load i32, ptr %t12, align 4
  %t14 = zext i32 %t13 to i64                       ; ea=0 时；若 ea 非零则先 add i32
  %t15 = getelementptr i8, ptr %mem, i64 %t14
  %t16 = load i32, ptr %t15, align 1
```

`fs:0` 写 `mov large fs:0, ecx` 同理：`ea = add i32 0, base`（或直接 base）→ zext → GEP `%mem` → `store i32 ... align 1`（与 `storeMemAt` 现有对齐/写法一致）。

要点：
- 两级取址都必须有：`%host+272` → `load ptr` → `+52/+56`。**不能**直接把 `kFsBase/kGsBase` 用在 `%host` 上。
- 加法必须仍是 `i32`（`bin("add","i32",...)`），不要改成 i64；`loadMemAt`/`storeMemAt` 的 `zext i32` 位置不变。
- 不缓存、不提升到 entry；每次 fs/gs 访问在发射点现读 `X86.fs_base`。正确性理由见 §4（段基址可由 host 改变）。
- D 体的 `%host` 在 `@g_<EA>_s` 里始终是实参；生成的 `@g_<EA>` thunk 与 D→D/D→U 都传同一个 `%host`（`lift_gen_emit.cpp:11085`、`:5490`、`:5993`）。
- 不新增 IR 类型/声明（所以 split=1 和 split>1 的 header/declare 列表都不需要改，这一点显著优于 B）。

#### (2) 放行 gate：删 fs/gs 内存操作数判据，保留其它门

`protoDabiNeedsCpuReason`（`:11141-11193`）：
- 删除 `for (int i = 0; i < 3; ++i) { ... if (op.kind == OpKind::Mem && (op.mem.seg_fs || op.mem.seg_gs)) return "fs:/gs: memory operand"; }`（`:11184-11191` 的该循环；具体是 `:11188-11189`）。
- 同时更新文件头注释 `:11127-11140` 的清单（把 fs/gs 从“需要 %cpu”/拒绝项中移除），否则后续 review 会按旧口径误读。
- **保留**：
  - `dabiUnsupportedReason` 的段寄存器操作数判据 `:2383-2386`（`mov ax, fs` 这类，不是 `fs:` 内存；直方图另有 1 个这种 skip）；
  - `unsupportedReasonOf` 的 `op.mem.size != 1/2/4` 门（`:268`）——D 体仍只覆盖 1/2/4 字节内存；
  - x87 / SSE / packed / div/idiv / 原子闸 / mem-dest shift / rep（非闭包）等既有门——它们与本单元无关，不为放行 fs/gs 而放宽。
- 这条判据对 `closure=false` 的 D 原型也生效。去掉后两者都支持：`emitProtoSupport` / `emitProtoWrapper` 对单函数原型同样提供 `%host` 与 `@lift_proto_host`（`:10324`、`:10946`）。若父级希望**只**在 closure 模式支持，也可写成 `if (!closure && fsgs) return ...`，但这会留下单函数原型与闭包形状不一致、且 `0x45EAC0` 是 closure 根；**建议统一删除，不要留 closure 条件**（语义来自同一个 `eaOf`，单函数 D 体同样有 `%host`）。
- `emitProtoBody` 的二次硬检查（`:11253-11268`）现在调用同一个 `protoDabiNeedsCpuReason`；改一处即可，但注释里的 “fs-gs” 文案建议同步（不改会误报原因文本）。

#### (3) 防漂移：常量/断言

现状：
- `X86.fs_base/gs_base` 的偏移是**共享契约**：`src/core/x87_layout.h:50-51` 的 `kFsBase/kGsBase`，发射器已包含；`src/aot/lift_abi.cpp:84-87` 用 `static_assert(kFsBase == offsetof(X86, fs_base), ...)` 钉住。**52/56 不会静默漂**。
- `HostCtx.cpu` 的 +272 **只有** `src/aot/guest_state.h:111` 的 `static_assert(offsetof(HostCtx,cpu)==272)`；发射器当前不引用 `HostCtx`，也没有共享常量。若在发射器里硬编码 `272`，以后改 `HostCtx` 布局时 guest_state.h 的 assert 会红、迫使改那里，但发射器的字面量不会自动跟着红 ⇒ **会静默读到别的字段**。
- 推荐之一（最小、自动跟随）：发射器已经 `#include "aot/lift_abi.h"`（`lift_gen_emit.cpp:84`），而 `lift_abi.h` 无条件 `#include "aot/guest_state.h"`（`lift_abi.h:61`），因此可直接在 `eaOf` D 分支用 `offsetof(lift::proto::HostCtx, cpu)`（`<cstddef>`），并把 `guest_state.h:111` 的 static_assert 留着作为第二道防线。生成 IR 中的数字由编译期布局决定，天然防漂移。（注意：这会让发射器 TU 继续依赖 `HostCtx` 的类型定义；它已经被头文件传递包含。）
- 推荐之二（若坚持“发射器只依赖 x87_layout.h 这种字面量契约”的风格）：在共享头里加 `constexpr std::uint64_t kHostCtxCpu = 272;`（可放 `src/core/x87_layout.h` 或新建 `src/aot/host_ctx_layout.h`，后者需确认生成器 include 路径），并在 `lift_abi.cpp` 加 `static_assert(offsetof(HostCtx, cpu) == kHostCtxCpu)`。这样数字只有一份、assert 把契约钉住。
- 不推荐在 `eaOf` 里写裸 `272`（无共享断言、静默漂移风险高）。

#### (4) 不选 B 的补充

- 现存 `lift_fs_base(void* cpu)` / `lift_gs_base(void* cpu)`（`lift_abi.cpp:291-298`，`lift_abi.h:170-171`）是历史诊断接口，当前零调用；它们是 **cpu 指针**参数，不是 host，不能直接满足 D 体（D 体没有 cpu；仍要先从 host 取 cpu）。若要 B，不是复用它们，而是新增 `@lift_seg_base(ptr %host, i32 seg)` 之类的 host 参数 helper。
- B 的 declare 落点：split=1 由 `emitProtoSupport` 在首个 selected chunk 发；split>1 由 `emitModuleSplit` 的 support 份 + 非 support 份硬编码 `head` 发（`lift_gen_emit.cpp:12985-13010` 一带的 16 条 declare），漏一处就会 clang “use of undeclared”。A 不需要任何 declare。

---

## §4 正确性边界

### 4.1 EA 32 位回绕

- `X86::eaOf` 用 `std::uint32_t`：`disp + base + index*scale + fs_base` 全部 mod 2^32（`src/core/x86.cpp:69-75`）。
- 发射器 U 体 `eaOf` 用 i32 逐条 add（`lift_gen_emit.cpp:4449-4467`），`loadMemAt` 再 `zext i32 ea to i64` 加 `%mem`。D 分支必须保持：**base 加到 `ea` 用 i32 add**，不要先 zext 再 i64 加；`fs:0` 是 `ea=0`，结果就是 `fs_base` 的低 32 位。`fs_base=0xFFFFF000` + disp 0x2000 的合成 case 应回绕到 0x1000；真实 234 根只有 disp 0，但语义要与 `X86::eaOf` 一致。
- 本批 234 根没有非零 disp、index 或 gs；32 位回绕主要由通用 `eaOf` 加法保证，不因 D 分叉改写。

### 4.2 `fs:0` 写（SEH 链）对 cpu / canonical 的影响

- `mov large fs:0, reg` 只写 guest memory（`%mem + zext(fs_base)`），**不改** `cpu.fs_base/gs_base`、GPR/EFLAGS/EIP，也不改 `HostCtx.state`。发射器里与普通内存 store 同一条 `storeMemAt` 通道（`:4530-4540`）；默认 `LIFT_AOT_NOTE_WRITE=OFF` 时不发宿主调用，直写 `%mem`。
- 它写的是 guest 的 TEB/SEH 链；宿主 `Seh` 读的是同一份 `mem`（`seh.cpp:265-274` 用 `cpu.fs_base` 读链头）和同一个 `X86`。因此在 D body 里执行与 U body 里执行语义相同：D 体用 live `X86.fs_base`、写 live guest memory；不会因为 canonical 只有 40 B 镜像而丢 fs_base。
- 反过来说，若错读 `HostCtx.state.s.fs_base`（+52），可能把 SEH 链头写去 0 或旧 TEB ⇒ 静默内存破坏/崩溃。§6 的守卫/测试必须钉住“用 `HostCtx.cpu` 而不是 `%host+52`”。
- `HostCtx.state` 不在 fs:0 写之后刷新 fs_base；没有这个必要（[`X86.fs_base` 才是活值，canonical 的 fs_base 本来就不是 40 B 镜像的一部分]）。

### 4.3 段基址变化、`HostCtx.cpu` 刷新时机

- guest 指令不能写 `X86.fs_base/gs_base`（没有 `mov` 到该字段的发射；`mov sreg` 只写 `X86.seg[]`，且 D 体已由 `dabiUnsupportedReason` 拒段寄存器操作数）。所以 D 体内 fs_base 只可能被 **host** 侧改动。
- 现有写 `fs_base/gs_base` 的 host 点（全局搜索）：
  - 主线程 init：`src/aot/aot_host.cpp:314-315`（`cpu_.fs_base = setup_.teb; gs_base=0`）；
  - 音频 feeder 自己的上下文：`src/host/audio.cpp:1590`（`audio_cpu_.fs_base = feeder_teb`；并见 `audio.cpp:964-979` 的 save/restore）；
  - winmm 第二上下文：`src/win32-obj/winmm_context.cpp:212`（`winmm_cpu_.fs_base = winmm_teb_`）；
  - `tests/*` 夹具。
  三者是**不同线程的 X86 / thread_local HostCtx**（`guest_state.h:89-97` 明说三份 thread_local）。宿主 SEH unwinding 不写 `fs_base`（`src/core/seh.cpp` 只读 `cpu.fs_base`）。
- `HostCtx.cpu` 的刷新：
  - 每个 D wrapper 入口：`@lift_proto_host(%cpu)` → `lift_proto_host` 设 `g_proto_host.cpu = cpu_ptr`（`lift_abi.cpp:1035-1047`）；`emitProtoWrapper` 在 `pd_go` 每次调用它（`lift_gen_emit.cpp:10946`）。
  - `callGuestSync`：`h.cpu = &cpu`（`lift_abi.cpp:1615-1616`），其 `cpu` 就是当前 shim 的 X86（同线程同一对象）。
  - `lift_proto_begin`（旧 scaffold）也设（`:1055`），但 v1 生成物不调用它。
- 因此：`%host` 是**本线程** `thread_local HostCtx` 的地址，调用期间稳定；`%host->cpu` 指向本线程的 `X86`，在每次 host→D 入口刷新；D 体内不会因为 guest 执行而改变。D 体每次 fs/gs 访问都**现读** `h.cpu->fs_base`，所以即使同一个 D body 中发生宿主调用、而宿主改了本线程的 X86（例如未来的线程/TEB 切换），也不会用旧值缓存。反过来，**不要**把它 hoist 到 entry 缓存。
- **前提不变量**：同一个线程在嵌套调用期间 `HostCtx.cpu` 始终回到同一个 `X86`（或换值后所有 D body 都认为这是当前上下文）。现产品是每线程一个主 `X86`；feeder/winmm 在各自线程各一份。若某夹具/未来的 shim 在同线程构造第二个 `X86` 并重入 D wrapper，`g_proto_host.cpu` 会被覆盖，外层 D body 之后的 fs/gs 会读新的 `X86`；这是既有 `lift_proto_host` 的全局口径问题，不是 U1 新引入，但要作为风险登记（§8）。

### 4.4 D→U / D→D 与 `%host` 一致性

- D→U：`emitProtoCallGuest` 发 `call %GuestOut @lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 ret_ea)`（`lift_gen_emit.cpp:5993`；helper 定义 `lift_abi.cpp:1220-1240`）。helper 用 `h.cpu`（`assert(h.cpu)`），入向只拷 36 B、出向拷 40 B（不改 eip 入向），用同一 `X86` 跑 U 体；U 体有 `%cpu`，fs/gs 走既有 `%cpu+52/56`。返回后 D 体的 `%host`/`h.cpu` 未变，后续 fs/gs 读同一个 `X86.fs_base`；正确。
- D→D：`emitProtoTailTransferDroot` / `emitProtoCall` 传同一个 `%host` 给 `@g_<target>_s`（`lift_gen_emit.cpp:5409-5454` 等）；双方 fs/gs 都读同一 `h.cpu`。
- U 体对 D root 的 in-frame call/tail：`uCallCallee` 明确改道 `lift_old_<EA>`（U 体），只有 trampoline 派发 root entry 才进 D 体（`lift_gen_emit.cpp:4624-4640`）。因此不会出现“U 体用 `%cpu` 路径、却被当作 D 体”的错配；U 体自己的 fs 路径本来就不需要 U1 改动。
- `uCallCallee`/`@lift_call_guest` 的 `host` 参数一直来自调用方 `%host`；没有“换了 HostCtx 指针”的路径。唯一需要防的是上面 `h.cpu` 被同线程另一个 `X86` 覆盖。

### 4.5 `0x45EAC0` 的 SEH 帧 / `GuestCallStack` 交互

- `0x45EAC0` 是 `__stdcall Proc(LOGFONTA*, TEXTMETRICA*, DWORD, int*)`，用 `fs:0` 建/拆 SEH 帧；它不读写 `GuestCallStack` 结构。`GuestCallStack` 的框架在 guest 栈 + host 侧注册表；SEH 链在 guest TEB（`fs:0`），两者是不同内存区域/不同机制。
- 在 boot-240 里它被 font 枚举调用 **16 次**（当前 ON split=8 日志 `.tmp/v13-wndproc/split8/boot240-on.log:262-263`；C1 时 `sync-call=0` 是旧 `GuestCallStack` 路径）。U1 之后即使未做 U2，这 16 次会经 `lift_cc_45EAC0` 的 root 入口进入 **D 体**（因为根已在 `proto_dabi_eas`，wrapper 的 `pd_go` 走 D；而 0x45EAC0 的 D 体有 fs:0）。因此 **boot-240 会真实执行 D 体的 fs:0 读/写**（虽然 `sync-call` 仍为 0，因为 U2 还没迁 shim）——这是 U1 很有价值的运行期冒烟，但仍不是异常路径验证。
- 若在回调中发生异常：`Proc_SEH` 在 `0x515560`（`FUNCTION CHUNK AT .text:00515560`），不是 closure 根 / 不是分量（旧体 switch 的 6 个块无它）。主机 SEH 如何把控制送到该 chunk、是否经过 `lift_table`/U 体，是既有 SEH 路径的 `<待核>`；U1 不改变它。boot-240 正常路径不触发；若要验证异常路径需要专门夹具/场景，本轮未做。
- U2 之后 font 回调走 `callGuestSync`（同步 `@lift_call_guest_sync`/`@lookup_entry`），`0x45EAC0` 必须是 kind=0 D 入口；U1 的生成日志是 U2 的硬前提（见 §7）。

---

## §5 split / 20 MiB 预算

### 5.1 静态估算口径（只读现成产物）

1. 从 `docs/03-emulator/v13/split8/logs/on-repro-gen.log` 取 234 个 fs/gs skip 根。
2. 读现成 ON split=8 产物 `.tmp/v13-wndproc/split8/on-repro/lift_aot.part*.ll`，解析每个函数定义体文本字节数：
   - 当前 skip 根只有旧体 `@lift_cc_<EA>`（大小 = `old`）；
   - 当前 807 个 specialized 根同时有 `@lift_old_<EA>`（旧体） + `@g_<EA>_s`（D 体） + `@g_<EA>`（thunk） + 新的 `@lift_cc_<EA>`（legacy wrapper）。定义“新增字节” = `size(g_<EA>_s)+size(g_<EA>)+size(lift_cc_<EA>)`，与 `size(lift_old_<EA>)` 比得比值（807 个样本）。
3. 用该比值分布外推 234 个根的旧体大小（脚本 `fsgs_size_est.mjs` / `fsgs_size_subset.mjs` / `fsgs_top.mjs`）。

样本比值（807 个现有 specialized）：平均 **2.787**，中位 **3.930**，p10 **1.991**，p80 **8.853**（`size(g_s+g+lift_cc_wrapper) / size(lift_old)`）。旧体总 8,174,928 B，新增总 22,782,914 B。

### 5.2 读数与估算

| 集合 | 当前旧体合计 | 按 avg 比值 2.787 估算新增（全树） | 按 median 3.930 估算新增（全树） |
|---|---:|---:|---:|
| 全部 234 个 fs/gs 根 | **8,140,124 B** | **22,686,526 B** | **31,990,687 B** |
| 静态无 x87/div 的 210 根（含 7 collapsed；函数级粗扫，更接近 X 的上界） | **5,107,336 B** | **14,234,145 B** | **20,071,830 B** |
| 其中 5 个最大的“无 x87/div”根 | 1,277,227 B | 3,559,632 B（≈3.56 MB） | 5,019,502 B（≈5.02 MB） |

- 8 份 part 的总剩余上界（按当前最大份计的保守下界）：基线 `8 × 629,792 = 5,038,336 B`；在途树 `8 × 510,494 = 4,083,952 B`（实际 8 份总容量余量略大，因为各份并非都到当前最大份）。
- 即使按最保守的 avg 比值且只算“无 x87/div 的 210 根”，新增全树 **14.2 MB > 5.04 MB 总余量**；理想均分后每份约 **+1.78 MB**（avg）/ **+2.51 MB**（median），基线 `max-part` 会从 20.34 MB 变成约 **22.1–22.9 MB**（在途树同量级），**超过 20,971,520 B**。
- 临界规模：总余量 / avg 比值 ≈ **1.81 MB 旧体**（median 口径 ≈ 1.28 MB 旧体）。只 5–8 个最大的无 x87/div 根（`0x492CB0` 322,265 B、`0x4BA890` 286,051 B、`0x415640` 266,894 B、`0x491880` 261,937 B、`0x45F6C0` 140,080 B、`0x4C3B80` 135,745 B…）就接近/超过这个量级；这些根里 `0x415640`/`0x491880` 还没有间接 call，较可能不因 S5 被拒。
- **结论**：U1 若只修 fs/gs、让 234 个根按现状全放行，**极可能顶穿 split=8 的 20 MiB 上界**；但实际 X（真正去掉 fs/gs 后还能通过 S5 / D-D canonical 等的数量）必须由 ON 生成实测，不能只凭静态比值当判据。估算的偏差来源：比值来自 807 个混合样本、可能不是 fs/gs 根的代表；D 体文本大小与旧体的比例会随 SEH 结构/块数变化；split 的 LPT 平衡还受 support 份与分桶顺序影响。

### 5.3 若超界：选项（**需要父级/用户裁决**，⛔ 不在 U1 代码里擅自改）

| 选项 | 改动 | 代价/风险 |
|---|---|---|
| 提高上界 | `src/gen/lift_gen.cpp:3865` 的 `kMaxPartBytes`（固定 20,971,520）；同步 `tests/cmake/lift_aot_split.cmake:21,157`（手工诊断脚本也写 20 MiB）与相关文档；`lift-aot-split-manifest` 会按新值判 | 削弱“20 MiB/份”既有硬闸；每份更大 ⇒ clang 单 TU 时间/内存上升（split=8 单段 clang 曾约 21.6 s，摘自 AGENTS/旧设计）；需要重新标定 |
| 增加 `LIFT_AOT_SPLIT`（如 8→16） | CMake option/当前 ON 配置；manifest 份数断言自动跟；不削弱 20 MiB 闸 | 默认形状从 split8 变 split16，属形状/治理变更（AGENTS §12.8 现口径默认 split8）；clang 份数翻倍，构建并行开销/支持份 header 增多；需要重验 `--verify-split`、构建时间与全部 part functions>0；**不是 U1 小改** |
| 结构性减重（不改 caps） | 例如对单 entry 的 D 分量裁掉冗余旧体（`lift_old_<EA>`）/ 不再为根保留 dead U body；或缩减 D 体文本 | 需证明旧体在 U→D / trampoline / resume 路径确实不可达；属于新的 D-ABI 结构优化，风险与工作量都比 U1 大；本轮不建议 |
| 只放行子集/加开关 | 例：只让 closure 的某些根走 fs/gs、或新 option | 违反“按 opcode 覆盖、不给 EA 开特判”的现有纪律；不建议 |

**不要**用“把 D root 全留 part0”或“跳过 `--verify-split`”绕过；`--verify-split` 的判据（Σfunctions/不交并集/每份 ≤ 20 MiB/sha/份数）是 §12.8 的守卫面。实现顺序上建议：先完成 U1 代码但**在 ON 生成实测前不提交**；若实测 max-part > 20,971,520，立即停在该点，带实测数字请父级/用户裁决（split=16 还是提 caps 或减重），裁决单独提交。**本设计不预设裁决结果。**

另：现成基线 `max-part=20,341,728` 与在途 `20,461,026` 都只差 0.5–0.6 MB；U1 即使只让极少几个大根 specialized 也可能超界，故这个裁决点很可能会被触发。

---

## §6 守卫 / 夹具

### 6.1 现成夹具情况

- **没有现成的 D-ABI fs/gs 夹具**。搜 `apps/emulator-lift/tests` 与 `tools/test`：`fs_base/gs_base` 只在运行期 X86/SEH/audio/winmm 测试里出现（`tests/audio.cpp`、`tests/winmm_context.cpp`、`tests/seh*.cpp`、`tests/loader.cpp`），**没有**生成器 D 体/`eaOf` 的 fs/gs 形状测试；`proto_dabi.cpp` 的 M45 四组也不涉及 fs/gs；`tools/make-rep-pe.mjs` 的合成 PE 也没有 fs/gs。
- 已有同风格纯源码形状测试可仿：`tools/test/dabi-jmp-handoff.test.mjs`（读 `lift_gen_emit.cpp`，断言 `emitTerminator` 的 D 体间接 jmp 分支、`protoDabiNeedsCpuReason` 不得含 `Op::Jmp` 等；`@env pure @kind gate`）。另有 `du-call.test.mjs` / `lift-ud-gate.test.mjs` / `root-proto-phi.test.mjs` 同属 DABI 形状守卫。
- 已有合成 PE 的 CTest 前缀例：`tests/proto_rep_lifted.cpp` + `tools/make-rep-pe.mjs` + `apps/emulator-lift/CMakeLists.txt:1573-1625`（`lift-proto-rep-lifted` / CTest `proto-rep-lifted`，链接 runtime，直接调生成的 `@g_401000`；缺 clang/node 时 SKIP 77）。

### 6.2 建议的最小守卫（推荐：1 个纯源码形状测试）

新增 `tools/test/dabi-fsgs.test.mjs`（首行 pragma，仿 `dabi-jmp-handoff.test.mjs`，不构建、不跑 exe）：

1. **D 体 fs/gs 形状**：在 `FnEmit::eaOf` 的 fs/gs 区块里断言：
   - 有 `dabi_` 分叉；
   - D 分叉先对 `%host` 做带 `kHostCtxCpuOff`/`offsetof(HostCtx,cpu)` 常量（或共享常量名）的 `getelementptr`，且**至少有一条 `load ptr`** 取 `HostCtx.cpu`，再对结果加 `kFsBase`/`kGsBase`（`x87l::`）做 GEP + `load i32`；
   - D 分叉里**不出现** `cpuGep(`（避免引用不存在的 `%cpu`）；
   - 不得出现把 `%host` 直接按 52/56 取址的形态（防“读到 `HostCtx.state.s.fs_base`”的静默错法）；
   - 加法仍为 `i32`（可断言 `bin("add", "i32", ea, b)` / `"add i32"` 文本）。
2. **gate 形状**：`protoDabiNeedsCpuReason` 函数体里**不得**再有 `fs:/gs: memory operand` / `seg_fs` / `seg_gs` 的拒绝；`dabiUnsupportedReason` 仍保留 `segment register access is out of scope`（段寄存器操作数）；
3. 可选：`unsupportedReasonOf` 的 `mem.size != 1/2/4` 门仍在（防有人为 fs/gs 放宽 8/16/32 字节）；`dabiUnsupportedReason` 仍检查 `RegClass::Seg`。
4. 如果采用共享常量方案，再断言 `x87_layout.h` / 新 header 含该常量，且 `lift_abi.cpp` 的 `static_assert` 引用它（或直接断言发射器用 `offsetof(HostCtx,cpu)`）；这保证布局变化时编译期红而不是静默。
5. 此测试会红的情形明确：删掉 `dabi_` 分支、改回 `cpuGep`、把 `%host+52` 当 fs_base、恢复 fs/gs gate、误删段寄存器门、把 272 写死无共享断言。它就是本单元“静默读错 base / 静默 skip 回来”的形状守卫。

**为何是它而不是新 CTest**：满足用户本轮“只建生成器/生成/产品 target、不建全量 test target”的限制（纯 node 测试无构建）；同时不需要新的 PE 语法工具/CMake target。

### 6.3 可选的强验证（本轮不建议默认加，需父级点头）

合成 PE + CTest（仿 `proto-rep-lifted`，例如 `tools/make-fsgs-pe.mjs` + `tests/proto_fsgs_lifted.cpp` + CMake target）：
- PE root `0x401000`：`mov eax, large fs:0` / `mov ecx, 0x12345678` / `mov large fs:0, ecx` / `ret`（第二个 root `0x401100=ret` 触发 closure）；可选再加 `mov eax, large gs:[0]` 或 `fs:[0x2000]` 测 gs/回绕。
- 测试：`lift_proto_host(&cpu)` 拿 `HostCtx* h`；把 `h->state.s.fs_base` 设为 **错误/陈旧值**（例如 `0`），把 `cpu.fs_base` 设为 **正确值**（例如 `0x00402000`），在 `mem[wrong]`/`mem[right]` 放不同值；调 `g_401000(h, mem, ret)`；断言读到的 EAX 来自 `right`、写只发生在 `right`（`mem[wrong]` 不变）、`h->state` 寄存器正确。这直接证明 D 体用的是 `HostCtx.cpu->fs_base` 而非 canonical/`%host+52`，也顺带验 D wrapper 的 40 B 边界不破坏 fs_base。
- 代价：新增一个合成 PE 工具 + 一个 test target/CTest（要构建该 target，并在缺 clang/node 时 SKIP）；与 §16“默认少加测试”及本轮“只建 generator/product target”约束有摩擦。建议作为**可选后续**；若父级同意加，必须同时跑它的 CTest 并检查 OFF 下不误伤。

### 6.4 mutation 条目

**默认不加。** 理由：① U1 的正确性面主要是“生成期形状 + `--verify-split` + boot-240/SAVE10 指纹”，`--verify-split`/clang/IR 编译对错形状是**响亮红**；② 新纯源码守卫本身是源码形状判据，且 U1 另有一条真实运行期路径（boot-240 的 16 次 font 回调会走 D 体 fs:0），不需要再用 mutation 证明“守卫会红”；③ AGENTS §5.3 / §16 明确默认不加，只有同时满足三问才加。若父级坚持要证明新守卫会红，只建议对**一处机制**（例如把 D 分叉改成 `%host+52`，或把 `HostCtx.cpu` 偏移/读取链改成直接 GEP）做 `--match` 单条验证，不要给每个常量配条目，也不要全量扫。**本设计不新增 mutation。**

---

## §7 验证命令计划（**不执行**；供实现阶段）

> 树：`E:\Projects\amayui-re-dev`（等 S4b/C2 落定、dev 干净后做；本节的代码改动只在实现阶段）。只构建 generator / 生成产物 / 产品 target；**⛔ `-j1`，⛔ 全量 test target，⛔ 全量 `ctest`/`pnpm test`**。boot-240/SAVE10 用私有 `--appdata`，不改 `saves/`；不 kill 进程；结束还原 **OFF/split=8**。

### 7.1 ON / split=8 配置与只建目标

```powershell
$root = 'E:\Projects\amayui-re-dev'
Set-Location "$root\apps\emulator-lift"
git -C $root status --short                  # 应只剩 U1 改动（+父级已落的 C2）；不要踩别人文件
node "$root\tools\experience.mjs" status     # 期望 INACTIVE；只读，不 kill

# 清掉旧形状产物，避免旧 part 混入
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.split.txt, .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re/.tmp/v13-wndproc/roots-1332.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" "-DLIFT_AOT_SPLIT=8"

# 只建生成器（代码改了先重编它）→ 生成 → 产品 target；不带 -j1，不建测试 target
cmake --build out --target emulator-lift-gen 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-gen-build.log"
cmake --build out --target emulator-lift-aot-generated 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-on-gen.log"
cmake --build out --target amayui-cli 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-on-cli.log"
```

（`roots-1332.txt` 在 main `.tmp/v13-wndproc/`；若实现时用的是 dev 的等价 1,332 行 closure/roots 文件，换成相应路径即可，但分母必须仍是 1,332。生成命令带 `--quiet`，所以不一定出现 `[shim-shell]` 行；`specialized/skipped` 与 skip 明细会出现。）

### 7.2 生成读数（必须看）

```powershell
$g = "$root\.tmp\v13-s4b\u1-on-gen.log"
rg -n "proto-dabi: specialized=|proto-dabi:   skip 0x45EAC0" $g
# 期望：specialized > 807（若 C2 先落则与 C2 基线比，至少 +1）；不再有 skip 0x45EAC0
rg -n "proto-dabi:   skip" $g | ForEach-Object {
  if ($_ -match 'S5: call site') {'S5'} elseif ($_ -match 'fs:/gs') {'fsgs'}
  elseif ($_ -match 'x87') {'x87'} elseif ($_ -match 'div/idiv') {'div'}
  elseif ($_ -match 'D-D canonical') {'canonical'} elseif ($_ -match 'atomic') {'atomic'}
  else {'other'} } | Group-Object | Sort-Object Name
# 期望：fsgs 从 234 下降（应大幅下降/清零；实际 X = 807→new specialized 增量，必须读）；x87/div/atomic 等不应无故增加
rg -n "le_hit_45EAC0|4582080, label %le_hit_45EAC0" .\out\aot\lift_aot.part*.ll
# 期望：0x45EAC0 进入 @lookup_entry（D 入口）；decimal 4582080 = 0x45EAC0
```

- 统计口径：`specialized/skipped of 1332` 的分母不变；新增 specialized 数 = X。若日志点名 `0x45EAC0` 仍有第二个拒因，先读原因（S5 call site / D-D canonical / x87 等），不要放宽判据。
- 若 X 很小或 0：先检查 `protoDabiNeedsCpuReason` 是否真删、`eaOf` D 分叉是否生成（可看 `out/aot/lift_aot.part*.ll` 的 `getelementptr i8, ptr %host, i64 272` 形态）；不要把“fsgs=0”当“都 specialized”——其它 skip 类别会重排。

### 7.3 split 20 MiB（**裁决点**）

```powershell
.\out\emulator-lift-gen.exe --verify-split .\out\aot --split 8
Get-Content .\out\aot\lift_aot.split.txt -Tail 1
# 期望：lift-gen --verify-split: OK (...; sum-functions=8331; max-part=<new> B) 且 new <= 20971520
# 若 max-part > 20971520：停止提交，带实际 max-part、new specialized/skipped、X 与 skip 直方图
# 请父级/用户裁决（§5.3）；不要擅自改 kMaxPartBytes / LIFT_AOT_SPLIT
```

同一个判据也可跑具名 CTest（生成器 binary 已在，无需编测试 target）：
```powershell
ctest --test-dir out -R '^(lift-aot-split-manifest|lift-aot-ir-target-attrs|lift-gen-host-hook)$' --output-on-failure
```
（这三个是生成器/形状面；`lift-aot-split-manifest` 就是 `--verify-split`。）

### 7.4 纯测试

- 若按 §6.2 加了 `tools/test/dabi-fsgs.test.mjs`：`node --test tools/test/dabi-fsgs.test.mjs`（期望 pass；它是对源码文本的纯测试，不需构建）。
- 若父级决定加合成 PE CTest（§6.3，本轮默认不做）：需要额外构建该 test target 再跑其 CTest；这超出“只建 generator/生成/产品 target”的本轮约束，须先裁决。
- 不跑全量 `pnpm test` / `pnpm verify` / 全量 `ctest` / mutation（除非父级另派）。

### 7.5 boot-240（ON / split=8）

```powershell
$appdata = "$root\.tmp\v13-s4b\u1-boot240\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $appdata | Out-Null
$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-boot240.log"
"run_exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$blog = "$root\.tmp\v13-s4b\u1-boot240.log"
rg -n "^stop      : stopped @ eip=00498AE4|^frames    : 240|^region    : arena in_use=108595152 peak=108595152 surfaces=21|^table     : .*misses=0|^proto-dabi: .*sync-call=|shim-shell-esp-bad|\[sync-call\]" $blog
```

- 指纹：`exit 0`、stop `00498AE4`、frames 240、arena `108595152/108595152/21`、`misses=0`、`shim-shell-esp-bad=0`；不出现新的 `[sync-call] ⛔ ...`。
- U1（未做 U2）时字体回调仍走旧 `GuestCallStack` 路径；`sync-call` 的**具体数字按已有 C2/WndProc 路由读**（不要断言为全局 0），但 font 相关回调不会因为 U1 就自动变为同步；`0x45EAC0` 的 16 次调用会执行 D 体 fs:0（见 §4.5）。若 boot 在字体回调附近崩，优先查 D fs/gs lowering（是否读错 `%host+52`、或 `h.cpu` 指针是否有效），不要先归因到别的子系统。

### 7.6 SAVE10（指纹，不作 A/B）

```powershell
$appdata = "$root\.tmp\v13-s4b\u1-save10\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
$save = "$appdata\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Force $save | Out-Null
Copy-Item "$root\saves\SAVE*.DAT", "$root\saves\SAVE*.STH", "$root\saves\SAVE.DAT", "$root\saves\RT.DAT" -Destination $save -ErrorAction SilentlyContinue
$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --time-limit 120 --log-level info `
  --plugin scripts/plugins/routes/scenario-save10-field.ts `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-save10.log"
"run_exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue
rg -n "scenario-save10|^proto-dabi: .*sync-call=|\[sync-call\]|^stop      :|sync-call-stop" "$root\.tmp\v13-s4b\u1-save10.log"
```

- 只作指纹：`stop`/插件退出/`sync-call-stop=0` 及既有路由指纹不变；不把 `sync-call` 具体数或墙钟当判据。若 U1 解锁了其它 D 根，SAVE10 也可能走到它们的 D 体；若出现新停点/崩溃，先看是否新增 specialized 根的 fs/gs 或第二拒因。

### 7.7 收尾还原 OFF / split=8（dev）

```powershell
Set-Location "$root\apps\emulator-lift"
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.split.txt, .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue
cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" "-DLIFT_AOT_PROTO_DABI_FILE=" "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" "-DLIFT_AOT_SPLIT=8"
cmake --build out --target amayui-cli 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-s4b\u1-off-restore.log"
rg -n "^LIFT_AOT_PROTO_DABI|^LIFT_AOT_SPLIT" .\out\CMakeCache.txt
# 期望：_DABI 空 / _FILE 空 / _SKIP=OFF / _SPLIT=8
```

- 不删/改别人的 `out` / `out-user`；收尾后 dev `out` 是 OFF/split=8；生成的 ON 产物只留在本次 `.tmp` 下的日志/证据里（或按父级要求保留）。

---

## §8 风险 / `<待核>`

1. **20 MiB / split 预算（最高优先）**：§5 的静态估算显示很可能超界；必须由 ON 生成 + `--verify-split` 实测。若超界，提升 caps / `LIFT_AOT_SPLIT` / 结构减重都需父级/用户裁决；⛔ 不改 `kMaxPartBytes` 或 split 数来“让绿”。当前的 `max-part` 基线也可能因为在途 C2 变成 20,461,026 B（余量 510,494 B）——实现前重读。
2. **布局漂移 / 同偏移陷阱**：`HostCtx.cpu` 的 +272 目前没有被发射器共享（只有 `guest_state.h:111` 的局部 static_assert）；直接写 272 会漂。`HostCtx+52` 恰好与 `X86.fs_base` 的 +52 数值相同但语义是陈旧的 `HostCtx.state.s.fs_base`；必须两级取址。用 `offsetof(HostCtx,cpu)` 或共享常量 + `static_assert`；§6.2 守卫应钉死“不得用 `%host+52`”。`kFsBase/kGsBase` 已有共享常量 + `lift_abi.cpp:84-87` 断言。
3. **`%host` / `HostCtx.cpu` 的生命周期与同线程多 X86**：`%host` 是 thread_local host 地址，稳定；每次 wrapper 入口 `lift_proto_host` 刷新 `h.cpu`；`callGuestSync` 也把 `h.cpu = &cpu`。主线程/feeder/winmm 各自线程、各自 X86；SEH unwinding 不改 fs_base。但若未来有“同线程重入另一个 X86”的路径，`g_proto_host.cpu` 会被覆盖，外层 D body 后续 fs/gs 会读新 X86。既有系统已依赖同一不变量（其它 helper 都 `assert(h.cpu)`），非 U1 新增，但要在 review 中登记/确认。
4. **段基址时机**：D 体内不做缓存（每次 fs/gs 现读 `h.cpu`），因此 host 在边界改 base 能看到；但 `eaOf` 在一条 insn 内读一次 base 后，若 `storeMemAt` 的 `note_write` ON 触发 `syncBeforeHostCall`（默认 OFF）也不改 base。⛔ 不要把 base load 提升到 entry/跨宿主调用缓存（目前 LLVM 看到的形状是安全的；以后若给 helper 加 `readnone` 等属性要重审）。
5. **`0x45EAC0` 的 SEH 异常路径**：正常返回路径（boot-240 的 16 次 font 回调，U1 后走 D 体）可验证；handler `0x515560` 是 `FUNCTION CHUNK`，非根/非分量，异常时主机 SEH 如何送达属既有 `<待核>`。U1 不改变；若要求异常路径等价，需要专门夹具/场景。
6. **X 的实际值**：静态函数级粗扫给出“无 x87/div 的 210 根”（严格上界仍为 234；interior 根可能把不可达块的 x87/div 误计；S5 call site 35 个间接 call 根只是潜在，未判槽；D-D canonical 无法静态判；7 collapsed 根未反汇编）。实际 `specialized` 增量、`0x45EAC0` 是否通过、skip 直方图如何重排必须 ON 生成读。
7. **7 个 collapsed 根**：它们是 closure 根且 fs:0；其中 `0x505240` 旧体 IR 里还调 `lift_old_5051B0` / `lift_old_5051F0`，选中后可能遇到 D→U / 循环 / S5 形状；`<待核>`。U1 可能让它们 specialized，也可能被后续门拒。
8. **非闭包 D 原型**：删 fs/gs gate 会同时放行 `closure=false` 的单函数 D 原型的 fs/gs；它同样有 `%host` 和 `lift_proto_host`，形状应成立；但现有 P2a/P2b 夹具/文档可能隐含“fs/gs 被拒”的预期，需查/更新 `<待核>`。若父级要求只对 closure 放开，需要显式条件并同步文案（本设计建议统一删除，避免两套语义）。
9. **`Op::Lea` 与 fs/gs**：`eaOf` 被 LEA 共用，U 体现状会把段基址计入；本批 234 根没有 fs/gs 的 LEA，U1 不改变 U 体；若未来出现，需确认 LEA 的段覆盖语义（x86 LEA 忽略段前缀）是否与 `X86::eaOf` 的真源一致——属既有口径，不是 U1 引入。本设计未动。
10. **`HostCtx.cpu` 为空**：生成的标准入口由 wrapper `@lift_proto_host` 设定；测试若直接调 `@g_<EA>_s` 必须自己先 `lift_proto_host(&cpu)`（现有 `tests/proto_rep_lifted.cpp` 就是）。直接读 `%host+272` 得到空指针会崩；与其它 D helper 的 `assert(h.cpu)` 同一前置条件，但新增的裸 load 没有 assert——建议在测试/文档明确，或若选 B 由 helper 内 assert 兜底（另一个不选 B 的细风险）。
11. **C2/WndProc 同文件冲突**：dev 当前有另一个 agent 的 `lift_gen_emit.cpp` 修改（`emitProtoCall` 5800 附近）与 `lift_iat.h`/`user32_window.cpp`/`sync_call.cpp`；U1 改动在 `eaOf` / `protoDabiNeedsCpuReason`，hunk 不重叠，但同文件并行违反 §14。等 C2 提交/清干净后再做；U1 的基线（807/525、20.34 MB）必须换成 C2 后的读数。
12. **隐藏的 fs/gs 站点**：对 234 根只按“首个 fs/gs 拒因的根”扫了函数体；如果某根因先命中 fs/gs 而被截断，我们看的是整个函数；若 component 还包含别的 chunk/块（未在函数体内）则可能漏计。本批 `.lst` 的函数块与旧体 switch 对照显示 `0x45EAC0` 的 handler 不在 component；其它根未逐个核对（`<待核>`）。
13. **测试影响面**：若新增纯 `dabi-fsgs.test.mjs`，它是 `@env pure @kind gate`，进 `pnpm test`（contract）默认档；需遵守首行 pragma 与 mutation 不加的口径。若新增合成 PE CTest，需改 `CMakeLists.txt`，并注意 §12.4 的 CTest 档位（顶层无条件 ⇒ pure）与缺 clang/node 的 SKIP 77 口径；本轮默认不新增。

---

## 附：本分析用过的只读命令/钩子（证据索引）

- 读 skip 根集：`rg -c "fs:/gs: memory operand" docs/03-emulator/v13/split8/logs/on-repro-gen.log` ⇒ 234；`rg -n "skip 0x45EAC0" ...` ⇒ 行 132。
- 基线：`rg -n "specialized=|proto-dabi:   skip" docs/03-emulator/v13/split8/logs/on-repro-gen.log`；`Get-Content docs/03-emulator/v13/split8/logs/on-repro-verify-split.log`。
- 代码：`src/gen/lift_gen_emit.cpp` 的 `eaOf` `:4447-4468`、`cpuGep` `:8802-8805`、`protoDabiNeedsCpuReason` `:11141-11193`、`dabiUnsupportedReason` `:2362-2394`、`emitProtoBody` `:11085/11253-11268`、`loadReg` `:2912-2958`、`emitProtoCallGuest` `:5968+`、`uCallCallee` `:4624-4640`。
- 布局：`src/aot/guest_state.h:25-28,66,102-111`；`src/core/x87_layout.h:50-51`；`src/aot/lift_abi.cpp:84-87,1254-1259,1035-1047,1615-1616`；`src/core/x86.cpp:69-75`。
- 语料：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` 的 `0x45EAC0` 函数 149006-149112；`0x515560` chunk 394100 起；`aot/closure.txt` 的 5 个 call-target 行。
- 现成产物：`.tmp/v13-wndproc/split8/on-repro/lift_aot.part*.ll`（807 specialized / 234 skip 根旧体；用于 §5 的字节估算）；`.tmp/v13-s4b/impl/on-gen.log` / `on-verify-split.log`（在途树读数，不是基线）。
