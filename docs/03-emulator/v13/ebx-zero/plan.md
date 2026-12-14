# ebx = 0 @ `lift_cc_0045A540` —— 只读审计（2026-12-14）

- 对象现场：`.tmp/m4/ring.md` / `.tmp/m4/fault-block-m3b.txt`（`fault ea 0x55B` · `block=lift_cc_0045A540` ·
  `eip=004EA519` · `ebx=00000000` · 派发环尾 = `004E7D2C → 0045A540`）。
- 生成物（**唯一**被读的 `.ll`）：`.tmp/v13-full/split1/lift_aot.ll`
  （**185,475,417 B** · sha256 `536d7154f7cf3b23a9ef61c9a7fcb65f539b554efaada1d33e59ee595fd51ac0`；ON 档全闭包
  `specialized=2635 skipped=741 of 3376`，`LIFT_AOT_GPR_LIVE_FLUSH=OFF`）。
- 反汇编：`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`；源码：`apps/emulator-lift/src/gen/lift_gen_emit.cpp` ·
  `src/aot/{lift_abi.cpp,guest_state.h,aot_run.cpp}` · `src/core/fault_state.cpp`。
- 边界：⛔ 没有改任何产品代码 / `out/` / `out-user/` / `data/**` / `docs/**` / `corpus/**`；⛔ 没构建、没跑游戏、
  没 commit、没杀进程；只新建了本文件。全部读数为**静态**（`.ll` / `.c` / `.lst` 文本），没有新跑读数。

---

## 结论摘要

1. **最可疑的一步**：`bb_45A522` 的 in-frame `call i32 @lift_cc_4E6DB8` **拿回的不是"正常返回"而是 HANDOFF**
   （`lift_cc_4E6DB8` 的 `pd_handoff`：把 proto-ctx 的 **9 槽整份**写回 `%cpu`，返回 `0x4E7D0D`）。U 调用方走
   `emitCallReturnCheck` ⇒ `invalidateRegs()` + `ret i32 <next>` 上抛，**对 canonical 的 ebx 没有任何"我的值"的再提交点**
   ⇒ 从这一刻起 `%cpu` 的 9 槽（含 ebx）**完全由被调 D 体/下游决定**。
2. **支持证据**：① `emitProtoWrapper` 的 `pd_handoff`/`pd_ok` 恒做 **9 槽 ctx→cpu**（`lift_gen_emit.cpp:10327+`）；
   ② `emitCallReturnCheck` = `invalidateRegs()` + `ret i32 %r`（`:5052-5066`）；③ `dabiCommitAndReturn` 的 **status 0 只写 eip**
   （`:10169-10210`），9 槽靠 thunk `th_live` 写回 ctx；④ `protoLiveOutSlots()` 在闭包档 **恒返回 0..8 全 9 槽**
   （`:10158-10167`）；⑤ U 体调用点只 `flushRegs()`（**只写 dirty**）⇒ `bb_45A522` 里**没有** `store … %st+12`。
3. **缺的那条读数**：**"`0x45A540` 被派发时 `cpu.r[3]` 是 0 还是有效值"**。静态上本链被看过的 3 个 D 体
   （`g_4E6DB8_s` / `g_4E7D0D_s` / `lift_old_4E7D0D`）**都把 ebx 原样带过**，所以 0 不在这些 D 体里；要定死是
   (a) `_malloc`（U）的 `pop ebx`、(b) `0x45A571` 的 in-frame `sub_4745A0`（**D 体**）9 槽回写、还是 (c) 更早的某次
   D 体回写，必须靠**逐派发寄存器快照**（派发环加一槽）或 `--until 0045A540` 停住读 `cpu.r[3]`。

> ⚠ **必须先纠正两处前提（会影响"谁把 ebx 变 0"的定位）**
>
> 1. **`0x45A53B` 的 callee 不是 `0x4E7D0D`，是 `0x4E6DB8`**：`.lst` `0x45A53B` 是 `call ??_U@YAPAXI@Z`
>    = `operator new[](uint)` = **`0x4E6DB8`**（11 B · `COLLAPSED`）。`0x4E7D0D` 是 **`operator new(uint)`**（0x7F B ·
>    `COLLAPSED`），它是 `0x4E6DB8` 里那条 `call` 的 callee。IR 里也确实是
>    `call i32 @lift_cc_4E6DB8(…, i32 5139896)`（`5139896 = 0x4E6DB8`），**没有** `@lift_cc_4E7D0D` 出现在
>    `lift_cc_459F40` 里（`@g_4E7D0D_s` 的调用者只有 3 处 + 它自己的 thunk，见附录 A2）。
> 2. **`fault ea 0x55B ≠ 0x584`**：`bb_45A540` 的第一条 `mov [ebx+584h], eax` 在 `ebx=0` 时算出的 EA 是 **`0x584`**，
>    不是 `0x55B`（`0x584` 与 `0x55B` 相差 `0x29`）。⇒ **"0x45A540 入口 ebx 已经是 0" 与 "fault 就是那条 store"
>    这两个断言不能同时成立**。要么 ebx 在 `0x45A540` 入口**不是** 0（0 是这一跳内部更晚才出现的，比如
>    `0x45A571` 的 `call sub_4745A0` 返回之后），要么 fault 不是 `[ebx+584h]`。**这一条本身也需要读数**（本单不据此下结论）。
>    另：`.lst` 全文件 **0 处 `55Bh`** ⇒ `0x55B` 不是任何静态 `+55Bh` 位移，只能来自计算地址或宿主侧写。

