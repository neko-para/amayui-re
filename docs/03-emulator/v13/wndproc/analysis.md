# v13 Commit C 只读分析：`0x4B92F0`（WndProc）的 S5 站点与逐槽资格

- 日期：2026-12-15（本机 win32）
- 仓库：`E:\Projects\amayui-re`（HEAD `b971d6ec`；`E:\Projects\amayui-re-dev` 已 ff 到同一提交）
- 性质：**只读分析**。未改产品代码 / 需求单 / 语料，未构建，未跑测试，未 commit，未写 `out/`。
- 工作稿落点：`E:\Projects\amayui-re\.tmp\v13-wndproc\analysis.md`（`.tmp` 是 gitignored）
- 体验锁：`node tools/experience.mjs status` = `INACTIVE`（锁文件不存在）。

> 本文的 EA 锚点来自 `.lst` / 字节；行号只是当前语料的定位辅助（会变）。
> 结论分三类：源码可判、语料/字节可判、`<待核>`（需要实际 ON 构建 / 运行才能证实）。

---

## 1. 结论摘要（TL;DR）

1. **函数范围与站点总数**：`0x4B92F0`（`sub_4B92F0`）在 `.lst` 中是
   `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst:294113-295253`（1,141 行，到 `0x4BA0D9`）。
   范围内共 **128 条 `call`**；其中 **64 个导入/shim 相关站点**：
   - **45** 个 `call [IAT 槽]`（29 个不同槽）；
   - **9** 个 `call <poly 导入 thunk>`（5 个不同槽）；
   - **6** 个 `call %reg`，且 `%reg` 的唯一到达定义来自 IAT 槽（`import_call_sites`；2 个槽）；
   - **4** 个 `call [纯绝对地址]`，但地址不是 PE 导入槽（`0x0055E1B8/0x0055E1D0/0x0055E1CC`，4 个站点）。
   其余 64 条 call 是静态 guest 调用（51 个）或运行期目标的 `call reg`（13 个），不在“导入/shim 槽”表里。

2. **旧 closure 折叠**：新 1,332 根下，`0x4B92F0` 一个 root 覆盖了旧 3,376 根 closure 在同函数内
   切出的多个 root（旧：`0x4B931D/0x4B9331/0x4B95CC/0x4B984A/0x4B9855/0x4B9869/0x4B99E0` 等，
   见 `.tmp/radical-aot/conditions/closure-fresh.txt:1810-1823`；新：只有 `aot/closure.txt:688` 的
   `0x4B92F0`）。**但新 closure 仍保留 `aot/closure.txt:689` 的 `0x4B99B7` root**（旧 closure 也有）：
   它是 `jpt_4B9869` 的 case 2（`node tools/cli.mjs disasm-at cases --ea 0x4B9869`），
   `foldJumpTableCaseRoots` **永不合并 closure root**（`lift_gen.cpp:2702-2704`），所以
   `0x4B99B7` 的 case 路径（含 `0x4B9A02`、`0x4B9A17`）按源码属于 **`0x4B99B7` 分量**，不在
   `0x4B92F0` 的 D 体里（`<待核>`：以 ON 构建的 `skip 0x4B99B7` 行复核）。

3. **已知 5 个全部确认**，而且**远不止 5 个**：当前 64 个导入/shim 站点中，
   仅有 `0x4B973D`（`user32!GetClientRect`，已在 12 槽清单）与 `0x4BA07A`（`user32!MessageBoxA`，
   经导入 thunk，已在清单）**已迁**；其余 **62 个站点当前都会触发最终的 S5 fail**
   （44 个 direct + 8 个 thunk + 6 个 reg + 4 个非 IAT 绝对地址）。
   已知 5 个只是“skip 原因链上最先暴露的几个”，不是完整集合。

4. **逐槽资格**：范围内共 **35 个不同导入槽**。当前清单已含 2 个
   （`GetClientRect` / `MessageBoxA`）；**3 个是 `kTakeControlImports` 回调生产者，不能进壳**
   （`DestroyWindow`、`ShowWindow`、`SendMessageA`）；其余 **30 个可安全入单**
   （29 个普通 stdcall + `timeGetTime`；全部 `fn != nullptr`、返回只走 EAX、无 x87/SSE/64 位/sret 返回）。
   `timeGetTime` 入单**不会**改 `clock_fast`/`peek_fast`：壳清单是 D 体，快速路径
   `clock_direct_sites` / `peek_direct_imports` 是独立的 U 体集合（`lift_gen.cpp:4859-4867` /
   `4936-4944` / `4968-4972`；2026-12-14 裁决见 `CTX.md` §4-4、目标态单 §追加裁决）。

5. **只加槽清单不足以让 `0x4B92F0` specialized**：
   - 即使把 30 个槽都加上，`0x4B92F0` 仍会因**回调生产者**的 `call [IAT 槽]` skip：
     `0x4B967B call DestroyWindow`（以及 `0x4B9689 call ShowWindow`）；这些槽按裁决必须走
     **S4b 同步调用**，不能用 `%ShimOut` 壳替换（`kContinuity` 语义会变）。
     （`0x4B9A17 call SendMessageA` 在 `0x4B99B7` 分量里，不是 `0x4B92F0` 的直接阻挡，但会继续
     挡 `0x4B99B7`。）
   - 即使回调生产者解决了，函数内还有 **4 个 `call [纯绝对地址非 IAT]`**
     （`0x4B9A2E` / `0x4B9A6D` / `0x4B9AE1` / `0x4B9F60`）：当前 `emitProtoCall` 在 D 分支用
     `absoluteSlotEa()` 就把它们当作“静态已解析”，但槽不在 `import_slots`，最终仍落到 S5 fail；
     **这是发射器判据的缺口（`lift_gen_emit.cpp:5801-5832`），不是槽清单能修的**。

6. **其它静态 skip 原因**：本函数内**没有** x87 / SSE / Packed / div·idiv / atomic / fs·gs / rep
   （逐助记符扫描，见 §4）；`intrinsic root` / host hook / plugin init / shim page / 段寄存器访问也都不在
   本函数；computed jump 已由 A/B 处理，三张跳表的 local case 会走函数内 `switch`（`0x4B99B7` case
   除外）。所以“清单 + 回调 + 非 IAT 绝对调用”是剩余的 S5 面；`S5/B resume` / `D-D canonical` 目前
   没有源码证据表明会挡，需要构建 `<待核>`。

7. **守卫建议**：**不加新守卫 / 不加 mutation 条目**。遗漏槽会被生成期 S5 `fail` 立即暴露；
   本改动是显式 allowlist 的配置改动，不是算法形状变化。已有 `s7-iat`（`take_control ⇒ modelled=false`）、
   `lift-shim-outcome`（四档 outcome）与 `dabi-jmp-handoff`（发射器形状）分别守住相关面；
   若将来要防“把回调生产者误加进清单”，才考虑加一条纯源码的集合不交测试（见 §5，非当前推荐）。

8. **验证计划**（仅计划，未执行）：dev 树用 **`split=1`**（全闭包 ON 的既有读数形状；`split=8` 还有
   未收口的 NULL 问题 `REQ-01M9SCS8AKZ550C33N1R0FNG90`）、`-DLIFT_AOT_PROTO_DABI_FILE=.../aot/closure.txt`、
   `-DLIFT_AOT_PROTO_DABI_SKIP=ON`；看 `[shim-shell] slots=`、`proto-dabi: specialized=`、
   `proto-dabi: skip 0x4B92F0` / `0x4B99B7`、`@lookup_entry(0x4B92F0).kind`（`le_hit_4B92F0`）、
   boot-240 指纹与 SAVE10 `sync-call`；结束还原 `OFF/split=8`。命令见 §6。

---

## 2. 完整站点枚举

### 2.1 范围与旧 closure 折叠

函数边界（语料）：

```text
node tools/disasm-fn.mjs show 0x4B92F0 --lst
  函数        sub_4B92F0（起点 0x4b92f0）
  .lst        294113-295253（1141 行）
  .c          140961-141542（582 行）
  ★ 调用 30 个直接目标；间接调用点 26 个（该工具口径）
```

`0x4B92F0` 的 128 条 `call` 是我们从 `.lst` 范围逐行解码的（`E8 rel32` / `FF 15 abs` / `FF /2`）。
旧 closure 的同函数切碎根：

```text
.tmp/radical-aot/conditions/closure-fresh.txt:1810-1823
  0x004B931D  # why: indirect-entry
  0x004B9331  # why: indirect-entry
  0x004B95CC  # why: indirect-entry
  0x004B984A  # why: indirect-entry
  0x004B9855  # why: indirect-entry
  0x004B9869  # why: indirect-entry
  0x004B99B7  # why: indirect-entry
  0x004B99E0  # why: indirect-entry
```

新 closure：

```text
apps/emulator-lift/aot/closure.txt:688  0x004B92F0  # why: indirect-entry
apps/emulator-lift/aot/closure.txt:689  0x004B99B7  # why: indirect-entry
```

