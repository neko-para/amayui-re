# D-ABI 支持 computed jump / 跳表：只读设计审计（路线 1）

> 审计日期：2026-12-14（本机）。只读审计：未改代码、未构建、未跑、未提交；只写 `.tmp/cjmp/`。
> `node tools/experience.mjs status` = `INACTIVE`（体验锁不存在）。
> ⚠ 读 `.ll` 时的版本口径：当前 `apps/emulator-lift/out` 是 **3,376 根 OFF 档**（`.tmp/v13-onmac/off-restore-final.build.log:184`），
> 不是新 closure ON 档；新 closure ON（1,332 根）没有留存 `.ll`。因此下面的 S1 `tab.site` 结论用旧 closure 的
> `--jmptab-audit`（`roots=3277`）作参照；新 closure 与旧 closure 的块数/表数同为 `74664 / 70`
> （`.tmp/v13-onmac/on-unsplit.build.log:805`），但**实装后必须用新 closure 重新跑 `--jmptab-audit` 复核**。

## 结论摘要

1. **`0x4B92F0` 需要哪条**：`0x4B9338 = jmp ds:jpt_4B9338[eax*4]`（跳表；S1 表 `0x4BA0DC n=13`，`tab.site=0x4B9338`）。要保住 D 体应做 **(B) D 体内跳表 devirt（local `switch`，default 动态 HANDOFF）**；**(A) 动态 HANDOFF** 只能把 computed-jump 的 `skip` 去掉，但 local case 会走 `HANDOFF → trampoline → pd_old → U 旧体`，丢掉 D 体收益。⚠ 只做 computed-jump 支持（A 或 B）**仍不能让 `0x4B92F0` 变 specialized**：同一新 root 里还有 4 个 S5 call 站点（`0x4B95D3` / `0x4B981E` / `0x4B9A02` / `0x4B9BA9`）会接着把它 skip；S4a 同步路径不能只靠本路线恢复。
2. **最小改法**：在 `emitTerminator` 的 `dabi_ && Op::Jmp && op0().kind != Imm` 分支，读 target SSA 后直接发已有的 `emitProtoHandoff(const std::string&, HandoffKind::Dyn)`（`emitProtoHandoffImpl` 内部已提交 9 槽 + eip 并返回 `{0x40000000, target}`）；若 `structure_.jmptab_devirt` 命中且 case 全 local，则先发 D 体内 `switch`（B）。`dabiUnsupportedReason` **不需要**改（它本来没有 `jmp` 判据；实际挡板是探针发射时 `emitTerminator` 的 `fail`）。
3. **风险**：WndProc 的 S5 call 缺口（4 处）会接替 computed jump 继续挡；A 的动态 target 必须是派发表入口或 shim 桩页，否则 trampoline 响亮停（与 U 路径 `lift_dyn` miss 同档）；A 一跳到非 root 本地块就转入同一分量的 U 旧体；B 要补 SSA 图边/phi 并把 `preds_` 对齐；当前 `jmptab_devirt` 只按 `tab.site` 建 key，另有 4 个「同表第二站点」根与 `4E7939`（item 全是 closure root）不受 B 覆盖（要靠 A 或扩展 key/把所有 item 进 D）。

## Q1 · 现状：computed jump 的 skip 判据与 74 个根

### Q1.1 判据在哪、怎么判

**结论先说**：`dabiUnsupportedReason` 里**没有** `computed jump` 判据；`protoDabiNeedsCpuReason` 里也**没有** `Op::Jmp` 判据。真正的挡板是 D 体发射器
`emitTerminator` 里的硬 `fail()`，由 P3.5 的「探针发射」捕获为 `skip` 原因。

- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:2350-2382` `FnEmit::dabiUnsupportedReason(bool closure)`：
  - 非闭包时只查「单 entry=root / 单 block / 末条为 `ret`」（`:2351-2359`）；
  - 查 intrinsic root / shim 桩页 / host-hook / plugin-init 块入口（`:2360-2365`）；
  - 查段寄存器操作数（`:2371-2375`）；
  - 查 `protoDabiNeedsCpuReason`（`:2376-2378`）。
  - **没有**任何 `Op::Jmp` 分支。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:11060-11104` `protoDabiNeedsCpuReason(const Insn&, bool closure)`：
  - `Op::Call`：非闭包返回 `guest call / shim / host call`；闭包返回 `nullptr`（`:11061-11065`，闭包由 `emitProtoCall` 接管）；
  - SSE / Packed / x87 / 停机类 / Div·Idiv / 原子 RMW / mem-dest shift / non-lock cmpxchg / `fs:`·`gs:`；**没有 `Op::Jmp`**。
- 真正判 `computed jump` 的代码：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:6289-6296`（`FnEmit::emitTerminator` 的 `case Op::Jmp`）：
  ```cpp
  const Operand& op = in.op0();
  if (dabi_ && op.kind != OpKind::Imm) {
      // 静态判据已经整类挡掉（computed jump）...（注释与实际不符，见下）
      fail("proto-dabi v1: computed jump is out of scope");
      break;
  }
  ```
  条件是 **`dabi_` 且 `Op::Jmp` 的操作数非立即数**，因此覆盖 `jmp reg`、`jmp [mem]`、`jmp [table+idx*4]`，但只针对 `jmp`。
- 该 `fail()` 进入 skip 的路径：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:11649-11678`（`--proto-dabi-skip-unsupported` 的不动点探针）构造 `FnEmit(..., probe_mode=true)`，`probe.run()` 发射体；`probe.failed()` 时把 `probe.failWhy()` 记进 `round_skips`（`:11671-11676`），最终进 `proto_dabi_skipped`。`probe_target.proto_dabi_skip_unsupported=false`（`:11656`）保证硬检查真的 fire。
- 因此注释 `lift_gen_emit.cpp:6292`「静态判据已经整类挡掉」是**过时/不准确**的：当前实际是「探针发射失败」这一动态/半静态分类（`dabiUnsupportedReason` 不挡它）。
- 其它控制转移：
  - `jcc`：x86 的 `Jcc` 没有寄存器/内存目标（只有相对立即数）；D 路径在 `emitJcc`（`:6170` 起）走 `localBlockEdge` / `protoExitTarget` / `tryProtoTailTransfer` / HANDOFF；**没有** computed-jump 判据。
  - `call reg/mem`：闭包下由 `emitProtoCall` 的 S5/D 分支处理，读 target 后 `emitProtoHandoff(dyn_target, HandoffKind::Dyn)`（`:5769-5799`，尤其 `:5798`）；非闭包被 `protoDabiNeedsCpuReason` 的 `Op::Call` 挡住。它的 skip 原因是 S5 的「resume 非派发入口 / 站点不匹配」等，不是 `computed jump`。