---

## Q1 · 调用形状（`0x45A53B` 那条 `call operator new[]`）

**形状 = 宿主 in-frame `call i32 @lift_cc_<owner>(%cpu, %mem, <目标EA>)`**（老 U-ABI 形状），**不是** `@lift_proto_handoff`
/ `@lift_proto_step`，**也不是** in-frame 到 callee 的 D 体（`@g_*_s`）。

- 发射器：`src/gen/lift_gen_emit.cpp:5750` `pushValue(i32c(ret)); recordExitMaskIfStats(); flushRegs();` →
  `:5768` `%r = call i32 @<owner>(ptr %cpu, ptr %mem, i32 <target>)` → `emitCallReturnCheck(r, ret)`。
  （`0x45A53B` 是静态目标、非 shim 桩、非钩子点、owner 已知 ⇒ 进这条 `host_caller_ok` 分支。）
- `.lst`：`0x45A540` 的**上一块**是 `0x45A522`（`0x45A53B` 不是块首，所以 **`bb_45A53B` 不存在**；
  `rg -n 'bb_45A53B' lift_aot.ll` = 0 命中）。包含那条 `call` 的块是 `bb_45A522`（EA 0x45A522 的 `mov [ebx+580h], eax` 起）。
- `.lst` `0x45A53B`：`call ??_U@YAPAXI@Z ; operator new[](uint)`；`.lst:381640` 的
  `.text:004E6DB8 ; [0000000B BYTES: COLLAPSED FUNCTION operator new[](uint).]` ⇒ **callee = 0x4E6DB8**。

**`.ll` 原文（`lift_cc_459F40` 的 `bb_45A522` 尾部，`.tmp/v13-full/split1/lift_aot.ll:1244976-1244992`）：**

```llvm
1244976:   store i32 %t5426, ptr %t5403, align 4          ; %st+0  (eax)
1244977:   %t5434 = getelementptr i8, ptr %st, i64 8
1244978:   store i32 %t5418, ptr %t5434, align 4          ; %st+8  (edx)
1244979:   store i32 %t5429, ptr %t5427, align 4          ; %st+16 (esp)
1244980:   %t5435 = sub i32 %t5429, 4
1244981:   %t5436 = zext i32 %t5435 to i64
1244982:   %t5437 = getelementptr i8, ptr %mem, i64 %t5436
1244983:   store i32 4564288, ptr %t5437, align 1         ; push 返回地址 0x45A540 到 guest 栈
1244984:   store i32 %t5435, ptr %t5427, align 4          ; esp -= 4
1244985:   %t5438 = call i32 @lift_cc_4E6DB8(ptr %cpu, ptr %mem, i32 5139896)   ; 5139896 = 0x4E6DB8
1244986:   %t5439 = icmp eq i32 %t5438, 4564288          ; 4564288 = 0x45A540（正常返回判据）
1244987:   br i1 %t5439, label %s7_ok_51, label %s7_esc_51
1244988: s7_esc_51:
1244989:   ret i32 %t5438                              ; 不是 0x45A540 ⇒ 原样上抛（本单走的就是这一臂）
1244990: s7_ok_51:
1244991:   br label %bb_45A540
1244992:
1244993: bb_45A540:
```

**特化判定（`0x4E7D0D` 那次）**：

| 分量 | `define @g_<EA>_s` | 说明 |
|---|---|---|
| `0x4E6DB8`（`operator new[]`） | **在**（`.ll:4223764`） | D 体 |
| `0x4E7D0D`（`operator new`） | **在**（`.ll:4251006`） | D 体 |
| `0x4EA519`（`_malloc`） | **不在** | **U 体**（`lift_cc_4EA519` 是纯 `switch`，无 `pd_go`/`pd_old`） |
| `0x4745A0`（`sub_4745A0`） | **在**（`.ll:1579067`） | D 体 |
| `0x459F40`（本函数） | **不在** | U 体（ON 档 skip：x87） |

