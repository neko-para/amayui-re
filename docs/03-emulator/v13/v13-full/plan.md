# 全闭包 3,376 根：可执行计划（只读审计 · 2026-12-14 · macOS arm64 · HEAD `948ad38e`）

> 只读审计产出。⛔ 未改产品代码 / 未构建 / 未跑 ctest / 未动 `out/`（只**读**了 `out/aot/**` 与
> `out/build.ninja`）/ 未动 `data/**`·`docs/**`·`corpus/**`。唯一写盘 = 本目录。
> 平台口径：仓库与设备 = macOS arm64 · `main` 单工作树；文中「win32 读数」= 引 `docs/` 的历史读数
> （⛔ 不当作本机读数）；「本机读数」= 我在 `948ad38e` 上**只读**取到的数。

## 结论摘要

1. **Q1 空指针已核到代码级**：`apps/emulator-lift/src/gen/lift_gen.cpp:5283-5293`（manifest 写出循环；`:5290` 是 `front()/back()`）
   的 `part_roots[i].front()`（同一行还有 `.back()`）是**唯一**一处对"可能为空的 vector"的裸解引用
   （全文件 `front()/back()` 逐条查过，其余都被 `!empty()` / `.insns.empty()` 守着）。
   故障地址 `@ host 0x0` 是 MSVC `vector::front()` 的签名（`back()` 会读 `_Mylast[-1]` = `0xFFFFFFFC`）。
2. **空桶不是随机、是分桶规则的必然**：`lift_gen_emit.cpp:11929-11937` 把 **`--proto-dabi` 选中的分量
   全部钉进 `buckets[0]`**（P2b-2 的 support-chunk 需要）⇒ part0 一开头就超过 `target = Σbody/8`；
   只要 `S（被选中字节）> T/8`，尾部桶必空。全闭包 `specialized ≈ 1,942 / 3,376`（第 8 轮）⇒ 成立。
   反过来说：**OFF 档（一个都没选中）永远不会踩到**——`out/aot/lift_aot.split.txt` 本机 8/8 非空就是证据。
3. **修掉空指针 ≠ split=8 全闭包可用**。同一条钉法 ⇒ `part00 ≳ T/4 ≈ 35 MB`，
   而 `lift-aot-split-manifest` 的判据 3 是**每份 ≤ 20 MB**（`lift_gen.cpp:3860/3893`）
   ⇒ 下一步**必红**在 20 MB 上界。本机 OFF 档已经到 19.38 MB / 20.97 MB（92.4%）。
   ⇒ 语义里程碑走 **split=1**；split=8 是**独立的一个构建形状交付**（要把选中分量散开 + support chunk
   只发一份 + 其它份 `declare`）。
4. **Q2**：全闭包今天只需要 4 件事：`SPLIT=1` + `--proto-dabi-file` + **`SKIP=ON`**（⛔ 不是 CTX §2 的
   `SKIP=OFF`；ON 档要求 skip，否则第一个 x87 根就把整趟 build 打死）+ 三态 oracle。win32 历史读数：
   split=1 全闭包 **278 s / 188 MB `.ll`**（第 10 轮，⛔ 不是本机数）。
5. **Q3**：第 9 轮列的 5 个"老形状发射点"**今天全部已挡/改道**（逐个行号见 §Q3）；
   `%cpu` 形状里只剩 **1 条无 `dabi_` 判据**的：`storeMemAt` 的 `@lift_note_write(ptr %cpu,…)`（需
   `LIFT_AOT_NOTE_WRITE=ON`，缺省 OFF）。另有 **1 条判据不同源**：段寄存器访问只在分类器里被拒
   （`lift_gen_emit.cpp:2334`），`run()` 的硬检查**没有**这一条 ⇒ `SKIP=OFF` 档会落到 clang 的
   `use of undefined value '%cpu'`（响亮但**不点名**）。
6. **Q4**：7 个里程碑（M0 基线 → M1 生成 → M2 编译 → M3 跑 → M4 归因 → M5 具名 route → M6 形状）。
   **最可能先红 = M1 生成那一步**，
   形态是 v13 的 `fail()` 点名某个 call site / resume EA（S0–S5 之后 call 站点是**穷举清单**，
   105 根之外的新站点没有任何已迁移形状可退）。其次才是编译（LLVM IR 非法）与跑（集合级语义）。
7. 与任务书**冲突的两条事实**（报事实，不改）：
   - **工作树不干净**：`git status --porcelain` = 2 个未跟踪需求单
     （`data/requirements/01M9SCS6F840CD2XEV3MS02BGG.md` = make-rep-pe 守卫红、
     `01M9SCS8AKZ550C33N1R0FNG90.md` = **就是 Q1 这张 bug 单**）。两份我都**只读**过（用于对齐口径），没有改。
   - 父级的 `.tmp/v13-onmac/iterate.sh` **没有 `--split`**（写死 `-DLIFT_AOT_SPLIT=8`）⇒ split=1 这条路
     要先给它加一个参数（脚本在 `.tmp`，不是产品树）。

---

## Q1 split=8 空指针（含最小修法与守卫）

### Q1.1 嫌疑点全表（`front()` 到底在哪、还有没有别的空指针）

命令：

```bash
cd apps/emulator-lift
rg -n '\.front\(\)|\.back\(\)' src/gen/lift_gen.cpp src/gen/lift_gen_emit.cpp
rg -n 'part_roots\[' src/gen/lift_gen.cpp src/gen/lift_gen_emit.cpp
rg -n 'part_roots\[i\]\.empty' src/gen/lift_gen.cpp   # 0 命中
```

