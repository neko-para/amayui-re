# M4 · 派发环挂到 guest fault + 全闭包 M3 重跑

- 日期：2026-12-14（Asia/Shanghai）
- 仓库：`main` @ `9af0ff6a`（A 段提交 **`111bd0ba`** `feat(lift): 把派发环挂到 guest fault 报告（SIGSEGV 上下文只读快照）`）
- 构建树：`apps/emulator-lift/out`（唯一）
  - A 回归时 = dev 档（`LIFT_INSTRUMENT=ON` / `LIFT_DEV_CONTROL=ON` / `LIFT_WATCH_BUILD=ON`，`LIFT_AOT_PROTO_DABI*` 空 = OFF 产品形状）
  - B 段临时 = ON（D-ABI 根集 `--split 1`）；收工已 `--restore-off` 回到 `SPLIT=8` + 两个 DABI cache 空
- 目标 EA 的块：`lift_cc_0045A540`；本次 fault 与上一轮**同一个现场**（why / fault ea / eip / block / 寄存器全同）

---

## A 改动

一条提交 `111bd0ba`，只含 5 个产品文件（⛔ 无需求树 / docs / data / corpus / `out-user/`）：

| 文件 | 符号 / 位置 | 做了什么 |
|---|---|---|
| `apps/emulator-lift/src/aot/lift_abi.h` | `lift::DispatchFaultDumpFn` · `liftDispatchFaultDump` · `liftDispatchFaultDumpCtx` | 新增 **guest fault 专用**接缝：`void(*)(void* ctx, void* cpu, uint32_t fault_ea, bool fault_ea_known)`，缺省 `nullptr`（与 `liftDynLookup` / `liftDispatchDump` 同一条"函数指针而不是跨 TU 依赖"的口径） |
| `apps/emulator-lift/src/aot/lift_abi.cpp` | 同名定义 | 接缝两个全局缺省 `nullptr` |
| `apps/emulator-lift/src/aot/aot_host.h` | `AotHost::DispatchSnapshot` · `captureDispatchSnapshot` · `writeDispatchRing` / `writeLastShim` / `writeLiftDynCounts` · `dumpDispatchContextOnFault` + thunk · `last_shim_module_` / `last_shim_name_` / `last_shim_stub_ea_` | 环的 **POD 快照**（32 项 `{ea, src}` 拷贝 + ring 游标 + 最后 shim 的 id/next/stub/名字指针 + `lift_dyn`/table 计数）；三个段落 writer 供 decode-error 与 fault **共用** |
| `apps/emulator-lift/src/aot/aot_run.cpp` | `AotHost::run`（安装/摘除）· shim 分支（`def_module` / `def_name` / `def_stub_ea`）· `captureDispatchSnapshot` · 三个 writer · `dumpDispatchContext`（改为先取快照）· `dumpDispatchContextOnFault` | `run()` 与 `liftDispatchDump` **同位置**安装/摘除新接缝（产品档也装）；shim 名字指针在 `lift_shim_id` **调用前**登记；decode-error 的环/shim/lift_dyn 三段改走共用 writer（输出逐字不变）；fault 追加段 = 头行 + 三段 + 一行说明 |
| `apps/emulator-lift/src/core/fault_state.cpp` | `aotFaultHook` | 在 `printGuestFaultSite` **之后**调用接缝 ⇒ `[dispatch]` 段追加在 guest fault 报告末尾（没有安装 ⇒ 一次判空，文本逐字不变） |

### 信号安全说明（guest fault 跑在 SIGSEGV 处理器里）

- **只读 POD**：fault 侧只碰 `DispatchSnapshot`（`std::array` 环拷贝 + 定长标量 + 两个 `const char*`）。
- **⛔ 不拿锁**：不在 fault 里调 `shims_.byId()`（那是 `recursive_mutex`）。最后一个 shim 的
  `module` / `name` 缓冲指针在**派发时**（执行循环里）登记；`defs_` 是 `std::deque` ⇒ 已有元素的
  `std::string` 缓冲运行期**不移动、不析构**（`addRuntime` 只 `push_back` 新元素 / 原地改 POD 字段）。