**`g_4E6DB8_s` 的"返回"是 HANDOFF，不是 `dabiCommitAndReturn`**（`.ll:4223764-4223819`）：

```llvm
4223764: define %g_4E6DB8_out @g_4E6DB8_s(ptr %host, ptr %mem, i32 %ret_ea, %g_4E6DB8_in %ins) #0 {
...
4223795:   %t17 = getelementptr i8, ptr %st, i64 12
4223796:   store i32 %t16, ptr %t17, align 4        ; ebx = in(3)（原样带过）
...
4223809:   %t25 = getelementptr i8, ptr %st, i64 36
4223810:   store i32 5143821, ptr %t25, align 4      ; eip = 0x4E7D0D
4223811:   %t26 = insertvalue %g_4E6DB8_out zeroinitializer, i32 1073741824, 0   ; status = 0x40000000 = HANDOFF
```

⇒ **调用形状的三段**：
`bb_45A522`（U）--in-frame `call @lift_cc_4E6DB8`--> `lift_cc_4E6DB8` `pd_go` → `lift_proto_host` → `lift_enter`
→ `@g_4E6DB8` thunk → `@g_4E6DB8_s` → **D 体直接 HANDOFF 到 `0x4E7D0D`**（`{0x40000000, 0x4E7D0D}`）→ `pd_handoff`
（9 槽 ctx→cpu + eip）→ 返回 `0x4E7D0D` 给 `bb_45A522` → 与 `0x45A540` 不等 → `ret i32 0x4E7D0D` 交回 trampoline
→ 环里出现 `ea=004E7D0D src=lifted`。

> 注：`lift_cc_4E6DB8` 的 `pd_go` 是 `lift_proto_host(cpu)` → 9 槽 cpu→ctx → `lift_enter(host, mem, eip, ea)`；
> `lift_enter`（`.ll:13257`）按 `lookup_entry(ea)` **只认 D（kind 0）**，`en_u` 直接 `lift_entry_miss`。
> 所以 **U 分量只能从 trampoline 认（`aot_run.cpp` 的 `lookup(ea) → lift_cc_<root>`），D 分量可以从 U 调用点的
> `lift_cc_*` 里嵌套进 `lift_enter`** —— 这是本单"同一帧里 U 与 D 混着跑"的结构来源。

---

## Q2 · 调用点有没有把 `ebx` 落进 canonical

**答：U 体的调用点不重写 ebx（它只 `flushRegs()` 写 dirty 槽）；ebx 在 `bb_45A522` 是"从 canonical 读到 SSA、
没写过、不脏"，所以 `%cpu+12` 的 store 一条都没有 —— 但也不需要（进入该块时它刚从 `%cpu+12` 读出）。
真正的语义问题是反向的：调用返回后，canonical 被 callee 的 9 槽回写替换，而 caller 不再恢复自己的值。**

**调用点代码（`lift_gen_emit.cpp`）**

```cpp
2900: void FnEmit::flushRegs(std::uint8_t gpr_flush_mask) {
2901:     for (int i = 0; i < 9; ++i) {
2902:         if (!reg_dirty_[i]) continue;          // ★ 只写 dirty
...
2933: void FnEmit::syncBeforeHostCall() { flushTick(); flushRegs(); }   // 宿主 helper 用；本 call 不调它
...
5750:     pushValue(i32c(ret)); recordExitMaskIfStats(); flushRegs();     // ★ 调用点就这一条 flush
5768:     %r = call i32 @<owner>(ptr %cpu, ptr %mem, i32 <target>)
5769:     emitCallReturnCheck(r, ret);
...
5052: void FnEmit::emitCallReturnCheck(const std::string& r, std::uint32_t resume) {
5055:     invalidateRegs();                     // 缓存全丢（此后寄存器只认 %st）
...
5065:     add("ret i32 " + r);                   // s7_esc：上抛
```

**生成物证据（`bb_45A522` = `.ll:1244941-1244991`）**：

```text
$ awk 'NR>=1244941 && NR<=1244992' .tmp/v13-full/split1/lift_aot.ll | rg -n 'store .*%st|call i32 @lift_cc_4E6DB8'
  (只有)
  36:  store i32 %t5426, ptr %t5403, align 4     ; %st+0  eax
  38:  store i32 %t5418, ptr %t5434, align 4     ; %st+8  edx
  39:  store i32 %t5429, ptr %t5427, align 4     ; %st+16 esp
  45:  %t5438 = call i32 @lift_cc_4E6DB8(...)
  ⇒ 没有 `store … %st+12`（ebx）的任何一行
```