⇒ 新 root `0x4B92F0` 确实把旧 closure 的多个切碎 root 折叠回一个 root；但 **`0x4B99B7` 仍是独立 root**
（且 `foldJumpTableCaseRoots` 不合并 closure root，`lift_gen.cpp:2702-2704`）。所以“函数内全部站点”和
“`0x4B92F0` 分量内站点”需要区分：下表先给**函数范围**的完整枚举，§2.4 再标出分量边界。

### 2.2 导入/shim 相关站点（按槽汇总；同一行的多个 EA 共享该行的形态/目标）

下面所有 direct 站点都是 `call [IAT 槽]`（字节 `FF 15 <slot>`），thunk 站点是
`call <poly thunk EA>`（`E8 rel32`；thunk 本身是 `FF 25 <slot>`），reg 站点是
`mov %reg, [槽]` + `call %reg`（`import_call_sites`），non-IAT 是 `call [绝对全局地址]`。

#### A. direct `call [IAT 槽]`：45 个站点 / 29 个槽

| 槽 EA | 目标 module!name | 站点 EA（每条都是 `call [slot]`） | 备注 |
|---|---|---|---|
| `0x0051D194` | `kernel32!LoadLibraryA` | `0x004B9AA5`, `0x004B9F1E` | |
| `0x0051D2C8` | `kernel32!GetProcAddress` | `0x004B9ABB`, `0x004B9F36` | |
| `0x0051D330` | `user32!PostMessageA` | `0x004B9373`, `0x004BA0C1` | **已知首个 skip 站点** |
| `0x0051D334` | `user32!InvalidateRect` | `0x004B9420` | |
| `0x0051D338` | `user32!ValidateRect` | `0x004B9482` | |
| `0x0051D33C` | `user32!GetWindowLongA` | `0x004B94BF`, `0x004B9E14` | |
| `0x0051D340` | `user32!DefWindowProcA` | `0x004B94F1`, `0x004B95D3`, `0x004B97B4`, `0x004B9831`, `0x004B9B0E`, `0x004B9F8D` | 已知 `0x4B95D3` |
| `0x0051D344` | `user32!IsIconic` | `0x004B9533` | |
| `0x0051D348` | `user32!DestroyWindow` | `0x004B967B` | **kTakeControlImports** |
| `0x0051D34C` | `user32!ShowWindow` | `0x004B9689` | **kTakeControlImports** |
| `0x0051D350` | `user32!PostQuitMessage` | `0x004B9691` | |
| `0x0051D354` | `user32!GetSystemMenu` | `0x004B98C2`, `0x004B9918` | addStub（SCOPE no-op） |
| `0x0051D358` | `user32!RemoveMenu` | `0x004B98D0` | addStub |
| `0x0051D360` | `user32!SetTimer` | `0x004B9BBB` | 站点 `lpTimerFunc=NULL` |
| `0x0051D388` | `user32!GetSubMenu` | `0x004B9E6F` | addStub |
| `0x0051D38C` | `user32!TrackPopupMenu` | `0x004B9E76` | addStub |
| `0x0051D390` | `user32!DestroyMenu` | `0x004B9E7D` | addStub |
| `0x0051D398` | `user32!KillTimer` | `0x004B9674`, `0x004B981E`, `0x004B9BD0`, `0x004B9D80`, `0x004B9DBF` | 已知 `0x4B981E` |
| `0x0051D3A0` | `user32!GetForegroundWindow` | `0x004B9A02` | **在 `0x4B99B7` 分量**（§2.4） |
| `0x0051D3A8` | `user32!GetClientRect` | `0x004B973D` | **已在 12 槽清单** |
| `0x0051D3B0` | `user32!SendMessageA` | `0x004B9A17` | **kTakeControlImports**；在 `0x4B99B7` 分量 |
| `0x0051D3B4` | `user32!SetWindowPos` | `0x004B93FF`, `0x004B94E4` | |
| `0x0051D3C4` | `user32!SetCursor` | `0x004B96F2` | |
| `0x0051D3DC` | `user32!ClientToScreen` | `0x004B9E51` | |
| `0x0051D3E8` | `user32!SetWindowLongA` | `0x004B94CE` | |
| `0x0051D3F0` | `user32!LoadMenuA` | `0x004B9E1B` | addStub |
| `0x0051D3F4` | `user32!DrawMenuBar` | `0x004B9A35` | addStub |
| `0x0051D418` | `user32!SetCursorPos` | `0x004B93EC` | |
| `0x0051D450` | `winmm!timeGetTime` | `0x004B9BA9`, `0x004B9FF8` | **FastShim::ClockMs**；见 §3 |

> 注：`MessageBoxA` 的 `0x51D3A4` 在函数内**没有** direct 站点，只有下面的导入 thunk 站点；
> `GetClientRect` 的 `0x51D3A8` 是 direct 站点。

#### B. 经 poly 导入 thunk 的 call：9 个站点 / 5 个槽

| 站点 EA | thunk EA | 目标 module!name | 槽 EA | 备注 |
|---|---|---|---|---|
| `0x004B950F` | `0x005C33D8` | `kernel32!OutputDebugStringA` | `0x0051D1AC` | |
| `0x004B9592` | `0x005C33DE` | `kernel32!OutputDebugStringA` | `0x0051D1AC` | |
| `0x004B969C` | `0x005C33E4` | `kernel32!OutputDebugStringA` | `0x0051D1AC` | |
| `0x004B966B` | `0x005C334E` | `kernel32!DeleteFileA` | `0x0051D1A0` | |
| `0x004B9AEE` | `0x005C3306` | `kernel32!FreeLibrary` | `0x0051D190` | |
| `0x004B9B00` | `0x005C330C` | `kernel32!FreeLibrary` | `0x0051D190` | |
| `0x004B9F6D` | `0x005C3312` | `kernel32!FreeLibrary` | `0x0051D190` | |
| `0x004B9F7F` | `0x005C3318` | `kernel32!FreeLibrary` | `0x0051D190` | |
| `0x004BA07A` | `0x005C3651` | `user32!MessageBoxA` | `0x0051D3A4` | **已在 12 槽清单** |

thunk 字节已核对（`node tools/disasm.mjs --at --ea <thunk> --bytes 6`）：

```text
0x005C33D8  FF25ACD15100  jmp [0x0051D1AC]   # OutputDebugStringA
0x005C33DE  FF25ACD15100  jmp [0x0051D1AC]
0x005C33E4  FF25ACD15100  jmp [0x0051D1AC]
0x005C334E  FF25A0D15100  jmp [0x0051D1A0]   # DeleteFileA
0x005C3306  FF2590D15100  jmp [0x0051D190]   # FreeLibrary
0x005C330C  FF2590D15100  jmp [0x0051D190]
0x005C3312  FF2590D15100  jmp [0x0051D190]
0x005C3318  FF2590D15100  jmp [0x0051D190]
0x005C3651  FF25A4D35100  jmp [0x0051D3A4]   # MessageBoxA
```

#### C. 寄存器来源（`mov %reg,[槽]` + `call %reg`，`import_call_sites`）：6 个站点 / 2 个槽

| 站点 EA | 槽 EA | 目标 module!name | 取槽指令 | 备注 |
|---|---|---|---|---|
| `0x004B974B` | `0x0051D41C` | `user32!GetSystemMetrics` | `0x4B9743 mov esi,[0x51D41C]` | |
| `0x004B9758` | `0x0051D41C` | `user32!GetSystemMetrics` | 同上 | |
| `0x004B9764` | `0x0051D41C` | `user32!GetSystemMetrics` | 同上 | |
| `0x004B9774` | `0x0051D41C` | `user32!GetSystemMetrics` | 同上 | |
| `0x004BA092` | `0x0051D394` | `user32!ShowCursor` | `0x4BA082 mov esi,[0x51D394]` | |
| `0x004BA0A2` | `0x0051D394` | `user32!ShowCursor` | 同上 | |

（字节：`0x4B9743` = `8B 35 1C D4 51 00`，`0x4BA082` = `8B 35 94 D3 51 00`。）

#### D. `call [纯绝对地址]` 但地址不是 IAT 槽：4 个站点（**不是槽，发射器缺口**）

| 站点 EA | 操作数（字节 `FF 15 <disp32>`） | 被调全局（运行期写者） | 备注 |
|---|---|---|---|
| `0x004B9A2E` | `[0x0055E1B8]` | 写于 `0x004BA957`（`mov ds:dword_55E1B8, eax`） | 同 0x4B9A6D |
| `0x004B9A6D` | `[0x0055E1B8]` | 同上 | |
| `0x004B9AE1` | `[0x0055E1D0]` | 写于 `0x004B9AC1`（`GetProcAddress` 返回值） | |
| `0x004B9F60` | `[0x0055E1CC]` | 写于 `0x004B9F3C`（`GetProcAddress` 返回值） | |

