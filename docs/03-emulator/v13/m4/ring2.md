# M4 · 派发环加 ebx/esp 入口快照 + 全闭包 M3 重跑

- 日期：2026-12-14（Asia/Shanghai）
- 仓库：`main`，HEAD = **`eb8301f1`**（A 段提交；工作树干净）
- 构建树：`apps/emulator-lift/out`（唯一）
  - A 回归时 = OFF 产品形状（`LIFT_AOT_PROTO_DABI` / `_FILE` 空，`SPLIT=8`，`INSTRUMENT/DEV_CONTROL/WATCH=ON`）
  - B 段临时 = ON（`--split 1` + `prefix-3376.txt` + `SKIP=on`）；收工已 `--restore-off` 回 `SPLIT=8` / 两个 DABI cache 空
- 目标现场：`lift_cc_0045A540`；B 段仍是同一个 fault（`fault ea 0x55B`、`ebx=0`、`eax=00FFFFFF`、`ecx=0`、
  `edx=3`、`esi=00803CEC`、`edi=0012F898`、`esp=0012F86C`、`block=lift_cc_0045A540`）。
- 本轮唯一新增读数：环里每格多了 `ebx` / `esp`（派发入口的 `cpu_` live 值）。

---

## A 改动

一条提交 **`eb8301f1`** `feat(lift): 派发环加 ebx/esp 入口快照（32 项，+8 B/项）`，只含 2 个产品文件
（⛔ 无需求树 / docs / data / corpus / `out-user/`）：

| 文件 | 位置 | 改动 |
|---|---|---|
| `apps/emulator-lift/src/aot/aot_host.h` | `AotHost::DispatchRingEntry` | 加 `std::uint32_t ebx` / `std::uint32_t esp`（+8 B/项；环 32 项）；同步注释到 `{ea, src, ebx, esp}` |
| `apps/emulator-lift/src/aot/aot_run.cpp` | `AotHost::run` 写环处（`cpu_.eip = ea` 旁边） | 写 `ring_slot.ebx = cpu_.r[3]`（ebx）与 `ring_slot.esp = cpu_.esp()`（`X86::r` / const 访问器，见 `src/core/x86.h:182`、`:326`、`:334`） |
| 同上 | `AotHost::writeDispatchRing`（decode-error 与 guest fault **共用**的这一份 writer） | 每格格式改为 `ea=%08X src=%s ebx=%08X esp=%08X`；⛔ 未改 `r.detail`、未改其它段落 |

- 缺省**开**；`AMAYUI_DISPATCH_RING=0` 关（沿用原开关）。成本：+8 B/项（32 项 +256 B）；每派发 2 次 load + 2 次 store
  （原 ea/src 的 2 store 之外）。⛔ 未做其它优化。
- 两条 dump 路径（decode-error / guest fault）共用 `writeDispatchRing`，因此格式同源；fault 的 `DispatchSnapshot`
  按值拷贝的 `std::array<DispatchRingEntry, 32>` 自动带上新字段。⛔ 未挂 `kInstrument`。

### A 回归

**构建**（改的是 `aot_host.h` / `aot_run.cpp`）：

```text
$ cd apps/emulator-lift && cmake --build out --target amayui-cli
[1/8] … [7/8] Linking CXX shared library libamayui-core.dylib
[8/8] Linking CXX executable amayui-cli      → exit 0
```

**5 条具名 CTest**（跑前 `node tools/experience.mjs status` = `INACTIVE`）：

```text
$ ctest --test-dir apps/emulator-lift/out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome)$' --output-on-failure
1/5 seh-boundary Passed · 2/5 proto-dabi Passed · 3/5 sync-call Passed
4/5 proto-rep-lifted Passed · 5/5 lift-shim-outcome Passed
100% tests passed out of 5
```

**OFF boot-240**（`SPLIT=8` / 两个 DABI cache 空）：

```bash
cd apps/emulator-lift
./out/amayui-cli --game-dir ../../links/install \
  --appdata ../../.tmp/m4/appdata-a-off-ebx \
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
```

