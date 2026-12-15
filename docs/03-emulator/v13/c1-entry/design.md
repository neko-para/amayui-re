# v13 Route C · C1 目标入口模型（只读设计）

> 状态（2026-12-16 入库）：只读设计；独立复审 GO-with-fixes（见 `design-review.md`）。C1a 诊断已完成（`415773cf`，读数见 `c1a.md`；N0=76 / promotion 不动点 83）；**C1b 尚未实现**，待 promotion（外部可达非 root entry 是否提升为组件 root）用户裁决（`REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH`）与 C2 覆盖。父级已确认 4 个 U 例外按当前 4 组件 / 168 entry 保留（soft-root 拆分为后续）。

- 日期：2026-12-16（Asia/Shanghai）
- 基线：main `E:\Projects\amayui-re` / dev `E:\Projects\amayui-re-dev`，两者 clean，HEAD `442cf24532c85bcff0e8fac2bd82d8b15fff4f9a`；dev `out` 为 OFF / split=8。
- 性质：只读设计；未改产品代码 / docs / requirements / corpus / saves；未构建；未跑测试 / 生成器；未 commit。唯一写盘 = 本文件。
- 本文是 C1（入口模型）设计，不是实现。T0 探针（提交 `694ddcc4`）的读数作为输入；不改 `aot/closure.txt`。

---

## 结论 / 推荐入口模型

**一句话推荐**：所有生成分量（除 4 个显式 U 例外）发**单入口 root D 体**，host 派发表只保留「D 分量 root」与「4 个 U 例外组件的 entries」；host 侧用新的统一 D 边界入口 `@lift_d_<root>(ptr cpu, ptr mem, i32 ea) -> i32` 取代 `lift_cc_<root>` 旧 wrapper；D 分量的非 root entry 从派发表删掉，变成 D 体内的本地标签（本地 call 返回 / 跳表 case / fall-through），不再接受宿主查表进入；**仍被外部进入的 D 非 root entry 必须先提升为组件 root（或做 S4 折叠），否则目标形状不闭合**。

范围（按已批准 scope，不重新裁决）：

- D 是正常组件的唯一 ABI；**四个显式 U 例外**保留：`0x41389A`、`0x513B90`（U-seh），`0x4BA6B0`、`0x4BA890`（U-hook / host-hook entry）。
- entry 缩表在范围内；soft-root folding 延后，接受当前 **8,331 分量 / 1,332 closure roots / 6,999 非 closure-root 分量**作为目标单元形状；不在本设计里设计 function-only S4。
- 保留诊断脚手架（`kind` / miss 响亮停、点名 EA、`sync_not_dabi` 风格）；正常组件不再有运行时 ABI 选择分支。
- 不加临时兼容 / 选择 workaround；不改 `aot/closure.txt`；不加额外 D entry 机制；不做多入口 D 体。
- 用户三行裁决：剩余回调 EA 会随「全分量 D」自然成为 D entry；**不加回调专用 root / 选择清单**。

> ⚠ 必须在结论里先点出的不兼容：**「8,331 个分量、每个 D 分量只有 root 一个入口」与「D 非 root entry 仍可能被外部进入」二者不能同时成立**。当前有静态跨分量非 root 目标（当前 ON 的 1,003 个 D root 下 `candidates-uref=225`；全分量口径 `<待核>`），还有动态目标 / SEH 落点等路径。做法只能是：(a) 把这些外部目标提升为组件 root（分量数会 >8,331，但不改 closure.txt、仍每分量单入口 D 体）；(b) 做 S4 折叠（已延后）；(c) 保留某种非 root D 进入机制（被批准 scope 禁止）。**推荐 (a)，并把 N 的精确值作为 C1a 的测量项**。若父级坚持「严格 8,331 分量」，则入口缩表在 Route C 下不能完全闭合（只能保留一部分派发表行，或重新打开 S4）。

---

## 已核事实

### A. T0 读数（已入库，不重复测量）

来源：`docs/03-emulator/v13/cb-target/t0.md`；原始日志 `.tmp/v13-t0/`。

- 全分量探针：`eligible=6,839 skipped=1,492 of 8,331`（`t0.md:14`、`:163-165`）。
- closure-root vs 非 closure-root：closure-root 1,332（1,012 eligible / 320 skipped）；非 closure-root 6,999（5,827 eligible / 1,172 skipped）（`t0.md:15`、`:165`）。
- entry 形状：**34,161 dispatch entries / 25,830 non-root entries / 5,311 multi-entry components / max 242 entries（root `0x004B0833`）**（`t0.md:16`、`:280-287`）。
- 当前 1,332 根选择下 `proto-dabi: specialized=1003 skipped=329`（sanity control，`t0.md:13`、`:130`）。
- 已知 51 个回调 EA（2 已 D + 49 剩余）：剩余 **33 eligible / 16 skipped**，16 个全是 S5 call-site skip（`t0.md:17`、`:200-262`）。
- 4 个 U 例外：`0x41389A`（5 entry）、`0x513B90`（3 entry）在探针里 D-eligible；`0x4BA6B0`（17 entry）、`0x4BA890`（143 entry）因 host-hook gate skip（`t0.md:18`、`:264-273`）。
- 选择依赖：全分量选择使 11 个 closure-root 行翻转（10 skip→eligible，1 eligible→skip `0x45EC60`；`t0.md:191-198`）。因此全分量直方图是**当前 soft-root/分量模型下的上界**，不能与 1,332 根控制组直接比（`t0.md:191-198`、`:302-311`）。
- 软根：`lift-gen --check` 报 `soft-roots=7132(call=2579 store-imm=454 data-ptr=2856 jmptab=665 jmptab-item=578)`（`t0.md:105`）；但按 pin 只有 6,999 个非 closure-root **分量**（8,331 − 1,332）；7,132 是软根 **报告**，不是非 root 分量数（设计复审 `cb-target/design-review.md:134-137` 已更正）。

### B. 当前 shape / 产物读数（只读）

- dev 当前 OFF/split=8 的 `out/aot/lift_pin.h:11-14`：`ROOTS 1332 / ENTRIES 34161 / FUNCTIONS 8331`；dev `out` 即当前 OFF 形状。
- 当前 ON shape 的只读表 `.tmp/v13-s4b/on-repro/lift_table.inc` 与当前 pin 一致：逐行计数 34,161 行 `LIFT_AOT_ENTRY`、8,331 个唯一 `lift_cc_<root>` 符号；non-root 25,830；multi-entry 5,311；max 242（root `0x004B0833`）。本轮只读脚本另数出：4 个 U 例外组件合计 **168 行**（其中 164 个 non-root entry，4 个 root）。这些都是从当前表逐行统计，不是 T0 之外的产品改动。
- 当前 ON 生成日志（1,332 roots / 1,003 D roots）`docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log:471-472`：
  - `proto-dabi-handoff-sites: hook=0 dyn=396 resume-d2d=0 resume-shell=0 resume-du=0 cycle-keep=0 other=0 total=396`
  - `proto-dabi-tail: candidates-droot=16 ... candidates-uref=225 (jcc=93 inline=132) transferred-uref=225 ...`
  - 即当前 D 体里已有 **225 个静态跨分量 transfer 的目标是非 root entry**（uref）。这是当前 D 选择（1,003 根）口径，不是全分量口径。
- 当前 ON 的 D 分量仍有 U 旧体：`has_old_body_ = dabi_ && dabi_closure_`（`src/gen/lift_gen_emit.cpp:2154-2157`；`emitProtoWrapper` 对非 root 走 `pd_old → @lift_old_<root>` `:10957-10964`；旧体发射 `:11830-11855`）。

### C. 当前代码机制事实（file:line）

- **分量与 entries**：
  - `partitionComponents()`：`root_set = roots ∪ softRoots ∪ promoted`（`src/gen/lift_gen.cpp:2507-2513`）；每个 root 建一个 `GenComponent`，`comp.entries` 先放 root（`:2521-2524`）；`call_ret` 边把返回 EA 放进属主分量的 entries（`:2555-2561`）；`promoted` 的 root 也是 root（`:2512`、`:2601-2647`）。
  - D21 jump-table：分区收敛后 `addJumpTableEntries()` 把跳表 dword 指向的已发射块首加入属主 `components[owner].entries`（`:2416-2459`，调用 `:2609`）。
  - `foldJumpTableCaseRoots()` 把 `SoftKind::JumpTableItem` 的分量并回 site owner（`:2765-2796`）；被并分量的 entries 也并入 owner（`:2754-2758`）⇒ 这类原 root 变成非 root entry。
  - `dispatch_entries = all_entries ∪ jump_table.added`（`:2693-2699`）；`writeAotTable` 一行 = 一个 `comp.entries` EA（`:3487-3521`）。**entry 不是 block**：blocks 74,664（`t0.md:105`），entries 34,161。
  - 入口 EA 的语义：call 返回地址由 Explorer 加进 entries（`lift_gen.cpp:1408-1428`）；`jmp/jcc` 目标只是 leader，不自动成 entry（`:1430-1447`）；根 / 软根进入 entries（`:1336-1343`、`:1827`、`:1753`）。
