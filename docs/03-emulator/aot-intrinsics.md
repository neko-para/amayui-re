# AOT · 构建期库内建（`aot/intrinsics.txt`）：`memcpy` 单元根直接 `llvm.memmove`

> **现行机制：2026-12-09 起**。旧的「带闸门快路径 + 回退到原 lifted 函数体」（`gate` / `do` 两个宿主入口、
> `--no-intrinsics`、`IntrinsicWhy`、`kMemcpyFastMaxBytes`、`intrinsics:` 计数器、CTest `lift-intrinsics`、
> 对应变异条目）**已整套删除**。历史读数在 §3 / §7，都显式标了「历史口径」。
> 本文只写**口径 / 机制 / 实测**；表本身与判据在 `repo:apps/emulator-lift/aot/intrinsics.txt`（入库件）。

## 0. 一句话

对**静态 CRT 的库函数**（v1 只有 `_memcpy` @ `0x004E74B0`），在它的**单元根入口**直接把 guest 的
cdecl 实参变成一次宿主 `llvm.memmove`，并由 **IR** 写 `EAX = dst`、`ESP += 4`、`ret`。
**没有闸门、没有回退、没有运行期开关 / 计数器**；`aot/intrinsics.txt` 仍然只决定「哪些 EA 是
intrinsic 单元根」。
它**不是** native override、不是运行期 EA→函数指针表，而是**生成期**决定，产物可 pin / 可 diff / 可审；
判据仍然是「只有 IR 与 shim」，没有第三份执行来源。

## 1. 为什么要它（读数）

SAVE11 点击后 2.5 s 窗口里 `_memcpy`（`0x004E74B0`，静态 CRT，`.lst` 的 FLIRT 名）：

| 项 | 读数（2026-11-24，gate 时代） |
|---|---|
| 调用次数 | **2,293,913 次 / 2.5 s** |
| 拷贝尺寸 | **avg 4.39 B**；**p50 = p90 = 4**；99.993% 落 4–7 B 桶；最大 400 KB |
| 自身成本 | **76.6 M insns = 15.0%**，33.4 条/次、3.23 次派发/次 ⇒ ≈136 ns/次 |
| `rep_bulk` | 102/102 命中、0 decline，但只覆盖 **9% 字节**（n=4 根本不执行 `rep movsd`）|

⇒ 引擎在用"一次拷一个元素"的方式调 `memcpy`（尺寸是运行期变量，MSVC 内联不了）。
真机同一次调用 ≈12 ns（同样低效，但被 5–7 G insn/s 压没了）；我们这边变成 33 条 lifted 指令 +
3 次派发 ⇒ **约 11×**。这组读数解释的是「为什么这个 EA 值得收」，不是当前构建的 A/B。

## 2. 机制（现行）

1. **表**（`repo:apps/emulator-lift/aot/intrinsics.txt`）：`pe-sha256 <前缀>` + 每行
   `ea / builtin / cc / args / ret`。`lift-gen` 读表时**硬校验**：① PE 的 sha256 前缀一致；
   ② 该 EA 必须是**已发射单元的根**。任一不满足 ⇒ 构建期 `FATAL`（换 PE 后「内建静默失效」不可能发生）。
   表**只**决定哪些 EA 是 intrinsic 单元根；调用约定 / 参数 / 返回值也写在表里，解析时逐字校验。
2. **单元根发射**（`src/gen/lift_gen_emit.cpp` 的 `emitIntrinsicMemcpyEntry()`）：这个 EA 的
   `switch` 根 case 走 `lintr_entry_<EA>`（不是 `bb_<EA>`），块内：
   `dst = mem32[esp+4]` / `src = mem32[esp+8]` / `n = mem32[esp+12]` →
   `call void @llvm.memmove.p0.p0.i32(ptr %mem+dst, ptr %mem+src, i32 n, i1 false)` →
   `store EAX = dst` → `resume = mem32[esp]` → `store ESP = esp+4` → `ret i32 resume`。
   ★ **先 `zext` 到 i64 再 GEP**：guest 地址是 32 位无符号，i32 GEP 会被符号扩展。
   ★ **`resume` 在 `memmove` 之后读**：`_memcpy` 允许 `dst` 指向返回地址所在槽 ⇒ 先读会静默改变
   「返回到被写坏的地址」这个 guest 可见结果。
   ★ 没有 `else` / 回退块：单元内部的 `br` 仍去 `bb_<EA>`，所以 resume EA / 内部回边走原 lifted
   函数体（它们不是一次 `_memcpy` 调用）。
