# CTX — 交接快照（2026-12-16 晚 · macOS arm64 · 单工作树 main）

> 本文件只在"换设备 / 看交接"时重建（用户要求）。真源 = git + `docs/` + 需求树（`node tools/requirements.mjs plan`）。
> 上一版（2026-12-15 · win32 · `adc1bc5f`）已被本版整体替换。本版覆盖：U2 → sync-SEH → T0 → C1 设计 → C1a → C1b-1 → C2-1..7 → C2-S5 B1/B2a/B2b/B3/B4/B6 → SEH 政策 + S5 B2余/B5b → **C1b-2+3 实现（代码已提交、未独立复审；两项待用户裁决）**。
> ★ 本 CTX 写盘时**工作树干净**（C1b-2+3 已提交 `84d79d19`，见 §1）；但目标形状尚未被独立复审/收口，且两个裁决未做。

## 0. 环境 / HEAD / 构建树

| 项 | 值 |
|---|---|
| 设备 | **macOS arm64**（当前设备；仓内 §14 的 win32 双树不适用于此机：只有一棵树、分支 `main`） |
| 仓库 | `/Users/nekosu/Documents/Projects/amayui-re` |
| HEAD（本 CTX 写盘前） | `2a25879a`（`docs(req): record the C1b target entry switch and its open decisions`）；本 CTX 提交后以 `git log -1` 为准 |
| 构建树 | `apps/emulator-lift/out`（唯一；当前 cache：**OFF / split=8 / RelWithDebInfo / NOTE_WRITE=OFF**；`LIFT_AOT_PROTO_DABI=` 空、`_FILE=` 空、`_SKIP=OFF`） |
| 当前 out 产物 | C1b-2+3 目标形状（`out/aot`：8 份，pin `ROOTS 1332 / ENTRIES 8495 / FUNCTIONS 8331 / INSTR_HOOK_SITES 3`）；`amayui-cli` 已链接；`--verify-split` 因 **split/cap** 红 |
| 并行构建 | 最多 **4 路**（`--parallel 4`）；不要全量 test target / 全量 ctest（AGENTS §18） |
| 体验锁 | 本 CTX 写盘时 **INACTIVE** |
| 根集 | `apps/emulator-lift/aot/closure.txt` = 1,332 根；ON control 根清单 = `.tmp/v13-onmac/roots/prefix-1332.txt`（gitignored） |
| 工作树 | **干净**（C1b-2+3 代码 `84d79d19` 已提交；需求 `2a25879a` 已提交；C1b 工作稿 `4062bb20` 已入库，见 §1/§2） |

## 1. C1b-2+3：目标入口模型切换（**已提交、未独立复审、两项待裁决**）