| # | 位置（`文件:符号`） | 对空容器？ | 状态 |
|---|---|---|---|
| 1 | `lift_gen.cpp:5290` `main()` 的 split-manifest 写出循环：`hexEa(part_roots[i].front())` + `.back()` | **是**（`buckets[b]` 可空） | **已核 = 唯一候选**（`!empty` 守卫 0 命中） |
| 2 | `lift_gen_emit.cpp:11954-11995` `emitModuleSplit` 分桶 | 否（纯算术 + `parts`/`part_roots` 同时 `push_back`，`size()` 恒等） | 已核 |
| 3 | `lift_gen.cpp:5270-5305` 的 `parts[i]` / `names[i]` / `shas[i]` / `bytes[i]` | 否（同一个 `for (i<parts.size())` 内同时填） | 已核 |
| 4 | `lift_gen.cpp:3855` `parts.size() != split` 之后才进 manifest 循环 | — | 已核（`--split N` 早退在 `lift_gen.cpp:5155`：`--split` > 分量数 ⇒ exit 2） |
| 5 | `lift_gen.cpp:3254` `gate->eas.back()`、`:699/:990/:2735/:3546` 的 `insns.back()` | 否（都有 `!empty()` 前置） | 已核 |
| 6 | `emitModuleSplit` 里 `prologue.substr(0, prologue.size()-1)` | 空串时 `size()-1` 回绕，但 `substr` 会 clamp ⇒ 不崩 | 已核（不是空指针） |

⇒ **没有第二个空指针点**。也就是说：`host fault 0xC0000005 @ host 0x0` 只能是 #1，
且「打印完覆盖之后」这个时间点也对得上——`reportProtoDabiCoverage` 在 `emitModuleSplit`
里**先**打（`lift_gen_emit.cpp:11919`），分桶是纯算术，随后写 8 份 `.ll`，最后写 manifest。

### Q1.2 真的会在空桶上被调用吗（结构条件 + 反推）

分桶规则（`lift_gen_emit.cpp:11902-11950`）：

```
target = ceil(T / split)                       // T = Σ chunk 字节
buckets[0] += 所有被 --proto-dabi 选中的分量    // ★:11937 钉死
其余分量：贪心 —— 当前桶已非空且 acc+sz > target ⇒ 换下一桶、acc=0
```

- `buckets[0]` 一旦有选中分量就**恒非空** ⇒ 贪心从桶 0 起就正常工作；
- 每次换桶的前提都是**当前桶已吃满一个 `target`**（且它非空）⇒ 想让**桶 7 也非空**，必须换桶 7 次，
  即 `U ≥ 7×target`（桶 0 在 `S` 之上再吃 ~target，桶 1..6 各吃 ~target，桶 7 拿余量）
  ⇔ `S ≤ T − 7×target ≈ T/8`；反之 **`S > T/8 ⇒ 至少一个尾桶是空的**。
- 全闭包：`3,376` 根里 `specialized=1942 skipped=1434`（第 8 轮读数，`1,942/3,376 = 57.5%`），
  分量总数本机 = **10,510**（`out/aot/lift_aot.split.txt` 的 `functions=`）⇒ 选中占比 ≥18.5%（按个数），
  而**被选中的分量比同一个函数的 U 体更大**（同一 chunk 里同时有 `@g_<EA>_s` + 具名 thunk + `@lift_cc_` wrapper）
  ⇒ `S > T/8` 成立。
- **反推**：那次崩溃本身就把这条钉死了 —— 崩 ⇔ 空桶（#1 是唯一候选）⇔ `S > T/8 ≈ 17.5 MB`
  ⇒ `part00 = S + 贪心填入(≤ target) ≳ 2×T/8 = T/4 ≈ 35 MB > 20 MB`。

本机可核对的分母（**OFF 形状**，`apps/emulator-lift/out/aot/lift_aot.split.txt`，mtime 12:25）：

```
split=8 functions=10510 bytes=139706552 max-bytes=19377976
part00 = 17,399,071 B   part07 = 19,377,976 B（= 20,971,520 的 92.4%）

