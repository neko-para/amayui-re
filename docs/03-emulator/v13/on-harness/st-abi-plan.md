# `%st` ABI = 0 的静态读数 —— 怎么做、读出来长什么样

> 落点：`.tmp/v13-onmac/st-abi-plan.md`（计划）+ `.tmp/v13-onmac/st-abi.mjs`（**可机械执行**的实现）。
> ⛔ 本文件**不含任何读数**：现在 `out/` 是 OFF 产品档，`%st` 在 OFF 里只有 U 臂的含义，
> 数出来不是“v13 的 `%st` ABI=0”这件事。
> 前置读数（父级 2026-12-14 本机）：`out/` = OFF / HEAD `948ad38e` / boot-240 绿（见 `plan.md` §2.1）。

---

## 1. 这条待办的原话，以及它到底在问什么

- `CTX.md` §4.2 第 1 条（**原文**；目标形状在 `docs/03-emulator/aot-function-abi-design.md` §13）：
  > **`%st` ABI = 0 的静态读数**：`measure-st-abi` 被**停止**、未产出 ⇒ 重派一次即可（读 `.ll` 快照或
  > 重建 ON 50 根，按"边界类别"分类统计 `%st` 的 GEP/load/store，并点名**任何非边界访问**）。

- 设计里给它定的**判据**（§12 第 7 条 #6 / §3.6 / §13.3.2）：
  > `%st` 是 D-ABI 的 **canonical guest-state 指针**（= `%GuestState` 的物化值），**不是 x87 栈**。
  > 正常 guest call/return 不落 `%st`；`%st` 只在 **shim / SEH / 可观察指令（`pushad/popad`、
  > `pushfd/popfd`、`int/iret`、`rep`）/ 未翻译 fallback** 这些**边界**上合法。
  > §13.3.2 的终态：**调用点不再出现 `%st`**，调用点只 `extractvalue %ShimOut`。

⇒ 所以这条读数不是“数 `%st` 有多少”，而是回答两个问题：

1. **合法的边界访问**都在哪些类别里、各多少（GEP / load / store 三个数）；
2. **有没有**落在边界之外的访问 —— 有就必须**点名到函数 / 块 / 行**（那才是“判据红”）。

⚠ 三个容易搞错的地方，先钉住：

- **`%st` 在 D 体里指向 `HostCtx.state`（`%host+0`），在 U 体里指向 `X86` 前缀（`%cpu+0`）**——
  同一个名字、不同窗口（设计 §3.6 证据 B）。所以**不能把两种形状混在一起报一个数**（§4.1）。
- **`%st` 只覆盖 0..36**（8 GPR + eflags@32 + eip@36）。段 / x87 / XMM / `insns` 走的是 `%cpu` 的
  其它偏移（52 / 128–134 / 1664），**不是 `%st`**（设计 §3.6 证据 A/B）。⇒ offset 超出 0..36 的
  `%st` 用法本身就是异常，要单独点名。
- **`st_abi_arg_store` 不在这个门里**（设计 #6 的 v14/N1 修正）：按 ABI 把 callee 的 live-in
  **写进** canonical 的那一类 store 是**另一个分母**，⛔ 不许并进来假装 gate 的 0 可达。

---

## 2. 判据的机械形态（先给结论）

> **一条 `%st` 访问是“合法的”当且仅当它所在的块能被归到一个**边界发射点**：**
> `prelude`（D 体 synthetic entry）· `exit_commit`（真 `ret` 出口）· `handoff` · `stop` ·
> `host_boundary_*`（`@shim_*` 薄壳 / `@lift_call_guest_sync*` / `@lift_proto_*` helper 调用前的同步窗口）·
> `rep_region`（`@lift_proto_rep_bulk`）· `fault_cold`（`@lift_proto_fault_commit`）·
> `thunk_in/out` · `wrapper_sync/out`。
> **归不进去的 = `non_boundary`，逐条点名**（`file:line` + 函数 + 块 + offset + 原文）。

这个定义的好处：**分类规则是“块的归属”，不是“access 的语义”** ⇒ 每条都能被人复核，
而且总账必须闭合（§5.2），不会“数漏了看起来还很好看”。

---

## 3. 用什么工具：`llvm` 还是纯文本？—— 本机实测的工具面

`which` 的结果（2026-12-14 本机）：

