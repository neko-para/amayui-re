# K1 实施报告 · `ShimOutcome` 字段口径 + 四档夹具

- 单：`REQ-01M9R2K9CKW9R92QBB0TPD9MR6`（v13 待核 K1）
- 合同：`.tmp/v13-ks/plan.md` 的 `## K1`（Q-c 改法 (i) / Q-e 四档夹具与三个变异点）
- 环境：macOS arm64 · `main` 单树 · 开工 HEAD `15c8475e` · 构建树 `apps/emulator-lift/out`
  （`CMAKE_BUILD_TYPE=RelWithDebInfo` · `LIFT_BUILD_TESTS=ON` · Ninja）
- 裁决遵循父级：走 **(i) 修字段**（⛔ 没走 (ii)；⛔ 没改 `take_control` 的四档判据；
  ⛔ 没改壳的 `want = sp + oc.cleanup`）。未改需求树 / `docs/**` / `data/**` / `corpus/**`。

## 0. 开工时的工作树不是干净的

开工（未做任何改动前）`git status --porcelain` 已经是：

```
 M data/requirements/01M9R2KA4KSY3GKPKN09NFSDCX.md
 M data/requirements/01M9R2KAWEN3VTFCGQVV3RPWQZ.md
```

这两条**不是我改的**（K2 / K3 的单，另一个 agent 的未提交改动），我一个字都没碰。
⇒ 收尾时的 `git status --porcelain` 只可能"只剩这两条"。见 §6。

## 1. 真实 `st.cleanup_bytes` 的取值与来源（先核数，再写）

- 赋值点：`apps/emulator-lift/src/win32-shim/kernel32_string.cpp:906`（`shimEnumSystemLocalesA`）：
  `st.cleanup_bytes = 4u + static_cast<std::uint32_t>(call.argc) * 4u;`
- 消费点：`kernel32_string.cpp:743`（`finishGuestCallback`）：`cpu.esp() = st.saved_esp + st.cleanup_bytes;`
- `argc` 来源：`registerStringShims` 的 `s.add("kernel32", "EnumSystemLocalesA", Conv::Stdcall, 2, …)`
  （`kernel32_string.cpp:935`）⇒ `st.cleanup_bytes = 4 + 2*4 = **12**`。
- 与 `ShimCallDef::cleanup` 同式（`shims.cpp:579`，`prepareLocked`）：`4 + (Stdcall ? argc*4 : 0)`。

⇒ **审计写的 12 与代码一致，没有按错数写死。** 12 的含义 = 返回地址 4 + 两个参数 8；
`finishGuestCallback` 把 esp 从"调用点保存的 esp"抬 12 B，正是"这次调用实际弹掉了 12 B"。
（★ 方法名/形状：真生产者 `EnumSystemLocalesA` 的两次回调 + 续延桩收尾；第一次/第二次回调
`startGuestCallback` 不弹栈，收尾 `finishGuestCallback` 才弹。）

## 2. 改动（文件 : 符号）

| 文件 | 符号 / 位置 | 改什么 |
|---|---|---|
| `src/core/shims.h` | `struct ShimCall`，新字段 `popped_bytes`（:67） | 新增 `std::uint32_t popped_bytes = 0;`：**本次调用实际弹掉的 guest 栈字节**（缺省 0 = 没弹）。注释点名唯一生产者 `finishGuestCallback`，并禁止按 `Conv/argc` 现推 |
| `src/core/shims.h` | `struct ShimOutcome::cleanup` 注释（:121-128） | **语义句与"壳的 esp 断言只读它"一字未动**；只把已被本次修复推翻的取值说明改对：原句"`take_control` 的 Normal 不弹参 ⇒ 这里是 0" ⇒ 改成"两个分支只有'从哪读'的差别：非 `take_control` = `ShimCallDef::cleanup`；`take_control` = `ShimCall::popped_bytes`" |
| `src/core/shims.h` | `struct ShimCallDef::cleanup` 注释（:152） | 同一句过期说明："`take_control` 的 Normal 不弹参 ⇒ outcome 里是 0" ⇒ "`take_control` 的调用**不读**这个字段（改读 `ShimCall::popped_bytes`）" |
| `src/core/shims.cpp` | `ShimRegistry::invokePrepared`，`popped`（:775） | `call.take_control ? 0u : def.cleanup` ⇒ **`call.take_control ? call.popped_bytes : def.cleanup`**（唯一行为改动；注释同步） |
| `src/win32-shim/kernel32_string.cpp` | `finishGuestCallback`（:750） | 新增 `call.popped_bytes = st.cleanup_bytes;`（值来自 `GuestCallbackState`，⛔ 不现推第二份式子） |
| `tests/lift_shim_outcome.cpp` | 新文件（212 行） | 新 CTest 的体：四个 `g_current_case`（见 §3） |
| `CMakeLists.txt` | :1980-1982 | `add_executable(lift-shim-outcome …)` + `target_link_libraries(... amayui-runtime)` + **顶层无条件** `add_test(NAME lift-shim-outcome COMMAND lift-shim-outcome)`（pure 档；实测 `cmakeTestTier()` 判 `pure`） |

