# AOT 宿主 call 深度守卫（I6）· `LIFT_AOT_HOST_DEPTH_GUARD=ON` 实测（2026-12-10 · win32）

> 日期 2026-12-10 · win32（Ryzen 7 7735H）· `windows-x64` 预设（RelWithDebInfo · Ninja）·
> `LIFT_AOT_SPLIT=8` · LTO（`LIFT_AOT_SHAPE="split8-O2-lto-abi"`）· HEAD `1f792d99`（工作树干净）。
> 只读实测：⛔ 不改代码 / 测试 / 需求单；只跑**具名** CTest（AGENTS.md §18）；墙钟只作归因（§12.6）。
> 日志：`.tmp/lift-abi-cleanup/guard-on/`（gitignored）。方案出处：`.tmp/lift-abi-cleanup/p1b-plan.md` §2。

## 0 一屏

- **T1 绿**：guard ON 的构建里 `lift-aot-host-depth` **才**被注册（`ctest -N` = 160 条，Test #122；
  OFF 档 159 条、它不在表里），且 `ctest -R '^lift-aot-host-depth$'` 通过 —— 它自己起子进程，
  判据 = API 13 条断言 + `--trigger` 退出码 70 + 诊断行 4 个子串。
- **T2 · IR 形状（ON）**：`call void @lift_tick` = **74,710**、`declare void @lift_tick(ptr, i32) argmemonly
  nounwind willreturn` = **8**；同一棵树上切回 OFF 后两样都是 **0**（见 §2/§4）。
- **T2 · 产品路径读数**：默认档即
  `host-depth: max=1472 B limit=1048576 B（宿主 call 嵌套深度 = base-frame；EA=004B4365；I6 守卫）`；
  `LIFT_AOT_HOST_DEPTH_LIMIT=0` ⇒ `host-depth: off（LIFT_AOT_HOST_DEPTH_LIMIT=0）`；再拿 `=1024` 压一次
  ⇒ 产品路径 **exit 70** + 一行点名 `depth=1088B ≥ limit=1024B @ EA=004654A2`（§3）。
- **收尾（未省）**：cache 回 `OFF` **且**全量重建 exit 0 ⇒ `.ll` 的 `call void @lift_tick` = 0、
  `declare` = 0；`amayui-core.dll` 里探针字符串 = 0（ON 档同一命令 = 1）；OFF 档活跑不再打 `host-depth:` 行。

## 1 T1 · 便宜档（只证"CTest 注册 + 探针语义"）

### 1.1 命令（cwd = `apps/emulator-lift`）

```powershell
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=ON            # exit 0（configure 6.4 s + generate 0.6 s）
cmake --build out --target lift-host-depth                          # exit 0，82 步
ctest --test-dir out -N | Select-String 'lift-aot-host-depth'
ctest --test-dir out -R '^lift-aot-host-depth$' --output-on-failure  # exit 0
```

- ★ "只建一个 target" 的代价是对的：`t1-build-lift-host-depth.log` 里**没有**任何 `.ll` 生成步
  （`Select-String -Path <log> -Pattern 'lift_aot|lift-build|Generating'` ⇒ 0 命中）
  ⇒ T1 不付 8 份 IR 重生成的账（那是 T2 才付的）。
- 它重建的是 `aot.lib`（`LIFT_AOT_HOST_DEPTH_GUARD=1` 编进去）+ 夹具，82 步里大头是 `aot` 那批 `.cpp`。

### 1.2 读数

| 项 | 读数 |
|---|---|
| `ctest -N` 总条数（ON） | **160**（OFF = 159）；`Test #122: lift-aot-host-depth` |
| `ctest -R '^lift-aot-host-depth$'` | `1/1 Passed 0.21 sec`，`100% tests passed` |
| 夹具进程内断言 | `tests/host_depth.cpp` 的 `LIFT_CHECK(` = **13**（① 未安装 2 / ② track 6 / ③ 只守上限 3 / ④ `limit=0` 2） |
| 子进程判据 | `--trigger` 退出码 == **70**；stderr 必须含 `host-call-depth` / `depth=` / `limit=` / `EA=`（4 个 needle） |
| `--trigger` 的实测诊断行 | `[aot] 停机原因 host-call-depth：宿主 call 深度越限 depth=32784B ≥ limit=32768B @ EA=00910000（…）` + `I6 守卫（runtime/host_depth.h）⇒ exit 70；LIFT_AOT_HOST_DEPTH_LIMIT=<字节> 可调，0 = 关` |
| 耗时 | 0.07–0.22 s（毫秒级，零资产 ⇒ 与 §12.4 的 `pure` 档定位一致） |

### 1.3 收尾