3. **cdecl 语义**（反汇编已核，见表的判据 2）：`dst=[esp+4] / src=[esp+8] / n=[esp+12]`；返回
   `EAX = dst`；`ESP` 只 `+4`（pop 返回地址，实参由调用方清）；`EBX / ESI / EDI / EBP` 不动
   （入口根本没执行 prologue）；`EFLAGS` 不被触碰；重叠语义用 `memmove`（CRT 自己就按方向
   `std; rep movsl; cld` ⇒ 等价）。
4. **不建模的边界**：未提交页 / 跨 4 GiB / 任意 `n` 都直接交给宿主 `memmove`；出现异常页就让宿主
   fault（2026-12-09 用户裁决）。旧的 `committed` / 阈值检查是 gate 时代的等价性前提，**已随 gate 删除**。
5. **产物自查**（构建后）：`out/aot/lift_aot.part*.ll` 里 `llvm.memmove.p0.p0.i32` 至少 1 处
   （含 `declare`），且 `lift_intrinsic` 调用 = 0。

## 3. 历史读数（2026-11-24，`gate/do` + 回退时代 —— **已删除的机制**）

> ⚠ 下表是**当时的同一二进制 A/B**：`--no-intrinsics` 让闸门返回 false ⇒ 走原 lifted 函数体。
> 该开关与 gate/do 已删除；读数只说明「把 33 条 lifted 指令 + 3 次派发换成一次宿主 `memmove`」
> 这一形状的收益量级，⛔ **不是当前构建的读数**，也不构成当前门禁。

| 读数 | 关（原体） | 开（内建） | Δ |
|---|---:|---:|---:|
| 大帧 `n≈590` wall | 409.204 ms | **305.215 ms** | **−25.4%** |
| 大帧 `insns` | 182,898,267 | **151,172,806** | −17.3% |
| `_memcpy` insn/次 | 33.39 | **0.0014** | — |
| `_memcpy` 派发/次 | 3.23 | **1.00** | — |
| `_memcpy` 有效 ns/次 | ≈136 | **≈30** | −105.8 |
| seg2（2.5 s，同调用数归一） | ≈525.9 M insns | **440.6 M** | −16.2% |
| `move11` 窗口的 `_memcpy` | 76,595,519 insns | **3,315** | — |

当时的门禁与变异（**均已删除**，只作历史口径）：`ctest` 138/138（含 `lift-intrinsics` 的闸门逐条 /
哨兵 / 寄存器 / helper vs `memmove` / 开↔关差分）· 变异「去掉闸门的 `committed` 检查 ⇒ `lift-intrinsics` 红」。

## 4. 显式裁决（**这些不是实现细节**）

1. **ECX / EDX 的残留值不复刻**（裁决保留）：Windows ABI 里它们是 caller-saved ⇒ 调用方不许在
   返回后读。若某个调用方真读了，那说明它依赖 UB —— 应当作**独立缺陷**登记，而不是让内建去拟合。
2. **用 `memmove` 而不是 `memcpy`**：CRT 的实现本身就在重叠时按方向搬（等价 memmove）；
   用 `memmove` 我们与它一致，且比 C 标准的 `memcpy`（重叠 UB）更宽容。
3. **旧的阈值 16 已不存在**：gate 时代只收 `n <= 16`（n=4 占 99.99%），大 `n` 回退原体；
   2026-12-09 起**所有 `n` 都直接 `memmove`**，阈值常量与回退路径都已删。
4. **v1 只收 `_memcpy`**：`_memset` 同模板但**不随本版收**（候选普查见 §7）。

## 5. 加下一个内建（流程，别跳步）

1. 先**测**：它是不是热点（调用次数 × 单次成本）；不是热点就不收。
2. **定契约**：写清 cdecl 参数位置 / 返回值 / 会写哪些内存 / callee-saved / 特殊寄存器（DF…）/
   fault 行为；凡是不能精确表达的，不进表。