- **⛔ 不构造 `std::string`**：名字只用 `fprintf("%s")` 打原始 `const char*`。
- **⛔ 不分配 / 不加锁 / 无变长拼接**：只有固定格式 `fprintf` + `fflush`；计数来自
  `dispatchStats()` 返回的**本线程 POD 拷贝**（thread_local，已初始化）。
- **一次性**：`dispatch_dump_done_` latch 与 decode-error 现场共用；进程随即 `_Exit(3)`。
- **位置**：`aotFaultHook` 末尾（`printGuestFaultSite` 之后）。若另装了 `g_text_hook`（`--input-plan`
  摘要），那段既有 opt-in 文字仍在本段之后 —— 与本改动无关。

### 复用 / 不复制

- 环与 decode-error **是同一份环**（`dispatch_ring_`），fault 只是按值拷进快照，⛔ 没有第二份环。
- `派发环` / `最后一个 shim` / `lift_dyn` 三段的格式串只有一份（`writeDispatchRing` /
  `writeLastShim` / `writeLiftDynCounts`）；decode-error 的完整现场（表邻项 / engine 槽 / guest 栈）
  保留原样，fault 段**不重复**那些（要么要深现场，要么上面已经打过）。
- 没有新造 dump 实现；只是把已有 `dumpDispatchContext` 的三段抽成共用函数。

---

## A 回归读数

### 构建

```text
cmake --build out --target amayui-cli
[31/31] Linking CXX executable amayui-cli      → exit 0
```

### 点名的 5 条 CTest

```text
ctest --test-dir apps/emulator-lift/out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome)$' --output-on-failure
seh-boundary Passed · proto-dabi Passed · sync-call Passed · proto-rep-lifted Passed · lift-shim-outcome Passed
100% tests passed out of 5（0.07 s）
```

（最终源码重编后再跑一次，并顺带跑 `fault-report`：6/6 Passed（2.62 s）—— 该用例不装 AotHost 接缝，
fault 文本逐字不变。）

### 正常 boot-240（OFF / split=8 / RelWithDebInfo）—— 最终源码

```text
run_exit=0
stop      : stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）
frames    : 240
region    : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6665
table     : entries=35345 lookups=2227711 hits=2227711 misses=0
[dispatch] 出现次数 = 0        ← 正常 boot 默认不打印任何 [dispatch]
```