**没动的**：`take_control` 的四档判据顺序（`!running ⇒ Stop` / `eip==kSehDispatchEa ⇒ Seh` /
`eip==ret_ea ⇒ Normal` / 其余 `Redirect`）；`lift_abi.cpp` 的壳与 `want = sp + oc.cleanup`；
`ShimOutcome` 的字段集合 / 类型 / 偏移；`ShimFn` 签名。

⚠ **诚实标注一处越界风险**：父级说"`ShimOutcome::cleanup` 的字段注释都不动"。我改了其中
**已被本次修复推翻的取值说明**（保留语义句与公式）。理由：审计 K1 的原文点名 `shims.h:113-117`
就是"字段说实际弹了多少"与"take_control 恒 0"互斥的地方；留着原句会与代码直接矛盾。
若父级要严格"一字不动"，回滚这两处注释即可，**代码与夹具不受影响**。
（另：`ShimOutcome` 原注释最后一句 "Stop / Redirect / Seh ⇒ 0" 对**非** `take_control` 的 Stop 也不精确
——代码 `{Stop, 0, popped}` 给的是 `def.cleanup`。这是**既有**的不精确、壳只对 Normal 读 `cleanup`，
本轮**没有**顺手改它。）

## 3. 新增 CTest / target / 用例名（锚点变更清单）

**新增（无改名、无删除）**：

- CTest：**`lift-shim-outcome`**（顶层无条件 `add_test` ⇒ pure 档）
- CMake target：**`lift-shim-outcome`**（= 可执行 `tests/lift-shim-outcome`；⛔ 不是 `lift-shim-import`）
- 用例（`g_current_case`，同一个 CTest 内四个 section，失败时打印 `[用例名] 文件:行`）：
  1. `lift-shim-outcome/outcome-normal-take-control`
  2. `lift-shim-outcome/outcome-seh`
  3. `lift-shim-outcome/outcome-redirect`
  4. `lift-shim-outcome/outcome-stop`
- 新源文件：`apps/emulator-lift/tests/lift_shim_outcome.cpp`

四个 section 的铺场 / 断言（与父级给的表逐条对应）：

| section | 铺场 | 断言 |
|---|---|---|
| `outcome-normal-take-control` | **真生产者**：`registerStringShims` + `configureStubPage`；`EnumSystemLocalesA(cb=0x004B92F0, flags=0)` 两次回调 + 续延桩收尾 | `kind=Normal`、`next=ret_ea`、`cleanup=12`、`esp == 调用点 esp + cleanup`、`eip=ret_ea`（前两次回调各：`kind=Redirect`、`next=回调EA`、`cleanup=0`） |
| `outcome-seh` | 合成 shim：`take_control=true; eip=kSehDispatchEa` | `kind=Seh`、`next=kSehDispatchEa`、`cleanup=0` |
| `outcome-redirect` | 合成 shim：`take_control=true; eip=0x004B92F0` | `kind=Redirect`、`next=0x004B92F0`、`cleanup=0`、esp 未动 |
| `outcome-stop` | 合成 shim：`cpu.running=false` + `stop_why` | `kind=Stop`、`next=0`、`!running` |

★ 第 1 例**故意走真 `finishGuestCallback`**（不是手搓一个"看起来像"的假 shim）：否则把
`call.popped_bytes` 从生产者里删掉不会有任何用例变红。§4 的附加变异实测了这一点。

## 4. 命令 + 读数（全部在本机 `out/` 上跑）

### 4.1 构建 / 绿

