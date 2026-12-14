# split=8 设计复审（REQ-01M9SCS8AKZ550C33N1R0FNG90）

- 日期：2026-12-15；只读复审（未改产品代码、未 commit、未构建、未跑会写盘的测试、未 kill 进程）
- 复审对象：`.tmp/v13-wndproc/split8-design.md`
- 代码树：`E:\Projects\amayui-re`（HEAD `b971d6ec`）；现成产物在 dev 树 `E:\Projects\amayui-re-dev\apps\emulator-lift\out\aot\lift_aot.ll`（HEAD 同为 `b971d6ec`，仅 `lift_iat.h` 有 C1 未提交改动）
- 产物读数（只读）：`lift_aot.ll` = **162,158,545 B**（字符数 162,133,472，utf-8 多字节注释）；prologue = **5,900 B**；chunk 合计 = **162,152,645 B**；chunk 数 = **8,331**；选中 D 分量（`define i32 @lift_old_*`）= **807**；support chunk = **223,805 B**；最大 chunk = **2,814,071 B**（`4CE040`）；42 个 `@shim_p0_*` 壳、17 个槽在 D 体里实际被调用；1,614 个 `%g_*` 类型行 + 4 个基础类型。

## 0. 结论

**approve with changes（不 stop）。** 方案的方向、跨份 declare 路线、support header/definitions、LPT、空份 `-` 与 OFF 分流都成立；没有发现无法用 declare 解决的跨份引用，也没有发现 LPT 必超 20 MiB 或 OFF 字节必变的硬反证。

必须补/改的点（按优先级）：

1. **把“实际 selected 集合”从 `emitBodies` 显式传到 `emitModuleSplit`**。现在 `eff_proto` 是 `emitBodies` 的局部变量（`lift_gen_emit.cpp:11691-11756`），`emitModuleSplit` 只拿到原始 `ir_target`，并用原始请求集钉桶（`:12631-12636`）。新逻辑的支撑发射、`@lookup_entry`、header 需求、LPT 分桶都必须用**跳过后的 eff 集合**；否则 525 个 skip root 仍会被钉/被要求 header，甚至重新出现 `@g_<skip>` 悬空（源码注释 `:11685-11699` 已记录这条教训）。`stats->proto_dabi_specialized`/`proto_dabi_mode` 只有数量，不足以判断“哪些分量 selected”——要么让 `emitBodies` 返回 eff 集合，要么返回每个分量的 selected 位。**不能用 `ir_target.proto_dabi_eas`**。
2. **明确 header/definitions 的二选一，并保证 LLVM 的声明/类型顺序**（见 §2）：
   - 若 definitions 段保留现有 `emitProtoSupport` 的完整文本（含全部类型/16 条 declare），它必须放在 **part0 所有 body 之前**（或至少放在所有引用到这些类型的 body 之前），且 part0 **不得**再发一份同名类型/declare；否则 LLVM 报 `redefinition of type` / `invalid redefinition of function`，或者 named type 先用后定义。
   - 若 definitions 段只含函数定义（`@lookup_entry`/`@lift_enter`/sync/present/42 个 shim），则每个有引用的 part 的 header 要包含基础类型、该 part 引用到的 `%g_*` 类型、运行期 declare、跨份 declare；header 必须按“类型在前、使用这些类型的 declare 在后”的顺序放在 body 之前。
   - 两种形态不能混用；建议对 `support` 只保留一种 owner（我验证了两种都可行，见 §5）。
3. **非 closure 的 `--proto-dabi` + split>1 也要处理**（或明确拒绝）。非 closure 的 `finalizeProtoV1` 会在 chunk 内自己发 `%g_<hx>_in/_out`（`:11046-11057`），而新 header 若按“引用到 `%g_*` 就发类型”做，会与 chunk 内定义重复。最小做法：per-part 的 `%g_*` 类型只在 `proto_dabi_closure` 时由 header 发，或先扫描本 part 内已有的 `%X = type` 定义并剔除。
4. **修掉既有守卫会被这次改动打红的地方**：`tools/test/tail-handoff.test.mjs:242-249` 的 S2 源码形态测试断言 `emitModuleSplit` 里存在 `part_roots_hex` 和旧错误文案 `@g_%s_s referenced in part %zu but not ...`。设计 §5.1 只列了 4 条 CTest，**漏了这条 pure gate**；删掉同份断言后 `pnpm test` 会红，必须同批更新测试（改成断言新的 declare/覆盖规则，或明确保留兼容断言）。
5. **OFF 逐字节不变的两个细节**：
   - `lift_gen.cpp:5285` 的 manifest 第三行注释写的是旧的“root 升序、贪心填到 sum(body)/N”分桶规则；新 ON 用 LPT 后这句不再准确。**不能无条件改这行**（OFF manifest 会变字节）；要么保留旧文本，要么只在“有实际 D 分量 + split>1”的 ON 分支写新说明。设计没有提到这一点。
   - 新 header/declare/LPT 必须全部挂在 `split>1 && 实际 selected 非空` 分支；OFF（`ir_target.proto_dabi_eas` 为空）走原 next-fit 路径。`@shim_p0_*` 的 `internal`→外部只在 split>1 改；split=1/OFF 不动。