这些站点在 `normalize` 后仍是 `OpKind::Mem` + `absoluteSlotEa == true`，但地址不在
`structure_.import_slots`；当前发射器在 S5/D 分支把 `absoluteSlotEa` 当作“静态已解析”
（`lift_gen_emit.cpp:5801-5808`），于是**不会**走动态 HANDOFF，最终落到 S5 fail
（`lift_gen_emit.cpp:5841-5843`）。详见 §4。

### 2.3 已知 5 个与“还有哪些会触发 S5 fail”

已知 5 个全部确认（均为 direct `call [IAT 槽]`）：

| 已知站点 | 形态 | 槽 | 说明 |
|---|---|---|---|
| `0x4B9373` `call PostMessageA` | direct `[0x51D330]` | `user32!PostMessageA` | 当前 `skip 0x4B92F0` 的首个 fail |
| `0x4B95D3` `call DefWindowProcA` | direct `[0x51D340]` | `user32!DefWindowProcA` | 同槽另有 5 个站点 |
| `0x4B981E` `call KillTimer` | direct `[0x51D398]` | `user32!KillTimer` | 同槽另有 4 个站点 |
| `0x4B9BA9` `call timeGetTime` | direct `[0x51D450]` | `winmm!timeGetTime` | 同槽另有 `0x4B9FF8`；FastShim::ClockMs |
| `0x4B9A02` `call GetForegroundWindow` | direct `[0x51D3A0]` | `user32!GetForegroundWindow` | 按源码在 `0x4B99B7` 分量（§2.4） |

**除此之外**：当前 64 个导入/shim 站点中，2 个已迁（`GetClientRect` / `MessageBoxA`），
**62 个当前会触发 S5 fail**。按类别分解：

| 类别 | 当前 fail 数 | 加 30 个安全槽后 | 说明 |
|---|---:|---:|---|
| direct `call [IAT]` | 44 | 3 | 3 个是 `kTakeControlImports`：`DestroyWindow` / `ShowWindow` / `SendMessageA` |
| thunk | 8 | 0 | 全部是非回调槽（`OutputDebugStringA` / `DeleteFileA` / `FreeLibrary`） |
| reg-import | 6 | 0 | `GetSystemMetrics` / `ShowCursor` |
| 非 IAT 绝对 `call [mem]` | 4 | 4 | 槽清单修不了；需发射器另裁（§4） |
| **合计** | **62** | **7** | 加 30 个安全槽后仍有 7 个 |

其中 62 个里有 **3 个回调生产者**（功能级 3 个）和 **4 个非 IAT 绝对地址**；
若只看 `0x4B92F0` 分量（排除 `0x4B99B7` 分量的 `0x4B9A02` / `0x4B9A17`），则为 **60 个 fail**，
加 30 槽后剩 **2 个回调（`DestroyWindow`、`ShowWindow`）+ 4 个非 IAT 绝对** = 6 个。

### 2.4 分量边界（重要修正：`0x4B9A02` 不在 `0x4B92F0` 的 D 体里）

源码判据：

- `aot/closure.txt:688-689` 同时有 `0x4B92F0` 与 `0x4B99B7` 两个 closure root。
- `foldJumpTableCaseRoots` 的头注明写：**“closure.txt 根 / D14 call 目标 / D15 / D17 / D26 的根都是已判过的入口 ⇒ 永不合并”**
  （`lift_gen.cpp:2702-2704`）。
- `jpt_4B9869` 的 case 2 是 `loc_4B99B7`（`cases --ea 0x4B9869`）；该 case 的代码从 `0x4B99B7`
  顺序流到 `0x4B99DE`、`0x4B99E0`、`0x4B9A02`、`0x4B9A17`，然后 `jmp 0x4BA0C7`。
- 因此按源码，`0x4B9A02`（`GetForegroundWindow`）与 `0x4B9A17`（`SendMessageA`）属于
  **root `0x4B99B7` 的分量**，不属于 `0x4B92F0` 的 D 体；`0x4B92F0` 的跳表 devirt 对 case
  `0x4B99B7` 走 default HANDOFF（旧 U switch 也是这个形状；设计 `cjmp/design.md` §Q1.3 / Q2-5）。
- 这修正了设计报告 `cjmp/design.md` §Q3.4 的一处措辞：旧 root `0x4B99E0` 的 `0x4B9A02` 站点现在
  落在 `0x4B99B7` 分量，而不是 `0x4B92F0` 分量。`0x4B92F0` 自己的“回调生产者”最早站点应是
  `0x4B967B call DestroyWindow`（然后 `0x4B9689 call ShowWindow`）。

> `<待核>`：上述分量归属由源码 + 表项 + 流图推出；实际构建日志应出现 `skip 0x4B99B7 ... 0x4B9A02`
> （若 `0x4B9A02` 未入槽）或 `... 0x4B9A17`（若 `GetForegroundWindow` 已入槽）。若构建日志没有
> `skip 0x4B99B7`，说明我的分量推断有误，需要按实际日志修正本表。

---

## 3. 逐槽资格表

口径：
- 35 个不同槽；`Conv` 全部按注册表为 `Stdcall`（`src/win32-shim/*.cpp` 的 `add/addStub` 实参）。
- 返回通道：`ShimCall::result` 是 32 位，`invokePrepared` 只把它写到 `cpu.eax`
  （`core/shims.cpp:731`）；本表 35 个槽**没有** `EDX:EAX` / float / ST0 / XMM0 / sret 返回
  （S3 审计：`.tmp/radical-aot/p35/s3-report.md:287-290`：`EDX:EAX` 唯一写者 `GetTickCount64`
  不在 310 导入里；ST0/XMM0 写者 0；sret 0）。
- `fn`：`add` / `addStub` 的 `fn` 都非空；**没有** `addUnimplemented`（`fn == nullptr`）在本表。
  `addStub` 是“有实现但按 SCOPE 故意 no-op”的菜单族（`user32_menu.cpp:279-299`），壳与旧路调用的是
  同一个 `fn`，所以从“能否走壳”看与 `add` 等价；它不是未实现。
- 所有 `fast` 除 `timeGetTime` 外都是 `None`；`PeekMessageA` 不在本函数。
- `已迁` 列 = `lift_iat.h` 当前 `shimShellMigrated`（12 槽）。

| 槽 EA | module!name | 站点（§2 表；形态） | Conv/argc | fast | 回调生产者 | fn | 已迁 | 结论 |
|---|---|---|---|---|---|---|---|---|
| `0x0051D190` | `kernel32!FreeLibrary` | 4 thunk | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D194` | `kernel32!LoadLibraryA` | 2 direct | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D1A0` | `kernel32!DeleteFileA` | 1 thunk | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D1AC` | `kernel32!OutputDebugStringA` | 3 thunk | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D2C8` | `kernel32!GetProcAddress` | 2 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D330` | `user32!PostMessageA` | 2 direct | Stdcall/4 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D334` | `user32!InvalidateRect` | 1 direct | Stdcall/3 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D338` | `user32!ValidateRect` | 1 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D33C` | `user32!GetWindowLongA` | 2 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D340` | `user32!DefWindowProcA` | 6 direct | Stdcall/4 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D344` | `user32!IsIconic` | 1 direct | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D348` | `user32!DestroyWindow` | 1 direct | Stdcall/1 | None | **是** | 非空 | 否 | **不加**：S4b 同步调用 |
| `0x0051D34C` | `user32!ShowWindow` | 1 direct | Stdcall/2 | None | **是** | 非空 | 否 | **不加**：S4b 同步调用 |
| `0x0051D350` | `user32!PostQuitMessage` | 1 direct | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D354` | `user32!GetSystemMenu` | 2 direct | Stdcall/2 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D358` | `user32!RemoveMenu` | 1 direct | Stdcall/3 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D360` | `user32!SetTimer` | 1 direct | Stdcall/4 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D388` | `user32!GetSubMenu` | 1 direct | Stdcall/2 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D38C` | `user32!TrackPopupMenu` | 1 direct | Stdcall/7 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D390` | `user32!DestroyMenu` | 1 direct | Stdcall/1 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D394` | `user32!ShowCursor` | 2 reg | Stdcall/1 | None | 否 | 非空 | 否 | **可加**（reg 来源） |
| `0x0051D398` | `user32!KillTimer` | 5 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D3A0` | `user32!GetForegroundWindow` | 1 direct | Stdcall/0 | None | 否 | 非空 | 否 | **可加**；站点在 `0x4B99B7` 分量 |
| `0x0051D3A4` | `user32!MessageBoxA` | 1 thunk | Stdcall/4 | None | 否 | 非空 | **是** | 已迁 |
| `0x0051D3A8` | `user32!GetClientRect` | 1 direct | Stdcall/2 | None | 否 | 非空 | **是** | 已迁 |
| `0x0051D3B0` | `user32!SendMessageA` | 1 direct | Stdcall/4 | None | **是** | 非空 | 否 | **不加**：S4b 同步调用 |
| `0x0051D3B4` | `user32!SetWindowPos` | 2 direct | Stdcall/7 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D3C4` | `user32!SetCursor` | 1 direct | Stdcall/1 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D3DC` | `user32!ClientToScreen` | 1 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D3E8` | `user32!SetWindowLongA` | 1 direct | Stdcall/3 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D3F0` | `user32!LoadMenuA` | 1 direct | Stdcall/2 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D3F4` | `user32!DrawMenuBar` | 1 direct | Stdcall/1 | None | 否 | 非空（addStub） | 否 | **可加** |
| `0x0051D418` | `user32!SetCursorPos` | 1 direct | Stdcall/2 | None | 否 | 非空 | 否 | **可加** |
| `0x0051D450` | `winmm!timeGetTime` | 2 direct | Stdcall/0 | **ClockMs** | 否 | 非空 | 否 | **可加**（2026-12-14 裁决；快速路径独立） |