- **派发表与 host 调用**：
  - `lift_table.inc` 两个宏展开：声明 `extern "C" std::uint32_t name(void*, std::uint8_t*, std::uint32_t)` 与 `{ea, &name}` 表（`src/aot/aot_dispatch.cpp:52-70`）；运行时摊成开放寻址哈希 `EA → LiftFn`（`:30-150`、`:301-351`）。
  - `LiftFn` = `uint32_t (*)(void* cpu, uint8_t* mem, uint32_t ea)`（`src/aot/lift_abi.h:420`）。
  - 主循环：`lookup(ea,...)` → `next = fn(&cpu_, mem_.host(0), ea)`（`src/aot/aot_run.cpp:1170`、`:1209`）；`next == kLiftHalt` 停机，否则 `ea = next` 再派发（`:1213-1229`）。winmm 第二上下文同形（`src/aot/aot_winmm.cpp:251-265`）；audio feeder 用 `lookupUncounted` 后调 fn（`src/aot/aot_feeder.cpp:75-88`）。host 没有额外的寄存器实参：cpu 现场和 guest 栈都已放在 `X86` / mem 里，wrapper 自己读 ESP、算 `%ret_ea`。
  - 初始返回地址哨兵 = `0xFFFFFFFF`，写在栈顶（`src/aot/aot_host.cpp:310-317`）。所以 host 顶层 `ret` 返回哨兵会走现有 host miss 路径（`aot_run.cpp:1179-1181`）；C1 不改变这个约定。
- **符号与形状**：
  - `@lookup_entry` 只对 `ir_target_.proto_dabi_eas` 里的 selected root 发 switch；命中 `{kind 0, ptr @g_<ea>}`，miss `{-1, null}`（`lift_gen_emit.cpp:10370-10385`）。`%LiftEntry = { i32, ptr }`（`:10337`）。
  - `@lift_enter`：`lookup_entry` + `switch i32 %kind`（0 → call fn；1 → `lift_entry_miss(kind=1)`；其它 → `lift_entry_miss(kind=2)`）（`:10388-10409`）。wrapper 调它（`:10992`）。
  - `@g_<root>_s(host, mem, ret_ea, %g_<root>_in) -> %g_<root>_out`：live-in/out specialized D body（`:11112`）；`%g_in/_out` 类型为 9×i32 + 2×i32 status/detail（`:10340-10346`；`%g_in` 9 槽，`%g_out` status/detail+9 槽）。
  - `@g_<root>(host, mem, ret_ea) -> %GuestRet`：generic thunk，canonical → live-in 装载、调 specialized、status 0 时 live-out → canonical 写回（`:10882-10945`）。
  - `lift_cc_<root>` 有两种实例：D 分量的 **旧 ABI wrapper**（`define i32 @lift_cc_<root>(ptr %cpu, ptr %mem, i32 %ea)`；root 走 `pd_go`，非 root 走 `pd_old → @lift_old_<root>`）（`:10947-11082`）；U 分量的 U 体本身（`switch i32 %ea` over `comp.entries`，`:11315-11343`）。wrapper 的 `pd_go` 做：`@lift_proto_host` + cpu 9 槽→HostCtx canonical（`:10972-10981`）、从 `[mem + cpu.esp]` 读 `%ret_ea`（`:10982-10991`）、`@lift_enter`（`:10992`）、按 status 分类：HANDOFF 返 detail、BAIL 写回并返 `status & 0x7fffffff`、status 0 返 canonical.eip、其它返 `-2`（`:10997-11080`）。
  - `@lift_old_<root>`：闭包档 D 分量的 U 旧体，`old_body=true`，内部仍是 U 体 switch（`:11842-11854`；`old_body` 构造判据 `:2131`、`:2157`）。
  - `@g_*_in/out` 与 canonical：specialized body 正常入口不做 canonical load；thunk 做；D→D 直呼在调用点把当前 SSA 9 槽塞进 `%g_in`、callee 返回 `%g_out`（`:5612-5622`）；wrapper 在 host 边界做全 9 槽 cpu↔canonical（`:10974-11080`）；D body 的 `ret` 由 `dabiCommitAndReturn` 按 `target == %ret_ea` 写 status 0 / BAIL|target，并写 canonical（`:10789-10879`；`:10804-10822`）。9 槽 = EAX/ECX/EDX/EBX/ESP/EBP/ESI/EDI/EFLAGS；eip 是 canonical 的第 10 字（偏移 36）。
- **当前四种调用/进入路径**：
  - **D→D**：静态 call 目标在 `proto_dabi_eas` ⇒ 直呼 `@g_<target>_s`，压 guest 返回地址，把返回地址作为 `%ret_ea` 透传；status 0 时本地 `br bb_<ret>`（`lift_gen_emit.cpp:5594-5686`，特别是 `:5612-5666`）。注意当前 **只判 status==0**，没有在调用点做 BAIL|resume 匹配；非零 status 直接返回 caller（`:5667-5685`）。
  - **D→U**：静态 call 目标不是 D root 但可派发 ⇒ `syncBeforeHostCall()` → `call %GuestOut @lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea)`（`:5786-5809`、`:5993-6049`）；helper 调 `fn(cpu, mem, target)`，返回 `next != ret_ea` 就算 `kProtoHandoff`（`src/aot/lift_abi.cpp:1220-1238`）。目标可能是 U 分量的 U 体（`lift_cc_<owner>` 就是 U 体），也可能是 D 分量的非 root entry（`lift_cc_<owner>` wrapper 的 `pd_old` → `@lift_old_<owner>`）。动态 call（目标运行期）走 HANDOFF（`:5831-5866`）。
  - **U→D**：U 体静态 call/tail call 到 D root 时 `uCallCallee()` 故意改道到 `@lift_old_<root>`，并 fail() 若仍是 `lift_cc_`（`:4644-4663`）；即当前 U 体不直接进 D 体，而是执行 D root 的 U 旧体。U→D 的动态 call 走 C++ `@lift_dyn` → 派发表 → `lift_cc_<root>` wrapper：目标为 D root 时走 `pd_go` 进 D 体，目标为 D 非 root entry 时走 `pd_old` 进 U 旧体（`src/aot/lift_abi.h:202`、`lift_abi.cpp:783-846`）。目标态要删旧体，因此 U→D 必须改走新的 D 边界入口（root 目标；非 root 动态目标按 miss 响亮停）。
  - **Host→guest**：host 查表 → `lift_cc_<root>` wrapper；root entry 走 `lift_enter` → `@lookup_entry` → `@g_<root>` thunk；非 root entry 走 `@lift_old_<root>`。这正是目前多 entry 分量靠 U 旧体承接的路。
- **4 个 U 例外今天怎么到**：
  - `0x4BA6B0` / `0x4BA890`：当前是 closure root 但 D skip 原因是 `host hook entry (@lift_host_hook)`（`t0.md:270-271`；skip 判据 `lift_gen_emit.cpp:11280-11283`、`:2380`；`lift_gen.cpp:4266`）；它们的 U 体在固定块 `0x4BA718` / `0x4BAA33` 入口注入 `call void @lift_host_hook(i32 id, ptr %cpu)`（`lift_gen_emit.cpp:3655-3664`；hook 表 `src/core/aot_hook_ea.h:26-34`；结构表 `lift_gen.cpp:5268-5293`）。host hook EA 本身不是 root，而是这两个 U 分量的非 root entry（表里 17/143 entries 包含它们）。
  - `0x41389A` / `0x513B90`：不是 closure root（`t0.md:268-269` `closure-root=no`），由 D26 imm32 软根发现并成为分量根；当前是 U 体（未被 `proto_dabi_eas` 选中），派发表里各 entry 都映射到它们的 `lift_cc_<root>` U 体。SEH 状态机通过 `cpu.eip` / `SehStep::Transfer` / `CallHandler` 把控制落到这些 EA（`src/core/seh.cpp:441-551`、`:409-434`；`src/aot/aot_run.cpp:320-345`、`src/aot/aot_winmm.cpp:136-160`），再由宿主派发。
- **目标/需求引用**：
  - 目标单 `REQ-01M9TJXABC4XETHZWK6X9H229J:11-17`：无 U-ABI 体 / 无旧 wrapper / 无 kind / 唯一 ABI / 清除 `shimShellMigrated` / `--proto-dabi*`；`:37-39` 收口判据；`:54-58` 后裁：保留 `@lookup_entry.kind` 入口判据、`lift_entry_miss`、`lift_proto_sync_not_dabi` 等诊断。
  - 用户回调裁决：`REQ-01M9TFPYF0ES3MT2QVAFP43GHA:9`；回调 EA 全部是分量根（设计 `cb-target/design.md:56-65`、`:83-87`）。
  - ABI 设计 `docs/03-emulator/aot-function-abi-design.md:2182-2214`：旧目标形状 4 个 U 函数 / 10 entry；`:2044-2054`、`:2662`：**≤5,506 entry**（5,496 IDA 函数 + 2 host hooks + 2 SEH roots + 6 SEH 内部 entry）。这是 **function-only/IDA 函数边界**口径，且要求把当前 4 个混合 U 分量（168 entry）切成 4 个 U 函数 / 10 entry（`:2198-2201`）。**它不直接适用于当前 8,331 分量模型**（见下）。

### D. 当前 entry 的 origin（可由代码结构确定；精确计数 `<待核>`）

`comp.entries` 只有四个来源（代码见上）：

1. **root**：closure roots + soft roots（call/store-imm/data-ptr/jmptab）+ promoted + fold 前的 JumpTableItem 分量 root（fold 后并入 owner 变 non-root）。合计 = 分量数 8,331（当前 shape）。4 个 U 例外 root 是其中 4 个 ⇒ D root **8,327**。
2. **call return**：Explorer 对每条 call 的返回地址加入 entries；`partitionComponents` 将其加入属主 `comp.entries`，若返回地址本身就是 root 则不加入。
3. **D21 jump-table**：`addJumpTableEntries` 在分区收敛后加入的已发射块首（不在原 entry 集的）。
4. **folded jump-table item**：`foldJumpTableCaseRoots` 把 `SoftKind::JumpTableItem` 分量的 entries 并进 owner，成为非 root entry。