6. **manifest 根字段索引写错一处**：设计 §5.1 说“不解析 `f[5]/f[6]` 根字段”，但 `splitWs` 下 `f[5]` 是 functions，根字段是 **`f[6]`（first-root）和 `f[7]`（last-root）**；同节后文写的 `f[6]/f[7]` 是对的。实现按后者。
7. **20 MiB 的一处论证不严谨（结论仍成立）**：设计说“每份无差别发全部 807 个 `%g_*` 会 +0.83 MB、直接顶穿 20 MiB”。实际每个 part 独立平衡，8 个 part 合计多 0.83 MB 不等于每个 part 都加 0.83 MB；我模拟“每个非 support part 也发全量类型”后 max 约 **20,433,140 B**，仍小于 20,971,520 B。仍然应当按引用集合发（余量更大、产物更小），但不要用“会顶穿”作为结论依据。
8. **空份的 header/support 门控**：`verifyAotSplit` 只按 `functions==0` 接受 `-`；如果空 part 仍被无条件写入 header/declare，它仍有 0 个 `lift_cc` 定义、sha/bytes 也自洽，但不再是“纯 prologue”。设计要求空份是纯 prologue；header/definitions 只能在 part 有 body/引用时发。实际 LPT 下本目标不会产空桶。
9. **可选但值得**：生成期“定义 ∪ declare 覆盖”自检（见 §6）值得做，但必须限制在生成符号集合、跳过注释、区分 `@g_<hx>` 与 `@g_<hx>_s`，并把自己已定义/已声明（含 prologue）计入集合，否则会误报。

---

## 1. 跨份引用面是否完整

### 1.1 复核方法

只读解析现成 `lift_aot.ll`：

- 以 `define i32 @lift_old_<hx>` / `define i32 @lift_cc_<hx>` 为 chunk 边界（选中的 chunk 以 old 体开始，非选中的以 cc 开始），共 8,331 个 chunk、807 个 selected；把嵌在 `401000` chunk 里的 support 块（223,805 B）单独剥离，i64 字节口径与设计一致。
- 对每个 chunk 文本去掉本 chunk 自己的定义，收集全部 `@([A-Za-z0-9_$.]+)` 引用；对 support 块同样做。再把所有 `define`/`declare` 符号汇总分类。
- 源码侧：`rg` 查 `lift_gen_emit.cpp` 全部 `put("define/declare ...` 与 `@lift_`/`@g_`/`@shim_p0_` 命中；`define` 只有 `lift_cc_*`、`lift_old_*`、`g_<hx>`、`g_<hx>_s`、`shim_p0_*`，以及 support 的 `lookup_entry`/`lift_enter`/`lift_call_guest_sync`/`lift_call_guest_sync_present`。

### 1.2 结果（读数）

- 无 `UNKNOWN` 引用：chunk 中所有外部 `@` 引用都能归入：
  - prologue declare（30 个名字，16,469 处）
  - support declare（16 个名字；chunk 实际引用其中 9 个，2,840 处）
  - support def（`lift_enter`、`shim_p0_*`；853 处）
  - 其它 component 的 def：14,266 个“chunk↔外部符号”对，其中 **`lift_cc_*` 8,924、`lift_old_*` 4,783、`g_<hx>_s` 559**。
- support 块对 component 的引用：**全部是 `@g_<hx>` thunk 的地址引用（807 个，`@lookup_entry` 的 `ptr @g_<hx>`）**；没有别的 component 符号被 support 引用。
- 地址引用（不是 call）：
  - `ptr @lift_cc_<hx>`：**997 处**（D→U 的 `ptr @lift_cc_<owner>` / 旧体 host call 等）⇒ 扫描 `@lift_cc_` 必须保留子串/命名扫描，不能只匹配 `@lift_cc_<hx>(`。
  - `ptr @g_<hx>` thunk：807 处，全在 support 的 `@lookup_entry`。
  - `@lift_old_*`：0 处地址引用（当前全部是 call；但按符号名扫更稳）。
  - `@g_<hx>_s`：0 处地址引用（当前全部是 call）。
- 类型引用：
  - support 块共 **1,618** 行 `= type`：1,614 个 `%g_<hx>_in/_out` + 4 个基础类型；**support 之外没有 `%g_* = type` 定义**（closure 模式下 `finalizeProtoV1` 不发类型）。
  - chunk 中 `%GuestRet` 被 807 个 chunk 引用，`%GuestOut` 409 个，`%ShimOut` 36 个，`%LiftEntry` 0 个。
  - 每个 selected chunk 引用 2–22 个 `%g_*` 类型 token（即 1–11 个 hex）；807 个 selected chunk 全部有类型引用。
  - `@shim_p0_*`：support 定义 42 个，chunk 实际引用 **17 个唯一槽**（36 个 chunk、58 个 call 站点）。
  - 运行期 declare：chunk 实际引用 9 个：`@lift_tick_host`、`@lift_proto_host`、`@lift_proto_d2d`、`@lift_proto_d2d_ok`、`@lift_proto_handoff`、`@lift_proto_stop`、`@lift_proto_rep_bulk`、`@lift_proto_fault_commit`、`@lift_call_guest`；其余 7 个（`@lift_entry_miss`、`@lift_proto_in_stub_page`、`@lift_proto_shim_stub`、`@lift_proto_step`、`@lift_proto_sync_not_dabi`、`@lift_proto_sync_lost`、`@lift_proto_shim_shell`）只在 support 定义里。