| 工具 | `which` | 说明 |
|---|---|---|
| `llvm-nm` | **MISSING** | PATH 里没有 |
| `llvm-dis` | **MISSING** | PATH 里没有 |
| `llvm-objdump` | **MISSING** | PATH 里没有 |
| `opt` | **MISSING** | PATH 里没有 |
| `clang` | `/usr/bin/clang` | **Apple clang 17.0.0**（`Target: arm64-apple-darwin25.3.0`） |
| 家目录 LLVM | `/opt/homebrew/opt/llvm/bin/{llvm-nm,llvm-dis,llvm-objdump,opt,llvm-config}` | **Homebrew LLVM 23.1.4**（`llvm-nm, compatible with GNU nm; Optimized build`）—— 在，但**不在 PATH** |

⇒ 工具有，但要写全路径；而且**它们都不是这件事的正确工具**：

| 方案 | 能不能回答“这条访问属于哪个边界类别” | 结论 |
|---|---|---|
| `opt -verify` / `opt -passes=…` | ❌ 只能证明 IR 合法 / 跑数据流分析，**不知道“这条是由 prelude 还是 HANDOFF 发射的”** | 不需要：IR 合法性**构建已经证过**（8/8 份 `clang -c -O2 -flto` 全过才会链） |
| 自己写 LLVM pass | ❌ 要新写语义分析 + 编译，等于给“读数”造第三个实现（AGENTS §12.8 的禁令精神） | 不做 |
| `llvm-nm` 读 obj | ⚠ 只能给符号表（有哪些 `@g_*` / `@lift_cc_*`） | 本读数用 `.ll` 的 `define` 行代替，够用 |
| **纯文本扫 `.ll`** | ✅ 可行：`.ll` 是**生成器的输出文本**（不是 clang 反编译的），名字与行结构都是**确定**的 | **主方案** |

**为什么文本扫描在这里可靠（三条硬理由）**：

1. **拼写面是发射器写死的**：所有 canonical 访问都是 `getelementptr i8, ptr %st, i64 N`
   （N ∈ {0,4,…,36}），设计 §3.6 证据 A 已在 ON 的 8 份 `.ll` 上验过 227,702 条、`min 0 / max 36`，
   且“作为调用实参 **0** 次 / 变量索引 GEP **0** 条 / `inbounds`·`bitcast`·`memcpy` **各 0**”。
2. **一行一条指令**：`lift-gen` 用 `text += "…\n"` 逐条拼（`lift_gen_emit.cpp` 的 `add()`/`put()`），
   唯一的多行结构是 `switch i32 %kind [ … ]` 的 case 列表，而它**不含指针操作数**。
   ⇒ 行扫是完整的（脚本另有 `rg -o | wc -l` 式的**总账闭合**自检兜底，§5.2）。
3. **块名/函数名是判据的一部分**：`entry_pdabi` / `pd_v1_ok_*` / `pd_sh_esc_*` / `st_done_*` / `th_live`
   这些名字**就是**发射点的身份。换成 LLVM 工具反而拿不到这层信息（它只看到 `%t123`）。

⚠ 版本口径（如果将来真要用 `opt -verify`）：**必须用同一个 clang 版本**（Apple clang 17），
不要用 Homebrew LLVM 23 去 verify 17 生成的文件（属性 / 语法面会互相不认），否则会得到“IR 不合法”的假红。

---

## 4. 访问怎么数：**三个必须处理的坑**

### 4.1 先按**函数形状**拆，否则分母没有意义

| shape | 判据（符号名） | `%st` 是什么 | 进不进 ABI=0 判据 |
|---|---|---|---|
| `d_body` | `@g_<EA>_s`（`define %g_<EA>_out`） | `HostCtx.state`（`%host+0`） | ✅ **只有它进** |
| `thunk` | `@g_<EA>`（`define %GuestRet`） | `%host+0`（**临时名**，见 §4.2） | ⚠ 单列（v0b 语义，设计 §12 #6 的“未翻译 fallback”类） |
| `dabi_wrapper` | `@lift_cc_<EA>` 且函数体里有 `call ptr @lift_proto_host` | 同上（base = 那个 call 的结果） | ⚠ 单列（host 边界） |
| `u_body` | `@lift_cc_<EA>`，**没有** `@lift_proto_host` | `X86` 前缀（`%cpu+0`）＝**寄存器面本身** | ❌ 不进（它就是被替换的基线） |
| `shim_shell` | `@shim_*` | 不该有 | ⚠ 有就是异常 |

⇒ **把整棵树混成一个数（比如把 U 臂的 14 万 store 和 D 体的几百条加在一起）等于什么都没说。**
本仓自己的历史读数（§12 第 7 条：`%st` 178,501/142,948）就是**全树**口径 —— 那份数字不能直接当
v13 的判据，必须按上表重切。