```text
run_exit=0
shape    : split8-O2-lto-abi（split=8 · -O2 · LTO）
stop     : stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）
frames   : 240（present 计数；本臂 --max-frames=240）
region   : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6665
table    : entries=35345 lookups=2242226 hits=2242226 misses=0
[dispatch] 出现次数 = 0        ← 缺省正常 boot 不打印任何 [dispatch]
```

指纹（`stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `misses=0`）与基线逐项一致；
`insns=699436779` 不作判据（§12.6）。

---

## B 新 fault 块（全文）

来源：`.tmp/v13-onmac/m3c-full.log`（160 行）。`m3c-full-result.txt`：`git_head=eb8301f1`、`git_dirty=0`、
`configure_exit=0`、`build_exit=0`（187 s）、`shape=single-O2-lto-abi`、`run_exit=3`、`verdict=crash-exit-3`、
`run_seconds=2`；`dabi_line=proto-dabi: specialized=2635 skipped=741 of 3376`；`ir_d_bodies=2635`、
`ir_thunks=2635`、`ir_seam=1`、`stale_artifacts=0`。

```text
=== guest memory fault ===
  why        : SIGSEGV @ host 0x30000055b（guest 空间内未提交页）
  access     : WRITE 0x0012F894  size=4  ← 最近一次 guest 访存（shim 侧记录）；不是本次 fault（本次见 fault ea）
  region(ea) : stack
  fault ea   : 0x0000055B  (host 0x30000055B - base 0x300000000)  region=(未登记：这段不属于任何已声明的区域)  dir=unknown
  eip        : 004EA519  (AOT: 当前块的 EA；lifted 代码不逐条更新 eip)
  block      : lift_cc_0045A540  (最近派发块)
  regs       : cpu（AOT: %st 与 cpu_ 同一份内存 ⇒ 块内即活现场）
  eax=00FFFFFF ecx=00000000 edx=00000003 ebx=00000000
  esp=0012F86C ebp=0012FA9C esi=00803CEC edi=0012F898
  eip=004EA519 eflags=00000206 [-----P-]
  x87: top=0 control=023F status=0000 tag=FFFF
  guest stack (esp=0012F86C, 32 words):
    0012F86C: 00000000 008169E0 00816510 00000000
    0012F87C: 00000000 00000000 00000000 00000000
    0012F88C: 00000000 00000000 00000000 00000310
    0012F89C: 00000000 008169E0 00816510 0012F8C4
    0012F8AC: 004E7D2C 00000310 00000310 C1BC0000
    0012F8BC: 0012F9EC 00000020 0012FA9C 0045A540
    0012F8CC: 0012FA9C 0045A576 00000001 00000000
    0012F8DC: 00816510 FFFFFFE8 FFFFFFF4 00000000
  ebp chain:
    [0012FA9C] prev=0012FAE8 ret=00465622
    [0012FAE8] prev=0012FB28 ret=0040E148
    [0012FB28] prev=0012FB80 ret=00415DF6
    [0012FB80] prev=0012FF68 ret=004BAA33
    [0012FF68] prev=0012FFF8 ret=004EDB8B
    [0012FFF8] prev=00000000 ret=FFFFFFFF
  host ctx   : 不可用（POSIX 信号上下文未接入（本诊断只接了 Windows VEH 的 ContextRecord））
  script     : 不可用（engine-unpublished）  engine=(未发布)
  local pool : 不可用（帧槽未知（身份不可读））
  slot infer : 不可用（帧槽未知（身份不可读））  esi=0x00000000 edx=0x00000000；<待核>