- `@lift_enter`：807 处（每个 selected wrapper 一次；`emitProtoWrapper` `:10938`），需要其它 part declare。
- `@lift_call_guest_sync`/present：只被 support 定义和 C++ 链接引用；IR 其它 part 不引用；当前 split=8 的 support 只发一份即可，C++ 链接期自然解析。

**结论：设计 §3.1 枚举的跨份引用面在现成产物上完整，没有漏的 `@` 符号或命名类型。** 需要补的不是新符号，而是：
- 用**实际 eff 集合**（见 §0.1）；
- 扫 name 而不是只扫 call（`@lift_cc_` 的 `ptr` 引用是关键，已有代码是 `body.find("@lift_cc_")`，子串扫覆盖地址引用，勿改坏）；
- `@g_<hx>` 与 `@g_<hx>_s` 的边界/后缀区分（`%g_..._in` 是类型，`@g_...` 是 thunk，`@g_..._s` 是 specialized）；`@lift_old_401000` 这类名字不能按短 hex 截断（我用朴素 `+` 正则时出现过 `@lift_old_40100` 截断，实现应按 token 或完整 hex 边界）。
- `@shim_p0_*` 外部化与 `--verify-split`：`liftDefineNames`（`lift_gen.cpp:3642-3653`）确实只收 `define i32 @lift_cc_*`，`verifyAotSplit` 的 `seen`/派发表集合也只针对 `lift_cc_*`（`:3912-3933`）；`define %ShimOut @shim_p0_*` 不会进入这两个集合，也不要求进派发表。**不冲突。**但全树只允许每个 support 定义出现一次；LLVM 对同 module 的重复 declare/declare+define/type 都是硬错（见 §2.1 探针）。

---

## 2. support header / definitions 方案可行性

### 2.1 LLVM 语义探针（只读、stdin，不写盘）

用 `clang -x ir -S -o - --target=x86_64-pc-windows-msvc -` 对 stdin 小样本实测：

| 样本 | 结果 |
|---|---|
| `define %T @f()...` 在 `%T = type...` 之前 | exit 1：`invalid type for null constant`（named type 必须先定义后用） |
| `%T = type...` 在前 | exit 0 |
| 同 module `declare void @f()` + `define void @f()` | exit 1：`invalid redefinition of function 'f'` |
| `define` 后再 `declare` 同名 | exit 1：`invalid redefinition of function` |
| 同 module 两条相同 `declare` | exit 1：`invalid redefinition of function` |
| 同 module 两次 `%T = type` | exit 1：`redefinition of type` |

⇒ 实现必须：
1. **类型定义在引用它的函数/declare 之前**。因此 support definitions 若保留现有完整文本（含类型），必须放在 part0 的 body **之前**；若类型由 per-part header 提供，header 内也必须“类型在前、declare 在后”，并且 header 放在 body 之前。
2. **同一 module 内每个函数只出现一次**：definitions 份不能再发同名 declare；非 definitions 份只给“本份没有定义”的符号发 declare；不能把现有 support 块（自带 16 条 declare）和 per-part header 的 16 条 declare 同时发到 part0。
3. **同一 module 内每个命名类型只定义一次**：support 块若带全部 `%g_*` 类型，part0 不得再发这些类型；其它 part 各自定义自己引用的类型是合法的（不同 module）。

### 2.2 逐项的最小 header

一个能工作的最小划分（任选其一，设计要明确选型）：

**形态 A（保留现有 support 完整块，推荐改动最小但要求严格顺序）**