- 实现者报告：`docs/03-emulator/v13/c1-entry/c1b/c1b-2-3-impl.md`；交接：`docs/03-emulator/v13/c1-entry/c1b/handoff.md`；计划/复审：同目录 `plan.md` / `plan-review.md`；C1b-1 报告/复审：`c1b-1-impl.md` / `c1b-1-change-review.md`；关键日志：`c1b/logs/`。
- 代码提交：`84d79d19`（`feat(lift): switch the generator to the C1 target D entry model`）；17 个文件：`CMakeLists.txt`、`src/aot/lift_abi.cpp`、`src/gen/lift_gen.cpp`、`src/gen/lift_gen_emit.cpp`、`src/gen/lift_gen_emit.h`、`tests/{closure_imm32,emit_edges,entry_model,proto_dabi,s7_contagion}.cpp`、`tests/cmake/lift_aot_split.cmake`、`tools/mutate-check.mjs`、`tools/test/{dabi-jmp-handoff,du-call,lift-ud-gate,tail-handoff}.test.mjs`、新 `tests/lift_entry_abi.cpp`。**没有独立变更复审**（按用户 2026-12-16 "请提交代码" 直接提交；goal 的复审停止线未完成）。
- 已实现：`GenIrTarget::proto_dabi_target_mode`（正常产品生成默认 true；`--proto-dabi*` 仅 probe/audit；目标 D 集 = 全部非 U 例外 root 并强制 closure）；`@lift_d_<root>` host entry + `@u_<root>` U 体；删除 `@lift_cc_` / `@lift_old_` / `@lift_enter`；表/pin/lookup 同源（8,327 D 行 + 168 U 行 = **8,495**）；D 控制流内化（外部 non-root/dropped/unknown 静态边 → `@lift_entry_miss` 停站点；动态 call/jmp in-frame ladder；kind0 canonical reload / kind1 `%GuestOut`；`kSehDispatchEa` 显式 HANDOFF；BAIL 用 `status & 0x7fffffff` 匹配调用点 ret）；`lift_call_guest` 新状态契约与 `lift_entry_miss` 点名 EA/kind；新增 `lift-entry-abi`、扩展 `lift-entry-model`、更新既有守卫/夹具/mutation `from/to`。
- 提交后读数：target-D **8,327 requested / 8,327 eligible / 0 skipped**（改前 8,319/8）；旧符号行 0；`--verify-ir-target` / `--verify-host-hook` / 8 份 `opt -passes=verify` 全过；具名 CTest（`lift-entry-model`、`lift-entry-abi`、`proto-dabi`、`lift-emit-edges`、`lift-closure-imm32`、`lift-s7-contagion`、`lift-aot-ir-target-attrs`、`lift-gen-host-hook`）通过；node 守卫 24/24；`lift.mjs --check` 绿；`requirements --validate` 6/6；`lift-aot-split-manifest` **仅因 cap 红**。ON 与 OFF 重新生成的 8 份 `.ll` / pin / table **逐字节相同**。
- 红→绿证据：旧源快照下源码守卫 14 fail / 10 pass；旧 `lift_abi.cpp` 下 `lift-entry-abi` 7 failures / 50 checks；新实现 0 fail。

### 体积为什么变大（实测分类，2026-12-16）
- 目标 333,704,171 B = `@g_*_s` D 体 **224,762,250 B**（8,327 个）+ `@lift_d_` host entry **78,002,199 B**（8,327，约 9.4 KB/个）+ `@g_` 通用 thunk **24,747,355 B**（8,327，约 3 KB/个）+ `@u_` 332,796 B（4）+ shim 壳 80,896 B（308）+ support/globals 4,956,172 B（约 1.5%）；旧符号 `@lift_cc_`/`@lift_old_`/`@lift_enter` = 0。
- 旧 ON（`.tmp/v13-c2/string-shld/baseline/on`，1,160 D roots）总 **190,784,792 B**：`lift_cc_` 122,294,496、`@g_*_s` 36,346,393（1,160）、`lift_old_` 27,551,268、`@g_` 3,461,429。旧 ON 到 B2/B5b 是 1,327 D roots、max-part 26,142,050 B。
- **主因不是表/lookup/壳膨胀**（support+globals 仅 4.96 MB），而是 C1b 把 **8,327 个 root 全部 D 化**（旧 ON 只有 1,327 个 D root；其余 7,004 个组件是旧 U 体）。D 体普遍比旧 U 体大：例 `0x401100` 旧 `lift_cc_` 68,587 B vs 目标 `lift_d_`+`g_`+`g_*_s` = 9,716+3,122+120,274 = 133,112 B；原本已 D 的 `0x401000` 目标反而变小（删 `lift_old_` 11,551 B）。小 root 的固定入口+thunk 开销（约 12 KB）也很显著，例 `0x401CA0` 1,671 B → 9,335+2,959+5,439 B。
- 结论：这是"全分量单 D-ABI"的结构性增大，不是 split 分桶/一个 EA 的 bug；plan §5.2 也写了净大小未知。若不能接受，需要另做体积优化设计（例如减少 host entry / thunk 的重复同步），不能把 C1b 当成"逐步迁移必然变小"。