（`%t5443 = load i32, ptr %t5442` / `gep %st,12` 在 `bb_45A540` 是**读**，见 Q3。）

**为什么 OFF 没事**：OFF 档 `dabi_ == false`（没有 `--proto-dabi*`），**没有任何 D 体**，所有分量（含 `operator new` /
`operator new[]` / `_malloc`）都是 U 体：
- callee 的 `ret` 出口是 `flushRegs()` + `ret i32 <resume>`（`emitRet` / `emitEdge`），**只写自己 dirty 的槽**；
- `lift_cc_*` 的 `pd_*` 分支在 OFF 形态里不存在（U 体的 `lift_cc_*` 就是 `switch(ea)` 的本体）⇒ **canonical 不会被
  9 槽整份替换**；ebx 是 callee-saved，guest 自己的 `push ebx` / `pop ebx` 把它还原成**同一个值**，没动的槽则
  在 `%cpu` 里保持 caller 的值。
- 对比 ON：`operator new[]` 变成 **D 体**，它的出口（无论 `ret` 还是 HANDOFF）都把 **9 槽**写回，`lift_cc_4E6DB8`
  的 `pd_handoff` 再把这 **9 槽** full-copy 回 `%cpu`。**"整份替换"这个形状只在 ON 出现。**

---

## Q3 · 中块入口怎么恢复寄存器

**函数从 `switch i32 %ea` 的对应 case 开始跑（`bb_<EA>`），不回根重跑；live-in 全部从 canonical（`%st == %cpu`）读。**
**这条链上唯一能把 ebx 变成 0 的静态可见步骤，是"某次派发前 canonical 的 ebx 已是 0"；而 canonical 的所有写点都列在下面。**

**入口形状（`emitProtoWrapper`，`lift_gen_emit.cpp:10327+`；生成物 `.ll:1238214` 起）**：

```llvm
1238214: define i32 @lift_cc_459F40(ptr %cpu, ptr %mem, i32 %ea) #0 {
1238215: entry:
1238216:   %st = getelementptr i8, ptr %cpu, i64 0
1238218:   %t0 = getelementptr i8, ptr %cpu, i64 1656      ; insns 计数器
1238219:   switch i32 %ea, label %bad [
1238220:     i32 4562752, label %bb_459F40
...
1238258:     i32 4564288, label %bb_45A540
...
1238263:   ]
1238264: bad:
1238265:   call void @llvm.trap()
```

⇒ 以 `EA = 0x45A540` 派发时，直接进 `bb_45A540`；**根块 `bb_459F40` 不会执行**（根里的
`.lst:00459F53 push ebx` / `00459F54 mov ebx, ecx` 因此**不会**重放 —— 否则 ecx=0 恰好会得到 ebx=0，
但这条路上它在 `%st+12` 是"读后 push"，不是"写"）。

**`bb_45A540` 的 live-in（`.ll:1244993-1245000`）**：

```llvm
1244993: bb_45A540:
1244994:   %t5440 = getelementptr i8, ptr %st, i64 0
1244995:   %t5441 = load i32, ptr %t5440, align 4      ; eax  ← %cpu+0
1244996:   %t5442 = getelementptr i8, ptr %st, i64 12
1244997:   %t5443 = load i32, ptr %t5442, align 4      ; ebx  ← %cpu+12   ★ 唯一来源
1244998:   %t5444 = add i32 1412, %t5443               ; 1412 = 0x584
1244999:   %t5445 = zext i32 %t5444 to i64
1245000:   %t5446 = getelementptr i8, ptr %mem, i64 %t5445
...
1245002:   store i32 %t5441, ptr %t5446, align 1       ; mov [ebx+584h], eax
```

⇒ **ebx 只能来自 `%cpu+12`**；该块内没有写 ebx（`.lst:0045A540-0045A56D` 无 `mov ebx, …`）。

**这条链上对 `%cpu`（canonical）写 9 槽/某槽的点，逐个列出（`.ll` + 源码）**：