当前表统计：非 root 25,830（其中 U 例外 164 ⇒ D 非 root **25,666**）。这 25,666 里 call-return / D21 / folded-item 各多少、以及其中多少是外部可进入目标，T0 没测（T0 只报 total / non-root / multi / max；`t0.md:280-287`）。**精确 origin 直方图 = C1a 第一项测量**（<待核>）。

---

## 目标模型

### 1. Host D 边界入口（取代 `lift_cc_<root>`）

推荐 new symbol：`@lift_d_<root>(ptr %cpu, ptr %mem, i32 %ea) -> i32`（`LiftFn` 兼容；名字故意与 `lift_cc_` 区分，便于目标守护用 `rg` 证明旧 wrapper 消失）。

**契约**（target shape）：

```text
define i32 @lift_d_<root>(ptr %cpu, ptr %mem, i32 %ea) {
entry:
  ; 1) %ea 必须 == root（table 只给 D root 一行；不等于 root = 生成器/表错误 ⇒ trap/响亮停，不是 ABI 选择）
  ; 2) %host = @lift_proto_host(%cpu)             ; 已有 helper：设 thread-local HostCtx.cpu，返回 HostCtx*
  ; 3) 9 槽 cpu -> HostCtx canonical（同现 wrapper :10974-10981）；eip 不同步（同现 wrapper）
  ; 4) %ret_ea = load i32, [%mem + %cpu.esp]      ; 同现 wrapper :10982-10991
  ; 5) %r = call %GuestRet @g_<root>(%host, %mem, %ret_ea)  ; 直接调 generic D thunk，不经 lookup / lift_enter
  ; 6) 按 %GuestRet.status 做与现 wrapper pd_* 完全相同的映射：
  ;      status 0          -> canonical(9 槽+eip) -> cpu；return canonical.eip
  ;      status 0x40000000 -> 写回；return detail
  ;      status < 0 (BAIL) -> 写回；return detail & 0x7fffffff
  ;      其它 / 停机      -> 写回；return -2 (kLiftHalt)
}
```

- **为什么这是最小且 target-consistent**：
  - `LiftFn` 签名、`aot_dispatch.cpp` / `aot_run.cpp` / `aot_winmm.cpp` / `aot_feeder.cpp` 都不需要改参数或返回约定；只把派发表里的符号从 `lift_cc_<root>` 换成本符号。host 仍用 `next EA` 驱动循环。
  - 唯一新增的是「host 边界适配器」；它**不接受非 root 的 `%ea`**，不是额外的 D entry 机制，不产生多入口 D 体。D 体本身仍只由 `@g_<root>_s` / `@g_<root>` 从 root 进入。
  - 移除 wrapper 里的 `pd_old` / `@lift_enter` / `@lookup_entry` / kind switch 后，正常 D 根派发不再有运行时 ABI 判定；剩下的 9 槽同步 / `%ret_ea` / status 映射是当前 canonical 模型的必要边界（不改 canonical 模型）。
  - `%g_in/_out`、`%ret_ea`、9 槽语义完全沿用现 D 模型：D 体内部只处理 live-in/out 与 `%ret_ea`；host 边界才做 canonical 9 槽；`%ret_ea` 在 host 入口由 `[mem + cpu.esp]` 给出，D 体内由 `dabiCommitAndReturn` 比较；ESP 语义不变（guest ret 弹栈由 D 体做，host 入口不改）。
  - `@lookup_entry` 仍保留，但不再是 host root 派发的必经路径；它只服务动态 call/jmp、同步调用入口判据、U 例外描述/诊断（见 §4）。
- **D 体内部调用**：D→D 仍直呼 `@g_<target>_s`（不经过 `@lift_d`、不查表）；D→U 例外经 `@lift_call_guest` 与 `@u_<owner>`；U 例外→D 可直接用 `@lift_d_<target>`（同一 `LiftFn` 形状，见 §4）。

### 2. 目标 entry 集（缩表）

**安全判据**（建议写进发射器断言）：
> 一条 EA 必须在派发表里，当且仅当它是 **D 分量的 root**，或它属于 **4 个 U 例外组件之一**。其余 D 非 root entry 不得有派发表行，只能作为所属 D 分量的本地标签，被生成本地控制流到达。生成器若发现某条本地控制流仍会把该 EA 交给 host 派发（或在分量外被静态/动态进入），必须**响亮 fail 并点名 EA**，不能静默删行。

按 origin/role 的处置：

| 类别 | 当前例子 | 目标处置 |
|---|---|---|
| D 分量 root | 8,327 个（含 closure/soft/promoted） | **保留派发表行** → `@lift_d_<root>`；仍是唯一 D 入口 |
| U 例外组件 entries | 4 个组件共 168 行（164 非 root + 4 root） | **保留派发表行** → `@u_<root>`；U 体 switch 承接；本设计不拆这 4 个混合分量 |
| call return（本地） | 调用点的返回 EA 属于同一 D 分量 | **内化为本地标签** `bb_<EA>`；不再有表行。D→D/壳/D→U 成功返回直接 `br bb_<ret>`；需补 BAIL 匹配 |
| call return（目标本身是 root） | 返回 EA 是另一个分量 root | **保留 root 行**（它本来就是 root）；调用点成功臂改为直接 tail transfer 到该 root（不再 HANDOFF），避免丢帧 / 依赖 host 返回 |
| call return（外部非 root） | 若 partition 没把它 claim 进 caller 且不是 root | **生成期响亮 fail**（应极少数；需要 promotion 或 S4） |
| D21 jump-table target | 被 devirt switch 覆盖的本地 case | **内化为本地标签**；不再有表行 |
| folded jump-table item | 并入 owner 的非 root entry | **内化为本地标签**（devirt case）；不再有表行 |
| 跳表 default / 未被 devirt 的 case | 运行期动态目标 | 目标必须查到 D root（lookup kind 0）或 U 例外 entry；非 root 目标 = 响亮停；若已知可达 ⇒ 提升为 root |
| 静态跨分量 jmp/jcc/fallthrough 目标为非 root | 当前 ON `candidates-uref=225`（1,003 D roots 口径） | **不能进 D 体（单入口限制）**；必须提升为组件 root，或在 S4 里并回同一分量。否则目标形状不闭合（最大不兼容点） |
| 动态 call/jmp 目标 | `dyn=396`（当前 1,003 D roots 口径） | 目标必须是 root / 例外 entry；D root 直呼/尾转（lookup），例外走 U；miss / 非 root 响亮停点名 EA |
| SEH landing / host hook / plugin init | `0x41389A`/`0x513B90`/hook EA 等 | 例外组件 entry 保留；其他 SEH 落点必须是 D root，或在活动 D 帧里被 BAIL 匹配；非 root 且未匹配 ⇒ 响亮停 / 提升 |
| soft-root 非 root entry | 所有非 root 分量内部入口 | 内化；只有外部可达者才提升（见上） |

**D body 内非 root entry 的表示**：继续用现有 `bb_<EA>` 本地块标签（`emitBlock` 按 comp.blocks 发；U 体/旧体 switch 是当前能让非 root 进入的原因）。D 体发射时需要两块新机制（**这是缩表的硬依赖，不能只删表**）：

1. **调用点 BAIL 匹配**：D→D/壳/D→U/动态调用的 `%GuestRet` 返回后，若 `status < 0` 且 `(status & 0x7fffffff) == 本调用点 %resume`，则视为本地返回：从 canonical/返回值恢复 9 槽并 `br bb_<resume>`；否则上抛。当前 `emitProtoCall` 只判 `status == 0`（`:5633-5645`），没有这条匹配；旧 ABI 设计 §4.4 已有该形状（`aot-function-abi-design.md:1803-1820`）。这是让 call resume entry 不需要派发表的机制。
2. **root resume 的直接 tail transfer**：调用成功但 `ret` 不在本分量、且 `ret` 是另一个分量 root 时，直接把当前帧作为尾转到 `@g_<ret>_s`（沿用 `emitProtoTailTransferDroot` 的 `%ret_ea` 透传与 `%g_out` 重装，`lift_gen_emit.cpp:5426-5485`），不要 HANDOFF 给宿主。这样 ancestor D 帧链不会因返回而丢；如果 `ret` 不是 root，生成期 fail（要求提升/S4）。
3. **动态目标改为 in-frame lookup**：动态 `call` 不再 HANDOFF，而是 `@lookup_entry(target)` → kind 0 时 `call @g_<t>`（canonical 已提交；`%ret_ea` 传 ret），kind 1 时走 U 例外 helper，miss 响亮停；成功/BAIL 按上面本地继续。动态 `jmp` 用 lookup + `musttail`/`tail` 直接调 D 泛型 thunk，保留调用者帧链（旧 ABI 设计 §4.2 的 ladder 形状）。当前 `emitTerminator` 的间接 jmp 走 `emitProtoHandoff`（`:6354-6382`）；动态 call 走 HANDOFF（`:5831-5866`）。这两处是缩表后必须替换的路径；替换后 `proto-dabi-handoff-sites dyn=` 的残留只应来自真正的宿主边界（shim/SEH/sync/测试）。
4. **U 例外→D**：U 体静态 call/tail call 到 D root 时，`uCallCallee` 不再返回 `@lift_old_<root>`（旧体要删），而返回 `@lift_d_<target>`（新的 host D 入口，作为 U→D 的 ABI 适配）；`@lift_d` 自己会做 cpu↔canonical 9 槽与 `%ret_ea` 计算。U→D 动态由现有 `@lift_dyn` → 派发表 → `@lift_d_<root>`（仅 root 目标；非 root 目标 = 表 miss 响亮停）成立。U→U（例外之间）继续走 `@u_<owner>`。