补充：

- **`kTakeControlImports`**（`lift_iat.cpp:51-62`）10 项：`EnumSystemLocalesA` / `RaiseException` /
  `RtlUnwind` / `EnumFontFamiliesExA` / `CreateWindowExA` / `DestroyWindow` / `ShowWindow` /
  `UpdateWindow` / `DispatchMessageA` / `SendMessageA`。本函数只命中 **`DestroyWindow` / `ShowWindow` /
  `SendMessageA`** 3 个；它们**不在**当前清单，也**不应**在本次加（否则壳的 Redirect 会改回调续接形状）。
- **快速路径**：`fastShimFor` 只有 `timeGetTime`（ClockMs）与 `PeekMessageA`（PeekDirect）
  （`core/shim_fast.h:79-86`）。本函数只命中 `timeGetTime`。其 D 体站点是 direct `call [slot]`，
  **不是** `clock_direct_sites`（后者只从 `import_call_sites` 的 `mov reg,[slot]; call reg` 站点建，
  `lift_gen.cpp:4936-4944`；`peek_direct_imports` 只从绝对槽的 `PeekDirect` 导入建，`4968-4972`）。
  `shim_shell_slots` 的构造只读 `shimShellMigrated`（`4859-4867`），与这两个集合独立。
  ⇒ 加 `timeGetTime` 槽不会改 `clock_fast`/`peek_fast`；`lift_iat.h` 旧的“快速路径排除”注释已过时
  （`lift_iat.h:98-104` / `156-157`，见 §7 的注释修正）。
- **S1–S3 薄壳覆盖**：全部 `Stdcall`、返回只 EAX；S1/S2 的 `%ShimOut`（9 槽 + `esp`）够用；
  不需要 S3 的 EDX:EAX / ST0 / XMM0 / sret 通道。`%ShimOut` 字段与 `invokeByIdOutcome` 的实现
  见 `lift_gen_emit.cpp:5870-5958` / `shims.cpp` 的 `invokePrepared`；S3 机械审计见
  `.tmp/radical-aot/p35/s3-report.md:287-290`。
- **addStub 的 `fn`**：`addStub` 登记 `fn` 非空、带 SCOPE reason（`shims.cpp:204-217`）；
  它不是 `addUnimplemented`（`fn == nullptr`，执行即 trap）。在本表 7 个菜单槽（`GetSystemMenu` /
  `RemoveMenu` / `GetSubMenu` / `TrackPopupMenu` / `DestroyMenu` / `LoadMenuA` / `DrawMenuBar`）走壳
  与旧路调用同一个 `fn`，因此“资格”成立；注意它们是**按 SCOPE 故意 no-op**，不是语义完整的 Win32 菜单实现。

---

## 4. 其它 skip 原因与“是否足够”

### 4.1 静态判据 / 指令形状扫描

对 `.lst:294113-295253` 的指令文本做了助记符计数；该范围内出现的助记符只有：
`push/mov/call/jz/test/cmp/jmp/jnz/pop/lea/add/xor/sub/nop/retn/shr/ja/movzx/and/movsx/dec/jns/cdq/sar/or/jle/js/setz/jnb/jbe/jl/shl/jb`（以及一条 `align` 数据行）。
⇒ **没有** x87、SSE、MMX/packed、`div`/`idiv`、`cmpxchg`/原子、`rep`、`fs:`/`gs:` 内存操作数。
`shift` 只有 reg-dest（`0x4B9CBE shl esi, cl` 等），没有 mem-dest + reg count；因此
`protoDabiNeedsCpuReason`（`lift_gen_emit.cpp:11114-11163`）在本函数内不应命中。

`dabiUnsupportedReason`（`lift_gen_emit.cpp:2357-2388`）的其它静态条件：
- intrinsic root：否（`0x4B92F0` 是普通 closure root；函数内无 intrinsic root）。
- host hook：`kSkipLogoHookEa=0x004BAA33`、`kRecoveryCheckEa=0x004BA718`（`core/aot_hook_ea.h`）
  均在本函数 `0x4BA0D9` 之外；否。
- plugin init：`kPluginOpcodeInitEa=0x004BB412`（`core/plugin_opcode_ea.h:36`），在函数外；否。
- shim stub page / 段寄存器访问：本函数地址段为 `.text`，没有 `fs:`/`gs:`；否。
- 非闭包单 entry / 单 block / 末条 ret 检查：closure 模式不走这条；否。

### 4.2 computed jump / 跳表

本函数有 3 条间接跳表 `jmp ds:jpt_*[eax*4]`：`0x4B9338`（13 case）、`0x4B9869`（9 case）、
`0x4B9C42`（11 case）；没有 `jmp reg` / `jmp [mem]`（`disasm-at cases` + `.lst`）。
A/B 已落（`c337331a` / `bb8de21a`）：
- A 把 D 体间接 jmp 改成动态 HANDOFF；B 对 `jmptab_devirt` 命中且 case 全 local 的表发函数内 `switch`。
- 三个表里，`4B9869` 的 case 2 `loc_4B99B7` 是 closure root，不是 local case ⇒ 该 case 走 default
  动态 HANDOFF（`lift_gen.cpp:2702-2704`；设计 `cjmp/design.md` §Q1.3/Q2-5）。
- 因此 computed jump 不再构成本函数的 skip 原因；但 `0x4B99B7` 分量自身仍可能被它的 call 站点挡（见 §2.4）。

### 4.3 其它 S5 面

`emitProtoCall`（`lift_gen_emit.cpp:5666-5843`）在 D 体里依次判：
1. direct `call [IAT 槽]` 且槽 ∈ `shim_shell_slots` → 壳；
2. `call <导入 thunk>` 且 thunk 槽 ∈ `shim_shell_slots` → 壳；
3. `call %reg` 且 `import_call_sites` 唯一来源槽 ∈ `shim_shell_slots` → 壳；
4. 静态 guest call（目标可派发且不是导入 thunk）→ `@lift_call_guest` / D→D；
5. 动态目标（`call %reg` 未证来源 / `call [mem]` 非绝对槽）→ 动态 HANDOFF；
6. 其余 → 末尾 `fail("proto-dabi v13 S5: call site 0x… matches no migrated shape")`。

对 `0x4B92F0`：
- **S5 call site**：加 30 槽后仍在 `0x4B92F0` 分量的：
  - `0x4B967B call DestroyWindow`（回调生产者）；
  - `0x4B9689 call ShowWindow`（回调生产者）；
  - `0x4B9A2E` / `0x4B9A6D` / `0x4B9AE1` / `0x4B9F60`（非 IAT 绝对 `call [mem]`，见 §2.2D）。
  若 `0x4B99B7` 也处理，则其分量还有 `0x4B9A17 call SendMessageA`（回调生产者）。
  这些站点都不是槽清单能单独解决的。
- **S5/B guest-call resume**：本函数所有直接 guest call 的返回地址都在 `0x4B92F0` 函数范围内的块
  （`call` 的下一条；`call` 返回地址由 `entries_` 收录）；没有源码证据显示会触发
  `resume ... not a dispatchable entry`。但 `sub_*` 目标是否为可派发 soft root/closure root 需要
  构建日志最终确认 `<待核>`。
- **D-D canonical**：D→D 调用前有 `st_store_lines_` 检查（`lift_gen_emit.cpp:5577-5582`）。
  本函数的 shim/guest 调用出口都是控制流分支（生成合成块），而 `st_store_lines_at_block_` 在每个块
  开始重置（`10073-10074`）；在同一个块里没有“先写 canonical 再 D→D”的源码形状。仍以构建
  日志/IR 复核（`<待核>`：若未来某块合并导致 canonical 写入与 D→D 同块，这条会红）。
- **S5/D dynamic-call resume**：`0x4B92F0` 内的 `call %reg` 动态目标（vtable/全局指针）站点
  （如 `0x4B9445`、`0x4B9626`、`0x4B99DE` 等）返回地址都在本函数内，属于 `comp.entries`，不应触发
  S5/D 的 resume fail。无源码证据显示会挡；构建确认 `<待核>`。