⇒ target = 139,706,552/8 = 17,463,319 B
```

**状态标注**：
- **代码级已核**：`front()` 是唯一候选 + 故障地址 `0x0` 与 `front()` 的读地址一致；
- **"桶确实为空"是推断（不是读数）**：它等价于 `S > T/8 ≈ 17.5 MB`，而"崩溃发生过"这件事**本身就反推出**
  它成立（否则 #1 不会被调用）；反过来，若某次复跑显示 `S ≤ T/8`，那说明崩溃在别处 ——
  附录 C 的三条指纹就是用来一次分辨这件事的（尤其第 3 条：manifest 只写到第 k 行 ⇒ 空桶就是第 k 个）。
- 我**没有实跑**复现（只读审计 + `out/` 不许碰 + 父级构建在跑）⇒ 这一条留给父级用附录 B/C
  的命令一次确认（产物全落 `.tmp`，不改 `out/`）。

### Q1.3 最小修法（判据：产物与单文件形态**语义相同**；分片只是编译单元划分）

**A. 崩溃（必需，~10 行，`lift_gen.cpp:5283-5293`）**

```cpp
for (std::size_t i = 0; i < parts.size(); ++i) {
    ...
    // 空桶是分桶规则的合法结果（P2b-2 把选中的分量全部钉进 part0）⇒ ⛔ 不许 front() 裸解引用。
    // 清单里用 `-` 表示"本份没有分量根"（⛔ 不写 0x00000000：那会被读成一个 EA）。
    const std::string first_root = part_roots[i].empty() ? "-" : "0x" + hexEa(part_roots[i].front());
    const std::string last_root  = part_roots[i].empty() ? "-" : "0x" + hexEa(part_roots[i].back());
    file << "part " << i << " " << names[i] << " " << shas[i] << " " << bytes[i] << " "
         << part_roots[i].size() << " " << first_root << " " << last_root << "\n";
}
```

配套（同批，否则下一步红得莫名其妙）：

1. `lift_gen.cpp:3845-3910` `verifyAotSplit`：**只**在 `want_fns == 0` 时接受 `-`；`want_fns != 0`
   且字段是 `-` ⇒ fail（防"清单被手改"）。其余六项判据**一个字不动**。
2. 汇总行加一个一次性读数 `empty-parts=N`（`lift_gen.cpp:5300` 的 printf；⛔ 不是周期性输出）。
3. manifest 头注加一行说明 `-` 的语义。

**为什么不是另外三种处置**：

- **跳过空桶、少发几份** ⇒ `verify-split` 判据 4 是 `parts.size() == --split`（`lift_gen.cpp:3855`），
  少发就是红；而且 CMake 的 `LIFT_AOT_OBJS` 固定 split 个 `.obj`。
- **补一个哑 root** ⇒ 清单里出现一个不存在的 EA，`functions` 与 `define` 计数对不上（判据 6），
  且把"假根"写进产物面，属于造假读数。
- **直接报错退出** ⇒ 全闭包在 split=8 下**永远生成不出来**，里程碑连"跑一次看看"都做不到；
  而空桶对产物是**语义中立**的（空份只有 prologue 里的 `declare`）。

**B. 让 split=8 真正可用（不是本次崩溃的最小修法，但语义里程碑之后必须做）**

同一条钉法（:11937）是**为 support chunk 服务的**：`%GuestRet` / `%LiftEntry` / `%g_*_in|_out` 类型、
`@lookup_entry`、`@lift_enter`、`@lift_call_guest_sync`、`@lift_proto_callback_pump`、每个 shim 槽的
`@shim_*` 薄壳，全部由 `emitProtoSupport()`（`lift_gen_emit.cpp:9738`，`emit_proto_support_` 只发一次）
发在"第一个被选中的 chunk"所在的份里。散开选中分量必须同时补：

1. 每个含选中分量的份都发 **类型定义**（`%GuestRet` / `%LiftEntry` / 该份用到的 `%g_*_in|_out`）；
   LLVM 里命名类型**可以**在每个 module 各定义一份 ⇒ 不冲突。
2. 只有**一个**份（例如 EA 最小的选中根所在份）发 `@lookup_entry` / `@lift_enter` /
   `@lift_call_guest_sync` / callback 泵 / 薄壳的 **define**；其它份对这些符号发 `declare`
   （`emitModuleSplit` 里已经有一段"扫 body 里的 `@lift_cc_*` 补 declare"的机制
   （`lift_gen_emit.cpp:11970-11988`），把它扩成 `@g_*_s` / `@g_*` / `@lift_*` 即可）。
3. D→D 直呼 `@g_<T>_s` 的**跨份**调用点要声明；`%g_<T>_out @g_<T>_s(ptr,ptr,i32,%g_<T>_in)` 必须逐字一致。

做完 B 之后仍需裁决 **20 MB 上界**：本机 OFF 档 `max-bytes` 已经 19.38 MB；ON 形状更大。
⇒ 要么 `-DLIFT_AOT_SPLIT=10..12`，要么把 §3.1 的 20 MB 判据重新裁决（⛔ 不许"顺手放宽"）。

### Q1.4 守卫怎么红（候选用例 + 变异点 + 它**不**配 mutation 条目的理由）

**候选 CTest 名**：`lift-aot-split-empty-part`（顶层无条件 `add_test` ⇒ pure 档；缺 AGE.EXE/clang ⇒
在用例体内 `SKIP(77)`，与 `lift-ir-gen-*` 同一套处置）。

**输入（⛔ 不用"合成闭包必须 8 份都非空"那条判据 —— 它与 :11937 的钉法矛盾）**：

- `--exe corpus/assets/age/AGE.EXE__dumped.sectfix.EXE`
- `--roots tests/ir/roots_golden.txt` 风格的小 roots 文件（≥10 行）+ `--no-close-*`（把分量数钉成 10）
- `--proto-dabi-file <同一份>`（10 个全选中）+ `--split 8 --out-dir <tmp>`
- 判据：**生成器 exit 0**、8 个 `part*.ll` 都在、manifest 有 8 行 `part`、`--verify-split --split 8` OK。

本机今天会红（崩在 `front()`）⇒ 这就是它的"红"。

**变异点**（用来证明它会红，一次就够）：把 Q1.3 A 的 `part_roots[i].empty() ? "-" : ...` 改回
`part_roots[i].front()` ⇒ 该用例退出码 = 0xC0000005（bash 里 139）⇒ 红。

**但按 §5.3/§16，⛔ 不要给这条加 mutation 条目**：空指针是**响亮**崩溃（不是静默错误），
不满足"删掉它会静默通过"那一问。它是**回归绳**，不是静默守卫。

**若一定要"语义相同"的判据**（这条才配叫判据，且能覆盖 B）：

- 同一份输入分别 `--split 1 --out A.ll` 与 `--split 8 --out-dir D`；
- 断言：两边 `define` 的**名字集合与每段函数文本逐字相同**（去掉 prologue 后按 `define` 切块比较）；
- 红 = 分片改变了产物语义。今天**不可能**绿（A 之前崩；A 之后并集相同但 part0..7 里多 7 份 prologue
  ⇒ 比较必须按 `define` 切块，⛔ 不是整份文本 diff）。

---

## Q2 跑全闭包需要什么

### Q2.1 生成：split=8 vs split=1 的取舍（**结论：语义里程碑用 split=1**）

| | split=8（默认形状） | split=1（单文件） |
|---|---|---|
| 今天能否生成 | **不能**：`part_roots[i].front()` 崩（Q1） | **能**（第 8 轮：同一份输入 `--out` 成功） |
| 修完 A 之后 | 能生成，但 part00 ≈ 35 MB+ ⇒ **`verify-split` 判据 3 红**（20 MB） | 无 manifest、无 20 MB 判据（`lift_gen.cpp:3820-3841` 单份分支） |
| 修完 A+B 之后 | 能，但要重新裁决 20 MB / `SPLIT≥10` | 不需要 |
| 并行收益 | **今天 ≈ 0**（D 体全在 part00；OFF 档才有 5.6× 的读数） | 0 |
| 已知读数 | OFF 形状 8 份 16.1–19.4 MB（本机；part00 17.4 / part05 16.1 / part07 19.38） | win32 278 s / 188 MB `.ll` / dll 19,819,008 B（第 10 轮） |

**`--proto-dabi-file` 可以直接喂 `aot/closure.txt`**：文法 = `#` 起注释、逗号/空白分隔、一行一个
（`lift_gen.cpp:4296-4340`）⇒ **不需要**额外裁剪成"纯 EA 列表"；父级的
`.tmp/v13-onmac/roots/prefix-3376.txt` 是同一份的 37 KB 形态（第 8 轮读数 ≈37 KB 对上）。

### Q2.2 编译：时间量级（引用并标平台）

- **win32 / RelWithDebInfo / split=1 / 全闭包**：`build_exit=0`、**278 s**、`amayui-core.dll` 19,819,008 B
  （OFF 17,776,640 ⇒ +2,042,368 / +11.5%）—— `docs/…design.md` §12 第 10 轮。⛔ 本机（mac arm64）**没有**读数。