- part0：support 完整块（把 42 个 `define internal` 改成 `define`，仅 split>1）放在 part0 body 最前面（或至少放在所有使用其类型/declare 的 body 之前）。它自带 4 个基础类型、全部 1,614 个 `%g_*` 类型、16 条运行期 declare、`@lookup_entry`/`@lift_enter`/sync/present、42 个 shim 壳。
- 其它 part 的 header（放在 prologue 之后、body 之前）：
  - 4 个基础类型（`%GuestRet`/`%LiftEntry`/`%GuestOut`/`%ShimOut`；`%LiftEntry` 多数 part 不需要，但 31 B 可接受）；
  - 本 part body 实际引用到的 `%g_<hx>_in/_out`（按 token 去重；我的模拟每 part 133–173 个 hex）；
  - 16 条运行期 declare（或至少 9 条本 part 实际引用的；16 条共 742 B，简单）；
  - `@lift_enter` 的 declare（`declare %GuestRet @lift_enter(ptr, ptr, i32, i32)`，仅本 part 有 selected wrapper 时）；
  - 本 part 实际引用的 `@shim_p0_<slot>` 的 declare（`declare %ShimOut @shim_p0_<slot>(ptr, ptr, i32)`）；
  - 跨份 generated 符号 declare（按“本 part 定义集合”过滤）：
    - `declare i32 @lift_cc_<hx>(ptr, ptr, i32)`（现有扫描，含 `ptr @lift_cc_` 地址引用）；
    - `declare i32 @lift_old_<hx>(ptr, ptr, i32)`；
    - `declare %g_<hx>_out @g_<hx>_s(ptr, ptr, i32, %g_<hx>_in)`（同时确保这两个类型在 header 内）；
    - `declare %GuestRet @g_<hx>(ptr, ptr, i32)`——**只在 part0**（因为只有 `@lookup_entry` 取 thunk 地址），且要扣除 part0 内已定义的 thunk；我模拟约 705 条。
- part0 不需要再发 header 里的类型/16 条 declare；part0 只需补自己的跨份 declare（`@lift_cc_`/`@lift_old_`/`@g_*_s`/`@g_<hx>`；`@lift_enter`/shim 在本份有定义，不能再 declare）。

**形态 B（definitions 只含函数、类型/declare 全由每 part header 提供）**

- definitions 块 = `@lookup_entry`/`@lift_enter`/`@lift_call_guest_sync`/present/42 个 shim（不含类型、不含 16 条 declare）；本目标约 **103,814 B**（去掉 118,871 B 类型行和 742 B declare 后）。
- 每个 part（包括 part0）header 都发：4 基础类型 + 本 part 引用到的 `%g_*` 类型 + 16 条 declare + 其它跨份 declare；part0 同样要发（因为 definitions 块不再自带）。
- 两种形态我都做了只读模拟：形态 A max ≈ 20,338,619 B；形态 B max ≈ 20,343,715 B。都远小于 20,971,520 B。形态 A 少重复类型、总字节略小，但顺序约束更硬；形态 B 每份更“自足”，但每个 part 重复引用类型。**不能把两种的“带类型 support 块”和“header 再发类型”混用。**

### 2.3 逐类引用覆盖确认

- `%GuestRet`/`%GuestOut`/`%ShimOut`/`%LiftEntry`：header 4 类型覆盖；support 自身定义不用额外 declare。`%LiftEntry` 在 chunk 内无引用，但 `@lookup_entry`/sync 在 support 定义里需要它。
- `%g_<hx>_in/_out`：closure 下按 body 引用集合发即可；`@g_<hx>_s` 的 declare 使用目标 hex 的两个类型，而目标类型的 token 已经出现在调用点文本中（`call %g_T_out @g_T_s(..., %g_T_in ...)`），所以扫描 body 类型 token + 跨份 g_s 引用能闭合。**非 closure 例外**见 §0.3。
- 运行期 16 declare：header 发全部（或至少被引用集合）；`@lift_call_guest` 在 16 内（`emitProtoCallGuest` / `emitProtoTailTransferUref` 的 D→U 路会用），`@lift_proto_host` 在 16 内（每个 selected wrapper 都用）。**没有漏的 support declare 名**（chunk 实际只用到上面列的 9 个）。
- `@lift_cc_<root>`：保持现有“扫 `@lift_cc_` 子串 + 扣除本份定义”的方式；它覆盖 `ptr @lift_cc_<owner>` 地址引用（997 处），不要改成只匹配 call。declare 是 `i32 @lift_cc_...`（现有）。
- `@lift_old_<EA>`：U 体的 `uCallCallee`（`:4616-4634`）、`emitCall` 的 host-call 分支（`:6186-6190`）、`emitTailCallTo`（`:5284-5289`）以及同 chunk wrapper（`:10909`）都会引用；跨份 4,783 对，declare i32。扫描 call 或 name 均可（当前 0 地址引用）；建议 name 扫描。
- `@g_<EA>_s`：D→D 跨份 559 对；declare 带目标 `%g_*` 类型；删掉现有 `part_roots_hex` 同份断言（`:12677-12699`）并换成“定义或 declare”检查/生成期自检。0 地址引用，不能只按 `ptr @g_` 判断。
- `@g_<EA>` thunk：只有 `@lookup_entry` 的地址引用；part0 对非本份 thunk 发 `declare %GuestRet @g_<hx>(ptr, ptr, i32)`。
- `@lift_enter`：807 个 wrapper 调用；非支撑 part declare，支撑 part 定义。
- `@shim_p0_*`：42 个壳只在 support 定义一次；split>1 外部 linkage；其它 part 只对实际引用的 17 个槽 declare（也可以多 declare 未使用槽，但会增加字节）。
- 旧体/helper/tail-call/call 分支都覆盖：`@lift_old_` 的所有发射点都走同一 scan/declare；没有“只在 U 体内部同份”的隐藏假设，因为 U/D 分量都可能被分到任意 part。
- prologue 的 `@lift_plugin_opcode_init`/`@lift_shim_import`/`@lift_shim_reg`/`@lift_dyn`/`@lift_x87_sem`/`@llvm.*` 等：`emitPrologue` 用全局 `stats` 生成，每个 part 的 prologue 相同且自带 declare；不需要新 header。**但前提是 `emitPrologue` 仍只用全局 stats（不要按 part 重算）**。
- 强连通分量：不需要按 D→D SCC 分组；所有跨份引用都有 declare 路线。SCC 尾转闸口在 `emitBodies` 里全局算一次（`:11750-11755`），与 part 划分无关。**没有发现无法用 declare 解决的引用。**