[dispatch] guest-fault @ EA=0000055B · 表 35345 项 · insns=8651671 frames=0
[dispatch] 派发环（最近 32 次，最旧 → 最新；src = 这个 EA 由谁交回）：
[dispatch]   ea=004F53DC src=lifted ebx=00526901 esp=0012F5A8
[dispatch]   ea=004F4BDA src=lifted ebx=00526902 esp=0012F5A0
[dispatch]   ea=004F4C08 src=lifted ebx=00526902 esp=0012F5A8
[dispatch]   ea=004F4C19 src=lifted ebx=00526902 esp=0012F5A8
[dispatch]   ea=004F53DC src=lifted ebx=00526902 esp=0012F5A8
[dispatch]   ea=004F4BDA src=lifted ebx=00526903 esp=0012F5A0
[dispatch]   ea=004F4C08 src=lifted ebx=00526903 esp=0012F5A8
[dispatch]   ea=004F4C19 src=lifted ebx=00526903 esp=0012F5A8
[dispatch]   ea=004F53DC src=lifted ebx=00526903 esp=0012F5A8
[dispatch]   ea=004F541A src=lifted ebx=00526903 esp=0012F5A8
[dispatch]   ea=004E89D3 src=lifted ebx=00816510 esp=0012F83C
[dispatch]   ea=004E8A14 src=lifted ebx=00816510 esp=0012F87C
[dispatch]   ea=00408087 src=lifted ebx=00816510 esp=0012F898
[dispatch]   ea=0045A31D src=lifted ebx=00816510 esp=0012F8BC
[dispatch]   ea=004E82C0 src=lifted ebx=00816510 esp=0012F8D0
[dispatch]   ea=004E82F6 src=lifted ebx=00816510 esp=0012F8D0
[dispatch]   ea=0045A3BE src=lifted ebx=00816510 esp=0012F8D4
[dispatch]   ea=004E82C0 src=lifted ebx=00816510 esp=0012F8D0
[dispatch]   ea=004E82F6 src=lifted ebx=00816510 esp=0012F8D0
[dispatch]   ea=0045A3E2 src=lifted ebx=00816510 esp=0012F8D4
[dispatch]   ea=004E7D0D src=lifted ebx=00816510 esp=0012F8CC
[dispatch]   ea=004EA519 src=lifted ebx=00816510 esp=0012F8B0
[dispatch]   ea=7FFE12BC src=lifted ebx=00000310 esp=0012F890
[dispatch]   ea=004EA564 src=shim ebx=00000310 esp=0012F8A0
[dispatch]   ea=004E7D2C src=lifted ebx=00816510 esp=0012F8B4
[dispatch]   ea=0045A522 src=lifted ebx=00816510 esp=0012F8D0
[dispatch]   ea=004E7D0D src=lifted ebx=00816510 esp=0012F8C8
[dispatch]   ea=004EA519 src=lifted ebx=00816510 esp=0012F8AC
[dispatch]   ea=7FFE12BC src=lifted ebx=00000310 esp=0012F88C
[dispatch]   ea=004EA564 src=shim ebx=00000310 esp=0012F89C
[dispatch]   ea=004E7D2C src=lifted ebx=00816510 esp=0012F8B0
[dispatch]   ea=0045A540 src=lifted ebx=00816510 esp=0012F8CC
[dispatch] 最后一个 shim：kernel32!HeapAlloc（id=26）交回 EA=004EA564（stub=7FFE12BC）
[dispatch] lift_dyn：lookups=54855 misses=190 · table：lookups=164907 hits=164907 misses=0
[dispatch] （寄存器 / guest 栈见上面的 guest fault 报告；本段与 decode-error 的现场共用同一组段落实现）
```

---

## B 四问

**① `ebx` 在哪一次派发（或哪一格）第一次变 0？**

- **环里 32 格没有任何一格 `ebx=0`**。最后三格是：
  `004EA564 src=shim ebx=00000310` → `004E7D2C src=lifted ebx=00816510` →
  `0045A540 src=lifted ebx=00816510`。
- 第一次看到 `ebx=0` 是 **guest fault 报告本身**（`regs` 的那行），在 `0045A540` 被派发**之后**、这一跳执行**内部** ——
  不是某个派发边界的快照。
- 机制（静态读数，`.ll` 同一份）：`0045A540` 块在 `0x45A56F mov ecx,ebx` 之后 `0x45A571 call sub_4745A0`；
  `sub_4745A0` 是 **D 体** `g_4745A0_s`（`.ll:1579067`，不经过 trampoline 派发 ⇒ 环里没有它自己的格）。
  它的 guest 指令 `0x4745CA mov ebx, [ebx+1F78h]` 从 `[ [this+408h] + 1F78h ]` 读到 0，并把该值写进
  `%st+12`（`.ll:1579163-1579164`，就在 `rep movsd` 的宿主 helper 调用前）。之后到 fault 点前没有别的
  `%st+12` 写入 ⇒ fault 报告的 `ebx=0` 来自这一步**guest 自己的 load**，不是 U caller 的 in-frame D callee
  9 槽回写把它改成的 0。
- 反证：环在 `0045A522` / `004E7D0D` / `004E7D2C` / `0045A540` 四格都记 `ebx=00816510`；**D 往返
  （`g_4E6DB8_s` → HANDOFF `0x4E7D0D` → `_malloc` → `HeapAlloc` → `0x4E7D2C` → `0x45A540`）
  没有把 ebx 变 0。**
- ⚠ 但这**不是本次 fault 的因**：fault 是读 `[edx+558h]`，`edx` 的 canonical 值停在入口的 **3**（见④与 C）。

**② 前一次派发时 `ebx` 是多少、`esp` 有没有变？**

- `0045A540` 的**前一格**是 `ea=004E7D2C src=lifted ebx=00816510 esp=0012F8B0`。
- 目标格 `0045A540`：`ebx=00816510`（**没变**）、`esp=0012F8CC`。
  ⇒ `ebx` 在两次派发之间不变；`esp` **变了**：`0012F8B0 → 0012F8CC`（+0x1C = +28 B）。
- 再往前一格是 `0045A522 src=lifted ebx=00816510 esp=0012F8D0`（到 `0045A540` 之间 `esp` 减 4，
  与 `bb_45A522` 里 `push 0x45A540`（`0x45A53B call operator new[]`）一致，`.tmp/ebx-zero/plan.md` Q1）。
- shim 两格（`7FFE12BC` / `004EA564`）的 `ebx=00000310`，到 `004E7D2C` 恢复成 `00816510` ——
  `_malloc` 的 `push ebx` / `pop ebx` 与 `HeapAlloc` 往返在环上表现为“临时值 → 恢复”，没有泄漏到目标格。

**③ 变化的那一步与「返回地址 0x45A540 / 最后一次 shim / 4E7D2C」的关系**

- `0x45A540` 是 `0x45A53B call ??_U@…`（`operator new[]`）前压入 guest 栈的**返回地址**；环里的链
  `0045A522 → 004E7D0D → 004EA519 → 7FFE12BC → 004EA564(shim) → 004E7D2C → 0045A540`
  就是“调用 → D 体 HANDOFF 到 `0x4E7D0D` → `_malloc` → HeapAlloc → `operator new` 尾部 `0x4E7D2C` →
  返回 `0x45A540`”。
- 最后一次 shim = `kernel32!HeapAlloc`（id=26），交回 `004EA564`；再下一格 `004E7D2C` 时 `ebx` 已恢复为
  `00816510`。**`4E7D2C` / 最后 shim 都不是 ebx 变 0 的那一步**；它们只证明 D 往返期间 ebx 保持。
- `ebx=0` 是在 `0045A540` **这一跳内部**发生的：`0x45A571` 的 in-frame D 调用 `sub_4745A0`
  （`g_4745A0_s`）里 `mov ebx,[ebx+1F78h]`（`0x4745CA`）。这一步没有经过 trampoline，所以环里
  没有一格能看到它；环只能回答“**派发边界上的 ebx 一直不是 0**”。
- 同一次 D 体里更晚的 fault 来自 `edx`：`g_4745A0_s` 的 `mov edx,ecx`（`0x4745A3`）把 edx 从入口的 3
  改成 `this`，但在 `rep movsd` 的宿主 helper `@lift_proto_rep_bulk` 前**没有把 `%st+8` 写回**
  （`.ll:1579159-1579170` 只有 eax/ecx/ebx/esp/esi/edi 六个槽），helper 返回后从 canonical **重读**
  `%st+8`（`.ll:1579237`）得到旧的 3。之后 `.ll:1579250` 算 `3 + 0x558 = 0x55B`，`.ll:1579253`
  读这个地址 ⇒ 本次 fault。即：**fault 的根因在读 `edx+558h` 的陈旧 canonical 值，不在 ebx**。
- 为什么 fault 报告的 `cpu` 寄存器能显示 D 体内部状态：`@lift_proto_rep_bulk` 的实现
  （`apps/emulator-lift/src/aot/lift_abi.cpp:1659-1667`）把 `HostCtx.state` 的 40 B `memcpy` 进
  `X86`（`cpu_`）、执行后再拷回 —— 所以 helper 调用后的 `cpu_` 就是这个 D 体的当前 state
  （esp=0x12F86C / ebx=0 / ecx=0 / edx=3 都在里面）。

**④ `fault ea 0x55B` 与 `[ebx+584h]` 的不一致有没有解释？**

**有。环证明 `0045A540` 入口 `ebx=00816510`，不是 0：**

- 所以 `0x45A540` 的第一条 `mov [ebx+584h], eax` 的 EA = `0x00816510 + 0x584 = 0x00816A94`
  （guest 堆区间内，合法）—— 它**没有 fault**，也不是 0x55B。
- 本次 fault 的 0x55B 来自 **另一条指令、另一个基址**：
  `0x4745DA mov esi, [edx+558h]`，此时 canonical `edx=00000003`，EA = `3 + 0x558 = 0x55B`。
  对应 `.ll`：
  - `.ll:1579237` `%t117 = load i32, ptr ... %st+8`（edx 槽 = 3）
  - `.ll:1579250` `%t130 = add i32 1368, %t117`（1368 = 0x558）
  - `.ll:1579253` `%t133 = load i32, ptr %t132, align 1`（读 0x55B ⇒ fault）
- 方向上也对得上：该 fault 是 **READ**；报告里 `access: WRITE 0x0012F894` 是“最近一次 guest 访存（shim 侧记录）”，
  不是本次 fault；`fault ea` 的 `dir=unknown`。
- 结论：`0x55B ≠ 0x584` 不是“ebx 在入口已经是 0”导致的矛盾，而是“**ebx 的 store 正常执行了；fault 是
  之后的 edx 基址读**” —— 之前把 fault 当成 `[ebx+584h]`，是两个访问混在一起了。

---

## C 静态核对（只读 `.tmp/v13-full/split1/lift_aot.ll`）

`sha256` 身份沿用 `.tmp/ebx-zero/plan.md`：`536d7154f7cf3b23a9ef61c9a7fcb65f539b554efaada1d33e59ee595fd51ac0`
（`185475417 B`）；只读了该文件，没有重生成 / 重建。

### `g_4E6DB8_s` 的 `%g_in` 入口是不是 `zeroinitializer`？

- 定义：`.ll:4223764` `define %g_4E6DB8_out @g_4E6DB8_s(ptr %host, ptr %mem, i32 %ret_ea, %g_4E6DB8_in %ins) #0 {`
- 入口把 `%ins` 的 9 个 slot 全 `extractvalue` 出来（`.ll:4223767-4223775`）；**ebx 槽**：
  `.ll:4223770` `%t16 = extractvalue %g_4E6DB8_in %ins, 3`。