- **静态判据**：见 §4.1，无命中。

### 4.4 结论：不够

**仅改 `shimShellMigrated`（加 30 行）不够让 `0x4B92F0` specialized**。最小解锁链：

1. **加 30 个安全槽**（§3 / §7）：可消除 54 个 `0x4B92F0` 分量内 S5 站点（55 个功能级安全站点中
   的 54 个；`0x4B9A02` 在 `0x4B99B7` 分量）。
2. **S4b 同步调用迁移** 至少 `DestroyWindow`、`ShowWindow`（`0x4B92F0` 分量）；若要让
   `0x4B99B7` 也 specialized，还要 `SendMessageA`（以及 `GetForegroundWindow` 已入槽）。
   这三个/四个槽**不能**用壳替代（`kTakeControlImports` 的裁决）。
3. **改发射器** 让非 IAT 绝对 `call [mem]`（4 站）走动态 HANDOFF，而不是被
   `absoluteSlotEa` 误判为已解析后落入 S5 fail。最小形状见 §7。
4. **构建 / 跑**：看 `skip 0x4B92F0` 消失、`@lookup_entry(0x4B92F0).kind == 0`
   （`le_hit_4B92F0`）与 `0x4B99B7` 的情况；再跑 boot-240 / SAVE10。

> 预计只加 30 槽时 `0x4B92F0` 的跳过原因会从 `0x4B9373 PostMessageA` 变成
> `0x4B967B call DestroyWindow`（或构建/遍历顺序下的更早站点，`<待核>`）；`specialized/skipped`
> 的精确变化（现存 S5 skip 101 中有多少只因这 30 槽解锁）必须构建实测，本文不猜。
> `0x4B92F0` 仍然 skip ⇒ `@lookup_entry.kind` 仍不是 0 ⇒ S4a 同步路径仍会响亮停。

---

## 5. 守卫建议（按 AGENTS.md §10 三问 + §16）

**建议：本次不新增测试守卫，也不加 `tools/mutate-check.mjs` 条目。**

理由：

1. 这是**迁移 allowlist（配置）改动**，不是新算法形状。最可能的回归是“漏加某个槽”：
   生成期会在该站点直接 `fail("proto-dabi v13 S5: call site 0x… matches no migrated shape")`
   （`lift_gen_emit.cpp:5841-5843`），`skip` 报告也会点名 EA；**遗漏是响亮的**，不需要测试再兜。
2. `shimShellMigrated` 是临时清单（目标态 = 全 310 槽真调用、清单消失），把它当前成员/计数写进
   测试会变成“状态断言”，随下一次槽迁移必漂，违反 §10（不写会过期的状态/计数）与 §16。
3. 误加一类槽（回调生产者 / 未实现 / 浮点返回）确实可能静默改变运行期行为；但它的分类面已有：
   - `s7-iat` 的 `modelled == false` 用例（`tests/s7_iat.cpp`，9 个合成 case）保护
     `buildIatModel` 的 `take_control` / `fn == nullptr` 建模；
   - `lift-shim-outcome`（`tests/lift_shim_outcome.cpp`，`CMakeLists.txt:1980-1982`）保护
     `ShimOutcome` 的 Normal / Redirect / Stop / Seh 分档；
   - 运行时壳的槽一致性闸（`lift_proto_shim_shell` 的 `rd32(slot_ea) == def->stub_ea`）与
     `%ShimOut` 的 esp 断言（`lift_gen_emit.cpp:5864-5865` / `lift_abi.cpp:1447`）是响亮停；
   - `dabi-jmp-handoff.test.mjs` 是发射器形状守卫，不是清单守卫。
   这些足以在改动触及相关路径时暴露分类错误；把“不能把 `kTakeControlImports` 加进清单”再写一条
   源码测试，属于对当前策略的重复编码（且 S4b 收口后 `kTakeControlImports` 会删/变，测试也要删）。
4. 本次改动后仍无法让 `0x4B92F0` specialized（§4），因此“用一条 test 证明 specialized”也不是
   本提交的判据；正确判据是 ON 构建的 `skip` 消失 / `le_hit_4B92F0` / 指纹（读数，不进 test）。

如果父级后来仍想要一条硬守卫，**能红的形状**只能是纯源码的集合不交测试，而不是计数断言：

- 新建 `tools/test/dabi-shim-shell-list.test.mjs`（`/** @env pure @kind gate @why ... */`），读
  `src/gen/lift_iat.cpp` 中 `kTakeControlImports[]` 的 `{module, name}` 列表与
  `src/gen/lift_iat.h` 的 `shimShellMigrated()` 里的 `(m == ..., n == ...)` 行，断言两集合不相交；
  改坏方式：把 `destroywindow`/`showwindow`/`sendmessagea` 任意一行加进
  `shimShellMigrated` ⇒ 测试红。
- 这条只能守“回调生产者误入壳”，**不能**守“漏槽”（漏槽由生成期 fail 守），也**不能**守
  “非 IAT 绝对调用”（那是发射器形状，应归 `dabi-jmp-handoff` 那类发射器测试）。
- 按 §5.3 默认**不加** mutation 条目；如果真加，必须用 `--match` 实测红，且不要用
  `lookup`/计数类读数当判据。**本文仍建议不加**。

---

## 6. win32 验证命令计划（dev 树；只写计划，未执行）

> 以下命令在 `E:\Projects\amayui-re-dev` 做；不碰 `E:\Projects\amayui-re` 的 `out` / `out-user`。
> 当前 dev `out/CMakeCache.txt` 是 `LIFT_AOT_SPLIT=8`；ON 用 **split=1** 做覆盖验证
> （与全闭包 ON 既有读数同形状；`split=8` 有单独未收口单 `REQ-01M9SCS8AKZ550C33N1R0FNG90`）。
> `--dabi-union 0x004B92F0` 在 1,332 根新 closure 下**无效**：skip 判定先于选择（`CTX.md` §6-3），不要用它当解药。
> 以下运行都是正确性/结构读数，不做墙钟 A/B；`LIFT_PROTO_DABI_STATS=1` 只读 `sync-call`/`shim-shell` 等。

### 6.0 前置

```powershell
$root = 'E:\Projects\amayui-re-dev'
Set-Location "$root\apps\emulator-lift"

node "$root\tools\experience.mjs" status    # 先看锁；当前已知 INACTIVE；⛔ 不 kill 别人的 pid
Test-Path "$root\links\install"            # 应 True
Test-Path "$root\saves\SAVE10.DAT"         # SAVE10 需要
```

### 6.1 ON + split=1 configure / build

```powershell
# 切到 split=1 前清掉 split>1 的生成物（与 docs/03-emulator/v13/on-harness/iterate.sh 同口径）
Remove-Item -Force .\out\aot\lift_aot.split.txt -ErrorAction SilentlyContinue
Remove-Item -Force .\out\aot\lift_aot.part*.ll, .\out\aot\lift_aot.part*.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=E:/Projects/amayui-re-dev/apps/emulator-lift/aot/closure.txt" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=ON" `
  "-DLIFT_AOT_SPLIT=1"

# 生成器/产物落在 out/；把 configure+build 全量留到 .tmp
cmake --build out 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-wndproc\C-on.build.log"
"build_exit=$LASTEXITCODE"
```

- `closure.txt` 可以直接作为 `--proto-dabi-file`：解析器支持 `#` 行内注释 / 空白（`lift_gen.cpp:4301-4347`），
  文件为 1,332 根（`aot/closure.txt:688-689` 等）。也可以先用 `docs/03-emulator/v13/on-harness/roots.sh all`
  生成纯 EA 文件，但没有必要。
- 为什么不 `split=8`：ON 全闭包既有读数（`specialized=797 skipped=535` 等）用 split=1 / 新 closure；
  split=8 另有未收口问题；且 ON 结束后要还原 OFF 的 split=8，所以这次先用 split=1 减少形状变量。
- 若只想重建生成器/产品，可另用 `cmake --build out --target amayui-cli`；但全量 build 是计划默认。

### 6.2 看 configure cache 与 build 日志

```powershell
rg -n "^LIFT_AOT_PROTO_DABI|^LIFT_AOT_SPLIT" .\out\CMakeCache.txt
# 期望：LIFT_AOT_PROTO_DABI 空、_FILE=.../aot/closure.txt（非空）、
#       LIFT_AOT_PROTO_DABI_SKIP=ON、LIFT_AOT_SPLIT=1

$blog = "$root\.tmp\v13-wndproc\C-on.build.log"
rg -n "\[shim-shell\] slots=|\[shim-shell\] sites=|proto-dabi: specialized=|proto-dabi:   skip 0x4B92F0|proto-dabi:   skip 0x4B99B7|proto-dabi-handoff-sites|\[IAT call-reg\]" $blog
```

期望/核读：