3. **写表**：`aot/intrinsics.txt` 加一行；`lift-gen` 会校验 EA 是**已发射单元的根**。
4. **入口发射 + 契约测试**：在 `emitIntrinsicMemcpyEntry()`（或同族发射点）里**直接发射**
   目标宿主动作 + cdecl 收尾；配一组契约测试 / IR 形状断言（参数位置 × 对齐 × 重叠 × 返回
   `EAX` / `ESP` / callee-saved / `ret`）。★ 不再有「闸门 + 回退」两步。
5. **自查**：产物里该 EA 的入口是 `lintr_entry_<EA>`、直接调宿主原语，且 `lift_intrinsic` 调用 = 0。
6. **读数**：大帧 wall + insns + 该函数的 insn/次（用 `--profile` 前后的窗口 insns 折算）。
   ★ 变异条目**默认不加**（AGENTS §5.3）：闸门判据已不存在；要加守卫先过 §10 三问。

## 6. 复现（现行）

```bash
cd apps/emulator-lift
cmake --build --preset macos-arm64          # 或 windows-x64
# 产物形状：每份 out/aot/lift_aot.part*.ll 有 llvm.memmove，且没有 lift_intrinsic
rg -c 'llvm\.memmove\.p0\.p0\.i32' out/aot/lift_aot.part*.ll
rg -c 'lift_intrinsic' out/aot/lift_aot.part*.ll || echo '0（期望没有）'
# 源码里不应再有旧脚手架
rg -n 'lift_intrinsic|IntrinsicWhy|kMemcpyFastMaxBytes|no-intrinsics' src tests CMakeLists.txt ../../tools
# 跑游戏（内建是构建期决定，没有开 / 关两臂；appdata 用私有拷贝）
out/amayui-cli --present window --present-hidden --game-dir ../../links/install \
  --appdata ../../.tmp/intrinsics/appdata --skip-logo --audio off --time-limit 400 \
  --log-level warn --frame-log --profile --profile-slow-frames 150
```

启动 readout 里**不再有** `intrinsics:` 行；跑完也**不再有** `intrinsics: fast=…` 收尾。

## 7. 附录：候选普查（2026-11-25，历史口径）

> ⚠ **本节是 2026-11-25 的测量记录，机制背景是 gate 时代**。阅读时注意四处已失效：
> ① `intrinsics: fast+decline` 是**当时的闸门计数器**（2026-12-09 随 gate/do 删除，无法再对账）；
> ② 「契约测试 `lift-intrinsics`」与 `tests/ir/intrinsics_roots.txt` 已随夹具删除；
> ③ §7.3 的 `--no-s7` 诊断构建仍可复跑，但它只用于**调用数普查**，与内建开关无关；
> ④ **`call_diag` / `LIFT_CALL_DIAG` 已于 2026-12-10 整体删除**（临时诊断；边界纯度只留 guest 路由 +
>    profile）⇒ 本节的 `call-diag:` 读数只能作为**历史读数**引用，⛔ 不要按 §7.5 的命令复跑它。
> 需求单 `REQ-01M86VSP8CXH998HTJTD50MEGC`（内建普查的测量前置 M1–M4）·
> 读数：win32 / `dc65c8f` / RelWithDebInfo / shape `split8-O2-lto-abi` / 2026-11-25 03:30–05:10
> （§7.1–7.2 派发口径 03:30–05:00；§7.4 的 `--no-s7` 诊断构建 04:40–05:10）·
> 原始日志与复现命令：`.tmp/reveq/REQ-01M86VSP8CXH998HTJTD50MEGC/`（report.md / report-nos7.md / run.ps1 / logs/）