### Q1.2 74 个 skipped 根逐类

来源：`.tmp/v13-onmac/on-unsplit.build.log` 中 `computed jump is out of scope` 行共 **74** 行；根集合
`specialized=714 skipped=618 of 1332`（`:184`）。分类按每个根**首次**触发 fail 的站点（一个根内可能还有后续站点，见 Q1.3 的 WndProc 3 站点）。

| 类 | 数量 | 根 → 站点（代表性的全部根见附录） | 指令形态 / S1 表 | 当前 `jmptab_devirt` |
|---|---:|---|---|---|
| 跳表，命中 S1 `tab.site` | 4 | `0x418CC0@0x418CF8`、`0x4B92F0@0x4B9338`、`0x4E4BF0@0x4E4D48`、`0x4E78E0@0x4E7939` | `jmp [disp+idx*4]`；表 `418E00 n=9` / `4BA0DC n=13` / `4E4E2C n=4` / `4E7A50 n=4` | **3 个有 key（418CF8/4B9338/4E4D48）；4E7939 无 key**：四个 item `4E7A60/4E7A68/4E7A74/4E7A88` 都是 closure root（`aot/closure.txt:1017-1020`），`local=0`，devirt 表跳过该表 |
| 跳表，同表的非 `tab.site` 站点 | 4 | `0x4E7594@0x4E75AA`、`0x4E7B24@0x4E7B44`、`0x4E7B4C@0x4E7B76`、`0x4E7BE3@0x4E7BE3` | 表 `4E7620 n=4`（S1 `tab.site=0x4E7509`）、`4E7BEC n=4`（S1 `tab.site=0x4E7ABF`） | **无 key**：当前 map 只按 `tab.site` 建；B 需扩展或走 A |
| `jmp reg` | 2 | `0x48E620@0x48E62C`、`0x4BECD0@0x4BECDC` | `jmp eax`（虚表/函数指针尾跳） | 无表；只能 A |
| `jmp [mem]`，IAT 导入 thunk | 62 | 根 `0x4BC2A2…0x4BC332`（13 个）+ `0x5C302A…0x5C36C9`（49 个）；全部 `site==root` | `.lst` 折叠为 6 字节 `j_*`；代表字节 `FF 25 <abs>`（`jmp dword [IAT 槽]`） | 无表；只能 A，target 是 shim 桩 EA |
| `jmp [mem]`，`[reg+disp]` 虚表槽 | 2 | `0x5117FC@0x511831`、`0x51196D@0x511996` | 字节 `FF 60 1C` = `jmp dword [eax+1Ch]`；`UMSThreadProxy::InternalSwitchOut/InternalYieldToSystem`（折叠函数） | 无表；只能 A |
| **合计** | **74** |  |  |  |

补充：
- 这 74 个根中 **62** 个是整函数就是 `j_*` import thunk（站点 = 根）；**12** 个是「较大函数/分量内的站点」（上面 4+4+2+2 的跳表/虚表根）。按指令形态是 **8 跳表 / 2 `jmp reg` / 64 `jmp [mem]`**；按「是否跳表」是 **8 是 / 66 不是**。
- 62 个 `j_*` 的 target 是 IAT 槽里的 **shim 桩 EA**；A 把这个 EA 作为 `detail` 交给 trampoline 后，`aot_run.cpp:1035-1037` 的桩页分支会执行 shim。U 路径原来也是 `lift_dyn` 查表 miss 后把 EA 原样交回 trampoline（`lift_abi.cpp:828-848`），两者落点相同。
- 折叠函数（69 个）里除 62 个 `j_*` 外，还有 3 个函数起点：`4E78E0`（`_memcpy_0`，表站点 `4E7939`，但表 item 全是 closure root，见上表）、`5117FC`、`51196D`（后两者 `jmp [eax+1Ch]`）；另有 4 个根在 `_memcpy` / `_memcpy_0` 内部（`4E7594`、`4E7B24`、`4E7B4C`、`4E7BE3`）。

### Q1.3 `0x4B92F0` 属哪类；`0x4B9338` 是什么；表在不在 S1/ devirt