对照基线（任务书）：`stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `misses=0`
—— **逐项一致**。（`table lookups` / `insns` 不作指纹，按 §12.6。）

---

## B 新的 fault 块（全文）

来源：`.tmp/v13-onmac/m3b-full.log`（160 行），`run_exit=3`，`oracle=crash`，`verdict=crash-exit-3`，
`shape=single-O2-lto-abi`（split=1 · -O2 · LTO）。生成读数：`specialized=2635 skipped=741 of 3376`；
IR `@g_*_s=2635 thunk=2635 seam=1 parts=1`；`stale_artifacts=0`；`build_exit=0`（160 s）。
B 跑的源码 = A 段改动（运行当时工作树未提交 ⇒ result 里 `git_head=9af0ff6a` / `git_dirty=1`；
随后提交为 `111bd0ba`，内容相同）。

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
[dispatch] guest-fault @ EA=0000055B · 表 35345 项 · insns=8125315 frames=0
[dispatch] 派发环（最近 32 次，最旧 → 最新；src = 这个 EA 由谁交回）：
[dispatch]   ea=004F53DC src=lifted
[dispatch]   ea=004F4BDA src=lifted
[dispatch]   ea=004F4C08 src=lifted
[dispatch]   ea=004F4C19 src=lifted
[dispatch]   ea=004F53DC src=lifted
[dispatch]   ea=004F4BDA src=lifted
[dispatch]   ea=004F4C08 src=lifted
[dispatch]   ea=004F4C19 src=lifted
[dispatch]   ea=004F53DC src=lifted
[dispatch]   ea=004F541A src=lifted
[dispatch]   ea=004E89D3 src=lifted
[dispatch]   ea=004E8A14 src=lifted
[dispatch]   ea=00408087 src=lifted
[dispatch]   ea=0045A31D src=lifted
[dispatch]   ea=004E82C0 src=lifted
[dispatch]   ea=004E82F6 src=lifted
[dispatch]   ea=0045A3BE src=lifted
[dispatch]   ea=004E82C0 src=lifted
[dispatch]   ea=004E82F6 src=lifted
[dispatch]   ea=0045A3E2 src=lifted
[dispatch]   ea=004E7D0D src=lifted
[dispatch]   ea=004EA519 src=lifted
[dispatch]   ea=7FFE12BC src=lifted
[dispatch]   ea=004EA564 src=shim
[dispatch]   ea=004E7D2C src=lifted
[dispatch]   ea=0045A522 src=lifted
[dispatch]   ea=004E7D0D src=lifted
[dispatch]   ea=004EA519 src=lifted
[dispatch]   ea=7FFE12BC src=lifted
[dispatch]   ea=004EA564 src=shim
[dispatch]   ea=004E7D2C src=lifted
[dispatch]   ea=0045A540 src=lifted
[dispatch] 最后一个 shim：kernel32!HeapAlloc（id=26）交回 EA=004EA564（stub=7FFE12BC）
[dispatch] lift_dyn：lookups=54853 misses=188 · table：lookups=164883 hits=164883 misses=0
[dispatch] （寄存器 / guest 栈见上面的 guest fault 报告；本段与 decode-error 的现场共用同一组段落实现）
```

---

## B 四条问答

**① `lift_cc_0045A540` 那一格的前一格是谁、`src` 是什么？**

- 环的最旧 → 最新：第 31 格 = `ea=004E7D2C src=lifted`，第 32 格（最新）= `ea=0045A540 src=lifted`。
- 前一格 = **`004E7D2C`**，`src=lifted`（= `004E7D2C` 自己是由上一个 lifted 块的 `next` 交回的）。
- 目标块 `0045A540` 自己那格的 `src` 也是 **`lifted`** ⇒ 把它交回 trampoline 的是**前一块的 `next`**
  （按环的顺序即 `004E7D2C` 的 `next`），**不是** `shim`、**不是** `lift_dyn`、**不是**合成 EA 泵（`other`）。
  （只陈述环的读数；不对 `004E7D2C` / `0045A540` 的语义下结论。）

**② 最后一次 shim 是谁、交回什么 EA？**

- `kernel32!HeapAlloc`（`id=26`），交回 **`EA=004EA564`**，`stub=7FFE12BC`。
- 环里这一对出现两次：`7FFE12BC src=lifted`（桩 EA 由前一块 `next` 交回）→ `004EA564 src=shim`
  （`lift_shim_id` 交回 `HeapAlloc` 的 next）。之后是三块 lifted，再到 `0045A540`。

**③ 环里有几格 `src=lift_dyn`？**

- **0 格**。32 格 = `lifted` 30 + `shim` 2 + `lift_dyn` 0 + `other` 0（逐字数过，见上面全文）。
- 同一次 run 的 `lift_dyn` 计数仍有 `lookups=54853 misses=188`（不是 0）—— 那 188 次 miss 的 EA
  在这次 fault 前的最近 32 格窗口里都没落格；这一条只陈述读数。

**④ `esp`/`ebp` 与栈顶 32 words 里有没有"看起来像 EA"的值？（只陈述，不下语义结论）**