---

## 3. 分桶算法复核

### 3.1 确定性与空桶

设计建议的 LPT 可确定：`(size desc, root EA asc)` + 每次取 `(load min, bucket index min)`。我用现成 chunk 只读复现（part0 先放含 support 的 `401000` chunk + support 块，剩余 8,330 个 chunk 按该键排序）得到：

- part0..7 的 chunk 数分别约 1,042/1,040/1,041/1,042/1,041/1,042/1,041/1,042（具体数字随是否含 support 块、root EA 比较、tie-break 微小变化），**8 个 part 都非空**。
- 无空桶的结构性理由：`lift_gen.cpp:5159-5163` 已拒绝 `split > components.size()`，`emitModuleSplit` 还在 `:12600` clamp；把含 support 的分量固定在 part0 后，剩余 `n-1 >= split-1` 个 item，LPT 在其它桶 load=0 时会按最小桶号依次填满 1..split-1。**前提是 part0 初始项确实放入了 selected 分量**；如果只把 support 块放 part0 而不钉任何分量，理论上可能得到“part0 只有 support、functions=0”的边角（本目标不会出现，但会引入 `-` 与 bytes 非空 prologue 的组合）。
- 设计没有明确 `root EA 升序` 是数值还是字符串；实现应按 `uint32_t` 数值（组件根本来就是数值），并保留最小桶号 tie-break。
- 典型 part 的 header/declare 实测（形态 A，独立模拟）：
  - part0：hdr 63,376 B（705 thunk declare、538 cc、144 old、57 g_s，含 4 基础类型+16 declare），body 20,268,897，总 20,338,173 B（我模拟时 part1 为最大份 20,338,619 B）；
  - 其它 part 的 header 约 53–64 KB，body 约 20,268.8 KB；最大总 ≈ 20,338,619 B（余量 632,901 B）。
  与设计表（part0 hdr 63,580、max ≈ 20,338,420）量级一致；计数差异来自 LPT tie/是否把 support 块计入 load/是否保留 full support，结论不变。

### 3.2 `total`/`target` 与 OFF 字节

- 当前 `total = Σ chunk bytes`（chunk 内含 first-selected 的 support），`target = ceil(total/split)`（`:12624-12626`）；新 ON 分支用 LPT，不再需要 `target`。**OFF 分支必须保留现有 `order`/`total`/`target`/next-fit 的计算与顺序**（gate：`split>1 && eff selected 非空`）。
- 当前 `chunks` 是 per-component（旧体 + specialized + （仅 first selected）support 前缀），新方案要把 support 从 chunk 中移出并显式成 definitions/header；`total` 是否会包含 support 块要明确。若新分支仍用 `total` 算别的东西，不能把“support 不在 chunk 中”后的 total 与旧 total 混用（OFF 没有 support，所以对 OFF 无影响；ON 形状本来要变，但验收只看 `--verify-split` 的实读数）。
- 桶内拼接继续按 `std::sort(idxs)`（原始分量顺序/根升序）即可；manifest 的 `first-root`/`last-root` 仍是每桶根升序的首/末，确定性不变。
- **manifest 注释**（`lift_gen.cpp:5285`）：OFF 字节不变要求不能无条件改；见 §0.5。

### 3.3 扫描边界/正则

- `@lift_cc_`：现有子串扫描覆盖地址引用（997 处）。不要改成只匹配带 `(` 的 call。
- `@lift_old_`：当前全部是 call，但名字集合应按 `@lift_old_([0-9A-Fa-f]+)` 后再看 token 结束，避免截断（例如 `@lift_old_401000` 不能被匹配成 `@lift_old_40100`）。
- `@g_<hx>_s` 与 `@g_<hx>`：`@g_` 后 hex 串，若下一字符为 `_s` 才是 specialized；否则是 thunk。`%g_<hx>_in/_out` 是 `%` 开头的类型，不要混入 `@g_` 扫描。`@g_<hx>` 后可能是空格/`}`（`ptr @g_401000 }`），不能要求 `(`。
- 对 part body 的 symbol 扫描还要避免把 **本份 `define` 行** 当引用；现有 `defined` 集合只装 `lift_cc`（`:12657-12660`），新逻辑要装全 `lift_cc`/`lift_old`/`g`/`g_s` 和（part0）support 定义；否则会发出同 module 的重复 declare/define（LLVM 红）。
- 跨份 g_s 的 declare 需要类型 token；类型扫描用 `%g_<hex>_(in|out)` 的完整边界，别把 `_in`/`_out` 截成 hex 的一部分。
- 实测：`%GuestRet` 等基础类型在 4 个；`%LiftEntry` 在 chunk 中 0 引用，但 support 定义需要。header 每份发 4 个基础类型（31–90 B）无害，前提是 part0 若由 support 块提供则不要重复。