- 函数内（`4223764..4223821`）唯一的 `%st+12` 写入：
  `.ll:4223795` `%t17 = getelementptr i8, ptr %st, i64 12`
  `.ll:4223796` `store i32 %t16, ptr %t17, align 4`
  即 **ebx 来自 `%ins,3`**，不是常量 0。
- 出口是 **HANDOFF**（不是 status 0 的 `dabiCommitAndReturn`）：`.ll:4223805-4223810` 写 9 槽 + eip；
  `.ll:4223808` `store i32 5143821, ptr %t25, align 4`（5143821 = 0x4E7D0D）；
  `.ll:4223809` `%t26 = insertvalue %g_4E6DB8_out zeroinitializer, i32 1073741824, 0`（status = 0x40000000）。
  该函数没有“空 cache ⇒ 从入口值 fallback”的路径。
- 调用点（thunk `@g_4E6DB8`，`.ll:4223822`）构造 `%g_4E6DB8_in`：
  - 先读 `%host+0..32`：`.ll:4223824-4223842`（9 个 `load i32`，`%t39` / `%t41` / `%t43` / `%t45` / `%t47` /
    `%t49` / `%t51` / `%t53` / `%t55`）。
  - `.ll:4223843` `%t56 = insertvalue %g_4E6DB8_in zeroinitializer, i32 %t39, 0`
  - `.ll:4223844..4223851`：slot 1..8 全部 `insertvalue` 覆盖（9 个 slot 都写了）。
  - 其中 **slot 3（ebx）**：`.ll:4223831` `%t44 = getelementptr i8, ptr %t37, i64 12`、
    `.ll:4223832` `%t45 = load i32, ptr %t44, align 4`、
    `.ll:4223846` `%t59 = insertvalue %g_4E6DB8_in %t58, i32 %t45, 3`。
  - `.ll:4223852` `%t65 = call %g_4E6DB8_out @g_4E6DB8_s(ptr %host, ptr %mem, i32 %ret_ea, %g_4E6DB8_in %t64)`
    —— 传入的是 `%t64`，不是裸 `zeroinitializer`。