| # | 点 | 写什么 | 对 ebx 的影响 |
|---|---|---|---|
| 1 | `bb_45A522` 的 `flushRegs()` | dirty 槽（eax/ecx/edx/esp） | **不写**（`.ll:1244976-1244984`） |
| 2 | `lift_cc_4E6DB8` 的 `pd_handoff`（`.ll:4223947-4223988`） | **9 槽 ctx→cpu** + eip | `ctx[12]` = `g_4E6DB8_s` 写的 `in(3)` |
| 3 | `lift_cc_4E7D0D` 的 `pd_go` | 9 槽 **cpu→ctx**（不写 cpu） | — |
| 4 | `g_4E7D0D_s` `bb_4E7D24`（`.ll:4251110-4251130`） | 9 槽 **ctx** + eip=0x4EA519 | `ctx[12] = %p3 = in(3)`（原样带过） |
| 5 | `lift_cc_4E7D0D` 的 `pd_handoff` | 9 槽 ctx→cpu + eip | 同上 |
| 6 | `lift_cc_4EA519`（`_malloc`，U）`bb_4EA519` | `push ebx`（**guest 栈**，非 canonical） | 不直接写 `%st+12` |
| 7 | `_malloc` 的出口 `bb_4EA5AA`（`.ll:4304730-4304755`） | `store %t471, %st+12`（**pop ebx**） | ★ **唯一从 guest 栈写回 ebx 的点** |
| 8 | `lift_old_4E7D0D`（U 体）`bb_4E7D2C` | 只有 eax/esp/flags；**该函数 0 处 `%st+12`** | 不碰 ebx |
| 9 | `lift_cc_459F40` 的 `bb_45A540` | 只读 `%cpu+12` | — |

⇒ **静态上，2/4/5 都把 ebx 原样带过（`in(3)` → `out(5)` / `%p3`）；8 不碰 ebx；7 是"从 guest 栈 pop 回来"的唯一写点。**
如果 ebx 在 `0x45A540` 派发时是 0，只可能是：**(a) 6 压进去时就已经是 0**（不可能，那前面 `[ebx+580h]` 会先炸）、
**(b) 7 pop 到了被改写的栈槽**（≈ 0）、或 **(c) 某次没列到的 D 体回写（例如 `0x45A571` 的 in-frame `sub_4745A0`）把它写成 0**。
**这三者静态分不开**（缺逐派发/逐返回的寄存器读数）。

**要看的那条读数（最便宜 → 最重）**：
1. `--until 0045A540`（dev 控制层 `--until`，`aot_run.cpp` 的 `devBoundaryAfterPump`）停在派发前，读 `cpu.r[3]`；
   若 0 ⇒ 损失在**上游**；若非 0 ⇒ 0 是 `0x45A540` 这一跳**内部**出现的（下一步查 `0x45A571` / `0x45A576`）。
2. 反之用 `--until 0045A571` / `--until 0045A576` 把三跳夹住。
3. 结构性诊断（一次性、可重复）：**派发环 `DispatchRingEntry` 加一个 `ebx` 槽**（或 `{ebx, esp}`），
   读一次就知道"哪一次派发时 ebx 从有效值变成 0"（代价见"候选修复方向"）。

---

## Q4 · 与 D-ABI 的关系（最重要）

**特化名单（`.ll` 的 `define` 逐个核）**

| 分量 | 档 | `.ll` 依据 |
|---|---|---|
| `operator new(uint)` `0x4E7D0D` | **D** | `@g_4E7D0D_s` `.ll:4251006` |
| `operator new[](uint)` `0x4E6DB8` | **D** | `@g_4E6DB8_s` `.ll:4223764` |
| `_malloc` `0x4EA519` | **U** | 无 `@g_4EA519_s`；`@lift_cc_4EA519` 是纯 `switch`（`.ll:4304057`） |
| `sub_4745A0` `0x4745A0` | **D** | `@g_4745A0_s` `.ll:1579067` |
| `sub_459F40` `0x459F40` | **U** | skip：x87（`fld` @ `0x45A149`；`logs/m1-generate.stderr` 的 `skip 0x… proto-dabi: x87 …`） |

> ⚠ 与任务书的"ON 全闭包：`operator new` / `operator new[]` / `_malloc` 哪些被特化"对照：**前两个 D，`_malloc` 仍是 U**。

**D 体的返回路径（两种）**

```llvm
; ---- status 0（正常 ret）：只写 eip，GPR 11.. 由 thunk 的 th_live 从 out payload 落回 ctx ----
10169: void FnEmit::dabiCommitAndReturn(...)
    ...
    const std::string ok = tmp();
    add(ok + " = icmp eq i32 " + target + ", %ret_ea");
    ...
    put(lab_ok + ":\n");                       ; P2b-2 / M4：只写 eip
    add("store i32 " + target + ", ptr " + eip_g + ", align 4");
    ...
    put(lab_commit + ":\n");
    const std::vector<int> outs = protoLiveOutSlots();
    for (const int i : commit_slots) add("store i32 " + v + ", ptr " + stGep(i) + ", align 4");  ; 9 槽 → ctx
```