---

## 4. 空桶 `-` 与 `--verify-split`

### 4.1 现有代码事实

- `verifyAotSplit`（`lift_gen.cpp:3789-3920`）读 `manifest` 的 `part` 行，校验字段数=8、`bytes`/`functions`、sha/字节、每份 ≤20,971,520、`define i32 @lift_cc_*` 数=functions、`Σfunctions==PIN`、符号两两不交、并集=派发表、以及 `bb_exit_`/`bb_tail_` 可派发；**当前确实完全不解析 `f[6]`/`f[7]`**。
- `tests/cmake/lift_aot_split.cmake` 是手工诊断脚本（不在 CTest）；目前也只读到 `_fns`（`list(GET _f 5 _fns)`），不读 first/last；注释 `:21` 的 `max(20 MB, 最大分量)` 与 `kMaxPartBytes=20971520` 固定值不符。
- `rg` 全仓（除 out）确认：`first-root`/`last-root`/`part_roots` 的代码消费者只有 manifest 写出（`lift_gen.cpp:5291-5296`）；`verifyAotSplit` 不解析；`lift_aot_split.cmake` 不解析；`docs/03-emulator/v13/v13-full/plan.md` 里有旧提案/文字；没有运行时或其它脚本读这两个字段。**没有漏的解析点。**

### 4.2 设计条件评估

- 设计条件（`want_fns==0` ⇒ f[6]=f[7]=`-`；`want_fns>0` ⇒ 匹配 `0x[0-9A-Fa-f]+` 且不能是 `-`）正确，且应继续保留 `f.size()==8`。
- 同时要校验非空份两个根字段**都不是 `-`**（不只是“匹配 hex”——`-` 不匹配 hex 已足够，但建议显式给错误文案）；空份一个 `-` 一个 hex 也要拒绝。
- `lift_aot_split.cmake` 同步 `list(GET _f 6 _first)`/`list(GET _f 7 _last)` 做同一条件；`:21` 注释改成固定 20 MiB 口径（若不动上界）。
- **空份的其它判据**：如果空份是纯 prologue（`emitPrologue` 当前 5,900 B，含 `attributes #0`），则 `bytes`/sha 与文件一致、`liftDefineNames=0`、`bb_exit_`/`bb_tail_` 不存在 ⇒ 现有判据全过，只新增根字段规则即可。`verifyAotIrTarget` 对空份要求恰好一行 `attributes #0`，然后全局 `defines>0`（`:4065-4069`）——空份**有** attributes 行、0 个 define，不触发全局空壳检查；设计判断正确。
- **若空份被写入 header/declare**，它仍有 0 个 `lift_cc` 定义、sha/bytes 自洽，`verifyAotSplit` 仍会接受 `-`，但不再是“纯 prologue”；这违反设计要求，也会让“空份纯 prologue”的说明失真。实现应在 `emitModuleSplit` 里不给无 body/无引用的 part 发 header；`part_roots` 为空时 writer 才写 `-`。
- **不写 `0x00000000`/不补哑 root/不少发份**：writer 需同时守卫 `front()` 和 `back()`（当前 `lift_gen.cpp:5295-5296` 裸解引用）；循环仍按 `parts.size()` 写 8 行，`functions` 仍写 `part_roots[i].size()`，汇总行不变。正确。
- **`-` 分支在目标输入下不会被实际走到**：设计的新 LPT 在 8,331 个分量下不会产生空桶，因此 `lift-aot-split-manifest` 不会替你验证 `-` 条件是否正确。这不是要求新增 CTest 的理由（§10 三问；空指针/清单字段错误是响亮红），但建议实现时用手工合成 manifest 一次性核对 verify 的两条分支（不落常驻测试）。
- 设计 §5.1 的 `f[5]/f[6]` 写法需更正为 `f[6]/f[7]`（见 §0.6）。

---

## 5. 20 MiB 量化复核

### 5.1 自己的只读模拟

按现成 `lift_aot.ll` 的 chunk 字节（support 从 `401000` 剥离，support 块 223,805 B；split>1 时 42 个 `internal`→`define` 后 support 块 223,427 B；prologue 5,900 B），实现 LPT `(size desc, root EA asc, min load)`，并按 body 实际引用逐步计算 per-part header（基础类型、引用 `%g_*`、16 declare、cc/old/g_s/g thunk/shim/lift_enter declare；同 module 定义过滤；同 module 不允许重复 declare）。结果：