**动态目标的完整性边界**：Route C 只保证「是分量 root 的 EA」成为 D 入口；运行期传入的非 root / 未知 EA 仍必须响亮停（`@lookup_entry` miss → `lift_entry_miss`；host table miss → `aot_run.cpp:1171-1199` 的 EA 点名）。不能因为「全分量 D」就把任意 EA 当入口。回调 EA 的所有已知 51 个都是当前分量 root（设计 `cb-target/design.md:83-87`）；T0 全分量 probe 下剩余 49 个 = 33 eligible / 16 S5 skip，只有 coverage 补齐后它们才真正有 D 体。**不加回调专用 root/选择清单**。

**期望 entry 数**：
- 当前模型、4 个 U 例外保持整个组件：`8,327`（D roots）+ `168`（U 例外 entries，含 4 root + 164 non-root）+ `N_promoted`（外部可进入的非 root 被提升成 root 的个数） = **8,495 + N_promoted** 行（行 = 表行；也是新 pin ENTRIES）。
- 若不提升任何非 root（严格 8,331 分量），形式下界是 8,495 行；但只要有静态跨分量 non-root 目标 / 动态可命中非 root / SEH 非 root 落点，这个形状就不闭合（不是可接受的 final）。
- **≤5,506 是否适用**：**不适用**。5,506 = 5,496 IDA 函数起点 + 2 host hooks + 2 SEH roots + 6 SEH 内部 entry（ABI 设计 `:2044-2054`），前提是 function-only 分量（≈5,496 个）且把 4 个混合 U 分量切成 4 个 U 函数 / 10 entry（`:2198-2201`）。当前 shape 是 8,331 分量（含 6,999 非 closure-root 的 soft/promoted 分量），仅 D roots 就 8,327，**物理上不可能压到 5,506**；要到 5,506 必须先做 S4（function-only / soft-root 折叠）并切分 4 个混合分量（当前已明确延后）。本设计不把 5,506 当当前模型的 gate。

### 3. 4 个 U 例外在目标形状中的存在方式

显式例外描述（建议放在 generator 的唯一 policy 常量，例如 `lift_gen_emit.h`/`lift_gen.cpp` 的 4 元表；不是运行时选择集）：

```
U_EXCEPTION = {
  0x0041389A : U-seh,   // 5 entries current
  0x00513B90 : U-seh,   // 3 entries current
  0x004BA6B0 : U-hook,  // 17 entries current（含 host hook 0x4BA718）
  0x004BA890 : U-hook,  // 143 entries current（含 host hook 0x4BAA33）
}
```

- **分组**：每个 U 例外组件发现有 U 体形状（`define i32 @u_<root>(ptr %cpu, ptr %mem, i32 %ea)` + `switch i32 %ea` over `comp.entries`），保留 host 注入 / SEH 语义；**唯一允许的 U-ABI body**。D 分量的 `@lift_old_<root>` 全部删除。
- **Host dispatch**：派发表中这 4 个组件的 entries 映射到 `@u_<root>`（与 `LiftFn` 同签名：U 体的 `%cpu/%mem/%ea` 本来就是该签名；U 体 switch 接受其全部 entries）。因此 168 行保留（本设计暂不拆这 4 个混合分量；拆成 10 entry 的旧目标属于后续 mixed-component split，不在当前 scope）。
- **D→U（例外）**：D 体静态 call 到例外 entry：编译期按 exception 表选 `@u_<owner>` 作为 `@lift_call_guest` 的 fn 指针（不再用 `@lift_cc_<owner>`）并传 `target`。动态 call 的 lookup kind 1 也只对例外 entries 有效，经同样 helper。函数指针不是通用 U ABI 选择，而是例外描述数据。
- **U→D**：例外 U 体的静态 call/tail call 到 D root 经新 `@lift_d_<target>`（`uCallCallee` 改道；不再走 `@lift_old_`）；动态 U→D 经 `@lift_dyn` → 派发表 → `@lift_d_<root>`。这是唯一 U→D 路径；仅例外组件有 U 体，因此不会重新引入一般 U ABI。
- **`@lookup_entry` / kind**：保留 `%LiftEntry = { i32, ptr }` 与 `@lookup_entry`，语义改为描述符 + 诊断：
  - 正常 D root（含所有 8,327）：`kind = 0, fn = @g_<root>`；
  - 4 个 U 例外的 entries：`kind = 1, fn = @u_<root>`；
  - 其它 / miss：`kind = -1, fn = null`（`lift_entry_miss` 点名 EA）。
  - **正常 D 路径不读 kind**（静态 D→D 直呼、host `@lift_d` 直调）；kind 只被 `@lift_call_guest_sync` 入口判据（当前 `lift_gen_emit.cpp:10473-10478`、`lift_abi.cpp:1524-1546` 风格，保留 `sync_not_dabi` 响亮停）、动态 lookup 分派和例外诊断读取。因此满足「正常组件的运行时 ABI 判定消失；诊断保留」。
- **诊断 / miss**：`lift_entry_miss`（kind -1 / miss）、`lift_proto_sync_not_dabi`（sync callee 不是 D root）、`lift_proto_sync_lost`、host dispatch miss（`aot_run.cpp:1171-1199`）全部保留；任何非 root / 非例外 EA 被宿主要求进入都输出点名 EA 的响亮停，不静默退回。
- **目标态不变量的修订**：`REQ-01M9TJX` 的「无 U 体 / 无 kind / 每个函数 ABI 唯一」必须显式写成「**除 4 个 U 例外外**」；例外表要成为 source 内的显式 policy / 文档 / 守卫对象，而不是隐藏的 skip reason。保留它们不违反已批准 scope（4 个例外是 settled），但违反目标单字面文本，需在需求侧记录例外（C1 不改需求，父级在 main 侧登记）。它们也不能计入 C2 覆盖失败；T0 全分量 skip 直方图里的 2 个 host-hook skip 与 2 个 D-eligible U-seh 必须从「应 D 化」计数中剔除（见下）。

### 4. 诊断保留清单（目标仍保留）

- `@lookup_entry` kind / `lift_entry_miss` / `lift_proto_sync_not_dabi` / `lift_proto_sync_lost` / host table miss 的 EA 点名与现有错误文案类别。
- host D 入口对 `%ea != root` 的防护（如果保留检查，是生成器/表一致性诊断，不是 ABI 分支）；建议 trap 或响亮停，不静默忽略。
- `proto-dabi-tail` / `proto-dabi-handoff-sites` / skip 覆盖报告 / `--proto-dabi-probe`（T0 诊断）在 target 前的覆盖阶段仍可保留；最终是否删除 `--proto-dabi*` 选择 flag 属 C3 脚手架清理，C1 不决定保留选择机制。
- 用户后裁（`REQ-01M9TJX:54-58`）明确要求保留 kind/miss 这类排查面；本设计据此**不把 kind/miss 当成要删的纯过渡物**。冗余的是 `lift_enter`→`lookup_entry` 的那次重复查询（wrapper 内），不是 `@lookup_entry` 本身。

---

## 改动面与不变量

### 1. 生成器（主要面）

文件：`apps/emulator-lift/src/gen/lift_gen_emit.{h,cpp}`、`src/gen/lift_gen.cpp`、`src/gen/lift_gen_emit.h`。

必须改的函数 / 位置（当前 HEAD 行号）：

- `FnEmit` 构造：`dabi_ = !old_body_ && proto_dabi_eas.count(comp.root) != 0`（`:2131`）、`has_old_body_ = dabi_ && dabi_closure_`（`:2154-2157`）、`dabiUnsupportedReason` skip 路径（`:2141-2151`）。目标：D 不再靠 selection 决定；4 例外显式分类；删除 `has_old_body_` / old_body 用户体发射。
- `emitProtoSupport`（`:10331-10414`）：所有 D root 的 `%g_*_in/_out` 类型 + lookup switch（含例外 entries 的 kind 1 或独立描述表）；去掉 `@lift_enter` 的 wrapper 用途（建议删除 `@lift_enter`；若测试/诊断需保留则只作外部诊断，不再每派发调用）；保留 `@lift_call_guest_sync` / `@lift_call_guest` declare。
- `emitProtoSupport` 的 lookup 当前只遍历 `proto_dabi_eas`（`:10370-10385`）：目标要包含全部 D roots + 4 例外 entries；miss 保持。
- `emitProtoThunk`（`:10882-10945`）：保留 `@g_<root>`。
- `emitProtoWrapper`（`:10947-11082`）：替换为新 `emitProtoHostEntry`（`@lift_d_<root>`）；删除 `pd_old` / `pd_go` / `@lift_enter` / `@lookup_entry` 调用；保留 9 槽同步 / `%ret_ea` / status 映射（`:10972-11080` 的可见行为）；更新 `finalizeProtoV1` 调用（`:11146-11148`）。
- `emitBodies` 的 old body 发射（`:11830-11870`）：删除 `closure_comp` 时的 `old_emit` / `lift_old_<root>`；仅对 4 个例外发 U 体；D 分量只发 D body + host entry。`dabi_closure_` 的无条件化可在 C3 做，但 C1b 必须让目标形状不依赖 selection 分支。
- `emitProtoCall`（`:5594-5866`）：
  - D→D status 分类加 BAIL 匹配（当前只 `icmp eq status,0`，`:5633-5645`）；
  - 非本地 resume：若 `ret` 是 root，改直接 tail transfer（复用 `emitProtoTailTransferDroot` `:5426-5485`），不再 `emitProtoHandoff` / host；若 `ret` 不是 root，fail；
  - D→U 静态分支（`:5786-5809`）只对 4 例外组件，fn 改 `@u_<owner>`；
  - 动态 call 分支（`:5831-5866`）改成 lookup + in-frame D call（例外交 U），不是 HANDOFF；miss 响亮停。