- 若按 §7 加 30 行：`lift-gen: [shim-shell] slots=42（...）`（当前 12 + 30）；
  若只加 29 行（不加 `timeGetTime`）则 `slots=41`。
- `proto-dabi: specialized=<N> skipped=<M> of 1332`：加槽后 `N` 应不降；精确 `N`/`M` 与 S5 直方图
  下降幅度 `<待核>`（不猜）。
- **只加 30 行时** `skip 0x4B92F0` 不应消失；按源码预计其首个原因变成
  `proto-dabi v13 S5: call site 0x4B967B matches no migrated shape`（`DestroyWindow`）；
  若出现别的更早站点，以日志为准。`0x4B99B7` 预计 `skip ... 0x4B9A17`（`SendMessageA`；
  若 `GetForegroundWindow` 已加）或 `0x4B9A02`（未加），同样 `<待核>`。
- `skip` 直方图：`rg -n "proto-dabi:   skip" $blog` 按原因归类；只看结构化计数，不做墙钟。

### 6.3 核 `@lookup_entry(0x4B92F0).kind`

生成物（split=1）是 `out/aot/lift_aot.ll`（support chunk 里的 `@lookup_entry` 在第一个选中 root
所在 chunk 中；`lift_gen_emit.cpp:10298-10352`）。selected root 会生成
`le_hit_<EA>` 标签并 `ret %LiftEntry { i32 0, ptr @g_<EA> }`，所以：

```powershell
# 0x4B92F0 被选中 ⇒ 有 le_hit_4B92F0；skip 的 root 不会写进 switch（lookup_entry 里没有它）
rg -n "le_hit_4B92F0" .\out\aot\lift_aot.ll
rg -n "i32 4952816, label %le_hit_4B92F0" .\out\aot\lift_aot.ll
```

期望：修复完成后（槽 + 回调同步 + 非 IAT 绝对调用修复）两处都命中；只加槽时不应命中（仍 skip）。
运行时也可由 S4a 的入口判据反向核：`@lift_call_guest_sync` 读
`@lookup_entry(%callee)`，`kind != 0` ⇒ `lift_proto_sync_not_dabi` 响亮停并点名 EA
（`lift_abi.cpp:1525-1545`；IR 生成见 `lift_gen_emit.cpp:10424-10451`）。因此 SAVE10 中出现
`[sync-call] ⛔ ... EA 004B92F0 不是可派发的入口` 等价于 kind != 0。

### 6.4 boot-240（正确性指纹）

```powershell
$appdata = "$root\.tmp\v13-wndproc\C-boot240\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $appdata | Out-Null

$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-wndproc\C-boot240.log"
"exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$log = "$root\.tmp\v13-wndproc\C-boot240.log"
rg -n "^stop      : stopped @ eip=00498AE4|^frames    : 240|^region    : arena in_use=108595152 peak=108595152 surfaces=21|^table     : .*misses=0|^proto-dabi: .*sync-call=" $log
```

指纹要求（`CTX.md` §2/§5；`on-harness/iterate.sh:202`）：
- `exit 0`；
- `stop      : stopped @ eip=00498AE4`；
- `frames    : 240`；
- `region    : arena in_use=108595152 peak=108595152 surfaces=21`；
- `table     : ... misses=0`；
- `proto-dabi:` 行的 `shim-shell-esp-bad=0`；`sync-call` 计数按实际路由读
  （`sync-call=… sync-call-ok=… sync-call-stop=…`；修复前 ON 该行为 0/0/0，修复后应以实际同步回调
  路径为准；`sync-call-stop` 非 0 时看 `[sync-call] ⛔` 与 `stop` 行）。

### 6.5 SAVE10 路由（指纹 / `sync-call` 读数）

SAVE10 需要私有 appdata 放 `SAVE.DAT` / `RT.DAT` / `SAVE*.DAT` / `*.STH`；
**`--appdata` 是 `%AppData%` 这一层**，存档在
`<appdata>\Local\Eushully\天結いキャッスルマイスター\SAVE\`（`saves/README.md`）。
仓库工具是 `apps/emulator-lift/tools/clean-appdata.sh <appdata>`（bash；会整目录重建并复制），
Windows 等价片段：

```powershell
$appdata = "$root\.tmp\v13-wndproc\C-save10\appdata"
Remove-Item -Recurse -Force $appdata -ErrorAction SilentlyContinue
$game = "$appdata\Local\Eushully\天結いキャッスルマイスター\SAVE"
New-Item -ItemType Directory -Force $game | Out-Null
Copy-Item "$root\saves\SAVE*.DAT", "$root\saves\SAVE*.STH", "$root\saves\SAVE.DAT", "$root\saves\RT.DAT" -Destination $game

$env:LIFT_PROTO_DABI_STATS = '1'
& .\out\amayui-cli.exe --game-dir ..\..\links\install --appdata $appdata `
  --present headless --skip-logo --audio off --time-limit 120 --log-level info `
  --plugin scripts/plugins/routes/scenario-save10-field.ts `
  2>&1 | Tee-Object -FilePath "$root\.tmp\v13-wndproc\C-save10.log"
"exit=$LASTEXITCODE"
Remove-Item Env:LIFT_PROTO_DABI_STATS -ErrorAction SilentlyContinue

$log = "$root\.tmp\v13-wndproc\C-save10.log"
rg -n "scenario-save10|^proto-dabi: .*sync-call=|\[sync-call\]|^stop      :|sync-call-stop" $log
```

- SAVE10 **只作指纹，不作 A/B**（结尾有 8 s `t.delay(SURVIVE_MS=8000)`，见
  `scenario-save10-field.ts` 与 `cb-migration/plan.md` §D）。
- 旧 closure 105 根 + 并集 `0x4B92F0` 的既有读数是 `sync-call=42 ok=42 stop=0`
  （`docs/03-emulator/v13/cb-migration/plan.md:446-452`）；新 closure 的数值以实际路由为准，
  **不**把 42 当断言。关键判据：无 `[sync-call] ⛔ ... EA 004B92F0`、`sync-call-stop=0`，
  插件退出并出现 `scenario-save10: survived`（`t.exit(0, ...)`）。
- 若 `sync-call-stop` 非 0：先看 `stop` 行 / `[sync-call] ⛔` 文案是否点名 `004B92F0`；
  那表示 `@lookup_entry.kind` 仍非 0（即 `0x4B92F0` 仍 skip）。

### 6.6 收尾：还原 OFF / split=8

```powershell
# 切回 split=8 前清掉 split=1 的单份生成物（与 iterate.sh 同口径）
Remove-Item -Force .\out\aot\lift_aot.ll, .\out\aot\lift_aot.obj -ErrorAction SilentlyContinue

cmake --preset windows-x64 `
  "-DLIFT_AOT_PROTO_DABI=" `
  "-DLIFT_AOT_PROTO_DABI_FILE=" `
  "-DLIFT_AOT_PROTO_DABI_SKIP=OFF" `
  "-DLIFT_AOT_SPLIT=8"
cmake --build out 2>&1 | Tee-Object -FilePath "$root\.tmp\v13-wndproc\C-off-restore.build.log"
"build_exit=$LASTEXITCODE"

rg -n "^LIFT_AOT_PROTO_DABI|^LIFT_AOT_SPLIT" .\out\CMakeCache.txt
# 期望：_DABI 空 / _FILE 空 / _SKIP=OFF / _SPLIT=8
```

- 测试不是常驻门禁：若实现只动清单/注释，不需要跑全量 CTest；若动到发射器或
  `ShimOutcome`/同步调用面，只按改动面跑具名用例（如
  `ctest --test-dir out -R 'lift-shim-outcome|proto-dabi|sync-call' --output-on-failure`），
  不要用全量 `ctest` 当作“已验证”。（当前分析未跑任何测试。）

---

## 7. 实现改动预览

### 7.1 必需（若只做“槽清单”这一步）

只改 `apps/emulator-lift/src/gen/lift_iat.h`：

1. **修正过时注释**：`lift_iat.h:98-104` 的判据 ②“无快速路径”和 `156-157` 的
   `timeGetTime`/`PeekMessageA` 排除段，按 2026-12-14 裁决改成：
   > 快速路径（`clock_fast` / `peek_fast`）是 U 体直呼叶子；`shim_shell_slots` 是 D 体壳清单，
   > 两者独立；加 `timeGetTime` 槽不改 `clock_fast`/`peek_fast`。
   （`PeekMessageA` 仍可留待有 D 站点时再加；本函数没有它的站点。）
2. **新增 30 行**（按现有风格：槽 EA、站点、为什么可迁）。建议在 `shimShellMigrated` 末尾、
   `globalfree` 之后追加一段带标题的批次，例如：