| 变体 | 最大 part | 余量（20,971,520 - max） |
|---|---:|---:|
| A：support 完整块（含全部类型/16 declare）钉 part0，仅其它 part 发 header 的引用类型（设计推荐） | **20,338,619 B** | 632,901 B |
| B：definitions 只含函数，每 part header 发基础类型+引用类型+16 declare | **20,343,715 B** | 627,805 B |
| C：形态 A 但把 support 块固定在 part0 **不计入 LPT 负载** | **20,533,908 B** | 437,612 B |
| D：每个非 support part 也发全部 807 个 `%g_*` 类型 | **20,433,140 B** | 538,380 B |

- 设计声称的 max ≈ 20.34–20.41 MB 与 A/B 的实测模拟吻合；**设计说“每份全量类型会 +0.83 MB、直接顶穿 20 MiB”不准确**：0.83 MB 是 8 份合计的多余量，单份仍是 20.43 MB 级，低于 20.97 MB（D 行）。但按引用集合发仍是正确选择（少约 0.8 MB 总量、余量更大）。
- 设计说“support 块在 part0 的负载计入”是必要但实现要落实；即使忘了计入（C），最坏 20,533,908 B 仍在 20,971,520 B 内，余量约 0.42 MB。也就是说本目标的余量对单份多 ~0.4 MB 的失误仍能承受，但不应故意浪费。
- 每个 part 的 prologue 5,900 B 已计入上述合计（8 份重复 7×5,900 B）；`clang` 不改变 `.ll` 的字节数，20 MiB 判据是生成的 `.ll` 文件文本（`verifyAotSplit` 的 `content.size()`），`.obj` 不在上界内。不存在“clang 对 .ll 字节数额外”的项。
- 关键前提：`%g_*` 只按份引用集合（A/B 的 header 是 133–173 个 hex/part；part0 若保留完整 support 块则已含全部 1,614 个类型，不重复）；跨份 declare 去重；不把 support definitions 重复发到多个 part（否则不是字节问题而是 LLVM 重复定义红）。若后续 `specialized` 数量增加、shim 槽增加或根集变化，必须重新读实际 `max-part`，不能沿用此表。
- 结论：**本目标不需要改 `kMaxPartBytes`、不需要改 `LIFT_AOT_SPLIT=8`**；验收以实际 `--verify-split` 的 `max-part` 为准。若实测超界，先查 per-part 类型/declare/support 的重复与去重，再按设计 §4.3 由父级/用户裁决上界或 SPLIT（不要在实现里顺手改）。

---

## 6. 验证 / 守卫

### 6.1 设计 §5.1 的四条判断

- `lift-aot-split-manifest`（`CMakeLists:172-173`）：**需改** `verifyAotSplit`（仅此一处权威判据）；设计正确。注意它只在 `functions==0` 时接受 `-`，非空份格式要校验；目标 LPT 不产生空份，故 `-` 分支实际是防御性，不会被执行到。
- `lift-aot-ir-target-attrs`（`CMakeLists:188-191`）：**不需改**；每 part prologue 仍有 `attributes #0`，空份也有 attributes、0 个 lift_cc，全局有其它 part 的 define，`defines==0` 不会触发。正确。
- `lift-aot-ir-verify`（`CMakeLists:1933`）：**不需改**；它跑 `opt -passes=verify` 于每份 `.ll`，缺 declare/类型/重复定义会被 parser/verifier 抓。win32 dev cache `LIFT_LLVM_OPT:FILEPATH=LIFT_LLVM_OPT-NOTFOUND`（`apps/emulator-lift/out/CMakeCache.txt:348`），所以该条会走 SKIP；设计说明正确，但验收不能只依赖它，需以 `clang -c` 和 `--verify-split` 为准。
- `lift-gen-host-hook`（`CMakeLists:202`）：**不需改**；按目录扫 `lift_aot*.ll`，支持/header 不复制 host hook 调用；正确。

### 6.2 设计漏掉的既有守卫