```cpp
10158: std::vector<int> FnEmit::protoLiveOutSlots() const {
10159:     std::vector<int> outs;
10160:     if (dabi_closure_) {
10161:         for (int i = 0; i < 9; ++i) outs.push_back(i);   // ★ 闭包档恒 9 槽
10162:         return outs;
10163:     }
```

```llvm
; ---- wrapper（旧 ABI `lift_cc_*`）的 HANDOFF / OK 臂：9 槽 ctx→cpu ----
10327: void FnEmit::emitProtoWrapper()
    ...
    put("pd_handoff:\n");
    for (int slot = 0; slot < 9; ++slot) {
        add(v + " = load i32, ptr " + protoGep(host, 4 * slot) + ", align 4");
        add("store i32 " + v + ", ptr " + protoGep("%cpu", 4 * slot) + ", align 4");
    }
    add("ret i32 " + dt);
    ...
    put("pd_ok:\n");
    for (int slot = 0; slot < 9; ++slot) { ... 9 槽 ctx→cpu ... }
    add("ret i32 " + v);
```

**回答"caller（U 体）的续接点是否仍按 U 体 call 返回的假设处理 canonical？"**
**是 —— 而且这正是语义级根因候选的机制：**

1. **U 调用方**（`lift_gen_emit.cpp:5750-5771`）：`pushValue(ret)` → `flushRegs()`（只写 dirty）→
   `call @lift_cc_*` → `emitCallReturnCheck` ⇒ `invalidateRegs()`（**自己的 SSA 缓存全丢**）→
   要么 `br bb_<resume>`（"callee 已把现场写回"），要么 `ret i32 <next>` 上抛。
   → 对 U 调用方来说，**canonical 的 9 槽就是"callee 写回后的 9 槽"**，它自己的 in-frame 寄存器值没有第二条恢复路。
2. **D 被调方**：无论 `ret`（status 0，靠 thunk `th_live`）还是 HANDOFF，**最终都把 9 槽写满 canonical**
   （`protoLiveOutSlots()` 恒 9 槽 + wrapper `pd_*` 恒 9 槽 full-copy）。
   ⇒ **D 体的 9 槽回写确实会把 caller 的 in-frame 寄存器覆盖成 D 体自己的 live-out**，没有"只写 dirty"这一层保护。
   D 体自己的 live-out 若在某个槽上 ≠ caller 的值（D 体的入口 payload/SSA 错、或该槽是"没碰过"取入口值而入口值不对），
   caller 的 canonical 就被静默改写，**下一块 `load %st+12` 读到 0**。
3. **所以 ON 相对 OFF 的语义差是**：OFF = "U callee 只写它 dirty 的槽，ebx 靠 guest 自己的 push/pop 还原"；
   ON = "D callee **无条件写满 9 槽**（含 ebx）" —— 两档对 canonical 的假设不同源，**混档（U caller + D callee）
   之间没有"谁的 ebx 算数"的仲裁**。本链的 `lift_cc_4E6DB8`/`lift_cc_4E7D0D` 正是这种混档（U body 里发 `lift_cc_*`，
   callee 是 D 体、且第一次返回就是 HANDOFF）。

**两侧证据（发射器 / runtime）**

- 发射器：`emitProtoWrapper` 的 `pd_handoff`/`pd_ok` 9 槽 loop（`:10327+`）；`emitCallReturnCheck` 的
  `invalidateRegs()` + `ret i32`（`:5052-5066`）；`dabiCommitAndReturn` status 0 只写 eip（`:10169-10210`）；
  `protoLiveOutSlots` 闭包恒 9（`:10158-10167`）；U 调用点 `flushRegs()` 只写 dirty（`:2900`、`:5750`）。
- runtime：`lift_proto_host`（`lift_abi.cpp:1018`）返回**每线程单例 `g_proto_host`**（`HostCtx`，`state` 在 +0）——
  所以"ctx"不是私有的 per-call 缓冲；`lift_enter`（`.ll:13257`，`lift_abi.cpp` 侧 `lookup_entry` 判据）只认 kind 0 → D；
  `lift_cc_*` 的 `pd_go` 每次 `cpu→ctx` 9 槽 + `pd_*` 每次 `ctx→cpu` 9 槽。
  ⚠ 因为 ctx 是**单例**，任何一次嵌套（含 `lift_old_*` / `rep_bulk` / `shim shell` / 另一个 `pd_go`）都会动同一个 `state`；
  这是"9 槽来源"的另一类风险，值得在修复方向里一并核。

---

## 候选修复方向（只写方向与代价，⛔ 不改代码）