- `.lst`：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:294148`
  ```
  .text:004B9338 jmp ds:jpt_4B9338[eax*4] ; switch jump
  ```
  ⇒ **是跳表**（不是 `jmp reg` / `jmp [mem]`），`tab.ea=0x4BA0DC`、`n=13`、`src=B`。
- S1 `--jmptab-audit`：`.tmp/aot/jmptab-audit.out:46`
  `[jmptab] ea=0x004BA0DC n=13 ... site=0x004B9338 ...` ⇒ 表在 `jmptab` 识别面里。
- `jmptab_devirt`：当前旧 closure 的 U 旧体（`0x4B9331` 当时是独立 root）确实发出过函数内 switch（`.tmp/tail/s3-lift_aot.ll:2987505-2987522`，cases 到 `bb_4B95EC` 等；当时 `0x4B95CC` 还是独立 root，所以是 12 个 local case）。同一闭包/同一表在 U 产物上的 switch 还在 `apps/emulator-lift/out/aot/lift_aot.part04.ll:255605-255620`（当前 out 是 3,376 根，13 cases）。
- **新 closure 的一个重要细节**：`0x4B92F0` 的根内不止 `0x4B9338` 一个跳表：
  - `0x4B9869`：`jmp ds:jpt_4B9869[eax*4]`（表 `0x4BA210 n=9`，S1 `site=0x4B9869`，audit `:47`）；
  - `0x4B9C42`：`jmp ds:jpt_4B9C42[eax*4]`（表 `0x4BA234 n=11`，S1 `site=0x4B9C42`，audit `:48`）。
  旧 closure 里这三个站点分别落在独立根 `0x4B9331` / `0x4B984A` / `0x4B9869`（旧日志 `tail-s3.build.log:724/726/728`）；新 closure 只保留 `aot/closure.txt:688` 的 `0x4B92F0`，三个站点都在同一 root 内。**所以只修 `0x4B9338` 会在 `0x4B9869` 再失败一次**；A 的通用分支或 B 对三个 S1 站点都生效才行。

### Q1.4 旧 closure（切碎）下是否 specialized

数据（`.tmp/v13-onmac/`）：
- 旧 closure：`tail-s3.build.log:414` `specialized=2635 skipped=741 of 3376`；其中 `computed jump` 根 **79** 个。
- 新 closure：`on-unsplit.build.log:184` `specialized=714 skipped=618 of 1332`；`computed jump` 根 **74** 个。
- 交集：**71** 个根两版都是 computed-jump skip。
- 旧有、新没有的 computed 根 8 个：`4B9331, 4B984A, 4B9869, 4E4D48, 4E75A8, 4E7617, 4E7A47, 50302C`（大多是旧 closure 的切碎根）。
- 新有、旧没有的 computed 根 3 个：`4B92F0, 4E4BF0, 4E7594` —— 正是旧 closure 下 **specialized** 的 3 个根（旧日志没有它们的 skip 行）。
- 根因（行号）：
  - 旧 closure 有独立的 `indirect-entry` 根把 computed 站点隔离：`4B9331`（`.tmp/unsplit/old-closure.txt:1808`）、`4E4D48`（`:2761`）、`4E75A8`（`:2840`）。它们各自因 computed jump 被 skip；函数入口根 `4B92F0`（旧 `:1805`）、`4E4BF0`（旧 `:2742`）、`4E7594`（旧 `:2839`）不包含站点，所以 specialized。
  - 新 closure 删掉这些切碎根，站点回到函数 root 内；例如新 `aot/closure.txt:688` 只有 `0x004B92F0 # why: indirect-entry`、`:1007` 只有 `0x004E7594`、`:1021-1023` 是 `4E7B24/4E7B4C/4E7BE3`。
  - 因此不是「切碎把它们变成 indirect-entry 根」；**旧 closure 的额外 indirect-entry 根（切碎）恰好把站点隔离了；不切碎后站点并入函数根，才让函数根变成 computed-jump skip**。

## Q2 · 两种支持形状（IR 证据）

### (A) 最小：D 体内间接 `jmp` 发动态 HANDOFF

**现状签名/缺口**：
- `emitProtoHandoff(std::uint32_t target, HandoffKind)`（`lift_gen_emit.cpp:2645`、`:5260-5262`）与 SSA 重载
  `emitProtoHandoff(const std::string& target_ssa, HandoffKind)`（`:2650`、`:5264-5266`）**已经存在**。
- `emitProtoHandoffImpl`（`:5268-5319`）做的正是 D 体 canonical commit：
  - `call void @lift_proto_handoff(ptr %host, i32 <kind>)`（`:5278-5279`）；
  - 9 槽 store 到 `%st`（`:5280-5284`）；
  - `store i32 <target_operand>, ptr %st+36`（eip = target，`:5285`）；
  - 返回 `%g_<root>_out { status=0x40000000, detail=target, 9 slots }`（`:5306`、`:5314`）。
- `HandoffKind::Dyn` 已编号 **1**（`lift_gen_emit.h:288-297`），动态 `call reg/mem` 已经在用（`:5798`）。
- **已有 IR 形状（D 体动态 target，不是新发明）**：`.tmp/tail/s3-lift_aot.ll:93429-93466`（旧 closure D 构建，`@g_405730_s` 内）：
  ```llvm
  ; S5/D dynamic-call @ 40574B — HANDOFF dynamic target（本帧放弃）
  store i32 4216653, ptr %t36, align 1     ; 压返回地址 / guest 栈（call 语义；jmp 没有这段）
  call void @lift_proto_handoff(ptr %host, i32 1)
  %t37 = getelementptr i8, ptr %st, i64 0
  store i32 %t25, ptr %t37, align 4
  ...
  %t47 = getelementptr i8, ptr %st, i64 36
  store i32 %t29, ptr %t47, align 4         ; eip = 运行期 target
  %t48 = insertvalue %g_405730_out zeroinitializer, i32 1073741824, 0
  %t49 = insertvalue %g_405730_out %t48, i32 %t29, 1
  ...
  ret %g_405730_out %t58
  ```
  ⇒ 对间接 `jmp`，只要 `readValue(op)` 得到 target SSA，替换 `fail` 为 `emitProtoHandoff(target, HandoffKind::Dyn)` 即可；**不新增运行时原语**。

**语义 / 代价**：
- HANDOFF 后 wrapper `pd_handoff` 把 9 槽 + eip 从 canonical 写回 `%cpu` 并 `ret i32 detail`（`lift_gen_emit.cpp:10889-10909`）。trampoline 用 detail 作为下一个 EA（`aot_run.cpp:1166` 起；桩页先判 `:1035-1037`）。
- target 是本分量非 root 块（但必须是派发表入口）：entry wrapper 的 `%ea == root` 判据为假 ⇒ `pd_old` 调 `@lift_old_<root>`（`lift_gen_emit.cpp:10851-10856`）。闭包 D 分量**确实有**旧体：`has_old_body_ = dabi_ && dabi_closure_`（`:2149-2152`），old body 在 `:11711-11721` 发射。⇒ 语义正确，不是「非法入口」。
- target 是 root EA：wrapper 走 `pd_go` → D 体（可能再次进 D）。target 是派发表外的普通 EA：trampoline `lookup` miss → 响亮 `DecodeError`（`aot_run.cpp:1166-1196`）；这与 U 路径 `lift_dyn` miss 的落点同档（`lift_abi.cpp:828-848` 把 miss EA 交回 trampoline）。所以 A 的前提仍是 **target 是派发表入口或 shim 桩**；它不能凭空支持任意运行期块 EA。
- 代价：**一次 trampoline dispatch**（多一轮主循环；若 target 是非 shim 代码入口，会多一次 `lookup`/`hits`）+ 进入 U 旧体的可能性。U 路径的 `lift_dyn` 是尾调用且走 `lookupUncounted`（不记 trampoline 的 `lookups/hits`，只记 `lift_dyn_*`）；A 会让同一类跳转改走 trampoline 计数。
- 循环/语义差异：HANDOFF 放弃本 D 帧，不会「在同一帧内跳到本地块继续 D 体」。之后只有 guest 控制流再次被派发到 root 时才会回到 D 体；这不是新增的语义循环，只是 D→U→D 的多次切换，代价是额外 dispatch，语义应按 9 槽 + eip 的契约保持。需要实测核实「U 旧体 → D 体」的切换不会引入新的 `%ret_ea` 语义差异。
- **会不会把 D 体本地 switch 目标也变 HANDOFF**：只做 A 时**会**——任何间接 `jmp`（包括跳表）都 RETURN HANDOFF；本地 case 经 trampoline → `pd_old` → U 旧体。WndProc 的第一个跳表在函数前段，所以只做 A 会让它「进 D 体走一点点，然后整段退回 U」。这正是 (B) 的必要性。