- **`tools/test/tail-handoff.test.mjs:242-249`**（`@env pure @kind gate`，默认 `pnpm test` 会跑）断言 `emitModuleSplit` 内有 `part_roots_hex`、`body.find("@g_")` 和旧错误文案。新方案删除同份断言后该测试必红。不是新增 CTest，而是**必须同批改这个既有源码形态测试**（改成断言新 declare 路线/定义∪declare 覆盖，或保留一个等价检查）。设计 §5 未提，需补。
- 其它测试：`rg` 未发现别的测试依赖 `part_roots_hex`、`define internal %ShimOut @shim_p0_`、manifest first/last 或 `verifyAotSplit` 字段；`tools/test/du-call.test.mjs` 只检查 `emitProtoCallGuest`/`%GuestOut` 形状，不受本改动影响；`tools/mutate-check.mjs` 无 split 条目。
- **无新增 CTest / mutation 必要**：结论同意。缺 declare、重复 support 定义/类型、空份字段错都会在 clang/opt/verify 或 manifest 守卫响亮红，不满足 §10 的“静默”门槛；`-` 分支也不能靠新建 CTest 证明（目标不会产空份）。若担心 verify 的 `-` 条件写反，手工合成 manifest 做一次性核对即可，不落常驻。
- **生成期自检是否值得**：值得（可选）。建议：
  - 在 `emitModuleSplit` 组完每份后，只对生成符号集合（`lift_cc_`、`lift_old_`、`g_<hx>`、`g_<hx>_s`、`lift_enter`、`shim_p0_`）做“本份定义 ∪ 本份生成 declare ∪ prologue/support 既有 declare”覆盖检查；
  - 跳过注释行/字符串（现代码 chunk 注释里实测没有这些 token，但将来可能有）；
  - 区分 `@g_<hx>` 与 `@g_<hx>_s`，并按完整 token 边界；
  - 包含地址引用（`ptr @lift_cc_`、`ptr @g_`），不能只看 `(`；
  - 把 support 定义纳入本份定义集合（part0），否则会把 `@lift_enter`/shim 误报为缺 declare；
  - 另做全局支持定义恰好一次（42 个 shim + 4 个 support 函数）的检查，避免只靠 clang 才发现重复。
  这样不会误报；若不放心，可只作为内部 `fail()`，不加 CTest/mutation（符合本单设计）。但注意不要把它做成“扫描所有 `@` 含 prologue 符号”——那会因运行时声明/prologue 集合口径不符而误报；先按类别/集合算外部符号。

---

## 7. 分提交

- **① 空桶 `-` + verify-split/cmake**：可独立先落。需要同时改：manifest writer 的 `front()/back()` 空守卫、`verifyAotSplit` 的 `-` 条件、`lift_aot_split.cmake` 同步与注释。只修崩溃，ON split=8 仍会因 part0 大而红在 20 MiB（预期中间态）。合理。
- **② 是否必须原子**：设计说“必须同一提交”**偏强**。可安全拆成：
  - **②a**：support header/definitions + 全部跨份 declare（`@lift_old_` 必需、`@lift_cc_` 保留、`@g_*_s`/`@g_<hx>`/`@lift_enter`/`@shim_p0_*` 的 declare）——先**保留旧钉桶**（所有 selected 仍在 part0，shim 仍可 internal，`@g_s` 同份断言可暂时保留）。此时 IR 对非 part0 的 U→D `@lift_old_`、support 引用已经完整，但 part0 仍很大、20 MiB 仍红。不能当作可验收形状，但可以作为可审的中间提交。
  - **②b**：把分桶改为“effective selected + LPT”，删除/替换 `@g_s` 同份断言，`@shim_p0_*` 外部化，并补上散开后才需要的 shim/`@lift_enter`/`@g_s` declare 校验；此时 20 MiB 形状翻绿（按当前模拟）。
  - 若坚持一个原子 ②，也没有正确性问题；但拆成 ②a/②b 的 diff 更小、审查更清晰。关键顺序是“declare/header/support 外置必须先于散桶/删断言”。
- **③ 上界/SPLIT**：本轮不需要，同意；只有实测超界并由父级/用户裁决才单独提交，不在 ② 里顺手改。
- **文档**：`docs/03-emulator/aot-function-abi-design.md:3679` 仍写“`--split` 可见性靠‘选中的 D 分量都在 part 0’”，新方案后该前提被 declare/header 取代；实现合并后应在 main 更新该句（真相文档在 main，不在 dev 改）。`emitProtoShimShells` 注释 `:10657-10658`（“同一份 chunk / internal 不需要跨份声明”）也需更新。不影响代码正确性，但属设计一致性。

---

## 8. 停的判据 / 最终意见

没有触发 stop 的硬反证：

- 所有跨份引用均可落到 `declare`（14,266 个 component 跨份对 + support 的 807 thunk 地址 + 807 `@lift_enter` 调用 + 17 个 shim 槽引用；0 个无法分类的 `@` 引用）；强连通分量不需要同 part。
- LPT 后的 max 在独立模拟中约 20.34 MB（最保守变体 20.53 MB），均 < 20,971,520 B；不改上界/SPLIT 可行。
- OFF bytes 可保持：只要新分支严格以 `split>1 && 实际 selected 非空` 门控，旧 next-fit/旧 prologue/旧 manifest 三行头不动；不要无条件改 `lift_gen.cpp:5285`。
- `-` 的接受条件可实现且与现有 verify/cmake/其它解析点一致；不写 `0x00000000`、不补哑 root、不少发份。

**最终建议**：**approve with changes**。先落 ①；② 按“effective 集合 plumbing + header/definitions 二选一 + 跨份 declare + LPT + shim 外部化（仅 split>1）”实施，同时更新 `tools/test/tail-handoff.test.mjs`、`lift_aot_split.cmake` 和 manifest 注释的门控；完成后用实际 `--verify-split --split 8` 的 `max-part`、`clang -c` 编 8 个 part、`--verify-ir-target` 与 boot-240 指纹验收（不退回 split=1、不 `-j1` 全量串行）。