- **win32 / 默认形状 split8 + `-c -O2 -flto`**：clang 段 **120.7 s → 21.6 s**（AGENTS §12.8 第 3 条）。
  ★ 这个 5.6× 是**OFF 形状（8 份都真有货）**上的读数；全闭包 ON 形状下 **part00 吃掉绝大部分**
  ⇒ ⛔ 不能把这个倍数搬到全闭包上。
- split=1 的代价里还有 **LTO 链接**（单 `.obj` 很大，`lift_abi.cpp` 恒编 bitcode）；本机未量。

⇒ 语义里程碑**只需要"能编过"**；时间/体积读数照记，但不进判据。

### Q2.3 运行：三态 oracle（父级 `iterate.sh` 已把它写死）

`.tmp/v13-onmac/iterate.sh:148-180` 的三态（与设计 §12 第 13 轮同一份；`verdict` 的几条捷径在 `:277/:351/:360/:371`）：

- **绿** = `exit 0` + `stop      : stopped @ eip=00498AE4（正常结局）` + `frames == --max-frames(240)`；
- **错** = 停在**别的** EA（含 `unimplemented` / `resource-exhausted`）/ 跑成 `time-limit`；
- **崩** = `exit 3`（guest fault）/ 4 / 6、或 `decode-error` / `unhandled-exception` / `noncontinuable-exception`。

配套读数（同脚本 `extract_fields`）：`table misses`、`region arena in_use/peak/surfaces`、
`insns`、`proto-dabi: dispatches=…`（`LIFT_PROTO_DABI_STATS=1`）。
指纹口径按 `AGENTS.md §12.6`：`exit` / `stop @ EA` / arena 三元组 / `table misses` **逐位**；
`insns` 有 ~0.2% 抖动 ⛔ 不作判据。

### Q2.4 配置上的四个坑（**每个都能让"全闭包"假红/假绿**）

1. **`LIFT_AOT_PROTO_DABI_SKIP` 必须是 ON**。证据是代码而不是经验：`specialized=/skipped=` 那一行
   只在 `--proto-dabi-skip-unsupported` 时打（`lift_gen_emit.cpp:11843-11851`）；
   而 CTX §2 的"收尾状态 `SKIP=OFF`"是**产品默认档（两个 DABI 都空）**，不是 ON 档。
   `SKIP=OFF` + 3,376 根 ⇒ 第一个 x87 根就 `fail()` 整趟
   （`lift_gen_emit.cpp:10795` 的 `"…is out of scope (needs full P2) [x87 @ insn 0x…]"`）。
2. **切 split 要清 `out/aot/lift_aot.split.txt`**：`--verify-split --split 1` 会因"清单还在"
   直接红（`lift_gen.cpp:3824-3827`：`stale manifest / two shapes mixed in one tree`）。
   CMake 不会替你删它（`LIFT_AOT_GEN_OUTS` 变了，旧文件只是没人再生成）。
3. **别顺手改这 5 个 shape 选项**（本机 `out/CMakeCache.txt` 现值，非出厂缺省）：
   `LIFT_AOT_RESUME_TAIL=ON` / `LIFT_AOT_EDGE_TAIL=ON` / `LIFT_AOT_HOST_CALL_NONSTRUCT=ON` /
   `LIFT_AOT_GPR_SSA=ON` / `LIFT_AOT_GPR_SSA_JOIN=ON`（+ `DEVIRT_JMPTAB=ON` / `CLOCK_DIRECT=ON` /
   `SHIM_DIRECT=ON` / `NOTE_WRITE=OFF` / `HOST_DEPTH_GUARD=OFF`）。
   26/28/50/64/105 的绿是在这套 cache 下取的；换掉它们，红就不可归因。
4. **`iterate.sh` 自带一条"陈旧产物"闸**（`:330-338` 算 `stale_artifacts`，`:355-362` 直接给
   `verdict=stale-artifacts`）：它比的是**每份 `.ll` 的 mtime ≥ 根集文件 mtime**。换根集 / 切形状
   之后如果 ninja 没重跑生成（cache 没变 ⇒ 它认为 `.ll` 还是新的）⇒ 你跑的是**旧产物**。
   ⇒ 看到 `verdict=stale-artifacts` 先 `rm -f out/aot/lift_aot*.ll` 再重建，⛔ 不要当成语义红。
   同理：任何"手工还原文件"的操作都会保留旧 mtime（CTX §6 第 2 条）⇒ 还原后 `touch`。

### Q2.5 已知失败形态在 S0–S5 之后是否还会存在（**只做静态推理，明确标注是推断**）

| 形态（历史） | 机制（第 16/17 轮已定） | S0–S5 之后 | 判定 |
|---|---|---|---|
| `decode-error @ <垃圾 EA>`（每次不同） | `pd_cont_ok` 缺 eip ⇒ 宿主重跑已 `retn` 的函数 ⇒ 弹出 `__security_cookie ^ ebp` | 两处 eip 推进（`f802baeb`）+ **`pd_cont_*` 整族已删**（`rg 'pd_cont_' apps/emulator-lift/src` = **0 命中**）⇒ 那条轨迹**结构上不存在了** | **推断：该形态应已消失**（⛔ 未实跑） |
| `fault ea 0x00000054` / 全 GPR=0 / `esp=0012FFFC` | 1,864 个 D 体里至少一个 live-out / D→D payload / commit 写错 ⇒ 现场被清零 | 与 S0–S5 动的面**部分重叠**（D→D payload 没动；HANDOFF 的 9 槽来源改成了"分支点当刻缓存"）⇒ **不能排除** | **推断：仍可能存在**（这是全闭包最可能的红） |
| `0x08800000` WRITE fault（105 根，第 17 轮） | ⑤ 的 64 步循环在**错帧**里跑组件跳（写出坏地址） | 循环 + 64 上界 + `@lift_shim_post` 整套已删（`rg 'lift_shim_post\|pd_cont_\|sp_over' src` = **0**）⇒ 触发它的路径没了 | **推断：该形态应已消失**；且 105 已由父级复跑为绿（**读数**） |
| `decode-error`（**新的**来源） | 前置 D：`call %reg` / `call [mem]` 的动态目标在运行期才知道 ⇒ HANDOFF `{0x40000000, target}` | 那个 target 是否可派发**只能运行期判**（生成期 `fail()` 只覆盖静态 resume） | **推断：全闭包仍有这一类"响亮停"**；它不是崩，而是"停在一个表里没有的 EA" ⇒ 要按覆盖缺口处理 |