- 同样的构造形状在 `@g_4745A0`（`.ll:1581538` 起的 thunk）：`.ll:1581559-1581567` 的 9 个
  `insertvalue` 覆盖 slot 0..8，slot 3 来自 `.ll:1581547-1581548`（`%host+12` 的 load）。
- **结论**：**No** —— “D 体 live-out 把 ebx 写成 0”**不是**由零初始化入口造成的。
  `%g_in` 的 `zeroinitializer` 只是 `insertvalue` 的初始聚合值，随后 9 个 slot（含 ebx slot 3）都被
  `%host+0..32` 的实际 load 覆盖；`g_4E6DB8_s` 的 `%st+12` 写的是 `%ins,3`（来自 `%host+12`）。
  该 D 体的 HANDOFF 出口也不经过 `dabiCommitAndReturn` 的 status-0/空 cache 路径。
  与本轮环读数一致：`0x4E7D0D` / `0x4E7D2C` / `0x45A540` 三格的 `ebx` 都是 `00816510`，
  这条 D 往返没有把 ebx 变 0。

---

## 没做

- ⛔ 没改需求树 / `docs/**` / `data/**` / `corpus/**`；⛔ 没碰 `apps/emulator-lift/out-user/`。
- ⛔ 没为“不崩”改根集 / 开关 / 语义；B 仍是预期内的 crash（`run_exit=3`）。
- ⛔ 只跑了任务点名的 5 条 CTest + OFF boot-240；没跑全量 ctest（`AGENTS.md §18`）。
- ⛔ B 段产物只落 `.tmp`（`.tmp/v13-onmac/m3c-full*`、`.tmp/m4/ring2.md`），未 commit。
- ⛔ 没有 kill 任何进程；B 收工后 `node tools/experience.mjs status` = `INACTIVE`。
- ⛔ 没有在本轮改 `lift_gen_emit.cpp` / 修 edx flush 缺陷（那是语义/生成器改动，另开单）；
  本单只把“ebx=0 是哪次转移造成”定死为：**不是派发边界的 ebx 转移，而是 `0x45A540` 块内
  in-frame D 体 `g_4745A0_s` 的 guest `mov ebx,[ebx+1F78h]` 读到了 0**；这次 fault 的直接原因是
  同一 D 体里 `edx` 的 canonical 陈旧值 3 造成的 `[edx+558h]` 读（0x55B）。
- ⛔ 没有顺带做别的优化；A 只加了 ring 的 `ebx` / `esp` 两槽与两处 writer 格式。
- ⚠ 收工核对：我的提交后 `git status --short` 曾为空（A 提交时只含 2 个产品文件）。
  收工再查时工作树出现**非本单**的并发改动：`M apps/emulator-lift/src/gen/lift_gen_emit.cpp`
  与 `?? tools/test/lift-ud-gate.test.mjs`（mtime 18:46 / 18:48，晚于 `m3c-full-result.txt` 的
  `git_dirty=0` / `when=18:39`）——本单没有 touch、没有回退它们；本单自己的改动全部在
  commit `eb8301f1`。B 跑的源码 = 该提交（`git_dirty=0`），未受这批并发改动影响。