诊断：`src/aot/call_diag.*`（`LIFT_CALL_DIAG=1`）—— **已于 2026-12-10 删除**，下面这一段的代价 / 候选表
是**当时的**口径。当时缺省档的精确代价：**零输出、零表查找**，每派发一次
`call_diag_on && active()`、每次 `lookupUncounted` 一次 `on() && active()`；两级都短路在**普通全局 bool**
（`g_on_state`）上 ⇒ 缺省不碰 TLS、不碰 `g_cur`。候选表 = 评测单点名的 8 个
（`_memcpy_0` / `_memset` / `__ftol2_sse` / `_sprintf_s` / `_strncpy_s` / `_strcpy_s` / `_rand` / `_memcmp`）
**+ 已内建的 `_memcpy` 作同口径对照** = 9 行；名字 / 字节数取 `.lst` 的 `COLLAPSED FUNCTION`。
CSV 里其余 23 行（`_strncmp` 16 站点 / `_memchr` 4 站点 / `_atoi` / `_floor` / `_qsort` / `_malloc` …）**不在本表**：
不是本单点名的判据面，或契约上已排除（guest 回调 / 堆）。

| EA | 名字 | 大小 | 点击 `seg2-click2p5` | 装载 `load9` | FELLOW `s1-to-avaro` |
|---|---|---:|---:|---:|---:|
| `0x004E74B0` | `_memcpy`（已内建） | 0x361 | 157 | 22,504 | 226 |
| `0x004E78E0` | `_memcpy_0` | 0x361 | **0** | **9,148** | **0** |
| `0x004E7400` | `_memset` | 0x7A | 1,146 | 3,224 | 511 |
| `0x004E82C0` | `__ftol2_sse` | 0x1C | 393 | **155,122** | 1,428 |
| `0x004E8A19` | `_sprintf_s` | 0x1E | 0 | 0 | 0 |
| `0x004EA11D` | `_strncpy_s` | 0xB5 | 0 | 59 | 0 |
| `0x004E7C41` | `_strcpy_s` | 0x5F | 858 | 7,571 | 2,842 |
| `0x004E8BF1` | `_rand` | 0x21 | 0 | 0 | 0 |
| `0x004F8434` | `_memcmp` | 0x14D2 | 0 | **1** | 0 |

窗口（同一份日志里的 `=== profile window ===`）：点击 `wall 2,511.9 ms / iter 8,628,631 / insns 458,166,480`；
装载 `3,194.0 ms / 19,622,936 / 977,993,613`；FELLOW `s1-to-avaro` `801.1 ms / 7,348,211 / 436,065,186`。
按同窗口的 `lift` / `boundary` 折算（`insns×lift_ns/insn + dispatches×boundary_ns/dispatch`，**不是**逐次实测）：
装载窗口最大的是 `__ftol2_sse` ≈ 3.04 ms，`_memcpy` ≈ 1.44 ms、`_memcpy_0` ≈ 0.38 ms；
点击窗口最大 `_strcpy_s` ≈ 0.118 ms；FELLOW-s1 最大 `_strcpy_s` ≈ 0.274 ms。

### 7.1 这个口径只看到 0.19% 的 `_memcpy` 调用

整跑窗口（`whole-run`，`wall 28,429.7 ms / insns 3,823,688,139`）对账：`_memcpy` 的**派发可见**
calls = **50,099**，而同一次 run 的**当时**闸门计数器（`intrinsics: fast+decline`，已删）= **26,721,505**
⇒ 派发可见占 **0.1875%**。同一窗口 `lift_dyn` = 38,551,874 次（间接 call/jmp 路径），
但它对本表 9 个候选的入口 **0 次**。

原因（发射形状，2026-11-24 的 D2/D3 注记）：立即数 `call` 被发成
`tail call i32 @lift_cc_<owner>(%st, %mem, <目标 EA>, %cpu)`（`emitTailCallTo`）⇒ 目标函数照常执行，
但**既不回派发循环、也不进 `lift_dyn`**。
⇒ 对**没有内建**的候选，任何派发侧诊断（本表 + `window-dispatch-top`；原 `memcpy_diag` 已于
2026-12-10 删除）
都只能给**下界**，且各候选的倍数不同；⛔ 不能把它当调用数，⛔ 不能换算成时间。

### 7.2 对"第 2 个内建收谁"意味着什么