### 两个待裁决阻塞（当前任务已在此暂停，未擅自处理）

**A. split / cap（plan §5.2）**
- 目标形状 `split=8`：总 IR **333,704,171 B**，**max-part 41,737,590 B**（part 2；`part 0` 41,729,051 B），超过固定 cap **31,457,280 B（30 MiB）**。
- 选项：① 保持 cap，`LIFT_AOT_SPLIT` 调到 ≥11（建议 12；总长/12 ≈ 27.8 MB）；② 抬高 cap 到 ≥41,737,590 B（留余量，例如 43 MB）；③ 另开减体积单。plan 规定不得静默改 split/cap。当前 `--verify-split` / CTest `lift-aot-split-manifest` 红**只因**这条。

**B. 目标 boot 命中非 root 外部入口（plan §1.2 e / 用户 2026-12-16 裁决）**
- ON/OFF 目标 boot-240 均停在 **`eip=0050C764`**：`@lift_entry_miss target EA 0050C764 (kind=3: static external / host-entry mismatch)`；`frames=0`、`dispatch total=1`、`misses=0`、`sync-call=0/0/0`、`raise=0`、`WARNING=0`。
- 来源：D 分量 `0x50C71C` 的静态边 `bb_50C735 -> 0x50C764`；`0x50C764` 是 D 分量 `0x50C75F` 的**非 root entry**（表只有 `0x50C75F`）。生成物里无 `call i32 @lift_d_50C75F(...)`，不是 host-entry 参数错；按 §1.2 e 发的停站点。
- **它不是跳到函数中间的随机地址**：C1a 已把 `0x0050C764` / owner `0x0050C75F` / origin **static-tail** 登记为 N0 的 76 个非 root entry 之一（`docs/03-emulator/v13/c1-entry/c1a.md:770`）。旧派发表含组件所有 entries（34,161 行），所以跨组件静态边可以直接进入它；目标表只保留 D root 一行（`0x50C75F`），这个 entry 没有行，源边编译成 `@lift_entry_miss`。这是 plan §1.2 e 的 static-tail 类，不是新的未知 EA/代码损坏；但 boot-240 正常路径真的走到了它，推翻了 plan "预期不可达" 的假设。
- 选项：① 接受为目标形状的响亮 stop（目标 boot 暂不可用）；② 由用户/父级重新裁决该 EA 的入口模型。**未 promotion / 未加 root / 未扩 U 例外**；SAVE10 未跑。

## 2. 已入库进展（2026-12-15 之后）

| 提交 | 内容 |
|---|---|
| `3c41e902` / `2dc5e6af` 等 | 上一版 CTX 重建；用户裁 **不 promotion**（外部进入 D 非 root/未知 EA = 响亮停、点名 EA） |
| `efd91e05` → `a4c6216d` | C2 / x87 设计复审与 C2 覆盖单；`09ecdfb8` x87；`39c1b7cf` cap→30 MiB；`c254420d` deferred-phi；C2-1..7 的审计/实施（`c4b692e3` / `bd263c7c`+`725fb214` / `5f36a64e` / `b8fa66a8` / `dd41d458` / `4f798565` / `ad2cb2ca`） |
| `172c4fb8` / `8387f054` 等 | C1b 计划 + 计划复审；`6e666146` C1b-1（policy + `--c1a-audit` Local gate：13 sites / 11 distinct 全 self-root，`local-non-root=0`；6 Dropped EA） |
| `465a78c3` → `d5b109ee` | C2-S5：B1 六槽 → B2a 44 槽 → B2b 43 槽 → B3 121 槽 → B4 36 槽 → B6 7 槽 → **SEH 政策 + B2余 `CreateFontIndirectA` + B5b `RaiseException`/`RtlUnwind`**（`shimShellMigrated` **305→308**） |
| `8850d29e` / `d5b109ee` / `f10dc0f5` | B6、SEH 政策 + B2/B5b 的需求登记与读数（全量 8,321/10、control 1,327/5、S5 0/0） |
| `4062bb20` / `8241d6c5` | C1b 工作稿与关键日志入库（`docs/03-emulator/v13/c1-entry/c1b/`）；CTX 第一次重建（当时 C1b 代码未提交） |
| `84d79d19` | **C1b-2+3 代码**：目标入口模型切换（17 files；未独立复审） |
| `2a25879a` | 需求登记：C1b 目标入口切换 + 两个待裁决项；requirements validate 6/6 |