### (B) 跳表 devirt：像 U 路径一样在 D 体发 `switch`

**U 路径现状（可复用的结构）**：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:6311-6342`（`emitTerminator` 的 `if (op.kind != OpKind::Imm)`）：
```cpp
const auto jt = structure_.jmptab_devirt.find(in.ea);
if (jt != structure_.jmptab_devirt.end() && !jt->second.empty()) {
    bool all_local = true;
    for (const auto item : jt->second)
        if (comp_.blocks.count(item) == 0) { all_local = false; break; }
    if (all_local) {
        ...
        add("switch i32 " + target + ", label %jmptab_fb_" + id + " [");
        for (const auto item : jt->second)
            add("i32 " + i32c(item) + ", label %bb_" + hexEa(item));
        put("  ]\n");
        put("\njmptab_fb_" + id + ":\n");
        add(r + " = tail call i32 @lift_dyn(ptr %cpu, i32 " + target + ")");
        add("ret i32 " + r);
        ...
    }
    ++stats_->jmptab_devirt_fallback;
}
```
**已有 IR 证据（U switch）**：旧 D 构建里 `0x4B9331` 是 skip 根，U 旧体在 `.tmp/tail/s3-lift_aot.ll:2987505-2987522`：
```llvm
switch i32 %t15, label %jmptab_fb_0 [
i32 4952895, label %bb_4B933F
...
]
jmptab_fb_0:
  %t16 = tail call i32 @lift_dyn(ptr %cpu, i32 %t15)
  ret i32 %t16