1. 本表（派发口径）**不是**调用数；真调用数由 §7.4 的 `--no-s7` 诊断构建给出（两者差 533× 的那一项就是 `_memcpy`）。
2. ⇒ 判据只能在 §7.4 的真 calls 上取；本表的派发可见值只保留"顺带能看见的那部分"这一层意思。
3. `_memcpy_0` 的两件前提本轮**已核**（只读）：① 与 `0x4E74B0` 逐字节同体——
   PE 偏移 `0xe68b0` vs `0xe6ce0` 各 865 B，94 个 diff 字节全在 47 个 2 字节段里，
   每段是同一地址字段的低 16 位（46 段 +0x430、1 段 rel32 −0x430；该 rel32 的**操作数起点实测 `0x4E74F0`**，
   两体**目标同为 `0x4F111F`** —— `_memcpy` 侧 `E9 2B 9C 00 00`、`_memcpy_0` 侧 `E9 FB 97 00 00`，
   各自下一条指令 + 位移即可复算）；
   ② `lift-gen` 硬闸：临时表含 `0x4E74B0` + `0x4E78E0` 跑 `--closure-gate --intrinsics` ⇒ **exit 0**、
   `intrinsics … (2 unit roots)`、`.ll` 里有 `lintr_entry_4E78E0`。
   ⇒ 它**过得了**"逐字节同体 + 单元根"两道闸；量够不够见 §7.4。
4. `_memcmp` 在 `out/aot/lift_table.inc` 里有 `LIFT_AOT_ENTRY(0x004F8434u, lift_cc_4F8434)`（可发射），
   本轮装载窗口也真调到 1 次 ⇒ 普查里"0 个 call 站点 ⇒ 不发射"这句要按**发射形状**重写（需求单侧修复另走）。

### 7.3 怎么造这份 `--no-s7` 诊断二进制（可复制粘贴）

`.tmp` 是 gitignored ⇒ 下面这份命令就是"诊断二进制从哪来"的**唯一可复跑入口**（占位：`$ROOT` = 仓库根，
`$D` = 任意工作目录，产物全在 `$D`）。它**只改 `lift-gen` 的发射形状**（所有 `call`/`ret` 回 trampoline），
⛔ 不改源码 / 闭包 / 内建表。

```powershell
$ROOT = "E:\Projects\amayui-re-dev"          # 仓库根
$APP  = "$ROOT\apps\emulator-lift"
$D    = "$ROOT\.tmp\reveq\REQ-01M86VSP8CXH998HTJTD50MEGC\nos7"
New-Item -ItemType Directory -Force -Path "$D\aot" | Out-Null

# ① 生成（同 PE pin、同 intrinsics.txt；--no-s7 是关键）
& "$APP\out\emulator-lift-gen.exe" --exe "$ROOT\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE" `
  --roots "$APP\aot\closure.txt" --closure-gate --no-s7 --split 8 --split-prefix lift_aot `
  --out-dir "$D\aot" --ir-target-cpu x86-64 `
  --ir-target-features '+cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87' `
  --intrinsics "$APP\aot\intrinsics.txt" --pin "$D\aot\lift_pin.h" --table "$D\aot\lift_table.inc"
# ⇒ exit 0；断言（诊断表必须与产物逐字节相同，才能复用产物的 obj）：
if (((Get-FileHash "$D\aot\lift_table.inc").Hash) -ne ((Get-FileHash "$APP\out\aot\lift_table.inc").Hash)) { throw "table 不同" }
if (((Get-FileHash "$D\aot\lift_pin.h").Hash)     -ne ((Get-FileHash "$APP\out\aot\lift_pin.h").Hash))     { throw "pin 不同" }

# ② 8 份 .ll → obj（与 CMake 同一条 clang 形状）
cd "$APP\out"
for ($i = 0; $i -lt 8; $i++) { $p = '{0:D2}' -f $i
  & 'C:\Program Files\LLVM\bin\clang.exe' -c -O2 -flto --target=x86_64-pc-windows-msvc `
    -Wno-override-module -o "$D\aot\lift_aot.part$p.obj" "$D\aot\lift_aot.part$p.ll" }