## 3. 当前形状 / 直接读数

### 3.1 C1b 之前的产品（`f10dc0f5`，历史对照；当前 HEAD 已切 target）
- `shimShellMigrated` = **308** 槽；S5 call site 全量/control = **0/0**。全量 probe **8,321/10**（target-D **8,319/8**）；ON split=8 `1,327/5`；ON max-part **26,142,050 B**；boot-240 `stop 00498AE4 / frames 240 / arena 108595152/108595152/21 / misses 0 / sync-call 18/18/0`；SAVE10 `survived / stop 00498AE4 / arena 95741880/120144696/258 / misses 0 / sync-call 60/60/0`；raise=0 / WARNING=0。
- 当时产品仍带 `--proto-dabi*` 选择语义（B5a/C3 未做）；`84d79d19` 才把目标模式设为默认。

### 3.2 C1b-2+3 目标形状（当前 HEAD，当前 `out/aot`）
- 8,327 `@lift_d_` + 4 `@u_` 定义；旧符号 0；表 **8,495** 行（8,327 D root + 168 U entries）；`LIFT_AOT_PIN_ROOTS=1332 / ENTRIES=8495 / FUNCTIONS=8331 / INSTR_HOOK_SITES=3`。
- 8 份 `.ll` 总 **333,704,171 B**，max-part **41,737,590 B**（超 cap，见 §1-A）；ON/OFF 产物逐字节相同；boot 停在 **0x50C764**（见 §1-B）。

### 3.3 需求树
- v13 父 `REQ-01M9R2K0TRR800XA2K0HMDYM10` doing；目标态 `REQ-01M9TJXABC4XETHZWK6X9H229J` open；C1 `REQ-01M9XM0M05N4X0D33VFP1RG3KV` doing（`2a25879a` 已记 C1b-2+3 代码、两项待裁决、独立复审待做）；C2-S5 `REQ-01M9YK4RE57BMQ0KWMVCJY5J92` doing。
- 已 done：不 promotion 决策 `REQ-01M9XM0V4ZXW7HK7TPBBHYTQXH`；C1a；C1b-1；C2-1..7 / C2-misc；C2-S5 B1/B2a/B2b/B3/B4/B6/SEH+B2 余+B5b。
- 仍余：C2-S5 **B5a**（`EnumSystemLocalesA` / `D3DXLoadMeshHierarchyFromXInMemory`，依赖 P2/P4）与 **C3**（删 `shimShellMigrated` + `shim_shell_slots == import_slots` 结构守卫）；S5 当前 0/0，但 B5a/C3 未做。
- C1b 相关：C1b-2+3 代码已提交（`84d79d19`）但**未独立复审、未收口**；C1b-4 清理（旧 ABI 残留测试/注释/`--no-s7` 夹具/`--proto-dabi` 生成命令）与 C3 仍未做。

## 4. 当前裁决（用户 / 父级）