```
当前 out 的 `lift_aot.part04.ll:255605-255620` 是同一站点 13-case switch。

**D 体要改什么、为什么不能直接复制 U 段**：

1. **D 的默认边不能 `@lift_dyn`**：D 体没有 `%cpu`（参数是 `%host/%mem/%ret_ea/%g_<root>_in`），要用
   `emitProtoHandoff(target, HandoffKind::Dyn)` 结束 default 块；local cases 直接 `br label %bb_<item>`（或 `switch` 的 case labels）。
2. **块间值靠 phi，不靠 canonical store**：D 体 `flushBlockExit` 是空操作（`lift_gen_emit.cpp:3098-3101` 对 `dabi_` 直接 return），跨块值走
   `emitProtoPhi`（`:3491` 起；phi 例见 `.tmp/tail/s3-lift_aot.ll:14144-14146`），因此 D 的 switch 边必须是 **SSA 图的真实边**。
   - `buildSsaGraph` 的边唯一来源 `genBlockEdges`（`:3842-3867`），而 `genBlockEdges` 对任何非立即数 `Jmp` 只返回 `dynamic`（`:11386-11389`）⇒ **不会建 switch 目标块的前驱**。必须让 `buildSsaGraph` 看到 devirt 的 local case 边（或把 devirt 结论并进 `genBlockEdges`/同一份边源），否则 `preds_` 缺边、目标块 phi 不入、LLVM/clang 会报未定义或静默丢值。
   - 发射 switch 时对每个 local item 调 `noteGuestEdge(item)`（`lift_gen_emit.cpp:2847-2850`），保证 `edge_src_label_` 有当前 IR label；
     目标块是 `mustDispatchAt` / intrinsic / dropped 时不能直连，应让该表回退 A/HANDOFF（或把这些 case 单独走 HANDOFF）。
3. **mask / flags**：U 路径注释说「间接 jmp 的块出口 mask=0xFF、flags escape ALL」；D 体里 `blockExitGprMask` 返回 0xFF（`:3071-3084`）但 `flushBlockExit` 对 `dabi_` 不发射（`:3098-3101`），D 的 9 槽由 `emitProtoPhi` 传；`emitBlock` 对 `dabi_closure_` 在每个块出口都 `snapshotExit`（`:10188-10194` 附近）⇒ 本地 switch 边需要的是 `preds_`/`edge_src_label_`/`noteGuestEdge`，不是 canonical store。`--gpr-live-flush` 与 D v1 组合本就被 `run()` 拒绝（`:11134-11136`），不要靠它。
4. **devirt 结论的覆盖范围**：`foldJumpTableCaseRoots`（`lift_gen.cpp:2754-2806`）只把 `item_roots` 分量并回 site owner，`devirt` 的 key 是 `tab.site`；`JmpTab` 每个表只有一个 `site`（`lift_gen.cpp:783-801`，同表多站点取识别出来的那个）。所以：
   - 对 `418CF8/4B9338/4E4D48` 这些 `tab.site` 站点，B 可以直接用（旧 closure U IR 里分别见到 switch：`418CF8` 在 root `418CC0`、`4B9338` 在 root `4B9331`、`4E4D48` 在 root `4E4BF0`；当前 out 的 U 产物也有对应 switch）；
   - `4E7939` 虽是 `tab.site`，但四个 item 全是 closure root（`4E7A60/4E7A68/4E7A74/4E7A88`），`foldJumpTableCaseRoots` 不能合并 closure root ⇒ `local=0` ⇒ 当前 `jmptab_devirt` **没有** 4E7939 key（旧 U IR 里 root `4E78E0` 的 switch 是 `4E7BEC` 的，不是 `4E7939` 的）；它只能走 A。
   - 对同表第二站点 `4E75AA/4E7B44/4E7B76/4E7BE3`，当前 map **没有 key**；B 不生效（走 A）。要覆盖它们需把「表 → 全部站点」带出来并给每个站点建 local case 表（或让发射器按 table EA 反查），这是 B 的扩展项，不是当前结构白拿。
5. **WndProc 有 3 个表站点**（`4B9338/4B9869/4B9C42`）：B 的实现应当对同一 root 内所有 `jmptab_devirt` 站点统一生效（不要只对 `0x4B9338` 开特例）。这三个表的 item 里，new closure 仍有一个 closure root `4B99B7`（table `4BA210` 的 item；`4B95CC` 在 old 是 root、new 已删）⇒ 除该 case 外其余 item 可为 local，三个表应有 devirt key；`4B99B7` case 连同任何非 local 项走 default HANDOFF（旧 U switch 也如此）。仍以新 closure 的 `--jmptab-audit` + devirt 计数复核；若某表 key 缺失，A 仍能放行该站点（只是退回 U 旧体）。

## Q3 · skip 判据要怎么改才不漏

### Q3.1 哪个函数挡掉 74 个根 / 怎么放行

- 挡掉它们的不是 `dabiUnsupportedReason`，而是探针发射走到 `emitTerminator` 的 `fail()`（`lift_gen_emit.cpp:6294`）。所以：
  - `dabiUnsupportedReason` **不需要删除任何 `computed jump` 分支**（当前没有）；也不要「只把 skip 开关打开」——那个开关只决定不支持根是否退回普通 thunk，不会让 D 体发射成功。
  - 改 `emitTerminator` 的 `dabi_ && non-Imm Jmp` 分支：先尝试 B（全 local devirt），否则 A（动态 HANDOFF）。探针会因此通过，74 个根的 `computed jump` skip 消失（但 WndProc 会在 S5 call 站点继续失败，见 Q3.4）。
  - 非闭包（单根）模式不要放开：`dabiUnsupportedReason` 的单 entry / 单 block / 末条 `ret` 判据已经把含非立即数 `jmp` 的根挡在静态检查；`protoDabiNeedsCpuReason` 的 `Op::Call` 非闭包分支继续拒绝 guest call。
- 类放行边界：**只放行 `Op::Jmp` 的非立即数目标**。`jcc` 本来就是立即数目标（D 的 jcc 走现有 tail/HANDOFF）；`call reg/mem` 是 `Op::Call`，闭包下已经有 S5/D 的 dynamic HANDOFF（`:5798`），不要把它算进「computed jump」或放宽它的 `dispatchable(ret)` 判据。
- 运行期硬约束要保留：A/B 之后，运行期动态 target **仍然必须是派发表入口或 shim 桩**；生成期不能因为「代码里有 `jmp eax`」就假设 target 可派发。U 路径已经用 `lift_dyn` miss → trampoline 响亮停表达同一条前提，D 的 HANDOFF 不能放宽。

### Q3.2 `0x4B92F0` 需要哪条（跳表 / S1）

- `0x4B9338` 是跳表且 S1 已识别，且 `jmptab_devirt` 有 key（旧 closure U 旧体有 switch；新 closure 块/表计数相同，key 应在；需复核）。所以：
  - 只为了去掉 `computed jump` skip：A 就够；但 A 后 WndProc 的跳表 case 会退回 U 旧体。
  - 为了 D 体质量：用 **B**，且三个站点（`4B9338/4B9869/4B9C42`）都要走 B；只修 `4B9338` 不够。
  - **但二者都还不能让 WndProc 变 specialized**：见下条 S5 缺口。

### Q3.3 `call reg/mem` 是否算 computed jump

不算。闭包下 `emitProtoCall` 已按 S5/D 分支处理（`:5769-5799`）：非静态可解析的 `call reg/mem` 读 target SSA 后 `emitProtoHandoff(dyn_target, HandoffKind::Dyn)`；要求 `dispatchable(ret)`（call 的返回地址必须是派发表入口），否则 `fail`。非闭包仍被 `protoDabiNeedsCpuReason` 拒绝（`:11062-11063`）。所以本路线不需要另做「动态 call」；不要把 `call` 站点误列入 computed jump 的 skip 直方图。

### Q3.4 其它连带 skip（很关键）

新 closure 把 WndProc 的切碎根合并进 `0x4B92F0` 后，旧 closure 里下列 4 个**非 computed** 的 S5 skip 也会进入同一 root：

| 旧 closure 根 / 新 root 内 | 旧 skip（`tail-s3.build.log`） | 指令 |
|---|---|---|
| 旧 `0x4B931D`（新 `0x4B92F0` 内） | `:723` `call site 0x4B981E matches no migrated shape` | `0x4B981E call KillTimer` |
| 旧 `0x4B95CC`（新 `0x4B92F0` 内） | `:725` `call site 0x4B95D3 matches no migrated shape` | `0x4B95D3 call DefWindowProcA` |
| 旧 `0x4B9855`（新 `0x4B92F0` 内） | `:727` `call site 0x4B9BA9 matches no migrated shape` | `0x4B9BA9 call timeGetTime` |
| 旧 `0x4B99E0`（新 `0x4B92F0` 内） | `:729` `call site 0x4B9A02 matches no migrated shape` | `0x4B9A02 call GetForegroundWindow` |

⇒ 只实现 computed-jump 支持后，`0x4B92F0` 的预期 skip 原因会从 `computed jump` 变成上述 S5 call 站点（按 EA 顺序首个是 `0x4B95D3`）；它仍然不是 D 入口，**S4a 同步路径仍响亮停**。这几个是 S5 的迁移缺口（其中 `timeGetTime` 还有 clock 快路径问题，需按 S5 逐槽另裁），不属于 computed-jump 路线；本审计不展开其实现。

## Q4 · 影响 / 顺序 / 守卫

### Q4.1 预期 specialized 与规模

- **A（通用动态 HANDOFF）** 放行 74 个 computed-jump 根中的 **73** 个（实测前粗估；WndProc 仍被 4 个 S5 call 阻挡）：全闭包 `specialized=714 → ≈787`、`skipped=618 → ≈545`；`computed jump` 原因应**全部消失**（包括 WndProc 也不再以该原因 skip）。`0x4B92F0` 仍 skip（S5），所以 **S4a 不恢复**。
- **A + B**：73 个仍 specialized；其中 `418CC0`/`4E4BF0` 的 local case 留在 D；`4B92F0` 虽有 devirt key 但尚被 S5 挡，要等 Commit C 才 specialized、其 local case 才在 D；`4E78E0@4E7939` 与 4 个 secondary-site 表根仍由 A 处理（不经过 B switch）。
- **A + B + S5 4 个 call 站点迁移**：`0x4B92F0` 才 specialized；全闭包 `specialized=788`、`skipped=544`（粗估，仍以构建实测为准）；S4a 的入口判据 `@lookup_entry(0x4B92F0).kind == 0` 才满足。
- S4a 的入口判据链：`@lift_call_guest_sync` 查 `@lookup_entry(%callee)` 并要求 kind==0（`lift_gen_emit.cpp:10370-10375`）；`@lookup_entry` 只列 `proto_dabi_eas`（`:10282-10296`），被 skip 的根不在其中 ⇒ kind=-1 落 `cs_bad` → `@lift_proto_sync_not_dabi`（`:10398`）。所以 `0x4B92F0` skip 时 S4a 必然响亮停；只有 C 完成后 kind=0。
- 代码尺寸/table lookups（机制，不估墙钟）：
  - A：每个执行的间接 `jmp` 回 trampoline 一次；若 target 是非 shim 代码入口，会多一次 `lookup`/`hits`；若 target 是 shim 桩，先走 `aot_run.cpp:1035-1037` 的桩页分支（不再查表）。D 体本身多一个 HANDOFF 出口块（`@lift_proto_handoff` + 9 store + eip store + 10 insertvalue + ret）；已 specialized 的分量同时仍发 U 旧体，所以 `.ll` 尺寸增加不是替换。
  - B：每个表站点的 D 体多一个 `switch`（local case 数 = `jmptab_devirt` 的 local 数，WndProc 三个站点分别最多 13/9/11 项），local 跳转不再走 trampoline；default 仍 HANDOFF。多前驱 case 还会多 phi 行；U 旧体的同站点 switch 仍然存在，所以代码总量增加而非减少。
  - A 的动态 HANDOFF 不新增派发表行；WndProc 三个表的 case 已经是 D21/旧体入口（`lift_table.inc` 有对应行），B 只是让它们留在 D 内。

### Q4.2 分提交步骤

1. **Commit A（必需，最小）**：`emitTerminator` 的 `dabi_` 间接 `jmp` 分支改为动态 HANDOFF（`readValue(op)` + `emitProtoHandoff(target, HandoffKind::Dyn)`），删除 `fail`；更新 `:6292` 的过时注释。新增/扩展合成夹具验证「间接 `jmp` 的 D root 不再 skip，且 D 体 IR 含 `@lift_proto_handoff(..., i32 1)`」。验证：构建日志无 `computed jump` skip；`proto-dabi: specialized/skipped`；`proto-dabi-handoff-sites` 的 `dyn` 桶增加；`lift-gen --check` 仍 PASS；boot-240/SAVE10 指纹不变（先不做 B/S5）。
2. **Commit B（质量/收益）**：D 体对 `structure_.jmptab_devirt.find(in.ea)` 且 case 全 local 的站点发 `switch`（default 走 A 的 HANDOFF）；把 local case 边补进 `buildSsaGraph`（`genBlockEdges` 的 dynamic 之外），按 case 调 `noteGuestEdge`，并对 `mustDispatchAt`/intrinsic/dropped 做回退保护。验证：非 WndProc 的 exact-site 且**有 devirt key** 的表根（`418CC0/4E4BF0`）D 体出现 `switch`、default 为 `lift_proto_handoff`（`4E78E0@4E7939` 无 key，仍走 A，不要拿它做 B 的正向断言）；U 旧体 switch 仍在；`@lift_dyn` 站点数在 D 体下降。**WndProc 需 Commit C 后才能看到 D 体 switch**。
3. **Commit C（恢复 0x4B92F0 / S4a）**：S5 call 站点迁移（至少 `0x4B95D3 DefWindowProcA`、`0x4B981E KillTimer`、`0x4B9A02 GetForegroundWindow`、`0x4B9BA9 timeGetTime`，以及发射顺序中可能更早的站点）；按 S5 逐槽入单 / 快路径另裁。验证：`skip 0x4B92F0` 消失、`@lookup_entry(0x4B92F0).kind=0`、boot-240 的 `sync-call` 出现 WM_CREATE/WM_SIZE，SAVE10 回到 `sync-call=42 ok=42 stop=0`（以实际路由为准），`sync-call-stop=0`。
4. **可选 Commit B2**：把「表 → 所有站点」带出并为 secondary-site 四根建 devirt key；在此之前它们由 A 的动态 HANDOFF 支持，已不再 skip，只是不在 D 体内走 switch。不要把它和 WndProc 的 S5 迁移混在一条提交里。

### Q4.3 守卫（能红的形状）与验证

- **建议的守卫 = 生成期形状夹具**（不是「当前数字」）：
  - 仿 `lift-proto-rep-lifted`（`apps/emulator-lift/CMakeLists.txt:1576-1608`，`tests/proto_rep_lifted.cpp`，`tools/make-rep-pe.mjs`）加一个合成 PE：
    * 根内一条 `jmp eax`（或 `jmp [abs IAT]`），以闭包多根方式 `--proto-dabi`；
    * 断言 generator 不 skip、`specialized` 包含该根、D 体 IR 含 `call void @lift_proto_handoff(ptr %host, i32 1)`。
    * 若把 `emitTerminator` 的 `fail` 装回去，构建日志会重新出现 `computed jump is out of scope`，测试应红（这正是「带 computed jump 的根不再 skip」的可复核形状）。
  - 同夹具加跳表站点（合成表 + local case），断言 D 体 `@g_<EA>_s` 里有 `switch i32` 且 default 调 `@lift_proto_handoff`；去掉 devirt 分支或把 `fail` 放回 → 红。该守卫守的是「D 内 switch 不丢 local case / 不非法跳 U」这类静默语义/覆盖后果，优先于一个会随闭包变化的计数断言。
- **读数验证（不是 test）**：
  - 全闭包构建 log：`rg -n 'proto-dabi: specialized=|computed jump is out of scope|proto-dabi-handoff-sites|skip 0x4B92F0' <build.log>`；期望 `computed jump` 为 0、`dyn` 桶非 0、`0x4B92F0` 的 skip 原因若还在应是 S5。
  - `--jmptab-audit`（新 closure）：复核 `site=0x4B9338` / `0x4B9869` / `0x4B9C42` 三个表行及 `site=...`；`lift-gen --check` 的 `blocks/tables` 不退化。
  - 运行时：`LIFT_PROTO_DABI_STATS=1` 的 `sync-call`/`sync-call-ok`/`sync-call-stop`；boot-240 与 SAVE10 的指纹（`stop @ EA`、frames、arena 三元组、table misses）逐位不变；`sync-call-stop` 掉到 0 前先确认 `@lookup_entry`。
  - 注意 `test:mutation` 按 §5.3/§16 默认不加；如果给上面的夹具加 mutation 条目，只能以「恢复 `fail` 或删 switch 分支是否让该形状测试红」为实测，不要用 `lookup(hits)` 等归因读数加条目。

### 路线 2（独立复核，仅一句）

路线 2（D-ABI 入口面与 closure root 解耦 / entry-only / 选集解耦）与用户裁决「不引入多入口 D 体 / EA 分发」冲突，**不可行**。

## 分提交步骤（摘要，便于执行）

1. **A**：D 体间接 `jmp` → `readValue` + `emitProtoHandoff(..., Dyn)`；删 `fail`、改注释；合成夹具守卫。预期 73 个 computed 根变 specialized，但 `0x4B92F0` 因 S5 仍 skip。
2. **B**：D 体 `jmptab_devirt` local-case `switch`；补 `buildSsaGraph`/`preds_`/`noteGuestEdge`；对 `mustDispatchAt`/intrinsic/dropped 保护。验证非 WndProc 的 exact-site 表根。
3. **C**：4 个 WndProc S5 call 站点迁移（含 `timeGetTime` 快路径另裁）；再验 `0x4B92F0` D 入口与 S4a。
4. **B2（可选）**：让同表 secondary sites 也进 devirt 表（4 根）；否则它们靠 A 动态 HANDOFF。

## 命令与证据附录

### A. 本次实际跑过的只读命令 / 读数

```bash
node tools/experience.mjs status
# INACTIVE —— 体验锁不存在