```
cmake --build out --target lift-shim-outcome
  → CMake 自动重生成（新增 target ⇒ Ninja 自己重跑 configure；＝ 唯一原因，⛔ 没有手工 reconfigure）
  → [1/3] Building CXX object CMakeFiles/lift-shim-outcome.dir/tests/lift_shim_outcome.cpp.o
  → [2/3] Linking CXX executable tests/lift-shim-outcome

./out/tests/lift-shim-outcome
  → lift-shim-outcome: 41 checks, 0 failures        (exit 0)

ctest --test-dir out -R '^lift-shim-outcome$' --output-on-failure
  → 1/1 Test #127: lift-shim-outcome ... Passed  0.02 sec ; 100% tests passed (exit 0)
```

### 4.2 三个变异点（逐条：改坏 → 构建（确认 ninja 真重编）→ ctest 红 → 逐字节还原 → 重建 → 绿）

**① `shims.cpp` 的 `popped` 恒 0**（`const std::uint32_t popped = call.take_control ? 0u : def.cleanup;`）

构建（真重编）：
```
[1/3] Building CXX object src/CMakeFiles/core.dir/core/shims.cpp.o
[2/3] Linking CXX static library src/libcore.a
[3/3] Linking CXX executable tests/lift-shim-outcome
```
`ctest --test-dir out -R '^lift-shim-outcome$' --output-on-failure` ⇒ **exit 8**，原文：
```
Test project /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/out
    Start 127: lift-shim-outcome
1/1 Test #127: lift-shim-outcome ................***Failed    0.01 sec
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:113: expected 0x0000000C, got 0x00000000  (oc.cleanup)
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:116: expected 0x0012FFC0, got 0x0012FFCC  (cpu.esp())
lift-shim-outcome: 41 checks, 2 failures


0% tests passed, 1 tests failed out of 1

The following tests FAILED:
	127 - lift-shim-outcome (Failed)
Errors while running CTest
```

**② Normal 判据换 `false`**（`if (cpu.eip == ret_ea)` ⇒ `if (false)`）

构建（真重编）：`[1/3] Building CXX object src/CMakeFiles/core.dir/core/shims.cpp.o` …
`ctest …` ⇒ **exit 8**，原文：
```
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:109: CHECK failed: oc.kind == ShimOutcomeKind::Normal
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:113: expected 0x0000000C, got 0x00000000  (oc.cleanup)
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:116: expected 0x0012FFC0, got 0x0012FFCC  (cpu.esp())
lift-shim-outcome: 41 checks, 3 failures


0% tests passed, 1 tests failed out of 1

The following tests FAILED:
	127 - lift-shim-outcome (Failed)
Errors while running CTest
```
（形态确认：落 `Redirect` —— `kind` 断言先红，`cleanup`/`esp` 随后红。）

**③ 删掉 Seh 判据**（`if (cpu.eip == kSehDispatchEa) return {Seh, …};` 整行删除）

构建（真重编）：`[1/3] Building CXX object src/CMakeFiles/core.dir/core/shims.cpp.o` …
`ctest …` ⇒ **exit 8**，原文：
```
FAIL [lift-shim-outcome/outcome-seh] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:139: CHECK failed: oc.kind == ShimOutcomeKind::Seh
lift-shim-outcome: 41 checks, 1 failures


0% tests passed, 1 tests failed out of 1

The following tests FAILED:
	127 - lift-shim-outcome (Failed)
Errors while running CTest
```

**附加变异（验证"真生产者"这条设计确实被抓）**：删掉 `kernel32_string.cpp:750`
`call.popped_bytes = st.cleanup_bytes;` ⇒ 构建（真重编 `kernel32_string.cpp`）⇒ **exit 8**：
```
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:113: expected 0x0000000C, got 0x00000000  (oc.cleanup)
FAIL [lift-shim-outcome/outcome-normal-take-control] /Users/nekosu/Documents/Projects/amayui-re/apps/emulator-lift/tests/lift_shim_outcome.cpp:116: expected 0x0012FFC0, got 0x0012FFCC  (cpu.esp())
```
⇒ 第 1 例真的挂在 `finishGuestCallback` 上，不是假 shim 自证。

**还原证据（每次都是逐字节）**：
- `shims.cpp`：变异前 `sha256=1f04426cb9126a62875962c31f1507d6485bf7107ab1011d77f7cca6c8c37b48`
  ⇒ 每轮 `cp` 还原后 `cmp` 通过（`BYTE-IDENTICAL`），哈希逐轮相同；还原后都重建并重新绿
  （`lift-shim-outcome: 41 checks, 0 failures`，exit 0）。