1. **给 U→D 的跨界出口加仲裁**（最贴合本单形态）
   - 方向：让 U 调用点在 `call @lift_cc_*` 之后、`emitCallReturnCheck` 之前，**保留自己的 live 寄存器集合**；
     正常返回时用 caller 的 live 值覆盖回去（或只让 callee 写它"确实改过"的槽，而不是 9 槽 full-copy）。
   - 代价：要区分"正常返回"与"HANDOFF 上抛"（现在两条共用 `invalidateRegs()` 的同一臂）；
     emitter 要记录调用点 live set，每站点多若干 store；回归面 = 2635 个 D 体 × 所有 wrapper 的 9 槽契约。
     **这是语义级改动，应另开单走 §6 准入门。**
2. **D 体出口的 9 槽来源改为"按槽取：动过的用 SSA，没动过的显式带入口值"**（`protoLiveOutSlots` 已恒 9，
   但 `dabiCommitAndReturn` 里"空 cache ⇒ `v1EntryValue`"这条 fallback 的输入是 `%g_in` 的 entry 值；
   如果 entry 值本身是 `zeroinitializer` 传进来的，就会写出 0）—— 先**核** 3 个 D 体（`g_4E6DB8_s` /
   `g_4E7D0D_s` / `g_4745A0_s`）的 `%g_in` 构造点与 `%ins` 取值，确认有没有"入口值 0"。
   - 代价：小（只核 + 必要时改 fallback 判据；但要重跑生成期硬检查）。
3. **不改语义、先加诊断（推荐第一步）**：派发环 `DispatchRingEntry` 加 `ebx`（或 `{ebx, esp}`）快照。
   - 依据：现在环只有 `{ea, src}`，回答不了"哪一次派发时寄存器变了"；fault 报告的 `block` 是"最近派发块"而不是
     "寄存器快照点"（`aot_run.cpp:775` 的 `fault_site.block_ea = &ea`）。
   - 代价：`+4~8 B/项`、`2 条 store/派发`（环 32 项），只在诊断路径；不满足 §10 三问不配门禁。
4. **若是 `_malloc`（U）的 `pop ebx` 读坏栈**：方向 = 核 shim 侧 guest 写（报告里 `access: WRITE 0x0012F894`
   是**shim 侧记录**）与 `_malloc` 帧布局是否相邻；并核 `bb_4EA519` 的 `push ebx` / `bb_4EA5AA` 的 `pop ebx`
   在"经 `pd_*` 回写、经 trampoline 再派发"这条路上是否配对。
   - 代价：中等；需要一条 `--until` / 快照读数先确认。
5. **不要**：为"不崩"把 D-ABI 根集缩小 / 关特化 / 改 `SKIP` —— 只绕开症状，且 `105` 根已经绿，说明差异不在规模而在
   "U↔D 混档"这一层（这是推断，不是读数）。

---

## 附录：命令与读数

### A1 · 现场与生成物身份
```bash
sed -n '1,200p' .tmp/m4/ring.md                        # 现场 / 32 格派发环 / 最后 shim=HeapAlloc(id=26,next=004EA564)
cat .tmp/m4/fault-block-m3b.txt                        # 逐行同 m2/m3
shasum -a 256 .tmp/v13-full/split1/lift_aot.ll         # 536d7154f7cf3b23a9ef61c9a7fcb65f539b554efaada1d33e59ee595fd51ac0
stat -f '%N %z B' .tmp/v13-full/split1/lift_aot.ll     # 185475417 B
grep -a -E '^proto-dabi: specialized=' .tmp/v13-full/logs/m1-generate.stderr   # specialized=2635 skipped=741 of 3376
grep -a 'proto-dabi:   skip' .tmp/v13-full/logs/m1-generate.stderr | head -5    # 形状：`skip 0x… proto-dabi: <reason> …`
```