rg -n "computed jump" apps/emulator-lift/src/
# lift_gen_emit.cpp:6292 注释、:6294 fail（唯一 computed-jump 文案）

rg -n "proto-dabi: specialized=|computed jump is out of scope" .tmp/v13-onmac/on-unsplit.build.log
# :184 specialized=714 skipped=618 of 1332；computed jump 行 74 条

node .tmp/cjmp/analyze.mjs
# roots 74；site form counts {jmp table:3, jmp reg:2, ...}（折叠函数需另行按 .lst 查）
node .tmp/cjmp/compare.mjs
# 71 oldCj/newCj 交集；old-only 8；new-only 3 = 4B92F0/4E4BF0/4E7594
node .tmp/cjmp/collapsed.mjs
# 62 个 j_* import thunk; 3 个折叠函数起点; 9 个根在更大折叠函数内（其中 4 个在 _memcpy/_memcpy_0）
```

（分析脚本在 `.tmp/cjmp/`；`roots74.json` 是逐根结果，`compare.json` 是旧/新对照。）

### B. `.lst` / 字节 / 表审计证据

```bash
rg -n "044B9338|004B9338" corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
# .text:004B9338 jmp ds:jpt_4B9338[eax*4] ; switch jump

for ea in 0x4E75AA 0x4E7939 0x4E7B44 0x4E7B76 0x4E7BE3 0x511831 0x511996; do
  node tools/disasm.mjs --at --ea $ea --bytes 12