```powershell
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=OFF   # exit 0，打印 "…=OFF (default) => I6 probe not compiled, CTest not registered"
cmake --build out --target amayui-runtime                    # exit 0，13 步（aot 那批 .cpp 按 OFF 重编）
Select-String 'LIFT_AOT_HOST_DEPTH_GUARD:BOOL' out\CMakeCache.txt   # OFF
```

## 2 T2 · 证据档（独占窗口）：guard-ON 全量构建 + IR 形状

### 2.1 命令与耗时

```powershell
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=ON
cmake --build --preset windows-x64        # 全量目标集；exit 0，278 步，03:55:55 → 03:59:57（4 m 02 s）
```

★ 切 guard 会改 `LIFT_AOT_GEN_STEP2` 的 `COMMAND` ⇒ 8 份 `.ll` 全部重生成（本次 `LastWriteTime` = 03:57:49）
+ 8 个 LTO `.obj` 重编（03:57:59–03:58:00）+ `amayui-core.dll` 重链（03:59:46）+ 测试 exe 重链。

### 2.2 IR 计数（cwd = `out\aot`；`rg -c --fixed-strings -g 'lift_aot.part*.ll' '<串>' .` 按文件求和）

| 串 | guard ON | guard OFF（收尾后同一棵树） |
|---|---:|---:|
| `call void @lift_tick` | **74,710** | **0** |
| `declare void @lift_tick(ptr, i32) argmemonly nounwind willreturn` | **8** | **0** |
| `getelementptr i8, ptr %cpu, i64 0` | 10,987 | 10,987 |
| `define i32 @lift_cc_`（站点数互校验） | 10,979 | 10,979 |
| `call i32 @lift_dyn(ptr %cpu, i32` | 3,541 | 3,541 |
| `declare i32 @lift_dyn` | 8 | 8 |
| `, ptr %st, ptr %cpu)`（P1b 判据） | 0 | 0 |
| `llvm.memmove` | 17 | 17 |
| `load i64, ptr` | **44**（只剩非 tick 的 i64 访存） | **74,754**（44 + 74,710 条内联 tick） |

- 与 `aot-tick-inline-p1.md` §1 的 OFF 形状互为镜像：ON 档把 74,710 个内联 tick 站点**换回** 74,710 条
  `call @lift_tick`，Guard ON 的 `flushTick()` else 分支（`lift_gen_emit.cpp:4919`）与 `declare`
  （`:9265`）都真的出现在生成物里 —— 这就是"两档 IR 形状各自自洽"的现场证据。
- `.ll` 体积：ON 合计 **135,786,943 B**（part07 = 18,405,754 B），OFF 合计 **140,886,365 B**
  （part07 = 19,406,225 B）⇒ ON 比 OFF 小 5,099,422 B（−3.62%）：一条 call 比"load/add/store 三条"
  文本更短。两档 part07 都 < 20,971,520 B（`lift-aot-split-manifest` 的上限）。
- `getelementptr i8, ptr %cpu, i64 0` = 10,987（10,979 站点 + 8 条头注释）与 `define i32 @lift_cc_` = 10,979
  在 ON / OFF 两档逐位相同 ⇒ **guard 只影响 tick 的发射形状，不影响入口形状**（P1a 的形状没被切档破坏）。

## 3 产品路径上的 `host-depth:` 读数（判据 3）

### 3.1 命令（cwd = `apps/emulator-lift`；每次跑前重置私有 appdata）

```powershell
$repo = 'E:\Projects\amayui-re'
$app  = "$repo\.tmp\lift-abi-cleanup\appdata-guard-on"
if (Test-Path $app) { Remove-Item -Recurse -Force $app }
Copy-Item -Recurse -Force "$repo\.tmp\plugin-profile\appdata" $app

.\out\amayui-cli.exe `
  --exe ..\..\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --game-dir ..\..\links\install --appdata ..\..\.tmp\lift-abi-cleanup\appdata-guard-on `
  --present headless --skip-logo --max-frames 60 --time-limit 120 --log-level info `
  *> ..\..\.tmp\lift-abi-cleanup\guard-on\t2-run-default.log