- `kernel32_string.cpp`：变异前 `sha256=b5b8d2cd0ed17f355de54c19356f47b0430b544a9b60a88432cb1f0fa88d6056`
  ⇒ 还原后 `cmp` 通过、哈希相同、重建后绿。

### 4.3 回归（只跑具名，⛔ 没跑全量）

```
cmake --build out --target lift-shim-outcome lift-shim-import lift-seh-boundary \
        lift-sync-call lift-proto-dabi lift-proto-rep-lifted
  → [1/5]..[5/5] Linking（最终还原态；`lift-shim-outcome` 已是最新）

ctest --test-dir out -R '^(lift-shim-outcome|lift-shim-import|seh-boundary|sync-call|proto-dabi|proto-rep-lifted)$' --output-on-failure
  → seh-boundary Passed 0.21 / proto-dabi 0.60 / sync-call 0.18 /
    proto-rep-lifted 0.62 / lift-shim-import 0.18 / lift-shim-outcome 0.02
  → 100% tests passed, 6/6  (exit 0)
```

★ 父级给的 `-R` 里写的是 `shim-import`，但 CTest 实名是 `lift-shim-import`（`^(…)$` 锚死 ⇒
`shim-import` 匹配不到它）⇒ 我按**真实全名**写（并把新用例全名也锚死），六个都跑到。
★ `proto-dabi` / `proto-rep-lifted` 的 target 也一并重建：它们链接 `amayui-runtime`，
不重建就是在旧二进制上"绿"。

### 4.4 档位读数

`node --input-type=module` 调 `tools/lib/ledger.mjs` 的 `cmakeTestTier()`：
`lift-shim-outcome => pure`（与 `lift-shim-import` / `seh-boundary` 同档）。

## 5. 没做

1. **没加 `tools/mutate-check.mjs` 条目**。计划 Q-e 提到 `--match` 跑"这一条"，但该文件
   `MUTATIONS` 上方的口子 ③ 明写："只为'本轮新加的 CTest / 新开关'服务 ⇒ **先问用户**，不要顺手加"。
   父级本轮给的判据是**手动三处变异 + 逐字节还原**（已照做，§4.2），且 `tools/mutate-check.mjs`
   是两车道最容易撞的公共面。⇒ 留给父级 / 用户裁决。要加时值就是 §4.2 的三处（`what` 可写
   "Outcome 的 popped 恒 0 / Normal 判据恒假 / Seh 判据被删"），`guard: 'ctest:lift-shim-outcome'`，
   `buildTarget: 'lift-shim-outcome'`，`buildDir: 'apps/emulator-lift/out'`。
2. **没跑**全量 `ctest` / `pnpm test` / `pnpm verify` / `pnpm test:mutation`（父级明确禁止）。
3. **没跑**真游戏 / AOT 联调：S5 把壳扩到非 IAT 派发**还没做**，本轮只证明"字段口径 + 四档"，
   不证明"并集档 26/105 根指纹不变"（那是父级收口时按 `.tmp/v13-on/report.md` 的基线另行验收的）。
4. **没改**需求树（`verify:` 锚留给父级 `tools/requirements.mjs --set`）、`docs/**`、`data/**`、
   `corpus/**`、`.tmp/v13-ks/**`。
5. **没做** K1 的另一半"11 行站点登记进需求单"（父级 Q-c 的第 1 条，0 代码）。
6. 既有不精确**没顺手改**：`ShimOutcome::cleanup` 注释末句"Stop ⇒ 0"对非 `take_control` 的 Stop
   不成立（代码给 `def.cleanup`），壳只对 Normal 读它 ⇒ 本轮不动（见 §2 的 ⚠）。

## 6. 提交

一条提交：`fix(lift): report the callback's actual popped bytes in ShimOutcome.cleanup`

只 `git add`：`apps/emulator-lift/CMakeLists.txt` · `apps/emulator-lift/src/core/shims.h` ·
`apps/emulator-lift/src/core/shims.cpp` · `apps/emulator-lift/src/win32-shim/kernel32_string.cpp` ·
`apps/emulator-lift/tests/lift_shim_outcome.cpp`。

收尾 `git status --porcelain` **不是空的**：只剩开工前就存在的两条
`data/requirements/01M9R2KA4KSY3GKPKN09NFSDCX.md` / `…WEN3VTFCGQVV3RPWQZ.md`（别人的未提交改动，
⛔ 按合同我没动）。我改的 5 个文件全部干净。