### 4.2 三种 canonical base 的**拼写**（少认一种就漏一大块）

| # | 谁 | 拼写 | 出处 |
|---|---|---|---|
| ① | D 体 | `%st = getelementptr i8, ptr %host, i64 0` | `lift_gen_emit.cpp:10630`（`finalizeProtoV1` 的 prelude） |
| ② | U 体 | `%st = getelementptr i8, ptr %cpu, i64 0` | OFF 产物实测（`lift_aot.part00.ll:476`） |
| ③ | thunk `@g_<EA>` | **临时名**：`%tN = getelementptr i8, ptr %host, i64 0`（⛔ 不叫 `%st`） | `lift_gen_emit.cpp:10395-10396`（`emitProtoThunk` 用 `tmp()`） |
| ④ | P2b wrapper `@lift_cc_<EA>` | `%tN = call ptr @lift_proto_host(ptr %cpu)`，再 `gep i8, ptr %tN, i64 4*slot` | `lift_gen_emit.cpp:10477-10490` |

⚠ **这条是“照文档写脚本会错”的地方**：只 grep `%st` 会**完全漏掉 thunk**（③），
也会漏掉 wrapper 的入口同步（④）—— 而 thunk 恰恰是“表项 / 间接 / host 边界”的落点。
反过来，**不能**把任意 `getelementptr i8, ptr %cpu, i64 0` 都当 base 定义：
wrapper 的 slot 0 就是 `gep %cpu, 0`，那是**offset 0 的访问**，不是 base（脚本里踩过这个坑，
已按“只有 `%st` / thunk 的第一个 `%host+0` / `@lift_proto_host` 的结果才是 base”钉死）。

### 4.3 load/store **不写 `%st`**——它走 GEP 的临时值

真实形状（OFF 产物 `lift_aot.part00.ll` 实测）：

```llvm
%t1 = getelementptr i8, ptr %st, i64 20      ; ← 只有这里出现 %st
%t2 = load i32, ptr %t1, align 4             ; ← load 的操作数是 %t1
%t3 = getelementptr i8, ptr %st, i64 16
store i32 %t2, ptr %t3, align 4              ; ← store 的操作数是 %t3
```

⇒ **在 load/store 那一行 grep `%st` 会得到 0**（这是最容易得出“load=0/store=0”假读数的一步）。
正确做法：**块内数据流** —— 收集本块所有 `%tmp = gep i8, ptr <base>, i64 N`，
再把 `load/store` 的指针操作数 `%tmp` 映射回去。
GEP 的寿命是**块内**的（发射器的 `st_gep_` 缓存在块首/出口清空，设计 §12 第 10 轮的
“GEP 是块内寿命，⛔ 不该跨块复用”），所以“同块映射”不只是够用，而是**语义正确**的做法；
跨块使用同一个 GEP 临时值反而是要抓的 dominance 类 bug（脚本记为 `cross-block`/`unexpected-gep-use`）。

---

## 5. 分类规则（可机械判定，逐条可复核）

### 5.1 块名 → 类别

**D 体**（`@g_<EA>_s`）：

| 块名（正则） | 类别 | 依据（发射点） |
|---|---|---|
| `entry_pdabi` | `prelude` | `finalizeProtoV1` 的 synthetic entry（`lift_gen_emit.cpp:10629-10635`） |
| `pd_v1_(ok\|commit\|out)_<n>` | `exit_commit` | `dabiCommitAndReturn`（`:10298-10305` 起，每 ret 站点一套 label） |
| `pd_sh_(ok\|esc)_<a>_<b>` | `shim_shell_exit` | `emitProtoCallShell`（`:5550-5592`） |
| `pd_d2d_(ok\|esc)_<a>_<b>` | `d2d_exit` | `emitProtoCall` 的 D→D 分支（`:5278-5310`） |
| `st_*` | `rep_region` | rep 快路径 / 逐元素臂（`:7011-7130`） |
| `bb_<EA>`（其它） | **看“下一个边界事件”**（下表） | 见 5.1.1 |

**thunk**：`entry` → `thunk_in`，`th_live` → `thunk_out`（`emitProtoThunk` 的 live-in 装载 / live-out 写回）。
**wrapper**：`pd_go` → `wrapper_sync`，其余 → `wrapper_out`。

#### 5.1.1 `bb_<EA>` 的“下一个边界事件”规则