# 第二跑：先 $env:LIFT_AOT_HOST_DEPTH_LIMIT='0'；第三跑：=1024；跑完 Remove-Item Env:…
```

- `host-depth:` 是**收口一次性** readout，只在 `--log-level info` 的 `detail` 分支打（`aot_host.cpp:631-647`）；
  ⛔ 缺省档（guard OFF）那一行整个不存在 —— 那一档没有仪器。
- 窗口 = boot 60 帧（`--max-frames 60`，无插件），不是 SAVE23 长窗（见 §6）。

### 3.2 三个读数（`t2-run-*.log`）

| run | 环境变量 | exit | `stop` / `frames` | `host-depth:` 行原文 |
|---|---:|---:|---|---|
| 默认 | （未设） | 0 | `stopped @ eip=00498AE4（正常结局） — max-frames（shim com!IDirect3DDevice9::Present）` / 60 | `host-depth: max=1472 B limit=1048576 B（宿主 call 嵌套深度 = base-frame；EA=004B4365；I6 守卫）` |
| limit=0 | `LIFT_AOT_HOST_DEPTH_LIMIT=0` | 0 | 同上 / 60 | `host-depth: off（LIFT_AOT_HOST_DEPTH_LIMIT=0）` |
| limit=4096 | `LIFT_AOT_HOST_DEPTH_LIMIT=4096` | 0 | 同上 / 60 | `host-depth: max=1472 B limit=4096 B（… EA=004B4365；I6 守卫）`（max 没到限，不触发） |
| limit=1024 | `LIFT_AOT_HOST_DEPTH_LIMIT=1024` | **70** | 无收口摘要（`_Exit` 在 `lift_tick` 里） | stderr：`[aot] 停机原因 host-call-depth：宿主 call 深度越限 depth=1088B ≥ limit=1024B @ EA=004654A2（lift_cc_* 宿主 call 嵌套太深；再往下就是宿主栈溢出，⛔ 不是可接的 guest fault）` |

- 缺省上限 = `kDefaultHostCallDepthBytes = 1u << 20` = **1,048,576 B**（`aot_run.cpp:69`），与读数的 `limit=` 一致。
- 三跑的 `region : arena in_use=108595152 peak=108595152 surfaces=21 heap_blocks=6788/6791` 与
  `table : entries=35224 … misses=0` 同形；`insns` = 689,847,885 / 690,435,279 / 691,744,657（OFF 档对照跑）
  —— boot 窗口的 0.3% 级抖动（§12.6：`insns` 不作判据），⛔ 不据此说 guard 影响性能。
- limit=1024 那次证明的是**产品路径的 loud stop**：`_Exit(70)` 之前先打一行点名 `depth/EA/limit`，
  且 `depth=1088B` 只是"第一个越限探针"，不是全局最深（默认档量到的最大值是 1472 B）。

## 4 收尾核对（⛔ 不能省）

```powershell
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=OFF      # exit 0；打印 "…=OFF (default) => I6 probe not compiled, CTest not registered"
cmake --build --preset windows-x64                              # exit 0，159 步，04:00:51 → 04:03:29（2 m 38 s）
```

| 核对项 | 命令 | 读数 |
|---|---|---|
| 缓存 | `Select-String 'LIFT_AOT_HOST_DEPTH_GUARD:BOOL' out\CMakeCache.txt` | **`LIFT_AOT_HOST_DEPTH_GUARD:BOOL=OFF`** |
| `.ll` 里的 tick call | `rg -c --fixed-strings -g 'lift_aot.part*.ll' 'call void @lift_tick' .`（cwd `out\aot`） | **0**（无命中） |
| `.ll` 里的 tick declare | 同上，`'declare void @lift_tick'` | **0** |
| `.ll` 重生成时间 | `Get-ChildItem out\aot\lift_aot.part*.ll` | 8 份全部 `2026/12/10 4:01:51` ⇒ 真的按 OFF 重生成过，不是留下 ON 的旧文件 |
| 产品 DLL 里没有探针 | `rg -a -c --fixed-strings 'host-depth: max=' out\amayui-core.dll` | **0**（ON 档同一命令 = 1） |
| CTest 注册 | `ctest --test-dir out -N` | `Total Tests: 159`，`lift-aot-host-depth` **不在表里** |
| OFF 档活跑 | 同 §3.1 默认命令（无 env） | `exit 0` / `stop … max-frames` / `frames 60` / **无 `host-depth:` 行**（设计如此） |

★ 结论：**树不是 guard-ON 的**。`out/` 的 cache / `.ll` / 产品 DLL / CTest 表四项都回到缺省档。

## 5 代价（要说清）

| 项 | 读数 | 说明 |
|---|---|---|
| T1 configure（ON / OFF 各一次） | ≈ 7 s / 次（configure 6.4–6.7 s + generate 0.6–0.8 s） | 只改 cache + build.ninja |
| T1 构建 `lift-host-depth` | 82 步（`aot.lib` 按 ON 重编 + 夹具） | **不**触发 `.ll` 重生成（§1.1） |
| T1 收尾 `amayui-runtime` | 13 步（`aot` 按 OFF 重编） | — |
| T2 ON 全量 | **4 m 02 s**（278 步） | 含 8 份 `.ll` 重生成 + 8 个 LTO `.obj` + DLL + 测试 exe |
| T2 OFF 全量（收尾） | **2 m 38 s**（159 步） | 同上，方向相反 |
| `out/aot/*.ll` 体积 | ON 135,786,943 B / OFF 140,886,365 B | ON 少 5.1 MB（call 比内联三条短） |

⚠ 这台的 **4 m / 2.6 m 是暖树读数**（对象缓存都在；只有 IR 与 LTO 那层重做）。
`p1b-plan.md` §2.3 的"≈10 min/次"是冷树量级 —— 两者不矛盾，但别把 4 m 当成"切 guard 很便宜"。
⚠ **guard-ON 的树里不能取墙钟 / `__text` / `ldr #0x690` 这类读数**：`flushTick` 每个站点一条 call
（74,710 条）+ `lift_tick` 里多一次深度比较 ⇒ 与 OFF 档不可比（`p1b-plan.md` §2.3 的禁令）。

## 6 未做 / 风险

1. **只跑了 boot 60 帧窗口**（`--max-frames 60`）：读到 `max=1472 B`，**没有**在 SAVE23 / FELLOW 长窗量
   "最深真实深度"。要那个数得**再切一次 ON**（ON + OFF 两次全量）再跑 route。⛔ 别把 `1472 B` 当
   "引擎最深深度"，也别与 `.tmp/aot-gpr-ssa/contagion-report.md` 的旧读数直接比（不同窗口 / 不同树）。
2. **没有跑全量 CTest**：只跑了具名 `lift-aot-host-depth`（§18）。guard ON 是否有别的副作用，
   本文只覆盖"IR 形状 + 探针语义 + 产品摘要行"三件事。
3. **薄壳 `out/amayui-cli.exe` 全程未重链**（mtime 恒为 `2026/12/9 00:25:51`）：
   `build.ninja` 里它的依赖是 `src/amayui-core.lib`，而那个 import lib 的 mtime 停在 `2026/12/5 13:26`
   ⇒ ninja 认为壳是干净的。**本轮所有读数取自 `amayui-core.dll`**（ON 有探针字符串、OFF 没有，实测 1 vs 0），
   所以读数有效；但"壳可能不随 DLL 重链"这件事本身是**本轮之前就存在**的构建事实，本文只记录不修。
4. **ON 档遗留夹具** `out/tests/lift-host-depth.exe`（`2026/12/10 3:57:00`）在 OFF 档既不构建也不注册，
   无害；⛔ 不要拿它当"当前树有探针"的证据（当前 DLL 里字符串 = 0）。
5. 文档交叉：`aot-tick-inline-p1.md` §5 还写着"**guard ON 未真构建**"——那一条已被本文取代；
   本轮按任务边界**没有改**那份文档。

## 7 复现（最小集）

```powershell
cd E:\Projects\amayui-re\apps\emulator-lift

# T1
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=ON
cmake --build out --target lift-host-depth
ctest --test-dir out -N | Select-String 'lift-aot-host-depth'          # Test #…: lift-aot-host-depth
ctest --test-dir out -R '^lift-aot-host-depth$' --output-on-failure    # 1/1 Passed
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=OFF
cmake --build out --target amayui-runtime

# T2（ON 全量 → 读数 → OFF 全量收尾）
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=ON
cmake --build --preset windows-x64
cd out\aot
rg -c --fixed-strings -g 'lift_aot.part*.ll' 'call void @lift_tick' .                  # 74,710
rg -c --fixed-strings -g 'lift_aot.part*.ll' 'declare void @lift_tick' .               # 8
rg -c --fixed-strings -g 'lift_aot.part*.ll' 'getelementptr i8, ptr %cpu, i64 0' .     # 10,987
cd ..\..
# §3.1 的三跑（默认 / =0 / =1024）…… 之后：
cmake --preset windows-x64 -DLIFT_AOT_HOST_DEPTH_GUARD=OFF
cmake --build --preset windows-x64
Select-String 'LIFT_AOT_HOST_DEPTH_GUARD:BOOL' out\CMakeCache.txt                      # OFF
cd out\aot; rg -c --fixed-strings -g 'lift_aot.part*.ll' 'call void @lift_tick' .      # 0（无命中）
```

日志清单（`.tmp/lift-abi-cleanup/guard-on/`，gitignored）：
`t1-configure-on.log` · `t1-build-lift-host-depth.log` · `t1-ctest-N.txt` ·
`t1-ctest-lift-aot-host-depth.log` · `t1-ctest-verbose.log` · `t1-configure-off.log` ·
`t1-build-runtime-off.log` · `t2-configure-on.log` · `t2-build-on.log` · `t2-ir-counts-on.txt` ·
`t2-run-default.log` · `t2-run-limit0.log` · `t2-run-limit4096.log` · `t2-run-limit1024.log` ·
`t2-configure-off.log` · `t2-build-off.log` · `t2-ctest-N-off.txt` · `t2-ir-counts-off.txt` ·
`t2-run-off-default.log`。