- `emitProtoCallShell`（`:5903-5990`）：resume 出分量若为 root ⇒ tail transfer；非 root ⇒ fail（当前 HANDOFF `:5948`）。
- `emitProtoCallGuest`（`:5993-6067`）：fn 改 `@u_<owner>`；target 限例外 entries；成功 / BAIL / 非本地 resume 按同一规则；不再依赖 `@lift_old_`。
- `emitProtoTailTransfer*`（`:5398-5547`）：`emitProtoTailTransferDroot` 保留；`emitProtoTailTransferUref` 对 D 非 root 不再合法（移除或只保留例外 U 分支）；`tryProtoTailTransfer` 的 uref 分支删除/改成例外检查。
- 动态 `jmp`（`emitTerminator` `:6354-6382`）：devirt switch 保留本地 case；default 从 HANDOFF 改 lookup + tail/musttail D 调用；非 root 目标 fail / 响亮停。
- `uCallCallee`（`:4644-4663`）：删旧体 gate；例外 U 体调用 D root → `@lift_d_<target>`；调用 U 例外 → `@u_<owner>`；不再返回 `lift_cc_` / `lift_old_`。
- `genFunctionName`（`:11473`）：`lift_cc_<root>` 拆成 `genHostDEntryName(root)` = `lift_d_<root>` 与 `genUEntryName(root)` = `u_<root>`；表/声明同步。
- `emitModuleSplit` 的跨份扫描（`:12873-13100`）：删除 `@lift_cc_` / `@lift_old_` / `@lift_enter` 扫描；新增 `@lift_d_`、`@u_` 声明/定义集合；`defined` 中加新 host entry / U 名；support `%LiftEntry` 保持；`@g_*_s` / `@g_*` 扫描保留。
- probe / coverage 报告：`reportProtoDabiProbe`（`lift_gen.cpp:4283-4447`）的 entry 统计与 skip 统计要按「例外 / 非例外」分开（例外不是 coverage failure）；`dispatch_entries` 当前定义 `:2698-2699`、`writeAotTable` `:3487-3521` 要改成 **D roots + 例外 entries** 的新表行集合，不能再用 `comp.entries` 全量。
- `writeAotPin`（`:3440-3485`）：ENTRIES 宏语义变为新表行数；ROOTS 仍是 closure roots（1,332，不改）；FUNCTIONS 若提升 root 则 = 8,331 + N（或 S4 后变）。更新注释与 readout 文案。
- `--verify-split`（`:3580-3978`）：`define i32 @lift_cc_` 前缀（`:3652`、`:3662`）与表函数名解析（`:3704-3722`、`:3816`）改成 `@lift_d_`（D root）与 `@u_`（例外）的并集；确认每个 D root 有定义、例外组件有 U 定义、表函数名集合 = 定义集合（分片不交）。
- `--verify-ir-target`（`:3982-4114`）：`define i32 @lift_cc_` 前缀（`:4036`）改成新的 host D / U define 集合；`#0` 属性仍适用于所有生成函数（U 体 `:11315-11316`、host entry 新定义、`@g_*` thunk / specialized 已挂）。
- `--verify-host-hook`（`:4117-4230`）保持：4 例外里的 host hook 仍在 U 体块入口发 `@lift_host_hook`；目标形状应仍通过（两个块 `bb_4BA718`/`bb_4BAA33` 仍在 U-hook 组件）。

### 2. 运行时 / host 侧（尽量不改调用约定）

- `src/aot/aot_dispatch.{h,cpp}`：`LiftFn` 签名不变；表仍从 `lift_table.inc` 展开。只需更新注释（`lift_cc_` → `lift_d_`/`u_`）与任何 `pinnedEntries()` readout 文案；不需要新哈希/新表。
- `src/aot/aot_run.cpp` / `aot_winmm.cpp` / `aot_feeder.cpp`：调用仍是 `fn(cpu, mem, ea)`，返回 next EA；**无需参数/返回 ABI 改动**。只更新注释。若采用新 root resume 机制后的 result mapping 仍只由 host D entry 输出 next EA，host 循环不变。
- `src/aot/lift_abi.{h,cpp}`：
  - `lift_call_guest` 的注释/契约中 fn 从 `@lift_cc_<owner>`（含 D 非 root pd_old）改为 `@u_<owner>`（仅例外）；若 BAIL 需要穿透 U 例外，考虑让 helper 返回 BAIL|EA 而非 generic Handoff（<待核>；当前 `lift_abi.cpp:1215-1218`、`:1234` 返回 `{0 | kProtoHandoff, next}`）。至少保留 `lift_proto_sync_not_dabi` / `lift_proto_sync_lost` 诊断与 sync 入口判据。
  - `lift_proto_host` / `lift_tick_host` / `lift_proto_step` / `lift_dyn` 等：目标 host D entry 继续用 `lift_proto_host`；`lift_proto_step` 的 lookup 面随新表只命中 root/例外（原非 root HANDOFF 必须消失）；旧 `lift_dyn` 仍供 U 例外动态调用，经新派发表映射到 `@lift_d` / `@u_`。`LiftFn` 类型不变。
  - 不新增运行时 helper（除 C1b 若需要解析 D 动态目标的生成 IR adapter；旧 ABI §4.2 的 `@lift_dyn` 形状可作为参考）。
- `src/core/fault_state.cpp` / 诊断字符串 `lift_cc_%08X`（`fault_state.cpp:88-90`、`memory.cpp:503`）：属于诊断文本，不是符号；可保留或改名，但 `tests/fault_report.cpp:474-476,716-722` 有断言（`lift_cc_` 文本），若改名需同步；按「保留诊断」建议 C1 不改文本，仅更新符号面。
- `src/aot/aot_dispatch.cpp` 的 `LIFT_AOT_PIN_ENTRIES` readout / tests：值会从 34,161 变为 8,495+N；不写死数字在守卫里（见验证计划）。

### 3. 清单 / pin / 表 / 测试需要同步

- 入库件 `aot/closure.txt`：**不改**（scope 明确）。若做 entry promotion，建议在 generator 的分区/root 计算中产生额外 root（不写 closure.txt）；若父级要求 closure 文件变化而非 generator 内提升，则是另一裁决（本设计推荐不改 closure）。
- 生成物 `out/aot/lift_table.inc`：行数/符号名/内容变；`out/aot/lift_pin.h`：`LIFT_AOT_PIN_ENTRIES` 变；`LIFT_AOT_PIN_FUNCTIONS` 在无提升时仍 8,331；`ROOTS` 仍 1,332。生成物不入库，但 generated 形状 guard / manifest 测试读它。
- `apps/emulator-lift/src/gen/CMakeLists.txt`：AOT 生成步骤的 `--proto-dabi*` 属 C3 清理；C1 实现不能靠新增 flag 选 exceptions；若最终删除 selection flag，CMake 调用要同步。当前引用旧名注释（`:328`）也要改。
- 测试/工具（按当前 HEAD 搜索）：
  - `tests/closure_imm32.cpp:76-78`：`define i32 @lift_cc_<EA>` → 新 host entry 名；`0x4F80E0`（D root）→ `lift_d_...`，`0x513B90`/`0x41389A`（U 例外）→ `u_...`；表行断言（`closure-imm32/dispatch-table`）保留（这三个 EA 仍应有表行）。
  - `tests/cmake/lift_aot_split.cmake:55-73`：表正则 `lift_cc_` → `lift_d_`/`u_` 并集；每个 `define i32 @lift_cc_` → `define i32 @lift_d_` / `@u_`；函数符号集合并集 == 表符号集合。
  - `tests/emit_edges.cpp:185,218,234,240,251,282`：旧 ABI tail call / define count 形状变化，需改写为新 D 入口/例外形状。
  - `tests/lift_ir_proto.cpp:74,250`、`tests/lift_ir_shim.cpp:74-79,186-187,814,873,888,910,952`、`tests/ir/lift_stub.cpp`、`tests/ir/lift_4D4B40.ll`、`tests/ir/lift_436D00.ll`：夹具直接声明/调用 `lift_cc_*`；需改为新 host entry / 或改为直接 `@g_*`（明确哪些是 test fixture 而非产品 ABI）。
  - `tests/proto_fsgs_lifted.cpp:4-5`、`proto_rep_lifted.cpp:8-9`、`tests/s7_contagion.cpp:241-275`、`tests/s7_...`、`tests/fault_report.cpp` 等引用旧符号；按目标符号更新。
  - `tools/test/lift-ud-gate.test.mjs`：当前专门守「U→D 必须走 `@lift_old_`」；目标删该不变量，需**删除或改写**为「例外 U→D 走 `@lift_d_<root>`，D 分量无 `@lift_old_`」；不能留着让旧 gate 误红。
  - `tools/test/du-call.test.mjs`：`lift_call_guest(..., ptr @lift_cc_<owner>, ...)` 形状断言 → `@u_<owner>`（仅例外）。
  - `tools/test/tail-handoff.test.mjs:244-300`：split declare 扫描 `@lift_cc_` / `@lift_old_` / `@lift_enter` → 新 host D / U / `@g_*`；跨份声明集合断言更新。
  - `tools/test/dabi-jmp-handoff.test.mjs`、`root-proto-phi.test.mjs` 等仍是相关 D 体形状守卫；若动态 jmp 从 HANDOFF 改 lookup+tail，需同步断言。
  - `tools/mutate-check.mjs:3061-3076` 的 `lift-aot-ir-target-attrs` 条目：`from` 是 `emitProtoWrapper` 的 `define i32 @lift_cc_...` 行；新 host entry 若改这行，`from/to` 必须更新（否则 mutation 静态检查红）。`lift-closure-imm32` 条目（`:3086-3098`）的 `from` 在 `closure_scan.h` 不变，但 guard `closure_imm32` 的符号断言要改；现有 mutation 保持但需实测。
  - `data/requirements` 里的锚（`verify:`/`repro:`）引用这些 CTest/test 名时，C1b 实现后需要在 main 侧按 §14.4 做锚点变更清单（本只读设计不改）。
  - `tests/ir/roots_*` 等只读输入文件仍保留；不要改 closure 断言。