- `esp=0012F86C`，`ebp=0012FA9C`。
- 栈顶 32 words 中落在镜像代码区间（`.text` = `0x00401000..0x0051D000`，image base `0x00400000`）的值：
  - `[0012F8B0] = 004E7D2C`（正是环里 `0045A540` 的前一格块 EA）
  - `[0012F8C8] = 0045A540`（本次 fault 块 EA）
  - `[0012F8D4] = 0045A576`
- `ebp` 链的 `ret=` 也都在同一代码区间：`00465622` / `0040E148` / `00415DF6` / `004BAA33` / `004EDB8B`。
- 其余字面：`008169E0` / `00816510` 落在 guest 堆区间（读数为 `heap base=00800000 end=08800000`），
  `00803CEC`（esi）/ `00816510` 同理；这些都是**值**，未下任何语义结论。

---

## 命令原文

```bash
# A · 构建 + 点名回归
cd apps/emulator-lift && cmake --build out --target amayui-cli
cd /Users/nekosu/Documents/Projects/amayui-re
ctest --test-dir apps/emulator-lift/out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome)$' --output-on-failure
# （最终源码重编后复跑，含 fault-report）
ctest --test-dir apps/emulator-lift/out -R '^(seh-boundary|sync-call|proto-dabi|proto-rep-lifted|lift-shim-outcome|fault-report)$' --output-on-failure

# A · 正常 boot-240（OFF 产品形状）
cd apps/emulator-lift
./out/amayui-cli --game-dir ../../links/install \
  --appdata ../../.tmp/m4/appdata-a-off-final \
  --present headless --skip-logo --audio off --max-frames 240 --time-limit 180 --log-level info

# B · 全闭包 3,376 根的 M3（新构建）
cd /Users/nekosu/Documents/Projects/amayui-re
bash .tmp/v13-onmac/iterate.sh --roots .tmp/v13-onmac/roots/prefix-3376.txt --label m3b-full --split 1 --hard-timeout 3600

# 收工 · 回 OFF 产品档（split=8）
bash .tmp/v13-onmac/iterate.sh --restore-off --label off-restore
```

收工核对：

- `apps/emulator-lift/out/CMakeCache.txt`：`LIFT_AOT_PROTO_DABI=` / `LIFT_AOT_PROTO_DABI_FILE=`（空）·
  `LIFT_AOT_PROTO_DABI_SKIP=OFF` · `LIFT_AOT_SPLIT=8`；`off-restore` = `configure_exit=0 build_exit=0`（67 s）。
- `git status --porcelain` = **空**（改动已提交为 `111bd0ba`；`.tmp/` 是 gitignored，未被跟踪）。
- 进程：起跑前 / 收尾 `node tools/experience.mjs status` = `INACTIVE`（无 `--user-run` 锁；全程未 kill 任何进程）。

---

## 没做

- ⛔ 没改需求树 / `docs/` / `data/` / `corpus/`；⛔ 没碰 `apps/emulator-lift/out-user/`。
- ⛔ B 段产物只落 `.tmp`（`.tmp/v13-onmac/m3b-full*`、`.tmp/m4/*`），未 commit。
- ⛔ 没为"不崩"改根集 / 开关 / 语义；崩是预期，且与上一轮同一现场。
- 没跑全量 ctest（只跑了任务点名的 5 条 + `fault-report`；按 `AGENTS.md` §18，改动面回归）。
- fault 段**没有**加派发表邻项 / engine 槽 / 重复 guest 栈（decode-error 的完整现场保留；fault 只要
  环 + 最后 shim + lift_dyn，且这三段已在上面分别由 guest fault 报告 / 本段给出）。
- 没对 B 的环、栈字、`HeapAlloc` 交回的 `004EA564` 下任何语义结论（只给读数）。
- 没测 feeder / winmm 第二线程 fault 的派发段（环只由主线程写；本段的头部 `insns/frames` 取调用方
  `cpu`，fault 在 feeder 线程时环仍是主线程那份 —— 未在本轮取值）。