```cpp
    // -----------------------------------------------------------------------------------
    // ★ AOT v13 / Commit C（REQ-01M9TFPYF0ES3MT2QVAFP43GHA）：`0x4B92F0`（WndProc）的
    //   D 体 shim 站点（逐槽；站点/形态/资格见 `.tmp/v13-wndproc/analysis.md` §2/§3）。
    //   判据：stdcall / 非 kTakeControlImports / 返回只走 EAX / fn != nullptr；
    //   `timeGetTime` 的快速路径按 2026-12-14 裁决与壳迁移独立（加槽不改 clock_fast/peek_fast）。
    //   · kernel32!LoadLibraryA（stdcall/1，槽 0x0051D194）：0x4B9AA5 / 0x4B9F1E。
    if (m == "kernel32" && n == "loadlibrarya") return true;
    //   · kernel32!GetProcAddress（stdcall/2，槽 0x0051D2C8）：0x4B9ABB / 0x4B9F36。
    if (m == "kernel32" && n == "getprocaddress") return true;
    //   · user32!PostMessageA（stdcall/4，槽 0x0051D330）：0x4B9373 / 0x4BA0C1。
    if (m == "user32" && n == "postmessagea") return true;
    //   · user32!InvalidateRect（stdcall/3，槽 0x0051D334）：0x4B9420。
    if (m == "user32" && n == "invalidaterect") return true;
    //   · user32!ValidateRect（stdcall/2，槽 0x0051D338）：0x4B9482。
    if (m == "user32" && n == "validaterect") return true;
    //   · user32!GetWindowLongA（stdcall/2，槽 0x0051D33C）：0x4B94BF / 0x4B9E14。
    if (m == "user32" && n == "getwindowlonga") return true;
    //   · user32!DefWindowProcA（stdcall/4，槽 0x0051D340）：0x4B94F1 / 0x4B95D3 / 0x4B97B4 /
    //     0x4B9831 / 0x4B9B0E / 0x4B9F8D。
    if (m == "user32" && n == "defwindowproca") return true;
    //   · user32!IsIconic（stdcall/1，槽 0x0051D344）：0x4B9533。
    if (m == "user32" && n == "isiconic") return true;
    //   · user32!PostQuitMessage（stdcall/1，槽 0x0051D350）：0x4B9691。
    if (m == "user32" && n == "postquitmessage") return true;
    //   · user32!GetSystemMenu（stdcall/2，槽 0x0051D354）：0x4B98C2 / 0x4B9918；addStub（SCOPE no-op）。
    if (m == "user32" && n == "getsystemmenu") return true;
    //   · user32!RemoveMenu（stdcall/3，槽 0x0051D358）：0x4B98D0；addStub。
    if (m == "user32" && n == "removemenu") return true;
    //   · user32!SetTimer（stdcall/4，槽 0x0051D360）：0x4B9BBB；不是 kTakeControl。
    if (m == "user32" && n == "settimer") return true;
    //   · user32!GetSubMenu（stdcall/2，槽 0x0051D388）：0x4B9E6F；addStub。
    if (m == "user32" && n == "getsubmenu") return true;
    //   · user32!TrackPopupMenu（stdcall/7，槽 0x0051D38C）：0x4B9E76；addStub。
    if (m == "user32" && n == "trackpopupmenu") return true;
    //   · user32!DestroyMenu（stdcall/1，槽 0x0051D390）：0x4B9E7D；addStub。
    if (m == "user32" && n == "destroymenu") return true;
    //   · user32!ShowCursor（stdcall/1，槽 0x0051D394）：`mov esi,[槽]` @0x4BA082；
    //     站点 0x4BA092 / 0x4BA0A2（import_call_sites）。
    if (m == "user32" && n == "showcursor") return true;
    //   · user32!KillTimer（stdcall/2，槽 0x0051D398）：0x4B9674 / 0x4B981E / 0x4B9BD0 /
    //     0x4B9D80 / 0x4B9DBF。
    if (m == "user32" && n == "killtimer") return true;
    //   · user32!GetForegroundWindow（stdcall/0，槽 0x0051D3A0）：0x4B9A02；
    //     注意该站点在 `0x4B99B7` 分量，不在 `0x4B92F0` 分量。
    if (m == "user32" && n == "getforegroundwindow") return true;
    //   · user32!SetWindowPos（stdcall/7，槽 0x0051D3B4）：0x4B93FF / 0x4B94E4。
    if (m == "user32" && n == "setwindowpos") return true;
    //   · user32!SetCursor（stdcall/1，槽 0x0051D3C4）：0x4B96F2。
    if (m == "user32" && n == "setcursor") return true;
    //   · user32!ClientToScreen（stdcall/2，槽 0x0051D3DC）：0x4B9E51。
    if (m == "user32" && n == "clienttoscreen") return true;
    //   · user32!SetWindowLongA（stdcall/3，槽 0x0051D3E8）：0x4B94CE。
    if (m == "user32" && n == "setwindowlonga") return true;
    //   · user32!LoadMenuA（stdcall/2，槽 0x0051D3F0）：0x4B9E1B；addStub。
    if (m == "user32" && n == "loadmenua") return true;
    //   · user32!DrawMenuBar（stdcall/1，槽 0x0051D3F4）：0x4B9A35；addStub。
    if (m == "user32" && n == "drawmenubar") return true;
    //   · user32!SetCursorPos（stdcall/2，槽 0x0051D418）：0x4B93EC。
    if (m == "user32" && n == "setcursorpos") return true;
    //   · user32!GetSystemMetrics（stdcall/1，槽 0x0051D41C）：`mov esi,[槽]` @0x4B9743；
    //     站点 0x4B974B / 0x4B9758 / 0x4B9764 / 0x4B9774（import_call_sites）。
    if (m == "user32" && n == "getsystemmetrics") return true;
    //   · kernel32!OutputDebugStringA（stdcall/1，槽 0x0051D1AC）：thunk 站点
    //     0x4B950F→0x5C33D8、0x4B9592→0x5C33DE、0x4B969C→0x5C33E4。
    if (m == "kernel32" && n == "outputdebugstringa") return true;
    //   · kernel32!DeleteFileA（stdcall/1，槽 0x0051D1A0）：thunk 站点 0x4B966B→0x5C334E。
    if (m == "kernel32" && n == "deletefilea") return true;
    //   · kernel32!FreeLibrary（stdcall/1，槽 0x0051D190）：thunk 站点 0x4B9AEE→0x5C3306、
    //     0x4B9B00→0x5C330C、0x4B9F6D→0x5C3312、0x4B9F7F→0x5C3318。
    if (m == "kernel32" && n == "freelibrary") return true;
    //   · winmm!timeGetTime（stdcall/0，槽 0x0051D450）：0x4B9BA9 / 0x4B9FF8；
    //     FastShim::ClockMs 与壳清单独立（2026-12-14 裁决）。
    if (m == "winmm" && n == "timegettime") return true;
```

> 说明：上列 30 行不包含 `DestroyWindow` / `ShowWindow` / `SendMessageA`（3 个回调生产者），
> 也不重复 `GetClientRect` / `MessageBoxA`（已在清单）。`lift_iat.cpp` **不需要改**：
> `kTakeControlImports` 保持权威名单；`IatModel` 已经按注册表建模，`mayTakeControl` 逻辑不变。
> 本文件头注的 `fast` 判据/排除段需要按 §7.1-1 修正；`PeekMessageA` 这次不加（本函数无站点）。

### 7.2 若目标是“让 `0x4B92F0` 真 specialized”，还需要（不属于槽清单）

1. **`lift_gen_emit.cpp` 的 S5/D 判据（4 个非 IAT 绝对调用）**：
   当前（`5801-5808`）：

   ```cpp
   if (op.kind == OpKind::Reg) {
       statically_resolved = structure_.import_call_sites.count(in.ea) != 0;
   } else {
       std::uint32_t slot = 0;
       statically_resolved = absoluteSlotEa(op, &slot);
   }
   ```

   最小改法是把 `Mem` 的“已解析”再限定为 `import_slots`：

   ```cpp
   } else {
       std::uint32_t slot = 0;
       statically_resolved = absoluteSlotEa(op, &slot) &&
                             structure_.import_slots.count(slot) != 0;
   }
   ```

   这样 `call [0x55E1B8]` 等会走后续的“动态目标 HANDOFF”（`5809-5832`），而不是落入最终
   S5 `fail`。这是**发射器改动**，必须另有口径/复核；不是槽清单能覆盖的。
2. **`kTakeControlImports` 回调生产者 → S4b 同步调用**：
   `DestroyWindow` / `ShowWindow`（`0x4B92F0` 分量）与 `SendMessageA`（`0x4B99B7` 分量）
   应走 `@lift_call_guest_sync` 路径（设计 §13.3.4；`lift_gen_emit.cpp` 的同步调用面、
   `user32_window.cpp` 的 shim 迁移）。这需要改 shim/generator，远超 `lift_iat.h`；本次不展开。
3. **文档 / 需求单**：归父级在 `main` 更新；本仓 `dev` 只做代码，`data/**` / `docs/**` 不在 dev 改
   （AGENTS §14.3）。本报告只落 `.tmp`。

---

## 附录 A：本次跑过的只读命令与读数