1. **不 promotion（C1，2026-12-16）**：`N_promoted=0`；外部进入 D 非 root / 未知 EA 视为命中未知 EA，直接响亮停并点名。8,327 D roots + 168 U entries = 8,495 表行；4 个 U 例外整组件保留。
2. **SEH（2026-12-16）**：已知 SEH 业务路径只有 WndProc + `RaiseException`/`RtlUnwind`；`EnumFontFamiliesExA` 回调 Seh 不存在对应情况 ⇒ 直接 `shimAbort`；B5b 沿用 D 壳 status3→HANDOFF；**不做 in-place pump**。
3. **split/cap**：固定 cap 30 MiB = 31,457,280 B、split=8；目标形状超限**未裁决**（§1-A）；不得静默改。
4. **目标 boot 非 root 入口**：未裁决（§1-B）；不得静默 promotion/特例。
5. **测量暂停**：仍不做墙钟 A/B；只做结构计数/指纹。
6. **构建并行 4 路**；**不 push**（需用户点头）；不新建 `out-*`、不碰 `out-user/`；`.tmp` 大件/生成物/私有 appdata 不入库。
7. **真相件只在 main**；本机只有单树；win32 双树规则只适用 win32。

## 5. 下一步 / 已知偏差

- **第一步：父级向用户取 §1-A 与 §1-B 的裁决**（split/cap；0x50C764 入口模型/是否接受响亮 stop）。代码已提交（`84d79d19`），但 C1b-2+3 未独立复审、未收口；在裁决前不继续最终 boot/SAVE 验证。当前任务已暂停。
- 裁决后：对 `84d79d19` 做**独立变更复审**（非实现者）→ 修 must-fix（必要时再来修复提交）→ 更新需求收口；C1b-2+3 的 S5 前置、代码、需求登记已齐。
- 后续：C1b-4 清理与验证面（旧 ABI 残留 / `--no-s7` 夹具 / `--proto-dabi` 生成命令 / docs 残留）；C2-S5 B5a（P2/P4）、C3（删显式清单、`shim_shell_slots == import_slots`）；C1b 最终 boot/SAVE 指纹在裁决后重跑。
- 已知文档残留：`docs/03-emulator/v13/sync-seh/design.md` 的 font 行仍写旧 `kSehDispatchEa`（本轮按范围未改，归 C1b-4/清理）；`docs/03-emulator/v13/u2-font/impl.md` 等 C1b 之前的旧形状注释也留 C1b-4。
- `--no-s7` 旧形状夹具保持旧 U ABI（实现者明确）；这是 C1b-4 清理项，不是产品形状。

## 6. 跑法（macOS · 当前树）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re

# 生成器 / 具名构建（只建需要的 target；并行 4）
cmake --build apps/emulator-lift/out --target emulator-lift-gen --parallel 4

# 具名 CTest（C1b-2+3 的入口/控制流面）
ctest --test-dir apps/emulator-lift/out -R '^(lift-entry-model|lift-entry-abi|proto-dabi|lift-emit-edges|lift-closure-imm32|lift-s7-contagion|lift-aot-ir-target-attrs|lift-gen-host-hook)$' --output-on-failure

# 源码守卫 / 台账
node --test tools/test/lift-ud-gate.test.mjs tools/test/du-call.test.mjs tools/test/tail-handoff.test.mjs tools/test/dabi-jmp-handoff.test.mjs tools/test/root-proto-phi.test.mjs
node tools/lift.mjs --check
node tools/requirements.mjs --validate

# 目标 ON / split=8（重配后构建生成的 8 份；注意目标形状目前会触发 cap 红）
cmake -S apps/emulator-lift -B apps/emulator-lift/out \
  -DLIFT_AOT_PROTO_DABI= -DLIFT_AOT_PROTO_DABI_FILE=$PWD/.tmp/v13-onmac/roots/prefix-1332.txt \
  -DLIFT_AOT_PROTO_DABI_SKIP=ON -DLIFT_AOT_SPLIT=8