- 需求 / 文档（父级 main 侧，不在本任务写）：`REQ-01M9TJX` 追加「4 U 例外 / 诊断保留 / 入口集」；`REQ-01M9TFPYF...` 记 C1 结果；`aot-function-abi-design.md` 的 5,506 / 4 U 目标与当前 8,331 分量模型的适用性说明需加注或新增章节（避免后人误把 5,506 当当前 gate）。

### 4. 不变量（目标形状）

1. **ABI 唯一性（除 4 例外）**：每个非例外分量 root 只对应一个 D ABI（`@g_<root>_s` / `@g_<root>`）；生成物里没有 `@lift_old_<root>`，没有 `lift_cc_<root>` 旧 wrapper。
2. **D 体单入口**：D 体只从 root 进入；`comp.entries` 中非 root 不产生 host dispatch 行。
3. **派发表完备且只含外部入口**：`lift_table.inc` 行集 = D roots ∪ 4 例外 entries ∪ promoted external roots；每行符号有定义，定义集合 == 表符号集合（跨 split 不交并）。
4. **本地控制流闭合**：D 体内每条 call/ret/jmp/jcc/fallthrough 若目标是本次 D 体的本地标签则 `br`；若是 root 则直接 tail transfer / direct call；若是非 root 外部 ⇒ 生成期 fail 或 promote；不允许静默 HANDOFF 到非 root。
5. **U 例外受控**：只有 4 个显式例外有 U 体；U 体只有这 4 个；lookup kind 1 只对例外 entries；D 正常路径不读 kind。
6. **诊断不退化**：未知 / 非 root / 非例外 EA 进入 host 或 sync 调用必响亮停并点名 EA（`lift_entry_miss` / `lift_proto_sync_not_dabi` / host miss）。
7. **生成物形态**：新 host entry / U body 都带 `#0` target 属性；`--verify-split`、`--verify-ir-target`、`--verify-host-hook` 用新符号口径；旧符号 `@lift_cc_` / `@lift_old_` / `@lift_enter` 在生成物为 0（源测试 fixture 除外）。

---

## 单元拆分 / 实现顺序

### C1a（测量 / 诊断，先做，独立可落）

目标：**在写 C1b 任何代码前**，把 entry 集的 origin 与外部可达性测清楚，产出可复算的 `.tmp`/入库报告（不进入产品选择）。

测量项（只读 / probe-only，复用 T0 `--proto-dabi-probe` 或新增只读分析；不得落产品 IR）：

1. 34,161 entries 的 origin 直方图：root / call-return / D21 / folded jump-table item；按分量给 non-root 数、multi、max；4 个 U 例外的 168 行与 164 非 root 单列。
2. 目标 D 覆盖口径：8,327 个非例外分量中 `D eligible / skip`（从 T0 全分量 6,839 / 1,492 中扣掉 2 U-seh eligible 与 2 U-hook skipped ⇒ 6,837 / 1,490），并注明 selection-dependent（11 flipped rows；全分量直方图是当前模型上界）。
3. 外部可达性候选：
   - **静态跨分量目标为非 root entry**：`candidates-uref` 类；全分量 D 选择下的 distinct target EA 数与分量数（当前 ON 1,003 D roots 已报 225，但需全分量 / 目标选择口径）。
   - **动态 call/jmp / 跳表 default 的非 root 目标**：静态可枚举的 `call reg/mem`、`jmp reg/mem`、未 devirt 表项；明确哪些 target 是 root / 非 root。
   - **host 可断言的到达点**：SEH `SehStep::Transfer/CallHandler` 的 EA（含 `0x41389A`/`0x513B90` 与其它 landing pad）、host hook EAs（`0x4BA718`/`0x4BAA33`）、plugin init `0x4BB412`、sync 回调 callee（font/WndProc/等的 root）、以及 runtime dispatch ring 中出现的非 root entry（需要一次运行 trace，可能 <待核>）。
   - 每个候选给 disposition：root / exception entry / 必须 promote / 可内化 / loud-stop-only。
4. 产出 `N_promoted`（需提升为 root 的 distinct EA 数）与预计表行 `8,495 + N`；给出 `FUNCTIONS` 变化（8,331 + N）与是否接受（父级裁决点）。
5. 全分量 D 的 support / IR / split 体量测量（需 coverage 达标或 probe-only 估算）：`%g_*` 类型数、lookup switch case 数（8,327 D roots + 168 entries）、part0 support / max-part；与 22 MiB cap 比（<待核>，见风险）。
6. 不改 `aot/closure.txt`；不改产品行为；不接 CMake `--proto-dabi*` 作为产品选择。诊断可保留为 probe-only 工具。

**C1a 完成判据**：能复现 T0（34,161 / 25,830 / 5,311 / 242；6,839/1,492；4 例外），并得到「entry origin 直方图 + external target 清单 + N + 预计 entry 数」。不要求 boot/SAVE（产品行为未变）。

### C1b（目标入口模型实现；依赖 C1a；在 C2 覆盖达标前可编译但不应可 boot）

建议内部子步骤（可拆多个提交；用户允许中间态不构建，**但最终必须是一个连贯 target shape**）：

- **C1b-1 · 显式例外与符号面**：
  - 在 generator 引入 4 例外描述表（唯一 policy 来源）；D/U 分类函数；`genHostDEntryName` / `genUEntryName`；把 `@lookup_entry` / 表生成 / pin / verify 的符号口径改为 D root + 例外 entries。
  - 保留 `@lookup_entry` 与 kind 诊断；删除 wrapper 内的 `@lift_enter` 冗余查询（若 `@lift_enter` 无其它消费者则删除）。
- **C1b-2 · host D 入口与派发表缩表**：
  - 新 `@lift_d_<root>` 发射（替换 `emitProtoWrapper`）；`writeAotTable` 只输出 D roots + 例外 entries；删除 D 的 `@lift_old_` / old body；例外 U 体单独发射。
  - **注意**：这一步单独落会把非 root 外部入口打断；必须与 C1b-3 的控制流内化一起作为目标切换批次评审（或明确提交是不可构建过渡）。
- **C1b-3 · D 控制流内化（缩表的硬依赖）**：
  - 调用点 BAIL 匹配；root-resume 直接 tail transfer；动态 call/jmp 改 lookup 直调/尾转；静态跨分量 non-root 目标 fail 或 promote（按 C1a N）；D→U 例外切换 `@u_<owner>`；U→D 切换 `@lift_d_<target>`。
  - 删除 `emitProtoTailTransferUref` 对 D 非 root 的路径；删除 HANDOFF 在普通 call/return 的用途（只保留真正 host 边界）。
- **C1b-4 · 清理与验证面**：
  - 删除 `@lift_enter` / 旧 wrapper / old-body / `has_old_body_` / `uCallCallee` 旧 gate 等死代码；更新 split 扫描 / verify-split / verify-ir-target / CMake 解析 / 测试 / mutation from-to；保留诊断。
  - 如果 `--proto-dabi*` 选择/scaffolding 在 C1b 结束仍存在（留给 C3），不要让它成为 target final 的必需路径；C3 删除。

**依赖与顺序**：

1. C1a（测量）→ 父级确认 N / 是否允许 promotion / 是否接受 8,331+N（或明确 S4 延后导致目标只能部分闭合）。
2. C1b 与 C2（D 覆盖 1,490 个非例外 skip 分量，包含 x87 / S5 / div 等）可并行准备，但**目标形状能生成 / 构建 / boot 必须等 C2 覆盖闭合**；C1b 的 table 缩表使非 D 非例外分量没有 U 体可退（生成期响亮失败），所以 C2 不达标时不能 boot。可先做 C1b 的源级实现 + pure 生成守卫，不要求中间 boot。
3. C1b 先做 host entry/符号/表，再做控制流内化；在目标切换前以生成期 fail 代替静默回退。**不要**为「让当前功能继续跑」保留 selection / old body / kind 兼容分支（scope 禁止）。
4. 最后做 boot-240 / SAVE10 指纹、例外路径（SEH / hook）验证与 `--verify-split`；若 22 MiB 超限，父级裁决 split/cap（不静默放宽）。