```text
git rev-parse HEAD
  b971d6ec69b63960261ff101677a52028be98a3c
git status --porcelain
  （空）

node tools/experience.mjs status
  INACTIVE —— 体验锁不存在（C:\Users\liaoh\AppData\Local\Temp\amayui-re-experience.json）

node tools/disasm-fn.mjs show 0x4B92F0 --lst
  函数 sub_4B92F0；.lst 294113-295253（1141 行）；.c 140961-141542（582 行）

rg -n "004B92F0|004B99B7" apps/emulator-lift/aot/closure.txt
  688:0x004B92F0  # why: indirect-entry
  689:0x004B99B7  # why: indirect-entry

rg -n "0x004B931D|0x004B95CC|0x004B9855|0x004B99E0|0x004B9331|0x004B984A|0x004B9869" \
  .tmp/radical-aot/conditions/closure-fresh.txt
  1810 0x004B931D; 1812 0x004B9331; 1813 0x004B95CC; 1816 0x004B984A;
  1817 0x004B9855; 1819 0x004B9869; 1820 0x004B99B7; 1823 0x004B99E0
  （旧 closure 同函数切碎根；新 closure 只留 0x4B92F0/0x4B99B7）

node tools/cli.mjs disasm-at cases --ea 0x4B9338
  jpt_4B9338 13 cases; jpt_4B9869 9 cases; jpt_4B9C42 11 cases
node tools/cli.mjs disasm-at cases --ea 0x4B9869
  jpt_4B9869 [2] → loc_4B99B7

node tools/cli.mjs disasm-at at --ea 0x4B9373 --bytes 12
  004b9373 FF 15 30 D3 51 00 ...   # call [0x0051D330] PostMessageA
node tools/cli.mjs disasm-at at --ea 0x4B9743 --bytes 6
  004b9743 8B 35 1C D4 51 00       # mov esi,[0x0051D41C] GetSystemMetrics
node tools/cli.mjs disasm-at at --ea 0x4BA082 --bytes 6
  004ba082 8B 35 94 D3 51 00       # mov esi,[0x0051D394] ShowCursor

# 逐站点解码（inline node + tools/lib/ledger.mjs 的 readPeSections/readBytesAt；只读）
#   direct IAT 45 sites / 29 slots；thunk 9 sites / 5 slots；reg-import 6 sites / 2 slots；
#   non-IAT absolute 4 sites；总 call = 128。
# 完整清单见 §2.2。

rg -n "0x004B99B7|0x004B92F0|0x004B967B|0x004B9689|0x004B9A02|0x004B9A17|0x004B9A2E" \
  corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst
  # 函数范围与 0x4B99B7 路径均在上表；细节见 §2
```

源码/文档引用（行号以当前 HEAD 为准）：

- `apps/emulator-lift/src/gen/lift_iat.h:79-85`（`absoluteSlotEa`）、`:98-104` / `:156-157`
  （过时快速路径注释）、`:158-237`（`shimShellMigrated` 当前 12 槽）。
- `apps/emulator-lift/src/gen/lift_iat.cpp:51-62`（`kTakeControlImports` 10 项）、`:64-70`
  （`mayTakeControl`）、`:74-98`（`buildIatModel`）。
- `apps/emulator-lift/src/gen/lift_gen.cpp:2702-2704`（closure root 不合并）、`:4859-4867`
  （`shim_shell_slots` 构造）、`:4936-4944`（`clock_direct_sites`）、`:4968-4972`
  （`peek_direct_imports`）。
- `apps/emulator-lift/src/gen/lift_gen_emit.cpp:5666-5672`（direct 壳）、`:5687-5696`
  （thunk 壳）、`:5714-5722`（reg 壳）、`:5751-5782`（静态 guest call）、`:5801-5832`
  （动态 HANDOFF 判据）、`:5841-5843`（S5 fail）、`:5870-5958`（壳 IR 形状）、
  `:10298-10352`（`@lookup_entry`）、`:10336-10351`（`le_hit_<EA>` 返回 kind 0）、
  `:11114-11163`（`protoDabiNeedsCpuReason`）。
- `apps/emulator-lift/src/core/shims.cpp:174-217`（`add`/`addUnimplemented`/`addStub`）、
  `:731`（`cpu.eax() = call.result`）、`:640-653`（`invokePrepared` cleanup）。
- `apps/emulator-lift/src/aot/lift_abi.cpp:1525-1545`（`lift_proto_sync_not_dabi`）；
  `src/entry/run_app.cpp:2400-2415`（`proto-dabi:` stats 行字段）。
- `apps/emulator-lift/src/core/aot_hook_ea.h`（hook EAs `0x4BAA33` / `0x4BA718`）；
  `apps/emulator-lift/src/core/plugin_opcode_ea.h:36`（`0x4BB412`）。
- `docs/03-emulator/aot-function-abi-design.md` §13.3.2 / §13.3.3 / §13.3.4 / §13.4；
  `.tmp/radical-aot/p35/s3-report.md:287-290`（返回通道审计）；
  `.tmp/radical-aot/p35/migrate-report.md:191-203`（迁移六条件）。
- `docs/03-emulator/v13/on-harness/iterate.sh:16-25` / `:289-311` / `:338-354` /
  `:465-478`（最新 ON/还原 harneess 口径；win32 用 `windows-x64` 预设 + 本 §6 路径）；
  `.tmp/radical-aot/p35/iterate.ps1:3-6` 写死 `E:\Projects\amayui-re` 路径且用 split=8，
  不作为 dev 口径。

---

## 附录 B：`<待核>` 清单（需要实际 build/run 才定的）

1. **`0x4B99B7` 分量边界**：源码按 closure root + `foldJumpTableCaseRoots` 判为独立于
   `0x4B92F0`；但 `cjmp/design.md` §Q3.4 把 `0x4B9A02` 记在 `0x4B92F0`“内”。需 ON 构建日志的
   `skip 0x4B99B7`（以及 `skip 0x4B92F0` 的站点）确认；若 `0x4B99B7` 未出现在 skip，需重新核
   分量图。
2. **加 30 槽后的首个 `skip 0x4B92F0` 站点**：源码按 EA 顺序预计 `0x4B967B DestroyWindow`；
   emission/block 遍历顺序可能不同；以构建日志为准。
3. **`specialized/skipped` 精确变化**：`specialized=797 skipped=535` 是当前新 closure ON 读数；
   30 槽对其它根（不只 WndProc）的解锁量、S5 直方图下降量，需实测。
4. **S5/B guest-call resume / D-D canonical**：本函数源码无证据；但 `0x4B92F0` 的 51 条静态
   guest call 目标是否全部 dispatchable、是否出现新的 D-D canonical 检查红，需构建日志/IR 确认。
5. **修复后 `@lookup_entry(0x4B92F0).kind == 0` / boot-240 / SAVE10**：需槽 + S4b + 非 IAT
   绝对调用发射器修复后实跑；`sync-call` 具体数值与 `sync-call-stop=0` 以实际路由为准
   （旧并集 42/42/0 不是新 closure 的断言）。
6. **`split=8`**：未在 1,332 根下重测（`REQ-01M9SCS8AKZ550C33N1R0FNG90` 仍 open）；本计划用
   split=1，OFF 收尾才回 split=8。
7. **非 IAT 绝对调用目标**：`0x55E1B8` 等运行期值是否总是可派发（guest 函数 / shim 桩）需运行期
   验证；若某次运行命中非入口 EA，会按动态 HANDOFF 的 trampoline 语义响亮停（这是正确的失败面，
   不是放宽）。
8. **`0x4B99B7` 的 `GetForegroundWindow` 是否已入槽**：若只加 §7.1 的 30 行（含
   `GetForegroundWindow`），`0x4B99B7` 的首个 skip 预计是 `0x4B9A17 SendMessageA`；若不加
   `GetForegroundWindow`，则是 `0x4B9A02`。以实际选择集为准。

---

## 附录 C：实现 diff 摘要（便于父级收口）

```text
A. 仅槽清单（本次可落 dev）：
   M apps/emulator-lift/src/gen/lift_iat.h
     - 更新 :98-104 / :156-157 的过时快速路径排除注释（2026-12-14 裁决）
     - 在 shimShellMigrated() 末尾加 30 行 + 逐槽理由注释
   （无 lift_iat.cpp 改动；无 shim 实现改动；无文档/需求单改动）

B. 若目标包含“0x4B92F0 真 specialized”（需要另裁/另提交）：
   M apps/emulator-lift/src/gen/lift_gen_emit.cpp
     - emitProtoCall 的 Op::Mem statically_resolved 用 import_slots 再限定
       （4 个非 IAT 绝对调用走动态 HANDOFF）
   M apps/emulator-lift/src/win32-shim/user32_window.cpp / gen 同步调用面（S4b）
     - DestroyWindow / ShowWindow / SendMessageA 改同步调用（非壳）
   （文档/需求单由父级在 main 更新）
```