---

## Q3 未收口的老形状发射点

命令（本机实跑，`948ad38e`）：

```bash
cd apps/emulator-lift
rg -n 'add\("ret i32 ' src/gen/lift_gen_emit.cpp          # 23 处（含注释/夹具）
rg -n 'tail call i32 @lift_dyn' src/gen/lift_gen_emit.cpp # 2 处
rg -n '@lift_cc_' src/gen/lift_gen_emit.cpp               # 13 处（多数是注释）
rg -n 'if \(dabi_\)|if \(dabi_closure_\)' src/gen/lift_gen_emit.cpp   # 27 处判据
rg -n 'lift_shim_post|pd_cont_|sp_over' src                    # 0 命中（对照物已删干净）
rg -n 'plain' src/gen                                          # 1 命中，且只是 usage 文案
```

⇒ **S0 的 `emitProtoHandoff(plain=true)` 这个形参今天已不存在**（`rg plain` 只剩 usage 里的
"plain thunk"）；`pd_cont_*` / ⑤ / 64 / `@lift_shim_post` **一个引用都没有**。

| # | 发射点（`文件:行` + 符号） | 老形状 | `dabi_` 下挡/改道？ | 判据（行号） |
|---|---|---|---|---|
| 1 | `lift_gen_emit.cpp:5117` `FnEmit::emitTailCallTo` | `tail call i32 @lift_cc_*(%cpu…)` + `ret i32 %r` | **已改道**（→ `emitProtoHandoff`） | `:5124 if (dabi_)` |
| 2a | `:5893` `emitTerminator` `Op::Jmp` · 计算跳转 | `@lift_dyn` 尾调用 / `ret i32 <reg>` | **已挡（生成期 fail）** | `:5896 if (dabi_ && op.kind != Imm)` + `:5899 fail("computed jump…")` |
| 2b | `:5966/:5985` `Op::Jmp` · 钩子点 / 不可结构化目标 | `flushRegs + ret i32 <EA>` | **已改道**（→ HANDOFF） | `:5966 / :5985 if (dabi_)` |
| 3 | `:4976` `FnEmit::emitEdge` · 非本地边 | `ret i32 <EA>` / 尾调用 | **已改道**（HANDOFF） | `:4983 dabi_closure_ && !localBlockEdge` + `:4996 if (dabi_)` |
| 4 | `:5620` `FnEmit::emitCall` | `i32 @lift_dyn` / `@lift_shim_import|reg(%cpu…)` / 宿主 `call i32 @lift_cc_*` / `ret i32 <EA>` | **已改道**（→ `emitProtoCall`，穷举清单 + 末尾 fail） | `:5624 if (dabi_)` |
| 5 | `:5054` `FnEmit::emitCallReturnCheck` | `ret i32 %r` / `ret i32 resume` / 尾调用 | **不可达**（唯一调用者是 `emitCall` 的老路，`:5734/:5749/:5776`） | 靠 #4 的 `:5624` |
| 6 | `:5864` `FnEmit::emitRet` | `ret i32 <弹出的 EA>` | **已改道**（`dabiCommitAndReturn`） | `:5878 if (dabi_)` |
| 7 | `:6655` `FnEmit::emitStop` | `@lift_stop(%cpu)` + `ret i32 kLiftHalt` | **已改道**（`emitProtoStop`） | `:6656 if (dabi_closure_)`（⛔ 注意是 `dabi_closure_`：单根 P2a 模式下 stop 仍走老路，但单根模式只收 `ret` 收尾的根） |
| 8 | `:10870-10940` `FnEmit::run()` 函数尾 | `bb_exit_<EA>: ret i32 <EA>` / `@lift_stop(%cpu)+ret i32` | **不可达**（`if (dabi_) { …; return body_; }`） | `:10871`（另有硬断言：`:10877` exit 块缺 branch-site 快照 ⇒ fail） |
| 9 | `:4933-4972` `emitIntrinsicMemcpyEntry` | `ret i32 resume` | **不可达**（intrinsic root 被拒） | `:2321` `"intrinsic root is out of scope"` + `:10757` |
| 10 | `:7905` SSE 对齐停机 | `@lift_stop(%cpu)` + `ret i32 kLiftHalt` | **不可达**（SSE 整类被拒） | `:10677` `if (in.op == Op::Sse) return "SSE";` |
| **11** | `:4385` `FnEmit::storeMemAt` | **`@lift_note_write(ptr %cpu, …)`** | ⛔ **没有 `dabi_` 判据**（唯一一条会真发老形状的点） | 只在 `LIFT_AOT_NOTE_WRITE=ON` 时发（缺省 OFF；本机 cache = OFF）⇒ 打开它 + D-ABI ⇒ `%cpu` 未定义 ⇒ **clang 红**（响亮，但不点名） |
| **12** | `:4265/:4290` `readRegValue`/`writeRegValue` 的 `RegClass::Seg` 分支 | `%cpu + kSeg` GEP | 只在**分类器**里挡（`:2334`，`dabiUnsupportedReason`），`run()` 的硬检查**没有这一条**（`:10770-10800` 只有 block 判据 + `protoDabiNeedsCpuReason`） | `SKIP=ON` ⇒ 被跳过 ✅；`SKIP=OFF` ⇒ clang `use of undefined value '%cpu'`（**判据不同源**，建议补进 run()） |
| 13 | `:6010` `flushTick` | `@lift_tick(%cpu)` | **已改道**（`@lift_tick_host(ptr %host)`） | `:6012 if (dabi_)` |
| 14 | `:11970-11988` `emitModuleSplit` | `declare i32 @lift_cc_*`（跨份声明） | 只服务 **U 体**（D 体不引用 `lift_cc_*`：D→D 用 `@g_*_s`） | 分片正确性所必需，⛔ 不是遗留 |