`bb_*` 里出现 canonical 访问，几乎都是**就在边界之前**（发射器先把 9 槽 + eip 写进 canonical，
再发 HANDOFF / 停机 / 薄壳调用）。所以：**从这条访问往后、在同一个块里找第一个边界事件**，
事件决定类别；一个都没有 ⇒ `non_boundary`。

| 事件（行内匹配） | 类别 | 发射点 |
|---|---|---|
| `ret %g_<EA>_out` | 看 status：`i32 1073741824, 0` → `handoff`；`i32 1, 0` → `stop`；其余（`select` 产生） → `exit_commit` | `emitProtoHandoffImpl`（`:5145-5190`）/ `emitProtoStop`（`:5192-5235`）/ `dabiCommitAndReturn` |
| `call %ShimOut @shim_*` | `host_boundary_shim` | `emitProtoCallShell`（`:5530-5545`） |
| `call … @lift_call_guest_sync*` | `host_boundary_callback` | S4a 的同步调用（`:9863-9885`） |
| `call … @lift_proto_rep_bulk` | `rep_region` | rep 闸门（`:7014-7020`） |
| `call … @lift_proto_fault_commit` | `fault_cold` | 停机前的精确提交（`:5206-5211`） |
| `call … @lift_proto_*`（其它） | `host_boundary_helper` | clock / peek / host hook / d2d 计数等 |
| `call … @g_<EA>_s` | `guest_call_site` | D→D 调用点（**应当为 0**：D→D 的 live-in 走 byval 结构体 `%g_<T>_in`，⛔ 不写 canonical；`emitProtoCall` 还有一条生成期硬判据，D→D 站点前出现 canonical 访问就 `fail()`，`:5248-5253`） |
| `call … @lift_dyn` | `indirect_dispatch` | 间接目标 |

⚠ 这条规则的**可复核性**：报告里每条 `non_boundary` 都带 `file:line` + 块名 + offset + 原文行，
人可以直接去看“它后面到底有没有边界事件”。脚本**不猜**语义，只执行这条规则。

### 5.2 总账必须闭合（防“数漏了还好看”）

脚本自己核三条：

1. `Σ(所有类别).gep == 文件里匹配到的 GEP 总数`（load / store 同理）；
2. 每条 **base 定义行**单独计数（`base_defs`），⛔ 不算访问；
3. 直接 `getelementptr i8, ptr %cpu|%host, i64 N`（N ∉ 0..36）单列 `skipped_noncanonical`
   —— 那是 fs_base / x87 / XMM / `insns`，**不是** GPR 面（设计 §3.6 证据 B）；单列是为了“没静默丢”。

不闭合 ⇒ `closed=no` + 退出码 5（读数不可用）。

---

## 6. 读数长什么样（格式已定，跑完直接贴这张表）

`node .tmp/v13-onmac/st-abi.mjs` 的输出就是四节（本文件只给形状，⛔ 不含任何值）：

```
# st-abi reading —— <ISO 时间>
# dir=<…>/out/aot
# parts=8 functions=… lines=… bytes=…
# base 定义行（不是访问，单列）：…
# 跳过：直接 GEP %cpu|%host 但 offset 不在 0..36（fs_base / x87 / insns 等，不是 GPR 面）：…

## 1. 按函数形状
shape           functions        gep       load      store
d_body                  …
thunk                   …
dabi_wrapper            …
u_body                  …
shim_shell              …
other                   …

## 2. 按边界类别
category                      gep     load    store
prelude                         …
exit_commit                     …
handoff                         …
stop                            …
host_boundary_shim              …
host_boundary_callback          …
host_boundary_helper            …
rep_region                      …
fault_cold                      …
indirect_dispatch               …
guest_call_site                 …      ← 应为 0
d2d_exit                        …
shim_shell_exit                 …
thunk_in / thunk_out            …
wrapper_sync / wrapper_out      …
u_body                          …      ← 信息面，不进判据
non_boundary                    …      ← **要点名**

## 3. 非边界 / 异常条目（逐条点名 = “判据红”的唯一落点）
kind                           file:line        fn          block        detail
non-boundary                   partNN.ll:12345  g_40XXXX_s  bb_40YYYY    offset=8（该块里之后没有边界调用/终结子）
    %tN = getelementptr i8, ptr %st, i64 8
…（kind ∈ non-boundary / non-boundary-load / non-boundary-store /
      offset-outside-spelling-surface / direct-base-use / unexpected-gep-use）

## 4. 封闭性自检
scanned  gep=… load=… store=…
sum-cats gep=… load=… store=…
closed=yes|NO
```