cmake --build apps/emulator-lift/out --target emulator-lift-aot-generated --parallel 4
apps/emulator-lift/out/emulator-lift-gen --verify-split apps/emulator-lift/out/aot --split 8
```

- 探针只读（不写产物）：`--proto-dabi-probe` / `--c1a-audit`，命令见 `docs/03-emulator/v13/c1-entry/c1b/c1b-2-3-impl.md` 与 `.tmp` 日志；全量/control 的基线读数见报告 §3。
- boot/SAVE 用私有 `.tmp` appdata，`LIFT_PROTO_DABI_STATS=1`，不写 `saves/`；目标形状当前 boot 在 `0x50C764` 停（见 §1-B），SAVE10 未跑。

## 7. 陷阱（这一阶段踩过的）

1. **工作树干净但 C1b-2+3 未收口**：代码 `84d79d19` 已提交、**未独立复审**；不要把"已提交"当成已评审/已收口，也不要把未裁决的 split/cap/0x50C764 当成已解决。
2. **split=8 / cap 30 MiB 是现行值**；目标形状 `max-part=41,737,590 B` 超限是待裁决项，不是"build 坏了"；`--verify-split` / `lift-aot-split-manifest` 的唯一红因。
3. **boot 停 0x50C764 不是 host-entry 参数错**：IR 无 `call @lift_d_50C75F`；是 D 分量 0x50C71C 的静态外部非 root 边按 §1.2 e 发的 `@lift_entry_miss`；0x50C764 是 C1a 登记过的 N0 static-tail（owner 0x50C75F），旧表有 entry 行、目标表只留 root。不要用 promotion/特例"修"它。
4. **SEH 只有已知路径**：font Seh 直接 abort；B5b status3→HANDOFF；`seh-policy-shape.test.mjs` 5 条白名单守卫；Redirect/Bail 非 SEH（font 未改，D 壳按既有 HANDOFF 收取）。
5. **S5 0/0 不等于全部槽入壳**：B5a 2 槽（locale/mesh）未入（P2/P4），C3 未删清单；`@lift_d_` 入口/表目标 8,495 与 C3 的 `import_slots` 是两件事。
6. **`--proto-dabi*` 在 C1b 目标模式下只作 probe/audit**；ON/OFF `.ll` 相同是预期，不要用旧 selection 语义断言。C3 才删 flag。
7. **4 个 U 例外**：0x41389A / 0x513B90 / 0x4BA6B0 / 0x4BA890，4 components / 168 entries；0x4BB51C 是 0x4BA890 的 entry，不是 root；不拆。
8. **目标单预算满**：`REQ-01M9TJX...` 80 行；新状态写子节点/docs。
9. **测试纪律**：只跑改动面具名用例；不跑全量 ctest/pnpm/mutation/A-B；新增守卫必须有真实红→绿证据（报告 §9 有旧源/旧 `lift_abi` 红）。
10. **`.tmp` 不入 git**：C1b 工作稿已入库到 `docs/03-emulator/v13/c1-entry/c1b/`；剩余 `.tmp` 大件（8 份 `.ll` ≈333 MB、on-save10 完整日志、私有 appdata、red-old 等）不要当第二真源。
11. **构建/树**：mac 单树；`out` 当前 OFF cache 但产物是目标形状（C1b 默认 target mode）；不要新建 `out-*`；不碰 `out-user/`。
12. **体验锁**：本 CTX 时 INACTIVE；`--user-run` 锁只用于杀进程前认人，⛔ 宽匹配 kill。

## 8. 第一条命令

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
git status --porcelain                  # 当前应为空；C1b-2+3 代码已提交
git log --oneline -5
node tools/requirements.mjs show 01M9XM0M05N4X0D33VFP1RG3KV   # C1（C1b-2+3 已提交、未独立复审、两项待裁决）
node tools/requirements.mjs show 01M9TJXABC4XETHZWK6X9H229J   # v13 目标态
node tools/requirements.mjs show 01M9YK4RE57BMQ0KWMVCJY5J92   # C2-S5（B5a/C3 余项）
# 读交接/报告：docs/03-emulator/v13/c1-entry/c1b/{handoff,c1b-2-3-impl,plan}.md
```