**判据结论**：`dabi_` 下**可能真发出老形状**的只有 **#11**（需 `NOTE_WRITE=ON`）；
**#12** 是"判据不同源"（不是发射点问题，是 skip 关掉时错误信息降级为 clang 报错）。
其余 12 处**都已挡/改道**，且每一处都能指到具体行号的 `if (dabi_)` / `fail()`。

---

## Q4 里程碑切分

前提纪律（不来自本文）：`AGENTS.md §18` 不把全量测试当门禁；每一步只跑它自己的判据。
⛔ 不关 D-ABI、⛔ 不缩根集当结论（这两条在每一步里都写成"补清单/补发射器/补覆盖"）。

### M0 · 基线（不改任何东西）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
git status --porcelain            # ⚠ 本机今天 = 2 个未跟踪需求单（见摘要 7）
git rev-parse --short HEAD        # 记下基线（本文件写的是 948ad38e）
shasum -a 256 apps/emulator-lift/out/aot/lift_aot.part*.ll > .tmp/v13-full/off-sha-before.txt   # OFF 形状快照（mac；win32 用 sha256sum）
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-105.txt --label m0-105
```

**判据（一条）**：`m0-105-result.txt` 里 `oracle3=green`（`run_exit=0` / `stop_ea=00498AE4` / `frames=240`）。
**红了看什么**：先看 `m0-105.build.log` 的 `proto-dabi: specialized=/skipped=` 与 cache（`iterate.sh:153` 的 `cmake_args`）。
这一步只为把"这台机器上的基线"钉住，避免后面把环境漂移当回归。

### M1 · 生成（split=1，全闭包）——**最可能先红**

```bash
cd apps/emulator-lift
mkdir -p /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split1
./out/emulator-lift-gen \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE --roots aot/closure.txt --closure-gate \
  --split 1 --out /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split1/lift_aot.ll \
  --pin  /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split1/lift_pin.h \
  --table /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split1/lift_table.inc \
  --ir-target-cpu apple-m1 \
  --ir-target-features '+aes,+altnzcv,+bti,+ccdp,+ccidx,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8.5a,+v8a,+zcm,+zcz' \
  --intrinsics aot/intrinsics.txt \
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct \
  --devirt-jmptab --proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported
```

★ 这一步**不 configure**（用 `out/` 里现成的 `emulator-lift-gen`），产物**全写 `.tmp`** ⇒ 不碰 `out/`
的 cache、不改任何 tracked 文件。这是最便宜、最隔离的一步。

**判据**：生成器 `exit 0` + stderr 打出 `proto-dabi: specialized=S skipped=K of 3376`（`S+K==3376`）
+ `.ll` 落盘（记下字节数，供 M2 复核）。
**红了看什么（按文案分派，⛔ 不要盲改）**：

| fail 文案（`lift_gen_emit.cpp`） | 含义 | 正确动作 |
|---|---|---|
| `proto-dabi v13 S5: call site 0x… matches no migrated shape` `:5502` | 某个调用点既不是 D→D / 薄壳 / 静态 HANDOFF / 动态 HANDOFF | 逐站点**入清单**（`shim_shell_slots` / `import_call_sites`），⛔ 不发明"任何间接调用都放行" |
| `… guest-call resume 0x… is not a dispatchable entry` `:5425/:5473` | `call` 的 resume 不在任何分量里 ⇒ 宿主接不住 | **补覆盖**（把该 EA 变成分量入口 / 补 closure 根），⛔ 不是缩根集 |
| `… D-D site in bb_… touches canonical before the call` `:5249` | D→D 站点前碰了 canonical（发射器 bug） | 看该块的 `store`/`gep` 行，修发射器 |
| `… is out of scope (needs full P2) [x87 @ insn 0x…]` `:10795` | `SKIP=OFF` 或分类器漏了 | 确认 `SKIP=ON`；若确要切这个根 ⇒ 那是另一次 ABI 修订（⛔ 不是本轮） |
| `--split 8` 下 `front()` 崩 | 就是 Q1（⛔ split=1 不会走到） | 见 §Q1 |

### M2 · 编译（**一次性的脚本改动 + 一条命令**）

父级的 `.tmp/v13-onmac/iterate.sh` 写死 `-DLIFT_AOT_SPLIT=8`（`:148/:150`），而它没有 `--split` ⇒
要跑 split=1 必须先给它加一个参数（**`.tmp` 里的草稿脚本，不是产品树**）：

```bash
# 一次性：--split N 的 case 分支 + 148/150 行用 "$split" 代替 8
rm -f apps/emulator-lift/out/aot/lift_aot.split.txt   # ★ 切形状必须清（verify-split 的 stale manifest 判据）
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt --label m2-full --split 1
```

**判据**：`m2-full-result.txt` 的 `build_exit=0`（+ 记录 `build_seconds` / `.ll` 字节 / 产物大小）。
**红了看什么**：clang 的**第一条**错误 + 它指的 `.ll` 行 + 所属 `@g_<EA>_s`（函数名里就有 EA）
+ `.build.log` 末尾的 `invalid …`。历史三次都红在这一步（label 丢、`%st` GEP 不支配、类型不匹配），
所以 ⛔ 不要因为"IR 看着对"就跳过真 clang。

### M3 · 跑（三态 oracle）——语义里程碑的终点

```bash
LIFT_PROTO_DABI_STATS=1 bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt --label m3-full --split 1 --stats
```

**判据**：`oracle3=green`（`run_exit=0` / `stopped @ eip=00498AE4` / `frames=240`）
**且** arena 三元组 `108595152/108595152/21` + `table_misses=0`（与 105 根逐位相同）。
**红了看什么**：`<label>-result.txt` 里的 `stop_line` / `frames` / `arena_*` / `proto_dabi_stats`，
加上 stdout 的 `fault` 行（`fault ea` / `eip` / 最后一块 / GPR 全零与否 / `esp`）。
⚠ **不要按 EA 前缀二分**：第 11 轮的读数已经钉死"非单调"（211 崩 / 422 不崩 / 844 停在 `0x4947CA`）。

### M4 · 归因（只在 M3 红时做）：按**形状类**分层，不按 EA 前缀

用生成期的 `skipped` 逐根原因 + `LIFT_PROTO_DABI_TRACE=1` 的 `[step]` 把 D 体分成 4 层，逐层加：

1. 只含 `ret/jmp/jcc/本地边` 的根（最小 D 体，≈第 11 轮的 15–17 个绿集）；
2. +D→D（`@g_*_s` 直呼）层；
3. +薄壳层（`@shim_*` / `%ShimOut`）与四类 HANDOFF（S0 resume / 前置 A/B/C/D）；
4. +同步回调层（`@lift_call_guest_sync`，需要 SAVE10 具名路由才会触发）。

**判据**：每层一条三态 oracle。**红了看什么**：层与层之间"新加进来的根集"里第一个与 OFF 不一致的
`@g_<EA>_s`（用 `LIFT_PROTO_DABI_TRACE=1` 的 `[step]` 对齐 eip / 9 槽）。
⚠ `LIFT_DISPATCH_TRACE` 的跨进程轨迹差分**已判死**（第 12 轮：同一二进制两次跑都不可比），⛔ 不要重做。

### M5 · 具名 route（只在 M3 绿后）

`iterate.sh` 的 `run_cmd`（`:390`）没有 `--plugin` 直通 ⇒ 这一步**手工跑**（照抄同一组 flag）：

```bash
cd apps/emulator-lift
APPDATA=$(mktemp -d /tmp/v13full-save10.XXXXXX)   # ★ 私有 appdata，⛔ 不碰真存档
LIFT_PROTO_DABI_STATS=1 ./out/amayui-cli --game-dir ../../links/install --appdata "$APPDATA" \
  --present headless --skip-logo --audio off --time-limit 120 --log-level info \
  --profile --plugin scripts/plugins/routes/scenario-save10-field.ts