**怎么读这张表（判据，不是数值）**：

- `d_body.non_boundary == 0` 且 §3 没有 `non-boundary*` ⇒ **“调用点不出现 `%st`”这条在静态面上成立**。
- `d_body.prelude` 的 `load/store` 应当为 **0**（D 体的 live-in 走 byval `%g_<F>_in %ins` 的
  `extractvalue`，**不从 canonical load**，`finalizeProtoV1:10631-10634`）；prelude 只有 1 条 base 定义。
- `guest_call_site` 应当为 **0**（D→D 的 live-in 是结构体实参，且生成期有硬判据）；
  非 0 ⇒ 要么规则漏了（先查 §5.1.1 的事件规则），要么真的出现了 canonical 写回 —— 后者是设计 §12 #6 的红。
- `thunk_*` / `wrapper_*` / `u_body` 是**信息面**：它们的存在本身是设计承认的残留（§0 #6 的
  v12/E：表项 / 间接 call / host 边界 / U-D 桥 / 1,446 非结构化 callee 仍经 v0b thunk 落 `%st`）。
  ⇒ 报它们是为了“P2b 完成 ≠ #6 字面兑现”这件事有数，**不是**为了把它们清零。
- 量与结构对账（都是 win32 的历史读数，⛔ 不是 mac 的预期）：设计 §3.6 证据 A = 227,702 条 `%st` GEP
  （8 份 ON `.ll`，`min 0 / max 36`）；§12 第 7 条记过全树 `%st` store/load = 178,501/142,948。
  同一个 HEAD、同为 split8 时，新读数应当和它们**同量级**；差一个数量级说明**扫描漏了一类 base**
  （§4.2），而不是“ABI 变好了”。

---

## 7. 前置条件与已知边界

1. **必须用 ON 产物**。`st-abi.mjs` 会先看有没有 `@g_<EA>_s`；没有就报错退出（`--allow-off` 只用于
   验证脚本本身不崩，那种读数⛔ 不要记录）。
2. **`.ll` 必须是这次 ON 构建的**：`iterate.sh` 的 `stale_artifacts` / `ll_newest_mtime` 就是为这个。
3. **块名是发射器的名字**（`entry_pdabi` / `pd_v1_*` / `pd_sh_*` / `st_*`）：改发射器 = 改这张表。
   ⇒ 报告会**兜底**：任何没匹配上规则的块名都归 `non_boundary`（而不是静默算成合法）。
   若哪天 §3 冒出一批**同一前缀**的 `non_boundary`，先怀疑“发射器改名了”，不是“语义坏了”。
4. **不含 `@lift_old_<EA>`**（多 entry component 的非根入口，旧 ABI body）：它们的 `%st` 是 `%cpu+off`
   的旧形状，落 `other` 形状行。这类 root 在 26/50 档里没有站点（26 档 `specialized=24`），
   全闭包档会有 ⇒ 那时 `other` 行会变大，属预期。
5. **`%host` 的其它字段**（`HostCtx` 在 state 之后的成员）不在这条读数里：脚本对 `%host`/`%cpu` 的
   直接 GEP 只在 offset 0..36 算 canonical，其余进 `skipped_noncanonical`。
6. **这条读数是“静态面”**，与运行期计数（`LIFT_PROTO_DABI_STATS=1` 的 `shim-bytes` /
   `fault-state-store` / `rep-bulk`）**分母不同**：静态数“IR 里有几条”，动态数“真的走到几次”。
   两者对得上才是强证据；只有静态数时，只能说“IR 形状如此”（设计 §12.6 的“计数不是判据”同样适用）。

---

## 8. 跑法（一条命令）

```bash
# 1) 先做一次 ON 构建（50 根是 CTX §4.2 点名的档；26 根是最小复现集）
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-50.txt --label x50 --stats

# 2) 静态读数（默认读 apps/emulator-lift/out/aot；可 --json 落一份给 diff）
node .tmp/v13-onmac/st-abi.mjs
node .tmp/v13-onmac/st-abi.mjs --json .tmp/v13-onmac/st-abi-x50.json

# 3) 收工：out/ 回 OFF
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore
```

⚠ 第 2 步**不依赖**第 1 步的跑是否绿：静态读数只读 `.ll`。所以“ON 跑红但 `.ll` 已生成”时，
这条读数照样可以做（而且那时它更有价值：它是**唯一**能证明“调用点没有 `%st`”的观察面）。