### A2 · Q1（call 形状 / 特化 / HANDOFF）
```bash
L=.tmp/v13-full/split1/lift_aot.ll
rg -n 'bb_45A53B' "$L"                                   # 0 命中（0x45A53B 不是块首）
sed -n '1244941,1244993p' "$L"                           # bb_45A522 尾部：push 0x45A540 → call @lift_cc_4E6DB8 → s7_esc ret
rg -n '^define .*@lift_cc_4E6DB8|^define .*@g_4E6DB8_s' "$L"   # 4223764 / 4223892
sed -n '4223764,4223820p' "$L"                           # g_4E6DB8_s: store eip=5143821 + status 1073741824（HANDOFF）
rg -n '^define .*@g_4E7D0D_s' "$L"                       # 4251006（在 ⇒ D 体）
rg -n '^define .*@g_4EA519_s' "$L"                       # 0 命中（_malloc 仍 U）
rg -n 'g_4E7D0D_s' "$L"                                  # 仅 5 行：定义 + 4 个调用（3 个 D→D 站 + 自己的 thunk）
```
`.lst`：
```bash
F=corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
rg -n '\.text:0045A5[0-5][0-9A-F]\b' "$F" | sed -n '1,40p'   # 0x45A522 mov [ebx+580h],eax … 0x45A53B call ??_U@… 0x45A540 mov [ebx+584h],eax
rg -n '\.text:004E6DB8\b' "$F"                               # 381640: operator new[](uint) 11 B COLLAPSED
rg -n '\.text:004E7D0D\b' "$F"                               # 381857: operator new(uint) 7F B COLLAPSED
```

### A3 · Q2（调用点不写 ebx）
```bash
awk 'NR>=1244941 && NR<=1244992' "$L" | rg -n 'store .*%st, i64 12|store .*%t54'   # ebx 槽 store = 0 行
sed -n '5745,5772p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # pushValue → flushRegs → call @<owner> → emitCallReturnCheck
sed -n '2900,2942p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # flushRegs 只写 reg_dirty_[i]
sed -n '5052,5067p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # invalidateRegs + ret i32 %r
grep -E '^LIFT_AOT_GPR_LIVE_FLUSH' apps/emulator-lift/out/CMakeCache.txt   # BOOL=OFF（口径：只过滤内部边，且缺省关）
```

### A4 · Q3（入口 / live-in）
```bash
sed -n '1238214,1244941p' "$L" | head -30   # lift_cc_459F40 entry: %st=%cpu, switch i32 %ea → bb_<EA>
sed -n '1244993,1245003p' "$L"              # bb_45A540: load %st+12 (ebx) → add 1412 → store
rg -n '^define .*@lift_enter' "$L"          # 13257：lookup_entry(ea)；kind 0=D(en_d) / 1=en_u=miss
sed -n '13257,13272p' "$L"                  # lift_enter switch
```

### A5 · Q4（9 槽 / 特化 / dabi 出口）
```bash
sed -n '10158,10167p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # protoLiveOutSlots: dabi_closure_ ⇒ 0..8
sed -n '10169,10260p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # dabiCommitAndReturn（status0 只写 eip）
sed -n '10327,10422p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # emitProtoWrapper: pd_handoff/pd_ok/pd_bail 9 槽 loop
sed -n '10262,10326p' apps/emulator-lift/src/gen/lift_gen_emit.cpp   # emitProtoThunk: th_live 写 out payload
sed -n '1010,1030p' apps/emulator-lift/src/aot/lift_abi.cpp          # lift_proto_host = 每线程单例 + updateGuestFaultState
sed -n '60,115p' apps/emulator-lift/src/aot/guest_state.h            # HostCtx.state @+0 = GuestRegs(8×u32)+eflags+eip
```

### A6 · 本链的 9 槽写点（`.ll` 行号）
```text
4223947 / 4223988   lift_cc_4E6DB8  pd_handoff（9 槽 ctx→cpu + ret i32 %t125=0x4E7D0D）
4251110..4251135    g_4E7D0D_s bb_4E7D24  commit（9 槽 ctx + eip=0x4EA519，status=0x40000000）
4251611+           lift_cc_4E7D0D  pd_handoff / pd_ok（9 槽 ctx→cpu + ret i32）
4304086..4304095    lift_cc_4EA519 bb_4EA519  push ebp / push ebx（guest 栈）
4304730..4304755    lift_cc_4EA519 bb_4EA5AA  store %t471 → %st+12（pop ebx）+ ret i32
```
（`.ll` 里 `lift_old_4E7D0D` 区间 `4250638..4251006` 内 `ptr %st, i64 12` = **0 处**）

### A7 · 本单没做
- ⛔ 没有跑任何新读数（无 `--until` / 无新快照 / 无重建）；所有结论是文本静态推的，**未验证**。
- ⛔ 没有改产品代码 / `out/` / `out-user/` / `data/**` / `docs/**` / `corpus/**`；没有创建 `.gitignore` 之外的跟踪文件。
- ⛔ 没有 kill 任何进程（本单未起进程；未跑 `node tools/experience.mjs status`，因为没有"动手杀"这一步）。
- ⚠ 唯一未解释的矛盾：`fault ea 0x55B` 对不上 `[ebx+584h]` 的 `0x584`（见"结论摘要"的注）。这条要等读数，
  不要在修复里当成"ebx 写错"的判据。