```

**判据**：`exit 0` + `stop @ 00498AE4`（`plugin-exit`）+ arena 三元组**与 105 根相同** + `misses=0`。
⛔ 不做 A/B（SAVE10 结尾 8 s `t.delay`，只能当指纹，`AGENTS.md §12.8`）；
⛔ 不把这段的墙钟/指令数当判据。

### M6 · split=8 形状（独立交付，⛔ 不是语义里程碑的一部分）

做完 Q1.3 A（崩溃）+ B（散开选中分量 + declare）+ 20 MB 裁决之后：

```bash
rm -f apps/emulator-lift/out/aot/lift_aot.ll            # 切到 split>1（split=1 分支要求清单不存在、反之亦然）
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt --label m6-split --split 10
ctest --test-dir apps/emulator-lift/out -R 'lift-aot-split-manifest|lift-aot-ir-target-attrs' --output-on-failure
```

**判据**：生成器 exit 0 + `--verify-split` OK（`max-part ≤ 20 MB`）+ `--verify-ir-target` OK
+ 三态 oracle 与 M3 逐位相同（**这一条才是"分片语义相同"的判据**）。
⚠ `SPLIT` 取 8 还是 10..12 取决于 20 MB 上界的裁决（见 §Q1.3 B）；⛔ 不要为了让 `verify-split` 绿去改
`kMaxPartBytes` 而不留裁决记录。

**收尾（每次实验后都要做）**：`bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore`
（脚本给 `verdict=off-restored`）⇒ `out/` 回到**产品默认档**（cache 里两个 DABI 都空 + SPLIT=8），
再把 `out/aot/lift_aot.part*.ll` 的 sha 与 M0 的 `off-sha-before.txt` 逐行比。
⚠ win32 的 **OFF 12/12 SHA** 判据在本机**不可复现**（参考快照在 `.tmp/radical-aot/p2a/offgen2`，
本机没有 `.tmp/radical-aot`）⇒ 本机恢复 OFF 档的判据按父级脚本 `:267` 的口径：
`grep '^LIFT_AOT_PROTO_DABI' out/CMakeCache.txt` 两个都为空 + 重建成功；要更硬的证据就在 M0 里
存一份 `out/aot/*.ll` 的 sha 快照（mac `shasum -a 256` / win32 `sha256sum`），M6 之后逐行比。

**哪一步最可能先红**：M1（生成期 `fail()` 点名一个 call site / resume EA）> M3（集合级语义）> M2（IR 非法）。
理由：S0–S5 之后**调用点是穷举清单**（末尾 `fail()` 而不是回退旧路），而 105 根只覆盖到清单的一小段；
3,376 根里新出现的站点没有任何"已迁移形状"可退 ⇒ 先撞它。M3 的失败则是第 8/11 轮反复见过的
"多个 D 体各写错一点"的集合级问题，形态上和 M1 完全不同（M1 点名单个 EA，M3 是"跑到某处停/崩"）。

---

## 命令与读数附录

### A. 本机读数（`948ad38e`，macOS arm64，2026-12-14，只读）

| 读数 | 命令 | 值 |
|---|---|---|
| 工作树 | `git status --porcelain` | 2 个未跟踪：`data/requirements/01M9SCS6F840CD2XEV3MS02BGG.md`、`01M9SCS8AKZ550C33N1R0FNG90.md` |
| closure 根数 | `grep -vc '^#' aot/closure.txt` | **3376** |
| 前缀锚（第 26 / 50 / 105 个 EA 行） | `awk '!/^#/ && NF {n++; if(n==26||n==50||n==105) print n": "$1}' aot/closure.txt` | `26: 0x004034C0` · `50: 0x00405730` · `105: 0x0040CAD0` |
| OFF split=8 清单 | `cat apps/emulator-lift/out/aot/lift_aot.split.txt` | 8 份全非空；`functions=10510 bytes=139706552 max-bytes=19377976`；part00 17.4 MB / part07 19.38 MB |
| 当前 cache（DABI） | `rg 'LIFT_AOT_PROTO_DABI' apps/emulator-lift/out/CMakeCache.txt` | `PROTO_DABI:STRING=` / `_FILE:FILEPATH=` 空 / `_SKIP:BOOL=OFF` / `SPLIT:STRING=8` |
| 当前 cache（shape） | 同上（见 §Q2.4 第 3 条） | `RESUME_TAIL=ON EDGE_TAIL=ON HOST_CALL_NONSTRUCT=ON GPR_SSA=ON GPR_SSA_JOIN=ON DEVIRT_JMPTAB=ON NOTE_WRITE=OFF HOST_DEPTH_GUARD=OFF` |
| 老形状清点 | `rg -c 'add\("ret i32 ' src/gen/lift_gen_emit.cpp` | 23 处（含注释/夹具；见 §Q3 表逐条判据） |
| 对照物清点 | `rg -n 'lift_shim_post|pd_cont_|sp_over' apps/emulator-lift/src` | **0 命中** |
| `plain` 形参 | `rg -n 'plain' apps/emulator-lift/src/gen` | 1 命中 = usage 的 "plain thunk" ⇒ 形参已不存在 |
| 空桶守卫 | `rg -n 'part_roots\[i\]\.empty' src/gen/lift_gen.cpp` | **0 命中** |
| 20 MB 上界 | `rg -n 'kMaxPartBytes' src/gen/lift_gen.cpp` | `:3860 = 20971520`；判定 `:3893-3895` |
| 钉桶规则 | `rg -n 'buckets\[0\]' src/gen/lift_gen_emit.cpp` | `:11937`（`--proto-dabi` 选中的全进 part0） |
| 父级脚本 | `ls -lt .tmp \| head` | `.tmp/v13-onmac/iterate.sh`（12:29）+ `roots/prefix-3376.txt`（37 KB） |

### B. 全闭包的生成命令模板（从 `out/build.ninja:9236` 的**现行**命令改写；只写 `.tmp`）

```bash
cd apps/emulator-lift
mkdir -p /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split8
./out/emulator-lift-gen \
  --exe ../../corpus/assets/age/AGE.EXE__dumped.sectfix.EXE \
  --roots aot/closure.txt --closure-gate \
  --split 8 --split-prefix lift_aot \
  --out-dir /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split8 \
  --ir-target-cpu apple-m1 \
  --ir-target-features '+aes,+altnzcv,+bti,+ccdp,+ccidx,+complxnum,+crc,+dit,+dotprod,+flagm,+fp-armv8,+fp16fml,+fptoint,+fullfp16,+jsconv,+lse,+neon,+pauth,+perfmon,+predres,+ras,+rcpc,+rdm,+sb,+sha2,+sha3,+specrestrict,+ssbs,+v8.1a,+v8.2a,+v8.3a,+v8.4a,+v8.5a,+v8a,+zcm,+zcz' \
  --intrinsics aot/intrinsics.txt \
  --pin  /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split8/lift_pin.h \
  --table /Users/nekosu/Documents/Projects/amayui-re/.tmp/v13-full/split8/lift_table.inc \
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail --host-call-nonstruct \
  --devirt-jmptab \
  --proto-dabi-file aot/closure.txt --proto-dabi-skip-unsupported
```

★ 把 `--split 8 --out-dir <dir>` 换成 `--split 1 --out <file.ll>` 就是 §Q4 M1 的命令（两处只差这一行）。
⚠ 只**执行** `out/emulator-lift-gen`（不改 `out/` 任何文件；所有产物写 `.tmp/v13-full/split8/`）。
⚠ 若父级构建正在重链这个二进制，等它结束再跑。

### C. Q1 崩溃复现的三条指纹（一次复跑就能分辨"是不是 front()"）

1. 进程退出码 = **0xC0000005（bash 里 139）**，且 stderr/崩溃行里 fault 地址 = **0**（不是 `0xFFFFFFFC`）；
2. `.tmp/v13-full/split8/lift_aot.part00..07.ll` **8 个都在**（崩溃发生在写完 parts、写 manifest 的循环里）；
3. `.tmp/v13-full/split8/lift_aot.split.txt` **存在但只有 3 行头**（`ofstream` 已 truncate 打开），
   或只有前 k 行 `part …`（k = 第一个空桶的下标）。
   —— 这同时给出空桶的**具体下标**（第 k 行之后没有 part 行）。

### D. 每条结论的出处索引

| 结论 | 出处 |
|---|---|
| `front()` 唯一候选 | `apps/emulator-lift/src/gen/lift_gen.cpp:5283-5293`（`front/back` @`:5290`）；`rg` 读数见 A |
| 空桶的结构条件 | `src/gen/lift_gen_emit.cpp:11902-11950`（`:11929` target、`:11937` 钉 part0） |
| 20 MB 必红 | `src/gen/lift_gen.cpp:3860/3893` + A 的 `max-bytes=19377976` |
| 5 个老形状发射点 | `docs/03-emulator/aot-function-abi-design.md` §12 第 9 轮表；本文件 §Q3 逐行号 |
| ON 档必须 `SKIP=ON` | `src/gen/lift_gen_emit.cpp:11843-11851`（只有 skip 才打覆盖行）+ `:10795`（硬 fail 文案） |
| 三态 oracle | `.tmp/v13-onmac/iterate.sh:148-180`；`docs/…design.md` §12 第 13 轮 |
| 非单调 / 不要前缀二分 | `docs/…design.md` §12 第 11 轮读数表 |
| win32 278 s / 188 MB | `docs/…design.md` §12 第 10 轮（⛔ 不是本机读数） |
| win32 clang 120.7→21.6 s | `AGENTS.md` §12.8 第 3 条（OFF 形状） |
| 语义指纹口径 | `AGENTS.md` §12.6；`CTX.md` §5 |
| 守卫门槛（不加 mutation） | `AGENTS.md` §5.3 / §10 三问 / §16 |
| 已存在的 Q1 bug 单 | `data/requirements/01M9SCS8AKZ550C33N1R0FNG90.md`（未跟踪；其"8 份都非空"候选措辞建议改成 §Q1.4 的两条判据） |

### E. 与其它只读结论冲突时的报事实点（留给父级裁决）

1. **「8 份都非空」不可能同时成立**（只要 `:11937` 的钉法还在）。它要么作为"B 做完之后"的判据，
   要么改成"exit 0 + manifest 自洽 + define 集合与单文件相同"。
2. **CTX §2「`SKIP=OFF`」不能用来复现 ON 档**（产品默认档 ≠ ON 实验档）；见 §Q2.4 第 1 条。
3. **CTX §4.3 说"`0x08800000` 的写故障在 S0–S5a 之间消失"**：本审计**没有**独立读数，
   只能确认触发它的机制（⑤ / `@lift_shim_post` / `pd_cont_*`）在源码里 **0 引用** ⇒ 记为"父级读数 + 结构推断"。