**不破坏当前功能的单元**：只有 C1a（纯诊断 / 测量）可以独立落地而不改变当前功能。C1b 是目标切换；一旦取消 D 的旧体 / 缩小表，未达 coverage 的非例外分量无法生成/运行，**必须明确这是中间态不构建 / 不 boot**；不应声称 C1b 中途仍能 boot。C1a 的测量结果可用作 C2 排期与 C1b 设计复核；C2 覆盖本身按 T0 全分量 skip 直方图推进（但注意 11 行翻转与例外扣除）。

---

## 守卫 / 验证计划

### 1. 结构守卫（pure / 生成物层，优先于行为）

建议目标性质守卫（不写死当前 EA 清单之外的总数；**不把读数当断言**）：

1. **全分量 D 形状**（沿用设计复审 M9 的方向）：
   - 对目标形状的分量集合，每个非例外 root 有 `define %g_<root>_out @g_<root>_s`、`define %GuestRet @g_<root>`、`define i32 @lift_d_<root>`（跨 split 所有 part 检查；`le_hit_<root>` 也可作为 lookup 名）；每个例外 root 有 `@u_<root>` U body + entry switch。
   - 生成物中 `@lift_old_` / `lift_cc_` / `@lift_enter` 出现数为 0（源级测试 fixture 不算；如保留诊断 helper `@lift_enter` 另议，但 target 推荐 0）。旧 wrapper 若回归即红（静默：host 仍能跑但目标形状失效、入口成本回归）。
2. **派发表 / 符号关系**：`lift_table.inc` 的每一行符号有对应 define；define 集合与表符号集合（按 split 并集）相等；D root 行恰好一行/root；例外组件 entries 都在表且有 U define；非例外 D 非 root 不得有表行。**不要断言「表行数 = 某个历史数字」**；可断言关系/集合相等。
3. **例外守卫**：恰好 4 个例外 root（policy 表）；它们全部有 U body；其它分量没有 U body / 没有 U 表行；`@lookup_entry` kind 1 只命中等四组件 entries；kind -1 miss 路径保留。读稳定 policy 表而不是硬编码历史 entry 数（168/10 属读数，放报告）。
4. **诊断守卫**：一个 miss 的未知 EA（合成 fixture）在 `@lift_call_guest_sync` 入口 / host dispatch / `lift_entry_miss` 点名 EA 并响亮停；非例外 D 非 root EA 不应被宿主表接受（测试查表 miss / 生成期 fail）。这是诊断保留的可用性检查，不是 per-EA 行为测试。
5. **更新既有守卫**：
   - `lift-aot-ir-target-attrs`（`--verify-ir-target`）改新符号口径，仍要求每个生成 define 的 `#0`；`lift-aot-split-manifest`（`tests/cmake/lift_aot_split.cmake`）改表/define 符号；
   - `lift-closure-imm32` 的 dispatch-table 断言保持（3 个 EA 仍有表行），但 define 检查改新符号（`0x4F80E0` D root → `lift_d_`；`0x513B90`/`0x41389A` 例外 → `u_`）；
   - `lift-gen-host-hook` 保持：U-hook 例外的两个 hook 注入点仍在；若 U 体仍含 `call void @lift_host_hook` 则该测试不变；
   - `lift-ud-gate` / `du-call` / `tail-handoff` 的旧形状断言改为目标形状断言（见改动面）；不能只删了事。
6. **mutation**：只更新现有条目（`lift-aot-ir-target-attrs` 的 from/to；`lift-closure-imm32` 的测试符号），**不新增** mutation 条目；按 §5.3 / §16 不把读数/诊断统计做成 mutation。若实现过程中新增的 source 守卫满足「改了静默为用户可见错」，才按纪律加一条并用 `--match` 实测红。

### 2. 纯测试 vs ON 测量

- **pure**（默认门禁）：
  - 生成器 fixture 形状测试（update `tests/proto_*`, `emit_edges`, `s7_*` 等）：本地 call 返回无表行、D→D 直呼、动态 lookup miss loud stop、root resume tail transfer、BAIL match、U 例外 D↔U 形状、lookup kind 描述符。
  - 结构守卫（如读取生成物/源码文本的 pure 测试）：上述入口集合 / 禁用旧符号 / 例外 policy。
  - 不跑 boot；不把「全量 ctest / 全链」当开发期常驻门禁（AGENTS §18）。
- **ON 测量 / 指纹（目标形状可构建后）**：
  - boot-240（`--skip-logo`）：指纹 = `exit 0`、`stop @ 00498AE4`、`frames=240`、arena `108595152/108595152/21`、`table misses=0`；`sync-call` 不再机械要求保持 U2 的 18（全 D / entry shrink 会改变边界计数；以实际停止/语义指纹为准；若父级要求 record 当前值可记录，不作硬断言）。重点：新派发表不得在 boot 出现宿主 miss / 点名 EA（否则说明非 root 外部入口未内化/未 promote）。
  - SAVE10：`exit 0`、`plugin-exit @ 00498AE4`、`table misses=0`、无 `[sync-call] ⛔`；现有 SAVE10 路径（font/WndProc/locale/dshow）作为具名 route；locale/dshow 回调 EA 在 coverage 达标后应成为 D entry；DDraw/mesh/winmm 无现成 AOT route ⇒ 只能 fake-seam/pure，不能宣称真实走到（<待核>）。
  - `--verify-split`（目标 split=8 默认）与 `--verify-ir-target`、`--verify-host-hook`：生成物形态 / max-part / 属性 / hook 注入。
  - IR 体量 / max-part / part0 support：测量后与 22 MiB 比；超限 = 父级裁决（不静默放宽 cap / 不默认改 split）。
- **不跑**：A/B（用户测量暂停；结构计数 / 指纹可做）；全量 ctest；mutation 全量。若构建任何目标，并行度 ≤4（本任务只读，不构建）。

---

## 风险 / `<待核>` / 需要父级裁决的点

### 风险（按严重度）

1. **入口缩表与 8,331 分量模型不完全兼容（最大风险）**：
   - 现有静态跨分量 non-root 目标已实测（当前 ON 1,003 D root 下 `candidates-uref=225`；`on-build...log:472`），全分量 D 口径未测（<待核>）。单入口 D 体不能进入另一分量的非 root entry；不 promote / 不 S4 / 不给非 root D 入口机制，三者不可兼得。
   - 你要求「soft-root folding 延后、接受 8,331 分量」；本设计推荐把外部可达非 root 提升为 root（分量数变为 8,331+N、closure.txt 不变、每分量仍单入口 D 体），但这是**对 8,331 目标单元形状的偏离**，需要父级确认是否允许，或是否改为先做 S4（会对 coverage / entry 基线造成返工）。**不能靠设计措辞掩盖**。
2. **入口缩表不是「删表行」，而是新增 D 控制流机制**：
   - 调用点 BAIL 匹配、root-resume tail transfer、动态 call/jmp 的 lookup+in-frame/musttail ladder、D→U/U→D 例外桥，都是当前 v13 D 体没有的形状（当前只有 status 0 本地 / 非零 HANDOFF；`:5633-5686`、`:6354-6382`、`:5831-5866`）。缺任何一条，缩表后运行期会走到 host miss 或丢帧 / 现场错误。实现成本与风险高；当前 sync-SEH / SEH 落点 / 回调路径都依赖 status/detail 语义，需要逐条验证（<待核>）。
3. **D 覆盖仍有 1,490 个非例外 skip（T0 派生）**：
   - T0 全分量 eligible=6,839 / skipped=1,492；扣掉 2 个 U-seh eligible 与 2 个 U-hook skipped ⇒ 目标 D：6,837 eligible / 1,490 skipped of 8,327。x87 / S5 / div / atomic / canonical 等仍阻塞（T0 直方图 `t0.md:170-187`）。目标 entry 表 / host D entry 形状在 coverage 未达标前无法 boot；C1b 不应伪装可验证。
   - 全分量直方图是当前 soft-root 模型上界；selection 翻转 11 行（`t0.md:191-198`），C2 若改变 selected 集合，分类会动。不要拿 1,332 根 329 skip 当 target 进度。
4. **U 例外 4 个组件当前是混合分量（168 entries）**：
   - 本设计保留整组件 U（168 表行，含 164 非 root）。ABI 旧目标 4 U 函数 / 10 entry 需要先拆混合分量（`aot-function-abi-design.md:2198-2201`），不在当前 8,331 分量 scope；因此当前目标表行数下界是 8,495（不是 5,506 或 5,504）。保留 168 行也是「U 例外引入大量非 root 宿主 entry」的剩余成本；若父级希望更小，需要把「mixed-component 拆分」纳入后续单元（会改分量 / closure 语义，需另单）。
   - 4 例外与目标单「无 U 体 / 无 kind」字面冲突：需在需求层面写明例外（本设计不改需求）；否则后续按目标单字面审查会判未达。
5. **support / IR 体积 / 22 MiB cap 未知**：
   - 全分量 D 会让 `emitProtoSupport` 给 8,327 个 D root 各发 `%g_*_in/_out`（16,654 行类型）并把 lookup switch 扩到 8,327 D roots + 168 例外 entries（当前只 1,003 selected roots；`:10340-10346`、`:10370-10385`）；support 固定在 part0。当前 ON split=8 max-part 21,376,838 B（`cb-target/design.md:48-49` 引用 U1 读数），cap 22 MiB（23,068,672 B）；删除 U 旧体/旧 wrapper 能省空间，但新增 7,000+ 分量 D 体 + part0 support 的最终总/最大份未知（<待核>）。若超 cap，需父级裁决 split / cap，不能静默放开。
   - T0 未做全量 D 发射（probe-only；`t0.md:293`、`:309`）；必须实测。