done
# 4E75AA FF 24 95 20 76 4E 00 = jmp [edx*4+4E7620]（表 4E7620）
# 4E7939 FF 24 95 50 7A 4E 00 = jmp [edx*4+4E7A50]
# 4E7B44 FF 24 95 EC 7B 4E 00 = jmp [edx*4+4E7BEC]
# 4E7B76 FF 24 95 EC 7B 4E 00 = jmp [edx*4+4E7BEC]
# 4E7BE3 FF 24 95 EC 7B 4E 00 = jmp [edx*4+4E7BEC]
# 511831 FF 60 1C = jmp dword [eax+1Ch]
# 511996 FF 60 1C = jmp dword [eax+1Ch]
node tools/disasm.mjs --at --ea 0x4BC2A2 --bytes 6
# 004bc2a2 FF 25 80 D0 51 00 = jmp dword [IAT]（j_* import thunk 代表）
node tools/disasm.mjs --at --ea 0x5C302A --bytes 6
# 005c302a FF 25 A8 D0 51 00 = jmp dword [IAT]
```

```bash
rg -n "site=0x004B9338|site=0x004B9869|site=0x004B9C42|site=0x004E7939|site=0x004E75AA|site=0x004E7B44|site=0x004E7B76|site=0x004E7BE3" .tmp/aot/jmptab-audit.out
# 4BA0DC n=13 site=4B9338；4BA210 n=9 site=4B9869；4BA234 n=11 site=4B9C42；
# 4E7A50 n=4 site=4E7939；4E7620 n=4 site=4E7509；4E7BEC n=4 site=4E7ABF
# （注意：4E75AA/4E7B44/4E7B76/4E7BE3 不是各自表的 tab.site）
```

### C. closure 对照 / 旧 specialized / WndProc 的 4 个连带 S5 skip

```bash
rg -n "4B92F0|4B9331|4E4D48|4E75A8|4E7594|4E4BF0" .tmp/unsplit/old-closure.txt
# 旧：1805=4B92F0, 1808=4B9331; 2742=4E4BF0, 2761=4E4D48; 2839=4E7594, 2840=4E75A8

rg -n "0x004B92F0|0x004E7594" apps/emulator-lift/aot/closure.txt
# 新：688=4B92F0, 1007=4E7594；旧的 4B9331/4E4D48/4E75A8 已不在新 closure

rg -n "skip 0x4B931D|skip 0x4B9331|skip 0x4B95CC|skip 0x4B9855|skip 0x4B99E0|skip 0x4B984A|skip 0x4B9869" .tmp/v13-onmac/tail-s3.build.log
# :723/:725/:727/:729 是 4 个非 computed 的 S5 call skip；:724/:726/:728 是 computed skip
# 新 closure 下这些根并入 0x4B92F0（on-unsplit.build.log:462 只有根 skip）

rg -n "skip 0x4B92F0" .tmp/v13-onmac/on-unsplit.build.log
# :462 computed jump @ 0x4B9338