# ③ 链接：产物那 7 个 obj（out 里已编译）+ 诊断的 8 个 obj + 与 CMake 同一条 LINK_LIBRARIES
$objs = 1..8 | ForEach-Object { "$D\aot\lift_aot.part$('{0:D2}' -f ($_ - 1)).obj" }
$objs += 'CMakeFiles\emulator-lift-aot.dir\src\aot\aot_main.cpp.obj',
         'CMakeFiles\emulator-lift-aot.dir\src\aot\aot_host.cpp.obj',
         'CMakeFiles\emulator-lift-aot.dir\src\aot\aot_dispatch.cpp.obj',
         'CMakeFiles\emulator-lift-aot.dir\src\aot\aot_feeder.cpp.obj',
         'CMakeFiles\emulator-lift-aot.dir\src\aot\aot_run.cpp.obj',
         'CMakeFiles\emulator-lift-aot.dir\src\aot\call_diag.cpp.obj'
         # ⚠ `memcpy_diag.cpp.obj` 已于 2026-12-10 随诊断源码删除；这条链接行不再带它。
         # ⚠ `call_diag.cpp.obj` 也于 2026-12-10 随诊断源码删除 ⇒ 这一行是**历史命令**，复跑要去掉它。
$libs = 'emulator-lift-runtime.lib', 'vcpkg_installed\x64-windows\lib\SDL3.lib',
        'vcpkg_installed\x64-windows\lib\Zydis.lib', 'vcpkg_installed\x64-windows\lib\Zycore.lib',
        'third_party\berkeley-softfloat\berkeley-softfloat.lib', 'shell32.lib', 'd3dcompiler.lib',
        'vcpkg_installed\x64-windows\lib\freetype.lib', 'vcpkg_installed\x64-windows\lib\glm.lib',
        'lift-pl-mpeg.lib', 'vcpkg_installed\x64-windows\lib\libpng16.lib',
        'vcpkg_installed\x64-windows\lib\z.lib',
        'vcpkg_installed\x64-windows\lib\boost_date_time-vc145-mt-x64-1_92.lib',
        'vcpkg_installed\x64-windows\lib\boost_context-vc145-mt-x64-1_92.lib',
        'vcpkg_installed\x64-windows\lib\boost_container-vc145-mt-x64-1_92.lib',
        'third_party\quickjs-ng\lift-qjs.lib',
        'kernel32.lib','user32.lib','gdi32.lib','winspool.lib','shell32.lib','ole32.lib',
        'oleaut32.lib','uuid.lib','comdlg32.lib','advapi32.lib'
& 'C:\PROGRA~1\LLVM\bin\lld-link.exe' /nologo @objs `
  /out:"$D\emulator-lift-aot-nos7.exe" /implib:"$D\emulator-lift-aot-nos7.lib" `
  /pdb:"$D\emulator-lift-aot-nos7.pdb" /version:0.0 /machine:x64 /debug /INCREMENTAL `
  /subsystem:console /STACK:33554432 -flto @libs
Copy-Item "$APP\out\*.dll" $D -Force      # 8 个宿主 DLL（诊断 exe 不在 out/ 里 ⇒ 自带）
```

**开关生效的判据**：该 run 的 `[profile-window]` 里 `lift_dyn = 0`（产物档同一场景 38,551,874）
且 `call_diag` 的 `host=` 全 0（这条腿没有读数支持，见 §7.4 的 nit）。

### 7.4 `--no-s7` 诊断构建：真 calls（2026-11-25）

生成/链接命令见 §7.3；本节只放读数。`lift_table.inc` / `lift_pin.h` 与产物逐字节相同（复用产物 obj）。

| 窗口 | `_memcpy` | `_memcpy_0` | `_memset` | `__ftol2_sse` | `_strcpy_s` |
|---|---:|---:|---:|---:|---:|
| 点击 `seg2-click2p5`（3 趟） | **2,559,742 / 2,559,744 / 2,559,744** | **63** | 1,218 / 1,222 / 1,222 | 393 | 858 |
| 装载 `load9` | **9,117,397** | **13,244** | 3,573 | 154,805 | 7,571 |
| FELLOW `s1-to-avaro` | **66,274** | **0** | 526 | 1,428 | 2,842 |

**对账**（整跑窗口）：`_memcpy` 派发计数 **26,721,353** vs 同一 run 的**当时**闸门计数器
`fast+decline` **26,721,503** ⇒ 差 **150（0.00056%；在窗口边界外，未单独归因）**。两个来源在 2,672 万次上
对齐到 6 位有效数字，足以支撑"诊断构建上派发计数 ≡ 真调用数"这一判断（`lift_dyn=0`）。`_memcpy` 点击窗
`avg_n=4.36`（11-24 seg2 是 4.39）⇒ 同一类窗口被复现。