6. **运行时未知 / 非 root 动态目标**：
   - 51 个回调 EA 是当前静态/引擎值列表，不是运行期全集；dshow 42 是静态 vtable 并集（<待核>）。Route C 只保证 root EA；非 root/未知动态目标会在 `@lookup_entry`/host 表 miss 处响亮停（这是保留的诊断，不是可忽略缺口）。若运行期有回调 EA 实际不是分量 root，本设计不会自动使其成为 D 入口（需要后续 S4/root 策略）。用户「剩余回调 EA 自然成为 D 入口」的前提是这些 EA 仍是 root；当前已核 49 个全是 root（`cb-target/design-review.md:70-72`、`:83-87`），保持即可。
7. **U 例外→D / D→U 语义细节**：
   - `@lift_call_guest` 当前把任何 `next != ret_ea` 都返回 `kProtoHandoff`（`lift_abi.cpp:1215-1235`），且不做 BAIL|resume 匹配；U 例外调用 D 时若 D 返回 BAIL 到祖先 D 帧，需要将该路径改为可匹配 / 可传递，否则会被当成 HANDOFF 丢帧。U-seh / U-hook 的 call/tail call 站点、host hook 的 `%cpu` 注入、SEH 的 `cpu.eip` 落点都需逐站点核对（<待核>）。
   - `uCallCallee` 从旧体改到 `@lift_d_<target>` 是新语义（U→D 真调 D body，跨 canonical 同步），必须用 U 例外路径的 fixture / boot-240 / SEH 测试验证；当前 `lift-ud-gate` 的旧不变量正好相反，测试需同步改写。
8. **诊断 / 文本 / 测试锚面**：
   - `fault_state.cpp` / `memory.cpp` 的 `lift_cc_` 文本与 `tests/fault_report.cpp` 断言、`tools/mutate-check` 条目、split/ir-target/clousure_imm32 测试都以旧符号 / 旧 wrapper 行为前提；C1b 必须同步修改，且 `data/requirements` 锚点需 main 侧更新（§14.4），否则验收会红。
   - 不能把 `@lookup_entry` 也一起删掉：它仍是回调 / 动态 / 同步的诊断查找面；只删 wrapper 内的冗余 `lift_enter` 查询与正常路径的 kind 选择。

### `<待核>`（需要证据的问题）

- 34,161 entries 的精确 origin 直方图：call-return vs D21 vs folded JumpTableItem；4 例外 168 行的 origin 明细。需要 C1a probe（T0 只报 total / non-root；`t0.md:280-287`）。
- 全分量 D 选择下 `candidates-uref` 的 distinct target EA 数 / 是否都能提升为 root；哪些是真正的静态跨分量边、哪些是 devirt 可内化；以及动态 call/jmp 的非 root 目标全集（<待核>；C1a）。
- SEH landing / handler / catch continuation EA 中哪些不是 root（如 `0x4BB51C` 等是否可由 BAIL 匹配，还是需要 promote）；host hook / plugin init 之外的外部入口清单。当前只有 4 例外 / 已知 hook；SEH 全量 <待核>。
- 全 D final（含 4 例外）的 IR bytes / support bytes / part0 / max-part / split=8 是否 ≤22 MiB；需要 C2 覆盖后真实生成 + `--verify-split`（T0 probe 未发射；`t0.md:293`、`:309`）。
- U 例外 `@u_` 体与 `@lift_d_` 互调的语义测试（SEH/hook、BAIL、status 映射、%ret_ea / eip / 9 槽）；当前没有目标形状产物。
- 51 回调 EA 之外运行期动态回调全集（dshow 42 静态并集之外是否还有 vtable 实例 / 未知 EA）；未知 EA 会响亮停，不在 target 保证内。dshow / DDraw / mesh / winmm 真实 route 仍缺（dshow/locale 有 SAVE10；其它 <待核>）。
- `lift_proto_step` / `@lift_call_guest_sync` 的 HANDOFF 续接目标在缩表后是否全部是 root / 例外；若不是，sync 路径需要进一步处理（<待核>）。
- C1b 若 promote N 个 entry，新分量的 closure / root 归属、块的 claim 冲突收敛、pin FUNCTIONS/ROOTS 口径与测试基线变化；需实现前/后测量（<待核>）。
- 验证 `@lookup_entry` kind 1 只对 4 例外且 `lift_proto_sync_not_dabi` 对例外 / 非 root 仍响亮停；并确认不误伤回调同步路径（font/WndProc 当前 kind 0 正常）。

### 需要父级裁决的点

1. **外部可达非 root entry 的处置**：允许在 generator 内将其**提升为组件 root**（分量数 >8,331、closure.txt 不变、每分量单入口 D 体；推荐），还是要求**先做 S4**（会改变分量/entry 基线与 coverage，已声明延后），还是收紧 scope 接受「这些 D 非 root entry 仍保留派发表行 / 需要非 root D 进入」（与「无多入口 D 体 / 无额外 D entry 机制」冲突，不推荐）？
2. **目标 entry 口径**：在当前 8,331 分量 + 4 个 U 例外（168 entries）下接受 **8,495 + N** 的表行数（而不是 5,506）；5,506 只在 S4/function-only + 拆分 4 个混合 U 分量后才有意义。如果父级坚持 ≤5,506 作为 gate，必须先做 S4/混合分量拆分，C1/C2 顺序需重排。
3. **4 例外是否保持整组件 168 entry**：本设计按已批准 scope「4 个 U 组件保持 U、soft-root 延后」保留 168 行；若要求压到旧设计 10 entry，需要把 mixed-component split 纳入范围（当前未做）。
4. **C1b 控制流机制的纳入范围**：BAIL 匹配 / root-resume tail transfer / 动态 lookup ladder / U→D 改道是入口缩表的必要部分，需确认它们作为 C1b（或 C2 的前置）实现，而非留到 C3 后再说；否则 C1 只定义入口而无法真正缩表。
5. **需求/目标单文本修订**：确认在 `REQ-01M9TJX` 记录「除 4 个 U 例外」「诊断 kind/miss 保留」「entry 集与 5,506 的适用性」；否则目标单字面「无 U 体 / 无 kind」与已批准 scope 冲突，后续审计会红。
6. **split / cap**：若目标 all-D 实测 >22 MiB，是否允许调 split / cap（按目标单「测后再定」；本设计不静默改）。同时确认支持 part0 增长的形态可接受。
7. **产物表 / pin / pin 语义**：`LIFT_AOT_PIN_ENTRIES` 改为新表行数、`FUNCTIONS` 若 promotion 则变；这些 readout 变化是否需要在验收报告/需求里登记（本设计不改需求）。

---

## 附：本轮关键证据 / 只读检查

- T0：`docs/03-emulator/v13/cb-target/t0.md`（6,839/1,492；34,161/25,830/5,311/242；49 回调 33/16；4 例外）。
- 设计 / 复审：`docs/03-emulator/v13/cb-target/design.md`、`design-review.md`（M1–M9；4 U 例外 / entry 缩表 / host entry 缺失）。
- 当前 ON 日志：`docs/03-emulator/v13/u2-font/logs/on-build-aot-generated-cli.log:141,471-472`（specialized=1003 skipped=329；handoff dyn=396；tail droot=16 uref=225；soft-roots=7132；表中 `0x4BA6B0`/`0x4BA890` host hook skip `:289-290`）。
- 当前生成物：dev `out/aot/lift_pin.h:11-14`（1332/34161/8331；OFF split=8）；`.tmp/v13-s4b/on-repro/lift_table.inc`（当前 shape 逐行统计 34,161 / 8,331 / 25,830 / 5,311 / 242；4 例外 168 行含 164 non-root）。
- 当前代码：`src/gen/lift_gen.cpp`（partition `:2507-2561`, D21 `:2401-2459`, fold `:2754-2796`, dispatch `:2693-2699`, write table `:3487-3521`, pin `:3440-3485`, verify `:3652-3662,3704-3722,4036-4114`）；`src/gen/lift_gen_emit.cpp`（成员 `:2131-2157`, wrapper `:10947-11082`, support/lookup/enter `:10331-10409`, thunk `:10882-10945`, D→D `:5594-5686`, D→U `:5786-5809,5993-6049`, call guest `:4644-4663`, dynamic call/jmp `:5831-5866,6354-6382`, old body `:11830-11870`, split scans `:12873-13100`）；`src/aot/aot_dispatch.cpp:52-70,301-351`；`src/aot/aot_run.cpp:1170-1229`；`src/aot/aot_winmm.cpp:251-265`；`src/aot/lift_abi.h:420,1234`；`src/aot/lift_abi.cpp:1220-1238,1524-1546`；`src/core/seh.cpp:441-551`；`src/core/aot_hook_ea.h:26-34`。
- 目标/需求：`data/requirements/01M9TJXABC4XETHZWK6X9H229J.md:11-17,37-39,54-58`；`01M9TFPYF0ES3MT2QVAFP43GHA.md:9`；`docs/03-emulator/aot-function-abi-design.md:2044-2054,2182-2214,2662`。
- 本轮未跑：构建 / 生成 / 测试 / 游戏 / A/B；未改 `aot/closure.txt` / 需求 / 文档 / 产品代码。唯一写入 = 本文件。