rg -n "proto-dabi: specialized=|computed jump" .tmp/v13-onmac/tail-s3.build.log | tail -3
# 旧：specialized=2635 skipped=741 of 3376；computed 计 79 行级
```

### D. IR 片段（只读）

- D 动态 target / HANDOFF 形状：`.tmp/tail/s3-lift_aot.ll:93429-93466`（`@g_405730_s`；`call void @lift_proto_handoff(ptr %host, i32 1)`、9 槽、eip、`status=0x40000000`、`detail=target`）。
- D 多块 phi：`.tmp/tail/s3-lift_aot.ll:14144-14146`（`@g_401000_s`，`phi i32` 的 incoming 是 `bb_401000` / `bb_401019`）。
- 旧 closure U 旧体的跳表 switch：`.tmp/tail/s3-lift_aot.ll:2987505-2987522`（`switch i32 %t15, label %jmptab_fb_0`，default `@lift_dyn`）。
- 当前 out 的 U switch（3,376 根 OFF 档，非新 closure）：`apps/emulator-lift/out/aot/lift_aot.part04.ll:255605-255620`（`4B9338` site，13 cases）。
- D wrapper / pd_old：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:10839-10909`；`has_old_body_`：`:2149-2152`；old body 发射：`:11711-11721`。
- D canonical commit：`apps/emulator-lift/src/gen/lift_gen_emit.cpp:5268-5319`。

### E. 建议的验证命令（本轮未构建/未跑）

> 沿用 `.tmp/v13-onmac/iterate.sh` 的 ON 形状（`--roots .tmp/v13-onmac/roots/prefix-1332.txt`，`--skip=on`，`--split 1` 或 8；cache 会带 `LIFT_AOT_PROTO_DABI_FILE=...`、`LIFT_AOT_PROTO_DABI_SKIP=ON`、`LIFT_AOT_SPLIT=...`）。这里只列判据命令，不估墙钟：

```bash
# 全闭包 ON 构建（由 iterate.sh 生成 .build.log）
rg -n 'proto-dabi: specialized=|computed jump is out of scope|proto-dabi-handoff-sites' <label>.build.log
rg -n 'skip 0x4B92F0|skip 0x4B9869|skip 0x4B9C42' <label>.build.log
rg -n 'lift-gen --check: roots=1332.*tables=70' <label>.build.log
```

```bash
# 新 closure 的表识别复核（只读 audit）
rg -n 'site=0x004B9338|site=0x004B9869|site=0x004B9C42|site=0x004E75AA|site=0x004E7BE3' <jmptab-audit.out>
```

```bash
# 路由（boot-240 与 SAVE10；命令形状见 .tmp/cb-migration/plan.md §D）
rg -n 'RegisterClassExA|CreateWindowExA|ShowWindow|sync-call=' <on-unsplit>.log
# 期望 C 之后：sync-call 出现 WM_CREATE/WM_SIZE，sync-call-stop=0；
# SAVE10 期望回到 sync-call=42 ok=42 stop=0（旧 closure 并集档读数；以新 closure 实测为准）
```

### F. 74 根全集（按首次失败站点分类）

- **跳表 / 命中 S1 tab.site（4；其中 4E7939 无 devirt key）**：`0x00418CC0@0x00418CF8`、`0x004B92F0@0x004B9338`、`0x004E4BF0@0x004E4D48`、`0x004E78E0@0x004E7939`
- **跳表 / 同表非 tab.site（4）**：`0x004E7594@0x004E75AA`、`0x004E7B24@0x004E7B44`、`0x004E7B4C@0x004E7B76`、`0x004E7BE3@0x004E7BE3`
- **`jmp reg`（2）**：`0x0048E620@0x0048E62C`、`0x004BECD0@0x004BECDC`
- **`jmp [mem]` / `[reg+disp]`（2）**：`0x005117FC@0x00511831`、`0x0051196D@0x00511996`
- **`jmp [mem]` / IAT import thunk（62）**：

```
0x004BC2A2@0x004BC2A2 0x004BC2A8@0x004BC2A8 0x004BC2AE@0x004BC2AE 0x004BC2B4@0x004BC2B4
0x004BC2C0@0x004BC2C0 0x004BC2C6@0x004BC2C6 0x004BC2CC@0x004BC2CC 0x004BC2D8@0x004BC2D8
0x004BC2F6@0x004BC2F6 0x004BC308@0x004BC308 0x004BC31A@0x004BC31A 0x004BC320@0x004BC320
0x004BC332@0x004BC332 0x005C302A@0x005C302A 0x005C3036@0x005C3036 0x005C3048@0x005C3048
0x005C304E@0x005C304E 0x005C308A@0x005C308A 0x005C3090@0x005C3090 0x005C309C@0x005C309C
0x005C30A2@0x005C30A2 0x005C30AE@0x005C30AE 0x005C30C6@0x005C30C6 0x005C30CC@0x005C30CC
0x005C30D2@0x005C30D2 0x005C30D8@0x005C30D8 0x005C31F8@0x005C31F8 0x005C31FE@0x005C31FE
0x005C3204@0x005C3204 0x005C3222@0x005C3222 0x005C3264@0x005C3264 0x005C3270@0x005C3270
0x005C328E@0x005C328E 0x005C329A@0x005C329A 0x005C32A0@0x005C32A0 0x005C32B8@0x005C32B8
0x005C32FA@0x005C32FA 0x005C3444@0x005C3444 0x005C3474@0x005C3474 0x005C347A@0x005C347A
0x005C3480@0x005C3480 0x005C3486@0x005C3486 0x005C3492@0x005C3492 0x005C3498@0x005C3498
0x005C34C2@0x005C34C2 0x005C34E6@0x005C34E6 0x005C34F2@0x005C34F2 0x005C34F8@0x005C34F8
0x005C34FE@0x005C34FE 0x005C3504@0x005C3504 0x005C3579@0x005C3579 0x005C35B5@0x005C35B5
0x005C35BB@0x005C35BB 0x005C366F@0x005C366F 0x005C3675@0x005C3675 0x005C367B@0x005C367B
0x005C3681@0x005C3681 0x005C3687@0x005C3687 0x005C3693@0x005C3693 0x005C36BD@0x005C36BD
0x005C36C3@0x005C36C3 0x005C36C9@0x005C36C9
```

> 备注：`4E78E0` 是折叠函数 `_memcpy_0` 的起点；`4E7594/4E7B24/4E7B4C/4E7BE3` 在 `_memcpy` / `_memcpy_0` 内部；
> `5117FC/51196D` 是折叠的 UMSThreadProxy 方法。`roots74.json` 中有逐根 `enclosing`/`siteEnclosing` 字段。

### G. 边界

- 未改 `apps/**`、`data/**`、`docs/**`、`corpus/**`、`out-user/`；未构建、未跑游戏、未 commit、未 kill。
- 只新增/修改 `.tmp/cjmp/` 下的分析脚本与本文件。
