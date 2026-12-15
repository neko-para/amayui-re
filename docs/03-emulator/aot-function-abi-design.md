# AOT 函数级真翻译：target-independent guest ABI（设计契约 v12）

> **这是什么**：实施契约（目标 ABI / entry 退役 / 前置 / 验收 / 未做），给实现者与后来者。
> **v7 与 v6 的关系**：v6 = `.tmp/radical-aot/16-design-v6.md`（1,888 行，2026-12-13）；
> v7 按独立复审 `.tmp/radical-aot/17-design-review-v6.md` 的 **1 blocker（B18）+ M42 / M43 +
> 5 条 minor** 做**定点补丁**；每条“复审条目 → 处置 → 证据”见
> `.tmp/radical-aot/18-design-v7-changes.md`。v6 的结构与编号保留（只改必要小节）。
> **v8 与 v7 的关系**：v7 = `docs/03-emulator/aot-function-abi-design.md`（入库 `08b5ec65`；本地副本
> `.tmp/radical-aot/18-design-v7.md`）。v8 按独立复审 `.tmp/radical-aot/19-design-review-v7.md` 的
> **M44 / M45 + 5 条 minor**、以及 P0 实现结果（`.tmp/radical-aot/p0-report.md` / `p0-review.md` /
> `p0-conditions.md`）做**定点补丁**；每条“复审条目 → 处置 → 证据”见
> `.tmp/radical-aot/20-design-v8-changes.md`。**ABI 方向、阶段骨架、用户六条裁决、v7 的正文编号全保留**；
> v8 摘要追加 #41–#45（#34–#40 仍是当前摘要的一部分，见 §1 的元规则）。
> **v9 与 v8 的关系**：v8 = `.tmp/radical-aot/20-design-v8.md`（2,208 行，2026-12-13）。
> v9 的两组输入：① **P1 ABI 原型结果**（`.tmp/radical-aot/p1-report.md` / `p1-layout-probe.md`，
> 只读 `-c` / `-S` / `llvm-objdump`，未构建 emulator、未跑游戏）；② **v8 复审**
> `.tmp/radical-aot/21-design-review-v8.md`（无 blocker；**3 Major（MA1 / MA2 / MA3）+ 6 Minor**；
> v8 可作 v9 基线）。用户六条裁决⛔ 不重新裁决。
> v9 = v8 的**定点补丁**：每条“输入条目 → 处置 → 证据”见 `.tmp/radical-aot/22-design-v9-changes.md`；
> **没有新 blocker**（P1 的读数是确认 / 量化；MA1–MA3 是 gate / 单测文本层的修正，不改 ABI 语义）。
> v9 摘要追加 **#46–#55**（#34–#45 仍是当前摘要的一部分，见 §1 的元规则）。
> **v10 与 v9 的关系**：v9 = `docs/03-emulator/aot-function-abi-design.md`（入库 `0e8a14d4`；2,496 行；
> 本地副本 `.tmp/radical-aot/22-design-v9.md`）。v10 按独立复审 `.tmp/radical-aot/23-design-review-v9.md`
> 的 **1 Major（M1：§11 的 pad 断言参照系错）+ 6 Minor（m1–m6）** 做**定点补丁**；每条“复审条目 →
> 处置 → 证据”见 `.tmp/radical-aot/24-design-v10-changes.md`。**ABI 方向 / 阶段骨架 / 用户六条裁决 /
> v9 的正文编号全保留**；v10 摘要追加 **#56–#62**（#34–#55 仍是当前摘要的一部分，见 §1 的元规则）。
> v10 **没有新 blocker**：M1 是“会让正确实现红在错误的地方”的数值 / 参照系错误（修法 = 3 行断言 +
> 2 处措辞），其余 6 条是文本 / 引用 / 证据级问题，不改 ABI、不改 gate 语义。
> **v11 与 v10 的关系**：v10 = `docs/03-emulator/aot-function-abi-design.md`（入库 **`a2ecb79b`**；2,557 行；
> 本地副本 `.tmp/radical-aot/24-design-v10.md`）。v11 的两组输入：① **P2a 原型结果**
> `.tmp/radical-aot/p2a-report.md` / `p2a-plan.md`（单 `define` 的 D-ABI 原型：实现 + 真实 run + objdump；
> 只读 `out/` 与工作区，未 commit；**后于 v11 提交为 `1b73d62d`**）；② **v9 复审**（`23-design-review-v9.md`）与 **v10 复审结论**
> （父级口径：0 blocker、v10 可作 v11 基线；本轮**没有**新的独立 v10 复审文件，未据此新增 blocker）。
> **用户六条裁决⛔ 不重新裁决**；ABI 方向、阶段骨架（P0–P6 + P3.5）、
> v9 的正文编号（#1–#62）全部保留。v11 是**定点补丁**：只改 ① v0b 的成本口径（IR 7.4× / native 100.7×
> 两个分母，⛔ 不可相加）、② **P2b 的目标 = v1 live-out**（v0b 只留 BAIL/fallback；P3.5 的 v1 提前到 P2b）、
> ③ P2a 读数入册；摘要追加 **#63–#67**（#34–#62 仍是当前摘要的一部分，见 §1 的元规则）。
> v11 **没有新 blocker**：P2a 已证明单函数隔离与 host 边界成本；v1 的引入点前移是**排期**变化，
> 不是 ABI 语义变化（v1 的形状在 v10 §3.6 已写死），且 v0b 的 generic thunk 仍覆盖 BAIL/fallback。
> **v14 与 v13 的关系**：v13 = `docs/03-emulator/aot-function-abi-design.md` @ **`b36d7437`**（3,022 行；
> 本地副本 `.tmp/radical-aot/29-design-v13.md`）。v14 的输入 = 独立复审 `.tmp/radical-aot/30-design-review-v13.md`
> （**1 Major（A1 调用点 / 账本）+ 5 Minor（N1–N5）+ 1 证据级（N6）**；0 blocker）。v14 是**定点补丁**：
> ① **A1** 把 `st_abi_arg_store` 的站点定义从“guest call 调用点”改成 **直接 call site（callee 已知；含
> thunk→specialized 的配对调用）**，分母写成 **guest 入口数**（thunk 路径 = thunk 入口数，含宿主 callback /
> feeder / winmm / SEH / BAIL 派发）—— v13 的字面会把 thunk 自己构建 `%g_F_in` 再调 specialized body 的
> 9–16 B 副本与 sret 缓冲写回排除在两本账之外；② **N1** gate 用名收窄成 `st_abi_store/load`（①）；
> ③ **N2** 逐函数列把 load / store 拆开；④ **N3** #68 / R22 的列清单补齐；⑤ **N4** ② 只计**真的落内存**的
> store（≤8 B 聚合拆字段进寄存器 = 0）；⑥ **N5** 把“改 `ptr`”从“回到寄存器”的并列项移出（不前置仍是第 5 槽）；
> ⑦ **N6** 变更单落点 `#67(9)` → `#67`（行尾，只影响 changes 文件）。**用户六条裁决⛔ 不重新裁决**；方向 /
> 阶段骨架 / v13 的正文编号与 #1–#79 全部保留；摘要追加 **#80**。v14 **没有新 blocker**（A1 是报数口径的
> 二义，不改 gate / 默认档 / ABI 语义）。**v14 净 +35 行（3,022 → 3,057）** ⇒ §6.1 在 v14 文本 = **2127**、同步点 =
> **2151 / 2154 / 2164 / 2182**（⛔ 仍按 §6.1 的锚点名引用，不按行号；v13 的 2093 系列是 v13 文本行号）。
> **v13 与 v12 的关系**：v12 = `docs/03-emulator/aot-function-abi-design.md`（**`6cda8a15`**；2,925 行；
> 本地副本 `.tmp/radical-aot/27-design-v12.md`）。v13 的输入：① 独立复审 `.tmp/radical-aot/28-design-review-v12.md`
> （**3 Major（A1 / A2 / C）+ 8 Minor**；0 blocker）；② P2a 代码 `1b73d62d` + 两条 M2 对齐提交
> `e9a5a28c` / `27bc2423`；③ `out/CMakeCache.txt` 的 `LIFT_AOT_PROTO_DABI` 现状。v13 是**定点补丁**：
> ① **A1** 把 9–16 B live-in 的落账写死（`st_abi` = canonical 字段 load/store + guest-call 调用点写 callee 的
> `%ins`；`host_bytes` = 仅 host 边界的 268 B 同步），并给逐函数报数；② **A2** 把 Win64 的 `%ins` 预算按
> `sret?` 拆两档（有 sret 时 `%ins` 无整数寄存器槽、8 B 聚合也 `memarg?=yes`），并写清 ARM64 的 sret 走 x8；
> ③ **C** 把“随 scaffold 提交落掉”改成可执行版本（M2 已 4/4；M1 是 P2b 的 20 行 `Op::Call` 扫描；回退必须删
> `guest_state.h`）；④ 8 条 Minor（B/C 二选一、返回阈值含 status/detail、`scalar` 列、`§6.1` 行号、
> 历史 #24 的旧读数、0.01237%、cache 只看 `CMakeCache.txt`）。**用户六条裁决⛔ 不重新裁决**；方向 / 阶段骨架 /
> v12 的正文编号与 #1–#75 全部保留；v13 **没有新 blocker**。
> **v12 与 v11 的关系**：v11 = `docs/03-emulator/aot-function-abi-design.md`（**`d676ecc9`**；2,795 行；
> 本地副本 `.tmp/radical-aot/25-design-v11.md`）。v12 的输入：① 独立复审 `.tmp/radical-aot/26-design-review-v11.md`
> （**5 Major（A–E）+ 11 Minor**；0 blocker）；② **P2a 代码复审** `.tmp/radical-aot/p2a-review.md`
> （0 blocker / 3 Major（M1 硬检查范围、M2 P2a 入册、M3 canonical 第二副本）+ 10 Minor）；
> ③ **P2a scaffold 已提交 `1b73d62d`**（9 文件 = 8 改 + `src/aot/guest_state.h`；v11 写作时还在工作区）。
> v12 是**定点补丁**：① **A** 拆开聚合 ABI 的两条判据（Win64 实参 ≤8 B / 返回 ≤8 B；ARM64 返回 ≤16 B；
> 16 B `%LiftEntry` 是 sret），并要求逐函数报 `sret?` / `memarg?`；② **B** 把 P2a 的“生成期硬检查”改成
> **实际范围**（guest call / shim / SSE / fs-gs / x87 靠 clang 兜底，不是点名 `fail()`），P2b **删**
> `--proto-dabi` / `lift::proto` 或先补 20 行扫描；③ **C** 写死 scaffold 的继承判据（M1+M2 随 scaffold 提交落掉
> ⇒ 继承，否则回退 `a2ecb79b`；**v13 / C 已把这条改成可执行版，见上**），并先清 `out/` 的 cache；④ **D** 写死“**出口不得整块 `state→cpu`**”，
> P2a 的无条件双向 wrapper **不是** P2b 的 thunk；⑤ **E** 原样引 #6，把残留面写成 **#64 裁决的例外**
> （不是 #6 原文）。另 11 条 Minor 逐条收口（见 §1 的 #68–#75）。**用户六条裁决⛔ 不重新裁决**；
> ABI 方向、阶段骨架、v11 的正文编号与 #1–#67 全部保留。v12 **没有新 blocker**。
> v6 与 v5 的关系（历史）：v5 = `14-design-v5.md`（1,711 行）；v6 按 `15-design-review-v5.md` 的
> B16/B17 + M39–M41 + 8 条 minor 打补丁，处置在 `16-design-v6-changes.md`。
> v5 与 v4 的关系（历史）：v4 = `12-design-v4.md`（1,415 行）；v5 按 `13-design-review-v4.md` 的
> B13/B14/B15 + M27–M38 + 两个待点头项 打补丁，处置在 `14-design-v5-changes.md`。
> **状态**：v14 设计契约（2026-12-13）· **已入库**；v13 在历史 `b36d7437`；
> **P2a scaffold 已提交 `1b73d62d` + M2 `e9a5a28c` / `27bc2423`（M2 已 4/4；不是最终 ABI；设计基线 `d676ecc9`）·
> v12 在历史 `6cda8a15`，v11 在历史 `d676ecc9`，v10 在历史 `a2ecb79b`，v9 在历史 `0e8a14d4`；
> 本轮修订只读（未构建 / 未跑游戏 / 未改 tracked 代码）。
> **口径**：win32 / x64 / RelWithDebInfo / `split8-O2-lto-abi`；`out/aot/` 2026-12-13；**设计基线 `d676ecc9`**
> （v11 设计已入库；v12 = `6cda8a15`）；P2a 已提交 `1b73d62d` + M2 `e9a5a28c` / `27bc2423`，原型跑在**同一棵 `out/`**
> （`-DLIFT_AOT_PROTO_DABI`；2026-12-13 复查 cache 的**值**为空串 = 默认 OFF——判据是 `CMakeCache.txt` 的
> `LIFT_AOT_PROTO_DABI:STRING=` 这一行，⛔ 不是 `out/.cache/`；见 §12 #33；
> P0 = `259f7c67`；v7 设计入库 = `08b5ec65`，`353c5f74..08b5ec65` 只有 docs）。
> ★ **行号口径（v9 更新，v10 沿用）**：本文所有 `lift_gen_emit.cpp:<N>` 仍是 **`353c5f74` 的行号**（v7 合同基线）。
> 生成物基线 `259f7c67`（v10 的 HEAD `0e8a14d4` 只含 docs）= `353c5f74` + P0（`lift_gen_emit.cpp` 在 `:4955` 之后整体 **+42 行**）⇒ 直接读
> HEAD 时，`:4955` 之后的行号 = 本文行号 **+42**。P1 的**三处独立命中**：`declare i1 @lift_rep_bulk`
> `:9446→9488`、`declare void @lift_instr_hook` `:9496→9538`、`declare void @lift_host_hook`
> `:9504→9546`（`git show 259f7c67:apps/emulator-lift/src/gen/lift_gen_emit.cpp`）。引用前先对齐，
> ⛔ 不要用 HEAD 行号改本文数字（例：本文的 `:8627` 在 HEAD 是 `:8669`）。
> **P2a 新增引用的例外（v12）**：`:8876-8896` / `:8900` / `:8962-8967` 等是 **P2a 提交 `1b73d62d` 的行号**
> （P2a 在 `353c5f74` 之后插入了 dabi 分支）⇒ 读 P2a 的硬检查时用 HEAD，⛔ 不要按“+42”口径去减。
> **自引用行号（v13 / m4）**：本文对**自身 §6.1** 的引用一律按**节内锚点**点名（泵入口 / step 后 / 嵌套 lift 后）；
> v12 的文本行号是 **2044 / 2047 / 2057 / 2075**（v11 稿的 1953 / 1956 / 1966 / 1984 已作废），且每次补丁都会
> 移动 ⇒ ⛔ 不要按行号引用。其它 `§N:M` 的 `M` 只在同时给出**文件名**时才是行号。
> 证据 = `.tmp/radical-aot/04-lift-conflation.md` / `05-entry-return.md` / `06-crash-history.md` /
> `07-design-review.md` / `09-design-review-v2.md` / `11-design-review-v3.md` / `13-design-review-v4.md` /
> `15-design-review-v5.md` / `17-design-review-v6.md` / `19-design-review-v7.md` /
> `21-design-review-v8.md` / **`23-design-review-v9.md`（v10）** /
> **`p1-report.md` / `p1-layout-probe.md`（v9）** /
> **`p2a-report.md` / `p2a-plan.md`（v11）**，以及本轮只读复算
> （`%cpu` 偏移普查、`.lst` 计数、
> `lift_table.inc` 计数、`0x4BB517` 调用点、`stru_5447B4` 的 FuncInfo 展开、E5 注册节点形状、
> clang 的 `%LiftEntry` ABI probe、`lift_abi.cpp` 的 helper 出口 / `guest_call.h` 的访问器面、
> **v7：`@lift_rep_bulk` / `@lift_host_hook` / `@lift_instr_hook` 的 `cpu_` 写面与 `invalidateRegs()`
> 位置（§11 的 v7 命令）**、**v8：P0 的 `--jmptab-audit` / `llvm-size` / S7 OFF-ON A/B / boot→TITLE
> 指纹与 E1/E2（已关闭）（§11 的 v8 命令；读数见 §7 的 P0 结果）**、
> **v9：P1 的 `-c -O2` 两 target 原型（byval / canonical / v0 / v0b 的 objdump 计数、`@lift_enter`
> 2×268、`@lift_rep_bulk` 窄同步、`@lift_shim_post` 展开、`%LiftEntry` sret、`X86` 第二层
> `offsetof`；§11 的 v9 命令；读数见 §3.6 / §3.7 / §3.8 / §7 的 P1 结果）**、
> **v10：`.tmp/radical-aot/v10-m1-pad-probe.c` 的两 target `-fsyntax-only`（修正版 exit 0 / 旧写法
> `-DPROBE_LEGACY` exit 1；§11 的 v10 命令）**、
> **v11：P2a 的单 `define` 原型（`0x42C74E` 的 8/8 OFF 字节相同、ON 只改 part00、≈77.4k / ≈171.1k
> dispatch、`__text +112 B`、native 2×`memcpy(268)`；§11 的 P2a 命令；读数见 §7 的 P2a 结果）**）。
> **读数纪律**：§2 / §5 / §7 的数字是**读数**，不是断言；换 HEAD / 换生成物后先重跑 §11 的命令再改数字。
> **v9 的一句话**：同一个翻译器发**同一份不含宿主布局**的 LLVM IR；D-ABI 与 U-ABI 都只认
> **一份 canonical `%GuestState`**（272 B 固定布局）+ `%mem` + 不透明 `%host`；**generic thunk 没有整块状态参数**
> （不是 `ptr byval(%GuestState)`、也不是 `ptr %in/%out`）；**v1 specialized 有函数私有的 live-in/out 聚合**
> （值语义、≤ live 集合；canonical 仍是边界真源），状态经 canonical（**边界**）与 v1 的 live-in/out（**直接调用链**）+ §3.8 的
> **完整提交点表（12 行）**（call / 跨函数 jmp /
> 间接 jmp / U call / fault / 返回 / host 边界 / **shim helper 边界 / rep 边界 / host hook 边界 /
> instr hook 边界（只读）**）流动；callee **只从本次调用的输入读**（v0b thunk：canonical；v1 specialized：
> live-in 参数；v11 补，见 #64）；SEH 在**调用点同步泵**
> （`@seh_pump`，每次 step 前后 `cpu_ ↔ canonical` 同步），catch 续沿用 **BAIL 逐帧匹配 `%ret_ea`**
> （**LIFO 最内层先匹配**）回到正确的宿主帧；shim 返回值按**五类**分派（含桩 EA / 两条回调机制，
> **④ 的入口不匹配降级成 ⑤ 的一次派发**，v7 / M42），
> **满足 §3.7 谓词 P 的 helper（5 个：clock/peek 快路径 / `shim_stub` / `rep` / host hook）都必须在执行前
> `canonical → cpu_`、返回前 `cpu_ → canonical`**（v6 / B17 + **v7 / B18** + **v8 / M44 把完备性写成
> “declare ⊆ helper 表；P ⊆ 同步表；其余显式 0 B / 只读 / 由其它提交点覆盖”**：否则回 resume / 合并块
> 重载的是旧 EAX/ESP/ECX/EDI（`movs` 的 ESI））；
> `@lift_instr_hook` 是**只读 guest GPR** 的唯一例外（v7 / B18，写死为契约）；fault 现场在**fault 冷块**精确提交（不是每块影子），
> **内存 fault 只有“最近一次提交 + side table”**（v6 / M41）；`%cpu` / `X86` 偏移 / `kStringAbiSkew`
> 一个都不进 lifted IR，宿主适配只在 runtime adapter。
> **P1 已用两 target 的 `-c -O2` 读数确认**：byval 入向 **50.0×**（68 字 store/call）、v0 全量 **58.8×**（80 字）
> ⇒ **v0 否决**（而且 byval 的写回被 DSE ⇒ 它结构上不能承载“状态出”）；v0b 的 callee 10 字 store = **7.4×**
> （完整账 20 字 = 14.7×）⇒ **1.5× 结构性不可达**（任何边界物化 10 GPR 的 ABI ≥7.4×）；
> **v1 是唯一兑现“正常 call/return 不落 `%st`”的路径**（v11 起**提前到 P2b**，见 #64）。
> `@lift_enter` **P2a 原型**每次 host dispatch 固定 **2×268 B 拷贝 / 1,072 B 流量（两次 `memcpy`）**；
> **v11 的 v1 把正常 dispatch 的全量拷贝降到 0**（整块 268 B 同步只在宿主边界按方向计、记 `host_bytes`；helper 记 `shim_bytes`，见 #66）；`@lift_shim_post` 的 `-O2` 展开
> （243 指令 / 71 控制转移）是 code-size 风险，形状写死为 **cold + noinline + 真循环**（§3.7）；
> **v17 已拆成 front wrapper `noinline` + slow `cold noinline`**（gate 读作 wrapper ≤100，见 §3.7 v17 段）；`%LiftEntry`
> 的 Win64 **sret** 已实测。
> **v10 的一句话**：v9 的结论与读数**一条不改**；v10 只修 ① 复审 M1——§11 的 3 条 pad 断言把
> **GuestState 绝对偏移（132/133/134）**用在了 **`offsetof(GuestFPU, …)`（相对偏移 68/69/70）**上，
> 按字面两个 target 都编译不过（v10 已用 clang 22.1.2 两 target 实测：修正版 exit 0、旧写法 exit 1），
> 并写死参照系判据；② 6 条 Minor——§5.8 是 P3 gate 的**唯一可执行副本**（§7 / §8.2 / §8.6 只引用）、
> §3.7 表范围补 `@lift_enter` 的**唯一例外**、P2b 前置枚举统一成一套、rep 的 ECX 读归到 `repBulkPlan:149`、
> 夹具断言写 `handle != 0`、mac 的 `X86` 偏移与“真循环 30–40”标【推断】。
> **v11 的一句话**：v10 的方向 / 编号 / 六条裁决 / ABI 签名**一条不改**；v11 只改三件事——
> ① **v0b 的成本有两个分母**：IR 的 **7.4×**（10 store / 1.36）与 native 的 **137 字 ≈ 100.7×**
> （2×`memcpy(268)` = 536 B 拷贝 / 1,072 B 流量，134 个 memcpy 写 + 3 个显式字段 store）是**同一处边界的两种读数**，
> ⛔ **不可相加**；`st_abi`（store 次数，分母 guest call）与 `host_bytes`（字节 / 流量，分母 host dispatch）
> 是**不同分母**。P2a 的墙钟 **−0.88% 不可分辨**（2.4% dispatch 份额；2×5 ns × 171k ≈ **1.7 ms ≈ 0.012%**，
> 1.7 / 13,738 = **0.01237%**；0.01245% 对应 1.711 ms = 171,059 × 10 ns，两处都只写 ≈0.012%）。
> ② **P2b 的目标改为 v1 live-out**：v0b **只留 BAIL/fallback 的 generic thunk**；**P2a = 单 `define` scaffold**
> （已跑，见 §7），**P2b = v1 specialized body + live-in/out + 全量 host call/ret**；P3.5 的 v1 **提前到 P2b**，
> P3.5 只做**收口 / 全量 gate**（不引入新 ABI）。③ **P2a 的读数入册**（`0x42C74E`、8/8 字节隔离、≈77.4k / ≈171.1k
> dispatch、82.99 / 183.38 MB、`__text +112 B`、`ret_ea=0` 只测 BAIL、`eip` 在 D 出口、canonical 同步区间
> **268 B**、`ProtoHost`、`LIFT_AOT_PROTO_DABI` 缺省 OFF）。**v11 没有新 blocker**：v1 形状在 v10 已写死，
> v0b 的 thunk 仍是所有 BAIL / fallback 的兜底。

## 0. 用户裁决（v1/v2/v3 原样保留，⛔ 不重新裁决）

1. **不为 x86 / ARM 各写一套实现**：同一个翻译器 → 同一份 **target-independent LLVM IR** → x86-64 / ARM64 两个后端；
   profile 用 guest/IR 级计数（`guest_ea` / `ir_block_id`），host PGO/BOLT 只作单端调优。
   **v5 含义**：IR 里不得出现宿主 `X86` 偏移、`sizeof(std::string)` skew、`long double` / `x86_fp80`、
   `%cpu` 指针；guest 状态只经 `%GuestState` 的**类型化** GEP 或 §3.5 的 helper ABI。
2. **可以完全不支持任意 EA 的 resume**：正常业务是 call/return；`setjmp` / `longjmp` / `iret` /
   obfuscation / overlay 即使 crash 也可接受。**v5 含义**：入口表不承诺任意中段 EA；
   进入未承诺 EA ⇒ `entry_miss` **响亮停**（§4.2 / §5.3）；BAIL 只做一次显式派发，不插回本地 CFG。
   **v4/v5 新增含义**：BAIL 的 EA 若**恰好等于某个活着的宿主帧的 `%ret_ea`**，该帧本地续接（这是 SEH 的唯一续延机制，
   §4.4）；**同类 `%ret_ea` 可因递归同时活着多帧 ⇒ 按 LIFO 最内层先匹配**（§4.4）；除此之外 BAIL 仍然是
   “上抛 + 一次派发”，不命中仍响亮停。
3. **SEH 保留为 Quit 正确性路径**：Quit / ESC / 关窗必须正确；SEH 走冷路径、性能不重要；
   只保留 E5 的 2 个 **特殊入口**（`0x513B90` / `0x41389A`）。**v5 含义**：保留现有 `seh.cpp` 状态机、
   **不用 LLVM landingpad**；2 个根 + 6 个 U-ABI 内部 entry（§5.2）；`kSehDispatchEa` **必须保留**（§5.6 / §6）；
   **v4 新增**：SEH 在 D 调用点**同步泵**（`@seh_pump`），不再把 `status=3` 沿 `ret` 逐层上抛后由宿主兜底（B12）；
   **v5 补**：泵在**每次 `step` 之后、每次嵌套 `@lift_enter` 之前/之后**都做 `cpu_ ↔ canonical` 同步（M28），
   `CallHandler` 收到 BAIL 必须退出泵并让 `step` 的弃帧分支清层（B14），`Transfer` 先判 `s.eip == ret_ea`（B14）。
4. **不做 host 栈深度守卫**：信任 guest；若实际爆栈，按缺陷处理。`musttail` 只作实现选择，
   不作正确性前置。**v5 含义**：验收不含栈深度阈值；`musttail` 失败退回 `tail` 并记录（§4.7）；
   同步 SEH / 回调泵**允许多一个宿主帧**（冷路径），这是裁决 #3/#4 明示接受的代价。
5. **shim typed ABI 推迟**：`timeGetTime` / `PeekMessageA` 快路径保留；本轮不动 shim 热路径。
   **v5 含义**：P5 才做 typed shim；P2b 只做 shim **间接入口 ladder**（§4.2 / §4.3）；
   shim 的 268 B 状态同步（§3.8）在 P2b 量成本，**P5 之前不改**。
6. **`%st` 的最终去向**：正常 guest call/return 不落 `%st`；`%st` 只在 shim / SEH /
   可观察指令（`pushad/popad`、`pushfd/popfd`、`int/iret`、**`rep`**）/ 未翻译 fallback。
   **v5 含义**：`%st` 不再是参数、也不是 `%cpu` 的别名；它只是 canonical `%GuestState`（§3.1）在边界上的物化值。
   **v5 把它拆成两个阶段交付**：P3 曾计划用 **v0b**（canonical 提交，**仍然落 `%st`**，只作正确性基线；
   v11 改为 **v0b 只做 BAIL/fallback 的 thunk**）；
   **v1** 才兑现“正常 call/return 不落 `%st`”（§3.6 / §7），**有 gate、不是口号**（M25）——v5/v9 把它放在
   P3.5，**v11 提前到 P2b**（见本段末尾的 v11 注）。
   **v5 的计数口径（复审两个待点头项之 1，父级已按条件暂批准，写死）**：P3.5 同时报
   **`st_abi_store/load`**（ABI 物化）· **`fault_state_store`**（fault 冷块精确提交）· **`shim_bytes`**
   （shim 边界字节成本）三个数；gate 只对 **`st_abi_store/load`（①，canonical 分量）**，⛔ **不含 ②
   `st_abi_arg_store`**（v14 / N1：v13 写的“gate 只对 `st_abi_*`”按通配字面包含 ②，会让 #6 的 0 永远不可达），
   **⛔ 不再用“全量 3,566”代表一切 `%st`**。
   **v6 再单列 `fpu_state_store`**（`lift_x87_sem` 的 8 个 `GuestFPU` store，**不在 `%st`**）——
   于是 `st_abi` 的分母 = **3,572**，3,580 只是“真边界合计”（minor 1，§3.6）。
   **fault 影子不是每块 always-on**：只在 **fault 冷块**（`@guest_exception` / `@guest_exit_u` 之前）提交，
   正常路径 0 store；这样它落在 **SEH 路径**（#6 的枚举）里，不是 #6 之外的新汇（M27 / M29）。
   它也不覆盖 x87/XMM：SEH 的 CONTEXT / fault 报告只消费 8 GPR + eflags + esp + eip。
   **v6 补（M41）**：这条“精确提交”只对 `@guest_exception` / `@guest_exit_u`（SEH / `#DE` / SSE）成立；
   **内存 fault（`@guest_fault`）没有冷块**，只有最近一次提交 + side table 的精确 EA（§4.6 / §7）。
   **v9 / P1 读数（不改裁决，只把 #6 的两个阶段钉实）**：P1 实测 **byval 入口 50.0×**、
   **v0 全量 58.8×** ⇒ P3 的 v0b 是唯一可行的正确性基线；**v1 是唯一能让正常 call/return
   不落 `%st` 的路径**（§3.6；v5/v9 放在 P3.5，**v11 提前到 P2b**）。P1 没有改变 #6 的枚举，也没有把
   `%st` 加回正常路径。
   **v11 的排期变化（不改 #6）**：v1 的引入点从 P3.5 **提前到 P2b**（P2a 已用单函数 scaffold 证明隔离与
   出入口形状）；**v0b 只保留为 BAIL / fallback 的 generic thunk**——其中 **fallback 是 #6 原文的
   “未翻译 fallback”**（不是把 `%st` 加回正常 call/return）。⇒ #6 的判据（正常 call/return 的
   `%st` ABI store/load = 0）**一个字不改**，只是兑现它的阶段从 P3.5 移到 P2b。
   **v12 / E：原样引 #6（上面第 6 条，⛔ 不替它加“边界”）**。**残留面 = #64 排期裁决接受的例外，不是 #6 原文**：
   表项 / **间接 guest call（`call [mem]`）** / host 边界 / U-D 桥 / **1,446 个非结构化 callee 的直接调用**
   （`structurable ≈ 9,533 / 10,979`）仍经 v0b thunk 落 `%st`；§3.6 的 gate 只对**直接** call/return 站点
   ⇒ **P2b 完成 ≠ #6 在字面上完全兑现**。P2b 报告必须给出 **`仍落 %st 的入口数 / 函数数（含 1,446）/ 间接站点数`**。
    **BAIL 不在这张表里**——它是**非正常返回**，归口见 §3.6 / A1：记 `st_abi` 的“通用 thunk 实际值”，
    ⛔ 不进 #6 的正常 call/return gate，P2b 单列 `bail` 读数（v13 / m5）。
   若用户要让**间接 call 也零 `%st`**，那是**新的裁决**（如“每个间接站点内联 `lookup_entry` + 按 kind 的
   specialized 臂”），⛔ 不在本 patch 里改判据。

## 1. 修订摘要（v4 / v5 / v6 = 历史 · v7–v13 = 当前）

> **元规则（v7 / M43 + v8 / M44 + v9 沿用同一条，单向断言，写死）**：**本文件正文 + 本节的
> `修订摘要（#34–#79）` 是当前规范**（#34–#40 = v7；#41–#45 = v8；#46–#52 = v9 / P1；
> #53–#55 = v9 / v8 复审 MA1–MA3 + minor；#56–#62 = v10 / M1 + 6 minor；#63–#67 = v11 / P2a + P2 目标改 v1；
> #68–#75 = v12 / 5 Major（A–E）+ 11 Minor；#76–#79 = v13 / 3 Major（A1 / A2 / C）+ 8 Minor；
> #80 = v14 / A1 调用点定义 + 6 条 Minor（N1–N6））；
> **v4 / v5 / v6 三张摘要表只是历史**（“当时怎么改的”的记录），**不具规范力**。
> 冲突处置只有一个方向：**正文 > 当前摘要（#34–#79） > 历史摘要**——正文与当前摘要冲突 ⇒ **正文对**，
> 且当前摘要**当场改**（它属于当前规范，⛔ 不许留在原地假装历史）。
> ⇒ ⛔ 不再写“以正文与 vX 摘要为准”这种双源句（v6 的写法自相矛盾：同一段既说 v5/v6 摘要是历史、
> 又说它们为准；那是 B16 的成因，不是它的解药）。
> ⇒ 历史摘要里的旧句**保留原文** + 一条指针（例：v5 #12 的“立即再 `step` 一次”已由 v6 按 B16 改掉、
> v7 按 M43 恢复原文并加脚注，见 #25），⛔ 不许一边改写一边叫历史。
> 具体被正文修正过的旧口径：v4 的“全量 3,566”、`0x4E7094` 次判据、“块入口影子”（v5 修）；
> v5 的 #12 BAIL 控制流（v6 修）；v5/v6 的“helper 同步表只覆盖三个 shim helper”（v7 修，B18）；
> v7 的“每个 `extern "C"` 符号都必须在同步表里”**过强、按字面不成立**（v8 修，M44：
> declare ⊆ helper 表；谓词 P 的 5 个符号 ⊆ 同步表；其余显式 0 B / 只读 / 由其它提交点覆盖）；
> v8 的“v0 ≈ 35–50× / v0b ≈ 15–40× / 按 8 B 粒度 ≈ 35 次 copy / host 边界 536 B ≈ 34 次 16 B 搬移”
> **被 P1 的两 target 实测取代**（v9 修：byval 50.0× / v0 58.8× / v0b 7.4× / 完整账 14.7×；
> host 边界 = 2×268 B 拷贝 / 1,072 B 流量 / 2 次 `memcpy`；1.36 的出处 = `04 §4.3:339-349` + `07:170`）。
> **v11 补一句分母纪律**：v0b 的 **7.4×** 是 **IR 字段计数**（10 store / 1.36，`st_abi` 口径）；P2a 的
> native 是 **137 字 ≈ 100.7×**（2×`memcpy(268)` 的 134 个写 + 3 个显式字段 store；`host_bytes` 口径）。
> 两者是**同一处边界的两种读数**，⛔ 不可相加；`st_abi` 与 `host_bytes` 不同分母（guest call vs host dispatch）。

**v4 修订摘要（历史，不具规范力；B11 / B12 + minor 1–13）**：

| # | 修订 | 复审条目 | v4 落点 |
|---:|---|---|---|
| 1 | **状态真源唯一化（选复审的选项 2）**：canonical `HostCtx.state` 是唯一真源；**D-ABI 删掉 `%in`/`%out`**（既不 byval 也不传指针）；调用点在 `call` 前把 **call-site 的** live-out 提交到 canonical；callee 从 canonical 读；返回状态写回 canonical；**没有 caller 影子** | **B11** | §3.2 / §3.8 / §4.4 |
| 2 | **三个提交点表**：块入口（fault 诊断）/ call site（ABI）/ host 边界（dispatch）三者不混写；给出 host `cpu_ ↔ HostCtx.state` 的 2×268 B 同步点与成本；递归/嵌套不保存 caller 影子（只覆盖 + 重新装载） | **B11** | §3.8 / §4.6 |
| 3 | **SEH 执行模型 = 同步 SEH**：D 调用点收到 `kSehDispatchEa` / `status=3` 不返回 `status=3`，而是就地调 `@seh_pump(host, mem, ret_ea)`；泵在**当前 D 宿主帧仍在**时跑 `seh_.step` + 嵌套 `@lift_enter`，返回 resume EA；`== %ret_ea` ⇒ 本地续接，`!=` ⇒ BAIL。catch 的 `retn`（`0x4BB51C`）就是这样回到调用点的 | **B12** | §4.4 / §6.1 / §6.6 |
| 4 | `@u_to_d` 增加 `%ret_ea`；U call site 的 `%ret_ea` 从 `[state.esp]` 读、jmp 传 0；U 的直接跨函数 `jmp`（`0x513B90`）写死降级 `%r = @lift_dyn_u(state, mem, 0, target); ret i32 %r`；`kSehHandlerReturnEa` / catch resume **先给泵**、⛔ 不先 `lookup_entry`；P4 gate 加 `entry_miss=0` | **B12** | §4.2 / §4.3 / §4.5 / §6.6 / §7 |
| 5 | **`@seh_probe` 的 “E5 可达” 谓词写死**：沿 `fs:[0]` 逐层读 handler；`0x513B90` 命中；`0x4E7094`（`___CxxFrameHandler3`）时按 FuncInfo 的 catch 表判 E5 handler 簇；合成夹具验证命中/不命中 | **M22** | §6.4 |
| 6 | `seh_guest_boundary_` 的扫描**移出** `if (cpu.eip == kSehDispatchEa)`：`seh_.busy() && calls_.active()` 就扫；winmm 同步 | **M23** | §4.6 / §6.1 |
| 7 | **host 侧 `@lift_enter` 调度循环**：status 0/1/3/BAIL 的动作、先泵后查表、BAIL 一次 lookup/miss、计数器挂点；status 2（CALLBACK）**退役** | **M24** | §4.5 |
| 8 | **v1（正常 call/return 不落 `%st`）有 phase/gate**：新增 **P3.5**（与 P4 并行）；gate = 热路径 `%st` ABI store/load → 0，全量 = 3,566 热边界 + 可观察 + 通用 thunk（报实际值）；指纹不变。若 gate 不可达 ⇒ v0b 是终点，**必须请用户改 #6，⛔ 不静默缩小** | **M25** | §3.6 / §7 / §8.6 |
| 9 | `@u_host` 的 thread-local 在 feeder / winmm / 泵的入口设置、收口清除；`GuestFaultSite` 每线程登记 | **M26** | §4.3 / §4.6 |
| 10 | minor 13 条逐条修（`kContinuationEa` 站点数、probe 对 `X86` 的 `offsetof`、`ret i32` gate、搬运量算法、`@lift_dyn` 无 byval、helper 的 LTO、`beginRaise` 失败、`%LiftEntry` C 镜像、旧 C++ `lift_dyn` 退役、`fpu_bridge.h` 路径、`@guest_exit_u` 的 `%access`、5,504/5,507 双口径、1.5× gate 的定位） | **minor 1–13** | 分散于 §3–§8，逐条见 changes |

**v5 修订摘要（历史，不具规范力；B13 / B14 / B15 + M27–M38 + 两个待点头项）**：

| # | 修订 | 复审条目 | v5 落点 |
|---:|---|---|---|
| 11 | **提交点表补全**：§3.8 增加 **跨函数 `jmp` / 间接 `jmp` / U call site** 三行（另把“块入口”改成“callee 入口只重载”，并单列 fault 冷块）；§4.1 的 jmp 行从“无额外”改成“同 call-site 提交（`musttail` / `@lift_dyn` / `@lift_dyn_u` 前）”；**v0b callee 入口第一条语义动作 = canonical → SSA 重载**，⛔ 不沿用块入口值 | **B13** | §3.2 / §3.8 / §4.1 / §4.2 |
| 12 | **同步泵的控制流写死**：`CallHandler` 的 `status 0` 继续 loop、`1` 退出、`BAIL\|EA` 立即再 `step` 一次并只接受“弃帧 Transfer(eip==EA)” → resume=EA 退出；`Transfer` **先判 `s.eip == ret_ea ⇒ {0,0}`**；`None` 分 `!busy` 与 `awaitingHandler()` 两源；Quit 续延 = **`0x4BB51C`**；P4 gate 加 `entry_miss=0`〔**v7 / M43 恢复 v5 原文**：本行是**历史**、⛔ 不是规范；其中“立即再 `step` 一次”与 §6.1 **相反**，已由 v6（B16）改掉——现行口径见 §6.1 与 v7 #36；#25 只是 v6 历史指针**，v7/v8 不再在本行里改写〕 | **B14** | §6.1 / §6.6 / §7 / §8.5 / §8.6 |
| 13 | **shim 返回值五分类**：① resume ② halt ③ 桩 EA（`@in_stub_page` + `@shim_stub`，同一 D 宿主帧）④ 回调（`@callback_pump`，**不**断言 `calls_.active()`；同时处理 `calls_` 与 `cpu.shim.callback` 两条机制）⑤ 其它 guest EA（`@lift_dyn` 一次）；`kContinuationEa` 字面量退役，续延哨兵一律**桩页发号**；`@callback_pump` 的哨兵 = `load [state.esp]` | **B15** | §3.7 / §4.4 / §4.6 / §5.6 |
| 14 | **fault 现场精确提交**：删除“每块 fault 影子”；只在 **fault 冷块**（`@guest_exception` / `@guest_exit_u` 之前）flush **当前** GPR+eflags+esp+eip，`beginRaise` 拿精确 esp；正常路径 0 store；`fault_state_store` 单独计 | **M27 / M29 / M34** | §3.8 / §4.6 / §6.5 |
| 15 | **U-ABI 体直写 canonical（不缓存）**：U call site 的 `%ret_ea = load [state.esp]` 天然是当前值；`@lift_dyn_u` 的 `%host` 只在 d / miss 分支取 | **B13 / minor 6** | §4.2 / §4.3 |
| 16 | **`@seh_probe` 只认 `handler == 0x00513B90`**：⛔ 不解析 FuncInfo / TryBlockMap / HandlerType；`0x4E7094` 直接登记不是 E5 的链形状（E5 的 FuncInfo 由 `0x513B90` 硬编码进 EAX）；Quit **不走 probe** | **M33** | §6.4 |
| 17 | **`%LiftEntry` 的 Win64 ABI 写对**：16 B 聚合走 **sret**（RAX:RDX 只用于 ≤8 B）；ARM64 走 x0/x1；`%GuestRet` 8 B 才是 RAX | **M31** | §3.1 / §3.7 / §11 |
| 18 | **`@guest_state` 不再依赖 LTO 内联 `HostCtx`**：`kHostCtxStateOff = 0` + `static_assert(offsetof(HostCtx,state)==0)`；IR 里是这一条宿主偏移 GEP，`lift_abi.cpp` 不认识 `HostCtx` | **M32** | §3.7 / §4.3 |
| 19 | **feeder / winmm 各自的 `HostCtx`**：`HostCtx` 持 `GuestState state` + `X86* cpu`（不是内嵌 `X86`）；三处上下文各自装配、`@u_host` TLS 指向自己 | **M36** | §4.3 / §4.6 |
| 20 | **`%st` 基线对账 + 三个计数**：`st_abi` / `fault_state_store` / `shim_bytes`；3,580 = 3,566 + 14（x87 8 + direct 6）；178,501/142,948（04）与 174,378/188,029（region-SSA）是两个口径，P3.5 只用 `st_abi_*` 自己的前后读数（**v6 拆名**：`st_abi` 分母 = 3,572；3,580 含 8 个 `GuestFPU` store，单列 `fpu_state_store`，见 §3.6） | **M30 / M37 / 待点头 1** | §3.6 / §8.2 / §8.3 |
| 21 | **BAIL 逐帧匹配 = LIFO 最内层先匹配**：不是“至多一帧”；递归同址夹具；不命中仍响亮停 | **待点头 2** | §4.4 / §9 R20 |
| 22 | **6 个 SEH 内部 entry 的 P3/P4 口径**：P3 先保留（5,506 是**上界**）；P4 用 `ret i32 <EA>` 静态扫描 + `u_jmp` 计数证明死项后回落 5,500 | **M35** | §5.2 / §7 / §12 |
| 23 | **初始返回哨兵**：`AotHost::prepare` 在初始栈顶写本上下文的**桩页发号哨兵**，主循环用它当 `%ret_ea`；`0xFFFFFFFF` 只作防御；winmm / feeder 同样发号 | **M38** | §4.5 / §4.6 |
| 24 | **shim 边界字节成本**：3,566 是 **ABI store 次数**，不是字节；`shim_bytes` 在 **P2b** / P3.5 实测（预计 ≈ 2×268 B/次），P5 才降〔**v13 / m6：`2×268 B/次` 是 v5 时期的旧读数**，已由 #66 / #74 改成“同步次数 × 268 B、按方向”；本行保留原文作历史，⛔ 不要再当规范引用〕 | **M30** | §3.6 / §3.7 / §8.3 |

**v6 修订摘要（历史，不具规范力；B16 / B17 + M39–M41 + minor 1–8）**：

| # | 修订 | 复审条目 | v6 落点 |
|---:|---|---|---|
| 25 | **摘要行与规范段对齐（规范只在 §6.1）**：`CallHandler` 收到 `BAIL\|EA` **不继续 loop**——先 `discardAbandoned` 清弃帧层，`!busy` ⇒ resume=EA 退出，`busy` 仍真 ⇒ 响亮停（v6 当时把 v5 #12 的原文**就地改写**了；**v7 / M43 已把 v5 #12 恢复原文 + 脚注**，`§1` 不再承载规范） | **B16** | §6.1 |
| 26 | **shim helper 的 canonical 出口契约**：在 `cpu_` 上执行叶子 / shim 的 helper（`@lift_clock_ms_direct` / `@lift_peek_direct` / `@shim_stub`）**执行前 `canonical → cpu_`、返回前 `cpu_ → canonical`（268 B）**；`@lift_shim_import` / `@lift_shim_reg` 不执行、不碰寄存器 ⇒ 0 B；否则 `%bb_<resume>` 重载到**调用前**的 EAX/ESP（静默错值）〔**v7 / B18 已把表补齐**：`@lift_rep_bulk` / `@lift_host_hook` 也在 `cpu_` 上执行，见 #34；本行是 v6 历史〕 | **B17** | §3.7 / §3.8 / §8.2 / §8.6 |
| 27 | **`_reg` / `_clock` 的 fallback 改成 `return regv`**：删掉 `::lift_dyn` 调用（P3 删掉 C++ `lift_dyn` 后会直接链接失败；留着则**双重派发**）；由 `@lift_shim_post` ⑤ 派发；P3 加 gate `rg '::lift_dyn' src/aot/lift_abi.cpp` = 0（`lift_abi.h` 的契约注释同改） | **B17** | §3.7 / §5.8 / §7 / §8.2 |
| 28 | **④ 的判据收紧**：`@lift_shim_post` ④ 只判 `@callback_active(host)`；“`%next` 是不是**当前**回调入口”由 `@callback_pump` 的**入口校验**做（新增只读 `GuestCallStack::currentFn()` + `cpu.shim.callback.callback_ea`），不匹配 ⇒ 响亮停〔**v7 / M42 已改成“降级成 ⑤ 的一次派发”**，见 #35；本行是 v6 历史〕 | **M39** | §3.7 / §4.6 |
| 29 | **“只有三个 adapter 可以 `switch kind`”统一**：保留三个 adapter，并**写死唯一站点级特例**——间接 `jmp` 站点可内联 `lookup_entry` + `switch`，但**只许 kind 0/1 两臂**；§4.2 / §3.2 / §5.7 / §8.2 四处同口径 | **M40** | §3.2 / §4.2 / §5.7 / §8.2 |
| 30 | **P2b 的 fault 判据分两档**：`@guest_exception` / `@guest_exit_u`（SEH / `#DE` / SSE）= 精确 EA + 精确 GPR/eflags/esp/eip；`@guest_fault`（内存 fault）= 精确 EA + **最近一次提交的**寄存器（诊断面，不声称精确） | **M41** | §4.6 / §7 / §9 R6 / §10 |
| 31 | **minor 1**：纯 `%st` 的 `st_abi` 分母 = **3,572**（3,566 + direct 6）；3,580 是**真边界合计**（含 8 个 `GuestFPU` store），x87 8 单列 `fpu_state_store` | **minor 1** | §3.6 / §7 / §8.2 / §8.3 |
| 32 | **minor 2**：`blockExitGprMask` 对 call / ret / 间接 jmp **恒 `0xFF`**（只有 `Jcc` 与单元内 imm `jmp` 收窄）⇒ “提交≠块出口 flush”的真实理由改写 | **minor 2** | §2 / §3.8 |
| 33 | **minor 3–8**：`thread_local` 在 `fault_state.cpp:17`；§6.1 的 `{1, ea}` → `{1, r.detail}`、`ret_ea != 0 && resume == ret_ea`、None 无第三来源；M23 的帧槽 = `saved_esp - 8`；`shim_bytes` 按来源拆（③ = 2×268）；`lift_abi.h:275/:289` 是注释（代码在 `lift_abi.cpp:499-507 / 521-525`）、`HostCtx` 是**新类型** | **minor 3–8** | §3.7 / §4.3 / §4.6 / §6.1 / §8.2 / §8.3 |

**修订摘要（当前规范的一部分；v7 #34–#40 = B18 + M42 / M43 + minor 1–5；v8 #41–#45 = M44 / M45 + pad 命名 + P0 读数 + v7 minor 1–5 收口；v9 #46–#52 = P1 ABI 原型结果；v8 复审 MA1–MA3 + minor 见 #53–#55；v10 #56–#62 = 复审 M1 + 6 minor；v11 #63–#67 = P2a 结果 + P2b 目标改 v1 live-out；v12 #68–#75 = v11 复审 5 Major（A–E）+ 11 Minor）**：

| # | 修订 | 复审条目 | 落点 |
|---:|---|---|---|
| 34 | **helper 的 canonical 同步义务表补齐**：`@lift_rep_bulk`（写 ECX/EDI；`movs` 另写 ESI）与 `@lift_host_hook`（写 EAX）**也在 `cpu_` 上执行**⇒ 与 clock/peek/stub 同一条双向 268 B；`@lift_instr_hook` 写成**显式契约“只读 guest GPR”**（0 B）。§3.8 的提交点表从 9 行扩到 **12 行**（rep / host hook / instr hook）；§8.2 的 gate 先写成“在 `cpu_` 上执行的 helper”（**v8 / M44 再收成谓词 P，见 #41**），P2b 单测扩到 rep / recovery / instr_hook（**v8 / M45 把 4 组期望改准，见 #42**）。顺带修 `@lift_rep_bulk` 的**签名**（4 参、无 `%mem`，见 §3.7 的证据） | **B18** | §3.7 / §3.8 / §7 P2b / §8.2 / §8.3 / §12 |
| 35 | **④ 的入口不匹配不再响停，降级成 ⑤**：`@callback_pump` 的入口校验失败 ⇒ `%r = <安装的 @lift_enter 函数指针>(host, mem, %ret_ea, %next)` **一次**，原样返回（miss ⇒ `@entry_miss` 响亮停）；计数器 `callback_not_entry`。【推断】回调体内的“guest 改写 IAT 槽后间接调用”是合法 ⑤，不再被劫持成响停 | **M42** | §3.7 / §4.6 / §7 P2b / §8.3 / §9 R24 / §12 |
| 36 | **元规则单向化**：正文 + **当前摘要（#34–#45）**是当前规范；v4/v5/v6 摘要**只是历史**；冲突只有一个方向（正文 > 当前摘要 > 历史）。**v5 #12 恢复原文** + “v6 已改，见 #25”脚注，⛔ 不再一边改写一边叫历史 | **M43** | §1 |
| 37 | **minor 1**：`::lift_dyn` 的 P3 gate 扩到 **4 处 `.cpp` 注释**（`lift_abi.cpp:511 / 528-529 / 541 / 559`，它们不含 `::` ⇒ 旧 gate 会绿）＋ 明确“旧 `lift_dyn` 实现段（`:767-832`）随 P3 整段删除”是唯一允许的残留 | **minor 1** | §5.8 / §7 P3 / §8.2 |
| 38 | **minor 2**：§4.6 不再另立“v0b 的提交点只有 call site / 返回点 / host 边界 / fault 冷块”清单 ⇒ 指回 §3.8 的 12 行表，结论（“同一块 push 之后 fault ⇒ 最近的是函数入口值”）不变 | **minor 2** | §4.6 |
| 39 | **minor 3**：`kLiftHalt` 的括注从 `@lift_clock_ms_direct` 行**挪到 `@lift_peek_direct` 行**（clock 叶子恒 `return ret`；`kLiftHalt` 只在 peek `:646` 与 `@shim_stub`） | **minor 3** | §3.7 |
| 40 | **minor 4 / 5**：(a) M40 的静态 gate 从“数站点”改成“**全树每个 `switch i32 %kind` 恰好 2 个 case**”（可判定、不需定位站点）；(b) §3.8 的 `joinExitSkipMask` 时序改写——它是**在 flush 之前算 `b_skip`、把 `final_mask` 交给 `flushBlockExit`**，抑制发生在 **flush 时**（`8624-8627`），不是 flush 之后 | **minor 4 / 5** | §8.2 / §12 / §3.8 / §2 |
| 41 | **M44：helper 同步完备性收成一个谓词**。删掉 v7 的“每个 `extern "C"` 符号都必须覆盖”与“每个在 `cpu_` 上执行的符号 ⊆ 12 行表”两句过强断言；改成 **`declare` 集合 ⊆ §3.7 helper 表；满足谓词 P 的 5 个符号 ⊆ §3.8 同步表；其余符号在 §3.7 的完备性账里显式落一类（只读 0 B / 不经 `cpu_` 0 B / 由其它提交点覆盖）**。谓词 P = 在 `cpu_` 上执行 guest 代码且可能改 guest GPR 且返回后回到会重载 canonical 的块。§8.2 的审计命令从 `rg 'declare .*@lift_'`（漏 `@lookup_entry` / `@shim_stub` / `@callback_active` / `@guest_*` / `@u_*` / `@seh_pump` 等，恒真）改成枚举**所有非 `@llvm.*` 的 declare**；§12 #20 同口径。**M44 必须在 P2b 的 gate / 单测落地前修完；P1 不阻塞**（§7 的 P2b 前置）。**v9 / MA1**：`declare` 集合先按 §3.7 的第 0 步过滤（跨分片 `@lift_cc_*`/`@g_*` 与生成 adapter 不算），否则原句在生成物上红 1,346 条（见 #53） | **M44** | §3.7 / §3.8 / §7 / §8.2 / §12 |
| 42 | **M45：P2b 的 4 组单测期望改准**。(1) clock/peek：`kLiftHalt` 情形判 `cpu_.running == false` + canonical 的 EAX/ESP/EIP == 叶子后状态，**canonical 没有 `running` 字段**（§3.1 的 272 B）。(2) `@lift_rep_bulk`：`stos` **不改 ESI**（`exec_string.cpp:123/126` 只在 `Op::Movs` 时更新 ESI）⇒ 断言 ESI 保持入口值；`st_done_` 夹具用**读** ECX 的指令（`mov eax, ecx` / `push ecx`），⛔ 不用 `mov ecx,1`（写立即数，观察不到重载）。(3) recovery：先 `resetHostHookState(false)`（`host_hook.cpp:46` 的 `recovery_checked` 早退），再断言 canonical EAX==0 / `recovery_prior_eax==X` / `cpu_.eax()==0`。(4) `@lift_instr_hook`：必须装一条会命中的 hook + sink（`instrHookAddEx` / `instrHookAddSink`），否则 `instrHooksActive()==false` 在 `instr_hook.cpp:1596` 早退、测试恒真。**v9 / MA2**：只装 hook + sink 仍空转（`:1363` engine / `:1364` cur / `:1395-1396` body 三道门）⇒ 还要铺 `engine → cur → frame` 并用 `instrHookStats(handle,&st).hits ≥ 1` 断言（见 #54）。**M45 也必须在 P2b gate / 单测落地前修完；P1 不阻塞** | **M45** | §3.7 / §7 / §8.6 / §12 |
| 43 | **pad 命名统一**：§11 的 C 布局 probe 改用 §3.1 的三个名字 `pad0`（60）/ `pad1`（133）/ `pad2`（268）；v7 的 probe 把 268 写成 `pad1`，与 §3.1 的 `pad1`（133）冲突。布局数值不变（272 / 8） | **v8 minor（v7 复审外，父级点名）** | §3.1 / §11 |
| 44 | **P0 结果 / 计数入册**：§2 / §7 / §8.6 的跳表读数从 `56 张表 / 601 项 / 598 root` 改成 **P0 实测 70 / 714 / 636**；§7 新增“P0 结果”读数（devirt 64 sites / 569 cases / 568 merged、gen99 11,078 → full 10,510 define、`ret i32` 41,644 → 41,394、派发表 35,345、S7 2 降级 + 89 升级、`__text` +173,056 B / +1.1432%、E1/E2 未跑）；`--devirt-jmptab=OFF` = **gen99**（+99 闭包根是无条件输入），⛔ 不是旧形状；§9 加 R29–R32；§12 加 P0 未做项 | **P0 报告 / 复审** | §2 / §7 / §8.6 / §9 / §12 |
| 45 | **v7 复审的 5 条 minor 同批收口**：m1 `.h:297-298` 的 gate 加 `lift_dyn\(cpu, regv\)`；m2 把 §3.8 的“返回点”行移到 fault 之后（打印序 = 计数序，9–12 行对上）；m3 v5 #12 的脚注改指 §6.1 + v7 #36（不再叫 #25 为“现行口径”）；m4 host hook 是 **2 个注入点**（`kHostHookEas`），不是 3；m5 §11 的 `rg -c` 改成按 `switch` 块数 `i32 <imm>, label` 的臂数（⛔ 不数“匹配到前两臂的行数”） | **v7 minor 1–5** | §5.8 / §3.8 / §1 / §3.7 / §8.2 / §11 |
| 46 | **P1：v0 否决 / v0b 确认**。P1 的两 target `-c -O2` 读数：byval 入向 **272 B 双向**（68 字 load + 68 字 store）= **50.0×**（1.36 store/call 基线）；byval 的写回在 `-O2` 下**全部被 DSE**（`byval_callee` 10 条写回 → `store=0`）⇒ byval **结构上不能承载“状态出”**，v0 只能再加 280 B sret（v0 全量 = 272 B 进 + 48 B 出 = 80 字 = **58.8×**）；v0b 的 callee 10 字 store = **7.4×**（完整账 20 字 = 14.7×）。1.5× = 2.04 store/call ⇒ **任何边界物化 10 GPR 的 ABI 都 ≥7.4×**，**1.5× 结构性不可达**；决策不是“v0 还是 v0b”，而是 **v0 否决、v0b 确认**；**v1 是唯一兑现 #6 的路径**。**v11 改排期（#64）**：v0b **只留 BAIL/fallback 的 generic thunk**，v1 **提前到 P2b**（P3.5 只收口），⛔ 不再写“P2 先用 v0b” | **P1-1 / P1-1b / P1-1c** | §3.6 / §7 P1 结果 / §9 R1 / §12 |
| 47 | **P1：`@lift_enter` = 2×268 B 拷贝 / 1,072 B 流量 per dispatch**。两向各 268 B ⇒ **536 B 拷贝 + 536 B 读取 = 1,072 B 流量**；`-O2` 落成 **2 次 `memcpy(268)` 调用**（不是一次 16 B 搬移，也不是一次 `rep movsb`）；频率 = host dispatch 次数（主循环 / feeder / winmm / SEH 泵 / 回调泵），**与 1.36 store/call 不同分母**；写进 §3.8 的 host 边界行 + §8.3 的 `host_bytes` 独立读数；⛔ 不并进 `shim_bytes`。**v11 补（#63 / #66）**：这是 **P2a 原型**的读数；native store-等价 = **137 字 ≈100.7×**（⛔ 不与 7.4× 相加）；v1 正常 dispatch **0 全量拷贝**，2×268 只在真边界 | **P1-2** | §3.8 / §7 P1 结果 / §8.3 / §9 R33 / §12 |
| 48 | **P1：`@lift_shim_post` 的 `-O2` 展开 = code-size 风险**。`it < 8` 的有界循环被完全展开成 **243 指令 / 71 控制转移 / ≈1 KB**（win32 `llvm-objdump`）；调用面 = 每个 shim 站点返回后（04 的 2,258 个 shim 站点）。**形状写死**：`@lift_shim_post` = `cold` + `noinline` 的 IR 函数；③ 的重分类保留为**真循环** + `llvm.loop.unroll.disable`；gate = `@lift_shim_post` 的指令行数 **≤100**；备选 = 一次 `switch` + 尾派发（⛔ 不复制 8 份分类链）。同时**写死保留值（0 / 0xFFFFFFFF / kNotStub）的插入点在 ② 之后、③ 之前**（P1 §3 风险 2：否则 `0xFFFFFFFF` 会先被 ⑤ 吃掉、`0` 在回调体内会被 ④ 抢先） | **P1-3** | §3.7 / §8.2 / §9 R34 / §12 |
| 49 | **P1：`@lift_rep_bulk` 的窄同步最小集 = 20 B 进 + 12 B 出，不是 24 B**。`repBulkExecute` 读 EDI/ESI/ECX/EAX + DF（EFLAGS）、写 ECX/EDI（`movs` 另写 ESI）⇒ 最小正确集 = **ECX/ESI/EDI/EAX/EFLAGS（20 B 进）+ ECX/ESI/EDI（12 B 出）= 32 B**；「只同步 ECX/ESI/EDI」= 24 B **连语义都不够**（漏 EAX/EFLAGS 读；`repBulkPlan` 还要读 `cpu.mem->safeMode()/committed()`）。**选择写死 = 整块 2×268 B**（correctness + `X86&` 接口）；20/12 是**被否决的选项**，只在 **P2b** 的 `shim_bytes` 证明 rep 在热路径时单开 ABI 修订（并同时删 §3.7 的 rep 行），⛔ 不保留两套 | **P1-4** | §3.7 / §3.8 / §9 R28 / §12 |
| 50 | **P1：`%LiftEntry` 的 Win64 sret 已实测**。`-O2`：`leaq 40(%rsp), %rcx` + `callq lookup_entry` + `movq 48(%rsp), %rax`（隐藏 sret 指针在 RCX；`fn` 在缓冲 +8）；ARM64：`bl` + `mov x0, x1`（x0/x1）；负对照 `%GuestRet` 8 B = **寄存器返回**（Win64 `jmp` 尾调用 / ARM64 `w0`）。⇒ §3.1 / §3.2 / §3.7 / §11 的签名与调用点按这个写；C++ 侧 `@lift_enter` 仍返回 8 B `%GuestRet`（RAX / w0/w1），**不**承担 16 B sret；`%LiftEntry` 是否拆成 `{i64 packed}` 仍是 P1 的开放决策（R27） | **P1-5** | §3.1 / §3.2 / §3.7 / §8.2 / §9 R27 / §11 / §12 |
| 51 | **P1：`X86` 的 0..267 逐字段全等 + host-only 边界**。`-fdump-record-layouts-complete` / `offsetof` 第二层：`r@0 / eflags@32 / eip@36 / seg@40 / fs_base@52 / gs_base@56 / fpu@64..135 / xmm@136..263 / mxcsr@264 / pad2@268` **逐字段全等**；`X86.shim@272`（268..271 = 4 B 隐式 pad）；`sizeof(X86)=1784 / align 8`（win32 32 B `std::string`；mac = `1784 + kStringAbiSkew` = 1776）；host-only = **272..1783**；**x87 的 64..135 属于 `%GuestState.f`，不是差集**；负对照 `-DP1_MUTATE_SHIFT` **7 条红**（断言不是恒真）。`HostCtx` 的 `kHostCtxStateOff = 0` + `static_assert(offsetof(HostCtx,state)==0)` 与 `offsetof(X86,shim)==272` 是**两条**边界断言（canonical / guest 前缀），⛔ 不混 | **P1-6** | §3.1 / §4.3 / §7 P1 结果 / §9 R17 / §12 |
| 52 | **P1：读数入册 + 两处口径修正**。(a) 1.36 的出处从 §2 的「04 §3 / §4.3」改成 **`04 §4.3:339-349` + `07:170`**（除法在 04 §4.3 的表 + 07 复审，§3 里没有这个除法）；(b) `lift_gen_emit.cpp` 的行号口径从“工作区 +42”改成 **HEAD `259f7c67` = `353c5f74` + 42**（P1 三处独立命中：`:9446→9488` / `:9496→9538` / `:9504→9546`）；(c) `%GuestState` 272 / `%GuestRetFull` 280 / `%LiftEntry` 16 的布局 probe 两 target 逐项相同（负对照两条都红） | **P1-1 / P1-6 / P1 §7 风险 5** | §2 / §3.1 / §11 |
| 53 | **MA1：完备性第 1 句在生成物上不成立 ⇒ 审计加第 0 步**。实测 1,783 条非 `@llvm.*` declare / **1,355 unique**，其中 **1,344 个 `@lift_cc_*`**（跨分片 guest 函数声明）+ 11 个 `lift_*`；**`@lift_dyn` 今天是 C++ `extern "C"`**、**`@lift_stop` 的目标名是 `@lift_stop_d`** ⇒ 按“⊆ 28 符号表”有 **1,346 个无类可落**（P2b 后 `@lift_cc_*`→`@g_*` 同形）。修法：审计**第 0 步**排除跨分片声明 + 生成 adapter + 旧名（原始 11 个里 2 个被排除，剩下 **9 个**才是 host-boundary）；§3.7 的标题收窄成“runtime 侧 `extern "C"` helper，⛔ 不含被抬升的 guest 函数”；§8.2 / §11 / §12 #20 同口径 | **MA1** | §3.7 / §8.2 / §11 / §12 #20 |
| 54 | **MA2：group 4 只装 hook + sink 仍空转**。`instr_hook.cpp:1596` 只是第一道门；`instrHookProbe` 还要 `:1363` engine 单例、`:1364` cur < kFrameCount、`:1395-1396` body/in_body ⇒ 夹具必须**装 `wants_dispatch` + `on_dispatch` 的 sink（或 entry，且 `handle != 0`）+ 铺 `kEngineSingletonGlobal → engine → cur → frame(body/pc)`**，断言 `on_dispatch` / `InstrHookStatus.hits ≥ 1`；`instrHookStats(handle,&st)`（⛔ `instrHookStats().hits` 不存在）。§7 P2b 行 / §8.2 / §8.6 / §12 #17 同改 | **MA2（v10 / m5 更正返回值判据）** | §3.7 / §7 P2b / §8.2 / §8.6 / §12 #17 |
| 55 | **MA3 + 6 minor**。MA3：§7 P3 行 / §8.2 / §8.6 的 gate 写成 `\|`（ripgrep 里是**字面竖线**，实测 0 命中、exit 1）⇒ 改用多次 `-e`，并以 §5.8 为唯一可执行副本；表格里⛔ 不写 `\|`。minor：m1 §3.7 的 `@lift_enter` → §3.8 **第 8 行**；m2 §11 probe 补 `pad1` / `tag` / `pad2` 的直接断言（P1 实跑件把 133 当隐式 pad，等价）〔**v10 / M1 更正参照系**：`GuestState` 绝对 133/134（= `offsetof(GuestState,f)` + `GuestFPU` 相对 69/70）与 268（`pad2`）；⛔ 不是 `offsetof(GuestFPU,pad1)==133`，见 #56〕；m3 `switch i32 %kind` gate 加 **`switches ≥ 1`**（今天空集）；m4 `EDI == b ± n` 的 **`n = count × size`**（`exec_string.cpp:149`）；m5 `instrHookStats(handle,&st)` / `instrHookAddEx` 返回值（v10 更正成 `handle != 0`）；m6 v8 changes #44 的措辞（§2 是“保留 + 标注”，不是“改数”） | **MA3 / m1–m6** | §3.7 / §5.8 / §7 / §8.2 / §8.6 / §11 / §12 |
| 56 | **v10 / M1：§11 的 3 条 pad 断言参照系错（两 target 都编译不过）**。`offsetof(struct GuestFPU, top/pad1/tag)` 只能是 **68/69/70**（GuestFPU 内部相对偏移）；132/133/134 是 **GuestState 绝对**位置（= `offsetof(GuestState,f)` 64 + 相对）。v9 把绝对偏移写进了 `offsetof(GuestFPU, …)` ⇒ `clang --target=x86_64-pc-windows-msvc` 与 `--target=aarch64-apple-darwin` **都 exit 1**（`68 == 132` 等），§11 的“两目标都必须绿”按字面不可满足。修法：改成 `offsetof(GuestState,f) + offsetof(GuestFPU,{top,pad1,tag}) == {132,133,134}`（或直接 68/69/70），并写死参照系判据 “`offsetof(GuestFPU, …)` 是相对偏移，绝对 = `offsetof(GuestState,f)` + 相对”；§3.1 / §11 / `22-design-v9-changes` 的 m2 行（复审引用为 #55，该文件表内 #15）措辞同改。**v10 已用 clang 22.1.2 两 target 实测**：修正版 **exit 0**、旧写法（`-DPROBE_LEGACY`）**exit 1**（`.tmp/radical-aot/v10-m1-pad-probe.c`；§11 的 v10 命令） | **M1（v9 复审）** | §3.1 / §11 / §1 #55 / 22-v9-changes m2 行 |
| 57 | **v10 / m1：§5.8 是 P3 gate 的唯一可执行副本**。v9 在 §5.8 写了“唯一可执行副本”，但 §7 P3 行 / §8.2 的 `::lift_dyn` 行 / §8.6 P3 行**仍各写了一遍可执行命令**（四处副本）。修法：三处只保留**判据 + 覆盖范围**（`.cpp` 的 `::lift_dyn` / `.h` 的 `:276` 与 `:297-298` 契约注释 / `.cpp` 注释面 `:511` `:528-529` `:541` `:559`），命令文本一律指回 §5.8；⛔ 不再复制命令（改命令只改 §5.8 一处） | **m1（v9 复审）** | §5.8 / §7 P3 / §8.2 / §8.6 / §12 #30(c) |
| 58 | **v10 / m2：§3.7 表范围补 `@lift_enter` 的唯一例外**。v9 的表范围说“生成的 IR adapter 不进本表”，但 `@lift_enter` 就在表内（且 §3.7 别处明写它是生成的 IR、与三个 adapter 同级）。修法：加一句“`@lift_enter` 是**唯一例外**——它也是生成的 IR adapter，但 host 直接以 `extern "C"` 调它 ⇒ 在本表列签名（不属于 runtime helper）；其余生成 adapter 不进本表” | **m2（v9 复审）** | §3.7（表范围段） |
| 59 | **v10 / m3：P2b 前置枚举统一成一套**。v9 有五处文本、三套枚举（`M44 / M45 / MA1–MA3`、`M44 / M45 / MA2 / MA3`、`MA1 / MA2 / MA3`）；MA1 已并入 M44 的第 0 步。统一为 **`M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3`**（§7 P2b 行 / §7“P2b 的前置”段 / §8.6 P2b 行 / §12 #17 / §12 #30） | **m3（v9 复审）** | §7 / §8.6 / §12 #17 #30 |
| 60 | **v10 / m4：rep 的 ECX 读归到 `repBulkPlan:149`**。v9 写成“`repBulkExecute`（`exec_string.cpp:89-133`）读 EDI/ESI/ECX/EAX 与 DF”，但 `:89-133` 里没有 `cpu.ecx()` 读：ECX 在 **`repBulkPlan` `:149`**（`n = cpu.ecx() * size`），DF 闸门在 **`:162`**，`mem->safeMode()/committed()` 在 **`:180-190`**；`repBulkExecute` 读 `:90` EDI / `:91` ESI（仅 `Movs`）/ `:93` DF（方向）/ `:114` EAX，写 `:121-128` 的 ECX/EDI（`movs` 另写 ESI）。⇒ 最小正确集 **20 B 进 + 12 B 出**的结论**不变**，只改归因 | **m4（v9 复审）** | §3.7（rep 行 / 窄同步段）/ §1 #49 |
| 61 | **v10 / m5：`handle != 0`，不是 `no_injection`**。`instr_hook.h:207` 的返回类型是 `std::uint32_t`；`instr_hook.cpp:841-844` 的 `fail()` 返回 **0u** 并写 `*err`；`no_injection` 只是**错误串**（`instr_hook.h:204`），不是可比较常量。修法：夹具断言 **`handle != 0`**（或 `err == nullptr`；失败时 `err == "no_injection"`） | **m5（v9 复审）** | §3.7 group 4 / §1 #54 |
| 62 | **v10 / m6：两处证据级标注**。(a) §3.1 的 mac `X86` 偏移（`running@1648` / `insns@1656` / `audio_feeder@1688` / `sizeof=1776`）由 `x87_layout.h` 的 `kStringAbiSkew = -8` **推得**，P1 只实测 win32 ⇒ 标 **【推断】**；(b) §3.7 的“真循环约 30–40”只是设计期望（P1 只给 **243 指令 / 71 控制转移**），gate 仍是 `≤100`、由 P2b 的 objdump 读数说话 ⇒ 标 **【推断】** | **m6（v9 复审）** | §3.1 / §3.7 |
| 63 | **v11：v0b 成本有两个分母（⛔ 不可相加）**。IR 读数 = **10 store / 1.36 = 7.4×**（字段计数，`st_abi` 口径）；native 读数 = **2×`memcpy(268)`** ⇒ **536 B 拷贝 / 1,072 B 流量 per dispatch**，store-等价 = **134 字**（2×67 个 memcpy 写）+ **3 个显式字段 store**（ESP/ESI/eip；其余 **6 个 GPR + eflags** 不需要逐字段 store，由整块拷贝携带）= **137 字 / 1.36 ≈ 100.7×**（`host_bytes` 口径）。两者是**同一处边界**的 IR 视图与 native 视图，⛔ **不能相加**（10 个字段 store 在 native 被 memcpy 吸收，只剩 3 个）；⛔ 不要把 1,072 B 并进 `st_abi`（store 次数 vs 字节；分母 guest call vs host dispatch）。P2a 的墙钟 **−0.88% 不可分辨**：该 EA 只占 dispatch 时间 **2.4%**，2×5 ns × 171k ≈ **1.7 ms ≈ 0.012%**，run 间 spread 1.1–1.3%（§12.6 这台机器分辨不了 <5%） | **P2a / P2a 报告 §5.3–5.4** | §3.6 / §3.8 / §7 P2a 结果 / §8.2 / §8.3 / §9 R1 R33 |
| 64 | **v11：P2b 的目标改为 v1 live-out；v0b 只留 BAIL/fallback**。v0b 从“P2b/P3 的主 ABI”降为 **generic thunk**（表项 / 间接 / host 边界 / U-D 桥 / BAIL / fallback 才走它）；正常 **D→D call/return 走 v1 的 specialized body + live-in/live-out 参数/返回**（v10 §3.6 已写死的形状，**不重开 ABI**）。**P2 拆成 P2a / P2b**：P2a = 单 `define` scaffold（已跑，见 §7）；**P2b = v1 live-out + 全量 host call/ret + host 边界/回调/SEH/feeder/winmm 接线**。**P3.5 的 v1 提前到 P2b**：P3.5 不再引入 v1，只做**收口 / 全量 gate**（`st_abi` = 3,572 + thunk、四个计数并列、统一 registers-ABI 的备选仍在 P3.5 决策）。用户裁决 #6 不变：v0b 只出现在 #6 原文的“未翻译 fallback”面；表项 / 间接 guest call / host 边界 / U-D 桥 / 1,446 个非结构化 callee 的直接调用是 **#64 裁决接受的例外**（v12 / E，⛔ 不是 #6 原文） | **v11 / 用户排期裁决；v12 / E** | §3.2 / §3.6 / §4.4 / §7 / §8.6 |
| 65 | **v11：P2a 结果入册（读数是读数，不是最终 ABI）**。`0x42C74E`（`sub_42C720` 的收尾块）**1 block / 1 entry / 0 guest call / 0 shim / 0 stop**；默认 OFF 的 8 份 `.ll` 与 P0 full **8/8 逐字节相同**；ON **只改 part00**（part01–07 7/7 相同），`lift_table.inc` / `lift_pin.h` 不变；**≈77.4k dispatch（boot 240；多轮 77,388–77,430）/ ≈171.1k（SAVE10 全程；171,047–171,074）**，**82,988,880 B / 183,375,248 B**（= 1,072 × 当轮 dispatch）；`__text` **+112 B**（15,311,542 → 15,311,654），wrapper **176 B（map 口径；有效指令 164 B）**；**`ret_ea=0` 只测 BAIL 形状**（token 命中分支不可达，0 不是合法 next EA）；D 出口写 `eip = target`（旧块出口不写；消费者清单见 v12 / m4）；canonical 同步区间 = **268 B**（`%GuestState` 272 B 的 0..267；`pad2` 268..271 不参与）；`ProtoHost`（`state`@0 + `cpu` 指针）；`@lift_enter` / `@lookup_entry` 是本份 chunk 的**最小骨架**；`LIFT_AOT_PROTO_DABI` **缺省空 = OFF**，ON 只改一个 `define`。**这是 scaffold，不是 P2b 的最终形状** | **P2a 报告 §0 / §3 / §5；v12 / m1 m5** | §3.6 / §3.7 / §7 P2a 结果 / §11 |
| 66 | **v11：v1 规避 `@lift_enter` 的 1,072 B/dispatch**。v1 让 canonical 成为**跨 dispatch 的持久真源**：正常 host dispatch **不做** 268 B 全量拷贝（entry 只按 live-in 从 canonical 取、exit 只按 live-out 回写，或直接由 specialized 返回结构承载）；**整块 268 B 同步只发生在**：谓词 P 的 5 个 helper（clock/peek/stub/rep/host hook）＝**`shim_bytes`**、`@seh_pump` 的入口 / 每 step、`@callback_pump`、feeder/winmm 入口、context `prepare`/收口＝**`host_bytes`**；fault / 可观察 `%st` / BAIL / fallback 是**精确或部分提交**，不是全量拷贝。`host_bytes` 口径（v12 / m3）：**单位 = 同步次数 × 268 B、按方向分报**；**正常 dispatch 0 次 + 宿主边界的同步次数**（泵入口 1 次、一个泵轮次 2 次；⛔ 不写“2×268 B/次”）；**helper 的 2 次单向同步仍记 `shim_bytes`**（⛔ 不重复计入 `host_bytes`）；P2a 的 1,072 B/dispatch 是**原型上界**，不是 v1 的终点。宿主循环只读 host-only 字段（`running` / `stop_why` / 计数器，在 `X86` 272 之后），不需要 canonical 全量。**边界纪律**：canonical 是**边界真源**；v1 的直接 D→D call 不写它，但 **helper / 泵 / fault / BAIL / 间接 / 跨函数 jmp** 之前必须先提交本站 live-out（§3.8 的 v1 例外） | **v11 / P2a 读数 + P1 的 268 B 布局；v12 / m3** | §3.6 / §3.7 / §3.8 / §4.4 / §4.5 / §8.2 / §8.3 |
| 67 | **v11：P2b 的落地清单 + gate**。(1) v1 specialized body + generic thunk，直接 call site 走 specialized（`%st` ABI store/load = 0），表项/间接/host/U-D/BAIL 走 thunk；(2) `@lift_shim_post` = **cold + noinline + 真循环**（`llvm.loop.unroll.disable`），objdump **≤100 指令**（P1 243 / 71）；(3) rep = **整块 2×268 B**（默认，写死）；**20 B 进 + 12 B 出**只在 `shim_bytes` 证明 rep 在热路径时作**一次显式 ABI 修订**（并删 §3.7 的 rep 行），⛔ 不保留两套；(4) `%LiftEntry` 16 B **sret**（Win64 RCX / ARM64 x0/x1），P2b 沿用，不拆包除非另立决策；(5) `X86` 0..267 ↔ `HostCtx.state`@0 + `cpu` 指针，typed GEP（`%GuestState` 字段路径，`%state` 字节常量 = 0）；(6) shim / SEH / feeder / winmm / 回调全部经 `@lift_enter` + 三份 `HostCtx` + 桩页哨兵；(7) `ret_ea` token 的**正常返回 / BAIL / SEH** 三支都要有动态命中（P2a 只测 BAIL；token 命中 = status 0，BAIL 失配 = 上抛/宿主一次 lookup，SEH = `BAIL\|EA` → `@seh_pump`）；(8) **代码体积**：每函数两形（specialized + thunk）⇒ 报 `__text` 与 thunk 数；若膨胀失控，**先只给热函数 specialized、其余 thunk**（R36），⛔ 不静默退回“全部 v0b”；**(9) v12 / D + m7**：P2a 的 `lift_proto_begin/end`（无条件双向整块 268 B）**不是** P2b 的 thunk——v1 thunk 只做 live-in 装载 / live-out 写回（单向、按字段）；若早期复用 wrapper 做过渡，**fault 冷块的提交必须排在回写之后**并报 `fault_state_store` 非零；P2a 的两个临时 helper 名 `@lift_tick_host` / `@lift_entry_miss` 并回 §3.7 的表名（`@lift_tick(ptr %host,i32)` / `@entry_miss`；同名冲突随 `%cpu` 消失）。P2b 前置仍是 `M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3` + **P2a 开关处置**（v12 / B；v13 / m1：先补 M1 的 20 行 `Op::Call` 扫描再删，或保留 default-OFF；P2a 无 shim/SEH/hook，故未消费前四项） | **v11 / P1 + P2a；v12 / D m7 B** | §3.2 / §3.6 / §3.7 / §4.4 / §7 / §8.2 / §8.6 / §12 |
| 68 | **v12 / A：聚合 ABI 拆成两条判据**。§3.6 的“>8 B 实参也可能落内存副本 / >16 B 返回才 sret”自相矛盾（9–16 B 同时被判“内存副本”与“零成本”）；且 16 B `%LiftEntry` 在 Win64 **已实测 sret**。改成：**返回 Win64 ≤8 B（>8 B 即 sret；v13 / m2：指 `sizeof(%g_F_out)`，含 status/detail 8 B）/ ARM64 ≤16 B**；**实参目标形态 = Win64 ≤8 B 聚合 或 ≤4 个 i32 标量 / ARM64 ≤16 B**（当前签名在 `sret?=no` 时 `%ins` 只剩 R9 一个 8 B 槽；要 ≤4 标量须把 `%ins` 前置 = 显式签名修订，否则 >8 B 聚合走调用点内存副本；`sret?=yes` 见 #77）；逐函数报 **`fn, live_in_bytes, live_in_shape, n_scalar_args, live_in_st_abi_loads, live_in_st_abi_stores, live_out_total_bytes, live_out_payload_bytes, sret?, memarg?`**（v13 / m2 m3 定格式；v14 / N3 补齐 load / store 两列，与正文 10 列同步），任一为“是”进“非零成本”清单；**9–16 B live-in 只落 `st_abi`、⛔ 不落 `host_bytes`**（v13 / A1：`st_abi` 含 canonical 字段 store 与直接 / 配对调用点（**含 thunk→specialized**；分母 = guest 入口数，v14 / A1）写 `%ins` 的 `st_abi_arg_store`；`host_bytes` 只收 host 边界 268 B）。头部 / §3.2 的“D-ABI 没有状态参数”改成“**generic thunk 没有整块状态参数；v1 specialized 有函数私有的 live-in/out 聚合**” | **v11 复审 A** | §3.6 / §3.2 / §1 头部 / §9 R22 |
| 69 | **v12 / B：P2a 硬检查的实际范围**。`:8876-8896` 只查 **1 entry（= root）/ 非 intrinsic / 1 block / 以 guest `ret` 收尾**，`:8962-8967` 只查发完后多出 exit/halt；**没有** `Op::Call` / shim / host hook / SSE / `fs:`·`gs:` / x87 扫描——这些形状引用 `%cpu`，是 **clang 的 undefined 兜底（构建红）**，不是点名 `fail()`。§7 P2a 行 / §12 #31 改成实际范围；P2b 前置加一条：**删 `LIFT_AOT_PROTO_DABI` / `--proto-dabi` / `lift::proto`**（或先补 `p2a-review` M1 的 20 行扫描，否则是“不设防的单函数 D-ABI 开关”；**v13 / m1 已把这条收敛成“先补扫描再删 / 保留 default-OFF”二选一，见 #78**） | **v11 复审 B / p2a-review M1** | §7 P2a / §12 #31 / §7 “P2b 的前置” |
| 70 | **v12 / C → v13 / C：P2a scaffold 的继承判据（可执行版）**。P2a 已提交 **`1b73d62d`**（9 文件 = 8 改 + 新建 `guest_state.h`）；M2 已由 **`e9a5a28c` + `27bc2423` 落满 4/4**。P2b **继承 ⇔ (a) M2 4/4 + (b) `guest_state.h` 的两层断言原样搬进 `lift::GuestState` / `HostCtx`**；**M1 是 P2b 的 20 行 `Op::Call` 扫描，⛔ 不假装它随 scaffold 落过**（§14.1 不许回头改 `1b73d62d`）。开关与 M1 二选一：**先补扫描再删开关，或保留 default-OFF 开关**。**回退只在 P2b 明确放弃扫描时**：`git restore --source a2ecb79b -- <8 个修改>` + **`git rm src/aot/guest_state.h`** + 新提交；⛔ `reset` / `amend`。cache 判据 = `CMakeCache.txt` 的 `LIFT_AOT_PROTO_DABI:STRING=`（值空），⛔ 不是 `out/.cache/` | **v11 复审 C / p2a-review M1 M2；v13 / C m1 m8** | §12 #33 / §7 P2a 结果 / §7 “P2b 的前置” |
| 71 | **v12 / D：canonical 第二副本的方向不变量**。`lift_abi.cpp:895-912` 的 `lift_proto_begin/end` **无条件双向 268 B**，会覆盖 D 调用期间宿主对 `cpu_` 0..267 的写（fault VEH / SEH / hook）。写死：**出口不得整块 `state→cpu`；边界同步按方向**（泵入口 canonical→cpu_ 1×268、step 后 cpu_→canonical、嵌套 lift 后 canonical→cpu_，§6.1）；**P2a wrapper 不是 P2b 的 thunk**（thunk 只做 live-in 装载 / live-out 写回，单向按字段）；过渡期 fault 冷块提交排在回写之后 | **v11 复审 D / p2a-review M3** | §3.8 / §12 #67(9) / §7 P2b |
| 72 | **v12 / E：#6 原样引用 + 残留面写成例外**。§0 删掉塞进 #6 引文的“/ 边界”，原样引 #6；残留面（表项 / **间接 guest call** / host 边界 / U-D 桥 / **1,446 个非结构化 callee 的直接调用**，`structurable ≈ 9,533 / 10,979`）写成“**#64 裁决接受的例外，不是 #6 原文**”；§3.6 的 gate 只对直接站点 ⇒ **P2b 完成 ≠ #6 字面完全兑现**；P2b 必须报 `仍落 %st 的入口数 / 函数数（含 1,446）/ 间接站点数` | **v11 复审 E** | §0 / §3.2 / §3.6 / §1 #64 / §9 R36 |
| 73 | **v12 / m1 m5 m10：读数口径**。(a) boot 240 的 dispatch **不是常量**：多轮 **77,388 / 77,415 / 77,424 / 77,430**（spread 42 ≈ 0.054%）⇒ 写 **≈77.4k**，§8.6 的 P2a 行是**记录**、⛔ 不当可复跑 gate；SAVE10 同理 **171,047–171,074**；(b) wrapper **176 B 是 map next-symbol 口径，有效指令 164 B**（`0x1805b0a10`–`0x1805b0ab4`，填充到 `0xac0`）；`+112 B` 是 **OFF↔ON**，默认产品相对 P2a 之前 = **+128 B**（P0 对比，【推断】）；(c) **1.7 ms ≈ 0.012%**：**1.7 / 13,738 = 0.01237%**；**1.711 / 13,738 = 0.01245%**（= 171,059 × 10 ns 的读数）；两处都只写 ≈0.012%、⛔ 不写 0.013% 或 0.01245% | **v11 复审 m1 m5 m10** | §7 P2a 结果 / §8.6 / §11 / §1 #63 #65 |
| 74 | **v12 / m3 m6 m7：单位 / pad / helper 名**。(a) `host_bytes` 单位 = **同步次数 × 268 B**、按方向分报；**泵入口只 1×268**，一个 loop 轮次才是 2 次（§6.1 泵入口 / step 后 / 嵌套 lift 后；v12 文本行号 2044 / 2047 / 2057 / 2075，⛔ 不要按行号引用）；⛔ 不写“2×268 B/次”；(b) `pad0` **不是“恒 0”**（60..63 来自 `X86` 的隐式 pad、被 268 B memcpy 带过来；`pad2` 也不在同步区间）⇒ ⛔ 不要断言 `pad0/pad2 == 0`；(c) `@lift_tick_host` / `@lift_entry_miss` 是 **P2a 临时名**（同名 `@lift_tick(ptr %cpu,i32)` 被 10,509 个函数占用），P2b 并回 §3.7 表名 | **v11 复审 m3 m6 m7** | §3.6 / §3.8 / §8.2 / §8.3 / §3.1 / §8.1 |
| 75 | **v12 / m2 m4 m8 m9 m11：收口**。(a) **P2 → P2b**：未拆分的阶段名一次扫成 **P2b**（§8.3 的 6 行计数器 / §9 的 R5 R6 R8 R16 R25 R28 / rep 与 shadow 的“P2b 起” / `P2b 前置集合` 括注 / §12 #30），并在 §7 开头写死“**未拆分的 P2 = P2a + P2b，一律落 P2b**”（历史摘要 #1–#33 不改）；(b) `eip` 消费者清单补 **`aot_run.cpp:1077`** 与 **`aot_winmm.cpp:183/215/226`** ⇒ P2a 的 eip 写法**标【未证实】**、⛔ 不当“修正”定论；(c) #32 的“全量拷贝次数 = 0”**必须有计数器**：`host_full_copy`（整块 memcpy 处 +1，按方向分 in/out）+ 静态判据（thunk/派发路径 `movl $0x10C` = 0）；(d) §4.4 补 **v1 的返回点形状**（正常返回 `ret %g_F_out`、`status != 0` 才写 `%full_out` 回 canonical）；(e) **生成物形状夹具**：P2b 的 gate 加一条具名夹具（`@g_*` 两形 / 直接站点无 `%st` 访问 / thunk 入口首访 load / `switch %kind` 2 case），P2a 的一次性读数按 AGENTS §18 **明写不进常驻门禁** | **v11 复审 m2 m4 m8 m9 m11** | §7 / §8.2 / §8.3 / §8.6 / §9 / §12 #31 #32 #33 |
| 76 | **v13 / A1：9–16 B live-in 的落账（替换 v12 的自相矛盾）**。`st_abi` 的分子**广定义 = ABI 物化**：① `st_abi_store/load` = canonical `%GuestState` 的字段 load/store（3,572 分母 / #6 gate 只对它）；② **`st_abi_arg_store` = 直接 call site（callee 已知；含 thunk→specialized 的配对调用）写 callee `%ins` 的落内存字段 store**（9–16 B 临时副本、参数溢出、sret 返回缓冲写回都算；≤8 B 聚合拆字段进参数寄存器 = 计 0，v14 / N4；分母 = guest 入口数（thunk 路径 = thunk 入口数，含宿主 callback / feeder / winmm / SEH / BAIL），v14 / A1）。**`host_bytes` 只收 host 边界的整块 268 B 同步**（单位 = 同步次数 × 268 B、按方向）；调用点副本 ⛔ 不进 `host_bytes`（分母 / 单位都不同）。**一个物化只落一本**（⛔ 两边都算 / 都不算）；写成调用点整块副本时仍记 ② 的**字段宽 store 等价次数**。**BAIL 归口**：走 thunk ⇒ 记 ① 的“通用 thunk 实际值”，**不计入 #6 的正常 call/return gate、也不进 #64 的入口类型例外清单**，P2b 单列 `bail` 读数 | **v11 复审 A1** | §3.6 / §8.2 / §8.3 / §9 R22 |
| 77 | **v13 / A2：Win64 sret 吃 RCX ⇒ `%ins` 的预算按 `sret?` 拆两档**。`sret?=no`：`(host, mem, ret_ea, %ins)` 占 RCX/RDX/R8 ⇒ `%ins` 只剩 R9；`sret?=yes`：隐藏 sret 指针占 RCX，host/mem/ret_ea 顺移 RDX/R8/R9 ⇒ **`%ins` 无整数寄存器槽**（>8 B 聚合 = 临时副本 + 指针；≤8 B 聚合 = 第 5 参数栈槽）⇒ **8 B 聚合也 `memarg?=yes`**。ARM64 的 sret 走 **x8**（间接结果寄存器）⇒ 不占参数寄存器，`%ins` 仍是 x3–x7。**`memarg?` 必须结合 `sret?` 读**；要回到寄存器只有两条显式签名修订（`%g_F_out` 压回 8 B / `%ins` **前置**拿 RDX；只改 `ptr` 而⛔ 不前置仍落第 5 参数槽（栈），⛔ 不算回寄存器，v14 / N5） | **v11 复审 A2** | §3.6 / §9 R22 |
| 78 | **v13 / C：scaffold 继承判据改成可执行版**。“随 scaffold 提交落掉”对已提交的 `1b73d62d` 不可执行（AGENTS §14.1 禁 amend）⇒ 补落项只能是之后的独立提交。今天：**M2 4/4**（`e9a5a28c` 三处 + `27bc2423` 的 `cmake/options.cmake:114`）；**M1 已落 `9079527b`**（74 行）；`Op::Call` 是 **v1 前置 tripwire**（当前被 ret 门槛遮罩，v1 放宽后首负例 `0x407D70`）。M1 与开关绑定：**先补扫描再删开关，或保留 default-OFF 开关**。**不 revert / 不 amend**；只有 P2b **明确放弃扫描**才回退，回退 = `git restore --source a2ecb79b -- <8 个修改>` + **`git rm src/aot/guest_state.h`** + 新提交。cache 判据看 `CMakeCache.txt` 的值 | **v11 复审 C；v13 / C m1 m8** | §12 #33 / §7 P2a 结果 / §7 P2b 前置 |
| 79 | **v13 / 8 Minor 收口**。(a) B/C 二选一：**P2b 先补 M1 扫描再删开关，或保留 default-OFF 开关**（⛔ 两种半截状态）；(b) 返回阈值写 `sizeof(%g_F_out)` **含 status/detail 8 B**（Win64 ≤8 B ⇒ 载荷 0 B；ARM64 ≤16 B ⇒ 载荷 ≤8 B），报告同给 total / payload；(c) 报数加 **`live_in_shape` / `n_scalar_args`**（区分 16 B 聚合与 4 个 i32 标量）；(d) §6.1 自引用改成锚点名（v12 实际行号 2044 / 2047 / 2057 / 2075；旧的 1953 系列是 v11 行号）；(e) v5 历史 #24 的“2×268 B/次”标注旧读数；(f) `1.7 / 13,738 = 0.01237%`（0.01245% 是 1.711 ms）；(g) cache 检查 = `Select-String -Path out/CMakeCache.txt -Pattern '^LIFT_AOT_PROTO_DABI:STRING=$'` 命中 1 行，⛔ 不是 `out/.cache/`（clangd 索引 ≈2.9k 文件） | **v11 复审 8 Minor** | §3.6 / §7 / §8.2 / §8.3 / §9 R22 / §11 / §12 #33 |
| 80 | **v14 / A1 调用点定义 + N1–N5 口径收口（只改报数 / 用名，不改 gate）**。(a) **A1**：`st_abi_arg_store` 的站点从“guest call 调用点”改成 **直接 call site（callee 已知；含 thunk→specialized 的配对调用）**，**分母 = guest 入口数**（guest 直接 call；thunk 路径 = thunk 入口数，含宿主 callback / feeder / winmm / SEH / BAIL 派发）⇒ thunk 自己构建 `%g_F_in` 再调 specialized body 的 9–16 B 副本与 sret 缓冲写回**必须落 ②**（v13 字面会两边都不落账）；(b) **N1**：gate 用名收窄成 **`st_abi_store/load`（①）**，⛔ 不再是通配 `st_abi_*`；§8.2 的行标题改成“`st_abi` 账本（① + ②）”；(c) **N2**：逐函数列**拆成 `live_in_st_abi_loads` / `live_in_st_abi_stores`**（入口装载是 load，⛔ 不装进 stores 列）；(d) **N3**：#68 / §9 R22 的列清单补齐这两列（元规则：正文 > 当前摘要 ⇒ 摘要当场改）；(e) **N4**：② **只计真的落内存**（alloca / 调用点副本 / 参数溢出），**≤8 B 聚合拆字段进参数寄存器 = 计 0**（寄存器里没有 store）；(f) **N5**：`%ins` 回到寄存器只有“**前置**（拿 RDX）”，**只改 `ptr` 不前置仍落第 5 参数槽（栈）**，⛔ 不算回寄存器；(g) **N6** 只改 changes 文件的落点（`#67(9)` → `#67`（行尾）） | **v13 复审 A1 / N1–N6** | §0 / §3.6 / §8.2 / §8.3 / §8.4 / §9 R22 / §12 #32 / #76 #77 #68 |

**与 v3 的关系（不是推翻方向，是把 B11 选项 2 做彻底）**：

- v3 的 `%GuestState` 272 B / `%GuestRetFull` 280 B 布局断言**保留**（`%GuestRetFull` 降为 P1 原型，§3.2）。
- v3 的 `%in` byval **删除**：复审 B11 的选项 2 明确允许“把 `%in` 从 D-ABI 签名里删掉”。v0b 的 `(ptr %in, ptr %out)`
  也随之失去意义（canonical 就是那块内存）⇒ v0b = **8 B 返回 + canonical 写回**。这是比复审最小修法更彻底的形式
  （理由与反证见 changes 的 B11 行）。
- v3 的 `status=2（CALLBACK）` **退役**：同步 `@callback_pump` 在调用点接管；任何生产者都是宿主 bug（§3.3）。
- v3 的 `BAIL` 语义**扩展**为“逐帧匹配 `%ret_ea`”（§4.4）；`BAIL` 的 `state.esp` 修正为“ret 已弹完”的值（§3.4）。
- **不改**：target-independent `%GuestState`、5,500 / 5,506 / 5,507 的记账、P0–P6 的骨架（只插 P3.5）、
  `seh.cpp` 状态机、验收口径（语义指纹 / 静态计数 / Quit gate）。

## 2. 当前形状（读数，不是断言）

> **口径（v8 补）**：本节是 **P0 之前**（v7 合同写作时）的读数；P0 实现后的 IR 读数
> （`define` 10,510 / S1 70 表 / 714 项 / 636 distinct / devirt 64 site / 569 case）见 §7 的“P0 结果”。
> 两套数字都保留（历史对照），⛔ 不要混用；以当轮 `--jmptab-audit` / 生成器汇总为准。
> **v11 补**：**P2a 的读数不并进本节**——它是单 `define` 原型（已提交 `1b73d62d`，不是全量形状），不是当前产品的
> 全量形状；只在 §7 的“P2a 结果”里登记，并与 §2 的 P0 前读数分开看。

| 量 | 读数 | 来源 / 口径 |
|---|---:|---|
| `lift_cc_*` 分量 | **10,979** | IR `define` |
| 其中函数起点（root ∩ IDA） | **5,397** = 3,778 `proc` + 1,619 root 内 collapsed | 05 §2.2；总 collapsed 是 1,683，1,619 只是“在 root 里”那部分 |
| IDA 认得出的函数起点 | **5,496** = 3,813 `proc near` + 1,683 collapsed | 05 §1；**0 重复 EA、0 交集**（§11 复算） |
| 其中中段 / 折叠 / 未识别 root | **5,582** | 05 §2.2（类别有重叠，不可相加） |
| 派发 entry | **35,224 = 10,979 root + 24,245 call resume** | `lift_table.inc`（35,224 项 + 4 行头注）/ IR |
| call resume 占比 | **68.8%**；19,258 可逐条证明是 `call` 下一条 | 05 §3 |
| root 本身是 call 返回点 | **1,013**（05）/ 1,085（IR 可见） | 05 §3 |
| 回派发器出口 | **5,700**（call 3,245 + ret 1,819 + jmp 636）= 控制转移 **20.3%** | 04 §1 |
| `ret i32` | **41,489 = 41,270 + ~219** | 04 §3.3 |
| `%st` store / load | **178,501 / 142,948**；≈ **1.36 store/call** | `04 §4.3:339-349` + `07:170`（v9 / P1：除法在 §4.3 的表 + 07 复审；v8 原写“04 §3 / §4.3”，§3 里没有这个除法） |
| `%st` 热路径 | **3,566** = shim 2,258 + rep 1,249 + hook 3 + stop 56 | 04 §3 |
| x87 访问 / x87 regs / xmm | **206,688 / 2,114 / 103** | 04 §4.4 |
| **`%cpu` GEP 出现次数 / distinct 偏移** | **234,004 / 31** | 本轮只读普查（§11 命令）；28 个是 `%GuestState` 布局量，3 个是纯宿主量 |
| 3 个纯宿主偏移的出现次数 | `1664` × **10,979** · `616` × **276** · `1696` × **276** | 同上；`1664` 是每个函数一次 `flushTick`，616/1696 是原子闸 |
| `lift_stop` | **1,691** = 1,186 guest 异常 + 276 原子闸 + 113 `int` + 116 未实现 | 04 §6.4；guest 异常 = 665 + 386 + 107 + 28 |
| 历史 crash（目标没发现/没生成） | **6 起，0 起普通 call 目标缺口**；唯一真特殊跳转 = SEH（2 EA） | 06 §0 |
| 跳表 | **56 张表 / 601 条 `dd offset` / 598 个 root**（P0 前口径；P0 实测 **70 / 714 / 636**，见 §7 的 P0 结果） | 05 §5.2；P0 `--jmptab-audit` |
| `poly` 导入桩 | **289** 个 `j_*` 6 字节桩 + **3** 个 `poly:` 真实小函数；1,683 collapsed 里 `j_*` 是 **286** | 05 §2.2 / §5.1 |
| 4 个 U 候选分量的 entry 数 | **168** = `4BA6B0` 17 + `4BA890` 143 + `41389A` 5 + `513B90` 3 | 本轮 `lift_table.inc` 只读计数；目标形状只保留其中 10 个（§5.7） |

**v4 新增读数（B12 / M22 的证据）**：

| 量 | 读数 | 来源 / 口径 |
|---|---|---|
| `sub_412290` 的唯一调用点 | `0x4BB517: call sub_412290`；resume = **`0x4BB51C`**（下一条指令） | `.lst` 296801-296802（§11 命令） |
| `0x41389A` 的收尾 | `0x4138E0 mov esp,ebp / 0x4138E2 pop ebp / 0x4138E3 retn` ⇒ 弹出的是 **`sub_412290` 的返回地址 = `0x4BB51C`** | `.lst` 30818-30820；`0x41389A` 是 `sub_412290` 的 chunk（`:30821-30822`） |
| `0x513B90` chunk | `SEH_412290`：`mov edx,[esp-4+arg_4]` … `mov eax, offset stru_5447B4` / `0x513BB3 jmp ___CxxFrameHandler3` | `.lst` 391060-391075 |
| `0x4E7094` | **`___CxxFrameHandler3`**（36 B，collapsed） | `.lst` 381823 |
| `stru_5447B4` | `FuncInfo <19930522h, 4, offset stru_544794, 2, offset stru_5447D8, 0,0,0, 0>`；TryBlockMap = `<2,2,3,1,stru_544784>` + `<0,0,3,5,stru_544800>`；`Command_Exit_Exception` 的 `HandlerType.handlerAddress = loc_413551` | `node tools/disasm.mjs --at --ea 0x5447B4 --bytes 48`（§11） |
| `loc_413551` | catch funclet：`mov [ebp+var_75C],1` … `mov eax, offset loc_41389A; retn` ⇒ **`0x41389A` 是 catch 之后的续延，不是 catch funclet 本身** | `.lst` 30523-30531（M22 的修正，见 changes） |

**v5 新增读数（B13 / B14 / B15 / M31 / M33 / M38 的证据）**：

| 量 | 读数 | 来源 / 口径 |
|---|---|---|
| 每一个块出口都 flush | `emitRet` 在 `ret i32` 前 `flushRegs()`（`lift_gen_emit.cpp:4938-4939`）；`emitCall` 在宿主调用前（`:4776-4778`）；间接 `jmp` 的 `musttail` 前由块出口 `flushBlockExit(...,0xFF)` 完成（`:8627`，终止指令的 mask 在 `:2745-2746` 回 0xFF）；`emitBlock` 的块尾 `:8596` 也明说这一点 | 【实测·代码】 |
| **但块出口 flush ≠ ABI 提交** | `flushBlockExit` 的 mask **只对 `Jcc` 与“单元内 imm `jmp`”可被 `--gpr-live-flush` 收窄**（`blockExitGprMask`，`:2733-2744`）；**call / guest `ret` / 尾巴调用 / 派发 / 间接控制流 / 停机面恒 `return 0xFF`**（`:2745-2746`）；另可被 region-SSA 的 `joinExitSkipMask` 抑制（`:8621-8627`：**抑制发生在 flush 时**——`b_skip` 在 flush 之前算好、`final_mask = exit_mask & ~b_skip` 交给 `flushBlockExit`，被抑制的槽**一条 store 都不发**，v7 / minor 5）。真正的两条理由是：① `eip`（+36）根本不在 `%st`（0..35）里；② `joinExitSkipMask`（`b_on_ && join_stats_ && join_flow_`，`:2927-2930` / `:8621-8627`）能把槽从 `final_mask` 里去掉。⇒ v0b 的“8 GPR + eflags + esp + eip”必须有一条**显式提交**，不能只靠块出口（minor 2） | 【实测·代码】+【推断·语义】 |
| E5 的注册节点形状 | `sub_412290` prologue：`push ebp / mov ebp,esp / push 0FFFFFFFFh / push offset SEH_412290 / mov eax,fs:0 / push eax / sub esp,844h`（`.lst` 29162-29168）⇒ `pRN+0=Next`、`pRN+4=0x513B90`、`pRN+8=0xFFFFFFFF`（SEH state，**不是 FuncInfo**） | 【实测·语料】`node tools/disasm.mjs --at --ea 0x412290 --lines 12` |
| `%LiftEntry` 16 B 的 Win64 ABI | `clang --target=x86_64-pc-windows-msvc -O1 -S` 的调用点：`leaq 40(%rsp), %rcx` 后 `callq lookup_entry` ⇒ **隐藏 sret 指针在 RCX**；ARM64：`bl __Z12lookup_entryj` 后 `mov x0, x1` ⇒ `x0/x1`。**v9 / P1 用 `-O2` 复读，同一结论**（多一条 `movq 48(%rsp), %rax`；§11） | 【实测·编译 probe】§11 |
| `%GuestRet` 8 B | 2×i32 ⇒ ≤8 B，Win64 走 RAX；ARM64 走 w0（/x0） | 【推断·ABI】+ 上面的 probe 同法可验 |
| `0x4BB51C` | `0x4BB517: call sub_412290` 的下一条；`0x4138E3 retn` 弹出的就是它 | `.lst` 296801-296802 / 30818-30820（v4 已实测，v5 沿用） |

**结论**：`LiftFn` 的 `ea` 只服务入口 `switch`；`ret i32` 是协程 yield；35,224 个 entry 里 68.8% 是 call resume。
当前形状是“协程 + trampoline”，不是 guest 函数调用。v5 不改这个诊断，只改目标形状与 ABI。
**每个 `lift_cc_*` 都含 `%cpu` GEP**（`%st = gep %cpu, 0` + `flushTick` 的 `1664`）⇒ P6 不可能在
“函数仍收 `%cpu`”的前提下成立；v5 先把 `%cpu` 从函数签名里拿掉，再谈偏移审计。

## 3. 目标 ABI

### 3.1 `%GuestState` 的精确布局（M13 / M21，v3 保留）

**目标类型的唯一真源**（`.ll` 里只出现这一份；runtime 的 C++ 镜像逐字段 `static_assert` 对齐）：

```llvm
%GuestRegs  = type { [8 x i32], i32, i32 }                 ; +0   r[8], eflags, eip
%GuestSeg   = type { [6 x i16], i32, i32 }                 ; +40  seg[6], fs_base, gs_base
%GuestFPU   = type { [8 x double], i16, i16, i8, i16 }     ; +64  st[8], cw, sw, top, tag
%GuestXMM   = type { [8 x [2 x i64]] }                     ; +136 xmm0..7（16 B/个）
%GuestState = type { %GuestRegs, %GuestSeg, i32, %GuestFPU, %GuestXMM, i32, i32 }
;                     0..39       40..59   60(pad) 64..135   136..263   264(mxcsr) 268(pad)
; size = 272, align = 8
%GuestRet     = type { i32, i32 }                           ; size = 8,  align = 4（status, detail）
%GuestRetFull = type { %GuestState, i32, i32 }              ; size = 280, align = 8（P1 原型专用）
%LiftEntry    = type { i32, ptr }                           ; size = 16, align = 8（kind, fn）
; ⚠ Win64 的返回 ABI：16 B 聚合**不是** RAX:RDX，而是隐藏 sret 指针（RCX）；RAX:RDX 只用于 ≤8 B。
;    v4 的“Win64 也是寄存器返回”是错的（M31）；IR 内部仍自洽（同一个 clang 降成同样的 sret）。
```

**字节偏移表**（绝对偏移；`⛔` 不许在 IR 里写这些数字，见 §3.5 的访问规则）：

| off | size | 字段 | 说明 |
|---:|---:|---|---|
| 0 | 32 | `r[0..7]` | EAX ECX EDX EBX ESP EBP ESI EDI |
| 32 | 4 | `eflags` | 真位位置 |
| 36 | 4 | `eip` | 只在停机 / fault / BAIL 的诊断面有意义 |
| 40 | 12 | `seg[0..5]` | ES CS SS DS FS GS（选择子） |
| 52 | 4 | `fs_base` | guest TEB；⛔ 不是宿主 fs |
| 56 | 4 | `gs_base` | guest 值 |
| 60 | 4 | `pad0` | **占位**；值**不保证 0**（60..63 是 `X86` 的隐式 pad，被 268 B memcpy 带过来；P2a 复审 m2）⇒ ⛔ 不要断言 `pad0 == 0`；要 0 就在 `lift_proto_begin` 里显式写 0 |
| 64 | 64 | `st[0..7]` | **8 B `double` 槽**（M20，见 §3.5） |
| 128 | 2 | `cw` | x87 控制字 |
| 130 | 2 | `sw` | x87 状态字 |
| 132 | 1 | `top` | 0..7 |
| 133 | 1 | `pad1` | 结构体内部 pad（`i8` 后接 `i16`） |
| 134 | 2 | `tag` | tag word |
| 136 | 128 | `xmm[0..7]` | 每个 `[2 x i64]`，小端低 lane 在前 |
| 264 | 4 | `mxcsr` | 只建模 IE 位（现状） |
| 268 | 4 | `pad2` | **占位**；不在 268 B 同步区间内、不参与语义，值**不保证 0**（⛔ 不要断言 `pad2 == 0`） |

**P1 的布局读数（2026-12-13，两 target；`-fsyntax-only` / `-emit-llvm` / `-fdump-record-layouts-complete`；证据 `.tmp/radical-aot/p1-layout-probe.md`）**：

| 量 | 期望 | win32 x64 | arm64 | 一致 |
|---|---:|---:|---:|:--:|
| `sizeof(%GuestState)` / `alignof` | 272 / 8 | **272 / 8** | **272 / 8** | ✅ |
| `sizeof(%GuestRegs / %GuestSeg / %GuestFPU / %GuestXMM)` | 40 / 20 / 72 / 128 | 同 | 同 | ✅ |
| `sizeof(%GuestRetFull)` / `alignof` | 280 / 8 | **280 / 8** | **280 / 8** | ✅ |
| `sizeof(%LiftEntry)` / `alignof` | 16 / 8 | **16 / 8** | **16 / 8** | ✅ |
| `offsetof(s / f / x / mxcsr / pad2)` | 40 / 64 / 136 / 264 / 268 | 同 | 同 | ✅ |

- 两个 target 的整张读数表**逐项相同**（含 `GuestFPU` 内部 `cw@128 / sw@130 / top@132 / tag@134`）；
  `GuestRetFull.status@272` / `detail@276`；`LiftEntry.fn@8`。⇒ §3.1 的“布局只由 4/8/2 align 决定、
  无隐式 padding 依赖 datalayout”成立（唯一的隐式 pad 是 `GuestFPU` 内 `top` 后的 1 B，即 `pad1@133`）。
- **负对照不是空转**：`-DPROBE_MUTATE_SIZE`（末尾多 1 B）与 `-DPROBE_MUTATE_OFFSET`（`pad0` 后插 4 B）
  在两 target 上**都 exit 1**，并点名 `sizeof(GuestState)` / `f@64` / `x@136` / `mxcsr@264` / `pad2@268` /
  `GuestRetFull.status@272` 等具体断言。
- 产品里的第二层断言**在 P1 时还不存在**（`rg 'GuestState|GuestRetFull|LiftEntry' apps/emulator-lift/src` = 0）
  ⇒ P1 实现时必须把 `.tmp/radical-aot/p1-abi/x86-offsets.cpp` 的断言搬进 `aot/guest_state.h` /
  `lift_abi.cpp`（构建期硬红，R17）。**v11 / P2a 已落下原型版**：`src/aot/guest_state.h`（第一层：
  `GuestState` 272/8、`GuestFPU` 相对 68/69/70、`GuestRet` 8、`LiftEntry` 16/8、`kSyncBytes = 268`）
  + `lift_abi.cpp` 的第二层（`offsetof(X86, r/eflags/eip/.../shim==272)`、`sizeof(X86)==1784+kStringAbiSkew`、
  `running/insns/stop_why > 268`）；P2b 把这两层从 `lift::proto` **搬进正式命名空间**（`lift::GuestState` /
  `HostCtx`），断言本体不改。
- **为什么是 272 而不是 304**：v2 的 `%GuestFPU` 用 `[8 x i128]`（XMM）+ 多个裸 `i16`，在
  `i128:128` 的假设下推出 292→304（按 align 16 上取整）。v5 **不用 `i128`**、XMM 用 `[2 x i64]`、
  pad 显式写出 ⇒ 布局只由 `i32/i64/double/i16` 的 align（4/8/8/2，x86-64 与 ARM64 相同）决定。
  没有任何隐式 padding 依赖 datalayout。
- **字段偏移与当前 `X86` 的 guest 前缀一致**（`x86.h:177-201` + `x87_layout.h:29-57`）：
  `r@0 / eflags@32 / eip@36 / seg@40 / fs_base@52 / gs_base@56 / fpu(regs@64, cw@128, sw@130,
  top@132, tag@134) / xmm@136 / mxcsr@264`；**60..63 是两侧的 pad（不读）**，268..271 是
  `%GuestState` 的 pad2（`X86` 的 268..271 是 `ShimState` 之前的对齐 pad）。三个 pad 名字在 §11 的
  C probe 里**同名**（`pad0`@60 / `pad1`@133 / `pad2`@268；v8 统一，⛔ 不要再用 `pad1` 指 268）。
  **v9 / m2 + v10 / M1**：P1 实跑件 `p1-layout-probe.c` 把 133 当**隐式** pad（只在 `tag` 的注释写 `implicit pad1 at +69`，
  没有 `pad1` 成员），与 §11 的**显式** `pad1` 字段**布局等价**（都是 `i8`→`i16` 的 1 B）；§11 补了
  `pad1` / `tag` / `pad2` 三条直接断言，⛔ 不要因为实跑件没写 `pad1` 就把 §11 的断言删掉。
  **参照系（v10 / M1 写死）**：`offsetof(struct GuestFPU, …)` 是 **GuestFPU 内部相对偏移**
  （`top` 68 / `pad1` 69 / `tag` 70）；`GuestState` 的**绝对**位置 = `offsetof(GuestState, f)`（= 64）+
  相对偏移（132 / 133 / 134）。⛔ 不要把 `%GuestState` 的字节表直接抄进 `offsetof(GuestFPU, …)`
  （v9 的 §11 就是这么写的 ⇒ 两个 target 都 `_Static_assert` 红；v10 已实测修正，见 §11）。
  这是选定的固定布局，
  **不依赖**宿主；它让 adapter 的 `%GuestState ↔ X86` 转换在 0..267 是**一次 268 B memcpy**
  （`static_assert` 钉住字段偏移；pad 字节不参与语义），`X86` 的 268 之后（`insns` / 运行标志 /
  服务指针）永远不进 `%GuestState`。
- **v9 / P1 的第二层实测（0..267 逐字段全等；host-only 从 272 起）**：
  - **逐字段全等**（`-fdump-record-layouts-complete`）：`%GuestState.r` ↔ `X86.r[8]`（40 B）、
    `eflags@32`、`eip@36`、`s` ↔ `seg[6]@40` + `fs_base@52` + `gs_base@56`、`pad0@60`（`X86` 无字段，
    隐式 pad）、`f` ↔ `X87State fpu@64..135`、`x` ↔ `xmm[8][4]@136..263`、`mxcsr@264`、`pad2@268`
    （`X86` 无字段，隐式 pad）⇒ **0..267 没有一个字节需要逐字段搬运之外的转换**。
  - **host-only 从 272 起**：`X86.shim` @**272**（`ShimState`，208 B）→ 服务指针 480..615 →
    `guest_thread_is_main@616` → 诊断环 620..1655 → `running@1656` → `insns@1664` → `stop_*` →
    `audio_feeder@1696` → `rep_bulk_*` → `host_call_depth` → `atomic_stop_*`；**`sizeof(X86) = 1784 /
    align 8`**（win32，32 B `std::string`）；host-only 区 = **272..1783**。
    【推断】mac（libc++，24 B `std::string`）⇒ `kStringAbiSkew = -8`：`running@1648`、`insns@1656`、
    `audio_feeder@1688`、**`sizeof(X86) = 1776`**（**P1 只实测 win32**：`running@1656` / `insns@1664` /
    `audio_feeder@1696` / 1784；mac 这组是按 `x87_layout.h:78` 的 skew **推**的，没有 mac 实测）
    ⇒ 构建期断言必须写 `1784 + kStringAbiSkew`，⛔ 不要写死 1784。
  - **x87 不是差集**：`X87State` 在 `X86` 里位于 **64..135**，正好是 `%GuestState.f`（`st[8]@64..127`、
    `cw@128`、`sw@130`、`top@132`、`tag@134`）；真正在 `%GuestState` 之外的只有 **272..** 的 host-only 区。
  - **负对照**：`/DP1_MUTATE_SHIFT`（`f` 前插 4 B）⇒ **exit 1 / 7 条红**（`f@64`、`x@136`、`mxcsr@264`、
    `pad2@268`、`pad2+4==shim` 等）⇒ 断言对真实布局敏感。
- `align 8` 不是“约等于”：`%GuestState` 的最大字段 align 是 8（`double` / `[2 x i64]`），
  size 272 是 8 的倍数。canonical / 测试的 `%GuestState*` 都要求 8 对齐（LLVM 类型自身保证；不需要 16）。
- **P1 的布局门**（M21 / minor 2）：两层断言，缺一不可：
  1. **独立 C 镜像**：`sizeof(GuestState)==272` 且每个字段 offset 与上表一致；用两条 `clang --target=` 编译
     （win32 / mac）都必须绿（§11 的 probe；**v10 / M1 已实跑**：修正版两 target **exit 0**，
     旧写法 `-DPROBE_LEGACY` 两 target **exit 1**，见 §11 的 v10 命令）。
  2. **对 `X86` 的 `offsetof`**（v3 缺这一层；v9 / P1 给出精确清单）：在 `lift_abi.cpp`（或新的
     `aot/guest_state.h`）里用 `x87_layout.h` 的同一组常量加
     `static_assert(offsetof(X86, r)==0)` / `eflags==32` / `eip==36` / `seg==40` / `fs_base==52` /
     `gs_base==56` / `fpu==64` / `xmm==136` / `mxcsr==264`，以及
     `offsetof(X86, mxcsr)+4 == 268`（268 之前**没有未归类字节**）、
     **`offsetof(X86, shim) == 272`**（host-only 起点；268..271 是 4 B 隐式 pad，与 `%GuestState.pad2` 同位置）、
     **`sizeof(X86) == 1784 + kStringAbiSkew`**（win32 = 1784【实测·P1】；mac libc++ = 1776【推断】，
     由 `kStringAbiSkew = -8` 推得，P1 只实测 win32；⛔ 不要写死 1784 跨平台——
     它依赖 `sizeof(std::string)`）、`offsetof(X86, running/insns/stop_why) > 268`（host-only），
     `sizeof(lift::GuestState)==272` / `alignof==8` / `sizeof(lift::GuestRet)==8` /
     `sizeof(lift::GuestRetFull)==280`（P1 原型）/ `sizeof(lift::LiftEntry)==16 && alignof(lift::LiftEntry)==8`。
     **x87 的 64..135 属于 `%GuestState.f`**（整段 `X87State`），⛔ 不要把 x87 当 host-only 差集。
     ⛔ 这组断言是**构建期硬红**，不是运行期检查（R17）。
- **两条边界断言不混（v9 / P1）**：`offsetof(X86, shim) == 272` 钉的是 **guest 前缀 ↔ host-only** 的边界；
  `static_assert(offsetof(HostCtx, state) == kHostCtxStateOff)`（=0）钉的是 **canonical ↔ HostCtx** 的边界
  （§3.7 的注 / §4.3）。两条都在**构建期**红；⛔ 不要用 `sizeof(X86)` 的绝对值代替第一条。
- **`%GuestRet` 的 8 B**：`{i32 status, i32 detail}`，按寄存器返回（Win64 返回 RAX；ARM64 返回 w0/w1 或 x0）。
  **P1 负对照已实测**：8 B 聚合**不是** sret（Win64 `jmp` 尾调用 / ARM64 `bl; ret`）。
  v3 的 `%GuestRetFull`（280 B）**只保留为 P1 原型**（量 sret 成本），**P2b** 起生产 ABI 不再有 280 B 返回。

### 3.2 D-ABI / U-ABI 签名（B9 / B11）

```llvm
; ---- v1 specialized body（P2b 起的主路径；直接 D→D call/return）----
;   %g_F_in / %g_F_out = 该函数的 live-in / live-out 标量结构（发射器的 SSA liveness 决定；
;   status/detail 是 %g_F_out 的前两个字段）。字段是**函数私有**的，不跨函数承诺。
%g_F_out @g_<F>_s(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea, %g_F_in %ins)

; ---- generic thunk（v0b 形状；P2b 起**只**用于表项 / 间接 / host 边界 / U-D 桥 / BAIL / fallback）----
%GuestRet @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea)

; ---- P1 原型（只为量 280 B sret；P2b 删除）----
%GuestRetFull @g_<F>_v0(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea)

; ---- U-ABI：SEH 冷路径 / host hook（目标形状 4 个函数 / 10 个 entry）----
i32 @u_<F>(ptr nonnull %state, ptr nonnull %mem, i32 %ea)

; ---- 表项 ----
%LiftEntry @lookup_entry(i32 %ea)          ; kind: 0 = D-ABI, 1 = U-ABI, 0xFFFFFFFF = miss
; ⚠ 机器 ABI（P1 实测）：Win64 = 隐藏 sret 指针在 RCX（`leaq 40(%rsp), %rcx`），**不是 RAX:RDX**；
;   ARM64 = x0/x1。IR 写法不变（隐藏缓冲由 LLVM 在调用点物化）；见 §3.7 / §11。
```

- **两形的关系（v11 / #64）**：**直接 call site 且 callee 已知 ⇒ specialized body**（caller 把 callee 的 live-in
  从 SSA 值直接摆成参数，返回拿 live-out；**不写 canonical**）；**其它所有入口 ⇒ generic thunk**（表项 / 间接 /
  host 边界 / U-D 桥 / BAIL / fallback；thunk 自己按 v0b 做 canonical 装载 / 写回）。这与 v10 §3.6 的 v1 形状
  **逐字相同**，v11 只把它的**引入阶段**从 P3.5 移到 P2b；⛔ 不是一次 ABI 重开。
- **v1 的 `%st` 面**：specialized body 的 live-in/out **不是** `%st`（它是函数私有的 SSA 结构）；`%st` 只在
  shim / SEH / 可观察指令 / **未翻译 fallback**（用户裁决 #6）。generic thunk 仍按 v0b 落 `%st`：其中
  **fallback** 是 #6 原文；表项 / 间接 guest call / host 边界 / U-D 桥 / 1,446 个非结构化 callee 的直接调用
  是 **#64 裁决接受的例外**（不是 #6 原文，见 §0 / §3.6）。**BAIL 是非正常返回，不进这张表**：它的 thunk `%st`
  归 §3.6 / A1（记“通用 thunk 实际值”、P2b 单列 `bail`；v13 / m5）。
- **generic thunk 没有整块状态参数**（`⛔` 不是 `ptr byval(%GuestState)`、也 `⛔` 不是 `ptr %in/%out`）；
  **v1 specialized 有函数私有的 live-in/out 聚合**（值语义、≤ live 集合；canonical 仍是边界真源）。
  题面 `%host` 不透明、非空；`%mem` 是
  guest 基址、非空、共享不拷贝；`%ret_ea` 是期望的返回令牌（`0` = 没有宿主 caller：SEH 续延 / 迁移期 hook）。
  状态的真源是 canonical `&HostCtx.state`（`@guest_state(%host)`）；**v0b thunk** 在入口读、出口写；
  **v1 specialized** 从 live-in 参数读、用 live-out 返回（**只在边界**按 §3.8 提交 canonical）。
  **v0b 的 generic thunk** 返回 `%GuestRet`（8 B）；**v1 的 specialized body** 返回 `%g_F_out`（live-out + status）。
  **这条签名与 v3 的差别**：删掉 `ptr byval(%GuestState) %in`、把 280 B 返回降成 8 B；
  改动理由 = B11 的“唯一真源”要求 + `%in` 在 D→D 路径上本来没有消费者（v3 §4.4 的 callee 取
  `@guest_state(%host)`，根本不读 `%in`）。
  **v5 的硬约束（B13）**：D callee 的**第一条 guest 语义动作**必须来自**本次调用**的输入，⛔ **不得**沿用
  caller 的 SSA 缓存、⛔ 不得把“块入口提交”当入口值：**v0b thunk** 从 canonical 重新装载它要用的寄存器
  （8 GPR + eflags）；**v1 specialized** 从 **live-in 参数**取（不是 canonical 的整块 load）；
  IR 形状 gate 见 §8.2（v0b thunk 入口的第一条 `%st` 访问是 load；v1 specialized 没有 `%st` 入口访问）。
  **`@guest_state` 不是 runtime 调用**：v5 把它降成发射器内联的 `getelementptr i8, ptr %host, i64 kHostCtxStateOff`
  （`kHostCtxStateOff = 0`，见 §3.7 / §4.3）；**v11 / P2b 改成 typed GEP**
  `getelementptr %GuestState, ptr %host, i64 0, i32 <field path>`（见 §3.7 / #67），⛔ 不再出现 `%state` 的
  字节常量；它不产生符号、不依赖 LTO 能看见 `HostCtx`（M32）。
  下文出现的 `@guest_state(%host)` 都是**这条内联 GEP 的简写**，不是函数符号。
- **U-ABI**：`%state` 指向 canonical `%GuestState`（`&HostCtx.state`），caller-owned、可原地改、8 对齐、非空；
  `%ea` 是本函数的入口 EA（switch 选择器）。**没有 `%host`、没有 `%cpu`、没有 `%st` 参数**。
  U-ABI 函数需要宿主时只经 `@u_host(%state)`（§4.3）。
- **`%cpu` 不在任何 lifted 签名里**：生成物里 `%cpu` 这个名字应为 0 次（§8.2 gate）。
- **粒度 = guest function**：`%GuestState` 让一个函数一个入口；不再有 `%ea` 入口 switch（D-ABI）。
  U-ABI 的 `%ea` switch 只保留给 SEH 分量的 3/5 个外部 entry 与 2 个 hook。
- **`%host` 不得 `getelementptr` 宿主字段**：`%host` 只转交 helper；IR 不知道 `X86` 的布局。
- **调用点按 kind 调用**：`lookup_entry` 返回 `%LiftEntry`；IR 只允许在 `@lift_enter` / `@lift_dyn` /
  `@lift_dyn_u` 三个**生成的 IR adapter** 里 `switch kind`（§3.7 / §4.2），⛔ 不在每个间接站点内联两套签名。
  **唯一站点级特例（v6 / M40，写死）**：间接 `jmp` 站点（尾位置，§4.2）可以内联 `lookup_entry` +
  `switch i32 %kind`，但**只许两臂**——kind 0 = `musttail call` + `ret`（签名与 caller 相同）；
  kind 1 = `@call_u` + `@u_to_d` + `ret`；miss = `@entry_miss`。⛔ 不加第三臂、⛔ 不复制第二份
  D/U 签名（它复用 §3.7 的 helper，不新定义 ABI）。
  另有 `@lift_shim_post`（shim helper 返回值的五分类 adapter，§3.7）：它**不** `switch kind`，只按
  `%next` 的语义分派；它调用 `@lift_dyn` 而不是自己复制一份。
- **P1 的 v0 原型**：`%GuestRetFull` 只为量“280 B sret vs 8 B”的差；它**不**是可供 P2b 之后使用的 ABI。
  **P1 读数已给出结论：v0 否决（§3.6）**；原型只用 `-c` / `-S` 两 target 量，不构建产品、不跑游戏。

### 3.3 status / detail 闭集合（M16 / M24）

```text
status = 0                 OK（canonical 已是返回状态；detail = 0）
status = 1                 STOP（host 已置停 / stop_why 已写；detail = stop 站点 EA；未知时为 0）
status = 2                 （已退役：v3 的 CALLBACK）出现即响亮停（宿主自身 bug）
status = 3                 SEH-PENDING（中间值：`@guest_exception` / `@u_to_d` 写；**接收者必须立即 @seh_pump**，
                            ⛔ 不得沿返回链上抛；detail = fault 站点 EA（`kLiftSeh` 时为 0，fault EA 在 state 里））
status = 0x8000_0000 | EA  BAIL（guest ret 的目标不是 %ret_ea；EA = 实际目标；detail = 0）
status = 0x4000_0000       HANDOFF（**不是帧返回**：本帧放弃，`detail` = 下一个 EA；调用点 / 宿主必须从
                           detail 继续；⛔ 已执行的 EA 不重跑）。★ 2026-12-14 补齐：这条**代码里一直在用**
                           （`emitProtoHandoff` 的出口、`@lift_shim_post` 的 ④），旧闭集合漏了它。
                           与 BAIL 的区别：BAIL = "按 guest 的 `ret` 目标上抛"；HANDOFF = "主动把控制交出去，
                           本帧不再恢复"。detail 字段承载 EA（⛔ 不是把 EA OR 进 status）。
其它值                      响亮停（宿主自身 bug）
```

- **BAIL 是唯一允许把“动态 guest EA”当入口的慢路径**：调用者先做 `EA == 本站 %ret_ea` 的**一次**比较
  （相等 ⇒ 本地续接，§4.4）；否则 `ret` 上抛。宿主持到 BAIL 时，可以立即 `lookup_entry(target)` 做**一次**
  显式派发，也可以原样上抛；**不把 target 当 resume 插回本地 CFG**；miss ⇒ 响亮停。
- **status 3 不再“交给 seh.cpp”**：v3 的“SEH（异常已交给 seh.cpp；状态有效）”是**半成品**——
  `seh.cpp` 拿到异常后仍需要一个还在的宿主帧来跑 handler/catch。v4 把它改成“**必须就地泵**”，
  泵完只剩 status 0 / BAIL / 1（§4.4 / §6.1）。⇒ **status 3 是中间值，不是返回合同**。
- **status 2 退役**（M24）：v3 的 CALLBACK 是“shim take_control / guest 回调；detail = 下一个 guest EA”，
  由宿主循环调度。v4 把 take_control 的两条出路（SEH / 回调）都在**调用点**同步泵掉（§4.4 / §4.6），
  宿主已没有“下一个 guest EA”要调度 ⇒ 任何产生 2 的路径都是 bug。
- **`status != 0` 时状态有效**：canonical 一定是最终状态；调用者不得读调用前的本地缓存。
- **U-ABI 的返回值**（i32）是一个小闭集合：**raw EA**（`< 0xFFFF0000`）· `kLiftSeh = 0xFFFFFFFD` ·
  `kLiftHalt = 0xFFFFFFFE`；`kLiftBail` **退役**（BAIL 由“raw EA != `%ret_ea`”隐含，§4.3）；
  `[0xFFFF0000, 0xFFFFFFFF)` 里的其它值 ⇒ 响亮停。`kSehDispatchEa` / `kSehHandlerReturnEa`（`0x7FFEF0xx`）
  落在 raw EA 区，按 raw EA 处理（宿主先泵、不进表，§4.5）。

### 3.4 guest ABI 约定表（v2/v3 保留 + v4 的 ESP 修正）

| 约定 | 参数 | `this` | 清栈 | 返回值 | callee-saved | 备注 |
|---|---|---|---|---|---|---|
| **cdecl** | 右到左压 guest 栈 | — | **caller** 在返回点后 `add esp, argc*4` | EAX（整数/指针）、EDX:EAX（`__int64`）、ST0（float/double/long double）、XMM0（`__m128`） | EBX / ESI / EDI / EBP | varargs 也是 cdecl；`ret` 的 imm16 = 0 |
| **stdcall** | 右到左压栈 | — | **callee** `ret imm16` | 同上 | 同上 | Win32 API 常见；`imm16 = argc*4` |
| **thiscall** | 右到左压栈 | **ECX** | **callee** `ret imm16` | 同上 | 同上 | MSVC C++ 成员；语料 2,910 处 `ecx=this` |
| **fastcall** | 前两个进 ECX / EDX，其余压栈 | — | **callee** `ret imm16` | 同上 | 同上 | 语料站点未单独统计；P2b 若统计为 0 则标“未用” |
| **varargs** | cdecl；所有参数按栈传递（float 提升为 double） | — | caller | 同上 | 同上 | **x86-32 不用 AL**（AL = XMM 计数是 x64 约定） |
| **`__int64` 返回** | — | — | — | **EDX:EAX** | — | 已取证：`.lst` `sub_4EE040` 返回 `unsigned __int64` |
| **`__m128` 返回** | — | — | — | **XMM0** | — | v0/v0b 全量带 XMM；v1 只在 live-out 证明后才省 |
| **float / double 返回** | — | — | — | **ST0**（x87）或 XMM0（SSE 路径） | — | v0/v0b 两个都带；不按“只 eax”收窄 |
| **大结构返回（sret）** | caller 传隐藏指针 | — | — | callee 把该指针放 EAX | — | 在 lifted 代码里建模成**显式指针参数**，不依赖宿主 sret |
| **`ret imm16`** | — | — | **callee**：`esp += 4 + imm16` | — | — | 顺序固定：先弹返回地址（+4），再加 imm16 |
| **`ret`（无 imm）** | — | — | `esp += 4` | — | — | cdecl 的 `add esp,N` 是返回点后的普通 guest 指令，**不**由 callee 做 |
| **EFLAGS** | — | — | — | 按 callee 实际留下的值 | — | guest ABI 不保证 flags 跨调用；DF 必须在调用边界为 0 |

**ESP 的 pre/post 语义（v3 保留 + v4 修正 BAIL）**：

- **call site 提交**：caller 把 `%resume` 写到 `[mem + (esp-4)]`（guest 可见的返回地址），`esp -= 4`，
  然后把 **call-site 的** esp（指向返回地址）提交到 canonical（§3.8）。
- `%GuestState.esp`（callee 入口）= **caller 已压完参数和返回地址之后**的 ESP，**指向返回地址**。
- 正常返回：`%GuestState.esp` = **弹出返回地址并加上 `imm16` 之后**的值（callee cleanup 已做）；
  cdecl 的 caller 再执行自己的 `add esp,N`。
- **BAIL（v4 修正）**：`%GuestState.esp` = **弹出返回地址并加上 `imm16` 之后**的 ESP（与正常 `ret` 相同）。
  目标 EA 在 `status` 的 `0x8000_0000|EA` 里，**⛔ 不再从 `[mem+esp]` 重读**——v3 的
  “BAIL 的 esp 仍是 ret 站点 esp / `bail_target=[mem+esp]`”会把 `[esp]` 读成返回地址的**下一个字**
  （`ret` 已经弹过），是错的。这条修正对 B12 的 catch 续延是**必需**的：`0x41389A` 的 `retn` 之后
  栈必须已经是“`sub_412290` 已返回”的形状，`0x4BB51C` 才能继续跑（§6.6）。

### 3.5 x87 / SSE / FS / GS：target-independent 表示与 helper ABI（M14 / M20 / minor 6）

**访问规则（写死，P6 按它审计）**：

1. `%GuestState` 内的字段访问**只许**用**类型化 GEP**（`getelementptr %GuestState, ptr %state, i32 0, i32 <field>, ...`）
   或 §3.5 的 helper。⛔ 不许 `getelementptr i8, ptr %state, i64 <常量>`（那会把布局常量写回 IR）。
2. `%host` 只给计数 / 闸门 / 停机 / SEH / shim；⛔ 不用来读 guest 状态。
3. helper 内部可用宿主类型（C++ `GuestState` 镜像、`double`、`memcpy`），但 **IR ABI 固定**；
   helper 必须能被 LTO 内联（它们与 `lift_tick` 同一条路径：`.ll` 里是调用，机器码里没有调用）。

**helper ABI（IR 侧唯一的 x87/seg/xmm 出口）**：

```llvm
double @x87_load(ptr %state, i32 %idx)              ; ST(idx)（按 top 折算后）
void   @x87_store(ptr %state, i32 %idx, double %v)
i32    @x87_word_get(ptr %state, i32 %which)        ; 0=cw 1=sw 2=top 3=tag（与 §3.1 的偏移同序）
void   @x87_word_set(ptr %state, i32 %which, i32 %v)
double @x87_arith(ptr %state, i32 %op, double %a, double %b)   ; op 是闭集合；⛔ 不传宿主枚举的裸值
i64    @xmm_get(ptr %state, i32 %idx, i32 %half)    ; half: 0=低 64 位 1=高 64 位
void   @xmm_set(ptr %state, i32 %idx, i32 %half, i64 %v)
i32    @seg_read(ptr %state, i32 %which)            ; 0..5 选择子
void   @seg_write(ptr %state, i32 %which, i32 %v)
i32    @seg_base(ptr %state, i32 %which)            ; 0=fs 1=gs
i32    @lift_x87_sem(ptr %host, ptr %state, ptr %mem, i32 %op)  ; 超越函数 / fprem / fscale / fxtract / fxam；返回 0=ok 1=stop
```

- **能内联的就内联**：简单的槽 / 字读写可以发射成等价的类型化 GEP（IR 里没有字节常量，
  由 LLVM 从类型算偏移）；**必须走 helper 的是**：超越函数族、`fprem/fscale/fxtract/fxam`、
  10 B 扩展精度内存格式的加宽/收窄、环境区保存/恢复、以及任何需要宿主语义的 x87 操作。
  两种写法都满足“IR 与后端无关”；helper 是硬缺口的安全出口。
- **LTO 约束也覆盖新 helper（minor 6）**：v3 只点名 `@lift_tick` / `@guest_atomic_gate`。v5 要求
  `@x87_*` / `@xmm_*` / `@seg_*` 的实现**与 `lift_tick` 同一个 TU**（`lift_abi.cpp`，恒编 bitcode +
  win32 `/Ob2`），否则“简单槽读写”会退化成真调用（x87 访问 **206,688** 次，量级不可接受）。
  ⛔ 退路不是“把 helper 挪进 `shims/*.cpp`”（那要 `LIFT_AOT_LTO_RUNTIME=ON`）；是**把简单槽改成类型化 GEP**。
- **10 B 扩展精度只在 guest 内存里**（M20）：`%GuestFPU.st` 是 **8 B `double` 槽**；
  `fnstenv` / `fnsave` 的 10 B 槽由 `doubleToM80` 从 double **加宽**写出，`fldenv` / `frstor`
  由 `m80ToDouble` **收窄**读回（**`lift_gen_emit.cpp:7953-7988`** 的 `emitX87SaveEnv` /
  **`:7991-8020`** 的 `emitX87RestoreEnv`；`src/aot/fpu_bridge.h:57-60` 明确“加宽无损、收窄就是 double 的舍入”）。
  ⇒ **不需要**把 `%GuestState` 的 ST 槽改成 10 B；guest 可见的 80-bit 编码已经存在，只是寄存器精度仍是 double。
- **显式偏差（AGENTS §12.6，不是新裁决）**：尾数 80→53 位、PC 字段无效、PE 恒 0、超越函数用宿主 libm
  （`src/aot/fpu_bridge.h:9-33`）。v5 **不改变**这个偏差；如果哪天要 80-bit 算术，那是**新的精度裁决 + ABI 修订**
  （`%GuestFPU.st` 10 B ×8 ⇒ `%GuestState` 尺寸变化，`x87_load/store/arith` 的 ABI 也要换），
  ⛔ 不能把它当实现细节混进 v4。
- **FS/GS 不碰宿主 `%fs` / `%gs`**：guest `fs:[x]` = `%mem + %GuestState.fs_base + x`；
  `fs_base/gs_base` 是 guest 值（`x86.cpp` 的 `eaOf` 同口径）。
- **`kStringAbiSkew` 不得出现在生成物里**：`sizeof(std::string)` 是宿主 ABI 细节；它只能出现在
  helper 的 C++ 实现里。`kGuestThreadIsMain` / `kAudioFeeder` / `kInsns` 三个偏移**只**在
  `@guest_atomic_gate` / `@lift_tick` 的实现里；`.ll` 里出现即 P6 红。

### 3.6 状态搬运的测量、v0/v0b 与 v1（M13 / M25 / minor 4 / minor 13）

**v9 的搬运账（P1 实测；1.36 store/call 基线 = 22,862 store / 16,822 host call，`04 §4.3:339-349` + `07:170`）**：

- **P1 的读数（两个 target、`-c -O2`；单位 = 4 B 字 store；证据 `p1-report.md` §1）**：

| 形状 | caller | callee | store / call | vs 1.36 |
|---|---|---|---:|---:|
| byval 入向（v3 的 `ptr byval(%GuestState) %in`） | 1× 272 B 拷贝（`rep movsq` ×34，68 字 load + 68 字 store） | 0（写回被 **DSE**） | **68 字** | **50.0×** |
| **v0**（byval 进 + 280 B sret 出） | 272 B 拷贝 + 结果读回 | 12 store / 48 B（10 GPR + status/detail） | **80 字** | **58.8×** |
| **v0b**（canonical + 8 B 返回） | **0**（尾调用 `jmp`） | 10 load + 10 store / 40 B | **10 字** | **7.4×** |
| v0b 完整账（caller 提交 + callee 出入口 + caller 重装） | 10 store + 10 load | 10 load + 10 store | **20 字** | **14.7×** |

**P2a 的读数（v11 / #63；单 `define` 原型，win32 / x64 / RelWithDebInfo / 真实 LTO 构建物；证据 `p2a-report.md` §5）**：

| 视图 | 读数 | 分母 | 说明 |
|---|---|---:|---|
| **IR**（`@g_42C74E`） | 9 entry load + **10 exit store**（8 GPR + eflags + eip） | guest call（1.36 store/call） | **10 / 1.36 = 7.4×** —— `st_abi` 口径的**字段计数** |
| **native wrapper**（`llvm-objdump`，**176 B map 口径 / 164 B 有效指令**） | **2 × `memcpy(268)` = 536 B 拷贝 / 1,072 B 流量 per dispatch** | host dispatch | memcpy 写 = **134 字**（2×67）+ **3 个显式字段 store**（ESP / ESI / eip）= **137 字**；137 / 1.36 ≈ **100.7×** —— `host_bytes` 口径的 **store-等价**读数 |

- **⛔ 7.4× 与 100.7× 不能相加**：IR 的 10 个字段 store 在 native **被整块 `memcpy` 吸收**（显式字段 store 只剩
  ESP / ESI / eip 三个，其余 **6 个 GPR + eflags** 不需要逐字段 store，由整块拷贝携带）⇒ 它们是**同一处边界的两种视图**，不是两笔成本；
  7.4× + 100.7× 是重复计数。
- **⛔ 分母不同**：7.4× 的分子是 **`st_abi_store`（字段 store 次数）**，分母是 **guest call**；1,072 B 是
  **`host_bytes`（字节 / 流量）**，分母是 **host dispatch**。⛔ 不要把 1,072 B 并进 `st_abi`，也⛔ 不要用
  100.7× 去替代 `st_abi` 的 gate（它只是“与本文件 1.36 基线对齐”的对照读数，不是新的规范分母）。
- **P2a 的墙钟不可分辨**：OFF 中位 **13,860 ms** vs ON **13,738 ms**（−0.88%），但 run 间 spread **1.1–1.3%**、
  帧数不同；该 EA 只占 dispatch 时间 **2.4%**，2×5 ns × 171k ≈ **1.7 ms ≈ 0.012%** ⇒ 本机（<5% 分辨率，
  §12.6）**测不到**；⛔ 不把 −0.88% 当收益。**静态体积**：`__text` 15,311,542 → 15,311,654 B = **+112 B**。

- **v0 否决，理由有两层（不是“更贵”而已）**：
  1. **成本**：byval 入向单独就是 50.0×；v0 全量（272 B 进 + 48 B 出）= 80 字 = **58.8×**。
     ⚠ 58.8× 是 **floor**：P1 的 probe 只让 caller 消费 status/detail ⇒ 280 B 返回载荷的其余写回被 **DSE**；
     真实调用点要读整个 `%GuestState` 时，sret 侧单独就是 280 B = **70 字 store（51.5×）**。
     v8 的“纯 sret、无 byval”形态（§3.2 的 `%GuestRetFull`）在 P1 的 probe 里没有单独量，
     它的出向 ≥70 字 ⇒ 也 >1.5×（P1 §7“没做 3”）。
  2. **结构（更强）**：byval 的写回在 `-O2` 下**全部被 DSE**（`byval_callee` 10 条写回 → `store=0`；
     `byval_in_callee` 9 条 → 0）——byval 的副本对 caller **不可见** ⇒ **byval 不能承载“状态出”**。
     v0 只能再加 280 B sret（第二个拷贝），或把 canonical 指针也传进去（**那就是 v0b**）。
     这条是**结构性**的，不是调参能绕开的。
- **v0b 确认**：callee 10 字 store = **7.4×**；按完整账（caller 提交 10 + callee 入口 10 load +
  callee 出口 10 store + caller 重装 10）⇒ 20 字 store = **14.7×**（v8 写的“15–40×”同向，实测偏低端）。
  caller 本身 **0 store**（尾调用 / 只传指针）——这是 v0b 相对 v0 的关键：状态只经 canonical 走一次。
  **两 target 同向**：arm64 的 byval 拷贝是一条 `bl _memcpy(272)`（指令数少，但搬运字节数相同）⇒
  判据按“每 call 搬多少字节”，不按“几条指令”。
- **1.5× 阈值结构性不可达（写死，v9 的裁决依据）**：1.5× = **2.04 store/call**。**任何**在边界物化
  10 个 GPR 的 ABI 都 ≥10 store/call（= **7.4×**）⇒ 阈值不是“v0 还有机会”，而是**数学上不可达**。
  ⇒ P1 的判据形式保留（“若 ≤1.5× 才留 v0”），但**结论是 v0 否决、v0b 确认**；
  ⛔ 不要把它写成“v0 还是 v0b”的二选一（与 minor 13 同向，v9 用实测数字钉死）。
- **v1 是唯一兑现 #6 的路径（v11 起在 P2b 引入）**：v0b 仍然落 `%st`（callee 出入口经 canonical）；只有 v1 的
  specialized body（直接 call site 用 live-in/out 参数）能把热路径 `%st` ABI store/load 降到 **0**。
  ⇒ **v11 的排期（#64）**：**P2b 的目标就是 v1 live-out**；v0b 只保留为 **BAIL / fallback 的 generic thunk**
  （表项 / 间接 / host 边界 / U-D 桥 / BAIL / fallback）；**P2a = 单 `define` scaffold**（已跑，验证隔离与
  出入口形状，见 §7），**P2b = v1 specialized body + live-in/out + 全量 host call/ret**。P3.5 不再引入 v1，
  只做**收口 / 全量 gate**（下面 gate 段拆成 P2b / P3.5 两档）。
- **v0b 的定位（v11 改：generic thunk / BAIL / fallback，不再是 P2b 的主 ABI）**：

```llvm
%GuestRet = type { i32, i32 }                       ; status, detail；8 B，寄存器返回
%GuestRet @g_<F>(ptr nonnull %host, ptr nonnull %mem, i32 %ret_ea)
```

  - callee 在**所有** status 下都把最终状态写进 canonical（`@guest_state(%host)`）；caller 只读 canonical。
  - 没有 `%in`/`%out`、没有 `noalias` 问题：canonical 只有一块。
  - v0 → v0b 是**一次明确的 ABI 修订**（P1 读数触发），不是“实现细节”；切换时同步改
    `lookup_entry` 的 fn 类型、`@lift_enter` / `@lift_dyn` 的声明，并在 §8.2 记一次前后读数。
  - **v11 的用法**：thunk 是**兜底形状**（BAIL / fallback / 表项 / 间接 / host 边界 / U-D 桥）；
    **正常 D→D call/return 不走它**（走 v1 specialized body）。⇒ v0b 的 `%st` 出现在 #6 原文的
    **“未翻译 fallback”**面；表项 / 间接 guest call / host / U-D / 1,446 是 **#64 裁决接受的例外**（不是 #6 原文），
    **正常路径仍由 v1 兑现 #6**。

**v1（P2b）：正常 call/return 不落 `%st`（用户裁决 #6 的兑现点；v11 从 P3.5 提前）**：

- **形状（写死）**：每个 D 函数有两形：
  1. **specialized body**：`%g_F_out @g_F_s(ptr %host, ptr %mem, i32 %ret_ea, %g_F_in %ins)`；
     `%g_F_in` / `%g_F_out` 是**该函数的 live-in / live-out 标量结构**（GPR、EFLAGS、用到的 XMM/ST），
     由发射器的 SSA liveness 决定；
  2. **generic thunk**：v0b 形状（§3.6 的签名），**只**做“canonical → live-in 结构”的装载 +
     “live-out 结构 → canonical”的写回 + 调 specialized body。表项、间接调用、宿主边界、U/D 桥、BAIL 都进 thunk。
- **机器 ABI 落点（P2b 必须先量，⛔ 不假设“结构体=寄存器”；v12 / A 拆成两条判据；v13 / A2 把 sret 拆进预算）**：
  `%g_F_in` / `%g_F_out` 是聚合，**实参与返回的阈值不同**，⛔ 不许用一句“>16 B”概括：
  - **实参（Win64）**：**>8 B 的聚合实参**落成调用点的**内存副本**（隐藏临时 + 指针）；1/2/4/8 B 才走寄存器
    （整数参数 RCX/RDX/R8/R9）。**目标形态 = ≤8 B 聚合 或 ≤4 个 i32 标量**。★ **本签名的寄存器预算必须按
    `sret?` 分两档读**（v13 / A2；v12 只写了无 sret 的一档）：
    - **`sret? = no`**（`%g_F_out` 的总大小 = 8 B，即只有 status/detail、无 live-out 载荷）：
      `(host, mem, ret_ea, %ins)` 的前 3 个参数占 **RCX/RDX/R8** ⇒ `%ins` 只剩 **R9 一个 8 B 槽** ⇒
      只能 **≤8 B 聚合（或 1 个 i32 标量）**；要 **≤4 个 i32 标量**必须把 `%ins` 排在 3 个前置参数
      **之前**（**显式签名修订**，P2b 决策，⛔ 不在这里偷改）；否则 9–16 B 在 Win64 上没有寄存器组合可放。
    - **`sret? = yes`**（`%g_F_out` 含任何 live-out 载荷 ⇒ `sizeof > 8 B`）：Win64 的隐藏 sret 指针占 **RCX**，
      `host` / `mem` / `ret_ea` 顺移到 **RDX / R8 / R9** ⇒ **`%ins` 一个整数寄存器槽都没有**：
      **>8 B 聚合** = 第 5 参数位置的**临时副本 + 指针**；**≤8 B 聚合 / ≤1 个 i32 标量** = **第 5 参数槽（栈）**。
      两者都**不是寄存器** ⇒ **8 B 聚合也 `memarg? = yes`**（v13 / A2 写死）。
      **有 sret 时 `%ins` 怎么传的判据** = **一律按调用点内存副本读**（`memarg?=yes`），⛔ 不许按
      “≤8 B ⇒ 寄存器”的表格填；要让它回到寄存器只有两条**显式签名修订**：① 把 `%g_F_out` 压回 8 B
      （status/detail + 0 载荷）；② 把 `%ins` **前置**（拿 RDX）（⛔ 不是 P2b 的默认路径）。
      **只改 `ptr` 而⛔ 不前置，不回到寄存器**（v14 / N5）：`sret?=yes` 时 RCX/RDX/R8/R9 已被 sret 指针 +
      3 个前置参数占满，指针仍落**第 5 参数槽（栈）**（与上面 ≤8 B 聚合的落点相同）⇒ 那仍是 `memarg?=yes`。
      若 `%ins` 仍 >8 B，则要**同时**前置**并**改成 `ptr`；⛔ 不许只改 `ptr` 就填 `memarg?=no`。
      **【推断·ABI 规则】**：这两条落点由 Win64 / AAPCS64 的 sret 规则推得（`%LiftEntry` 的 16 B sret 是
      P1 **实测**，但“4 参 + `%ins` + sret”的组合**没有单独 probe**）⇒ P2b 开工时先用一个 clang probe 复核
      参数落点，读数进 §7，⛔ 不要把本条当已实测。
    拆不动 ⇒ **退回 thunk（v0b）**。
  - **实参（ARM64）**：≤16 B 聚合走 x0–x7；>16 B 走内存副本。★ **本签名**：x0–x2 被前 3 个参数占掉，`%ins` 还剩
    **x3–x7 五个槽（40 B）** ⇒ ≤16 B 聚合 / ≤4 个 i32 标量都在寄存器预算内。**ARM64 的 sret 用 x8（间接结果
    寄存器），⛔ 不占参数寄存器** ⇒ `%g_F_out` >16 B 时 `%ins` 的分配**不变**（仍是 x3–x7）。这条与 Win64 的
    “sret 吃掉 RCX”不同：**同一份 IR 在两个 target 上的 `memarg?` 可以不同**，per-function 表必须分平台报。
  - **返回（Win64）**：**>8 B 走 sret**（隐藏指针在 RCX + 内存缓冲）；只有 1/2/4/8 B 走 RAX。⇒ 目标 =
    **`sizeof(%g_F_out)` ≤8 B，含 status/detail 8 B**（v13 / m2）⇒ **live-out 载荷 = 0 B**（实质是
    “只剩 status/detail 才走寄存器返回”）；任何载荷都进 sret 的非零成本清单。
  - **返回（ARM64）**：**>16 B 才 sret**；≤16 B 走 x0/x1。⇒ 目标 = **`sizeof(%g_F_out)` ≤16 B，含
    status/detail** ⇒ **live-out 载荷 ≤8 B**。
  - **16 B `%LiftEntry` 在 Win64 就是 sret**（P1 实测：`leaq 40(%rsp),%rcx` + `callq lookup_entry` +
    `movq 48(%rsp),%rax`）——这是**已实测的边界成本**，⛔ 不要拿它反推“16 B 聚合在 Win64 是寄存器返回”；
    8 B `%GuestRet` 才是寄存器返回（负对照）。
  - **P2b 的判据（逐函数报数；v13 / m3 加标量列；v14 / N2 拆 load/store）**：每个函数一行，列写死为
    **`fn, live_in_bytes, live_in_shape, n_scalar_args, live_in_st_abi_loads, live_in_st_abi_stores,
    live_out_total_bytes, live_out_payload_bytes, sret?, memarg?`**（10 列；`live_in_st_abi_loads` = **入口装载**
    （canonical → SSA 的字段 load，**① 的 load 份额**），`live_in_st_abi_stores` = **只数 store**（**② 的该函数份额**）；v14 / N2（b））：
    `live_in_shape` ∈ {`aggregate`, `scalars`}；`n_scalar_args` = 拆成几个 i32 标量（`aggregate` 时留空 / 0）；
    `live_out_total_bytes` = `sizeof(%g_F_out)`（**含 status/detail 8 B**）；`live_out_payload_bytes` = total − 8。
    ⇒ **`live_in_bytes = 16` + `memarg? = no` 不再有歧义**：`aggregate` 与 4 个 i32 标量由 `live_in_shape` /
    `n_scalar_args` 分开（`≤4 个 i32 标量` 从这张表可验证）。
    `sret?` / `memarg?` **任一为“是”就进“非零成本”清单**，⛔ 不许只写“≤16 B”就放行。
    **`memarg?` 必须结合 `sret?` 读**（v13 / A2）：`sret?=yes` 的函数在 Win64 上 `%ins` 没有整数寄存器槽
    ⇒ **即使 8 B 聚合也 `memarg?=yes`**；⛔ 不许按“≤8 B ⇒ 寄存器”填这张表。
  - **9–16 B live-in 的落账（v13 / A1 写死；替换 v12 的两句自相矛盾；v14 / A1 N2 N4 校正站点 / 分母 / 列）**：Win64 上 9–16 B 的 live-in 聚合是
    **调用点的隐藏临时副本**（`memarg? = yes`）。它**只落 `st_abi`，⛔ 不落 `host_bytes`**：
    - **`st_abi` 的分子（v13 广定义）= ABI 物化，含两个分量**：
      ① **`st_abi_store/load`（canonical 分量，现名不变）** = canonical `%GuestState` 的**字段 load/store**
      （v0b thunk 的入口 load / 出口 store）——**§8.2 的 3,572 分母与 #6 / P3.5 的“= 0” gate 只对这一分量**；
      ② **`st_abi_arg_store`（调用点分量）** = **直接 call site（callee 已知；含 thunk→specialized 的配对调用）
      的 `%ins` / `%g_F_out` 物化 store**：写 callee `%ins` 的**落内存**字段 store（9–16 B 的临时副本、
      参数溢出）+ `sret?=yes` 时 callee 写 caller 的 `%g_F_out` 返回缓冲的 live-out store。
      **分母 = guest 入口数**（guest 直接 call；thunk 路径 = **thunk 入口数**，含宿主 callback / feeder / winmm /
      SEH / BAIL 派发）—— ⛔ 不是“只数 guest call 站点”：generic thunk 自己从 canonical 构建 `%g_F_in`
      再**调 specialized body**（§3.2 的两形关系），那个 callee 已知的配对调用按 v13:831 的字面会被排除
      ⇒ 它的 9–16 B 副本与 sret 缓冲写回**两边都不落账**（v14 / A1）。
      **只计真的落内存**（alloca / 调用点副本 / 参数溢出）：**≤8 B 聚合拆字段进参数寄存器 = 计 0**
      （寄存器里没有 store；v14 / N4）；需要时单列 reg-arg / `mov` 搬移次数，⛔ 不进 store 计数。
      **v12 的“`st_abi` 只数 canonical 的字段 store”的括号作废**——它把 ② 漏在账外。② 不是 canonical 的字段，
      也不产生 `%st` 访问，但它是**同一本账的第二类 ABI 物化**。
    - **`host_bytes` 的分子（v13 不变）= 仅 host 边界的整块同步**（单位 = 同步次数 × 268 B、按方向；
      §3.8 / §8.2）。★ **v1 实现 = 每向 40 B 活镜像**（§3.7 的"同步宽度"段有硬证据与守卫）；
      268 B 是 canonical 权威化之后的最终 ABI。**9–16 B 的调用点副本 ⛔ 不进 `host_bytes`**：分母 / 单位都不同（guest 入口数 vs host dispatch、
      store 次数 vs 整块字节）——塞进去就是 v11 已经否掉的分母混账。
    - **一个物化只落一本**（⛔ 两边都算 / 都不算）：逐字段 store ⇒ 记 ②；若发射器 / LLVM 把它写成调用点
      **整块副本**（`memcpy` / 2×8 B 搬移），仍**记 ②**，按它写 `%ins` 的**字段宽度 store 等价次数**折算
      （9–16 B = 2–4 次），并在 `memarg?` 列标 `yes`；⛔ 不许因为“它是拷贝”就改记 `host_bytes`。
    - **逐函数报数（A1 落账口径；v14 / N2 拆 load/store）**：
      `fn, live_in_bytes, live_in_st_abi_loads, live_in_st_abi_stores, sret?, memarg?`；
      `live_in_st_abi_loads` = **入口装载**（canonical → SSA 的字段 load，① 的 load 份额）；`live_in_st_abi_stores` = **只数 store**
      ——**直接 / 配对调用点**（含 thunk→specialized）写 `%ins` 的**落内存**字段 store 次数（即 ② 的该函数份额，
      并入全树 `st_abi_arg_store`；**thunk 入口的 ② 份额记在这个 thunk 所属的 guest 函数上**，v14 / A1）。
      列名不再混装 load（v13 的 `live_in_st_abi_stores` 把“入口装载”也装进 stores 列，与 §8.3 的
      `st_abi_store` / `st_abi_load` 双计数器不一致）。报告同时给全树 `st_abi_store/load` 与
      `st_abi_arg_store` 的**两个增量**，写明“② 的份额”，⛔ 不许只报一个合计数字。
    - **BAIL 的归口（v13 / m5）**：BAIL 是**非正常返回**，走 generic thunk（§3.2 / §4.4）⇒ 它的 canonical
      字段 store 记 ①，落在“**通用 thunk 的实际值**”那一档（不是 3,572 的热边界分母）；它的
      **thunk→specialized 配对调用**照样有 ② 份额（计入该函数的 `st_abi_arg_store`，v14 / A1）；它**不计入 #6 的
      “正常 call/return” gate**，也**不进 #64 的入口类型例外清单**（那张表列的是“仍走 thunk 的入口类型”，
      不是“非正常返回”）。P2b 报告**单列 `bail` 的 `%st` 次数**（入口数 / 函数数），⛔ 不要把它混进 #6 的 0。
  - **拆不动 / 超阈值**：先拆标量（优先，寄存器传），再退回 thunk（v0b）；⛔ 不许把“聚合返回”当“寄存器返回”的证据。
- **直接 call site**（callee 已知；**含 thunk→specialized 的配对调用**——thunk 的 callee 已知，同属这一类，
  v14 / A1）用 specialized 签名：caller 把 callee 的 live-in 从 SSA 值直接摆成参数
  （**不写 canonical**），返回时拿到 live-out 结构（**不从 canonical 读**）。⇒ 正常 call/return 的
  **`st_abi_store/load` = 0**（只指 canonical 分量，② 不为 0 不违反本条；`%ins` 的调用点 store 记
  `st_abi_arg_store`，v13 / A1；配对调用的 9–16 B `%g_F_in` 副本与 sret 缓冲写回同样记 ②，v14 / A1）。
- **`%full_out`**：只在 `status != 0` 时由 callee 写回 canonical（异常 / 停机 / BAIL 的完整现场）；
  正常返回不写。
- **尾调用**：两函数 live-in/out 结构逐字段相同 ⇒ `musttail`；否则 specialized 调用 + `ret`（**多一个宿主帧**，
  用户裁决 #4 接受；R11 的“间接 jmp 不涨栈”只对同签名成立）。
- **v1 规避 host boundary 的 1,072 B/dispatch（v11 / #66）**：canonical `HostCtx.state` 是**跨 dispatch 的持久
  真源**——v1 的正常 host dispatch **不做** 268 B 全量拷贝：
  - 入口：`@lift_enter` 调 **thunk**，thunk 只按目标的 **live-in** 从 canonical 取（specialized body 的参数），
    **不** `memcpy` 整块；
  - 出口：thunk 把 specialized body 的 **live-out** 回写 canonical（或由 `%g_F_out` 携带），**不** `memcpy` 整块；
  - **整块 268 B 的同步只在真边界，且按方向计**（v12 / m3）：每次同步 = **1×268 B**（单向）。`@seh_pump` 的
    入口只做 **canonical→cpu_ 1×268**（§6.1 的泵入口）；之后**每次 step 后** `cpu_→canonical` 1×268
    （§6.1 的 step 后）、**每次嵌套 lift 后** `canonical→cpu_` 1×268（§6.1 的嵌套 lift 后：CallHandler / Transfer
    两条）⇒ **一个 loop 轮次 = 2 次单向同步**，不是
    “2×268 B/次”。`@callback_pump` / feeder / winmm 入口 / context 的 `prepare` / 收口同口径：
    - 谓词 P 的 5 个 helper（clock / peek / `@shim_stub` / `rep` / host hook）＝**`shim_bytes`**（§3.7，不重复计入 `host_bytes`）；
      每个 helper = 入口 1×268 + 出口 1×268 = **2 次单向同步**；
    - `@seh_pump` / `@callback_pump` / feeder / winmm / context 的 `prepare` / 收口 ＝**`host_bytes`**；
    - fault 冷块 / 可观察 `%st` / BAIL / fallback 是**精确或部分提交**（不是整块 268 B 同步）。
  - **host 循环只读 host-only 字段**（`running` / `stop_why` / 计数器；它们在 `X86` 的 272 之后，不在
    `%GuestState`），所以不需要每 dispatch 回写 `cpu_` 的 268 B。
  - `host_bytes` 的单位写死为 **“同步次数 × 268 B”**（**v1 实现 = 每向 40 B 活镜像**，§3.7），并按方向（in / out）分报：**“正常 dispatch 0 次全量拷贝 +
    宿主边界的同步次数（入口 1 / 一个泵轮次 2 / …）”**；P2b 必须同时报**两个数**（正常 dispatch 数 / 宿主边界数），
    ⛔ 不再写“2×268 B/次”，也⛔ 不再用一个 1,072 B/dispatch 概括全部。**P2a 的 1,072 B/dispatch 是原型上界**
    （wrapper 每次强制两向整块拷贝），不是 v1 的终点。
- **gate（P2b 引入 / P3.5 收口，写死；v5 按复审两个待点头项之 1 改口径，v6 按 minor 1 拆名字；
  v11 把“引入”与“收口”拆开）**：
  - **P2b**：热路径（直接 call/return 站点）的 `%st` ABI store/load = **0**（在 P2b 覆盖的 route 上）——
    **这里的 `%st` ABI store/load 只指 `st_abi_store/load`（canonical 分量）；`st_abi_arg_store`
    （调用点写 `%ins`，v13 / A1）不为 0 不违反本条**，但必须逐函数报、并在“非零成本”清单里出现；
    `host_bytes` 正常 dispatch **0 次全量拷贝**、**宿主边界按 §3.8 逐项按方向计**（helper 的 2 次单向同步记 `shim_bytes`）；
    `ret_ea` 的**正常返回 / BAIL / SEH**
    三支各至少一次动态命中（P2a 只测 BAIL，见 §7 的 P2a 结果）。
  - **P3.5（收口）**：**`st_abi_store/load` 的分母 = 3,572**（= 3,566 热边界 [shim 2,258 + rep 1,249 + hook 3 + stop 56]
    + **direct clock/peek 6**；minor 1）+ 通用 thunk 的实际值；热路径 0 **在整棵树上**成立（同样只指 ① 的
    `st_abi_store/load`；`st_abi_arg_store` 单列报）。
  - **3,580 = 真边界合计**（= 3,572 + **8 个 `GuestFPU` store**）。那 8 个属于 `lift_x87_sem`
    的 FPU 边界（`GuestFPU`，**不在 `%st`**，`04-lift-conflation.md:357` 自己写明）⇒ **单列
    `fpu_state_store`，不进 `st_abi`**。⛔ 不要写“全量 3,566”（那只是四类之和），也⛔ 不要把 3,580
    叫成“`%st` 的分母”；
  - P3.5 报告必须把 **`st_abi` 的 ① `st_abi_store/load` 与 ② `st_abi_arg_store` / `fault_state_store` / `fpu_state_store` / `shim_bytes` 并列**（v14 / N1：`st_abi_*` 通配会把 ② 扫进“gate 的 0”）；
  - **`fault_state_store`**：只在 **fault 冷块**（§3.8 / §6.5）提交，**不是每块 always-on**；
    正常路径 0 store；单独报（默认开、`LIFT_FAULT_STATE=0` 可 A/B），**不进热路径 gate**。
    它只写 8 GPR + eflags + esp + eip（**不写 x87/XMM**：SEH 的 CONTEXT 与 fault 报告不消费它们）。
  - **`fpu_state_store`**：`lift_x87_sem` 的 8 个 `GuestFPU` 边界 store（**不是 `%st`**）；单列，
    不进 `st_abi`、不进 #6 的 `%st` 枚举（它写的是 `%GuestFPU` 槽，不是 GPR 物化）。
  - **`shim_bytes`**：helper 边界的字节成本，**按来源拆**（B17 / minor 7 + v7 / B18），单位 = **同步次数 × 268 B**：
    ③ 类 `@shim_stub` = **2 次单向同步（536 B）/次**（`lift_shim_import` / `_reg` 自己不执行 shim ⇒ 不再多 2 次）；
    direct clock/peek 快路径 = 2 次单向同步；**`@lift_rep_bulk` = 2 次/次**；**`@lift_host_hook` = 2 次/次**；
    **`@lift_instr_hook` = 0**（只读）；①②④⑤ = 0。单独报；**P2b** 起量，P5 才降（rep / hook 那两档不随 P5 降，
    P5 只降 shim 的 typed thunk）。
  - **通用 thunk 的适配器**（每个被间接/宿主/U-D/BAIL 进入的函数一个）单独计，报实际值（静态 ≤ 5,496）；
  - **语义指纹不变**（§8.1）。
  - **为什么拆这些计数**：v4 把“ABI 物化”和“fault 影子”混在同一行（v3 §8.2 更是把 178,501/142,948 与
    3,580 写在一起）；而 fault 影子若每块 always-on，3,566 永远不可达。v5 的处置不是“不数它”，而是
    **把 fault 提交移到 fault 冷块**（M27：块入口 esp 是旧值，`beginRaise` 会踩 push 过的栈；今天的
    `emitStop` 已经在 `@lift_stop` 前 `syncBeforeHostCall()`，见 `lift_gen_emit.cpp:5656-5662`）⇒
    它只在真的 fault 时执行，落在 #6 的 **SEH 路径**里；既没有 #6 之外的新汇，也不需要用户扩 #6。
- **如果 P2b / P3.5 的 v1 gate 不可达**：v0b 的 generic thunk 是**兜底**（正确性保住）⇒ **必须**把
  “#6 无法兑现”写进设计并**请用户改 #6**，⛔ 不许静默把 #6 降级成“v1 是可选优化”，也⛔ 不许把
  “v0b 可用”说成“#6 已兑现”。
- **备选形状（P3.5 若证明 per-function 签名不可实现）**：**统一 registers-ABI**——
  `%GuestRet @g_F(ptr %host, ptr %mem, i32 %ret_ea, i32 %eax, i32 %ecx, i32 %edx, i32 %ebx,
  i32 %esi, i32 %edi, i32 %ebp, i32 %esp, i32 %eflags)` + 同序返回结构。它**不落 `%st`**、
  签名统一（表项 / 间接 / 尾调用全部兼容）、不需要 thunk；代价是每次 call 传/返 9–10 个 i32。
  P3.5 报实际读数后再选，**两种都满足 #6**。

- **三个分母不要混（M37）**：
  - `178,501 / 142,948` = **2026-12-13 全量 `%st` store/load**（04 §3 / §4.3），也是本文件 §2 的读数；
  - `174,378 / 188,029` = **region-SSA 合同**（`docs/03-emulator/aot-region-ssa-design.md:209` /
    `:267-268`；那份文档自己写“跨 component 的状态传递：`%st` 仍是边界，出口 flush 照旧”）；
  - **P3.5 的 gate 只数 `st_abi_store/load` 的“改造前 vs 改造后”同一口径**（同一 HEAD / 同一生成物），
    ⛔ 不拿 178,501 或 174,378 当“改造前”去和 3,572 比；region-SSA 落不落地不改变 v1 的 call-boundary gate。
- **入口的第一条语义动作**：v0b 的 `@g_F`（thunk）是 canonical → SSA 的 load（§3.2 / §3.8）；
  v1 的 specialized body 是 **live-in 参数**（不是 canonical 的整块 load）。两种都⛔ **不得**沿用 caller 的
  SSA 值 / 块入口值。这条是 B13 的直接落点，IR 形状 gate 见 §8.2。

### 3.7 host boundary ABI（runtime 侧 `extern "C"` helper；⛔ 不含被抬升的 guest 函数，⛔ 无 `%cpu`）

**规则**：IR 只许调用下表的签名；新增 helper 必须同时进这张表与 §8.2 的审计，并**按本节下方的谓词 P**
判定是否进“helper 的 canonical 同步义务”表（满足 P = 双向 268 B；只读 / 不执行 / one-way 见“完备性账”）——漏一个满足 P 的符号就是静默错值（R28）。
**表的范围（v9 / MA1 收窄 + v10 / m2）**：本表只收 **runtime 侧 `extern "C"` helper**；**被抬升的 guest 函数**
（`@lift_cc_*`，P2b 起 `@g_*` / `@u_*`）与**生成的 IR adapter**（`@lift_dyn` / `@lift_dyn_u` /
`@lift_shim_post`）**不是 host-boundary helper，不进本表**（它们由 §8.2 的 `define @g_* / @u_*` 行与
§4.2 的 adapter 形状各自管）。**唯一例外 = `@lift_enter`**：它也是**生成的 IR adapter**（与 `@lift_dyn` /
`@lift_dyn_u` / `@lift_shim_post` 同级，见本节末尾），但 **host 直接以 `extern "C"` 调它** ⇒ 在本表列签名
（它不属于 runtime helper，也不进 §8.2 的 `define @g_*` 行）；其余生成 adapter 一律不进本表。
`%host` 是不透明 `HostCtx*`；`%state` 是 `%GuestState*`（canonical）；`%mem` 是 guest 基址。
**没有任何 helper 收 `X86*` / `%cpu`**；唯一的函数指针参数是 `@call_u` 的 `%fn`
（U-ABI 三参 `i32(ptr,ptr,i32)`，不是旧的 `LiftFn` 名字）。

| helper | 精确签名 | 语义 / 调用面 |
|---|---|---|
| `@lift_tick` | `void (ptr %host, i32 %n)` | `insns += n`；LTO 内联（替代 `1664` GEP） |
| `@guest_atomic_gate` | `i32 (ptr %host)` | 1 = 放行，0 = 停；读 `616`/`1696`（LTO 内联） |
| `@lift_stop_d` | `void (ptr %host, i32 %ea, i32 %kind)` | D 侧非 SEH 停机：置 `running=false` / `stop_why`；IR 随后返回 `{1,ea}` |
| `@guest_exception` | `%GuestRet (ptr %host, ptr %mem, i32 %ea, i32 %kind, i32 %access)` | D 侧同步 fault：`@seh_probe` → `{3,ea}` 或 `{1,ea}`（§6.5） |
| `@guest_exit_u` | `i32 (ptr %state, ptr %mem, i32 %ea, i32 %kind, i32 %access)` | U 侧 fault/停机：`kLiftSeh` / `kLiftHalt`（minor 11：补 `%access`） |
| `@lift_x87_sem` | `i32 (ptr %host, ptr %state, ptr %mem, i32 %op)` | 超越函数 / fprem / fscale / fxtract / fxam；0 = ok，1 = stop |
| `@lift_shim_import` | `i32 (i32 %idx, i32 %slot_ea, ptr %host)` | 返回 next EA（§3.3 映射）；**不执行 shim、不碰 guest 寄存器** ⇒ 0 B 状态同步（v6 / B17） |
| `@lift_shim_reg` | `i32 (i32 %idx, i32 %slot_ea, i32 %regv, ptr %host)` | 同上；**失败分支 = `return regv`**（v6 / B17：删掉 `::lift_dyn`） |
| `@lift_clock_ms_direct` | `i32 (i32 %idx, i32 %slot_ea, i32 %regv, ptr %host)` | 命中且可快 ⇒ 在 `cpu_` 上跑 `liftClockMsShimFast`（写 EAX/ESP/EIP）⇒ **2×268 B 同步**（下方表）；**失败分支 = `return regv`** |
| `@lift_peek_direct` | `i32 (i32 %idx, i32 %slot_ea, ptr %host)` | 命中且可快 ⇒ 在 `cpu_` 上跑 `liftPeekShimFast` ⇒ **2×268 B 同步**；失败返回槽值（同 `@lift_shim_import`） |
| `@lift_rep_bulk` | `i1 (ptr %host, i32 %ea, i32 %kind, i32 %size)` | `rep movs/stos` 快路径；true = 已整段完成。**在 `cpu_` 上执行、写 guest GPR**（`repBulkTry` → `repBulkPlan`：`:149` 读 **ECX**、`:162` 读 **DF**、`:180-190` 读 `mem->safeMode()/committed()`；`repBulkExecute`：`:90-91` 读 **EDI/ESI**、`:93` 再读一次 DF（方向）、`:114` 读 **EAX**、`:122-128` 写 **ECX/EDI**（`movs` 另写 **ESI**，`stos` **不写 ESI**））⇒ **2×268 B 同步**（下方表；v7 / B18 + v9 / P1 的窄集证据；v10 / m4 修正归因）。`%mem` **不在签名里**：`HostCtx.cpu->mem` 就是 guest 内存（今天的 `declare i1 @lift_rep_bulk(ptr, i32, i32, i32)` = 4 参，`lift_gen_emit.cpp:9446`；HEAD `259f7c67` = `:9488`；v6 写成 5 参是错的） |
| `@lift_note_write` | `void (ptr %host, i32 %ea, i32 %n)` | 仅 `LIFT_WATCH` |
| `@lift_host_hook` | `void (i32 %id, ptr %host)` | recovery / skip-logo 注入点。**在 `cpu_` 上执行、写 guest GPR**（recovery：`st.recovery_prior_eax = cpu.eax(); cpu.eax() = 0;`，`host_hook.cpp:48-49`；skip-logo 读 EAX、写 guest 内存）⇒ **2×268 B 同步**（v7 / B18） |
| `@lift_instr_hook` | `void (ptr %host)` | 脚本派发点。**只读 guest GPR**（⛔ 不写 `r[]` / eflags / esp / eip；可写 guest 内存与宿主计数器）⇒ **0 B 同步**（v7 / B18，见下方契约）。证据：`instr_hook.cpp` 全文无 `cpu.<reg>() =` / `cpu.r[` / `cpu.eip =` / `cpu.eflags =`（0 命中），发射器注入后**也**不 `invalidateRegs()`（`lift_gen_emit.cpp:4781-4785`，与 host hook 的 `:3167` 写法相反） |
| `@lift_plugin_opcode_init` | `void (ptr %host)` | `0x4BB412` 一次性安装（P3 inline 后删表行） |
| `@lookup_entry` | `%LiftEntry (i32 %ea)` | `{kind, fn}`；miss 用 kind=-1 |
| `@in_stub_page` | `i1 (i32 %ea)` | 桩页判据（`ShimRegistry` 的 page/span；**不查表**）；B15 的 ③ 类先用它分流 |
| `@shim_stub` | `i32 (ptr %host, ptr %mem, i32 %stub_ea)` | **trampoline 第六段的单调用版**：`canonical → cpu_`（268 B）→ `byStubEa` / `invokeById` → `cpu_ → canonical`；返回 `cpu.running ? cpu.eip : kLiftHalt`。⛔ 不写第二套 shim 语义 |
| `@callback_active` | `i1 (ptr %host)` | `GuestCallStack::active()` **or** `cpu.shim.callback.active`；B15 的 ④ 类判据（**只判活动**，不是入口断言；入口校验在 `@callback_pump`，v6 / M39） |
| `@lift_enter` | `%GuestRet (ptr %host, ptr %mem, i32 %ret_ea, i32 %ea)` | **host 侧唯一入口**：lookup + 按 kind 调 D/U；canonical 由 `%host` 取。**P2a 原型**每次 dispatch 固定 2×268 B 拷贝 / 1,072 B 流量（两次 `memcpy`，见 §3.8 第 8 行）；**v11 / v1 的正常 dispatch 不再全量拷贝**（只按 live-in/out；2×268 只在真边界，见 §3.6 / #66），⛔ 不与 `shim_bytes` 混 |
| `@u_host` | `ptr (ptr %state)` | canonical → `HostCtx*`；用 **thread-local 当前 HostCtx** + 指针相等校验 |
| `@call_u` | `i32 (ptr %fn, ptr %host, ptr %mem, i32 %ea)` | D→U 桥（canonical 就是 U 的 `%state`） |
| `@u_to_d` | `%GuestRet (ptr %host, i32 %uval, i32 %ret_ea)` | U→D 的返回映射（B12：加 `%ret_ea`） |
| `@d_to_u` | `i32 (ptr %host, i32 %status, i32 %detail)` | D→U 的状态码映射 |
| `@seh_pump` | `%GuestRet (ptr %host, ptr %mem, i32 %ret_ea)` | **同步 SEH 泵**（B12 / B14）：跑 `seh_.step` + 嵌套 `@lift_enter`，每次 step 前后 `cpu_ ↔ canonical` 同步，返回 resume |
| `@callback_pump` | `%GuestRet (ptr %host, ptr %mem, i32 %next, i32 %ret_ea)` | **同步回调泵**（B15）：处理 `GuestCallStack` 与 `cpu.shim.callback` 两条机制；循环 = 嵌套 lift + 桩 EA 分派；**不**断言 `calls_.active()`；**入口判据不匹配 ⇒ ⑤ 降级一次**（v7 / M42，§4.6） |
| `@entry_miss` | `%GuestRet (ptr %host, i32 %target, i32 %kind)` | 响亮停（`status=1`；`stop_why` 已写） |
| `@entry_miss_u` | `i32 (ptr %host, ptr %state, i32 %target)` | 响亮停（`kLiftHalt`） |

> **P2a 的两个临时 helper 名（v12 / m7）**：P2a 原型用 `@lift_tick_host` / `@lift_entry_miss`，**不是本表的名字**——
> 因为同名 `@lift_tick(ptr %cpu, i32)` 已被 10,509 个函数占用、签名不同不能同名。**P2b 必须并回本表名**
> `@lift_tick(ptr %host, i32)` / `@entry_miss(ptr %host, i32, i32)`（`%cpu` 从签名消失后冲突消失）；⛔ 不要让临时名
> 留在生成物里（§8.2 的 declare 审计会把它判成表外符号）。
> **`@guest_state` 不在上表**：它不再是 runtime 符号，而是发射器内联的
> `getelementptr i8, ptr %host, i64 kHostCtxStateOff`（`kHostCtxStateOff = 0`，`aot/guest_state.h`；
> `static_assert(offsetof(HostCtx, state) == kHostCtxStateOff)` 在 `aot_host.h`）。这样
> `lift_abi.cpp` **不认识 `HostCtx`**，也不依赖 LTO 能看见它（M32）。这是 §3.2 “`%host` 不得 GEP 宿主字段”
> 的**唯一例外**；P6 的审计改为“`getelementptr i8, ptr %host` 只许 `i64 0`（`kHostCtxStateOff`），
> 出现任何非零宿主偏移即红”（不是“0 次出现”）。
> **v11 / P2b：typed GEP（#67）**——P2a 仍是 `getelementptr i8, ptr %host, i64 0`（原型形状，未做 typed GEP）；
> P2b 把它换成 `getelementptr %GuestState, ptr %host, i64 0, i32 <field path>`（字段路径，例如
> `i32 0, i32 0, i32 0` = `state.r[0]`），**不再出现 `%state` 的字节常量**。P6 的审计随之改成
> **“`%state` 的字节常量 = 0；宿主偏移只许 `i64 0`（first index）**”，⛔ 不是“typed GEP 出现即红”。
> 字段路径由发射器的类型化访问器统一生成（`GuestState.r[i]` / `.eflags` / `.eip` / `.esp` 等），
> ⛔ 不许在站点上手写字节偏移。

**helper 的 canonical 同步义务（v6 / B17 + v7 / B18 + v8 / M44，写死）**：`%host` 上挂着**两份**状态——canonical
`HostCtx.state`（**边界**唯一真源；v1 的直接调用链以 live-in/out 为准，见 §3.8）与 `HostCtx.cpu` 指向的 `X86`（runtime 的叶子 / shim / `rep` / hook 只认它）。
**一个 helper 要不要同步、同步哪一向，由下面的谓词 P 判定**（⛔ 不是“shim helper 才要”，也⛔ 不是
“每个 `extern "C"` 符号都进同步表”）：

> **谓词 P（v8 / M44，写死；进同步表的唯一判据）**：helper 同时满足
> (a) 在 `HostCtx.cpu` 指向的 `X86` 上执行 guest 代码 / 叶子 / shim / `rep` / hook（不是只查表 / 只读宿主字段）；
> (b) 可能改变 guest GPR（`r[]` / eflags / esp / eip），包括“条件地改”（recovery 写 EAX、`rep` 写 ECX/EDI/ESI）；
> (c) 返回后控制流会回到一个按 §3.8 从 canonical 重载的块（D 调用点的 `%bb_<resume>` / `st_done_` 合并块 /
> host hook 之后的块内 `loadReg`）。
> ⇒ 满足 P 的只有 **5 个符号**：`@lift_clock_ms_direct`（快路径）· `@lift_peek_direct`（快路径）· `@shim_stub` ·
> `@lift_rep_bulk` · `@lift_host_hook`；它们各占同步表一行、双向 268 B。

| helper | 在 `cpu_` 上执行什么 / 改哪些 guest GPR | `canonical → cpu_` | `cpu_ → canonical` |
|---|---|---|---|
| `@lift_shim_import` / `@lift_shim_reg` | **什么都不执行**：只读 `mem` 的槽 / `ShimRegistry`，返回 next EA；**不改任何 guest GPR** | 不需要（0 B） | 不需要（0 B） |
| `@lift_clock_ms_direct`（快路径） | `liftClockMsShimFast`（读 `[cpu.esp]`，写 EAX/ESP/EIP） | **必须**（268 B） | **必须**（268 B） |
| `@lift_peek_direct`（快路径） | `liftPeekShimFast`（读 `[cpu.esp]`，写 EAX/ESP/EIP、可能置 `running=false`） | **必须**（268 B） | **必须**（268 B；含 `running == false` → `kLiftHalt` 那条，`:646`；clock 叶子**恒 `return ret`**，`:700`） |
| `@shim_stub`（③ 类） | `byStubEa` / `invokeById` 跑**整条** shim | **必须**（268 B） | **必须**（268 B） |
| **`@lift_rep_bulk`**（v7 / B18） | `repBulkTry` → `repBulkPlan` + `repBulkExecute`：读 EDI/ESI/ECX/EAX + DF，**写 ECX/EDI**（`movs` 另写 ESI；`stos` **不写 ESI**，`exec_string.cpp:89-133` 的 `:114` / `:122-128`） | **必须**（268 B） | **必须**（268 B） |
| **`@lift_host_hook`**（v7 / B18） | recovery **写 EAX**（`st.recovery_prior_eax = cpu.eax(); cpu.eax() = 0;`，`host_hook.cpp:48-49`）；skip-logo **只读** EAX（`cpu.eax()` 当对象指针）+ 写 guest 内存（不改 GPR） | **必须**（268 B） | **必须**（268 B） |
| **`@lift_instr_hook`**（v7 / B18） | 脚本派发探针：**只读 guest GPR**；可写 guest 内存 / 宿主计数器 | 不需要（0 B） | 不需要（0 B） |

**完备性账（v8 / M44 + v9 / MA1，写死）**：§3.7 helper 表有 **28** 个符号（2026-12-13 读数）；判据不是“每个符号都进
同步表”，而是**先过滤、再三句话**：

**第 0 步（v9 / MA1，必须先做）**：`rg '^declare .*@' out/aot/lift_aot.part*.ll` 的原始集合**不只含
host-boundary helper**——今天 **1,783 条**非 `@llvm.*` declare（**unique 1,355**）里 **1,344 个 unique
`@lift_cc_*`**（跨分片声明的 guest 函数；P2b 起改名 `@g_*` / `@u_*`，同形）+ 11 个 `lift_*`，其中
**`@lift_dyn` 今天的身份是 C++ `extern "C"`（`lift_abi.cpp:795`；P3 起才是生成的 adapter）**、
**`@lift_stop` 的目标名是 `@lift_stop_d`**（旧名残留）⇒ 按原第 1 句“⊆ 28 符号表”，
**1,355 − 9 = 1,346 个符号无类可落**（v8 复审 MA1 实测）。
所以审计前先**排除**：

1. **跨分片 guest 函数声明**：今天的 `@lift_cc_*`（unique **1,344**）/ P2b 起的 `@g_*` / `@u_*`；
2. **生成的 IR adapter**：`@lift_dyn` / `@lift_dyn_u` / `@lift_shim_post`（§4.2 的 adapter，不是 `extern "C"` helper）；
3. **旧名残留**：`@lift_stop`（目标名是 `@lift_stop_d`；§8.2 已单列 `@lift_stop(` = 0 的 gate）。

**剩下的才是 host-boundary 符号集合**：原始 11 个里 **9 个在表内**，`@lift_dyn` / `@lift_stop` 被第 2/3 条排除
⇒ **今天 = 9 个**；P2b 目标形状 = 28 个 helper（`@lift_dyn` 变 adapter、`@lift_stop` 已改名）。过滤后，判据才是三句话：

1. **（过滤后的）`declare` 集合 ⊆ §3.7 helper 表**（所有非 `@llvm.*`、非跨分片函数、非生成 adapter 的
   `declare`）；
2. **满足谓词 P 的符号 ⊆ §3.8 的同步表**（5 个，见上表）；
3. **其余每个符号在下面这张分类表里显式落一类**——⛔ 不许“没提到”当“0 B”。

| 分类（v8 / M44） | 符号 | 同步 | 依据 |
|---|---|---|---|
| **P：双向 268 B** | `@lift_clock_ms_direct`（快路径）· `@lift_peek_direct`（快路径）· `@shim_stub` · `@lift_rep_bulk` · `@lift_host_hook` | canonical → cpu_ + cpu_ → canonical | 上表 5 行 |
| **只读：0 B** | `@lift_instr_hook` | 无 | 显式契约只读 guest GPR（下方） |
| **不经 `cpu_` / 不改 guest GPR：0 B** | `@lift_tick` · `@guest_atomic_gate` · `@lift_stop_d` · `@lift_x87_sem` · `@lift_shim_import` · `@lift_shim_reg` · `@lift_note_write` · `@lift_plugin_opcode_init` · `@lookup_entry` · `@in_stub_page` · `@callback_active` · `@u_host` · `@call_u` · `@u_to_d` · `@d_to_u` · `@entry_miss` · `@entry_miss_u` | 无 | 只查表 / 只写宿主字段 / 只写 canonical（U 体直写、x87 helper 吃 `%state`）/ 只映射状态码 |
| **由其它提交点覆盖：不占本表行** | `@guest_exception` · `@guest_exit_u` | **one-way** `canonical → cpu_` | §6.5 第 1 步；返回 `status=3` / `kLiftSeh` 后由泵接，不回到重载块 |
| | `@lift_enter` | host 边界 | §3.8 **第 8 行**（宿主 wrapper 的 2×268 B；v9 / m1 修正 v8 的“第 7 行”） |
| | `@seh_pump` · `@callback_pump` | 泵边界 | §6.1 / §4.6 的入口 + 每次 step 的 `cpu_ ↔ canonical` |

⇒ 审计口径（v9 / MA1 + MA3，写死）：§8.2 的“同步表完备性”行用 `rg '^declare .*@' …` 再排除 `@llvm.*`，
**先按上面的第 0 步过滤**（否则今天会红 **1,346 条**与 helper 无关的项；P2b 后 `@lift_cc_*`→`@g_*` 同形），
再对每个符号查上表的三类；⛔ 不用 `rg 'declare .*@lift_'`（它漏 `@lookup_entry` / `@in_stub_page` /
`@shim_stub` / `@callback_active` / `@guest_exception` / `@guest_exit_u` / `@u_host` / `@call_u` / `@u_to_d` /
`@d_to_u` / `@seh_pump` / `@callback_pump` / `@entry_miss` / `@entry_miss_u`，集合天然是 helper 表的真子集，
“⊆ helper 表”恒真、证明不了任何事）。**新增 helper 必须同批进这两张表**（R28）。
⚠ 若将来生成器把“本 `.ll` 用到的 helper 集合”写进注释头，可直接与上表做集合比对；**本设计不以
新增生成器输出为 gate**（v8 的审计只要求 `rg` 能枚举）。

**v16 / P2b 新增 16 个 D-ABI 符号（R28 同批登记，2026-12-13）**：P2b-6 的 `lift_abi.cpp` 新增
`lift_proto_callback_is_entry / _not_entry / _pump_enter / _after_call / _done / _cont_ok / _cont_fallback /
_sentinel / _is_cont / _host_ea / _cont_resume / lift_proto_fault_commit / lift_proto_clock_ms_direct /
lift_proto_peek_direct / lift_proto_host_hook / lift_proto_instr_hook`（16 个）。按上面三句话落类：

| 类 | 符号 | 同步 | 依据 |
|---|---|---|---|
| **P：2×40 B 活镜像（P2b 原型；268 B 只在 canonical 权威化之后才成立）** | `lift_proto_clock_ms_direct` · `lift_proto_peek_direct` · `lift_proto_host_hook` | canonical → cpu_ + cpu_ → canonical，**每向 40 B**（`GuestRegs` = 8 GPR + eflags + eip） | 谓词 P 的三个 fast path。**40 B 是可证的完整活集**（生成的 IR 只碰 `%st` 的 0..36，见下"同步宽度"段）⇒ 268 B 会把 canonical 里从未维护的段/x87/XMM 写进 `cpu` |
| **只读 / 0 B** | `lift_proto_instr_hook` · `lift_proto_fault_commit` | 无 / 只写 canonical | instr hook 只读 guest GPR；fault commit 是精确 fault 冷块，只提交本站状态 |
| **泵边界（0 B，不执行 guest）** | 上述 11 个 `lift_proto_callback_* / _sentinel / _is_cont / _host_ea / _cont_resume` | 无 | 回调泵只读 canonical + 写宿主计数器 / 派发；`_pump_enter` / `_after_call` 是泵的步进边界 |

**同步宽度：40 B 活镜像 = v1 的**正确**口径（v16 / M3 的更正，2026-12-13）**

- **证据 A（`%st` 的拼写面，完整）**：ON 生成的 8 份 `.ll`（留档 `.tmp/radical-aot/p2b0-v17/ll-on/`）
  里对 `%st` 的访问**全部**是 `getelementptr i8, ptr %st, i64 N`，`N ∈ {0,4,8,12,16,20,24,28,32,36}`
  （**227,702 条**，`min 0 / max 36`；part00 单独是 41,160 条，part01–07 的 max 是 32）。
  且 `%st` **没有**任何"绕过拼写面"的用法：作为调用实参 **0** 次、变量索引 GEP **0** 条、
  `inbounds`/`bitcast`/`memcpy`/`memset`/整块 `load/store` **各 0**。`%host` 的直接 GEP 只有 17 条，
  只落在 **0 / 36**。
- **证据 B（`%st` 不是段/x87/XMM 的通道）**：`%st` 是 `%cpu` 的别名，而 `%cpu` **本身**在 lifted code 里
  被大量直接访问（`52` fs_base / `128,130,132,134` x87 cw·sw·top·tag / `1664` insns，另有 1,261 条
  变量 GEP 与 5,488 处 `call … %cpu`）⇒ **lifted code 当然碰段与 x87，它碰的是真 `X86`**。
  两种形状的 `%st` 指向不同、**窗口相同**：D 体 `%st = %host+0`（= `HostCtx.state`）、
  thunk `@lift_cc_*` `%st = %cpu+0`（= `X86` 前缀）。
  ⇒ 结论要拆成两句：① `%st` 的拼写只覆盖 0..36；② **lifted code 从不接收 `&HostCtx.state`**
  （它拿的是 `X86*` 或 `HostCtx*`），canonical 只经 runtime 的 40 B 同步被读写。
- **证据 C（runtime 侧）**：v1 对 `HostCtx.state` 的写者共 **4 处、全部 40 B**：
  `protoSyncOut`（`:957`，被 `fault_commit`/clock/peek/hook/cont-resume 调）、`protoStepOnce`
  （`:1118` / `:1138`）、`lift_proto_shim_stub`（`:1179`）、`lift_proto_rep_bulk`（`:1207`）。
  唯一的 **268 B** 写者是 **P2a** 的 `lift_proto_begin`（`:1043`），ON IR 里 **0 次调用**；
  没有任何地方直接赋值 `state.s/f/x/mxcsr`（`rg` 0 命中）。
- ⇒ **把 `protoSync*` 加宽到 268 B 不是"补齐"，是 bug**：`protoSyncIn` 会把 canonical 里恒为 0
  （或陈旧）的段 / x87 / XMM / mxcsr 写进 `cpu`，直接打断 guest 的浮点与段语义。v14 §3.8 的
  "同步次数 × 268 B" 是**最终 ABI**（canonical 为权威面）的单位 —— 在 v1 形状下不成立。
- **前置条件（写死）**：只有把 canonical 提升为**权威面**（lifted code 开始经 `%st` 读写段/x87/XMM，
  且 §3.8 的提交点覆盖这些字段）之后 268 B 才有意义。那是 **P3.5/P4 的 ABI 修订**，
  ⛔ 不是 `protoSync*` 里换一个 `sizeof`。
- **守卫（加宽即红）**：`proto-dabi` 的 `M45-5/sync-width-40-not-268`（`tests/proto_dabi.cpp`）。
  它不逐字段判，而是对**非活窗口整块** `memcmp`（`X86` 的 40..267 = 228 B、`GuestState` 的
  40..271 = 232 B）⇒ **任何** > 40 B 的加宽都红（41/42 B 只碰到 `seg[0]` 也逃不掉）。
  两侧分开判：入口方向由 `lift_proto_clock_ms_direct`、出口方向由 `lift_proto_fault_commit`
  （它**只**做 cpu → canonical，没有入口同步）。实测 2026-12-13（把 `sizeof(GuestRegs)` 改成 `268u`）：

  | 变异 | 红 |
  |---|---|
  | 只加宽**入**方向 | **3** 条 |
  | 只加宽**出**方向 | **4** 条 |
  | 两向都加宽 | **5** 条 |
  | 原样 | `proto-dabi` **73/0** |

  （v16 / M3 原写"v15 目标仍是 268 B"，据此更正。）

**P2b-0 的另外两项（SEH / winmm）—— 归口与现状**

- **SEH**：`status = 3`（`kSehDispatchEa`）目前由 D 站点翻成 HANDOFF 交回宿主（`sp_seh` 的注记与
  站点注释），**没有** `@seh_pump`（`rg seh_pump src/` = 0）。按 §7 归 **P4**，⛔ 不在 P2b-0 里补。
- **winmm**：第三份 `HostCtx` + 角色登记**已落**（`aot_winmm.cpp:179` `setHostCtxRole(Winmm)`；
  `aot_feeder.cpp:24` `Feeder`）。判据都在 **pure 档**：顶层 `region-layout` 的子用例
  `winmm-disjoint` / `winmm-stack-gap`（`CMakeLists.txt:910-920`），以及
  `if(LIFT_BUILD_TESTS)` 里的 `winmm-timer-service` / `winmm-host-ui-gate`
  （`cmakeTestTier()` 把那唯一条件 if 当透明 ⇒ 仍是 pure，见 `CMakeLists.txt:2691-2713` 的注记）。
  **仍缺的读数**：ON 构建下**真 winmm 回调里**的 per-role 计数 —— 今天 boot-240/SAVE10 都是
  `roles=1`（只有主线程登记）⇒ runner 一次没跑。取证前提 = 一次会触发 `timeSetEvent` 的 run
  （音频 / 定时器路径），⛔ 不用猜的数字代替。

**v17 / P2b-0：`@lift_shim_post` 的 gate 重划（front wrapper + slow；⛔ 不是热路径优化）**

- **读数不可比**：拆分前 HEAD **344 行 = 321 真 + 14 `lock` 前缀 + 9 `int3`(尾部 padding)**
  （`p2b6/objdump-shim-post-fix.txt`）≠ 239（同一 ON 构建 14:53 的 `objdump-shim-post.txt`；+105 来自
  fprintf 诊断 thunk 2→4 + ④ 改 HANDOFF）≠ P1 的 243（`-O2` 展开版）。
  **先报“不含 trace / trace 移 noinline”的读数**，再谈 gate。
- **实际序列（两个跑次，⛔ 别混成一组）**：`save-ab-1-on.log:64`（SAVE10）的 shim-post/stub/step/ok =
  **34,188 / 34,198 / 34,162 / 34,187**；`on-boot-240.log:3240`（boot-240）的同一组 =
  **14,504 / 14,515 / 14,493 / 14,502** ⇒ 真实序列是 **⑤→③→①**，入口 ① 的份额 ≈ 0。
  ⇒ front wrapper **不是热路径优化**；它只把“入口就是 ①/②”的少数情况快速返回，其余 tail call slow
  （几乎每次）。**gate 重划 = 读法 / 可读性；总量如实报，⛔ 不是体积收益**（总量是涨的，见下）。
- **形状**：`@lift_shim_post` = front wrapper（入口 → `enter` 计数一次 → ① `next == %ret_ea` →
  ② `next == -2` → `tail call @lift_shim_post_slow`）；`@lift_shim_post_slow` = `cold noinline`，
  **完整五分类**（①/②a/②b/保留值 0/-1/③/④/⑤/64+8 上界/`sp_stop`）——③ 的 `lift_shim` 正常返回
  resume、②a 返回 halt ⇒ slow 的循环**必须重判 ①/②**。
- **属性/计数**：front wrapper 保 `noinline`（⛔ 不能被 2,258 站点内联）；`enter`/`shim-post` 只在
  wrapper 记一次；slow 的 ① 也调 `ok`（`shim-post-ok` 是金丝雀）。
- **gate**：v14 §8.2/§8.6/§7 P2b 的 `@lift_shim_post ≤100` 读作 **front wrapper ≤100**；slow 单列
  cold；**wrapper/slow/total 三者同报**。⛔ 不能把“body 挪 cold”当任意函数 ≤100 的通行证。
- **实测（2026-12-13 / win32 / RelWithDebInfo / ON 8-root / `.tmp/radical-aot/p2b0-v17/`）**：
  - **IR**（post-split ON `.ll` 留档在 `.tmp/radical-aot/p2b0-v17/ll-on/`；`lift_aot.part00.ll:520866`
    wrapper / `:520885` slow）：wrapper **18 行**、slow **71 行**。
  - **native**（`amayui-core.map` → `llvm-objdump --start/--stop`，`--no-show-raw-insn`；
    **`--stop-address` 是排他的**，所以端点取“最后一条指令的下一条”：
    wrapper `0x18049b660..0x18049b70d`、slow `0x180e9cb00..0x180e9d08c`）：
    **wrapper 38 真指令 / 42 行**（4 行是 `lock` 前缀）· **slow 314 真 / 326 行**（12 行 `lock`）
    · **total 352 真 / 368 行**；两端 int3 = 0。
    ⚠ **复现口径**：`out/` 收工后是 OFF 树（`.map`/`.dll` 已被覆盖）⇒ 复现 = 先跑 `build-on.ps1`
    拿到 ON 的 `amayui-core.map` 与 `.dll`，再按上面两个区间 `objdump`；当时的切片留档在
    `p2b0-v17/od-wrap.txt` / `od-slow.txt`（DLL mtime 15:31:48，切片 15:32）。⛔ 不要拿 OFF 树的
    `.map` 找这两个符号（OFF 里 **0** 个）。
    ⇒ **gate 通过（38 ≤ 100）**。**增长如实报（三个口径）**：objdump 行 344→368 = **+24（+7.0%）**
    （旧 344 含 9 行尾部 int3 padding）；去 padding 的行 335→368 = **+33（+9.9%）**；
    **真指令 321→352 = +31（+9.7%）**。原因：①/② 在 wrapper 与 slow 各一份 + wrapper 自己的序言/收尾。
    ⛔ **不是热路径变快，也不是体积优化**。
  - **`tail call` 在 native 上不是 `jmp`**：wrapper 有一段 `0x28` 栈帧（来自被内联的
    `@lift_proto_shim_post_enter` / `_ok` 的 trace 分支）⇒ LLVM 落成 `callq` + `addq $0x28,%rsp` + `retq`。
    每次 shim 返回多 ~2 指令（34k 次/SAVE10 级）⇒ 可忽略，但⛔ 不要把它写成“tail call 零开销”。
  - **ON 构建**：`proto-dabi: dispatches=15080 shim-post=14587 shim-stub=14597 shim-step=14561
    shim-cb=1/8 shim-post-ok=14586 shim-stop=0 ... callback-pump=0`（boot-240）；
    `dispatches=34978 shim-post=34084 shim-post-ok=34083 shim-cb=1/14`（SAVE10）⇒
    **`shim-post-ok ≈ shim-post − 1`** 与拆分前同一关系、同一量级（拆分前 boot-240 是 14,504/14,502；
    ±0.6% 来自 `timeGetTime`/`PeekMessageA` 把真墙钟喂给 guest 造成的跑次差，⛔ 不是回归）。
  - **指纹**：SAVE10 `exit 0` / `plugin-exit @ eip=00498AE4` / arena **95741880/118071024/258** /
    `survived`；boot-240 `exit 0` / `stopped @ eip=00498AE4` / arena **108595152/108595152/21** ——
    与拆分前逐字段相同（`heap_blocks` 与 `insns` 不属指纹，跑次间本就会差）。
- **pump**：④ 退回 HANDOFF 后 `@lift_proto_callback_pump` native **0**；`.ll` define = **96 行**
  （拆分前 `p2b6/ll-on-fix/…:520942-521037`；拆分后整块 +18 行 ⇒ **520960-521055**），
  **不是 444**（444 是修复前 native `objdump-callback-pump.txt`）。删 define 会与
  **§8.6 的 P2b 静态门**（`@callback_pump` 签名齐）/**§7 的 P2b 行**（`callback_pump` 路由 + 入口不匹配 ⇒ ⑤）
  冲突 ⇒ **本轮只做 `@lift_shim_post` 拆分**，泵删除留 v18。
- **判据**：wrapper/slow/total 的三联读数（`map` → `objdump --start/--stop`；DLL 无 COFF symtab）；
  `proto-rep-lifted` **19/0**、`proto-dabi` **64/0**（v17 当时；本轮加 8 条同步宽度检查后 **73/0**，
  见 §3.7 的"同步宽度"段）；OFF `out/aot` vs `p2a/offgen2` **12/12 SHA-256**
  （part00 = `9C9B4B76…28A51779`）+ OFF `.ll` 的 proto 符号 **0**；boot-240/SAVE10 指纹。
- **不在本轮**：2×268/SEH/winmm（P2b-1/P4）；P3.5 全热函数 rollout。

- **`@lift_rep_bulk` 为什么漏不得（B18 的硬证据，静态可复现）**：快路径的写回**全靠 helper 已写进
  `HostCtx.cpu`**——合并点 `st_done_` 的第一条动作是 `invalidateRegs()`（`lift_gen_emit.cpp:6079-6080`），
  它把块内缓存作废、让后续 `loadReg` 从 canonical 重读；而慢路径在 `done` 之前是 `flushRegs()`
  （`:6076`）+ `:6079-6080` 重载。⇒ canonical 不更新 ⇒ 重载到**调用前**的 ECX/EDI（`movs` 的 ESI），
  `rep movs/stos` 的整段完成在寄存器面上形同未做（数据面已搬、寄存器面回退 ⇒ 后续指令按旧 ECX 继续跑）。
  这不是冷路径：04 的 3,566/3,572 里 **rep 占 1,249 个 `%st` store**（`04:355-356`），在 boot / 加载路径上。
- **`@lift_host_hook` 为什么漏不得**：`emitHostHookCall` 是 `syncBeforeHostCall()` → `call` →
  `invalidateRegs()` + 六位 flags 回 `FromBase`（`lift_gen_emit.cpp:3157-3172`）⇒ 后续块内 `loadReg(0)`
  从 canonical 重读。recovery 的 `EAX=0` 是 boot 能过 MessageBox 的那一步 ⇒ canonical 不更新 ⇒
  **recovery 静默失效**（R3 的失败症状）。skip-logo 那条读 EAX / 写 guest 内存同形。
- **`@lift_instr_hook` 的显式契约（v7 / B18，写死）**：**只读 guest GPR**——⛔ 不写 `cpu.r[]` / eflags /
  esp / eip；允许写 guest 内存（scriptlet 的单槽重定向）与宿主计数器。因此它 **0 B 同步**，并且发射器在
  注入点**不** `invalidateRegs()`（`lift_gen_emit.cpp:4781-4785`）——这与 host hook 的写法相反，**不是笔误**，
  是上面这条契约的落点。**若哪天它开始写 guest GPR，必须同时**：(a) 改本节这一行，(b) 在注入点补
  `invalidateRegs()`，(c) 把 `shim_bytes` 的 `@lift_instr_hook = 0` 改成 2×268。
  P2b 的可执行判据见下（调用前后 canonical 的 8 GPR + eflags + esp + eip 逐字节相同）。
  ⚠ **别把 04 的 `hook 3` 当成它的同步成本**：那 3 个 store 是注入点**前面**那次
  `flushRegs()`（`lift_gen_emit.cpp:4778`，为紧随其后的 shim 调用做的）——`@lift_instr_hook` 自己被
  注入在 flush **之后**、shim 调用**之前**（`:4781-4785`），它自己**一条 store 都不发**。
  （`@lift_host_hook` 那边 `syncBeforeHostCall()` 在块入口、tick=0 且无脏寄存器 ⇒ 也是 0 条，
  见 `:3158` 的注释；它的新成本只有 §3.7 表的 2×268 B。）

- **为什么是 `cpu_` 双向、而不是把叶子改成读 canonical**：`liftClockMsShimFast` / `liftPeekShimFast`
  是 `timeGetTime` / `PeekMessageA` **唯一一份**执行体（`lift_abi.h:251-252` / `:321`；用户裁决 #5
  明示保留快路径），把它们改成吃 canonical 等于**复制一套 shim 语义**，也违背 AGENTS §12.8-1。
  ⇒ 同步放在 helper 的入口 / 出口，叶子一行不改。
  **v7 / B18 对 `@lift_rep_bulk` / `@lift_host_hook` 是同一条理由**（也是为什么**不**选“把签名改成吃
  `%state`”那条路）：`repBulkTry` / `repBulkExecute` 的签名是 `X86&`、且**闸门要读** `cpu.mem->safeMode()` /
  `committed()` / `cpu.df()`（`exec_string.cpp:138-199`）；`lift_host_hook` 读 `cpu.mem` 与 `cpu.eax()`。
  把它们改成吃 `%state` 要么把 `rep_bulk.h` 的接口整体迁走（第二套闸门），要么再传一个 `%mem` 参数并
  在 helper 里重建一个 `X86&` 视图（别名 / 生命周期风险）——**两种都比 536 B memcpy 更贵、更容易分叉**。
  ⇒ **保留 `cpu_` + 双向同步**；代价用 `shim_bytes` 量（下方 bullet）。
- **`@lift_rep_bulk` 的 2 次单向同步是新增成本，必须量（【未证实】）**：每个**执行**的快路径多 536 B
  memcpy（入口 1×268 + 出口 1×268）；对 `rep movsb` 大块可忽略，对 `ECX=1` 的小块则是纯税。P2b 用 `shim_bytes` 按来源量
  （`@lift_rep_bulk` = **2 次单向同步/次**）；**若读数表明它落在热路径**，处置不是“去掉同步”（那是 B18 的静默错值），
  而是把 `rep` 快路径整体迁到 `%state`（= 一次显式接口修订，走 §3.2 的 ABI 修订口径），并**同时**删掉这一行。
- **窄同步的精确最小集（v9 / P1；写死为“被否决的选项”；v10 / m4 修正归因）**：`repBulkTry` →
  **`repBulkPlan`**（`:149` 读 **ECX**（`n = cpu.ecx() * size`）、`:162` 读 **DF**、`:180-190` 读
  `cpu.mem->safeMode()` / `committed()`）+ **`repBulkExecute`**（`:90` 读 EDI / `:91` 读 ESI（仅 `Movs`）/
  `:93` 再读一次 DF（方向）/ `:114` 读 EAX；`:121-128` 写 **ECX / EDI**（`movs` 另写 ESI，`stos` 不写））。
  ⇒ 最小正确集 = **ECX/ESI/EDI/EAX/EFLAGS（20 B 进）+ ECX/ESI/EDI（12 B 出）= 32 B/次**（ECX 的读在
  **plan**，不在 execute；⛔ 不要把 20 B 全归给 `:89-133`）。**「只同步 ECX/ESI/EDI」= 24 B 连语义都不够**
  （漏 EAX/EFLAGS 读；P1 的 `repsite_narrow` 读数 = 6 load + 6 store / 24 B 每向，只是形状对照，不是可用方案）。
  P1 的整块读数：**536 B 拷贝 / 1,072 B 流量（两向各 268 B；`-O2` 是 2 次 `memcpy`）** ⇒ 整块是最小正确集的
  **≈17×**（536/32）。**选择（写死）= 整块 2×268 B**：`repBulkTry/Plan/Execute` 的接口是 `X86&`、闸门读
  `cpu.mem`，收窄到 20/12 必须同时把这条 helper 迁到 `%state`/`%mem`（第二套闸门 + 别名风险）⇒
  **不是“顺手收窄”，是一次显式 ABI 修订**。触发条件（唯一）：**P2b** 的 `shim_bytes` 证明 rep 快路径在热路径
  （`04:355-356` 的 1,249 个 `%st` store 站点）⇒ 单开 ABI 修订、按 **20/12** 做，并**同时删掉 §3.7 的 rep 行**
  （⛔ 不保留两套）。
- **同步的落点**：`HostCtx.cpu`（非空，`prepare` 断言）→ `X86&`；两侧 0..267 同布局（§3.1）
  ⇒ 一次 268 B `memcpy`（`state → *cpu`）+ 一次 268 B（`*cpu → state`），pad 不参与语义。
- **慢路径（gate 失败 / trace / 登记降级）不执行任何东西**：`@lift_shim_import` / `@lift_peek_direct`
  返回槽值、`@lift_shim_reg` / `@lift_clock_ms_direct` 返回 `regv` ⇒ **0 B 同步**；
  这些 `%next` 走 ③（`@shim_stub` 自己同步）或 ⑤（`@lift_dyn` 的 callee 入口从 canonical 重载，
  而 canonical 在 call site 已提交；M42 的降级路径用 `@lift_enter`，同一口径）⇒ 不需要在返回前补一次。
- **单测（P2b gate；v7 / B18 扩到 4 组，v8 / M45 把期望改准，⛔ 不能只测 clock/peek）**：每条都先把 canonical
  与 `cpu_` 的**同一字段**设成**不同**值，调 helper，再断言 canonical 等于**helper 写完的值**（⛔ 不是调用前的值）：
  1. `@lift_clock_ms_direct` / `@lift_peek_direct` 快路径 ⇒ canonical 的 **EAX/ESP/EIP** 是叶子后状态（入口同步
     生效）。peek 的 `kLiftHalt` 情形：断言**返回 `kLiftHalt` 且 `cpu_.running == false`**；`running` 只在
     `cpu_` 上，**`%GuestState` 没有这个字段**（§3.1 的 272 B）⇒ ⛔ 不要写“canonical 也是 `running=false` 的那份”。
  2. **`@lift_rep_bulk`**（`stos`）：canonical ECX/ESI/EDI 置 **`count`** / `a` / `b`、`cpu_` 置另一组 ⇒ 快路径
     返回 true 后，canonical 的 **ECX == 0**、**EDI == `b ± n`**、**ESI == `a`（不变）**——`stos` 只推进 EDI
     （`exec_string.cpp:119-128`；`:123/:126` 的 ESI 更新包在 `in.op == Op::Movs` 里）。
     **`n` 是字节数 = `count × size`**（`exec_string.cpp:149` `n = cpu.ecx() * size`；`:122/:126` 用它推进 EDI）
     ⇒ `ECX=count, size=4` 时 EDI 走 `4·count`；**只有 `size == 1`（`stosb`）时 `n == count`**
     （v9 / m4 修正 v8 的“置 `n`”混用）。夹具建议固定 `size = 1`（`stosb`）后再用 `b ± n`，或显式按
     `count × size` 算期望。若想测 ESI 的推进，用 `movs`（则 ECX==0、EDI/ESI 各走 `±n`）。
     **⛔ 不许为了让这组变绿去改 `repBulkExecute` 的 `stos` 分支**（`stos` 动 ESI 是 guest 可见的语义错误）。
     再跑一个 lifted 夹具（`rep stosd` + 之后一条**读** ECX 的指令：`mov eax, ecx` / `push ecx` / `mov [mem], ecx`）
     确认 `st_done_` 合并块读到的是新值；**⛔ 不用 `mov ecx,1`**——那是写立即数，无论合并块是否重载，
     最终 ECX 都是 1，观察不到重载。
  3. **`@lift_host_hook(kHostHookRecovery, host)`**：先 **`resetHostHookState(false)`**（`host_hook.cpp:46` 的
     `if (st.recovery_checked) return;`；thread-local 状态可能已被前面的夹具置位），再 canonical EAX 置 `X`、
     `cpu_` 置 `Y` ⇒ 调用后 canonical 的 **EAX == 0**、`hostHookState().recovery_prior_eax == X`
     （= 入口同步生效）、`cpu_.eax() == 0`。
  4. **`@lift_instr_hook`（只读契约；v9 / MA2 补全夹具）**：只装 hook + sink **仍会空转**——`instr_hook.cpp:1596`
     的 `instrHooksActive()` 只是第一道门，进 `instrHookProbe`（`:1336`）后还有第二组门：
     `:1363` `read32(mem, kEngineSingletonGlobal, &engine) && engine != 0`、`:1364`
     `read32(mem, engine + kEngineCurOffset, &cur) && cur < kFrameCount`、`:1395-1396`
     `loadBodyPc()` / `in_body`（dispatch sink 那条）。夹具必须写全三步：
     ① **装 sink**：`instrHookAddSink` 一个 **`wants_dispatch = true` + `on_dispatch`** 的 `InstrHookSink`
     （只有 `on_hits` 不给 `on_dispatch` **不会**让 `g_active` 变真，`instr_hook.cpp:818/825`），
     或 `instrHookAddEx` 一条 entry 并断言返回 **`handle != 0`**（或 `err == nullptr`；失败时
     `err == "no_injection"`——`no_injection` 只是**错误串**，不是可比较常量：`instr_hook.h:204`、
     `instr_hook.cpp:841-846` 的 `fail()` 返回 **0u** 并写 `*err`；`injection_sites` 缺省 1，
     `:243`；`:1164` 才置 0）；
     ② **铺 guest 内存**：`kEngineSingletonGlobal → engine` + `engine + kEngineCurOffset → cur < kFrameCount`
     + 一个 frame（`frame + kFrameBodyBaseOffset = body`、`frame + kFramePcOffset = pc`，`0 < pc − body ≤ 16 MiB`）；
     ③ **断言 probe 真跑了**：`InstrHookStatus st; instrHookStats(handle, &st) && st.hits >= 1`
     （`instr_hook.h:231`；⛔ v8 的 `instrHookStats().hits` **不存在**）或 sink 的 `on_dispatch` 计数 ≥1，
     再断言调用前后 canonical 的 8 GPR + eflags + esp + eip **逐字节相同**。
     ⛔ 只装 hook + sink 不铺 frame ⇒ 在 `:1363` 早退、断言依旧恒真（这正是 M45-4 要堵的空转）。
  这 4 组是 B17 + B18 的可执行判据；⛔ 只测第 1 组就把 B18 又漏掉一次。**M45 的 4 组必须在 P2b gate 真正落地前
  按上面的期望改**；若实现正确但测试红，先查测试，⛔ 不要改叶子去迎合测试。
- **与 `@lift_enter` 的 2×268 B 是两件事**：那条是**函数边界**（§3.8 的 host 边界行），
  这条是**helper 站点**（shim / rep / host hook）；`shim_bytes` 只数这一条（§8.3），⛔ 不要合并成“一次”。
**shim helper 的返回语义（B15：五分类，顺序固定）**：shim helper 仍返回 i32“next EA”，但它有五种语义，
D 调用点**不得**用 v4 的四路映射（`其它 ⇒ @callback_pump` 会把桩 EA / 槽原值都误当回调 ⇒ 响停）。
v5 把这五类集中到**生成的 IR adapter `@lift_shim_post(host, mem, next, ret_ea)`**（一个函数一次，⛔ 不在每个 shim 站点内联）：

| # | `%next` 的语义 | 动作 | 证据 / 备注 |
|---:|---|---|---|
| ① | `%next == %resume` | 返回 `{0,0}`；D 调用点作废本地缓存、`br %bb_<resume>` | 今天的 `emitCallReturnCheck` 同一判据（`lift_gen_emit.cpp:4645-4658`） |
| ② | `kLiftHalt` / `kSehDispatchEa` | `kLiftHalt` ⇒ 返回 `{1, 0}`（detail 不承载 EA；host 读 `stop_why`）；`kSehDispatchEa` ⇒ 返回 `{3, next}`，由 D 调用点调 `@seh_pump` | `kSehDispatchEa` 由 `RaiseException` / `RtlUnwind` shim 写入（`kernel32_bootstrap.cpp:1067/1086`） |
| ③ | **桩页内且 `byStubEa(%next)` 有定义** | `%next = call i32 @shim_stub(host, mem, %next)`，**回到 `@lift_shim_post` 的开头重新分类**（有界循环，≤8 次；`@shim_stub` 返回 `kLiftHalt` 也算 ②） | `lift_abi.h:243-246` 的 ①；`aot_run.cpp:804-822` 的第六段；`lift_shim_reg` 命中返回 `def->stub_ea`（**代码** `lift_abi.cpp:499-507` / `:521-525`；`lift_abi.h:275` / `:289` 只是契约**注释**） |
| ④ | **`@callback_active(host)` 为真**（只判“有活动帧”，**不判入口**；v6 / M39） | `%r = call %GuestRet @callback_pump(host, mem, %next, %ret_ea)`，原样返回（**入口**再校验 `%next` 是不是当前回调入口；**不匹配 ⇒ 降级成 ⑤ 的一次派发**（miss 才响亮停），v7 / M42，§4.6） | 两条机制：`GuestCallStack`（`guest_call.h:37/44-46`）与 `cpu.shim.callback`（`kernel32_string.cpp:716-738` / `849-850`）；入口判据 `guest_call.h:57`（只有 `currentApi()`）+ `x86.h:89-94`（`callback_ea`） |
| ⑤ | 其它 guest EA（`lift_shim_*` 的 ②“槽原值” / `regv` 回退 / 未命中） | `%r = call %GuestRet @lift_dyn(host, mem, %ret_ea, %next)` **一次**；miss ⇒ `@entry_miss` 响亮停。**v7 / M42**：④ 的入口不匹配也回到这一行的语义（runtime 侧用**已安装的 `@lift_enter` 函数指针**做同样的一次派发，⛔ 不新增安装点，§4.6 / R21） | `lift_abi.h:243-246` 的 ②；§4.2 的 ladder |

**`@lift_shim_post` 的形状（v9 / P1，写死）**：它是**生成的 IR adapter**（一个 `.ll` 一份），但在 `-O2` 下
`it < 8` 的有界循环被**完全展开**成 **243 指令 / 71 控制转移 / ≈1 KB**（win32 `llvm-objdump`；P1 §3）。
调用面 = **每个 shim 站点返回后**（04 的 2,258 个 shim 站点）⇒ 不写死形状就是 code-size 风险。

- **写死形状（v17 起是两个 define；v9/P1 的单函数已被 v17 取代）**：
  - `@lift_shim_post` = **front wrapper**，属性 **`noinline`**（⛔ 不是 `cold`；2,258 个站点不许内联它），
    只做 `enter` 计数一次 + 入口 ①（`%next == %ret_ea`）+ 入口 ②a（`%next == -2`）+ `tail call` slow；
  - `@lift_shim_post_slow` = **`cold noinline`**，**完整五分类**；③ 的“重新分类”保留为 **真循环**，
    循环头带 `llvm.loop.unroll.disable`（或让上界来自一个不透明值）⇒ ⛔ 不许让 `-O2` 把它展开成
    8 份分类链。**备选（若 LLVM 仍展开 / 超预算）**：把重分类改成**一次** `switch`（按 `%next` 的类别）
    + 尾派发，五分类语义仍只有一份，⛔ 不复制第二份五分类语义。
- **gate（P2b；v11 明确不是 P2a；v17 重划）**：`llvm-objdump -d` 里 **front wrapper**
  `@lift_shim_post` 的指令行数 **≤ 100**；**slow** `@lift_shim_post_slow` 单列 `cold`；
  **wrapper / slow / total 三者同报**（v17 实测：**wrapper 38 / slow 314 / total 352 真指令**
  = 368 objdump 行，见本节 v17 段的实测表）。
  （P1 当前 **243 指令 / 71 控制转移**（展开版）；【推断】真循环约 30–40——这只是设计期望，P1 没有这个读数，
  `≤100` 的 gate 要用 P2b 发射 `cold` + `noinline` + `llvm.loop.unroll.disable` 之后的 objdump 读数说话）。
  超 ⇒ 先查 unroll 元数据 / `cold` / `noinline` 是否真的落进生成物，再考虑 switch 形状。
  ⛔ 不能把"body 挪到 cold 的第二个函数"当任意函数 ≤100 的通行证（v17 / M6）。
  **P2a 没有测这条**（只切一个无 shim 的函数，`@lift_shim_post` 根本不在生成物里）。
- **保留值的插入点写死**：`0` / `0xFFFFFFFF` / `kNotStub` 等保留值在 **②（halt / SEH）之后、③（桩页）之前**
  判“响亮停（不是 ⑤）”。P1 §3 的风险：v8 只写了“⇒ 响亮停”，**没写位置**；放在 ⑤ 之前会被 ④ 抢先
  （回调体内 `next == 0` 会进 pump），放在 ③ 之后会被 `@in_stub_page` 误判。⇒ 顺序固定为
  ① resume → ②a halt → ②b SEH → **保留值** → ③ 桩页 → ④ 回调 → ⑤ 其它。
- **③ 是“同一 D 宿主帧”**：`@shim_stub` 就是今天 trampoline 的第六段（`lift_shim_id` → `invokeById`），
  只是从“回到主循环”改成“回到调用点”；它返回后 canonical 已同步，分类重新开始。
  循环超过 8 次 ⇒ **响亮停**（shim 链打转 / 桩 EA 自指）。
- **④ 的两条机制都归 `@callback_pump`**：`GuestCallStack` 的续延哨兵由 **桩页发号**（`start()` 写进
  `[frame_esp]`），`cpu.shim.callback` 的续延 `cont_ea` 也是 `ShimRegistry` 发的桩 EA（`kernel32_string.cpp:843-852`）。
  `@callback_pump` **不比较字面量**，只用 `load i32, [state.esp]` 取当前回调帧的哨兵 / `cpu.shim.callback.cont_ea`。
- **④ 的“当前回调入口”判据（v6 / M39，写死）**：IR 侧**没有**可调用的入口判据——`@callback_active`
  只回 `GuestCallStack::active() || cpu.shim.callback.active`，而 `GuestCallStack` 今天只有
  `currentApi()`（`guest_call.h:57`）、`Frame::fn` 是 private（`:61-79`）。⇒ ④ **只按 active 分派**，
  **入口校验放到 `@callback_pump`**（runtime，在 `host` 上）。为此新增一个**只读**
  `GuestCallStack::currentFn()`（返回 `frames_.back().fn`；与 M23 要加的 `frameEspSet()` 同性质、同层）：
  ```text
  if      cpu.shim.callback.active && %next == cpu.shim.callback.callback_ea ⇒ 机制 2（EnumLocales 那条）
  else if calls_.active()           && %next == calls_.currentFn()          ⇒ 机制 1（WndProc / 枚举 / 音频 fill）
  else ⇒ **⑤ 降级**（v7 / M42）：%r = <已安装的 @lift_enter 函数指针>(host, mem, %ret_ea, %next) 一次；
           miss ⇒ 响亮停（@entry_miss 已点名 EA）；命中 ⇒ 原样返回 %r（= ⑤ 的语义）
  ```
  ⛔ 不在 IR 里加 `@callback_matches(host, next)` helper：那要多一条 host 调用、多一条 §8.2 签名，
  而 IR 只需要知道“有回调”；入口一致性是 runtime 的冷路径校验。
- **为什么“不匹配”不能直接响停（v7 / M42）**：`calls_.active()` 在**整个回调体执行期间**都是真
  （`frames_.push_back` 在 `guest_call.cpp:54`，只在续延 `resume()` 的 `:90` / `:139` 弹），而回调体
  （WndProc / DDraw 枚举 / 音频 fill）里的每一次 `call [IAT]` 都发生在 `active() == true` 下。于是
  “guest 改写了 IAT 槽后间接调用”“`@lift_shim_reg` 的静态候选被运行期闸门否掉”这类**合法**站点只要
  落在回调体内，就会先命中 ④ ⇒ v6 的入口校验把它变成 `AotStop`——那不是用户裁决 #2 允许 crash 的几类
  （setjmp / longjmp / iret / obfuscation / overlay），是普通 call。⇒ 不匹配必须回到 ⑤ 的**一次派发**。
  ⛔ **不许两边都写**（v6 的另一半“⑤ 只在没有活动回调时可达 + 计数器”是**另一个**选项；v7 选前者，
  因为 ⑤ 的输入是真实存在的契约面：`lift_abi.cpp:471/476`、`:507` 的 `gate.value`、`:530` 的 `regv`、
  `:624` 的槽值）。命中频率用新计数器 `callback_not_entry` 量（§8.3），读数见 §6 / §12。
- **为什么用 `@lift_enter` 而不是 `@lift_dyn` 做这次降级**：`@callback_pump` 是 **runtime C++**
  （它在 `host` 上跑、用 R21 安装的 `@lift_enter` 函数指针进入生成物）。`@lift_dyn` 是**生成 IR 的
  adapter**，runtime 引用它要么加**第二个**安装点（与 R21 同形的纯税）、要么直接引用生成符号
  （⛔ 违反 R21）。`@lift_enter` 的语义与 `@lift_dyn` 在这条路上**逐位相同**：kind 0 ⇒
  `%fn(host, mem, %ret_ea)`；kind 1 ⇒ `%fn(state, mem, ea)` + `@u_to_d(host, uv, %ret_ea)`；miss ⇒
  `@entry_miss(host, ea, 2)` ⇒ `{1, …}` 响亮停。⇒ **一次派发、不插回 CFG、不制造 resume**。
  （若实现者坚持用 `@lift_dyn`：语义等价，但**必须**新增一个与 R21 同形的安装点；那是 **P2b** 的实现选择，
  ⛔ 不改变本节的语义判据——判据是“降级成 ⑤ 的一次派发”，不是“必须用哪个 adapter”。）
- **`%next` 是 0 / `0xFFFFFFFF` / `kNotStub` 等保留值** ⇒ 响亮停（不是 ⑤），判定位置**写死**在 ② 之后、③ 之前（见上方“形状”bullet；v9 / P1 §3 风险 2）。
- **成本（v6 按 minor 7 按来源拆；v7 / B18 再补 rep / hook 两类，⛔ 不再写“每个 shim 调用 2×268”）**：
  ③ 类 = `@shim_stub` 的 **2 次单向同步 ≈ 536 B**（`lift_shim_import` / `_reg` **自己不执行 shim**，
  所以不是 4 次）；direct clock/peek 快路径 = 2 次单向同步；**`@lift_rep_bulk` = 2 次/次**；
  **`@lift_host_hook` = 2 次/次**（**2 个注入点**：`kHostHookEas` = `0x4BA718` recovery / `0x4BAA33` skip-logo；⛔ 不要与 `@lift_instr_hook` 的 3 个 `kScriptDispatchEas` 混算）；**`@lift_instr_hook` = 0**；①②④⑤ = 0。
  这是用户裁决 #5 明示的已知成本，P5 的 typed thunk 降掉。**P2b** 起用 `shim_bytes` 实测（§8.3），
  ⛔ 不许把 rep / hook 的这 536 B 并进 `st_abi`（它们是整块 memcpy，不是 `%st` 的 GPR store）。
- **`@lift_shim_post` 是生成的 IR adapter，不是 runtime 符号**：一个 `.ll` 一份（与 `@lift_dyn` /
  `@lift_dyn_u` / `@lift_enter` 同级），由 D 调用点在 shim helper 返回后调用；它自己**不** `switch kind`
  （`@lift_dyn` 做那件事），所以 §3.2 / §5.7 的“只有三个 adapter（+ 间接 `jmp` 站点的两臂特例）
  可以 `switch kind`”仍然成立。
  `@in_stub_page` / `@shim_stub` / `@callback_active` 是 runtime helper（进 §8.2 的签名审计）。

**`@lift_enter` 是 host 与 D-ABI 的唯一接缝**：host（`AotHost::run` / feeder / winmm / 回调泵 / SEH 泵）
不直接调用 `%GuestRet` 的 D 函数指针（那要求 C++ 侧知道 kind），而是调 `@lift_enter`：
C++ 侧的签名是 `GuestRet (*)(void* host, uint8_t* mem, uint32_t ret_ea, uint32_t ea)`；
返回值是 8 B 的 `{status, detail}`。`@lift_enter` 的 IR 体：

```llvm
define %GuestRet @lift_enter(ptr %host, ptr %mem, i32 %ret_ea, i32 %ea) {
  %e    = call %LiftEntry @lookup_entry(i32 %ea)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %r  = call %GuestRet %fn(ptr %host, ptr %mem, i32 %ret_ea)
  ret %GuestRet %r
u:
  %state = getelementptr i8, ptr %host, i64 kHostCtxStateOff   ; = 0；见 §3.7 的注
  %uv = call i32 %fn(ptr %state, ptr %mem, i32 %ea)
  %r2 = call %GuestRet @u_to_d(ptr %host, i32 %uv, i32 %ret_ea)
  ret %GuestRet %r2
miss:
  %r3 = call %GuestRet @entry_miss(ptr %host, i32 %ea, i32 2)
  ret %GuestRet %r3
}
```

⇒ host 侧不再需要 `LiftFn` / `LiftEntry.fn` 的 C++ 函数指针类型；`@lift_enter` 是生成的 IR。
**v11 / v1 的接缝不变**：直接 D→D call site **不经过** `@lift_enter`（它用 specialized 签名直接 `call`）；
表项 / 间接 / 宿主 / U-D 桥 / BAIL 仍经 `@lift_enter`，此时 `%fn` 指向 **thunk（v0b）**。⇒ `@lift_enter`
的 body 形状不变，变的是“表项指向 thunk、直接站点绕过它”。

**`@lift_tick` / `@guest_atomic_gate` 的 LTO 约束**：它们必须在带 `/Ob2`（win32）的 LTO TU 里
（与现状 `lift_tick` 同一条，AGENTS §12.8-3），否则每块一次真调用会把收益吃掉；
缺省档的 `.ll` 里只有调用，机器码里应该 0 次（P6 的读数之一）。

**`%LiftEntry` 的 C++ 镜像（minor 8）**：

```cpp
struct LiftEntry { std::uint32_t kind; void* fn; };
static_assert(sizeof(LiftEntry) == 16 && alignof(LiftEntry) == 8, "");
```

`{i32, ptr}` **16 B** 的小聚合在 **Win64 不是寄存器返回**：MS x64 的规则是 1/2/4/8 字节走 RAX，
其余走**隐藏 sret 指针**（RCX）；16 B ⇒ `ptr sret(%LiftEntry)` 在前。**ARM64** 的 ≤16 B 聚合才走 `x0/x1`。
v4 写成“Win64 RAX:RDX”是错的（M31）；IR 内部仍自洽（同一 clang 降成同样的 sret）。
**v9 / P1 已用 `-O2` 实测（两 target）**：
- **Win64**：`subq $56, %rsp` / `leaq 40(%rsp), %rcx`（隐藏 sret 指针在 **RCX**）/
  `callq lookup_entry` / `movq 48(%rsp), %rax`（`fn` 在缓冲 **+8**）；
- **ARM64**：`bl _lookup_entry` / `mov x0, x1`（`kind` 在 `x0`、`fn` 在 `x1`）；
- **负对照**：`%GuestRet`（8 B）是**寄存器返回**（Win64 尾调用 `jmp`；ARM64 `w0/w1`，无 sret）
  ⇒ “不是所有聚合都 sret”。
**调用点的写法（写死）**：IR 仍是 `%e = call %LiftEntry @lookup_entry(...)` + `extractvalue`；
机器级的隐藏 sret 缓冲由 **LLVM 自己**在调用点物化（`leaq 40(%rsp), %rcx`），⛔ IR 里不要手写隐藏指针、
⛔ 不要把 `%LiftEntry` 声明成“RAX:RDX”。
**C++ 侧的签名**：`LiftEntry lookup_entry(unsigned)` 由同一个 clang 降成同样的 sret（C++ 编译器自动做），
**不是**运行期约定；`@lift_enter` 自己的 C++ 签名仍是 `GuestRet (*)(void*, uint8_t*, uint32_t, uint32_t)`
（8 B 返回 ⇒ RAX / w0/w1），**不**承担 16 B sret。`lookup_entry` 的 `kind=-1` 是 miss。
**是否拆包（`{i64 packed}` 或两次返回）仍是 P1 的开放决策**（R27 / §12）；P1 只证明 sret 是现状。
证据命令见 §11。

### 3.8 状态提交点（B11 的核心，写死）

**边界唯一真源 = canonical `HostCtx.state`**（v11 / v1：一条直接调用链内部以 live-in/out 为准，
canonical 是**最近一次边界快照**；任何 helper / 泵 / fault / BAIL 之前必须提交，见下方的 v1 例外）。
下表**只写同一块内存**，但**写入的值来源不同**，⛔ 不许混用
（v3 的 “canonical = 最近一个块入口提交的值” 与 “调用点直接传 `%state`” 就是混写）。
v5 按复审 B13 把表补全为 **8 行**：v4 的“块入口 / call site / host 边界 / 返回点”四行之外，
增加 **跨函数 `jmp` / 间接 `jmp` / U call site**（并把“块入口”改成 **callee 入口只重载**，
另单列 **fault 站点**——它不是块入口影子，见 M27 / M29）；v6 再补第 **9** 行
**shim helper 边界**（B17：在 `cpu_` 上执行叶子 / shim 的 helper 自己同步，见 §3.7）；
**v7 / B18 再补第 10 / 11 / 12 行**——`@lift_rep_bulk`（写 ECX/EDI；`movs` 另写 ESI）、`@lift_host_hook`（写 EAX）
两个**同样在 `cpu_` 上执行**的 helper，以及 `@lift_instr_hook` 的**只读零同步**契约
——共 **12 行**（§8.2 的“同步表完备性”行按 §3.7 的谓词 P 判：满足 P 的 5 个符号在这里，其余符号
在 §3.7 的完备性账里显式落 0 B / 只读 / 由其它提交点覆盖；⛔ 不是“每个 `extern "C"` 都在这张表里”）。
**v8 / m2 只调打印顺序**：把“返回点”行移到 fault 之后 ⇒ 打印序 = 计数序（返回点 7、host 边界 8、
shim 9、rep 10、host hook 11、instr hook 12），行数不变：

| 提交点 | 谁写 | 写什么（v0b / v1） | 谁读 / 为什么 |
|---|---|---|---|
| **callee 入口** | D 函数发射器（每函数一次，prologue 后） | **不写**：`canonical → SSA` 重载本函数要用的寄存器（**v0b thunk** = 8 GPR + eflags；**v1 thunk** = live-in）；**v1 的 specialized body 直接收 live-in 参数**（不从 canonical load） | callee 自己；⛔ **不继承 caller 的 SSA / 块入口值**（B13） |
| **call site** | D 函数发射器（`call` 前） | **v1 的 D→D 直接 call**：**不写 canonical**（live-in 从 SSA 摆参数）；**shim / 间接 / host / U-D / BAIL** 站点：仍先提交**本站 live-out**（v1 = live-out 集合；v0b = 全部 8 GPR + eflags + esp + eip） | callee 入口 / helper / 泵 / fault；⛔ helper 之前不提交 = 让 helper 读到 stale canonical（静默错值） |
| **跨函数 `jmp`** | D 函数发射器（`musttail` 前） | **同 call site**：v0b = 8 GPR + eflags + esp + eip；v1 = 目标 callee 的 live-in（直接目标已知）；eip = 目标 EA | 被尾跳的 D 函数入口；⛔ 不写“无额外”（B13） |
| **间接 `jmp`** | D 函数发射器（`musttail` / `@call_u` 前；站点内联 `lookup_entry` + 两臂 `switch`，§4.2） | **全部 8 GPR + eflags + esp + eip**（目标未知 ⇒ 只能按 generic thunk 的全量；kind 1 的 U 分支也要读 canonical） | 目标 callee / `@call_u`；⛔ 不写“无额外” |
| **U call site** | U 函数发射器（`@lift_dyn_u` 前） | **无需 flush**：U 体**不缓存寄存器**，每次写直接落 canonical `%state`（选项 a，写死）；`state.esp` 已指向压好的返回地址；`%ret_ea = load i32, [state.esp]`，`jmp` 用 0 | `@lift_dyn_u` 的令牌校验 / `@u_to_d`；U 侧 B13 的落点 |
| **fault 站点** | D/U 发射器（`@guest_exception` / `@guest_exit_u` 之前，**只在 fault 冷块**） | **当前**的 8 GPR + eflags + esp + eip；eip = **精确 fault EA**（`beginRaise` 的 `entry_esp` 必须是这里 push 之后的 esp） | `@guest_exception` / `Seh::beginRaise` / `GuestFaultSite`；⛔ 不是块入口值（M27）。**内存 fault 的 `@guest_fault` 没有这一步**（M41：它只有最近一次提交 + side table，§4.6） |
| **返回点**（call site 的对偶） | D callee（所有 status） | **v0b**：最终 GPR + eflags + esp + eip → canonical；**v1**：status 0 用 live-out 返回（不写 canonical），status != 0 才写 `%full_out`（异常 / 停机 / BAIL 的完整现场） | caller 读（v0b）；v1 由 live-out 返回结构承担；异常 / BAIL 的祖先帧读 `%full_out` |
| **host 边界** | runtime（`run` / feeder / winmm / 泵） | **v11 / v1**：正常 dispatch **不做** 268 B 全量拷贝（canonical 是持久真源；入口只按 live-in 取、出口只按 live-out 写）；**整块同步只在宿主边界、按方向**（`@seh_pump` 入口 1 次 / 每 step 1 次 / 每嵌套 lift 1 次、`@callback_pump`、feeder / winmm 入口、context `prepare`/收口 ⇒ **`host_bytes`**，单位 = 同步次数 × 268 B；★ **v1 实现 = 每向 40 B 活镜像**，§3.7 的"同步宽度"段）；谓词 P 的 5 个 helper 的 2 次单向同步记 **`shim_bytes`**（⛔ 不重复计入 `host_bytes`）；fault / 可观察 / BAIL 是精确或部分提交。P2a 原型是每次 `cpu_ ↔ state` 各 268 B（上界；**⛔ 不是 P2b 的 thunk**，见下方方向不变量） | dispatch 面：shim / `pumpSeh` / fault 只写 `cpu_`，IR 只写 canonical；正常 dispatch 只读 host-only 字段（`running` / `stop_why`） |
| **shim helper 边界**（v6 / B17） | runtime helper 自己（`@lift_clock_ms_direct` / `@lift_peek_direct` / `@shim_stub`） | 执行叶子 / shim **前** `canonical → cpu_`（268 B）、**返回前** `cpu_ → canonical`（268 B，含 `kLiftHalt` 分支） | `%bb_<resume>` 的重载（§4.4）读它；⛔ 少了这一条就读到**调用前**的 EAX/ESP（静默错值）；`@lift_shim_import` / `_reg` 不执行 ⇒ 0 B（§3.7 的表） |
| **rep 边界**（v7 / B18） | `@lift_rep_bulk` 自己 | 调 `repBulkTry` **前** `canonical → cpu_`（268 B）、**返回前** `cpu_ → canonical`（268 B） | `st_done_` 合并块的第一条动作是 `invalidateRegs()`（`lift_gen_emit.cpp:6079-6080`）⇒ 后续 `loadReg` 从 canonical 重读；⛔ 少了它 ⇒ ECX/EDI（`movs` 的 ESI）回到**调用前**（`rep` 的寄存器面静默丢）；`stos` 的 ESI 本来就不该变 |
| **host hook 边界**（v7 / B18） | `@lift_host_hook` 自己 | 执行 hook **前** `canonical → cpu_`（268 B，hook 要读 `cpu.eax()` / `cpu.mem`）、**返回前** `cpu_ → canonical`（268 B） | `emitHostHookCall` 之后 `invalidateRegs()` + 六位 flags 回 `FromBase`（`:3157-3172`）⇒ recovery 的 `EAX = 0` 必须已经回到 canonical，否则块内后续读的是旧 EAX（recovery 静默失效） |
| **instr hook 边界**（v7 / B18，**只读**） | `@lift_instr_hook` 自己 | **不需要**（0 B） | **不需要**（0 B）：契约 = 只读 guest GPR（不写 `r[]` / eflags / esp / eip）；发射器注入后**也**不 `invalidateRegs()`（`:4781-4785`）⇒ 块内缓存与 canonical 不会分叉。⛔ 若哪天它开始写 GPR，按 §3.7 的三步同改 |

**不混写的判据（可实现）**：

- canonical 的“当前值” = **最近一次提交点的值**。**v0b** 的 call-site 提交晚于 callee 入口的重载 ⇒
  callee 看到的总是 **call-site 值**，⛔ 不会看到块入口值（v3 的 B11 缺陷）；**跨函数 `jmp` / 间接 `jmp`
  也必须先提交再跳**，否则 callee 读到的是“上一次 call-site 的值”（B13 的静默错值）。
  **v1 的例外（写死）**：**D→D 直接 call 不提交 canonical**（live-in 参数；返回地址只写 guest 内存，
  `esp` 作为 live-in 传递，⛔ 不写 `canonical.esp/eip`），因此 canonical 在一条
  v1 调用链内部可以是**最近一次边界快照**；**但**在 **helper（谓词 P 的 5 个）/ 泵 / fault 冷块 /
  BAIL / 间接 / 跨函数 `jmp`** 之前，必须先把**本站 live-out** 提交到 canonical。⛔ 把“v1 不提交”
  推广到这些边界 = 让 helper 读到 stale canonical（静默错值，R28 的同类）。
  ⇒ canonical 是**边界真源**（在边界上必须是当前值），不是“每个 SSA 值都实时镜像”。
- **提交不是块出口 flush**（v6 / minor 2 把理由改对；v7 / minor 5 把时序改对）：对 call / guest `ret` /
  尾巴调用 / 间接控制流 / 派发 / 停机面，`blockExitGprMask` **恒 `0xFF`**（`lift_gen_emit.cpp:2745-2746`；
  只有 `Jcc` 与“单元内 imm `jmp`”会被 `--gpr-live-flush` 收窄，`:2733-2744`）；真正不能当 ABI 提交的
  两条理由是：
  ① region-SSA 的 `joinExitSkipMask` 能把槽从这次 flush 里去掉（`:2927-2930` / `:8621-8627`）——
  **抑制发生在 flush 时、不是 flush 之后**：`b_skip` 在 flush **之前**（dirty 还在）算好，
  `final_mask = exit_mask & ~b_skip`（`:8625`）交给 `flushBlockExit(exit_targets, final_mask)`（`:8627`），
  **被抑制的槽一条 store 都不发**（v7 / minor 5；v6 的“flush 之后抑制”是反的）；
  ② `eip`（+36）不在 `%st`（0..35）里，块出口 flush 根本不写它。v0b 在 `call` / `musttail` /
  间接 `jmp` 的两臂 / `@lift_dyn` / `@lift_dyn_u` / `ret` 之前**另发**一条显式提交（GPR + eflags + esp + eip；
  v1 的 specialized 路径按 live 结构）；IR-shape gate 见 §8.2。
  **helper 自己的边界同步是另一类**（不进 IR 的显式提交）：`@lift_clock_ms_direct` / `@lift_peek_direct` /
  `@shim_stub` / `@lift_rep_bulk` / `@lift_host_hook` 在自己的入口 / 出口做 2×268 B；`@lift_instr_hook`
  只读 ⇒ 0 B（= 本表的第 9–12 行；打印序 = 计数序）。
- **递归 / 嵌套没有 caller 影子**：callee 在它自己的提交点**覆盖** canonical；caller 的活在 SSA 值里，
  不受影响；callee 返回后 caller **从 canonical 重新装载**它需要的值（v0b：全部；v1：live-in/out 结构），
  **不假设** canonical 还是自己提交的值。⇒ **不需要 save/restore 影子**（这是选项 2 相对选项 1 的主要优势；
  v3 的 `@call_u` “复制进 canonical、调用、写回” 之所以危险，就是它把 canonical 当成了 caller 私有的影子）。
- **`%bb_<resume>` / BAIL 续接块 / 泵返回后的块（M34）**：块的**第一条动作**必须是 `canonical → SSA` 重载；
  这包括 `bb_fault_<ea>`（continue-execution 的 `loadContext` 已把 CONTEXT 写回 canonical）。
  任何 fault 冷块的提交只能排在重载**之后**（它 store 的是重载后的值）。⇒ 不会把 callee / 泵写好的 canonical
  覆盖回旧值。IR-shape 检查：`%bb_<resume>` / `bb_fault_<ea>` 的首个 `%st` 访问是 load；该块的 `store` 在 load 之后。
- **host 边界的 268 B 拷贝（v9 / P1 实测；v11 / v1 改口径）**：**P2a 原型**每次 `@lift_enter`
  进入前 `cpu_→state`（268 B）、返回后 `state→cpu_`（268 B）（0..267 逐字节同布局，§3.1；
  `%GuestState` 的 pad0/pad2 不参与语义）。**P2a 的成本 = 每次 host dispatch 536 B 拷贝 / 1,072 B 流量
  （536 读 + 536 写）**；win32 `-O2` 落成 **2 次 `memcpy(268)` 调用**（`movl $0x10c,%r8d` + `callq memcpy`），
  arm64 是 2 次 `bl _memcpy` —— **不是**一次 16 B 搬移，也**不是**一次 `rep movsb`。若要消掉两次
  call/ret，实现层用 `__builtin_memcpy_inline`（P1 读数：2 条 `rep movsb`，ECX=268）或手写 ldp/stp
  ——**这是实现选择，不改 ABI**。
  **v11 / v1（#66）**：正常 host dispatch **不做这两次全量拷贝**（canonical 是持久真源；入口只按 live-in、
  出口只按 live-out）；**整块 268 B 同步只在宿主边界、且按方向**：`@seh_pump` 的**入口 1 次**
  `canonical→cpu_`、之后**每 step 1 次** `cpu_→canonical`、**每嵌套 lift 1 次** `canonical→cpu_`
  （§6.1 的泵入口 / step 后 / 嵌套 lift 后；一个轮次 = 2 次；v12 文本行号 2044 / 2047 / 2057 / 2075，⛔ 不按行号引用）、`@callback_pump`、feeder / winmm 入口、context 的
  `prepare` / 收口（记 **`host_bytes`**）；**谓词 P 的 5 个 helper 的 2 次单向同步仍记
  `shim_bytes`**（⛔ 不重复计入 `host_bytes`）；fault / 可观察 / BAIL 是精确或部分提交。⇒ `host_bytes` 报
  **“正常 dispatch 0 次 + 宿主边界的同步次数 × 268 B（按 in/out 分报）”**，⛔ 不写“2×268 B/次”，
  也⛔ 不再用一个 1,072 B/dispatch 概括全部。
  **频率 = host dispatch 次数**（主循环 dispatch / feeder / winmm / SEH 泵 / 回调泵），**不是** guest call
  次数；**P2b 的“全量 host call/ret”之后**一个 guest 函数全程一次（guest `call` 是 D→D 直接调用，不再回
  宿主），迁移期（P2a / P2b 的早期）仍按每块 / 每函数派发计，报告必须写明是哪个口径。
  **分母提醒（P1）**：1.36 store/call 的分母是 **guest call**，这条是 **host dispatch** ⇒ ⛔ 不要把两者相除。
  **这是字节成本，不是 3,566 的“同量”**（M30）：3,572（纯 `%st`）/ 3,580（含 `GuestFPU` 8）是
  **store 次数**，不是字节；今天的 shim 边界只有 1 个 esp store（04 §4.3），新的 2×268 B 是**新成本**。
  **⛔ 不并进 `shim_bytes`**（那是 helper 站点，§8.3）；host 边界用独立的 `host_bytes` 读数（P2b 起实测）。
  **v13 / A1（v14 / A1 补“配对调用”）**：`host_bytes` **只**收这里的整块 268 B 同步；直接 / 配对调用点写 callee `%ins` 的副本（含 9–16 B
  临时副本）**记 `st_abi_arg_store`，⛔ 不进 `host_bytes`**（分母 / 单位都不同）。★ **v1 实现 = 每向 40 B
  活镜像**（§3.7 的"同步宽度"段）；本表的 268 B 是 canonical 权威化后的最终 ABI。
- **helper 的 2×268 B 也是一个提交点（v6 / B17 + v7 / B18，写死）**：`@lift_clock_ms_direct` /
  `@lift_peek_direct` 的快路径与 `@shim_stub` 都在 `cpu_` 上执行，**返回前必须把 0..267 写回
  canonical**（§3.7 的同步义务表）。这不是可选的诊断动作：D 调用点拿到 `%next == %resume` 后
  `br %bb_<resume>`，而该块的第一条动作是 `canonical → SSA` 重载（M34）⇒ 少了这条同步，
  `timeGetTime` 的返回值与 `esp` 就是**调用前**的旧值（静默错值，用户裁决 #5 的快路径直接失效）。
  **v7 / B18 补的两类同形**：`@lift_rep_bulk`（`st_done_` 合并块的 `invalidateRegs()`，`:6079-6080`）
  与 `@lift_host_hook`（`emitHostHookCall` 的 `invalidateRegs()`，`:3157-3172`）——它们的落点分别是
  **`rep`（#6 明示的可观察指令）**与**宿主钩子边界（= `@lift_enter` 之外的另一个 host 边界；**2 个注入点**，`kHostHookEas` = `0x4BA718` / `0x4BAA33`）**；
  `@lift_instr_hook` 只读 ⇒ **0 B**。这三条与 shim helper 一样都是**整块 268 B 的 `memcpy`**，
  **不产生任何 `%st` 的 GPR store** ⇒ `shim_bytes` 单独计（§8.3），⛔ 不并进 `st_abi`；
  ⛔ 也不要拿“#6 没列 host hook”当理由省掉同步（那会静默废掉 recovery，R3）。
- **canonical 第二副本的方向不变量（v12 / D；`p2a-review` M3，写死）**：**D 调用期间宿主对 `cpu_` 0..267 的写
  不得被任何“出口整块 `state→cpu`”覆盖**。若 D 体内有宿主路径写 `cpu_` 的 0..267（fault VEH 的 `loadContext` /
  SEH handler / shim / host hook），而出口又整块回写 `state→cpu`，这些写会被**静默冲掉**；反过来，D 体内 fault 时
  fault site 读到的是 `cpu_` 的**入口快照**。⇒ 边界同步一律**按方向**做：
  - 泵入口：`canonical → cpu_` **单向 1×268**（§6.1 的泵入口）；
  - 每次 step 后：`cpu_ → canonical` **单向 1×268**（§6.1 的 step 后）；
  - 每次嵌套 lift 后：`canonical → cpu_` **单向 1×268**（§6.1 的嵌套 lift 后：CallHandler / Transfer 两条）；
  - `@callback_pump` / feeder / winmm / context `prepare` / 收口同形；**一个 loop 轮次 = 2 次单向同步**。
  **P2a 的 `lift_proto_begin/end`（`cpu→state` 与 `state→cpu` 都无条件整块 268 B，`lift_abi.cpp:895-912`）只是
  原型上界，⛔ 不是 P2b 的 thunk 形状**：v1 的 thunk 只做 **live-in 装载 / live-out 写回**（单向、按字段），
  ⛔ 不整块回写。**过渡期（若 P2b 早期复用 wrapper）**：fault 冷块的提交必须排在回写**之后**，并报
  `fault_state_store` 非零（§12 #67(9)）。
- **call site 不带 x87/XMM（v0b）**：guest ABI 在调用边界把 x87 栈视为空（ST0 是返回值）、
  XMM0 是返回值、XMM1..7 caller-saved ⇒ 8 GPR + EFLAGS + ESP/EIP 就够。**fault 冷块也只提交 GPR+eflags+esp+eip**：
  SEH 的 CONTEXT / fault 报告不消费 x87/XMM（`seh.cpp:197-230` 的 `snapshotContext` 只取 8 GPR + eflags +
  esp + 段选择子）⇒ 不需要每块影子，也不需要为 fault 物化 x87/XMM。v1 的 live-in/out 结构才按数据流带上
  用到的 XMM/ST（§3.6）。
- **fault 站点必须精确（M27）**：`Seh::placeStructures` 用 `base = (entry_esp - kStructBytes) & ~0xF`
  **从 entry_esp 往下**铺（`seh.cpp:152-173`），若传的是块入口 esp，而 fault 发生在同一块 push 之后，
  结构区会覆盖已 push 的参数 / 当前帧。⇒ 发射器在 `@guest_exception` / `@guest_exit_u` **之前**
  发当前 esp / eip 的 store（今天的 `emitStop` 已经在 `@lift_stop` 前 `syncBeforeHostCall()`，
  `lift_gen_emit.cpp:5656-5662`）；这条只走 fault 冷块，正常路径 0 成本。
  **SSE 对齐闸门要改一处**：今天的 `emitSse` 在 `br i1 %bad` **之前**就 `flushRegs()`（`:6857-6863`）⇒
  每条对齐 `movdqa/movaps` 都付一次 flush。v5 要求把这次 `flushRegs()` **移进 `sse_bad_` 冷块**
  （只有未对齐才执行）；否则 `fault_state_store` 会在正常路径非 0，也违背 #6 的“只在 SEH 路径”。
- **`%state` 的指针相等校验保留**：`@u_host(%state)` 仍要求 `%state == &tls_ctx->state`；
  D-ABI 不再传 `%state` ⇒ 这条校验只服务 U-ABI（§4.3 / R16）。
- **v0 的 `%in` 为什么必须删**：v3 的 `%in` 是 byval 的 `%GuestState`，但 D callee 取的是
  `@guest_state(%host)`（canonical），**`%in` 在 D→D 路径上零消费者**；保留它只会造成
  “两份真源”（B11 的原始症状）。删掉后 “call-site 提交” 是唯一的交接动作，语义只有一条路径。
- **U 体直写 canonical（B13 的 U 侧，写死选项 a）**：U-ABI 函数**不做 SSA 寄存器缓存**，每个
  `mov/push/pop/call` 的写都直接 store 到 `%state`；因此 `@lift_dyn_u` 读 `[state.esp]` 时天然是当前值，
  U 侧不需要额外的 flush 点。U 是 SEH / hook 冷路径（用户裁决 #3），性能不重要；这条也避免
  “缓存与 canonical 两份真源”在 U 侧复活。**如果 P4 证明某个 U 函数必须缓存**，必须在
  `@lift_dyn_u` 前显式 flush —— 但那是 P4 的读数触发的例外，不是默认形状。

## 4. 控制转移

### 4.1 降级表

| guest | 降级 | 状态搬运 |
|---|---|---|
| `call rel32` → 已知 / 可结构化 | **D-ABI host call**（v0b：`%GuestRet @g_C(host,mem,ret_ea)`；v1：specialized） | call-site 提交（v0b）/ live-in 参数（v1）；**提交在 `call` 前**，⛔ 不靠块出口 flush |
| `call r/m` → shim 桩页 | `lookup_shim(stub_ea)` → thunk（同一 `%GuestRet` 形状） | shim 边界 2×268 B；helper 返回进 §3.7 的**五分类** |
| `call r/m` → 已 devirt | `lookup_entry(target)`：kind 0 ⇒ D-ABI call；kind 1 ⇒ `@call_u` + `@u_to_d`（D→U 桥） | 同 D-ABI / 桥 |
| `call r/m` → 未知 | **响亮停**（`entry_miss` / `AotStop::DecodeError` 点名 EA） | — |
| `jmp rel32` 同函数 | `br` | 无额外（同函数内 SSA 继续，canonical 不动） |
| `jmp rel32` 跨函数（D 函数） | `musttail`（D-ABI 同签名；v1 只在 live 结构相同时） | **同 call-site 提交**（v0b = 8 GPR + eflags + esp + eip；v1 = 目标 live-in；`musttail` **之前**）；⛔ **不是“无额外”**（B13） |
| `jmp rel32` 跨函数（**U 函数**） | **写死降级**：`%r = @lift_dyn_u(state, mem, 0, target); ret i32 %r`（B12；多一个宿主帧，冷路径可接受） | **U 体直写 canonical**（无缓存）；`jmp` 的 `%ret_ea = 0`；⛔ 不写“无额外” |
| `jmp r/m` → 可 devirt | 比较链 / `switch`：kind 0 ⇒ D-ABI `musttail`；**kind 1（U entry）⇒ `@call_u` + `@u_to_d` + `ret`**（B12：`_JumpToContinuation` 的 `jmp` 目标就是 U 根 `0x41389A`；**不是** musttail，多一帧，冷路径可接受） | **间接 jmp 的全量提交**（8 GPR + eflags + esp + eip）在 `musttail` / `@call_u` **之前**（= 站点内联的两臂，M40）；`lookup_entry` 之前不提交（它只读 target） |
| `ret` | 令牌校验（`target == %ret_ea`）→ status 0；不匹配 → BAIL\|target（完整状态） | 返回点全量提交（GPR + eflags + esp + eip） |
| `push/pop` | guest 内存 + SSA esp | 无（U 体例外：直写 canonical） |
| shim | typed thunk（P5）或显式 args 慢路径 | 仅 shim（2×268 B / 五分类） |
| SEH | **U-ABI + `seh.cpp` 状态机**（不是 landingpad）；**调用点同步 `@seh_pump`** | 仅 SEH（冷路径，全量；每次 step 前后 `cpu_ ↔ canonical`） |
| guest 回调 | `@callback_pump`：host call `g_<fn>`，续延 = 桩页发号的哨兵；**两条回调机制统一** | 仅回调边界 |
| fault | **fault 冷块精确提交**（`@guest_exception` / `@guest_exit_u`：当前 esp/eip + GPR）+ side table 精确 EA；**内存 fault（`@guest_fault`）只有 side table + 最近一次提交**（M41） | 仅 fault（正常路径 0） |

### 4.2 间接入口 ladder 与两个间接 IR adapter（B8 / B12）

**唯一解析顺序**（`@lookup_entry` 是唯一入口；IR 不自己查表）：

1. **`target ∈ [stub_page, stub_page + slots*4)`** ⇒ shim ladder（`@lift_shim_*`，见 §4.3）；
   页内但注册表没有 ⇒ 响亮停。
2. 否则 `lookup_entry(target)`：
   - `kind == 0` ⇒ D-ABI；
   - `kind == 1` ⇒ U-ABI（**D 侧只允许在 `@lift_dyn`（间接 `call`）或间接 `jmp` 站点的 kind 1 臂里
     经 `@call_u` + `@u_to_d` 桥**——同一份 helper，站点不复制 ABI，M40）；
     **`call` 与 `jmp` 两条都允许**：B12 的 `_JumpToContinuation` 就是 `jmp` 到 U 根 `0x41389A`，
     它的 `retn` 就是 Quit 的续延。v3 的“间接 `jmp` 命中 U ⇒ 响亮停”在这条路径上会**误杀 Quit**，
     v5 改成“映射后返回”，代价是多一个宿主帧（裁决 #4 接受））；
   - miss ⇒ `entry_miss` + 点名 EA，`table_misses++`。
3. **禁止**把 `target` 原样作为 next PC 返回、禁止任意 EA resume。

**`@lift_dyn`（生成的 IR adapter，D-ABI 间接 call 用）**：

```llvm
define %GuestRet @lift_dyn(ptr %host, ptr %mem, i32 %ret_ea, i32 %target) {
entry:
  %e    = call %LiftEntry @lookup_entry(i32 %target)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %r = call %GuestRet %fn(ptr %host, ptr %mem, i32 %ret_ea)
  ret %GuestRet %r
u:                                   ; D→U：只经 runtime 桥，不在 IR 里强转签名
  %uv = call i32 @call_u(ptr %fn, ptr %host, ptr %mem, i32 %target)
  %r2 = call %GuestRet @u_to_d(ptr %host, i32 %uv, i32 %ret_ea)
  ret %GuestRet %r2
miss:
  %r3 = call %GuestRet @entry_miss(ptr %host, i32 %target, i32 2)
  ret %GuestRet %r3
}
```

- **`@lift_dyn` 没有状态参数**（minor 5 的 byval 双拷贝**结构性消失**）：调用点已经按 §3.8 提交过
  call-site 值，D 分支直接进 callee；U 分支的 `@call_u` 用 canonical 作 U 的 `%state`。
- **间接 `jmp` 不走 `@lift_dyn`**：它在尾位置，优先要求真尾调用。站点发**内联**的
  `lookup_entry` + `switch kind`（**只两臂**；这是 §3.2 / §5.7 的**唯一站点级特例**，M40）；
  kind 0 分支用 `musttail call` + `ret`（签名与 caller 相同）；
  **kind 1（U entry）⇒ `@call_u` + `@u_to_d` + `ret`**（⛔ 不是 musttail：U 与 D 签名不同；
  B12 的 `_JumpToContinuation` 就是这条；多一个宿主帧，冷路径可接受）；miss ⇒ 响亮停。
  ⛔ 不出现第三臂、⛔ 不在站点复制第二份 D/U 签名（kind 1 复用 §3.7 的 `@call_u` / `@u_to_d`）。
  **B13 的提交**：`lookup_entry` 之前**不**提交（它只读 `%target`）；在 `musttail call` / `@call_u`
  **之前**必须发**间接 jmp 的全量提交**（8 GPR + eflags + esp + eip；目标未知 ⇒ 不能用 live 收窄），
  否则 callee / U 体读到的是上一次提交的值。⛔ 不要用“块出口已经 flush”代替：`joinExitSkipMask`
  能抑制它、`eip` 也不在 `%st` 里（minor 2）。
  这样普通动态 jmp 不涨宿主栈，只有 SEH 续延那一跳多一帧。
  `musttail` 被 LLVM 拒绝时退回 `tail`（用户裁决 #4），记一条读数。
- **`@lift_dyn` 只做“一次派发”**；它不把 `%target` 当 resume 插回本地 CFG。

**`@lift_dyn_u`（生成的 IR adapter，U-ABI 内部 call / jmp 用）**：

```llvm
define i32 @lift_dyn_u(ptr %state, ptr %mem, i32 %ret_ea, i32 %target) {
entry:
  %e    = call %LiftEntry @lookup_entry(i32 %target)
  %kind = extractvalue %LiftEntry %e, 0
  %fn   = extractvalue %LiftEntry %e, 1
  switch i32 %kind, label %miss [ i32 0, label %d  i32 1, label %u ]
d:
  %host = call ptr @u_host(ptr %state)          ; U→host：只在 d / miss 取
  %r  = call %GuestRet %fn(ptr %host, ptr %mem, i32 %ret_ea)
  %st = extractvalue %GuestRet %r, 0
  %ok = icmp eq i32 %st, 0
  br i1 %ok, label %done, label %map
done:
  ret i32 %ret_ea
map:
  %dt = extractvalue %GuestRet %r, 1
  %u  = call i32 @d_to_u(ptr %host, i32 %st, i32 %dt)
  ret i32 %u
u:                                              ; U→U：直接调用，状态原地
  %uv = call i32 %fn(ptr %state, ptr %mem, i32 %target)
  ret i32 %uv
miss:
  %host_m = call ptr @u_host(ptr %state)         ; miss 也要 host（entry_miss_u 的 detail）
  %u2 = call i32 @entry_miss_u(ptr %host_m, ptr %state, i32 %target)
  ret i32 %u2
}
```

- **U call site 的 `%ret_ea` 来源（B12 / B13）**：U 体**直写 canonical**（§3.8 选项 a），所以
  `call` 前 `state.esp` 已指向压好的返回地址 ⇒ `%ret_ea = load i32, [state + esp 偏移]` 是**当前值**；
  `jmp` ⇒ `%ret_ea = 0`。`0` 在 `ret` 目标里不可达（guest 不会 `ret` 到 0）⇒
  `status 0` 在 `ret_ea=0` 时不可能发生，正常返回只会走 `BAIL|target ⇒ @d_to_u` 交出真实目标。
  ⛔ 不要为 jmp 造第三个参数。U 侧没有“提交点”要补：它的每一次写就是提交（B13 的 U 侧落点）。
- U 分量的 call 站点只做 `%r = call i32 @lift_dyn_u(...)` + `%r == %ret_ea` 的本地比较；
  不等 ⇒ 把 `%r` 从 U 函数返回（上抛给调用者 / 泵）。
- ⛔ U 分量里**不直接** `call %GuestRet @g_X`；所有出站调用都经 `@lift_dyn_u`。
  这是“U-ABI 体只用 `%GuestState` + helper”的具体落点。
- **关于任务书的 `(ptr %state, ptr %mem, i32 %ea)`**：`%state` / `%mem` / `%ea` 是 U 侧的核心三参；
  `@lift_dyn_u` 多一个 `%ret_ea`，因为 BAIL 令牌校验需要“期望的返回地址”，而它不该由 U 分量
  自己判 call/jmp。仍然**没有** `%host` / `%cpu` / `%st`。

### 4.3 D↔U 的精确桥（B8 / B12 / M26）

| 方向 | 入口 | 签名 | 转换 / 返回 |
|---|---|---|---|
| D→U | `@call_u` | `i32 @call_u(ptr %fn, ptr %host, ptr %mem, i32 %ea)` | U 的 `%state` = `@guest_state(%host)`（canonical）；调用 `fn(state, mem, ea)`；返回 U 的 i32。**不需要 `%ret_ea`**（比较在 `@u_to_d`） |
| D→U | `@u_to_d` | `%GuestRet @u_to_d(ptr %host, i32 %uval, i32 %ret_ea)` | `ret_ea != 0 && uval == %ret_ea` ⇒ `{0,0}`（**normal local return**，B12 的修法）；`uval == 0` / `uval == 0xFFFFFFFF` ⇒ **响亮停**（0 不是合法续延，minor 11）；`kLiftHalt` ⇒ 1；`kLiftSeh` / `kSehDispatchEa` ⇒ 3（SEH pending，detail = 0；fault EA 在 state 里）；`kSehHandlerReturnEa` ⇒ `BAIL\|uval`（宿主先泵）；其它 raw EA ⇒ `BAIL\|uval`；`[0xFFFF0000,0xFFFFFFFF)` 的未知值 ⇒ 响亮停 |
| U→D | `@d_to_u` | `i32 @d_to_u(ptr %host, i32 %status, i32 %detail)` | status 1 ⇒ `kLiftHalt`；3 ⇒ `kLiftSeh`；`BAIL\|EA` ⇒ EA；0 不应被调用（响亮停）；其它 ⇒ 响亮停 |
| U→host | `@u_host` | `ptr @u_host(ptr %state)` | 只接受 canonical state；runtime 用 **thread-local 当前 `HostCtx*`** + 指针相等校验返回；⛔ 不许对 D 帧的旧副本调用（v1 后不存在这种副本） |
| U→D | `@lift_dyn_u` + `@d_to_u` | 见 §4.2 | 正常 D 返回 ⇒ `%ret_ea`（本地续接）；非 0 ⇒ `d_to_u` 上抛 |

**`HostCtx` 的约定（runtime 的私有布局，IR 不知道；**v5 新增类型，不是既有代码**）**：

> ⚠ 事实核查（minor 8）：今天 `rg 'HostCtx' apps/emulator-lift/src/` = **0 命中**——`HostCtx` 是
> 本设计**新引入**的类型（v4 复审 M32 的“它在 `aot_host.h` / `aot_run.cpp` 侧”是把**将来的落点**
> 说成了现状；`14-design-v5-changes.md` 的 M32 行照抄了这句，是笔误）。落点：定义放
> `aot/aot_host.h`（与 `AotHost` 同 TU 可见），`kHostCtxStateOff` 放 `aot/guest_state.h`。

```cpp
struct HostCtx {            // 每个执行上下文一份；不进 .ll
    lift::GuestState state; // 第一个字段：canonical guest 状态（U-ABI 的 %state 指这里）
    lift::X86* cpu;         // 指向**本上下文自己的** X86（主 / feeder / winmm 各一个；不内嵌）
    // … counters / shim / seh / fault / services / 本上下文的返回哨兵 …
};
static_assert(offsetof(HostCtx, state) == 0, "kHostCtxStateOff");
```

- `@u_host(%state)` 的判据是 **thread-local 的当前 `HostCtx*`** 加上 `&ctx->state == %state` 的指针相等校验；
  **命中后返回那个 `ctx`**（不是对任意 `%state` 做 `reinterpret_cast`）。`state` 放第一个字段
  **不是“只为日志方便”**：v5 的 `kHostCtxStateOff = 0` + 上面的 `static_assert` 把
  `@guest_state` 降成一条宿主偏移 GEP（§3.7），正确性押在**构建期断言**上，不是运行期猜测（M32）。
- **三份 `HostCtx` 的所有权（M36，写死）**：`AotHost` 持主上下文（`cpu` 指向 `AotHost::cpu_`）·
  `runAotFeederGuest` 的调用方（`AudioEngine` 侧）持 feeder 上下文（`cpu` 指向 `audio_cpu_`）·
  `AotWinmmRunner` 持 winmm 上下文（`cpu` 指向 `ctx_->cpu()`）。三者**各自**有 `state` / 返回哨兵 / 计数器；
  共享 `GuestMemory` / `ShimRegistry` / `Seh` 的边界按各自现有对象，⛔ 不复制 `X86`、⛔ 不共用一份 `state`。
  `@lift_enter` **P2a 原型**前 `*cpu → state`、返回后 `state → *cpu`（268 B）；**v11 / v1 的正常 dispatch 不做**
  这两次全量拷贝（只在宿主边界 / helper，见 §3.6 / §3.8），`@u_host` 的 TLS 指向**当前**那一份。
  `HostCtx.cpu` 在 prepare 时断言非空（否则边界同步无处可去）。
- **thread-local 的设 / 清（M26，写死）**：下列每个入口在**进入时**设本线程的 `HostCtx*`、**收口时**清：
  `AotHost::run` · `runAotFeederGuest` · `AotWinmmRunner::run` · `@seh_pump` · `@callback_pump`。
  嵌套泵不覆盖（同一个 `HostCtx`，设一次即可；收口只在最外层清）。`GuestFaultSite` 同样是
  **per-thread**：`thread_local GuestFaultSite g_site{}` 在 **`fault_state.cpp:17`**（`fault_state.h:42-49`
  是字段表，`:51` 是注释、`:52-53` 只是 `setGuestFaultSite` / `clearGuestFaultSite` 的**声明**——
  v5 写的“`fault_state.h:51-53` 已是 `thread_local`”是引错文件，minor 3），三个入口各自
  `setGuestFaultSite` / `clearGuestFaultSite`。
- D-ABI 的 `%host` 就是 `HostCtx*`；D 函数的边界真源是 **canonical `HostCtx.state`**（§3.8）。
- `@call_u` 不做任何状态复制（canonical 就是 U 的 `%state`）⇒ v3 的“复制进 canonical、调用、写回”
  这条**会覆盖 caller 影子**的动作**结构性消失**。

**U 分量的 fault / 停机**：走 `@guest_exit_u(state, mem, ea, kind, access) -> i32`（§6.5）；
宿主看到 `kLiftSeh` 时**不在宿主循环里兜底**——它沿 `@u_to_d` 变成 `status=3` 回到 D 调用点，
由那个还在的 D 帧 `@seh_pump`（§4.4 / §6.1）。这是 B12 与 v3 的关键差别。

### 4.4 调用点 / 返回点（D-ABI，v5 固定形状）

**调用点（v0b / v1；v11：v1 是正常路径，v0b 只走 thunk / BAIL / fallback）**：

```llvm
; ---- v1 直接 call site（callee 已知；不写 canonical）----
;   ① 把 callee 的 live-in 从本站 SSA 值摆成 %g_C_in 参数（⛔ 不写 canonical 整块）
;   ② 返回地址压栈（**写 guest 内存**，guest 可见）+ esp -= 4；新 esp 作为 live-in 参数传给 callee
;      （⛔ v1 不在直接 call 写 canonical.esp/eip；只有 thunk / 间接 / host / BAIL 站点才提交 canonical）
;   ③ %out = call %g_C_out @g_C_s(%host, %mem, %resume, %ins)
;   ④ st = %out.status；st == 0 ⇒ 把 %out 的 live-out 覆盖本站 SSA 值，br %bb_<resume>
;      st == 3 ⇒ @seh_pump；BAIL ⇒ ⑤；其它 ⇒ ret（thunk 形状）
; ---- v0b 间接 / 表项 / 宿主 / BAIL 入口（本图保留为兜底）----
; ① call-site 提交：把**本站**的 live-out（v0b = 全部 8 GPR；v1 = live-out 集合）写到 canonical
;    （类型化 GEP；esp/eip 一起）。⛔ 不许只依赖块入口提交。
;    eip 写成 %resume（只作诊断 / BAIL 的现场；callee 不读它）。
; ② 返回地址压栈（guest 可见）+ esp -= 4
%sp   = sub i32 %esp, 4
%addr = getelementptr i8, ptr %mem, i32 %sp
store i32 %resume, ptr %addr
store i32 %sp, ptr (canonical.esp)
store i32 %resume, ptr (canonical.eip)
; ③ 调用：D-ABI 直接 call；shim helper 走 @lift_shim_post（五分类，§3.7），返回同一 %GuestRet 形状
;    ⛔ 2026-12-14 起这条 **shim 形状已定为要拆掉**：见 §13（shim = 真调用 + `%ShimOut` 薄壳 + 直接在
;    `%bb_<resume>` 继续）。本节其余（直接 call / BAIL 匹配 / 返回点）不变。
;    ★ shim 站点：helper 在返回前已把 cpu_ 0..267 写回 canonical（§3.7 的同步义务，B17）
%r  = call %GuestRet @g_C(ptr %host, ptr %mem, i32 %resume)
; 或（shim 站点）%r = call %GuestRet @lift_shim_post(ptr %host, ptr %mem, i32 %next, i32 %resume)
%st = extractvalue %GuestRet %r, 0
%dt = extractvalue %GuestRet %r, 1
; ④ 分类（写死的四路）
;   st == 0            ⇒ canonical 已是返回状态 ⇒ 作废本地缓存，br %bb_<resume>
;   st == 3            ⇒ %p = call %GuestRet @seh_pump(%host, %mem, i32 %resume)
;                       按 %p 重新分类（0 ⇒ br %bb_<resume>；BAIL|EA ⇒ 走 ⑤；1 ⇒ ret %p）
;   BAIL|EA            ⇒ ⑤
;   1 / 其它            ⇒ ret %r
; ⑤ BAIL 的逐帧匹配（B12 的续延机制）。判据是**最高位**（`%st < 0`），⛔ 不是 `%st != 0`：
%is_bail = icmp slt i32 %st, 0
%t       = and i32 %st, 0x7FFFFFFF
%mine    = icmp eq i32 %t, %resume
br i1 %mine, label %bb_<resume>, label %propagate   ; 相等 ⇒ 本地续接（状态已在 canonical）
propagate:
ret %GuestRet %r
```

- **BAIL 匹配是 SEH catch 回到祖先帧的唯一机制**：`0x41389A` 的 `retn` 目标 = `0x4BB51C`；
  `@seh_pump` 把它作为 `BAIL|0x4BB51C` 返回给**最深处**的 D 调用点；那个站点的 `%resume` 不是它 ⇒ `ret` 上抛；
  每一层都做同一个 `icmp`；到“`call sub_412290` 的那个站点”（`%resume == 0x4BB51C`）⇒ 本地续接（§6.6）。
  **返回地址在静态上唯一，但递归时同一个 call site 会同时活着多帧、`%ret_ea` 相同 ⇒ 按 LIFO 最内层先匹配**
  （v5 修正 v4 的“至多一个活着的帧会匹配”，复审待点头项 2）。对正常返回与 SEH 续延，最内层都是正确的那一帧；
  若同一个 `%ret_ea` 出现**两个不同来源**的语义歧义 ⇒ 缺陷（R20），不是“多帧都匹配就随便挑”。
  匹配只认**本站点自己的 `%resume` 常量**（静态比较，不做表查找、不把 EA 插回 CFG）；
  递归同址必须有合成夹具（P3/P4，§12）。
- **不命中仍响亮停**：BAIL 的 EA 不等于本站 `%resume` ⇒ 原样 `ret` 上抛；宿主 `lookup_entry(EA)` 一次，
  miss ⇒ `entry_miss++` + 响亮停。⛔ 不把“任意 EA”当 resume。
- **成本**：每个调用点一个 `and` + 一个 `icmp` + 一个 `br`（外加 status 3 的 `icmp`）；不引入额外状态。
- **`status == 0` 时谁有效**：**v0b** 的 callee 在出口提交 ⇒ canonical 已有效，caller 从 canonical 重装；
  **v1** 的 callee **不写 canonical**（正常返回）⇒ caller 用 **live-out 结构**覆盖自己的 SSA 值，
  ⛔ **不读** canonical（它可能是调用前的值）。两种形状都⛔ 不读调用前的本地缓存。
- **`%bb_<resume>` 的第一条动作（M34；v0b / thunk / BAIL / SEH 路径）**：`canonical → SSA` 重载
  （v0b：8 GPR + eflags；v1 的 thunk 入口：live-in）；**v1 的直接 call/return 不走这个块**（它用 live-out
  参数/返回，不经过 canonical）。该块的 fault 冷块提交只能排在重载之后。⛔ 不许先 store 再 load
  （那会把 callee / 泵写好的 canonical 覆盖回旧值）。IR-shape 检查见 §8.2 / M34。
- **不再有** `ret i32 <EA>` / `bb_exit_*` / trampoline 的 `ea = next`（P3 后）。
- **`%ea` 只在 U-ABI / dispatcher / BAIL 后**；D-ABI 的 `%ret_ea` 是返回令牌，不是“从哪开始执行”。

**返回点（D callee 的所有出口）**：

```llvm
; ---- (a) generic thunk / v0b 的返回点（正常 / BAIL 共用）----
; ret 出口（正常 / BAIL 共用）
%target = load i32, [canonical.esp 指向的那一格]
; esp += 4 [+ imm16]（§3.4；guest 可见）
; 提交最终 GPR + eflags + esp + eip 到 canonical（v0b：全部）
%ok  = icmp eq i32 %target, %ret_ea
%st  = select i1 %ok, i32 0, i32 (0x80000000 | %target)
ret %GuestRet { %st, 0 }

; ---- (b) v1 specialized 的返回点（v12 / m9；正常返回 **不写 canonical**）----
%target = load i32, [<新 esp> 指向的那一格]      ; 同上：先弹返回地址 + imm16
%ok     = icmp eq i32 %target, %ret_ea
%st     = select i1 %ok, i32 0, i32 (0x80000000 | %target)
; ① 把本站 live-out（GPR/EFLAGS/用到的 XMM/ST）从 SSA 值装进 %g_F_out
; ② status/detail = { %st, 0 }；正常返回 ⇒ **不写 canonical**、直接 ret
%out = <insertvalue %g_F_out 的 live-out 载荷 + status/detail>
ret %g_F_out %out
; ③ status != 0（BAIL / 停机 / 异常）⇒ 先写 %full_out（完整现场）到 canonical，再 ret %g_F_out
```

> **本节只画形状**：v0b 的返回点（a）与 v1 的返回点（b）是两条；v1 的 live-in/out 结构见 §3.2 / §3.6，
> ⛔ 不要用本节（a）的 `ret %GuestRet` 当 v1 的形状（v12 / m9）。

- **BAIL 也必须提交完整状态**：上抛的帧不读它，但最终匹配的祖先帧 / 宿主 `lookup_entry` 要读；
  而且 `status != 0` 的“状态有效”承诺（§3.3）要求它。
- **`ret i32` 不再出现在 D 函数里**：D 只 `ret %GuestRet`（thunk）或 `ret %g_F_out`（v1 specialized）；`ret i32` 只留给 U 函数与两个 adapter（§8.2）。

### 4.5 host 侧 `@lift_enter` 调度循环（M24）

**三个 wrapper 同一形状**（`AotHost::run` / `runAotFeederGuest` / `AotWinmmRunner::run`）：

```text
prepare：本上下文向 ShimRegistry 发号一个返回哨兵（addRuntime "lift!__<ctx>_return"）；
         在初始栈顶 [stack_top-4] 写这个哨兵（不是 0xFFFFFFFF）；0xFFFFFFFF 只作防御
入口：设本线程 HostCtx*（M26）；setGuestFaultSite；**v1**：canonical 已是持久真源 ⇒ 正常 dispatch 不拷贝；
      **P2a 原型**才做 cpu_ → canonical（268 B）
loop:
  r = @lift_enter(host, mem, ctx.ret_sentinel, ea)          ; 哨兵 = 桩页发号，⛔ 不写字面量
  **v1**：正常 dispatch 不拷贝；**P2a 原型**才做 canonical → cpu_（268 B）   ; 宿主侧只看 cpu_
  switch r.status:
    0   ⇒ host_ret++；按上下文收口（主循环：正常结束；feeder/winmm：本次回调完成）
    1   ⇒ 读 cpu_.stop_why / stop_kind → AotStop；break
    2   ⇒ **响亮停**（status 2 已退役；出现即宿主 bug）
    3   ⇒ cpu_ 已同步；先泵（宿主直接调 runtime 的 `sehPump`，与 `@seh_pump` 同一实现）——
           **但 P3 之后这只会从 U-hook 的 host 入口出现**
    BAIL|EA ⇒ 若 EA ∈ {kSehDispatchEa, kSehHandlerReturnEa} ⇒ **先泵**（`@seh_pump(host, mem, ctx.ret_sentinel)`；
              ⛔ 不 lookup_entry；宿主帧没有 D 调用点的 `%resume`，用本上下文哨兵）；
              否则 lookup_entry(EA) **一次**：kind 0/1 ⇒ ea = EA，continue；miss ⇒ entry_miss++ 并响亮停
    其它 ⇒ 响亮停
收口：clearGuestFaultSite；清 HostCtx*；canonical → cpu_（若还要给上层读）
```

**写死的五条**：

1. **`kSehHandlerReturnEa` / `kSehDispatchEa` 先给泵**：它们不在表里（`0x7FFEF014/010` 高于桩页上界），
   `lookup_entry` 必然 miss；先泵是唯一正确顺序（B12）。
2. **BAIL 只查一次表**：`lookup_entry(EA)` 一次命中 ⇒ 用**同一个** EA 再进 `@lift_enter`（它自己再查一次是
   adapter 的内部实现；宿主不重复解析）；miss ⇒ 响亮停并点名 EA（`entry_miss++`）。
3. **计数器挂点**：`host_call` / `host_ret`（`@lift_enter` 前后）· `bail`（每次 BAIL 分类）·
   `entry_miss`（`lookup_entry` miss）· `seh_pump` / `pump_resume` / `pump_stop`（泵内）·
   `callback_pump` / `callback_resume`（回调泵）· `u_host_miss`（`@u_host` 校验失败）。
   全部是**观察**，opt-in、默认零成本（§8.3）。
4. **迁移期（P2a / P2b）**：P2a 生成物还是每块 `ret`（单 `define` scaffold），循环每块一次 `@lift_enter`；
   **P2b 的“全量 host call/ret”之后**，guest `call` 是 D→D 直接调用，宿主只在函数入口 / 回调 / 泵进入一次。
   `host_call` 的读数在 P2a / P2b / P3 三个口径不同，报告必须写明（§8.3）。
5. **初始哨兵（M38）**：`AotHost::prepare` / feeder 的 `prepare` / `AotWinmmRunner::prepare` 各自在
   初始栈顶写**本上下文发号的哨兵**（`ShimRegistry::addRuntime("lift","__<ctx>_return",...)` 的 `stub_ea`；
   它的 handler 是**响亮停**——正常路径不会派发到它，因为 `%target == %ret_ea` 先命中 status 0）；
   主循环 / feeder / winmm 用它当 `%ret_ea`。今天 `aot_host.cpp:310-317` 写的是 `0xFFFFFFFF`；
   v5 改成发号哨兵后，guest 一路 `ret` 到栈顶 ⇒ `%target == %ret_ea` ⇒ status 0（正常结束），
   ⛔ 不再走 `lookup_entry(0xFFFFFFFF)` 的响亮停。`0xFFFFFFFF` 只在“哨兵被踩掉”的防御分支里响亮停。

**为什么 status 2 退役**：v3 的 CALLBACK 是“宿主拿到 `detail` 去调度下一个 guest EA”。
v5 的 take_control 两条出路都在**调用点**解决（SEH ⇒ `@seh_pump`；guest 回调 ⇒ `@callback_pump`），
宿主手里没有“下一个 guest EA”；`detail` 只作诊断。保留 2 只会让“谁跑回调”重新变成两个答案（M24 的问题）。

### 4.6 回调 / feeder / winmm / fault（M4 / M15 / M23 / M26）

- **guest 回调（同步泵，B15 写死）**：shim 铺好回调帧并 `take_control`（`cpu.eip = 回调入口`），
  shim helper 返回 `%next = 回调入口`。D 调用点的 `@lift_shim_post` 在 ④ 类（**只判 `@callback_active`**，
  §3.7 / M39）调 `@callback_pump(host, mem, %next, %resume)`。**泵入口不断言 `calls_.active()`**
  （v4 的断言会让 `kernel32_string.cpp` 的 `cpu.shim.callback` 路径响停）；它接受**两条机制**，
  并在入口校验 `%next` 就是**当前**回调入口——判据 = `cpu.shim.callback.active &&
  %next == cpu.shim.callback.callback_ea`（机制 2）或 `calls_.active() && %next == calls_.currentFn()`
  （机制 1）；两者都不匹配 ⇒ **⑤ 降级：用已安装的 `@lift_enter` 函数指针做一次派发**（miss ⇒ 响亮停），
  v7 / M42；⛔ 既不停在“不匹配”上，也不把任意 EA 当回调（派发仍只走入口表）。
  ★ `currentFn()` 是**新加的只读访问器**（今天只有 `currentApi()`，`guest_call.h:57`；`Frame::fn`
  在 `:66` 且是 private）——它属于 **P2b** 的 runtime 改动，⛔ 不是“已有 API”：
  1. **`GuestCallStack`**（WndProc / DDraw 枚举 / 音频 fill 的通用回调；`guest_call.h:34-82`）：
     `start()` 把**桩页发号的续延哨兵**写进 `[frame_esp]`（`guest_call.cpp:56` 今天写的是
     `kContinuationEa = 0x7FFEF008` 字面量；v5 改成 `calls_.contEa()`，见下）；
  2. **`cpu.shim.callback`**（`EnumSystemLocalesA` 的 `__guest_callback_return`；`kernel32_string.cpp:716-738`）：
     `startGuestCallback` 把 `st.cont_ea`（`ShimRegistry` 发的真桩 EA；`:843-852`）写进 `[esp]`。
  泵的循环（写死）：
  ```text
  sync(cpu_ → canonical)
  loop (guard ≤ 256):
    if %next == %ret_ea                  ⇒ {0,0}
    if %next == kLiftHalt || !cpu.running ⇒ {1, detail}
    if %next == kSehDispatchEa || seh_.busy() ⇒ 响亮停（异常不许跨宿主回调帧；M23）
    if in_stub_page(%next)               ⇒ %next = @shim_stub(host, mem, %next); continue
    if !@callback_active(host)           ⇒ 响亮停（既不是桩、也没有活动回调 ⇒ 宿主 bug）
    if %next 不是当前回调入口            ⇒ ⑤ 降级（v7 / M42）：%r = <已安装 @lift_enter>(host, mem, %ret_ea, %next) 一次；
                                            miss ⇒ 响亮停；否则原样返回 %r（= ⑤ 的语义，⛔ 不插回 CFG）（机制 2: %next != callback_ea；
                                          机制 1: %next != currentFn()）
    %sentinel = load i32, [canonical.esp] ; = start() / startGuestCallback 写进帧槽的那个 EA
    %r = @lift_enter(host, mem, %sentinel, %next)
    if %r.status != 0                    ⇒ 响亮停（BAIL/1/3 都不许跨宿主回调帧）
    sync(canonical → cpu_)               ; cpu_.eip = %sentinel（续延桩 EA）
    %next = cpu_.eip                     ; 下一轮：桩 EA → @shim_stub；或下一个回调 / %ret_ea
  ```
  - **两条机制现在都靠“续延是桩页里的普通 shim”**：`GuestCallStack` 的续延也注册成内部 shim
    `lift!__guest_continuation`（`addRuntime`，不是导入；handler 调 `calls_.resume(cpu)` 并
    `take_control = true`；`cpu.eax` 由 `resume` 写，⛔ handler 不覆盖 `call.result`），所以回调 `ret`
    落到桩 EA 后由 `@shim_stub` 跑它，不需要 `@callback_pump` 直接调 `calls_.resume`。
    `__guest_callback_return` 保持现状（它本身就是这种形状）。⇒ **两条机制同一形状、同一类 ③**。
  - `calls_.resume` 的 false / true 判断不变（v4 这点没写错）：false = 帧栈坏 / 续延自相矛盾 ⇒
    **响亮停**（handler 置 `cpu.running=false` / `cpu.stop_why`，`@shim_stub` 返回 `kLiftHalt`，
    泵按 ② 返回 1）；true + `cpu.eip == f.ret_ea` ⇒ 收口；true + `cpu.eip != f.ret_ea` ⇒ 多回调枚举
    （`start()` 已设好下一个回调入口）⇒ 下一轮。区别只是它现在由 `lift!__guest_continuation` 的
    handler 调，不是泵直接调。
  - **`kContinuationEa` 字面量退役**（AGENTS §12.8-2）：`GuestCallStack` 持 `cont_ea`（`AotHost::prepare`
    在 `bind()` 后从 `byName("lift","__guest_continuation")->stub_ea` 取，feeder / winmm 共享同一个注册表）；
    `start()` 写它；识别一律用 `calls_.contEa()` / `calls_.frame_esp` 集合 / `@in_stub_page`，
    ⛔ 不再比较 `0x7FFEF008`。要改的旧位置（本轮实测）：
    `aot_run.cpp:186/225/772` · `aot_winmm.cpp:113/209`（**113 是实际读；111 是注释**，minor 1）·
    `guest_call.cpp:56/79` · 常量定义 `guest_call.h:37`；`pumpSyntheticEas` 的 cont 分支随回调桥删除。
- **feeder**：`runAotFeederGuest` 用同一个 `@lift_enter` wrapper（入口 EA 必须是函数起点，P2b 登记）；
  签名增加一个 **`HostCtx&`**（由 `AudioEngine` 侧持有，`cpu` 指向 `audio_cpu_`；M36），
  `return_ea` 用本上下文的发号哨兵。**入口设 `HostCtx*` / 清（M26）**。
- **winmm 第二上下文**：`AotWinmmRunner::run` 用同一个 wrapper；第二份上下文承载 guest 状态，
  **入口设 `HostCtx*` / 清**；`%ret_ea` = 本上下文的发号哨兵（`kTimerCallbackReturnEa` 常量退役，
  `beginFrame` 改成用 `ctx.ret_sentinel`）。
- **fault 的物化（M15 / M27 / M29，v5 改写）**：
  - `GuestFaultSite.state` 在**每个宿主入口**登记一次（per-thread），指向 **canonical `HostCtx.state`**。
    **不再每块提交**：v4 的“块入口影子”在 fault 发生在同一块 push 之后时会用**块入口 esp** 铺
    `beginRaise` 的结构区（`seh.cpp:152-173` 从 `entry_esp` 往下铺）⇒ 覆盖已 push 的参数 / 当前帧（M27）。
  - **只在 fault 冷块提交**：发射器在 `@guest_exception` / `@guest_exit_u` **之前**发当前
    GPR + eflags + esp + eip 的 store（今天的 `emitStop` 已经在 `@lift_stop` 前 `syncBeforeHostCall()`，
    `lift_gen_emit.cpp:5656-5662`；SSE 对齐路径在 `:6857-6863` 也先 `flushRegs()`）。
    这些块只在**真的 fault** 时执行 ⇒ 正常路径 0 store；`fault_state_store` 单独计（不是 always-on）。
    它只写 GPR + eflags + esp + eip，**不写 x87/XMM**：`Seh::snapshotContext` 只消费 8 GPR + eflags +
    esp + 段选择子（`seh.cpp:197-230`），fault 报告也只打印这些。⇒ 不落在 #6 之外的新 `%st` 汇。
  - **release 的 side table** 只负责 `host_pc → guest_ea`（每函数一张紧凑表）；fault 时用
    `host_pc` 查出**精确的 fault EA**（这条对**所有** fault 都成立）；**fault 冷块**（只有
    `@guest_exception` / `@guest_exit_u` 那条路）另外把 esp/eip 精确写进 canonical ——
    内存 fault（`@guest_fault`）**没有这一步**（M41）。
  - **`GuestFaultSite` 改成不依赖 `cpu`**：
    ```cpp
    struct GuestFaultSite {
        const GuestState* state = nullptr;   // canonical HostCtx.state
                                             //   SEH/#DE/SSE：fault 冷块刚提交的精确现场
                                             //   内存 fault ：**最近一次提交点**的值（M41）
        const uint32_t* block_ea = nullptr;  // 当前派发块（诊断）
        uint32_t stub_page = 0, stub_span = 0;
    };
    ```
    删除 `X86* cpu` / `const LiftRegs* regs` / `bool regs_aliased_cpu`。
  - **`printGuestFaultSite` 的精度分两档（v6 / M41，写死）**：从 `state` 打印 8 GPR + eflags + eip，
    从 side table 打印精确 EA。**EA 恒精确**（`block_ea` + `host_pc → guest_ea`）；寄存器分两档：
    1. **`@guest_exception` / `@guest_exit_u`**（`#DE` / SSE 对齐 / lifted 的同步 fault）：**精确**——
       fault 冷块在调 helper **之前**刚把当前 GPR + eflags + esp + eip 写进 canonical；
    2. **`@guest_fault`**（lifted 内存访问的 fault hook，**runtime-only、IR 不 declare**）：canonical
       是**最近一次提交点**的值。**提交点一律见 §3.8 的 12 行表**（v7 / minor 2：⛔ 不在这里另立一张
       “只有 call site / 返回点 / host 边界 / fault 冷块”的清单——那张旧清单漏了 shim helper / rep /
       host hook 三个边界，也漏了跨函数 jmp / 间接 jmp / U call site），⇒ 对“同一块里 `push` 之后才
       fault”的情形，最近的一次是**函数入口（上层 call-site）**的值——比 v4 的“块入口影子”**更旧**，
       不是更近。⛔ 不许把它写成“精确寄存器”。
    ⇒ v5 的“不再有‘寄存器是块入口值’的偏差”只对第 1 档成立（这一句在 v6 已改写）；
    要第 2 档也精确，得在**每次内存访问前**选点提交（新 `%st` 汇 / 新成本），那是**新的取舍**，
    不在本轮（§10 的非目标）。fault 在 **shim 内部**时，canonical 是**进入 shim 前**的值
    （shim 的现场由 shim 自己的错误面负责），EA 仍精确。
    `LIFT_FAULT_STATE=0` 只作为 A/B（关掉 fault 冷块提交）；`LIFT_FAULT_STATE=exact` **退役**
    （没有“块入口 vs 精确”的两档了）。
  - 同步 guest 故障（`#DE` / SSE 对齐）不走 `@guest_fault`，走 §6.5 的 `@guest_exception`；
    `@guest_fault(ptr %host, i32 %ea, i32 %access, ptr %state)` 是 **runtime-only** 的签名
    （`GuestMemory` 的 fault hook 调；IR 不 declare 它）。
  - `_Exit(3)` 保留为 guest fault 的退出码；有 E5 handler ⇒ SEH，否则打印 + 退出。
- **`seh_guest_boundary_` 的扫描（M23，写死）**：在 `pumpSeh` / `AotWinmmRunner::pumpSeh` 的**入口**，
  `if (seh_.busy() && @callback_active(host))` 就扫（⛔ 不再嵌在 `if (cpu_.eip == kSehDispatchEa)` 里；
  `@callback_active` 同时覆盖 `GuestCallStack` 与 `cpu.shim.callback` 两条机制）；
  用独立的 `seh_boundary_valid_` 防重复扫描，`seh_.reset()` / 新一轮 raise 时清 0。
  扫描从 `cpu_.esp()` 往上找最内层回调帧的**帧槽**（`calls_.frameEspSet()` 的 `frame_esp` 集合，
  或 `cpu.shim.callback.saved_esp - 8`；⛔ 不再比较 `kContinuationEa` 字面量）；找不到 ⇒ 响亮停
  （`UnhandledException`，“无法证明展开不跨宿主帧”）。`GuestCallStack` 为此增加一个只读访问器，
  暴露 `frames_` 的 `frame_esp` 集合；`GuestCallbackState` 的 `saved_esp` / `cont_ea` 已有。
  ⚠ 注意帧槽**不是** `saved_esp`：`startGuestCallback` 把 `cont_ea` 写在 `st.saved_esp - 8`
  （`kernel32_string.cpp:733-735`；`cpu.esp() = st.saved_esp - 8`）⇒ 判定要用 `saved_esp - 8`
  （或给 `GuestCallbackState` 加一个 `frameEsp()` 访问器，minor 6）。
  winmm 同形（它的“定时器帧返回槽 = `stack_top-24`”分支只在 `!@callback_active(host)` 时用）。
- **同步 SEH 泵的入口顺序**：`pumpSeh` 先做 M23 的边界扫描（`seh_.busy() && calls_.active()`），
  再 `seh_.step`；`kSehDispatchEa` 的 `setDispatchPending(false)` 也要在**任何** busy 路径上做
  （不再只在 `cpu_.eip == kSehDispatchEa` 时做）。

### 4.7 `musttail` / host 栈（用户裁决 #4）

- 同签名 D-ABI 的尾调用用 `musttail`（v0b：所有 D 函数同签名 ⇒ 全部可 `musttail`；
  v1：只有 live-in/out 结构逐字段相同的两函数可 `musttail`，其余走 host call + `ret`，多一帧）。
- U-ABI 与 D-ABI 签名不同，不能互 `musttail`；U 的跨函数 `jmp` 按 §4.1 写死降级（`@lift_dyn_u`）。
- `musttail` 只是实现选择；LLVM 拒绝时退回 `tail` 并记录，**不设** host 栈深度守卫。
- 不把 guest esp 映射成 host rsp：guest 栈是 guest 可见内存。
- 间接 `jmp` 的尾调用见 §4.2（内联 `switch`：kind 0 用 `musttail`，kind 1 用 `@call_u` + `@u_to_d` + `ret`），
  普通动态 jmp 不涨栈；只有 SEH 续延那一跳（`_JumpToContinuation → 0x41389A`）多一帧（冷路径）。

## 5. entry 表

### 5.1 可复算式（M18 / M19，v3 保留）

```text
5,496 = 3,813 `proc near` + 1,683 `COLLAPSED FUNCTION`      ; IDA 函数起点；0 重复 / 0 交集
      = 5,397（当前 root ∩ IDA 起点：3,778 proc + 1,619 collapsed）+ 99（35 proc + 64 collapsed）
+   2 = host hooks：0x4BAA33（skip-logo）、0x4BA718（recovery）   ; 迁移期 U-checkpoint
+   2 = SEH roots：0x513B90（handler chunk）、0x41389A（catch 续延）
= 5,500  承诺表（D-ABI 函数入口 + U-ABI hook/SEH 入口）
+   6 = SEH U-ABI 内部 entry：0x513BA4 / 0x513BAE / 0x4138A1 / 0x4138A8 / 0x4138C8 / 0x4138E0
= 5,506  物理表项（P3 的上界；不含迁移期临时行；P4 证死 6 个内部 entry 后回 5,500）
+   1 = 迁移期临时行 0x4BB412（plugin opcode init；P3 先 inline，再删）
= 5,507  迁移期物理表项（P2b/P3 之间；§5.5 / §7）
```

> **2026-12-16 C1 设计注**：5,496 / 5,506 是旧“function-only / 拆 4 个混合 U 分量到 10 entry”口径，前提是 5,496 个函数。当前 Route C 冻结在 8,331 分量模型；C1 设计的目标表是 D roots 8,327 + 4 个 U 例外组件当前 168 entry = 8,495 + N_promoted（promotion 待 C1a 测量/用户裁决）。因此 **5,506 不再适用于当前 8,331 分量模型**；详见 `docs/03-emulator/v13/c1-entry/`。4 个 U 例外按当前 4 组件 / 168 entry 保留（拆分延后）。

- **5,496 没有“3 条重复”**：复算见 §11；`3,813` 个 `proc near` 的 EA 全唯一，`1,683` 个 collapsed
  也全唯一，两个集合交集 0。05 §1 的“3,810 个唯一 EA”只是**不含 3 个 `poly:` 小函数**的口径，
  不是重复。⛔ 不要按“重复”去删 3 行 —— 那会丢 3 个真实函数。
- **5,500 是表项数**（`lift_table.inc` 一行一项），不是源码行数。
- **2 个 host hook 不是函数起点**：它们是 call resume / 块；在目标形状里可以改成 block 内 inline
  `@lift_host_hook`（§5.5），那时物理表落到 **5,504**；v5 的 P3 gate 按 **≤ 5,506** 记
  （hook 保留为 U-checkpoint），P4 证死 6 个 SEH 内部 entry 后回 **5,500**。三种收口都合法，但交付必须报
  **实际值**并写明选的是哪种（minor 12）。
- **289 个 `j_*` 导入桩 + 3 个 `poly:` 真实小函数 + 1 个 `memcpy` intrinsic** 都在 5,496 里；
  1,619 collapsed 里 `j_*` 是 **286**；`289` 与 `286` **不是**“289 = 286 + 3”。
- **B12 不增加表项**：v5 沿用同步 SEH（不是“保留 SEH 可达的 call resume”）⇒ Quit 的 `0x4BB51C`
  **不进表**，表仍是 5,506。这是选项 1 的收益；代价是 `@seh_pump` + BAIL 逐帧匹配（§4.4）。

### 5.2 SEH 的 2 + 6 内部 entry 逐项处置（B6 / B10 / B12）

| EA | 当前是什么 | 进入方式 | 处置（v5） | 证据 |
|---|---|---|---|---|
| `0x513B90` | `SEH_412290` handler chunk；`jmp ___CxxFrameHandler3` 收尾 | `seh.cpp` 设 `eip`（`SehStep::CallHandler`） | **保留为 SEH 根**（U-ABI）；**不返回**；它的 `jmp` 按 §4.1 降级 `@lift_dyn_u(...,0,target)` | 06 §3.1；`.lst` 391060-391075；`seh.cpp:410-434` |
| `0x513BA4` | `0x513B9F: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（保留，+1）**；P4 若证 `ret i32` 不指向它且 call 已本地化 ⇒ 可删 | 05 §5.2 |
| `0x513BAE` | `0x513BA9: call` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x41389A` | catch **续延** / landing pad（`loc_413551` 的 `retn` 目标）；`push 0; call _set_se_translator; …` | `SehStep::Transfer` 设 `eip`（`RtlUnwind` 后） | **保留为 SEH 根**（U-ABI） | 06 §3.2；`.lst` 30791-30820；`seh.cpp:392-407/470/545` |
| `0x4138A1` | `0x41389C: call _set_se_translator` 的 resume | U-ABI 分量内 call 返回 | **U-ABI 内部 entry（+1）** | 05 §5.2 |
| `0x4138A8` | `0x4138A3: call _set_new_handler` 的 resume | 同上 | 同上（+1） | 同上 |
| `0x4138C8` | `0x4138C8: jz` 目标（catch 续延内部） | 同分量 `jz` | **U-ABI 内部 entry（+1）**；若证无 `ret i32` 指向 ⇒ 并回 block、删 case | 07 B6 |
| `0x4138E0` | `0x4138DB: call sub_4E73EB` 的 resume | U-ABI 分量内 call 返回 | 同上（+1） | 05 §5.2 |

**结论**：2 个根 + 6 个 U-ABI 内部 entry = 8 个 entry；**P3 的物理表上界 = 5,506**。
用户裁决 #3 的“只保留 E5 的 2 个 EA”指**特殊入口**只有 2 个；这 6 个是这两个分量内部的 call resume / jz case，
**不是新增特殊入口**。
**v5 修正 v4 的保留理由（M35）**：v4 说它们能留的前提是“SEH 分量保持 coroutine 形状（`ret i32` 回调用者 / 泵）”，
但 v4 自己已经把 U 内部 `call` 的续接本地化到 `@lift_dyn_u`（§4.2）⇒ `0x513BA4 / 0x513BAE / 0x4138A1 /
0x4138A8 / 0x4138E0` 这 5 个 call resume 不再需要“回 trampoline / 回泵”；`0x4138C8` 是同分量 `jz` 目标。
它们进表的唯一理由是旧 coroutine 形状。⇒ **P3 先保留（多 6 行，安全）；P4 用 `ret i32 <EA>` 静态扫描 +
`u_jmp` 计数证明死项后回落 5,500**；`5,506` 是 P3 的**上界**，不是终值（§7 / §12）。
**v5 的差别**：这些 `ret i32` 的接收者不再一定是 trampoline，而是 `@lift_dyn_u`（U 内部 call）或
`@seh_pump` 的嵌套 `@lift_enter`（SEH 转移）；`ret_ea` 由调用方给（§4.2），所以 6 个 resume 的语义不变。
P4 若证明某个 call 已本地化且没有 `ret i32 <EA>` 指向，可按“证明死项”删，物理表回落到 5,500 ——
**v5 的口径是：P3 先保留这 6 行（`5,506` 是 P3 的**上界**，安全方向）；P4 用 `ret i32 <EA>` 静态扫描 +
`u_jmp` 计数证明它们是死项后回落 `5,500`，并把实际值写进交付。⛔ 不要在 P3 之前删它们（那会把
“还没证明”当成“已证明”）。

### 5.3 4,570 个 dynamic-only root 分类（v2 原样保留）

口径：`entry-census.json` 的 `root_neither`（从未作为任何宿主 call 的实参、也未出现在
`ret i32 <const>` 里，只能经 `lift_dyn` / 动态返回进入）。分类由 `classify_dynroots.mjs` 复算：

| bucket | 计数 | 是否已在 5,500 | 处置 |
|---|---:|---|---|
| `function-start:proc` | **1,554** | 是（在 5,496） | 保留；正常函数入口 |
| `function-start:collapsed` | **224** | 是（在 5,496） | 保留；正常函数入口 |
| `jumptable-case` | **427** | 否 | **P0 devirt** 并回 owner 函数 ⇒ 不再是**分量根**；⚠ **派发表行仍在**（P0 不改 `all_entries` / `dispatch_entries`，case EA 仍是 entry、映射到 owner）——缩表是 **P3**，⛔ 不要把 P0 的成果说成“已经缩表” |
| `addr-taken:push(SEH)` | **470** | 仅 `0x513B90`（1 个） | 1 个是 E5 根（保留）；其余 **469 个不承诺**，进入即响亮停 |
| `addr-taken:mov` | **77** | 仅 `0x41389A`（1 个） | 1 个是 E5 catch 续延（保留）；其余 **76 个**是 EH 续延，不承诺 |
| `addr-taken:data` | **1,627** | 否 | 地址被 `.data` 取过的中段/回调候选；**P3 逐个审计**：函数起点/正常回调 ⇒ 补入 5,496；否则不承诺 |
| `addr-taken:text-dd` | **115** | 否 | 同上 |
| `call-resume` | **35** | 否 | P3 host call/ret 后删 |
| `no-static-evidence` | **41** | 否 | P3 审计；无证据 ⇒ 不承诺 |

**合计 4,570**：1,778 个是函数起点（已在 5,496），2 个是 E5 根（已在 5,500），**2,790 个不承诺**：

```text
2,790 = 427 + 469 + 76 + 1,627 + 115 + 35 + 41
```

> “不承诺”= 进入即 `entry_miss` 响亮停，不是静默丢。
> P3 的判据不是“把这 2,790 全删掉”，而是“每一个都有 disposition（devirt / SEH / 证明死 / 补入 / 响亮停）”。
> 1,627 + 115 必须抽样/证明不是正常回调；发现正常回调 ⇒ 按函数起点补入 5,496。

### 5.4 61 个非根常量目标分类（v2 原样保留）

`entry-census.json` 给 **31**（`nonroot_in_ret_const`）；按 i32 字面量再算 **30**（`argliteral`）；
两者不重叠 ⇒ **61**：

| 类别 | 计数 | 明细 | 处置 |
|---|---:|---|---|
| `retconst` | **31** | 24 个 `call-resume` + 7 个 `no-static-evidence` | 含 `0x4BAA33`（skip-logo hook）+ `0x4138C8`（SEH jz）；其余逐个 disposition |
| `argliteral` | **30** | 19 个 `call-resume` + 11 个 `no-static-evidence` | 多数是 EH/catch 的 `tail call`/跳转目标；P4 分流 |
| 合计 | **61** | 43 个与某条 `call` 相邻（多数是 **noreturn** 调用）+ 18 个无静态证据 | 不允许在 P3 缩表里静默丢掉 |

### 5.5 外部入口 inventory（M11 / M19，v3 保留）

| 类别 | 代表 EA / 来源 | 在 5,496 里？ | 发现面 | 验证方式 |
|---|---|---|---|---|
| PE entry | `0x4EDBDE`（`start`，collapsed） | 是 | `closure.txt` `pe-entry` | boot；`lift_pin.h` |
| CRT 初始化表 | 函数起点（地址在 `.data`） | 是（预期；P2b 验证） | D17 `data_dd` | boot；`_initterm` shim |
| guest 线程（`CreateThread`） | shim 参数给的入口 EA | 待 P2b 验证 | `CreateThread` shim | P2b 线程路由；未证实 |
| 窗口过程（WndProc） | `0x4B92F0`（`proc near`） | 是 | 注册参数 / `.data` | WM_KEYDOWN 路由（E1） |
| 计时器 / 窗口钩子回调 | 函数起点 | 是（预期；P2b 验证） | shim 参数 / `.data` | P2b 回调桥 |
| COM / DS vtable thunk | 桩页 `0x7FFE1000..0x7FFE9000` | **否**（0 行） | `ShimRegistry` | P2b ladder；COM 路由 |
| 脚本 VM 派发点 | `0x411A6F` / `0x41284A` / `0x41346B`（`call` 本身） | **否** | `aot_hook_ea.h` | 注入 `@lift_instr_hook` |
| 插件 opcode 安装点 | `0x4BB412`（interior 表行） | 否（不是函数起点） | `mustDispatchAt` / plugin | **迁移期 +1 临时行**；P3 inline 后删（§7） |
| host hooks | `0x4BAA33` / `0x4BA718` | **否**（+2，U-ABI checkpoint） | `aot_hook_ea.h` | boot + `--skip-logo` + recovery |
| shim 桩页 | `0x7FFE1000..0x7FFE9000` | **否**（0 行） | `ShimRegistry` | 任一 Win32 调用 |
| 回调续延 | 桩页发号（旧 `0x7FFEF008` 退役） | **否** | `guest_call.h` | EnumSystemLocalesA 路由（E4） |
| 音频 feeder | 引擎给的 `entry_ea`（函数起点） | 是（预期；P2b 登记） | `aot_feeder.cpp` | 音频 fill 路由 |
| winmm 第二上下文 | 同上（第二上下文） | 是（预期；P2b 登记） | `AotWinmmRunner` | winmm 路由 |
| SEH 根 | `0x513B90` / `0x41389A` | **否**（+2） | `seh.cpp` | Quit 路由（E5） |
| 进程退出 | `ExitProcess` shim | — | shim | Quit / exit |

> 每一类都要在 P2b/P3 的 gate 里有**最小复现**；没有复现的类别标“未证实”，⛔ 不能写成“已覆盖”。
> **迁移期临时行**：`0x4BB412`（plugin opcode init）当前是 interior 表行；在 P2b/P3 把它改成
> inline `@plugin_opcode_init` 之前，**物理表 = 5,506 + 1 = 5,507**（§5.1）。
> P3 的 gate 顺序固定：**先 inline 并删掉这一行，再验 5,506**；不允许“保留着临时行报 5,506”。

### 5.6 保留 / 退役清单（B10，v3 保留）

**必须保留**：

- 函数入口 EA→func（5,496）· **2 个 host hooks（迁移期 U-checkpoint）** · **2 个 SEH 根** · **6 个 SEH U-ABI 内部 entry**；
- **`kSehDispatchEa = 0x7FFEF010`**（shim `RaiseException` / `RtlUnwind` 把 `cpu.eip` 设成它，
  `@seh_pump` / `pumpSeh` 认领）· **`kSehHandlerReturnEa = 0x7FFEF014`**
  （合成 handler 帧的返回地址；`seh.cpp:423` 写、`:461` 认）；
- **返回哨兵 = 每个上下文桩页发号**（`lift!__main_return` / `lift!__feeder_return` /
  `lift!__winmm_return`；`AotHost::prepare` 写初始栈顶并用它当 `%ret_ea`，§4.5）——
  **`kContinuationEa = 0x7FFEF008` / `kTimerCallbackReturnEa = 0x7FFEF004` 两个字面量退役**（§4.6 / M38）。
- shim thunk（289 个 poly 桩 + 桩页发号）· 跳表识别（D21/D26）· 未对齐 imm32 扫描（D15/D17/D26）·
  响亮停机 · fault/SEH 边界 · 插件/钩子显式点。

**可退役**：任意 EA resume · 24,245 个 call resume entry · 1,013 个“root = 返回点” ·
~636 个跳表表项（P0 实测 70 表 / 714 项 / 636 distinct；devirt 后不再是**分量根**；旧 ~598 是 `05 §5.2` 口径）· ~2,300 个 SEH/EH 中段（只留 E5 的 2 个 + 6 个内部）·
898 个无证据中段（并入函数/证明死）· `%ea`（normal call）· 多入口 `switch`（D-ABI）·
**`kContinuationEa` / `kTimerCallbackReturnEa` 字面量**（回调桥 / winmm 改桩页发号；同步改 §4.6 的旧位置）·
`bb_exit_*` · `LiftRegs` 作为产品 ABI · `lift_tick` 在语义 IR 里（改成 `@lift_tick(host, n)`）·
每块 `%st` 物化 · **旧 C++ `lift_dyn` / `liftDynLookup`**（P3 后退役，§5.8）·
**`kSehDispatchEa` 不在本列表**（v2 §5.6 把它列入可退役是错误的，v3 修正，v5 保留）。

### 5.7 U-ABI / D-ABI 两档与迁移顺序（B8 / B9）

```llvm
; D-ABI（正常 guest 函数）
%GuestRet @g_<F>(ptr %host, ptr %mem, i32 %ret_ea)

; U-ABI（SEH 分量 / host hook）
i32 @u_<F>(ptr %state, ptr %mem, i32 %ea)

; 表项带 kind
%LiftEntry = type { i32, ptr }            ; { kind, fn }；kind: 0 = D-ABI, 1 = U-ABI, -1 = miss
```

- `lookup_entry` 返回 `LiftEntry`；**只有 `@lift_dyn` / `@lift_dyn_u` / `@lift_enter` 三个生成的
  adapter（外加**间接 `jmp` 站点**这个唯一特例，只许 kind 0/1 两臂，§3.2 / §4.2 / M40）可以
  `switch kind`**；⛔ 不在每个站点把 `ptr` 强转成另一种签名。
- **目标形状 = 4 个 U 函数 / 10 个 entry**：2 个 U-hook（单入口、内部 call 本地续接；迁移期从当前
  混合分量切出来）+ 2 个 U-seh 分量（`41389A` 5 个 entry、`513B90` 3 个 entry；保留 coroutine 形状）。
  当前这 4 个 owner 是**混合分量**（`4BA6B0` 17 / `4BA890` 143 / `41389A` 5 / `513B90` 3 = **168** 个 entry）：
  P0/P3 的函数边界恢复必须把它们切成“D 函数 + 上述 4 个 U 函数”，否则物理表远不止 5,506。
- **迁移顺序**：
  - **P1**：1 个热函数 + 1 个冷函数走 v0 原型（`%GuestRetFull`，量 280 B sret）；U-ABI 原型只做签名 / adapter 的单测；
  - **P2a**：1 个 `define`（`0x42C74E`）走单函数 scaffold（旧 ABI wrapper + canonical + 最小 adapter；**不是最终 ABI**）；
  - **P2b**：**v1 live-out** 全链路（specialized body + generic thunk；host call/ret + ladder + 回调/feeder/winmm +
    fault + 同步 SEH 的 host 边界；**删 callee 侧 `structuredRoot`**，1,446 个非结构化函数走 `%GuestRet` +
    BAIL/回退）；U-hook 先用“混合分量 + hook 单入口”的临时形状；SEH 仍走旧路径；
  - **P3**：批量切 D-ABI（**v1 + v0b thunk**，⛔ 不是“全部 v0b”）；切分 4 个混合分量；删 24,245 resume；
    先删 `0x4BB412` 行再验 5,506；
  - **P3.5**（与 P4 并行）：**v1 收口 / 全量 gate**（v11：v1 已在 P2b 引入，本阶段不引入新 ABI）；gate 见 §8.6；
  - **P4**：SEH 分量保持 U-ABI；同步 `@seh_pump` + `status=3` 路径 + Quit（§6）；
  - **P5**：shim typed ABI（用户裁决 #5）；
  - **P6**：`%cpu` / 3 个宿主偏移全 0；两目标 `.ll` diff + `%GuestState` size/align。
- `%ea` 只出现在 U-ABI / dispatcher / BAIL 后；D-ABI 的 `%ret_ea` 是返回令牌，不是入口 EA。

### 5.8 `LiftRegs` / `liftRegsView` / 旧 `lift_dyn` 的去向（minor 9）

- `LiftRegs`（36 B：8 GPR + eflags）**不再是产品 ABI**；只保留为测试/边界 DTO。
- `liftRegsToCpu` / `liftCpuToRegs` 只用于测试夹具与 shim 适配；正常 guest 函数用 `%GuestState`。
- `liftRegsView` 只作边界视图；fault/SEH 在 P2b/P4 改成 `%GuestState`（§4.5 / §6）。
- **`LiftFn`（`i32(*)(void*, uint8_t*, uint32_t)`）在 P3 之后退役**：目标形状里 host 只认
  `@lift_enter`（§3.7），D-ABI 的 `%GuestRet(*)(void*,uint8_t*,uint32_t)` 只出现在 `@LiftEntry.fn`。
- **旧 C++ `lift_dyn` / `liftDynLookup` 退役（minor 9，写死）**：
  `lift_abi.h:195` 的 `extern "C" lift_dyn(void* cpu, uint32_t ea)` 与
  `lift::liftDynLookup`（同文件 `:420-421`）在 P3 后**删除**：
  - `.ll` 里的 `@lift_dyn` 改成**生成的 IR adapter**（§4.2），与 C++ 同名的 `extern "C"` 函数
    **会在链接期重名** ⇒ P3 必须同时删/改名 C++ 那一份（`lift_dyn_cpp` 只留给迁移期）；
  - `@lookup_entry` 由 IR adapter 直接调用；`liftDynLookup` 这个函数指针安装点随之消失
    （`AotHost::run` 开头的那次安装要同步删）。
  - **判据**：`nm`/`llvm-nm` 里 `lift_dyn` 只有**一个**定义（生成的 IR adapter），且
    `.ll` 里不再出现 `declare i32 @lift_dyn(ptr, i32)` 的**旧两参**形态（v4 写成“三参”是笔误，minor 4）。
- **helper 里的 `::lift_dyn` 回退必须删掉（v6 / B17，写死）**：`lift_shim_reg`（`lift_abi.cpp:530`）与
  `lift_clock_ms_direct`（`:565`）今天的失败分支是 `return ::lift_dyn(cpu_ptr, regv);`。它有两处硬冲突：
  1. **链接期**：P3 删掉 C++ `lift_dyn` 之后，这两个 helper 直接 **undefined symbol**（`lift_dyn` 只剩
     IR adapter，而 IR 符号在 `.ll` 里，runtime 的 C++ 不能反向引用它）；
  2. **语义**：`::lift_dyn` 已经**进入目标并返回它的 next EA**，而 §3.7 的 ⑤ 会把这个返回值当
     “回退 EA”**再派发一次** ⇒ 双重派发（第二次是对一个中段 resume 查表）⇒ miss / 响停。
  ⇒ **改成 `return regv;`**（`lift_clock_ms_direct` 同样 `return regv;`），由 `@lift_shim_post` 的 ⑤
  统一派发。同步改 `lift_abi.h:276` / `:297-298` 的契约注释（它们现在写“唯一回退 = `lift_dyn`”）。
  - **P3 gate（v7 / minor 1 扩到注释面）**：三条一起跑，任何一条非 0 ⇒ 红：
    1. `rg '::lift_dyn' src/aot/lift_abi.cpp` = **0**（v6 已有）；
    2. `rg 'lift_dyn\(cpu_ptr, regv\)|lift_dyn\(cpu, regv\)|唯一回退.*lift_dyn' src/aot/lift_abi.h` = **0**
       （v6 已有前两项之一；**v8 / m1 补 `lift_dyn(cpu, regv)`**：`:297-298` 写成“**唯一**回退”+ **下一行**
       `lift_dyn(cpu, regv)`——`唯一回退.*lift_dyn` 因粗体 `**` 与换行不命中，`cpu_ptr` 也不命中（那里是 `cpu`）
       ⇒ 旧 gate 会绿而注释留。`:276` 与 `:297-298` 必须与 `return regv` 同批改）；
    3. **`rg -n '回退.*lift_dyn|lift_dyn\(cpu' src/aot/lift_abi.cpp` = 0**（v7 新增）。
       为什么必须加：`.cpp` 里有 **4 处不含 `::` 的注释**仍写“失败的唯一回退 = `lift_dyn`”，
       旧 gate 会绿、注释会留。**实测（HEAD `353c5f74`）**：
       `:511`（“失败**唯一**的回退是 `lift_dyn`”）、`:528-529`（“失败的唯一回退：今天 `call reg` 那条路
       （`lift_dyn` 查派发表 + 尾调用）”）、`:541`（“gate 失败仍只有 `lift_dyn(cpu, regv)` 这一条回退”）、
       `:559`（“失败**唯一**回退 `lift_dyn`”）——这 4 处必须与 `return regv` 同批改。
       ⚠ **唯一允许的残留**：旧 C++ `lift_dyn` 实现段本身（`lift_abi.cpp:767-832`，`lift_dyn` 的
       定义在 `:795`、收尾在 `:832`，含 `:822-824` 的 `lift_dyn(cpu, ea)` 注释）——它随 P3 **整段删除**；⇒ 这一条 gate 必须在**删完之后**跑
       （删之前它是“有意的红”，⛔ 不许为了让它变绿去改那段的注释）。
     ⚠ **v9 / MA3 + v10 / m1（可执行性，写死）**：上面三条命令是本判据的**唯一可执行副本**
     （§7 P3 行 / §8.2 的 `::lift_dyn` 行 / §8.6 的 P3 行**只写判据 + 覆盖范围、只引用本条**，⛔ 不复制命令；
     要改命令只改 §5.8 这一处）。
     Markdown 表格里⛔ 不许写 `\|` 形态的 alternation——ripgrep 把它当**字面竖线**（实测 0 命中、exit 1，
     = gate 恒绿、旧注释留着也“绿”）；表格单元格里若要给命令，用多次 `-e`
     （`rg -n -e 'pat1' -e 'pat2' <file>`）。
  - **`lift_shim_import` / `lift_peek_direct` 不动**：它们的回退是**槽值**（`lift_abi.cpp:471/476/507`、
    `:624`），与 ⑤ 自洽（槽值就是“真间接调用”的目标），⛔ 不要一起改成 `regv`。

## 6. SEH / guest 异常（B6 / B10 / B12 / M16 / M17 / M22）

### 6.1 执行模型：同步 SEH（B12 的选择，写死）

**选“同步 SEH”，不选“保留 SEH 可达的 call resume”**。理由：

- “保留 resume”要给 `RaiseException` / `RtlUnwind` 调用点的 resume、`0x41389A` 的 `retn` 目标
  （**`0x4BB51C`**）都建表项，而它们是**函数中段**（`05` 的 24,245 个 call resume 之一）；
  表会从 5,506 涨回去，且“哪些 resume 是 SEH 可达”只能靠动态证明（不可静态枚举）。
- 同步 SEH 只多一个 `@seh_pump`（runtime C++，冷路径），表**不涨**，且把“异常展开”变成
  “当前调用点的一次函数调用”——宿主帧的生死与 guest 帧的生死在同一个点上决定，不再有“帧已经弹掉、
  异常还没接住”的窗口。

**状态机仍然是 `src/core/seh.cpp`**：

- 现有 `dispatchHandler` 直接写 `cpu.eip = handler` 并铺合成 handler 帧
  （返回地址 = `kSehHandlerReturnEa`）；`@seh_pump`/`pumpSeh` 在**泵内**推进状态机。
  v5 **保留**这条路径；**不引入** `landingpad` / `invoke` / `catch ptr @GuestException`。
- **两种进入 SEH 的方式，同一个状态机、同一个同步泵**：
  1. **shim 交接**：`RaiseException` / `RtlUnwind` 的 shim 把 `cpu.eip = kSehDispatchEa`（`take_control`），
     D 调用点看到 `%next == kSehDispatchEa` ⇒ 调 `@seh_pump`。**`kSehDispatchEa` 必须保留**。
  2. **lifted 故障**：`@guest_exception` / `@guest_exit_u` 置 `beginRaise` 后返回 `status=3` / `kLiftSeh`；
     接收者（fault 站点 / D 调用点）**立即** `@seh_pump`，**不伪造 `eip`**。
- **`@seh_pump(host, mem, ret_ea)` 的循环（B14 / M28 写死）**：

```text
entry: 设本线程 HostCtx*（M26）；canonical → cpu_（268 B）；M23 的边界扫描（见 §4.6）
loop:
  s = seh_.step(cpu_, mem_, &why)
  sync(cpu_ → canonical)                 ; ★ M28：step 改了 eip/esp/eax/CONTEXT ⇒ 必须先回 canonical
  switch s.kind:
    None        ⇒ 只有两个来源（`seh.cpp:452` 的 `levels_.empty()` 与 `:475` 的
                  “awaiting 且 handler 还没返回到合成返回点”）：
                  `!seh_.busy()` ⇒ 宿主 bug ⇒ **响亮停**（`:452`；`pending_stop_` 已在 `:444-451`
                  先变成 Stop，所以这里 `busy()` 为假只可能是没有层）；
                  `seh_.awaitingHandler()` ⇒ 泵在 handler 还在跑时被调用（本轮不该发生）⇒ **响亮停并点名**；
                  ⛔ **没有第三种来源**（v5 的“其余 ⇒ 响亮停”是**不可达分支**，minor 5）：
                  真出现第三种 ⇒ 宿主 bug，照响亮停处理，但⛔ 不要把它写成“已知路径”。
    CallHandler ⇒ r = @lift_enter(host, mem, kSehHandlerReturnEa, s.handler_ea)（嵌套；宿主栈 +1）
                  sync(canonical → cpu_)
                  r.status == 0 ⇒ **继续 loop**（handler `ret` 到合成返回点；由 step 的 awaiting 分支读 EAX）
                  r.status == 1 ⇒ 退出 loop {1, r.detail}（detail = stop 站点 EA；minor 4）
                  r.status == 3 ⇒ **响亮停**（中间值不得从嵌套 lift 出来）
                  r.status == BAIL|EA ⇒ **handler 已弃帧**（`EA = r.status & 0x7FFFFFFF`；例如
                      `0x4138E3 retn` 落到 `0x4BB51C`）：
                      ⛔ **不继续 loop**（v4 的“继续 loop”会让 step 对残留的 awaiting 层再走一次，
                      要么 `:475` 的 None 响停，要么 `:462-473` 的弃帧 Transfer 再 `lookup_entry(EA)` miss）；
                      调 `seh_.discardAbandoned(cpu_)`（= 把 `pruneAbandoned` 提升为 public；
                      只清 `awaiting && esp > handler_frame_esp` 的层），然后：
                        `!seh_.busy()` ⇒ resume = EA；退出 loop
                        `seh_.busy()` 仍真 ⇒ **响亮停**（“CallHandler BAIL 但没清掉弃帧层”）
    Transfer    ⇒ 目标 (s.eip, s.esp) 已写进 cpu_：
                  **先判 `ret_ea != 0 && s.eip == ret_ea` ⇒ 直接 return {0,0}**（⛔ 不嵌套 @lift_enter；
                  覆盖 continue-execution 的 fault EA 重执行与“handler 返回到 raise 的下一条”两种）；
                  `ret_ea == 0` 时 `s.eip == 0` 是畸形 CONTEXT ⇒ **响亮停**（0 不是合法续延）
                  `s.eip == kSehHandlerReturnEa` ⇒ 继续 loop
                  否则 r = @lift_enter(host, mem, 0, s.eip)（**SEH 续延没有宿主返回令牌**）
                  sync(canonical → cpu_)
                  r.status == 0 ⇒ 不可能（ret_ea=0）⇒ 响亮停
                  r.status == 1 ⇒ 退出 loop {1, r.detail}
                  r.status == 3 ⇒ 响亮停
                  r.status == BAIL|EA ⇒ **resume = EA**；退出 loop
    Stop        ⇒ {1, 0}（why 已写进 stop_why；泵里的 Stop 来自 `pending_stop_` / 链走到底，
                  没有“stop 站点 EA”可填 ⇒ detail = 0，与 §3.3“未知时为 0”同口径）
```

- **返回值的映射（写死）**：`ret_ea != 0 && resume == ret_ea` ⇒ `{0,0}`（本地续接）；
  `ret_ea == 0 && resume == 0` ⇒ **响亮停**（畸形 CONTEXT / 没有令牌的泵不允许“续到 0”，minor 4）；
  `resume != ret_ea` ⇒ `{BAIL|resume, 0}`；Stop ⇒ `{1, 0}`（见上）；嵌套 lift 的 `status 1`
  ⇒ 透传它的 `r.detail`（`SehStep` 没有 detail 字段，`Stop` 的 detail 只在 `why` 里）。
  **泵不产生 status 3**（嵌套 SEH 由 loop 继续吸收）。
  **runtime 改动**：`Seh::pruneAbandoned` 提升为 public `discardAbandoned`（同一实现，只多一个
  “已弃帧就 pop”的入口），供 `@seh_pump` 在 CallHandler BAIL 时调用。
- **`ExceptionContinueExecution` 回 fault EA（只承诺 D 侧 fault 站点）**：`Seh::step` 的 `loadContext`
  把 CONTEXT 装回 `cpu_`（eip = fault EA），`Transfer` 的 `s.eip == ret_ea` 判断直接返回 `{0,0}`；
  fault 站点（§6.5）用 `ret_ea = fault EA` 调泵，收到 `{0,0}` 后 `br bb_fault_<ea>` **重执行该指令**。
  **`bb_fault_<ea>` 是“泵返回后的块”**：第一条动作必须是 `canonical → SSA` 重载（`loadContext` 已经把
  CONTEXT 写回 canonical）；⛔ 不许带着 fault 时的 SSA 缓存重执行（那会忽略 handler 改过的 CONTEXT）。
  **U 侧（`@guest_exit_u` 的 `kLiftSeh`）不承诺 continue-execution**：它没有 U 中段入口，
  若 handler 返回 disposition=1，`@seh_pump` 的 `Transfer.eip` 是 U 内部 EA、不是表入口 ⇒ `@lift_enter`
  miss ⇒ 响亮停（符合用户裁决 #2“不支持任意 EA resume”；P4 的合成 `#DE` 夹具只走 D 侧）。
  非连续异常（`EXCEPTION_NONCONTINUABLE`）仍然按 `seh.cpp` 的既有硬口径**响亮停**（§6.3）。
- **B14 的 Quit 时序（写死）**：`RaiseException` shim → `kSehDispatchEa` → D 调用点 `@seh_pump` →
  `CallHandler(0x513B90)` → 嵌套 lift → `___CxxFrameHandler3` → `RtlUnwind` shim → 内层泵 →
  `finishUnwind` Transfer 到 `0x41389A`（U 根）→ 嵌套 lift → `0x4138E3 retn` 弹出 **`0x4BB51C`**
  ⇒ `BAIL|0x4BB51C` 从内层泵上抛 → 外层泵的 `CallHandler` 拿到 BAIL ⇒ 按上面的
  `discardAbandoned` 清掉弃帧的 Raise 层 ⇒ 外层泵以 `resume=0x4BB51C` 退出 → 逐层 D 调用点 `icmp` →
  到 `call sub_412290` 的站点（`%resume == 0x4BB51C`）本地续接。**⛔ 不能在外层泵对
  `0x4BB51C` 做 `lookup_entry`**（它是函数中段，P3 后不在表里）。
- **SEH 是冷路径**：全量状态物化只发生在 handler/catch 入口与故障出口，不计入热路径。

**v5 的一句话（与 v4 的差别）**：v4 说“在最内层的 D 调用点泵，宿主帧还在”——这句保留；
v5 补的是**泵自己每次 step / 每次嵌套 lift 都要同步 canonical**（M28），以及 **BAIL 的 CallHandler
必须退出 loop 并用 `discardAbandoned` 清掉弃帧层**（B14），**Transfer 必须先判 `ret_ea`**（B14）。

### 6.2 两个根 + 六个内部 entry（v3 保留）

- 根：`0x513B90`（handler chunk）、`0x41389A`（catch 续延）——U-ABI，表项 +2。
- 内部：`0x513BA4` / `0x513BAE` / `0x4138A1` / `0x4138A8` / `0x4138C8` / `0x4138E0`——U-ABI，表项 +6。
- 其余 469 个 `push offset SEH_*` chunk **不进表**；异常链若找到它们 ⇒ `lookup_entry` miss ⇒
  `UnhandledException` 响亮停（不是静默）。

### 6.3 `0x513B90` 不返回；`seh_bad_return` 的窄判据（M17）

- `.lst`：`0x513B90` 以 `mov eax, offset stru_5447B4` / `jmp ___CxxFrameHandler3` 收尾；它**没有正常 `ret` 出口**。
  v5 把这条 `jmp` 按 §4.1 降级成 `@lift_dyn_u(state, mem, 0, 0x4E7094)` + `ret i32 %r`
  （U 分量跨函数 jmp 的唯一合法降级；多一个宿主帧，冷路径可接受）。
- `___CxxFrameHandler3` 是 **guest 代码**（`0x4E7094`，`COLLAPSED FUNCTION`，`.lst` 381823），它最终可能：
  1. 走 `RtlUnwind`（shim）⇒ `kSehDispatchEa` ⇒ `@seh_pump` 的 `Transfer`；或
  2. `ret` 到合成帧的 `kSehHandlerReturnEa` ⇒ `Seh::step` 读 EAX disposition。
  两条都是**正常投递**，不是“意外返回”。
- **`seh_bad_return` 的判据（写死）**：仅当 `Seh::awaitingHandler()` 为真，且 U 分量返回的 EA
  **既不是 `kSehHandlerReturnEa` 也不是 `kSehDispatchEa`** 时，才响亮停。
  ⇒ 正常的“handler `ret` 到合成返回点”**不会**触发；v2 的“任何 `ret i32` 都判红”是错的。
- `0x513B90` 自己永远不返回（它是 `jmp` 出去的），所以它的 entry 不会产生“意外返回”；
  可能的意外返回来自它调用的 handler 链 —— 由上面的窄判据兜住。
- P4 用 `LIFT_SEH_TRACE=1` 跑 Quit/ESC/关窗，确认 `___CxxFrameHandler3` 走的是 1 还是 2；
  读数之前，本判据是设计规则（不会误伤正常路径）。

### 6.4 `@seh_probe` 的 “E5 可达” 谓词（M22 / M33，v5 简化）

`@seh_probe` 是 `@guest_exception` / `@guest_exit_u` 的**内部步骤**（不是 IR 里另一条调用）。
**v5 只认一个判据，不解析任何 FuncInfo（M33）**：

```text
hit = false
pRN = rd32(mem + fs_base)                       ; fs:[0]
for depth in 0..63:
  if pRN == 0xFFFFFFFF or pRN == 0: break       ; kSehChainEnd
  handler = rd32(pRN + 4)                       ; EXCEPTION_REGISTRATION_RECORD.Handler
  if handler == 0x00513B90:                     ; E5 的 __try handler chunk（SEH_412290）
      hit = true; break
  ; ⛔ 不读 pRN+8 当 FuncInfo，不遍历 TryBlockMap / HandlerType；
  ;    0x4E7094 直接登记不是 E5 的链形状（E5 的 FuncInfo 由 0x513B90 硬编码进 EAX）。
  pRN = rd32(pRN)                               ; Next
if not hit: return false                        ; ⇒ UnhandledException（§6.5）
```

- **`handler == 0x513B90` 是唯一判据，不是猜**：`0x513B90` 是 `sub_412290` 的 `__try` handler chunk
  （`.lst` 391060-391075），它把 **`stru_5447B4`** 硬编码进 EAX 后 `jmp ___CxxFrameHandler3` ⇒
  链上出现它 = E5 的 C++ catch 表一定可达。
- **为什么删掉 v4 的 `0x4E7094` + FuncInfo 次判据（反证，M33）**：
  - 【实测·语料】E5 的注册节点是 `sub_412290` 的 prologue 铺的：
    `push 0FFFFFFFFh / push offset SEH_412290 / mov eax,fs:0 / push eax / sub esp,844h`
    （`.lst` 29162-29168）⇒ `pRN+0 = Next`、`pRN+4 = 0x513B90`、**`pRN+8 = 0xFFFFFFFF`（SEH state）**，
    不是 FuncInfo。复审建议的 `rd32(pRN+8) == 0x5447B4` 在真实链上**永远不命中**；
  - `0x4E7094` 是 `0x513B90` 用 `jmp` 进入的（EAX = FuncInfo），它**不作为 handler 登记在链上**；
    v4 的“`0x4E7094` 直接登记”是合成形状，不是这条链；
  - 因此保留 v4 的 `validFuncInfo` / `e5CatchIn` 只会**解析 guest 结构却永远判不中**，还会推翻
    `seh.h:13` 的硬口径（“宿主不解析 FuncInfo / RTTI / TryBlockMap / HandlerType”）⇒ 删掉。
  - 如果将来发现某个 E5 路径确实以 `0x4E7094` 直接登记，再按**实测的 `pRN+8` 布局**补判据；
    ⛔ 不要先写一个“看起来对”的 FuncInfo 解析器。
- **`@seh_probe` 的 scope 写死**：只服务 `@guest_exception` / `@guest_exit_u`（1,186 个 lifted fault /
  合成 `#DE`）。**Quit 不走 probe**：Quit 是 `RaiseException` shim → `beginRaise`（§6.1）；
  v4 的“否则真实的 Quit FuncInfo 会判不中”是错的，删掉。
- **合成夹具（P4 之前，写死，5 条）**：在 `tests/` 里造假 `fs:[0]` 链：
  - 夹具 A：`handler = 0x513B90` ⇒ 命中；
  - 夹具 B：`handler = 0x4E7094`（直接登记）⇒ **不命中**（不是 E5 的链形状；这条是**反证夹具**，
    取代 v4 的“命中”）；
  - 夹具 C：`handler = 0x401000`（非 E5）⇒ 不命中；
  - 夹具 D：链走到底 ⇒ 不命中；
  - 夹具 E：按 `sub_412290` 的真实 prologue 造节点（`pRN+8 = 0xFFFFFFFF`、`handler = 0x513B90`）
    ⇒ 命中，并断言 `pRN+8` **不被当 FuncInfo 读**（读它就红）。
  这 5 条是 P4 的 gate（§8.6），⛔ 不许“只测命中不测不命中”。
- **真值复算**：用 `stru_5447B4` 的读取做一次离线复算（§11 命令），确认 E5 的 FuncInfo 是
  `0x5447B4`、catch handler 是 `loc_413551`；但**这个复算不进 `@seh_probe`**（它是文档证据，不是运行期解析）。

### 6.5 `status=3` 的产生者（M16 / minor 7 / minor 11）

**D-ABI（有 `%host`）**：

```llvm
; fault 冷块（kind 5/6/7/8）：先提交**当前** esp/eip + GPR/eflags（M27），再调 helper
%full = call %GuestRet @guest_exception(ptr %host, ptr %mem, i32 %ea, i32 %kind, i32 %access)
%st   = extractvalue %GuestRet %full, 0
; st == 3 ⇒ %p = call %GuestRet @seh_pump(ptr %host, ptr %mem, i32 %ea)   ; ret_ea = fault EA
;           %p 的 0 ⇒ br bb_fault_<ea>（**重执行该指令**）；BAIL|EA ⇒ ret %p；1 ⇒ ret %p
; st == 1 ⇒ ret %full
```

`@guest_exception` 的 runtime 实现（**唯一**路径，`@seh_probe` 是它的内部步骤，不是 IR 里另一条调用）：

1. 把 canonical 同步进 `*HostCtx.cpu`（268 B）；**`state.esp` / `state.eip` 已在 fault 冷块里写成精确值**
   （发射器在 `@guest_exception` 之前发当前 esp/eip 的 store，§3.8 / §4.6；⛔ 不是块入口 esp）。
2. **`@seh_probe`**（§6.4）：不命中 ⇒ 写 `UnhandledException`（`running=false` / `stop_why`），返回 `{1,%ea}`；
   命中 ⇒ `Seh::beginRaise(cpu, mem, code, flags, 0, 0, state.esp, %ea)`，用 Windows 的硬件异常码
   （`#DE` = `STATUS_INTEGER_DIVIDE_BY_ZERO` 0xC0000094；SSE 对齐 = `STATUS_DATATYPE_MISALIGNMENT` 0x80000002；
   nargs=0、flags=0），然后返回 `{3,%ea}`；`state.esp` 是 fault 指令处的 esp ⇒ `placeStructures` 不会
   覆盖已 push 的参数（M27）。
3. **`beginRaise` 返回 false 也返回 `{3,%ea}`（minor 7，写死）**：`beginRaise` 失败时已经把原因写进
   `pending_stop_`（`seh.h:106-110`），`Seh::step` 的**第一步**就把它变成 `Stop`（`seh.cpp:444-451`）⇒
   泵会响亮停。⛔ 实现者不许在这里“吞掉 false 改成 status 1”：那会让 `pending_stop_` 的 detail 丢失，
   也会让“铺不下结构”与“没人接异常”两个停因混成一个。
4. IR 只负责按上面的形状分类；**status 是 helper 写的，不是“先调 probe 再猜”**。

**U-ABI（没有 `%host`）**：

```llvm
; U 分量的 fault / stop 站点：
%u = call i32 @guest_exit_u(ptr %state, ptr %mem, i32 %ea, i32 %kind, i32 %access)
ret i32 %u
```

- `@guest_exit_u` 的内部逻辑与 `@guest_exception` **同一份**（`u_host(state)` 拿 host → 同步 →
  `@seh_probe` → `Seh::beginRaise` 或置停），返回：
  - `kLiftSeh = 0xFFFFFFFD`（命中 E5，已 `beginRaise`）；
  - `kLiftHalt = 0xFFFFFFFE`（未处理 / 非 SEH 停机）。
- **`%access`（minor 11）**：`0 = unknown / 1 = read / 2 = write / 3 = execute`，与 `FaultAccess` 同序。
  `#DE` 三类（kind 5/6/7）恒 0；SSE 对齐（kind 8）按指令是 load/store 给 1/2。D 侧 `@guest_exception`
  也收同一个 `%access`，两侧 fault 报告同形。
- U 的 `kLiftSeh` 沿 `@u_to_d` 变成 `status=3` 回到 D 调用点（§4.4），由那个 D 帧泵；
  **⛔ 不在宿主循环里兜底**（那会把宿主帧丢掉，回到 B12 的旧洞）。
- **非 SEH 的停机**（`hlt/int3/int/Other/Invalid/Atomic`）走 `@lift_stop_d(host, ea, kind)`
  （置 `running=false` / `stop_why`），D 侧随后返回 `{1,ea}`；U 侧走 `@guest_exit_u`（返回 `kLiftHalt`）。
  `lift_stop` 本身仍是 runtime 的 C++ 实现，**但不再出现在 `.ll` 的 declare 里**。

### 6.6 Quit 具体 route（v2 保留 + v4 写出 retn 目标与宿主续接）

- Route：boot 到 **TITLE** → 点 **Quit**（或 ESC / 关窗，三条都测）→
  `__CxxThrowException(Command_Exit_Exception)` → `RaiseException` → `seh.cpp` 沿 `fs:[0]` →
  `0x513B90` → `___CxxFrameHandler3` → `RtlUnwind` → `0x413551`（catch funclet）→ `0x41389A`（续延）→
  `0x4138E3 retn` → **`0x4BB51C`**（`sub_412290` 的调用点 resume）→ 主循环继续收尾 → `ExitProcess`。
- **`0x41389A` 的 `retn` 目标 = `0x4BB51C`**（证据链）：
  1. `0x4BB517: call sub_412290`，下一条是 `0x4BB51C`（`.lst` 296801-296802）；
  2. `0x41389A` 是 `sub_412290` 的 chunk，收尾 `mov esp,ebp / pop ebp / retn`（`.lst` 30818-30820）
     ⇒ `retn` 弹出的是 `sub_412290` 的返回地址；
  3. 所以它是 **call resume（函数中段）**，P3 后不在表里 ⇒ **⛔ 不能 `lookup_entry(0x4BB51C)`**。
- **宿主续接（写死）**：`@seh_pump` 的 `Transfer`/嵌套 `@lift_enter` 跑到 `0x4138E3 retn` 时，
  目标 `0x4BB51C != %ret_ea(0)` ⇒ `BAIL|0x4BB51C` 退出泵；最内层 D 调用点的 `%resume` 不是它 ⇒
  `ret` 上抛；每一层都做 `icmp %t, %resume`；到“`call sub_412290` 的那个 D 调用点”
  （`%resume == 0x4BB51C`）⇒ **本地续接**（`br %bb_4BB51C`，状态 = 泵留下的 canonical）。
  **递归同址时按 LIFO 最内层先匹配**（§4.4）；Quit 的这条链上只有一个这样的站点，不受影响。
  若没有帧匹配（例如调用链在 P2b 迁移期被切断）⇒ 宿主 `lookup_entry(0x4BB51C)` 一次 ⇒ miss ⇒
  `entry_miss` 响亮停。**P4 的 gate 要求 `entry_miss=0`**，所以这个“无匹配”分支只能是设计上的兜底。
- **为什么必须有 `seh_guest_boundary_`**：Quit 的 raise 可能发生在 `GuestCallStack` 的回调里
  （例如在 WndProc 的 WM_CLOSE 里 throw）；这时展开不许跨过宿主 guest 回调帧（真机 UB）。
  M23 的扫描 + §4.6 的“回调帧返回槽（`calls_.frame_esp` / 发号哨兵）”⇒ 响亮停，就是这条守卫。
  ⛔ 不再比较 `kContinuationEa` 字面量（B15）。
- 期望读数：`exit 0`；`frames` 与基线逐位相同；`stop @` 无；`table misses = 0`；`entry_miss = 0`；
  `seh_enter ≥ 1`、`seh_unhandled = 0`、`seh_pump ≥ 1`、`pump_resume ≥ 1`（Quit 的一次续延）。
  P4 的 gate；**P2b 不能拿 Quit 当 ABI 证据**。

## 7. 阶段（P0–P6 + P3.5）

> **阶段名口径（v12 / m2，写死）**：P2 已拆成 **P2a**（单 `define` scaffold，已提交 `1b73d62d`）与
> **P2b**（v1 + 全量 host call/ret）。**未拆分的“P2”= P2a + P2b，但落到实现/判据的默认一律是 P2b**
> （shim / callback / fault / rep / `@g_*` 改名 / 前置集合都发生在 P2b）；历史摘要（#1–#33）里的“P2”保留原文。

| 阶段 | 内容 | 判据 | 依赖 |
|---|---|---|---|
| **P0** | **函数边界恢复（至少含跳表 owner）+ 跳表 devirt**：**70 张表 / 714 项 / 636 distinct**（P0 实测；旧的 56 / 601 / 598 是 `05 §5.2` 口径）降成 owner 分量内 `switch` / 比较链；99 个 IDA 起点、898 无证据、4,570/61 分类入账 | devirt 64 site / 569 case / 568 merged；剩余 6 张跳过表 / 90 fallback + 55 无 site block 的项仍走 `@lift_dyn`（语义同今天、不 miss）；E1/E2 路由**已验**（E1 手动 + E2 自动 `cc0a4919`；见下方 P0 结果）；语义指纹不变（boot→TITLE） | — |
| **P1** | **ABI v0 原型 + 布局锁 + 搬运测量**：`%GuestState` 272 B 的 C 镜像两目标 `_Static_assert` + 对 `X86` 的 `offsetof` 断言（含 `shim@272` / `sizeof(X86)`）；3–5 个函数用 `%GuestRetFull`（280 B）；`%host` 非空；x87/seg 走类型化 GEP / helper；`%cpu` GEP 在原型 IR 为 0；v0（280 B）vs v0b（8 B）的 objdump 读数；**`%LiftEntry` 的 sret probe**（Win64 隐藏指针 / ARM64 x0/x1）；**`@lift_enter` 2×268 / `@lift_rep_bulk` 窄同步 / `@lift_shim_post` 展开** | 布局 probe 绿（两层 + 负对照；两 target 逐项相同）；原型 `-c/-S` 两 target 通过（**未构建产品 / 未跑游戏**，指纹留 P2b）；**v0 否决 / v0b 确认**（byval 50.0× / v0 58.8× / v0b 7.4× / 完整账 14.7×；1.5× 结构性不可达）；sret 读数；`@lift_enter` 1,072 B/dispatch；`@lift_shim_post` 243 指令 / 71 控制转移（code-size 风险，形状写死） | P0 |
| **P2a** | **单 `define` D-ABI scaffold（已完成并提交 `1b73d62d`；见下方 P2a 结果）**：旧 ABI wrapper **保签名**（派发表 / `lift_dyn` 零改动），wrapper 内 `cpu→canonical` / `canonical→cpu`（2 次单向 268 B）+ `%GuestRet @g_<EA>` + 最小 `@lookup_entry` / `@lift_enter`；**只切一个 1 block / 1 entry / 0 guest call / 0 shim / 0 stop 的 root**；`--proto-dabi <EA>` / `LIFT_AOT_PROTO_DABI` 缺省 **OFF**；生成期硬检查的**实际范围** = **多 entry（≠ root）/ intrinsic root / 多 block / 非 `ret` 收尾 / 发完后多出 exit-halt ⇒ `fail()`**；**guest call / shim / host hook / SSE / `fs:`·`gs:` / x87 不在扫描里**（它们引用 `%cpu` ⇒ **clang 兜底 / 构建红**，⛔ 不是点名 `fail()`；v12 / B） | 默认 OFF 的 8 份 `.ll` 与 P0 full **8/8 字节相同**；ON **只改 part00**；boot 240 / SAVE10 指纹；**≈77.4k / ≈171.1k dispatch**（记录，不是可复跑 gate）；**1,072 B × dispatch**；`__text +112 B`；**只测 BAIL**（`ret_ea=0`，token 命中分支不可达）；⛔ 不是最终 ABI | P1 |
| **P2b** | **v1 live-out + 全量 host call/ret**：specialized body + generic thunk；**直接 call/return 走 specialized**（`%st` ABI = 0），表项 / 间接 / host 边界 / U-D 桥 / **BAIL** 走 v0b thunk；**删 callee 侧 `structuredRoot`**（1,446 个非结构化函数走 `%GuestRet` + BAIL/回退）；`@lift_shim_post` 五分类（**front wrapper `noinline` + slow `cold noinline`**，五分类/真循环在 slow；v17）；`_reg` / `_clock` 的 fallback = `return regv`；helper 的 canonical 按方向 **40 B 活镜像**（v1；§3.7 的"同步宽度"段；268 B 是 canonical 权威化后的目标；谓词 P 的 5 个；`@lift_instr_hook` 只读 ⇒ 0 B）；回调桥 `@callback_pump` + 桩页发号哨兵 + 入口 `%next` 校验；feeder / winmm 各自 `HostCtx` + thread-local；`GuestFaultSite` + 精确 fault 冷块；`@seh_pump` 先接 U-hook 的 host 边界；M23 的边界扫描；**typed GEP**；`ret_ea` 的**正常返回 / BAIL / SEH** 三支；**P2a 开关处置（v13 / m1：先补 M1 的 20 行 `Op::Call` 扫描再删，或保留 default-OFF；⛔ 两种半截状态）**。**M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3 必须先修完**（见下方“P2b 的前置”） | `host_call` / `host_ret` 计数出现；**直接 call/return 的热路径 `%st` = 0**；**`structuredRoot` 不再是 callee 判据**；`host_bytes` = **正常 dispatch 0 次 + 宿主边界“同步次数 × 40 B”（v1 每向；268 B 见 §3.7 的"同步宽度"段，按 in/out 分报）**；`ret_ea` 三支各至少一次动态命中；`lift_dyn_miss=0`；EnumSystemLocalesA / WndProc / 音频 fill 不回归；**fault 报告的 EA 恒精确；寄存器两档**（`@guest_exception` / `@guest_exit_u` = 精确；`@guest_fault` 内存 fault = 最近一次提交 + side table，§4.6）；**helper 同步单测 4 组**（§3.7 的 v9 期望）；`callback_pump` 路由 + **入口不匹配 ⇒ ⑤ 回退一次**（miss 才响停；`callback_not_entry` 出现）；`@lift_shim_post` **front wrapper ≤100 指令**（slow 单列 `cold`；wrapper/slow/total 同报）；`shim_bytes`（按来源）+ `host_bytes`；**生成物形状夹具**（具名用例：`@g_*` 两形 / 直接 call 站点无 `%st` 访问 / thunk 入口首访 load / `switch %kind` 2 case）；语义指纹不变 | P2a |
| **P3** | **entry 缩表 + 4 个混合分量切分（S7 gate 已在 P2b 退役）**：5,500 承诺 + 6 U-ABI = **5,506（上界）**；删 24,245 resume / 1,013 root resume / 跳表 root；**（`structuredRoot` 已在 P2b 删除，P3 只做缩表）**；**先 inline `0x4BB412` 并删行**，再验 5,506；切出 2 个 U-hook + 2 个 U-seh；**退役旧 C++ `lift_dyn`/`liftDynLookup`**（含 `lift_abi.h` 的“回退 = `lift_dyn`”契约注释） | 表 **≤ 5,506**（迁移期含临时行 5,507；hook inline 口径 5,504 —— minor 12；P4 证死 6 个内部 entry 后回 5,500）；`%ea`/switch 下降；**`structuredRoot` 已不在 callee 判据（P2b）**；`entry_miss=0`；**§5.8 的三条 gate 全 0**（① `.cpp` 的 `::lift_dyn`；② `.h` 的“回退 = `lift_dyn`”契约注释（含 `lift_dyn(cpu, regv)`，`:297-298`）；③ `.cpp` 注释面，覆盖 `:511 / :528-529 / :541 / :559` 四处**不含 `::`** 的注释；旧实现段 `:767-832` 删完再跑。**v10 / m1**：命令只在 §5.8，本行只引用、⛔ 不复制、⛔ 不写 `\|`）；语义指纹不变 | P0 / P2b |
| **P3.5** | **v1 收口（v11：v1 已由 P2b 引入，本阶段**只做全量 gate**，不引入新 ABI）**：specialized / thunk 的覆盖统计；`%full_out` 只在 `status != 0`；热路径 `%st` ABI store/load → 0 **在整棵树上**；per-function 签名不可实现时才选统一 registers-ABI（§3.6） | 热路径 0（整树）；`st_abi_store/load` = **3,572** + thunk（报实际；3,580 含 `GuestFPU` 8，单列 `fpu_state_store`）；**`fault_state_store` / `fpu_state_store` / `shim_bytes` / `host_bytes` 单独报**；**语义指纹不变** | P2b |
| **P4** | **SEH / guest 异常 + Quit route**：保留 `seh.cpp`；2 根 + 6 内部；1,186 路由（`@guest_exception` / `@guest_exit_u`）；`@seh_pump` 同步泵；`0x513B90` 不返回（jmp 降级）；`seh_bad_return` 窄判据；`@seh_probe` 只认 `0x513B90` + 5 条合成夹具；Quit/ESC/关窗 | Quit route `exit 0` / frames / `stop@` 无 / `table misses=0` / **`entry_miss=0`**；`seh_unhandled=0`；`seh_pump ≥ 1` / `pump_resume ≥ 1`；合成 `#DE` 路由正确（**D 侧**含 continue-execution；U 侧不承诺） | P1 / P2b / P3.5（U-ABI 未变） |
| **P5** | **shim typed ABI（推迟）**：只做热 shim 的 typed thunk；`timeGetTime` / `PeekMessageA` 快路径保留 | 热 shim `%st` 静态站点清零；语义不变 | P3 |
| **P6** | **`%cpu` / 宿主偏移审计**：`%cpu` GEP = 0；`616/1664/1696` 在 `.ll` = 0；`%GuestState` size/align 两目标一致；win32/mac `.ll` diff | 三条 gate 全 0；布局 probe 绿；语义指纹 | P1 / P3 |

**P0 结果（2026-12-13，第一轮实现；读数是读数，不是断言；证据 `.tmp/radical-aot/p0-report.md` / `p0-review.md` / `p0-conditions.md`）**：

| 量 | P0 读数 | 口径 / 备注 |
|---|---|---|
| S1 识别跳表 | **70 张表 / 714 项 / 636 distinct** | `--jmptab-audit`；旧设计写的 56 / 601 / 598 是 `05 §5.2` 口径，**已被本轮实现取代** |
| devirt 发射 | **64 site / 569 case / 568 merged-components / 90 fallback / 6 skipped tables** | 同一 `--jmptab-audit`；569 case 全在 owner 的 `define` 内（0 mismatch） |
| `define @lift_cc_*` | gen-base **10,979** → gen99 **11,078** → full **10,510** | gen99 = 3,376 根 + 无 devirt；full = 3,376 + devirt |
| `--devirt-jmptab=OFF` | **= gen99（11,078 define）**，⛔ 不是改前形状 | `closure.txt` 的 +99 `ida-fn-start` 是**无条件输入**；OFF 只去掉 `--devirt-jmptab` 这一条 flag。要回 gen-base 必须**同时**回退 closure 的 99 行 |
| `ret i32` | gen-base 41,489 → gen99 41,644 → full **41,394** | 99 根单独 **+155**；devirt / 并根隔离值 **−250**（41,644→41,394）；净 **−95** 只是 gen-base→full，⛔ 不能算成 devirt 的效果 |
| 派发表行 | gen-base 35,224 → gen99/full **35,345** | **+121 全来自 99 根**；devirt 不改表（gen99→full = 0） |
| S7 宿主 ret / 回派发器 | gen99 5,265 / 1,844 → full **5,354 / 1,755** | **2 个 owner 新降级** + **89 个 unit root 升级**（净 +89 掩盖 −2） |
| `__text` | 15,138,358 → **15,311,414 B** = **+173,056 B / +1.1432%** | 【推断】主要是 99 个新函数的 prologue + 入口 switch（99 × ~1.7 KB ≈ 168 KB）；【未证实】未做 OFF 全量 A/B 来分离“99 根 vs devirt” |
| boot→TITLE 指纹 | exit 0 / stop `00498AE4` max-frames / frames 240 / table misses 0 / arena 同 | 设计 §8.1 的五个门字段逐位相同；`lookups` / `insns` 有抖动，**不作判据** |
| recovery prior EAX | before `1 -> 0`；after ×2 + 复审复跑 `0 -> 0` | **不在 §8.1 的五个门字段里**；`host_hook.cpp:44-50` 无条件把 EAX 写 0（prior 只是读数）；原因未定（疑似 appdata / first-hit 时序），⛔ 不进判据 |
| E1 / E2 | **已关闭（2026-12-13）**：E1 手动 + E2 自动 `cc0a4919` | 见下 |

- **2 个 S7 降级**：`0x47CFC0`（`define @lift_cc_47CFC0` 的 devirt switch **4** case）· `0x4C78F4`（**22** case），
  reason = **动态返回**（`ret` 的 esp 偏移不可知 / 非 0，`DynamicReturn`），**不是** `ret_cleanup` 的 `multi`。
  降级方向是**保守 / 安全**（`ret i32` 回 trampoline，语义等价）；代价 = 这 2 个 owner 不再走宿主 ret。
  ⛔ 不能用“宿主 ret 总量 +89 ⇒ 没有降级”推断（净升掩盖了 −2）。
- **E1 / E2 已关闭（2026-12-13）**：**E1 手动**——用户在 `out-user` 的 TITLE 按键无问题（`jpt_4B9338` 的
  `switch` / `0x4B9367` 被走到）；**E2 自动**——`scenario-title-option.ts`（`cc0a4919`）点 `TITLE` 的
  `option:{x:807,y:621}`（第 3 矩形）→ `CONFIG.BIN` → `CONFIG1.BIN`；`0x41B92D` 在 `lift_cc_41B640` 的
  `switch`（`i32 4307245 → bb_41B92D`），`lift_cc_41B92D` 已不存在；动态以 `CONFIG1` 初绘
  `draw-string` type14（`sub_41B640` case14）证明 `bb_41B92D` 被执行；负对照 (640,400) ⇒ gate timeout + exit 5。
  `emu-ctl key` 仍未实现（E1 手动）；`--input-script` 仍退役；⛔ 但这不再是 P0 的 open gap。
- **`lift-aot-ir-verify` 在本机 Skipped**（PATH 无 `opt`，exit 77）⇒ `opt` 级 IR verify 未做；clang
  `-c -O2 -flto` 8/8 通过不等于 `opt -verify`。**不是 P0 引入的**，登记为环境缺口。

**P1 结果（2026-12-13，只读原型；读数是读数，不是断言；证据 `.tmp/radical-aot/p1-report.md` / `p1-layout-probe.md`）**：

| 量 | P1 读数 | 口径 / 备注 |
|---|---|---|
| 布局（两 target） | `%GuestState` **272 / 8**；`%GuestRetFull` **280 / 8**；`%LiftEntry` **16 / 8**；`%GuestRegs/Seg/FPU/XMM` = 40 / 20 / 72 / 128 | `-fsyntax-only` + `-emit-llvm` + `-fdump-record-layouts-complete`；win32 与 arm64 逐项相同；两条负对照都 exit 1 |
| `X86` 第二层 | 0..267 **逐字段全等**；`shim@272`（268..271 = 4 B 隐式 pad）；`sizeof(X86)=1784 / align 8`（win32）；host-only **272..1783** | `x86-offsets.cpp`（include 真实 `x86.h` + `x87_layout.h`）**exit 0**；`/DP1_MUTATE_SHIFT` **exit 1 / 7 条红**；`x87 64..135` 属 `%GuestState.f`，不是差集 |
| byval（v0 入向） | **272 B 双向** = 68 字 load + 68 字 store；win32 `rep movsq`（ECX=34），arm64 `bl _memcpy(272)` | `p1-abi-probe.ll`，5 callee + 5 caller，全 `noinline`；**68 / 1.36 = 50.0×** |
| byval 的写回 | **store = 0**（`byval_in_callee` 9 条 / `byval_callee` 10 条写回全被 **DSE**） | **结构性**：byval 不能承载“状态出” |
| v0（byval 进 + 280 sret 出） | callee 10 load + 12 store / 48 B；caller 272 B 拷贝 + 结果读回 ⇒ **80 字 = 58.8×** | 58.8× 是 **floor**（probe 的 caller 只消费 status/detail ⇒ 280 B 载荷其余被 DSE） |
| v0b（canonical + 8 B） | caller **0**；callee **10 load + 10 store / 40 B = 7.4×**；完整账 20 字 = **14.7×** | 两 target 同向；`call_v0b` 是尾调用 `jmp` / `b` |
| 1.5× 判据 | **结构性不可达**：1.5× = 2.04 store/call；任何边界物化 10 GPR 的 ABI ≥10 store/call = **7.4×** | ⇒ **v0 否决 / v0b 确认**；不是二选一 |
| `@lift_enter` | **2×268 B = 536 B 拷贝 / 1,072 B 流量 / dispatch**；win32 **2 次 `callq memcpy`**（不是一次内联搬运） | 内联对照：2 条 `rep movsb`（ECX=268）；arm64 2 次 `bl _memcpy` / 内联 20 ldp+20 stp（544 B，4 B 重叠） |
| `@lift_rep_bulk` | 整块 **536 B 拷贝 / 1,072 B 流量**；窄形状 24 B 每向（6 字）；**最小正确集 = 20 B 进 + 12 B 出** | 24 B 连语义都不够（漏 EAX/EFLAGS 读）；整块 = 最小正确集的 ≈17×（536/32） |
| `@lift_shim_post` | `-O2` 把 ≤8 循环**完全展开**：**243 指令 / 71 控制转移 / ≈1 KB** | 每个 shim 站点返回后调用（04 的 2,258 个站点）⇒ code-size 风险；形状写死为 cold/noinline + 真循环（**v17 拆成 wrapper + slow**，见 §3.7 v17 段） |
| `%LiftEntry` | Win64 **sret**（`leaq 40(%rsp), %rcx` + `callq` + `movq 48(%rsp), %rax`）；ARM64 **x0/x1**（`bl` + `mov x0, x1`） | `-O2`；负对照 `%GuestRet` 8 B = 寄存器返回 |
| 1.36 的出处 | `04 §4.3:339-349` + `07:170`（不是 §2 表原写的“04 §3”） | P1 §1；读数不受影响 |

- **没做（P1 有意）**：未构建 emulator / 生成器 / 产品；未跑游戏 / ctest；arm64 只到目标文件（未跑
  foreign-arch）；无墙钟 A/B（按 AGENTS §12.6 只用静态计数）；`%GuestRetFull` 只在独立 `-O2` TU 里量
  （LTO 可能内联 callee ⇒ 具体数字会变，结论不变，见 R35）；`@lift_shim_post` / `@lift_enter` /
  `@lift_rep_bulk` 的生成器代码未实现（只给 IR / C 形状）。
- **一句话**：P1 的结论不是“v0 更贵”，而是 **v0 结构上不可用（byval 不能出）且 1.5× 对任何物化 10 GPR 的
  ABI 都不可达** ⇒ **v0b 是正确性兜底 / BAIL-fallback 的 thunk；v1 是 #6 的唯一兑现路径**，
  **v11 起 v1 在 P2b 引入**（P2a 只是 scaffold，见下）。

**P2a 结果（2026-12-13，单 `define` D-ABI 原型；**读数是读数，不是最终 ABI**；证据 `.tmp/radical-aot/p2a-report.md` / `p2a-plan.md` / **`p2a-review.md`**；**已提交 `1b73d62d`**（9 文件 = 8 改 + `src/aot/guest_state.h`），M2 对齐 `e9a5a28c` / `27bc2423`）**：

| 量 | P2a 读数 | 口径 / 备注 |
|---|---|---|
| 切中的 root | **`0x42C74E`**（`sub_42C720` 的收尾块 `pop esi` / `retn`；`0x42C749 call sub_42B4B0` 的 resume） | boot→SAVE10 具名 route 的 `--profile`：**2.4%** dispatch 时间（#5 overall / #3 lifted） |
| 形状 | **1 block / 1 entry / 0 guest call / 0 shim / 0 stop** | 唯一能“只改一个 `define`”的候选；`rg 'lift_cc_42C74E'` 全树只有 `define` + `lift_table.inc:5440` ⇒ 零调用点 |
| 隔离性（OFF） | 默认 OFF 的 8 份 `.ll` 与 P0 full **8/8 SHA-256 相同**；`lift_table.inc` / `lift_pin.h` 不变 | `--proto-dabi` 缺省 0 = 产物不变 |
| 隔离性（ON） | **只有 part00 不同**；part01–07 **7/7 相同**；`lift_aot.split.txt` 只变 part00 的 sha/bytes 行 | “其余函数仍走旧路径”在**字节级**成立 |
| D-ABI 形状 | `@g_42C74E`：**9 entry load**（8 GPR + eflags）+ **10 exit store**（8 GPR + eflags + eip）+ 1 `@lift_tick_host`（**临时名**，P2b 并回 `@lift_tick`）+ `%GuestRet`；`@lift_cc_42C74E` = 同名旧 ABI wrapper（**176 B map 口径；有效指令 164 B**）；`@lookup_entry` / `@lift_enter` = 本份 chunk 的**最小骨架**（`switch i32 %kind` 恰好 2 case） | IR 头行自报 `entry-loads=9 exit-stores=10`；⛔ 不是 P2b 的最终 adapter 形状 |
| host 边界 | **2 × `memcpy(268)` / dispatch** = **536 B 拷贝 / 1,072 B 流量**（产品 objdump：两条 `movl $0x10C,%r8d` + `callq memcpy`） | native store-等价 = **137 字 ≈100.7×**（见 §3.6 的分母纪律；⛔ 不与 7.4× 相加）；**这是原型上界**（`lift_proto_end` 无条件整块 `state→cpu`，⛔ 不是 P2b 的 thunk，§3.8） |
| dispatch / bytes | boot 240：**≈77.4k**（`final-boot` 那轮 = **77,415**）/ **82,988,880 B**；SAVE10 全程：**≈171.1k**（该轮 **171,059**）/ **183,375,248 B** | **不是常量**：boot 多轮 **77,388 / 77,415 / 77,424 / 77,430**（spread 42 ≈ 0.054%）；SAVE10 **171,047–171,074**；bytes = 1,072 × 当轮 dispatch ⇒ ⛔ 不当可复跑 gate |
| 语义指纹 | boot 240：exit / frames / stop@EA / arena 三元组 / table misses **逐位相同**；SAVE10 全程：exit / stop / misses / arena 相同 | `insns` / `lookups` 随 run 长抖动，⛔ 不作判据 |
| 墙钟 | OFF 中位 **13,860 ms** vs ON **13,738 ms**（−0.88%）；spread 1.1–1.3%、帧数不同 | **不可分辨**：2.4% dispatch 份额 + 2×5 ns × 171k ≈ **1.7 ms ≈ 0.012%**（1.7 / 13,738 = 0.01237%）；⛔ 不把 −0.88% 当收益 |
| `__text` | 15,311,542 → **15,311,654 B** = **+112 B（OFF↔ON）**；wrapper **176 B（map 口径；有效指令 164 B）**；默认产品相对 P2a 之前 = **+128 B**（P0 对比，【推断】） | `llvm-size` / `.text` 段一致；`.data +280 B` 只在 ON 出现且**未归因** |
| `ret_ea` / `eip` | **`ret_ea = 0` 只测 BAIL 形状**（token 命中分支不可达：0 不是合法 next EA）；D 出口写 **`eip = target`**（旧块出口不写 `%st.eip`） | P2b 必须补 **token 命中（正常返回）/ BAIL 失配 / SEH** 三支；`eip` **消费者清单未审计完**（`aot_run.cpp:1077` 的 `r.ea = cpu_.eip`、`aot_winmm.cpp:183/215/226` 也读）⇒ 在 P2a 覆盖的 route 上指纹不变（实测），但**标【未证实】**，⛔ 不在 P2b 之前把它写成“修正”的定论 |
| canonical / 宿主 | 同步区间 = **268 B**（`%GuestState` 272 B 的 0..267；`pad2` 268..271 不参与语义）；`ProtoHost { GuestState state@0; X86* cpu; }` + `thread_local` | `guest_state.h` 的第一层断言 + `lift_abi.cpp` 的第二层（`offsetof(X86,...)` / `sizeof(X86)=1784+kStringAbiSkew`）已落；**wrapper 的 `lift_proto_end` 会覆盖 D 调用期间宿主对 `cpu_` 0..267 的写**（`p2a-review` M3）⇒ ⛔ 不是 P2b 的 thunk |
| 开关 | `LIFT_AOT_PROTO_DABI` **缺省空 = OFF**；`--proto-dabi <EA>` 缺省 0；请求了却 0 命中 ⇒ 生成器**响亮失败**（⛔ 不静默 no-op） | ON 只改一个 `define`；⛔ 不是产品开关，P2b 起由正式形状取代；**开工前先查 cache 的值**（`CMakeCache.txt` 的 `LIFT_AOT_PROTO_DABI:STRING=`；见 §12 #33） |

- **P2a 的复审（v12 / C 并入；v13 更新到今天的读数）**：`p2a-review` = **0 blocker / 3 Major + 10 Minor**。
  M2（P2a 入册 + 4 处 v9 引用改 v10）**已 4/4 落**：`e9a5a28c` 改 `guest_state.h:1/19` + `lift_abi.cpp:870`，
  `27bc2423` 改 `cmake/options.cmake:114`。M1（硬检查范围 / 措辞）**未落**——它是 **P2b 的 20 行 `Op::Call`
  扫描**，与开关处置绑定（§12 #33）；⛔ 不假装它随 scaffold 落过（§14.1 也不允许回头改 `1b73d62d`）。
  M3（canonical 第二副本）见本表 canonical 行 + §3.8 的方向不变量。

- **P2a 的边界（⛔ 不要拿它当 P2b）**：只切一个 `define`；没有 D↔old 桥 / 多函数 / shim typed / SEH / rep /
  host hook 的 canonical 同步；feeder / winmm / 嵌套泵 / `@callback_pump` / `@seh_pump` 都未接；**没有做 v1**
  （live-in/out 标量化）；**没有 typed GEP**（仍是 `getelementptr i8`）；`ret_ea=0` 只覆盖 BAIL；`ProtoHost`
  是原型类型（不是正式 `HostCtx`）。⇒ P2b 才是“v1 + 全量 host call/ret”。
- **P2a 的读数怎么用**：① 证明**单函数隔离**可做到字节级；② 给出 host 边界的**上界**（1,072 B/dispatch）；
  ③ 给 P2b 一个已跑通的 scaffold（wrapper / adapter / canonical / 断言）。⛔ 不要用它证明 v1 的成本或
  “P2b 完成”。

**P2b 的前置（v8 / M44 + M45 + v8 复审 MA1 / MA2 / MA3；v9 已把这四类文本修完；v10 / m3 统一枚举；
v11 明确：P2a **不消费**它们，P2b **必须**先修完；v12 / B + C 再加两条；v13 / m1 把 B/C 收敛成二选一）：前置集合 =
`M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3` + **P2a 开关处置（先补 M1 扫描再删，或保留 default-OFF）** +
**查 `out/CMakeCache.txt` 的值**，五处文本同一套**：
**M44（谓词 P + 完备性账 + 审计第 0 步；含 MA1）、M45（4 组单测期望）、MA2（group 4 的 engine/frame 夹具）、
MA3（gate 命令的 `\|` → `-e`，唯一可执行副本 = §5.8）必须在 **P2b** 的 gate / 单测同批落地之前落进实现/测试**；
**v12 / B + v13 / m1**：`LIFT_AOT_PROTO_DABI` / `--proto-dabi` / `lift::proto` 的处置**只有两条，且两条都要求
M1 的 20 行 `Op::Call` 扫描在场**：① **先补 `p2a-review` M1 的扫描，再删开关**（P2b 开发期由扫描守着 dabi
分支，收尾删开关）；② **保留 default-OFF 开关**（则扫描常驻）。⛔ 不允许“删了开关但没补扫描”（不设防的单函数
D-ABI 开关）、⛔ 也不允许“开关留成 ON”。（v11 已写“不是产品开关，P2b 起由正式形状取代”。）
**v12 / C + v13 / m8**：开工前查 **`out/CMakeCache.txt` 的变量值**——`Select-String -Path out/CMakeCache.txt
-Pattern '^LIFT_AOT_PROTO_DABI:STRING=$'` **必须命中 1 行**（值空 = 默认 OFF；⛔ 不要用 `grep` 输出是否为空判断：
正确状态下它仍会打印 `LIFT_AOT_PROTO_DABI:STRING=`），或显式 `cmake --preset windows-x64 -DLIFT_AOT_PROTO_DABI=`；
**cache ≠ `out/.cache/`**（clangd 索引，≈2.9k 文件）；
**P1 / P2a 不受影响**（P1 只做布局 / 原型 / 读数；P2a 只切一个无 shim / SEH / hook 的函数，不依赖同步表或
这 4 组单测）。M44 不修 ⇒ 审计**一边永远绿**（`rg 'declare .*@lift_'` 恒真）、
**一边永远红**（不过滤就红 1,346 条跨分片声明）；M45/MA2 不修 ⇒ 正确实现红、或测试在 `:1363` / `:1596`
空转、或诱导把 `stos` 改成更新 ESI（guest 可见的语义错误）；MA3 不修 ⇒ 三条 gate 恒绿、`:276` / `:297-298`
的旧注释留着也“绿”。**P2b 的 gate 文本与单测必须引用 v9 的 §3.7 / §8.2 / §5.8，⛔ 不要照抄 v7 / v8 的旧期望。**

**v1 的 P1“entry 表缩到 5,399（不动 ABI）”已删除**：只要 `LiftFn` 还返回“下一个 EA”，
任何可能在 `next` 里的 EA 都必须是表行；缩表必须在 host call/ret 之后，放在 **P3**。

**P0 不是“只做跳表”**：跳表 case 当前是独立 root，`partitionComponents` 按 root 切分量；
要发“函数内 `switch`”，必须先把 case block 并回 owner 分量（或 clone）——这就是函数边界恢复。

**P2b 的“全量 host call/ret” = 删掉 callee 侧的 `structuredRoot` gate**：当前 `emitCall` 的 callee 侧仍是
`structuredRoot(owner)`（`lift_gen_emit.cpp:4858-4860`；`HOST_CALL_NONSTRUCT=ON` 只放宽 caller 侧），
`structurable ≈ 9,533` / 10,979 ⇒ 1,446 个非结构化函数仍会 `ret i32`。**P2b 必须让它们走
`%GuestRet` + BAIL/状态回退**（D7 的具体形状在 P2b 实现时定，见 §12）。**缩表仍在 P3**（缩表依赖
host call/ret 已覆盖全部函数；顺序不变）。

**P0/P1 前必须先解决的 4 件事（D1 / D11 / D12 / D13）——v5 状态**：

| # | 项 | v5 的解决位置 | 状态 |
|---|---|---|---|
| D1 | 状态真源 / 搬运形状、v0 用 byval 还是 `(ptr,ptr)` | §3.2 / §3.6 / §3.8 | **已解决**：canonical 是**边界**唯一真源（v1 直接调用链用 live-in/out）；无 byval；v0 = 280 B 原型、v0b = 8 B |
| D11 | `@seh_probe` / `lift_stop`→`status=3` 的协议 | §6.4 / §6.5 | **已解决**：谓词 + 产生者 + 泵 |
| D12 | U/D-ABI 的 adapter / `lift_dyn` 签名 | §3.2 / §4.2 / §4.3 / §5.7 / §5.8 | **已解决**：`@lift_dyn`/`@lift_dyn_u` 生成 adapter；旧 C++ 退役 |
| D13 | `%GuestState` 的 size/align / `%GuestFPU` 10 B vs double | §3.1 / §3.5 | **已解决** |

## 8. 验收

### 8.1 语义指纹（唯一语义门）

按 AGENTS §12.6：**`exit` + `frames` + `stop @ <EA>` + arena 三元组 + `table misses` 逐位相同**。
`insns` 有 ~0.2% 墙钟抖动，**不作判据**；逐帧整帧 hash 已删（2026-12-10），不要重新引入。

### 8.2 静态计数（IR / 表）

| 计数 | 口径（目标） | 用途 |
|---|---|---|
| `lift_table.inc` 行数 / `lookup_entry` 表项 | **≤ 5,506**（P3 上界；迁移期含临时行 5,507；hook inline 口径 5,504；P4 证死 6 个内部 entry 后 5,500） | P3/P4 |
| `define @g_*` / `define @u_*` / `switch i32 %ea` | 5,496 个 D 函数 / 4 个 U 函数（10 个 U entry） | P3 |
| `getelementptr i8, ptr %cpu, i64 *` | **0** | P1/P6 |
| `.ll` 里的 `1664` / `616` / `1696` | **0**（只许在 helper 的 C++ 实现里） | P1/P6 |
| `getelementptr i8, ptr %state, i64 <N>` | **0**（v11 / P2b：只许 `%GuestState` typed GEP 的字段路径；`%state` 的字节常量 = 0；P2a 仍是 `getelementptr i8, ptr %host, i64 0`，⛔ 不要把它当最终形状） | P1/P2b/P6 |
| `@lift_stop(` 的 declare | **0**（改 `@lift_stop_d` / `@guest_exit_u`） | P2b |
| `call @lift_cc_*` / `tail call` / `call @lift_dyn` | 随 P3 下降；D-ABI 不以 `i32` 为返回 | P2b/P3 |
| `ret i32` / `ret %GuestRet` | `ret i32` **只**在 4 个 U 函数（10 个 entry）+ `@lift_dyn_u` / `@lift_dyn` / `@lift_enter` 三个 adapter 里（minor 3；v3 的“只在 4 个 U 函数里”漏了 adapter）；**v1 的 specialized body 用 `%g_F_out`**，不是 `ret i32` | P2b/P3 |
| **`st_abi` 账本**（① `%st` ABI store/load + ② `st_abi_arg_store`；§3.6 的定义） | **v13 / A1（v14 / N1 改行标题、v14 / A1 N4 改口径）：`st_abi` 账本 = ① `st_abi_store/load`（canonical `%st` 分量；下面所有 gate / 3,572 只对它）+ ② `st_abi_arg_store`（直接 call site（callee 已知；含 thunk→specialized 的配对调用）写 `%ins` 的落内存字段 store，分母 = guest 入口数（thunk 路径 = thunk 入口数，含宿主 callback / feeder / winmm / SEH / BAIL）；含 9–16 B 临时副本、参数溢出、sret 返回缓冲写回；≤8 B 聚合拆字段进寄存器 = 0；⛔ 不进 `host_bytes`）**。① 的读数：**`st_abi_store/load`**：178,501 / 142,948 → **P2b：直接 call/return 站点 = 0**；**P3.5：整棵树热路径 = 0**；分母 = **3,572**（3,566 + direct 6）+ thunk；**3,580** 只在“含 `GuestFPU` 8”时作真边界合计；⛔ 不写“全量 3,566”，⛔ 不把 3,580 叫 `%st` 分母（minor 1） | P2b / P3.5 / 回归 |
| `fault_state_store`（fault 冷块，单独计） | **只在 fault 冷块**（`@guest_exception` / `@guest_exit_u`）；正常路径 0；`LIFT_FAULT_STATE=0` 时 0；只写 GPR+eflags+esp+eip，不写 x87/XMM；**内存 fault（`@guest_fault`）不写**（M41） | P2b / P3.5 |
| `fpu_state_store`（`GuestFPU` 边界，单独计） | `lift_x87_sem` 的 8 个 store（写 `%GuestFPU` 槽，**不是 `%st`**）；不进 `st_abi`（minor 1） | P3.5 |
| `shim_bytes`（helper 边界字节） | **按来源、单位 = 同步次数 × 40 B（v1 活镜像；268 B 见 §3.7 的"同步宽度"段）**：③ = `@shim_stub` **2 次单向同步**；direct clock/peek 快路径 = 2 次；**`@lift_rep_bulk` = 2 次/次；`@lift_host_hook` = 2 次/次；`@lift_instr_hook` = 0**（v7 / B18）；①②④⑤ = 0（`lift_shim_import` / `_reg` **不执行 shim**，⛔ 不再写“每个 shim 4×268”）（B17 / minor 7）；P2b 起实测，P5 只降 shim 那一档。**不含 host 边界的同步**（见下一行 `host_bytes`） | P2b / P3.5 |
| `host_bytes`（host 边界字节） | **v11 / v1（v12 / m3 改单位）**：**单位 = 同步次数 × 268 B、按方向（in/out）分报** —— ★ **v1 实现 = 每向 40 B 活镜像**（§3.7 的"同步宽度"段），268 B 是 canonical 权威化后的最终 ABI；**正常 dispatch 0 次 + 宿主边界的同步次数**（`@seh_pump` 入口 1 次、一个泵轮次 2 次；`@callback_pump` / feeder / winmm / context 同口径），两个数都报；live-in/out 的字段搬运单独计（`st_abi_arg_store`，v13 / A1），不是 0 B；**不含谓词 P helper 的 2 次单向同步**（那是 `shim_bytes`）；**P2a 原型**是每次 dispatch 536 B 拷贝 / 1,072 B 流量（2 次 `memcpy`；P1/P2a 读数）——那是**上界**；**不并进 `shim_bytes`**（分母不同：dispatch vs helper 站点）；**⛔ 不含 9–16 B live-in 的调用点副本**（v13 / A1：那只落 `st_abi_arg_store`）；⛔ 不写“2×268 B/次” | P2a / P2b / P3.5 |
| helper 的 canonical 同步（形状） | **满足 §3.7 谓词 P 的 5 个 helper**：`@lift_clock_ms_direct` / `@lift_peek_direct` / `@shim_stub` / **`@lift_rep_bulk`** / **`@lift_host_hook`** 的调用点——返回后 `%bb_<resume>` / **`st_done_` 合并块** / host-hook 之后的块内 `loadReg` 必须看到 **helper 写完**的值；**`@lift_instr_hook` = 只读（0 B），判据 = 装 dispatch sink + 铺 engine/frame 后调用前后 canonical 逐字节相同**（M45 / v9-MA2：只装 hook 会在 `instr_hook.cpp:1596` 或 `:1363` 早退）；P2b 单测 4 组按 §3.7 的 v9 期望（`stos` 的 ESI 不变 / `n = count × size` / clock 的 `cpu_.running` / recovery 先 `resetHostHookState`） | P2b |
| **同步表完备性**（v8 / M44 + v9 / MA1） | **第 0 步**：`rg '^declare .*@' out/aot/lift_aot.part*.ll` 排除 `@llvm.*` 后，先排除**跨分片 guest 函数声明**（今天的 `@lift_cc_*` = 1,344 unique / P2b 起 `@g_*` / `@u_*`）与**生成的 IR adapter**（`@lift_dyn` / `@lift_dyn_u` / `@lift_shim_post`）及旧名 `@lift_stop`——否则今天会红 **1,346 条**与 helper 无关的项；**过滤后**：1) 每个符号 ∈ §3.7 helper 表；2) 满足 §3.7 谓词 P 的 5 个符号 ∈ §3.8 同步表；3) 其余符号在 §3.7 的“完备性账”里显式落一类（只读 0 B / 不经 `cpu_` 0 B / 由其它提交点覆盖）。⛔ 不用 `rg 'declare .*@lift_'`（恒真）；⛔ 不写“每个 `extern "C"` 都在同步表” | P2b 前修完 M44；P2b / P6 各审计一次 |
| `::lift_dyn` 回退（P3 gate） | **三条 gate 全 0**（可执行命令 = §5.8 的三条；本行只给判据 + 覆盖范围，⛔ 不复制命令）：① `.cpp` 的 `::lift_dyn`；② `.h` 的“唯一回退 = `lift_dyn`”契约注释（含 `lift_dyn(cpu, regv)`，`:276` / `:297-298`）；③ `.cpp` 注释面（覆盖 `:511 / :528-529 / :541 / :559` 四处**不含 `::`** 的注释；旧 `lift_dyn` 实现段 `:767-832` 先整段删再跑）。**v9 / MA3 + v10 / m1**：表格里⛔ 不许出现 `\|` 形态的 gate（ripgrep 里它是**字面竖线**，实测 0 命中、exit 1）；alternation 用多次 `-e`，命令文本**只在 §5.8** | P3 |
| 间接 `jmp` 站点的 `switch i32 %kind` | **全树每个 `switch i32 %kind` 恰好 2 个 case**（kind 0 / 1；miss 走 label）——v7 / minor 4：这样**不需要**定位站点（三个 adapter 本身就是 2 case + default，与站点内联的两臂同形）；⛔ 出现第 3 个 `i32 <常量>` case 即红。**v9 / m3**：gate 必须同时要求 **`switches ≥ 1`**（今天的生成物 `{switches: 0, bad: 0}` 是**空集**；**P2b** 起 = 3 个 adapter + 站点内联的两臂），**P2b 之前**本条只是前条件检查、⛔ 不能当 M40 的绿 | P2b/P3 |
| `%GuestState` size / align | **272 / 8**（两目标一致） | P1/P6 |
| `%GuestRet` / `%LiftEntry` | **8 / 16**（`alignof` 4 / 8）；`%LiftEntry` 在 Win64 是 **sret**（不是 RAX:RDX），ARM64 是 x0/x1。**P1 已实测**：Win64 `leaq 40(%rsp),%rcx` + `movq 48(%rsp),%rax`、ARM64 `mov x0,x1`、8 B `%GuestRet` = 寄存器返回 | P1 |
| `@lift_shim_post` 的形状 | **front wrapper `noinline` + slow `cold noinline`**（v17 拆分）；五分类的真循环（`llvm.loop.unroll.disable`）在 slow 里；`llvm-objdump` 的指令行数：**wrapper ≤ 100**，slow 单列 `cold`，**wrapper/slow/total 同报**（P1 展开版 243 / 71 控制转移） | P2b |
| `@lift_enter` 的 host 边界成本 | **P2a 原型**：每次 dispatch **2 次 `memcpy(268)`**（objdump 可见）、**1,072 B 流量**（536 读 + 536 写）；**v11 / v1**：正常 dispatch **0 次全量 `memcpy`**，2×268 只在真边界（§3.6 / #66）；⛔ 不是一次 16 B 搬移 / 一次 `rep movsb`；⛔ 不把 1,072 B 写成 v1 的每 dispatch 税 | P2a / P2b |
| `X86` 的 host-only 边界 | `offsetof(X86, shim) == 272`；`sizeof(X86) == 1784 + kStringAbiSkew`（win32 1784 / mac 1776）；`offsetof(X86, running/insns/stop_why) > 268`；`x87 64..135` 属 `%GuestState.f` | P1/P6 |
| `kHostCtxStateOff` / `@guest_state` | 字面量 `getelementptr i8, ptr %host` 只许 1 个常量（0）；`lift_abi.cpp` 不含 `HostCtx` | P1/P6 |
| D 函数入口的第一条 `%st` 访问 | **v0b thunk：load**（canonical→SSA），不是 store；**v1 specialized body：没有 `%st` 入口访问**（live-in 参数）；`%bb_<resume>`（thunk/BAIL 路径）同 load | P2b/P3/P6 |
| `%bb_<resume>` / 泵返回块 | 首个 `%st` 访问是 **load**；fault 冷块的 store 必须排在 load 之后（M34） | P3/P6 |
| `call @lookup_entry` 的 `%LiftEntry` 返回 | Win64 隐藏 sret 指针（RCX）；P1 的 clang probe 读数 | P1 |

### 8.3 动态计数器（显式、opt-in、默认零成本）

在 `DispatchStats` / `HostContext` 增加只读计数器；默认关闭，打开时停机打一行：

| 计数器 | 含义 | 用于 |
|---|---|---|
| `host_call` / `host_ret` | 实际执行的 `@lift_enter` / 令牌命中（P2a 每块、P2b 每函数、P3 每函数；报告必须写明） | P2b/P3 |
| `bail` | 令牌失配 / BAIL | P2b/P3 |
| `lift_dyn_miss` | 间接目标不在 shim/entry 表 ⇒ 响亮停 | P0/P2b |
| `entry_miss` | `lookup_entry` miss（含 BAIL target）——**P4 gate 必须 0** | P3/P4 |
| `u_entry` / `u_bridge` | U 入口调用 / D↔U 桥次数 | P4 |
| `u_jmp` | 间接 jmp 命中 U entry（`_JumpToContinuation` 那条）的次数 | P4 |
| `seh_pump` / `pump_resume` / `pump_stop` | 同步泵次数 / 泵出 resume / 泵出停 | P4 |
| `callback_pump` / `callback_resume` / `callback_other` | 同步回调泵 / `resume` 次数 / 走另一条机制的次数 | P2b |
| `callback_not_entry` | **④ 入口不匹配 ⇒ ⑤ 降级一次**的次数（v7 / M42；**P2b 之前是【未证实】**——若恒 0，M42 降为口径问题，但**不撤**这条降级：它保的是合法性，不是频率） | P2b |
| `shim_continue` | shim helper 返回 ③ 桩 EA 后由 `@shim_stub` 继续的次数 | P2b |
| `shim_bytes` | helper 边界实际搬运字节（**按来源、单位 = 同步次数 × 40 B（v1；268 B 见 §3.7）**：③ `@shim_stub` = 2 次；direct clock/peek = 2 次；**`@lift_rep_bulk` = 2 次/次；`@lift_host_hook` = 2 次/次；`@lift_instr_hook` = 0**（v7 / B18）；①②④⑤ = 0；**不含 host 边界**） | P2b/P3.5 |
| `host_bytes` | host 边界实际搬运字节：**v1 = 正常 dispatch 0 次 + 宿主边界的同步次数 × 40 B（每向；268 B 见 §3.7）**（P2b；**不含 helper 的 2 次**，那是 `shim_bytes`；**⛔ 不含 9–16 B live-in 的调用点副本**——v13 / A1 记 `st_abi_arg_store`）；**P2a 原型 = 每次 dispatch 536 B 拷贝 / 1,072 B 流量**（2 次 `memcpy`）——那是上界；⛔ 不并进 `shim_bytes`（不同分母：dispatch vs helper 站点） | P2a/P2b/P3.5 |
| **`host_full_copy`**（v12 / m8） | **整块 268 B 全量 memcpy 的同步次数**（在 `lift_proto_*` 式的整块拷贝处 +1；**按方向分 in/out**）；P2b 的 gate 要求 **正常 dispatch = 0**；配套静态判据：thunk / 派发路径的 objdump 里 **`movl $0x10C` = 0**（P2a 的 wrapper 有 2 条） | P2b |
| `u_host_miss` | `@u_host` 指针校验失败（响亮停） | P2b/P4 |
| `fault_state_store` / `fault_precise` | fault 冷块提交次数 / 精确 EA 命中次数（**`@guest_exception` / `@guest_exit_u` 那条**；内存 fault 不计入 `fault_state_store`，M41） | P2b |
| `st_abi_store` / `st_abi_load` | ABI 物化的 `%st` store/load（**P2b：直接 call/return = 0**；P3.5 gate 的分母 = 3,572）。**v13 / A1 单列 `st_abi_arg_store`** = 直接 call site（callee 已知；含 thunk→specialized 的配对调用）写 callee `%ins` 的**落内存** store 次数（含 9–16 B 临时副本 / 参数溢出 / sret 返回缓冲写回；**≤8 B 聚合拆字段进寄存器 = 0**；**分母 = guest 入口数**（thunk 路径 = thunk 入口数，含宿主 callback / feeder / winmm / SEH / BAIL）；⛔ 不记 `host_bytes`；P2b 逐函数报；v14 / A1 N4） | P2b/P3.5 |
| `fpu_state_store` | `lift_x87_sem` 的 `GuestFPU` store（8 个；**不是 `%st`**） | P3.5 |
| `hot_st` | shim/rep/hook/stop 边界的 `%st` store 次数 | P5 |
| `seh_enter` / `seh_unhandled` | SEH 进入 / 未处理 | P4 |
| `shim_miss` | 桩页内但注册表没有 | P2b |

> 计数器是**观察**，不是“断言当前取值”的 test；读数进文档，不进 test（AGENTS §10 / §12.6）。
> `host_call` 在 P2a / P2b / P3 的口径不同（每块 / 每函数 / 每函数），报告必须写明是哪一个。

### 8.4 性能口径（`boundary ns` 只作归因）

- **`boundary ns/回合` 只作归因，不作判据**（AGENTS §12.5）。
- 效率判据优先用**静态计数**（`llvm-objdump -d` 的指令行数）；`.ll` 行数不是效率指标。
- profile 的键是 **guest EA / `ir_block_id`**（用户裁决 #1）；host PGO/BOLT 只作单端调优。
- v0/v0b/v1 的成本必须用 P1 / P2a / P2b / P3.5 的 objdump 读数说话；⛔ 不写“可被标量化”。
- **v11 的分母纪律**：7.4×（IR 字段计数）与 100.7×（native store-等价）是**两个视图**，⛔ 不相加；
  `st_abi` ① 的分母 = guest call、②（`st_abi_arg_store`）的分母 = **guest 入口数**（thunk 路径 = thunk 入口数；v14 / A1），
  `host_bytes` 分母 = host dispatch；墙钟只作归因（P2a 的 −0.88% 不可分辨）。

### 8.5 Quit gate

- 只在 **P4** 收口；route 见 §6.6。
- P2a / P2b 的 Quit smoke 只证明“旧路径没回归”，**不能**证明 P2b 的 D-ABI / SEH。
- P4 必须同时测 **Quit / ESC / 关窗** 三条；任何一条 `exit != 0` 或 `stop@` 出现 ⇒ 红；
  并且 `entry_miss = 0`（B12 的新 gate）、`seh_unhandled = 0`、`pump_resume ≥ 1`。

### 8.6 每阶段 gate 一览

| 阶段 | 语义门 | 静态门 | 动态门 |
|---|---|---|---|
| P0 | E1/E2 route 指纹（**已关闭 2026-12-13**：E1 手动 + E2 自动 `cc0a4919`） | **70 表 / 714 项 / 636 distinct**；devirt 64 site / 569 case / 568 merged；剩余 6 张跳过表 / 90 fallback + 55 无 site block 的项仍走 `@lift_dyn`（不 miss，EA 仍在入口集） | `lift_dyn_miss=0`；E1 手动 TITLE 按键 + E2 `scenario-title-option.ts`（807,621）⇒ **语义门已关闭** |
| P1 | 原型 route 指纹（**P1 未跑真游戏，指纹留 P2a**） | 布局 probe（272/8，两目标**逐项相同** + 两条负对照 + 对 `X86` 的 offsetof（`shim@272` / `sizeof(X86)=1784+skew`））；**v0 否决 / v0b 确认**（50.0× / 58.8× / 7.4× / 14.7×；1.5× 不可达）；`@lift_enter` 1,072 B/dispatch；`@lift_rep_bulk` 20/12 ≠ 24；`@lift_shim_post` 243 指令（形状写死）；`%cpu`=0（原型） | —（P1 只读，无动态门） |
| **P2a** | boot 240 + SAVE10 指纹（**已跑；已提交 `1b73d62d`**） | 默认 OFF 的 8 份 `.ll` 与 P0 full **8/8 字节相同**；ON **只改 part00**；wrapper **176 B（map；有效 164 B）**；`__text +112 B`（OFF↔ON）；`switch i32 %kind` 恰好 2 case（最小骨架）；⛔ 这些是**一次性人工读数**，按 AGENTS §18 不进常驻门禁（`p2a-review §1.5`） | **≈77.4k / ≈171.1k dispatch**（多轮 77,388–77,430 / 171,047–171,074；**记录，不是可复跑 gate**）；**1,072 B × dispatch**（82.99 / 183.38 MB）；`ret_ea=0` **只测 BAIL**；⛔ 不是 P2b 的 gate |
| **P2b** | boot + SAVE 指纹（**M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3 必须先修完；P2a 开关先处置（先补 M1 扫描再删 / 保留 default-OFF）、cache 的值先查**） | `@lift_dyn` / `lookup_entry` / `@lift_stop_d` / `@seh_pump` / `@callback_pump` / `@shim_stub` / `@in_stub_page` 签名齐；`1664/616/1696`=0；**`structuredRoot` 不再是 callee 判据（1,446 个非结构化函数走 `%GuestRet` + BAIL/回退）**；shim 五分类的 ③/④ 各至少一条；helper 的 canonical 同步单测 4 组按 §3.7 的 **v9** 期望；**同步表完备性按 §8.2 的 v9 行（含第 0 步过滤）**；**④ 只判 active、泵入口校验 `%next` 不匹配 ⇒ ⑤ 降级**（M39 + M42）；`@lift_shim_post` **front wrapper 指令行数 ≤100**（slow 单列；wrapper/slow/total 同报）；**v1 的 specialized / thunk 两形**；**typed GEP**；**生成物形状夹具**（具名用例：`@g_*` 两形 / 直接 call 站点无 `%st` 访问 / thunk 入口首访 load / `switch %kind` 2 case） | `host_call`/`host_ret`/**`host_bytes` = 正常 dispatch 0 次 + 宿主边界“同步次数 × 40 B”（v1 每向；268 B 见 §3.7）**/`host_full_copy`/`lift_dyn_miss`/`shim_miss`/`fault_state_store`/`shim_bytes`（按来源）/`callback_pump`/`shim_continue`；**`ret_ea` 的正常返回 / BAIL / SEH 三支各至少一次动态命中**；**`fault_state_store` 只来自 `@guest_exception` / `@guest_exit_u`**（M41） |
| P3 | boot + SAVE + Quit（旧路径）指纹 | **≤ 5,506**（临时行先删；或 5,504）；resume/switch 下降；**`structuredRoot` 已在 P2b 删除**；4 个混合分量切分；旧 C++ `lift_dyn` 消失；**§5.8 的三条 gate 全 0**（`.cpp` 的 `::lift_dyn` + `.h` 的 `:276` / `:297-298` 契约注释 + `.cpp` 注释面；v7 / minor 1 / v9 MA3 / v10 m1：命令只在 §5.8，本行只引用）；**全树每个 `switch i32 %kind` 恰好 2 个 case 且 `switches ≥ 1`**（v7 / minor 4 + v9 / m3） | `entry_miss=0` |
| P3.5 | 同 P3 | **v1 已由 P2b 引入**：本阶段只做**整棵树**的热路径 `%st` ABI = 0；`st_abi_store/load` = **3,572** + thunk（3,580 含 `GuestFPU` 8，单列 `fpu_state_store`）；`fault_state_store` / `fpu_state_store` / `shim_bytes` / `host_bytes` 单独报；`ret i32` 只在 U+adapter；v0b thunk 入口首访是 load、v1 specialized 入口无 `%st` 访问 | — |
| P4 | Quit/ESC/关窗指纹 | 2 根 + 6 内部（P4 证死后回 5,500）；`@guest_exception`/`@guest_exit_u`；`@seh_probe` 只认 `0x513B90`；5 条合成夹具；`seh_bad_return` 窄判据 | `seh_enter`/`seh_unhandled`/`seh_pump`/`pump_resume`/`u_entry`/`u_bridge`/`u_jmp`；**`entry_miss=0`** |
| P5 | shim route 指纹 | 热 shim `%st` 为 0 | `hot_st` |
| P6 | 同 P3 | `%cpu`=0；`616/1664/1696`=0；`%state` 字节常量=0；`kHostCtxStateOff` 只出现 0；两目标 `.ll` diff + 布局 | — |

## 9. 风险 / 前置（接受，逐条写“为什么 / 何时验证 / 失败症状”）

| # | 风险 | 为什么接受 | 何时验证 | 失败症状 |
|---:|---|---|---|---|
| R1 | **v0 的 280 B sret / v0b 的每次 call 提交**（M13） | **P1 已量**：byval 50.0×、v0 58.8×（floor）、v0b 7.4×（完整账 14.7×）⇒ v0 否决、v0b 确认；**v11：v0b 只做 BAIL/fallback 的 thunk，v1 在 P2b 上热路径** | P1 已完成；P2a 已用真实 LTO 构建物读 host 边界（1,072 B/dispatch）；P2b / P3.5 复读 | 每次 call 的 store/load 远高于 1.36 store/call（**1.5× 结构性不可达**）⇒ v0b 只作兜底；v1 gate 见 §3.6 |
| R2 | **x87/seg 的 target-dependent**（B5） | 当前 IR 直接 GEP `%cpu` + `kStringAbiSkew`；v5 用 `%GuestState` + helper | P1 原型 / P6 审计 | 同一份 `.ll` 在另一后端编译失败/偏移错；`%host` null 解引用；x87 读写错槽 |
| R3 | **host hook / 99 / SEH entry 缺口**（B2） | 5,500 是承诺表；2,790 不承诺的进入即响亮停 | P0 补 99；P2b/P3 hook；P4 SEH | skip-logo 静默失效；boot 停 `0x4BAA33`/`0x4BA718`；Quit 停 `0x513B90` |
| R4 | **P1 顺序 / 缩表不可提前**（B3） | 不改 ABI 就删 resume ⇒ 合法返回点 miss | P3 | `guest ret` 弹到 resume 时 `entry_miss` |
| R5 | **shim 间接目标**（B4） | poly 桩的 `jmp [IAT]` 槽是桩页 EA，靠 ladder 分流 | P2b | 一启动就停（每个 Win32 调用都 miss） |
| R6 | **fault 现场的精确性**（M15 / M27 / M29 / M41） | `@guest_exception` / `@guest_exit_u`（SEH / `#DE` / SSE）只在 fault 冷块提交**当前** GPR+eflags+esp+eip（正常路径 0 store）；**内存 fault（`@guest_fault`）只有最近一次提交 + side table，不声称精确**（M41） | P2b | 第 1 档的 fault 报告与 fault 指令处的寄存器 / esp 不一致（EA 已精确）；`fault_state_store` 在正常路径非 0 ⇒ 发射器把提交放错了块；若有人把第 2 档也写成“精确” ⇒ 文档缺陷（不是实现缺陷） |
| R7 | **S7 `structuredRoot` gate**（M3） | 只放宽 caller 侧时，1,446 个非结构化 callee 仍 `ret i32` | **P2b**（“全量 host call/ret”的判据之一） | 表缩不到 5,506；1,446 个函数继续派发；若 P2b 结束时 gate 仍在 ⇒ P2b 未完成 |
| R8 | **回调 / feeder / winmm 仍绑旧 `LiftFn`**（M4） | P2b 统一 `@lift_enter` wrapper + `@callback_pump` | P2b | 回调不返回 / 音频 fill 停 / winmm 第二上下文崩 |
| R9 | **4,570 / 61 的未知项**（M6） | 2,790 不承诺；1,627+115 可能含正常回调 | P0/P3 | 玩家路径进入未承诺 EA ⇒ `entry_miss` |
| R10 | **1,186 异常 vs 只有 2 个 handler**（M9） | 只有 E5 有崩溃史；其余 handler 不在表里 | P4 | `#DE`/对齐路径 `UnhandledException`；高频则登记缺陷单 |
| R11 | **tail / host 栈**（用户裁决 #4） | 不设守卫；`musttail` 只作实现选择；v1 的异签名尾调用多一帧 | 里程碑抽检（可选） | 深递归宿主栈溢出；按缺陷处理 |
| R12 | **x87 精度**（M20，既有） | 8 B double 槽 + 10 B 内存格式转换；偏差见 `fpu_bridge.h` §3 | P1/P6 | 浮点结果偏离；必须在文档写成显式裁决（本文件 §3.5） |
| R13 | **U/D-ABI 并存**（M7） | SEH 冷路径保留 U-ABI；迁移期需要 kind 标签 | P2b/P3 | 调用点按错签名调用；栈错位/崩溃 |
| R14 | **shim typed ABI 推迟**（用户裁决 #5） | `timeGetTime`/`PeekMessageA` 快路径已存在 | P5 | 热 shim `%st` 未清零（不是正确性）；shim 的 2 次单向同步成本见 §3.8 |
| R15 | **4 个混合分量的 168 个 entry**（B8/M18） | 目标只留 10 个 U entry；其余是 IDA 起点（进 5,496）或 resume（P3 删） | P0/P3 | P3 表项远大于 5,506；U entry 与 D 函数重复 |
| R16 | **`u_host(state)` 的 canonical 约定**（B8） | U-ABI 没有 `%host`；用 thread-local 当前 `HostCtx*` + 指针相等校验 | P2b/P4 | 对非 canonical 指针调 `u_host` ⇒ 校验失败（响亮停）；单测钉住 |
| R17 | **`%GuestState` 与 `X86` 前缀漂移**（M21 / P1-6） | 0..267 有意同布局（P1 逐字段全等）；两层 `static_assert` + `offsetof(X86,shim)==272` + `sizeof(X86)==1784+kStringAbiSkew` 钉住；`x87 64..135` 属 `%GuestState.f` | 每次改 `X86` 字段顺序 / `ShimState` 的 STL 布局 | 改 `X86` 未同步 ⇒ 构建红（不是静默）；若把 1784 写死跨平台 ⇒ mac 构建红 |
| R18 | **hook 的迁移形状**（B10/M19） | 2 个 hook 是函数中段 block；迁移期 U-hook 单入口，目标可 inline | P2b/P3 | 切分代价过高 ⇒ P3 改 inline，表 5,504（必须报实际值） |
| **R19** | **同步 SEH 的宿主栈加深**（B12） | 每个 handler/catch 续延多一层 `@lift_enter`（冷路径）；用户裁决 #3/#4 明示接受 | P4（`LIFT_SEH_TRACE=1`） | Quit 的宿主栈比 v3 深 2–4 层；爆栈按缺陷 |
| **R20** | **BAIL 逐帧匹配的语义扩展**（B12 / 待点头 2） | 只认本站 `%resume`；递归同址按 **LIFO 最内层先匹配**（不是“至多一帧”）；不命中 = 响亮停 | P3/P4 + 递归同址夹具 | 若出现“该停却续接”，说明某帧的 `%ret_ea` 与 guest 返回地址错配 ⇒ 缺陷；若同一 `%ret_ea` 有两个不同来源的语义歧义 ⇒ 缺陷 |
| **R21** | **`@seh_pump` / `@callback_pump` 依赖 `@lift_enter`（runtime → 生成物）** | 用**安装的函数指针**（与 `liftDynLookup` 同型），⛔ 不让 runtime 直接引用生成的符号。**v7 / M42**：`@callback_pump` 的 ⑤ 降级也复用**同一个**安装点（⛔ 不为 `@lift_dyn` 加第二个） | P2b 链接期 | 测试 exe 出现 undefined symbol ⇒ 说明漏了函数指针 |
| **R22** | **v1 的 per-function 签名不可实现**（v11：已提前到 P2b 的关键路径） | 备选 = **v0b thunk 兜底**（正确性不变、成本回到 7.4×）或统一 registers-ABI（§3.6），两者都满足 #6 的“不落 `%st`”（统一 ABI 仍 `%st`-free）；**聚合落点也是风险（v12 / A 拆开）**：**Win64 实参 >8 B 走调用点内存副本 / 返回 >8 B 走 sret**（16 B `%LiftEntry` 已实测 sret），**ARM64 实参/返回 ≤16 B 才走寄存器**⇒ live 集合要按平台阈值拆（§3.6，P2b 逐函数量） | **P2b**（先做 specialized 的可行性读数 + 每个热函数的 **live_in_bytes / live_in_shape / n_scalar_args / live_in_st_abi_loads / live_in_st_abi_stores / live_out_total_bytes / live_out_payload_bytes / sret? / memarg?**（v14 / N3：与正文 10 列同步））；P3.5 只在 per-function 不可实现时切统一 ABI | thunk 数量 / 代码膨胀失控 ⇒ 切统一 ABI 并报读数；若退回“全部 v0b” ⇒ #6 不能兑现，必须请用户裁决（⛔ 不静默）；若 live 集合超平台阈值且无法拆 ⇒ 按“不是零成本”如实报并落进 `st_abi_arg_store`（调用点分量，分母 = guest 入口数；⛔ 不记 `host_bytes`），⛔ 不写成寄存器返回 |
| **R23** | **`0x41389A` 的 ebp/esp 由 `Seh` 状态机负责** | 现状已能走通 Quit（E5 的 `b6fb6d27`）；v5 不改 `seh.cpp` 的寄存器恢复 | P4（`LIFT_SEH_TRACE=1`） | `retn` 弹出错地址 / esp 不对 ⇒ `entry_miss` 或 `stop@` |
| **R24** | **shim 五分类的 ③/⑤ 走不到**（B15） | ③ 是 `lift_shim_*` 的唯一慢路径；⑤ 是槽原值 / 回退。**P2b** 的 gate 要求两类都有动态命中；走不到 ⇒ 说明真实路径没被覆盖，不是“可省” | **P2b** | `shim_continue` 或 `callback_other` 恒 0；某个 shim 调用被误判成 ④ ⇒ **一次 ⑤ 回退**（v7 / M42，`callback_not_entry` 计数），回退也 miss 才响停 |
| **R25** | **两条回调机制统一到桩页续延**（B15） | `GuestCallStack` 的续延改成 `lift!__guest_continuation` 内部 shim；`__guest_callback_return` 保持现状；`@callback_pump` 只做“嵌套 lift + 桩分派” | P2b | 回调 `ret` 落到桩 EA 后没人认领 / 多回调枚举停 / `calls_.resume` 返回 false |
| **R26** | **fault 冷块的提交是否真的只在 fault 时执行**（M27） | 发射器把提交放在 fault 分支的冷块（与现有 `emitStop` 的 `syncBeforeHostCall` 同形）；正常路径不执行 | **P2b**（`fault_state_store` 静态 + 动态） | 正常路径 `fault_state_store` 非 0 ⇒ 提交被放到了热块；fault 报告 esp 仍旧 ⇒ 提交顺序错 |
| **R27** | **`%LiftEntry` 的 sret 成本**（M31） | 16 B 聚合在 Win64 走 sret（多一个隐藏指针参数）；IR 内部仍自洽；**P1 已实测 sret（`leaq 40(%rsp),%rcx` / ARM64 `x0/x1`）**；是否拆成 `{i64 packed}` 仍是 P1 的开放决策 | P1 已完成读数；拆包 = P1 决策 | 若拆包则改 `lookup_entry` 的 C++ 镜像与 `@lift_enter`；若不拆，R27 的成本按 sret 接受 |
| **R28** | **新增 helper 又漏进同步表**（v7 / B18 的复发面；v8 / M44 收成谓词 P） | 类本身（“满足谓词 P ⇒ 必须双向同步”）已经写死，且 §8.2 有“同步表完备性”行；但**表是文本**，漏项不会自己红 | 每次新增 / 修改 `extern "C"` helper（§3.7 的表头规则与完备性账）；P2b / P6 各审计一次 | **静默错值**：回 resume 块 / `st_done_` 合并块重载到调用前的 EAX/ESP/ECX/EDI（`movs` 的 ESI）；症状是 `timeGetTime` 返回值错、`rep` 寄存器面回退、recovery 失效 —— 都不报错 |
| **R29** | **P0 的 `__text` 固定成本**（P0 报告 §3.6） | 15,138,358 → 15,311,414 B = **+173,056 B / +1.1432%**；【推断】主要是 99 个新函数的 prologue + 入口 switch（99 × ~1.7 KB ≈ 168 KB），devirt 不复制 case 代码 | P0 已量；要分离“99 根 vs devirt”需下一轮做 `LIFT_AOT_DEVIRT_JMPTAB=OFF` 全量 A/B（OFF 仍是 gen99，见 R32） | 只是体积 / I-cache 风险，不是正确性；若后续函数边界恢复继续加根，`__text` 会继续涨 |
| **R30** | **P0 的 2 个 S7 owner 降级**（P0 报告 §3.7） | `0x47CFC0`（4 case）/ `0x4C78F4`（22 case），reason = `DynamicReturn`；降级方向保守（`ret i32` 回 trampoline，语义等价），89 个 unit root 升级（净 +89 掩盖 −2） | P0 已用同闭包 OFF/ON A/B 复现；不改代码 | 这 2 个 owner 不再走宿主 ret；⛔ 不要用“宿主 ret 总量 +89 ⇒ 没有降级”推断 |
| **R31** | **P0 的 E1/E2 语义门（已关闭 2026-12-13）** | E1 手动 TITLE 按键无问题（`0x4B9367` 被走到）；E2 自动 `scenario-title-option.ts`（`cc0a4919`，807,621 → `CONFIG.BIN` → `CONFIG1.BIN`，`0x41B92D`/`bb_41B92D`） | 已各跑一次 | `emu-ctl key` 仍未实现，但手动 E1 + 自动 E2 已足够关闭 P0 语义门 |
| **R32** | **把 `--devirt-jmptab=OFF` 当成“改前形状”**（P0 / m3） | OFF 只去掉这一条 flag；`closure.txt` 的 +99 `ida-fn-start` 是**无条件输入** ⇒ OFF = gen99（11,078 define），不是改前的 10,979；要回 gen-base 必须同时回退 closure 的 99 行 | 任何 OFF/ON A/B 先报 `define` 数；`--jmptab-audit` 的 roots 仍是 3,376 | A/B 基线错 ⇒ 把 99 根的成本算到 devirt 头上；⛔ 不要用 OFF 当“改动前” |
| **R33** | **`@lift_enter` 的 1,072 B/dispatch 固定税**（P1-2；v11：P2a 已实测、v1 规避） | **P2a 实测**：每次 host dispatch 2 次单向 268 B 拷贝 + 2 次 `memcpy`（真实 LTO 构建物，1,072 B/dispatch）；**v1（P2b）把它降到正常 dispatch 0 次 + 宿主边界的同步次数 × 268 B**（#66 / m3）；用户裁决 #5 的快路径不依赖它 | P2a 已量；P2b（`host_bytes` / `host_full_copy` / objdump 的三个读数）；若真边界字节超预算，先消 `memcpy` call（`__builtin_memcpy_inline`） | 只是成本，不是正确性；P2a 的墙钟 −0.88% **不可分辨**，⛔ 不当收益；若 P2b 的 `host_bytes` 把边界成本推到不可接受，必须显式报读数再改形状（⛔ 不静默去掉同步） |
| **R34** | **`@lift_shim_post` 的 `-O2` 展开 = code-size**（P1-3） | 243 指令 / 71 控制转移 / ≈1 KB，每个 shim 站点返回后调用（2,258 个）；形状写死 cold/noinline + 真循环 + gate ≤100 指令。**v17**：拆 front wrapper（`noinline`，gate ≤100）+ slow（`cold noinline`，真循环）；**wrapper/slow/total 同报** | **P2b**（`llvm-objdump` 的指令行数；与 `__text` 一起报） | `__text` 继续涨、I-cache 压力；若 gate 超 100 ⇒ 先查 unroll 元数据 / `cold` / `noinline`，再改 switch 形状 |
| **R35** | **P1 的读数来自独立 `-O2` TU，不是真实 LTO / `/Ob2` 构建物**（P1 §7 没做 3） | 结论（byval 贵、canonical 省、v0 否决）对 LTO 不变；具体 callee 数字可能因内联消失（只剩 caller 的拷贝）。**v11 / P2a 已补一个真实 LTO 读数**（1,072 B/dispatch、+112 B），但只有单函数，⛔ 不能外推全量 | **P2b / P3.5** 用真实构建物重读，读数进文档 | 若有人把 P1 的 7.4× 当最终生产读数 ⇒ 文档缺陷；P3.5 的 gate 仍按当轮 objdump |
| **R36** | **v1 提前到 P2b 的进度 / 覆盖风险**（v11 的排期变化，不是 blocker） | ① P2a 已验证 scaffold（wrapper / adapter / canonical / 断言）；② v0b thunk 仍然正确，v1 的 specialized 站点可以先少后多（**先热函数、其余 thunk**）；③ 即使 specialized 只覆盖热路径，`%st` 仍只出现在 #6 原文的“未翻译 fallback”+ **#64 裁决接受的例外**（表项 / 间接 / host / U-D / 1,446），⛔ 不说“#6 已兑现”；④ **代码体积**：每函数两形，P2b 报 `__text` + thunk 数 | P2b 的 gate（直接 call/return `%st` = 0 + token 三支 + `__text` / thunk 数 + 形状夹具）；P3.5 全量收口 | 若 P2b 结束时 specialized 覆盖不足 ⇒ **报读数 + 剩余 thunk 清单**，不允许把“thunk 兜底”说成“#6 已兑现”；若 `__text` 膨胀失控 ⇒ 先缩 specialized 覆盖（热函数优先），⛔ 不静默退回“全部 v0b”；若 P2b 拖住 P3，先按 §7 的依赖把 P3 的缩表与 P2b 解耦（缩表本身不依赖 v1） |

## 10. 非目标

- 任意 EA resume；`setjmp` / `longjmp` / `iret` / obfuscation / overlay；
- **把 v0b 当 P2b 之后的主 ABI**（v11：v0b 只做 BAIL/fallback 的 generic thunk；正常 D→D call/return 走 v1）；
- **把 7.4× 与 100.7× 相加 / 用 1,072 B 当 `st_abi` 的分子**（v11 / #63 的分母纪律：`st_abi` ① = store 次数、
  分母 guest call（② 的分母 = guest 入口数，v14 / A1）；`host_bytes` = 字节 / 流量、分母 host dispatch）；
- **U 侧 `kLiftSeh` 的 `ExceptionContinueExecution`**（没有 U 中段入口；D 侧 fault 站点才承诺，§6.1）；
- **运行期解析 FuncInfo / TryBlockMap / HandlerType**（`@seh_probe` 只认 `handler == 0x513B90`，§6.4；
  `seh.h:13` 的硬口径不推翻）；
- **每块 always-on 的 fault 影子**（v5 改成 fault 冷块精确提交，§3.8 / §4.6）；
- E5 以外的 SEH chunk（469 个只被取地址，无崩溃史）；
- host 栈深度守卫（用户裁决 #4）；
- 本轮 shim typed ABI（P5；`timeGetTime` / `PeekMessageA` 快路径保留）；
- x87 精度重写（8 B double 现状，AGENTS §12.6 的既有偏差）；
- 用 LLVM landingpad / `invoke` 替换 `seh.cpp`；
- 为 x86 / ARM 各写一套翻译器或 helper 实现（helper 允许每后端实现，但 ABI / 布局固定）；
- **“保留 SEH 可达的 call resume”**（B12 的选项 2；v5 明确不选，理由见 §6.1）；
- **内存 fault（`@guest_fault`）的寄存器精确化**（M41）：它要“每次内存访问前选点提交”，那是新的
  `%st` 汇 / 新成本 / 新取舍；v6 只承诺 **EA 精确 + 寄存器“最近一次提交”**（§4.6 / §7）。
  想做就单开语义单，⛔ 不要顺手加进 fault hook 或每块影子。
- **把 `@lift_rep_bulk` / `@lift_host_hook` 改成吃 `%state`**（v7 / B18 的另一条修法，本轮**不选**）：
  理由见 §3.7（`repBulkPlan/Execute` 的接口是 `X86&`、闸门要读 `cpu.mem`；改成 `%state` 要么迁走整条
  `rep_bulk.h` 接口 = 第二套闸门，要么再传 `%mem` 并重建 `X86&` 视图 = 别名风险）。
  ⇒ 本轮用 **2 次单向同步**；若 P2b 的 `shim_bytes` 证明 rep 快路径在热路径上，再**单开 ABI 修订**。
- **`@lift_enter` 的“一次内联搬运”**：P1 实测 `-O2` 是 2 次 `memcpy`；要消掉两次 call 只能用
  `__builtin_memcpy_inline` / 手写 `rep movsb`（实现选择），⛔ 不作为 ABI 的一部分、也⛔ 不合并两向。
- **`@lift_rep_bulk` 的 24 B 窄同步**：精确最小集是 **20 B 进 + 12 B 出**；24 B 连语义都不够，
  ⛔ 不要按“只同步 ECX/ESI/EDI”去改（那会漏 EAX/EFLAGS 读）。收窄 = 一次显式 ABI 修订（§3.7）。

## 11. 读数与复现

```bash
# ── M18：5,496 / 3,813 / 1,683 / 0 重复 / 0 交集（直接扫 .lst，不依赖 .tmp 脚本）
node -e "const fs=require('fs');const L=fs.readFileSync('corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst','utf8').split(/\r?\n/);const p=[],c=[];for(const l of L){const m=/^[A-Za-z0-9_.]+:([0-9A-F]{8})\s/.exec(l);if(!m)continue;const ea=parseInt(m[1],16);if(/ proc near\s*$/.test(l))p.push(ea);if(l.includes('COLLAPSED FUNCTION'))c.push(ea)}const u=a=>new Set(a);const P=u(p),C=u(c);let i=0;for(const x of P)if(C.has(x))i++;console.log({proc:p.length,procUniq:P.size,collapsed:c.length,collapsedUniq:C.size,intersection:i,sum:P.size+C.size})"
# 读数（2026-12-13）：{proc:3813, procUniq:3813, collapsed:1683, collapsedUniq:1683, intersection:0, sum:5496}

# ── 当前 31 个 %cpu 偏移的普查（P6 的基线；28 个 state + 3 个 host）
node -e "const fs=require('fs'),p='apps/emulator-lift/out/aot';const m=new Map();for(const f of fs.readdirSync(p).filter(x=>/^lift_aot\.part\d+\.ll$/.test(x))){for(const l of fs.readFileSync(p+'/'+f,'utf8').split('\n')){const g=/getelementptr i8, ptr %cpu, i64 ([0-9]+)/.exec(l);if(g)m.set(+g[1],(m.get(+g[1])||0)+1)}}const a=[...m].sort((x,y)=>x[0]-y[0]);console.log('distinct',a.length,'total',a.reduce((s,x)=>s+x[1],0));console.log(a.map(x=>x[0]+':'+x[1]).join(' '))"
# 读数（2026-12-13）：distinct 31 total 234004
# 0:10987 40:2 42:2 44:2 46:2 48:2 50:2 52:2331 64:193 72:627 80:415 88:233 96:213 104:191
# 112:133 120:109 128:238 130:75428 132:89624 134:41636 136:42 152:15 168:11 184:9 200:13
# 216:3 232:6 248:4 616:276 1664:10979 1696:276
# ⇒ 28 个是 %GuestState 布局量（0/40..264），3 个是纯宿主量（616/1664/1696）

# ── 表项 / 4 个混合分量的 entry 数
node -e "const fs=require('fs');const L=fs.readFileSync('apps/emulator-lift/out/aot/lift_table.inc','utf8').split(/\r?\n/);const c={};for(const l of L){const m=/LIFT_AOT_ENTRY\(0x[0-9A-F]+u, lift_cc_([0-9A-F]+)\)/.exec(l);if(m)c[m[1]]=(c[m[1]]||0)+1}for(const k of ['4BA6B0','4BA890','41389A','513B90'])console.log(k,c[k]||0)"
# 读数（2026-12-13）：17 / 143 / 5 / 3（合计 168）

# ── B12：sub_412290 的调用点与 0x41389A 的 retn 目标（Quit 续延 = 0x4BB51C）
node tools/disasm.mjs --at --ea 0x4BB500 --lines 22      # 0x4BB517: call sub_412290；下一条 0x4BB51C
node tools/disasm.mjs --at --ea 0x4138D0 --lines 18      # mov esp,ebp / pop ebp / retn @0x4138E3
node tools/disasm.mjs --at --ea 0x513B90 --lines 14      # SEH_412290：mov eax, offset stru_5447B4 / jmp ___CxxFrameHandler3
node tools/disasm.mjs --at --ea 0x4E7094 --lines 4       # ___CxxFrameHandler3（collapsed）

# ── M22：E5 FuncInfo 的真身（catch handler 0x413551 与续延 0x41389A）
node tools/disasm.mjs --at --ea 0x5447B4 --bytes 48      # FuncInfo <19930522h, ...> + TryBlockMapEntry + HandlerType
node tools/disasm.mjs --at --ea 0x413540 --lines 45      # loc_413551: mov eax, offset loc_41389A; retn

# ── M33：E5 的注册节点形状（pRN+8 是 SEH state，不是 FuncInfo）
node tools/disasm.mjs --at --ea 0x412290 --lines 12
# 读数：push ebp / mov ebp,esp / push 0FFFFFFFFh / push offset SEH_412290 /
#       mov eax,fs:0 / push eax / sub esp,844h ⇒ pRN+4 = 0x513B90，pRN+8 = 0xFFFFFFFF

# ── M31：%LiftEntry 16 B 的 Win64 / ARM64 返回 ABI（clang probe；v9 / P1 用 -O2 复读）
#   struct LiftEntry { unsigned kind; void* fn; };
#   LiftEntry lookup_entry(unsigned);
#   void* f(unsigned ea) { return lookup_entry(ea).fn; }
# Win64（-O2）：subq $56,%rsp / movl %ecx,%edx / leaq 40(%rsp),%rcx / callq lookup_entry /
#               movq 48(%rsp),%rax  ⇒ 隐藏 sret 指针在 RCX，fn 在缓冲 +8
clang --target=x86_64-pc-windows-msvc -O2 -S -x c++ - -o -   # 输入上面的片段
# ARM64（-O2）：bl _lookup_entry / mov x0, x1 ⇒ x0/x1
clang --target=aarch64-apple-darwin -O2 -S -x c++ - -o -      # 输入上面的片段
# 负对照（8 B %GuestRet）：Win64 `jmp lookup_ret`（RAX 返回）；ARM64 `bl; ret`（w0/w1）
#   ⇒ 不是所有聚合都 sret；“%GuestRet = 寄存器返回”有实测，不是推断。

# ── P1 的布局 probe（把这段写进 .tmp 后用两条 target 编译；两目标都必须绿）
#   ★ pad 名字与 §3.1 一致：pad0 = 60 / pad1 = 133 / pad2 = 268；⛔ 不要把 268 叫 pad1（v8 / pad 命名）
#   ★ v9 / m2 + v10 / M1：下面显式写 pad1，并**直接断言** pad1 / tag / pad2。
#     **参照系（写死）**：GuestState 的绝对位置是 top@132 / pad1@133 / tag@134 / pad2@268；
#     但 `offsetof(struct GuestFPU, …)` 是**GuestFPU 内部相对偏移** ⇒ top 68 / pad1 69 / tag 70。
#     ⛔ 不要把 GuestState 的字节表抄进 `offsetof(GuestFPU, …)`（v9 就是抄了绝对 132/133/134 ⇒
#     两个 target 都 `_Static_assert` 红；v10 已用 clang 22.1.2 两 target 实测修正版 exit 0、旧写法 exit 1）。
#     P1 实跑件 `.tmp/radical-aot/p1-layout-probe.c` 把 133 当**隐式** pad（布局等价，少一个字段），
#     两种写法都得到 72 B 的 GuestFPU / 272 B 的 GuestState；§11 是**显式版**。
#   struct GuestRegs { unsigned r[8]; unsigned eflags; unsigned eip; };
#   struct GuestSeg  { unsigned short seg[6]; unsigned fs_base; unsigned gs_base; };
#   struct GuestFPU  { double st[8]; unsigned short cw, sw; unsigned char top; unsigned char pad1; unsigned short tag; };
#   struct GuestXMM  { unsigned long long q[8][2]; };
#   struct GuestState { struct GuestRegs r; struct GuestSeg s; unsigned pad0;
#                       struct GuestFPU f; struct GuestXMM x; unsigned mxcsr; unsigned pad2; };
#   _Static_assert(sizeof(struct GuestState) == 272, "");
#   _Static_assert(offsetof(struct GuestState, s) == 40, "");
#   _Static_assert(offsetof(struct GuestState, f) == 64, "");
#   _Static_assert(offsetof(struct GuestState, x) == 136, "");
#   _Static_assert(offsetof(struct GuestState, mxcsr) == 264, "");
#   _Static_assert(offsetof(struct GuestState, pad2) == 268, "");              /* 绝对 268 */
#   /* v10 / M1：绝对 = GuestState.f 偏移 + GuestFPU 相对偏移（两 target 均 exit 0） */
#   _Static_assert(offsetof(struct GuestState, f) + offsetof(struct GuestFPU, top)  == 132, "");
#   _Static_assert(offsetof(struct GuestState, f) + offsetof(struct GuestFPU, pad1) == 133, "");
#   _Static_assert(offsetof(struct GuestState, f) + offsetof(struct GuestFPU, tag)  == 134, "");
#   /* v10 / M1：GuestFPU 的相对偏移本身；⛔ 不是 132/133/134 */
#   _Static_assert(offsetof(struct GuestFPU, top)  == 68, "");
#   _Static_assert(offsetof(struct GuestFPU, pad1) == 69, "");
#   _Static_assert(offsetof(struct GuestFPU, tag)  == 70, "");
# clang --target=x86_64-pc-windows-msvc -fsyntax-only guest_state_probe.c
# clang --target=aarch64-apple-darwin  -fsyntax-only guest_state_probe.c
# ★ 第二层（对 X86 的 offsetof，含 shim@272 / sizeof(X86)=1784+skew）在
#   `.tmp/radical-aot/p1-abi/x86-offsets.cpp`；P1 实现时搬进 `aot/guest_state.h` / `lift_abi.cpp`（§3.1）。

# ── v10 / M1：pad 断言的两 target 复现（本轮实跑，未构建产品）
# 文件 = `.tmp/radical-aot/v10-m1-pad-probe.c`；`-DPROBE_LEGACY` 复现 v9 的错写法（【必须红】）。
clang --target=x86_64-pc-windows-msvc -std=c11 -Wall -Wextra -fsyntax-only .tmp/radical-aot/v10-m1-pad-probe.c
#   读数（2026-12-13）：exit 0
clang --target=aarch64-apple-darwin  -std=c11 -Wall -Wextra -fsyntax-only .tmp/radical-aot/v10-m1-pad-probe.c
#   读数（2026-12-13）：exit 0
clang --target=x86_64-pc-windows-msvc -std=c11 -DPROBE_LEGACY -fsyntax-only .tmp/radical-aot/v10-m1-pad-probe.c
#   读数（2026-12-13）：exit 1；3 条红（`68 == 132` / `69 == 133` / `70 == 134`）
clang --target=aarch64-apple-darwin  -std=c11 -DPROBE_LEGACY -fsyntax-only .tmp/radical-aot/v10-m1-pad-probe.c
#   读数（2026-12-13）：exit 1；同上 3 条红

# ── v11 / P2a：单 `define` D-ABI 原型的隔离 / 读数 / objdump（本轮实跑；**已提交 `1b73d62d`**）
# 构建（唯一 `out/`；OFF = 空串，ON = 0x42C74E；⛔ 验“默认 OFF”= `CMakeCache.txt` 里 `LIFT_AOT_PROTO_DABI:STRING=` 的**值**为空，⛔ 不是 `out/.cache/`）
#   cd apps/emulator-lift
#   cmake --preset windows-x64 -DLIFT_AOT_PROTO_DABI=
#   cmake --build out --target amayui-core
#   cmake --preset windows-x64 -DLIFT_AOT_PROTO_DABI=0x42C74E
#   cmake --build out --target amayui-core
# 隔离（OFF vs P0 full / ON vs OFF）：对 8 份 `.ll` 做 SHA-256 比较
#   读数（2026-12-13）：OFF 8/8 相同；ON 只 part00 不同（part01–07 7/7 相同）
# 语义指纹（boot 240；私有无存档 appdata）：
#   ./out/amayui-cli.exe --game-dir ../../links/install --appdata <私有> --present headless \
#     --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info
#   读数：exit 0 / stop 00498AE4 / frames 240 / table misses 0 / arena 108,595,152/108,595,152/21；
#         `proto-dabi: dispatches=77,415 copies=154,830 bytes=82,988,880`（final-boot 那轮）
#         ★ boot 240 的 dispatch **不是常量**：多轮 77,388 / 77,415 / 77,424 / 77,430（spread 42 ≈ 0.054%）
#           ⇒ 只写 ≈77.4k；⛔ 不要把 77,415 当门限 / 断言
# 具名 route（SAVE10 全程）：
#   ... --time-limit 120 --profile --plugin scripts/plugins/routes/scenario-save10-field.ts
#   读数：exit 0 / stop plugin-exit 00498AE4 / misses 0 / dispatches 171,059 / bytes 183,375,248
#         ★ 多轮 171,047–171,074 ⇒ 只写 ≈171.1k
# 静态：llvm-size out/amayui-core.dll；llvm-objdump -h ... | Select-String '\.text'
#   读数：__text 15,311,542 → 15,311,654 B（+112 B，OFF↔ON）；wrapper **176 B（map 口径）**
#         ★ 有效指令 164 B：`llvm-objdump -d --start-address=0x1805b0a10 --stop-address=0x1805b0ac0`
#           ⇒ `ud2` 结束在 `0x1805b0ab4`，填充到 `0x1805b0ac0`；默认产品相对 P2a 之前 = +128 B【推断】
#   native wrapper（地址取 out/amayui-core.map 的 lift_cc_42C74E 行）：
#     cmpl $0x42c74e,%r8d / leaq 0x4e0(%rbx),%rdi / movl $0x10c,%r8d / callq memcpy ×2
# 墙钟（3 对交错，只作归因）：OFF 13,860 / ON 13,738 ms（−0.88%，不可分辨；1.7 ms 归因 ≈ 0.012%）
# 证据：.tmp/radical-aot/p2a-report.md / p2a-plan.md / **p2a-review.md** / p2a/*.log

# 一键复现（.tmp 原型；只读产品头，不改 tracked）：
pwsh -NoProfile -File .tmp/radical-aot/p1-abi/run.ps1
#   1) byval / canonical：clang --target=<win|mac> -c -O2 .tmp/radical-aot/p1-abi-probe.ll
#      ⇒ 读数：byval 272 B 双向（68 字）/ v0b 10 load + 10 store / v0 12 store
#   2) @lift_enter 2×268：clang -O2 -c .tmp/radical-aot/p1-abi/lift-enter-2x268.c
#      ⇒ 536 B 拷贝/向、1,072 B 流量、2 次 memcpy（内联对照 2× rep movsb）
#   3) @lift_shim_post：clang -O2 -c .tmp/radical-aot/p1-abi/lift-shim-post.ll
#      ⇒ 形状良构；243 指令 / 71 控制转移（-O2 展开）
#   4) @lift_rep_bulk 4 参 + 窄同步：同 lift-enter-2x268.c 的 repsite_* ⇒ full 536 B / narrow 24 B
#   5) %LiftEntry sret：clang -O2 -S -x c++ .tmp/radical-aot/p1-abi/lift-entry-sret.cpp
#   6) X86 第二层：clang-cl /TP /std:c++20 -I apps/emulator-lift/src .tmp/radical-aot/p1-abi/x86-offsets.cpp
#      ⇒ exit 0；/DP1_MUTATE_SHIFT ⇒ exit 1（7 条红）；-fdump-record-layouts-complete ⇒ sizeof 1784
#   布局：clang --target=<win|mac> -fsyntax-only .tmp/radical-aot/p1-layout-probe.c
#      ⇒ 两 target exit 0；-DPROBE_MUTATE_SIZE / -DPROBE_MUTATE_OFFSET 两 target 都 exit 1

# 行号：HEAD 259f7c67 = 353c5f74 + 42（:4955 之后）
git show 259f7c67:apps/emulator-lift/src/gen/lift_gen_emit.cpp | Select-String 'declare i1 @lift_rep_bulk|declare void @lift_(instr|host)_hook'
#   读数：9488 / 9538 / 9546（本文 9446 / 9496 / 9504 + 42）

# ── v6（B17 / M39 / minor 2/3/6）：helper 出口与访问器面
Select-String -Path apps/emulator-lift/src/aot/lift_abi.cpp -Pattern '::lift_dyn|liftClockMsShimFast|liftPeekShimFast'
#   读数（2026-12-13）：:530 / :565 两处 `return ::lift_dyn(cpu_ptr, regv)`；:591 / :642 两处叶子直呼
Select-String -Path apps/emulator-lift/src/aot/lift_abi.cpp -Pattern 'cpu.eax\(\) = |cpu.esp\(\) \+=|cpu.eip = ret'
#   读数：:697-699（ClockMs 叶子写 EAX/ESP/EIP）
Select-String -Path apps/emulator-lift/src/core/guest_call.h -Pattern 'currentApi|currentFn|std::uint32_t fn'
#   读数：:57 currentApi()；:66 `fn`（private Frame 字段）；**没有 currentFn()**
Select-String -Path apps/emulator-lift/src/win32-shim/kernel32_string.cpp -Pattern 'saved_esp - 8'
#   读数：:733-735（帧槽 = saved_esp - 8）
Select-String -Path apps/emulator-lift/src/core/fault_state.h,apps/emulator-lift/src/core/fault_state.cpp -Pattern 'thread_local'
#   读数：fault_state.cpp:17（`thread_local GuestFaultSite g_site{}`）；.h:51-53 只有注释 + 声明
Select-String -Path apps/emulator-lift/src/gen/lift_gen_emit.cpp -Pattern 'blockExitGprMask|return 0xFFu'
#   读数：:2733-2744（只有 Jcc / 单元内 imm jmp 收窄）；:2745-2746（其余恒 0xFF）

# ── v7（B18 / M42 / M43 / minor 1–5）：helper 的 cpu_ 写面 + 注释面 + 泵入口
Select-String -Path apps/emulator-lift/src/aot/exec_string.cpp -Pattern 'cpu\.edi\(\) [+\-]=|cpu\.esi\(\) [+\-]=|cpu\.ecx\(\) = 0'
#   读数（HEAD 353c5f74；本文件未改）：:122-128（rep 写 ECX/EDI；`movs` 另写 ESI；:114 只读 EAX）
Select-String -Path apps/emulator-lift/src/aot/host_hook.cpp -Pattern 'cpu\.eax\(\)'
#   读数：:48 读、:49 写 0（recovery）；skip-logo 分支读 EAX / 写 guest 内存
Select-String -Path apps/emulator-lift/src/gen/lift_gen_emit.cpp -Pattern 'call i1 @lift_rep_bulk|call void @lift_host_hook|call void @lift_instr_hook|declare i1 @lift_rep_bulk|declare void @lift_(host|instr)_hook'
#   读数（★ HEAD 行号；工作区 +42）：rep = :5996-6006（sync→call→invalidateRegs）+ :6079-6080（st_done_ 合并点 invalidateRegs）+ declare :9446（**4 参**：ptr,i32,i32,i32）；
#         host hook = :3157-3172（sync→call→invalidateRegs）+ declare :9504；instr hook = :4781-4785（**无** invalidateRegs）+ declare :9496
Select-String -Path apps/emulator-lift/src/host/instr_hook.cpp -Pattern 'cpu\.(\w+)\(\)\s*[+\-]?=|cpu\.eip\s*=|exec|invoke'
#   读数：0 命中 ⇒ `@lift_instr_hook` 只读 guest GPR（B18 的“只读契约”证据）
Select-String -Path apps/emulator-lift/src/aot/lift_abi.cpp -Pattern '回退.*lift_dyn|lift_dyn\(cpu'
#   读数：:511 / :528-529 / :541 / :559 四处**注释**（minor 1；不含 `::` ⇒ 旧 gate 漏）+ :530 / :565 两处代码 + :767-832 旧实现段自身
Select-String -Path apps/emulator-lift/src/core/guest_call.cpp -Pattern 'frames_\.(push_back|pop_back)'
#   读数：:54 push_back（start）；:90 / :139 pop_back（只在 resume）⇒ 回调体里 active() 恒真（M42）
# M40 的 gate（v7 / minor 4 + v8 / m5 + v9 / m3）：按 switch 块数 case 臂，⛔ 不数“匹配到前两臂的行数”
rg -n 'switch i32 %kind' apps/emulator-lift/out/aot/lift_aot.part*.ll
node -e "const fs=require('fs'),p='apps/emulator-lift/out/aot';let n=0,bad=0;for(const f of fs.readdirSync(p).filter(x=>/^lift_aot\.part\d+\.ll$/.test(x))){const s=fs.readFileSync(p+'/'+f,'utf8');for(const m of s.matchAll(/switch i32 %kind[^\]]*\]/g)){n++;const c=(m[0].match(/i32 -?\d+, label/g)||[]).length;if(c!==2){bad++;console.log(f,c,m[0].slice(0,120))}}}console.log({switches:n,bad});if(n<1||bad){process.exit(1)}"
#   口径：每个 `switch i32 %kind` 块里 `i32 <imm>, label` 的臂数必须 == 2；`bad` 必须 0；
#   **且 `switches ≥ 1`**（v9 / m3：今天 `{switches:0,bad:0}` 是**空集** —— 全树 10,574 个 `switch i32`，
#   但 `switch i32 %kind` 一个都没有；P2b 起 = 3 个 adapter + 站点内联两臂）。
#   P2b 之前本条只是**前条件检查**，⛔ 不能当 M40 的绿。
#   ⛔ 旧命令 `rg -c '... i32 0, label ... i32 1, label'` 只匹配前两臂的前缀，追加第 3 个 case 仍会绿。

# ── v8（M44 / M45 / P0 结果）+ v9（MA1）：helper 集合的**第 0 步过滤** + P0 读数 + 输入面缺口
# 1) 所有非 llvm 的 declare（= IR 实际引用的符号全集；M44 的审计入口）
rg '^declare .*@' apps/emulator-lift/out/aot/lift_aot.part*.ll | rg -v '@llvm\.'
#   ⇒ **先按 §3.7 完备性账的第 0 步过滤**：排除 @lift_cc_*（今天 1,344 unique；P2b 起 @g_* / @u_*）、
#      生成的 adapter（@lift_dyn / @lift_dyn_u / @lift_shim_post）、旧名 @lift_stop；
#      原始 11 个里 9 个在表内；@lift_dyn / @lift_stop 被上述第 2/3 条排除 ⇒ **剩下 9 个**才是
#      host-boundary 符号。
#   ⇒ 不过滤就会红 **1,346 条**（v8 复审 MA1 实测：非 llvm declare 1,783 / unique 1,355 / @lift_cc_* 1,344）。
#   ⛔ 旧命令 `rg 'declare .*@lift_'` 漏 @lookup_entry / @shim_stub / @callback_active / @guest_* /
#      @u_* / @seh_pump / @callback_pump / @entry_miss*，集合天然是 helper 表的真子集（恒真）。
# 2) P0 的 S1 / devirt 读数（P0 报告 §3；旧 designs 的 56/601/598 已作废）
out/emulator-lift-gen.exe --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots aot/closure.txt --jmptab-audit
#   读数（2026-12-13）：candidates=76 tables=70 rejected=6 items=714 distinct=636 => PASS
#   生成器：sites=64 cases=569 merged-components=568 fallback-items=90 skipped-tables=6
# 3) P0 的 define 数（OFF = gen99，不是改前形状；R32）
#   full（带 --devirt-jmptab）: 10,510 个 `define i32 @lift_cc_*`
#   gen99（不带 --devirt-jmptab）: 11,078；gen-base（旧 closure 3,277）: 10,979
# 4) P0 的 __text
llvm-size out/amayui-core.dll
#   读数（2026-12-13）：15,311,414 B；基线 15,138,358 B ⇒ +173,056 B / +1.1432%
# 5) E1/E2 已关闭（2026-12-13：E1 手动 + E2 自动 cc0a4919）
# E1：用户在 out-user 的 TITLE 按键无问题（jpt_4B9338 / 0x4B9367 被走到）
# E2：out\amayui-cli.exe ... --plugin scripts\plugins\routes\scenario-title-option.ts
#   读数：807,621 → CONFIG.BIN → CONFIG1.BIN；0x41B92D / bb_41B92D；负对照 (640,400) gate timeout + exit 5
#   emu-ctl key 仍未实现（E1 手动）；--input-script 仍退役

# ── 既有工具（v2 保留）
node apps/emulator-lift/tools/analysis/ir_census.mjs
node .tmp/radical-aot/entry_census.mjs
node .tmp/radical-aot/classify_dynroots.mjs
node tools/disasm.mjs --at --ea 0x4BAA33
node tools/disasm.mjs --cases --ea 0x4B92F0
llvm-objdump -d --no-show-raw-insn apps/emulator-lift/out/amayui-core.dll
```

> ⚠ `.tmp/radical-aot/final_numbers2.mjs` 的 `COLLAPSED FUNCTION` 正则要求名字以 `.` 结尾，
> **漏掉 422 个名字含 `(`/`)`/空格的行**（例如 `std::vector<void *>::_Xlen(void)`），只报 1,261；
> 不要再用它当 5,496 的证据。M18 的复算用上面第一条命令（直接扫 `.lst`）。
> 读数不是断言，不进 test；换 HEAD / 换生成物后先重跑上面的命令再改数字。

## 12. 未做 / 待核（按阶段归口）

1. **P1（已完成只读原型；剩余项在 26–29）**：v0 / v0b 的 objdump 读数已完成（byval 50.0× / v0 58.8× /
   v0b 7.4× / 完整账 14.7×）；布局 probe 两目标已完成（272/8，逐项相同，两条负对照红）；**`%LiftEntry` 的
   sret 读数已完成**（Win64 RCX / ARM64 x0/x1，§11）。**v11 / P2a 已补**：真实 LTO 构建物的 host 边界读数
   （2×`memcpy(268)` / 1,072 B/dispatch）、`aot/guest_state.h` + `lift_abi.cpp` 的两层布局断言已落（原型命名空间）。
   **仍未做**：全量 `-O2 -flto` + `/Ob2` 构建物的 objdump 复读（R35）。★ **“正式生成器代码”这一条未做已关闭**：
   `@lift_shim_post`（P2b-4，v17 拆 wrapper/slow，§3.7）、`@lift_enter`（P2b-1 前的 bootstrap）、
   `@lift_rep_bulk`（P2b-5）都在 `src/gen/lift_gen_emit.cpp`；⛔ 不要把它读成“P2b 全部未做都已关闭”
   （R35 与本节其余条目仍未做）。
2. **P0/P3**：2,790 个“不承诺”dynamic-only root 的逐个 disposition（尤其 1,627 data + 115 text-dd）；
   61 个非根常量目标中的 59 个分流。
3. **P0**：99 个 IDA 起点的补入；**4 个混合分量（168 entry）切成 4 个 U 函数 / 10 entry**。
4. **P2b**：回调/feeder/winmm 的具体入口 EA 登记；**`kContinuationEa` 的 7 个旧位置改桩页发号**
   （`guest_call.h:37` / `guest_call.cpp:56/79` / `aot_run.cpp:186/225/772` / `aot_winmm.cpp:113/209`）；
   **`GuestCallStack` 的续延改成 `lift!__guest_continuation` 内部 shim**（B15 的统一机制）；
   **shim 五分类的 ③/④/⑤ 各有动态命中**；fault side table 的生成形状（每函数表 / DWARF）；
   `GuestFaultSite` 的字段迁移；**三份 `HostCtx` 的装配**（主 / feeder / winmm，M36）；
   `@u_host` 两上下文单测；**`@seh_pump` / `@callback_pump` 的 `@lift_enter` 函数指针安装点**。
5. **P2b**：fastcall 在语料中的实际站点统计（若 0，标“未用”）；**同步宽度**：v1 的
   `shim_bytes` / `rep_bytes` / `host_bytes` 都按 **每向 40 B 活镜像**读（§3.7 的"同步宽度"段有硬证据与守卫）；
   **268 B 的前提是 canonical 权威化**——那是 P3.5/P4 的 ABI 修订，⛔ 不要把它当"补齐一个 sizeof"；
   `fault_state_store` 在正常路径必须为 0 的读数；**v1 的 typed GEP / token 三支 / specialized 覆盖**。
6. **P2b / P3**：**`structuredRoot` 删除后的 1,446 个非结构化函数的 BAIL/状态回退形状（D7）** 归 **P2b**；
   P3 只做 `0x4BB412` 先 inline 再删、2 个 hook 的迁移形状（U-hook 单入口 vs block 内 inline，见 R18）、
   旧 C++ `lift_dyn` / `liftDynLookup` 的删除清单、**6 个 SEH 内部 entry 的 `ret i32 <EA>` 静态扫描**。
7. **P3.5（v1 收口，不是引入）**：specialized / thunk 的全量覆盖统计；per-function live-in/out 若不可实现 ⇒
   统一 registers-ABI（§3.6）并报读数；**`st_abi_store/load` / `fault_state_store` / `shim_bytes` /
   `host_bytes` 四个计数的最终读数**（§3.6 / §8.2）；`%st` 的 178,501/142,948（04）与 174,378/188,029
   （region-SSA）对账（M37）。
   ★ **2026-12-13 的实测边界（P3.5 第一步就撞到）**：按 boot-240 的 `--profile` 取热集
   （`dispatch-top` top-20 = 52.9% 采样派发时间；4 项是 `0x7FFE*` 桩页 EA ⇒ 16 项 = 34.8%；
   经 `lift_table.inc` 折成 **12 个函数根**），把 8 个既有根 + 这 12 个一起打开
   （`-DLIFT_AOT_PROTO_DABI=<20 个>`）⇒ **生成器硬错**：
   `proto-dabi: ... [x87 @ insn 0x4C1FF2] @ 0x004C1EA0`。⇒ **D-ABI 体不支持 x87**（也不支持
   SSE / fs-gs / shim 页 / host hook / plugin-init 块入口），且**没有按根降级**：一个根命中就整趟失败。
   热集**第 2 名**（5.9%）就是这种根。⚠ 既有 8 个根**不在**热表上（它们是按特性挑的）⇒
   **8-root 的 A/B 读数不能当"热路径"读数**。
   处置（写死）：先做 **`--proto-dabi-skip-unsupported`**（选中但不支持的根退回普通 thunk +
   一次性覆盖报告 `specialized/skipped` + 每根原因），把"整构建失败"变成"可量的覆盖缺口"；
   x87 进 D-ABI 体是**另一次 ABI 修订**（P4 级），⛔ 不要顺手塞进 P3.5。
   ★ **2026-12-13（续）：skip 已实现（默认 OFF）+ 修掉一个既有 emitter bug，20-root 热集首次跑出
   **可编译**的 ON 树**。
   - `--proto-dabi-skip-unsupported`（CMake `LIFT_AOT_PROTO_DABI_SKIP`）：选中但形状不支持的根
     退回普通 thunk + 一次性覆盖汇总（`specialized/skipped` + 每根原因）。分类 = **不动点迭代**
     （每轮用"当前候选集"重探、只剔除不新增），因为 closure 翻转 / D→D↔桥翻转会让
     "探针通过的主发射 fail()"。
   - 20-root（8 既有 + 12 热点）⇒ **`specialized=15 skipped=5`**（x87×3 / fs-gs×1 /
     **`call` 的 resume 不在本分量**×1；热集 12 个里 6 个能切）。
   - **既有 bug（v17 之前就有、与 skip 无关）**：`dabiCommitAndReturn` 的三个出口 label **写死**，
     而它每个 `ret` 站点调一次 ⇒ 一个 component 有 N 个 `ret` 块时发出 N 份同名 label，
     LLVM **不报重定义**而是继续 ⇒ `Terminator found in the middle of a basic block!`
     （`0x40C210` 有 5 个 ret 块；过去 8 根每个函数恰好 1 个 ⇒ 从没露头）。改成**逐站点唯一**
     之后 ON-20 **编译通过**：`amayui-core.dll` 17,776,640 → 17,799,168（+22,528 B），
     15 个 `@g_*_s` + 15 个 `@g_*` thunk + 10,510 `@lift_cc_*`。
   - **墙钟读数（有效 A/B 只用"工作量有界"的 run）**：**boot-240（`--max-frames 240`）** 两轮独立 A/B，
     各 3 对交错：**1.1197×**（对 1.104/1.042/1.120）/ **1.0186×**（对 1.2245/1.0044/1.0250，首对离群）。
     ON 侧散度 20–32% ⇒ **只能当方向性结论**。**结论：D-ABI 热集没有可辨的墙钟收益**。
     "host/guest ≈2–3×"若成立，判据必须是**host/guest 指令比**，⛔ 不是 ON/OFF 墙钟。
   - **⛔ 测量路径纪律（2026-12-13 用户点名，写死）**：
     · `scenario-save10-field.ts` 结尾是 `await t.delay(SURVIVE_MS = 8000)` —— 它的文件头写明
       "**墙钟、NON-DIFFABLE**…⛔ 不要拿它做 A/B 或指纹"。**本轮曾用它做 A/B，读数作废**
       （8 s 的固定等待占 ~15 s 总量的一半 ⇒ 把差异**稀释**了）。
     · `scenario-save23-field.ts` / `scenario-save25-field.ts` 的用途是**CPU 尖峰采样**，
       预期是"点击后固定时长" ⇒ 量总量会**看错内容**（被稀释 / 覆盖更多帧），⛔ 不用它们做总量。
     · ⇒ **A/B 只用"工作量有界、无 `t.delay`"的 run**（`--max-frames N` 的 boot-240 类）；
       带 `t.delay` 的路由只用于**指纹 / 到达判据**（`exit` / `stop @ EA` / arena）。
   - 指纹口径（⛔ 别写成"逐字段"）：比较字段 = **`exit` / `stop @ EA` / arena 三元组**；
     `frames` / `insns` 在跑次间本就会抖（SAVE10 的 frames ON 447/447/428 vs OFF 448/450/426），
     ⛔ 不算指纹。24 次 run 的这三个字段全部与 OFF 一致。
   - ON 计数（boot-240）：`dispatches=138107 d2d-calls=33387 d2d-ok=33387 bridge-calls=95605
     shim-post=95918 shim-post-ok=95917 cont-fallback=81 callback-pump=0 host-bytes=0`。
     对比 8-root：`d2d-calls` 0 → **33,387**（热根之间真的走 D→D 了）；
     `cont-fallback` 0 → **81** 是"**续接未成、回退 HANDOFF**"（HANDOFF 是 pre-P2b-6 的既验证行为），
     且 `cont-ok=0` ⇒ 真续接成功那一支一次没走到 —— ⛔ 不要把它读成"跨分量续接在工作"。
      （★ 这是**第 8 轮口径**：当时 `pd_cont_ok` 缺 status 0 的 eip 写、且只在特定根集才命中；
      第 16 轮修好后默认参与，boot-240 的 `cont-ok` 读数见那一节。）
     6 次 ON run 里 81 完全相同 ⇒ 是固定的早期相位事件集，不随帧 / 派发增长。
   ★ **2026-12-13（第 8 轮）：全闭包 rollout（3,376 根）+ 两个更深的边界**
   - 新 `--proto-dabi-file <path>`（CMake `LIFT_AOT_PROTO_DABI_FILE`）：3,376 个 EA ≈ 40 KB，
     超 Windows 32 KB 命令行上限 ⇒ 必须走文件（文法同 `--proto-dabi`，与它取并集）。
   - **覆盖读数：`specialized=1942 skipped=1434 of 3376`**（57.5% 的根能切；skip 原因以
     x87 / fs-gs / `call` resume 不在本分量为三大类）。
   - **边界 A（split=8 全闭包 ⇒ 生成器崩）**：打印完覆盖后 `host fault 0xC0000005 @ host 0x0`（空指针）。
     **同一份输入用 `--out`（单文件）成功**（exit 0）⇒ 崩溃在**分桶 / manifest 写出**那一段
     （`lift_gen.cpp` 的 `part_roots[i].front()` 对空桶无保护是首要嫌疑）。⛔ 未修
     （**2026-12-15 已修**：见 §13.3.3 与 `docs/03-emulator/v13/split8/`）。
   - **边界 B（D 体里出现老形状的控制转移）**：单文件产物被 clang 拒：
     `value doesn't match function result type '%g_401C50_out'` @ `ret i32 %t3`。
     现场是 `@g_401C50_s` 里
     `%t3 = tail call i32 @lift_cc_401AC0(ptr %cpu, ptr %mem, i32 4201152); ret i32 %t3`
     —— **D 体里出现了 `--edge-tail` / `--resume-tail` 的老形状**（`i32` 返回 + `%cpu` 实参，
     而 D 体只有 `%host`/`%mem`）。⇒ 这两条尾调用路径（以及它们背后"交回 trampoline"的
     `ret i32 <EA>`）在 `dabi_` 下必须改走 `emitProtoHandoff`；手挑的 8 根从未触发。
     ⛔ 未修；这是 P3.5 下一轮的主体工作（先把 `ret i32` / `%cpu` 的发射点按 `dabi_` 全部收口）。
   - 判据纪律：`specialized=N` 只表示"发射器认为切了 N 个"，⛔ 不代表 N 个能编过/能跑。
   ★ **2026-12-13（第 9 轮）：把"老形状控制转移"整类收口 —— 五个发射点**
   现象的统一描述：**D 体（`@g_<EA>_s`）里只要出现老（U-ABI）出口，产物就是非法 IR**
   —— 老出口是 `ret i32 <EA>`（返回类型是 `%g_<EA>_out`）或 `%r = tail call i32 @lift_cc_*(ptr %cpu, …)`
   （D 体作用域里根本没有 `%cpu`）。全闭包 rollout 逐个把它们撞了出来：
   | # | 发射点 | 老形状 | D 体的正确形状 |
   |---|---|---|---|
   | 1 | `emitTailCallTo`（**唯一**尾调用点，4 个调用者） | `tail call i32 @lift_cc_*(%cpu…)` | `emitProtoHandoff(target)` |
   | 2 | `emitJmp` 的钩子 / 不可结构化目标 | `flushRegs + ret i32 <EA>` | `emitProtoHandoff(target)` |
   | 3 | `emitJmp` 计算跳转（`jmp reg/mem`）| `@lift_dyn` 尾调用 | 兜底 `fail()`（探针据此退回 thunk）|
   | 4 | `emitCall` | 守门是 `dabi_closure_`（单根模式漏网）| 判据改成 `dabi_` ⇒ 一律走 `emitProtoCall` |
   | 5 | `emitEdge` 非局部边 | `ret i32 <EA>` / 尾调用 | `emitProtoHandoff(ea)`（closure 下既有分支已覆盖；新增分支只对单根，属防线）|
   ⚠ 归因订正（复审 M3）：修 `0x401C50` 的是 **#2/#1**，⛔ 不是"indirect call"。
   **`indirect call` 不该挡**：closure 的 `emitProtoCall` 本来就支持非 Imm 目标（P2b-4 五分类）；
   那条判据曾把 5 个热根 + 291 个闭包根误挡（`specialized` 15→10），**已删**。
   真正要新挡的是另一类：**段寄存器读写**（`mov [mem], sreg` 走 `cpuGep()` 发 `%cpu`，
   D 体里没有 `%cpu`；live-in/out 只有 9 槽）⇒ 静态判据 `segment register access`。
   **两个"后置插入"级别的 bug（复审 M1/M2，各自独立、都已修）**：
   - **M1 偏移失效**：`v1_prelude_pos_` 是"记下来的字节偏移"，而 `resolveProtoPhiTokens()` 在其后
     对 `body_` 做**文本替换**（`$PDABI_PHI_*$` 27 字符 → `%tNNN` 5/6 字符）⇒ 偏移变旧，
     prelude 插进**半行**。实测全闭包 **3/1688** 中招（`4C7010` / `4E2E2E` / `4F5286`，差 236 字符
     = 11 个 token；表现为 `%t141 = icmp e  %st = getelementptr …` 这种拼坏行）。
     修法：改用**占位 marker 行**（`; $PDABI_PRELUDE$`）+ 替换时断言行首。
   - **M2 entry≠root**：块按 EA 升序发射，而 root 不一定是 EA 最小的块（D21 跳表 case / 共享尾块）
     ⇒ 函数 entry 不是 root，而 prelude（`%st` + 全部 `%ins` extractvalue）只发在 root 块里
     ⇒ **不支配**后续块。修法：**root 块第一个发射**。
   - 读数：20-root 回到 **`specialized=15 skipped=5 of 20`**、构建绿；全闭包 **`specialized=1864
     skipped=1512`**，clang 的错误从"文本拼坏"变成 **dominance**（`Instruction does not dominate all
     uses!`，`%t323 = getelementptr i8, ptr %st, i64 4`）⇒ 下一处待查 = **哪些块能不经 root 用到 `%st`**
     （首要嫌疑：`emitIntrinsicMemcpyEntry` 的 `lintr_entry` 入口块 / `bb_exit_*` 续接块）。
   ★ **2026-12-13（第 10 轮）：prelude 改用 synthetic entry 块 + rep-bulk 合并点的 GEP 缓存**
   - **dominance 的真凶不是 `%st` 本身**：是 **rep bulk 快路径的合并点**。
     `st_after_<id>`（慢路径收尾）里算出 `%t323 = getelementptr ... %st, i64 4`，
     而 `st_done_<id>` **有两条前驱**（`br i1 %handled, label %st_done, label %st_slow`）⇒
     复用那个 GEP 就是"不被支配"（clang 实测）。修法：`st_done_` 块开头**清 `st_gep_` 缓存**
     （GEP 是块内寿命，⛔ 不该跨块复用）。
   - **prelude 的最终形状（三次迭代后的结论）**：
     · ①"记字节偏移" ⇒ 被 phi token 的文本替换弄旧（M1）；
     · ②"root 块第一个发射" ⇒ **`Entry block must not have predecessors`**（回边跳回 root 时）
       （实测 `bb_42A550` / `bb_42CC60`）；
     · ③**synthetic entry 块**（当前）：`run()` 在第一个块之前发占位行，`finalizeProtoV1` 换成
       `entry_pdabi:` + `%st` + 全部 `%ins` extractvalue + `br label %bb_<root>`；
       块顺序仍是 EA 升序。⇒ 它支配所有块；root 块有前驱（回边合法）；⛔ 不要再改回 ①/②。
   - **读数**：全闭包单文件 **`clang -c -O0` 通过**（`clang_O0=0`，1,864 个 D 体 / 188 MB `.ll`）；
     20-root 仍 `15/5` 绿、`amayui-core.dll` 17,798,656（−512 B）。
   - **全闭包真构建（split=1, `-O2 -flto`）成功**：`build_exit=0`、278 s、`amayui-core.dll`
     **19,819,008 B**（OFF 17,776,640 ⇒ **+2,042,368 B / +11.5%**）。
     ⛔ **但它跑不起来**：boot-240 `exit 3`、1.1 s、`fault ea 0x00000054`（READ）、`eip=0050CAB7`、
     **全部 GPR = 0**、`esp=0012FFFC`（初始栈顶）⇒ **guest 状态被清零**，不是内存映射问题。
     判据：**"能编译"与"语义正确"是两件事** —— 1,864 个 D 体里至少有一个在
     live-out / D→D payload / handoff 上写错了现场。20-root（15 个 D 体）是绿的 ⇒
     下一步 = **按根集二分**找出第一个把它弄坏的根（每轮 4 min 构建 + 1 s 启动），
     首要嫌疑：phi / live-in 在"多前驱 + 非 root 入口"上的传播。
   ★ **2026-12-13（第 11 轮）：语义正确性的根集二分 —— 结论是"非单调，二分不收敛"**
   | 根集 | specialized | boot-240 结果 |
   |---|---|---|
   | 20-root（绿集） | 15 | **exit 0** / `stopped @ 00498AE4` / arena 一致 |
   | 20 + `0x4EDBDE` + `0x5044C4`（崩溃那次派发链上的两个 D 体）| 17 | **exit 0**（⇒ 它们本身没问题）|
   | 前 211 根 | 147 | **exit 3**（崩）|
   | 前 422 根 | 223 | exit 0，但停在 **`eip=004947CA`**（未实现的 M1a 语义出口 `0x405730`）|
   | 前 844 根 | 384 | exit 0，**同一处** `0x4947CA` |
   | 前 1688 根 | 849 | **exit 3**（`fault ea 0x4`，last block `0x4156AA`）|
   | 全闭包 3376 | 1864 | **exit 3**（`fault ea 0x54`，last block `0x4EDBDE`，全 GPR=0）|
   - **判据（写死）**：非单调 ⇒ 失败是**集合级交互**（多个 D 体各写错一点，谁先暴露取决于集合）。
     ⛔ **不要再拿"前缀二分到一个根"当计划**（每轮 4 min 构建，且 211 崩 / 422 不崩）。
   - 存在**安全子集**：15–17 个 D 体的集合稳定绿。
   - 下一轮的正确取证 = **差分派发轨迹**：ON 与 OFF 各跑前 N 帧，记录派发 EA 序列，
     找**第一个分叉点**（一次 run 级，不是构建级）；再对着那个根的 `@g_<EA>_s` 逐槽核对
     live-in → 块内写 → commit/handoff 写回。只有"同一根在任何集合里都复现"才值得再构建二分。
   ★ **2026-12-13（第 12 轮）：派发轨迹差分**做出来了，但**这个负载跨进程不可比** ⇒ 该方法不可用**
   - 实现（已撤回，⛔ 不要重做）：`LIFT_DISPATCH_TRACE=<path>` 在 trampoline 的两个派发点
     （shim / lifted）写记录；先只写 EA（4 B），后扩成 `ea + r0..r7 + eflags`（40 B）。
   - **有效读数 1（EA-only，同 appdata 语义下）**：ON(q1a, 223 特化) 与 OFF 的前 **2,407** 次派发
     **逐个相同**，随后 ON 崩、OFF 继续 ⇒ 分叉在 `0x4156AA` 之后：
     OFF 下一跳 `0x47E690`、ON `0x437440`。而 `0x4156AA` 的 owner 根是 **`0x415640`**，
     它在这套 422 根里**没有特化** ⇒ 说明**状态在更早的 D 体里就被写错了**。
   - **有效读数 2（关键的否证）**：同一份 OFF 二进制跑**两次**，2,777,765 条记录里
     `ea` 有 **1,857,512** 条不同、`esi` 2,380,211 条不同、`eflags` 1,650,659 条不同
     ⇒ **两次完全相同的 OFF 运行都不可比**（时序 / 堆地址 / 线程调度）。
     所以"跨进程轨迹差分"在这种负载上**没有判别力**，⛔ 不要再往这个方向投入。
   - 可用的判据只剩**行为级**：同一份 root 集下"跑满 240 帧（`stopped @ 00498AE4`）" vs
     "停在某个具体 EA（如 q1a 的 `0x4947CA`）" vs "崩"。这三态是**可复现**的
     （q1a 每次都停在 37,558 次派发后的 `0x4947CA`），足以当二分 oracle。
   ★ **2026-12-13（第 13–14 轮）：最小复现集 = 25 根绿 + 1 根 `0x004034C0`**
   - 协议：全新 appdata、`--max-frames 240`、`split=8`（并行编译 ~3 min/次）；
     判据三态（`stopped @ 00498AE4` = 绿 / 停在别的 EA = 错 / `exit 3` 或 `decode-error` = 崩）。
   - 几何递增：2/4/8/16/20/24 根**全绿**；**26/27/28/32/64/105/106/211/422/1688/3376** 全部失败，
     且失败形态随集合变化（`decode-error @ 0x377299B1`、`0xEE43B7A0`、`0xAF0327C5`、
     `0x4947CA`、`0x407D19`、`0x4F0ACE` 等）⇒ **不止一个坏 D 体**。
   - **最小增量：25 根绿 → 加上第 26 根 `0x004034C0` 立刻失败**（`decode-error @ 0x377299B1`）；
     27 根（`0x403500` 被 skip）同样失败。⇒ **`0x4034C0` 是第一个可以单根复现的坏 D 体。**
   - 它的 guest 代码（`corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst`，`sub_4034C0`）：
     `push ebp; mov ebp,esp; mov ecx,[ecx+4]; pop ebp; jmp sub_497620` ——
     一个 **tail-jump 到另一个函数**的 thunk。D 体形状正确：9 槽 + `eip=0x497620` 的 HANDOFF，
     然后 `pd_cont_*` 真续接循环（`@lift_proto_step` mode 1）等 `next == %ret_ea`。
     ~~**续接循环的 `cur` 最终变成了垃圾**（每次集合不同 ⇒ 从 guest 内存读出来的值）⇒
     下一轮要查的是 **HANDOFF 写进 canonical 的 9 槽里哪一槽与 OFF 不同**（首选 `esp`/`ebp`：
     `%t13 = (esp-4)+4`、`ebp = [esp-4]` 这两个 SSA 值与 OFF 的 `push/pop` 语义是否等价）。~~
     ⛔ **上面这条待查指令已被第 16 轮推翻，别再按它取证**：收口那步的 `next` 是合法 EA
     （`0x00417881` = `%ret_ea`），垃圾 EA 是**收口之后**宿主二次派发同一条链链首的产物
     （`__security_cookie ^ ebp` 被 `retn 4` 弹出）；`esp`/`ebp` 的 9 槽快照与 OFF 逐项相同
     （`[step-in]` 的 `esp=0x12FAF0 / ebp=0x12FB78` 与帧算术手算值一致）。
   ★ **2026-12-13（第 15 轮）：判定性实验把范围收到续接循环；当轮的处置已于第 16 轮撤销**
   - **判定性实验**：把 `emitProtoHandoff` 的 `in_frame` 强制为 `false`（即不发射 `pd_cont_*`
     嵌套续接循环）后，26 根最小复现集**跑满 240 帧** ⇒ 失败发生在**续接循环这条路径**上，
     不在 commit / HANDOFF 的 9 槽同步上（那部分与 OFF 的块级语义逐条等价：push/pop/`[ecx+4]`/esp/ebp）。
   - ⛔ **当轮"帧指针语义漂移"的推断已被第 16 轮推翻**：`[step]` 里 `ebp` 的 `0x12FAEC → 0x12FB78`
     是 `0x497620` 自己的 `mov ebp,esp`（局部帧指针）与随后 `pop ebp`（恢复入口值），两者都对；
     `esp` 也**一个 word 都没差**。真因是"续接成功收口时 canonical.eip 没被写"（见第 16 轮）。
   - **当轮的处置（⛔ 已撤销）**：用 opt-in 开关把真续接关掉、默认不参与发射。关掉后 26 根绿，
     但那只是**把 bug 藏起来**，不是修复 —— 实际发射路径仍然带着那个缺口。
     ⚠ 全闭包（1,864 个 D 体）关掉续接后**仍崩**（`fault ea 0x54`）⇒ 还有别的 bug；
     ⛔ 不要把"续接关掉"当成全闭包已修好。
   ★ **2026-12-14（第 16 轮）：真续接的根因修掉 + 开关整套删除（默认参与发射）**
   - **根因（静态 + 动态双证）**：`emitProtoHandoff` 的**成功收口**出口 `pd_cont_ok_<id>` 发
     `status 0` 时**没有写 canonical.eip**；而 D-ABI wrapper 的 status 0 分支返回的**正是**
     canonical.eip（`pd_ok`；它的注释就写着"body 在 status 0 写了 target"）。同一 emitter 的另一条
     status 0 出口（`dabiCommitAndReturn` 的 `pd_v1_ok`）**写了**。⇒ 续接某一步命中 `%ret_ea` 后，
     宿主拿到的是**陈旧的 handoff 目标**，把已经 `retn 4` 过的 `0x497620` 再跑一遍 ⇒ 栈错位
     ⇒ 弹出 `__security_cookie ^ ebp` 当 EA ⇒ 随机 `decode-error`（每次不同）。
   - **修法（两处；各自都足以消掉本复现，但钉的是不同的一条不变量）**：
     ① **发射器**：`pd_cont_ok_<id>` 在 `emitOut` 前补 `store i32 %pd_cont_nxt_<id>, ptr <%st+36>, align 4`
        （与 `dabiCommitAndReturn` 的 status 0 出口同一条不变量）；`emitOut` 的 detail 由写死的 `"0"`
        改成 `%pd_cont_nxt_<id>`。生成物核对：`rg -n 'pd_cont_ok_0:' out/aot --glob '*.ll'` 后读上下文，
        块里是 `%tNNN = getelementptr i8, ptr %st, i64 36` / `store i32 %pd_cont_nxt_0, ptr %tNNN` /
        `insertvalue ... i32 0, 0` + `insertvalue ... i32 %pd_cont_nxt_0, 1`。
     ② **runtime**：`protoStepOnce` 在 `fn(...)` 正常返回后、40 B 回写前把 `cpu.eip = next`
        （仅当 `next` 是真 EA：排除 `kLiftHalt`（-2）/ `kProtoNotDispatched`（-3）/ 负哨兵）。
        理由：宿主派发循环每块顶都 `cpu_.eip = ea`（`aot_run.cpp`），而这条"派发一个 lifted 函数"
        的路**从不推进 eip** ⇒ 不变量不自洽。
        ⚠ **不是"缺一不可"**：2×2 对照（只翻这两处、其余固定、每轮 `build_exit=0`）实测
        (A)off/(B)on **绿**、(A)on/(B)off **绿**、两者都 off **崩**（`decode-error`，垃圾 EA 每次不同）
        ⇒ 两处是**重叠的保险**，各自都能消掉这条轨迹。保留两处的理由是"各自自洽"：
        (A) 让 **status 0 出口本身**满足 I1（不经 step 桥的消费方，如 `lift_enter` / `lift_shim_post`，也要它），
        (B) 让 `[step]` 边界满足 I3（U-ABI callee 自己不写 eip）。
        ⚠ 当初"（B）单独不能修"的推断是**错的**：`pd_cont_ok` 必然在**至少一步之后**到达，
        那一刻的 callee 是普通 U-ABI 函数，它返回的 `next` 就是下一个 PC（`0x00417881`），
        与陈旧 eip（`0x00497620`）**不相等**。
     ③ **撤掉遮蔽**：真续接的 opt-in 开关整套删除（CLI flag / CMake option / `GenIrTarget` 字段 /
        两处生成命令条件追加）⇒ **D-ABI 一旦开，真续接就参与发射**，不存在"再关一次"。
        产品默认路径不变：`LIFT_AOT_PROTO_DABI=` 空 / `LIFT_AOT_PROTO_DABI_FILE=` 空 /
        `LIFT_AOT_PROTO_DABI_SKIP=OFF`。
   - **实测（win32 / RelWithDebInfo / `--max-frames 240` / 每次全新 appdata；三态 oracle 未改）**：
     · 改前 27 根（= 26 根 + `0x00403500`；当时真续接是 opt-in 默认 OFF ⇒ 先一次 configure 把
       cache 打开，再跑 `pwsh -NoProfile -File .tmp\radical-aot\p35\iterate.ps1 -Roots
       'E:/Projects/amayui-re/.tmp/radical-aot/p35/r-g27.txt' -Label pre27`）：
       `build_exit=0`、`proto-dabi: specialized=20 skipped=7 of 27`、**`run_exit=2` /
       `decode-error @ eip=B909758D`**（红）。
     · 改后 27 根（`iterate-info.ps1 … -Label post27info`）：`run_exit=0` /
       `stopped @ eip=00498AE4` / arena `108595152/108595152/21` / frames 240
       （`specialized=20 skipped=7 of 27`）。
     · 改后 26 根（`-Label post26`）：`run_exit=0` / 同停点 / arena `108595152/108595152/21` /
       frames 240（`specialized=20 skipped=6 of 26`）⇒ 与 25 根绿指纹逐位相同。
     · 改后 25 根（`-Label post25`）：`run_exit=0` / 同停点 / arena `108595152/108595152/21` /
       frames 240（`specialized=19 skipped=6 of 25`）⇒ 不回退。
     · 真续接**真的走到了**（27 根 + `LIFT_PROTO_DABI_STATS=1` + `LIFT_PROTO_DABI_TRACE=1`）：
       `proto-dabi: … cont-ok=55 cont-fallback=12 …`；`[step]` 的 `eip=` 列现在**逐步等于上一步
       的 `next`**（`target=00497620 next=00438CC0 eip=00438CC0` →
       `target=00438CC0 next=00497663 eip=00497663` →
       `target=00497663 next=00417881 eip=00417881`），且每条链在 `next=00417881` 收口后
       下一次 `0x497620` 的入口 `esp` 回到 `0012FAF0`（新的一次调用，不是旧栈上的重跑）。
     · OFF 默认档：`-DLIFT_AOT_PROTO_DABI=` 空 + `_FILE=` 空 + `_SKIP=OFF` 重建后，
       `out/aot` 的 12 个文件对 `.tmp/radical-aot/p2a/offgen2` 的 SHA-256 **12/12 全等**。
   - **判据（写死）**：**把真续接默认关掉是把 bug 藏起来，不是修复**；本轮的判据是
     "26/27 根在真续接**参与发射**时绿"。⚠ 全闭包（1,864 个 D 体）另有独立的 `fault ea 0x54`；
     `0x403500` / `0x403630` / `0x4036B0…` 等根**没有**在本轮被宣布修好（失败形态可能来自别的机制）。
   - **2×2 因果对照（独立复审实跑，每轮 `build_exit=0`）**：只翻 (A)/(B) 两处 eip 推进 ——
     (A)off/(B)on **绿**、(A)on/(B)off **绿**、两者都 off **崩**（`decode-error`，垃圾 EA 每次不同）
     ⇒ 崩的 locus 确认在这两处，但**"缺一不可"不成立**。读数出处：
     `.tmp/radical-aot/p35/review-verify.md`（label `noA27` / `noB27` / `noAB27b`）。
   - **信息性读数（⛔ 不据此宣布修好）**：`r-g32.txt`（32 根）在修后**也是绿**
     （`specialized=24 skipped=8 of 32` / `stopped @ 00498AE4` / arena `108595152/108595152/21` /
     frames 240）。28 / 32 里还有没有别的机制：**未判定**。
   - **本轮登记的已知缺口（⛔ 未修，别当已修好）**：
     ① 续接循环缺 `-2`（`kLiftHalt`）/ `-1` / `0` 判据：step 命中**停机**时会被当普通 next 再喂一步，
        最后经 `pd_cont_fb` 交 `detail=0xFFFFFFFE` ⇒ 宿主仍**响亮停**（`stop_why` 保得住），
        但晚一个块，且 detail 点名的是 D 帧而不是停机 EA（`review-inv.md` P-1）。
     ② `@lift_shim_post` 的 `pd_sp_esc_*` 无条件把 `sp_dt` 写进 canonical.eip：halt 分支下 `r.ea`
        会退化成 `0` / `0xFFFFFFFF`（既有问题，`review-inv.md` P-2）。
     ③ 全闭包（3,376 根）另有独立的 `fault ea 0x54`；`split=8` 全闭包生成器 `0xC0000005` 空指针未修
     （**2026-12-15 已修**：见 §13.3.3 与 `docs/03-emulator/v13/split8/`）。
   - **续接修好后边界推到第 50 根**（`.tmp/radical-aot/p35/rollout-r16.md`，同一 HEAD `f8645161`，
     按 `r-g64.txt` 的**前缀顺序**二分）：48 / 49 根绿、**50 根（= 前 49 + `0x00405730`）立刻红**，
     停 `0x00407D19`（frames 0 / arena `0/0/0`）。形态**既不是崩、也不是缺 opcode**：
     `@lift_shim_post` 慢循环触发 **64 步上界** ⇒ `lift_proto_shim_post_stop(host, cur=0x407D19)`
     ⇒ `lift_stop(..., kLiftStopOther)` ⇒ 打的是"助记符认识但 M1a 没有实现这条语义"，
     而落点是一条平凡的 `add esp,0x04`（**这句文案在这里是误导**）。
     计数（50 根 + `LIFT_PROTO_DABI_STATS=1`）：`shim-post=5 shim-stub=3 shim-step=65 shim-stop=1
     shim-post-ok=4 cont-ok=0` ⇒ `-3` miss / 桩页 / `cur` 哨兵三种出口都能排掉，只剩 64 步上界。
     ⚠ **不单调**：64 / 105 根停**同一 EA**，但派发数 63,594 ≫ 325 ⇒ "边界 = 第 50 根"只对
     `r-g64.txt` 的前缀顺序成立，⛔ 不能读成"任何 ≥50 根的集合都必红"。211 根以上未跑。
     ⛔ **未修**；这 64 步上界**已判定为“预算太小”、不是环**（`.tmp/radical-aot/p35/diag-shimpost.md`）：
     那 64 步是 **20 条记录 × 3 个组件跳**的真表遍历（第三槽 20 个块互不相同、各出现一次；`eax` 每轮变、
     `esp` 恒定、`insns` 每轮 +3k~7k），第 65 个 `cur=00407D19` 在派发表里**有**入口；绿侧（49 根）⑤ 步
     平均 0.119 次/shim-post、最深 22 步。⇒ **这条“迭代帧 + 上限”的机制本身已被判为不该存在**，
     目标形状与迁移判据见 **§13**（shim = 真调用）；在此之前只做 stopgap：预算耗尽改 `HANDOFF %sp_cur`
     （不再 `lift_stop` 冒称“没实现这条语义”）。
   ★ **2026-12-14（第 18–21 轮）：调用点 v13 的 S0–S3（shim = 真调用，落进真实代码）**
     需求树：`REQ-01M9R2K0TRR800XA2K0HMDYM10`（父）+ S0/S1/S2/S3 四张子单（`JHS` 段）。
   - **S1（`81f1a01d`）**：`ShimRegistry::invokeByIdOutcome` 旁路返回 `ShimOutcome{Normal,Redirect,Stop,Seh}`
     （⛔ `ShimFn` 签名不动）+ `%ShimOut` 薄壳；首个槽 = `kernel32!CreateFileA`（7 参 stdcall，boot-240 354 次）。
     ⚠ 两条要记：① **分类必须在旧副作用段之后**（先判停 ⇒ 26 根变 `7FFE16AC`）；② 候选
     `GetCurrentThreadId` **被证伪**——它被调用 4 次但只有 `jmp [IAT]` thunk、**没有 `call [IAT 槽]` 站点**。
     对抗：清单置 false ⇒ `shim-shell=0`、`shim-post` 223→577；断言改错 ⇒ `esp-bad=354`。
   - **S0（`230bc1e3`）**：`call` 的 resume 在**分量外**时不再 skip 整个根，改为
     `HANDOFF {0x40000000, resume}`（`emitProtoHandoff(target, plain=true)`，**不进** `pd_cont_*`）。
     读数：26 根 `specialized 20/6 → 24/2`、50 根 `39/11 → 45/5`、28 根 `20/8 → 26/2`（剩下的只有 fs:/gs 与 x87）；
     26/50 根**指纹不变**；`wsprintfA` 热站点进 D 体 ⇒ `shim-shell=3417 = 354 + 3063`、`esp-bad=0`。
     ⚠ 三条要记：① **IR 探针不等于能编译**——真 clang 拦下两处（`pd_d2d_ok_` 的 `return` 丢了 `pd_d2d_esc_`
     标签 ⇒ `use of undefined value`；HANDOFF 在 `pd_sp_ok_` 新发的 `%st` GEP 对兄弟块不支配 ⇒
     `Instruction does not dominate all uses`，修法 = 新出口清 `st_gep_`）；② **`r-g28.txt` 不是 S0 的 28 根**
     （含 `0x434FA0`/`0x434FB2` 的是 `r-g26-plus-434FA0-FB2.txt`），用错会假红；
     ③ `resumeDispatchable` 里 `entries_` 那项**冗余**（`ownerOf != 0` 已保证 EA ∈ `comp.entries`）。
   - **S2（`24aa68e2`）**：`cleanup` 收敛成**一份**（唯一计算点 `prepareLocked`；`ShimCallDef::cleanup` 总字节，
     `invokePrepared` 反推 `stdcall_bytes = cleanup - 4`，薄壳断言只读 `ShimOutcome::cleanup`）⇒
     S1 复审的"`take_control` 不弹参"待核从构造上消掉（那一支 `cleanup = 0`）。
     `wsprintfA` 的 `lpOut` **逐字节对照**：28 根两趟 boot-240 的 dump `records=3077 bytes=95565`
     **SHA-256 相同、diff=0**（`ret=0x434FB2 × 3063` 覆盖被迁热站点）；清单禁用那趟 `shim-shell=0`、
     `shim-post=6709=3292+3417`。⚠ `pre` 只能比"到首个 NUL 的前像"：满 `len` 的 pre 在两趟
     （甚至同一二进制连跑）都有 2/3077 条不同 —— 那是被 shim 整段覆盖的栈残留（含 host 时间），guest 观察不到。
   - **S3a**：`%ShimOut` 从 6 槽扩到 **9 槽 + eflags**（13 字段 / 80 B，
     `alignas(16)`；`static_assert` 钉 `80 B / r+8 / st0+48 / xmm0+64`），调用点**全量**落回 `reg_cache_`
     ⇒ "shim 写不写 callee-saved"由**类型**保证，不再靠"这个槽恰好不写"的经验契约。
     负对照：12 字段 + `extractvalue 10` ⇒ clang exit 1；26 + 28 根两套生成物 16/16 `.ll` SHA 相同。
     **S3b（返回值通道）筛不到可测槽**：3,376 root 的 D 体里有 250 个 `call [IAT 槽]` 站点 / 80 个槽，
     其中 **ST0 写者 0、XMM0 写者 0、sret 0**；唯一 EDX 写者 `GetTickCount64` 不在导入表；唯一 float 返回的
     `d3dx9_43!D3DXVec3Normalize` 站点不可测（根不在闭包 + 函数体是 x87 + 返回值被丢弃）
     ⇒ 浮点/`__m128`/sret 通道被 **x87/SSE 在 D 体的禁令**挡着，属 P3.5 的更大缺口（⛔ 没有放宽那条禁令）。
     读数：26 根 `specialized=24/2` / 28 根 `26/2`，指纹与 `shim-shell`/`esp-bad` 与 S2 收尾逐项相同；
     OFF 12/12；具名用例 4/4。
   ★ **2026-12-14（第 17 轮）：stopgap 已落（`911a158a`），并推到下一个边界**
   - 改动：`%sp_over` ⇒ 新块 `sp_handoff`，发 `{0x40000000, %sp_cur}`（与 ④ 回调出口同形）+ 新计数
     `shim-bound`；`sp_stop` 保留，只服务保留值 `0`/`-1`、③ 连续桩链 ≥8、⑤ `-3` miss。
     **64 未动**（它只是批处理长度）。
   - 读数（win32 / RelWithDebInfo / `--max-frames 240` / 全新 appdata）：
     · 50 根：改前 `00407D19` / frames 0 / arena `0/0/0` → 改后 `exit 0` / `stopped @ 00498AE4` /
       frames 240 / arena `108595152/108595152/21`；`shim-post=608 = ok 607 + bound 1 + cb 0 + stop 0`
       （逐项闭合，`_enter`/`_ok` 只是计数、不压弹帧）。
     · 49 / 48 / 64 根：绿，指纹与改前逐位相同（48 是 37/11、49 是 38/11、64 是 49/15）。
     · **105 根：新的红**（`exit 3`，host **WRITE fault @ `0x08800000`**，`eip=0040C8D5`，78/27）。
       它已经**穿过** `00407D19` ⇒ 是**下一个边界**，不是本改动的回退；形态从"预算停"变成"写到坏地址"。
     · OFF 默认档：`out/aot` 12/12 SHA-256 全等；具名用例 4/4。
   - ⚠ **这是 stopgap，不是"机制已修"**：它只把"我不想再循环了"从错误出口挪开；该机制本身按 §13 拆除。
     `%sp_cur` **不保证**在派发表里（它就是 ⑤ 下一步本要派发的值）：接不住时宿主 `lookup` miss ⇒
     `DecodeError` 点名 EA（响亮，不是静默）。
   ★ **2026-12-14（第 22 轮）：全闭包 3,376 根 M3 绿 + 收益读数（macOS arm64 / RelWithDebInfo / `--max-frames 240` / 全新 appdata）**
   - 配置：`--split 1` + `--proto-dabi-file aot/closure.txt` + `--proto-dabi-skip-unsupported`（ON）/
     `LIFT_AOT_PROTO_DABI*` 空 + `SPLIT=1`（OFF，同形状对照）。`specialized=2635 skipped=741 of 3376`。
   - **M1/M2/M3**：生成 18 s / 编译 116 s（OFF 78 s）/ 跑：**ON 与 OFF 都 `stop_ea=00498AE4`、`frames=240`、
     arena `108595152/108595152/21`、`table misses=0`**（两侧指纹逐项相同）。实测根因两条（都被先前崩溃遮住）：
     ① D 体 helper 边界只 store dirty ⇒ rep 前丢了 `%st+8/+20/+32`，`st_done_*` 整份 reload 9 槽把 SSA 值盖回入口值
     （`320ea479`：`syncBeforeHostCall` 的 `dabi_` 分支物化整份 9 槽 + 生成期守卫 `verifyProtoRepStoresCoverReload`）；
     ② D 体**根块有回边/自环时不发 proto phi**（`if (dabi_closure_ && block.ea != comp_.root)` 的旧假设）⇒
     死循环（`ad3934f7`：根块也发 phi，incoming 补 `entry_pdabi` 边 + `ROOT-PHI` 硬守卫）。
   - **收益（A/B，10 对交错，boot-240）**：OFF 中位 2.456 s / ON 中位 2.5285 s（**+2.95%，在本机 <5% 分辨率内**，
     逐对 6/10 ON 更慢、4/10 OFF 更慢）⇒ **无可分辨收益、无一致方向**。`d2d-calls=141,685` / `d2d-ok=112,592.5`
     是"调用点真的变成直接调用"的结构读数，但没转化成墙钟。⛔ `insns` 不作判据。
   - **gate（`9edc7aef`，U in-frame→D root 改走 `lift_old_`）**：带/不带都绿 ⇒ **已不是正确性必需**；
     全量回滚实测代价 `.ll +2.19%` / `.o +5.57%` / `dylib +1.94%`（任务书早先的 +16–20% 估计**未复现**）。
     保留理由仅剩"渐进启用安全不变量"。
   - **M5**：全闭包 ON + 并集 `0x004B92F0` 的 SAVE10 仍 `sync-call=42 ok=42 stop=0`（续延 69）。
   - **尚未裁决**：D-ABI 要不要默认开 / gate 去留（读数不支持"默认开有收益"这一条）。
   ★ **2026-12-14（第 23 轮）：闭包 root 不切碎 guest 函数（`aot/closure.txt` 3,376 → 1,332 根）**
   - 根因：`closure_build` 规则 ④ **整批提升**所有未被 `Expand` 覆盖的 census 块（`Expand` 本来就跟着 call 返回与 jcc 两臂，
     `closure_build.cpp`）⇒ `sub_401A70` 的 `0x401A7B`/`0x401A81` 等被同时提升成根、函数被切成多个分量；
     跨分量 `jmp`/`jcc`/fallthrough 1,822 处里 **1,786 是同一 IDA 函数内 goto**（真跨函数 36）。
   - 改法：规则 ④ = 单种子（最小 EA）提升 + 重展开 + 最小性回收；新 `--prune <旧 closure>`（原 census 输入不在仓库）
     以旧根集为覆盖目标；`--keep-manual` 保留 99 个 `ida-fn-start`。新根 1,332（hard 1,056 + 276 种子；`uncovered-old-roots=0`）；
     守卫 CTest `lift-closure-unsplit`（`--guard`；旧 closure / 改回整批提升 ⇒ FAIL 2044）。提交 `d34466ea` / `ca712329`。
   - 读数：OFF boot-240 指纹不变；ON 全闭包绿 `specialized=714 skipped=618 of 1332`；`table lookups` 2,452,255 → **1,749,554**
     （低于 OFF 2,243,809.5）；跨分量尾转候选 1,822 → **92**；环闸口 19 SCC/81 站点 → **0/0/0**；运行期 `cycle-keep` 39,451 → 0；
     handoff total 520,996 → 22,678。
   - 残留：276 个 indirect-entry 种子仍留 root（170 imm/jpt、6 span 起点、~100 静态不可判）；多根 IDA span 24 个；
     严格 function-only / entry-only 未做（用户裁决：不引入多入口 D 体）。需求单 `REQ-01M9TDEF4TFXSVFTRVEMNKVMTM`。
   ★ **2026-12-14（第 24 轮）：D→U 真调用 · 跨分量尾转 · computed jump · 门禁红（macOS arm64）**
   - **D→U 真调用**（`8b1723a3`）：`@lift_call_guest(host, mem, ptr @lift_cc_<owner>, target, ret_ea) -> %GuestOut`；
     helper 36 B 入 / 40 B 出、只回 `0` / `HANDOFF+next`；闭包档 D→U 直接调用走它（1,213 处）。ON 全闭包绿；
     `table lookups` 3,899,901 → **3,400,948**（−12.79%）。⚠ 别与回调的 `@lift_call_guest_sync` 混。
   - **D 体跨分量 `jmp`/`jcc`/fallthrough 尾转**（`c9ba7df5` / `fdf31d03` / `74b4b3bb`）：D-root 直呼 `@g_<t>_s` + 把 callee out 重装成 caller out 返回；
     非 root/U 复用 `@lift_call_guest` + 写 `canonical.eip`；**SCC 环闸口**（19 SCC / 69 节点 / 81 站点）保留 HANDOFF；
     `table lookups` 3,400,948 → **2,452,255**；`cycle-keep=39,451`（81 站点是热的）。
     用户裁决：同函数内的 jmp/jcc/fallthrough 是 goto ⇒ **不该按尾调用模拟** ⇒ 根因是闭包切碎（第 23 轮）；尾转代码保留给真跨函数尾跳。
   - **不切碎之后**（第 23 轮）：`specialized=714 skipped=618 of 1332`；ON `table lookups` **1,749,554**；OFF 单跑 1,832,237。
   - **computed jump**（`c337331a` / `bb8de21a`）：D 体间接 `jmp` → 动态 HANDOFF（不再 fail）；跳表命中且 case 全 local ⇒
     函数内 `switch`（2 站点 / 2 函数 / 5 case）；`specialized=797 skipped=535 of 1332`；computed skip 74 → 0。
     仍未解锁：`0x4B92F0` 被 `S5: call PostMessageA @0x4B9373` skip（之后还有 DefWindowProcA / KillTimer / GetForegroundWindow /
     timeGetTime）；`0x418CC0` 被 `S5/B resume`（`call __CxxThrowException@8`）skip。
   - **门禁红修绿**（`52891013` / `556409eb`）：`cmake-test-entry` 例外表 5 增 3 删；`lift-abi-shape` 的 `::kLiftHalt` 只数出口 +
     `lift_abi.cpp` 纯指针判空 → 前置 `assert`（8 个函数）。
   - **A/B**：`measure`（旧 3,376 根）OFF 2.456 s vs ON 2.5285 s（+2.95%，不可分辨）；`measure2`（D→U 后）OFF 3.9365 s vs
     ON 3.6630 s（中位 ON 快 6.95%；逐对 2.73%；7/10 OFF 更慢；测时 load 105–136）⇒ **无结论**。
   - 工作稿入库：`docs/03-emulator/v13/`（36 份 md/txt 工作稿 + 5 份 on-harness 工具/plan；见其 `README.md`）。
8. **P4**：1,186 个 guest 异常的逐站点 E5 可达性分类；Quit/ESC/关窗三条 route 的 frames 基线；
   `___CxxFrameHandler3` 走 `RtlUnwind` 还是合成返回点（M17 的动态确认）；
   `@seh_probe` 的 5 条合成夹具（含“`0x4E7094` 直接登记 ⇒ 不命中”的反证夹具）；
   `0x41389A` 的 ebp/esp 复证（R23）；**递归同址 BAIL 的合成夹具（LIFO 最内层，§4.4）**。
9. **P4**：合成 `#DE` / SSE 对齐夹具（不声称游戏内路径）；continue-execution 的
   `bb_fault_<ea>` 重执行（**只 D 侧**；U 侧不承诺，§6.1）。
10. **P6**：`%cpu` / `616/1664/1696` / `%state` 字节常量的三项审计；win32/mac 两份 `.ll` 的 diff
    + `%GuestState` size/align；**`kHostCtxStateOff` 的宿主偏移审计**（只许 0，`lift_abi.cpp` 不含 `HostCtx`）。
11. **P5**：shim typed ABI 的元数据面（385 shim；本轮推迟）。
12. **未证实**：`__m128` / SSE 标量返回在语料中的具体站点；v0/v0b 全量带 XMM，不依赖这个存在性。
13. **未证实**：外部入口 inventory 里的 COM / 计时器 / guest 线程 / winmm 最小复现；P2b 逐类补，
    补不上就标“未证实”。
14. **未决（计数口径）**：P3 的 5,506 含 2 个 hook U-checkpoint；若 P3 直接把它们改成 block 内 inline，
    表为 **5,504**；P4 证死 6 个 SEH 内部 entry 后回 **5,500**。三种收口都合法，但交付必须报
    **实际形状 + 实际表项**，不能混报。
15. **未决（B12 的宿主栈）**：同步 SEH 在 Quit 上多 2–4 层宿主帧（R19）；如果 P4 实测爆栈，
    退回“保留 SEH 可达的 call resume”（B12 的选项 2）**需要重新裁决**——那会把表从 5,506 涨回去，
    ⛔ 不能由实现者私自换。
16. **未决（`%LiftEntry` 的形状）**：P1 已实测 16 B sret（Win64 RCX / ARM64 x0/x1）；**v11 / #67：P2b 沿用 sret，
    不拆 `{i64 packed}`**（除非 P2b 的实现读数证明拆包有净收益——那时是显式决策 + 重测，不是顺手改）。
17. **P2b（v6 / B17 + v7 / B18 + v8 / M45 + v9 / MA2）**：helper 的 canonical 同步单测 **4 组**按 §3.7 的 **v9** 期望：
    clock/peek 的 **EAX/ESP/EIP**（peek 的 `kLiftHalt` 判 `cpu_.running==false`，canonical 无 `running`）；
    `@lift_rep_bulk` 的 **ECX/EDI**（`stos` 的 **ESI 不变**；`movs` 另测 ESI；**`n = count × size`**，
    `exec_string.cpp:149`）+ **读 ECX** 的 `st_done_` 夹具（⛔ `mov ecx,1`）；recovery 先
    **`resetHostHookState(false)`**、EAX==0 / `recovery_prior_eax`；
    `@lift_instr_hook` **装 dispatch sink（`wants_dispatch` + `on_dispatch`）或 entry + 铺
    `kEngineSingletonGlobal → engine → cur → frame(body/pc)`**，断言 `on_dispatch` / `InstrHookStatus.hits ≥ 1`
    （`instrHookStats(handle,&st)`，⛔ `instrHookStats().hits`），再断言前后 canonical 逐字节相同。
    `shim_bytes` 按来源的前后读数（含 rep / hook 两档）+ `host_bytes`（v1 = 每向 40 B；P2a 的
    1,072 B/dispatch 只是**上界**，⛔ 不是 v1 的期望值）；
    `_reg` / `_clock` 的 `return regv` 改动与 `::lift_dyn` **三条** gate（P3 真删
    C++ `lift_dyn` 之前先落前两条，否则链接期才炸；第三条要等旧实现段删完才跑得绿）。
    **这 4 组是 P2b gate 的一部分；M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3 未修完之前不启动 P2b 的单测收口。**
18. **P2b（v6 / M39 + v7 / M42）**：`GuestCallStack::currentFn()`（只读访问器）+ `@callback_pump` 的入口校验；
    两个反向/正向夹具：(a) `@callback_active` 为真、`%next` 既不是桩也不是当前入口、且 `lookup_entry`
    **miss** ⇒ 必须响亮停；(b) 同样的不匹配但 `lookup_entry` **命中** ⇒ 必须**一次 ⑤ 派发**、正常返回
    （⛔ 不许响停——这是 M42 的判据）；`callback_not_entry` 计数器出现。
19. **P2b/P3（v6 / M40 / M41 + v7 / minor 4 + v9 / m3）**：**全树每个 `switch i32 %kind` 恰好 2 个 case
    且 `switches ≥ 1`**（v9 / m3：今天的生成物是 `{switches:0,bad:0}` 空集；P2b 之前只作前条件检查，
    ⛔ 不能当 M40 的绿；⛔ 不定位站点、⛔ 不用“只数站点”那种数不出来的口径）；内存 fault 的两档口径在
    `docs/` 里写成显式读数（EA 精确 / 寄存器 = 最近一次提交），⛔ 不要用“fault 报告精确寄存器”一句概括。
20. **P2b（v8 / M44 + v9 / MA1 的完备性审计）**：`rg '^declare .*@' out/aot/lift_aot.part*.ll` 枚举所有
    declare、排除 `@llvm.*`；**第 0 步先排除跨分片 guest 函数声明（今天的 `@lift_cc_*` = 1,344 unique /
    P2b 起 `@g_*` / `@u_*`）与生成的 adapter（`@lift_dyn` / `@lift_dyn_u` / `@lift_shim_post`）及旧名
    `@lift_stop`**；**过滤后**：declare 集合 ⊆ §3.7 helper 表；满足 §3.7 谓词 P 的 5 个符号 ⊆ §3.8 同步表；
    其余符号在 §3.7 的完备性账里显式落一类（只读 0 B / 不经 `cpu_` 0 B / 由其它提交点覆盖）；
    新增 helper 必须同批进两张表 + §8.2（R28）。这条审计是**文本一致性**，不是运行期断言。
    ⛔ 不过滤就会红 **1,346 条**（MA1 实测：1,783 非 llvm declare / 1,355 unique / 1,344 `@lift_cc_*`）。
    ⛔ 不用 `rg 'declare .*@lift_'`（漏 `@lookup_entry` / `@shim_stub` / `@callback_active` / `@guest_*` /
    `@u_*` / `@seh_pump` 等，恒真）。**M44 必须在 P2b 的 gate / 单测落地前修完；P1 / P2a 不阻塞。**
21. **【未证实】（v7 / M42 / B18）**：`callback_not_entry` 的真实命中频率（P2b）；`@lift_rep_bulk` 的
    2×268 B 在 boot / 加载路径上的实际次数与字节（**P2b** 的 `shim_bytes`）；两者都不阻塞 v9 契约。
22. **P0 的 E1/E2（已关闭 2026-12-13）**：E1 由用户在 `out-user` 的 TITLE 手动按键验证（`0x4B9367` 被走到）；
    E2 由 `scenario-title-option.ts`（`cc0a4919`，807,621）自动验证（`CONFIG.BIN` → `CONFIG1.BIN`，
    `0x41B92D`/`bb_41B92D`）。`emu-ctl key` 仍未实现（E1 手动）；闭环已足够关闭 P0 语义门。
23. **P0（成本 / 归因）**：`__text` 15,138,358 → 15,311,414 B（+173,056 / +1.1432%）；【推断】主要是
    99 个新函数的 prologue + 入口 switch（≈168 KB）；【未证实】未做 `LIFT_AOT_DEVIRT_JMPTAB=OFF` 全量 A/B
    来分离“99 根 vs devirt”。⚠ OFF 仍是 gen99（+99 闭包根无条件生效），**不能**当 gen-base；要分离必须
    同时回退 closure 的 99 行（R32）。
24. **P0（S7 降级）**：2 个 owner（`0x47CFC0` 4 case / `0x4C78F4` 22 case，reason `DynamicReturn`）从
    structured 变 downgraded；89 个 unit root 升级（含 E2 的 `0x41B92D`）。降级是保守 / 语义等价方向，
    **不改代码**；若将来要这两个 owner 也走宿主 ret，另立设计（不是 P0 的 bug）。
25. **P0（`opt -verify`）**：`lift-aot-ir-verify` 在本机 **Skipped**（PATH 无 `opt`，exit 77）⇒ `opt` 级
    IR verify 未做；clang `-c -O2 -flto` 8/8 通过**不等于** `opt -verify`。环境缺口，不是 P0 引入。
26. **P1 落地（`@lift_shim_post`）—— ✅ 已完成（P2b-4 + v17）**：发射器发的是**两个** define——
    front wrapper `noinline`（只做 `enter` + 入口 ①/②a + `tail call`）与 `@lift_shim_post_slow`
    `cold noinline`（完整五分类 + 真循环 `llvm.loop.unroll.disable`）；gate = **front wrapper**
    `llvm-objdump` 指令行数 ≤100（v17 实测 38；slow 314；total 352 真 / 368 行，§3.7 v17 段）；
    保留值（0 / 0xFFFFFFFF）的判定位置在 ② 之后、③ 之前（§3.7）。
    ⚠ `kNotStub` **不存在于生成物**：保留值只有 `0` 与 `-1`（v17 / M1 的更正）。
27. **P1 落地（`@lift_enter` 的 2 次 `memcpy`）**：若要消掉两次 call/ret，用 `__builtin_memcpy_inline`
    （P1 读数：2 条 `rep movsb`，ECX=268）或手写 ldp/stp；⛔ 不改 ABI、不把两向合并。**P2a 已实测**
    `host_bytes`（536 B 拷贝 / 1,072 B 流量，真实 LTO）；**P2b 的 v1 正常 dispatch = 0 全量拷贝**（#66），
    报告仍要同时给“正常 dispatch 数 / 宿主边界数”。
28. **P1 触发条件（rep 窄同步）**：只有 **P2b** 的 `shim_bytes` 证明 rep 在热路径（1,249 个 `%st` store 站点）
    才单开 ABI 修订，按 **20 B 进 + 12 B 出** 的精确集合做，并同时删 §3.7 的 rep 行（⛔ 不保留两套）。
29. **P1 落地（`X86` 第二层断言）**：把 `p1-abi/x86-offsets.cpp` 的断言搬进 `aot/guest_state.h` /
    `lift_abi.cpp`：`offsetof(X86,shim)==272`、`sizeof(X86)==1784+kStringAbiSkew`（win32 1784 / mac 1776）、
    `offsetof(X86,running/insns/stop_why)>268`、`x87 64..135` 属 `%GuestState.f`；负对照 `P1_MUTATE_SHIFT`
    只作为落地时的一次性自检（⛔ 不进常驻门禁，AGENTS §18）。**P2a 已落原型版**（`lift::proto`），
    P2b 搬进正式命名空间。
30. **P2b 前置里 v9 已修文本的落地项（MA1 / MA2 / MA3；P2b 前置集合 = `M44（含 MA1 的第 0 步）/ M45 / MA2 / MA3`，v10 / m3 统一）**：(a) MA1 的**第 0 步过滤**要写进审计脚本
    （否则 P2b 会红 1,346 条）；(b) MA2 的 group 4 夹具要**先铺 `engine → cur → frame`** 再断言；
    (c) MA3 的三条 gate 以 §5.8 为唯一可执行副本，表格里用 `-e`、⛔ 不写 `\|`。**v11：这些是 P2b 的前置，
    P2a 不消费**。
31. **P2a 已做 / 未做（v11 的边界；v12 / B 改范围 + 已提交）**：**已做（提交 `1b73d62d`）**——单 `define`（`0x42C74E`）的旧 ABI wrapper + 2 次单向 268 B canonical
    + `%GuestRet @g_*` + 最小 `@lookup_entry` / `@lift_enter` + 生成期硬检查 + 开关（缺省 OFF）+ 8/8 字节隔离
    + 真实 run / objdump / 墙钟读数。**硬检查的实际范围**：多 entry（≠ root）/ intrinsic root / 多 block / 非 `ret` 收尾 /
    发完后多出 exit-halt ⇒ `fail()`；**guest call / shim / host hook / SSE / `fs:`·`gs:` / x87 不在扫描里**
    （它们引用 `%cpu` ⇒ clang 的 undefined 兜底 / 构建红，⛔ 不是点名 `fail()`；`p2a-review` M1 / K）。
    **未做**——D↔old / 多函数桥、shim typed / SEH / rep / host hook 的
    canonical 同步、feeder / winmm / 嵌套泵 / `@callback_pump` / `@seh_pump`、**v1**、typed GEP、
    token 命中的正常返回、正式 `HostCtx` 命名空间、**`eip` 消费者清单**（`aot_run.cpp:1077` / `aot_winmm.cpp:183/215/226`）。⇒ 这些全部归 **P2b**。
32. **P2b 的 v1 host 边界读数（新增 gate；v12 / m3 + m8 改口径；v13 / A1 划清边界）**：`host_bytes` 必须同时报
    **正常 dispatch 的整块拷贝次数 = 0** 与 **宿主边界的“同步次数 × 268 B”（按 in/out 分报）**；
    **⛔ 不含直接 / 配对调用点（含 thunk→specialized）写 callee `%ins` 的副本**（v13 / A1：那只记 `st_abi_arg_store`，分母 = guest 入口数；v14 / A1）；
    ⛔ 不写“2×268 B/次”（泵入口只 1 次、一个 loop 轮次才 2 次）。**“次数 = 0”必须有计数器**：
    `host_full_copy`（整块 memcpy 处 +1，按方向分）报 0；配套静态判据：thunk / 派发路径的 objdump 里
    `movl $0x10C` = 0（P2a 的 wrapper 有 2 条）。若正常 dispatch 仍有 268 B 拷贝 ⇒ 说明 canonical 没有持久化
    （或 `@lift_enter` 又退回 P2a 的 wrapper 形状），按失败处理。⛔ 不要用 P2a 的 1,072 B/dispatch 当 v1 读数。
33. **P2a scaffold 的继承判据（v13 / C 重写成可执行版；替换 v12 的“随 scaffold 提交落掉”）**：P2a 的 9 项
    （8 改 + 新建 `src/aot/guest_state.h`）**已提交 `1b73d62d`**（设计基线 `d676ecc9`），之后有两条 M2 对齐提交
    `e9a5a28c` / `27bc2423`。**已提交的历史只许追加**（AGENTS §14.1：⛔ `--amend` / `reset --hard` / `rebase`）
    ⇒ “随 scaffold 提交落掉”对 `1b73d62d` **不可执行**，v13 把它删掉；所有补落项都只能是 **`1b73d62d` 之后的
    独立补丁提交**（`e9a5a28c` / `27bc2423` 已经是这种形状）。
    P2b **继承 scaffold ⇔ 下面两条同时成立**：
    (a) **M2 必须全落（2026-12-13：4/4）**：`guest_state.h:1` / `guest_state.h:19` / `lift_abi.cpp:870` 由 `e9a5a28c`
        改成 **v10/v11**；`cmake/options.cmake:114` 由 `27bc2423` 改成 **v10/v11（v12 起为 P2b 基线）**。
        M2 是“P2a 入册 + 4 处 v9 引用改 v10”，**不是可选项**；
    (b) `guest_state.h` 的两层断言（`GuestState` 272/8、`GuestFPU` 相对 68/69/70、`kSyncBytes=268`；
        `offsetof(X86, shim)==272` / `sizeof(X86)==1784+kStringAbiSkew`）**原样**搬进 `lift::GuestState` / `HostCtx`。
    **M1 是 P2b 的活，⛔ 不假装已经落掉**：`1b73d62d` 的 `lift_gen_emit.cpp:8876-8896` 只有 5 条 `fail()`
    （多 entry / intrinsic / 多 block / 非 `ret` / 发完后 exit-halt），**没有** `Op::Call` 扫描（`p2a-review` M1）
    ⇒ M1 = **P2b 的 20 行 `Op::Call` 扫描**。它与 P2a 开关的处置**绑定成二选一**（v13 / m1）：
    **① 先补 M1 的扫描，再删开关**（P2b 开发期由扫描守着 dabi 分支，收尾删开关）；
    **② 保留 `LIFT_AOT_PROTO_DABI` 为 default-OFF 开关**（此时扫描必落）。⛔ 不允许“删了开关但没补扫描”
    （那是一个不设防的单函数 D-ABI 开关）、⛔ 也不允许“开关留成 ON”。
    **回退路径（只在 P2b 明确放弃 `Op::Call` 扫描时才走）**：`git restore --source a2ecb79b -- <8 个修改文件>` +
    **`git rm src/aot/guest_state.h`**（第 9 项是 `1b73d62d` **新建**的文件，`a2ecb79b` 里不存在，
    `git restore` **删不掉**它），再**新建一条提交**；⛔ `reset` / `amend` / `rebase`。**不放弃扫描就不回退**
    （M1 是 20 行，不是返工级成本）。
    【实测·HEAD `27bc2423`】本轮（2026-12-13）**继承判据满足**：M2 已 4/4，M1 已落 `9079527b`（74 行）；`Op::Call` tripwire 待 v1 放宽块门槛时首负例 `0x407D70`；
    **本轮不回退**（P2b 没放弃扫描）⇒ P2b 的处置 = “① 先补扫描再删开关”或“② 保留 default-OFF”。
    **开工前先查 cache 的值**：`Select-String -Path out/CMakeCache.txt -Pattern '^LIFT_AOT_PROTO_DABI:STRING=$'`
    **必须命中 1 行**（值空 = 默认 OFF）；⛔ 不要用 `grep` 的**输出是否为空**判断——正确状态下它仍会打印
    `LIFT_AOT_PROTO_DABI:STRING=`（本轮实测 `out/CMakeCache.txt:306`）。或显式
    `cmake --preset windows-x64 -DLIFT_AOT_PROTO_DABI=`。**cache = `out/CMakeCache.txt` 的变量**，
    ⛔ **不是 `out/.cache/`**（那里是 clangd 索引，复审读数 2,947 / 本轮 2,945 个文件；按“目录为空”判断会误红）。
    报告里写明“继承了 9 项里的哪几项 / M1 选了 ① 还是 ② / cache 的读数”。
34. **生成物形状夹具（v12 / m11）**：P2b 的 gate 必须有**至少一条具名夹具**断言生成物形状
    （`@g_*` 有两形：specialized symbol + thunk；直接 call 站点**没有** `%st` 访问；thunk 入口首访是 load、
    出口按 live-out 写回；全树 `switch i32 %kind` 恰好 2 case；thunk 数 = 表外入口数）。
    P2a 的 8/8、9/10、BAIL 映射、wrapper 164 B 是**一次性人工读数**（`p2a-review §1.5`：5 条具名用例对
    scaffold 不敏感），按 AGENTS §18 **明写不进常驻门禁**；若要把 P2a 的隔离变成常驻门禁，必须**新建**一条
    能对 scaffold 红的用例（OFF 逐字节 / ON 只改 part00），⛔ 不要留成“读者自己知道”。

## 13. 调用点 v13：shim = 真调用（设计单，取代 `@lift_shim_post` 五分类与 64 步上界）

> **状态：设计单，未实现。** 2026-12-14。触发 = 50 根边界（§12 第 7 条第 16 轮）+
> 用户裁决：**“调用 shim 与调用 guest 函数没有本质区别，只多一层 guest-ABI 适配；‘迭代帧 + 上限’不该存在。”**
> 本节是**目标形状 + 迁移判据**，⛔ 不是已落地的读数。现有的 `--proto-dabi` 路径在 S1–S5 完成前照旧。

### 13.1 现状（读数，不是断言）

- **形状**：D 体里**所有非 D→D 的调用点**（直接调用 / 间接调用 / shim / 非入口）都走同一条路：
  `@lift_proto_step(…, mode 0)` 拿一个 `next` EA → `@lift_shim_post(%next, %ret_ea)` 五分类
  （① `next == %ret_ea` ⇒ 帧返回；②a 停机；②b SEH；③ 桩页；④ 回调；⑤ 迭代派发，≤64 步）。
  出处：`lift_gen_emit.cpp` 的 `emitProtoShimPost` 注释原文——“五分类**只有这一份**：v1 调用点的
  非 D→D 路径（直接 / 间接 / shim / 非入口）全走它”。
- **读数**：50 根停 `0x00407D19`（`frames 0`、arena `0/0/0`）；计数
  `shim-post=5 shim-stub=3 shim-step=65 shim-stop=1 shim-post-ok=4`。
  那 64 步是 **20 条记录 × 3 个组件跳**的真表遍历（第三槽 20 个块互不相同、各出现一次；
  `eax` 每轮变、`esp` 恒定、`insns` 每轮 +3k~7k）⇒ **不是环**，是预算被数据顶穿；
  绿侧（49 根）⑤ 步平均 0.119 次/shim-post、最深 22 步。
- **三条不成立的推断**（本节的直接靶子）：
  1. **`next == %ret_ea` ⇒ “我这一帧 return 了”**。它只说明控制到了那个 EA，不说明返回地址被 `pop` 过；
     而 status 0 的语义是“调用者可以从 canonical 重载 live-out 并继续”——那是关于**栈**的断言。
     ⚠ `dabiCommitAndReturn` 里的同一判据**是可靠的**：那里 `%ret_ea` 是真 `ret` 从 `[esp]` 弹出的值。
  2. **用运行时循环代替 call/return**：调用者的 resume EA 在构建期就已知（`call` 的下一条指令），
     却交给运行时去“迭代到帧返回”。
  3. **用计数当判据**：64 是原型期样本（当时最深 ~15 步）的余量，不是任何不变量。
     它唯一的结构性理由是“这个内联循环里没人看时钟”（`--max-frames` / `--time-limit` 在 Present 观察点执行）。

### 13.2 判据：为什么现状是错的

1. **x86 的调用深度只在 guest 栈上**。所以“把 next EA 交回宿主继续执行”本身**不是**破坏栈——
   那是 trampoline 的 goto，扁平化成立的前提正是它**不对帧做任何断言**。
2. 错的是把这个 goto **升级**成帧边界：D→D 调用点压了 `%resume` 再 `call @g_C_s`，C 返回 status 0 时
   caller 就认为“我压的那格已被 `ret` 弹掉，栈平衡”并继续跑自己的 SSA。若 C 是靠 `jmp` 到同一 EA
   （没有 `pop`），caller 之后自己的 `ret` 就会多弹一格 ⇒ **真的破坏栈**。
3. shim 与 guest 调用同构：**适配层的契约是“像函数一样返回”**，不是“交出下一个 EA”。
   一旦调用点是真调用，五分类、⑤ 迭代、64 上界、“帧返回推断”就**一起消失**（不是被调参）。
4. **回退只允许发生在三个地方**：停机、guest 异常/SEH、以及“回调没有正常返回”（控制改道，属异常族）。
   ⛔ **“需要回到 guest 执行”本身不是回退理由** —— 那是 13.3.4 的同步调用要解决的用例。

> **审核结论（2026-12-14，`review-design13.md`）：本设计单第一版有 4 条 P0，已在下文逐条修正。**
> ① **status 编码三套不一致**（§3.3 闭集合没有 `0x4000_0000`，第一版又自造了 `1=HANDOFF/2=停机`）
> ⇒ 已补 §3.3 的 HANDOFF 行，§13 一律**只用 §3.3 的闭集合**。
> ② **“shim 正常返回 / 改道 / 停机 / SEH”没有来源**（`ShimFn = void(*)(X86&, ShimCall&)`；`take_control`
> 是局部量；`ShimDef` 没有状态位，`gen/lift_iat.cpp` 自己写着用 10 条手写名单兜）
> ⇒ 13.3.1 改成**给 `invokeById` 加返回值**（`ShimOutcome`），⛔ 不靠比较 `cpu.eip`。
> ③ **回调 ABI 写反**：实现是 **stdcall**（`core/guest_call.h`：只支持 stdcall 回调，`ret n` 由 guest 自己弹）
> ⇒ 13.3.4 已改；⛔ 壳不许再清栈（否则双清）。
> ④ **删 `GuestCallStack` 会连带删掉 SEH 的边界判据**（`aot_run.cpp` 的 `pumpSeh` 靠栈上 `kContinuationEa`
> 那一格证明“展开不跨宿主帧”）⇒ 13.4 改成**只退役 resume 调度那半边，保留帧登记 + 边界槽**。

### 13.3 目标形状

#### 13.3.1 适配层：`%ShimOut` + 每个槽一个薄壳

```llvm
; ⛔ 不能用 %GuestRet（8 B）：它装不下 XMM0（16 B）/ ST0（8 B），也没有 %esp。
;    大结构按值返回由 LLVM 走 sret，和 %GuestRet 的"寄存器返回"不冲突（§11 的 clang probe 结论）。
%ShimOut = type { i32 status, i32 next, i32 eax, i32 edx, i32 esp, i64 st0, <2 x i64> xmm0 }
```

- **`status` 只用 §3.3 的闭集合**（⛔ 本节不自造编码）：
  | status | 含义 | 谁产生 |
  |---|---|---|
  | `0` | 正常返回：控制回到本次调用点（resume 在构建期已知） | `ShimOutcome::Normal` |
  | `1` | STOP（`ExitProcess` / shim 主动置停 / host 已置停） | `ShimOutcome::Stop` |
  | `0x4000_0000` + `next` | HANDOFF：shim 把控制改道（模态泵 / 回调没正常返回 / `take_control`） | `ShimOutcome::Redirect` |
  | `3` | SEH-PENDING（中间值，调用点必须立即 `@seh_pump`，⛔ 不上抛） | `ShimOutcome::Seh` |
- **来源必须显式**（P0-2 的修正）：`ShimRegistry::invokeById` 现在只返回 `bool`，`ShimFn` 是
  `void(*)(X86&, ShimCall&)` ⇒ 薄壳**拿不到**“正常返回 / 改道 / 停机 / SEH”。
  修法 = 给注册表加一个**旁路返回值**（⛔ 不改 `ShimFn` 的签名）：
  `ShimOutcome ShimRegistry::invokeById(X86&, std::uint32_t id)`，`ShimOutcome{kind, next}`；
  现有的 `take_control` 局部量改成写进 `ShimCall`（或注册表上的一个槽），由 `invokeById` 收口。
  ⛔ **薄壳不许靠比较 `cpu.eip` 反推**（那正是 §13.1 要消灭的推断）。
- **生成期**：为 D 体实际调用到的每个 shim **槽**生成
  `define %ShimOut @shim_<ctx>_<slot>(ptr %host, ptr %mem, i32 %resume)`。
  薄壳调用 `invokeById`（`GuestCall` 已按 ABI 取参；`ShimDef` 带 `Conv` + `argc`，但
  ⚠ `Conv` 只有 `Stdcall / Cdecl / Varargs`（`core/shims.h`）——**thiscall/fastcall 不可表达**，
  COM 槽把 `this` 当**栈 arg0**（`core/com.cpp`）⇒ 见 13.9 待核第 3 条）。
- **返回值通道**：现有 shim 体是**直接写 `X86` 的寄存器字段**、`ShimFn` 返回 `void` ⇒ 薄壳把
  `cpu.eax / edx / xmm0 / st0` 与**清理后的 `esp`** 一起塞进 `%ShimOut`；调用点再做
  `extractvalue` 把它们落回 SSA（⛔ 调用点不读 canonical）。
- **栈清理沿用每槽的实现值，⛔ 不按 `Conv` 现算**（P0 修正）：现有实现是
  `4 + (Stdcall ? argc*4 : 0)`（`shims.cpp` 的 `invokePrepared` / `stdcall_bytes`），
  实例：`timeGetTime` +4、`GetSystemTime` +8、varargs `wsprintfA` +4（caller 清）、
  COM `Present` +24（`argc=5` 含 `this`）。v13 只要求“把那个数写进 `%ShimOut.esp`”，
  ⛔ 不重新推导 ABI 字节数（`%ShimOut.esp` = `[esp]` 处弹掉返回地址 + `stdcall_bytes` 之后的值）。

#### 13.3.2 调用点 IR（构建期决定，运行期零分类）

```llvm
; 例：stdcall，0 参（timeGetTime）；%resume = call 的下一条指令（构建期常量）
%sp   = sub i32 %esp, 4
%addr = getelementptr i8, ptr %mem, i32 %sp
store i32 <resume>, ptr %addr
%r      = call %ShimOut @shim_kernel32__timeGetTime(ptr %host, ptr %mem, i32 %sp)
%status = extractvalue %ShimOut %r, 0
%ok     = icmp eq i32 %status, 0
br i1 %ok, label %sp_ret, label %bb_<classify>
sp_ret:                                     ; 返回值落回本站 SSA，⛔ 不读 canonical
%eax_  = extractvalue %ShimOut %r, 2
%edx_  = extractvalue %ShimOut %r, 3
%esp_  = extractvalue %ShimOut %r, 4      ; 已含 `4 + stdcall_bytes`
%st0_  = extractvalue %ShimOut %r, 5
%xmm0_ = extractvalue %ShimOut %r, 6
br label %bb_<resume>
```

- `bb_<resume>`：**直接继续**（`%esp` 来自 `%ShimOut.esp`；canonical 只在边界提交）。
  `%resume` 是**本地块** ⇒ 不需要派发表条目。
- `bb_<classify>`：`status` 1 / `0x4000_0000` / 3 复用 §4.4 ④的既有分类（BAIL 逐帧匹配 /
  `ret %g_F_out` 上抛 / `@seh_pump`）。★ **HANDOFF 的 target 必须在 `lift_table.inc` 里**——
  加一条**生成期 gate**（`rg` 表的 entry 集合），否则宿主那次派发只能响亮停（`review-design13` P1）。
- ⛔ 调用点不再出现 `@lift_proto_step(…, mode 0)` 与 `@lift_shim_post`。

#### 13.3.3 非 D→D 的 guest callee（未特化 / 间接 / 桩页）

需要一个“**当成函数调用**”的入口：★ **已落地（2026-12-14，提交 `8b1723a3`；补裁见 §13.9 第 1 条）**
`@lift_call_guest(ptr %host, ptr %mem, ptr @lift_cc_<owner>, i32 target, i32 ret_ea) -> %GuestOut`。
helper 做三件事：`canonical → cpu` **36 B（⛔ 不拷 eip）** → `fn(&cpu, mem, target)` → `cpu → canonical` **40 B**；
只返回 `{0, 0x40000000}`：`next == ret_ea` ⇒ 0（正常返回），其余一切 next（含 `kLiftHalt`、`kSehDispatchEa`）⇒ HANDOFF + next。
⛔ 不返回 status 3（D wrapper 没有 status-3 臂，会落 `pd_halt` 吞掉 SEH）。
调用点形状与 13.3.2 一致；**闭包档**的 D→U **直接**调用走它（`--split` 的跨份可见性靠生成物里的 declare：
split=1 时 support 与 D 体同份；split>1 时 support 定义只在 part0、其它份按引用 declare，见
`docs/03-emulator/v13/split8/`）；
单根档 / 间接 / 动态目标仍 HANDOFF。生成物：1,213 处 `call %GuestOut @lift_call_guest(...)`（全闭包）。
桩页 EA 由适配层直接派发（= 现状 ③ 的语义），**不进**运行时循环。

★ **2026-12-15：全闭包 split=8 已能生成（提交 `ead92f79`，单 `REQ-01M9SCS8AKZ550C33N1R0FNG90` done）**：
选中 D 分量不再全钉 part0 —— support 拆成"每份最小 header + part0 一次 definitions"，跨份
`@lift_cc_`/`@lift_old_`/`@g_*_s`/`@g_` thunk/`@shim_p0_*`/`@lift_enter` 改为 declare，
分桶改为确定性 LPT；空份 manifest 写 `-`（`verify-split` 只在 `functions==0` 接受）。
读数（1,332 根 / ON / split=8 / C1 后）：`specialized=807 skipped=525`、`max-part=20,341,728 B`
（< 20 MiB）、8 份 `functions>0`、8 份 define 集合与 split=1 相同（10,798 个名字 / `lift_cc_` 8,331）、
boot-240 指纹不变。工作稿：`docs/03-emulator/v13/split8/`。

#### 13.3.4 宿主 → guest 的**同步调用**（WndProc / `EnumXxx` / 定时器回调）

> ★ 用户裁决（2026-12-14）：**shim 侧必须能“在一个 guest 堆栈环境里同步调用 guest 代码”**。
> 这是一等能力，不是回退路径。历史上的 **resume 风格**（哨兵 EA + `GuestCallStack` +
> `@lift_proto_callback_pump` + “泵回来再 resume”）就是为这件事做的**临时绕过**：
> 它把“回调返回”和“控制改道”压进同一个 EA 通道，因此必须靠哨兵、泵、续延哨兵来分辨 ⇒ 晦涩。
> v13 用**真调用**取而代之；只有**停机 / 异常 / 回调没有正常返回**才回退。

- **形状**（每个回调种类一个薄壳；参数按 §3.4 压栈）：
  ```llvm
  ; 例：WndProc(HWND, UINT, WPARAM, LPARAM) → LRESULT。★ Win32 回调是 **stdcall**，
  ;     `ret 16` 由 guest 自己弹参（`core/guest_call.h`：只支持 stdcall 回调）⇒ ⛔ 壳不许清栈。
  %GuestOut = type { i32 status, i32 next, i32 eax, i32 edx, i64 st0, <2 x i64> xmm0 }
  %r = call %GuestOut @lift_call_guest_sync(ptr %host, ptr %mem,
                                            i32 <callback_ea>,     ; 运行期由 guest 注册得到
                                            i32 <ret_sentinel>,    ; 桩页发号的合成返回地址
                                            i32 4, ptr %args_blob)  ; 参数按 §3.4 顺序
  %st = extractvalue %GuestOut %r, 0    ; 0 = 正常返回（EAX = LRESULT）
  ```
  语义：在**当前 guest 栈**上压 `%argc` 个参数与哨兵返回地址 ⇒ 同步跑 `%callee` 到它**自己的 `ret`**
  ⇒ 把返回值（EAX / EDX:EAX / XMM0 / ST0）带回来。
- **为什么这次可靠**（与 §13.1 的“帧返回推断”区别）：`%callee` 必须是 **D-ABI 体**，所以调的是
  **统一形状的 thunk `@g_<EA>`**（`lookup_entry` 的 kind 0，返回 `%GuestRet`；⛔ 运行期**不能**调
  `@g_C_s`——那是每个函数私有的 `%g_C_in/out` 结构），`%ret_ea` = 哨兵；它执行 `ret` 时走
  `dabiCommitAndReturn` 的**真 `ret` 站点**（`%ret_ea` 是从 `[esp]` 弹出来的哨兵值）⇒ status 0 是**事实**。
- **哨兵必须来自桩页发号**（`addRuntime`），⛔ 不写字面量（§12.8 第 2 条）；哨兵 EA 的 handler = **响亮停**
  （正常路径下没人派发它；被派发 ⇒ 栈被动过）。
- **COM 回调**要走 `callee_ecx`（`core/guest_call.h` 的 `ShimCall::callee_ecx`，`dshow/guest_invoke.cpp` 已有先例），
  ⛔ 不要把 `this` 当第 1 个栈参数（那是 COM **导入**槽的方向）。
- **入口判据（响亮失败，⛔ 不静默回退）**：原子入口不许写死“必须有特化入口”这种构建期假设 ——
  `WndProc` 的 EA 是 guest 在 `RegisterClass` 里给的，**构建期不知道**。判据放在**运行期**：
  `@lift_call_guest_sync` 入口查 `@lookup_entry(%callee)` 是否为 D-ABI 入口（thunk），
  不是 ⇒ **响亮停并点名 EA**（⛔ 不许降级成“交回宿主续跑”）。
  ⚠ 待核：闭包的 call-closure 软根能否把这类 EA 预先收进来，使该停点在实际运行中永不触发。
- **host 栈**：同步调用**必然**在宿主栈上嵌套（host → guest 回调 → 它自己的 shim → 再回调 …）。
  这是允许的，且与 §4.7 / 用户裁决 #4 **不冲突**：那条约束的是 **guest→guest** 的控制转移
  （`jmp`/`ret` 不得长宿主栈）；这里多出来的是**回调的真实调用帧**，深度 = 回调嵌套层数（预期很浅）。
  ⛔ 不加 host 栈深度守卫（`LIFT_AOT_HOST_DEPTH_GUARD=OFF` 是用户裁决）；只登记“预期很浅”并量一次。
- **回调里再进 shim**：允许，薄壳可重入；⚠ 但**同一个槽**的薄壳不得有可变 static 状态，
  **且 shim 体本身有单字段状态**（`X86` 的 `shim.last_error` / `shim.callback`，`core/x86.h`）
  ⇒ 13.8 的重入判据要覆盖 **shim 体**，不只是壳。
- **回调没有正常返回**（`WM_CLOSE`/`DestroyWindow` 的退出路径、`longjmp`、置停、SEH）：属于**异常族**。
  处置 = 沿宿主调用栈**原样上行返回值**（shim 函数返回 `HANDOFF`/停机/SEH 状态，⛔ 不用 C++ 展开、
  ⛔ 不用长跳），D 体按 §4.4 ④ 同一族处理：`0x4000_0000`（HANDOFF + 真 next）⇒ 宿主接手；
  `1` 停机；`3` SEH。
  ★ 关键：**上行的是返回值，不是 EA 通道** ⇒ 不需要哨兵/泵/续延哨兵。
- **退役（只退 resume 调度那半边）**：`kContinuationEa` 的**“续延哨兵 = 下一个该跑谁”语义**、
  `@lift_proto_callback_pump`（今天已 0 调用者）、`lift_proto_callback_{is_cont,cont_ok,cont_fallback}`、
  “回调活动 ⇒ 整帧交回宿主”的 ④ 分支。
  ★ **保留 `GuestCallStack` 的帧登记与栈上边界槽**：`aot_run.cpp` 的 `pumpSeh` 靠它证明
  “展开不跨宿主帧”（找不到那一格 ⇒ `UnhandledException`）⇒ ⛔ 不许连带删掉，否则 Quit/SEH 路由先红。
  同步调用要把自己的帧**登记进同一张表**（api 名 + 边界槽地址），只是边界槽里写的是**桩页哨兵**而不是
  `kContinuationEa`；`pumpSeh` 的判据改成“找最内层登记的边界槽”。
  退役前提 = 全部回调走同步调用，且 SAVE10 与 boot-240 的**指纹**都不变（SAVE10 只作指纹，
  ⛔ 不作 A/B —— 它结尾有 8 s `t.delay`）。

★ **2026-12-15：S4b WndProc 家族已迁（提交 `429cd2ca`；发射器 C2 是 `fbf75de9`）**：
`CreateWindowExA`（WM_CREATE）/`DestroyWindow`（WM_DESTROY）/`ShowWindow`（WM_SIZE）/`UpdateWindow`（WM_PAINT）/
`SendMessageA` 都走 `wndProcSyncCall`（`callGuestSync`；Normal 才做旧续延的副作用；`GuestSyncKind` 各档与 S4a
一致）；OFF / 结构不可用仍走 `startWndProc`+`finishShim` 旧路。取得哨兵后 `callGuestSync` 返回 `Unavailable` ⇒
**命名响亮停**（不再静默退回旧路）。`kTakeControlImports` 的 WndProc 家族 6 槽（含 S4a 的 `DispatchMessageA`）
入 `shimShellMigrated`（42 → 48）；C2 把 `call [mem]` 的"静态已解析"限定为 PE `import_slots`（非 IAT 绝对 call
走动态 HANDOFF）。读数（1,332 根 / ON / split=8）：`specialized=811 skipped=521`（807/525 → 811/521；
`0x4B92F0`/`0x4B99B7`/`0x4BA310` 不再 skip，另解锁 `0x4EE154`），`@lookup_entry` 命中 `le_hit_4B92F0`
（kind 0），`max-part=20,461,026 B`（< 20 MiB，余量 510,494 B）；boot-240 指纹不变（`sync-call=2/2/0`）；
SAVE10 `sync-call=44/44/0`、`scenario-save10: survived`。已知偏差（需后续设计 + 夹具）：WndProc 内 SEH 的
sync 边界（`shimGuestSyncReturn` 响亮停；嵌套 `retainSyncFrameForSeh` 只保留栈顶）与 Normal 回写 9 槽
（ECX 差异）/Stop 停点差异；boot-240/SAVE10 未触发（`raise=0`）。工作稿：`docs/03-emulator/v13/s4b/`。

★ **2026-12-16：U1 fs/gs 已落地（提交 `3e2f3ef7`）**：D 体 fs/gs 基址走 `%host` → `HostCtx.cpu`（`offsetof`）→
`X86.fs_base/gs_base`；删除 `protoDabiNeedsCpuReason` 的 fs/gs 内存操作数拒因（保留段寄存器操作数与 1/2/4 字节门）。
读数（1,332 根 / ON / split=8）：`specialized=1003 skipped=329`（811/521 → +192），`fs:/gs` 234→0，`skip 0x45EAC0` 消失；
`0x45EAC0` 成为 D 入口（`le_hit_45EAC0`，kind 0），D 体 3×两级取址（无 `%host` 直读 52/56）。实测 `max-part=21,376,838 B`
超过旧 20 MiB ⇒ 按用户 2026-12-15 裁决保持 split=8，固定上限上调为 **22 MiB = 23,068,672 B**
（`lift_gen.cpp` / `tests/cmake/lift_aot_split.cmake` 两处同步，非动态上界）。boot-240/SAVE10 指纹不变
（`sync-call=2/2/0`、`44/44/0`）。守卫：`tools/test/dabi-fsgs.test.mjs`（源码形状；变异红）+
`proto-fsgs-lifted`（合成 PE：错 canonical vs 正确 live X86，读/写断言）。未覆盖 / 未做：运行期只验 `fs:0` 32 位 mov；
`gs:` / 非零 disp / 回绕 / SEH 异常路径未做运行期断言；`lea` / rep-string 的 fs/gs 语义未实现、不声称支持
（`REQ-01M9X80AARHHXPTKR15KGSPVD0`）。工作稿：`docs/03-emulator/v13/u1-fsgs/`。

★ **2026-12-16：U2 font 同步已落地（提交 `cc196e82`）**：`EnumFontFamiliesExA` 在取得哨兵后由宿主循环逐条 `callGuestSync`
（4 参回调：`lf,tm,4,lparam`）；Normal 才按 EAX 极性停止/完成并 free；Stop/Seh/Redirect/Bail/Unavailable 不继续、不 free；
取得哨兵后的 Unavailable 响亮停（Trap + 点名 api）；OFF / 无桩页保留旧 `GuestCallStack` fallback。`0x45F6C0` 仍因
S5 call site `0x45F767` 为 skip，`EnumFontFamiliesExA` 仍未入 `shimShellMigrated`（按裁决）。读数：boot-240
`sync-call=18/18/0`、SAVE10 `60/60/0`（各 +16 font），指纹不变；`tests/sync_call.cpp` 新增 4 个 font 用例
（complete / EAX=0 / sync Stop / post-sentinel Unavailable），`sync-call` 322 checks；`gdi` OFF fallback 仍绿。
accepted 差异：非 Normal 不 free、Stop 现场（弹 24 B / 写 ret_ea）、caller-ECX（当前不可观察）。
工作稿：`docs/03-emulator/v13/u2-font/`。

★ **2026-12-16：sync-SEH / 嵌套 sync 帧保留已落地（提交 `62aa5dcc`；用户裁决接受显式差异）**：sync 帧按调用深度保留
整链（`retainSyncFramesForSeh`），保留到哨兵被派发或 run reset；`pumpSyntheticEas` 不再在 `seh_.busy()` 转 false 时 pop，
pending/resolved 走纯决策接缝；`shimGuestSyncReturn` 按最内层保留帧 + 哨兵槽 + 入口 ESP 分类，SEH 已处理后回哨兵给出
命名 Trap（不恢复 producer Normal 续延），保留帧整链注销；无保留帧时保留原 generic 文案。具名覆盖：`sync-call` 489 checks /
`seh-boundary` 206 checks / `seh` / `guest-call` 4/4 CTest；ON boot-240/SAVE10 指纹不变（`raise=0`，
`sync-call=18/18/0`、`60/60/0`）。残余：AotHost 两行接线点仍只有 code review，真实 SEH 路由未触发（`raise=0`）。
工作稿：`docs/03-emulator/v13/sync-seh/`。


#### 13.3.5 跨分量 `jmp`（不是 call）

现状把 `jmp` 出去也变成 HANDOFF + `pd_cont_*` “迭代到本帧 `%ret_ea`”。v13 的处置：
- **默认 HANDOFF 交宿主**（`{0x40000000, target}`），⛔ 不再声明帧边界；
- 可选优化：按 §4.7 用 `musttail`（待核：LLVM 对同函数内跨分量 `jmp` 的 `musttail` 是否可达）。
- `pd_cont_*` 整族随之删除（它的**唯一**目的就是替运行时“把余下的帧跑完”）。

### 13.4 删除 / 保留清单

| 删除 | 位置 | 理由 |
|---|---|---|
| `@lift_shim_post` / `@lift_shim_post_slow` 五分类 | `emitProtoShimPost` | 由真调用 + `%ShimOut` 取代 |
| ⑤ 迭代循环与 **64 上界** | 同上 | 没有“需要迭代的帧”了 |
| 调用点的 `@lift_proto_step(mode 0)` | `emitProtoCall` 的非 D→D 分支 | 改走薄壳 |
| `pd_cont_*` 的 run-to-`%ret_ea` | `emitProtoHandoff` | 同上 |
| `sp_resume` / `pd_cont_ok` 铸造 status 0 | 同上 | status 0 只能由真 `ret` 产生 |
| **resume 调度那半边**：`kContinuationEa` 的“下一个该跑谁”语义 / `@lift_proto_callback_pump` / `lift_proto_callback_{is_cont,cont_ok,cont_fallback}` / ④“回调活动 ⇒ 整帧交回宿主” | §4.6 / `lift_abi.cpp` / `emitProtoHandoff` | 由 13.3.4 的**同步调用**取代；⚠ `GuestCallStack` 的**帧登记 + 栈上边界槽**与 `mustDispatchAt` **不在此列**（前者是 SEH 判据，后者是 skip-logo 的 hook 边界，见 `aot_hook_ea.h`） |

| 保留 | 理由 |
|---|---|
| `dabiCommitAndReturn` 的 status 0（真 `ret` 站点） | 唯一合法的“帧返回”来源（§4.4 返回点 b） |
| HANDOFF `{0x40000000, EA}` | 显式“控制改道、本帧放弃”出口 |
| `@lift_enter` / `@seh_pump` / BAIL 逐帧匹配 | §4.5 / §6 |
| U-ABI 的 `ret i32 <EA>` | 只留 U 函数与 adapter（§8.2 的 IR 形状判据） |

### 13.5 与覆盖率的关系

两条调用路径共存（13.3.2 的薄壳 / 13.3.3 的 `@lift_call_guest`），判据是**可计数的**：
`@lift_call_guest` 的调用次数应随 `specialized` 覆盖率上升而下降。⛔ **不许**用“把预算调大”换覆盖率。

### 13.6 性能后果与替代

- 代价：每次跨分量 `jmp` / 非特化调用各一次宿主往返（`fn(&cpu, mem, ea)` + 表查找）。
- 现状这条路径的频率不高：27 根 boot-240 是 `cont-ok=55 / cont-fallback=12` ⇒ 先按读数走，⛔ 不预先优化。
- 若成为瓶颈，顺序是：① 覆盖率（让被调者特化）；② `musttail`（§4.7）；③ 最后才讨论任何“批处理”，
  且**批处理只决定“多久回一次宿主”，⛔ 不决定正确性**。

### 13.7 迁移步骤（每步都要判据）

| 步 | 做什么 | 判据（读数） |
|---|---|---|
| **S1** | 只把一个 **stdcall、无回调、无浮点返回** 的 shim（`timeGetTime`）改成 13.3.2 的形状 | ★ **必须证明新路径真的被走到**：加计数器 `shim-shell=<slot>` 并 `= 1`（否则 26 根那个绿可能只是壳没跑）；`esp` 逐调用断言 `= before + 4 + stdcall_bytes`；26 根指纹 + OFF 12/12 |
| **S2** | 扩到 cdecl + 指针参数（`GetSystemTime` 类：写 guest 内存） | ⛔ 不用“调用计数不变”当判据（那证明不了参数取对）：改成**目标 guest 内存字节与 OFF 逐字节对照**，另加 `esp` 断言（cdecl：caller 的 `add esp,N` 之后 = before） |
| **S3** | `__int64`（EDX:EAX）/ `float·double`（ST0 或 XMM0）/ sret 大结构 | 同上；浮点路径要与 OFF 的字段一致 |
| **S4** | 带回调的 shim（`Present` / `EnumXxx`），薄壳内嵌套 `@lift_enter` | SAVE10 路由**不作 A/B**（8 s `t.delay`），只作指纹；另跑 boot-240 |
| **S5** | 删除 13.4 的对照物（五分类 / ⑤ / 64 / `pd_cont_*`） | `rg` 零命中；50 / 64 / 105 根如实报 |

每步只动**该步涉及**的发射点；⛔ 不要一次全删（S1–S4 期间旧路径仍在，靠计数确认新路径被走到）。

### 13.8 风险 / 反例（逐条写“症状 / 怎么验”）

| 风险 | 症状 | 验证 |
|---|---|---|
| shim 内部转向（不返回本调用点） | 若被当成 `status 0` ⇒ 多跑/少跑一段 guest | 薄壳必须**显式**给 `0x4000_0000` + next；用 `MessageBox`/模态泵类 shim 验 |
| `longjmp` / `ExitProcess` / shim 主动置停 | 走成 `status 0` ⇒ 后续凭空执行 | 同上；停机必须 `1`（STOP） |
| SEH / `RaiseException` | 异常被吞 / 栈没展开 | 沿用 §6 的 `status 3` + `@seh_pump`；`0x41389A` 的 `retn` 续延必须仍匹配 |
| 可变参数（`printf` / `wsprintfA`） | `argc` 只是诊断值 ⇒ 栈清理错 | 按 §3.4：varargs = cdecl，caller 清栈；⛔ 不让薄壳按 `argc` 清 |
| `thiscall` 的 `this` 在 ECX / `fastcall` 的前两参 | 参数取错位 | 用 §3.4 表逐条对照；`Conv` 若未统计 fastcall ⇒ 先补统计 |
| `ret imm16` 的归属 | `esp` 多减 / 少减 `argc*4` | 断言“薄壳出口 `esp` = 入口 `esp` + `4 + imm16`” |
| `__int64` 返回 / `__m128` / ST0 | 只写 EAX ⇒ 高半错 | 按 §3.4 表逐类型验证（S3） |
| DF 跨调用边界 | 方向标志泄漏 | §3.4：调用边界 DF 必须为 0 |
| 回调入口**不是** D-ABI 体（例如 guest 运行期才注册、闭包没收到） | 同步调用退回“跑不到 `ret`”⇒ 若静默降级就是老 bug 复现 | `@lift_call_guest_sync` 入口查 `@lookup_entry` 的 kind；不是 ⇒ **响亮停并点名 EA**。造一个非特化回调的夹具验证它会红 |
| 回调嵌套的 host 栈深度 | 深递归回调（WndProc 里再弹模态框）⇒ host 栈增长 / 溢出 | 同步调用允许嵌套；量一次深度上界（`LIFT_AOT_HOST_DEPTH_GUARD` 保持 OFF，⛔ 不靠守卫兜） |
| 回调里的重入 | 同一薄壳被重入 ⇒ 状态被覆盖 | 每个回调种类的薄壳**无可变 static**；用一个“WndProc 里再发消息”的夹具验 |
| 退出路径（`WM_CLOSE` → 退出） | 回调不返回，若被当成正常返回 ⇒ 继续跑已销毁的现场 | 走 13.3.4 的“异常族上行”：`1`（STOP）/ `3`（SEH）；Quit route 的指纹必须不变（§8.5） |
| 与 `%st` ABI=0 的冲突 | 薄壳要写 EAX/EDX ⇒ 必然碰 guest 寄存器 | 这是 P3.5 的下一步（`%st` 只在该薄壳边界出现），不是本节能消掉的 |

### 13.9 非目标 / 待核

- **非目标**：全闭包覆盖率（3,376 根）、SEH 的 P4 面、性能优化本身、`data/**`。
- **待核**：
  1. ★ **前置（不是待核，S1 之前必须定）**：`@lift_call_guest` **今天不存在** —— `@g_<EA>` thunk 只为
     `proto_dabi_eas` 里的根发射（`emitProtoThunk` / `lookup_entry`），未特化 root 只有 `lift_cc_*`
     （返回 i32 EA）；而 49 根实测 `shim-stub=599 / shim-post=607` ⇒ 运行期分类在今天是**常态**，不是边角。
     两条路必须先选一条：(a) 覆盖率收敛后只走 thunk；(b) 给 U-ABI 加“跑到自己 `ret` 就返回”的薄壳。
     ★ **裁决（2026-12-14）：选 (a) 的强形式 (c) —— 不引入 `@lift_call_guest` 这个新兜底原语**：
     · 被调者是 **D-ABI** ⇒ **真调用**（`@g_<EA>` thunk / `@g_C_s` 直调，视站点而定）；
     · 被调者**不是** D-ABI ⇒ **HANDOFF `{0x4000_0000, target}`**（trampoline 继续，本帧明确放弃）；
     · 回调入口不是 D-ABI ⇒ **响亮停并点名 EA**（§13.3.4）。
     理由：(b) 会把“`next == 哨兵` ⇒ 返回了”这条**不成立的推断**重新引入（只是缩小到未特化 callee），
     而那正是 §13.1 要消灭的东西；HANDOFF 不是回退到旧语义，它是**如实说“这一帧到此为止”**。
     代价：未特化 callee 的调用点要付一次宿主往返 —— 用覆盖率换，⛔ 不用启发式换。
     ★ **补裁（2026-12-14，晚于上一条；提交 `8b1723a3`）**：全闭包 ON 绿后测 A/B **没有收益**，复查定位到
     D→U 仍是 HANDOFF（`table lookups` ON 3.89M vs OFF 2.23M = **+75%**）：D→D 与部分 shim 变真调用，
     但 D→U 每调用 2 次 trampoline 往返。⇒ 对 **D 体的静态 guest call、目标非特化 D root** 改为
     **`@lift_call_guest`**（§13.3.3；IR 传生成期已知的 `ptr @lift_cc_<owner>`；helper 36 B 入 / 40 B 出，
     只返回 0 / HANDOFF，不查表、不返回 status 3）。不变：U 体 ABI、D→D、shim 薄壳、U→D gate、`X86`/canonical 布局。
     单根 / 间接 / 动态目标保持 HANDOFF。读数：`table lookups` 3,899,901 → 3,400,948（−12.79%），ON 全闭包仍绿。
     设计详版 `.tmp/du-call/design.md`；守卫 = `tests/proto_dabi.cpp` 的 helper 单测 + `tools/test/du-call.test.mjs`。
  2. **SEH 在 shim 站点的产生者**：删掉 `@lift_shim_post` 的 ②b 之后，`status 3` 只能由
     `invokeById` 的 `ShimOutcome::Seh` 产生并在调用点**立即** `@seh_pump`（`0x41389A → 0x4BB51C`
     的就地泵靠这条）——⛔ 不许上抛。
  3. **`take_control` 的 9 个站点能不能都映射到 `ShimOutcome`**：`RaiseException` / `RtlUnwind`
     （`kernel32_bootstrap.cpp`）这类今天靠**手写名单**兜的路径，必须逐个归到 `Normal / Redirect / Stop / Seh`
     四档之一；归不进去的 ⇒ 先补 `ShimOutcome` 的字段，⛔ 不许留在壳里靠 `cpu.eip` 比较。
  4. `musttail` 对跨分量 `jmp` 的可行性（§4.7）。
  5. `Conv` 只有 `Stdcall / Cdecl / Varargs`：**thiscall / fastcall 不可表达**。要么扩 `Conv`，要么把
     “每个槽的取参方式 + `stdcall_bytes`”做成生成期表（一次性审计，⛔ 不留运行时推导）。
  6. **回调入口 EA 的来源**：`WndProc` 是 guest 在 `RegisterClass`/`SetWindowLong` 里给的（运行期），
     构建期不可枚举 ⇒ 闭包的 call-closure 软根能否把它收进来？收不进来就得接受“运行期响亮停”，
     那 S4 的判据要改成“在 boot-240 + SAVE10 上该停点 0 次触发”。
  7. 同步调用的 host 栈深度上界（现状没量过；用“WndProc 里再弹模态框”的夹具量一次）。
  8. `%ShimOut` 走 sret 的开销：每个 shim 调用点一次 48 B 结构返回 —— 在 S1 就量一次
     （`__text` 增量 + 墙钟只作归因），⛔ 不许等到 S5 才发现它比五分类更贵。