**判定**（`ns/次` 是估价 = `insn/次 × 窗口 lift_ns/insn` **+ 该窗口 `boundary_ns/dispatch`**；`_memcpy_0` 另给
评测单的 33.39 insn / ≈136 ns 上界）：点击线上除已内建的 `_memcpy`（≈119 ms）外最大是 `_strcpy_s` ≈145 µs；
装载线上最大是 `__ftol2_sse` ≈3.0 ms、`_strcpy_s` ≈1.7 ms、`_memcpy_0` ≈0.68 ms（补它的派发项 9,148 × 15.6 ns
⇒ **≈0.82 ms**；136 ns 上界 ⇒ 1.80 ms）、`_memset` ≈0.21 ms（补派发项 3,224 × 15.6 ns ⇒ **≈0.28 ms**）
⇒ **没有第二个候选过线**（`_memcpy_0` 差 ≥11×）。⇒ **本阶段不落第二个内建**（`aot/intrinsics.txt` 保持 1 行）。
若将来某窗口 `_memcpy_0` 的 calls 涨到 ≥147 K（装载）/ ≥37 K（点击），最小落表 = 表加一行 +
入口直接发射 + 当时的契约矩阵（`tests/ir/intrinsics_roots.txt` 与 `lift-intrinsics` 夹具已随 gate/do 删除，
要重收就得重建一份 IR 形状断言）。

**口径 nit（读 §7 时一起看）**：① `frames` **不作可比项 / 不当指纹**（墙钟驱动，实测 603/613/617/619）；
② `call_diag` 的 `host=` 腿在全部 11 份日志里 **0 次**（`_memcpy` 的 2.67 M 全是直呼、不经过 `lift_dyn`）
⇒ `calls = 派发 + host` 的第二项没有读数支撑，保留它只是为了"万一某候选的调用方走间接 call"时不静默漏计
（**该诊断已于 2026-12-10 删除**，本条只是历史口径）；
③ 本诊断的窗口计数是 `thread_local`（只属于开窗的主线程）⇒ 只保证 `--audio off`；audio 非 off + opt-in 时
`aot_run.cpp` 打**一行** stderr 说明读数不可信。

### 7.5 怎么复跑

> ⛔ **已失效（2026-12-10）**：`LIFT_CALL_DIAG` / `LIFT_CALL_DIAG_WINDOW` 与 `src/aot/call_diag.*` 已整体删除，
> 下面这段只在"回滚到删它之前"的历史树上可复跑。保留它是因为 §7 的读数需要一条可复核的出处。

```powershell
cd apps/emulator-lift
$env:LIFT_CALL_DIAG='1'; $env:LIFT_CALL_DIAG_WINDOW='*'
# 点击 / 装载 / FELLOW / 整跑对账 四个插件在 .tmp/reveq/REQ-01M86VSP8CXH998HTJTD50MEGC/
out\amayui-cli.exe --game-dir ..\..\links\install --appdata <私有> --present headless `
  --skip-logo --audio off --time-limit 60 --log-level warn --profile --plugin <插件>
# 真 calls：把上面的 exe 换成 §7.3 造出来的 emulator-lift-aot-nos7.exe（同一条命令）
```

⚠ **`--audio off` 是计数口径的一部分**（窗口状态 thread_local ⇒ feeder 线程的调用不计入；
audio 非 off + opt-in 时宿主会打一行"本 run 读数不可信"）。FELLOW 的 6 个窗口本轮只拿到 1 个：
收窗的 `ctx.profile.end()` 让该回调的用户 JS CPU 2.56–2.90 ms > 2 ms 预算 ⇒ `run failed`（4/4 趟停在
`scenario:settle:0`；该预算路径此后由 `b18fc9a` 的 HostPause 改过，本读数未在改后重测）。
其余 5 个窗口是**没测到**，不是 0 次；原因与读数见 `.tmp/reveq/REQ-01M86VSP8CXH998HTJTD50MEGC/report.md` §未做。
